// gpm_ti.py on Minsk (needs $BF2142_GAME_DIR): the Titans' spawn sets the
// tickets from their armour (VehicleSpawn), each hit takes them down
// (VehicleDamage: ceil(100 x hit points / maxHitPoints)), and a Titan's
// destruction (VehicleDestroyed) ends the round for the other team.
#include "Game/Bots.h"
#include "Game/GameLogic.h"
#include "Game/ScriptBridge.h"
#include "Main/HudMenus.h"
#include "Python/ScriptHost.h"
#include "TitanLevel.h"
#include <algorithm>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

using namespace dice::hfe;

// A walker driver beside Port Bavaria's first silo (704, a 6 m sphere):
// its root is 6.6 m away in 3D (3 m up), but the original's trigger query
// takes an object whose sphere about its root touches the trigger's, so
// the walker is inside and captures, and the HUD's uplink is real.
TEST(ScriptHost_PortBavariaWalkerSiloCapture)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	titantest::TitanLevel level(gameDir, "Port_Bavaria", 48, false, nullptr, true);
	CHECK(level.loaded);
	if (!level.loaded) return;
	game::GameLogic logic;
	logic.mapSize = 48;
	game::ServerSettings settings;
	settings.gameMode = "gpm_ti";
	settings.mapName = "Port_Bavaria";
	game::ScriptBridge bridge(*level.world, logic, settings, "mods/bf2142");
	std::string errors;
	script::ScriptHost host(bridge, {std::string(gameDir) + "/python", std::string(gameDir) + "/mods/bf2142/python"},
		[&errors](const std::string& line) {
			if (line.compare(0, 7, "stderr:") == 0) errors += line + "\n";
		});
	level.sink = [&host](const std::string& event, const game::ScriptArgs& args) { host.raise(event, args); };
	logic.setEventSink(level.sink);
	level.afterTick = [&] { logic.tick(1.0f / 30); host.update(); };
	level.world->startRound();
	logic.startRound();
	CHECK(host.startGameMode("gpm_ti"));
	host.setGameStatus(game::GameStatus::PreGame);
	host.setGameStatus(game::GameStatus::Playing);
	level.run(0.5f);
	const auto silos = level.world->missileSilos();
	CHECK(!silos.empty());
	if (silos.empty()) return;
	game::ControlPoint* cp = nullptr;
	for (const auto& point : level.world->controlPoints()) {
		if (point.id == silos.front().controlPoint) cp = level.world->controlPointOf(point.object->id());
	}
	CHECK(cp);
	auto* walkerTemplate = level.templates.find("us_heavy_mech");
	CHECK(walkerTemplate);
	if (!cp || !walkerTemplate) return;
	const auto pos = cp->object->position();
	const float x = pos.x + 4, z = pos.z + 4;
	const float ground = level.world->terrainHeight(x, z);
	auto* walker = level.objects.create(walkerTemplate, {x, ground + 6, z});
	walker->setTeam(2);
	level.run(3);
	auto* soldier = level.world->spawnPlayer(2);
	CHECK(soldier);
	if (!soldier) return;
	const auto at = walker->position();
	CHECK(level.world->setSoldierPosition(soldier->id(), {at.x + 1.5f, ground, at.z}));
	game::SoldierInput use;
	use.use = true;
	level.world->setPlayerInput(use);
	level.world->tick(1.0f / 30);
	level.world->setPlayerInput({});
	game::GameWorld::PlayerInfo info;
	CHECK(level.world->playerInfo(level.world->localPlayer(), info));
	CHECK(info.vehicle == walker->id() && info.seat == 0);
	const auto occupants = bridge.objectCall(walker->id(), "getOccupyingPlayers", {});
	CHECK(occupants.kind == game::ScriptValue::Kind::List && occupants.list.size() == 1);
	level.run(21);
	CHECK(level.world->playerInfo(level.world->localPlayer(), info));
	const auto p = walker->position();
	const float distance = std::sqrt((p.x - pos.x) * (p.x - pos.x) + (p.y - pos.y) * (p.y - pos.y) + (p.z - pos.z) * (p.z - pos.z));
	const float walkerRadius = level.world->objectRadius(walker->id());
	const auto bar = menu::captureBar(level.world->controlPointList(), info.position, level.world->playerInsideControlPoint);
	menu::UplinkHud uplink;
	uplink.update(0.1f, bar.enabled, bar.value);
	std::fprintf(stderr, "  cp=%d hemi=%lld walker 3d=%.3f radius=%.2f inside=%d HUD=%d uplink=%d team=%d flag=%.3f\n", cp->id,
		static_cast<long long>(bridge.objectCall(cp->object->id(), "cp_getParam", {game::ScriptValue::string("isHemisphere")}).asInt()),
		distance, walkerRadius, level.world->playerInsideControlPoint, bar.enabled, uplink.show, cp->team, cp->flagHeight);
	CHECK(info.vehicle == walker->id() && distance > 6 && distance < 6 + walkerRadius);
	CHECK(level.world->playerInsideControlPoint && bar.enabled && uplink.show);
	CHECK(cp->team == 2);
	if (!errors.empty()) std::fprintf(stderr, "%s", errors.c_str());
	CHECK(errors.empty());
}

TEST(ScriptHost_TitanModeTicketsAndTheEnd)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	titantest::TitanLevel level(gameDir, "Minsk", 48, false);
	CHECK(level.loaded);
	if (!level.loaded) {
		return;
	}
	game::GameLogic logic;
	logic.mapSize = 48;
	std::vector<std::pair<int, int>> states; // the scripts' setTicketState: the shield/hull announcements
	logic.onTicketState = [&states](int team, int state) { states.push_back({team, state}); };
	game::ServerSettings settings;
	settings.gameMode = "gpm_ti";
	settings.mapName = "Minsk";
	game::ScriptBridge bridge(*level.world, logic, settings, "mods/bf2142");
	std::string errors;
	script::ScriptHost host(bridge, {std::string(gameDir) + "/python", std::string(gameDir) + "/mods/bf2142/python"},
		[&errors](const std::string& line) {
			if (line.compare(0, 7, "stderr:") == 0) {
				errors += line + "\n";
			}
		});
	CHECK(host.ok());
	const auto raise = [&host](const std::string& event, const game::ScriptArgs& args) { host.raise(event, args); };
	level.sink = raise;
	logic.setEventSink(raise);
	int winner = -1, victory = -1;
	logic.onEndGame = [&](int team, int type) {
		winner = team;
		victory = type;
	};
	level.afterTick = [&] {
		logic.tick(1 / 30.0f);
		host.update();
	};
	level.world->startRound();
	logic.startRound();
	CHECK(host.startGameMode("gpm_ti"));
	host.setGameStatus(game::GameStatus::PreGame);
	host.setGameStatus(game::GameStatus::Playing);
	level.run(0.5f);
	CHECK(level.world->titans().size() == 2);
	std::fprintf(stderr, "  tickets after the Titans' spawn: %.0f / %.0f\n", logic.team(1).tickets, logic.team(2).tickets);
	CHECK(logic.team(1).tickets == 100 && logic.team(2).tickets == 100);

	// A silo missile's worth on EU's Titan: 98.17 % left, 99 tickets.
	const uint32_t eu = level.world->titanOf(2);
	const int pac = level.world->addPlayer("Pac", 1, true);
	CHECK(level.world->spawnSoldier(pac));
	level.world->applyDamage(eu, 110000, pac);
	level.run(0.1f);
	CHECK(logic.team(2).tickets == 99);
	CHECK(logic.team(1).tickets == 100);
	// Down to the hull's 40 %: 40 tickets (the HUD's hull bar spans 0-60).
	level.world->applyDamage(eu, level.world->hitPoints(eu) - 6e6f * 0.4f, pac);
	level.run(0.1f);
	CHECK(logic.team(2).tickets == 40);
	for (const auto& [team, state] : states) {
		std::fprintf(stderr, "  ticket state: team %d -> %d\n", team, state);
	}
	// 99 (the shield's first damage) .. 48 (the hull at 75 %): states 12 .. 5.
	CHECK(std::find(states.begin(), states.end(), std::make_pair(2, 12)) != states.end());
	CHECK(!states.empty() && states.back() == std::make_pair(2, 5));
	CHECK(!logic.ended());
	// A player killed before the end: its handler asks every player's
	// vehicle (getClosestTitan(p.getVehicle(), ...) calls isValid on it);
	// the host's handle keeps the dead soldier (man down, then the corpse),
	// as BF2142.exe's weak handle does, so the script doesn't raise.
	const int dead = level.world->addPlayer("Dead", 2, true);
	CHECK(level.world->spawnSoldier(dead));
	game::GameWorld::PlayerInfo info;
	CHECK(level.world->playerInfo(dead, info));
	const uint32_t deadSoldier = info.soldier;
	level.world->applyDamage(deadSoldier, 1e5f, pac);
	level.run(0.1f);
	CHECK(level.world->playerInfo(dead, info) && !info.alive);
	CHECK(info.heldVehicle == deadSoldier && info.heldSoldier == 0);
	// The rest: VehicleDestroyed; the scripts end the round, PAC winning
	// (sgl_endGame(winner, 3, 25)) after the 25 s of the Titan's explosion:
	// the winner is known at once, the round goes on until then (0x004bbe30).
	level.world->applyDamage(eu, 1e7f, pac);
	level.run(0.1f);
	CHECK(logic.team(2).tickets == 0);
	CHECK(!logic.ended() && logic.endPending() && winner == -1);
	CHECK(logic.param("winner", 0, 0).asInt() == 1);
	level.run(24.5f);
	CHECK(!logic.ended());
	level.run(0.6f);
	std::fprintf(stderr, "  EU's Titan destroyed: tickets %.0f, the round %s, winner %d, victory type %d\n",
		logic.team(2).tickets, logic.ended() ? "over" : "running", winner, victory);
	CHECK(logic.ended() && winner == 1 && victory == 3);
	if (!errors.empty()) {
		std::fprintf(stderr, "%s", errors.c_str());
	}
	CHECK(errors.empty());
}

// A removed object (a dead soldier leaving a control point's trigger): the
// list methods the shipped gpm_cq/gpm_ti scripts iterate give an empty list,
// not None (their "for p in o.getOccupyingPlayers()" raised TypeError).
TEST(ScriptBridge_RemovedObjectListsAreEmpty)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	titantest::TitanLevel level(gameDir, "Minsk", 48, false);
	CHECK(level.loaded);
	if (!level.loaded) {
		return;
	}
	game::GameLogic logic;
	game::ServerSettings settings;
	game::ScriptBridge bridge(*level.world, logic, settings, "mods/bf2142");
	const uint32_t gone = 0x7ffffff0;
	CHECK(!level.world->objects().find(gone));
	for (const char* method : {"getOccupyingPlayers", "getChildren"}) {
		const game::ScriptValue v = bridge.objectCall(gone, method, {});
		CHECK(v.kind == game::ScriptValue::Kind::List && v.list.empty());
	}
	CHECK(bridge.objectCall(gone, "getTeam", {}).kind == game::ScriptValue::Kind::None);
}

// Remaster Remagen gpm_sp: an APC driven into Alley's 25 m radius. gpm_sp.py's
// getOccupyingCP finds the closest point to player.getVehicle() and sets
// isInsideCP, which the capture bar shows on (user report 2026-12-02).
static void remagenAlley(bool driveIn, int seatKey, bool botGunner = false)
{
	REMASTER_ONLY();
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	const std::string mod = "mods/Project_Remaster_v17_Final";
	titantest::TitanLevel level(gameDir, "Breakthrough_at_Remagen", 64, false, mod.c_str(), true, nullptr, "gpm_sp");
	CHECK(level.loaded);
	if (!level.loaded) return;
	game::GameLogic logic;
	logic.mapSize = 64;
	game::ServerSettings settings;
	settings.gameMode = "gpm_sp";
	settings.mapName = "Breakthrough_at_Remagen";
	game::ScriptBridge bridge(*level.world, logic, settings, mod);
	std::string errors;
	script::ScriptHost host(bridge, {std::string(gameDir) + "/python", std::string(gameDir) + "/" + mod + "/python"},
		[&errors](const std::string& line) {
			if (line.compare(0, 7, "stderr:") == 0) errors += line + "\n";
		});
	level.sink = [&host](const std::string& event, const game::ScriptArgs& args) { host.raise(event, args); };
	logic.setEventSink(level.sink);
	level.afterTick = [&] { logic.tick(1.0f / 30); host.update(); };
	level.world->startRound();
	logic.startRound();
	CHECK(host.startGameMode("gpm_sp"));
	host.setGameStatus(game::GameStatus::PreGame);
	host.setGameStatus(game::GameStatus::Playing);
	level.run(0.5f);
	game::ControlPoint* cp = nullptr;
	for (auto& point : level.world->controlPoints()) {
		const auto* t = point.object ? point.object->objectTemplate() : nullptr;
		if (t && t->name() == "CPNAME_RE_64_Alley") cp = level.world->controlPointOf(point.object->id());
	}
	CHECK(cp);
	auto* apcTemplate = level.templates.find("eu_apc");
	CHECK(apcTemplate);
	if (!cp || !apcTemplate) return;
	const auto pos = cp->object->position();
	const float x = pos.x + (driveIn ? 40 : 8), z = pos.z;
	const float ground = level.world->terrainHeight(x, z);
	auto* apc = level.objects.create(apcTemplate, {x, ground + 2, z});
	apc->setTeam(2);
	level.run(3);
	if (botGunner) {
		const int bot = level.world->addPlayer("Gunner", 2, true);
		CHECK(level.world->spawnSoldier(bot));
		game::GameWorld::PlayerInfo b;
		CHECK(level.world->playerInfo(bot, b));
		CHECK(level.world->setSoldierPosition(b.soldier, {apc->position().x - 3, level.world->terrainHeight(apc->position().x - 3, apc->position().z), apc->position().z}));
		game::SoldierInput in;
		in.use = true;
		level.world->setInput(bot, in);
		level.world->tick(1.0f / 30);
		level.world->setInput(bot, {});
		level.world->tick(1.0f / 30);
		in = {};
		in.switchSeat = 2;
		level.world->setInput(bot, in);
		level.world->tick(1.0f / 30);
		level.world->setInput(bot, {});
		level.world->tick(1.0f / 30);
		CHECK(level.world->playerInfo(bot, b));
		CHECK(b.vehicle == apc->id() && b.seat == 1);
	}
	auto* soldier = level.world->spawnPlayer(2);
	CHECK(soldier);
	if (!soldier) return;
	const auto at = apc->position();
	CHECK(level.world->setSoldierPosition(soldier->id(), {at.x + 3, ground, at.z}));
	game::SoldierInput use;
	use.use = true;
	level.world->setPlayerInput(use);
	level.world->tick(1.0f / 30);
	level.world->setPlayerInput({});
	game::GameWorld::PlayerInfo info;
	CHECK(level.world->playerInfo(level.world->localPlayer(), info));
	if (seatKey) {
		game::SoldierInput seat;
		seat.switchSeat = seatKey;
		level.world->setPlayerInput(seat);
		level.world->tick(1.0f / 30);
		level.world->setPlayerInput({});
		level.run(1);
	}
	CHECK(level.world->playerInfo(level.world->localPlayer(), info));
	// The driver comes first, whatever the player ids (retail 0x00569d40's tree walk).
	const auto occupants = bridge.objectCall(apc->id(), "getOccupyingPlayers", {});
	CHECK(occupants.list.size() == (botGunner ? 2u : 1u));
	CHECK(!occupants.list.empty() && occupants.list[0].i == level.world->localPlayer());
	CHECK(info.vehicle == apc->id() && info.seat == (seatKey ? seatKey - 1 : 0));
	if (driveIn) {
		const auto from = apc->position();
		apc->setPosition({pos.x + 8, from.y - (level.world->terrainHeight(from.x, from.z) - level.world->terrainHeight(pos.x + 8, pos.z)), pos.z});
	}
	level.run(21);
	CHECK(level.world->playerInfo(level.world->localPlayer(), info));
	const auto bar = menu::captureBar(level.world->controlPointList(), info.position, level.world->playerInsideControlPoint);
	std::fprintf(stderr, "  driveIn=%d seatKey=%d botGunner=%d inside=%d HUD=%d flag=%.3f team=%d\n", driveIn, seatKey, botGunner,
		level.world->playerInsideControlPoint, bar.enabled, cp->flagHeight, cp->team);
	CHECK(bar.enabled);
	CHECK(cp->team == 2);
	CHECK(level.world->playerInsideControlPoint);
	if (!errors.empty()) std::fprintf(stderr, "%s", errors.c_str());
	CHECK(errors.empty());
}

TEST(ScriptHost_RemagenApcAlleyCaptureBar)
{
	remagenAlley(false, 0);
	remagenAlley(true, 0);
	remagenAlley(true, 2);
	remagenAlley(true, 0, true);
}

// Remaster Shuhia Taiba gpm_cq, hosted: the start's countdown (sv.startDelay)
// has begun and reset the round before the player joins. Joining then, he
// waits out its end (GameWorld::holdSpawn, as 0x004bd2a0's spawn time), so
// the PlayerSpawn the game mode hears only once the round plays sets his
// `killed`, which gpm_cq's onCPTrigger reads: he captures Central Base.
// Spawned during the countdown instead, his spawn went unheard and every
// trigger call failed on `killed` (user report 2026-12-12; not checked
// here: bf2's player cache outlives a ScriptHost, so an earlier test's
// `killed` would hide it).
TEST(ScriptHost_ShuhiaCountdownJoinCaptures)
{
	REMASTER_ONLY();
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	const std::string mod = "mods/Project_Remaster_v17_Final";
	titantest::TitanLevel level(gameDir, "Shuhia_Taiba", 32, false, mod.c_str(), true, nullptr, "gpm_cq");
	CHECK(level.loaded);
	if (!level.loaded) return;
	game::GameLogic logic;
	logic.mapSize = 32;
	game::ServerSettings settings;
	settings.gameMode = "gpm_cq";
	settings.mapName = "Shuhia_Taiba";
	game::ScriptBridge bridge(*level.world, logic, settings, mod);
	std::string errors;
	script::ScriptHost host(bridge, {std::string(gameDir) + "/python", std::string(gameDir) + "/" + mod + "/python"},
		[&errors](const std::string& line) {
			if (line.compare(0, 7, "stderr:") == 0) errors += line + "\n";
		});
	level.sink = [&host](const std::string& event, const game::ScriptArgs& args) { host.raise(event, args); };
	logic.setEventSink(level.sink);
	level.afterTick = [&] { logic.tick(1.0f / 30); host.update(); };
	level.world->startRound();
	logic.startRound();
	CHECK(host.startGameMode("gpm_cq"));
	// main.cpp's hosted start: waiting for no one, a 3 s countdown.
	host.setGameStatus(game::GameStatus::PreGame);
	logic.waitToStart(0, 3, 300, [&] { return static_cast<int>(level.world->playerList().size()); });
	host.setGameStatus(game::GameStatus::Playing);
	host.setRoundPlaying(false);
	logic.onPlaying = [&host] { host.setRoundPlaying(true); };
	logic.onCountdown = [&] {
		host.setGameStatus(game::GameStatus::PreGame);
		level.world->restartPlayers(logic.startCountdown() + 2.0f / 30.0f);
		level.world->resetRound();
		host.raise("Reset", {game::ScriptValue::integer(0)});
		host.setGameStatus(game::GameStatus::Playing);
	};
	level.run(1.0f / 30);
	CHECK(logic.roundState() == 2);
	level.world->holdSpawn(level.world->joinPlayer(2), logic.startCountdown() + 2.0f / 30.0f);
	level.run(3.5f);
	CHECK(logic.roundState() == 3);
	game::GameWorld::PlayerInfo info;
	CHECK(level.world->playerInfo(level.world->localPlayer(), info) && info.alive);
	game::ControlPoint* cp = nullptr;
	for (auto& point : level.world->controlPoints()) {
		const auto* t = point.object ? point.object->objectTemplate() : nullptr;
		if (t && t->name() == "CPNAME_ST_32_Central_Base") cp = level.world->controlPointOf(point.object->id());
	}
	CHECK(cp && cp->team == 0);
	if (!cp || !info.alive) return;
	const auto pos = cp->object->position();
	const float x = pos.x + 4, z = pos.z;
	CHECK(level.world->setSoldierPosition(info.soldier, {x, level.world->terrainHeight(x, z), z}));
	level.runUntil(60, [&] { return cp->team == 2; });
	CHECK(cp->team == 2);
	CHECK(errors.empty());
	if (!errors.empty()) std::fprintf(stderr, "%s", errors.c_str());
}

// A gunship burnt down after a Titan's AA gun hit it (Project Remaster, needs
// --remaster): the gunner's, two kills for him and the scripts' score, over two
// seconds after his last round too (each burn starts them again); no one's once
// the gun's auto controller has hit it since, though his own two seconds still
// run (1.51 keeps its service player there, 0x004c1110). The gunship hangs
// still, the other guns are shot out and its hit points are set for the burn;
// the rounds are the gun's own.
TEST(Titan_RemasterBurnAfterTheAaGun)
{
	REMASTER_ONLY();
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	constexpr const char* mod = "mods/Project_Remaster_v17_Final";
	for (const bool byAuto : {false, true}) {
		titantest::TitanLevel level(gameDir, "Bridge_at_Remagen", 48, false, mod);
		CHECK(level.loaded);
		if (!level.loaded) return;
		game::BotSettings bots;
		game::registerBotConsoleMethods(level.console, bots);
		std::string out, errors;
		for (const std::string& script : world::templateScripts(level.files, "Objects/", true)) {
			if (script.size() > 3 && script.compare(script.size() - 3, 3, ".ai") == 0) level.console.run(script, {}, out);
		}
		CHECK(level.console.run("AI/AIBehaviours.ai", {}, out) && level.console.run("AI/AIDefault.ai", {}, out));
		game::BotManager autoControllers(*level.world, bots);
		game::GameLogic logic;
		logic.mapSize = 48;
		game::ServerSettings settings;
		settings.gameMode = "gpm_ti";
		settings.mapName = "Bridge_at_Remagen";
		game::ScriptBridge bridge(*level.world, logic, settings, mod);
		script::ScriptHost host(bridge, {std::string(gameDir) + "/python", std::string(gameDir) + "/" + mod + "/python"},
			[&errors](const std::string& line) {
				if (line.compare(0, 7, "stderr:") == 0) errors += line + "\n";
			});
		level.sink = [&host](const std::string& event, const game::ScriptArgs& args) { host.raise(event, args); };
		logic.setEventSink(level.sink);
		bridge.events = level.sink;
		uint32_t craft = 0;
		int shooter = -1, ticks = 0, hitAt = 0; // the gunner's last hit
		size_t seen = 0;
		const auto left = [&] { return craft && level.objects.find(craft) ? level.world->hitPoints(craft) : 0.0f; };
		const auto airborne = [&](int player) {
			return std::count_if(level.world->projectiles().begin(), level.world->projectiles().end(),
				[&](const game::Projectile& p) { return p.alive && p.player == player; });
		};
		level.afterTick = [&] {
			++ticks;
			logic.tick(1.0f / 30);
			host.update();
			if (left() > 0) level.world->setBodyVelocity(craft, {});
		};
		level.world->startRound();
		logic.startRound();
		CHECK(host.startGameMode("gpm_ti"));
		host.setGameStatus(game::GameStatus::PreGame);
		host.setGameStatus(game::GameStatus::Playing);
		level.run(0.5f);
		const auto info = [&](int id) {
			game::GameWorld::PlayerInfo p;
			CHECK(level.world->playerInfo(id, p));
			return p;
		};
		const uint32_t titan = level.world->titanOf(1);
		const auto seats = level.world->vehicleSeats(titan);
		const auto aa = std::find_if(seats.begin(), seats.end(), [](const auto& s) { return s.name.find("aacannon") != std::string::npos; });
		CHECK(aa != seats.end());
		if (aa == seats.end()) return;
		const int seat = static_cast<int>(aa - seats.begin());
		const auto silence = [&](int team, int keep) {
			for (const auto& part : level.world->titanParts(team)) {
				if (part.kind == game::GameWorld::TitanPartInfo::Gun && part.seat != keep) level.world->applyDamage(part.id, 1e6f);
			}
		};
		silence(1, seat), silence(2, -1);
		// At the console, then in the AA gun's seat.
		shooter = level.world->addPlayer("TitanGunner", 1, false);
		CHECK(level.world->spawnSoldier(shooter));
		CHECK(level.world->setSoldierPosition(info(shooter).soldier, level.titan(1)->position + physics::Vec3 {0, 11, -30}));
		physics::Vec3 entry, eye;
		float radius = 0, yaw = 0, pitch = 0;
		int first = -1;
		CHECK(level.world->titanGunEntry(shooter, entry, radius, first));
		CHECK(level.world->setSoldierPosition(info(shooter).soldier, entry - physics::Vec3 {0, 1, 0}));
		game::SoldierInput use, change;
		use.use = true;
		change.switchSeat = seat + 1;
		for (const auto& in : {use, change, game::SoldierInput {}}) {
			level.world->setInput(shooter, in);
			level.run(0.1f);
		}
		CHECK(info(shooter).vehicle == titan && info(shooter).seat == seat);
		// The gunship 130 m out over the gun's arc, both seats taken.
		physics::Mat3 hull;
		CHECK(level.world->gunFrame(titan, seat, eye, hull) && level.world->gunAim(titan, seat, yaw, pitch));
		const float side = (std::isfinite(aa->minYaw) ? aa->frameYaw + (aa->minYaw + aa->maxYaw) / 2 + 10 : yaw + 40) / 57.29578f;
		const float up = 15 / 57.29578f;
		const physics::Vec3 where = eye + hull.transform({std::sin(side) * std::cos(up), std::sin(up), std::cos(side) * std::cos(up)}) * 130;
		world::Object* o = level.objects.create(level.templates.find("us_ag"), {where.x, where.y, where.z});
		CHECK(o != nullptr);
		if (!o) return;
		o->setTeam(2);
		craft = o->id();
		level.run(1 / 30.0f);
		const int crew[] = {level.world->addPlayer("Pilot", 2, false), level.world->addPlayer("AirGunner", 2, false)};
		for (const int id : crew) {
			CHECK(level.world->spawnSoldier(id) && level.world->entryPoint(craft, entry));
			CHECK(level.world->setSoldierPosition(info(id).soldier, {entry.x, entry.y - 1, entry.z}));
			level.world->setInput(id, use);
			level.run(1 / 30.0f);
			level.world->setInput(id, {});
			level.run(1 / 30.0f);
			CHECK(info(id).vehicle == craft);
		}
		// The gunner leads the gun on to it as a mouse does and shoots.
		float look = 0;
		for (int i = 0; i < 60 * 30 && left() > 800; ++i) {
			CHECK(level.world->gunFrame(titan, seat, eye, hull) && level.world->gunAim(titan, seat, yaw, pitch));
			const physics::Vec3 d = hull.untransform(physics::Vec3 {o->position().x, o->position().y, o->position().z} - eye);
			const float dy = std::remainder(std::atan2(d.x, d.z) * 57.29578f - yaw, 360.0f);
			const float dp = std::atan2(d.y, std::sqrt(d.x * d.x + d.z * d.z)) * 57.29578f - aa->restPitch - pitch;
			look += 0.5f * dp;
			game::SoldierInput in;
			in.turn = 0.5f * dy;
			in.aimPitch = look;
			in.fire = std::fabs(dy) < 0.5f && std::fabs(dp) < 0.5f;
			level.world->setInput(shooter, in);
			const float before = left();
			level.run(1 / 30.0f);
			if (left() < before) hitAt = ticks;
		}
		level.world->setInput(shooter, byAuto ? use : game::SoldierInput {});
		// Every round of his in, then (he has got up) one of the auto controller's.
		for (int i = 0; i < 90 && left() > 0 && airborne(shooter) > 0; ++i) {
			const float before = left();
			level.run(1 / 30.0f);
			level.world->setInput(shooter, {});
			if (left() < before) hitAt = ticks;
		}
		if (byAuto) {
			CHECK(info(shooter).vehicle != titan);
			const float whole = left();
			for (int i = 0; i < 60 && left() == whole; ++i) level.run(1 / 30.0f);
			CHECK(left() < whole);
			silence(1, -1);
			for (int i = 0; i < 30 && airborne(-1) > 0; ++i) level.run(1 / 30.0f);
		}
		CHECK(airborne(-1) + airborne(shooter) == 0 && left() > 101); // nothing but the fire from here
		level.world->setHitPoints(craft, byAuto ? 10.0f : 60.0f); // one burn's worth; four's
		const float ceased = left();
		CHECK(ceased > 0);
		for (int i = 0; i < 20 * 30 && left() > 0; ++i) level.run(1 / 30.0f);
		const float gap = static_cast<float>(ticks - hitAt) / 30;
		const auto p = info(shooter);
		const auto score = [&](const char* key) {
			const auto v = bridge.playerScore(shooter, key);
			return v.kind == game::ScriptValue::Kind::Float ? v.f : static_cast<double>(v.i);
		};
		std::fprintf(stderr, "  %s: left at %g, dead %.2f s after his last hit; killers %d %d; his kills %d, score %g, skill %g\n",
			byAuto ? "auto controller last" : "gunner last", ceased, gap, info(crew[0]).killer, info(crew[1]).killer, p.kills, score("score"),
			score("skillScore"));
		CHECK(left() <= 0 && (byAuto ? gap < 2 : gap > 2));
		for (const int id : crew) CHECK(!info(id).alive && info(id).deaths == 1 && info(id).killer == (byAuto ? -1 : shooter));
		CHECK(p.kills == (byAuto ? 0 : 2) && p.teamKills == 0);
		CHECK(score("skillScore") == (byAuto ? 0 : 2) && (score("score") > 0) == !byAuto);
		if (!errors.empty()) std::fprintf(stderr, "%s", errors.c_str());
		CHECK(errors.empty());
	}
}
