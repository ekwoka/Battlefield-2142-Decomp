// The game protocol after the handshake (GameProtocol, RemoteWorld,
// GameClient), tested offline: layouts round-trip, and a loopback server
// built from the same decoded formats plays a short session with the
// client over UDP on 127.0.0.1.
#include "TestMain.h"

#include "Console/Console.h"
#include "IO/File/FileManager.h"
#include "Net/BitStream.h"
#include "Net/GameClient.h"
#include "Net/GameConnection.h"
#include "Net/GameProtocol.h"
#include "Net/GhostLayout.h"
#include "Net/Md5.h"
#include "Net/RemoteInput.h"
#include "Net/RemoteWorld.h"
#include "Net/Socket.h"
#include "World/Object.h"
#include "World/ObjectTemplateManager.h"
#include "World/WorldConsole.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <random>
#include <thread>

namespace net = dice::hfe::net;

namespace {

bool sameBits(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, size_t bits)
{
	for (size_t i = 0; i < bits; ++i) {
		const bool x = i / 8 < a.size() && (a[i / 8] >> (i % 8) & 1);
		const bool y = i / 8 < b.size() && (b[i / 8] >> (i % 8) & 1);
		if (x != y) {
			return false;
		}
	}
	return true;
}

} // namespace

// Scoped in, the gun sway's nudge went on the look after the zoom's look scale
// (0.106 on a sniper), under the 0.01 a move's look holds; the rest stayed in
// the pending look (GameClient::m_look), which the sway's test (|look| <
// |nudge|, 0x005e0da0) read as the mouse's, and the sway stopped. On the raw
// look the server's soldier scales (net::swayInput, 0x0058ac51) the sent look
// sways on, as much as the same sway unquantised.
TEST(NetGame_ScopedSwayReachesTheSentLook)
{
	const auto fresh = [] {
		dice::hfe::game::GunSway s;
		s.present = s.useZoom = true; // as_sni
		s.pitch.steps = 40;
		s.pitch.factor = 3;
		s.pitch.max = 7;
		s.pitch.smoothFactor = 0.005f;
		s.pitch.smoothMax = 0.5f;
		s.pitch.smoothThreshold = 2.4f;
		return s;
	};
	dice::hfe::game::GunSway client = fresh(), host = fresh();
	dice::hfe::game::Random clientRandom, hostRandom;
	float pending = 0, sent = 0, unquantised = 0;
	for (int tick = 0; tick < 150; ++tick) {
		net::PlayerInput input;
		input.set(net::kPIMouseLookY, pending); // no mouse: what the last moves left
		net::swayInput(client, clientRandom, input, true, false);
		pending = input.get(net::kPIMouseLookY);
		const net::PlayerMove move = input.toMove(tick);
		pending -= move.axis(net::kPIMouseLookY);
		sent += move.axis(net::kPIMouseLookY);
		float x = 0, y = 0;
		host.update(1.0f / 30.0f, true, false, false, x, y, [&hostRandom] { return std::max(hostRandom.unit(), 1e-7f); });
		unquantised += y;
	}
	if (std::fabs(sent - unquantised) >= 0.011f) {
		std::printf("sway sent %.4f, unquantised %.4f\n", sent, unquantised);
	}
	CHECK(std::fabs(unquantised) > 0.01f);
	CHECK(std::fabs(sent - unquantised) < 0.011f); // under one quantum
}

// The view's look, zoomed, goes out raw: the zoom's look scale taken out again,
// as the server's soldier puts it in (0x0058ac51).
TEST(NetGame_ZoomedLookIsSentRaw)
{
	dice::hfe::game::SoldierInput in;
	in.turn = 5 * 0.25f;
	in.aimPitch = -2 * 5 * 0.25f;
	const net::PlayerInput out = net::playerInputFrom(in, 0, 0.25f);
	CHECK(std::fabs(out.get(net::kPIMouseLookX) - 1.0f) < 1e-6f && std::fabs(out.get(net::kPIMouseLookY) - 2.0f) < 1e-6f);
}

TEST(NetGame_InputBlockLayout)
{
	net::PlayerInput input;
	input.set(net::kPIThrottle, 1.0f);
	input.set(net::kPIYaw, -0.5f);
	input.set(net::kPIFire, 1.0f);
	input.set(net::kPICrouch, 1.0f);
	input.set(net::kPINextItem, 1.0f); // id 48: the high trigger word
	const net::PlayerMove move = input.toMove(41);
	CHECK(move.axes[net::kPIThrottle] == 100 && move.axes[net::kPIYaw] == -50);
	CHECK(move.trigger(net::kPIFire) && move.trigger(net::kPICrouch) && move.trigger(net::kPINextItem));
	CHECK(!move.trigger(net::kPIUse));
	CHECK(move.triggersLow == (1u << 0 | 1u << 30) && move.triggersHigh == 1u << 8);

	net::InputBlock block;
	block.present = true;
	block.value9 = 300;
	block.moves = {move, input.toMove(42)};
	net::BitWriter out;
	net::writeInputBlock(out, block);
	// 1 + 4 + 9 + 32 + 2 x (6 x 16 + 32 + 11 + 1) bits.
	CHECK(out.bits() == 1 + 4 + 9 + 32 + 2 * 140);
	net::BitReader in(out.data().data(), out.data().size());
	CHECK(in.read(1) == 1 && in.read(4) == 2 && in.read(9) == 300);
	CHECK(in.readSigned(32) == 41);
	CHECK(in.read(1) == 1 && in.read(15) == 50); // yaw -0.5
	net::BitReader again(out.data().data(), out.data().size());
	net::InputBlock read;
	CHECK(net::readInputBlock(again, read) && read.present && read.moves.size() == 2);
	if (read.moves.size() == 2) {
		CHECK(read.moves[1].index == 42 && read.moves[1].axes == move.axes);
		CHECK(read.moves[0].triggersLow == move.triggersLow && read.moves[0].triggersHigh == move.triggersHigh);
	}
}

TEST(NetGame_EveryEventLayoutRoundTrips)
{
	// Each registered type read from random bits writes back the same bits.
	std::mt19937 random(1234);
	int decoded = 0;
	for (uint32_t type = 0; type < net::kEventTypeCount + 2; ++type) {
		net::BitWriter source;
		source.write(type, 7);
		for (int i = 0; i < 256; ++i) {
			source.write(random(), 32);
		}
		net::BitReader in(source.data().data(), source.data().size());
		net::GameEvent event;
		const bool ok = net::readGameEvent(in, event);
		CHECK(ok == (net::gameEventName(type) != nullptr));
		if (!ok) {
			continue;
		}
		++decoded;
		net::BitWriter back;
		CHECK(net::writeGameEvent(back, event));
		CHECK(back.bits() == in.position());
		CHECK(sameBits(back.data(), source.data(), in.position()));
	}
	CHECK(decoded == 69);
	CHECK(std::string(net::gameEventName(net::kEvCreateObject)) == "CreateObject");
	CHECK(net::gameEventName(0x12) == nullptr && net::gameEventName(0x35) == nullptr);
}

TEST(NetGame_LiveChallengePayload)
{
	// The challenge a live server sent (the payload after its length): no
	// input, one event block, no ghosts.
	const std::vector<uint8_t> challenge {0x06, 0x00, 0x01, 0x3c, 0xbd, 0x38, 0x38, 0xb9, 0x35, 0x39, 0x39, 0x34, 0x00, 0x00};
	net::GamePayload payload;
	CHECK(net::readGamePayload(challenge, payload) && payload.complete);
	CHECK(!payload.input.present && payload.hasEvents && payload.events.sequence == 0 && !payload.ghosts.present);
	CHECK(payload.events.events.size() == 1);
	if (!payload.events.events.empty()) {
		const net::GameEvent& e = payload.events.events[0];
		CHECK(e.type == net::kEvChallenge && e.text(0).substr(0, 9) == "xzqprkrrh");
	}
}

TEST(NetGame_TypedEvents)
{
	net::CreateObjectInfo object;
	object.templateId = 1234;
	object.ghost = 77;
	object.team = 2;
	object.hasPosition = true;
	object.position = {1.5f, -2.0f, 300.25f};
	net::BitWriter out;
	CHECK(net::writeGameEvent(out, net::makeCreateObject(object)));
	// 7 + 32 + 16 + 2 + 1 + 1 + 96 + 1 bits.
	CHECK(out.bits() == 7 + 32 + 16 + 2 + 1 + 1 + 96 + 1);
	net::BitReader in(out.data().data(), out.data().size());
	net::GameEvent e;
	net::CreateObjectInfo back;
	CHECK(net::readGameEvent(in, e) && net::parseCreateObject(e, back));
	CHECK(back.templateId == 1234 && back.ghost == 77 && back.team == 2 && back.hasPosition && !back.hasRotation);
	CHECK(back.position.z == 300.25f);

	net::CreatePlayerInfo player;
	player.id = 9;
	player.team = 1;
	player.name = "Sol";
	player.profileId = -1;
	net::CreatePlayerInfo p;
	CHECK(net::parseCreatePlayer(net::makeCreatePlayer(player), p) && p.id == 9 && p.name == "Sol" && !p.remote && !p.ai);
	// 0x0050a7c0: team 3, the spawn group 4, remote 1, id 8, object 16,
	// 16, then the bot bit (player vtable 0x68).
	player.remote = true;
	player.ai = true;
	player.spawnGroup = 5;
	{
		net::BitWriter w;
		CHECK(net::writeGameEvent(w, net::makeCreatePlayer(player)));
		net::BitReader r(w.data().data(), w.data().size());
		CHECK(r.read(7) == net::kEvCreatePlayer && r.read(3) == 1 && r.read(4) == 5 && r.read(1) == 1 && r.read(8) == 9);
		r.read(32);
		CHECK(r.read(1) == 1);
		net::BitReader again(w.data().data(), w.data().size());
		net::GameEvent ev;
		CHECK(net::readGameEvent(again, ev) && net::parseCreatePlayer(ev, p) && p.ai && p.remote && p.spawnGroup == 5);
	}

	// KilledBy as 0x0050d750 writes it: the attacker, the victim, has
	// attacker, an id, two template values, the armor byte, the position
	// (mode 0: three floats), the damage in 10 bits.
	{
		net::BitWriter w;
		w.write(net::kEvKilledBy, 7);
		w.write(5, 8);
		w.write(2, 8);
		w.write(1, 1);
		w.write(300, 16);
		w.write(0x1111, 32);
		w.write(0x2222, 32);
		w.write(7, 8);
		w.write(0, 2);
		for (float f : {10.0f, 20.0f, -30.0f}) {
			uint32_t bits;
			std::memcpy(&bits, &f, 4);
			w.write(bits, 32);
		}
		w.write(1023, 10);
		net::BitReader r(w.data().data(), w.data().size());
		net::GameEvent ev;
		net::KilledByInfo k;
		CHECK(net::readGameEvent(r, ev) && net::parseKilledBy(ev, k));
		CHECK(k.attacker == 5 && k.victim == 2 && k.hasAttacker && k.object == 300 && k.value1 == 0x1111 && k.value2 == 0x2222);
		CHECK(k.armorValue == 7 && k.position.x == 10.0f && k.position.z == -30.0f && std::fabs(k.damage - 100.0f) < 0.01f);
	}

	// The move's last bit (0x00590650): pitch and roll from a device axis.
	{
		net::PlayerInput input;
		CHECK(input.toMove(1).axisPitchRoll);
		input.axisPitchRoll = false;
		CHECK(!input.toMove(1).axisPitchRoll);
	}
	// Connection types (0x00928408, 0x004b3df0): 10 packets a second for
	// type 0, a tick's 30 for the others.
	CHECK(net::clientSendRate(0) == 10 && net::clientSendRate(1) == 30 && net::clientSendRate(4) == 30);
	CHECK(net::kConnectionRates[5].serverMaxBytes == 640 && net::kConnectionRates[2].serverPacketsPerSecond == 10);

	net::PostRemoteInfo post;
	CHECK(net::parsePostRemote(net::makePostRemote(6, net::kNeSelectSpawnGroup, net::int32Payload(4)), post));
	CHECK(post.category == 6 && post.id == 6 && post.payloadInt() == 4);

	net::ChatMessage chat;
	chat.channel = 1;
	chat.player = 4;
	chat.text = "hello there";
	const std::string block = net::encodeChat(chat);
	CHECK(block.size() == 11 + 12);
	net::ChatMessage decoded;
	CHECK(net::decodeChat(block, decoded) && decoded.text == "hello there" && decoded.channel == 1
		&& decoded.source == 2 && decoded.player == 4);
	const auto events = net::stringBlockEvents(std::string(100, 'x'));
	CHECK(events.size() == 3 && events[0].u(0) == 1 && events[0].u(1) == 100 && events[2].text(0).size() == 37);

	const net::GameEvent kit = net::makeSelectKit(3, {5, -1, -1, 2});
	CHECK(kit.u(0) == 3 && kit.u(1) == 6 && kit.u(2) == 0 && kit.u(4) == 3);
}

TEST(NetGame_GhostBlockRoundTrip)
{
	net::GhostBlock ghosts;
	ghosts.present = true;
	ghosts.tick = 9000;
	net::ControlObjectRecord control;
	control.lastMove = 55;
	control.position = {100, 50, -25};
	control.ghost = 12;
	control.kit = 40; // the soldier's kit (0x00580830)
	control.rest = {0xab, 0x01};
	control.restBits = 9;
	ghosts.control = control;
	net::GhostUpdate update;
	update.kind = 1;
	update.ghost = 300;
	update.full = true;
	update.state = {0xff, 0x0f, 0x03};
	update.stateBits = 18;
	ghosts.updates.push_back(update);
	net::GhostUpdate removal;
	removal.kind = 3;
	removal.ghost = 301;
	ghosts.updates.push_back(removal);

	net::BitWriter out;
	net::writeGhostBlock(out, ghosts);
	net::BitReader in(out.data().data(), out.data().size());
	net::GhostBlock back;
	CHECK(net::readGhostBlock(in, back) && back.present && back.tick == 9000 && back.control);
	if (back.control) {
		CHECK(back.control->lastMove == 55 && back.control->ghost == 12 && back.control->kit == 40);
		CHECK(back.control->position.x == 100 && back.control->restBits == 9 && back.control->rest[0] == 0xab);
	}
	CHECK(back.updates.size() == 2);
	if (back.updates.size() == 2) {
		CHECK(back.updates[0].kind == 1 && back.updates[0].ghost == 300 && back.updates[0].stateBits == 18);
		CHECK(back.updates[0].state[2] == 0x03 && back.updates[1].kind == 3 && back.updates[1].ghost == 301);
	}
	CHECK(in.position() == out.bits());

	// The state length: 11 bits on a live connection (0x00582a50 with kind
	// 0), 13 in demos.
	net::GhostBlock big;
	big.present = true;
	net::GhostUpdate full;
	full.kind = 1;
	full.ghost = 5;
	full.state.assign(256, 0x5a);
	full.stateBits = 2047;
	big.updates.push_back(full);
	for (unsigned bits : {net::kGhostStateLengthBits, net::kDemoGhostStateLengthBits}) {
		net::BitWriter w;
		net::writeGhostBlock(w, big, bits);
		CHECK(w.bits() == 1 + 32 + 8 + 1 + 2 + 16 + 1 + bits + 2047);
		net::BitReader r(w.data().data(), w.data().size());
		net::GhostBlock b;
		CHECK(net::readGhostBlock(r, b, bits) && b.updates.size() == 1 && b.updates[0].stateBits == 2047);
	}
	CHECK(net::kGhostStateLengthBits == 11);
}

TEST(NetGame_RemoteWorldFromEvents)
{
	net::RemoteWorld world;
	world.setTemplateResolver([](uint32_t id) { return id == 7 ? std::string("us_light_tank") : std::string(); });
	net::CreatePlayerInfo me;
	me.id = 2;
	me.team = 1;
	me.name = "Me";
	world.apply(net::makeCreatePlayer(me));
	net::CreatePlayerInfo other;
	other.id = 5;
	other.team = 2;
	other.remote = true;
	other.name = "Other";
	world.apply(net::makeCreatePlayer(other));
	CHECK(world.localPlayer() == 2 && world.playerList().size() == 2);
	// The client's player manager keeps them in the order made (0x004b8b60),
	// whatever their ids: the scoreboard's ties go by it.
	{
		net::CreatePlayerInfo low;
		low.id = 1;
		low.team = 2;
		low.remote = true;
		low.name = "Low";
		world.apply(net::makeCreatePlayer(low));
		CHECK(world.player(2)->created < world.player(5)->created && world.player(5)->created < world.player(1)->created);
		net::GameEvent destroy;
		destroy.type = net::kEvDestroyPlayer;
		destroy.values = {1};
		world.apply(destroy);
		CHECK(world.playerList().size() == 2);
	}
	// HandlePickup (0x0050bfd0): player, the kit, the soldier (0x004bb350
	// asks the third for the kit holder interface 0xc49d).
	{
		net::GameEvent pickup;
		pickup.type = net::kEvHandlePickup;
		pickup.values = {2, 50, 60, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
		world.apply(pickup);
		CHECK(world.player(2)->soldierGhost == 60 && world.player(2)->alive);
		// The kit destroyed with no HandleDrop (its wearer killed in a seat).
		net::GameEvent destroy;
		destroy.type = net::kEvDestroyObject;
		destroy.values = {51};
		world.apply(destroy);
		CHECK(world.player(2)->kitGhost == 50);
		destroy.values = {50};
		world.apply(destroy);
		CHECK(world.player(2)->kitGhost == 0);
	}

	net::CreateObjectInfo tank;
	tank.templateId = 7;
	tank.ghost = 40;
	tank.hasPosition = true;
	tank.position = {1, 2, 3};
	world.apply(net::makeCreateObject(tank));
	net::CreateObjectInfo crowd;
	crowd.templateId = 9;
	crowd.ghost = 100;
	crowd.count = 3;
	world.apply(net::makeCreateObject(crowd));
	CHECK(world.objectList().size() == 4);
	CHECK(world.object(40) && world.object(40)->templateName == "us_light_tank" && world.object(102));

	net::GameEvent killed;
	killed.type = net::kEvPythonCommand;
	killed.values = {100, 0, 3, 2, 2, 5}; // type 100, (kind 2, victim 2, attacker 5)
	world.apply(killed);
	// The counters only: the kill line is KilledBy's (0x0050d520).
	CHECK(world.player(2)->deaths == 1 && world.player(5)->kills == 1 && world.takeKills().empty());
	net::GameEvent line;
	line.type = net::kEvKilledBy;
	line.values = {5, 2, 1, 0, 0x22, 0x11, 0, 0, 0, 0, 0, 0}; // weapon 0x22, vehicle 0x11
	{ // HostedGame::trackPlayers' layout survives the wire.
		net::BitWriter w;
		CHECK(net::writeGameEvent(w, line));
		net::BitReader r(w.data().data(), w.data().size());
		net::GameEvent back;
		net::KilledByInfo info;
		CHECK(net::readGameEvent(r, back) && net::parseKilledBy(back, info) && info.value1 == 0x22 && info.value2 == 0x11
			&& info.attacker == 5 && info.victim == 2 && info.hasAttacker);
	}
	world.apply(line);
	const auto lines = world.takeKills();
	CHECK(lines.size() == 1 && lines[0].victim == 2 && lines[0].attacker == 5 && lines[0].rawAttacker == 5
		&& !lines[0].selfDeath && lines[0].weaponTemplate == 0x22 && lines[0].vehicleTemplate == 0x11);

	// Unresolved killer bytes (0xfd/0xfe/0) stay in rawAttacker when !hasAttacker
	// (0x0075a6ba..0x0075a8d3), and kNePlayerDead byte 4 controls selfDeath (0x007518d0).
	for (uint8_t raw : {uint8_t(0xfd), uint8_t(0xfe), uint8_t(0)}) {
		net::GameEvent noKiller;
		noKiller.type = net::kEvKilledBy;
		noKiller.values = {raw, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
		world.apply(noKiller);
	}
	std::string deadSilent = net::int32Payload(2);
	deadSilent.resize(8, '\0');
	deadSilent[4] = '\0';
	world.apply(net::makePostRemote(net::kMsgNetworkCategory, net::kNePlayerDead, deadSilent));
	std::string deadMyself = net::int32Payload(2);
	deadMyself.resize(8, '\0');
	deadMyself[4] = '\1';
	world.apply(net::makePostRemote(net::kMsgNetworkCategory, net::kNePlayerDead, deadMyself));
	const auto extra = world.takeKills();
	CHECK(extra.size() == 4);
	CHECK(extra[0].attacker == -1 && extra[0].rawAttacker == 0xfd && !extra[0].selfDeath);
	CHECK(extra[1].attacker == -1 && extra[1].rawAttacker == 0xfe && !extra[1].selfDeath);
	CHECK(extra[2].attacker == -1 && extra[2].rawAttacker == 0 && !extra[2].selfDeath);
	CHECK(extra[3].victim == 2 && extra[3].selfDeath);

	net::GhostBlock ghosts;
	ghosts.present = true;
	ghosts.tick = 30;
	net::ControlObjectRecord control;
	control.ghost = 40;
	control.position = {9, 8, 7};
	ghosts.control = control;
	net::GhostUpdate removal;
	removal.kind = 3;
	removal.ghost = 100;
	ghosts.updates.push_back(removal);
	removal.ghost = 101; // a part of its tree: it has a parent (0x0057fce0 leaves it)
	ghosts.updates.push_back(removal);
	world.apply(ghosts);
	CHECK(world.object(40)->position.x == 9 && !world.object(100) && world.object(101) && world.serverTick() == 30);

	world.apply(net::makePostRemote(0, 1, net::int32Payload(1)));
	CHECK(world.gameState() == 1);
	net::GameEvent destroy;
	destroy.type = net::kEvDestroyObject;
	destroy.values = {40, 0};
	world.apply(destroy);
	CHECK(!world.object(40));
}

TEST(NetGame_SoldierInputMapping)
{
	dice::hfe::game::SoldierInput soldier;
	soldier.throttle = 1;
	soldier.fire = true;
	soldier.lieKey = true;
	soldier.selectItem = 2;
	const net::PlayerMove move = net::playerInputFrom(soldier).toMove(0);
	CHECK(move.axes[net::kPIThrottle] == 100 && move.trigger(net::kPIFire) && move.trigger(net::kPILie));
	CHECK(move.trigger(net::kPIWeaponSelect1 + 1) && !move.trigger(net::kPICrouch));
	// The wheel: c_PINextItem / c_PIPrevItem (48 / 49), each move's own.
	CHECK(!move.trigger(net::kPINextItem) && !move.trigger(net::kPIPrevItem));
	for (const int step : {1, -1}) {
		soldier.itemStep = step;
		const net::PlayerMove wheel = net::playerInputFrom(soldier).toMove(1);
		CHECK(wheel.trigger(net::kPINextItem) == (step > 0) && wheel.trigger(net::kPIPrevItem) == (step < 0));
		net::MoveInputState state;
		CHECK(net::soldierInputFromMove(wheel, state).itemStep == step);
	}
}

// PISprint (13) and PIAltSprint (12) in a move's trigger bits, there and
// back over the wire, each its own.
TEST(NetGame_SprintInputsRoundTrip)
{
	for (int keys = 0; keys < 4; ++keys) {
		dice::hfe::game::SoldierInput soldier;
		soldier.throttle = 1;
		soldier.sprint = (keys & 1) != 0;
		soldier.altSprint = (keys & 2) != 0;
		net::InputBlock block;
		block.present = true;
		block.moves = {net::playerInputFrom(soldier).toMove(7)};
		CHECK(block.moves[0].triggersLow == ((keys & 1 ? 1u << 5 : 0u) | (keys & 2 ? 1u << 4 : 0u)));
		net::BitWriter out;
		net::writeInputBlock(out, block);
		net::BitReader in(out.data().data(), out.data().size());
		net::InputBlock read;
		CHECK(net::readInputBlock(in, read) && read.moves.size() == 1);
		if (read.moves.size() != 1) continue;
		net::MoveInputState state;
		const auto seen = net::soldierInputFromMove(read.moves[0], state);
		CHECK(seen.sprint == soldier.sprint && seen.altSprint == soldier.altSprint);
		CHECK(seen.wantsSprint() == (keys != 0));
	}
}

// A move carries the raw lie key and the server toggles prone from it
// (0x005889d0): a press goes down, the release stays, a press gets up; the
// held key is the soldier's lieKey; the jump key from prone gets up (no jump).
TEST(NetGame_LieKeyToggledOnTheServer)
{
	using dice::hfe::game::SoldierPose;
	net::MoveInputState state;
	dice::hfe::game::SoldierInput in;
	const auto decode = [&](int i) {
		return net::soldierInputFromMove(net::playerInputFrom(in).toMove(i), state);
	};
	in.lieKey = true;
	dice::hfe::game::SoldierInput seen = decode(0);
	CHECK(seen.pose == SoldierPose::Prone && seen.lieKey);
	in.lieKey = false;
	seen = decode(1);
	CHECK(seen.pose == SoldierPose::Prone && !seen.lieKey);
	in.jump = true;
	seen = decode(2);
	CHECK(seen.pose == SoldierPose::Stand && !seen.jump && seen.jumpKey);
	in.jump = false;
	in.lieKey = true;
	decode(3);
	in.lieKey = false;
	CHECK(decode(4).pose == SoldierPose::Prone);
	in.lieKey = true;
	CHECK(decode(5).pose == SoldierPose::Stand);
}

// The aim's pitch decoded from the moves' MouseLookY (soldierInputFromMove):
// on foot it stops at the soldier's +-85 (0x005890a0 clamps the pitch
// +0x270 to (*0x00a68eb0)[1], 85), so looking down again after
// pulling past the top acts at once; in a seat it runs on (a driver's
// PIPitch is its change, Vehicles_RemoteMouseKeepsPitchingUp).
TEST(NetGame_MovePitchClampOnFootAndSeated)
{
	for (const bool seated : {false, true}) {
		net::MoveInputState state;
		state.seated = seated;
		float aim = 0, last = 0, seen = 0;
		const auto move = [&](float by, int i) {
			dice::hfe::game::SoldierInput in;
			in.aimPitch = aim += by;
			seen = net::soldierInputFromMove(net::playerInputFrom(in, last).toMove(i), state).aimPitch;
			last = in.aimPitch;
		};
		for (int i = 0; i < 150; ++i) {
			move(2.0f, i); // 300 degrees up
		}
		if (seated) {
			CHECK(seen > 250);
		} else {
			CHECK(std::fabs(seen - 85.0f) < 0.01f);
			move(-2.0f, 150); // and down again: it moves at once
			CHECK(seen < 84.0f && seen > 81.0f);
			for (int i = 0; i < 150; ++i) {
				move(-2.0f, 151 + i);
			}
			CHECK(std::fabs(seen + 85.0f) < 0.01f);
		}
	}
	// Out of the seat the next move brings a pitch run past 85 back in.
	net::MoveInputState state;
	state.seated = true;
	state.pitch = 3000;
	state.seated = false;
	CHECK(net::soldierInputFromMove(net::PlayerMove {}, state).aimPitch == 85.0f);
}

namespace {

// A game server speaking the decoded protocol to one client on 127.0.0.1.
class LoopbackServer {
public:
	bool start() { return m_socket.bind(0); }
	uint16_t port() const { return m_socket.port(); }

	// Handles what has arrived.
	void poll()
	{
		std::vector<uint8_t> datagram;
		net::UdpServerSocket::Address from;
		while (m_socket.receiveFrom(datagram, from, 0) > 0) {
			handle(datagram, from);
		}
	}

	// Sends a data packet with these events (one reliable block) and ghosts.
	void send(const std::vector<net::GameEvent>& events, const net::GhostBlock& ghosts = {})
	{
		net::GamePayload payload;
		if (!events.empty()) {
			payload.hasEvents = true;
			payload.events.sequence = m_blockSequence++ & 0x1f;
			payload.events.events = events;
		}
		payload.ghosts = ghosts;
		const std::vector<uint8_t> bytes = net::writeGamePayload(payload);
		m_sendSequence = (m_sendSequence + 1) & 0x3f;
		m_socket.sendTo(m_client, net::dataPacket(kConnection, m_sendSequence, m_notify, bytes));
	}

	bool accepted = false;
	int dropData = 0; // client data packets to lose
	std::vector<net::GameEvent> received;
	std::vector<net::InputBlock> inputs;
	int resentBlocks = 0;

private:
	static constexpr uint8_t kConnection = 7;

	void handle(const std::vector<uint8_t>& datagram, const net::UdpServerSocket::Address& from)
	{
		net::BitReader in(datagram.data(), datagram.size());
		const uint32_t type = in.read(4);
		in.read(8);
		if (type == 1) { // connect (checked as 0x00689d30 does: protocol and build)
			if (in.read(32) != net::kProtocol || in.read(32) != net::kBuild) {
				return;
			}
			m_client = from;
			net::BitWriter accept;
			accept.write(2, 4);
			accept.write(0, 8);
			accept.write(kConnection, 8);
			accept.write(123, 32);
			accept.write(0, 1);
			m_socket.sendTo(from, accept.data());
			return;
		}
		if (type == 4) {
			accepted = true;
			// The CD-key challenge (0x00509cc0).
			net::GameEvent challenge;
			challenge.type = net::kEvChallenge;
			challenge.bytes = {std::string("abcdefghi") + '\0', ""};
			send({challenge});
			return;
		}
		if (type == 7) {
			net::ConnectedPacket ping;
			net::readConnectedPacket(datagram, ping);
			m_socket.sendTo(from, net::pongPacket(kConnection, m_notify, ping.time, 999));
			return;
		}
		if (type != 15) {
			return;
		}
		net::ConnectedPacket packet;
		if (!net::readConnectedPacket(datagram, packet)) {
			return;
		}
		if (dropData > 0) {
			--dropData;
			return; // lost on the way: no notify, no events
		}
		if (!m_notify.receive(packet.sequence, true)) {
			return;
		}
		const size_t length = packet.payload[0] | packet.payload[1] << 8;
		const std::vector<uint8_t> payload(packet.payload.begin() + 2, packet.payload.begin() + 2 + length);
		net::GamePayload decoded;
		if (!net::readGamePayload(payload, decoded) || !decoded.complete) {
			return;
		}
		inputs.push_back(decoded.input);
		if (decoded.hasEvents) {
			resentBlocks += decoded.events.resent ? 1 : 0;
			if (decoded.events.sequence == m_nextBlock) {
				m_nextBlock = (m_nextBlock + 1) & 0x1f;
				received.insert(received.end(), decoded.events.events.begin(), decoded.events.events.end());
			}
		}
	}

	net::UdpServerSocket m_socket;
	net::UdpServerSocket::Address m_client;
	net::NotifyState m_notify;
	uint32_t m_sendSequence = 0;
	uint32_t m_blockSequence = 0;
	uint32_t m_nextBlock = 0;
};

bool runUntil(net::GameClient& client, LoopbackServer& server, const std::function<bool()>& done, int milliseconds = 3000)
{
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
	while (std::chrono::steady_clock::now() < deadline) {
		client.update();
		server.poll();
		if (done()) {
			return true;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}
	return false;
}

size_t countType(const std::vector<net::GameEvent>& events, uint32_t type)
{
	size_t n = 0;
	for (const net::GameEvent& e : events) {
		n += e.type == type ? 1 : 0;
	}
	return n;
}

} // namespace

// A server gone without its disconnect packet: the client gives up once
// it has been silent past the limit, instead of staying connected for good.
TEST(NetGame_SilentServerTimesOut)
{
	LoopbackServer server;
	CHECK(server.start());
	net::GameClient client;
	net::GameClientOptions options;
	options.cdKey = "TEST-KEY";
	CHECK(client.connect("127.0.0.1", server.port(), options));
	CHECK(runUntil(client, server, [&] { return client.state() == net::GameClient::State::Connected; }));
	client.setSilenceLimit(std::chrono::milliseconds(300));
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
	while (client.state() == net::GameClient::State::Connected && std::chrono::steady_clock::now() < deadline) {
		client.update(); // the server is no longer polled: silent
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	CHECK(client.state() != net::GameClient::State::Connected);
	CHECK(client.disconnectReason() == net::kDisconnectTimedOut);
}

TEST(NetGame_LoopbackSession)
{
	LoopbackServer server;
	CHECK(server.start());
	net::GameClient client;
	net::GameClientOptions options;
	options.cdKey = "TEST-KEY";
	CHECK(client.connect("127.0.0.1", server.port(), options));

	// Connect, get the challenge, answer it with the response and the connection type.
	CHECK(runUntil(client, server, [&] { return countType(server.received, net::kEvConnectionType) == 1; }));
	CHECK(client.state() == net::GameClient::State::Connected && server.accepted);
	CHECK(countType(server.received, net::kEvChallengeResponse) == 1);
	if (!server.received.empty() && server.received[0].type == net::kEvChallengeResponse) {
		const net::GameEvent& r = server.received[0];
		CHECK(r.text(0).size() == 73 && r.u(1) == net::kBuild && r.u(2) == 0xffffffff);
		const std::string response = r.text(0).substr(0, 72);
		CHECK(response.substr(0, 32) == net::md5Hex("TEST-KEY"));
	}

	// The level's state: settings, players, objects, a kill, a chat line, ghosts.
	std::vector<net::GameEvent> events;
	// Laid out as a live server sent them: the settings start with the
	// server's name; the map list is a count and (name, game mode, size).
	const char rawSettings[] = "\x0b\0Test Server\x01\0\0\0";
	const std::string settings(rawSettings, sizeof(rawSettings) - 1);
	events.push_back(net::makeDataBlockStart(0, static_cast<uint32_t>(settings.size())));
	events.push_back(net::makeDataBlockChunk(settings));
	const char rawMaps[] = "\x02\0\0\0\x0a\0suez_canal\x06\0gpm_cq\x40\0\x05\0minsk\x06\0gpm_cq\x20\0";
	const std::string maps(rawMaps, sizeof(rawMaps) - 1);
	events.push_back(net::makeDataBlockStart(5, static_cast<uint32_t>(maps.size())));
	events.push_back(net::makeDataBlockChunk(maps.substr(0, 20)));
	events.push_back(net::makeDataBlockChunk(maps.substr(20)));
	net::CreatePlayerInfo me;
	me.id = 3;
	me.team = 1;
	me.name = "Tester";
	events.push_back(net::makeCreatePlayer(me));
	net::CreatePlayerInfo enemy;
	enemy.id = 5;
	enemy.team = 2;
	enemy.remote = true;
	enemy.name = "Enemy";
	events.push_back(net::makeCreatePlayer(enemy));
	net::CreateObjectInfo soldier;
	soldier.templateId = 11;
	soldier.ghost = 100;
	soldier.team = 1;
	soldier.hasPosition = true;
	soldier.position = {10, 20, 30};
	events.push_back(net::makeCreateObject(soldier));
	events.push_back(net::makePostRemote(0, 1, net::int32Payload(1)));
	net::GameEvent kill;
	kill.type = net::kEvPythonCommand;
	kill.values = {100, 0, 3, 0, 3, 5};
	events.push_back(kill);
	net::ChatMessage line;
	line.player = 5;
	line.text = "gg";
	for (const net::GameEvent& e : net::stringBlockEvents(net::encodeChat(line))) {
		events.push_back(e);
	}
	net::GhostBlock ghosts;
	ghosts.present = true;
	ghosts.tick = 600;
	net::ControlObjectRecord control;
	control.ghost = 100;
	control.position = {11, 21, 31};
	ghosts.control = control;
	net::GhostUpdate update;
	update.kind = 1;
	update.ghost = 100;
	update.state = {0x55, 0x01};
	update.stateBits = 12;
	ghosts.updates.push_back(update);
	server.send(events, ghosts);

	const net::RemoteWorld& world = client.world();
	CHECK(runUntil(client, server, [&] { return world.serverTick() == 600; }));
	CHECK(world.localPlayer() == 3 && world.playerList().size() == 2);
	CHECK(world.player(5) && world.player(5)->name == "Enemy" && world.player(5)->kills == 1);
	CHECK(world.player(3) && world.player(3)->deaths == 1);
	CHECK(world.object(100) && world.object(100)->position.x == 11 && world.object(100)->updates == 1);
	CHECK(world.gameState() == 1 && world.serverName() == "Test Server");
	const auto mapList = world.mapList();
	CHECK(mapList.size() == 2);
	if (mapList.size() == 2) {
		CHECK(mapList[0].name == "suez_canal" && mapList[0].gameMode == "gpm_cq" && mapList[0].size == 64);
		CHECK(mapList[1].name == "minsk" && mapList[1].size == 32);
	}
	const auto strings = world.dataBlockStrings(5);
	CHECK(std::find(strings.begin(), strings.end(), "suez_canal") != strings.end());
	auto chat = client.world().takeChat();
	CHECK(chat.size() == 1 && chat[0].text == "gg" && chat[0].player == 5);

	// Requests, with the first packet carrying them lost: the block goes again.
	net::PlayerInput input;
	input.set(net::kPIThrottle, 1.0f);
	input.set(net::kPIFire, 1.0f);
	client.setInput(input);
	server.dropData = 1;
	client.selectTeam(2);
	client.selectKit(1);
	client.selectSpawnGroup(4);
	client.say("hello");
	CHECK(runUntil(client, server, [&] {
		server.send({}); // the server's packets carry its acknowledgements
		return countType(server.received, net::kEvStringBlock) >= 2;
	}));
	CHECK(client.blocksResent() >= 1 && server.resentBlocks >= 1);
	std::vector<net::PostRemoteInfo> posts;
	std::string chatBlock;
	for (const net::GameEvent& e : server.received) {
		net::PostRemoteInfo info;
		if (net::parsePostRemote(e, info) && (info.id == net::kNeSelectTeam || info.id == net::kNeSelectSpawnGroup)) {
			posts.push_back(info);
		}
		net::DataBlockChunk chunk;
		if (net::parseStringBlock(e, chunk) && !chunk.start) {
			chatBlock += chunk.bytes;
		}
	}
	CHECK(posts.size() == 2);
	if (posts.size() == 2) {
		CHECK(posts[0].category == 6 && posts[0].id == net::kNeSelectTeam && posts[0].payloadInt() == 2);
		CHECK(posts[1].id == net::kNeSelectSpawnGroup && posts[1].payloadInt() == 4);
	}
	CHECK(countType(server.received, net::kEvSelectKit) == 1);
	net::ChatMessage said;
	CHECK(net::decodeChat(chatBlock, said) && said.text == "hello" && said.source == 2 && said.player == 3);

	// The moves carry the input, the last three in each packet; none were
	// sent before the server made our player.
	CHECK(!server.inputs.empty() && !server.inputs.front().present);
	bool sawInput = false;
	for (const net::InputBlock& block : server.inputs) {
		CHECK(!block.present || (!block.moves.empty() && block.moves.size() <= 3));
		for (const net::PlayerMove& move : block.moves) {
			sawInput = sawInput || (move.axes[net::kPIThrottle] == 100 && move.trigger(net::kPIFire));
		}
	}
	CHECK(sawInput);

	// The level to load (data block 2), the objects sent (6/4), the
	// checksum (6/5) and the start (6/3): the client answers each as the
	// original does (0x004b5eb0, 0x004b6630).
	net::RemoteWorld::LevelInfo level;
	level.gameMode = "gpm_cq";
	level.levelDirectory = "Levels/";
	level.mapName = "suez_canal";
	level.maxPlayers = 64;
	const std::string levelBlock = net::RemoteWorld::encodeLevel(level);
	server.send({net::makeDataBlockStart(2, static_cast<uint32_t>(levelBlock.size())), net::makeDataBlockChunk(levelBlock),
		net::makePostRemote(6, net::kNeDatabaseComplete), net::makePostRemote(6, net::kNeReset, net::int32Payload(0x1234)),
		net::makePostRemote(6, net::kNeStartSimulation)});
	auto postCount = [&](uint32_t id) {
		size_t n = 0;
		for (const net::GameEvent& e : server.received) {
			net::PostRemoteInfo info;
			n += net::parsePostRemote(e, info) && info.category == 6 && info.id == id && info.payload.empty() ? 1 : 0;
		}
		return n;
	};
	CHECK(runUntil(client, server, [&] {
		server.send({});
		return countType(server.received, net::kEvConnectionType) == 2;
	}));
	CHECK(world.hasLevel() && world.level().mapName == "suez_canal" && world.level().maxPlayers == 64);
	CHECK(postCount(net::kNeLoadComplete) == 1 && postCount(net::kNeDatabaseComplete) == 1 && postCount(net::kNeReset) == 1);

	// Squads, the commander, votes and radio go as their own events.
	client.joinSquad(3);
	client.setPrivateSquad(3, true);
	client.applyForCommander();
	client.startVote(2, 5);
	client.radioMessage(1, 12);
	client.createSquad(4, "an overly long squad name of over 31 bytes");
	CHECK(runUntil(client, server, [&] {
		server.send({});
		return countType(server.received, net::kEvRadioMessage) == 1;
	}));
	for (const net::GameEvent& e : server.received) {
		if (e.type == net::kEvJoinSquad) {
			CHECK(e.u(0) == 1 && e.u(1) == 3 && e.u(2) == 3); // team, player, squad
		}
		if (e.type == net::kEvSetPrivateSquad) {
			CHECK(e.u(0) == 1 && e.u(1) == 3 && e.u(2) == 1);
		}
		if (e.type == net::kEvCommander) {
			CHECK(e.u(0) == net::GameClient::kCommanderApply && e.u(1) == 1 && e.i(2) == 3);
		}
		if (e.type == net::kEvVote) {
			CHECK(e.u(0) == 5 && e.u(6) == 3 && e.u(7) == 0 && e.u(8) == 2);
		}
		if (e.type == net::kEvRadioMessage) {
			// 0x004b2b60: the index, our player and team, the value, the channel, source 3.
			CHECK(e.u(0) == 12 && e.u(1) == 3 && e.u(2) == 1 && e.u(3) == 0 && e.u(4) == 1 && e.u(5) == 3);
		}
		if (e.type == net::kEvChangeSquadName) {
			// 0x0050d960: squad, team, our player id (the server joins it), at most 31 bytes.
			CHECK(e.u(0) == 4 && e.u(1) == 1 && e.u(2) == 3 && e.text(0) == "an overly long squad name of ov");
		}
	}
	CHECK(countType(server.received, net::kEvChangeSquadName) == 1);
	CHECK(countType(server.received, net::kEvJoinSquad) == 1 && countType(server.received, net::kEvCommander) == 1);
	CHECK(countType(server.received, net::kEvVote) == 1 && countType(server.received, net::kEvSetPrivateSquad) == 1);

	// Kicked: a disconnect packet ends the session.
	client.disconnect();
	CHECK(client.state() == net::GameClient::State::Disconnected && !client.update());
}

// The look's mouse movement adds up until a move takes it, as retail's
// PlayerInput per tick (0x00677b70: the mouse device hands each tick the
// movement over its time): a frame with no tick keeps its turn, a frame of
// several ticks sends it once, and what the x 100 truncation leaves goes in
// the next move. Before, each tick's move took the last frame's turn: a
// 144 Hz window lost most of it, T1's 330 ms frame sent one 55-degree turn
// in nine moves (985-995, all at 36398-36401 ms). The SelectKit goes only
// when the kit or unlocks change (0x004c1e30).
// The joined view's pitch on foot is the predicted soldier's with the look
// not yet sent on top: the window's own sum knew neither the server's
// recoil nor its clamp (T6: 4.6 degrees after one burst, 30 after several).
TEST(NetGame_ViewPitchIsThePredictedSoldiers)
{
	net::MoveInputState state;
	state.pitch = -9.3f; // a record's: looking down 9.3 degrees, the server's kicks in it
	net::PlayerInput up;
	up.set(net::kPIMouseLookY, -0.5f); // a move looking up 2.5 degrees
	CHECK(std::fabs(net::soldierInputFromMove(up.toMove(1), state).aimPitch - -6.8f) < 1e-4f);
	CHECK(std::fabs(net::predictedViewPitch(state.pitch, 0) - -6.8f) < 1e-4f);
	// The mouse moved down 1.5 degrees since (0.3 units held for the next move).
	CHECK(std::fabs(net::predictedViewPitch(state.pitch, 0.3f) - -8.3f) < 1e-4f);
	// The soldier's limit (0x005890a0).
	CHECK(net::predictedViewPitch(84, -1) == dice::hfe::game::kSoldierLookPitchLimit);
	CHECK(net::predictedViewPitch(-84, 1) == -dice::hfe::game::kSoldierLookPitchLimit);
}

TEST(NetGame_MouseLookAddsUpUntilAMove)
{
	LoopbackServer server;
	CHECK(server.start());
	net::GameClient client;
	CHECK(client.connect("127.0.0.1", server.port(), {}));
	CHECK(runUntil(client, server, [&] { return countType(server.received, net::kEvConnectionType) == 1; }));
	net::CreatePlayerInfo me;
	me.id = 3;
	me.team = 1;
	me.name = "Tester";
	server.send({net::makeCreatePlayer(me)});
	CHECK(runUntil(client, server, [&] { return client.world().localPlayer() == 3; }));
	client.sendOnTicks = true;
	std::vector<net::PlayerMove> sent;
	client.onMoveSent = [&sent](const net::PlayerMove& m) { sent.push_back(m); };

	net::PlayerInput frame;
	frame.set(net::kPIThrottle, 1.0f);
	frame.set(net::kPIMouseLookX, 1.0f);
	frame.set(net::kPIMouseLookY, -0.5f);
	for (int i = 0; i < 3; ++i) {
		client.setInput(frame); // three frames, no tick
	}
	// What the next move will turn (the view adds it to the predicted look).
	CHECK(std::fabs(client.pendingLook(0) - 3.0f) < 1e-5f && std::fabs(client.pendingLook(1) + 1.5f) < 1e-5f);
	client.simulatedTick();
	client.simulatedTick(); // a second tick in the same frame
	CHECK(sent.size() == 2);
	if (sent.size() == 2) {
		CHECK(sent[0].axes[net::kPIMouseLookX] == 300 && sent[0].axes[net::kPIMouseLookY] == -150);
		CHECK(sent[0].axes[net::kPIThrottle] == 100 && sent[1].axes[net::kPIThrottle] == 100); // held keys stay
		CHECK(sent[1].axes[net::kPIMouseLookX] == 0 && sent[1].axes[net::kPIMouseLookY] == 0);
	}
	// 0.375 a frame truncates to 37, the 0.005 left goes with the next.
	sent.clear();
	frame.set(net::kPIMouseLookY, 0);
	frame.set(net::kPIMouseLookX, 0.375f);
	client.setInput(frame);
	client.simulatedTick();
	client.setInput(frame);
	client.simulatedTick();
	CHECK(sent.size() == 2 && sent[0].axes[net::kPIMouseLookX] == 37 && sent[1].axes[net::kPIMouseLookX] == 38);
	CHECK(std::fabs(client.pendingLook(0)) < 1e-4f); // 0.75 sent in all
	// The tick's own changes before the move is packed (the gun sway): sent
	// with it, and its truncation kept for the next as the mouse's is.
	sent.clear();
	client.beforeMove = [](net::PlayerInput& in) { in.set(net::kPIMouseLookX, in.get(net::kPIMouseLookX) + 0.1f); };
	client.setInput(frame);
	client.simulatedTick();
	client.beforeMove = nullptr;
	CHECK(sent.size() == 1 && sent[0].axes[net::kPIMouseLookX] == 47);
	CHECK(std::fabs(client.pendingLook(0) - 0.005f) < 1e-4f);

	client.selectKit(2, {1, 0, 0, 0});
	client.selectKit(2, {1, 0, 0, 0}); // the same again: nothing
	client.selectKit(2, {1, 0, 2, 0}); // another unlock
	CHECK(runUntil(client, server, [&] {
		server.send({});
		return countType(server.received, net::kEvSelectKit) >= 2;
	}));
	CHECK(countType(server.received, net::kEvSelectKit) == 2);
}

// PlayerSpawned and PlayerDead (6/9, 6/10) name their player (0x004b6630
// cases 9 and 10): a retail server tells everyone of each bot's spawn, and
// they must not make our own player alive (T2: the living HUD, no spawn
// screen, while the bots spawned).
TEST(NetGame_PlayerSpawnedNamesItsPlayer)
{
	net::RemoteWorld world;
	net::CreatePlayerInfo me;
	me.id = 1;
	me.team = 2;
	me.name = "Me";
	world.apply(net::makeCreatePlayer(me));
	net::CreatePlayerInfo bot;
	bot.id = 255;
	bot.team = 2;
	bot.remote = true;
	bot.name = "Bot";
	world.apply(net::makeCreatePlayer(bot));
	CHECK(world.localPlayer() == 1);
	world.apply(net::makePostRemote(6, net::kNePlayerSpawned, net::int32Payload(255)));
	CHECK(world.player(255) && world.player(255)->alive);
	CHECK(world.player(1) && !world.player(1)->alive);
	world.apply(net::makePostRemote(6, net::kNePlayerSpawned, net::int32Payload(1)));
	CHECK(world.player(1)->alive);
	std::string dead = net::int32Payload(1);
	dead.append(4, '\0');
	world.apply(net::makePostRemote(6, net::kNePlayerDead, dead));
	CHECK(!world.player(1)->alive && world.player(255)->alive);
}

TEST(NetGame_NoServerAnswer)
{
	// A bound port that never answers: three tries, then NoAnswer.
	net::UdpServerSocket silent;
	CHECK(silent.bind(0));
	net::GameClient client;
	CHECK(client.connect("127.0.0.1", silent.port()));
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (client.update() && std::chrono::steady_clock::now() < deadline) {
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	CHECK(client.state() == net::GameClient::State::Failed);
	CHECK(client.connectResult().outcome == net::ConnectResult::Outcome::NoAnswer);
}

namespace {

// A server that accepts the connect and then sends nothing more (as two
// community servers did after our menu's second connection), or only
// answers pings with pongs.
struct MuteServer {
	net::UdpServerSocket socket;
	net::UdpServerSocket::Address client;
	bool accepted = false;
	bool pongs = false;
	uint32_t leaveReason = 0xffffffff; // the client's disconnect (type 5)
	size_t pings = 0;

	void pump(int milliseconds)
	{
		std::vector<uint8_t> datagram;
		net::UdpServerSocket::Address from;
		if (socket.receiveFrom(datagram, from, milliseconds) <= 0 || datagram.empty()) {
			return;
		}
		net::BitReader in(datagram.data(), datagram.size());
		const uint32_t type = in.read(4);
		in.read(8);
		if (type == 1 && !accepted) {
			accepted = true;
			client = from;
			net::BitWriter accept;
			accept.write(2, 4);
			accept.write(0, 8);
			accept.write(1, 8); // connection 1
			accept.write(12345, 32);
			accept.write(0, 1);
			socket.sendTo(from, accept.data());
		} else if (type == 5) {
			leaveReason = in.read(32);
		} else if (type == 7) {
			++pings;
			net::ConnectedPacket ping;
			if (pongs && net::readConnectedPacket(datagram, ping)) {
				socket.sendTo(from, net::pongPacket(0, net::NotifyState {}, ping.time, 1000));
			}
		}
	}
};

} // namespace

// Accepted, then nothing: the client says where the join stopped and
// times out once nothing came for its silence limit (the original's 10 s,
// 0x0068f280 -> event 10), never taking a level from anywhere else.
TEST(NetGame_JoinStallsAfterAccept)
{
	MuteServer server;
	CHECK(server.socket.bind(0));
	net::GameClient client;
	client.silenceLimitMs = 500;
	std::vector<net::GameClient::JoinStage> stages;
	client.onJoinStage = [&stages](net::GameClient::JoinStage stage, uint32_t, const std::string&) { stages.push_back(stage); };
	CHECK(client.connect("127.0.0.1", server.socket.port()));
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
	while (std::chrono::steady_clock::now() < deadline && !client.silent()) {
		client.update();
		server.pump(5);
	}
	CHECK(server.accepted && client.state() == net::GameClient::State::Connected);
	CHECK(client.silent());
	CHECK(client.joinStage() == net::GameClient::JoinStage::Accepted);
	CHECK(client.packetsReceived() == 0 && !client.world().hasLevel() && client.world().mapList().empty());
	CHECK(client.waitingFor().find("challenge") != std::string::npos);
	CHECK(stages.size() == 2 && stages[0] == net::GameClient::JoinStage::ConnectSent
		&& stages[1] == net::GameClient::JoinStage::Accepted);
	// Leaving says 0xd, as the game does (0x004b3890): a retail server
	// takes a disconnect's reason as its game's event code, and 0 is data.
	client.disconnect();
	for (int i = 0; i < 20 && server.leaveReason == 0xffffffff; ++i) {
		server.pump(20);
	}
	CHECK(server.leaveReason == net::kLeaveReason);
}

// Accepted, then only pongs: the connection is alive (no time-out) but
// the join never gets past the accept.
TEST(NetGame_JoinOnlyPongs)
{
	MuteServer server;
	server.pongs = true;
	CHECK(server.socket.bind(0));
	net::GameClient client;
	client.silenceLimitMs = 500;
	CHECK(client.connect("127.0.0.1", server.socket.port()));
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
	bool everSilent = false;
	while (std::chrono::steady_clock::now() < deadline) {
		client.update();
		server.pump(5);
		everSilent = everSilent || client.silent();
	}
	CHECK(server.accepted && server.pings > 3);
	CHECK(!everSilent && client.state() == net::GameClient::State::Connected);
	CHECK(client.joinStage() == net::GameClient::JoinStage::Accepted && client.packetsReceived() == 0);
	CHECK(!client.world().hasLevel());
}

// The server's settings, its map list and our player, then no level block
// (live: a community server's join from the menu, L2): the join is a
// failure that names the level as what it waited for, not a reason to
// load the map list's map.
TEST(NetGame_JoinWithMapListButNoLevelFails)
{
	LoopbackServer server;
	CHECK(server.start());
	net::GameClient client;
	net::GameClientOptions options;
	options.cdKey = "TEST-KEY";
	options.profileId = 1234;
	CHECK(client.connect("127.0.0.1", server.port(), options));
	CHECK(runUntil(client, server, [&] { return countType(server.received, net::kEvChallengeResponse) == 1; }));
	CHECK(client.joinFailure(false).find("waiting for") != std::string::npos);
	const char rawSettings[] = "\x0b\0Test Server\x01\0\0\0";
	const std::string settings(rawSettings, sizeof(rawSettings) - 1);
	const char rawMaps[] = "\x01\0\0\0\x0a\0suez_canal\x08\0gpm_coop\x10\0";
	const std::string maps(rawMaps, sizeof(rawMaps) - 1);
	net::CreatePlayerInfo me;
	me.id = 0;
	me.team = 2;
	me.name = "Tester";
	server.send({net::makeDataBlockStart(0, static_cast<uint32_t>(settings.size())), net::makeDataBlockChunk(settings),
		net::makeDataBlockStart(5, static_cast<uint32_t>(maps.size())), net::makeDataBlockChunk(maps),
		net::makeCreatePlayer(me)});
	CHECK(runUntil(client, server, [&] { return client.world().localPlayer() == 0 && !client.world().mapList().empty(); }));
	CHECK(client.world().serverName() == "Test Server" && !client.world().hasLevel());
	const std::string failure = client.joinFailure(true);
	CHECK(failure.find("no level") == 0);
	CHECK(failure.find("timed out") != std::string::npos);
	CHECK(failure.find("waiting for the level (data block 2)") != std::string::npos);
	// The level block ends the wait: no failure.
	net::RemoteWorld::LevelInfo level;
	level.gameMode = "gpm_coop";
	level.levelDirectory = "Levels/";
	level.mapName = "suez_canal";
	const std::string levelBlock = net::RemoteWorld::encodeLevel(level);
	server.send({net::makeDataBlockStart(2, static_cast<uint32_t>(levelBlock.size())), net::makeDataBlockChunk(levelBlock)});
	CHECK(runUntil(client, server, [&] { return client.world().hasLevel(); }));
	CHECK(client.joinFailure(true).empty());
}

// A spawn group's own networkable (0x00633270): CreateSpawnGroup's ghost
// (0x202 + n, here 515 as a retail server's first group) gets 37-bit
// updates of its team, flags and map place, never a CreateObject.
TEST(NetGame_SpawnGroupGhostState)
{
	net::SpawnGroupState full;
	full.mask = 0x3f;
	full.hasPoints = true;
	full.team = 2;
	full.unused14 = true;
	full.pointFlag = false;
	full.mapX = 54;
	full.mapZ = 131;
	full.value4c = 3;
	net::BitWriter w;
	net::writeSpawnGroupState(w, full);
	CHECK(w.bits() == 37);
	net::BitReader r(w.data().data(), w.data().size());
	r.limit(w.bits());
	net::SpawnGroupState back;
	CHECK(net::readSpawnGroupState(r, back) && r.position() == 37);
	CHECK(back.team == 2 && back.mapX == 54 && back.mapZ == 131 && back.value4c == 3 && back.hasPoints && back.unused14);

	net::RemoteWorld world;
	std::vector<std::string> problems;
	world.onProblem = [&problems](const std::string& category, const std::string& text) {
		problems.push_back(category + ": " + text);
	};
	net::SpawnGroupInfo group;
	group.id = 1;
	group.team = 1;
	group.mapX = 10;
	group.mapZ = 20;
	group.netId = 515;
	world.apply(net::makeCreateSpawnGroup(group));
	// Retail 0x10 supplies points while retail 0x08 marks the group inactive.
	// Exercise the wire bits directly, independently of the encoder.
	net::SpawnGroupState change;
	change.mask = 0x02 | 0x01;
	change.team = 2;
	change.mapX = 54;
	change.mapZ = 131;
	net::BitWriter cw;
	net::writeSpawnGroupState(cw, change);
	net::GhostBlock ghosts;
	ghosts.present = true;
	ghosts.tick = 10;
	net::GhostUpdate update;
	update.kind = 1;
	update.ghost = 515;
	update.state = cw.data();
	update.stateBits = cw.bits();
	ghosts.updates.push_back(update);
	world.apply(ghosts);
	CHECK(problems.empty());
	const auto& groups = world.spawnGroups();
	CHECK(groups.count(1) == 1);
	if (groups.count(1)) {
		const net::SpawnGroupInfo& g = groups.at(1);
		CHECK(g.team == 2 && g.mapX == 54 && g.mapZ == 131 && g.netId == 515);
	}
	CHECK(world.object(515) == nullptr);
	const auto updateFlag = [&](uint32_t tick, uint32_t mask, bool set) {
		net::BitWriter bits;
		bits.write(mask, 6);
		bits.write(set ? 1 : 0, 1);
		ghosts.tick = tick;
		ghosts.updates[0].state = bits.data();
		ghosts.updates[0].stateBits = bits.bits();
		world.apply(ghosts);
	};
	updateFlag(11, 0x10, true);
	CHECK(world.spawnGroup(1) && world.spawnGroup(1)->hasPoints && world.spawnGroup(1)->active);
	updateFlag(12, 0x08, true);
	CHECK(world.spawnGroup(1) && world.spawnGroup(1)->hasPoints && !world.spawnGroup(1)->active);
	updateFlag(13, 0x08, false);
	CHECK(world.spawnGroup(1) && world.spawnGroup(1)->hasPoints && world.spawnGroup(1)->active);
	updateFlag(14, 0x10, false);
	CHECK(world.spawnGroup(1) && !world.spawnGroup(1)->hasPoints && !world.spawnGroup(1)->active);
}

// Data block 2's level: the directory (GSLevelDirectory, "Levels/") and
// the map name make the folder (0x00515650; the client loads levelDir +
// mapName), as a retail server sends it.
TEST(NetGame_LevelPath)
{
	net::RemoteWorld::LevelInfo level;
	level.levelDirectory = "Levels/";
	level.mapName = "Suez_Canal";
	CHECK(level.path() == "Levels/Suez_Canal/" && level.name() == "Suez_Canal");
	level.levelDirectory = "levels/suez_canal/"; // an older recording of the rewrite's host
	CHECK(level.path() == "levels/suez_canal/" && level.name() == "suez_canal");
	// The signed 32s are a sign and 31 bits (0x0050a460): E2's block from a
	// retail server, "20 00 00 00 11 00 00 00 00" after the strings, is 16
	// players, commanders and ordinal 4.
	net::RemoteWorld::LevelInfo decoded;
	const std::string retail = std::string("\x08\x00gpm_coop\x07\x00Levels/\x0a\x00Suez_Canal", 31)
		+ std::string("\x20\x00\x00\x00\x11\x00\x00\x00\x00", 9);
	CHECK(net::RemoteWorld::decodeLevel(retail, decoded));
	CHECK(decoded.mapName == "Suez_Canal" && decoded.maxPlayers == 16 && decoded.commander && decoded.seed == 4);
	CHECK(decoded.path() == "Levels/Suez_Canal/");
}

// --- Ghost networkable state (Networkables.h)

namespace {

bool near(float a, float b, float eps) { return std::fabs(a - b) <= eps; }

net::GhostUpdate stateUpdate(uint16_t ghost, const net::NetworkableHints& hints, const net::Vec3f* reference,
	const net::NetworkableState& state)
{
	net::BitWriter bits;
	net::encodeNetworkable(bits, hints, reference, state);
	net::GhostUpdate update;
	update.kind = 1;
	update.ghost = ghost;
	update.state = bits.data();
	update.stateBits = bits.bits();
	return update;
}

} // namespace

TEST(NetGame_DeltaQuantization)
{
	// 0x006876c0 / 0x00687510: near the reference small fields, far floats.
	const net::Vec3f ref {100, 20, -50};
	for (const net::Vec3f v : {net::Vec3f {100.4f, 20.1f, -50.2f}, net::Vec3f {150, 22, -10}, net::Vec3f {900, 300, 700}}) {
		net::BitWriter out;
		net::writeDelta(out, net::DeltaTable::Wide, 0.0005f, v, &ref);
		net::BitReader in(out.data().data(), out.data().size());
		const net::Vec3f back = net::readDelta(in, net::DeltaTable::Wide, 0.0005f, ref);
		CHECK(near(back.x, v.x, 0.001f) && near(back.y, v.y, 0.001f) && near(back.z, v.z, 0.001f));
	}
	{
		// 0.4 m away at 0.5 mm is 800 steps: mode 3, 12 bits each.
		net::BitWriter out;
		net::writeDelta(out, net::DeltaTable::Wide, 0.0005f, {100.4f, 20, -50}, &ref);
		CHECK(out.bits() == 2 + 3 * 12);
		net::BitReader in(out.data().data(), out.data().size());
		CHECK(in.read(2) == 3);
	}
	{
		// Without a reference (0x0050d5b0): mode 0 and three floats.
		net::BitWriter out;
		net::writeDelta(out, net::DeltaTable::Wide, 0.0005f, {1, 2, 3}, nullptr);
		CHECK(out.bits() == 2 + 96);
	}
	{
		// 0x00687c20: mode 7 is the reference itself.
		net::BitWriter out;
		net::writeDelta3(out, 0.01f, ref, ref);
		CHECK(out.bits() == 3);
		net::BitReader in(out.data().data(), out.data().size());
		const net::Vec3f back = net::readDelta3(in, 0.01f, ref);
		CHECK(back.x == ref.x && back.z == ref.z);
		net::BitWriter small;
		net::writeDelta3(small, 0.01f, {0.5f, -0.25f, 0}, {});
		net::BitReader in2(small.data().data(), small.data().size());
		CHECK(in2.read(3) == 6); // 50 steps: 8 bits
	}
	{
		const net::Quat q {0.1f, 0.7f, -0.2f, 0.678f};
		net::BitWriter out;
		net::writeQuaternion(out, q, 14);
		CHECK(out.bits() == 56);
		net::BitReader in(out.data().data(), out.data().size());
		const net::Quat back = net::readQuaternion(in, 14);
		const float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
		CHECK(near(back.x, q.x / n, 0.002f) && near(back.y, q.y / n, 0.002f) && near(back.w, q.w / n, 0.002f));
	}
}

TEST(NetGame_NetworkableRoundTrips)
{
	const net::Vec3f ref {10, 0, 10};
	{
		net::NetworkableHints h;
		h.kind = net::NetworkableKind::SimpleObject;
		h.mobile = true;
		h.hasArmor = true;
		h.maxHitPoints = 700;
		h.wreckHitPoints = 100;
		net::NetworkableState s;
		s.mask = 0x1 | 0x2 | 0x4 | 0x8 | 0x10 | 0x1000;
		s.position = {12.5f, 3, 9};
		s.velocity = {4, 0, -1.5f};
		s.angularVelocity = {0, 0.5f, 0};
		s.orientation = {0, 0.3826834f, 0, 0.9238795f};
		s.health = 512;
		net::BitWriter out;
		net::encodeNetworkable(out, h, &ref, s);
		net::BitReader in(out.data().data(), out.data().size());
		net::NetworkableState back;
		CHECK(net::decodeNetworkable(in, h, ref, back) && back.complete && in.position() == out.bits());
		CHECK(back.hasPosition && near(back.position.x, 12.5f, 0.001f) && near(back.position.z, 9, 0.001f));
		CHECK(back.hasVelocity && near(back.velocity.x, 4, 0.002f) && near(back.velocity.z, -1.5f, 0.002f));
		CHECK(back.hasAngularVelocity && near(back.angularVelocity.y, 0.5f, 0.01f));
		CHECK(back.hasOrientation && near(back.orientation.y, 0.3826834f, 0.001f));
		CHECK(back.hasHealth && back.health == 512);
		// Hit points: 512 + 100 in 0..800, 10 bits.
		net::BitWriter bits;
		h.mobile = false;
		s.mask = 0x10;
		net::encodeNetworkable(bits, h, &ref, s);
		CHECK(bits.bits() == 25 + 1 + 10);
		// Without armor the writer sends no hit points (0x005ff5d0): the
		// state ends after the flag.
		net::NetworkableHints noArmor = h;
		noArmor.hasArmor = false;
		net::BitWriter none;
		net::encodeNetworkable(none, noArmor, &ref, s);
		CHECK(none.bits() == 26);
		net::BitReader in2(bits.data().data(), bits.data().size());
		CHECK(net::decodeNetworkable(in2, noArmor, ref, back) && back.complete && !back.hasHealth && in2.position() == 26);
	}
	{
		net::NetworkableHints h;
		h.kind = net::NetworkableKind::Soldier;
		h.soldierItemSlots = 6;
		net::NetworkableState s;
		s.mask = 0x1 | 0x2 | 0x4 | 0x10 | 0x40 | 0x100 | 0x2000;
		s.position = {11, 1.5f, 9.5f};
		s.velocity = {2, 0, 3};
		s.yaw = 90;
		s.pitch = -10;
		s.aimPitch = 30;
		s.health = 0.75f;
		s.weaponZoom = 1;
		net::BitWriter out;
		net::encodeNetworkable(out, h, &ref, s);
		net::BitReader in(out.data().data(), out.data().size());
		net::NetworkableState back;
		CHECK(net::decodeNetworkable(in, h, ref, back) && back.complete && in.position() == out.bits());
		CHECK(near(back.position.y, 1.5f, 0.002f) && near(back.velocity.z, 3, 0.01f));
		CHECK(back.hasAngles && near(back.yaw, 90, 0.2f) && near(back.pitch, -10, 0.05f) && near(back.aimPitch, 30, 0.05f));
		CHECK(near(back.health, 0.75f, 0.005f) && back.weaponZoom == 1);
		net::NetworkableHints unknownSlots = h;
		unknownSlots.soldierItemSlots = -1;
		net::BitReader in2(out.data().data(), out.data().size());
		CHECK(net::decodeNetworkable(in2, unknownSlots, ref, back) && !back.complete && near(back.yaw, 90, 0.2f));
	}
	{
		net::NetworkableHints h;
		h.kind = net::NetworkableKind::ControlPoint;
		net::NetworkableState s;
		s.mask = 0x3f;
		s.team = 2;
		s.cpNeutralStart = true;
		s.cpValues[0] = 0.5f;
		s.cpValues[1] = -1.0f;
		s.cpAllowTeam1 = true;
		s.cpValue = -1;
		net::BitWriter out;
		net::encodeNetworkable(out, h, nullptr, s);
		CHECK(out.bits() == 6 + 4 + 1 + 32 + 4 + 4 + 4);
		net::BitReader in(out.data().data(), out.data().size());
		net::NetworkableState back;
		CHECK(net::decodeNetworkable(in, h, ref, back) && back.complete);
		CHECK(back.team == 2 && back.cpNeutralStart && near(back.cpValues[0], 0.5f, 0.001f) && near(back.cpValues[1], -1, 0.001f));
		CHECK(back.cpAllowTeam1 && !back.cpAllowTeam2 && back.cpValue == -1);
	}
	{
		net::NetworkableHints h;
		h.kind = net::NetworkableKind::GenericProjectile;
		net::NetworkableState s;
		s.mask = 0x7;
		s.position = {30, 5, 30};
		s.orientation = {0.5f, 0.5f, 0.5f, 0.5f};
		s.hasVelocity = true;
		s.velocity = {1, 0, 0};
		net::BitWriter out;
		net::encodeNetworkable(out, h, &ref, s);
		net::BitReader in(out.data().data(), out.data().size());
		net::NetworkableState back;
		CHECK(net::decodeNetworkable(in, h, ref, back) && back.complete && in.position() == out.bits());
		CHECK(near(back.position.x, 30, 0.01f) && near(back.orientation.x, 0.5f, 0.002f) && near(back.velocity.x, 1, 0.01f));
	}
	{
		net::NetworkableHints h;
		h.kind = net::NetworkableKind::Player;
		net::NetworkableState s;
		s.mask = 0x1 | 0x2 | 0x8 | 0x100 | 0x200 | 0x40 | 0x10000 | 0x8000000;
		s.player.alive = true;
		s.player.spawnGroup = 3;
		s.player.score = -12;
		s.player.kills = 25;
		s.player.deaths = 7;
		s.player.teamwork = 14;
		s.player.teamKills = 1;
		s.player.ping = 87;
		s.player.team = 2;
		net::BitWriter out;
		net::encodeNetworkable(out, h, nullptr, s);
		net::BitReader in(out.data().data(), out.data().size());
		net::NetworkableState back;
		CHECK(net::decodeNetworkable(in, h, ref, back) && back.complete && in.position() == out.bits());
		const net::PlayerNetState& p = back.player;
		CHECK(p.alive && p.spawnGroup == 3 && p.score == -12 && p.kills == 25 && p.deaths == 7);
		CHECK(p.teamwork == 14 && p.teamKills == 1 && p.ping == 87 && p.team == 2);
	}
	{ // Player, 0x00596100's other fields: the kit (0x1000), the squad
	  // (0x2000, 5 bits), rank + 1 (0x4000, 6 bits), the spawn tick and
	  // man-down (0x20), the flag holder (0x400000), the squad leader (always)
	  // and the commander (0x8000000; then 6 bits and 4 bytes).
		net::NetworkableHints h;
		h.kind = net::NetworkableKind::Player;
		net::NetworkableState s;
		s.mask = 0x20 | 0x800 | 0x1000 | 0x2000 | 0x4000 | 0x400000 | 0x8000000;
		s.player.kit = 4;
		s.player.squad = 9;
		s.player.rank = 0; // sent as 1
		s.player.value294 = 200;
		s.player.spawnTick = 123456;
		s.player.manDown = true;
		s.player.flagHolder = true;
		s.player.squadLeader = true;
		s.player.commander = false;
		net::BitWriter out;
		net::encodeNetworkable(out, h, nullptr, s);
		// 30 mask, flag holder 1, spawn tick 32 + 1, 0x800 9, kit 5, squad 5,
		// rank 6, squad leader 1, commander 1 + 6 + 32 (a leader), the last bit.
		CHECK(out.bits() == 30 + 1 + 33 + 9 + 5 + 5 + 6 + 1 + 1 + 6 + 32 + 1);
		net::BitReader in(out.data().data(), out.data().size());
		net::NetworkableState back;
		CHECK(net::decodeNetworkable(in, h, ref, back) && back.complete && in.position() == out.bits());
		const net::PlayerNetState& p = back.player;
		CHECK(p.kit == 4 && p.squad == 9 && p.rank == 0 && p.value294 == 200);
		CHECK(p.hasSpawnTick && p.spawnTick == 123456 && p.manDown && p.hasFlagHolder && p.flagHolder);
		CHECK(p.squadLeader && p.hasCommander && !p.commander);
		// The rank goes out plus one (the reader takes one off, 0x005981a0).
		net::BitReader raw(out.data().data(), out.data().size());
		raw.read(31);
		raw.read(32);
		raw.read(20);
		CHECK(raw.read(6) == 1);
	}
	CHECK(net::networkableKindForTemplateType("PlayerControlObject") == net::NetworkableKind::SimpleObject);
	CHECK(net::networkableKindForTemplateType("PlayerControlObject", true) == net::NetworkableKind::PlayerControlObject);
	CHECK(net::networkableKindForTemplateType("Soldier") == net::NetworkableKind::Soldier);
	// 0x005bf200: hasMobilePhysics turns a DestroyableObject into a SimpleObject.
	CHECK(net::networkableKindForTemplateType("DestroyableObject") == net::NetworkableKind::DestroyableObject);
	CHECK(net::networkableKindForTemplateType("DestroyableObject", false, true) == net::NetworkableKind::SimpleObject);
}

// A soldier's aim pitch on the wire is the soldier's +0x270 itself, down
// positive: 0x0058a6d0 adds PIMouseLookY x 5 to it, a mouse moved down
// being positive (T6: the first look's moves summed +11.45 degrees of
// PIMouseLookY, the view looking down, and the record said +11.45). The
// game's aimPitch is up positive, so looking 11.45 degrees down goes up
// as the twist's +11.45 does (the same 12-bit field of +-90 degrees).
TEST(NetGame_SoldierAimPitchIsDownPositiveOnTheWire)
{
	const net::Vec3f ref {0, 0, 0};
	net::NetworkableHints h;
	h.kind = net::NetworkableKind::Soldier;
	h.soldierItemSlots = 6;
	const auto encoded = [&](uint32_t mask, float twist, float aimPitch) {
		net::NetworkableState s;
		s.mask = mask;
		s.pitch = twist;
		s.aimPitch = aimPitch;
		net::BitWriter out;
		net::encodeNetworkable(out, h, &ref, s);
		return out;
	};
	const net::BitWriter twist = encoded(0x4, 11.45f, 0), down = encoded(0x10, 0, -11.45f), up = encoded(0x10, 0, 11.45f);
	CHECK(twist.bits() == down.bits() && twist.bits() == up.bits());
	if (twist.bits() != down.bits() || twist.bits() != up.bits()) {
		return;
	}
	const auto differing = [](const net::BitWriter& a, const net::BitWriter& b) {
		net::BitReader ra(a.data().data(), a.data().size()), rb(b.data().data(), b.data().size());
		int n = 0;
		for (size_t i = 0; i < a.bits(); ++i) {
			n += ra.read(1) != rb.read(1);
		}
		return n;
	};
	CHECK(differing(twist, down) == 2); // only the mask's two bits: the field is the same +11.45
	CHECK(differing(twist, up) > 2);
	net::BitReader in(down.data().data(), down.data().size());
	net::NetworkableState back;
	CHECK(net::decodeNetworkable(in, h, ref, back) && near(back.aimPitch, -11.45f, 0.05f));
}

TEST(NetGame_RemoteWorldMovesGhosts)
{
	net::RemoteWorld world;
	net::NetworkableHints tankHints;
	tankHints.kind = net::NetworkableKind::SimpleObject;
	tankHints.mobile = true;
	world.setNetworkableHints([&](uint32_t id) {
		net::NetworkableHints h;
		if (id == 7) {
			h = tankHints;
		} else if (id == 8) {
			h.kind = net::NetworkableKind::Soldier;
		}
		return h;
	});
	net::CreateObjectInfo tank;
	tank.templateId = 7;
	tank.ghost = 40;
	tank.hasPosition = true;
	world.apply(net::makeCreateObject(tank));
	net::CreateObjectInfo soldier;
	soldier.templateId = 8;
	soldier.ghost = 41;
	world.apply(net::makeCreateObject(soldier));
	net::CreatePlayerInfo me;
	me.id = 1;
	me.name = "Me";
	me.object = 90; // the player's networkable ghost
	world.apply(net::makeCreatePlayer(me));
	CHECK(world.object(40)->kind == net::NetworkableKind::SimpleObject && world.object(41)->kind == net::NetworkableKind::Soldier);

	net::GhostBlock ghosts;
	ghosts.present = true;
	ghosts.tick = 10;
	net::ControlObjectRecord control;
	control.ghost = 41;
	control.position = {100, 5, 100};
	ghosts.control = control;
	const net::Vec3f reference = control.position;
	net::NetworkableState tankState;
	tankState.mask = 0x7;
	tankState.position = {120, 6, 95};
	tankState.velocity = {5, 0, 0};
	tankState.orientation = {0, 0.7071068f, 0, 0.7071068f};
	ghosts.updates.push_back(stateUpdate(40, tankHints, &reference, tankState));
	net::NetworkableHints soldierHints;
	soldierHints.kind = net::NetworkableKind::Soldier;
	net::NetworkableState soldierState;
	soldierState.mask = 0x3 | 0x40;
	soldierState.position = {100.5f, 5, 101};
	soldierState.yaw = -45;
	soldierState.health = 1;
	ghosts.updates.push_back(stateUpdate(41, soldierHints, &reference, soldierState));
	net::NetworkableHints playerHints;
	playerHints.kind = net::NetworkableKind::Player;
	net::NetworkableState playerState;
	playerState.mask = 0x8 | 0x100;
	playerState.player.score = 40;
	playerState.player.kills = 4;
	playerState.player.deaths = 2;
	playerState.player.ping = 60;
	ghosts.updates.push_back(stateUpdate(90, playerHints, nullptr, playerState));

	// Writing and reading the block back keeps everything.
	net::BitWriter block;
	net::writeGhostBlock(block, ghosts);
	net::BitReader in(block.data().data(), block.data().size());
	net::GhostBlock back;
	CHECK(net::readGhostBlock(in, back));
	world.apply(back);
	const net::RemoteObject* t = world.object(40);
	CHECK(t && t->decoded && near(t->position.x, 120, 0.001f) && near(t->velocity.x, 5, 0.002f));
	CHECK(t && t->hasOrientation && near(t->orientation.y, 0.7071068f, 0.001f));
	const net::RemoteObject* s = world.object(41);
	CHECK(s && near(s->position.z, 101, 0.002f) && s->hasAngles && near(s->yaw, -45, 0.2f) && near(s->health, 1, 0.01f));
	const net::RemotePlayer* p = world.player(1);
	CHECK(p && p->score == 40 && p->kills == 4 && p->deaths == 2 && p->ping == 60);
	CHECK(!world.object(90)); // a player's ghost is no object
	CHECK(s && s->ladder == 0);

	// On a ladder (0x20000: the ladder's id and the place on it), then off (0).
	for (const int ladder : {3, 0}) {
		net::GhostBlock next;
		next.present = true;
		next.tick = 11;
		next.control = control;
		net::NetworkableState climbing = soldierState;
		climbing.mask |= 0x20000;
		climbing.ladder = ladder;
		climbing.ladderPosition = 0.4f;
		next.updates.push_back(stateUpdate(41, soldierHints, &reference, climbing));
		net::BitWriter w;
		net::writeGhostBlock(w, next);
		net::BitReader r(w.data().data(), w.data().size());
		net::GhostBlock read;
		CHECK(net::readGhostBlock(r, read));
		world.apply(read);
		s = world.object(41);
		CHECK(s && s->ladder == ladder && near(s->ladderPosition, ladder ? 0.4f : 0.0f, 0.001f));
	}
}

namespace {

// Writes a state as the original writer does and reads it back; the reader
// must end where the writer did.
net::NetworkableState roundTrip(const net::NetworkableHints& h, const net::NetworkableState& s, const net::Vec3f& ref,
	size_t* bits = nullptr)
{
	net::BitWriter out;
	net::encodeNetworkable(out, h, &ref, s);
	if (bits) {
		*bits = out.bits();
	}
	net::BitReader in(out.data().data(), out.data().size());
	net::NetworkableState back;
	const bool ok = net::decodeNetworkable(in, h, ref, back);
	CHECK(ok && back.complete && in.position() == out.bits());
	return back;
}

} // namespace

// The networkables of a ghost's later groups (vehicle parts) and the
// SimpleObject / Soldier fields after the first ones, as the writers lay
// them out (0x006015a0, 0x00605170, 0x00608df0, 0x0060a000, 0x00609c60,
// 0x00603fe0, 0x00602b70, 0x006037a0, 0x00604d70, 0x00605650, 0x006044e0,
// 0x005ff5d0, 0x005fb8c0).
TEST(NetGame_PartNetworkablesRoundTrip)
{
	const net::Vec3f ref {100, 20, -50};
	size_t bits = 0;
	{ // RotationalBundle: a turret's yaw and pitch, its speeds, the ignore-parent rotation.
		net::NetworkableHints h;
		h.kind = net::NetworkableKind::RotationalBundle;
		h.maxSpeed = {2, 1.5f, 0};
		net::NetworkableState s;
		s.mask = 0x1 | 0x2 | 0x8 | 0x40 | 0x100 | 0x200;
		s.rotation[0] = 90;
		s.rotation[1] = -12.5f;
		s.rotationSpeed[0] = -20;
		s.excessInput = 10;
		s.parentOrientation = {0, 0.7071068f, 0, 0.7071068f};
		s.parentRotation[0] = 45;
		const net::NetworkableState b = roundTrip(h, s, ref, &bits);
		CHECK(bits == 12 + 12 + 12 + 12 + 16 + 12 + 4 * 14);
		CHECK(near(b.rotation[0], 90, 0.2f) && near(b.rotation[1], -12.5f, 0.2f) && b.rotation[2] == 0);
		CHECK(near(b.rotationSpeed[0], -20, 0.02f) && near(b.excessInput, 10, 0.002f));
		CHECK(near(b.parentRotation[0], 45, 0.2f) && near(b.parentOrientation.y, 0.7071068f, 0.002f));
		// The first step either side of 0 reads as 0 (0x00593c70 snaps |f| <= 2/max).
		net::BitWriter one;
		one.write(1, 12);
		one.write(2048, 12);
		net::BitReader in(one.data().data(), one.data().size());
		net::NetworkableState z;
		CHECK(net::decodeNetworkable(in, h, ref, z) && z.rotation[0] == 0);
	}
	{ // Spring: offset and velocity; newCar2's extra value.
		net::NetworkableHints h;
		h.kind = net::NetworkableKind::Spring;
		net::NetworkableState s;
		s.springPresent = true;
		s.springOffset = {0, -0.12f, 0};
		s.springVelocity = {0, 0.5f, 0};
		net::NetworkableState b = roundTrip(h, s, ref);
		CHECK(b.springPresent && near(b.springOffset.y, -0.12f, 0.002f) && near(b.springVelocity.y, 0.5f, 0.002f));
		h.springExtra = true;
		s.springExtra = -100;
		b = roundTrip(h, s, ref);
		CHECK(near(b.springExtra, -100, 0.01f));
		net::NetworkableState absent;
		roundTrip(h, absent, ref, &bits);
		CHECK(bits == 1);
	}
	{ // Engine: gear (numberOfGears sizes it), rotation, inputs; newCar2 rpm; helicopter angle of attack.
		net::NetworkableHints h;
		h.kind = net::NetworkableKind::Engine;
		h.engineGears = 5;
		h.engineType = 194; // c_ETNewCar2
		h.minRotation = {0, 0, -100};
		h.maxRotation = {0, 0, 300};
		h.minRpm = 800;
		h.maxRpm = 6000;
		net::NetworkableState s;
		s.mask = 0x2 | 0x4 | 0x20 | 0x200 | 0x400;
		s.gear = 3;
		s.engineRotation[1] = 150;
		s.engineInputs[0] = 1;
		s.engineDirection = -1;
		s.rpm = -3000;
		s.clutch = 0.5f;
		s.carGear = -1;
		const net::NetworkableState b = roundTrip(h, s, ref, &bits);
		CHECK(bits == 11 + 3 + 16 + 12 + 2 + 1 + 16 + 8 + 3);
		CHECK(b.gear == 3 && near(b.engineRotation[1], 150, 0.02f) && near(b.engineInputs[0], 1, 0.001f));
		CHECK(b.engineDirection == -1 && near(b.rpm, -3000, 0.1f) && near(b.clutch, 0.5f, 0.005f) && b.carGear == -1);
		h.engineType = 33; // c_ETHelicopter
		h.maxAngleOfAttack = 20;
		s.mask = 0x100;
		s.angleOfAttack = -8;
		CHECK(near(roundTrip(h, s, ref).angleOfAttack, -8, 0.01f));
	}
	{ // MechLegs, TargetObject, Item.
		net::NetworkableHints h;
		h.kind = net::NetworkableKind::MechLegs;
		net::NetworkableState s;
		s.mask = 7;
		s.legState = 9;
		s.legFlag2 = true;
		net::NetworkableState b = roundTrip(h, s, ref, &bits);
		CHECK(bits == 3 + 4 + 1 + 1 && b.legState == 9 && !b.legFlag1 && b.legFlag2);
		h.kind = net::NetworkableKind::TargetObject;
		s = {};
		s.mask = 7;
		s.position = {101, 21, -49};
		s.targetActive = true;
		s.targetValue = 200;
		b = roundTrip(h, s, ref);
		CHECK(near(b.position.x, 101, 0.001f) && b.targetActive && b.targetValue == 200);
		h.kind = net::NetworkableKind::Item;
		s = {};
		s.mask = 0x1a;
		s.itemValue = -77;
		s.itemActive = true;
		s.itemUnlock = 3;
		b = roundTrip(h, s, ref, &bits);
		CHECK(bits == 5 + 9 + 1 + 5 && b.itemValue == -77 && b.itemActive && b.itemUnlock == 3);
	}
	{ // Cameras.
		net::NetworkableHints h;
		h.kind = net::NetworkableKind::FreeCamera;
		net::NetworkableState s;
		s.mask = 7;
		s.position = {100.5f, 25, -50};
		s.orientation = {0, 0, 0, 1};
		s.cameraValue = -3;
		net::NetworkableState b = roundTrip(h, s, ref);
		CHECK(near(b.position.y, 25, 0.001f) && near(b.orientation.w, 1, 0.001f) && b.cameraValue == -3);
		h.kind = net::NetworkableKind::OverheadCamera;
		h.overheadRange = 50;
		s.mask = 0xf;
		s.cameraPan[0] = 25;
		s.cameraPan[1] = -50;
		s.cameraFlag = true;
		b = roundTrip(h, s, ref);
		CHECK(near(b.cameraPan[0], 25, 0.2f) && near(b.cameraPan[1], -50, 0.2f) && b.cameraFlag && b.cameraValue == -3);
	}
	{ // DestroyableWindowsBundle: numWindows bits, no mask.
		net::NetworkableHints h;
		h.kind = net::NetworkableKind::DestroyableWindowsBundle;
		h.windows = 6;
		net::NetworkableState s;
		s.windowBits = 0x2d;
		CHECK(roundTrip(h, s, ref, &bits).windowBits == 0x2d && bits == 6);
		h.windows = -1;
		net::BitReader in(nullptr, 0);
		net::NetworkableState b;
		CHECK(!net::decodeNetworkable(in, h, ref, b));
	}
	{ // A seat with weapons: the active weapons; without: the occupant's soldier state.
		net::NetworkableHints h;
		h.kind = net::NetworkableKind::PlayerControlObject;
		h.seatCameras = 2;
		net::NetworkableState s;
		s.mask = 0x1 | 0x2 | 0x8;
		s.seatWeapon[0] = 1;
		s.seatWeapon[1] = -1;
		s.seatDucking = true;
		net::NetworkableState b = roundTrip(h, s, ref, &bits);
		CHECK(bits == 4 + 4 + 4 + 1 && b.seatWeapon[0] == 1 && b.seatWeapon[1] == -1 && b.seatDucking);
		h.seatCameras = 0;
		auto soldier = std::make_shared<net::NetworkableState>();
		soldier->mask = 0x2 | 0x10 | 0x40;
		soldier->yaw = -45;
		soldier->aimPitch = 10;
		soldier->health = 0.5f;
		s = {};
		s.occupant = soldier;
		b = roundTrip(h, s, ref);
		CHECK(b.occupant && near(b.occupant->yaw, -45, 0.2f) && near(b.occupant->aimPitch, 10, 0.05f));
		CHECK(b.occupantBits > 0 && b.occupant && near(b.occupant->health, 0.5f, 0.005f));
		roundTrip(h, net::NetworkableState {}, ref, &bits);
		CHECK(bits == 11);
	}
	{ // DestroyableObject: hit points, a position and value, a bit per armored part.
		net::NetworkableHints h;
		h.kind = net::NetworkableKind::DestroyableObject;
		h.hasArmor = true;
		h.maxHitPoints = 300;
		h.wreckHitPoints = 50;
		h.armoredChildren = {false, false, true};
		h.armoredChildrenKnown = true;
		net::NetworkableState s;
		s.mask = 7;
		s.health = 120;
		s.position = {90, 20, -40};
		s.destroyValue = 40;
		s.childDamage = {8, 0, 8};
		const net::NetworkableState b = roundTrip(h, s, ref, &bits);
		CHECK(bits == 3 + 9 + (2 + 3 * 12) + 10 + 3);
		CHECK(b.health == 120 && near(b.position.x, 90, 0.01f) && near(b.destroyValue, 40, 0.1f));
		CHECK(b.childDamage == std::vector<int>({8, 0, 8}));
	}
	{ // SimpleObject: EMP, TeamChange, a vehicle's weapons and flags, its armored parts.
		net::NetworkableHints h;
		h.kind = net::NetworkableKind::SimpleObject;
		h.hasArmor = true;
		h.maxHitPoints = 1000;
		h.wreckHitPoints = 100;
		h.hasTeamChange = true;
		h.inVehicle = true;
		h.armoredChildren = {true, false};
		h.armoredChildrenKnown = true;
		net::NetworkableState s;
		s.mask = 0x2 | 0x10 | 0x20 | 0x40 | 0x1000 | 0x2000 | 0x80000 | 0x40000 | 0x100000 | 0x800000 | 0x1000000;
		s.position = {120, 22, -60};
		s.health = -40;
		s.empLevel = 7;
		s.changePoints = 200;
		s.spawnTeam = 2;
		s.seatWeapon[0] = 0;
		s.seatWeapon[2] = 4;
		s.vehicleValue = 9;
		s.ducking = true;
		s.childDamage = {5, 0};
		s.responseFlag = true;
		const net::NetworkableState b = roundTrip(h, s, ref, &bits);
		CHECK(bits == 26 + (2 + 3 * 20) + 11 + 4 + 8 + 2 + 4 + 4 + 5 + 1 + 4 + 1 + 1);
		CHECK(b.health == -40 && b.empLevel == 7 && b.changePoints == 200 && b.spawnTeam == 2);
		CHECK(b.seatWeapon[0] == 0 && b.seatWeapon[1] == -1 && b.seatWeapon[2] == 4 && b.vehicleValue == 9);
		CHECK(b.ducking && !b.vehicleFlag && b.childDamage == std::vector<int>({5, 0}) && b.responseFlag);
		// A parachute: its state instead of the weapons.
		h.parachute = true;
		s.mask = 0x8000;
		s.parachuteState = 5;
		CHECK(roundTrip(h, s, ref, &bits).parachuteState == 5 && bits == 26 + 4);
	}
	{ // Soldier: weapon zoom and fire state, lean, stamina, the weapon, a ladder; dead: the ragdoll.
		net::NetworkableHints h;
		h.kind = net::NetworkableKind::Soldier;
		h.soldierItemSlots = 8;
		net::NetworkableState s;
		s.mask = 0x80 | 0x20 | 0x800 | 0x8000 | 0x2000 | 0x4000 | 0x20000 | 0x100000;
		s.empLevel = 3;
		s.soldierValues[0] = 4;
		s.soldierValues[2] = 2;
		s.weaponZoom = 2;
		s.weaponFireState = 1;
		s.soldierBits = 0x4;
		s.soldierLean[0] = -25;
		s.stamina = 1;
		s.weapon = 6;
		s.ladder = 17;
		s.ladderPosition = 0.5f;
		s.vehicleValue = 3;
		net::NetworkableState b = roundTrip(h, s, ref, &bits);
		CHECK(bits == 21 + 4 + 6 + 3 + 2 + 3 + 10 + 1 + 5 + 4 + 2 + 9 + 12 + 5);
		CHECK(b.empLevel == 3 && b.soldierValues[0] == 4 && b.soldierValues[2] == 2 && b.weaponZoom == 2);
		CHECK(b.weaponFireState == 1 && b.soldierBits == 0x4 && near(b.soldierLean[0], -25, 0.1f) && b.stamina == 1);
		CHECK(b.weapon == 6 && b.ladder == 17 && near(b.ladderPosition, 0.5f, 0.001f) && b.vehicleValue == 3);
		s = {};
		s.mask = 0x10000 | 0x40;
		s.health = 0;
		s.position = {1, 2, 3};
		b = roundTrip(h, s, ref, &bits);
		CHECK(bits == 21 + 9 + 9 + 96 && b.ragdollBits == 96 && b.position.z == 3 && b.health == 0);
		// The four networked particles (ragdoll_net_boneEnable 15: bones 1,
		// 6, 15, 31): the first as floats, the others delta3 of 0.01 from
		// it (here 8-bit, 3 + 3 x 8 each); `position` is the second, the
		// middle particle.
		s.ragdollParticles = {{10, 5, 20}, {10.2f, 5.0f, 20.0f}, {10.0f, 5.5f, 20.1f}, {10.2f, 5.5f, 20.1f}};
		b = roundTrip(h, s, ref, &bits);
		CHECK(b.ragdollParticles.size() == 4 && b.ragdollBits == 96 + 3 * (3 + 3 * 8));
		CHECK(bits == 21 + 9 + 9 + b.ragdollBits);
		for (size_t i = 0; i < b.ragdollParticles.size() && i < 4; ++i) {
			// The writers truncate (0x006879d0): within one step of 0.01.
			CHECK(near(b.ragdollParticles[i].x, s.ragdollParticles[i].x, 0.0101f)
				&& near(b.ragdollParticles[i].y, s.ragdollParticles[i].y, 0.0101f)
				&& near(b.ragdollParticles[i].z, s.ragdollParticles[i].z, 0.0101f));
		}
		CHECK(near(b.position.x, 10.2f, 0.0101f) && near(b.position.y, 5.0f, 0.0101f));
	}
}

namespace {

net::GhostTemplateNode node(uint32_t id, const char* name, net::NetworkableKind kind, std::vector<net::GhostTemplateNode> children = {})
{
	net::GhostTemplateNode n;
	n.templateId = id;
	n.name = name;
	n.hints.kind = kind;
	n.children = std::move(children);
	return n;
}

// A buggy-like vehicle: the driver's PlayerControlObject (a SimpleObject
// networkable as the root), its engine, four wheels (unique springs) on two
// steering navs of the same template, a gunner's seat (a ghost of its own)
// with a turret of two RotationalBundles and a gun (no networkable), a
// camera of the same rotation settings as the turret base, and a projectile.
net::GhostTemplateNode buggy()
{
	using K = net::NetworkableKind;
	net::GhostTemplateNode root = node(1, "buggy", K::SimpleObject);
	root.controlObject = true;
	root.hints.mobile = true;
	root.hints.hasArmor = true;
	root.hints.maxHitPoints = 500;
	root.hints.wreckHitPoints = 50;
	root.hints.inVehicle = true;
	root.hints.armoredChildrenKnown = true;
	net::GhostTemplateNode engine = node(2, "buggy_engine", K::Engine);
	engine.hints.engineGears = 3;
	auto wheel = [&](uint32_t id, const char* name) {
		net::GhostTemplateNode w = node(id, name, K::Spring);
		w.unique = true;
		return w;
	};
	net::GhostTemplateNode navL = node(3, "buggy_nav", K::RotationalBundle, {wheel(4, "wheel_lf")});
	net::GhostTemplateNode navR = node(3, "buggy_nav", K::RotationalBundle, {wheel(5, "wheel_rf")});
	engine.children = {navL, navR, wheel(6, "wheel_lb"), wheel(7, "wheel_rb")};
	net::GhostTemplateNode base = node(10, "turret_base", K::RotationalBundle);
	base.groupKey = "rotationalbundle|turret";
	net::GhostTemplateNode gun = node(11, "turret_gun", K::Unknown); // GenericFireArm: none
	net::GhostTemplateNode shell = node(12, "turret_shell", K::GenericProjectile);
	shell.projectile = true;
	net::GhostTemplateNode barrel = node(13, "turret_barrel", K::RotationalBundle, {gun, shell});
	base.children = {barrel};
	net::GhostTemplateNode seat = node(20, "buggy_gunner", K::PlayerControlObject, {base});
	seat.controlObject = true;
	seat.hints.seatCameras = 1;
	net::GhostTemplateNode camera = node(30, "buggy_camera", K::RotationalBundle);
	camera.groupKey = "rotationalbundle|turret"; // a Camera with the turret base's settings
	net::GhostTemplateNode sound = node(40, "buggy_sound", K::Unknown);
	root.children = {engine, seat, camera, sound};
	return root;
}

} // namespace

// 0x0067c690: ghosts per PlayerControlObject, groups in pre-order with
// identical non-unique objects sharing one, and every group read in turn.
// The template settings the reader's hints come from: the physics node
// that moves (0x005f6ba0), the ResponsePhysics grip deciding a newCar2
// spring's extra field (0x00604f10), a seat's cameras (0x0058bdb0) and a
// mobile DestroyableObject's SimpleObject networkable (0x005bf200).
TEST(NetGame_PhysicsHints)
{
	dice::hfe::world::ObjectTemplateManager templates;
	auto make = [&](const char* type, const char* name, std::vector<std::pair<const char*, const char*>> settings,
					std::vector<const char*> children = {}) {
		dice::hfe::world::ObjectTemplate* t = templates.create(type, name);
		t->settings()["networkableInfo"] = "Info";
		for (const auto& [key, value] : settings) {
			t->settings()[key] = value;
		}
		for (const char* child : children) {
			t->children().push_back({child, {}, {}});
		}
		return t;
	};
	make("Spring", "w8", {{"hasCollisionPhysics", "1"}, {"hasMobilePhysics", "1"}, {"physicsType", "Mesh"}, {"grip", "8"}});
	make("Spring", "w128", {{"hasCollisionPhysics", "1"}, {"hasMobilePhysics", "1"}, {"physicsType", "3"}, {"grip", "128"}});
	make("Spring", "wdefault", {{"hasCollisionPhysics", "1"}, {"hasMobilePhysics", "1"}, {"physicsType", "3"}});
	make("Spring", "wloose", {{"hasMobilePhysics", "1"}, {"physicsType", "3"}, {"grip", "8"}});
	make("Engine", "eng", {{"engineType", "c_ETNewCar2"}}, {"w8", "w128", "wdefault", "wloose"});
	make("Camera", "cam", {});
	make("PlayerControlObject", "inner", {});
	make("PlayerControlObject", "seat", {}, {"inner", "cam"});
	make("PlayerControlObject", "bare", {});
	make("RotationalBundle", "nav", {{"hasMobilePhysics", "1"}});
	make("DestroyableObject", "crate", {{"hasMobilePhysics", "1"}});
	make("DestroyableObject", "wall", {{"hasMobilePhysics", "0"}});
	dice::hfe::world::ObjectTemplate* car = make("PlayerControlObject", "car",
		{{"hasCollisionPhysics", "1"}, {"hasMobilePhysics", "1"}, {"physicsType", "3"}}, {"eng", "seat", "bare", "nav"});

	const net::GhostTemplateNode tree = net::ghostTemplateFrom(templates, *car);
	CHECK(tree.hints.mobile && tree.hints.kind == net::NetworkableKind::SimpleObject);
	std::map<std::string, const net::GhostTemplateNode*> nodes;
	std::function<void(const net::GhostTemplateNode&)> walk = [&](const net::GhostTemplateNode& n) {
		nodes[n.name] = &n;
		for (const net::GhostTemplateNode& c : n.children) {
			walk(c);
		}
	};
	walk(tree);
	CHECK(nodes.size() == 11);
	CHECK(nodes["w8"]->hints.springExtra && nodes["w8"]->hints.responseGrip == 8);
	CHECK(!nodes["w128"]->hints.springExtra && nodes["w128"]->hints.responseGrip == 128);
	CHECK(!nodes["wdefault"]->hints.springExtra && nodes["wdefault"]->hints.responseGrip == 2); // ContactGrip
	CHECK(!nodes["wloose"]->hints.springExtra && nodes["wloose"]->hints.responseGrip == 0);   // no collision: no ResponsePhysics
	CHECK(!nodes["nav"]->hints.mobile); // mobile physics without collision makes no physics node
	CHECK(nodes["seat"]->hints.seatCameras == 1 && nodes["inner"]->hints.seatCameras == 0 && nodes["bare"]->hints.seatCameras == 0);
	CHECK(net::networkableHintsFrom(templates, *templates.find("crate"), false).kind == net::NetworkableKind::SimpleObject);
	CHECK(net::networkableHintsFrom(templates, *templates.find("wall"), false).kind == net::NetworkableKind::DestroyableObject);
}

TEST(NetGame_GhostLayoutGroups)
{
	const std::vector<net::GhostPartLayout> layout = net::buildGhostLayout(buggy());
	CHECK(layout.size() == 2);
	if (layout.size() != 2) {
		return;
	}
	const net::GhostPartLayout& car = layout[0];
	const net::GhostPartLayout& gunner = layout[1];
	CHECK(car.templateId == 1 && gunner.templateId == 20 && gunner.name == "buggy_gunner");
	// The car: root, engine, nav, wheel_lf, nav, wheel_rf, wheel_lb, wheel_rb, camera, sound.
	CHECK(car.nodes.size() == 10 && car.nodes[3].name == "wheel_lf" && car.nodes[3].parent == 2);
	// Groups: root, engine, the navs (shared), four wheels (unique), the camera.
	CHECK(car.groups.size() == 8);
	CHECK(car.nodes[2].group == 2 && car.nodes[4].group == 2 && car.groups[2].members.size() == 2);
	CHECK(car.nodes[3].group == 3 && car.nodes[5].group == 4 && car.nodes[7].group == 6);
	CHECK(car.nodes[8].group == 7 && car.nodes[9].group == -1);
	// The gunner: seat, turret base, barrel, gun (none), shell (a projectile with a parent: left out).
	CHECK(gunner.nodes.size() == 5 && gunner.groups.size() == 3 && gunner.nodes[3].group == -1 && gunner.nodes[4].group == -1);
	CHECK(gunner.groups[0].hints.kind == net::NetworkableKind::PlayerControlObject);

	// An update of every group, read back in order.
	std::vector<net::NetworkableState> states(car.groups.size());
	states[0].mask = 0x2 | 0x10;
	states[0].position = {5, 6, 7};
	states[0].health = 321;
	states[1].mask = 0x2;
	states[1].gear = 2;
	states[2].mask = 0x1;
	states[2].rotation[0] = -30;
	for (int w = 3; w < 7; ++w) {
		states[w].springPresent = true;
		states[w].springOffset = {0, -0.01f * static_cast<float>(w), 0};
	}
	states[7].mask = 0x2;
	states[7].rotation[1] = 15;
	net::BitWriter out;
	net::encodeGhostState(out, car, nullptr, states);
	net::BitReader in(out.data().data(), out.data().size());
	std::vector<net::NetworkableState> back;
	CHECK(net::decodeGhostState(in, car, {}, back) && back.size() == 8 && in.position() == out.bits());
	if (back.size() == 8) {
		CHECK(back[0].health == 321 && near(back[0].position.y, 6, 0.001f) && back[1].gear == 2);
		CHECK(near(back[2].rotation[0], -30, 0.2f) && near(back[6].springOffset.y, -0.06f, 0.002f));
		CHECK(near(back[7].rotation[1], 15, 0.2f));
	}
	// A group it can't read (no hints for the windows) stops the rest.
	net::GhostPartLayout broken = car;
	broken.groups[1].hints.kind = net::NetworkableKind::DestroyableWindowsBundle;
	net::BitReader in2(out.data().data(), out.data().size());
	CHECK(!net::decodeGhostState(in2, broken, {}, back) && back.size() == 1);
}

// The ghosts of a vehicle in the RemoteWorld: CreateObject's count, the
// seat's ghost, the parts' states kept between updates, the occupant.
TEST(NetGame_RemoteWorldVehicleGhosts)
{
	net::RemoteWorld world;
	world.setGhostTemplates([](uint32_t id) { return id == 1 ? buggy() : net::GhostTemplateNode {}; });
	net::CreatePlayerInfo me;
	me.id = 2;
	me.name = "Driver";
	world.apply(net::makeCreatePlayer(me));
	net::CreateObjectInfo car;
	car.templateId = 1;
	car.ghost = 300;
	car.count = 2;
	world.apply(net::makeCreateObject(car));
	const net::RemoteObject* root = world.object(300);
	const net::RemoteObject* seat = world.object(301);
	CHECK(root && seat && root->seats == std::vector<uint16_t>({301}) && seat->rootGhost == 300 && seat->part == 1);
	CHECK(seat && seat->templateId == 20 && seat->kind == net::NetworkableKind::PlayerControlObject);
	CHECK(root && root->parts.size() == 10 && root->findPart("WHEEL_RB") && !root->findPart("nope"));

	const std::vector<net::GhostPartLayout>* layout = world.ghostLayout(1);
	CHECK(layout && layout->size() == 2);
	if (!layout || layout->size() != 2) {
		return;
	}
	auto update = [&](uint16_t ghost, const net::GhostPartLayout& part, const std::vector<net::NetworkableState>& states) {
		net::BitWriter out;
		net::encodeGhostState(out, part, nullptr, states);
		net::GhostBlock block;
		block.present = true;
		block.tick = 90;
		net::GhostUpdate u;
		u.kind = 1;
		u.ghost = ghost;
		u.state = out.data();
		u.stateBits = out.bits();
		block.updates.push_back(u);
		world.apply(block);
	};
	std::vector<net::NetworkableState> states((*layout)[0].groups.size());
	states[0].mask = 0x2 | 0x2000;
	states[0].position = {50, 10, 60};
	states[0].seatWeapon[0] = 1;
	states[2].mask = 0x1;
	states[2].rotation[0] = 25; // the navs (steering)
	states[3].springPresent = true;
	states[3].springOffset = {0, -0.1f, 0};
	update(300, (*layout)[0], states);
	root = world.object(300);
	CHECK(root && root->decoded && root->decodedAll && near(root->position.z, 60, 0.001f) && root->seatWeapon[0] == 1);
	const net::RemotePart* nav = root ? &root->parts[4] : nullptr;
	CHECK(nav && nav->name == "buggy_nav" && nav->hasRotation && near(nav->rotation[0], 25, 0.2f));
	const net::RemotePart* lf = root ? root->findPart("wheel_lf") : nullptr;
	CHECK(lf && lf->hasSpring && near(lf->springOffset.y, -0.1f, 0.002f));
	// The next update only moves the navs' pitch: the yaw stays.
	states = std::vector<net::NetworkableState>((*layout)[0].groups.size());
	states[2].mask = 0x2;
	states[2].rotation[1] = 5;
	update(300, (*layout)[0], states);
	root = world.object(300);
	CHECK(root && near(root->parts[2].rotation[0], 25, 0.2f) && near(root->parts[2].rotation[1], 5, 0.2f));

	// The gunner's seat: its weapon and the turret's yaw.
	std::vector<net::NetworkableState> seatStates((*layout)[1].groups.size());
	seatStates[0].mask = 0x1;
	seatStates[0].seatWeapon[0] = 0;
	seatStates[1].mask = 0x1;
	seatStates[1].rotation[0] = 170;
	update(301, (*layout)[1], seatStates);
	seat = world.object(301);
	CHECK(seat && seat->seatWeapon[0] == 0 && seat->findPart("turret_base") && near(seat->findPart("turret_base")->rotation[0], 170, 0.2f));

	// Entering the seat; destroying the car takes the seat's ghost too.
	net::GameEvent enter;
	enter.type = net::kEvEnterVehicle;
	enter.values = {2, 301, 0};
	world.apply(enter);
	CHECK(world.object(301) && world.object(301)->occupant == 2 && world.player(2)->vehicleGhost == 301);
	net::GameEvent exit;
	exit.type = net::kEvExitVehicle;
	exit.values = {2, 0};
	world.apply(exit);
	CHECK(world.object(301)->occupant == -1 && world.player(2)->vehicleGhost == 0);
	// The driver's seat is the root's ghost (the camera rumble's driven test, main.cpp).
	enter.values = {2, 300, 0};
	world.apply(enter);
	root = world.object(300);
	CHECK(root && root->occupant == 2 && (!root->rootGhost || root->rootGhost == 300) && world.object(301)->rootGhost == 300);
	world.apply(exit);
	net::GameEvent destroy;
	destroy.type = net::kEvDestroyObject;
	destroy.values = {300, 0};
	world.apply(destroy);
	CHECK(!world.object(300) && !world.object(301));
}

// A retail server sends EnterVehicle at every spawn for the soldier itself
// (T4: player, the soldier's ghost, bit 1; then HandlePickup names that
// ghost the soldier): the player is on foot, not seated in his soldier.
// Taken for a seat, every soldier on foot was drawn as seated in a seat
// with no animation system: hidden.
TEST(NetGame_RemoteWorldEnterOwnSoldier)
{
	net::RemoteWorld world;
	world.setGhostTemplates([](uint32_t id) { return id == 1 ? buggy() : net::GhostTemplateNode {}; });
	world.setNetworkableHints([](uint32_t id) {
		net::NetworkableHints h;
		h.kind = id == 7 ? net::NetworkableKind::Soldier : net::NetworkableKind::Unknown;
		return h;
	});
	net::CreatePlayerInfo me;
	me.id = 3;
	me.name = "Walker";
	world.apply(net::makeCreatePlayer(me));
	net::CreateObjectInfo soldier;
	soldier.templateId = 7;
	soldier.ghost = 897;
	world.apply(net::makeCreateObject(soldier));
	net::CreateObjectInfo car;
	car.templateId = 1;
	car.ghost = 300;
	car.count = 2;
	world.apply(net::makeCreateObject(car));
	CHECK(world.object(897) && world.object(897)->kind == net::NetworkableKind::Soldier);
	net::GameEvent enter;
	enter.type = net::kEvEnterVehicle;
	enter.values = {3, 897, 1}; // the spawn's
	world.apply(enter);
	CHECK(world.player(3)->vehicleGhost == 0 && world.object(897)->occupant == -1);
	// A seat, then the soldier again (its kind alone tells, whatever the bit).
	enter.values = {3, 301, 0};
	world.apply(enter);
	CHECK(world.player(3)->vehicleGhost == 301 && world.object(301)->occupant == 3);
	enter.values = {3, 897, 0};
	world.apply(enter);
	CHECK(world.player(3)->vehicleGhost == 0 && world.object(301)->occupant == -1 && world.object(897)->occupant == -1);
	// An object we hold no kind for: the bit says it is the soldier.
	enter.values = {3, 950, 1};
	world.apply(enter);
	CHECK(world.player(3)->vehicleGhost == 0);
}

// A retail server takes the vehicle we enter out of the ghost updates (T6:
// kind 3 for the walker's ghost 1058 in the block of the first record
// naming it; the record carries its state from then on). 0x0057fce0 hides
// no object that is the root of the local player's control object, nor
// one with a parent (a seat, a seated soldier) or whose owning player is
// dead; the others go out of sight as before. We hid the walker we drove:
// no vehicle HUD, no seat camera, our soldier left standing unposed.
TEST(NetGame_RemoteWorldKeepsOurVehicleOutOfScope)
{
	net::RemoteWorld world;
	world.setGhostTemplates([](uint32_t id) { return id == 1 ? buggy() : net::GhostTemplateNode {}; });
	world.setNetworkableHints([](uint32_t id) {
		net::NetworkableHints h;
		h.kind = id == 7 ? net::NetworkableKind::Soldier : net::NetworkableKind::Unknown;
		return h;
	});
	net::CreatePlayerInfo me;
	me.id = 3;
	me.name = "Walker";
	world.apply(net::makeCreatePlayer(me));
	net::CreatePlayerInfo other;
	other.id = 4;
	other.name = "Other";
	other.remote = true;
	world.apply(net::makeCreatePlayer(other));
	net::CreateObjectInfo car;
	car.templateId = 1;
	car.ghost = 300;
	car.count = 2;
	world.apply(net::makeCreateObject(car));
	car.ghost = 310; // another car, out of our scope
	world.apply(net::makeCreateObject(car));
	net::CreateObjectInfo soldier;
	soldier.templateId = 7;
	soldier.ghost = 897;
	world.apply(net::makeCreateObject(soldier));
	soldier.ghost = 898; // his
	world.apply(net::makeCreateObject(soldier));
	net::GameEvent pickup; // the spawns' (player, kit, soldier): alive
	pickup.type = net::kEvHandlePickup;
	pickup.values = {3, 0, 897};
	world.apply(pickup);
	pickup.values = {4, 0, 898};
	world.apply(pickup);
	CHECK(world.player(4)->alive && world.player(4)->soldierGhost == 898);
	net::GameEvent enter;
	enter.type = net::kEvEnterVehicle;
	enter.values = {3, 300, 0}; // we drive the first car
	world.apply(enter);
	enter.values = {4, 311, 0}; // he sits in the other's gunner seat
	world.apply(enter);
	net::GhostBlock ghosts;
	ghosts.present = true;
	ghosts.tick = 30;
	net::ControlObjectRecord control;
	control.ghost = 300;
	control.position = {9, 8, 7};
	ghosts.control = control;
	for (const uint16_t ghost : {300, 301, 310, 311, 898}) {
		net::GhostUpdate removal;
		removal.kind = 3;
		removal.ghost = ghost;
		ghosts.updates.push_back(removal);
	}
	world.apply(ghosts);
	CHECK(world.controlObject().vehicle == 300);
	CHECK(world.object(300) && world.object(301)); // ours and its seat
	CHECK(!world.object(310));                     // another vehicle goes
	CHECK(world.object(311) && world.object(898)); // a seat, a seated soldier: their parents
	CHECK(world.keptOutOfScope() == 4);
	// On foot again, his soldier goes out of sight as any other.
	net::GameEvent exit;
	exit.type = net::kEvExitVehicle;
	exit.values = {4, 0};
	world.apply(exit);
	ghosts.updates.resize(1);
	ghosts.updates[0].ghost = 898;
	world.apply(ghosts);
	CHECK(!world.object(898));
}

// T5 #3472: DestroyObject 1548 (a vehicle) in a packet whose ghost block
// still updates ghost 1548. 0x0057fce0 finds no ghost for it (0x00678670)
// and skips the update's bits; we took it for a ghost never created (a
// strict problem) and made a stub object of it.
TEST(NetGame_RemoteWorldUpdateAfterItsDestroy)
{
	net::RemoteWorld world;
	world.setGhostTemplates([](uint32_t id) { return id == 1 ? buggy() : net::GhostTemplateNode {}; });
	int problems = 0;
	world.onProblem = [&problems](const std::string&, const std::string&) { ++problems; };
	net::CreateObjectInfo car;
	car.templateId = 1;
	car.ghost = 1548;
	car.count = 2;
	world.apply(net::makeCreateObject(car));
	net::GameEvent destroy;
	destroy.type = net::kEvDestroyObject;
	destroy.values = {1548, 1};
	world.apply(destroy);
	world.apply(destroy); // T5's packet has it twice
	net::GhostBlock ghosts;
	ghosts.present = true;
	ghosts.tick = 1970;
	net::GhostUpdate update;
	update.kind = 1;
	update.ghost = 1548;
	update.state = {0xff, 0xff, 0xff};
	update.stateBits = 20;
	ghosts.updates.push_back(update);
	world.apply(ghosts);
	CHECK(problems == 0 && !world.object(1548) && world.staleUpdates() == 1);
	// A later block's update of a ghost never made is still one.
	update.ghost = 1600;
	ghosts.updates = {update};
	world.apply(ghosts);
	CHECK(problems == 1);
}

// A retail server's allocator hands objects ghost ids in the spawn groups'
// 0x202..0x281 too (HostedGame::kFirstGhost): an object's updates there are
// its own, not a group's never registered.
TEST(NetGame_RemoteWorldObjectInTheSpawnGroupRange)
{
	net::RemoteWorld world;
	world.setGhostTemplates([](uint32_t id) { return id == 1 ? buggy() : net::GhostTemplateNode {}; });
	int problems = 0;
	world.onProblem = [&problems](const std::string&, const std::string&) { ++problems; };
	net::CreateObjectInfo car;
	car.templateId = 1;
	car.ghost = 0x210;
	car.count = 2;
	world.apply(net::makeCreateObject(car));
	net::GhostBlock ghosts;
	ghosts.present = true;
	ghosts.tick = 10;
	net::GhostUpdate update;
	update.kind = 1;
	update.ghost = 0x210;
	update.state = {0xff, 0xff, 0xff};
	update.stateBits = 20;
	ghosts.updates.push_back(update);
	world.apply(ghosts);
	const net::RemoteObject* o = world.object(0x210);
	CHECK(o && o->updates == 1);
	// An id there no object took is still an unknown group's.
	ghosts.updates[0].ghost = 0x220; // (0x211 is the car's second part)
	const int before = problems;
	world.apply(ghosts);
	CHECK(!world.object(0x220) && problems == before + 1);
}

// The player's own state sends a firearm's heat (8 bits) only for one with
// heatAddWhenFire (0x005c1360 reads the template's +0x2cc); the weapon's
// index is its place in the control object's whole list (0x005a98b0). T6's
// walker driver (minigun, rockets, active defence: 0, 1, 2) sends 185 bits,
// read as 97 without the heat.
TEST(NetGame_OwnStateHeatByWeapon)
{
	net::PlayerOwnState own;
	for (int g = 0; g < 3; ++g) {
		own.weapons[g].active = true;
		own.weapons[g].index = g;
		own.weapons[g].ammo = g == 0 ? 900 : g == 1 ? 80 : 1;
		own.weapons[g].magazines = 1;
		own.weapons[g].heat = g == 1 ? 3 : 0;
	}
	own.hasCharge = true;
	own.spawnTick = 7040;
	own.health = 1;
	std::vector<std::pair<int, int>> asked;
	net::PlayerOwnStateHints hints;
	hints.weaponHeatOf = [&asked](int group, int index) {
		asked.push_back({group, index});
		return index != 2; // the active defence has no heat
	};
	net::BitWriter out;
	net::encodePlayerOwnState(out, hints, own);
	CHECK(out.bits() == 185);
	net::BitReader in(out.data().data(), out.data().size());
	net::PlayerOwnState back;
	asked.clear();
	CHECK(net::decodePlayerOwnState(in, hints, back) && in.position() == 185);
	CHECK(asked.size() == 3 && asked[1] == std::make_pair(1, 1) && asked[2] == std::make_pair(2, 2));
	CHECK(back.weapons[0].ammo == 900 && back.weapons[1].ammo == 80 && back.weapons[2].ammo == 1 && back.weapons[1].heat == 3);
	// Without the hints the record reads short (the soldier's layout).
	net::BitReader again(out.data().data(), out.data().size());
	net::PlayerOwnState wrong;
	net::decodePlayerOwnState(again, net::PlayerOwnStateHints {}, wrong);
	CHECK(again.position() != 185);
}

// The level, map list, settings and round flow (data blocks 2, 5, 0;
// BeginRound, EndOfRound, the game status) and a map change.
TEST(NetGame_RoundFlowAndLevel)
{
	net::RemoteWorld world;
	auto transfer = [&](uint32_t type, const std::string& data) {
		world.apply(net::makeDataBlockStart(type, static_cast<uint32_t>(data.size())));
		for (size_t at = 0; at < data.size(); at += 63) {
			world.apply(net::makeDataBlockChunk(data.substr(at, 63)));
		}
	};
	net::RemoteWorld::ServerSettings settings;
	settings.name = "Titan Server";
	settings.welcome = {"Welcome", "to the server"};
	settings.allowFreeCam = true;
	settings.gameSpyPort = 29900;
	settings.gamePort = 17567;
	settings.radioSpamInterval = 6;
	settings.votingEnabled = true;
	settings.playersNeededToStart = 4;
	settings.allowTitanMovement = true;
	transfer(0, net::RemoteWorld::encodeSettings(settings));
	const net::RemoteWorld::ServerSettings got = world.settings();
	CHECK(got.complete && got.name == "Titan Server" && got.welcome.size() == 2 && got.welcome[1] == "to the server");
	CHECK(got.allowFreeCam && !got.allowNoseCam && got.gamePort == 17567 && got.radioSpamInterval == 6);
	CHECK(got.votingEnabled && got.playersNeededToStart == 4 && got.allowTitanMovement && world.serverName() == "Titan Server");

	transfer(5, net::RemoteWorld::encodeMapList({{"suez_canal", "gpm_cq", 64}, {"minsk", "gpm_ti", 32}}, 1));
	CHECK(world.mapList().size() == 2 && world.currentMapIndex() == 1 && world.mapList()[1].gameMode == "gpm_ti");

	net::RemoteWorld::LevelInfo level;
	level.gameMode = "gpm_ti";
	level.levelDirectory = "Levels/";
	level.mapName = "minsk";
	level.maxPlayers = 32;
	level.commander = true;
	level.seed = 7;
	transfer(2, net::RemoteWorld::encodeLevel(level));
	CHECK(world.hasLevel() && world.level().mapName == "minsk" && world.level().maxPlayers == 32 && world.level().commander);
	CHECK(world.takeLevelChanges().size() == 1 && world.levelsReceived() == 1);

	net::GameEvent begin;
	begin.type = net::kEvBeginRound;
	begin.values = {2, 4500, static_cast<uint32_t>(-1)};
	world.apply(begin);
	CHECK(world.roundStarted() && world.round().state == 2 && world.round().endTick == 4500 && world.round().playersNeeded == -1);
	world.apply(net::makePostRemote(0, 1, net::int32Payload(1)));
	CHECK(world.gameState() == 1);
	net::GameEvent end;
	end.type = net::kEvEndOfRound;
	end.values = {1, 2, 3};
	world.apply(end);
	world.apply(net::makePostRemote(0, 1, net::int32Payload(2)));
	CHECK(world.roundEnded() && !world.roundStarted() && world.endOfRound().roundsLeft == 1 && world.endOfRound().winner == 2);
	CHECK(world.endOfRound().victoryType == 3 && world.gameState() == 2);

	// The next map: objects go, the players stay.
	net::CreatePlayerInfo p;
	p.id = 1;
	p.name = "A";
	world.apply(net::makeCreatePlayer(p));
	net::CreateObjectInfo o;
	o.templateId = 5;
	o.ghost = 40;
	world.apply(net::makeCreateObject(o));
	transfer(5, net::RemoteWorld::encodeMapList({{"suez_canal", "gpm_cq", 64}, {"minsk", "gpm_ti", 32}}, 0));
	level.mapName = "suez_canal";
	level.gameMode = "gpm_cq";
	transfer(2, net::RemoteWorld::encodeLevel(level));
	CHECK(world.currentMapIndex() == 0 && world.level().mapName == "suez_canal" && world.levelsReceived() == 2);
	CHECK(world.objectList().empty() && world.player(1) && world.takeLevelChanges().size() == 1);
}

// Ghost layouts from the game's own templates: as_fav (a buggy with a
// gunner's seat) from Objects/Vehicles_server.zip.
TEST(NetGame_GhostLayoutFromGameTemplates)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		std::printf("  (BF2142_GAME_DIR not set: skipped)\n");
		return;
	}
	dice::hfe::io::FileManager files;
	files.setRootPath(gameDir);
	files.addSearchPath("mods/bf2142");
	files.setMountingAllowed(true);
	CHECK(files.mountArchive("Objects/Vehicles_server.zip", "Objects\\Vehicles"));
	files.setMountingAllowed(false);
	dice::hfe::Console console {&files};
	dice::hfe::world::ObjectTemplateManager templates;
	dice::hfe::world::ObjectManager objects;
	dice::hfe::world::registerWorldConsoleMethods(console, templates, objects);
	dice::hfe::world::registerUntypedTemplateProperties(console, templates,
		{"networkableInfo", "hasMobilePhysics", "armor.maxHitPoints", "armor.wreckHitPoints", "maxSpeed", "minRotation",
			"maxRotation", "engineType", "numberOfGears", "maxAngleOfAttack", "hasCollisionPhysics", "physicsType", "grip"});
	console.registerConstant("c_ETNewCar2", "194"); // symbols/BF2142.exe.constants.csv
	std::string out;
	console.run("Objects/Vehicles/as_fav/as_fav.con", {}, out);
	const dice::hfe::world::ObjectTemplate* fav = templates.find("as_fav");
	CHECK(fav != nullptr);
	if (!fav) {
		return;
	}
	const net::GhostTemplateNode tree = net::ghostTemplateFrom(templates, *fav);
	CHECK(tree.controlObject && tree.hints.kind == net::NetworkableKind::SimpleObject && tree.hints.mobile);
	CHECK(tree.hints.hasArmor && tree.hints.maxHitPoints > 0);
	const std::vector<net::GhostPartLayout> layout = net::buildGhostLayout(tree);
	// The driver's ghost, the gunner's (AS_FAV_SecondPosition, a seat with
	// weapons) and the passenger's (as_fav_openPosition: hand weapons, so
	// its state is the occupant soldier's).
	CHECK(layout.size() == 3);
	if (layout.size() != 3) {
		return;
	}
	CHECK(layout[1].name == "AS_FAV_SecondPosition" && layout[1].groups.size() == 3);
	CHECK(layout[1].groups[0].hints.kind == net::NetworkableKind::PlayerControlObject && layout[1].groups[0].hints.seatCameras > 0);
	CHECK(layout[2].name == "as_fav_openPosition" && layout[2].groups.size() == 1 && layout[2].groups[0].hints.seatCameras == 0);
	size_t springs = 0, engines = 0;
	for (const net::GhostGroupLayout& g : layout[0].groups) {
		springs += g.hints.kind == net::NetworkableKind::Spring ? 1 : 0;
		engines += g.hints.kind == net::NetworkableKind::Engine ? 1 : 0;
	}
	// Root, steering wheel, engine, the navs (one group: same template), four wheels.
	CHECK(springs == 4 && engines == 1 && layout[0].groups.size() == 8);
	for (const net::GhostGroupLayout& g : layout[0].groups) {
		if (g.hints.kind == net::NetworkableKind::Engine) {
			CHECK(g.hints.engineType == 194 && g.hints.engineGears > 0);
		}
		if (g.hints.kind == net::NetworkableKind::Spring) {
			CHECK(g.hints.springExtra);
		}
	}
	std::printf("  as_fav: %zu + %zu + %zu groups\n", layout[0].groups.size(), layout[1].groups.size(), layout[2].groups.size());

	// eu_apc: the wheels with a networkable have grip 8 (EngineGrip), so
	// their ResponsePhysics has flag 8 and 0x00604f10 reads the extra
	// field; the middle ones have grip 128 (EngineDummyGrip) and no
	// networkableInfo, so no networkable at all.
	console.run("Objects/Vehicles/eu_apc/eu_apc.con", {}, out);
	const dice::hfe::world::ObjectTemplate* apc = templates.find("eu_apc");
	CHECK(apc != nullptr);
	if (!apc) {
		return;
	}
	int extra = 0;
	std::function<void(const net::GhostTemplateNode&)> walk = [&](const net::GhostTemplateNode& n) {
		if (n.hints.kind == net::NetworkableKind::Spring) {
			CHECK(n.hints.springExtra && n.hints.responseGrip == 8);
			++extra;
		}
		for (const net::GhostTemplateNode& c : n.children) {
			walk(c);
		}
	};
	walk(net::ghostTemplateFrom(templates, *apc));
	CHECK(extra == 4);
	if (const dice::hfe::world::ObjectTemplate* middle = templates.find("EU_APC_Wheel_LM")) {
		const net::NetworkableHints h = net::networkableHintsFrom(templates, *middle, true);
		CHECK(h.kind == net::NetworkableKind::Unknown);
	}
}

// The control-object record's mode 3 (0x00580830 / 0x00580cd0): the
// Soldier's full-precision fields (raw-float angles, the node's vectors,
// 16-bit leans, 7-bit stamina and the sprinting bit, mask 0x40000),
// RotationalBundle's 16-bit angles, a seat's occupant in mode 3, the
// player's own state, and the whole ControlState of a vehicle's seat with
// its root as the second ghost.
TEST(NetGame_ControlRecordMode3)
{
	const net::Vec3f ref {100, 20, -50};
	net::NetworkableHints soldier;
	soldier.kind = net::NetworkableKind::Soldier;
	soldier.soldierItemSlots = 10;
	net::NetworkableState s;
	s.kind = net::NetworkableKind::Soldier;
	s.mask = 0x1effff & ~0x20000u; // every field but the ragdoll's and the ladder's
	s.position = {100.25f, 20.5f, -49.75f};
	s.velocity = {1.2345f, -0.5f, 3.25f};
	s.soldierAcceleration = {0, -9.81f, 0};
	s.soldierNode88 = {0.0123f, 0, -0.0456f};
	s.soldierImpulse = {0, 6, 0};
	s.yaw = 123.456789f;
	s.pitch = 12.3456f; // the twist
	s.roll = -3.21f;    // the catch-up
	s.aimPitch = -7.654321f;
	s.health = 0.5f;
	s.soldierLean[0] = 0.4567f;
	s.soldierLean[1] = -0.25f;
	s.stamina = 0.75f;
	s.sprinting = true;
	s.weapon = 3;
	s.battery = -0.5f;
	const auto roundTrip = [&](unsigned mode, net::NetworkableState& back, size_t& bits) {
		net::BitWriter out;
		net::encodeNetworkable(out, soldier, &ref, s, mode);
		bits = out.bits();
		net::BitReader in(out.data().data(), out.data().size());
		return net::decodeNetworkable(in, soldier, ref, back, mode) && back.complete && in.position() == out.bits();
	};
	net::NetworkableState full, coarse;
	size_t fullBits = 0, coarseBits = 0;
	CHECK(roundTrip(3, full, fullBits) && roundTrip(2, coarse, coarseBits));
	CHECK(fullBits > coarseBits + 4 * 20); // floats for angles, three more vectors...
	CHECK(full.yaw == s.yaw && full.pitch == s.pitch && full.roll == s.roll && full.aimPitch == s.aimPitch);
	CHECK(near(full.velocity.x, 1.2345f, 0.0006f) && near(coarse.velocity.x, 1.2345f, 0.006f));
	CHECK(near(full.soldierAcceleration.y, -9.81f, 0.0001f) && near(full.soldierNode88.z, -0.0456f, 0.0001f));
	CHECK(near(full.soldierImpulse.y, 6, 0.0011f) && near(full.position.x, 100.25f, 0.0011f)); // truncated: one step
	CHECK(near(full.soldierLean[0], 0.4567f, 0.002f) && near(full.soldierLean[1], -0.25f, 0.002f));
	CHECK(near(full.stamina, 0.75f, 0.005f) && full.sprinting && near(full.battery, -0.5f, 0.02f));
	CHECK(full.weapon == 3 && coarse.weapon == 3 && near(coarse.yaw, s.yaw, 0.18f) && coarse.battery == 0);

	// RotationalBundle: 16 bits an angle and speed in mode 3.
	net::NetworkableHints bundle;
	bundle.kind = net::NetworkableKind::RotationalBundle;
	bundle.maxSpeed = {2, 2, 2};
	net::NetworkableState turret;
	turret.mask = 0x1 | 0x2 | 0x8;
	turret.rotation[0] = 33.33f;
	turret.rotation[1] = -12.5f;
	turret.rotationSpeed[0] = 1.5f;
	size_t bits[2] {};
	for (unsigned mode : {2u, 3u}) {
		net::BitWriter out;
		net::encodeNetworkable(out, bundle, nullptr, turret, mode);
		net::BitReader in(out.data().data(), out.data().size());
		net::NetworkableState back;
		CHECK(net::decodeNetworkable(in, bundle, {}, back, mode) && in.position() == out.bits());
		CHECK(near(back.rotation[0], 33.33f, mode == 3 ? 0.012f : 0.2f) && near(back.rotationSpeed[0], 1.5f, 0.02f));
		bits[mode - 2] = out.bits();
	}
	CHECK(bits[1] == bits[0] + 3 * 4);

	// The player's own state, with and without the weapon part.
	net::PlayerOwnState own;
	own.flag168 = true;
	own.value14c = 77;
	own.hasHitDirection = true;
	own.hitDirection = -1.5f;
	own.hasHitStrength = true;
	own.hitStrength = 12.5f;
	own.weapons[0].active = true;
	own.weapons[0].index = 2;
	own.weapons[0].ammo = 27;
	own.weapons[0].magazines = 5;
	own.weapons[0].heat = 4;
	own.hasCharge = true;
	own.charge = 0.5f;
	own.spawnTick = 123456;
	own.manDown = true;
	own.health = -0.25f;
	own.commander = true;
	for (bool withWeapons : {true, false}) {
		net::PlayerOwnStateHints hints;
		hints.controlObject = withWeapons;
		hints.weaponHeat[0] = true;
		net::BitWriter out;
		net::encodePlayerOwnState(out, hints, own);
		net::BitReader in(out.data().data(), out.data().size());
		net::PlayerOwnState back;
		CHECK(net::decodePlayerOwnState(in, hints, back) && in.position() == out.bits());
		CHECK(back.flag168 && back.value14c == 77 && near(back.hitDirection, -1.5f, 0.03f) && near(back.hitStrength, 12.5f, 0.1f));
		CHECK(back.spawnTick == 123456 && back.manDown && near(back.health, -0.25f, 0.005f) && back.commander);
		if (withWeapons) {
			const net::PlayerOwnState::Weapon& w = back.weapons[0];
			CHECK(w.active && w.index == 2 && w.ammo == 27 && w.magazines == 5 && w.heat == 4 && !back.weapons[1].active);
			CHECK(back.hasCharge && near(back.charge, 0.5f, 0.005f));
		} else {
			CHECK(!back.weapons[0].active && !back.hasCharge);
		}
	}

	// A record's state: the buggy's gunner seat (its occupant in mode 3)
	// and the car as the second ghost, then the player's own state, inside
	// a ghost block's record.
	std::vector<net::GhostPartLayout> layout = net::buildGhostLayout(buggy());
	CHECK(layout.size() == 2);
	if (layout.size() != 2) {
		return;
	}
	layout[1].groups[0].hints.seatCameras = 0; // a seat without cameras: its occupant's state
	net::ControlState state;
	state.slot = 5;
	state.groups.resize(layout[1].groups.size());
	state.groups[0].kind = net::NetworkableKind::PlayerControlObject;
	state.groups[0].occupant = std::make_shared<net::NetworkableState>(s);
	state.groups[0].occupant->mask &= ~0x2000u;
	state.second.resize(layout[0].groups.size());
	state.second[0].mask = 0x2;
	state.second[0].position = {101, 20, -50};
	state.hasOwn = true;
	state.own = own;
	net::BitWriter rest;
	net::encodeControlState(rest, layout[1], &layout[0], &ref, {}, state);
	net::GhostBlock block;
	block.present = true;
	block.tick = 99;
	net::ControlObjectRecord record;
	record.lastMove = 1234;
	record.position = ref;
	record.ghost = 8;
	record.second = 7;
	record.rest = rest.data();
	record.restBits = rest.bits();
	block.control = record;
	net::BitWriter wire;
	net::writeGhostBlock(wire, block);
	net::BitReader in(wire.data().data(), wire.data().size());
	net::GhostBlock got;
	CHECK(net::readGhostBlock(in, got) && got.control && got.control->restBits == rest.bits());
	if (!got.control) {
		return;
	}
	net::BitReader restIn(got.control->rest.data(), got.control->rest.size());
	net::ControlState back;
	CHECK(net::decodeControlState(restIn, layout[1], &layout[0], got.control->position, {}, back) && back.complete);
	CHECK(back.slot == 5 && !back.recorded && back.hasOwn && back.own.spawnTick == 123456);
	CHECK(restIn.position() == rest.bits());
	CHECK(!back.groups.empty() && back.groups[0].occupant && back.groups[0].occupant->yaw == s.yaw);
	CHECK(back.second.size() == layout[0].groups.size() && near(back.second[0].position.x, 101, 0.001f));
}

// The squads' requests and answers, and the spawn groups, as events
// (IssueSquadOrder 0x0050dfe0 / 0x0050e220, SetAcceptOrder 0x0050de40 /
// 0x0050dd90, CreateSpawnGroup 0x005126b0 / 0x005125c0), and the teams'
// networkable (0x0055fe30 / 0x00560ff0) through a RemoteWorld.
TEST(Net_SquadRequestSpawnGroupAndTeamEvents)
{
	const auto roundTrip = [](const net::GameEvent& e, net::GameEvent& back) {
		net::BitWriter out;
		if (!net::writeGameEvent(out, e)) {
			return false;
		}
		net::BitReader in(out.data().data(), out.data().size());
		return net::readGameEvent(in, back) && back.type == e.type && back.values == e.values;
	};
	net::SquadOrderInfo order;
	order.squad = 3;
	order.team = 2;
	order.kind = 1;
	order.floats = {1.5f, -2, 300, 4, 5, 6, 7, 8, 9};
	order.store = net::kSquadOrderStoreRequest;
	net::GameEvent back;
	CHECK(roundTrip(net::makeSquadOrder(order), back));
	net::SquadOrderInfo parsed;
	CHECK(net::parseSquadOrder(back, parsed));
	CHECK(parsed.squad == 3 && parsed.team == 2 && parsed.kind == 1 && parsed.store == 2 && parsed.object == 0);
	CHECK(parsed.point().x == 1.5f && parsed.point().y == -2 && parsed.point().z == 300 && parsed.floats[8] == 9);
	// The floats go x, x, x, y, y, y, z, z, z (+0x10, +0x1c, +0x28, ...).
	CHECK(back.f(4) == 1.5f && back.f(5) == 4 && back.f(7) == -2);
	order.object = 77;
	CHECK(roundTrip(net::makeSquadOrder(order), back) && net::parseSquadOrder(back, parsed) && parsed.object == 77);
	net::AcceptOrderInfo answer;
	answer.squad = 3;
	answer.team = 2;
	answer.store = 2;
	answer.kind = 1;
	net::AcceptOrderInfo answered;
	CHECK(roundTrip(net::makeAcceptOrder(answer), back) && net::parseAcceptOrder(back, answered));
	CHECK(answered.squad == 3 && answered.team == 2 && answered.store == 2 && answered.kind == 1 && !answered.flag);
	net::SpawnGroupInfo group;
	group.id = 0x3f;
	group.team = 1;
	group.netId = net::spawnGroupNetId(group.id);
	group.hasPoints = true;
	net::SpawnGroupInfo got;
	CHECK(roundTrip(net::makeCreateSpawnGroup(group), back) && net::parseSpawnGroup(back, got));
	CHECK(got.id == 0x3f && got.team == 1 && got.netId == 0x241);
	CHECK(net::spawnGroupNetId(0xc0) == 0x242);
	net::SpawnGroupInfo mobileGroup;
	mobileGroup.id = 0xc0;
	mobileGroup.team = 1;
	mobileGroup.netId = net::spawnGroupNetId(mobileGroup.id);
	net::SpawnGroupInfo mobileGot;
	CHECK(roundTrip(net::makeCreateSpawnGroup(mobileGroup), back) && net::parseSpawnGroup(back, mobileGot));
	CHECK(mobileGot.id == 0xc0 && mobileGot.netId == 0x242);
	CHECK(net::spawnGroupNetId(0x40) == 0);
	CHECK(net::spawnGroupNetId(0xbf) == 0);
	net::SpawnGroupState stateInfo;
	stateInfo.mask = 0x01 | 0x08 | 0x10 | 0x20;
	stateInfo.mapX = 18;
	stateInfo.mapZ = 229;
	stateInfo.value4c = 3;
	stateInfo.hasPoints = true;
	stateInfo.pointFlag = false;
	net::BitWriter groupState;
	net::writeSpawnGroupState(groupState, stateInfo);
	net::BitReader groupStateInput(groupState.data().data(), groupState.data().size());
	groupStateInput.limit(groupState.bits());
	net::SpawnGroupState decodedState;
	CHECK(net::readSpawnGroupState(groupStateInput, decodedState));
	CHECK(groupStateInput.position() == groupState.bits());
	net::SpawnGroupInfo stateBack;
	net::applySpawnGroupState(decodedState, stateBack);
	CHECK(stateBack.mapX == 18 && stateBack.mapZ == 229 && stateBack.squad == 3 && stateBack.active);

	net::RemoteWorld world;
	world.setTerrainBounds(-512, -256, 1024, 512);
	CHECK(world.apply(net::makeCreateSpawnGroup(group)) && world.spawnGroups().count(0x3f) == 1);
	CHECK(world.spawnGroup(0x3f) && world.spawnGroup(0x3f)->netId == 0x241);
	CHECK(world.spawnGroup(0x3f) && world.spawnGroup(0x3f)->position.x == -512 && world.spawnGroup(0x3f)->position.z == -256);
	// A group update is keyed by its own reserved netId and survives when its
	// former carrier object is absent from RemoteWorld.
	net::BitWriter movingGroup;
	net::writeSpawnGroupState(movingGroup, stateInfo);
	net::GhostBlock groupBlock;
	groupBlock.present = true;
	groupBlock.tick = 1;
	net::GhostUpdate groupUpdate;
	groupUpdate.kind = 1;
	groupUpdate.ghost = 0x241;
	groupUpdate.state = movingGroup.data();
	groupUpdate.stateBits = movingGroup.bits();
	groupBlock.updates.push_back(groupUpdate);
	world.apply(groupBlock);
	CHECK(world.object(0x241) == nullptr);
	CHECK(world.spawnGroup(0x3f) && world.spawnGroup(0x3f)->position.x > -512
		&& world.spawnGroup(0x3f)->position.z > -256 && world.spawnGroup(0x3f)->squad == 3);
	CHECK(world.apply(net::makeRemoveSpawnGroup(0x3f, 0x241)));
	CHECK(world.apply(net::makeCreateSpawnGroup(group)));
	groupBlock.tick = 1; // a delayed pre-removal update must not move the re-created group
	world.apply(groupBlock);
	CHECK(world.spawnGroup(0x3f) && world.spawnGroup(0x3f)->position.x == -512);
	groupBlock.tick = 2;
	world.apply(groupBlock);
	CHECK(world.spawnGroup(0x3f) && world.spawnGroup(0x3f)->position.x > -512);
	stateInfo.mapX = 80;
	stateInfo.mapZ = 90;
	net::BitWriter newestGroupState;
	net::writeSpawnGroupState(newestGroupState, stateInfo);
	groupBlock.updates[0].state = newestGroupState.data();
	groupBlock.updates[0].stateBits = newestGroupState.bits();
	groupBlock.tick = 3;
	world.apply(groupBlock);
	CHECK(world.spawnGroup(0x3f) && world.spawnGroup(0x3f)->mapX == 80 && world.spawnGroup(0x3f)->mapZ == 90);
	groupBlock.updates[0].state = movingGroup.data(); // An older block arriving after the newer state cannot roll the group back.
	groupBlock.updates[0].stateBits = movingGroup.bits();
	groupBlock.tick = 2;
	world.apply(groupBlock);
	CHECK(world.spawnGroup(0x3f) && world.spawnGroup(0x3f)->mapX == 80 && world.spawnGroup(0x3f)->mapZ == 90);
	groupBlock.updates[0].state = movingGroup.data();
	groupBlock.updates[0].stateBits = 20; // Malformed after mapX: decode must not partially mutate the stored group.
	groupBlock.tick = 4;
	world.apply(groupBlock);
	CHECK(world.spawnGroup(0x3f) && world.spawnGroup(0x3f)->mapX == 80 && world.spawnGroup(0x3f)->mapZ == 90);
	order.object = 0;
	CHECK(world.apply(net::makeSquadOrder(order)) && world.squadRequests(2).size() == 1 && world.squadRequests(1).empty());
	CHECK(world.apply(net::makeAcceptOrder(answer)) && world.squadRequests(2).empty());
	CHECK(world.apply(net::makeRemoveSpawnGroup(0x3f, 0x241)) && world.spawnGroups().empty());
	world.clear();
	CHECK(world.apply(net::makeCreateSpawnGroup(group)));
	groupBlock.updates[0].state = movingGroup.data();
	groupBlock.updates[0].stateBits = movingGroup.bits();
	groupBlock.tick = 1; // A new remote round may restart at a lower tick.
	world.apply(groupBlock);
	CHECK(world.spawnGroup(0x3f) && world.spawnGroup(0x3f)->mapX == 18 && world.spawnGroup(0x3f)->mapZ == 229);
	// Tickets: the bits 0x400 / 0x400000, sign + 17 bits each; an update
	// with one team keeps the other's.
	CHECK(world.tickets(1) == -1);
	net::TeamNetState teams;
	teams.setTickets(1, 220);
	teams.setTickets(2, 9999, true, -5);
	net::BitWriter state;
	net::encodeTeamState(state, teams);
	CHECK(state.bits() == 32 + 2 * 37);
	net::GhostBlock block;
	block.present = true;
	net::GhostUpdate update;
	update.kind = 1;
	update.ghost = net::kTeamStateGhost;
	update.state = state.data();
	update.stateBits = state.bits();
	block.updates.push_back(update);
	world.apply(block);
	CHECK(world.tickets(1) == 220 && world.tickets(2) == 9999 && world.teamState().values[22][2] == -5);
	net::TeamNetState one;
	one.setTickets(1, 219);
	net::BitWriter second;
	net::encodeTeamState(second, one);
	block.updates[0].state = second.data();
	block.updates[0].stateBits = second.bits();
	world.apply(block);
	CHECK(world.tickets(1) == 219 && world.tickets(2) == 9999 && world.objectList().empty());
}

// The player networkable's fire states (0x00596100 / 0x005981a0: masks
// 0x40, 0x80, 0x20000, each the on bit and, when on, the group's firearm:
// rounds + 1 in 7 bits, the fire mode, a flag, the 6- or 8-bit value, 4
// bits) and the presses (0x4000000, 2 bits); the Spotted event (0x1d) and
// its message's 0x18 bytes (0x0050e910).
TEST(NetGame_PlayerFireStateAndSpotted)
{
	net::NetworkableHints h;
	h.kind = net::NetworkableKind::Player;
	net::NetworkableState s;
	s.kind = net::NetworkableKind::Player;
	s.mask = 0x1 | 0x20 | 0x40 | 0x80 | 0x20000 | 0x4000000;
	s.player.alive = true;
	s.player.manDown = true;
	s.player.spawnTick = 1234;
	s.player.fire[0].on = true;
	s.player.fire[0].rounds = 17;
	s.player.fire[0].fireMode = 2;
	s.player.fire[0].heat = 0.5f;
	s.player.fire[0].flags = 5;
	s.player.fire[1].on = false;
	s.player.fire[2].on = true;
	s.player.fire[2].rounds = -1;
	s.player.fire[2].heat = 4.0f; // the 8-bit form
	s.player.firePresses = 3;
	net::BitWriter out;
	net::encodeNetworkable(out, h, nullptr, s);
	net::BitReader in(out.data().data(), out.data().size());
	net::NetworkableState back;
	CHECK(net::decodeNetworkable(in, h, {}, back) && back.complete);
	CHECK(back.player.hasSpawnTick && back.player.manDown && back.player.spawnTick == 1234);
	CHECK(back.player.fireMask == (0x40u | 0x80u | 0x20000u) && back.player.firePresses == 3);
	CHECK(back.player.fire[0].on && back.player.fire[0].rounds == 17 && back.player.fire[0].fireMode == 2
		&& std::abs(back.player.fire[0].heat - 0.5f) < 0.02f && back.player.fire[0].flags == 5);
	CHECK(!back.player.fire[1].on && back.player.fire[1].rounds == -1);
	CHECK(back.player.fire[2].on && back.player.fire[2].rounds == -1 && std::abs(back.player.fire[2].heat - 4.0f) < 0.05f);

	net::SpottedInfo spot;
	spot.spotter = 545;
	spot.spotted = 601;
	spot.x = 12.5f;
	spot.z = -3;
	spot.team = 2;
	spot.value = 7;
	spot.message = 0x2e;
	net::BitWriter ev;
	CHECK(net::writeGameEvent(ev, net::makeSpotted(spot)));
	net::BitReader evIn(ev.data().data(), ev.data().size());
	net::GameEvent read;
	net::SpottedInfo got;
	CHECK(net::readGameEvent(evIn, read) && net::parseSpotted(read, got));
	CHECK(got.spotter == 545 && got.spotted == 601 && got.x == 12.5f && got.z == -3 && got.team == 2 && got.value == 7
		&& got.message == 0x2e);
	const std::string bytes = net::spottedPayload(spot);
	CHECK(bytes.size() == 0x18);
	net::SpottedInfo fromBytes;
	CHECK(net::parseSpottedPayload(bytes, 0x33, fromBytes));
	CHECK(fromBytes.spotter == 545 && fromBytes.spotted == 601 && fromBytes.team == 2 && fromBytes.x == 12.5f
		&& fromBytes.value == 7 && fromBytes.message == 0x33);
}

// A seat with cameras (0x00605650): each weapon group's active weapon,
// its place in the group + 1 in 9 bits (masks 1, 2, 4), which the host
// sends so the clients fire the right gun from the occupant's fire state
// (RemoteGuns.h).
TEST(NetGame_SeatActiveWeapons)
{
	net::NetworkableHints h;
	h.kind = net::NetworkableKind::PlayerControlObject;
	h.seatCameras = 2;
	net::NetworkableState s;
	s.kind = net::NetworkableKind::PlayerControlObject;
	s.mask = 0x1 | 0x2;
	s.seatWeapon[0] = 1;
	s.seatWeapon[1] = 0;
	net::BitWriter out;
	net::encodeNetworkable(out, h, nullptr, s);
	net::BitReader in(out.data().data(), out.data().size());
	net::NetworkableState back;
	CHECK(net::decodeNetworkable(in, h, {}, back) && back.complete);
	CHECK(back.mask == 3 && back.seatWeapon[0] == 1 && back.seatWeapon[1] == 0 && back.seatWeapon[2] == -1);
}

// The walker's legs on a client (0x00650530 from the MechLegs networkable's
// state +0x1bc and held flag +0x1c0): the messages its animation system
// takes, nothing while the input no longer holds.
TEST(NetGame_MechLegsMessages)
{
	CHECK(net::mechLegsMessages(1, true) == 0x80);
	CHECK(net::mechLegsMessages(2, true) == 0x100);
	CHECK(net::mechLegsMessages(3, true) == 0x400);
	CHECK(net::mechLegsMessages(4, true) == 0x200);
	CHECK(net::mechLegsMessages(5, true) == 0x10);
	CHECK(net::mechLegsMessages(1, false) == 0);
	CHECK(net::mechLegsMessages(0, true) == 0);
}

// The armour's hit points are floats the network truncates (armor vtable
// 0x8c): the Titans' "6e+006" is 6,000,000 hit points, so their ghosts'
// hit points span 6,000,000 + 3,000,000 + 1 values, not 6 + 3 + 1, and a
// client reads the Titan's armour as the server has it (its sync moves it
// only above 60 %).
TEST(NetGame_HitPointHintsTakeFloats)
{
	dice::hfe::world::ObjectTemplateManager templates;
	dice::hfe::world::ObjectTemplate* titan = templates.create("PlayerControlObject", "titan_like");
	titan->settings()["networkableInfo"] = "Info";
	titan->settings()["armor.maxHitPoints"] = "6e+006";
	titan->settings()["armor.wreckHitPoints"] = "3e+006";
	const net::NetworkableHints h = net::networkableHintsFrom(templates, *titan, false);
	CHECK(h.hasArmor && h.maxHitPoints == 6000000 && h.wreckHitPoints == 3000000);
	net::NetworkableState s;
	s.kind = net::NetworkableKind::SimpleObject;
	s.mask = 0x10;
	s.flag = true; // a Titan (0x00561d90): no node vectors
	s.health = 3600000;
	net::BitWriter out;
	net::encodeNetworkable(out, h, nullptr, s);
	net::BitReader in(out.data().data(), out.data().size());
	net::NetworkableState back;
	CHECK(net::decodeNetworkable(in, h, {}, back) && back.flag && back.hasHealth && back.health == 3600000);
}

// ECPhysicsETitanSync's 0x24 bytes (0x0050f160 / 0x005ab040): the team,
// the last order's tick and target, the last state's tick, velocity and
// position across x and z, as PostRemote 9/0 or 9/2.
TEST(NetGame_TitanSyncPayload)
{
	net::TitanSyncInfo info;
	info.team = 2;
	info.orderTick = 1894;
	info.targetX = -250;
	info.targetZ = 7;
	info.stateTick = 1834;
	info.velocityX = 1.0625f;
	info.velocityZ = -0.25f;
	info.x = -423.621f;
	info.z = 2.536f;
	const std::string bytes = net::titanSyncPayload(info);
	CHECK(bytes.size() == 0x24 && bytes[0] == 2);
	uint32_t tick = 0;
	std::memcpy(&tick, bytes.data() + 4, 4);
	CHECK(tick == 1894);
	const net::GameEvent e = net::makePostRemote(net::kMsgPhysicsCategory, net::kTitanSyncState, bytes);
	net::PostRemoteInfo remote;
	net::TitanSyncInfo back;
	CHECK(net::parsePostRemote(e, remote) && remote.category == 9 && remote.id == 2 && net::parseTitanSync(remote.payload, back));
	CHECK(back.team == 2 && back.orderTick == 1894 && back.targetX == -250 && back.targetZ == 7 && back.stateTick == 1834);
	CHECK(back.velocityX == 1.0625f && back.velocityZ == -0.25f && back.x == -423.621f && back.z == 2.536f);
	CHECK(!net::parseTitanSync(bytes.substr(0, 0x20), back));
}

// The squad radar's reports and the radio spots are timed by the server's
// ticks, which start again with a new level: a map change and clear() drop
// them, and a new report drops the ones that ran out.
TEST(NetGame_RemoteWorldSquadReportsEndWithTheLevel)
{
	net::RemoteWorld world;
	world.apply(net::makeDataBlockStart(2, 0)); // the first level
	auto report = [&](uint32_t kind, uint32_t seconds, uint32_t player) {
		net::GameEvent e;
		e.type = net::kEvSquadRadar;
		e.values = {kind, 0, 1, seconds, player};
		CHECK(world.apply(e));
	};
	report(0, 10, 5);
	CHECK(world.squadReportedPlayers() == std::vector<int>({5}));
	CHECK(world.radarPlayers() == std::vector<int>({5}));
	world.apply(net::makeDataBlockStart(2, 0)); // a map change
	CHECK(world.squadReportedPlayers().empty() && world.radarPlayers().empty());
	report(1, 10, 6);
	CHECK(world.squadReportedPlayers() == std::vector<int>({6}));
	world.clear();
	CHECK(world.squadReportedPlayers().empty());
}

// A dead (never spawned) player's control-object record is for a camera
// or a ghost we have no object for (live: a retail co-op server's ghost
// 257 at a fixed place while we waited to spawn): he stays dead, so his
// spawn screen shows. A soldier's record makes him alive.
TEST(NetGame_ControlRecordOfNoBodyLeavesThePlayerDead)
{
	net::RemoteWorld world;
	net::CreatePlayerInfo me;
	me.id = 0;
	me.team = 2;
	me.name = "Tester";
	world.apply(net::makeCreatePlayer(me));
	CHECK(world.localPlayer() == 0 && world.player(0) && !world.player(0)->alive);
	net::GhostBlock ghosts;
	ghosts.present = true;
	ghosts.tick = 10;
	net::ControlObjectRecord control;
	control.ghost = 257;
	control.position = {-455, 66, -55};
	ghosts.control = control;
	world.apply(ghosts);
	CHECK(world.player(0) && !world.player(0)->alive && world.player(0)->soldierGhost == 0);
	net::CreateObjectInfo soldier;
	soldier.templateId = 11;
	soldier.ghost = 300;
	soldier.team = 2;
	soldier.hasPosition = true;
	world.apply(net::makeCreateObject(soldier));
	ghosts.tick = 11;
	ghosts.control->ghost = 300;
	ghosts.control->kit = 673; // the soldier's kit (live: HandlePickup's), not a vehicle
	world.apply(ghosts);
	CHECK(world.player(0) && world.player(0)->alive && world.player(0)->soldierGhost == 300);
	CHECK(world.controlObject().kit == 673 && world.controlObject().vehicle == 0);
}

// --play's spawn group: one the server offers our team with points (as
// L1's co-op server listed them: control points 1-5, squads' from 192
// without points), never -1, which a retail server never spawns at
// (0x004bef90 looks the id up and checks its team).
TEST(NetGame_SpawnGroupForTeam)
{
	net::RemoteWorld world;
	CHECK(world.spawnGroupFor(2) == -1);
	const auto group = [&world](int id, int team, bool points) {
		net::SpawnGroupInfo g;
		g.id = id;
		g.team = team;
		g.hasPoints = points;
		g.netId = static_cast<uint16_t>(500 + id);
		world.apply(net::makeCreateSpawnGroup(g));
	};
	group(192, 1, false);
	group(193, 2, false);
	CHECK(world.spawnGroupFor(1) == -1 && world.spawnGroupFor(2) == -1);
	group(2, 0, true);
	group(4, 1, true);
	group(5, 2, true);
	group(1, 2, true);
	CHECK(world.spawnGroupFor(2) == 1 && world.spawnGroupFor(1) == 4 && world.spawnGroupFor(0) == 2);
}
