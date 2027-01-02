// The server side (GameServer, the QR2 query responder and LAN search,
// HostedGame) against the rewrite's own client, over UDP on 127.0.0.1.
#include "TestMain.h"

#include "Console/Console.h"
#include "Console/ConsoleBinding.h"
#include "Animation/FirstPerson.h"
#include "Game/Bots.h"
#include "Game/CombatAreas.h"
#include "Game/GameLogic.h"
#include "Game/GameWorld.h"
#include "Game/TickTimer.h"
#include "IO/File/FileManager.h"
#include "Input/ControlMap.h"
#include "Main/HostedGame.h"
#include "Main/HudMenusComm.h"
#include "Main/HudWorld.h"
#include "Main/Prediction.h"
#include "Main/RemoteGuns.h"
#include "Main/SpawnGroupMarkers.h"
#include "Main/Viewer.h"
#include "Physics/CollisionTemplateManager.h"
#include "Physics/MaterialManager.h"
#include "Net/BitStream.h"
#include "Net/ContentCheck.h"
#include "Net/GameProtocol.h"
#include "Net/GameClient.h"
#include "Net/GameServer.h"
#include "Net/ServerQuery.h"
#include "Net/ServerSettings.h"
#include "World/Object.h"
#include "World/ObjectTemplateManager.h"
#include "World/TemplateFiles.h"
#include "World/WorldConsole.h"
#include "TitanLevel.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <cmath>
#include <limits>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <thread>
#include <tuple>

namespace net = dice::hfe::net;
namespace host = dice::hfe::host;

namespace {

bool pumpUntil(const std::function<void()>& step, const std::function<bool()>& done, int milliseconds = 4000)
{
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
	while (std::chrono::steady_clock::now() < deadline) {
		step();
		if (done()) {
			return true;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}
	return false;
}

} // namespace

TEST(NetHost_ServerHandshakeEventsAndMoves)
{
	net::GameServer server;
	net::GameServerOptions options;
	options.port = 0;
	CHECK(server.start(options));
	int joined = -1;
	std::vector<net::GameEvent> events;
	std::vector<net::PlayerMove> moves;
	server.onJoined = [&](int client) { joined = client; };
	server.onEvent = [&](int, const net::GameEvent& e) { events.push_back(e); };
	server.onMove = [&](int, const net::PlayerMove& m) { moves.push_back(m); };

	net::GameClient client;
	net::GameClientOptions clientOptions;
	clientOptions.playerName = "Joiner";
	CHECK(client.connect("127.0.0.1", server.port(), clientOptions));
	const auto step = [&] {
		client.update();
		server.poll();
		server.sendTick([&](int) {
			net::GhostBlock block;
			block.present = true;
			block.tick = 77;
			net::ControlObjectRecord control;
			control.ghost = 9;
			control.position = {1, 2, 3};
			block.control = control;
			return block;
		});
	};
	// The challenge answered and the connection type given: joined.
	CHECK(pumpUntil(step, [&] { return joined > 0; }));
	CHECK(server.client(joined) && server.client(joined)->cdKeyHash.size() == 32);
	// Our player: the client's name goes up, its moves follow.
	net::CreatePlayerInfo me;
	me.id = 4;
	me.team = 2;
	me.name = "Player1";
	server.send(joined, net::makeCreatePlayer(me));
	net::PlayerInput input;
	input.set(net::kPIThrottle, 1);
	client.setInput(input);
	CHECK(pumpUntil(step, [&] { return !events.empty() && moves.size() >= 3; }));
	CHECK(client.world().localPlayer() == 4);
	CHECK(!events.empty() && events[0].type == net::kEvChangePlayerName && events[0].i(0) == 4
		&& events[0].text(0).substr(0, 6) == "Joiner");
	bool ordered = true;
	for (size_t i = 1; i < moves.size(); ++i) {
		ordered = ordered && moves[i].index == moves[i - 1].index + 1;
	}
	CHECK(ordered && moves.back().axis(net::kPIThrottle) == 1);
	// The ghost block reaches the client (a record for a ghost it has no
	// object for: no control object of ours, RemoteWorld::hasControlObject).
	CHECK(pumpUntil(step, [&] { return client.world().controlRecords() > 0; }));
	CHECK(!client.world().hasControlObject());
	CHECK(client.world().serverTick() == 77 && client.world().controlObject().position.z == 3);
	// Kicked.
	server.kick(joined, 3);
	CHECK(pumpUntil(step, [&] { return client.state() != net::GameClient::State::Connected; }));
	CHECK(server.clients().empty());
}

TEST(NetHost_ServerRefusals)
{
	net::GameServer server;
	net::GameServerOptions options;
	options.port = 0;
	options.password = "secret";
	CHECK(server.start(options));
	net::GameClient client;
	CHECK(client.connect("127.0.0.1", server.port()));
	CHECK(pumpUntil([&] { client.update(); server.poll(); }, [&] { return client.state() == net::GameClient::State::Refused; }));
	CHECK(client.connectResult().reason == 0x11);
}

TEST(NetHost_QueryAndLanSearch)
{
	net::ServerReport report;
	report.keys = {{"hostname", "Loopback"}, {"mapname", "Camp_Gibraltar"}, {"gametype", "gpm_cq"}, {"numplayers", "3"},
		{"maxplayers", "32"}, {"hostport", "17567"}, {"gamevariant", "bf2142"}, {"password", "0"}, {"gamever", "1.10.112.0"}};
	report.players = {{"Tester", 10, 50, 1, 2, 0, 7}, {"Bot1", 3, 0, 2, 5, 0, 0}};
	// The echo of the LAN search: type 5, the key, the data.
	const std::vector<uint8_t> echo = net::qr2Answer(net::qr2LanProbe(), report);
	CHECK(echo.size() == 6 && echo[0] == 5);
	// A query with player keys, read back.
	const std::vector<uint8_t> keys {1, 5, 8}, playerKeys {21, 22, 25};
	const std::vector<uint8_t> answer = net::qr2Answer(net::qr2Query(0x01020304, keys, playerKeys), report);
	net::ServerReport back;
	CHECK(net::parseQr2Reply(answer, 0x01020304, keys, playerKeys, back));
	CHECK(back.keys["hostname"] == "Loopback" && back.keys["mapname"] == "Camp_Gibraltar" && back.keys["numplayers"] == "3");
	CHECK(back.players.size() == 2 && back.players[0].name == "Tester" && back.players[0].score == 10
		&& back.players[1].team == 2);
	CHECK(!net::parseQr2Reply(answer, 0x05060708, keys, playerKeys, back));

	// The LAN search finds a responder on this machine.
	net::QueryServer responder;
	CHECK(responder.start(0));
	std::thread serving([&] {
		const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
		while (std::chrono::steady_clock::now() < until) {
			responder.poll([&] { return report; });
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
		}
	});
	const auto found = net::browseLan("127.0.0.1", responder.port(), responder.port(), 300);
	serving.join();
	CHECK(found.size() == 1);
	if (found.size() == 1) {
		CHECK(found[0].ip == "127.0.0.1" && found[0].port == responder.port());
		CHECK(found[0].fields.at("hostname") == "Loopback" && found[0].fields.at("hostport") == "17567");
	}
}

// The rules a hosted game reports (the server key callback 0x00578bb0
// over 0x006423d0's fields), found by the LAN search's keys as the server
// info popup reads them (0x004661a0).
TEST(NetHost_ReportedRules)
{
	dice::hfe::world::ObjectTemplateManager templates;
	dice::hfe::world::ObjectManager objects;
	dice::hfe::game::GameWorld round(templates, objects);
	dice::hfe::game::GameLogic logic;
	round.startRound();
	logic.startRound();
	net::ServerSettings sv;
	sv.soldierFriendlyFire = 100;
	sv.roundsPerMap = 2;
	sv.spawnTime = 12;
	sv.timeLimit = 1800;
	sv.ticketRatio = 150;
	sv.teamRatioPercent = 110;
	sv.autoBalanceTeam = true;
	sv.allowSpectators = true;
	host::HostSetup setup;
	setup.level = "Camp_Gibraltar";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	setup.settings = &sv;
	host::HostedGame hosted(round, logic, templates, setup);
	net::ServerReport report = hosted.report();
	CHECK(report.keys["bf2142_friendlyfire"] == "1" && report.keys["roundtime"] == "2" && report.keys["timelimit"] == "1800");
	CHECK(std::atof(report.keys["bf2142_spawntime"].c_str()) == 12.0 && report.keys["bf2142_ticketratio"] == "150");
	CHECK(std::atof(report.keys["bf2142_teamratio"].c_str()) == 110.0 && report.keys["bf2142_autobalanced"] == "1");
	CHECK(report.keys["bf2142_allow_spectators"] == "1" && report.keys["bf2142_tkmode"] == "Punish");
	// Under 100 per cent soldier friendly fire it reports none; a ranked
	// server its fixed rules (0x00430f60 / 0x00430fa0 / 0x00430fc0).
	sv.soldierFriendlyFire = 50;
	sv.ranked = true;
	report = hosted.report();
	CHECK(report.keys["bf2142_friendlyfire"] == "0" && report.keys["bf2142_ticketratio"] == "100");
	CHECK(std::atof(report.keys["bf2142_spawntime"].c_str()) == 15.0 && std::atof(report.keys["bf2142_teamratio"].c_str()) == 100.0);

	// Without settings (the menu's server): the round's own friendly fire.
	setup.settings = nullptr;
	for (const int percent : {100, 25}) {
		setup.soldierFriendlyFire = percent;
		host::HostedGame local(round, logic, templates, setup);
		CHECK(local.report().keys["bf2142_friendlyfire"] == (percent == 100 ? "1" : "0"));
	}

	// The keys travel: the game's own ids (0x005785b0) by name, asked by the LAN search.
	CHECK(net::qr2KeyId("bf2142_friendlyfire") == 0x3b && net::qr2KeyId("bf2142_allow_spectators") == 0x51);
	CHECK(net::qr2KeyId("") == -1);
	const std::vector<uint8_t>& keys = net::lanQueryKeys();
	net::ServerReport back;
	CHECK(net::parseQr2Reply(net::qr2Answer(net::qr2Query(7, keys), report), 7, keys, {}, back));
	for (const char* key : {"bf2142_friendlyfire", "roundtime", "bf2142_spawntime", "timelimit", "bf2142_ticketratio",
			 "bf2142_teamratio", "bf2142_autobalanced", "bf2142_allow_spectators"}) {
		CHECK(back.keys.count(key) == 1 && back.keys[key] == report.keys[key]);
	}
}

TEST(NetHost_QuaternionRoundTrip)
{
	for (const auto& [yaw, pitch, roll] : std::vector<std::tuple<float, float, float>> {
			 {0, 0, 0}, {90, 0, 0}, {-135, 20, 5}, {30, -40, 170}}) {
		float y = 0, p = 0, r = 0;
		host::yawPitchRollFromQuaternion(host::quaternionFromYawPitchRoll(yaw, pitch, roll), y, p, r);
		CHECK(std::fabs(std::remainder(y - yaw, 360.0f)) < 0.05f && std::fabs(p - pitch) < 0.05f
			&& std::fabs(std::remainder(r - roll, 360.0f)) < 0.05f);
	}
}

TEST(NetHost_FieldUpgradeCreditSpendAndEquip)
{
	using namespace dice::hfe;
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	templates.registerType(1, "Kit");
	templates.registerType(2, "ItemContainer");
	auto* kit = templates.create("Kit", "PAC");
	kit->children().push_back({"One", {}, {}});
	kit->children().push_back({"Two", {}, {}});
	for (const std::string name : {"One", "Two"}) {
		auto* unlock = templates.create("ItemContainer", name);
		unlock->settings()["unlockLevel"] = name == "One" ? "0" : "1";
		unlock->children().push_back({name + "Item", {}, {}});
	}
	game::GameWorld round(templates, objects);
	game::GameLogic logic;
	logic.team(1).kits.push_back({"PAC", "soldier", ""});
	round.startRound();
	logic.startRound();
	host::HostSetup setup;
	setup.level = "Camp_Gibraltar";
	setup.gameMode = "gpm_cq";
	setup.mapSize = 32;
	setup.gamePort = setup.queryPort = 0;
	host::HostedGame hosted(round, logic, templates, setup);
	CHECK(hosted.start());
	net::GameClient client;
	CHECK(client.connect("127.0.0.1", hosted.gamePort()));
	const auto step = [&] {
		client.update();
		hosted.tick();
	};
	CHECK(pumpUntil(step, [&] { return client.world().roundStarted() && client.world().localPlayer() >= 0; }));
	const int me = client.world().localPlayer();
	CHECK(round.joinSquad(me, 1));
	round.setSquadOrderGate(true); // a ranked server's squads (0x00430a00)
	round.setSquadOrderMax(me, 10);
	round.addSquadOrderPoints(me, 3.5);
	// A human owns every unlock: the owned masks are full (One level 0, Two
	// level 1), a field upgrade credit isn't given (nothing to pick) and a
	// spend request changes nothing.
	round.giveFieldUnlock(me);
	CHECK(pumpUntil(step, [&] {
		return client.world().fieldUnlockCredits() == 0 && client.world().squadOrderPoints() == 3.5
			&& client.world().squadOrderMax() == 10 && client.world().squadOrderBar()
			&& client.world().ownedUnlockMasks()[0] == 3;
	}));
	CHECK(round.fieldUnlocks(me) == 0 && round.ownsKitUnlock(me, "One") && round.ownsKitUnlock(me, "Two"));
	client.sendEvent(net::makeFieldUnlock(me, 0, 0, 0));
	pumpUntil(step, [] { return false; }, 200);
	CHECK(client.world().fieldUnlockCredits() == 0 && client.world().fieldUnlockMasks()[0] == 0);
	CHECK(round.fieldUnlockItems(me).empty());
	// The selection (SelectKit's masks) is what applies, of everything owned.
	client.selectKit(0, {3, -1, -1, -1});
	CHECK(pumpUntil(step, [&] { return round.unlocksOf(me, false) == std::vector<std::string> {"One", "Two"}; }));
	client.selectKit(0, {2, -1, -1, -1});
	CHECK(pumpUntil(step, [&] { return round.unlocksOf(me, false) == std::vector<std::string> {"Two"}; }));
	round.resetRound();
	CHECK(pumpUntil(step, [&] {
		return !client.world().squadOrderBar() && client.world().fieldUnlockMasks()[0] == 0
			&& client.world().ownedUnlockMasks()[0] == 3;
	}));
}

// A hosted round of nothing but its players: the join sequence (blocks 0,
// 5, 2; LoadComplete; the players and DatabaseComplete; the echo;
// StartSimulation and the game state), the client's name and kit.
TEST(NetHost_HostedGameJoin)
{
	dice::hfe::world::ObjectTemplateManager templates;
	dice::hfe::world::ObjectManager objects;
	dice::hfe::game::GameWorld round(templates, objects);
	dice::hfe::game::GameLogic logic;
	round.startRound();
	logic.startRound();
	host::HostSetup setup;
	setup.level = "Camp_Gibraltar";
	setup.gameMode = "gpm_cq";
	setup.mapSize = 32;
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, logic, templates, setup);
	CHECK(hosted.start());
	round.addPlayer("Bot1", 2, true);

	net::GameClient client;
	net::GameClientOptions options;
	options.playerName = "Joiner";
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));
	const auto step = [&] {
		client.update();
		hosted.tick();
		round.tick(1.0f / 30);
	};
	CHECK(pumpUntil(step, [&] { return client.world().hasLevel(); }));
	CHECK(client.world().level().mapName == "Camp_Gibraltar" && client.world().level().gameMode == "gpm_cq");
	CHECK(client.world().serverName() == setup.serverName && client.world().mapList().size() == 1);
	CHECK(client.world().settings().friendlyFireWithMines); // no server settings: the round's own (HostSetup)
	// The client answers the level with LoadComplete (GameClient's autoAnswer).
	CHECK(pumpUntil(step, [&] { return client.world().gameState() == 1 && client.world().roundStarted(); }));
	CHECK(client.world().localPlayer() >= 0 && client.world().playerList().size() == 2);
	const net::RemotePlayer* bot = nullptr;
	for (const net::RemotePlayer& p : client.world().playerList()) {
		bot = p.name == "Bot1" ? client.world().player(p.id) : bot;
	}
	CHECK(bot && bot->team == 2 && !bot->local);
	CHECK(pumpUntil(step, [&] {
		const net::RemotePlayer* me = client.world().player(client.world().localPlayer());
		return me && me->name == "Joiner";
	}));
	dice::hfe::game::GameWorld::PlayerInfo me;
	CHECK(round.playerInfo(client.world().localPlayer(), me) && me.team == 1 && !me.ai);
	// A chat line reaches the server from our player and goes out to those
	// its channel reaches (0x004a93b0 → 0x004a6f70), never back to its
	// sender, whose HUD showed it when sent (0x007d9b50).
	std::vector<std::string> log;
	hosted.onLog = [&log](const std::string& line) { log.push_back(line); };
	client.say("hello all");
	CHECK(pumpUntil(step, [&] { return std::find(log.begin(), log.end(), "chat Joiner: hello all") != log.end(); }));
	for (int i = 0; i < 30; ++i) {
		step();
	}
	CHECK(client.world().takeChat().empty());
	CHECK(hosted.clientCount() == 1);
	const int joinerId = client.world().localPlayer();
	client.disconnect();
	CHECK(pumpUntil(step, [&] { return hosted.clientCount() == 0; }));
	// The player went with its client (GameWorld::removePlayer): out of the
	// round's list, its id free; the next client takes it.
	dice::hfe::game::GameWorld::PlayerInfo gone;
	CHECK(!round.playerInfo(joinerId, gone) && round.playerList().size() == 1);
	net::GameClient second;
	options.playerName = "Second";
	CHECK(second.connect("127.0.0.1", hosted.gamePort(), options));
	const auto stepSecond = [&] {
		second.update();
		hosted.tick();
		round.tick(1.0f / 30);
	};
	CHECK(pumpUntil(stepSecond, [&] {
		const net::RemotePlayer* me = second.world().player(second.world().localPlayer());
		return me && me->name == "Second";
	}));
	CHECK(second.world().localPlayer() == joinerId && round.playerList().size() == 2);
	second.disconnect();
	CHECK(pumpUntil(stepSecond, [&] { return hosted.clientCount() == 0; }));
}

// What a joined game's HUD reads from the server (main.cpp's updateHud
// through HudWorld): the teams' tickets (ghost 0x201), the players with
// their squads, a squad leader's request to the commander and the
// commander's answer (IssueSquadOrder / SetAcceptOrder with store 2,
// 2/0x1e), and the host's own player's vote replies.
TEST(NetHost_JoinedHudStateAndRequests)
{
	dice::hfe::world::ObjectTemplateManager templates;
	templates.registerType(1, "SupplyObject");
	auto* targetTemplate = templates.create("SupplyObject", "order_target");
	targetTemplate->settings()["sharedStorageSize"] = "500";
	targetTemplate->settings()["networkableInfo"] = "BasicInfo";
	dice::hfe::world::ObjectManager objects;
	dice::hfe::game::GameWorld round(templates, objects);
	dice::hfe::game::GameLogic logic;
	round.startRound();
	logic.startRound();
	logic.setTickets(1, 150);
	logic.setTickets(2, 99);
	host::HostSetup setup;
	setup.level = "Camp_Gibraltar";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, logic, templates, setup);
	CHECK(hosted.start());

	net::GameClient client;
	net::GameClientOptions options;
	options.playerName = "Leader";
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));
	const auto step = [&] {
		client.update();
		hosted.tick();
		round.tick(1.0f / 30);
	};
	CHECK(pumpUntil(step, [&] { return client.world().tickets(1) == 150 && client.world().tickets(2) == 99; }));
	logic.setTickets(2, 98);
	CHECK(pumpUntil(step, [&] { return client.world().tickets(2) == 98; }));
	CHECK(client.world().teamState().complete && client.world().tickets(1) == 150);
	const int me = client.world().localPlayer();
	dice::hfe::game::GameWorld::PlayerInfo mine;
	CHECK(me >= 0 && round.playerInfo(me, mine) && mine.team == 1);
	const int bot = round.addPlayer("Bot1", 1, true);
	// Our player leads squad 1; the bot commands team 1.
	CHECK(round.joinSquad(me, 1));
	round.setCommanderEnabled(true);
	CHECK(round.setCommander(1, bot));
	CHECK(pumpUntil(step, [&] {
		const net::RemotePlayer* p = client.world().player(me);
		const net::RemotePlayer* c = client.world().player(bot);
		return p && p->squad == 1 && p->squadLeader && c && c->commander;
	}));
	// The HUD's view of it.
	dice::hfe::world::ObjectManager clientObjects;
	dice::hfe::game::GameWorld clientRound(templates, clientObjects);
	std::map<uint16_t, uint32_t> ghostObjects;
	host::RemoteHudWorld hud(client.world(), clientRound, ghostObjects);
	CHECK(hud.joined() && hud.localPlayer() == me && hud.playerList().size() == 2 && hud.playerTeam() == 1);
	CHECK(hud.tickets(1) == 150 && hud.tickets(2) == 98 && hud.commander(1) == bot && hud.commander(2) == -1);
	dice::hfe::game::GameWorld::PlayerInfo info;
	CHECK(hud.playerInfo(me, info) && info.squadLeader && info.squad == 1 && info.name == "Leader");
	host::LocalHudWorld local(round, logic);
	CHECK(!local.joined() && local.tickets(1) == 150 && local.playerList().size() == 2);
	// A request for the UAV at a point: stored on the server, sent back to
	// everyone (store 2) and the leader's 2/0x1e.
	client.requestAsset(2, {10, 0, 20});
	bool sent = false;
	CHECK(pumpUntil(step, [&] {
		for (const net::PostRemoteInfo& m : client.world().takeMessages()) {
			sent = sent || (m.category == 2 && m.id == 0x1e && m.payloadInt() == 2);
		}
		return sent && round.squadRequest(1, 1, 2) && client.world().squadRequests(1).size() == 1;
	}));
	const auto requests = hud.squadRequests(1);
	CHECK(requests.size() == 1);
	if (requests.size() == 1) {
		CHECK(requests[0].squad == 1 && requests[0].kind == 2);
		CHECK(std::abs(requests[0].position.x - 10) < 1e-3f && std::abs(requests[0].position.z - 20) < 1e-3f);
	}
	// Only a leader or the commander may answer; the leader's answer here
	// (SetAcceptOrder) takes it off everywhere.
	client.answerRequest(1, 2);
	CHECK(pumpUntil(step, [&] { return !round.squadRequest(1, 1, 2) && client.world().squadRequests(1).empty(); }));
	// A request stored on the host (its own leader's) reaches the client too.
	CHECK(round.storeSquadRequest(1, 1, 3, {1, 2, 3}));
	CHECK(pumpUntil(step, [&] { return client.world().squadRequests(1).size() == 1; }));
	round.removeSquadRequest(1, 1, 3);
	CHECK(pumpUntil(step, [&] { return client.world().squadRequests(1).empty(); }));
	// The leader's Request event of kind 1 (0x00512100): in a mode the AI answers (co-op) it reaches the AI as an event
	// for his squad; in conquest nothing follows.
	round.setAiRunning(true);
	round.setGameMode("gpm_coop");
	client.squadRequest(1);
	std::vector<std::pair<int, int>> asked;
	CHECK(pumpUntil(step, [&] {
		for (const auto& a : round.takeNewOrderRequests()) {
			asked.push_back(a);
		}
		return !asked.empty();
	}));
	CHECK(asked[0] == std::make_pair(1, 1));
	round.setGameMode("gpm_cq");
	for (int i = 0; i < 30; ++i) {
		step();
	}
	round.takeNewOrderRequests();
	client.squadRequest(1);
	for (int i = 0; i < 60; ++i) {
		step();
	}
	CHECK(round.takeNewOrderRequests().empty());
	// A leader's order on an object (the record's object bit and ghost, no point): the host keeps the object and the
	// object's position, and sends the ghost back to everyone.
	{
		dice::hfe::world::Object* target = objects.create(targetTemplate, {40, 0, 50});
		CHECK(target != nullptr);
		const uint32_t targetId = target ? target->id() : 0;
		CHECK(pumpUntil(step, [&] { return hosted.ghostOfObject(targetId) != 0; }));
		const uint16_t ghost = hosted.ghostOfObject(targetId);
		CHECK(ghost != 0);
		if (ghost != 0) {
			client.issueOrder(0, 1, 5, {0, 0, 0}, ghost);
			CHECK(pumpUntil(step, [&] {
				const auto* o = round.squadLeaderOrder(1, 1);
				return o && o->object == targetId && std::fabs(o->position.x - 40) < 0.01f;
			}));
			CHECK(pumpUntil(step, [&] {
				const net::RemoteWorld::SquadOrder* o = client.world().squadOrder(1, 1, 0);
				return o && o->object == ghost && o->kind == 5;
			}));
		}
	}
	// The host's own player's votes: its replies come to onVoteReply (here
	// the bot stands in for the host's player: a kick vote, refused or
	// started, answers it).
	std::vector<dice::hfe::game::Votes::Reply> replies;
	hosted.onVoteReply = [&replies](const dice::hfe::game::Votes::Reply& r) { replies.push_back(r); };
	hosted.localVote(bot, dice::hfe::game::Votes::kKick, 0, me, 0);
	CHECK(!replies.empty());
	CHECK(replies.empty() || replies.front().to == -1 || replies.front().to == bot);
	client.disconnect();
	CHECK(pumpUntil(step, [&] { return hosted.clientCount() == 0; }));
}


// Two clients on a hosted round: the radio both ways (a client's message
// said in the round by its connection's player and heard by the other
// client, the game's own with no sender), the offer of command (2/0x23)
// answered by a client, the commander's tools from a client (the supply
// drop; refused from anyone else), the squads' events (a new squad by
// name, the leader's invite of a bot, unanswered, his kick), the orders both ways and
// a mutiny vote.
TEST(NetHost_RadioCommanderToolsAndSquads)
{
	dice::hfe::world::ObjectTemplateManager templates;
	templates.registerType(1, "SupplyObject");
	auto* crateTemplate = templates.create("SupplyObject", "supply_crate");
	crateTemplate->settings()["sharedStorageSize"] = "500";
	crateTemplate->settings()["networkableInfo"] = "BasicInfo";
	crateTemplate->settings()["hasCollisionPhysics"] = "1";
	crateTemplate->settings()["hasMobilePhysics"] = "1";
	crateTemplate->settings()["physicsType"] = "Mesh";
	templates.registerType(2, "OverheadCamera");
	{
		auto* camera = templates.create("OverheadCamera", "MultiPlayerOverheadCamera");
		camera->settings()["height"] = "260";
		camera->settings()["networkableInfo"] = "GhostAlwaysWithPrediction";
	}
	templates.registerType(3, "SimpleObject");
	templates.registerType(4, "RemoteControlledObject");
	templates.registerType(5, "GenericFireArm");
	auto* station = templates.create("SimpleObject", "emp_station");
	auto* control = templates.create("RemoteControlledObject", "emp_control");
	control->settings()["rcType"] = "RCOrbitalStrike";
	control->settings()["minTimeBetweenActivation"] = "5";
	auto* fireArm = templates.create("GenericFireArm", "emp_firearm");
	fireArm->settings()["fire.fireLaunchDelay"] = "2";
	station->children().push_back({control->name(), {}, {}});
	station->children().push_back({fireArm->name(), {}, {}});
	dice::hfe::world::ObjectManager objects;
	dice::hfe::game::GameWorld round(templates, objects);
	dice::hfe::game::GameLogic logic;
	round.startRound();
	logic.startRound();
	round.setCommanderEnabled(true);
	host::HostSetup setup;
	setup.level = "Camp_Gibraltar";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, logic, templates, setup);
	// The voice message table both sides have (VoiceMessages.con's order).
	const std::vector<std::string> table {"medic", "need_ammo", "roger_that", "AUTO_MOODGP_TEAM_lostcp", "supply_accept"};
	hosted.radioIndex = [&table](const std::string& voice) {
		const auto it = std::find(table.begin(), table.end(), voice);
		return it == table.end() ? -1 : static_cast<int>(it - table.begin());
	};
	hosted.radioVoice = [&table](int index) {
		return index >= 0 && static_cast<size_t>(index) < table.size() ? table[static_cast<size_t>(index)] : std::string();
	};
	std::vector<std::tuple<int, int, bool>> tools; // (player, tool, done)
	hosted.onCommanderTool = [&tools](int player, const net::CommanderToolUse& use, bool done) {
		tools.push_back({player, static_cast<int>(use.tool), done});
	};
	CHECK(hosted.start());

	net::GameClient a, b;
	for (net::GameClient* c : {&a, &b}) {
		c->world().setGhostTemplates([&templates](uint32_t id) {
			const dice::hfe::world::ObjectTemplate* t = templates.findById(id);
			return t ? net::ghostTemplateFrom(templates, *t) : net::GhostTemplateNode {};
		});
	}
	net::GameClientOptions options;
	options.playerName = "Alpha";
	CHECK(a.connect("127.0.0.1", hosted.gamePort(), options));
	options.playerName = "Bravo";
	CHECK(b.connect("127.0.0.1", hosted.gamePort(), options));
	std::vector<net::GameEvent> heardA, heardB;
	std::vector<net::PostRemoteInfo> messagesA, messagesB;
	const auto step = [&] {
		a.update();
		b.update();
		hosted.tick();
		round.tick(1.0f / 30);
		for (const net::GameEvent& e : a.world().takeUnhandled()) {
			heardA.push_back(e);
		}
		for (const net::GameEvent& e : b.world().takeUnhandled()) {
			heardB.push_back(e);
		}
		for (const net::PostRemoteInfo& m : a.world().takeMessages()) {
			messagesA.push_back(m);
		}
		for (const net::PostRemoteInfo& m : b.world().takeMessages()) {
			messagesB.push_back(m);
		}
	};
	CHECK(pumpUntil(step, [&] {
		const net::RemotePlayer* pa = a.world().player(a.world().localPlayer());
		const net::RemotePlayer* pb = b.world().player(b.world().localPlayer());
		return pa && pa->name == "Alpha" && pb && pb->name == "Bravo" && a.world().gameState() == 1 && b.world().gameState() == 1;
	}));
	const int idA = a.world().localPlayer(), idB = b.world().localPlayer();
	dice::hfe::game::GameWorld::PlayerInfo infoA, infoB;
	CHECK(round.playerInfo(idA, infoA));
	const int team = infoA.team;
	b.selectTeam(team); // 6/7, while B has no soldier
	CHECK(pumpUntil(step, [&] {
		const net::RemotePlayer* pb = b.world().player(idB);
		return round.playerInfo(idB, infoB) && infoB.team == team && pb && pb->team == team;
	}));

	// A's message to everyone (TCGlobal): said by A in the round, B hears
	// it with A as the sender (source 3); A doesn't get it back.
	const auto radioOf = [](const std::vector<net::GameEvent>& events, int index, net::RadioMessageInfo& out) {
		for (const net::GameEvent& e : events) {
			if (net::parseRadioMessage(e, out) && out.index == index) {
				return true;
			}
		}
		return false;
	};
	a.radioMessage(0, 2); // roger_that
	net::RadioMessageInfo radio;
	CHECK(pumpUntil(step, [&] { return radioOf(heardB, 2, radio); }));
	CHECK(radio.sender == idA && radio.team == team && radio.channel == 0 && radio.source == 3);
	CHECK(!radioOf(heardA, 2, radio));
	// A's chat line to all: B gets it from A, A not (0x004a93b0 →
	// 0x004a6f70; A's HUD showed it when sent).
	a.say("hello all");
	std::vector<net::ChatLine> chatB;
	CHECK(pumpUntil(step, [&] {
		for (const net::ChatLine& line : b.world().takeChat()) {
			chatB.push_back(line);
		}
		return !chatB.empty();
	}));
	CHECK(!chatB.empty() && chatB[0].text == "hello all" && chatB[0].player == idA);
	CHECK(a.world().takeChat().empty());
	// The game's own (no sender) to the team.
	round.radioMessage(-1, 13, "AUTO_MOODGP_TEAM_lostcp", team);
	CHECK(pumpUntil(step, [&] { return radioOf(heardA, 3, radio) && radioOf(heardB, 3, radio); }));
	CHECK(radio.sender == 0xff && radio.source == 0 && radio.channel == 13);

	// A applies for command; after the apply period the server offers it
	// (2/0x23) and A takes it (the Commander event's kind 0).
	a.applyForCommander();
	CHECK(pumpUntil(step, [&] {
		return std::any_of(messagesA.begin(), messagesA.end(), [](const net::PostRemoteInfo& m) { return m.category == 2 && m.id == 0x23; });
	}, 8000));
	a.answerCommanderOffer(true);
	CHECK(pumpUntil(step, [&] {
		const net::RemotePlayer* pa = a.world().player(idA);
		return round.commander(team) == idA && pa && pa->commander;
	}));

	CHECK(pumpUntil(step, [&] {
		return std::any_of(messagesA.begin(), messagesA.end(), [idA](const net::PostRemoteInfo& m) {
			return m.category == 2 && m.id == 0x21 && m.payloadInt(0) == idA;
		});
	}));

	// The commander's camera (CommanderCam 0x24: x, height, z): the server
	// makes the team's overhead camera and places it over the point at its
	// template's height (0x005f8170); the clients see it as its ghost. B's
	// (not the commander) moves nothing.
	const auto commanderCam = [](float x, float y, float z) {
		net::GameEvent cam;
		cam.type = net::kEvCommanderCam;
		for (const float v : {x, y, z}) {
			uint32_t bits = 0;
			std::memcpy(&bits, &v, 4);
			cam.values.push_back(bits);
		}
		return cam;
	};
	b.sendEvent(commanderCam(-50, 80, 70));
	a.sendEvent(commanderCam(120, 80, -30));
	net::Vec3f overhead;
	CHECK(pumpUntil(step, [&] { return b.world().overheadCamera(team, overhead); }));
	CHECK(std::abs(overhead.x - 120) < 0.01f && std::abs(overhead.z + 30) < 0.01f && std::abs(overhead.y - 260) < 0.01f);
	CHECK(hosted.overheadCamera(team) != 0 && hosted.overheadCamera(3 - team) == 0);
	a.sendEvent(commanderCam(40, 80, 10));
	CHECK(pumpUntil(step, [&] { return a.world().overheadCamera(team, overhead) && std::abs(overhead.x - 40) < 0.01f; }));

	// The commander's supply drop from his client; B's is refused.
	b.commanderTool(net::CommanderToolUse::Supplies, 30, 40);
	a.commanderTool(net::CommanderToolUse::Supplies, 10, 20);
	CHECK(pumpUntil(step, [&] { return tools.size() == 1 && !round.supplyCrates().empty(); }));
	CHECK(!tools.empty() && std::get<0>(tools[0]) == idA && std::get<2>(tools[0]));
	if (const auto crates = round.supplyCrates(); !crates.empty()) {
		const dice::hfe::world::Object* crate = objects.find(crates.front());
		CHECK(crate && std::abs(crate->position().x - 10) < 0.01f && std::abs(crate->position().z - 20) < 0.01f);
	}
	const auto seesCrate = [&](bool landed) {
		for (const net::RemoteObject& ghost : b.world().objectList()) {
			if (ghost.templateId == crateTemplate->id() && ghost.hasPosition && ghost.supplyLanded == landed) {
				return true;
			}
		}
		return false;
	};
	CHECK(pumpUntil(step, [&] { return seesCrate(false); }));
	if (const auto crates = round.supplyCrates(); !crates.empty()) {
		round.supplyObjectContact(crates.front(), 0);
	}
	CHECK(pumpUntil(step, [&] { return seesCrate(true); }));
	// Again too soon: refused by the round.
	a.commanderTool(net::CommanderToolUse::Supplies, 10, 20);
	CHECK(pumpUntil(step, [&] { return tools.size() == 2; }));
	CHECK(tools.size() == 2 && !std::get<2>(tools[1]));

	// A refusal goes to the requesting commander alone and must produce a
	// reply too, without scheduling or starting a strike timer.
	const auto strikeStatuses = [](const std::vector<net::PostRemoteInfo>& messages) {
		std::vector<net::CommanderStrikeStatus> statuses;
		for (const auto& message : messages) {
			if (net::CommanderStrikeStatus status; net::parseCommanderStrikeStatus(message, status)) {
				statuses.push_back(status);
			}
		}
		return statuses;
	};
	a.commanderTool(net::CommanderToolUse::OrbitalStrike, 75, -25);
	CHECK(pumpUntil(step, [&] { return strikeStatuses(messagesA).size() == 1; }));
	const auto refused = strikeStatuses(messagesA);
	CHECK(refused.size() == 1 && refused[0].tool == net::CommanderToolUse::OrbitalStrike && !refused[0].accepted);
	CHECK(round.strikes().empty());
	objects.create(station, {0, 0, 0})->setTeam(team);
	for (int i = 0; i < 35; ++i) {
		step();
	}
	b.commanderTool(net::CommanderToolUse::OrbitalStrike, -100, -100);
	a.commanderTool(net::CommanderToolUse::OrbitalStrike, 75, -25);
	CHECK(pumpUntil(step, [&] { return strikeStatuses(messagesA).size() == 2; }));
	const auto replies = strikeStatuses(messagesA);
	CHECK(replies.size() == 2 && replies[1].accepted && replies[1].target.x == 75 && replies[1].target.z == -25);
	// A strike taken goes to the whole team (0x005a0980): B, A's teammate, gets the accepted status; refusals only A.
	CHECK(pumpUntil(step, [&] { return strikeStatuses(messagesB).size() == 1; }) && strikeStatuses(messagesB)[0].accepted);
	CHECK(round.strikes().size() == 1);
	using Ability = dice::hfe::game::GameWorld::CommanderAbility;
	CHECK(round.abilityState(team, Ability::OrbitalStrike).timeUntilReady > 0);
	CHECK(round.abilityState(team, Ability::OrbitalStrike).timeUntilReady <= 5);

	// B makes squad 1 by naming it and invites a bot: the invite only marks
	// the bot's mask (0x004c3190; no AI path answers it), so he stays out
	// until he joins; then B removes him (LeaveSquad with the member).
	b.createSquad(1, "Alpha");
	CHECK(pumpUntil(step, [&] {
		const net::RemotePlayer* pb = b.world().player(idB);
		return pb && pb->squad == 1 && pb->squadLeader;
	}));
	const int bot = round.addPlayer("Bot1", team, true);
	CHECK(pumpUntil(step, [&] { return b.world().player(bot) != nullptr; }));
	b.invite(bot, 1);
	CHECK(!pumpUntil(step, [&] {
		dice::hfe::game::GameWorld::PlayerInfo p;
		return round.playerInfo(bot, p) && p.squad == 1;
	}, 300));
	round.joinSquad(bot, 1);
	b.leaveSquad(1, bot);
	CHECK(pumpUntil(step, [&] {
		dice::hfe::game::GameWorld::PlayerInfo p;
		return round.playerInfo(bot, p) && p.squad == 0;
	}));
	// The commander's order to B's squad (IssueSquadOrder store 1, a defend
	// placed on the map), B's answer (SetAcceptOrder), B's own order to his
	// squad (store 0); each reaches the other client.
	a.issueOrder(1, 1, 6, {50, 0, 60});
	CHECK(pumpUntil(step, [&] {
		const net::RemoteWorld::SquadOrder* o = b.world().squadOrder(team, 1, 1);
		return round.squadOrder(team, 1) && o && o->kind == 6 && std::abs(o->point.z - 60) < 0.01f && !o->accepted;
	}));
	// The squad's leader hears 2/0x1a with the squad (0x004c5530's member loop).
	const auto orderNotices = [&](const std::vector<net::PostRemoteInfo>& heard) {
		return std::count_if(heard.begin(), heard.end(), [](const net::PostRemoteInfo& m) {
			return m.category == 2 && m.id == 0x1a && m.payloadInt(0) == 1;
		});
	};
	CHECK(pumpUntil(step, [&] { return orderNotices(messagesB) == 1; }));
	// The commander hears 2/0x1b with the squad (0x004c5530's order sent).
	CHECK(pumpUntil(step, [&] {
		return std::any_of(messagesA.begin(), messagesA.end(), [](const net::PostRemoteInfo& m) {
			return m.category == 2 && m.id == 0x1b && m.payloadInt(0) == 1;
		});
	}));
	const uint32_t firstSerial = b.world().squadOrder(team, 1, 1)->serial;
	b.answerOrder(1, 6, true);
	CHECK(pumpUntil(step, [&] {
		const net::RemoteWorld::SquadOrder* o = a.world().squadOrder(team, 1, 1);
		return round.squadOrder(team, 1) && round.squadOrder(team, 1)->accepted && o && o->accepted;
	}));
	// An identical order issued again is a new one (retail sends it again):
	// the answer is gone, the notice comes again.
	a.issueOrder(1, 1, 6, {50, 0, 60});
	CHECK(pumpUntil(step, [&] {
		const net::RemoteWorld::SquadOrder* o = b.world().squadOrder(team, 1, 1);
		return orderNotices(messagesB) == 2 && o && o->serial != firstSerial && !o->accepted;
	}));
	// The host relays a leader's Request to the commander as 2/0x19 (squad, -, state): B asks for
	// orders (1), A's map node holds the state.
	b.squadRequest(1);
	CHECK(pumpUntil(step, [&] { return a.world().squadOrderState(1) == 1; }));
	// A client leader's yes (0x0079d6e0 case 2): his own order to the squad
	// (store 0), then the commander's cleared (SetAcceptOrder 0): here and there.
	b.issueOrder(0, 1, 6, {50, 0, 60});
	b.answerOrder(1, 6, false);
	CHECK(pumpUntil(step, [&] {
		const net::RemoteWorld::SquadOrder* o = a.world().squadOrder(team, 1, 0);
		return round.squadLeaderOrder(team, 1) && !round.squadOrder(team, 1) && o && o->kind == 6
			&& !a.world().squadOrder(team, 1, 1);
	}));
	b.issueOrder(0, 1, 4, {-20, 0, 5});
	CHECK(pumpUntil(step, [&] {
		const net::RemoteWorld::SquadOrder* o = a.world().squadOrder(team, 1, 0);
		return round.squadLeaderOrder(team, 1) && o && o->kind == 4 && std::abs(o->point.x + 20) < 0.01f;
	}));
	// A refused order goes (0x004c2f60), here and there.
	a.issueOrder(1, 1, 5, {70, 0, 70});
	CHECK(pumpUntil(step, [&] {
		const net::RemoteWorld::SquadOrder* o = b.world().squadOrder(team, 1, 1);
		return o && o->kind == 5;
	}));
	b.answerOrder(1, 5, false);
	CHECK(pumpUntil(step, [&] { return !round.squadOrder(team, 1) && !a.world().squadOrder(team, 1, 1); }));
	// A non-leader can't remove anyone.
	a.leaveSquad(1, idB);
	for (int i = 0; i < 30; ++i) {
		step();
	}
	CHECK(round.playerInfo(idB, infoB) && infoB.squad == 1);

	// B's mutiny vote against the commander (kind 3) reaches the server's
	// votes, which answer it.
	heardB.clear();
	b.startVote(3, idA);
	CHECK(pumpUntil(step, [&] {
		return std::any_of(heardB.begin(), heardB.end(), [](const net::GameEvent& e) { return e.type == net::kEvVote && e.u(8) == 3; });
	}));
	a.disconnect();
	b.disconnect();
	CHECK(pumpUntil(step, [&] { return hosted.clientCount() == 0; }));
}

namespace {

// A flat range with a spawn point per team and two soldier templates
// that sprint (as GameWorldTest's): enough for soldiers to walk on.
struct HostRange {
	dice::hfe::world::ObjectTemplateManager templates;
	dice::hfe::world::ObjectManager objects;
	dice::hfe::io::FileManager files;
	dice::hfe::physics::CollisionTemplateManager collisionTemplates;
	std::unique_ptr<dice::hfe::game::GameWorld> round;
	dice::hfe::game::GameLogic logic;

	HostRange()
	{
		templates.registerType(1, "ControlPoint");
		templates.registerType(2, "SpawnPoint");
		templates.registerType(3, "Soldier");
		for (const char* name : {"us_light_soldier", "pac_light_soldier"}) {
			dice::hfe::world::ObjectTemplate* soldier = templates.create("Soldier", name);
			soldier->settings()["armor.maxHitPoints"] = "100";
			soldier->settings()["sprintDissipationTime"] = "6";
			soldier->settings()["sprintRecoverTime"] = "10";
			soldier->settings()["sprintLimit"] = "0.2";
			soldier->settings()["sprintLossAtJump"] = "0.1";
		}
		for (int team = 1; team <= 2; ++team) {
			dice::hfe::world::ObjectTemplate* point = templates.create("ControlPoint", team == 1 ? "cp_pac" : "cp_eu");
			point->settings()["controlPointId"] = std::to_string(team);
			point->settings()["team"] = std::to_string(team);
			point->settings()["unableToChangeTeam"] = "1";
			objects.create(point, {team == 1 ? 100.0f : -100.0f, 0, 0});
		}
		dice::hfe::world::ObjectTemplate* spawn = templates.create("SpawnPoint", "sp");
		objects.create(spawn, {0, 0, 20}, {90, 0, 0})->setControlPointId(1);
		objects.create(spawn, {0, 0, 0}, {0, 0, 0})->setControlPointId(2);
		round = std::make_unique<dice::hfe::game::GameWorld>(templates, objects);
		dice::hfe::physics::Ground ground;
		ground.height = [](float x, float) { return 0.02f * x; }; // a gentle slope
		ground.heightAndNormal = [](float x, float, dice::hfe::physics::Vec3& normal) {
			normal = {-0.019996f, 0.9998f, 0}; // (-0.02, 1, 0) normalised
			return 0.02f * x;
		};
		round->enablePhysics(files, collisionTemplates, ground);
		round->startRound();
		logic.startRound();
	}
};

float distance(const net::Vec3f& a, const dice::hfe::physics::Vec3& b)
{
	return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
}

} // namespace

// Frames of 1 to 5 ticks, from the clock through the control map to the
// host's own soldier and to a joined client's moves (input 12): a delay of
// 10000 is one tick of c_PIAltSprint however many the frame runs, 1000
// every tick from the second tap until the key is let go.
TEST(NetHost_AltSprintOverFramesOfSeveralTicks)
{
	namespace hfe = dice::hfe;
	HostRange range;
	hfe::game::GameWorld& round = *range.round;
	host::HostSetup setup;
	setup.level = "Range";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, range.logic, range.templates, setup);
	CHECK(hosted.start());
	CHECK(round.spawnPlayer(2) != nullptr);
	net::GameClient client;
	client.sendOnTicks = true;
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), {}));
	const auto pump = [&] {
		client.update();
		hosted.tick();
		round.tick(1.0f / 30);
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	};
	CHECK(pumpUntil(pump, [&] { return client.world().localPlayer() >= 0; }, 6000));

	std::string wire, sprint;
	std::vector<int16_t> look;
	client.onMoveSent = [&](const net::PlayerMove& move) {
		wire += move.trigger(net::kPIAltSprint) ? '1' : '0';
		look.push_back(move.axes[net::kPIMouseLookX]);
		CHECK(!move.trigger(net::kPISprint));
	};
	hfe::ViewerOptions viewer;
	viewer.onPlayerInput = [&](const hfe::ViewerOptions::PlayerInput& in) {
		hfe::game::SoldierInput input;
		input.throttle = in.throttle;
		input.altSprint = in.altSprint;
		round.setPlayerInput(input);
		input.turn = in.turnDegrees;
		client.setInput(net::playerInputFrom(input));
	};
	int frames = 0; // what onTicks does once a frame, after its ticks
	viewer.onTicks = [&](int ticks, bool altSprintEnds) {
		hfe::runFrameTicks(ticks, altSprintEnds, [&] {
			client.simulatedTick();
			round.tick(1.0f / 30);
			sprint += round.soldierControl(round.localPlayer())->stamina().sprinting() ? '1' : '0';
		}, [&] {
			round.endAltSprint();
			client.endAltSprint();
		});
		++frames;
	};
	const std::string infantry = hfe::input::ControlMaps::kInfantry;
	for (const bool doubleTap : {false, true}) {
		for (int n = 1; n <= 5; ++n) {
			hfe::input::ControlMaps maps;
			maps.bind(infantry, "c_PIThrottle", "IDKey_W", 0, 1);
			maps.create(infantry)["c_PIAltSprint"][0].doubleTap = doubleTap;
			hfe::TickTimer timer(10, 30.0f);
			timer.advance(0);
			int due = 0;
			wire.clear();
			sprint.clear();
			look.clear();
			const auto frame = [&](bool w, int ticks) {
				due += ticks;
				const int elapsed = timer.advance((due + 0.5) / 30);
				CHECK(elapsed == ticks);
				hfe::input::ControlMaps::Source keys;
				keys.down = [w](const hfe::input::Binding& b) { return w && b.control == "IDKey_W"; };
				hfe::ViewerOptions::PlayerInput in;
				in.throttle = maps.value(infantry, "c_PIThrottle", keys);
				in.turnDegrees = 5;
				const bool ends = hfe::tickAltSprint(maps, infantry, keys, elapsed, in.altSprint);
				viewer.onPlayerInput(in);
				if (elapsed > 0) {
					const int before = frames;
					viewer.onTicks(elapsed, ends);
					CHECK(frames == before + 1);
				}
			};
			for (int i = 0; i < 6; ++i) {
				frame(false, 1);
			}
			frame(true, 1);
			frame(false, 1);
			frame(true, n);
			frame(true, 0); // drawn between ticks
			frame(true, n);
			frame(false, n);
			const std::string rest(static_cast<size_t>(n), '0');
			const std::string expected = doubleTap ? "00000000" + std::string(static_cast<size_t>(2 * n), '1') + rest
												   : "000000101" + rest.substr(1) + rest + rest;
			if (wire != expected || sprint != expected) {
				std::fprintf(stderr, "  %s, %d ticks: moves %s, soldier %s, not %s\n", doubleTap ? "1000" : "10000", n,
					wire.c_str(), sprint.c_str(), expected.c_str());
			}
			CHECK(wire == expected);
			CHECK(sprint == expected);
			// Each frame's turn still goes once, on its first tick.
			int turned = 0;
			for (const int16_t x : look) turned += x;
			CHECK(turned == 12 * 100);
		}
	}
}

// CP groups use compact spawn-manager ids on the wire (the 6/6 key), while
// using the group's own networkable position even when no carrying CP ghost is present.
TEST(NetHost_ControlPointSpawnGroupsUseCompactIdsAndMapBytes)
{
	HostRange range;
	dice::hfe::world::ObjectManager objects;
	auto* spawn = range.templates.find("sp");
	CHECK(spawn != nullptr);
	std::map<int, dice::hfe::physics::Vec3> spawnAt;
	std::map<int, dice::hfe::physics::Vec3> groupAt;
	dice::hfe::physics::Vec3 second905;
	for (int i = 0; i < 7; ++i) {
		const int cpId = 901 + i;
		const float x = -300.0f + 100.0f * i;
		const float z = 250.0f - 50.0f * i;
		auto* cp = range.templates.create("ControlPoint", "suez_cp_" + std::to_string(cpId));
		cp->settings()["controlPointId"] = std::to_string(cpId);
		cp->settings()["team"] = "2";
		cp->settings()["unableToChangeTeam"] = "1";
		objects.create(cp, {x, 0, z});
		objects.create(spawn, {x + 3.0f, 0, z + 5.0f})->setControlPointId(cpId);
		spawnAt[cpId] = {x + 3.0f, 0, z + 5.0f};
		groupAt[cpId] = spawnAt[cpId];
		if (cpId == 905) {
			second905 = {x + 7.0f, 0, z + 9.0f};
			objects.create(spawn, {second905.x, second905.y, second905.z})->setControlPointId(cpId);
			groupAt[cpId] = {x + 5.0f, 0, z + 7.0f};
		}
	}
	dice::hfe::game::GameWorld round(range.templates, objects);
	dice::hfe::physics::Ground ground;
	ground.height = [](float, float) { return 0.0f; };
	ground.heightAndNormal = [](float, float, dice::hfe::physics::Vec3& normal) {
		normal = {0, 1, 0};
		return 0.0f;
	};
	round.enablePhysics(range.files, range.collisionTemplates, ground);
	round.startRound();
	range.logic.startRound();
	host::HostSetup setup;
	setup.level = "Suez_Canal";
	setup.gameMode = "gpm_ti";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, range.logic, range.templates, setup);
	hosted.setTerrainExtent(-512.0f, -512.0f, 1024.0f);
	CHECK(hosted.start());
	net::GameClient client;
	net::GameClientOptions options;
	options.playerName = "CP group joiner";
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));
	const auto step = [&] {
		client.update();
		hosted.tick();
		round.tick(1.0f / 30);
	};
	CHECK(pumpUntil(step, [&] { return client.world().gameState() == 1 && client.world().localPlayer() >= 0; }, 6000));
	client.world().setTerrainBounds(-512.0f, -512.0f, 1024.0f, 1024.0f);
	CHECK(client.world().spawnGroups().size() == 7);
	std::map<uint16_t, uint32_t> ghostObjects;
	host::RemoteHudWorld remoteHud(client.world(), round, ghostObjects);
	CHECK(remoteHud.spawnablePoints(2).size() == 7);
	const auto remoteGroups = remoteHud.spawnGroups();
	const auto available = round.spawnableGroups(2);
	for (const auto& entry : spawnAt) {
		const int cpId = entry.first;
		const auto local = std::find_if(available.begin(), available.end(),
			[cpId](const auto& group) { return group.controlPoint == cpId; });
		CHECK(local != available.end());
		if (local == available.end()) continue;
		const auto remote = client.world().spawnGroups().find(local->id);
		CHECK(remote != client.world().spawnGroups().end());
		if (remote == client.world().spawnGroups().end()) continue;
		const auto mapped = std::find_if(remoteGroups.begin(), remoteGroups.end(), [id = local->id](const auto& group) {
			return group.id == id;
		});
		CHECK(mapped != remoteGroups.end());
		if (mapped != remoteGroups.end()) {
			const float decodedX = -512.0f + remote->second.mapX / 255.0f * 1024.0f;
			const float decodedZ = -512.0f + remote->second.mapZ / 255.0f * 1024.0f;
			CHECK(mapped->team == 2 && std::abs(mapped->x - decodedX) < 0.01f
				&& std::abs(mapped->z - decodedZ) < 0.01f);
		}
		const auto expectedGroupAt = groupAt.at(cpId);
		CHECK(remote->second.mapX == std::clamp(static_cast<int>((expectedGroupAt.x + 512.0f) / 1024.0f * 255), 0, 255));
		CHECK(remote->second.mapZ == std::clamp(static_cast<int>((expectedGroupAt.z + 512.0f) / 1024.0f * 255), 0, 255));
		CHECK(remote->second.netId == net::spawnGroupNetId(local->id));
	}
	const int me = client.world().localPlayer();
	dice::hfe::game::GameWorld::PlayerInfo info;
	client.selectTeam(2);
	CHECK(pumpUntil(step, [&] { return round.playerInfo(me, info) && info.team == 2; }));
	const auto availableToPlayer = round.spawnableGroups(2, me);
	const auto target = std::find_if(availableToPlayer.begin(), availableToPlayer.end(),
		[](const auto& group) { return group.controlPoint == 905; });
	CHECK(target != availableToPlayer.end());
	if (target != availableToPlayer.end()) {
		client.selectSpawnGroup(target->id);
		CHECK(pumpUntil(step, [&] { return round.playerInfo(me, info) && info.alive; }));
		if (info.alive) {
			const net::Vec3f landed {info.position.x, info.position.y, info.position.z};
			CHECK(std::min(distance(landed, spawnAt.at(905)), distance(landed, second905)) < 4.0f);
		}
	}
	client.disconnect();
	CHECK(pumpUntil(step, [&] { return hosted.clientCount() == 0; }));
}

// PlayerHealth on the local game's HUD (0x007a0f80): the soldier's hit
// points over its maxHitPoints, not a constant full bar.
TEST(Host_LocalHudHealthIsTheSoldiers)
{
	HostRange range;
	CHECK(range.round->spawnPlayer(2) != nullptr);
	const host::LocalHudWorld local(*range.round, range.logic);
	CHECK(std::abs(local.health() - 1.0f) < 1e-4f);
	range.round->setHitPoints(range.round->playerObject(), 48.7f);
	CHECK(std::abs(local.health() - 0.487f) < 1e-4f);
}

// HudWorld::onLadder, which takes the weapon's gui index (its crosshair) off
// the HUD: the control object on a ladder is the LadderContainer (0x0059fbf0),
// whose VehicleHud has no guiIndex (0x007a01e0: 0). True going up, holding
// still and going down, false once off, in the local round, for a joined
// client's own soldier and for the player it follows (viewedPlayer).
TEST(NetHost_HudKnowsTheLadder)
{
	namespace hfe = dice::hfe;
	HostRange range;
	hfe::game::GameWorld& round = *range.round;
	hfe::physics::CollisionSubGeometry part;
	for (uint32_t type = 0; type < 3; ++type) {
		hfe::physics::CollisionLod lod;
		lod.collisionType = type;
		lod.vertices = {{-0.3f, 0, -0.05f}, {0.3f, 0, -0.05f}, {0.3f, 6, -0.05f}, {-0.3f, 6, -0.05f}};
		lod.faces = {{{0, 1, 2}, 0}, {{0, 2, 3}, 0}};
		lod.boundsMin = lod.vertices[0];
		lod.boundsMax = lod.vertices[2];
		part.lods.push_back(lod);
	}
	hfe::physics::CollisionGeometry geometry;
	geometry.subGeometries = {part};
	hfe::physics::CollisionMeshFile mesh;
	mesh.version = 10;
	mesh.geometries = {geometry};
	range.collisionTemplates.add("ladder_mesh", mesh);
	range.templates.registerType(8, "Ladder");
	hfe::world::ObjectTemplate* ladder = range.templates.create("Ladder", "ladder_5m_c");
	ladder->settings()["collisionMesh"] = "ladder_mesh";
	range.objects.create(ladder, {0, 0, 40});
	range.objects.create(ladder, {10, 0.2f, 40});
	round.startRound();
	host::HostSetup setup;
	setup.level = "Range";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, range.logic, range.templates, setup);
	CHECK(hosted.start());
	CHECK(round.spawnPlayer(2) != nullptr);
	const int host = round.localPlayer();
	net::GameClient client;
	client.world().setGhostTemplates([&range](uint32_t id) {
		const hfe::world::ObjectTemplate* t = range.templates.findById(id);
		return t ? net::ghostTemplateFrom(range.templates, *t) : net::GhostTemplateNode {};
	});
	client.sendOnTicks = true;
	net::GameClientOptions options;
	options.playerName = "Climber";
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));
	// Both climbers get the same input: the host's by the round, the client's by its moves.
	hfe::game::SoldierInput input;
	float sentPitch = 0;
	const auto step = [&] {
		round.setPlayerInput(input);
		client.setInput(net::playerInputFrom(input, sentPitch));
		sentPitch = input.aimPitch;
		input.turn = 0;
		client.update();
		client.simulatedTick();
		hosted.tick();
		round.tick(1.0f / 30);
	};
	CHECK(pumpUntil(step, [&] { return client.world().gameState() == 1 && client.world().localPlayer() >= 0; }, 6000));
	const int me = client.world().localPlayer();
	CHECK(me != host);
	round.setPlayerTeam(me, 2);
	CHECK(round.spawnSoldier(me));

	const host::LocalHudWorld local(round, range.logic);
	std::map<uint16_t, uint32_t> ghostObjects;
	host::RemoteHudWorld own(client.world(), round, ghostObjects), followed(client.world(), round, ghostObjects);
	followed.viewedPlayer = host;
	const auto shown = [&](bool on) { return local.onLadder() == on && own.onLadder() == on && followed.onLadder() == on; };
	hfe::game::GameWorld::PlayerInfo info;
	const auto height = [&](int player) {
		CHECK(round.playerInfo(player, info));
		return info.position.y;
	};
	CHECK(pumpUntil(step, [&] { return own.playerInfo(me, info) && info.alive && followed.playerInfo(host, info) && info.alive; }));
	CHECK(shown(false));

	// Facing the ladders (+z) and looking up, on they go.
	for (const int player : {host, me}) {
		CHECK(round.playerInfo(player, info));
		round.setSoldierPosition(info.soldier, {player == host ? 0.0f : 10.0f, player == host ? 0.0f : 0.2f, 39.5f});
		CHECK(std::abs(std::remainder(info.yaw, 360.0f)) < 1);
	}
	input.aimPitch = 20;
	input.throttle = 1;
	CHECK(pumpUntil(step, [&] { return round.onLadder(host) && round.onLadder(me) && shown(true); }));
	const float low = height(host), lowMine = height(me);
	for (int i = 0; i < 30; ++i) { // up
		step();
		CHECK(shown(true));
	}
	const float high = height(host), highMine = height(me);
	CHECK(high > low + 0.5f && highMine > lowMine + 0.5f);
	input.throttle = 0;
	for (int i = 0; i < 30; ++i) { // still
		step();
		CHECK(shown(true));
	}
	input.throttle = -1;
	for (int i = 0; i < 15; ++i) { // down
		step();
		CHECK(shown(true));
	}
	CHECK(height(host) < high - 0.3f && height(me) < highMine);
	// Off with the jump key.
	input.throttle = 0;
	input.jump = true;
	step();
	input.jump = false;
	CHECK(pumpUntil(step, [&] { return !round.onLadder(host) && !round.onLadder(me) && shown(false); }));
	client.disconnect();
	CHECK(pumpUntil(step, [&] { return hosted.clientCount() == 0; }));
}

// The weapon feel reads the soldier as a move finds him (0x005de980, before
// the tick's step): on the tick he gets up from prone the get-up time is
// still 0, and the step then sets it.
TEST(NetHost_PredictionFeelIsBeforeTheStep)
{
	HostRange range;
	host::SoldierPrediction prediction(*range.round);
	net::NetworkableState lying;
	lying.mask = 0x20;
	lying.soldierValues[0] = static_cast<int>(dice::hfe::game::SoldierPose::Prone);
	prediction.start(range.templates.find("pac_light_soldier"), 0, lying, {0, 0, 0});
	dice::hfe::game::SoldierInput lie;
	lie.lieKey = true;
	CHECK(prediction.step(net::PlayerMove {}).getUp == 0); // a lying soldier stays down
	CHECK(prediction.control().pose() == dice::hfe::game::SoldierPose::Prone);
	const host::SoldierPrediction::Feel up = prediction.step(net::playerInputFrom(lie).toMove(2)); // a lie press: gets up
	CHECK(up.getUp == 0 && up.onGround);
	CHECK(prediction.control().getUpTime() > 0);
	CHECK(prediction.step(net::PlayerMove {}).getUp > 0);
}

// A record's angles are raw floats: a misread one's NaN is left out, so the
// look (the view's pitch, the moves sent from it) holds and the next good
// record is taken.
TEST(NetHost_PredictionLeavesOutARecordsNonFiniteAngles)
{
	HostRange range;
	host::SoldierPrediction prediction(*range.round);
	net::NetworkableState level;
	level.mask = 0x10 | 2;
	level.aimPitch = 4;
	level.yaw = 30;
	prediction.start(range.templates.find("pac_light_soldier"), 0, level, {0, 0, 0});
	CHECK(std::fabs(prediction.aimPitch() - 4.0f) < 1e-3f);
	net::NetworkableState bad = level;
	bad.aimPitch = std::numeric_limits<float>::quiet_NaN();
	bad.yaw = std::numeric_limits<float>::infinity();
	prediction.reconcile(0, bad, {0, 0, 0});
	CHECK(std::isfinite(prediction.aimPitch()) && std::isfinite(prediction.lookYaw()));
	net::NetworkableState good = level;
	good.aimPitch = 6;
	prediction.reconcile(0, good, {0, 0, 0});
	CHECK(std::fabs(prediction.aimPitch() - 6.0f) < 1e-3f);
}

// Our recoil rides on the moves the server hasn't answered: 0x0058a6d0
// adds the firearm's kick to +0x270 on whichever machine steps the soldier,
// the client's replay (0x004b5000) too. A record's pitch holds the server's
// own kicks for the moves it took, so only the later moves' are added again
// (the view's climb at once, not twice once the server answers).
TEST(NetHost_PredictionCarriesOurRecoilUntilTheRecord)
{
	HostRange range;
	host::SoldierPrediction prediction(*range.round);
	net::NetworkableState level;
	level.mask = 0x10;
	level.aimPitch = 0;
	prediction.start(range.templates.find("pac_light_soldier"), 0, level, {0, 0, 0});
	net::PlayerInput up;
	up.set(net::kPIMouseLookY, -0.2f); // the mouse up 1 degree a move
	prediction.step(up.toMove(1), 2.0f);
	prediction.step(up.toMove(2), 1.5f);
	prediction.step(up.toMove(3), 0.5f);
	CHECK(std::fabs(prediction.aimPitch() - 7.0f) < 1e-3f); // 3 of mouse, 4 of kick
	net::NetworkableState server = level;
	server.aimPitch = 5.4f; // moves 1 and 2: 2 of mouse, the server's 3.4 of kick
	prediction.reconcile(2, server, {0, 0, 0});
	CHECK(std::fabs(prediction.aimPitch() - 6.9f) < 1e-3f); // move 3's mouse and kick on top
	server.aimPitch = 7.1f;
	prediction.reconcile(3, server, {0, 0, 0});
	CHECK(std::fabs(prediction.aimPitch() - 7.1f) < 1e-3f);
	// The soldier's limit (0x005890a0).
	prediction.step(up.toMove(4), 100.0f);
	CHECK(prediction.aimPitch() == dice::hfe::game::kSoldierLookPitchLimit);
}

// The left-right kick rides on the moves too: 0x0058a6d0 adds 0x00586140's
// (the firearm's vt+0x120) to the turn after the zoom's look scale, so
// standing it twists the look (+0x278) within the 40 degrees and past them
// the body turns, as a mouse turn does. The up kick and the mouse's change
// go on +0x270 in one sum that 0x005890a0 clamps once: a kick down from
// the top takes off the sum, not the limit.
TEST(NetHost_PredictionCarriesOurTurnKickAndClampsThePitchOnce)
{
	HostRange range;
	host::SoldierPrediction prediction(*range.round);
	net::NetworkableState ahead;
	ahead.mask = 0x2 | 0x4 | 0x8 | 0x10;
	ahead.yaw = 10;
	prediction.start(range.templates.find("pac_light_soldier"), 0, ahead, {0, 0, 0});
	const net::PlayerInput still;
	prediction.step(still.toMove(1), 0, 2.0f);
	prediction.step(still.toMove(2), 0, 1.5f);
	prediction.step(still.toMove(3), 0, 0.5f);
	CHECK(std::fabs(prediction.control().twist() - 4.0f) < 1e-3f); // the look's twist, the body stays
	CHECK(std::fabs(prediction.yaw() - 10.0f) < 1e-3f);
	CHECK(std::fabs(prediction.lookYaw() - 14.0f) < 1e-3f);
	net::NetworkableState server = ahead;
	server.pitch = 3.4f; // the twist after moves 1 and 2, the server's own kicks in it
	prediction.reconcile(2, server, {0, 0, 0});
	CHECK(std::fabs(prediction.control().twist() - 3.9f) < 1e-3f); // move 3's kick on top
	// Past the twist's limit the body takes the turn (as the mouse's).
	prediction.step(still.toMove(4), 0, 50.0f);
	CHECK(prediction.control().twist() == 40.0f);
	CHECK(prediction.yaw() > 10.0f + 50.0f);

	// The single clamp: at 84 degrees, the mouse 2 up and the kick 3 down.
	server.mask = 0x10;
	server.aimPitch = 84;
	prediction.reconcile(4, server, {0, 0, 0});
	net::PlayerInput up;
	up.set(net::kPIMouseLookY, -0.4f);
	prediction.step(up.toMove(5), -3.0f);
	CHECK(std::fabs(prediction.aimPitch() - 83.0f) < 1e-3f); // not 85 - 3
}

// A record's health and pose (mask 0x40, 0x20) hold for the moves on top
// of it: a soldier with no health left lies where the server has him, his
// moves moving nothing (T4: ours slid and was put back each record of the
// 8 s down), and a revived one is down as the server's (pose 2) until his
// stance changes it (T4's: crawling at 0.8 m/s while ours ran at 3.8).
TEST(NetHost_PredictionTakesTheRecordsHealthAndPose)
{
	HostRange range;
	host::SoldierPrediction prediction(*range.round);
	net::NetworkableState standing;
	standing.mask = 0x40;
	standing.hasHealth = true;
	standing.health = 1;
	prediction.start(range.templates.find("pac_light_soldier"), 0, standing, {0, 0, 0});
	net::PlayerInput run;
	run.set(net::kPIThrottle, 1);
	for (int i = 1; i <= 10; ++i) {
		prediction.step(run.toMove(i));
	}
	const net::Vec3f ran = prediction.feet();
	const float running = std::hypot(prediction.velocity().x, prediction.velocity().z);
	CHECK(running > 2.0f); // alive, he runs

	net::NetworkableState dead = standing;
	dead.health = 0;
	dead.mask |= 1;
	dead.hasPosition = true;
	dead.position = ran;
	prediction.reconcile(10, dead, ran);
	for (int i = 11; i <= 20; ++i) {
		prediction.step(run.toMove(i));
	}
	const net::Vec3f lay = prediction.feet();
	CHECK(std::fabs(lay.x - ran.x) < 1e-4f && std::fabs(lay.z - ran.z) < 1e-4f);

	net::NetworkableState revived = dead;
	revived.health = 0.5f;
	revived.mask |= 0x20;
	revived.soldierValues[0] = static_cast<int>(dice::hfe::game::SoldierPose::Prone);
	prediction.reconcile(20, revived, lay);
	for (int i = 21; i <= 50; ++i) {
		prediction.step(run.toMove(i));
	}
	CHECK(prediction.control().pose() == dice::hfe::game::SoldierPose::Prone);
	const float crawling = std::hypot(prediction.velocity().x, prediction.velocity().z);
	CHECK(crawling > 0.1f && crawling < 0.4f * running); // a crawl, not a run
}

// The control-object record's mode-3 state end to end: a client predicts
// its soldier from its own moves (Prediction.h) while the host steps the
// same moves one a tick; every record corrects the prediction. A bot
// walks on the host, and the client's view of it (position, health) is
// checked against what the host had at the update's tick. Then a team
// change, a map change on the same connection and a kick.
TEST(NetHost_PredictionAndSession)
{
	HostRange range;
	dice::hfe::game::GameWorld& round = *range.round;
	host::HostSetup setup;
	setup.level = "Range";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, range.logic, range.templates, setup);
	CHECK(hosted.start());
	const int bot = round.addPlayer("Bot1", 2, true);
	CHECK(round.spawnSoldier(bot));

	net::GameClient client;
	net::GameClientOptions options;
	options.playerName = "Joiner";
	client.world().setGhostTemplates([&range](uint32_t id) {
		const dice::hfe::world::ObjectTemplate* t = range.templates.findById(id);
		return t ? net::ghostTemplateFrom(range.templates, *t) : net::GhostTemplateNode {};
	});
	host::SoldierPrediction prediction(round);
	client.onMoveSent = [&prediction](const net::PlayerMove& move) { prediction.step(move); };
	client.sendOnTicks = true;
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));

	// The host's bot, by the tick of the ghost block that carried it.
	std::map<uint32_t, dice::hfe::game::GameWorld::PlayerInfo> botAt;
	uint32_t records = 0, compared = 0;
	float worstBot = 0, worstHealth = 0;
	// The host's at each tick: the server sends at the connection's rate
	// (20 a second for type 4), so an update can be a tick or two old.
	std::map<uint32_t, float> healthAt;
	int frame = 0;
	const auto step = [&] {
		++frame;
		// The client walks: forward, turning, a sprint, a jump now and then.
		dice::hfe::game::SoldierInput walk;
		walk.throttle = (frame / 45) % 4 == 3 ? 0.0f : 1.0f;
		walk.strafe = (frame / 70) % 2 == 0 ? 0.0f : 0.6f;
		walk.turn = (frame / 30) % 3 == 0 ? 4.0f : 0.0f;
		walk.sprint = (frame / 60) % 3 == 1;
		walk.jump = frame % 97 == 50;
		walk.aimPitch = 10.0f * std::sin(frame * 0.05f);
		client.setInput(net::playerInputFrom(walk));
		client.update();
		const net::RemoteWorld& world = client.world();
		if (world.controlRecords() != records) {
			records = world.controlRecords();
			const net::ControlState* state = world.controlState();
			if (state && !state->groups.empty() && state->groups.front().kind == net::NetworkableKind::Soldier) {
				if (!prediction.active()) {
					prediction.start(range.templates.find("pac_light_soldier"), world.controlObject().lastMove, state->groups.front(),
						world.controlObject().position);
				} else {
					prediction.reconcile(world.controlObject().lastMove, state->groups.front(), world.controlObject().position);
				}
			}
		}
		client.simulatedTick();
		// The bot's ghost against the host's bot at that update's tick.
		dice::hfe::game::GameWorld::PlayerInfo b;
		if (round.playerInfo(bot, b) && b.alive) {
			const uint16_t ghost = [&] {
				for (const net::RemotePlayer& p : world.playerList()) {
					if (p.name == "Bot1") {
						return p.soldierGhost;
					}
				}
				return uint16_t {0};
			}();
			const net::RemoteObject* seen = ghost ? world.object(ghost) : nullptr;
			if (const auto at = seen && seen->hasPosition ? botAt.find(seen->lastTick) : botAt.end(); at != botAt.end()) {
				worstBot = std::max(worstBot, distance(seen->position, at->second.position));
				worstHealth = std::max(worstHealth, std::fabs(seen->health - healthAt[seen->lastTick] / 100.0f));
				++compared;
			}
		}
		// The bot walks in a circle; it loses some health on the way.
		dice::hfe::game::SoldierInput botWalk;
		botWalk.throttle = 1;
		botWalk.turn = 2;
		round.setInput(bot, botWalk);
		if (frame % 40 == 0 && round.playerInfo(bot, b) && b.alive && round.hitPoints(b.soldier) > 30) {
			round.setHitPoints(b.soldier, round.hitPoints(b.soldier) - 3);
		}
		round.playerInfo(bot, b);
		botAt[hosted.tickCount() + 1] = b;
		healthAt[hosted.tickCount() + 1] = round.hitPoints(b.soldier);
		hosted.tick();
		round.tick(1.0f / 30);
		std::this_thread::sleep_for(std::chrono::milliseconds(33)); // about the game's 30 ticks a second
	};
	CHECK(pumpUntil(step, [&] { return client.world().gameState() == 1 && client.world().localPlayer() >= 0; }, 6000));
	// A team change first (6/7, while we have no soldier), then a spawn.
	const int me = client.world().localPlayer();
	dice::hfe::game::GameWorld::PlayerInfo info;
	CHECK(round.playerInfo(me, info) && info.team == 1);
	client.selectTeam(2);
	CHECK(pumpUntil(step, [&] { return round.playerInfo(me, info) && info.team == 2; }));
	client.selectSpawnGroup(-1);
	CHECK(pumpUntil(step, [&] { return prediction.active(); }, 6000));
	for (int i = 0; i < 30 * 8; ++i) {
		step();
	}
	const host::SoldierPrediction::Stats& st = prediction.stats();
	std::printf("  prediction: %u steps, %u records (%u for moves not remembered), %u replayed, correction mean %.4f m, "
				"max %.4f m (%u over 1 cm)\n",
		st.steps, st.records, st.unknownMoves, st.replayed, st.records ? st.sumCorrection / st.records : 0.0,
		st.maxCorrection, st.corrections);
	std::printf("  the bot as the client saw it: %u updates compared, at most %.4f m and %.3f health from the host's\n",
		compared, worstBot, worstHealth);
	CHECK(client.world().controlStates() > 100 && client.world().controlStates() == client.world().controlRecords());
	CHECK(st.records > 100 && st.unknownMoves < st.records / 10);
	CHECK(st.sumCorrection / st.records < 0.05);
	CHECK(compared > 100 && worstBot < 0.01f && worstHealth < 0.01f);

	// The client's moves stop (its game no longer ticks): the server takes
	// the last move again for up to 30 ticks in a row (0x004ac660's +0x30),
	// then steps an all-zero input, so the soldier walks on for a second
	// and stops.
	{
		dice::hfe::game::SoldierInput forward;
		forward.throttle = 1;
		client.setInput(net::playerInputFrom(forward));
		for (int i = 0; i < 20; ++i) {
			client.update();
			client.simulatedTick();
			hosted.tick();
			round.tick(1.0f / 30);
			std::this_thread::sleep_for(std::chrono::milliseconds(33));
		}
		for (int i = 0; i < 10; ++i) { // the moves in flight arrive
			client.update();
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		}
		std::vector<dice::hfe::physics::Vec3> at;
		uint32_t recordsDry = 0;
		for (int i = 0; i < 70; ++i) {
			client.update();
			if (i == 10) {
				recordsDry = client.world().controlRecords();
			}
			hosted.tick();
			round.tick(1.0f / 30);
			CHECK(round.playerInfo(me, info) && info.alive);
			at.push_back(info.position);
		}
		// No move taken, no record (the ghost manager's +0x20e4 / +0x20e8):
		// the dry ticks send none.
		CHECK(recordsDry > 0 && client.world().controlRecords() == recordsDry);
		const auto moved = [&](size_t from, size_t to) {
			const dice::hfe::physics::Vec3 d = at[to] - at[from];
			return std::sqrt(d.x * d.x + d.z * d.z);
		};
		CHECK(moved(0, 25) > 1.0f);   // the moves left, then the last one again
		CHECK(moved(55, 69) < 0.05f); // past 30 dry ticks: standing
	}

	// A map change on the same connection: the level block again, and the
	// join's database for the new round.
	HostRange next;
	setup.level = "Range2";
	hosted.changeLevel(*next.round, next.logic, next.templates, setup);
	const auto stepNext = [&] {
		client.update();
		hosted.tick();
		next.round->tick(1.0f / 30);
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	};
	CHECK(pumpUntil(stepNext, [&] {
		return client.world().levelsReceived() == 2 && client.world().localPlayer() >= 0 && client.world().roundStarted();
	}, 6000));
	CHECK(client.world().level().mapName == "Range2" && client.state() == net::GameClient::State::Connected);
	// A kick: KickBan to everyone, then the disconnect.
	CHECK(hosted.kickPlayer(client.world().localPlayer()));
	CHECK(pumpUntil(stepNext, [&] { return client.state() != net::GameClient::State::Connected; }));
	CHECK(hosted.clientCount() == 0);
}

// A playtest's findings on a hosted round: a client's name reaches the
// round (ChangePlayerName, 0x0050bb90: the scripts and the scoreboards
// read the round's); a squad's spawn group (ids from 0xc0, 0x006347c0,
// placed at its leader: 0x004c7f10) lets a member spawn on the leader
// through 6/6, as the spawn screen's leader marker asks; and a spawn asked
// for waits out the death's spawn time (0x004bb220).
TEST(NetHost_NameSquadSpawnAndSpawnWait)
{
	HostRange range;
	dice::hfe::game::GameWorld& round = *range.round;
	round.autoRespawn = false;
	round.setManDownTime(0);
	round.setSpawnTime(2);
	host::HostSetup setup;
	setup.level = "Range";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, range.logic, range.templates, setup);
	hosted.setTerrainExtent(-512.0f, -512.0f, 1024.0f);
	CHECK(hosted.start());
	// The squad's leader, a bot of team 2, walks away from the team's spawn
	// point (0, 0, 0).
	const int leader = round.addPlayer("Leader", 2, true);
	CHECK(round.joinSquad(leader, 1));
	CHECK(round.spawnSoldier(leader));

	net::GameClient client;
	net::GameClientOptions options;
	options.playerName = "Joiner";
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));
	int ticks = 0;
	bool leaderWalks = false;
	const auto step = [&] {
		client.update();
		dice::hfe::game::SoldierInput walk;
		walk.throttle = leaderWalks ? 1.0f : 0.0f;
		round.setInput(leader, walk);
		hosted.tick();
		round.tick(1.0f / 30);
		++ticks;
	};
	CHECK(pumpUntil(step, [&] { return client.world().gameState() == 1 && client.world().localPlayer() >= 0; }, 6000));
	client.world().setTerrainBounds(-512.0f, -512.0f, 1024.0f, 1024.0f);
	const int me = client.world().localPlayer();
	dice::hfe::game::GameWorld::PlayerInfo info;
	CHECK(pumpUntil(step, [&] { return round.playerInfo(me, info) && info.name == "Joiner"; }));
	// 0x0050bb90 renames only the sender's own player (the event's byte
	// against the connection's, +0x2c): a rename of the leader is refused.
	net::GameEvent rename;
	rename.type = net::kEvChangePlayerName;
	rename.values = {static_cast<uint32_t>(leader) & 0xff};
	rename.bytes = {"Impostor"};
	client.sendEvent(rename);
	rename.values = {static_cast<uint32_t>(me) & 0xff};
	rename.bytes = {"Joiner2"};
	client.sendEvent(rename);
	CHECK(pumpUntil(step, [&] { return round.playerInfo(me, info) && info.name == "Joiner2"; }));
	CHECK(round.playerInfo(leader, info) && info.name == "Leader");
	client.selectTeam(2);
	CHECK(pumpUntil(step, [&] { return round.playerInfo(me, info) && info.team == 2; }));
	client.joinSquad(1);
	CHECK(pumpUntil(step, [&] { return round.playerInfo(me, info) && info.squad == 1; }));
	int group = -1;
	CHECK(pumpUntil(step, [&] {
		for (const auto& [id, g] : client.world().spawnGroups()) {
			group = g.squad == 1 && g.team == 2 ? id : group;
		}
		return group >= 0;
	}));
	CHECK(pumpUntil(step, [&] { const auto* g = client.world().spawnGroup(group); return g && g->active; }));
	CHECK(group >= 0xc0 && group <= 0xff);
	const auto initialMobileGroup = client.world().spawnGroups().find(group);
	CHECK(initialMobileGroup != client.world().spawnGroups().end());
	CHECK(initialMobileGroup != client.world().spawnGroups().end()
		&& initialMobileGroup->second.mapX == 127 && initialMobileGroup->second.mapZ == 127
		&& initialMobileGroup->second.netId == net::spawnGroupNetId(group)
		&& initialMobileGroup->second.squad == 1 && initialMobileGroup->second.active);
	leaderWalks = true;
	for (int i = 0; i < 30 * 6; ++i) {
		step();
	}
	leaderWalks = false;
	dice::hfe::game::GameWorld::PlayerInfo lead;
	CHECK(round.playerInfo(leader, lead) && lead.alive && lead.squadLeader);
	CHECK(std::hypot(lead.position.x, lead.position.z) > 12);
	// The squad's own networkable follows its leader's position.
	CHECK(client.world().spawnGroup(group) != nullptr);
	CHECK(client.world().spawnGroup(group)
		&& distance({client.world().spawnGroup(group)->position.x, client.world().spawnGroup(group)->position.y,
			client.world().spawnGroup(group)->position.z}, lead.position) < 8);
	client.selectSpawnGroup(group);
	CHECK(pumpUntil(step, [&] { return round.playerInfo(me, info) && info.alive; }));
	round.playerInfo(leader, lead);
	CHECK(distance({info.position.x, info.position.y, info.position.z}, lead.position) < 10);
	CHECK(std::hypot(info.position.x, info.position.z) > 5); // not at the team's spawn point

	// Dead, a spawn asked for at once comes after the 2 s spawn time.
	client.suicide();
	CHECK(pumpUntil(step, [&] { return round.playerInfo(me, info) && !info.alive; }));
	const int diedAt = ticks;
	round.autoRespawn = true;
	client.selectSpawnGroup(-1);
	for (int i = 0; i < 10; ++i) step();
	client.selectSpawnGroup(0); // reopening cancels while the timer runs
	for (int i = 0; i < 100; ++i) step();
	CHECK(round.playerInfo(me, info) && !info.alive && info.respawnIn == 0);
	client.selectSpawnGroup(-1);
	CHECK(pumpUntil(step, [&] { return round.playerInfo(me, info) && info.alive; }));
	CHECK(ticks - diedAt >= 2 * 30 - 1);
	client.disconnect();
	CHECK(pumpUntil(step, [&] { return hosted.clientCount() == 0; }));
}

// A thrown squad beacon takes over the squad spawn point when its leader
// dies (0x004c7f10). The member chooses that same group through 6/6 and
// lands beside the beacon, even though the leader's corpse is elsewhere.
TEST(NetHost_SquadBeaconGroupMovesAfterLeaderDies)
{
	HostRange range;
	range.templates.registerType(4, "GenericFireArm");
	range.templates.registerType(5, "GenericProjectile");
	range.templates.registerType(6, "Kit");
	auto* beaconWeapon = range.templates.create("GenericFireArm", "test_beacon");
	beaconWeapon->settings()["itemIndex"] = "8";
	beaconWeapon->settings()["projectileTemplate"] = "test_spawn_beacon";
	beaconWeapon->settings()["ammo.magSize"] = "1";
	range.templates.create("GenericProjectile", "test_spawn_beacon")->settings()["armor.holdsSlBeacon"] = "1";
	auto* kit = range.templates.create("Kit", "test_beacon_kit");
	kit->children().push_back({"test_beacon", {}, {}});
	auto& round = *range.round;
	round.autoRespawn = false;
	round.setManDownTime(0);
	round.setSpawnTime(0);
	host::HostSetup setup;
	setup.level = "Range";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, range.logic, range.templates, setup);
	hosted.setTerrainExtent(-512.0f, -512.0f, 1024.0f);
	CHECK(hosted.start());
	const int leader = round.addPlayer("Leader", 2, true);
	CHECK(round.joinSquad(leader, 1));
	round.setKit(leader, "test_beacon_kit", "us_light_soldier");
	CHECK(round.spawnSoldier(leader));
	dice::hfe::game::GameWorld::PlayerInfo lead;
	CHECK(round.playerInfo(leader, lead));
	round.setSoldierPosition(lead.soldier, {100, 0, 100});

	net::GameClient client;
	net::GameClientOptions options;
	options.playerName = "Beacon member";
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));
	client.world().setTerrainBounds(-512.0f, -512.0f, 1024.0f, 1024.0f);
	const auto step = [&] {
		client.update();
		hosted.tick();
		round.tick(1.0f / 30);
	};
	CHECK(pumpUntil(step, [&] { return client.world().gameState() == 1 && client.world().localPlayer() >= 0; }, 6000));
	const int member = client.world().localPlayer();
	dice::hfe::game::GameWorld::PlayerInfo mate;
	client.selectTeam(2);
	CHECK(pumpUntil(step, [&] { return round.playerInfo(member, mate) && mate.team == 2; }));
	client.joinSquad(1);
	CHECK(pumpUntil(step, [&] { return round.playerInfo(member, mate) && mate.squad == 1; }));

	dice::hfe::game::SoldierInput input;
	input.selectItem = 8;
	round.setInput(leader, input);
	step();
	round.setInput(leader, {});
	step();
	input = {};
	input.fire = true;
	round.setInput(leader, input);
	step();
	round.setInput(leader, {});
	step();
	const uint32_t beaconId = round.squadBeacon(2, 1);
	CHECK(beaconId != 0);
	const dice::hfe::world::Object* beacon = round.objects().find(beaconId);
	CHECK(beacon != nullptr);
	if (!beacon) {
		client.disconnect();
		return;
	}
	const auto beaconWorldPosition = beacon->position();
	const dice::hfe::physics::Vec3 beaconPosition {
		beaconWorldPosition.x, beaconWorldPosition.y, beaconWorldPosition.z};
	// Move the leader far enough that a successful landing cannot be mistaken
	// for a spawn on the leader.
	round.setSoldierPosition(lead.soldier, {300, 0, 300});
	CHECK(pumpUntil(step, [&] {
		for (const auto& [id, group] : client.world().spawnGroups()) {
			if (id >= 0xc0 && group.team == 2 && group.squad == 1 && group.active) return true;
		}
		return false;
	}));
	int squadGroup = -1;
	for (const auto& [id, group] : client.world().spawnGroups()) {
		if (id >= 0xc0 && group.team == 2 && group.squad == 1) squadGroup = id;
	}
	CHECK(squadGroup >= 0xc0);
	const net::SpawnGroupInfo* initialGroup = client.world().spawnGroup(squadGroup);
	CHECK(initialGroup != nullptr);
	if (initialGroup) {
		CHECK(initialGroup->netId == static_cast<uint16_t>(0x202 + squadGroup - 0x80));
		CHECK(initialGroup->active && initialGroup->squad == 1);
	}
	round.suicide(lead.soldier);
	CHECK(pumpUntil(step, [&] {
		return round.playerInfo(leader, lead) && !lead.alive;
	}));
	// F2 replicates the moving group's own position and state. Its map bytes
	// and decoded position should point to the beacon after the leader dies.
	const auto expectedByte = [](float coordinate) {
		return std::clamp(static_cast<int>((coordinate + 512.0f) / 1024.0f * 255), 0, 255);
	};
	CHECK(pumpUntil(step, [&] {
		const net::SpawnGroupInfo* group = client.world().spawnGroup(squadGroup);
		return group && group->mapX == expectedByte(beaconPosition.x)
			&& group->mapZ == expectedByte(beaconPosition.z)
			&& std::abs(group->position.x - (-512.0f + group->mapX / 255.0f * 1024.0f)) < 0.01f
			&& std::abs(group->position.z - (-512.0f + group->mapZ / 255.0f * 1024.0f)) < 0.01f
			&& group->squad == 1 && group->active;
	}));
	const net::SpawnGroupInfo* beaconGroup = client.world().spawnGroup(squadGroup);
	CHECK(beaconGroup != nullptr);
	if (beaconGroup) {
		CHECK(beaconGroup->netId == static_cast<uint16_t>(0x202 + squadGroup - 0x80));
		CHECK(distance(beaconGroup->position, beaconPosition) < 5.0f);
	}
	client.selectSpawnGroup(squadGroup);
	CHECK(pumpUntil(step, [&] { return round.playerInfo(member, mate) && mate.alive; }));
	if (mate.alive) {
		CHECK(distance({mate.position.x, mate.position.y, mate.position.z}, beaconPosition) < 10.0f);
		CHECK(distance({mate.position.x, mate.position.y, mate.position.z}, lead.position) > 100.0f);
	}
	client.disconnect();
	CHECK(pumpUntil(step, [&] { return hosted.clientCount() == 0; }));
}

// A group that can't be spawned at drops the request: 0x004bfe40 sets the
// player's group to 0 (0x004bff13) and posts 6/6 back, so a squad member
// who asked for his dead leader doesn't spawn on him once he's back.
TEST(NetHost_RejectedSpawnGroupDropsTheRequest)
{
	HostRange range;
	dice::hfe::game::GameWorld& round = *range.round;
	round.autoRespawn = false;
	round.setManDownTime(0);
	round.setSpawnTime(0);
	host::HostSetup setup;
	setup.level = "Range";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, range.logic, range.templates, setup);
	CHECK(hosted.start());
	const int leader = round.addPlayer("Leader", 2, true);
	CHECK(round.joinSquad(leader, 1));
	CHECK(round.spawnSoldier(leader));

	net::GameClient client;
	net::GameClientOptions options;
	options.playerName = "Joiner";
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));
	int cleared = 0;
	client.onEvent = [&cleared](const net::GameEvent& e) {
		net::PostRemoteInfo post;
		cleared += net::parsePostRemote(e, post) && post.category == net::kMsgNetworkCategory
			&& post.id == net::kNeSelectSpawnGroup;
	};
	const auto step = [&] {
		client.update();
		hosted.tick();
		round.tick(1.0f / 30);
	};
	CHECK(pumpUntil(step, [&] { return client.world().gameState() == 1 && client.world().localPlayer() >= 0; }, 6000));
	const int me = client.world().localPlayer();
	dice::hfe::game::GameWorld::PlayerInfo info;
	client.selectTeam(2);
	CHECK(pumpUntil(step, [&] { return round.playerInfo(me, info) && info.team == 2; }));
	client.joinSquad(1);
	CHECK(pumpUntil(step, [&] { return round.playerInfo(me, info) && info.squad == 1; }));
	int group = -1;
	CHECK(pumpUntil(step, [&] {
		for (const auto& [id, g] : client.world().spawnGroups()) {
			group = g.squad == 1 && g.team == 2 ? id : group;
		}
		return group >= 0;
	}));
	// The leader dies; the member asks for him all the same.
	dice::hfe::game::GameWorld::PlayerInfo lead;
	CHECK(round.playerInfo(leader, lead) && lead.soldier != 0);
	round.setHitPoints(lead.soldier, 0);
	CHECK(round.playerInfo(leader, lead) && !lead.alive);
	client.selectSpawnGroup(group);
	CHECK(pumpUntil(step, [&] { return cleared == 1; })); // 6/6 back: the group is unavailable
	CHECK(pumpUntil(step, [&] {
		const auto* inactive = client.world().spawnGroup(group);
		return inactive && !inactive->active;
	})); // inactive groups keep their marker and identity
	CHECK(round.playerInfo(me, info) && !info.alive);
	// Back, the leader isn't spawned on: the request went with the group.
	CHECK(round.spawnSoldier(leader));
	for (int i = 0; i < 60; ++i) step();
	CHECK(round.playerInfo(me, info) && !info.alive && cleared == 1);
	// -1 is not a rejected pick: it asks the host for a random team spawn.
	// The joined UI must therefore suppress it when an explicit marker fails
	// to resolve, as covered by DeploymentScreen_UnmatchedJoinedPickStaysOpen.
	client.selectSpawnGroup(-1);
	CHECK(pumpUntil(step, [&] { return round.playerInfo(me, info) && info.alive; }));
	client.disconnect();
	CHECK(pumpUntil(step, [&] { return hosted.clientCount() == 0; }));
}

// A CP group removed from the client's received state is a genuinely stale
// compact ID. Unlike an inactive squad group, it no longer exists in the map.
TEST(NetHost_RemovedControlPointSpawnGroupDropsTheRequest)
{
	HostRange range;
	dice::hfe::game::GameWorld& round = *range.round;
	round.autoRespawn = false;
	round.setManDownTime(0);
	round.setSpawnTime(0);
	host::HostSetup setup;
	setup.level = "Range";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, range.logic, range.templates, setup);
	CHECK(hosted.start());

	net::GameClient client;
	net::GameClientOptions options;
	options.playerName = "Removed group joiner";
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));
	int rejected = 0;
	client.onEvent = [&rejected](const net::GameEvent& e) {
		net::PostRemoteInfo post;
		rejected += net::parsePostRemote(e, post) && post.category == net::kMsgNetworkCategory
			&& post.id == net::kNeSelectSpawnGroup;
	};
	const auto step = [&] {
		client.update();
		hosted.tick();
		round.tick(1.0f / 30);
	};
	CHECK(pumpUntil(step, [&] { return client.world().gameState() == 1 && client.world().localPlayer() >= 0; }, 6000));
	const int me = client.world().localPlayer();
	dice::hfe::game::GameWorld::PlayerInfo info;
	client.selectTeam(2);
	CHECK(pumpUntil(step, [&] { return round.playerInfo(me, info) && info.team == 2; }));
	int staleGroup = -1;
	CHECK(pumpUntil(step, [&] {
		for (const auto& [id, group] : client.world().spawnGroups()) {
			if (id < 0xc0 && group.team == 2) staleGroup = id;
		}
		return staleGroup >= 0;
	}));
	CHECK(client.world().spawnGroup(staleGroup) != nullptr);

	// A neutral CP is not held by either playable team, so the host removes
	// its compact group instead of retaining an inactive marker.
	round.setControlPointTeam(2, 0);
	CHECK(pumpUntil(step, [&] { return client.world().spawnGroup(staleGroup) == nullptr; }));
	client.selectSpawnGroup(staleGroup);
	CHECK(pumpUntil(step, [&] { return rejected == 1; }));
	for (int i = 0; i < 60; ++i) step();
	CHECK(round.playerInfo(me, info) && !info.alive);
	CHECK(client.world().spawnGroup(staleGroup) == nullptr);
	client.disconnect();
	CHECK(pumpUntil(step, [&] { return hosted.clientCount() == 0; }));
}

TEST(NetHost_TitanMobileSpawnGroupsAndInteriorSelection)
{
	using namespace dice::hfe;
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	titantest::TitanLevel level(gameDir, "Suez_Canal", 48);
	CHECK(level.loaded);
	if (!level.loaded) return;
	game::GameLogic logic;
	logic.startRound();
	level.world->setSpawnTime(0);
	level.world->autoRespawn = false;
	host::HostSetup setup;
	setup.level = "Suez_Canal";
	setup.gameMode = "gpm_ti";
	setup.gamePort = setup.queryPort = 0;
	host::HostedGame hosted(*level.world, logic, level.templates, setup);
	hosted.setTerrainExtent(-1024.0f, -1024.0f, 2048.0f);
	CHECK(hosted.start());
	net::GameClient client;
	net::GameClientOptions options;
	options.playerName = "Titan deploy";
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));
	const auto step = [&] {
		client.update();
		hosted.tick();
		level.world->tick(1.0f / 30);
	};
	CHECK(pumpUntil(step, [&] { return client.world().gameState() == 1 && client.world().localPlayer() >= 0; }, 6000));
	client.world().setTerrainBounds(-1024.0f, -1024.0f, 2048.0f, 2048.0f);
	const int player = client.world().localPlayer();
	client.selectTeam(1);
	game::GameWorld::PlayerInfo info;
	CHECK(pumpUntil(step, [&] { return level.world->playerInfo(player, info) && info.team == 1; }));
	std::map<uint32_t, int> titanGroups;
	CHECK(pumpUntil(step, [&] {
		titanGroups.clear();
		for (const auto& titan : level.world->titans()) {
			if (titan.team != 1 && titan.team != 2) continue;
			const auto localGroups = level.world->spawnGroups(titan.team);
			const auto local = std::find_if(localGroups.begin(), localGroups.end(), [&](const auto& entry) {
				return entry.mobileObject == titan.object;
			});
			if (local == localGroups.end()) continue;
			for (const auto& [id, group] : client.world().spawnGroups()) {
				const float dx = group.position.x - local->position.x;
				const float dz = group.position.z - local->position.z;
				if (id >= 0xc0 && group.team == titan.team && group.squad < 0 && dx * dx + dz * dz < 100.0f) {
					titanGroups[titan.object] = id;
				}
			}
		}
		return titanGroups.size() == 2;
	}));
	CHECK(titanGroups.size() == 2);
	std::set<int> allocatedTitanGroups;
	for (const auto& [object, group] : titanGroups) {
		(void)object;
		CHECK(group >= 0xc0 && group <= 0xff);
		CHECK(allocatedTitanGroups.insert(group).second);
	}
	const auto titans = level.world->titans();
	for (const auto& titan : titans) {
		const auto selectedGroup = titanGroups.find(titan.object);
		if (selectedGroup == titanGroups.end()) continue;
		const auto networkGroup = client.world().spawnGroups().find(selectedGroup->second);
		CHECK(networkGroup != client.world().spawnGroups().end());
		if (networkGroup != client.world().spawnGroups().end()) {
			const auto localGroups = level.world->spawnGroups(titan.team);
			const auto local = std::find_if(localGroups.begin(), localGroups.end(), [&](const auto& entry) {
				return entry.mobileObject == titan.object;
			});
			CHECK(local != localGroups.end());
			if (local != localGroups.end()) {
				const int expectedX = std::clamp(static_cast<int>((local->position.x + 1024.0f) / 2048.0f * 255), 0, 255);
				const int expectedZ = std::clamp(static_cast<int>((local->position.z + 1024.0f) / 2048.0f * 255), 0, 255);
				CHECK(networkGroup->second.mapX == expectedX && networkGroup->second.mapZ == expectedZ);
			}
		}
	}
	const auto pac = std::find_if(titans.begin(), titans.end(), [](const auto& titan) { return titan.team == 1; });
	CHECK(pac != titans.end() && titanGroups.count(pac->object));
	if (pac != titans.end() && titanGroups.count(pac->object)) {
		const auto interiors = level.world->titanSpawnPoints(1);
		for (int i = 0; i < 6; ++i) {
			client.selectSpawnGroup(titanGroups[pac->object]);
			CHECK(pumpUntil(step, [&] { return level.world->playerInfo(player, info) && info.alive; }));
			CHECK(level.world->spawnTitan(player) == pac->object);
			float nearest = std::numeric_limits<float>::max();
			for (uint32_t point : interiors) {
				const world::Object* spawn = level.objects.find(point);
				if (spawn) {
					const physics::Vec3 at {spawn->position().x, spawn->position().y, spawn->position().z};
					nearest = std::min(nearest, std::sqrt(physics::lengthSquared(info.position - at)));
				}
			}
			CHECK(nearest < 2.0f);
			if (i != 5) {
				client.suicide();
				CHECK(pumpUntil(step, [&] { return level.world->playerInfo(player, info) && !info.alive; }));
			}
		}
	}
	client.disconnect();
	CHECK(pumpUntil(step, [&] { return hosted.clientCount() == 0; }));
}

// A joined client flooding Spotted (0x0050e910) with radio spots (0x2e):
// of enemies, its own team, and ghosts that are no one's. The round's
// spotted lists stay one entry per list and enemy, and are gone once
// their 12 s have passed.
TEST(NetHost_SpottedFloodStaysBounded)
{
	HostRange range;
	dice::hfe::game::GameWorld& round = *range.round;
	host::HostSetup setup;
	setup.level = "Range";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, range.logic, range.templates, setup);
	CHECK(hosted.start());
	// Not bots: their own sightings would spot too.
	const int mate = round.addPlayer("Mate", 2, false);
	CHECK(round.spawnSoldier(mate));
	std::vector<int> enemies;
	for (int i = 0; i < 3; ++i) {
		enemies.push_back(round.addPlayer("Enemy" + std::to_string(i), 1, false));
		CHECK(round.spawnSoldier(enemies.back()));
	}

	net::GameClient a;
	a.world().setGhostTemplates([&range](uint32_t id) {
		const dice::hfe::world::ObjectTemplate* t = range.templates.findById(id);
		return t ? net::ghostTemplateFrom(range.templates, *t) : net::GhostTemplateNode {};
	});
	net::GameClientOptions options;
	options.playerName = "Alpha";
	CHECK(a.connect("127.0.0.1", hosted.gamePort(), options));
	const auto step = [&] {
		a.update();
		hosted.tick();
		round.tick(1.0f / 30);
	};
	CHECK(pumpUntil(step, [&] { return a.world().gameState() == 1 && a.world().localPlayer() >= 0; }, 6000));
	const int idA = a.world().localPlayer();
	a.selectTeam(2);
	CHECK(pumpUntil(step, [&] {
		dice::hfe::game::GameWorld::PlayerInfo pa;
		return round.playerInfo(idA, pa) && pa.team == 2;
	}));
	const auto ghostOf = [&](int player) -> uint32_t {
		const net::RemotePlayer* p = a.world().player(player);
		return p ? p->soldierGhost : 0;
	};
	CHECK(pumpUntil(step, [&] {
		return ghostOf(mate) && std::all_of(enemies.begin(), enemies.end(), [&](int e) { return ghostOf(e) != 0; });
	}));
	std::vector<uint32_t> targets {ghostOf(mate), 0xffff, 0x7777, 1};
	for (const int e : enemies) {
		targets.push_back(ghostOf(e));
	}
	size_t most = 0;
	const auto watch = [&] {
		step();
		most = std::max(most, round.mapSpotCount());
	};
	for (int tick = 0; tick < 60; ++tick) {
		for (int i = 0; i < 20; ++i) {
			net::SpottedInfo spot;
			spot.message = 0x2e;
			spot.spotted = targets[static_cast<size_t>(tick * 20 + i) % targets.size()];
			spot.team = 1; // the server takes the reporter's own
			spot.value = 0x1b;
			a.sendEvent(net::makeSpotted(spot));
		}
		watch();
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}
	// Every enemy listed for the team (the mate sees them), never more
	// than the team's entry and A's own report's for each; once the events
	// have all come and 12 s have passed, none.
	CHECK(pumpUntil(watch, [&] { return round.mapSpottedPlayers(mate).size() == enemies.size(); }, 10000));
	CHECK(pumpUntil(watch, [&] { return round.mapSpotCount() == 0; }, 30000));
	std::fprintf(stderr, "  spotted flood: 1200 events, at most %zu map spots\n", most);
	CHECK(most > 0 && most <= 2 * enemies.size());
	CHECK(round.mapSpottedPlayers(mate).empty());

	// A no-object report preserves the world point and selected type through
	// the actual client/server event. It must not repick the sender's view.
	net::SpottedInfo pointSpot;
	pointSpot.message = 0x2e;
	pointSpot.x = 41;
	pointSpot.z = -73;
	pointSpot.value = 16;
	a.world().takeMessages();
	a.sendEvent(net::makeSpotted(pointSpot));
	CHECK(pumpUntil(step, [&] {
		for (const auto& m : a.world().takeMessages()) {
			net::SpottedInfo got;
			if (m.category == 2 && m.id == 0x2e && net::parseSpottedPayload(m.payload, m.id, got)
				&& !got.spotted && got.x == 41 && got.z == -73 && got.value == 16 && got.team == 2) return true;
		}
		return false;
	}));
	a.disconnect();
	CHECK(pumpUntil(step, [&] { return hosted.clientCount() == 0; }));
}

// The others' soldiers between machines: the soldier ghost's pose (mask
// 0x20, +0x268 / +0x26c) and the look's twist (4), the player networkable's
// fire state (0x40, +0x19c) and presses (0x4000000) and man-down (0x20);
// the Spotted event (0x0050e910: a radio call's code to the team's players
// as 2/<code> with the reporter's soldier); an invite asked of a client's
// player (2/0x10, 0x004c3190) and its refusal (Invite without the bit); a
// private squad's join asking its leader (0x004c7290) and his answers.
TEST(NetHost_StanceFireSpottedAndInvites)
{
	HostRange range;
	dice::hfe::game::GameWorld& round = *range.round;
	host::HostSetup setup;
	setup.level = "Range";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, range.logic, range.templates, setup);
	CHECK(hosted.start());
	const int bot = round.addPlayer("Bot1", 2, true);
	CHECK(round.spawnSoldier(bot));

	net::GameClient a, b;
	net::GameClientOptions options;
	for (net::GameClient* c : {&a, &b}) {
		c->world().setGhostTemplates([&range](uint32_t id) {
			const dice::hfe::world::ObjectTemplate* t = range.templates.findById(id);
			return t ? net::ghostTemplateFrom(range.templates, *t) : net::GhostTemplateNode {};
		});
	}
	options.playerName = "Alpha";
	CHECK(a.connect("127.0.0.1", hosted.gamePort(), options));
	options.playerName = "Bravo";
	CHECK(b.connect("127.0.0.1", hosted.gamePort(), options));
	std::vector<net::PostRemoteInfo> messagesA, messagesB;
	dice::hfe::game::SoldierInput botInput;
	const auto step = [&] {
		a.update();
		b.update();
		round.setInput(bot, botInput);
		hosted.tick();
		round.tick(1.0f / 30);
		for (const net::PostRemoteInfo& m : a.world().takeMessages()) {
			messagesA.push_back(m);
		}
		for (const net::PostRemoteInfo& m : b.world().takeMessages()) {
			messagesB.push_back(m);
		}
	};
	CHECK(pumpUntil(step, [&] {
		return a.world().gameState() == 1 && b.world().gameState() == 1 && a.world().localPlayer() >= 0
			&& b.world().localPlayer() >= 0;
	}, 6000));
	const int idA = a.world().localPlayer(), idB = b.world().localPlayer();
	a.selectTeam(2);
	b.selectTeam(2);
	CHECK(pumpUntil(step, [&] {
		dice::hfe::game::GameWorld::PlayerInfo pa, pb;
		return round.playerInfo(idA, pa) && pa.team == 2 && round.playerInfo(idB, pb) && pb.team == 2;
	}));
	const auto botOf = [&](const net::GameClient& c) -> const net::RemotePlayer* { return c.world().player(bot); };
	const auto botSoldier = [&](const net::GameClient& c) -> const net::RemoteObject* {
		const net::RemotePlayer* p = botOf(c);
		return p && p->soldierGhost ? c.world().object(p->soldierGhost) : nullptr;
	};
	// The bot crouches and fires: A sees its pose and its fire state.
	botInput.pose = dice::hfe::game::SoldierPose::Crouch;
	botInput.fire = true;
	CHECK(pumpUntil(step, [&] {
		const net::RemoteObject* o = botSoldier(a);
		const net::RemotePlayer* p = botOf(a);
		return o && o->pose == 1 && o->requestedPose == 1 && p && p->fire[0].on && p->firePresses == 1;
	}));
	botInput.pose = dice::hfe::game::SoldierPose::Prone;
	botInput.fire = false;
	CHECK(pumpUntil(step, [&] {
		const net::RemoteObject* o = botSoldier(a);
		const net::RemotePlayer* p = botOf(a);
		return o && o->pose == 2 && p && !p->fire[0].on;
	}));
	// A second press between updates still counts (the presses' two bits).
	botInput.fire = true;
	step();
	botInput.fire = false;
	CHECK(pumpUntil(step, [&] {
		const net::RemotePlayer* p = botOf(a);
		return p && p->firePresses == 2;
	}));

	// A radio call (the game's slot 0xd8: Spotted with message 0x33): every
	// player of the team gets 2/0x33 with the caller's soldier (A has none
	// yet: 0).
	net::SpottedInfo call;
	call.message = 0x33;
	call.team = 2;
	a.sendEvent(net::makeSpotted(call));
	CHECK(pumpUntil(step, [&] {
		const auto has = [](const std::vector<net::PostRemoteInfo>& list) {
			return std::any_of(list.begin(), list.end(), [](const net::PostRemoteInfo& m) {
				net::SpottedInfo s;
				return m.category == 2 && m.id == 0x33 && net::parseSpottedPayload(m.payload, m.id, s) && s.team == 2;
			});
		};
		return has(messagesA) && has(messagesB);
	}));
	// The host's own report goes the same way, with the reporter's soldier.
	call.message = 0x34;
	hosted.spotted(call, bot);
	CHECK(pumpUntil(step, [&] {
		return std::any_of(messagesB.begin(), messagesB.end(), [&](const net::PostRemoteInfo& m) {
			net::SpottedInfo s;
			const net::RemotePlayer* p = botOf(b);
			return m.id == 0x34 && net::parseSpottedPayload(m.payload, m.id, s) && p && s.spotter == p->soldierGhost && s.spotter;
		});
	}));
	CHECK(hosted.playerOfGhost(botOf(b)->soldierGhost) == bot);

	// A radio spot (2/0x2e, 0x0050e910 -> 0x00791faa): the bot's sighting of
	// an enemy reaches both joined teammates' minimaps for 12 s.
	const int enemy = round.addPlayer("Enemy", 1, true);
	CHECK(round.spawnSoldier(enemy));
	const auto ghostKnown = [&](net::GameClient& c) {
		const net::RemotePlayer* p = c.world().player(enemy);
		return p && p->soldierGhost != 0;
	};
	CHECK(pumpUntil(step, [&] { return ghostKnown(a) && ghostKnown(b); }));
	const auto listed = [enemy](net::GameClient& c) {
		const std::vector<int> radar = c.world().radarPlayers();
		return std::find(radar.begin(), radar.end(), enemy) != radar.end();
	};
	CHECK(!listed(a) && !listed(b));
	round.radioSpot(bot, enemy, 0x1b);
	CHECK(pumpUntil(step, [&] { return listed(a) && listed(b); }));
	for (int i = 0; i < 13 * 30; ++i) {
		step();
	}
	CHECK(!listed(a) && !listed(b));

	// B leads squad 1 and invites A: A's client is asked (2/0x10, the squad);
	// A turns it down (Invite without the leader bit), then is invited
	// again and joins (JoinSquad).
	b.createSquad(1, "Alpha");
	CHECK(pumpUntil(step, [&] {
		const net::RemotePlayer* pb = b.world().player(idB);
		return pb && pb->squad == 1 && pb->squadLeader;
	}));
	b.invite(idA, 1);
	CHECK(pumpUntil(step, [&] {
		return std::any_of(messagesA.begin(), messagesA.end(), [](const net::PostRemoteInfo& m) {
			return m.category == 2 && m.id == 0x10 && m.payloadInt(0) == 1;
		});
	}));
	a.invite(idA, 1, false);
	a.joinSquad(1);
	CHECK(pumpUntil(step, [&] {
		dice::hfe::game::GameWorld::PlayerInfo pa;
		return round.playerInfo(idA, pa) && pa.squad == 1;
	}));

	// A private squad (0x004c7290): B locks squad 1 after A leaves; A's
	// JoinSquad is refused, B is asked (2/0x11, A's id) and A told (2/0xc,
	// the squad). B's no reaches A through the server (2/0x12, 0x004a5750);
	// asked again, B's yes (2/0x13) invites A (2/0x10), whose join then
	// takes.
	a.leaveSquad(1);
	b.setPrivateSquad(1, true);
	CHECK(pumpUntil(step, [&] {
		dice::hfe::game::GameWorld::PlayerInfo pa;
		return round.playerInfo(idA, pa) && pa.squad == 0 && round.squadPrivate(2, 1);
	}));
	const auto heard = [](const std::vector<net::PostRemoteInfo>& list, uint32_t id, int value) {
		return std::any_of(list.begin(), list.end(), [&](const net::PostRemoteInfo& m) {
			return m.category == 2 && m.id == id && m.payloadInt(0) == value;
		});
	};
	messagesA.clear();
	messagesB.clear();
	a.joinSquad(1);
	CHECK(pumpUntil(step, [&] { return heard(messagesB, 0x11, idA) && heard(messagesA, 0xc, 1); }));
	dice::hfe::game::GameWorld::PlayerInfo pa;
	CHECK(round.playerInfo(idA, pa) && pa.squad == 0);
	b.answerJoinRequest(idA, 1, false);
	CHECK(pumpUntil(step, [&] { return heard(messagesA, 0x12, 1); }));
	CHECK(!heard(messagesA, 0x10, 1) && round.playerInfo(idA, pa) && pa.squad == 0);
	a.joinSquad(1);
	CHECK(pumpUntil(step, [&] { return heard(messagesA, 0xc, 1); }));
	b.answerJoinRequest(idA, 1, true);
	CHECK(pumpUntil(step, [&] { return heard(messagesA, 0x13, 1) && heard(messagesA, 0x10, 1); }));
	CHECK((round.squadInvites(idA) & (1u << 1)) != 0);
	a.joinSquad(1);
	CHECK(pumpUntil(step, [&] { return round.playerInfo(idA, pa) && pa.squad == 1; }));
	CHECK((round.squadInvites(idA) & (1u << 1)) == 0); // the join's clear (0x004c6c80)
}

// Others' rounds and reloads on clients: a reload pressed on the server
// (c_PIReload in 0x004bda00 -> player vtable 0x1fc, 0x0059b330) sends the
// player's state once with mask 0x10000 (every group's fields), which the
// client counts as a reload (0x005981a0's +0x280, taken by 0x00590e10); a
// networked projectile (a GenericProjectile with a networkableInfo) is a
// ghost of its own from its firing until it goes, a bullet without one
// isn't (each client makes it from the firing).
TEST(NetHost_ReloadFlagAndProjectileGhosts)
{
	HostRange range;
	dice::hfe::game::GameWorld& round = *range.round;
	range.templates.registerType(4, "GenericFireArm");
	range.templates.registerType(5, "GenericProjectile");
	range.templates.registerType(6, "Kit");
	dice::hfe::world::ObjectTemplate* launcher = range.templates.create("GenericFireArm", "test_launcher");
	launcher->settings()["projectileTemplate"] = "test_grenade";
	launcher->settings()["velocity"] = "15";
	launcher->settings()["itemIndex"] = "3";
	launcher->settings()["fire.roundsPerMinute"] = "60";
	launcher->settings()["ammo.magSize"] = "4";
	launcher->settings()["ammo.reloadTime"] = "2";
	dice::hfe::world::ObjectTemplate* grenade = range.templates.create("GenericProjectile", "test_grenade");
	grenade->settings()["networkableInfo"] = "BasicInfo";
	grenade->settings()["timeToLive"] = "1.5";
	grenade->settings()["detonation.explosionRadius"] = "4";
	dice::hfe::world::ObjectTemplate* kit = range.templates.create("Kit", "test_grenadier_kit");
	kit->children().push_back({"test_launcher", {}, {}});
	host::HostSetup setup;
	setup.level = "Range";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, range.logic, range.templates, setup);
	CHECK(hosted.start());
	const int bot = round.addPlayer("Bot1", 2, true);
	round.setKit(bot, "test_grenadier_kit", "us_light_soldier");
	CHECK(round.spawnSoldier(bot));

	net::GameClient a;
	a.world().setGhostTemplates([&range](uint32_t id) {
		const dice::hfe::world::ObjectTemplate* t = range.templates.findById(id);
		return t ? net::ghostTemplateFrom(range.templates, *t) : net::GhostTemplateNode {};
	});
	net::GameClientOptions options;
	options.playerName = "Alpha";
	CHECK(a.connect("127.0.0.1", hosted.gamePort(), options));
	dice::hfe::game::SoldierInput botInput;
	const auto step = [&] {
		a.update();
		round.setInput(bot, botInput);
		hosted.tick();
		round.tick(1.0f / 30);
	};
	CHECK(pumpUntil(step, [&] { return a.world().gameState() == 1 && a.world().localPlayer() >= 0; }, 6000));
	const auto botOf = [&]() { return a.world().player(bot); };
	CHECK(pumpUntil(step, [&] { return botOf() && botOf()->soldierGhost != 0; }));
	const auto grenades = [&] {
		int n = 0;
		for (const net::RemoteObject& o : a.world().objectList()) {
			n += o.templateId == grenade->id();
		}
		return n;
	};
	// It fires: the grenade comes as a ghost, flying (its speed block).
	botInput.fire = true;
	CHECK(pumpUntil(step, [&] { return grenades() > 0; }));
	botInput.fire = false;
	CHECK(pumpUntil(step, [&] {
		for (const net::RemoteObject& o : a.world().objectList()) {
			if (o.templateId == grenade->id() && o.hasVelocity && o.velocity.z * o.velocity.z + o.velocity.x * o.velocity.x > 1) {
				return true;
			}
		}
		return false;
	}));
	// Its fuse out on the server: the ghost goes.
	CHECK(pumpUntil(step, [&] { return grenades() == 0; }, 6000));
	// A reload pressed: one state with mask 0x10000.
	const uint32_t before = botOf()->reloads;
	botInput.reload = true;
	step();
	botInput.reload = false;
	CHECK(pumpUntil(step, [&] { return botOf()->reloads == before + 1; }));
	for (int i = 0; i < 20; ++i) {
		step();
	}
	CHECK(botOf()->reloads == before + 1); // only once
}

// A whisper (chat channel 14 for the HUD manager's player, -1 in retail:
// 0x007d9e20) reaches nobody else; the control points' allowCaptureByTeam
// reaches the clients (masks 8 / 0x10, the takeable radio); a battlefield
// report (event 0x41) puts the enemy on the reporter's minimap
// (0x005088f0 -> the client's 0x00508590).
TEST(NetHost_WhisperTakeableAndRadar)
{
	HostRange range;
	dice::hfe::game::GameWorld& round = *range.round;
	for (const char* name : {"cp_pac", "cp_eu"}) {
		range.templates.find(name)->settings()["networkableInfo"] = "BasicInfo";
	}
	host::HostSetup setup;
	setup.level = "Range";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, range.logic, range.templates, setup);
	CHECK(hosted.start());
	const int bot = round.addPlayer("Bot1", 1, true);
	CHECK(round.spawnSoldier(bot));
	net::GameClient a, b;
	net::GameClientOptions options;
	for (net::GameClient* c : {&a, &b}) {
		c->world().setGhostTemplates([&range](uint32_t id) {
			const dice::hfe::world::ObjectTemplate* t = range.templates.findById(id);
			return t ? net::ghostTemplateFrom(range.templates, *t) : net::GhostTemplateNode {};
		});
	}
	options.playerName = "Alpha";
	CHECK(a.connect("127.0.0.1", hosted.gamePort(), options));
	options.playerName = "Bravo";
	CHECK(b.connect("127.0.0.1", hosted.gamePort(), options));
	std::vector<net::ChatLine> chatB;
	std::vector<net::RemoteWorld::TakeableSet> takeable;
	const auto step = [&] {
		a.update();
		b.update();
		hosted.tick();
		round.tick(1.0f / 30);
		for (const net::ChatLine& line : b.world().takeChat()) {
			chatB.push_back(line);
		}
		for (const auto& set : a.world().takeTakeable()) {
			takeable.push_back(set);
		}
	};
	CHECK(pumpUntil(step, [&] {
		return a.world().gameState() == 1 && b.world().gameState() == 1 && a.world().localPlayer() >= 0
			&& b.world().localPlayer() >= 0;
	}, 6000));
	const int idA = a.world().localPlayer();
	a.selectTeam(2);
	CHECK(pumpUntil(step, [&] {
		dice::hfe::game::GameWorld::PlayerInfo pa;
		return round.playerInfo(idA, pa) && pa.team == 2;
	}));
	// The whisper goes to no one; a team line still reaches B.
	a.whisper("psst");
	a.say("hello", net::kChatGlobal);
	CHECK(pumpUntil(step, [&] {
		return std::any_of(chatB.begin(), chatB.end(), [](const net::ChatLine& l) { return l.text == "hello"; });
	}));
	CHECK(std::none_of(chatB.begin(), chatB.end(), [](const net::ChatLine& l) { return l.text == "psst"; }));
	// The control points' first states tell both teams' allowCaptureByTeam;
	// a change on the host comes again.
	CHECK(pumpUntil(step, [&] { return takeable.size() >= 2; }));
	takeable.clear();
	dice::hfe::game::ControlPoint* cp = nullptr;
	for (const auto& object : range.objects.objects()) {
		if (!cp) {
			cp = round.controlPointOf(object->id());
		}
	}
	CHECK(cp != nullptr);
	if (cp) {
		cp->allowCapture[1] = false;
		CHECK(pumpUntil(step, [&] {
			return std::any_of(takeable.begin(), takeable.end(), [](const auto& t) { return t.team == 1 && !t.allowed; });
		}));
	}
	// A reports the bot: it is on A's minimap for the report's seconds, not B's.
	round.reportBattlefieldObjects(idA, {bot}, 3);
	CHECK(pumpUntil(step, [&] {
		const std::vector<int> seen = a.world().radarPlayers();
		return std::find(seen.begin(), seen.end(), bot) != seen.end();
	}));
	CHECK(b.world().radarReports() == 0);
}

namespace {

// The shipped object templates and materials on flat ground (as
// VehicleModelsTest's garage), with a control point and a spawn point for
// team 2 and one vehicle.
struct HostGarage {
	dice::hfe::io::FileManager files;
	dice::hfe::Console console {&files};
	dice::hfe::world::ObjectTemplateManager templates;
	dice::hfe::world::ObjectManager objects;
	dice::hfe::physics::CollisionTemplateManager collisionTemplates;
	dice::hfe::physics::MaterialManager materials;
	std::unique_ptr<dice::hfe::game::GameWorld> round;
	dice::hfe::game::GameLogic logic;
	uint32_t vehicle = 0;

	HostGarage(const char* gameDir, const char* vehicleName, const dice::hfe::physics::Vec3& at)
	{
		using namespace dice::hfe;
		files.setRootPath(gameDir);
		files.addSearchPath("mods/bf2142");
		files.setMountingAllowed(true);
		bindMethod(console, "fileManager.mountArchive", ConsoleAccess::Anyone,
			[this](std::string archive, std::string mountPoint, bool) { files.mountArchive(archive, mountPoint); }, 2);
		std::string out;
		console.run("ServerArchives.con", {}, out);
		files.setMountingAllowed(false);
		world::registerWorldConsoleMethods(console, templates, objects);
		templates.setCurrentFileProvider([this] { return console.currentFile(); });
		physics::registerCollisionConsoleMethods(console, collisionTemplates);
		physics::registerMaterialConsoleMethods(console, materials);
		std::vector<std::string> untyped;
		std::ifstream table(std::string(BF2142_SOURCE_DIR) + "/symbols/BF2142.exe.console.csv");
		std::string line;
		std::getline(table, line);
		while (std::getline(table, line)) {
			std::vector<std::string> cols;
			std::stringstream row(line);
			for (std::string col; std::getline(row, col, ',');) {
				cols.push_back(col);
			}
			if (cols.size() >= 6 && cols[0] == "ObjectTemplate" && !console.hasMethod("ObjectTemplate." + cols[1])
				&& (cols[2] == "property" || (cols[2] == "method" && cols[4] == "1" && cols[5] == "1"))) {
				untyped.push_back(cols[1]);
			}
		}
		world::registerUntypedTemplateProperties(console, templates, untyped);
		std::ifstream constants(std::string(BF2142_SOURCE_DIR) + "/symbols/BF2142.exe.constants.csv");
		while (std::getline(constants, line)) {
			const size_t comma = line.find(',');
			if (comma != std::string::npos) {
				console.registerConstant(line.substr(0, comma), line.substr(comma + 1));
			}
		}
		templates.setLoading(true);
		world::loadObjectTemplates(console, files, "Objects/", false);
		templates.setLoading(false);
		console.run("Common/Material/MaterialManagerSettings.con", {}, out);
		world::ObjectTemplate* point = templates.create("ControlPoint", "garage_cp");
		point->settings()["controlPointId"] = "2";
		point->settings()["team"] = "2";
		point->settings()["unableToChangeTeam"] = "1";
		objects.create(point, {-200, 0, 0});
		world::ObjectTemplate* spawn = templates.create("SpawnPoint", "garage_sp");
		objects.create(spawn, {0, 0, 0}, {0, 0, 0})->setControlPointId(2);
		world::ObjectTemplate* t = templates.find(vehicleName);
		if (!t) {
			return;
		}
		world::Object* made = objects.create(t, {at.x, at.y, at.z}, {0, 0, 0});
		made->setTeam(2);
		vehicle = made->id();
		round = std::make_unique<game::GameWorld>(templates, objects);
		round->enablePhysics(files, collisionTemplates,
			{[](float, float) { return 0.0f; }, [](float, float, physics::Vec3& normal) {
				 normal = {0, 1, 0};
				 return 0.0f;
			 }},
			&materials);
		round->startRound();
		logic.startRound();
	}
};

} // namespace

// A joined client's body of a ghost vehicle (its round's physics, asleep
// on a client) is put where the ghost is (GameWorld::placeRemoteBody, as
// 0x005ffec0 sets the root's physics node): the seat guns' rounds start at
// the vehicle's muzzle there, not where the client first saw the vehicle
// (a walker driven 45 m fired from its spawn). Needs $BF2142_GAME_DIR.
TEST(Host_RemoteSeatGunsFireFromTheGhostsPlace)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	namespace game = dice::hfe::game;
	namespace physics = dice::hfe::physics;
	HostGarage garage(gameDir, "us_heavy_mech", {0, 0, 20});
	CHECK(garage.round != nullptr);
	if (!garage.round) {
		return;
	}
	game::GameWorld& round = *garage.round;
	round.tick(1 / 30.0f); // its body
	const std::vector<game::GameWorld::SeatLayout> seats = round.vehicleSeats(garage.vehicle);
	int armed = -1;
	for (size_t i = 0; i < seats.size() && armed < 0; ++i) {
		armed = seats[i].weapons.empty() ? -1 : static_cast<int>(i);
	}
	CHECK(armed >= 0);
	dice::hfe::world::Object* walker = garage.objects.find(garage.vehicle);
	const physics::Vec3 there {60, 0, 90};
	walker->setPosition({there.x, there.y, there.z});
	round.placeRemoteBody(garage.vehicle, there, physics::Mat3 {}, {});
	dice::hfe::client::RemoteSeatGuns guns;
	dice::hfe::client::RemoteSeatGuns::Seat seat;
	seat.player = 1;
	seat.vehicle = garage.vehicle;
	seat.seat = armed;
	seat.firing[0] = seat.firing[1] = seat.firing[2] = true;
	for (int i = 0; i < 10; ++i) {
		guns.step(round, {seat}, 1 / 30.0f);
	}
	int near = 0, far = 0;
	for (const game::Projectile& p : round.projectiles()) {
		if (p.visual && p.shooter == garage.vehicle) {
			(std::hypot(p.origin.x - there.x, p.origin.z - there.z) < 10 ? near : far) += 1;
		}
	}
	CHECK(near > 0 && far == 0);
}

// The vehicle prediction end to end: a client drives a shipped car on the
// host over 127.0.0.1; its own copy (GameWorld::LoneVehicle) is stepped
// with each move it sends and corrected by each record of the driver's
// seat (Prediction.h's VehiclePrediction). Needs $BF2142_GAME_DIR.
TEST(NetHost_VehiclePrediction)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		std::printf("  (BF2142_GAME_DIR not set: skipped)\n");
		return;
	}
	HostGarage garage(gameDir, "eu_fav", {0, 0, 12});
	CHECK(garage.round != nullptr);
	if (!garage.round) {
		return;
	}
	dice::hfe::game::GameWorld& round = *garage.round;
	host::HostSetup setup;
	setup.level = "Garage";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, garage.logic, garage.templates, setup);
	CHECK(hosted.start());

	net::GameClient client;
	net::GameClientOptions options;
	options.playerName = "Driver";
	client.world().setGhostTemplates([&garage](uint32_t id) {
		const dice::hfe::world::ObjectTemplate* t = garage.templates.findById(id);
		return t ? net::ghostTemplateFrom(garage.templates, *t) : net::GhostTemplateNode {};
	});
	host::SoldierPrediction soldier(round);
	host::VehiclePrediction car(round);
	client.onMoveSent = [&](const net::PlayerMove& move) {
		soldier.step(move);
		car.step(move);
	};
	client.sendOnTicks = true;
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));

	dice::hfe::game::SoldierInput drive;
	uint32_t records = 0;
	float worstSeen = 0;
	int frame = 0;
	const auto step = [&] {
		++frame;
		client.setInput(net::playerInputFrom(drive));
		client.update();
		const net::RemoteWorld& world = client.world();
		if (world.controlRecords() != records) {
			records = world.controlRecords();
			const net::ControlState* state = world.controlState();
			const net::ControlObjectRecord& record = world.controlObject();
			if (state && !state->groups.empty()) {
				const net::NetworkableState& root = state->groups.front();
				if (root.kind == net::NetworkableKind::Soldier) {
					car.stop();
					if (!soldier.active()) {
						soldier.start(garage.templates.find("eu_light_soldier"), record.lastMove, root, record.position);
					} else {
						soldier.reconcile(record.lastMove, root, record.position);
					}
				} else if (root.kind == net::NetworkableKind::SimpleObject && record.vehicle) {
					soldier.stop();
					const net::RemoteObject* seen = world.object(record.vehicle);
					const dice::hfe::world::ObjectTemplate* t = seen ? garage.templates.findById(seen->templateId) : nullptr;
					if (!car.active()) {
						car.start(t, record.lastMove, root, record.position);
					} else {
						car.reconcile(record.lastMove, root, record.position);
					}
				}
			}
		}
		client.simulatedTick();
		hosted.tick();
		round.tick(1.0f / 30);
		if (car.active()) {
			// The prediction against the host's car at the same moment
			// (the host has taken every move sent but those in flight).
			const dice::hfe::world::Object* v = garage.objects.find(garage.vehicle);
			worstSeen = std::max(worstSeen, distance(car.position(), {v->position().x, v->position().y, v->position().z}));
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(33));
	};
	CHECK(pumpUntil(step, [&] { return client.world().gameState() == 1 && client.world().localPlayer() >= 0; }, 8000));
	const int me = client.world().localPlayer();
	client.selectTeam(2);
	dice::hfe::game::GameWorld::PlayerInfo info;
	CHECK(pumpUntil(step, [&] { return round.playerInfo(me, info) && info.team == 2; }));
	client.selectSpawnGroup(-1);
	CHECK(pumpUntil(step, [&] { return round.playerInfo(me, info) && info.alive; }, 6000));
	// Beside the car, then in: the use key until the host seats us.
	for (int tries = 0; tries < 40 && !(round.playerInfo(me, info) && info.vehicle); ++tries) {
		const float a = static_cast<float>(tries % 8) * 0.785398f, r = 1.5f + static_cast<float>(tries / 8);
		round.playerInfo(me, info);
		round.setSoldierPosition(info.soldier, {r * std::sin(a), 0, 12 + r * std::cos(a)});
		drive = {};
		drive.use = true;
		for (int i = 0; i < 4; ++i) {
			step();
		}
		drive = {};
		for (int i = 0; i < 4; ++i) {
			step();
		}
	}
	CHECK(round.playerInfo(me, info) && info.vehicle == garage.vehicle && info.seat == 0);
	CHECK(pumpUntil(step, [&] { return car.active(); }, 4000));
	std::map<uint16_t, uint32_t> hudGhosts;
	for (const net::RemoteObject& o : client.world().objectList()) {
		if (o.part == 0 && o.templateId == garage.templates.find("eu_fav")->id()) hudGhosts[o.ghost] = garage.vehicle;
	}
	host::RemoteHudWorld pilotHud(client.world(), round, hudGhosts);
	drive.throttle = 0.7f;
	step();
	CHECK(std::fabs(pilotHud.pilotThrust(garage.vehicle) - 0.7f) < 0.01f);
	CHECK(pilotHud.pilotThrust(garage.vehicle + 100000) == 0);
	const dice::hfe::world::Object* v = garage.objects.find(garage.vehicle);
	const dice::hfe::physics::Vec3 from {v->position().x, v->position().y, v->position().z};
	// Drive: full throttle, steering one way then the other, a stop.
	for (int i = 0; i < 30 * 10; ++i) {
		drive = {};
		drive.throttle = i < 30 * 8 ? 1.0f : -1.0f;
		drive.strafe = (i / 60) % 3 == 1 ? 0.7f : (i / 60) % 3 == 2 ? -0.5f : 0.0f;
		step();
	}
	const host::VehiclePrediction::Stats& st = car.stats();
	const float driven = distance(car.position(), from);
	std::printf("  vehicle prediction: %u steps, %u records (%u for moves not remembered), %u replayed, driven %.1f m; "
				"correction mean %.4f m, max %.4f m (%u over 1 cm); the prediction at most %.2f m from the host's car\n",
		st.steps, st.records, st.unknownMoves, st.replayed, driven, st.records ? st.sumCorrection / st.records : 0.0,
		st.maxCorrection, st.corrections, worstSeen);
	std::printf("  control records: %u decoded, %u of them relative to a history slot\n", client.world().controlStates(),
		client.world().relativeControlStates());
	CHECK(client.world().relativeControlStates() > client.world().controlStates() / 2);
	CHECK(client.world().controlStates() + 2 >= client.world().controlRecords());
	CHECK(st.records > 100 && st.unknownMoves < st.records / 10);
	CHECK(driven > 20);
	CHECK(st.sumCorrection / std::max(1u, st.records) < 0.05);
	client.disconnect();
}

// A joined client's soldier standing and walking on a vehicle's roof: the
// prediction meets the moving objects near it (GameWorld::soldierMovers,
// the soldier broad phase 0x006dcce0) as the server's soldier does, so it
// stays on the roof rather than falling through it between the records
// (before: corrections on nearly every record). Needs $BF2142_GAME_DIR.
TEST(NetHost_PredictionOnAVehicleRoof)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		std::printf("  (BF2142_GAME_DIR not set: skipped)\n");
		return;
	}
	HostGarage garage(gameDir, "eu_apc", {0, 0, 12});
	CHECK(garage.round != nullptr);
	if (!garage.round) {
		return;
	}
	dice::hfe::game::GameWorld& round = *garage.round;
	host::HostSetup setup;
	setup.level = "Garage";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, garage.logic, garage.templates, setup);
	CHECK(hosted.start());
	net::GameClient client;
	net::GameClientOptions options;
	options.playerName = "Rider";
	client.world().setGhostTemplates([&garage](uint32_t id) {
		const dice::hfe::world::ObjectTemplate* t = garage.templates.findById(id);
		return t ? net::ghostTemplateFrom(garage.templates, *t) : net::GhostTemplateNode {};
	});
	host::SoldierPrediction soldier(round);
	client.onMoveSent = [&](const net::PlayerMove& move) { soldier.step(move); };
	client.sendOnTicks = true;
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));
	dice::hfe::game::SoldierInput walk;
	uint32_t records = 0;
	const auto step = [&] {
		client.setInput(net::playerInputFrom(walk));
		client.update();
		const net::RemoteWorld& world = client.world();
		if (world.controlRecords() != records) {
			records = world.controlRecords();
			const net::ControlState* state = world.controlState();
			const net::ControlObjectRecord& record = world.controlObject();
			if (state && !state->groups.empty() && state->groups.front().kind == net::NetworkableKind::Soldier) {
				if (!soldier.active()) {
					soldier.start(garage.templates.find("us_light_soldier"), record.lastMove, state->groups.front(),
						record.position);
				} else {
					soldier.reconcile(record.lastMove, state->groups.front(), record.position);
				}
			}
		}
		client.simulatedTick();
		hosted.tick();
		round.tick(1.0f / 30);
		std::this_thread::sleep_for(std::chrono::milliseconds(33));
	};
	CHECK(pumpUntil(step, [&] { return client.world().gameState() == 1 && client.world().localPlayer() >= 0; }, 8000));
	const int me = client.world().localPlayer();
	client.selectTeam(2);
	dice::hfe::game::GameWorld::PlayerInfo info;
	CHECK(pumpUntil(step, [&] { return round.playerInfo(me, info) && info.team == 2; }));
	client.selectSpawnGroup(-1);
	CHECK(pumpUntil(step, [&] { return round.playerInfo(me, info) && info.alive; }, 6000));
	soldier.setOwner(2, info.soldier);
	// Dropped onto the roof; it settles there.
	const dice::hfe::world::Object* apc = garage.objects.find(garage.vehicle);
	round.setSoldierPosition(info.soldier, {apc->position().x, apc->position().y + 4.0f, apc->position().z});
	for (int i = 0; i < 60; ++i) {
		step();
	}
	CHECK(pumpUntil(step, [&] { return soldier.active(); }, 4000));
	const host::SoldierPrediction::Stats before = soldier.stats();
	// Standing two seconds, then a slow walk along the roof and back.
	for (int i = 0; i < 30 * 4; ++i) {
		walk = {};
		walk.throttle = i < 60 ? 0.0f : i < 90 ? 0.4f : -0.4f;
		step();
	}
	const host::SoldierPrediction::Stats& st = soldier.stats();
	const uint32_t taken = st.records - before.records;
	const double mean = taken ? (st.sumCorrection - before.sumCorrection) / taken : 0.0;
	round.playerInfo(me, info);
	std::printf("  on the roof (%.2f m up): %u records, correction mean %.4f m (%u over 1 cm)\n", info.position.y, taken,
		mean, st.corrections - before.corrections);
	CHECK(info.alive && info.position.y > 1.5f); // on the roof, not beside the vehicle
	CHECK(taken > 60);
	CHECK(mean < 0.01);
	CHECK(st.corrections - before.corrections < taken / 10);
	client.disconnect();
}

// The heavy IFV's repair cells on a joined client: the root's state carries
// its armored children (mask 0x800000, the root's list in post-order,
// armor.fullChildSync eighths), the host the cells' eighths among them
// (GameWorld::repairCellEighths), and the client's vehicle HUD shows the cells
// with hudRepairCellNo (0x007a1e50) from it: all up, then all down as the
// hull is wrecked. Needs $BF2142_GAME_DIR.
TEST(NetHost_JoinedRepairCells)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		std::printf("  (BF2142_GAME_DIR not set: skipped)\n");
		return;
	}
	HostGarage garage(gameDir, "eu_ifv", {0, 0, 12});
	if (!garage.round) {
		return; // no heavy IFV in this install
	}
	dice::hfe::game::GameWorld& round = *garage.round;
	const dice::hfe::world::ObjectTemplate* ifv = garage.templates.find("eu_ifv");
	const net::GhostTemplateNode node = net::ghostTemplateFrom(garage.templates, *ifv);
	const std::vector<bool>& cells = node.hints.armoredRepairCells;
	CHECK(cells.size() == node.hints.armoredChildren.size() && std::count(cells.begin(), cells.end(), true) == 7);
	host::HostSetup setup;
	setup.level = "Garage";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, garage.logic, garage.templates, setup);
	CHECK(hosted.start());
	net::GameClient client;
	net::GameClientOptions options;
	options.playerName = "Gunner";
	client.world().setGhostTemplates([&garage](uint32_t id) {
		const dice::hfe::world::ObjectTemplate* t = garage.templates.findById(id);
		return t ? net::ghostTemplateFrom(garage.templates, *t) : net::GhostTemplateNode {};
	});
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));
	const auto step = [&] {
		client.update();
		client.simulatedTick();
		hosted.tick();
		round.tick(1.0f / 30);
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	};
	const auto seen = [&]() -> std::vector<bool> {
		for (const net::RemoteObject& o : client.world().objectList()) {
			if (o.templateId == ifv->id() && o.part == 0) {
				return o.repairCells;
			}
		}
		return {};
	};
	const auto all = [](const std::vector<bool>& v, bool up) {
		return v.size() == 7 && std::all_of(v.begin(), v.end(), [up](bool b) { return b == up; });
	};
	CHECK(pumpUntil(step, [&] { return all(seen(), true); }, 8000));
	// The HUD's view of it (RemoteHudWorld, the ghost as the vehicle's
	// object; here the host's own object stands in for the client's): the
	// cells, and the gunner's turret turn from its bundle ghost.
	std::map<uint16_t, uint32_t> ghostObjects;
	for (const net::RemoteObject& o : client.world().objectList()) {
		if (o.templateId == ifv->id() && o.part == 0) {
			ghostObjects[o.ghost] = garage.vehicle;
		}
	}
	host::RemoteHudWorld hudWorld(client.world(), round, ghostObjects);
	CHECK(all(hudWorld.repairCells(garage.vehicle), true));
	float yaw = 99, pitch = 99;
	const auto seats = round.vehicleSeats(garage.vehicle);
	bool turret = false;
	for (size_t i = 0; i < seats.size(); ++i) {
		if (!seats[i].yawBundle.empty() && !seats[i].weapon.empty()) {
			turret = true;
			CHECK(hudWorld.gunTurn(garage.vehicle, static_cast<int>(i), yaw, pitch) && std::fabs(yaw - seats[i].frameYaw) < 1
				&& std::fabs(pitch) < 1);
			CHECK(hudWorld.seatYaw(garage.vehicle, static_cast<int>(i), yaw) && std::fabs(yaw) < 1);
			break;
		}
	}
	CHECK(turret);
	// The cells in eighths (0x005ffec0's capture): the hull at 90 %, each
	// cell mirrors it at 99 of 110, seven eighths, which the client sets
	// its cells to (GameWorld::setRemoteRepairCells) for their effects.
	const auto eighths = [&]() -> std::vector<int> {
		for (const net::RemoteObject& o : client.world().objectList()) {
			if (o.templateId == ifv->id() && o.part == 0) {
				return o.repairCellEighths;
			}
		}
		return {};
	};
	// The dirty masks (0x005800e0, 0x0057f420): the first state carries
	// every field, a later one only what changed. The hull's hit points
	// alone go in fewer bits than the whole state did.
	const auto rootState = [&]() -> std::pair<uint32_t, size_t> {
		for (const net::RemoteObject& o : client.world().objectList()) {
			if (o.templateId == ifv->id() && o.part == 0) {
				return {o.updates, o.stateBits};
			}
		}
		return {0, 0};
	};
	size_t wholeBits = rootState().second;
	for (int i = 0; i < 30; ++i) {
		step(); // standing: the masks stay clear
	}
	const auto standing = rootState();
	wholeBits = std::max(wholeBits, standing.second);
	for (int i = 0; i < 30; ++i) {
		step();
	}
	CHECK(rootState().first <= standing.first + 1);
	round.setHitPoints(garage.vehicle, round.hitPoints(garage.vehicle) * 0.9f);
	CHECK(pumpUntil(step, [&] { return eighths() == std::vector<int>(7, 7); }, 6000));
	CHECK(rootState().second > 0 && rootState().second < wholeBits);
	round.applyDamage(garage.vehicle, 5000);
	CHECK(pumpUntil(step, [&] { return all(seen(), false); }, 6000));
	CHECK(all(round.repairCells(garage.vehicle), false));
	client.disconnect();
}

// A drop pod seen from a joined client: the map's list (0x005cf6d0 puts a Parachute in it as a
// PlayerControlObject's 0x005cd4f0 does) has the pod once with its rider, a teammate or the client's own player,
// from the launch until he is out, and he is on foot again after it.
TEST(NetHost_JoinedPodOnTheMap)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	HostGarage garage(gameDir, "eu_apc_pods", {0, 0, 12});
	CHECK(garage.round != nullptr);
	if (!garage.round) {
		return;
	}
	dice::hfe::game::GameWorld& round = *garage.round;
	host::HostSetup setup;
	setup.level = "Garage";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, garage.logic, garage.templates, setup);
	CHECK(hosted.start());
	net::GameClient client;
	net::GameClientOptions options;
	options.playerName = "Watcher";
	client.world().setGhostTemplates([&garage](uint32_t id) {
		const dice::hfe::world::ObjectTemplate* t = garage.templates.findById(id);
		return t ? net::ghostTemplateFrom(garage.templates, *t) : net::GhostTemplateNode {};
	});
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));
	const auto step = [&] {
		client.update();
		client.simulatedTick();
		hosted.tick();
		round.tick(1.0f / 30);
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	};
	CHECK(pumpUntil(step, [&] { return client.world().localPlayer() >= 0 && client.world().player(client.world().localPlayer()); }, 8000));
	const int me = client.world().localPlayer();
	round.setPlayerTeam(me, 2);
	const int mate = round.addPlayer("Mate", 2, false);
	std::map<uint16_t, uint32_t> ghostObjects;
	const host::RemoteHudWorld hud(client.world(), round, ghostObjects);
	for (const int rider : {mate, me}) {
		round.setSpawnVehicle(rider, garage.vehicle);
		CHECK(round.spawnSoldier(rider));
		const auto seats = round.vehicleSeats(garage.vehicle);
		int seat = -1;
		for (size_t i = 0; i < seats.size() && seat < 0; ++i) {
			std::string name = seats[i].name;
			std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			seat = name.find("podcannon") != std::string::npos ? static_cast<int>(i) : -1;
		}
		CHECK(seat > 0);
		dice::hfe::game::SoldierInput input;
		input.switchSeat = seat + 1;
		round.setInput(rider, input);
		round.tick(1.0f / 30);
		round.setInput(rider, {});
		for (int i = 0; i < 10; ++i) {
			step();
		}
		CHECK(round.launchPod(rider) && !round.pods().empty());
		if (round.pods().empty()) {
			break;
		}
		const uint32_t pod = round.pods().back().object;
		const dice::hfe::world::Object* object = round.objects().find(pod);
		const uint32_t podTemplate = object->objectTemplate()->id();
		int known = 0, good = 0, steps = 0;
		bool landed = false;
		for (; steps < 900 && !landed; ++steps) {
			step();
			if (steps == 20) {
				round.setBodyVelocity(pod, {15, -15, 0}); // down, clear of the APC
			}
			for (const net::RemoteObject& o : client.world().objectList()) {
				if (o.part == 0 && o.templateId == podTemplate) {
					ghostObjects[o.ghost] = pod;
				}
			}
			dice::hfe::game::GameWorld::PlayerInfo info;
			CHECK(hud.playerInfo(rider, info));
			if (info.vehicle == pod && round.objects().find(pod)) { // (the host's object stands in for the client's)
				++known;
				const auto list = hud.vehicleList();
				good += std::count_if(list.begin(), list.end(), [pod](const auto& v) { return v.object == pod; }) == 1
					&& hud.vehicleOccupants(pod) == std::vector<int> {rider} ? 1 : 0;
			} else if (info.vehicle == pod) {
				continue; // the client's own control record is a few ticks behind
			} else if (known > 0) {
				landed = true;
				CHECK(info.alive && info.vehicle == 0);
			}
		}
		std::fprintf(stderr, "  %s in the pod for %d of the client's ticks, on its map in %d; out after %d\n",
			rider == me ? "the client" : "a mate", known, good, steps);
		CHECK(landed && known > 20 && good == known);
		dice::hfe::game::GameWorld::PlayerInfo out;
		CHECK(round.playerInfo(rider, out));
		round.setSoldierPosition(out.soldier, {60, 0, 60}); // clear of the next pod
		for (int i = 0; i < 15; ++i) {
			step();
		}
		ghostObjects.clear();
	}
	client.disconnect();
}

// A client that joins later is told who sits where: after the objects, each
// player's kit and then the seat he holds (0x0057dda0, EnterVehicle at
// 0x0057e3eb with the bit 0), as the server has it then. Someone who gets
// out while the client loads, or in the tick it is told, is on foot there.
TEST(NetHost_LateJoinerKnowsWhoSits)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	HostGarage garage(gameDir, "eu_apc_pods", {0, 0, 12});
	CHECK(garage.round != nullptr);
	if (!garage.round) {
		return;
	}
	dice::hfe::game::GameWorld& round = *garage.round;
	host::HostSetup setup;
	setup.level = "Garage";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, garage.logic, garage.templates, setup);
	CHECK(hosted.start());
	std::vector<int> crew;
	dice::hfe::game::GameWorld::PlayerInfo info;
	const auto hostTick = [&] {
		round.tick(1.0f / 30);
		hosted.tick();
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	};
	for (int i = 0; i < 10; ++i) { // the APC has its body after a tick
		hostTick();
	}
	const auto board = [&](int seat) { // the next one spawns into the APC
		crew.push_back(round.addPlayer("Crew" + std::to_string(crew.size()), 2, false));
		round.setSpawnVehicle(crew.back(), garage.vehicle);
		CHECK(round.spawnSoldier(crew.back()));
		CHECK(round.playerInfo(crew.back(), info) && info.vehicle == garage.vehicle && info.seat == seat);
	};
	board(0);
	board(1);
	int neverIn = 0, inThenOut = 0;
	// His tick: before the client has loaded (-3 to -1), from the packet that
	// says so on (0 to 6, a race with the host's answer either may win), and
	// once the client has been told he is in.
	constexpr int kOnceTold = 7;
	for (int leaves = -3; leaves <= kOnceTold; ++leaves) {
		board(2);
		const int leaver = crew.back();
		for (int i = 0; i < 45; ++i) { // (the use key leaves after a second in the seat)
			hostTick();
		}
		net::GameClient client;
		client.answerLoadAfterLevel = true;
		client.world().setGhostTemplates([&garage](uint32_t id) {
			const dice::hfe::world::ObjectTemplate* t = garage.templates.findById(id);
			return t ? net::ghostTemplateFrom(garage.templates, *t) : net::GhostTemplateNode {};
		});
		int told = 0, gone = 0;
		client.onEvent = [&](const net::GameEvent& e) {
			if (e.type == net::kEvExitVehicle && e.i(0) == leaver) {
				CHECK(++gone <= told);
			}
			if (e.type != net::kEvEnterVehicle) {
				return;
			}
			const net::RemotePlayer* who = client.world().player(e.i(0));
			CHECK(client.world().object(static_cast<uint16_t>(e.u(1))) && who && who->soldierGhost); // both known by then
			told += e.i(0) == leaver ? 1 : 0;
		};
		CHECK(client.connect("127.0.0.1", hosted.gamePort(), {}));
		CHECK(pumpUntil([&] { client.update(); hostTick(); }, [&] { return client.world().hasLevel(); }));
		const auto isOut = [&] { return round.playerInfo(leaver, info) && info.alive && info.vehicle == 0; };
		int tick = -3;
		std::optional<size_t> sent; // the client's packets as it had loaded: the next says so, by its own clock
		const auto step = [&] {
			if (tick == 0 && !sent) {
				CHECK(isOut() == (leaves < 0));
				client.levelLoaded();
				sent = client.packetsSent();
			}
			client.update();
			const bool counts = tick < 0 || client.packetsSent() > *sent;
			dice::hfe::game::SoldierInput input;
			input.use = leaves == kOnceTold ? told > 0 && !isOut() : counts && tick == leaves;
			round.setInput(leaver, input);
			tick += counts ? 1 : 0;
			hostTick();
		};
		const bool settled = pumpUntil(step, [&] {
			const net::RemotePlayer* there = client.world().player(leaver);
			return tick >= kOnceTold && client.world().roundStarted() && isOut() && there && there->vehicleGhost == 0;
		}, 8000);
		CHECK(settled);
		if (!settled) {
			return;
		}
		for (int i = 0; i < 10; ++i) { // and it stays so
			step();
		}
		CHECK(isOut() && told == gone && told <= 1);
		CHECK((leaves >= 0 || told == 0) && (leaves < kOnceTold || told == 1));
		(told ? inThenOut : neverIn) += 1;
		const uint16_t root = hosted.ghostOfObject(garage.vehicle);
		const std::vector<int> seated = round.vehicleOccupants(garage.vehicle);
		CHECK(client.world().roundStarted() && seated.size() > 3);
		for (const int player : crew) {
			CHECK(round.playerInfo(player, info));
			const net::RemotePlayer* there = client.world().player(player);
			CHECK(there && there->alive && there->vehicleGhost == (info.vehicle ? root + info.seat : 0));
		}
		for (size_t seat = 0; seat < seated.size(); ++seat) {
			const net::RemoteObject* there = client.world().object(static_cast<uint16_t>(root + seat));
			CHECK(there && there->occupant == seated[seat]);
		}
		// The way out told before the vehicle's ghost is there: nobody is in it
		// once it comes.
		net::GameEvent in, out;
		in.type = net::kEvEnterVehicle;
		in.values = {static_cast<uint32_t>(crew[0]), 60000, 0};
		out.type = net::kEvExitVehicle;
		out.values = {static_cast<uint32_t>(crew[0]), 0};
		net::CreateObjectInfo late;
		late.templateId = round.objects().find(garage.vehicle)->objectTemplate()->id();
		late.ghost = 60000;
		late.count = 1;
		for (const net::GameEvent& e : {in, out, net::makeCreateObject(late)}) {
			client.world().apply(e);
		}
		CHECK(client.world().object(60000) && client.world().object(60000)->occupant == -1);
		CHECK(client.world().player(crew[0])->vehicleGhost == 0);
		client.disconnect();
	}
	std::fprintf(stderr, "  out before the client was told: %d times; told in, then out: %d\n", neverIn, inThenOut);
	CHECK(neverIn > 0 && inThenOut > 0);
}

// A ducking seat seen from a joined client: the host's player in a bipod
// (allowDucking) crouches, the seat ducks (0x005ca2e0 -> setDucking,
// 0x005c7cf0), and the vehicle root's networkable carries it (SimpleObject
// 0x100000, PCO +0x18c), which the client's seated soldier lets go of
// the grips by (animateRemoteSeated). Needs $BF2142_GAME_DIR.
TEST(NetHost_JoinedDuckingSeat)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	HostGarage garage(gameDir, "eu_bipod", {0, 0, 4});
	CHECK(garage.round != nullptr);
	if (!garage.round) {
		return;
	}
	dice::hfe::game::GameWorld& round = *garage.round;
	const dice::hfe::world::ObjectTemplate* bipod = garage.templates.find("eu_bipod");
	host::HostSetup setup;
	setup.level = "Garage";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, garage.logic, garage.templates, setup);
	CHECK(hosted.start());
	CHECK(round.spawnPlayer(2) != nullptr);
	net::GameClient client;
	net::GameClientOptions options;
	options.playerName = "Watcher";
	client.world().setGhostTemplates([&garage](uint32_t id) {
		const dice::hfe::world::ObjectTemplate* t = garage.templates.findById(id);
		return t ? net::ghostTemplateFrom(garage.templates, *t) : net::GhostTemplateNode {};
	});
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));
	dice::hfe::game::SoldierInput input;
	const auto step = [&] {
		round.setPlayerInput(input);
		client.update();
		hosted.tick();
		round.tick(1.0f / 30);
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	};
	const auto seen = [&]() -> const net::RemoteObject* {
		for (const net::RemoteObject& o : client.world().objectList()) {
			if (o.templateId == bipod->id() && o.part == 0) {
				return client.world().object(o.ghost);
			}
		}
		return nullptr;
	};
	CHECK(pumpUntil(step, [&] { return seen() != nullptr; }, 8000));
	// In: the use key beside it.
	for (int tries = 0; tries < 40 && !round.playerVehicle(); ++tries) {
		const float a = static_cast<float>(tries % 8) * 0.785398f, r = 0.8f + static_cast<float>(tries / 8) * 0.5f;
		round.setSoldierPosition(round.playerObject(), {r * std::sin(a), 0, 4 + r * std::cos(a)});
		input = {};
		input.use = true;
		for (int i = 0; i < 3; ++i) {
			step();
		}
		input = {};
		for (int i = 0; i < 3; ++i) {
			step();
		}
	}
	CHECK(round.playerVehicle() && round.playerVehicle()->id() == garage.vehicle);
	CHECK(!round.seatDucking(garage.vehicle, 0));
	// Its IK object is its gun (eu_mg_stationary, a firearm with an Ik
	// component): the seat system's messages 4 while zoomed and 1 while
	// firing (0x005ef250's weapon layers), cleared otherwise.
	const auto seats = round.vehicleSeats(garage.vehicle);
	CHECK(!seats.empty());
	if (!seats.empty()) {
		CHECK(round.ikWeaponMessages(*bipod, seats[0], true, false, 0) == 4);
		CHECK(round.ikWeaponMessages(*bipod, seats[0], false, true, 4 | 2) == (1 | 2));
		CHECK(round.ikWeaponMessages(*bipod, seats[0], false, false, 1 | 4) == 0);
	}
	input = {};
	input.pose = dice::hfe::game::SoldierPose::Crouch;
	CHECK(pumpUntil(step, [&] { return seen() && seen()->seatDucking; }));
	CHECK(round.seatDucking(garage.vehicle, 0));
	input = {};
	CHECK(pumpUntil(step, [&] { return seen() && !seen()->seatDucking; }));
	client.disconnect();
}

// GameWorld::removePlayer (the game server's destroyPlayer, 0x004acfb0):
// the soldier dies and lies, the squad and the command are left, the id is
// free for the next player.
// The own state's rounds and magazines (0x00595e50: slot 0xb0, the loaded
// one with them, -1 without end) against the host's own HUD, through a shot,
// a reload and a change of weapon.
TEST(NetHost_JoinedAmmunitionIsTheHosts)
{
	using namespace dice::hfe;
	HostRange range;
	game::GameWorld& round = *range.round;
	range.templates.registerType(4, "GenericFireArm");
	range.templates.registerType(6, "Kit");
	world::ObjectTemplate* kit = range.templates.create("Kit", "test_kit");
	const struct {
		const char *name, *slot, *mags;
	} guns[] = {{"test_rifle", "3", "4"}, {"test_pistol", "2", "1"}, {"test_endless", "4", "-1"}};
	for (const auto& gun : guns) {
		world::ObjectTemplate* t = range.templates.create("GenericFireArm", gun.name);
		t->settings()["itemIndex"] = gun.slot;
		t->settings()["ammo.magSize"] = "5";
		t->settings()["ammo.nrOfMags"] = gun.mags;
		t->settings()["ammo.reloadTime"] = "0.1";
		kit->children().push_back({gun.name, {}, {}});
	}
	host::HostSetup setup;
	setup.level = "Range";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, range.logic, range.templates, setup);
	CHECK(hosted.start());
	net::GameClient client;
	client.world().setGhostTemplates([&range](uint32_t id) {
		const world::ObjectTemplate* t = range.templates.findById(id);
		return t ? net::ghostTemplateFrom(range.templates, *t) : net::GhostTemplateNode {};
	});
	client.sendOnTicks = true;
	net::GameClientOptions options;
	options.playerName = "Rifleman";
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));
	game::SoldierInput input;
	const auto step = [&] {
		client.setInput(net::playerInputFrom(input));
		client.update();
		client.simulatedTick();
		hosted.tick();
		round.tick(1.0f / 30);
	};
	CHECK(pumpUntil(step, [&] { return client.world().gameState() == 1 && client.world().localPlayer() >= 0; }, 6000));
	const int me = client.world().localPlayer();
	round.setKit(me, "test_kit", "us_light_soldier");
	CHECK(round.spawnSoldier(me));
	host::LocalHudWorld local(round, range.logic);
	local.viewedPlayer = me;
	// The host's gun as expected, and the client told the same.
	const auto agree = [&](const char* name, int rounds, int mags) {
		const bool same = pumpUntil(step, [&] {
			const host::HudWorld::Weapon held = local.heldWeapon();
			const net::ControlState* state = client.world().lastRecordState();
			return held.gun && !held.gun->reloading() && held.weapon && held.weapon->name() == name && held.rounds == rounds
				&& held.mags == mags && state && state->hasOwn && state->own.weapons[0].active
				&& state->own.weapons[0].ammo == rounds && state->own.weapons[0].magazines == mags;
		}, 2000);
		if (!same) {
			const host::HudWorld::Weapon held = local.heldWeapon();
			const net::ControlState* state = client.world().lastRecordState();
			std::fprintf(stderr, "  %s: host %d x %d, client %d x %d, wanted %d x %d\n", name, held.rounds, held.mags,
				state ? state->own.weapons[0].ammo : -9, state ? state->own.weapons[0].magazines : -9, rounds, mags);
		}
		return same;
	};
	const auto until = [&](auto done) {
		CHECK(pumpUntil(step, done, 5000));
		input = {};
	};
	CHECK(agree("test_rifle", 5, 4));
	input.fire = true;
	until([&] { return local.heldWeapon().rounds == 0; });
	CHECK(agree("test_rifle", 0, 4));
	input.reload = true;
	until([&] { return local.heldWeapon().rounds == 5; });
	CHECK(agree("test_rifle", 5, 3));
	input.selectItem = 2;
	until([&] { return local.heldWeapon().weapon == range.templates.find("test_pistol"); });
	CHECK(agree("test_pistol", 5, 1));
	input.selectItem = 4;
	until([&] { return local.heldWeapon().weapon == range.templates.find("test_endless"); });
	CHECK(agree("test_endless", 5, -1));
	input.selectItem = 3;
	until([&] { return local.heldWeapon().weapon == range.templates.find("test_rifle"); });
	CHECK(agree("test_rifle", 5, 3));
	client.disconnect();
}

// The same for a seat's weapon groups: the shipped gunship's pilot, his
// cannon without end and his rockets (10 x 6).
TEST(NetHost_JoinedSeatAmmunitionIsTheHosts)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		std::printf("  (BF2142_GAME_DIR not set: skipped)\n");
		return;
	}
	HostGarage garage(gameDir, "us_ag", {0, 3, 6});
	CHECK(garage.round != nullptr);
	if (!garage.round) {
		return;
	}
	dice::hfe::game::GameWorld& round = *garage.round;
	host::HostSetup setup;
	setup.level = "Garage";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, garage.logic, garage.templates, setup);
	CHECK(hosted.start());
	net::GameClient client;
	client.world().setGhostTemplates([&garage](uint32_t id) {
		const dice::hfe::world::ObjectTemplate* t = garage.templates.findById(id);
		return t ? net::ghostTemplateFrom(garage.templates, *t) : net::GhostTemplateNode {};
	});
	client.sendOnTicks = true;
	net::GameClientOptions options;
	options.playerName = "Pilot";
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));
	dice::hfe::game::SoldierInput input;
	const auto step = [&] {
		client.setInput(net::playerInputFrom(input));
		client.update();
		client.simulatedTick();
		hosted.tick();
		round.tick(1.0f / 30);
	};
	CHECK(pumpUntil(step, [&] { return client.world().gameState() == 1 && client.world().localPlayer() >= 0; }, 6000));
	const int me = client.world().localPlayer();
	client.selectTeam(2);
	dice::hfe::game::GameWorld::PlayerInfo info;
	CHECK(pumpUntil(step, [&] { return round.playerInfo(me, info) && info.team == 2; }));
	client.selectSpawnGroup(-1);
	CHECK(pumpUntil(step, [&] { return round.playerInfo(me, info) && info.alive; }, 6000));
	// Beside the gunship, then in, as in NetHost_VehiclePrediction.
	int frame = 0;
	for (int tries = 0; tries < 40 && !(round.playerInfo(me, info) && info.vehicle); ++tries) {
		const float a = static_cast<float>(tries % 8) * 0.785398f, r = 2.0f + static_cast<float>(tries / 8);
		const auto at = garage.objects.find(garage.vehicle)->position();
		round.setSoldierPosition(info.soldier, {at.x + r * std::sin(a), 0, at.z + r * std::cos(a)});
		for (int i = 0; i < 8; ++i) {
			input.use = i < 4;
			pumpUntil(step, [] { return true; });
			std::this_thread::sleep_for(std::chrono::milliseconds(33));
		}
	}
	input = {};
	const auto agree = [&] {
		int groups = 0;
		const net::ControlState* state = client.world().lastRecordState();
		for (int g = 0; state && state->hasOwn && g < 3; ++g) {
			const int index = round.seatWeaponIndex(info.vehicle, info.seat, g);
			const dice::hfe::game::FireArm* arm = index >= 0 ? round.seatFireArm(info.vehicle, info.seat, index) : nullptr;
			if (!arm) {
				continue;
			}
			const auto& own = state->own.weapons[g];
			if (!own.active || own.ammo != arm->roundsInMag() || own.magazines != arm->magazines()) {
				return 0;
			}
			++groups;
		}
		return groups;
	};
	CHECK(round.playerInfo(me, info) && info.seat == 0);
	CHECK(pumpUntil(step, [&] { return agree() >= 2; }, 5000));
	const dice::hfe::game::FireArm* rockets = nullptr;
	for (int g = 0; g < 3; ++g) {
		const int index = round.seatWeaponIndex(info.vehicle, info.seat, g);
		const auto* arm = index >= 0 ? round.seatFireArm(info.vehicle, info.seat, index) : nullptr;
		rockets = arm && arm->settings().magSize == 10 ? arm : rockets;
	}
	CHECK(rockets && rockets->magazines() == 6 && rockets->roundsInAll() == 60);
	if (rockets) {
		CHECK(pumpUntil(step, [&] {
			input.fire = ++frame % 4 < 2;
			return rockets->magazines() == 5;
		}, 20000));
		input = {};
		CHECK(pumpUntil(step, [&] { return !rockets->reloading() && agree() >= 2; }, 5000));
	}
	client.disconnect();
}

TEST(GameWorld_RemovePlayerFreesItsSlot)
{
	HostRange range;
	dice::hfe::game::GameWorld& round = *range.round;
	const int a = round.addPlayer("A", 1, false);
	const int b = round.addPlayer("B", 1, false);
	CHECK(round.spawnSoldier(a) && round.joinSquad(a, 1) && round.joinSquad(b, 1));
	round.setCommander(1, b); // may be refused without a commander kit
	dice::hfe::game::GameWorld::PlayerInfo info;
	CHECK(round.playerInfo(a, info) && info.alive && info.squad == 1);
	const uint32_t soldier = info.soldier;
	CHECK(round.removePlayer(a));
	CHECK(!round.playerInfo(a, info) && !round.removePlayer(a));
	CHECK(round.objects().find(soldier) != nullptr); // the body lies on
	CHECK(round.playerList().size() == 1);
	CHECK(round.playerInfo(b, info) && info.squad == 1);
	const int commanderBefore = round.commander(1);
	CHECK(round.removePlayer(b));
	CHECK(commanderBefore != b || round.commander(1) != b);
	// The lowest free id first.
	CHECK(round.addPlayer("C", 2, false) == a && round.addPlayer("D", 2, false) == b);
	CHECK(round.addPlayer("E", 2, false) == 2);
	CHECK(round.playerInfo(a, info) && info.name == "C" && info.team == 2 && !info.alive && info.squad == 0);
	for (int i = 0; i < 30; ++i) {
		round.tick(1.0f / 30);
	}
}

// The crosshair object and Radio.sendSpottedMessage (0x0075be30, 0x007c8160):
// the enemy the view's ray meets is reported to the spotter's squad.
TEST(GameWorld_SpotMissKeepsGroundPoint)
{
	HostRange range;
	auto& round = *range.round;
	dice::hfe::physics::Vec3 point {-4000, -4000, -4000};
	CHECK(round.viewTarget({0, 10, 0}, {0, -1, 0}, 100, 1, 0, {}, &point) == -1);
	// This fixture samples its height-only terrain every 2 m.
	CHECK(std::abs(point.x) < 0.01f && point.y <= 0 && point.y > -2.1f && std::abs(point.z) < 0.01f);
	CHECK(round.viewTarget({0, 10, 0}, {0, 1, 0}, 100, 1, 0, {}, &point) == -1);
	CHECK(point.x == -4000 && point.z == -4000);
}

TEST(GameWorld_SpottedCrosshairTarget)
{
	HostRange range;
	dice::hfe::game::GameWorld& round = *range.round;
	const int a = round.addPlayer("A", 1, false);
	const int b = round.addPlayer("B", 2, false);
	const int c = round.addPlayer("C", 1, false);
	CHECK(round.spawnSoldier(a) && round.spawnSoldier(b) && round.spawnSoldier(c));
	round.tick(1.0f / 30);
	dice::hfe::game::GameWorld::PlayerInfo me, enemy, mate;
	round.playerInfo(a, me);
	round.playerInfo(b, enemy);
	round.playerInfo(c, mate);
	const float yaw = me.yaw * 3.14159265f / 180.0f;
	const dice::hfe::physics::Vec3 ahead {std::sin(yaw), 0, std::cos(yaw)};
	// The mate beside the line (a friend in it would be picked: SpotPickCone).
	const dice::hfe::physics::Vec3 side {std::cos(yaw), 0, -std::sin(yaw)};
	round.setSoldierPosition(mate.soldier, me.position + ahead * 8.0f + side * 3.0f);
	round.setSoldierPosition(enemy.soldier, me.position + ahead * 30.0f);
	round.tick(1.0f / 30);
	CHECK(round.crosshairTarget(c) == -1 || round.crosshairTarget(c) == b);
	dice::hfe::physics::Vec3 at;
	CHECK(round.crosshairTarget(a, 300, &at) == b);
	CHECK(round.crosshairTarget(a, 10) == -1); // out of reach
	CHECK(!round.squadKnows(1, 0, b));
	CHECK(round.spotCrosshair(a) == b);
	CHECK(round.squadKnows(1, 0, b));
}

// The view pick's cone (0x0075bfe0 with the rose's 0.995 cosine, +0x200):
// an enemy 3.8 deg off the view, well clear of the ray, is picked; a nearer
// friend in the cone is picked instead and hides him (0x0075be30's team
// test then reports nobody).
TEST(GameWorld_SpotPickCone)
{
	HostRange range;
	dice::hfe::game::GameWorld& round = *range.round;
	const int a = round.addPlayer("A", 1, false);
	const int b = round.addPlayer("B", 2, false);
	const int c = round.addPlayer("C", 1, false);
	CHECK(round.spawnSoldier(a) && round.spawnSoldier(b) && round.spawnSoldier(c));
	round.tick(1.0f / 30);
	dice::hfe::game::GameWorld::PlayerInfo me, enemy, mate;
	round.playerInfo(a, me);
	round.playerInfo(b, enemy);
	round.playerInfo(c, mate);
	const float yaw = me.yaw * 3.14159265f / 180.0f;
	const dice::hfe::physics::Vec3 ahead {std::sin(yaw), 0, std::cos(yaw)};
	const dice::hfe::physics::Vec3 side {std::cos(yaw), 0, -std::sin(yaw)};
	round.setSoldierPosition(enemy.soldier, me.position + ahead * 30.0f + side * 2.0f);
	round.setSoldierPosition(mate.soldier, me.position + ahead * 15.0f + side * 20.0f);
	round.tick(1.0f / 30);
	CHECK(round.crosshairTarget(a) == b);
	round.setSoldierPosition(enemy.soldier, me.position + ahead * 30.0f + side * 4.0f); // 7.6 deg
	round.tick(1.0f / 30);
	CHECK(round.crosshairTarget(a) == -1);
	round.setSoldierPosition(enemy.soldier, me.position + ahead * 30.0f + side * 2.0f);
	round.setSoldierPosition(mate.soldier, me.position + ahead * 15.0f + side * 1.0f);
	round.tick(1.0f / 30);
	CHECK(round.crosshairTarget(a) == -1);
	// The reach is GSViewDistance as held (rounded, 20..3000; 500 unset).
	CHECK(round.spotReach() == 500);
	round.viewDistance = [] { return 812.4f; };
	CHECK(round.spotReach() == 812);
	round.viewDistance = [] { return 5.0f; };
	CHECK(round.spotReach() == 20);
}

// The view pick's ray meets a crewed walker's collision mesh anywhere, not
// only near its origin (0x0075bfe0, the scene's ray, then 0x0075be30's crew
// of the object met): aimed at a part of the mesh well off the origin and
// outside the cone, the walker's crew is picked. Needs $BF2142_GAME_DIR.
TEST(GameWorld_SpotPickWalkerMesh)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	namespace game = dice::hfe::game;
	namespace physics = dice::hfe::physics;
	HostGarage garage(gameDir, "us_heavy_mech", {0, 0, 0});
	CHECK(garage.round != nullptr);
	if (!garage.round) {
		return;
	}
	game::GameWorld& round = *garage.round;
	round.tick(1 / 30.0f);
	const dice::hfe::world::Vec3& o = garage.objects.find(garage.vehicle)->position();
	const physics::Vec3 origin {o.x, o.y, o.z};
	const physics::Vec3 eye = origin + physics::Vec3 {0, 0, 8};
	physics::Vec3 dir {};
	bool found = false;
	// Directions from 8 m that meet the walker's mesh more than 2.5 m from
	// its origin (the old 2.5 m ball) and outside the 0.995 cone.
	for (int i = 0; i < 61 * 61 && !found; ++i) {
		const float yaw = (i % 61 - 30) * 3.14159265f / 180.0f, pitch = (i / 61 - 30) * 3.14159265f / 180.0f;
		const physics::Vec3 d {std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch)};
		const physics::Vec3 off = origin - eye;
		const float along = physics::dot(off, d);
		float fraction = 0;
		uint32_t object = 0;
		if (physics::lengthSquared(off) - along * along > 2.5f * 2.5f
			&& along < 0.99f * std::sqrt(physics::lengthSquared(off))
			&& round.segmentHit(eye, eye + d * 100.0f, 0, fraction, object) && object == garage.vehicle) {
			dir = d;
			found = true;
		}
	}
	CHECK(found);
	const std::vector<game::GameWorld::ViewCandidate> crew {{7, 2, origin, garage.vehicle}};
	physics::Vec3 at;
	CHECK(round.viewTarget(eye, dir, 500, 1, 0, crew, &at) == 7);
	CHECK(round.viewTarget(eye, dir, 500, 2, 0, crew) == -1); // his own team
	CHECK(round.viewTarget(eye, dir, 500, 1, 0, {}) == -1);   // empty
	// Aimed low from 40 m: the ground is met about 35 m out, short of the
	// walker; the heightmap's ray only sets the reach to 1.3 x that, so the
	// walker 5.5 deg off the view is still picked.
	const physics::Vec3 low = origin + physics::Vec3 {0, 0, 40};
	const float down = 5.5f * 3.14159265f / 180.0f;
	const physics::Vec3 lowDir {0, -std::sin(down), -std::cos(down)};
	float ground = 0;
	uint32_t met = 1;
	CHECK(round.segmentHit(low, low + lowDir * 500.0f, garage.vehicle, ground, met) && met == 0 && ground * 500 < 38);
	CHECK(round.viewTarget(low, lowDir, 500, 1, 0, crew) == 7);
}

// The minimaps' spotted lists (Bf2MenuMapNode +0xa94): a radio spot lists
// the enemy for the spotter's whole team for 12 s (0x00791faa, +0xac8); a
// battlefield report only for the reporter's squad (the reporter alone
// without one) for its seconds, and only of kind 0 (0x00508590).
TEST(GameWorld_SpottedEnemiesOnTeamMinimaps)
{
	HostRange range;
	dice::hfe::game::GameWorld& round = *range.round;
	const int a = round.addPlayer("A", 1, false);
	const int b = round.addPlayer("B", 2, false);
	const int c = round.addPlayer("C", 1, false);
	CHECK(round.spawnSoldier(a) && round.spawnSoldier(b) && round.spawnSoldier(c));
	round.tick(1.0f / 30);
	const std::vector<int> enemy {b};
	CHECK(round.mapSpottedPlayers(a).empty() && round.mapSpottedPlayers(c).empty());
	// A report from A (no squad) reaches A only, for 3 s.
	round.reportBattlefieldObjects(a, {b});
	CHECK(round.mapSpottedPlayers(a) == enemy && round.mapSpottedPlayers(c).empty());
	CHECK(round.squadReportedPlayers(a) == enemy && round.squadReportedPlayers(c).empty());
	for (int i = 0; i < 4 * 30; ++i) {
		round.tick(1.0f / 30);
	}
	CHECK(round.mapSpottedPlayers(a).empty());
	CHECK(round.squadReportedPlayers(a).empty());
	// Kind 1 (a bot's firing report) marks no enemy on the minimap but reveals
	// his name tag; a teammate isn't listed.
	round.reportBattlefieldObjects(a, {b}, 3, 1);
	round.reportBattlefieldObjects(a, {c});
	CHECK(round.mapSpottedPlayers(a).empty());
	CHECK(round.squadReportedPlayers(a) == enemy && round.squadReportedPlayers(c).empty());
	// A radio spot: the whole team for 12 s, not the enemy's team.
	round.radioSpot(a, b);
	CHECK(round.mapSpottedPlayers(a) == enemy && round.mapSpottedPlayers(c) == enemy);
	CHECK(round.mapSpottedPlayers(b).empty() && round.mapSpottedVehicles(c).empty());
	// Its squad report (the spotter alone here) reveals the network marker
	// for A; the team's radio spot doesn't for C.
	CHECK(round.squadReportedPlayers(a) == enemy && round.squadReportedPlayers(c).empty());
	for (int i = 0; i < 11 * 30; ++i) {
		round.tick(1.0f / 30);
	}
	CHECK(round.mapSpottedPlayers(c) == enemy);
	for (int i = 0; i < 2 * 30; ++i) {
		round.tick(1.0f / 30);
	}
	CHECK(round.mapSpottedPlayers(c).empty());
}

// The spotted lists hold one entry per list and object (0x00790d60 adds
// one only when 0x007800f0 doesn't find it, so a radio spot again leaves
// the first's 12 s), are pruned as they end, and keep at most 64 (a port
// bound: the soonest ending gives way).
TEST(GameWorld_MapSpotsDeduplicatedPrunedAndBounded)
{
	HostRange range;
	dice::hfe::game::GameWorld& round = *range.round;
	const int a = round.addPlayer("A", 1, false);
	const int b = round.addPlayer("B", 2, false);
	const int c = round.addPlayer("C", 1, false);
	CHECK(round.spawnSoldier(a) && round.spawnSoldier(b) && round.spawnSoldier(c));
	round.tick(1.0f / 30);
	const std::vector<int> enemy {b};
	for (int i = 0; i < 500; ++i) {
		round.radioSpot(a, b);
	}
	// The team's entry and A's own battlefield report's.
	CHECK(round.mapSpotCount() == 2);
	for (int i = 0; i < 6 * 30; ++i) {
		round.tick(1.0f / 30);
	}
	round.radioSpot(a, b); // not extended
	for (int i = 0; i < int(6.5f * 30); ++i) {
		round.tick(1.0f / 30);
	}
	CHECK(round.mapSpottedPlayers(c).empty());
	for (int i = 0; i < 6 * 30; ++i) {
		round.tick(1.0f / 30);
	}
	CHECK(round.mapSpotCount() == 0); // pruned without a new spot
	// Own team or no such player: nothing.
	round.radioSpot(a, c);
	round.radioSpot(a, 12345);
	round.radioSpot(12345, b);
	CHECK(round.mapSpotCount() == 0 && round.mapSpottedPlayers(a).empty());

	// 10 reporters without a squad, each reporting 10 enemies: 100 lists'
	// entries, 64 kept, the latest reports among them.
	std::vector<int> reporters, enemies;
	for (int i = 0; i < 10; ++i) {
		reporters.push_back(round.addPlayer("R" + std::to_string(i), 1, false));
		enemies.push_back(round.addPlayer("E" + std::to_string(i), 2, false));
	}
	for (size_t i = 0; i < reporters.size(); ++i) {
		round.reportBattlefieldObjects(reporters[i], enemies, 3.0f + static_cast<float>(i));
		CHECK(round.mapSpotCount() <= 64);
	}
	CHECK(round.mapSpotCount() == 64);
	CHECK(round.mapSpottedPlayers(reporters.back()).size() == enemies.size());
	CHECK(round.mapSpottedPlayers(reporters.front()).empty());
}

// The local HUD's minimap reads those lists: a teammate's radio spot shows
// on the local player's map (LocalHudWorld::revealedPlayers, which the red
// radar markers draw), for his own team only.
TEST(LocalHud_TeammateSpotOnMinimap)
{
	HostRange range;
	dice::hfe::game::GameWorld& round = *range.round;
	CHECK(round.spawnPlayer(1) != nullptr);
	const int me = round.localPlayer();
	const int b = round.addPlayer("B", 2, true);
	const int c = round.addPlayer("C", 1, true);
	CHECK(me >= 0 && round.spawnSoldier(b) && round.spawnSoldier(c));
	round.tick(1.0f / 30);
	const dice::hfe::host::LocalHudWorld local(round, range.logic);
	CHECK(local.revealedPlayers(1).empty());
	round.radioSpot(c, b);
	CHECK(local.revealedPlayers(1) == std::vector<int> {b});
	CHECK(local.revealedPlayers(2).empty() && local.spottedVehicles().empty());
}

// A joined client's combat-area countdown (0x0044c7b0 on the client): the
// server's time outside comes in the player networkable's 0x800 part as
// whole seconds (0x00592410 / 0x599209: RemotePlayer::outsideSeconds), and
// the HUD shows the level's timer less it (RemoteHudWorld::
// combatAreaTimeLeft); back inside, nothing.
TEST(NetHost_JoinedCombatAreaCountdown)
{
	using namespace dice::hfe;
	HostRange range;
	game::GameWorld& round = *range.round;
	game::CombatAreas areas;
	areas.use = true;
	game::CombatArea far; // a box well away from both spawns
	far.minX = 500, far.minZ = 500, far.maxX = 600, far.maxZ = 600;
	areas.areas.push_back(far);
	round.setCombatAreas(&areas);
	host::HostSetup setup;
	setup.level = "Camp_Gibraltar";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, range.logic, range.templates, setup);
	CHECK(hosted.start());
	net::GameClient client;
	net::GameClientOptions options;
	options.playerName = "Outsider";
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));
	const auto step = [&] {
		client.update();
		hosted.tick();
		round.tick(1.0f / 30);
	};
	CHECK(pumpUntil(step, [&] { return client.world().gameState() == 1 && client.world().localPlayer() >= 0; }));
	const int me = client.world().localPlayer();
	CHECK(round.spawnSoldier(me));
	// The client's round has the level's areas too (the same .con).
	world::ObjectManager clientObjects;
	game::GameWorld clientRound(range.templates, clientObjects);
	clientRound.setCombatAreas(&areas);
	std::map<uint16_t, uint32_t> ghostObjects;
	host::RemoteHudWorld hud(client.world(), clientRound, ghostObjects);
	CHECK(hud.combatAreaTimeLeft() < 0);
	CHECK(pumpUntil(step, [&] {
		const net::RemotePlayer* p = client.world().player(me);
		return p && p->alive && p->outsideSeconds >= 2;
	}, 8000));
	const net::RemotePlayer* p = client.world().player(me);
	CHECK(p && hud.combatAreaTimeLeft() == areas.timeAllowedOutside - static_cast<float>(p->outsideSeconds));
	CHECK(hud.combatAreaTimeLeft() > 0 && hud.combatAreaTimeLeft() <= 13);
	// Inside again: the time goes back to 0 and the countdown with it.
	areas.areas[0].minX = areas.areas[0].minZ = -1000;
	CHECK(pumpUntil(step, [&] {
		const net::RemotePlayer* q = client.world().player(me);
		return q && q->outsideSeconds == 0;
	}, 8000));
	CHECK(hud.combatAreaTimeLeft() < 0);
	client.disconnect();
}

// A joined client's ability bar (0x007c3af0 runs on the client too): the
// gift flags of our own state, which the host now sends (0x00594cc0:
// +0x16a, +0x168, +0x169, set by the heal 0x004bc410), the kit's battery
// from the control record (mode 3's 0x40000) as the prediction keeps it,
// filled between records by the kit's abilityRestoreRate (0x0058d350),
// and the targets of the client's own scan of the medic hub in hand
// (0x005d8740): our wounded soldier, his networked health.
TEST(NetHost_JoinedAbilityBar)
{
	using namespace dice::hfe;
	HostRange range;
	game::GameWorld& round = *range.round;
	range.templates.registerType(4, "GenericFireArm");
	range.templates.registerType(6, "Kit");
	world::ObjectTemplate* rifle = range.templates.create("GenericFireArm", "test_rifle");
	rifle->settings()["itemIndex"] = "3";
	world::ObjectTemplate* hub = range.templates.create("GenericFireArm", "test_hub_medic");
	hub->settings()["itemIndex"] = "4";
	hub->settings()["ammo.replenishingType"] = "RTHeal";
	hub->settings()["ammo.abilityRadius"] = "4";
	hub->settings()["ammo.abilityStrength"] = "1";
	world::ObjectTemplate* kit = range.templates.create("Kit", "test_medic_kit");
	kit->components().push_back("Ability");
	kit->settings()["ability.hasHealingAbility"] = "1";
	kit->settings()["abilityRestoreRate"] = "0.02";
	kit->settings()["networkableInfo"] = "KitInfo"; // a ghost of its own (HandlePickup names it)
	kit->children().push_back({"test_rifle", {}, {}});
	kit->children().push_back({"test_hub_medic", {}, {}});
	host::HostSetup setup;
	setup.level = "Range";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, range.logic, range.templates, setup);
	CHECK(hosted.start());
	net::GameClient client;
	client.world().setGhostTemplates([&range](uint32_t id) {
		const world::ObjectTemplate* t = range.templates.findById(id);
		return t ? net::ghostTemplateFrom(range.templates, *t) : net::GhostTemplateNode {};
	});
	host::SoldierPrediction prediction(round);
	client.onMoveSent = [&](const net::PlayerMove& move) { prediction.step(move); };
	client.sendOnTicks = true;
	net::GameClientOptions options;
	options.playerName = "Medic";
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));
	game::SoldierInput input;
	uint32_t records = 0;
	const auto step = [&] {
		client.setInput(net::playerInputFrom(input));
		client.update();
		const net::RemoteWorld& world = client.world();
		if (world.controlRecords() != records && world.controlState() && !world.controlState()->groups.empty()
			&& world.controlState()->groups.front().kind == net::NetworkableKind::Soldier) {
			records = world.controlRecords();
			const net::ControlObjectRecord& record = world.controlObject();
			if (!prediction.active()) {
				prediction.start(range.templates.find("us_light_soldier"), record.lastMove,
					world.controlState()->groups.front(), record.position);
			} else {
				prediction.reconcile(record.lastMove, world.controlState()->groups.front(), record.position);
			}
		}
		client.simulatedTick();
		hosted.tick();
		round.tick(1.0f / 30);
	};
	CHECK(pumpUntil(step, [&] { return client.world().gameState() == 1 && client.world().localPlayer() >= 0; }, 6000));
	const int me = client.world().localPlayer();
	round.setKit(me, "test_medic_kit", "us_light_soldier");
	CHECK(round.spawnSoldier(me));
	game::GameWorld::PlayerInfo mine;
	CHECK(round.playerInfo(me, mine));
	round.setHitPoints(mine.soldier, 40);
	round.setBattery(me, 0.5f);
	// The client's view: the host's own objects stand in for its ghosts.
	std::map<uint16_t, uint32_t> ghostObjects;
	host::RemoteHudWorld hud(client.world(), round, ghostObjects);
	hud.ownBattery = [&prediction](float& battery) {
		battery = prediction.battery();
		return prediction.active();
	};
	prediction.setBatteryRate(0.02f);
	CHECK(pumpUntil(step, [&] {
		const net::RemotePlayer* p = client.world().player(me);
		return p && p->alive && p->soldierGhost && p->kitGhost && prediction.active();
	}, 15000));
	ghostObjects[client.world().player(me)->soldierGhost] = mine.soldier;
	ghostObjects[client.world().player(me)->kitGhost] = mine.kit;
	game::GameWorld::AbilityBarInfo bar;
	CHECK(hud.abilityBar(bar) && bar.alive && bar.kitAbility && bar.kitHealing && !bar.healFlag);
	CHECK(bar.replenishingType == 3); // the rifle in hand
	// The hub in hand: the host heals our soldier and stamps the gift; the
	// client scans the same soldier.
	input.selectItem = 4;
	for (int i = 0; i < 3; ++i) {
		step();
	}
	input.selectItem = 0;
	CHECK(pumpUntil(step, [&] {
		hud.stepAbility(1.0f / 30, false);
		const net::ControlState* state = client.world().controlState();
		return state && state->hasOwn && state->own.flag168 && hud.heldWeapon().weapon == hub;
	}, 6000));
	CHECK(hud.abilityBar(bar) && bar.healFlag && !bar.repairFlag && !bar.ammoFlag);
	CHECK(bar.sinceHeal < 0); // no ticks come: the vehicle branch stays off
	{
		// A block without a record after it (a retail server's, when none of
		// our moves came; T5): the last block's state is gone, the record's
		// kept (RemoteWorld::lastRecordState) for a frame that took both.
		net::GhostBlock none;
		none.present = true;
		none.tick = client.world().serverTick();
		net::RemoteWorld copy = client.world();
		copy.apply(none);
		CHECK(!copy.controlState() && copy.lastRecordState() && copy.lastRecordState()->hasOwn
			&& copy.lastRecordState()->own.flag168 && !copy.controlInLastBlock());
		// The HUD keeps its bars through it (they blinked off with each such block).
		game::GameWorld::AbilityBarInfo kept;
		client.world().apply(none);
		CHECK(!client.world().controlInLastBlock() && hud.abilityBar(kept) && kept.healFlag);
	}
	CHECK(bar.replenishingType == 0 && bar.active && bar.targets.size() == 1);
	const float health = round.hitPoints(mine.soldier) / 100.0f;
	std::fprintf(stderr, "  joined bar: target %.3f (host %.3f), battery %.3f (host %.3f)\n",
		bar.targets.empty() ? -1.0f : bar.targets[0], health, bar.battery, [&] {
			game::GameWorld::PlayerInfo now;
			return round.playerInfo(me, now) ? now.battery : -1.0f;
		}());
	CHECK(!bar.targets.empty() && bar.targets[0] > 0.4f && bar.targets[0] < 1.0f && std::fabs(bar.targets[0] - health) < 0.05f);
	// The battery: the record's (7 bits), the restore rate on top since.
	game::GameWorld::PlayerInfo now;
	CHECK(round.playerInfo(me, now) && now.battery >= 0 && std::fabs(bar.battery - now.battery) < 0.03f);
	CHECK(prediction.battery() == bar.battery);
	// The hub put away: no tool, no targets; the flag stays (the player's
	// constructor alone clears it).
	input.selectItem = 3;
	for (int i = 0; i < 3; ++i) {
		step();
	}
	input.selectItem = 0;
	CHECK(pumpUntil(step, [&] {
		hud.stepAbility(1.0f / 30, false);
		return hud.heldWeapon().weapon == rifle;
	}, 6000));
	CHECK(hud.abilityBar(bar) && bar.healFlag && bar.replenishingType == 3 && bar.targets.empty() && !bar.active);
	client.disconnect();
}

// What Radio.sendSpottedMessage says (0x007c8160 -> slot 0xd0, 0x0042e9d0):
// the spotted object's radio.spottedMessage (a soldier's kit's, quotes
// off), "spotted" without one or with nothing spotted; a joined client's
// own pick of the crosshair's enemy agrees with the server's.
TEST(GameWorld_SpottedMessageVoice)
{
	using namespace dice::hfe;
	HostRange range;
	game::GameWorld& round = *range.round;
	const int a = round.addPlayer("A", 1, false);
	const int b = round.addPlayer("B", 2, false);
	CHECK(round.spawnSoldier(a) && round.spawnSoldier(b));
	round.tick(1.0f / 30);
	game::GameWorld::PlayerInfo me, enemy;
	round.playerInfo(a, me);
	round.playerInfo(b, enemy);
	const float yaw = me.yaw * 3.14159265f / 180.0f;
	const physics::Vec3 ahead {std::sin(yaw), 0, std::cos(yaw)};
	round.setSoldierPosition(enemy.soldier, me.position + ahead * 30.0f);
	round.tick(1.0f / 30);
	round.playerInfo(a, me);
	const host::LocalHudWorld local(round, range.logic);
	CHECK(menu::spotChoice(local, round, -1).voice == "spotted" && menu::spotChoice(local, round, -1).player == -1);
	menu::SpotChoice choice = menu::spotChoice(local, round, round.crosshairTarget(a));
	CHECK(choice.player == b && choice.object == enemy.soldier && choice.voice == "spotted");
	// The kit's Radio component names it.
	world::ObjectTemplate* soldier = range.templates.find("pac_light_soldier");
	CHECK(soldier != nullptr);
	soldier->settings()["Radio.spottedMessage"] = "\"sniper_spotted\"";
	CHECK(menu::spottedMessage(soldier) == "sniper_spotted");
	range.templates.find("us_light_soldier")->settings()["Radio.spottedMessage"] = "sniper_spotted";
	CHECK(menu::spotChoice(local, round, b).voice == "sniper_spotted");
	// The client-side pick: the same enemy along the same view.
	const float eye[3] = {me.position.x, me.position.y + 1.6f, me.position.z};
	const float pitch = me.aimPitch * 3.14159265f / 180.0f;
	const float dir[3] = {std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
	CHECK(menu::crosshairEnemy(local, round, a, eye, dir) == b);
	CHECK(menu::crosshairEnemy(local, round, a, eye, dir, 10) == -1);
	// Commander picking looks down over the selected map point, independently of the soldier's aim.
	round.playerInfo(b, enemy);
	const float sky[3] = {enemy.position.x, enemy.position.y + 260, enemy.position.z};
	const float down[3] = {0, -1, 0};
	CHECK(menu::crosshairEnemy(local, round, a, sky, down, 360, 1) == b);
	const float empty[3] = {enemy.position.x + 20, enemy.position.y + 260, enemy.position.z};
	CHECK(menu::crosshairEnemy(local, round, a, empty, down, 360, 1) == -1);
}

// NetworkableInfo.* (Objects/Common/Networkables.con): c_NIGhostAlways is
// -1, base priorities at most 255, unique and forced ids listed.
TEST(NetHost_NetworkableInfoMethods)
{
	using namespace dice::hfe;
	Console console;
	host::registerNetworkableInfoConsoleMethods(console);
	std::string out;
	for (const char* line : {"NetworkableInfo.createNewInfo TestAlwaysInfo", "NetworkableInfo.setBasePriority c_NIGhostAlways",
			 "NetworkableInfo.setPredictionMode PMLinear", "NetworkableInfo.createNewInfo TestHighInfo",
			 "NetworkableInfo.setBasePriority 300", "NetworkableInfo.setIsUnique 1"}) {
		console.execute(line, out);
	}
	const net::NetworkableInfoTable& t = net::networkableInfos();
	CHECK(t.basePriority("testalwaysinfo") == -1 && t.infos.at("testalwaysinfo").predictionMode == 1);
	CHECK(t.basePriority("TestHighInfo") == 255 && t.basePriority("NoSuchInfo") == 1);
	CHECK(std::find(t.unique.begin(), t.unique.end(), "TestHighInfo") != t.unique.end());
	console.execute("NetworkableInfo.setIsUnique 0", out);
	CHECK(std::find(t.unique.begin(), t.unique.end(), "TestHighInfo") == t.unique.end());
}

namespace {

// A tiny mod for the content check: two archive lists, the two .con files
// the lists' digest takes, three archives (one over ten 16 KB blocks), a
// level with its two archives, and the .md5 files generate_md5.py would
// write for them.
void writeFile(const std::filesystem::path& path, const std::string& data)
{
	std::filesystem::create_directories(path.parent_path());
	std::ofstream(path, std::ios::binary) << data;
}

std::string noise(size_t size, uint32_t seed)
{
	std::string out(size, '\0');
	for (char& c : out) {
		seed = seed * 1103515245u + 12345u;
		c = static_cast<char>(seed >> 16);
	}
	return out;
}

void writeContentMod(const std::filesystem::path& root)
{
	const std::filesystem::path mod = root / "mods" / "bf2142";
	writeFile(mod / "ClientArchives.con", "fileManager.mountArchive Common_client.zip Common\n"
										  "fileManager.mountArchive Objects/Weapons_client.zip Objects\\Weapons\n");
	writeFile(mod / "ServerArchives.con", "fileManager.mountArchive Common_server.zip Common\n");
	writeFile(mod / "Init.con", "run GameLogicInit.con\n");
	writeFile(mod / "GameLogicInit.con", "gameLogic.setTeamName 1 \"EU\"\n");
	writeFile(mod / "Common_client.zip", noise(300000, 1));
	writeFile(mod / "Objects" / "Weapons_client.zip", noise(40000, 2));
	writeFile(mod / "Common_server.zip", noise(5000, 3));
	writeFile(mod / "Levels" / "Test_Level" / "client.zip", noise(70000, 4));
	writeFile(mod / "Levels" / "Test_Level" / "server.zip", noise(20000, 5));
	std::string common, level;
	for (const std::string& line : net::stripedFingerprints(root.string(), net::commonArchives(mod.string()))) {
		common += line + "\n";
	}
	for (const std::string& line :
		net::stripedFingerprints(root.string(), net::levelArchives("levels/Test_Level/"))) {
		level += "test_level " + line + "\n";
	}
	writeFile(mod / "std_archive.md5", common);
	writeFile(mod / "Levels" / "Test_Level" / "archive.md5", level);
}

} // namespace

// The pure-server check end to end (0x004aec40, 0x005123f0, 0x004af710):
// a client with the server's content plays; one whose archive differs by
// a byte, and one that sends no fingerprint, are kicked with 0x1b.
TEST(NetHost_PureServerContentCheck)
{
	namespace fs = std::filesystem;
	const fs::path base = fs::temp_directory_path() / ("bf2142_content_" + std::to_string(std::rand()));
	const fs::path good = base / "good", modified = base / "modified";
	writeContentMod(good);
	writeContentMod(modified);
	// The fingerprints aren't regenerated for the copy: its archive changed after.
	{
		std::fstream f(modified / "mods" / "bf2142" / "Common_client.zip", std::ios::in | std::ios::out | std::ios::binary);
		f.seekp(0);
		f.put('X');
	}
	net::ContentChecker checker;
	CHECK(checker.loadCommon(good.string()) && checker.pure());
	CHECK(checker.loadLevel(good.string(), "levels/Test_Level/") && checker.hasLevel());
	for (int ordinal : {0, 3, 9}) {
		CHECK(checker.matches(ordinal, net::computeContentDigests(good.string(), "mods/bf2142", "levels/Test_Level/", ordinal)));
	}
	// The byte is in the first block: only the ordinal reading block 0 sees it.
	CHECK(!checker.matches(0, net::computeContentDigests(modified.string(), "mods/bf2142", "levels/Test_Level/", 0)));
	CHECK(checker.matches(1, net::computeContentDigests(modified.string(), "mods/bf2142", "levels/Test_Level/", 1)));
	// The event round-trips its three digests.
	net::ContentDigests digests = net::computeContentDigests(good.string(), "mods/bf2142", "levels/Test_Level/", 4);
	dice::hfe::net::BitWriter out;
	CHECK(net::writeGameEvent(out, net::makeContentCheck(digests)));
	dice::hfe::net::BitReader in(out.data().data(), out.data().size());
	net::GameEvent read;
	net::ContentDigests back;
	CHECK(net::readGameEvent(in, read) && net::parseContentCheck(read, back));
	CHECK(back.lists == digests.lists && back.common == digests.common && back.level == digests.level);

	dice::hfe::world::ObjectTemplateManager templates;
	dice::hfe::world::ObjectManager objects;
	dice::hfe::game::GameWorld round(templates, objects);
	dice::hfe::game::GameLogic logic;
	round.startRound();
	logic.startRound();
	host::HostSetup setup;
	setup.level = "Test_Level";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	setup.contentRoot = good.string();
	host::HostedGame hosted(round, logic, templates, setup);
	std::vector<std::string> log;
	hosted.onLog = [&log](const std::string& line) { log.push_back(line); };
	CHECK(hosted.start());

	const auto join = [&](const fs::path& root, bool& kicked, uint32_t& reason) {
		net::GameClient client;
		net::GameClientOptions options;
		options.playerName = "Joiner";
		options.contentRoot = root.string();
		CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));
		const auto step = [&] {
			client.update();
			hosted.tick();
			round.tick(1.0f / 30);
		};
		pumpUntil(step, [&] {
			return client.state() == net::GameClient::State::Disconnected || client.world().roundStarted();
		});
		kicked = client.state() == net::GameClient::State::Disconnected;
		reason = client.disconnectReason();
		CHECK(client.world().settings().contentCheck);
		client.disconnect();
		pumpUntil(step, [&] { return hosted.clientCount() == 0; });
	};
	bool kicked = true;
	uint32_t reason = 0;
	join(good, kicked, reason);
	CHECK(!kicked);
	// The modified client: its archive differs in every block, so at any
	// ordinal the round drew.
	writeFile(modified / "mods" / "bf2142" / "Common_client.zip", noise(300000, 99));
	join(modified, kicked, reason);
	CHECK(kicked && reason == net::kKickModifiedContent);
	CHECK(std::any_of(log.begin(), log.end(), [](const std::string& l) { return l.find("for using modified data") != std::string::npos; }));
	join(fs::path(), kicked, reason); // no fingerprint at all
	CHECK(kicked && reason == net::kKickModifiedContent);
	std::error_code error;
	fs::remove_all(base, error);
}

// The striped fingerprints of the shipped content are the shipped
// std_archive.md5 and a level's archive.md5 (needs $BF2142_GAME_DIR).
TEST(Net_ContentFingerprintsMatchShippedMd5)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	net::ContentChecker checker;
	CHECK(checker.loadCommon(gameDir) && checker.loadLevel(gameDir, "levels/Suez_Canal/"));
	for (int ordinal : {0, 7}) {
		CHECK(checker.matches(ordinal, net::computeContentDigests(gameDir, "mods/bf2142", "levels/Suez_Canal/", ordinal)));
	}
}

// The strict diagnostics on a loopback session (NetDiagnostics.h): every
// datagram both ways logged and walked, every ghost state checked against
// its length with the client's layouts; our own host must give no problem.
// The session's capture then plays back offline into a fresh client, which
// ends with the same world and, again, no problem.
TEST(NetHost_StrictDiagnosticsAndCaptureReplay)
{
	HostRange range;
	dice::hfe::game::GameWorld& round = *range.round;
	host::HostSetup setup;
	setup.level = "Range";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, range.logic, range.templates, setup);
	CHECK(hosted.start());
	const int bot = round.addPlayer("Bot1", 2, true);
	CHECK(round.spawnSoldier(bot));

	const auto layouts = [&range](uint32_t id) {
		const dice::hfe::world::ObjectTemplate* t = range.templates.findById(id);
		return t ? net::ghostTemplateFrom(range.templates, *t) : net::GhostTemplateNode {};
	};
	const auto names = [&range](uint32_t id) {
		const dice::hfe::world::ObjectTemplate* t = range.templates.findById(id);
		return t ? t->name() : std::string();
	};
	const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("bf2142-netcap-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
	std::filesystem::create_directories(dir);
	const std::string capture = (dir / "session.bf2142cap").string();

	size_t received = 0;
	{
		net::NetDiagnostics diagnostics;
		CHECK(diagnostics.openLog((dir / "session.log").string()));
		diagnostics.captureTo(capture);
		net::GameClient client;
		client.setDiagnostics(&diagnostics);
		client.world().setGhostTemplates(layouts);
		client.world().setTemplateResolver(names);
		net::GameClientOptions options;
		options.playerName = "Joiner";
		CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));
		int frame = 0;
		const auto step = [&] {
			++frame;
			dice::hfe::game::SoldierInput walk;
			walk.throttle = 1;
			walk.turn = (frame / 30) % 2 ? 3.0f : 0.0f;
			client.setInput(net::playerInputFrom(walk));
			client.update();
			hosted.tick();
			round.tick(1.0f / 30);
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		};
		CHECK(pumpUntil(step, [&] { return client.world().gameState() == 1 && client.world().localPlayer() >= 0; }, 6000));
		client.selectSpawnGroup(-1);
		CHECK(pumpUntil(step, [&] { return client.world().controlStates() > 20; }, 6000));
		client.say("strict");
		for (int i = 0; i < 30; ++i) {
			step();
		}
		received = client.world().controlStates();
		for (const std::string& p : diagnostics.problemList()) {
			std::printf("  %s\n", p.c_str());
		}
		std::printf("  %zu datagrams, %zu problems; %zu control states\n", diagnostics.datagrams(), diagnostics.problems(),
			received);
		CHECK(diagnostics.datagrams() > 40 && diagnostics.problems() == 0);
		client.disconnect();
		CHECK(diagnostics.saveCapture());
	}
	std::vector<net::CaptureRecord> records;
	CHECK(net::readCapture(capture, records) && records.size() > 40);
	CHECK(std::count_if(records.begin(), records.end(), [](const net::CaptureRecord& r) { return r.outgoing; }) > 10);

	// The capture into a fresh client, offline (nothing reaches the host).
	net::NetDiagnostics replayed;
	net::GameClient again;
	again.setDiagnostics(&replayed);
	again.world().setGhostTemplates(layouts);
	again.world().setTemplateResolver(names);
	again.playCapture(records, false);
	size_t updates = 0;
	while (again.update() && ++updates < 100000) {
	}
	CHECK(replayed.problems() == 0 && replayed.datagrams() > 40);
	CHECK(again.world().controlStates() == received);
	CHECK(again.world().localPlayer() >= 0 && again.world().roundStarted());
	if (!std::getenv("BF2142_KEEP_NETCAP")) {
		std::filesystem::remove_all(dir);
	}
}

// LoadComplete after the level has loaded (0x004b5eb0 case 2), and the
// loading keep-alive (the exe's NetClientThread): while the game "loads"
// without calling update(), pings are answered and the rest waits; then
// LoadComplete goes and the join goes on.
TEST(NetHost_LoadCompleteAfterLoadAndKeepAlive)
{
	HostRange range;
	host::HostSetup setup;
	setup.level = "Range";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(*range.round, range.logic, range.templates, setup);
	CHECK(hosted.start());
	net::GameClient client;
	client.answerLoadAfterLevel = true;
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), {}));
	const auto host = [&] {
		hosted.tick();
		range.round->tick(1.0f / 30);
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	};
	CHECK(pumpUntil([&] { client.update(); host(); }, [&] { return client.world().hasLevel(); }));
	client.loadingLevel();
	for (int i = 0; i < 100; ++i) { // a second of "loading"
		host();
	}
	CHECK(hosted.clientCount() == 1 && client.world().localPlayer() < 0);
	client.levelLoaded();
	CHECK(pumpUntil([&] { client.update(); host(); },
		[&] { return client.world().localPlayer() >= 0 && client.world().roundStarted(); }, 6000));
	CHECK(client.state() == net::GameClient::State::Connected);
}

// Joining as a spectator (the menu's SPECTATOR, Logic.readyToPlay(true)):
// JoinAsSpectator (0x47) kind 8 goes up; a server that isn't ranked and
// has sv.allowSpectators (0x005142a0) marks the player and sends the event
// on to every client (0x00514260); later joiners have it in CreatePlayer
// (0x0050a7c0's +0x40). The spectator's camera changes (kind 6 with the
// player followed) set its camera on the server. Without
// sv.allowSpectators nothing changes.
TEST(NetHost_JoinAsSpectator)
{
	dice::hfe::world::ObjectTemplateManager templates;
	dice::hfe::world::ObjectManager objects;
	dice::hfe::game::GameWorld round(templates, objects);
	dice::hfe::game::GameLogic logic;
	round.startRound();
	logic.startRound();
	net::ServerSettings sv;
	host::HostSetup setup;
	setup.level = "Camp_Gibraltar";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	setup.settings = &sv;
	host::HostedGame hosted(round, logic, templates, setup);
	CHECK(hosted.start());
	const int bot = round.addPlayer("Bot1", 1, true);
	net::GameClient client;
	net::GameClientOptions options;
	options.playerName = "Watcher";
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));
	const auto step = [&] {
		client.update();
		hosted.tick();
		round.tick(1.0f / 30);
	};
	CHECK(pumpUntil(step, [&] { return client.world().gameState() == 1 && client.world().localPlayer() >= 0; }));
	const int me = client.world().localPlayer();
	dice::hfe::game::GameWorld::PlayerInfo info;
	// Refused: sv.allowSpectators is off by default.
	client.joinAsSpectator();
	for (int i = 0; i < 40; ++i) {
		step();
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}
	CHECK(round.playerInfo(me, info) && !info.spectator);
	CHECK(client.world().player(me) && !client.world().player(me)->spectator);
	// Allowed (and not ranked).
	sv.allowSpectators = true;
	client.joinAsSpectator();
	CHECK(pumpUntil(step, [&] { return client.world().player(me) && client.world().player(me)->spectator; }));
	CHECK(round.playerInfo(me, info) && info.spectator && !info.alive);
	// The camera: following the bot (FreeCam.togglePlayer's kind 6).
	client.spectatorCamera(net::JoinAsSpectatorInfo::kCameraFollow, bot);
	int mode = 0, follow = -1;
	CHECK(pumpUntil(step, [&] { return hosted.spectatorCamera(me, mode, follow) && mode == 6; }));
	CHECK(mode == 6 && follow == bot);
	CHECK(round.playerInfo(me, info) && info.spectator); // not a join: the flag stays
	// A second client hears of the spectator in its CreatePlayer.
	net::GameClient second;
	options.playerName = "Later";
	CHECK(second.connect("127.0.0.1", hosted.gamePort(), options));
	const auto both = [&] {
		client.update();
		second.update();
		hosted.tick();
		round.tick(1.0f / 30);
	};
	CHECK(pumpUntil(both, [&] {
		const net::RemotePlayer* p = second.world().player(me);
		return second.world().localPlayer() >= 0 && p && p->spectator;
	}));
	const net::RemotePlayer* other = second.world().player(bot);
	CHECK(other && !other->spectator);
	// A ranked server refuses (0x00430a00).
	sv.ranked = true;
	second.joinAsSpectator();
	for (int i = 0; i < 40; ++i) {
		both();
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}
	CHECK(round.playerInfo(second.world().localPlayer(), info) && !info.spectator);
	// The wire: 8 + 1 + 8 + 8 bits after the type.
	net::JoinAsSpectatorInfo j;
	j.player = 5;
	j.follow = -1;
	const net::GameEvent e = net::makeJoinAsSpectator(j);
	net::BitWriter w;
	CHECK(net::writeGameEvent(w, e));
	net::BitReader r(w.data().data(), w.data().size());
	r.limit(w.bits());
	net::GameEvent back;
	CHECK(net::readGameEvent(r, back));
	net::JoinAsSpectatorInfo parsed;
	CHECK(net::parseJoinAsSpectator(back, parsed) && parsed.player == 5 && parsed.spectator && parsed.follow == -1
		&& parsed.kind == 8);
	second.disconnect();
	client.disconnect();
}

// A sticky round stuck on the server (StickyCollisionComp 0x005e81a0)
// reaches the clients as the StickyProjectile event (0x20: built
// 0x0050f850, written 0x0050f460, read 0x0050f720): its ghost, no parent
// (the ground), the thrower and its world matrix, up along the ground;
// the event's fields survive the wire in the exe's order, a parent's two
// bytes only with a parent.
TEST(NetHost_StickyProjectileEvent)
{
	// The event alone: with a parent and without.
	net::StickyProjectileInfo info;
	info.projectile = 41;
	info.target = 7;
	info.part = 0;
	info.bundle = 2;
	info.player = 3;
	info.rows = {net::Vec3f {1, 0, 0}, net::Vec3f {0, 1, 0}, net::Vec3f {0, 0, 1}, net::Vec3f {0.5f, 1.25f, -2}};
	net::GameEvent e = net::makeStickyProjectile(info);
	CHECK(e.values.size() == 17 && e.u(4) == 3); // 16, 16, 8, 8, 8, then the floats
	CHECK(e.f(5) == 0 && e.f(7) == 1);              // +0x2c first: the third row
	net::StickyProjectileInfo back;
	CHECK(net::parseStickyProjectile(e, back) && back.projectile == 41 && back.target == 7 && back.bundle == 2
		&& back.player == 3 && back.rows[3].y == 1.25f && back.rows[2].z == 1 && back.rows[0].x == 1);
	info.target = 0;
	info.player = -1;
	e = net::makeStickyProjectile(info);
	CHECK(e.values.size() == 15 && e.u(2) == 0xff);
	CHECK(net::parseStickyProjectile(e, back) && back.target == 0 && back.player == -1 && back.rows[3].z == -2);

	HostRange range;
	dice::hfe::game::GameWorld& round = *range.round;
	range.templates.registerType(4, "GenericFireArm");
	range.templates.registerType(5, "GenericProjectile");
	range.templates.registerType(6, "Kit");
	dice::hfe::world::ObjectTemplate* launcher = range.templates.create("GenericFireArm", "test_c4_thrower");
	launcher->settings()["projectileTemplate"] = "test_c4";
	launcher->settings()["velocity"] = "6";
	launcher->settings()["itemIndex"] = "3";
	launcher->settings()["fire.roundsPerMinute"] = "60";
	launcher->settings()["ammo.magSize"] = "4";
	dice::hfe::world::ObjectTemplate* c4 = range.templates.create("GenericProjectile", "test_c4");
	c4->settings()["networkableInfo"] = "BasicInfo";
	c4->settings()["timeToLive"] = "60";
	c4->settings()["collision.bouncing"] = "1";
	c4->components().push_back("StickyCollisionComp");
	dice::hfe::world::ObjectTemplate* kit = range.templates.create("Kit", "test_c4_kit");
	kit->children().push_back({"test_c4_thrower", {}, {}});
	host::HostSetup setup;
	setup.level = "Range";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, range.logic, range.templates, setup);
	CHECK(hosted.start());
	const int bot = round.addPlayer("Bot1", 2, true);
	round.setKit(bot, "test_c4_kit", "us_light_soldier");
	CHECK(round.spawnSoldier(bot));
	net::GameClient a;
	a.world().setGhostTemplates([&range](uint32_t id) {
		const dice::hfe::world::ObjectTemplate* t = range.templates.findById(id);
		return t ? net::ghostTemplateFrom(range.templates, *t) : net::GhostTemplateNode {};
	});
	net::GameClientOptions options;
	options.playerName = "Alpha";
	CHECK(a.connect("127.0.0.1", hosted.gamePort(), options));
	dice::hfe::game::SoldierInput botInput;
	const auto step = [&] {
		a.update();
		round.setInput(bot, botInput);
		hosted.tick();
		round.tick(1.0f / 30);
	};
	CHECK(pumpUntil(step, [&] { return a.world().gameState() == 1 && a.world().localPlayer() >= 0; }, 6000));
	CHECK(pumpUntil(step, [&] { return a.world().player(bot) && a.world().player(bot)->soldierGhost != 0; }));
	botInput.fire = true;
	const auto c4Ghost = [&]() -> uint16_t {
		for (const net::RemoteObject& o : a.world().objectList()) {
			if (o.templateId == c4->id()) {
				return o.ghost;
			}
		}
		return 0;
	};
	CHECK(pumpUntil(step, [&] { return c4Ghost() != 0; }));
	botInput.fire = false;
	// It lands and sticks: the event comes.
	CHECK(pumpUntil(step, [&] { return a.world().stuckProjectile(c4Ghost()) != nullptr; }, 3000));
	const net::StickyProjectileInfo* stuck = a.world().stuckProjectile(c4Ghost());
	const dice::hfe::game::Projectile* served = nullptr;
	for (const dice::hfe::game::Projectile& p : round.projectiles()) {
		if (p.alive && p.stuck) {
			served = &p;
		}
	}
	CHECK(served && stuck->target == 0 && stuck->player == bot);
	CHECK(std::fabs(stuck->rows[3].x - served->position.x) < 1e-3f && std::fabs(stuck->rows[3].y - served->position.y) < 1e-3f
		&& std::fabs(stuck->rows[3].z - served->position.z) < 1e-3f);
	CHECK(std::fabs(stuck->rows[1].x - served->stuckNormal.x) < 1e-4f && std::fabs(stuck->rows[1].y - served->stuckNormal.y) < 1e-4f);
	// The rows are a rotation: unit and square to each other.
	const auto dot = [](const net::Vec3f& u, const net::Vec3f& v) { return u.x * v.x + u.y * v.y + u.z * v.z; };
	CHECK(std::fabs(dot(stuck->rows[0], stuck->rows[0]) - 1) < 1e-3f && std::fabs(dot(stuck->rows[0], stuck->rows[1])) < 1e-3f
		&& std::fabs(dot(stuck->rows[1], stuck->rows[2])) < 1e-3f);
}

// The squad report's reading by its recipients (0x005088f0): the longest
// networkableHudRevealTime, and a cloak report (kind 2) only as kind 1 to
// a squad with a networkableHudShowCloaked reader.
TEST(Host_BattlefieldReportReading)
{
	int kind = 0, seconds = 3;
	CHECK(host::battlefieldReportFor({{3, false}, {6, false}}, kind, seconds));
	CHECK(kind == 0 && seconds == 6);
	kind = 2;
	seconds = 3;
	CHECK(!host::battlefieldReportFor({{3, false}, {3, false}}, kind, seconds));
	kind = 2;
	CHECK(host::battlefieldReportFor({{3, false}, {3, true}}, kind, seconds));
	CHECK(kind == 1);
	kind = 0;
	seconds = 10; // a drone's pulse keeps its own when longer
	CHECK(host::battlefieldReportFor({{6, true}}, kind, seconds));
	CHECK(kind == 0 && seconds == 10);
}

// A joined client's seat guns (RemoteGuns.h): the others' players' fire
// states (0x00590e10 -> 0x004cc7a0) fire the seat's active weapon of each
// group at its rate of fire; each round is its Fire sound and the fire's
// event 0 to the weapon's children (FireComp 0x005f31d0: the muzzle
// bundles, the GroundEffectBundles), on the vehicle's object.
TEST(Host_RemoteSeatGunsFireFromTheFireState)
{
	namespace world = dice::hfe::world;
	namespace game = dice::hfe::game;
	namespace client = dice::hfe::client;
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	world::ObjectTemplate* tank = templates.create("PlayerControlObject", "tank");
	tank->settings()["seatInformation"] = "tank 0/1/0 0/0/0";
	tank->children().push_back({"tank_gun", {0, 2, 1}, {}});
	tank->children().push_back({"tank_coax", {0.5f, 2, 1}, {}});
	world::ObjectTemplate* gun = templates.create("GenericFireArm", "tank_gun");
	gun->settings()["fire.roundsPerMinute"] = "60";
	gun->settings()["fire.addFireRate.list"] = "0";
	gun->settings()["ammo.magSize"] = "1";
	gun->settings()["ammo.reloadTime"] = "3";
	gun->settings()["ammo.autoReload"] = "1";
	world::ObjectTemplate* coax = templates.create("GenericFireArm", "tank_coax");
	coax->settings()["fire.fireInput"] = "PIAltFire";
	coax->settings()["fire.roundsPerMinute"] = "600";
	coax->settings()["fire.addFireRate.list"] = "2";
	coax->settings()["ammo.magSize"] = "100";
	const uint32_t id = objects.create(tank, {10, 0, 10})->id();
	game::GameWorld round(templates, objects);
	const auto seats = round.vehicleSeats(id);
	CHECK(seats.size() == 1);
	if (seats.size() != 1) {
		return;
	}
	const game::GameWorld::SeatWeapon* main = client::RemoteSeatGuns::groupWeapon(seats[0], 0, -1);
	const game::GameWorld::SeatWeapon* alt = client::RemoteSeatGuns::groupWeapon(seats[0], 1, 0);
	CHECK(main && main->weapon == "tank_gun" && alt && alt->weapon == "tank_coax");
	CHECK(!client::RemoteSeatGuns::groupWeapon(seats[0], 1, 1) && !client::RemoteSeatGuns::groupWeapon(seats[0], 2, -1));

	client::RemoteSeatGuns guns;
	client::RemoteSeatGuns::Seat seat;
	seat.player = 3;
	seat.vehicle = id;
	seat.seat = 0;
	const auto fires = [&round](const char* weapon) {
		int n = 0;
		for (const auto& [object, list] : round.takeObjectWeaponFires()) {
			n += static_cast<int>(std::count_if(list.begin(), list.end(), [&](const auto& fire) { return fire.weapon == weapon; }));
		}
		return n;
	};
	guns.step(round, {seat}, 1 / 30.0f);
	CHECK(fires("tank_gun") == 0 && round.takeWeaponSounds().empty());
	// The main gun: single fire, one round a press; its magazine of one
	// reloads by itself (3 s).
	seat.firing[0] = true;
	guns.step(round, {seat}, 1 / 30.0f);
	const auto sounds = round.takeWeaponSounds();
	CHECK(sounds.size() == 1 && sounds[0].kind == game::GameWorld::WeaponSoundEvent::Fire && sounds[0].player == 3
		&& sounds[0].object == id && sounds[0].weapon == "tank_gun");
	// At the muzzle: the gun's place and 1 m along it (no projectileStartPosition).
	CHECK(sounds.size() == 1 && std::fabs(sounds[0].position.y - 2) < 1e-4f && std::fabs(sounds[0].position.z - 12) < 1e-4f);
	const auto fired = round.takeObjectWeaponFires()[id];
	CHECK(fired.size() == 1 && fired[0].weapon == "tank_gun" && fired[0].seat == seats[0].name);
	int rounds = 0;
	for (int i = 0; i < 30 * 5; ++i) {
		guns.step(round, {seat}, 1 / 30.0f); // held: no second press
		rounds += fires("tank_gun");
	}
	CHECK(rounds == 0);
	seat.firing[0] = false;
	guns.step(round, {seat}, 1 / 30.0f);
	seat.firing[0] = true;
	guns.step(round, {seat}, 1 / 30.0f);
	CHECK(fires("tank_gun") == 1); // reloaded by then
	// The coax: automatic while the alt fire is held, 10 a second.
	seat.firing[0] = false;
	seat.firing[1] = true;
	rounds = 0;
	for (int i = 0; i < 30; ++i) {
		guns.step(round, {seat}, 1 / 30.0f);
		rounds += fires("tank_coax");
	}
	CHECK(rounds == 10);
	// The server's rounds: an empty magazine fires nothing.
	seat.rounds[1] = 0;
	guns.step(round, {seat}, 1 / 3.0f);
	CHECK(fires("tank_coax") == 0);
	// A player not listed is forgotten.
	guns.step(round, {}, 1 / 30.0f);
	seat.rounds[1] = -1;
	guns.step(round, {seat}, 1 / 30.0f);
	CHECK(fires("tank_coax") == 1);
	// A reloadTime of 0 reloads the main gun too: a round a press.
	gun->settings()["ammo.reloadTime"] = "0";
	client::RemoteSeatGuns quick;
	seat.firing[1] = false;
	rounds = 0;
	for (int i = 0; i < 40 * 3; ++i) {
		seat.firing[0] = i % 40 == 1;
		quick.step(round, {seat}, 1 / 30.0f);
		rounds += fires("tank_gun");
	}
	CHECK(rounds == 3);
}

// fire.fireStartDelay on a joined client: the client's copy of a seat's gun
// gets the press as the server's does (0x00590e10 -> 0x004cc7a0) and its own
// fire component (0x005d4d80) waits the spin-up out, a release within it
// (0x005f1630) firing nothing; a MultiFireComp (0x005d6e10) starts none. So
// its rounds leave on the ticks the server's FireArm has them.
TEST(Host_RemoteSeatGunsWaitForTheStartDelay)
{
	namespace world = dice::hfe::world;
	namespace game = dice::hfe::game;
	namespace client = dice::hfe::client;
	for (const int kind : {0, 1, 2}) { // automatic, burst, a MultiFireComp
		const bool multi = kind == 2;
		world::ObjectTemplateManager templates;
		world::ObjectManager objects;
		world::ObjectTemplate* tank = templates.create("PlayerControlObject", "tank");
		tank->settings()["seatInformation"] = "tank 0/1/0 0/0/0";
		tank->children().push_back({"tank_gun", {0, 2, 1}, {}});
		world::ObjectTemplate* gun = templates.create("GenericFireArm", "tank_gun");
		gun->components().push_back(multi ? "MultiFireComp" : "SingleFireComp");
		gun->settings()["fire.roundsPerMinute"] = "600";
		gun->settings()["fire.fireStartDelay"] = "CRD_NONE/0.6/0/0";
		if (kind == 1) {
			gun->settings()["fire.addFireRate.list"] = "1";
			gun->settings()["fire.burstSize"] = "4";
		}
		gun->settings()["ammo.magSize"] = "-1";
		client::RemoteSeatGuns::Seat seat;
		seat.player = 3;
		seat.vehicle = objects.create(tank, {10, 0, 10})->id();
		game::GameWorld round(templates, objects);
		client::RemoteSeatGuns guns;
		game::FireArm server(game::FireArmSettings::fromTemplate(*gun));
		std::vector<int> here, there;
		for (int tick = 0; tick < 120; ++tick) {
			// Let go within the spin-up, then two bursts.
			seat.firing[0] = tick < 12 || (tick >= 20 && tick < 60) || (tick >= 70 && tick < 110);
			guns.step(round, {seat}, 1 / 30.0f);
			if (!round.takeWeaponSounds().empty()) here.push_back(tick);
			if (server.tick(1 / 30.0f, seat.firing[0])) there.push_back(tick);
		}
		CHECK(here == there);
		CHECK(!there.empty() && there.front() == (multi ? 0 : 38)); // 20 and 18 ticks' spin-up
	}
}

// A press that comes while a round's interval runs, the tick it ends
// included, is refused (0x005c50e0,
// busy by 0x005d3c40) and the held trigger fires on without a spin-up (the
// repeat 0x005b8a80 sends, 0x005f1370, 0x005d4d80); one after it waits the
// spin-up out. The server's gun and the client's copies do the same. A release
// that reaches the client a tick late is a round more there, and a press
// within that round's interval starts no spin-up though the server's gun has
// one: 1.51's client too, its event has no time or count (0x005b84e0).
TEST(Host_RemoteSeatGunsPressedAgainInTheInterval)
{
	namespace world = dice::hfe::world;
	namespace game = dice::hfe::game;
	namespace client = dice::hfe::client;
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	world::ObjectTemplate* tank = templates.create("PlayerControlObject", "tank");
	tank->settings()["seatInformation"] = "tank 0/1/0 0/0/0";
	tank->children().push_back({"tank_gun", {0, 2, 1}, {}});
	world::ObjectTemplate* gun = templates.create("GenericFireArm", "tank_gun");
	gun->components().push_back("SingleFireComp");
	gun->settings()["fire.roundsPerMinute"] = "600"; // every 3 ticks
	gun->settings()["fire.fireStartDelay"] = "CRD_NONE/0.6/0/0"; // 18
	gun->settings()["ammo.magSize"] = "-1";
	struct Case {
		int off, on, late;             // ticks after a round: let go, pressed again; the release's on the way
		std::vector<int> there, here; // the rounds from that one on, the server's and the auto controlled copy's
	};
	for (const Case& c : std::vector<Case> {
			 {1, 2, 0, {0, 3, 6}, {0, 3, 6}},
			 {1, 3, 0, {0, 3, 6}, {0, 3, 6}}, // on the tick it ends
			 {2, 3, 0, {0, 3, 6}, {0, 3, 6}},
			 {1, 4, 0, {0, 22, 25}, {0, 22, 25}},
			 {3, 4, 0, {0, 22, 25}, {0, 22, 25}},
			 {3, 4, 1, {0, 22, 25}, {0, 3, 6}},
			 {3, 6, 1, {0, 24, 27}, {0, 3, 6}},
			 {3, 7, 1, {0, 25, 28}, {0, 3, 25}},
		 }) {
		const uint32_t manned = objects.create(tank, {10, 0, 10})->id(), hub = objects.create(tank, {40, 0, 10})->id();
		game::GameWorld round(templates, objects);
		client::RemoteSeatGuns guns;
		client::RemoteSeatGuns::Seat seat;
		seat.player = 3;
		seat.vehicle = manned;
		game::FireArm server(game::FireArmSettings::fromTemplate(*gun));
		bool firing = false;
		std::multimap<int, bool> wire; // the server's fire state as it changes, by the tick it arrives
		std::vector<int> there, person, here;
		for (int tick = 0; tick < 60; ++tick) {
			const int since = tick - 18; // the first round's tick
			seat.firing[0] = since < c.off || since >= c.on;
			if (server.tick(1 / 30.0f, seat.firing[0])) there.push_back(since);
			if (server.cycling() != firing) {
				firing = !firing;
				wire.emplace(tick + (firing ? 0 : c.late), firing);
			}
			for (auto [event, end] = wire.equal_range(tick); event != end; ++event) {
				round.remoteAutoFire(hub, event->second, false, 0);
			}
			guns.step(round, {seat}, 1 / 30.0f);
			for (const auto& e : round.takeWeaponSounds()) (e.object == hub ? here : person).push_back(since);
		}
		CHECK(person == there);
		CHECK(c.late > 0 || here == there);
		there.resize(3);
		here.resize(3);
		CHECK(there == c.there && here == c.here);
	}
}

// A hub's gun the server's auto controller holds (GameWorld::remoteAutoFire,
// event 0x3b): a burst a press, and no second gun where the event comes again
// (the server sends it too as only the gun's reload changes) or where a
// person fires the seat, whose own fire state has it already.
TEST(Host_AutoControlledSeatFiresOncePerPress)
{
	namespace world = dice::hfe::world;
	namespace game = dice::hfe::game;
	namespace client = dice::hfe::client;
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	world::ObjectTemplate* ship = templates.create("PlayerControlObject", "ship");
	ship->children().push_back({"ship_hub", {0, 2, 0}, {}});
	world::ObjectTemplate* hub = templates.create("PlayerControlObject", "ship_hub");
	hub->settings()["seatInformation"] = "hub 0/1/0 0/0/0";
	hub->children().push_back({"hub_gun", {0, 0, 1}, {}});
	world::ObjectTemplate* gun = templates.create("GenericFireArm", "hub_gun");
	gun->components().push_back("MultiFireComp");
	gun->settings()["fire.roundsPerMinute"] = "600";
	gun->settings()["fire.burstSize"] = "10";
	gun->settings()["fire.addFireRate.list"] = "1;0";
	gun->settings()["ammo.magSize"] = "10";
	gun->settings()["ammo.reloadTime"] = "2";
	gun->settings()["ammo.autoReload"] = "1";
	gun->settings()["projectileTemplate"] = "hub_shell";
	templates.create("GenericProjectile", "hub_shell")->settings()["timeToLive"] = "5";
	const uint32_t id = objects.create(ship, {10, 0, 10})->id();
	game::GameWorld round(templates, objects);
	CHECK(round.vehicleSeats(id).size() == 1 && round.vehicleSeats(id)[0].name == "ship_hub");
	client::RemoteSeatGuns guns;
	std::vector<client::RemoteSeatGuns::Seat> people;
	const auto fired = [&](int ticks, int player) {
		int n = 0;
		for (int i = 0; i < ticks; ++i) {
			guns.step(round, people, 1 / 30.0f);
			for (const auto& e : round.takeWeaponSounds()) {
				CHECK(e.player == player && e.object == id && e.weapon == "hub_gun");
				CHECK(player >= 0 || (e.gun == 0 && e.fireMode == game::kFireBurst));
				++n;
			}
		}
		return n;
	};
	CHECK(fired(30, -1) == 0);
	round.remoteAutoFire(id, true, false, 0);
	CHECK(round.autoTriggerHeld(id, 0, false) && fired(10, -1) == 4);
	round.remoteAutoFire(id, true, false, 0);
	CHECK(fired(60, -1) == 6);
	round.remoteAutoFire(id, false, false, 0);
	CHECK(!round.autoTriggerHeld(id, 0, false) && fired(30, -1) == 0);
	// The press and the release in one packet still make the burst.
	round.remoteAutoFire(id, true, false, 0);
	round.remoteAutoFire(id, false, false, 0);
	CHECK(fired(60, -1) == 10);
	for (const game::Projectile& p : round.projectiles()) {
		CHECK(p.visual && p.shooter == id);
	}
	CHECK(round.projectiles().size() == 20);
	// A person at the hub, whose firing 1.51's server sends both ways.
	fired(60, -1);
	people.resize(1);
	people[0].player = 3;
	people[0].vehicle = id;
	people[0].firing[0] = true;
	round.remoteAutoFire(id, true, false, 0);
	CHECK(fired(60, 3) == 10);
	// The hub's object gone: its gun goes with it.
	objects.remove(id);
	round.tick(1 / 30.0f);
	CHECK(round.remoteAutoSeats().empty());
}

// The commander's strike on a joined client: the server's 0x005a0e50 sends
// kEvArtillery kind 2 (written 0x0050ed20, read 0x0050ec60) with the
// asset's ghost and the seed; the client's handler (0x0050eeb0) fires the
// asset's first firearm at (x, orbitalBombardmentHeight, z), its burst at
// its rate (client::RemoteStrikes), each round its effects there.
TEST(Host_StrikeFireEventAndRemoteStrikes)
{
	namespace world = dice::hfe::world;
	namespace client = dice::hfe::client;
	net::StrikeFireInfo info;
	info.x = 120.5f;
	info.z = -64;
	info.asset = 913;
	info.seed = 4321;
	net::BitWriter out;
	CHECK(net::writeGameEvent(out, net::makeStrikeFire(info)));
	net::BitReader in(out.data().data(), out.data().size());
	net::GameEvent read;
	net::StrikeFireInfo back;
	CHECK(net::readGameEvent(in, read) && net::parseStrikeFire(read, back));
	CHECK(back.x == 120.5f && back.z == -64 && back.asset == 913 && back.seed == 4321 && back.team == 0);
	// A client's use (kind 1) isn't one.
	CHECK(!net::parseStrikeFire(net::makeArtilleryUse(1, 0, 0, 4), back));
	net::CommanderToolUse use;
	CHECK(!net::parseCommanderToolUse(net::makeStrikeFire(info), use));
	net::RemoteWorld remote;
	CHECK(remote.apply(read));
	const auto strikes = remote.takeStrikeFires();
	CHECK(strikes.size() == 1 && strikes[0].asset == 913 && remote.takeStrikeFires().empty());

	world::ObjectTemplateManager templates;
	world::ObjectTemplate* asset = templates.create("PlayerControlObject", "test_artillery");
	asset->children().push_back({"test_base", {}, {}});
	world::ObjectTemplate* base = templates.create("Bundle", "test_base");
	base->children().push_back({"test_strike_arm", {}, {0, 90, 0}});
	world::ObjectTemplate* arm = templates.create("GenericFireArm", "test_strike_arm");
	arm->settings()["fire.burstSize"] = "3";
	arm->settings()["fire.roundsPerMinute"] = "60";
	CHECK(client::RemoteStrikes::firstFireArm(templates, *asset) == "test_strike_arm");
	client::RemoteStrikes rounds;
	rounds.fired(templates, 7, *asset, 120.5f, -64, 500);
	std::vector<client::RemoteStrikes::Round> due = rounds.step(1 / 30.0f);
	CHECK(due.size() == 2 && due[0].asset == 7 && due[0].fireArm == "test_strike_arm" && due[0].at.y == 500
		&& due[0].at.x == 120.5f && due[0].at.z == -64);
	int later = 0;
	for (int i = 0; i < 30 * 3; ++i) {
		later += static_cast<int>(rounds.step(1 / 30.0f).size());
	}
	CHECK(later == 2); // the burst's other two, a second apart
	// With a launch delay the burst waits its ticks + 1 after the extra round.
	arm->settings()["fire.fireLaunchDelay"] = "1.5";
	arm->settings()["fire.burstSize"] = "1";
	rounds.fired(templates, 7, *asset, 0, 0, 500);
	CHECK(rounds.step(1 / 30.0f).size() == 1);
	int ticks = 1;
	while (rounds.step(1 / 30.0f).empty() && ticks < 120) {
		++ticks;
	}
	CHECK(ticks == 46); // the burst on the 46th tick after the extra round
	// An asset without a firearm fires nothing.
	world::ObjectTemplate* bare = templates.create("PlayerControlObject", "test_bare");
	rounds.fired(templates, 8, *bare, 0, 0, 500);
	CHECK(rounds.step(1 / 30.0f).empty());
}

// kEvAutoControllerFire: the ghost and the two triggers there and back; the
// form that only reloads (the bit after the ghost) is no trigger.
TEST(Host_AutoControllerFireEvent)
{
	for (int triggers = 0; triggers < 4; ++triggers) {
		net::BitWriter out;
		CHECK(net::writeGameEvent(out, net::makeAutoFire({913, (triggers & 1) != 0, (triggers & 2) != 0})));
		net::BitReader in(out.data().data(), out.data().size());
		net::GameEvent read;
		net::RemoteWorld remote;
		CHECK(net::readGameEvent(in, read) && remote.apply(read));
		const auto fires = remote.takeAutoFires();
		CHECK(fires.size() == 1 && fires[0].object == 913 && fires[0].fire == ((triggers & 1) != 0)
			&& fires[0].altFire == ((triggers & 2) != 0) && remote.takeAutoFires().empty());
	}
	net::GameEvent reload;
	reload.type = net::kEvAutoControllerFire;
	reload.values = {913, 1};
	net::RemoteWorld remote;
	remote.apply(reload);
	CHECK(remote.takeAutoFires().empty());
}

// The rounds of those guns on the client (GameWorld::fireRemoteSeatRound):
// FireComp's 0x005f2bb0 makes a round without networkable info on every
// machine, from the muzzle as the client's copy of the vehicle has it: the
// seat's yaw bundle turned as its RotationalBundle ghost says (0x00602070),
// projectileStartPosition along the turned gun, the vehicle's velocity
// added. A networked round (a networkableInfo) is the server's ghost.
TEST(Host_RemoteSeatGunsFireRoundsFromTheTurret)
{
	namespace world = dice::hfe::world;
	namespace game = dice::hfe::game;
	namespace client = dice::hfe::client;
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	world::ObjectTemplate* tank = templates.create("PlayerControlObject", "tank");
	tank->settings()["seatInformation"] = "tank 0/1/0 0/0/0";
	tank->children().push_back({"tank_turret", {0, 2, 0}, {}});
	world::ObjectTemplate* turret = templates.create("RotationalBundle", "tank_turret");
	turret->settings()["inputToYaw"] = "PIMouseLookX";
	turret->children().push_back({"tank_cannon", {0, 0, 1}, {}});
	world::ObjectTemplate* gun = templates.create("GenericFireArm", "tank_cannon");
	gun->settings()["fire.roundsPerMinute"] = "60";
	gun->settings()["fire.addFireRate.list"] = "0";
	gun->settings()["fire.projectileStartPosition"] = "0/0/2";
	gun->settings()["projectileTemplate"] = "tank_shell";
	gun->settings()["velocity"] = "100";
	world::ObjectTemplate* shell = templates.create("GenericProjectile", "tank_shell");
	shell->settings()["timeToLive"] = "5";
	const uint32_t id = objects.create(tank, {10, 0, 10})->id();
	game::GameWorld round(templates, objects);
	float turned = 90;
	round.setRemotePartPose([&](uint32_t object, const std::string& part, world::Vec3& offset, world::Vec3& rotation) {
		if (object != id || part != "tank_turret") {
			return false;
		}
		offset = {};
		rotation = {turned, 0, 0};
		return true;
	});
	client::RemoteSeatGuns guns;
	client::RemoteSeatGuns::Seat seat;
	seat.player = 2;
	seat.vehicle = id;
	seat.velocity = {0, 0, 5};
	seat.firing[0] = true;
	guns.step(round, {seat}, 1 / 30.0f);
	const auto visual = [&round] {
		std::vector<game::Projectile> out;
		for (const game::Projectile& p : round.projectiles()) {
			if (p.alive && p.visual) {
				out.push_back(p);
			}
		}
		return out;
	};
	std::vector<game::Projectile> flying = visual();
	CHECK(flying.size() == 1);
	if (flying.size() == 1) {
		// The turret turned 90 degrees: the gun's (0, 2, 1) about the pivot
		// (0, 2, 0) is (1, 2, 0), its start 2 m on along +x.
		const game::Projectile& p = flying[0];
		CHECK(std::fabs(p.origin.x - 13) < 1e-3f && std::fabs(p.origin.y - 2) < 1e-3f && std::fabs(p.origin.z - 10) < 1e-3f);
		CHECK(std::fabs(p.velocity.x - 100) < 1e-2f && std::fabs(p.velocity.z - 5) < 1e-2f && p.shooter == id);
	}
	const auto sounds = round.takeWeaponSounds();
	CHECK(sounds.size() == 1 && std::fabs(sounds[0].position.x - 13) < 1e-3f);
	// A networked round comes as the server's ghost: none made here.
	shell->settings()["networkableInfo"] = "ProjectileInfo";
	seat.firing[0] = false;
	guns.step(round, {seat}, 1 / 30.0f);
	seat.firing[0] = true;
	for (int i = 0; i < 40; ++i) {
		guns.step(round, {seat}, 1 / 30.0f);
	}
	CHECK(visual().size() == 1);
	CHECK(round.takeWeaponSounds().size() == 1); // its sound and effects still
}

// A batch from a seat's gun (the heavy IFV's fire.batchSize 20): twenty
// rounds from one place for one round of the magazine and one sound, the
// sub-projectiles by subProjectileDev, the last one's offset kept for the
// next shot's main round; zoomed, the main round flies straight
// (0x005dedb0). A networked batch is the server's ghosts.
TEST(Host_RemoteSeatGunsFireBatches)
{
	namespace world = dice::hfe::world;
	namespace game = dice::hfe::game;
	namespace client = dice::hfe::client;
	for (const bool zoomed : {false, true}) {
		world::ObjectTemplateManager templates;
		world::ObjectManager objects;
		world::ObjectTemplate* tank = templates.create("PlayerControlObject", "tank");
		tank->settings()["seatInformation"] = "tank 0/1/0 0/0/0";
		tank->children().push_back({"tank_gun", {0, 2, 0}, {}});
		world::ObjectTemplate* gun = templates.create("GenericFireArm", "tank_gun");
		gun->components().push_back("SimpleDeviationComp");
		gun->settings()["deviation.minDev"] = "0.02";
		gun->settings()["deviation.subProjectileDev"] = "8";
		gun->settings()["fire.batchSize"] = "20";
		gun->settings()["fire.roundsPerMinute"] = "600";
		gun->settings()["fire.addFireRate.list"] = "0";
		gun->settings()["ammo.magSize"] = "2";
		gun->settings()["projectileTemplate"] = "tank_round";
		gun->settings()["velocity"] = "100";
		world::ObjectTemplate* pellet = templates.create("GenericProjectile", "tank_round");
		pellet->settings()["timeToLive"] = "5";
		templates.create("GenericProjectile", "round_tracer")->setGeometry("tracer_mesh");
		pellet->settings()["tracerTemplate"] = "round_tracer";
		pellet->settings()["tracerInterval"] = "4";
		const uint32_t id = objects.create(tank, {0, 0, 0})->id();
		game::GameWorld round(templates, objects);
		client::RemoteSeatGuns guns;
		client::RemoteSeatGuns::Seat seat;
		seat.player = 2;
		seat.vehicle = id;
		seat.zoomed = zoomed;
		const auto shoot = [&] {
			const size_t had = round.projectiles().size();
			for (int i = 0; i < 5; ++i) {
				seat.firing[0] = i == 0;
				guns.step(round, {seat}, 1 / 30.0f);
			}
			return std::vector<game::Projectile>(round.projectiles().begin() + static_cast<std::ptrdiff_t>(had),
				round.projectiles().end());
		};
		const auto first = shoot(), second = shoot();
		CHECK(first.size() == 20 && second.size() == 20);
		CHECK(round.takeWeaponSounds().size() == 2);
		if (first.size() != 20 || second.size() != 20) {
			continue;
		}
		int tracers = 0;
		for (size_t i = 0; i < 20; ++i) {
			const game::Projectile& p = first[i];
			CHECK(p.visual && p.ghostObject == 0 && p.shooter == id);
			CHECK(p.origin.x == first[0].origin.x && p.origin.y == first[0].origin.y && p.origin.z == first[0].origin.z);
			CHECK(i == 0 ? std::hypot(p.velocity.x, p.velocity.y) < 0.2f : std::hypot(p.velocity.x, p.velocity.y) > 1e-4f);
			tracers += p.tracer;
		}
		CHECK(tracers == 5);
		const auto &last = first[19].velocity, &main = second[0].velocity;
		if (zoomed) {
			CHECK(std::fabs(main.x) < 1e-4f && std::fabs(main.y) < 1e-4f);
		} else {
			CHECK(std::fabs(last.x / last.z - main.x / main.z) < 0.002f && std::fabs(last.y / last.z - main.y / main.z) < 0.002f);
		}
		CHECK(shoot().empty()); // two rounds in the magazine, not forty
		// Networked: none made here.
		pellet->settings()["networkableInfo"] = "BasicInfo";
		guns = {};
		CHECK(shoot().empty());
		CHECK(round.takeWeaponSounds().size() == 1);
	}
}

// Their deviation on the client: nothing networks or seeds it, so the
// client's own SimpleDeviationComp (minDev, setFireDev; 0x005dedb0 /
// 0x005f5540) strays its rounds, as fireSeatWeapon does on the server.
TEST(Host_RemoteSeatGunsStrayByTheClientsDeviation)
{
	namespace world = dice::hfe::world;
	namespace game = dice::hfe::game;
	namespace client = dice::hfe::client;
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	world::ObjectTemplate* tank = templates.create("PlayerControlObject", "tank");
	tank->settings()["seatInformation"] = "tank 0/1/0 0/0/0";
	tank->children().push_back({"tank_gun", {0, 2, 0}, {}});
	world::ObjectTemplate* gun = templates.create("GenericFireArm", "tank_gun");
	gun->components().push_back("SimpleDeviationComp");
	gun->settings()["deviation.minDev"] = "3";
	gun->settings()["fire.roundsPerMinute"] = "1800";
	gun->settings()["fire.addFireRate.list"] = "2";
	gun->settings()["projectileTemplate"] = "tank_round";
	gun->settings()["velocity"] = "100";
	templates.create("GenericProjectile", "tank_round")->settings()["timeToLive"] = "5";
	const uint32_t id = objects.create(tank, {0, 0, 0})->id();
	game::GameWorld round(templates, objects);
	client::RemoteSeatGuns guns;
	client::RemoteSeatGuns::Seat seat;
	seat.player = 2;
	seat.vehicle = id;
	seat.firing[0] = true;
	for (int i = 0; i < 10; ++i) {
		guns.step(round, {seat}, 1 / 30.0f);
	}
	int strayed = 0, rounds = 0;
	for (const game::Projectile& p : round.projectiles()) {
		if (p.alive && p.visual) {
			++rounds;
			strayed += std::fabs(p.velocity.x) > 0.01f || std::fabs(p.velocity.y) > 0.01f ? 1 : 0;
			CHECK(p.velocity.z > 90); // within a few degrees of straight ahead
		}
	}
	CHECK(rounds >= 5 && strayed == rounds);
	// Without the component the rounds fly straight.
	gun->components().clear();
	game::GameWorld straight(templates, objects);
	client::RemoteSeatGuns plain;
	for (int i = 0; i < 4; ++i) {
		plain.step(straight, {seat}, 1 / 30.0f);
	}
	for (const game::Projectile& p : straight.projectiles()) {
		CHECK(!p.alive || (std::fabs(p.velocity.x) < 1e-3f && std::fabs(p.velocity.y) < 1e-3f));
	}
}

// Joined deployment draws the group's own map bytes and submits its compact id.
TEST(Host_JoinedSpawnMarkersUseTheGroupMapBytes)
{
	using namespace dice::hfe;
	net::RemoteWorld world;
	world.setNetworkableHints([](uint32_t templateId) {
		net::NetworkableHints h;
		h.kind = templateId == 77 ? net::NetworkableKind::ControlPoint : net::NetworkableKind::Unknown;
		return h;
	});
	net::CreateObjectInfo point;
	point.templateId = 77;
	point.ghost = 1530;
	point.team = 2;
	point.hasPosition = true;
	point.position = {100, 10, -200};
	world.apply(net::makeCreateObject(point));
	const auto group = [&world](int id, int team, int x, int z, uint16_t ghost) {
		net::SpawnGroupInfo g;
		g.id = id;
		g.team = team;
		g.hasPoints = true;
		g.mapX = x;
		g.mapZ = z;
		g.netId = ghost;
		world.apply(net::makeCreateSpawnGroup(g));
	};
	// Map origin -512, size 1024: x 100 -> 152.4, z -200 -> 77.7.
	group(1, 2, 54, 131, 0x203);
	group(3, 2, 153, 78, 0x205);
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	game::GameWorld round(templates, objects);
	std::map<uint16_t, uint32_t> ghostObjects;
	host::RemoteHudWorld hud(world, round, ghostObjects);
	world.setTerrainBounds(-512, -512, 1024, 1024);
	const auto points = hud.controlPointList();
	CHECK(points.size() == 1 && points[0].id == 1000 + 1530);
	const auto markers = main::joinedSpawnGroupMarkers(hud.spawnGroups(), 2, 0, 3);
	CHECK(markers.size() == 2);
	const auto selected = std::find_if(markers.begin(), markers.end(), [](const auto& marker) { return marker.selected; });
	CHECK(selected != markers.end());
	if (selected != markers.end()) {
		CHECK(selected->id == 3);
		CHECK(std::abs(selected->x - point.position.x) < 4);
		CHECK(std::abs(selected->z - point.position.z) < 4);
	}
}

// A joined client's round has no players: the ghosts' soldiers and kits
// are objects with no body of their own. Neither is a static: T1's own
// soldier at its spawn point stood inside its kit's weapons (57 contacts,
// 0.47 m deep, eight solve passes and squashed each tick), and every
// soldier left a post where it was first seen.
TEST(Host_JoinedRoundTakesNoSoldierOrKitAsStatic)
{
	using namespace dice::hfe;
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	world::ObjectTemplate* kit = templates.create("Kit", "EU_Assault");
	world::ObjectTemplate* soldier = templates.create("Soldier", "eu_soldier");
	world::ObjectTemplate* crate = templates.create("SimpleObject", "crate01_stack02_a");
	game::GameWorld round(templates, objects);
	io::FileManager files;
	physics::CollisionTemplateManager collisionTemplates;
	round.enablePhysics(files, collisionTemplates,
		{[](float, float) { return 0.0f; }, [](float, float, physics::Vec3& normal) {
			 normal = {0, 1, 0};
			 return 0.0f;
		 }});
	round.startRound();
	const uint32_t kitId = objects.create(kit, {24, 20, -130})->id();
	const uint32_t soldierId = objects.create(soldier, {24, 20, -130})->id();
	const uint32_t crateId = objects.create(crate, {27, 20, -129})->id();
	round.tick(1.0f / 30.0f);
	CHECK(round.takenAsStatic(crateId));
	CHECK(!round.takenAsStatic(kitId) && !round.takenAsStatic(soldierId));
}

// A soldier's place on the wire is its physics origin, a metre over its
// feet (0x005fcdb0 sets the record's place as the object's and its node's
// matrix; R1's soldiers on flat 50 m terrain are at 51.00). The codec
// takes it off as it reads and puts it on as it writes.
TEST(Host_SoldierPlaceIsItsOrigin)
{
	using namespace dice::hfe;
	net::NetworkableHints hints;
	hints.kind = net::NetworkableKind::Soldier;
	net::NetworkableState feet;
	feet.kind = net::NetworkableKind::Soldier;
	feet.mask = 1;
	feet.hasPosition = true;
	feet.position = {10, 50, 20};
	// The delta goes against the stream's reference (the record's place):
	// read against a reference a metre lower, the feet come out a metre
	// lower, so the wire carried 51.
	const net::Vec3f origin {10, 51, 20}, lower {10, 50, 20};
	net::BitWriter out;
	net::encodeNetworkable(out, hints, &origin, feet);
	const std::vector<uint8_t> bytes = out.data();
	net::BitReader in(bytes.data(), bytes.size());
	net::NetworkableState read;
	CHECK(net::decodeNetworkable(in, hints, origin, read));
	CHECK(read.hasPosition && std::abs(read.position.y - 50) < 0.002f && std::abs(read.position.x - 10) < 0.002f);
	net::BitReader again(bytes.data(), bytes.size());
	net::NetworkableState shifted;
	CHECK(net::decodeNetworkable(again, hints, lower, shifted));
	CHECK(shifted.hasPosition && std::abs(shifted.position.y - 49) < 0.002f);
}

namespace {

// What a run of decoded moves does, in order: each held key's press (+) and
// release (-) (F fire, A alt fire, R reload, L lie, T toggle weapon, S
// sprint), each use (U), seat (s) and item (i) choice, wheel step (> <).
// `turn` sums the turns; `pitch` is the last aim pitch.
std::string actionsOf(const std::vector<dice::hfe::game::SoldierInput>& inputs, float& turn, float& pitch)
{
	std::string out;
	dice::hfe::game::SoldierInput was;
	turn = 0;
	for (const dice::hfe::game::SoldierInput& in : inputs) {
		for (const auto& [name, now, before] : {std::tuple {'F', in.fire, was.fire}, std::tuple {'A', in.altFire, was.altFire},
				 std::tuple {'R', in.reload, was.reload}, std::tuple {'L', in.lieKey, was.lieKey},
				 std::tuple {'T', in.toggleWeapon, was.toggleWeapon}, std::tuple {'S', in.sprint, was.sprint}}) {
			if (now != before) {
				out += std::string {name} + (now ? "+" : "-");
			}
		}
		out += in.use ? "U" : "";
		out += in.switchSeat ? "s" + std::to_string(in.switchSeat) : "";
		out += in.selectItem ? "i" + std::to_string(in.selectItem) : "";
		out += in.itemStep > 0 ? ">" : in.itemStep < 0 ? "<" : "";
		out += ' ';
		turn += in.turn;
		pitch = in.aimPitch;
		was = in;
	}
	return out;
}

// A run of inputs a backlog must not lose any of: four keys tapped down/up
// twice together, competing seat and item choices (seat 8 and item 9, then
// 1 and 1), two wheel steps, fire held across two weapon switches and two
// ticks more, the look up past the soldier's 85 and back down, then a steady
// turn (the moves that fold first: they ask nothing but a look). 28 moves: a
// burst inside the client's 30-packet send window.
std::vector<dice::hfe::game::SoldierInput> backlogInputs()
{
	std::vector<dice::hfe::game::SoldierInput> inputs;
	const auto add = [&inputs](auto&& set) {
		dice::hfe::game::SoldierInput in;
		in.aimPitch = inputs.empty() ? 0.0f : inputs.back().aimPitch;
		set(in);
		inputs.push_back(in);
	};
	for (int i = 0; i < 4; ++i) {
		add([i](auto& in) { in.fire = in.use = in.lieKey = in.reload = i % 2 == 0; });
	}
	add([](auto& in) { in.switchSeat = 8, in.selectItem = 9; });
	add([](auto& in) { in.switchSeat = 1, in.selectItem = 1; });
	add([](auto& in) { in.itemStep = 1; });
	add([](auto& in) { in.itemStep = 1; });
	add([](auto& in) { in.fire = true, in.selectItem = 2; });
	add([](auto& in) { in.fire = true, in.selectItem = 3; });
	add([](auto& in) { in.fire = true; });
	add([](auto& in) { in.fire = true; });
	add([](auto&) {});
	add([](auto& in) { in.aimPitch = 95; }); // the server holds it to 85
	add([](auto& in) { in.aimPitch = 85; }); // then 75
	for (int i = 0; i < 13; ++i) {
		add([](auto& in) { in.turn = 2; });
	}
	return inputs;
}

} // namespace

// The backlog's drain (net::drainBacklog) folds only moves with the same
// keys: the decoded run does what the unfolded one does, press for press.
TEST(NetGame_DrainBacklogKeepsEveryPressAndChoice)
{
	std::deque<net::PlayerMove> moves;
	float pitch = 0;
	for (const dice::hfe::game::SoldierInput& in : backlogInputs()) {
		moves.push_back(net::playerInputFrom(in, pitch).toMove(static_cast<int32_t>(moves.size())));
		pitch = in.aimPitch;
	}
	const auto decode = [](const std::deque<net::PlayerMove>& queue, float& turn, float& lastPitch) {
		net::MoveInputState state;
		std::vector<dice::hfe::game::SoldierInput> inputs;
		for (const net::PlayerMove& move : queue) {
			inputs.push_back(net::soldierInputFromMove(move, state));
		}
		return actionsOf(inputs, turn, lastPitch);
	};
	float turn = 0, lastPitch = 0, drainedTurn = 0, drainedPitch = 0;
	const std::string control = decode(moves, turn, lastPitch);
	CHECK(control.find("F+") != std::string::npos && std::abs(lastPitch - 75) < 0.01f);
	std::deque<net::PlayerMove> drained = moves;
	int folds = 0;
	while (net::drainBacklog(drained, 3)) {
		++folds;
	}
	CHECK(folds > 0 && drained.size() + static_cast<size_t>(folds) == moves.size());
	CHECK(drained.back().index == moves.back().index);
	const std::string actions = decode(drained, drainedTurn, drainedPitch);
	auto squeeze = [](std::string s) { s.erase(std::remove(s.begin(), s.end(), ' '), s.end()); return s; };
	CHECK(squeeze(actions) == squeeze(control));
	CHECK(std::abs(drainedTurn - turn) < 0.01f && std::abs(drainedPitch - lastPitch) < 0.01f);
	// Each fold left the rest alone: nothing at or under `kept` folds.
	std::deque<net::PlayerMove> three(moves.begin(), moves.begin() + 3);
	CHECK(!net::drainBacklog(three, 3) && three.size() == 3);
	// A move asking nothing but a look folds before a held key's.
	net::PlayerMove fire, look;
	fire.setTrigger(net::kPIFire, true);
	look.setAxis(net::kPIMouseLookX, 0.4f);
	std::deque<net::PlayerMove> heldThenIdle {fire, fire, look, look};
	CHECK(net::drainBacklog(heldThenIdle, 3) && heldThenIdle.size() == 3 && heldThenIdle[1].trigger(net::kPIFire)
		&& heldThenIdle[2].axes[net::kPIMouseLookX] == 80);
}

// A joined player's moves arriving at once (a host behind by the burst):
// the host drains the backlog, folding some, and steps every press, choice
// and turn the client sent, ending on the client's last move.
TEST(NetHost_MoveBacklogKeepsEveryPressAndChoice)
{
	HostRange range;
	dice::hfe::game::GameWorld& round = *range.round;
	host::HostSetup setup;
	setup.level = "Range";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, range.logic, range.templates, setup);
	CHECK(hosted.start());

	net::GameClient client;
	net::GameClientOptions options;
	options.playerName = "Joiner";
	client.sendOnTicks = true;
	bool burst = false;
	int32_t firstBurst = -1;
	std::deque<net::PlayerMove> sent;
	client.onMoveSent = [&](const net::PlayerMove& move) {
		if (burst) {
			firstBurst = firstBurst < 0 ? move.index : firstBurst;
			sent.push_back(move);
		}
	};
	std::vector<dice::hfe::game::SoldierInput> stepped;
	int32_t lastStepped = -1;
	hosted.onMoveStepped = [&](int, int32_t index, const dice::hfe::game::SoldierInput& input) {
		if (firstBurst >= 0 && index >= firstBurst) {
			stepped.push_back(input);
			lastStepped = index;
		}
	};
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));
	const auto step = [&] {
		client.update();
		hosted.tick();
		round.tick(1.0f / 30);
	};
	CHECK(pumpUntil(step, [&] { return client.world().gameState() == 1 && client.world().localPlayer() >= 0; }, 6000));
	// Its keep-alive moves stepped and none waiting.
	for (int i = 0; i < 20; ++i) {
		step();
	}

	const std::vector<dice::hfe::game::SoldierInput> inputs = backlogInputs();
	burst = true;
	float pitch = 0;
	for (const dice::hfe::game::SoldierInput& in : inputs) {
		client.setInput(net::playerInputFrom(in, pitch));
		pitch = in.aimPitch;
		client.simulatedTick();
	}
	burst = false;
	CHECK(sent.size() == inputs.size() && sent.size() == 28);
	CHECK(pumpUntil([&] { hosted.tick(); round.tick(1.0f / 30); }, [&] { return !sent.empty() && lastStepped == sent.back().index; }));
	CHECK(!stepped.empty() && stepped.size() < sent.size()); // some folded

	net::MoveInputState state;
	std::vector<dice::hfe::game::SoldierInput> control;
	for (const net::PlayerMove& move : sent) {
		control.push_back(net::soldierInputFromMove(move, state));
	}
	float turn = 0, lastPitch = 0, hostTurn = 0, hostPitch = 0;
	auto squeeze = [](std::string s) { s.erase(std::remove(s.begin(), s.end(), ' '), s.end()); return s; };
	const std::string expected = squeeze(actionsOf(control, turn, lastPitch));
	const std::string actual = squeeze(actionsOf(stepped, hostTurn, hostPitch));
	if (actual != expected) {
		std::printf("host stepped \"%s\", the client sent \"%s\"\n", actual.c_str(), expected.c_str());
	}
	CHECK(actual == expected);
	// Every tick of held fire stepped: the folds took the moves asking nothing.
	const auto firing = [](const std::vector<dice::hfe::game::SoldierInput>& run) {
		return std::count_if(run.begin(), run.end(), [](const dice::hfe::game::SoldierInput& in) { return in.fire; });
	};
	if (firing(stepped) != firing(control)) {
		std::printf("host stepped %d ticks of fire, the client sent %d\n", static_cast<int>(firing(stepped)), static_cast<int>(firing(control)));
	}
	CHECK(firing(control) == 6 && firing(stepped) == firing(control));
	CHECK(std::abs(hostTurn - turn) < 0.01f && std::abs(hostPitch - lastPitch) < 0.01f && std::abs(hostPitch - 75) < 0.01f);
}

// A joined client's stalls (its process stopped, then its ticks caught up
// in a burst): the host starves through the first, and the burst left past
// kMoveCushion (6, 0.2 s) is drained, the 6 kept as a cushion. A second stall
// of 5 ticks then starves no tick and the turning client's prediction isn't
// corrected: with 3 kept (cfa254a) it starved 3 ticks, the host repeated the
// last move's turn (0x004ac6ca) and the record snapped the look by them.
TEST(NetHost_MoveCushionAbsorbsASecondShortStall)
{
	HostRange range;
	dice::hfe::game::GameWorld& round = *range.round;
	host::HostSetup setup;
	setup.level = "Range";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, range.logic, range.templates, setup);
	CHECK(hosted.start());

	net::GameClient client;
	net::GameClientOptions options;
	options.playerName = "Joiner";
	client.sendOnTicks = true;
	client.world().setGhostTemplates([&range](uint32_t id) {
		const dice::hfe::world::ObjectTemplate* t = range.templates.findById(id);
		return t ? net::ghostTemplateFrom(range.templates, *t) : net::GhostTemplateNode {};
	});
	host::SoldierPrediction prediction(round);
	client.onMoveSent = [&prediction](const net::PlayerMove& move) { prediction.step(move); };
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));
	bool stepped = false, measuring = false;
	int starved = 0;
	float worstError = 0;
	hosted.onMoveStepped = [&](int, int32_t, const dice::hfe::game::SoldierInput&) { stepped = true; };
	uint32_t records = 0;
	dice::hfe::game::SoldierInput input;
	const auto clientTick = [&] {
		std::this_thread::sleep_for(std::chrono::milliseconds(1)); // the host's packets in (see hostTick)
		client.setInput(net::playerInputFrom(input));
		client.update();
		const net::RemoteWorld& world = client.world();
		const net::ControlState* state = world.controlRecords() != records ? world.controlState() : nullptr;
		records = world.controlRecords();
		if (state && !state->groups.empty() && state->groups.front().kind == net::NetworkableKind::Soldier) {
			if (!prediction.active()) {
				prediction.start(range.templates.find("us_light_soldier"), world.controlObject().lastMove, state->groups.front(),
					world.controlObject().position);
			} else {
				prediction.reconcile(world.controlObject().lastMove, state->groups.front(), world.controlObject().position);
				const host::SoldierPrediction::Stats& e = prediction.stats();
				// The look's (yaw and twist summed, as the view takes them): a folded
				// pair's two turns in one tick can split them differently, the look the same.
				if (measuring && e.lastErrorKnown) {
					worstError = std::max(worstError, std::fabs(e.lastErrorYaw + e.lastErrorTwist));
				}
			}
		}
		client.simulatedTick();
	};
	const auto hostTick = [&] {
		// Every move sent is in the host's socket (loopback) by its tick: the queue
		// is then the same each run, not a move short or (caught up) over the
		// cushion and folding as the second stall begins.
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
		stepped = false;
		hosted.tick();
		round.tick(1.0f / 30);
		starved += measuring && !stepped;
	};
	const auto step = [&] {
		clientTick();
		hostTick();
	};
	// The client stopped for `ticks`, then making them all at once.
	const auto stall = [&](int ticks) {
		for (int i = 0; i < ticks; ++i) {
			hostTick();
		}
		for (int i = 0; i < ticks; ++i) {
			clientTick();
		}
	};
	CHECK(pumpUntil(step, [&] { return client.world().gameState() == 1 && client.world().localPlayer() >= 0; }, 6000));
	const int id = client.world().localPlayer();
	CHECK(round.spawnSoldier(id));
	CHECK(pumpUntil(step, [&] { return prediction.active(); }));
	input.turn = 2; // turning all along: every move foldable, so the drain reaches what it keeps
	for (int i = 0; i < 30; ++i) {
		step();
	}
	stall(9); // 0.3 s
	for (int i = 0; i < 60; ++i) {
		step();
	}
	measuring = true;
	stall(5); // under 0.2 s
	for (int i = 0; i < 30; ++i) {
		step();
	}
	if (starved || worstError > 0.05f) {
		std::printf("second stall: host starved %d ticks, worst look correction %f degrees\n", starved, worstError);
	}
	CHECK(starved == 0 && worstError < 0.05f);
}

// The shipped sniper rifles' scopes fine-tune (zoom.useZoomFineTuning): the
// press knows levels 0 and 1 (0x005da670), on the host and the bots as on
// the camera, all through game::zoomSettingsOf. The soldier's camera's field
// of view, the zoom's look scale's base (0x00586420): 1.0 Vanilla, 1.22
// Project Remaster. A three-level scope without fine tuning (none ships)
// still steps through every level.
TEST(Host_ShippedScopesFineTuneAndTheSoldierCameraFov)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const auto& [mod, cameraFov] : {std::pair {"mods/bf2142", 1.0f}, std::pair {"mods/Project_Remaster_v17_Final", 1.22f}}) {
		if (!test::runs(mod)) continue;
		dice::hfe::io::FileManager files;
		files.setRootPath(gameDir);
		files.addSearchPath(mod);
		if (std::string(mod) != "mods/bf2142") {
			files.addSearchPath("mods/bf2142");
		}
		files.setMountingAllowed(true);
		dice::hfe::Console console(&files);
		dice::hfe::bindMethod(console, "fileManager.mountArchive", dice::hfe::ConsoleAccess::Anyone,
			[&files](std::string archive, std::string mountPoint, bool) { files.mountArchive(archive, mountPoint); }, 2);
		std::string out;
		CHECK(console.run("ServerArchives.con", {}, out));
		files.setMountingAllowed(false);
		dice::hfe::world::ObjectTemplateManager templates;
		dice::hfe::world::ObjectManager objects;
		dice::hfe::world::registerWorldConsoleMethods(console, templates, objects);
		templates.setCurrentFileProvider([&console] { return console.currentFile(); });
		std::vector<std::string> untyped;
		std::ifstream table(std::string(BF2142_SOURCE_DIR) + "/symbols/BF2142.exe.console.csv");
		std::string line;
		std::getline(table, line);
		while (std::getline(table, line)) {
			std::vector<std::string> cols;
			std::stringstream row(line);
			for (std::string col; std::getline(row, col, ',');) {
				cols.push_back(col);
			}
			if (cols.size() >= 6 && cols[0] == "ObjectTemplate" && !console.hasMethod("ObjectTemplate." + cols[1])
				&& (cols[2] == "property" || (cols[2] == "method" && cols[4] == "1" && cols[5] == "1"))) {
				untyped.push_back(cols[1]);
			}
		}
		dice::hfe::world::registerUntypedTemplateProperties(console, templates, untyped);
		templates.setLoading(true);
		dice::hfe::world::loadObjectTemplates(console, files, "Objects/", false);
		templates.setLoading(false);
		for (const char* rifle : {"as_sni", "eu_sni", "unl_adv_sni"}) {
			const dice::hfe::anim::ZoomSettings zoom = dice::hfe::game::zoomSettingsOf(templates.find(rifle));
			CHECK(zoom.useFineTuning && zoom.factors.size() == 3);
			dice::hfe::anim::ZoomState state;
			zoom.factors.size() == 3 ? state.cycle(zoom) : 0.0f;
			const int first = state.level();
			state.cycle(zoom);
			if (first != 1 || state.level() != 0) {
				std::printf("%s %s: presses gave levels %d then %d\n", mod, rifle, first, state.level());
			}
			CHECK(first == 1 && state.level() == 0);
		}
		for (const char* soldier : {"us_light_soldier", "pac_light_soldier"}) {
			const float fov = dice::hfe::game::soldierCameraFov(templates, templates.find(soldier));
			if (std::abs(fov - cameraFov) > 1e-5f) {
				std::printf("%s %s: camera field of view %f\n", mod, soldier, fov);
			}
			CHECK(std::abs(fov - cameraFov) < 1e-5f);
		}
	}
	dice::hfe::anim::ZoomSettings threeLevels;
	threeLevels.factors = {0, 0.5f, 0.25f};
	dice::hfe::anim::ZoomState state;
	int levels[3];
	for (int& level : levels) {
		state.cycle(threeLevels);
		level = state.level();
	}
	CHECK(levels[0] == 1 && levels[1] == 2 && levels[2] == 0);
}

// A joined player's sniper scope on the host (HostedGame::stepZoom): two
// alternate fire presses zoom in and out, as the client's camera does
// (fine tuning: levels 0 and 1), and the look's scale, the crouched zoomed
// speed's, is the factor over the soldier's camera's field of view, not 1.1.
// Zoomed, the moves' raw look turns the soldier by that scale (0x0058ac51
// calls 0x00586420), as much as the host's own player's look the window has
// scaled, and our prediction, zoomed alike, turns the same (no correction).
TEST(NetHost_JoinedScopeFineTunesOverTheSoldierCamera)
{
	HostRange range;
	dice::hfe::game::GameWorld& round = *range.round;
	range.templates.registerType(4, "GenericFireArm");
	range.templates.registerType(6, "Kit");
	range.templates.registerType(7, "Camera");
	dice::hfe::world::ObjectTemplate* camera = range.templates.create("Camera", "test_soldier_camera");
	camera->settings()["insideFOV"] = "1.22";
	for (const char* name : {"us_light_soldier", "pac_light_soldier"}) {
		range.templates.find(name)->children().push_back({"test_soldier_camera", {}, {}});
	}
	dice::hfe::world::ObjectTemplate* rifle = range.templates.create("GenericFireArm", "test_sni");
	rifle->components().push_back("DefaultZoomComp");
	rifle->settings()["zoom.addZoomFactor.list"] = "0 0.312 0.106";
	rifle->settings()["zoom.useZoomFineTuning"] = "1";
	rifle->settings()["zoom.zoomDelay"] = "0";
	rifle->settings()["itemIndex"] = "1";
	rifle->settings()["fire.roundsPerMinute"] = "60";
	rifle->settings()["ammo.magSize"] = "4";
	dice::hfe::world::ObjectTemplate* kit = range.templates.create("Kit", "test_recon_kit");
	kit->children().push_back({"test_sni", {}, {}});
	host::HostSetup setup;
	setup.level = "Range";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, range.logic, range.templates, setup);
	CHECK(hosted.start());

	net::GameClient client;
	net::GameClientOptions options;
	options.playerName = "Joiner";
	client.sendOnTicks = true;
	client.world().setGhostTemplates([&range](uint32_t id) {
		const dice::hfe::world::ObjectTemplate* t = range.templates.findById(id);
		return t ? net::ghostTemplateFrom(range.templates, *t) : net::GhostTemplateNode {};
	});
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));
	host::SoldierPrediction prediction(round);
	uint32_t records = 0;
	bool looking = false;
	float worstError = 0;
	dice::hfe::game::SoldierInput input;
	const auto step = [&] {
		std::this_thread::sleep_for(std::chrono::milliseconds(1)); // as NetHost_RecordAimPitchIsItsMoves
		client.setInput(net::playerInputFrom(input));
		client.update();
		const net::RemoteWorld& world = client.world();
		const net::ControlState* state = world.controlRecords() != records ? world.controlState() : nullptr;
		records = world.controlRecords();
		if (state && !state->groups.empty() && state->groups.front().kind == net::NetworkableKind::Soldier) {
			if (!prediction.active()) {
				prediction.start(range.templates.find("us_light_soldier"), world.controlObject().lastMove, state->groups.front(),
					world.controlObject().position);
			} else {
				prediction.reconcile(world.controlObject().lastMove, state->groups.front(), world.controlObject().position);
				const host::SoldierPrediction::Stats& e = prediction.stats();
				if (looking && e.lastErrorKnown) {
					worstError = std::max({worstError, std::fabs(e.lastErrorYaw), std::fabs(e.lastErrorTwist), std::fabs(e.lastErrorPitch)});
				}
			}
		}
		client.simulatedTick();
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
		hosted.tick();
		round.tick(1.0f / 30);
	};
	CHECK(pumpUntil(step, [&] { return client.world().gameState() == 1 && client.world().localPlayer() >= 0; }, 6000));
	const int id = client.world().localPlayer();
	round.setKit(id, "test_recon_kit", "us_light_soldier");
	CHECK(round.spawnSoldier(id));
	dice::hfe::game::GameWorld::PlayerInfo info;
	const auto infoNow = [&] { return round.playerInfo(id, info) ? info : dice::hfe::game::GameWorld::PlayerInfo {}; };
	client.onMoveSent = [&](const net::PlayerMove& move) {
		prediction.setZoomed(infoNow().zoomLevel > 0, infoNow().lookScale); // the camera's, as the host's
		prediction.step(move);
	};
	CHECK(pumpUntil(step, [&] { return infoNow().alive; }));
	input.selectItem = 1; // the rifle in hand (the 1 key)
	CHECK(pumpUntil(step, [&] { return infoNow().inHandSlot == 1; }));
	input.selectItem = 0;
	for (int i = 0; i < 5; ++i) {
		step();
	}
	std::vector<int> levels;
	float scaleIn = 0;
	for (int press = 0; press < 2; ++press) {
		input.altFire = true;
		CHECK(pumpUntil(step, [&] { return infoNow().zoomLevel != (press == 0 ? 0 : 1); }, 2000));
		levels.push_back(infoNow().zoomLevel);
		if (press == 0) {
			step(); // the field of view's step after the press (zoomDelay 0)
			scaleIn = infoNow().lookScale;
		}
		input.altFire = false;
		for (int i = 0; i < 10; ++i) {
			step();
		}
	}
	if (levels != std::vector<int> {1, 0} || std::abs(scaleIn - 0.312f / 1.22f) > 1e-4f) {
		std::printf("host zoom levels %d %d, look scale %f (want %f)\n", levels.size() > 0 ? levels[0] : -1,
			levels.size() > 1 ? levels[1] : -1, scaleIn, 0.312f / 1.22f);
	}
	CHECK(levels == (std::vector<int> {1, 0}));
	CHECK(std::abs(scaleIn - 0.312f / 1.22f) < 1e-4f);
	CHECK(std::abs(infoNow().lookScale - 1.0f) < 1e-6f);

	input.altFire = true;
	CHECK(pumpUntil(step, [&] { return infoNow().zoomLevel == 1; }, 2000));
	input.altFire = false;
	for (int i = 0; i < 10; ++i) {
		step();
	}
	const float scale = infoNow().lookScale;
	const float yaw0 = infoNow().yaw, pitch0 = infoNow().aimPitch, predictedYaw0 = prediction.lookYaw();
	looking = true;
	input.turn = 2; // 0.4 PIMouseLookX a move, raw
	input.aimPitch = 1; // -0.2 PIMouseLookY a move (playerInputFrom's change from 0)
	for (int i = 0; i < 10; ++i) {
		step();
	}
	input.turn = input.aimPitch = 0;
	for (int i = 0; i < 15; ++i) {
		step();
	}
	const float turned = std::remainder(infoNow().yaw - yaw0, 360.0f), pitched = infoNow().aimPitch - pitch0;
	const float predictedTurn = std::remainder(prediction.lookYaw() - predictedYaw0, 360.0f);
	const float want = 10 * 2 * scale, wantPitch = 10 * 1 * scale;
	if (std::fabs(turned - want) > 0.05f || std::fabs(pitched - wantPitch) > 0.05f || std::fabs(predictedTurn - want) > 0.05f
		|| worstError > 0.05f) {
		std::printf("zoomed look: server turned %f pitched %f, predicted %f (want %f, %f at scale %f), worst correction %f\n",
			turned, pitched, predictedTurn, want, wantPitch, scale, worstError);
	}
	CHECK(scale < 0.5f);
	CHECK(std::fabs(turned - want) < 0.05f && std::fabs(pitched - wantPitch) < 0.05f); // the local player's turn
	CHECK(std::fabs(predictedTurn - want) < 0.05f && worstError < 0.05f);
}

// The record's aim pitch is the soldier's after the record's move: retail's
// writer takes the soldier's +0x270 (0x005fc4e0), which only the input step
// sets (0x0058ad35), never the move the host has taken for the next tick
// (HostedGame::applyMoves runs before the records go). A look's pitch
// starting and stopping, unzoomed, then corrects the prediction by nothing.
TEST(NetHost_RecordAimPitchIsItsMoves)
{
	HostRange range;
	dice::hfe::game::GameWorld& round = *range.round;
	host::HostSetup setup;
	setup.level = "Range";
	setup.gameMode = "gpm_cq";
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(round, range.logic, range.templates, setup);
	CHECK(hosted.start());

	net::GameClient client;
	net::GameClientOptions options;
	options.playerName = "Joiner";
	client.sendOnTicks = true;
	client.world().setGhostTemplates([&range](uint32_t id) {
		const dice::hfe::world::ObjectTemplate* t = range.templates.findById(id);
		return t ? net::ghostTemplateFrom(range.templates, *t) : net::GhostTemplateNode {};
	});
	host::SoldierPrediction prediction(round);
	client.onMoveSent = [&prediction](const net::PlayerMove& move) { prediction.step(move); };
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));
	uint32_t records = 0, compared = 0;
	bool looking = false;
	float worstPitch = 0;
	dice::hfe::game::SoldierInput input;
	// A millisecond before each side reads its socket (loopback): the host's last
	// packet in for the client's update (two in one update reconcile once, fewer
	// records compared) and the client's move in for the host's tick.
	const auto step = [&] {
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
		client.setInput(net::playerInputFrom(input));
		client.update();
		const net::RemoteWorld& world = client.world();
		const net::ControlState* state = world.controlRecords() != records ? world.controlState() : nullptr;
		records = world.controlRecords();
		if (state && !state->groups.empty() && state->groups.front().kind == net::NetworkableKind::Soldier) {
			if (!prediction.active()) {
				prediction.start(range.templates.find("us_light_soldier"), world.controlObject().lastMove, state->groups.front(),
					world.controlObject().position);
			} else {
				prediction.reconcile(world.controlObject().lastMove, state->groups.front(), world.controlObject().position);
				const host::SoldierPrediction::Stats& e = prediction.stats();
				if (looking && e.lastErrorKnown) {
					worstPitch = std::max(worstPitch, std::fabs(e.lastErrorPitch));
					++compared;
				}
			}
		}
		client.simulatedTick();
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
		hosted.tick();
		round.tick(1.0f / 30);
	};
	CHECK(pumpUntil(step, [&] { return client.world().gameState() == 1 && client.world().localPlayer() >= 0; }, 6000));
	const int id = client.world().localPlayer();
	CHECK(round.spawnSoldier(id));
	CHECK(pumpUntil(step, [&] { return prediction.active(); }));
	for (int i = 0; i < 10; ++i) {
		step();
	}
	// Three moves ahead of the host (under kMoveCushion, none folded): a move whose
	// loopback packet isn't in the host's socket by its tick then doesn't starve it
	// (its repeat of the last move's look would correct the client by a move's pitch).
	for (int i = 0; i < 3; ++i) {
		client.simulatedTick();
	}
	dice::hfe::game::GameWorld::PlayerInfo info;
	CHECK(round.playerInfo(id, info));
	const float pitch0 = info.aimPitch;
	looking = true;
	for (const float rate : {1.0f, -2.0f}) { // up 10 degrees, then down 20: starting and stopping each
		input.aimPitch = rate; // playerInputFrom's change from 0: `rate` degrees a move
		for (int i = 0; i < 10; ++i) {
			step();
		}
		input.aimPitch = 0;
		for (int i = 0; i < 10; ++i) {
			step();
		}
	}
	CHECK(round.playerInfo(id, info));
	if (worstPitch > 0.01f || std::fabs(info.aimPitch - pitch0 + 10) > 0.05f) {
		std::printf("record pitch: worst correction %f degrees over %u records, server pitched %f (want -10)\n", worstPitch,
			compared, info.aimPitch - pitch0);
	}
	CHECK(compared > 20 && std::fabs(info.aimPitch - pitch0 + 10) < 0.05f);
	CHECK(worstPitch < 0.01f);
}

// The client's replay after a record (SoldierPrediction::reconcile): each
// move again with the zoom it was stepped with. Crouched, the zoomed speed
// is the look's scale's (0x00588420), so moves sent zoomed after the
// acknowledged one replay as slowly as they were predicted.
TEST(NetHost_PredictionReplaysEachMovesZoom)
{
	HostRange range;
	host::SoldierPrediction prediction(*range.round);
	net::NetworkableState none;
	prediction.start(range.templates.find("pac_light_soldier"), 0, none, {0, 0, 0});
	dice::hfe::game::SoldierInput crouchedWalk;
	crouchedWalk.pose = dice::hfe::game::SoldierPose::Crouch;
	crouchedWalk.throttle = 1;
	int32_t index = 1;
	for (; index <= 15; ++index) {
		prediction.step(net::playerInputFrom(crouchedWalk).toMove(index));
	}
	const int32_t acknowledged = index - 1;
	const net::Vec3f there = prediction.feet();
	prediction.setZoomed(true, 0.25f);
	for (; index <= 30; ++index) {
		prediction.step(net::playerInputFrom(crouchedWalk).toMove(index));
	}
	const net::Vec3f predicted = prediction.feet();
	prediction.reconcile(acknowledged, none, there);
	const net::Vec3f replayed = prediction.feet();
	const float off = std::sqrt((replayed.x - predicted.x) * (replayed.x - predicted.x) + (replayed.z - predicted.z) * (replayed.z - predicted.z));
	const float walked = std::sqrt((predicted.x - there.x) * (predicted.x - there.x) + (predicted.z - there.z) * (predicted.z - there.z));
	if (off > 1e-3f) {
		std::printf("replayed %f m off the prediction (walked %f m zoomed)\n", off, walked);
	}
	CHECK(walked > 0.05f && off < 1e-3f);
	CHECK(prediction.control().zoomed() && std::abs(prediction.control().lookScale() - 0.25f) < 1e-6f);
}
