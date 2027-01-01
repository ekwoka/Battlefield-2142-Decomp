// Firearms and projectiles.
#include "Animation/FirstPerson.h"
#include "Game/Weapons.h"
#include "Geometry/GeometryTemplateManager.h"
#include "IO/File/FileManager.h"
#include "Physics/MaterialManager.h"
#include "TestMain.h"
#include "World/ObjectTemplateManager.h"
#include "World/Object.h"
#include "World/WorldConsole.h"
#include "Console/Console.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>

using namespace dice::hfe;

namespace {

void registerArchiveTemplateCommands(Console& console, world::ObjectTemplateManager& templates,
	const io::FileManager& files, const std::vector<std::string>& directories)
{
	std::vector<std::string> types, properties;
	for (const std::string& directory : directories) {
		for (const std::string& path : files.listFilesRecursive(directory)) {
			const bool con = path.size() >= 4 && path.substr(path.size() - 4) == ".con";
			const bool tweak = path.size() >= 6 && path.substr(path.size() - 6) == ".tweak";
			if (!con && !tweak) {
				continue;
			}
			std::string text;
			if (!files.readText(path, text)) {
				continue;
			}
			std::istringstream lines(text);
			std::string line;
			while (std::getline(lines, line)) {
				std::istringstream words(line);
				std::string command, value;
				words >> command >> value;
				if (command == "ObjectTemplate.create" && !value.empty()) {
					types.push_back(value);
				} else if (command.rfind("ObjectTemplate.", 0) == 0) {
					properties.push_back(command.substr(std::string("ObjectTemplate.").size()));
				}
			}
		}
	}
	std::sort(types.begin(), types.end());
	types.erase(std::unique(types.begin(), types.end()), types.end());
	uint32_t classId = 1;
	for (const std::string& type : types) {
		if (!templates.classIdOf(type)) {
			templates.registerType(classId++, type);
		}
	}
	world::registerUntypedTemplateProperties(console, templates, properties);
}

} // namespace

TEST(Weapons_FirePulseIncludesUnlimitedAmmoAndRejectsCooldown)
{
	game::FireArmSettings settings;
	settings.magSize = -1;
	settings.roundsPerMinute = 600;
	game::FireArm gun(settings);
	CHECK(!gun.firedThisTick());
	CHECK(gun.tick(1 / 30.0f, true));
	CHECK(gun.firedThisTick() && gun.roundsInMag() == -1);
	CHECK(!gun.tick(1 / 30.0f, true) && !gun.firedThisTick());
	CHECK(!gun.tick(1 / 30.0f, true) && !gun.firedThisTick());
	CHECK(gun.tick(1 / 30.0f, true) && gun.firedThisTick());
	CHECK(!gun.tick(1 / 30.0f, false) && !gun.firedThisTick());
}

TEST(Weapons_IncrementalReloadConsumesOneReservePerRound)
{
	game::FireArmSettings settings;
	settings.magSize = 6;
	settings.nrOfMags = 3;
	settings.reloadAmount = 1;
	settings.reloadTime = 0.8f;
	settings.firstShotExtraTime = 0.2f;
	settings.lastShotExtraTime = 0.4f;
	game::FireArm gun(settings);
	for (int i = 0; i < 80 && gun.roundsInMag() > 0; ++i) {
		gun.tick(1 / 30.0f, true);
	}
	CHECK(gun.roundsInMag() == 0);
	gun.tick(1 / 30.0f, false);
	CHECK(gun.startReload());
	CHECK((gun.animationMessages() & 2) != 0);
	for (int i = 0; i < 30; ++i) {
		gun.tick(1 / 30.0f, false);
	}
	CHECK(gun.roundsInMag() == 1 && gun.magsLeft() == 1); // three with the loaded one
	for (int i = 0; i < 100 && gun.reloading(); ++i) {
		gun.tick(1 / 30.0f, false);
	}
	CHECK(!gun.reloading() && gun.roundsInMag() == 2 && gun.magsLeft() == 0);
	CHECK((gun.animationMessages() & 2) == 0);
}

TEST(Weapons_MinimumAutoReloadDelayIsSeparateFromReloadTime)
{
	game::FireArmSettings settings;
	settings.magSize = 1;
	settings.nrOfMags = -1;
	settings.autoReload = true;
	settings.minimumReloadTicks = 12;
	settings.reloadTime = 0.2f;
	game::FireArm gun(settings);
	CHECK(gun.tick(1 / 30.0f, true));
	CHECK(!gun.reloading());
	for (int i = 0; i < 11; ++i) {
		gun.tick(1 / 30.0f, false);
		CHECK(!gun.reloading());
	}
	gun.tick(1 / 30.0f, false);
	CHECK(gun.reloading());
}

// The weapon HUD's reload share (firearm slot 0x9c -> 0x005f3910): an
// autoReload gun's bar runs over minimumTimeUntilReload + reloadTime from
// the shot that empties the magazine (us_ag's pilot cannon: 6 s + 1 s),
// not just the reload.
TEST(Weapons_ReloadShareCountsTheMinimumWait)
{
	game::FireArmSettings settings;
	settings.magSize = 1;
	settings.nrOfMags = -1;
	settings.autoReload = true;
	settings.minimumReloadTicks = 180;
	settings.reloadTime = 1;
	game::FireArm gun(settings);
	CHECK(gun.reloadShareLeft() == 0); // full: no bar
	CHECK(gun.tick(1 / 30.0f, true));
	float previous = gun.reloadShareLeft();
	CHECK(previous > 0.99f);
	bool reloaded = false;
	for (int i = 1; i <= 220 && !reloaded; ++i) {
		gun.tick(1 / 30.0f, false);
		const float left = gun.reloadShareLeft();
		CHECK(left <= previous + 1e-5f);
		if (i == 90) {
			CHECK(!gun.reloading());
			CHECK(std::abs(left - 4 / 7.0f) < 0.01f); // 3 s of 7 gone
		}
		if (i == 185) {
			CHECK(gun.reloading());
			CHECK(left > 0 && left < 1 / 7.0f);
		}
		previous = left;
		reloaded = i > 185 && left == 0;
	}
	CHECK(reloaded && gun.roundsInMag() == 1);
}

// The ammo's on-enable (0x005f4bb0) held by a soldier clears the
// minimumTimeUntilReload end (+0x18) with the reload state: drawn again
// mid-wait, an empty autoReload gun reloads at once. Without a soldier
// (reloadWithoutPlayer) the wait is kept.
TEST(Weapons_EnableClearsTheMinimumReloadWait)
{
	for (const bool soldier : {true, false}) {
		game::FireArmSettings settings;
		settings.magSize = 1;
		settings.nrOfMags = -1;
		settings.autoReload = true;
		settings.minimumReloadTicks = 30;
		settings.reloadTime = 0.2f;
		game::FireArm gun(settings);
		CHECK(gun.tick(1 / 30.0f, true));
		gun.tick(1 / 30.0f, false);
		CHECK(!gun.reloading());
		gun.enable(soldier);
		// The round's 3-tick interval (600 a minute) still runs, then the
		// reload (soldier) or the rest of the 30-tick wait.
		for (int i = 0; i < 4; ++i) gun.tick(1 / 30.0f, false);
		CHECK(gun.reloading() == soldier);
	}
}

TEST(Weapons_IncrementalReloadUsesRetailPhasesAndTicks)
{
	game::FireArmSettings settings;
	settings.magSize = 6;
	settings.nrOfMags = -1;
	settings.reloadAmount = 1;
	settings.reloadTime = 0.8f;
	settings.lastShotExtraTime = 1.35f;
	settings.changeMagAt = 0.9f;
	game::FireArm gun(settings);
	for (int i = 0; i < 80 && gun.roundsInMag() > 0; ++i) {
		gun.tick(1 / 30.0f, true);
	}
	gun.tick(1 / 30.0f, false);
	CHECK(gun.startReload());
	std::vector<int> events {gun.takeReloadSoundEvent()};
	int ticks = 0;
	while (gun.reloading() && ticks < 250) {
		CHECK(gun.reloadLeft() >= 0 && gun.reloadLeft() <= settings.reloadTime);
		gun.tick(1 / 30.0f, false);
		++ticks;
		if (const int event = gun.takeReloadSoundEvent()) {
			events.push_back(event);
		}
		if (ticks == 20) CHECK(gun.roundsInMag() == 0);
		if (ticks == 21) CHECK(gun.roundsInMag() == 1);
	}
	CHECK(ticks == 184 && gun.roundsInMag() == 6);
	CHECK(events == std::vector<int>({4, 5, 5, 5, 5, 5, 6}));
}

TEST(Weapons_ParsesAnimationAndReloadSettings)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "GenericFireArm");
	auto* weapon = templates.create("GenericFireArm", "configured");
	weapon->components().push_back("SingleFireComp");
	weapon->settings()["ammo.reloadAmount"] = "1";
	weapon->settings()["ammo.firstShotExtraTime"] = "0.25";
	weapon->settings()["ammo.lastShotExtraTime"] = "1.25";
	weapon->settings()["ammo.minimumTimeUntilReload"] = "5.4";
	weapon->settings()["animation.useShiftAnimation"] = "1";
	weapon->settings()["animation.shiftDelay"] = "0.75";
	weapon->settings()["animation.loopingFire"] = "1";
	weapon->settings()["fire.showWeaponAfterReloadDelay"] = "0.4";
	const auto settings = game::FireArmSettings::fromTemplate(*weapon);
	CHECK(settings.reloadAmount == 1 && settings.firstShotExtraTime == 0.25f && settings.lastShotExtraTime == 1.25f);
	CHECK(settings.minimumReloadTicks == 162 && settings.shiftDelayTicks == 22);
	CHECK(settings.useShiftAnimation && settings.loopingFire && settings.showAfterReloadTicks == 12);
}

TEST(Weapons_ShiftAndHeldFireAnimation)
{
	game::FireArmSettings tool;
	tool.magSize = -1;
	tool.loopingFire = true;
	game::FireArm repair(tool);
	CHECK(repair.tick(1 / 30.0f, true));
	CHECK((repair.animationMessages() & 1) != 0 && repair.animationPulses() == 0);
	repair.tick(1 / 30.0f, true);
	CHECK((repair.animationMessages() & 1) != 0);
	repair.tick(1 / 30.0f, false);
	CHECK((repair.animationMessages() & 1) == 0);

	game::FireArmSettings bolt;
	bolt.magSize = 2;
	bolt.useShiftAnimation = true;
	bolt.shiftDelayTicks = 4;
	bolt.allowZoomOnROF = true;
	game::FireArm rifle(bolt);
	CHECK(rifle.tick(1 / 30.0f, true));
	CHECK(!rifle.zoomBusy());
	bool shifted = false;
	int shots = 1;
	for (int i = 0; i < 10; ++i) {
		shots += rifle.tick(1 / 30.0f, true) ? 1 : 0;
		if (rifle.animationPulses() & 32) {
			shifted = true;
			CHECK(shots == 1);
			CHECK(rifle.zoomBusy());
		}
	}
	CHECK(shifted && shots == 2);
}

TEST(Weapons_DamageFallsOffWithDistance)
{
	game::ProjectileSettings rifle; // eu_ar_rifleProjectile
	rifle.damage = 29;
	rifle.minDamage = 20;
	rifle.distToStartLoseDamage = 35;
	rifle.distToMinDamage = 65;
	CHECK(rifle.damageAt(10) == 29);
	CHECK(std::fabs(rifle.damageAt(50) - 24.5f) < 1e-4f);
	CHECK(rifle.damageAt(200) == 20);
}

TEST(Weapons_FireRateAndReload)
{
	game::FireArmSettings settings; // 600 rounds per minute, 30 rounds, 5 mags, 2 s reload
	settings.magSize = 4;
	settings.autoReload = true; // ammo.autoReload: the reload starts by itself
	game::FireArm arm(settings);
	int shots = 0;
	for (int tick = 0; tick < 30; ++tick) {
		shots += arm.tick(1 / 30.0f, true) ? 1 : 0;
		if (tick == 11) {
			CHECK(shots == 4);         // a round every 3 ticks, then empty
			CHECK(arm.reloading());
		}
	}
	CHECK(shots == 4); // still reloading after one second
	for (int tick = 0; tick < 60; ++tick) {
		shots += arm.tick(1 / 30.0f, true) ? 1 : 0;
	}
	CHECK(shots > 4 && arm.magsLeft() == 3);
}

// The active defence (ads_land / ads_air: 12 rounds per minute, one round,
// 12 s reload, endless magazines): its ammo use (0x005d9980) asks for no
// reload, so the update starts it once the round's 5 s interval is over.
TEST(Weapons_ActiveDefenceReloadsAfterTheShield)
{
	game::FireArmSettings settings;
	settings.roundsPerMinute = 12;
	settings.magSize = 1;
	settings.nrOfMags = -1;
	settings.reloadTime = 12;
	settings.autoReload = true;
	settings.activeDefense = true;
	game::FireArm arm(settings);
	CHECK(arm.tick(1 / 30.0f, true));
	int tick = 1;
	for (; tick < 300 && !arm.reloading(); ++tick) {
		arm.tick(1 / 30.0f, false);
	}
	CHECK(tick >= 150 && tick <= 152); // 1800 / 12 ticks
	for (int i = 0; i < 359; ++i) {
		arm.tick(1 / 30.0f, false);
	}
	CHECK(arm.reloading());
	arm.tick(1 / 30.0f, false);
	arm.tick(1 / 30.0f, false);
	CHECK(!arm.reloading() && arm.roundsInMag() == 1);
}

// A SupplyObject's refill (the ammo's slot 0xa8, 0x005f5110 -> 0x005f4ef0)
// gives refillAmmoSpeed x 0.2 per cent of the whole load each 0.2 s update:
// nrOfMags magazines (the loaded one with them), or magSize rounds into the magazine with
// nrOfMags 1 or -1. A whole one comes once the kept fraction is above 1;
// the fraction is dropped after more than 30 ticks without a refill. The
// values are the shipped gunships' (as_ag / us_ag in both mods: pilot
// rockets 10 x 6, guided missiles 1 x 8, cannon -1 x -1) and the helipad
// dummy's refillAmmoSpeed 12.
TEST(Weapons_ResupplyGivesAShareOfTheWholeLoad)
{
	const float percent = 12 * 0.2f;
	const auto spend = [](game::FireArm& gun, int mags) {
		for (int m = 0; m < mags; ++m) {
			for (int i = 0; i < 300 && gun.roundsInMag() > 0; ++i) {
				gun.tick(1 / 30.0f, i % 2 == 0);
			}
			CHECK(gun.startReload());
			for (int i = 0; i < 30 && gun.reloading(); ++i) {
				gun.tick(1 / 30.0f, false);
			}
		}
	};
	game::FireArmSettings rockets;
	rockets.magSize = 10;
	rockets.nrOfMags = 6;
	rockets.reloadTime = 0.1f;
	game::FireArm pilot(rockets);
	CHECK(!pilot.resupply(percent, 100)); // full: nothing taken
	spend(pilot, 5);
	CHECK(pilot.magsLeft() == 0 && pilot.roundsInMag() == 10);
	uint32_t now = 1000;
	// 6 x 2.4 % = 0.144 of a magazine an update: the first after 7 updates
	// (1.4 s; one magazine's 2.4 % would take 42, 8.3 s).
	for (int update = 1; update <= 35; ++update) {
		CHECK(pilot.resupply(percent, now += 6));
		if (update == 6) {
			CHECK(pilot.magsLeft() == 0);
		} else if (update == 7) {
			CHECK(pilot.magsLeft() == 1);
		}
	}
	CHECK(pilot.magsLeft() == 5 && pilot.roundsInMag() == 10);
	CHECK(!pilot.resupply(percent, now += 6));

	// The fraction lives 30 ticks: a gap of 30 keeps it, 31 drops it.
	for (const uint32_t gap : {30u, 31u}) {
		game::FireArm again(rockets);
		spend(again, 1);
		now = 5000;
		for (int update = 0; update < 6; ++update) {
			again.resupply(percent, now += 6); // 0.864 kept
		}
		CHECK(again.magsLeft() == 4);
		again.resupply(percent, now += gap);
		CHECK(again.magsLeft() == (gap == 30 ? 5 : 4));
	}

	// Guided missiles: 8 x 2.4 % = 0.192 a missile an update.
	game::FireArmSettings guided;
	guided.magSize = 1;
	guided.nrOfMags = 8;
	guided.reloadTime = 0.1f;
	game::FireArm gunner(guided);
	spend(gunner, 3);
	CHECK(gunner.magsLeft() == 4);
	now = 9000;
	for (int update = 1; update <= 6; ++update) {
		gunner.resupply(percent, now += 6);
		CHECK(gunner.magsLeft() == (update < 6 ? 4 : 5));
	}

	// One magazine: rounds into it, a part-spent one included (10 x 2.4 %).
	game::FireArmSettings single = rockets;
	single.nrOfMags = 1;
	game::FireArm one(single);
	for (int i = 0; i < 300 && one.roundsInMag() > 6; ++i) {
		one.tick(1 / 30.0f, i % 2 == 0);
	}
	CHECK(one.roundsInMag() == 6 && one.magsLeft() == 0);
	now = 12000;
	for (int update = 1; update <= 5; ++update) {
		CHECK(one.resupply(percent, now += 6));
		CHECK(one.roundsInMag() == (update < 5 ? 6 : 7)); // 1.2 after 5
	}
	for (int update = 0; update < 20; ++update) {
		one.resupply(percent, now += 6);
	}
	CHECK(one.roundsInMag() == 10 && one.magsLeft() == 0);
	CHECK(!one.resupply(percent, now += 6));

	// magSize -1 (the cannons): never takes ammo.
	game::FireArmSettings cannon;
	cannon.magSize = -1;
	cannon.nrOfMags = -1;
	game::FireArm unlimited(cannon);
	CHECK(!unlimited.resupply(percent, 100));
}

// nrOfMags counts the loaded magazine (the ammo's list, 0x005f4c70): the
// shots a gun has in all, reloading by itself or by hand, with a reload time
// and with none (the Remaster's motion sensor: 1 x 1, reloadTime 0), a
// magazine or a round (ammo.reloadAmount) at a time. The per-round counts
// are the original component's, run: 3 x 6 gives 8, 16 x 4 gives 19.
TEST(Weapons_MagazinesCountTheLoadedOne)
{
	const auto shotsOf = [](const game::FireArmSettings& settings, int ticks) {
		game::FireArm gun(settings);
		int shots = 0;
		for (int i = 0; i < ticks; ++i) {
			if (!settings.autoReload && gun.roundsInMag() == 0) {
				gun.startReload();
			}
			shots += gun.tick(1 / 30.0f, i % 2 == 0) ? 1 : 0;
		}
		return shots;
	};
	for (const bool automatic : {false, true}) {
		for (const float reloadTime : {0.0f, 0.2f}) {
			game::FireArmSettings settings;
			settings.roundsPerMinute = 1800;
			settings.autoReload = automatic;
			settings.reloadTime = reloadTime;
			settings.magSize = 2;
			for (const int mags : {0, 1, 2, 5}) {
				settings.nrOfMags = mags;
				CHECK(game::FireArm(settings).roundsInAll() == 2 * std::max(mags, 1));
				CHECK(shotsOf(settings, 600) == 2 * std::max(mags, 1));
			}
			settings.nrOfMags = -1; // without end, a reload still between them
			CHECK(game::FireArm(settings).magazines() == -1 && game::FireArm(settings).roundsInAll() == 2);
			CHECK(shotsOf(settings, 600) > 50);
			settings.magSize = -1; // no magazine
			CHECK(shotsOf(settings, 600) == 300 && game::FireArm(settings).roundsInAll() == -1);
			settings.reloadAmount = 1;
			settings.magSize = 6;
			settings.nrOfMags = 3;
			CHECK(shotsOf(settings, 900) == 8);
			settings.magSize = 4;
			settings.nrOfMags = 16;
			CHECK(shotsOf(settings, 900) == 19);
		}
	}
}

// What a refill and a round picked up give by nrOfMags (0x005f4ef0,
// 0x005f50d0, asked by 0x005f4520): 1 or -1 rounds into the magazine, more
// a spare, an empty loaded magazine not counted; 0 and magSize -1 nothing.
TEST(Weapons_ReplenishByMagazineCount)
{
	const auto emptied = [](int magSize, int mags) {
		game::FireArmSettings settings;
		settings.roundsPerMinute = 1800;
		settings.magSize = magSize;
		settings.nrOfMags = mags;
		game::FireArm gun(settings);
		for (int i = 0; i < 40 && gun.roundsInMag() > 0; ++i) {
			gun.tick(1 / 30.0f, i % 2 == 0);
		}
		return gun;
	};
	for (const int mags : {1, -1}) {
		game::FireArm refilled = emptied(3, mags), returned = emptied(3, mags);
		CHECK(refilled.canReplenish() && refilled.resupply(100, 100));
		CHECK(refilled.roundsInMag() == 3 && refilled.magazines() == mags && !refilled.canReplenish());
		for (int i = 1; i <= 5; ++i) {
			returned.giveRoundBack();
			CHECK(returned.roundsInMag() == std::min(i, 3) && returned.magazines() == mags);
		}
	}
	// The credit has to pass 1: one round of a 1 x 1 weapon takes more than
	// one whole load (the original's too).
	game::FireArm sensor = emptied(1, 1);
	CHECK(sensor.resupply(100, 100) && sensor.roundsInMag() == 0);
	CHECK(sensor.resupply(1, 101) && sensor.roundsInMag() == 1);
	CHECK(!sensor.resupply(100, 102) && sensor.roundsInAll() == 1);

	game::FireArm two = emptied(1, 2);
	CHECK(two.magsLeft() == 1 && two.canReplenish());
	two.giveRoundBack();
	two.giveRoundBack();
	CHECK(two.magsLeft() == 2 && two.roundsInMag() == 0 && !two.resupply(100, 100));
	game::FireArmSettings full;
	full.nrOfMags = 2;
	game::FireArm loaded(full);
	loaded.giveRoundBack();
	CHECK(loaded.magsLeft() == 1 && !loaded.canReplenish());

	for (game::FireArm gun : {emptied(1, 0), emptied(-1, -1), emptied(-1, 3)}) {
		const int rounds = gun.roundsInMag(), spares = gun.magsLeft();
		gun.giveRoundBack();
		CHECK(!gun.canReplenish() && !gun.resupply(100, 100) && gun.roundsInMag() == rounds && gun.magsLeft() == spares);
	}
}

// Without ammo.autoReload (the rifles, handguns and launchers) an empty
// magazine stays empty (0x005f45e0 sets +0x44 only with autoReload): each
// press clicks (0x005c2ee0 -> 0x005dc160) until c_PIReload starts the
// reload (the firearm's action 10, 0x005c0f40).
TEST(Weapons_ManualReloadOnly)
{
	game::FireArmSettings settings;
	settings.magSize = 3;
	settings.nrOfMags = 2;
	settings.reloadTime = 1;
	settings.roundsPerMinute = 1800;
	game::FireArm gun(settings);
	int rounds = 0;
	for (int i = 0; i < 90; ++i) {
		rounds += gun.tick(1 / 30.0f, true) ? 1 : 0;
	}
	CHECK(rounds == 3 && gun.roundsInMag() == 0 && !gun.reloading() && gun.magsLeft() == 1);
	CHECK(!gun.takeClick()); // held since before it ran dry: no new press
	gun.tick(1 / 30.0f, false);
	CHECK(!gun.tick(1 / 30.0f, true) && gun.takeClick() && !gun.takeClick());
	CHECK(gun.startReload() && gun.reloading());
	for (int i = 0; i < 31; ++i) {
		gun.tick(1 / 30.0f, false);
	}
	CHECK(!gun.reloading() && gun.roundsInMag() == 3 && gun.magsLeft() == 0);
	// With autoReload the same gun reloads as it runs dry.
	settings.autoReload = true;
	game::FireArm automatic(settings);
	for (int i = 0; i < 3; ++i) {
		automatic.tick(1 / 30.0f, true);
	}
	CHECK(automatic.roundsInMag() == 0 && automatic.reloading());
}

TEST(Weapons_ProjectilesFall)
{
	game::ProjectileSettings settings;
	game::Projectile p;
	p.settings = &settings;
	p.velocity = {0, 0, 900};
	p.timeLeft = 1;
	for (int i = 0; i < 30; ++i) {
		game::moveProjectile(p, 1 / 30.0f);
	}
	// A second at 900 m/s, about half of -14.73 * 1^2 lower.
	CHECK(std::fabs(p.position.z - 900) < 1e-2f);
	CHECK(p.position.y < -6 && p.position.y > -7.5f);
	CHECK(!p.alive);
}

// A round of physicsType Mesh with hasMobilePhysics (the motion mine,
// drag 10, mass 5) is a PhysicsNode.Basic (0x005f6ba0 -> 0x006c70c0): its
// tick (0x006c9060) drags it by its box (0x006c7e00) and damps its
// velocity by 0.99 a tick (0x006c8380), where a Point node drags it as a
// 0.1 m sphere and doesn't damp.
TEST(Weapons_MeshRoundIsABasicNode)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "GenericProjectile");
	world::ObjectTemplate* t = templates.create("GenericProjectile", "mine");
	t->settings()["physicsType"] = "Mesh";
	t->settings()["hasMobilePhysics"] = "1";
	t->settings()["drag"] = "10";
	t->settings()["mass"] = "5";
	game::ProjectileSettings settings = game::ProjectileSettings::fromTemplate(*t);
	CHECK(settings.basicNode && !settings.rotationalPoint);
	settings.boxSize = {0.3f, 0.3f, 0.3f};
	game::Projectile p;
	p.settings = &settings;
	p.velocity = {0, 0, 10};
	p.timeLeft = 10;
	game::moveProjectile(p, 1 / 30.0f, 0);
	// drag / mass x |v| x the face's area (0.3 x 0.3 x 0.785) along z: 14.13
	// m/s^2 for the tick, then x 0.99.
	const float expected = (10 - 10 * 2 * 0.3f * 0.3f * 0.785f * 10 / 30) * 0.99f;
	std::fprintf(stderr, "  basic node: %.4f m/s after a tick (%.4f expected)\n", p.velocity.z, expected);
	CHECK(std::fabs(p.velocity.z - expected) < 1e-3f);
	// Without drag, only the damping: 0.99^30 over a second.
	settings.drag = 0;
	p.velocity = {0, 0, 10};
	for (int i = 0; i < 30; ++i) {
		game::moveProjectile(p, 1 / 30.0f, 0);
	}
	CHECK(std::fabs(p.velocity.z - 10 * std::pow(0.99f, 30.0f)) < 1e-3f);
	// Without hasMobilePhysics: no node of its type (a Point here).
	t->settings()["hasMobilePhysics"] = "0";
	CHECK(!game::ProjectileSettings::fromTemplate(*t).basicNode);
}

TEST(Weapons_RandomDistributions)
{
	const auto ttl = game::RandomDistribution::parse("CRD_NONE/1/0/0");
	game::Random random;
	CHECK(ttl.sample(random) == 1);
	const auto up = game::RandomDistribution::parse("CRD_UNIFORM/0.52/1.05/0");
	for (int i = 0; i < 100; ++i) {
		const float v = up.sample(random);
		CHECK(v >= 0.52f && v <= 1.05f);
	}
}

TEST(Weapons_GunsHeatUp)
{
	// eu_fav_MachineGun_Firearm: no magazine, 0.02 heat a round, cooling
	// 0.4 a second, overheatPenalty 2. A held trigger never cools (the
	// weapon update cools in fire state 0 only, 0x005c5d5e): 51 rounds.
	game::FireArmSettings settings;
	settings.magSize = -1;
	settings.roundsPerMinute = 1800; // a round a tick
	settings.heatAddWhenFire = 0.02f;
	settings.coolDownPerSec = 0.4f;
	settings.overheatPenalty = 2;
	game::FireArm gun(settings);
	int rounds = 0;
	while (!gun.overheated() && rounds < 1000) {
		rounds += gun.tick(1 / 30.0f, true) ? 1 : 0;
	}
	CHECK(rounds == 51);
	CHECK(!gun.tick(1 / 30.0f, true));
	// The heat is the penalty (2) and cools to 1 in 2.5 s.
	for (int i = 0; i < 70; ++i) {
		gun.tick(1 / 30.0f, false);
	}
	CHECK(gun.overheated());
	for (int i = 0; i < 10; ++i) {
		gun.tick(1 / 30.0f, false);
	}
	CHECK(!gun.overheated() && gun.heat() < 1 && gun.tick(1 / 30.0f, true));
}

// inheritHeatFromPrimary (template +0x2dc) gates the penalty in 0x005c3cb0:
// over 1 the heat stays what the rounds made it, and cools from there.
TEST(Weapons_InheritedHeatTakesNoOverheatPenalty)
{
	game::FireArmSettings settings;
	settings.magSize = -1;
	settings.roundsPerMinute = 1800;
	settings.heatAddWhenFire = 0.3f;
	settings.coolDownPerSec = 0.4f;
	settings.overheatPenalty = 2;
	settings.inheritHeatFromPrimary = true;
	game::FireArm gun(settings);
	int rounds = 0;
	while (!gun.overheated() && rounds < 100) {
		rounds += gun.tick(1 / 30.0f, true) ? 1 : 0;
	}
	CHECK(rounds == 4);
	const auto cooling = [](game::FireArm& g) {
		int ticks = 0;
		while (g.overheated() && ticks < 300) {
			g.tick(1 / 30.0f, false);
			++ticks;
		}
		return ticks;
	};
	// 1.2 cools below 1 in 0.5 s at 0.4 a second.
	const int inherited = cooling(gun);
	CHECK(inherited >= 14 && inherited <= 17);
	settings.inheritHeatFromPrimary = false;
	game::FireArm penalised(settings);
	rounds = 0;
	while (!penalised.overheated() && rounds < 100) {
		rounds += penalised.tick(1 / 30.0f, true) ? 1 : 0;
	}
	CHECK(rounds == 4);
	// The penalty, 2, takes 2.5 s.
	const int penalty = cooling(penalised);
	CHECK(penalty >= 74 && penalty <= 77);
	// The template's property.
	world::ObjectTemplate t(1, "GenericFireArm", "inherits", 1);
	t.settings()["inheritHeatFromPrimary"] = "1";
	CHECK(game::FireArmSettings::fromTemplate(t).inheritHeatFromPrimary);
}

// as_heavy_mech_main_cannon / us_heavy_mech_minigun_firearm: a magazine and
// heat. Held fire overheats them after about 2.8 s although the cooling
// (0.5 a second) is faster than the heat added (0.375 a second); a tapped
// trigger cools between rounds.
TEST(Weapons_WalkerMainGunOverheatsWhenHeld)
{
	game::FireArmSettings settings;
	settings.roundsPerMinute = 450;
	settings.magSize = 450;
	settings.nrOfMags = 1;
	settings.heatAddWhenFire = 0.05f;
	settings.coolDownPerSec = 0.5f;
	settings.overheatPenalty = 2.5f;
	game::FireArm gun(settings);
	int ticks = 0;
	int rounds = 0;
	while (!gun.overheated() && ticks < 600) {
		rounds += gun.tick(1 / 30.0f, true) ? 1 : 0;
		++ticks;
	}
	CHECK(rounds >= 20 && rounds <= 21); // 20 x 0.05 sits on the edge of 1
	CHECK(ticks > 70 && ticks < 90);
	CHECK(gun.heat() == 1);
	// (2.5 - 1) / 0.5 = 3 s of cooling to fire again.
	int wait = 0;
	while (gun.overheated() && wait < 300) {
		gun.tick(1 / 30.0f, false);
		++wait;
	}
	CHECK(wait >= 89 && wait <= 92);
	// A round every other second never gets near 1.
	game::FireArm tap(settings);
	for (int i = 0; i < 20; ++i) {
		tap.tick(1 / 30.0f, true);
		for (int j = 0; j < 60; ++j) {
			tap.tick(1 / 30.0f, false);
		}
	}
	CHECK(!tap.overheated() && tap.heat() == 0);
}

// ammo.reloadWithoutPlayer (0x005f4bb0 / 0x005f3a40): a gun left with a
// reload under way finishes it (runReload); one without the flag forgets
// it (dropReload) and keeps its empty magazine.
TEST(Weapons_ReloadWithoutPlayer)
{
	game::FireArmSettings settings;
	settings.magSize = 2;
	settings.nrOfMags = 2;
	settings.reloadTime = 1;
	settings.roundsPerMinute = 1800;
	settings.autoReload = true;
	for (const bool runs : {true, false}) {
		game::FireArm gun(settings);
		int rounds = 0;
		for (int i = 0; i < 4; ++i) {
			rounds += gun.tick(1 / 30.0f, true) ? 1 : 0;
		}
		CHECK(rounds == 2 && gun.roundsInMag() == 0 && gun.reloading());
		if (runs) {
			for (int i = 0; i < 40; ++i) {
				gun.runReload(1 / 30.0f);
			}
			CHECK(!gun.reloading() && gun.roundsInMag() == 2);
		} else {
			gun.dropReload();
			CHECK(!gun.reloading() && gun.roundsInMag() == 0);
		}
	}
}

// fire.busyUntilButtonRelease (0x005d4800 / 0x005d3c20): a launcher held
// fires one round and neither fires again nor reloads until let go.
TEST(Weapons_BusyUntilButtonRelease)
{
	game::FireArmSettings settings;
	settings.magSize = 1;
	settings.nrOfMags = 3;
	settings.reloadTime = 0.5f;
	settings.roundsPerMinute = 600;
	settings.busyUntilButtonRelease = true;
	settings.autoReload = true;
	game::FireArm gun(settings);
	int rounds = 0;
	for (int i = 0; i < 60; ++i) { // two seconds held
		rounds += gun.tick(1 / 30.0f, true) ? 1 : 0;
	}
	CHECK(rounds == 1 && gun.reloading() && std::fabs(gun.reloadLeft() - 0.5f) < 1e-4f);
	for (int i = 0; i < 20; ++i) { // let go: the reload runs
		gun.tick(1 / 30.0f, false);
	}
	CHECK(!gun.reloading() && gun.roundsInMag() == 1);
	CHECK(gun.tick(1 / 30.0f, true));
}

TEST(Weapons_ProjectileKinds)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "GenericProjectile");
	// Unl_Grenade_EMP_Projectile: an EMP blast of 9 m with the default
	// strength (explosionDamage 500, 0x005e9df0), a fuse.
	world::ObjectTemplate* emp = templates.create("GenericProjectile", "emp");
	emp->settings()["detonation.isEMPWeapon"] = "1";
	emp->settings()["detonation.explosionRadius"] = "9";
	emp->settings()["detonation.explosionMaterial"] = "0";
	emp->settings()["physicsType"] = "RotationalPoint"; // no collision.bouncing: it goes off where it lands
	emp->settings()["timeToLive"] = "CRD_NONE/8/0/0";
	const auto e = game::ProjectileSettings::fromTemplate(*emp);
	CHECK(e.emp && !e.bounces && e.explosionRadius == 9 && e.explosionDamage == 500 && !e.remote);
	// Unl_c4_Projectile: no trigger, no fuse to speak of, no radius of its
	// own (the default 10).
	world::ObjectTemplate* c4 = templates.create("GenericProjectile", "c4");
	c4->settings()["detonation.explosionDamage"] = "1000";
	c4->settings()["detonation.explosionMaterial"] = "80";
	c4->settings()["timeToLive"] = "CRD_NONE/9999/0/0";
	const auto c = game::ProjectileSettings::fromTemplate(*c4);
	CHECK(c.remote && c.explosionRadius == 10 && !c.emp);
	// A bare DefaultDetonationComp (the car horn's): the constructor's
	// defaults, material -1, so no blast; no component: no detonation.
	world::ObjectTemplate* horn = templates.create("GenericProjectile", "horn");
	horn->components().push_back("DefaultDetonationComp");
	horn->settings()["timeToLive"] = "CRD_NONE/9999/0/0";
	const auto h = game::ProjectileSettings::fromTemplate(*horn);
	CHECK(h.detonates && h.explosionDamage == 500 && h.explosionRadius == 10 && h.explosionForce == 150
		&& h.explosionYMod == 1 && h.explosionMaterial == -1 && !h.remote);
	const auto bullet = game::ProjectileSettings::fromTemplate(*templates.create("GenericProjectile", "bullet"));
	CHECK(!bullet.detonates && bullet.explosionRadius == 0);
	// A mine: a trigger.
	world::ObjectTemplate* mine = templates.create("GenericProjectile", "mine");
	mine->settings()["detonation.explosionDamage"] = "200";
	mine->settings()["detonation.explosionRadius"] = "8";
	mine->settings()["detonation.triggerRadius"] = "3";
	mine->settings()["timeToLive"] = "CRD_NONE/9999/0/0";
	const auto m = game::ProjectileSettings::fromTemplate(*mine);
	CHECK(!m.remote && m.triggerRadius == 3 && m.explosionRadius == 8);
}

// A bool setting as 1.51's istringstream reads it (0x004f43e2): the digits
// ahead of the point. Project Remaster's magnetic_ammo has 0.25.
TEST(Weapons_RadiusDetonateWithAirVehiclesIsABool)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "GenericProjectile");
	world::ObjectTemplate* round = templates.create("GenericProjectile", "round");
	CHECK(!game::ProjectileSettings::fromTemplate(*round).radiusDetonateWithAirVehicles);
	for (const auto& [text, on] : {std::pair {"0", false}, {"0.25", false}, {"0.99", false}, {"1", true}, {"1.5", true}, {"3000000000", false}, {"nan", false}}) {
		round->settings()["detonation.radiusDetonateWithAirVehicles"] = text;
		CHECK(game::ProjectileSettings::fromTemplate(*round).radiusDetonateWithAirVehicles == on);
	}
}

TEST(Weapons_ExplosionFalloffAndEmpSteps)
{
	// 0x005a61a0: full within a fifth of the radius, then linear.
	CHECK(game::explosionFalloff(10, 1) == 1 && game::explosionFalloff(10, 2) == 1);
	CHECK(std::fabs(game::explosionFalloff(10, 6) - 0.5f) < 1e-5f && game::explosionFalloff(10, 10) == 0);
	CHECK(game::explosionFalloff(10, 15) == 0);
	// 0x00652980: whole steps of the step size (120 by default), at most
	// the number of steps; a level already falling counts in.
	CHECK(game::addEmpDamage(0, 500, 120, 3) == 3);  // the EMP grenade at its centre
	CHECK(game::addEmpDamage(0, 100, 120, 3) == 1);  // at 80 % of its radius
	CHECK(game::addEmpDamage(0.4f, 100, 120, 3) == 2);
	CHECK(game::addEmpDamage(0, 0.2f, 120, 2) == 1);
}

// A frag grenade (Grenade_hand: friction 0.25, elasticity 0.5) landing on
// grass (friction 0.8, elasticity 0): elasticity (0.5 + 0) / 2 = 0.25 of
// its speed into the ground comes back, and 1 - (0.25 + 0.8) / 2 = 0.475
// of its slide is kept (0x006c0d00); friction over 1 stops the slide.
TEST(Weapons_GrenadeBounce)
{
	const physics::Vec3 v = game::bounceVelocity({4, -8, 0}, {0, 1, 0}, 0.25f, 0.525f);
	CHECK(std::fabs(v.x - 4 * 0.475f) < 1e-5f && std::fabs(v.y - 2) < 1e-5f && v.z == 0);
	const physics::Vec3 stairs = game::bounceVelocity({4, -8, 0}, {0, 1, 0}, 0.25f, 2.6f);
	CHECK(stairs.x == 0 && std::fabs(stairs.y - 2) < 1e-5f);
}

// The motion mine's follow (Unl_Mine_Motion: acceleration 60, deAcceleration
// 50, armingSpeed 7.2, speedModifier 2, useTargetSpeed): a parked vehicle
// gives no speed to chase at; one at 5 m/s is chased up to 5 m/s; once it
// has gone over 7.2 m/s, at twice its top speed.
TEST(Weapons_MotionMineFollow)
{
	game::ProjectileSettings s;
	s.seek = game::ProjectileSettings::Seek::Magnet;
	s.acceleration = 60;
	s.deAcceleration = 50;
	s.maxSpeed = 300;
	s.armingSpeed = 7.2f;
	s.speedModifier = 2;
	s.predictionFactor = 0.1f;
	s.useTargetSpeed = true;
	game::Projectile mine;
	mine.settings = &s;
	mine.resting = true;
	game::followMagnet(mine, {10, 0, 0}, {0, 0, 0}, 1 / 30.0f);
	CHECK(mine.resting && physics::lengthSquared(mine.velocity) == 0); // parked: never chased
	game::followMagnet(mine, {10, 0, 0}, {0, 0, 5}, 1 / 30.0f);
	CHECK(!mine.resting && std::fabs(mine.velocity.x - 2) < 1e-4f && !mine.armed);
	for (int i = 0; i < 30; ++i) {
		game::followMagnet(mine, {10, 0, 0}, {0, 0, 5}, 1 / 30.0f);
	}
	const float capped = std::sqrt(physics::lengthSquared(mine.velocity));
	CHECK(capped <= 5 + 2 && capped >= 5 - 2);
	game::followMagnet(mine, {10, 0, 0}, {0, 0, 9}, 1 / 30.0f);
	CHECK(mine.armed && std::fabs(mine.targetTopSpeed - 9) < 1e-4f);
	for (int i = 0; i < 60; ++i) {
		game::followMagnet(mine, {10, 0, 0}, {0, 0, 4}, 1 / 30.0f); // slower now: still chased at 18
	}
	const float armed = std::sqrt(physics::lengthSquared(mine.velocity));
	CHECK(armed > 16 && armed < 20);
}

// DefaultFollowComp's followTime (0x005ed1a0): the AA missile (TTHeat,
// trackingDelay 0, followTime 10) turns only from its lock plus the
// tracking delay until followTime after it; a lock taken from none
// restarts that (0x005b3e60).
TEST(Weapons_FollowTimeLimitsTheGuidance)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "GenericProjectile");
	world::ObjectTemplate* aa = templates.create("GenericProjectile", "aa");
	aa->settings()["seek.targetType"] = "TTHeat";
	aa->settings()["seek.trackingDelay"] = "0.2";
	aa->settings()["follow.followTime"] = "10";
	aa->settings()["follow.targetActivation"] = "1";
	aa->settings()["timeToLive"] = "CRD_NONE/20/0/0";
	const auto s = game::ProjectileSettings::fromTemplate(*aa);
	CHECK(s.followTime == 10 && s.targetActivation && std::fabs(s.seekDelay - 0.2f) < 1e-6f);
	game::Projectile p;
	p.settings = &s;
	p.age = 0.1f;
	CHECK(!game::followActive(p)); // no lock: trackingDelay after the launch
	p.age = 0.3f;
	CHECK(game::followActive(p));
	p.followFrom = 1.2f; // locked at 1 s
	p.age = 1.1f;
	CHECK(!game::followActive(p));
	p.age = 11.2f;
	CHECK(game::followActive(p));
	p.age = 11.3f;
	CHECK(!game::followActive(p)); // flies on unguided
	const auto open = game::ProjectileSettings::fromTemplate(*templates.create("GenericProjectile", "plain"));
	game::Projectile q;
	q.settings = &open;
	q.age = 1000;
	CHECK(open.followTime == 0 && !open.targetActivation && game::followActive(q)); // 0: no limit
}

// The deviation components' spread (0x005b28d0, 0x005f5540): normal(0, 1)
// numbers; a round deviating by `dev` moves dev x 0.01 x the firearm's
// velocity per unit along its up and right axes; 0.01 or less is none.
TEST(Weapons_DeviationIsNormal)
{
	game::Random random;
	game::Gaussian gaussian;
	double sum = 0, squares = 0;
	constexpr int kCount = 20000;
	for (int i = 0; i < kCount; ++i) {
		const double g = gaussian.next(random);
		sum += g;
		squares += g * g;
	}
	const double mean = sum / kCount, deviation = std::sqrt(squares / kCount - mean * mean);
	CHECK(std::fabs(mean) < 0.03 && std::fabs(deviation - 1) < 0.03);
	const physics::Vec3 v = game::deviateVelocity({0, -10, 0}, {1, 0, 0}, {0, 0, 1}, 10, 45, 1, -2);
	CHECK(std::fabs(v.z - 4.5f) < 1e-4f && std::fabs(v.x + 9) < 1e-4f && v.y == -10);
	const physics::Vec3 none = game::deviateVelocity({0, -10, 0}, {1, 0, 0}, {0, 0, 1}, 10, 0.01f, 1, 1);
	CHECK(none.x == 0 && none.z == 0);
}

// deviation.setFireDev max perShot decay (a method of three floats,
// 0x004e7c73 -> 0x005f5360) keeps its numbers on the template; the build-up (0x005f5540 a
// round, 0x005dedb0 an update) grows by perShot to max, decays unless the
// trigger is held, and never stays below 0 once it decays; minDev adds.
TEST(Weapons_DeviationBuildUp)
{
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	Console console;
	world::registerWorldConsoleMethods(console, templates, objects);
	world::registerUntypedTemplateProperties(console, templates, {"deviation.minDev"});
	templates.registerType(1, "GenericFireArm");
	std::string out;
	for (const char* line : {"ObjectTemplate.create GenericFireArm rifle", "ObjectTemplate.deviation.setFireDev 2.0 0.24 0.09",
			 "ObjectTemplate.deviation.minDev 0.5", "ObjectTemplate.create GenericFireArm mg",
			 "ObjectTemplate.deviation.setFireDev -1 -0.09 -0.009"}) {
		const ConsoleResult r = console.execute(line, out, ConsoleAccess::Script);
		CHECK(r != ConsoleResult::Error);
		if (r == ConsoleResult::Error) {
			std::fprintf(stderr, "  %s: %s\n", line, out.c_str());
		}
	}
	const world::ObjectTemplate* rifle = templates.find("rifle");
	CHECK(rifle && rifle->settings().count("deviation.setFireDev"));
	if (!rifle || !rifle->settings().count("deviation.setFireDev")) {
		return;
	}
	CHECK(rifle->settings().at("deviation.setFireDev") == "2.0 0.24 0.09");
	game::DeviationBuildUp dev = game::DeviationBuildUp::fromTemplate(*rifle);
	CHECK(dev.max == 2.0f && std::fabs(dev.perShot - 0.24f) < 1e-6f && std::fabs(dev.decay - 0.09f) < 1e-6f && dev.minDev == 0.5f);
	for (int i = 0; i < 12; ++i) {
		dev.fired();
		dev.update(true); // held: no decay
	}
	CHECK(dev.value == 2.0f && dev.deviation() == 2.5f);
	dev.update(false);
	CHECK(std::fabs(dev.value - 1.91f) < 1e-5f);
	for (int i = 0; i < 30; ++i) {
		dev.update(false);
	}
	CHECK(dev.value == 0);
	// A machine gun's grows steadier, held at -1; let go, it is 0 at once.
	game::DeviationBuildUp mg = game::DeviationBuildUp::fromTemplate(*templates.find("mg"));
	for (int i = 0; i < 20; ++i) {
		mg.fired();
	}
	CHECK(mg.value == -1.0f);
	mg.update(false);
	CHECK(mg.value == 0);
}

// The push of a blast (0x005a66e0): along the object's axis nearest the line
// from the blast plus that line made a unit, as strong as falloff x
// forceMod x explosionForce x share, at most forceMax less the object's
// speed; a soldier's line gets 5 more upwards; in water a tenth.
TEST(Weapons_BlastPush)
{
	game::BlastPush blast;
	blast.line = {3, 0.5f, 0};
	blast.falloff = 0.5f;
	blast.forceMod = 16;
	blast.forceMax = 5000;
	blast.explosionForce = 10;
	physics::Vec3 push = game::blastPush(blast);
	// The x axis (nearest) plus the unit line, normalised, times 80.
	const float l = std::sqrt(9 + 0.25f);
	physics::Vec3 way {1 + 3 / l, 0.5f / l, 0};
	const float wl = std::sqrt(physics::lengthSquared(way));
	CHECK(std::fabs(push.x - way.x / wl * 80) < 1e-3f && std::fabs(push.y - way.y / wl * 80) < 1e-3f);
	blast.speed = 4990;
	CHECK(std::fabs(std::sqrt(physics::lengthSquared(game::blastPush(blast))) - 10) < 1e-3f);
	blast.speed = 0;
	blast.forceMax = 50;
	CHECK(std::fabs(std::sqrt(physics::lengthSquared(game::blastPush(blast))) - 50) < 1e-3f);
	// A soldier: up by 5, the random factor, and a tenth in water.
	blast.soldier = true;
	blast.forceMax = 1000;
	blast.soldierRandom = 1;
	push = game::blastPush(blast);
	CHECK(push.y > push.x);
	blast.inWater = true;
	CHECK(std::fabs(std::sqrt(physics::lengthSquared(game::blastPush(blast))) - 8) < 1e-3f);
}

// A detonation with a negative explosionDamage (its component 0xc54d's slot
// 0x4c below 0: 0x005a66e0's bVar5) pushes 20 x explosionForce x share,
// along the nearest axis alone, and as a torque pair: (0, f, 0) at the x
// axis turned to the blast, (0, -f/2, 0) opposite and the axis x -f/2 at
// the centre, f = force / 2.9 x max(width, 2).
TEST(Weapons_BlastTwist)
{
	game::BlastPush blast;
	blast.line = {3, 0.5f, 0};
	blast.falloff = 0.25f; // not used
	blast.forceMod = 16;   // not used
	blast.forceMax = 1000;
	blast.explosionForce = 10;
	blast.twist = true;
	CHECK(std::fabs(game::blastPushForce(blast) - 200) < 1e-3f);
	const physics::Vec3 push = game::blastPush(blast);
	CHECK(std::fabs(push.x - 200) < 1e-3f && push.y == 0 && push.z == 0);
	blast.forceMax = 150;
	CHECK(std::fabs(game::blastPushForce(blast) - 150) < 1e-3f);
	// The blast on the object's -x side: a is -x.
	const auto pair = game::blastTwist(blast.axes, blast.line, 200, 5);
	const float f = 200 / 2.9f * 5;
	CHECK(pair[0].at.x == -1 && std::fabs(pair[0].force.y - f) < 1e-2f);
	CHECK(pair[1].at.x == 1 && std::fabs(pair[1].force.y + f / 2) < 1e-2f);
	CHECK(physics::lengthSquared(pair[2].at) == 0 && std::fabs(pair[2].force.x - f / 2) < 1e-2f);
	// The other side, and a narrow object counts 2 m across.
	const auto other = game::blastTwist(blast.axes, {-3, 0, 0}, 200, 1);
	CHECK(other[0].at.x == 1 && std::fabs(other[0].force.y - 200 / 2.9f * 2) < 1e-2f);
}

// The misc flag (0x0058ac90..0x0058acf0): the jump key unless getting up
// or swimming, or the lie key; never while seated (+0x34).
TEST(Weapons_SoldierMiscFlagKeys)
{
	using D = game::SoldierDeviation;
	CHECK(D::miscFlag(true, false, 0, false, false));
	CHECK(D::miscFlag(false, true, 0.5f, true, false));
	CHECK(!D::miscFlag(false, false, 0, false, false));
	CHECK(!D::miscFlag(true, false, 0.5f, false, false));
	CHECK(!D::miscFlag(true, false, 0, true, false));
	CHECK(!D::miscFlag(true, true, 0, false, true));
}

// The soldier deviation (0x005de980) with eu_ar_rifle's numbers: standing
// still it is minDev x devModStand; running adds the speed's part up to its
// maximum; crouched and zoomed it narrows; with its flag (a key held) the
// misc part jumps to its maximum; firing builds up and wears off off the trigger. The
// 3- and 4-number setters are kept by the console (WorldConsole).
TEST(Weapons_SoldierDeviation)
{
	Console console;
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	templates.registerType(1, "GenericFireArm");
	world::registerWorldConsoleMethods(console, templates, objects);
	std::string out;
	for (const char* line :
		{"ObjectTemplate.create GenericFireArm rifle", "ObjectTemplate.createComponent SoldierDeviationComp",
			"ObjectTemplate.deviation.setFireDev 2.0 0.24 0.09", "ObjectTemplate.deviation.setTurnDev 1 0.1 0.2 0.05",
			"ObjectTemplate.deviation.setSpeedDev 1 0.2 0.04 0.12", "ObjectTemplate.deviation.setMiscDev 7 7 0.14"}) {
		CHECK(console.execute(line, out) == ConsoleResult::Ok);
	}
	world::ObjectTemplate* rifle = templates.find("rifle");
	CHECK(rifle->settings()["deviation.setSpeedDev"] == "1 0.2 0.04 0.12");
	rifle->settings()["deviation.minDev"] = "0.43";
	rifle->settings()["deviation.devModStand"] = "1.3";
	rifle->settings()["deviation.devModCrouch"] = "1.1";
	rifle->settings()["deviation.devModZoom"] = "0.6";
	rifle->settings()["deviation.minDevModZoom"] = "0.2";
	game::SoldierDeviation d = game::SoldierDeviation::fromTemplate(*rifle);
	CHECK(d.present);
	d.update(0, 0, 0, 0, false, false, 0, false);
	CHECK(std::fabs(d.deviation() - 0.43f * 1.3f) < 1e-5f);
	for (int i = 0; i < 10; ++i) {
		d.update(1, 0, 0, 0, false, false, 0, false);
	}
	CHECK(std::fabs(d.speed - 1) < 1e-5f); // 0.2 a tick, held at 1
	CHECK(std::fabs(d.deviation() - (0.43f + 1) * 1.3f) < 1e-5f);
	d.update(0, 0, 0, 0, false, false, 1, true); // still, crouched, zoomed: speed decays 0.12
	CHECK(std::fabs(d.deviation() - (0.43f * 0.2f + 0.88f) * 0.6f * 1.1f) < 1e-4f);
	d.update(0, 0, 2, 0, true, false, 0, false); // a jump and a turn
	CHECK(std::fabs(d.misc - 6.86f) < 1e-4f && std::fabs(d.turn - (0.4f - 0.05f)) < 1e-5f);
	d.fire.fired();
	d.update(0, 0, 0, 0, false, true, 0, false);
	CHECK(std::fabs(d.fire.value - 0.24f) < 1e-5f); // held on the trigger
	d.update(0, 0, 0, 0, false, false, 0, false);
	CHECK(std::fabs(d.fire.value - 0.15f) < 1e-5f);
}

// The gun sway (0x005e0da0): zoomed (gunSwayUseZoom), every update a
// step of Max / Steps is put on the look, swinging back at Max; not
// zoomed, nothing. Holding the sprint key with the scope stabilizer
// steadies it (the stability falls to 0 over stabilityTime).
TEST(Weapons_GunSway)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "GenericFireArm");
	world::ObjectTemplate* sniper = templates.create("GenericFireArm", "sniper");
	sniper->components().push_back("DefaultGunSwayComp");
	auto& s = sniper->settings();
	s["sway.gunSwayUseZoom"] = "1";
	s["sway.gunSwayPitchSteps"] = "10";
	s["sway.gunSwayPitchFactor"] = "30";
	s["sway.gunSwayPitchMax"] = "1";
	s["sway.stabilityTime"] = "1";
	s["sway.stabilityRecoverTime"] = "2";
	s["sway.stabilityDuration"] = "5";
	game::GunSway sway = game::GunSway::fromTemplate(*sniper);
	CHECK(sway.present && sway.useZoom);
	const auto random = [] { return 0.5f; };
	float x = 0, y = 0;
	sway.update(1 / 30.0f, false, false, false, x, y, random);
	CHECK(x == 0 && y == 0);
	float swung = 0, most = 0, least = 0;
	for (int i = 0; i < 60; ++i) {
		x = y = 0;
		sway.update(1 / 30.0f, true, false, false, x, y, random);
		swung += y;
		most = std::max(most, swung);
		least = std::min(least, swung);
		CHECK(std::fabs(std::fabs(y) - 30 * 0.1f / 30) < 1e-5f); // factor x step x dt
	}
	std::fprintf(stderr, "  sway between %.3f and %.3f\n", least, most);
	CHECK(most > 0.05f && least < most);
	// Steadied: after a second of the sprint key the stability is 0.
	for (int i = 0; i < 32; ++i) {
		x = y = 0;
		sway.update(1 / 30.0f, true, true, true, x, y, random);
	}
	CHECK(sway.steadying && sway.stability < 1e-4f);
	x = y = 0;
	sway.update(1 / 30.0f, true, true, true, x, y, random);
	CHECK(y == 0);
}

// c_PIReload (0x005c50e0's action 10, 0x005c0f40): a magazine not full is
// replaced after reloadTime, using one of the spares; a full one, one
// reloading already, or none to spare starts nothing.
TEST(Weapons_ManualReload)
{
	game::FireArmSettings settings;
	settings.magSize = 5;
	settings.nrOfMags = 3;
	settings.reloadTime = 1;
	settings.roundsPerMinute = 1800;
	game::FireArm arm(settings);
	CHECK(!arm.startReload()); // full
	CHECK(arm.tick(1 / 30.0f, true) && arm.roundsInMag() == 4);
	CHECK(arm.startReload() && arm.reloading() && !arm.startReload());
	for (int i = 0; i < 28; ++i) {
		CHECK(!arm.tick(1 / 30.0f, true)); // no rounds while it reloads
	}
	for (int i = 0; i < 4; ++i) {
		arm.tick(1 / 30.0f, false);
	}
	CHECK(!arm.reloading() && arm.roundsInMag() == 5 && arm.magsLeft() == 1);
	arm.tick(1 / 30.0f, true);
	CHECK(arm.startReload());
	for (int i = 0; i < 32; ++i) {
		arm.tick(1 / 30.0f, false);
	}
	CHECK(arm.magsLeft() == 0 && arm.roundsInMag() == 5);
	arm.tick(1 / 30.0f, true);
	CHECK(!arm.startReload()); // none to spare
}

// The gunships' rockets and TV missile (ammo.autoReload 1): the ammo's
// may-reload asked by hand (0x005f4670 with 1) refuses, so R does nothing;
// the empty magazine still reloads by itself.
TEST(Weapons_AutoReloadRefusesAReloadByHand)
{
	game::FireArmSettings settings;
	settings.magSize = 10;
	settings.nrOfMags = 6;
	settings.reloadTime = 1;
	settings.autoReload = true;
	game::FireArm arm(settings);
	CHECK(arm.tick(1 / 30.0f, true) && arm.roundsInMag() == 9);
	arm.tick(1 / 30.0f, false);
	CHECK(!arm.startReload() && !arm.reloading());
	for (int i = 0; i < 300 && arm.roundsInMag() > 0; ++i) {
		arm.tick(1 / 30.0f, i % 2 == 0);
	}
	CHECK(arm.roundsInMag() == 0);
	for (int i = 0; i < 60; ++i) {
		arm.tick(1 / 30.0f, false);
	}
	CHECK(arm.roundsInMag() == 10 && arm.magsLeft() == 4);
}

// The gunship's TV missile (rpm 60, magSize 1, minimumTimeUntilReload 3,
// autoReload): tapping the trigger every tick fires one round per reload.
TEST(Weapons_GunshipMissileTapCadence)
{
	game::FireArmSettings settings;
	settings.roundsPerMinute = 60;
	settings.magSize = 1;
	settings.nrOfMags = 8;
	settings.minimumReloadTicks = 90;
	settings.autoReload = true;
	settings.singleFire = true;
	game::FireArm arm(settings);
	int shots = 0;
	for (int i = 0; i < 30 * 12; ++i) {
		shots += arm.tick(1 / 30.0f, i % 2 == 0) ? 1 : 0;
	}
	CHECK(shots == 3); // at 0, 5 and 10 s: the magazine's reload, not the click rate, paces it
}

// A click between rounds: a SingleFireComp keeps it (0x005f1370's +0x6c)
// and fires when the gun is ready; a MultiFireComp's (0x005d5d50) is lost,
// up to and including the tick the round's interval ends.
TEST(Weapons_MultiFireLosesClicksBetweenRounds)
{
	for (bool multi : {false, true}) {
		game::FireArmSettings settings; // 600 a minute: 3 ticks a round
		settings.fireRates = {game::kFireSingle};
		settings.magSize = 10;
		settings.multiFire = multi;
		game::FireArm arm(settings);
		std::vector<int> shots;
		for (int i = 0; i < 12; ++i) {
			if (arm.tick(1 / 30.0f, i % 3 == 0 || i == 1)) { // clicks at 0, 1 (held), 3, 6, 9
				shots.push_back(i);
			}
		}
		CHECK(shots == (multi ? std::vector<int> {0, 6} : std::vector<int> {0, 3, 6, 9}));
		const std::vector<int> late = {0, 4, 8};
		game::FireArm again(settings);
		shots.clear();
		for (int i = 0; i < 12; ++i) {
			if (again.tick(1 / 30.0f, i % 4 == 0)) {
				shots.push_back(i);
			}
		}
		CHECK(shots == late); // a click after the interval goes at once either way
	}
}

// The fire modes (0x005f28a0, 0x005f1370, 0x005f1820, 0x005f1da0): single
// fire takes one round a press, burst burstSize a press (running on
// released), automatic while held; the toggle steps through the rates.
TEST(Weapons_FireModes)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "GenericFireArm");
	world::ObjectTemplate* rifle = templates.create("GenericFireArm", "rifle");
	rifle->settings()["fire.addFireRate.list"] = "0 2";
	rifle->settings()["fire.roundsPerMinute"] = "600";
	const game::FireArmSettings settings = game::FireArmSettings::fromTemplate(*rifle);
	CHECK(settings.fireRates == (std::vector<int> {0, 2}) && settings.burstSize == 3);
	game::FireArm arm(settings);
	CHECK(arm.fireMode() == game::kFireSingle); // the first rate
	const auto hold = [&](int ticks, bool trigger) {
		int shots = 0;
		for (int i = 0; i < ticks; ++i) {
			shots += arm.tick(1 / 30.0f, trigger) ? 1 : 0;
		}
		return shots;
	};
	CHECK(hold(30, true) == 1); // held a second: one round
	CHECK(hold(1, false) == 0);
	// A second press a tick after a round waits for the gun (3 ticks a round).
	CHECK(hold(1, true) == 1 && hold(1, false) == 0 && hold(1, true) == 0 && hold(3, false) == 1);
	CHECK(arm.toggleFireMode() && arm.fireMode() == game::kFireAutomatic);
	CHECK(hold(30, true) == 10); // 600 a minute
	CHECK(arm.toggleFireMode() && arm.fireMode() == game::kFireSingle); // back to the first
	hold(5, false);

	game::FireArmSettings burstSettings = settings;
	burstSettings.fireRates = {1};
	burstSettings.burstSize = 4;
	game::FireArm burst(burstSettings);
	CHECK(burst.fireMode() == game::kFireBurst && !burst.toggleFireMode()); // one rate: no toggle
	int shots = burst.tick(1 / 30.0f, true) ? 1 : 0; // a press, then let go
	for (int i = 0; i < 30; ++i) {
		shots += burst.tick(1 / 30.0f, false) ? 1 : 0;
	}
	CHECK(shots == 4);

	// Without fire.addFireRate: automatic; with the modes off, as held.
	game::FireArm plain(game::FireArmSettings {});
	CHECK(plain.fireMode() == game::kFireAutomatic);
	game::FireArm held(settings);
	held.setUseFireModes(false);
	int heldShots = 0;
	for (int i = 0; i < 30; ++i) {
		heldShots += held.tick(1 / 30.0f, true) ? 1 : 0;
	}
	CHECK(heldShots == 10);
}

// Tracers (0x005f2bb0, 0x005b3e60, 0x005b3cb0): every tracerInterval-th
// round from the first; the tracer trails the round along its flight,
// tracerScaler x tracerSizeModifier long at most and never past its start,
// and closes on it from the muzzle over tracerConvergeDistance.
TEST(Weapons_Tracers)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "GenericProjectile");
	templates.registerType(2, "SimpleObject");
	world::ObjectTemplate* round = templates.create("GenericProjectile", "round");
	round->settings()["tracerTemplate"] = "p_tracer2_eu";
	round->settings()["tracerInterval"] = "2";
	round->settings()["tracerScaler"] = "40";
	round->settings()["tracerSizeModifier"] = "0.25";
	round->settings()["tracerConvergeDistance"] = "75";
	world::ObjectTemplate* tracer = templates.create("SimpleObject", "p_tracer2_eu");
	tracer->setGeometry("p_tracer2_eu_geometry");
	const game::ProjectileSettings s = game::ProjectileSettings::fromTemplate(*round);
	CHECK(s.tracerTemplate == "p_tracer2_eu" && s.tracerInterval == 2 && s.tracerScaler == 40);
	CHECK(s.tracerSizeModifier == 0.25f && s.tracerConvergeDistance == 75 && s.maxTracerScaler == 0.1f);
	CHECK(game::tracerGeometryFor(templates, s) == "p_tracer2_eu_geometry");
	game::ProjectileSettings visualSettings = s;
	visualSettings.tracerGeometry = game::tracerGeometryFor(templates, visualSettings);
	game::FireArm gun(game::FireArmSettings {});
	std::vector<bool> tracers;
	for (int i = 0; i < 5; ++i) {
		tracers.push_back(gun.takeTracer(s.tracerInterval));
	}
	CHECK(tracers == (std::vector<bool> {true, false, true, false, true}));

	const physics::Vec3 origin {0, 1, 0}, offset {0.3f, -0.2f, 0};
	const physics::Vec3 velocity {0, 0, 300};
	// 5 m out: the length is the 5 m flown; 15 % of the way to converging.
	game::TracerLook look = game::tracerLook(s, {0, 1, 5}, velocity, origin, origin, offset, false);
	CHECK(look.shown);
	CHECK(std::fabs(look.axes.rows[2].z - 5) < 1e-4f && std::fabs(look.axes.rows[0].x - 0.25f) < 1e-5f);
	CHECK(std::fabs(look.axes.rows[1].y - 0.25f) < 1e-5f);
	CHECK(std::fabs(look.position.x - 0.3f * (1 - 5 / 75.0f)) < 1e-5f);
	// 50 m: the full 10 m; past 75 m on the round.
	look = game::tracerLook(s, {0, 1, 50}, velocity, origin, origin, offset, false);
	CHECK(std::fabs(look.axes.rows[2].z - 10) < 1e-4f);
	look = game::tracerLook(s, {0, 1, 80}, velocity, origin, origin, offset, false);
	CHECK(look.position.x == 0 && look.position.z == 80);
	// After a hit it sits on the round; a converge distance of -1 always does.
	look = game::tracerLook(s, {0, 1, 5}, velocity, origin, origin, offset, true);
	CHECK(look.position.x == 0);
	game::ProjectileSettings at = s;
	at.tracerConvergeDistance = -1;
	CHECK(game::tracerLook(at, {0, 1, 5}, velocity, origin, origin, offset, false).position.x == 0);
	// Not yet out of the barrel, or not moving: nothing to draw.
	CHECK(!game::tracerLook(s, {0, 1, 0}, velocity, origin, origin, offset, false).shown);
	CHECK(!game::tracerLook(s, {0, 1, 5}, {0, 0, 0.1f}, origin, origin, offset, false).shown);
	// The placed-mesh input used by GameWorld: local and remote rounds share
	// the resolved geometry, transform, length and expiry.
	game::Projectile live;
	live.settings = &visualSettings;
	live.tracer = true;
	live.position = {0, 1, 50};
	live.velocity = velocity;
	live.origin = origin;
	live.tracerStart = origin;
	live.tracerOffset = offset;
	game::Projectile remote = live;
	remote.visual = true;
	remote.ghostObject = 42;
	remote.position = {0, 1, 5};
	game::Projectile expired = live;
	expired.timeLeft = 1 / 30.0f;
	game::moveProjectile(expired, 1 / 30.0f);
	const auto placed = game::placedTracerLooks({live, remote, expired});
	CHECK(placed.size() == 2);
	CHECK(placed[0].geometry == "p_tracer2_eu_geometry" && placed[0].look.shown);
	CHECK(std::fabs(placed[0].look.position.z - 50) < 1e-4f);
	CHECK(std::fabs(placed[0].look.axes.rows[2].z - 10) < 1e-4f);
	CHECK(std::fabs(placed[1].look.position.x - 0.3f * (1 - 5 / 75.0f)) < 1e-5f);
}

TEST(Weapons_RetailProjectileGeometryAndTracerTemplates)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	io::FileManager files;
	files.setRootPath(gameDir);
	files.addSearchPath("mods/bf2142");
	CHECK(files.mountArchive("Objects/Weapons_server.zip", "Objects\\Weapons"));
	CHECK(files.mountArchive("Objects/Vehicles_server.zip", "Objects\\Vehicles"));
	CHECK(files.mountArchive("Objects/Effects_server.zip", "Objects\\Effects"));
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	Console console(&files);
	world::registerWorldConsoleMethods(console, templates, objects);
	geom::GeometryTemplateManager geometries;
	geom::registerGeometryConsoleMethods(console, geometries);
	registerArchiveTemplateCommands(console, templates, files,
		{"Objects/Weapons/Armament/missiles", "Objects/Weapons/Handheld/Unl_Mine_EMP",
			"Objects/Weapons/stationary/eu_sentrygun",
			"Objects/Vehicles/as_heavy_mech", "Objects/Vehicles/us_heavy_mech",
			"Objects/Effects/weapons/tracers/geometry/p_tracer_g"});
	world::registerUntypedTemplateProperties(console, templates,
		{"physicsType", "geometryPart", "tracerTemplate", "tracerInterval", "tracerScaler", "tracerSizeModifier",
			"tracerConvergeDistance", "projectileTemplate", "timeToLive", "armingDelay", "networkableInfo"});
	std::string out;
	for (const char* script : {"Objects/Weapons/Armament/missiles/walker_misslie/walker_missile.con",
			"Objects/Weapons/Armament/missiles/msilo_missile/msilo_missile.con",
			"Objects/Weapons/Armament/missiles/eu_aa_missile/eu_aa_missile.con",
			"Objects/Weapons/Handheld/Unl_Mine_EMP/Unl_Mine_EMP.con",
			"Objects/Weapons/stationary/eu_sentrygun/eu_sentrygun.con",
			"Objects/Vehicles/as_heavy_mech/as_heavy_mech.con", "Objects/Vehicles/us_heavy_mech/us_heavy_mech.con",
			"Objects/Effects/weapons/tracers/geometry/p_tracer_g/p_tracer2_as.con",
			"Objects/Effects/weapons/tracers/geometry/p_tracer_g/p_tracer2_eu.con"}) {
		CHECK(console.run(script, {}, out));
	}
	const world::ObjectTemplate* walker = templates.find("walker_missile");
	const world::ObjectTemplate* silo = templates.find("msilo_missile");
	const world::ObjectTemplate* aa = templates.find("eu_aa_missile");
	const world::ObjectTemplate* stationBullet = templates.find("eu_SentryGun_FireArm_Projectile");
	const world::ObjectTemplate* asMechAA = templates.find("as_heavy_mech_AA_missile");
	const world::ObjectTemplate* empMine = templates.find("Unl_Mine_EMP_Projectile");
	CHECK(walker && walker->geometry() == "walker_missile");
	CHECK(silo && silo->geometry() == "msilo_missile" && silo->children().size() >= 2);
	if (silo && silo->children().size() >= 2) {
		const auto& right = silo->children()[0];
		const auto& left = silo->children()[1];
		const world::ObjectTemplate* rightPart = templates.find(right.name);
		const world::ObjectTemplate* leftPart = templates.find(left.name);
		CHECK(right.name == "mSilo_missile_wing_R" && rightPart != nullptr);
		CHECK(left.name == "mSilo_missile_wing_L" && leftPart != nullptr);
		CHECK(std::fabs(right.position.x - 0.0457f) < 1e-5f && std::fabs(right.position.z + 1.1842f) < 1e-5f);
		CHECK(std::fabs(left.position.x + 0.0525f) < 1e-5f && std::fabs(left.position.z + 1.1816f) < 1e-5f);
		CHECK(rightPart && rightPart->settings().count("geometryPart")
			&& rightPart->settings().find("geometryPart")->second == "1");
		CHECK(leftPart && leftPart->settings().count("geometryPart")
			&& leftPart->settings().find("geometryPart")->second == "2");
	}
	CHECK(aa && aa->geometry() == "eu_aa_missile");
	CHECK(stationBullet && stationBullet->geometry().empty());
	CHECK(stationBullet && stationBullet->settings().count("tracerTemplate")
		&& stationBullet->settings().find("tracerTemplate")->second == "p_tracer2_eu");
	// Effective template state includes each .tweak: walker stays Mesh while
	// silo/AA and gun rounds resolve to Point despite their .con declarations.
	CHECK(walker && walker->settings().count("physicsType") && walker->settings().find("physicsType")->second == "3");
	CHECK(silo && silo->settings().count("physicsType") && silo->settings().find("physicsType")->second == "Point");
	CHECK(aa && aa->settings().count("physicsType") && aa->settings().find("physicsType")->second == "Point");
	CHECK(stationBullet && stationBullet->settings().count("physicsType")
		&& stationBullet->settings().find("physicsType")->second == "Point");
	// These are actual gunner and stationary-gun projectile links in the retail
	// templates. Exercise each live tracer's loaded geometry, dimensions and
	// expiry, including the US walker minigun bullets that have no body mesh.
	const auto checkActualTracer = [&](const char* projectileName, const char* expectedTracer) {
		const world::ObjectTemplate* t = templates.find(projectileName);
		CHECK(t != nullptr);
		if (!t) return;
		game::ProjectileSettings tracerSettings = game::ProjectileSettings::fromTemplate(*t);
		CHECK(tracerSettings.tracerTemplate == expectedTracer);
		CHECK(tracerSettings.tracerInterval > 0 && tracerSettings.tracerScaler > 0
			&& tracerSettings.tracerSizeModifier > 0);
		tracerSettings.tracerGeometry = game::tracerGeometryFor(templates, tracerSettings);
		CHECK(!tracerSettings.tracerGeometry.empty());
		game::FireArm cadence(game::FireArmSettings {});
		std::vector<game::Projectile> shots;
		for (int i = 0; i <= tracerSettings.tracerInterval; ++i) {
			game::Projectile round;
			round.settings = &tracerSettings;
			round.tracer = cadence.takeTracer(tracerSettings.tracerInterval);
			round.position = {0, 0, 10};
			round.velocity = {0, 0, 50};
			round.origin = {0, 0, 0};
			round.tracerStart = round.origin;
			shots.push_back(round);
		}
		CHECK(shots.size() == static_cast<size_t>(tracerSettings.tracerInterval + 1));
		CHECK(shots.front().tracer && shots[1].tracer == (tracerSettings.tracerInterval == 1) && shots.back().tracer);
		auto placedRound = game::placedTracerLooks(shots);
		CHECK(placedRound.size() == 2);
		CHECK(placedRound.size() == 2 && placedRound[0].geometry == tracerSettings.tracerGeometry);
		CHECK(placedRound.size() == 2 && std::fabs(placedRound[0].look.axes.rows[2].z
			- std::min(tracerSettings.tracerScaler * tracerSettings.tracerSizeModifier, 10.0f)) < 1e-4f);
		shots.front().timeLeft = 1 / 30.0f;
		game::moveProjectile(shots.front(), 1 / 30.0f);
		CHECK(!shots.front().alive && game::placedTracerLooks(shots).size() == 1);
	};
	const auto checkFirearmLink = [&](const char* firearmName, const char* projectileName) {
		const world::ObjectTemplate* firearm = templates.find(firearmName);
		CHECK(firearm && firearm->settings().count("projectileTemplate")
			&& firearm->settings().find("projectileTemplate")->second == projectileName);
	};
	checkFirearmLink("as_heavy_mech_AAcannon_firearm", "as_heavy_mech_AAcannon_Projectile");
	checkFirearmLink("US_heavy_mech_AAcannon_barrel", "us_heavy_mech_AAcannon_Projectile");
	checkFirearmLink("us_heavy_mech_minigun_firearm", "us_heavy_mech_minigun_firearm_Projectile");
	checkActualTracer("as_heavy_mech_AAcannon_Projectile", "p_tracer2_as");
	checkActualTracer("us_heavy_mech_AAcannon_Projectile", "p_tracer2_eu");
	checkActualTracer("us_heavy_mech_minigun_firearm_Projectile", "p_tracer2_eu");
	checkActualTracer("eu_SentryGun_FireArm_Projectile", "p_tracer2_eu");
	CHECK(asMechAA && asMechAA->geometry().empty());
	CHECK(empMine && empMine->geometry() == "Unl_Mine_EMP");
	CHECK(empMine && empMine->settings().count("physicsType")
		&& empMine->settings().find("physicsType")->second == "Mesh");
	CHECK(empMine && empMine->settings().count("armingDelay")
		&& empMine->settings().find("armingDelay")->second == "3");
	if (empMine) {
		game::ProjectileSettings mineSettings = game::ProjectileSettings::fromTemplate(*empMine);
		CHECK(mineSettings.timeToLive.a >= 9999);
		game::Projectile mine;
		mine.settings = &mineSettings;
		mine.timeLeft = mineSettings.timeToLive.a;
		for (int i = 0; i < 90; ++i) {
			game::moveProjectile(mine, 1 / 30.0f);
			mine.age += 1 / 30.0f;
		}
		const auto models = game::projectileRenderStates(templates, {mine});
		CHECK(mine.alive && mine.age >= 2.99f && models.size() == 1);
		CHECK(models.size() == 1 && models[0].objectTemplate == empMine);
	}
}

TEST(Weapons_RemasterIncrementalWeaponTemplates)
{
	REMASTER_ONLY();
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	io::FileManager files;
	files.setRootPath(gameDir);
	files.addSearchPath("mods/Project_Remaster_v17_Final");
	files.addSearchPath("mods/bf2142");
	CHECK(files.mountArchive("Objects/Weapons_server.zip", "Objects\\Weapons"));
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	Console console(&files);
	world::registerWorldConsoleMethods(console, templates, objects);
	registerArchiveTemplateCommands(console, templates, files,
		{"Objects/Weapons/Handheld/EU_Jackhammer", "Objects/Weapons/Handheld/EU_Gauss_Rifle"});
	world::registerUntypedTemplateProperties(console, templates,
		{"ammo.magSize", "ammo.nrOfMags", "ammo.reloadAmount", "ammo.reloadTime", "ammo.changeMagAt",
			"ammo.firstShotExtraTime", "ammo.lastShotExtraTime", "ammo.magLinkWeapon",
			"animation.useShiftAnimation", "animation.shiftDelay", "fire.roundsPerMinute"});
	std::string out;
	CHECK(console.run("Objects/Weapons/Handheld/EU_Jackhammer/EU_Jackhammer.con", {}, out));
	CHECK(console.run("Objects/Weapons/Handheld/EU_Gauss_Rifle/EU_Gauss_Rifle_Alt.con", {}, out));
	for (const char* name : {"EU_Jackhammer", "EU_Gauss_Rifle_Alt"}) {
		const auto* t = templates.find(name);
		CHECK(t);
		if (!t) continue;
		const auto settings = game::FireArmSettings::fromTemplate(*t);
		const bool shotgun = std::string(name) == "EU_Jackhammer";
		CHECK(settings.reloadAmount == 1 && settings.magSize == (shotgun ? 6 : 4));
		CHECK(settings.useShiftAnimation && settings.shiftDelayTicks == (shotgun ? 10 : 22));
		CHECK(shotgun || settings.magLinkWeapon == "EU_Gauss_Rifle_Rocket");
		game::FireArm gun(settings);
		gun.setUseFireModes(false);
		for (int i = 0; i < 1000 && gun.roundsInMag() > 0; ++i) gun.tick(1 / 30.0f, true);
		CHECK(gun.roundsInMag() == 0);
		gun.tick(1 / 30.0f, false);
		CHECK(gun.startReload());
		int elapsed = 0;
		while (gun.reloading() && elapsed < 300) {
			gun.tick(1 / 30.0f, false);
			++elapsed;
		}
		CHECK(elapsed == (shotgun ? 184 : 140));
		CHECK(gun.roundsInMag() == settings.magSize && gun.magsLeft() == settings.nrOfMags - 1 - settings.magSize);
	}
}

TEST(Weapons_LiveProjectileRenderStatesIncludeTemplateTreeAndExpire)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "GenericProjectile");
	templates.registerType(2, "RotationalBundle");
	world::ObjectTemplate* rocket = templates.create("GenericProjectile", "msilo_missile");
	rocket->setGeometry("msilo_missile");
	world::ObjectTemplate* wing = templates.create("RotationalBundle", "mSilo_missile_wing_R");
	wing->settings()["geometryPart"] = "1";
	rocket->children().push_back({"mSilo_missile_wing_R", {0.0457f, -0.0018f, -1.1842f}, {}});
	game::ProjectileSettings settings;
	settings.name = rocket->name();
	game::Projectile live;
	live.settings = &settings;
	live.position = {10, 20, 30};
	live.velocity = {0, 0, 80};
	live.serial = 4;
	game::Projectile expired = live;
	expired.timeLeft = 1 / 30.0f;
	expired.serial = 5;
	game::moveProjectile(expired, 1 / 30.0f);
	CHECK(!expired.alive);
	game::Projectile remote = live;
	remote.visual = true;
	remote.ghostObject = 17;
	remote.serial = 6;
	remote.position = {40, 50, 60};
	std::vector<game::Projectile> rounds {live, remote, expired};
	const auto models = game::projectileRenderStates(templates, rounds);
	CHECK(models.size() == 2);
	CHECK(models[0].objectTemplate == rocket && models[0].objectTemplate->geometry() == "msilo_missile");
	CHECK(models[0].objectTemplate->children().size() == 1);
	CHECK(models[0].objectTemplate->children()[0].name == "mSilo_missile_wing_R");
	CHECK(models[0].objectTemplate->children()[0].position.z == -1.1842f);
	CHECK(models[0].position.x == 10 && models[0].position.y == 20 && models[0].position.z == 30);
	CHECK(models[0].rotation.rows[2].z > 0.99f);
	CHECK(models[1].position.x == 40 && models[1].rotation.rows[2].z > 0.99f); // remote ghost uses the same render input
	game::Projectile stuck = live;
	stuck.velocity = {};
	stuck.stuck = true;
	stuck.stuckNormal = {1, 0, 0};
	const auto stuckModels = game::projectileRenderStates(templates, {stuck});
	CHECK(stuckModels.size() == 1 && stuckModels[0].rotation.rows[1].x > 0.99f);
	// A projectile with no shipped body geometry still has its tracer/effects,
	// but must not create an empty model submission.
	world::ObjectTemplate* invisible = templates.create("GenericProjectile", "bullet");
	game::ProjectileSettings bulletSettings;
	bulletSettings.name = invisible->name();
	game::Projectile bullet = live;
	bullet.settings = &bulletSettings;
	rounds = {live, remote, bullet};
	CHECK(game::projectileRenderStates(templates, rounds).size() == 2);
}

// The camera's recoil (0x00610180, 0x006101c0): one sine over 1 / speed
// seconds, size x 0.6 degrees at its peak.
TEST(Weapons_CameraRecoil)
{
	game::CameraRecoil recoil;
	CHECK(recoil.update(1 / 30.0f) == 0);
	recoil.start(7.5f, 2); // eu_tank's main gun: cameraRecoilSpeed 12, size 2 (here 7.5: a quarter at 1/30 s)
	const float first = recoil.update(1 / 30.0f); // phase 0.25
	CHECK(std::fabs(first - 1.2f) < 1e-4f);
	const float second = recoil.update(1 / 30.0f); // 0.5
	CHECK(std::fabs(second) < 1e-4f);
	CHECK(std::fabs(recoil.update(1 / 30.0f) + 1.2f) < 1e-4f); // 0.75
	recoil.update(1 / 30.0f);                                    // 1: still on
	CHECK(recoil.on);
	recoil.update(1 / 30.0f); // past 1: done
	CHECK(!recoil.on && recoil.update(1 / 30.0f) == 0);
}

// WeaponBasedRecoilComp's own slide (0x005ddfc0 / 0x005ddd80): eu_tank's
// main gun (recoilSpeed 12, recoilSpeedGB 0.45, recoilSize 2): the kick
// lasts round(pi / 12 x 15) = 4 ticks out to 2 x 0.025 = 5 cm back, then
// the return over round(1.57 / 0.45 x 30) = 105 ticks, linear.
TEST(Weapons_GunRecoil)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "GenericFireArm");
	world::ObjectTemplate* gun = templates.create("GenericFireArm", "tank_gun");
	gun->settings()["recoil.recoilSpeed"] = "12";
	gun->settings()["recoil.recoilSpeedGB"] = "0.45";
	gun->settings()["recoil.recoilSize"] = "2";
	gun->settings()["recoil.recoilForce"] = "125";
	CHECK(!game::GunRecoil::fromTemplate(*gun).any()); // without the component nothing
	gun->components().push_back("WeaponBasedRecoilComp");
	game::GunRecoil recoil = game::GunRecoil::fromTemplate(*gun);
	CHECK(recoil.any() && recoil.force == 125);
	CHECK(recoil.slide(100) == 0);
	recoil.fired(100);
	CHECK(recoil.kickEnd == 104 && recoil.returnEnd == 209);
	CHECK(std::fabs(recoil.slide(100) - 0.05f * std::sin((3.14f / 12 * 0.5f + 4 / 30.0f) * 12)) < 1e-5f); // ~0
	CHECK(recoil.slide(100) < 0.005f);
	CHECK(std::fabs(recoil.slide(104) - 0.05f) < 1e-4f); // all the way back
	const float half = recoil.slide(104 + 52);           // half the return gone
	CHECK(std::fabs(half - 0.05f * (53 / 30.0f) / (1.57f / 0.45f)) < 1e-4f);
	CHECK(recoil.slide(209) == 0 && recoil.slide(400) == 0);
}

// The handheld pulse meter's scan (Unl_Pulse_Meter: PulseMeterAmmoComp,
// 0x005d9cf0 starts it with a round, 0x005d99e0 runs it at
// pulse-meter-scan-step, 1, times the tick's seconds and clears it at 1),
// which the weapon HUD's HudScanProgress shows. The firearm's update
// (0x005c58a0) runs the ammo component's update twice a tick (0x005c5d87
// before the fire component's update, 0x005c6018 after it), so the scan is
// through in half a second: the round's own tick counts once, then two a
// tick. The heat cools once a tick (0x005c1fe0, from the tick count, not
// in the ammo component): the round's heatAddWhenFire 20 over 1 makes
// overheatPenalty 6, which at coolDownPerSec 1 lets the next round go 5 s
// later.
TEST(Weapons_PulseMeterScan)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "GenericFireArm");
	world::ObjectTemplate* t = templates.create("GenericFireArm", "unl_pulse_meter");
	t->components().push_back("SingleFireComp");
	t->components().push_back("PulseMeterAmmoComp");
	t->settings()["fire.addFireRate"] = "0";
	t->settings()["ammo.nrOfMags"] = "-1";
	t->settings()["ammo.magSize"] = "-1";
	t->settings()["ammo.reloadTime"] = "0";
	t->settings()["ammo.autoReload"] = "1";
	t->settings()["ammo.reloadWithoutPlayer"] = "1";
	t->settings()["heatAddWhenFire"] = "20";
	t->settings()["coolDownPerSec"] = "1";
	t->settings()["overheatPenalty"] = "6";
	const game::FireArmSettings s = game::FireArmSettings::fromTemplate(*t);
	CHECK(s.pulseScan);
	game::FireArm meter(s);
	CHECK(!meter.scanning() && meter.scan() == 0);
	CHECK(meter.tick(1 / 30.0f, true));
	CHECK(meter.scanning() && std::fabs(meter.scan() - 1 / 30.0f) < 1e-6f);
	CHECK(meter.overheated() && meter.heat() == 1); // (shown up to 1; held at 6)
	int ticks = 1; // since the round, its own tick counted
	for (; ticks < 8; ++ticks) {
		meter.tick(1 / 30.0f, false);
	}
	CHECK(meter.scanning() && std::fabs(meter.scan() - 0.5f) < 1e-3f);
	while (meter.scanning() && ticks < 60) {
		meter.tick(1 / 30.0f, false);
		++ticks;
	}
	CHECK(ticks == 16); // the 30th step on the 16th tick (the first of its two)
	CHECK(meter.scan() == 0);
	// The heat: 6 cools below 1 in 5 s, the trigger held throughout.
	while (!meter.tick(1 / 30.0f, true) && ticks < 400) {
		++ticks;
	}
	CHECK(ticks >= 150 && ticks <= 152);
	game::FireArmSettings plain = s;
	plain.pulseScan = false;
	game::FireArm gun(plain);
	CHECK(gun.tick(1 / 30.0f, true) && !gun.scanning());
}

// A ThrownFireComp's round (0x005e5a10 -> 0x005e4c80): decided on the
// press, it leaves fire.pullbackTime + fire.fireLaunchDelay later (the frag
// grenade's 1 + 0.39 s: 30 + 11 ticks), the magazine spent at launch.
TEST(Weapons_ThrownRoundsWaitForThePullBack)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "GenericFireArm");
	world::ObjectTemplate* frag = templates.create("GenericFireArm", "Unl_Grenade_Frag");
	frag->components().push_back("ThrownFireComp");
	frag->settings()["fire.pullBackTime"] = "1";
	frag->settings()["fire.fireLaunchDelay"] = "0.39";
	frag->settings()["ammo.magSize"] = "1";
	frag->settings()["ammo.nrOfMags"] = "2";
	const game::FireArmSettings settings = game::FireArmSettings::fromTemplate(*frag);
	CHECK(settings.thrown && settings.pullbackTicks == 30 && settings.launchDelayTicks == 11);
	game::FireArm grenade(settings);
	int tick = 0, left = -1;
	CHECK(!grenade.tick(1 / 30.0f, true));
	CHECK(grenade.throwing() && grenade.roundsInMag() == 1);
	CHECK(grenade.animationPulses() == 16 && grenade.fireSoundHeld());
	for (tick = 1; tick < 100; ++tick) {
		if (grenade.tick(1 / 30.0f, false)) {
			left = tick;
			break;
		}
		CHECK(grenade.animationPulses() == (tick == 30 ? 1u : 0u));
		CHECK(grenade.roundsInMag() == 1 && !grenade.fireSoundThisTick());
	}
	CHECK(left == 41 && !grenade.throwing() && grenade.roundsInMag() == 0);
	CHECK(grenade.animationPulses() == 0 && grenade.fireSoundThisTick() && !grenade.fireSoundHeld());
	// The default pull-back is 0.2 s (the setter 0x005e4c40's template default).
	world::ObjectTemplate* hub = templates.create("GenericFireArm", "Unl_Hub_Ammo");
	hub->components().push_back("ThrownFireComp");
	CHECK(game::FireArmSettings::fromTemplate(*hub).pullbackTicks == 6);
	world::ObjectTemplate* rifle = templates.create("GenericFireArm", "eu_ar_rifle");
	rifle->settings()["fire.fireLaunchDelay"] = "0.39";
	game::FireArm gun(game::FireArmSettings::fromTemplate(*rifle));
	CHECK(gun.tick(1 / 30.0f, true));
}

// The detonation component's defaults (0x005e9df0): maxDepthForExplosion
// 2, useCollisionNormal on.
TEST(Weapons_DetonationDepthAndNormal)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "GenericProjectile");
	world::ObjectTemplate* shell = templates.create("GenericProjectile", "shell");
	game::ProjectileSettings s = game::ProjectileSettings::fromTemplate(*shell);
	CHECK(s.maxDepthForExplosion == 2 && s.useCollisionNormal);
	shell->settings()["detonation.maxDepthForExplosion"] = "0.5";
	shell->settings()["detonation.useCollisionNormal"] = "0";
	s = game::ProjectileSettings::fromTemplate(*shell);
	CHECK(s.maxDepthForExplosion == 0.5f && !s.useCollisionNormal);
}

// A GenericFireArm without ObjectTemplate.velocity fires at 600 m/s (its
// template's constructor, 0x005c2800: +0x2f0 = 600): the shipped SMGs and
// handguns set none.
TEST(Weapons_FireArmVelocityDefault)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "GenericFireArm");
	world::ObjectTemplate* smg = templates.create("GenericFireArm", "smg");
	smg->settings()["projectileTemplate"] = "smg_round";
	CHECK(game::FireArmSettings::fromTemplate(*smg).velocity == 600);
	smg->settings()["velocity"] = "0"; // ParachuteLauncher's
	CHECK(game::FireArmSettings::fromTemplate(*smg).velocity == 0);
	smg->settings()["velocity"] = "900";
	CHECK(game::FireArmSettings::fromTemplate(*smg).velocity == 900);
}

// The soldier deviation's firing build-up off the trigger (0x005de980):
// it decays by `decay` and stops at 0 on the side it builds from. A machine
// gun's (setFireDev -1 -0.09 -0.009) steadies with firing, then comes back
// up to 0 and no further, however long it rests (it used to grow without
// bound: 0.27 a second, tens of degrees after a minute).
TEST(Weapons_SoldierDeviationSteadiesBackToZero)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "GenericFireArm");
	world::ObjectTemplate* mg = templates.create("GenericFireArm", "mg");
	mg->components().push_back("SoldierDeviationComp");
	mg->settings()["deviation.setFireDev"] = "-1 -0.09 -0.009";
	mg->settings()["deviation.minDev"] = "1.15";
	mg->settings()["deviation.devModStand"] = "2";
	game::SoldierDeviation d = game::SoldierDeviation::fromTemplate(*mg);
	for (int i = 0; i < 20; ++i) {
		d.fire.fired();
		d.update(0, 0, 0, 0, false, true, 0, false);
	}
	CHECK(std::fabs(d.fire.value + 1) < 1e-5f); // held at max -1
	CHECK(std::fabs(d.deviation() - 0.15f * 2) < 1e-4f);
	d.update(0, 0, 0, 0, false, false, 0, false);
	CHECK(std::fabs(d.fire.value + 0.991f) < 1e-5f);
	for (int i = 0; i < 30 * 120; ++i) {
		d.update(0, 0, 0, 0, false, false, 0, false);
	}
	CHECK(d.fire.value == 0);
	CHECK(std::fabs(d.deviation() - 1.15f * 2) < 1e-4f);
	// A rifle's (positive perShot) stops at 0 from above, as before.
	mg->settings()["deviation.setFireDev"] = "2.0 0.24 0.09";
	d = game::SoldierDeviation::fromTemplate(*mg);
	d.fire.fired();
	for (int i = 0; i < 10; ++i) {
		d.update(0, 0, 0, 0, false, false, 0, false);
	}
	CHECK(d.fire.value == 0);
}

// The underarm (soft) throw (ThrownFireComp with fire.altFireInput,
// 0x005e4d80 / 0x005e4eb0 / 0x005e5720): the alternate press starts the
// throw, the timer waits while it is held, the power is min(1, ticks held
// / 30). Pull-back time elapses during the hold; launch delay starts once
// the pull-back is through and the button released.
TEST(Weapons_SoftThrowScalesThePower)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "GenericFireArm");
	world::ObjectTemplate* frag = templates.create("GenericFireArm", "Unl_Grenade_Frag");
	frag->components().push_back("ThrownFireComp");
	frag->settings()["fire.pullBackTime"] = "0.2";
	frag->settings()["fire.altFireInput"] = "PIAltFire";
	frag->settings()["ammo.magSize"] = "1";
	frag->settings()["ammo.nrOfMags"] = "5";
	frag->settings()["ammo.reloadTime"] = "0";
	const game::FireArmSettings settings = game::FireArmSettings::fromTemplate(*frag);
	CHECK(settings.softThrow && settings.pullbackTicks == 6);
	const auto throwFor = [&](game::FireArm& g, int held) {
		CHECK(!g.tick(1 / 30.0f, false, true)); // the press
		for (int i = 1; i < held; ++i) {
			CHECK(!g.tick(1 / 30.0f, false, true));
		}
		int ticks = 0;
		while (!g.tick(1 / 30.0f, false, false) && ticks < 100) {
			++ticks;
		}
		return ticks;
	};
	game::FireArm a(settings);
	const int after = throwFor(a, 16);
	CHECK(after == 0);                         // pull-back already elapsed during the hold
	CHECK(std::fabs(a.throwPower() - 0.5f) < 1e-4f); // 15 ticks held after the press
	game::FireArm b(settings);
	throwFor(b, 60);
	CHECK(b.throwPower() == 1);
	game::FireArm c(settings);
	CHECK(!c.tick(1 / 30.0f, true));
	int ticks = 0;
	while (!c.tick(1 / 30.0f, false) && ticks < 100) {
		++ticks;
	}
	CHECK(c.throwPower() == 1 && ticks == 5);
	auto delayed = settings;
	delayed.launchDelayTicks = 12;
	game::FireArm e(delayed);
	CHECK(throwFor(e, 16) == 12); // only the launch delay remains after a long hold
	// No altFireInput: the alternate does nothing.
	frag->settings().erase("fire.altFireInput");
	game::FireArm d(game::FireArmSettings::fromTemplate(*frag));
	CHECK(!d.tick(1 / 30.0f, false, true) && !d.throwing());
}

TEST(Weapons_ChargedShotStartsBeforeItLaunches)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "GenericFireArm");
	auto* t = templates.create("GenericFireArm", "charged");
	t->components().push_back("SingleFireComp");
	t->settings()["fire.fireLaunchDelay"] = "2.5";
	t->settings()["fire.addFireRate.list"] = "0";
	t->settings()["ammo.magSize"] = "1";
	const auto settings = game::FireArmSettings::fromTemplate(*t);
	game::FireArm arm(settings);
	CHECK(!arm.tick(1 / 30.0f, true));
	CHECK(arm.animationPulses() == 1 && arm.fireSoundThisTick());
	CHECK(arm.roundsInMag() == 1 && !arm.reloading() && arm.zoomBusy());
	CHECK(!arm.startReload());
	for (int i = 1; i < 75; ++i) {
		CHECK(!arm.tick(1 / 30.0f, false));
		CHECK(!arm.fireSoundThisTick() && arm.animationPulses() == 0 && arm.roundsInMag() == 1);
	}
	CHECK(arm.tick(1 / 30.0f, false));
	CHECK(arm.roundsInMag() == 0 && !arm.reloading());
	CHECK(!arm.fireSoundThisTick() && arm.animationPulses() == 0);
	CHECK(arm.startReload());
	// A rejected press during deployment must not start a charge or sound.
	auto deploying = settings;
	deploying.delayToUseTicks = 18;
	game::FireArm busy(deploying);
	busy.enable(true);
	CHECK(!busy.tick(1 / 30.0f, true) && !busy.fireSoundThisTick());
	for (int i = 0; i < 18; ++i) {
		busy.tick(1 / 30.0f, false);
	}
	CHECK(!busy.tick(1 / 30.0f, true) && busy.fireSoundThisTick());
	busy.enable(true); // deselect/reselect drops the pending launch
	for (int i = 0; i < 80; ++i) {
		CHECK(!busy.tick(1 / 30.0f, false) && !busy.fireSoundThisTick());
	}
}

// DefaultPenetrateComp (0x005eaca0, called from the round's 0x005b54e0):
// the material default damageLoss -1 stops everything; a solid needs
// allowSolidPenetration unless the material has overrideNeverPenetrate
// (the Titans' shields, 4112 / 4118); one-sided materials cost
// minDamageLoss, others thickness x damageLoss within min and max, or max
// without a way out; the round goes on with at least a tenth of its
// template damage.
TEST(Weapons_PenetrationRules)
{
	game::ProjectileSettings bullet;
	bullet.penetrator = true;
	bullet.damage = 40;
	game::ProjectileSettings rocket = bullet;
	rocket.allowSolidPenetration = false;
	rocket.allowLiquidPenetration = false;
	rocket.damage = 110000;
	game::ProjectileSettings none = bullet;
	none.penetrator = false;

	physics::Material concrete; // the defaults (0x0060a9b0)
	CHECK(concrete.damageLoss == -1 && concrete.maxDamageLoss == 100000);
	CHECK(game::penetration(bullet, concrete, true) == game::Penetration::No);

	physics::Material glass; // Penetrable_Glass_common
	glass.damageLoss = 0;
	glass.minDamageLoss = 10;
	glass.isOneSided = true;
	CHECK(game::penetration(bullet, glass, true) == game::Penetration::Loss);
	CHECK(game::penetration(rocket, glass, true) == game::Penetration::No);
	CHECK(game::penetration(none, glass, true) == game::Penetration::No);
	CHECK(game::penetration(bullet, glass, false) == game::Penetration::No); // the terrain
	CHECK(game::penetrationLoss(glass, false, 0) == 10);
	CHECK(game::penetrationLeft(bullet, 40 - 10) && !game::penetrationLeft(bullet, 3.9f));

	physics::Material shield; // veh_titan_penetrate_shield_red
	shield.damageLoss = 1000;
	shield.minDamageLoss = 1000;
	shield.penetrationDeviation = 0;
	shield.overrideNeverPenetrate = true;
	CHECK(game::penetration(rocket, shield, true) == game::Penetration::Loss);
	const float loss = game::penetrationLoss(shield, true, 1.64f);
	CHECK(std::fabs(loss - 1640) < 0.5f);
	CHECK(game::penetrationLeft(rocket, 110000 - loss));
	CHECK(!game::penetrationLeft(bullet, 40 - loss));
	CHECK(game::penetrationLoss(shield, false, 0) == 100000);

	physics::Material water; // Water_deep
	water.damageLoss = 25;
	water.hasWaterPhysics = true;
	CHECK(game::penetration(bullet, water, false) == game::Penetration::Free);
	CHECK(game::penetration(rocket, water, false) == game::Penetration::No);
}

// delayToUse (template +0x2b8, round(x 30) ticks at +0x2bc): after the
// draw (0x005c47d0) the busy test (0x005c14f0) holds that many ticks; the
// magazine swaps at changeMagAt (0.7) of the reload (0x005f4830), the
// weapon busy to its end; autoReload + instantReloadOnEnable fill an
// empty magazine at the draw (0x005f4bb0); toggleWhenNoAmmo makes an
// empty weapon without magazines unselectable (0x005f39c0).
TEST(Weapons_DrawDelayMagazineSwapAndToggle)
{
	game::FireArmSettings smg;
	smg.roundsPerMinute = 1800;
	smg.magSize = 2;
	smg.nrOfMags = 3;
	smg.reloadTime = 2;
	smg.delayToUseTicks = 35; // eu_smg's 1.166 s
	smg.autoReload = true;
	game::FireArm a(smg);
	a.enable(true);
	CHECK(a.readying());
	int ticks = 0;
	while (!a.tick(1 / 30.0f, true) && ticks < 100) {
		++ticks;
	}
	CHECK(ticks == 35);
	// Empty it: the reload starts by itself, the swap at 1.4 s, the end at 2 s.
	while (a.roundsInMag() > 0) {
		a.tick(1 / 30.0f, true);
	}
	CHECK(a.reloading());
	int swapAt = -1, readyAt = -1;
	for (int t = 1; t <= 90 && readyAt < 0; ++t) {
		a.tick(1 / 30.0f, false);
		if (swapAt < 0 && a.roundsInMag() == 2) {
			swapAt = t;
		}
		if (!a.reloading()) {
			readyAt = t;
		}
	}
	CHECK(swapAt >= 41 && swapAt <= 43);
	CHECK(readyAt >= 59 && readyAt <= 61);
	CHECK(a.magsLeft() == 1);

	game::FireArmSettings c4;
	c4.magSize = 1;
	c4.nrOfMags = 2;
	c4.reloadTime = 1;
	c4.autoReload = true;
	c4.instantReloadOnEnable = true;
	c4.toggleWhenNoAmmo = true;
	game::FireArm b(c4);
	b.enable(true);
	CHECK(b.tick(1 / 30.0f, true) && b.roundsInMag() == 0);
	b.dropReload();       // put away before its reload
	b.enable(true);       // drawn again: filled at once
	CHECK(b.roundsInMag() == 1 && b.magsLeft() == 0 && b.selectable());
	CHECK(b.tick(1 / 30.0f, false) == false);
	for (int t = 0; t < 5 && !b.tick(1 / 30.0f, t % 2 == 0); ++t) {
	}
	CHECK(b.roundsInMag() == 0 && !b.selectable()); // the last one gone
}

// fire.fireStartDelay (0x005d4d80 / 0x005f18b0 / 0x005f1630): a press
// waits round(30 x delay) ticks before its first round, the rounds after
// it in the same hold come at the fire rate; a release during the wait
// drops it; a MultiFireComp has none.
TEST(Weapons_FireStartDelay)
{
	world::ObjectTemplateManager templates;
	world::ObjectTemplate* cannon = templates.create("GenericFireArm", "EU_AAcannon_Firearm_Barrel");
	cannon->settings()["fire.fireStartDelay"] = "CRD_NONE/0.6/0/0";
	cannon->settings()["ammo.magSize"] = "-1";
	cannon->components().push_back("SingleFireComp");
	game::FireArmSettings settings = game::FireArmSettings::fromTemplate(*cannon);
	CHECK(settings.fireStartDelay.a == 0.6f && !settings.multiFire);
	{
		game::FireArm arm(settings);
		int first = -1, shots = 0;
		for (int tick = 0; tick < 30; ++tick) {
			if (arm.tick(1 / 30.0f, true)) {
				++shots;
				if (first < 0) {
					first = tick;
				}
			}
		}
		std::printf("  first round at tick %d, %d in a second\n", first, shots);
		CHECK(first == 18);          // 0.6 s
		CHECK(shots == 1 + (29 - 18) / 3); // then every 3 ticks (600 a minute)
	}
	{
		game::FireArm arm(settings);
		int shots = 0;
		for (int tick = 0; tick < 10; ++tick) {
			shots += arm.tick(1 / 30.0f, true) ? 1 : 0;
		}
		shots += arm.tick(1 / 30.0f, false) ? 1 : 0; // let go: dropped
		for (int tick = 0; tick < 10; ++tick) {
			shots += arm.tick(1 / 30.0f, true) ? 1 : 0; // a new press waits again
		}
		CHECK(shots == 0);
	}
	cannon->components().push_back("MultiFireComp");
	game::FireArm multi(game::FireArmSettings::fromTemplate(*cannon));
	CHECK(multi.tick(1 / 30.0f, true));
}

// fire.maximumVehicleTiltForFire (0x005f1780): the pod launchers' 30
// degrees; 0 lets anything through.
TEST(Weapons_MaximumVehicleTiltForFire)
{
	const physics::Mat3 level;
	const physics::Mat3 rolled20 = physics::Mat3::fromYawPitchRoll({0, 0, 20});
	const physics::Mat3 pitched40 = physics::Mat3::fromYawPitchRoll({90, 40, 0});
	CHECK(game::tiltAllowsFire(level, 30));
	CHECK(game::tiltAllowsFire(rolled20, 30));
	CHECK(!game::tiltAllowsFire(pitched40, 30));
	CHECK(game::tiltAllowsFire(pitched40, 70));
	CHECK(game::tiltAllowsFire(physics::Mat3::fromYawPitchRoll({0, 0, 180}), 0));
}

// The sticky, radar and dud settings (StickyCollisionComp 0x005e8820 /
// 0x005e8030, the Ability template 0x00631790, GenericProjectile +0x33c /
// +0x340) and the thrown weapon's settings (ThrownFireComp +0xa4).
TEST(Weapons_StickyRadarAndDudSettings)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "GenericProjectile");
	templates.registerType(2, "GenericFireArm");
	world::ObjectTemplate* mine = templates.create("GenericProjectile", "mine");
	mine->components().push_back("StickyCollisionComp");
	mine->settings()["collision.maxStickAngle"] = "45";
	mine->settings()["collision.stickToVehicles"] = "0";
	const auto m = game::ProjectileSettings::fromTemplate(*mine);
	CHECK(m.sticky && std::fabs(m.maxStickCos - 0.70711f) < 1e-4f && !m.stickToVehicles && m.stickToTerrain
		&& m.stickToStaticObjects);
	world::ObjectTemplate* c4 = templates.create("GenericProjectile", "c4");
	c4->components().push_back("StickyCollisionComp");
	const auto c = game::ProjectileSettings::fromTemplate(*c4);
	CHECK(c.sticky && c.maxStickCos == -1.0f && c.stickToVehicles); // the constructor's -1: any face
	CHECK(!game::ProjectileSettings::fromTemplate(*templates.create("GenericProjectile", "frag")).sticky);
	// unl_sonar_Projectile: radius 100, an expanding ring, vehicles only.
	world::ObjectTemplate* sonar = templates.create("GenericProjectile", "sonar");
	sonar->settings()["ability.radarRadius"] = "100";
	sonar->settings()["ability.radialRadar"] = "0";
	sonar->settings()["ability.showPlayers"] = "0";
	const auto s = game::ProjectileSettings::fromTemplate(*sonar);
	CHECK(s.radarRadius == 100 && !s.radialRadar && !s.radarShowPlayers && s.radarShowVehicles);
	// eu_rifle_missile: a dud for its first half second.
	world::ObjectTemplate* rocket = templates.create("GenericProjectile", "rocket");
	rocket->settings()["detonateDelay"] = "0.5";
	rocket->settings()["dudMaterial"] = "30";
	const auto r = game::ProjectileSettings::fromTemplate(*rocket);
	CHECK(r.detonateDelay == 0.5f && r.dudMaterial == 30);
	// The frag grenade's firearm: shown 0.05 s (2 ticks) after the reload starts.
	world::ObjectTemplate* frag = templates.create("GenericFireArm", "fragArm");
	frag->components().push_back("ThrownFireComp");
	frag->settings()["fire.showWeaponAfterReloadDelay"] = "0.05";
	frag->settings()["ammo.magLinkWeapon"] = "eu_ar_Rocket";
	frag->settings()["ammo.allowReloadWithFullMag"] = "1";
	const auto f = game::FireArmSettings::fromTemplate(*frag);
	CHECK(f.thrown && f.showAfterReloadTicks == 2 && f.magLinkWeapon == "eu_ar_Rocket" && f.allowReloadWithFullMag);
}

// A thrown weapon is put away at the launch (0x005e5720) and shown again
// showAfterReloadTicks after its reload starts (0x005e49d0, 0x005e5610).
TEST(Weapons_ThrownWeaponHiddenUntilShown)
{
	game::FireArmSettings settings;
	settings.thrown = true;
	settings.magSize = 1;
	settings.nrOfMags = 2;
	settings.reloadTime = 1;
	settings.autoReload = true;
	settings.showAfterReloadTicks = 6; // 0.2 s
	game::FireArm arm(settings);
	CHECK(!arm.hidden());
	CHECK(arm.tick(1 / 30.0f, true) && arm.hidden());
	int ticks = 0;
	while (arm.hidden() && ticks < 100) {
		arm.tick(1 / 30.0f, false);
		++ticks;
	}
	std::fprintf(stderr, "  shown after %d ticks, reloading %d\n", ticks, arm.reloading());
	// The reload starts once the gun is ready again (3 ticks at 600 a
	// minute); shown 6 ticks on.
	CHECK(!arm.hidden() && ticks >= 6 && ticks <= 9 && arm.reloading());
	// The last one thrown with nothing to reload: it stays away.
	game::FireArmSettings last = settings;
	last.nrOfMags = 1;
	game::FireArm lastArm(last);
	CHECK(lastArm.tick(1 / 30.0f, true));
	for (int i = 0; i < 60; ++i) {
		lastArm.tick(1 / 30.0f, false);
	}
	CHECK(lastArm.hidden());
	lastArm.enable(true); // drawn again
	CHECK(!lastArm.hidden());
}

// allowReloadWithFullMag (0x005f4140) and the magazine link's copy
// (0x005c3c40 / 0x005c4900).
TEST(Weapons_FullMagReloadAndMagazineLink)
{
	game::FireArmSettings settings;
	settings.magSize = 1;
	settings.nrOfMags = -1;
	settings.reloadTime = 120;
	game::FireArm silo(settings);
	CHECK(!silo.startReload());
	settings.allowReloadWithFullMag = true;
	game::FireArm silo2(settings);
	CHECK(silo2.startReload() && silo2.reloading());
	game::FireArmSettings gun;
	gun.magSize = 4;
	gun.nrOfMags = 3;
	game::FireArm shotgun(gun), rocket(gun);
	CHECK(shotgun.tick(1 / 30.0f, true) && shotgun.roundsInMag() == 3);
	rocket.shareMagazine(shotgun, false);
	CHECK(rocket.roundsInMag() == 3 && rocket.magsLeft() == 2);
	CHECK(shotgun.startReload());
	for (int i = 0; i < 90; ++i) {
		shotgun.tick(1 / 30.0f, false);
	}
	CHECK(shotgun.magsLeft() == 1 && shotgun.roundsInMag() == 4);
	rocket.shareMagazine(shotgun, true);
	CHECK(rocket.magsLeft() == 1 && rocket.roundsInMag() == 4);
}

// The radius trigger's shape (0x005e8aa0): with triggerAngle 0 the point
// toward a vehicle's origin, at most triggerRadius out, inside its box, and
// one touching nothing only with radiusDetonateWithAirVehicles; with an
// angle the pyramid ahead, widened by half the box; then the speed.
TEST(Weapons_RadiusTriggerShape)
{
	game::ProjectileSettings mine;
	mine.triggerRadius = 1; // the EMP mine's
	mine.triggerMinSpeed = 0.01f;
	const physics::Mat3 facing; // along +z
	game::TriggerCandidate car;
	car.boxMin = {-1.4f, -0.8f, -2.2f};
	car.boxMax = {1.4f, 0.8f, 2.2f};
	car.velocity = {0, 0, 5};
	car.origin = {0, 0.5f, 2.5f}; // its nose 0.3 m from the mine: the 1 m point reaches into it
	CHECK(game::radiusTriggerShape(mine, {0, 0, 0}, facing, car));
	car.origin = {0, 0.5f, 3.5f}; // 1.3 m off: the point stops short of the box
	CHECK(!game::radiusTriggerShape(mine, {0, 0, 0}, facing, car));
	car.origin = {0, 0.5f, 2.5f};
	car.inAir = true;
	CHECK(!game::radiusTriggerShape(mine, {0, 0, 0}, facing, car));
	mine.radiusDetonateWithAirVehicles = true; // the shipped vehicle mines
	CHECK(game::radiusTriggerShape(mine, {0, 0, 0}, facing, car));
	car.velocity = {};
	CHECK(!game::radiusTriggerShape(mine, {0, 0, 0}, facing, car)); // standing still
	game::TriggerCandidate soldier; // soldiers skip the box form
	soldier.soldier = true;
	soldier.origin = {0, 0, 2.9f};
	soldier.velocity = {0, 0, -4};
	soldier.boxMin = {-0.4f, 0, -0.4f}; // Soldier_CollisionMesh (0x006e4880): 0.8 x 1.8 m
	soldier.boxMax = {0.4f, 1.8f, 0.4f};
	CHECK(game::radiusTriggerShape(mine, {0, 0, 0}, facing, soldier));
	// The claymore's 30 degrees: ahead within tan 30 x z, less half the box.
	mine.triggerAngle = 30;
	mine.triggerMinSpeed = 3.6f;
	soldier.origin = {1.9f, 0, 2.5f}; // 1.9 - 0.4 = 1.5 > 1.44
	CHECK(!game::radiusTriggerShape(mine, {0, 0, 0}, facing, soldier));
	soldier.origin = {1.7f, 0, 2.5f};
	CHECK(game::radiusTriggerShape(mine, {0, 0, 0}, facing, soldier));
	soldier.origin = {0, 0, -1}; // behind
	CHECK(!game::radiusTriggerShape(mine, {0, 0, 0}, facing, soldier));
	// The edge is in (0x005e8cea, 0x005e8d2d refuse only what is past it).
	for (const physics::Vec3& edge : {physics::Vec3 {0.4f, 0, 0}, physics::Vec3 {-0.4f, 0, 0}, physics::Vec3 {0, 0.9f, 0}, physics::Vec3 {0.4f, -0.9f, 0}}) {
		soldier.origin = edge;
		CHECK(game::radiusTriggerShape(mine, {0, 0, 0}, facing, soldier));
		soldier.origin = edge * 1.001f;
		CHECK(!game::radiusTriggerShape(mine, {0, 0, 0}, facing, soldier));
	}
	// Past 90 degrees the tangent's sign shuts it across, not up (0x005e8cc8, 0x005e8d0d).
	mine.triggerAngle = 120;
	soldier.origin = {0.5f, 0, 2};
	CHECK(!game::radiusTriggerShape(mine, {0, 0, 0}, facing, soldier));
	// 360 degrees (the static AA's flak): only a line ahead as wide as the box.
	mine.triggerAngle = 360;
	mine.triggerMinSpeed = 0.01f;
	car.velocity = {0, 0, 50};
	car.origin = {1.0f, 0, 2.5f};
	CHECK(game::radiusTriggerShape(mine, {0, 0, 0}, facing, car));
	car.origin = {1.6f, 0, 2.5f};
	CHECK(!game::radiusTriggerShape(mine, {0, 0, 0}, facing, car));
}

// A directional charge's cone on a soldier (0x005a6370): ahead, within
// tan(angle) x z of the axis across and up, less half his box.
TEST(Weapons_BlastCone)
{
	const auto reaches = [](float angle, const physics::Vec3& local) { return game::blastConeReaches(angle, local, 0.8f, 1.8f); };
	// 45 degrees, 2 m ahead: 2 m and half the box to each side, and up.
	CHECK(reaches(45, {2.39f, 0, 2}) && reaches(45, {-2.39f, 0, 2}) && !reaches(45, {2.41f, 0, 2}) && !reaches(45, {-2.41f, 0, 2}));
	CHECK(reaches(45, {0, 2.89f, 2}) && reaches(45, {0, -2.89f, 2}) && !reaches(45, {0, 2.91f, 2}) && !reaches(45, {0, -2.91f, 2}));
	// Level with the mine only his box counts, its edge too; behind it nothing does.
	CHECK(reaches(45, {0.4f, 0.9f, 0}) && !reaches(45, {0.41f, 0, 0}) && !reaches(45, {0, 0.91f, 0}));
	CHECK(!reaches(45, {0, 0, -0.01f}));
	// No angle: all round. Past 90 the tangent's sign shuts it across.
	CHECK(reaches(0, {5, 5, -5}) && reaches(-1, {5, 5, -5}));
	CHECK(!reaches(120, {0, 0, 2}) && reaches(120, {0, 0, 0.2f}));
}

// A stuck round's frame (0x005e83d0): up the face's normal, the x axis it
// had kept as near as the normal allows, z = x x up; the claymore's pyramid
// then tilts with the slope it lies on.
TEST(Weapons_StuckFrameFollowsTheFace)
{
	const auto near = [](const physics::Vec3& a, const physics::Vec3& b) {
		return std::fabs(a.x - b.x) < 1e-4f && std::fabs(a.y - b.y) < 1e-4f && std::fabs(a.z - b.z) < 1e-4f;
	};
	const physics::Mat3 flat = game::stuckFrame(physics::Mat3 {}, {0, 1, 0});
	CHECK(near(flat.rows[0], {1, 0, 0}) && near(flat.rows[1], {0, 1, 0}) && near(flat.rows[2], {0, 0, 1}));
	// A face rising 45 degrees ahead: up leans back, forward climbs, x stays.
	const float h = std::sqrt(0.5f);
	const physics::Mat3 slope = game::stuckFrame(physics::Mat3 {}, {0, 2 * h, -2 * h});
	CHECK(near(slope.rows[0], {1, 0, 0}));
	CHECK(near(slope.rows[1], {0, h, -h}));
	CHECK(near(slope.rows[2], {0, h, h}));
	// A point 3 m along the slope ahead lies on the frame's axis.
	CHECK(near(slope.untransform({0, 3 * h, 3 * h}), {0, 0, 3}));
}

// ObjectTemplate.grip's PhysicsGripFlags (0x0051ae29 / 0x0051aaa9): names
// with or without c_, short numbers by their name, anything else NoGrip.
TEST(World_PhysicsGripFlags)
{
	CHECK(world::physicsGripFlags("8") == 8 && world::physicsGripFlags("128") == 0x80);
	CHECK(world::physicsGripFlags("c_PGFEngineGrip") == 8 && world::physicsGripFlags("PGFDummyGrip") == 0x20);
	CHECK(world::physicsGripFlags("0") == 1 && world::physicsGripFlags("3") == 1); // not one flag: PGFNoGrip
	CHECK(world::physicsGripFlags("1024") == 1 && world::physicsGripFlags("junk") == 1);
	CHECK(std::string(world::physicsGripFlagName(0x10)) == "PGFRollGripWhenOccupied");
	CHECK(std::string(world::physicsGripFlagName(6)) == "PGFNoGrip");
}

// fire.allowZoomOnROF (0x005d3c40 / 0x005d3b00): between rounds the fire
// component keeps the firearm busy for a zoom press unless it is set; a
// reload is busy either way.
TEST(Weapons_ZoomBusyBetweenRounds)
{
	game::FireArmSettings settings;
	settings.roundsPerMinute = 40; // a bolt-action's 45 ticks a round
	settings.magSize = 5;
	game::FireArm rifle(settings);
	CHECK(!rifle.cycling() && !rifle.zoomBusy());
	CHECK(rifle.tick(1 / 30.0f, true)); // a round
	CHECK(rifle.cycling() && rifle.zoomBusy());
	for (int tick = 0; tick < 44; ++tick) {
		rifle.tick(1 / 30.0f, false);
	}
	CHECK(rifle.zoomBusy()); // 44 ticks on: the next round's tick not yet come
	rifle.tick(1 / 30.0f, false);
	CHECK(!rifle.cycling() && !rifle.zoomBusy());
	settings.allowZoomOnROF = true; // eu_sni, as_sni, unl_adv_sni
	game::FireArm sniper(settings);
	CHECK(sniper.tick(1 / 30.0f, true));
	CHECK(sniper.cycling() && !sniper.zoomBusy());
	world::ObjectTemplateManager templates;
	templates.registerType(2, "GenericFireArm");
	world::ObjectTemplate* t = templates.create("GenericFireArm", "eu_sni");
	t->settings()["fire.allowZoomOnROF"] = "1";
	CHECK(game::FireArmSettings::fromTemplate(*t).allowZoomOnROF);
	CHECK(!game::FireArmSettings::fromTemplate(*templates.create("GenericFireArm", "eu_ar")).allowZoomOnROF);
	// The zoom press itself (0x005c50e0): taken unless busy without zoomWhenBusy.
	CHECK(rifle.tick(1 / 30.0f, true));
	anim::ZoomSettings zoom;
	CHECK(zoom.takesPress(sniper.zoomBusy(), false) && !zoom.takesPress(rifle.zoomBusy(), false));
	zoom.zoomWhenBusy = true;
	CHECK(zoom.takesPress(rifle.zoomBusy(), false));
}

// ammo.abilityCost on a ReplenishingAmmoComp (0x005d81d0, 0x005d79a0): a
// hub's throw costs its battery, and its magazine comes back only with a
// battery of at least the cost.
TEST(Weapons_HubNeedsAFullBattery)
{
	world::ObjectTemplateManager templates;
	templates.registerType(2, "GenericFireArm");
	world::ObjectTemplate* t = templates.create("GenericFireArm", "Unl_Hub_Ammo");
	t->components().push_back("ReplenishingAmmoComp");
	t->settings()["ammo.magSize"] = "1";
	t->settings()["ammo.reloadTime"] = "0.7";
	t->settings()["ammo.autoReload"] = "1";
	t->settings()["ammo.abilityCost"] = "1";
	const game::FireArmSettings settings = game::FireArmSettings::fromTemplate(*t);
	CHECK(settings.replenishing && settings.abilityCost == 1);
	game::FireArm hub(settings);
	hub.setBattery(1);
	CHECK(hub.tick(1 / 30.0f, true)); // thrown
	CHECK(std::fabs(hub.takeBatteryCost() - 1) < 1e-6f && hub.takeBatteryCost() == 0);
	CHECK(!hub.reloading()); // no battery left: no reload
	float battery = 0;
	int ticks = 0;
	for (; ticks < 600 && hub.roundsInMag() == 0; ++ticks) {
		battery = std::min(1.0f, battery + 0.2f / 30); // a kit's abilityRestoreRate 0.2
		hub.setBattery(battery);
		hub.tick(1 / 30.0f, false);
	}
	CHECK(hub.roundsInMag() == 1);
	CHECK(ticks > 150 && ticks < 180); // five seconds to a full battery, then the 0.7 s reload
	// The defibrillator's 0 costs nothing and doesn't wait.
	t->settings()["ammo.abilityCost"] = "0";
	game::FireArm defib(game::FireArmSettings::fromTemplate(*t));
	CHECK(defib.tick(1 / 30.0f, true) && defib.takeBatteryCost() == 0);
	// Without the component the cost is not read.
	world::ObjectTemplate* plain = templates.create("GenericFireArm", "plain");
	plain->settings()["ammo.abilityCost"] = "1";
	CHECK(!game::FireArmSettings::fromTemplate(*plain).replenishing && game::FireArmSettings::fromTemplate(*plain).abilityCost == 0);
}

// seek.directionBonus (0x004cf290): the cost angle x bonus x 500 +
// (1 - bonus) x distance; detonateDistanceToTarget, the RotationalPoint
// collision offset and a hovering ForceObject's rows are read.
TEST(Weapons_SeekBonusFuseOffsetAndHoverSettings)
{
	CHECK(game::seekCost(0.5f, 100, 0) == 100);
	CHECK(std::fabs(game::seekCost(0.1f, 100, 0.8f) - (40 + 20)) < 1e-3f);
	// With 0.8 a target 20 m away 0.3 rad off loses to one 200 m away on the heading.
	CHECK(game::seekCost(0.3f, 20, 0.8f) > game::seekCost(0.0f, 200, 0.8f));
	world::ObjectTemplateManager templates;
	templates.registerType(1, "GenericProjectile");
	templates.registerType(3, "ForceObject");
	world::ObjectTemplate* aa = templates.create("GenericProjectile", "eu_aa_missile");
	aa->settings()["seek.targetType"] = "TTHeat";
	aa->settings()["seek.directionBonus"] = "0.8";
	CHECK(game::ProjectileSettings::fromTemplate(*aa).directionBonus == 0.8f);
	world::ObjectTemplate* mine = templates.create("GenericProjectile", "eu_ifv_laserguided_mine");
	mine->settings()["detonation.detonateDistanceToTarget"] = "3";
	mine->settings()["centerOfCollisionOffset"] = "0/-0.12/0";
	mine->settings()["physicsType"] = "RotationalPoint";
	const auto m = game::ProjectileSettings::fromTemplate(*mine);
	CHECK(m.detonateDistanceToTarget == 3 && m.collisionOffset.y == -0.12f && !m.hover.present);
	// A Mesh round doesn't read the offset (the decoy, the EMP mine).
	world::ObjectTemplate* decoy = templates.create("GenericProjectile", "Bp1_Decoy");
	decoy->settings()["centerOfCollisionOffset"] = "0/0.1/0";
	decoy->settings()["physicsType"] = "Mesh";
	CHECK(game::ProjectileSettings::fromTemplate(*decoy).collisionOffset.y == 0);
	world::ObjectTemplate* fo = templates.create("ForceObject", "eu_ifv_laserguided_mine_FO");
	fo->settings()["regulatePosY"] = "-0.5/1.5";
	fo->settings()["targetPosition"] = "0/2/0";
	fo->settings()["relativeYCollisionGroupInverse"] = "3";
	fo->settings()["enableOnStartMessage"] = "1";
	const auto h = game::projectileHover(*fo);
	CHECK(h.present && h.enableOnStartMessage && h.height == 2 && h.tolerance == 0.5f && h.a == -0.5f && h.b == 1.5f
		&& h.relativeY == 3);
	// The regulator's step: 30 (2a v + (a^2 + b^2)(goal - y)) a second.
	CHECK(std::fabs(game::hoverVelocity(h, 0, 0, 2, 1 / 30.0f) - 5) < 1e-4f);
	CHECK(std::fabs(game::hoverVelocity(h, 2, 3, 2, 1 / 30.0f) - 0) < 1e-4f);
	// Held under gravity it settles where 75 (goal - y) = 14.73: 0.2 m low.
	float y = 0, v = 0;
	for (int tick = 0; tick < 300; ++tick) {
		v = game::hoverVelocity(h, y, v, 2, 1 / 30.0f) + physics::tuning::kGravity / 30;
		y += v / 30;
	}
	CHECK(std::fabs(y - (2 + physics::tuning::kGravity / 75)) < 0.02f);
}

// A shot starts every child bundle of the weapon whose startOnEffects is 0
// (FireComp's list 0x005f25f0, event 0 at 0x0061a5e2), zoom-named ones only
// with `zoom`, whatever their names or order: eu_av lists its reload bundle
// (startOnEffects 512) before its muzzle flash, and as_av has a back blast
// beside its muzzle flash.
TEST(Weapons_ShotStartsEveryStartOnEffectsZeroBundle)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "GenericFireArm");
	templates.registerType(2, "EffectBundle");
	templates.registerType(3, "Sound");
	templates.create("EffectBundle", "e_muzz_av_reload")->settings()["setStartOnEffects"] = "512";
	templates.create("EffectBundle", "e_muzz_av");
	templates.create("EffectBundle", "e_muzz_av_rear")->settings()["setStartOnEffects"] = "0";
	templates.create("EffectBundle", "e_muzz_av_zoom");
	templates.create("Sound", "s_av_fire");
	world::ObjectTemplate* gun = templates.create("GenericFireArm", "av");
	gun->children().push_back({"s_av_fire", {}, {}});
	gun->children().push_back({"e_muzz_av_reload", {0, 0, 0.2f}, {}});
	gun->children().push_back({"e_muzz_av", {0, 0.02f, 0.4f}, {}});
	gun->children().push_back({"e_muzz_av_rear", {0.1f, 0, -0.5f}, {180, 0, 0}});
	gun->children().push_back({"e_muzz_av_zoom", {}, {}});

	const auto shot = game::fireBundles(templates, *gun);
	CHECK(shot.size() == 2);
	if (shot.size() == 2) {
		CHECK(shot[0].name == "e_muzz_av" && std::fabs(shot[0].position.z - 0.4f) < 1e-6f);
		CHECK(shot[1].name == "e_muzz_av_rear" && shot[1].rotation.transform({0, 0, 1}).z < -0.99f);
	}
	const auto zoomed = game::fireBundles(templates, *gun, true);
	CHECK(zoomed.size() == 1 && zoomed.front().name == "e_muzz_av_zoom");
}
