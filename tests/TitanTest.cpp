// Titan mode on the shipped levels (needs $BF2142_GAME_DIR): Minsk's,
// Suez_Canal's and Minsk_Titan16's gpm_ti gameplay objects with every object
// template, terrain, collision meshes and materials. The Titans spawn with
// their parts and spawn points, the missile silos fire at the enemy Titan
// and wear its shield and then its hull down, the core's sequence (four
// consoles, the doors, the core) destroys a Titan, the commander's order
// moves it, and gpm_ti.py keeps the tickets and ends the round.
#include "Console/Vars.h"
#include "Game/Bots.h"
#include "Hud/Hud.h"
#include "Main/HudMenus.h"
#include "Main/DeploymentLifecycle.h"
#include "Main/SpawnGroupMarkers.h"
#include "Main/HudMenusVehicles.h"
#include "Main/PlayerCamera.h"
#include "Main/Nametags.h"
#include "Main/GameAudio.h"
#include "Sound/Game/SoundManager.h"
#include "Sound/Game/GameSounds.h"
#include "Sound/Game/VoiceMessages.h"
#include "Sound/Game/SoundObjectTemplate.h"
#include "Animation/AnimationConsole.h"
#include "Animation/AnimationSystem.h"
#include "SeatAim.h"
#include "Game/GameLogic.h"
#include "Main/HostedGame.h"
#include "Main/HudWorld.h"
#include "Main/RemoteGuns.h"
#include "Net/GameClient.h"
#include "Net/GhostLayout.h"
#ifdef BF2142_RENDER_TESTS
#include "Render/LevelRenderer.h"
#endif
#include "TitanLevel.h"

#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <chrono>
#include <cstdlib>
#include <limits>
#include <map>
#include <set>
#include <thread>

using namespace dice::hfe;
using titantest::TitanLevel;


// Minsk gpm_ti 48: each team's Titan from its spawner (as_titan_playtest,
// eu_titan_playtest), with the armour, parts and spawn points of its tree.
TEST(Titan_MinskTitansSpawn)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Minsk", 48);
	CHECK(level.loaded);
	if (!level.loaded) {
		return;
	}
	CHECK(level.world->titans().size() == 2);
	// gpm_ti 48's GamePlayObjects hide their points (isVisible 0,
	// showOnMinimap 0: the scene's cull and the maps), which stay
	// capturable.
	int hidden = 0;
	for (const auto& point : level.world->controlPointList()) {
		hidden += !point.visible && !point.showOnMinimap;
		if (point.id == 503) {
			CHECK(!point.visible && point.capturable);
		}
	}
	std::fprintf(stderr, "  %d of %zu control points hidden\n", hidden, level.world->controlPointList().size());
	CHECK(hidden > 0);
	for (int team = 1; team <= 2; ++team) {
		const auto* titan = level.titan(team);
		CHECK(titan != nullptr);
		if (!titan) {
			continue;
		}
		CHECK(titan->maxHitPoints == 6e6f && titan->hitPoints == 6e6f);
		CHECK(titan->shield && titan->canMove && !titan->wreck);
		CHECK(titan->consoles == 4 && titan->consolesLeft == 4 && !titan->coreExposed && !titan->coreDestroyed);
		CHECK(titan->position.y > 280); // in the air at its spawner (286.7)
		CHECK(titan->radius > 20);
		CHECK(level.world->isTitan(titan->object));
		CHECK(level.world->titanOf(team) == titan->object);
		CHECK(titan->controlPoint == (team == 1 ? 501 : 502));
		// Seven spawn points inside, of the Titan's control point.
		const auto spawns = level.world->titanSpawnPoints(team);
		CHECK(spawns.size() == 7);
		for (uint32_t id : spawns) {
			const world::Object* point = level.objects.find(id);
			CHECK(point && point->controlPointId() == titan->controlPoint && point->position().y > titan->position.y);
		}
		// The parts: four consoles, the doors, the core, the guns, the forcefield.
		int consoles = 0, cores = 0, doors = 0, guns = 0, shields = 0;
		for (const auto& part : level.world->titanParts(team)) {
			consoles += part.kind == game::GameWorld::TitanPartInfo::Console;
			cores += part.kind == game::GameWorld::TitanPartInfo::Core;
			doors += part.kind == game::GameWorld::TitanPartInfo::CoreDoors;
			guns += part.kind == game::GameWorld::TitanPartInfo::Gun;
			shields += part.kind == game::GameWorld::TitanPartInfo::Shield;
			if (part.kind == game::GameWorld::TitanPartInfo::Console) {
				CHECK(part.maxHitPoints == 7000);
			}
			if (part.kind == game::GameWorld::TitanPartInfo::Core) {
				CHECK(part.maxHitPoints == 40000);
			}
		}
		std::fprintf(stderr, "  titan %d: %d consoles, %d core, %d doors, %d guns, %d shield, radius %.1f\n", team, consoles,
			cores, doors, guns, shields, titan->radius);
		CHECK(consoles == 4 && cores == 1 && doors == 1 && guns == 6 && shields == 1);
		// The gun hubs' cannons' collisionPart children (0x0063ccc0 with
		// the cannon's mesh: the AA cannons' base, barrel and firearm, the
		// ground cannons' base and barrel), posed with the guns.
		const size_t gunParts = level.world->collisionPartCount(titan->object);
		std::fprintf(stderr, "  titan %d: %zu collision parts\n", team, gunParts);
		CHECK(gunParts >= 6);
	}
	// VehicleSpawn for both (the Python component's onSpawnEvent 28).
	CHECK(level.count("VehicleSpawn") == 2);
	// The five silos, neutral and loaded.
	CHECK(level.world->missileSilos().size() == 5);
	// Numbered 1..5 as they were added (0x004d1770's count): the map's
	// _NN frames and the 3D icons ICObjectCannon0N, not their control ids.
	{
		const auto silos = level.world->missileSilos();
		for (size_t i = 0; i < silos.size(); ++i) {
			std::fprintf(stderr, "  silo %d: control point %d\n", silos[i].number, silos[i].controlPoint);
			CHECK(silos[i].number == static_cast<int>(i) + 1);
		}
	}
	// A soldier spawns in a Titan when its spawn points are chosen, and
	// stands on its floor.
	const int bot = level.world->addPlayer("Bot", 2, true);
	level.world->setSpawnChoice(bot, 502);
	bool inside = false;
	for (int tries = 0; tries < 20 && !inside; ++tries) {
		game::GameWorld::PlayerInfo info;
		if (!level.world->playerInfo(bot, info) || !info.alive) {
			CHECK(level.world->spawnSoldier(bot)); // else respawned on its own (autoRespawn)
		}
		level.world->playerInfo(bot, info);
		inside = info.position.y > 280;
		if (!inside) {
			level.world->setHitPoints(info.soldier, 0);
			level.run(16);
		}
	}
	CHECK(inside);
	level.run(2);
	game::GameWorld::PlayerInfo info;
	CHECK(level.world->playerInfo(bot, info) && info.alive);
	const auto* eu = level.titan(2);
	std::fprintf(stderr, "  soldier in the Titan at %.1f (Titan at %.1f)\n", info.position.y, eu ? eu->position.y : 0.0f);
	CHECK(eu && info.position.y > eu->position.y - 15 && info.position.y < eu->position.y + 25); // on its decks, not fallen through
}

// Real Remaster Suez walker, driver seat, primary minigun and the level's
// terrain. Calibrate its ground impact, then fire at an enemy infantry line
// at four lateral offsets. The template-only regression in VehicleModelsTest
// covers both factions and mods; this keeps the actual seat/fire path tied to
// a shipped map and its materials.
TEST(Titan_SuezWalkerPrimaryFireAgainstEnemyInfantry)
{
	REMASTER_ONLY();
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	constexpr float dt = 1.0f / 30.0f;
	TitanLevel level(gameDir, "Suez_Canal", 48, true, "mods/Project_Remaster_v17_Final");
	CHECK(level.loaded);
	if (!level.loaded) return;
	uint32_t walker = 0;
	for (const auto& vehicle : level.world->vehicleList()) {
		const world::Object* object = level.objects.find(vehicle.object);
		std::string name = object && object->objectTemplate() ? object->objectTemplate()->name() : "";
		std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		if (name == "us_heavy_mech" && vehicle.driverFree) {
			walker = vehicle.object;
			break;
		}
	}
	CHECK(walker != 0);
	if (!walker) return;
	const world::Object* machine = level.objects.find(walker);
	const int team = machine->team() ? machine->team() : 2;
	CHECK(level.world->spawnPlayer(team) != nullptr);
	game::GameWorld::PlayerInfo driver;
	CHECK(level.world->playerInfo(level.world->localPlayer(), driver));
	const world::Vec3 seatOrigin = machine->position();
	bool entered = false;
	for (float radius = 0; radius <= 6 && !entered; radius += 1.5f) {
		for (int k = 0; k < 8 && !entered; ++k) {
			const float angle = static_cast<float>(k) * 0.785398163f;
			level.world->setSoldierPosition(driver.soldier,
				{seatOrigin.x + radius * std::sin(angle), seatOrigin.y - 1, seatOrigin.z + radius * std::cos(angle)});
			game::SoldierInput use;
			use.use = true;
			level.world->setPlayerInput(use);
			level.world->tick(dt);
			level.world->setPlayerInput({});
			level.world->tick(dt);
			entered = level.world->playerVehicle() && level.world->playerVehicle()->id() == walker;
		}
	}
	CHECK(entered);
	if (!entered) return;
	game::SoldierInput aim;
	aim.aimPitch = -20;
	const auto fireToGround = [&](int target) {
		const size_t impactsBefore = level.world->impacts().size();
		const size_t projectilesBefore = level.world->projectiles().size();
		bool launched = false;
		for (int tick = 0; tick < 180 && !launched; ++tick) {
			game::SoldierInput fire = aim;
			fire.fire = true;
			level.world->setPlayerInput(fire);
			if (target >= 0) { game::SoldierInput stand; level.world->setInput(target, stand); }
			level.world->tick(dt);
			launched = level.world->projectiles().size() > projectilesBefore
				|| level.world->impacts().size() > impactsBefore;
		}
		CHECK(launched);
		for (int tick = 0; tick < 240 && level.world->impacts().size() == impactsBefore; ++tick) {
			level.world->setPlayerInput(aim);
			if (target >= 0) { game::SoldierInput stand; level.world->setInput(target, stand); }
			level.world->tick(dt);
		}
		level.world->setPlayerInput(aim);
		CHECK(level.world->impacts().size() > impactsBefore);
		return level.world->impacts().back();
	};
	physics::Vec3 mean {};
	int calibration = 0;
	for (int i = 0; i < 4; ++i) {
		const auto hit = fireToGround(-1);
		if (hit.object == 0) { mean = mean + hit.point; ++calibration; }
	}
	CHECK(calibration == 4);
	if (!calibration) return;
	mean = mean * (1.0f / static_cast<float>(calibration));
	const terrain::Heightmap* ground = level.heightmaps.primary();
	CHECK(ground != nullptr);
	if (!ground) return;
	uint32_t traceTarget = 0;
	level.world->setBlastRayTraceSink([&traceTarget](const auto& ray) {
		if (ray.soldier != traceTarget) return;
		std::fprintf(stderr, "    Suez cover-ray soldier=%u bone=%d offset=%d %s blocker=%u from=(%.3f,%.3f,%.3f) to=(%.3f,%.3f,%.3f)\n",
			ray.soldier, ray.bone, ray.offset, ray.clear ? "clear" : "blocked", ray.blocker,
			ray.from.x, ray.from.y, ray.from.z, ray.to.x, ray.to.y, ray.to.z);
	});
	std::fprintf(stderr, "  Suez Suez walker %s at (%.2f,%.2f,%.2f), ground impact mean=(%.2f,%.2f,%.2f)\n",
		"us_heavy_mech_minigun_firearm_Projectile", seatOrigin.x, seatOrigin.y, seatOrigin.z, mean.x, mean.y, mean.z);
	for (const float offset : {0.5f, 1.0f, 1.5f, 2.0f}) {
		const int enemy = level.world->addPlayer("Splash target", team == 1 ? 2 : 1, true);
		CHECK(level.world->spawnSoldier(enemy));
		game::GameWorld::PlayerInfo victim;
		CHECK(level.world->playerInfo(enemy, victim));
		const float x = mean.x + offset;
		const float y = ground->heightAt(x, mean.z);
		CHECK(level.world->setSoldierPosition(victim.soldier, {x, y, mean.z}));
		for (int i = 0; i < 12; ++i) {
			game::SoldierInput stand;
			level.world->setInput(enemy, stand);
			level.world->tick(dt);
		}
		const float before = level.world->hitPoints(victim.soldier);
		traceTarget = victim.soldier;
		const auto hit = fireToGround(enemy);
		const world::Object* soldier = level.objects.find(victim.soldier);
		const float distance = soldier ? std::sqrt(std::pow(hit.point.x - soldier->position().x, 2)
			+ std::pow(hit.point.y + 0.071f - (soldier->position().y + 1.0f), 2)
			+ std::pow(hit.point.z - soldier->position().z, 2)) : 0;
		const float after = level.world->hitPoints(victim.soldier);
		const float damageMod = level.materials.damageMod(40, 24);
		const float falloff = distance < 1.8f ? 1.0f : std::max(0.0f, (2.0f - distance) / 0.2f);
		const float dealt = before - after;
		const float visibleShare = falloff * damageMod * 100.0f > 0 ? dealt / (falloff * damageMod * 100.0f) : 0;
		const physics::Vec3 detonation {hit.point.x + hit.normal.x * 0.071f,
			hit.point.y + hit.normal.y * 0.071f, hit.point.z + hit.normal.z * 0.071f};
		const bool directRayClear = soldier && level.world->soldierPathClear(team, detonation, {soldier->position().x,
			soldier->position().y + 1, soldier->position().z});
		const float horizontalActual = soldier ? std::hypot(hit.point.x - soldier->position().x, hit.point.z - soldier->position().z) : 0;
		std::fprintf(stderr, "  Suez primary ground targetOffset=%.2f actualHorizontal=%.3f distance=%.3f impactObject=%u falloff=%.3f projectileMaterial=40 vs soldierMaterial=24 mod=%.4f directRay=%s visibleShare=%.3f finalDamage=%.2f surfaceMaterial=%u hp=%.2f->%.2f\n",
			offset, horizontalActual, distance, hit.object, falloff, damageMod, directRayClear ? "clear" : "blocked",
			visibleShare, dealt, hit.material, before, after);
		CHECK(hit.object == 0);
	}
	level.world->setBlastRayTraceSink({});
}

TEST(Titan_SiloOwnershipAndReloadAppearInTopHud)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		TitanLevel level(gameDir, "Suez_Canal", 48, true, mod);
		CHECK(level.loaded);
		if (!level.loaded) continue;

		hud::HudManager hud([&](const std::string& path, std::string& text) {
			std::vector<uint8_t> bytes;
			if (!level.files.readFile(path, bytes)) return false;
			text.assign(bytes.begin(), bytes.end());
			return true;
		});
		hud::registerHudConsoleMethods(level.console, hud);
		level.console.setScriptOutput(false, false);
		std::string out;
		CHECK(level.console.run("Menu/HUD/HudSetup/HudSetupMain.con", {}, out));
		hud.set("GameMode", 1);
		hud.set("ShowIngameHud", 1);
		hud.set("ShowSoldierHud", 1);
		hud.set("MiddleTicketsShow", 1);
		hud.set("MapMinSize", 1);
		hud.set("MenuBackgroundAlpha", 1);
		hud.set("FriendlyTicketRed", 0.165f);
		hud.set("FriendlyTicketBlue", 1);
		hud.set("EnemyTicketRed", 0.63f);
		hud.set("EnemyTicketBlue", 0.17f);

		const auto silos = level.world->missileSilos();
		CHECK(silos.size() == 5);
		if (silos.size() != 5) continue;
		const auto iconColors = [&] {
			std::map<std::string, std::array<float, 3>> icons;
			for (const auto& quad : hud.frame(0.5f)) {
				if (quad.texture.find("silo_icons/") != std::string::npos) {
					icons.emplace(quad.texture, std::array<float, 3> {quad.color[0], quad.color[1], quad.color[2]});
				}
			}
			return icons;
		};
		menu::updateTitanSiloHud(hud, silos, 1);
		const auto neutral = iconColors();
		CHECK(neutral.size() == 5);
		CHECK(hud.string("CPCannon0String") == "--:--");

		level.world->setControlPointTeam(silos.front().controlPoint, 1);
		level.run(7.0f);
		const auto reloading = level.world->missileSilos();
		const auto silo1 = std::find_if(reloading.begin(), reloading.end(), [](const auto& silo) { return silo.number == 1; });
		CHECK(silo1 != reloading.end() && silo1->team == 1 && silo1->launched == 1);
		menu::updateTitanSiloHud(hud, reloading, 1);
		const auto friendly = iconColors();
		const std::string timer = hud.string("CPCannon0String");
		CHECK(timer == "01:58" || timer == "01:59");
		menu::updateTitanSiloHud(hud, reloading, 2);
		const auto enemy = iconColors();
		CHECK(hud.string("CPCannon0String") == timer);
		CHECK(friendly.size() == 5 && enemy.size() == 5);
		for (const auto& [texture, color] : neutral) {
			const bool first = texture.find("_01.dds") != std::string::npos;
			if (first && friendly.count(texture) && enemy.count(texture)) {
				const auto& blue = friendly.at(texture);
				const auto& red = enemy.at(texture);
				CHECK(blue[2] > blue[0] && red[0] > red[2]);
			} else {
				CHECK(friendly.count(texture) && friendly.at(texture) == color);
				CHECK(enemy.count(texture) && enemy.at(texture) == color);
			}
		}
		menu::updateTitanSiloHud(hud, {}, 1);
		CHECK(iconColors().empty());
	}
}

// A silo's launch (its auto controller's press, sent to clients as the other
// guns' are, 0x005ca2e0 -> event 0x3b): the vent's smoke and sound under its
// firearm start at the press and, fire.fireLaunchDelay later, again with the
// missile (0x005d4d80, then the round's 0x005f31d0), on the server and on a
// joined client's copy, whose missile is the server's ghost alone.
TEST(Titan_JoinedClientSeesTheSiloLaunch)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		TitanLevel level(gameDir, "Highway_Tampa", 48, true, mod), joined(gameDir, "Highway_Tampa", 0, false, mod);
		CHECK(level.loaded && joined.loaded && !level.world->missileSilos().empty());
		if (!level.loaded || !joined.loaded || level.world->missileSilos().empty()) return;
		const auto silo = level.world->missileSilos().front();
		const world::Object* real = level.objects.find(silo.object);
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
		options.playerName = "Watcher";
		CHECK(hosted.start() && client.connect("127.0.0.1", hosted.gamePort(), options));
		world::Object* copy = joined.objects.create(joined.templates.find(real->objectTemplate()->name()), real->position(), real->rotation());
		CHECK(copy != nullptr);
		if (!copy) return;
		effects::EffectManager manager(joined.templates);
		effects::ObjectEffects vents(joined.templates);
		effects::ObjectEffects::ObjectState state;
		state.id = copy->id();
		state.objectTemplate = copy->objectTemplate();
		const auto bundles = effects::ObjectEffects::bundlesOf(joined.templates, *copy->objectTemplate());
		int vent = -1;
		for (size_t i = 0; i < bundles.size(); ++i) {
			if (bundles[i].bundle->name() == "e_muzz_mSilo_vent2") vent = static_cast<int>(i);
		}
		CHECK(vent >= 0);
		std::vector<int> there, here, smoke; // the ticks it fired on
		int now = 0, launch = -1, ghosts = 0;
		const auto tick = [&] {
			++now;
			level.world->tick(1 / 30.0f);
			hosted.tick();
			client.update();
			client.simulatedTick();
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
			client::takeAutoFires(client.world(), {{hosted.ghostOfObject(silo.object), copy->id()}}, *joined.world);
			joined.world->tick(1 / 30.0f);
			CHECK(joined.world->projectiles().empty());
			there.insert(there.end(), level.world->takeObjectWeaponFires()[silo.object].size(), now);
			state.firedWeapons.clear();
			auto fires = joined.world->takeObjectWeaponFires();
			for (const auto& fire : fires[copy->id()]) {
				here.push_back(now);
				state.firedWeapons.push_back({fire.weapon, fire.seat});
			}
			const size_t before = manager.emitters();
			vents.update({state}, manager);
			if (manager.emitters() > before) smoke.push_back(now);
			if (launch < 0 && level.world->missileSilos().front().launched == 1) launch = now;
			for (const auto& p : level.world->projectiles()) {
				ghosts += p.settings && p.settings->name == "msilo_missile" && client.world().object(hosted.ghostOfObject(0x80000000u | p.serial));
			}
		};
		for (int i = 0; i < 3000 && !(client.world().localPlayer() >= 0 && client.world().object(hosted.ghostOfObject(silo.object))); ++i) tick();
		CHECK(client.world().localPlayer() >= 0 && client.world().object(hosted.ghostOfObject(silo.object)));
		for (int i = 0; i < 30; ++i) tick();
		CHECK(there.empty() && here.empty());
		smoke.clear();
		level.world->setControlPointTeam(silo.controlPoint, 1);
		for (int i = 0; i < 9 * 30; ++i) tick();
		const auto shown = [](const std::vector<int>& ticks) {
			std::string s;
			for (const int t : ticks) s += " " + std::to_string(t);
			return s;
		};
		std::fprintf(stderr, "  %s: launched at %d; fired there%s, here%s, smoke%s; missile seen for %d ticks\n", mod + 5, launch,
			shown(there).c_str(), shown(here).c_str(), shown(smoke).c_str(), ghosts);
		CHECK(launch > 0 && there.size() == 2 && there[1] - there[0] == 30 && std::abs(there[1] - launch) <= 1);
		CHECK(here.size() == 2 && here[1] - here[0] == 30 && here[0] >= there[0] && here[0] - there[0] < 10); // the wire's
		CHECK(smoke == here && ghosts > 30);
	}
}

// The ghosts of a vehicle count every PlayerControlObject of its tree, the
// root first (0x0067a270): a seat's is its place among the seats, but a
// Titan's root is no seat, which puts its seats one further.
TEST(Titan_SeatsAmongTheVehiclesGhosts)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		TitanLevel level(gameDir, "Highway_Tampa", 0, false, mod);
		CHECK(level.loaded);
		if (!level.loaded) continue;
		const auto ridden = [](const world::ObjectTemplate& t) { return t.typeName() == "PlayerControlObject" || t.typeName() == "Parachute"; };
		std::set<std::string> children;
		for (const auto& t : level.templates.templates()) {
			if (!ridden(*t)) continue;
			for (const auto& child : t->children()) children.insert(child.name);
		}
		int vehicles = 0, titans = 0, parachutes = 0;
		for (const auto& t : level.templates.templates()) {
			if (!ridden(*t) || !t->settings().count("networkableInfo") || children.count(t->name())) continue;
			const world::Object* o = level.objects.create(level.templates.find(t->name()), {0, 500, 0});
			if (!o) continue;
			const auto seats = level.world->vehicleSeats(o->id());
			const int first = level.world->firstSeatPart(o->id());
			const auto ghosts = net::buildGhostLayout(net::ghostTemplateFrom(level.templates, *t));
			level.objects.remove(o->id());
			if (t->typeName() == "Parachute") {
				++parachutes;
				CHECK(first == 0 && !ghosts.empty()); // (a soldier's own has no seat in the layout: its rider is the root's)
			}
			if (seats.empty()) continue;
			++vehicles;
			const bool titan = t->name().find("_titan_") != std::string::npos;
			titans += titan;
			bool same = first == (titan ? 1 : 0);
			for (size_t seat = 0; seat < seats.size(); ++seat) {
				const size_t part = seat + static_cast<size_t>(first);
				same &= part < ghosts.size() && ghosts[part].name == seats[seat].name;
			}
			if (!same) std::fprintf(stderr, "  %s %s: its seats aren't the ghosts from %d\n", mod + 5, t->name().c_str(), first);
			CHECK(same);
		}
		std::fprintf(stderr, "  %s: %d vehicles, %d Titans, %d parachutes\n", mod + 5, vehicles, titans, parachutes);
		CHECK(vehicles > 40 && titans >= 4 && parachutes > 0);
	}
}

// People in a Titan's seats, to a joined client: the wire names the ghost of
// the seat's own PlayerControlObject (EnterVehicle 0x0050b820, the control
// record 0x0057e8c0), one past the seat's place. The player himself and a
// team mate he watches, in every seat; each fires every gun, and where the
// gun has an auto controller 1.51's server sends its press for a person too
// (0x005ca2e0), which makes no second round.
TEST(Titan_JoinedClientSeesPeopleInTheirOwnSeats)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		TitanLevel level(gameDir, "Highway_Tampa", 48, true, mod), joined(gameDir, "Highway_Tampa", 0, false, mod);
		const uint32_t titan = level.loaded ? level.world->titanOf(1) : 0;
		const world::Object* real = titan ? level.objects.find(titan) : nullptr;
		CHECK(joined.loaded && real != nullptr);
		if (!joined.loaded || !real) return;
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
		options.playerName = "Gunner";
		CHECK(hosted.start() && client.connect("127.0.0.1", hosted.gamePort(), options));
		world::Object* copy = joined.objects.create(joined.templates.find(real->objectTemplate()->name()), real->position(), real->rotation());
		CHECK(copy != nullptr);
		if (!copy) return;
		hosted.tick(); // gives the objects their ghosts
		const uint16_t root = hosted.ghostOfObject(titan);
		CHECK(root != 0);
		std::map<uint16_t, uint32_t> ghostObjects {{root, copy->id()}};
		const host::RemoteHudWorld hud(client.world(), *joined.world, ghostObjects);
		joined.world->setRemotePartPose([&](uint32_t object, const std::string& part, world::Vec3& offset, world::Vec3& rotation) {
			net::Vec3f o, r;
			if (object != copy->id() || !client.world().partPose(root, part, o, r)) return false;
			offset = {o.x, o.y, o.z};
			rotation = {r.x, r.y, r.z};
			return true;
		});
		client::RemoteSeatGuns guns;
		std::vector<physics::Vec3> there, here; // where the rounds left
		std::set<uint32_t> seenThere, seenHere;
		std::map<int, int> firedBy; // the client's shots, by player
		bool firing = false;
		const auto tick = [&] {
			level.world->tick(1 / 30.0f);
			hosted.tick();
			client.update();
			client.simulatedTick();
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
			client::takeAutoFires(client.world(), ghostObjects, *joined.world);
			std::vector<client::RemoteSeatGuns::Seat> gunners; // as the game's loop
			for (const net::RemotePlayer& p : client.world().playerList()) {
				const net::RemoteObject* seat = p.alive && p.vehicleGhost ? client.world().object(p.vehicleGhost) : nullptr;
				if (!seat || seat->rootGhost != root) continue;
				gunners.push_back(client::RemoteSeatGuns::seatOf(p, *seat, copy->id(), *joined.world));
				if (p.local) {
					gunners.back().firing[0] = firing;
					gunners.back().firing[1] = gunners.back().firing[2] = false;
					gunners.back().presses = -1;
				}
			}
			guns.step(*joined.world, gunners, 1 / 30.0f);
			joined.world->tick(1 / 30.0f);
			for (const auto& p : level.world->projectiles()) {
				if (p.shooter == titan && seenThere.insert(p.serial).second) there.push_back(p.origin);
			}
			for (const auto& p : joined.world->projectiles()) {
				if (p.shooter == copy->id() && seenHere.insert(p.serial).second) here.push_back(p.origin);
			}
			for (const auto& e : joined.world->takeWeaponSounds()) {
				if (e.kind == game::GameWorld::WeaponSoundEvent::Fire) ++firedBy[e.player];
			}
		};
		const auto until = [&](const std::function<bool()>& done) {
			for (int i = 0; i < 3000 && !done(); ++i) tick();
			CHECK(done());
			return done();
		};
		if (!until([&] { return client.world().localPlayer() >= 0 && client.world().object(root); })) return;
		int problems = 0; // states the client can't read to their end, the player's own record among them
		client.world().onProblem = [&](const std::string& what, const std::string& text) {
			if (what.find("length") == std::string::npos && what.find("undecoded") == std::string::npos) return;
			if (++problems < 5) std::fprintf(stderr, "  %s: %s\n", what.c_str(), text.c_str());
		};
		const int me = client.world().localPlayer(), mate = level.world->addPlayer("Mate", 1, false);
		CHECK(level.world->setPlayerTeam(me, 1));
		for (const int rider : {mate, me}) {
			const bool own = rider == me;
			CHECK(level.world->spawnSoldier(rider));
			game::GameWorld::PlayerInfo info;
			CHECK(level.world->playerInfo(rider, info));
			const uint32_t soldier = info.soldier;
			if (!until([&] { return client.world().object(hosted.ghostOfObject(soldier)) != nullptr; })) return;
			const world::Object* body = level.objects.find(soldier);
			world::Object* drawn = joined.objects.create(joined.templates.find(body->objectTemplate()->name()), body->position());
			CHECK(drawn != nullptr);
			if (!drawn) return;
			ghostObjects[hosted.ghostOfObject(soldier)] = drawn->id();
			const auto press = [&](const game::SoldierInput& in) { // one tick past the client's own input
				level.world->setInput(rider, in);
				level.world->tick(1 / 30.0f);
				level.world->setInput(rider, {});
			};
			// In at the nearest gun, then from seat to seat.
			physics::Vec3 entry;
			float radius = 0;
			int seat = -1;
			CHECK(level.world->setSoldierPosition(soldier, level.titan(1)->position + physics::Vec3 {0, 11, -30}));
			CHECK(level.world->titanGunEntry(rider, entry, radius, seat));
			CHECK(level.world->setSoldierPosition(soldier, entry - physics::Vec3 {0, 1, 0}));
			game::SoldierInput in;
			in.use = true;
			press(in);
			// The wire, then what the client makes of it.
			const auto seated = [&](int s) {
				CHECK(level.world->playerInfo(rider, info) && info.vehicle == titan && info.seat == s);
				for (int i = 0; i < 15; ++i) tick();
				const uint16_t ghost = static_cast<uint16_t>(root + 1 + s);
				const net::RemotePlayer* player = client.world().player(rider);
				const net::RemoteObject* object = client.world().object(ghost);
				const net::ControlObjectRecord& control = client.world().controlObject();
				const bool wire = player && player->vehicleGhost == ghost && object && object->occupant == rider
					&& client.world().object(root)->occupant == -1
					&& (!own || (client.world().controlRecent() && control.ghost == ghost && control.vehicle == root));
				game::GameWorld::PlayerInfo shown;
				PlayerCamera::Remote view;
				const bool shows = hud.playerInfo(rider, shown) && hud.followed(rider, view) && shown.vehicle == copy->id()
					&& view.vehicle == copy->id() && shown.seat == s && view.seat == s && !shown.driving
					&& hud.vehicleOccupants(copy->id()) == level.world->vehicleOccupants(titan);
				if (!wire || !shows) {
					std::fprintf(stderr, "  %s, %s in seat %d (%s, ghost %d): on the wire in %d, own record %d of %d; shown in %d, watched in %d\n", mod + 5,
						own ? "himself" : "a mate", s, seats[static_cast<size_t>(s)].name.c_str(), ghost, player ? player->vehicleGhost : -1,
						control.ghost, control.vehicle, shown.seat, view.seat);
				}
				CHECK(wire && shows);
				if (!wire) return;
				const auto gunner = client::RemoteSeatGuns::seatOf(*player, *object, copy->id(), *joined.world);
				CHECK(gunner.seat == s);
				for (int g = 0; g < 3 && !seats[static_cast<size_t>(s)].podLauncher; ++g) { // (a pod array sends no weapon)
					CHECK(gunner.active[g] == level.world->seatWeaponIndex(titan, s, g));
				}
			};
			int armed = 0;
			for (int s = 0; s < static_cast<int>(seats.size()); ++s) {
				const game::GameWorld::SeatLayout& place = seats[static_cast<size_t>(s)];
				if (place.podLauncher) continue; // not by the seat keys
				in = {};
				in.switchSeat = s + 1;
				press(in);
				seated(s);
				// A while on the trigger, with the auto controller's press
				// as 1.51 sends it, and its release.
				++armed;
				const uint16_t ghost = static_cast<uint16_t>(root + 1 + s);
				const world::ObjectTemplate* gun = level.templates.find(place.name);
				const bool hub = gun && gun->settings().count("autoControllerTemplateName");
				there.clear();
				here.clear();
				firedBy.clear();
				in = {};
				in.fire = true;
				firing = true;
				if (own) client.setInput(net::playerInputFrom(in));
				else level.world->setInput(rider, in);
				if (hub) client.world().apply(net::makeAutoFire({ghost, true, false}));
				for (int i = 0; i < 120 && there.size() < 8; ++i) tick();
				firing = false;
				if (own) client.setInput({});
				else level.world->setInput(rider, {});
				if (hub) client.world().apply(net::makeAutoFire({ghost, false, false}));
				for (int i = 0; i < 20; ++i) tick();
				float furthest = 0;
				for (const auto& a : here) {
					float nearest = 1e9f;
					for (const auto& b : there) nearest = std::min(nearest, std::sqrt(physics::lengthSquared(a - b)));
					furthest = std::max(furthest, nearest);
				}
				std::fprintf(stderr, "  %s, %s fires seat %d %s%s: %zu rounds there, %zu here, %.2f m apart, %d shots not his\n", mod + 5,
					own ? "himself" : "a mate", s, place.weapon.c_str(), hub ? " (auto)" : "", there.size(), here.size(), furthest, firedBy[-1]);
				// (Not in step to the round: a few rounds' difference.)
				CHECK(there.size() >= 8 && here.size() + 4 >= there.size() && here.size() <= there.size() + 4 && furthest < 3);
				CHECK(firedBy[rider] > 0 && firedBy[-1] == 0);
			}
			CHECK(armed >= 4);
			// Out, and into a pod array.
			for (int i = 0; i < 30; ++i) tick();
			in = {};
			in.use = true;
			press(in);
			for (int i = 0; i < 30; ++i) tick();
			CHECK(client.world().player(rider)->vehicleGhost == 0 && client.world().object(static_cast<uint16_t>(root + armed))->occupant == -1);
			CHECK(level.world->titanPodEntry(rider, entry, radius) && level.world->setSoldierPosition(soldier, entry));
			press(in);
			CHECK(level.world->playerInfo(rider, info) && info.seat >= armed && seats[static_cast<size_t>(info.seat)].podLauncher);
			seated(info.seat);
			level.world->applyDamage(soldier, 1e6f, -1);
			for (int i = 0; i < 30; ++i) tick();
			const size_t quiet = here.size();
			for (int i = 0; i < 30; ++i) tick();
			CHECK(here.size() == quiet && hud.vehicleOccupants(copy->id()) == level.world->vehicleOccupants(titan));
		}
		CHECK(problems == 0);
	}
}

// A client that joins with people in a Titan's guns already (the replay
// 0x0057dda0) has each in his own gun, one ghost past the seat's place; one
// who gets out while it loads is on foot there, and so is one who does later.
TEST(Titan_LateJoinerKnowsTheGunners)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		TitanLevel level(gameDir, "Highway_Tampa", 48, true, mod);
		const uint32_t titan = level.loaded ? level.world->titanOf(1) : 0;
		CHECK(titan != 0);
		if (!titan) return;
		game::GameLogic logic;
		logic.startRound();
		host::HostSetup setup;
		setup.level = "Highway_Tampa";
		setup.gameMode = "gpm_ti";
		setup.gamePort = setup.queryPort = 0;
		host::HostedGame hosted(*level.world, logic, level.templates, setup);
		CHECK(hosted.start());
		const auto hostTick = [&] {
			level.world->tick(1 / 30.0f);
			hosted.tick();
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
		};
		const auto press = [&](int player, const game::SoldierInput& in) {
			level.world->setInput(player, in);
			hostTick();
			level.world->setInput(player, {});
			hostTick();
		};
		game::GameWorld::PlayerInfo info;
		game::SoldierInput use;
		use.use = true;
		std::vector<int> gunners;
		for (const int wanted : {1, 4}) {
			const int player = level.world->addPlayer("Gunner", 1, false);
			gunners.push_back(player);
			CHECK(level.world->spawnSoldier(player) && level.world->playerInfo(player, info));
			physics::Vec3 entry;
			float radius = 0;
			int seat = -1;
			CHECK(level.world->setSoldierPosition(info.soldier, level.titan(1)->position + physics::Vec3 {0, 11, -30}));
			CHECK(level.world->titanGunEntry(player, entry, radius, seat));
			CHECK(level.world->setSoldierPosition(info.soldier, entry - physics::Vec3 {0, 1, 0}));
			press(player, use);
			game::SoldierInput over;
			over.switchSeat = wanted + 1;
			press(player, over);
			CHECK(level.world->playerInfo(player, info) && info.vehicle == titan && info.seat == wanted);
		}
		for (int i = 0; i < 45; ++i) hostTick();
		const int stays = gunners[0], leaves = gunners[1];
		net::GameClient client;
		client.answerLoadAfterLevel = true;
		client.world().setGhostTemplates([&](uint32_t id) {
			const world::ObjectTemplate* t = level.templates.findById(id);
			return t ? net::ghostTemplateFrom(level.templates, *t) : net::GhostTemplateNode {};
		});
		CHECK(client.connect("127.0.0.1", hosted.gamePort(), {}));
		for (int i = 0; i < 3000 && !client.world().hasLevel(); ++i) { client.update(); hostTick(); }
		press(leaves, use);
		CHECK(level.world->playerInfo(leaves, info) && info.alive && info.vehicle == 0);
		client.levelLoaded();
		const auto run = [&](int ticks) {
			for (int i = 0; i < ticks; ++i) { client.update(); hostTick(); }
		};
		for (int i = 0; i < 3000 && !client.world().roundStarted(); ++i) run(1);
		run(15);
		const uint16_t root = hosted.ghostOfObject(titan);
		const auto occupant = [&](int part) {
			const net::RemoteObject* o = client.world().object(static_cast<uint16_t>(root + part));
			return o ? o->occupant : -2;
		};
		const net::RemotePlayer *in = client.world().player(stays), *out = client.world().player(leaves);
		CHECK(in && out && in->alive && out->alive);
		if (!in || !out) return;
		std::fprintf(stderr, "  %s: the gunner of seat 1 in ghost %+d, who left in %d; occupants %d %d %d, %d\n", mod + 5,
			in->vehicleGhost - root, out->vehicleGhost, occupant(0), occupant(1), occupant(2), occupant(5));
		CHECK(in->vehicleGhost == root + 2 && occupant(2) == stays && occupant(0) == -1 && occupant(1) == -1);
		CHECK(out->vehicleGhost == 0 && occupant(5) == -1);
		const std::map<uint16_t, uint32_t> ghostObjects {{root, titan}}; // (the host's Titan stands in for the client's)
		const host::RemoteHudWorld hud(client.world(), *level.world, ghostObjects);
		CHECK(hud.playerInfo(stays, info) && info.vehicle == titan && info.seat == 1 && !info.driving);
		CHECK(hud.vehicleOccupants(titan) == level.world->vehicleOccupants(titan));
		press(stays, use);
		run(15);
		CHECK(level.world->playerInfo(stays, info) && info.vehicle == 0 && in->vehicleGhost == 0 && occupant(2) == -1);
	}
}

TEST(Titan_SiloCapturePreservesMagazineAndTurnsLauncher)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		TitanLevel level(gameDir, "Suez_Canal", 48, true, mod, true);
		CHECK(level.loaded);
		if (!level.loaded) continue;

		const auto readSilo = [&] {
			const auto silos = level.world->missileSilos();
			const auto found = std::find_if(silos.begin(), silos.end(), [](const auto& s) { return s.controlPoint == 901; });
			CHECK(found != silos.end());
			return found == silos.end() ? game::GameWorld::SiloInfo {} : *found;
		};
		const auto silo = readSilo();
		const auto* object = level.objects.find(silo.object);
		CHECK(object && silo.team == 0 && silo.loaded);
		if (!object) continue;

		const auto yaw = [&] {
			world::Vec3 offset, rotation;
			CHECK(level.world->partPose(silo.object, "Missile_Silo_base", offset, rotation));
			return rotation.x;
		};
		const auto pitch = [&] {
			world::Vec3 offset, rotation;
			CHECK(level.world->partPose(silo.object, "Missile_Silo_Barrel", offset, rotation));
			return rotation.y;
		};
		const auto* target = level.titan(2);
		CHECK(target);
		if (!target) continue;
		const auto targetId = target->object;
		const auto d = target->position - silo.position;
		const float bearing = std::atan2(d.x, d.z) * 57.29578f - object->rotation().x;
		const float initialError = std::fabs(std::remainder(bearing - yaw(), 360.0f));

		level.world->setControlPointTeam(silo.controlPoint, 1);
		level.run(0.5f);
		CHECK(readSilo().team == 1 && readSilo().loaded && readSilo().reloadLeft == 0);
		const float movingYaw = yaw();
		CHECK(std::fabs(movingYaw) > 1.0f && std::fabs(movingYaw) < 18.0f);
		CHECK(std::fabs(std::remainder(bearing - movingYaw, 360.0f)) < initialError);
		CHECK(pitch() < -1.0f && pitch() > -40.0f);
		level.run(4.4f);
		CHECK(readSilo().loaded && readSilo().launched == 0);
		CHECK(std::fabs(pitch() + 90.0f) < 0.01f);
		level.run(0.9f);
		CHECK(readSilo().launched == 0);
		for (int tick = 0; tick < 12 && readSilo().launched == 0; ++tick) {
			level.run(1.0f / 30.0f);
		}
		const auto launched = readSilo();
		CHECK(launched.launched == 1 && !launched.loaded && launched.reloadLeft > 119.0f);
		const auto& projectiles = level.world->projectiles();
		const auto shot = std::find_if(projectiles.begin(), projectiles.end(), [&](const auto& p) {
			return p.shooter == silo.object && p.alive && p.lockedOn == targetId;
		});
		CHECK(shot != projectiles.end());
		if (shot != projectiles.end()) {
			CHECK(shot->velocity.y > 3.9f && std::hypot(shot->velocity.x, shot->velocity.z) < 0.01f);
			// Geometry 2 is the barrel. Its collision frame follows the
			// visual pose, and the firearm's 0.5 m offset is in that frame.
			CHECK(level.world->collisionPartCount(silo.object) == 2);
			physics::Mat3 barrel;
			physics::Vec3 pivot;
			CHECK(level.world->collisionPartFrame(silo.object, 1, barrel, pivot));
			const physics::Mat3 root = physics::Mat3::fromYawPitchRoll(
				{object->rotation().x, object->rotation().y, object->rotation().z});
			const auto muzzle = silo.position + root.transform(pivot + barrel.transform({0, 0, 0.5f}));
			CHECK(physics::lengthSquared(shot->origin - muzzle) < 0.0001f);
		}

		level.run(30);
		CHECK(readSilo().reloadLeft < 91.0f);
		level.world->setControlPointTeam(silo.controlPoint, 2);
		level.run(0.1f);
		CHECK(readSilo().team == 2 && !readSilo().loaded && readSilo().reloadLeft == 120);
		level.run(123.9f);
		CHECK(readSilo().launched == 1 && !readSilo().loaded);
		level.run(2.3f);
		CHECK(readSilo().launched == 2 && !readSilo().loaded);
	}
}

// A silo has no EntryPoint (retail enters only through those, 0x005a98e0):
// its fixed body must not take a soldier standing on it, whoever owns it.
TEST(Titan_SiloTakesNoSoldier)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		TitanLevel level(gameDir, "Suez_Canal", 48, true, mod, true);
		CHECK(level.loaded);
		if (!level.loaded) continue;
		const auto silos = level.world->missileSilos();
		CHECK(!silos.empty());
		if (silos.empty()) continue;
		const auto silo = silos.front();
		for (const auto& v : level.world->vehicleList()) {
			if (v.object == silo.object) {
				CHECK(v.freeSeats == 0 && !v.driverFree); // the bots don't head for it
			}
		}
		level.world->setControlPointTeam(silo.controlPoint, 1);
		level.run(0.1f);
		CHECK(level.world->spawnPlayer(1) != nullptr);
		game::GameWorld::PlayerInfo me;
		CHECK(level.world->playerInfo(level.world->localPlayer(), me));
		for (int k = 0; k < 4; ++k) {
			const float angle = static_cast<float>(k) * 1.5707963f;
			level.world->setSoldierPosition(me.soldier,
				{silo.position.x + 1.5f * std::sin(angle), silo.position.y, silo.position.z + 1.5f * std::cos(angle)});
			level.run(1.0f / 30.0f);
			CHECK(!level.world->vehicleInReach(level.world->localPlayer()));
			game::SoldierInput use;
			use.use = true;
			level.world->setPlayerInput(use);
			level.run(1.0f / 30.0f);
			level.world->setPlayerInput({});
			level.run(1.0f / 30.0f);
			CHECK(level.world->playerVehicle() == nullptr);
		}
	}
}

// A loaded silo taken by PAC fires its missile at EU's Titan, which hits it: 110000 damage (msilo_missile
// against veh_titan_armor, cell 1) less what passing the penetrable shield
// took (material 4112: its thickness x damageLoss 1000, at least 1000) off
// the shield; with the shield down (60 % and less) the next one comes off
// the hull whole, the forcefield is gone and the Titan stops.
TEST(Titan_SilosWearTheShieldThenTheHull)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Minsk", 48);
	if (!level.loaded) {
		return;
	}
	level.world->setControlPointTeam(503, 1); // Front Line's silo to PAC
	level.run(0.5f);
	auto silos = level.world->missileSilos();
	const auto silo = std::find_if(silos.begin(), silos.end(), [](const auto& s) { return s.controlPoint == 503; });
	CHECK(silo != silos.end() && silo->team == 1 && silo->loaded && silo->reloadLeft == 0);
	const auto* eu = level.titan(2);
	CHECK(eu && eu->hitPoints == 6e6f);
	// The controller and firearm delays, followed by the flight.
	float hitAt = -1;
	for (int second = 0; second < 180 && hitAt < 0; ++second) {
		level.run(1);
		if (level.titan(2)->hitPoints < 6e6f) {
			hitAt = static_cast<float>(second);
		}
	}
	silos = level.world->missileSilos();
	const auto fired = std::find_if(silos.begin(), silos.end(), [](const auto& s) { return s.controlPoint == 503; });
	std::fprintf(stderr, "  missile hit after %.0f s; EU Titan %.0f hit points (%.2f %%), %d launched\n", hitAt,
		level.titan(2)->hitPoints, level.titan(2)->percent, fired != silos.end() ? fired->launched : -1);
	CHECK(hitAt > 6 && hitAt < 35);
	const float through = 6e6f - level.titan(2)->hitPoints;
	CHECK(through > 110000 - 5000 && through <= 110000 - 1000 + 1);
	CHECK(level.titan(2)->shield);
	CHECK(level.count("VehicleDamage") == 1);
	// The root's name tag (addNametagOnDestroy 1, healthActivationLevel 60):
	// re-pushed on the drop, its secondary icon from 60 % down.
	CHECK(level.titan(2)->nametagPushes == 1 && level.titan(2)->healthActivationLevel == 60);
	CHECK(fired != silos.end() && fired->launched == 1 && !fired->loaded);

	// The shield down: at 61 % and below the forcefield is destroyed
	// (destroyOnParentDamageLevel 61), at 60 % the Titan no longer moves.
	level.world->setHitPoints(eu->object, 6e6f * 0.59f);
	level.run(0.5f);
	const auto* hull = level.titan(2);
	CHECK(!hull->shield && !hull->canMove);
	bool forcefieldDown = false;
	for (const auto& part : level.world->titanParts(2)) {
		if (part.kind == game::GameWorld::TitanPartInfo::Shield) {
			forcefieldDown = part.wreck;
		}
	}
	CHECK(forcefieldDown);
	const float before = hull->hitPoints;
	float second = 0;
	for (; second < 180 && level.titan(2)->hitPoints >= before; ++second) {
		level.run(1);
	}
	std::fprintf(stderr, "  the next one off the hull after %.0f s: %.0f -> %.0f\n", second, before, level.titan(2)->hitPoints);
	CHECK(std::fabs(level.titan(2)->hitPoints - (before - 110000)) < 1);
	// Down to 0 by missiles alone (onlyDamageFromChildrenLevel 0 caps it
	// there): the Titan is a wreck, VehicleDestroyed.
	level.world->setHitPoints(eu->object, 50000);
	for (second = 0; second < 180 && !level.titan(2)->wreck; ++second) {
		level.run(1);
	}
	// (The wreck's drain has begun within the second: 1 % of its 3,000,000
	// wreckHitPoints a second.)
	CHECK(level.titan(2)->wreck && level.titan(2)->hitPoints <= 0 && level.titan(2)->hitPoints >= -30001);
	CHECK(level.destroyed(eu->object) == 1);
	// The core went with it (destroyOnParentDamageLevel 0).
	CHECK(level.titan(2)->coreDestroyed);
	CHECK(level.world->titanSpawnPoints(2).empty());
	// The crash (0x00652380, 0x00654730): the armour drains to
	// -wreckHitPoints over timeToStayAsWreck (100 s), the explosion groups
	// going off at their levels (-1 to -36 %), the core explosion event at
	// -38 %; then the wreck is deleted. It coasts to a stop at its height.
	// Bots on: in gpm_ti AIDLL's slot 0x20 is true (the level load's init,
	// 0x004af290), so the wreck drains at 1x, 1 %/s, as any wreck outside
	// sp1 / gpm_sp / gpm_coop.
	level.world->setAiRunning(true);
	CHECK(!level.world->wreckDrainsFast());
	const uint32_t wreck = eu->object;
	const float height = level.titan(2)->position.y;
	float exploded = -1, gone = -1;
	int lowest = 0, groups = 0, last = game::GameWorld::kNoArmorEffect;
	for (second = 0; second < 110 && gone < 0; second += 0.5f) {
		level.run(0.5f);
		const auto t = level.titan(2);
		if (!t || t->object != wreck) {
			gone = second;
			break;
		}
		if (t->effectLevel != last) {
			++groups;
			last = t->effectLevel;
			lowest = std::min(lowest, last);
		}
		if (t->coreExplosion && exploded < 0) {
			exploded = second;
		}
		CHECK(std::fabs(t->position.y - height) < 0.01f);
	}
	std::fprintf(stderr, "  the wreck: %d explosion groups down to %d %%, the core explosion after %.1f s, gone after %.1f s\n",
		groups, lowest, exploded, gone);
	CHECK(lowest == -36 && groups >= 30);
	CHECK(exploded > 36 && exploded < 40);
	CHECK(gone > 98 && gone < 102);
	CHECK(!level.world->objects().find(wreck));
}

// The core's sequence through the game logic's damage: the four consoles
// (7000 each) destroyed take 2 each off the doors' 10 (parentDamageWreck
// 20 % of the doors' maxHitPoints); at 2, under their criticalDamage 3,
// the doors burn down at 1 a second and open (their wreck: 1 % of the
// core's 40000); the core's damage takes the Titan's share with it
// (parentDamageAlive 1), and its end is the Titan's end.
TEST(Titan_ConsolesDoorsAndCoreDestroyTheTitan)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Minsk", 48);
	if (!level.loaded) {
		return;
	}
	const auto* pac = level.titan(1);
	CHECK(pac != nullptr);
	if (!pac) {
		return;
	}
	const int attacker = level.world->addPlayer("Eu", 2, true);
	const int own = level.world->addPlayer("Pac", 1, true);
	uint32_t core = 0, doors = 0;
	std::vector<uint32_t> consoles;
	for (const auto& part : level.world->titanParts(1)) {
		if (part.kind == game::GameWorld::TitanPartInfo::Console) {
			consoles.push_back(part.id);
		} else if (part.kind == game::GameWorld::TitanPartInfo::Core) {
			core = part.id;
		} else if (part.kind == game::GameWorld::TitanPartInfo::CoreDoors) {
			doors = part.id;
		}
	}
	CHECK(consoles.size() == 4 && core && doors);
	if (consoles.size() != 4 || !core || !doors) {
		return;
	}
	// The Titan's own team does it no harm (takeDamageFromOwnTeam 0).
	level.world->applyDamage(consoles[0], 5000, own);
	CHECK(level.world->hitPoints(consoles[0]) == 7000);
	// Each brought down into its wreck. 0x004c0e40 hands the doors their
	// share only for a wreck (state 1), but the killing blow is limited
	// (0x00656320: hit points + min(0.8 x wreckHitPoints, half the rest)),
	// so even an overkill leaves a console a wreck (-8 of its -10) and the
	// doors lose their 2.
	for (size_t i = 0; i < consoles.size(); ++i) {
		level.world->applyDamage(consoles[i], i == 0 ? 1e6f : 7005, attacker);
		CHECK(level.world->hitPoints(consoles[i]) <= 0 && level.world->hitPoints(consoles[i]) > -10);
		CHECK(i != 0 || std::fabs(level.world->hitPoints(consoles[i]) + 8) < 1e-3f);
		CHECK(std::fabs(level.world->hitPoints(doors) - (10.0f - 2.0f * static_cast<float>(i + 1))) < 1e-3f);
	}
	CHECK(level.titan(1)->consolesLeft == 0);
	CHECK(level.count("TitanPartDestroyed") == 4);
	CHECK(!level.titan(1)->coreExposed);
	level.run(1.1f);
	CHECK(!level.titan(1)->coreExposed && std::fabs(level.world->hitPoints(doors) - 1) < 1e-3f);
	level.run(1.1f);
	CHECK(level.titan(1)->coreExposed);
	// The doors' wreck took 1 % of the core (400); the core passed on its
	// share (400 of 40000: 1 %) to the Titan.
	CHECK(std::fabs(level.world->hitPoints(core) - 39600) < 1);
	CHECK(std::fabs(level.titan(1)->hitPoints - 6e6f * 0.99f) < 2);
	// A quarter of what the core has left: the Titan loses a quarter too.
	const float titanBefore = level.titan(1)->hitPoints;
	level.world->applyDamage(core, 9900, attacker);
	CHECK(std::fabs(level.titan(1)->hitPoints - titanBefore * 0.75f) < 2);
	CHECK(level.titan(1)->percent < 75 && !level.titan(1)->wreck);
	// The rest: the core and the Titan go together.
	level.world->applyDamage(core, 1e6f, attacker);
	CHECK(level.titan(1)->coreDestroyed);
	CHECK(level.titan(1)->wreck && level.titan(1)->hitPoints <= 0);
	std::fprintf(stderr, "  core destroyed: %zu TitanCoreDestroyed, %zu VehicleDestroyed of the Titan\n",
		level.count("TitanCoreDestroyed"), level.destroyed(pac->object));
	CHECK(level.count("TitanCoreDestroyed") == 1 && level.destroyed(pac->object) == 1);
	// A dead Titan takes no more (0x004c0e40).
	const float wreck = level.titan(1)->hitPoints;
	level.world->applyDamage(pac->object, 1000, attacker);
	CHECK(level.titan(1)->hitPoints == wreck);
	// Shots straight at the hull stop at 0 (onlyDamageFromChildrenLevel 0):
	// the other Titan, hit for more than it has.
	const auto* eu = level.titan(2);
	level.world->applyDamage(eu->object, 7e6f, own);
	CHECK(level.titan(2)->hitPoints == 0 && level.titan(2)->wreck);
}

// The commander's order: accepted inside the Titans' combat area, the Titan
// sets off towards it two seconds on, at about a metre a second (0.33
// pushed, damped 0.99 a tick); not again within minTimeBetweenActivation
// (5 s); refused outside the area; with the shield down it drifts to a stop.
TEST(Titan_MovesToTheCommandersTarget)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Minsk", 48);
	if (!level.loaded) {
		return;
	}
	const auto start = level.titan(1)->position;
	CHECK(level.world->moveTitan(1, 5000, 5000) == game::GameWorld::TitanMove::Unable); // outside CombatArea_141_Titans
	CHECK(level.world->moveTitan(1, 300, -200) == game::GameWorld::TitanMove::Accepted);
	CHECK(level.world->moveTitan(1, 300, -100) == game::GameWorld::TitanMove::TooSoon);
	level.run(1.9f);
	CHECK(physics::lengthSquared(level.titan(1)->position - start) < 1e-4f);
	level.run(60);
	const auto moved = level.titan(1)->position;
	const physics::Vec3 way {300 - start.x, 0, -200 - start.z};
	const float along = physics::dot(moved - start, way) / std::sqrt(physics::lengthSquared(way));
	const float speed = std::sqrt(physics::lengthSquared(level.titan(1)->velocity));
	std::fprintf(stderr, "  after a minute: %.1f m towards the target, %.2f m/s, height %.2f -> %.2f\n", along, speed, start.y,
		moved.y);
	CHECK(along > 10 && along < 70);
	CHECK(speed > 0.3f && speed < 1.2f);
	CHECK(std::fabs(moved.y - start.y) < 1e-3f);
	// The spawn points go with it.
	for (uint32_t id : level.world->titanSpawnPoints(1)) {
		CHECK(level.objects.find(id)->position().x > start.x - 300);
	}
	// The shield down: no more push, the damping stops it.
	level.world->setHitPoints(level.titan(1)->object, 6e6f * 0.5f);
	level.run(30);
	CHECK(std::sqrt(physics::lengthSquared(level.titan(1)->velocity)) < 0.05f);
	CHECK(!level.titan(1)->canMove);
}

// Selecting a Titan must use its own moving spawn points even when its
// control-point group also contains the level's ordinary ground spawns.
TEST(Titan_SuezDeploymentSelectsInteriorOnly)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Suez_Canal", 48);
	CHECK(level.loaded);
	if (!level.loaded) {
		return;
	}
	const game::GameWorld::TitanInfo* titan = level.titan(2);
	CHECK(titan != nullptr);
	if (!titan) {
		return;
	}
	const uint32_t ownTitan = titan->object;
	const int ownTeam = titan->team;
	const int titanControlPoint = titan->controlPoint;
	const std::vector<uint32_t> interiors = level.world->titanSpawnPoints(ownTeam);
	CHECK(interiors.size() == 7);
	int groundPoints = 0;
	for (const auto& object : level.objects.objects()) {
		const world::ObjectTemplate* templ = object->objectTemplate();
		if (!templ || templ->typeName() != "SpawnPoint") {
			continue;
		}
		int controlPoint = object->controlPointId();
		if (controlPoint < 0) {
			const auto setting = templ->settings().find("controlPointId");
			if (setting != templ->settings().end()) {
				controlPoint = std::atoi(setting->second.c_str());
			}
		}
		if (controlPoint == titanControlPoint
			&& std::find(interiors.begin(), interiors.end(), object->id()) == interiors.end()) {
			++groundPoints;
		}
	}
	CHECK(groundPoints > 0); // Suez's Titan CP group is genuinely mixed.

	const int bot = level.world->addPlayer("Titan deploy", ownTeam, true);
	level.world->setSpawnTitan(bot, ownTitan);
	CHECK(level.world->spawnChoice(bot) == game::GameWorld::kSpawnOnTitan);
	CHECK(level.world->spawnTitan(bot) == ownTitan);
	CHECK(level.world->spawnSoldier(bot));
	game::GameWorld::PlayerInfo info;
	CHECK(level.world->playerInfo(bot, info) && info.alive);
	float nearestInterior = std::numeric_limits<float>::max();
	for (uint32_t id : interiors) {
		const world::Object* point = level.objects.find(id);
		if (point) {
			nearestInterior = std::min(nearestInterior, std::sqrt(physics::lengthSquared(info.position - physics::Vec3 {point->position().x, point->position().y, point->position().z})));
		}
	}
	CHECK(nearestInterior < 2.0f);
	// The plain CP choice still carries this Titan's CP id in the native
	// object metadata, but must keep its ground deployment points separate.
	for (int i = 0; i < 6; ++i) {
		const int ground = level.world->addPlayer("Ground CP deploy " + std::to_string(i), ownTeam, false);
		level.world->setSpawnChoice(ground, titanControlPoint);
		CHECK(level.world->spawnSoldier(ground));
		game::GameWorld::PlayerInfo groundInfo;
		CHECK(level.world->playerInfo(ground, groundInfo) && groundInfo.alive);
		float nearestGroundPick = std::numeric_limits<float>::max();
		for (uint32_t id : interiors) {
			const world::Object* point = level.objects.find(id);
			if (point) {
				const physics::Vec3 at {point->position().x, point->position().y, point->position().z};
				nearestGroundPick = std::min(nearestGroundPick,
					std::sqrt(physics::lengthSquared(groundInfo.position - at)));
			}
		}
		CHECK(nearestGroundPick > 2.0f);
	}
	const auto mobileGroups = level.world->spawnableGroups(ownTeam);
	const auto titanGroup = std::find_if(mobileGroups.begin(), mobileGroups.end(), [ownTitan](const auto& group) {
		return group.mobileObject == ownTitan;
	});
	CHECK(titanGroup != mobileGroups.end());
	if (titanGroup != mobileGroups.end()) {
		CHECK(titanGroup->id >= 0xc0 && titanGroup->id <= 0xff);
		CHECK(titanGroup->points.size() == interiors.size());
		const int grouped = level.world->addPlayer("Titan group deploy", ownTeam, true);
		level.world->setSpawnGroupChoice(grouped, titanGroup->id);
		level.world->requireSpawnConfirmation(grouped);
		CHECK(level.world->requestSpawn(grouped));
		CHECK(level.world->spawnSoldier(grouped));
		game::GameWorld::PlayerInfo info;
		CHECK(level.world->playerInfo(grouped, info) && info.alive);
		float nearest = std::numeric_limits<float>::max();
		for (uint32_t id : interiors) {
			const world::Object* point = level.objects.find(id);
			if (point) nearest = std::min(nearest,
				std::sqrt(physics::lengthSquared(info.position - physics::Vec3 {point->position().x, point->position().y, point->position().z})));
		}
		CHECK(nearest < 2.0f);
	}

	const int invalid = level.world->addPlayer("Invalid Titan deploy", ownTeam, true);
	level.world->setSpawnTitan(invalid, 0xffffffffu);
	CHECK(!level.world->spawnSoldier(invalid)); // no ground-spawn fallback for an invalid Titan choice
	const game::GameWorld::TitanInfo* enemyTitan = level.titan(1);
	const int enemy = level.world->addPlayer("Enemy Titan deploy", ownTeam, true);
	CHECK(enemyTitan != nullptr);
	if (enemyTitan) {
		level.world->setSpawnTitan(enemy, enemyTitan->object);
		CHECK(!level.world->spawnSoldier(enemy)); // enemy Titan choice is refused without a ground fallback
	}
	level.world->setGameMode("gpm_cq");
	const int conquest = level.world->addPlayer("Conquest Titan deploy", ownTeam, true);
	level.world->setSpawnTitan(conquest, ownTitan);
	CHECK(!level.world->spawnSoldier(conquest)); // Conquest does not gain Titan deployment
}

TEST(GameWorld_SpawnGroupsSuez902SplitAverageSelectionAndRoundReset)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	TitanLevel level(gameDir, "Suez_Canal", 48, true, "mods/Project_Remaster_v17_Final");
	CHECK(level.loaded);
	if (!level.loaded) return;
	int team = 0;
	for (const auto& point : level.world->controlPointList()) {
		if (point.id == 902) team = point.team;
	}
	CHECK(team == 1 || team == 2);
	const auto groups = level.world->spawnableGroups(team);
	std::vector<game::GameWorld::SpawnGroupInfo> cpGroups;
	for (const auto& group : groups) {
		if (group.controlPoint == 902) cpGroups.push_back(group);
	}
	std::sort(cpGroups.begin(), cpGroups.end(), [](const auto& a, const auto& b) { return a.templateGroup < b.templateGroup; });
	CHECK(cpGroups.size() == 2);
	if (cpGroups.size() != 2) return;
	CHECK(cpGroups[0].templateGroup == 0 && cpGroups[0].points.size() >= 5);
	CHECK(cpGroups[1].templateGroup == 5 && cpGroups[1].points.size() == 2);
	for (int suffix = 1; suffix <= 5; ++suffix) {
		const std::string expectedName = "CPNAME_SC_Ti_InnerBridgeLock_" + std::to_string(suffix) + "_0";
		CHECK(std::any_of(cpGroups[0].points.begin(), cpGroups[0].points.end(), [&](uint32_t id) {
			const world::Object* point = level.objects.find(id);
			return point && point->objectTemplate() && point->objectTemplate()->name() == expectedName;
		}));
	}
	for (const char* suffix : {"_7", "_8"}) {
		CHECK(std::any_of(cpGroups[1].points.begin(), cpGroups[1].points.end(), [&](uint32_t id) {
			const world::Object* point = level.objects.find(id);
			if (!point || !point->objectTemplate()) return false;
			const std::string& name = point->objectTemplate()->name();
			const size_t length = std::char_traits<char>::length(suffix);
			return name.size() >= length && name.compare(name.size() - length, length, suffix) == 0;
		}));
	}
	for (const auto& group : cpGroups) {
		physics::Vec3 mean;
		for (uint32_t id : group.points) {
			const world::Object* point = level.objects.find(id);
			CHECK(point != nullptr);
			if (point) mean += {point->position().x, point->position().y, point->position().z};
		}
		const float n = static_cast<float>(group.points.size());
		mean = {mean.x / n, mean.y / n, mean.z / n};
		CHECK(std::fabs(group.position.x - mean.x) < 0.01f);
		CHECK(std::fabs(group.position.y - mean.y) < 0.01f);
		CHECK(std::fabs(group.position.z - mean.z) < 0.01f);
	}
	CHECK(cpGroups[0].id == 1);
	std::vector<game::GameWorld::SpawnGroupInfo> localCpGroups;
	for (const auto& group : level.world->spawnGroups(team)) {
		if (group.controlPoint == 902) localCpGroups.push_back(group);
	}
	std::sort(localCpGroups.begin(), localCpGroups.end(), [](const auto& a, const auto& b) { return a.templateGroup < b.templateGroup; });
	CHECK(localCpGroups.size() == 2);
	const auto markers = main::spawnGroupMarkers(localCpGroups, cpGroups[1].id);
	CHECK(markers.size() == 2); // one local map marker for each available group on CP 902
	CHECK(markers[0].id == cpGroups[0].id && !markers[0].selected);
	CHECK(markers[1].id == cpGroups[1].id && markers[1].selected);
	CHECK(markers[0].active && markers[1].active);
	CHECK(std::fabs(markers[0].x - cpGroups[0].position.x) < 0.01f);
	CHECK(std::fabs(markers[1].z - cpGroups[1].position.z) < 0.01f);
	const auto controlPointNames = level.world->controlPointList();
	const auto titanInfos = level.world->titans();
	const std::string baseLabel = main::spawnGroupLabel(localCpGroups[0], controlPointNames, titanInfos, level.objects, {});
	const std::string splitLabel = main::spawnGroupLabel(localCpGroups[1], controlPointNames, titanInfos, level.objects, {});
	CHECK(!baseLabel.empty());
	CHECK(baseLabel == splitLabel); // group suffixes do not change the localized CP marker label
	const int player = level.world->addPlayer("Spawn group 5", team, false);
	level.world->setSpawnGroupChoice(player, cpGroups[1].id);
	level.world->requireSpawnConfirmation(player);
	CHECK(level.world->spawnGroupAvailable(cpGroups[1].id, player));
	CHECK(std::string(dice::main::deploymentSpawnInfo(level.world->spawnGroupChoice(player) >= 0,
		false, 0, level.world->spawnGroupAvailable(level.world->spawnGroupChoice(player), player)))
		== "HUD_CENTERINFOBOX_presstospawn");
	CHECK(level.world->spawnGroupChoice(player) == cpGroups[1].id);
	CHECK(level.world->requestSpawn(player));
	CHECK(level.world->spawnSoldier(player));
	game::GameWorld::PlayerInfo spawned;
	CHECK(level.world->playerInfo(player, spawned) && spawned.alive);
	float nearestGroupFive = std::numeric_limits<float>::max();
	for (uint32_t id : cpGroups[1].points) {
		const world::Object* point = level.objects.find(id);
		if (point) nearestGroupFive = std::min(nearestGroupFive,
			std::sqrt(physics::lengthSquared(spawned.position - physics::Vec3 {point->position().x, point->position().y, point->position().z})));
	}
	CHECK(nearestGroupFive < 2.0f);
	float nearestBase = std::numeric_limits<float>::max();
	for (uint32_t id : cpGroups[0].points) {
		const world::Object* point = level.objects.find(id);
		if (point) nearestBase = std::min(nearestBase,
			std::sqrt(physics::lengthSquared(spawned.position - physics::Vec3 {point->position().x, point->position().y, point->position().z})));
	}
	CHECK(nearestBase > 2.0f);
	const int second = level.world->addPlayer("Second spawn group 5", team, false);
	level.world->setSpawnGroupChoice(second, cpGroups[1].id);
	level.world->requireSpawnConfirmation(second);
	CHECK(level.world->spawnGroupAvailable(cpGroups[1].id, second));
	CHECK(level.world->requestSpawn(second));
	CHECK(level.world->spawnSoldier(second));
	const int third = level.world->addPlayer("Occupied spawn group 5", team, false);
	level.world->setSpawnGroupChoice(third, cpGroups[1].id);
	level.world->requireSpawnConfirmation(third);
	CHECK(level.world->spawnGroupAvailable(cpGroups[1].id, third));
	CHECK(level.world->requestSpawn(third));
	CHECK(level.world->spawnSoldier(third)); // the explicit path retries from the group when both points are occupied
	level.world->resetRound();
	const auto resetGroups = level.world->spawnableGroups(team);
	const auto base = std::find_if(resetGroups.begin(), resetGroups.end(), [](const auto& group) {
		return group.controlPoint == 902 && group.templateGroup == 0;
	});
	const auto split = std::find_if(resetGroups.begin(), resetGroups.end(), [](const auto& group) {
		return group.controlPoint == 902 && group.templateGroup == 5;
	});
	CHECK(base != resetGroups.end() && base->id == cpGroups[0].id);
	CHECK(split != resetGroups.end() && split->id == cpGroups[1].id);
}

TEST(GameWorld_SuezSP16HidesAiOnlyHumanMarkers)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	TitanLevel level(gameDir, "Suez_Canal", 16, true, "mods/Project_Remaster_v17_Final", false, nullptr, "gpm_sp");
	CHECK(level.loaded);
	if (!level.loaded) return;
	level.world->setControlPointTeam(601, 2);
	const int human = level.world->addPlayer("Human spawn map", 2, false);
	const int bot = level.world->addPlayer("AI spawn map", 2, true);
	const auto allHumanViewGroups = level.world->spawnGroups(2, human);
	const auto humanGroups = level.world->humanSpawnGroups(2, human);
	const auto botGroups = level.world->humanSpawnGroups(2, bot);
	const auto isRefugeeGroupOne = [](const auto& group) { return group.controlPoint == 601 && group.templateGroup == 1; };
	const auto isRefugeeGroupZero = [](const auto& group) { return group.controlPoint == 601 && group.templateGroup == 0; };
	CHECK(std::any_of(allHumanViewGroups.begin(), allHumanViewGroups.end(), isRefugeeGroupOne));
	CHECK(std::none_of(humanGroups.begin(), humanGroups.end(), isRefugeeGroupOne));
	CHECK(std::any_of(humanGroups.begin(), humanGroups.end(), isRefugeeGroupZero));
	CHECK(std::any_of(botGroups.begin(), botGroups.end(), isRefugeeGroupOne));
	const auto aiGroup = std::find_if(botGroups.begin(), botGroups.end(), isRefugeeGroupOne);
	CHECK(aiGroup != botGroups.end() && aiGroup->available);
	const auto humanBase = std::find_if(humanGroups.begin(), humanGroups.end(), isRefugeeGroupZero);
	CHECK(humanBase != humanGroups.end());
	if (humanBase == humanGroups.end()) return;
	for (uint32_t id : humanBase->points) {
		world::Object* point = level.objects.find(id);
		CHECK(point && point->objectTemplate());
		if (!point || !point->objectTemplate()) continue;
		world::ObjectTemplate* pointTemplate = level.templates.find(point->objectTemplate()->name());
		CHECK(pointTemplate != nullptr);
		if (pointTemplate) pointTemplate->settings()["setEnterOnSpawn"] = "1";
		point->setPosition({100000, 50, 100000}); // no vehicle seat can serve these human-eligible points
	}
	const auto blockedGroups = level.world->humanSpawnGroups(2, human);
	const auto blockedBase = std::find_if(blockedGroups.begin(), blockedGroups.end(), isRefugeeGroupZero);
	CHECK(blockedBase != blockedGroups.end());
	if (blockedBase != blockedGroups.end()) {
		CHECK(!blockedBase->available);
		const auto markers = main::spawnGroupMarkers({*blockedBase}, blockedBase->id);
		CHECK(markers.size() == 1);
		if (markers.size() == 1) CHECK(!markers.front().active); // human-eligible, temporarily unavailable groups stay visible
	}
}

TEST(GameWorld_RemasterShuhiaSinglePlayerTitanSpawnGroup)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	TitanLevel level(gameDir, "Shuhia_Taiba", 48, true, "mods/Project_Remaster_v17_Final", false, nullptr, "gpm_sp");
	CHECK(level.loaded);
	if (!level.loaded) return;
	const auto titans = level.world->titans();
	for (int team : {1, 2}) {
		const auto ownTitan = std::find_if(titans.begin(), titans.end(), [team](const auto& titan) { return titan.team == team; });
		CHECK(ownTitan != titans.end());
		if (ownTitan == titans.end()) continue;
		const int player = level.world->addPlayer("Human Titan group deploy", team, false);
		const auto groups = level.world->spawnGroups(team, player);
		const auto group = std::find_if(groups.begin(), groups.end(), [ownTitan](const auto& candidate) {
			return candidate.mobileObject == ownTitan->object && candidate.id >= 0xc0 && candidate.id <= 0xff;
		});
		CHECK(group != groups.end());
		if (group == groups.end()) continue;
		CHECK(group->available);
		CHECK(level.world->spawnGroupAvailable(group->id, player));
		CHECK(group->points.size() == 7);
		const int bot = level.world->addPlayer("Titan bot deploy", team, true);
		CHECK(!level.world->spawnGroupAvailable(group->id, bot));
		level.world->setSpawnGroupChoice(player, group->id);
		level.world->requireSpawnConfirmation(player);
		CHECK(level.world->requestSpawn(player));
		CHECK(level.world->spawnSoldier(player));
		game::GameWorld::PlayerInfo info;
		CHECK(level.world->playerInfo(player, info) && info.alive);
		float nearest = std::numeric_limits<float>::max();
		for (uint32_t id : group->points) {
			const world::Object* point = level.objects.find(id);
			if (point) nearest = std::min(nearest,
				std::sqrt(physics::lengthSquared(info.position - physics::Vec3 {point->position().x, point->position().y, point->position().z})));
		}
		CHECK(nearest < 2.0f);
		if (team == 1) {
			const int legacy = level.world->addPlayer("Human legacy Titan deploy", team, false);
			level.world->setSpawnTitan(legacy, ownTitan->object);
			CHECK(level.world->spawnSoldier(legacy));
			game::GameWorld::PlayerInfo legacyInfo;
			CHECK(level.world->playerInfo(legacy, legacyInfo) && legacyInfo.alive);
			const int botLegacy = level.world->addPlayer("Titan bot legacy deploy", team, true);
			level.world->setSpawnTitan(botLegacy, ownTitan->object);
			CHECK(!level.world->spawnSoldier(botLegacy));
		}
	}
}

// Minsk_Titan16 (gpm_ti 16): its own archives' Titans and silos
// (missile_silo_v22) work the same way.
TEST(Titan_MinskTitan16)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Minsk_Titan16", 16);
	if (!level.loaded) {
		return;
	}
	CHECK(level.world->titans().size() == 2);
	const auto silos = level.world->missileSilos();
	CHECK(!silos.empty());
	if (silos.empty() || !level.titan(1) || !level.titan(2)) {
		return;
	}
	level.world->setControlPointTeam(silos[0].controlPoint, 2);
	const float before = level.titan(1)->hitPoints;
	float second = 0;
	for (; second < 200 && level.titan(1)->hitPoints >= before; ++second) {
		level.run(1);
	}
	std::fprintf(stderr, "  Minsk_Titan16: %zu silos; PAC's Titan hit after %.0f s: %.0f\n", silos.size(), second,
		level.titan(1)->hitPoints);
	CHECK(level.titan(1)->hitPoints < before);
}

// A soldier at its Titan's pod array drops in a pod (eu_pod0, a rigid body
// falling at gravityModifier 1.5 with its drag) and steps out where it lands.
TEST(Titan_PodArrayDropsASoldier)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	geom::GeometryTemplateManager geometries;
	TitanLevel level(gameDir, "Minsk", 48, true, nullptr, false, &geometries);
	if (!level.loaded) {
		return;
	}
	CHECK(level.world->spawnPlayer(1) != nullptr);
	const int bot = level.world->localPlayer();
	level.world->setSpawnChoice(bot, 501);
	game::GameWorld::PlayerInfo info;
	physics::Vec3 entry;
	float radius = 0;
	for (int tries = 0; tries < 30 && !level.world->titanPodEntry(bot, entry, radius); ++tries) {
		if (level.world->playerInfo(bot, info) && info.alive) {
			level.world->setHitPoints(info.soldier, 0);
			level.run(16);
		} else {
			level.world->spawnSoldier(bot);
		}
		level.run(0.1f);
	}
	CHECK(level.world->titanPodEntry(bot, entry, radius));
	level.world->playerInfo(bot, info);
	CHECK(level.world->setSoldierPosition(info.soldier, entry));
	// This fixture loads generic templates without the game's sound factory.
	// Supply the sound child that activeSafe cannot create in that fixture.
	if (!level.templates.find("S_e_POD_Launch_Start")) {
		level.templates.registerType(0x7ffff1, "Sound");
		level.templates.create("Sound", "S_e_POD_Launch_Start");
	}
	game::SoldierInput enterPod;
	enterPod.use = true;
	level.world->setInput(bot, enterPod);
	level.run(0.1f);
	CHECK(!level.world->ridingPod(bot));
	level.world->takeEffectSounds();
	CHECK(level.world->launchPod(bot));
	const auto launchSounds = level.world->takeEffectSounds();
	CHECK(std::any_of(launchSounds.begin(), launchSounds.end(), [](const auto& s) { return s.name == "S_e_POD_Launch_Start"; }));
	CHECK(level.world->ridingPod(bot) && level.world->pods().size() == 1);
	sound::SoundManager manager(nullptr, level.templates);
	manager.registerTemplateType();
	auto* ambient = dynamic_cast<sound::SoundObjectTemplate*>(level.templates.create(sound::SoundObjectTemplate::kClassId, "S_test_pod_Ambient"));
	CHECK(ambient != nullptr);
	if (ambient) ambient->setSoundFilenames("pod.wav");
	// eu_pod0 references shared base-pod audio, rather than S_eu_pod0_*.
	auto* podTemplate = level.templates.find("eu_pod0");
	CHECK(podTemplate != nullptr);
	if (podTemplate) podTemplate->children().push_back({"S_test_pod_Ambient"});
	sound::GameSounds sounds(manager);
	GameAudio audio(*level.world, level.objects, level.templates, manager, sounds, nullptr);
	GameAudio::Camera camera;
	camera.firstPerson = true;
	audio.tick(camera);
	CHECK(audio.listenerState().seat == "eu_pod0");
	CHECK(audio.listenerState().ambient == "S_test_pod_Ambient");
	CHECK(std::fabs(audio.listenerState().listenerObstruction - 0.01f) < 0.0001f);
	float second = 0;
	// Its keepUp ForceObject's couple (0x0062b750) holds it near upright in
	// the air.
	float tilt = 0;
	for (; second < 60 && level.world->ridingPod(bot); second += 0.5f) {
		level.run(0.5f);
		for (const auto& pod : level.world->pods()) {
			if (const world::Object* o = level.world->objects().find(pod.object)) {
				tilt = std::max({tilt, std::fabs(o->rotation().y), std::fabs(o->rotation().z)});
			}
		}
	}
	level.world->playerInfo(bot, info);
	std::fprintf(stderr, "  the pod landed after %.1f s at %.0f/%.0f/%.0f (from %.0f/%.0f/%.0f), tilted at most %.1f degrees\n",
		second, info.position.x, info.position.y, info.position.z, entry.x, entry.y, entry.z, tilt);
	CHECK(tilt < 30);
	CHECK(!level.world->ridingPod(bot) && info.alive && info.vehicle == 0);
	audio.tick(camera);
	CHECK(audio.listenerState().ambient.empty());
	CHECK(info.position.y < 200); // down from the Titan's 287 to the ground
}

// The Titans' gun seats: each gun hub (eu_groundcanone3*_hub,
// eu_aacannon*_hub) is a seat of the Titan's, entered at its console inside
// (the hub's own EntryPoint, setEntryRadius 5); the gunner turns the
// turret within its bundle's limits in the hub's frame and fires its gun;
// with the gun's armour out (disableInputOnDestroy) it stops, and the
// Titan's wreck puts the gunners out.
TEST(Titan_GunSeatsAreMannedAndFire)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Minsk", 48);
	if (!level.loaded) {
		return;
	}
	const uint32_t eu = level.world->titanOf(2);
	CHECK(eu != 0);
	const std::vector<game::GameWorld::SeatLayout> seats = level.world->vehicleSeats(eu);
	CHECK(seats.size() == 8);
	int ground = -1, aa = -1;
	for (size_t i = 0; i < seats.size(); ++i) {
		std::fprintf(stderr, "  seat %zu %s: gun %s, frame %.0f, yaw %.0f..%.0f, pitch %.0f..%.0f\n", i, seats[i].name.c_str(),
			seats[i].weapon.c_str(), seats[i].frameYaw, seats[i].minYaw, seats[i].maxYaw, seats[i].minPitch, seats[i].maxPitch);
		if (seats[i].name == "eu_groundcanone3_01_hub") {
			ground = static_cast<int>(i);
		}
		if (seats[i].name == "eu_aacannon_hub") {
			aa = static_cast<int>(i);
		}
	}
	CHECK(ground >= 0 && aa >= 0);
	CHECK(std::fabs(std::fabs(seats[static_cast<size_t>(ground)].frameYaw) - 180) < 1);
	CHECK(seats[0].minYaw == -45 && seats[0].maxYaw == 45); // EU_groundcanonE3_Base
	CHECK(seats[static_cast<size_t>(ground)].maxYaw < 180);
	const int gunner = level.world->addPlayer("Gunner", 2, false);
	CHECK(level.world->spawnSoldier(gunner));
	game::GameWorld::PlayerInfo info;
	level.world->playerInfo(gunner, info);
	// Into the Titan, at a console: the nearest free gun.
	const auto titan = level.titan(2);
	CHECK(level.world->setSoldierPosition(info.soldier, titan->position + physics::Vec3 {0, 11, -30}));
	physics::Vec3 entry;
	float radius = 0;
	int seat = -1;
	CHECK(level.world->titanGunEntry(gunner, entry, radius, seat));
	CHECK(radius == 5 && seat >= 0);
	CHECK(level.world->setSoldierPosition(info.soldier, entry - physics::Vec3 {0, 1, 0}));
	game::SoldierInput input;
	input.use = true;
	level.world->setInput(gunner, input);
	level.run(0.1f);
	level.world->playerInfo(gunner, info);
	CHECK(info.vehicle == eu && info.seat == seat);
	CHECK(!level.world->drivesSeat(eu, info.seat));
	// Over to the rear ground cannon; turn far right: the hub's limit holds.
	input = {};
	input.switchSeat = ground + 1;
	level.world->setInput(gunner, input);
	level.run(0.1f);
	// The bundles turn at their own speeds (stepGunner): lead the gun past
	// its yaw limit, then down to -30.
	const auto tick = [&](const game::SoldierInput& in) { level.world->setInput(gunner, in); level.run(1 / 30.0f); };
	const auto gun = [&](float& y, float& p) { level.world->gunAim(eu, ground, y, p); };
	float look = 0;
	const float limit = seats[static_cast<size_t>(ground)].frameYaw + seats[static_cast<size_t>(ground)].maxYaw;
	seataim::steerGun(tick, gun, look, limit + 20, NAN);
	level.world->playerInfo(gunner, info);
	CHECK(info.seat == ground);
	float yaw = 0, pitch = 0;
	CHECK(level.world->gunAim(eu, ground, yaw, pitch));
	std::fprintf(stderr, "  rear ground cannon aim: yaw %.1f, pitch %.1f\n", yaw, pitch);
	CHECK(std::fabs(std::remainder(yaw - limit, 360.0f)) < 0.5f);
	seataim::steerGun(tick, gun, look, NAN, -30);
	CHECK(level.world->gunAim(eu, ground, yaw, pitch) && std::fabs(pitch + 30) < 0.5f);
	input = {};
	input.aimPitch = look;
	// Fire: its rounds leave backwards and down.
	const size_t before = level.world->projectiles().size();
	input.turn = 0;
	input.fire = true;
	level.world->setInput(gunner, input);
	level.run(0.2f);
	CHECK(level.world->projectiles().size() > before);
	const game::Projectile& round = level.world->projectiles().back();
	CHECK(round.velocity.y < 0 && round.player == gunner);
	// Its armour out: no more rounds.
	for (const auto& part : level.world->titanParts(2)) {
		if (part.kind == game::GameWorld::TitanPartInfo::Gun && part.position.z < titan->position.z - 60) {
			level.world->applyDamage(part.id, 1e5f, -1);
		}
	}
	level.run(1.5f);
	size_t fresh = 0;
	for (const auto& p : level.world->projectiles()) {
		fresh += p.player == gunner && p.age < 0.4f ? 1 : 0;
	}
	CHECK(fresh == 0);
	// The Titan's wreck: the gunner is out.
	level.world->applyDamage(eu, 1e7f, -1);
	level.run(0.1f);
	level.world->playerInfo(gunner, info);
	CHECK(info.vehicle == 0);
}

// A Titan's gunner has no weapon in his hands: every seat of the Titan's has a
// camera of its own, so entering it puts the weapon away (0x0058cf00 counts
// the seat's cameras before 0x005cdd60 seats him). Both Titans, each of the six
// guns, for the gunner himself and as a joined client shows him; he has it
// again on the deck. (The two pod arrays have their own entries.)
TEST(Titan_GunnerHasNoWeaponInHand)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		TitanLevel level(gameDir, "Minsk", 48, true, mod);
		CHECK(level.loaded);
		if (!level.loaded) return;
		anim::AnimationSystems systems {[&](const std::string& path, std::vector<uint8_t>& data) { return level.files.readFile(path, data); }};
		anim::registerAnimationConsoleMethods(level.console, systems);
		std::string out;
		level.console.run("Objects/Soldiers/Common/Animations/ValueHolders.inc", {}, out);
		level.world->setAnimationSystems(&systems, [&](const std::string& path) {
			return systems.get(path, [&] { level.console.run(path, {}, out); });
		});
		for (int team = 1; team <= 2; ++team) {
			const uint32_t titan = level.world->titanOf(team);
			const auto seats = level.world->vehicleSeats(titan);
			CHECK(seats.size() == 8);
			const int gunner = level.world->addPlayer("Gunner", team, false);
			CHECK(level.world->spawnSoldier(gunner));
			game::GameWorld::PlayerInfo me;
			CHECK(level.world->playerInfo(gunner, me));
			CHECK(level.world->setSoldierPosition(me.soldier, level.titan(team)->position + physics::Vec3 {0, 11, -30}));
			physics::Vec3 entry;
			float radius = 0;
			int seat = -1;
			CHECK(level.world->titanGunEntry(gunner, entry, radius, seat));
			CHECK(level.world->setSoldierPosition(me.soldier, entry - physics::Vec3 {0, 1, 0}));
			level.run(0.1f);
			CHECK(level.world->playerInfo(gunner, me) && level.objects.find(me.weapon));
			CHECK(!level.objects.find(me.weapon)->hidden()); // on the deck
			const world::Object* soldier = level.objects.find(me.soldier);
			const std::string rifle = level.objects.find(me.weapon)->objectTemplate()->name();
			const uint32_t other = level.objects.create(soldier->objectTemplate(), soldier->position())->id();
			game::GameWorld::RemoteSoldierState foot;
			foot.weapon = rifle;
			level.world->animateRemoteSoldier(other, foot, 1 / 30.0f);
			CHECK(level.world->remoteSoldierWeapon(other) != 0);
			game::SoldierInput key;
			key.use = true;
			level.world->setInput(gunner, key);
			level.run(0.1f);
			int guns = 0, drawn = 0;
			for (int i = 0; i < static_cast<int>(seats.size()); ++i) {
				CHECK(!seats[static_cast<size_t>(i)].cameras.empty());
				if (seats[static_cast<size_t>(i)].name.rfind("titan_pod_array", 0) == 0) continue;
				++guns;
				key = {};
				key.switchSeat = i + 1;
				level.world->setInput(gunner, key);
				level.run(0.1f);
				level.world->setInput(gunner, {});
				level.run(0.1f);
				CHECK(level.world->playerInfo(gunner, me) && me.vehicle == titan && me.seat == i);
				drawn += !level.objects.find(me.soldier)->hidden();
				CHECK(level.objects.find(me.weapon)->hidden());
				level.world->animateRemoteSeated(other, titan, i, 0, 1 / 30.0f, false, rifle);
				CHECK(level.world->remoteSoldierWeapon(other) == 0);
			}
			std::fprintf(stderr, "  %s team %d: %d guns, the gunner is drawn in %d\n", mod, team, guns, drawn);
			CHECK(guns == 6 && drawn == 6);
			key = {};
			key.use = true;
			level.world->setInput(gunner, key);
			level.run(0.1f);
			level.world->setInput(gunner, {});
			level.run(0.5f);
			CHECK(level.world->playerInfo(gunner, me) && me.vehicle == 0);
			CHECK(!level.objects.find(me.weapon)->hidden());
			level.world->animateRemoteSoldier(other, foot, 1 / 30.0f);
			CHECK(level.world->remoteSoldierWeapon(other) != 0);
		}
	}
}

// The team forcefields (collisionGroups 0x100 the PAC Titan's own, 0x200
// the EU Titan's): an object passes its own team's and meets the other's,
// but the spawn room's field mesh carries no soldier LOD, so soldiers of
// both teams walk through it (a mesh without a soldier LOD stops no
// soldier) while rounds meet it (its projectile LOD); the Titan's object spawners
// (as_titan_ATSpawner / AGSpawner) and supply point are objects of their
// own carried with it.
TEST(Titan_ForcefieldsAndCarriedObjects)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Minsk", 48);
	if (!level.loaded) {
		return;
	}
	for (int team = 1; team <= 2; ++team) {
		const auto titan = *level.titan(team);
		const world::Object* object = level.objects.find(titan.object);
		const physics::Mat3 turn =
			physics::Mat3::fromYawPitchRoll({object->rotation().x, object->rotation().y, object->rotation().z});
		// The spawn room's field's place in the Titan (its template tree).
		std::vector<physics::Vec3> fields;
		std::function<void(const world::ObjectTemplate&, const physics::Mat3&, const physics::Vec3&, int)> walk =
			[&](const world::ObjectTemplate& t, const physics::Mat3& r, const physics::Vec3& at, int depth) {
				const auto groups = t.settings().find("collisionGroups");
				if (depth > 0 && groups != t.settings().end() && (std::atoi(groups->second.c_str()) & 0x300)
					&& t.name().find("spawnroom") != std::string::npos) {
					fields.push_back(at);
				}
				for (const world::ChildTemplate& child : t.children()) {
					if (const world::ObjectTemplate* c = level.templates.find(child.name); c && depth < 8) {
						walk(*c, physics::Mat3::fromYawPitchRoll({child.rotation.x, child.rotation.y, child.rotation.z}) * r,
							r.transform({child.position.x, child.position.y, child.position.z}) + at, depth + 1);
					}
				}
			};
		walk(*object->objectTemplate(), physics::Mat3 {}, {}, 0);
		CHECK(fields.size() == 1);
		int blocked = 0, walked = 0;
		for (const physics::Vec3& offset : fields) {
			const physics::Vec3 at = titan.position + turn.transform(offset);
			for (const physics::Vec3 axis : {physics::Vec3 {1, 0, 0}, physics::Vec3 {0, 0, 1}}) {
				for (const float up : {0.3f, 1.0f, 1.6f}) {
					const physics::Vec3 a = at + turn.transform(axis * 3.0f + physics::Vec3 {0, up, 0});
					const physics::Vec3 b = at + turn.transform(axis * -3.0f + physics::Vec3 {0, up, 0});
					blocked += level.world->lineOfSight(a, b) ? 0 : 1;
					walked += level.world->soldierPathClear(1, a, b) == level.world->soldierPathClear(2, a, b) ? 1 : 0;
				}
			}
		}
		std::fprintf(stderr, "  %s Titan's spawn room field: %d of 6 ways stop rounds, %d the same for both teams' soldiers\n",
			team == 1 ? "PAC" : "EU", blocked, walked);
		CHECK(blocked > 0 && walked == 6);
	}
	// The carried objects: two spawners and a supply point.
	const auto pac = *level.titan(1);
	std::vector<uint32_t> carried;
	for (const auto& object : level.objects.objects()) {
		const std::string& name = object->objectTemplate() ? object->objectTemplate()->name() : std::string();
		if (name == "as_titan_ATSpawner" || name == "as_titan_AGSpawner" || name == "as_titan_heliRepairRearm") {
			carried.push_back(object->id());
		}
	}
	std::fprintf(stderr, "  %zu objects carried by the PAC Titan\n", carried.size());
	CHECK(carried.size() == 3);
	std::vector<world::Vec3> before;
	for (const uint32_t id : carried) {
		before.push_back(level.objects.find(id)->position());
	}
	CHECK(level.world->moveTitan(1, 300, -200) == game::GameWorld::TitanMove::Accepted);
	level.run(20);
	const auto moved = *level.titan(1);
	const float dx = moved.position.x - pac.position.x, dz = moved.position.z - pac.position.z;
	CHECK(dx * dx + dz * dz > 4);
	for (size_t i = 0; i < carried.size(); ++i) {
		const world::Object* o = level.objects.find(carried[i]);
		CHECK(o && std::fabs(o->position().x - before[i].x - dx) < 0.01f && std::fabs(o->position().z - before[i].z - dz) < 0.01f);
	}
}

TEST(Titan_InteriorFieldCollisionUsesTeamAndRetailLod)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		TitanLevel level(gameDir, "Suez_Canal", 48, true, mod);
		CHECK(level.loaded);
		if (!level.loaded) continue;
		for (int team = 1; team <= 2; ++team) {
			const auto* titan = level.titan(team);
			CHECK(titan != nullptr);
			if (!titan) continue;
			const world::Object* root = level.objects.find(titan->object);
			const physics::Mat3 rootRotation = physics::Mat3::fromYawPitchRoll(
				{root->rotation().x, root->rotation().y, root->rotation().z});
			int fields = 0, verified = 0;
			struct Probe { uint32_t console; physics::Vec3 from, to; };
			std::vector<Probe> consoleProbes;
			const auto parts = level.world->titanParts(team);
			std::function<void(const world::ObjectTemplate&, const physics::Mat3&, const physics::Vec3&, int, uint32_t)> visit;
			visit = [&](const world::ObjectTemplate& t, const physics::Mat3& rotation, const physics::Vec3& position, int depth, uint32_t console) {
				if (depth > 8) return;
				for (const auto& part : parts) if (part.kind == game::GameWorld::TitanPartInfo::Console && part.name == t.name()) {
					console = part.id;
				}
				const auto groups = t.settings().find("collisionGroups");
				if (groups != t.settings().end() && (std::atoi(groups->second.c_str()) & 0x300)
					&& t.name().find("forcefield_corridor") != std::string::npos) {
					++fields;
					const std::string file = t.creationFile();
					const size_t slash = file.find_last_of("/\\");
					const auto* mesh = level.collisionTemplates.mesh(t.name(), level.files,
						slash == std::string::npos ? "" : file.substr(0, slash + 1));
					CHECK(mesh != nullptr);
					if (mesh) {
						const auto* sub = physics::collisionPart(*mesh, 0);
						const auto* lod = sub ? physics::collisionLodFor(*mesh, *sub, 2) : nullptr;
						CHECK(lod != nullptr);
						bool found = false;
						if (lod) for (const auto& face : lod->faces) {
							const auto& a = lod->vertices[face.vertices[0]];
							const auto& b = lod->vertices[face.vertices[1]];
							const auto& c = lod->vertices[face.vertices[2]];
							physics::Vec3 va {a[0], a[1], a[2]}, vb {b[0], b[1], b[2]}, vc {c[0], c[1], c[2]};
							physics::Vec3 normal = physics::cross(vc - vb, vb - va);
							const float len = std::sqrt(physics::lengthSquared(normal));
							if (len < 1e-5f) continue;
							normal = rootRotation.transform(rotation.transform(normal * (0.2f / len)));
							const physics::Vec3 center = titan->position + rootRotation.transform(position + rotation.transform((va + vb + vc) * (1.0f / 3)));
							const auto from = center - normal, to = center + normal;
							if (level.world->soldierPathClear(team, from, to)
								&& !level.world->soldierPathClear(3 - team, from, to)) {
								found = true;
								if (console) consoleProbes.push_back({console, from, to});
								break;
							}
						}
						if (found) ++verified;
					}
				}
				for (const auto& child : t.children()) if (const auto* c = level.templates.find(child.name)) {
					visit(*c, physics::Mat3::fromYawPitchRoll({child.rotation.x, child.rotation.y, child.rotation.z}) * rotation,
						position + rotation.transform({child.position.x, child.position.y, child.position.z}), depth + 1, console);
				}
			};
			visit(*root->objectTemplate(), {}, {}, 0, 0);
			std::fprintf(stderr, "  %s team %d corridor fields %d, team-filtered %d\n", mod, team, fields, verified);
			CHECK(fields > 0 && verified == fields);
			CHECK(!consoleProbes.empty());
			for (const auto& probe : consoleProbes) level.world->setHitPoints(probe.console, 0);
			level.run(0.2f);
			for (const auto& probe : consoleProbes) CHECK(level.world->soldierPathClear(3 - team, probe.from, probe.to));
		}
	}
}

// The Titan's outer shield (as_titan_forcefield / eu_forcefield) is death
// material 0x29a: an enemy soldier or gunship touching it while it stands
// dies; the Titan's own team passes it, and a wrecked shield is gone. (From
// the 8 Nov log: a pilot left a gunship that sat on the enemy shield and
// walked its dome.)
TEST(Titan_OuterShieldKillsEnemies)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		for (const int shieldDown : {0, 1}) {
			TitanLevel level(gameDir, "Suez_Canal", 48, true, mod);
			CHECK(level.loaded);
			if (!level.loaded) continue;
			const auto titan = *level.titan(1);
			const world::Object* object = level.objects.find(titan.object);
			const physics::Mat3 turn = physics::Mat3::fromYawPitchRoll({object->rotation().x, object->rotation().y, object->rotation().z});
			const auto local = [&](float y) { return titan.position + turn.transform({0, y, -30}); };
			float dome = -1; // the shield's top over the rear deck, from the enemy's mesh
			for (float y = 40; y > 0; y -= 0.25f) {
				if (!level.world->soldierPathClear(2, local(y + 0.25f), local(y))) { dome = y; break; }
			}
			CHECK(dome > 0);
			if (shieldDown) {
				level.world->setHitPoints(titan.object, 6e6f * 0.59f);
				level.run(0.5f);
			}
			int enemy = -1, own = -1;
			for (const int team : {2, 1}) {
				const int id = level.world->addPlayer("Walker", team, true);
				CHECK(level.world->spawnSoldier(id));
				game::GameWorld::PlayerInfo info;
				level.world->playerInfo(id, info);
				// Set down on the dome, a half metre over it; the own team's is 10 m aside.
				CHECK(level.world->setSoldierPosition(info.soldier, local(dome + 0.5f) + (team == 1 ? turn.transform({10, 0, 0}) : physics::Vec3 {})));
				(team == 2 ? enemy : own) = id;
			}
			// An enemy gunship set down on the dome (retail 0x005c72f0: 1e10 on
			// the death material, unscaled by the material table).
			const physics::Vec3 aside = titan.position + turn.transform({-14, dome + 2, -30});
			world::ObjectTemplate* gunship = level.templates.find("us_ag");
			CHECK(gunship != nullptr);
			world::Object* craft = gunship ? level.objects.create(gunship, {aside.x, aside.y, aside.z}, {0, 0, 0}) : nullptr;
			const uint32_t craftId = craft ? craft->id() : 0;
			if (craft) craft->setTeam(2);
			level.run(2);
			const float craftHp = level.world->hitPoints(craftId);
			std::fprintf(stderr, "  %s shield %s: enemy gunship hp %.0f\n", mod, shieldDown ? "down" : "up", craftHp);
			CHECK(shieldDown ? craftHp > 0 : craftHp < 0);
			game::GameWorld::PlayerInfo e, o;
			level.world->playerInfo(enemy, e);
			level.world->playerInfo(own, o);
			std::fprintf(stderr, "  %s shield %s: enemy soldier %s, own soldier %s\n", mod, shieldDown ? "down" : "up",
				e.alive ? "alive" : "dead", o.alive ? "alive" : "dead");
			CHECK(shieldDown ? e.alive : !e.alive);
			CHECK(o.alive);
		}
	}
}

// A walker's leg sphere reaches below its hull box. That additional
// contact must still honor the outer shield's team filtering.
TEST(Titan_WalkerLegsRespectOuterShieldTeam)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		for (int team : {1, 2}) {
			TitanLevel level(gameDir, "Suez_Canal", 48, true, mod);
			CHECK(level.loaded);
			if (!level.loaded) continue;
			const auto titan = *level.titan(1);
			const auto* ship = level.objects.find(titan.object);
			const auto turn = physics::Mat3::fromYawPitchRoll({ship->rotation().x, ship->rotation().y, ship->rotation().z});
			const auto local = [&](float y) { return titan.position + turn.transform({0, y, -30}); };
			float dome = -1;
			for (float y = 40; y > 0; y -= 0.25f) {
				if (!level.world->soldierPathClear(2, local(y + 0.25f), local(y))) { dome = y; break; }
			}
			CHECK(dome > 0);
			const auto at = local(dome + 3.2f);
			auto* t = level.templates.find("us_heavy_mech");
			CHECK(t);
			if (!t || dome <= 0) continue;
			auto* walker = level.objects.create(t, {at.x, at.y, at.z});
			walker->setTeam(team);
			const auto id = walker->id();
			level.run(0.3f);
			const float hp = level.world->hitPoints(id);
			std::fprintf(stderr, "  %s walker team %d shield health %.0f\n", mod, team, hp);
			CHECK(team == 1 ? hp > 0 : hp < 0);
		}
	}
}

// Bots aboard their Titan: while fewer than half its six guns are manned
// or claimed, a bot claims the nearest free one, walks to its console and
// takes it (the guns' AI templates are of equipment type Fixed, which the
// seat logic covers; the walk is the rewrite's, AIDLL has no Titan
// strategy); the rest make for the pod arrays.
// No AIDLL strategy sends a bot into a Titan: in retail mode the bots
// aboard crew none of its guns and go on to the pods; with
// enhanced.botTitan they man up to half of them (BotManager::update).
TEST(Titan_BotsManHalfTheGuns)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	for (const bool enhanced : {false, true}) {
		TitanLevel level(gameDir, "Minsk", 48);
		if (!level.loaded) {
			return;
		}
		game::BotSettings settings;
		settings.enhanced = &enhanced;
		settings.botTitan = &enhanced;
		game::BotManager bots(*level.world, settings);
		level.afterTick = [&] { bots.update(1 / 30.0f); };
		const auto pac = *level.titan(1);
		const world::Object* titan = level.objects.find(pac.object);
		const physics::Mat3 turn = physics::Mat3::fromYawPitchRoll({titan->rotation().x, titan->rotation().y, titan->rotation().z});
		std::vector<int> crew;
		for (int i = 0; i < 6; ++i) {
			const int id = level.world->addPlayer("Crew" + std::to_string(i), 1, true);
			CHECK(level.world->spawnSoldier(id));
			game::GameWorld::PlayerInfo info;
			level.world->playerInfo(id, info);
			// Over the Titan's spawn room deck (10.6 m up at 40 m aft, in its
			// frame): they come down on it, falling too little for their
			// parachutes (BotManager::handleWeapon's input 22).
			CHECK(level.world->setSoldierPosition(info.soldier, pac.position + turn.transform({static_cast<float>(i) - 3, 11.5f, -40})));
			crew.push_back(id);
		}
		level.run(40);
		int gunners = 0, aboard = 0;
		for (const int id : crew) {
			game::GameWorld::PlayerInfo info;
			level.world->playerInfo(id, info);
			gunners += info.vehicle == pac.object ? 1 : 0;
			physics::Vec3 entry;
			float radius = 0;
			aboard += info.alive && !info.vehicle && level.world->titanPodEntry(id, entry, radius) ? 1 : 0;
		}
		std::fprintf(stderr, "  enhanced %d, of 6 bots aboard: %d at the guns, %d on foot aboard\n", enhanced, gunners, aboard);
		CHECK(enhanced ? gunners >= 1 && gunners <= 3 : gunners == 0);
	}
}

// On Suez gpm_ti the generic SAI fallback also contains the two
// non-capturable Titan control points. An on-foot bot should be routed to a
// live silo instead of treating a Titan marker as a capture objective.
TEST(Titan_BotsChooseCapturableSilos)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Suez_Canal", 48);
	if (!level.loaded) {
		return;
	}
	for (const game::GameWorld::TitanInfo& titan : level.world->titans()) {
		CHECK(menu::titanHudHealth(titan) == 100);
	}
	std::vector<uint8_t> qtr, clb;
	CHECK(level.files.readFile("Levels/Suez_Canal/AIPathFinding/Infantry.qtr", qtr));
	CHECK(level.files.readFile("Levels/Suez_Canal/AIPathFinding/Infantry.clb", clb));
	const auto mesh = ai::parseNavMesh(qtr, clb);
	CHECK(mesh.has_value());
	if (!mesh) {
		return;
	}
	game::BotManager bots(*level.world, {});
	bots.setNavMesh(&*mesh);
	const int id = level.world->addPlayer("SiloBot", 2, true);
	CHECK(level.world->spawnSoldier(id));
	game::GameWorld::PlayerInfo self;
	CHECK(level.world->playerInfo(id, self) && self.alive && !self.vehicle);
	CHECK(level.world->setSoldierPosition(self.soldier,
		{357.9f, level.world->terrainHeight(357.9f, 49.4f) + 1.0f, 49.4f}));
	bots.update(1 / 30.0f);
	const std::vector<physics::Vec3> route = bots.route(id);
	CHECK(!route.empty());
	if (route.empty()) {
		return;
	}
	const physics::Vec3 target = route.back();
	bool siloTarget = false;
	for (const game::GameWorld::SiloInfo& silo : level.world->missileSilos()) {
		if (silo.team == 2) {
			continue;
		}
		for (const game::GameWorld::ControlPointInfo& point : level.world->controlPointList()) {
			const float dx = point.position.x - target.x, dz = point.position.z - target.z;
			if (point.id == silo.controlPoint && point.capturable && dx * dx + dz * dz <= point.radius * point.radius) {
				siloTarget = true;
			}
		}
	}
	CHECK(siloTarget);
}

// 0x004bbf60's tail / 0x006f2b00: a PAC soldier inside EU's Titan's
// coreroom (its type-5 hull) while the shield is up dies
// within 64 ticks with no attacker; an EU soldier there lives.
TEST(Titan_EnemyInsideTheHullDies)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Minsk", 48);
	CHECK(level.loaded);
	if (!level.loaded) {
		return;
	}
	const auto* titan = level.titan(2);
	CHECK(titan != nullptr);
	if (!titan) {
		return;
	}
	// The coreroom (eu_titan_coreroom at 0/-0.081/-53.40 in the Titan, its
	// hull 48 x 13 x 79 m from z -21 to 58): the middle of it.
	const world::Object* object = level.objects.find(titan->object);
	const physics::Mat3 turn =
		physics::Mat3::fromYawPitchRoll({object->rotation().x, object->rotation().y, object->rotation().z});
	const physics::Vec3 at = physics::Vec3 {object->position().x, object->position().y, object->position().z}
		+ turn.transform({0, -0.081f, -53.4f + 18});
	const int pac = level.world->addPlayer("Pac", 1, true);
	const int eu = level.world->addPlayer("Eu", 2, true);
	CHECK(level.world->spawnSoldier(pac) && level.world->spawnSoldier(eu));
	for (const int id : {pac, eu}) {
		game::GameWorld::PlayerInfo info;
		level.world->playerInfo(id, info);
		level.world->setSoldierPosition(info.soldier, {at.x, at.y, at.z});
	}
	for (int i = 0; i < 64; ++i) {
		level.world->tick(1 / 30.0f);
	}
	game::GameWorld::PlayerInfo a, b;
	level.world->playerInfo(pac, a);
	level.world->playerInfo(eu, b);
	std::fprintf(stderr, "  in EU's Titan: PAC %s, EU %s\n", a.alive ? "alive" : "dead", b.alive ? "alive" : "dead");
	CHECK(!a.alive && b.alive);
}

// python.onRepairEvent (0x004bc410 after the heal): a gun hub brought to
// its wreck raises TitanWeaponDestroyed (onDestroyEvent 50) and its seat
// stops working; repaired out of the wreck (canBeRepairedWhenWreck 1) it
// works again and raises TitanWeaponRepaired (51) once, with the Titan and
// the repairer; the next wreck and repair raise each again (the
// component's sent flags, +0x10 / +0x11). A console's wreck can't be
// repaired (canBeRepairedWhenWreck 0), so TitanPartRepaired never goes.
TEST(Titan_GunHubsRepairedOutOfTheWreck)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Minsk", 48);
	if (!level.loaded) {
		return;
	}
	const int engineer = level.world->addPlayer("Engineer", 2, true);
	const int enemy = level.world->addPlayer("Pac", 1, true);
	uint32_t gun = 0, console = 0;
	for (const auto& part : level.world->titanParts(2)) {
		if (!gun && part.kind == game::GameWorld::TitanPartInfo::Gun) {
			gun = part.id;
		}
		if (!console && part.kind == game::GameWorld::TitanPartInfo::Console) {
			console = part.id;
		}
	}
	CHECK(gun && console);
	if (!gun || !console) {
		return;
	}
	const auto repaired = [&] { return level.count("TitanWeaponRepaired"); };
	// Whole: nothing to repair.
	CHECK(!level.world->repair(gun, 10, engineer));
	level.world->applyDamage(gun, 1e6f, enemy);
	CHECK(level.world->hitPoints(gun) <= 0);
	CHECK(level.count("TitanWeaponDestroyed") == 1);
	// A little: still a wreck, no event.
	CHECK(level.world->repair(gun, 1, engineer));
	CHECK(repaired() == 0);
	int steps = 0;
	while (level.world->hitPoints(gun) <= 0 && steps++ < 1000) {
		level.world->repair(gun, 1, engineer);
	}
	CHECK(level.world->hitPoints(gun) > 0);
	CHECK(repaired() == 1);
	const auto it = std::find_if(level.events.rbegin(), level.events.rend(),
		[](const auto& e) { return e.first == "TitanWeaponRepaired"; });
	CHECK(it != level.events.rend() && it->second.size() == 2);
	if (it != level.events.rend() && it->second.size() == 2) {
		CHECK(static_cast<uint32_t>(it->second[0].i) == level.world->titanOf(2));
		CHECK(it->second[1].i == engineer);
	}
	// Up to full: no second event.
	while (level.world->repair(gun, 10, engineer)) {
	}
	CHECK(repaired() == 1);
	// Again: each once more.
	level.world->applyDamage(gun, 1e6f, enemy);
	CHECK(level.count("TitanWeaponDestroyed") == 2);
	steps = 0;
	while (level.world->hitPoints(gun) <= 0 && steps++ < 1000) {
		level.world->repair(gun, 5, engineer);
	}
	CHECK(repaired() == 2);
	// The console's wreck stays one.
	level.world->applyDamage(console, 1e6f, enemy);
	CHECK(level.world->hitPoints(console) <= 0);
	CHECK(!level.world->repair(console, 50, engineer));
	CHECK(level.count("TitanPartRepaired") == 0);
}

// The forcefield's Radio destroyedGameEvent 1 (eu_forcefield,
// as_titan_forcefield): its wreck (0x00654120's message 0x18, 0x0063c6a0)
// sends game event 1 to every spawner, which switches on the map's
// activateOnEvent 1 spawners (0x005ad470; Minsk's APC pods). The retail
// Titans start asleep (isSleeping, 0x005f6ba0).
TEST(Titan_ShieldDownSwitchesOnThePodSpawners)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Minsk", 48);
	if (!level.loaded) {
		return;
	}
	level.run(0.5f);
	const auto waiting = [&] {
		int on = 0, off = 0;
		for (const auto& spawner : level.world->spawners()) {
			if (spawner->settings().activateOnEvent == 1) {
				(spawner->active() ? on : off) += 1;
			}
		}
		return std::make_pair(on, off);
	};
	const auto before = waiting();
	std::fprintf(stderr, "  activateOnEvent 1 spawners: %d on, %d off\n", before.first, before.second);
	CHECK(before.first == 0 && before.second >= 5);
	for (int team = 1; team <= 2; ++team) {
		CHECK(level.titan(team) && level.world->bodyAsleep(level.titan(team)->object));
	}
	const auto* eu = level.titan(2);
	level.world->setHitPoints(eu->object, 6e6f * 0.59f);
	level.run(0.5f);
	const auto after = waiting();
	std::fprintf(stderr, "  after the EU shield: %d on, %d off\n", after.first, after.second);
	CHECK(after.first == before.second && after.second == 0);
}

// setIfTitanChangeToWeapon (pod_launcher_cq's "pod_launcher 250", the
// firearm's fire press 0x005c50e0): within 250 m of a Titan (across x and
// z) an APC's pod seat fires its pod_launcher (eu_pod, the Titan's
// boarding pod) instead; farther off its own pod_launcher_cq (eu_pod_cq).
TEST(Titan_PodSeatsChangeToTheTitanPodNearATitan)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Minsk", 48);
	if (!level.loaded || !level.templates.find("eu_apc_pods")) {
		return;
	}
	level.run(0.5f);
	const auto* eu = level.titan(2);
	CHECK(eu != nullptr);
	if (!eu) {
		return;
	}
	const physics::Vec3 titanAt = eu->position;
	const float along = std::sqrt(titanAt.x * titanAt.x + titanAt.z * titanAt.z);
	for (const float off : {150.0f, 450.0f}) {
		// Towards the map's middle from under the Titan.
		const float x = titanAt.x - titanAt.x / along * off, z = titanAt.z - titanAt.z / along * off;
		world::Object* apc =
			level.objects.create(level.templates.find("eu_apc_pods"), {x, level.world->terrainHeight(x, z) + 2.5f, z});
		apc->setTeam(2);
		level.run(2 / 30.0f);
		const int player = level.world->addPlayer(off < 250 ? "Near" : "Far", 2, false);
		level.world->setSpawnVehicle(player, apc->id());
		CHECK(level.world->spawnSoldier(player));
		// A pod seat (EU_APC_Podcannon1_pods..4).
		int podSeat = -1;
		const auto seats = level.world->vehicleSeats(apc->id());
		for (size_t i = 0; i < seats.size() && podSeat < 0; ++i) {
			std::string name = seats[i].name;
			std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			podSeat = name.find("podcannon") != std::string::npos ? static_cast<int>(i) : -1;
		}
		CHECK(podSeat > 0);
		game::SoldierInput input;
		input.switchSeat = podSeat + 1;
		level.world->setInput(player, input);
		level.run(1 / 30.0f);
		level.world->setInput(player, {});
		level.run(1 / 30.0f);
		game::GameWorld::PlayerInfo info;
		CHECK(level.world->playerInfo(player, info) && info.vehicle == apc->id() && info.seat == podSeat);
		CHECK(level.world->launchPod(player));
		std::string pod;
		for (const auto& p : level.world->pods()) {
			if (p.player == player) {
				const world::Object* o = level.objects.find(p.object);
				pod = o && o->objectTemplate() ? o->objectTemplate()->name() : "";
			}
		}
		std::fprintf(stderr, "  %.0f m from the Titan: %s\n", off, pod.c_str());
		CHECK(off < 250 ? pod == "eu_pod" : pod == "eu_pod_cq");
	}
}

// The APC's pod-range lights (CloseToObject1: HudElementsEUAPCDriver.con's
// pod_distance_long icons, POD_power_up / _down) follow the Titans' Radio
// closeToIndicationDist 250 (type 1, on the plane, 0x0059a6c0): a pod seat's
// rider gets 2/0x3e within 250 m of either team's Titan (only projectiles'
// teams are tested, 0x0059a8b0); his death 2/0x3f. Vanilla's Titans only.
TEST(Titan_ApcPodRangeIndicationNearEitherTitan)
{
	const char* dir = std::getenv("BF2142_GAME_DIR");
	if (!dir) return;
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		TitanLevel level(dir, "Suez_Canal", 48, true, mod);
		CHECK(level.loaded && level.titan(1) && level.titan(2) && level.templates.find("eu_apc_pods"));
		if (!level.loaded || !level.titan(1) || !level.titan(2) || !level.templates.find("eu_apc_pods")) return;
		level.run(0.5f);
		for (const int titanTeam : {1, 2}) {
			const physics::Vec3 titanAt = level.titan(titanTeam)->position;
			const physics::Vec3 other = level.titan(3 - titanTeam)->position;
			// 150 m from this Titan towards the other one.
			physics::Vec3 toward = other - titanAt;
			toward = toward * (1.0f / std::sqrt(toward.x * toward.x + toward.z * toward.z));
			const float x = titanAt.x + toward.x * 150, z = titanAt.z + toward.z * 150;
			world::Object* apc = level.objects.create(level.templates.find("eu_apc_pods"), {x, level.world->terrainHeight(x, z) + 2.5f, z});
			apc->setTeam(2);
			level.run(2 / 30.0f);
			const int player = level.world->addPlayer(titanTeam == 2 ? "Own" : "Enemy", 2, false);
			level.world->setSpawnVehicle(player, apc->id());
			CHECK(level.world->spawnSoldier(player));
			int podSeat = -1; // EU_APC_Podcannon1_pods (F3)
			const auto seats = level.world->vehicleSeats(apc->id());
			for (size_t i = 0; i < seats.size() && podSeat < 0; ++i) {
				std::string name = seats[i].name;
				std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				podSeat = name.find("podcannon") != std::string::npos ? static_cast<int>(i) : -1;
			}
			CHECK(podSeat > 0);
			game::SoldierInput input;
			input.switchSeat = podSeat + 1;
			level.world->setInput(player, input);
			level.run(1 / 30.0f);
			level.world->setInput(player, {});
			const auto events = [&](float seconds) {
				std::vector<game::GameWorld::CloseToEvent> all;
				for (float t = 0; t < seconds; t += 1 / 30.0f) {
					level.run(1 / 30.0f);
					for (const auto& e : level.world->takeCloseToEvents(player)) all.push_back(e);
				}
				return all;
			};
			auto near = events(0.5f);
			game::GameWorld::PlayerInfo info;
			CHECK(level.world->playerInfo(player, info) && info.vehicle == apc->id() && info.seat == podSeat);
			std::fprintf(stderr, "  %s, %s Titan 150 m: %zu events%s\n", mod, titanTeam == 2 ? "own" : "enemy", near.size(),
				near.empty() ? "" : near[0].enter ? " (in)" : " (out)");
			// Remaster's eu_ / as_titan_playtest have no Radio component
			// (only its _bots and _wake Titans keep the rows): no lights.
			const bool authored = std::string(mod) == "mods/bf2142";
			CHECK(authored ? near.size() == 1 && near[0].enter && near[0].type == 1 : near.empty());
			// The rider killed: the list cleared (0x0059a5f0, type -1).
			level.world->setHitPoints(info.soldier, 0);
			const auto out = events(0.5f);
			CHECK(authored ? out.size() == 1 && !out[0].enter : out.empty());
			level.objects.remove(apc->id());
		}
	}
}

// A real APC pod dropped onto the friendly Suez Titan's upper deck. The
// pod must eject on contact and disappear shortly afterwards, without waiting
// for world-space velocity to settle on the Titan.
TEST(Titan_ApcPodLandsAndDisappearsOnDeck)
{
	const char* dir = std::getenv("BF2142_GAME_DIR");
	if (!dir) return;
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		TitanLevel level(dir, "Suez_Canal", 48, true, mod);
		CHECK(level.loaded && level.titan(2) && level.templates.find("eu_apc_pods"));
		if (!level.loaded || !level.titan(2) || !level.templates.find("eu_apc_pods")) return;
		const auto titan = *level.titan(2);
		const world::Object* hull = level.objects.find(titan.object);
		const physics::Mat3 frame = physics::Mat3::fromYawPitchRoll({hull->rotation().x, hull->rotation().y, hull->rotation().z});
		const physics::Vec3 at = titan.position + frame.transform({0, 35, -20});
		world::Object* apc = level.objects.create(level.templates.find("eu_apc_pods"), {at.x, at.y, at.z});
		apc->setTeam(2);
		const uint32_t apcId = apc->id();
		level.run(1 / 30.0f);
		const int player = level.world->addPlayer("Pod rider", 2, false);
		level.world->setSpawnVehicle(player, apcId);
		CHECK(level.world->spawnSoldier(player));
		const auto seats = level.world->vehicleSeats(apcId);
		int seat = -1;
		for (size_t i = 0; i < seats.size(); ++i) {
			std::string name = seats[i].name;
			std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			if (name.find("podcannon") != std::string::npos) { seat = static_cast<int>(i); break; }
		}
		CHECK(seat > 0);
		game::SoldierInput input; input.switchSeat = seat + 1;
		level.world->setInput(player, input); level.run(1 / 30.0f);
		level.world->setInput(player, {}); level.run(1 / 30.0f);
		CHECK(level.world->launchPod(player));
		CHECK(!level.world->pods().empty());
		if (level.world->pods().empty()) return;
		const uint32_t pod = level.world->pods().back().object;
		CHECK(level.world->setBodyVelocity(pod, {0, -15, 0}));
		int ticks = 0;
		physics::Vec3 landed;
		// The map's list has the pod once, with its rider, all the way down (his icon stands for it).
		game::GameLogic logic;
		const host::LocalHudWorld hud(*level.world, logic);
		const auto listed = [&] {
			const auto list = hud.vehicleList();
			return std::count_if(list.begin(), list.end(), [pod](const auto& v) { return v.object == pod; });
		};
		while (ticks < 180 && level.world->ridingPod(player)) {
			for (const auto& p : level.world->pods()) if (p.object == pod) landed = p.position;
			CHECK(listed() == 1 && hud.vehicleOccupants(pod) == std::vector<int> {player});
			level.run(1 / 30.0f);
			++ticks;
		}
		// Put out (0x005cff20): hidden and out of the collision for its last 0.1 s.
		CHECK(level.objects.find(pod) && level.objects.find(pod)->hidden() && !level.world->setBodyVelocity(pod, {}));
		game::GameWorld::PlayerInfo info; level.world->playerInfo(player, info);
		std::fprintf(stderr, "  %s: rider left after %.2f s at y %.1f (pod %.1f, Titan %.1f)\n", mod, ticks / 30.0f, info.position.y,
			landed.y, titan.position.y);
		CHECK(!level.world->ridingPod(player) && info.alive && info.vehicle == 0);
		CHECK(info.position.y > titan.position.y + 3 && info.position.y < titan.position.y + 18);
		// Out where he sat (0x005cfd70 keeps his own place): his feet a metre
		// under the pod's origin, not half a metre over that.
		CHECK(std::fabs(info.position.y - (landed.y - 1)) < 0.5f);
		const size_t debrisBefore = level.world->effects().debris().size();
		level.run(0.3f);
		CHECK(level.objects.find(pod) == nullptr);
		// Deleted in a running round, its armour bursts into its wreck
		// (0x00655720: p_wreck_eu_pod's petals, top and base) where it was.
		int near = 0;
		for (const auto& piece : level.world->effects().debris()) {
			near += physics::lengthSquared(piece.position - landed) < 64 ? 1 : 0;
		}
		std::fprintf(stderr, "  %s: %d wreck pieces near the pod (%zu before)\n", mod, near, debrisBefore);
		CHECK(near >= 6);
	}
}

namespace {
// A Remaster soldier with the Madlock MGL in hand on Suez_Canal.
struct MadlockShooter {
	TitanLevel level;
	int id = -1;

	MadlockShooter(const char* gameDir, int team)
		: level(gameDir, "Suez_Canal", 48, true, "mods/Project_Remaster_v17_Final", true)
	{
		game::GameWorld& w = *level.world;
		id = w.joinPlayer(team);
		w.setKit(id, "EU_Anti-Vehicle", "us_light_soldier");
		w.setUnlocks(id, {"UnlockEU_Anti-VehiclePlayer1"});
		w.setSpawnTitan(id, level.titan(team)->object);
		CHECK(w.spawnSoldier(id));
		game::SoldierInput in;
		in.selectItem = 3;
		w.setInput(id, in);
		level.run(0.1f);
		w.setInput(id, {});
		level.run(3);
	}
	void place(const physics::Vec3& feet, float yaw)
	{
		game::GameWorld::PlayerInfo me;
		level.world->playerInfo(id, me);
		level.world->setSoldierPosition(me.soldier, feet);
		for (int i = 0; i < 45; ++i) {
			level.world->playerInfo(id, me);
			game::SoldierInput in;
			in.turn = std::clamp(std::remainder(yaw - me.yaw, 360.0f), -30.0f, 30.0f);
			level.world->setInput(id, in);
			level.run(1 / 30.0f);
		}
	}
	// How long the MGL round in the air lives, in seconds.
	float life()
	{
		const auto flying = [&] {
			const auto& all = level.world->projectiles();
			return std::any_of(all.begin(), all.end(), [](const game::Projectile& p) { return p.alive && p.settings && p.settings->name == "magnetic_ammo"; });
		};
		CHECK(flying());
		int ticks = 0;
		while (ticks < 200 && flying()) {
			level.run(1 / 30.0f);
			++ticks;
		}
		return ticks / 30.0f;
	}
	float fire(float pitch)
	{
		game::SoldierInput in;
		in.aimPitch = pitch;
		in.fire = true;
		level.world->setInput(id, in);
		level.run(1 / 30.0f);
		level.world->setInput(id, {});
		return life();
	}
};
} // namespace

// The Madlock MGL's rounds (magnetic_ammo: radiusDetonateWithAirVehicles
// 0.25, which 1.51 reads as off) fired over a Titan's own deck went off at
// the radius trigger's first poll, some 10 m out: the Titan counted as a
// vehicle on the ground. They fly their 5 s timeToLive.
TEST(Titan_RemasterMadlockFliesOverTheDeck)
{
	REMASTER_ONLY();
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	for (const int team : {1, 2}) {
		MadlockShooter shooter(gameDir, team);
		for (const bool moving : {false, true}) {
			if (moving) {
				const auto at = shooter.level.titan(team)->position;
				CHECK(shooter.level.world->moveTitan(team, at.x * 0.2f, at.z) == game::GameWorld::TitanMove::Accepted);
				shooter.level.run(12);
			}
			const auto titan = *shooter.level.titan(team);
			CHECK((std::sqrt(physics::lengthSquared(titan.velocity)) > 0.5f) == moving);
			const auto turn = shooter.level.objects.find(titan.object)->rotation();
			const physics::Vec3 foredeck {0, team == 2 ? 8.7f : 10.6f, -5};
			shooter.place(titan.position + physics::Mat3::fromYawPitchRoll({turn.x, turn.y, turn.z}).transform(foredeck), turn.x + 180);
			const float lived = shooter.fire(0);
			std::fprintf(stderr, "  MGL over Titan %d, %s: %.2f s\n", team, moving ? "moving" : "still", lived);
			CHECK(lived > 4.9f && lived < 5.2f);
		}
	}
}

// The same rounds still take a vehicle on the ground. A walker on terrain
// counts as airborne: its feet have no vehicle LOD to meet the ground with
// (0x006ba2e0) and the legs' own ground pass (0x006cf5c0) doesn't clear the
// root's +0x249.
TEST(Titan_RemasterMadlockTakesGroundedVehicles)
{
	REMASTER_ONLY();
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	MadlockShooter shooter(gameDir, 2);
	TitanLevel& level = shooter.level;
	const auto on = [&](float x, float z) { return physics::Vec3 {x, level.heightmaps.primary()->heightAt(x, z), z}; };
	const auto park = [&](const char* kind) {
		const physics::Vec3 at = on(60, -128);
		const world::Object* vehicle = level.objects.create(level.templates.find(kind), {at.x, at.y + 1.5f, at.z});
		level.run(5);
		return vehicle;
	};
	const uint32_t tank = park("eu_tank")->id();
	shooter.place(on(60, -150), 0);
	const float shot = shooter.fire(4);
	std::fprintf(stderr, "  MGL at a parked tank: %.2f s\n", shot);
	CHECK(shot > 0.3f && shot < 1.5f); // past the first poll in the open, gone by the tank
	level.objects.remove(tank);
	for (const auto& [kind, taken] : {std::pair {"as_tank", true}, {"eu_apc", true}, {"eu_fav", true}, {"us_heavy_mech", false}, {"as_heavy_mech", false}}) {
		const world::Object* vehicle = park(kind);
		physics::Vec3 low, high;
		CHECK(level.world->objectBox(vehicle->id(), low, high));
		const auto& at = vehicle->position();
		CHECK(level.world->launchProjectile("magnetic_ammo", {at.x, at.y + high.y - 0.1f, at.z}, {0, 0.1f, 0}));
		const float lived = shooter.life();
		std::fprintf(stderr, "  MGL set on a parked %s: %.2f s\n", kind, lived);
		CHECK(taken ? lived < 0.5f : lived > 4.9f);
		level.objects.remove(vehicle->id());
		level.run(0.2f);
	}
}

// A parachute opened inside a Titan (its hangar, 14 m over the deck) comes
// down on the deck: the parachute (otherCollisionLod 2) meets each of the
// Titan's parts at its soldier LOD (Titan::VehiclePart::lod), as the mobile
// mesh physics meets any mesh at the LOD the mover asks for (0x006bb050),
// lands on it (0x005cf750) and puts its rider out there, alive.
TEST(Titan_ParachuteComesDownOnTheDecks)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Minsk", 48);
	if (!level.loaded) {
		return;
	}
	const auto pac = *level.titan(1);
	const world::Object* object = level.objects.find(pac.object);
	const physics::Mat3 turn = physics::Mat3::fromYawPitchRoll({object->rotation().x, object->rotation().y, object->rotation().z});
	const int id = level.world->addPlayer("Jumper", 1, true);
	CHECK(level.world->spawnSoldier(id));
	game::GameWorld::PlayerInfo info;
	level.world->playerInfo(id, info);
	level.world->setSoldierPosition(info.soldier, pac.position + turn.transform({0, 14, 15}));
	game::SoldierInput nine;
	nine.selectItem = 9; // held (0x004bba40): it opens once the fire test passes
	bool opened = false;
	int openTicks = 0;
	float lowest = 1e9f;
	for (int i = 0; i < 30 * 4; ++i) {
		level.world->setInput(id, nine);
		level.world->tick(1 / 30.0f);
		opened = opened || !level.world->parachutes().empty();
		if (opened && ++openTicks == 3) {
			// Opening stops the soldier dead; he does not carry his fall into the canopy.
			level.world->playerInfo(id, info);
			CHECK(info.velocity.y > -3);
		}
		for (const auto& chute : level.world->parachutes()) {
			if (const world::Object* o = level.objects.find(chute.object)) {
				const physics::Vec3 at {o->position().x, o->position().y, o->position().z};
				lowest = std::min(lowest, turn.untransform(at - pac.position).y);
			}
		}
	}
	level.world->playerInfo(id, info);
	const float feet = turn.untransform(info.position - pac.position).y;
	std::fprintf(stderr, "  parachute down to %.1f, the soldier at %.1f over the Titan's origin\n", lowest, feet);
	CHECK(opened);
	CHECK(lowest > -1 && lowest < 5); // on the deck (-2.3), not through it
	CHECK(level.world->parachutes().empty() && !info.vehicle && info.alive);
	CHECK(feet > -3 && feet < -1.5f);
}

// A parachute landed on the enemy Titan's deck (its shield down) leaves the
// collision as it puts its rider out (0x005cff20: updateFlags(0, 0x102),
// 0x006f68f0 clearing 0x100 takes it out of the ResponsePhysicsManager,
// slot 0x18), so the collapsing canopy, still there for 0.1 s, can't strike
// the soldier who just stepped out of it.
TEST(Titan_LandedParachuteLeavesItsRiderAlone)
{
	const char* dir = std::getenv("BF2142_GAME_DIR");
	if (!dir) return;
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		TitanLevel level(dir, "Suez_Canal", 48, true, mod);
		CHECK(level.loaded && level.titan(1));
		if (!level.loaded || !level.titan(1)) return;
		const auto pac = *level.titan(1);
		level.world->setHitPoints(pac.object, pac.hitPoints * 0.5f);
		level.run(1);
		const world::Object* hull = level.objects.find(pac.object);
		const physics::Mat3 frame = physics::Mat3::fromYawPitchRoll({hull->rotation().x, hull->rotation().y, hull->rotation().z});
		const int id = level.world->addPlayer("Jumper", 2, false);
		CHECK(level.world->spawnSoldier(id));
		game::GameWorld::PlayerInfo info;
		level.world->playerInfo(id, info);
		level.world->setSoldierPosition(info.soldier, pac.position + frame.transform({0, 45, -40}));
		game::SoldierInput nine;
		nine.selectItem = 9;
		uint32_t chute = 0;
		bool bodyless = false, out = false;
		for (int i = 0; i < 30 * 12 && !out; ++i) {
			level.world->setInput(id, nine);
			level.run(1 / 30.0f);
			level.world->playerInfo(id, info);
			if (!chute && !level.world->parachutes().empty()) chute = level.world->parachutes().back().object;
			if (chute && info.vehicle != chute) {
				out = true;
				// Put out: the canopy is still an object for 0.1 s, but no body.
				bodyless = level.objects.find(chute) && !level.world->setBodyVelocity(chute, {});
			}
		}
		level.run(1);
		level.world->playerInfo(id, info);
		std::fprintf(stderr, "  %s: chute %u, rider out %d at %.1f over the Titan, hit points %.0f, canopy bodyless %d\n", mod, chute, out,
			frame.untransform(info.position - pac.position).y, info.alive ? level.world->hitPoints(info.soldier) : 0.0f, bodyless);
		CHECK(chute != 0 && out && info.alive && info.vehicle == 0);
		CHECK(bodyless);
		CHECK(level.world->hitPoints(info.soldier) == 100);
	}
}

// A bot falling (AIDLL 0x10099b70: its node's velocity at most -1 m/s)
// holds input 22, so the parachute opens as soon as its fire test passes
// (2 m clear below, 10 m/s down): off the Titan's side, 170 m over the
// ground, it rides the parachute down and lands alive.
TEST(Titan_FallingBotOpensItsParachute)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Minsk", 48);
	if (!level.loaded) {
		return;
	}
	game::BotSettings settings;
	game::BotManager bots(*level.world, settings);
	level.afterTick = [&] { bots.update(1 / 30.0f); };
	const auto pac = *level.titan(1);
	const world::Object* titan = level.objects.find(pac.object);
	const physics::Mat3 turn = physics::Mat3::fromYawPitchRoll({titan->rotation().x, titan->rotation().y, titan->rotation().z});
	const int id = level.world->addPlayer("Faller", 1, true);
	CHECK(level.world->spawnSoldier(id));
	game::GameWorld::PlayerInfo info;
	level.world->playerInfo(id, info);
	CHECK(level.world->setSoldierPosition(info.soldier, pac.position + turn.transform({60, 9.5f, -3})));
	bool rode = false;
	for (int s = 0; s < 40 && !(rode && info.alive && !info.vehicle && std::fabs(info.velocity.y) < 1); ++s) {
		level.run(1);
		level.world->playerInfo(id, info);
		for (const auto& chute : level.world->parachutes()) {
			rode = rode || chute.player == id;
		}
	}
	std::fprintf(stderr, "  the bot rode a parachute: %d, %.1f m over the Titan at the end, alive %d\n", rode, info.position.y - pac.position.y, info.alive);
	CHECK(rode && info.alive && !info.vehicle);
	CHECK(info.position.y < pac.position.y - 100); // on the ground
}

// The gunship a Titan's AGSpawner holds (holdObject) is a stopped node, not a
// heavy moving object: a soldier running into it is neither squashed nor run
// over (1000 damage, no attacker: "is no more").
// The retail rule (0x005a4690 -> 0x005a43c0) runs over a soldier whose
// contact with the held gunship tops 10 m/s. The runners that stay pile up
// at it, and a sprinter pressed into the pile had his speed run away (the
// pile's zero-velocity soldier contacts pull the mean contact velocity his
// grip compares with towards 0) with the deck's grip, 3.05: 10-12 m/s at
// the gunship, 20 m/s into the hull, dead. A soldier contact sets the grip
// to 0x2f's against 0x2f (1) as retail's does (0x006c2620), and no run is
// fatal with either rule. enhanced.softLanding (the soldier the faster: the
// ground's rule) keeps them all alive as well.
static void heldGunshipRunners(bool softLanding)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Suez_Canal", 48);
	if (!level.loaded) {
		return;
	}
	const bool on = true;
	level.world->setSoftLanding(&softLanding, &on);
	const int team = 2; // the human player's side in the reported session (--play 2)
	const auto titan = *level.titan(team);
	CHECK(level.world->moveTitan(team, 300, -200) == game::GameWorld::TitanMove::Accepted);
	level.run(5);
	uint32_t ag = 0;
	for (const auto& object : level.objects.objects()) {
		const std::string& name = object->objectTemplate() ? object->objectTemplate()->name() : std::string();
		if (name.size() == 5 && name.substr(2) == "_ag") {
			ag = object->id();
		}
	}
	CHECK(ag != 0);
	if (!ag) {
		return;
	}
	int deaths = 0, tries = 0;
	// Soldiers running at the held gunship from the -z side (yaw 0 faces +z).
	for (float dx = -6; dx <= 6; dx += 1.0f) {
		for (const bool sprint : {false, true}) {
			const int runner = level.world->addPlayer("Runner", titan.team, false);
			level.world->setSpawnTitan(runner, titan.object);
			if (!level.world->spawnSoldier(runner)) {
				continue;
			}
			game::GameWorld::PlayerInfo info;
			level.world->playerInfo(runner, info);
			const world::Vec3 at = level.objects.find(ag)->position();
			level.world->setSoldierPosition(info.soldier, {at.x + dx, 159.95f, at.z - 10});
			level.run(0.5f); // settles on the deck
			game::SoldierInput run;
			run.throttle = 1;
			run.sprint = sprint;
			level.world->setInput(runner, run);
			++tries;
			level.run(4);
			level.world->setInput(runner, {});
			level.world->playerInfo(runner, info);
			if (!info.alive) {
				++deaths;
				std::fprintf(stderr, "  died running at x offset %.1f%s\n", dx, sprint ? " sprinting" : "");
			}
		}
	}
	std::fprintf(stderr, "  %s: %d of %d died\n", softLanding ? "softLanding" : "retail rule", deaths, tries);
	CHECK(deaths == 0);
}

TEST(Titan_HeldGunshipDoesNotCrushSoldiers_RetailRule)
{
	heldGunshipRunners(false);
}

TEST(Titan_HeldGunshipDoesNotCrushSoldiers_SoftLanding)
{
	heldGunshipRunners(true);
}

// A pilot in the held gunship of a moving Titan's AGSpawner starts the
// engine: the hold lets go at 0.1 rpm.
static void heldGunshipReleasesIntact(const char* mod)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Suez_Canal", 48, true, mod);
	if (!level.loaded) {
		return;
	}
	const int team = 2;
	const auto titan = *level.titan(team);
	CHECK(level.world->moveTitan(team, 300, -200) == game::GameWorld::TitanMove::Accepted);
	level.run(5);
	uint32_t ag = 0;
	for (const auto& object : level.objects.objects()) {
		const std::string& name = object->objectTemplate() ? object->objectTemplate()->name() : std::string();
		if (name.size() == 5 && name.substr(2) == "_ag") {
			ag = object->id();
		}
	}
	CHECK(ag != 0);
	if (!ag) {
		return;
	}
	const int pilot = level.world->addPlayer("Pilot", titan.team, false);
	level.world->setSpawnTitan(pilot, titan.object);
	CHECK(level.world->spawnSoldier(pilot));
	game::GameWorld::PlayerInfo info;
	level.world->playerInfo(pilot, info);
	const world::Vec3 at = level.objects.find(ag)->position();
	level.world->setSoldierPosition(info.soldier, {at.x, at.y, at.z - 4});
	level.run(0.5f);
	game::SoldierInput use;
	use.use = true;
	level.world->setInput(pilot, use);
	level.run(0.1f);
	level.world->setInput(pilot, {});
	level.run(0.5f);
	level.world->playerInfo(pilot, info);
	CHECK(info.vehicle == ag);
	const auto holding = [&] {
		for (const auto& s : level.world->spawners()) {
			if (s->lastSpawned() == ag) {
				return s->holding();
			}
		}
		return false;
	};
	CHECK(holding());
	const float y0 = level.objects.find(ag)->position().y;
	// The engine starts with the pilot aboard: the rotor reaches 0.1 rpm in
	// under a second and the hold lets go, the gunship at rest on the Titan
	// (its wheels' springs not kicking it off the deck).
	level.run(1);
	CHECK(!holding());
	CHECK(level.world->hitPoints(ag) > 900);
	// Full throttle: it lifts off the moving Titan.
	game::SoldierInput fly;
	fly.throttle = 1;
	level.world->setInput(pilot, fly);
	level.run(5);
	level.world->playerInfo(pilot, info);
	const float y1 = level.objects.find(ag)->position().y;
	std::fprintf(stderr, "  y %.2f (held at %.2f), pilot alive %d in vehicle %d, hp %.0f, rpm %.2f\n", y1, y0, info.alive,
		info.vehicle == ag, level.world->hitPoints(ag), level.world->vehicle(ag)->rpm());
	CHECK(info.alive && info.vehicle == ag);
	CHECK(level.world->hitPoints(ag) > 900);
	CHECK(y1 > y0 + 3);
}

TEST(Titan_HeldGunshipReleasesIntact)
{
	heldGunshipReleasesIntact(nullptr);
}

TEST(Titan_HeldGunshipReleasesIntactRemaster)
{
	REMASTER_ONLY();
	heldGunshipReleasesIntact("mods/Project_Remaster_v17_Final");
}

// The hold and the letting go keep the Springs' state (0x006caef0): the compression (+0x26c) the deck gave
// the wheels and the spent first step (+0x284) stay, and gravity waits in the acceleration (0x006c614b).
// Every aircraft the two Titans' spawners hold, let go by its pilot's engine, then destroyed and the next one.
static void heldWheelsKeepTheirCompression(bool moving)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Suez_Canal", 48, false);
	if (!level.loaded) {
		return;
	}
	struct Craft {
		std::string name;
		std::vector<float> deck;                                     // each wheel's compression at the first contact
		int ticks = 0, held = 0, out = 0, fresh = 0, lost = 0;       // lost: held ticks on which a wheel's state changed
		bool kept = false, firstStepKept = false, touched = false;   // at the first step let go, and the contact after it
		float up = 0, hp = 0, hpLow = 0, deckSpeed = 0;
	};
	std::map<uint32_t, Craft> crafts;
	level.afterTick = [&] {
		for (const auto& spawner : level.world->spawners()) {
			const uint32_t id = spawner->lastSpawned();
			const world::Object* object = level.objects.find(id);
			const game::Vehicle* vehicle = object ? level.world->vehicle(id) : nullptr;
			if (!spawner->settings().holdObject || !vehicle || object->destroyed()) {
				continue;
			}
			Craft& c = crafts[id];
			const auto& wheels = vehicle->wheels();
			const auto all = [&](const auto& test) {
				for (size_t i = 0; i < wheels.size(); ++i) {
					if (!test(wheels[i], c.deck.empty() ? 0.0f : c.deck[i])) {
						return false;
					}
				}
				return true;
			};
			if (c.ticks++ == 0) {
				c.name = object->objectTemplate()->name();
				c.hp = c.hpLow = level.world->hitPoints(id);
				c.fresh = !wheels.empty() && all([](const auto& w, float) { return w.compression == 0 && w.firstStep; });
				continue;
			}
			const bool same = all([](const auto& w, float deck) { return w.compression == deck; });
			const bool spent = all([](const auto& w, float deck) { return deck == 0 || !w.firstStep; });
			if (spawner->holding()) {
				if (!c.deck.empty()) {
					++c.held;
					c.lost += !same || !spent;
				} else if (std::any_of(wheels.begin(), wheels.end(), [](const auto& w) { return w.contact; })) {
					for (const auto& w : wheels) {
						c.deck.push_back(w.compression);
					}
				}
				continue;
			}
			physics::Vec3 position, velocity;
			level.world->bodyMotion(id, position, velocity);
			if (++c.out == 1) {
				c.kept = !c.deck.empty() && same;
				c.firstStepKept = !c.deck.empty() && spent;
				c.deckSpeed = std::hypot(velocity.x, velocity.z);
			} else if (c.out == 2) {
				c.touched = !c.deck.empty()
					&& all([](const auto& w, float deck) { return w.contact == (deck > 0) && std::fabs(w.compression - deck) < 0.01f; });
			}
			if (c.out <= 60) {
				c.up = std::max(c.up, velocity.y);
				c.hpLow = std::min(c.hpLow, level.world->hitPoints(id));
			}
		}
	};
	level.world->startRound();
	level.run(0.5f);
	if (moving) {
		CHECK(level.world->moveTitan(1, -300, 200) == game::GameWorld::TitanMove::Accepted);
		CHECK(level.world->moveTitan(2, 300, -200) == game::GameWorld::TitanMove::Accepted);
	}
	std::set<uint32_t> before;
	for (int round = 1; round <= 2; ++round) {
		std::vector<std::pair<uint32_t, int>> held; // the object and its Titan's team
		level.runUntil(200, [&] {
			held.clear();
			for (const auto& s : level.world->spawners()) {
				const world::Object* o = level.objects.find(s->lastSpawned());
				if (o && s->holding() && !before.count(o->id()) && crafts.count(o->id())) {
					const auto away = [&](int team) {
						const auto t = level.titan(team)->position;
						return std::hypot(o->position().x - t.x, o->position().z - t.z);
					};
					held.push_back({o->id(), away(1) < away(2) ? 1 : 2});
				}
			}
			return held.size() == 4;
		});
		CHECK(held.size() == 4); // a gunship and a transport on each Titan
		level.run(3);
		for (const auto& [id, team] : held) {
			before.insert(id);
			const int pilot = level.world->addPlayer("Pilot", team, false);
			level.world->setSpawnTitan(pilot, level.titan(team)->object);
			CHECK(level.world->spawnSoldier(pilot));
			game::GameWorld::PlayerInfo info;
			game::SoldierInput use;
			use.use = true;
			for (int k = 0; k < 64 && info.vehicle != id; ++k) {
				const world::Vec3 at = level.objects.find(id)->position();
				level.world->playerInfo(pilot, info);
				level.world->setSoldierPosition(info.soldier,
					{at.x + (k / 8) * std::sin(k * 0.785f), at.y - 1, at.z + (k / 8) * std::cos(k * 0.785f)});
				level.world->setInput(pilot, use);
				level.run(1 / 30.0f);
				level.world->setInput(pilot, {});
				level.run(1 / 30.0f);
				level.world->playerInfo(pilot, info);
			}
			CHECK(info.vehicle == id);
		}
		level.runUntil(10, [&] {
			return std::all_of(held.begin(), held.end(), [&](const auto& h) { return crafts[h.first].out >= 60; });
		}, 1 / 30.0f);
		for (const auto& [id, team] : held) {
			const Craft& c = crafts[id];
			std::fprintf(stderr,
				"  round %d team %d %s: deck %.2f m/s, compression %.4f, held %d ticks, changed on %d, let go: kept %d, first step kept %d, "
				"touched %d, up %.3f m/s, hp %.0f of %.0f\n",
				round, team, c.name.c_str(), c.deckSpeed, c.deck.empty() ? 0 : *std::max_element(c.deck.begin(), c.deck.end()), c.held, c.lost,
				c.kept, c.firstStepKept, c.touched, c.up, c.hpLow, c.hp);
			CHECK(c.fresh); // a new node each time: nothing of the one before it
			CHECK(c.held > 60 && c.lost == 0);
			CHECK(c.kept && c.firstStepKept && c.touched);
			CHECK(c.out >= 60 && c.up < 0.4f); // without gravity waiting they hop at 0.75 to 1.02
			CHECK(c.hpLow == c.hp);
			CHECK((c.deckSpeed > 0.3f) == moving);
			level.world->applyDamage(id, 1e6f);
		}
	}
}

TEST(Titan_HeldWheelsKeepTheirCompression_Standing)
{
	heldWheelsKeepTheirCompression(false);
}

TEST(Titan_HeldWheelsKeepTheirCompression_Moving)
{
	heldWheelsKeepTheirCompression(true);
}

// A walker crossing a Suez canal bridge. The legs' contacts with the deck are
// the legs' own record, solved without friction like the ground's (0x006ce740;
// the response's generic slot 0x2c is a bare return): through the generic
// friction a walker falling gravityModifier 4 onto the deck had 0.8 of its
// approach braked off its forward speed each tick (7.4 m/s to 1.5) and
// jittered, taking the bridge at a crawl. And the feet's probes (0x00650e90)
// meet the objects' meshes after the heightmap: over a deck both feet were
// "off the ground" and the walker was pushed sideways by 30 until it fell in.
struct BridgeCrossing {
	float x, z, yaw, deckY;
	float from = 55, to = 40; // metres before the middle to start at, after it to reach
	float lateral = 0;        // metres to the right of the bridge's axis (the lane)
};

static void walkerCrossesBridge(const char* mod, const char* tmpl, const BridgeCrossing& bridge, bool sprint, bool steering = false, bool survey = false, bool crowded = false, bool requireSmooth = false)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Suez_Canal", 48, true, mod, true);
	if (!level.loaded || !level.templates.find(tmpl)) {
		return;
	}
	const float rad = bridge.yaw * 3.14159265f / 180;
	const float dx = std::sin(rad), dz = std::cos(rad);
	const float from = bridge.from; // the approach road, short of the bridge
	const float x = bridge.x - dx * from, z = bridge.z - dz * from;
	world::Object* walker = level.objects.create(level.templates.find(tmpl), {x, level.world->terrainHeight(x, z) + 6, z}, {bridge.yaw, 0, 0});
	walker->setTeam(2);
	if (crowded) {
		// An occupied-looking obstruction in the lane: this tests collision
		// response, not the bot path planner or the screenshot's exact state.
		world::Object* blocker = level.objects.create(level.templates.find("us_heavy_mech"),
			{bridge.x, bridge.deckY + 4, bridge.z}, {bridge.yaw, 0, 0});
		blocker->setTeam(2);
	}
	level.run(2);
	const int player = level.world->addPlayer("Walker", 2, false);
	CHECK(level.world->spawnSoldier(player));
	game::GameWorld::PlayerInfo info;
	level.world->playerInfo(player, info);
	const world::Vec3 at = walker->position();
	level.world->setSoldierPosition(info.soldier, {at.x + dx * 1.5f, level.world->terrainHeight(at.x, at.z), at.z + dz * 1.5f});
	level.run(0.5f);
	game::SoldierInput use;
	use.use = true;
	level.world->setInput(player, use);
	level.run(0.2f);
	level.world->setInput(player, {});
	level.run(0.5f);
	level.world->playerInfo(player, info);
	CHECK(info.vehicle == walker->id());
	game::SoldierInput drive;
	drive.throttle = 1;
	drive.sprint = sprint;
	float lowestOnDeck = 1e9f, highestOnDeck = -1e9f, maxTickRise = 0, maxTickFall = 0, along = -from;
	float previousY = walker->position().y, riseAt = 0, fallAt = 0;
	float maxYawDelta = 0;
	const float initialYaw = walker->rotation().x;
	int samples = 0;
	const float hp = level.world->hitPoints(walker->id());
	for (int i = 0; i < static_cast<int>(30 * (from + bridge.to) / 5) && along < bridge.to; ++i) {
		// Small alternating steering pulses exercise seams without a long
		// open-loop turn carrying the vehicle into a railing.
		drive.strafe = steering ? ((i / 6) % 2 == 0 ? 0.2f : -0.2f) : 0;
		level.world->setInput(player, drive);
		level.world->tick(1 / 30.0f);
		const world::Vec3 p = walker->position();
		along = (p.x - bridge.x) * dx + (p.z - bridge.z) * dz;
		if (std::getenv("BF2142_BRIDGE_TRACE") && mod && bridge.x == 65 && !sprint && !steering && !crowded && std::fabs(along) < 5) {
			float vy = 0;
			for (const auto& v : level.world->vehicleList()) if (v.object == walker->id()) vy = v.velocity.y;
			std::fprintf(stderr, "  BRIDGETICK tick=%d along=%.3f y=%.4f dy=%+.4f vy=%+.4f hp=%.1f\n",
				i, along, p.y, p.y - previousY, vy, level.world->hitPoints(walker->id()));

		}
		if (std::fabs(along) < 15 || (bridge.from > 100 && !requireSmooth)) {
			lowestOnDeck = std::min(lowestOnDeck, p.y);
			highestOnDeck = std::max(highestOnDeck, p.y);
			if (p.y - previousY > maxTickRise) { maxTickRise = p.y - previousY; riseAt = along; }
			if (previousY - p.y > maxTickFall) { maxTickFall = previousY - p.y; fallAt = along; }
			maxYawDelta = std::max(maxYawDelta, std::fabs(std::remainder(walker->rotation().x - initialYaw, 360.0f)));
			++samples;
		}
		previousY = p.y;
	}
	std::fprintf(stderr, "  %s %s steering=%d crowded=%d at %.0f %.0f: along %.1f y-range %.3f..%.3f peak tick rise %.3f at %.1f fall %.3f at %.1f yaw-change %.2f samples %d hp %.0f/%.0f\n", mod ? "remaster" : "vanilla",
		tmpl, steering, crowded, bridge.x, bridge.z, along, lowestOnDeck, highestOnDeck, maxTickRise, riseAt, maxTickFall, fallAt, maxYawDelta, samples, level.world->hitPoints(walker->id()), hp);
	CHECK(samples > 0);
	if (requireSmooth) {
		// More than 5 cm in a 1/30-second tick is a visible jump on this
		// level deck. This catches the 16 cm alternating contact dropout.
		CHECK(maxTickRise < 0.05f);
		CHECK(maxTickFall < 0.05f);
	}
	if (!survey) {
		CHECK(along >= bridge.to);
		CHECK(lowestOnDeck > bridge.deckY + 2.0f);
		CHECK(level.world->hitPoints(walker->id()) >= hp);
	}
}

struct WalkResult {
	bool entered = false;
	float along = 0, lowest = 1e9f, hp = 0, hp0 = 0;
	bool stopped = false; // held still for 5 s short of the far side
	world::Vec3 stoppedAt;
};

// One walker driven over `bridge` on its lane in an already loaded level; the
// walker is removed after, so the level serves the whole sweep. The driver
// holds the lane (PIYaw, right positive): back towards its line, at most 20
// degrees off its heading. Open-loop throttle didn't: a few degrees from a
// bump at the start (the west yard's bc_yard_a, the east road's eu_ag_wreck)
// carried the walker metres off its lane over the 300 m run, into the
// towers' legs (x -303 and -187) and the railing posts.
static WalkResult walkBridge(TitanLevel& level, const char* tmpl, const BridgeCrossing& bridge, bool sprint)
{
	WalkResult r;
	const float rad = bridge.yaw * 3.14159265f / 180;
	const float dx = std::sin(rad), dz = std::cos(rad);
	const float from = bridge.from; // the approach road, short of the bridge
	const float x = bridge.x - dx * from + dz * bridge.lateral, z = bridge.z - dz * from - dx * bridge.lateral;
	world::Object* walker = level.objects.create(level.templates.find(tmpl), {x, level.world->terrainHeight(x, z) + 6, z}, {bridge.yaw, 0, 0});
	walker->setTeam(2);
	level.run(2);
	const int player = level.world->addPlayer("Walker", 2, false);
	CHECK(level.world->spawnSoldier(player));
	game::GameWorld::PlayerInfo info;
	level.world->playerInfo(player, info);
	const world::Vec3 at = walker->position();
	level.world->setSoldierPosition(info.soldier, {at.x + dx * 1.5f, level.world->terrainHeight(at.x, at.z), at.z + dz * 1.5f});
	level.run(0.5f);
	game::SoldierInput use;
	use.use = true;
	level.world->setInput(player, use);
	level.run(0.2f);
	level.world->setInput(player, {});
	level.run(0.5f);
	level.world->playerInfo(player, info);
	r.entered = info.vehicle == walker->id();
	game::SoldierInput drive;
	drive.throttle = 1;
	drive.sprint = sprint;
	r.along = -from;
	r.hp0 = level.world->hitPoints(walker->id());
	world::Vec3 window[30] = {};
	int still = 0;
	for (int i = 0; i < static_cast<int>(30 * (from + bridge.to) / 5) && r.along < bridge.to; ++i) {
		const world::Vec3 q = walker->position();
		const float off = (q.x - bridge.x) * dz - (q.z - bridge.z) * dx - bridge.lateral; // right of the lane
		const float want = bridge.yaw - std::clamp(off * 10.0f, -20.0f, 20.0f);
		drive.strafe = std::clamp(-std::remainder(walker->rotation().x - want, 360.0f) * 0.2f, -1.0f, 1.0f);
		level.world->setInput(player, drive);
		level.world->tick(1 / 30.0f);
		const world::Vec3 p = walker->position();
		r.along = (p.x - bridge.x) * dx + (p.z - bridge.z) * dz;
		if (std::fabs(r.along) < 15 || bridge.from > 100) {
			r.lowest = std::min(r.lowest, p.y); // the heightmap is the canal bed far below
		}
		// Under 1 m a second, for 5 seconds on end: stopped for good.
		const world::Vec3 old = window[i % 30];
		window[i % 30] = p;
		still = i >= 30 && std::hypot(p.x - old.x, p.z - old.z) < 1.0f ? still + 1 : 0;
		if (still >= 150) {
			r.stopped = true;
			r.stoppedAt = p;
			break;
		}
	}
	r.hp = level.world->hitPoints(walker->id());
	level.world->setInput(player, {});
	level.objects.remove(walker->id());
	level.run(0.2f);
	return r;
}

// The sweep: the Suez bridges both ways across the deck's lanes (the 12 m deck
// of bridge_industrial_01_c and the big road's two spans, whose joint at x -245
// was where a walker stopped: the hull's points against the rails and the
// seam's end faces braked it, which retail's walker response never takes,
// 0x00854170). Lanes within 6 m of the axis; the vanilla mech in vanilla, the
// Remaster's in Remaster. WALKER_SWEEP=1 logs every lane to 9 m, both mechs,
// walking and sprinting, and where each stopped.
//
// Each lane crosses, or stops against the as_apc_wreck that StaticObjects.con
// leaves on the big road's west span (-316.95/52.127/-38.817, yaw -138.4; a
// Mesh with hasCollisionPhysics 1). Its faces there reach y 53.0 to 53.7: over
// the bottom of the hull's vehicle LOD box (us_heavy_mech carries it 1.9 m
// under its origin, which stands at 54.1 on the deck), so on lanes 3 to 6 m
// south of the axis its side faces are a wall for the hull's Basic response,
// and for the legs' sphere above stepHeight (1.4 of the legs' 2.8). From the
// east on the lane 6 m south its sloped top faces meet the legs first, under
// stepHeight, and the walker climbs it.
TEST(Titan_WalkerSweepsTheSuezBridges)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	const bool all = std::getenv("WALKER_SWEEP") != nullptr;
	struct Span {
		float x, z, yaw, deckY, from, to;
	};
	const Span spans[] = {{65, -36, 90, 47.2f, 55, 40}, {-512, -36, 90, 47.2f, 55, 40}, {-99, -128, 0, 47.2f, 55, 40},
		{-245, -32, 90, 50.8f, 175, 130}};
	const world::Vec3 apcWreck {-316.95f, 52.127f, -38.817f};
	for (const char* mod : {static_cast<const char*>(nullptr), "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		TitanLevel level(gameDir, "Suez_Canal", 48, true, mod, true);
		if (!level.loaded) {
			continue;
		}
		for (const char* tmpl : {"us_heavy_mech", "as_heavy_mech"}) {
			if (!level.templates.find(tmpl) || (!all && (tmpl[0] == 'u') != (mod == nullptr))) {
				continue;
			}
			for (const Span& span : spans) {
				for (const bool back : {false, true}) {
					int index = 0;
					for (const float lane : {-9.0f, -6.0f, -3.0f, 0.0f, 3.0f, 6.0f, 9.0f}) {
						++index;
						for (const bool sprint : {false, true}) {
							if (!all && (std::fabs(lane) > 6 || sprint != (index & 1))) {
								continue;
							}
							BridgeCrossing b {span.x, span.z, span.yaw + (back ? 180.0f : 0.0f), span.deckY, span.from, span.to, lane};
							const WalkResult r = walkBridge(level, tmpl, b, sprint);
							const bool crossed = r.along >= span.to && r.lowest > span.deckY + 2.0f;
							const bool atWreck = !crossed && r.stopped && r.lowest > span.deckY + 2.0f
								&& std::hypot(r.stoppedAt.x - apcWreck.x, r.stoppedAt.z - apcWreck.z) < 7.0f;
							if (all || !crossed) {
								std::fprintf(stderr, "%s %s %s span(%.0f,%.0f) %s lane %+.0f %s: along %.1f lowest %.1f %s", all ? "SWEEP" : " ",
									mod ? "rem" : "van", tmpl, span.x, span.z, back ? "back" : "fwd", lane, sprint ? "sprint" : "walk", r.along,
									r.lowest, crossed ? "CROSSED" : atWreck ? "AT-WRECK" : "SHORT");
								if (r.stopped) {
									std::fprintf(stderr, " stopped at %.1f %.1f %.1f", r.stoppedAt.x, r.stoppedAt.y, r.stoppedAt.z);
								}
								std::fprintf(stderr, "\n");
							}
							if (!all) {
								CHECK(r.entered);
								CHECK(crossed || atWreck);
							}
						}
					}
				}
			}
		}
	}
}

// A walker against a prop on level ground: how far along it gets in 8 s.
static float walkerAgainstProp(const char* prop, float yaw, float sink = 0)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return 1e9f;
	}
	TitanLevel level(gameDir, "Suez_Canal", 48, false, nullptr, false);
	if (!level.loaded || !level.templates.find("us_heavy_mech") || !level.templates.find(prop)) {
		return 1e9f;
	}
	// A flat 60 m run along x on the canal's west plain.
	float fx = 0, fz = 0;
	bool found = false;
	for (float z = -400; z < 400 && !found; z += 10) {
		for (float x = -700; x < 700 && !found; x += 10) {
			float lo = 1e9f, hi = -1e9f;
			for (float d = 0; d <= 60; d += 2) {
				for (float w = -6; w <= 6; w += 6) {
					const float h = level.world->terrainHeight(x + d, z + w);
					lo = std::min(lo, h);
					hi = std::max(hi, h);
				}
			}
			if (hi - lo < 0.05f && lo > 5) {
				fx = x, fz = z, found = true;
			}
		}
	}
	CHECK(found);
	if (!found) {
		return 1e9f;
	}
	const float y = level.world->terrainHeight(fx + 30, fz);
	level.objects.create(level.templates.find(prop), {fx + 30, y - sink, fz}, {yaw, 0, 0});
	world::Object* walker = level.objects.create(level.templates.find("us_heavy_mech"), {fx + 2, y + 6, fz}, {90, 0, 0});
	walker->setTeam(2);
	level.world->startRound();
	level.run(2);
	const int player = level.world->addPlayer("Walker", 2, false);
	CHECK(level.world->spawnSoldier(player));
	game::GameWorld::PlayerInfo info;
	level.world->playerInfo(player, info);
	level.world->setSoldierPosition(info.soldier, {fx + 3.5f, y, fz});
	level.run(0.5f);
	game::SoldierInput use;
	use.use = true;
	level.world->setInput(player, use);
	level.run(0.2f);
	level.world->setInput(player, {});
	level.run(0.5f);
	level.world->playerInfo(player, info);
	CHECK(info.vehicle == walker->id());
	game::SoldierInput drive;
	drive.throttle = 1;
	for (int i = 0; i < 240; ++i) {
		level.world->setInput(player, drive);
		level.world->tick(1 / 30.0f);
	}
	return walker->position().x - (fx + 30);
}

// The legs' sphere (1.5 m at the foot, 0.0x006cec60) decides what a walker meets
// on an object: a ledge low under the legs is climbed (the contact's push is
// up), a wall at their height stops it. container_seald_b is 2.6 m of box,
// sunk 2.2 m into the plain it leaves a 0.4 m ledge (under stepHeight 0.5).
TEST(Titan_WalkerClimbsALedgeAndStopsAtAWall)
{
	const float ledge = walkerAgainstProp("container_seald_b", 0, 2.2f);
	const float wall = walkerAgainstProp("container_seald_b", 0, 0);
	std::fprintf(stderr, "  ledge: %.1f m past it, wall: %.1f m\n", ledge, wall);
	if (ledge < 1e8f) {
		CHECK(ledge > 20); // over the ledge and on at the free pace (29.7 m)
		CHECK(wall < 0);   // held short of the wall (it stands at 0)
	}
}

// The canal bridges of StaticObjects.con: bridge_industrial_01_c (65, -36),
// (-512, -36) and (-99, -128), bc_big_bridge_a (-185, -32) and (-303, -32).
// Walking and sprinting, with the vanilla and the Remaster mech.
// The two bc_big_bridge_a spans are one road across the canal, driven on
// the lane at z -32 from the west bank to the east bank. A test per bridge
// below (each crossing loads its own level).
static void walkerCrossesTheSuezBridge(const BridgeCrossing& bridge)
{
	for (const char* mod : {static_cast<const char*>(nullptr), "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		for (const bool sprint : {false, true}) {
			walkerCrossesBridge(mod, "us_heavy_mech", bridge, sprint);
		}
	}
}

TEST(Titan_WalkerCrossesTheSuezBridges_Industrial65) { walkerCrossesTheSuezBridge({65, -36, 90, 47.2f}); }
TEST(Titan_WalkerCrossesTheSuezBridges_IndustrialMinus512) { walkerCrossesTheSuezBridge({-512, -36, 90, 47.2f}); }
TEST(Titan_WalkerCrossesTheSuezBridges_IndustrialMinus99) { walkerCrossesTheSuezBridge({-99, -128, 0, 47.2f}); }
TEST(Titan_WalkerCrossesTheSuezBridges_BigRoad) { walkerCrossesTheSuezBridge({-245, -32, 90, 50.8f, 175, 130}); }

// Both shipped walker models must stay in contact with Suez bridge decks,
// rather than alternate between the hull box and leg sphere. A test per bridge
// below (each crossing loads its own level).
static void walkerBridgeContactDoesNotOscillate(const BridgeCrossing& bridge)
{
	for (const char* mod : {static_cast<const char*>(nullptr), "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		for (const char* vehicle : {"us_heavy_mech", "as_heavy_mech"}) {
			for (const bool sprint : {false, true}) {
				walkerCrossesBridge(mod, vehicle, bridge, sprint, false, false, false, true);
			}
		}
	}
}

TEST(Titan_WalkerBridgeContactDoesNotOscillate_Industrial65) { walkerBridgeContactDoesNotOscillate({65, -36, 90, 47.2f}); }
TEST(Titan_WalkerBridgeContactDoesNotOscillate_IndustrialMinus512) { walkerBridgeContactDoesNotOscillate({-512, -36, 90, 47.2f}); }
TEST(Titan_WalkerBridgeContactDoesNotOscillate_IndustrialMinus99) { walkerBridgeContactDoesNotOscillate({-99, -128, 0, 47.2f}); }
TEST(Titan_WalkerBridgeContactDoesNotOscillate_BigRoad) { walkerBridgeContactDoesNotOscillate({-245, -32, 90, 50.8f, 175, 130}); }

// Record vertical movement and progress with more actual vehicles and small
// steering inputs. This survey records evidence; it is not a retail-motion
// acceptance threshold. The long bridge has joints, ramps and props. A test
// per vehicle below (each crossing loads its own level).
static void suezBridgeMotionSurvey(const char* vehicle)
{
    const BridgeCrossing bridge {-245, -32, 90, 50.8f, 175, 130};
    for (const char* mod : {static_cast<const char*>(nullptr), "mods/Project_Remaster_v17_Final"}) {
        if (!test::runs(mod)) continue;
        for (bool steering : {false, true})
            walkerCrossesBridge(mod, vehicle, bridge, false, steering, true);
    }
}

TEST(Titan_SuezBridgeMotionSurvey_UsHeavyMech) { suezBridgeMotionSurvey("us_heavy_mech"); }
TEST(Titan_SuezBridgeMotionSurvey_AsHeavyMech) { suezBridgeMotionSurvey("as_heavy_mech"); }
TEST(Titan_SuezBridgeMotionSurvey_EuTank) { suezBridgeMotionSurvey("eu_tank"); }
TEST(Titan_SuezBridgeMotionSurvey_EuApc) { suezBridgeMotionSurvey("eu_apc"); }

// Controlled collision survey with a second walker in the same lane.
// It is not a substitute for bot routing through the pictured underpass.
TEST(Titan_SuezBridgeCrowdingSurvey)
{
	REMASTER_ONLY();
    for (const BridgeCrossing& bridge : {BridgeCrossing {65, -36, 90, 47.2f},
                                         BridgeCrossing {-512, -36, 90, 47.2f},
                                         BridgeCrossing {-245, -32, 90, 50.8f, 175, 130}})
        walkerCrossesBridge("mods/Project_Remaster_v17_Final", "us_heavy_mech", bridge, false, false, true, true);
}

// Suez's vanilla infantry mesh has no polygon near silos 901, 905 and 906: retail's follower plans no way there.
// With enhanced.botTitan a foot bot on the mesh 60 m from silo 906 (the nearest) still takes it as its objective,
// walks the mesh to its edge nearest the silo and the terrain from there (BotManager::groundWalk), into the
// silo's capture sphere.
TEST(Titan_BotsWalkFromTheNavMeshToAnOffMeshSilo)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	TitanLevel level(gameDir, "Suez_Canal", 48, true, nullptr, true);
	std::vector<uint8_t> qtr, clb;
	if (!level.files.readFile("Levels/Suez_Canal/AIPathFinding/Infantry.qtr", qtr)
		|| !level.files.readFile("Levels/Suez_Canal/AIPathFinding/Infantry.clb", clb)) {
		return;
	}
	const auto mesh = ai::parseNavMesh(qtr, clb);
	CHECK(mesh.has_value());
	if (!mesh) return;
	const auto points = level.world->controlPointList();
	const auto cp = std::find_if(points.begin(), points.end(), [](const auto& p) { return p.id == 906; });
	CHECK(cp != points.end());
	if (cp == points.end()) return;
	CHECK(mesh->findPolygon({cp->position.x, cp->position.y, cp->position.z}) < 0); // the premise: 906 is off the mesh
	physics::Vec3 from;
	bool found = false;
	for (float x = -80; x <= 80 && !found; x += 2) {
		for (float z = -80; z <= 80 && !found; z += 2) {
			if (std::fabs(std::hypot(x, z) - 60) > 1.5f) continue;
			physics::Vec3 at = cp->position + physics::Vec3 {x, 0, z};
			at.y = level.world->terrainHeight(at.x, at.z) + 1;
			if (mesh->findPolygon({at.x, at.y, at.z}) >= 0) { from = at; found = true; }
		}
	}
	CHECK(found);
	if (!found) return;
	// The silo choice is enhanced.botTitan's (BotManager::updateGoal).
	game::BotSettings settings;
	const bool enhanced = true;
	settings.enhanced = &enhanced;
	settings.botTitan = &enhanced;
	game::BotManager bots(*level.world, settings);
	bots.setNavMesh(&*mesh);
	const int id = level.world->addPlayer("Chooser", 2, true);
	CHECK(level.world->spawnSoldier(id));
	game::GameWorld::PlayerInfo info;
	level.world->playerInfo(id, info);
	level.world->setSoldierPosition(info.soldier, from);
	float reached = -1;
	for (int tick = 0; tick < 30 * 60 && reached < 0; ++tick) {
		bots.update(1 / 30.0f);
		level.world->tick(1 / 30.0f);
		level.world->playerInfo(id, info);
		if (std::sqrt(physics::lengthSquared(info.position - cp->position)) <= cp->radius) reached = tick / 30.0f;
	}
	std::fprintf(stderr, "  in silo 906's sphere after %.0f s, from 60 m off (at %.0f %.0f, %.1f m from its point)\n", reached,
		info.position.x, info.position.z, std::sqrt(physics::lengthSquared(info.position - cp->position)));
	CHECK(reached >= 0);
}

// Rounds from above onto each part of a Titan (guns, consoles): which take
// the hit, and whether the shooter's hitmarker rises.
TEST(Titan_RoundsHitItsPartsAndRaiseTheHitmarker)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Minsk", 48);
	if (!level.loaded) {
		return;
	}
	level.run(1);
	const int shooter = level.world->addPlayer("Shooter", 1, true);
	const world::ObjectTemplate* rifle = level.templates.find("Unl_AV_Rifle");
	const std::string round = rifle && rifle->settings().count("projectileTemplate") ? rifle->settings().at("projectileTemplate") : "";
	CHECK(!round.empty());
	int tried = 0, struck = 0, marked = 0;
	for (const auto& part : level.world->titanParts(2)) {
		if (part.kind != game::GameWorld::TitanPartInfo::Gun && part.kind != game::GameWorld::TitanPartInfo::Console) {
			continue;
		}
		// From outside along the line from the Titan's middle through the gun.
		int covered = 0;
		physics::Vec3 out = part.position - level.titan(2)->position;
		out.y = 0;
		out = out * (1.0f / std::max(std::sqrt(physics::lengthSquared(out)), 1e-3f));
		const physics::Vec3 across {out.z, 0, -out.x};
		for (float dy = -3; dy <= 3; dy += 1.5f) {
			for (float side = -3; side <= 3; side += 1.5f) {
				const float was = level.world->hitPoints(part.id);
				level.world->launchProjectile(round, part.position + out * 25.0f + across * side + physics::Vec3 {0, dy, 0}, out * -300.0f, shooter);
				level.run(0.15f);
				covered += level.world->hitPoints(part.id) < was ? 1 : 0;
			}
		}
		std::fprintf(stderr, "  %s: %d of 25 rounds from outside hurt the part itself\n", part.name.c_str(), covered);
		float f = 1;
		uint32_t object = 0;
		const physics::Vec3 top = part.position + physics::Vec3 {0, 4, 0};
		const bool seg = level.world->segmentHit(top, part.position - physics::Vec3 {0, 1, 0}, 0, f, object);
		const float before = level.world->hitPoints(part.id);
		level.world->launchProjectile(round, top, {0, -300, 0}, shooter);
		level.run(0.2f);
		const bool hurt = level.world->hitPoints(part.id) < before;
		const bool mark = level.world->takeHitIndicator(shooter);
		const auto& im = level.world->impacts();
		std::fprintf(stderr, "  %s kind %d at %.0f %.0f %.0f: ray hit %d object %u (part %u) hurt %d marker %d impact %.0f %.0f %.0f obj %u\n",
			part.name.c_str(), part.kind, part.position.x, part.position.y, part.position.z, seg, object, part.id, hurt, mark,
			im.empty() ? 0.f : im.back().point.x, im.empty() ? 0.f : im.back().point.y, im.empty() ? 0.f : im.back().point.z,
			im.empty() ? 0u : im.back().object);
		++tried;
		struck += covered > 0 ? 1 : 0;
		(void)hurt;
		marked += mark;
		level.run(3);
	}
	CHECK(tried > 0);
	CHECK(struck >= 3); // the AA and ground cannons take rounds (their children's geometries)
	CHECK(marked > 0);
}

// Where a pod dropped over the enemy Titan comes to rest, shield up or down,
// at several speeds (the pod array's launch is 150 m/s).
TEST(Titan_PodsLandOnTheEnemyTitansRoof)
{
	const char* dir = std::getenv("BF2142_GAME_DIR");
	if (!dir) {
		return;
	}
	for (const bool down : {false, true}) {
		TitanLevel level(dir, "Minsk", 48);
		if (!level.loaded) {
			return;
		}
		const auto pac = *level.titan(1);
		if (down) {
			level.world->setHitPoints(pac.object, pac.hitPoints * 0.5f);
			level.run(1);
		}
		const world::Object* object = level.objects.find(pac.object);
		const physics::Mat3 turn = physics::Mat3::fromYawPitchRoll({object->rotation().x, object->rotation().y, object->rotation().z});
		world::ObjectTemplate* podTemplate = level.templates.find("eu_pod");
		if (!podTemplate) {
			return;
		}
		for (const float speed : {0.0f, 50.0f, 100.0f, 150.0f}) {
			for (const physics::Vec3 spot : {physics::Vec3 {-12, 0, -3}, {0, 0, -40}, {12, 0, -55}}) {
				const physics::Vec3 at = pac.position + turn.transform({spot.x, 150, spot.z});
				world::Object* pod = level.objects.create(podTemplate, {at.x, at.y, at.z}, {0, 0, 0});
				level.run(1 / 30.0f);
				level.world->setBodyVelocity(pod->id(), {0, -speed, 0});
				level.run(15);
				const physics::Vec3 rest = {pod->position().x, pod->position().y, pod->position().z};
				const physics::Vec3 rel = turn.untransform(rest - pac.position);
				std::fprintf(stderr, "  shield %s, %3.0f m/s down over %.0f/%.0f: rest at %.1f/%.1f/%.1f\n", down ? "down" : "up", speed, spot.x, spot.z,
					rel.x, rel.y, rel.z);
			}
		}
	}
}

// A grid of pods dropped over the PAC Titan with its shield down: where each rests.
TEST(Titan_PodGridOverTheEnemyTitan)
{
	const char* dir = std::getenv("BF2142_GAME_DIR");
	if (!dir) {
		return;
	}
	TitanLevel level(dir, "Minsk", 48);
	if (!level.loaded) {
		return;
	}
	const auto pac = *level.titan(1);
	level.world->setHitPoints(pac.object, pac.hitPoints * 0.55f);
	level.run(1);
	const world::Object* object = level.objects.find(pac.object);
	const physics::Mat3 turn = physics::Mat3::fromYawPitchRoll({object->rotation().x, object->rotation().y, object->rotation().z});
	std::fprintf(stderr, "  PAC yaw %.1f\n", object->rotation().x);
	world::ObjectTemplate* podTemplate = level.templates.find("eu_pod");
	if (!podTemplate) {
		return;
	}
	std::vector<std::pair<world::Object*, physics::Vec3>> pods;
	for (float x = -25; x <= 30; x += 5) {
		for (float z = -85; z <= 25; z += 5) {
			const physics::Vec3 at = pac.position + turn.transform({x, 120, z});
			pods.push_back({level.objects.create(podTemplate, {at.x, at.y, at.z}, {0, 0, 0}), {x, 0, z}});
		}
	}
	level.run(2 / 30.0f);
	for (auto& [pod, spot] : pods) {
		level.world->setBodyVelocity(pod->id(), {0, -40, 0});
	}
	level.run(14);
	for (float z = 25; z >= -85; z -= 5) {
		std::string row;
		for (auto& [pod, spot] : pods) {
			if (spot.z != z) {
				continue;
			}
			const physics::Vec3 rel = turn.untransform(physics::Vec3 {pod->position().x, pod->position().y, pod->position().z} - pac.position);
			char cell[16];
			std::snprintf(cell, sizeof cell, "%4.0f", rel.y < -99 ? -99.0f : rel.y);
			row += cell;
		}
		std::fprintf(stderr, "  z %4.0f:%s\n", z, row.c_str());
	}
	int inside = 0;
	for (auto& [pod, spot] : pods) {
		const physics::Vec3 rel = turn.untransform(physics::Vec3 {pod->position().x, pod->position().y, pod->position().z} - pac.position);
		if (rel.y > -20 && rel.y < 6.5f) {
			++inside;
			std::fprintf(stderr, "  pod over %.0f/%.0f rests inside at %.1f/%.1f/%.1f\n", spot.x, spot.z, rel.x, rel.y, rel.z);
		}
	}
	std::fprintf(stderr, "  %d of %zu pods came to rest below the roof line\n", inside, pods.size());
}

// The Shepherd landed on the enemy Titan's deck: E walks out on the deck, no
// pod from under the hull.
TEST(Titan_ShepherdOnTheDeckLeavesOnFoot)
{
	const char* dir = std::getenv("BF2142_GAME_DIR");
	if (!dir) {
		return;
	}
	TitanLevel level(dir, "Minsk", 48);
	world::ObjectTemplate* shepherd = level.loaded ? level.templates.find("eu_at") : nullptr;
	if (!shepherd) {
		return;
	}
	const auto pac = *level.titan(1);
	const world::Object* object = level.objects.find(pac.object);
	const physics::Mat3 turn = physics::Mat3::fromYawPitchRoll({object->rotation().x, object->rotation().y, object->rotation().z});
	level.world->setHitPoints(pac.object, 6e6f * 0.59f);
	level.run(0.5f);
	const physics::Vec3 at = pac.position + turn.transform({0, 19.5f, -30}); // just over the rear deck, clear of the vehicle bay shield
	world::Object* vehicle = level.objects.create(shepherd, {at.x, at.y, at.z}, {object->rotation().x, 0, 0});
	vehicle->setTeam(2);
	level.run(6);
	const int me = level.world->addPlayer("Me", 2, false);
	const bool spawned = level.world->spawnSoldier(me);
	game::GameWorld::PlayerInfo info;
	level.world->playerInfo(me, info);
	const physics::Vec3 rest {vehicle->position().x, vehicle->position().y, vehicle->position().z};
	level.world->setSoldierPosition(info.soldier, {rest.x + 2.0f, rest.y - 1.0f, rest.z});
	game::SoldierInput use;
	use.use = true;
	level.world->setInput(me, use);
	level.run(0.1f);
	level.world->setInput(me, {});
	level.run(2);
	level.world->playerInfo(me, info);
	const uint32_t in = info.vehicle;
	level.world->setInput(me, use);
	level.run(0.1f);
	level.world->setInput(me, {});
	level.run(3);
	level.world->playerInfo(me, info);
	const physics::Vec3 rel = turn.untransform(info.position - pac.position);
	std::fprintf(stderr, "  spawned %d in %u, Shepherd rests at %.0f above the Titan origin; after E: vehicle %u, pods %zu, soldier at %.1f/%.1f/%.1f\n",
		spawned, in, turn.untransform(rest - pac.position).y, info.vehicle, level.world->pods().size(), rel.x, rel.y, rel.z);
	CHECK(spawned && in == vehicle->id());
	CHECK(level.world->pods().empty());
	CHECK(rel.y > 8); // out on the deck, not inside the hull
}

// Dropping off the PAC Titan's rear deck onto the catwalk below (Remaster's
// Minsk, as played): where the soldier ends up and whether he lives.
TEST(Titan_DropToTheRearCatwalk)
{
	REMASTER_ONLY();
	const char* dir = std::getenv("BF2142_GAME_DIR");
	if (!dir) {
		return;
	}
	for (const bool down : {false, true}) {
		TitanLevel level(dir, "Minsk", 48, true, "mods/Project_Remaster_v17_Final");
		if (!level.loaded) {
			return;
		}
		const auto pac = *level.titan(1);
		if (down) {
			level.world->setHitPoints(pac.object, pac.hitPoints * 0.55f);
			level.run(1);
		}
		const int me = level.world->addPlayer("Me", 2, false);
		CHECK(level.world->spawnSoldier(me));
		game::GameWorld::PlayerInfo info;
		level.world->playerInfo(me, info);
		// The log's last deck sample: world offsets -62.9 / 10.6 / -7.0 from the Titan's origin.
		for (const float edge : {-61.5f, -62.5f, -64.0f}) {
			level.world->playerInfo(me, info);
			if (!info.alive) {
				level.world->spawnSoldier(me);
				level.world->playerInfo(me, info);
			}
			level.world->setSoldierPosition(info.soldier, pac.position + physics::Vec3 {edge, 11.0f, 0.1f});
			float lowest = 1e9f, last = 0;
			for (int tick = 0; tick < 90; ++tick) {
				level.run(1 / 30.0f);
				level.world->playerInfo(me, info);
				lowest = std::min(lowest, info.position.y - pac.position.y);
				last = info.position.y - pac.position.y;
				if (!info.alive) {
					std::fprintf(stderr, "  shield %s, dropped at x %.0f: DIED at tick %d, y %.1f (above the origin), vy %.1f\n", down ? "down" : "up", edge, tick,
						last, info.velocity.y);
					break;
				}
			}
			if (info.alive) {
				std::fprintf(stderr, "  shield %s, dropped at x %.0f: alive, settled at y %.1f (lowest %.1f), hull %u\n", down ? "down" : "up", edge, last, lowest,
					level.world->titanHolding(info.position) ? 1u : 0u);
			}
		}
	}
}

// The coreroom hull test's footprint over the PAC Titan's rear (world offsets
// from its origin): '#' inside, '.' outside, at the catwalk's height and the deck's.
TEST(Titan_HullZoneAtTheRearCatwalk)
{
	REMASTER_ONLY();
	const char* dir = std::getenv("BF2142_GAME_DIR");
	if (!dir) {
		return;
	}
	TitanLevel level(dir, "Minsk", 48, true, "mods/Project_Remaster_v17_Final");
	if (!level.loaded) {
		return;
	}
	const auto pac = *level.titan(1);
	for (const float y : {5.2f, 10.6f}) {
		std::fprintf(stderr, "  y %.1f (rows z from +30 to -30, columns x from -80 to -20 step 4)\n", y);
		for (float z = 30; z >= -30; z -= 5) {
			std::string row;
			for (float x = -80; x <= -20; x += 4) {
				row += level.world->titanHolding(pac.position + physics::Vec3 {x, y, z}) ? '#' : '.';
			}
			std::fprintf(stderr, "   z %4.0f %s\n", z, row.c_str());
		}
	}
}

TEST(Titan_SuezTitanPositions)
{
	const char* dir = std::getenv("BF2142_GAME_DIR");
	if (!dir) {
		return;
	}
	TitanLevel level(dir, "Suez_Canal", 48);
	if (!level.loaded) {
		return;
	}
	for (int team : {1, 2}) {
		if (const auto* t = level.titan(team)) {
			std::fprintf(stderr, "  team %d Titan at %.0f/%.0f/%.0f radius %.0f\n", team, t->position.x, t->position.y, t->position.z, t->radius);
		}
	}
	std::fprintf(stderr, "  terrain under it: %.0f\n", level.world->terrainHeight(level.titan(2)->position.x, level.titan(2)->position.z));
}

// The 8 Nov Suez log: the local soldier stood at 8.0/8.6/-18.0 from the enemy
// Titan's origin (shield up), stepped to 8.9/-18.7 and fell through to y 4.0
// and past it (127 damage). Drop soldiers over a grid there: where do they stand?
TEST(Titan_SuezInteriorFloorProbe)
{
	REMASTER_ONLY();
	const char* dir = std::getenv("BF2142_GAME_DIR");
	if (!dir) {
		return;
	}
	TitanLevel level(dir, "Suez_Canal", 48, true, "mods/Project_Remaster_v17_Final");
	if (!level.loaded || !level.titan(2)) {
		return;
	}
	const auto ti = *level.titan(2);
	const int me = level.world->addPlayer("Me", 1, false);
	for (float z = -17.0f; z >= -19.0f; z -= 0.5f) {
		std::string row;
		for (float x = 7.0f; x <= 10.0f; x += 0.5f) {
			game::GameWorld::PlayerInfo info;
			level.world->playerInfo(me, info);
			if (!info.alive) {
				level.world->spawnSoldier(me);
				level.world->playerInfo(me, info);
			}
			// Each cell is an independent drop at full health.
			level.world->setHitPoints(info.soldier, 100);
			CHECK(level.world->setSoldierPosition(info.soldier, ti.position + physics::Vec3 {x, 9.0f, z}));
			float fastest = 0;
			for (int tick = 0; tick < 60 && info.alive; ++tick) {
				level.run(1 / 30.0f);
				level.world->playerInfo(me, info);
				fastest = std::min(fastest, info.velocity.y);
			}
			CHECK(info.alive); // landing in the standing Titan's pit is not a road kill
			char cell[48];
			std::snprintf(cell, sizeof cell, " %s%4.1f(%3.0f v%.0f h%u)", info.alive ? "" : "X", info.position.y - ti.position.y,
				level.world->hitPoints(info.soldier), fastest, level.world->titanHolding(info.position) ? 1u : 0u);
			row += cell;
		}
		std::fprintf(stderr, "  z %5.1f:%s\n", z, row.c_str());
	}
}

// The EU Titan cargo bay has its own Static node. Retail's impact routine
// deals no damage below 10 m/s and uses a mass factor of 1 above it.
TEST(Titan_SuezCargoBayLandingUsesStaticNodeDamage)
{
	const char* dir = std::getenv("BF2142_GAME_DIR");
	if (!dir) {
		return;
	}
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) {
			continue;
		}
		TitanLevel level(dir, "Suez_Canal", 48, true, mod);
		const auto* eu = level.titan(2);
		CHECK(level.loaded && eu);
		if (!level.loaded || !eu) {
			continue;
		}
		const uint32_t titan = eu->object;
		const int player = level.world->addPlayer("Boarder", 1, false);
		CHECK(level.world->spawnSoldier(player));
		for (float height : {3.9f, 9.0f}) {
			game::GameWorld::PlayerInfo info;
			CHECK(level.world->playerInfo(player, info) && info.alive);
			const uint32_t soldier = info.soldier;
			level.world->setHitPoints(soldier, 100);
			CHECK(level.world->setSoldierPosition(soldier, level.world->titanToWorld(titan, {-19, height, -9})));
			level.run(2);
			CHECK(level.world->playerInfo(player, info) && info.alive);
			const auto feet = level.world->titanToLocal(titan, info.position);
			const float hp = level.world->hitPoints(soldier);
			CHECK(std::fabs(feet.y - 1.36f) < 0.1f);
			CHECK(std::fabs(info.velocity.y) < 0.5f);
			std::fprintf(stderr, "  %s cargo bay drop %.1f m: %.2f HP, floor %.2f m\n", mod, height, hp, feet.y);
			if (height < 4) {
				CHECK(hp == 100);
			} else {
				CHECK(hp > 40 && hp < 60);
			}
		}
	}
}

// The crew of a Titan's guns, seated, light their own hit indicator when a
// round of the gun hurts an enemy soldier (the shooter is the seat's player,
// as for every vehicle gun: retail 0x004ba440 / 0x004ba500 -> game logic slot
// 0x128 -> 0x004ba070 hand the round's player on). A soldier and a gunship
// stand 10 m ahead of the first round. Each seat gets a fresh level so no
// earlier round is in flight. A test per kind of gun below.
static void gunSeatRoundsRaiseTheHitmarker(const char* part)
{
 const char* dir = std::getenv("BF2142_GAME_DIR");
 if (!dir) return;
 for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
 if (!test::runs(mod)) continue;
 {
  for (int nth = 0; nth < 6; ++nth) for (const bool vehicle : {false, true}) {
   TitanLevel level(dir, "Minsk", 48, true, mod);
   CHECK(level.loaded);
   if (!level.loaded) return;
   const int player = level.world->joinPlayer(2);
   CHECK(level.world->spawnSoldier(player));
   game::GameWorld::PlayerInfo info;
   CHECK(level.world->playerInfo(player, info));
   const auto* titan = level.titan(2);
   CHECK(titan != nullptr);
   if (!titan) return;
   CHECK(level.world->setSoldierPosition(info.soldier, titan->position + physics::Vec3 {0, 11, -30}));
   physics::Vec3 entry; float radius = 0; int seat = -1;
   CHECK(level.world->titanGunEntry(player, entry, radius, seat));
   CHECK(level.world->setSoldierPosition(info.soldier, entry - physics::Vec3 {0, 1, 0}));
   game::SoldierInput input; input.use = true;
   level.world->setInput(player, input); level.run(0.1f);
   const auto seats = level.world->vehicleSeats(level.world->titanOf(2));
   int found = -1, count = 0;
   for (size_t i = 0; i < seats.size(); ++i) {
    if (seats[i].name.find(part) != std::string::npos && count++ == nth) found = static_cast<int>(i);
   }
   if (found < 0) break;
   input = {}; input.switchSeat = found + 1;
   level.world->setInput(player, input); level.run(0.1f);
   const int enemy = level.world->addPlayer("Enemy", 1, true);
   CHECK(level.world->spawnSoldier(enemy));
   game::GameWorld::PlayerInfo victim;
   CHECK(level.world->playerInfo(enemy, victim));
   level.world->takeHitIndicator(player);
   input = {}; input.fire = true;
   level.world->setInput(player, input);
   bool marked = false, placed = false;
   float alpha = 0;
   for (int tick = 0; tick < 90 && !marked; ++tick) {
    level.run(1 / 30.0f);
    // The enemy steps into the path of the first round, once (its capsule
    // stands over the feet).
    for (const auto& p : level.world->projectiles()) {
     if (placed || p.player != player) continue;
     placed = true;
     const float len = std::sqrt(physics::lengthSquared(p.velocity));
     const physics::Vec3 at = p.position + p.velocity * (10.0f / len);
     if (vehicle) {
      world::Object* tank = level.objects.create(level.templates.find("as_ag"), {at.x, at.y, at.z});
      CHECK(tank != nullptr);
      if (tank) tank->setTeam(1);
     } else {
      CHECK(level.world->setSoldierPosition(victim.soldier, at - physics::Vec3 {0, 1.0f, 0}));
     }
    }
    game::GameWorld::PlayerInfo shooter;
    CHECK(level.world->playerInfo(player, shooter));
    alpha = std::max(alpha, shooter.hitIndicator);
    marked = level.world->takeHitIndicator(player);
   }
   std::fprintf(stderr, "  %s %s %d %s: round fired %d, marker %d alpha %.2f\n", mod, part, nth, vehicle ? "vehicle" : "soldier", placed, marked, alpha);
   CHECK(placed);
   CHECK(marked && alpha > 0.85f); // the flag his own state sends and the HUD's alpha
  }
 }
 }
}

TEST(Titan_GunSeatRoundsRaiseTheHitmarker_AACannon) { gunSeatRoundsRaiseTheHitmarker("aacannon"); }
TEST(Titan_GunSeatRoundsRaiseTheHitmarker_GroundCannon) { gunSeatRoundsRaiseTheHitmarker("groundcanone3"); }

// Both Titan AA positions share the firearm but own independent aim and fire.
TEST(Titan_AASeatAimAndFireOwnership)
{
 const char* dir = std::getenv("BF2142_GAME_DIR");
 if (!dir) return;
 for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
  if (!test::runs(mod)) continue;
  TitanLevel level(dir, "Minsk", 48, true, mod);
  CHECK(level.loaded);
  if (!level.loaded) continue;
  const int player = level.world->joinPlayer(2);
  CHECK(level.world->spawnSoldier(player));
  anim::AnimationSystems systems(nullptr);
  PlayerCamera camera(*level.world, systems, nullptr);
  game::GameWorld::PlayerInfo info;
  CHECK(level.world->playerInfo(player, info));
  const auto* titan = level.titan(2);
  CHECK(titan != nullptr);
  if (!titan) continue;
  CHECK(level.world->setSoldierPosition(info.soldier, titan->position + physics::Vec3 {0, 11, -30}));
  physics::Vec3 entry; float radius = 0; int seat = -1;
  CHECK(level.world->titanGunEntry(player, entry, radius, seat));
  CHECK(level.world->setSoldierPosition(info.soldier, entry - physics::Vec3 {0, 1, 0}));
  game::SoldierInput input; input.use = true;
  level.world->setInput(player, input); level.run(0.1f);
  const uint32_t id = level.world->titanOf(2);
  const auto seats = level.world->vehicleSeats(id);
  int count = 0;
  for (size_t i = 0; i < seats.size(); ++i) {
   if (seats[i].name.find("aacannon") == std::string::npos) continue;
   ++count;
   input = {}; input.switchSeat = static_cast<int>(i) + 1;
   level.world->setInput(player, input); level.run(0.1f);
   float look = 0; // the bundles turn at their own speeds (stepGunner): lead the gun up
   seataim::steerGun([&](const game::SoldierInput& in) { level.world->setInput(player, in); level.run(1 / 30.0f); },
    [&](float& y, float& p) { level.world->gunAim(id, static_cast<int>(i), y, p); }, look, NAN, 30);
   input = {}; input.aimPitch = look;
   float yaw = 0, pitch = 0;
   CHECK(level.world->gunAim(id, static_cast<int>(i), yaw, pitch));
   CHECK(std::fabs(pitch - 30) < 0.5f);
   world::Vec3 off, rotation;
   CHECK(level.world->partPose(id, seats[i].pitchBundle, off, rotation));
   CHECK(std::fabs(rotation.y + 30) < 0.5f);
   camera.tick(1 / 30.0f);
   PlayerCamera::View view;
   CHECK(camera.view(view, 16.0f / 9.0f));
   CHECK(std::fabs(view.pitch - 30.0f * 3.14159265f / 180.0f) < 0.03f);
   level.world->takeObjectWeaponFires();
   input.fire = true; level.world->setInput(player, input); level.run(1.2f);
   const auto events = level.world->takeObjectWeaponFires();
   const auto found = events.find(id);
   CHECK(found != events.end());
   if (found != events.end()) {
    for (const auto& event : found->second) CHECK(event.seat == seats[i].name);
   }
   input = {}; level.world->setInput(player, input); level.run(0.2f);
  }
  CHECK(count == 2);
 }
}

TEST(Titan_GroundGunCameraAndProjectileFollowEachSeat)
{
 const char* dir = std::getenv("BF2142_GAME_DIR");
 if (!dir) return;
 for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
 if (!test::runs(mod)) continue;
 for (int team : {1, 2}) {
  TitanLevel level(dir, "Minsk", 48, true, mod);
  CHECK(level.loaded);
  if (!level.loaded) continue;
  const int player = level.world->joinPlayer(team);
  CHECK(level.world->spawnSoldier(player));
  game::GameWorld::PlayerInfo info;
  CHECK(level.world->playerInfo(player, info));
  const auto* titan = level.titan(team);
  if (!titan) { CHECK(titan); continue; }
  CHECK(level.world->setSoldierPosition(info.soldier, titan->position + physics::Vec3 {0, 11, -30}));
  physics::Vec3 entry; float radius = 0; int seat = -1;
  CHECK(level.world->titanGunEntry(player, entry, radius, seat));
  CHECK(level.world->setSoldierPosition(info.soldier, entry - physics::Vec3 {0, 1, 0}));
  game::SoldierInput input; input.use = true;
  level.world->setInput(player, input); level.run(0.1f);
  const uint32_t id = level.world->titanOf(team);
  const auto seats = level.world->vehicleSeats(id);
  anim::AnimationSystems systems(nullptr);
  PlayerCamera camera(*level.world, systems, nullptr);
  int count = 0;
  for (size_t i = 0; i < seats.size(); ++i) {
   if (seats[i].name.find("groundcanone3") == std::string::npos) continue;
   ++count;
   input = {}; input.switchSeat = static_cast<int>(i) + 1;
   level.world->setInput(player, input); level.run(0.1f);
   input = {}; input.turn = 15;
   level.world->setInput(player, input); level.run(1 / 30.0f);
   float look = 0; // the bundles turn at their own speeds (stepGunner): lead the gun
   for (const float aim : {-15.0f, -40.0f}) {
    seataim::steerGun([&](const game::SoldierInput& in) { level.world->setInput(player, in); level.run(1 / 30.0f); },
     [&](float& y, float& p) { level.world->gunAim(id, static_cast<int>(i), y, p); }, look, NAN, aim);
    camera.tick(1 / 30.0f);
    PlayerCamera::View view;
    CHECK(camera.view(view, 16.0f / 9.0f));
    std::fprintf(stderr, "ground %s team %d seat %zu aim %.1f view %.1f yaw %.1f\n", mod, team, i, aim, view.pitch * 180 / 3.14159265f, view.yaw * 180 / 3.14159265f);
    CHECK(std::fabs(view.pitch - aim * 3.14159265f / 180.0f) < 0.04f);
   }
   input = {}; input.aimPitch = look; input.fire = true;
   level.world->setInput(player, input); level.run(0.2f);
   const auto& projectiles = level.world->projectiles();
   const game::Projectile* shot = nullptr;
   for (const auto& p : projectiles) if (p.player == player && p.age < 0.25f) shot = &p;
   CHECK(shot != nullptr);
   if (shot) {
    PlayerCamera::View view; CHECK(camera.view(view, 16.0f / 9.0f));
    const float len = std::sqrt(physics::lengthSquared(shot->velocity));
    const float shotPitch = std::asin(shot->velocity.y / len);
    CHECK(std::fabs(shotPitch - view.pitch) < 0.12f);
    const float shotYaw = std::atan2(shot->velocity.x, shot->velocity.z);
    std::fprintf(stderr, "shot yaw %.1f view %.1f age %.2f\n", shotYaw * 180 / 3.14159265f, view.yaw * 180 / 3.14159265f, shot->age);
    CHECK(std::fabs(std::remainder(shotYaw - view.yaw, 2 * 3.14159265f)) < 0.12f);
   }
   input = {}; level.world->setInput(player, input); level.run(0.3f);
  }
  CHECK(count == 4);
 }
 }
}

// The ground cannon's burst (10) empties its magazine (10), so the reload
// starts with the last round. Its sound event (which ends the burst's sound
// skips, 0x005dbfe0) must come after that round's fire event, or a second
// burst sound starts on round 10.
TEST(Titan_GroundCannonReloadSoundFollowsLastRound)
{
	REMASTER_ONLY();
 const char* dir = std::getenv("BF2142_GAME_DIR");
 if (!dir) return;
 TitanLevel level(dir, "Minsk", 48, true, "mods/Project_Remaster_v17_Final");
 CHECK(level.loaded);
 if (!level.loaded) return;
 const int team = 2;
 const int player = level.world->joinPlayer(team);
 CHECK(level.world->spawnSoldier(player));
 game::GameWorld::PlayerInfo info;
 CHECK(level.world->playerInfo(player, info));
 const auto* titan = level.titan(team);
 if (!titan) { CHECK(titan); return; }
 CHECK(level.world->setSoldierPosition(info.soldier, titan->position + physics::Vec3 {0, 11, -30}));
 physics::Vec3 entry; float radius = 0; int seat = -1;
 CHECK(level.world->titanGunEntry(player, entry, radius, seat));
 CHECK(level.world->setSoldierPosition(info.soldier, entry - physics::Vec3 {0, 1, 0}));
 game::SoldierInput input; input.use = true;
 level.world->setInput(player, input); level.run(0.1f);
 const auto seats = level.world->vehicleSeats(level.world->titanOf(team));
 int cannon = -1;
 for (size_t i = 0; i < seats.size() && cannon < 0; ++i) {
  if (seats[i].name.find("groundcanone3") != std::string::npos) cannon = static_cast<int>(i);
 }
 CHECK(cannon >= 0);
 if (cannon < 0) return;
 input = {}; input.switchSeat = cannon + 1;
 level.world->setInput(player, input); level.run(0.5f);
 level.world->takeWeaponSounds();
 input = {}; input.fire = true;
 level.world->setInput(player, input); level.run(1.5f);
 input = {}; level.world->setInput(player, input); level.run(0.2f);
 int fires = 0, reloads = 0, firesAfterReload = 0;
 for (const auto& e : level.world->takeWeaponSounds()) {
  if (e.kind == game::GameWorld::WeaponSoundEvent::Fire) { ++fires; if (reloads) ++firesAfterReload; }
  if (e.kind == game::GameWorld::WeaponSoundEvent::Reload) ++reloads;
 }
 std::fprintf(stderr, "ground cannon burst: %d fire events, %d reloads, %d fires after the reload\n", fires, reloads, firesAfterReload);
 CHECK(fires == 10 && reloads == 1 && firesAfterReload == 0);
}

TEST(Titan_VehicleSeatHudUsesAuthoredIconOffsets)
{
 const char* dir = std::getenv("BF2142_GAME_DIR");
 if (!dir) return;
 for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
  if (!test::runs(mod)) continue;
  TitanLevel level(dir, "Minsk", 48, true, mod);
  CHECK(level.loaded);
  if (!level.loaded) continue;
  hud::HudManager hud([&](const std::string& path, std::string& text) {
   std::vector<uint8_t> bytes;
   if (!level.files.readFile(path, bytes)) return false;
   text.assign(bytes.begin(), bytes.end()); return true;
  });
  hud::registerHudConsoleMethods(level.console, hud);
  level.console.setScriptOutput(false, false);
  std::string out;
  CHECK(level.console.run("Menu/HUD/HudSetup/HudSetupMain.con", {}, out));
  hud.set("ShowIngameHud", 1); hud.set("ShowSoldierHud", 1); hud.set("ShowVehicleHud", 1);
  hud.set("VehicleIconShow", 1); hud.set("MenuBackgroundAlpha", 1);
  hud.setString("VehicleIconPathString", "test_vehicle_silhouette.tga");
  for (const char* name : {"eu_titan_playtest", "as_titan_playtest", "eu_tank", "eu_apc", "as_fav", "us_ag"}) {
   auto* t = level.templates.find(name);
   CHECK(t != nullptr);
   if (!t) continue;
   auto* o = level.objects.create(t, {});
   const auto seats = level.world->vehicleSeats(o->id());
   menu::VehicleHudInput input; input.vehicle = t;
   for (const auto& seat : seats) {
    menu::SeatDot dot;
    const auto* st = level.templates.find(seat.name);
    const std::string pos = menu::hudSetting(st, "vehicleHud.vehicleIconPos");
    if (std::sscanf(pos.c_str(), "%f/%f", &dot.x, &dot.y) == 2) dot.state = 4;
    input.seats.push_back(dot);
   }
   menu::VehicleHud vehicleHud;
   vehicleHud.update(hud, input);
   const auto quads = hud.frame(0);
   const hud::HudQuad* icon = nullptr;
   std::vector<const hud::HudQuad*> dots;
   for (const auto& q : quads) {
    if (q.texture.find("test_vehicle_silhouette") != std::string::npos) icon = &q;
    if (q.texture.find("vehiclePositionEmpty") != std::string::npos) dots.push_back(&q);
   }
   CHECK(icon != nullptr);
   size_t expected = 0;
   for (const auto& dot : input.seats) {
    if (!dot.state || (dot.x == 0 && dot.y == 0)) continue;
    CHECK(expected < dots.size());
    if (icon && expected < dots.size()) {
     CHECK(std::fabs(dots[expected]->x0 - (icon->x0 - 1 + dot.x)) < 0.01f);
     CHECK(std::fabs(dots[expected]->y0 - (icon->y0 + dot.y)) < 0.01f);
     CHECK(std::fabs(dots[expected]->x1 - dots[expected]->x0 - 8) < 0.01f);
     CHECK(std::fabs(dots[expected]->y1 - dots[expected]->y0 - 8) < 0.01f);
    }
    ++expected;
   }
   std::fprintf(stderr, "seat HUD %s %s: %zu authored seats, %zu drawn dots\n", mod, name, expected, dots.size());
   CHECK(expected >= 2 && expected == dots.size());
  }
 }
}

// The hit indicator's HUD node (GenericVehicleHitIndicator, under VehicleHuds,
// driven by HitIndicatorIconShow / HitIndicatorIconAlpha) is drawn on the
// page a Titan AA and ground-cannon seat shows, in both mods.
TEST(Titan_GunSeatHudDrawsTheHitIndicator)
{
 const char* dir = std::getenv("BF2142_GAME_DIR");
 if (!dir) return;
 for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
  if (!test::runs(mod)) continue;
  TitanLevel level(dir, "Minsk", 48, true, mod);
  CHECK(level.loaded);
  if (!level.loaded) continue;
  hud::HudManager hud([&](const std::string& path, std::string& text) {
   std::vector<uint8_t> bytes;
   if (!level.files.readFile(path, bytes)) return false;
   text.assign(bytes.begin(), bytes.end()); return true;
  });
  hud::registerHudConsoleMethods(level.console, hud);
  level.console.setScriptOutput(false, false);
  std::string out;
  CHECK(level.console.run("Menu/HUD/HudSetup/HudSetupMain.con", {}, out));
  hud.set("ShowIngameHud", 1); hud.set("ShowSoldierHud", 1); hud.set("ShowVehicleHud", 1); hud.set("InVehicle", 1);
  hud.set("VehicleIconShow", 1); hud.set("AffectedByEMPShow", 1); hud.set("IsSpectator", 0);
  hud.set("MenuBackgroundAlpha", 1);
  const auto hits = [&](float alpha) {
   hud.set("CrosshairIconShow", 1);
   hud.set("HitIndicatorIconAlpha", alpha);
   hud.set("HitIndicatorIconShow", alpha != 0 ? 1 : 0);
   int n = 0;
   for (int warm = 0; warm < 30; ++warm) hud.frame(1 / 30.0f);
   for (const auto& q : hud.frame(0)) {
    if (q.texture.find("Hit") != std::string::npos || q.texture.find("hit_Indicator") != std::string::npos) ++n;
   }
   return n;
  };
  const auto seats = level.world->vehicleSeats(level.world->titanOf(2));
  int checked = 0;
  for (const auto& seat : seats) {
   if (seat.name.find("aacannon") == std::string::npos && seat.name.find("groundcanone3") == std::string::npos) continue;
   menu::VehicleGuiInput gui;
   gui.controlled = level.templates.find(seat.name);
   gui.weapon = level.templates.find(seat.weapons.front().weapon);
   const int index = menu::vehicleGuiIndex(gui);
   hud.set("GuiIndex", static_cast<float>(index));
   const int shown = hits(1.0f), hidden = hits(0.0f);
   std::fprintf(stderr, "  hit indicator HUD %s %s gui %d: %d drawn at alpha 1, %d at 0\n", mod, seat.name.c_str(), index, shown, hidden);
   CHECK(index == 94 || index == 95);
   CHECK(shown > 0 && hidden == 0);
   ++checked;
  }
  CHECK(checked == 6);
 }
}

// Collision and damage are separate: friendly fire settings must not remove
// the Titan's projectile faces. Exercise the installed stationary AA rounds
// against both teams' actual Titans, including the approach from below.
TEST(Titan_StationaryAARoundsMeetFriendlyAndEnemyTitan)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		TitanLevel level(gameDir, "Sidi_Power_Plant", 48, true, mod);
		CHECK(level.loaded);
		if (!level.loaded) continue;
		for (int team = 1; team <= 2; ++team) {
			const auto* found = level.titan(team);
			CHECK(found != nullptr);
			if (!found) continue;
			const auto titan = *found;
			const auto parts = level.world->titanParts(team);
			for (int shooterTeam : {team, 3 - team}) {
				const int shooter = level.world->addPlayer("AA test", shooterTeam, true);
				for (const char* round : {"static_aa_cannon_Projectile", "static_aa_missile_projectile"}) {
					for (int direction : {-1, 1}) {
						const auto from = titan.position + physics::Vec3 {0, direction * 60.0f, 0};
						const size_t before = level.world->impacts().size();
						CHECK(level.world->launchProjectile(round, from, {0, -direction * 300.0f, 0}, shooter));
						level.run(0.4f);
						const auto& impacts = level.world->impacts();
						bool hit = false;
						for (size_t i = before; i < impacts.size(); ++i) {
							const uint32_t object = impacts[i].object;
							hit |= object == titan.object || std::any_of(parts.begin(), parts.end(),
								[object](const auto& part) { return part.id == object; });
						}
						std::fprintf(stderr, "  %s titan=%d shooter=%d round=%s approach=%s impact=%d\n",
							mod, team, shooterTeam, round, direction < 0 ? "below" : "above", hit);
						CHECK(hit);
					}
				}
			}
		}
	}
}

TEST(Titan_FriendlyStationaryAAGunFiresAtTitan)
{
	REMASTER_ONLY();
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (bool missile : {false, true}) {
		TitanLevel level(gameDir, "Sidi_Power_Plant", 48, true, "mods/Project_Remaster_v17_Final");
		CHECK(level.loaded);
		if (!level.loaded) return;
		const auto titan = *level.titan(2);
		auto* aaTemplate = level.templates.find("static_aa");
		CHECK(aaTemplate != nullptr);
		if (!aaTemplate) return;
		const auto pos = titan.position + physics::Vec3 {0, -40, -80};
		auto* gun = level.objects.create(aaTemplate, {pos.x, pos.y, pos.z});
		gun->setTeam(2);
		const uint32_t gunId = gun->id();
		level.run(0.2f);
		const int player = level.world->addPlayer("AA gunner", 2, false);
		CHECK(level.world->spawnSoldier(player));
		game::GameWorld::PlayerInfo info;
		level.world->playerInfo(player, info);
		bool entered = false;
		for (float r : {0.0f, 1.5f, 3.0f, 4.5f}) {
			for (int k = 0; k < 8 && !entered; ++k) {
				const float a = k * 0.785398f;
				level.world->setSoldierPosition(info.soldier, pos + physics::Vec3 {r * std::sin(a), 0, r * std::cos(a)});
				game::SoldierInput input;
				input.use = true;
				level.world->setInput(player, input);
				level.run(0.067f);
				level.world->setInput(player, {});
				level.run(0.067f);
				level.world->playerInfo(player, info);
				entered = info.vehicle == gunId;
			}
			if (entered) break;
		}
		CHECK(entered);
		if (!entered) return;
		game::SoldierInput input;
		input.aimPitch = 27;
		level.world->setInput(player, input);
		level.run(2.0f);
		{
			const auto before = level.world->impacts().size();
			input.fire = !missile;
			input.altFire = missile;
			level.world->setInput(player, input);
			level.run(1.0f);
			level.world->setInput(player, {});
			level.run(2.0f);
			bool hit = false;
			const auto parts = level.world->titanParts(2);
			const auto& impacts = level.world->impacts();
			for (size_t i = before; i < impacts.size(); ++i) {
				const auto object = impacts[i].object;
				hit |= object == titan.object || std::any_of(parts.begin(), parts.end(), [object](const auto& part) { return part.id == object; });
			}
			std::fprintf(stderr, "  stationary AA %s Titan impact=%d\n", missile ? "missile" : "cannon", hit);
			CHECK(hit);
		}
	}
}

TEST(Titan_FriendlyWalkerAAGunOnSuez)
{
	REMASTER_ONLY();
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	const bool crowded = std::getenv("BF2142_TITAN_CROWD_TEST") != nullptr;
	for (bool alt : {false, true}) for (bool down : {false, true}) {
		geom::GeometryTemplateManager geometries;
		TitanLevel level(gameDir, "Suez_Canal", 48, false, "mods/Project_Remaster_v17_Final", crowded, &geometries);
		CHECK(level.loaded);
		if (!level.loaded) return;
		// Aimed shots: the launcher's own spread (minDev 10) can carry a missile past the hull from here.
		for (const char* gun : {"us_heavy_mech_AAcannon_barrel", "us_heavy_mech_AA_Launcher"}) {
			auto* firearm = level.templates.find(gun);
			CHECK(firearm != nullptr);
			if (!firearm) return;
			firearm->settings()["deviation.minDev"] = "0";
		}
		level.world->startRound(); // (reads the vehicles' weapons)
		level.run(0.1f);
		const auto titan = *level.titan(2);
		if (down) { level.world->setHitPoints(titan.object, titan.maxHitPoints * 0.59f); level.run(0.5f); }
		auto* vehicle = level.templates.find("us_heavy_mech");
		CHECK(vehicle != nullptr);
		if (!vehicle) return;
		physics::Vec3 pos = titan.position + physics::Vec3 {0, 0, -100};
		pos.y = level.world->terrainHeight(pos.x, pos.z) + 3;
		auto* made = level.objects.create(vehicle, {pos.x, pos.y, pos.z});
		made->setTeam(2);
		const uint32_t walker = made->id();
		level.run(2);
		game::BotManager bots(*level.world, {});
		if (crowded) {
			for (int i = 0; i < 43; ++i) {
				const int bot = level.world->addPlayer("Crowd", i % 2 + 1, true);
				CHECK(level.world->spawnSoldier(bot));
			}
			level.afterTick = [&bots] { bots.update(1.0f / 30); };
		}
		const int player = level.world->addPlayer("Walker gunner", 2, false);
		CHECK(level.world->spawnSoldier(player));
		game::GameWorld::PlayerInfo info;
		level.world->playerInfo(player, info);
		bool entered = false;
		for (float r : {0.0f, 2.0f, 4.0f, 6.0f}) {
			for (int k = 0; k < 8 && !entered; ++k) {
				const float a = k * 0.785398f;
				const auto p = level.objects.find(walker)->position();
				level.world->setSoldierPosition(info.soldier, {p.x + r * std::sin(a), p.y, p.z + r * std::cos(a)});
				game::SoldierInput input;
				input.use = true;
				level.world->setInput(player, input);
				level.run(0.067f);
				level.world->setInput(player, {});
				level.run(0.067f);
				level.world->playerInfo(player, info);
				entered = info.vehicle == walker;
			}
			if (entered) break;
		}
		CHECK(entered);
		if (!entered) continue;
		game::SoldierInput input;
		input.switchSeat = 2;
		level.world->setInput(player, input);
		level.run(0.067f);
		level.world->playerInfo(player, info);
		CHECK(info.seat == 1);
		input = {};
		const auto p = level.objects.find(walker)->position();
		// The bundles turn at their own speeds (stepGunner): lead the gun up.
		float look = 0;
		seataim::steerGun([&](const game::SoldierInput& in) { level.world->setInput(player, in); level.run(1.0f / 30); },
			[&](float& y, float& pitch) { level.world->gunAim(walker, 1, y, pitch); }, look, NAN,
			std::atan2(titan.position.y - p.y, titan.position.z - p.z) * 57.29578f);
		input.aimPitch = look;
		input.fire = !alt;
		input.altFire = alt;
		level.world->setInput(player, input);
		level.run(1.0f / 30);
		uint64_t serial = 0;
		for (const auto& shot : level.world->projectiles()) {
			if (shot.player == player && shot.settings) {
				serial = shot.serial;
				CHECK(shot.settings->name == (alt ? "us_heavy_mech_AA_missile" : "us_heavy_mech_AAcannon_Projectile"));
			}
		}
		CHECK(serial != 0);
		level.world->setInput(player, {});
		const auto parts = level.world->titanParts(2);
		size_t previous = level.world->impacts().size();
		bool hit = false, removed = false;
		for (int tick = 0; tick < 90 && !hit; ++tick) {
			level.run(1.0f / 30);
			const auto& impacts = level.world->impacts();
			for (size_t i = previous; i < impacts.size(); ++i) {
				const auto object = impacts[i].object;
				hit |= object == titan.object || std::any_of(parts.begin(), parts.end(),
					[object](const auto& part) { return part.id == object; });
			}
			previous = impacts.size();
			if (hit) removed = std::none_of(level.world->projectiles().begin(), level.world->projectiles().end(),
				[serial](const auto& shot) { return shot.serial == serial; });
		}
		std::fprintf(stderr, "  walker %s shield=%s Titan impact=%d projectile removed=%d\n",
			alt ? "missile" : "cannon", down ? "down" : "up", hit, removed);
		CHECK(hit && removed);
	}
}

// Titans have their own simulation, but must still reach the shared map
// vehicle pass; a spawn selector alone does not draw their silhouette.
TEST(Titan_MapListIncludesAuthoredSilhouette)
{
 const char* dir = std::getenv("BF2142_GAME_DIR");
 if (!dir) return;
 for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
  if (!test::runs(mod)) continue;
  TitanLevel level(dir, "Suez_Canal", 48, true, mod);
  CHECK(level.loaded);
  if (!level.loaded) continue;
  level.files.setMountingAllowed(true);
  std::string out;
  CHECK(level.console.run("ClientArchives.con", {}, out));
  level.files.setMountingAllowed(false);
  const auto extra = level.world->mapObjects();
  auto all = level.world->vehicleList();
  all.insert(all.end(), extra.begin(), extra.end());
  CHECK(level.world->titans().size() == 2);
  for (const auto& titan : level.world->titans()) {
   CHECK(std::count_if(all.begin(), all.end(), [&](const auto& v) { return v.object == titan.object; }) == 1);
   const auto it = std::find_if(all.begin(), all.end(), [&](const auto& v) { return v.object == titan.object; });
   if (it == all.end()) continue;
   const auto* object = level.objects.find(titan.object);
   CHECK(object && object->objectTemplate());
   if (!object || !object->objectTemplate()) continue;
   menu::VehicleMarker marker;
   CHECK(menu::vehicleMarker(*object->objectTemplate(), menu::MapRelation::Friendly, false, false, marker));
   CHECK(marker.texture.find("mini_titan.tga") != std::string::npos);
   CHECK(marker.width == 20 && marker.height == 35);
   CHECK(marker.offsetX == 0 && marker.offsetY == 8);
   CHECK(it->position.x == titan.position.x && it->position.z == titan.position.z);
   CHECK(it->yaw == object->rotation().x);
   std::vector<uint8_t> bytes;
   CHECK(level.files.readFile("Menu/HUD/Texture/" + marker.texture, bytes));
   CHECK(!bytes.empty());
  }
 }
}

TEST(Titan_MapFootprintContainsParkedGunship)
{
	const char* dir = std::getenv("BF2142_GAME_DIR");
	if (!dir) return;
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		const char* name = std::string(mod) == "mods/bf2142" ? "Suez_Canal" : "Bridge_at_Remagen";
		TitanLevel level(dir, name, 48, true, mod);
		CHECK(level.loaded);
		if (!level.loaded) continue;
		level.run(3);
		const auto vehicles = level.world->vehicleList();
		for (const auto& titan : level.world->titans()) {
			const auto* object = level.objects.find(titan.object);
			CHECK(object && object->objectTemplate());
			if (!object || !object->objectTemplate()) continue;
			const auto gunship = std::find_if(vehicles.begin(), vehicles.end(), [&](const auto& v) {
				const auto* aircraft = level.objects.find(v.object);
				const auto* t = aircraft ? aircraft->objectTemplate() : nullptr;
				return t && t->name() == (titan.team == 1 ? "as_ag" : "us_ag");
			});
			CHECK(gunship != vehicles.end());
			if (gunship == vehicles.end()) continue;
			for (const bool full : {false, true}) {
				for (const bool inside : {false, true}) {
					Console console;
					hud::HudManager manager(nullptr);
					hud::registerHudConsoleMethods(console, manager);
					std::string out;
					for (const char* line : {
							 // SpawnInterface/HudElementsMap.con's geometry (both mods).
							 "hudBuilder.createMapNode Global Minimap",
							 "hudBuilder.setMaxiPos -122/-271",
							 "hudBuilder.setMaxiSize 512/512",
							 "hudBuilder.setMiniPos 245/-291",
							 "hudBuilder.setMiniSize 146/146",
							 "hudBuilder.setNodeLogicShowVariable NOT AffectedByEMPShow 1",
						 }) {
						CHECK(console.execute(line, out) == ConsoleResult::Ok);
					}
					const auto* ground = level.heightmaps.primary();
					manager.setMap("map.dds", ground->originX(), ground->originZ(), ground->worldWidth(), ground->worldDepth());
					manager.setMapFocus(titan.position.x, titan.position.z);
					manager.setMapArea(titan.position.x - 256, titan.position.z - 256,
						titan.position.x + 256, titan.position.z + 256);
					manager.setMapInVehicle(true);
					manager.setMapZoom(1);
					manager.set("MapFullSize", full ? 1 : 0);
					menu::VehicleMarker look;
					CHECK(menu::vehicleMarker(*object->objectTemplate(), menu::MapRelation::Friendly, inside, false, look));
					hud::HudManager::MapMarker icon {look.texture, titan.position.x, titan.position.z, look.width, object->rotation().x};
					icon.height = look.height;
					icon.offsetX = look.offsetX;
					icon.offsetY = look.offsetY;
					icon.zoomWithMap = menu::mapIcons(*object->objectTemplate()).zoomOnMinimap;
					manager.setMapMarkers({icon, {"gunship.dds", gunship->position.x, gunship->position.z, 16}});
					const auto quads = manager.frame(0);
					CHECK(quads.size() == 3);
					if (quads.size() != 3) continue;
					const auto& ship = quads[1];
					const auto& aircraft = quads[2];
					const float angle = -ship.rotation * 3.14159265f / 180;
					const float dx = (aircraft.x0 + aircraft.x1) / 2 - ship.pivot[0];
					const float dy = (aircraft.y0 + aircraft.y1) / 2 - ship.pivot[1];
					const float x = ship.pivot[0] + dx * std::cos(angle) - dy * std::sin(angle);
					const float y = ship.pivot[1] + dx * std::sin(angle) + dy * std::cos(angle);
					CHECK(x >= ship.x0 && x <= ship.x1 && y >= ship.y0 && y <= ship.y1);
				}
			}
		}
	}
}

// The local map follows the active gun camera, including each seat's
// authored mounting direction, instead of the Titan root's fixed yaw.
TEST(Titan_GunMinimapHeadingFollowsCamera)
{
 const char* dir = std::getenv("BF2142_GAME_DIR");
 if (!dir) return;
 for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
  if (!test::runs(mod)) continue;
  for (int team : {1, 2}) {
   TitanLevel level(dir, "Suez_Canal", 48, true, mod);
   CHECK(level.loaded); if (!level.loaded) continue;
   const int player = level.world->joinPlayer(team);
   CHECK(level.world->spawnSoldier(player));
   game::GameWorld::PlayerInfo info;
   CHECK(level.world->playerInfo(player, info));
   const auto* titan = level.titan(team);
   CHECK(titan); if (!titan) continue;
   anim::AnimationSystems systems(nullptr);
   PlayerCamera camera(*level.world, systems, nullptr);
   float heading = 123;
   CHECK(!camera.seatMapHeading(heading)); // on-foot fallback
   CHECK(heading == 123);
   CHECK(level.world->setSoldierPosition(info.soldier, titan->position));
   physics::Vec3 entry; float radius = 0; int seat = -1;
   CHECK(level.world->titanGunEntry(player, entry, radius, seat));
   CHECK(level.world->setSoldierPosition(info.soldier, entry - physics::Vec3 {0, 1, 0}));
   game::SoldierInput input; input.use = true;
   level.world->setInput(player, input); level.run(.1f);
   const auto seats = level.world->vehicleSeats(titan->object);
   CHECK(seats.size() == 8);
   int differentFromHull = 0;
   for (size_t i = 0; i < seats.size(); ++i) {
    if (seats[i].podLauncher) continue;
    input = {}; input.switchSeat = static_cast<int>(i) + 1;
    level.world->setInput(player, input); level.run(.1f);
    float first = 0;
    for (int step = 0; step < 2; ++step) {
     input = {}; input.turn = step ? 15 : -15; input.aimPitch = -20;
     level.world->setInput(player, input); level.run(.1f);
     camera.tick(1 / 30.0f);
     CHECK(level.world->playerInfo(player, info));
     CHECK(info.vehicle == titan->object && info.seat == static_cast<int>(i));
     PlayerCamera::View eye; CHECK(camera.view(eye, 16.0f / 9));
     CHECK(camera.seatMapHeading(heading));
     CHECK(std::fabs(std::remainder(heading - eye.yaw * 180 / 3.14159265f, 360.0f)) < .001f);
     if (std::fabs(std::remainder(heading - info.yaw, 360.0f)) > 1) ++differentFromHull;
     if (!step) first = heading;
     else CHECK(std::fabs(std::remainder(heading - first, 360.0f)) > .1f);
    }
   }
   CHECK(differentFromHull > 0);
  }
 }
}

TEST(Titan_PodSeatEntersAimsAndFires)
{
	const char* dir = std::getenv("BF2142_GAME_DIR");
	if (!dir) return;
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		for (int team : {1, 2}) {
		 for (float side : {-30.0f, 30.0f}) {
			TitanLevel level(dir, "Suez_Canal", 48, true, mod);
			CHECK(level.loaded);
			if (!level.loaded) continue;
			CHECK(level.world->spawnPlayer(team) != nullptr);
			const int player = level.world->localPlayer();
			game::GameWorld::PlayerInfo info;
			CHECK(level.world->playerInfo(player, info));
			const auto* titan = level.titan(team);
			CHECK(titan != nullptr);
			if (!titan) continue;
			const auto* titanRoot = level.objects.find(titan->object);
			CHECK(titanRoot != nullptr);
			if (!titanRoot) continue;
			const auto hullTurn = physics::Mat3::fromYawPitchRoll({titanRoot->rotation().x, titanRoot->rotation().y, titanRoot->rotation().z});
			CHECK(level.world->setSoldierPosition(info.soldier, titan->position + hullTurn.transform({side, 10, 0})));
			physics::Vec3 entry;
			float radius = 0;
			CHECK(level.world->titanPodEntry(player, entry, radius));
			CHECK(level.world->setSoldierPosition(info.soldier, entry - physics::Vec3 {0, 1, 0}));
			game::SoldierInput input;
			input.use = true;
			level.world->setInput(player, input);
			level.run(0.1f);
			CHECK(level.world->playerInfo(player, info));
			CHECK(info.vehicle == titan->object && info.seat >= 0);
			CHECK(!level.world->ridingPod(player) && level.world->pods().empty());
			const auto seats = level.world->vehicleSeats(info.vehicle);
			if (info.seat < 0 || static_cast<size_t>(info.seat) >= seats.size()) continue;
			const auto seat = seats[info.seat];
			CHECK(seat.podLauncher && !seat.camera.empty());
			CHECK(!seat.kitWeapon()); // its own launcher and camera, not the soldier's gun
			// An occupied array cannot accept a second soldier.
			const int other = level.world->addPlayer("Other pod rider", team, false);
			CHECK(level.world->spawnSoldier(other));
			game::GameWorld::PlayerInfo otherInfo;
			CHECK(level.world->playerInfo(other, otherInfo));
			CHECK(level.world->setSoldierPosition(otherInfo.soldier, entry - physics::Vec3 {0, 1, 0}));
			level.world->setInput(other, input);
			level.run(0.1f);
			CHECK(level.world->playerInfo(other, otherInfo));
			CHECK(otherInfo.vehicle == 0);
			// Release E, then use it again to leave without launching.
			level.world->setInput(player, {}); level.run(0.1f);
			level.world->setInput(player, input); level.run(0.1f);
			CHECK(level.world->playerInfo(player, info) && info.vehicle == 0);
			CHECK(level.world->pods().empty());
			CHECK(level.world->setSoldierPosition(info.soldier, entry - physics::Vec3 {0, 1, 0}));
			level.world->setInput(player, {}); level.run(0.1f);
			level.world->setInput(player, input); level.run(0.1f);
			CHECK(level.world->playerInfo(player, info) && info.vehicle == titan->object);
			anim::AnimationSystems systems(nullptr);
			PlayerCamera camera(*level.world, systems, nullptr);
			camera.tick(1 / 30.0f);
			PlayerCamera::View before, after;
			CHECK(camera.view(before, 16.0f / 9));
			// The launcher's bundle turns at its own speed (stepGunner): hold the turn.
			input = {}; input.turn = 15; input.aimPitch = -30;
			for (int tick = 0; tick < 15; ++tick) {
				level.world->setInput(player, input);
				level.run(1 / 30.0f);
			}
			camera.tick(1 / 30.0f);
			CHECK(camera.view(after, 16.0f / 9));
			CHECK(std::fabs(std::remainder(after.yaw - before.yaw, 6.2831853f)) > 0.1f);
			CHECK(level.world->pods().empty());
			float aimYaw = 0, aimPitch = 0;
			CHECK(level.world->gunAim(info.vehicle, info.seat, aimYaw, aimPitch));
			const auto* hull = level.objects.find(info.vehicle);
			const float radians = (aimYaw + (hull ? hull->rotation().x : 0)) * 3.14159265f / 180;
			// Authored launcher elevation stays 40 degrees; mouse yaw selects heading.
			const physics::Vec3 expected {std::sin(radians) * std::cos(0.6981317f), std::sin(0.6981317f), std::cos(radians) * std::cos(0.6981317f)};
			// One team uses primary fire, the other alternate fire.
			input = {}; input.fire = team == 1; input.altFire = team == 2;
			level.world->setInput(player, input);
			level.world->tick(1 / 30.0f);
			CHECK(level.world->ridingPod(player));
			camera.tick(1 / 30.0f);
			PlayerCamera::View podView;
			CHECK(camera.view(podView, 16.0f / 9));
			CHECK(std::none_of(level.world->projectiles().begin(), level.world->projectiles().end(), [](const auto& p) {
				return p.settings && p.settings->name == "eu_pod0";
			}));
			const auto pods = level.world->pods();
			CHECK(pods.size() == 1);
			if (pods.size() == 1) {
				const auto podSeats = level.world->vehicleSeats(pods.front().object);
				CHECK(podSeats.size() == 1 && !podSeats.front().cameras.empty());
				const auto v = pods[0].velocity;
				const float speed = std::sqrt(physics::lengthSquared(v));
				CHECK(speed > 90);
				CHECK(physics::dot(v * (1 / speed), expected) > 0.99f);
			}
		 }
		}
	}
}

#ifdef BF2142_RENDER_TESTS
TEST(Titan_PodStrafeStaysScreenRelativeAfterTurning)
{
	const char* dir = std::getenv("BF2142_GAME_DIR");
	if (!dir) return;
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		// Coasting, A, D, S, W: retail's ForceObjects (0x0062c920) push force x
		// input, clamped to +-maxForceOnObject, so S's -1 on eu_pod_FOFWD
		// (35 / 35) thrusts the pod backwards along its own hull.
		const float inputs[5][2] = {{0, 0}, {-1, 0}, {1, 0}, {0, -1}, {0, 1}};
		physics::Vec3 velocity[5], right, ahead;
		int trial = 0;
		for (const auto& [strafe, throttle] : inputs) {
			TitanLevel level(dir, "Suez_Canal", 48, true, mod);
			CHECK(level.loaded);
			if (!level.loaded) return;
			CHECK(level.world->spawnPlayer(1) != nullptr);
			const int player = level.world->localPlayer();
			game::GameWorld::PlayerInfo me;
			CHECK(level.world->playerInfo(player, me));
			const auto* titan = level.titan(1);
			CHECK(titan);
			if (!titan) return;
			CHECK(level.world->setSoldierPosition(me.soldier, titan->position + physics::Vec3 {30, 10, 0}));
			physics::Vec3 entry;
			float radius = 0;
			CHECK(level.world->titanPodEntry(player, entry, radius));
			CHECK(level.world->setSoldierPosition(me.soldier, entry - physics::Vec3 {0, 1, 0}));
			game::SoldierInput input;
			input.use = true;
			level.world->setInput(player, input);
			level.run(0.1f);
			level.world->setInput(player, {});
			CHECK(level.world->launchPod(player));
			CHECK(level.world->pods().size() == 1);
			if (level.world->pods().size() != 1) return;
			const uint32_t pod = level.world->pods().front().object;
			const float launchYaw = level.objects.find(pod)->rotation().x;
			CHECK(level.world->setBodyVelocity(pod, {0, 15, 0}));
			for (int tick = 0; tick < 30; ++tick) {
				input = {};
				input.turn = 5;
				input.aimPitch = 2.5f * (tick + 1);
				level.world->setInput(player, input);
				level.run(1 / 30.0f);
			}
			CHECK(std::fabs(std::remainder(level.objects.find(pod)->rotation().x - launchYaw, 360.0f)) > 1);
			world::Vec3 offset, mountTurn;
			CHECK(level.world->partPose(pod, "eu_pod_CameraMount", offset, mountTurn));
			CHECK(mountTurn.y < -1);
			anim::AnimationSystems systems(nullptr);
			PlayerCamera camera(*level.world, systems, nullptr);
			camera.tick(1 / 30.0f);
			PlayerCamera::View eye;
			CHECK(camera.view(eye, 16.0f / 9));
			if (!camera.view(eye, 16.0f / 9)) return;
			render::Camera rendered;
			rendered.position = {eye.position[0], eye.position[1], eye.position[2]};
			rendered.yaw = eye.yaw; rendered.pitch = eye.pitch; rendered.roll = eye.roll;
			const auto screen = rendered.view();
			if (trial == 0) {
				right = {screen.at(0, 0), screen.at(1, 0), screen.at(2, 0)};
				const world::Vec3 hull = level.objects.find(pod)->rotation();
				ahead = physics::Mat3::fromYawPitchRoll({hull.x, hull.y, hull.z}).rows[2];
			}
			input.turn = 0;
			input.strafe = strafe;
			input.throttle = throttle;
			level.world->setInput(player, input);
			level.run(0.1f);
			CHECK(level.world->ridingPod(player) && level.world->pods().size() == 1);
			if (level.world->pods().size() != 1) return;
			velocity[trial++] = level.world->pods().front().velocity;
		}
		const float left = physics::dot(velocity[1] - velocity[0], right);
		const float rightward = physics::dot(velocity[2] - velocity[0], right);
		const float back = physics::dot(velocity[3] - velocity[0], ahead);
		const float forward = physics::dot(velocity[4] - velocity[0], ahead);
		std::fprintf(stderr, "  %s: A %.3f, D %.3f m/s along screen-right; S %.3f, W %.3f along the hull's forward\n",
			mod, left, rightward, back, forward);
		CHECK(left < -0.5f);
		CHECK(rightward > 0.5f);
		CHECK(back < -0.5f);
		CHECK(forward > 0.5f);
	}
}
#endif

// Standing still on a moving Titan's deck: the soldier moves with it (its
// measured velocity is the deck's) but its animations see no movement, as
// the walker's input takes the floor's velocity off (0x0063ce30).
TEST(Titan_SoldierStandingOnAMovingDeckDoesNotWalk)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Minsk", 48);
	if (!level.loaded) {
		return;
	}
	CHECK(level.world->moveTitan(1, 300, -200) == game::GameWorld::TitanMove::Accepted);
	level.run(20);
	const auto pac = *level.titan(1);
	const world::Object* titan = level.objects.find(pac.object);
	const physics::Mat3 turn = physics::Mat3::fromYawPitchRoll({titan->rotation().x, titan->rotation().y, titan->rotation().z});
	CHECK(level.world->spawnPlayer(1) != nullptr);
	const int me = level.world->localPlayer();
	game::GameWorld::PlayerInfo info;
	level.world->playerInfo(me, info);
	CHECK(level.world->setSoldierPosition(info.soldier, pac.position + turn.transform({0, 11.5f, -40})));
	level.run(2);
	float carried = 0, animated = 0;
	for (int i = 0; i < 90; ++i) {
		level.run(1 / 30.0f);
		const physics::SoldierBody* body = level.world->soldierBody(me);
		CHECK(body != nullptr);
		if (!body) {
			break;
		}
		carried = std::max(carried, std::sqrt(physics::lengthSquared(body->measuredVelocity)));
		animated = std::max(animated, std::sqrt(physics::lengthSquared(body->animationVelocity())));
	}
	std::fprintf(stderr, "  on the moving deck: measured %.3f m/s, animation %.3f m/s\n", carried, animated);
	CHECK(carried > 0.2f); // it rides along
	CHECK(animated < 0.1f); // and stands
}

// A console's and the core's automatic radio (Radio.friendlyDestroyedMessage /
// enemyDestroyedMessage, 0x00656d10): Betty to the Titan's team, the commander
// to the attackers.
TEST(Titan_ConsoleDestroyedRadio)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Minsk", 48);
	if (!level.loaded) {
		return;
	}
	sound::SoundManager manager {nullptr, level.templates};
	sound::GameSounds sounds {manager};
	// The voice table's pairs (VoiceMessages_AutomaticallyTriggered.con):
	// outside the commander reads it, inside one's own Titan ("_inside") Betty.
	sound::VoiceMessages voices {manager};
	voices.reset("English", "English");
	voices.addRadioFilter("commander", "Sound/VO/Activate_radio.wav");
	for (const char* letter : {"a", "b", "c", "d"}) {
		const std::string bb = std::string("AUTO_TITAN_BB_consoledestroyed") + letter;
		voices.addMessage(bb);
		voices.addRadioVoice("commander", "commander/filter/AUTO_TITAN_C_consoledestroyed" + std::string(letter) + ".ogg", bb);
		voices.addMessage(bb + "_inside");
		voices.addRadioVoice("commander", "betty/filter/" + bb + ".ogg", bb);
	}
	voices.build();
	std::vector<std::string> played;
	voices.onPlay = [&](const std::string& file, bool) { played.push_back(file); };
	GameAudio audio(*level.world, level.objects, level.templates, manager, sounds, &voices);
	const int attacker = level.world->addPlayer("Eu", 2, true);
	uint32_t console = 0;
	physics::Vec3 inside;
	for (const auto& part : level.world->titanParts(1)) {
		if (part.kind == game::GameWorld::TitanPartInfo::Console && !console) {
			console = part.id;
			inside = part.position + physics::Vec3 {0, 0.5f, 0};
		}
	}
	CHECK(console != 0);
	const world::Object* me = level.world->spawnPlayer(1);
	CHECK(me != nullptr);
	if (!me) {
		return;
	}
	CHECK(level.world->setSoldierPosition(me->id(), inside));
	for (int i = 0; i < 70; ++i) {
		level.world->tick(1 / 30.0f);
		audio.autoRadio();
	}
	level.world->applyDamage(console, 1e6f, attacker);
	std::vector<std::pair<int, std::string>> sent;
	for (int i = 0; i < 70 && sent.empty(); ++i) {
		level.world->tick(1 / 30.0f);
		sent = audio.autoRadio();
	}
	for (const auto& s : sent) {
		std::fprintf(stderr, "  radio to %d: %s\n", s.first, s.second.c_str());
	}
	audio.tick({});
	CHECK(audio.listenerState().insideTitan && audio.listenerState().insideTitanTeam == 1);
	CHECK(!played.empty() && played.back().find("betty/filter/AUTO_TITAN_BB_consoledestroyed") != std::string::npos);
	CHECK(sent.size() == 2 && sent[0].first == 1 && sent[0].second.rfind("AUTO_TITAN_BB_consoledestroyed", 0) == 0
		&& sent[1].first == 2 && sent[1].second.rfind("AUTO_TITAN_C_consoledestroyed", 0) == 0);
}


// From a Titan gun's seat, the cockpit geometry (0x00612880) is that gun's
// alone: the Titan's other guns keep their exterior geometry.
TEST(Titan_GunSeatCockpitLeavesTheOtherGuns)
{
	REMASTER_ONLY();
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	TitanLevel level(gameDir, "Minsk", 48, true, "mods/Project_Remaster_v17_Final");
	CHECK(level.loaded);
	if (!level.loaded) return;
	const int team = 2;
	CHECK(level.world->spawnPlayer(team) != nullptr);
	const int player = level.world->localPlayer();
	game::GameWorld::PlayerInfo info;
	CHECK(level.world->playerInfo(player, info));
	const auto* titan = level.titan(team);
	if (!titan) { CHECK(titan); return; }
	CHECK(level.world->setSoldierPosition(info.soldier, titan->position + physics::Vec3 {0, 11, -30}));
	physics::Vec3 entry; float radius = 0; int seat = -1;
	CHECK(level.world->titanGunEntry(player, entry, radius, seat));
	CHECK(level.world->setSoldierPosition(info.soldier, entry - physics::Vec3 {0, 1, 0}));
	game::SoldierInput input; input.use = true;
	level.world->setPlayerInput(input); level.run(0.1f);
	const auto seats = level.world->vehicleSeats(level.world->titanOf(team));
	int cannon = -1;
	for (size_t i = 0; i < seats.size() && cannon < 0; ++i) {
		if (seats[i].name.find("groundcanone3") != std::string::npos) cannon = static_cast<int>(i);
	}
	CHECK(cannon >= 0);
	if (cannon < 0) return;
	input = {}; input.switchSeat = cannon + 1;
	level.world->setPlayerInput(input); level.run(0.5f);
	anim::AnimationSystems systems(nullptr);
	PlayerCamera camera(*level.world, systems, nullptr);
	camera.tick(1 / 30.0f);
	PlayerCamera::Cockpit cockpit;
	CHECK(camera.cockpit(cockpit));
	std::fprintf(stderr, "  seat %s (mesh %d), cockpit geometry %d\n", cockpit.seat.c_str(), cockpit.seatHasGeometry, cockpit.subGeometry);
	CHECK(cockpit.seat == seats[static_cast<size_t>(cannon)].name);
	std::string other;
	for (const auto& s : seats) {
		if (s.name.find("groundcanone3") != std::string::npos && s.name != cockpit.seat) other = s.name;
	}
	CHECK(!other.empty());
	CHECK(PlayerCamera::cockpitCovers(cockpit, cockpit.seat + "/gun"));
	CHECK(!PlayerCamera::cockpitCovers(cockpit, other + "/gun"));
}

// A joined client's Titans (the client's frame 0x00590e10 runs the Titan
// sync, 0x00561e20 -> 0x005aca70; 0x00562100 takes its messages): moved
// from the server's orders and states (ECPhysicsETitanSync, 9/0 and 9/2)
// as the server moves its own, a tick at a time, so the client's Titan is
// where the server's is at each tick, and moves at its velocity from the
// order's first tick on (before, a client took the velocity from its
// updates' places and lagged the start). A client that missed the orders
// catches up from the Titans' last orders and states (titanSyncState).
TEST(Titan_ClientSyncMovesAsTheServer)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel server(gameDir, "Minsk", 48);
	TitanLevel client(gameDir, "Minsk", 48, false);
	CHECK(server.loaded && client.loaded);
	if (!server.loaded || !client.loaded) {
		return;
	}
	// The client's ghosts of both Titans, where CreateObject and their
	// first state put them.
	std::map<int, uint32_t> ghost, real;
	for (const auto& t : server.world->titans()) {
		const world::Object* o = server.objects.find(t.object);
		world::Object* made = client.objects.create(client.templates.find(o->objectTemplate()->name()), o->position(), o->rotation());
		CHECK(made != nullptr);
		if (!made) {
			return;
		}
		made->setTeam(t.team);
		CHECK(client.world->addRemoteTitan(made->id()));
		ghost[t.team] = made->id();
		real[t.team] = t.object;
	}
	client.world->tick(1 / 30.0f); // their meshes and radii
	bool joined = false;
	const auto deliver = [&] {
		for (const auto& m : server.world->takeTitanSync()) {
			if (joined) {
				client.world->titanSyncMessage(m);
			}
		}
	};
	float worst = 0, worstSpeed = 0;
	const auto step = [&](int ticks, bool compare) {
		for (int i = 0; i < ticks; ++i) {
			// The client's clock is up to the server's when the messages
			// come (they go out after the server's tick).
			server.world->tick(1 / 30.0f);
			client.world->stepTitanSync(server.world->ticks());
			deliver();
			client.world->tick(1 / 30.0f);
			if (!compare) {
				continue;
			}
			for (int team = 1; team <= 2; ++team) {
				const world::Vec3 a = server.objects.find(real[team])->position(), b = client.objects.find(ghost[team])->position();
				worst = std::max({worst, std::fabs(a.x - b.x), std::fabs(a.z - b.z)});
				physics::Vec3 v;
				CHECK(client.world->titanSyncPlaced(ghost[team], &v));
				for (const auto& t : server.world->titans()) {
					if (t.team == team) {
						worstSpeed = std::max({worstSpeed, std::fabs(t.velocity.x - v.x), std::fabs(t.velocity.z - v.z)});
					}
				}
			}
		}
	};
	// The server's first orders (each Titan's own place, 0x005aca70's
	// server side) go out before the client joins; then the commander's.
	step(90, false);
	CHECK(server.world->moveTitan(1, 300, -200) == game::GameWorld::TitanMove::Accepted);
	step(20 * 30, false);
	const world::Vec3 before = server.objects.find(real[1])->position();
	const world::Vec3 stale = client.objects.find(ghost[1])->position();
	CHECK(std::fabs(before.x - stale.x) + std::fabs(before.z - stale.z) > 1); // moved, unseen
	// The client joins: the last orders and states, then the messages.
	joined = true;
	for (const auto& m : server.world->titanSyncState()) {
		client.world->titanSyncMessage(m);
	}
	client.world->stepTitanSync(server.world->ticks());
	step(15 * 30, true);
	// The other Titan ordered while the client watches: both follow.
	{
		const world::Vec3 a = server.objects.find(real[2])->position(), b = server.objects.find(real[1])->position();
		CHECK(server.world->moveTitan(2, a.x + 0.2f * (b.x - a.x), a.z + 0.2f * (b.z - a.z))
			== game::GameWorld::TitanMove::Accepted);
	}
	step(20 * 30, true);
	std::fprintf(stderr, "  client against server: place %.6f m, velocity %.6f m/s at worst\n", worst, worstSpeed);
	CHECK(worst < 1e-3f);
	CHECK(worstSpeed < 1e-4f);
	// A client gone wrong (its Titan's armour read as down: no push) is put
	// back by the server's next state where they differ (0x005ab8a0).
	client.world->setRemoteTitanHitPoints(ghost[1], 0);
	step(20, false);
	const world::Vec3 a = server.objects.find(real[1])->position(), b = client.objects.find(ghost[1])->position();
	const float off = std::fabs(a.x - b.x) + std::fabs(a.z - b.z);
	CHECK(off > 1e-3f);
	client.world->setRemoteTitanHitPoints(ghost[1], 6e6f);
	step(45, false);
	worst = 0;
	step(60, true);
	std::fprintf(stderr, "  %.4f m off with the armour misread, %.6f m a state later\n", off, worst);
	CHECK(worst < 1e-3f);
	const world::Vec3 now = server.objects.find(real[1])->position();
	CHECK(std::fabs(now.x - before.x) + std::fabs(now.z - before.z) > 10); // it went on moving
}

// A joined client's Titans take their height and heading from CreateObject:
// the server's always says one ghost with the root's place and its
// rotation in degrees, as floats (0x0050b0f0 sets +0x30 to 1; 0x004ab8a0
// and the late-join replay), and the client numbers the tree's ghosts
// from it (0x004b3f70 -> 0x0067d3d0); a Titan's mode mask (0x005fdce0,
// 0xf61270) keeps its place and orientation out of every ghost write,
// its first state included (0x0057f420). So the client's Titan stands
// where the server's does to the bit, turned as it is (Minsk's EU Titan
// by -4.964 degrees), not by a 14-bit quaternion.
TEST(Titan_JoinedClientPlacedByCreateObject)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Minsk", 48);
	CHECK(level.loaded && level.world->titans().size() == 2);
	if (!level.loaded || level.world->titans().size() != 2) {
		return;
	}
	game::GameLogic logic;
	logic.startRound();
	host::HostSetup setup;
	setup.level = "Minsk";
	setup.gameMode = "gpm_ti";
	setup.mapSize = 48;
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(*level.world, logic, level.templates, setup);
	CHECK(hosted.start());
	net::GameClient client;
	client.world().setGhostTemplates([&level](uint32_t id) {
		const world::ObjectTemplate* t = level.templates.findById(id);
		return t ? net::ghostTemplateFrom(level.templates, *t) : net::GhostTemplateNode {};
	});
	net::GameClientOptions options;
	options.playerName = "Joiner";
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));
	const auto titanGhost = [&](const game::GameWorld::TitanInfo& t) -> const net::RemoteObject* {
		const world::Object* o = level.objects.find(t.object);
		for (const net::RemoteObject& g : client.world().objectList()) {
			if (o && g.part == 0 && g.templateId == o->objectTemplate()->id()) {
				return client.world().object(g.ghost);
			}
		}
		return nullptr;
	};
	int updates = 0;
	for (int frame = 0; frame < 4000 && updates < 90; ++frame) {
		client.update();
		hosted.tick();
		level.world->tick(1 / 30.0f);
		bool both = true;
		for (const auto& t : level.world->titans()) {
			const net::RemoteObject* g = titanGhost(t);
			both = both && g && g->health >= 0; // a state of its own read
		}
		updates += both ? 1 : 0;
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	CHECK(updates >= 90);
	for (const auto& t : level.world->titans()) {
		const world::Object* o = level.objects.find(t.object);
		const net::RemoteObject* g = titanGhost(t);
		CHECK(o && g);
		if (!o || !g) {
			continue;
		}
		CHECK(g->hasPosition && !g->hasOrientation);
		CHECK(g->position.x == o->position().x && g->position.y == o->position().y && g->position.z == o->position().z);
		CHECK(g->rotation.x == o->rotation().x && g->rotation.y == o->rotation().y && g->rotation.z == o->rotation().z);
		// Every ghost of the tree from the one CreateObject.
		const net::RemoteObject* seat = client.world().object(static_cast<uint16_t>(g->ghost + 1));
		CHECK(seat && seat->rootGhost == g->ghost);
	}
	bool turned = false;
	for (const auto& t : level.world->titans()) {
		turned = turned || std::fabs(level.objects.find(t.object)->rotation().x + 4.964f) < 1e-3f;
	}
	CHECK(turned);
	client.disconnect();
}

// The Titan the camera is in, as BF2142.exe tells RendDX9 each frame
// (0x006fa940 -> 0x006fa8b0): the hull test from the camera (0x006f2db0 ->
// 0x006f2b00), whatever the soldier's place (the soldier branch is gated by
// an int nothing sets). The renderer's room boxes, which it used instead,
// don't fit the hull, so the Titan's shield (skipped from inside) came and
// went on the decks and in the upper hangar.
TEST(Titan_CameraTitanIsTheHullHoldingTheCamera)
{
	REMASTER_ONLY();
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Suez_Canal", 48, true, "mods/Project_Remaster_v17_Final");
	const auto* titan = level.loaded ? level.titan(2) : nullptr;
	CHECK(titan != nullptr);
	if (!titan) {
		return;
	}
	const world::Object* titanObject = level.objects.find(titan->object);
	const physics::Mat3 turn =
		physics::Mat3::fromYawPitchRoll({titanObject->rotation().x, titanObject->rotation().y, titanObject->rotation().z});
	const physics::Vec3 origin {titanObject->position().x, titanObject->position().y, titanObject->position().z};
	const physics::Vec3 inside = origin + turn.transform({0, -0.081f, -53.4f + 18});
	const physics::Vec3 outside = inside + turn.transform({60, 0, 0});
	CHECK(level.world->cameraTitan(inside) == titan->object);
	CHECK(level.world->cameraTitan(outside) == 0);
	CHECK(level.world->cameraTitan(origin + physics::Vec3 {0, 200, 0}) == 0); // the commander's overhead view
	// The soldier in the hull doesn't take the camera with him.
	CHECK(level.world->spawnPlayer(2) != nullptr);
	const int me = level.world->localPlayer();
	game::GameWorld::PlayerInfo info;
	CHECK(level.world->playerInfo(me, info));
	CHECK(level.world->setSoldierPosition(info.soldier, inside));
	CHECK(level.world->enclosingTitan(me) == titan->object);
	CHECK(level.world->cameraTitan(outside) == 0);
	CHECK(level.world->cameraTitan(inside) == titan->object);
}

// Run the shipped objective icons against the actual Titan armour sequence.
TEST(Titan_BoardingObjectiveNametags)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	for (const char* mod : {static_cast<const char*>(nullptr), "mods/Project_Remaster_v17_Final"}) {
		if (mod && !test::remaster()) {
			continue;
		}
		TitanLevel level(gameDir, "Suez_Canal", 48, true, mod);
		level.files.setMountingAllowed(true);
		const char* fonts = mod ? "Objects/Fonts_client.zip" : "Fonts_client.zip";
		CHECK(level.files.mountArchive(fonts, "Fonts"));
		level.files.setMountingAllowed(false);
		const auto* info = level.loaded ? level.titan(2) : nullptr;
		CHECK(info);
		if (!info) {
			continue;
		}
		const uint32_t titan = info->object;
		const world::Object* object = level.objects.find(titan);
		CHECK(level.world->spawnPlayer(1));
		const auto& pos = object->position();
		const auto& rot = object->rotation();
		const physics::Mat3 turn = physics::Mat3::fromYawPitchRoll({rot.x, rot.y, rot.z});
		const physics::Vec3 eye = physics::Vec3 {pos.x, pos.y, pos.z} + turn.transform({0, -0.081f, -35.4f});
		CHECK(level.world->cameraTitan(eye) == titan);
		const nametags::Nametags::View view {{eye.x, eye.y, eye.z}};
		nametags::IconRegistry icons;
		icons.bind(level.console);
		std::string out;
		CHECK(level.console.run("Menu/Nametag/nametags.con", {}, out));
		nametags::Nametags tags(level.files);
		tags.setIcons(&icons);
		const auto countIcons = [&](uint32_t inside, const std::string& texture) {
			tags.setInsideTitan(inside);
			const auto quads = tags.frame(*level.world, level.objects, view, 0.0f);
			return std::count_if(quads.begin(), quads.end(), [&](const hud::HudQuad& q) {
				return q.texture.find(texture) != std::string::npos && q.color[0] > q.color[2];
			});
		};
		const std::string consoles = "Titan_HUD_Console_Icon";
		const std::string core = "Titan/core.dds";
		CHECK(countIcons(0, consoles) == 0);
		CHECK(countIcons(titan, consoles) == 4);
		CHECK(countIcons(titan, core) == 0);
		const auto parts = level.world->titanParts(2, titan);
		const int attacker = level.world->localPlayer();
		int left = 4;
		for (const auto& part : parts) {
			if (part.kind == game::GameWorld::TitanPartInfo::Console) {
				level.world->applyDamage(part.id, part.hitPoints + 10, attacker);
				CHECK(countIcons(titan, consoles) == --left);
				CHECK(countIcons(titan, core) == 0);
			}
		}
		CHECK(countIcons(titan, consoles) == 0);
		level.run(2.2f);
		CHECK(level.titan(2)->coreExposed);
		CHECK(countIcons(titan, core) == 1);
		CHECK(countIcons(0, core) == 0);
		for (const auto& part : parts) {
			if (part.kind == game::GameWorld::TitanPartInfo::Core) {
				level.world->applyDamage(part.id, part.hitPoints + 10, attacker);
				CHECK(countIcons(titan, core) == 0);
			}
		}
	}
}

// The mines' Nametag (Unl_Mine_EMP_Projectile: 3dMapIcon 9, showDistance,
// teamSpecific, maxDistance 40): a friendly mine lying in view gets its
// icon and "[5m]"; an enemy's none. The local round keeps its rounds out
// of the object list the tag pass walked, so no mine had one.
TEST(Nametags_MineIconAndDistance)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Suez_Canal", 48, true, nullptr);
	level.files.setMountingAllowed(true);
	CHECK(level.files.mountArchive("Fonts_client.zip", "Fonts"));
	level.files.setMountingAllowed(false);
	CHECK(level.loaded);
	CHECK(level.world->spawnPlayer(1));
	const int me = level.world->localPlayer();
	nametags::IconRegistry icons;
	icons.bind(level.console);
	std::string out;
	CHECK(level.console.run("Menu/Nametag/nametags.con", {}, out));
	const nametags::IconRegistry::Icon* mineIcon = icons.find(0x50 + 9);
	CHECK(mineIcon != nullptr);
	if (!mineIcon) {
		return;
	}
	nametags::Nametags tags(level.files);
	tags.setIcons(&icons);
	game::GameWorld::PlayerInfo info;
	CHECK(level.world->playerInfo(me, info));
	const world::Object* soldier = level.objects.find(info.soldier);
	CHECK(soldier != nullptr);
	if (!soldier) {
		return;
	}
	// The tag's distance is measured on the plane from the soldier, the
	// shader's fade from the camera: both 5.5 m here.
	const physics::Vec3 eye {soldier->position().x, soldier->position().y + 1.7f, soldier->position().z};
	const nametags::Nametags::View view {{eye.x, eye.y, eye.z}};
	const auto mineQuads = [&] {
		const auto quads = tags.frame(*level.world, level.objects, view, 0.0f);
		return std::count_if(quads.begin(), quads.end(), [&](const hud::HudQuad& q) {
			return q.texture == mineIcon->texture && q.u0 == mineIcon->u0 && q.v0 == mineIcon->v0;
		});
	};
	const size_t before = level.world->projectiles().size();
	CHECK(mineQuads() == 0);
	// Hanging in the air 5.5 m ahead (gravity applies only once the round steps).
	CHECK(level.world->launchProjectile("Unl_Mine_EMP_Projectile", eye + physics::Vec3 {0, 0, 5.5f}, {0, 0, 0}, me));
	CHECK(level.world->projectiles().size() == before + 1);
	CHECK(mineQuads() == 1);
	const auto quads = tags.frame(*level.world, level.objects, view, 0.0f);
	// Its alpha: 1 - 5/40 (the truncated distance over maxDistance) times
	// the object pass's 1 - 5.5/1200.
	for (const auto& q : quads) {
		if (q.texture == mineIcon->texture && q.u0 == mineIcon->u0 && q.v0 == mineIcon->v0) {
			CHECK(std::fabs(q.color[3] - (1 - 5.0f / 40) * (1 - 5.5f / 1200)) < 1e-4f);
		}
	}
	CHECK(quads.size() > 1); // the icon and the "[5 m]" glyphs
	// Nobody's (team 0, not ours): teamSpecific hides it.
	CHECK(level.world->launchProjectile("Unl_Mine_EMP_Projectile", eye + physics::Vec3 {1, 0, 5}, {0, 0, 0}, -1));
	CHECK(mineQuads() == 1);
	// Aimed at (the crosshair ray, cast every 0.5 s, meets the mine; 0x100f0d30):
	// its range is 9999 m.
	const auto mineAlpha = [&](const nametags::Nametags::View& v) {
		float alpha = -1;
		for (const auto& q : tags.frame(*level.world, level.objects, v, 0.5f)) {
			if (q.texture == mineIcon->texture && q.u0 == mineIcon->u0 && q.v0 == mineIcon->v0) {
				alpha = q.color[3];
			}
		}
		return alpha;
	};
	CHECK(std::fabs(mineAlpha(view) - (1 - 5.0f / 9999) * (1 - 5.5f / 1200)) < 1e-4f);
	// Looking 0.3 rad up, the ray passes 1.6 m over it: back to maxDistance.
	nametags::Nametags::View up = view;
	up.pitch = 0.3f;
	CHECK(std::fabs(mineAlpha(up) - (1 - 5.0f / 40) * (1 - 5.5f / 1200)) < 1e-4f);
}

// OptimizeEnclosingObjectsNetworking (a var, 0 by default): a client whose
// soldier stands in a Titan's hull (the soldier's node +0x120, slot 0xa8
// of its +0x18c, 0x00585cb0) doesn't get the soldiers enclosed otherwise
// more than 20 m away scored, or at 0.01 with GhostNotEnclosed
// (0x0057d560). Here an enemy 60 m off the EU Titan, outside it, walking:
// its ghost's updates in 3 s, the var off, on, and on with
// GhostNotEnclosed.
TEST(Titan_EnclosedClientLeavesOutsideSoldiersUnscored)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Minsk", 48);
	const auto* titan = level.loaded ? level.titan(2) : nullptr;
	CHECK(titan != nullptr);
	if (!titan) {
		return;
	}
	const world::Object* titanObject = level.objects.find(titan->object);
	const physics::Mat3 turn =
		physics::Mat3::fromYawPitchRoll({titanObject->rotation().x, titanObject->rotation().y, titanObject->rotation().z});
	const physics::Vec3 inside = physics::Vec3 {titanObject->position().x, titanObject->position().y, titanObject->position().z}
		+ turn.transform({0, -0.081f, -53.4f + 18});
	game::GameLogic logic;
	logic.startRound();
	host::HostSetup setup;
	setup.level = "Minsk";
	setup.gameMode = "gpm_ti";
	setup.mapSize = 48;
	setup.gamePort = 0;
	setup.queryPort = 0;
	host::HostedGame hosted(*level.world, logic, level.templates, setup);
	CHECK(hosted.start());
	net::GameClient client;
	net::GameClientOptions options;
	options.playerName = "Inside";
	CHECK(client.connect("127.0.0.1", hosted.gamePort(), options));
	const int enemy = level.world->addPlayer("Outside", 1, true);
	CHECK(level.world->spawnSoldier(enemy));
	int me = -1;
	float x = 0;
	const auto step = [&] {
		client.update();
		hosted.tick();
		game::GameWorld::PlayerInfo info;
		if (me >= 0 && level.world->playerInfo(me, info) && info.alive) {
			level.world->setSoldierPosition(info.soldier, inside);
		}
		if (level.world->playerInfo(enemy, info) && info.alive) {
			x += 0.1f;
			level.world->setSoldierPosition(info.soldier, inside + turn.transform({60, 0, std::fmod(x, 10.0f)}));
		}
		level.world->tick(1 / 30.0f);
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	};
	const auto pump = [&](const std::function<bool()>& done, int milliseconds) {
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
		while (std::chrono::steady_clock::now() < deadline) {
			step();
			if (done()) {
				return true;
			}
		}
		return false;
	};
	CHECK(pump([&] { return client.world().gameState() == 1 && client.world().localPlayer() >= 0; }, 8000));
	me = client.world().localPlayer();
	client.selectTeam(2);
	game::GameWorld::PlayerInfo info;
	CHECK(pump([&] { return level.world->playerInfo(me, info) && info.team == 2; }, 4000));
	client.selectSpawnGroup(-1);
	CHECK(pump([&] { return level.world->playerInfo(me, info) && info.alive; }, 8000));
	step();
	CHECK(level.world->enclosingTitan(me) == titan->object);
	CHECK(level.world->enclosingTitan(enemy) == 0);
	const auto updates = [&] {
		const net::RemotePlayer* p = client.world().player(enemy);
		const net::RemoteObject* o = p && p->soldierGhost ? client.world().object(p->soldierGhost) : nullptr;
		return o ? o->updates : 0u;
	};
	const auto during = [&](int ticks) {
		const uint32_t from = updates();
		for (int i = 0; i < ticks; ++i) {
			step();
		}
		return updates() - from;
	};
	Vars& vars = Vars::global();
	during(60);
	const uint32_t off = during(90);
	vars.set("OptimizeEnclosingObjectsNetworking", "1");
	during(15);
	const uint32_t on = during(90);
	vars.set("GhostNotEnclosed", "1");
	during(15);
	const uint32_t notEnclosed = during(90);
	vars.set("OptimizeEnclosingObjectsNetworking", "0");
	vars.set("GhostNotEnclosed", "0");
	std::fprintf(stderr, "  the enemy outside: %u updates in 3 s, %u with the var, %u with GhostNotEnclosed too\n", off, on,
		notEnclosed);
	CHECK(off > 20);
	CHECK(on == 0);
	CHECK(notEnclosed > 0);
	client.disconnect();
}

// The air transports' seats (eu_at's pilot, gunners and passengers:
// exitThroughPodLauncher, each with an air_pod_launcher on PIFire): the
// exit key fires the seat's pod launcher whatever its input (0x004bda00
// mask 0x400 -> event 6) when its rays are clear: from the launcher along
// its firing direction, 3 m, the middle one and four at (+-1, +-1)
// (DAT_00a85220 slot 0x68); any hit and the soldier leaves as usual
// (0x004bb570). So in the air he leaves in the pod (eu_pod_drop,
// enterOnSpawn, seating the soldier who fired it), parked on the ground he
// steps out. The fire button fires the seat's group-0 weapon on its input
// (0x004cc7a0 -> 0x005cacf0 -> 0x005c50e0): air_pod_launcher's
// fire.fireInput is the default PIFire (8, 0x005f1228), so it launches the
// pod too. (enhanced.passengerWeapons gives that fire to the soldier's own
// weapon instead: VehicleModels_TransportPassengerFiresHisOwnWeapon.)
TEST(Titan_AirTransportSeatsLaunchPods)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Minsk", 48);
	if (!level.loaded || !level.templates.find("eu_at") || !level.templates.find("eu_pod_drop")) {
		return;
	}
	level.run(0.5f);
	struct Case {
		const char* name;
		bool exitKey;
		float height; // over the terrain
	};
	for (const Case& c : {Case {"the exit key in the air", true, 150}, Case {"fire in the air", false, 150},
			 Case {"the exit key parked", true, 3}}) {
		const bool exitKey = c.exitKey;
		const float x = c.height > 10 ? (exitKey ? 0.0f : 60.0f) : 120.0f, z = 0;
		world::Object* at = level.objects.create(level.templates.find("eu_at"), {x, level.world->terrainHeight(x, z) + c.height, z});
		at->setTeam(2);
		level.run(2 / 30.0f);
		const int player = level.world->addPlayer(c.name, 2, false);
		CHECK(level.world->spawnSoldier(player));
		// In at its entry point (the use key's reach).
		physics::Vec3 entry;
		CHECK(level.world->entryPoint(at->id(), entry));
		game::GameWorld::PlayerInfo info;
		level.world->playerInfo(player, info);
		level.world->setSoldierPosition(info.soldier, {entry.x, entry.y - 1.0f, entry.z});
		game::SoldierInput use;
		use.use = true;
		level.world->setInput(player, use);
		level.run(1 / 30.0f);
		level.world->setInput(player, {});
		level.run(1 / 30.0f);
		// A passenger's seat (eu_at_Passenger2_Left..).
		int seat = -1;
		const auto seats = level.world->vehicleSeats(at->id());
		for (size_t i = 0; i < seats.size() && seat < 0; ++i) {
			std::string name = seats[i].name;
			std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			seat = name.find("passenger") != std::string::npos ? static_cast<int>(i) : -1;
		}
		CHECK(seat > 0);
		game::SoldierInput input;
		input.switchSeat = seat + 1;
		level.world->setInput(player, input);
		level.run(1 / 30.0f);
		level.world->setInput(player, {});
		level.run(1 / 30.0f);
		CHECK(level.world->playerInfo(player, info) && info.vehicle == at->id() && info.seat == seat);
		level.run(1.1f); // the exit key (0x004bda00) acts only more than a second after entering
		game::SoldierInput leave;
		leave.use = exitKey;
		leave.fire = !exitKey;
		level.world->setInput(player, leave);
		level.run(1 / 30.0f);
		level.world->setInput(player, {});
		std::string pod;
		for (const auto& p : level.world->pods()) {
			if (p.player == player) {
				const world::Object* o = level.objects.find(p.object);
				pod = o && o->objectTemplate() ? o->objectTemplate()->name() : "";
			}
		}
		std::fprintf(stderr, "  %s: pod %s, riding %d\n", c.name, pod.c_str(), level.world->ridingPod(player) ? 1 : 0);
		CHECK(level.world->playerInfo(player, info) && info.vehicle != at->id());
		if (c.height > 10) {
			CHECK(pod == "eu_pod_drop" && level.world->ridingPod(player));
		} else {
			// The rays meet the ground under the parked transport: out on foot.
			CHECK(pod.empty() && !level.world->ridingPod(player) && info.alive && info.vehicle == 0);
		}
	}
}

// The pod's second (0x004bda00: more than 1.0 s since the stamp, player +0xf8) runs from getting in; a
// position key that moves the player zeroes the stamp (0x004be36e; both players of a swap with a bot,
// 0x004be420 / 0x004be457), so the exit key fires the new seat's pod at once. A refused key leaves it.
static void seatChangeWaitsNoPodSecond(const char* gameDir, const char* mod, const char* name, int team)
{
	TitanLevel level(gameDir, "Minsk", 48, true, mod);
	CHECK(level.loaded && level.templates.find(name));
	if (!level.loaded || !level.templates.find(name)) {
		return;
	}
	level.run(1.5f); // the stamp 0 is more than a second ago
	game::GameWorld& world = *level.world;
	const auto transport = [&](float x, float height) {
		world::Object* at = level.objects.create(level.templates.find(name), {x, world.terrainHeight(x, 0) + height, 0});
		at->setTeam(team);
		level.run(2 / 30.0f);
		return at->id();
	};
	const auto info = [&](int player) {
		game::GameWorld::PlayerInfo i;
		CHECK(world.playerInfo(player, i));
		return i;
	};
	const auto press = [&](int player, bool use, int seat = -1) {
		game::SoldierInput input;
		input.use = use;
		input.switchSeat = seat + 1;
		world.setInput(player, input);
		level.run(1 / 30.0f);
		world.setInput(player, {});
		level.run(1 / 30.0f);
	};
	const auto board = [&](int player, uint32_t at) {
		physics::Vec3 entry;
		CHECK(world.entryPoint(at, entry));
		world.setSoldierPosition(info(player).soldier, {entry.x, entry.y - 1.0f, entry.z});
		press(player, true);
		CHECK(info(player).vehicle == at && !world.podExitReady(player)); // the second runs from here
	};
	const auto soldier = [&](const char* called, bool ai) {
		const int player = world.addPlayer(called, team, ai);
		CHECK(world.spawnSoldier(player));
		return player;
	};
	const auto passengerSeat = [&](uint32_t at) {
		const auto seats = world.vehicleSeats(at);
		for (size_t i = 1; i < seats.size(); ++i) {
			std::string seat = seats[i].name;
			std::transform(seat.begin(), seat.end(), seat.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			if (seat.find("passenger") != std::string::npos) {
				return static_cast<int>(i);
			}
		}
		CHECK(false);
		return 1;
	};
	{ // the second itself, without a seat change
		const int me = soldier("Waiter", false);
		board(me, transport(180, 150)); // two ticks, the first of them the entry's
		level.run(28 / 30.0f);
		CHECK(!world.podExitReady(me)); // 0.97 s
		level.run(2 / 30.0f);
		CHECK(world.podExitReady(me)); // 1.03 s
	}
	{ // a free seat; first the key of the seat already held, which is refused
		const uint32_t at = transport(0, 150);
		const int me = soldier("Mover", false);
		board(me, at);
		press(me, false, info(me).seat);
		CHECK(!world.podExitReady(me));
		const int seat = passengerSeat(at);
		press(me, false, seat);
		CHECK(info(me).vehicle == at && info(me).seat == seat && world.podExitReady(me));
		press(me, true);
		CHECK(info(me).vehicle != at && world.ridingPod(me));
	}
	{ // a swap with a bot: both
		const uint32_t at = transport(60, 150);
		const int me = soldier("Swapper", false), bot = soldier("SwapBot", true);
		board(me, at);
		board(bot, at);
		const int mine = info(me).seat, his = info(bot).seat;
		press(me, false, his);
		CHECK(info(me).seat == his && info(bot).seat == mine);
		CHECK(world.podExitReady(me) && world.podExitReady(bot));
		press(bot, true);
		CHECK(info(bot).vehicle != at && world.ridingPod(bot));
	}
	{ // getting in again starts a second again
		const uint32_t at = transport(120, 3);
		level.run(1.1f); // down on the ground
		const int me = soldier("Returner", false);
		board(me, at);
		press(me, false, passengerSeat(at));
		press(me, true); // parked: out on foot
		CHECK(info(me).vehicle == 0 && !world.ridingPod(me));
		level.run(1.1f);
		board(me, at);
	}
	{ // put out by a death or the wreck right after the change: no pod
		for (const bool wreck : {false, true}) {
			const uint32_t at = transport(wreck ? -60.0f : -120.0f, 150);
			const int me = soldier(wreck ? "Wrecked" : "Killed", false);
			board(me, at);
			press(me, false, passengerSeat(at));
			CHECK(world.podExitReady(me));
			if (wreck) {
				world.applyDamage(at, 100000);
			} else {
				world.suicide(info(me).soldier);
			}
			level.run(2 / 30.0f);
			CHECK(!info(me).alive && info(me).vehicle == 0 && !world.ridingPod(me));
		}
	}
}

TEST(Titan_SeatChangeWaitsNoPodSecond)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) {
			continue;
		}
		seatChangeWaitsNoPodSecond(gameDir, mod, "eu_at", 2);
		seatChangeWaitsNoPodSecond(gameDir, mod, "as_at", 1);
	}
}

TEST(Titan_CommanderCrateDropsFromAboveDeck)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) {
			continue;
		}
		TitanLevel level(gameDir, "Suez_Canal", 48, true, mod);
		const auto* titan = level.titan(2);
		CHECK(level.loaded && titan);
		if (!titan) {
			continue;
		}
		level.run(4);
		const auto floor = level.world->titanToWorld(titan->object, {-19, 1.36f, -9});
		CHECK(level.world->commanderAction(2, game::GameWorld::CommanderAbility::Supplies, floor.x, floor.z, true));
		const auto crates = level.world->supplyCrates();
		CHECK(crates.size() == 1);
		if (crates.size() != 1) {
			continue;
		}
		const auto* crate = level.objects.find(crates.front());
		CHECK(crate && crate->position().y >= floor.y + 49.9f);
		if (!crate) {
			continue;
		}
		const float start = crate->position().y;
		CHECK(!crate->childDisabled("supply_parachute"));
		level.run(12);
		crate = level.objects.find(crates.front());
		CHECK(crate);
		if (crate) {
			std::fprintf(stderr, "  %s commander crate: start %.3f, landed %.3f\n", mod, start, crate->position().y);
			CHECK(crate->position().y >= floor.y - 0.1f && crate->position().y < start - 49);
			CHECK(crate->childDisabled("supply_parachute/animatedParachute"));
		}
	}
}

TEST(Titan_ThrownSupplyHubsLandOnDeck)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) {
			continue;
		}
		for (const auto& [kit, expected] : {std::pair {"EU_Assault", "unl_hub_medic_stationary"},
				 std::pair {"EU_Support", "unl_hub_ammo_stationary_model"}}) {
			// Several spawn points of the deck: how the hub comes to rest depends
			// on where it is thrown from; from seed 7's, on its side.
			for (const uint32_t seed : {1u, 2u, 3u, 7u}) {
				TitanLevel level(gameDir, "Suez_Canal", 48, true, mod);
				const auto* titan = level.loaded ? level.titan(2) : nullptr;
				CHECK(titan);
				if (!titan) {
					continue;
				}
				const int id = level.world->joinPlayer(2);
				level.world->setKit(id, kit, "us_light_soldier");
				level.world->setSpawnSeed(seed);
				level.world->setSpawnTitan(id, titan->object);
				CHECK(level.world->spawnSoldier(id));
				level.run(1);
				game::GameWorld::PlayerInfo player;
				CHECK(level.world->playerInfo(id, player) && player.alive);
				CHECK(player.position.y > 150 && player.position.y < 170);
				CHECK(level.world->soldierBody(id) && level.world->soldierBody(id)->onGround());

				level.world->setBattery(id, 1);
				game::SoldierInput select;
				select.selectItem = 4;
				level.world->setInput(id, select);
				level.run(0.1f);
				level.world->setInput(id, {});
				level.run(1);

				game::SoldierInput fire;
				fire.fire = true;
				fire.aimPitch = -45; // reproduce a sideways landing on the deck
				level.world->setInput(id, fire);
				for (int tick = 0; tick < 60 && level.world->supplyObjects().empty(); ++tick) {
					level.world->tick(1 / 30.0f);
				}
				level.world->setInput(id, {});
				const auto hubs = level.world->supplyObjects();
				CHECK(hubs.size() == 1);
				if (hubs.size() != 1) {
					continue;
				}
				const world::Object* hub = level.objects.find(hubs.front());
				CHECK(hub && hub->objectTemplate()->name() == expected);
				if (!hub) {
					continue;
				}
				const world::Vec3 launch = hub->position();
				CHECK(launch.y - player.position.y > 1.3f && launch.y - player.position.y < 1.8f);
				CHECK(std::hypot(launch.x - player.position.x, launch.z - player.position.z) < 0.3f);
				level.run(4 / 30.0f);
				hub = level.objects.find(hubs.front());
				CHECK(hub);
				if (!hub) {
					continue;
				}
				const float yaw = player.yaw * 3.14159265f / 180.0f;
				const float distance = (hub->position().x - launch.x) * std::sin(yaw) + (hub->position().z - launch.z) * std::cos(yaw);
				CHECK(distance > 0.5f && distance < 0.9f);

				level.run(2);
				hub = level.objects.find(hubs.front());
				CHECK(hub);
				if (hub) {
					const auto angles = hub->rotation();
					const auto frame = physics::Mat3::fromYawPitchRoll({angles.x, angles.y, angles.z});
					std::fprintf(stderr, "  %s %s seed %u: deck %.3f, launch %.3f, landed %.3f, up %.3f\n",
						mod, kit, seed, player.position.y, launch.y, hub->position().y, frame.rows[1].y);
					CHECK(std::fabs(hub->position().y - player.position.y) < 0.5f);
					if (std::string_view(kit) != "EU_Support") {
						continue;
					}
					// A deployed ammo hub restores a spare magazine, lying on its side too.
					const bool lying = std::fabs(frame.rows[1].y) < 0.25f;
					CHECK(lying || seed != 7);
					game::SoldierInput rifle;
					rifle.selectItem = 3;
					level.world->setInput(id, rifle);
					level.run(0.1f);
					level.world->setInput(id, {});
					level.run(2.5f);
					const auto spareMagazines = [&] {
						for (const auto& ammo : level.world->weaponAmmo(id)) {
							if (ammo.inHand && ammo.magSize > 0) {
								return ammo.magsLeft;
							}
						}
						return -1;
					};
					const int full = spareMagazines();
					game::SoldierInput shoot;
					shoot.fire = true;
					shoot.aimPitch = 35;
					level.world->setInput(id, shoot);
					level.run(1);
					level.world->setInput(id, {});
					game::SoldierInput reload;
					reload.reload = true;
					level.world->setInput(id, reload);
					level.run(1.0f / 30);
					level.world->setInput(id, {});
					int spent = full;
					for (int tick = 0; tick < 180 && spent == full; ++tick) {
						level.world->tick(1.0f / 30);
						spent = spareMagazines();
					}
					level.run(8);
					const int refilled = spareMagazines();
					const auto* rested = level.objects.find(hubs.front());
					CHECK(rested);
					if (rested) {
						const auto a = rested->rotation();
						const auto up = physics::Mat3::fromYawPitchRoll({a.x, a.y, a.z}).rows[1].y;
						std::fprintf(stderr, "  %s: spare magazines %d -> %d -> %d, hub up %.3f\n", mod, full, spent, refilled, up);
						CHECK(!lying || std::fabs(up) < 0.25f);
					}
					CHECK(full > spent && spent >= 0 && refilled == full);
				}
			}
		}
	}
}

namespace {
// Rounds with the Madlock MGL's radius trigger (0.5 m, MTYVehicle, any
// speed, no radiusDetonateWithAirVehicles) set down at the points: how many
// go off within two polls.
int radiusTriggered(TitanLevel& level, const std::vector<physics::Vec3>& points)
{
	if (!level.templates.find("trigger_probe")) {
		auto& s = level.templates.create("GenericProjectile", "trigger_probe")->settings();
		s["detonation.explosionDamage"] = "0";
		s["detonation.triggerRadius"] = "0.5";
		s["detonation.triggerType"] = "MTYVehicle";
		s["gravityModifier"] = "0";
		s["timeToLive"] = "CRD_NONE/1/0/0";
	}
	for (const physics::Vec3& at : points) {
		CHECK(level.world->launchProjectile("trigger_probe", at, {0, 0.001f, 0}));
	}
	level.run(0.6f);
	const int left = static_cast<int>(level.world->projectilesInFlight());
	level.run(0.6f); // the rest's timeToLive
	CHECK(level.world->projectilesInFlight() == 0);
	return static_cast<int>(points.size()) - left;
}
} // namespace

// A walker counts as airborne on terrain, but not on a static object: the
// legs' object pass clears the root's +0x249 against a non-mobile response
// (0x006cf20b), and its sleep keeps that (0x006c9290). On Suez_Canal's
// industrial bridge (-512/47/-36) a radius trigger without
// radiusDetonateWithAirVehicles takes it, settling and asleep.
TEST(Titan_RadiusTriggerTakesAWalkerOnABridge)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Suez_Canal", 48, true, nullptr, true);
	const float ground = level.heightmaps.primary()->heightAt(60, -128);
	for (const char* kind : {"us_heavy_mech", "as_heavy_mech"}) {
		for (const bool bridge : {true, false}) {
			const uint32_t mech = level.objects.create(level.templates.find(kind),
				bridge ? world::Vec3 {-512, 51, -36} : world::Vec3 {60, ground + 4, -128})->id();
			level.run(0.5f);
			for (const bool asleep : {false, true}) {
				CHECK(level.world->bodyAsleep(mech) == asleep);
				physics::Vec3 low, high;
				CHECK(level.world->objectBox(mech, low, high));
				const auto& at = level.objects.find(mech)->position();
				CHECK(!bridge || at.y > 53); // on the deck, 18 m over the terrain
				CHECK(radiusTriggered(level, {{at.x, at.y + high.y - 0.1f, at.z}}) == (bridge ? 1 : 0));
				level.run(3);
			}
			level.objects.remove(mech);
			level.run(0.2f);
		}
	}
}

// The trigger's sphere query (0x005ea14e) asks for the flags 0x1000108, all
// of them (0x006f4bd0): 8 is a mobile node's (0x005f6cf0). A static gun or a
// bipod (hasMobilePhysics 0) is no candidate, wherever the round lies; a
// sentry gun is.
TEST(Titan_RadiusTriggerLeavesStationaryGuns)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Suez_Canal", 48);
	const float ground = level.heightmaps.primary()->heightAt(60, -128);
	for (const auto& [kind, mobile] : {std::pair {"static_aa", false}, {"static_ap", false}, {"static_av", false},
			 {"eu_bipod", false}, {"as_bipod", false}, {"eu_sentrygun", true}}) {
		const world::Object* gun = level.objects.create(level.templates.find(kind), {60, ground, -128});
		level.run(3);
		physics::Vec3 low, high;
		CHECK(level.world->objectBox(gun->id(), low, high));
		const auto& at = gun->position();
		std::vector<physics::Vec3> points; // in its box and 0.3 m round it
		for (int i = 0; i < 343; ++i) {
			const physics::Vec3 p {at.x + low.x - 0.3f + (high.x - low.x + 0.6f) * (i % 7) / 6,
				at.y + low.y + (high.y - low.y + 0.3f) * (i / 7 % 7) / 6, at.z + low.z - 0.3f + (high.z - low.z + 0.6f) * (i / 49) / 6};
			if (p.y > level.heightmaps.primary()->heightAt(p.x, p.z) + 0.05f) {
				points.push_back(p);
			}
		}
		const int taken = radiusTriggered(level, points);
		std::fprintf(stderr, "  %s: %d of %zu rounds went off\n", kind, taken, points.size());
		CHECK(points.size() > 200);
		CHECK(mobile ? taken > 200 : taken == 0);
		level.objects.remove(gun->id());
		level.run(0.2f);
	}
}

// Suez_Canal's EU Titan: a soldier walking out of its spawn room crosses
// the deck's seams, a centimetre or two down, and spends a tick in the air
// at each. The Soldier asks for no velocity in the air (0x00588420) and the
// movement (0x006c2230) keeps the one asked last, so he lands walking on;
// with the air's "none" taken instead he braked to 1.8 m/s for two ticks at
// every seam (3.6 m/s on average over the room instead of 3.8).
TEST(Titan_SoldierWalksOverTheDeckSeams)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Suez_Canal", 48);
	if (!level.loaded) {
		return;
	}
	const int id = level.world->addPlayer("Walker", 2, false);
	CHECK(level.world->spawnSoldier(id));
	for (int i = 0; i < 30; ++i) {
		level.world->tick(1 / 30.0f);
	}
	game::GameWorld::PlayerInfo info;
	level.world->playerInfo(id, info);
	const auto* titan = level.titan(2);
	CHECK(titan && std::fabs(info.position.x - titan->position.x) < titan->radius);
	game::SoldierInput walk;
	walk.throttle = 1;
	physics::Vec3 last = info.position;
	float slowest = 1e9f, sum = 0;
	int airborne = 0, counted = 0;
	for (int i = 0; i < 58; ++i) {
		level.world->setInput(id, walk);
		level.world->tick(1 / 30.0f);
		level.world->playerInfo(id, info);
		const float speed = std::hypot(info.position.x - last.x, info.position.z - last.z) * 30;
		last = info.position;
		if (i >= 25) { // up to speed (the throttle eases in)
			slowest = std::min(slowest, speed);
			sum += speed;
			++counted;
			airborne += level.world->soldierBody(id)->onGround() ? 0 : 1;
		}
	}
	std::fprintf(stderr, "  over the deck: %d ticks in the air, %.2f m/s on average, %.2f at the slowest\n", airborne,
		sum / counted, slowest);
	CHECK(airborne > 0 && info.alive);
	CHECK(slowest > 3.3f && sum / counted > 3.6f);
}

// Bridge at Remagen's real gpm_ti combat areas: the playable "0_Titan" binds
// VCLand (vehicles 0), "25_Titan" the aircraft (5) and the "32_Titan" strip
// everything (4). The retail test (0x004ca5d0 -> 0x004d9d50 with the argument
// 4) takes the category of the controlled object, and an object without the
// vehicle-category interface, a soldier on foot, reads 0 (xor eax, eax at
// 0x004d9dba): so he is inside the land area wherever the strip is not.
TEST(Titan_RemagenSoldierOnFootIsInsideTheLandArea)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Bridge_at_Remagen", 48);
	CHECK(level.loaded);
	if (!level.loaded) {
		return;
	}
	CHECK(level.areas.use && level.areas.areas.size() == 3);
	const terrain::Heightmap* ground = level.heightmaps.primary();
	const int me = level.world->addPlayer("Walker", 2, false);
	CHECK(level.world->spawnSoldier(me));
	game::GameWorld::PlayerInfo info;
	CHECK(level.world->playerInfo(me, info));
	// Control points of the level (the Square, the Hotel, the Monorail
	// Station), all outside the strip, all inside the land area.
	for (const auto& at : {std::pair<float, float> {-172, 45}, {259, 347}, {380, 522}}) {
		CHECK(level.areas.inside(at.first, at.second, 0));
		CHECK(!level.areas.inside(at.first, at.second, 4)); // the strip alone: what a category-4 soldier met
		CHECK(level.world->setSoldierPosition(info.soldier, {at.first, ground->heightAt(at.first, at.second), at.second}));
		CHECK(level.world->insideCombatArea(me) && level.world->outsideCombatArea(me) < 0);
	}
	// Beyond the playable area's edge he is outside.
	CHECK(level.world->setSoldierPosition(info.soldier, {-600, ground->heightAt(-600, 0), 0}));
	CHECK(!level.world->insideCombatArea(me));
}

// A silo's missile has no obstacle avoidance. msilo_missile's onlyDetonateOnMaterial 4100
// within onlyDetonateOnMaterialTimeLimit 6.5 s (retail 0x005b51e6..0x005b5281, collision
// handler 0x005b4ff0): a contact with another material that is no Titan's destroys that
// object on the server and the round flies on; once the 6.5 s are over any contact sets it
// off. Its follow lifts the 4/1 degree turn caps (magneticBehaviour) only on the tick its
// target changed: the projectile update hands it the target every tick (0x005b4047),
// setTarget (0x005ed260) raises +0x94 only for a new target, and the turn clears it
// (0x005ecee7). The first turn, trackingDelay 3 s after the launch (0x005b2c84), is capped,
// so the vertical climb bends over at 1 degree a tick instead of snapping flat at the Titan
// and skimming the roofs. Bridge at Remagen, PAC's silos at EU's Titan: cp602 and cp603 (the
// latter went off 394 m short when the first turn snapped) reach the Titan; cp604, 670 m
// from it, still meets the tall bp1_residential_house_02_e after the 6.5 s.
TEST(Titan_SiloMissileBendsOverGraduallyAndReachesTheTitan)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Bridge_at_Remagen", 48, true, nullptr, true);
	if (!level.loaded) {
		return;
	}
	struct Flight {
		bool ended = false;
		float endAge = 0, toTitan = -1;
		physics::Vec3 at3 {}, at35 {};
		bool have3 = false, have35 = false;
	};
	const auto fly = [&](int controlPoint) {
		const auto silos = level.world->missileSilos();
		const auto silo = std::find_if(silos.begin(), silos.end(), [&](const auto& s) { return s.controlPoint == controlPoint; });
		CHECK(silo != silos.end());
		Flight flight;
		if (silo == silos.end()) {
			return flight;
		}
		level.world->setControlPointTeam(controlPoint, 1);
		bool have = false;
		physics::Vec3 last {};
		float lastAge = 0;
		level.afterTick = [&] {
			bool found = false;
			for (const auto& p : level.world->projectiles()) {
				if (!p.alive || !p.settings || p.settings->name != "msilo_missile" || p.shooter != silo->object) {
					continue;
				}
				found = true;
				if (!flight.have3 && p.age >= 3.0f) {
					flight.at3 = p.position;
					flight.have3 = true;
				}
				if (!flight.have35 && p.age >= 3.5f) {
					flight.at35 = p.position;
					flight.have35 = true;
				}
				last = p.position;
				lastAge = p.age;
				have = true;
			}
			if (!found && have && !flight.ended) {
				flight.ended = true;
				flight.endAge = lastAge;
				const auto* eu = level.titan(2);
				flight.toTitan = eu ? std::sqrt(physics::lengthSquared(eu->position - last)) : -1.0f;
			}
		};
		for (int second = 0; second < 150 && !flight.ended; ++second) {
			level.run(1);
		}
		level.afterTick = nullptr;
		level.world->setControlPointTeam(controlPoint, 0);
		level.run(1);
		return flight;
	};
	for (int controlPoint : {602, 603}) {
		const Flight flight = fly(controlPoint);
		CHECK(flight.ended && flight.have3 && flight.have35);
		// Half a second into tracking it still climbs steeply.
		const physics::Vec3 d = flight.at35 - flight.at3;
		CHECK(d.y > 4 && d.y > 2 * std::sqrt(d.x * d.x + d.z * d.z));
		CHECK(flight.endAge > 8.5f && flight.toTitan > 0 && flight.toTitan < 100);
	}
	const Flight blocked = fly(604);
	CHECK(blocked.ended && blocked.endAge > 6.5f && blocked.toTitan > 300);
}

// RendDX9's decal clip (0x10165f60 -> 0x101655c0) starts at the face the
// round hit and walks its edge neighbours, at most 4 deep (0x101f79d4): a
// rifle round's decal on the Suez EU Titan's hull lies on the hull about
// the hit, never on a face of the same mesh elsewhere in its column.
TEST(Titan_HullDecalStaysOnTheHull)
{
	REMASTER_ONLY();
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Suez_Canal", 48, true, "mods/Project_Remaster_v17_Final");
	if (!level.loaded) {
		return;
	}
	level.run(1);
	const auto* titan = level.titan(2);
	CHECK(titan != nullptr);
	if (!titan) {
		return;
	}
	const int shooter = level.world->addPlayer("Shooter", 1, true);
	const world::ObjectTemplate* rifle = level.templates.find("eu_ar_rifle");
	const std::string round = rifle && rifle->settings().count("projectileTemplate") ? rifle->settings().at("projectileTemplate") : "";
	CHECK(!round.empty());
	const physics::Vec3 c = titan->position;
	for (int side = 0; side < 4; ++side) {
		const float a = side * 1.5707963f;
		const physics::Vec3 out {std::sin(a), 0, std::cos(a)};
		for (float dy = -6; dy <= 14; dy += 2) {
			for (float across = -20; across <= 20; across += 5) {
				const physics::Vec3 from = c + out * 45.0f + physics::Vec3 {out.z, 0, -out.x} * across + physics::Vec3 {0, dy, 0};
				level.world->launchProjectile(round, from, out * -400.0f, shooter);
			}
			level.run(0.2f);
		}
	}
	int decals = 0, far = 0, empty = 0;
	float worst = 0;
	for (const effects::Decal& d : level.world->effects().decals()) {
		if (d.object != titan->object) {
			continue;
		}
		const physics::CollisionWorld* mesh =
			d.part >= 0 ? level.world->partCollision(d.object, d.part) : level.world->projectileCollision(d.object);
		if (!mesh) {
			continue;
		}
		std::vector<std::array<effects::Vec3, 3>> faces;
		mesh->forEachFaceNear(d.position, d.size * 0.5f * 1.4143f,
			[&](const physics::Vec3& p, const physics::Vec3& q, const physics::Vec3& r, uint32_t, uint32_t) {
				faces.push_back({p, q, r});
			});
		const auto pieces = effects::clipDecal(d.position, d.normal, d.tangent, d.size * 0.5f, d.frame, faces, 60, 0.01f);
		++decals;
		empty += pieces.empty() ? 1 : 0;
		float most = 0;
		for (const auto& p : pieces) {
			most = std::max(most, std::sqrt(physics::lengthSquared(p.position - d.position)));
		}
		worst = std::max(worst, most);
		far += most > d.size * 2 ? 1 : 0;
	}
	std::fprintf(stderr, "  %d decals on the EU Titan, %d with pieces off the hull (worst %.1f m), %d with none\n", decals,
		far, worst, empty);
	CHECK(decals > 10);
	CHECK(far == 0);
	CHECK(empty == 0); // the hit face always keeps its piece
}

// Wake_Island_2142 (gpm_ca 64): the two dock Titans are RCTitan trees in a
// mode that is not gpm_ti. Retail lists them in any mode and only the
// movement tick (0x00561e20) is gpm_ti's, so they keep their parts and stay put.
TEST(Titan_WakeStaticTitansKeepPartsAndStayPut)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Wake_Island_2142", 64, true, nullptr, false, nullptr, "gpm_ca");
	CHECK(level.loaded);
	if (!level.loaded) {
		return;
	}
	CHECK(level.world->titans().size() == 2);
	std::vector<physics::Vec3> before;
	for (int team = 1; team <= 2; ++team) {
		const auto* titan = level.titan(team);
		CHECK(titan != nullptr);
		if (!titan) {
			before.push_back({});
			continue;
		}
		CHECK(level.world->isTitan(titan->object));
		CHECK(!level.world->titanParts(team).empty());
		CHECK(titan->consoles > 0);
		before.push_back(titan->position);
	}
	level.run(20);
	for (int team = 1; team <= 2; ++team) {
		if (const auto* titan = level.titan(team)) {
			const physics::Vec3 d = titan->position - before[team - 1];
			CHECK(physics::lengthSquared(d) < 0.01f);
		}
	}
}

// A silo changing hands in Titan mode (Suez_Canal gpm_ti): the commander's
// conquest lines (wecapturedacp / welostacp, the HUD's events 0x48 / 0x49 in
// 0x00756b60) stay silent in a mode named with "ti"; the silo's own Radio
// says it (0x00656e80), friendly or enemy, ending in the silo's number
// (0x004d1770's count, "_%d") as the voice table's *silo_1..5 have it.
TEST(Titan_SiloCaptureVoiceIsTheSilosOwnWithItsNumber)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Suez_Canal", 48);
	if (!level.loaded) {
		return;
	}
	CHECK(level.world->spawnPlayer(2) != nullptr);
	const auto silos = level.world->missileSilos();
	CHECK(!silos.empty());
	sound::SoundManager manager(nullptr, level.templates);
	sound::GameSounds sounds(manager);
	GameAudio audio(*level.world, level.objects, level.templates, manager, sounds, nullptr);
	audio.autoRadio(); // the first scan: the objects with radio messages
	int checked = 0;
	for (size_t i = 0; i < silos.size(); ++i) {
		const auto& silo = silos[i];
		if (silo.controlPoint < 0 || silo.number < 1 || silo.number > 5) {
			continue;
		}
		const std::string n = "_" + std::to_string(silo.number);
		for (const int team : {2, 1}) {
			if (level.world->missileSilos()[i].team == team) {
				continue;
			}
			level.world->takeRadioHeard();
			level.world->setControlPointTeam(silo.controlPoint, team);
			level.run(1 / 30.0f);
			std::string said;
			for (const auto& sent : audio.autoRadio()) {
				said += sent.second + " ";
			}
			std::fprintf(stderr, "  silo %d (cp %d) to team %d: %s\n", silo.number, silo.controlPoint, team, said.c_str());
			CHECK(said.find((team == 2 ? "AUTO_TITAN_C_friendlycapturedsilo" : "AUTO_TITAN_C_enemycapturedsilo") + n + " ")
				!= std::string::npos);
			for (const auto& heard : level.world->takeRadioHeard()) {
				CHECK(heard.voice.find("AUTO_RULES_") != 0);
			}
			++checked;
		}
	}
	CHECK(checked >= 2);
}

// The parts' armour update (0x00654d80) is each armour's own, on the
// server in any mode: Wake's static dock Titans (gpm_ca) burn their core
// doors down under their criticalDamage as Titan mode's do.
TEST(Titan_WakeStaticTitanPartsBurnDownUnderCriticalDamage)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Wake_Island_2142", 64, true, nullptr, false, nullptr, "gpm_ca");
	CHECK(level.loaded);
	if (!level.loaded) {
		return;
	}
	uint32_t doors = 0;
	float most = 0;
	for (const auto& part : level.world->titanParts(1)) {
		if (part.kind == game::GameWorld::TitanPartInfo::CoreDoors) {
			doors = part.id;
			most = part.maxHitPoints;
		}
	}
	CHECK(doors != 0 && most == 10);
	if (!doors) {
		return;
	}
	const int attacker = level.world->addPlayer("Eu", 2, true);
	level.world->applyDamage(doors, 8, attacker); // to 2, under its criticalDamage 3
	CHECK(std::fabs(level.world->hitPoints(doors) - 2) < 1e-3f);
	level.run(1.1f);
	std::fprintf(stderr, "  the doors after a second under their critical damage: %.2f\n", level.world->hitPoints(doors));
	CHECK(std::fabs(level.world->hitPoints(doors) - 1) < 1e-3f);
}

// A Titan's collisionPart children (the gun hubs' cannons' base and barrel,
// 0x0063ccc0 with the cannon's mesh) are full mesh instances (0x006d8180):
// each response of the root's chain (0x006c0090), so the soldier pass
// meets their soldier LOD where the guns turn them (0x006c3890 with the
// part's instance) as it meets a vehicle's parts, not a copy at the rest
// pose (Titans.cpp titanLodParts).
TEST(Titan_SoldiersMeetTheGunsCollisionParts)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Minsk", 48);
	if (!level.loaded) {
		return;
	}
	for (int team = 1; team <= 2; ++team) {
		const auto* titan = level.titan(team);
		CHECK(titan != nullptr);
		if (!titan) {
			continue;
		}
		std::vector<physics::SoldierBody::Mover> movers;
		level.world->soldierMovers(titan->position, team == 1 ? 2 : 1, 0, 0, movers);
		size_t own = 0;
		for (const auto& mover : movers) {
			own += mover.owner == titan->object && mover.mesh ? 1 : 0;
		}
		const size_t parts = level.world->collisionPartCount(titan->object);
		std::fprintf(stderr, "  titan %d: %zu soldier movers of its own, %zu collision parts\n", team, own, parts);
		// The hull, then each part's soldier LOD once.
		CHECK(parts >= 6 && own == parts + 1);
	}
}

// A gunship pilot's rockets at the enemy Titan's underbelly guns. The guns
// are no ObjectManager objects (their hits go through the part ids), and
// retail's hit handlers (0x004ba440 -> slot 0x128 -> 0x004ba070) credit any
// damage dealt to an armoured object of a team. With the shield up the
// rockets stop at the force field (rocket material 55 against its 4118: a
// damage mod of 0, so 0x005a4dd0 never calls the damage and no marker); with
// it down they hurt the gun and the pilot's marker lights. A test for each
// below (every attempt loads its own level).
static void gunshipRocketsAtTheEnemyGunHub(const bool shieldDown)
{
 const char* dir = std::getenv("BF2142_GAME_DIR");
 if (!dir) return;
 for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
  if (!test::runs(mod)) continue;
  {
   // The gun hub's collision is its small children: sweep the aim until a
   // rocket lands (shield up: all of them end on the force field).
   int landed = 0, marked = 0;
   for (int attempt = 0; attempt < 25 && (shieldDown ? landed == 0 : attempt < 3); ++attempt) {
    TitanLevel level(dir, "Minsk", 48, true, mod);
    CHECK(level.loaded);
    if (!level.loaded) return;
    level.run(1);
    const auto* enemy = level.titan(1);
    CHECK(enemy != nullptr);
    if (!enemy) return;
    if (shieldDown) level.world->setHitPoints(enemy->object, 6e6f * 0.5f);
    level.run(1);
    game::GameWorld::TitanPartInfo hub {}, shield {};
    for (const auto& part : level.world->titanParts(1)) {
     if (part.kind == game::GameWorld::TitanPartInfo::Gun && part.name.find("groundcanone3") != std::string::npos && !hub.id) hub = part;
     if (part.kind == game::GameWorld::TitanPartInfo::Shield) shield = part;
    }
    CHECK(hub.id != 0);
    if (!hub.id) return;
    const int pilot = level.world->joinPlayer(2);
    CHECK(level.world->spawnSoldier(pilot));
    game::GameWorld::PlayerInfo info;
    CHECK(level.world->playerInfo(pilot, info));
    // The gunship hangs 70 m off the gun, nose to it, a little off the line.
    physics::Vec3 out = hub.position - enemy->position;
    out.y = 0;
    out = out * (1.0f / std::sqrt(physics::lengthSquared(out)));
    const physics::Vec3 side {out.z, 0, -out.x};
    const physics::Vec3 at = hub.position + out * 70.0f + side * (3.0f * (attempt % 5 - 2)) + physics::Vec3 {0, 2.0f * (attempt / 5 - 2), 0};
    world::Object* craft = level.objects.create(level.templates.find("us_ag"), {at.x, at.y, at.z},
     {std::atan2(-out.x, -out.z) * 57.29578f, 0, 0});
    CHECK(craft != nullptr);
    if (!craft) return;
    craft->setTeam(2);
    level.run(1 / 30.0f);
    if (craft->destroyed()) continue; // made inside a building there: wrecked at once (the helicopter exit), no boarding a wreck
    CHECK(level.world->setSoldierPosition(info.soldier, at - physics::Vec3 {0, 1, 0}));
    game::SoldierInput input; input.use = true;
    level.world->setInput(pilot, input); level.run(0.1f);
    input = {}; level.world->setInput(pilot, input); level.run(0.1f);
    CHECK(level.world->playerInfo(pilot, info) && info.vehicle == craft->id() && info.seat == 0);
    level.world->takeHitIndicator(pilot);
    const float gunWas = level.world->hitPoints(hub.id), shieldWas = level.world->hitPoints(shield.id);
    input.fire = true;
    level.world->setInput(pilot, input);
    bool flag = false; (void)flag;
    for (int tick = 0; tick < 75; ++tick) {
     level.run(1 / 30.0f);
     flag = level.world->takeHitIndicator(pilot) || flag;
    }
    const bool gunHurt = level.world->hitPoints(hub.id) < gunWas;
    landed += gunHurt;
    marked += gunHurt && flag;
    // Shield up the rockets stop at the force field (no damage to it or the
    // gun); a marker there can only be the hull's.
    if (!shieldDown) CHECK(!gunHurt && level.world->hitPoints(shield.id) == shieldWas);
   }
   std::fprintf(stderr, "  %s shield %s: gun hit %d, marker with it %d\n", mod, shieldDown ? "down" : "up", landed, marked);
   if (shieldDown) CHECK(landed > 0 && marked == landed);
  }
 }
}

TEST(Titan_GunshipRocketsAtTheEnemyGunHubRaiseTheHitmarker_ShieldUp) { gunshipRocketsAtTheEnemyGunHub(false); }
TEST(Titan_GunshipRocketsAtTheEnemyGunHubRaiseTheHitmarker_ShieldDown) { gunshipRocketsAtTheEnemyGunHub(true); }

// The shield up: the underbelly gun hubs sit on the force field's skin (hub 0's
// origin lies within a metre of it) and their collision hangs below it, so a
// rocket from below meets the gun first, hurts it (the pilot rockets' material
// against the hub's: 0.6) and marks; from the side it ends on the force field
// (mod 0: no damage, no marker). The meshes are the retail files.
TEST(Titan_ShieldUpRocketsFromBelowHurtTheGunHubAndMark)
{
 const char* dir = std::getenv("BF2142_GAME_DIR");
 if (!dir) return;
 for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
  if (!test::runs(mod)) continue;
  TitanLevel level(dir, "Minsk", 48, true, mod);
  CHECK(level.loaded);
  if (!level.loaded) continue;
  level.run(2);
  const int shooter = level.world->joinPlayer(2);
  game::GameWorld::TitanPartInfo hub {};
  for (const auto& part : level.world->titanParts(1)) {
   if (part.name.find("groundcanone3_00") != std::string::npos) hub = part;
  }
  CHECK(hub.id != 0);
  if (!hub.id) continue;
  for (const float elevation : {-70.0f, -20.0f, 0.0f}) {
   const float e = elevation * 0.0174533f;
   const physics::Vec3 d {std::cos(e), std::sin(e), 0};
   level.world->setHitPoints(hub.id, 1000);
   level.run(0.05f);
   level.world->takeHitIndicator(shooter);
   level.world->launchProjectile("US_AG_PilotWeapon_Projectile", hub.position + d * 90.0f, d * -200.0f, shooter);
   level.run(0.8f);
   const bool hurt = level.world->hitPoints(hub.id) < 1000, marked = level.world->takeHitIndicator(shooter);
   std::fprintf(stderr, "  %s shield up, rocket from %.0f deg: gun hurt %d, marker %d\n", mod, elevation, hurt, marked);
   if (elevation < 0) CHECK(hurt && marked);
   else CHECK(!hurt && !marked);
  }
 }
}

TEST(Titan_PointProjectileRespectsShieldFaceDirection)
{
	const char* dir = std::getenv("BF2142_GAME_DIR");
	if (!dir) return;
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		TitanLevel level(dir, "Suez_Canal", 48, true, mod);
		CHECK(level.loaded);
		if (!level.loaded) continue;
		level.run(2);
		const int shooter = level.world->joinPlayer(2);
		int tested = 0;
		for (const auto& gun : level.world->titanParts(1)) {
			if (gun.kind != game::GameWorld::TitanPartInfo::Gun ||
				gun.name.find("as_aacannon") == std::string::npos) continue;
			++tested;
			// At both mounts, 1.45 m above the gun origin is between the
			// inward-facing inner shell and outward-facing outer shell.
			auto fire = [&](float height, float speed) {
				const auto at = gun.position + physics::Vec3 {0, height, 0};
				const bool launched = level.world->launchProjectile("US_AG_PilotWeapon_Projectile", at, {0, speed, 0}, shooter);
				CHECK(launched);
				if (!launched) return false;
				const auto serial = level.world->projectiles().back().serial;
				level.run(0.1f);
				return std::any_of(level.world->projectiles().begin(), level.world->projectiles().end(),
					[serial](const auto& projectile) { return projectile.serial == serial; });
			};
			CHECK(fire(1.45f, 200)); // the outer shell's back face lets this through
			const auto impactCount = level.world->impacts().size();
			CHECK(!fire(6, -200)); // the same shell's front face stops this
			const auto& impacts = level.world->impacts();
			CHECK(impacts.size() > impactCount && impacts[impactCount].material == 4118);
		}
		CHECK(tested == 2);
	}
}

// A soldier standing on his own Titan's deck dies there (the reported
// Cerbere_Landing session, Remaster, the EU Titan): the body lies on the
// deck, not through the Titan on the ground below (the ragdoll's world,
// 0x008ab6b0: every object with collision near it, the Titan's parts too).
TEST(Titan_CorpseLiesOnTheDeck)
{
	REMASTER_ONLY();
	const char* dir = std::getenv("BF2142_GAME_DIR");
	if (!dir) {
		return;
	}
	for (const int team : {2, 1}) {
		TitanLevel level(dir, "Cerbere_Landing", 48, false, "mods/Project_Remaster_v17_Final");
		if (!level.loaded) {
			return;
		}
		anim::AnimationSystems systems {[&](const std::string& path, std::vector<uint8_t>& data) { return level.files.readFile(path, data); }};
		anim::registerAnimationConsoleMethods(level.console, systems);
		bool holders = false;
		level.world->setAnimationSystems(&systems, [&](const std::string& path) {
			std::string out;
			if (!holders) {
				holders = true;
				level.console.run("Objects/Soldiers/Common/Animations/ValueHolders.inc", {}, out);
			}
			return systems.get(path, [&] { level.console.run(path, {}, out); });
		});
		level.world->startRound();
		level.run(1);
		const auto* found = level.titan(team);
		CHECK(found);
		if (!found) {
			return;
		}
		const auto titan = *found;
		const world::Object* hull = level.objects.find(titan.object);
		const physics::Mat3 turn = physics::Mat3::fromYawPitchRoll({hull->rotation().x, hull->rotation().y, hull->rotation().z});
		// Spots on the decks fore and aft of the bridge (the Titans' decks
		// at 8.8 m and 7.0 m over their origins).
		for (const physics::Vec3 spot : {physics::Vec3 {4, 9.5f, -50}, physics::Vec3 {-6, 9.5f, -60}, physics::Vec3 {2, 9.5f, -5}}) {
			const int me = level.world->addPlayer("Me", team, false);
			level.world->setSpawnTitan(me, titan.object);
			CHECK(level.world->spawnSoldier(me));
			game::GameWorld::PlayerInfo info;
			level.world->playerInfo(me, info);
			level.world->setSoldierPosition(info.soldier, titan.position + turn.transform(spot));
			level.run(1);
			level.world->playerInfo(me, info);
			const float standing = turn.untransform(info.position - titan.position).y;
			const uint32_t soldier = info.soldier;
			level.world->suicide(soldier);
			CHECK(level.world->ragDoll(soldier) != nullptr);
			level.run(4);
			level.world->playerInfo(me, info);
			const world::Object* body = level.objects.find(soldier);
			const float lying = body ? turn.untransform(physics::Vec3 {body->position().x, body->position().y, body->position().z} - titan.position).y : -1e9f;
			std::fprintf(stderr, "  team %d at %.0f/%.0f: stood at %.2f over the Titan's origin, the body lies at %.2f\n", team, spot.x, spot.z, standing, lying);
			CHECK(standing > 6.5f && !info.alive);
			CHECK(std::fabs(lying - standing) < 1.0f);
			level.world->removePlayer(me);
		}
	}
}

// A kit dropped by a body on the Suez PAC Titan's cargo-bay floor (the
// reported Remaster session): placed by the scene ray as retail places it
// (0x00589890 -> 0x006fb610: the projectile LOD, front faces only). Mid-floor
// it lies on the floor. By the far wall (x 6.84 to 8.04 at z -40) the projectile
// floor stops 1.2 m short of the walkable one, so the ray passes on through
// the hull from inside (its faces' backs) to what is below; it stopped on the
// hull's inside at -8.0 when the ray took both sides. enhanced.titanKitFloors
// keeps it on the walkable floor there.
TEST(Titan_KitDropByCargoBayWall)
{
	REMASTER_ONLY();
	const char* dir = std::getenv("BF2142_GAME_DIR");
	if (!dir) {
		return;
	}
	TitanLevel level(dir, "Suez_Canal", 48, false, "mods/Project_Remaster_v17_Final", true);
	if (!level.loaded) {
		return;
	}
	anim::AnimationSystems systems {[&](const std::string& path, std::vector<uint8_t>& data) { return level.files.readFile(path, data); }};
	anim::registerAnimationConsoleMethods(level.console, systems);
	bool holders = false;
	level.world->setAnimationSystems(&systems, [&](const std::string& path) {
		std::string out;
		if (!holders) {
			holders = true;
			level.console.run("Objects/Soldiers/Common/Animations/ValueHolders.inc", {}, out);
		}
		return systems.get(path, [&] { level.console.run(path, {}, out); });
	});
	bool enhanced = true, floors = false;
	level.world->setTitanKitFloors(&enhanced, &floors);
	level.world->startRound();
	level.run(1);
	const int team = 1; // PAC
	const auto titan = *level.titan(team);
	const world::Object* hull = level.objects.find(titan.object);
	const physics::Mat3 turn = physics::Mat3::fromYawPitchRoll({hull->rotation().x, hull->rotation().y, hull->rotation().z});
	for (const bool on : {false, true}) {
		floors = on;
		for (const float x : {0.0f, 7.5f}) { // the body slides 0.2 m wallward by x 7.5
			const int me = level.world->joinPlayer(team);
			level.world->setSpawnTitan(me, titan.object);
			CHECK(level.world->spawnSoldier(me));
			game::GameWorld::PlayerInfo info;
			level.world->playerInfo(me, info);
			level.world->setSoldierPosition(info.soldier, titan.position + turn.transform({x, 0.5f, -40}));
			level.run(1.5f);
			level.world->playerInfo(me, info);
			const physics::Vec3 stood = turn.untransform(info.position - titan.position);
			const uint32_t soldier = info.soldier;
			const uint32_t kit = level.world->playerKitObject();
			CHECK(info.alive && kit != 0 && std::fabs(stood.y - 0.40f) < 0.3f);
			level.world->suicide(soldier);
			level.run(5);
			const world::Object* item = level.objects.find(kit);
			CHECK(item && level.world->isDroppedKit(kit));
			const physics::Vec3 lies = item ? turn.untransform(physics::Vec3 {item->position().x, item->position().y, item->position().z} - titan.position)
											: physics::Vec3 {0, -1e9f, 0};
			std::fprintf(stderr, "  titanKitFloors %d: stood at %.2f %.2f %.2f, kit at %.2f %.2f %.2f\n", on, stood.x, stood.y, stood.z,
				lies.x, lies.y, lies.z);
			if (x == 0 || on) {
				CHECK(std::fabs(lies.y - 0.40f) < 0.2f); // on the cargo-bay floor
			} else {
				CHECK(lies.y < -9); // through the hull, not on its inside
			}
			level.world->removePlayer(me);
		}
	}
}

// A gunship wrecked by a hard landing on its Titan's deck lies on its belly
// (the wreck's mesh has no springs), its gunner's exit place under the deck:
// it can't be boarded (0x005a98e0 skips a destroyed vehicle's entry points),
// so nobody gets out of it into the hull (the reported Cerbere_Landing fall).
TEST(Titan_WreckedGunshipOnTheDeckCantBeBoarded)
{
	REMASTER_ONLY();
	const char* dir = std::getenv("BF2142_GAME_DIR");
	if (!dir) {
		return;
	}
	TitanLevel level(dir, "Cerbere_Landing", 48, true, "mods/Project_Remaster_v17_Final");
	world::ObjectTemplate* ship = level.loaded ? level.templates.find("us_ag") : nullptr;
	if (!ship) {
		return;
	}
	level.run(1);
	const auto* found = level.titan(2);
	CHECK(found);
	if (!found) {
		return;
	}
	const auto titan = *found;
	const world::Object* hull = level.objects.find(titan.object);
	const physics::Mat3 turn = physics::Mat3::fromYawPitchRoll({hull->rotation().x, hull->rotation().y, hull->rotation().z});
	const physics::Vec3 at = titan.position + turn.transform({0, 19, -10}); // 8 m over the deck: wrecked on landing
	world::Object* vehicle = level.objects.create(ship, {at.x, at.y, at.z}, {hull->rotation().x, 0, 0});
	vehicle->setTeam(2);
	level.run(3);
	CHECK(vehicle->destroyed());
	const int me = level.world->addPlayer("Me", 2, false);
	level.world->setSpawnTitan(me, titan.object);
	CHECK(level.world->spawnSoldier(me));
	game::GameWorld::PlayerInfo info;
	level.world->playerInfo(me, info);
	const world::Vec3 v = vehicle->position();
	level.world->setSoldierPosition(info.soldier, {v.x + 1.5f, v.y, v.z});
	game::SoldierInput use;
	use.use = true;
	level.world->setInput(me, use);
	level.run(1 / 30.0f);
	level.world->setInput(me, {});
	level.run(1);
	level.world->playerInfo(me, info);
	std::fprintf(stderr, "  wrecked gunship (hp %.0f): soldier in %u, at %.2f over the Titan's origin\n", level.world->hitPoints(vehicle->id()), info.vehicle,
		turn.untransform(info.position - titan.position).y);
	CHECK(info.vehicle != vehicle->id());
}


// The jump state (0x005ef250 -> 0x005eef80) reads the node's slot 0x64, the
// tick's displacement x 30 (0x006c5920), not its integrated velocity. On
// Camp_Gibraltar's roof west of the Tollbooth a running soldier leaves the
// roof for a few ticks at the 2.3 cm step between two meshes (z 208): it
// rises and settles by a centimetre or two while the integrated velocity
// holds the cancelled push into the surface, past anim_startLandAtSpeed
// (-0.5 m/s), so read from it the hop played a land sound. Over a sweep of
// headings no land sound may come in a tick the soldier didn't fall at that
// speed. At the parapet (z 211.03) a landing is real on some headings: as
// the soldier runs into the wall, the sphere at 0.9 m meets its top edge
// (y 24.375) with a radial normal (0, 0.49, -0.87), whose cancelled velocity
// (0x006c24b0, per axis 0x006b6b60) lifts him about 5 cm, and he falls back
// at over 1 m/s; how far he gets into the wall in that tick decides it.
TEST(Physics_GibraltarRoofHopsMakeNoLandSound)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Camp_Gibraltar", 32, false, nullptr, true, nullptr, "gpm_cq");
	if (!level.loaded) {
		return;
	}
	anim::AnimationSystems systems {[&](const std::string& path, std::vector<uint8_t>& data) { return level.files.readFile(path, data); }};
	anim::registerAnimationConsoleMethods(level.console, systems);
	bool holders = false;
	level.world->setAnimationSystems(&systems, [&](const std::string& path) {
		std::string out;
		if (!holders) {
			holders = true;
			level.console.run("Objects/Soldiers/Common/Animations/ValueHolders.inc", {}, out);
		}
		return systems.get(path, [&] { level.console.run(path, {}, out); });
	});
	level.world->startRound();
	// The jump and land sounds are the footstep set's slot 3: named apart here.
	for (uint32_t surface = 0; surface < 256; ++surface) {
		if (level.materials.cell(5500, surface)) {
			auto& sounds = level.materials.createCell(5500, surface).soundTemplates;
			sounds.resize(std::max<size_t>(sounds.size(), 4));
			sounds[3] = "S_Land";
		}
	}
	const int id = level.world->joinPlayer(1);
	CHECK(level.world->spawnSoldier(id));
	level.run(0.5f);
	game::GameWorld::PlayerInfo info;
	level.world->playerInfo(id, info);
	const physics::SoldierBody* body = level.world->soldierBody(id);
	bool cancelledPushSeen = false;
	for (const float heading : {-20.0f, -10.0f, -5.0f, 0.0f, 5.0f, 10.0f, 15.0f, 20.0f, 25.0f, 30.0f, 37.86f, 45.0f}) {
		game::SoldierInput input;
		level.world->setInput(id, input);
		CHECK(level.world->setSoldierPosition(info.soldier, {43.4f, 23.4f, 205}));
		level.run(0.3f);
		// Turned as a mouse turns, the look read back each tick: standing,
		// the head twists at most 40 degrees (0x005890a0) and the body takes
		// the rest, so one tick's turn by the whole angle overshoots.
		for (int i = 0; i < 60; ++i) {
			game::GameWorld::PlayerInfo now;
			level.world->playerInfo(id, now);
			const float off = std::remainder(heading - now.yaw, 360.0f);
			if (std::fabs(off) < 0.01f) {
				break;
			}
			input.turn = std::clamp(off, -30.0f, 30.0f);
			level.world->setInput(id, input);
			level.world->tick(1 / 30.0f);
		}
		input.turn = 0;
		level.world->setInput(id, input);
		level.run(0.3f);
		(void)level.world->takeSounds();
		input.throttle = 1;
		int airborne = 0, landings = 0, unfallen = 0;
		physics::Vec3 last = body->position;
		for (int i = 0; i < 80; ++i) {
			level.world->setInput(id, input);
			level.world->tick(1 / 30.0f);
			const float measured = (body->position.y - last.y) * 30; // the tick's displacement x 30
			last = body->position;
			if (!body->onGround()) {
				++airborne;
				cancelledPushSeen = cancelledPushSeen
					|| (body->velocity.y < anim::SoldierJumpAnimation::kStartLandAtSpeed
						&& measured >= anim::SoldierJumpAnimation::kStartLandAtSpeed);
			}
			for (const auto& sound : level.world->takeSounds()) {
				if (sound.sound == "S_Land") {
					++landings;
					unfallen += measured >= anim::SoldierJumpAnimation::kStartLandAtSpeed;
				}
			}
		}
		const physics::Vec3 at = body->position;
		std::fprintf(stderr, "  heading %.2f: over the roof to z %.2f, %d ticks in the air, %d land sounds, %d not falling\n",
			heading, at.z, airborne, landings, unfallen);
		CHECK(at.z > 210.5f && at.y < 24.5f); // reached the parapet, still on the roof
		CHECK(airborne > 0);
		CHECK(unfallen == 0);
	}
	// Some hop held a velocity into the surface the soldier didn't fall at.
	CHECK(cancelledPushSeen);
}

// Camp_Gibraltar, the guard wall tops west of the Tollbooth: running or
// sprinting along +z at x 43 the soldier crosses guardwall_12m_railinghole_c's
// top (y 23.331, to z 208) onto guardwall_90deg_c's (y 23.354), whose
// soldier LOD has a 0.58 m riser at z 207.994. The riser's top edge gives the lowest
// sphere a radial contact (0x006bede0: centre minus the edge's nearest point;
// the per-face edge flags that would give the face's normal instead, 0x006bf1ca,
// are never set: 0x006e1f50's body is unreachable), whose cancelled velocity
// lifts a sprinting soldier off for a few ticks, as the retail contact code
// does (0x006c24b0, 0x006c48c0; the materials' elasticity is 0). The jump
// state reads the measured velocity (0x005ef4b7 passes slot 0x64's,
// 0x006c5920: the displacement x 30), so a land sound needs a fall past
// -0.5 m/s: running along x 43.4 the soldier stays down; sprinting, it may
// land with one.
TEST(Physics_GibraltarRoofSeamHops)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Camp_Gibraltar", 32, false, nullptr, true, nullptr, "gpm_cq");
	if (!level.loaded) {
		return;
	}
	anim::AnimationSystems systems {[&](const std::string& path, std::vector<uint8_t>& data) { return level.files.readFile(path, data); }};
	anim::registerAnimationConsoleMethods(level.console, systems);
	bool holders = false;
	level.world->setAnimationSystems(&systems, [&](const std::string& path) {
		std::string out;
		if (!holders) {
			holders = true;
			level.console.run("Objects/Soldiers/Common/Animations/ValueHolders.inc", {}, out);
		}
		return systems.get(path, [&] { level.console.run(path, {}, out); });
	});
	level.world->startRound();
	const int id = level.world->joinPlayer(1);
	CHECK(level.world->spawnSoldier(id));
	level.run(0.5f);
	game::GameWorld::PlayerInfo info;
	level.world->playerInfo(id, info);
	game::SoldierInput face;
	face.turn = level.world->soldierBody(id)->yawDegrees; // to +z
	level.world->setInput(id, face);
	level.world->tick(1 / 30.0f);
	level.world->setInput(id, {});
	level.run(2);
	struct Run {
		int airborne = 0, landings = 0;
		float lift = 0, seamSpeed = 0, endZ = 0, drift = 0;
	};
	const auto cross = [&](bool sprint) {
		Run run;
		level.world->setInput(id, {});
		CHECK(level.world->setSoldierPosition(info.soldier, {43.4f, 23.331f, 199}));
		level.run(1);
		game::SoldierInput input;
		input.throttle = 1;
		input.sprint = sprint;
		physics::Vec3 last = level.world->soldierBody(id)->position;
		(void)level.world->takeSounds();
		for (int i = 0; i < 90 && level.world->soldierBody(id)->position.z < 210.5f; ++i) {
			level.world->setInput(id, input);
			level.world->tick(1 / 30.0f);
			const physics::SoldierBody& body = *level.world->soldierBody(id);
			const physics::Vec3 moved = body.position - last;
			last = body.position;
			// Keep heading +z: turn by the way it went.
			input.turn = std::hypot(moved.x, moved.z) > 0.05f ? -std::atan2(moved.x, moved.z) * 57.29578f * 0.5f : 0.0f;
			const bool seam = body.position.z > 207.5f && body.position.z < 209;
			if (seam) {
				run.airborne += body.onGround() ? 0 : 1;
				run.lift = std::max(run.lift, body.position.y - 1 - 23.354f);
				run.seamSpeed = std::max(run.seamSpeed, std::hypot(moved.x, moved.z) * 30);
			}
			run.drift = std::max(run.drift, std::fabs(body.position.x - 43.4f));
			// Footsteps play on the ground only (+0xf9); in the air the set's
			// sound is the jump's or the landing's.
			const size_t sounds = level.world->takeSounds().size();
			if (seam && !body.onGround()) {
				run.landings += static_cast<int>(sounds);
			}
		}
		run.endZ = level.world->soldierBody(id)->position.z;
		std::fprintf(stderr, "  %s over the seam at %.2f m/s (drift %.2f m): %d ticks in the air, %.3f m up, %d jump/land sounds\n",
			sprint ? "sprinting" : "running", run.seamSpeed, run.drift, run.airborne, run.lift, run.landings);
		return run;
	};
	// Characterisation of the port (the retail contact code gives the same
	// edge normal and cancel; the hop's size in retail is not measured): the
	// user's line, at full speed, off by a few centimetres for a few ticks.
	const Run running = cross(false);
	const Run sprinting = cross(true);
	CHECK(running.endZ > 209 && sprinting.endZ > 210 && sprinting.drift < 0.1f && sprinting.seamSpeed > 6);
	CHECK(running.landings == 0);
	CHECK(sprinting.airborne <= 5 && sprinting.lift < 0.05f && sprinting.landings <= 1);
}

// The same seam with the weapon in hand: the hop leaves the ground for a few
// ticks, but the soldier deviation's misc part grows only while the jump or
// lie key is held (0x0058ac90 -> 0x0058b508 -> 0x005c24f0 -> 0x005de980),
// never for being in the air, so the crosshair doesn't bloom.
TEST(Weapons_GibraltarSeamHopKeepsMiscDeviation)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Camp_Gibraltar", 32, false, nullptr, true, nullptr, "gpm_cq");
	if (!level.loaded) {
		return;
	}
	anim::AnimationSystems systems {[&](const std::string& path, std::vector<uint8_t>& data) { return level.files.readFile(path, data); }};
	anim::registerAnimationConsoleMethods(level.console, systems);
	bool holders = false;
	level.world->setAnimationSystems(&systems, [&](const std::string& path) {
		std::string out;
		if (!holders) {
			holders = true;
			level.console.run("Objects/Soldiers/Common/Animations/ValueHolders.inc", {}, out);
		}
		return systems.get(path, [&] { level.console.run(path, {}, out); });
	});
	level.world->startRound();
	const int id = level.world->joinPlayer(1);
	CHECK(level.world->spawnSoldier(id));
	level.run(0.5f);
	game::GameWorld::PlayerInfo info;
	level.world->playerInfo(id, info);
	game::SoldierInput face;
	face.turn = level.world->soldierBody(id)->yawDegrees; // to +z
	level.world->setInput(id, face);
	level.world->tick(1 / 30.0f);
	level.world->setInput(id, {});
	level.run(2);
	for (const bool sprint : {false, true}) {
		level.world->setInput(id, {});
		CHECK(level.world->setSoldierPosition(info.soldier, {43.4f, 23.331f, 199}));
		level.run(1);
		game::SoldierInput input;
		input.throttle = 1;
		input.sprint = sprint;
		physics::Vec3 last = level.world->soldierBody(id)->position;
		float lastDeviation = level.world->weaponDeviation(id), rise = 0;
		int airborne = 0;
		for (int i = 0; i < 90 && level.world->soldierBody(id)->position.z < 210.5f; ++i) {
			level.world->setInput(id, input);
			level.world->tick(1 / 30.0f);
			const physics::SoldierBody& body = *level.world->soldierBody(id);
			const physics::Vec3 moved = body.position - last;
			last = body.position;
			input.turn = std::hypot(moved.x, moved.z) > 0.05f ? -std::atan2(moved.x, moved.z) * 57.29578f * 0.5f : 0.0f;
			const float deviation = level.world->weaponDeviation(id);
			if (body.position.z > 207.5f && body.position.z < 209) {
				airborne += body.onGround() ? 0 : 1;
				rise = std::max(rise, deviation - lastDeviation);
			}
			lastDeviation = deviation;
		}
		std::fprintf(stderr, "  %s over the seam: %d ticks in the air, deviation %.2f, largest rise a tick %.2f\n",
			sprint ? "sprinting" : "running", airborne, lastDeviation, rise);
		CHECK(lastDeviation > 0); // a weapon with a soldier deviation in hand
		CHECK(rise < 1);
		if (sprint) {
			CHECK(airborne > 0); // the hop itself is unchanged
		}
	}
}

// The misc flag's keys (0x0058ac90..0x0058acf0): holding PIAction or PILie
// raises the misc part the same tick, on the ground or not; PIAction counts
// for nothing while the get-up time (+0x3fc) runs.
TEST(Weapons_JumpAndLieKeysRaiseMiscDeviation)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Camp_Gibraltar", 32, false, nullptr, true, nullptr, "gpm_cq");
	if (!level.loaded) {
		return;
	}
	level.world->startRound();
	const int id = level.world->joinPlayer(1);
	CHECK(level.world->spawnSoldier(id));
	game::GameWorld::PlayerInfo info;
	level.world->playerInfo(id, info);
	CHECK(level.world->setSoldierPosition(info.soldier, {43.4f, 23.331f, 199}));
	const auto settle = [&](game::SoldierInput input) {
		level.world->setInput(id, input);
		level.run(12); // the misc part decays (0.04 a tick from 9 at the slowest)
		return level.world->weaponDeviation(id);
	};
	const auto riseOnce = [&](game::SoldierInput input) {
		const float before = level.world->weaponDeviation(id);
		level.world->setInput(id, input);
		level.world->tick(1 / 30.0f);
		return level.world->weaponDeviation(id) - before;
	};
	const float rest = settle({});
	CHECK(rest > 0); // a weapon with a soldier deviation in hand
	game::SoldierInput lie;
	lie.lieKey = true;
	const float lieRise = riseOnce(lie);
	settle({});
	game::SoldierInput jump;
	jump.jump = true;
	const float jumpRise = riseOnce(jump);
	// Up from prone with the jump key held: a tick before the get-up time
	// starts (0x005889d0 sets it after the flag, 0x0058b4a2), then none.
	game::SoldierInput prone;
	prone.pose = game::SoldierPose::Prone;
	settle(prone);
	// The tick the jump key gets him up the port masks the jump but keeps the raw key.
	game::SoldierInput rise;
	rise.jumpKey = true;
	const float riseTick = riseOnce(rise);
	riseOnce(jump);
	float getUpRise = -1;
	for (int i = 0; i < 20; ++i) {
		getUpRise = std::max(getUpRise, riseOnce(jump));
	}
	std::fprintf(stderr, "  rest %.2f: lie key +%.2f, jump key +%.2f, jump key getting up %+.2f\n", rest, lieRise, jumpRise,
		getUpRise);
	CHECK(lieRise > 1);
	CHECK(jumpRise > 1);
	CHECK(riseTick > 1);
	CHECK(getUpRise < 0.01f);
}

// The stance's modifier (0x005dec46): a soldier with no parent (+0x34) off
// the ground (its node's +0xf9) takes devModStand, whatever his pose.
TEST(Weapons_AirborneSoldierTakesStandModifier)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Camp_Gibraltar", 32, false, nullptr, true, nullptr, "gpm_cq");
	if (!level.loaded) {
		return;
	}
	level.world->startRound();
	const int id = level.world->joinPlayer(1);
	CHECK(level.world->spawnSoldier(id));
	game::GameWorld::PlayerInfo info;
	level.world->playerInfo(id, info);
	CHECK(level.world->setSoldierPosition(info.soldier, {43.4f, 23.331f, 199}));
	level.world->setInput(id, {});
	level.run(3);
	const float stand = level.world->weaponDeviation(id);
	game::SoldierInput crouch;
	crouch.pose = game::SoldierPose::Crouch;
	level.world->setInput(id, crouch);
	level.run(3);
	const float crouched = level.world->weaponDeviation(id);
	CHECK(level.world->setSoldierPosition(info.soldier, {43.4f, 27, 199}));
	float air = 0;
	int airborne = 0;
	for (int i = 0; i < 10; ++i) {
		level.world->tick(1 / 30.0f);
		if (!level.world->soldierBody(id)->onGround()) {
			++airborne;
			air = level.world->weaponDeviation(id);
		}
	}
	std::fprintf(stderr, "  standing %.3f, crouched %.3f, crouched in the air %.3f (%d ticks up)\n", stand, crouched, air, airborne);
	CHECK(std::fabs(stand - crouched) > 0.05f); // the weapon's modifiers differ
	CHECK(airborne >= 5);
	CHECK(std::fabs(air - stand) < 0.01f);
}

// Seen in first person the soldier steps by the cycle the view hands over
// (0x005ef7f0 with view 0: the weapon's first-person system), not by his
// third-person one: a 1 s cycle gives two steps a second; one with no
// cycle (length -1) gives none. Unfed, the third-person cycle steps.
TEST(GameWorld_FirstPersonCycleDrivesTheFootsteps)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	TitanLevel level(gameDir, "Camp_Gibraltar", 32, false, nullptr, true, nullptr, "gpm_cq");
	if (!level.loaded) return;
	anim::AnimationSystems systems {[&](const std::string& path, std::vector<uint8_t>& data) { return level.files.readFile(path, data); }};
	anim::registerAnimationConsoleMethods(level.console, systems);
	bool holders = false;
	level.world->setAnimationSystems(&systems, [&](const std::string& path) {
		std::string out;
		if (!holders) {
			holders = true;
			level.console.run("Objects/Soldiers/Common/Animations/ValueHolders.inc", {}, out);
		}
		return systems.get(path, [&] { level.console.run(path, {}, out); });
	});
	level.world->startRound();
	const int id = level.world->joinPlayer(1);
	CHECK(level.world->spawnSoldier(id));
	level.run(2);
	const auto walk = [&](int feed) { // 0 unfed, 1 a 1 s cycle, 2 none
		game::SoldierInput input;
		input.throttle = 1;
		for (int i = 0; i < 30; ++i) {
			level.world->setInput(id, input);
			level.world->tick(1 / 30.0f);
		}
		(void)level.world->takeSounds();
		int steps = 0;
		for (int i = 0; i < 90; ++i) {
			if (feed) level.world->setFirstPersonWalkCycle(id, feed == 1 ? 1.0f : -1.0f, feed == 1 ? std::fmod(i / 30.0f, 1.0f) : -1.0f);
			level.world->setInput(id, input);
			level.world->tick(1 / 30.0f);
			for (const auto& s : level.world->takeSounds()) steps += s.sound.rfind("S_Walk", 0) == 0 || s.sound.rfind("S_Sprint", 0) == 0;
		}
		level.world->setInput(id, {});
		level.run(1);
		return steps;
	};
	const int unfed = walk(0), fed = walk(1), none = walk(2);
	std::fprintf(stderr, "  steps in 3 s: third person %d, a 1 s first-person cycle %d, none %d\n", unfed, fed, none);
	CHECK(unfed >= 7 && fed >= 5 && fed <= 7 && none <= 1);
}

// Retail 0x005ef56a scales horizontal speed in first person (+0x2f0 == 0) by
// 1.7 crouched and 3.0 prone (because 1p has only 1p_move, normal 4.2), while
// third person (+0x2f0 == 1) takes raw speed into 3p_crouch_move / 3p_prone_move.
TEST(PlayerCamera_FirstPersonCrouchAndProneScaleFootstepCadence)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	TitanLevel level(gameDir, "Camp_Gibraltar", 32, false, nullptr, true, nullptr, "gpm_cq");
	if (!level.loaded) return;
	anim::AnimationSystems systems {[&](const std::string& path, std::vector<uint8_t>& data) { return level.files.readFile(path, data); }};
	anim::registerAnimationConsoleMethods(level.console, systems);
	bool holders = false;
	const auto load = [&](const std::string& path) {
		std::string out;
		if (!holders) {
			holders = true;
			level.console.run("Objects/Soldiers/Common/Animations/ValueHolders.inc", {}, out);
		}
		return systems.get(path, [&] { level.console.run(path, {}, out); });
	};
	level.world->setAnimationSystems(&systems, load);
	level.world->startRound();
	const int id = level.world->joinPlayer(1);
	CHECK(level.world->spawnSoldier(id));
	PlayerCamera camera(*level.world, systems, load);
	const auto measure = [&](game::SoldierPose pose, bool firstPerson) {
		game::SoldierInput input;
		input.pose = pose;
		input.throttle = 1;
		for (int i = 0; i < 45; ++i) {
			level.world->setInput(id, input);
			level.world->tick(1 / 30.0f);
			if (firstPerson) camera.tick(1 / 30.0f);
		}
		(void)level.world->takeSounds();
		int steps = 0;
		for (int i = 0; i < 120; ++i) {
			level.world->setInput(id, input);
			level.world->tick(1 / 30.0f);
			if (firstPerson) camera.tick(1 / 30.0f);
			for (const auto& s : level.world->takeSounds()) {
				steps += s.sound.rfind("S_Walk", 0) == 0 || s.sound.rfind("S_Sprint", 0) == 0
					|| s.sound.rfind("S_Prone", 0) == 0;
			}
		}
		level.world->setInput(id, {});
		for (int i = 0; i < 30; ++i) {
			level.world->tick(1 / 30.0f);
			if (firstPerson) camera.tick(1 / 30.0f);
		}
		return steps;
	};
	const int crouch1p = measure(game::SoldierPose::Crouch, true);
	const int prone1p = measure(game::SoldierPose::Prone, true);
	const int crouch3p = measure(game::SoldierPose::Crouch, false);
	const int prone3p = measure(game::SoldierPose::Prone, false);
	std::fprintf(stderr, "  4 s steps: crouch 1P=%d 3P=%d, prone 1P=%d 3P=%d\n",
		crouch1p, crouch3p, prone1p, prone3p);
	// 1P crouched (~3.4/4.2 -> ~2.5 steps/s -> ~10 in 4 s; unscaled would be ~5-6)
	// 1P prone (~2.4/4.2 -> ~1.7 steps/s -> ~7 in 4 s; unscaled would be ~2)
	// 3P crouched (~2.0/1.7 -> ~10 in 4 s; wrongly x1.7 scaled would be ~16+)
	// 3P prone (~0.8/0.7 -> ~8 in 4 s; wrongly x3.0 scaled would be ~20+)
	CHECK(crouch1p >= 8 && crouch1p <= 13);
	CHECK(prone1p >= 5 && prone1p <= 9);
	CHECK(crouch3p >= 6 && crouch3p <= 13);
	CHECK(prone3p >= 5 && prone3p <= 12);
}
// Riders on a moving Titan: standing, crouched and prone on its deck, or
// walking, sprinting and jumping about it, for 30 s. The Titan's node
// sleeps (isSleeping 1) and nothing wakes it: its node's tick skips the
// sleep test for a Titan (0x006c9060's start, 0x00561d90), a major actor
// is woken by no minor one's mass shares (0x006b6cc0), and its
// explosionForceMod 0 gives the blasts no push. So it is no heavy mover
// for the soldier physics' crush and run-over (0x006c48c0, 0x006c2e50:
// slot 0x14c), and a rider's own velocity is relative to it (the carry,
// 0x006ca660 / 0x006ca3b0): none of its contacts is fast enough for a
// road kill (0x005a43c0).
static int ridersOnAMovingDeck(const char* map, int team, bool move)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return 0;
	}
	TitanLevel level(gameDir, map, 48);
	if (!level.loaded) {
		return 0;
	}
	CHECK(level.world->moveTitan(team, 300, -200) == game::GameWorld::TitanMove::Accepted);
	level.run(10);
	const auto titan = *level.titan(team);
	const world::Object* object = level.objects.find(titan.object);
	const physics::Mat3 turn = physics::Mat3::fromYawPitchRoll({object->rotation().x, object->rotation().y, object->rotation().z});
	std::vector<int> ids;
	// Over the spawn room's deck, 10.6 m up 35-50 m aft (Titan_BotsManHalfTheGuns).
	for (const physics::Vec3& spot : {physics::Vec3 {0, 11.5f, -40}, {3, 11.5f, -45}, {-3, 11.5f, -35}, {0, 11.5f, -50}}) {
		const int id = level.world->addPlayer("Rider", team, false);
		level.world->setSpawnTitan(id, titan.object);
		if (!level.world->spawnSoldier(id)) {
			continue;
		}
		game::GameWorld::PlayerInfo info;
		level.world->playerInfo(id, info);
		CHECK(level.world->setSoldierPosition(info.soldier, titan.position + turn.transform(spot)));
		ids.push_back(id);
	}
	CHECK(ids.size() == 4);
	float travelled = 0;
	for (int tick = 0; tick < 30 * 30; ++tick) {
		for (size_t i = 0; i < ids.size(); ++i) {
			game::SoldierInput in;
			if (!move) {
				in.pose = i == 1 ? game::SoldierPose::Crouch : i == 3 ? game::SoldierPose::Prone : game::SoldierPose::Stand;
			} else if ((tick / 60) % 2 == 0) {
				in.throttle = 1;
				in.turn = i % 2 ? 2.0f : -2.0f;
				in.sprint = i >= 2;
				in.jump = tick % 45 == static_cast<int>(i) * 7;
			}
			level.world->setInput(ids[i], in);
		}
		const physics::Vec3 before = level.titan(team)->position;
		level.world->tick(1 / 30.0f);
		travelled += std::sqrt(physics::lengthSquared(level.titan(team)->position - before));
	}
	int deaths = 0;
	for (const int id : ids) {
		game::GameWorld::PlayerInfo info;
		level.world->playerInfo(id, info);
		deaths += info.alive ? 0 : 1;
	}
	std::fprintf(stderr, "  %s, team %d's Titan (%.1f m in 30 s, asleep %d), riders %s: %d of %zu died\n", map, team, travelled,
		level.world->bodyAsleep(titan.object), move ? "moving" : "still", deaths, ids.size());
	CHECK(travelled > 5); // it moved under them
	CHECK(level.world->bodyAsleep(titan.object));
	return deaths;
}

// The radius trigger's target test (0x005e8e35): without
// radiusDetonateWithAirVehicles it refuses a target whose node touches
// nothing (slot 0x1b8), and a Titan's never does; a tank on the ground sets
// off a round with the flag or without.
TEST(Titan_RadiusTriggerTakesATitanAsAirborne)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Suez_Canal", 48);
	for (const char* flag : {"0", "1"}) {
		auto& s = level.templates.create("GenericProjectile", std::string("trigger_") + flag)->settings();
		s["detonation.explosionDamage"] = "0";
		s["detonation.triggerRadius"] = "0.5";
		s["detonation.triggerType"] = "MTYVehicle";
		s["detonation.radiusDetonateWithAirVehicles"] = flag;
		s["gravityModifier"] = "0";
		s["timeToLive"] = "CRD_NONE/5/0/0";
	}
	const auto goesOff = [&](const char* round, const physics::Vec3& at) {
		CHECK(level.world->launchProjectile(round, at, {0, 0.01f, 0}));
		const auto serial = level.world->projectiles().back().serial;
		level.run(0.6f); // two polls
		const auto& all = level.world->projectiles();
		return std::none_of(all.begin(), all.end(), [&](const game::Projectile& p) { return p.alive && p.serial == serial; });
	};
	for (const int team : {1, 2}) {
		const auto titan = *level.titan(team);
		const auto turn = level.objects.find(titan.object)->rotation();
		const physics::Vec3 overDeck = titan.position
			+ physics::Mat3::fromYawPitchRoll({turn.x, turn.y, turn.z}).transform({0, team == 2 ? 10.3f : 12.2f, -5});
		CHECK(!goesOff("trigger_0", overDeck));
		CHECK(goesOff("trigger_1", overDeck));
	}
	const float ground = level.heightmaps.primary()->heightAt(60, -128);
	const world::Object* tank = level.objects.create(level.templates.find("eu_tank"), {60, ground + 1, -128});
	level.run(4);
	physics::Vec3 low, high;
	CHECK(level.world->objectBox(tank->id(), low, high));
	const physics::Vec3 onTank {tank->position().x, tank->position().y + high.y - 0.1f, tank->position().z};
	CHECK(goesOff("trigger_0", onTank));
	CHECK(goesOff("trigger_1", onTank));
}

TEST(Titan_RidersSurviveAMovingDeck)
{
	for (const char* map : {"Minsk", "Suez_Canal"}) {
		for (const bool move : {false, true}) {
			CHECK(ridersOnAMovingDeck(map, map[0] == 'M' ? 1 : 2, move) == 0);
		}
	}
}

// An enemy soldier on a stationary Titan whose shield is down (the playtest:
// "splattered" walking about its roof). Every hurt he takes is one of the two
// retail rules, nothing from the walking itself:
// - the vehicle bay's forcefield (as_titan_vb_shield, eu_forcefield_big: a
//   SimpleObject child of the root, no armour, so the outer shield's wreck
//   at 60 % leaves it standing) has no soldier LOD, so soldiers meet its
//   vehicle LOD (the loader 0x006e4880 sets the soldier LOD index +0x18 to
//   the vehicle's +0x14 when missing), every face of which is
//   force_deathmat 0x29a; its collisionGroups (0x100 PAC, 0x200 EU) let
//   only its own team through (0x006c3890: the soldier's team 1 against
//   bit 0x100, 2 against 0x200). The contact is a road kill (0x005a43c0)
//   whose material 0x29a skips the speed limit: dead at any speed. It is
//   the wall between the roof and the rear deck;
// - a drop onto the hull over 10 m/s (0x005a43c0's limit, *0x00a6a794;
//   the Titan stands still, so not 3), (v - 10) x v x the mass factor
//   (0x005a2ca0: both nodes mobile, slot 0x164 a class constant, 1 on the
//   mobile node 0x006a10e0 even asleep, so the Titan's 1e6 over the
//   soldier's 200, at most 3). With gravity 14.73 the roof-to-deck drop
//   (6.6 m) meets it at 12-13 m/s: 80-120.
// No fall height is kept anywhere (retail's damage is the contact's speed
// only: 0x005a3db0 for the ground, 0x005a43c0 for objects), so nothing a
// vehicle leaves behind carries over.
namespace {

struct WalkLog {
	int deaths = 0, shieldDeaths = 0, falls = 0, crushes = 0, unexplained = 0;
};

// Walks player `id` about for `seconds`; every hurt is sorted by the
// fastest the soldier went in the four ticks before it. `craft`: a
// vehicle parked on the Titan, still settling (awake), which squashes
// a soldier who walks into a gap under it faster than 3 m/s relative to
// it and gets stuck there (the solve, 0x006c48c0, compares the heavy
// mover's point velocity with the soldier's own: his own walk counts).
void walkAbout(TitanLevel& level, int id, const game::GameWorld::TitanInfo& titan, const physics::Mat3& turn, float seconds,
	int variant, WalkLog& log, const char* label, uint32_t craft = 0)
{
	game::GameWorld::PlayerInfo info;
	level.world->playerInfo(id, info);
	float hp = info.alive ? level.world->hitPoints(info.soldier) : 0.0f;
	float recent[4] = {};
	for (int tick = 0; tick < static_cast<int>(seconds * 30) && info.alive; ++tick) {
		game::SoldierInput in;
		const int phase = (tick / 45) % 6;
		in.throttle = phase == 3 ? -1.0f : phase == 4 ? 0.0f : 1.0f;
		in.strafe = phase == 1 ? 1.0f : phase == 4 ? -1.0f : 0.0f;
		in.sprint = phase == 2 || phase == 5;
		in.turn = (variant % 2 ? 3.0f : -3.0f) * (phase == 2 ? 0.5f : 1.0f);
		in.jump = tick % 97 == variant % 97;
		level.world->setInput(id, in);
		level.world->tick(1 / 30.0f);
		level.world->playerInfo(id, info);
		const float now = info.alive ? level.world->hitPoints(info.soldier) : 0.0f;
		float fast = std::sqrt(physics::lengthSquared(info.velocity));
		for (const float v : recent) {
			fast = std::max(fast, v);
		}
		recent[tick % 4] = std::sqrt(physics::lengthSquared(info.velocity));
		const physics::Vec3 at = turn.untransform(info.position - titan.position);
		if (at.y < -25) {
			break; // off the Titan, down to the ground
		}
		if (now > hp - 0.01f) {
			hp = now;
			continue;
		}
		const char* kind = "unexplained";
		physics::Vec3 craftAt, craftVelocity;
		const bool nearCraft = craft && level.world->bodyMotion(craft, craftAt, craftVelocity) && !level.world->bodyAsleep(craft)
			&& physics::lengthSquared(craftAt - info.position) < 8 * 8;
		if (fast >= 9.5f) {
			++log.falls;
			kind = "a drop";
		} else if (!info.alive && nearCraft) {
			++log.crushes;
			kind = "squashed under the settling craft";
		} else if (!info.alive && at.z < -45 && at.y > 8 && at.y < 19) {
			++log.shieldDeaths;
			kind = "the vehicle bay shield";
		} else {
			++log.unexplained;
		}
		std::fprintf(stderr, "    %s: %.0f -> %.0f at %.1f/%.1f/%.1f, up to %.1f m/s: %s\n", label, hp, now, at.x, at.y, at.z, fast, kind);
		hp = now;
	}
	log.deaths += info.alive ? 0 : 1;
}

} // namespace

TEST(Titan_EnemyWalksOnAStillTitan)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const char* map : {"Suez_Canal", "Minsk"}) {
		for (const int titanTeam : {1, 2}) {
			TitanLevel level(gameDir, map, 48);
			CHECK(level.loaded && level.titan(titanTeam));
			if (!level.loaded || !level.titan(titanTeam)) continue;
			const auto titan = *level.titan(titanTeam);
			level.world->setHitPoints(titan.object, titan.hitPoints * 0.5f);
			level.run(1);
			CHECK(!level.titan(titanTeam)->shield);
			const world::Object* object = level.objects.find(titan.object);
			const physics::Mat3 turn = physics::Mat3::fromYawPitchRoll({object->rotation().x, object->rotation().y, object->rotation().z});
			const int enemy = titanTeam == 1 ? 2 : 1;
			const auto local = [&](float x, float y, float z) { return titan.position + turn.transform({x, y, z}); };
			// Set down 1 m over whatever is topmost over a grid across the hull.
			std::vector<physics::Vec3> spots;
			for (float z = -60; z <= 60; z += 15) {
				for (float x = -12; x <= 12; x += 6) {
					for (float y = 60; y > -20; y -= 0.25f) {
						if (!level.world->soldierPathClear(enemy, local(x, y + 0.25f, z), local(x, y, z))) {
							spots.push_back({x, y + 1.0f, z});
							break;
						}
					}
				}
			}
			CHECK(spots.size() > 20);
			WalkLog log;
			for (size_t s = 0; s < spots.size(); ++s) {
				const int id = level.world->addPlayer("Walker", enemy, false);
				CHECK(level.world->spawnSoldier(id));
				game::GameWorld::PlayerInfo info;
				level.world->playerInfo(id, info);
				CHECK(level.world->setSoldierPosition(info.soldier, local(spots[s].x, spots[s].y, spots[s].z)));
				walkAbout(level, id, titan, turn, 40, static_cast<int>(s), log, map);
				level.world->removePlayer(id);
			}
			std::fprintf(stderr, "  %s, team %d's Titan: %zu walkers, %d died (%d at the vehicle bay shield), %d drops over 10 m/s, %d unexplained\n",
				map, titanTeam, spots.size(), log.deaths, log.shieldDeaths, log.falls, log.unexplained);
			CHECK(log.unexplained == 0);
			CHECK(log.shieldDeaths > 0); // the shield stands with the Titan's down
		}
	}
}

// The playtest's own way there: a gunship or a transport set down on the
// enemy Titan's roof (its shield down), the pilot gets out (the craft's
// exit drops him 2-4 m onto the roof) and walks off, between its levels.
TEST(Titan_PilotLandsOnTheEnemyRoof)
{
	const char* dir = std::getenv("BF2142_GAME_DIR");
	if (!dir) return;
	WalkLog log;
	int landed = 0;
	for (const char* map : {"Minsk", "Suez_Canal"}) {
		for (const char* craftName : {"us_ag", "eu_at"}) {
			for (int heading = 0; heading < 4; ++heading) {
				TitanLevel level(dir, map, 48);
				world::ObjectTemplate* craftT = level.loaded ? level.templates.find(craftName) : nullptr;
				CHECK(craftT != nullptr);
				if (!craftT) continue;
				const auto pac = *level.titan(1);
				const world::Object* object = level.objects.find(pac.object);
				const physics::Mat3 turn = physics::Mat3::fromYawPitchRoll({object->rotation().x, object->rotation().y, object->rotation().z});
				level.world->setHitPoints(pac.object, pac.hitPoints * 0.5f);
				level.run(0.5f);
				const physics::Vec3 at = pac.position + turn.transform({0, 22.0f, -35});
				world::Object* craft = level.objects.create(craftT, {at.x, at.y, at.z}, {object->rotation().x + heading * 90.0f, 0, 0});
				craft->setTeam(2);
				const uint32_t craftId = craft->id();
				level.run(5);
				if (level.world->hitPoints(craftId) <= 0) {
					// Wrecked settling on the roof hump (it slides and tips there;
					// not followed here).
					std::fprintf(stderr, "  %s %s heading %d: the craft was wrecked settling\n", map, craftName, heading);
					continue;
				}
				const int me = level.world->addPlayer("Me", 2, false);
				CHECK(level.world->spawnSoldier(me));
				game::GameWorld::PlayerInfo info;
				level.world->playerInfo(me, info);
				const physics::Vec3 rest {craft->position().x, craft->position().y, craft->position().z};
				level.world->setSoldierPosition(info.soldier, {rest.x + 2.0f, rest.y - 1.0f, rest.z});
				game::SoldierInput use;
				use.use = true;
				level.world->setInput(me, use);
				level.run(0.1f);
				level.world->setInput(me, {});
				level.run(2);
				level.world->playerInfo(me, info);
				if (info.vehicle != craftId) {
					// Wrecked while he got in (it slides and tips on the roof hump).
					std::fprintf(stderr, "  %s %s heading %d: the craft didn't last (hit points %.0f)\n", map, craftName, heading, level.world->hitPoints(craftId));
					continue;
				}
				level.world->setInput(me, use);
				level.run(0.1f);
				level.world->setInput(me, {});
				level.run(1.5f);
				level.world->playerInfo(me, info);
				const physics::Vec3 out = turn.untransform(info.position - pac.position);
				const float hp = info.alive ? level.world->hitPoints(info.soldier) : 0.0f;
				std::fprintf(stderr, "  %s %s heading %d: out on the roof at %.1f/%.1f/%.1f, %.0f hit points\n", map, craftName, heading, out.x, out.y, out.z, hp);
				if (level.world->hitPoints(craftId) <= 0) {
					std::fprintf(stderr, "    the craft was wrecked with him aboard\n");
					continue;
				}
				// Out alive on the roof; the exit's drop of up to 5 m onto the hull
				// (soldierExitLocation, 0.5 m up) is a road kill over 10 m/s, x 3.
				CHECK(info.alive && info.vehicle == 0 && out.y > 15);
				++landed;
				char label[64];
				std::snprintf(label, sizeof label, "%s %s %d", map, craftName, heading);
				walkAbout(level, me, pac, turn, 30, heading, log, label, craftId);
			}
		}
	}
	std::fprintf(stderr, "  %d pilots out on the roof: %d died (%d at the vehicle bay shield, %d under the craft), %d drops over 10 m/s, %d unexplained\n",
		landed, log.deaths, log.shieldDeaths, log.crushes, log.falls, log.unexplained);
	CHECK(landed >= 10);
	CHECK(log.unexplained == 0);
}

// The vehicle bay shield alone: an enemy set down on it, a half metre
// over its top at the rear of the roof, dies on the touch at a walk's
// speed with the Titan's shield down; the Titan's own soldier falls
// through it to the deck below.
TEST(Titan_VehicleBayShieldOutlastsTheTitansShield)
{
	const char* dir = std::getenv("BF2142_GAME_DIR");
	if (!dir) return;
	for (const int titanTeam : {1, 2}) {
		TitanLevel level(dir, "Suez_Canal", 48);
		CHECK(level.loaded && level.titan(titanTeam));
		if (!level.loaded || !level.titan(titanTeam)) continue;
		const auto titan = *level.titan(titanTeam);
		level.world->setHitPoints(titan.object, titan.hitPoints * 0.5f);
		level.run(1);
		CHECK(!level.titan(titanTeam)->shield);
		const world::Object* object = level.objects.find(titan.object);
		const physics::Mat3 turn = physics::Mat3::fromYawPitchRoll({object->rotation().x, object->rotation().y, object->rotation().z});
		const auto local = [&](float y) { return titan.position + turn.transform({0, y, -60}); };
		const int enemy = titanTeam == 1 ? 2 : 1;
		float top = -1, under = -1; // the topmost face for each team
		for (float y = 30; y > 0 && (top < 0 || under < 0); y -= 0.1f) {
			if (top < 0 && !level.world->soldierPathClear(enemy, local(y + 0.1f), local(y))) top = y;
			if (under < 0 && !level.world->soldierPathClear(titanTeam, local(y + 0.1f), local(y))) under = y;
		}
		CHECK(top > 0 && under > 0 && top > under + 3); // the shield over the deck, for the enemy only
		int enemyId = -1, ownId = -1;
		for (const int team : {enemy, titanTeam}) {
			const int id = level.world->addPlayer("Dropped", team, false);
			CHECK(level.world->spawnSoldier(id));
			game::GameWorld::PlayerInfo info;
			level.world->playerInfo(id, info);
			CHECK(level.world->setSoldierPosition(info.soldier, local((team == enemy ? top : under) + 0.5f)));
			(team == enemy ? enemyId : ownId) = id;
		}
		float fastest = 0;
		game::GameWorld::PlayerInfo e, o;
		for (int tick = 0; tick < 60; ++tick) {
			level.run(1 / 30.0f);
			level.world->playerInfo(enemyId, e);
			if (e.alive) fastest = std::max(fastest, std::sqrt(physics::lengthSquared(e.velocity)));
		}
		level.world->playerInfo(ownId, o);
		std::fprintf(stderr, "  team %d's Titan, shield down: its vehicle bay shield's top %.1f over the deck %.1f; the enemy %s (at most %.1f m/s), its own soldier %s, %.0f hit points\n",
			titanTeam, top, under, e.alive ? "lived" : "died", fastest, o.alive ? "lived" : "died", o.alive ? level.world->hitPoints(o.soldier) : 0.0f);
		CHECK(!e.alive && fastest < 6);
		CHECK(o.alive && level.world->hitPoints(o.soldier) == 100);
	}
}

// A console's and the core doors' explosions are their armour's level-0
// groups (e_titan_consol; e_vexp_eu_titanCoreDoor at each door), left in
// the world as the part falls to its wreck. Retail marks "none started"
// with a null group (+0x184, 0x006549a0), so a level-0 group still starts
// from none; the console is worn down hit by hit, as in play.
TEST(Titan_ConsoleAndDoorsExplodeOnWreck)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	TitanLevel level(gameDir, "Minsk", 48);
	if (!level.loaded) {
		return;
	}
	const int attacker = level.world->addPlayer("Eu", 2, true);
	std::vector<uint32_t> consoles;
	uint32_t doors = 0;
	for (const auto& part : level.world->titanParts(1)) {
		if (part.kind == game::GameWorld::TitanPartInfo::Console) {
			consoles.push_back(part.id);
		} else if (part.kind == game::GameWorld::TitanPartInfo::CoreDoors) {
			doors = part.id;
		}
	}
	CHECK(consoles.size() == 4 && doors);
	if (consoles.size() != 4 || !doors) {
		return;
	}
	CHECK(level.world->effects().emitters() == 0);
	for (int i = 0; i < 69; ++i) {
		level.world->applyDamage(consoles[0], 100, attacker);
	}
	CHECK(level.world->effects().emitters() == 0); // 1 %: no group yet
	level.world->applyDamage(consoles[0], 100, attacker);
	CHECK(level.world->hitPoints(consoles[0]) <= 0);
	const size_t console = level.world->effects().emitters();
	std::fprintf(stderr, "  console wrecked: %zu emitters\n", console);
	CHECK(console > 0);
	for (size_t i = 1; i < consoles.size(); ++i) {
		level.world->applyDamage(consoles[i], 1e6f, attacker);
	}
	// The doors wreck on their own a couple of seconds on (criticalDamage).
	size_t before = 0, after = 0;
	for (int tick = 0; tick < 30 * 4 && level.world->hitPoints(doors) > 0; ++tick) {
		before = level.world->effects().emitters();
		level.run(1 / 30.0f);
		after = level.world->effects().emitters();
	}
	CHECK(level.world->hitPoints(doors) <= 0);
	std::fprintf(stderr, "  doors wrecked: %zu -> %zu emitters\n", before, after);
	CHECK(after > before);
}

// A Titan pod array's exit (setSoldierExitLocation 0/0/-1.2 through the seat,
// 0.5 m up, 0x005c71a0) is the soldier's physics origin (0x005cea00), a
// metre over his feet. With the feet put on the exit place instead, the
// soldier stood on the array's housing 1.56 m over the corridor floor with
// his head in the sloped hull above it (Camp Gibraltar's and Suez's second
// Titan) and could only get free by crouching.
TEST(Titan_PodArrayExitLandsOnTheCorridorFloor)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir || !test::runs("mods/Project_Remaster_v17_Final")) return;
	geom::GeometryTemplateManager geometries;
	TitanLevel level(gameDir, "Camp_Gibraltar", 48, true, "mods/Project_Remaster_v17_Final", true, &geometries);
	CHECK(level.loaded);
	if (!level.loaded) return;
	CHECK(level.world->spawnPlayer(2) != nullptr);
	const int me = level.world->localPlayer();
	game::GameWorld::PlayerInfo info;
	physics::Vec3 entry;
	float radius = 0;
	for (int tries = 0; tries < 30 && !level.world->titanPodEntry(me, entry, radius); ++tries) {
		for (const auto& t : level.world->titans()) if (t.team == 2) level.world->setSpawnTitan(me, t.object);
		if (level.world->playerInfo(me, info) && info.alive) { level.world->setHitPoints(info.soldier, 0); level.run(16); }
		else level.world->spawnSoldier(me);
		level.run(0.1f);
	}
	CHECK(level.world->titanPodEntry(me, entry, radius));
	level.world->playerInfo(me, info);
	CHECK(level.world->setSoldierPosition(info.soldier, entry));
	level.run(1);
	const auto feetY = [&] {
		game::GameWorld::PlayerInfo p;
		level.world->playerInfo(me, p);
		const world::Object* s = level.objects.find(p.soldier);
		return s ? s->position().y : 0.0f;
	};
	const float floor = feetY();
	game::SoldierInput in;
	in.use = true; level.world->setInput(me, in); level.run(0.1f);
	in.use = false; level.world->setInput(me, in); level.run(0.5f);
	level.world->playerInfo(me, info);
	CHECK(info.vehicle != 0);
	in.use = true; level.world->setInput(me, in); level.run(0.05f);
	in.use = false; level.world->setInput(me, in);
	level.world->playerInfo(me, info);
	CHECK(info.vehicle == 0);
	level.run(1);
	CHECK(std::fabs(feetY() - floor) < 0.1f); // standing on the corridor floor, not held up in the hull
}
