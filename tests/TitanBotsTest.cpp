#include "AI/NavMesh.h"
#include "Game/Bots.h"
#include "Game/GameLogic.h"
#include "GunEars.h"
#include "Main/HostedGame.h"
#include "Main/RemoteGuns.h"
#include "Net/GameClient.h"
#include "TitanLevel.h"
#include "World/TemplateFiles.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <set>
#include <thread>
#include <vector>

using namespace dice::hfe;
using titantest::TitanLevel;

namespace {

void loadAircraftAi(TitanLevel& level, game::BotSettings& settings)
{
	game::registerBotConsoleMethods(level.console, settings);
	std::string out;
	CHECK(level.console.run("AI/AIBehaviours.ai", {}, out));
	CHECK(level.console.run("AI/AIDefault.ai", {}, out));
	for (const std::string& script : world::templateScripts(level.files, "Objects/", true)) {
		if (script.size() > 3 && script.compare(script.size() - 3, 3, ".ai") == 0) {
			level.console.run(script, {}, out);
		}
	}
}

} // namespace

// enhanced.botTitan: bots aboard walk from the spawn room to half their
// Titan's guns, but never to a hub that names an auto controller (all of
// Project Remaster's), which the controller keeps.
TEST(Titan_BotsReachGunConsolesFromSpawnRoom)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		TitanLevel level(gameDir, "Bridge_at_Remagen", 48, true, mod);
		CHECK(level.loaded);
		if (!level.loaded) continue;
		game::BotSettings settings;
		const bool enhanced = true;
		settings.enhanced = &enhanced;
		settings.botTitan = &enhanced;
		game::BotManager bots(*level.world, settings);
		level.afterTick = [&] { bots.update(1 / 30.0f); };
		std::map<int, std::vector<int>> crews;
		for (int team : {1, 2}) {
			const auto* titan = level.titan(team);
			CHECK(titan != nullptr);
			if (!titan) continue;
			for (int i = 0; i < 6; ++i) {
				const int id = level.world->addPlayer("Crew" + std::to_string(team) + std::to_string(i), team, true);
				CHECK(level.world->spawnSoldier(id));
				game::GameWorld::PlayerInfo info;
				CHECK(level.world->playerInfo(id, info));
				CHECK(level.world->setSoldierPosition(info.soldier,
					level.world->titanToWorld(titan->object, {static_cast<float>(i * 3) - 7.5f, 11.5f, -40})));
				crews[team].push_back(id);
			}
		}
		level.run(40);
		for (const auto& [team, crew] : crews) {
			const uint32_t titan = level.world->titanOf(team);
			int gunners = 0;
			for (int id : crew) {
				game::GameWorld::PlayerInfo info;
				CHECK(level.world->playerInfo(id, info));
				gunners += info.vehicle == titan;
			}
			std::fprintf(stderr, "  %s team %d: %d of 6 bots manning guns\n", mod, team, gunners);
			// Remaster's hubs all name an auto controller, which keeps them: no bot walks to one.
			CHECK(gunners == (std::strstr(mod, "Remaster") ? 0 : 3));
		}
	}
}

// enhanced.botTitan: bots aboard their Titan crew its deck gunship and fly
// it off, and fly its transport to a silo with riders who drop in pods. The
// same round runs for each half of the checks (a test each, below): the
// gunship's, and the transport's and its pods'.
// Bots on the deck: half the Titan's guns take three, the gunship a pilot and
// a gunner, the transport a pilot and its two gunners; the pods need a
// passenger after those. Which bots win which seat is a race, so the crew
// holds more than the seats ahead of the pods (an arrangement that leaves
// the gunner seats short of the pod seat is as valid as any other).
constexpr int kDeckBots = 12;

static void botsFlyDeckAircraftFromTitan(const bool gunship)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		TitanLevel level(gameDir, "Bridge_at_Remagen", 48, true, mod);
		CHECK(level.loaded);
		if (!level.loaded) continue;
		// The shipped AI scripts, as main runs them: the deck aircraft are
		// known as aircraft by their AI templates.
		game::BotSettings settings;
		loadAircraftAi(level, settings);
		settings.maxBots = 2 * kDeckBots; // the default 16 would leave the second team's crew unmanaged
		settings.viewDistance = 300; // No level fog is loaded by this fixture.
		const bool enhanced = true;
		settings.enhanced = &enhanced;
		settings.botTitan = &enhanced;
		game::BotManager bots(*level.world, settings);
		struct Team {
			uint32_t gunship = 0, transport = 0;
			std::vector<int> crew;
			bool gunshipFlown = false, transportFlown = false, normalFlight = false, restartedSortie = false;
			bool spawnChecked = false, spawnedInFlight = false;
			int pilot = -1, normalTicks = 0, supportHoldTicks = 0, supportAboard = 0;
			bool supporting = false;
			int maxRiders = 0, drops = 0;
			uint32_t gunShots = 0;
			physics::Vec3 supportAt;
			bool supportStarted = false, supportHeld = false, repositioned = false, gunnersRetained = false;
			std::map<int, bool> rode;
			// A crew bot not in it, killed once the transport has dropped its riders (seats free), respawns in it
			// (a mobile spawn point), is flown to a silo again and drops.
			int late = -1, lateSeat = -1;
			bool lateKilled = false, lateInTransport = false, lateDropped = false;
			physics::Vec3 parkedAt;
			float seatedAt = -1, offDeckAt = -1; // its pilot in; 30 m from where it was parked
		};
		std::map<int, Team> teams;
		for (int team : {1, 2}) {
			const auto* titan = level.titan(team);
			CHECK(titan != nullptr);
			if (!titan) continue;
			Team& t = teams[team];
			for (const auto& v : level.world->vehicleList()) {
				const physics::Vec3 l = level.world->titanToLocal(titan->object, v.position);
				const auto* o = level.world->objects().find(v.object);
				if (!o || !o->objectTemplate() || std::abs(l.x) > 40 || std::abs(l.z) > 100 || std::abs(l.y) > 30) continue;
				const std::string& name = o->objectTemplate()->name();
				(name.find("_ag") != std::string::npos ? t.gunship : t.transport) = v.object;
			}
			CHECK(t.gunship && t.transport);
			for (const auto& v : level.world->vehicleList()) {
				if (v.object == t.transport) t.parkedAt = v.position;
			}
			for (int i = 0; i < kDeckBots; ++i) {
				const int id = level.world->addPlayer("Air" + std::to_string(team) + std::to_string(i), team, true);
				CHECK(level.world->spawnSoldier(id));
				game::GameWorld::PlayerInfo info;
				CHECK(level.world->playerInfo(id, info));
				CHECK(level.world->setSoldierPosition(info.soldier,
					level.world->titanToWorld(titan->object, {(static_cast<float>(i) - (kDeckBots - 1) / 2.0f) * 1.6f, 11.5f, -40.0f})));
				t.crew.push_back(id);
			}
		}
		for (const auto& silo : level.world->missileSilos()) {
			for (int team : {1, 2}) {
				const int id = level.world->addPlayer("Target" + std::to_string(team) + std::to_string(silo.controlPoint), team, false);
				CHECK(level.world->spawnSoldier(id));
				game::GameWorld::PlayerInfo info;
				CHECK(level.world->playerInfo(id, info));
				CHECK(level.world->setSoldierPosition(info.soldier, silo.position + physics::Vec3 {10.0f * team, 0, 0}));
			}
		}
		if (!gunship) {
			// The transport's half: two players hold the gunship's seats. Of
			// the eight bots three take the Titan's guns (half of them) and
			// the gunship's gunner goes before the transport's riders
			// (titanAircraft), so a gunship crewed by bots leaves the
			// transport two riders, in the gunner seats it keeps on board: no
			// pod, unless the gunship happened to take off before its gunner
			// reached it.
			for (auto& [team, t] : teams) {
				for (int seat = 0; seat < 2; ++seat) {
					const int id = level.world->addPlayer("Gunship" + std::to_string(team) + std::to_string(seat), team, false);
					CHECK(level.world->spawnSoldier(id));
					game::GameWorld::PlayerInfo info;
					physics::Vec3 entry;
					CHECK(level.world->playerInfo(id, info) && level.world->entryPoint(t.gunship, entry));
					CHECK(level.world->setSoldierPosition(info.soldier, entry));
					game::SoldierInput use;
					use.use = true;
					level.world->setInput(id, use);
					level.run(1 / 30.0f);
					level.world->setInput(id, {});
					level.run(1 / 30.0f);
					CHECK(level.world->playerInfo(id, info) && info.vehicle == t.gunship && info.seat == seat);
				}
			}
		}
		bool departed[3] = {};
		float now = 0;
		level.afterTick = [&] {
			bots.update(1 / 30.0f);
			now += 1 / 30.0f;
			for (auto& [team, t] : teams) {
				const auto* titan = level.titan(team);
				if (!titan) continue;
				int riders = 0;
				bool gunshipPiloted = false, transportPiloted = false;
				for (int id : t.crew) {
					game::GameWorld::PlayerInfo info;
					if (!level.world->playerInfo(id, info)) continue;
					gunshipPiloted = gunshipPiloted || (info.vehicle == t.gunship && info.seat == 0);
					if (info.vehicle == t.transport && info.seat == 0) {
						transportPiloted = true;
						if (t.pilot < 0) t.pilot = id;
					}
					riders += info.vehicle == t.transport && info.seat > 0;
					if (info.vehicle == t.transport && info.seat > 0) {
						t.gunShots = std::max(t.gunShots, info.gunShots);
					}
					t.rode[id] = t.rode[id] || (info.vehicle == t.transport && info.seat > 0);
					if (t.rode[id] && level.world->ridingPod(id) && departed[team]) {
						++t.drops;
						t.rode[id] = false;
					}
				}
				if (transportPiloted && t.seatedAt < 0) t.seatedAt = now;
				game::GameWorld::PlayerInfo late;
				if (t.supportStarted && !t.lateKilled) {
					for (int id : t.crew) {
						if (t.late < 0 && level.world->playerInfo(id, late) && late.alive && late.vehicle != t.transport) {
							t.late = id;
							level.world->suicide(late.soldier);
							t.lateKilled = true;
						}
					}
				} else if (t.lateKilled && level.world->playerInfo(t.late, late)) {
					if (!t.lateInTransport && late.alive && late.vehicle == t.transport) t.lateSeat = late.seat;
					t.lateInTransport = t.lateInTransport || (late.alive && late.vehicle == t.transport);
					// Out mid-air: its pod, or a parachute where something under the hull keeps the pod in (launchPod's room).
					t.lateDropped = t.lateDropped || (t.lateInTransport && late.alive && late.vehicle != t.transport
						&& late.position.y - level.world->terrainHeight(late.position.x, late.position.z) > 20);
				}
				for (const auto& v : level.world->vehicleList()) {
					const float away = std::sqrt(std::pow(v.position.x - titan->position.x, 2.0f) + std::pow(v.position.z - titan->position.z, 2.0f));
					if (v.object == t.transport && t.seatedAt >= 0 && t.offDeckAt < 0
						&& std::pow(v.position.x - t.parkedAt.x, 2.0f) + std::pow(v.position.z - t.parkedAt.z, 2.0f) > 30 * 30) {
						t.offDeckAt = now;
					}
					if (v.object == t.gunship && gunshipPiloted && away > 250) t.gunshipFlown = true;
					if (v.object == t.transport && transportPiloted && away > 250) {
						t.transportFlown = true;
						departed[team] = true;
					}
					if (v.object == t.transport && transportPiloted && departed[team] && t.drops > 0) {
						game::GameWorld::PlayerInfo pilot;
						if (level.world->playerInfo(t.pilot, pilot) && pilot.vehicle == t.transport && pilot.seat == 0) {
							const bool sortie = bots.behaviour(t.pilot) == "TitanSortie";
							const auto seated = level.world->vehicleOccupants(t.transport);
							const int aboard = static_cast<int>(std::count_if(seated.begin() + (seated.empty() ? 0 : 1), seated.end(), [](int p) { return p >= 0; }));
							// Back to a silo after 30 ticks of other flight only for riders more than it kept on the
							// support leg (the late bot, the reinforcement).
							if (sortie && t.normalTicks >= 30 && aboard <= t.supportAboard) t.restartedSortie = true;
							t.normalTicks = sortie ? 0 : t.normalTicks + 1;
							if (t.normalTicks >= 30) t.normalFlight = true;
							const bool support = bots.behaviour(t.pilot) == "TitanSupport";
							t.supportAboard = support && t.supporting ? std::min(t.supportAboard, aboard) : support ? aboard : t.supportAboard;
							t.supporting = support;
							if (support) {
								t.gunnersRetained = t.gunnersRetained || riders >= 2;
								if (!t.supportStarted) {
									t.supportStarted = true;
								}
								if (!t.supportHeld) {
									bool atStation = false;
									for (const auto& silo : level.world->missileSilos()) {
										for (int phase = 0; phase < 8; ++phase) {
											const float angle = phase * 0.78539816f;
											const physics::Vec3 station = silo.position
												+ physics::Vec3 {150 * std::sin(angle), 0, 150 * std::cos(angle)};
											const physics::Vec3 delta = v.position - station;
											atStation = atStation || delta.x * delta.x + delta.z * delta.z < 40 * 40;
										}
									}
									t.supportHoldTicks = atStation ? t.supportHoldTicks + 1 : 0;
									if (t.supportHoldTicks >= 90) {
										t.supportHeld = true;
										t.supportAt = v.position;
									}
								} else {
									const physics::Vec3 delta = v.position - t.supportAt;
									t.repositioned = t.repositioned || delta.x * delta.x + delta.z * delta.z > 150 * 150;
								}
							}
							if (t.normalFlight && !t.spawnChecked) {
								t.spawnChecked = true;
								const auto available = level.world->spawnVehicles(team);
								if (std::find(available.begin(), available.end(), t.transport) != available.end()) {
									const int reinforcement = level.world->addPlayer("Reinforcement" + std::to_string(team), team, false);
									level.world->setSpawnVehicle(reinforcement, t.transport);
									game::GameWorld::PlayerInfo spawned;
									t.spawnedInFlight = level.world->spawnSoldier(reinforcement)
										&& level.world->playerInfo(reinforcement, spawned) && spawned.vehicle == t.transport;
								}
							}
						}
					}
				}
				t.maxRiders = std::max(t.maxRiders, departed[team] ? t.maxRiders : riders);
			}
		};
		// Up to four minutes; done once both teams have reached everything this
		// half checks below.
		const float ran = level.runUntil(240, [&] {
			if (teams.size() < 2) return false;
			for (const auto& [team, t] : teams) {
				const bool done = gunship ? t.gunshipFlown
					: t.transportFlown && t.maxRiders >= 1 && t.drops >= 1 && t.normalFlight && t.supportStarted && t.supportHeld
						&& t.repositioned && t.gunnersRetained && t.gunShots > 0 && t.spawnedInFlight && t.lateDropped;
				if (!done) return false;
			}
			return true;
		});
		std::fprintf(stderr, "  %s: %.0f s\n", mod, ran);
		for (const auto& [team, t] : teams) {
			std::fprintf(stderr, "  %s team %d: gunship flown %d, transport flown %d with up to %d riders, %d pod drops, support %d, held %d (%d ticks), repositioned %d, retained gunners %d, %u gun rounds, restarted %d, mobile spawn %d, off the deck %.1f s after its pilot sat, late bot respawned in it %d (seat %d) and dropped %d\n",
				mod, team, t.gunshipFlown, t.transportFlown, t.maxRiders, t.drops, t.normalFlight, t.supportHeld, t.supportHoldTicks, t.repositioned, t.gunnersRetained, t.gunShots, t.restartedSortie, t.spawnedInFlight,
				t.offDeckAt - t.seatedAt, t.lateInTransport, t.lateSeat, t.lateDropped);
			if (gunship) {
				CHECK(t.gunshipFlown);
				continue;
			}
			CHECK(t.transportFlown);
			CHECK(t.maxRiders >= 1);
			CHECK(t.drops >= 1);
			CHECK(t.normalFlight);
			CHECK(t.supportStarted && t.supportHeld && t.repositioned);
			CHECK(t.gunnersRetained);
			CHECK(t.gunShots > 0);
			CHECK(!t.restartedSortie);
			CHECK(t.spawnedInFlight);
			CHECK(t.lateInTransport && t.lateDropped);
			CHECK(t.offDeckAt > t.seatedAt && t.offDeckAt - t.seatedAt < 10); // a mobile spawn point: 3 s once a rider is in, and its take-off
		}
	}
}

TEST(Titan_BotsFlyDeckAircraftFromTitan_Gunship) { botsFlyDeckAircraftFromTitan(true); }
TEST(Titan_BotsFlyDeckAircraftFromTitan_TransportAndPods) { botsFlyDeckAircraftFromTitan(false); }

// A bot that takes a seat over the drop silo less than a second before its next exit press waits for the pod
// (0x004bda00 fires it only after a second in the seat), else it would leave on foot and sit back in for good.
TEST(Titan_BotRiderWaitsForItsPod)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		TitanLevel level(gameDir, "Bridge_at_Remagen", 48, true, mod);
		CHECK(level.loaded);
		if (!level.loaded) continue;
		game::BotSettings settings;
		loadAircraftAi(level, settings);
		const bool enhanced = true;
		settings.enhanced = &enhanced;
		settings.botTitan = &enhanced;
		game::BotManager bots(*level.world, settings);
		const auto board = [&](const std::string& name, int team, uint32_t transport) {
			const int id = level.world->addPlayer(name, team, true);
			level.world->setSpawnVehicle(id, transport);
			game::GameWorld::PlayerInfo info;
			CHECK(level.world->spawnSoldier(id) && level.world->playerInfo(id, info) && info.vehicle == transport);
			return id;
		};
		struct Flight { uint32_t transport = 0; int pilot = -1, first = -1, rider = -1; float satAt = 0, outAt = -1; bool pod = false; };
		std::map<int, Flight> flights;
		for (int team : {1, 2}) {
			const auto* titan = level.titan(team);
			CHECK(titan != nullptr);
			if (!titan) continue;
			Flight& flight = flights[team];
			for (const auto& v : level.world->vehicleList()) {
				world::Object* object = level.objects.find(v.object);
				if (!object || !object->objectTemplate()) continue;
				const std::string& name = object->objectTemplate()->name();
				const physics::Vec3 local = level.world->titanToLocal(titan->object, v.position);
				if ((name == "as_at_spawn" || name == "eu_at_spawn") && std::abs(local.x) < 40
					&& std::abs(local.z) < 100 && std::abs(local.y) < 30) {
					flight.transport = v.object;
					object->setTeam(team);
					break;
				}
			}
			CHECK(flight.transport != 0);
			if (!flight.transport) continue;
			flight.pilot = board("Pilot" + std::to_string(team), team, flight.transport);
			for (const char* gunner : {"Left", "Right"}) {
				board(gunner + std::to_string(team), team, flight.transport); // the gunners stay in
			}
			flight.first = board("First" + std::to_string(team), team, flight.transport);
		}
		float now = 0; // the bots' clock: they press exit in its seconds' first tenth
		level.afterTick = [&] {
			bots.update(1 / 30.0f);
			now += 1 / 30.0f;
			for (auto& [team, flight] : flights) {
				game::GameWorld::PlayerInfo info;
				// The first rider's drop shows the transport is over its silo; the other one sits down 0.5 s before a press.
				if (flight.rider < 0 && level.world->ridingPod(flight.first)) {
					flight.first = -1;
				}
				if (flight.rider < 0 && flight.first < 0 && std::abs(std::fmod(now, 1.0f) - 0.5f) < 0.02f) {
					flight.rider = board("Rider" + std::to_string(team), team, flight.transport);
					flight.satAt = now;
				} else if (flight.rider >= 0 && flight.outAt < 0 && level.world->playerInfo(flight.rider, info)
					&& info.vehicle != flight.transport) {
					flight.outAt = now;
					flight.pod = level.world->ridingPod(flight.rider);
				}
			}
		};
		level.runUntil(60, [&] {
			return std::all_of(flights.begin(), flights.end(), [](const auto& f) { return f.second.outAt >= 0; });
		});
		CHECK(flights.size() == 2);
		for (const auto& [team, flight] : flights) {
			std::fprintf(stderr, "  %s team %d: sat %.2f s, out after %.2f s, in a pod %d\n", mod, team, flight.satAt, flight.outAt - flight.satAt, flight.pod);
			CHECK(flight.outAt >= 0);
			CHECK(flight.outAt - flight.satAt > 1);
			CHECK(flight.pod);
		}
	}
}

// Air transports away from the deck, even near a Titan, are not deck sorties.
TEST(Titan_BotsLeaveOtherTransportsToOrdinaryAi)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		TitanLevel level(gameDir, "Bridge_at_Remagen", 48, true, mod);
		CHECK(level.loaded);
		if (!level.loaded) continue;
		game::BotSettings settings;
		loadAircraftAi(level, settings);
		const bool enhanced = true;
		settings.enhanced = &enhanced;
		settings.botTitan = &enhanced;
		game::BotManager bots(*level.world, settings);
		struct Crew { int team = 0, pilot = -1, rider = -1; bool nearTitan = false, pilotSortie = false, riderSortie = false; };
		std::vector<Crew> crews;
		for (int team : {1, 2}) {
			const auto* titan = level.titan(team);
			CHECK(titan != nullptr);
			if (!titan) continue;
			const float distance = std::sqrt(titan->position.x * titan->position.x + titan->position.z * titan->position.z);
			const float x = titan->position.x - titan->position.x / distance * 500;
			const float z = titan->position.z - titan->position.z / distance * 500;
			world::ObjectTemplate* transport = level.templates.find(team == 1 ? "as_at_spawn" : "eu_at_spawn");
			CHECK(transport != nullptr);
			if (!transport) continue;
			for (bool nearTitan : {false, true}) {
				const physics::Vec3 at = nearTitan ? level.world->titanToWorld(titan->object, {130, 25, 0})
					: physics::Vec3 {x, level.world->terrainHeight(x, z) + 3, z};
				if (nearTitan) {
					float fraction = 1;
					CHECK(!level.world->titanLocalRay(titan->object, team, {130, 26, 0}, {130, 13, 0}, fraction));
				}
				world::Object* vehicle = level.objects.create(transport, {at.x, at.y, at.z});
				CHECK(vehicle != nullptr);
				if (!vehicle) continue;
				vehicle->setTeam(team);
				level.run(1 / 30.0f);
				Crew& crew = crews.emplace_back();
				crew.team = team;
				crew.nearTitan = nearTitan;
				for (int seat = 0; seat < 2; ++seat) {
					const int id = level.world->addPlayer("Ground" + std::to_string(team) + std::to_string(nearTitan) + std::to_string(seat), team, true);
					level.world->setSpawnVehicle(id, vehicle->id());
					CHECK(level.world->spawnSoldier(id));
					game::GameWorld::PlayerInfo info;
					CHECK(level.world->playerInfo(id, info) && info.vehicle == vehicle->id() && info.seat == seat);
					(seat == 0 ? crew.pilot : crew.rider) = id;
				}
			}
		}
		level.afterTick = [&] {
			bots.update(1 / 30.0f);
			for (auto& crew : crews) {
				crew.pilotSortie = crew.pilotSortie || bots.behaviour(crew.pilot) == "TitanSortie";
				crew.riderSortie = crew.riderSortie || bots.behaviour(crew.rider) == "TitanSortie";
			}
		};
		level.run(3);
		for (const auto& crew : crews) {
			std::fprintf(stderr, "  %s team %d %s: pilot sortie %d, rider sortie %d\n",
				mod, crew.team, crew.nearTitan ? "near Titan" : "ground", crew.pilotSortie, crew.riderSortie);
			CHECK(!crew.pilotSortie);
			CHECK(!crew.riderSortie);
		}
	}
}

// Even without riders, a deck transport can deploy as a mobile spawn point.
TEST(Titan_BotsDeployEmptyDeckTransport)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		TitanLevel level(gameDir, "Bridge_at_Remagen", 48, true, mod);
		CHECK(level.loaded);
		if (!level.loaded) continue;
		game::BotSettings settings;
		loadAircraftAi(level, settings);
		const bool enhanced = true;
		settings.enhanced = &enhanced;
		settings.botTitan = &enhanced;
		game::BotManager bots(*level.world, settings);
		struct Flight {
			uint32_t transport = 0;
			int pilot = -1, normalAfterRestoreTicks = 0;
			bool departed = false, shieldLowered = false, boardingFlight = false, shieldRestored = false;
			bool shieldRaised = false, resumedSortie = false;
		};
		std::map<int, Flight> flights;
		for (int team : {1, 2}) {
			const auto* titan = level.titan(team);
			CHECK(titan != nullptr);
			if (!titan) continue;
			Flight& flight = flights[team];
			for (const auto& v : level.world->vehicleList()) {
				world::Object* object = level.objects.find(v.object);
				if (!object || !object->objectTemplate()) continue;
				const std::string& name = object->objectTemplate()->name();
				const physics::Vec3 local = level.world->titanToLocal(titan->object, v.position);
				if ((name == "as_at_spawn" || name == "eu_at_spawn") && std::abs(local.x) < 40
					&& std::abs(local.z) < 100 && std::abs(local.y) < 30) {
					flight.transport = v.object;
					object->setTeam(team);
					break;
				}
			}
			CHECK(flight.transport != 0);
			if (!flight.transport) continue;
			flight.pilot = level.world->addPlayer("EmptyPilot" + std::to_string(team), team, true);
			level.world->setSpawnVehicle(flight.pilot, flight.transport);
			CHECK(level.world->spawnSoldier(flight.pilot));
			game::GameWorld::PlayerInfo info;
			CHECK(level.world->playerInfo(flight.pilot, info) && info.vehicle == flight.transport && info.seat == 0);
		}
		level.afterTick = [&] {
			bots.update(1 / 30.0f);
			for (auto& [team, flight] : flights) {
				game::GameWorld::PlayerInfo pilot;
				const auto* titan = level.titan(team);
				if (!titan || !level.world->playerInfo(flight.pilot, pilot) || pilot.vehicle != flight.transport || pilot.seat != 0) continue;
				const physics::Vec3 delta = pilot.position - titan->position;
				const float distance2 = delta.x * delta.x + delta.z * delta.z;
				flight.departed = flight.departed || distance2 > 250 * 250;
				if (distance2 > 150 * 150 && bots.behaviour(flight.pilot) == "TitanSortie" && !flight.shieldLowered) {
					const auto* enemy = level.titan(3 - team);
					if (enemy) {
						level.world->setHitPoints(enemy->object, enemy->maxHitPoints * 0.59f);
						flight.shieldLowered = true;
					}
				}
				flight.boardingFlight = flight.boardingFlight
					|| (flight.shieldLowered && bots.behaviour(flight.pilot) == "TitanFly");
				if (flight.boardingFlight && !flight.shieldRestored) {
					const auto* enemy = level.titan(3 - team);
					if (enemy) {
						level.world->setHitPoints(enemy->object, enemy->maxHitPoints);
						flight.shieldRestored = true;
					}
				}
				const auto* enemy = level.titan(3 - team);
				if (flight.shieldRestored && enemy && enemy->shield) {
					flight.shieldRaised = true;
					const bool sortie = bots.behaviour(flight.pilot) == "TitanSortie";
					flight.resumedSortie = flight.resumedSortie || sortie;
					flight.normalAfterRestoreTicks = sortie ? 0 : flight.normalAfterRestoreTicks + 1;
				}
			}
		};
		level.run(120);
		for (const auto& [team, flight] : flights) {
			std::fprintf(stderr, "  %s team %d: empty transport departed %d, shield-down boarding %d, resumed old sortie %d\n",
				mod, team, flight.departed, flight.boardingFlight, flight.resumedSortie);
			CHECK(flight.departed);
			CHECK(flight.boardingFlight);
			CHECK(flight.shieldRaised && flight.normalAfterRestoreTicks >= 30 && !flight.resumedSortie);
		}
	}
}

// A boarder on a ledge of the enemy's hull with no way to a console (the
// side skirt below the EU Titan's deck edge) leaves the Titan instead of
// standing there under the ordinary AI.
TEST(Titan_BotsLeaveStrandedHullLedge)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		TitanLevel level(gameDir, "Bridge_at_Remagen", 48, true, mod);
		CHECK(level.loaded);
		if (!level.loaded) continue;
		game::BotSettings settings;
		const bool enhanced = true;
		settings.enhanced = &enhanced;
		settings.botTitan = &enhanced;
		game::BotManager bots(*level.world, settings);
		const auto* titan = level.titan(2);
		CHECK(titan != nullptr);
		if (!titan) continue;
		const uint32_t object = titan->object;
		const int id = level.world->addPlayer("Stranded", 1, true);
		CHECK(level.world->spawnSoldier(id));
		game::GameWorld::PlayerInfo info;
		CHECK(level.world->playerInfo(id, info));
		CHECK(level.world->setSoldierPosition(info.soldier, level.world->titanToWorld(object, {-30, 3.5f, -19.5f})));
		bool left = false;
		level.afterTick = [&] {
			bots.update(1 / 30.0f);
			left = left || bots.behaviour(id) == "TitanLeave";
		};
		level.run(30);
		CHECK(level.world->playerInfo(id, info));
		const physics::Vec3 local = level.world->titanToLocal(object, info.position);
		std::fprintf(stderr, "  %s: TitanLeave %d, now local %.1f %.1f %.1f alive %d\n", mod, left, local.x, local.y, local.z, info.alive);
		CHECK(left);
		CHECK(!info.alive || local.y < -5 || std::abs(local.x) > 40);
	}
}

// The same ledge under its own Titan's deck edge (a defender drops onto it
// hunting a boarder; a drop is one way): it leaves too, where the gun, crew
// and pod walks would hold it there. A bot on the deck does not.
TEST(Titan_BotsLeaveOwnTitanHullLedge)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		TitanLevel level(gameDir, "Bridge_at_Remagen", 48, true, mod);
		CHECK(level.loaded);
		if (!level.loaded) continue;
		game::BotSettings settings;
		const bool enhanced = true;
		settings.enhanced = &enhanced;
		settings.botTitan = &enhanced;
		game::BotManager bots(*level.world, settings);
		const auto* titan = level.titan(2);
		CHECK(titan != nullptr);
		if (!titan) continue;
		const uint32_t object = titan->object;
		int ids[2] = {};
		const physics::Vec3 at[2] = {{-30, 3.5f, -19.5f}, {0, 11.5f, -40}};
		for (int i = 0; i < 2; ++i) {
			ids[i] = level.world->addPlayer(i ? "OnDeck" : "OnLedge", 2, true);
			CHECK(level.world->spawnSoldier(ids[i]));
			game::GameWorld::PlayerInfo info;
			CHECK(level.world->playerInfo(ids[i], info));
			CHECK(level.world->setSoldierPosition(info.soldier, level.world->titanToWorld(object, at[i])));
		}
		bool left[2] = {};
		level.afterTick = [&] {
			bots.update(1 / 30.0f);
			for (int i = 0; i < 2; ++i) left[i] = left[i] || bots.behaviour(ids[i]) == "TitanLeave";
		};
		level.run(30);
		game::GameWorld::PlayerInfo info;
		CHECK(level.world->playerInfo(ids[0], info));
		const physics::Vec3 local = level.world->titanToLocal(object, info.position);
		std::fprintf(stderr, "  %s: ledge TitanLeave %d, now local %.1f %.1f %.1f alive %d; deck TitanLeave %d\n", mod, left[0], local.x,
			local.y, local.z, info.alive, left[1]);
		CHECK(left[0]);
		CHECK(!info.alive || local.y < -5 || std::abs(local.x) > 40);
		CHECK(!left[1]);
	}
}

// A bot on foot on the ground in gpm_ti, below the enemy Titan's control
// point. Retail (enhanced.botTitan off): with no strategy it goes to the
// nearest point not its team's (updateGoal's fallback), here the Titan's,
// which can't change hands. With enhanced.botTitan it heads for a silo it
// can capture instead.
TEST(Titan_BotSiloGoalOnlyWithEnhancedTitanPlay)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const bool titanPlay : {false, true}) {
		TitanLevel level(gameDir, "Bridge_at_Remagen", 48, true, "mods/bf2142");
		CHECK(level.loaded);
		if (!level.loaded) continue;
		game::BotSettings settings;
		const bool enhanced = true;
		settings.enhanced = &enhanced;
		settings.botTitan = &titanPlay;
		const auto* enemy = level.titan(2);
		CHECK(enemy != nullptr);
		if (!enemy) continue;
		const int enemyPoint = enemy->controlPoint;
		const auto points = level.world->controlPointList();
		const game::GameWorld::ControlPointInfo* titanPoint = nullptr;
		for (const auto& p : points) {
			titanPoint = p.id == enemyPoint ? &p : titanPoint;
		}
		CHECK(titanPoint != nullptr);
		if (!titanPoint) continue;
		const physics::Vec3 at {titanPoint->position.x,
			level.heightmaps.primary()->heightAt(titanPoint->position.x, titanPoint->position.z) + 1, titanPoint->position.z};
		// The nearest point not the bot's team's, as the fallback sees them.
		const game::GameWorld::ControlPointInfo* nearest = nullptr;
		for (const auto& p : points) {
			if (p.team != 1 && (!nearest || physics::lengthSquared(p.position - at) < physics::lengthSquared(nearest->position - at))) {
				nearest = &p;
			}
		}
		CHECK(nearest == titanPoint && !titanPoint->capturable);
		game::BotManager bots(*level.world, settings);
		const int id = level.world->addPlayer("Bot", 1, true);
		CHECK(level.world->spawnSoldier(id));
		game::GameWorld::PlayerInfo info;
		CHECK(level.world->playerInfo(id, info));
		CHECK(level.world->setSoldierPosition(info.soldier, at));
		bots.update(1 / 30.0f);
		const std::vector<physics::Vec3> route = bots.route(id);
		CHECK(!route.empty());
		if (route.empty()) continue;
		const physics::Vec3 goal = route.back();
		const auto within = [&](const game::GameWorld::ControlPointInfo& p) {
			const float dx = goal.x - p.position.x, dz = goal.z - p.position.z;
			return dx * dx + dz * dz <= std::max(p.radius, 10.0f) * std::max(p.radius, 10.0f);
		};
		bool silo = false;
		for (const auto& s : level.world->missileSilos()) {
			for (const auto& p : points) {
				silo = silo || (p.id == s.controlPoint && s.team != 1 && p.capturable && within(p));
			}
		}
		std::fprintf(stderr, "  botTitan %d: goal (%.0f, %.0f, %.0f), the enemy Titan's point (%.0f, %.0f, %.0f)\n", titanPlay,
			goal.x, goal.y, goal.z, titanPoint->position.x, titanPoint->position.y, titanPoint->position.z);
		CHECK(within(*titanPoint) == !titanPlay);
		CHECK(silo == titanPlay);
	}
}

// enhanced.botTitan: engineers aboard their own Titan with no enemy aboard
// walk to its wrecked guns' control stations inside the hull and mend the
// guns with the repair tool (a gun's wreck back in service above 0 hit points). Consoles are left: the tool's
// material does nothing on theirs, whole or wrecked (BotManager::titanRepair).
TEST(Titan_BotEngineersRepairTitanGunsAndConsoles)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		TitanLevel level(gameDir, "Bridge_at_Remagen", 48, true, mod);
		CHECK(level.loaded);
		if (!level.loaded) continue;
		game::BotSettings settings;
		loadAircraftAi(level, settings);
		const bool enhanced = true;
		settings.enhanced = &enhanced;
		settings.botTitan = &enhanced;
		game::BotManager bots(*level.world, settings);
		level.afterTick = [&] { bots.update(1 / 30.0f); };
		std::map<int, std::vector<uint32_t>> guns;
		std::map<int, std::pair<uint32_t, uint32_t>> consoles; // damaged, wrecked
		std::map<int, int> repairers;
		for (int team : {1, 2}) {
			const auto* titan = level.titan(team);
			CHECK(titan != nullptr);
			if (!titan) continue;
			for (const auto& part : level.world->titanParts(team)) {
				if (part.kind == game::GameWorld::TitanPartInfo::Gun) {
					level.world->applyDamage(part.id, 1e6f);
					CHECK(level.world->hitPoints(part.id) <= 0);
					guns[team].push_back(part.id);
				} else if (part.kind == game::GameWorld::TitanPartInfo::Console) {
					auto& [damaged, wrecked] = consoles[team];
					if (!damaged) {
						damaged = part.id;
						level.world->applyDamage(part.id, part.maxHitPoints * 0.5f);
					} else if (!wrecked) {
						wrecked = part.id;
						level.world->applyDamage(part.id, 1e6f);
					}
				}
			}
			for (int i = 0; i < 2; ++i) {
				const int id = level.world->addPlayer("Engineer" + std::to_string(team) + std::to_string(i), team, true);
				level.world->setKit(id, team == 1 ? "Pac_Anti-Vehicle" : "EU_Anti-Vehicle", team == 1 ? "pac_light_soldier" : "us_light_soldier");
				CHECK(level.world->spawnSoldier(id));
				game::GameWorld::PlayerInfo info;
				CHECK(level.world->playerInfo(id, info));
				CHECK(level.world->setSoldierPosition(info.soldier,
					level.world->titanToWorld(titan->object, {static_cast<float>(i * 3) - 1.5f, 11.5f, -40})));
				repairers[id] = team;
			}
		}
		const auto damagedConsoleBefore = [&](int team) { return level.world->hitPoints(consoles[team].first); };
		std::map<int, float> consoleBefore {{1, damagedConsoleBefore(1)}, {2, damagedConsoleBefore(2)}};
		std::map<int, int> repairing;
		level.afterTick = [&] {
			bots.update(1 / 30.0f);
			for (const auto& [id, team] : repairers) {
				repairing[id] += bots.behaviour(id) == "TitanRepair";
			}
		};
		// Up to four minutes; done once the guns checked below are back in service
		// (four a team) and every engineer has been at it (the consoles are
		// checked after).
		const float ran = level.runUntil(240, [&] {
			for (int team : {1, 2}) {
				int up = 0;
				for (uint32_t gun : guns[team]) {
					up += level.world->hitPoints(gun) > 0;
				}
				if (up < 4) return false;
			}
			for (const auto& [id, team] : repairers) {
				if (repairing[id] <= 0) return false;
			}
			return true;
		});
		std::fprintf(stderr, "  %s: %.0f s\n", mod, ran);
		std::map<int, int> back;
		for (int team : {1, 2}) {
			for (uint32_t gun : guns[team]) {
				back[team] += level.world->hitPoints(gun) > 0;
			}
			const auto& [damaged, wrecked] = consoles[team];
			std::fprintf(stderr, "  %s team %d: %d of %zu wrecked guns back, console %.0f -> %.0f, wrecked console %.0f\n", mod, team,
				back[team], guns[team].size(), consoleBefore[team], level.world->hitPoints(damaged), level.world->hitPoints(wrecked));
			// The repair tool's material does nothing on the consoles' (84 against 4110: damageMod 0).
			CHECK(level.world->hitPoints(damaged) == consoleBefore[team]);
			CHECK(level.world->hitPoints(wrecked) <= 0);
		}
		// Each gun through its control station inside the hull (BotManager::titanRepair); four minutes for two engineers.
		CHECK(back[1] >= 4 && back[2] >= 4);
		for (const auto& [id, team] : repairers) {
			CHECK(repairing[id] > 0);
		}
	}
}

// enhanced.botTitan: a bot's repair tool takes its AI's target (the gun it
// mends, BotManager::titanRepair) only within the tool's reach (+3 m) of one
// of the part's meshes, and the target goes with the bot's life. An engineer
// that was mending a gun, its AI then stopped and the tool held up at the sky
// (the ray meeting nothing to mend), mends it on the spot; carried off to the
// ground far away, not; back on the spot, again; after its AI thought on, off
// the Titan with enhanced.botTitan off, not (the claim lasts a think,
// BotManager::update);
// killed, and back on the spot in its next life, not (GameWorld::applyAbility;
// spawnSoldier's fresh Player).
TEST(Titan_StaleRepairTargetMendsNothingFromAfar)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	const char* mod = "mods/bf2142";
	if (!test::runs(mod)) return;
	TitanLevel level(gameDir, "Bridge_at_Remagen", 48, true, mod);
	CHECK(level.loaded);
	if (!level.loaded) return;
	game::BotSettings settings;
	loadAircraftAi(level, settings);
	const bool enhanced = true;
	bool titanPlay = true;
	settings.enhanced = &enhanced;
	settings.botTitan = &titanPlay;
	game::BotManager bots(*level.world, settings);
	const int team = 1;
	const auto* found = level.titan(team);
	CHECK(found != nullptr);
	if (!found) return;
	const uint32_t titan = found->object;
	std::vector<uint32_t> guns;
	for (const auto& part : level.world->titanParts(team)) {
		if (part.kind == game::GameWorld::TitanPartInfo::Gun) {
			level.world->applyDamage(part.id, part.maxHitPoints * 0.5f);
			guns.push_back(part.id);
		}
	}
	CHECK(!guns.empty());
	const auto gunHitPoints = [&] {
		float sum = 0;
		for (uint32_t gun : guns) {
			sum += level.world->hitPoints(gun);
		}
		return sum;
	};
	const int id = level.world->addPlayer("Engineer", team, true);
	level.world->setKit(id, "Pac_Anti-Vehicle", "pac_light_soldier");
	CHECK(level.world->spawnSoldier(id));
	const auto info = [&] {
		game::GameWorld::PlayerInfo p;
		CHECK(level.world->playerInfo(id, p));
		return p;
	};
	CHECK(level.world->setSoldierPosition(info().soldier, level.world->titanToWorld(titan, {-1.5f, 11.5f, -40})));
	bool thinking = true;
	game::SoldierInput hold;
	level.afterTick = [&] {
		if (thinking) {
			bots.update(1 / 30.0f);
		} else {
			level.world->setInput(id, hold);
		}
	};
	// Mending: at a gun's station, the gun's hit points rising.
	uint32_t mended = 0;
	for (int s = 0; s < 150 && !mended; ++s) {
		std::vector<float> was;
		for (uint32_t gun : guns) {
			was.push_back(level.world->hitPoints(gun));
		}
		level.run(1);
		for (size_t i = 0; i < guns.size(); ++i) {
			mended = bots.behaviour(id) == "TitanRepair" && level.world->hitPoints(guns[i]) > was[i] ? guns[i] : mended;
		}
	}
	CHECK(mended != 0);
	if (!mended) return;
	const int toolSlot = info().inHandSlot;
	const physics::Vec3 spot = level.world->titanToLocal(titan, info().position);
	thinking = false;
	hold.fire = true;
	hold.aimPitch = 89;
	// Each 4 s after a 3 s settle (the tool's scan holds its targets up to 2 s).
	const auto mends = [&] {
		level.run(3);
		const float was = gunHitPoints();
		level.run(4);
		return gunHitPoints() - was;
	};
	const auto moveTo = [&](const physics::Vec3& at) { CHECK(level.world->setSoldierPosition(info().soldier, at)); };
	const float onSpot = mends();
	physics::Vec3 far = level.world->titanToWorld(titan, spot);
	far.x += 300;
	far.y = level.world->terrainHeight(far.x, far.z);
	moveTo(far);
	const float fromAfar = mends();
	moveTo(level.world->titanToWorld(titan, spot));
	const float back = mends();
	// (Hurt again: the gun mended may be whole by now.)
	for (const auto& part : level.world->titanParts(team, titan)) {
		if (part.kind == game::GameWorld::TitanPartInfo::Gun) {
			level.world->applyDamage(part.id, part.maxHitPoints * 0.3f);
		}
	}
	// On the spot with the tool drawn and held up at the sky.
	const auto ready = [&] {
		moveTo(level.world->titanToWorld(titan, spot));
		hold = {};
		hold.selectItem = toolSlot;
		level.run(0.1f);
		hold = {};
		level.run(2);
		CHECK(info().inHandSlot == toolSlot);
		hold.fire = true;
		hold.aimPitch = 89;
	};
	// The AI thinking a moment (a lone bot thinks every other frame) with enhanced.botTitan off, off the Titan
	// (on the spot, the ordinary AI takes the gun's seat at once): the claim and the target let go.
	moveTo(far);
	titanPlay = false;
	thinking = true;
	level.run(0.1f);
	thinking = false;
	ready();
	const float settingOff = mends();
	level.world->applyDamage(info().soldier, 1e6f);
	level.run(1);
	CHECK(!info().alive);
	CHECK(level.world->spawnSoldier(id) || info().alive);
	ready();
	const float nextLife = mends();
	// The next life's AI naming the gun again: mended.
	level.world->setAiAbilityTarget(id, mended);
	const float named = mends();
	std::fprintf(stderr,
		"  gun hit points mended in 4 s: on the spot %.1f, 300 m off %.1f, back %.1f, setting off %.1f, next life %.1f, named again %.1f\n",
		onSpot, fromAfar, back, settingOff, nextLife, named);
	CHECK(onSpot > 0 && back > 0 && named > 0);
	CHECK(fromAfar == 0 && settingOff == 0 && nextLife == 0);
}

// enhanced.botTitan: with the consoles down (the core's doors open) the
// walking grids, of which only the changed box is cast again, come out as
// grids made whole.
TEST(Titan_BotGridRebuiltAroundOpenedCoreDoors)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	TitanLevel level(gameDir, "Bridge_at_Remagen", 48, true, "mods/bf2142");
	CHECK(level.loaded);
	if (!level.loaded) return;
	game::BotSettings settings;
	const bool enhanced = true;
	settings.enhanced = &enhanced;
	settings.botTitan = &enhanced;
	// Only team 1's consoles go down: only its Titan's grids (both teams' on
	// it) are built and compared. The other Titan's mesh stays as it was, so
	// none of its grids would be cast again.
	const auto* found = level.titan(1);
	CHECK(found != nullptr);
	if (!found) return;
	const uint32_t titan = found->object;
	const auto* other = level.titan(2);
	CHECK(other != nullptr);
	if (!other) return;
	const uint32_t otherTitan = other->object, otherVersion = level.world->titanMeshVersion(otherTitan);
	game::BotManager kept(*level.world, settings);
	kept.prepareTitanGrids(titan);
	const std::string before = kept.titanGridStats();
	CHECK(before.find("titan grid") != std::string::npos);
	const int attacker = level.world->addPlayer("Eu", 2, true);
	for (const auto& part : level.world->titanParts(1)) {
		if (part.kind == game::GameWorld::TitanPartInfo::Console) {
			level.world->applyDamage(part.id, 1e5f, attacker);
		}
	}
	level.run(1);
	CHECK(level.world->titanMeshVersion(otherTitan) == otherVersion);
	kept.prepareTitanGrids(titan);
	game::BotManager whole(*level.world, settings);
	whole.prepareTitanGrids(titan);
	std::fprintf(stderr, "  before:\n%s  after:\n%s", before.c_str(), kept.titanGridStats().c_str());
	CHECK(kept.titanGridStats() != before);
	CHECK(kept.titanGridStats() == whole.titanGridStats());
}

// enhanced.botAsyncPaths: the consoles' and the core's fields are made at the
// load; when a part goes down the bots keep the last grid and its fields
// while the new grid is made off the main thread, take the new grid (with
// the fields carried over to its cells) kTitanJobDelay (30) updates on, its
// fields made anew 30 after that and the landing cells 30 after those. The
// result matches a grid and fields made from scratch on the changed Titan,
// with worker threads or without.
TEST(Titan_BotAsyncFieldsStaleThenSwap)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const int threads : {2, 0}) {
		TitanLevel level(gameDir, "Bridge_at_Remagen", 48, true, "mods/bf2142");
		CHECK(level.loaded);
		if (!level.loaded) return;
		game::BotSettings settings;
		const bool enhanced = true;
		settings.enhanced = &enhanced;
		settings.botTitan = &enhanced;
		settings.botAsyncPaths = &enhanced;
		const auto* found = level.titan(1);
		CHECK(found != nullptr);
		if (!found) return;
		const uint32_t titan = found->object;
		uint32_t core = 0, console = 0;
		for (const auto& part : level.world->titanParts(1, titan)) {
			core = part.kind == game::GameWorld::TitanPartInfo::Core ? part.id : core;
			console = part.kind == game::GameWorld::TitanPartInfo::Console && !console ? part.id : console;
		}
		CHECK(core != 0 && console != 0);
		game::BotManager bots(*level.world, settings);
		bots.setPathWorkers(threads);
		bots.prepareTitanGrids(titan);
		const auto made = bots.titanGridState(titan, 2, core);
		CHECK(made.exists && made.hasField && made.fields >= 2 && made.pending == 0 && !made.rebuilding);
		CHECK(made.landingDone && !made.landingPending);
		CHECK(made.reached > 0);
		const uint32_t before = level.world->titanMeshVersion(titan);
		CHECK(made.version == before);
		const int attacker = level.world->addPlayer("Eu", 2, true);
		level.world->applyDamage(console, 1e5f, attacker); // one console down: its mesh goes to its wreck's
		level.run(1);
		const uint32_t after = level.world->titanMeshVersion(titan);
		CHECK(after != before);
		// Asked for (the pods' landing spots): the new grid is being made, the last one is kept meanwhile.
		const size_t spots = bots.titanLandingSpots(1, 2).size();
		auto now = bots.titanGridState(titan, 2, core);
		CHECK(now.version == before && now.rebuilding && now.fieldSum == made.fieldSum);
		CHECK(spots == made.landingCells);
		int updates = 0;
		while (now.rebuilding && updates < 100) {
			bots.update(1 / 30.0f);
			++updates;
			now = bots.titanGridState(titan, 2, core);
			if (now.rebuilding) {
				CHECK(now.version == before && now.fieldSum == made.fieldSum); // the stale grid and field, unchanged
			}
		}
		CHECK(updates == 30);
		// Taken: the new grid with the core's field carried over (the wrecked console's is dropped), made anew.
		CHECK(now.version == after && now.hasField && now.pending > 0 && now.fields == made.fields - 1);
		CHECK(now.landingPending && now.landingDone);
		updates = 0;
		while ((now.pending > 0 || now.landingPending) && updates < 200) {
			bots.update(1 / 30.0f);
			++updates;
			now = bots.titanGridState(titan, 2, core);
		}
		CHECK(updates == 60); // the fields 30 on, the landing cells 30 after them
		CHECK(now.pending == 0 && !now.landingPending);
		// The same as made from scratch on the changed Titan.
		game::BotManager whole(*level.world, settings);
		whole.setPathWorkers(threads);
		whole.prepareTitanGrids(titan);
		const auto fresh = whole.titanGridState(titan, 2, core);
		std::fprintf(stderr, "  %d threads: %zu cells, core field %zu cells (%.0f) before, %zu (%.0f) after, %zu (%.0f) made whole; landing %zu / %zu\n",
			threads, now.cells, made.reached, made.fieldSum, now.reached, now.fieldSum, fresh.reached, fresh.fieldSum, now.landingCells,
			fresh.landingCells);
		CHECK(fresh.cells == now.cells);
		CHECK(fresh.reached == now.reached && fresh.fieldSum == now.fieldSum);
		CHECK(fresh.landingCells == now.landingCells);
	}
}

// enhanced.botTitan: bots aboard their own Titan drop by pod; they aim the
// array and steer the pod at dry, walkable ground towards their objective.
// Each landing, with whether the infantry mesh is underfoot there (within
// 5 m, at its feet's height). A bot that lands is put back aboard to drop
// again, for `seconds`.
struct PodDrop {
	int team = 0;
	bool wet = false, walksOut = false;
	physics::Vec3 from, at;
	float nearestPoint = 1e9f;
	bool steered = false; // its bot steered it to a place it chose (BotManager::podSpot)
	float missed = 0;     // how far (horizontally) from that place it came down
};

static std::vector<PodDrop> runPodDrops(const char* gameDir, const std::string& map, int size, const char* mode, float seconds)
{
	std::vector<PodDrop> drops;
	// With the static objects: a pod comes down on a roof (Molokai's command centre, 36 m up, off the mesh).
	TitanLevel level(gameDir, map, size, true, "mods/Project_Remaster_v17_Final", true, nullptr, mode);
	CHECK(level.loaded);
	if (!level.loaded) return drops;
	const bool sea = level.heightmaps.hasSea();
	if (sea) level.world->setWaterLevel(level.heightmaps.seaWaterLevel());
	game::BotSettings settings;
	loadAircraftAi(level, settings);
	std::string out;
	level.console.run("AI/AIDefaultStrategies.ai", {}, out);
	level.console.run("AI/AIDefaultStrategiesAdd.ai", {}, out);
	const std::string base = "Levels/" + map + "/";
	const std::string areas = base + "GameModes/" + mode + "/" + std::to_string(size) + "/ai/StrategicAreas.ai";
	if (level.files.exists(areas)) CHECK(level.console.run(areas, {}, out)); // Titan mode ships none
	settings.viewDistance = 300;
	const bool enhanced = true;
	settings.enhanced = &enhanced;
	settings.botTitan = &enhanced;
	game::BotManager bots(*level.world, settings);
	// The infantry navigation mesh, as main loads it: landings must be walkable.
	std::optional<ai::NavMesh> mesh;
	{
		std::vector<uint8_t> qtr, clb;
		CHECK(level.files.readFile(base + "AIPathFinding/Infantry.qtr", qtr) && level.files.readFile(base + "AIPathFinding/Infantry.clb", clb));
		mesh = ai::parseNavMesh(qtr, clb);
		CHECK(mesh.has_value());
		bots.setNavMesh(mesh ? &*mesh : nullptr);
	}
	struct Crew { int team = 0, slot = 0; bool riding = false, steered = false; physics::Vec3 from, spot; };
	std::map<int, Crew> crew;
	const auto aboard = [&](int id) {
		const Crew& c = crew[id];
		const auto* titan = level.titan(c.team);
		game::GameWorld::PlayerInfo info;
		return titan && level.world->playerInfo(id, info) && !info.vehicle
			&& level.world->setSoldierPosition(info.soldier, level.world->titanToWorld(titan->object, {static_cast<float>(c.slot * 2) - 7.5f, 11.5f, -40}));
	};
	for (int team : {1, 2}) {
		CHECK(level.titan(team) != nullptr);
		// Spawn points that put a soldier straight into a vehicle are not this
		// test's: only those on foot board.
		for (int i = 0, slot = 0; slot < 10 && i < 40; ++i) {
			const int id = level.world->addPlayer("Pod" + std::to_string(team) + std::to_string(i), team, true);
			CHECK(level.world->spawnSoldier(id));
			game::GameWorld::PlayerInfo info;
			CHECK(level.world->playerInfo(id, info));
			if (info.vehicle) continue;
			crew[id] = {team, slot};
			CHECK(aboard(id));
			++slot;
		}
	}
	level.afterTick = [&] {
		bots.update(1 / 30.0f);
		for (auto& [id, c] : crew) {
			const bool riding = level.world->ridingPod(id);
			game::GameWorld::PlayerInfo info;
			if (!level.world->playerInfo(id, info)) continue;
			if (riding && !c.riding) c.from = info.position;
			if (riding) c.steered = bots.podSpot(id, c.spot);
			if (!riding && c.riding && info.alive) {
				PodDrop d;
				d.team = c.team;
				d.from = c.from;
				d.at = info.position;
				d.steered = c.steered;
				d.missed = c.steered ? std::hypot(d.at.x - c.spot.x, d.at.z - c.spot.z) : 0.0f;
				drops.push_back(d);
				aboard(id);
			}
			c.riding = riding;
		}
	};
	level.run(seconds);
	const float water = sea ? level.heightmaps.seaWaterLevel() : -1e9f;
	// Walkable from where it stands: the mesh within 5 m, at its feet's height (not a roof or ledge over
	// it, nor a ledge of it overhead). The soldier's position is a metre over its feet.
	const auto underfoot = [&](const physics::Vec3& p) {
		for (float r = 0; mesh && r <= 5; r += 2.5f) {
			for (int k = 0; k < (r > 0 ? 8 : 1); ++k) {
				if (mesh->findPolygon({p.x + r * std::sin(k * 0.785f), p.y - 1.0f, p.z + r * std::cos(k * 0.785f)}, 1.5f) >= 0) return true;
			}
		}
		return false;
	};
	for (PodDrop& d : drops) {
		d.wet = level.world->terrainHeight(d.at.x, d.at.z) < water;
		for (const auto& cp : level.world->controlPointList()) {
			d.nearestPoint = std::min(d.nearestPoint, std::hypot(cp.position.x - d.at.x, cp.position.z - d.at.z));
		}
		d.walksOut = underfoot(d.at);
		if (!d.walksOut || d.wet) {
			std::fprintf(stderr, "  %s team %d: pod from %.0f %.0f to %.0f %.0f %.0f, %.0f m from a point,%s%s\n", map.c_str(), d.team,
				d.from.x, d.from.z, d.at.x, d.at.y, d.at.z, d.nearestPoint, d.wet ? " SEA" : "", d.walksOut ? "" : " NO WAY OUT");
		}
	}
	return drops;
}

// Wake Island 2142: both Titans park off the coast; drops land ashore, on the mesh, beside a control point.
TEST(Titan_BotsPodToLandOnWakeCoop)
{
	REMASTER_ONLY();
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	int landed = 0, wet = 0;
	for (const PodDrop& d : runPodDrops(gameDir, "Wake_Island_2142", 64, "gpm_coop", 90)) {
		++landed;
		wet += d.wet;
		CHECK(d.nearestPoint < 60); // Wake's Titans park 100..250 m off the nearest control point
		CHECK(d.walksOut);
	}
	std::fprintf(stderr, "  wake coop: %d pod landings, %d in the sea\n", landed, wet);
	CHECK(landed >= 40);
	CHECK(wet == 0);
}

// Molokai, Titan mode: the Titans fly over the island's buildings (the command
// centre's roof, 36 m up, has no infantry mesh); a drop from its own Titan
// comes down where the mesh is underfoot, and where it was steered to: the PAC
// array the bots board turns no further than 62 degrees short of the way to the
// silo at -165/0, and a pod fired there (where it stopped turning) came down 63 m
// off its spot, on dry ground. Aimed straight, a pod comes down 3.5-8.4 m short;
// fired where the array stops and steered back (podArrayMiss), up to about 10 m.
// The round makes that launch only while it plays out as it does now; the fixed
// case is Titan_BotPodFromMolokaiPacArrayLandsWhereSteered.
TEST(Titan_BotsPodToWalkableGroundOnMolokaiTitan)
{
	REMASTER_ONLY();
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	int landed = 0, stuck = 0;
	float missed = 0;
	for (const PodDrop& d : runPodDrops(gameDir, "Molokai", 48, "gpm_ti", 240)) {
		++landed;
		stuck += !d.walksOut;
		CHECK(!d.wet);
		CHECK(d.steered);
		CHECK(d.missed < 20);
		missed = std::max(missed, d.missed);
	}
	std::fprintf(stderr, "  molokai titan: a pod came down at most %.1f m from where it was steered\n", missed);
	std::fprintf(stderr, "  molokai titan: %d pod landings, %d off the mesh\n", landed, stuck);
	CHECK(landed >= 4);
	CHECK(stuck == 0);
}

// Molokai, Titan mode: the PAC Titan's array by its pod launcher at -162/-272 turns no
// further than 62 degrees short of the way to the silo at -165/0, the nearest one its team
// doesn't hold. A bot fires where the array stops turning: dropping for that silo, a pod came
// down 63 m off its spot (the pod's thrusters don't make up the way off). Its spot is one the
// array turns to, or one the pod steers back to from where it stops (podArrayMiss).
TEST(Titan_BotPodFromMolokaiPacArrayLandsWhereSteered)
{
	REMASTER_ONLY();
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	TitanLevel level(gameDir, "Molokai", 48, true, "mods/Project_Remaster_v17_Final", true, nullptr, "gpm_ti");
	CHECK(level.loaded);
	if (!level.loaded) return;
	level.world->setWaterLevel(level.heightmaps.seaWaterLevel());
	int team = 0;
	for (int side : {1, 2}) {
		const auto* t = level.titan(side);
		const auto* o = t ? level.objects.find(t->object) : nullptr;
		team = o && o->objectTemplate()->name().find("as_") == 0 ? side : team;
	}
	CHECK(team != 0);
	if (!team) return;
	game::BotSettings settings;
	const bool enhanced = true;
	settings.enhanced = &enhanced;
	settings.botTitan = &enhanced;
	game::BotManager bots(*level.world, settings);
	std::vector<uint8_t> qtr, clb;
	const std::string base = "Levels/Molokai/AIPathFinding/";
	CHECK(level.files.readFile(base + "Infantry.qtr", qtr) && level.files.readFile(base + "Infantry.clb", clb));
	auto mesh = ai::parseNavMesh(qtr, clb);
	CHECK(mesh.has_value());
	bots.setNavMesh(mesh ? &*mesh : nullptr);
	const int id = level.world->addPlayer("Rider", team, true);
	CHECK(level.world->spawnSoldier(id));
	game::GameWorld::PlayerInfo info;
	CHECK(level.world->playerInfo(id, info));
	CHECK(level.world->setSoldierPosition(info.soldier, {-162, 186, -272}));
	physics::Vec3 entry;
	float radius = 0;
	CHECK(level.world->titanPodEntry(id, entry, radius));
	CHECK(level.world->setSoldierPosition(info.soldier, entry));
	bool rode = false, out = false, steered = false, checkedArc = false, pastArc = false;
	physics::Vec3 spot, last;
	for (int i = 0; i < 900 && !out; ++i) {
		bots.update(1 / 30.0f);
		level.run(1 / 30.0f);
		level.world->playerInfo(id, info);
		if (!checkedArc && info.vehicle && level.world->isTitan(info.vehicle)) {
			// From its pivot, the array points 141 degrees and turns -79..+91 off that; the silo is 133 off.
			float now = 0, lo = 0, hi = 0;
			physics::Vec3 pivot;
			checkedArc = level.world->podArrayArc(id, now, lo, hi) && level.world->podArrayReach(id, 0, true, &pivot) > 0;
			const float off = std::remainder(std::atan2(-165 - pivot.x, 0 - pivot.z) * 57.29578f - now, 360.0f);
			pastArc = off < lo || off > hi;
		}
		if (level.world->ridingPod(id)) {
			rode = true;
			steered = bots.podSpot(id, spot);
			for (const auto& pod : level.world->pods()) {
				if (pod.player == id) last = pod.position;
			}
		}
		out = rode && !level.world->ridingPod(id);
	}
	CHECK(out);
	CHECK(checkedArc && pastArc); // the way to the silo past the array's turn: this test's case
	CHECK(steered);
	const float missed = std::hypot(last.x - spot.x, last.z - spot.z);
	std::fprintf(stderr, "  molokai pac array: pod steered to %.0f %.0f %.0f came down %.1f m off it, at %.0f %.1f %.0f\n", spot.x, spot.y, spot.z,
		missed, last.x, last.y, last.z);
	CHECK(missed < 20);
	CHECK(last.y > level.heightmaps.seaWaterLevel() + 1);
}

// Molokai, Titan mode: a transport 120 m up by the silo at -165/0, a rider's pod steered to
// -200/40, behind a house 40 m high: it came down on the roof, 16-19 m off, with no way down.
// Its place is one with no roof over the way there.
TEST(Titan_BotPodsFromALowTransportClearTheRoofs)
{
	REMASTER_ONLY();
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	TitanLevel level(gameDir, "Molokai", 48, true, "mods/Project_Remaster_v17_Final", true, nullptr, "gpm_ti");
	CHECK(level.loaded);
	if (!level.loaded) return;
	level.world->setWaterLevel(level.heightmaps.seaWaterLevel());
	game::BotSettings settings;
	loadAircraftAi(level, settings);
	const bool enhanced = true;
	settings.enhanced = &enhanced;
	settings.botTitan = &enhanced;
	game::BotManager bots(*level.world, settings);
	std::vector<uint8_t> qtr, clb;
	const std::string base = "Levels/Molokai/AIPathFinding/";
	CHECK(level.files.readFile(base + "Infantry.qtr", qtr) && level.files.readFile(base + "Infantry.clb", clb));
	auto mesh = ai::parseNavMesh(qtr, clb);
	CHECK(mesh.has_value());
	bots.setNavMesh(mesh ? &*mesh : nullptr);
	const auto* titan = level.titan(2);
	CHECK(titan != nullptr);
	if (!titan) return;
	uint32_t transport = 0;
	for (const auto& v : level.world->vehicleList()) {
		const world::Object* o = level.objects.find(v.object);
		const physics::Vec3 local = level.world->titanToLocal(titan->object, v.position);
		if (o && o->objectTemplate() && o->objectTemplate()->name() == "eu_at_spawn" && std::abs(local.x) < 40 && std::abs(local.z) < 100) {
			transport = v.object;
		}
	}
	CHECK(transport != 0);
	if (!transport) return;
	level.objects.find(transport)->setTeam(2);
	int ids[4]; // its pilot, two gunners and a rider
	game::GameWorld::PlayerInfo info;
	for (int& id : ids) {
		id = level.world->addPlayer("Seat", 2, true);
		level.world->setSpawnVehicle(id, transport);
		CHECK(level.world->spawnSoldier(id) && level.world->playerInfo(id, info) && info.vehicle == transport);
	}
	// Its pilot's sortie begun (3 s on the deck), flown to 55 m short of the place, then through it at 32 m/s
	// on a whole second (a rider presses once a second, within 40 m of the silo's missile at -193/0).
	const physics::Vec3 place {-155.4f, 121.7f, -9.0f}, before = place + physics::Vec3 {55, 0, 0};
	bool rode = false, out = false, last = false;
	physics::Vec3 from, spot;
	for (int i = 0; i < 1200 && !out; ++i) {
		CHECK(level.world->playerInfo(ids[0], info));
		const physics::Vec3 to = before - info.position;
		const float way = std::sqrt(physics::lengthSquared(to));
		last = last || (way < 2 && i % 30 == 7); // 1.77 s before a whole one
		if (i > 120) {
			level.world->setBodyVelocity(transport, last ? physics::Vec3 {-32, 0, 0} : i < 180 ? physics::Vec3 {0, 30, 0} : to * std::min(2.0f, 90 / (way + 1)));
		}
		bots.update(1 / 30.0f);
		level.run(1 / 30.0f);
		const bool riding = level.world->ridingPod(ids[3]);
		CHECK(level.world->playerInfo(ids[3], info));
		if (riding && !rode) from = info.position;
		if (riding) bots.podSpot(ids[3], spot); // (not yet on its first tick)
		rode = rode || riding;
		out = rode && !riding;
	}
	CHECK(out);
	const float over = info.position.y - level.world->terrainHeight(info.position.x, info.position.z);
	const float missed = std::hypot(info.position.x - spot.x, info.position.z - spot.z);
	std::fprintf(stderr, "  molokai low transport: pod from %.0f %.0f %.0f steered to %.0f %.0f came down %.1f m off it, at %.0f %.0f %.0f, %.1f m over the ground\n",
		from.x, from.y, from.z, spot.x, spot.z, missed, info.position.x, info.position.y, info.position.z, over);
	CHECK(std::hypot(from.x - place.x, from.z - place.z) < 10 && std::abs(from.y - place.y) < 5); // this test's case
	CHECK(over < 3);
	CHECK(missed < 10);
}

// GameWorld::staticOver (podLanding's look down at a landing spot and 3 m round it): on
// Molokai a transport's pod steered to 0/150, where the sight ray down meets nothing, came
// down 1 m off on the frame there, 8 m over the ground (its vehicle LOD; the projectile LOD
// the sight rays use has only parts of it). Open ground by a silo has nothing over it.
TEST(Titan_StaticOverSeesMolokaiStructures)
{
	REMASTER_ONLY();
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	TitanLevel level(gameDir, "Molokai", 48, true, "mods/Project_Remaster_v17_Final", true, nullptr, "gpm_ti");
	CHECK(level.loaded);
	if (!level.loaded) return;
	level.run(0.1f);
	const auto at = [&](float x, float z) { return physics::Vec3 {x, level.world->terrainHeight(x, z), z}; };
	const auto sky = [&](const physics::Vec3& p) {
		return level.world->lineOfSight(p + physics::Vec3 {0, 300, 0}, p + physics::Vec3 {0, 0.5f, 0}, 0);
	};
	CHECK(sky(at(0, 150))); // what podLanding looked at before
	CHECK(level.world->staticOver(at(0, 150)));
	CHECK(level.world->staticOver(at(-1, 151))); // where the pod came down
	CHECK(sky(at(20, 165)) && !level.world->staticOver(at(20, 165)));
}

// Suez Canal, Titan mode: the EU Titan flies some 115 m over the ground (Wake's
// stand 30 m over the sea), so a steered pod carries some 300 m. A bot dropping
// for Outer Bridge Lock (silo 2, about 270 m off) comes down beside it, not at a
// reach measured on Wake (110 m: 163 m short).
TEST(Titan_BotsPodReachOuterBridgeLockOnSuez)
{
	REMASTER_ONLY();
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	TitanLevel level(gameDir, "Suez_Canal", 48, true, "mods/Project_Remaster_v17_Final", true);
	CHECK(level.loaded);
	if (!level.loaded) return;
	level.world->setWaterLevel(level.heightmaps.seaWaterLevel());
	int team = 0;
	for (int side : {1, 2}) {
		const auto* t = level.titan(side);
		const auto* o = t ? level.objects.find(t->object) : nullptr;
		team = o && o->objectTemplate()->name().find("eu_") == 0 ? side : team;
	}
	CHECK(team != 0);
	if (!team) return;
	const auto silos = level.world->missileSilos();
	const auto silo = std::find_if(silos.begin(), silos.end(), [](const auto& s) { return s.controlPoint == 903; });
	CHECK(silo != silos.end());
	if (silo == silos.end()) return;
	game::BotSettings settings;
	const bool enhanced = true;
	settings.enhanced = &enhanced;
	settings.botTitan = &enhanced;
	game::BotManager bots(*level.world, settings);
	std::vector<uint8_t> qtr, clb;
	const std::string base = "Levels/Suez_Canal/AIPathFinding/";
	CHECK(level.files.readFile(base + "Infantry.qtr", qtr) && level.files.readFile(base + "Infantry.clb", clb));
	auto mesh = ai::parseNavMesh(qtr, clb);
	CHECK(mesh.has_value());
	bots.setNavMesh(mesh ? &*mesh : nullptr);
	const int id = level.world->addPlayer("Rider", team, true);
	CHECK(level.world->spawnSoldier(id));
	game::GameWorld::PlayerInfo info;
	CHECK(level.world->playerInfo(id, info));
	CHECK(level.world->setSoldierPosition(info.soldier, level.world->titanToWorld(level.titan(team)->object, {0, 11.5f, -40})));
	physics::Vec3 entry;
	float radius = 0;
	CHECK(level.world->titanPodEntry(id, entry, radius));
	CHECK(level.world->setSoldierPosition(info.soldier, entry));
	bool rode = false, out = false;
	physics::Vec3 first, last;
	for (int i = 0; i < 900 && !out; ++i) {
		bots.update(1 / 30.0f);
		level.run(1 / 30.0f);
		level.world->playerInfo(id, info);
		if (level.world->ridingPod(id)) {
			for (const auto& pod : level.world->pods()) {
				if (pod.player == id) {
					first = rode ? first : pod.position;
					last = pod.position;
					rode = true;
				}
			}
		}
		out = rode && !level.world->ridingPod(id);
	}
	CHECK(out);
	const float flew = std::hypot(last.x - first.x, last.z - first.z);
	const float off = std::hypot(last.x - silo->position.x, last.z - silo->position.z);
	std::fprintf(stderr, "  suez: the pod flew %.0f m and came down %.0f m from Outer Bridge Lock, at y %.1f (water %.1f)\n", flew, off,
		last.y, level.heightmaps.seaWaterLevel());
	CHECK(off < 40);
	CHECK(last.y > level.heightmaps.seaWaterLevel() + 1);
}

// enhanced.botCommander: with no commander a bot team's Titan is moved
// towards a silo, to a spot that leaves every friendly silo's missile path
// (the climb, then straight at the enemy's middle) clear of its box, and
// beside the enemy's Titan once that one's shield is down; the UAV goes up
// over the focus. With the switch off nobody orders it (the server's first
// order at its own place stands). A test per setting below.
static void botCommanderMovesTheTitans(const bool commander)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		{
			TitanLevel level(gameDir, "Suez_Canal", 48, true, mod);
			CHECK(level.loaded);
			if (!level.loaded) continue;
			game::BotSettings settings;
			const bool enhanced = true;
			settings.enhanced = &enhanced;
			settings.botTitan = &enhanced;
			settings.botCommander = &commander;
			game::BotManager bots(*level.world, settings);
			bool uav[3] = {}, strike[3] = {};
			level.afterTick = [&] {
				bots.update(1 / 30.0f);
				for (int team : {1, 2}) {
					// Titan mode's commander screen shows the Titan's move where the artillery strike would be
					// (HudElementsCommanderComm.con, GameMode 1): no strike for the virtual commander.
					const auto artillery = level.world->abilityState(team, game::GameWorld::CommanderAbility::Artillery);
					strike[team] = strike[team] || (artillery.available && !artillery.ready) || artillery.active;
					physics::Vec3 at;
					float radius = 0;
					uav[team] = uav[team] || level.world->uavArea(team, at, radius);
				}
			};
			std::map<int, physics::Vec3> start;
			std::vector<int> crew;
			const auto addBots = [&] {
				for (int team : {1, 2}) {
					for (int i = 0; i < 2; ++i) {
						crew.push_back(level.world->addPlayer("Bot" + std::to_string(team) + std::to_string(i), team, true));
						CHECK(level.world->spawnSoldier(crew.back()));
					}
				}
			};
			for (int team : {1, 2}) {
				start[team] = level.titan(team)->position;
			}
			addBots();
			// The missile paths as the commander reads them (titanBlocksSilos: its climb and box clearance, the
			// team's silos and the focus silo): the Titan at `at` (moved there; it never turns) is in none.
			const auto blocks = [&](int team, const physics::Vec3& at) { return bots.titanOrderBlocksSilos(team, at); };
			// Commander on: up to 150 s, done once both Titans meet every check below (the order and the UAV
			// come at the first think, the 100 m at about 95 s). Off: the switch is read first thing in
			// titanCommand, which runs every 10 s; switched on, the order (over 30 m off) and the UAV are there
			// within 1 s and the Titan is 5 m on by 6 s, so 30 s (three thinks, five times that) shows none.
			float ran = 0;
			if (commander) {
				ran = level.runUntil(150, [&] {
					for (int team : {1, 2}) {
						const auto* found = level.titan(team);
						if (!found || !found->hasTarget) return false;
						const auto t = *found;
						float silo = 1e9f;
						for (const auto& s : level.world->missileSilos()) {
							silo = std::min(silo, std::hypot(t.target.x - s.position.x, t.target.z - s.position.z));
						}
						if (!(std::hypot(t.target.x - start[team].x, t.target.z - start[team].z) > 30
								&& std::hypot(t.position.x - start[team].x, t.position.z - start[team].z) > 100 && silo <= 125
								&& !blocks(team, t.target) && uav[team])) {
							return false;
						}
					}
					return true;
				});
			} else {
				ran = 30;
				level.run(ran);
			}
			std::fprintf(stderr, "  %s commander %d: %.0f s\n", mod, commander, ran);
			for (int team : {1, 2}) {
				// (level.titan's answer is one static, overwritten by the next call: copied.)
				const auto* found = level.titan(team);
				CHECK(found && found->hasTarget);
				if (!found || !found->hasTarget) continue;
				const auto info = *found;
				const auto* titan = &info;
				const float ordered = std::hypot(titan->target.x - start[team].x, titan->target.z - start[team].z);
				const float moved = std::hypot(titan->position.x - start[team].x, titan->position.z - start[team].z);
				float silo = 1e9f;
				for (const auto& s : level.world->missileSilos()) {
					silo = std::min(silo, std::hypot(titan->target.x - s.position.x, titan->target.z - s.position.z));
				}
				std::fprintf(stderr, "  %s commander %d team %d: order %.0f m from the start, moved %.0f m, %.0f m from a silo, blocks %d, uav %d\n",
					mod, commander, team, ordered, moved, silo, blocks(team, titan->target), uav[team]);
				if (!commander) {
					CHECK(ordered < 5 && moved < 5 && !uav[team]);
					continue;
				}
				CHECK(ordered > 30 && moved > 100 && silo <= 125);
				CHECK(!blocks(team, titan->target));
				CHECK(uav[team]);
				CHECK(!strike[team]);
			}
			if (!commander) continue;
			// The silo each Titan went to, taken: its missile reaches the enemy, not its own Titan above it. (No bots
			// meanwhile: none takes the silos back, and the Titans hold their orders.)
			for (int id : crew) {
				level.world->removePlayer(id);
			}
			crew.clear();
			std::map<int, float> before;
			for (int team : {1, 2}) {
				const auto info = *level.titan(team);
				const auto* titan = &info;
				const auto silos = level.world->missileSilos();
				const game::GameWorld::SiloInfo* nearest = nullptr;
				for (const auto& s : silos) {
					if (!nearest || std::hypot(titan->target.x - s.position.x, titan->target.z - s.position.z)
							< std::hypot(titan->target.x - nearest->position.x, titan->target.z - nearest->position.z)) {
						nearest = &s;
					}
				}
				CHECK(nearest != nullptr);
				if (nearest) level.world->setControlPointTeam(nearest->controlPoint, team);
			}
			for (int team : {1, 2}) {
				before[team] = level.titan(team)->hitPoints;
			}
			// Up to 175 s, done once each Titan's missile has hurt the enemy's.
			const float hit = level.runUntil(175, [&] {
				return level.titan(2)->hitPoints < before[2] && level.titan(1)->hitPoints < before[1];
			});
			std::fprintf(stderr, "  %s: missiles hit after %.0f s\n", mod, hit);
			for (int team : {1, 2}) {
				const float own = level.titan(team)->hitPoints, enemy = level.titan(3 - team)->hitPoints;
				std::fprintf(stderr, "  %s team %d: own Titan %.0f -> %.0f, enemy's %.0f -> %.0f\n", mod, team, before[team], own, before[3 - team], enemy);
				CHECK(enemy < before[3 - team]);
			}
			// The EU's shield down: the PAC Titan goes beside it.
			addBots();
			level.world->setHitPoints(level.titan(2)->object, level.titan(2)->maxHitPoints * 0.59f);
			// Up to 25 s, done once the PAC order is in the ring and clear of the missile paths.
			const float ordered = level.runUntil(25, [&] {
				const auto pac = *level.titan(1);
				const auto eu = *level.titan(2);
				const float apart = pac.radius + eu.radius;
				const float beside = std::hypot(pac.target.x - eu.position.x, pac.target.z - eu.position.z);
				return beside >= apart + 20 && beside <= apart + 90 && !blocks(1, pac.target);
			});
			std::fprintf(stderr, "  %s: PAC ordered beside after %.0f s\n", mod, ordered);
			const auto pacInfo = *level.titan(1);
			const auto euInfo = *level.titan(2);
			const auto* pac = &pacInfo;
			const auto* eu = &euInfo;
			const float apart = pac->radius + eu->radius;
			const float beside = std::hypot(pac->target.x - eu->position.x, pac->target.z - eu->position.z);
			std::fprintf(stderr, "  %s: PAC order %.0f m from the EU Titan (radii %.0f), blocks %d\n", mod, beside, apart, blocks(1, pac->target));
			CHECK(beside >= apart + 20 && beside <= apart + 90); // the ring: radii + 30 m (or 50 m further)
			CHECK(!blocks(1, pac->target));
		}
	}
}

TEST(Titan_BotCommanderMovesTheTitans_Off) { botCommanderMovesTheTitans(false); }
TEST(Titan_BotCommanderMovesTheTitans_On) { botCommanderMovesTheTitans(true); }

// A gun hangs under the hull; its control station inside (an unarmoured
// child of the gun's bundle, eu_controlstation_v2_g) is the gun's to the
// repair tool: 0x004cc380 walks a hit node up (+0x34) to the nearest armour
// (+0x48). The gun's wreck puts its whole subtree in its wreck state, by
// each node's own mesh and nothing else: the look (0x00651c60: three
// geometries, so the wreck geometry, not hidden) and the collision
// (0x006539f0 -> 0x006e5df0: the station's second sub-geometry, the same
// shape as its first), so a player's tool aimed at the station brings the
// gun back (canBeRepairedWhenWreck 1).
TEST(Titan_RepairToolOnGunStationMendsTheGun)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	TitanLevel level(gameDir, "Bridge_at_Remagen", 48, true, "mods/bf2142");
	CHECK(level.loaded);
	if (!level.loaded) return;
	const int team = 2;
	const int id = level.world->addPlayer("Engineer", team, false);
	level.world->setKit(id, "EU_Anti-Vehicle", "us_light_soldier");
	CHECK(level.world->spawnSoldier(id));
	int mended = 0, tried = 0;
	const uint32_t titan = level.titan(team)->object;
	for (const auto& part : level.world->titanParts(team)) {
		if (part.kind != game::GameWorld::TitanPartInfo::Gun) continue;
		const bool aa = part.name.find("aacannon") != std::string::npos;
		const std::string station = part.name + "_hub/" + part.name + (aa ? "/eu_controlstation_v2_aa" : "/eu_controlstation_v2_g");
		CHECK(level.world->titanPartLook(titan, station) == 0);
		level.world->applyDamage(part.id, 1e6f);
		CHECK(level.world->hitPoints(part.id) <= 0);
		level.run(0.1f);
		CHECK(level.world->titanPartLook(titan, station) == 1); // its wreck geometry
		CHECK(level.world->titanPartLook(titan, part.name + "_hub/" + part.name) == 1);
		const auto meshes = level.world->titanPartMeshes(part.id);
		CHECK(meshes.size() >= 2); // the gun's own and its station's
		bool done = false;
		// Any of its meshes a soldier can stand by (the ground cannons': only the station).
		for (int k = 0; k < 16 * static_cast<int>(meshes.size()) && !done; ++k) {
			const physics::Vec3 station = meshes[static_cast<size_t>(k / 16)];
			const float a = static_cast<float>(k % 8) * 6.2831853f / 8, r = k % 16 < 8 ? 1.5f : 2.2f;
			game::GameWorld::PlayerInfo info;
			CHECK(level.world->playerInfo(id, info));
			if (!level.world->setSoldierPosition(info.soldier, station + physics::Vec3 {std::sin(a) * r, 0.2f, std::cos(a) * r})) continue;
			level.run(0.5f);
			level.world->playerInfo(id, info);
			if (std::fabs(info.position.y - station.y) > 1.5f) continue;
			++tried;
			const float before = level.world->hitPoints(part.id);
			for (int tick = 0; tick < 90; ++tick) {
				level.world->playerInfo(id, info);
				const physics::Vec3 d = station + physics::Vec3 {0, 0.8f, 0} - (info.position + physics::Vec3 {0, 1.6f, 0});
				game::SoldierInput input;
				input.turn = std::remainder(std::atan2(d.x, d.z) * 57.29578f - info.yaw, 360.0f);
				input.aimPitch = std::atan2(d.y, std::hypot(d.x, d.z)) * 57.29578f;
				input.hasPitch = true;
				input.selectItem = tick == 0 ? 4 : 0;
				input.fire = tick > 30;
				level.world->setInput(id, input);
				level.run(1 / 30.0f);
			}
			done = level.world->hitPoints(part.id) > before;
			if (done) {
				// The ability bar reads the gun's own armour (0x007c3af0: hit points
				// over maxHitPoints), below 0 while it is a wreck.
				game::GameWorld::AbilityBarInfo bar;
				const float share = level.world->hitPoints(part.id) / 1000.0f;
				CHECK(level.world->abilityBar(id, bar) && bar.targets.size() == 1);
				CHECK(!bar.targets.empty() && share < 0 && std::fabs(bar.targets[0] - share) < 1e-3f);
				if (mended == 0) {
					// Working again (above 0): the share fills the ring.
					level.world->setHitPoints(part.id, 400);
					for (int tick = 0; tick < 3; ++tick) {
						level.run(1 / 30.0f);
					}
					CHECK(level.world->abilityBar(id, bar) && bar.targets.size() == 1);
					CHECK(!bar.targets.empty() && bar.targets[0] > 0.39f && bar.targets[0] < 0.5f);
				}
			}
		}
		mended += done;
		std::fprintf(stderr, "  %s: %s\n", part.name.c_str(), done ? "mended" : "not mended");
	}
	CHECK(tried > 0);
	CHECK(mended == 6);
}

// Camp Gibraltar's chain-link fence (Chicken_Wire_Thin, a 3 mm pair of
// faces) lets rounds through: the way out (slot 0x7c, 0x005eb094) is the far
// face met from its front, found even when the hit lies on the pair.
TEST(CampGibraltar_BulletsPassTheChainLinkFence)
{
	REMASTER_ONLY();
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	TitanLevel level(gameDir, "Camp_Gibraltar", 32, true, "mods/Project_Remaster_v17_Final", true, nullptr, "gpm_cq");
	if (!level.loaded) return;
	for (const auto& object : level.objects.objects()) {
		if (object->objectTemplate()->name() != "fence_industry_16m") continue;
		const auto p = object->position();
		const float yaw = object->rotation().x * 3.14159265f / 180.0f;
		const physics::Vec3 across {std::cos(yaw), 0, -std::sin(yaw)};
		const physics::Vec3 from = physics::Vec3 {p.x, p.y + 1.0f, p.z} + across * -5.0f + physics::Vec3 {std::sin(yaw), 0, std::cos(yaw)} * 0.3f;
		level.world->launchProjectile("eu_smg_Projectile", from, across * 400.0f);
		for (int i = 0; i < 4; ++i) level.world->tick(1 / 30.0f);
		bool fence = false;
		for (const auto& impact : level.world->impacts()) fence = fence || impact.object == object->id();
		CHECK(fence);
		CHECK(level.world->impacts().size() > 1 || !level.world->projectiles().empty());
		return;
	}
	CHECK(false);
}

// A round leaves the eye 0.5 m along the aim; a soldier beside a thin solid
// (the Titans' door shield, the portable shield's slab, a fence) starts it
// past the surface, which a ray from there never crosses: it starts at the
// eye then.
TEST(CampGibraltar_ShotsAtAnAdjacentFenceHit)
{
	REMASTER_ONLY();
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	TitanLevel level(gameDir, "Camp_Gibraltar", 32, true, "mods/Project_Remaster_v17_Final", true, nullptr, "gpm_cq");
	if (!level.loaded) return;
	world::Object* soldier = level.world->spawnPlayer(2);
	CHECK(soldier != nullptr);
	if (!soldier) return;
	for (int i = 0; i < 60; ++i) level.world->tick(1 / 30.0f); // the weapon is up
	const float yaw = soldier->rotation().x * 3.14159265f / 180.0f;
	const physics::Vec3 f {std::sin(yaw), 0, std::cos(yaw)};
	for (const auto& object : level.objects.objects()) {
		if (object->objectTemplate()->name() != "fence_industry_16m") continue;
		const auto p = object->position();
		const physics::Vec3 centre {p.x, p.y + 1.0f, p.z};
		physics::CollisionWorld::Hit face {};
		if (!level.world->staticCollision().raycast(centre - f * 20.0f, centre, face) || face.owner != object->id()) continue;
		const physics::Vec3 feet = face.point - f * 0.15f - physics::Vec3 {0, 1.08f, 0}; // the crouched eye is 1.08 m up
		game::SoldierInput input;
		input.pose = game::SoldierPose::Crouch;
		input.fire = true;
		const size_t before = level.world->impacts().size();
		for (int i = 0; i < 4; ++i) {
			if (!level.world->setSoldierPosition(soldier->id(), feet)) break; // held at the fence
			level.world->setPlayerInput(input);
			level.world->tick(1 / 30.0f);
		}
		bool hit = false;
		for (size_t i = before; i < level.world->impacts().size(); ++i) hit = hit || level.world->impacts()[i].object == object->id();
		CHECK(hit);
		return;
	}
	CHECK(false);
}

// enhanced.botTitan: boarders set down on the enemy Titan's deck with its
// shield down shoot its consoles from spots their rounds reach (not through
// a window's glass), and with the consoles gone, from inside the core room, the core.
TEST(Titan_BotBoardersDestroyConsolesAndCore)
{
	REMASTER_ONLY();
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	const char* mod = "mods/Project_Remaster_v17_Final";
	TitanLevel level(gameDir, "Suez_Canal", 48, true, mod);
	CHECK(level.loaded);
	if (!level.loaded) return;
	game::BotSettings settings;
	loadAircraftAi(level, settings);
	const bool enhanced = true;
	settings.enhanced = &enhanced;
	settings.botTitan = &enhanced;
	game::BotManager bots(*level.world, settings);
	const auto* found = level.titan(2);
	CHECK(found != nullptr);
	if (!found) return;
	const uint32_t eu = found->object;
	level.world->setHitPoints(eu, found->maxHitPoints * 0.59f);
	level.run(1);
	const std::vector<physics::Vec3> spots = bots.titanLandingSpots(2, 1);
	CHECK(!spots.empty());
	if (spots.empty()) return;
	std::vector<int> boarders;
	for (int i = 0; i < 6; ++i) {
		const int id = level.world->addPlayer("Boarder" + std::to_string(i), 1, true);
		CHECK(level.world->spawnSoldier(id));
		game::GameWorld::PlayerInfo info;
		CHECK(level.world->playerInfo(id, info));
		CHECK(level.world->setSoldierPosition(info.soldier, spots[(i * spots.size()) / 6] + physics::Vec3 {0, 1, 0}));
		boarders.push_back(id);
	}
	float t = 0, consolesAt = -1, coreAt = -1, coreLeft = 1e9f;
	size_t respawns = 0;
	const bool diag = std::getenv("BF2142_TITAN_DIAG") != nullptr;
	if (diag) {
		for (size_t i = 0; i < 6; ++i) {
			const physics::Vec3 l = level.world->titanToLocal(eu, spots[(i * spots.size()) / 6]);
			std::fprintf(stderr, "  spot %.1f %.1f %.1f of %zu\n", l.x, l.y, l.z, spots.size());
		}
		level.sink = [&](const std::string& event, const game::ScriptArgs&) {
			if (event == "PlayerKilled") std::fprintf(stderr, "  %.1f s: %s\n", t, event.c_str());
		};
	}
	level.afterTick = [&] {
		bots.update(1 / 30.0f);
		t += 1 / 30.0f;
		const auto parts = level.world->titanParts(2, eu);
		int consoles = 0;
		bool core = false;
		for (const auto& p : parts) {
			consoles += p.kind == game::GameWorld::TitanPartInfo::Console && !p.wreck;
			core = core || (p.kind == game::GameWorld::TitanPartInfo::Core && p.wreck);
		}
		if (consoles == 0 && consolesAt < 0) consolesAt = t;
		if (core && coreAt < 0) coreAt = t;
		for (const auto& p : parts) {
			if (p.kind == game::GameWorld::TitanPartInfo::Core) coreLeft = std::min(coreLeft, p.hitPoints);
		}
		// Kept alive (the test is the boarders' way and aim, not their fights); one that died or leaves (its
		// rounds spent) comes back with a new kit on the next landing spot, as a respawn on a transport would.
		for (int id : boarders) {
			game::GameWorld::PlayerInfo info;
			if (!level.world->playerInfo(id, info)) continue;
			if (info.alive && bots.behaviour(id) == "TitanLeave") {
				level.world->setHitPoints(info.soldier, 0);
				continue;
			}
			if (info.alive) {
				level.world->setHitPoints(info.soldier, 100);
			} else if (level.world->spawnSoldier(id) && level.world->playerInfo(id, info)) {
				level.world->setSoldierPosition(info.soldier, spots[(++respawns * 7919) % spots.size()] + physics::Vec3 {0, 1, 0});
			}
		}
		const int tick = static_cast<int>(std::lround(t * 30));
		if (diag && tick % (30 * 15) == 0) {
			std::fprintf(stderr, "  %.0f s: consoles", t);
			for (const auto& p : parts) {
				if (p.kind == game::GameWorld::TitanPartInfo::Console || p.kind == game::GameWorld::TitanPartInfo::Core) {
					std::fprintf(stderr, " %s %.0f/%.0f", p.kind == game::GameWorld::TitanPartInfo::Core ? "core" : "c", p.hitPoints, p.maxHitPoints);
				}
			}
			std::fprintf(stderr, "\n");
			for (const auto& p : parts) {
				physics::Vec3 aim;
				if (p.kind == game::GameWorld::TitanPartInfo::Console && level.world->titanPartAimPoint(p.id, aim)) {
					const physics::Vec3 l = level.world->titanToLocal(eu, p.position);
					std::fprintf(stderr, "    console %x %s at %.1f %.1f %.1f aim %.1f %.1f %.1f\n", p.id, p.name.c_str(), l.x, l.y, l.z, aim.x, aim.y, aim.z);
				}
			}
			for (int id : boarders) {
				game::GameWorld::PlayerInfo info;
				level.world->playerInfo(id, info);
				const physics::Vec3 l = level.world->titanToLocal(eu, info.position);
				std::string ammo;
				for (const auto& w : level.world->weaponAmmo(id)) {
					ammo += " " + w.weapon + (w.inHand ? "*" : "") + " " + std::to_string(w.inMag) + "/" + std::to_string(w.rounds);
				}
				std::fprintf(stderr, "    %d %s alive %d local %.1f %.1f %.1f fire %d mag %d:%s\n", id, bots.behaviour(id).c_str(), info.alive, l.x, l.y, l.z,
					bots.lastInputFor(id).fire, info.roundsInMag, ammo.c_str());
			}
		}
	};
	level.run(600);
	std::fprintf(stderr, "  consoles down at %.0f s, core at %.0f s, %zu respawns\n", consolesAt, coreAt, respawns);
	CHECK(consolesAt > 0);
	// The core is 40000 hit points to small arms: the boarders reach it and hurt it (the whole of it takes a
	// long while).
	std::fprintf(stderr, "  core down to %.0f\n", coreLeft);
	CHECK(coreLeft < 38000);
}

// A round that has gone through the fence goes on to the next thin solid: the
// railing behind it is hit as well (each way out costs its own loss and turns
// the heading a little, so the railing's thin bars are swept).
TEST(CampGibraltar_ShotsThroughTheFenceHitARailingBehindIt)
{
	REMASTER_ONLY();
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	TitanLevel level(gameDir, "Camp_Gibraltar", 32, true, "mods/Project_Remaster_v17_Final", true, nullptr, "gpm_cq");
	if (!level.loaded) return;
	world::ObjectTemplate* railing = level.templates.find("pedestrian_railing_8m_c");
	CHECK(railing != nullptr);
	for (const auto& object : level.objects.objects()) {
		if (!railing || object->objectTemplate()->name() != "fence_industry_16m") continue;
		const auto p = object->position();
		const float yaw = object->rotation().x * 3.14159265f / 180.0f;
		const physics::Vec3 across {std::cos(yaw), 0, -std::sin(yaw)};
		const physics::Vec3 forward {std::sin(yaw), 0, std::cos(yaw)};
		const physics::Vec3 behind = physics::Vec3 {p.x, p.y, p.z} + across * 2.0f;
		world::Object* rail = level.objects.create(railing, {behind.x, behind.y, behind.z});
		rail->setRotation({object->rotation().x, 0, 0});
		for (int i = 0; i < 3; ++i) level.world->tick(1 / 30.0f);
		int viaFence = 0, alone = 0;
		bool fence = false;
		// The railing's bars are thin, and each way out turns the heading a little: sweep the heights.
		for (int k = 0; k < 24; ++k) {
			const float h = 0.05f * (k + 1);
			for (const bool through : {true, false}) {
				const size_t before = level.world->impactsTotal();
				const physics::Vec3 from = physics::Vec3 {p.x, p.y + h, p.z} + across * (through ? -5.0f : 0.8f);
				level.world->launchProjectile("eu_smg_Projectile", from, across * 400.0f);
				for (int i = 0; i < 6; ++i) level.world->tick(1 / 30.0f);
				const size_t fresh = std::min<size_t>(level.world->impactsTotal() - before, level.world->impacts().size());
				for (size_t n = level.world->impacts().size() - fresh; n < level.world->impacts().size(); ++n) {
					const auto& impact = level.world->impacts()[n];
					fence = fence || impact.object == object->id();
					if (impact.object == rail->id()) ++(through ? viaFence : alone);
				}
			}
		}
		CHECK(alone > 0);
		const bool back = viaFence > 0;
		CHECK(fence);
		CHECK(back);
		return;
	}
	CHECK(false);
}

// Project Remaster's APC pod seats (equipment Passenger, their Armament
// plug-in commented out) count none of their machine gun (AIDLL 0x100d3b80
// reads the AI object's Armament only; 0x100d3e70's x2 needs it too): the
// seat is worth its move only, 20 x 0.5 x 0.3 behind a teammate driving
// (not of the bot's squad), nothing without a driver.
TEST(Bots_RemasterApcPodSeatsCountNoGun)
{
	REMASTER_ONLY();
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Backstab", 16, true, "mods/Project_Remaster_v17_Final", false, nullptr, "gpm_coop");
	CHECK(level.loaded);
	if (!level.loaded) {
		return;
	}
	game::BotSettings settings;
	loadAircraftAi(level, settings);
	float x = 0;
	for (const char* name : {"eu_apc", "as_apc"}) {
		for (const bool driven : {false, true}) {
			x += 40;
			const float z = 0;
			world::Object* apc = level.objects.create(level.templates.find(name), {x, level.world->terrainHeight(x, z) + 2.5f, z});
			CHECK(apc != nullptr);
			if (!apc) {
				return;
			}
			apc->setTeam(2);
			level.run(1.0f);
			// Aboard with the use key from beside the hull (the first free seat, the driver's first).
			const auto board = [&](const char* who, bool ai) {
				const int id = level.world->addPlayer(who, 2, ai);
				CHECK(level.world->spawnSoldier(id));
				game::GameWorld::PlayerInfo p;
				level.world->playerInfo(id, p);
				const auto at = apc->position();
				level.world->setSoldierPosition(p.soldier, {at.x, at.y, at.z});
				game::SoldierInput use;
				use.use = true;
				level.world->setInput(id, use);
				level.run(1 / 30.0f);
				level.world->setInput(id, {});
				level.run(1 / 30.0f);
				level.world->playerInfo(id, p);
				CHECK(p.vehicle == apc->id());
				return id;
			};
			if (driven) {
				board("Driver", false);
			}
			const int bot = board("Bot", true);
			int podSeat = -1;
			const auto seats = level.world->vehicleSeats(apc->id());
			for (size_t i = 0; i < seats.size() && podSeat < 0; ++i) {
				std::string seat = seats[i].name;
				std::transform(seat.begin(), seat.end(), seat.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				podSeat = seat.find("podcannon") != std::string::npos ? static_cast<int>(i) : -1;
			}
			CHECK(podSeat > 1);
			game::SoldierInput input;
			input.switchSeat = podSeat + 1;
			level.world->setInput(bot, input);
			level.run(1 / 30.0f);
			level.world->setInput(bot, {});
			level.run(1 / 30.0f);
			game::GameWorld::PlayerInfo info;
			CHECK(level.world->playerInfo(bot, info) && info.vehicle == apc->id() && info.seat == podSeat);
			game::BotManager bots(*level.world, settings);
			bots.update(1 / 30.0f); // the bot known, before its input reaches the world
			CHECK(bots.equipment(bot) == "Passenger");
			const float value = bots.seatValueFor(bot, apc->id(), podSeat);
			std::printf("  %s pod seat %d %s: %.3f\n", name, podSeat, driven ? "driven" : "no driver", value);
			if (driven) {
				CHECK(std::fabs(value - 3.0f) < 0.05f);
			} else {
				CHECK(value == 0);
			}
			level.world->removePlayer(bot);
		}
	}
}

// Project Remaster's Titan gun hubs name an auto controller
// (setAutoControllerTemplateName SentryGunAApac / SentryGunAA / Co_Auto /
// SentryGunCannon, AI/AutoControllers.ai): with no one at the console, each
// Titan's AA gun turns on an enemy transport hovering in reach and fires at
// it (the AIDLL bot the manager puts in the seat, GameWorld::
// stepSeatControllers), stops while a person holds the seat and starts again
// once they leave; a ground cannon fires at an enemy soldier below and its
// shells, slow and dropping, land on him (the AI's ballistic lead), and
// holds its fire at one past its reach (the fire plan's on-target test).
TEST(Titan_RemasterAAAutoControllerFiresAtTransport)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	const char* mod = "mods/Project_Remaster_v17_Final";
	if (!gameDir || !test::runs(mod)) return;
	for (const int team : {1, 2}) {
		TitanLevel level(gameDir, "Highway_Tampa", 48, false, mod);
		CHECK(level.loaded);
		if (!level.loaded) return;
		game::BotSettings settings;
		loadAircraftAi(level, settings);
		CHECK(settings.autoController(team == 1 ? "SentryGunAApac" : "SentryGunAA") != nullptr);
		game::BotManager bots(*level.world, settings); // before the spawn: the manager takes the hubs then
		level.world->startRound();
		level.run(0.5f);
		const int enemy = 3 - team;
		const uint32_t titan = level.world->titanOf(team);
		CHECK(titan != 0);
		if (!titan) return;
		const auto seats = level.world->vehicleSeats(titan);
		int aa = -1, ground = -1;
		for (size_t i = 0; i < seats.size(); ++i) {
			if (aa < 0 && seats[i].name.find("aacannon") != std::string::npos) aa = static_cast<int>(i);
			if (ground < 0 && seats[i].name.find("groundcanon") != std::string::npos) ground = static_cast<int>(i);
		}
		CHECK(aa >= 0 && ground >= 0);
		if (aa < 0 || ground < 0) return;
		std::set<uint32_t> counted;
		const auto rounds = [&](const physics::Vec3* near) {
			int n = 0;
			for (const auto& p : level.world->projectiles()) {
				if (p.shooter == titan && p.player == -1 && (!near || physics::lengthSquared(p.origin - *near) < 8.0f * 8.0f)
					&& counted.insert(p.serial).second) {
					++n;
				}
			}
			return n;
		};
		// No enemy about: the guns hold their fire.
		int fired = 0;
		level.afterTick = [&] { fired += rounds(nullptr); };
		level.run(2);
		CHECK(fired == 0);
		// An enemy transport 300 m off the hub, 15 degrees up and off its aim.
		physics::Vec3 eye;
		physics::Mat3 hull;
		float yaw = 0, pitch = 0;
		CHECK(level.world->gunFrame(titan, aa, eye, hull) && level.world->gunAim(titan, aa, yaw, pitch));
		const game::GameWorld::SeatLayout& seat = seats[static_cast<size_t>(aa)];
		const float bearing = std::isfinite(seat.minYaw) ? seat.frameYaw + (seat.minYaw + seat.maxYaw) / 2 + 10 : yaw + 40;
		const float up = 15 * 3.14159265f / 180, round = bearing * 3.14159265f / 180;
		const physics::Vec3 at = eye + hull.transform({std::sin(round) * std::cos(up), std::sin(up), std::cos(round) * std::cos(up)}) * 300.0f;
		world::Object* transport = level.objects.create(level.templates.find(team == 1 ? "eu_at" : "as_at"), {at.x, at.y, at.z});
		CHECK(transport != nullptr);
		if (!transport) return;
		transport->setTeam(enemy);
		const uint32_t transportId = transport->id();
		level.run(2 / 30.0f);
		level.world->setHitPoints(transportId, 1e9f); // it outlives the rounds
		const int pilot = level.world->addPlayer("Pilot", enemy, false);
		CHECK(level.world->spawnSoldier(pilot));
		physics::Vec3 entry;
		CHECK(level.world->entryPoint(transportId, entry));
		game::GameWorld::PlayerInfo info;
		level.world->playerInfo(pilot, info);
		level.world->setSoldierPosition(info.soldier, {entry.x, entry.y - 1.0f, entry.z});
		game::SoldierInput use;
		use.use = true;
		level.world->setInput(pilot, use);
		level.run(1 / 30.0f);
		level.world->setInput(pilot, {});
		const auto pilotAboard = [&] {
			game::GameWorld::PlayerInfo p;
			return level.world->playerInfo(pilot, p) && p.alive && p.vehicle == transportId && level.objects.find(transportId);
		};
		CHECK(pilotAboard());
		// The transport held where it hovers; the gun's own rounds counted.
		float aimError = 1e9f;
		level.afterTick = [&] {
			level.world->setBodyVelocity(transportId, {});
			physics::Vec3 from;
			physics::Mat3 frame;
			level.world->gunFrame(titan, aa, from, frame);
			fired += rounds(&from);
			for (const auto& p : level.world->projectiles()) {
				if (p.shooter == titan && p.player == -1 && p.age < 0.1f && physics::lengthSquared(p.origin - from) < 8.0f * 8.0f) {
					const physics::Vec3 to = physics::Vec3 {transport->position().x, transport->position().y, transport->position().z} - p.origin;
					const float c = physics::dot(to, p.velocity) / std::sqrt(physics::lengthSquared(to) * physics::lengthSquared(p.velocity));
					aimError = std::min(aimError, std::acos(std::clamp(c, -1.0f, 1.0f)) * 57.29578f);
				}
			}
		};
		fired = 0;
		level.run(10);
		CHECK(pilotAboard());
		if (!pilotAboard()) return;
		level.world->gunAim(titan, aa, yaw, pitch);
		level.world->gunFrame(titan, aa, eye, hull);
		const physics::Vec3 aim = hull.untransform(physics::Vec3 {transport->position().x, transport->position().y, transport->position().z} - eye);
		const float wantYaw = std::atan2(aim.x, aim.z) * 57.29578f;
		const float wantPitch = std::atan2(aim.y, std::sqrt(aim.x * aim.x + aim.z * aim.z)) * 57.29578f;
		std::fprintf(stderr, "  %s: gun %.1f/%.1f, transport at %.1f/%.1f (%.0f m), %d rounds, nearest %.1f degrees off\n",
			seat.name.c_str(), yaw, pitch + seat.restPitch, wantYaw, wantPitch, std::sqrt(physics::lengthSquared(aim)), fired, aimError);
		CHECK(std::fabs(std::remainder(yaw - wantYaw, 360.0f)) < 3);
		CHECK(std::fabs(pitch + seat.restPitch - wantPitch) < 3);
		CHECK(fired > 0);
		CHECK(aimError < 3);
		// A gunner of the Titan takes the console: the auto controller stops.
		const int gunner = level.world->addPlayer("Gunner", team, false);
		CHECK(level.world->spawnSoldier(gunner));
		level.world->playerInfo(gunner, info);
		CHECK(level.world->setSoldierPosition(info.soldier, level.titan(team)->position + physics::Vec3 {0, 11, -30}));
		float radius = 0;
		int first = -1;
		CHECK(level.world->titanGunEntry(gunner, entry, radius, first));
		CHECK(level.world->setSoldierPosition(info.soldier, entry - physics::Vec3 {0, 1, 0}));
		level.world->setInput(gunner, use);
		level.run(0.1f);
		game::SoldierInput input;
		input.switchSeat = aa + 1;
		level.world->setInput(gunner, input);
		level.run(0.1f);
		level.world->setInput(gunner, {});
		CHECK(level.world->playerInfo(gunner, info) && info.vehicle == titan && info.seat == aa);
		fired = 0;
		level.run(3);
		CHECK(fired == 0);
		CHECK(pilotAboard());
		// His own fire isn't the auto controller's to send (HostedGame::sendAutoFires).
		input = {};
		input.fire = true;
		level.world->setInput(gunner, input);
		level.run(1);
		CHECK(level.world->seatFireArm(titan, aa, 0) && level.world->seatFireArm(titan, aa, 0)->cycling());
		CHECK(level.world->autoFires().empty());
		// Out again: the auto controller takes the seat back and fires on.
		level.world->setInput(gunner, use);
		level.run(1 / 30.0f);
		level.world->setInput(gunner, {});
		CHECK(level.world->playerInfo(gunner, info) && info.vehicle != titan);
		fired = 0;
		level.run(3);
		std::fprintf(stderr, "  after the gunner left: %d rounds\n", fired);
		CHECK(fired > 0);
		// A ground cannon and an enemy soldier on the ground in front of it.
		level.world->removePlayer(pilot);
		level.run(1);
		CHECK(level.world->gunFrame(titan, ground, eye, hull) && level.world->gunAim(titan, ground, yaw, pitch));
		const game::GameWorld::SeatLayout& cannon = seats[static_cast<size_t>(ground)];
		const float side = std::isfinite(cannon.minYaw) ? cannon.frameYaw + (cannon.minYaw + cannon.maxYaw) / 2 : yaw;
		const physics::Vec3 out = hull.transform({std::sin(side * 3.14159265f / 180), 0, std::cos(side * 3.14159265f / 180)});
		const float across = std::sqrt(out.x * out.x + out.z * out.z);
		// The barrel pitches 5..75 degrees down only: from the deck its 75 m/s
		// shells reach some 290 m out over flat ground. At 400 m the solution
		// lies above the barrel's reach and the gun holds its fire.
		const float farX = eye.x + out.x / across * 400, farZ = eye.z + out.z / across * 400;
		const int soldier = level.world->addPlayer("Infantry", enemy, false);
		CHECK(level.world->spawnSoldier(soldier));
		level.world->playerInfo(soldier, info);
		CHECK(level.world->setSoldierPosition(info.soldier, {farX, level.world->terrainHeight(farX, farZ) + 0.1f, farZ}));
		fired = 0;
		level.afterTick = [&] {
			physics::Vec3 from;
			physics::Mat3 frame;
			level.world->gunFrame(titan, ground, from, frame);
			fired += rounds(&from);
		};
		level.run(8);
		std::fprintf(stderr, "  %s at a soldier 400 m out: %d rounds\n", cannon.name.c_str(), fired);
		CHECK(fired == 0);
		const float x = eye.x + out.x / across * 200, z = eye.z + out.z / across * 200;
		CHECK(level.world->setSoldierPosition(info.soldier, {x, level.world->terrainHeight(x, z) + 0.1f, z}));
		const float health = level.world->hitPoints(info.soldier);
		fired = 0;
		level.run(8);
		game::GameWorld::PlayerInfo after;
		level.world->playerInfo(soldier, after);
		const bool hurt = !after.alive || after.soldier != info.soldier || level.world->hitPoints(info.soldier) < health;
		std::fprintf(stderr, "  %s at a soldier 200 m out (%.0f m below): %d rounds, %s\n", cannon.name.c_str(),
			eye.y - level.world->terrainHeight(x, z), fired, hurt ? "hurt" : "unhurt");
		CHECK(fired > 0);
		CHECK(hurt);
	}
}

// A joined client fires its own copies of those guns (0x005ca2e0 sends each
// change of a seat's fire state with the seat's own ghost, event 0x3b; the
// client's 0x00512ee0 -> 0x005b84e0 presses its gun): as many rounds as the
// server's, from the same seats, with one loop a press, that hurt nothing.
TEST(Titan_JoinedClientFiresTheHubGuns)
{
	REMASTER_ONLY();
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	const char* mod = "mods/Project_Remaster_v17_Final";
	if (!gameDir) return;
	const std::string aaGun = "EU_AAcannon_Firearm_Barrel", aaRound = "eu_AACannon_Firearm_Projectile",
					  groundRound = "eu_groundcanone3_GroundCannon_Projectile";
	TitanLevel level(gameDir, "Highway_Tampa", 48, false, mod), joined(gameDir, "Highway_Tampa", 0, false, mod);
	CHECK(level.loaded && joined.loaded);
	if (!level.loaded || !joined.loaded) return;
	game::BotSettings settings;
	loadAircraftAi(level, settings);
	game::BotManager bots(*level.world, settings);
	level.world->startRound();
	level.run(0.5f);
	const uint32_t titan = level.world->titanOf(1);
	world::Object* real = titan ? level.objects.find(titan) : nullptr;
	CHECK(real != nullptr);
	if (!real) return;
	const auto seats = level.world->vehicleSeats(titan);

	game::GameLogic logic;
	logic.startRound();
	host::HostSetup setup;
	setup.level = "Highway_Tampa";
	setup.gameMode = "gpm_ti";
	setup.gamePort = setup.queryPort = 0;
	host::HostedGame hosted(*level.world, logic, level.templates, setup);
	net::GameClient client;
	client.world().setGhostTemplates([&](uint32_t id) {
		const world::ObjectTemplate* t = level.templates.findById(id);
		return t ? net::ghostTemplateFrom(level.templates, *t) : net::GhostTemplateNode {};
	});
	net::GameClientOptions options;
	options.playerName = "Listener";
	net::UdpServerSocket relay; // between them (deliver, below)
	net::UdpServerSocket::Address server, player;
	CHECK(hosted.start() && relay.bind(0) && net::UdpServerSocket::resolve("127.0.0.1", hosted.gamePort(), server));
	CHECK(client.connect("127.0.0.1", relay.port(), options));

	// The client's copies: the Titan, and the transport its AA guns will fire at.
	world::Object* copy = joined.objects.create(joined.templates.find(real->objectTemplate()->name()), real->position(), real->rotation());
	world::Object *transport = nullptr, *victim = nullptr;
	CHECK(copy != nullptr);
	if (!copy) return;
	joined.world->setRemotePartPose([&](uint32_t object, const std::string& part, world::Vec3& offset, world::Vec3& rotation) {
		net::Vec3f o, r;
		if (object != copy->id() || !client.world().partPose(hosted.ghostOfObject(titan), part, o, r)) {
			return false;
		}
		offset = {o.x, o.y, o.z};
		rotation = {r.x, r.y, r.z};
		return true;
	});
	client::RemoteSeatGuns guns;
	test::GunEars ears(*joined.world, joined.objects, joined.templates, {aaGun});
	std::set<uint32_t> seenThere, seenHere;
	std::map<std::string, int> there, here; // rounds by projectile
	std::map<std::string, int> presses;     // by the seat's gun
	std::set<int> held;
	physics::Vec3 ear;
	// The client has each packet in the tick the host sent it: the relay takes
	// as many datagrams as the host sent, and the client reads until it has had
	// every data packet handed on (Darwin hands the loopback's to an input
	// thread, and no order holds between two sockets). A release that comes a
	// tick later than its press did is a round more on the client, 1.51's too:
	// its gun goes by its own clock until the event (0x00512ee0 -> 0x005b84e0,
	// 0x005d4800).
	size_t handedOn = 0;
	bool lost = false; // one of them: failed once, and no more waiting for it
	const auto deliver = [&](uint64_t due) {
		std::vector<uint8_t> datagram;
		net::UdpServerSocket::Address from;
		while (relay.receiveFrom(datagram, from, due > 0 ? 2000 : 0) > 0) {
			if (from == server) {
				--due;
				net::ConnectedPacket packet;
				handedOn += net::readConnectedPacket(datagram, packet) && packet.type == net::PacketType::Data ? 1 : 0;
			} else {
				player = from;
			}
			CHECK(relay.sendTo(from == server ? player : server, datagram));
		}
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(lost ? 0 : 2);
		do {
			client.update();
		} while (client.packetsReceived() < handedOn && std::chrono::steady_clock::now() < deadline);
		if (!lost) {
			lost = due != 0 || client.packetsReceived() != handedOn;
			CHECK(!lost);
		}
	};
	const auto tick = [&] {
		if (transport) {
			level.world->setBodyVelocity(transport->id(), {});
			joined.world->setBodyVelocity(victim->id(), {});
		}
		level.world->tick(1 / 30.0f);
		const uint64_t sent = net::UdpServerSocket::datagramsSent();
		hosted.tick();
		deliver(net::UdpServerSocket::datagramsSent() - sent);
		client.simulatedTick();
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
		copy->setPosition(real->position());
		copy->setRotation(real->rotation());
		client::takeAutoFires(client.world(), {{hosted.ghostOfObject(titan), copy->id()}}, *joined.world);
		guns.step(*joined.world, {}, 1 / 30.0f);
		joined.world->tick(1 / 30.0f);
		ears.tick({ear.x, ear.y, ear.z});
		for (const auto& p : level.world->projectiles()) {
			if (p.shooter == titan && p.player == -1 && p.settings && seenThere.insert(p.serial).second) ++there[p.settings->name];
		}
		for (const auto& p : joined.world->projectiles()) {
			CHECK(p.visual && p.shooter == copy->id());
			if (p.settings && seenHere.insert(p.serial).second) ++here[p.settings->name];
		}
		for (size_t i = 0; i < seats.size(); ++i) {
			const int seat = static_cast<int>(i);
			if (!joined.world->autoTriggerHeld(copy->id(), seat, false)) {
				held.erase(seat);
			} else if (held.insert(seat).second) {
				++presses[seats[i].weapon];
			}
		}
	};
	const auto run = [&](float seconds) {
		for (int i = 0; i < static_cast<int>(seconds * 30 + 0.5f); ++i) tick();
	};
	for (int i = 0; i < 3000 && !(client.world().localPlayer() >= 0 && client.world().object(hosted.ghostOfObject(titan))); ++i) tick();
	CHECK(client.world().localPlayer() >= 0 && client.world().object(hosted.ghostOfObject(titan)));
	run(1);
	CHECK(there.empty() && here.empty() && presses.empty());
	// On the wire a hub is its own PlayerControlObject's ghost (the Titan's
	// root, without a seat, has the first).
	for (size_t i = 0; i < seats.size(); ++i) {
		for (uint16_t ghost = hosted.ghostOfObject(titan); const net::RemoteObject* o = client.world().object(ghost); ++ghost) {
			if (!o->parts.empty() && o->parts.front().name == seats[i].name) {
				for (const bool press : {true, false}) {
					client.world().apply(net::makeAutoFire({ghost, press, false}));
					client::takeAutoFires(client.world(), {{hosted.ghostOfObject(titan), copy->id()}}, *joined.world);
					CHECK(joined.world->autoTriggerHeld(copy->id(), static_cast<int>(i), false) == press);
				}
				break;
			}
		}
	}

	// Twice a transport manned 300 m off an AA gun (Titan_RemasterAA...).
	int aa = -1, ground = -1;
	for (size_t i = 0; i < seats.size(); ++i) {
		if (aa < 0 && seats[i].name.find("aacannon") != std::string::npos) aa = static_cast<int>(i);
		if (ground < 0 && seats[i].name.find("groundcanon") != std::string::npos) ground = static_cast<int>(i);
	}
	physics::Vec3 eye;
	physics::Mat3 hull;
	float yaw = 0, pitch = 0;
	CHECK(aa >= 0 && ground >= 0 && level.world->gunFrame(titan, aa, eye, hull) && level.world->gunAim(titan, aa, yaw, pitch));
	if (aa < 0 || ground < 0) return;
	ear = eye;
	const float up = 15 * 3.14159265f / 180, round = (yaw + 40) * 3.14159265f / 180;
	const physics::Vec3 at = eye + hull.transform({std::sin(round) * std::cos(up), std::sin(up), std::cos(round) * std::cos(up)}) * 300.0f;
	transport = level.objects.create(level.templates.find("eu_at"), {at.x, at.y, at.z});
	victim = joined.objects.create(joined.templates.find("eu_at"), {at.x, at.y, at.z});
	CHECK(transport && victim);
	if (!transport || !victim) return;
	transport->setTeam(2);
	run(0.1f);
	level.world->setHitPoints(transport->id(), 1e6f);
	joined.world->setHitPoints(victim->id(), 1e6f);
	game::GameWorld::PlayerInfo info;
	for (int engagement = 1; engagement <= 2; ++engagement) {
		const int pilot = level.world->addPlayer("Pilot", 2, false);
		CHECK(level.world->spawnSoldier(pilot));
		physics::Vec3 entry;
		CHECK(level.world->entryPoint(transport->id(), entry) && level.world->playerInfo(pilot, info));
		level.world->setSoldierPosition(info.soldier, {entry.x, entry.y - 1.0f, entry.z});
		game::SoldierInput use;
		use.use = true;
		level.world->setInput(pilot, use);
		run(1 / 30.0f);
		level.world->setInput(pilot, {});
		CHECK(level.world->playerInfo(pilot, info) && info.vehicle == transport->id());
		run(4);
		level.world->removePlayer(pilot);
		run(2);
		std::fprintf(stderr, "  AA, engagement %d: %d rounds on the server, %d on the client, %d presses, %d loops\n", engagement,
			there[aaRound], here[aaRound], presses[aaGun], ears.started[aaGun]);
		CHECK(there[aaRound] >= 10 * engagement && here[aaRound] == there[aaRound]);
		CHECK(presses[aaGun] >= engagement && ears.started[aaGun] == presses[aaGun] && held.empty());
	}
	CHECK(level.world->hitPoints(transport->id()) < 1e6f && joined.world->hitPoints(victim->id()) == 1e6f);

	// Two bursts of the ground cannons at a soldier below, a press each.
	CHECK(level.world->gunFrame(titan, ground, eye, hull) && level.world->gunAim(titan, ground, yaw, pitch));
	const game::GameWorld::SeatLayout& cannon = seats[static_cast<size_t>(ground)];
	const float side = std::isfinite(cannon.minYaw) ? cannon.frameYaw + (cannon.minYaw + cannon.maxYaw) / 2 : yaw;
	const physics::Vec3 out = hull.transform({std::sin(side * 3.14159265f / 180), 0, std::cos(side * 3.14159265f / 180)});
	const float across = std::sqrt(out.x * out.x + out.z * out.z), x = eye.x + out.x / across * 200, z = eye.z + out.z / across * 200;
	const int soldier = level.world->addPlayer("Infantry", 2, false);
	CHECK(level.world->spawnSoldier(soldier) && level.world->playerInfo(soldier, info));
	level.world->setHitPoints(info.soldier, 1e6f);
	CHECK(level.world->setSoldierPosition(info.soldier, {x, level.world->terrainHeight(x, z) + 0.1f, z}));
	run(14);
	level.world->removePlayer(soldier);
	run(2);
	std::fprintf(stderr, "  ground cannons: %d rounds on the server, %d on the client, %d presses\n", there[groundRound], here[groundRound],
		presses[cannon.weapon]);
	CHECK(there[groundRound] >= 20 && here[groundRound] == there[groundRound]);
	CHECK(presses[cannon.weapon] * 10 == there[groundRound] && held.empty());
}

// A server without bots runs the AI's multiplayer settings in place of
// AIDefault.ai (BF2142.exe 0x004d3450: AIDefaultMultiplayer.ai, no bots,
// AutoControllers.ai) and the objects' AI templates, as main does then: the
// PAC Titan's unmanned AA gun still fires at an enemy transport.
TEST(Titan_RemasterAAAutoControllerWithoutBots)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	const char* mod = "mods/Project_Remaster_v17_Final";
	if (!gameDir || !test::runs(mod)) return;
	TitanLevel level(gameDir, "Highway_Tampa", 48, false, mod);
	CHECK(level.loaded);
	if (!level.loaded) return;
	game::BotSettings settings;
	game::registerBotConsoleMethods(level.console, settings);
	std::string out;
	CHECK(level.console.run("AI/AIDefaultMultiplayer.ai", {}, out));
	for (const std::string& script : world::templateScripts(level.files, "Objects/", true)) {
		if (script.size() > 3 && script.compare(script.size() - 3, 3, ".ai") == 0) {
			level.console.run(script, {}, out);
		}
	}
	CHECK(settings.maxBots == 0 && settings.autoController("SentryGunAApac") != nullptr);
	game::BotManager bots(*level.world, settings);
	level.afterTick = [&] { bots.update(1 / 30.0f); };
	level.world->startRound();
	level.run(0.5f);
	const uint32_t titan = level.world->titanOf(1);
	const auto seats = level.world->vehicleSeats(titan);
	int aa = -1;
	for (size_t i = 0; i < seats.size() && aa < 0; ++i) {
		aa = seats[i].name.find("aacannon") != std::string::npos ? static_cast<int>(i) : -1;
	}
	physics::Vec3 eye;
	physics::Mat3 hull;
	float yaw = 0, pitch = 0;
	CHECK(aa >= 0 && level.world->gunFrame(titan, aa, eye, hull) && level.world->gunAim(titan, aa, yaw, pitch));
	if (aa < 0) return;
	const float up = 15 * 3.14159265f / 180, round = (yaw + 40) * 3.14159265f / 180;
	const physics::Vec3 at = eye + hull.transform({std::sin(round) * std::cos(up), std::sin(up), std::cos(round) * std::cos(up)}) * 300.0f;
	world::Object* transport = level.objects.create(level.templates.find("eu_at"), {at.x, at.y, at.z});
	CHECK(transport != nullptr);
	if (!transport) return;
	transport->setTeam(2);
	const uint32_t transportId = transport->id();
	level.run(2 / 30.0f);
	level.world->setHitPoints(transportId, 1e9f);
	const int pilot = level.world->addPlayer("Pilot", 2, false);
	CHECK(level.world->spawnSoldier(pilot));
	physics::Vec3 entry;
	CHECK(level.world->entryPoint(transportId, entry));
	game::GameWorld::PlayerInfo info;
	level.world->playerInfo(pilot, info);
	level.world->setSoldierPosition(info.soldier, {entry.x, entry.y - 1.0f, entry.z});
	game::SoldierInput use;
	use.use = true;
	level.world->setInput(pilot, use);
	level.run(1 / 30.0f);
	level.world->setInput(pilot, {});
	CHECK(level.world->playerInfo(pilot, info) && info.vehicle == transportId);
	std::set<uint32_t> rounds;
	level.afterTick = [&] {
		bots.update(1 / 30.0f);
		level.world->setBodyVelocity(transportId, {});
		for (const auto& p : level.world->projectiles()) {
			if (p.shooter == titan && p.player == -1 && physics::lengthSquared(p.origin - eye) < 8.0f * 8.0f) rounds.insert(p.serial);
		}
	};
	level.run(8);
	std::fprintf(stderr, "  no bots: %zu players, %zu AA rounds at the transport\n", level.world->playerList().size(), rounds.size());
	CHECK(level.world->playerList().size() == 1); // the pilot alone: no bot came
	CHECK(!rounds.empty());
}
namespace {

// Highway_Tampa's Titans under Project Remaster with their auto controllers running and no player yet.
struct AutoGunLevel {
	TitanLevel level;
	game::BotSettings settings;
	std::optional<game::BotManager> bots;
	explicit AutoGunLevel(const char* gameDir, float skill = -1, const std::function<void(game::GameWorld::AutoControl&)>& change = {})
		: level(gameDir, "Highway_Tampa", 48, false, "mods/Project_Remaster_v17_Final")
	{
		CHECK(level.loaded);
		if (!level.loaded) return;
		loadAircraftAi(level, settings);
		if (skill >= 0) settings.skill = skill;
		bots.emplace(*level.world, settings); // before the spawn: the manager takes the hubs then
		if (change) {
			level.world->autoControllerTemplate = [given = level.world->autoControllerTemplate, change](const std::string& name, const std::string& seat, game::GameWorld::AutoControl& out) {
				const bool known = given(name, seat, out);
				change(out);
				return known;
			};
		}
		level.world->startRound();
		level.run(0.5f);
	}
	int seat(int team, const std::string& name)
	{
		const auto seats = level.world->vehicleSeats(level.world->titanOf(team));
		for (size_t i = 0; i < seats.size(); ++i) {
			if (seats[i].name == name) return static_cast<int>(i);
		}
		return -1;
	}
	// The seat's camera at rest points this way in the hull (degrees).
	float centre(int team, int gun)
	{
		const auto seats = level.world->vehicleSeats(level.world->titanOf(team));
		CHECK(!seats[static_cast<size_t>(gun)].cameras.empty());
		const physics::Vec3 f = seats[static_cast<size_t>(gun)].cameras.front().turn.transform({0, 0, 1});
		return std::atan2(f.x, f.z) * 57.29578f;
	}
	// An enemy on the ground `away` m from the gun, `bearing` degrees round the hull.
	int infantry = -1;
	void soldierAt(int team, int gun, float bearing, float away = 200)
	{
		if (infantry < 0) {
			infantry = level.world->addPlayer("Infantry", 3 - team, false);
			CHECK(level.world->spawnSoldier(infantry));
		}
		physics::Vec3 eye;
		physics::Mat3 hull;
		CHECK(level.world->gunFrame(level.world->titanOf(team), gun, eye, hull));
		const float a = bearing * 0.017453292f;
		const physics::Vec3 out = hull.transform({std::sin(a), 0, std::cos(a)});
		const float across = std::sqrt(out.x * out.x + out.z * out.z);
		const float x = eye.x + out.x / across * away, z = eye.z + out.z / across * away;
		game::GameWorld::PlayerInfo info;
		CHECK(level.world->playerInfo(infantry, info));
		level.world->setHitPoints(info.soldier, 1e9f);
		CHECK(level.world->setSoldierPosition(info.soldier, {x, level.world->terrainHeight(x, z) + 0.1f, z}));
	}
	// A crewed enemy transport; `hold`, after every tick, flies it to `at` and keeps it there.
	uint32_t transport = 0;
	int pilot = -1;
	physics::Vec3 at;
	void addTransport(int team, const physics::Vec3& where)
	{
		at = where;
		world::Object* object = level.objects.create(level.templates.find(team == 1 ? "as_at" : "eu_at"), {at.x, at.y, at.z});
		CHECK(object != nullptr);
		if (!object) return;
		object->setTeam(team);
		transport = object->id();
		level.run(2 / 30.0f);
		level.world->setHitPoints(transport, 1e9f);
		pilot = level.world->addPlayer("Pilot", team, false);
		CHECK(level.world->spawnSoldier(pilot));
		physics::Vec3 entry;
		CHECK(level.world->entryPoint(transport, entry));
		game::GameWorld::PlayerInfo info;
		level.world->playerInfo(pilot, info);
		level.world->setSoldierPosition(info.soldier, {entry.x, entry.y - 1.0f, entry.z});
		game::SoldierInput use;
		use.use = true;
		level.world->setInput(pilot, use);
		level.run(1 / 30.0f);
		level.world->setInput(pilot, {});
		CHECK(level.world->playerInfo(pilot, info) && info.vehicle == transport);
	}
	void hold()
	{
		const world::Object* object = level.objects.find(transport);
		if (!object) return;
		const physics::Vec3 way = at - physics::Vec3 {object->position().x, object->position().y, object->position().z};
		const float left = std::sqrt(physics::lengthSquared(way));
		level.world->setBodyVelocity(transport, way * std::min(3.0f, 50 / std::max(left, 1e-3f)));
	}
};

} // namespace

// The gun's AI template limits what its auto controller takes (AIDLL
// 0x10075fb0 -> 0x100cf780, BF2142.exe 0x008a28d0: ControlInfo's
// setCameraRelativeMin/MaxRotationDeg against the resting camera). Project
// Remaster's as_aacannon_00 (25 degrees up) takes a transport 15 degrees up,
// drops it 35 degrees up and takes it again; as_aacannon_01 (50 up) and the
// EU's eu_aacannon (89 up) fire at it at both.
TEST(Titan_AutoControllerKeepsToItsCameraLimits)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir || !test::runs("mods/Project_Remaster_v17_Final")) return;
	struct Case { int team; const char* gun; float highest; };
	for (const Case& c : {Case {1, "as_aacannon_00_hub", 25}, Case {1, "as_aacannon_01_hub", 50}, Case {2, "eu_aacannon_hub", 89}}) {
		AutoGunLevel guns(gameDir);
		if (!guns.level.loaded) return;
		TitanLevel& level = guns.level;
		const uint32_t titan = level.world->titanOf(c.team);
		const int gun = guns.seat(c.team, c.gun);
		CHECK(gun >= 0);
		if (gun < 0) return;
		physics::Vec3 eye;
		physics::Mat3 hull;
		float yaw = 0, pitch = 0;
		CHECK(level.world->gunFrame(titan, gun, eye, hull) && level.world->gunAim(titan, gun, yaw, pitch));
		const float round = (yaw + 20) * 3.14159265f / 180;
		const auto up = [&](float degrees) {
			const float a = degrees * 3.14159265f / 180;
			return eye + hull.transform({std::sin(round) * std::cos(a), std::sin(a), std::cos(round) * std::cos(a)}) * 250.0f;
		};
		guns.addTransport(3 - c.team, up(15));
		std::set<uint32_t> counted;
		int fired = 0;
		level.afterTick = [&] {
			guns.hold();
			physics::Vec3 from;
			physics::Mat3 frame;
			level.world->gunFrame(titan, gun, from, frame);
			for (const auto& p : level.world->projectiles()) {
				if (p.shooter == titan && p.player == -1 && physics::lengthSquared(p.origin - from) < 8.0f * 8.0f && counted.insert(p.serial).second) ++fired;
			}
		};
		const auto rounds = [&](float degrees) {
			guns.at = up(degrees);
			level.run(5); // the flight there, the turn, the reaction and the next choice
			fired = 0;
			level.run(4);
			return fired;
		};
		const int low = rounds(15), high = rounds(35), again = rounds(15);
		std::fprintf(stderr, "  %s: %d rounds 15 degrees up, %d at 35, %d back at 15\n", c.gun, low, high, again);
		CHECK(low > 0);
		CHECK(c.highest < 35 ? high == 0 : high > 0);
		CHECK(again > 0);
	}
}

// The PAC Titan's two anti-aircraft guns are one weapon's (EU_AAcannon_Firearm_
// Barrel), each with its own DefaultSoundComp: two loops at once, each held
// with its own gun's trigger.
TEST(Titan_AutoGunsOfOneWeaponLoopApart)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir || !test::runs("mods/Project_Remaster_v17_Final")) return;
	AutoGunLevel guns(gameDir);
	if (!guns.level.loaded) return;
	TitanLevel& level = guns.level;
	const uint32_t titan = level.world->titanOf(1);
	physics::Vec3 from[2];
	physics::Mat3 hull;
	const char* names[2] = {"as_aacannon_00_hub", "as_aacannon_01_hub"};
	for (int i = 0; i < 2; ++i) {
		const int seat = guns.seat(1, names[i]);
		CHECK(seat >= 0);
		if (seat < 0 || !level.world->gunFrame(titan, seat, from[i], hull)) return;
	}
	const physics::Vec3 middle = (from[0] + from[1]) * 0.5f;
	test::GunEars ears(*level.world, level.objects, level.templates, {"EU_AAcannon_Firearm_Barrel"});
	// Over the quarter both take, 15 degrees up.
	int both = 0;
	guns.addTransport(2, middle + hull.transform({170, 65, -170}));
	level.afterTick = [&] {
		guns.hold();
		both += ears.tick({middle.x, middle.y, middle.z}) == 2 ? 1 : 0;
	};
	level.run(16);
	CHECK(both >= 30);
	// A loop a burst, not one a round.
	CHECK(ears.started["EU_AAcannon_Firearm_Barrel"] < 10);
}

// The yaws turn with the gun: the EU's eu_groundcanone3_03, a quarter turn
// round the hull, fires at a soldier 80 degrees off its own rest and not at
// one 150 off (its AI template: 110 to either side).
TEST(Titan_AutoControllerCameraLimitsTurnWithTheGun)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir || !test::runs("mods/Project_Remaster_v17_Final")) return;
	AutoGunLevel guns(gameDir);
	if (!guns.level.loaded) return;
	TitanLevel& level = guns.level;
	const uint32_t titan = level.world->titanOf(2);
	const int gun = guns.seat(2, "eu_groundcanone3_03_Hub");
	CHECK(gun >= 0);
	if (gun < 0) return;
	const float centre = guns.centre(2, gun);
	CHECK(std::fabs(centre - 90) < 1);
	int fired[2] {}, pass = 0;
	std::set<uint32_t> counted;
	level.afterTick = [&] {
		physics::Vec3 from;
		physics::Mat3 frame;
		level.world->gunFrame(titan, gun, from, frame);
		for (const auto& p : level.world->projectiles()) {
			if (p.shooter == titan && p.player == -1 && physics::lengthSquared(p.origin - from) < 8.0f * 8.0f && counted.insert(p.serial).second) ++fired[pass];
		}
	};
	guns.soldierAt(2, gun, centre + 80);
	level.run(8);
	pass = 1; // a turn of 70 degrees on from there
	guns.soldierAt(2, gun, centre + 150);
	level.run(8);
	std::fprintf(stderr, "  eu_groundcanone3_03: %d rounds 80 degrees off, %d at 150\n", fired[0], fired[1]);
	CHECK(fired[0] > 0);
	CHECK(fired[1] == 0);
}

// The choice asks the limits of its current target wherever that is now, in
// sight or not (0x10075fb0 puts the sensed point through the target's pose):
// a soldier who goes out of the 110 degrees of the EU's eu_groundcanone3_03
// and behind the ground at once is let go at the next choice (0.5 s) however long the gun
// would remember him; another in reach is taken instead, and the first again
// once he is back. One free of the limits (0x10075fb0's exemptions) fires
// there too.
TEST(Titan_AutoControllerDropsAHiddenTargetOutsideItsLimits)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir || !test::runs("mods/Project_Remaster_v17_Final")) return;
	for (const bool free : {false, true}) {
		AutoGunLevel guns(gameDir, -1, [free](game::GameWorld::AutoControl& c) {
			c.targetLostTimeout = 6;
			c.freeAim = free;
		});
		if (!guns.level.loaded) return;
		TitanLevel& level = guns.level;
		const uint32_t titan = level.world->titanOf(2);
		const int gun = guns.seat(2, "eu_groundcanone3_03_Hub");
		CHECK(gun >= 0);
		if (gun < 0) return;
		const float centre = guns.centre(2, gun);
		std::set<uint32_t> counted;
		int fired = 0;
		level.afterTick = [&] {
			physics::Vec3 from;
			physics::Mat3 frame;
			level.world->gunFrame(titan, gun, from, frame);
			for (const auto& p : level.world->projectiles()) {
				if (p.shooter == titan && p.player == -1 && physics::lengthSquared(p.origin - from) < 8.0f * 8.0f && counted.insert(p.serial).second) ++fired;
			}
		};
		guns.soldierAt(2, gun, centre + 80);
		level.run(8);
		const int inside = fired;
		CHECK(inside > 0);
		if (free) {
			guns.soldierAt(2, gun, centre + 150);
			fired = 0;
			level.run(10);
			std::fprintf(stderr, "  free of the limits: %d rounds at 150 degrees off\n", fired);
			CHECK(fired > 0);
			continue;
		}
		// Out of the sector, in sight or where the ground hides him. The gun follows him while it has him, stands
		// towards where it last saw him, and turns on at 2.4 degrees a second once it has let him go.
		physics::Vec3 eye;
		physics::Mat3 hull;
		CHECK(level.world->gunFrame(titan, gun, eye, hull));
		const auto sees = [&] {
			game::GameWorld::PlayerInfo info;
			CHECK(level.world->playerInfo(guns.infantry, info));
			return level.world->lineOfSight(eye, {info.position.x, info.position.y + 1.3f, info.position.z}, titan, info.soldier);
		};
		float bearing = 125, away = 200;
		for (; bearing <= 235; bearing += 5) {
			for (away = 200; away <= 650; away += 50) {
				guns.soldierAt(2, gun, centre + bearing, away);
				if (!sees()) break;
			}
			if (away <= 650) break;
		}
		CHECK(bearing <= 235);
		for (const bool hidden : {true, false}) {
			int least = 1000, most = 0;
			for (int phase = 0; phase < 8; ++phase) {
				guns.soldierAt(2, gun, centre + 80);
				level.run(3 + 2 * phase / 30.0f); // through the choice's half second
				float yaw = 0, before = 0, pitch = 0;
				level.world->gunAim(titan, gun, before, pitch);
				CHECK(std::fabs(std::remainder(before - centre - 80, 360.0f)) < 5);
				if (hidden) guns.soldierAt(2, gun, centre + bearing, away);
				else guns.soldierAt(2, gun, centre + 115);
				CHECK(sees() != hidden);
				int kept = 0;
				for (int i = 0; i < 150; ++i) {
					level.run(1 / 30.0f);
					level.world->gunAim(titan, gun, yaw, pitch);
					const float step = std::fabs(std::remainder(yaw - before, 360.0f));
					before = yaw;
					if (step < 0.05f || step > 0.11f) kept = i + 1;
				}
				least = std::min(least, kept);
				most = std::max(most, kept);
			}
			std::fprintf(stderr, "  %s out of the sector: let go in %.2f to %.2f s\n", hidden ? "hidden" : "in sight", least / 30.0f, most / 30.0f);
			CHECK(most <= 17); // the choice's 0.5 s, its tick and one more
		}
		// Another soldier inside the limits.
		const int first = guns.infantry;
		guns.infantry = -1;
		guns.soldierAt(2, gun, centre + 60);
		fired = 0;
		level.run(8);
		const int other = fired;
		level.world->removePlayer(guns.infantry);
		level.run(1);
		guns.infantry = first;
		guns.soldierAt(2, gun, centre + 80);
		fired = 0;
		level.run(8);
		std::fprintf(stderr, "  %d rounds at another, %d at the first back in place\n", other, fired);
		CHECK(other > 0);
		CHECK(fired > 0);
	}
}

// 0x008a28d0's limits by themselves: down positive, a pair of zeros free,
// the yaws in the resting camera's frame (the EU's ground guns, 1..90 down
// and 110 to either side).
TEST(Titan_AutoControllerCameraLimits)
{
	const auto way = [](float yaw, float up) {
		const float y = yaw * 0.017453292f, p = up * 0.017453292f;
		return physics::Vec3 {std::sin(y) * std::cos(p), std::sin(p), std::cos(y) * std::cos(p)} * 100.0f;
	};
	game::GameWorld::AutoControl gun;
	CHECK(game::GameWorld::seatAimAllowed(gun, way(170, 80)));
	gun.cameraMinYaw = -110 * 0.017453292f;
	gun.cameraMaxYaw = 110 * 0.017453292f;
	gun.cameraMinPitch = 1 * 0.017453292f;
	gun.cameraMaxPitch = 90 * 0.017453292f;
	CHECK(game::GameWorld::seatAimAllowed(gun, way(100, -10)) && game::GameWorld::seatAimAllowed(gun, way(-100, -10)));
	// 0x008a49f0 leaves the ground parts unnormalised: the steeper the way, the nearer to 90 the 110 ends.
	CHECK(!game::GameWorld::seatAimAllowed(gun, way(100, -20)) && !game::GameWorld::seatAimAllowed(gun, way(-100, -20)));
	CHECK(game::GameWorld::seatAimAllowed(gun, way(89, -60)) && !game::GameWorld::seatAimAllowed(gun, way(91, -60)));
	// Straight behind (a side of 0) and a hair to either side is 180 degrees; straight down is ahead.
	for (const float hair : {0.0f, 1e-9f, -1e-9f, 1e-6f, -1e-6f}) {
		CHECK(!game::GameWorld::seatAimAllowed(gun, {hair, -0.1f, -1}));
	}
	CHECK(game::GameWorld::seatAimAllowed(gun, {0, -1, 0}) && game::GameWorld::seatAimAllowed(gun, {0, -0.1f, 1}));
	// The ground is the world's, not the camera's: with its nose 15 down, 95 degrees round and 15 down is 112.
	const physics::Mat3 down {{physics::Vec3 {1, 0, 0}, physics::Vec3 {0, 0.9659258f, 0.2588190f}, physics::Vec3 {0, -0.2588190f, 0.9659258f}}};
	CHECK(game::GameWorld::seatAimAllowed(gun, way(80, -15), down) && !game::GameWorld::seatAimAllowed(gun, way(95, -15), down));
	CHECK(!game::GameWorld::seatAimAllowed(gun, way(120, -20)) && !game::GameWorld::seatAimAllowed(gun, way(-120, -20)));
	CHECK(!game::GameWorld::seatAimAllowed(gun, way(0, 5)));
	gun.cameraMinYaw = gun.cameraMaxYaw = 0;
	CHECK(game::GameWorld::seatAimAllowed(gun, way(180, -20)) && !game::GameWorld::seatAimAllowed(gun, way(180, 5)));
	gun.cameraMinPitch = gun.cameraMaxPitch = 0;
	CHECK(game::GameWorld::seatAimAllowed(gun, way(180, 5)));
	// The DOF offset turns the sector: -20..60 round to 70..150; by half a turn, across the back.
	gun.cameraMinYaw = -20 * 0.017453292f;
	gun.cameraMaxYaw = 60 * 0.017453292f;
	gun.dofRotationOffset = 90 * 0.017453292f;
	CHECK(game::GameWorld::seatAimAllowed(gun, way(75, 0)) && game::GameWorld::seatAimAllowed(gun, way(145, 0)));
	CHECK(!game::GameWorld::seatAimAllowed(gun, way(65, 0)) && !game::GameWorld::seatAimAllowed(gun, way(155, 0)) && !game::GameWorld::seatAimAllowed(gun, way(0, 0)));
	gun.dofRotationOffset = 180 * 0.017453292f;
	CHECK(game::GameWorld::seatAimAllowed(gun, way(165, 0)) && game::GameWorld::seatAimAllowed(gun, way(-125, 0)) && !game::GameWorld::seatAimAllowed(gun, way(-115, 0)));
	gun.freeAim = true; // a Mobile's, or an ITAir object's that is no ITHelicopter
	CHECK(game::GameWorld::seatAimAllowed(gun, way(0, 0)));
	// Project Remaster's data as the bots' manager hands it to the gun.
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir || !test::runs("mods/Project_Remaster_v17_Final")) return;
	AutoGunLevel guns(gameDir);
	if (!guns.level.loaded) return;
	const auto highest = [&](const char* name, const char* seat) {
		game::GameWorld::AutoControl out;
		CHECK(guns.level.world->autoControllerTemplate(name, seat, out) && !out.freeAim);
		std::fprintf(stderr, "  %s %s: yaw %.0f..%.0f, up %.0f, down %.0f, scan %.2f\n", seat, name, out.cameraMinYaw * 57.29578f,
			out.cameraMaxYaw * 57.29578f, out.cameraMinPitch * -57.29578f, out.cameraMaxPitch * 57.29578f, out.scanningSpeed);
		return out.cameraMinPitch * -57.29578f;
	};
	CHECK(std::fabs(highest("SentryGunAApac", "as_aacannon_00_hub") - 25) < 0.01f);
	CHECK(std::fabs(highest("SentryGunAApac", "as_aacannon_01_hub") - 50) < 0.01f);
	CHECK(std::fabs(highest("SentryGunAA", "eu_aacannon_hub") - 89) < 0.01f);
	CHECK(std::fabs(highest("Co_Auto", "eu_groundcanone3_03_Hub") + 1) < 0.01f);
	// No limits in a seat's AI template, or no such template: every way is open.
	game::GameWorld::AutoControl none;
	CHECK(guns.level.world->autoControllerTemplate("SentryGunAA", "no_such_seat", none) && game::GameWorld::seatAimAllowed(none, way(170, 80)));
	// The exemptions from the templates themselves: a Mobile (the transport's root), an ITAir seat that is no
	// ITHelicopter (the gunship's second); its side gunners, ITHelicopter too, are held.
	const auto exempt = [&](const char* seat) {
		game::GameWorld::AutoControl out;
		return guns.level.world->autoControllerTemplate("Co_Auto", seat, out) && out.freeAim;
	};
	CHECK(exempt("eu_at") && exempt("AS_SecondPosition"));
	CHECK(!exempt("EU_AT_L_Gunner") && !exempt("eu_sentrygun"));
}

namespace {

// Suez_Canal in gpm_ti with the bots' scripts and both meshes, as main loads them.
struct SuezBots {
	TitanLevel level;
	game::BotSettings settings;
	bool enhanced = true, titanPlay = true;
	std::optional<ai::NavMesh> mesh, vehicleMesh;
	std::optional<game::BotManager> bots;
	SuezBots(const char* gameDir, bool titan) : level(gameDir, "Suez_Canal", 48, true, "mods/bf2142", true), titanPlay(titan)
	{
		CHECK(level.loaded);
		if (!level.loaded) return;
		loadAircraftAi(level, settings);
		std::string out;
		level.console.run("AI/AIDefaultStrategies.ai", {}, out);
		level.console.run("AI/AIDefaultStrategiesAdd.ai", {}, out);
		level.console.run("Levels/Suez_Canal/ai/AI.ai", {}, out);
		settings.viewDistance = 300;
		settings.enhanced = &enhanced;
		settings.botTitan = &titanPlay;
		bots.emplace(*level.world, settings);
		for (const char* map : {"Infantry", "Vehicle"}) {
			std::vector<uint8_t> qtr, clb;
			const std::string base = std::string("Levels/Suez_Canal/AIPathFinding/") + map;
			CHECK(level.files.readFile(base + ".qtr", qtr) && level.files.readFile(base + ".clb", clb));
			(map[0] == 'I' ? mesh : vehicleMesh) = ai::parseNavMesh(qtr, clb);
		}
		CHECK(mesh.has_value() && vehicleMesh.has_value());
		bots->setNavMesh(mesh ? &*mesh : nullptr);
		bots->setVehicleNavMesh(vehicleMesh ? &*vehicleMesh : nullptr);
		level.afterTick = [this] { bots->update(1 / 30.0f); };
	}
};

} // namespace

// Suez_Canal's infantry mesh is its Conquest one (x -712..260): in Titan mode the PAC ground base (the
// Outpost, its spawns at x 550..620) and silos 901, 905 and 906 lie off it, 45 m and more from its edge.
// Retail's follower finds no path there and the soldier stands (the playtest: PAC's bots took no silo).
// enhanced.botTitan: a bot on foot at the PAC base walks the terrain to each of those silos, into its
// capture sphere (radius 6, gpm_ti.py's radius trigger); with the switch off it stays where it is.
TEST(Titan_BotsWalkOffMeshToSuezSilos)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const bool titanPlay : {false, true}) {
		for (const int target : {906, 901, 905}) {
			if (!titanPlay && target != 906) continue;
			SuezBots suez(gameDir, titanPlay);
			if (!suez.level.loaded || !suez.mesh) return;
			auto& world = *suez.level.world;
			physics::Vec3 centre;
			float radius = 0;
			for (const auto& p : world.controlPointList()) {
				if (p.id == target) {
					centre = p.position;
					radius = p.radius;
				} else if (p.capturable) {
					world.setControlPointTeam(p.id, 1); // the others PAC's: this one the objective
				}
			}
			CHECK(radius == 6);
			CHECK(suez.mesh->findPolygon({centre.x, centre.y, centre.z}) < 0);
			const int id = world.addPlayer("Walker", 1, true);
			CHECK(world.spawnSoldier(id));
			game::GameWorld::PlayerInfo info;
			CHECK(world.playerInfo(id, info));
			const physics::Vec3 base {566, world.terrainHeight(566, -314), -314}; // a PAC ground spawn at the Outpost
			CHECK(suez.mesh->findPolygon({base.x, base.y, base.z}) < 0);
			CHECK(world.setSoldierPosition(info.soldier, base));
			bool inside = false;
			const float ran = suez.level.runUntil(titanPlay ? 320 : 20, [&] {
				game::GameWorld::PlayerInfo now;
				inside = world.playerInfo(id, now) && std::sqrt(physics::lengthSquared(now.position - centre)) <= radius;
				return inside;
			});
			CHECK(world.playerInfo(id, info));
			const float moved = std::hypot(info.position.x - base.x, info.position.z - base.z);
			std::fprintf(stderr, "  botTitan %d silo %d: %.0f s, at %.0f %.0f %.0f, %.1f m from its point, %.0f m from the base\n",
				titanPlay, target, ran, info.position.x, info.position.y, info.position.z,
				std::sqrt(physics::lengthSquared(info.position - centre)), moved);
			if (!titanPlay) {
				CHECK(moved < 5);
				continue;
			}
			CHECK(inside);
			// It stays for the capture (timeToGetControl 20 s; nobody takes the point here, so it is still the objective).
			float held = 0;
			suez.level.afterTick = [&] {
				suez.bots->update(1 / 30.0f);
				game::GameWorld::PlayerInfo now;
				held += world.playerInfo(id, now) && std::sqrt(physics::lengthSquared(now.position - centre)) <= radius ? 1 / 30.0f : 0;
			};
			suez.level.run(25);
			std::fprintf(stderr, "    then %.1f s of 25 inside\n", held);
			CHECK(held >= 20);
		}
	}
}

// enhanced.botTitan: a bot manning a Titan's ground cannon fights an enemy on
// the ground in the gun's arc. The shipped guns' firearms name no
// weaponTemplate (retail bots never man them), so without the AI weapon made
// from the round (titanGunWeaponAi) the gunner scored no target and sat in
// Idle; and the guns hang far over the ground, past the level's view, so the
// sight reaches as far as the gun (sense). Bots.cpp: seatArmament,
// titanGunReaches.
TEST(Titan_BotGunnerFiresAtEnemyInRange)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	TitanLevel level(gameDir, "Minsk", 48);
	CHECK(level.loaded);
	if (!level.loaded) return;
	game::BotSettings settings;
	loadAircraftAi(level, settings);
	settings.viewDistance = 280; // about Verdun's
	const bool enhanced = true;
	settings.enhanced = &enhanced;
	settings.botTitan = &enhanced;
	const uint32_t eu = level.world->titanOf(2);
	CHECK(eu != 0);
	const std::vector<game::GameWorld::SeatLayout> seats = level.world->vehicleSeats(eu);
	int ground = -1;
	for (size_t i = 0; i < seats.size(); ++i) {
		ground = seats[i].name == "eu_groundcanone3_01_hub" ? static_cast<int>(i) : ground;
	}
	CHECK(ground >= 0);
	if (ground < 0) return;
	// The bot into a gun at its console, then over to the rear ground cannon.
	const int gunner = level.world->addPlayer("Gunner", 2, true);
	CHECK(level.world->spawnSoldier(gunner));
	game::GameWorld::PlayerInfo info;
	level.world->playerInfo(gunner, info);
	const auto titan = level.titan(2);
	CHECK(level.world->setSoldierPosition(info.soldier, titan->position + physics::Vec3 {0, 11, -30}));
	physics::Vec3 entry;
	float radius = 0;
	int seat = -1;
	CHECK(level.world->titanGunEntry(gunner, entry, radius, seat));
	CHECK(level.world->setSoldierPosition(info.soldier, entry - physics::Vec3 {0, 1, 0}));
	game::SoldierInput input;
	input.use = true;
	level.world->setInput(gunner, input);
	level.run(0.1f);
	input = {};
	input.switchSeat = ground + 1;
	level.world->setInput(gunner, input);
	level.run(0.1f);
	level.world->setInput(gunner, {});
	level.world->playerInfo(gunner, info);
	CHECK(info.vehicle == eu && info.seat == ground);
	// An enemy on the ground behind the Titan, in the rear cannon's arc, about
	// as far off as the gun is high (45 degrees down).
	physics::Vec3 origin;
	physics::Mat3 hull;
	CHECK(level.world->gunFrame(eu, ground, origin, hull));
	const float frame = seats[static_cast<size_t>(ground)].frameYaw * 3.14159265f / 180;
	physics::Vec3 way = hull.transform({std::sin(frame), 0, std::cos(frame)});
	way.y = 0;
	way = way * (1 / std::sqrt(physics::lengthSquared(way)));
	const float height = origin.y - level.world->terrainHeight(origin.x, origin.z);
	physics::Vec3 at = origin + way * std::clamp(height, 120.0f, 300.0f);
	at.y = level.world->terrainHeight(at.x, at.z);
	const int enemy = level.world->addPlayer("Enemy", 1, false);
	CHECK(level.world->spawnSoldier(enemy));
	game::GameWorld::PlayerInfo target;
	level.world->playerInfo(enemy, target);
	CHECK(level.world->setSoldierPosition(target.soldier, at));
	std::fprintf(stderr, "  gun %.0f m over the ground, the enemy %.0f m off\n", height, std::sqrt(physics::lengthSquared(at - origin)));
	game::BotManager bots(*level.world, settings);
	level.afterTick = [&] { bots.update(1 / 30.0f); };
	bool targeted = false;
	const float ran = level.runUntil(30, [&] {
		level.world->playerInfo(gunner, info);
		targeted = targeted || bots.target(gunner) == enemy;
		return info.gunShots > 0;
	}, 0.5f);
	level.world->playerInfo(gunner, info);
	std::fprintf(stderr, "  after %.1f s: behaviour %s, target %d, %u rounds\n", ran, bots.behaviour(gunner).c_str(), bots.target(gunner), info.gunShots);
	CHECK(info.vehicle == eu && info.seat == ground);
	CHECK(targeted);
	CHECK(info.gunShots > 0);
	// The setting off (retail's bots): the gun scores no target.
	const bool off = false;
	game::BotSettings retail = settings;
	retail.botTitan = &off;
	game::BotManager plain(*level.world, retail);
	level.afterTick = [&] { plain.update(1 / 30.0f); };
	level.run(8);
	CHECK(plain.target(gunner) != enemy);
}
