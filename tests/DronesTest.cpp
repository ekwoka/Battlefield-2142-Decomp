// Squad leader drones, with the game's own templates (needs
// $BF2142_GAME_DIR): the recon drone (unl_drone_recon) and the sentry
// drone (unl_drone_sentry) and their detonators from Weapons_server.zip.
#include "Console/Console.h"
#include "Game/Bots.h"
#include "Game/GameLogic.h"
#include "Game/GameWorld.h"
#include "GunEars.h"
#include "IO/File/FileManager.h"
#include "Main/HostedGame.h"
#include "Net/GameClient.h"
#include "Physics/CollisionTemplateManager.h"
#include "TestMain.h"
#include "World/Object.h"
#include "World/ObjectTemplateManager.h"
#include "World/WorldConsole.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <set>
#include <thread>

using namespace dice::hfe;

namespace {

// Flat ground, a spawn point per team 20 m apart (EU's at the origin
// facing +z, PAC's at z 20), and the drones' scripts run as the game does.
struct Field {
	io::FileManager files;
	Console console {&files};
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	physics::CollisionTemplateManager collisionTemplates;
	std::unique_ptr<game::GameWorld> world;
	bool loaded = false;

	Field()
	{
		const char* gameDir = std::getenv("BF2142_GAME_DIR");
		if (!gameDir) {
			return;
		}
		files.setRootPath(gameDir);
		files.addSearchPath("mods/bf2142");
		if (!files.mountArchive("Objects/Weapons_server.zip", "Objects\\Weapons")) {
			return;
		}
		world::registerWorldConsoleMethods(console, templates, objects);
		// The template properties the drones use (kept as text).
		world::registerUntypedTemplateProperties(console, templates,
			{"regulatePosX", "regulatePosY", "regulatePosZ", "destroyWhenTargetLost", "positionToleranceXZ",
				"warningDistance", "destroyDistance", "minHeightAdjustDistance", "armor.maxHitPoints", "armor.hitPoints",
				"armor.defaultMaterial", "armor.takesEmpDamage", "physicsType", "hasMobilePhysics", "fire.roundsPerMinute",
				"fire.projectileStartPosition", "ammo.magSize", "ammo.nrOfMags", "ammo.reloadTime", "ammo.autoReload", "velocity",
				"projectileTemplate", "itemIndex", "pulse.fov", "pulse.viewDistance", "pulse.revealTime", "damage",
				"minDamage", "distToStartLoseDamage", "distToMinDamage", "timeToLive", "material", "deviation.minDev",
				"autoControllerTemplateName", "maxSpeed", "targetType", "minRotation", "maxRotation", "acceleration",
				"startAutoRotateOnEnter", "networkableInfo", "fire.addFireRate"});
		std::string out;
		// The sentry drone's siren (Vehicles_server.zip's Car_horn_Alt, a
		// root child of unl_drone_sentry before its gun): a GenericFireArm
		// on PIAltFire with no projectile, which the auto controller's gun
		// is not.
		if (world::ObjectTemplate* horn = templates.create("GenericFireArm", "Car_horn_Alt")) {
			horn->settings()["fire.fireInput"] = "PIAltFire";
		}
		for (const char* script : {"Objects/Weapons/Handheld/unl_drone_recon/unl_drone_recon.con",
				 "Objects/Weapons/Handheld/Unl_Drone_Recon_Detonator/Unl_Drone_Recon_Detonator.con",
				 "Objects/Weapons/Handheld/unl_drone_sentry/unl_drone_sentry.con",
				 "Objects/Weapons/Handheld/Unl_Drone_Sentry_Detonator/Unl_Drone_Sentry_Detonator.con"}) {
			console.run(script, {}, out);
		}
		templates.registerType(1, "ControlPoint");
		templates.registerType(2, "SpawnPoint");
		templates.registerType(3, "Soldier");
		templates.registerType(6, "Kit");
		// The shipped soldiers carry a UAVTarget (a TargetObject) 1.5 m over the origin.
		templates.registerType(7, "TargetObject");
		templates.create("TargetObject", "UAVTarget")->settings()["targetType"] = "TTUnique";
		for (const char* name : {"us_light_soldier", "pac_light_soldier"}) {
			world::ObjectTemplate* soldier = templates.create("Soldier", name);
			soldier->settings()["armor.maxHitPoints"] = "100";
			soldier->children().push_back({"UAVTarget", {0, 1.5f, 0}, {}});
		}
		for (int team = 1; team <= 2; ++team) {
			world::ObjectTemplate* point = templates.create("ControlPoint", team == 1 ? "cp_pac" : "cp_eu");
			point->settings()["controlPointId"] = std::to_string(team);
			point->settings()["team"] = std::to_string(team);
			point->settings()["unableToChangeTeam"] = "1";
			objects.create(point, {team == 1 ? 100.0f : -100.0f, 0, 0});
		}
		world::ObjectTemplate* spawn = templates.create("SpawnPoint", "sp");
		objects.create(spawn, {0, 0, 20}, {90, 0, 0})->setControlPointId(1);
		objects.create(spawn, {0, 0, 0}, {0, 0, 0})->setControlPointId(2);
		world = std::make_unique<game::GameWorld>(templates, objects);
		world->enablePhysics(files, collisionTemplates,
			{[](float, float) { return 0.0f; }, [](float, float, physics::Vec3& normal) {
				 normal = {0, 1, 0};
				 return 0.0f;
			 }});
		world->startRound();
		loaded = templates.find("unl_drone_recon_detonator") && templates.find("unl_drone_sentry_detonator");
	}

	// The local player (EU) leading a squad, with a kit of one detonator.
	int spawnLeader(const char* detonator)
	{
		world::ObjectTemplate* kit = templates.create("Kit", "EU_Assault");
		kit->children().push_back({detonator, {}, {}});
		world->spawnPlayer(2);
		world->joinSquad(world->localPlayer(), world->openSquad(2));
		return world->localPlayer();
	}
	void run(float seconds, const game::SoldierInput& input = {})
	{
		for (int i = 0; i < static_cast<int>(seconds * 30 + 0.5f); ++i) {
			world->setPlayerInput(input);
			world->tick(1 / 30.0f);
		}
	}
	// Takes the detonator (slot 8) and launches the drone.
	void launch()
	{
		game::SoldierInput input;
		input.selectItem = 8;
		run(1 / 30.0f, input);
		run(1 / 30.0f);
		input = {};
		input.fire = true;
		run(1 / 30.0f, input);
		run(1 / 30.0f);
	}
	physics::Vec3 at(uint32_t object) const
	{
		const world::Object* found = objects.find(object);
		return found ? physics::Vec3 {found->position().x, found->position().y, found->position().z} : physics::Vec3 {};
	}
};

float across(const physics::Vec3& a, const physics::Vec3& b)
{
	return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.z - b.z) * (a.z - b.z));
}

} // namespace

TEST(Drones_HoverByTheirOwner)
{
	Field field;
	if (!field.loaded) {
		return;
	}
	const int leader = field.spawnLeader("unl_drone_recon_detonator");
	game::GameWorld::PlayerInfo me;
	CHECK(field.world->playerInfo(leader, me) && me.squadLeader);
	field.launch();
	const uint32_t drone = field.world->drone(leader);
	CHECK(drone != 0);
	CHECK(field.objects.find(drone)->objectTemplate()->name() == "unl_drone_recon");

	// It settles within positionToleranceXZ (1.5 m) across the ground, at
	// the height of its target's position (the soldier's UAVTarget, 1.5 m
	// over the physics origin, itself a metre over the feet), held against
	// gravity a little below it.
	field.run(6);
	field.world->playerInfo(leader, me);
	physics::Vec3 hover = field.at(drone);
	CHECK(across(hover, me.position) < 1.6f);
	CHECK(std::abs(hover.y - (me.position.y + 2.5f)) < 0.3f);
	CHECK(!field.world->droneWarning(leader));

	// It follows its owner 8 m off (still inside warningDistance 10).
	field.world->setSoldierPosition(me.soldier, {8, 0, 0});
	field.run(6);
	field.world->playerInfo(leader, me);
	hover = field.at(drone);
	CHECK(across(hover, me.position) < 1.6f);

	// Moved 30 m at once, the owner is past destroyDistance (12 m): gone.
	field.world->setSoldierPosition(me.soldier, {38, 0, 0});
	field.run(0.1f);
	CHECK(field.world->drone(leader) == 0 && field.objects.find(drone) == nullptr);

	// A new one (the detonator has magazines without end); a second
	// launch replaces it: one per owner.
	field.run(1);
	field.launch();
	const uint32_t first = field.world->drone(leader);
	CHECK(first != 0);
	field.run(1);
	field.launch();
	CHECK(field.world->drone(leader) != 0 && field.world->drone(leader) != first && field.objects.find(first) == nullptr);

	// Shot down through its armour (120 hit points).
	CHECK(field.world->hitPoints(field.world->drone(leader)) == 120);
	field.world->setHitPoints(field.world->drone(leader), 0);
	CHECK(field.world->drone(leader) == 0);

	// Its owner dies: it is lost with its target.
	field.run(1);
	field.launch();
	CHECK(field.world->drone(leader) != 0);
	field.world->playerInfo(leader, me);
	field.world->setHitPoints(me.soldier, 0);
	field.run(0.1f);
	CHECK(field.world->drone(leader) == 0);
}

TEST(Drones_EmpDropsThem)
{
	// The EMP grenade's blast (500 at its centre, 120 a step, 3 steps for
	// the drone's armour): above level 1 the ForceObject stops holding the
	// drone (0x0062b750) and it falls; a step goes every 5 s
	// (empLevelTime's default), and below level 2 it climbs back.
	Field field;
	if (!field.loaded) {
		return;
	}
	world::ObjectTemplate* emp = field.templates.create("GenericProjectile", "emp_grenade");
	emp->components().push_back("DefaultDetonationComp");
	emp->settings()["detonation.isEMPWeapon"] = "1";
	emp->settings()["detonation.explosionRadius"] = "9";
	emp->settings()["detonation.explosionMaterial"] = "0";
	const int leader = field.spawnLeader("unl_drone_recon_detonator");
	field.launch();
	const uint32_t drone = field.world->drone(leader);
	field.run(6);
	const float held = field.at(drone).y;
	CHECK(field.world->detonate("emp_grenade", field.at(drone)));
	CHECK(field.world->empLevel(drone) == 3);
	field.run(1);
	CHECK(field.at(drone).y < held - 0.3f && field.world->drone(leader) == drone);
	field.run(9.5f); // level 3 - 10.5 / 5 = 0.9: held again
	CHECK(field.world->empLevel(drone) == 1);
	field.run(4);
	CHECK(std::fabs(field.at(drone).y - held) < 0.3f);
}

TEST(Drones_ReconPulseRevealsEnemies)
{
	Field field;
	if (!field.loaded) {
		return;
	}
	const int leader = field.spawnLeader("unl_drone_recon_detonator");
	const int enemy = field.world->addPlayer("Pac", 1, true);
	CHECK(field.world->spawnSoldier(enemy)); // 20 m off
	CHECK(!field.world->isRevealed(enemy, 2));
	// The first pulse goes at launch: the enemy within 60 m shows to EU.
	field.launch();
	CHECK(field.world->isRevealed(enemy, 2) && !field.world->isRevealed(enemy, 1));
	CHECK(field.world->revealedPlayers(2) == std::vector<int> {enemy});
	// Out of reach, it shows for revealTime (3 s) and no longer.
	game::GameWorld::PlayerInfo info;
	field.world->playerInfo(enemy, info);
	field.world->setSoldierPosition(info.soldier, {0, 0, 150});
	field.run(2.5f);
	CHECK(field.world->isRevealed(enemy, 2));
	field.run(1);
	CHECK(!field.world->isRevealed(enemy, 2));
	// Back in reach, the next pulse (10 a minute: every 6 s) finds it again.
	field.world->setSoldierPosition(info.soldier, {0, 0, 30});
	field.run(3);
	CHECK(field.world->isRevealed(enemy, 2));
}

static game::GameWorld::PlayerInfo me(Field& field, int player)
{
	game::GameWorld::PlayerInfo info;
	field.world->playerInfo(player, info);
	return info;
}

// The sentry's camera head turns as its auto controller scans: its yaw
// bundle is asked for a pose (partPose) and the drone is one that poses
// parts, though no vehicle; the guns bundle under it only pitches.
// A carrier without a TargetObject child (a mod's soldier) leaves the drone
// holding over its physics origin, a metre over the feet.
TEST(Drones_HoldOverTheOriginWithoutATargetObject)
{
	Field field;
	if (!field.loaded) {
		return;
	}
	field.templates.find("us_light_soldier")->children().clear();
	const int leader = field.spawnLeader("unl_drone_sentry_detonator");
	field.launch();
	const uint32_t drone = field.world->drone(leader);
	CHECK(drone != 0);
	game::GameWorld::PlayerInfo me;
	field.run(6);
	CHECK(field.world->playerInfo(leader, me));
	CHECK(std::abs(field.at(drone).y - (me.position.y + 1.0f)) < 0.3f);
}

// Moved off, the drone keeps its height over the new spot: the target is a
// child fixed to the soldier, the same whatever the soldier does.
TEST(Drones_KeepTheirHeightOverAMovedOwner)
{
	Field field;
	if (!field.loaded) {
		return;
	}
	const int leader = field.spawnLeader("unl_drone_sentry_detonator");
	field.launch();
	const uint32_t drone = field.world->drone(leader);
	CHECK(drone != 0);
	game::GameWorld::PlayerInfo me;
	field.run(6);
	CHECK(field.world->playerInfo(leader, me));
	CHECK(std::abs(field.at(drone).y - (me.position.y + 2.5f)) < 0.3f);
	field.world->setSoldierPosition(me.soldier, {8, 0, 0});
	field.run(6);
	CHECK(field.world->playerInfo(leader, me));
	CHECK(across(field.at(drone), me.position) < 1.6f);
	CHECK(std::abs(field.at(drone).y - (me.position.y + 2.5f)) < 0.3f);
}

// The head points where the gun does: tracking an enemy 20 m ahead, the cam
// bundle's yaw plus the body's is the bearing to it (0 degrees: +z) and the
// guns bundle tilts down to it, within its limits (-12 up to 40 down).
TEST(Drones_SentryHeadTurnsToItsTarget)
{
	Field field;
	if (!field.loaded) {
		return;
	}
	const int leader = field.spawnLeader("unl_drone_sentry_detonator");
	const int enemy = field.world->addPlayer("Pac", 1, true);
	CHECK(field.world->spawnSoldier(enemy)); // 20 m ahead
	field.launch();
	const uint32_t drone = field.world->drone(leader);
	CHECK(drone != 0);
	field.run(1.5f);
	field.world->reportBattlefieldObjects(leader, {enemy});
	field.run(0.6f);
	CHECK(field.world->drone(leader) == drone);
	world::Vec3 offset, cam, guns;
	CHECK(field.world->partPose(drone, "unl_drone_sentry_cam", offset, cam));
	CHECK(field.world->partPose(drone, "unl_drone_sentry_guns", offset, guns));
	const float body = field.objects.find(drone)->rotation().x;
	CHECK(std::fabs(std::remainder(cam.x + body, 360.0f)) < 6.0f);
	// From about 2.5 m up to the enemy's chest 20 m off: a few degrees down.
	CHECK(guns.y > 0.5f && guns.y < 12.0f);
}

// The rotor runs from the start (startAutoRotateOnEnter): up to its 500
// degrees a second.
TEST(Drones_SentryRotorSpins)
{
	Field field;
	if (!field.loaded) {
		return;
	}
	const int leader = field.spawnLeader("unl_drone_sentry_detonator");
	field.launch();
	const uint32_t drone = field.world->drone(leader);
	CHECK(drone != 0);
	field.run(1.0f);
	world::Vec3 offset, first, later;
	CHECK(field.world->partPose(drone, "unl_drone_sentry_rotor", offset, first));
	field.run(0.1f);
	CHECK(field.world->partPose(drone, "unl_drone_sentry_rotor", offset, later));
	const float turned = std::fmod(later.x - first.x + 540.0f, 360.0f) - 180.0f;
	CHECK(std::fabs(turned - 50.0f) < 3.0f);
}

TEST(Drones_SentryHeadScansAsPosed)
{
	Field field;
	if (!field.loaded) {
		return;
	}
	const int leader = field.spawnLeader("unl_drone_sentry_detonator");
	field.launch();
	const uint32_t drone = field.world->drone(leader);
	CHECK(drone != 0);
	CHECK(field.world->posesParts(drone));
	world::Vec3 offset, first, later;
	field.run(3.0f); // settled over its owner: the body's heading steady
	CHECK(field.world->partPose(drone, "unl_drone_sentry_cam", offset, first));
	// Scanning only turns the head: the guns bundle is posed, level.
	CHECK(field.world->partPose(drone, "unl_drone_sentry_guns", offset, later));
	CHECK(later.x == 0 && later.y == 0);
	field.run(0.5f);
	CHECK(field.world->partPose(drone, "unl_drone_sentry_cam/unl_drone_sentry_cam", offset, later));
	// scanningSpeed 0.13 x 30 = 3.9 rad/s: 0.5 s is 112 degrees (wrapped), the body steady.
	float turned = std::fmod(later.x - first.x + 540.0f, 360.0f) - 180.0f;
	CHECK(std::fabs(turned - 111.7f) < 3.0f);
	CHECK(std::fabs(first.y) < 0.001f && std::fabs(first.z) < 0.001f);
}

TEST(Drones_SentryShootsEnemies)
{
	Field field;
	if (!field.loaded) {
		return;
	}
	const int leader = field.spawnLeader("unl_drone_sentry_detonator");
	const int enemy = field.world->addPlayer("Pac", 1, true);
	CHECK(field.world->spawnSoldier(enemy)); // 20 m off
	const int mate = field.world->addPlayer("Eu", 2, true);
	CHECK(field.world->spawnSoldier(mate));
	field.launch();
	CHECK(field.world->drone(leader) != 0);
	// onlyAttackNetworkBattlefieldObjects (AIDLL 0x100ea470): the leader's
	// squad must have had the enemy reported in the last 3 s.
	game::GameWorld::PlayerInfo info;
	field.run(1.5f);
	CHECK(field.world->playerInfo(enemy, info) && info.deaths == 0 && field.world->hitPoints(info.soldier) == 100);
	field.world->reportBattlefieldObjects(leader, {enemy});
	CHECK(field.world->squadKnows(2, me(field, leader).squad, enemy));
	// 600 a minute at 10 (15 m) to 5 (40 m) a round: 100 hit points go
	// within a couple of seconds; the kill is the owner's.
	field.run(2.5f);
	CHECK(field.world->playerInfo(enemy, info) && info.deaths == 1);
	game::GameWorld::PlayerInfo me;
	CHECK(field.world->playerInfo(leader, me) && me.kills == 1);
	CHECK(field.world->playerInfo(mate, info) && info.alive && field.world->hitPoints(info.soldier) == 100);
}

// Each round of the sentry's sounds as any gun's: the firearm's shot
// (0x005c3cb0) plays its DefaultSoundComp (0x005dbdc0) and asks nothing about
// who holds the trigger. One Fire a round, no player's, at the drone.
TEST(Drones_SentryRoundsAreHeard)
{
	Field field;
	if (!field.loaded) {
		return;
	}
	const int leader = field.spawnLeader("unl_drone_sentry_detonator");
	const int enemy = field.world->addPlayer("Pac", 1, true);
	CHECK(field.world->spawnSoldier(enemy));
	field.world->setHitPoints(me(field, enemy).soldier, 1e9f);
	field.world->setSoldierPosition(me(field, enemy).soldier, {0, 0, 80}); // its rounds fly a few ticks
	field.launch();
	const uint32_t drone = field.world->drone(leader);
	CHECK(drone != 0);
	std::set<uint32_t> rounds;
	int shots = 0, flashes = 0;
	const auto listen = [&](float seconds) {
		for (int i = 0; i < static_cast<int>(seconds * 30 + 0.5f); ++i) {
			field.run(1 / 30.0f);
			for (const auto& p : field.world->projectiles()) {
				if (p.shooter == drone) {
					rounds.insert(p.serial);
				}
			}
			auto fires = field.world->takeObjectWeaponFires();
			for (const auto& fire : fires[drone]) {
				flashes += fire.weapon == "unl_drone_sentry_FireArm" ? 1 : 0;
			}
			for (const auto& e : field.world->takeWeaponSounds()) {
				if (e.weapon == "unl_drone_sentry_FireArm") {
					++shots;
					CHECK(e.kind == game::GameWorld::WeaponSoundEvent::Fire && e.player == -1 && e.object == drone);
					CHECK(physics::lengthSquared(e.position - field.at(drone)) < 1);
				}
			}
		}
	};
	listen(1.5f);
	CHECK(rounds.empty() && shots == 0); // nothing reported: it only looks round
	field.world->reportBattlefieldObjects(leader, {enemy});
	listen(2);
	CHECK(rounds.size() > 15);
	CHECK(shots == static_cast<int>(rounds.size()));
	CHECK(flashes == shots); // its event 0 to the muzzle bundles too (0x005f31d0)
}

// A recon drone's pulse is its gun's round and sounds as one: 10 a minute.
TEST(Drones_ReconPulsesAreHeard)
{
	Field field;
	if (!field.loaded) {
		return;
	}
	const int leader = field.spawnLeader("unl_drone_recon_detonator");
	field.launch();
	const uint32_t drone = field.world->drone(leader);
	CHECK(drone != 0);
	field.run(15);
	const auto heard = field.world->takeWeaponSounds();
	CHECK(std::count_if(heard.begin(), heard.end(), [&](const auto& e) {
		return e.kind == game::GameWorld::WeaponSoundEvent::Fire && e.weapon == "unl_drone_recon_FireArm" && e.player == -1
			&& e.object == drone;
	}) == 3);
}

// Its fire sound loops while the auto controller holds the trigger and stops
// as it lets go (0x005dbdc0, 0x005c1010 -> 0x005db6c0): the target shot, EMP
// (0x005ca2e0 cuts PIFire), the drone gone. A new burst starts it again.
TEST(Drones_SentryFireLoopIsHeldWithItsTrigger)
{
	Field field;
	if (!field.loaded) {
		return;
	}
	world::ObjectTemplate* emp = field.templates.create("GenericProjectile", "emp_grenade");
	emp->components().push_back("DefaultDetonationComp");
	emp->settings()["detonation.isEMPWeapon"] = "1";
	emp->settings()["detonation.explosionRadius"] = "9";
	emp->settings()["detonation.explosionMaterial"] = "0";
	const std::string gun = "unl_drone_sentry_FireArm";
	const int leader = field.spawnLeader("unl_drone_sentry_detonator");
	const int enemy = field.world->addPlayer("Pac", 1, true);
	CHECK(field.world->spawnSoldier(enemy)); // 20 m off
	field.world->setHitPoints(me(field, enemy).soldier, 1e9f);
	field.launch();
	const uint32_t drone = field.world->drone(leader);
	CHECK(drone != 0);
	field.run(1.5f);
	test::GunEars ears(*field.world, field.objects, field.templates, {gun});
	int playing = 0;
	// Runs a while; how many of its ticks end with the loop playing.
	const auto heard = [&](float seconds) {
		int ticks = 0;
		for (int i = 0; i < static_cast<int>(seconds * 30 + 0.5f); ++i) {
			field.run(1 / 30.0f);
			playing = ears.tick();
			CHECK(playing <= 1);
			ticks += playing;
		}
		return ticks;
	};
	// The enemy reported, the head comes round to him and the gun starts.
	const auto engage = [&] {
		field.world->reportBattlefieldObjects(leader, {enemy});
		for (int i = 0; i < 60 && !playing; ++i) {
			heard(1 / 30.0f);
		}
		CHECK(playing == 1);
	};
	CHECK(heard(0.5f) == 0);
	engage();
	CHECK(heard(1) == 30 && ears.started[gun] == 1); // one loop, no gaps
	field.world->setHitPoints(me(field, enemy).soldier, 0);
	heard(2 / 30.0f);
	CHECK(playing == 0);
	CHECK(field.world->spawnSoldier(enemy));
	field.world->setHitPoints(me(field, enemy).soldier, 1e9f);
	engage();
	CHECK(heard(0.5f) == 15 && ears.started[gun] == 2);
	CHECK(field.world->detonate("emp_grenade", field.at(drone)));
	heard(2 / 30.0f);
	CHECK(playing == 0);
	CHECK(heard(9.5f) == 0); // two of its three levels to go
	heard(1);
	engage();
	CHECK(ears.started[gun] == 3);
	field.world->setHitPoints(drone, 0);
	heard(2 / 30.0f);
	CHECK(field.world->drone(leader) == 0 && playing == 0);
}

// The siren is a gun of its own (PIAltFire): held for the plan's first second
// beside the gun's loop, neither cutting the other.
TEST(Drones_SentrySirenIsHeldBesideItsGun)
{
	Field field;
	if (!field.loaded) {
		return;
	}
	const int leader = field.spawnLeader("unl_drone_sentry_detonator");
	const int enemy = field.world->addPlayer("Pac", 1, true);
	CHECK(field.world->spawnSoldier(enemy));
	field.world->setHitPoints(me(field, enemy).soldier, 1e9f);
	field.launch();
	field.run(1.5f);
	test::GunEars ears(*field.world, field.objects, field.templates, {"unl_drone_sentry_FireArm", "Car_horn_Alt"});
	field.world->reportBattlefieldObjects(leader, {enemy});
	int both = 0, last = 0;
	for (int i = 0; i < 60; ++i) {
		field.run(1 / 30.0f);
		last = ears.tick();
		both += last == 2 ? 1 : 0;
	}
	CHECK(both >= 20 && both <= 30);
	CHECK(last == 1 && ears.started["Car_horn_Alt"] == 1 && ears.started["unl_drone_sentry_FireArm"] == 1);
}

// A joined client hears them: the server sends each change of their triggers
// (0x005ca2e0 -> event 0x3b) and the client's own copy of the gun fires
// (0x00512ee0 -> 0x005b84e0), here without rounds.
struct JoinedField {
	Field host, joined;
	game::GameLogic logic;
	std::unique_ptr<host::HostedGame> hosted;
	net::GameClient client;
	uint32_t drone = 0, copy = 0;
	int events = 0; // the triggers' changes the client got
	bool connect()
	{
		logic.startRound();
		host::HostSetup setup;
		setup.level = "Field";
		setup.gameMode = "gpm_cq";
		setup.gamePort = setup.queryPort = 0;
		hosted = std::make_unique<host::HostedGame>(*host.world, logic, host.templates, setup);
		client.world().setGhostTemplates([this](uint32_t id) {
			const world::ObjectTemplate* t = host.templates.findById(id);
			return t ? net::ghostTemplateFrom(host.templates, *t) : net::GhostTemplateNode {};
		});
		net::GameClientOptions options;
		options.playerName = "Listener";
		if (!hosted->start() || !client.connect("127.0.0.1", hosted->gamePort(), options)) {
			return false;
		}
		for (int i = 0; i < 3000 && client.world().localPlayer() < 0; ++i) {
			tick();
		}
		return client.world().localPlayer() >= 0;
	}
	// Both rounds' next tick. main.cpp maps the event's ghost to the client's object.
	void tick()
	{
		host.run(1 / 30.0f);
		hosted->tick();
		client.update();
		client.simulatedTick();
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
		for (const net::AutoFireInfo& gun : client.world().takeAutoFires()) {
			++events;
			CHECK(gun.object != 0 && (!hosted->ghostOfObject(drone) || gun.object == hosted->ghostOfObject(drone)));
			joined.world->remoteAutoFire(copy, gun.fire, gun.altFire);
		}
		joined.world->tick(1 / 30.0f);
	}
	// The host's drone and the client's copy of it.
	bool launch(int leader, const char* name)
	{
		host.launch();
		drone = host.world->drone(leader);
		world::Object* placed = joined.objects.create(joined.templates.find(name), {0, 3, 0});
		copy = placed ? placed->id() : 0;
		return drone && copy;
	}
};

TEST(Drones_JoinedClientHearsTheSentry)
{
	JoinedField net;
	if (!net.host.loaded || !net.joined.loaded) {
		return;
	}
	const std::string gun = "unl_drone_sentry_FireArm", siren = "Car_horn_Alt";
	const int leader = net.host.spawnLeader("unl_drone_sentry_detonator");
	const int enemy = net.host.world->addPlayer("Pac", 1, true);
	CHECK(net.host.world->spawnSoldier(enemy));
	net.host.world->setHitPoints(me(net.host, enemy).soldier, 1e9f);
	CHECK(net.connect());
	CHECK(net.launch(leader, "unl_drone_sentry"));
	test::GunEars ears(*net.joined.world, net.joined.objects, net.joined.templates, {gun, siren});
	int playing = 0;
	const auto run = [&](int ticks) {
		int most = 0;
		for (int i = 0; i < ticks; ++i) {
			net.tick();
			playing = ears.tick();
			most = std::max(most, playing);
		}
		return most;
	};
	CHECK(run(45) == 0 && net.events == 0 && net.hosted->ghostOfObject(net.drone) != 0);
	for (int burst = 1; burst <= 2; ++burst) {
		net.events = 0;
		net.host.world->reportBattlefieldObjects(leader, {enemy});
		CHECK(run(75) == 2); // the siren's second beside the gun
		CHECK(playing == 1 && ears.started[gun] == burst && ears.started[siren] == burst);
		CHECK(net.events >= 2 && net.events <= 3); // its changes, not its rounds
		CHECK(net.joined.world->projectiles().empty());
		net.host.world->setHitPoints(me(net.host, enemy).soldier, 0);
		run(15);
		CHECK(playing == 0);
		CHECK(net.host.world->spawnSoldier(enemy));
		net.host.world->setHitPoints(me(net.host, enemy).soldier, 1e9f);
	}
	// The drone gone in mid-burst: no release comes, its copy just goes.
	net.host.world->reportBattlefieldObjects(leader, {enemy});
	run(75);
	CHECK(playing == 1);
	net.joined.objects.remove(net.copy);
	run(1);
	CHECK(playing == 0);
}

TEST(Drones_JoinedClientHearsTheReconPulses)
{
	JoinedField net;
	if (!net.host.loaded || !net.joined.loaded) {
		return;
	}
	const int leader = net.host.spawnLeader("unl_drone_recon_detonator");
	CHECK(net.connect());
	CHECK(net.launch(leader, "unl_drone_recon"));
	net.host.world->takeWeaponSounds();
	net.joined.world->takeWeaponSounds();
	for (int i = 0; i < 15 * 30; ++i) {
		net.tick();
	}
	const auto pulses = [](const std::vector<game::GameWorld::WeaponSoundEvent>& heard) {
		return std::count_if(heard.begin(), heard.end(), [](const auto& e) { return e.weapon == "unl_drone_recon_FireArm"; });
	};
	CHECK(net.hosted->ghostOfObject(net.drone) != 0);
	const auto there = pulses(net.host.world->takeWeaponSounds()), here = pulses(net.joined.world->takeWeaponSounds());
	CHECK(there >= 2 && here == there);
	// The press and the release in one packet still make the round, and only it.
	net.joined.world->remoteAutoFire(net.copy, true, false);
	net.joined.world->remoteAutoFire(net.copy, false, false);
	for (int i = 0; i < 30; ++i) {
		net.joined.world->tick(1 / 30.0f);
	}
	CHECK(pulses(net.joined.world->takeWeaponSounds()) == 1);
}

// The client's copy of a drone flies on through a burst: each round, and the
// siren's press, sounds where the drone is then.
TEST(Drones_JoinedGunSoundFollowsItsDrone)
{
	Field field;
	if (!field.loaded) {
		return;
	}
	world::Object* drone = field.objects.create(field.templates.find("unl_drone_sentry"), {0, 3, 0});
	CHECK(drone != nullptr);
	if (!drone) {
		return;
	}
	field.world->remoteAutoFire(drone->id(), true, false);
	for (int i = 0; i < 30; ++i) {
		drone->setPosition({i * 0.5f, 3, 0});
		if (i == 20) {
			field.world->remoteAutoFire(drone->id(), true, true);
		}
		field.world->tick(1 / 30.0f);
		for (const auto& e : field.world->takeWeaponSounds()) {
			CHECK(physics::lengthSquared(e.position - field.at(drone->id())) < 1);
		}
	}
}

TEST(Drones_EmpSilencesTheSentry)
{
	// The sentry's gun is run by its auto controller (UAVDrone): the
	// PlayerControlObject's input filter (0x005ca2e0) cuts every input it
	// gives above EMP level 1, PIFire too, so it neither turns nor fires.
	Field field;
	if (!field.loaded) {
		return;
	}
	world::ObjectTemplate* emp = field.templates.create("GenericProjectile", "emp_grenade");
	emp->components().push_back("DefaultDetonationComp");
	emp->settings()["detonation.isEMPWeapon"] = "1";
	emp->settings()["detonation.explosionRadius"] = "9";
	emp->settings()["detonation.explosionMaterial"] = "0";
	const int leader = field.spawnLeader("unl_drone_sentry_detonator");
	const int enemy = field.world->addPlayer("Pac", 1, true);
	CHECK(field.world->spawnSoldier(enemy));
	field.launch();
	const uint32_t drone = field.world->drone(leader);
	CHECK(drone != 0);
	field.run(1.5f);
	CHECK(field.world->detonate("emp_grenade", field.at(drone)));
	CHECK(field.world->empLevel(drone) == 3);
	field.world->reportBattlefieldObjects(leader, {enemy});
	game::GameWorld::PlayerInfo info;
	field.run(2.5f);
	CHECK(field.world->playerInfo(enemy, info) && info.deaths == 0 && field.world->hitPoints(info.soldier) == 100);
}

TEST(Drones_BotLeadersSendOutSentries)
{
	// A bot leading a squad, with a rifle and the sentry drone's detonator,
	// sees an enemy 30 m off: it sends out the drone, then takes its rifle.
	// The detonator (SentryDroneDetonator: FireAndForget, strength 20
	// against infantry) outscores the rifle while the bot faces the enemy;
	// the trigger waits the reaction time, (1 - 0.4)(1.5 + U[0,1]) s
	// (AIDLL 0x100777a0); with the drone out it scores nothing.
	Field field;
	if (!field.loaded) {
		return;
	}
	field.templates.registerType(4, "GenericFireArm");
	world::ObjectTemplate* rifle = field.templates.create("GenericFireArm", "eu_ar_rifle");
	rifle->settings()["itemIndex"] = "3";
	world::ObjectTemplate* kit = field.templates.create("Kit", "EU_Assault");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"unl_drone_sentry_detonator", {}, {}});
	Console console;
	game::BotSettings settings;
	game::registerBotConsoleMethods(console, settings);
	game::BotManager bots(*field.world, settings);
	const int bot = field.world->addPlayer("Eu", 2, true);
	field.world->joinSquad(bot, field.world->openSquad(2));
	CHECK(field.world->spawnSoldier(bot));
	const int enemy = field.world->addPlayer("Pac", 1, false);
	CHECK(field.world->spawnSoldier(enemy));
	game::GameWorld::PlayerInfo info;
	field.world->playerInfo(enemy, info);
	field.world->setSoldierPosition(info.soldier, {0, 0, 30});
	for (int i = 0; i < 30 * 3; ++i) {
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
	}
	CHECK(field.world->drone(bot) != 0);
	CHECK(field.world->playerInfo(bot, info) && info.inHandSlot == 3);
}

// The map's other PlayerControlObjects (GameWorld::mapObjects, the map
// node 0x00793b60's list): the sentry drone isn't a vehicle body, so it
// isn't in vehicleList, but the map lists it, its icon turned by the gun
// bundle its camera rides (vehicleHud.useVehicleCameraRotation).
TEST(Drones_OnTheMapList)
{
	Field field;
	if (!field.loaded) {
		return;
	}
	const int leader = field.spawnLeader("unl_drone_sentry_detonator");
	CHECK(field.world->mapObjects().empty());
	field.launch();
	const uint32_t drone = field.world->drone(leader);
	CHECK(drone != 0);
	field.run(0.5f);
	for (const auto& v : field.world->vehicleList()) {
		CHECK(v.object != drone);
	}
	const auto list = field.world->mapObjects();
	CHECK(list.size() == 1 && list[0].object == drone);
	CHECK(!list.empty() && !std::isnan(list[0].cameraYaw) && across(list[0].position, field.at(drone)) < 0.01f);
}

// The fire plan's useSiren and reportEnemiesToTeam statements (AIDLL
// 0x100d80f0, 0x100d7ff0), both set in UAVDrone: as the drone takes its
// target, PIAltFire is held for a second and the siren (Car_horn_Alt, a
// SingleFireComp) sounds once; the target is reported through IAIGame slot
// 0x68 (0x00895ab0) by the auto controller's player: its "spotted" voice
// on TCTeam to the drone's team only, and not again within 5 s.
TEST(Drones_SentrySirenAndReport)
{
	Field field;
	if (!field.loaded) {
		return;
	}
	const int leader = field.spawnLeader("unl_drone_sentry_detonator");
	const int enemy = field.world->addPlayer("Pac", 1, true);
	CHECK(field.world->spawnSoldier(enemy));
	const int mate = field.world->addPlayer("Eu", 2, true);
	CHECK(field.world->spawnSoldier(mate));
	field.launch();
	const uint32_t drone = field.world->drone(leader);
	CHECK(drone != 0);
	field.run(1.5f);
	const auto sirens = [&] {
		int n = 0;
		for (const auto& e : field.world->takeWeaponSounds()) {
			n += e.weapon == "Car_horn_Alt" && e.player == -1 && e.object == drone ? 1 : 0;
		}
		return n;
	};
	CHECK(sirens() == 0);
	field.world->takeRadioHeard();
	field.world->reportBattlefieldObjects(leader, {enemy});
	field.run(0.2f);
	CHECK(sirens() == 1);
	std::vector<int> hearers;
	for (const auto& heard : field.world->takeRadioHeard()) {
		if (heard.senderTeam != 0) {
			CHECK(heard.sender == -1 && heard.senderObject == drone && heard.senderTeam == 2 && heard.channel == 1
				&& heard.voice == "spotted");
			hearers.push_back(heard.receiver);
		}
	}
	CHECK(hearers.size() == 2 && std::count(hearers.begin(), hearers.end(), leader) == 1
		&& std::count(hearers.begin(), hearers.end(), mate) == 1);
	// Held on the same target: no second siren, no report within 5 s.
	field.run(1.0f);
	CHECK(sirens() == 0);
	for (const auto& heard : field.world->takeRadioHeard()) {
		CHECK(heard.senderTeam == 0);
	}
}
