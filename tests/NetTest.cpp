// The server browser: GameSpy's cipher, the master server's host, and a
// list reply built the way the master builds one.
#include "Net/BitStream.h"
#include "Net/Demo.h"
#include "Net/GameProtocol.h"
#include "Net/GhostPriority.h"
#include "Net/Fesl.h"
#include "Net/GameConnection.h"
#include "Net/GameEvents.h"
#include "Net/Md5.h"
#include "Net/RemoteWorld.h"
#include "Net/GameSpyCrypt.h"
#include "Net/ServerBrowser.h"
#include "TestMain.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

using namespace dice::hfe;

TEST(Net_MasterServerHost)
{
	// OpenSpy answers BF2142's lists at stella.ms5.
	CHECK(net::masterServerHost("stella") == "stella.ms5.openspy.net");
}

TEST(Net_CryptRoundTrip)
{
	const uint8_t key[8] = {'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h'};
	net::GameSpyCrypt out(key, 8), in(key, 8);
	const char* text = "\\hostname\\Server\\mapname\\Minsk";
	bool same = true, changed = false;
	for (size_t i = 0; text[i]; ++i) {
		const uint8_t c = out.encrypt(static_cast<uint8_t>(text[i]));
		changed = changed || c != static_cast<uint8_t>(text[i]);
		same = same && in.decrypt(c) == static_cast<uint8_t>(text[i]);
	}
	CHECK(same);
	CHECK(changed);
}

TEST(Net_ParsesListReply)
{
	const std::array<uint8_t, 8> challenge {'0', '1', '2', '3', '4', '5', '6', '7'};
	// The plain list: our IP, the default port, two fields (a string and a
	// byte), one popular value, two servers, the end.
	std::vector<uint8_t> plain {5, 6, 7, 8, 0x70, 0xec};
	plain.push_back(2);
	for (const char* f : {"\0hostname", "\1numplayers"}) {
		plain.push_back(static_cast<uint8_t>(f[0]));
		plain.insert(plain.end(), f + 1, f + std::strlen(f + 1) + 1);
		plain.push_back(0);
	}
	plain.push_back(1);
	const char* popular = "Popular";
	plain.insert(plain.end(), popular, popular + std::strlen(popular) + 1);
	// Server 1: keys, default port, its name inline.
	plain.insert(plain.end(), {0x40, 10, 0, 0, 1, 0xff});
	const char* name = "Inline";
	plain.insert(plain.end(), name, name + std::strlen(name) + 1);
	plain.push_back(12);
	// Server 2: keys, its own port, the popular name.
	plain.insert(plain.end(), {0x50, 10, 0, 0, 2, 0x71, 0x00, 0x00, 3});
	plain.insert(plain.end(), {0x00, 0xff, 0xff, 0xff, 0xff});

	// The header: 0xec ^ (length - 2), the server challenge's length ^ 0xea.
	const std::vector<uint8_t> serverChallenge {9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 11, 12, 13, 14};
	std::vector<uint8_t> reply {static_cast<uint8_t>(0xec ^ 2), 0, static_cast<uint8_t>(serverChallenge.size() ^ 0xea)};
	reply[0] = static_cast<uint8_t>(0xec ^ (3 - 2));
	reply.insert(reply.end(), serverChallenge.begin(), serverChallenge.end());
	std::array<uint8_t, 8> key = challenge;
	const char* secret = net::kSecretKey;
	for (size_t i = 0; i < serverChallenge.size(); ++i) {
		const size_t at = static_cast<size_t>(static_cast<int>(static_cast<signed char>(secret[i % 6])) * static_cast<int>(i)) & 7;
		key[at] = static_cast<uint8_t>(key[at] ^ key[i & 7] ^ serverChallenge[i]);
	}
	net::GameSpyCrypt crypt(key.data(), key.size());
	for (uint8_t b : plain) {
		reply.push_back(crypt.encrypt(b));
	}

	std::string error;
	const auto list = net::parseListReply(reply, challenge, {}, net::kSecretKey, &error);
	CHECK(list.has_value());
	if (!list) {
		std::fprintf(stderr, "  %s\n", error.c_str());
		return;
	}
	CHECK(list->publicIp == "5.6.7.8" && list->defaultPort == 28908);
	CHECK(list->servers.size() == 2);
	if (list->servers.size() == 2) {
		CHECK(list->servers[0].ip == "10.0.0.1" && list->servers[0].port == 28908);
		CHECK(list->servers[0].fields.at("hostname") == "Inline" && list->servers[0].fields.at("numplayers") == "12");
		CHECK(list->servers[1].port == 0x7100 && list->servers[1].fields.at("hostname") == "Popular");
	}
	// A cut-off reply is incomplete, not wrong.
	reply.resize(reply.size() - 3);
	CHECK(!net::parseListReply(reply, challenge, {}, net::kSecretKey, &error) && error == "incomplete");
}

TEST(Net_BitStreamIsLsbFirst)
{
	net::BitWriter out;
	out.write(0xf, 4);  // packet type 15
	out.write(0x01, 8); // connection 1
	out.write(0x2a, 6);
	CHECK(out.data().size() == 3);
	CHECK(out.data()[0] == 0x1f && out.data()[1] == 0xa0 && out.data()[2] == 0x02);
	net::BitReader in(out.data().data(), out.data().size());
	CHECK(in.read(4) == 15 && in.read(8) == 1 && in.read(6) == 0x2a);
	uint32_t past = 0;
	CHECK(!in.read(past, 32) && in.bad());
}

TEST(Net_ConnectPacketLayout)
{
	net::ConnectRequest request;
	request.password = "secret";
	const auto packet = net::connectPacket(request);
	// 4 + 8 + 32 + 32 + 1 + 32 + 256 + 256 bits.
	CHECK(packet.size() == (621 + 7) / 8);
	net::BitReader in(packet.data(), packet.size());
	CHECK(in.read(4) == 1 && in.read(8) == 1); // 0x0068ddd1: the header id 1
	CHECK(in.read(32) == 0x1002 && in.read(32) == 0x1a007000 && in.read(1) == 0);
	in.read(32);
	CHECK(in.readText(32) == "secret" && in.readText(32) == "mods/bf2142");
}

TEST(Net_ConnectReplies)
{
	net::BitWriter accept;
	accept.write(2, 4);
	accept.write(0, 8);
	accept.write(5, 8);
	accept.write(123456, 32);
	accept.write(1, 1);
	const auto ok = net::readConnectReply(accept.data());
	CHECK(ok.outcome == net::ConnectResult::Outcome::Accepted && ok.connection == 5 && ok.serverClock == 123456);
	net::BitWriter refuse;
	refuse.write(3, 4);
	refuse.write(0, 8);
	refuse.write(0x11, 32);
	refuse.write(1, 1);
	refuse.writeText("Bad password", 32);
	const auto no = net::readConnectReply(refuse.data());
	CHECK(no.outcome == net::ConnectResult::Outcome::Refused && no.reason == 0x11 && no.message == "Bad password");
	CHECK(std::string(net::refusalReason(0x11)) == "wrong password");
}

TEST(Net_NotifySequences)
{
	net::NotifyState state;
	CHECK(state.receive(1, true) && state.lastReceived == 1 && state.receivedMask == 1);
	CHECK(!state.receive(1, true));         // repeated
	CHECK(state.receive(4, true));          // 2 and 3 missed
	CHECK(state.receivedMask == 0x9);       // 1 (three back) and 4
	CHECK(!state.receive(40, true));        // too far ahead
	CHECK(state.receive(5, false) && state.receivedMask == 0x12);
	// A pong carries our header and both clocks.
	const auto pong = net::pongPacket(3, state, 1000, 2000);
	net::ConnectedPacket packet;
	CHECK(net::readConnectedPacket(pong, packet));
	CHECK(static_cast<int>(packet.type) == 8 && packet.acknowledged == 5 && packet.mask == 0x12);
	CHECK(!packet.sequenced && packet.time == 1000 && packet.echo == 2000);
	// A ping (0x006a9bb0) is sequenced once we have sent data, as a pong is.
	CHECK(net::readConnectedPacket(net::pingPacket(3, state, 777), packet));
	CHECK(static_cast<int>(packet.type) == 7 && !packet.sequenced && packet.time == 777);
	state.sendSequence = 9;
	CHECK(net::readConnectedPacket(net::pingPacket(3, state, 778), packet));
	CHECK(packet.sequenced && packet.sequence == 9 && packet.time == 778);
}

TEST(Net_Md5)
{
	CHECK(net::md5Hex("") == "d41d8cd98f00b204e9800998ecf8427e");
	CHECK(net::md5Hex("The quick brown fox jumps over the lazy dog") == "9e107d9d372bb6826bd81d3542a419d6");
}

TEST(Net_CdKeyResponse)
{
	const std::string r = net::cdKeyResponse("KEY", "abcdefghi", 0x12345678);
	CHECK(r.size() == 72);
	CHECK(r.substr(0, 32) == net::md5Hex("KEY"));
	CHECK(r.substr(32, 8) == "12345678");
	CHECK(r.substr(40) == net::md5Hex("KEY" + std::to_string(0x12345678u % 0xffff) + "abcdefghi"));
}

TEST(Net_EventBlocks)
{
	// A challenge as a live server sent it (the payload after its length).
	const std::vector<uint8_t> challenge {0x06, 0x00, 0x01, 0x3c, 0xbd, 0x38, 0x38, 0xb9, 0x35, 0x39, 0x39, 0x34, 0x00, 0x00};
	const net::EventBlock block = net::readEventBlock(challenge);
	CHECK(!block.inputPresent && block.present && block.sequence == 0 && block.complete);
	CHECK(block.events.size() == 1);
	if (!block.events.empty()) {
		CHECK(block.events[0].type == net::kCdKeyChallenge && block.events[0].challenge == "xzqprkrrh");
	}
	// Our answer: event 2 with the response, the mixed value, the build and the profile.
	const auto payload = net::cdKeyResponsePayload(3, std::string(72, 'a'), 7, 0xffffffff);
	net::BitReader in(payload.data(), payload.size());
	CHECK(in.read(1) == 0 && in.read(1) == 1 && in.read(8) == 1 && in.read(5) == 3 && in.read(1) == 0);
	CHECK(in.read(7) == net::kCdKeyResponse);
	CHECK(in.readText(73) == std::string(72, 'a'));
	CHECK(in.read(32) == 7 && in.read(32) == net::kBuild && in.read(32) == 0xffffffff);
}

TEST(Net_EventBlockAfterInput)
{
	// A client's payload: the input block with two moves, then events the
	// handshake reader didn't know (a PostRemote, a SelectKit) after a data
	// block start; all decode now.
	net::BitWriter out;
	net::InputBlock input;
	input.present = true;
	input.value9 = 200;
	net::PlayerInput pi;
	pi.set(net::kPIThrottle, 1);
	input.moves = {pi.toMove(41), pi.toMove(42)};
	net::writeInputBlock(out, input);
	net::ReliableEventBlock events;
	events.sequence = 5;
	events.events = {net::makeDataBlockStart(8, 3), net::makePostRemote(net::kMsgNetworkCategory, net::kNeLightRenderReady),
		net::makeSelectKit(2)};
	net::writeEventBlock(out, &events);
	const net::EventBlock block = net::readEventBlock(out.data());
	CHECK(block.inputPresent && block.input.moves.size() == 2 && block.input.value9 == 200);
	CHECK(block.present && block.sequence == 5 && block.complete);
	CHECK(block.events.size() == 3);
	if (block.events.size() == 3) {
		CHECK(block.events[0].type == net::kDataTransfer && block.events[0].transferStart);
		CHECK(block.events[0].transferType == 8 && block.events[0].transferSize == 3);
		net::PostRemoteInfo post;
		CHECK(net::parsePostRemote(block.events[1].event, post) && post.category == 6 && post.id == 0x10);
		CHECK(block.events[2].type == net::kEvSelectKit && block.events[2].event.u(0) == 2);
	}
	// A cut payload is incomplete, not misread.
	std::vector<uint8_t> cut = out.data();
	cut.resize(cut.size() - 2);
	CHECK(!net::readEventBlock(cut).complete);
}

TEST(Net_EndOfRoundData)
{
	net::RemoteWorld::EndOfRoundData data;
	data.text = "eor\tdata\nplayer\t1\t2\t3";
	data.endOfRoundDelay = 15;
	data.players = {{3, 12, 40, 7, 1234, -20, 500}, {0, 0, -1, 32767, -32767, 5, 0}};
	const std::string block = net::RemoteWorld::encodeEndOfRoundData(data);
	// The sizes lead (0x0059cbc0): the text's, then the compressed one's.
	net::BitReader in(reinterpret_cast<const uint8_t*>(block.data()), block.size());
	CHECK(in.read(32) == data.text.size());
	const uint32_t compressed = in.read(32);
	CHECK(compressed > 0 && block.size() * 8 >= 64 + compressed * 8 + 32 + 8 + 2 * (8 + 6 * 16));
	net::RemoteWorld::EndOfRoundData back;
	CHECK(net::RemoteWorld::decodeEndOfRoundData(block, back));
	CHECK(back.text == data.text && back.endOfRoundDelay == 15 && back.players.size() == 2);
	if (back.players.size() == 2) {
		CHECK(back.players[0].id == 3 && back.players[0].kills == 12 && back.players[0].skillScore == 40);
		CHECK(back.players[0].deaths == 7 && back.players[0].score == 1234 && back.players[0].teamworkScore == -20);
		CHECK(back.players[0].commanderScore == 500);
		CHECK(back.players[1].deaths == 32767 && back.players[1].score == -32767 && back.players[1].skillScore == -1);
	}
	// Through the world as data block 8 (start, then 63-byte chunks).
	net::RemoteWorld world;
	net::RemoteWorld::EndOfRoundData got;
	CHECK(!world.endOfRoundData(got));
	world.apply(net::makeDataBlockStart(8, static_cast<uint32_t>(block.size())));
	for (size_t at = 0; at < block.size(); at += 63) {
		world.apply(net::makeDataBlockChunk(block.substr(at, 63)));
	}
	CHECK(world.endOfRoundData(got) && got.text == data.text && got.players.size() == 2);
	// A damaged block doesn't decode.
	std::string bad = block;
	bad[9] = static_cast<char>(bad[9] ^ 0x55);
	CHECK(!net::RemoteWorld::decodeEndOfRoundData(bad, got) || got.text != data.text);
}

TEST(Net_FeslMessages)
{
	// Encoding: big-endian type, id and whole length, lines, a closing NUL.
	const net::FeslMessage hello {net::kFeslSystem, 0xc0000001, {{"TXN", "Hello"}, {"TID", "1"}}};
	const auto bytes = net::encodeFesl(hello);
	CHECK(bytes.size() == 12 + 16 + 1);
	CHECK(std::memcmp(bytes.data(), "fsys\xc0\x00\x00\x01\x00\x00\x00\x1d", 12) == 0);
	CHECK(std::string(bytes.begin() + 12, bytes.end() - 1) == "TXN=Hello\nTID=1\n" && bytes.back() == 0);

	// Decoding a reply as OpenSpy sends it, split across reads, followed by
	// a second message.
	std::vector<uint8_t> stream = net::encodeFesl({net::kFeslAccount, 0x80000002,
		{{"TXN", "GetSubAccounts"}, {"TID", "3"}, {"subAccounts.[]", "2"}, {"subAccounts.0", "\"Sol%20One\""},
			{"subAccounts.1", "\"Two\""}}});
	const auto ping = net::encodeFesl({net::kFeslSystem, 0x80000000, {{"TXN", "Ping"}}});
	stream.insert(stream.end(), ping.begin(), ping.end());
	std::vector<uint8_t> buffer(stream.begin(), stream.begin() + 20);
	CHECK(net::takeFeslMessages(buffer).empty() && buffer.size() == 20);
	buffer.insert(buffer.end(), stream.begin() + 20, stream.end());
	const auto messages = net::takeFeslMessages(buffer);
	CHECK(messages.size() == 2 && buffer.empty());
	if (messages.size() == 2) {
		CHECK(messages[0].type == net::kFeslAccount && messages[0].txn() == "GetSubAccounts" && messages[0].number("TID") == 3);
		const auto soldiers = messages[0].list("subAccounts");
		CHECK(soldiers.size() == 2 && soldiers[0] == "Sol One" && soldiers[1] == "Two");
		CHECK(messages[1].txn() == "Ping" && !messages[1].isError());
	}
	CHECK(net::feslUnquote("\"Oct-21-2026%2012%3a00%3a00%20UTC\"") == "Oct-21-2026 12:00:00 UTC");

	bool bad = false;
	std::vector<uint8_t> junk {'f', 's', 'y', 's', 0, 0, 0, 0, 0, 0, 0, 3};
	CHECK(net::takeFeslMessages(junk, &bad).empty() && bad);
}

// The account pages' messages: values written as 0x008097d0 does, the
// replies' field errors (0x00801ac0), countries (0x00801c40), terms
// (0x004a0360), and OpenSpy's quirks (errorCode=182 for success, GetTos
// unencoded over several lines).
TEST(Net_FeslAccountMessages)
{
	CHECK(net::feslEscape("Tester") == "Tester");
	CHECK(net::feslEscape("a b") == "\"a b\"" && net::feslEscape("x,y") == "\"x,y\"");
	CHECK(net::feslEscape("50%=\"q\"\n") == "50%25%3d%22q%22%0a");
	CHECK(net::feslEscape(std::string("\x7f", 1)) == "%7f" && net::feslEscape("$000000000000") == "$000000000000");
	CHECK(net::feslUnquote(net::feslEscape("p%ss = \"w\", x")) == "p%ss = \"w\", x");
	CHECK(net::feslNumber("12") == 12 && net::feslNumber("-3") == -3 && net::feslNumber("$1f") == 31
		&& net::feslNumber("The specified email was invalid.") == 0 && net::feslNumber("7x") == 7);

	// An error with fields, as OpenSpy's SendCustomError sends one.
	net::FeslMessage error {net::kFeslAccount, 0x80000003,
		{{"TXN", "AddAccount"}, {"TID", "3"}, {"errorContainer", "[]"}, {"errorCode", "21"},
			{"errorContainer.0.fieldName", "Account.EmailAddress"}, {"errorContainer.0.fieldError", "The specified email was invalid."},
			{"errorContainer.1.fieldName", "Account.ScreenName"}, {"errorContainer.1.fieldError", "2"}}};
	CHECK(error.isError() && error.errorCode() == 21);
	const auto fields = error.fieldErrors();
	CHECK(fields.size() == 2 && fields[0].first == "Account.EmailAddress" && fields[0].second == 0 && fields[1].second == 2);
	// OpenSpy's AddSubAccount success.
	const net::FeslMessage made {net::kFeslAccount, 0x80000004, {{"TXN", "AddSubAccount"}, {"errorContainer", "[]"}, {"errorCode", "182"}}};
	CHECK(!made.isError() && made.fieldErrors().empty());

	// GetCountryList: no count, the age limits 18 and 13 unless given.
	const net::FeslMessage list {net::kFeslAccount, 0x80000005,
		{{"TXN", "GetCountryList"}, {"countryList.0.description", "\"United States\""}, {"countryList.0.ISOCode", "US"},
			{"countryList.1.description", "\"Sweden\""}, {"countryList.1.ISOCode", "SE"},
			{"countryList.1.parentalControlAgeLimit", "16"}, {"countryList.1.registrationAgeLimit", "12"},
			{"countryList.3.description", "\"After a gap\""}}};
	const auto countries = net::feslCountries(list);
	CHECK(countries.size() == 2);
	if (countries.size() == 2) {
		CHECK(countries[0].description == "United States" && countries[0].isoCode == "US"
			&& countries[0].parentalControlAgeLimit == 18 && countries[0].registrationAgeLimit == 13);
		CHECK(countries[1].parentalControlAgeLimit == 16 && countries[1].registrationAgeLimit == 12);
	}

	// GetTos as OpenSpy sends it (fsys, the file's lines in quotes) read
	// whole, then made text.
	std::vector<uint8_t> stream = net::encodeFesl({net::kFeslSystem, 0x80000006,
		{{"TXN", "GetTos"}, {"TID", "6"}, {"tos", "\"<html>\n<body x=1>Terms<br>Read <a href=\"http://a.b/c\">this</a>.\n</body>\"\n"}}});
	const auto tos = net::takeFeslMessages(stream);
	CHECK(tos.size() == 1);
	if (tos.size() == 1) {
		CHECK(tos[0].fields.size() == 3 && tos[0].number("TID") == 6);
		CHECK(net::feslTermsText(tos[0].text("tos")) == "Terms\nRead this ( http://a.b/c ) .");
	}
	CHECK(net::feslTermsText("A<b>B</b>C") == "ABC");
}

// RETRIEVE DETAILS' requests as the client writes them (0x00802110:
// SendAccountName, email; 0x00802150: SendPassword, name), and a request
// nobody answers: a timeout, logged with the fields sent.
TEST(Net_FeslRetrieveMessages)
{
	net::TcpListener listener;
	CHECK(listener.listen(0));
	net::FeslClient client;
	std::vector<std::string> log;
	client.onLog = [&log](const std::string& line) { log.push_back(line); };
	CHECK(client.connect("127.0.0.1", listener.port(), 5, nullptr, false));
	net::TcpSocket server;
	CHECK(listener.accept(server, 2000));
	CHECK(!client.sendAccountName("first last@example.com", 100));
	CHECK(client.lastTimedOut() && client.connected());
	CHECK(!client.sendPassword("Tester", 100));
	std::vector<uint8_t> received;
	for (int i = 0; i < 10; ++i) {
		server.receiveFor(received, 50);
	}
	const auto messages = net::takeFeslMessages(received);
	CHECK(messages.size() == 2);
	if (messages.size() == 2) {
		CHECK(messages[0].type == net::kFeslAccount && messages[0].id == 0xc0000001);
		CHECK(messages[0].fields.size() == 3 && messages[0].txn() == "SendAccountName" && messages[0].get("TID") == "1"
			&& messages[0].get("email") == "\"first last@example.com\"");
		CHECK(messages[1].fields.size() == 3 && messages[1].txn() == "SendPassword" && messages[1].get("TID") == "2"
			&& messages[1].get("name") == "Tester");
	}
	CHECK(log.size() == 4);
	if (log.size() == 4) {
		CHECK(log[0] == "fesl: acct SendAccountName (TID 1) -> no reply in 100 ms");
		CHECK(log[1] == "fesl: acct SendAccountName (TID 1) sent: email=f***@example.com");
		CHECK(log[3] == "fesl: acct SendPassword (TID 2) sent: name=Tester");
	}
	CHECK(std::string(net::feslErrorName(142)) == "no account with that email");
	client.goodbye();
}

// The GhostManager's scoring (0x0057d300): moving, in view and near each
// add up to 1; nothing at or past the radius.
TEST(Net_GhostScore)
{
	net::GhostEye eye;
	eye.position = {0, 0, 0};
	eye.forward = {0, 0, 1};
	eye.radius = net::ghostScopeRadius(850);
	CHECK(eye.radius == 850 && net::ghostScopeRadius(100) == 500);
	// 425 m ahead, still: in view (cos 0 = 1 >= 1.1 x 0.5 x 4/3) and half way.
	CHECK(std::fabs(net::ghostScore(eye, {0, 0, 425}, {}) - 1.5f) < 1e-4f);
	// Behind, at 40 m/s (|v|^2 x 0.000625 = 1).
	CHECK(std::fabs(net::ghostScore(eye, {0, 0, -425}, {40, 0, 0}) - 1.5f) < 1e-4f);
	CHECK(net::ghostScore(eye, {0, 0, 850}, {}) == 0);
	CHECK(net::ghostScore(eye, {0, 0, 900}, {}, true) > 0); // LargerProjectileRadius 1000
}

// The heap (0x005823c0): new states first at 10000 with every mask set,
// the accumulated value of a dirty one grows until it's written (its masks
// cleared); an out-of-scope one goes (its kind 3) once written; always
// states keep 255 and their masks through a rescore.
TEST(Net_GhostScheduler)
{
	net::GhostScheduler g;
	g.setPriority(1, 1, false);
	g.setPriority(2, 2, false);
	g.setPriority(3, -1, false);
	CHECK(g.state(3)->always && g.state(1)->priority == net::kGhostNewPriority);
	CHECK(g.state(1)->masks == net::kGhostAllMasks);
	std::vector<uint16_t> q = g.queue();
	CHECK(q.size() == 3);
	for (uint16_t ghost : q) {
		g.written(ghost);
	}
	CHECK(g.queue().empty()); // nothing dirty
	CHECK(!g.state(1)->dirty());
	g.beginRescore();
	g.setPriority(1, 1, false);
	g.setPriority(2, 2, false);
	CHECK(g.state(3)->priority == net::kGhostAlwaysPriority);
	CHECK(!g.state(3)->dirty()); // the rescore sets no mask
	net::GhostMasks changed {};
	changed[0] = 0x4;
	g.markDirty(1, changed);
	changed[0] = 0;
	changed[2] = 0x100;
	g.markDirty(2, changed);
	CHECK(g.state(2)->masks[2] == 0x100 && g.state(2)->masks[0] == 0);
	q = g.queue();
	CHECK(q.size() == 2 && q[0] == 2 && q[1] == 1);
	g.written(2);
	CHECK(!g.state(2)->dirty());
	g.markDirty(2, changed);
	q = g.queue(); // 1 has 1 + 1, 2 has 2: equal, by id
	CHECK(q.size() == 2 && q[0] == 1);
	changed = {};
	changed[0] = 0x8;
	g.markDirty(1, changed, true); // a loss: ORed in, at 10000
	CHECK(g.state(1)->priority == net::kGhostNewPriority && g.state(1)->masks[0] == 0xc);
	// keepMax keeps a higher priority.
	g.setPriority(2, 0.03f, true);
	CHECK(g.state(2)->priority == 2);
	// Out of scope: queued, gone once written.
	g.beginRescore();
	q = g.queue();
	CHECK(std::find(q.begin(), q.end(), uint16_t {1}) != q.end());
	g.written(1);
	CHECK(!g.has(1) && g.has(3));
}

// The snapshot's comparison (slot 0x28): a field's bit when its value
// changes, a bit new to the mask, every bit when a field written whatever
// the mask changes (the player's squad leader bit).
TEST(Net_ChangedFields)
{
	net::NetworkableHints hints;
	hints.kind = net::NetworkableKind::Player;
	net::NetworkableState a;
	a.kind = net::NetworkableKind::Player;
	a.mask = 0x1 | 0x200 | 0x2000;
	a.player.alive = true;
	a.player.team = 1;
	a.player.squad = 2;
	const net::NetworkableFields first = net::networkableFields(hints, a);
	CHECK(net::changedFields({}, first) == a.mask);
	CHECK(net::changedFields(first, net::networkableFields(hints, a)) == 0);
	net::NetworkableState b = a;
	b.player.squad = 3;
	CHECK(net::changedFields(first, net::networkableFields(hints, b)) == 0x2000);
	b = a;
	b.mask |= 0x4000;
	b.player.rank = 4;
	CHECK(net::changedFields(first, net::networkableFields(hints, b)) == 0x4000);
	b = a;
	b.player.squadLeader = true;
	CHECK(net::changedFields(first, net::networkableFields(hints, b)) == a.mask);
}

// sv.demoQuality's rates (0x0057b3f0): 4 a second of 260 bytes and 40
// updates at 1, 20 of 4096 and 255 at 10.
TEST(Net_DemoQualityRates)
{
	const net::DemoRates low = net::demoRates(1), high = net::demoRates(10), mid = net::demoRates(5);
	CHECK(low.packetsPerSecond == 4 && low.packetBytes == 260 && low.maxUpdates == 40);
	CHECK(high.packetsPerSecond == 20 && high.packetBytes == 4096 && high.maxUpdates == 255);
	CHECK(mid.packetsPerSecond == 11 && mid.packetBytes == 1964 && mid.maxUpdates == 135);
	CHECK(net::demoRates(0).packetsPerSecond == 4 && net::demoRates(99).maxUpdates == 255);
}

// The demo connection's ghost states carry 13-bit lengths (0x00582a50).
TEST(Net_DemoGhostLengths)
{
	net::GamePayload payload;
	payload.ghosts.present = true;
	net::GhostUpdate u;
	u.kind = 1;
	u.ghost = 7;
	u.stateBits = 3000; // over 11 bits
	u.state.assign(375, 0xa5);
	payload.ghosts.updates.push_back(u);
	const std::vector<uint8_t> bytes = net::writeGamePayload(payload, net::kDemoGhostStateLengthBits);
	net::GamePayload back;
	CHECK(net::readGamePayload(bytes, back, net::kDemoGhostStateLengthBits) && back.complete);
	CHECK(back.ghosts.updates.size() == 1 && back.ghosts.updates[0].stateBits == 3000);
}

// The demo camera's keyframes (.bf2142cam, 0x005f8d30 / 0x005f91f0): a
// free frame's rotation and position, a follow frame's object; the reader
// drops a far position and takes an override as mode 0.
TEST(Net_DemoCameraFile)
{
	std::vector<net::CameraKeyframe> frames(3);
	frames[0].tick = 5;
	frames[0].position[1] = 12.5f;
	frames[1].tick = 6;
	frames[1].mode = 1;
	frames[1].followed = 42;
	frames[1].follow[4] = 3;
	frames[2].tick = 7;
	frames[2].mode = 1;
	frames[2].override = true;
	frames[2].position[0] = 1e6f;
	const std::vector<uint8_t> raw = net::encodeCameraKeyframes(frames);
	CHECK(raw.size() == (10 + 28) + (10 + 25) + (10 + 28));
	std::vector<net::CameraKeyframe> back;
	CHECK(net::decodeCameraKeyframes(raw, back) && back.size() == 3);
	CHECK(back[0].free() && back[0].position[1] == 12.5f && back[0].rotation[3] == 1);
	CHECK(!back[1].free() && back[1].followed == 42 && back[1].follow[4] == 3);
	CHECK(back[2].mode == 0 && back[2].position[0] == 0);
	const std::string path = "bf2142_test_camera.bf2142cam";
	CHECK(net::writeCameraFile(path, frames));
	CHECK(net::readCameraFile(path, back) && back.size() == 3 && back[1].followed == 42);
	std::remove(path.c_str());
	// A bare demo name goes under Demos/ (demo.recordDemo, 0x00432cc0), a
	// folder the install doesn't ship: the writers make it.
	const std::string demo = net::demoPath("bf2142_test_demos/e2e");
	CHECK(demo == "Demos/bf2142_test_demos/e2e.bf2142demo");
	const std::string nested = "bf2142_test_demos/sub/e2e-def.bf2142cam";
	CHECK(net::writeCameraFile(nested, frames));
	CHECK(net::readCameraFile(nested, back) && back.size() == 3);
	net::DemoWriter writer;
	CHECK(writer.open("bf2142_test_demos/sub/e2e.bf2142demo", net::DemoHeader {}));
	writer.close(0);
	std::remove(nested.c_str());
	std::remove("bf2142_test_demos/sub/e2e.bf2142demo");
	std::remove("bf2142_test_demos/sub");
	std::remove("bf2142_test_demos");
}
