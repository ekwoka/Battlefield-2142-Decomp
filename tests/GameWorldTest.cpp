#include "Main/DeploymentLifecycle.h"
// Round simulation: control points and object spawners.
#include "Console/Console.h"
#include "Console/ConsoleBinding.h"
#include "Game/Bots.h"
#include "Animation/FirstPerson.h"
#include "Animation/AnimationSystem.h"
#include "Animation/AnimationConsole.h"
#include "Game/GameWorld.h"
#include "Game/GameLogic.h"
#include "Game/ScriptBridge.h"
#include "Geometry/GeometryTemplateManager.h"
#include "IO/File/FileManager.h"
#include "Main/DeploymentTeam.h"
#include "Main/SpawnGroupMarkers.h"
#include "Main/HudMenusComm.h"
#include "Main/HudAlerts.h"
#include "Main/HudMenusVehicles.h"
#include "Main/PlayerCamera.h"
#include "Main/RemoteGuns.h"
#include "Net/RemoteInput.h"
#include "Physics/CollisionTemplateManager.h"
#include "Physics/MaterialManager.h"
#include "Terrain/Heightmap.h"
#include "TestMain.h"
#include "World/Object.h"
#include "World/ObjectTemplateManager.h"
#include "World/TemplateFiles.h"
#include "World/WorldConsole.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <sstream>

using namespace dice::hfe;

namespace {

struct Level {
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;

	Level()
	{
		templates.registerType(1, "ControlPoint");
		templates.registerType(2, "ObjectSpawner");
		templates.registerType(3, "PlayerControlObject");
		templates.create("PlayerControlObject", "tank_us");
		templates.create("PlayerControlObject", "tank_pac");
		world::ObjectTemplate* point = templates.create("ControlPoint", "cp_harbor");
		point->settings()["controlPointId"] = "7";
		point->settings()["team"] = "2";
		world::ObjectTemplate* spawner = templates.create("ObjectSpawner", "spawner_tank");
		spawner->settings()["controlPointId"] = "7";
		spawner->settings()["objectTemplate.team1"] = "tank_pac";
		spawner->settings()["objectTemplate.team2"] = "tank_us";
		spawner->settings()["minSpawnDelay"] = "10";
		spawner->settings()["maxSpawnDelay"] = "20";
		objects.create(point, {100, 0, 100});
		objects.create(spawner, {10, 5, 20}, {90, 0, 0});
	}

	size_t count(const char* name) const
	{
		size_t n = 0;
		for (const auto& object : objects.objects()) {
			n += object->objectTemplate()->name() == name;
		}
		return n;
	}
};

} // namespace

TEST(GameWorld_SpawnPointSetGroupProperty)
{
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	templates.registerType(1, "SpawnPoint");
	templates.registerType(2, "ControlPoint");
	auto* point = templates.create("SpawnPoint", "sp_group");
	auto* cp = templates.create("ControlPoint", "cp_group");
	cp->settings()["controlPointId"] = "7";
	cp->settings()["team"] = "2";
	point->settings()["controlPointId"] = "7";
	Console console;
	world::registerWorldConsoleMethods(console, templates, objects);
	std::string output;
	CHECK(console.execute("ObjectTemplate.active sp_group", output) == ConsoleResult::Ok);
	CHECK(console.execute("ObjectTemplate.setGroup 4294967295", output) == ConsoleResult::Ok);
	CHECK(console.execute("ObjectTemplate.group 23", output) == ConsoleResult::Ok);
	const auto group = point->settings().find("setGroup");
	CHECK(group != point->settings().end() && group->second == "23");
	point->settings()["setGroup"] = "4294967295";
	objects.create(cp);
	objects.create(point);
	game::GameWorld round(templates, objects);
	round.startRound();
	const auto groups = round.spawnableGroups(2);
	CHECK(groups.size() == 1);
	if (groups.size() == 1) CHECK(groups[0].templateGroup == UINT32_MAX);
}

TEST(GameWorld_CapsControlSpawnGroupsAtCompactId63)
{
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	templates.registerType(1, "SpawnPoint");
	templates.registerType(2, "ControlPoint");
	auto* cp = templates.create("ControlPoint", "cp_group_cap");
	cp->settings()["controlPointId"] = "7";
	cp->settings()["team"] = "2";
	objects.create(cp);
	for (int i = 0; i < 64; ++i) {
		auto* point = templates.create("SpawnPoint", "sp_group_cap_" + std::to_string(i));
		point->settings()["controlPointId"] = "7";
		point->settings()["setGroup"] = std::to_string(i);
		objects.create(point, {static_cast<float>(i), 0, 0});
	}
	game::GameWorld round(templates, objects);
	round.startRound();
	const auto groups = round.spawnGroups(2);
	CHECK(groups.size() == 63);
	CHECK(std::any_of(groups.begin(), groups.end(), [](const auto& group) { return group.id == 63; }));
	CHECK(std::none_of(groups.begin(), groups.end(), [](const auto& group) { return group.id >= 64; }));
}

TEST(GameWorld_MobileSpawnGroupAveragesAllChildrenAndRetiresWithItsOwner)
{
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	templates.registerType(1, "ControlPoint");
	templates.registerType(2, "PlayerControlObject");
	templates.registerType(3, "SpawnPoint");
	auto* cp = templates.create("ControlPoint", "cp_mobile");
	cp->settings()["controlPointId"] = "10";
	cp->settings()["team"] = "2";
	auto* ground = templates.create("SpawnPoint", "sp_ground");
	ground->settings()["controlPointId"] = "10";
	auto* first = templates.create("SpawnPoint", "sp_mobile_a");
	first->settings()["setEnterOnSpawn"] = "1";
	auto* second = templates.create("SpawnPoint", "sp_mobile_b");
	second->settings()["setEnterOnSpawn"] = "1";
	auto* mobile = templates.create("PlayerControlObject", "mobile_group_root");
	mobile->settings()["armor.maxHitPoints"] = "100";
	mobile->children().push_back({"sp_mobile_a", {8, 0, 0}, {}});
	mobile->children().push_back({"sp_mobile_b", {0, 0, 12}, {}});
	objects.create(cp);
	objects.create(ground, {20, 0, 20});
	auto* root = objects.create(mobile, {40, 2, 50}, {90, 0, 0});
	root->setTeam(2);
	const uint32_t rootId = root->id();
	game::GameWorld round(templates, objects);
	round.startRound();
	auto groups = round.spawnableGroups(2);
	const auto moving = std::find_if(groups.begin(), groups.end(), [rootId](const auto& group) {
		return group.mobileObject == rootId;
	});
	CHECK(moving != groups.end());
	if (moving == groups.end()) return;
	CHECK(moving->id == 0xc0);
	CHECK(moving->mobilePoints.size() == 2);
	const physics::Mat3 rotation = physics::Mat3::fromYawPitchRoll({90, 0, 0});
	const physics::Vec3 expected = physics::Vec3 {40, 2, 50}
		+ rotation.transform(physics::Vec3 {4, 0, 6});
	CHECK(std::fabs(moving->position.x - expected.x) < 0.01f);
	CHECK(std::fabs(moving->position.y - expected.y) < 0.01f);
	CHECK(std::fabs(moving->position.z - expected.z) < 0.01f);
	const int player = round.addPlayer("Pending mobile selection", 2, true);
	round.setSpawnGroupChoice(player, moving->id);
	objects.remove(rootId);
	round.tick(1.0f / 30.0f);
	groups = round.spawnableGroups(2);
	CHECK(std::none_of(groups.begin(), groups.end(), [rootId](const auto& group) { return group.mobileObject == rootId; }));
	CHECK(round.spawnGroupChoice(player) == -1);
}

TEST(SpawnGroupMarkersKeepInactiveSelectionAndPreF8Labels)
{
	game::GameWorld::SpawnGroupInfo group;
	group.id = 5;
	group.position = {12, 0, 34};
	group.available = false;
	const auto markers = main::spawnGroupMarkers({group}, group.id);
	CHECK(markers.size() == 1);
	CHECK(markers[0].selected);
	CHECK(!markers[0].active);
	CHECK(markers[0].x == 12 && markers[0].z == 34);

	world::ObjectTemplateManager templates;
	templates.registerType(1, "PlayerControlObject");
	auto* vehicle = templates.create("PlayerControlObject", "eu_apc");
	vehicle->settings()["vehicleHud.hudName"] = "\"HUD_TEXT_EU_APC\"";
	world::ObjectManager objects;
	const world::Object* vehicleObject = objects.create(vehicle);
	game::GameWorld::ControlPointInfo cp {902, 2, {}, 10};
	cp.name = "CPNAME_SC_Ti_InnerBridgeLock";
	const std::vector<game::GameWorld::ControlPointInfo> cps {cp};
	const std::vector<game::GameWorld::TitanInfo> noTitans;
	group.controlPoint = cp.id;
	CHECK(main::spawnGroupLabel(group, cps, noTitans, objects, {}) == "CPNAME_SC_Ti_InnerBridgeLock");
	group.mobileObject = vehicleObject->id();
	CHECK(main::spawnGroupLabel(group, cps, noTitans, objects, {}) == "HUD_TEXT_EU_APC");
	vehicle->settings().erase("vehicleHud.hudName");
	CHECK(main::spawnGroupLabel(group, cps, noTitans, objects, {}) == "eu_apc");
	game::GameWorld::TitanInfo titan;
	titan.object = group.mobileObject;
	titan.team = 2;
	titan.controlPoint = cp.id;
	const std::vector<game::GameWorld::TitanInfo> titans {titan};
	const auto localize = [](const std::string& name) {
		return name == "CPNAME_SC_Ti_InnerBridgeLock" ? std::string("EU Titan") : name;
	};
	CHECK(main::spawnGroupLabel(group, cps, titans, objects, localize) == "EU Titan (inside)");
	titan.team = 1;
	CHECK(main::spawnGroupLabel(group, cps, {titan}, objects, localize) == "PAC Titan");
}

TEST(GameWorld_SpawnerSpawnsForItsControlPointsTeam)
{
	Level level;
	game::GameWorld world(level.templates, level.objects);
	world.startRound();
	CHECK(world.controlPoints().size() == 1);
	CHECK(world.spawners().size() == 1);
	CHECK(world.spawners()[0]->team() == 2);

	// Spawns on the first tick, at the spawner's place and heading.
	world.tick(1 / 30.0f);
	CHECK(level.count("tank_us") == 1);
	const world::Object* tank = level.objects.objects().back().get();
	CHECK(tank->position().x == 10 && tank->position().y == 5 && tank->position().z == 20);
	CHECK(tank->rotation().x == 90);
	// The next delay is drawn between the two spawn delays.
	const float delay = world.spawners()[0]->spawnCountdown();
	CHECK(delay >= 10 && delay <= 20);

	// The slot stays taken while the tank exists: no second tank.
	for (int i = 0; i < 30 * 30; ++i) {
		world.tick(1 / 30.0f);
	}
	CHECK(level.count("tank_us") == 1);
}

TEST(GameWorld_ControlPointFlagOwnershipHoistVisibilityAndRestart)
{
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	templates.registerType(1, "ControlPoint");
	templates.registerType(2, "AnimatedBundle");
	for (const char* name : {"flag_neutral", "flag_Pac", "flag_EU"}) {
		auto* flag = templates.create("AnimatedBundle", name);
		flag->settings()["skeleton"] = "Objects/Common/Flags/flag_setup.ske";
		flag->settings()["animationSystem1P"] = "Objects/Common/Flags/AnimationSystem.inc";
	}
	auto* cp = templates.create("ControlPoint", "cp_flags");
	cp->settings()["controlPointId"] = "4";
	cp->settings()["team"] = "2";
	auto* pointObject = objects.create(cp, {10, 0, 20});
	game::GameWorld round(templates, objects);
	round.startRound();
	CHECK(round.controlPoints().size() == 1);
	if (round.controlPoints().empty()) return;
	const auto firstIds = std::array<uint32_t, 3> {round.controlPoints()[0].flagObjects[0],
		round.controlPoints()[0].flagObjects[1], round.controlPoints()[0].flagObjects[2]};
	anim::AnimationSystems systems(nullptr);
	anim::AnimationSystemTemplate flagSystem("Objects/Common/Flags/AnimationSystem.inc");
	const size_t idle = flagSystem.addClip("Objects/Common/Flags/Animation/flag_idle.baf");
	flagSystem.clips()[idle].length = 18.0f;
	round.setAnimationSystems(&systems, [&flagSystem](const std::string&) { return &flagSystem; });
	CHECK(firstIds[0] && firstIds[1] && firstIds[2]);
	CHECK(objects.find(firstIds[2]) && !objects.find(firstIds[2])->hidden());
	CHECK(objects.find(firstIds[0])->hidden() && objects.find(firstIds[1])->hidden());
	CHECK(std::fabs(objects.find(firstIds[2])->position().y - 2.7f) < 1e-4f);
	for (uint32_t id : firstIds) {
		CHECK(round.animationFor(id) == "Objects/Common/Flags/Animation/flag_idle.baf");
		CHECK(std::fabs(round.animationDurationFor(id) - 18.0f) < 1e-5f);
	}
	game::GameLogic logic;
	game::ScriptBridge bridge(round, logic, {}, "bf2142");
	bridge.objectCall(pointObject->id(), "cp_setParam", {game::ScriptValue::string("takeOverChangePerSecond"),
		game::ScriptValue::number(-0.5)});
	for (int i = 0; i < 60; ++i) round.tick(1.0f / 30.0f);
	round.tick(1.0f / 30.0f); // placement observes the just-completed hoist on the following tick
	CHECK(std::fabs(round.controlPoints()[0].flagHeight) < 1e-5f);
	CHECK(std::fabs(objects.find(firstIds[2])->position().y - 0.6f) < 1e-4f);
	bridge.objectCall(pointObject->id(), "cp_setParam", {game::ScriptValue::string("flag"), game::ScriptValue::integer(1)});
	bridge.objectCall(pointObject->id(), "cp_setParam", {game::ScriptValue::string("team"), game::ScriptValue::integer(1)});
	bridge.objectCall(pointObject->id(), "cp_setParam", {game::ScriptValue::string("takeOverChangePerSecond"),
		game::ScriptValue::number(0.5)});
	for (int i = 0; i < 60; ++i) round.tick(1.0f / 30.0f);
	round.tick(1.0f / 30.0f);
	CHECK(round.controlPoints()[0].team == 1 && round.controlPoints()[0].flag == 1);
	CHECK(!objects.find(firstIds[1])->hidden() && objects.find(firstIds[2])->hidden());
	cp->settings()["isVisible"] = "0";
	round.tick(1.0f / 30.0f);
	CHECK(objects.find(firstIds[1])->hidden());
	round.startRound();
	CHECK(objects.find(firstIds[0])->hidden() && objects.find(firstIds[1])->hidden() && objects.find(firstIds[2])->hidden());
	CHECK(round.controlPoints()[0].flagObjects[1] != firstIds[1]);
	CHECK(round.animationFor(firstIds[1]).empty());
}

TEST(GameWorld_BelgradeRemasterFlagsUseTheShippedPoleHeight)
{
	REMASTER_ONLY();
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	io::FileManager files;
	files.setRootPath(gameDir);
	files.addSearchPath("mods/Project_Remaster_v17_Final");
	files.addSearchPath("mods/bf2142");
	files.setMountingAllowed(true);
	Console console(&files);
	bindMethod(console, "fileManager.mountArchive", ConsoleAccess::Anyone,
		[&files](std::string archive, std::string mountPoint, bool) { files.mountArchive(archive, mountPoint); }, 2);
	std::string out;
	CHECK(console.run("ServerArchives.con", {}, out));
	CHECK(files.mountArchive("mods/Project_Remaster_v17_Final/Levels/Belgrade/server.zip", "Levels/Belgrade/"));
	files.setMountingAllowed(false);

	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	geom::GeometryTemplateManager geometries;
	physics::CollisionTemplateManager collisionTemplates;
	physics::MaterialManager materials;
	world::registerWorldConsoleMethods(console, templates, objects);
	geom::registerGeometryConsoleMethods(console, geometries);
	templates.setCurrentFileProvider([&console] { return console.currentFile(); });
	physics::registerCollisionConsoleMethods(console, collisionTemplates);
	physics::registerMaterialConsoleMethods(console, materials);
	std::vector<std::string> untyped;
	std::ifstream table(std::string(BF2142_SOURCE_DIR) + "/symbols/BF2142.exe.console.csv");
	std::string line;
	std::getline(table, line);
	while (std::getline(table, line)) {
		std::vector<std::string> columns;
		std::stringstream row(line);
		for (std::string column; std::getline(row, column, ',');) columns.push_back(column);
		if (columns.size() >= 6 && columns[0] == "ObjectTemplate" && !console.hasMethod("ObjectTemplate." + columns[1])
			&& (columns[2] == "property" || (columns[2] == "method" && columns[4] == "1" && columns[5] == "1"))) {
			untyped.push_back(columns[1]);
		}
	}
	world::registerUntypedTemplateProperties(console, templates, untyped);
	templates.setLoading(true);
	CHECK(world::loadObjectTemplates(console, files, "Objects/", false) > 0);
	templates.setLoading(false);
	CHECK(console.run("Levels/Belgrade/GameModes/gpm_sp/16/GamePlayObjects.con", {"client"}, out));
	auto* pacPoint = templates.find("CPNAME_BG_SP16_Pond");
	auto* neutralPoint = templates.find("CPNAME_BG_SP16_Ruin");
	auto* pole = templates.find("flagpole");
	CHECK(pacPoint && neutralPoint && pole);
	if (!pacPoint || !neutralPoint || !pole) return;
	CHECK(pacPoint->settings().at("team") == "1");
	CHECK(pole->settings().find("collisionMesh") == pole->settings().end());
	CHECK(pole->settings().at("setCollisionMesh") == "flagpole");
	const auto poleChild = std::find_if(pacPoint->children().begin(), pacPoint->children().end(),
		[](const world::ChildTemplate& child) { return child.name == "flagpole"; });
	CHECK(poleChild != pacPoint->children().end());
	if (poleChild == pacPoint->children().end()) return;

	auto* pacObject = objects.create(pacPoint, {55.782f, 46.200f, 206.065f});
	auto* neutralObject = objects.create(neutralPoint, {-34.929f, 42.429f, 143.808f});
	// crate01_c names its mesh only with the .tweak's setCollisionMesh and
	// never creates the template: the mesh beside its file is still solid.
	auto* crate = objects.create(templates.find("crate01_c"), {500.0f, 100.0f, 500.0f});
	game::GameWorld round(templates, objects);
	round.enablePhysics(files, collisionTemplates, {[](float, float) { return 0.0f; }, [](float, float, physics::Vec3& normal) {
		normal = {0, 1, 0};
		return 0.0f;
	}}, &materials);
	round.startRound();
	CHECK(round.controlPoints().size() == 2);
	physics::CollisionWorld::Hit crateHit {};
	CHECK(round.staticCollision().raycast({500, 103, 500}, {500, 97, 500}, crateHit) && crateHit.owner == crate->id());
	const auto findPoint = [&round](int id) -> const game::ControlPoint* {
		for (const auto& point : round.controlPoints()) if (point.id == id) return &point;
		return nullptr;
	};
	const auto* pac = findPoint(603);
	const auto* neutral = findPoint(602);
	CHECK(pac && neutral);
	if (!pac || !neutral) return;
	CHECK(pac->object == pacObject && neutral->object == neutralObject);
	CHECK(pac->team == 1 && pac->flag == 1 && std::fabs(pac->flagHeight - 1.0f) < 1e-5f);
	CHECK(pac->poleHeight > 6.4f && pac->poleHeight < 6.6f);
	const world::Object* pacFlag = objects.find(pac->flagObjects[1]);
	CHECK(pacFlag != nullptr);
	if (!pacFlag) return;
	CHECK(std::fabs(pacFlag->position().y - (pacObject->position().y + 0.9f * pac->poleHeight)) < 1e-4f);
	CHECK(neutral->team == 0 && neutral->flag == 0 && std::fabs(neutral->flagHeight) < 1e-5f);
	const world::Object* neutralFlag = objects.find(neutral->flagObjects[0]);
	CHECK(neutralFlag != nullptr);
	if (!neutralFlag) return;
	CHECK(std::fabs(neutralFlag->position().y - (neutralObject->position().y + 0.2f * neutral->poleHeight)) < 1e-4f);
}

TEST(GameWorld_DestroyedObjectsRespawnAfterTheDelay)
{
	Level level;
	game::GameWorld world(level.templates, level.objects);
	world.startRound();
	world.tick(1 / 30.0f);
	world::Object* tank = level.objects.objects().back().get();
	const uint32_t first = tank->id();
	// Destroyed on the spot: the wreck is cleared once the delay is over.
	tank->setDestroyed(true);
	int ticks = 0;
	while (level.count("tank_us") == 1 && level.objects.find(first) && ticks < 30 * 30) {
		world.tick(1 / 30.0f);
		++ticks;
	}
	CHECK(ticks >= 10 * 30 - 2 && ticks <= 20 * 30 + 2);
	CHECK(level.objects.find(first) == nullptr);
	CHECK(level.count("tank_us") == 1);

	// Capturing the point switches what the spawner makes; the existing tank stays.
	world.setControlPointTeam(7, 1);
	CHECK(world.spawners()[0]->team() == 1);
	level.objects.objects().back()->setDestroyed(true);
	for (int i = 0; i < 25 * 30; ++i) {
		world.tick(1 / 30.0f);
	}
	CHECK(level.count("tank_pac") == 1);
}

// The countdown's reset of a hosted round (GameLogic::reset 0x004ce910):
// what the round made goes, the control points return to the level's
// teams and the spawners to their start, so the vehicles spawn anew.
TEST(GameWorld_ResetRoundRespawnsTheVehicles)
{
	Level level;
	game::GameWorld world(level.templates, level.objects);
	world.startRound();
	world.tick(1 / 30.0f);
	CHECK(level.count("tank_us") == 1);
	const uint32_t first = level.objects.objects().back()->id();
	// The point taken: the spawner's next tank would be PAC's.
	world.setControlPointTeam(7, 1);
	CHECK(world.spawners()[0]->team() == 1);
	world.resetRound();
	CHECK(level.objects.find(first) == nullptr);
	CHECK(world.controlPoints()[0].team == 2 && world.controlPoints()[0].object->team() == 2);
	CHECK(world.spawners()[0]->team() == 2);
	world.tick(1 / 30.0f);
	CHECK(level.count("tank_us") == 1 && level.count("tank_pac") == 0);
	CHECK(level.objects.objects().back()->id() != first);
}

// Two control points 200 m apart with a spawn point each, 20 m apart:
// EU's faces PAC's, PAC's looks sideways. Flat ground, rifles that kill in three hits.
struct Range {
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	io::FileManager files;
	physics::CollisionTemplateManager collisionTemplates;
	std::unique_ptr<game::GameWorld> world;
	std::vector<std::string> events;

	Range()
	{
		templates.registerType(1, "ControlPoint");
		templates.registerType(2, "SpawnPoint");
		templates.registerType(3, "Soldier");
		templates.registerType(4, "GenericFireArm");
		templates.registerType(5, "GenericProjectile");
		for (const char* name : {"us_light_soldier", "pac_light_soldier"}) {
			templates.create("Soldier", name)->settings()["armor.maxHitPoints"] = "100";
		}
		for (const char* name : {"eu_ar_rifle", "as_ar_rifle"}) {
			world::ObjectTemplate* rifle = templates.create("GenericFireArm", name);
			rifle->settings()["projectileTemplate"] = "bullet";
			rifle->settings()["velocity"] = "300";
			rifle->settings()["fire.roundsPerMinute"] = "600";
			rifle->settings()["ammo.magSize"] = "30";
		}
		templates.create("GenericProjectile", "bullet")->settings()["damage"] = "40";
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
		world->setEventSink([this](const std::string& event, const game::ScriptArgs&) { events.push_back(event); });
		world->startRound();
	}
	long count(const char* event) const { return std::count(events.begin(), events.end(), event); }
	// A soldier gets in only through an EntryPoint (0x005a98e0): one at the centre.
	void addEntry(world::ObjectTemplate& vehicle, float radius = 4)
	{
		templates.registerType(99, "EntryPoint");
		templates.create("EntryPoint", vehicle.name() + "_entry")->settings()["entryRadius"] = std::to_string(radius);
		vehicle.children().push_back({vehicle.name() + "_entry", {}, {}});
	}
};

TEST(GameWorld_ShippedGrenadeAndRorschAnimationTiming)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const char* mod : {"bf2142", "Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		const bool remaster = std::string(mod) != "bf2142";
		for (const char* weapon : {"Unl_Grenade_Frag", "EU_Rorsch_Mk_V"}) {
			const bool grenade = std::string(weapon) == "Unl_Grenade_Frag";
			if (!grenade && !remaster) continue;
			Range range;
			range.files.setRootPath(gameDir);
			range.files.addSearchPath(std::string("mods/") + mod);
			if (remaster) range.files.addSearchPath("mods/bf2142");
			range.files.setMountingAllowed(true);
			Console console(&range.files);
			bindMethod(console, "fileManager.mountArchive", ConsoleAccess::Anyone,
				[&](std::string archive, std::string mount, bool) { range.files.mountArchive(archive, mount); }, 2);
			world::registerWorldConsoleMethods(console, range.templates, range.objects);
			std::vector<std::string> untyped;
			std::ifstream table(std::string(BF2142_SOURCE_DIR) + "/symbols/BF2142.exe.console.csv");
			std::string line, out;
			std::getline(table, line);
			while (std::getline(table, line)) {
				std::vector<std::string> columns;
				std::stringstream row(line);
				for (std::string column; std::getline(row, column, ',');) columns.push_back(column);
				if (columns.size() >= 6 && columns[0] == "ObjectTemplate" && !console.hasMethod("ObjectTemplate." + columns[1])
					&& (columns[2] == "property" || (columns[2] == "method" && columns[4] == "1" && columns[5] == "1"))) {
					untyped.push_back(columns[1]);
				}
			}
			world::registerUntypedTemplateProperties(console, range.templates, untyped);
			CHECK(console.run("ServerArchives.con", {}, out));
			CHECK(console.run("ClientArchives.con", {}, out));
			range.files.setMountingAllowed(false);
			const std::string directory = std::string("Objects/Weapons/Handheld/") + weapon + "/";
			CHECK(console.run(directory + weapon + ".con", {}, out));
			auto* t = range.templates.find(weapon);
			CHECK(t);
			if (!t) continue;
			const auto settings = game::FireArmSettings::fromTemplate(*t);
			CHECK(settings.thrown == grenade && settings.singleFire != grenade);
			const int releaseTick = grenade ? (remaster ? 37 : 41) : 75;
			CHECK(settings.pullbackTicks + settings.launchDelayTicks == releaseTick);
			auto* soldier = range.templates.find("us_light_soldier");
			soldier->settings()["skeleton1P"] = "Objects/Soldiers/Common/Animations/1p_setup.ske";
			soldier->settings()["animationSystem1P"] = "Objects/Soldiers/Common/Animations/AnimationSystem1p.inc";
			auto* kit = range.templates.create("Kit", "EU_Assault");
			kit->children().push_back({weapon, {}, {}});
			anim::AnimationSystems systems([&](const std::string& path, std::vector<uint8_t>& data) {
				return range.files.readFile(path, data);
			});
			anim::registerAnimationConsoleMethods(console, systems);
			CHECK(console.run("Objects/Soldiers/Common/Animations/ValueHolders.inc", {}, out));
			const auto load = [&](const std::string& path) {
				return systems.get(path, [&] { console.run(path, {}, out); });
			};
			range.world->setAnimationSystems(&systems, load);
			CHECK(range.world->spawnPlayer(2));
			PlayerCamera camera(*range.world, systems, load);
			game::SoldierInput select;
			select.selectItem = grenade ? 7 : 3;
			range.world->setPlayerInput(select);
			range.world->tick(1 / 30.0f);
			camera.tick(1 / 30.0f);
			range.world->setPlayerInput({});
			CHECK(range.world->playerWeapon()
				&& range.world->playerWeapon()->settings().projectileTemplate == settings.projectileTemplate);
			const auto playing = [&](const char* name) {
				const auto names = camera.playing();
				return std::find(names.begin(), names.end(), name) != names.end();
			};
			for (int i = 0; i < 90; ++i) {
				range.world->tick(1 / 30.0f);
				camera.tick(1 / 30.0f);
			}
			range.world->takeWeaponSounds();
			game::SoldierInput input;
			input.fire = true;
			input.aimPitch = 30;
			range.world->setPlayerInput(input);
			range.world->tick(1 / 30.0f);
			camera.tick(1 / 30.0f);
			CHECK(playing(grenade ? "pinremove" : "fire"));
			auto sounds = range.world->takeWeaponSounds();
			CHECK(sounds.size() == 1 && sounds[0].kind == game::GameWorld::WeaponSoundEvent::Fire
				&& sounds[0].fireHeld == grenade);
			CHECK(range.world->projectiles().empty());
			input.fire = false;
			range.world->setPlayerInput(input);
			for (int i = 1; i <= releaseTick; ++i) {
				range.world->tick(1 / 30.0f);
				camera.tick(1 / 30.0f);
				sounds = range.world->takeWeaponSounds();
				if (i < releaseTick) {
					CHECK(range.world->projectiles().empty() && sounds.empty());
				}
				if (grenade && i == settings.pullbackTicks) {
					CHECK(playing("uncocked_fire"));
				}
			}
			CHECK(range.world->projectiles().size() == 1);
			CHECK(sounds.size() == (grenade ? 1u : 0u));
			if (grenade) {
				CHECK(!range.world->playerWeapon()->reloading());
				for (int i = 1; i < settings.minimumReloadTicks; ++i) {
					range.world->tick(1 / 30.0f);
					camera.tick(1 / 30.0f);
					CHECK(!range.world->playerWeapon()->reloading());
				}
				range.world->tick(1 / 30.0f);
				camera.tick(1 / 30.0f);
				CHECK(range.world->playerWeapon()->reloading());
			}
			if (grenade && !sounds.empty()) CHECK(!sounds[0].fireHeld);
			std::fprintf(stderr, "  %s %s: animation/sound at press, projectile at tick %d (%.3f s)\n",
				mod, weapon, releaseTick, releaseTick / 30.0f);
		}
	}
}

// The hit indicator (0x004ba070 -> player slot 0x20c(1), 0x0059b460):
// a round that hurts a soldier puts the shooter's alpha at 1 and sets the
// flag his own state sends (read and cleared, 0x0059b480); the alpha falls
// 3 a second (0x005912c0). sv.hitIndicator 0 leaves it dark.
TEST(GameWorld_HitIndicator)
{
	for (const bool enabled : {true, false}) {
		Range range;
		range.world->setHitIndicatorEnabled(enabled);
		const int bot = range.world->addPlayer("Bot", 1, true);
		CHECK(range.world->spawnSoldier(bot));
		CHECK(range.world->spawnPlayer(2) != nullptr);
		const int me = range.world->localPlayer();
		game::SoldierInput fire;
		fire.fire = true;
		range.world->setPlayerInput(fire);
		game::GameWorld::PlayerInfo info;
		float most = 0;
		bool flag = false;
		for (int tick = 0; tick < 4 && range.world->playerInfo(bot, info) && info.alive; ++tick) {
			range.world->tick(1 / 30.0f);
			game::GameWorld::PlayerInfo shooter;
			CHECK(range.world->playerInfo(me, shooter));
			most = std::max(most, shooter.hitIndicator);
			flag = range.world->takeHitIndicator(me) || flag;
		}
		CHECK(range.world->playerInfo(bot, info) && info.alive); // hurt, not dead yet
		CHECK(enabled ? most > 0.85f && flag : most == 0 && !flag);
		CHECK(!range.world->takeHitIndicator(me)); // read and cleared
		range.world->setPlayerInput({});
		for (int tick = 0; tick < 11; ++tick) {
			range.world->tick(1 / 30.0f);
		}
		game::GameWorld::PlayerInfo shooter;
		CHECK(range.world->playerInfo(me, shooter) && shooter.hitIndicator == 0);
	}
}

// The hit direction (0x005b7680): a round over 2% of a human soldier's
// maxHitPoints stores the way back to where it was fired from (player
// +0x1d0, atan2 of x over z), counts a hit and is sent in two own-state
// records; an AI soldier gets none.
TEST(GameWorld_HitDirection)
{
	for (const bool ai : {false, true}) {
		Range range;
		const int victim = range.world->addPlayer("Target", 1, ai);
		CHECK(range.world->spawnSoldier(victim));
		CHECK(range.world->spawnPlayer(2) != nullptr);
		const int me = range.world->localPlayer();
		game::SoldierInput fire;
		fire.fire = true;
		range.world->setPlayerInput(fire);
		game::GameWorld::PlayerInfo info, shooter;
		for (int tick = 0; tick < 4 && range.world->playerInfo(victim, info) && info.hitDirectionHits == 0; ++tick) {
			range.world->tick(1 / 30.0f);
		}
		CHECK(range.world->playerInfo(victim, info) && range.world->playerInfo(me, shooter));
		if (ai) {
			CHECK(info.hitDirectionHits == 0);
			continue;
		}
		CHECK(info.hitDirectionHits > 0);
		const float expected = std::atan2(shooter.position.x - info.position.x, shooter.position.z - info.position.z);
		CHECK(std::fabs(info.hitDirection - expected) < 0.05f);
		float sent = 0;
		CHECK(range.world->takeHitDirection(victim, sent) && sent == info.hitDirection);
		CHECK(range.world->takeHitDirection(victim, sent));
		range.world->setPlayerInput({});
		CHECK(!range.world->takeHitDirection(victim, sent)); // two records, then none
	}
}

TEST(GameWorld_SoldiersShootAndDie)
{
	Range range;
	const int bot = range.world->addPlayer("Bot", 1, true);
	CHECK(range.world->spawnSoldier(bot));
	CHECK(range.world->spawnPlayer(2) != nullptr);
	range.world->setSpawnTime(2);

	// Three hits of 40 kill the bot.
	game::SoldierInput fire;
	fire.fire = true;
	range.world->setPlayerInput(fire);
	game::GameWorld::PlayerInfo info;
	int tick = 0;
	for (; tick < 90 && range.world->playerInfo(bot, info) && info.alive; ++tick) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->playerInfo(bot, info) && !info.alive && info.deaths == 1);
	game::GameWorld::PlayerInfo shooter;
	CHECK(range.world->playerInfo(range.world->localPlayer(), shooter) && shooter.kills == 1 && shooter.alive);
	CHECK(range.count("PlayerKilled") == 1);
	CHECK(info.manDown && range.count("PlayerDeath") == 0); // down, still revivable
	// The kill line names the weapon whose round dealt the damage (0x005b7130), not what is in hand later (a thrown motion mine).
	CHECK(shooter.killWeapon == "eu_ar_rifle");
	CHECK(tick > 6 && tick < 30); // about 0.2 s: three rounds at 600 a minute, 20 m
	const auto deathSounds = range.world->takeSounds();
	CHECK(std::any_of(deathSounds.begin(), deathSounds.end(), [](const game::GameWorld::SoundEvent& sound) {
		return sound.sound == "S_pac_light_soldier_Death";
	}));

	// It comes back after the spawn time, the body gone (PlayerDeath first).
	range.world->setPlayerInput({});
	for (int i = 0; i < 70; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->playerInfo(bot, info) && info.alive && info.soldier != 0 && !info.manDown);
	CHECK(range.count("PlayerDeath") == 1 && range.count("PlayerSpawn") == 3);
}

// A suicide (6/0xc, 0x004b08f8) raises PlayerKilled and goes straight to
// KillPlayer (0x004bbad0): PlayerDeath at once, no man down to revive from.
TEST(GameWorld_SuicideSkipsManDown)
{
	Range range;
	const int bot = range.world->addPlayer("Bot", 1, true);
	CHECK(range.world->spawnSoldier(bot));
	range.world->setSpawnTime(2);
	game::GameWorld::PlayerInfo info;
	CHECK(range.world->playerInfo(bot, info) && info.alive);
	range.world->suicide(info.soldier);
	CHECK(range.world->playerInfo(bot, info) && !info.alive && !info.manDown && info.deaths == 1);
	CHECK(range.count("PlayerKilled") == 1 && range.count("PlayerDeath") == 1);
}

// Retail turns the soldier's eye by each frame's look before the tick
// takes it (0x0058b5e0, cleared by the tick 0x0058a788): the drawn look
// (the tick's plus pendingLook) must be where the next tick leaves it.
TEST(GameWorld_PendingLookIsWhatTheNextTickTakes)
{
	Range range;
	CHECK(range.world->spawnPlayer(2) != nullptr);
	for (int i = 0; i < 10; ++i) {
		range.world->tick(1 / 30.0f);
	}
	game::GameWorld::PlayerInfo before, after;
	CHECK(range.world->playerInfo(range.world->localPlayer(), before) && before.alive);
	game::SoldierInput look;
	look.aimPitch = 12;
	look.turn = 7; // two frames' moves, one tick
	range.world->setPlayerInput(look);
	look.turn = 9;
	range.world->setPlayerInput(look);
	float turn = 0, pitch = 0;
	range.world->pendingLook(turn, pitch);
	CHECK(turn == 16 && std::fabs(pitch - (12 - (before.aimPitch))) < 1e-4f);
	range.world->tick(1 / 30.0f);
	CHECK(range.world->playerInfo(range.world->localPlayer(), after));
	CHECK(std::fabs(std::remainder(after.yaw - (before.yaw + turn), 360.0f)) < 1e-3f);
	CHECK(std::fabs(after.aimPitch - (before.aimPitch + pitch)) < 1e-3f);
	range.world->pendingLook(turn, pitch);
	CHECK(turn == 0 && pitch == 0);
}

// Seated, the frame's look passes the 40-degree twist only while the body
// can take the rest within the seat's limits, else it stops at 40 (0x005890a0).
TEST(GameWorld_SeatedLookPreviewKeepsTheSeatLimits)
{
	using game::GameWorld;
	CHECK(GameWorld::seatedLookPreview(10, 20, 0, -90, 90) == 20);  // within the twist
	CHECK(GameWorld::seatedLookPreview(30, 20, 0, -90, 90) == 20);  // 50: the body can take 10
	CHECK(GameWorld::seatedLookPreview(30, 20, 25, -15, 30) == 10); // 50 + 25 past 30: stops at 40
	CHECK(GameWorld::seatedLookPreview(-30, -20, -10, -15, 30) == -10);
	CHECK(GameWorld::seatedLookPreview(-30, -20, 0, -15, 30) == -20); // -10 within -15
}

TEST(GameWorld_InitialDeploymentJoinsWithoutDeathThenSpawnsAtChoice)
{
	Range range;
	const int local = range.world->joinPlayer(2);
	CHECK(local == range.world->localPlayer());
	game::GameWorld::PlayerInfo info;
	CHECK(range.world->playerInfo(local, info) && !info.alive && info.team == 2 && info.deaths == 0);
	CHECK(range.world->playerObject() == 0);
	CHECK(range.count("PlayerDeath") == 0 && range.count("PlayerSpawn") == 0);
	for (int i = 0; i < 90; ++i) range.world->tick(1 / 30.0f);
	CHECK(range.world->playerInfo(local, info) && !info.alive && info.deaths == 0);
	CHECK(range.count("PlayerDeath") == 0 && range.count("PlayerSpawn") == 0);

	range.world->setKit(local, "EU_Assault", "us_light_soldier");
	range.world->setSpawnChoice(local, 2);
	CHECK(range.world->spawnSoldier(local));
	CHECK(range.world->playerInfo(local, info) && info.alive && info.deaths == 0);
	CHECK(range.world->spawnChoice(local) == 2);
	CHECK(range.count("PlayerDeath") == 0 && range.count("PlayerSpawn") == 1);
	// Reusing spawnPlayer for an already living local player must not
	// change its team behind the team-change permission checks.
	const auto soldier = range.world->playerObject();
	CHECK(range.world->spawnPlayer(1)->id() == soldier);
	CHECK(range.world->playerTeam() == 2);
}

TEST(GameWorld_DeploymentTeamSelectChangesKitAndSpawn)
{
	Range range;
	game::GameLogic logic;
	logic.team(1).kits.push_back({"PAC_Assault", "pac_light_soldier", ""});
	logic.team(2).kits.push_back({"EU_Assault", "us_light_soldier", ""});
	const int player = range.world->joinPlayer(2);
	range.world->setSpawnTitan(player, 123); // an old-team special spawn must not survive
	int kit = 4; // unavailable on the new team
	CHECK(dice::main::selectDeploymentTeam(*range.world, logic, 1, kit));
	CHECK(range.world->playerTeam() == 1 && kit == 0);
	CHECK(range.world->spawnChoice(player) == 1);
	CHECK(range.count("PlayerChangeTeams") == 1);
	CHECK(range.world->spawnSoldier(player));
	CHECK(range.world->player()->objectTemplate()->name() == "pac_light_soldier");
	CHECK(!dice::main::selectDeploymentTeam(*range.world, logic, 2, kit));
	CHECK(range.world->playerTeam() == 1 && range.world->spawnChoice(player) == 1);
	CHECK(range.count("PlayerChangeTeams") == 1);
}

// Team damage on a soldier (TeamDamage.cpp: 0x006557a0, 0x004c0e40): a
// teammate's damage reaching teamDamageScoreLimit (50 %) of the victim's
// maximum while he stands (the second 40 of 100) raises
// PlayerTeamDamagePoint and sends 0/0xb {0, the victim, the attacker} to
// both, once. The HUD's answers (0x00759bf0 case 0xb): the victim says
// AUTO_MOODGP_friendlyfire to the attacker; the attacker, the victim up,
// has the victim's voice say it; else the personal line. An enemy's
// damage is none.
TEST(GameWorld_TeamDamageOnASoldier)
{
	for (const int team : {2, 1}) {
		Range range;
		const int bot = range.world->addPlayer("Bot", team, true);
		CHECK(range.world->spawnSoldier(bot));
		CHECK(range.world->spawnPlayer(2) != nullptr);
		const int me = range.world->localPlayer();
		game::GameWorld::PlayerInfo info;
		range.world->playerInfo(bot, info);
		CHECK(range.world->setSoldierPosition(info.soldier, {0, 0, 20})); // in the line of fire
		game::SoldierInput fire;
		fire.fire = true;
		range.world->setPlayerInput(fire);
		std::vector<game::GameWorld::TeamDamage> mine;
		for (int tick = 0; tick < 90 && range.world->playerInfo(bot, info) && info.alive && !info.manDown && mine.empty(); ++tick) {
			range.world->tick(1 / 30.0f);
			mine = range.world->takeTeamDamage(me);
		}
		range.world->setPlayerInput({});
		std::fprintf(stderr, "  team %d: %.0f hit points left, %zu team damage\n", team, range.world->hitPoints(info.soldier), mine.size());
		if (team == 1) {
			CHECK(mine.empty() && range.count("PlayerTeamDamagePoint") == 0);
			continue;
		}
		CHECK(mine.size() == 1 && range.count("PlayerTeamDamagePoint") == 1);
		CHECK(std::fabs(range.world->hitPoints(info.soldier) - 20) < 0.5f);
		if (mine.size() != 1) {
			continue;
		}
		CHECK(mine[0].kind == 0 && mine[0].victim == bot && mine[0].attacker == me && mine[0].object == info.soldier);
		const auto theirs = range.world->takeTeamDamage(bot);
		CHECK(theirs.size() == 1 && theirs[0].attacker == me);
		CHECK(range.world->takeTeamDamage(me).empty() && range.world->takeTeamDamage(bot).empty());
		using Notice = game::GameWorld::TeamDamageNotice;
		CHECK(game::GameWorld::teamDamageNotice(mine[0], bot, true) == Notice::SayFriendlyFire);
		CHECK(game::GameWorld::teamDamageNotice(mine[0], me, true) == Notice::VictimSaysFriendlyFire);
		CHECK(game::GameWorld::teamDamageNotice(mine[0], me, false) == Notice::PlayerLine);
		game::GameWorld::TeamDamage vehicle = mine[0];
		vehicle.kind = 1;
		vehicle.victim = -1;
		CHECK(game::GameWorld::teamDamageNotice(vehicle, me, false) == Notice::VehicleLine);
	}
}

TEST(Bots_FightEachOther)
{
	// A bot of each team, 20 m apart: the EU one faces the PAC one, which
	// looks sideways and so does not see it (the view cone).
	Range range;
	Console console;
	game::BotSettings settings;
	game::registerBotConsoleMethods(console, settings);
	std::string out;
	for (const char* line : {"aiSettings.setBotSkill 0.8", "aiSettings.createBehaviourModifiers StandardWeights",
			 "aiSettings.setBehaviourModifier Idle 0.1", "aiSettings.setBehaviourModifier MoveTo 1.0",
			 "aiSettings.setBehaviourModifier Fire 7.5"}) {
		console.execute(line, out);
	}
	CHECK(settings.skill == 0.8f && settings.modifier("Fire") == 7.5f && settings.modifier("Idle") == 0.1f);
	game::BotManager bots(*range.world, settings);
	const int pac = range.world->addPlayer("PacBot", 1, true);
	const int eu = range.world->addPlayer("EuBot", 2, true);
	CHECK(range.world->spawnSoldier(pac) && range.world->spawnSoldier(eu));
	range.world->autoRespawn = false;
	// A second of bot frames: each runs its plan on about half of them and
	// thinks after 0.3 s of them (AIDLL 0x100c91c0, 0x100c95f0).
	for (int i = 0; i < 30; ++i) {
		bots.update(1 / 30.0f);
	}
	CHECK(bots.behaviour(pac) == "MoveTo" && bots.target(pac) == -1);
	CHECK(bots.behaviour(eu) == "Fire" && bots.target(eu) == pac);
	int tick = 0;
	for (; tick < 30 * 10 && range.count("PlayerKilled") == 0; ++tick) {
		bots.update(1 / 30.0f);
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.count("PlayerKilled") == 1);
	game::GameWorld::PlayerInfo a, b;
	range.world->playerInfo(pac, a);
	range.world->playerInfo(eu, b);
	CHECK(!a.alive && b.alive && b.kills == 1);
	// At skill 0.8: a reaction time of 0.3 to 0.5 s and the crouch's 0.8 s
	// (AIDLL 0x100777a0, 0x1008f1e0), then rounds within +-1.4 degrees.
	CHECK(tick < 30 * 3);
	// With nobody left to shoot it heads for the enemy's control point (at +x).
	for (int i = 0; i < 30; ++i) {
		bots.update(1 / 30.0f);
	}
	CHECK(bots.behaviour(eu) == "MoveTo" && bots.target(eu) == -1);
	for (int i = 0; i < 60; ++i) {
		bots.update(1 / 30.0f);
		range.world->tick(1 / 30.0f);
	}
	range.world->playerInfo(eu, b);
	CHECK(b.position.x > 3);
}

TEST(GameWorld_VehicleSeatsFromTheTemplateTree)
{
	// As eu_fav: the root seats the driver, a child PlayerControlObject the
	// gunner, whose bundles aim a GenericFireArm; entry points ring it.
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	templates.registerType(1, "PlayerControlObject");
	templates.registerType(2, "RotationalBundle");
	templates.registerType(3, "GenericFireArm");
	templates.registerType(4, "EntryPoint");
	world::ObjectTemplate* car = templates.create("PlayerControlObject", "car");
	car->settings()["seatInformation"] = "car 0/0.5/1 0/0/0";
	car->settings()["soldierExitLocation"] = "-2/0/0 0/0/0";
	car->children().push_back({"car_entry", {0, 0, 1.25f}, {}});
	car->children().push_back({"car_second", {0, 0, -0.5f}, {}});
	templates.create("EntryPoint", "car_entry")->settings()["entryRadius"] = "3";
	world::ObjectTemplate* second = templates.create("PlayerControlObject", "car_second");
	second->settings()["seatInformation"] = "car_second 0.25/0.5/0.75 -90/0/0";
	second->children().push_back({"car_base", {0, 0.8f, 1.6f}, {}});
	world::ObjectTemplate* base = templates.create("RotationalBundle", "car_base");
	base->settings()["inputToYaw"] = "PIMouseLookX";
	base->children().push_back({"car_gun", {0, 0.1f, -0.1f}, {}});
	world::ObjectTemplate* gun = templates.create("RotationalBundle", "car_gun");
	gun->settings()["inputToPitch"] = "PIMouseLookY";
	gun->settings()["minRotation"] = "0/-30/0";
	gun->settings()["maxRotation"] = "0/15/0";
	gun->children().push_back({"car_firearm", {0, 0.125f, 0}, {}});
	templates.create("GenericFireArm", "car_firearm");
	const uint32_t id = objects.create(car, {10, 0, 10})->id();

	game::GameWorld world(templates, objects);
	const auto seats = world.vehicleSeats(id);
	CHECK(seats.size() == 2);
	if (seats.size() == 2) {
		CHECK(seats[0].name == "car" && seats[0].weapon.empty() && seats[0].hasExit && seats[0].exit.x == -2);
		CHECK(std::abs(seats[0].position.y - 0.5f) < 1e-6f && std::abs(seats[0].position.z - 1) < 1e-6f);
		CHECK(seats[1].name == "car_second" && std::abs(seats[1].position.z - 0.25f) < 1e-6f);
		CHECK(seats[1].weapon == "car_firearm" && seats[1].yawBundle == "car_base" && seats[1].pitchBundle == "car_gun");
		CHECK(std::abs(seats[1].weaponPosition.y - 1.025f) < 1e-5f && std::abs(seats[1].weaponPosition.z - 1.0f) < 1e-5f);
		CHECK(seats[1].minPitch == -30 && seats[1].maxPitch == 15);
	}
	CHECK(world.vehicleOccupants(id).empty()); // no rigid body: nobody can sit
}

TEST(GameWorld_SpawnChoice)
{
	Range range;
	CHECK(range.world->spawnablePoints(1) == std::vector<int> {1});
	CHECK(range.world->spawnablePoints(2) == std::vector<int> {2});
	const int bot = range.world->addPlayer("Bot", 2, true);
	// Choosing the other team's point falls back to the team's own.
	range.world->setSpawnChoice(bot, 1);
	CHECK(range.world->spawnChoice(bot) == 1);
	CHECK(range.world->spawnSoldier(bot));
	game::GameWorld::PlayerInfo info;
	range.world->playerInfo(bot, info);
	CHECK(info.alive && std::abs(info.position.z) < 0.5f); // EU's spawn point at the origin
}

// The point is drawn by the C library's rand(), of its own: srand(1)'s
// first values, and the same seed gives the same points.
TEST(GameWorld_SpawnPointRandom)
{
	game::CrtRandom crt(1);
	CHECK(crt.next() == 41 && crt.next() == 18467 && crt.next() == 6334);
	const auto places = [](uint32_t seed) {
		Range range;
		world::ObjectTemplate* spawn = range.templates.find("sp");
		CHECK(spawn);
		for (int i = 1; spawn && i < 8; ++i) {
			range.objects.create(spawn, {5.0f * static_cast<float>(i), 0, 0})->setControlPointId(2);
		}
		range.world->startRound();
		range.world->setSpawnSeed(seed);
		std::vector<float> at;
		for (int i = 0; i < 6; ++i) {
			const int bot = range.world->addPlayer("Bot", 2, true);
			CHECK(range.world->spawnSoldier(bot));
			game::GameWorld::PlayerInfo info;
			range.world->playerInfo(bot, info);
			at.push_back(info.position.x);
		}
		return at;
	};
	CHECK(places(5) == places(5));
	CHECK(places(5) != places(6));
}

TEST(GameWorld_KitsGiveTheirPrimaryWeapon)
{
	Range range;
	range.templates.registerType(6, "Kit");
	world::ObjectTemplate* sniper = range.templates.create("GenericFireArm", "eu_sni");
	sniper->settings()["itemIndex"] = "3";
	sniper->settings()["projectileTemplate"] = "bullet";
	range.templates.create("GenericFireArm", "knife")->settings()["itemIndex"] = "1";
	world::ObjectTemplate* recon = range.templates.create("Kit", "EU_Recon");
	recon->children().push_back({"knife", {}, {}});
	recon->children().push_back({"eu_sni", {}, {}});
	const int bot = range.world->addPlayer("Bot", 2, true);
	range.world->setKit(bot, "EU_Recon", "us_light_soldier");
	CHECK(range.world->spawnSoldier(bot));
	game::GameWorld::PlayerInfo info;
	range.world->playerInfo(bot, info);
	const world::Object* kit = range.objects.find(info.kit);
	const world::Object* weapon = range.objects.find(info.weapon);
	CHECK(kit && kit->objectTemplate()->name() == "EU_Recon");
	CHECK(weapon && weapon->objectTemplate()->name() == "eu_sni");
}

TEST(GameWorld_ExplosionsHurtAround)
{
	// A round without damage of its own but a 3 m blast, fired into the
	// ground a metre short of the PAC bot (20 m away): the blast kills it.
	Range range;
	world::ObjectTemplate* grenade = range.templates.find("bullet");
	grenade->settings()["damage"] = "0";
	grenade->settings()["detonation.explosionDamage"] = "200";
	grenade->settings()["detonation.explosionRadius"] = "3";
	grenade->settings()["detonation.explosionMaterial"] = "69";
	const int bot = range.world->addPlayer("Bot", 1, true);
	CHECK(range.world->spawnSoldier(bot));
	CHECK(range.world->spawnPlayer(2) != nullptr);
	game::SoldierInput fire;
	fire.fire = true;
	fire.aimPitch = -std::atan(1.47f / 19.0f) * 57.29578f;
	range.world->setPlayerInput(fire);
	range.world->tick(1 / 30.0f);
	range.world->setPlayerInput({});
	for (int i = 0; i < 30; ++i) {
		range.world->tick(1 / 30.0f);
	}
	game::GameWorld::PlayerInfo info;
	range.world->playerInfo(bot, info);
	CHECK(!info.alive && info.deaths == 1);
	CHECK(!range.world->impacts().empty() && range.world->impacts().back().object == 0); // it hit the ground
}

// A shallow projectile crosses flat ground between simulation samples.
// Its blast must start at the crossing, not at the next sample downrange.
TEST(GameWorld_ProjectileImpactOnFlatGround)
{
	Range range;
	auto* bullet = range.templates.find("bullet");
	bullet->settings()["gravityModifier"] = "0";
	CHECK(range.world->launchProjectile("bullet", {0, 0.35f, 10}, {150, -20, 0}));
	range.world->tick(1.0f / 30.0f);
	const auto& impacts = range.world->impacts();
	CHECK(!impacts.empty());
	if (!impacts.empty()) {
		std::fprintf(stderr, "  flat-ground impact x=%.5f, expected 2.62500\n", impacts.back().point.x);
		CHECK(impacts.back().object == 0);
		CHECK(std::fabs(impacts.back().point.x - 2.625f) < 0.002f);
	}
}

// A round's hit plays its material cell's sound with the effect
// (0x005a36d0): the bullets' clang on vehicle armour.
TEST(GameWorld_ProjectileHitPlaysMaterialCellSound)
{
	Range range;
	physics::MaterialManager materials;
	materials.createCell(38, 0).soundTemplates = {"S_Impact_Metal_Solid"};
	range.world->enablePhysics(range.files, range.collisionTemplates,
		{[](float, float) { return 0.0f; }, [](float, float, physics::Vec3& normal) {
			 normal = {0, 1, 0};
			 return 0.0f;
		 }, {}, {}, {}},
		&materials);
	auto* bullet = range.templates.find("bullet");
	bullet->settings()["gravityModifier"] = "0";
	bullet->settings()["material"] = "38";
	(void)range.world->takeSounds();
	CHECK(range.world->launchProjectile("bullet", {0, 0.35f, 10}, {150, -20, 0}));
	range.world->tick(1.0f / 30.0f);
	int earlyClangs = 0;
	for (const auto& sound : range.world->takeSounds()) {
		earlyClangs += sound.sound == "S_Impact_Metal_Solid";
	}
	CHECK(earlyClangs == 0);
	for (int i = 0; i < 11; ++i) {
		range.world->tick(1.0f / 30.0f);
		(void)range.world->takeSounds();
	}
	CHECK(range.world->launchProjectile("bullet", {0, 0.35f, 10}, {150, -20, 0}));
	range.world->tick(1.0f / 30.0f);
	CHECK(!range.world->impacts().empty());
	int clangs = 0;
	for (const auto& sound : range.world->takeSounds()) {
		clangs += sound.sound == "S_Impact_Metal_Solid";
	}
	CHECK(clangs == 1);
}

TEST(GameWorld_ProjectileImpactRequiresSpeedOrApproach)
{
	const float tangent = std::sqrt(99.75f);
	CHECK(std::sqrt(tangent * tangent + 0.25f) == 10.0f);
	struct Case {
		physics::Vec3 velocity;
		bool plays;
	};
	const Case cases[] = {
		{{0, -0.499f, 0}, false},
		{{0, -0.5f, 0}, false},
		{{0, -0.501f, 0}, true},
		{{tangent, -0.5f, 0}, false},
		{{10.01f, -0.5f, 0}, true},
	};
	for (const Case& test : cases) {
		Range range;
		physics::MaterialManager materials;
		materials.createCell(38, 0).soundTemplates = {"S_Impact"};
		range.world->enablePhysics(range.files, range.collisionTemplates,
			{[](float, float) { return 0.0f; }, [](float, float, physics::Vec3& normal) {
				 normal = {0, 1, 0};
				 return 0.0f;
			 }, {}, {}, {}},
			&materials);
		auto* bullet = range.templates.find("bullet");
		bullet->settings()["gravityModifier"] = "0";
		bullet->settings()["material"] = "38";
		for (int i = 0; i < 12; ++i) {
			range.world->tick(1.0f / 30.0f);
		}
		(void)range.world->takeSounds();
		CHECK(range.world->launchProjectile("bullet", {0, 0.005f, 10}, test.velocity));
		range.world->tick(1.0f / 30.0f);
		CHECK(range.world->impacts().size() == 1);
		int sounds = 0;
		for (const auto& sound : range.world->takeSounds()) {
			sounds += sound.sound == "S_Impact";
		}
		CHECK(sounds == (test.plays ? 1 : 0));
	}
}

TEST(GameWorld_ProjectileImpactUsesActiveViewDistance)
{
	struct Case {
		float distance;
		bool visible;
	};
	const Case cases[] = {{4.99f, true}, {5.0f, true}, {5.01f, false}};
	for (const Case& test : cases) {
		Range range;
		range.templates.registerType(6, "Decal");
		range.templates.create("Decal", "impact_decal")->settings()["decalTextureName"] = "test_decal";
		range.templates.registerType(7, "SpriteParticleSystem");
		auto* effect = range.templates.create("SpriteParticleSystem", "impact_effect");
		effect->settings()["textureName"] = "test_particle";
		effect->settings()["emitTime"] = "1";
		physics::MaterialManager materials;
		auto& cell = materials.createCell(38, 0);
		cell.soundTemplates = {"S_Impact"};
		cell.effectTemplates = {"impact_effect"};
		cell.decalTemplates = {"impact_decal"};
		range.world->enablePhysics(range.files, range.collisionTemplates,
			{[](float, float) { return 0.0f; }, [](float, float, physics::Vec3& normal) {
				 normal = {0, 1, 0};
				 return 0.0f;
			 }, {}, {}, {}},
			&materials);
		range.world->setImpactView({0, 0, 10}, 5);
		auto* bullet = range.templates.find("bullet");
		bullet->settings()["gravityModifier"] = "0";
		bullet->settings()["material"] = "38";
		for (int i = 0; i < 12; ++i) {
			range.world->tick(1.0f / 30.0f);
		}
		(void)range.world->takeSounds();
		CHECK(range.world->launchProjectile("bullet", {test.distance, 0.35f, 10}, {0, -20, 0}));
		range.world->tick(1.0f / 30.0f);
		CHECK(range.world->impacts().size() == 1);
		int sounds = 0;
		for (const auto& sound : range.world->takeSounds()) {
			sounds += sound.sound == "S_Impact";
		}
		CHECK(sounds == (test.visible ? 1 : 0));
		CHECK(range.world->effects().emitters() == (test.visible ? 1u : 0u));
		CHECK(range.world->effects().decals().size() == (test.visible ? 1u : 0u));
	}
}

TEST(GameWorld_ProjectileRicochetUsesMaterialCellSoundIndex)
{
	struct Case {
		physics::Vec3 velocity;
		float elasticity;
		bool ricochet;
	};
	const Case cases[] = {
		{{0, -20, 0}, 0.2f, false},
		{{150, -20, 0}, 0.2f, false},
		{{150, -20, 0}, 0.5f, true},
	};
	for (const Case& test : cases) {
		Range range;
		physics::MaterialManager materials;
		materials.define(0).elasticity = test.elasticity;
		materials.define(38).elasticity = test.elasticity;
		materials.createCell(38, 0).soundTemplates = {"S_Impact_Metal_Solid", "S_Impact_Ricochet01"};
		range.world->enablePhysics(range.files, range.collisionTemplates,
			{[](float, float) { return 0.0f; }, [](float, float, physics::Vec3& normal) {
				 normal = {0, 1, 0};
				 return 0.0f;
			 }, {}, {}, {}},
			&materials);
		auto* bullet = range.templates.find("bullet");
		bullet->settings()["gravityModifier"] = "0";
		bullet->settings()["material"] = "38";
		for (int i = 0; i < 12; ++i) {
			range.world->tick(1.0f / 30.0f);
			(void)range.world->takeSounds();
		}
		CHECK(range.world->launchProjectile("bullet", {0, 0.35f, 10}, test.velocity));
		range.world->tick(1.0f / 30.0f);
		int clangs = 0, ricochets = 0;
		for (const auto& sound : range.world->takeSounds()) {
			clangs += sound.sound == "S_Impact_Metal_Solid";
			ricochets += sound.sound == "S_Impact_Ricochet01";
		}
		CHECK(clangs == (test.ricochet ? 0 : 1));
		CHECK(ricochets == (test.ricochet ? 1 : 0));
	}
}

TEST(GameWorld_ProjectileImpactFallsBackToMaterialTemplate)
{
	struct Case {
		std::vector<std::string> specific;
		std::vector<std::string> fallback;
		const char* expected;
	};
	const Case cases[] = {
		{{"S_Impact_Specific", "S_Impact_SpecificRicochet"}, {"S_Impact_Default", "S_Impact_DefaultRicochet"},
			"S_Impact_SpecificRicochet"},
		{{"S_Impact_Specific"}, {"S_Impact_Default", "S_Impact_DefaultRicochet"}, "S_Impact_Specific"},
		{{}, {"S_Impact_Default", "S_Impact_DefaultRicochet"}, "S_Impact_DefaultRicochet"},
		{{}, {"S_Impact_Default"}, "S_Impact_Default"},
	};
	for (const Case& test : cases) {
		Range range;
		physics::MaterialManager materials;
		materials.define(17).elasticity = 0.5f;
		materials.define(38).elasticity = 0.5f;
		materials.createCell(38, 17).soundTemplates = test.specific;
		materials.createCell(38, 0).soundTemplates = test.fallback;
		physics::Ground ground;
		ground.height = [](float, float) { return 0.0f; };
		ground.heightAndNormal = [](float, float, physics::Vec3& normal) {
			normal = {0, 1, 0};
			return 0.0f;
		};
		ground.material = [](float, float) { return 17u; };
		range.world->enablePhysics(range.files, range.collisionTemplates, ground, &materials);
		auto* bullet = range.templates.find("bullet");
		bullet->settings()["gravityModifier"] = "0";
		bullet->settings()["material"] = "38";
		for (int i = 0; i < 12; ++i) {
			range.world->tick(1.0f / 30.0f);
			(void)range.world->takeSounds();
		}
		CHECK(range.world->launchProjectile("bullet", {0, 0.35f, 10}, {150, -20, 0}));
		range.world->tick(1.0f / 30.0f);
		int sounds = 0, expected = 0;
		for (const auto& sound : range.world->takeSounds()) {
			sounds += sound.sound.rfind("S_Impact_", 0) == 0;
			expected += sound.sound == test.expected;
		}
		CHECK(sounds == 1);
		CHECK(expected == 1);
	}
}

// Retail heightmap cells consist of two triangles along x+z=1. A saddle
// distinguishes this from the native heightAt bilinear interpolation.
// The physics' terrain query (0x006d2fc0): the cell's triangle (split along
// x + z = 1) gives the height and its face normal, as the raycast sees the
// ground, not the bilinear height or a normal from the neighbouring cells.
TEST(Heightmap_HeightAndNormalAreTheCellTriangles)
{
	Range range;
	terrain::Heightmap saddle(0, 0);
	saddle.setSize(2, 2); saddle.setScale({1, 1, 1}); saddle.setBitResolution(8);
	range.files.addMemoryFile("saddle2.raw", {0,0,0,2});
	CHECK(saddle.load(range.files, "saddle2.raw"));
	std::array<float, 3> n {};
	// The far triangle (h11 = 2): the raycast's 1.0 there, not bilinear 1.125.
	CHECK(std::fabs(saddle.heightAndNormal(0.25f, 0.25f, n) - 1.0f) < 0.0001f);
	CHECK(std::fabs(n[0] + 2 / 3.0f) < 0.0001f && std::fabs(n[1] - 1 / 3.0f) < 0.0001f && std::fabs(n[2] + 2 / 3.0f) < 0.0001f);
	// The near triangle is flat (h00 = h10 = h01 = 0).
	CHECK(std::fabs(saddle.heightAndNormal(-0.25f, -0.25f, n)) < 0.0001f);
	CHECK(n[0] == 0 && n[1] == 1 && n[2] == 0);
	// Outside: 0 and up.
	CHECK(saddle.heightAndNormal(5, 5, n) == 0 && n[1] == 1);
}

TEST(GameWorld_TerrainBlastRayHitsRidge)
{
	Range range;
	terrain::Heightmap ridge(0, 0);
	ridge.setSize(3, 3);
	ridge.setScale({1, 1, 1});
	ridge.setBitResolution(8);
	range.files.addMemoryFile("ridge.raw", {0,0,0, 0,2,0, 0,0,0});
	CHECK(ridge.load(range.files, "ridge.raw"));
	float fraction = 0;
	std::array<float, 3> n {};
	CHECK(ridge.raycast({-1,1,0}, {1,1,0}, fraction, n));
	CHECK(std::fabs(fraction - 0.25f) < 0.0001f);
	CHECK(ridge.raycast({1,1,0}, {-1,1,0}, fraction, n));
	CHECK(std::fabs(fraction - 0.25f) < 0.0001f);
	CHECK(ridge.raycast({-2,1,0}, {2,1,0}, fraction, n));
	CHECK(std::fabs(fraction - 0.375f) < 0.0001f);
	CHECK(!ridge.raycast({-1,3,0}, {1,3,0}, fraction, n));
	terrain::Heightmap saddle(0, 0);
	saddle.setSize(2, 2); saddle.setScale({1, 1, 1}); saddle.setBitResolution(8);
	range.files.addMemoryFile("saddle.raw", {0,0,0,2});
	CHECK(saddle.load(range.files, "saddle.raw"));
	CHECK(saddle.raycast({0.25f,4,0.25f}, {0.25f,-1,0.25f}, fraction, n));
	CHECK(std::fabs(fraction - 0.6f) < 0.0001f);
	CHECK(!saddle.raycast({0.25f,0,0.25f}, {0.25f,4,0.25f}, fraction, n));
	std::array<float, 3> snapped {};
	CHECK(saddle.raycast({0.25f,0,0.25f}, {0.25f,-1,0.25f}, fraction, n, &snapped));
	CHECK(fraction == 0 && std::fabs(snapped[1] - 1.0f) < 0.0001f);
	CHECK(std::fabs(saddle.heightAt(0.25f, 0.25f) - 1.125f) < 0.0001f);
	physics::Ground ground;
	ground.height = [&ridge](float x, float z) { return ridge.heightAt(x, z-15); };
	ground.heightAndNormal = [&ridge](float x, float z, physics::Vec3& out) { out = {0,1,0}; return ridge.heightAt(x, z-15); };
	ground.raycast = [&ridge](const physics::Vec3& a, const physics::Vec3& b, float& t, physics::Vec3& point, physics::Vec3& out) {
		std::array<float, 3> normal {}, hit {};
		if (!ridge.raycast({a.x,a.y,a.z-15}, {b.x,b.y,b.z-15}, t, normal, &hit)) return false;
		point = {hit[0], hit[1], hit[2]+15};
		out = {normal[0], normal[1], normal[2]}; return true;
	};
	range.world->enablePhysics(range.files, range.collisionTemplates, std::move(ground));
	auto* blast = range.templates.create("GenericProjectile", "blast");
	blast->components().push_back("DefaultDetonationComp");
	blast->settings()["detonation.explosionDamage"] = "100";
	blast->settings()["detonation.explosionMaterial"] = "69";
	const int bot = range.world->addPlayer("Bot", 1, true);
	CHECK(range.world->spawnSoldier(bot));
	game::GameWorld::PlayerInfo info;
	CHECK(range.world->playerInfo(bot, info));
	CHECK(range.world->detonate("blast", {0, 1, 14}));
	std::fprintf(stderr, "  ridge blast health=%.2f\n", range.world->hitPoints(info.soldier));
	CHECK(range.world->hitPoints(info.soldier) == 100);
	range.templates.find("bullet")->settings()["gravityModifier"] = "0";
	CHECK(range.world->launchProjectile("bullet", {0, 1, 14}, {0, 0, 180}));
	range.world->tick(1.0f / 30.0f);
	const auto& impacts = range.world->impacts();
	CHECK(!impacts.empty());
	if (!impacts.empty()) {
		std::fprintf(stderr, "  ridge projectile hit z=%.3f object=%u\n", impacts.back().point.z, impacts.back().object);
		CHECK(impacts.back().object == 0);
		CHECK(std::fabs(impacts.back().point.z - 14.5f) < 0.001f);
	}
}

// Retail drops blast damage at or below 0.1 after the material multiplier.
TEST(GameWorld_BlastThresholdUsesMaterialDamage)
{
	for (int amplify = 0; amplify < 2; ++amplify) {
		Range range;
		physics::MaterialManager materials;
		materials.createCell(69, 0).damageMod = amplify ? 4.0f : 0.25f;
		range.world->enablePhysics(range.files, range.collisionTemplates,
			{[](float, float) { return 0.0f; }, [](float, float, physics::Vec3& n) {
				n = {0, 1, 0}; return 0.0f;
			}}, &materials);
		auto* blast = range.templates.create("GenericProjectile", "blast");
		blast->components().push_back("DefaultDetonationComp");
		blast->settings()["detonation.explosionDamage"] = amplify ? "0.05" : "0.2";
		blast->settings()["detonation.explosionMaterial"] = "69";
		const int bot = range.world->addPlayer("Bot", 1, true);
		CHECK(range.world->spawnSoldier(bot));
		game::GameWorld::PlayerInfo info;
		CHECK(range.world->playerInfo(bot, info));
		CHECK(range.world->detonate("blast", info.position + physics::Vec3 {0, 1, 0}));
		const float hp = range.world->hitPoints(info.soldier);
		std::fprintf(stderr, "  material threshold amplify=%d health=%.3f\n", amplify, hp);
		CHECK(std::fabs(hp - (amplify ? 99.8f : 100.0f)) < 0.001f);
	}
}

TEST(GameWorld_BlastsFallOffFromTheSoldiersOrigin)
{
	// A bare detonation (DefaultDetonationComp) with 100 damage over 10 m:
	// measured to the soldier's physics origin (a metre over its feet), the
	// damage is full within 2 m and half at 6 m (0x005a8900, 0x005a61a0);
	// all three bones in sight (0x005a7530). With the default material -1
	// it does nothing; an EMP hurts no one.
	Range range;
	world::ObjectTemplate* blast = range.templates.create("GenericProjectile", "blast");
	blast->components().push_back("DefaultDetonationComp");
	blast->settings()["detonation.explosionDamage"] = "100";
	blast->settings()["detonation.explosionMaterial"] = "69";
	world::ObjectTemplate* dud = range.templates.create("GenericProjectile", "dud");
	dud->components().push_back("DefaultDetonationComp");
	world::ObjectTemplate* emp = range.templates.create("GenericProjectile", "emp");
	emp->components().push_back("DefaultDetonationComp");
	emp->settings()["detonation.isEMPWeapon"] = "1";
	emp->settings()["detonation.explosionMaterial"] = "0";
	const int bot = range.world->addPlayer("Bot", 1, true);
	CHECK(range.world->spawnSoldier(bot));
	game::GameWorld::PlayerInfo info;
	range.world->playerInfo(bot, info);
	const physics::Vec3 origin = info.position + physics::Vec3 {0, 1, 0};
	CHECK(range.world->detonate("dud", origin) && range.world->hitPoints(info.soldier) == 100);
	CHECK(range.world->detonate("emp", origin) && range.world->hitPoints(info.soldier) == 100);
	CHECK(!range.world->detonate("bullet", origin));
	CHECK(range.world->detonate("blast", origin + physics::Vec3 {6, 0, 0}));
	CHECK(std::fabs(range.world->hitPoints(info.soldier) - 50) < 0.01f);
	CHECK(range.world->detonate("blast", origin + physics::Vec3 {0, 0, 11})); // out of reach
	CHECK(std::fabs(range.world->hitPoints(info.soldier) - 50) < 0.01f);
	CHECK(range.world->detonate("blast", origin + physics::Vec3 {0, 0, 1.5f}));
	CHECK(range.world->playerInfo(bot, info) && !info.alive);
}

TEST(GameWorld_WeaponSwitching)
{
	// A kit with a knife (slot 1), a handgun (2) and the rifle (3): the
	// soldier holds the rifle, switches to the handgun and back, and each
	// keeps its own magazine.
	Range range;
	range.templates.registerType(6, "Kit");
	world::ObjectTemplate* handgun = range.templates.create("GenericFireArm", "eu_handgun");
	handgun->settings()["itemIndex"] = "2";
	handgun->settings()["projectileTemplate"] = "bullet";
	handgun->settings()["ammo.magSize"] = "12";
	handgun->settings()["fire.roundsPerMinute"] = "300";
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	range.templates.create("GenericFireArm", "knife")->settings()["itemIndex"] = "1";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	for (const char* item : {"knife", "eu_handgun", "eu_ar_rifle"}) {
		kit->children().push_back({item, {}, {}});
	}
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const auto held = [&] { return range.objects.find(range.world->playerWeaponObject())->objectTemplate()->name(); };
	CHECK(held() == "eu_ar_rifle" && range.world->playerWeapon()->roundsInMag() == 30);
	// Fire two rounds of the rifle, then take the handgun.
	game::SoldierInput input;
	input.fire = true;
	input.aimPitch = 30; // over the bot's head: nothing to hit
	for (int i = 0; i < 4; ++i) {
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
	}
	const int rifleRounds = range.world->playerWeapon()->roundsInMag();
	CHECK(rifleRounds < 30);
	input = {};
	input.selectItem = 2;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	CHECK(held() == "eu_handgun" && range.world->playerWeapon()->roundsInMag() == 12);
	input.selectItem = 0;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	input.selectItem = 3;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	CHECK(held() == "eu_ar_rifle" && range.world->playerWeapon()->roundsInMag() == rifleRounds);
}

TEST(GameWorld_ActiveCamouflageCanBeSelected)
{
	Range range;
	range.templates.registerType(6, "Kit");
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	world::ObjectTemplate* camo = range.templates.create("GenericFireArm", "Unl_Active_Camo");
	camo->components().push_back("CamouflageAmmoComp");
	for (const auto& [key, value] : {std::pair<const char*, const char*> {"itemIndex", "5"}, {"altItemIndex", "6"},
			 {"ammo.nrOfMags", "-1"}, {"ammo.magSize", "-1"}, {"ammo.reloadTime", "0.7"}, {"ammo.autoReload", "1"},
			 {"ammo.instantReloadOnEnable", "1"}, {"delayToUse", "1.1"}, {"fire.addFireRate", "2"},
			 {"heatAddWhenFire", "0.005"}, {"coolDownPerSec", "0.08"}, {"overheatPenalty", "1.5"}, {"ammo.minimumTimeUntilReload", "0.5"},
			 {"ammo.reloadWithoutPlayer", "1"}}) {
		camo->settings()[key] = value;
	}
	range.templates.create("GenericFireArm", "knife")->settings()["itemIndex"] = "1";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	for (const char* item : {"knife", "eu_ar_rifle", "Unl_Active_Camo"}) {
		kit->children().push_back({item, {}, {}});
	}
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const auto held = [&] { return range.objects.find(range.world->playerWeaponObject())->objectTemplate()->name(); };
	const auto press = [&](int key, bool fire = false) {
		game::SoldierInput input;
		input.selectItem = key;
		input.fire = fire;
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		input.selectItem = 0;
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
	};
	CHECK(held() == "eu_ar_rifle");
	press(5);
	CHECK(held() == "Unl_Active_Camo");
	for (int i = 0; i < 60; ++i) { // cloaked, trigger down
		game::SoldierInput fire;
		fire.fire = true;
		range.world->setPlayerInput(fire);
		range.world->tick(1 / 30.0f);
	}
	press(3);
	CHECK(held() == "eu_ar_rifle");
	press(5);
	CHECK(held() == "Unl_Active_Camo");
	// The wheel (c_PIToggleWeapon) walks the slots and wraps past the camouflage.
	game::SoldierInput wheel;
	wheel.toggleWeapon = true;
	range.world->setPlayerInput(wheel);
	range.world->tick(1 / 30.0f);
	CHECK(held() == "knife");
	wheel.toggleWeapon = false;
	range.world->setPlayerInput(wheel);
	range.world->tick(1 / 30.0f);
	for (int i = 0; i < 2; ++i) { // knife -> rifle -> camouflage
		wheel.toggleWeapon = true;
		range.world->setPlayerInput(wheel);
		range.world->tick(1 / 30.0f);
		wheel.toggleWeapon = false;
		range.world->setPlayerInput(wheel);
		range.world->tick(1 / 30.0f);
	}
	CHECK(held() == "Unl_Active_Camo");
}

TEST(GameWorld_UnlockAllAppliesOnlyTheChosenSelection)
{
	// With every unlock owned, the kit build still applies the chosen masks (0x00570ab0): mine (branch 0
	// level 0) and camouflage (branch 1 level 2) share slots 5/6, so the unchosen smoke shotgun must not
	// take slot 6 from the camouflage.
	Range range;
	range.templates.registerType(6, "Kit");
	range.templates.registerType(7, "ItemContainer");
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	range.templates.create("GenericFireArm", "knife")->settings()["itemIndex"] = "1";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	for (const char* item : {"knife", "eu_ar_rifle"}) {
		kit->children().push_back({item, {}, {}});
	}
	struct Unlock { const char* container; const char* item; const char* level; const char* branch; };
	for (const Unlock& u : {Unlock {"UnlockEU_Sni0", "Unl_Mine", "0", "UB_First"}, {"UnlockEU_Sni2", "EU_Smk", "2", "UB_First"},
			 {"UnlockEU_SpecOp2", "Unl_Active_Camo", "2", "UB_Second"}}) {
		world::ObjectTemplate* gun = range.templates.create("GenericFireArm", u.item);
		gun->settings()["itemIndex"] = "5";
		gun->settings()["altItemIndex"] = "6";
		world::ObjectTemplate* container = range.templates.create("ItemContainer", u.container);
		container->children().push_back({u.item, {}, {}});
		container->settings()["unlockLevel"] = u.level;
		container->settings()["unlockBranch"] = u.branch;
		kit->children().push_back({u.container, {}, {}});
	}
	game::GameLogic logic;
	logic.team(2).kits = {{"EU_Assault", "us_light_soldier", ""}};
	CHECK(range.world->joinPlayer(2) >= 0);
	range.world->setKitUnlockSelection(range.world->localPlayer(), logic, 0, {1, 4, 0, 0});
	CHECK(range.world->spawnPlayer(2) != nullptr);
	game::GameWorld::PlayerInfo info;
	CHECK(range.world->playerInfo(range.world->localPlayer(), info));
	std::string at5, at6;
	for (const auto& [slot, name] : info.carried) {
		if (slot == 5) at5 = name;
		if (slot == 6) at6 = name;
	}
	CHECK(at5 == "Unl_Mine" && at6 == "Unl_Active_Camo");
}

TEST(GameWorld_ProfileAutoReload)
{
	Range range;
	range.templates.registerType(6, "Kit");
	world::ObjectTemplate* rifle = range.templates.find("eu_ar_rifle");
	rifle->settings()["itemIndex"] = "3";
	rifle->settings()["ammo.magSize"] = "1";
	rifle->settings()["ammo.nrOfMags"] = "2";
	rifle->settings()["ammo.reloadTime"] = "0.1";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	CHECK(range.world->spawnPlayer(2) != nullptr);
	range.world->autoReload = true;
	const int mags = range.world->playerWeapon()->magsLeft();

	game::SoldierInput fire;
	fire.fire = true;
	range.world->setPlayerInput(fire);
	range.world->tick(1 / 30.0f); // last round
	CHECK(range.world->playerWeapon()->roundsInMag() == 0);
	range.world->setPlayerInput({}); // releasing immediately still reloads, once the round's cycle is over (0x005f37f0)
	for (int i = 0; i < 10 && !range.world->playerWeapon()->reloading(); ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->playerWeapon()->reloading());
	for (int i = 0; i < 8; ++i) range.world->tick(1 / 30.0f);
	CHECK(!range.world->playerWeapon()->reloading());
	CHECK(range.world->playerWeapon()->roundsInMag() == 1);
	CHECK(range.world->playerWeapon()->magsLeft() == mags - 1);

	// With no spare magazine, a held trigger cannot restart reloads per tick.
	game::SoldierInput held;
	held.fire = true;
	range.world->setPlayerInput(held);
	range.world->tick(1 / 30.0f);
	CHECK(range.world->playerWeapon()->roundsInMag() == 0);
	for (int i = 0; i < 30; ++i) range.world->tick(1 / 30.0f);
	CHECK(!range.world->playerWeapon()->reloading());
	CHECK(range.world->playerWeapon()->roundsInMag() == 0);

	// Negative reserve counts mean unlimited magazines, not no ammunition.
	Range infinite;
	auto* unlimited = infinite.templates.find("eu_ar_rifle");
	unlimited->settings()["ammo.magSize"] = "1";
	unlimited->settings()["ammo.nrOfMags"] = "-1";
	unlimited->settings()["ammo.reloadTime"] = "0.1";
	CHECK(infinite.world->spawnPlayer(2) != nullptr);
	infinite.world->autoReload = true;
	infinite.world->setPlayerInput(fire);
	infinite.world->tick(1 / 30.0f);
	infinite.world->setPlayerInput({});
	for (int i = 0; i < 12; ++i) infinite.world->tick(1 / 30.0f);
	CHECK(infinite.world->playerWeapon()->roundsInMag() == 1);
	CHECK(infinite.world->playerWeapon()->magsLeft() < 0);
}

TEST(GameWorld_GadgetsHealAndResupply)
{
	// unl_hub_medic: thrown out (slot 4), it heals the team round it, 3 per
	// cent of their maximum a second within 4 m (0x005d8ac0 -> 0x00655a00);
	// a second one replaces the first. An ammo hub hands out magazines,
	// strength per cent of the whole load a second (0x005f5110).
	Range range;
	range.templates.registerType(6, "Kit");
	for (const char* name : {"unl_hub_medic", "unl_hub_ammo"}) {
		world::ObjectTemplate* hub = range.templates.create("GenericFireArm", name);
		const bool ammo = std::string(name) == "unl_hub_ammo";
		hub->settings()["itemIndex"] = ammo ? "5" : "4";
		hub->settings()["projectileTemplate"] = std::string(name) + "_stationary";
		hub->settings()["ammo.replenishingType"] = ammo ? "RTAmmo" : "RTHeal";
		hub->settings()["ammo.abilityRadius"] = "4";
		hub->settings()["ammo.abilityStrength"] = ammo ? "20" : "3";
		hub->settings()["ammo.magSize"] = "1";
		hub->settings()["fire.roundsPerMinute"] = "60";
		range.templates.create("GenericProjectile", std::string(name) + "_stationary")->settings()["armor.maxHitPoints"] = "100";
	}
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	range.templates.find("eu_ar_rifle")->settings()["ammo.nrOfMags"] = "5";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	for (const char* item : {"eu_ar_rifle", "unl_hub_medic", "unl_hub_ammo"}) {
		kit->children().push_back({item, {}, {}});
	}
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const uint32_t soldier = range.world->playerObject();
	range.world->setHitPoints(soldier, 40);
	const auto press = [&](game::SoldierInput input) {
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		range.world->setPlayerInput({});
		range.world->tick(1 / 30.0f);
	};
	game::SoldierInput take;
	take.selectItem = 4;
	press(take);
	game::SoldierInput fire;
	fire.fire = true;
	press(fire);
	CHECK(range.world->supplyObjects().size() == 1);
	// The rifle in hand: only the thrown hub heals.
	game::SoldierInput rifle;
	rifle.selectItem = 3;
	press(rifle);
	const float before = range.world->hitPoints(soldier);
	for (int i = 0; i < 60; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(std::abs(range.world->hitPoints(soldier) - (before + 6)) < 0.5f); // 2 s at 3 a second
	// The hub in hand heals round its holder as well (0x005d8740), its
	// ammo's update run twice a tick in hand (0x005c58a0): 9 a second with
	// the thrown one.
	press(take);
	const float holding = range.world->hitPoints(soldier);
	for (int i = 0; i < 30; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(std::abs(range.world->hitPoints(soldier) - (holding + 9)) < 0.5f);
	// Another throw replaces the hub.
	for (int i = 0; i < 40; ++i) {
		range.world->tick(1 / 30.0f);
	}
	press(fire);
	CHECK(range.world->supplyObjects().size() == 1);

	// Ammo: empty a magazine (into the air) and reload, then throw an ammo
	// hub (20 strength: a fifth of the five magazines a second) to get it back.
	press(rifle);
	const int magsBefore = range.world->playerWeapon()->magsLeft();
	game::SoldierInput spray;
	spray.fire = true;
	spray.aimPitch = 45;
	range.world->setPlayerInput(spray);
	for (int i = 0; i < 30 * 6 && range.world->playerWeapon()->roundsInMag() > 0; ++i) {
		range.world->tick(1 / 30.0f);
	}
	range.world->setPlayerInput({});
	// The rifle has no ammo.autoReload: c_PIReload takes the next magazine.
	game::SoldierInput reload;
	reload.reload = true;
	press(reload);
	for (int i = 0; i < 30 * 3 && range.world->playerWeapon()->reloading(); ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->playerWeapon()->magsLeft() == magsBefore - 1);
	take.selectItem = 5;
	press(take);
	press(fire);
	CHECK(range.world->supplyObjects().size() == 2); // the medic hub stays
	press(rifle);
	for (int i = 0; i < 10; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->playerWeapon()->magsLeft() == magsBefore - 1); // not whole yet
	for (int i = 0; i < 30; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->playerWeapon()->magsLeft() == magsBefore);
}

TEST(GameWorld_AbilityBattery)
{
	// The medic hub in hand heals only while its holder's battery holds
	// abilityDrain / 30 (0x005d8ac0), each target treated taking that much
	// (0x00586310); the battery starts empty with a fresh kit and fills by
	// the kit's abilityRestoreRate a second up to 1 (0x0058d350). An
	// unlock's increasedRepairAbility scales the strength (0x005d7a40).
	Range range;
	range.templates.registerType(6, "Kit");
	range.templates.registerType(7, "ItemContainer");
	world::ObjectTemplate* hub = range.templates.create("GenericFireArm", "unl_hub_medic");
	hub->settings()["itemIndex"] = "4";
	hub->settings()["ammo.replenishingType"] = "RTHeal";
	hub->settings()["ammo.abilityRadius"] = "4";
	hub->settings()["ammo.abilityStrength"] = "3";
	hub->settings()["ammo.abilityDrain"] = "0.5";
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->settings()["abilityRestoreRate"] = "0.1";
	for (const char* item : {"eu_ar_rifle", "unl_hub_medic"}) {
		kit->children().push_back({item, {}, {}});
	}
	world::ObjectTemplate* unlock = range.templates.create("ItemContainer", "UnlockEU_AssaultMedic1");
	unlock->settings()["ability.increasedRepairAbility"] = "1.5";
	kit->children().push_back({"UnlockEU_AssaultMedic1", {}, {}});
	range.world->localPlayerUnlocks = {"UnlockEU_AssaultMedic1"};
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const int me = range.world->localPlayer();
	game::GameWorld::PlayerInfo info;
	CHECK(range.world->playerInfo(me, info) && info.battery == 0);
	const uint32_t soldier = range.world->playerObject();
	game::SoldierInput take;
	take.selectItem = 4;
	range.world->setPlayerInput(take);
	range.world->tick(1 / 30.0f);
	range.world->setPlayerInput({});
	const auto run = [&](float seconds) {
		for (int i = 0; i < static_cast<int>(seconds * 30 + 0.5f); ++i) {
			range.world->tick(1 / 30.0f);
		}
	};
	// Nobody to treat: the battery only fills, a tenth a second.
	run(1);
	CHECK(range.world->playerInfo(me, info) && std::abs(info.battery - 0.1f) < 0.01f);
	// Charged: the ammo's update runs twice a tick in hand (0x005c58a0), so
	// 2 x 3 x 1.5 per cent a second, the battery down 2 x 0.5 - 0.1 a second.
	// (The scan lists a hurt soldier at its next turn: let it come.)
	range.world->setHitPoints(soldier, 40);
	run(1.1f);
	range.world->setHitPoints(soldier, 40);
	range.world->setBattery(me, 1);
	run(0.5f);
	CHECK(std::abs(range.world->hitPoints(soldier) - 44.5f) < 0.3f);
	CHECK(range.world->playerInfo(me, info) && std::abs(info.battery - 0.55f) < 0.02f);
	// Flat: a tick's treatment only now and then, as the battery creeps
	// over 0.5 / 30 (a fifth of the time).
	range.world->setBattery(me, 0);
	const float flat = range.world->hitPoints(soldier);
	run(1);
	CHECK(range.world->hitPoints(soldier) - flat > 0.5f && range.world->hitPoints(soldier) - flat < 1.3f);
}

TEST(GameWorld_AbilityBarTargetsAndGifts)
{
	// The ability bar's inputs (0x007c3af0): the medic hub in hand treats
	// its holder (a soldier of his team): the target's armour share, the
	// comp working, the battery; the heal stamps the giver (0x004bc410:
	// slot 0x258 (tick, 1, 0)).
	Range range;
	range.templates.registerType(6, "Kit");
	world::ObjectTemplate* hub = range.templates.create("GenericFireArm", "unl_hub_medic");
	hub->settings()["itemIndex"] = "4";
	hub->settings()["ammo.replenishingType"] = "RTHeal";
	hub->settings()["ammo.abilityRadius"] = "4";
	hub->settings()["ammo.abilityStrength"] = "3";
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->components().push_back("Ability");
	kit->settings()["ability.hasHealingAbility"] = "1";
	for (const char* item : {"eu_ar_rifle", "unl_hub_medic"}) {
		kit->children().push_back({item, {}, {}});
	}
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const int me = range.world->localPlayer();
	const uint32_t soldier = range.world->playerObject();
	game::GameWorld::AbilityBarInfo info;
	CHECK(range.world->abilityBar(me, info) && info.alive && info.kitAbility && info.kitHealing && !info.kitAmmo);
	CHECK(info.replenishingType == 3 && !info.healFlag); // the rifle
	game::SoldierInput take;
	take.selectItem = 4;
	range.world->setPlayerInput(take);
	range.world->tick(1 / 30.0f);
	range.world->setPlayerInput({});
	// At full health nothing is a target (0x004cc380 wants hit points below
	// the maximum), so the list is empty and the HUD's sound silent (0x005d7e90).
	for (int i = 0; i < 10; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->abilityBar(me, info) && info.replenishingType == 0 && info.targets.empty() && !info.active);
	// Hurt, the next scan (one a second while the list is empty) lists him.
	range.world->setHitPoints(soldier, 40);
	for (int i = 0; i < 35; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->abilityBar(me, info) && info.replenishingType == 0 && info.active);
	// Healed since: the hub in hand treats twice a tick (0x005c58a0), at most 7 in 35 ticks.
	CHECK(info.targets.size() == 1 && info.targets[0] > 0.4f && info.targets[0] < 0.47f);
	CHECK(info.healFlag && !info.repairFlag && info.sinceHeal == 0);
	menu::AbilityBar bar;
	CHECK(bar.update(info, false).show && bar.out().sound == 0);
	// Full again, the scan still holds him, but the HUD clears immediately.
	range.world->setHitPoints(soldier, 100);
	CHECK(range.world->abilityBar(me, info) && info.targets.size() == 1);
	CHECK(!bar.update(info, false).show && bar.out().sound == -1);
	for (int i = 0; i < 10; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->abilityBar(me, info) && info.active && info.targets.size() == 1);
	for (int i = 0; i < 70; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->abilityBar(me, info) && info.targets.empty() && !info.active);
	// Put away, the hub treats no more: the flag stays, the ticks run on.
	game::SoldierInput rifle;
	rifle.selectItem = 3;
	range.world->setPlayerInput(rifle);
	range.world->tick(1 / 30.0f);
	range.world->setPlayerInput({});
	for (int i = 0; i < 20; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->abilityBar(me, info) && info.replenishingType == 3 && info.targets.empty());
	CHECK(info.healFlag && info.sinceHeal >= 15);
}

TEST(GameWorld_HealedSoldierIsStampedAsReceiving)
{
	// 0x00655460: a heal raising a soldier's hit points past their old
	// ceiling stamps his player as receiving (slot 0x258(now, 0, 0)), what
	// 0x007a1c30 plays S_Heal by; the medic healing himself too stays the giver.
	Range range;
	range.templates.registerType(6, "Kit");
	world::ObjectTemplate* hub = range.templates.create("GenericFireArm", "unl_hub_medic");
	hub->settings()["itemIndex"] = "4";
	hub->settings()["ammo.replenishingType"] = "RTHeal";
	hub->settings()["ammo.abilityRadius"] = "8";
	hub->settings()["ammo.abilityStrength"] = "3";
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->components().push_back("Ability");
	kit->settings()["ability.hasHealingAbility"] = "1";
	for (const char* item : {"eu_ar_rifle", "unl_hub_medic"}) {
		kit->children().push_back({item, {}, {}});
	}
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const int me = range.world->localPlayer();
	const uint32_t mine = range.world->playerObject();
	const int ally = range.world->addPlayer("Ally", 2, true);
	CHECK(range.world->spawnSoldier(ally));
	game::GameWorld::PlayerInfo allyInfo;
	CHECK(range.world->playerInfo(ally, allyInfo));
	game::GameWorld::AbilityBarInfo info;
	CHECK(range.world->abilityBar(ally, info) && info.sinceHeal < 0); // nothing yet
	range.world->setHitPoints(mine, 40);
	range.world->setHitPoints(allyInfo.soldier, 40);
	game::SoldierInput take;
	take.selectItem = 4;
	range.world->setPlayerInput(take);
	range.world->tick(1 / 30.0f);
	range.world->setPlayerInput({});
	for (int i = 0; i < 60; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->hitPoints(allyInfo.soldier) > 40);
	CHECK(range.world->abilityBar(ally, info) && !info.healFlag && !info.repairFlag);
	CHECK(info.sinceHeal >= 0 && info.sinceHeal < 15);
	CHECK(menu::receivedSounds(info, false, false) == 1);
	CHECK(range.world->abilityBar(me, info) && info.healFlag && (menu::receivedSounds(info, false, false) & 1) == 0);
	// Full again, the stamp ages out.
	range.world->setHitPoints(allyInfo.soldier, 100);
	for (int i = 0; i < 80; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->abilityBar(ally, info) && info.sinceHeal >= 15 && menu::receivedSounds(info, false, false) == 0);
}

TEST(GameWorld_OvershootingHealDoesNotStamp)
{
	// 0x00655a00 hands the setter 0x00655460 hp + pct x 0.01 x max
	// unclamped; it stamps only when ceil(hp) < v <= max, then clamps. The
	// heal that would pass the maximum fills him up without the stamp.
	Range range;
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const int ally = range.world->addPlayer("Ally", 2, true);
	CHECK(range.world->spawnSoldier(ally));
	game::GameWorld::PlayerInfo allyInfo;
	CHECK(range.world->playerInfo(ally, allyInfo));
	const uint32_t soldier = allyInfo.soldier;
	game::GameWorld::AbilityBarInfo info;
	range.world->setHitPoints(soldier, 95);
	CHECK(range.world->repair(soldier, 10)); // 105: past the maximum
	CHECK(range.world->hitPoints(soldier) == 100);
	CHECK(range.world->abilityBar(ally, info) && info.sinceHeal < 0);
	range.world->setHitPoints(soldier, 90);
	CHECK(range.world->repair(soldier, 10)); // exactly the maximum
	CHECK(range.world->hitPoints(soldier) == 100);
	CHECK(range.world->abilityBar(ally, info) && info.sinceHeal == 0);
	for (int i = 0; i < 20; ++i) {
		range.world->tick(1 / 30.0f);
	}
	range.world->setHitPoints(soldier, 50);
	CHECK(range.world->repair(soldier, 10)); // under it
	CHECK(range.world->hitPoints(soldier) == 60);
	CHECK(range.world->abilityBar(ally, info) && info.sinceHeal == 0);
}

TEST(ReceivedSounds_HealRepairAndAmmo)
{
	// 0x007a1c30: received (flags clear) within 15 ticks; bits 0 heal,
	// 1 repair, 2 ammo.
	game::GameWorld::AbilityBarInfo info;
	CHECK(menu::receivedSounds(info, false, false) == 0); // no stamps
	info.sinceHeal = 0;
	CHECK(menu::receivedSounds(info, false, false) == 1 && menu::receivedSounds(info, true, false) == 1);
	info.sinceHeal = 14;
	CHECK(menu::receivedSounds(info, false, false) == 1);
	info.sinceHeal = 15;
	CHECK(menu::receivedSounds(info, false, false) == 0);
	info.sinceHeal = 3;
	info.repairFlag = true; // the crew of a mended vehicle
	CHECK(menu::receivedSounds(info, true, false) == 2 && menu::receivedSounds(info, false, false) == 0);
	info.healFlag = true; // he gave it
	CHECK(menu::receivedSounds(info, true, false) == 0);
	// Ammo: alongside the heal, not in the frame he got in or out.
	info = {};
	info.sinceAmmo = 2;
	info.sinceHeal = 2;
	CHECK(menu::receivedSounds(info, false, false) == (1 | 4));
	CHECK(menu::receivedSounds(info, false, true) == 1);
	info.ammoFlag = true; // he gave it
	CHECK(menu::receivedSounds(info, false, false) == 1);
	info.ammoFlag = false;
	info.sinceAmmo = 15;
	CHECK(menu::receivedSounds(info, false, false) == 1);
}

TEST(GameWorld_RearmedSoldierIsStampedAsReceiving)
{
	// 0x004bd5f0: the ammo kit in hand rearms its holder; the target's
	// player is stamped last (0x004bd700, slot 0x260(now, 0)), so the
	// giver rearming himself hears his kit's ammoSound, not the bar's.
	Range range;
	range.templates.registerType(6, "Kit");
	world::ObjectTemplate* hub = range.templates.create("GenericFireArm", "unl_hub_ammo");
	hub->settings()["itemIndex"] = "4";
	hub->settings()["ammo.replenishingType"] = "RTAmmo";
	hub->settings()["ammo.abilityRadius"] = "4";
	hub->settings()["ammo.abilityStrength"] = "20";
	hub->settings()["ammo.magSize"] = "1";
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	range.templates.find("eu_ar_rifle")->settings()["ammo.nrOfMags"] = "5";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->components().push_back("Ability");
	kit->settings()["ability.hasAmmoAbility"] = "1";
	for (const char* item : {"eu_ar_rifle", "unl_hub_ammo"}) {
		kit->children().push_back({item, {}, {}});
	}
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const int me = range.world->localPlayer();
	const auto press = [&](game::SoldierInput input) {
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		range.world->setPlayerInput({});
		range.world->tick(1 / 30.0f);
	};
	// A magazine spent and reloaded.
	game::SoldierInput rifle;
	rifle.selectItem = 3;
	press(rifle);
	const int full = range.world->playerWeapon()->magsLeft();
	game::SoldierInput spray;
	spray.fire = true;
	spray.aimPitch = 45;
	range.world->setPlayerInput(spray);
	for (int i = 0; i < 30 * 6 && range.world->playerWeapon()->roundsInMag() > 0; ++i) {
		range.world->tick(1 / 30.0f);
	}
	range.world->setPlayerInput({});
	game::SoldierInput reload;
	reload.reload = true;
	press(reload);
	for (int i = 0; i < 30 * 3 && range.world->playerWeapon()->reloading(); ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->playerWeapon()->magsLeft() == full - 1);
	game::GameWorld::AbilityBarInfo info;
	CHECK(range.world->abilityBar(me, info) && info.sinceAmmo < 0);
	game::SoldierInput take;
	take.selectItem = 4;
	press(take);
	menu::AbilityBar bar;
	CHECK(range.world->abilityBar(me, info) && info.active);
	// 0x00588ba0: four of the rifle's five magazines, all of the hub's.
	CHECK(info.targets.size() == 1 && std::fabs(info.targets[0] - 13 / 15.0f) < 1e-4f);
	CHECK(bar.update(info, false).show && bar.out().bar < 1);
	for (int i = 0; i < 6; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->abilityBar(me, info) && !info.ammoFlag && info.sinceAmmo >= 0 && info.sinceAmmo < 15);
	CHECK((menu::receivedSounds(info, false, false) & 4) != 0);
	// The sound stamp arrives while refill credit is building. Wait for
	// the missing magazine to be restored while keeping the hub equipped.
	for (int i = 0; i < 150; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->abilityBar(me, info) && info.active && info.targets.size() == 1);
	CHECK(!bar.update(info, false).show && bar.out().sound == -1);
}

TEST(GameWorld_ReplenishNoticeIsTheHudsLineOfItsKind)
{
	// 0x00759bf0 case 10: the replenish message's kinds (0x0075ae91..0x0075b041).
	CHECK(std::string(game::GameWorld::replenishNotice(0)) == "HUD_HUD_REPLENISH_GOT_HEALING_POINT");
	CHECK(std::string(game::GameWorld::replenishNotice(1)) == "HUD_HUD_REPLENISH_GOT_REPAIR_POINT");
	CHECK(std::string(game::GameWorld::replenishNotice(2)) == "HUD_HUD_REPLENISH_GOT_AMMO_POINT");
	CHECK(std::string(game::GameWorld::replenishNotice(3)) == "HUD_HUD_REPLENISH_DRIVER");
	CHECK(std::string(game::GameWorld::replenishNotice(4)) == "HUD_HUD_REPLENISH_REVIVE_SCORE");
	CHECK(game::GameWorld::replenishNotice(5) == nullptr && game::GameWorld::replenishNotice(-1) == nullptr);
}

TEST(GameWorld_GiversEarnReplenishPoints)
{
	// A hub in hand gives a point (PlayerHealPoint, or PlayerGiveAmmoPoint for ammo, with the giver and
	// the target's object, which scoringCommon.py answers with sendGameEvent(player, 10,
	// kind)) for each limit's worth given to a teammate (0x004bc410, 0x004bd5f0): per cent
	// of the target's maximum hit points healed, or of its magazines refilled. Not for
	// himself, and not for the enemy. (Only the heal is driven here: an ammo point needs a
	// teammate with a spent magazine and a second controllable giver.)
	Range range;
	range.templates.registerType(6, "Kit");
	for (const char* name : {"unl_hub_medic", "unl_hub_ammo"}) {
		world::ObjectTemplate* hub = range.templates.create("GenericFireArm", name);
		const bool ammo = std::string(name) == "unl_hub_ammo";
		hub->settings()["itemIndex"] = ammo ? "5" : "4";
		hub->settings()["ammo.replenishingType"] = ammo ? "RTAmmo" : "RTHeal";
		hub->settings()["ammo.abilityRadius"] = "8";
		hub->settings()["ammo.abilityStrength"] = ammo ? "20" : "3";
	}
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	range.templates.find("eu_ar_rifle")->settings()["ammo.nrOfMags"] = "5";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->components().push_back("Ability");
	kit->settings()["ability.hasHealingAbility"] = "1";
	for (const char* item : {"eu_ar_rifle", "unl_hub_medic", "unl_hub_ammo"}) {
		kit->children().push_back({item, {}, {}});
	}
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const int me = range.world->localPlayer();
	const uint32_t mine = range.world->playerObject();
	const int ally = range.world->addPlayer("Ally", 2, true);
	const int enemy = range.world->addPlayer("Enemy", 1, true);
	CHECK(range.world->spawnSoldier(ally) && range.world->spawnSoldier(enemy));
	game::GameWorld::PlayerInfo allyInfo, enemyInfo;
	CHECK(range.world->playerInfo(ally, allyInfo) && range.world->playerInfo(enemy, enemyInfo));
	const auto distance = [&](uint32_t a, uint32_t b) {
		const world::Vec3 p = range.world->objects().find(a)->position(), q = range.world->objects().find(b)->position();
		return std::sqrt((p.x - q.x) * (p.x - q.x) + (p.y - q.y) * (p.y - q.y) + (p.z - q.z) * (p.z - q.z));
	};
	CHECK(distance(mine, allyInfo.soldier) < 6.0f);
	std::vector<std::pair<std::string, game::ScriptArgs>> raised;
	range.world->setEventSink([&](const std::string& event, const game::ScriptArgs& args) { raised.push_back({event, args}); });
	range.world->setReplenishLimits(5, 5, 5);
	const auto points = [&](const char* event) {
		std::vector<game::ScriptArgs> found;
		for (const auto& [name, args] : raised) {
			if (name == event) {
				found.push_back(args);
			}
		}
		return found;
	};
	const auto hold = [&](int item, int ticks) {
		game::SoldierInput take;
		take.selectItem = item;
		range.world->setPlayerInput(take);
		range.world->tick(1 / 30.0f);
		range.world->setPlayerInput({});
		for (int i = 0; i < ticks; ++i) {
			range.world->tick(1 / 30.0f);
		}
	};
	// Heal: the three hurt, only the ally's healing counts.
	for (const uint32_t soldier : {mine, allyInfo.soldier, enemyInfo.soldier}) {
		range.world->setHitPoints(soldier, 40);
	}
	hold(4, 150);
	const auto heals = points("PlayerHealPoint");
	CHECK(!heals.empty());
	for (const game::ScriptArgs& args : heals) {
		CHECK(args.size() == 2 && args[0].kind == game::ScriptValue::Kind::Player && args[0].i == me);
		CHECK(args[1].kind == game::ScriptValue::Kind::Object && args[1].i == allyInfo.soldier);
	}
	CHECK(range.world->hitPoints(mine) > 40 && range.world->hitPoints(enemyInfo.soldier) <= 40.01f);
	// A limit above all that is given: no point.
	raised.clear();
	range.world->setReplenishLimits(1000, 1000, 1000);
	range.world->setHitPoints(allyInfo.soldier, 40);
	hold(4, 150);
	CHECK(points("PlayerHealPoint").empty());
	// Nobody but the giver healed (a full ally, no point on himself).
	range.world->setReplenishLimits(5, 5, 5);
	range.world->setHitPoints(allyInfo.soldier, 100);
	range.world->setHitPoints(mine, 40);
	raised.clear();
	hold(4, 150);
	CHECK(points("PlayerHealPoint").empty());
}

TEST(GameWorld_GrenadesBounceAndGoOff)
{
	// A frag grenade from an unlock (slot 7): thrown low at the PAC bot
	// 20 m away (10 degrees: steeper, it meets the bot in the air, and
	// where it ends up turns on that bounce), it lands, rolls to a stop,
	// and its 9 m blast goes off after the 2.8 s fuse.
	Range range;
	range.templates.registerType(6, "Kit");
	range.templates.registerType(7, "ItemContainer");
	world::ObjectTemplate* frag = range.templates.create("GenericFireArm", "unl_grenade_frag");
	frag->settings()["itemIndex"] = "7";
	frag->settings()["projectileTemplate"] = "frag_projectile";
	frag->settings()["velocity"] = "15";
	frag->settings()["ammo.magSize"] = "1";
	world::ObjectTemplate* shell = range.templates.create("GenericProjectile", "frag_projectile");
	shell->settings()["physicsType"] = "RotationalPoint";
	shell->settings()["timeToLive"] = "CRD_NONE/2.8/0/0";
	shell->settings()["collision.bouncing"] = "1";
	shell->settings()["detonation.explosionDamage"] = "140";
	shell->settings()["detonation.explosionRadius"] = "9";
	shell->settings()["detonation.explosionMaterial"] = "69"; // Unl_Grenade_Frag's
	shell->settings()["gravityModifier"] = "0.55";
	world::ObjectTemplate* container = range.templates.create("ItemContainer", "UnlockEU_AssaultPlayer0");
	container->children().push_back({"unl_grenade_frag", {}, {}});
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"UnlockEU_AssaultPlayer0", {}, {}});
	const int bot = range.world->addPlayer("Bot", 1, true);
	CHECK(range.world->spawnSoldier(bot));
	range.world->localPlayerUnlocks = {"UnlockEU_AssaultPlayer0"}; // equipped (owned unlocks apply only once chosen)
	CHECK(range.world->spawnPlayer(2) != nullptr);
	game::SoldierInput input;
	input.selectItem = 7;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	CHECK(range.objects.find(range.world->playerWeaponObject())->objectTemplate()->name() == "unl_grenade_frag");
	input = {};
	input.fire = true;
	input.aimPitch = 10;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	range.world->setPlayerInput({});
	game::GameWorld::PlayerInfo info;
	for (int i = 0; i < 30 * 2; ++i) {
		range.world->tick(1 / 30.0f);
	}
	range.world->playerInfo(bot, info);
	CHECK(info.alive && range.world->projectilesInFlight() == 1); // still fused after 2 s
	for (int i = 0; i < 30; ++i) {
		range.world->tick(1 / 30.0f);
	}
	range.world->playerInfo(bot, info);
	CHECK(!info.alive && range.world->projectilesInFlight() == 0);
	// Without the unlock the kit has no grenade.
	const int other = range.world->addPlayer("Other", 2, true);
	range.world->setUnlocks(other, {}, false);
	range.world->setKit(other, "EU_Assault", "us_light_soldier");
	CHECK(range.world->spawnSoldier(other));
}

namespace {

// A kit gadget (slot 5) throwing `projectile`, for the mine and C4 tests.
void giveGadget(Range& range, const char* name, world::ObjectTemplate*& projectile)
{
	range.templates.registerType(6, "Kit");
	world::ObjectTemplate* gadget = range.templates.create("GenericFireArm", name);
	gadget->settings()["itemIndex"] = "5";
	gadget->settings()["projectileTemplate"] = std::string(name) + "_projectile";
	gadget->settings()["velocity"] = "5";
	gadget->settings()["ammo.magSize"] = "2";
	projectile = range.templates.create("GenericProjectile", std::string(name) + "_projectile");
	projectile->settings()["physicsType"] = "Mesh";
	projectile->settings()["collision.bouncing"] = "1"; // the mines', C4's: they lie where they land
	projectile->settings()["timeToLive"] = "CRD_NONE/9999/0/0";
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({name, {}, {}});
}

void throwGadget(Range& range)
{
	game::SoldierInput input;
	input.selectItem = 5;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	input = {};
	input.fire = true;
	input.aimPitch = -30;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	range.world->setPlayerInput({});
	for (int i = 0; i < 30; ++i) {
		range.world->tick(1 / 30.0f);
	}
}

} // namespace

// The use key's pick-up (0x004bce30): a placed round of a carried
// pickupEnabled item, within 1.3 m and in front, goes and the item gets
// the round back; out of reach, nothing.
TEST(GameWorld_PlacedRoundsArePickedUp)
{
	Range range;
	world::ObjectTemplate* c4 = nullptr;
	giveGadget(range, "Unl_c4", c4);
	range.templates.find("Unl_c4")->settings()["pickupEnabled"] = "1";
	range.templates.find("Unl_c4")->settings()["ammo.nrOfMags"] = "1"; // its rounds come back one by one
	CHECK(range.world->spawnPlayer(2) != nullptr);
	throwGadget(range);
	CHECK(range.world->projectilesInFlight() == 1);
	const auto inMag = [&] {
		for (const auto& w : range.world->weaponAmmo(range.world->localPlayer())) {
			if (w.weapon == "Unl_c4") {
				return w.inMag;
			}
		}
		return -9;
	};
	CHECK(inMag() == 1);
	const physics::Vec3 at = range.world->projectiles().front().position;
	game::GameWorld::PlayerInfo me;
	range.world->playerInfo(range.world->localPlayer(), me);
	const auto use = [&] {
		game::SoldierInput press;
		press.use = true;
		range.world->setPlayerInput(press);
		range.world->tick(1 / 30.0f);
		range.world->setPlayerInput({});
		range.world->tick(1 / 30.0f);
	};
	const float y = me.yaw * 3.14159265f / 180.0f;
	const physics::Vec3 ahead {std::sin(y), 0, std::cos(y)};
	std::fprintf(stderr, "  c4 at %.2f %.2f %.2f (resting %d), soldier at %.2f %.2f %.2f, yaw %.1f\n", at.x, at.y, at.z,
		range.world->projectiles().front().resting, me.position.x, me.position.y, me.position.z, me.yaw);
	// 3 m short of it: nothing.
	range.world->setSoldierPosition(me.soldier, at - ahead * 3.0f);
	use();
	CHECK(range.world->projectilesInFlight() == 1);
	// 1 m short of it, facing it: taken back.
	range.world->setSoldierPosition(me.soldier, at - ahead * 1.0f);
	use();
	CHECK(range.world->projectilesInFlight() == 0);
	CHECK(inMag() == 2);
}

TEST(GameWorld_MinesAndC4)
{
	// An anti-personnel mine at the EU soldier's feet facing PAC's spawn:
	// a PAC soldier walking slowly past is spared, running sets it off.
	{
		Range range;
		world::ObjectTemplate* mine = nullptr;
		giveGadget(range, "unl_mine_antipersonnel", mine);
		mine->settings()["detonation.explosionDamage"] = "200";
		mine->settings()["detonation.explosionRadius"] = "8";
		mine->settings()["detonation.explosionMaterial"] = "50"; // Unl_Mine_AntiPersonnel's
		mine->settings()["detonation.explosionConeAngle"] = "45";
		mine->settings()["detonation.triggerRadius"] = "3";
		mine->settings()["detonation.triggerType"] = "MTYPco";
		mine->settings()["detonation.triggerAngle"] = "30";
		mine->settings()["detonation.triggerVictimMinSpeed"] = "3.6";
		CHECK(range.world->spawnPlayer(2) != nullptr);
		throwGadget(range);
		CHECK(range.world->projectilesInFlight() == 1);
		// The PAC bot, standing 2 m in front of the mine: still, it is spared.
		const int bot = range.world->addPlayer("Bot", 1, true);
		CHECK(range.world->spawnSoldier(bot));
		game::GameWorld::PlayerInfo info;
		range.world->playerInfo(bot, info);
		game::GameWorld::PlayerInfo me;
		range.world->playerInfo(range.world->localPlayer(), me);
		range.world->setSoldierPosition(info.soldier, me.position + physics::Vec3 {0, 0, 2.5f});
		range.world->tick(1 / 30.0f);
		range.world->playerInfo(bot, info);
		CHECK(info.alive && range.world->projectilesInFlight() == 1);
		// Running at it from 15 m out sets it off; the EU soldier behind it
		// is spared by the cone.
		range.world->setSoldierPosition(info.soldier, me.position + physics::Vec3 {0, 0, 15});
		game::SoldierInput run;
		run.throttle = 1;
		run.sprint = true;
		run.turn = 90; // from facing +x to facing the mine (-z)
		for (int i = 0; i < 150 && range.world->projectilesInFlight() > 0; ++i) {
			range.world->setInput(bot, run);
			run.turn = 0;
			range.world->tick(1 / 30.0f);
		}
		range.world->playerInfo(bot, info);
		range.world->playerInfo(range.world->localPlayer(), me);
		CHECK(!info.alive && me.alive && range.world->projectilesInFlight() == 0);
	}
	// C4 lies still until its owner sets it off.
	{
		Range range;
		world::ObjectTemplate* c4 = nullptr;
		giveGadget(range, "unl_c4", c4);
		c4->settings()["detonation.explosionDamage"] = "1000";
		c4->settings()["detonation.explosionMaterial"] = "80"; // Unl_c4's; no radius: 10 by default
		CHECK(range.world->spawnPlayer(2) != nullptr);
		throwGadget(range);
		for (int i = 0; i < 90; ++i) {
			range.world->tick(1 / 30.0f);
		}
		CHECK(range.world->projectilesInFlight() == 1);
		game::SoldierInput detonate;
		detonate.altFire = true;
		range.world->setPlayerInput(detonate);
		range.world->tick(1 / 30.0f);
		CHECK(range.world->projectilesInFlight() == 0);
		game::GameWorld::PlayerInfo me;
		range.world->playerInfo(range.world->localPlayer(), me);
		CHECK(!me.alive); // standing on it
	}
}

// The last C4 charge (ExplosivesFireComp, magSize 1, no mags,
// toggleWhenNoAmmo): the soldier puts the emptied C4 away, but slot 5
// brings it back as the detonator (0x005c1150 -> 0x005e6310: selectable
// out of charge mode) and it stays in hand, so its alternate fire sets
// the charge off.
TEST(GameWorld_EmptiedC4ComesBackAsDetonator)
{
	Range range;
	world::ObjectTemplate* charge = nullptr;
	giveGadget(range, "unl_c4", charge);
	charge->settings()["detonation.explosionDamage"] = "1000";
	charge->settings()["detonation.explosionMaterial"] = "80";
	world::ObjectTemplate* c4 = range.templates.find("unl_c4");
	c4->components().push_back("ExplosivesFireComp");
	c4->settings()["ammo.magSize"] = "1";
	c4->settings()["ammo.nrOfMags"] = "1";
	c4->settings()["ammo.toggleWhenNoAmmo"] = "1";
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const auto held = [&range] {
		game::GameWorld::PlayerInfo me;
		range.world->playerInfo(range.world->localPlayer(), me);
		const world::Object* weapon = range.objects.find(me.weapon);
		return weapon && weapon->objectTemplate() ? weapon->objectTemplate()->name() : std::string();
	};
	throwGadget(range);
	CHECK(range.world->projectilesInFlight() == 1);
	CHECK(held() == "eu_ar_rifle"); // put away after the last charge
	game::SoldierInput input;
	input.selectItem = 5;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	range.world->setPlayerInput({});
	for (int i = 0; i < 30; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(held() == "unl_c4");
	// Away from the charge before setting it off.
	game::GameWorld::PlayerInfo me;
	range.world->playerInfo(range.world->localPlayer(), me);
	range.world->setSoldierPosition(me.soldier, me.position + physics::Vec3 {0, 0, 30});
	input = {};
	input.altFire = true;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	CHECK(range.world->projectilesInFlight() == 0);
	range.world->playerInfo(range.world->localPlayer(), me);
	CHECK(me.alive);
}

// Equipping Unl_c4 (which authors hasMobilePhysics 1 and physicsType Mesh)
// must not create a colliding world physics Body (or emit world collision
// sounds), altFire while holding another weapon must not detonate planted C4,
// and selecting the emptied C4 brings out the visible detonator whose primary
// fire detonates the charge and plays the detonator's fire sound.
TEST(GameWorld_HeldC4HasNoPhysicsBodyAndDetonatorScoped)
{
	Range range;
	world::ObjectTemplate* charge = nullptr;
	giveGadget(range, "unl_c4", charge);
	charge->settings()["detonation.explosionDamage"] = "1000";
	charge->settings()["detonation.explosionMaterial"] = "80";
	world::ObjectTemplate* det = range.templates.create("GenericFireArm", "Unl_c4_detonator");
	world::ObjectTemplate* c4 = range.templates.find("unl_c4");
	c4->components().push_back("ExplosivesFireComp");
	c4->settings()["hasMobilePhysics"] = "1";
	c4->settings()["hasCollisionPhysics"] = "1";
	c4->settings()["physicsType"] = "Mesh";
	c4->settings()["ammo.magSize"] = "1";
	c4->settings()["ammo.nrOfMags"] = "1";
	c4->settings()["ammo.toggleWhenNoAmmo"] = "1";
	c4->settings()["fire.detonatorObject"] = det->name();
	c4->children().push_back({det->name(), {}, {}});
	CHECK(range.world->spawnPlayer(2) != nullptr);
	range.world->takeSounds();
	range.world->takeWeaponSounds();

	// Selecting C4 must not spawn a rigid body or emit a collision beep.
	game::SoldierInput input;
	input.selectItem = 5;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	range.world->setPlayerInput({});
	for (int i = 0; i < 10; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->physicsBodies() == 0);
	CHECK(range.world->takeSounds().empty());
	game::GameWorld::PlayerInfo me;
	CHECK(range.world->playerInfo(range.world->localPlayer(), me));
	CHECK(!me.detonatorDrawn);

	// Throw the single charge (toggleWhenNoAmmo returns to rifle).
	input = {};
	input.fire = true;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	range.world->setPlayerInput({});
	for (int i = 0; i < 15; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->projectilesInFlight() == 1);

	// Alt-fire while holding the rifle must not detonate planted C4.
	input = {};
	input.altFire = true;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	CHECK(range.world->projectilesInFlight() == 1);

	// Switch back to slot 5: detonator is drawn and not hidden.
	range.world->playerInfo(range.world->localPlayer(), me);
	range.world->setSoldierPosition(me.soldier, me.position + physics::Vec3 {0, 0, 30});
	input = {};
	input.selectItem = 5;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	range.world->setPlayerInput({});
	for (int i = 0; i < 10; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->playerInfo(range.world->localPlayer(), me));
	CHECK(me.detonatorDrawn);
	CHECK(!range.world->weaponHidden(range.world->localPlayer()));

	// Primary fire while holding the detonator sets off the charge with the detonator sound.
	range.world->takeWeaponSounds();
	input = {};
	input.fire = true;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	CHECK(range.world->projectilesInFlight() == 0);
	const auto sounds = range.world->takeWeaponSounds();
	CHECK(std::any_of(sounds.begin(), sounds.end(), [](const game::GameWorld::WeaponSoundEvent& s) {
		return s.kind == game::GameWorld::WeaponSoundEvent::Fire && s.weapon == "Unl_c4_detonator";
	}));
}

// The radius trigger (0x005e8aa0): the anti-personnel mine (MTYPco,
// allowFriendlyFireDetonation 1) spares its owner's bots always and his
// human teammates only with the server's friendlyFireWithMines off; an
// EMP mine (MTYVehicle) no soldier sets off.
TEST(GameWorld_MinesFriendlyFireAndTriggerTypes)
{
	const auto setUp = [](Range& range, const char* type) {
		world::ObjectTemplate* mine = nullptr;
		giveGadget(range, "unl_mine_antipersonnel", mine);
		mine->settings()["detonation.explosionDamage"] = "200";
		mine->settings()["detonation.explosionRadius"] = "8";
		mine->settings()["detonation.triggerRadius"] = "3";
		mine->settings()["detonation.triggerType"] = type;
		mine->settings()["detonation.triggerAngle"] = "30"; // its owner stands behind it
		mine->settings()["detonation.allowFriendlyFireDetonation"] = "1";
		CHECK(range.world->spawnPlayer(2) != nullptr);
		throwGadget(range);
		CHECK(range.world->projectilesInFlight() == 1);
	};
	// Someone runs from 15 m in front at the mine for up to 5 s: whether
	// it went off.
	const auto runAt = [](Range& range, int who) {
		CHECK(range.world->spawnSoldier(who));
		game::GameWorld::PlayerInfo info, me;
		range.world->playerInfo(who, info);
		range.world->playerInfo(range.world->localPlayer(), me);
		range.world->setSoldierPosition(info.soldier, me.position + physics::Vec3 {0, 0, 15});
		game::SoldierInput run;
		run.throttle = 1;
		run.sprint = true;
		run.turn = 180 - info.yaw; // to face -z, the mine
		for (int i = 0; i < 150 && range.world->projectilesInFlight() > 0; ++i) {
			range.world->setInput(who, run);
			run.turn = 0;
			range.world->tick(1 / 30.0f);
		}
		return range.world->projectilesInFlight() == 0;
	};
	{
		Range range;
		setUp(range, "MTYPco");
		CHECK(!runAt(range, range.world->addPlayer("Bot", 2, true))); // a bot of the side: spared
	}
	{
		Range range;
		setUp(range, "MTYPco");
		CHECK(runAt(range, range.world->addPlayer("Mate", 2, false))); // a human: friendlyFireWithMines on
	}
	{
		Range range;
		range.world->setFriendlyFireWithMines(false);
		setUp(range, "MTYPco");
		CHECK(!runAt(range, range.world->addPlayer("Mate", 2, false)));
		CHECK(runAt(range, range.world->addPlayer("Enemy", 1, true)));
	}
	{
		Range range;
		setUp(range, "MTYVehicle");
		CHECK(!runAt(range, range.world->addPlayer("Enemy", 1, true))); // soldiers don't
	}
}

// The booster's motion mine bait (Bp1_Motion_Mine_Bait_Stationary and its
// MagneticBait child, a TTMagnet TargetObject): a magnet seeker takes the
// bait as it takes a vehicle's MagneticObject; overrideArmingSpeed arms it
// though the bait lies still, so it flies at maxSpeed (0x005ecb30,
// 0x005b3e60) and swings over the bait without going off (the two share a
// collision group bit, so they never collide). With switchPlayerOnLock the lock
// makes the mine the bait thrower's (0x005b3e60 -> 0x0058e420).
TEST(GameWorld_MotionMineBait)
{
	const auto setUp = [](Range& range, bool switchOnLock) {
		range.templates.registerType(8, "TargetObject");
		world::ObjectTemplate* mine = range.templates.create("GenericProjectile", "magnet_mine");
		mine->settings()["seek.targetType"] = "TTMagnet";
		mine->settings()["seek.maxDistLock"] = "50";
		mine->settings()["armingDelay"] = "0.2";
		mine->settings()["acceleration"] = "60";
		mine->settings()["deAcceleration"] = "50";
		mine->settings()["maxSpeed"] = "15";
		mine->settings()["follow.useTargetSpeed"] = "1";
		mine->settings()["follow.speedModifier"] = "2";
		mine->settings()["follow.armingSpeed"] = "7.2";
		mine->settings()["follow.magneticBehaviour"] = "1";
		mine->settings()["gravityModifier"] = "0";
		mine->settings()["timeToLive"] = "CRD_NONE/9999/0/0";
		mine->settings()["detonation.explosionDamage"] = "10";
		mine->settings()["detonation.explosionRadius"] = "1";
		world::ObjectTemplate* target = range.templates.create("TargetObject", "MagneticBait");
		target->settings()["targetType"] = "TTMagnet";
		target->settings()["overrideArmingSpeed"] = "1";
		target->settings()["switchPlayerOnLock"] = switchOnLock ? "1" : "0";
		world::ObjectTemplate* bait = range.templates.create("GenericProjectile", "bait_stationary");
		bait->settings()["gravityModifier"] = "0";
		bait->settings()["timeToLive"] = "CRD_NONE/9999/0/0";
		bait->children().push_back({"MagneticBait", {}, {}});
		CHECK(range.world->spawnPlayer(2) != nullptr);
		const int bot = range.world->addPlayer("Bot", 1, true);
		CHECK(range.world->spawnSoldier(bot));
		CHECK(range.world->launchProjectile("magnet_mine", {0, 3, 0}, {0, 0, 0}, range.world->localPlayer()));
		CHECK(range.world->launchProjectile("bait_stationary", {0, 3, 10}, {0, 0, 0}, bot));
		return bot;
	};
	const auto mineOf = [](Range& range) -> const game::Projectile* {
		for (const auto& p : range.world->projectiles()) {
			if (p.alive && p.settings && p.settings->name == "magnet_mine") {
				return &p;
			}
		}
		return nullptr;
	};
	{
		Range range;
		setUp(range, false);
		bool locked = false;
		float closest = 1e9f;
		for (int i = 0; i < 90 && mineOf(range); ++i) {
			range.world->tick(1 / 30.0f);
			if (const game::Projectile* m = mineOf(range)) {
				locked = locked || m->lockedBait != 0;
				closest = std::min(closest, std::sqrt(physics::lengthSquared(m->position - physics::Vec3 {0, 3, 10})));
			}
		}
		CHECK(locked && closest < 1); // it chased the still bait over it
		CHECK(mineOf(range) != nullptr); // and is still about
	}
	{
		Range range;
		const int bot = setUp(range, true);
		for (int i = 0; i < 15; ++i) {
			range.world->tick(1 / 30.0f);
		}
		const game::Projectile* mine = mineOf(range);
		CHECK(mine && mine->player == bot && mine->team == 1);
	}
}

// keepProjectiles (0x005f1cc0): a mine whose owner left the game stays
// the gadget's keepProjectiles seconds more, then goes without going off.
TEST(GameWorld_KeepProjectilesAfterTheOwnerLeaves)
{
	Range range;
	world::ObjectTemplate* mine = nullptr;
	giveGadget(range, "unl_mine_emp", mine);
	mine->settings()["detonation.explosionDamage"] = "200";
	mine->settings()["detonation.triggerRadius"] = "3";
	range.templates.find("unl_mine_emp")->settings()["keepProjectiles"] = "2";
	CHECK(range.world->spawnPlayer(2) != nullptr);
	throwGadget(range);
	CHECK(range.world->projectilesInFlight() == 1);
	const int owner = range.world->localPlayer();
	CHECK(range.world->removePlayer(owner));
	for (int i = 0; i < 50; ++i) { // 1.7 s
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->projectilesInFlight() == 1);
	for (int i = 0; i < 15; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->projectilesInFlight() == 0);
}

TEST(GameWorld_DefibrillatorRevives)
{
	// A downed EU bot lies 1.5 m ahead; the EU soldier's defibrillator
	// (damageMandownSoldiers, short range) brings it back, and the
	// scripts hear PlayerRevived instead of PlayerDeath.
	Range range;
	range.templates.registerType(6, "Kit");
	world::ObjectTemplate* defib = range.templates.create("GenericFireArm", "unl_defibrillator");
	defib->settings()["itemIndex"] = "5";
	defib->settings()["projectileTemplate"] = "shock";
	defib->settings()["velocity"] = "60";
	defib->settings()["ammo.magSize"] = "1"; // one shock, then 0.6 s to recharge
	defib->settings()["ammo.reloadTime"] = "0.6";
	defib->settings()["ammo.nrOfMags"] = "4";
	defib->settings()["ammo.autoReload"] = "1";
	world::ObjectTemplate* shock = range.templates.create("GenericProjectile", "shock");
	shock->settings()["damage"] = "1000";
	shock->settings()["damageMandownSoldiers"] = "1";
	shock->settings()["collision.resurrectDamage"] = "20000"; // its ResurrectCollisionComp
	shock->settings()["collision.restoreHP"] = "120";
	shock->settings()["timeToLive"] = "CRD_NONE/0.05/0/0";
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"unl_defibrillator", {}, {}});
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const int bot = range.world->addPlayer("Mate", 2, true);
	CHECK(range.world->spawnSoldier(bot));
	game::GameWorld::PlayerInfo info, me;
	range.world->playerInfo(range.world->localPlayer(), me);
	range.world->playerInfo(bot, info);
	range.world->setSoldierPosition(info.soldier, me.position + physics::Vec3 {0, 0, 1.0f});
	range.world->setSpawnTime(30);
	range.world->setHitPoints(info.soldier, 0);
	range.world->playerInfo(bot, info);
	CHECK(!info.alive && info.manDown);
	game::SoldierInput input;
	input.selectItem = 5;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	input = {};
	input.fire = true;
	input.aimPitch = -58; // down at the body (0.92 m out from the 1.47 m standing eye)
	range.world->setPlayerInput(input);
	for (int i = 0; i < 5; ++i) {
		range.world->tick(1 / 30.0f);
	}
	range.world->playerInfo(bot, info);
	CHECK(info.alive && !info.manDown && range.count("PlayerRevived") == 1 && range.count("PlayerDeath") == 0);
	// Raised to the shock's restoreHP (0x004c1960).
	CHECK(std::abs(range.world->hitPoints(info.soldier) - 100) < 1e-3f);
	// Shocked again standing (the paddles' hit, 0x004ba5c0, goes on only
	// for a teammate on a downed body): no harm, friendly fire or not.
	game::GameWorld::FriendlyFire friendlyFire;
	friendlyFire.soldier = friendlyFire.vehicle = friendlyFire.soldierSplash = friendlyFire.vehicleSplash = 100;
	range.world->setFriendlyFire(friendlyFire);
	range.world->setPlayerInput({});
	for (int i = 0; i < 25; ++i) {
		range.world->tick(1 / 30.0f);
	}
	for (int aim : {-60, -30, -10}) {
		input = {};
		input.fire = true;
		input.aimPitch = static_cast<float>(aim);
		range.world->setPlayerInput(input);
		for (int i = 0; i < 3; ++i) {
			range.world->tick(1 / 30.0f);
		}
		range.world->setPlayerInput({});
		for (int i = 0; i < 25; ++i) {
			range.world->tick(1 / 30.0f);
		}
	}
	range.world->playerInfo(bot, info);
	CHECK(info.alive && std::abs(range.world->hitPoints(info.soldier) - 100) < 1e-3f);
	// Left down, the body goes after the man-down time.
	range.world->setPlayerInput({});
	range.world->setManDownTime(1);
	range.world->setHitPoints(info.soldier, 0);
	for (int i = 0; i < 35; ++i) {
		range.world->tick(1 / 30.0f);
	}
	range.world->playerInfo(bot, info);
	CHECK(!info.alive && !info.manDown && info.soldier == 0 && range.count("PlayerDeath") == 1);
}

// The local player going down calls for a revive (0x37, ReviveCalls fed
// the round's own PlayerInfo, whose soldier reads 0 once he is down).
TEST(GameWorld_DownedPlayerCallsForRevive)
{
	Range range;
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const int me = range.world->localPlayer();
	range.world->setManDownTime(30);
	menu::ReviveCalls calls;
	game::GameWorld::PlayerInfo info;
	CHECK(range.world->playerInfo(me, info) && info.alive && info.soldier != 0);
	CHECK(calls.step(me, info.soldier, info.manDown, false, true) == 0);
	range.world->setHitPoints(info.soldier, 0);
	int code = 0;
	for (int i = 0; i < 5 && code == 0; ++i) {
		range.world->tick(1 / 30.0f);
		CHECK(range.world->playerInfo(me, info));
		code = calls.step(me, info.soldier, info.manDown, false, true);
	}
	CHECK(info.manDown && info.soldier == 0 && code == 0x37);
}

// An enemy's paddles (0x004ba5c0's team test) leave a downed body down.
TEST(GameWorld_EnemyDefibrillatorDoesNothing)
{
	// A downed EU bot lies 1.5 m ahead; the EU soldier's defibrillator
	// (damageMandownSoldiers, short range) brings it back, and the
	// scripts hear PlayerRevived instead of PlayerDeath.
	Range range;
	range.templates.registerType(6, "Kit");
	world::ObjectTemplate* defib = range.templates.create("GenericFireArm", "unl_defibrillator");
	defib->settings()["itemIndex"] = "5";
	defib->settings()["projectileTemplate"] = "shock";
	defib->settings()["velocity"] = "60";
	defib->settings()["ammo.magSize"] = "1"; // one shock, then 0.6 s to recharge
	defib->settings()["ammo.reloadTime"] = "0.6";
	world::ObjectTemplate* shock = range.templates.create("GenericProjectile", "shock");
	shock->settings()["damage"] = "1000";
	shock->settings()["damageMandownSoldiers"] = "1";
	shock->settings()["collision.resurrectDamage"] = "20000"; // its ResurrectCollisionComp
	shock->settings()["collision.restoreHP"] = "120";
	shock->settings()["timeToLive"] = "CRD_NONE/0.05/0/0";
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"unl_defibrillator", {}, {}});
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const int bot = range.world->addPlayer("Foe", 1, true);
	CHECK(range.world->spawnSoldier(bot));
	game::GameWorld::PlayerInfo info, me;
	range.world->playerInfo(range.world->localPlayer(), me);
	range.world->playerInfo(bot, info);
	range.world->setSoldierPosition(info.soldier, me.position + physics::Vec3 {0, 0, 1.0f});
	range.world->setSpawnTime(30);
	range.world->setHitPoints(info.soldier, 0);
	range.world->playerInfo(bot, info);
	CHECK(!info.alive && info.manDown);
	game::SoldierInput input;
	input.selectItem = 5;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	input = {};
	input.fire = true;
	input.aimPitch = -58; // down at the body (0.92 m out from the 1.47 m standing eye)
	range.world->setPlayerInput(input);
	for (int i = 0; i < 5; ++i) {
		range.world->tick(1 / 30.0f);
	}
	range.world->playerInfo(bot, info);
	CHECK(!info.alive && info.manDown && range.count("PlayerRevived") == 0 && range.count("PlayerDeath") == 0);
}

TEST(Bots_ReviveTeammates)
{
	// An EU medic bot with a defibrillator; an EU teammate goes down 6 m
	// away: the bot walks over, takes the defibrillator out and revives it.
	Range range;
	range.templates.registerType(6, "Kit");
	world::ObjectTemplate* defib = range.templates.create("GenericFireArm", "unl_defibrillator");
	defib->settings()["itemIndex"] = "5";
	defib->settings()["projectileTemplate"] = "shock";
	defib->settings()["velocity"] = "60";
	defib->settings()["ammo.magSize"] = "1";
	defib->settings()["ammo.reloadTime"] = "0.6";
	world::ObjectTemplate* shock = range.templates.create("GenericProjectile", "shock");
	shock->settings()["damage"] = "1000";
	shock->settings()["damageMandownSoldiers"] = "1";
	shock->settings()["collision.resurrectDamage"] = "20000";
	shock->settings()["collision.restoreHP"] = "120";
	shock->settings()["timeToLive"] = "CRD_NONE/0.05/0/0";
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"unl_defibrillator", {}, {}});
	Console console;
	game::BotSettings settings;
	game::registerBotConsoleMethods(console, settings);
	std::string out;
	for (const char* line : {"aiSettings.createBehaviourModifiers StandardWeights", "aiSettings.setBehaviourModifier Idle 0.1",
			 "aiSettings.setBehaviourModifier MoveTo 1.0", "aiSettings.setBehaviourModifier Fire 7.5",
			 "aiSettings.setBehaviourModifier Revive 3.0"}) {
		console.execute(line, out);
	}
	game::BotManager bots(*range.world, settings);
	range.world->autoRespawn = false;
	const int medic = range.world->addPlayer("Medic", 2, true);
	const int mate = range.world->addPlayer("Mate", 2, true);
	// In a squad: Revive's urgency carries the squad factor (0x10089aa0),
	// 0 outside squads (the game puts every bot in one).
	range.world->joinSquad(medic, 1);
	range.world->joinSquad(mate, 1);
	CHECK(range.world->spawnSoldier(medic) && range.world->spawnSoldier(mate));
	game::GameWorld::PlayerInfo info;
	range.world->playerInfo(mate, info);
	range.world->setSoldierPosition(info.soldier, {6, 0, 3});
	range.world->setHitPoints(info.soldier, 0);
	for (int i = 0; i < 30; ++i) {
		bots.update(1 / 30.0f); // the next think (0x100c95f0)
	}
	CHECK(bots.behaviour(medic) == "Revive");
	for (int tick = 0; tick < 30 * 10 && range.world->playerInfo(mate, info) && !info.alive; ++tick) {
		bots.update(1 / 30.0f);
		range.world->tick(1 / 30.0f);
	}
	range.world->playerInfo(mate, info);
	CHECK(info.alive && range.count("PlayerRevived") == 1);
}

TEST(GameWorld_SquadsLeadersAndBeacons)
{
	Range range;
	range.templates.registerType(6, "Kit");
	world::ObjectTemplate* beacon = range.templates.create("GenericFireArm", "beacon");
	beacon->settings()["itemIndex"] = "8";
	beacon->settings()["projectileTemplate"] = "spawn_beacon";
	beacon->settings()["ammo.magSize"] = "1";
	range.templates.create("GenericProjectile", "spawn_beacon")->settings()["armor.holdsSlBeacon"] = "1";
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"beacon", {}, {}});

	// Six fit in a squad; the first leads; a seventh gets a new squad.
	std::vector<int> eu;
	for (int i = 0; i < 7; ++i) {
		eu.push_back(range.world->addPlayer("Eu" + std::to_string(i), 2, true));
		CHECK(range.world->joinSquad(eu.back(), range.world->openSquad(2)));
	}
	game::GameWorld::PlayerInfo info;
	range.world->playerInfo(eu[0], info);
	CHECK(info.squad == 1 && info.squadLeader);
	range.world->playerInfo(eu[5], info);
	CHECK(info.squad == 1 && !info.squadLeader);
	range.world->playerInfo(eu[6], info);
	CHECK(info.squad == 2 && info.squadLeader);
	CHECK(!range.world->joinSquad(eu[6], 1)); // full
	CHECK(range.count("PlayerChangedSquad") == 7);

	// The leader spawns and moves off; a member chooses to spawn on it.
	CHECK(range.world->spawnSoldier(eu[0]));
	range.world->playerInfo(eu[0], info);
	range.world->setSoldierPosition(info.soldier, {30, 0, 30});
	range.world->setSpawnChoice(eu[1], game::GameWorld::kSpawnOnLeader);
	CHECK(range.world->spawnSoldier(eu[1]));
	range.world->playerInfo(eu[1], info);
	// Scattered (0x005b2200): 3 to 9 m off (or half that), facing the leader.
	const float dx = info.position.x - 30, dz = info.position.z - 30;
	const float off = std::sqrt(dx * dx + dz * dz);
	std::printf("  spawned on the leader %.2f m off, facing %.0f\n", off, info.yaw);
	CHECK(off >= 1.5f - 1e-3f && off <= 9 + 1e-3f && std::abs(info.position.y) < 0.05f);
	CHECK(std::abs(std::remainder(info.yaw - std::atan2(-dx, -dz) * 57.29578f, 360.0f)) < 1);
	// A bot's tries must also be on the navigation mesh (0x005b2200's AI
	// flag -> IAIPathfindingCourier slot 0xc): with only the ground east of
	// the leader on it the bot lands there; with none it can't spawn.
	range.world->setAiSpawnTest([](const physics::Vec3& at) { return at.x > 30; });
	range.world->setSpawnChoice(eu[3], game::GameWorld::kSpawnOnLeader);
	CHECK(range.world->spawnSoldier(eu[3]));
	range.world->playerInfo(eu[3], info);
	CHECK(info.position.x > 30);
	range.world->setAiSpawnTest([](const physics::Vec3&) { return false; });
	range.world->setSpawnChoice(eu[4], game::GameWorld::kSpawnOnLeader);
	CHECK(!range.world->spawnSoldier(eu[4]));
	range.world->setAiSpawnTest({});

	// The leader sets down a beacon (slot 8) at (30, 31); a member spawns there.
	game::SoldierInput input;
	input.selectItem = 8;
	range.world->setInput(eu[0], input);
	range.world->tick(1 / 30.0f);
	input = {};
	input.fire = true;
	range.world->setInput(eu[0], input);
	range.world->tick(1 / 30.0f);
	range.world->setInput(eu[0], {});
	const uint32_t placed = range.world->squadBeacon(2, 1);
	CHECK(placed != 0);
	range.world->setSpawnChoice(eu[2], game::GameWorld::kSpawnOnBeacon);
	CHECK(range.world->spawnSoldier(eu[2]));
	range.world->playerInfo(eu[2], info);
	// Scattered round it as round a leader (the squad's spawn point, now
	// the beacon's child; no spawnInPod on this one).
	const world::Object* placedBeacon = range.objects.find(placed);
	CHECK(placedBeacon != nullptr);
	const float bx = info.position.x - placedBeacon->position().x, bz = info.position.z - placedBeacon->position().z;
	CHECK(std::sqrt(bx * bx + bz * bz) <= 9 + 1e-3f && std::abs(info.position.y) < 0.05f && info.vehicle == 0);

	// The leader leaves: the next member leads, the beacon goes.
	CHECK(range.world->joinSquad(eu[0], 0));
	range.world->playerInfo(eu[1], info);
	CHECK(info.squadLeader && range.world->squadBeacon(2, 1) == 0);
}

// The squad's beacon taken back with the use key (0x004c5950, the squad
// manager's slot 0xb4, before 0x004bce30): the leader within 3 m of it
// (a squared distance under 9), in any direction, takes it and its round;
// a member, or the leader 3.5 m off, doesn't.
TEST(GameWorld_LeaderTakesBackTheBeacon)
{
	Range range;
	range.templates.registerType(6, "Kit");
	world::ObjectTemplate* beacon = range.templates.create("GenericFireArm", "beacon");
	beacon->settings()["itemIndex"] = "8";
	beacon->settings()["projectileTemplate"] = "spawn_beacon";
	beacon->settings()["ammo.magSize"] = "1";
	beacon->settings()["ammo.nrOfMags"] = "1";
	beacon->settings()["pickupEnabled"] = "1";
	range.templates.create("GenericProjectile", "spawn_beacon")->settings()["armor.holdsSlBeacon"] = "1";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->children().push_back({"beacon", {}, {}});
	const int leader = range.world->addPlayer("Lead", 2, true);
	const int member = range.world->addPlayer("Mate", 2, true);
	CHECK(range.world->joinSquad(leader, 1) && range.world->joinSquad(member, 1));
	CHECK(range.world->spawnSoldier(leader) && range.world->spawnSoldier(member));
	game::GameWorld::PlayerInfo lead, mate;
	range.world->playerInfo(leader, lead);
	range.world->playerInfo(member, mate);
	CHECK(lead.squadLeader && !mate.squadLeader);
	range.world->setSoldierPosition(lead.soldier, {30, 0, 30});
	const auto press = [&](int player, game::SoldierInput input) {
		range.world->setInput(player, input);
		range.world->tick(1 / 30.0f);
		range.world->setInput(player, {});
		range.world->tick(1 / 30.0f);
	};
	const auto throwBeacon = [&] {
		game::SoldierInput input;
		input.selectItem = 8;
		press(leader, input);
		input = {};
		input.fire = true;
		press(leader, input);
		return range.world->squadBeacon(2, 1);
	};
	const uint32_t placed = throwBeacon();
	CHECK(placed != 0);
	const world::Object* at = range.objects.find(placed);
	CHECK(at != nullptr);
	const world::Vec3 b = at->position();
	game::SoldierInput use;
	use.use = true;
	// A member 2 m off: not his to take.
	range.world->setSoldierPosition(mate.soldier, {b.x + 2, b.y, b.z});
	press(member, use);
	CHECK(range.world->squadBeacon(2, 1) == placed);
	// The leader 3.5 m behind it: too far.
	range.world->setSoldierPosition(lead.soldier, {b.x, b.y, b.z + 3.5f});
	press(leader, use);
	CHECK(range.world->squadBeacon(2, 1) == placed);
	// 2.5 m behind it (not the 1.3 m in front 0x004bce30 asks): taken.
	range.world->setSoldierPosition(lead.soldier, {b.x, b.y, b.z + 2.5f});
	press(leader, use);
	CHECK(range.world->squadBeacon(2, 1) == 0 && range.objects.find(placed) == nullptr);
	// Its round came back: another can be set down.
	CHECK(throwBeacon() != 0);
}

// A squad leader's item (the kit's UB_SquadLeader container's first item)
// is the squad leader's only (mayUseWeapon, 0x005921e0: player slot 0x150,
// a bot's as well as a human's; 0x004d68d0 with 3), refused with no
// message (takeSquadLeaderRefused, for enhanced.squadItemHints); his squad
// must also have minimumSquadSizeForSelection members (0x005c3080, one
// fewer for a bot). The item list dims what is refused (0x0079c290).
TEST(GameWorld_SquadLeaderItemsNeedTheLeader)
{
	Range range;
	range.templates.registerType(6, "Kit");
	range.templates.registerType(7, "ItemContainer");
	world::ObjectTemplate* beacon = range.templates.create("GenericFireArm", "beacon");
	beacon->settings()["itemIndex"] = "8";
	beacon->settings()["ammo.magSize"] = "1";
	beacon->settings()["minimumSquadSizeForSelection"] = "2";
	beacon->settings()["weaponHud.selectIcon"] = "beacon.tga";
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	world::ObjectTemplate* container = range.templates.create("ItemContainer", "UnlockEU_AssaultSquadLeader0");
	container->children().push_back({"beacon", {}, {}});
	container->settings()["unlockLevel"] = "0";
	container->settings()["unlockBranch"] = "UB_SquadLeader";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"UnlockEU_AssaultSquadLeader0", {}, {}});

	const int me = range.world->addPlayer("Me", 2, false);
	const int mate = range.world->addPlayer("Mate", 2, false);
	const int bot = range.world->addPlayer("Bot", 2, true);
	for (int id : {me, mate}) {
		range.world->setUnlocks(id, {"UnlockEU_AssaultSquadLeader0"}, false);
	}
	CHECK(range.world->spawnSoldier(me) && range.world->spawnSoldier(mate) && range.world->spawnSoldier(bot));
	const auto inHand = [&](int id) {
		game::GameWorld::PlayerInfo info;
		range.world->playerInfo(id, info);
		return info.inHandSlot;
	};
	const auto press = [&](int id, int item) {
		game::SoldierInput input;
		input.selectItem = item;
		range.world->setInput(id, input);
		range.world->tick(1 / 30.0f);
		range.world->setInput(id, {});
		range.world->tick(1 / 30.0f);
	};
	const auto dimmed = [&](int id) {
		const std::vector<int> d = range.world->dimmedItems(id);
		return std::find(d.begin(), d.end(), 8) != d.end();
	};
	CHECK(inHand(me) == 3 && inHand(mate) == 3);
	// No squad: he leads none, so it isn't his (the squad's size isn't asked).
	CHECK(range.world->squadLeaderOnly(me, *beacon) && !range.world->squadTooSmall(me, *beacon));
	CHECK(dimmed(me));
	press(me, 8);
	CHECK(inHand(me) == 3 && range.world->takeSquadLeaderRefused(me) == 8 && range.world->takeSquadSizeRefused(me) == 0);
	CHECK(range.world->takeSquadLeaderRefused(me) == 0); // once
	// He leads a squad of one: his, but the squad is too small for it.
	CHECK(range.world->joinSquad(me, 1));
	CHECK(!range.world->squadLeaderOnly(me, *beacon) && range.world->squadTooSmall(me, *beacon));
	CHECK(dimmed(me));
	press(me, 8);
	CHECK(inHand(me) == 3 && range.world->takeSquadSizeRefused(me) == 8 && range.world->takeSquadLeaderRefused(me) == 0);
	CHECK(range.world->squadSizeFor(me, *beacon) == std::make_pair(1, 2));
	// A member joins: the leader takes it; the member may not.
	CHECK(range.world->joinSquad(mate, 1));
	CHECK(!dimmed(me) && dimmed(mate));
	press(me, 8);
	CHECK(inHand(me) == 8);
	press(mate, 8);
	CHECK(inHand(mate) == 3 && range.world->takeSquadLeaderRefused(mate) == 8);
	// A rifle is anyone's.
	CHECK(!range.world->squadLeaderOnly(mate, *range.templates.find("eu_ar_rifle")));
	// A bot leading a squad of one needs no one else (one fewer).
	CHECK(range.world->joinSquad(bot, 2));
	CHECK(range.world->squadSizeFor(bot, *beacon) == std::make_pair(1, 1));
	CHECK(!range.world->squadLeaderOnly(bot, *beacon) && !range.world->squadTooSmall(bot, *beacon));
	// The leader leaves: the member leads, alone now.
	CHECK(range.world->joinSquad(me, 0));
	CHECK(!range.world->squadLeaderOnly(mate, *beacon) && range.world->squadTooSmall(mate, *beacon));
	CHECK(range.world->squadLeaderOnly(me, *beacon));
}

// The player's auto reload (GeneralSettings.setAutoReload, on by default:
// 0x0049a170; player +0x3d0 from 0x00591e50): the input (0x00594280)
// presses c_PIReload while the weapon in hand's magazine is empty, it
// isn't reloading and a magazine can be taken, for a weapon without
// ammo.autoReload (the ammo's slot 0x94, 0x005f37f0). Off, the empty
// rifle waits for the key. A busyUntilButtonRelease launcher (eu_av) keeps
// its round's wire while the trigger is held: its reload, auto or not, is
// refused until the release (the fire component's slot 0x44, 0x005d5b60).
TEST(GameWorld_IncrementalReloadEmitsEverySoundPhase)
{
	Range range;
	range.templates.registerType(6, "Kit");
	auto* rifle = range.templates.find("eu_ar_rifle");
	rifle->settings()["itemIndex"] = "3";
	rifle->settings()["ammo.magSize"] = "3";
	rifle->settings()["ammo.nrOfMags"] = "4"; // three rounds to load
	rifle->settings()["ammo.reloadAmount"] = "1";
	rifle->settings()["ammo.reloadTime"] = "0.2";
	rifle->settings()["ammo.lastShotExtraTime"] = "0.1";
	auto* kit = range.templates.create("Kit", "EU_Assault");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	range.world->autoReload = false;
	CHECK(range.world->spawnPlayer(2));
	for (int i = 0; i < 30; ++i) range.world->tick(1 / 30.0f);
	game::SoldierInput input;
	input.fire = true;
	input.aimPitch = 45;
	for (int i = 0; i < 30 && range.world->playerWeapon()->roundsInMag() > 0; ++i) {
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->playerWeapon()->roundsInMag() == 0);
	range.world->takeWeaponSounds();
	input = {};
	input.reload = true;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	range.world->setPlayerInput({});
	std::vector<int> phases;
	for (int i = 0; i < 30; ++i) {
		for (const auto& event : range.world->takeWeaponSounds()) {
			if (event.kind == game::GameWorld::WeaponSoundEvent::Reload) phases.push_back(event.reloadState);
		}
		range.world->tick(1 / 30.0f);
	}
	CHECK(phases == std::vector<int>({4, 5, 5, 6}));
	CHECK(range.world->playerWeapon()->roundsInMag() == 3 && !range.world->playerWeapon()->reloading());
}

TEST(GameWorld_AutoReload)
{
	for (const bool autoReload : {true, false}) {
		Range range;
		range.templates.registerType(6, "Kit");
		world::ObjectTemplate* rifle = range.templates.find("eu_ar_rifle");
		rifle->settings()["itemIndex"] = "3";
		rifle->settings()["ammo.magSize"] = "3";
		rifle->settings()["ammo.nrOfMags"] = "4";
		rifle->settings()["ammo.reloadTime"] = "1";
		world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
		kit->children().push_back({"eu_ar_rifle", {}, {}});
		range.world->autoReload = autoReload;
		CHECK(range.world->spawnPlayer(2) != nullptr);
		for (int i = 0; i < 30; ++i) {
			range.world->tick(1 / 30.0f); // drawn
		}
		game::SoldierInput spray;
		spray.fire = true;
		spray.aimPitch = 45;
		for (int i = 0; i < 30 && range.world->playerWeapon()->roundsInMag() > 0; ++i) {
			range.world->setPlayerInput(spray);
			range.world->tick(1 / 30.0f);
		}
		CHECK(range.world->playerWeapon()->roundsInMag() == 0);
		for (int i = 0; i < 45; ++i) {
			range.world->setPlayerInput({});
			range.world->tick(1 / 30.0f);
		}
		CHECK(range.world->playerWeapon()->roundsInMag() == (autoReload ? 3 : 0));
		CHECK(range.world->playerWeapon()->magsLeft() == (autoReload ? 2 : 3));
	}
	// The guided launcher: one round, busy until the trigger is let go.
	Range range;
	range.templates.registerType(6, "Kit");
	world::ObjectTemplate* launcher = range.templates.create("GenericFireArm", "eu_av");
	launcher->settings()["itemIndex"] = "3";
	launcher->settings()["projectileTemplate"] = "bullet";
	launcher->settings()["velocity"] = "50";
	launcher->settings()["ammo.magSize"] = "1";
	launcher->settings()["ammo.nrOfMags"] = "6";
	launcher->settings()["ammo.reloadTime"] = "1";
	launcher->settings()["fire.busyUntilButtonRelease"] = "1";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault"); // the spawn's kit
	kit->children().push_back({"eu_av", {}, {}});
	CHECK(range.world->spawnPlayer(2) != nullptr);
	for (int i = 0; i < 30; ++i) {
		range.world->tick(1 / 30.0f);
	}
	game::SoldierInput hold;
	hold.fire = true;
	hold.aimPitch = 45;
	for (int i = 0; i < 30; ++i) {
		range.world->setPlayerInput(hold);
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->playerWeapon()->roundsInMag() == 0);
	CHECK(!range.world->playerWeapon()->reloading()); // held: the wire stays
	hold.reload = true; // nor does the key reload it
	range.world->setPlayerInput(hold);
	range.world->tick(1 / 30.0f);
	CHECK(!range.world->playerWeapon()->reloading());
	for (int i = 0; i < 3; ++i) {
		range.world->setPlayerInput({});
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->playerWeapon()->reloading()); // let go: the auto reload
}

// The EU assault's under-rifle launcher (eu_ar_rocket: busyUntilButtonRelease,
// magazines linked with eu_ar_shotgun): its last round, the trigger let go,
// starts the auto reload.
TEST(GameWorld_AutoReloadLinkedLauncher)
{
	for (const bool linked : {false, true}) {
		Range range;
		range.templates.registerType(6, "Kit");
		world::ObjectTemplate* rocket = range.templates.create("GenericFireArm", "eu_ar_rocket");
		rocket->settings()["itemIndex"] = "3";
		rocket->settings()["projectileTemplate"] = "bullet";
		rocket->settings()["velocity"] = "50";
		rocket->settings()["fire.roundsPerMinute"] = "100";
		rocket->settings()["fire.busyUntilButtonRelease"] = "1";
		rocket->settings()["ammo.magSize"] = "3";
		rocket->settings()["ammo.nrOfMags"] = "5";
		rocket->settings()["ammo.reloadTime"] = "3.75";
		world::ObjectTemplate* shotgun = range.templates.create("GenericFireArm", "eu_ar_shotgun");
		shotgun->settings()["itemIndex"] = "5";
		shotgun->settings()["projectileTemplate"] = "bullet";
		shotgun->settings()["velocity"] = "50";
		shotgun->settings()["ammo.magSize"] = "3";
		shotgun->settings()["ammo.nrOfMags"] = "5";
		shotgun->settings()["ammo.reloadTime"] = "4.5";
		if (linked) {
			rocket->settings()["ammo.magLinkWeapon"] = "eu_ar_shotgun";
			shotgun->settings()["ammo.magLinkWeapon"] = "eu_ar_rocket";
		}
		world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
		kit->children().push_back({"eu_ar_rocket", {}, {}});
		kit->children().push_back({"eu_ar_shotgun", {}, {}});
		CHECK(range.world->spawnPlayer(2) != nullptr);
		for (int i = 0; i < 60; ++i) {
			range.world->tick(1 / 30.0f);
		}
		game::SoldierInput click;
		click.fire = true;
		click.aimPitch = 45;
		// A press and a release per round, the rate's wait between.
		for (int i = 0; i < 200 && range.world->playerWeapon()->roundsInMag() > 0; ++i) {
			range.world->setPlayerInput(i % 20 < 3 ? click : game::SoldierInput {});
			range.world->tick(1 / 30.0f);
		}
		CHECK(range.world->playerWeapon()->roundsInMag() == 0);
		bool reloaded = false;
		for (int i = 0; i < 90 && !reloaded; ++i) {
			range.world->setPlayerInput({});
			range.world->tick(1 / 30.0f);
			reloaded = range.world->playerWeapon()->reloading();
		}
		CHECK(reloaded);
	}
}

// The ammo ability refills every firearm of the soldier's kit (0x004cf7b0:
// the player's item containers' items through interface 0x94c0 slot 0x88,
// 0x005f5110), not only the one in hand: a put-away rifle gets its
// magazine back from an ammo hub while the soldier holds his pistol.
TEST(GameWorld_AmmoRefillsPutAwayWeapons)
{
	Range range;
	range.templates.registerType(6, "Kit");
	world::ObjectTemplate* hub = range.templates.create("GenericFireArm", "unl_hub_ammo");
	hub->settings()["itemIndex"] = "4";
	hub->settings()["projectileTemplate"] = "unl_hub_ammo_stationary";
	hub->settings()["ammo.replenishingType"] = "RTAmmo";
	hub->settings()["ammo.abilityRadius"] = "4";
	hub->settings()["ammo.abilityStrength"] = "50";
	hub->settings()["ammo.magSize"] = "1";
	hub->settings()["fire.roundsPerMinute"] = "60";
	range.templates.create("GenericProjectile", "unl_hub_ammo_stationary")->settings()["armor.maxHitPoints"] = "100";
	world::ObjectTemplate* rifle = range.templates.find("eu_ar_rifle");
	rifle->settings()["itemIndex"] = "3";
	rifle->settings()["ammo.magSize"] = "5";
	rifle->settings()["ammo.nrOfMags"] = "4";
	rifle->settings()["ammo.reloadTime"] = "0.5";
	world::ObjectTemplate* pistol = range.templates.find("as_ar_rifle"); // the sidearm
	pistol->settings()["itemIndex"] = "2";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault"); // the spawn's kit
	for (const char* item : {"eu_ar_rifle", "as_ar_rifle", "unl_hub_ammo"}) {
		kit->children().push_back({item, {}, {}});
	}
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const auto press = [&](game::SoldierInput input) {
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		range.world->setPlayerInput({});
		range.world->tick(1 / 30.0f);
	};
	for (int i = 0; i < 30; ++i) {
		range.world->tick(1 / 30.0f);
	}
	// A magazine of the rifle spent (the auto reload takes the next).
	game::SoldierInput spray;
	spray.fire = true;
	spray.aimPitch = 45;
	for (int i = 0; i < 60; ++i) {
		range.world->setPlayerInput(spray);
		range.world->tick(1 / 30.0f);
		if (range.world->playerWeapon()->magsLeft() < 3 && range.world->playerWeapon()->roundsInMag() == 5) {
			break;
		}
	}
	for (int i = 0; i < 30; ++i) {
		range.world->setPlayerInput({});
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->playerWeapon()->magsLeft() == 2);
	game::SoldierInput take;
	take.selectItem = 4;
	press(take);
	game::SoldierInput fire;
	fire.fire = true;
	press(fire);
	CHECK(range.world->supplyObjects().size() == 1);
	take.selectItem = 2; // the sidearm in hand, the rifle put away
	press(take);
	for (int i = 0; i < 30 * 4; ++i) {
		range.world->tick(1 / 30.0f);
	}
	take.selectItem = 3;
	press(take);
	CHECK(range.world->playerWeapon()->magsLeft() == 3);
}

// A weapon's ammunition is the same before its first draw and after it, by
// nrOfMags (the loaded magazine counted) and with the unlocks' extra
// magazines.
TEST(GameWorld_AmmunitionBeforeTheFirstDraw)
{
	struct Case {
		int magSize, nrOfMags, extra, rounds, magsLeft;
	};
	for (const Case& c : {Case {5, 0, 0, 5, 0}, Case {5, 1, 0, 5, 0}, Case {5, 2, 0, 10, 1}, Case {5, -1, 0, 5, -1},
			 Case {-1, -1, 0, -1, -1}, Case {1, 1, 1, 2, 1}, Case {1, 0, 1, 1, 0}, Case {5, -1, 1, 5, -1}}) {
		Range range;
		range.templates.registerType(6, "Kit");
		range.templates.registerType(7, "ItemContainer");
		range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
		world::ObjectTemplate* sensor = range.templates.find("as_ar_rifle");
		sensor->settings()["itemIndex"] = "2";
		sensor->settings()["ammo.magSize"] = std::to_string(c.magSize);
		sensor->settings()["ammo.nrOfMags"] = std::to_string(c.nrOfMags);
		world::ObjectTemplate* unlock = range.templates.create("ItemContainer", "UnlockSensor");
		unlock->settings()["ability.addExtraAmmoItem.list"] = "as_ar_rifle 0 " + std::to_string(c.extra) + " 0;";
		world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
		for (const char* item : {"eu_ar_rifle", "as_ar_rifle", "UnlockSensor"}) {
			kit->children().push_back({item, {}, {}});
		}
		const int player = range.world->addPlayer("Scout", 2, true);
		range.world->setKit(player, "EU_Assault", "us_light_soldier");
		range.world->setUnlocks(player, {"UnlockSensor"});
		CHECK(range.world->spawnSoldier(player));
		const auto check = [&](bool drawn) {
			bool found = false;
			for (const game::GameWorld::WeaponAmmo& ammo : range.world->weaponAmmo(player)) {
				if (ammo.weapon == "as_ar_rifle") {
					found = true;
					CHECK(ammo.inHand == drawn && ammo.rounds == c.rounds && ammo.magsLeft == c.magsLeft);
					CHECK(ammo.inMag == c.magSize && ammo.magazines == (c.nrOfMags < 0 ? -1 : c.nrOfMags + c.extra));
				}
			}
			CHECK(found);
		};
		check(false);
		game::SoldierInput draw;
		draw.selectItem = 2;
		range.world->setInput(player, draw);
		range.world->tick(1 / 30.0f);
		range.world->setInput(player, {});
		range.world->tick(1 / 30.0f);
		check(true);
	}
}

// ammo.magLinkWeapon reaches the sibling before it was ever drawn: it isn't
// full when it is.
TEST(GameWorld_LinkedMagazineBeforeTheFirstDraw)
{
	Range range;
	range.templates.registerType(6, "Kit");
	const std::pair<const char*, const char*> items[] = {{"eu_ar_rifle", "3"}, {"as_ar_rifle", "2"}};
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	for (const auto& [name, slot] : items) {
		world::ObjectTemplate* gun = range.templates.find(name);
		gun->settings()["itemIndex"] = slot;
		gun->settings()["ammo.magSize"] = "3";
		gun->settings()["ammo.nrOfMags"] = "4";
		gun->settings()["ammo.reloadTime"] = "0.2";
		kit->children().push_back({name, {}, {}});
	}
	range.templates.find("eu_ar_rifle")->settings()["ammo.magLinkWeapon"] = "as_ar_rifle";
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const auto sibling = [&] {
		for (const game::GameWorld::WeaponAmmo& ammo : range.world->weaponAmmo(range.world->localPlayer())) {
			if (ammo.weapon == "as_ar_rifle") {
				return std::make_pair(ammo.inMag, ammo.magsLeft);
			}
		}
		return std::make_pair(-9, -9);
	};
	CHECK(sibling() == std::make_pair(3, 3));
	game::SoldierInput input;
	input.fire = true;
	input.aimPitch = 45;
	for (int i = 0; i < 60 && range.world->playerWeapon()->roundsInMag() == 3; ++i) {
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
	}
	CHECK(sibling() == std::make_pair(2, 3));
	input = {};
	input.reload = true;
	range.world->setPlayerInput(input);
	for (int i = 0; i < 15; ++i) {
		range.world->tick(1 / 30.0f);
		range.world->setPlayerInput({});
	}
	CHECK(range.world->playerWeapon()->magsLeft() == 2 && sibling() == std::make_pair(3, 2));
	input = {};
	input.selectItem = 2;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	CHECK(range.world->playerWeapon()->roundsInMag() == 3 && range.world->playerWeapon()->magsLeft() == 2);
}

// The Remaster's motion sensor (1 x 1, reloadTime 0, autoReload): one, none
// left after it, and an ammo hub gives back that one and no more.
TEST(GameWorld_SingleRoundWithoutReloadTimeIsRefilledOnce)
{
	Range range;
	range.templates.registerType(6, "Kit");
	world::ObjectTemplate* hub = range.templates.create("GenericFireArm", "unl_hub_ammo");
	hub->settings()["itemIndex"] = "4";
	hub->settings()["ammo.replenishingType"] = "RTAmmo";
	hub->settings()["ammo.abilityRadius"] = "4";
	hub->settings()["ammo.abilityStrength"] = "50";
	hub->settings()["ammo.magSize"] = "1";
	world::ObjectTemplate* sensor = range.templates.find("eu_ar_rifle");
	sensor->settings()["itemIndex"] = "3";
	sensor->settings()["ammo.magSize"] = "1";
	sensor->settings()["ammo.nrOfMags"] = "1";
	sensor->settings()["ammo.reloadTime"] = "0";
	sensor->settings()["ammo.autoReload"] = "1";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"unl_hub_ammo", {}, {}});
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const auto select = [&](int slot, int ticks) {
		game::SoldierInput input;
		input.selectItem = slot;
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		range.world->setPlayerInput({});
		for (int i = 0; i < ticks; ++i) {
			range.world->tick(1 / 30.0f);
		}
	};
	const auto throws = [&] {
		int shots = 0;
		for (int i = 0; i < 90; ++i) {
			game::SoldierInput input;
			input.aimPitch = 45;
			input.fire = i % 4 < 2;
			const int before = range.world->playerWeapon()->roundsInAll();
			range.world->setPlayerInput(input);
			range.world->tick(1 / 30.0f);
			shots += range.world->playerWeapon()->roundsInAll() < before ? 1 : 0;
		}
		range.world->setPlayerInput({});
		return shots;
	};
	select(3, 30);
	CHECK(throws() == 1 && range.world->playerWeapon()->roundsInAll() == 0);
	select(4, 150); // the hub in hand: far more than one load
	select(3, 30);
	CHECK(range.world->playerWeapon()->roundsInAll() == 1 && range.world->playerWeapon()->magsLeft() == 0);
	CHECK(throws() == 1 && range.world->playerWeapon()->roundsInAll() == 0);
}

TEST(GameWorld_PortableShield)
{
	// unl_port_shield: its projectile (portable_shield) has mesh physics and
	// 600 hit points: it is set down ahead, a second replaces the first, and
	// shot to pieces it is gone.
	Range range;
	range.templates.registerType(6, "Kit");
	world::ObjectTemplate* gadget = range.templates.create("GenericFireArm", "unl_port_shield");
	gadget->settings()["itemIndex"] = "5";
	gadget->settings()["projectileTemplate"] = "portable_shield";
	gadget->settings()["ammo.magSize"] = "1";
	gadget->settings()["ammo.reloadTime"] = "0.1";
	world::ObjectTemplate* shield = range.templates.create("GenericProjectile", "portable_shield");
	shield->settings()["physicsType"] = "Mesh";
	shield->settings()["armor.maxHitPoints"] = "600";
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"unl_port_shield", {}, {}});
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const auto shields = [&] {
		std::vector<uint32_t> found;
		for (const auto& object : range.objects.objects()) {
			if (object->objectTemplate()->name() == "portable_shield") {
				found.push_back(object->id());
			}
		}
		return found;
	};
	const auto use = [&](game::SoldierInput input) {
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		range.world->setPlayerInput({});
		for (int i = 0; i < 10; ++i) {
			range.world->tick(1 / 30.0f);
		}
	};
	game::SoldierInput take;
	take.selectItem = 5;
	use(take);
	game::SoldierInput fire;
	fire.fire = true;
	use(fire);
	CHECK(shields().size() == 1);
	CHECK(std::abs(range.objects.find(shields()[0])->position().z - 1) < 0.1f); // a metre ahead
	use(fire);
	CHECK(shields().size() == 1);
	range.world->setHitPoints(shields()[0], 0);
	CHECK(shields().empty());
}

TEST(GameWorld_ActiveCamouflage)
{
	// unl_active_camo (CamouflageAmmoComp): cloaked while the trigger is
	// held, until its heat runs out (0.005 a tick-round, cooling 0.08 a
	// second); a bot facing the cloaked soldier 20 m off doesn't see it.
	Range range;
	range.templates.registerType(6, "Kit");
	world::ObjectTemplate* camo = range.templates.create("GenericFireArm", "unl_active_camo");
	camo->settings()["itemIndex"] = "5";
	camo->settings()["ammo.magSize"] = "-1";
	camo->settings()["fire.roundsPerMinute"] = "1800";
	camo->settings()["heatAddWhenFire"] = "0.02";
	camo->settings()["coolDownPerSec"] = "0.08";
	camo->settings()["overheatPenalty"] = "1.5";
	camo->components().push_back("CamouflageAmmoComp");
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	range.templates.find("as_ar_rifle")->settings()["itemIndex"] = "3";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"unl_active_camo", {}, {}});
	CHECK(range.world->spawnPlayer(2) != nullptr);
	game::SoldierInput input;
	input.selectItem = 5;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	input = {};
	input.fire = true;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	game::GameWorld::PlayerInfo me;
	range.world->playerInfo(range.world->localPlayer(), me);
	CHECK(me.cloaked && range.objects.find(me.soldier)->hidden());

	// A PAC bot 20 m ahead, facing the soldier: it doesn't see it.
	Console console;
	game::BotSettings settings;
	game::registerBotConsoleMethods(console, settings);
	std::string out;
	console.execute("aiSettings.setDiscoverCloakedEnemiesDistance 3.0", out);
	game::BotManager bots(*range.world, settings);
	const int bot = range.world->addPlayer("Bot", 1, true);
	CHECK(range.world->spawnSoldier(bot));
	game::GameWorld::PlayerInfo info;
	range.world->playerInfo(bot, info);
	range.world->setSoldierPosition(info.soldier, {0, 0, 20});
	bots.update(1 / 30.0f);
	CHECK(bots.target(bot) == -1);

	// The heat runs out after about 50 ticks: it shows again.
	for (int i = 0; i < 60; ++i) {
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
	}
	range.world->playerInfo(range.world->localPlayer(), me);
	CHECK(!me.cloaked && !range.objects.find(me.soldier)->hidden());
}

TEST(GameWorld_ActiveCamouflageSoundAndCloakedObjects)
{
	Range range;
	range.templates.registerType(6, "Kit");
	world::ObjectTemplate* camo = range.templates.create("GenericFireArm", "unl_active_camo");
	camo->settings()["itemIndex"] = "5";
	camo->settings()["ammo.magSize"] = "-1";
	camo->settings()["fire.addFireRate"] = "2";
	camo->settings()["delayToUse"] = "0.2";
	camo->settings()["heatAddWhenFire"] = "0.02";
	camo->settings()["coolDownPerSec"] = "0.08";
	camo->settings()["overheatPenalty"] = "1.5";
	camo->components().push_back("CamouflageAmmoComp");
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"unl_active_camo", {}, {}});
	CHECK(range.world->spawnPlayer(2) != nullptr);

	game::SoldierInput input;
	input.selectItem = 5;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	CHECK(range.objects.find(range.world->playerWeaponObject())->objectTemplate()->name() == "unl_active_camo");
	(void)range.world->takeWeaponSounds(); // drain deploy sound

	// Hold fire through the remaining 5 ticks of the 0.2 s (6 tick) deploy delay:
	// no premature cloak or fire sound (1 tick elapsed on the select tick).
	input = {};
	input.fire = true;
	int fireSoundsDuringDelay = 0;
	for (int i = 0; i < 5; ++i) {
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		for (const game::GameWorld::WeaponSoundEvent& e : range.world->takeWeaponSounds()) {
			if (e.kind == game::GameWorld::WeaponSoundEvent::Fire) {
				++fireSoundsDuringDelay;
			}
		}
	}
	game::GameWorld::PlayerInfo me;
	range.world->playerInfo(range.world->localPlayer(), me);
	CHECK(fireSoundsDuringDelay == 0);
	CHECK(!me.cloaked);

	// Next tick: cloak engages and emits WeaponSoundEvent::Fire for active camo.
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	const auto events = range.world->takeWeaponSounds();
	int fireSounds = 0;
	for (const game::GameWorld::WeaponSoundEvent& e : events) {
		if (e.kind == game::GameWorld::WeaponSoundEvent::Fire && e.weapon == "unl_active_camo" && e.object == me.soldier) {
			++fireSounds;
		}
	}
	range.world->playerInfo(range.world->localPlayer(), me);
	CHECK(fireSounds == 1);
	CHECK(me.cloaked);
	CHECK(range.world->isCloakedObject(me.soldier));
	CHECK(me.weapon != 0 && range.world->isCloakedObject(me.weapon));

	// Releasing fire uncloaks immediately and stops emitting fire sound events.
	input.fire = false;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	int fireSoundsAfterRelease = 0;
	for (const game::GameWorld::WeaponSoundEvent& e : range.world->takeWeaponSounds()) {
		if (e.kind == game::GameWorld::WeaponSoundEvent::Fire) {
			++fireSoundsAfterRelease;
		}
	}
	range.world->playerInfo(range.world->localPlayer(), me);
	CHECK(!me.cloaked);
	CHECK(!range.world->isCloakedObject(me.soldier));
	CHECK(!range.world->isCloakedObject(me.weapon));
	CHECK(fireSoundsAfterRelease == 0);
}

TEST(GameWorld_GuidedMissileFollowsTheAim)
{
	// eu_av_missile: seek.targetType TTUnique, follow.maxYaw 0.45. Fired
	// north, the shooter then turns 30 degrees right: the missile turns
	// after the aim, no faster than 0.45 degrees a tick (DefaultFollowComp,
	// 0x005ecb30: 13.5 degrees a second).
	Range range;
	world::ObjectTemplate* rifle = range.templates.find("eu_ar_rifle");
	rifle->settings()["projectileTemplate"] = "missile";
	rifle->settings()["velocity"] = "40";
	world::ObjectTemplate* missile = range.templates.create("GenericProjectile", "missile");
	missile->settings()["seek.targetType"] = "TTUnique";
	missile->settings()["seek.trackingDelay"] = "0.01";
	missile->settings()["follow.maxYaw"] = "0.45";
	missile->settings()["follow.maxPitch"] = "0.85";
	missile->settings()["gravityModifier"] = "0";
	missile->settings()["timeToLive"] = "CRD_NONE/10/0/0";
	missile->settings()["damage"] = "100";
	CHECK(range.world->spawnPlayer(2) != nullptr);
	game::SoldierInput input;
	input.fire = true;
	input.aimPitch = 3;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	input.fire = false;
	input.turn = 30;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	input.turn = 0;
	range.world->setPlayerInput(input);
	for (int i = 0; i < 30; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->projectiles().size() == 1);
	if (!range.world->projectiles().empty()) {
		const physics::Vec3 v = range.world->projectiles().front().velocity;
		const float heading = std::atan2(v.x, v.z);
		// About a second of turning at 0.45 degrees a tick (0.236 rad), short
		// of the 30 degrees (0.52).
		CHECK(heading > 0.22f && heading < 0.26f);
	}
}

TEST(GameWorld_GuidedMissileFollowsTheActiveCamera)
{
	// 0x005e2e20 steers the wire-guided round from the player's active
	// camera, not the soldier's eye: fired north with the soldier looking
	// north, a camera looking 30 degrees right draws the missile that way.
	Range range;
	world::ObjectTemplate* rifle = range.templates.find("eu_ar_rifle");
	rifle->settings()["projectileTemplate"] = "missile";
	rifle->settings()["velocity"] = "40";
	world::ObjectTemplate* missile = range.templates.create("GenericProjectile", "missile");
	missile->settings()["seek.targetType"] = "TTUnique";
	missile->settings()["seek.trackingDelay"] = "0.01";
	missile->settings()["follow.maxYaw"] = "0.45";
	missile->settings()["follow.maxPitch"] = "0.85";
	missile->settings()["gravityModifier"] = "0";
	missile->settings()["timeToLive"] = "CRD_NONE/10/0/0";
	missile->settings()["damage"] = "100";
	CHECK(range.world->spawnPlayer(2) != nullptr);
	game::SoldierInput input;
	input.fire = true;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	input.fire = false;
	range.world->setPlayerInput(input);
	const float yaw = 30.0f * 3.14159265f / 180.0f;
	for (int i = 0; i < 30; ++i) {
		range.world->setCamera({0, 1.6f, 0}, {std::sin(yaw), 0, std::cos(yaw)});
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->projectiles().size() == 1);
	if (!range.world->projectiles().empty()) {
		const physics::Vec3 v = range.world->projectiles().front().velocity;
		CHECK(std::atan2(v.x, v.z) > 0.2f);
	}
}

// A hand launcher's wire (TSWireGuided) steers zoomed or not: LPTargetComp's
// update (0x005e2e20) has no zoom test, and the zoom's change (0x005c0da0 ->
// 0x005f5980) only marks +0x20. Putting the launcher away (the firearm's
// disable 0x005c42f0 -> slot 0x64, 0x005e2320) lets the round go for good;
// taking it back doesn't reacquire it.
TEST(GameWorld_InfantryWireGuidanceEndsWhenTheLauncherIsPutAway)
{
	for (const bool aimedAtLaunch : {false, true}) {
		Range range;
		range.templates.registerType(6, "Kit");
		auto* launcher = range.templates.find("eu_ar_rifle");
		launcher->settings()["itemIndex"] = "3";
		launcher->settings()["projectileTemplate"] = "missile";
		launcher->settings()["velocity"] = "40";
		launcher->settings()["ammo.magSize"] = "1";
		launcher->settings()["ammo.nrOfMags"] = "4";
		launcher->settings()["ammo.reloadTime"] = "0.2";
		launcher->settings()["fire.busyUntilButtonRelease"] = "1";
		launcher->settings()["target.targetSystem"] = "TSWireGuided";
		launcher->settings()["target.disableGuidanceOnReload"] = "1";
		world::ObjectTemplate* handgun = range.templates.create("GenericFireArm", "eu_handgun");
		handgun->settings()["itemIndex"] = "2";
		handgun->settings()["projectileTemplate"] = "bullet";
		handgun->settings()["ammo.magSize"] = "12";
		world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
		for (const char* item : {"eu_handgun", "eu_ar_rifle"}) {
			kit->children().push_back({item, {}, {}});
		}
		auto* missile = range.templates.create("GenericProjectile", "missile");
		missile->settings()["seek.targetType"] = "TTUnique";
		missile->settings()["seek.trackingDelay"] = "0.01";
		missile->settings()["follow.maxYaw"] = "0.45";
		missile->settings()["follow.maxPitch"] = "0.85";
		missile->settings()["gravityModifier"] = "0";
		missile->settings()["timeToLive"] = "CRD_NONE/10/0/0";
		CHECK(range.world->spawnPlayer(2) != nullptr);
		range.world->autoReload = true;
		const int player = range.world->localPlayer();
		const auto held = [&] { return range.objects.find(range.world->playerWeaponObject())->objectTemplate()->name(); };
		CHECK(held() == "eu_ar_rifle");
		range.world->setZoomed(player, aimedAtLaunch);
		game::SoldierInput input;
		input.fire = true;
		input.aimPitch = 3;
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		input.turn = 30; // fire still held: the launcher stays busy, no reload
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		input.turn = 0;
		range.world->setPlayerInput(input);
		for (int i = 0; i < 15; ++i) range.world->tick(1 / 30.0f);
		CHECK(range.world->projectiles().size() == 1);
		if (range.world->projectiles().empty()) continue;
		const float first = std::atan2(range.world->projectiles().front().velocity.x,
			range.world->projectiles().front().velocity.z);
		CHECK(!range.world->projectiles().front().wireLost);
		CHECK(first > 0.08f);
		// Fire held: busyUntilButtonRelease keeps the reload off.
		CHECK(range.world->playerWeapon()->roundsInMag() == 0);
		CHECK(!range.world->playerWeapon()->reloading());
		// Out of (or into) the sights: the wire still steers.
		range.world->setZoomed(player, !aimedAtLaunch);
		input.turn = -20;
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		input.turn = 0;
		range.world->setPlayerInput(input);
		for (int i = 0; i < 15; ++i) range.world->tick(1 / 30.0f);
		CHECK(!range.world->projectiles().front().wireLost);
		const float before = std::atan2(range.world->projectiles().front().velocity.x,
			range.world->projectiles().front().velocity.z);
		CHECK(before > first + 0.08f);
		// The handgun: the wire is let go.
		input.selectItem = 2;
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		CHECK(held() == "eu_handgun");
		CHECK(range.world->projectiles().front().wireLost);
		// The launcher back: the released round isn't reacquired.
		input.selectItem = 0;
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		input.selectItem = 3;
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		input.selectItem = 0;
		input.turn = -50;
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		input.turn = 0;
		range.world->setPlayerInput(input);
		for (int i = 0; i < 20; ++i) range.world->tick(1 / 30.0f);
		CHECK(held() == "eu_ar_rifle");
		const auto& released = range.world->projectiles().front();
		CHECK(released.wireLost);
		CHECK(std::fabs(std::atan2(released.velocity.x, released.velocity.z) - before) < 0.01f);
	}
}

// LPTargetComp guides only a volley's main round (eu_av: batchSize 4): 0x005c3cb0 registers it alone, the others seek
// the same laser point themselves. One of them gone changes nothing; the main one gone, its end (0x005e32e0) switches
// the point off and the rest fly straight on, fire held or not.
TEST(GameWorld_WiredVolleyIsLetGoWithItsMainRound)
{
	Range range;
	auto* launcher = range.templates.find("eu_ar_rifle");
	launcher->settings()["projectileTemplate"] = "missile";
	launcher->settings()["velocity"] = "40";
	launcher->settings()["fire.batchSize"] = "4";
	launcher->settings()["ammo.magSize"] = "1";
	launcher->settings()["ammo.nrOfMags"] = "4";
	launcher->settings()["ammo.reloadTime"] = "0.2";
	launcher->settings()["fire.busyUntilButtonRelease"] = "1";
	launcher->settings()["target.targetSystem"] = "TSWireGuided";
	launcher->settings()["target.disableGuidanceOnReload"] = "1";
	auto* missile = range.templates.create("GenericProjectile", "missile");
	missile->settings()["seek.targetType"] = "TTUnique";
	missile->settings()["seek.trackingDelay"] = "0.01";
	missile->settings()["follow.maxYaw"] = "0.45";
	missile->settings()["follow.maxPitch"] = "0.85";
	missile->settings()["gravityModifier"] = "0";
	missile->settings()["timeToLive"] = "CRD_NONE/10/0/0";
	CHECK(range.world->spawnPlayer(2) != nullptr);
	range.world->autoReload = true;
	game::SoldierInput input;
	input.fire = true;
	input.aimPitch = 3;
	// The view turns, then `ticks` pass; how far each round has turned meanwhile.
	const auto turned = [&](float turn, int ticks) {
		std::vector<float> from, by;
		const auto heading = [](const game::Projectile& p) { return std::atan2(p.velocity.x, p.velocity.z); };
		for (const game::Projectile& p : range.world->projectiles()) from.push_back(heading(p));
		for (int i = 0; i < ticks; ++i) {
			input.turn = i ? 0 : turn;
			range.world->setPlayerInput(input);
			range.world->tick(1 / 30.0f);
		}
		for (const game::Projectile& p : range.world->projectiles()) by.push_back(heading(p) - from[by.size()]);
		return by;
	};
	const auto end = [&](size_t round) { // as a hit takes it
		const_cast<game::Projectile&>(range.world->projectiles()[round]).alive = false;
		range.world->tick(1 / 30.0f);
	};
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	CHECK(range.world->projectiles().size() == 4);
	if (range.world->projectiles().size() != 4) return;
	end(2);
	CHECK(range.world->projectiles().size() == 3);
	for (const float by : turned(30, 15)) CHECK(by > 0.08f); // a sub-round gone: the three still steer
	end(0);
	CHECK(range.world->projectiles().size() == 2);
	for (const float by : turned(-50, 15)) CHECK(std::fabs(by) < 0.01f);
	for (const game::Projectile& p : range.world->projectiles()) CHECK(p.wireLost);
	CHECK(!range.world->playerWeapon()->reloading()); // fire held throughout
}

// A wire-guided round that goes out of the shooter's sight stays guided
// (0x005e27a0: a cut line returns at 0x005e2ac5 without moving the target
// and keeps the guided round +0x64): it chases the last point while the
// line is cut and the steering comes back once the line clears (fire held
// throughout, so the launcher's busyUntilButtonRelease keeps the reload off).
TEST(GameWorld_WireGuidanceSurvivesLostSight)
{
	Range range;
	bool wall = false;
	const auto height = [&wall](float, float z) { return wall && z > 3 && z < 7 ? 30.0f : 0.0f; };
	range.world->enablePhysics(range.files, range.collisionTemplates,
		{height, [height](float x, float z, physics::Vec3& normal) {
			 normal = {0, 1, 0};
			 return height(x, z);
		 }});
	auto* launcher = range.templates.find("eu_ar_rifle");
	launcher->settings()["projectileTemplate"] = "missile";
	launcher->settings()["velocity"] = "40";
	launcher->settings()["ammo.magSize"] = "1";
	launcher->settings()["ammo.nrOfMags"] = "4";
	launcher->settings()["ammo.reloadTime"] = "0.2";
	launcher->settings()["fire.busyUntilButtonRelease"] = "1";
	launcher->settings()["target.targetSystem"] = "TSWireGuided";
	launcher->settings()["target.disableGuidanceOnReload"] = "1";
	auto* missile = range.templates.create("GenericProjectile", "missile");
	missile->settings()["seek.targetType"] = "TTUnique";
	missile->settings()["seek.trackingDelay"] = "0.01";
	missile->settings()["follow.maxYaw"] = "0.45";
	missile->settings()["follow.maxPitch"] = "0.85";
	missile->settings()["gravityModifier"] = "0";
	missile->settings()["timeToLive"] = "CRD_NONE/10/0/0";
	CHECK(range.world->spawnPlayer(2) != nullptr);
	range.world->autoReload = true;
	range.world->setZoomed(range.world->localPlayer(), true);
	game::SoldierInput input;
	input.fire = true;
	input.aimPitch = 3;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f); // fire stays held: the reload would drop the wire
	for (int i = 0; i < 10; ++i) range.world->tick(1 / 30.0f);
	CHECK(range.world->projectiles().size() == 1);
	if (range.world->projectiles().empty()) return;
	CHECK(range.world->projectiles().front().position.z > 10);
	// The wall rises between the shooter and the round; the view turns 30
	// degrees right behind it.
	wall = true;
	input.turn = 30;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	input.turn = 0;
	range.world->setPlayerInput(input);
	for (int i = 0; i < 15; ++i) {
		range.world->tick(1 / 30.0f);
		CHECK(!range.world->projectiles().front().wireLost);
		CHECK(range.world->playerWeapon()->roundsInMag() == 0);
		CHECK(!range.world->playerWeapon()->reloading());
	}
	const auto& hidden = range.world->projectiles().front();
	CHECK(std::fabs(std::atan2(hidden.velocity.x, hidden.velocity.z)) < 0.01f); // the last point: straight on
	wall = false;
	for (int i = 0; i < 15; ++i) range.world->tick(1 / 30.0f);
	const auto& seen = range.world->projectiles().front();
	CHECK(!seen.wireLost);
	CHECK(std::atan2(seen.velocity.x, seen.velocity.z) > 0.08f);
	CHECK(range.world->playerWeapon()->roundsInMag() == 0);
}

// A deployed hub carrying a SupplyObject (unl_hub_medic_stationary's
// Unl_Hub_Medic_Supply: radius 5, healSpeed 4, sharedStorageSize 300)
// works as the supply crates do (0x005d1710, every 0.2 s): 4 per cent of
// the maximum a second, from its storage, not by the gadget's ability.
TEST(GameWorld_HubSupplyObject)
{
	Range range;
	range.templates.registerType(6, "Kit");
	range.templates.registerType(7, "SupplyObject");
	world::ObjectTemplate* hub = range.templates.create("GenericFireArm", "unl_hub_medic");
	hub->settings()["itemIndex"] = "4";
	hub->settings()["projectileTemplate"] = "unl_hub_medic_stationary";
	hub->settings()["ammo.replenishingType"] = "RTHeal";
	hub->settings()["ammo.abilityRadius"] = "4";
	hub->settings()["ammo.abilityStrength"] = "3";
	hub->settings()["ammo.magSize"] = "1";
	hub->settings()["fire.roundsPerMinute"] = "60";
	world::ObjectTemplate* stationary = range.templates.create("GenericProjectile", "unl_hub_medic_stationary");
	stationary->children().push_back({"Unl_Hub_Medic_Supply", {}, {}});
	world::ObjectTemplate* supply = range.templates.create("SupplyObject", "Unl_Hub_Medic_Supply");
	supply->settings()["radius"] = "5";
	supply->settings()["healSpeed"] = "4";
	supply->settings()["sharedStorageSize"] = "300";
	supply->settings()["destroyWhenEmptyStorage"] = "1";
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"unl_hub_medic", {}, {}});
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const uint32_t soldier = range.world->playerObject();
	range.world->setHitPoints(soldier, 40);
	const auto press = [&](game::SoldierInput input) {
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		range.world->setPlayerInput({});
		range.world->tick(1 / 30.0f);
	};
	game::SoldierInput take;
	take.selectItem = 4;
	press(take);
	game::SoldierInput fire;
	fire.fire = true;
	press(fire);
	CHECK(range.world->supplyObjects().size() == 1);
	game::SoldierInput rifle;
	rifle.selectItem = 3;
	press(rifle);
	const float before = range.world->hitPoints(soldier);
	for (int i = 0; i < 60; ++i) {
		range.world->tick(1 / 30.0f);
	}
	std::printf("  hub supply: %.1f -> %.1f in 2 s\n", before, range.world->hitPoints(soldier));
	CHECK(std::abs(range.world->hitPoints(soldier) - (before + 8)) < 1.0f); // 2 s at 4 a second
}

// The driver's inputs (0x005ca2e0): x (1 - EMP level / empDamageNumStep),
// all gone above level 1 for an auto-controlled one; x
// criticalDamageScaleModifier below criticalDamage with
// scaleInputOnCriticalDamage.
TEST(GameWorld_DriverInputUnderEmp)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "PlayerControlObject");
	world::ObjectTemplate* car = templates.create("PlayerControlObject", "car");
	car->settings()["armor.takesEmpDamage"] = "1";
	car->settings()["armor.criticalDamage"] = "150";
	CHECK(game::GameWorld::driverInputScale(0, 500, *car) == 1);
	CHECK(game::GameWorld::driverInputScale(3, 500, *car) == 0);
	CHECK(std::abs(game::GameWorld::driverInputScale(1.5f, 500, *car) - 1.0f / 3) < 1e-6f); // level 2
	CHECK(std::abs(game::GameWorld::driverInputScale(0.2f, 500, *car) - 2.0f / 3) < 1e-6f);
	car->settings()["scaleInputOnCriticalDamage"] = "1";
	car->settings()["criticalDamageScaleModifier"] = "0.5";
	CHECK(game::GameWorld::driverInputScale(0, 100, *car) == 0.5f && game::GameWorld::driverInputScale(0, 200, *car) == 1);
	car->settings()["autoControllerTemplateName"] = "SentryGun";
	CHECK(game::GameWorld::driverInputScale(1, 500, *car) == 1 && game::GameWorld::driverInputScale(2, 500, *car) == 0);
}

// A commander's crate (0x005d0790 -> 0x0043d9c0) meeting a vehicle its
// spawner made under 3 s ago (0x0043ce80: interface 0xc4c5 slot 0xbc, the
// time 0x005aeb80 stamps) is removed; meeting an older one or the ground,
// it lands: its supply_parachute is disabled and its lifetime starts.
TEST(GameWorld_SupplyCrateMeetingAFreshSpawnGoes)
{
	Level level;
	level.templates.registerType(4, "SupplyObject");
	level.templates.registerType(5, "Bundle");
	level.templates.create("Bundle", "supply_parachute");
	world::ObjectTemplate* box = level.templates.create("SupplyObject", "supply_crate");
	box->settings()["hasMobilePhysics"] = "1";
	box->children().push_back({"supply_parachute", {}, {}});
	game::GameWorld world(level.templates, level.objects);
	world.startRound();
	world.tick(1 / 30.0f);
	const world::Object* tank = level.objects.objects().back().get();
	CHECK(tank->objectTemplate()->name() == "tank_us");
	CHECK(world.commanderAction(2, game::GameWorld::CommanderAbility::Supplies, 100, 100, true));
	CHECK(world.supplyCrates().size() == 1);
	const uint32_t first = world.supplyCrates()[0];
	world.supplyObjectContact(first, tank->id());
	world.tick(1 / 30.0f);
	CHECK(world.supplyCrates().empty() && !level.objects.find(first));
	for (int i = 0; i < 30 * 61; ++i) {
		world.tick(1 / 30.0f);
	}
	CHECK(world.commanderAction(2, game::GameWorld::CommanderAbility::Supplies, 100, 100, true));
	const uint32_t second = world.supplyCrates()[0];
	const world::Object* crate = level.objects.find(second);
	CHECK(crate && !crate->childDisabled("supply_parachute"));
	world.supplyObjectContact(second, tank->id()); // spawned a minute ago
	world.tick(1 / 30.0f);
	CHECK(world.supplyCrates().size() == 1 && crate->childDisabled("supply_parachute"));
}

// The abandoned vehicle's time to live (the spawn's PlayerControlObject
// slots 0xa4/0xb8/0xc0, its check 0x005c8ba0 every half second): by its
// spawner (within `distance`) the countdown stays full; away from it, it
// runs down, and then the vehicle loses 25 hit points every half second
// (0.5 x the spawner's 50 at +0x2f0) until it is destroyed.
TEST(GameWorld_AbandonedVehiclesTimeOut)
{
	Level level;
	world::ObjectTemplate* spawner = level.templates.find("spawner_tank");
	spawner->settings()["timeToLive"] = "2";
	spawner->settings()["distance"] = "5";
	level.templates.find("tank_us")->settings()["armor.maxHitPoints"] = "100";
	game::GameWorld world(level.templates, level.objects);
	world.startRound();
	world.tick(1 / 30.0f);
	world::Object* tank = level.objects.objects().back().get();
	CHECK(tank->objectTemplate()->name() == "tank_us");
	CHECK(world.timeToLiveLeft(tank->id()) == 2);
	for (int i = 0; i < 30 * 4; ++i) {
		world.tick(1 / 30.0f);
	}
	CHECK(world.timeToLiveLeft(tank->id()) == 2); // by the spawner
	tank->setPosition({60, 5, 20});
	for (int i = 0; i < 30 * 5 + 15; ++i) {
		world.tick(1 / 30.0f);
	}
	// Checked again within 5 s (the spawner's wait), then every half second:
	// four checks empty it, each one after takes 25.
	std::fprintf(stderr, "  left %.1f s, %.0f hit points\n", world.timeToLiveLeft(tank->id()), world.hitPoints(tank->id()));
	CHECK(world.timeToLiveLeft(tank->id()) <= 0);
	CHECK(world.hitPoints(tank->id()) < 100);
	for (int i = 0; i < 30 * 3; ++i) {
		world.tick(1 / 30.0f);
	}
	CHECK(!level.objects.find(tank->id()) || level.objects.find(tank->id())->destroyed());
}

// holdObject (the end of 0x005af230): the spawner holds its last spawn at
// the spot until its first Engine turns; without an Engine it lets go at once.
TEST(GameWorld_SpawnerHoldsItsObject)
{
	for (int engine = 0; engine < 2; ++engine) {
		Level level;
		level.templates.find("spawner_tank")->settings()["holdObject"] = "1";
		if (engine) {
			level.templates.registerType(4, "Engine");
			level.templates.create("Engine", "tank_engine");
			level.templates.find("tank_us")->children().push_back({"tank_engine", {}, {}});
		}
		game::GameWorld world(level.templates, level.objects);
		world.startRound();
		world.tick(1 / 30.0f);
		world::Object* tank = level.objects.objects().back().get();
		tank->setPosition({40, 5, 20});
		world.tick(1 / 30.0f);
		CHECK(world.spawners()[0]->holding() == (engine == 1));
		CHECK((tank->position().x == 10) == (engine == 1));
	}
}

namespace {

// A collision mesh of one part whose LODs of types 0, 1 and 2 (projectiles,
// vehicles, soldiers) are all `faces` over `vertices`, boxed by them.
physics::CollisionMeshFile panelMesh(std::vector<std::array<float, 3>> vertices, std::vector<physics::CollisionFace> faces)
{
	physics::CollisionSubGeometry part;
	for (uint32_t type = 0; type < 3; ++type) {
		physics::CollisionLod lod;
		lod.collisionType = type;
		lod.boundsMin = {1e9f, 1e9f, 1e9f};
		lod.boundsMax = {-1e9f, -1e9f, -1e9f};
		for (const auto& v : vertices) {
			for (size_t k = 0; k < 3; ++k) {
				lod.boundsMin[k] = std::min(lod.boundsMin[k], v[k]);
				lod.boundsMax[k] = std::max(lod.boundsMax[k], v[k]);
			}
		}
		lod.vertices = vertices;
		lod.faces = faces;
		part.lods.push_back(lod);
	}
	physics::CollisionGeometry geometry;
	geometry.subGeometries = {part};
	physics::CollisionMeshFile mesh;
	mesh.version = 10;
	mesh.geometries = {geometry};
	return mesh;
}

// A wall in the x-y plane, `half` wide each way and `height` up, faced both ways.
physics::CollisionMeshFile wallMesh(float half, float height)
{
	return panelMesh({{-half, 0, 0}, {half, 0, 0}, {half, height, 0}, {-half, height, 0}},
		{{{0, 1, 2}, 0}, {{0, 2, 3}, 0}, {{0, 2, 1}, 0}, {{0, 3, 2}, 0}});
}

// A closed box `half` each way round the origin (faces wound outwards).
physics::CollisionMeshFile boxMesh(float half)
{
	const float h = half;
	return panelMesh({{-h, -h, -h}, {h, -h, -h}, {h, h, -h}, {-h, h, -h}, {-h, -h, h}, {h, -h, h}, {h, h, h}, {-h, h, h}},
		{{{0, 2, 1}, 0}, {{0, 3, 2}, 0}, {{4, 5, 6}, 0}, {{4, 6, 7}, 0}, {{0, 1, 5}, 0}, {{0, 5, 4}, 0},
			{{3, 6, 2}, 0}, {{3, 7, 6}, 0}, {{0, 4, 7}, 0}, {{0, 7, 3}, 0}, {{1, 2, 6}, 0}, {{1, 6, 5}, 0}});
}

// boxMesh with its faces' normals ((c - b) x (b - a), CollisionWorld) out
// of the box, as the shipped meshes': the scene's rays count only faces
// crossed from the front (0x006fb610).
physics::CollisionMeshFile solidBoxMesh(float half)
{
	physics::CollisionMeshFile mesh = boxMesh(half);
	for (physics::CollisionLod& lod : mesh.geometries[0].subGeometries[0].lods) {
		for (physics::CollisionFace& face : lod.faces) {
			std::swap(face.vertices[1], face.vertices[2]);
		}
	}
	return mesh;
}

void makeMobile(world::ObjectTemplate& t, const char* mesh)
{
	t.settings()["collisionMesh"] = mesh;
	t.settings()["hasMobilePhysics"] = "1";
	t.settings()["physicsType"] = "Mesh";
}

} // namespace

TEST(GameWorld_SquadMemberSpawnsIntoSeatedLeadersVehicle)
{
	Range range;
	range.templates.registerType(20, "PlayerControlObject");
	range.templates.registerType(23, "Engine");
	range.templates.create("Engine", "squad_apc_engine")->settings()["engineType"] = "c_ETCar";
	range.collisionTemplates.add("squad_apc_mesh", boxMesh(1));
	world::ObjectTemplate* apc = range.templates.create("PlayerControlObject", "squad_apc");
	range.addEntry(*apc);
	makeMobile(*apc, "squad_apc_mesh");
	apc->settings()["armor.maxHitPoints"] = "100";
	apc->settings()["seatInformation"] = "driver 0/0/0 0/0/0";
	apc->children().push_back({"squad_apc_passenger", {}, {}});
	range.templates.create("PlayerControlObject", "squad_apc_passenger")->settings()["seatInformation"] =
		"passenger 0/0/0 0/0/0";
	apc->children().push_back({"squad_apc_engine", {}, {}});

	const int leader = range.world->addPlayer("Leader", 2, false);
	const int member = range.world->addPlayer("Member", 2, false);
	const int third = range.world->addPlayer("Third", 2, false);
	CHECK(range.world->joinSquad(leader, range.world->openSquad(2)));
	CHECK(range.world->joinSquad(member, 1));
	CHECK(range.world->joinSquad(third, 1));
	CHECK(range.world->spawnSoldier(leader));
	CHECK(range.world->squadLeaderSpawnActive(member)); // living leader on foot
	game::GameWorld::PlayerInfo info;
	CHECK(range.world->playerInfo(leader, info));
	world::Object* vehicle = range.objects.create(apc, {info.position.x, info.position.y, info.position.z + 3});
	vehicle->setTeam(2);
	range.world->tick(1 / 30.0f);
	range.world->setSoldierPosition(info.soldier, {vehicle->position().x, 0, vehicle->position().z - 3});
	range.world->tick(1 / 30.0f);
	game::SoldierInput enter;
	enter.use = true;
	range.world->setInput(leader, enter);
	range.world->tick(1 / 30.0f);
	range.world->setInput(leader, {});
	range.world->tick(1 / 30.0f);
	CHECK(range.world->playerInfo(leader, info) && info.vehicle == vehicle->id());
	CHECK(range.world->squadLeaderSpawnActive(member)); // human free-seat check, within 5 m

	range.world->setSpawnChoice(member, game::GameWorld::kSpawnOnLeader);
	CHECK(range.world->spawnSoldier(member));
	CHECK(range.world->playerInfo(member, info) && info.vehicle == vehicle->id());
	CHECK(info.seat >= 0);
	CHECK(range.world->vehicleOccupants(vehicle->id()).size() == 2);
	CHECK(!range.world->squadLeaderSpawnActive(third)); // full vehicle is inactive
	range.world->setSpawnChoice(third, game::GameWorld::kSpawnOnLeader);
	CHECK(!range.world->spawnSoldier(third));
	CHECK(range.world->playerInfo(third, info) && !info.alive);
}

TEST(GameWorld_ProjectileImpactUsesIncomingVelocityBeforePenetration)
{
	Range range;
	range.templates.registerType(6, "SimpleObject");
	range.collisionTemplates.add("impact_wall_mesh", wallMesh(2, 3));
	auto* wall = range.templates.create("SimpleObject", "impact_wall");
	wall->settings()["collisionMesh"] = "impact_wall_mesh";
	wall->settings()["mapMaterial.0"] = "42";
	const uint32_t wallId = range.objects.create(wall, {0, 0, 12})->id();
	auto* bullet = range.templates.find("bullet");
	bullet->settings()["gravityModifier"] = "0";
	bullet->settings()["material"] = "38";
	bullet->components().push_back("DefaultPenetrateComp");
	physics::MaterialManager materials;
	materials.define(38).elasticity = 1;
	auto& surface = materials.define(42);
	surface.elasticity = 1;
	surface.damageLoss = 0;
	surface.isOneSided = true;
	surface.penetrationDeviation = 10;
	materials.createCell(38, 42).soundTemplates = {"S_Impact_Direct", "S_Impact_Ricochet"};
	range.world->enablePhysics(range.files, range.collisionTemplates,
		{[](float, float) { return 0.0f; }, [](float, float, physics::Vec3& normal) {
			 normal = {0, 1, 0};
			 return 0.0f;
		 }, {}, {}, {}},
		&materials);
	range.world->startRound();
	for (int i = 0; i < 12; ++i) {
		range.world->tick(1.0f / 30.0f);
		(void)range.world->takeSounds();
	}
	CHECK(range.world->launchProjectile("bullet", {0, 1, 10}, {0, 0, 150}));
	range.world->tick(1.0f / 30.0f);
	CHECK(!range.world->impacts().empty() && range.world->impacts().back().object == wallId);
	CHECK(range.world->projectiles().size() == 1);
	if (!range.world->projectiles().empty()) {
		const auto& velocity = range.world->projectiles().front().velocity;
		CHECK(velocity.z < 0.8f * std::sqrt(physics::lengthSquared(velocity)));
	}
	int direct = 0, ricochet = 0;
	for (const auto& sound : range.world->takeSounds()) {
		direct += sound.sound == "S_Impact_Direct";
		ricochet += sound.sound == "S_Impact_Ricochet";
	}
	CHECK(direct == 1 && ricochet == 0);
}

TEST(GameWorld_ProjectileImpactCooldownFollowsTheProjectile)
{
	Range range;
	range.templates.registerType(6, "SimpleObject");
	range.collisionTemplates.add("impact_wall_mesh", wallMesh(2, 3));
	auto* wall = range.templates.create("SimpleObject", "impact_wall");
	wall->settings()["collisionMesh"] = "impact_wall_mesh";
	wall->settings()["mapMaterial.0"] = "42";
	const uint32_t first = range.objects.create(wall, {0, 0, 12})->id();
	const uint32_t second = range.objects.create(wall, {0, 0, 13})->id();
	const uint32_t third = range.objects.create(wall, {0, 0, 62})->id();
	auto* bullet = range.templates.find("bullet");
	bullet->settings()["gravityModifier"] = "0";
	bullet->settings()["material"] = "38";
	bullet->components().push_back("DefaultPenetrateComp");
	physics::MaterialManager materials;
	auto& surface = materials.define(42);
	surface.damageLoss = 0;
	surface.isOneSided = true;
	surface.penetrationDeviation = 0;
	materials.createCell(38, 42).soundTemplates = {"S_Impact_Wall"};
	range.world->enablePhysics(range.files, range.collisionTemplates,
		{[](float, float) { return 0.0f; }, [](float, float, physics::Vec3& normal) {
			 normal = {0, 1, 0};
			 return 0.0f;
		 }, {}, {}, {}},
		&materials);
	range.world->startRound();
	for (int i = 0; i < 12; ++i) {
		range.world->tick(1.0f / 30.0f);
		(void)range.world->takeSounds();
	}
	const auto takeImpactSounds = [&range] {
		int sounds = 0;
		for (const auto& sound : range.world->takeSounds()) {
			sounds += sound.sound == "S_Impact_Wall";
		}
		return sounds;
	};
	CHECK(range.world->launchProjectile("bullet", {0, 1, 10}, {0, 0, 150}));
	range.world->tick(1.0f / 30.0f);
	const uint32_t firstTick = range.world->ticks();
	CHECK(!range.world->impacts().empty() && range.world->impacts().back().object == first);
	CHECK(takeImpactSounds() == 1);
	range.world->tick(1.0f / 30.0f);
	CHECK(range.world->impacts().size() == 2 && range.world->impacts().back().object == second);
	CHECK(takeImpactSounds() == 0);
	bool reachedThird = false;
	for (int i = 0; i < 12; ++i) {
		range.world->tick(1.0f / 30.0f);
		const int sounds = takeImpactSounds();
		if (!range.world->impacts().empty() && range.world->impacts().back().object == third) {
			CHECK(range.world->ticks() - firstTick == 11);
			CHECK(sounds == 1);
			reachedThird = true;
			break;
		}
		CHECK(sounds == 0);
	}
	CHECK(reachedThird);

	// An out-of-view first impact still starts the projectile's cooldown.
	range.world->setImpactView({0, 1, 13}, 0.5f);
	CHECK(range.world->launchProjectile("bullet", {0, 1, 10}, {0, 0, 150}));
	range.world->tick(1.0f / 30.0f);
	CHECK(range.world->impacts().back().object == first);
	CHECK(takeImpactSounds() == 0);
	range.world->tick(1.0f / 30.0f);
	CHECK(range.world->impacts().back().object == second);
	CHECK(takeImpactSounds() == 0);
}

// The squad beacon's pod (0x005e5fd0 -> 0x005b2200 -> 0x004bef90): the
// beacon's thrower has spawn.spawnInPod 1 and spawn.spawnVehicle
// eu_pod_drop, so a member spawning on it starts 150 m over a scattered
// spot (3 to 9 m off, or half), seated in a pod that drops and lets the
// soldier out by the beacon.
TEST(GameWorld_BeaconSpawnDropsInPod)
{
	Range range;
	range.templates.registerType(6, "Kit");
	range.templates.registerType(7, "Parachute");
	range.collisionTemplates.add("pod_mesh", boxMesh(1));
	world::ObjectTemplate* beacon = range.templates.create("GenericFireArm", "beacon");
	beacon->settings()["itemIndex"] = "8";
	beacon->settings()["projectileTemplate"] = "spawn_beacon";
	beacon->settings()["ammo.magSize"] = "1";
	beacon->settings()["spawn.spawnVehicle"] = "eu_pod_drop";
	beacon->settings()["spawn.spawnInPod"] = "1";
	range.templates.create("GenericProjectile", "spawn_beacon")->settings()["armor.holdsSlBeacon"] = "1";
	world::ObjectTemplate* pod = range.templates.create("Parachute", "eu_pod_drop");
	makeMobile(*pod, "pod_mesh");
	pod->settings()["mass"] = "250";
	pod->settings()["armor.maxHitPoints"] = "10000";
	pod->settings()["isPod"] = "1";
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"beacon", {}, {}});
	range.world->enablePhysics(range.files, range.collisionTemplates,
		{[](float, float) { return 0.0f; }, [](float, float, physics::Vec3& normal) {
			 normal = {0, 1, 0};
			 return 0.0f;
		 }});
	range.world->startRound();
	const int leader = range.world->addPlayer("Leader", 2, true);
	const int member = range.world->addPlayer("Member", 2, true);
	CHECK(range.world->joinSquad(leader, range.world->openSquad(2)));
	CHECK(range.world->joinSquad(member, 1));
	CHECK(range.world->spawnSoldier(leader));
	game::GameWorld::PlayerInfo info;
	range.world->playerInfo(leader, info);
	range.world->setSoldierPosition(info.soldier, {30, 0, 30});
	game::SoldierInput input;
	input.selectItem = 8;
	range.world->setInput(leader, input);
	range.world->tick(1 / 30.0f);
	input = {};
	input.fire = true;
	range.world->setInput(leader, input);
	range.world->tick(1 / 30.0f);
	range.world->setInput(leader, {});
	const world::Object* placed = range.objects.find(range.world->squadBeacon(2, 1));
	CHECK(placed != nullptr);
	if (!placed) {
		return;
	}
	const physics::Vec3 at {placed->position().x, placed->position().y, placed->position().z};
	range.world->setSpawnChoice(member, game::GameWorld::kSpawnOnBeacon);
	CHECK(range.world->spawnSoldier(member));
	CHECK(range.world->ridingPod(member) && range.world->pods().size() == 1);
	// The spawn point's disablePodControls (1 by default, 0x00635590):
	// the pod takes no steering (0x0059d2a0 -> 0x005ca2e0).
	CHECK(!range.world->pods().empty() && range.world->pods()[0].controlsOff);
	const uint32_t podId = range.world->pods().empty() ? 0 : range.world->pods()[0].object;
	range.world->playerInfo(member, info);
	const float dx = info.position.x - at.x, dz = info.position.z - at.z;
	const float off = std::sqrt(dx * dx + dz * dz);
	std::fprintf(stderr, "  the pod starts %.1f m up, %.2f m off the beacon\n", info.position.y - at.y, off);
	CHECK(info.vehicle != 0 && info.position.y - at.y > 140 && off >= 1.5f - 1e-3f && off <= 9 + 1e-3f);
	float second = 0;
	for (; second < 60 && range.world->ridingPod(member); second += 1 / 30.0f) {
		range.world->tick(1 / 30.0f);
	}
	range.world->playerInfo(member, info);
	std::fprintf(stderr, "  landed after %.1f s at %.1f/%.1f/%.1f\n", second, info.position.x, info.position.y,
		info.position.z);
	CHECK(!range.world->ridingPod(member) && info.alive && info.vehicle == 0 && info.position.y < 5);
	for (int i = 0; i < 6; ++i) range.world->tick(1 / 30.0f);
	CHECK(podId && range.objects.find(podId) == nullptr);
}

// The spawn spot's test (0x005aeb80, 0x006f2e90): a PlayerControlObject
// that the template's mesh placed at the spot overlaps (a segment from the
// spot to a vertex of its vehicle LOD crossing the other's soldier LOD)
// holds the spawn back, a try a second; after five tries it is removed (no
// soldier within 7 m) and the next try spawns.
TEST(GameWorld_SpawnSpotKeptClear)
{
	for (int far = 0; far < 2; ++far) {
		Level level;
		io::FileManager files;
		physics::CollisionTemplateManager collisionTemplates;
		collisionTemplates.add("tank_mesh", boxMesh(2));
		collisionTemplates.add("jeep_mesh", boxMesh(1.5f));
		makeMobile(*level.templates.find("tank_us"), "tank_mesh");
		world::ObjectTemplate* jeep = level.templates.create("PlayerControlObject", "jeep");
		makeMobile(*jeep, "jeep_mesh");
		// On the spot (the spawner at 10/5/20), or 6 m off it (within the
		// 10 m search, but clear of the tank's box).
		const uint32_t blocker = level.objects.create(jeep, {far ? 16.0f : 10.5f, 5, 20})->id();
		game::GameWorld world(level.templates, level.objects);
		world.enablePhysics(files, collisionTemplates,
			{[](float, float) { return 3.5f; }, [](float, float, physics::Vec3& normal) {
				 normal = {0, 1, 0};
				 return 3.5f;
			 }});
		world.tick(1 / 30.0f); // the jeep's body
		world.startRound();
		const auto run = [&](float seconds) {
			for (int i = 0; i < static_cast<int>(seconds * 30); ++i) {
				world.tick(1 / 30.0f);
			}
		};
		run(0.1f);
		if (far) {
			CHECK(level.count("tank_us") == 1 && level.objects.find(blocker));
			continue;
		}
		CHECK(level.count("tank_us") == 0);
		run(4.5f);
		CHECK(level.count("tank_us") == 0 && level.objects.find(blocker));
		CHECK(world.spawners()[0]->blockedTries() == 5);
		run(2.5f);
		std::fprintf(stderr, "  blocked %d tries; the jeep %s, %zu tank(s)\n", world.spawners()[0]->blockedTries(),
			level.objects.find(blocker) ? "stays" : "removed", level.count("tank_us"));
		CHECK(!level.objects.find(blocker));
		CHECK(level.count("tank_us") == 1);
	}
}

// A blast hidden from an object by something else (0x005a9090) halves, or
// stops when the object's radius (slot 0x90: its mesh's, or a child's
// offset plus its own) is under a fifth of the blast's: a 0.4 m crate
// behind a wall takes nothing from a 10 m blast, the same crate with a
// child 3 m out half.
TEST(GameWorld_BlastBehindAWallByTheObjectsRadius)
{
	for (int child = 0; child < 2; ++child) {
		Range range;
		range.collisionTemplates.add("wall_mesh", wallMesh(2, 3));
		range.collisionTemplates.add("crate_mesh", boxMesh(0.4f));
		range.templates.registerType(6, "SimpleObject");
		range.templates.registerType(7, "PlayerControlObject");
		world::ObjectTemplate* wall = range.templates.create("SimpleObject", "wall");
		wall->settings()["collisionMesh"] = "wall_mesh";
		range.objects.create(wall, {0, 0, 12});
		world::ObjectTemplate* crate = range.templates.create("PlayerControlObject", "crate");
		makeMobile(*crate, "crate_mesh");
		crate->settings()["armor.maxHitPoints"] = "100";
		if (child) {
			range.templates.create("PlayerControlObject", "crate_arm")->settings()["collisionPart"] = "0";
			crate->children().push_back({"crate_arm", {0, 0, 3}, {}});
		}
		const uint32_t id = range.objects.create(crate, {0, 0.4f, 15})->id();
		world::ObjectTemplate* blast = range.templates.create("GenericProjectile", "blast");
		blast->components().push_back("DefaultDetonationComp");
		blast->settings()["detonation.explosionDamage"] = "100";
		blast->settings()["detonation.explosionMaterial"] = "69";
		range.world->startRound(); // the wall's collision
		range.world->tick(1 / 30.0f); // the crate's body
		CHECK(range.world->detonate("blast", {0, 1, 10}));
		const float left = range.world->hitPoints(id);
		// 5.1 m off a 10 m blast: falloff 1 - 3.1 / 8, times a half.
		const physics::Vec3 d = physics::Vec3 {0, 0.4f, 15} - physics::Vec3 {0, 1, 10};
		const float expected = 100 - 100 * (1 - (std::sqrt(physics::lengthSquared(d)) - 2) / 8) * 0.5f;
		std::fprintf(stderr, "  with%s a child: %.1f hit points left\n", child ? "" : "out", left);
		CHECK(child ? std::fabs(left - expected) < 0.5f : left == 100);
	}
}

// Without a skeleton retail uses the soldier's origin for all three rays.
// A screen obscures the hypothetical head but not that origin.
TEST(GameWorld_BlastWithoutSkeletonUsesSoldierOrigin)
{
	Range range;
	range.collisionTemplates.add("splash_screen", wallMesh(2, 0.25f));
	range.collisionTemplates.add("splash_block", boxMesh(0.035f));
	range.templates.registerType(6, "SimpleObject");
	auto* screen = range.templates.create("SimpleObject", "splash_screen");
	screen->settings()["collisionMesh"] = "splash_screen";
	range.objects.create(screen, {0, 1.25f, 17});
	auto* block = range.templates.create("SimpleObject", "splash_block");
	block->settings()["collisionMesh"] = "splash_block";
	for (const auto& p : {physics::Vec3{0, 0.8f, 14}, physics::Vec3{0, 1.2f, 14},
		physics::Vec3{-0.2f, 1, 14}, physics::Vec3{0.2f, 1, 14}}) {
		range.objects.create(block, {p.x, p.y, p.z});
	}
	auto* blast = range.templates.create("GenericProjectile", "blast");
	blast->components().push_back("DefaultDetonationComp");
	blast->settings()["detonation.explosionDamage"] = "100";
	blast->settings()["detonation.explosionRadius"] = "10";
	blast->settings()["detonation.explosionMaterial"] = "69";
	const int bot = range.world->addPlayer("Bot", 1, true);
	CHECK(range.world->spawnSoldier(bot));
	game::GameWorld::PlayerInfo info;
	CHECK(range.world->playerInfo(bot, info));
	range.world->startRound();
	CHECK(range.world->detonate("blast", {0, 1, 14}));
	std::fprintf(stderr, "  no-pose blast: %.2f hit points left\n", range.world->hitPoints(info.soldier));
	CHECK(std::fabs(range.world->hitPoints(info.soldier) - 50) < 0.01f);
}

// Retail applies the same cover test to non-mobile armoured objects.
TEST(GameWorld_BlastWallProtectsStaticProp)
{
	for (bool blocked : {false, true}) {
		Range range;
		range.templates.registerType(6, "SimpleObject");
		range.templates.registerType(7, "DestroyableObject");
		range.collisionTemplates.add("cover_wall", wallMesh(2, 3));
		range.collisionTemplates.add("small_barrel", boxMesh(0.4f));
		auto* wall = range.templates.create("SimpleObject", "cover_wall");
		wall->settings()["collisionMesh"] = "cover_wall";
		if (blocked) range.objects.create(wall, {0, 0, 12});
		auto* barrel = range.templates.create("DestroyableObject", "small_barrel");
		barrel->settings()["collisionMesh"] = "small_barrel";
		barrel->settings()["armor.maxHitPoints"] = "100";
		const uint32_t id = range.objects.create(barrel, {0, 1, 15})->id();
		auto* blast = range.templates.create("GenericProjectile", "blast");
		blast->components().push_back("DefaultDetonationComp");
		blast->settings()["detonation.explosionDamage"] = "100";
		blast->settings()["detonation.explosionMaterial"] = "69";
		range.world->startRound();
		CHECK(range.world->detonate("blast", {0, 1, 10}));
		const float hp = range.world->hitPoints(id);
		std::fprintf(stderr, "  static prop %s wall health %.2f\n", blocked ? "behind" : "without", hp);
		CHECK(blocked ? hp == 100 : hp < 100);
	}
}

// A soldier's bone hidden only by an object the same blast destroys counts
// half (0x005a7530 with 0x005a8900's list): a panel between the blast and
// the bot, with 10 hit points, lets half the blast through; with 1000 none.
TEST(GameWorld_BlastThroughWhatItDestroys)
{
	for (int weak = 0; weak < 2; ++weak) {
		Range range;
		range.collisionTemplates.add("panel_mesh", wallMesh(2, 3));
		range.templates.registerType(7, "PlayerControlObject");
		world::ObjectTemplate* panel = range.templates.create("PlayerControlObject", "panel");
		makeMobile(*panel, "panel_mesh");
		panel->settings()["armor.maxHitPoints"] = weak ? "10" : "1000";
		const uint32_t id = range.objects.create(panel, {0, 0, 17})->id();
		world::ObjectTemplate* blast = range.templates.create("GenericProjectile", "blast");
		blast->components().push_back("DefaultDetonationComp");
		blast->settings()["detonation.explosionDamage"] = "100";
		blast->settings()["detonation.explosionMaterial"] = "69";
		const int bot = range.world->addPlayer("Bot", 1, true);
		CHECK(range.world->spawnSoldier(bot));
		range.world->tick(1 / 30.0f); // the panel's body
		game::GameWorld::PlayerInfo info;
		range.world->playerInfo(bot, info);
		const physics::Vec3 origin = info.position + physics::Vec3 {0, 1, 0};
		CHECK(std::fabs(origin.z - 20) < 0.5f);
		CHECK(range.world->detonate("blast", {origin.x, 1, 14}));
		range.world->playerInfo(bot, info);
		const float left = range.world->hitPoints(info.soldier);
		const float falloff = 1 - (std::sqrt(physics::lengthSquared(origin - physics::Vec3 {origin.x, 1, 14})) - 2) / 8;
		std::fprintf(stderr, "  the panel %s; the bot has %.1f hit points\n",
			range.world->hitPoints(id) <= 0 ? "destroyed" : "stands", left);
		CHECK(weak ? std::fabs(left - (100 - 100 * falloff * 0.5f)) < 0.5f : left == 100);
	}
}

// Ladders (0x0059fd40, 0x0059f6b0, 0x0059ed10): a soldier facing a ladder
// and looking up gets on and sits at the LadderContainer's seat (0/1/0 on
// the ladder's axis); climbing stops under a ceiling the up ray (1.7 m over
// the container, 0.75 m back) meets; the jump key puts it off 0.75 m back.
TEST(GameWorld_LadderRaysAndJumpingOff)
{
	Range range;
	range.collisionTemplates.add("ladder_mesh",
		panelMesh({{-0.3f, 0, -0.05f}, {0.3f, 0, -0.05f}, {0.3f, 6, -0.05f}, {-0.3f, 6, -0.05f}},
			{{{0, 1, 2}, 0}, {{0, 2, 3}, 0}}));
	// A ceiling at 3.5 m from 0.7 m behind the ladder: over where the up ray
	// looks (0.75 m back), not where the bottom's ray does (0.6 m back).
	range.collisionTemplates.add("ceiling_mesh",
		panelMesh({{-1, 3.5f, -2}, {1, 3.5f, -2}, {1, 3.5f, -0.7f}, {-1, 3.5f, -0.7f}},
			{{{0, 1, 2}, 0}, {{0, 2, 3}, 0}, {{0, 2, 1}, 0}, {{0, 3, 2}, 0}}));
	range.templates.registerType(8, "Ladder");
	range.templates.registerType(6, "SimpleObject");
	world::ObjectTemplate* ladder = range.templates.create("Ladder", "ladder");
	ladder->settings()["collisionMesh"] = "ladder_mesh";
	range.objects.create(ladder, {0, 0, 40});
	world::ObjectTemplate* ceiling = range.templates.create("SimpleObject", "ceiling");
	ceiling->settings()["collisionMesh"] = "ceiling_mesh";
	range.objects.create(ceiling, {0, 0, 40});
	range.world->startRound(); // the static collision
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const int me = range.world->localPlayer();
	game::GameWorld::PlayerInfo info;
	range.world->playerInfo(me, info);
	range.world->setSoldierPosition(info.soldier, {0, 0, 39.5f});
	game::SoldierInput climb;
	climb.aimPitch = 20; // looking up
	climb.throttle = 1;
	climb.turn = -info.yaw; // face +z, the ladder's way
	bool on = false;
	for (int i = 0; i < 30 && !on; ++i) {
		range.world->setInput(me, climb);
		climb.turn = 0;
		range.world->tick(1 / 30.0f);
		on = range.world->onLadder(me);
	}
	CHECK(on);
	for (int i = 0; i < 150; ++i) {
		range.world->setInput(me, climb);
		range.world->tick(1 / 30.0f);
		range.world->playerInfo(me, info);
	}
	range.world->playerInfo(me, info);
	std::fprintf(stderr, "  on the ladder at %.2f/%.2f/%.2f\n", info.position.x, info.position.y, info.position.z);
	CHECK(range.world->onLadder(me));
	CHECK(std::fabs(info.position.z - 40) < 0.01f && std::fabs(info.position.x) < 0.01f); // the seat: on the axis
	CHECK(info.position.y < 3.5f - 1.9f + 0.1f && info.position.y > 1.0f); // held under the ceiling
	game::SoldierInput jump;
	jump.jump = true;
	range.world->setInput(me, jump);
	range.world->tick(1 / 30.0f);
	range.world->playerInfo(me, info);
	CHECK(!range.world->onLadder(me));
	CHECK(std::fabs(info.position.z - 39.25f) < 0.05f);
}

// The spawn spot's drop (0x005ad8b0): the template's vehicle-LOD box from
// its top down to its bottom along the spawner's up axis meets a static
// object (flags 0x1000100 without 8: mobile ones don't count) and sits on
// it; otherwise a bottom under the terrain is lifted onto it.
TEST(GameWorld_SpawnSpotDropsOntoStaticObjects)
{
	Range range;
	range.collisionTemplates.add("slab_mesh", solidBoxMesh(1));
	range.collisionTemplates.add("car_mesh", boxMesh(1));
	range.templates.registerType(6, "SimpleObject");
	range.templates.registerType(7, "PlayerControlObject");
	world::ObjectTemplate* slab = range.templates.create("SimpleObject", "slab");
	slab->settings()["collisionMesh"] = "slab_mesh";
	range.objects.create(slab, {0, 0, 30}); // its top at y 1
	world::ObjectTemplate* car = range.templates.create("PlayerControlObject", "car");
	makeMobile(*car, "car_mesh");
	range.objects.create(car, {10, 1, 30}); // a mobile one, top at 2
	range.world->startRound();
	range.world->tick(1 / 30.0f);
	const physics::Vec3 up {0, 1, 0};
	// A box from -0.5 to 1.5 at y 0.2 over the slab: its top (1.7) is over
	// the slab's (1), so it sits there, bottom at 1 (the spot at 1.5).
	physics::Vec3 at = range.world->dropSpawnSpot({0, 0.2f, 30}, up, -0.5f, 1.5f);
	CHECK(std::fabs(at.y - 1.5f) < 1e-3f && at.x == 0 && at.z == 30);
	// Over the car: the ray passes it; the terrain (0) is under the bottom.
	at = range.world->dropSpawnSpot({10, 1.2f, 30}, up, -0.5f, 1.5f);
	CHECK(std::fabs(at.y - 1.2f) < 1e-6f);
	// A bottom under the terrain comes up onto it.
	at = range.world->dropSpawnSpot({20, 0.1f, 30}, up, -0.5f, 1.5f);
	CHECK(std::fabs(at.y - 0.5f) < 1e-6f);
	// High in the air: unchanged.
	at = range.world->dropSpawnSpot({0, 10, 30}, up, -0.5f, 1.5f);
	CHECK(std::fabs(at.y - 10) < 1e-6f);
}

// A static object's child without a collisionMesh of its own is its root's
// mesh's geometry collisionPart names, at the child's offset. Root: a box
// 2 m each way round its origin; child: a box 0.5 m each way, 5 m up (both
// wound for the vehicle contacts' outward faces). A mobile crate dropped
// over the child rests on it (the vehicle LOD, and otherCollisionLod 2: the
// child's own faces at that LOD); one dropped 1.2 m aside falls past it to
// the root's top (2 m), not onto the root's box copied up there.
TEST(GameWorld_StaticInheritedCollisionPartCarriesBodies)
{
	const auto box = [](float half) {
		physics::CollisionMeshFile mesh = boxMesh(half);
		for (physics::CollisionLod& lod : mesh.geometries[0].subGeometries[0].lods) {
			for (physics::CollisionFace& face : lod.faces) {
				std::swap(face.vertices[1], face.vertices[2]);
			}
		}
		return mesh;
	};
	for (int otherLod = 1; otherLod <= 2; ++otherLod) {
		for (const float aside : {0.0f, 1.2f}) {
			Range range;
			physics::CollisionMeshFile towerMesh = box(2);
			towerMesh.geometries.push_back(box(0.5f).geometries[0]);
			range.collisionTemplates.add("tower_mesh", towerMesh);
			range.collisionTemplates.add("crate_mesh", boxMesh(0.25f));
			range.templates.registerType(6, "SimpleObject");
			range.templates.registerType(7, "PlayerControlObject");
			world::ObjectTemplate* tower = range.templates.create("SimpleObject", "tower");
			tower->settings()["collisionMesh"] = "tower_mesh";
			tower->children().push_back({"tower_top", {0, 5, 0}, {}});
			world::ObjectTemplate* top = range.templates.create("SimpleObject", "tower_top");
			top->settings()["collisionPart"] = "1";
			top->settings()["hasCollisionPhysics"] = "1";
			top->settings()["physicsType"] = "Mesh"; // 0x0063ccc0 gives an instance to Mesh and MechLegs children
			range.objects.create(tower, {0, 0, 30});
			world::ObjectTemplate* crate = range.templates.create("PlayerControlObject", "crate");
			makeMobile(*crate, "crate_mesh");
			crate->settings()["mass"] = "50";
			crate->settings()["otherCollisionLod"] = std::to_string(otherLod);
			const uint32_t dropped = range.objects.create(crate, {aside, 6.3f, 30})->id();
			range.world->startRound();
			for (int i = 0; i < 90; ++i) {
				range.world->tick(1 / 30.0f);
			}
			const float y = range.objects.find(dropped)->position().y;
			std::fprintf(stderr, "  otherCollisionLod %d, %.1f m aside: rests at %.2f\n", otherLod, aside, y);
			CHECK(aside == 0 ? y > 5.6f && y < 5.9f : y > 2.1f && y < 2.5f);
		}
	}
}

// A mover's pass is its objects, then the ground, then the solve
// (0x006dd1b0: 0x006dc7b0, slot 0x28, slot 0x30). A crate 1 m each way
// stands 0.8 m in the ground, its middle under a slab whose underside is
// 0.7 m below its top: the slab pushes it down 0.7 m first, then the four
// bottom corners bring it up by 0.8 m (0x006b6b60: opposite signs add, one
// sign keeps the larger), onto the ground. The other way round the slab's
// four contacts come last and press it under. The same for a mobile part
// whose root touches nothing.
TEST(GameWorld_GroundAfterObjectsBringsAPinnedBodyUp)
{
	for (const bool part : {false, true}) {
		Range range;
		physics::CollisionMeshFile crateMesh = solidBoxMesh(part ? 0.1f : 1.0f);
		crateMesh.geometries.push_back(solidBoxMesh(1).geometries[0]);
		range.collisionTemplates.add("crate_mesh", crateMesh);
		range.collisionTemplates.add("slab_mesh", solidBoxMesh(3));
		range.templates.registerType(6, "SimpleObject");
		range.templates.registerType(7, "PlayerControlObject");
		world::ObjectTemplate* slab = range.templates.create("SimpleObject", "slab");
		slab->settings()["collisionMesh"] = "slab_mesh";
		range.objects.create(slab, {0, 3.5f, 30}); // its underside at 0.5
		world::ObjectTemplate* crate = range.templates.create("PlayerControlObject", "crate");
		makeMobile(*crate, "crate_mesh");
		crate->settings()["mass"] = "50";
		if (part) {
			world::ObjectTemplate* child = range.templates.create("SimpleObject", "crate_part");
			child->settings()["collisionPart"] = "1";
			child->settings()["hasCollisionPhysics"] = "1";
			child->settings()["hasMobilePhysics"] = "1";
			child->settings()["physicsType"] = "Mesh";
			crate->children().push_back({"crate_part", {}, {}});
		}
		const uint32_t id = range.objects.create(crate, {0, 0.2f, 30})->id();
		range.world->tick(1 / 30.0f);
		const float y = range.objects.find(id)->position().y;
		std::fprintf(stderr, "  pinned %s: middle at %.4f\n", part ? "part" : "hull", y);
		CHECK(std::fabs(y - 1.0f) < 0.001f);
	}
}

// A sticky round falling on a static face just under the terrain meets both
// in one tick. The face, met first, sets it down there (0x005e83d0); the
// ground pass then leaves it: its body and its object stay together.
TEST(GameWorld_RoundStuckUnderTheGroundKeepsItsPlace)
{
	Range range;
	physics::CollisionMeshFile hubMesh = boxMesh(0.2f); // its origin at its bottom
	for (physics::CollisionLod& lod : hubMesh.geometries[0].subGeometries[0].lods) {
		for (auto& vertex : lod.vertices) {
			vertex[1] += 0.2f;
		}
		lod.boundsMin[1] += 0.2f;
		lod.boundsMax[1] += 0.2f;
	}
	range.collisionTemplates.add("hub_mesh", hubMesh);
	range.collisionTemplates.add("slab_mesh",
		panelMesh({{-10, -0.02f, -10}, {10, -0.02f, -10}, {10, -0.02f, 10}, {-10, -0.02f, 10}}, {{{0, 1, 2}, 0}, {{0, 2, 3}, 0}}));
	range.templates.registerType(7, "SimpleObject");
	world::ObjectTemplate* slab = range.templates.create("SimpleObject", "slab");
	slab->settings()["collisionMesh"] = "slab_mesh";
	range.objects.create(slab, {0, 0, 30});
	auto* hub = range.templates.create("GenericProjectile", "unl_hub_medic_stationary");
	makeMobile(*hub, "hub_mesh");
	hub->settings()["mass"] = "50";
	hub->settings()["collision.maxStickAngle"] = "45";
	hub->components().push_back("StickyCollisionComp");
	int onFace = 0;
	for (int drop = 0; drop < 8; ++drop) { // where a tick ends over the ground differs by height
		const uint32_t id = range.objects.create(hub, {static_cast<float>(drop) - 4, 1 + 0.05f * static_cast<float>(drop), 30}, {30, 210, 160})->id();
		for (int tick = 0; tick < 60; ++tick) {
			range.world->tick(1 / 30.0f);
		}
		const world::Object* object = range.objects.find(id);
		physics::Vec3 position, velocity;
		CHECK(object && range.world->bodyMotion(id, position, velocity));
		if (object) {
			std::fprintf(stderr, "  stuck: object at %.4f, body at %.4f\n", object->position().y, position.y);
			CHECK(std::fabs(position.y - object->position().y) < 0.0001f);
			onFace += std::fabs(object->position().y + 0.02f) < 0.001f;
		}
	}
	CHECK(onFace > 0);
}

// A walker's spawn (0x006f28e0): a template with MechLegs, once one has
// a body, keeps its object's box bottom (0x005cd4f0: the root's geometry
// and its legs' child, geometry 1 at its offset), and the spot's test also
// probes three segments down by it (at the spot and 1.7 m either side): a
// car under the spot, out of the hull's reach, holds the walker back.
TEST(GameWorld_WalkerSpawnProbesUnderItsLegs)
{
	for (int clear = 0; clear < 2; ++clear) {
		Level level;
		io::FileManager files;
		physics::CollisionTemplateManager collisionTemplates;
		physics::CollisionMeshFile walkerMesh = boxMesh(0.5f);
		walkerMesh.geometries.push_back(boxMesh(0.5f).geometries[0]); // the legs: half a metre round their origin
		collisionTemplates.add("walker_mesh", walkerMesh);
		collisionTemplates.add("car_mesh", boxMesh(0.5f));
		level.templates.registerType(4, "MechLegs");
		level.templates.registerType(5, "SimpleObject");
		world::ObjectTemplate* walker = level.templates.find("tank_us");
		makeMobile(*walker, "walker_mesh");
		walker->children().push_back({"walker_legs_part", {0, -4.5f, 0}, {}});
		walker->children().push_back({"walker_legs", {}, {}});
		level.templates.create("SimpleObject", "walker_legs_part")->settings()["collisionPart"] = "1";
		level.templates.create("MechLegs", "walker_legs");
		world::ObjectTemplate* car = level.templates.create("PlayerControlObject", "car");
		makeMobile(*car, "car_mesh");
		// A walker parked far off (its body gives the box bottom: -5), and
		// a car 3 m under the spawner's spot (10/5/20) or 3 m beside it.
		level.objects.create(walker, {200, 50, 200});
		const uint32_t blocker = level.objects.create(car, {clear ? 13.0f : 10.0f, 2, 20})->id();
		game::GameWorld world(level.templates, level.objects);
		world.enablePhysics(files, collisionTemplates,
			{[](float, float) { return -10.0f; }, [](float, float, physics::Vec3& normal) {
				 normal = {0, 1, 0};
				 return -10.0f;
			 }});
		world.tick(1 / 30.0f); // the bodies
		const game::ObjectSpawner::SpotTest test =
			world.testSpawnSpot(*walker, {10, 5, 20}, {0, 0, 0}, {10, 5, 20});
		std::fprintf(stderr, "  clear %d: %zu blockers\n", clear, test.blockers.size());
		CHECK(clear ? test.blockers.empty() : test.blockers.size() == 1 && test.blockers[0] == blocker);
	}
}

// A soldier is a PlayerControlObject with a soldier LOD (0x006f2e90's
// 0xc42d response): one standing on the spot holds the spawn back, so an
// aircraft never spawns into him; 6 m off it doesn't.
TEST(GameWorld_SoldierOnSpawnSpotHoldsTheSpawn)
{
	for (int off = 0; off < 2; ++off) {
		Range range;
		range.collisionTemplates.add("heli_mesh", boxMesh(0.5f));
		range.templates.registerType(7, "PlayerControlObject");
		world::ObjectTemplate* heli = range.templates.create("PlayerControlObject", "heli");
		makeMobile(*heli, "heli_mesh");
		const int bot = range.world->addPlayer("Bot", 1, true);
		CHECK(range.world->spawnSoldier(bot));
		game::GameWorld::PlayerInfo info;
		CHECK(range.world->playerInfo(bot, info));
		range.objects.find(info.soldier)->setPosition({off ? 6.0f : 0.0f, 0, 30});
		const game::ObjectSpawner::SpotTest test = range.world->testSpawnSpot(*heli, {0, 1, 30}, {0, 0, 0}, {0, 1, 30});
		std::fprintf(stderr, "  soldier %s: in use %d\n", off ? "6 m off" : "on the spot", test.inUse);
		CHECK(test.inUse == !off && test.blockers.empty());
	}
}

// The footstep set's material (0x007fda00): the other material of the
// soldier's last collision event (0x00586a90's +0x32c), so on an object
// its face's material and on the terrain the terrain's.
TEST(GameWorld_FootstepsOnObjectsUseTheirMaterial)
{
	for (int onSlab = 0; onSlab < 2; ++onSlab) {
		Range range;
		range.templates.registerType(6, "SimpleObject");
		if (onSlab) {
			range.collisionTemplates.add("slab_mesh", panelMesh({{-10, 0, -10}, {10, 0, -10}, {10, 0, 10}, {-10, 0, 10}},
														  {{{0, 2, 3}, 0}, {{0, 1, 2}, 0}})); // facing up
			world::ObjectTemplate* slab = range.templates.create("SimpleObject", "slab");
			slab->settings()["collisionMesh"] = "slab_mesh";
			slab->settings()["mapMaterial.0"] = "42";
			range.objects.create(slab, {0, 0, 0}); // at the spawn point, over the terrain
		}
		physics::Ground ground;
		const float height = onSlab ? -5.0f : 0.0f;
		ground.height = [height](float, float) { return height; };
		ground.heightAndNormal = [height](float, float, physics::Vec3& normal) {
			normal = {0, 1, 0};
			return height;
		};
		ground.material = [](float, float) { return 7u; };
		range.world->enablePhysics(range.files, range.collisionTemplates, ground);
		range.world->startRound();
		CHECK(range.world->spawnPlayer(2) != nullptr);
		const int me = range.world->localPlayer();
		CHECK(range.world->footstepMaterial(me) == 0xffffffffu);
		if (onSlab) {
			CHECK(range.world->setSoldierPosition(range.world->playerObject(), {0, 0.02f, 0}));
		}
		game::SoldierInput walk;
		walk.throttle = 1;
		range.world->setPlayerInput(walk);
		for (int i = 0; i < 30; ++i) {
			range.world->tick(1 / 30.0f);
		}
		std::fprintf(stderr, "  on the %s: material %u, y %.2f\n", onSlab ? "slab" : "terrain", range.world->footstepMaterial(me), range.objects.find(range.world->playerObject())->position().y);
		CHECK(range.world->footstepMaterial(me) == (onSlab ? 42u : 7u));
	}
}

// The sound obstruction rays' terrain test: when a ray from above the ground
// crosses below the terrain surface, even a short segment meets the terrain
// where it crosses instead of stepping past it between samples.
TEST(GameWorld_SegmentMeetsTerrainAtItsUnderGroundEnd)
{
	Range range;
	physics::Ground ground;
	ground.height = [](float, float) { return 0.0f; };
	ground.heightAndNormal = [](float, float, physics::Vec3& normal) {
		normal = {0, 1, 0};
		return 0.0f;
	};
	range.world->enablePhysics(range.files, range.collisionTemplates, ground);
	range.world->startRound();
	float fraction = 0;
	uint32_t object = 7;
	CHECK(range.world->segmentHit({0, 1.6f, 0}, {0.4f, -0.9f, 0}, 0, fraction, object));
	CHECK(object == 0 && std::fabs(fraction - 1.6f / 2.5f) < 0.02f);
	CHECK(!range.world->segmentHit({0, 1.6f, 0}, {0.4f, 0.1f, 0}, 0, fraction, object));
}

// The held weapon's effect event N (0x2c + N) reaches its EffectBundle
// children (0x0063ca60 down the tree; 0x0061a4e0): those whose
// startOnEffects has bit 9 + N start (e_muzz_eu_av_reload: 512, effect 0).
TEST(GameWorld_WeaponEffectEventsStartTheirBundles)
{
	Range range;
	range.templates.registerType(6, "EffectBundle");
	range.templates.registerType(7, "SpriteParticleSystem");
	world::ObjectTemplate* sparks = range.templates.create("SpriteParticleSystem", "reload_sparks");
	sparks->settings()["emitFrequency"] = "100";
	sparks->settings()["emitTime"] = "0.1";
	sparks->settings()["timeToLive"] = "0.5";
	sparks->settings()["textureName"] = "objects\\effects\\textures\\spark";
	world::ObjectTemplate* reload = range.templates.create("EffectBundle", "e_reload");
	reload->settings()["setStartOnEffects"] = "512";
	reload->children().push_back({"reload_sparks", {}, {}});
	for (const char* rifle : {"eu_ar_rifle", "as_ar_rifle"}) {
		range.templates.find(rifle)->children().push_back({"e_reload", {0, 0, 0.3f}, {}});
	}
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const int me = range.world->localPlayer();
	const size_t before = range.world->effects().emitters();
	range.world->weaponEffectEvent(me, 1); // not its bit
	CHECK(range.world->effects().emitters() == before);
	range.world->weaponEffectEvent(me, 0);
	CHECK(range.world->effects().emitters() == before + 1);
}

// The aim's recoil kick (SoldierBasedRecoilComp; 0x0058a6d0 adds
// 0x005861a0's value to the soldier's pitch and 0x00586140's to its turn):
// k ticks after a shot the graph's value times the forces drawn, so over
// the graph's frames the aim rises by recoilGraphTotalMovement x
// recoilForceUp; with goBackOnRecoil the second graph brings it back. The
// viewer takes the kick into its own pitch (takeAimKick).
TEST(GameWorld_RecoilKicksTheAim)
{
	for (const bool goBack : {false, true}) {
		Range range;
		world::ObjectTemplate* rifle = range.templates.find("eu_ar_rifle");
		rifle->components().push_back("SoldierBasedRecoilComp");
		rifle->settings()["recoil.hasRecoilForce"] = "1";
		rifle->settings()["recoil.goBackOnRecoil"] = goBack ? "1" : "0";
		rifle->settings()["recoil.recoilForceUp"] = "CRD_NONE/1.5/0/0";
		rifle->settings()["recoil.recoilForceLeftRight"] = "CRD_NONE/1/0/0";
		rifle->settings()["recoil.recoilGraphFrameCount"] = "8";
		rifle->settings()["recoil.recoilGraphTotalMovement"] = "2";
		CHECK(range.world->spawnPlayer(2) != nullptr);
		const int me = range.world->localPlayer();
		game::GameWorld::PlayerInfo info;
		range.world->playerInfo(me, info);
		const float yaw = info.yaw;
		game::SoldierInput input;
		input.fire = true;
		input.aimPitch = 5;
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		input.fire = false;
		range.world->setPlayerInput(input);
		float highest = 0;
		for (int i = 0; i < 20; ++i) {
			range.world->tick(1 / 30.0f);
			highest = std::max(highest, range.world->aimPitchOf(me) - 5);
		}
		const float kicked = range.world->aimPitchOf(me) - 5;
		range.world->playerInfo(me, info);
		const float turned = std::remainder(info.yaw - yaw, 360.0f);
		std::fprintf(stderr, "  goBackOnRecoil %d: highest %.2f, after 20 ticks %.2f up, %.2f turned\n", goBack ? 1 : 0, highest,
			kicked, turned);
		// The soldier's update reads the kick before the weapon's tick fires,
		// so a shot's own tick (k = 0) passes: the graph's values for k = 1 on
		// (the left-right one twists the look: lookYaw).
		anim::RecoilSettings recoil;
		recoil.hasRecoilForce = true;
		recoil.goBackOnRecoil = goBack;
		recoil.graphFrameCount = 8;
		recoil.graphTotalMovement = 2;
		float expected = 0;
		for (int k = 1; k <= 20; ++k) {
			expected -= anim::recoilAt(recoil.graph(), k, 1.5f);
		}
		CHECK(std::fabs(kicked - expected) < 0.01f);
		CHECK(goBack ? highest > 1 && kicked < highest - 1 : kicked > 1.9f);
		// The viewer takes it: the aim is the input's again.
		CHECK(std::fabs(range.world->takeAimKick(me) - kicked) < 1e-4f);
		CHECK(std::fabs(range.world->aimPitchOf(me) - 5) < 1e-4f);
	}
}

// A hub (a medic's kit) thrown out on a deck or roof stays there: it was set
// at the terrain's height, which put it far under a soldier on a Titan.
// A player's decoy (0x0075bd30, the name tags' network marker): the round he
// fired carrying a TargetObject of TTDecoy (Bp1_Decoy_Projectile's
// DecoyObject); nobody else's.
TEST(GameWorld_DecoyIsTheThrowersRound)
{
	Range range;
	range.templates.registerType(8, "TargetObject");
	world::ObjectTemplate* target = range.templates.create("TargetObject", "decoy_target");
	target->settings()["targetType"] = "TTDecoy";
	range.templates.find("bullet")->children().push_back({"decoy_target", {}, {}});
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const int me = range.world->localPlayer();
	physics::Vec3 at;
	CHECK(range.world->decoyOf(me, at) == nullptr);
	game::SoldierInput input;
	input.fire = true;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	CHECK(!range.world->projectiles().empty());
	CHECK(range.world->decoyOf(me, at) == target);
	if (!range.world->projectiles().empty()) {
		const physics::Vec3 round = range.world->projectiles().front().position;
		CHECK(at.x == round.x && at.y == round.y && at.z == round.z);
	}
	CHECK(range.world->decoyOf(me + 1, at) == nullptr && range.world->decoyOf(-1, at) == nullptr);
}

// The networkable HUD's kit and vehicle unlocks (ability +0x10 / +0x11,
// 0x005706b0) count for the whole squad (RendDX9 0x101691c0), for the
// player alone without a squad.
TEST(GameWorld_SquadNetworkHudUnlocks)
{
	Range range;
	range.templates.registerType(6, "Kit");
	range.templates.registerType(7, "ItemContainer");
	range.templates.create("ItemContainer", "net_kit")->settings()["ability.networkableHudShowKit"] = "1";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"net_kit", {}, {}});
	const int me = range.world->addPlayer("Me", 2, true);
	const int mate = range.world->addPlayer("Mate", 2, false);
	for (const int id : {me, mate}) {
		range.world->setKit(id, "EU_Assault", "us_light_soldier");
	}
	range.world->setUnlocks(me, {});
	range.world->setUnlocks(mate, {"net_kit"});
	CHECK(range.world->spawnSoldier(me) && range.world->spawnSoldier(mate));
	bool showKit = true, showVehicle = true;
	range.world->squadNetworkHud(me, showKit, showVehicle);
	CHECK(!showKit && !showVehicle); // no squad: his own only
	range.world->squadNetworkHud(mate, showKit, showVehicle);
	CHECK(showKit && !showVehicle);
	CHECK(range.world->joinSquad(me, 1) && range.world->joinSquad(mate, 1));
	range.world->squadNetworkHud(me, showKit, showVehicle);
	CHECK(showKit && !showVehicle); // the squad's
}

// A cloak's report (kind 2) reveals the cloaker's name tag to a squad only
// when one of it has networkableHudShowCloaked (sent on as kind 1, else to
// no one), never on the minimap; a kind-1 report ends at now + its seconds
// even when sooner (0x100f2080: a bot's 30 s on firing, 3 s on release).
TEST(GameWorld_CloakReportRevealsTagsForShowCloakedSquads)
{
	Range range;
	range.templates.registerType(6, "Kit");
	range.templates.registerType(7, "ItemContainer");
	range.templates.create("ItemContainer", "net_cloak")->settings()["ability.networkableHudShowCloaked"] = "1";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"net_cloak", {}, {}});
	const int me = range.world->addPlayer("Me", 2, true);
	const int mate = range.world->addPlayer("Mate", 2, false);
	const int loner = range.world->addPlayer("Loner", 2, true); // a bot: a human owns every unlock
	const int enemy = range.world->addPlayer("Enemy", 1, false);
	for (const int id : {me, mate, loner, enemy}) {
		range.world->setKit(id, "EU_Assault", "us_light_soldier");
		range.world->setUnlocks(id, id == mate ? std::vector<std::string> {"net_cloak"} : std::vector<std::string> {});
		CHECK(range.world->spawnSoldier(id));
	}
	CHECK(range.world->joinSquad(me, 1) && range.world->joinSquad(mate, 1) && range.world->joinSquad(loner, 2));
	const std::vector<int> cloaker {enemy};
	range.world->reportBattlefieldObjects(loner, {enemy}, 3, 2);
	CHECK(range.world->squadReportedPlayers(loner).empty()); // no ShowCloaked in squad 2
	range.world->reportBattlefieldObjects(me, {enemy}, 3, 2);
	CHECK(range.world->squadReportedPlayers(me) == cloaker && range.world->squadReportedPlayers(mate) == cloaker);
	CHECK(range.world->squadReportedPlayers(loner).empty() && range.world->mapSpottedPlayers(me).empty());
	// 30 s then 3 s: gone 3 s later.
	range.world->reportBattlefieldObjects(mate, {enemy}, 30, 1);
	range.world->reportBattlefieldObjects(mate, {enemy}, 3, 1);
	for (int i = 0; i < 4 * 30; ++i) {
		range.world->tick(1.0f / 30);
	}
	CHECK(range.world->squadReportedPlayers(me).empty());
}

TEST(GameWorld_ThrownHubRestsOnTheSurfaceUnderTheSoldier)
{
	Range range;
	range.collisionTemplates.add("slab_mesh",
		panelMesh({{-10, 10, -10}, {10, 10, -10}, {10, 10, 10}, {-10, 10, 10}}, {{{0, 1, 2}, 0}, {{0, 2, 3}, 0}}));
	range.collisionTemplates.add("hub_mesh", boxMesh(0.2f));
	range.templates.registerType(6, "Kit");
	range.templates.registerType(7, "SimpleObject");
	world::ObjectTemplate* slab = range.templates.create("SimpleObject", "slab");
	slab->settings()["collisionMesh"] = "slab_mesh";
	range.objects.create(slab, {0, 0, 30}); // its top at y 10
	world::ObjectTemplate* hub = range.templates.create("GenericFireArm", "unl_hub_medic");
	hub->settings()["itemIndex"] = "4";
	hub->settings()["velocity"] = "4";
	hub->settings()["projectileTemplate"] = "unl_hub_medic_stationary";
	hub->settings()["ammo.replenishingType"] = "RTHeal";
	hub->settings()["ammo.abilityRadius"] = "4";
	hub->settings()["ammo.abilityStrength"] = "3";
	hub->settings()["ammo.magSize"] = "1";
	hub->settings()["fire.roundsPerMinute"] = "60";
	auto* deployed = range.templates.create("GenericProjectile", "unl_hub_medic_stationary");
	makeMobile(*deployed, "hub_mesh");
	deployed->settings()["armor.maxHitPoints"] = "100";
	range.templates.create("Kit", "EU_Assault")->children().push_back({"unl_hub_medic", {}, {}});
	range.world->startRound();
	CHECK(range.world->spawnPlayer(2) != nullptr);
	range.world->setSoldierPosition(range.world->playerObject(), {0, 11.5f, 30});
	game::SoldierInput take;
	take.selectItem = 4;
	range.world->setPlayerInput(take);
	range.world->tick(1 / 30.0f);
	range.world->setPlayerInput({});
	range.world->tick(1 / 30.0f);
	game::SoldierInput fire;
	fire.fire = true;
	range.world->setPlayerInput(fire);
	range.world->tick(1 / 30.0f);
	range.world->setPlayerInput({});
	range.world->tick(1 / 30.0f);
	const auto placed = range.world->supplyObjects();
	CHECK(placed.size() == 1);
	if (!placed.empty()) {
		const auto* object = range.objects.find(placed.front());
		CHECK(object && object->position().y > 11);
		for (int tick = 0; tick < 60; ++tick) {
			range.world->tick(1 / 30.0f);
		}
		object = range.objects.find(placed.front());
		CHECK(object && std::fabs(object->position().y - 10.2f) < 0.1f);
	}
}

// A thrown hub (a GenericProjectile with StickyCollisionComp, maxStickAngle
// 45, as both shipped hubs) thrown tumbling (projectileStartRotation
// 30/210/160) is set down upright where it first meets the slab and stays
// (0x005e83d0); its own contacts do no collision damage to it (its slot
// 0xac, 0x005b4ff0, goes to the component, not the base).
TEST(GameWorld_ThrownHubSticksUprightAtOnce)
{
	Range range;
	range.collisionTemplates.add("slab_mesh",
		panelMesh({{-10, 10, -10}, {10, 10, -10}, {10, 10, 10}, {-10, 10, 10}}, {{{0, 1, 2}, 0}, {{0, 2, 3}, 0}}));
	range.collisionTemplates.add("hub_mesh", boxMesh(0.2f));
	range.templates.registerType(6, "Kit");
	range.templates.registerType(7, "SimpleObject");
	world::ObjectTemplate* slab = range.templates.create("SimpleObject", "slab");
	slab->settings()["collisionMesh"] = "slab_mesh";
	range.objects.create(slab, {0, 0, 30});
	world::ObjectTemplate* hub = range.templates.create("GenericFireArm", "unl_hub_medic");
	hub->settings()["itemIndex"] = "4";
	hub->settings()["velocity"] = "7";
	hub->settings()["fire.projectileStartRotation"] = "30/210/160";
	hub->settings()["fire.pullbackTime"] = "0";
	hub->components().push_back("ThrownFireComp");
	hub->settings()["projectileTemplate"] = "unl_hub_medic_stationary";
	hub->settings()["ammo.replenishingType"] = "RTHeal";
	hub->settings()["ammo.abilityRadius"] = "4";
	hub->settings()["ammo.abilityStrength"] = "3";
	hub->settings()["ammo.magSize"] = "1";
	hub->settings()["fire.roundsPerMinute"] = "60";
	auto* deployed = range.templates.create("GenericProjectile", "unl_hub_medic_stationary");
	makeMobile(*deployed, "hub_mesh");
	deployed->settings()["armor.maxHitPoints"] = "100";
	deployed->settings()["armor.hitPoints"] = "100";
	deployed->settings()["mass"] = "50";
	deployed->settings()["collision.bouncing"] = "1";
	deployed->settings()["collision.maxStickAngle"] = "45";
	deployed->settings()["collision.stickToVehicles"] = "0";
	deployed->components().push_back("StickyCollisionComp");
	range.templates.create("Kit", "EU_Assault")->children().push_back({"unl_hub_medic", {}, {}});
	range.world->startRound();
	CHECK(range.world->spawnPlayer(2) != nullptr);
	range.world->setSoldierPosition(range.world->playerObject(), {0, 10.05f, 30});
	game::SoldierInput take;
	take.selectItem = 4;
	range.world->setPlayerInput(take);
	range.world->tick(1 / 30.0f);
	range.world->setPlayerInput({});
	range.world->tick(1 / 30.0f);
	for (int settle = 0; settle < 20; ++settle) {
		range.world->tick(1 / 30.0f);
	}
	game::SoldierInput fire;
	fire.fire = true;
	range.world->setPlayerInput(fire);
	for (int tick = 0; tick < 30 && range.world->supplyObjects().empty(); ++tick) {
		range.world->tick(1 / 30.0f);
	}
	range.world->setPlayerInput({});
	const auto placed = range.world->supplyObjects();
	CHECK(placed.size() == 1);
	if (placed.empty()) {
		return;
	}
	const auto* object = range.objects.find(placed.front());
	CHECK(object && std::fabs(object->rotation().z) > 10); // thrown tumbling
	int landed = -1;
	float lowest = 100;
	for (int tick = 0; tick < 60 && object; ++tick) {
		range.world->tick(1 / 30.0f);
		object = range.objects.find(placed.front());
		lowest = std::min(lowest, range.world->hitPoints(range.world->playerObject()));
		// Upright the tick it is down, its bottom on the face.
		if (landed < 0 && object && object->position().y < 10.25f) {
			landed = tick;
			CHECK(std::fabs(object->rotation().y) < 0.5f && std::fabs(object->rotation().z) < 0.5f);
			CHECK(std::fabs(object->position().y - 10.2f) < 0.02f);
		}
	}
	CHECK(landed >= 0);
	CHECK(lowest == 100); // its own throw does not road-kill the thrower (8 at 7 m/s before)
	if (object) {
		const world::Vec3 at = object->position();
		CHECK(std::fabs(object->rotation().y) < 0.5f && std::fabs(object->rotation().z) < 0.5f);
		CHECK(std::fabs(at.y - 10.2f) < 0.02f);
		CHECK(range.world->hitPoints(object->id()) == 100);
	}
}

TEST(GameWorld_DroppedKitsArePickedUpAndTimeOut)
{
	// A dead soldier's kit falls where he lay (0x00589890: the ray straight
	// down) with its weapons; the use key picks the closest within 3 m up
	// (0x004bda00 -> 0x004bcd80), dropping the taker's own; a kit lies
	// timeToLiveAfterDeath (30 s by default, 0x00570080) and goes.
	Range range;
	range.templates.registerType(6, "Kit");
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	world::ObjectTemplate* lmg = range.templates.create("GenericFireArm", "eu_lmg");
	lmg->settings()["itemIndex"] = "3";
	lmg->settings()["projectileTemplate"] = "bullet";
	lmg->settings()["ammo.magSize"] = "100";
	range.templates.create("Kit", "EU_Assault")->children().push_back({"eu_ar_rifle", {}, {}});
	world::ObjectTemplate* support = range.templates.create("Kit", "EU_Support");
	support->children().push_back({"eu_lmg", {}, {}});
	support->settings()["timeToLiveAfterDeath"] = "5";
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const int bot = range.world->addPlayer("Mate", 2, true);
	range.world->setKit(bot, "EU_Support", "");
	CHECK(range.world->spawnSoldier(bot));
	game::GameWorld::PlayerInfo info, me;
	range.world->playerInfo(range.world->localPlayer(), me);
	range.world->setSoldierPosition(range.world->playerInfo(bot, info) ? info.soldier : 0,
		me.position + physics::Vec3 {0, 0, 2.0f});
	range.world->playerInfo(bot, info);
	const uint32_t botKit = info.kit;
	CHECK(botKit != 0 && !range.objects.find(botKit)->hidden()); // worn: drawn on the soldier
	range.world->setSpawnTime(60);
	range.world->setHitPoints(info.soldier, 0);
	range.world->tick(1 / 30.0f);
	// On the ground under him, visible, with the scripts told.
	CHECK(range.world->droppedKits() == std::vector<uint32_t> {botKit} && range.world->isDroppedKit(botKit));
	CHECK(!range.objects.find(botKit)->hidden() && std::abs(range.objects.find(botKit)->position().y) < 1e-3f);
	CHECK(range.count("DropKit") == 1);
	// Use: no vehicle about, so the kit 2 m off is taken; the assault kit
	// goes down in its place, and the light machine gun is in hand.
	const auto held = [&] { return range.objects.find(range.world->playerWeaponObject())->objectTemplate()->name(); };
	CHECK(held() == "eu_ar_rifle");
	range.world->playerInfo(range.world->localPlayer(), me);
	const uint32_t ownKit = me.kit;
	game::SoldierInput use;
	use.use = true;
	range.world->setPlayerInput(use);
	range.world->tick(1 / 30.0f);
	range.world->setPlayerInput({});
	range.world->tick(1 / 30.0f);
	range.world->playerInfo(range.world->localPlayer(), me);
	CHECK(me.kit == botKit && held() == "eu_lmg" && range.world->playerWeapon()->roundsInMag() == 100);
	CHECK(!range.objects.find(botKit)->hidden() && range.count("PickupKit") >= 3 && range.count("DropKit") == 2);
	CHECK(range.world->droppedKits() == std::vector<uint32_t> {ownKit});
	// Within 2 s of a pick-up, use takes nothing (the time stamp).
	range.world->setPlayerInput(use);
	range.world->tick(1 / 30.0f);
	range.world->setPlayerInput({});
	range.world->playerInfo(range.world->localPlayer(), me);
	CHECK(me.kit == botKit);
	// The assault kit (30 s) is gone after its time on the ground.
	for (int i = 0; i < 30 * 31; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->droppedKits().empty() && !range.objects.find(ownKit));
}

namespace {

// A kit with a sentry gun's deployer (Unl_Deployer_Sentrygun: its placed
// object run by the SentryGun auto controller), the portable shield and a
// squad beacon. The kit lies 2 s, the deployer's keepProjectiles is 1 s.
struct SentryRange : Range {
	SentryRange()
	{
		templates.registerType(6, "Kit");
		templates.registerType(20, "PlayerControlObject");
		const auto item = [this](const char* name, const char* slot, const char* placed) {
			auto& s = templates.create("GenericFireArm", name)->settings();
			s["itemIndex"] = slot;
			s["projectileTemplate"] = placed;
			s["ammo.magSize"] = "3";
			s["keepProjectiles"] = "1";
		};
		item("deployer", "5", "sentry");
		item("shield", "6", "placed_shield");
		item("beacon", "8", "placed_beacon");
		for (auto* placed : {templates.create("PlayerControlObject", "sentry"), templates.create("GenericProjectile", "placed_shield")}) {
			placed->settings()["physicsType"] = "Mesh";
			placed->settings()["armor.maxHitPoints"] = "120";
		}
		templates.find("sentry")->settings()["autoControllerTemplateName"] = "SentryGun";
		templates.create("GenericProjectile", "placed_beacon")->settings()["armor.holdsSlBeacon"] = "1";
		templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
		world::ObjectTemplate* kit = templates.create("Kit", "EU_Assault");
		kit->settings()["timeToLiveAfterDeath"] = "2";
		kit->children() = {{"eu_ar_rifle", {}, {}}, {"deployer", {}, {}}, {"shield", {}, {}}, {"beacon", {}, {}}};
		world->setSpawnTime(600);
	}
	void run(float seconds)
	{
		for (int i = 0; i < std::lround(seconds * 30); ++i) {
			world->tick(1 / 30.0f);
		}
	}
	game::GameWorld::PlayerInfo info(int id)
	{
		game::GameWorld::PlayerInfo i;
		world->playerInfo(id, i);
		return i;
	}
	int join(const char* name, float x)
	{
		const int id = world->addPlayer(name, 2, false);
		spawn(id, x);
		return id;
	}
	// No kit template of that name: only the default rifle, which deploys.
	int joinWithoutAKit(const char* name, float x)
	{
		auto& rifle = templates.find("eu_ar_rifle")->settings();
		rifle["projectileTemplate"] = "sentry";
		rifle["keepProjectiles"] = "1";
		const int id = world->addPlayer(name, 2, false);
		world->setKit(id, "no_kit", "");
		spawn(id, x);
		return id;
	}
	void spawn(int id, float x)
	{
		CHECK(world->spawnSoldier(id));
		world->setSoldierPosition(info(id).soldier, {x, 0, 0});
		run(0.1f);
	}
	void press(int id, const game::SoldierInput& input)
	{
		world->setInput(id, input);
		run(1 / 30.0f);
		world->setInput(id, {});
		run(0.2f);
	}
	void place(int id, int slot = 5)
	{
		game::SoldierInput input;
		input.selectItem = slot;
		press(id, input);
		input = {};
		input.fire = true;
		press(id, input);
	}
	void die(int id)
	{
		world->setHitPoints(info(id).soldier, 0);
		run(1 / 30.0f);
	}
	std::vector<uint32_t> placed(const char* name)
	{
		std::vector<uint32_t> found;
		for (const auto& object : objects.objects()) {
			if (object->objectTemplate() && object->objectTemplate()->name() == name) {
				found.push_back(object->id());
			}
		}
		return found;
	}
	std::vector<uint32_t> sentries() { return placed("sentry"); }
};

} // namespace

// A kit gone from the ground releases its firearms (0x005c5080): what the
// deployer placed goes keepProjectiles seconds later (0x005f1cc0, event
// 0x21). The death alone leaves it, a new life with another kit doesn't
// save it. The beacon is left out (0x005f1cf0); the shield is as it was.
TEST(GameWorld_SentryGoesWithItsDeployersKit)
{
	SentryRange range;
	const int id = range.world->addPlayer("Lead", 2, false);
	CHECK(range.world->joinSquad(id, 1));
	range.spawn(id, 0);
	range.place(id);
	range.place(id, 6);
	range.place(id, 8);
	CHECK(range.sentries().size() == 1 && range.placed("placed_shield").size() == 1 && range.placed("placed_beacon").size() == 1);
	range.run(5); // worn, the kit has no time to run out
	CHECK(range.sentries().size() == 1);
	range.die(id);
	CHECK(range.world->droppedKits().size() == 1);
	range.spawn(id, 20);
	range.run(1.6f);
	CHECK(range.world->droppedKits().size() == 1 && range.sentries().size() == 1);
	range.run(1); // 2.7 s: the kit went at 2
	CHECK(range.world->droppedKits().empty() && range.sentries().size() == 1);
	range.run(0.5f); // 3.2 s
	CHECK(range.sentries().empty());
	range.run(5);
	CHECK(range.placed("placed_shield").size() == 1 && range.placed("placed_beacon").size() == 1);
}

// Picked up, the kit's time stops (0x0056cbc0) and starts over when it is
// dropped again. The sentry is the deployer's, not its first holder's: he
// leaves the game and it stands, the new holder's next one replaces it.
TEST(GameWorld_SentryStaysWithThePickedUpKit)
{
	SentryRange range;
	const int first = range.join("First", 0);
	const int second = range.join("Second", 2);
	range.place(first);
	const auto old = range.sentries();
	const uint32_t kit = range.info(first).kit;
	range.run(2);
	range.die(first);
	range.run(1);
	// Within 3 m, the only kit about; his own goes down and out.
	game::SoldierInput use;
	use.use = true;
	range.press(second, use);
	CHECK(range.info(second).kit == kit);
	range.run(6);
	CHECK(range.sentries() == old);
	CHECK(range.world->removePlayer(first));
	range.run(3);
	CHECK(range.sentries() == old);
	range.place(second);
	const auto next = range.sentries();
	CHECK(next.size() == 1 && next != old);
	// Dropped and taken back by himself, twice: each drop starts over.
	for (int i = 0; i < 2; ++i) {
		range.die(second);
		range.run(1.5f);
		range.spawn(second, 2);
		range.press(second, use);
		CHECK(range.info(second).kit == kit);
		range.run(3.5f);
		CHECK(range.sentries() == next);
	}
	range.die(second);
	range.run(2.7f);
	CHECK(range.sentries() == next);
	range.run(0.5f);
	CHECK(range.sentries().empty());
}

// maxProjectilesInWorld 1 is each deployer's own list (0x005f2bb0): one
// from a new kit leaves the old kit's sentry to its time, another from the
// same kit replaces it. Shot down before its time, nothing is left to go.
TEST(GameWorld_SentryReplacedByItsOwnDeployerOnly)
{
	SentryRange range;
	const int id = range.join("One", 0);
	range.place(id);
	const uint32_t old = range.sentries().at(0);
	range.die(id);
	range.spawn(id, 20);
	range.place(id);
	CHECK(range.sentries().size() == 2 && range.objects.find(old));
	range.place(id);
	CHECK(range.sentries().size() == 2 && range.objects.find(old));
	range.run(3.2f);
	CHECK(range.sentries().size() == 1 && !range.objects.find(old));
	range.run(5);
	CHECK(range.sentries().size() == 1);
	range.die(id);
	range.world->setHitPoints(range.sentries().at(0), 0);
	CHECK(range.sentries().empty());
	range.spawn(id, 40);
	range.place(id);
	const auto last = range.sentries();
	range.run(5);
	CHECK(last.size() == 1 && range.sentries() == last);
}

// Dropping the kit for another's starts its time like a death.
TEST(GameWorld_SentryGoesAfterItsKitIsSwapped)
{
	SentryRange range;
	const int id = range.join("One", 0);
	const int mate = range.join("Mate", 2);
	range.place(id);
	const uint32_t kit = range.info(id).kit;
	range.run(2);
	range.die(mate);
	game::SoldierInput use;
	use.use = true;
	range.press(id, use);
	CHECK(range.info(id).alive && range.info(id).kit != kit && range.world->isDroppedKit(kit));
	range.run(2.4f);
	CHECK(range.sentries().size() == 1);
	range.run(0.7f);
	CHECK(range.sentries().empty());
}

// Leaving the game is a death (0x004acfb0): his kit lies its time, then
// the sentry's. The next player with his id doesn't take it over.
TEST(GameWorld_SentryOutlastsItsOwnerByTheKitsTime)
{
	SentryRange range;
	const int id = range.join("Gone", 0);
	range.place(id);
	const uint32_t old = range.sentries().at(0);
	CHECK(range.world->removePlayer(id));
	CHECK(range.join("New", 20) == id);
	range.place(id);
	range.run(1.6f);
	CHECK(range.sentries().size() == 2 && range.objects.find(old));
	CHECK(range.world->removePlayer(id));
	range.run(1.6f);
	CHECK(range.sentries().size() == 1 && !range.objects.find(old));
	range.run(1.8f);
	CHECK(range.sentries().empty());
}

// Killed in a seat the kit goes with the body (0x0058a5dd's event 0x1d at
// once): the sentry's own second is all that is left.
TEST(GameWorld_SentryGoesAtOnceWithAKitLostInAVehicle)
{
	SentryRange range;
	range.collisionTemplates.add("jeep_mesh", boxMesh(1));
	range.templates.registerType(23, "Engine");
	range.templates.create("Engine", "jeep_engine")->settings()["engineType"] = "c_ETCar";
	world::ObjectTemplate* jeep = range.templates.create("PlayerControlObject", "jeep");
	range.addEntry(*jeep);
	makeMobile(*jeep, "jeep_mesh");
	jeep->children().push_back({"jeep_engine", {}, {}});
	const int id = range.join("Driver", 0);
	range.place(id);
	range.world->setSoldierPosition(range.info(id).soldier, {30, 0, 0});
	range.objects.create(jeep, {30, 1, 3});
	range.run(0.1f);
	game::SoldierInput use;
	use.use = true;
	range.press(id, use);
	CHECK(range.info(id).vehicle != 0);
	range.run(3);
	CHECK(range.sentries().size() == 1);
	range.die(id);
	CHECK(range.world->droppedKits().empty());
	range.run(0.8f);
	CHECK(range.sentries().size() == 1);
	range.run(0.4f);
	CHECK(range.sentries().empty());
}

// The round's reset (0x004ce910) empties the vehicle and projectile maps:
// what was deployed goes with it, on a kit or not.
TEST(GameWorld_DeployedGadgetsGoAtTheRoundsReset)
{
	SentryRange range;
	const int id = range.join("One", 0);
	const int bare = range.joinWithoutAKit("Bare", 20);
	range.place(id);
	range.place(id, 6);
	range.place(bare, 3);
	CHECK(range.sentries().size() == 2 && range.placed("placed_shield").size() == 1);
	range.world->restartPlayers(60);
	range.world->resetRound();
	CHECK(range.sentries().empty() && range.placed("placed_shield").empty());
	range.spawn(id, 0);
	range.place(id);
	range.run(5);
	CHECK(range.sentries().size() == 1);
}

// Without a kit there is no deployer's list to hold it: one per player as
// the other deployables, and gone keepProjectiles after he leaves. The
// next player with his id has nothing to do with it.
TEST(GameWorld_SentryWithoutAKitIsOnePerPlayer)
{
	SentryRange range;
	const int first = range.joinWithoutAKit("First", 0);
	const int second = range.joinWithoutAKit("Second", 10);
	CHECK(range.info(first).kit == 0 && range.info(second).kit == 0);
	range.place(first, 3);
	const auto firsts = range.sentries();
	range.place(second, 3);
	CHECK(firsts.size() == 1 && range.sentries().size() == 2 && range.objects.find(firsts.at(0)));
	range.run(5);
	CHECK(range.sentries().size() == 2);
	range.place(first, 3);
	auto both = range.sentries();
	CHECK(both.size() == 2 && !range.objects.find(firsts.at(0)));
	if (both.size() != 2) {
		return;
	}
	const uint32_t seconds = both[0], replaced = both[1]; // in the order made
	range.die(first);
	range.run(3);
	CHECK(range.sentries() == both); // a death alone takes nothing
	CHECK(range.world->removePlayer(first));
	CHECK(range.joinWithoutAKit("New", 20) == first);
	range.place(first, 3);
	CHECK(range.sentries().size() == 3 && range.objects.find(replaced));
	range.run(0.7f);
	CHECK(range.sentries().size() == 2 && range.objects.find(seconds) && !range.objects.find(replaced));
	range.run(5);
	CHECK(range.sentries().size() == 2);
}

// A new life without a kit neither replaces nor keeps the old kit's sentry.
TEST(GameWorld_SentryWithoutAKitSparesTheKitsOwn)
{
	SentryRange range;
	auto& rifle = range.templates.find("eu_ar_rifle")->settings();
	rifle["projectileTemplate"] = "sentry";
	rifle["keepProjectiles"] = "1";
	const int id = range.join("One", 0);
	range.place(id, 3);
	const uint32_t old = range.sentries().at(0);
	range.die(id);
	range.world->setKit(id, "no_kit", "");
	range.spawn(id, 20);
	CHECK(range.info(id).kit == 0);
	range.place(id, 3);
	range.place(id, 3);
	CHECK(range.sentries().size() == 2 && range.objects.find(old));
	range.run(3.2f);
	CHECK(range.sentries().size() == 1 && !range.objects.find(old));
}

// Shot down or taken back, a sentry leaves nothing behind on its kit: the
// next from it stands, and goes with the kit.
TEST(GameWorld_SentryGoneEarlyLeavesItsKitFree)
{
	SentryRange range;
	range.templates.find("deployer")->settings()["pickupEnabled"] = "1";
	const int id = range.join("One", 0);
	range.place(id);
	range.world->setHitPoints(range.sentries().at(0), 0);
	CHECK(range.sentries().empty());
	range.place(id);
	CHECK(range.sentries().size() == 1);
	range.run(2);
	game::SoldierInput use;
	use.use = true;
	range.press(id, use);
	CHECK(range.sentries().empty() && range.info(id).alive);
	range.place(id);
	const auto last = range.sentries();
	range.run(5);
	CHECK(last.size() == 1 && range.sentries() == last);
	range.die(id);
	range.run(2.7f);
	CHECK(range.sentries() == last);
	range.run(0.5f);
	CHECK(range.sentries().empty());
}

// A spawn group is active for a player when one of its points takes him
// (SpawnGroup slot 0x28, 0x00633060): the spawn map greys out the rest.
TEST(GameWorld_SpawnGroupActive)
{
	Range range;
	range.templates.find("sp")->settings()["setOnlyForAI"] = "1";
	const int human = range.world->addPlayer("Human", 1, false);
	const int bot = range.world->addPlayer("Bot", 1, true);
	CHECK(!range.world->spawnGroupActive(1, human));
	CHECK(range.world->spawnGroupActive(1, bot));
	CHECK(!range.world->spawnGroupActive(7, bot)); // no points
	range.templates.find("sp")->settings()["setOnlyForAI"] = "0";
	CHECK(range.world->spawnGroupActive(1, human));
}

// SpawnPoint options (0x005b24f0, 0x005b2200): onlyForHuman / onlyForAI
// keep players of the other kind off a point; the offset is added to the
// point (the soldier's origin, (0, 1.02, 0) by default); a scattering
// point puts the soldier 3 to 9 m out, facing the point.
TEST(GameWorld_SpawnPointOptions)
{
	Range range;
	world::ObjectTemplate* sp = range.templates.find("sp");
	sp->settings()["setOnlyForAI"] = "1";
	world::ObjectTemplate* human = range.templates.create("SpawnPoint", "sp_human");
	human->settings()["setOnlyForHuman"] = "1";
	human->settings()["setSpawnPositionOffset"] = "0/1.25/0";
	range.objects.create(human, {30, 0, 0}, {0, 0, 0})->setControlPointId(2);
	game::GameWorld::PlayerInfo info;
	// The human takes the human-only point, with its offset.
	CHECK(range.world->spawnPlayer(2) != nullptr);
	range.world->playerInfo(range.world->localPlayer(), info);
	CHECK(std::abs(info.position.x - 30) < 1e-3f && std::abs(info.position.y - 0.25f) < 1e-3f);
	// The bot the AI-only one, at the default offset.
	const int bot = range.world->addPlayer("Bot", 2, true);
	CHECK(range.world->spawnSoldier(bot));
	range.world->playerInfo(bot, info);
	CHECK(std::abs(info.position.x) < 1e-3f && std::abs(info.position.y - 0.02f) < 1e-3f);
	// A human-only point alone: no bot spawns.
	sp->settings()["setOnlyForAI"] = "0";
	sp->settings()["setOnlyForHuman"] = "1";
	const int other = range.world->addPlayer("Other", 1, true);
	CHECK(!range.world->spawnSoldier(other));

	// Scattering: round the point, facing it.
	sp->settings()["setOnlyForHuman"] = "0";
	sp->settings()["setScatterSpawnPositions"] = "1";
	CHECK(range.world->spawnSoldier(other));
	range.world->playerInfo(other, info);
	const float dx = info.position.x, dz = info.position.z - 20;
	const float out = std::sqrt(dx * dx + dz * dz);
	std::fprintf(stderr, "  scattered %.2f m out\n", out);
	CHECK(out >= 1.5f - 1e-3f && out <= 9 + 1e-3f);
}

// The local soldier's own EMP level (its armour:
// level = ceil(amount / empDamageStepSize), wearing off a step every
// empLevelTime) and the tinnitus of an explosion within 0.6 x its radius
// (0x005a6e70, event 0xd), both for the post-production.
TEST(GameWorld_SoldierEmpAndTinnitus)
{
	Range range;
	range.templates.find("us_light_soldier")->components().push_back("Armor");
	world::ObjectTemplate* blast = range.templates.create("GenericProjectile", "blast");
	blast->components().push_back("DefaultDetonationComp");
	blast->settings()["detonation.explosionDamage"] = "1";
	blast->settings()["detonation.explosionMaterial"] = "69";
	world::ObjectTemplate* emp = range.templates.create("GenericProjectile", "emp");
	emp->components().push_back("DefaultDetonationComp");
	emp->settings()["detonation.isEMPWeapon"] = "1";
	emp->settings()["detonation.explosionMaterial"] = "0";
	emp->settings()["detonation.explosionDamage"] = "300";
	CHECK(range.world->spawnPlayer(2) != nullptr);
	game::GameWorld::PlayerInfo info;
	range.world->playerInfo(range.world->localPlayer(), info);
	const physics::Vec3 origin = info.position + physics::Vec3 {0, 1, 0};
	CHECK(info.empLevel == 0);
	CHECK(range.world->detonate("emp", origin));
	range.world->playerInfo(range.world->localPlayer(), info);
	CHECK(info.empLevel == 3); // ceil(300 / 120), at most 3
	for (int i = 0; i < 30 * 6; ++i) {
		range.world->tick(1 / 30.0f);
	}
	range.world->playerInfo(range.world->localPlayer(), info);
	CHECK(info.empLevel == 2);
	CHECK(range.world->takeTinnitus() == 0); // an EMP rings no ears
	CHECK(!range.world->takeTinnitusSound());
	CHECK(range.world->takeCameraShake() == 0); // nor shakes the view (0x005a7ab0)
	// The default radius 10: 0.6 x 10 = 6 m.
	CHECK(range.world->detonate("blast", origin + physics::Vec3 {0, 0, 7}));
	CHECK(range.world->takeTinnitus() == 0);
	CHECK(!range.world->takeTinnitusSound());
	CHECK(range.world->detonate("blast", origin + physics::Vec3 {0, 0, 5}));
	CHECK(range.world->takeTinnitus() == 7);
	CHECK(range.world->takeTinnitus() == 0); // taken once
	// The same blast starts the ringing sound (0x005a718c), taken apart.
	CHECK(range.world->takeTinnitusSound());
	CHECK(!range.world->takeTinnitusSound());
}

// A joined client (no Player of its own in the round) runs the blast shake
// for the visual rounds' detonations, as its game logic's slot 0xe8
// (0x004cc4c0 -> 0x005a6e70) does: the shake, the tinnitus and its sound
// for our player as the server's records give it.
TEST(GameWorld_JoinedClientBlastShakesAndRings)
{
	Range range;
	world::ObjectTemplate* blast = range.templates.create("GenericProjectile", "blast");
	blast->components().push_back("DefaultDetonationComp");
	blast->settings()["detonation.explosionDamage"] = "150";
	blast->settings()["detonation.explosionForce"] = "20";
	blast->settings()["detonation.explosionMaterial"] = "69";
	const physics::Vec3 at {0, 0, 40};
	const auto goOff = [&](uint32_t ghost, const physics::Vec3& where) {
		range.world->launchRemoteProjectile(ghost, "blast", where, {});
		range.world->endRemoteProjectile(ghost);
	};
	goOff(901, at + physics::Vec3 {0, 0, 5}); // no player of ours known: nothing
	CHECK(range.world->takeCameraShake() == 0 && range.world->takeTinnitus() == 0 && !range.world->takeTinnitusSound());
	game::GameWorld::PlayerInfo me;
	me.alive = true;
	me.soldier = 77;
	me.position = at;
	range.world->setJoinedLocal(&me);
	goOff(902, at + physics::Vec3 {0, 0, 5}); // on foot, 5 m of the default 10
	CHECK(std::fabs(range.world->takeCameraShake() - 4 * (1 - 5 / 30.0f)) < 1e-3f);
	CHECK(range.world->takeTinnitus() == 7 && range.world->takeTinnitusSound());
	goOff(903, at + physics::Vec3 {0, 0, 7}); // past 0.6 x 10: shaken, no ringing
	CHECK(range.world->takeCameraShake() > 0 && range.world->takeTinnitus() == 0 && !range.world->takeTinnitusSound());
	me.vehicle = 55; // seated: x 0.2 and no ringing
	range.world->setJoinedLocal(&me);
	goOff(904, at + physics::Vec3 {0, 0, 5});
	CHECK(std::fabs(range.world->takeCameraShake() - 0.2f * 4 * (1 - 5 / 30.0f)) < 1e-3f);
	CHECK(range.world->takeTinnitus() == 0 && !range.world->takeTinnitusSound());
	me.vehicle = 0;
	me.alive = false;
	range.world->setJoinedLocal(&me);
	goOff(905, at + physics::Vec3 {0, 0, 5});
	CHECK(range.world->takeCameraShake() == 0 && range.world->takeTinnitus() == 0);
}

TEST(GameWorld_InfantryEmpDoesNotRequireInputFilterFlag)
{
	for (const char* flag : {"absent", "0"}) {
		Range range;
		auto* soldier = range.templates.find("us_light_soldier");
		soldier->components().push_back("Armor");
		if (std::string(flag) == "0") soldier->settings()["armor.takesEmpDamage"] = flag;
		auto* emp = range.templates.create("GenericProjectile", "emp");
		emp->components().push_back("DefaultDetonationComp");
		emp->settings()["detonation.isEMPWeapon"] = "1";
		emp->settings()["detonation.explosionMaterial"] = "0";
		emp->settings()["detonation.explosionRadius"] = "9";
		emp->settings()["detonation.explosionDamage"] = "500";
		CHECK(range.world->spawnPlayer(2) != nullptr);
		game::GameWorld::PlayerInfo info;
		range.world->playerInfo(range.world->localPlayer(), info);
		const physics::Vec3 origin = info.position + physics::Vec3 {0, 1, 0};
		CHECK(range.world->detonate("emp", origin + physics::Vec3 {0, 0, 10}));
		range.world->playerInfo(range.world->localPlayer(), info);
		CHECK(info.empLevel == 0);
		CHECK(range.world->detonate("emp", origin));
		range.world->playerInfo(range.world->localPlayer(), info);
		CHECK(info.empLevel == 3);
		CHECK(range.world->hitPoints(info.soldier) == 100);
		for (int i = 0; i < 30 * 16; ++i) range.world->tick(1 / 30.0f);
		range.world->playerInfo(range.world->localPlayer(), info);
		CHECK(info.empLevel == 0);
		soldier->components().clear();
		CHECK(range.world->detonate("emp", origin));
		range.world->playerInfo(range.world->localPlayer(), info);
		CHECK(info.empLevel == 0);
	}
}

TEST(GameWorld_InfantryEmpShippedTemplates)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const char* mod : {"bf2142", "Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		Range range;
		range.files.setRootPath(gameDir);
		range.files.addSearchPath(std::string("mods/") + mod);
		CHECK(range.files.mountArchive("Objects/Soldiers_server.zip", "Objects/Soldiers"));
		CHECK(range.files.mountArchive("Objects/Weapons_server.zip", "Objects/Weapons"));
		Console console(&range.files);
		geom::GeometryTemplateManager geometries;
		world::registerWorldConsoleMethods(console, range.templates, range.objects);
		geom::registerGeometryConsoleMethods(console, geometries);
		world::registerUntypedTemplateProperties(console, range.templates,
			{"armor.maxHitPoints", "armor.hitPoints", "armor.takesEmpDamage", "detonation.isEMPWeapon",
				"detonation.explosionRadius", "detonation.explosionDamage", "detonation.explosionMaterial"});
		std::string out;
		CHECK(console.run("Objects/Soldiers/Us/US_LIGHT_SOLDIER.tweak", {}, out));
		CHECK(console.run("Objects/Weapons/Handheld/Unl_Grenade_EMP/Unl_Grenade_EMP.con", {}, out));
		auto* soldier = range.templates.find("us_light_soldier");
		auto* projectile = range.templates.find("Unl_Grenade_EMP_Projectile");
		CHECK(soldier && projectile);
		if (!soldier || !projectile) continue;
		CHECK(std::find(soldier->components().begin(), soldier->components().end(), "Armor") != soldier->components().end());
		CHECK(soldier->settings().find("armor.takesEmpDamage") == soldier->settings().end());
		const auto settings = game::ProjectileSettings::fromTemplate(*projectile);
		CHECK(settings.emp && settings.explosionMaterial >= 0 && settings.explosionRadius > 0);
		CHECK(range.world->spawnPlayer(2) != nullptr);
		game::GameWorld::PlayerInfo info;
		range.world->playerInfo(range.world->localPlayer(), info);
		CHECK(range.world->detonate(projectile->name(), info.position + physics::Vec3 {0, 1, 0}));
		range.world->playerInfo(range.world->localPlayer(), info);
		CHECK(info.empLevel > 0);
		CHECK(range.world->hitPoints(info.soldier) == 100);
	}
}

// A blast's camera shake (0x005a6e70): min(damage / 150, 1) x min(force /
// 20, 1) x 4, x 0.1 without an instigator, x (1 - d / 3r) off one's own
// object; nothing past 3r; and an EffectBundle's own (cameraShake, the
// mechs' footsteps: radius and damage from cameraShakeRadius / Force).
TEST(GameWorld_ExplosionCameraShake)
{
	Range range;
	CHECK(range.world->spawnPlayer(2) != nullptr);
	game::GameWorld::PlayerInfo info;
	range.world->playerInfo(range.world->localPlayer(), info);
	const physics::Vec3 origin = info.position + physics::Vec3 {0, 1, 0}; // the body's
	game::GameWorld::ShakeSource s;
	s.at = origin + physics::Vec3 {0, 0, 5};
	s.radius = 10;
	s.damage = 300;
	s.force = 150;
	s.material = -1;
	s.instigated = true;
	range.world->cameraShake(s);
	float shake = range.world->takeCameraShake();
	std::fprintf(stderr, "  shake at 5 m of 10: %.3f\n", shake);
	CHECK(std::fabs(shake - 4 * (1 - 5 / 30.0f)) < 1e-3f);
	CHECK(range.world->takeCameraShake() == 0); // taken once
	CHECK(range.world->takeTinnitus() == 0);   // material -1
	CHECK(!range.world->takeTinnitusSound());
	s.instigated = false;
	s.damage = 75; // half of 150
	range.world->cameraShake(s);
	CHECK(std::fabs(range.world->takeCameraShake() - 0.1f * 0.5f * 4 * (1 - 5 / 30.0f)) < 1e-4f);
	s.at = origin + physics::Vec3 {0, 0, 31};
	range.world->cameraShake(s);
	CHECK(range.world->takeCameraShake() == 0);
	// On the soldier itself: no falloff.
	s.at = origin + physics::Vec3 {0, 0, 29};
	s.hitObject = info.soldier;
	s.instigated = true;
	s.damage = 300;
	range.world->cameraShake(s);
	CHECK(std::fabs(range.world->takeCameraShake() - 4) < 1e-4f);
	// A gun's round (material 0, no damage): no shake, the tinnitus within 0.6r.
	s = {};
	s.at = origin + physics::Vec3 {3, 0, 0};
	s.material = 0;
	s.radius = 12;
	s.force = 90;
	range.world->cameraShake(s);
	CHECK(range.world->takeCameraShake() == 0 && range.world->takeTinnitus() == 7);
	// The mech's footstep bundle at 3 m: 0.6 x 1 x 4 x 0.1 x (1 - 3 / 30).
	range.templates.registerType(9, "EffectBundle");
	world::ObjectTemplate* step = range.templates.create("EffectBundle", "us_heavy_mech_FootStepEffectLeft");
	step->settings()["cameraShake"] = "1";
	step->settings()["cameraShakeRadius"] = "10";
	step->settings()["cameraShakeForce"] = "90";
	range.world->bundleCameraShake("us_heavy_mech_FootStepEffectLeft", origin + physics::Vec3 {0, 0, 3});
	CHECK(std::fabs(range.world->takeCameraShake() - 0.6f * 4 * 0.1f * 0.9f) < 1e-4f);
	CHECK(range.world->takeTinnitus() == 0);
	CHECK(range.world->takeSentShake(range.world->localPlayer()) == 0);
}

// Friendly fire (0x005b7290): a teammate's blast does
// soldierSplashFriendlyFire percent of an enemy's; under 1 none.
TEST(GameWorld_FriendlyFireScaling)
{
	const auto lost = [](float percent, bool teammate) {
		Range range;
		world::ObjectTemplate* blast = range.templates.create("GenericProjectile", "blast");
		blast->components().push_back("DefaultDetonationComp");
		blast->settings()["detonation.explosionDamage"] = "40";
		blast->settings()["detonation.explosionMaterial"] = "69";
		game::GameWorld::FriendlyFire ff;
		ff.soldierSplash = percent;
		range.world->setFriendlyFire(ff);
		const int victim = range.world->addPlayer("Victim", 2, true);
		const int attacker = range.world->addPlayer("Attacker", teammate ? 2 : 1, true);
		CHECK(range.world->spawnSoldier(victim) && range.world->spawnSoldier(attacker));
		game::GameWorld::PlayerInfo info;
		range.world->playerInfo(victim, info);
		CHECK(range.world->detonate("blast", info.position + physics::Vec3 {0, 1, 2}, attacker));
		return 100 - range.world->hitPoints(info.soldier);
	};
	const float enemy = lost(50, false), half = lost(50, true), none = lost(0.5f, true);
	std::fprintf(stderr, "  blast: %.2f from an enemy, %.2f from a teammate at 50%%, %.2f at 0.5%%\n", enemy, half, none);
	CHECK(enemy > 1 && std::fabs(half - enemy * 0.5f) < 0.01f && none == 0);
}

// A blast takes the splash percentage as it is queued (0x005a8a48) and a
// direct hit's as it is dealt (0x004c1217); an enemy's neither.
TEST(GameWorld_BlastTakesBothFriendlyFires)
{
	const auto lost = [](bool soldier, const game::GameWorld::FriendlyFire& ff, int attackerTeam) {
		Range range;
		range.templates.registerType(20, "PlayerControlObject");
		range.collisionTemplates.add("car_mesh", boxMesh(0.5f));
		world::ObjectTemplate* car = range.templates.create("PlayerControlObject", "car");
		makeMobile(*car, "car_mesh");
		car->settings()["armor.maxHitPoints"] = "100";
		world::ObjectTemplate* blast = range.templates.create("GenericProjectile", "blast");
		blast->components().push_back("DefaultDetonationComp");
		blast->settings()["detonation.explosionDamage"] = "40";
		blast->settings()["detonation.explosionMaterial"] = "69";
		range.world->setFriendlyFire(ff);
		const int victim = range.world->addPlayer("Victim", 2, true);
		const int attacker = range.world->addPlayer("Attacker", attackerTeam, true);
		CHECK(range.world->spawnSoldier(victim) && range.world->spawnSoldier(attacker));
		world::Object* parked = range.objects.create(car, {0, 10, 0});
		parked->setTeam(2);
		range.world->tick(1 / 30.0f);
		game::GameWorld::PlayerInfo info;
		range.world->playerInfo(victim, info);
		const uint32_t hit = soldier ? info.soldier : parked->id();
		CHECK(range.world->detonate("blast", soldier ? info.position + physics::Vec3 {0, 1, 2} : physics::Vec3 {0, 10, 2}, attacker));
		return 100 - range.world->hitPoints(hit);
	};
	// {soldier, vehicle, soldierSplash, vehicleSplash}, what is left of a soldier's and of a car's.
	const struct {
		game::GameWorld::FriendlyFire ff;
		float soldier, car;
	} cases[] = {
		{{40, 50, 20, 30}, 0.08f, 0.15f}, {{25, 25, 25, 25}, 0.0625f, 0.0625f}, {{100, 100, 25, 25}, 0.25f, 0.25f},
		{{25, 25, 100, 100}, 0.25f, 0.25f}, {{0, 0, 100, 100}, 0, 0}, {{100, 100, 0, 0}, 0, 0},
		{{0.5f, 0.5f, 100, 100}, 0, 0}, {{250, 250, 50, 50}, 0.5f, 0.5f}, {{100, 100, 100, 100}, 1, 1},
	};
	for (const bool soldier : {true, false}) {
		for (const auto& c : cases) {
			const float enemy = lost(soldier, c.ff, 1), own = lost(soldier, c.ff, 2), share = soldier ? c.soldier : c.car;
			std::fprintf(stderr, "  %s, direct %g splash %g: %.3f from an enemy, %.3f from a teammate, expected %.3f\n",
				soldier ? "soldier" : "car", soldier ? c.ff.soldier : c.ff.vehicle, soldier ? c.ff.soldierSplash : c.ff.vehicleSplash,
				enemy, own, enemy * share);
			CHECK(enemy > 10 && std::fabs(own - enemy * share) < 0.01f);
		}
	}
}

// 0x005b7290 scales damage by team only when the victim's root (0x006f1d70)
// or a parent of it answers interface 0xc4c5 (PlayerControlObject, Parachute,
// Soldier, LadderContainer, FreeCamera): a deployed hub (GenericProjectile),
// a supply crate or a teamed destructible (SimpleObject, Bundle) is hurt by
// its own team in full, a PlayerControlObject at the server's vehicle
// percentage (0 here).
TEST(GameWorld_FriendlyFireSparesNoHub)
{
	const auto lost = [](const char* type, int attackerTeam) {
		Range range;
		range.collisionTemplates.add("hub_mesh", boxMesh(0.2f));
		world::ObjectTemplate* blast = range.templates.create("GenericProjectile", "blast");
		blast->components().push_back("DefaultDetonationComp");
		blast->settings()["detonation.explosionDamage"] = "40";
		blast->settings()["detonation.explosionMaterial"] = "69";
		auto* deployed = range.templates.create(type, "hub_deployed");
		makeMobile(*deployed, "hub_mesh");
		deployed->settings()["armor.maxHitPoints"] = "100";
		deployed->settings()["armor.hitPoints"] = "100";
		deployed->settings()["mass"] = "50";
		game::GameWorld::FriendlyFire ff;
		ff.vehicleSplash = ff.soldierSplash = 0;
		range.world->setFriendlyFire(ff);
		world::Object* hub = range.objects.create(deployed, {0, 10, 0});
		hub->setTeam(2);
		const int attacker = range.world->addPlayer("Attacker", attackerTeam, true);
		CHECK(range.world->spawnSoldier(attacker));
		range.world->tick(1 / 30.0f);
		CHECK(range.world->detonate("blast", {0.5f, 10, 0}, attacker));
		return 100 - range.world->hitPoints(hub->id());
	};
	for (const char* type : {"GenericProjectile", "SupplyObject", "SimpleObject", "Bundle", "PlayerControlObject"}) {
		const float enemy = lost(type, 1), own = lost(type, 2);
		std::fprintf(stderr, "  %s: %.2f from an enemy, %.2f from its own team at 0%% friendly fire\n", type, enemy, own);
		CHECK(enemy > 1);
		CHECK(std::string(type) == "PlayerControlObject" ? own == 0 : std::fabs(own - enemy) < 0.01f);
	}
}

// A directional charge's blast: its cone (0x005a6370) counts half a soldier's
// box, turns and tilts with the charge, and is asked of soldiers alone
// (0x005a9090), so what else stands behind takes it all the same.
TEST(GameWorld_DirectionalBlastCone)
{
	// What a charge thrown at the ground towards `yaw` takes from someone
	// `across` and `ahead` of where it lies, the ground rising `rise` a metre along +z.
	const auto taken = [](float yaw, float across, float ahead, float rise, bool car, game::SoldierPose pose = game::SoldierPose::Stand) {
		Range range;
		physics::Ground ground;
		ground.height = [rise](float, float z) { return rise * z; };
		ground.heightAndNormal = [rise](float, float z, physics::Vec3& normal) {
			normal = physics::Vec3 {0, 1, -rise} * (1 / std::sqrt(1 + rise * rise));
			return rise * z;
		};
		range.templates.registerType(20, "PlayerControlObject");
		range.collisionTemplates.add("car_mesh", boxMesh(0.5f));
		world::ObjectTemplate* parked = range.templates.create("PlayerControlObject", "car");
		makeMobile(*parked, "car_mesh");
		parked->settings()["armor.maxHitPoints"] = "1000";
		range.templates.find("us_light_soldier")->settings()["armor.maxHitPoints"] = "1000";
		world::ObjectTemplate* charge = range.templates.create("GenericProjectile", "charge");
		charge->components() = {"DefaultDetonationComp", "StickyCollisionComp"};
		charge->settings()["physicsType"] = "Mesh";
		charge->settings()["collision.bouncing"] = "1";
		charge->settings()["collision.maxStickAngle"] = "45";
		charge->settings()["timeToLive"] = "CRD_NONE/1/0/0";
		charge->settings()["detonation.explosionDamage"] = "200";
		charge->settings()["detonation.explosionRadius"] = "12";
		charge->settings()["detonation.explosionMaterial"] = "69";
		charge->settings()["detonation.explosionYMod"] = "0";
		charge->settings()["detonation.explosionConeAngle"] = "45";
		range.world->enablePhysics(range.files, range.collisionTemplates, ground);
		const float turn = yaw * 0.017453292f;
		const physics::Vec3 forward {std::sin(turn), 0, std::cos(turn)}, right {std::cos(turn), 0, -std::sin(turn)};
		CHECK(range.world->launchProjectile("charge", {0, 1, 0}, forward * 2.0f + physics::Vec3 {0, -5, 0}, -1));
		for (int i = 0; i < 20; ++i) range.world->tick(1 / 30.0f);
		CHECK(range.world->projectiles().size() == 1 && range.world->projectiles().front().stuck);
		physics::Vec3 p = range.world->projectiles().front().position + right * across + forward * ahead;
		p.y = rise * p.z;
		uint32_t victim = 0;
		int id = -1;
		if (car) {
			victim = range.objects.create(parked, {p.x, p.y + 0.6f, p.z})->id();
		} else {
			id = range.world->addPlayer("Victim", 2, true);
			CHECK(range.world->spawnSoldier(id));
			game::GameWorld::PlayerInfo info;
			range.world->playerInfo(id, info);
			victim = info.soldier;
		}
		for (int i = 0; i < 30 && !range.world->projectiles().empty(); ++i) {
			if (!car) {
				game::SoldierInput input;
				input.pose = pose;
				range.world->setInput(id, input);
				range.world->setSoldierPosition(victim, p);
			}
			range.world->tick(1 / 30.0f);
		}
		CHECK(range.world->projectiles().empty());
		return 1000 - range.world->hitPoints(victim);
	};
	const struct {
		float across, ahead, rise;
		bool car, hit;
	} cases[] = {
		{0, 3, 0, false, true}, {3.3f, 3, 0, false, true}, {-3.3f, 3, 0, false, true}, {3.5f, 3, 0, false, false}, {-3.5f, 3, 0, false, false},
		{0.6f, 0.3f, 0, false, true}, {0, -0.2f, 0, false, false}, {0, -3, 0, false, false}, {0, 3, 0, true, true}, {0, -3, 0, true, true},
		// On a slope of 40 degrees, thrown along it, the cone tilts with the face: 2.7 m up it is out, where a level one has him.
		{-1.5f, 3, 0.839f, false, true}, {-2.7f, 3, 0.839f, false, false},
	};
	for (const float yaw : {0.0f, 90.0f, 200.0f}) {
		for (const auto& c : cases) {
			if (c.rise > 0 && yaw != 90) continue;
			const float lost = taken(yaw, c.across, c.ahead, c.rise, c.car);
			std::fprintf(stderr, "  yaw %g, %s %.1f across %.1f ahead%s: %.1f\n", yaw, c.car ? "a car" : "a soldier", c.across, c.ahead,
				c.rise > 0 ? " on the slope" : "", lost);
			CHECK((lost > 1) == c.hit);
		}
	}
	// It asks nothing of his pose: the origin and the box are the same (0x005a6370).
	for (const game::SoldierPose pose : {game::SoldierPose::Crouch, game::SoldierPose::Prone}) {
		for (const float side : {-1.0f, 1.0f}) {
			const float in = taken(0, side * 3.3f, 3, 0, false, pose), out = taken(0, side * 3.5f, 3, 0, false, pose);
			std::fprintf(stderr, "  %s, 3.3 across: %.1f, 3.5 across: %.1f\n", pose == game::SoldierPose::Prone ? "prone" : "crouching", in, out);
			CHECK(in > 1 && out == 0);
		}
	}
}

// What sets a mine off is judged at the soldier's origin, a metre over his feet
// along the world's up (0x005e8aa0, slot 0x60): on a side slope one above it is
// that much farther out of its pyramid, one below it farther in. Not by his pose.
TEST(GameWorld_MineTriggerPyramid)
{
	// Whether someone moving 3 m ahead of the mine, `across` of it along the face
	// of a slope that rises `rise` a metre along +x, sets it off; or `ahead`, his
	// feet `lift` off the ground, or with a beam between them at the height of his knees.
	const auto trips = [](float across, float rise, game::SoldierPose pose, float ahead = 3, float lift = 0, bool beam = false) {
		Range range;
		physics::Ground ground;
		const float face = std::sqrt(1 + rise * rise);
		ground.height = [rise](float x, float) { return rise * x; };
		ground.heightAndNormal = [rise, face](float x, float, physics::Vec3& normal) {
			normal = physics::Vec3 {-rise, 1, 0} * (1 / face);
			return rise * x;
		};
		world::ObjectTemplate* mine = range.templates.create("GenericProjectile", "mine");
		mine->components() = {"DefaultDetonationComp", "StickyCollisionComp"};
		mine->settings()["physicsType"] = "Mesh";
		mine->settings()["collision.bouncing"] = "1";
		mine->settings()["collision.maxStickAngle"] = "45";
		mine->settings()["timeToLive"] = "CRD_NONE/100/0/0";
		mine->settings()["detonation.triggerRadius"] = "5";
		mine->settings()["detonation.triggerType"] = "MTYPersonnel";
		mine->settings()["detonation.triggerAngle"] = "30"; // 1.73 m of reach there, and half his box
		mine->settings()["detonation.triggerVictimMinSpeed"] = "0.3"; // prone he makes 0.8 m/s
		if (beam) { // from 0.35 to 0.85 m up, half way
			range.templates.registerType(6, "SimpleObject");
			range.collisionTemplates.add("beam_mesh", boxMesh(0.25f));
			range.templates.create("SimpleObject", "beam")->settings()["collisionMesh"] = "beam_mesh";
			range.objects.create(range.templates.find("beam"), {0, 0.6f, 1.9f});
		}
		range.world->enablePhysics(range.files, range.collisionTemplates, ground);
		const int id = range.world->addPlayer("Victim", 2, true);
		CHECK(range.world->spawnSoldier(id));
		game::GameWorld::PlayerInfo info;
		range.world->playerInfo(id, info);
		range.world->setSoldierPosition(info.soldier, {0, 0, -20});
		CHECK(range.world->launchProjectile("mine", {0, 1, 0}, {0, -5, 2}, -1));
		for (int i = 0; i < 20; ++i) range.world->tick(1 / 30.0f);
		CHECK(range.world->projectiles().size() == 1 && range.world->projectiles().front().stuck);
		physics::Vec3 p = range.world->projectiles().front().position + physics::Vec3 {across / face, 0, ahead};
		p.y = rise * p.x + lift;
		for (int i = 0; i < 90 && !range.world->projectiles().empty(); ++i) {
			game::SoldierInput input;
			input.pose = pose;
			input.throttle = 1;
			range.world->setInput(id, input);
			range.world->setSoldierPosition(info.soldier, p);
			range.world->tick(1 / 30.0f);
		}
		return range.world->projectiles().empty();
	};
	for (const game::SoldierPose pose : {game::SoldierPose::Stand, game::SoldierPose::Crouch, game::SoldierPose::Prone}) {
		for (const float side : {-1.0f, 1.0f}) CHECK(trips(side * 2.0f, 0, pose) && !trips(side * 2.3f, 0, pose));
	}
	// 40 degrees: his origin is 0.64 m up the face from his feet.
	for (const float across : {-2.6f, -2.3f, 1.3f, 1.8f}) {
		const bool set = trips(across, 0.839f, game::SoldierPose::Stand);
		std::fprintf(stderr, "  %.1f m %s it: %s\n", std::fabs(across), across < 0 ? "below" : "above", set ? "set off" : "still");
		CHECK(set == (across < 1.5f));
	}
	CHECK(!trips(-3.0f, 0.839f, game::SoldierPose::Stand));
	// Jumping over it he is above the pyramid until it is high enough for his box.
	const auto stand = game::SoldierPose::Stand;
	CHECK(!trips(0, 0, stand, 0.8f, 0.5f) && trips(0, 0, stand, 1.4f, 0.5f) && !trips(0, 0, stand, 1.5f, 1) && trips(0, 0, stand, 2.2f, 1));
	// The line goes to his origin and his body, not to his feet (0x005e8e59).
	CHECK(!trips(0, 0, stand, 3, 0, true));
}

// hasOnTimeEffect (0x005b62a0): a fused round whose time runs out goes off
// (event 0x1f) with it, and is only removed (0x20) without.
TEST(GameWorld_OnTimeEffect)
{
	for (const bool effect : {true, false}) {
		Range range;
		world::ObjectTemplate* grenade = range.templates.create("GenericProjectile", "grenade");
		grenade->components().push_back("DefaultDetonationComp");
		grenade->settings()["detonation.explosionDamage"] = "60";
		grenade->settings()["detonation.explosionMaterial"] = "69";
		grenade->settings()["detonation.explosionRadius"] = "8";
		grenade->settings()["timeToLive"] = "0.2";
		grenade->settings()["hasOnTimeEffect"] = effect ? "1" : "0";
		grenade->settings()["physicsType"] = "RotationalPoint";
		grenade->settings()["collision.bouncing"] = "1";
		range.templates.find("eu_ar_rifle")->settings()["projectileTemplate"] = "grenade";
		range.templates.find("eu_ar_rifle")->settings()["velocity"] = "1";
		CHECK(range.world->spawnPlayer(2) != nullptr);
		game::GameWorld::PlayerInfo me;
		range.world->playerInfo(range.world->localPlayer(), me);
		game::SoldierInput fire;
		fire.fire = true;
		range.world->setPlayerInput(fire);
		range.world->tick(1 / 30.0f);
		range.world->setPlayerInput({});
		for (int i = 0; i < 30; ++i) {
			range.world->tick(1 / 30.0f);
		}
		CHECK(range.world->projectilesInFlight() == 0);
		const float hp = range.world->hitPoints(me.soldier);
		std::fprintf(stderr, "  hasOnTimeEffect %d: %.1f hit points left\n", effect ? 1 : 0, hp);
		CHECK(effect ? hp < 100 : hp == 100);
	}
}

// The dog-tag knife (0x00570ab0): the kit's isDogtagReplacement container
// takes the place of the knife for a player with totalDogtagCount 50 or
// more, unlocked or not.
TEST(GameWorld_DogtagReplacement)
{
	for (const int tags : {49, 50}) {
		Range range;
		range.templates.registerType(6, "Kit");
		range.templates.registerType(7, "ItemContainer");
		for (const char* name : {"knife", "knife_unlock"}) {
			world::ObjectTemplate* knife = range.templates.create("GenericFireArm", name);
			knife->settings()["itemIndex"] = "1";
		}
		range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
		world::ObjectTemplate* tag = range.templates.create("ItemContainer", "UnlockEU_AssaultDogTagReplacement");
		tag->settings()["isDogtagReplacement"] = "1";
		tag->settings()["replaceItem.list"] = "knife;";
		tag->children().push_back({"knife_unlock", {}, {}});
		world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
		kit->children().push_back({"knife", {}, {}});
		kit->children().push_back({"eu_ar_rifle", {}, {}});
		kit->children().push_back({"UnlockEU_AssaultDogTagReplacement", {}, {}});
		const int me = range.world->addPlayer("Me", 2, true);
		range.world->setKit(me, "EU_Assault", "us_light_soldier");
		range.world->setDogtagCount(me, tags);
		CHECK(range.world->spawnSoldier(me));
		game::GameWorld::PlayerInfo info;
		range.world->playerInfo(me, info);
		std::string first;
		for (const auto& [slot, name] : info.carried) {
			if (slot == 1) {
				first = name;
			}
		}
		std::fprintf(stderr, "  %d dog tags: %s\n", tags, first.c_str());
		CHECK(first == (tags >= 50 ? "knife_unlock" : "knife"));
	}
}

// Object.disableChildren (0x006f6fd0): a placed object's children leave
// the scene, so a gas tank's ladder can't be climbed.
TEST(GameWorld_DisabledChildrenHaveNoLadder)
{
	for (const bool disabled : {false, true}) {
		Range range;
		range.collisionTemplates.add("ladder_mesh",
			panelMesh({{-0.3f, 0, -0.05f}, {0.3f, 0, -0.05f}, {0.3f, 6, -0.05f}, {-0.3f, 6, -0.05f}},
				{{{0, 1, 2}, 0}, {{0, 2, 3}, 0}}));
		range.templates.registerType(8, "Ladder");
		range.templates.registerType(6, "SimpleObject");
		world::ObjectTemplate* ladder = range.templates.create("Ladder", "ladder_5m_c");
		ladder->settings()["collisionMesh"] = "ladder_mesh";
		world::ObjectTemplate* tank = range.templates.create("SimpleObject", "gastank_c");
		tank->children().push_back({"ladder_5m_c", {}, {}});
		Console console;
		world::registerWorldConsoleMethods(console, range.templates, range.objects);
		std::string out;
		console.execute("Object.create gastank_c", out);
		console.execute("Object.absolutePosition 0/0/40", out);
		if (disabled) {
			console.execute("Object.disableChildren 1", out);
		}
		console.execute("Object.disableChildren", out);
		CHECK(out == (disabled ? "1" : "0"));
		range.world->startRound();
		CHECK(range.world->spawnPlayer(2) != nullptr);
		const int me = range.world->localPlayer();
		game::GameWorld::PlayerInfo info;
		range.world->playerInfo(me, info);
		range.world->setSoldierPosition(info.soldier, {0, 0, 39.5f});
		game::SoldierInput climb;
		climb.aimPitch = 20;
		climb.throttle = 1;
		climb.turn = -info.yaw;
		bool on = false;
		for (int i = 0; i < 30 && !on; ++i) {
			range.world->setInput(me, climb);
			climb.turn = 0;
			range.world->tick(1 / 30.0f);
			on = range.world->onLadder(me);
		}
		CHECK(on == !disabled);
	}
}

// The unlocks' sprint modifiers (0x005706b0 -> the stamina's 0x00645790):
// sprintUseModifier slows the drain, sprintRechargeModifier speeds the
// recovery; setOverheatMod scales the named gadget's heat per round; and a
// squad member spawning on the beacon waits sv.spawnTime x its leader's
// beaconSpawnTimeMod (0x004bb220 -> player slot 0x108, 0x005913c0).
TEST(GameWorld_UnlockSprintHeatAndBeaconModifiers)
{
	const auto run = [](bool unlocked, float& drained, float& recovered, float& heat) {
		Range range;
		range.templates.registerType(6, "Kit");
		range.templates.registerType(7, "ItemContainer");
		world::ObjectTemplate* soldier = range.templates.find("us_light_soldier");
		soldier->settings()["sprintDissipationTime"] = "10";
		soldier->settings()["sprintRecoverTime"] = "20";
		soldier->settings()["sprintLimit"] = "0.1";
		world::ObjectTemplate* unlock = range.templates.create("ItemContainer", "UnlockEU_AssaultPlayer1");
		unlock->settings()["ability.sprintUseModifier"] = "0.5";
		unlock->settings()["ability.sprintRechargeModifier"] = "1.5";
		unlock->settings()["ability.setOverheatMod.list"] = "unl_active_camo 0.5;";
		world::ObjectTemplate* camo = range.templates.create("GenericFireArm", "unl_active_camo");
		camo->settings()["itemIndex"] = "5";
		camo->settings()["ammo.magSize"] = "-1";
		camo->settings()["fire.roundsPerMinute"] = "1800";
		camo->settings()["heatAddWhenFire"] = "0.02";
		camo->components().push_back("CamouflageAmmoComp");
		range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
		world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
		kit->children().push_back({"eu_ar_rifle", {}, {}});
		kit->children().push_back({"unl_active_camo", {}, {}});
		kit->children().push_back({"UnlockEU_AssaultPlayer1", {}, {}});
		const int me = range.world->addPlayer("Me", 2, true);
		range.world->setKit(me, "EU_Assault", "us_light_soldier");
		if (unlocked) {
			range.world->setUnlocks(me, {"UnlockEU_AssaultPlayer1"});
		}
		CHECK(range.world->spawnSoldier(me));
		game::SoldierInput input;
		input.throttle = 1;
		input.sprint = true;
		for (int i = 0; i < 120; ++i) { // four seconds' sprint
			range.world->setInput(me, input);
			range.world->tick(1 / 30.0f);
		}
		game::GameWorld::PlayerInfo info;
		range.world->playerInfo(me, info);
		drained = 1 - info.stamina;
		const float low = info.stamina;
		for (int i = 0; i < 45; ++i) { // a second and a half standing
			range.world->setInput(me, {});
			range.world->tick(1 / 30.0f);
		}
		range.world->playerInfo(me, info);
		recovered = info.stamina - low;
		input = {};
		input.selectItem = 5;
		range.world->setInput(me, input);
		range.world->tick(1 / 30.0f);
		input = {};
		input.fire = true;
		range.world->setInput(me, input);
		range.world->tick(1 / 30.0f);
		range.world->playerInfo(me, info);
		heat = info.heat;
	};
	float drained[2], recovered[2], heat[2];
	run(false, drained[0], recovered[0], heat[0]);
	run(true, drained[1], recovered[1], heat[1]);
	std::fprintf(stderr, "  drained %.3f / %.3f, recovered %.3f / %.3f, heat %.4f / %.4f\n", drained[0], drained[1],
		recovered[0], recovered[1], heat[0], heat[1]);
	CHECK(drained[0] > 0.1f && std::fabs(drained[1] - drained[0] * 0.5f) < 0.01f);
	CHECK(recovered[0] > 0.05f && std::fabs(recovered[1] - recovered[0] * 1.5f) < 0.01f);
	CHECK(heat[0] > 0 && std::fabs(heat[1] - heat[0] * 0.5f) < 1e-4f);

	// The beacon: a member who chose it waits 15 s x the leader's 0.8.
	Range range;
	range.templates.registerType(6, "Kit");
	range.templates.registerType(7, "ItemContainer");
	range.templates.create("ItemContainer", "UnlockEU_AssaultSquadLeader3")->settings()["ability.beaconSpawnTimeMod"] =
		"0.8";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"UnlockEU_AssaultSquadLeader3", {}, {}});
	const int leader = range.world->addPlayer("Leader", 2, true);
	const int member = range.world->addPlayer("Member", 2, true);
	CHECK(range.world->joinSquad(leader, range.world->openSquad(2)));
	CHECK(range.world->joinSquad(member, 1));
	for (const int id : {leader, member}) {
		range.world->setKit(id, "EU_Assault", "us_light_soldier");
	}
	range.world->setUnlocks(leader, {"UnlockEU_AssaultSquadLeader3"});
	CHECK(range.world->spawnSoldier(leader) && range.world->spawnSoldier(member));
	const auto waitAfterDeath = [&](int choice) {
		range.world->setSpawnChoice(member, choice);
		game::GameWorld::PlayerInfo info;
		range.world->playerInfo(member, info);
		range.world->setHitPoints(info.soldier, 0);
		range.world->tick(1 / 30.0f);
		range.world->playerInfo(member, info);
		const float wait = info.respawnIn;
		range.world->spawnSoldier(member);
		return wait;
	};
	const float plain = waitAfterDeath(-1), onBeacon = waitAfterDeath(game::GameWorld::kSpawnOnBeacon);
	std::fprintf(stderr, "  respawn wait %.2f, on the beacon %.2f\n", plain, onBeacon);
	CHECK(plain > 1 && std::fabs(onBeacon - plain * 0.8f) < 0.05f);
}

// An unlock's Ability lists: ability.addExtraAmmoItem <item> <rounds>
// <mags> gives the rifle the most rounds and magazines its entries name
// (the ammo comp's getters 0x005f4270 / 0x005f41b0: the template's magSize
// and nrOfMags plus the largest +8 and +4 of the entries naming it, not
// their sum), ability.setMaterialDamageMod cuts the damage of the rifle's
// projectile material (69 here) to the soldier by a quarter.
TEST(GameWorld_UnlockAbilityLists)
{
	Range range;
	range.templates.registerType(6, "Kit");
	range.templates.registerType(7, "ItemContainer");
	world::ObjectTemplate* armour = range.templates.create("ItemContainer", "UnlockEU_AssaultPlayer5");
	armour->settings()["ability.setMaterialDamageMod.list"] = "69 0.75;";
	armour->settings()["ability.addExtraAmmoItem.list"] = "eu_ar_rifle 2 1 0;EU_AR_Rifle 1 3 0;";
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"UnlockEU_AssaultPlayer5", {}, {}});
	const int plain = range.world->addPlayer("Plain", 2, true);
	range.world->setKit(plain, "EU_Assault", "us_light_soldier");
	CHECK(range.world->spawnSoldier(plain));
	const int armoured = range.world->addPlayer("Armoured", 2, true);
	range.world->setKit(armoured, "EU_Assault", "us_light_soldier");
	range.world->setUnlocks(armoured, {"UnlockEU_AssaultPlayer5"});
	CHECK(range.world->spawnSoldier(armoured));
	const auto mags = [&](int player) {
		const auto ammo = range.world->weaponAmmo(player);
		return ammo.empty() ? -1 : ammo.front().magazines;
	};
	const auto magSize = [&](int player) {
		const auto ammo = range.world->weaponAmmo(player);
		return ammo.empty() ? -1 : ammo.front().magSize;
	};
	std::fprintf(stderr, "  magazines: %d plain, %d with the unlock; rounds a magazine: %d, %d\n", mags(plain),
		mags(armoured), magSize(plain), magSize(armoured));
	CHECK(mags(plain) >= 0 && mags(armoured) == mags(plain) + 3);
	CHECK(magSize(plain) > 0 && magSize(armoured) == magSize(plain) + 2);
	for (const int player : {plain, armoured}) {
		const auto ammo = range.world->weaponAmmo(player);
		CHECK(!ammo.empty() && ammo.front().magsLeft == mags(player) - 1 && ammo.front().rounds == mags(player) * magSize(player));
	}
	// Owned but not chosen: the kit build's last pass (0x00570ab0) applies
	// every owned container's Ability all the same.
	const int owner = range.world->addPlayer("Owner", 2, true);
	range.world->setKit(owner, "EU_Assault", "us_light_soldier");
	range.world->setUnlocks(owner, {});
	range.world->setOwnedUnlocks(owner, {"UnlockEU_AssaultPlayer5"});
	CHECK(range.world->spawnSoldier(owner));
	CHECK(mags(owner) == mags(plain) + 3 && magSize(owner) == magSize(plain) + 2);
	game::GameWorld::PlayerInfo a, b;
	range.world->playerInfo(plain, a);
	range.world->playerInfo(armoured, b);
	world::ObjectTemplate* blast = range.templates.create("GenericProjectile", "blast");
	blast->components().push_back("DefaultDetonationComp");
	blast->settings()["detonation.explosionDamage"] = "40";
	blast->settings()["detonation.explosionMaterial"] = "69";
	CHECK(range.world->detonate("blast", (a.position + b.position) * 0.5f + physics::Vec3 {0, 1, 0}));
	const float lostPlain = 100 - range.world->hitPoints(a.soldier);
	const float lostArmoured = 100 - range.world->hitPoints(b.soldier);
	std::fprintf(stderr, "  blast: %.2f lost plain, %.2f with the unlock\n", lostPlain, lostArmoured);
	CHECK(lostPlain > 1 && std::fabs(lostArmoured - 0.75f * lostPlain) < 0.01f);
}

// replaceItem: an equipped unlock's rifle takes the place of the kit's
// own (the console method keeps the list), and is the one in hand.
TEST(GameWorld_UnlockReplacesItem)
{
	Range range;
	range.templates.registerType(6, "Kit");
	range.templates.registerType(7, "ItemContainer");
	Console console;
	world::registerWorldConsoleMethods(console, range.templates, range.objects);
	world::ObjectTemplate* better = range.templates.create("GenericFireArm", "unl_har_rifle");
	better->settings()["itemIndex"] = "3";
	better->settings()["projectileTemplate"] = "bullet";
	world::ObjectTemplate* unlock = range.templates.create("ItemContainer", "UnlockEU_AssaultLight3");
	unlock->children().push_back({"unl_har_rifle", {}, {}});
	std::string out;
	CHECK(console.execute("ObjectTemplate.activeSafe ItemContainer UnlockEU_AssaultLight3", out) == ConsoleResult::Ok);
	CHECK(console.execute("ObjectTemplate.replaceItem eu_ar_rifle", out) == ConsoleResult::Ok);
	CHECK(console.execute("ObjectTemplate.replaceItem unl_best_buy_rifle", out) == ConsoleResult::Ok);
	CHECK(unlock->settings()["replaceItem.list"] == "eu_ar_rifle;unl_best_buy_rifle;");
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"UnlockEU_AssaultLight3", {}, {}});
	const int plain = range.world->addPlayer("Plain", 2, true);
	range.world->setKit(plain, "EU_Assault", "us_light_soldier");
	CHECK(range.world->spawnSoldier(plain));
	const int equipped = range.world->addPlayer("Equipped", 2, true);
	range.world->setKit(equipped, "EU_Assault", "us_light_soldier");
	range.world->setUnlocks(equipped, {"UnlockEU_AssaultLight3"});
	CHECK(range.world->spawnSoldier(equipped));
	const auto carried = [&](int player) {
		std::vector<std::string> names;
		for (const auto& w : range.world->weaponAmmo(player)) {
			names.push_back(w.weapon);
		}
		return names;
	};
	CHECK(carried(plain) == std::vector<std::string> {"eu_ar_rifle"});
	CHECK(carried(equipped) == std::vector<std::string> {"unl_har_rifle"});
	game::GameWorld::PlayerInfo info;
	CHECK(range.world->playerInfo(equipped, info));
	const world::Object* held = range.objects.find(info.weapon);
	CHECK(held && held->objectTemplate()->name() == "unl_har_rifle");
}

// The kit build (0x00570ab0): a firearm replacement (isFirearmReplacement,
// firearmReplacement unl_har_rifle) applies by itself once its rifle is
// the player's, putting its shotgun in place of the base one; a
// replaceWithoutEquip container (the ...Player0 frag grenade) applies when
// owned, chosen or not.
TEST(GameWorld_FirearmReplacementAndOwnedUnlocks)
{
	Range range;
	range.templates.registerType(6, "Kit");
	range.templates.registerType(7, "ItemContainer");
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	const auto firearm = [&](const char* name, int slot) {
		world::ObjectTemplate* t = range.templates.create("GenericFireArm", name);
		t->settings()["itemIndex"] = std::to_string(slot);
		t->settings()["projectileTemplate"] = "bullet";
	};
	firearm("as_ar_shotgun", 5);
	firearm("unl_har_rifle", 3);
	firearm("unl_har_shotgun", 5);
	firearm("unl_grenade_frag", 7);
	world::ObjectTemplate* har = range.templates.create("ItemContainer", "UnlockHAR");
	har->children().push_back({"unl_har_rifle", {}, {}});
	har->settings()["replaceItem.list"] = "eu_ar_rifle;";
	world::ObjectTemplate* add = range.templates.create("ItemContainer", "UnlockHARShotgun");
	add->children().push_back({"unl_har_shotgun", {}, {}});
	add->settings()["isFirearmReplacement"] = "1";
	add->settings()["firearmReplacement"] = "unl_har_rifle";
	add->settings()["replaceItem.list"] = "as_ar_shotgun;";
	world::ObjectTemplate* frag = range.templates.create("ItemContainer", "UnlockPlayer0");
	frag->children().push_back({"unl_grenade_frag", {}, {}});
	frag->settings()["replaceWithoutEquip"] = "1";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	for (const char* child : {"eu_ar_rifle", "as_ar_shotgun", "UnlockHAR", "UnlockHARShotgun", "UnlockPlayer0"}) {
		kit->children().push_back({child, {}, {}});
	}
	const auto carried = [&](int player) {
		game::GameWorld::PlayerInfo info;
		range.world->playerInfo(player, info);
		std::vector<std::pair<int, std::string>> slots(info.carried.begin(), info.carried.end());
		std::sort(slots.begin(), slots.end());
		std::string list;
		for (const auto& [slot, name] : slots) {
			list += std::to_string(slot) + ":" + name + " ";
		}
		return list;
	};
	const int plain = range.world->addPlayer("Plain", 2, true);
	range.world->setKit(plain, "EU_Assault", "us_light_soldier");
	CHECK(range.world->spawnSoldier(plain));
	CHECK(carried(plain) == "3:eu_ar_rifle 5:as_ar_shotgun ");
	const int har2 = range.world->addPlayer("HAR", 2, true);
	range.world->setKit(har2, "EU_Assault", "us_light_soldier");
	range.world->setUnlocks(har2, {"UnlockHAR"});
	range.world->setOwnedUnlocks(har2, {"UnlockPlayer0"});
	CHECK(range.world->spawnSoldier(har2));
	std::fprintf(stderr, "  %s\n", carried(har2).c_str());
	CHECK(carried(har2) == "3:unl_har_rifle 5:unl_har_shotgun 7:unl_grenade_frag ");
	// The local player (a human) owns every unlock: with a selection of
	// none chosen (--unlocks, the kit menu's equipped set) the owned
	// replaceWithoutEquip frag grenade still applies, the HAR does not.
	range.world->localPlayerUnlocks = {};
	range.world->localPlayerOwned = {};
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const int local = range.world->localPlayer();
	range.world->setKit(local, "EU_Assault", "us_light_soldier");
	range.world->setHitPoints(range.world->playerObject(), 0);
	for (int i = 0; i < 30 * 30 && !range.world->spawnPlayer(2); ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(carried(local) == "3:eu_ar_rifle 5:as_ar_shotgun 7:unl_grenade_frag ");
}

// altItemIndex (template +0x2e4): the kit's add-item (0x00589510) puts an
// unlock whose itemIndex is held in its altItemIndex when that is free
// (unl_shotgun_02: 5 -> 6); with no free alternative it isn't added.
TEST(GameWorld_UnlockTakesItsAlternativeSlot)
{
	Range range;
	range.templates.registerType(6, "Kit");
	range.templates.registerType(7, "ItemContainer");
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	world::ObjectTemplate* mine = range.templates.create("GenericFireArm", "unl_mine");
	mine->settings()["itemIndex"] = "5";
	world::ObjectTemplate* shotgun = range.templates.create("GenericFireArm", "unl_shotgun_02");
	shotgun->settings()["itemIndex"] = "5";
	shotgun->settings()["altItemIndex"] = "6";
	world::ObjectTemplate* other = range.templates.create("GenericFireArm", "unl_other");
	other->settings()["itemIndex"] = "5";
	world::ObjectTemplate* unlock = range.templates.create("ItemContainer", "UnlockShotgun");
	unlock->children().push_back({"unl_shotgun_02", {}, {}});
	unlock->children().push_back({"unl_other", {}, {}});
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"unl_mine", {}, {}});
	kit->children().push_back({"UnlockShotgun", {}, {}});
	const int player = range.world->addPlayer("P", 2, true);
	range.world->setKit(player, "EU_Assault", "us_light_soldier");
	range.world->setUnlocks(player, {"UnlockShotgun"});
	CHECK(range.world->spawnSoldier(player));
	game::GameWorld::PlayerInfo info;
	CHECK(range.world->playerInfo(player, info));
	std::vector<std::pair<int, std::string>> slots(info.carried.begin(), info.carried.end());
	std::sort(slots.begin(), slots.end());
	CHECK(slots.size() == 3);
	CHECK(slots.size() == 3 && slots[1] == std::make_pair(5, std::string("unl_mine")));
	CHECK(slots.size() == 3 && slots[2] == std::make_pair(6, std::string("unl_shotgun_02")));
}

// A replacement unlock's item goes through the add-item rule like any
// other: the defibrillator holds 5, the rocket it replaces sat at 6, so
// the Gauss rocket goes to 6 too (it was put on 5 beside the defibrillator,
// the slot list showed the wrong icon and key 6 did nothing).
TEST(GameWorld_ReplacementItemKeepsTheFreeSlot)
{
	Range range;
	range.templates.registerType(6, "Kit");
	range.templates.registerType(7, "ItemContainer");
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	const auto firearm = [&](const char* name) {
		world::ObjectTemplate* t = range.templates.create("GenericFireArm", name);
		t->settings()["itemIndex"] = "5";
		t->settings()["altItemIndex"] = "6";
	};
	firearm("unl_defib");
	firearm("eu_ar_rocket");
	firearm("gauss_rocket");
	world::ObjectTemplate* rocket = range.templates.create("ItemContainer", "UnlockRocket");
	rocket->children().push_back({"eu_ar_rocket", {}, {}});
	world::ObjectTemplate* gauss = range.templates.create("ItemContainer", "UnlockGauss");
	gauss->children().push_back({"gauss_rocket", {}, {}});
	gauss->settings()["isFirearmReplacement"] = "1";
	gauss->settings()["replaceItem.list"] = "eu_ar_rocket;";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	for (const char* child : {"eu_ar_rifle", "unl_defib", "UnlockRocket", "UnlockGauss"}) {
		kit->children().push_back({child, {}, {}});
	}
	const int player = range.world->addPlayer("P", 2, true);
	range.world->setKit(player, "EU_Assault", "us_light_soldier");
	range.world->setUnlocks(player, {"UnlockRocket", "UnlockGauss"});
	CHECK(range.world->spawnSoldier(player));
	game::GameWorld::PlayerInfo info;
	CHECK(range.world->playerInfo(player, info));
	std::vector<std::pair<int, std::string>> slots(info.carried.begin(), info.carried.end());
	std::sort(slots.begin(), slots.end());
	CHECK(slots.size() == 3);
	CHECK(slots.size() == 3 && slots[1] == std::make_pair(5, std::string("unl_defib")));
	CHECK(slots.size() == 3 && slots[2] == std::make_pair(6, std::string("gauss_rocket")));
}

// --unlock-all with nothing chosen owns every unlock but must not apply
// every firearm replacement: the kit build (0x00570ab0, 0x0056dc10) applies
// one only when its firearmReplacement item and the first item it replaces
// are the player's (a base item or its container chosen). The Gauss rocket
// took the rocket slot of a player who never picked the Gauss rifle.
TEST(GameWorld_UnlockAllAppliesNoFirearmReplacement)
{
	Range range;
	range.templates.registerType(6, "Kit");
	range.templates.registerType(7, "ItemContainer");
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	const auto firearm = [&](const char* name, int slot) {
		world::ObjectTemplate* t = range.templates.create("GenericFireArm", name);
		t->settings()["itemIndex"] = std::to_string(slot);
	};
	firearm("eu_ar_rocket", 5);
	firearm("gauss_rifle", 3);
	firearm("gauss_rocket", 5);
	world::ObjectTemplate* rocket = range.templates.create("ItemContainer", "UnlockRocket");
	rocket->children().push_back({"eu_ar_rocket", {}, {}});
	world::ObjectTemplate* rifle = range.templates.create("ItemContainer", "UnlockGaussRifle");
	rifle->children().push_back({"gauss_rifle", {}, {}});
	world::ObjectTemplate* gauss = range.templates.create("ItemContainer", "UnlockGaussRocket");
	gauss->children().push_back({"gauss_rocket", {}, {}});
	gauss->settings()["isFirearmReplacement"] = "1";
	gauss->settings()["firearmReplacement"] = "gauss_rifle";
	gauss->settings()["replaceItem.list"] = "eu_ar_rocket;";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	for (const char* child : {"eu_ar_rifle", "UnlockRocket", "UnlockGaussRifle", "UnlockGaussRocket"}) {
		kit->children().push_back({child, {}, {}});
	}
	const auto fiveSlot = [&](int player) {
		game::GameWorld::PlayerInfo info;
		range.world->playerInfo(player, info);
		for (const auto& [slot, name] : info.carried) {
			if (slot == 5) {
				return name;
			}
		}
		return std::string();
	};
	const int all = range.world->addPlayer("All", 2, false);
	range.world->setUnlocks(all, {}, true);
	range.world->setKit(all, "EU_Assault", "us_light_soldier");
	CHECK(range.world->spawnSoldier(all));
	CHECK(fiveSlot(all) == "eu_ar_rocket");
	// Picked on the customise screen, the Gauss rifle's choice still swaps it.
	const int picked = range.world->addPlayer("Picked", 2, false);
	range.world->setUnlocks(picked, {}, true);
	range.world->setKit(picked, "EU_Assault", "us_light_soldier");
	range.world->setChosenUnlocks(picked, {"UnlockRocket", "UnlockGaussRifle"});
	CHECK(range.world->spawnSoldier(picked));
	CHECK(fiveSlot(picked) == "gauss_rocket");
}

// A lock-on weapon (target.targetSystem TSHeatSeeking): an enemy carrying
// a TTHeat target object in the lock cone is locking at once and locked
// after lockDelay; turned away, the lock holds for loseLockDelay, then
// goes.
TEST(GameWorld_WeaponLock)
{
	Range range;
	range.templates.registerType(8, "SimpleObject");
	world::ObjectTemplate* launcher = range.templates.find("eu_ar_rifle");
	launcher->settings()["target.targetSystem"] = "TSHeatSeeking";
	launcher->settings()["target.maxDistance"] = "450";
	launcher->settings()["target.lockAngle"] = "10";
	launcher->settings()["target.lockDelay"] = "1.5";
	launcher->settings()["target.loseLockDelay"] = "0.35";
	world::ObjectTemplate* jet = range.templates.create("SimpleObject", "jet");
	// us_ag's order: its MagneticObject ahead of its HeatObject, each a target of its own type.
	jet->children().push_back({"MagneticObject", {}, {}});
	jet->children().push_back({"HeatObject", {}, {}});
	range.templates.create("SimpleObject", "MagneticObject")->settings()["targetType"] = "TTMagnet";
	range.templates.create("SimpleObject", "HeatObject")->settings()["targetType"] = "TTHeat";
	CHECK(range.world->spawnPlayer(2) != nullptr);
	game::GameWorld::PlayerInfo me;
	range.world->playerInfo(range.world->localPlayer(), me);
	world::Object* enemy = range.objects.create(jet, {me.position.x, me.position.y + 1.6f, me.position.z + 60});
	enemy->setTeam(1);
	range.world->tick(1 / 30.0f);
	game::GameWorld::WeaponLockInfo lock = range.world->weaponLock(range.world->localPlayer());
	CHECK(lock.target == enemy->id() && lock.state == 1 && lock.maxDistance == 450 && lock.targetType == 2);
	// Tracking already warns the target (the launcher's first warning, before any shot).
	const auto warned = menu::WarningHud::seekersOn(*range.world, enemy);
	CHECK(warned.size() == 1 && warned[0].targetType == 2 && !warned[0].chasing);
	CHECK(menu::WarningHud::seekersOn(*range.world, nullptr).empty());
	for (int i = 0; i < 46; ++i) {
		range.world->tick(1 / 30.0f);
	}
	lock = range.world->weaponLock(range.world->localPlayer());
	CHECK(lock.target == enemy->id() && lock.state == 2);
	// Turned a quarter round: kept for 0.35 s, then lost.
	game::SoldierInput turn;
	turn.turn = 90;
	range.world->setPlayerInput(turn);
	range.world->tick(1 / 30.0f);
	range.world->setPlayerInput({});
	CHECK(range.world->weaponLock(range.world->localPlayer()).target == enemy->id());
	for (int i = 0; i < 12; ++i) {
		range.world->tick(1 / 30.0f);
	}
	lock = range.world->weaponLock(range.world->localPlayer());
	CHECK(lock.target == 0 && lock.state == 0);
	CHECK(menu::WarningHud::seekersOn(*range.world, enemy).empty());
}

// A soldier's lock-on shot says "missile_away" once (0x005e1ee0): the local
// player hears his own line at once, an unlocked shot says nothing.
TEST(GameWorld_LockedShotCallsOutOnce)
{
	Range range;
	range.templates.registerType(8, "SimpleObject");
	world::ObjectTemplate* launcher = range.templates.find("eu_ar_rifle");
	launcher->settings()["target.targetSystem"] = "TSHeatSeeking";
	launcher->settings()["target.maxDistance"] = "450";
	launcher->settings()["target.lockAngle"] = "10";
	launcher->settings()["target.lockDelay"] = "1.5";
	world::ObjectTemplate* jet = range.templates.create("SimpleObject", "jet");
	jet->children().push_back({"HeatObject", {}, {}});
	range.templates.create("SimpleObject", "HeatObject")->settings()["targetType"] = "TTHeat";
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const int me = range.world->localPlayer();
	const auto count = [&](int& away, int& heard) {
		for (const auto& e : range.world->takeLockEvents()) {
			away += e.kind == game::GameWorld::LockEvent::MissileAway;
		}
		for (const auto& h : range.world->takeRadioHeard()) {
			heard += h.voice == "missile_away" && h.receiver == me && h.sender == me && h.channel == 14;
		}
	};
	int away = 0, heard = 0;
	game::SoldierInput shoot;
	shoot.fire = true;
	range.world->setPlayerInput(shoot);
	range.world->tick(1 / 30.0f);
	count(away, heard);
	CHECK(away == 0 && heard == 0);
	game::GameWorld::PlayerInfo info;
	range.world->playerInfo(me, info);
	world::Object* enemy = range.objects.create(jet, {info.position.x, info.position.y + 1.6f, info.position.z + 60});
	enemy->setTeam(1);
	range.world->setPlayerInput({});
	for (int i = 0; i < 60; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->weaponLock(me).state == 2);
	away = heard = 0;
	count(away, heard);
	away = heard = 0;
	range.world->setPlayerInput(shoot);
	range.world->tick(1 / 30.0f);
	count(away, heard);
	CHECK(away == 1 && heard == 1);
}

// The lock-on update's candidate (0x005e1b30 -> 0x004cf290): the nearest
// target object in the cone. The team filter takes only a root with a
// control object (0x0042b2f0, 0x004cf337 .. 0x004cf38b): an empty vehicle
// of the shooter's side is no candidate, an object of that side without
// a control object is. A new candidate replaces a held lock only after
// more than loseLockDelay ticks.
TEST(GameWorld_WeaponLockTakesTheNearest)
{
	Range range;
	range.templates.registerType(8, "SimpleObject");
	range.templates.registerType(20, "PlayerControlObject");
	world::ObjectTemplate* launcher = range.templates.find("eu_ar_rifle");
	launcher->settings()["target.targetSystem"] = "TSHeatSeeking";
	launcher->settings()["target.maxDistance"] = "450";
	launcher->settings()["target.lockAngle"] = "20";
	launcher->settings()["target.lockDelay"] = "0.5";
	launcher->settings()["target.loseLockDelay"] = "0.2";
	world::ObjectTemplate* jet = range.templates.create("SimpleObject", "jet");
	jet->children().push_back({"HeatObject", {}, {}});
	range.templates.create("SimpleObject", "HeatObject")->settings()["targetType"] = "TTHeat";
	CHECK(range.world->spawnPlayer(2) != nullptr);
	game::GameWorld::PlayerInfo me;
	range.world->playerInfo(range.world->localPlayer(), me);
	const float eye = me.position.y + 1.6f;
	world::Object* far = range.objects.create(jet, {me.position.x, eye, me.position.z + 200});
	far->setTeam(1);
	world::Object* nearer = range.objects.create(jet, {me.position.x + 20, eye, me.position.z + 80}); // ~14 degrees off
	nearer->setTeam(2); // our side's, without a control object
	world::ObjectTemplate* hover = range.templates.create("PlayerControlObject", "hover");
	hover->children().push_back({"HeatObject", {}, {}});
	world::Object* ownVehicle = range.objects.create(hover, {me.position.x, eye, me.position.z + 40});
	ownVehicle->setTeam(2); // an empty one of our own side
	range.world->tick(1 / 30.0f);
	game::GameWorld::WeaponLockInfo lock = range.world->weaponLock(range.world->localPlayer());
	CHECK(lock.target == nearer->id() && lock.state == 1);
	int ticks = 1;
	while (range.world->weaponLock(range.world->localPlayer()).state != 2 && ticks < 60) {
		range.world->tick(1 / 30.0f);
		++ticks;
	}
	std::fprintf(stderr, "  locked after %d ticks\n", ticks);
	CHECK(ticks == 17); // the 16th tick after the one it was taken on: strictly past lockDelay's 15
	// The nearer one goes: the far one replaces it after more than 6 ticks.
	nearer->setPosition({me.position.x - 200, eye, me.position.z});
	for (int i = 0; i < 6; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->weaponLock(range.world->localPlayer()).target == nearer->id());
	range.world->tick(1 / 30.0f);
	range.world->tick(1 / 30.0f);
	lock = range.world->weaponLock(range.world->localPlayer());
	CHECK(lock.target == far->id() && lock.state == 1);
}

// A vehicle's TargetObject switches itself off (0x0058eba0): with
// HeatObject's disableWhenEmptyVehicle an empty one, never sat in, can't
// be locked; without it, it can. (A wreck is out of the lock either way:
// it counts as destroyed.)
TEST(GameWorld_TargetObjectOffWhenEmpty)
{
	for (int off = 0; off < 2; ++off) {
		Range range;
		range.collisionTemplates.add("crate_mesh", boxMesh(1));
		range.templates.registerType(8, "SimpleObject");
		range.templates.registerType(20, "PlayerControlObject");
		range.templates.registerType(23, "Engine");
		world::ObjectTemplate* launcher = range.templates.find("eu_ar_rifle");
		launcher->settings()["target.targetSystem"] = "TSHeatSeeking";
		launcher->settings()["target.maxDistance"] = "450";
		launcher->settings()["target.lockAngle"] = "20";
		launcher->settings()["target.lockDelay"] = "0.1";
		range.templates.create("Engine", "crate_engine")->settings()["engineType"] = "c_ETCar";
		world::ObjectTemplate* heat = range.templates.create("SimpleObject", "HeatObject");
		heat->settings()["targetType"] = "TTHeat";
		heat->settings()["disableWhenEmptyVehicle"] = off ? "1" : "0";
		heat->settings()["disableWhenEmptyVehicleDelay"] = "5";
		world::ObjectTemplate* crate = range.templates.create("PlayerControlObject", "crate");
		makeMobile(*crate, "crate_mesh");
		crate->children().push_back({"crate_engine", {}, {}});
		crate->children().push_back({"HeatObject", {}, {}});
		CHECK(range.world->spawnPlayer(2) != nullptr);
		game::GameWorld::PlayerInfo me;
		range.world->playerInfo(range.world->localPlayer(), me);
		world::Object* enemy = range.objects.create(crate, {me.position.x, 1, me.position.z + 40});
		enemy->setTeam(1);
		for (int i = 0; i < 10; ++i) {
			range.world->tick(1 / 30.0f);
		}
		const game::GameWorld::WeaponLockInfo lock = range.world->weaponLock(range.world->localPlayer());
		CHECK(off ? lock.target == 0 : lock.target == enemy->id() && lock.state == 2);
	}
}

// The empty vehicle's delay (0x0058eba0): -1 when its last rider (+0x1a0)
// is the machine's local player, so a vehicle the local player got out of
// goes dark at once; one a bot got out of stays lockable for the
// template's 5 s.
TEST(GameWorld_TargetObjectOffAtOnceForTheLocalLeaver)
{
	for (const bool local : {true, false}) {
		Range range;
		range.collisionTemplates.add("crate_mesh", boxMesh(1));
		range.templates.registerType(8, "SimpleObject");
		range.templates.registerType(20, "PlayerControlObject");
		range.templates.registerType(23, "Engine");
		world::ObjectTemplate* launcher = range.templates.find("eu_ar_rifle");
		launcher->settings()["target.targetSystem"] = "TSHeatSeeking";
		launcher->settings()["target.maxDistance"] = "450";
		launcher->settings()["target.lockAngle"] = "180";
		launcher->settings()["target.lockDelay"] = "0.1";
		range.templates.create("Engine", "crate_engine")->settings()["engineType"] = "c_ETCar";
		world::ObjectTemplate* heat = range.templates.create("SimpleObject", "HeatObject");
		heat->settings()["targetType"] = "TTHeat";
		heat->settings()["disableWhenEmptyVehicle"] = "1";
		heat->settings()["disableWhenEmptyVehicleDelay"] = "5";
		world::ObjectTemplate* crate = range.templates.create("PlayerControlObject", "crate");
		range.addEntry(*crate);
		makeMobile(*crate, "crate_mesh");
		crate->children().push_back({"crate_engine", {}, {}});
		crate->children().push_back({"HeatObject", {}, {}});
		CHECK(range.world->spawnPlayer(2) != nullptr);
		const int me = range.world->localPlayer();
		game::GameWorld::PlayerInfo info;
		range.world->playerInfo(me, info);
		const int rider = local ? me : range.world->addPlayer("Rider", 1, true);
		if (!local) {
			CHECK(range.world->spawnSoldier(rider));
		}
		range.world->playerInfo(rider, info);
		world::Object* car = range.objects.create(crate, {info.position.x, 1, info.position.z + 2});
		car->setTeam(1);
		const auto press = [&](bool use) {
			game::SoldierInput input;
			input.use = use;
			if (rider == me) {
				range.world->setPlayerInput(input);
			} else {
				range.world->setInput(rider, input);
			}
			range.world->tick(1 / 30.0f);
		};
		range.world->tick(1 / 30.0f);
		press(true);
		press(false);
		CHECK(range.world->playerInfo(rider, info) && info.vehicle == car->id());
		press(true);
		press(false);
		CHECK(range.world->playerInfo(rider, info) && info.vehicle == 0);
		if (!local) {
			range.world->playerInfo(me, info);
			range.world->setSoldierPosition(info.soldier, {car->position().x, 0, car->position().z - 20});
		}
		for (int i = 0; i < 10; ++i) {
			range.world->tick(1 / 30.0f);
		}
		const game::GameWorld::WeaponLockInfo lock = range.world->weaponLock(me);
		CHECK(local ? lock.target == 0 : lock.target == car->id() && lock.state == 2);
	}
}

// A heat seeker's round (SeekClosestTargetComp, TTHeat): fired locked it
// has the launcher's target and turns after it (0x005e1ee0, 0x005ec260);
// fired unlocked with reLockTime 9999 it never takes one.
TEST(GameWorld_HeatSeekerChasesItsLock)
{
	for (const bool locked : {true, false}) {
		Range range;
		range.templates.registerType(8, "SimpleObject");
		world::ObjectTemplate* launcher = range.templates.find("eu_ar_rifle");
		launcher->settings()["target.targetSystem"] = "TSHeatSeeking";
		launcher->settings()["target.maxDistance"] = "450";
		launcher->settings()["target.lockAngle"] = "40";
		launcher->settings()["target.lockDelay"] = locked ? "0.2" : "30";
		launcher->settings()["projectileTemplate"] = "heat_missile";
		launcher->settings()["velocity"] = "40";
		world::ObjectTemplate* missile = range.templates.create("GenericProjectile", "heat_missile");
		missile->settings()["damage"] = "100";
		missile->settings()["gravityModifier"] = "0";
		missile->settings()["timeToLive"] = "CRD_NONE/10/0/0";
		missile->settings()["seek.targetType"] = "TTHeat";
		missile->settings()["seek.reLockTime"] = "9999";
		missile->settings()["seek.maxAngleLock"] = "40";
		missile->settings()["follow.maxYaw"] = "3";
		missile->settings()["follow.maxPitch"] = "3";
		world::ObjectTemplate* jet = range.templates.create("SimpleObject", "jet");
		jet->children().push_back({"HeatObject", {}, {}});
		range.templates.create("SimpleObject", "HeatObject")->settings()["targetType"] = "TTHeat";
		CHECK(range.world->spawnPlayer(2) != nullptr);
		game::GameWorld::PlayerInfo me;
		range.world->playerInfo(range.world->localPlayer(), me);
		world::Object* enemy = range.objects.create(jet, {me.position.x + 40, me.position.y + 1.6f, me.position.z + 80});
		enemy->setTeam(1);
		for (int i = 0; i < 10; ++i) {
			range.world->tick(1 / 30.0f);
		}
		CHECK((range.world->weaponLock(range.world->localPlayer()).state == 2) == locked);
		game::SoldierInput fire;
		fire.fire = true;
		range.world->setPlayerInput(fire);
		range.world->tick(1 / 30.0f);
		range.world->setPlayerInput({});
		CHECK(range.world->projectiles().size() == 1);
		for (int i = 0; i < 30 && !range.world->projectiles().empty(); ++i) {
			range.world->tick(1 / 30.0f);
		}
		CHECK(!range.world->projectiles().empty());
		if (range.world->projectiles().empty()) {
			continue;
		}
		const auto& round = range.world->projectiles().front();
		std::fprintf(stderr, "  %s: after 1 s at x %.1f, target %u\n", locked ? "locked" : "unlocked", round.position.x - me.position.x,
			round.lockedOn);
		CHECK((round.lockedOn == enemy->id()) == locked);
		CHECK(locked ? round.position.x - me.position.x > 5 : std::fabs(round.position.x - me.position.x) < 1);
	}
}

// The lock's feedback (0x005e1b30): a TSLaserGuided lock is announced
// once locked, 35 ticks after the target was taken ("target_aquired" to
// the local player), and its destroyed target is "target_lost".
TEST(GameWorld_LockFeedback)
{
	Range range;
	range.templates.registerType(8, "SimpleObject");
	world::ObjectTemplate* launcher = range.templates.find("eu_ar_rifle");
	launcher->settings()["target.targetSystem"] = "TSLaserGuided";
	launcher->settings()["target.maxDistance"] = "450";
	launcher->settings()["target.lockAngle"] = "10";
	launcher->settings()["target.lockDelay"] = "0.5";
	launcher->settings()["target.loseLockDelay"] = "0.2";
	world::ObjectTemplate* tank = range.templates.create("SimpleObject", "painted");
	tank->children().push_back({"LaserTarget", {}, {}});
	range.templates.create("SimpleObject", "LaserTarget")->settings()["targetType"] = "TTLaser";
	CHECK(range.world->spawnPlayer(2) != nullptr);
	game::GameWorld::PlayerInfo me;
	range.world->playerInfo(range.world->localPlayer(), me);
	world::Object* enemy = range.objects.create(tank, {me.position.x, me.position.y + 1.6f, me.position.z + 60});
	enemy->setTeam(1);
	range.world->takeRadioHeard();
	std::vector<game::GameWorld::LockEvent> events;
	std::vector<std::string> heard;
	const auto run = [&](int ticks) {
		for (int i = 0; i < ticks; ++i) {
			range.world->tick(1 / 30.0f);
			for (const auto& e : range.world->takeLockEvents()) {
				events.push_back(e);
			}
			for (const auto& h : range.world->takeRadioHeard()) {
				heard.push_back(h.voice);
			}
		}
	};
	run(20); // locked after 0.5 s, not yet said
	CHECK(range.world->weaponLock(range.world->localPlayer()).state == 2);
	CHECK(events.empty());
	run(20); // 35 ticks after the target was taken
	CHECK(events.size() == 1 && events[0].kind == game::GameWorld::LockEvent::Acquired && events[0].target == enemy->id()
		&& events[0].system == 2);
	CHECK(heard.size() == 1 && heard[0] == "target_aquired");
	enemy->setDestroyed(true);
	run(15);
	CHECK(events.size() == 2 && events[1].kind == game::GameWorld::LockEvent::Lost);
	CHECK(heard.size() == 2 && heard[1] == "target_lost");
}

// The armour's effect levels (0x00654730) and the spectacular hit
// (0x006525f0 with the generator 0x0042b230).
TEST(GameWorld_ArmorEffectLevels)
{
	using Step = game::GameWorld::ArmorEffectStep;
	const std::vector<int> levels {50, 50, 0, -1, -100};
	const int none = game::GameWorld::kNoArmorEffect;
	int group = 0;
	CHECK(game::GameWorld::armorEffectStep(levels, 100, 60, none, group) == Step::Keep); // above every level
	CHECK(game::GameWorld::armorEffectStep(levels, 60, 40, none, group) == Step::Start && group == 50);
	// Killed outright: the level-0 group (the wreck's explosion) from none.
	CHECK(game::GameWorld::armorEffectStep(levels, 100, 0, none, group) == Step::Start && group == 0);
	CHECK(game::GameWorld::armorEffectStep(levels, 40, 30, 50, group) == Step::Keep); // no level passed
	CHECK(game::GameWorld::armorEffectStep(levels, 30, -20, 50, group) == Step::Start && group == -1);
	CHECK(game::GameWorld::armorEffectStep(levels, 30, 0, 50, group) == Step::Start && group == 0);
	CHECK(game::GameWorld::armorEffectStep(levels, -20, -100, -1, group) == Step::Start && group == -100);
	CHECK(game::GameWorld::armorEffectStep(levels, 40, 80, 50, group) == Step::Stop); // repaired past them all
	CHECK(game::GameWorld::armorPercent(40, 100, 50) == 40 && game::GameWorld::armorPercent(-10, 100, 50) == -20);
	CHECK(game::GameWorld::armorPercent(0.5f, 100, 50) == 1);
	CHECK(game::GameWorld::armorPercent(-1e10f, 100, 50) == INT32_MIN); // the force field's loss: _ftol's 0x80000000
	// Object 3 can die spectacularly (the generator gives 1891080048 for
	// it), 1 and 2 never; for 3 a hit of over 25 % of armor.hitPoints is, or
	// one with over 20 % between what it takes and what it leaves.
	CHECK(game::GameWorld::spectacularHit(3, 10, -15, 100));
	CHECK(!game::GameWorld::spectacularHit(3, 10, -5, 100));
	CHECK(game::GameWorld::spectacularHit(3, 50, 40, 100));
	CHECK(!game::GameWorld::spectacularHit(3, 50, 29, 100)); // 21 taken, 29 left
	CHECK(game::GameWorld::spectacularHit(3, 24, 22.5f, 100));
	CHECK(!game::GameWorld::spectacularHit(1, 10, -50, 100) && !game::GameWorld::spectacularHit(2, 10, -50, 100));
}

namespace {

// An effect bundle of one sprite system `height` up (an emitter there to find).
void effectBundle(world::ObjectTemplateManager& templates, const std::string& name, float height)
{
	world::ObjectTemplate* sparks = templates.create("SpriteParticleSystem", name + "_sparks");
	sparks->settings()["emitFrequency"] = "10";
	sparks->settings()["emitTime"] = "10";
	sparks->settings()["timeToLive"] = "0.5";
	sparks->settings()["textureName"] = "spark";
	templates.create("EffectBundle", name)->children().push_back({name + "_sparks", {0, height, 0}, {}});
}

const effects::Emitter* emitterAt(const game::GameWorld& world, float height, uint32_t anchor, bool running)
{
	for (const auto& e : world.effects().emitterList()) {
		if (e->anchor == anchor && e->stopped() != running && std::fabs(e->position().y - height) < 0.6f) {
			return e.get();
		}
	}
	return nullptr;
}

} // namespace

// A vehicle's armour effects (0x006549a0): the level's group as its percent
// falls past it, attached and following it above 0, left in the world at 0
// and -100; a spectacular hit takes the level's spectacular group; the
// wreck's -100 group goes off as it goes.
TEST(GameWorld_VehicleArmorEffects)
{
	for (int spectacular = 0; spectacular < 2; ++spectacular) {
		Range range;
		range.collisionTemplates.add("crate_mesh", boxMesh(1));
		range.templates.registerType(20, "PlayerControlObject");
		range.templates.registerType(21, "EffectBundle");
		range.templates.registerType(22, "SpriteParticleSystem");
		effectBundle(range.templates, "e_smoke", 5);
		effectBundle(range.templates, "e_boom", 10);
		effectBundle(range.templates, "e_boom_spec", 20);
		effectBundle(range.templates, "e_final", 30);
		range.templates.registerType(23, "Engine");
		range.templates.registerType(24, "SimpleObject");
		range.templates.create("Engine", "crate_engine")->settings()["engineType"] = "c_ETCar";
		world::ObjectTemplate* crate = range.templates.create("PlayerControlObject", "crate");
		makeMobile(*crate, "crate_mesh");
		crate->children().push_back({"crate_engine", {}, {}});
		crate->settings()["armor.maxHitPoints"] = "100";
		crate->settings()["armor.wreckHitPoints"] = "50";
		crate->settings()["armor.timeToStayAsWreck"] = "1";
		crate->settings()["armor.addArmorEffect.list"] =
			"50 e_smoke 0/0/0 0/0/0;0 e_boom 0/0/0 0/0/0;-100 e_final 0/0/0 0/0/0;";
		crate->settings()["armor.addArmorEffectSpectacular.list"] = "0 e_boom_spec 0/0/0 0/0/0;";
		world::ObjectTemplate* blast = range.templates.create("GenericProjectile", "shell");
		blast->components().push_back("DefaultDetonationComp");
		blast->settings()["detonation.explosionDamage"] = "60";
		blast->settings()["detonation.explosionRadius"] = "10";
		blast->settings()["detonation.explosionMaterial"] = "0";
		// Fillers until the next object's id can die spectacularly (or can't).
		world::ObjectTemplate* filler = range.templates.create("SimpleObject", "filler");
		for (int i = 0; i < 20; ++i) {
			const uint32_t next = range.objects.create(filler, {500, 0, 500})->id() + 1;
			if (game::GameWorld::spectacularHit(next, 50, -50, 100) == (spectacular != 0)) {
				break;
			}
		}
		const uint32_t id = range.objects.create(crate, {0, 1, 40})->id();
		range.world->tick(1 / 30.0f); // its body
		const int me = range.world->localPlayer() >= 0 ? range.world->localPlayer() : range.world->addPlayer("Me", 2, false);
		CHECK(range.world->detonate("shell", {0, 1, 41}, me));
		range.world->tick(1 / 30.0f);
		const float left = range.world->hitPoints(id);
		CHECK(left < 50 && left > 0);
		CHECK(emitterAt(*range.world, 6, id, true) != nullptr); // e_smoke, following the crate
		CHECK(range.world->detonate("shell", {0, 1, 41}, me));
		range.world->tick(1 / 30.0f);
		CHECK(range.world->hitPoints(id) <= 0);
		CHECK(emitterAt(*range.world, 6, id, true) == nullptr); // the smoke's emitter stopped
		const bool spec = game::GameWorld::spectacularHit(id, left, range.world->hitPoints(id), 100);
		std::fprintf(stderr, "  crate %u: %.1f then %.1f hit points, spectacular %d\n", id, left, range.world->hitPoints(id), spec);
		CHECK(spec == (spectacular != 0));
		CHECK((emitterAt(*range.world, 21, 0, true) != nullptr) == spec);  // e_boom_spec, in the world
		CHECK((emitterAt(*range.world, 11, 0, true) != nullptr) == !spec); // e_boom
		CHECK(emitterAt(*range.world, 31, 0, true) == nullptr);
		for (int i = 0; i < 40 && range.objects.find(id); ++i) {
			range.world->tick(1 / 30.0f);
		}
		CHECK(!range.objects.find(id));
		CHECK(emitterAt(*range.world, 31, 0, true) != nullptr); // e_final as the wreck went
	}
}

// Tracer rounds and the fire modes for the player's rifle: one round a
// press in single fire, the toggle (c_PIToggleFireRate) to automatic with
// its SwitchFireRate sound, every second round a tracer the effects draw.
// The soldier's weapon updates with the objects, before the nodes' move
// (retail tick 0x004afb20), and a round's node joins the move list as it
// is made (0x005f6ba0 -> PhysicsNodeManager slot 0x14): fired while
// walking, the round leaves from where the soldier stood at the tick's
// start and has flown its first step by the tick's end.
TEST(GameWorld_RoundsLeaveBeforeTheMove)
{
	Range range;
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const int me = range.world->localPlayer();
	game::SoldierInput walk;
	walk.throttle = 1;
	range.world->setPlayerInput(walk);
	for (int i = 0; i < 30; ++i) {
		range.world->tick(1 / 30.0f);
	}
	game::GameWorld::PlayerInfo before, after;
	CHECK(range.world->playerInfo(me, before));
	walk.fire = true;
	range.world->setPlayerInput(walk);
	range.world->tick(1 / 30.0f);
	CHECK(range.world->playerInfo(me, after));
	CHECK(range.world->projectiles().size() == 1);
	const game::Projectile& round = range.world->projectiles().front();
	const auto across = [](const physics::Vec3& a, const physics::Vec3& b) {
		return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.z - b.z) * (a.z - b.z));
	};
	std::printf("  the soldier walked %.3f m this tick; the round left %.3f m from the start, %.3f from the end; flew %.3f m\n",
		across(before.position, after.position), across(round.origin, before.position), across(round.origin, after.position),
		across(round.position, round.origin));
	CHECK(across(before.position, after.position) > 0.05f);
	CHECK(across(round.origin, before.position) < 0.01f); // at the eye: the rifle authors no projectileStartPosition (0x005f1a20)
	CHECK(std::fabs(across(round.position, round.origin) - 10) < 0.5f);       // 300 m/s for a tick
}

// What a round takes from its soldier (retail 0x005f31d0 / 0x005e5720):
// a fired one the node's reported velocity (slot 0x64: the last step's
// displacement x 30, nothing standing), a thrown one the node's own
// (slot 0x58, which on the ground holds a tick of gravity, -0.486 m/s, and
// on the jump's tick the jump's 6 m/s up: the soldier's input handling,
// 0x004ad5c0 -> player slot 0x44 -> 0x0058a6d0, runs before the objects'
// update that throws).
TEST(GameWorld_RoundsTakeTheSoldiersVelocity)
{
	// Standing still for a second, then the trigger, level: the round's
	// vertical velocity as it leaves.
	const auto leaves = [](bool thrown, bool jump = false) {
		Range range;
		if (thrown) {
			world::ObjectTemplate* rifle = range.templates.find("eu_ar_rifle");
			rifle->components().push_back("ThrownFireComp");
			rifle->settings()["fire.pullbackTime"] = "0";
		}
		CHECK(range.world->spawnPlayer(2) != nullptr);
		for (int i = 0; i < 30; ++i) {
			range.world->tick(1 / 30.0f);
		}
		game::SoldierInput fire;
		fire.fire = true;
		fire.jump = jump;
		range.world->setPlayerInput(fire);
		for (int i = 0; i < 5 && range.world->projectiles().empty(); ++i) {
			range.world->tick(1 / 30.0f);
		}
		CHECK(range.world->projectiles().size() == 1);
		return range.world->projectiles().empty() ? 99.0f : range.world->projectiles().back().velocity.y;
	};
	const float shot = leaves(false), throw_ = leaves(true), leap = leaves(true, true);
	std::printf("  vertical velocity as it leaves: fired %.3f, thrown %.3f, thrown on the jump %.3f\n", shot, throw_, leap);
	CHECK(std::fabs(shot) < 1e-3f);
	CHECK(std::fabs(throw_ + 0.486f) < 0.01f);
	CHECK(std::fabs(leap - 6.0f) < 0.01f); // the jump's velocity is the node's at once (0x0058a6d0, slot 0x5c)
}

TEST(GameWorld_TracersAndFireModes)
{
	Range range;
	range.templates.registerType(20, "Particle");
	range.templates.create("Particle", "p_tracer")->setGeometry("p_tracer_mesh");
	world::ObjectTemplate* bullet = range.templates.find("bullet");
	bullet->settings()["tracerTemplate"] = "p_tracer";
	bullet->settings()["tracerInterval"] = "2";
	bullet->settings()["tracerScaler"] = "10";
	bullet->settings()["tracerSizeModifier"] = "0.5";
	for (const char* rifle : {"eu_ar_rifle", "as_ar_rifle"}) {
		range.templates.find(rifle)->settings()["fire.addFireRate.list"] = "0 2";
	}
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const auto run = [&](int ticks, const game::SoldierInput& input) {
		range.world->setPlayerInput(input);
		for (int i = 0; i < ticks; ++i) {
			range.world->tick(1 / 30.0f);
		}
	};
	game::SoldierInput fire;
	fire.fire = true;
	game::GameWorld::PlayerInfo me;
	const auto fired = [&] {
		return range.world->playerWeapon() ? 30 - range.world->playerWeapon()->roundsInMag() : -1;
	};
	CHECK(range.world->playerFireMode() == game::kFireSingle);
	run(1, fire);
	CHECK(fired() == 1);
	size_t tracers = 0;
	float longest = 0;
	std::string geometry;
	range.world->effects().forEachMeshGroup([&](const std::string& g, bool, const std::vector<effects::MeshSprite>& list) {
		geometry = g;
		tracers += list.size();
		for (const auto& s : list) {
			longest = std::fmax(longest, std::sqrt(physics::lengthSquared(s.rotation.rows[2])));
		}
	});
	CHECK(geometry == "p_tracer_mesh" && tracers == 1 && std::fabs(longest - 5) < 0.01f); // 10 m flown, 5 m long
	run(29, fire);
	CHECK(fired() == 1); // held: still one
	run(1, {});
	game::SoldierInput toggle;
	toggle.toggleFireRate = true;
	range.world->takeWeaponSounds();
	run(1, toggle);
	const auto sounds = range.world->takeWeaponSounds();
	CHECK(range.world->playerFireMode() == game::kFireAutomatic);
	CHECK(std::count_if(sounds.begin(), sounds.end(), [](const auto& s) {
		return s.kind == game::GameWorld::WeaponSoundEvent::SwitchFireRate && s.weapon == "eu_ar_rifle";
	}) == 1);
	run(1, {});
	run(30, fire);
	CHECK(fired() == 11);
	const auto& flying = range.world->projectiles();
	const long withTracer = std::count_if(flying.begin(), flying.end(), [](const game::Projectile& p) { return p.tracer; });
	std::fprintf(stderr, "  %zu rounds flying, %ld with tracers\n", flying.size(), withTracer);
	CHECK(withTracer * 2 >= static_cast<long>(flying.size()) - 1 && withTracer * 2 <= static_cast<long>(flying.size()) + 1);
}

// Leaving a seat with hasRestrictedExit (0x005c7840): the exit location,
// else the same mirrored across x, where nothing stands between; with
// every place blocked the soldier stays in.
TEST(GameWorld_RestrictedExit)
{
	for (int blocked = 0; blocked < 3; ++blocked) {
		Range range;
		range.collisionTemplates.add("jeep_mesh", boxMesh(1));
		range.collisionTemplates.add("wall_mesh", wallMesh(4, 4));
		range.templates.registerType(20, "PlayerControlObject");
		range.templates.registerType(21, "SimpleObject");
		range.templates.registerType(23, "Engine");
		range.templates.create("Engine", "jeep_engine")->settings()["engineType"] = "c_ETCar";
		world::ObjectTemplate* jeep = range.templates.create("PlayerControlObject", "jeep");
		range.addEntry(*jeep);
		makeMobile(*jeep, "jeep_mesh");
		jeep->children().push_back({"jeep_engine", {}, {}});
		jeep->settings()["soldierExitLocation"] = "-3/0/0";
		jeep->settings()["hasRestrictedExit"] = "1";
		jeep->settings()["exitSpeedMod"] = "0.5";
		world::ObjectTemplate* wall = range.templates.create("SimpleObject", "wall");
		wall->settings()["collisionMesh"] = "wall_mesh";
		// Walls along z beside the jeep: none, on its left (-x), on both sides.
		if (blocked >= 1) {
			range.objects.create(wall, {-2, -1, 3}, {90, 0, 0});
		}
		if (blocked == 2) {
			range.objects.create(wall, {2, -1, 3}, {90, 0, 0});
		}
		range.objects.create(jeep, {0, 1, 3});
		range.world->startRound(); // the walls' collision
		CHECK(range.world->spawnPlayer(2) != nullptr);
		range.world->tick(1 / 30.0f); // the jeep's body
		game::SoldierInput use;
		use.use = true;
		range.world->setPlayerInput(use);
		range.world->tick(1 / 30.0f);
		range.world->setPlayerInput({});
		range.world->tick(1 / 30.0f);
		game::GameWorld::PlayerInfo me;
		CHECK(range.world->playerInfo(range.world->localPlayer(), me) && me.vehicle != 0);
		range.world->setPlayerInput(use);
		range.world->tick(1 / 30.0f);
		range.world->setPlayerInput({});
		range.world->tick(1 / 30.0f);
		range.world->playerInfo(range.world->localPlayer(), me);
		std::fprintf(stderr, "  blocked %d: %s at x %.2f\n", blocked, me.vehicle ? "still in" : "out", me.position.x);
		if (blocked == 2) {
			CHECK(me.vehicle != 0);
		} else {
			CHECK(me.vehicle == 0);
			CHECK(blocked == 0 ? me.position.x < -2.5f : me.position.x > 2.5f);
		}
	}
}

namespace {

// A jeep (a 2 m box) at 0/1/3 with a restricted exit 3 m to its left, the
// local player spawned beside it; `use` presses c_PIUse for a tick.
struct ExitRange : Range {
	world::ObjectTemplate* jeep = nullptr;
	uint32_t id = 0;
	ExitRange()
	{
		collisionTemplates.add("jeep_mesh", boxMesh(1));
		collisionTemplates.add("plate_mesh", boxMesh(1));
		templates.registerType(20, "PlayerControlObject");
		templates.registerType(21, "SimpleObject");
		templates.registerType(23, "Engine");
		templates.create("Engine", "jeep_engine")->settings()["engineType"] = "c_ETCar";
		jeep = templates.create("PlayerControlObject", "jeep");
		addEntry(*jeep);
		makeMobile(*jeep, "jeep_mesh");
		jeep->children().push_back({"jeep_engine", {}, {}});
		jeep->settings()["soldierExitLocation"] = "-3/0/0";
		jeep->settings()["hasRestrictedExit"] = "1";
	}
	void use()
	{
		game::SoldierInput press;
		press.use = true;
		world->setPlayerInput(press);
		world->tick(1 / 30.0f);
		world->setPlayerInput({});
		world->tick(1 / 30.0f);
	}
	game::GameWorld::PlayerInfo me()
	{
		game::GameWorld::PlayerInfo info;
		world->playerInfo(world->localPlayer(), info);
		return info;
	}
};

} // namespace

// The restricted exit's place must hold a standing soldier (interface
// 0xc4d7 slot 0x14 -> 0x00585d00 -> physics::soldierFits): a slab 0.5 m
// over the left place leaves the way to it clear but no room to stand, so
// the soldier leaves by the mirrored place.
TEST(GameWorld_RestrictedExitNeedsRoomToStand)
{
	for (int slab = 0; slab < 2; ++slab) {
		ExitRange range;
		world::ObjectTemplate* plate = range.templates.create("SimpleObject", "plate");
		plate->settings()["collisionMesh"] = "plate_mesh";
		if (slab) {
			range.objects.create(plate, {-3, 3.0f, 3}); // its bottom at 2 m, the place at 1.5
		}
		range.id = range.objects.create(range.jeep, {0, 1, 3})->id();
		range.world->startRound();
		CHECK(range.world->spawnPlayer(2) != nullptr);
		range.world->tick(1 / 30.0f);
		range.use();
		CHECK(range.me().vehicle == range.id);
		range.use();
		const auto me = range.me();
		std::fprintf(stderr, "  slab %d: %s at x %.2f\n", slab, me.vehicle ? "still in" : "out", me.position.x);
		CHECK(me.vehicle == 0);
		CHECK(slab ? me.position.x > 2.5f : me.position.x < -2.5f);
	}
}

// dontClearTeamOnExit (template +0x34f, 0x005c95b0): the empty vehicle
// keeps the team of the soldier who left; without it, it goes back to its
// own (the default team, here neutral).
TEST(GameWorld_DontClearTeamOnExit)
{
	for (int keep = 0; keep < 2; ++keep) {
		ExitRange range;
		range.jeep->settings()["hasRestrictedExit"] = "0";
		range.jeep->settings()["dontClearTeamOnExit"] = keep ? "1" : "0";
		range.id = range.objects.create(range.jeep, {0, 1, 3})->id();
		CHECK(range.world->spawnPlayer(2) != nullptr);
		range.world->tick(1 / 30.0f);
		range.use();
		CHECK(range.me().vehicle == range.id && range.objects.find(range.id)->team() == 2);
		range.use();
		range.world->tick(1 / 30.0f);
		CHECK(range.me().vehicle == 0);
		CHECK(range.objects.find(range.id)->team() == (keep ? 2 : 0));
	}
}

// The help manager's reach tests (0x00646cb0 cases 0x43 and 0x47): a
// vehicle whose entry reaches the soldier on foot (not once he sits in it).
TEST(GameWorld_VehicleInReachForTheHelp)
{
	ExitRange range;
	range.id = range.objects.create(range.jeep, {0, 1, 3})->id();
	CHECK(range.world->spawnPlayer(2) != nullptr);
	range.world->tick(1 / 30.0f);
	const int me = range.world->localPlayer();
	CHECK(range.world->vehicleInReach(me));
	CHECK(!range.world->ladderInReach(me));
	range.use();
	CHECK(range.me().vehicle == range.id);
	CHECK(!range.world->vehicleInReach(me));
}

// The wreck (0x00652380): timeToStayAsWreck (20 by default) drains its
// armour to -wreckHitPoints; three times as fast with the AI running in a
// single-player or co-op mode (AIDLL's slot 0x20 false: the level load's
// init, 0x004af290, gives it !(sp1 / gpm_sp / gpm_coop)), so a 3 s wreck
// goes after 1 s there. With bots in conquest or Titan mode, or without the
// AI, it takes the full 3 s.
TEST(GameWorld_WreckDrainsFasterWithBots)
{
	struct Leg {
		const char* mode;
		bool ai;
		bool fast;
	};
	for (const Leg leg : {Leg {"gpm_sp", false, false}, Leg {"gpm_sp", true, true}, Leg {"sp1", true, true},
			 Leg {"gpm_coop", true, true}, Leg {"gpm_cq", true, false}, Leg {"gpm_ti", true, false}}) {
		ExitRange range;
		range.jeep->settings()["armor.maxHitPoints"] = "100";
		range.jeep->settings()["armor.wreckHitPoints"] = "50";
		range.jeep->settings()["armor.timeToStayAsWreck"] = "3";
		range.world->setGameMode(leg.mode);
		range.world->setAiRunning(leg.ai);
		CHECK(range.world->wreckDrainsFast() == leg.fast);
		const int ai = leg.ai;
		range.id = range.objects.create(range.jeep, {0, 1, 40})->id();
		range.world->tick(1 / 30.0f);
		range.world->applyDamage(range.id, 1000, -1);
		int ticks = 0;
		while (range.objects.find(range.id) && ticks < 200) {
			range.world->tick(1 / 30.0f);
			++ticks;
		}
		std::fprintf(stderr, "  %s, ai %d: the wreck went after %d ticks\n", leg.mode, ai, ticks);
		CHECK(leg.fast ? (ticks >= 29 && ticks <= 32) : (ticks >= 89 && ticks <= 92));
	}
}

// The wreck's own blast (0x00654120): drained to -wreckHitPoints, a wreck
// with armor.wreckExplosionDamage goes off with its wreckExplosion radius
// and material, hurting a soldier near it.
TEST(GameWorld_WreckExplodes)
{
	for (const bool blast : {false, true}) {
		ExitRange range;
		range.jeep->settings()["armor.maxHitPoints"] = "100";
		range.jeep->settings()["armor.wreckHitPoints"] = "50";
		range.jeep->settings()["armor.timeToStayAsWreck"] = "1";
		if (blast) {
			range.jeep->settings()["armor.wreckExplosionDamage"] = "60";
			range.jeep->settings()["armor.wreckExplosionRadius"] = "8";
			range.jeep->settings()["armor.wreckExplosionMaterial"] = "69";
		}
		range.id = range.objects.create(range.jeep, {0, 1, 40})->id();
		range.world->tick(1 / 30.0f);
		const int bot = range.world->addPlayer("Bot", 2, true);
		CHECK(range.world->spawnSoldier(bot));
		game::GameWorld::PlayerInfo info;
		range.world->playerInfo(bot, info);
		range.world->setSoldierPosition(info.soldier, {3, 0, 40});
		range.world->applyDamage(range.id, 1000, -1);
		for (int i = 0; i < 60 && range.objects.find(range.id); ++i) {
			range.world->tick(1 / 30.0f);
		}
		CHECK(!range.objects.find(range.id));
		const float hp = range.world->hitPoints(info.soldier);
		std::fprintf(stderr, "  wreck blast %d: the soldier at 3 m has %.1f\n", blast ? 1 : 0, hp);
		CHECK(blast ? hp < 100 : hp == 100);
	}
}

// A spectacular death: destroyOnSpectacularDeath (+0x165) removes the
// vehicle at its armour's next update with the level's effects, no wreck;
// hideChildrenOnSpectacularDeath (+0x164) keeps the wreck but hides every
// mesh part after the first (0x00651c60: zero matrices).
TEST(GameWorld_SpectacularDeathDestroysOrHides)
{
	for (int mode = 0; mode < 2; ++mode) {
		ExitRange range;
		range.templates.registerType(24, "GenericProjectile");
		range.jeep->settings()["armor.maxHitPoints"] = "100";
		range.jeep->settings()["armor.timeToStayAsWreck"] = "10";
		range.jeep->settings()[mode ? "armor.hideChildrenOnSpectacularDeath" : "armor.destroyOnSpectacularDeath"] = "1";
		world::ObjectTemplate* blast = range.templates.create("GenericProjectile", "shell");
		blast->components().push_back("DefaultDetonationComp");
		blast->settings()["detonation.explosionDamage"] = "500";
		blast->settings()["detonation.explosionRadius"] = "10";
		blast->settings()["detonation.explosionMaterial"] = "0";
		world::ObjectTemplate* filler = range.templates.create("SimpleObject", "filler");
		for (int i = 0; i < 20; ++i) {
			const uint32_t next = range.objects.create(filler, {500, 0, 500})->id() + 1;
			if (game::GameWorld::spectacularHit(next, 100, -100, 100)) {
				break;
			}
		}
		range.id = range.objects.create(range.jeep, {0, 1, 40})->id();
		range.world->tick(1 / 30.0f);
		const int me = range.world->addPlayer("Me", 2, false);
		std::vector<anim::Matrix> parts(3, anim::Matrix {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1});
		CHECK(!range.world->partTransforms(range.id, parts));
		if (mode == 0) { // a spectacular hit before the killing one: GameWorld_SpectacularDeathSendsNoBlast
			range.world->applyDamage(range.id, 30, me);
		}
		CHECK(range.world->detonate("shell", {0, 1, 41}, me));
		range.world->tick(1 / 30.0f);
		range.world->tick(1 / 30.0f);
		if (mode == 0) {
			CHECK(!range.objects.find(range.id)); // gone at once
		} else {
			CHECK(range.objects.find(range.id) != nullptr); // a wreck
			CHECK(range.world->partTransforms(range.id, parts));
			CHECK(parts[0][0] == 1 && parts[1] == anim::Matrix {} && parts[2] == anim::Matrix {});
		}
	}
}

// What a death with destroyOnSpectacularDeath goes by, as 1.51's own code does
// run on stand-in objects (0x00656320, 0x00654120, 0x00654d80): the flag of the
// hit before the killing one, if no update of the armour came between. Then the
// object goes with neither blast nor wreck (0x006541b2); else it leaves both.
TEST(GameWorld_SpectacularDeathSendsNoBlast)
{
	struct Step {
		float amount; // kUpdate: a tick, no hit
		bool giver = true;
	};
	constexpr float kUpdate = -1;
	const struct {
		const char* what;
		std::vector<Step> steps;
		bool gone;
		bool setting = true, able = true;
	} cases[] = {
		{"one hit kills", {{500}}, false},
		{"the second kills", {{30}, {500}}, true},
		{"an update between them", {{30}, {kUpdate}, {500}}, false},
		{"without the setting", {{30}, {500}}, false, false},
		{"an object that can't", {{30}, {500}}, false, true, false},
		{"the first is no one's", {{30, false}, {500}}, false},
		{"the second is no one's", {{30}, {500, false}}, true},
		{"then one that isn't", {{62}, {18}, {500}}, false},
		{"first a hit of nothing", {{0}, {500}}, false},
		{"then a hit of nothing", {{30}, {0}, {500}}, true},
	};
	for (const auto& c : cases) {
		ExitRange range;
		range.jeep->settings()["armor.maxHitPoints"] = "100";
		range.jeep->settings()["armor.timeToStayAsWreck"] = "10";
		range.jeep->settings()["armor.explosionDamage"] = "40";
		range.jeep->settings()["armor.explosionRadius"] = "12";
		range.jeep->settings()["armor.explosionMaterial"] = "69";
		if (c.setting) range.jeep->settings()["armor.destroyOnSpectacularDeath"] = "1";
		world::ObjectTemplate* filler = range.templates.create("SimpleObject", "filler");
		uint32_t next = range.objects.create(filler, {500, 0, 500})->id() + 1;
		for (int i = 0; i < 40 && game::GameWorld::spectacularHit(next, 100, 0, 100) != c.able; ++i) {
			next = range.objects.create(filler, {500, 0, 500})->id() + 1;
		}
		range.id = range.objects.create(range.jeep, {0, 1, 40})->id();
		CHECK(game::GameWorld::spectacularHit(range.id, 100, 0, 100) == c.able);
		range.world->tick(1 / 30.0f);
		const int me = range.world->addPlayer("Me", 2, false);
		const int bot = range.world->addPlayer("Bot", 1, true);
		CHECK(range.world->spawnSoldier(bot));
		game::GameWorld::PlayerInfo info;
		range.world->playerInfo(bot, info);
		range.world->setSoldierPosition(info.soldier, {3, 0, 40});
		for (const Step& step : c.steps) {
			if (step.amount == kUpdate) {
				range.world->tick(1 / 30.0f);
			} else {
				range.world->applyDamage(range.id, step.amount, step.giver ? me : -1);
			}
		}
		range.world->tick(1 / 30.0f);
		range.world->tick(1 / 30.0f);
		const bool gone = !range.objects.find(range.id);
		const float left = range.world->hitPoints(info.soldier);
		std::fprintf(stderr, "  %s: %s, the soldier at 3 m has %.1f\n", c.what, gone ? "gone" : "a wreck", left);
		CHECK(gone == c.gone);
		CHECK(c.gone ? left == 100 : left < 100);
	}
}

// A placed object's SupplyObject child (helipad_m_SupplyObject: workOn-
// Vehicles, teamFromClosestCP) works as a supply object of its own at the
// child's place; each 0.2 s update (0x005d1710 -> 0x005d0f20) it takes the
// team of the nearest control point.
TEST(GameWorld_StaticSupplyTakesTheClosestPointsTeam)
{
	Range range;
	range.templates.registerType(20, "Bundle");
	range.templates.registerType(21, "SupplyObject");
	world::ObjectTemplate* pad = range.templates.create("Bundle", "helipad_m");
	world::ObjectTemplate* supply = range.templates.create("SupplyObject", "helipad_m_SupplyObject");
	supply->settings()["radius"] = "5";
	supply->settings()["workOnSoldiers"] = "0";
	supply->settings()["workOnVehicles"] = "1";
	supply->settings()["healSpeed"] = "8";
	supply->settings()["teamFromClosestCP"] = "1";
	pad->children().push_back({"helipad_m_SupplyObject", {0, 1, 2}, {}});
	range.objects.create(pad, {80, 0, 0}); // nearer cp_pac (team 1) at 100/0/0
	range.world->tick(1 / 30.0f);
	const world::Object* made = nullptr;
	for (const auto& object : range.objects.objects()) {
		if (object->objectTemplate() && object->objectTemplate()->name() == "helipad_m_SupplyObject") {
			CHECK(made == nullptr); // one, not one per tick
			made = object.get();
		}
	}
	CHECK(made != nullptr);
	// A permanent resupply pad is not a commander-dropped crate on the map.
	CHECK(range.world->supplyCrates().empty());
	for (int i = 0; i < 10; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(made && std::fabs(made->position().z - 2) < 1e-4f && std::fabs(made->position().y - 1) < 1e-4f);
	CHECK(made && made->team() == 1);
}

// A seated engineer's kit ability (0x00599f30; hasRepairingAbility,
// abilityInVehicleRadius 8, abilityInVehicleStrength 0.075 a tick) mends
// a car beside him only with an unlock's increasedRepairAbility above 0
// (the second sphere takes the vehicles; the first only riders' soldiers)
// and only from a seat with autoUseAbility (case 3: without it,
// nothing); a kit without an Ability component does nothing. The dose is
// one a tick, 2.25 per cent a second (0x004bc410's first call only
// checks: 52.25, not the two doses' 54.5). The car he sits in is never
// mended: 0x004bc410 calls 0x004cc380 with param_9 0, which refuses the
// giver's own root.
TEST(GameWorld_KitAbilityInAVehicle)
{
	for (int repairs = 0; repairs < 4; ++repairs) {
		Range range;
		range.collisionTemplates.add("jeep_mesh", boxMesh(1));
		range.templates.registerType(6, "Kit");
		range.templates.registerType(20, "PlayerControlObject");
		range.templates.registerType(23, "Engine");
		range.templates.registerType(24, "ItemContainer");
		range.templates.create("Engine", "jeep_engine")->settings()["engineType"] = "c_ETCar";
		world::ObjectTemplate* jeep = range.templates.create("PlayerControlObject", "jeep");
		range.addEntry(*jeep);
		makeMobile(*jeep, "jeep_mesh");
		jeep->children().push_back({"jeep_engine", {}, {}});
		jeep->settings()["armor.maxHitPoints"] = "100";
		if (repairs < 3) {
			jeep->settings()["autoUseAbility"] = "1";
		}
		range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
		// Named as team 2's default kit, the local player's.
		world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
		kit->children().push_back({"eu_ar_rifle", {}, {}});
		kit->settings()["abilityInVehicleRadius"] = "8";
		kit->settings()["abilityInVehicleStrength"] = "0.075";
		if (repairs) {
			kit->settings()["ability.hasRepairingAbility"] = "1";
		}
		// The unlock (an owned ItemContainer's Ability, 0x005706b0).
		range.templates.create("ItemContainer", "repair_unlock")->settings()["ability.increasedRepairAbility"] = "1.25";
		kit->children().push_back({"repair_unlock", {}, {}});
		const uint32_t car = range.objects.create(jeep, {0, 1, 3})->id();
		const uint32_t otherCar = range.objects.create(jeep, {5, 1, 3})->id();
		range.world->startRound();
		// The local player (a human) owns every unlock; without it is a bot's
		// case (a bot owns only what it is given).
		const bool unlocked = repairs >= 2;
		int me = -1;
		if (unlocked) {
			CHECK(range.world->spawnPlayer(2) != nullptr);
			me = range.world->localPlayer();
		} else {
			me = range.world->addPlayer("Engineer", 2, true);
			range.world->setKit(me, "EU_Assault", "us_light_soldier");
			CHECK(range.world->spawnSoldier(me));
		}
		const auto press = [&](const game::SoldierInput& input) {
			if (unlocked) {
				range.world->setPlayerInput(input);
			} else {
				range.world->setInput(me, input);
			}
		};
		game::GameWorld::PlayerInfo info;
		CHECK(range.world->playerInfo(me, info));
		range.world->setSoldierPosition(info.soldier, {0, 0, 0});
		range.world->tick(1 / 30.0f);
		game::SoldierInput use;
		use.use = true;
		press(use);
		range.world->tick(1 / 30.0f);
		press({});
		CHECK(range.world->playerInfo(me, info) && info.vehicle == car);
		range.world->setHitPoints(car, 50);
		range.world->setHitPoints(otherCar, 50);
		for (int i = 0; i < 30; ++i) {
			range.world->tick(1 / 30.0f);
		}
		const float now = range.world->hitPoints(car);
		const float other = range.world->hitPoints(otherCar);
		std::fprintf(stderr, "  %s: occupied %.2f, nearby %.2f after a second\n",
			repairs == 3 ? "unlocked, no autoUseAbility" : repairs == 2 ? "repairing, unlocked" : repairs ? "repairing" : "no ability", now, other);
		CHECK(now == 50);
		CHECK(repairs == 2 ? std::fabs(other - 52.25f) < 0.1f : other == 50);
	}
}

// A seated medic's kit ability (0x00599f30): retail checks in the first
// pass and treats once in the second. Without increasedRepairAbility only
// the passenger of the giver's vehicle is healed, 0.35 a tick (10.5 per
// cent a second, not the two doses' 21); with it the passenger, another
// car's rider and a nearby soldier on foot share that one dose, 3.5 each
// (not 10.5 + 3.5).
TEST(GameWorld_KitAbilityInAVehicleTreatsItsPassengers)
{
	for (const bool unlocked : {false, true}) {
		Range range;
		range.collisionTemplates.add("jeep_mesh", boxMesh(1));
		range.templates.registerType(6, "Kit");
		range.templates.registerType(20, "PlayerControlObject");
		range.templates.registerType(23, "Engine");
		range.templates.registerType(24, "ItemContainer");
		range.templates.create("Engine", "jeep_engine")->settings()["engineType"] = "c_ETCar";
		world::ObjectTemplate* jeep = range.templates.create("PlayerControlObject", "jeep");
		range.addEntry(*jeep);
		makeMobile(*jeep, "jeep_mesh");
		jeep->settings()["armor.maxHitPoints"] = "100";
		jeep->settings()["seatInformation"] = "jeep 0/0.5/0.5 0/0/0";
		jeep->settings()["autoUseAbility"] = "1";
		jeep->children().push_back({"jeep_engine", {}, {}});
		jeep->children().push_back({"jeep_back", {0, 0, -0.5f}, {}});
		range.templates.create("PlayerControlObject", "jeep_back")->settings()["seatInformation"] = "jeep_back 0/0.5/0 0/0/0";
		range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
		world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
		kit->children().push_back({"eu_ar_rifle", {}, {}});
		kit->children().push_back({"medic_unlock", {}, {}});
		kit->settings()["abilityInVehicleRadius"] = "7";
		kit->settings()["abilityInVehicleStrength"] = "0.35";
		kit->settings()["ability.hasHealingAbility"] = "1";
		range.templates.create("ItemContainer", "medic_unlock")->settings()["ability.increasedRepairAbility"] = "1.5";
		const uint32_t mine = range.objects.create(jeep, {0, 1, 3})->id();
		const uint32_t other = range.objects.create(jeep, {4, 1, 3})->id();
		range.world->startRound();
		// The local player (a human) owns every unlock; the medic without it
		// is a bot (owning only what it is given).
		int me = -1;
		if (unlocked) {
			CHECK(range.world->spawnPlayer(2) != nullptr);
			me = range.world->localPlayer();
		} else {
			me = range.world->addPlayer("Medic", 2, true);
			range.world->setKit(me, "EU_Assault", "us_light_soldier");
			CHECK(range.world->spawnSoldier(me));
		}
		const int passenger = range.world->addPlayer("Passenger", 2, true);
		const int rider = range.world->addPlayer("Rider", 2, true);
		const int walker = range.world->addPlayer("Walker", 2, true);
		game::GameWorld::PlayerInfo info;
		const auto seat = [&](int player, uint32_t car) {
			range.world->playerInfo(player, info);
			const world::Vec3& at = range.objects.find(car)->position();
			range.world->setSoldierPosition(info.soldier, {at.x, 0, at.z - 3});
			range.world->tick(1 / 30.0f);
			game::SoldierInput use;
			use.use = true;
			const bool local = player == me && unlocked;
			if (local) {
				range.world->setPlayerInput(use);
			} else {
				range.world->setInput(player, use);
			}
			range.world->tick(1 / 30.0f);
			if (local) {
				range.world->setPlayerInput({});
			} else {
				range.world->setInput(player, {});
			}
			range.world->tick(1 / 30.0f);
			return range.world->playerInfo(player, info) && info.vehicle == car;
		};
		for (const int bot : {passenger, rider, walker}) {
			CHECK(range.world->spawnSoldier(bot));
		}
		CHECK(seat(me, mine));
		CHECK(seat(passenger, mine));
		CHECK(seat(rider, other));
		range.world->playerInfo(walker, info);
		range.world->setSoldierPosition(info.soldier, {2, 0, 6});
		range.world->tick(1 / 30.0f);
		const auto soldierOf = [&](int player) {
			range.world->playerInfo(player, info);
			return info.soldier;
		};
		for (const int p : {passenger, rider, walker}) {
			range.world->setHitPoints(soldierOf(p), 50);
		}
		for (int i = 0; i < 30; ++i) {
			range.world->tick(1 / 30.0f);
		}
		const float healed = range.world->hitPoints(soldierOf(passenger));
		const float otherCar = range.world->hitPoints(soldierOf(rider));
		const float onFoot = range.world->hitPoints(soldierOf(walker));
		std::fprintf(stderr, "  %s: passenger %.2f, the other car's %.2f, on foot %.2f\n",
			unlocked ? "unlocked" : "no unlock", healed, otherCar, onFoot);
		CHECK(std::fabs(healed - (unlocked ? 53.5f : 60.5f)) < 0.2f);
		CHECK(unlocked ? std::fabs(otherCar - 53.5f) < 0.2f : otherCar == 50);
		CHECK(unlocked ? std::fabs(onFoot - 53.5f) < 0.2f : onFoot == 50);
	}
}

// A seated supporter's kit ability (0x00599f30, slot 0x10c 0x004bd5f0)
// rearms his passenger by one dose a tick, abilityInVehicleStrength 2 per
// cent of a magazine, whole: 60 per cent in a second, a magazine in 50
// ticks.
TEST(GameWorld_KitAbilityInAVehicleResuppliesAmmoOnce)
{
	Range range;
	range.collisionTemplates.add("jeep_mesh", boxMesh(1));
	range.templates.registerType(6, "Kit");
	range.templates.registerType(20, "PlayerControlObject");
	range.templates.registerType(23, "Engine");
	range.templates.create("Engine", "jeep_engine")->settings()["engineType"] = "c_ETCar";
	world::ObjectTemplate* jeep = range.templates.create("PlayerControlObject", "jeep");
	range.addEntry(*jeep);
	makeMobile(*jeep, "jeep_mesh");
	jeep->settings()["seatInformation"] = "jeep 0/0.5/0.5 0/0/0";
	jeep->settings()["autoUseAbility"] = "1";
	jeep->children().push_back({"jeep_engine", {}, {}});
	jeep->children().push_back({"jeep_back", {0, 0, -0.5f}, {}});
	range.templates.create("PlayerControlObject", "jeep_back")->settings()["seatInformation"] = "jeep_back 0/0.5/0 0/0/0";
	world::ObjectTemplate* rifle = range.templates.find("eu_ar_rifle");
	rifle->settings()["itemIndex"] = "3";
	rifle->settings()["ammo.magSize"] = "1";
	rifle->settings()["ammo.nrOfMags"] = "10";
	rifle->settings()["ammo.reloadTime"] = "0.1";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->settings()["abilityInVehicleRadius"] = "7";
	kit->settings()["abilityInVehicleStrength"] = "0.2"; // of the ten magazines: 2 per cent of one
	kit->settings()["ability.hasAmmoAbility"] = "1";
	const uint32_t car = range.objects.create(jeep, {0, 1, 3})->id();
	range.world->startRound();
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const int me = range.world->localPlayer();
	const int passenger = range.world->addPlayer("Passenger", 2, true);
	CHECK(range.world->spawnSoldier(passenger));

	game::SoldierInput fire;
	fire.fire = true;
	range.world->setInput(passenger, fire);
	range.world->tick(1 / 30.0f);
	range.world->setInput(passenger, {});
	game::SoldierInput reload;
	reload.reload = true;
	range.world->setInput(passenger, reload);
	range.world->tick(1 / 30.0f);
	range.world->setInput(passenger, {});
	for (int i = 0; i < 15; ++i) {
		range.world->tick(1 / 30.0f);
	}
	const auto reserve = [&] {
		for (const game::GameWorld::WeaponAmmo& ammo : range.world->weaponAmmo(passenger)) {
			if (ammo.weapon == "eu_ar_rifle") {
				return ammo.magsLeft;
			}
		}
		return -1;
	};
	CHECK(reserve() == 8);

	game::GameWorld::PlayerInfo info;
	const auto takeSeat = [&](int id) {
		CHECK(range.world->playerInfo(id, info));
		const world::Vec3& at = range.objects.find(car)->position();
		range.world->setSoldierPosition(info.soldier, {at.x, 0, at.z - 3});
		range.world->tick(1 / 30.0f);
		game::SoldierInput use;
		use.use = true;
		if (id == me) {
			range.world->setPlayerInput(use);
		} else {
			range.world->setInput(id, use);
		}
		range.world->tick(1 / 30.0f);
		if (id == me) {
			range.world->setPlayerInput({});
		} else {
			range.world->setInput(id, {});
		}
		range.world->tick(1 / 30.0f);
		CHECK(range.world->playerInfo(id, info) && info.vehicle == car);
	};
	takeSeat(me);
	takeSeat(passenger);
	for (int i = 0; i < 30; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(reserve() == 8); // one 60% pass must not replenish a whole magazine
	// 2 per cent of a magazine a tick, one dose (0x004bd5f0's first call only checks):
	// the magazine is whole after 50 ticks, not 25.
	for (int i = 0; i < 25; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(reserve() == 9);
}

TEST(GameWorld_KitAbilityInAVehicleRearmsOtherSeats)
{
	for (int mode = 0; mode < 11; ++mode) {
		Range range;
		range.collisionTemplates.add("jeep_mesh", boxMesh(1));
		range.templates.registerType(6, "Kit");
		range.templates.registerType(20, "PlayerControlObject");
		range.templates.registerType(23, "Engine");
		range.templates.registerType(24, "ItemContainer");
		range.templates.create("Engine", "jeep_engine")->settings()["engineType"] = "c_ETCar";
		world::ObjectTemplate* jeep = range.templates.create("PlayerControlObject", "jeep");
		range.addEntry(*jeep);
		makeMobile(*jeep, "jeep_mesh");
		jeep->settings()["armor.maxHitPoints"] = "100";
		jeep->settings()["seatInformation"] = "jeep 0/0.5/0 0/0/0";
		jeep->settings()["autoUseAbility"] = mode == 6 ? "0" : "1";
		jeep->settings()["abilityInVehicleStrengthModifier"] = "0.5";
		jeep->children().push_back({"jeep_engine", {}, {}});
		jeep->children().push_back({"seat_cannon", {0, 2, 0}, {}});
		jeep->children().push_back({"seat_rockets", {0, 2, 0}, {}});
		jeep->children().push_back({"seat_unlimited", {0, 2, 0}, {}});
		jeep->children().push_back({"jeep_back", {0, 0, -0.5f}, {}});
		world::ObjectTemplate* back = range.templates.create("PlayerControlObject", "jeep_back");
		back->settings()["seatInformation"] = "jeep_back 0/0.5/0 0/0/0";
		back->children().push_back({"seat_cannon", {0, 2, 0}, {}});
		if (mode == 8) {
			for (int i = 2; i < 16; ++i) {
				const std::string name = "jeep_seat_" + std::to_string(i);
				range.templates.create("PlayerControlObject", name)->settings()["seatInformation"] = name + " 0/0.5/0 0/0/0";
				jeep->children().push_back({name, {}, {}});
			}
		}
		for (const char* name : {"seat_cannon", "seat_rockets", "seat_unlimited"}) {
			world::ObjectTemplate* weapon = range.templates.create("GenericFireArm", name);
			weapon->settings()["projectileTemplate"] = "bullet";
			weapon->settings()["fire.roundsPerMinute"] = "1800";
			weapon->settings()["ammo.magSize"] = "100";
			weapon->settings()["ammo.nrOfMags"] = "1";
		}
		if (mode >= 9) {
			// Magazines without end: the level leaves the cannon out
			// (0x005c8060), so alone it has no one rearm it (9); while the
			// rockets are short it takes its part of the dose (10).
			range.templates.find("seat_cannon")->settings()["ammo.nrOfMags"] = "-1";
		}
		range.templates.find("seat_rockets")->settings()["fire.fireInput"] = "PIAltFire";
		range.templates.find("seat_rockets")->settings()["ammo.magSize"] = "1";
		range.templates.find("seat_rockets")->settings()["ammo.nrOfMags"] = "10";
		range.templates.find("seat_rockets")->settings()["ammo.reloadTime"] = "0.1";
		range.templates.find("seat_unlimited")->settings()["fire.fireInput"] = "PIFlareFire";
		range.templates.find("seat_unlimited")->settings()["ammo.magSize"] = "-1";
		range.templates.find("seat_unlimited")->settings()["ammo.nrOfMags"] = "-1";
		range.templates.find("bullet")->settings()["damage"] = "0";
		world::ObjectTemplate* rifle = range.templates.find("eu_ar_rifle");
		rifle->settings()["itemIndex"] = "3";
		rifle->settings()["ammo.magSize"] = "1";
		rifle->settings()["ammo.nrOfMags"] = "2"; // a driver's own dose: 0.6 of a magazine in the second below
		rifle->settings()["ammo.reloadTime"] = "0.1";
		world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
		kit->children().push_back({"eu_ar_rifle", {}, {}});
		kit->children().push_back({"support_unlock", {}, {}});
		kit->settings()["abilityInVehicleRadius"] = "7";
		kit->settings()["abilityInVehicleStrength"] = "2";
		range.templates.create("ItemContainer", "support_unlock")->settings()["ability.increasedRepairAbility"] = "1.15";
		const uint32_t mine = range.objects.create(jeep, {0, 1, 3})->id();
		const uint32_t other = range.objects.create(jeep, {mode == 4 ? 30.0f : 6.0f, 1, 3})->id();
		range.world->startRound();
		// The giver owns the unlock as the local player (a human owns every
		// one); mode 5's giver, without it, is a bot.
		const bool human = mode != 5;
		int giver = -1;
		if (human) {
			CHECK(range.world->spawnPlayer(2));
			giver = range.world->localPlayer();
		} else {
			giver = range.world->addPlayer("Giver", 2, true);
			range.world->setKit(giver, "EU_Assault", "us_light_soldier");
			CHECK(range.world->spawnSoldier(giver));
		}
		const int driver = range.world->addPlayer("Driver", 2, true);
		const int gunner = range.world->addPlayer("Gunner", 2, true);
		CHECK(range.world->spawnSoldier(driver));
		CHECK(range.world->spawnSoldier(gunner));
		const auto input = [&](int player, const game::SoldierInput& value, int ticks = 1) {
			const bool local = player == giver && human;
			if (local) range.world->setPlayerInput(value);
			else range.world->setInput(player, value);
			for (int i = 0; i < ticks; ++i) range.world->tick(1 / 30.0f);
			if (local) range.world->setPlayerInput({});
			else range.world->setInput(player, {});
			range.world->tick(1 / 30.0f);
		};
		const auto board = [&](int player, uint32_t car, int seat) {
			game::GameWorld::PlayerInfo info;
			CHECK(range.world->playerInfo(player, info));
			const world::Vec3 at = range.objects.find(car)->position();
			CHECK(range.world->setSoldierPosition(info.soldier, {at.x, 0, at.z - 3}));
			range.world->tick(1 / 30.0f);
			game::SoldierInput use;
			use.use = true;
			input(player, use);
			CHECK(range.world->playerInfo(player, info) && info.vehicle == car);
			if (info.seat != seat) {
				game::SoldierInput change;
				change.switchSeat = seat + 1;
				input(player, change);
			}
			CHECK(range.world->playerInfo(player, info) && info.vehicle == car && info.seat == seat);
		};
		const auto leave = [&](int player) {
			game::SoldierInput use;
			use.use = true;
			input(player, use);
			game::GameWorld::PlayerInfo info;
			CHECK(range.world->playerInfo(player, info) && info.vehicle == 0);
			CHECK(range.world->setSoldierPosition(info.soldier, {100, 0, 100}));
		};
		game::SoldierInput fire, reload;
		fire.fire = true;
		reload.reload = true;
		input(driver, fire);
		input(driver, reload, 10);
		const auto rifleReserve = [&] {
			for (const auto& ammo : range.world->weaponAmmo(driver)) {
				if (ammo.weapon == "eu_ar_rifle") return ammo.magsLeft;
			}
			return -1;
		};
		CHECK(rifleReserve() == 0);
		board(giver, mine, 0);
		input(giver, fire, 80);
		CHECK(range.world->gun(mine, 0) && range.world->gun(mine, 0)->roundsInMag() == 20);
		leave(giver);
		board(driver, other, 0);
		if (mode != 7) {
			// The rocket's spare first: the reload input also refills the single-magazine cannon.
			game::SoldierInput alternate;
			alternate.altFire = true;
			if (mode != 9) {
				input(driver, alternate);
				input(driver, reload, 10);
			}
			input(driver, fire, 80);
		}
		board(gunner, other, 1);
		input(gunner, fire, 80);
		CHECK(range.world->gun(other, 1) && range.world->gun(other, 1)->roundsInMag() == 20);
		if (mode == 1 || mode == 2 || mode == 3 || mode == 8) {
			leave(gunner);
			leave(driver);
		}
		if (mode == 2) range.objects.find(other)->setTeam(0);
		if (mode == 3) range.objects.find(other)->setTeam(1);
		CHECK(rifleReserve() == 0);
		board(giver, mine, 0);
		kit->settings()["ability.hasAmmoAbility"] = "1";
		const bool rearmed = mode <= 2 || mode == 8;
		const auto seats = range.world->vehicleSeats(other);
		CHECK(seats.size() == (mode == 8 ? 16u : 2u));
		CHECK(range.world->gun(other, 0) && range.world->gun(other, 0)->roundsInMag() == (mode == 7 ? 100 : 20));
		for (int i = 0; i < 30; ++i) range.world->tick(1 / 30.0f);
		const int rootRounds = range.world->gun(other, 0)->roundsInMag();
		const int childRounds = range.world->gun(other, 1)->roundsInMag();
		// Whole strength 2 x seat modifier 0.5: 1% of the 100-round magazine a tick, 30 in a second.
		if (mode == 10) {
			CHECK(rootRounds > 20 && rootRounds < 50 && childRounds == rootRounds);
		} else {
			CHECK(rootRounds == (mode == 7 ? 100 : rearmed ? 50 : 20));
			CHECK(childRounds == (rearmed ? 50 : 20));
		}
		CHECK(range.world->gun(mine, 0)->roundsInMag() == 20);
		CHECK(rifleReserve() == 0); // no extra kit dose through the vehicle
		if (mode != 7 && mode != 9) {
			const game::FireArm* rockets = range.world->seatFireArm(other, 0, 1);
			CHECK(rockets && rockets->magsLeft() == (rearmed || mode == 10 ? 9 : 8));
		}
		const game::FireArm* unlimited = range.world->seatFireArm(other, 0, 2);
		CHECK(unlimited && unlimited->roundsInMag() == -1 && unlimited->magsLeft() == -1);
		CHECK(range.count("PlayerGiveAmmoPoint") == 0);
	}
}

// A seat gun's barrels and camera frame in the layout (0x005d6d20: the
// gun's children named by fire.addBarrelName, in order; 0x005d5fb0 /
// 0x005f1a20: fireInCameraDof's camera frame; projectileStartPosition).
TEST(GameWorld_SeatGunBarrelsAndCameraFrame)
{
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	templates.registerType(1, "PlayerControlObject");
	templates.registerType(2, "RotationalBundle");
	templates.registerType(3, "GenericFireArm");
	templates.registerType(4, "Bundle");
	templates.registerType(5, "Camera");
	world::ObjectTemplate* mech = templates.create("PlayerControlObject", "mech");
	mech->settings()["seatInformation"] = "mech 0/2/0 0/0/0";
	mech->children().push_back({"mech_camera", {0, 3, 0.5f}, {}});
	mech->children().push_back({"mech_turret", {0, 2, 0}, {}});
	templates.create("Camera", "mech_camera");
	world::ObjectTemplate* turret = templates.create("RotationalBundle", "mech_turret");
	turret->settings()["inputToYaw"] = "PIMouseLookX";
	turret->children().push_back({"mech_minigun", {0, 0, 1}, {}});
	world::ObjectTemplate* gun = templates.create("GenericFireArm", "mech_minigun");
	gun->settings()["fire.addBarrelName.list"] = "mech_barrel_L mech_barrel_R";
	gun->settings()["fire.projectileStartPosition"] = "0/0/0.5";
	gun->children().push_back({"mech_barrel_R", {1, 0, 0}, {}});
	gun->children().push_back({"mech_barrel_L", {-1, 0, 0}, {}});
	gun->children().push_back({"mech_other", {0, 5, 0}, {}});
	templates.create("Bundle", "mech_barrel_L");
	templates.create("Bundle", "mech_barrel_R");
	templates.create("Bundle", "mech_other");
	const uint32_t id = objects.create(mech, {0, 0, 0})->id();
	game::GameWorld world(templates, objects);
	auto seats = world.vehicleSeats(id);
	CHECK(seats.size() == 1);
	if (seats.size() == 1) {
		const auto& seat = seats[0];
		CHECK(seat.barrels.size() == 2 && seat.cameras.size() == 1 && !seat.fireInCameraDof && seat.hasStartPosition);
		CHECK(seat.barrels.size() == 2 && seat.barrels[0].restAt.x == 1 && seat.barrels[1].restAt.x == -1 && seat.barrels[0].restAt.z == 1);
		CHECK(!seat.cameras.empty() && std::fabs(seat.cameras[0].at.y - 3) < 1e-6f && !seat.cameras[0].ridesGun);
		CHECK(std::fabs(seat.yawPivot.y - 2) < 1e-6f);
	}
	gun->settings()["fire.fireInCameraDof"] = "1";
	game::GameWorld again(templates, objects);
	seats = again.vehicleSeats(id);
	CHECK(seats.size() == 1 && seats[0].fireInCameraDof);
}

// The death ragdoll's hit push (0x005f0f50): the hit bone's particle, the
// direction levelled by rd_hitUp 0, rd_hitForce (9000) x the round's
// hitImpactModifier (template +0x338, 1 by default) while it is fresh.
TEST(GameWorld_RagDollHitPush)
{
	using dice::hfe::game::ragDollHitBone;
	using dice::hfe::game::ragDollHitForce;
	CHECK(ragDollHitBone(3) == 2 && ragDollHitBone(8) == 7 && ragDollHitBone(0x11) == 0x10 && ragDollHitBone(0x21) == 0x20);
	CHECK(ragDollHitBone(0xc) == 0x2f && ragDollHitBone(-1) == 0x2f && ragDollHitBone(40) == 0x2f && ragDollHitBone(6) == 6);
	const dice::hfe::physics::Vec3 f = ragDollHitForce({0.6f, 0.8f, 0}, 0, 9000, 3);
	CHECK(std::fabs(f.x - 27000) < 1 && f.y == 0 && f.z == 0); // levelled, x3
	const dice::hfe::physics::Vec3 down = ragDollHitForce({0, -1, 0}, 1, 9000, 1);
	CHECK(dice::hfe::physics::lengthSquared(down) == 0); // straight down: nothing left
	CHECK(dice::hfe::physics::lengthSquared(ragDollHitForce({1, 0, 0}, 0, 0, 1)) == 0);
	dice::hfe::world::ObjectTemplateManager templates;
	templates.registerType(9, "GenericProjectile");
	dice::hfe::world::ObjectTemplate* round = templates.create("GenericProjectile", "ifv_round");
	CHECK(dice::hfe::game::ProjectileSettings::fromTemplate(*round).hitImpactModifier == 1);
	round->settings()["hitImpactModifier"] = "4";
	CHECK(dice::hfe::game::ProjectileSettings::fromTemplate(*round).hitImpactModifier == 4);
}

// target.disableGuidanceOnReload (LPTargetComp +0xb1, as_av / eu_av): the
// reload's start (0x005c0f40 -> the component's slot 0x48, 0x005e23b0)
// lets the wire-guided missile in flight go unguided, so it no longer
// turns after the aim. Without the flag the missile keeps following.
TEST(GameWorld_GuidanceLostOnReload)
{
	for (const bool disable : {false, true}) {
		Range range;
		world::ObjectTemplate* launcher = range.templates.find("eu_ar_rifle");
		launcher->settings()["projectileTemplate"] = "missile";
		launcher->settings()["velocity"] = "40";
		launcher->settings()["ammo.magSize"] = "1";
		launcher->settings()["ammo.nrOfMags"] = "4";
		launcher->settings()["ammo.reloadTime"] = "3";
		if (disable) {
			launcher->settings()["target.disableGuidanceOnReload"] = "1";
		}
		world::ObjectTemplate* missile = range.templates.create("GenericProjectile", "missile");
		missile->settings()["seek.targetType"] = "TTUnique";
		missile->settings()["seek.trackingDelay"] = "0.01";
		missile->settings()["follow.maxYaw"] = "0.45";
		missile->settings()["follow.maxPitch"] = "0.85";
		missile->settings()["gravityModifier"] = "0";
		missile->settings()["timeToLive"] = "CRD_NONE/10/0/0";
		CHECK(range.world->spawnPlayer(2) != nullptr);
		game::SoldierInput input;
		input.fire = true;
		input.aimPitch = 3;
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		input.fire = false;
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		input.reload = true; // a press: the reload starts
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		input.reload = false;
		input.turn = 30;
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		input.turn = 0;
		range.world->setPlayerInput(input);
		for (int i = 0; i < 30; ++i) {
			range.world->tick(1 / 30.0f);
		}
		CHECK(range.world->projectiles().size() == 1);
		if (!range.world->projectiles().empty()) {
			const game::Projectile& round = range.world->projectiles().front();
			const float heading = std::atan2(round.velocity.x, round.velocity.z);
			CHECK(round.wireLost == disable);
			if (disable) {
				CHECK(std::fabs(heading) < 0.01f); // flies straight on
			} else {
				CHECK(heading > 0.2f); // turned after the aim
			}
		}
	}
}

// fire.maxProjectilesInWorld (FireComp +0x74, 0x005f2bb0): the firearm
// never refuses to fire; its oldest rounds go (without going off) so that
// no more than the limit are in the world. A new kit's firearms start a
// new count.
TEST(GameWorld_MaxProjectilesInWorld)
{
	Range range;
	world::ObjectTemplate* mines = range.templates.find("eu_ar_rifle");
	mines->settings()["projectileTemplate"] = "mine";
	mines->settings()["velocity"] = "10";
	mines->settings()["fire.roundsPerMinute"] = "60";
	mines->settings()["ammo.magSize"] = "10";
	mines->settings()["fire.maxProjectilesInWorld"] = "2";
	world::ObjectTemplate* mine = range.templates.create("GenericProjectile", "mine");
	mine->settings()["gravityModifier"] = "0";
	mine->settings()["timeToLive"] = "CRD_NONE/100/0/0";
	mine->settings()["damage"] = "0";
	CHECK(range.world->spawnPlayer(2) != nullptr);
	std::vector<uint32_t> fired;
	for (int shot = 0; shot < 4; ++shot) {
		game::SoldierInput input;
		input.fire = true;
		input.aimPitch = 30;
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		input.fire = false;
		range.world->setPlayerInput(input);
		for (int i = 0; i < 40; ++i) {
			range.world->tick(1 / 30.0f);
		}
		CHECK(range.world->projectiles().size() == static_cast<size_t>(std::min(shot + 1, 2)));
		if (!range.world->projectiles().empty()) {
			fired.push_back(range.world->projectiles().back().serial);
		}
	}
	// The two newest are left.
	CHECK(fired.size() == 4);
	if (fired.size() == 4 && range.world->projectiles().size() == 2) {
		CHECK(range.world->projectiles()[0].serial == fired[2]);
		CHECK(range.world->projectiles()[1].serial == fired[3]);
	}
	// Without a limit every round stays.
	mines->settings().erase("fire.maxProjectilesInWorld");
	for (int shot = 0; shot < 2; ++shot) {
		game::SoldierInput input;
		input.fire = true;
		input.aimPitch = 30;
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		input.fire = false;
		range.world->setPlayerInput(input);
		for (int i = 0; i < 40; ++i) {
			range.world->tick(1 / 30.0f);
		}
	}
	CHECK(range.world->projectiles().size() == 4);
}

// armor.canBeRepaired 0 (template +0x14c; the Titans' cores, doors and
// fields) fails the repairability check. A seated engineer cannot repair
// his own root either; a nearby vehicle verifies eligible-target repair.
// GameWorld::repairable also refuses a wreck without
// canBeRepairedWhenWreck (+0x14d).
TEST(GameWorld_CanBeRepaired)
{
	for (int repairable = 0; repairable < 2; ++repairable) {
		Range range;
		range.collisionTemplates.add("jeep_mesh", boxMesh(1));
		range.templates.registerType(6, "Kit");
		range.templates.registerType(20, "PlayerControlObject");
		range.templates.registerType(23, "Engine");
		range.templates.registerType(24, "ItemContainer");
		range.templates.create("Engine", "jeep_engine")->settings()["engineType"] = "c_ETCar";
		world::ObjectTemplate* jeep = range.templates.create("PlayerControlObject", "jeep");
		range.addEntry(*jeep);
		makeMobile(*jeep, "jeep_mesh");
		jeep->children().push_back({"jeep_engine", {}, {}});
		jeep->settings()["armor.maxHitPoints"] = "100";
		jeep->settings()["armor.canBeRepaired"] = repairable ? "1" : "0";
		jeep->settings()["autoUseAbility"] = "1";
		range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
		world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
		kit->children().push_back({"eu_ar_rifle", {}, {}});
		kit->settings()["abilityInVehicleRadius"] = "8";
		kit->settings()["abilityInVehicleStrength"] = "0.075";
		kit->settings()["ability.hasRepairingAbility"] = "1";
		// The unlock that lets a seated engineer mend vehicles (0x00599f30).
		range.templates.create("ItemContainer", "repair_unlock")->settings()["ability.increasedRepairAbility"] = "1.25";
		kit->children().push_back({"repair_unlock", {}, {}});
		range.world->localPlayerOwned = {"repair_unlock"};
		const uint32_t car = range.objects.create(jeep, {0, 1, 3})->id();
		const uint32_t otherCar = range.objects.create(jeep, {5, 1, 3})->id();
		range.world->startRound();
		CHECK(range.world->spawnPlayer(2) != nullptr);
		range.world->tick(1 / 30.0f);
		game::SoldierInput use;
		use.use = true;
		range.world->setPlayerInput(use);
		range.world->tick(1 / 30.0f);
		range.world->setPlayerInput({});
		CHECK(range.world->repairable(car) == (repairable != 0));
		CHECK(range.world->repairable(otherCar) == (repairable != 0));
		range.world->setHitPoints(car, 50);
		range.world->setHitPoints(otherCar, 50);
		for (int i = 0; i < 30; ++i) {
			range.world->tick(1 / 30.0f);
		}
		CHECK(range.world->hitPoints(car) == 50);
		const float other = range.world->hitPoints(otherCar);
		CHECK(repairable ? std::fabs(other - 52.25f) < 0.1f : other == 50); // one shared second-pass dose
	}
}

// Material 0x29a (666) under a PlayerControlObject or a Parachute (the
// pods): 0x005c72f0 / 0x005cf750 destroy it (1e10, no attacker). The
// Titans' force fields carry it on every face of their vehicle LOD, so an
// enemy pod or vehicle meeting a standing shield goes with its riders;
// here a car falls onto a slab of it, and onto one of another material.
TEST(GameWorld_DeathMaterialDestroysVehicles)
{
	for (const char* parent : {"PlayerControlObject", "Parachute"}) {
		for (int deadly = 0; deadly < 2; ++deadly) {
			Range range;
			range.templates.registerType(6, "SimpleObject");
			range.templates.registerType(7, "PlayerControlObject");
			range.templates.registerType(8, "Parachute");
			range.collisionTemplates.add("slab_mesh", panelMesh({{-10, 0, -10}, {10, 0, -10}, {10, 0, 10}, {-10, 0, 10}},
														  {{{0, 2, 3}, 0}, {{0, 1, 2}, 0}}));
			range.collisionTemplates.add("car_mesh", boxMesh(1));
			world::ObjectTemplate* slab = range.templates.create("SimpleObject", "slab");
			slab->settings()["collisionMesh"] = "slab_mesh";
			slab->settings()["mapMaterial.0"] = deadly ? "666" : "42";
			range.objects.create(slab, {0, 0, 50});
			world::ObjectTemplate* car = range.templates.create(parent, "car");
			makeMobile(*car, "car_mesh");
			car->settings()["armor.maxHitPoints"] = "10000";
			const uint32_t id = range.objects.create(car, {0, 2, 50})->id();
			physics::Ground ground;
			ground.height = [](float, float) { return -5.0f; };
			ground.heightAndNormal = [](float, float, physics::Vec3& normal) {
				normal = {0, 1, 0};
				return -5.0f;
			};
			range.world->enablePhysics(range.files, range.collisionTemplates, ground);
			range.world->startRound();
			for (int i = 0; i < 60; ++i) {
				range.world->tick(1 / 30.0f);
			}
			const world::Object* o = range.objects.find(id);
			const float left = range.world->hitPoints(id);
			std::fprintf(stderr, "  %s on material %s: %.0f hit points left, y %.2f\n", parent, deadly ? "666" : "42", left,
				o ? o->position().y : -99.0f);
			CHECK(deadly ? left <= 0 : left > 9000); // the fall itself hurts a little
		}
	}
}

// Parachute is a PlayerControlObject in retail: its team must participate
// in the same shield filtering as an ordinary vehicle. Exercise the actual
// rigid-body collision path, including both teams and both inheritance cases.
TEST(GameWorld_ParachuteUsesTeamShieldFiltering)
{
	for (const char* type : {"PlayerControlObject", "Parachute"}) {
		for (int team : {1, 2}) {
			for (int friendly : {0, 1}) {
				Range range;
				range.templates.registerType(6, "SimpleObject");
				range.templates.registerType(7, type);
				range.collisionTemplates.add("shield_mesh", panelMesh({{-10, 0, -10}, {10, 0, -10}, {10, 0, 10}, {-10, 0, 10}},
					{{{0, 2, 3}, 0}, {{0, 1, 2}, 0}}));
				range.collisionTemplates.add("pod_mesh", boxMesh(1));
				world::ObjectTemplate* shield = range.templates.create("SimpleObject", "shield");
				shield->settings()["collisionMesh"] = "shield_mesh";
				shield->settings()["mapMaterial.0"] = "666";
				shield->settings()["collisionGroups"] = (friendly ? team : 3 - team) == 1 ? "256" : "512";
				range.objects.create(shield, {0, 0, 50});
				world::ObjectTemplate* pod = range.templates.create(type, "pod");
				makeMobile(*pod, "pod_mesh");
				pod->settings()["armor.maxHitPoints"] = "10000";
				world::Object* object = range.objects.create(pod, {0, 2, 50});
				object->setTeam(team);
				const uint32_t id = object->id();
				physics::Ground ground;
				ground.height = [](float, float) { return -10.0f; };
				ground.heightAndNormal = [](float, float, physics::Vec3& normal) { normal = {0, 1, 0}; return -10.0f; };
				range.world->enablePhysics(range.files, range.collisionTemplates, ground);
				range.world->startRound();
				for (int i = 0; i < 45; ++i) range.world->tick(1 / 30.0f);
				const world::Object* result = range.objects.find(id);
				CHECK(result != nullptr);
				if (result) {
					CHECK(friendly ? result->position().y < -1 : range.world->hitPoints(id) <= 0);
				}
			}
		}
	}
}

// Destroyable props (DestroyableObject, Props.cpp): at 0 hit points the
// armour's 0x00654120 wrecks one (its physics gone, 0x00651c60: a mesh
// of two geometries shows its second, one of one is hidden), its armour
// explosion (barrel_big_dest_c: 150 over 7 m) goes off at it, setting off
// its neighbour and hurting a soldier; with canBeDestroyed 0 the wreck
// stays, a draining one (the rail bars: timeToStayAsWreck 20) is removed
// after it; a new round has them whole (spawned once a round).
TEST(GameWorld_DestroyablePropsBreak)
{
	Range range;
	range.templates.registerType(6, "DestroyableObject");
	physics::CollisionMeshFile twoGeometries = boxMesh(0.5f);
	twoGeometries.geometries.push_back(boxMesh(0.2f).geometries[0]);
	range.collisionTemplates.add("barrel_mesh", twoGeometries);
	range.collisionTemplates.add("bar_mesh", boxMesh(0.5f));
	world::ObjectTemplate* barrel = range.templates.create("DestroyableObject", "barrel_big_dest_c");
	barrel->settings()["collisionMesh"] = "barrel_mesh";
	barrel->settings()["armor.maxHitPoints"] = "40";
	barrel->settings()["armor.explosionDamage"] = "150";
	barrel->settings()["armor.explosionRadius"] = "7";
	barrel->settings()["armor.explosionForce"] = "10";
	barrel->settings()["armor.canBeDestroyed"] = "0";
	barrel->settings()["armor.timeToStayAsWreck"] = "100";
	world::ObjectTemplate* bar = range.templates.create("DestroyableObject", "train_rail_bar_des");
	bar->settings()["collisionMesh"] = "bar_mesh";
	bar->settings()["armor.maxHitPoints"] = "1";
	const uint32_t first = range.objects.create(barrel, {0, 0.5f, 40})->id();
	const uint32_t second = range.objects.create(barrel, {3, 0.5f, 40})->id();
	const uint32_t rail = range.objects.create(bar, {-3, 0.5f, 40})->id();
	const uint32_t far = range.objects.create(barrel, {30, 0.5f, 40})->id();
	range.world->startRound();
	CHECK(range.world->spawnPlayer(2) != nullptr);
	CHECK(range.world->setSoldierPosition(range.world->playerObject(), {0, 0, 36}));
	range.world->tick(1 / 30.0f);
	// A segment through the first barrel meets it.
	CHECK(!range.world->lineOfSight({0, 0.5f, 38}, {0, 0.5f, 42}));
	range.world->setHitPoints(first, 0);
	CHECK(range.world->propWrecked(first) && range.world->propWrecked(second) && range.world->propWrecked(rail));
	CHECK(!range.world->propWrecked(far) && range.world->hitPoints(far) == 40);
	CHECK(range.world->propGeometry(first) == 1 && !range.objects.find(first)->hidden());
	CHECK(range.world->propGeometry(rail) == -1 && range.objects.find(rail)->hidden());
	CHECK(range.world->lineOfSight({0, 0.5f, 38}, {0, 0.5f, 42})); // its physics went
	game::GameWorld::PlayerInfo me;
	range.world->playerInfo(range.world->localPlayer(), me);
	std::fprintf(stderr, "  the soldier 4 m off: %.1f\n", range.world->hitPoints(me.soldier));
	CHECK(range.world->hitPoints(me.soldier) < 100);
	// The rail bar drains: removed after its 20 s; the barrels stay.
	range.world->setHitPoints(me.soldier, 100);
	for (int i = 0; i < 21 * 30; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.objects.find(rail)->hidden() && range.world->propWrecked(second) && !range.objects.find(second)->hidden());
	// The next round: whole again.
	range.world->startRound();
	CHECK(!range.world->propWrecked(first) && range.world->hitPoints(first) == 40 && !range.objects.find(rail)->hidden());
	CHECK(!range.world->lineOfSight({0, 0.5f, 38}, {0, 0.5f, 42}));
}

// target.disableFireWhenActiveMissile (LPTargetComp +0xb0, 0x005e2430):
// while the guided round flies, a new press fires nothing.
TEST(GameWorld_NoFireWhileTheMissileFlies)
{
	for (const bool disable : {false, true}) {
		Range range;
		world::ObjectTemplate* launcher = range.templates.find("eu_ar_rifle");
		launcher->settings()["projectileTemplate"] = "missile";
		launcher->settings()["velocity"] = "40";
		if (disable) {
			launcher->settings()["target.disableFireWhenActiveMissile"] = "1";
		}
		world::ObjectTemplate* missile = range.templates.create("GenericProjectile", "missile");
		missile->settings()["seek.targetType"] = "TTUnique";
		missile->settings()["gravityModifier"] = "0";
		missile->settings()["timeToLive"] = "CRD_NONE/10/0/0";
		CHECK(range.world->spawnPlayer(2) != nullptr);
		for (int press = 0; press < 3; ++press) {
			game::SoldierInput input;
			input.fire = true;
			input.aimPitch = 3;
			range.world->setPlayerInput(input);
			range.world->tick(1 / 30.0f);
			input.fire = false;
			range.world->setPlayerInput(input);
			for (int i = 0; i < 10; ++i) {
				range.world->tick(1 / 30.0f);
			}
		}
		CHECK(range.world->projectiles().size() == (disable ? 1u : 3u));
	}
}

// Swimming puts the held weapon away (0x005878b0: pose 3 or +0x30c); out of
// the water it is drawn again.
TEST(GameWorld_SwimmingPutsTheWeaponAway)
{
	Range range;
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const auto run = [&](float seconds) {
		for (int i = 0; i < static_cast<int>(seconds * 30 + 0.5f); ++i) {
			range.world->tick(1 / 30.0f);
		}
	};
	const auto heldHidden = [&] {
		const world::Object* held = range.objects.find(range.world->playerWeaponObject());
		return held && held->hidden();
	};
	run(0.5f);
	CHECK(range.world->playerWeaponObject() != 0 && !heldHidden());
	// Under deep water the soldier swims as he floats up: each tick he does,
	// the weapon is away.
	range.world->setWaterLevel(6);
	int swimTicks = 0, shownWhileSwimming = 0;
	for (int i = 0; i < 90; ++i) {
		range.world->tick(1 / 30.0f);
		if (range.world->playerBody()->swimming()) {
			++swimTicks;
			shownWhileSwimming += heldHidden() ? 0 : 1;
		}
	}
	CHECK(swimTicks > 0);
	CHECK(shownWhileSwimming == 0);
	range.world->setWaterLevel(-100);
	run(1);
	CHECK(!heldHidden());
}

// A vehicle in water (the armour's 0x006521d0): over waterLevel a timer
// from waterDamageDelay (3 s by default), past deepWaterLevel another from
// deepWaterDamageDelay; each run out takes its whole hpLost at once and
// starts again at a second.
TEST(GameWorld_WaterDamageDelays)
{
	Range range;
	range.collisionTemplates.add("jeep_mesh", boxMesh(1));
	range.templates.registerType(20, "PlayerControlObject");
	range.templates.registerType(23, "Engine");
	range.templates.create("Engine", "jeep_engine")->settings()["engineType"] = "c_ETCar";
	world::ObjectTemplate* jeep = range.templates.create("PlayerControlObject", "jeep");
	makeMobile(*jeep, "jeep_mesh");
	jeep->children().push_back({"jeep_engine", {}, {}});
	jeep->settings()["armor.maxHitPoints"] = "100";
	jeep->settings()["armor.waterLevel"] = "0.5";
	jeep->settings()["armor.deepWaterLevel"] = "1.5";
	jeep->settings()["armor.hpLostWhileInWater"] = "5";
	jeep->settings()["armor.hpLostWhileInDeepWater"] = "20";
	jeep->settings()["armor.deepWaterDamageDelay"] = "0.5";
	const uint32_t car = range.objects.create(jeep, {0, 1, 3})->id();
	range.world->startRound();
	range.world->tick(1 / 30.0f);
	const auto run = [&](float seconds) {
		for (int i = 0; i < static_cast<int>(seconds * 30 + 0.5f); ++i) {
			range.world->tick(1 / 30.0f);
		}
	};
	range.world->setWaterLevel(range.objects.find(car)->position().y + 2);
	run(0.4f);
	// Going under is also a collision with the water (0x006b98a5); without
	// a material table its damageMod is 1, a fraction of a point here.
	const float hp = range.world->hitPoints(car);
	CHECK(hp > 99 && hp <= 100);
	run(0.2f); // the deep timer's 0.5 s
	CHECK(range.world->hitPoints(car) == hp - 20);
	run(2.3f); // 2.9 s: deep at 1.5 and 2.5
	CHECK(range.world->hitPoints(car) == hp - 60);
	run(0.2f); // the water timer's 3 s
	std::fprintf(stderr, "  after 3.1 s: %.0f\n", range.world->hitPoints(car));
	CHECK(range.world->hitPoints(car) == hp - 65);
}

// The water levels are signed offsets added to the position (0x006527a3:
// in water when position.y + waterLevel is under the water): the shipped
// -0.3 counts a vehicle whose origin is 0.2 m over the water as in it,
// and not one 0.4 m over.
TEST(GameWorld_WaterLevelIsSigned)
{
	for (const float over : {0.2f, 0.4f}) {
		Range range;
		range.collisionTemplates.add("jeep_mesh", boxMesh(1));
		range.templates.registerType(20, "PlayerControlObject");
		range.templates.registerType(23, "Engine");
		range.templates.create("Engine", "jeep_engine")->settings()["engineType"] = "c_ETCar";
		world::ObjectTemplate* jeep = range.templates.create("PlayerControlObject", "jeep");
		makeMobile(*jeep, "jeep_mesh");
		jeep->children().push_back({"jeep_engine", {}, {}});
		jeep->settings()["armor.maxHitPoints"] = "100";
		jeep->settings()["armor.waterLevel"] = "-0.3";
		jeep->settings()["armor.hpLostWhileInWater"] = "5";
		jeep->settings()["armor.waterDamageDelay"] = "0.5";
		const uint32_t car = range.objects.create(jeep, {0, 1, 3})->id();
		range.world->startRound();
		for (int i = 0; i < 30; ++i) {
			range.world->tick(1 / 30.0f); // settle on the ground
		}
		range.world->setWaterLevel(range.objects.find(car)->position().y - over);
		for (int i = 0; i < 20; ++i) {
			range.world->tick(1 / 30.0f);
		}
		std::fprintf(stderr, "  origin %.1f m over the water: %.0f\n", over, range.world->hitPoints(car));
		CHECK(range.world->hitPoints(car) == (over < 0.3f ? 95.0f : 100.0f));
	}
}

// Deep water is tested only inside water (0x006527b2 skips the deepWaterLevel
// test): Belgrade's EU static_av (-0.3 / -0.7, deep loss 335 with no delay)
// stands 0.56 m over the sea and must not drown; 0.2 m over it is both.
TEST(GameWorld_DeepWaterOnlyInWater)
{
	for (const float over : {0.56f, 0.2f}) {
		Range range;
		range.collisionTemplates.add("jeep_mesh", boxMesh(1));
		range.templates.registerType(20, "PlayerControlObject");
		range.templates.registerType(23, "Engine");
		range.templates.create("Engine", "jeep_engine")->settings()["engineType"] = "c_ETCar";
		world::ObjectTemplate* jeep = range.templates.create("PlayerControlObject", "jeep");
		makeMobile(*jeep, "jeep_mesh");
		jeep->children().push_back({"jeep_engine", {}, {}});
		jeep->settings()["armor.maxHitPoints"] = "1000";
		jeep->settings()["armor.waterLevel"] = "-0.3";
		jeep->settings()["armor.deepWaterLevel"] = "-0.7";
		jeep->settings()["armor.hpLostWhileInWater"] = "100";
		jeep->settings()["armor.waterDamageDelay"] = "1";
		jeep->settings()["armor.hpLostWhileInDeepWater"] = "335";
		jeep->settings()["armor.deepWaterDamageDelay"] = "0";
		const uint32_t car = range.objects.create(jeep, {0, 1, 3})->id();
		range.world->startRound();
		for (int i = 0; i < 30; ++i) {
			range.world->tick(1 / 30.0f); // settle on the ground
		}
		range.world->setWaterLevel(range.objects.find(car)->position().y - over);
		range.world->tick(1 / 30.0f);
		std::fprintf(stderr, "  origin %.2f m over the water: %.0f\n", over, range.world->hitPoints(car));
		CHECK(range.world->hitPoints(car) == (over > 0.3f ? 1000.0f : 665.0f));
	}
}

// Upside down (0x00652b10): once a second, hpLostWhileUpSideDown at once
// while the body's up axis is under 0.3 of the world's and it lies on
// something. The armour starts disarmed, so one that spawns upside down
// loses it on its first test; an upright one never does.
TEST(GameWorld_UpsideDownLossOnceASecond)
{
	for (const bool flipped : {false, true}) {
		Range range;
		range.collisionTemplates.add("jeep_mesh", boxMesh(1));
		range.templates.registerType(20, "PlayerControlObject");
		range.templates.registerType(23, "Engine");
		range.templates.create("Engine", "jeep_engine")->settings()["engineType"] = "c_ETCar";
		world::ObjectTemplate* jeep = range.templates.create("PlayerControlObject", "jeep");
		makeMobile(*jeep, "jeep_mesh");
		jeep->children().push_back({"jeep_engine", {}, {}});
		jeep->settings()["armor.maxHitPoints"] = "100";
		jeep->settings()["armor.hpLostWhileUpSideDown"] = "10";
		const uint32_t car = range.objects.create(jeep, {0, 1, 3}, {0, 0, flipped ? 180.0f : 0.0f})->id();
		range.world->startRound();
		std::vector<float> seen;
		for (int i = 1; i <= 75; ++i) {
			range.world->tick(1 / 30.0f);
			if (i == 1 || i == 15 || i == 35 || i == 75) {
				seen.push_back(range.world->hitPoints(car));
			}
		}
		std::fprintf(stderr, "  %s: %.0f %.0f %.0f %.0f\n", flipped ? "flipped" : "upright", seen[0], seen[1], seen[2], seen[3]);
		if (flipped) {
			CHECK(seen == (std::vector<float> {90, 90, 80, 70})); // at 0.03, 1.03 and 2.03 s
		} else {
			CHECK(seen == (std::vector<float> {100, 100, 100, 100}));
		}
	}
}

// The critical burn (0x00654de9) goes through the damage routine once a
// second, the rate times the seconds gathered, at or under criticalDamage.
TEST(GameWorld_CriticalBurnOnceASecond)
{
	Range range;
	range.collisionTemplates.add("jeep_mesh", boxMesh(1));
	range.templates.registerType(20, "PlayerControlObject");
	range.templates.registerType(23, "Engine");
	range.templates.create("Engine", "jeep_engine")->settings()["engineType"] = "c_ETCar";
	world::ObjectTemplate* jeep = range.templates.create("PlayerControlObject", "jeep");
	makeMobile(*jeep, "jeep_mesh");
	jeep->children().push_back({"jeep_engine", {}, {}});
	jeep->settings()["armor.maxHitPoints"] = "100";
	jeep->settings()["armor.criticalDamage"] = "50";
	jeep->settings()["armor.hpLostWhileCriticalDamage"] = "18";
	const uint32_t car = range.objects.create(jeep, {0, 1, 3})->id();
	range.world->startRound();
	range.world->tick(1 / 30.0f);
	range.world->applyDamage(car, 50); // at criticalDamage: burns
	std::vector<float> seen;
	for (int i = 1; i <= 60; ++i) {
		range.world->tick(1 / 30.0f);
		if (i == 20 || i == 40) {
			seen.push_back(range.world->hitPoints(car));
		}
	}
	std::fprintf(stderr, "  burning: %.2f %.2f\n", seen[0], seen[1]);
	CHECK(seen[0] == 50); // nothing before the second is up
	CHECK(seen[1] < 32.5f && seen[1] > 31.5f); // 18 x ~1 s
}

namespace {

// A burning vehicle and who is credited with it: a car with two aboard (team
// 2), A and B against them, Mate with them. It burns at half its armour, 18 a
// second; its hit points are set by hand, every hit is a real one.
struct BurnRange : Range {
	std::vector<int64_t> wrecked; // each VehicleDestroyed's attacker (-1 nobody)
	std::vector<std::pair<int64_t, int64_t>> killed; // each PlayerKilled's victim and attacker
	std::vector<int64_t> teamDamage; // each PlayerTeamDamagePoint's attacker
	std::vector<int64_t> teamHurt; // and the object he hit
	uint32_t car = 0;
	int driver = -1, passenger = -1, a = -1, b = -1, mate = -1;

	// The car's own team, its crew (team 2), and whether the passenger's seat, the last one left, keeps theirs.
	explicit BurnRange(int carTeam = 2, bool crewed = true, bool keepsTeam = false)
	{
		templates.registerType(20, "PlayerControlObject");
		templates.registerType(23, "Engine");
		templates.create("Engine", "jeep_engine")->settings()["engineType"] = "c_ETCar";
		collisionTemplates.add("jeep_mesh", boxMesh(1));
		world::ObjectTemplate* jeep = templates.create("PlayerControlObject", "jeep");
		addEntry(*jeep);
		makeMobile(*jeep, "jeep_mesh");
		jeep->settings()["seatInformation"] = "driver 0/0/0 0/0/0";
		jeep->settings()["armor.maxHitPoints"] = "100";
		jeep->settings()["armor.criticalDamage"] = "50";
		jeep->settings()["armor.hpLostWhileCriticalDamage"] = "18";
		templates.create("PlayerControlObject", "jeep_passenger")->settings()["seatInformation"] = "passenger 0/0/0 0/0/0";
		if (keepsTeam) templates.find("jeep_passenger")->settings()["dontClearTeamOnExit"] = "1";
		jeep->children().push_back({"jeep_passenger", {}, {}});
		jeep->children().push_back({"jeep_engine", {}, {}});
		world::ObjectTemplate* blast = templates.create("GenericProjectile", "blast");
		blast->components().push_back("DefaultDetonationComp");
		blast->settings()["detonation.explosionDamage"] = "10";
		blast->settings()["detonation.explosionRadius"] = "5";
		blast->settings()["detonation.explosionMaterial"] = "69";
		templates.find("bullet")->settings()["gravityModifier"] = "0";
		world->setEventSink([this](const std::string& event, const game::ScriptArgs& args) {
			const auto player = [&](size_t i) { return args[i].kind == game::ScriptValue::Kind::Player ? args[i].i : -1; };
			if (event == "VehicleDestroyed") wrecked.push_back(player(1));
			if (event == "PlayerKilled") killed.push_back({player(0), player(1)});
			if (event == "PlayerTeamDamagePoint") {
				teamDamage.push_back(player(0));
				teamHurt.push_back(args[1].i);
			}
		});
		a = world->addPlayer("A", 1, false);
		b = world->addPlayer("B", 1, false);
		mate = world->addPlayer("Mate", 2, false);
		driver = world->addPlayer("Driver", 2, false);
		passenger = world->addPlayer("Passenger", 2, false);
		car = park({0, 1, 40}, carTeam, crewed ? std::vector<int> {driver, passenger} : std::vector<int> {});
	}
	// Every car's own blast, which reaches `radius`.
	void explosive(const char* damage, const char* radius)
	{
		world::ObjectTemplate* jeep = templates.find("jeep");
		jeep->settings()["armor.explosionDamage"] = damage;
		jeep->settings()["armor.explosionRadius"] = radius;
		jeep->settings()["armor.explosionMaterial"] = "69";
	}
	uint32_t stand(int id, float x)
	{
		CHECK(world->spawnSoldier(id));
		world->setSoldierPosition(info(id).soldier, {x, 0, 40});
		return info(id).soldier;
	}
	game::GameWorld::PlayerInfo info(int id) const
	{
		game::GameWorld::PlayerInfo p;
		CHECK(world->playerInfo(id, p));
		return p;
	}
	uint32_t park(const world::Vec3& at, int team, const std::vector<int>& crew)
	{
		world::Object* o = objects.create(templates.find("jeep"), at);
		o->setTeam(team);
		run(1);
		for (const int id : crew) {
			CHECK(world->spawnSoldier(id));
			world->setSoldierPosition(info(id).soldier, {at.x + 2, 0, at.z});
			game::SoldierInput use;
			use.use = true;
			world->setInput(id, use);
			run(1);
			world->setInput(id, {});
			run(1);
			CHECK(info(id).vehicle == o->id());
		}
		return o->id();
	}
	void run(int ticks)
	{
		for (int i = 0; i < ticks; ++i) world->tick(1 / 30.0f);
	}
	physics::Vec3 at() const
	{
		const world::Vec3 p = objects.find(car)->position();
		return {p.x, p.y, p.z};
	}
	void blast(int by)
	{
		const float before = world->hitPoints(car);
		CHECK(world->detonate("blast", at() + physics::Vec3 {0, 0, -2}, by));
		std::fprintf(stderr, "  a blast by %d: %.1f -> %.1f\n", by, before, world->hitPoints(car));
	}
	void shoot(int by)
	{
		const float before = world->hitPoints(car);
		const size_t impacts = world->impacts().size();
		CHECK(world->launchProjectile("bullet", at() + physics::Vec3 {0, 0, -5}, {0, 0, 300}, by));
		run(1);
		CHECK(world->impacts().size() > impacts && world->impacts().back().object == car);
		std::fprintf(stderr, "  a round by %d: %.1f -> %.1f\n", by, before, world->hitPoints(car));
	}
	// Left with `hitPoints` it burns down; the ticks that took.
	int burn(float hitPoints)
	{
		CHECK(wrecked.empty() && world->hitPoints(car) > 0);
		world->takeAiHits();
		world->setHitPoints(car, hitPoints);
		int ticks = 0;
		while (wrecked.empty() && ticks < 300) {
			run(1);
			++ticks;
		}
		CHECK(wrecked.size() == 1);
		CHECK(world->takeAiHits().empty()); // 0x0089f8d0 hears rounds, not a burn
		const auto da = info(a), db = info(b), dm = info(mate);
		std::fprintf(stderr, "  burnt down in %d ticks: destroyed by %lld; kills/team kills A %d/%d, B %d/%d, Mate %d/%d\n", ticks,
			wrecked.empty() ? -2LL : static_cast<long long>(wrecked[0]), da.kills, da.teamKills, db.kills, db.teamKills, dm.kills, dm.teamKills);
		return ticks;
	}
	// The car and both aboard are `by`'s, each once; no one else has anything.
	void credited(int by)
	{
		CHECK(wrecked == std::vector<int64_t> {by});
		CHECK(killed.size() == 2);
		for (const auto& [victim, attacker] : killed) CHECK((victim == driver || victim == passenger) && attacker == by);
		for (const int id : {driver, passenger}) CHECK(!info(id).alive && info(id).deaths == 1 && info(id).killer == by);
		for (const int id : {a, b, mate}) {
			const auto p = info(id);
			CHECK(p.kills == (id == by && p.team == 1 ? 2 : 0) && p.teamKills == (id == by && p.team == 2 ? 2 : 0));
		}
	}
};

} // namespace

// A burn has no shooter: 0x004c0e40 takes the armour's last one (0x004c106f,
// +0x24), kept two seconds after his hit (+0x3c, 0x005b7713, 0x006551fe).
TEST(GameWorld_BurnCreditsTheLastShooter)
{
	BurnRange range;
	range.blast(range.a);
	CHECK(range.burn(10) <= 31);
	range.credited(range.a);
}

// A burn he takes starts his two seconds again: 50 hit points last three.
TEST(GameWorld_BurnRenewsTheLastShooter)
{
	BurnRange range;
	range.blast(range.a);
	CHECK(range.burn(50) > 62);
	range.credited(range.a);
}

// Two seconds and no more: over criticalDamage nothing renews them.
TEST(GameWorld_BurnForgetsTheLastShooterAfterTwoSeconds)
{
	int inTime = 0, late = 0;
	for (int phase = 0; phase < 30; ++phase) { // of the burn's own second
		BurnRange range;
		range.run(phase);
		range.blast(range.a);
		range.world->setHitPoints(range.car, 80);
		range.run(40);
		const int ticks = 40 + range.burn(10);
		if (ticks <= 60) {
			++inTime;
			range.credited(range.a);
		} else if (ticks >= 63) { // the burn comes before the timer's step, and 1/30 s adds up inexactly
			++late;
			range.credited(-1);
		}
	}
	CHECK(inTime > 0 && late > 0);
}

TEST(GameWorld_BurnGoesToTheLaterShooter)
{
	{
		BurnRange range;
		range.blast(range.a);
		range.run(10);
		range.shoot(range.b);
		range.burn(10);
		range.credited(range.b);
	}
	// A ram is its driver's (0x005a4db5).
	{
		BurnRange range;
		const uint32_t ram = range.park({0, 1, 30}, 1, {range.b});
		range.blast(range.a);
		const float before = range.world->hitPoints(range.car);
		for (int i = 0; i < 40 && range.world->hitPoints(range.car) == before; ++i) {
			range.world->setBodyVelocity(ram, {0, 0, 14});
			range.run(1);
		}
		std::fprintf(stderr, "  rammed: %.1f -> %.1f\n", before, range.world->hitPoints(range.car));
		CHECK(range.world->hitPoints(range.car) < before && range.world->hitPoints(range.car) > 0);
		range.burn(5);
		range.credited(range.b);
	}
}

// A teammate's hit counts as any (a burn's team is -1 with 0x004c0e40's +0x50
// set, so friendly fire takes nothing of it and both aboard are team kills).
// At 0 % his round still takes the armour over (0x004c0e79 comes before
// 0x005b7290), his blast is never sent (0x005a8a5b).
TEST(GameWorld_BurnAfterFriendlyFire)
{
	for (const bool round : {true, false}) {
		BurnRange range;
		range.world->setFriendlyFire({0, 0, 0, 0});
		range.blast(range.a);
		range.run(5);
		const float before = range.world->hitPoints(range.car);
		if (round) {
			range.shoot(range.mate);
		} else {
			range.blast(range.mate);
		}
		CHECK(range.world->hitPoints(range.car) == before);
		// What the burn takes is his too, listed against his team at a quarter
		// of the armour (0x006557a0): his round took nothing itself.
		CHECK(range.teamDamage.empty());
		range.burn(50);
		range.credited(round ? range.mate : range.a);
		CHECK(range.teamDamage == (round ? std::vector<int64_t> {range.mate} : std::vector<int64_t> {}));
	}
	// 0.1 is asked for after the splash percentage and before the other
	// (0x004c0e79): a blast over it takes the armour over whatever it then
	// does, one under it does nothing.
	const struct {
		game::GameWorld::FriendlyFire ff;
		bool sent, hurts;
	} blasts[] = {{{0, 0, 100, 100}, true, false}, {{1, 1, 100, 100}, true, true}, {{100, 100, 1, 1}, false, false}};
	for (const auto& c : blasts) {
		BurnRange range;
		range.world->setFriendlyFire(c.ff);
		range.blast(range.a);
		range.run(5);
		const float before = range.world->hitPoints(range.car);
		range.blast(range.mate);
		CHECK((range.world->hitPoints(range.car) < before) == c.hurts);
		range.burn(50);
		range.credited(c.sent ? range.mate : range.a);
	}
	// The driver's own blast: his passenger is his team kill, he is nobody's.
	BurnRange range;
	range.blast(range.a);
	range.blast(range.driver);
	range.burn(50);
	CHECK(range.wrecked == std::vector<int64_t> {range.driver});
	CHECK(range.teamDamage.empty()); // his own vehicle's burn isn't listed as his (0x005b8473)
	CHECK(range.info(range.driver).killer == -1 && range.info(range.driver).kills == 0 && range.info(range.driver).teamKills == 1);
	CHECK(range.info(range.passenger).killer == range.driver && range.info(range.a).kills == 0);
}

// Who left is nobody (his handle is emptied, 0x006fa49d), also as a round's
// owner (0x005b4810); the id goes to the next player, who did nothing.
TEST(GameWorld_BurnAfterTheShooterLeft)
{
	for (const bool inFlight : {false, true}) {
		BurnRange range;
		if (inFlight) {
			CHECK(range.world->launchProjectile("bullet", range.at() + physics::Vec3 {0, 0, -8}, {0, 0, 60}, range.a));
		} else {
			range.blast(range.a);
		}
		CHECK(range.world->removePlayer(range.a));
		CHECK(range.world->addPlayer("Newcomer", 1, false) == range.a);
		const float before = range.world->hitPoints(range.car);
		range.run(10);
		CHECK((range.world->hitPoints(range.car) < before) == inFlight);
		range.burn(10);
		range.credited(-1);
	}
	// A new car knows nothing of the one before it.
	BurnRange range;
	range.blast(range.a);
	range.objects.remove(range.car);
	range.run(1);
	range.car = range.park({0, 1, 40}, 2, {});
	range.burn(10);
	CHECK(range.wrecked == std::vector<int64_t> {-1} && range.info(range.a).kills == 0);
}

// The burnt car's own blast, the car being team 2's: that team (0x004c0fdf)
// drops a last shooter of another (0x005b76e4), and friendly fire is its own,
// not his: A's side takes all of it, Mate none at 0 % (0x004c1217 -> 0x005b7290).
// Its victims aren't told to the AI (0x005a523c: a round's direct hits), what it
// had heard before stays.
TEST(GameWorld_BurntWrecksBlastIsNoOnes)
{
	for (const float percent : {100.0f, 0.0f}) {
		float taken[2] {};
		for (const bool hit : {false, true}) {
			BurnRange range;
			range.world->setFriendlyFire({percent, percent, percent, percent});
			world::ObjectTemplate* jeep = range.templates.find("jeep");
			jeep->settings()["armor.explosionDamage"] = "60";
			jeep->settings()["armor.explosionRadius"] = "12";
			jeep->settings()["armor.explosionMaterial"] = "69";
			const uint32_t near = range.park({6, 1, 40}, 1, {}); // of A's team
			for (const int id : {range.b, range.mate}) { // one of each team, a scratch from death
				CHECK(range.world->spawnSoldier(id));
				range.world->setSoldierPosition(range.info(id).soldier, {id == range.b ? -4.0f : -5.0f, 0, 40});
			}
			range.world->setHitPoints(range.car, 60);
			range.run(5);
			range.world->takeAiHits();
			size_t heard = 0;
			if (hit) {
				range.blast(range.a);
				heard = range.world->takeAiHits().size();
				CHECK(heard >= 2); // both aboard
				range.world->setHitPoints(range.car, 40);
				range.run(31); // a burn he takes, then a hit is heard as before it
				range.blast(range.a);
			}
			for (const int id : {range.b, range.mate}) range.world->setHitPoints(range.info(id).soldier, 5);
			range.world->setHitPoints(range.car, 5);
			const float before = range.world->hitPoints(near);
			for (int i = 0; i < 40 && range.wrecked.empty(); ++i) range.run(1);
			taken[hit] = before - range.world->hitPoints(near);
			const int64_t by = hit ? range.a : -1;
			std::fprintf(stderr, "  friendly fire %g %%, %s: car by %lld, its blast took %.1f of the one near it, killed", percent,
				hit ? "hit by A" : "not hit", range.wrecked.empty() ? -2LL : static_cast<long long>(range.wrecked[0]), taken[hit]);
			for (const auto& [victim, attacker] : range.killed) std::fprintf(stderr, " %lld by %lld", static_cast<long long>(victim), static_cast<long long>(attacker));
			std::fprintf(stderr, "\n");
			CHECK(range.wrecked == std::vector<int64_t> {by});
			CHECK(range.killed.size() == (percent > 0 ? 4 : 3) && range.info(range.mate).alive == (percent == 0));
			for (const auto& [victim, attacker] : range.killed) {
				CHECK(attacker == (victim == range.driver || victim == range.passenger ? by : -1));
			}
			CHECK(range.info(range.a).kills == (hit ? 2 : 0) && range.info(range.a).teamKills == 0);
			CHECK(range.world->takeAiHits().size() == heard);
			// Nor is he the last to have hit the one near it.
			range.wrecked.clear();
			range.world->setHitPoints(near, 5);
			for (int i = 0; i < 40 && range.wrecked.empty(); ++i) range.run(1);
			CHECK(range.wrecked == std::vector<int64_t> {-1});
		}
		CHECK(taken[0] > 1 && std::fabs(taken[0] - taken[1]) < 0.5f); // his hits had moved the car a little
	}
}

// Any wreck's own blast, the car shot down at once or burnt down, goes by the
// team the wreck is left with, its crew out (0x004cd390, 0x004c0fc1), not by the
// last shooter's. On a wreck of no team he keeps it and friendly fire takes
// nothing, of his own side either; on one of a team, that team's own take the
// percentages of a direct hit (0x004c1217) and a shooter of another is dropped
// (0x005b76e4).
TEST(GameWorld_WrecksBlastGoesByTheWrecksTeam)
{
	const struct {
		int team;
		bool crewed, keeps;
		int left; // the wreck's team with the crew out
	} cases[] = {{0, true, false, 0}, {0, false, false, 0}, {0, true, true, 2}, {1, false, false, 1}, {2, true, false, 2}};
	enum { Full, Cut, Deadly };
	for (const bool burnt : {false, true}) {
		for (const auto& c : cases) {
			float full[4] {};
			for (const int run : {Full, Cut, Deadly}) {
				BurnRange range(c.team, c.crewed, c.keeps);
				const int64_t by = c.left == 2 ? -1 : range.a; // A is of team 1
				if (run != Full) range.world->setFriendlyFire({40, 50, 20, 30});
				range.explosive("40", "12");
				const uint32_t near[2] {range.park({6, 1, 40}, 1, {}), range.park({6, 1, 46}, 2, {})};
				const uint32_t victims[4] {near[0], near[1], range.stand(range.b, -4), range.stand(range.mate, -5)};
				range.run(5);
				if (burnt) range.shoot(range.a);
				if (run == Deadly) {
					for (const int i : {2, 3}) range.world->setHitPoints(victims[i], 1);
				}
				float before[4] {};
				for (int i = 0; i < 4; ++i) before[i] = range.world->hitPoints(victims[i]);
				range.world->takeHitIndicator(range.a);
				range.world->setHitPoints(range.car, 10); // one round's work, or the next burn's
				if (burnt) {
					range.burn(10); // nor does the AI hear of it
				} else {
					range.shoot(range.a);
				}
				CHECK(range.wrecked == std::vector<int64_t> {range.a}); // the car and its crew are his all the same
				for (const auto& [victim, attacker] : range.killed) {
					CHECK(attacker == (victim == range.driver || victim == range.passenger ? range.a : by));
				}
				CHECK(range.killed.size() == (c.crewed ? 2u : 0u) + (run == Deadly ? 2u : 0u));
				if (burnt || (c.team == 0 && !c.crewed)) { // where the round itself shows none
					CHECK(!range.world->takeHitIndicator(range.a));
				}
				if (run == Deadly) continue;
				for (int i = 0; i < 4; ++i) {
					const float taken = before[i] - range.world->hitPoints(victims[i]);
					if (run == Full) full[i] = taken;
					const bool own = c.left == (i % 2 ? 2 : 1); // victims are of team 1, 2, 1, 2
					const float share = run == Cut && own ? (i < 2 ? 0.5f : 0.4f) : 1.0f;
					std::fprintf(stderr, "  %s car of %d%s%s, victim %d: %.2f of %.2f, expected %.2f\n", burnt ? "burnt" : "shot", c.team,
						c.crewed ? ", crewed" : "", c.keeps ? ", keeps its crew's team" : "", i, taken, full[i], full[i] * share);
					CHECK(full[i] > 1 && std::fabs(taken - full[i] * share) < 0.05f);
				}
				// Whether he is the last to have hit the one near it.
				range.wrecked.clear();
				range.world->setHitPoints(near[0], 5);
				for (int i = 0; i < 40 && range.wrecked.empty(); ++i) range.run(1);
				CHECK(range.wrecked == std::vector<int64_t> {by});
			}
		}
	}
}

// So does a prop's (no control object: no friendly fire, whoever broke it) and
// a commander's asset's (its team's own take a direct hit's percentages).
TEST(GameWorld_PropAndAssetBlastsGoByTheirOwnTeam)
{
	for (const int assetTeam : {0, 1, 2}) { // 0: a barrel
		float full[2] {};
		for (const bool cut : {false, true}) {
			Range range;
			range.templates.registerType(20, "PlayerControlObject");
			range.templates.registerType(21, "DestroyableObject");
			range.templates.registerType(22, "RemoteControlledObject");
			range.collisionTemplates.add("barrel_mesh", boxMesh(0.5f));
			range.templates.create("RemoteControlledObject", "asset_rc")->settings()["rcType"] = "RCUav";
			world::ObjectTemplate* t = range.templates.create(assetTeam ? "PlayerControlObject" : "DestroyableObject", "explosive");
			if (assetTeam) t->children().push_back({"asset_rc", {}, {}});
			t->settings()["collisionMesh"] = "barrel_mesh";
			t->settings()["armor.maxHitPoints"] = "40";
			t->settings()["armor.explosionDamage"] = "40";
			t->settings()["armor.explosionRadius"] = "12";
			t->settings()["armor.explosionMaterial"] = "69";
			world::Object* object = range.objects.create(t, {0, 0.5f, 40});
			object->setTeam(assetTeam);
			const int shooter = range.world->addPlayer("Shooter", 2, true);
			const int victims[2] {range.world->addPlayer("Enemy", 1, true), range.world->addPlayer("Mate", 2, true)};
			range.world->startRound();
			CHECK(range.world->spawnSoldier(shooter));
			uint32_t soldiers[2] {};
			for (int i = 0; i < 2; ++i) {
				CHECK(range.world->spawnSoldier(victims[i]));
				game::GameWorld::PlayerInfo info;
				range.world->playerInfo(victims[i], info);
				soldiers[i] = info.soldier;
				range.world->setSoldierPosition(soldiers[i], {i ? 4.0f : -4.0f, 0, 40});
			}
			range.world->tick(1 / 30.0f);
			CHECK(assetTeam == 0 || range.world->isCommanderAsset(object->id()));
			if (cut) range.world->setFriendlyFire({40, 50, 20, 30});
			range.world->applyDamage(object->id(), 1000, shooter);
			for (int i = 0; i < 2; ++i) {
				const float taken = 100 - range.world->hitPoints(soldiers[i]);
				if (!cut) full[i] = taken;
				const float share = cut && assetTeam == i + 1 ? 0.4f : 1.0f;
				std::fprintf(stderr, "  %s of %d, a soldier of %d: %.2f of %.2f, expected %.2f\n", assetTeam ? "asset" : "barrel", assetTeam,
					i + 1, taken, full[i], full[i] * share);
				CHECK(full[i] > 1 && std::fabs(taken - full[i] * share) < 0.01f);
			}
		}
	}
}

// The friendly fire goes by the teams alone (0x005b7290): one's own blast takes
// both percentages off oneself and the vehicle one sits in, as off a teammate.
TEST(GameWorld_OwnBlastTakesBothFriendlyFires)
{
	for (const float percent : {100.0f, 25.0f, 0.0f}) {
		const float share = percent * percent / 10000;
		for (const bool seated : {false, true}) {
			float taken[2] {};
			for (const bool own : {false, true}) {
				BurnRange range;
				const int id = seated ? range.driver : range.mate;
				const uint32_t hit = seated ? range.car : range.stand(id, -8);
				range.run(5);
				range.world->setFriendlyFire({percent, percent, percent, percent});
				const float before = range.world->hitPoints(hit);
				const physics::Vec3 at = seated ? range.at() + physics::Vec3 {0, 0, -2} : range.info(id).position + physics::Vec3 {0, 1, 2};
				CHECK(range.world->detonate("blast", at, own ? id : range.a));
				taken[own] = before - range.world->hitPoints(hit);
				CHECK(range.killed.empty() && range.wrecked.empty() && range.teamDamage.empty());
			}
			std::fprintf(stderr, "  friendly fire %g %%, %s: %.4f from an enemy, %.4f from his own, expected %.4f\n", percent,
				seated ? "the car he drives" : "on foot", taken[0], taken[1], taken[0] * share);
			CHECK(taken[0] > 1 && std::fabs(taken[1] - taken[0] * share) < 0.001f);
		}
	}
}

// Whose a prop's and a commander's asset's blast is (0x005b76e4): a barrel, of
// no team, leaves it to who shot it, whoever it kills; an asset drops a shooter
// of the other team, its kills are no one's and he isn't the last to have hit
// what stands by. None shows the hit indicator or is heard as a round's hit.
TEST(GameWorld_PropAndAssetBlastCredit)
{
	for (const int assetTeam : {0, 1, 2}) { // 0: a barrel
		BurnRange range(0, false);
		range.templates.registerType(21, "DestroyableObject");
		range.templates.registerType(22, "RemoteControlledObject");
		range.templates.create("RemoteControlledObject", "asset_rc")->settings()["rcType"] = "RCUav";
		world::ObjectTemplate* t = range.templates.create(assetTeam ? "PlayerControlObject" : "DestroyableObject", "explosive");
		if (assetTeam) t->children().push_back({"asset_rc", {}, {}});
		t->settings()["collisionMesh"] = "jeep_mesh";
		t->settings()["armor.maxHitPoints"] = "40";
		t->settings()["armor.explosionDamage"] = "40";
		t->settings()["armor.explosionRadius"] = "12";
		t->settings()["armor.explosionMaterial"] = "69";
		world::Object* object = range.objects.create(t, {-8, 1, 40});
		object->setTeam(assetTeam);
		range.world->startRound();
		const uint32_t victims[2] {range.stand(range.b, -12), range.stand(range.mate, -13)};
		range.run(35); // the assets are looked for once a second
		CHECK(assetTeam == 0 || range.world->isCommanderAsset(object->id()));
		for (const uint32_t victim : victims) range.world->setHitPoints(victim, 1);
		range.wrecked.clear();
		range.killed.clear();
		range.world->takeHitIndicator(range.a);
		range.world->takeAiHits();
		const float before = range.world->hitPoints(range.car);
		range.world->applyDamage(object->id(), 1000, range.a); // A is of team 1
		const int64_t by = assetTeam == 2 ? -1 : range.a;
		std::fprintf(stderr, "  %s of team %d: the car near it lost %.1f, killed", assetTeam ? "asset" : "barrel", assetTeam,
			before - range.world->hitPoints(range.car));
		for (const auto& [victim, attacker] : range.killed) std::fprintf(stderr, " %lld by %lld", static_cast<long long>(victim), static_cast<long long>(attacker));
		std::fprintf(stderr, "\n");
		CHECK(range.killed.size() == 2 && range.world->hitPoints(range.car) < before - 1);
		for (const auto& [victim, attacker] : range.killed) CHECK(attacker == by);
		const auto a = range.info(range.a);
		CHECK(a.kills == (by < 0 ? 0 : 1) && a.teamKills == (by < 0 ? 0 : 1)); // B is of his own team
		CHECK(!range.world->takeHitIndicator(range.a) && range.world->takeAiHits().empty());
		range.wrecked.clear();
		range.world->setHitPoints(range.car, 5);
		for (int i = 0; i < 40 && range.wrecked.empty(); ++i) range.run(1);
		CHECK(range.wrecked == std::vector<int64_t> {by});
	}
}

// A wreck's blast that wrecks the next car, whose own kills a soldier out of the
// first one's reach. What each is credited to: a blast without a giver takes the
// last shooter of what it hits (0x004c106f), one dropped for the wreck's team
// isn't replaced, and what it wrecks still goes off as its own last shooter's
// (0x0065431b, 0x005b76e4).
TEST(GameWorld_WrecksBlastInAChain)
{
	enum { Nobody, A, Mate };
	const struct {
		const char* what;
		int firstTeam;
		int first; // who hit the first car
		bool burnt, alone; // it burns down; or a cause without a shooter finishes it
		int next; // who hit the second car, of no team, before
		int firstBy, nextBy, soldierBy;
		bool crewed = false; // the second car, by two of team 2, who go with it
	} cases[] = {
		{"shot down, no team", 0, A, false, false, Nobody, A, A, A},
		{"burnt down, no team", 0, A, true, false, Nobody, A, A, A},
		{"shot down, Mate hit the next", 0, A, false, false, Mate, A, A, A},
		{"of team 2, A dropped", 2, A, false, false, Nobody, A, Nobody, Nobody},
		{"of team 2, A dropped, Mate hit the next", 2, A, false, false, Mate, A, Nobody, Mate},
		{"burnt, of team 2, A dropped, Mate hit the next", 2, A, true, false, Mate, A, Nobody, Mate},
		{"no one's", 0, Nobody, false, true, Nobody, Nobody, Nobody, Nobody},
		{"no one's, Mate hit the next", 0, Nobody, false, true, Mate, Nobody, Mate, Mate},
		{"no one's, of team 1, Mate hit the next", 1, Nobody, false, true, Mate, Nobody, Nobody, Mate},
		{"finished by no one, A hit it before", 0, A, false, true, Nobody, Nobody, A, A},
		{"shot down, the next crewed", 0, A, false, false, Nobody, A, A, A, true},
		{"burnt, of team 2, A dropped, Mate hit the next, crewed", 2, A, true, false, Mate, A, Nobody, Mate, true},
	};
	for (const auto& c : cases) {
		BurnRange range(c.firstTeam, false);
		const auto id = [&](int who) { return who == A ? range.a : who == Mate ? range.mate : -1; };
		range.explosive("400", "12"); // whole cars, which don't burn themselves
		const uint32_t next = range.park({6, 1, 40}, 0, c.crewed ? std::vector<int> {range.driver, range.passenger} : std::vector<int> {});
		const uint32_t soldier = range.stand(range.b, 14); // 14 m from the first, 8 from the second
		range.run(5);
		if (c.next != Nobody) CHECK(range.world->detonate("blast", {7, 1, 38}, id(c.next)));
		if (c.first != Nobody && (c.burnt || c.alone)) range.shoot(id(c.first));
		CHECK(range.world->hitPoints(next) > 60);
		range.world->setHitPoints(soldier, 1);
		range.world->setHitPoints(range.car, c.alone ? 60 : 10);
		if (c.alone) {
			range.world->applyDamage(range.car, 1000);
		} else if (c.burnt) {
			for (int i = 0; i < 40 && range.wrecked.empty(); ++i) range.run(1);
		} else {
			range.shoot(id(c.first));
		}
		const auto by = range.wrecked;
		int64_t killer = -2;
		for (const auto& [victim, attacker] : range.killed) {
			if (victim == range.b) {
				killer = attacker;
			} else {
				CHECK(attacker == id(c.nextBy)); // the crew with their car
			}
		}
		std::fprintf(stderr, "  %s: the first by %lld, the next by %lld, the soldier by %lld\n", c.what, by.empty() ? -2LL : static_cast<long long>(by[0]),
			by.size() < 2 ? -2LL : static_cast<long long>(by[1]), static_cast<long long>(killer));
		CHECK(by == (std::vector<int64_t> {id(c.firstBy), id(c.nextBy)}));
		CHECK(range.killed.size() == (c.crewed ? 3 : 1) && killer == id(c.soldierBy));
	}
}

// One blast's hits are dealt together, the blasts of what it wrecks after them
// (0x005a8d00): A's charge takes both cars, whichever the world knows first;
// team 2's, going off, would have taken the other as no one's.
TEST(GameWorld_WrecksBlastWaitsForTheOneThatWreckedIt)
{
	for (const bool teamsFirst : {true, false}) {
		BurnRange range(teamsFirst ? 2 : 0, false);
		range.explosive("40", "12");
		const uint32_t other = range.park({6, 1, 40}, teamsFirst ? 0 : 2, {});
		range.run(5);
		range.world->setHitPoints(range.car, 1);
		range.world->setHitPoints(other, 1);
		CHECK(range.world->detonate("blast", {3, 1, 40}, range.a));
		std::fprintf(stderr, "  team 2's car %s: %zu wrecked, the last by %lld\n", teamsFirst ? "first" : "second", range.wrecked.size(),
			range.wrecked.empty() ? -2LL : static_cast<long long>(range.wrecked.back()));
		CHECK(range.wrecked == (std::vector<int64_t> {range.a, range.a}));
	}
}

// What a wreck's blast takes of the car its giver sits in, or of himself on
// foot, isn't listed as his (0x005b8473), so it is no damage to his own team;
// the same of a teammate is.
TEST(GameWorld_WrecksBlastOnItsGiversOwn)
{
	for (const bool inCar : {true, false}) {
		for (const bool his : {true, false}) {
			BurnRange range(0, false);
			range.explosive("90", "12");
			const int who = his ? range.a : range.b;
			const uint32_t near = inCar ? range.park({6, 1, 40}, 1, {who}) : range.stand(who, -4);
			range.run(5);
			range.world->setHitPoints(range.car, 10);
			const float before = range.world->hitPoints(near);
			range.shoot(range.a);
			const float left = range.world->hitPoints(near);
			const auto points = std::count(range.teamHurt.begin(), range.teamHurt.end(), static_cast<int64_t>(near));
			std::fprintf(stderr, "  %s %s: %.1f -> %.1f, %d points\n", his ? "A" : "B", inCar ? "in a car" : "on foot", before, left, static_cast<int>(points));
			CHECK(left < before - 50 && left > 0);
			CHECK(points == (his ? 0 : 1));
		}
	}
}

namespace {

// Cars that hang in the air (no gravity), so that a blast's push alone moves them.
struct HangingRange : BurnRange {
	explicit HangingRange(const char* force, const char* most = "5000") : BurnRange(0, false)
	{
		explosive("40", "12");
		world::ObjectTemplate* jeep = templates.find("jeep");
		jeep->settings()["gravityModifier"] = "0";
		jeep->settings()["armor.criticalDamage"] = "0";
		jeep->settings()["armor.dontUseWreck"] = "1"; // the wreck's shape would wake it
		jeep->settings()["armor.explosionForce"] = force;
		jeep->settings()["armor.explosionForceMod"] = "16";
		jeep->settings()["armor.explosionForceMax"] = most;
		templates.find("us_light_soldier")->settings()["armor.explosionForceMod"] = "25";
		templates.find("us_light_soldier")->settings()["armor.explosionForceMax"] = "1000";
		templates.find("pac_light_soldier")->settings() = templates.find("us_light_soldier")->settings();
	}
	uint32_t hang(float x, int team)
	{
		world::Object* o = objects.create(templates.find("jeep"), {x, 200, 40});
		o->setTeam(team);
		run(1);
		return o->id();
	}
	world::Vec3 position(uint32_t id) const { return objects.find(id)->position(); }
	// How fast each goes the tick after the push it has had since the last one.
	std::vector<world::Vec3> speeds(const std::vector<uint32_t>& ids)
	{
		std::vector<world::Vec3> v;
		run(1);
		for (const uint32_t id : ids) v.push_back(position(id));
		run(1);
		for (size_t i = 0; i < ids.size(); ++i) {
			const world::Vec3 p = position(ids[i]);
			v[i] = {(p.x - v[i].x) * 30, (p.y - v[i].y) * 30, (p.z - v[i].z) * 30};
		}
		return v;
	}
	// The speed an acceleration for a tick leaves (0x005a66e0's slot 0xa4), measured as above.
	static float after(float push) { return push / 30 * physics::tuning::kLinearDamping * (1 + physics::tuning::kLinearDamping) / 2; }
	// The push on a car of mod 16 `d` metres off a blast of `force` that reaches 12 m.
	static float push(float force, float mod, float d) { return force * mod * std::min(1 - (d - 2.4f) / 9.6f, 1.0f) / d; }
};

} // namespace

// The push of a wreck's own blast, armor.explosionForce (0x0065432c, 0x005a66e0):
// the same whoever gave it, and where friendly fire leaves no damage (0x005a9422
// doesn't ask). The wreck isn't in it but goes straight up by the force itself
// (0x00654476). The numbers are 1.51's own code's, run on stand-in objects.
TEST(GameWorld_WrecksBlastPushes)
{
	enum { Nobody, A, Mate };
	const struct {
		const char* what;
		const char* force;
		const char* most;
		int by, team; // the giver and the wreck's team; the car and the soldier near it are of team 1
		float percent, car, up; // friendly fire, the car's speed away, the wreck's up
		bool hurts = true;
		const char* damage = "40";
		bool major = false;
	} cases[] = {
		{"A's", "15", "5000", A, 0, 100, 25, 15},
		{"no one's", "15", "5000", Nobody, 0, 100, 25, 15},
		{"A's, dropped for the wreck's team", "15", "5000", A, 2, 100, 25, 15},
		{"team 1's own, friendly fire 0 %", "15", "5000", A, 1, 0, 25, 15, false},
		{"at most 9", "15", "9", A, 0, 100, 1.5f, 9},
		{"no force", "0", "5000", A, 0, 100, 0, 0},
		{"no damage, no blast", "15", "5000", A, 0, 100, 0, 0, false, "0"},
		{"a major actor's", "15", "5000", A, 0, 100, 25, 0, true, "40", true},
	};
	float soldier = 0;
	for (const auto& c : cases) {
		HangingRange range(c.force, c.most);
		range.explosive(c.damage, "12");
		range.world->setFriendlyFire({c.percent, c.percent, c.percent, c.percent});
		range.templates.find("jeep")->settings()["isMajorActor"] = c.major ? "1" : "0";
		const uint32_t bomb = range.hang(0, c.team);
		range.templates.find("jeep")->settings()["isMajorActor"] = "0";
		const uint32_t near = range.hang(6, 1), man = range.stand(range.b, -5);
		range.run(40); // both asleep by now
		range.world->setSoldierPosition(man, {-5, 199, 40});
		range.run(1);
		const float fell = range.position(man).y;
		range.world->applyDamage(bomb, 1000, c.by == A ? range.a : -1);
		const float lost[2] {100 - range.world->hitPoints(near), 100 - range.world->hitPoints(man)};
		const auto v = range.speeds({bomb, near});
		const float flew = range.position(man).y - fell;
		std::fprintf(stderr, "  %s: the car %.3f m/s away (%.1f lost), the wreck %.3f up, the soldier %.3f m in two ticks (%.1f lost)\n", c.what, v[1].x,
			lost[0], v[0].y, flew, lost[1]);
		CHECK(std::fabs(v[1].x - range.after(c.car)) < 0.005f && std::fabs(v[1].y) < 0.005f);
		CHECK(std::fabs(v[0].y - range.after(c.up)) < 0.005f && std::fabs(v[0].x) < 0.005f);
		CHECK(c.hurts ? lost[0] > 1 && lost[1] > 1 : lost[0] == 0 && lost[1] == 0);
		if (std::string(c.what) == "A's") soldier = flew;
		if (c.car > 0) {
			CHECK(soldier > 0 && std::fabs(flew - soldier) < 1e-4f);
		} else {
			CHECK(flew < 0);
		}
	}
}

// A chain: what the first wreck's blast pushes is pushed as the whole car it
// was, and its own blast pushes the next. The blast a wreck ends with is another
// one, with armor.wreckExplosionForce (+0x120, 0x00654655).
TEST(GameWorld_WrecksBlastPushesInAChain)
{
	{
		HangingRange range("15");
		range.explosive("150", "12");
		const uint32_t first = range.hang(0, 0), next = range.hang(6, 0), last = range.hang(14, 0);
		range.world->setHitPoints(next, 50);
		range.world->applyDamage(first, 1000, range.a);
		CHECK(range.wrecked == (std::vector<int64_t> {range.a, range.a}));
		const auto v = range.speeds({next, last});
		std::fprintf(stderr, "  the next car %.3f m/s, the last %.3f\n", v[0].x, v[1].x);
		CHECK(std::fabs(v[0].x - range.after(range.push(15, 16, 6))) < 0.005f);
		CHECK(std::fabs(v[1].x - range.after(range.push(15, 16, 8))) < 0.005f); // 14 m from the first
	}
	HangingRange range("15");
	world::ObjectTemplate* jeep = range.templates.find("jeep");
	jeep->settings()["armor.wreckHitPoints"] = "50";
	jeep->settings()["armor.timeToStayAsWreck"] = "1";
	jeep->settings()["armor.wreckExplosionDamage"] = "10";
	jeep->settings()["armor.wreckExplosionRadius"] = "12";
	jeep->settings()["armor.wreckExplosionMaterial"] = "69";
	jeep->settings()["armor.wreckExplosionForce"] = "30";
	const uint32_t bomb = range.hang(0, 0), near = range.hang(6, 0);
	range.world->applyDamage(bomb, 1000, range.a);
	const float firstSpeed = range.speeds({near})[0].x;
	float speed = 0, d = 0;
	for (int i = 0; i < 60 && range.objects.find(bomb); ++i) {
		d = range.position(near).x;
		range.run(1);
		speed = (range.position(near).x - d) * 30;
	}
	CHECK(!range.objects.find(bomb));
	const float gained = range.speeds({near})[0].x - speed;
	std::fprintf(stderr, "  the first blast %.3f m/s, the one the wreck ends with %.3f more at %.2f m\n", firstSpeed, gained, d);
	CHECK(std::fabs(firstSpeed - range.after(range.push(15, 16, 6))) < 0.005f);
	CHECK(std::fabs(gained - range.after(range.push(30, 16, d))) < 0.05f);
}

// What a blast pushes by (0x005a66e0), a wreck's or a round's: a wreck goes by
// armor.wreckExplosionForceMod / Max (0x00652090, 0x006520b0), though its hit
// points are spent, and someone in a seat isn't pushed (0x005a66f7), nor thrown
// by it once he gets out.
TEST(GameWorld_BlastPushesWrecksAndNobodySeated)
{
	const struct {
		const char* mod;
		const char* most;
		float push;
	} cases[] = {{"8", "5000", 12.5f}, {"1", "10", 1.5625f}, {"8", "60", 10}, {nullptr, nullptr, 1.5625f}}; // not 10000 / mass
	for (const bool round : {false, true}) {
		for (const auto& c : cases) {
			HangingRange range("15");
			range.explosive("150", "12");
			world::ObjectTemplate* jeep = range.templates.find("jeep");
			physics::CollisionMeshFile mesh = solidBoxMesh(1);
			mesh.geometries[0].subGeometries.push_back(mesh.geometries[0].subGeometries[0]); // the wreck's: the ray to it meets it first
			range.collisionTemplates.add("wreck_mesh", mesh);
			jeep->settings()["collisionMesh"] = "wreck_mesh";
			jeep->settings()["armor.dontUseWreck"] = "0";
			if (c.mod) jeep->settings()["armor.wreckExplosionForceMod"] = c.mod;
			if (c.most) jeep->settings()["armor.wreckExplosionForceMax"] = c.most;
			world::ObjectTemplate* same = range.templates.create("GenericProjectile", "same");
			same->components().push_back("DefaultDetonationComp");
			same->settings()["detonation.explosionDamage"] = "1";
			same->settings()["detonation.explosionRadius"] = "12";
			same->settings()["detonation.explosionForce"] = "15";
			same->settings()["detonation.explosionMaterial"] = "69";
			const uint32_t first = range.hang(0, 0), next = range.hang(6, 0);
			if (!round) range.world->setHitPoints(next, 50); // the first's blast wrecks it, and its own pushes the first back
			range.world->applyDamage(first, 1000, range.a);
			if (round) CHECK(range.world->detonate("same", {0, 200, 46}, range.a));
			const world::Vec3 v = range.speeds({first})[0];
			const float away = round ? -v.z : -v.x;
			std::fprintf(stderr, "  a wreck of mod %s, max %s by %s: %.3f m/s\n", c.mod ? c.mod : "-", c.most ? c.most : "-", round ? "a round" : "the next one's blast", away);
			CHECK(std::fabs(away - range.after(c.push)) < 0.005f);
		}
	}
	float out[2] {};
	for (const bool on : {false, true}) {
		HangingRange range(on ? "15" : "0");
		range.templates.find("jeep")->settings()["gravityModifier"] = "1";
		range.park({6, 1, 40}, 1, {range.b});
		range.world->applyDamage(range.car, 1000, range.a);
		CHECK(range.world->hitPoints(range.info(range.b).soldier) < 100);
		range.run(60);
		game::SoldierInput use;
		use.use = true;
		range.world->setInput(range.b, use);
		range.run(1);
		range.world->setInput(range.b, {});
		range.run(1);
		CHECK(range.info(range.b).vehicle == 0);
		const physics::Vec3 from = range.info(range.b).position;
		range.run(1);
		out[on] = range.info(range.b).position.x - from.x;
		std::fprintf(stderr, "  force %d: out of his seat he goes %.3f m in a tick\n", on ? 15 : 0, out[on]);
	}
	CHECK(std::fabs(out[1] - out[0]) < 1e-3f);
}

// The camera shake of a wreck's own blast (0x005a6e70): a tenth of a round's,
// whoever gave it, for it names no instigator (0x00654340, 0x005a70eb).
TEST(GameWorld_WrecksBlastShakes)
{
	const auto shake = [](const char* force, float distance, bool given, bool round = false, bool seated = false) {
		BurnRange range(0, false);
		range.explosive("300", "7");
		range.templates.find("jeep")->settings()["armor.explosionForce"] = force;
		world::ObjectTemplate* same = range.templates.create("GenericProjectile", "same");
		same->components().push_back("DefaultDetonationComp");
		same->settings()["detonation.explosionDamage"] = "300";
		same->settings()["detonation.explosionRadius"] = "7";
		same->settings()["detonation.explosionForce"] = force;
		same->settings()["detonation.explosionMaterial"] = "69";
		CHECK(range.world->spawnPlayer(2) != nullptr);
		const uint32_t ride = seated ? range.park({0, 1, 40 + distance}, 0, {}) : 0;
		range.world->setSoldierPosition(range.world->playerObject(), {seated ? 2.0f : 0.0f, 0, 40 + distance});
		game::SoldierInput use;
		use.use = seated;
		range.world->setPlayerInput(use);
		range.run(1);
		range.world->setPlayerInput({});
		range.run(1);
		CHECK(range.info(range.world->localPlayer()).vehicle == ride);
		range.world->takeCameraShake();
		if (round) {
			CHECK(range.world->detonate("same", {0, 1, 40}, range.a));
		} else {
			range.world->applyDamage(range.car, 1000, given ? range.a : -1);
		}
		const float amount = range.world->takeCameraShake();
		std::fprintf(stderr, "  %s, force %s at %g m%s: %.4f\n", round ? "a round" : given ? "A's wreck" : "no one's wreck", force, distance, seated ? ", seated" : "", amount);
		return amount;
	};
	const auto is = [](float amount, float expected) { return std::fabs(amount - expected) < 2e-3f; };
	CHECK(is(shake("15", 5, true), 0.22857f) && is(shake("15", 5, false), 0.22857f));
	CHECK(is(shake("15", 5, true, true), 2.28571f));
	CHECK(is(shake("15", 5, true, false, true), 0.04571f));
	CHECK(shake("15", 22, true) == 0 && shake("0", 5, true) == 0);
}

// What isn't a burn stays as it was, whoever hit last: this says nothing of
// 1.51, where a cause without a shooter may take him too.
TEST(GameWorld_OnlyABurnTakesTheLastShooter)
{
	for (const char* cause : {"nameless", "water", "upside down", "fall"}) {
		BurnRange range;
		const std::string what = cause;
		world::ObjectTemplate* jeep = range.templates.find("jeep");
		jeep->settings()["armor.criticalDamage"] = "0"; // no fire
		jeep->settings()["armor.waterLevel"] = "-0.3";
		jeep->settings()["armor.deepWaterLevel"] = "-0.7";
		jeep->settings()["armor.hpLostWhileInDeepWater"] = what == "water" ? "1000" : "0";
		jeep->settings()["armor.deepWaterDamageDelay"] = "0";
		jeep->settings()["armor.hpLostWhileUpSideDown"] = what == "upside down" ? "60" : "0"; // the second time
		if (what == "upside down" || what == "fall") {
			range.objects.remove(range.car);
			world::Object* o = range.objects.create(jeep, {0, what == "fall" ? 30.0f : 1.0f, 40}, {0, 0, what == "fall" ? 0.0f : 180.0f});
			o->setTeam(2);
			range.car = o->id();
			range.run(1);
		}
		range.blast(range.a);
		if (what == "nameless") range.world->applyDamage(range.car, 1000);
		if (what == "water") range.world->setWaterLevel(range.at().y + 5);
		if (what == "fall") range.world->setBodyVelocity(range.car, {0, -60, 0});
		int ticks = 0;
		for (; range.wrecked.empty() && ticks < 55; ++ticks) range.run(1);
		std::fprintf(stderr, "  %s: %zu destroyed in %d ticks by %lld\n", cause, range.wrecked.size(), ticks,
			range.wrecked.empty() ? -2LL : static_cast<long long>(range.wrecked[0]));
		CHECK(range.wrecked == std::vector<int64_t> {-1} && range.info(range.a).kills == 0);
	}
}

// fire.useDistanceCounter (0x005d5440, 0x005d4d80, 0x005b3e60): zoomed
// in, the launcher's range is the view's (999 m with nothing in the way),
// stepped by distanceStep and never under minimumDistance; its round goes
// off that far from its start. Not zoomed: no range, the round flies on.
TEST(GameWorld_AirburstDistance)
{
	for (const bool zoomed : {false, true}) {
		Range range;
		world::ObjectTemplate* launcher = range.templates.find("eu_ar_rifle");
		launcher->settings()["projectileTemplate"] = "rocket";
		launcher->settings()["velocity"] = "40";
		launcher->settings()["fire.useDistanceCounter"] = "1";
		launcher->settings()["fire.distanceStep"] = "2";
		launcher->settings()["fire.minimumDistance"] = "20";
		world::ObjectTemplate* rocket = range.templates.create("GenericProjectile", "rocket");
		rocket->settings()["gravityModifier"] = "0";
		rocket->settings()["timeToLive"] = "CRD_NONE/10/0/0";
		rocket->settings()["detonation.explosionDamage"] = "10";
		rocket->settings()["detonation.explosionRadius"] = "3";
		rocket->settings()["detonation.explosionMaterial"] = "0";
		CHECK(range.world->spawnPlayer(2) != nullptr);
		const int me = range.world->localPlayer();
		range.world->setZoomed(me, zoomed);
		game::SoldierInput input;
		input.aimPitch = 10;
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		CHECK(range.world->burstDistance(me) == (zoomed ? 999 : 0));
		range.world->stepBurstDistance(me, -1000);
		CHECK(range.world->burstDistance(me) == (zoomed ? 20 : 0));
		range.world->stepBurstDistance(me, 1);
		CHECK(range.world->burstDistance(me) == (zoomed ? 22 : 0));
		// The wheel's PINextItem / PIPrevItem (0x005d5440): a step each.
		input.itemStep = 1;
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		CHECK(range.world->burstDistance(me) == (zoomed ? 24 : 0));
		input.itemStep = -1;
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		input.itemStep = 0;
		CHECK(range.world->burstDistance(me) == (zoomed ? 22 : 0));
		input.fire = true;
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		input.fire = false;
		range.world->setPlayerInput(input);
		for (int i = 0; i < 15; ++i) {
			range.world->tick(1 / 30.0f);
		}
		CHECK(range.world->projectiles().size() == 1); // 20 m in half a second
		for (int i = 0; i < 10; ++i) {
			range.world->tick(1 / 30.0f);
		}
		CHECK(range.world->projectiles().size() == (zoomed ? 0u : 1u));
	}
}

// The gun sway (0x005e0da0) nudges the look of the server's own player
// only (its step 0x004ac660 calls the player's slot 0x3c, 0x005945b0, for
// its local player): a joined client's sway comes in the look it sends.
TEST(GameWorld_GunSwayOnlyOnTheServersPlayer)
{
	Range range;
	world::ObjectTemplate* rifle = range.templates.find("eu_ar_rifle");
	rifle->components().push_back("DefaultGunSwayComp");
	rifle->settings()["sway.gunSwayPitchSteps"] = "10";
	rifle->settings()["sway.gunSwayPitchFactor"] = "30";
	rifle->settings()["sway.gunSwayPitchMax"] = "1";
	const int joined = range.world->addPlayer("Client", 2, false);
	CHECK(range.world->spawnSoldier(joined));
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const int me = range.world->localPlayer();
	for (int i = 0; i < 10; ++i) {
		range.world->setInput(joined, {});
		range.world->setPlayerInput({});
		range.world->tick(1 / 30.0f);
	}
	std::fprintf(stderr, "  pitch: own %.3f, joined %.3f\n", range.world->aimPitchOf(me), range.world->aimPitchOf(joined));
	CHECK(std::fabs(range.world->aimPitchOf(me)) > 0.1f);
	CHECK(range.world->aimPitchOf(joined) == 0);
}

// A seated player's aim pitch is the sum of the mouse's changes
// (net::MoveInputState, +-57000 degrees), so a hostile client can send one
// far past a quarter turn. What aims along it takes the soldier's +-85
// first (game::soldierLookPitch; 0x005890a0): the airburst's view ray
// here, the pod launch, the wire's guidance and the weapon effects too.
TEST(GameWorld_HugeAimPitchAimsWithinTheSoldiersBound)
{
	CHECK(game::soldierLookPitch(50000) == 85.0f);
	CHECK(game::soldierLookPitch(-50000) == -85.0f);
	CHECK(game::soldierLookPitch(30) == 30.0f);
	CHECK(game::soldierLookPitch(std::nanf("")) == 0.0f);
	// Decoded from a stream of moves pulling up in a seat: it runs on,
	// and bounded it's the top of the look.
	net::MoveInputState state;
	state.seated = true;
	net::PlayerMove up;
	up.axes[static_cast<size_t>(net::kPIMouseLookY)] = -30000; // 1500 degrees a move
	float decoded = 0;
	for (int i = 0; i < 100; ++i) {
		decoded = net::soldierInputFromMove(up, state).aimPitch;
	}
	CHECK(decoded == 57000.0f);
	CHECK(game::soldierLookPitch(decoded) == 85.0f);

	Range range;
	world::ObjectTemplate* launcher = range.templates.find("eu_ar_rifle");
	launcher->settings()["fire.useDistanceCounter"] = "1";
	launcher->settings()["fire.minimumDistance"] = "20";
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const int me = range.world->localPlayer();
	range.world->setZoomed(me, true);
	game::SoldierInput input;
	input.aimPitch = 270; // a quarter turn down taken raw: the ground, a step off
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	CHECK(range.world->burstDistance(me) == 999); // bounded: 85 up, the open sky
}

// The ladder's camera (LadderContainerCamera: 0/1.5/-0.4 off the
// container, the mouse's yaw within -130..140 and the pitch within 60
// degrees of the ladder; 0x0059e730 pushes it on over the top).
TEST(GameWorld_LadderCamera)
{
	Range range;
	range.collisionTemplates.add("ladder_mesh",
		panelMesh({{-0.3f, 0, -0.05f}, {0.3f, 0, -0.05f}, {0.3f, 6, -0.05f}, {-0.3f, 6, -0.05f}},
			{{{0, 1, 2}, 0}, {{0, 2, 3}, 0}}));
	range.templates.registerType(8, "Ladder");
	world::ObjectTemplate* ladder = range.templates.create("Ladder", "ladder_5m_c");
	ladder->settings()["collisionMesh"] = "ladder_mesh";
	range.objects.create(ladder, {0, 0, 40});
	range.world->startRound();
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const int me = range.world->localPlayer();
	game::GameWorld::PlayerInfo info;
	range.world->playerInfo(me, info);
	range.world->setSoldierPosition(info.soldier, {0, 0, 39.5f});
	game::GameWorld::LadderView view;
	CHECK(!range.world->ladderView(me, view));
	game::SoldierInput climb;
	climb.aimPitch = 20;
	climb.throttle = 1;
	climb.turn = -info.yaw;
	bool on = false;
	for (int i = 0; i < 30 && !on; ++i) {
		range.world->setInput(me, climb);
		climb.turn = 0;
		range.world->tick(1 / 30.0f);
		on = range.world->onLadder(me);
	}
	CHECK(on);
	CHECK(range.world->ladderView(me, view));
	range.world->playerInfo(me, info);
	// 1.5 m over the container (the feet, a metre under the origin), 0.4 m
	// behind it along the ladder's facing (+z here).
	std::fprintf(stderr, "  camera %.2f/%.2f/%.2f, soldier %.2f/%.2f/%.2f, yaw %.1f\n", view.position.x, view.position.y,
		view.position.z, info.position.x, info.position.y, info.position.z, view.yaw);
	CHECK(std::fabs(view.position.y - (info.position.y + 1.5f)) < 0.05f);
	CHECK(std::fabs(view.pitch - 20) < 1e-4f);
	// The networked ladder (0x20000): its id (the first ladder, 1) and the
	// container's height over the bottom (0 here) over the 6 m length.
	CHECK(info.ladder == 1);
	CHECK(std::fabs(info.ladderPosition - info.position.y / 6.0f) < 0.02f);
	// The yaw: at most 250 degrees a second, within 140 to the right.
	climb.turn = 100;
	climb.throttle = 0;
	climb.aimPitch = 80;
	const float before = view.yaw;
	range.world->setInput(me, climb);
	range.world->tick(1 / 30.0f);
	range.world->ladderView(me, view);
	CHECK(std::fabs(std::remainder(view.yaw - before, 360.0f) - 250.0f / 30) < 0.01f);
	CHECK(view.pitch == 60);
	for (int i = 0; i < 30; ++i) {
		range.world->setInput(me, climb);
		range.world->tick(1 / 30.0f);
	}
	range.world->ladderView(me, view);
	CHECK(std::fabs(std::remainder(view.yaw - before, 360.0f) - 140) < 0.01f);
}

// An open seat's look (0x0058a6d0, 0x005890a0, 0x005c7cb0): the mouse
// turns the head up to 40 degrees, then the body within the seat's limits
// (seatLeftRotationLimit -90 / seatRightRotationLimit 90, the FAVs' open
// position); the seat has no camera, so the view is the seated soldier's
// own, along the seat plus the body's turn plus the twist.
TEST(GameWorld_OpenSeatLook)
{
	Range range;
	range.collisionTemplates.add("jeep_mesh", boxMesh(1));
	range.templates.registerType(20, "PlayerControlObject");
	range.templates.registerType(23, "Engine");
	range.templates.create("Engine", "jeep_engine")->settings()["engineType"] = "c_ETCar";
	world::ObjectTemplate* jeep = range.templates.create("PlayerControlObject", "jeep");
	range.addEntry(*jeep);
	makeMobile(*jeep, "jeep_mesh");
	jeep->settings()["seatInformation"] = "jeep 0/1/0 0/0/0";
	jeep->children().push_back({"jeep_engine", {}, {}});
	world::ObjectTemplate* open = range.templates.create("PlayerControlObject", "jeep_openPosition");
	open->settings()["seatInformation"] = "jeep_openPosition 0/1/-1 0/0/0";
	open->settings()["seatLeftRotationLimit"] = "-90";
	open->settings()["seatRightRotationLimit"] = "90";
	jeep->children().push_back({"jeep_openPosition", {0, 0, -1}, {}});
	const uint32_t car = range.objects.create(jeep, {0, 1, 3})->id();
	range.world->startRound();
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const int me = range.world->localPlayer();
	range.world->tick(1 / 30.0f);
	game::SoldierInput use;
	use.use = true;
	range.world->setPlayerInput(use);
	range.world->tick(1 / 30.0f);
	use = {};
	use.switchSeat = 2;
	range.world->setPlayerInput(use);
	range.world->tick(1 / 30.0f);
	game::GameWorld::PlayerInfo info;
	CHECK(range.world->playerInfo(me, info) && info.vehicle == car && info.seat == 1);
	const auto seats = range.world->vehicleSeats(car);
	CHECK(seats.size() == 2 && seats.size() == 2 && seats[1].leftLimit == -90 && seats[1].rightLimit == 90);
	game::GameWorld::LadderView view;
	CHECK(range.world->seatedSoldierView(me, view));
	const float ahead = view.yaw;
	const auto turnBy = [&](float degrees) {
		game::SoldierInput look;
		look.turn = degrees;
		range.world->setPlayerInput(look);
		range.world->tick(1 / 30.0f);
		range.world->seatedSoldierView(me, view);
		return std::remainder(view.yaw - ahead, 360.0f);
	};
	CHECK(std::fabs(turnBy(30) - 30) < 0.01f);  // the head
	CHECK(std::fabs(turnBy(30) - 70) < 0.01f);  // twist 40, the body 30
	CHECK(std::fabs(turnBy(100) - 130) < 0.01f); // the body at its 90
	CHECK(std::fabs(turnBy(-50) - 80) < 0.01f);  // the head alone back to -10, the body stays
	// What the soldier networkable carries seated (+0x25c, +0x278).
	CHECK(range.world->playerInfo(me, info) && std::fabs(info.seatBodyYaw - 90) < 0.01f
		&& std::fabs(info.seatTwist + 10) < 0.01f && info.ladder == 0);
	std::fprintf(stderr, "  open seat look ahead %.1f\n", ahead);
}

// The radar sources (0x00656550, the minimap's 0x00789f30 / 0x00791660):
// a sonar round of EU's lying 30 m from a PAC soldier: its expanding ring
// (radialRadar 0) passes him once a sweep; with showPlayers 0 never; the
// other team has no source.
TEST(GameWorld_RadarRingsPassEnemies)
{
	Range range;
	world::ObjectTemplate* sonar = range.templates.create("GenericProjectile", "sonar_projectile");
	sonar->settings()["ability.radarRadius"] = "40";
	sonar->settings()["ability.radialRadar"] = "0";
	sonar->settings()["collision.bouncing"] = "1";
	sonar->settings()["timeToLive"] = "CRD_NONE/9999/0/0";
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const int me = range.world->localPlayer();
	const int bot = range.world->addPlayer("Bot", 1, true);
	CHECK(range.world->spawnSoldier(bot));
	game::GameWorld::PlayerInfo info;
	range.world->playerInfo(bot, info);
	const physics::Vec3 at = info.position + physics::Vec3 {30, 0, 0};
	CHECK(range.world->launchProjectile("sonar_projectile", at + physics::Vec3 {0, 0.5f, 0}, {0, -1, 0}, me));
	range.world->tick(1 / 30.0f);
	CHECK(range.world->radarSources(2).size() == 1 && range.world->radarSources(1).empty());
	CHECK(range.world->radarSources(2)[0].radius == 40 && !range.world->radarSources(2)[0].radial);
	int seen = 0;
	for (int i = 0; i < 48; ++i) { // 1.6 s: a sweep (2 pi / 4 rad/s)
		range.world->setInput(bot, {});
		range.world->tick(1 / 30.0f);
		for (const auto& contact : range.world->radarContacts(2)) {
			seen += contact.player == bot && !contact.vehicle;
		}
	}
	std::fprintf(stderr, "  the ring passed the bot on %d ticks\n", seen);
	CHECK(seen >= 1 && seen <= 7);
	CHECK(range.world->radarContacts(1).empty());
	// The pure test: radial and expanding.
	game::GameWorld::RadarSource ring;
	ring.radius = 40;
	ring.radial = false;
	CHECK(game::GameWorld::radarPasses(ring, {20, 0, 0}, 3.14159f));
	CHECK(!game::GameWorld::radarPasses(ring, {30, 0, 0}, 3.14159f));
	CHECK(!game::GameWorld::radarPasses(ring, {50, 0, 0}, 6.28f));
	ring.radial = true;
	CHECK(game::GameWorld::radarPasses(ring, {10, 0, 0}, 1.5708f)); // the bearing atan2(x, z)
	CHECK(!game::GameWorld::radarPasses(ring, {0, 0, 10}, 1.5708f));
	// showPlayers 0 (unl_sonar's): no soldier.
	sonar->settings()["ability.showPlayers"] = "0";
	Range other;
	other.templates.create("GenericProjectile", "sonar2")->settings() = sonar->settings();
	CHECK(other.world->spawnPlayer(2) != nullptr);
	const int bot2 = other.world->addPlayer("Bot", 1, true);
	CHECK(other.world->spawnSoldier(bot2));
	other.world->playerInfo(bot2, info);
	CHECK(other.world->launchProjectile("sonar2", info.position + physics::Vec3 {30, 0.5f, 0}, {0, -1, 0},
		other.world->localPlayer()));
	seen = 0;
	for (int i = 0; i < 48; ++i) {
		other.world->tick(1 / 30.0f);
		seen += static_cast<int>(other.world->radarContacts(2).size());
	}
	CHECK(seen == 0);
}

// detonateDelay / dudMaterial (0x005b4ff0, 0x005b54e0): a rocket hitting
// within its delay goes without its blast; later it goes off.
TEST(GameWorld_DudsDontGoOff)
{
	Range range;
	world::ObjectTemplate* rocket = range.templates.create("GenericProjectile", "rifle_rocket");
	rocket->settings()["damage"] = "1";
	rocket->settings()["detonation.explosionDamage"] = "500";
	rocket->settings()["detonation.explosionRadius"] = "6";
	rocket->settings()["detonation.explosionMaterial"] = "45";
	rocket->settings()["detonateDelay"] = "0.5";
	rocket->settings()["dudMaterial"] = "30";
	rocket->settings()["timeToLive"] = "CRD_NONE/10/0/0";
	rocket->settings()["gravityModifier"] = "0";
	const int bot = range.world->addPlayer("Bot", 1, true);
	CHECK(range.world->spawnSoldier(bot));
	game::GameWorld::PlayerInfo info;
	range.world->playerInfo(bot, info);
	// Fired into the ground 2 m from the bot: hit at once, a dud.
	CHECK(range.world->launchProjectile("rifle_rocket", info.position + physics::Vec3 {2, 0, 0}, {0, -60, 0}));
	for (int i = 0; i < 10; ++i) {
		range.world->tick(1 / 30.0f);
	}
	range.world->playerInfo(bot, info);
	CHECK(info.alive && range.world->projectilesInFlight() == 0);
	// From 40 m up at 60 m/s (0.65 s): past the delay, it goes off.
	CHECK(range.world->launchProjectile("rifle_rocket", info.position + physics::Vec3 {2, 40, 0}, {0, -60, 0}));
	for (int i = 0; i < 40; ++i) {
		range.world->tick(1 / 30.0f);
	}
	range.world->playerInfo(bot, info);
	CHECK(!info.alive);
}

// The lock tones (0x00657ce0 from the lock box 0x007e5a10): tracking
// starts weaponHud.firstLockSound, locked stops it and starts
// secondLockSound, the lock lost stops both.
TEST(GameWorld_LockTones)
{
	Range range;
	range.templates.registerType(8, "SimpleObject");
	world::ObjectTemplate* launcher = range.templates.find("eu_ar_rifle");
	launcher->settings()["target.targetSystem"] = "TSHeatSeeking";
	launcher->settings()["target.maxDistance"] = "450";
	launcher->settings()["target.lockAngle"] = "10";
	launcher->settings()["target.lockDelay"] = "1.5";
	launcher->settings()["target.loseLockDelay"] = "0.35";
	launcher->settings()["weaponHud.firstLockSound"] = "TargetTrack";
	launcher->settings()["weaponHud.secondLockSound"] = "TargetLock";
	world::ObjectTemplate* jet = range.templates.create("SimpleObject", "jet");
	jet->children().push_back({"HeatObject", {}, {}});
	range.templates.create("SimpleObject", "HeatObject")->settings()["targetType"] = "TTHeat";
	CHECK(range.world->spawnPlayer(2) != nullptr);
	game::GameWorld::PlayerInfo me;
	range.world->playerInfo(range.world->localPlayer(), me);
	world::Object* enemy = range.objects.create(jet, {me.position.x, me.position.y + 1.6f, me.position.z + 60});
	enemy->setTeam(1);
	const auto said = [&] {
		std::string out;
		for (const auto& tone : range.world->takeLockTones()) {
			out += (tone.play ? "+" : "-") + tone.sound + " ";
		}
		return out;
	};
	range.world->tick(1 / 30.0f);
	CHECK(said() == "-TargetLock +TargetTrack ");
	for (int i = 0; i < 46; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(said() == "-TargetTrack +TargetLock ");
	game::SoldierInput turn;
	turn.turn = 90;
	range.world->setPlayerInput(turn);
	range.world->tick(1 / 30.0f);
	range.world->setPlayerInput({});
	for (int i = 0; i < 12; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(said() == "-TargetTrack -TargetLock ");
	for (int i = 0; i < 10; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(said().empty());
}

// ObjectTemplate.setCheckObstruction (executor 0x004e236e; the pod
// launchers' -1.5 2 1) and its five rays (0x005c2310): the middle one from
// 1.5 m behind the gun to 2 m ahead, then the four moved by the radius on
// its right and up axes; anything met (here the ground, or a parked box
// past the gun's own) refuses the trigger (0x005c50e0, 0x005c2ee0).
TEST(GameWorld_FireObstruction)
{
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	templates.registerType(1, "GenericFireArm");
	templates.registerType(2, "PlayerControlObject");
	templates.create("GenericFireArm", "pod_launcher");
	Console console;
	world::registerWorldConsoleMethods(console, templates, objects);
	std::string out;
	CHECK(console.execute("ObjectTemplate.activeSafe GenericFireArm pod_launcher", out) == ConsoleResult::Ok);
	CHECK(console.execute("ObjectTemplate.setCheckObstruction -1.5 2 1", out) == ConsoleResult::Ok);
	CHECK(templates.find("pod_launcher")->settings()["checkObstruction"] == "-1.5/2/1");

	io::FileManager files;
	physics::CollisionTemplateManager collisionTemplates;
	collisionTemplates.add("box_mesh", solidBoxMesh(1));
	world::ObjectTemplate* box = templates.create("PlayerControlObject", "box");
	makeMobile(*box, "box_mesh");
	const uint32_t parked = objects.create(box, {0, 1, 10})->id();
	game::GameWorld world(templates, objects);
	world.enablePhysics(files, collisionTemplates,
		{[](float, float) { return 0.0f; }, [](float, float, physics::Vec3& normal) {
			 normal = {0, 1, 0};
			 return 0.0f;
		 }});
	world.tick(1 / 30.0f); // the box's body
	const physics::Vec3 ahead {0, 0, 1}, right {1, 0, 0}, up {0, 1, 0};
	// Level at 1.5 m over flat ground, the sky clear: the lowest rays at 0.5 m.
	CHECK(!world.fireObstructed({0, 1.5f, 0}, ahead, right, up, -1.5f, 2, 1, 0));
	// At 0.8 m the lower corners' rays run under the ground.
	CHECK(world.fireObstructed({0, 0.8f, 0}, ahead, right, up, -1.5f, 2, 1, 0));
	// Aimed down: the middle ray meets the ground.
	CHECK(world.fireObstructed({0, 1.5f, 0}, {0, -1, 0}, right, {0, 0, 1}, -1.5f, 2, 1, 0));
	// A box 1.5 m ahead of the gun: met, unless it is the gun's own.
	CHECK(world.fireObstructed({0, 1.5f, 8.5f}, ahead, right, up, -1.5f, 2, 1, 0));
	CHECK(!world.fireObstructed({0, 1.5f, 8.5f}, ahead, right, up, -1.5f, 2, 1, parked));
}

// The close-to indications (0x0059a6c0, every 0.2 s on the server): an
// object whose Radio has closeToIndicationDist within that plus the
// player's radius (on the plane with indicationDistance2D) posts 2/0x3e
// with its closeToIndicationType once, its going 2/0x3f; the enemy Titan
// too (only a projectile's team is tested, 0x0059a8b0: an enemy mine
// counts for nothing, our own does); death posts 2/0x3f with -1.
TEST(GameWorld_CloseToIndication)
{
	Range range;
	range.templates.registerType(6, "SimpleObject");
	world::ObjectTemplate* titan = range.templates.create("SimpleObject", "eu_titan");
	titan->settings()["Radio.closeToIndicationDist"] = "250";
	titan->settings()["Radio.closeToIndicationType"] = "1";
	titan->settings()["Radio.indicationDistance2D"] = "1";
	const int me = range.world->addPlayer("Me", 2, false);
	CHECK(range.world->spawnSoldier(me));
	game::GameWorld::PlayerInfo info;
	range.world->playerInfo(me, info);
	// 150 m off and 100 m up: gathered (180 m, within the radius + 200)
	// and within 250 m on the plane.
	world::Object* ours = range.objects.create(titan, {info.position.x + 150, info.position.y + 100, info.position.z});
	ours->setTeam(2);
	world::Object* theirs = range.objects.create(titan, {info.position.x - 600, info.position.y, info.position.z});
	theirs->setTeam(1);
	const auto run = [&](float seconds) {
		std::vector<game::GameWorld::CloseToEvent> all;
		for (float t = 0; t < seconds; t += 1 / 30.0f) {
			range.world->tick(1 / 30.0f);
			for (const auto& e : range.world->takeCloseToEvents(me)) {
				all.push_back(e);
			}
		}
		return all;
	};
	auto events = run(0.5f);
	CHECK(events.size() == 1 && events[0].type == 1 && events[0].enter);
	CHECK(run(1).empty()); // still in: nothing more
	// Ours out of range: the type's last one goes (and nothing is left in
	// range at all: 0x0059a5f0's type -1).
	ours->setPosition({info.position.x + 600, info.position.y, info.position.z});
	events = run(0.5f);
	CHECK(events.size() == 1 && !events[0].enter && events[0].type == -1);
	// The enemy Titan alone in range (the APC riders' pod range near it).
	theirs->setPosition({info.position.x - 100, info.position.y, info.position.z});
	events = run(0.5f);
	CHECK(events.size() == 1 && events[0].type == 1 && events[0].enter);
	theirs->setPosition({info.position.x - 600, info.position.y, info.position.z});
	events = run(0.5f);
	CHECK(events.size() == 1 && !events[0].enter && events[0].type == -1);
	// Mines (projectiles, type 0, 25 m): the enemy's is not shown, ours is.
	world::ObjectTemplate* mine = range.templates.create("GenericProjectile", "mine");
	mine->settings()["Radio.closeToIndicationDist"] = "25";
	mine->settings()["Radio.indicationDistance2D"] = "1"; // wherever it settles
	world::Object* enemyMine = range.objects.create(mine, {info.position.x + 10, info.position.y, info.position.z});
	enemyMine->setTeam(1);
	CHECK(run(0.5f).empty());
	enemyMine->setTeam(2);
	events = run(0.5f);
	CHECK(events.size() == 1 && events[0].type == 0 && events[0].enter);
	enemyMine->setPosition({info.position.x + 900, info.position.y, info.position.z});
	CHECK(run(0.5f).size() == 1);
	// Two of type 1 in (each new one posts its 0x3e), one going: no leave
	// while the other stays.
	ours->setPosition({info.position.x + 100, info.position.y, info.position.z});
	world::Object* second = range.objects.create(titan, {info.position.x, info.position.y, info.position.z + 120});
	second->setTeam(2);
	events = run(0.5f);
	CHECK(events.size() == 2 && events[0].enter && events[1].enter && events[0].type == 1);
	second->setPosition({info.position.x, info.position.y, info.position.z + 900});
	CHECK(run(0.5f).empty());
	// Death: the list cleared with type -1.
	range.world->setHitPoints(info.soldier, 0);
	events = run(0.5f);
	CHECK(events.size() == 1 && !events[0].enter && events[0].type == -1);
}

// The bots' unlocks (AIDLL 0x100efce0 / 0x100f04a0 -> BF2142.exe's AI
// player adaptor slot 40, 0x008a5b90): the levels one over the best
// living human's owned mask for a kit of the same unlockIndex (at most
// 4); then two of the UB_First / UB_Second containers below those levels
// at random chosen and owned, the anti-air one kept aside (no air
// vehicle: not taken), UB_Player level 0 owned, a squad leader's one
// UB_SquadLeader container.
TEST(GameWorld_BotUnlocks)
{
	Range range;
	range.templates.registerType(6, "Kit");
	range.templates.registerType(7, "ItemContainer");
	for (const char* team : {"EU", "Pac"}) {
		world::ObjectTemplate* kit = range.templates.create("Kit", std::string(team) + "_Assault");
		kit->settings()["unlockIndex"] = "1";
		kit->children().push_back({"eu_ar_rifle", {}, {}});
		const auto add = [&](const std::string& name, const char* branch, int level, const char* item) {
			world::ObjectTemplate* c = range.templates.create("ItemContainer", name);
			if (branch) {
				c->settings()["unlockBranch"] = branch;
			}
			c->settings()["unlockLevel"] = std::to_string(level);
			c->children().push_back({item, {}, {}});
			kit->children().push_back({name, {}, {}});
		};
		const std::string base = std::string("Unlock") + team + "_Assault";
		for (int level = 0; level < 4; ++level) {
			add(base + "Light" + std::to_string(level), nullptr, level, "eu_ar_rifle");
		}
		add(base + "Medic0", "UB_Second", 0, "eu_ar_rifle");
		add(base + "Medic1", "UB_Second", 1, "aa_gun");
		add(base + "Player0", "UB_Player", 0, "eu_ar_rifle");
		add(base + "SquadLeader0", "UB_SquadLeader", 0, "eu_ar_rifle");
	}
	world::ObjectTemplate* aa = range.templates.create("GenericFireArm", "aa_gun");
	aa->settings()["aiTemplate"] = "eu_aa";
	// An item without an aiTemplate leaves its container out (0x008a57b0).
	range.templates.create("GenericFireArm", "eu_ar_rifle")->settings()["aiTemplate"] = "eu_ar_rifle";
	const auto antiAir = [](const std::string& ai) { return ai == "eu_aa"; };
	// A human of the other team owns every unlock (every human does), each
	// level of each branch (Light0..3 mask 15, Medic0..1 mask 3, Player0 and
	// SquadLeader0 mask 1), whatever his recorded list: the bot's levels are
	// 4, 4, 2, 2, so the anti-air Medic1 is offered (kept aside: no air).
	const int human = range.world->addPlayer("Human", 1, false);
	range.world->setOwnedUnlocks(human, {"UnlockPac_AssaultLight0"});
	CHECK(range.world->spawnSoldier(human));
	const int bot = range.world->addPlayer("Bot", 2, true);
	range.world->setKit(bot, "EU_Assault", "us_light_soldier");
	const std::array<int, 4> levels = range.world->chooseBotUnlocks(bot, antiAir);
	CHECK(levels[0] == 4 && levels[1] == 4 && levels[2] == 2 && levels[3] == 2);
	std::vector<std::string> chosen = range.world->unlocksOf(bot);
	const std::vector<std::string> owned = range.world->unlocksOf(bot, true);
	std::fprintf(stderr, "  levels %d %d %d %d; chosen %s, %s\n", levels[0], levels[1], levels[2], levels[3],
		chosen.size() > 0 ? chosen[0].c_str() : "-", chosen.size() > 1 ? chosen[1].c_str() : "-");
	CHECK(chosen.size() == 2 && chosen[0] != chosen[1]);
	for (const std::string& c : chosen) {
		CHECK(c != "UnlockEU_AssaultMedic1" && c.find("SquadLeader") == std::string::npos);
	}
	CHECK(std::find(owned.begin(), owned.end(), "UnlockEU_AssaultPlayer0") != owned.end());
	CHECK(std::find(chosen.begin(), chosen.end(), "UnlockEU_AssaultPlayer0") == chosen.end());
	// No living human: level 1 each (only level 0 containers); a squad
	// leader also takes its squad leader container.
	range.world->setHitPoints(range.world->playerList()[0].soldier, 0);
	CHECK(range.world->joinSquad(bot, range.world->openSquad(2)));
	const std::array<int, 4> alone = range.world->chooseBotUnlocks(bot, antiAir);
	CHECK(alone[0] == 1 && alone[1] == 1 && alone[3] == 1);
	chosen = range.world->unlocksOf(bot);
	CHECK(std::find(chosen.begin(), chosen.end(), "UnlockEU_AssaultSquadLeader0") != chosen.end());
	CHECK(chosen.size() == 3); // Light0, Medic0 and the leader's
}

// The entry search's team test (0x005a98e0): an enemy's empty vehicle may
// be taken unless its template is lockToTeam (+0x350, the heavy IFV's);
// a neutral one always.
TEST(GameWorld_LockToTeamKeepsAnEnemysEmptyVehicleShut)
{
	struct Case {
		int team;
		bool locked;
		bool enters;
	};
	for (const Case c : {Case {1, false, true}, Case {1, true, false}, Case {0, true, true}, Case {2, true, true}}) {
		ExitRange range;
		range.jeep->settings()["hasRestrictedExit"] = "0";
		range.jeep->settings()["lockToTeam"] = c.locked ? "1" : "0";
		world::Object* jeep = range.objects.create(range.jeep, {0, 1, 3});
		jeep->setTeam(c.team);
		range.id = jeep->id();
		CHECK(range.world->spawnPlayer(2) != nullptr);
		range.world->tick(1 / 30.0f);
		CHECK(range.world->vehicleInReach(range.world->localPlayer()) == c.enters);
		range.use();
		CHECK((range.me().vehicle == range.id) == c.enters);
	}
}

// crewKitIndex (the enter 0x005cdd60 -> 0x0056cf50): the seat's index is
// the kit's geometry while its wearer sits there; the exit (0x00587540)
// puts the default back.
TEST(GameWorld_CrewKitIndexWhileSeated)
{
	ExitRange range;
	range.jeep->settings()["hasRestrictedExit"] = "0";
	range.jeep->settings()["crewKitIndex"] = "12";
	range.templates.registerType(25, "Kit");
	range.templates.create("Kit", "crew_kit");
	range.id = range.objects.create(range.jeep, {0, 1, 3})->id();
	const int crew = range.world->addPlayer("Crew", 2, false);
	range.world->setKit(crew, "crew_kit", "us_light_soldier");
	CHECK(range.world->spawnSoldier(crew));
	range.world->tick(1 / 30.0f);
	const auto info = [&] {
		game::GameWorld::PlayerInfo i;
		range.world->playerInfo(crew, i);
		return i;
	};
	const auto use = [&] {
		game::SoldierInput press;
		press.use = true;
		range.world->setInput(crew, press);
		range.world->tick(1 / 30.0f);
		range.world->setInput(crew, {});
		range.world->tick(1 / 30.0f);
	};
	const uint32_t kit = info().kit;
	CHECK(kit != 0);
	CHECK(range.world->kitGeometry(kit) == -1);
	use();
	CHECK(info().vehicle == range.id);
	CHECK(range.world->kitGeometry(kit) == 12);
	use();
	CHECK(info().vehicle == 0);
	CHECK(range.world->kitGeometry(kit) == -1);
}

// A PlayerControlObject's radius takes its boundingRadiusModifierWhenOccupied
// (slot 0x94 = 0x005c6be0 in 0x006f6b90); isSleeping (0x005f6ba0) puts its
// node to sleep from the start.
TEST(GameWorld_RadiusModifierAndSleepingStart)
{
	float radius[2] = {};
	for (int on = 0; on < 2; ++on) {
		ExitRange range;
		if (on) {
			range.jeep->settings()["boundingRadiusModifierWhenOccupied"] = "2";
			range.jeep->settings()["isSleeping"] = "1";
		}
		range.id = range.objects.create(range.jeep, {0, 1, 3})->id();
		range.world->tick(1 / 30.0f);
		radius[on] = range.world->objectRadius(range.id);
		CHECK(range.world->bodyAsleep(range.id) == (on == 1));
	}
	std::fprintf(stderr, "  radius %.3f, with the modifier %.3f\n", radius[0], radius[1]);
	CHECK(radius[0] > 1 && std::fabs(radius[1] - radius[0] - 2) < 1e-4f);
}

// The spawners' game events (0x005ad470): activateOnEvent holds a spawner
// off from the round's reset until its event, deActivateOnEvent switches
// one off; other events leave them be.
TEST(GameWorld_SpawnerGameEvents)
{
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	templates.registerType(2, "ObjectSpawner");
	world::ObjectTemplate* t = templates.create("ObjectSpawner", "pods");
	world::Object* object = objects.create(t, {});
	game::SpawnerSettings on;
	on.activateOnEvent = 1;
	game::SpawnerSettings off;
	off.deActivateOnEvent = 1;
	game::ObjectSpawner pods(*object, on), favs(*object, off);
	game::Random random;
	pods.reset(random);
	favs.reset(random);
	CHECK(!pods.active() && favs.active());
	pods.gameEvent(2);
	favs.gameEvent(2);
	CHECK(!pods.active() && favs.active());
	pods.gameEvent(1);
	favs.gameEvent(1);
	CHECK(pods.active() && !favs.active());
	t->settings()["deActivateOnEvent"] = "3";
	CHECK(game::SpawnerSettings::fromTemplate(*t).deActivateOnEvent == 3);
}

// A destroyed armoured object whose Radio has destroyedGameEvent 1
// (0x00654120 -> message 0x18 -> 0x0063c6a0) switches on the round's
// activateOnEvent 1 spawners.
TEST(GameWorld_DestroyedGameEventReachesTheSpawners)
{
	ExitRange range;
	range.templates.registerType(22, "ObjectSpawner");
	world::ObjectTemplate* spawner = range.templates.create("ObjectSpawner", "apc_pods_spawner");
	spawner->settings()["activateOnEvent"] = "1";
	range.objects.create(spawner, {50, 0, 50});
	range.jeep->settings()["armor.maxHitPoints"] = "100";
	range.jeep->settings()["Radio.destroyedGameEvent"] = "1";
	range.id = range.objects.create(range.jeep, {0, 1, 3})->id();
	range.world->startRound();
	range.world->tick(1 / 30.0f);
	CHECK(range.world->spawners().size() == 1 && !range.world->spawners()[0]->active());
	range.world->applyDamage(range.id, 1000); // the game logic's damage: a wreck (0x00654120)
	range.world->tick(1 / 30.0f);
	CHECK(range.world->spawners()[0]->active());
}

// posesParts: the renderer asks partBone / partPose for a vehicle's parts,
// not for scenery's (LevelRenderer::collectParts).
TEST(GameWorld_PosesPartsOnlyForPoseableObjects)
{
	ExitRange range;
	range.id = range.objects.create(range.jeep, {0, 1, 3})->id();
	const uint32_t rock = range.objects.create(range.templates.create("SimpleObject", "rock"), {20, 0, 20})->id();
	range.world->tick(1 / 30.0f);
	CHECK(range.world->posesParts(range.id));
	CHECK(!range.world->posesParts(rock));
	CHECK(!range.world->posesParts(0));
}

// toggleMouseLook (0x00611c80): the seat's camera turns on the mouse only
// while PIMouseLook is held, and springs back by 0.75 a tick without it.
TEST(GameWorld_ToggleMouseLookCamera)
{
	ExitRange range;
	range.jeep->settings()["hasRestrictedExit"] = "0";
	range.templates.registerType(23, "Camera");
	world::ObjectTemplate* camera = range.templates.create("Camera", "jeep_camera");
	camera->settings()["inputToYaw"] = "PIMouseLookX";
	camera->settings()["inputToPitch"] = "PIMouseLookY";
	camera->settings()["minRotation"] = "-90/-20/0";
	camera->settings()["maxRotation"] = "90/20/0";
	camera->settings()["maxSpeed"] = "90/90/0";
	camera->settings()["acceleration"] = "5000/5000/0";
	camera->settings()["toggleMouseLook"] = "1";
	range.jeep->children().push_back({"jeep_camera", {0, 1, 0}, {}});
	range.id = range.objects.create(range.jeep, {0, 1, 3})->id();
	CHECK(range.world->spawnPlayer(2) != nullptr);
	range.world->tick(1 / 30.0f);
	range.use();
	CHECK(range.me().vehicle == range.id);
	const auto yaw = [&] {
		world::Vec3 offset, rotation;
		return range.world->partPose(range.id, "jeep_camera", offset, rotation) ? rotation.x : -1000.0f;
	};
	game::SoldierInput look;
	look.turn = 5; // a full PIMouseLookX a tick
	for (int i = 0; i < 10; ++i) {
		range.world->setPlayerInput(look);
		range.world->tick(1 / 30.0f);
	}
	CHECK(std::fabs(yaw()) < 1e-4f);
	look.mouseLook = true;
	for (int i = 0; i < 10; ++i) {
		range.world->setPlayerInput(look);
		range.world->tick(1 / 30.0f);
	}
	const float turned = yaw();
	look.mouseLook = false;
	look.turn = 0;
	range.world->setPlayerInput(look);
	range.world->tick(1 / 30.0f);
	const float back = yaw();
	std::fprintf(stderr, "  free look %.2f, a tick after letting go %.2f\n", turned, back);
	CHECK(turned > 10);
	CHECK(std::fabs(back - turned * 0.75f) < 1e-3f);
}

// automaticYawStabilization (0x00564eb0): a gun on the driver's turret
// keeps the hull's heading while the turret turns.
TEST(GameWorld_AutomaticYawStabilization)
{
	ExitRange range;
	range.jeep->settings()["hasRestrictedExit"] = "0";
	range.jeep->settings()["seatInformation"] = "jeep 0/0.5/0 0/0/0";
	range.templates.registerType(24, "RotationalBundle");
	world::ObjectTemplate* turret = range.templates.create("RotationalBundle", "jeep_turret");
	turret->settings()["inputToYaw"] = "PIMouseLookX";
	range.jeep->children().push_back({"jeep_turret", {0, 1, 0}, {}});
	world::ObjectTemplate* cupola = range.templates.create("PlayerControlObject", "jeep_cupola");
	cupola->settings()["seatInformation"] = "jeep_cupola 0.5/1.5/-0.5 0/0/0";
	turret->children().push_back({"jeep_cupola", {0.5f, 0.5f, -0.5f}, {}});
	world::ObjectTemplate* mount = range.templates.create("RotationalBundle", "jeep_cupola_mount");
	mount->settings()["inputToYaw"] = "PIMouseLookX";
	mount->settings()["automaticYawStabilization"] = "1";
	cupola->children().push_back({"jeep_cupola_mount", {}, {}});
	range.id = range.objects.create(range.jeep, {0, 1, 3})->id();
	CHECK(range.world->spawnPlayer(2) != nullptr);
	range.world->tick(1 / 30.0f);
	range.use();
	CHECK(range.me().vehicle == range.id && range.me().seat == 0);
	const auto seats = range.world->vehicleSeats(range.id);
	int gunner = -1;
	for (size_t i = 0; i < seats.size(); ++i) {
		gunner = seats[i].name == "jeep_cupola" ? static_cast<int>(i) : gunner;
	}
	CHECK(gunner > 0);
	game::SoldierInput look;
	look.turn = 3;
	for (int i = 0; i < 10; ++i) {
		range.world->setPlayerInput(look);
		range.world->tick(1 / 30.0f);
	}
	float turretYaw = 0, cupolaYaw = 0;
	CHECK(range.world->seatYaw(range.id, 0, turretYaw) && range.world->seatYaw(range.id, gunner, cupolaYaw));
	std::fprintf(stderr, "  turret %.2f, cupola %.2f\n", turretYaw, cupolaYaw);
	CHECK(turretYaw > 20);
	CHECK(std::fabs(cupolaYaw + turretYaw) < 1e-3f);
}

// The heavy IFV's shield cells (0x00654d80): armoured children with
// mirrorParentDamageLevel follow the hull's damage level every 0.1 s; at
// none left they are wrecks and their onDestroyEvent (56,
// VehicleShieldDestroyed) goes; the HUD's cells (hudRepairCellNo,
// 0x007a1e50) show which stand.
TEST(GameWorld_ShieldCellsMirrorTheHull)
{
	ExitRange range;
	range.jeep->settings()["armor.maxHitPoints"] = "1000";
	range.jeep->settings()["armor.hitPoints"] = "1000";
	range.templates.registerType(26, "SupplyObject");
	world::ObjectTemplate* cell = range.templates.create("SupplyObject", "jeep_shield_generator");
	cell->components().push_back("Armor");
	cell->settings()["armor.maxHitPoints"] = "110";
	cell->settings()["armor.hitPoints"] = "110";
	cell->settings()["armor.mirrorParentDamageLevel"] = "1";
	cell->settings()["armor.hudRepairCellNo"] = "1";
	cell->settings()["Python.onDestroyEvent"] = "56";
	range.jeep->children().push_back({"jeep_shield_generator", {1, 0, 0}, {}});
	range.jeep->children().push_back({"jeep_shield_generator", {-1, 0, 0}, {}});
	range.id = range.objects.create(range.jeep, {0, 1, 3})->id();
	range.world->tick(1 / 30.0f);
	const auto cells = range.world->repairCells(range.id);
	CHECK(cells.size() == 2 && cells[0] && cells[1]);
	range.world->setHitPoints(range.id, 500);
	for (int i = 0; i < 9; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.count("VehicleShieldDestroyed") == 0);
	range.world->applyDamage(range.id, 1000);
	for (int i = 0; i < 9; ++i) {
		range.world->tick(1 / 30.0f);
	}
	const auto down = range.world->repairCells(range.id);
	CHECK(down.size() == 2 && !down[0] && !down[1]);
	CHECK(range.count("VehicleShieldDestroyed") == 2);
}

// The detonation component's update waits for armingDelay (0x005b3e60
// calls 0x005e9f60 only past the template's +0x2fc ticks): an
// anti-personnel mine armed after 5 s spares an enemy standing at it
// until then (the shipped one arms after 4).
TEST(GameWorld_MinesArmBeforeTheyTrigger)
{
	Range range;
	world::ObjectTemplate* mine = nullptr;
	giveGadget(range, "unl_mine_antipersonnel", mine);
	mine->settings()["detonation.explosionDamage"] = "200";
	mine->settings()["detonation.explosionRadius"] = "8";
	mine->settings()["detonation.triggerRadius"] = "3";
	mine->settings()["detonation.triggerType"] = "MTYPco";
	mine->settings()["detonation.triggerAngle"] = "30";
	mine->settings()["detonation.explosionMaterial"] = "50";
	mine->settings()["armingDelay"] = "5";
	CHECK(range.world->spawnPlayer(2) != nullptr);
	throwGadget(range); // about 1.1 s
	CHECK(range.world->projectilesInFlight() == 1);
	for (int i = 0; i < 60 && !range.world->projectiles().front().resting; ++i) {
		range.world->tick(1 / 30.0f); // lying still: its facing is its frame
	}
	CHECK(range.world->projectiles().front().resting);
	const float age = range.world->projectiles().front().age;
	const int bot = range.world->addPlayer("Bot", 1, true);
	CHECK(range.world->spawnSoldier(bot));
	game::GameWorld::PlayerInfo info, me;
	range.world->playerInfo(bot, info);
	range.world->playerInfo(range.world->localPlayer(), me);
	// 1.5 m in front of where it lies (it faces the thrower's +z).
	const physics::Vec3 at = range.world->projectiles().front().position;
	range.world->setSoldierPosition(info.soldier, {at.x, me.position.y, at.z + 1.5f});
	while (range.world->projectilesInFlight() == 1 && range.world->projectiles().front().age < 4.9f) {
		range.world->tick(1 / 30.0f);
	}
	range.world->playerInfo(bot, info);
	CHECK(info.alive && range.world->projectilesInFlight() == 1);
	if (range.world->projectilesInFlight() == 1) {
		std::fprintf(stderr, "  lying from %.2f s, still there at %.2f s\n", age, range.world->projectiles().front().age);
	}
	int waited = 0;
	for (; waited < 150 && range.world->projectilesInFlight() == 1; ++waited) { // past 5 s: armed, and a trigger test since
		range.world->tick(1 / 30.0f);
	}
	std::fprintf(stderr, "  went off %d ticks after 4.9 s\n", waited);
	CHECK(waited >= 3 && waited <= 12); // armed at 5 s, its test 0.25 s on
	range.world->playerInfo(bot, info);
	CHECK(!info.alive && range.world->projectilesInFlight() == 0);
}

// detonation.detonateDistanceToTarget (0x005e9f60, the IFV's mine 3): a
// magnet round goes off as soon as its target lies nearer than that at a
// trigger test, short of it. Without one it never goes off at the bait (the
// two never collide; GameWorld_MotionMineBait).
TEST(GameWorld_ProximityFuseOnTheTarget)
{
	for (const bool fused : {false, true}) {
		Range range;
		range.templates.registerType(8, "TargetObject");
		world::ObjectTemplate* mine = range.templates.create("GenericProjectile", "ifv_mine");
		mine->settings()["seek.targetType"] = "TTMagnet";
		mine->settings()["seek.maxDistLock"] = "50";
		mine->settings()["armingDelay"] = "0.2";
		mine->settings()["acceleration"] = "60";
		mine->settings()["deAcceleration"] = "50";
		mine->settings()["maxSpeed"] = "3";
		mine->settings()["follow.magneticBehaviour"] = "1";
		mine->settings()["gravityModifier"] = "0";
		mine->settings()["timeToLive"] = "CRD_NONE/9999/0/0";
		mine->settings()["detonation.explosionDamage"] = "10";
		mine->settings()["detonation.explosionRadius"] = "1";
		if (fused) {
			mine->settings()["detonation.detonateDistanceToTarget"] = "3";
		}
		world::ObjectTemplate* target = range.templates.create("TargetObject", "MagneticBait");
		target->settings()["targetType"] = "TTMagnet";
		target->settings()["overrideArmingSpeed"] = "1";
		world::ObjectTemplate* bait = range.templates.create("GenericProjectile", "bait_stationary");
		bait->settings()["gravityModifier"] = "0";
		bait->settings()["timeToLive"] = "CRD_NONE/9999/0/0";
		bait->children().push_back({"MagneticBait", {}, {}});
		CHECK(range.world->spawnPlayer(2) != nullptr);
		const int bot = range.world->addPlayer("Bot", 1, true);
		CHECK(range.world->spawnSoldier(bot));
		CHECK(range.world->launchProjectile("ifv_mine", {0, 3, 0}, {0, 0, 0}, range.world->localPlayer()));
		CHECK(range.world->launchProjectile("bait_stationary", {0, 3, 10}, {0, 0, 0}, bot));
		float last = -1;
		bool wentOff = false;
		for (int i = 0; i < 300; ++i) {
			const game::Projectile* round = nullptr;
			for (const auto& p : range.world->projectiles()) {
				if (p.alive && p.settings && p.settings->name == "ifv_mine") {
					round = &p;
				}
			}
			if (!round) {
				wentOff = true;
				break;
			}
			last = 10 - round->position.z;
			range.world->tick(1 / 30.0f);
		}
		std::fprintf(stderr, "  %s: %s %.2f m short of the bait\n", fused ? "fused" : "unfused", wentOff ? "went off" : "still flying", last);
		CHECK(fused ? wentOff && last > 1.5f && last < 3.2f : !wentOff);
	}
}

// target.notifyProjectileOnLostTarget (0x005e1b30 with 0x005e1ee0): the
// lock's loss frees the last round fired (its target none, relock armed);
// without it the round keeps chasing.
TEST(GameWorld_LockLossFreesTheRound)
{
	for (const bool notify : {false, true}) {
		Range range;
		range.templates.registerType(8, "SimpleObject");
		world::ObjectTemplate* launcher = range.templates.find("eu_ar_rifle");
		launcher->settings()["target.targetSystem"] = "TSHeatSeeking";
		launcher->settings()["target.maxDistance"] = "450";
		launcher->settings()["target.lockAngle"] = "20";
		launcher->settings()["target.lockDelay"] = "0.2";
		launcher->settings()["target.loseLockDelay"] = "0.1";
		if (notify) {
			launcher->settings()["target.notifyProjectileOnLostTarget"] = "1";
		}
		launcher->settings()["projectileTemplate"] = "heat_missile";
		launcher->settings()["velocity"] = "20";
		world::ObjectTemplate* missile = range.templates.create("GenericProjectile", "heat_missile");
		missile->settings()["gravityModifier"] = "0";
		missile->settings()["timeToLive"] = "CRD_NONE/10/0/0";
		missile->settings()["seek.targetType"] = "TTHeat";
		missile->settings()["seek.reLockTime"] = "9999";
		missile->settings()["seek.maxAngleLock"] = "60";
		world::ObjectTemplate* jet = range.templates.create("SimpleObject", "jet");
		jet->children().push_back({"HeatObject", {}, {}});
		range.templates.create("SimpleObject", "HeatObject")->settings()["targetType"] = "TTHeat";
		CHECK(range.world->spawnPlayer(2) != nullptr);
		game::GameWorld::PlayerInfo me;
		range.world->playerInfo(range.world->localPlayer(), me);
		world::Object* enemy = range.objects.create(jet, {me.position.x, me.position.y + 1.6f, me.position.z + 150});
		enemy->setTeam(1);
		for (int i = 0; i < 10; ++i) {
			range.world->tick(1 / 30.0f);
		}
		CHECK(range.world->weaponLock(range.world->localPlayer()).state == 2);
		game::SoldierInput input;
		input.fire = true;
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		CHECK(range.world->projectiles().size() == 1 && range.world->projectiles().front().lockedOn == enemy->id());
		input = {};
		input.turn = 90; // away: the lock goes after loseLockDelay
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		range.world->setPlayerInput({});
		for (int i = 0; i < 10; ++i) {
			range.world->tick(1 / 30.0f);
		}
		CHECK(range.world->weaponLock(range.world->localPlayer()).state == 0);
		CHECK(!range.world->projectiles().empty());
		if (!range.world->projectiles().empty()) {
			const game::Projectile& round = range.world->projectiles().front();
			CHECK(notify ? round.lockedOn == 0 : round.lockedOn == enemy->id());
		}
	}
}

// seek.directionBonus (0x004cf290): with the AA missiles' 0.8 a round
// takes the target ahead of it over a nearer one off its heading; with 0
// the nearest.
TEST(GameWorld_DirectionBonusPrefersTheTargetAhead)
{
	for (const bool bonus : {false, true}) {
		Range range;
		range.templates.registerType(8, "SimpleObject");
		world::ObjectTemplate* missile = range.templates.create("GenericProjectile", "aa_missile");
		missile->settings()["gravityModifier"] = "0";
		missile->settings()["timeToLive"] = "CRD_NONE/10/0/0";
		missile->settings()["seek.targetType"] = "TTHeat";
		missile->settings()["seek.maxAngleLock"] = "40";
		if (bonus) {
			missile->settings()["seek.directionBonus"] = "0.8";
		}
		world::ObjectTemplate* jet = range.templates.create("SimpleObject", "jet");
		jet->children().push_back({"HeatObject", {}, {}});
		range.templates.create("SimpleObject", "HeatObject")->settings()["targetType"] = "TTHeat";
		world::Object* nearer = range.objects.create(jet, {10, 20, 25}); // about 22 degrees off, 27 m
		nearer->setTeam(1);
		world::Object* ahead = range.objects.create(jet, {0, 20, 150});
		ahead->setTeam(1);
		CHECK(range.world->launchProjectile("aa_missile", {0, 20, 0}, {0, 0, 40}));
		range.world->tick(1 / 30.0f);
		range.world->tick(1 / 30.0f);
		CHECK(!range.world->projectiles().empty());
		if (!range.world->projectiles().empty()) {
			const uint32_t taken = range.world->projectiles().front().lockedOn;
			CHECK(taken == (bonus ? ahead->id() : nearer->id()));
		}
	}
}

// seek.ignoreFriendly (0x004cf290, 0x004cf337 .. 0x004cf38b): a target is
// friendly only when its root has a control object (0x0042b2f0), by that
// one's team against the shooter's control object's, or with no shooter
// against the round's team when above 0. An empty vehicle of the
// shooter's side is skipped; an object of that side without a control
// object is not; a round without an owner or team takes either.
TEST(GameWorld_SeekerIgnoresFriendlyControlObjectsOnly)
{
	for (int round = 0; round < 3; ++round) {
		Range range;
		range.templates.registerType(8, "SimpleObject");
		range.templates.registerType(20, "PlayerControlObject");
		world::ObjectTemplate* missile = range.templates.create("GenericProjectile", "aa_missile");
		missile->settings()["gravityModifier"] = "0";
		missile->settings()["timeToLive"] = "CRD_NONE/10/0/0";
		missile->settings()["seek.targetType"] = "TTHeat";
		missile->settings()["seek.maxAngleLock"] = "40";
		range.templates.create("SimpleObject", "HeatObject")->settings()["targetType"] = "TTHeat";
		world::ObjectTemplate* jet = range.templates.create("PlayerControlObject", "jet");
		jet->children().push_back({"HeatObject", {}, {}});
		world::ObjectTemplate* balloon = range.templates.create("SimpleObject", "balloon");
		balloon->children().push_back({"HeatObject", {}, {}});
		CHECK(range.world->spawnPlayer(2) != nullptr);
		const int shooter = round == 2 ? -1 : range.world->localPlayer();
		world::Object* ownJet = range.objects.create(jet, {0, 20, 40}); // empty, of the shooter's side
		ownJet->setTeam(2);
		world::Object* ownBalloon = range.objects.create(balloon, {0, 20, 80}); // no control object
		ownBalloon->setTeam(2);
		world::Object* enemy = range.objects.create(jet, {0, 20, 120});
		enemy->setTeam(1);
		if (round == 1) {
			ownBalloon->setPosition({0, 20, 160}); // behind the enemy
		}
		CHECK(range.world->launchProjectile("aa_missile", {0, 20, 0}, {0, 0, 40}, shooter));
		range.world->tick(1 / 30.0f);
		range.world->tick(1 / 30.0f);
		CHECK(!range.world->projectiles().empty());
		if (!range.world->projectiles().empty()) {
			const uint32_t taken = range.world->projectiles().front().lockedOn;
			const uint32_t wanted = round == 0 ? ownBalloon->id() : round == 1 ? enemy->id() : ownJet->id();
			std::fprintf(stderr, "  round %d: took %u (own jet %u, own balloon %u, enemy %u)\n", round, taken, ownJet->id(),
				ownBalloon->id(), enemy->id());
			CHECK(taken == wanted);
		}
	}
}

// blockInputOnRotBundle (0x005c4220, 0x00565180): while the seat's active
// weapon names the turret, the turret ignores the gunner's look.
TEST(GameWorld_BlockInputOnRotBundle)
{
	for (const bool blocked : {false, true}) {
		ExitRange range;
		range.jeep->settings()["hasRestrictedExit"] = "0";
		range.jeep->settings()["seatInformation"] = "jeep 0/0.5/0 0/0/0";
		range.templates.registerType(24, "RotationalBundle");
		world::ObjectTemplate* turret = range.templates.create("RotationalBundle", "jeep_turret");
		turret->settings()["inputToYaw"] = "PIMouseLookX";
		range.jeep->children().push_back({"jeep_turret", {0, 1, 0}, {}});
		world::ObjectTemplate* launcher = range.templates.create("GenericFireArm", "jeep_tv_launcher");
		if (blocked) {
			launcher->settings()["blockInputOnRotBundle"] = "JEEP_TURRET"; // names compare without case
		}
		turret->children().push_back({"jeep_tv_launcher", {0, 0, 1}, {}});
		range.id = range.objects.create(range.jeep, {0, 1, 3})->id();
		CHECK(range.world->spawnPlayer(2) != nullptr);
		range.world->tick(1 / 30.0f);
		range.use();
		CHECK(range.me().vehicle == range.id && range.me().seat == 0);
		game::SoldierInput look;
		look.turn = 3;
		for (int i = 0; i < 10; ++i) {
			range.world->setPlayerInput(look);
			range.world->tick(1 / 30.0f);
		}
		float yaw = 0;
		CHECK(range.world->seatYaw(range.id, 0, yaw));
		std::fprintf(stderr, "  %s: turret at %.1f\n", blocked ? "blocked" : "free", yaw);
		CHECK(blocked ? std::fabs(yaw) < 1e-4f : yaw > 20);
	}
}

// A LookAtObject (0x0064bc00): the part's matrix in its parent's frame at
// its template place, its z towards nameToLookAt's object at
// offsetToLookAt, its y = z x the parent's x.
TEST(GameWorld_LookAtObjectFacesItsTarget)
{
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	templates.registerType(1, "PlayerControlObject");
	templates.registerType(2, "Spring");
	templates.registerType(3, "LookAtObject");
	world::ObjectTemplate* car = templates.create("PlayerControlObject", "car");
	car->children().push_back({"car_wheel", {-1, 0, -1}, {}});
	templates.create("Spring", "car_wheel")->children().push_back({"car_arm", {0.5f, 0, 0}, {10, 20, 0}});
	world::ObjectTemplate* arm = templates.create("LookAtObject", "car_arm");
	arm->settings()["nameToLookAt"] = "car";
	arm->settings()["offsetToLookAt"] = "-0.5/1/0";
	const uint32_t id = objects.create(car, {5, 0, 5}, {45, 0, 0})->id();
	game::GameWorld world(templates, objects);
	anim::Matrix local {};
	CHECK(world.partBone(id, "car_arm", local));
	const float h = std::sqrt(0.5f);
	// At (0.5, 0, 0) in the wheel's frame (its own 10/20 turn dropped); z
	// from (-0.5, 0, -1) to (-0.5, 1, 0).
	CHECK(std::fabs(local[12] - 0.5f) < 1e-5f && std::fabs(local[13]) < 1e-5f && std::fabs(local[14]) < 1e-5f);
	CHECK(std::fabs(local[8]) < 1e-5f && std::fabs(local[9] - h) < 1e-5f && std::fabs(local[10] - h) < 1e-5f);
	CHECK(std::fabs(local[0] - 1) < 1e-5f && std::fabs(local[5] - h) < 1e-5f && std::fabs(local[6] + h) < 1e-5f);
	CHECK(!world.partBone(id, "car_wheel", local)); // not a LookAtObject
	arm->settings()["nameToLookAt"] = "nothing";
	CHECK(!world.partBone(id, "car_arm", local));
}

// otherCollisionLod (0x006dc7b0, 0x006bb050): a crate asking for the
// soldiers' LOD (2) lands on a plate's LOD-2 faces, a metre above its
// vehicle LOD's, where one asking for nothing lands.
TEST(GameWorld_OtherCollisionLod)
{
	for (const bool soldierLod : {false, true}) {
		Range range;
		// A plate 2 m across at its origin, faced both ways.
		physics::CollisionMeshFile platform = panelMesh({{-2, 0, -2}, {2, 0, -2}, {2, 0, 2}, {-2, 0, 2}},
			{{{0, 1, 2}, 0}, {{0, 2, 3}, 0}, {{0, 2, 1}, 0}, {{0, 3, 2}, 0}});
		for (physics::CollisionLod& lod : platform.geometries[0].subGeometries[0].lods) {
			if (lod.collisionType == 2) {
				for (auto& v : lod.vertices) {
					v[1] += 1;
				}
				lod.boundsMin[1] += 1;
				lod.boundsMax[1] += 1;
			}
		}
		range.collisionTemplates.add("platform_mesh", platform);
		range.collisionTemplates.add("crate_mesh", boxMesh(0.4f));
		range.templates.registerType(6, "SimpleObject");
		range.templates.registerType(7, "PlayerControlObject");
		world::ObjectTemplate* base = range.templates.create("SimpleObject", "platform");
		base->settings()["collisionMesh"] = "platform_mesh";
		range.objects.create(base, {0, 1, 30});
		world::ObjectTemplate* crate = range.templates.create("PlayerControlObject", "crate");
		makeMobile(*crate, "crate_mesh");
		if (soldierLod) {
			crate->settings()["otherCollisionLod"] = "2";
		}
		const uint32_t id = range.objects.create(crate, {0, 5, 30})->id();
		range.world->startRound(); // the platform's collision
		for (int i = 0; i < 120; ++i) {
			range.world->tick(1 / 30.0f);
		}
		const world::Object* o = range.objects.find(id);
		CHECK(o != nullptr);
		if (o) {
			std::fprintf(stderr, "  otherCollisionLod %d: the crate rests at %.2f\n", soldierLod ? 2 : 1, o->position().y);
			CHECK(std::fabs(o->position().y - (soldierLod ? 2.4f : 1.4f)) < 0.2f);
		}
	}
}

// A world order marker's height (0x005b8b20): the higher of the terrain
// and the water under the point, plus half the marker's radius.
TEST(GameWorld_OrderMarkerHeight)
{
	io::FileManager files;
	physics::CollisionTemplateManager collisionTemplates;
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	game::GameWorld world(templates, objects);
	world.enablePhysics(files, collisionTemplates,
		{[](float, float) { return 3.5f; }, [](float, float, physics::Vec3& normal) {
			 normal = {0, 1, 0};
			 return 3.5f;
		 }});
	CHECK(std::fabs(world.orderMarkerHeight({10, 3.5f, 20}, 2) - 4.5f) < 1e-4f);
	CHECK(std::fabs(world.orderMarkerHeight({10, 3.5f, 20}, 0) - 3.5f) < 1e-4f);
	world.setWaterLevel(6);
	CHECK(std::fabs(world.orderMarkerHeight({10, 3.5f, 20}, 2) - 7) < 1e-4f);
	world.setWaterLevel(1);
	CHECK(std::fabs(world.orderMarkerHeight({10, 3.5f, 20}, 1) - 4) < 1e-4f);
}

// The order's name tag (0x005b8b20 -> the manager's slot 0x2c): at the
// order's point with its marker 1.5 m or more off, else 1.5 m over the marker.
TEST(GameWorld_OrderTagByItsMarker)
{
	const auto same = [](const physics::Vec3& a, const physics::Vec3& b) {
		return std::fabs(a.x - b.x) < 1e-4f && std::fabs(a.y - b.y) < 1e-4f && std::fabs(a.z - b.z) < 1e-4f;
	};
	CHECK(same(game::GameWorld::orderTagPoint({10, 3, 20}, 3.4f), {10, 4.9f, 20}));  // marker on the point
	CHECK(same(game::GameWorld::orderTagPoint({10, 3, 20}, 4.49f), {10, 5.99f, 20})); // just under 1.5 m
	CHECK(same(game::GameWorld::orderTagPoint({10, 3, 20}, 4.5f), {10, 3, 20}));     // a roof 1.5 m up
	CHECK(same(game::GameWorld::orderTagPoint({10, 3, 20}, 1.0f), {10, 3, 20}));     // the point over water
}

// The profile's auto reload against a wire launcher (as_av / eu_av:
// busyUntilButtonRelease, magSize 1, disableGuidanceOnReload). Retail's
// auto reload (0x00594280) has no guided-round test: while fire is held the
// launcher stays busy and the round is steered; on release the reload starts
// and its start (0x005e23b0) drops the round, which flies on unguided.
TEST(GameWorld_ProfileAutoReloadDropsGuidanceOnRelease)
{
	Range range;
	world::ObjectTemplate* launcher = range.templates.find("eu_ar_rifle");
	launcher->settings()["projectileTemplate"] = "missile";
	launcher->settings()["velocity"] = "40";
	launcher->settings()["ammo.magSize"] = "1";
	launcher->settings()["ammo.nrOfMags"] = "4";
	launcher->settings()["ammo.reloadTime"] = "0.1";
	launcher->settings()["fire.busyUntilButtonRelease"] = "1";
	launcher->settings()["target.disableGuidanceOnReload"] = "1";
	world::ObjectTemplate* missile = range.templates.create("GenericProjectile", "missile");
	missile->settings()["seek.targetType"] = "TTUnique";
	missile->settings()["seek.trackingDelay"] = "0.01";
	missile->settings()["follow.maxYaw"] = "0.45";
	missile->settings()["follow.maxPitch"] = "0.85";
	missile->settings()["gravityModifier"] = "0";
	missile->settings()["timeToLive"] = "CRD_NONE/1.5/0/0";
	CHECK(range.world->spawnPlayer(2) != nullptr);
	range.world->autoReload = true;
	game::SoldierInput input;
	input.fire = true;
	input.aimPitch = 3;
	range.world->setPlayerInput(input);
	for (int i = 0; i < 5; ++i) {
		range.world->tick(1 / 30.0f); // fire held: busy, no reload
	}
	input.turn = 30;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	input.turn = 0;
	range.world->setPlayerInput(input);
	for (int i = 0; i < 20; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->playerWeapon()->roundsInMag() == 0);
	CHECK(!range.world->playerWeapon()->reloading());
	CHECK(range.world->projectiles().size() == 1);
	if (!range.world->projectiles().empty()) {
		const game::Projectile& round = range.world->projectiles().front();
		CHECK(!round.wireLost);
		CHECK(std::atan2(round.velocity.x, round.velocity.z) > 0.1f); // steered while held
	}
	input.fire = false;
	range.world->setPlayerInput(input);
	range.world->tick(1 / 30.0f);
	range.world->tick(1 / 30.0f);
	CHECK(range.world->playerWeapon()->reloading()); // released: the reload starts at once
	CHECK(range.world->projectiles().size() == 1);
	if (!range.world->projectiles().empty()) {
		CHECK(range.world->projectiles().front().wireLost); // and drops the round
	}
	for (int i = 0; i < 10; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->playerWeapon()->roundsInMag() == 1); // reloaded while the round still flies
	CHECK(range.world->projectiles().size() == 1);
}

// The Rorsch declares the zoom ability on the firearm, not its unlock container.
TEST(GameWorld_CarriedWeaponZoomAbility)
{
	for (bool selected : {false, true}) {
		Range range;
		range.templates.registerType(6, "Kit");
		range.templates.registerType(7, "ItemContainer");
		range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
		auto* rorsch = range.templates.create("GenericFireArm", "rorsch");
		rorsch->settings()["itemIndex"] = "3";
		rorsch->settings()["ability.hasZoomUpgradeAbility"] = "1";
		auto* unlock = range.templates.create("ItemContainer", "rorsch_unlock");
		unlock->children().push_back({"rorsch", {}, {}});
		unlock->settings()["replaceItem.list"] = "eu_ar_rifle;";
		auto* kit = range.templates.create("Kit", "EU_Assault");
		kit->children().push_back({"eu_ar_rifle", {}, {}});
		kit->children().push_back({"rorsch_unlock", {}, {}});
		const int me = range.world->addPlayer("Me", 2, true);
		range.world->setKit(me, "EU_Assault", "us_light_soldier");
		if (selected) range.world->setUnlocks(me, {"rorsch_unlock"});
		CHECK(range.world->spawnSoldier(me));
		CHECK(range.world->zoomUpgrade(me) == selected);
		anim::ZoomSettings zoom;
		zoom.factors = {0, 0.462f, 0.206f};
		zoom.useFineTuning = true;
		zoom.fineTuningNeedsUnlock = true;
		zoom.fineTuneSteps = 6;
		anim::ZoomState state;
		state.cycle(zoom);
		CHECK(state.fineTune(zoom, 1, range.world->zoomUpgrade(me)) == selected);
		if (selected) {
			for (int i = 1; i < 6; ++i) state.fineTune(zoom, 1, true);
			CHECK(std::fabs(state.factor(zoom) - 0.206f) < 0.0001f);
		}
	}
}

// toggleWhenNoAmmo after the last round (0x005f4a40 -> 0x005883d0): the
// item before (soldier +0x1f4, written by the selection 0x00589dc0) when
// it can be selected, else soldier +0x1f8, the kit's primary (itemIndex 3,
// stored by the kit's add-item 0x0058c840), not the kit's first item.
TEST(GameWorld_ToggleWhenNoAmmoFallsBackToThePrimary)
{
	Range range;
	range.templates.registerType(6, "Kit");
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	range.templates.create("GenericFireArm", "knife")->settings()["itemIndex"] = "1";
	for (const auto& [name, index] : {std::pair {"charge_a", "5"}, std::pair {"charge_b", "6"}}) {
		world::ObjectTemplate* charge = range.templates.create("GenericFireArm", name);
		charge->settings()["itemIndex"] = index;
		charge->settings()["projectileTemplate"] = "bullet";
		charge->settings()["ammo.magSize"] = "1";
		charge->settings()["ammo.nrOfMags"] = "1";
		charge->settings()["ammo.toggleWhenNoAmmo"] = "1";
		charge->settings()["fire.roundsPerMinute"] = "60";
	}
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	for (const char* item : {"knife", "eu_ar_rifle", "charge_a", "charge_b"}) {
		kit->children().push_back({item, {}, {}});
	}
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const auto held = [&] { return range.objects.find(range.world->playerWeaponObject())->objectTemplate()->name(); };
	CHECK(held() == "eu_ar_rifle");
	game::SoldierInput input;
	const auto press = [&](game::SoldierInput in) {
		range.world->setPlayerInput(in);
		range.world->tick(1 / 30.0f);
		range.world->setPlayerInput({});
		range.world->tick(1 / 30.0f);
	};
	input.selectItem = 6;
	press(input);
	input.selectItem = 5;
	press(input);
	CHECK(held() == "charge_a");
	game::SoldierInput fire;
	fire.fire = true;
	fire.aimPitch = 30;
	for (int i = 0; i < 40 && held() == "charge_a"; ++i) {
		press(fire);
	}
	CHECK(held() == "charge_b"); // the item before, still loaded
	for (int i = 0; i < 40 && held() == "charge_b"; ++i) {
		press(fire);
	}
	CHECK(held() == "eu_ar_rifle"); // charge_a is empty: the primary, not the knife
}

// The rocket's engine (0x005b3e60): the shipped eu_av fires eu_av_missile at
// 4 m/s; startDelay (0.2 s) later the engine pushes it by acceleration
// (100) along the wire-guided follow's heading up to maxSpeed (50). A
// round without a follow pushes along its nose with hasDirection, which the
// template's constructor sets (0x005b3648): an unguided rocket speeds up
// unless it sets hasDirection 0.
TEST(GameWorld_RocketEngine)
{
	for (const int kind : {0, 1, 2}) { // 0 the AV missile, 1 no follow, hasDirection 0, 2 no follow, the default
		Range range;
		world::ObjectTemplate* av = range.templates.find("eu_ar_rifle");
		auto& s = av->settings();
		s.clear();
		for (const auto& [k, v] : std::vector<std::pair<const char*, const char*>> {{"fire.addFireRate", "0"},
				 {"fire.busyUntilButtonRelease", "1"}, {"ammo.magSize", "1"}, {"ammo.nrOfMags", "6"},
				 {"ammo.reloadTime", "5.7"}, {"target.maxDistance", "9999"}, {"target.setTargetAtMaxDistance", "1"},
				 {"target.targetSystem", "TSWireGuided"}, {"target.targetObjectTemplate", "UniqueTarget"},
				 {"projectileTemplate", "eu_av_missile"}, {"velocity", "4"}}) {
			s[k] = v;
		}
		world::ObjectTemplate* m = range.templates.create("GenericProjectile", "eu_av_missile");
		for (const auto& [k, v] : std::vector<std::pair<const char*, const char*>> {{"follow.maxYaw", "0.45"},
				 {"follow.maxPitch", "0.85"}, {"drag", "7"}, {"mass", "10"}, {"gravityModifier", "-0.1"},
				 {"timeToLive", "CRD_NONE/10/0/0"}, {"damage", "125"}, {"acceleration", "100"}, {"maxSpeed", "50"},
				 {"startDelay", "0.2"}}) {
			m->settings()[k] = v;
		}
		if (kind == 0) {
			m->settings()["seek.targetType"] = "TTUnique";
			m->settings()["seek.trackingDelay"] = "0.01";
			m->components().push_back("SeekClosestTargetComp");
			m->components().push_back("DefaultFollowComp");
		}
		if (kind == 1) {
			m->settings()["hasDirection"] = "0";
		}
		CHECK(range.world->spawnPlayer(2) != nullptr);
		game::SoldierInput input;
		input.fire = true;
		input.aimPitch = 5;
		float early = 0, late = 0;
		for (int i = 0; i < 45; ++i) {
			if (i == 2) {
				input.fire = false;
			}
			range.world->setPlayerInput(input);
			range.world->tick(1 / 30.0f);
			if (range.world->projectiles().empty()) {
				continue;
			}
			const float speed = std::sqrt(physics::lengthSquared(range.world->projectiles().front().velocity));
			if (i == 4) {
				early = speed;
			}
			late = speed;
		}
		CHECK(range.world->projectiles().size() == 1);
		CHECK(early < 5); // the start delay
		if (kind == 1) {
			CHECK(late < 5); // no follow, no hasDirection: no push
		} else {
			CHECK(late > 45 && late < 54); // up to maxSpeed
		}
	}
}

// fire.batchSize (FireComp 0x005f31d0, fire template +0x48): one round
// makes that many projectiles, the first the main one and the rest
// sub-projectiles straying by subProjectileDev (0x005c3cb0 -> 0x005f5540);
// the magazine loses one round. The shotguns fire 12 pellets, the EU AV 4
// rockets.
TEST(GameWorld_FireBatch)
{
	for (const int batch : {1, 12}) {
		Range range;
		world::ObjectTemplate* gun = range.templates.find("eu_ar_rifle");
		gun->settings()["fire.batchSize"] = std::to_string(batch);
		gun->settings()["deviation.subProjectileDev"] = "2";
		gun->components().push_back("SoldierDeviationComp");
		CHECK(range.world->spawnPlayer(2) != nullptr);
		game::SoldierInput fire;
		fire.fire = true;
		range.world->setPlayerInput(fire);
		range.world->tick(1 / 30.0f);
		range.world->setPlayerInput({});
		CHECK(static_cast<int>(range.world->projectiles().size()) == batch);
		CHECK(range.world->playerWeapon() && range.world->playerWeapon()->roundsInMag() == 29);
		// The pellets spread: not all along the same line.
		float least = 1, most = -1;
		for (const game::Projectile& p : range.world->projectiles()) {
			const float x = p.velocity.x / std::sqrt(physics::lengthSquared(p.velocity));
			least = std::min(least, x);
			most = std::max(most, x);
		}
		CHECK(batch == 1 ? most == least : most - least > 0.01f);
	}
}

namespace {

// A joined client's soldier firing (GameWorld::animateRemoteSoldier), ours
// (its deviation run beside it, as main.cpp's moves do) or another's.
struct JoinedShooter {
	Range& range;
	bool own;
	anim::AnimationSystems systems {[](const std::string&, std::vector<uint8_t>&) { return false; }};
	uint32_t id = 0, seen = 0;
	game::SoldierDeviation feel;
	game::GameWorld::RemoteSoldierState state;

	JoinedShooter(Range& r, const std::string& weapon, bool ours) : range(r), own(ours)
	{
		range.world->setAnimationSystems(&systems, [](const std::string&) { return nullptr; });
		id = range.objects.create(range.templates.find("us_light_soldier"), {0, 0, 0})->id();
		feel = game::SoldierDeviation::fromTemplate(*range.templates.find(weapon));
		state.weapon = weapon;
		state.remoteFire = true;
		state.fireMode = game::kFireSingle;
		state.own = state.predicted = state.hasEye = own;
		state.eye = {0, 1.6f, 0};
	}
	void tick(bool firing)
	{
		feel.update(0, 0, 0, 0, false, firing, 0, false);
		state.firing = firing;
		state.deviation = own ? feel.deviation() : 0.0f;
		range.world->animateRemoteSoldier(id, state, 1 / 30.0f);
		if (own) {
			range.world->buildUpOwnShots(id, seen, feel.fire);
		}
	}
	// One press, let go until the next round may go: the rounds it made.
	std::vector<game::Projectile> shoot(int rest = 20)
	{
		const size_t had = range.world->projectiles().size();
		tick(true);
		for (int i = 0; i < rest; ++i) {
			tick(false);
		}
		const auto& all = range.world->projectiles();
		return {all.begin() + static_cast<std::ptrdiff_t>(had), all.end()};
	}
};

// How far a round flies off straight ahead (+z), per unit along it.
float strayOf(const game::Projectile& p)
{
	return std::hypot(p.velocity.x, p.velocity.y) / p.velocity.z;
}

// A mod's own archives and typed console in a Range, for shipped templates.
struct ShippedRange : Range {
	Console console {&files};

	ShippedRange(const char* gameDir, const std::string& mod)
	{
		files.setRootPath(gameDir);
		files.addSearchPath("mods/" + mod);
		if (mod != "bf2142") {
			files.addSearchPath("mods/bf2142");
		}
		files.setMountingAllowed(true);
		bindMethod(console, "fileManager.mountArchive", ConsoleAccess::Anyone,
			[this](std::string archive, std::string mount, bool) { files.mountArchive(archive, mount); }, 2);
		world::registerWorldConsoleMethods(console, templates, objects);
		std::vector<std::string> untyped;
		std::ifstream table(std::string(BF2142_SOURCE_DIR) + "/symbols/BF2142.exe.console.csv");
		std::string line, out;
		std::getline(table, line);
		while (std::getline(table, line)) {
			std::vector<std::string> columns;
			std::stringstream row(line);
			for (std::string column; std::getline(row, column, ',');) columns.push_back(column);
			if (columns.size() >= 6 && columns[0] == "ObjectTemplate" && !console.hasMethod("ObjectTemplate." + columns[1])
				&& (columns[2] == "property" || (columns[2] == "method" && columns[4] == "1" && columns[5] == "1"))) {
				untyped.push_back(columns[1]);
			}
		}
		world::registerUntypedTemplateProperties(console, templates, untyped);
		CHECK(console.run("ServerArchives.con", {}, out));
		files.setMountingAllowed(false);
	}
	void run(const std::string& path)
	{
		std::string out;
		CHECK(console.run(path, {}, out));
	}
};

} // namespace

// A joined client's rounds are batches too (FireComp 0x005f31d0 runs its
// loop on every machine), ours and another's: each projectile adds its fire
// deviation (0x005f5540), so the second shot's main round strays by twelve
// steps (0.06), where one step (0.005) is below the 0.01 it takes.
TEST(GameWorld_JoinedFireBatchBuildsUpPerProjectile)
{
	for (const bool own : {false, true}) {
		for (const int batch : {1, 12}) {
			Range range;
			auto& gun = *range.templates.find("eu_ar_rifle");
			gun.settings()["fire.batchSize"] = std::to_string(batch);
			gun.settings()["deviation.setFireDev"] = "1 0.005 0";
			gun.components().push_back("SoldierDeviationComp");
			JoinedShooter shooter(range, "eu_ar_rifle", own);
			const auto first = shooter.shoot(), second = shooter.shoot();
			CHECK(static_cast<int>(first.size()) == batch && static_cast<int>(second.size()) == batch);
			for (const auto& p : first) {
				CHECK(p.visual && p.ghostObject == 0 && strayOf(p) < 1e-6f);
			}
			for (size_t i = 0; i < second.size(); ++i) {
				CHECK((strayOf(second[i]) > 1e-6f) == (batch > 1 && i == 0));
			}
			if (own) {
				CHECK(std::fabs(shooter.feel.fire.value - 0.01f * static_cast<float>(batch)) < 1e-5f);
			}
			// One round of the magazine and one sound a shot.
			game::GameWorld::RemoteWeapon run;
			CHECK(range.world->remoteWeapon(shooter.id, run) && run.shots == 2 && run.rounds == 28);
			CHECK(range.world->takeWeaponSounds().size() == 2);
		}
	}
}

// The sub-projectiles stray by subProjectileDev, and the last one's offset
// stays for the next shot's main round (the component's +0xc / +0x10); the
// tracers count projectiles (0x005f2e1b).
TEST(GameWorld_JoinedFireBatchSpreadAndTracers)
{
	for (const bool own : {false, true}) {
		Range range;
		auto& gun = *range.templates.find("eu_ar_rifle");
		gun.settings()["fire.batchSize"] = "12";
		gun.settings()["deviation.minDev"] = "0.02";
		gun.settings()["deviation.subProjectileDev"] = "8";
		gun.components().push_back("SoldierDeviationComp");
		range.templates.create("GenericProjectile", "bullet_tracer")->setGeometry("tracer_mesh");
		range.templates.find("bullet")->settings()["tracerTemplate"] = "bullet_tracer";
		range.templates.find("bullet")->settings()["tracerInterval"] = "3";
		JoinedShooter shooter(range, "eu_ar_rifle", own);
		const auto first = shooter.shoot(), second = shooter.shoot();
		CHECK(first.size() == 12 && second.size() == 12);
		if (first.size() != 12 || second.size() != 12) continue;
		CHECK(strayOf(first[0]) < 0.002f); // by the main deviation alone
		for (size_t i = 1; i < 12; ++i) {
			CHECK(strayOf(first[i]) > 1e-6f && std::fabs(first[i].velocity.x - first[i - 1].velocity.x) > 1e-6f);
		}
		const auto &last = first[11].velocity, &main = second[0].velocity;
		CHECK(std::fabs(last.x / last.z - main.x / main.z) < 0.002f && std::fabs(last.y / last.z - main.y / main.z) < 0.002f);
		CHECK(std::count_if(first.begin(), first.end(), [](const auto& p) { return p.tracer; }) == 4);
		CHECK(first[0].tracer && first[3].tracer && !first[1].tracer);
	}
}

// A networked batch (the EU AV's four) comes as the server's ghosts, one
// each; the firing makes none here. It builds our deviation up only where
// 0x005f1440 predicts it (localPredictOnClient), and another's never: the
// first local batch after it shows what the shooter has built up.
TEST(GameWorld_JoinedNetworkedBatchIsTheGhosts)
{
	for (const bool own : {false, true}) {
		for (const bool predicted : {false, true}) {
			Range range;
			auto& gun = *range.templates.find("eu_ar_rifle");
			gun.settings()["fire.batchSize"] = "4";
			gun.settings()["deviation.setFireDev"] = "4 1 0";
			gun.components().push_back("SoldierDeviationComp");
			auto& round = *range.templates.find("bullet");
			round.settings()["networkableInfo"] = "BasicInfo";
			round.settings()["localPredictOnClient"] = predicted ? "1" : "0";
			JoinedShooter shooter(range, "eu_ar_rifle", own);
			CHECK(shooter.shoot().empty());
			if (own) {
				CHECK(shooter.feel.fire.value == (predicted ? 4.0f : 0.0f));
			}
			for (int again = 0; again < 2; ++again) {
				for (uint32_t ghost = 1001; ghost <= 1004; ++ghost) {
					range.world->launchRemoteProjectile(ghost, "bullet", {0, 1, 0}, {0, 0, 50});
				}
			}
			CHECK(range.world->projectiles().size() == 4);
			// The same rounds made here: the main one strays by the build-up
			// before its batch, so the second batch's always does.
			round.settings().erase("networkableInfo");
			for (const bool strays : {own && predicted, true}) {
				const auto batch = shooter.shoot();
				CHECK(batch.size() == 4);
				for (size_t i = 0; i < batch.size(); ++i) {
					CHECK((strayOf(batch[i]) > 1e-6f) == (strays && i == 0));
				}
			}
		}
	}
}

// The shipped shotgun in both mods (12 pellets): the server's
// shots against ours and another's, and our deviation after each the
// server's. The EU AV's rockets are networked and predicted; the heavy IFV's
// 20 are the client's own.
TEST(GameWorld_JoinedFireBatchShipped)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const char* mod : {"bf2142", "Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) continue;
		constexpr size_t pellets = 12;
		ShippedRange range(gameDir, mod);
		range.run("Objects/Weapons/Handheld/EU_AR_Shotgun/eu_ar_shotgun.con"); // its projectile
		range.run("Objects/Weapons/Handheld/as_ar_shotgun/as_ar_shotgun.con");
		const auto* gun = range.templates.find("as_ar_shotgun");
		CHECK(gun);
		if (!gun) continue;
		CHECK(game::FireArmSettings::fromTemplate(*gun).batchSize == static_cast<int>(pellets));
		range.templates.registerType(6, "Kit");
		range.templates.create("Kit", "EU_Assault")->children().push_back({"as_ar_shotgun", {}, {}});
		CHECK(range.world->spawnPlayer(2));
		game::SoldierInput input;
		input.selectItem = 5; // its itemIndex
		range.world->setPlayerInput(input);
		range.world->tick(1 / 30.0f);
		input = {};
		range.world->setPlayerInput(input);
		for (int i = 0; i < 90; ++i) {
			range.world->tick(1 / 30.0f);
		}
		std::vector<float> server; // the deviation each tick after each shot
		for (int shot = 0; shot < 2; ++shot) {
			for (int i = 0; i <= 14; ++i) {
				input.fire = i == 0;
				range.world->setPlayerInput(input);
				range.world->tick(1 / 30.0f);
				if (i == 0) {
					const auto& all = range.world->projectiles();
					CHECK(static_cast<size_t>(std::count_if(all.begin(), all.end(), [](const auto& p) {
						return p.alive && !p.visual;
					})) == pellets);
				}
				server.push_back(range.world->weaponDeviation(range.world->localPlayer()));
			}
			for (int i = 0; i < 90; ++i) { // the pellets gone
				input.fire = false;
				range.world->setPlayerInput(input);
				range.world->tick(1 / 30.0f);
			}
		}
		for (const bool own : {false, true}) {
			JoinedShooter shooter(range, "as_ar_shotgun", own);
			std::vector<float> ours;
			for (int shot = 0; shot < 2; ++shot) {
				const size_t had = range.world->projectiles().size();
				for (int i = 0; i <= 14; ++i) {
					shooter.tick(i == 0);
					if (own && i == 0) {
						CHECK(std::fabs(shooter.feel.fire.value - 2.4f) < 1e-4f);
					}
					ours.push_back(shooter.feel.deviation());
				}
				CHECK(range.world->projectiles().size() - had == pellets);
				for (int i = 0; i < 90; ++i) {
					shooter.tick(false);
				}
			}
			CHECK(ours.size() == server.size());
			for (size_t i = 0; own && i < ours.size() && i < server.size(); ++i) {
				CHECK(std::fabs(ours[i] - server[i]) < 1e-4f);
			}
		}

		range.run("Objects/Weapons/Handheld/EU_AV/eu_av.con");
		range.run("Objects/Weapons/Armament/missiles/eu_av_missile/eu_av_missile.con");
		CHECK(range.templates.find("eu_av") && range.templates.find("eu_av_missile"));
		{
			CHECK(range.templates.find("eu_av_missile")->settings()["localPredictOnClient"] == "1");
			const size_t had = range.world->projectiles().size();
			JoinedShooter shooter(range, "eu_av", true);
			shooter.tick(true);
			CHECK(range.world->projectiles().size() == had);
			CHECK(shooter.feel.fire.value == 4); // four steps of 1
		}

		range.templates.registerType(20, "PlayerControlObject");
		range.run("Objects/Vehicles/bp1/heavy_ifv/eu_ifv.con");
		auto* ifv = range.templates.find("eu_ifv");
		CHECK(ifv);
		if (!ifv) continue;
		client::RemoteSeatGuns::Seat seat;
		seat.player = 2;
		seat.vehicle = range.objects.create(ifv, {50, 0, 50})->id();
		const auto layout = range.world->vehicleSeats(seat.vehicle);
		int group = -1;
		for (size_t i = 0; i < layout.size(); ++i) {
			for (const auto& w : layout[i].weapons) {
				if (w.weapon == "EU_IFV_MainGun_barrel" || w.weapon == "eu_ifv_maingun_barrel") {
					seat.seat = static_cast<int>(i);
					group = w.group;
				}
			}
		}
		CHECK(group >= 0);
		if (group < 0) continue;
		client::RemoteSeatGuns guns;
		for (int shot = 0; shot < 2; ++shot) {
			const size_t had = range.world->projectiles().size();
			seat.firing[group] = true;
			guns.step(*range.world, {seat}, 1 / 30.0f);
			CHECK(range.world->projectiles().size() - had == 20);
			seat.firing[group] = false;
			for (int i = 0; i < 300; ++i) { // its one-round magazine reloads
				guns.step(*range.world, {seat}, 1 / 30.0f);
			}
			CHECK(range.world->projectiles().size() - had == 20);
		}
	}
}

// The repair tool (ammo.onlyActiveWhileFiring, 0x005d84a0): the first
// thing along the holder's look within abilityRadius, not a sphere round
// him: a big vehicle whose centre is out of reach is mended when its side
// is in front, and nothing behind the soldier is.
TEST(GameWorld_RepairToolRay)
{
	for (const int facing : {0, 180}) {
		Range range;
		range.collisionTemplates.add("hull_mesh", solidBoxMesh(2));
		range.templates.registerType(6, "Kit");
		range.templates.registerType(20, "PlayerControlObject");
		world::ObjectTemplate* hull = range.templates.create("PlayerControlObject", "hull");
		makeMobile(*hull, "hull_mesh");
		hull->settings()["armor.maxHitPoints"] = "100";
		world::ObjectTemplate* tool = range.templates.create("GenericFireArm", "unl_repair");
		tool->settings()["itemIndex"] = "4";
		tool->settings()["ammo.magSize"] = "-1";
		tool->settings()["ammo.replenishingType"] = "RTHeal";
		tool->settings()["ammo.abilityRadius"] = "2.5";
		tool->settings()["ammo.abilityStrength"] = "2.5";
		tool->settings()["ammo.onlyActiveWhileFiring"] = "1";
		range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
		world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
		kit->components().push_back("Ability");
		kit->settings()["ability.hasRepairingAbility"] = "1";
		for (const char* item : {"eu_ar_rifle", "unl_repair"}) {
			kit->children().push_back({item, {}, {}});
		}
		// Its centre 4 m ahead: its side 2 m off, its centre past the
		// tool's 2.5 m.
		const uint32_t car = range.objects.create(hull, {0, 2, facing == 0 ? 4.0f : -4.0f})->id();
		range.world->startRound();
		CHECK(range.world->spawnPlayer(2) != nullptr);
		game::SoldierInput take;
		take.selectItem = 4;
		range.world->setPlayerInput(take);
		range.world->tick(1 / 30.0f);
		range.world->setHitPoints(car, 50);
		game::SoldierInput fire;
		fire.fire = true;
		fire.aimPitch = -10;
		for (int i = 0; i < 30; ++i) {
			range.world->setPlayerInput(fire);
			range.world->tick(1 / 30.0f);
		}
		const float now = range.world->hitPoints(car);
		CHECK(facing == 0 ? now > 51 : now == 50);
		game::GameWorld::AbilityBarInfo info;
		menu::AbilityBar bar;
		CHECK(range.world->abilityBar(range.world->localPlayer(), info));
		CHECK(bar.update(info, false).show == (facing == 0));
		range.world->setHitPoints(car, 100);
		CHECK(range.world->abilityBar(range.world->localPlayer(), info));
		CHECK(!bar.update(info, false).show && !bar.out().wrench && bar.out().sound == -1);
	}
}

// The repair tool's battery while mending one vehicle: the selected
// firearm's update (0x005c58a0) runs the ammo's update (0x005d8ac0) twice a
// tick (0x005c5d87, 0x005c6018), each drawing abilityDrain / 30, against the
// soldier's one abilityRestoreRate / 30 (0x0058d943). With the shipped 0.05
// both ways the battery falls 0.05 a second while firing and fills again
// once the trigger is let go.
TEST(GameWorld_RepairToolDrainsBattery)
{
	Range range;
	range.collisionTemplates.add("hull_mesh", solidBoxMesh(2));
	range.templates.registerType(6, "Kit");
	range.templates.registerType(20, "PlayerControlObject");
	world::ObjectTemplate* hull = range.templates.create("PlayerControlObject", "hull");
	makeMobile(*hull, "hull_mesh");
	hull->settings()["armor.maxHitPoints"] = "1000";
	world::ObjectTemplate* tool = range.templates.create("GenericFireArm", "unl_repair");
	tool->settings()["itemIndex"] = "4";
	tool->settings()["ammo.magSize"] = "-1";
	tool->settings()["ammo.replenishingType"] = "RTHeal";
	tool->settings()["ammo.abilityRadius"] = "2.5";
	tool->settings()["ammo.abilityStrength"] = "2.5";
	tool->settings()["ammo.abilityDrain"] = "0.05";
	tool->settings()["ammo.onlyActiveWhileFiring"] = "1";
	range.templates.find("eu_ar_rifle")->settings()["itemIndex"] = "3";
	world::ObjectTemplate* kit = range.templates.create("Kit", "EU_Assault");
	kit->settings()["abilityRestoreRate"] = "0.05";
	for (const char* item : {"eu_ar_rifle", "unl_repair"}) {
		kit->children().push_back({item, {}, {}});
	}
	const uint32_t car = range.objects.create(hull, {0, 2, 4.0f})->id();
	range.world->startRound();
	CHECK(range.world->spawnPlayer(2) != nullptr);
	const int me = range.world->localPlayer();
	game::SoldierInput take;
	take.selectItem = 4;
	range.world->setPlayerInput(take);
	range.world->tick(1 / 30.0f);
	range.world->setHitPoints(car, 500);
	range.world->setBattery(me, 0.65f);
	game::SoldierInput fire;
	fire.fire = true;
	fire.aimPitch = -10;
	for (int i = 0; i < 270; ++i) {
		range.world->setPlayerInput(fire);
		range.world->tick(1 / 30.0f);
	}
	game::GameWorld::PlayerInfo info;
	CHECK(range.world->hitPoints(car) > 510);
	CHECK(range.world->playerInfo(me, info) && std::abs(info.battery - 0.20f) < 0.02f);
	const float mended = range.world->hitPoints(car);
	range.world->setPlayerInput({});
	for (int i = 0; i < 90; ++i) {
		range.world->tick(1 / 30.0f);
	}
	CHECK(range.world->hitPoints(car) == mended);
	CHECK(range.world->playerInfo(me, info) && std::abs(info.battery - 0.35f) < 0.02f);
}

// Selection alone never submits retail's player spawn group (+0xe8).
// DONE may submit before the world timer is ready; reopening cancels it.
TEST(GameWorld_DeploymentConfirmationQueuesAndCancels)
{
	Range range;
	const int me = range.world->joinPlayer(2);
	range.world->requireSpawnConfirmation(me);
	CHECK(!range.world->requestSpawn(me)); // no selected point
	range.world->setSpawnChoice(me, 2);
	for (int i = 0; i < 90; ++i) range.world->tick(1 / 30.0f);
	game::GameWorld::PlayerInfo info;
	CHECK(range.world->playerInfo(me, info) && !info.alive);
	CHECK(range.world->requestSpawn(me));
	range.world->tick(1 / 30.0f);
	CHECK(range.world->playerInfo(me, info) && info.alive);
	CHECK(!range.world->spawnRequested(me));
	range.world->setSpawnTime(2);
	range.world->suicide(info.soldier);
	CHECK(range.world->requestSpawn(me)); // DONE during countdown
	for (int i = 0; i < 30; ++i) range.world->tick(1 / 30.0f);
	CHECK(range.world->playerInfo(me, info) && !info.alive && info.respawnIn > 0);
	range.world->cancelSpawnRequest(me); // reopen deployment
	for (int i = 0; i < 90; ++i) range.world->tick(1 / 30.0f);
	CHECK(range.world->playerInfo(me, info) && !info.alive && info.respawnIn == 0);
	CHECK(range.world->spawnChoice(me) == 2);
	CHECK(range.world->requestSpawn(me));
	range.world->tick(1 / 30.0f);
	CHECK(range.world->playerInfo(me, info) && info.alive);
	// The policy survives the new soldier; a later death waits for DONE too.
	range.world->suicide(info.soldier);
	for (int i = 0; i < 90; ++i) range.world->tick(1 / 30.0f);
	CHECK(range.world->playerInfo(me, info) && !info.alive);
	CHECK(range.world->requestSpawn(me));
	for (int i = 0; i < 90; ++i) range.world->tick(1 / 30.0f);
	CHECK(range.world->playerInfo(me, info) && info.alive);
}

TEST(GameWorld_DeploymentConfirmedLostPointNeverFallsBack)
{
	Range range;
	const int me = range.world->joinPlayer(2);
	range.world->requireSpawnConfirmation(me);
	range.world->setSpawnChoice(me, 999);
	CHECK(range.world->requestSpawn(me));
	range.world->tick(1 / 30.0f);
	game::GameWorld::PlayerInfo info;
	CHECK(range.world->playerInfo(me, info) && !info.alive);
	CHECK(!range.world->spawnRequested(me));
}

TEST(GameWorld_DeploymentEnterAndDoneConfirmTheSameSpawn)
{
	for (bool useEnter : {false, true}) {
		Range range;
		const int me = range.world->joinPlayer(2);
		range.world->requireSpawnConfirmation(me);
		range.world->setSpawnChoice(me, 2);
		const auto confirm = [&] {
			if (dice::main::deploymentConfirmPressed(!useEnter, useEnter, true)) range.world->requestSpawn(me);
		};
		confirm(); // initial deployment: either DONE or Enter on the open screen
		range.world->tick(1 / 30.0f);
		game::GameWorld::PlayerInfo info;
		CHECK(range.world->playerInfo(me, info) && info.alive);
		range.world->setSpawnTime(2);
		range.world->suicide(info.soldier);
		confirm(); // the same input queues through a running death timer
		for (int i = 0; i < 30; ++i) range.world->tick(1 / 30.0f);
		CHECK(range.world->playerInfo(me, info) && !info.alive && info.respawnIn > 0);
		CHECK(range.world->spawnRequested(me));
		// Opening the closed screen does not act as DONE; it cancels instead.
		CHECK(!dice::main::deploymentConfirmPressed(false, true, false));
		range.world->cancelSpawnRequest(me);
		for (int i = 0; i < 90; ++i) range.world->tick(1 / 30.0f);
		CHECK(range.world->playerInfo(me, info) && !info.alive && info.respawnIn == 0);
		confirm(); // close again after expiry: either input spawns
		range.world->tick(1 / 30.0f);
		CHECK(range.world->playerInfo(me, info) && info.alive);
	}
}

// A ticket limit raises TicketLimitReached(team, -id) only when the tickets
// fall to or below it (0x004be900: new <= limit < old, its second test the
// same condition); rising back over it raises nothing.
TEST(GameLogic_TicketLimitOnlyOnTheWayDown)
{
	game::GameLogic logic;
	std::vector<std::pair<int64_t, int64_t>> raised;
	logic.setEventSink([&raised](const std::string& event, const game::ScriptArgs& args) {
		if (event == "TicketLimitReached") {
			raised.emplace_back(args[0].asInt(), args[1].asInt());
		}
	});
	logic.team(1).ticketLimits[3] = 10;
	logic.setTickets(1, 20);
	CHECK(raised.empty());
	logic.setTickets(1, 10);
	CHECK(raised.size() == 1 && raised[0].first == 1 && raised[0].second == -3);
	logic.setTickets(1, 25); // up over the limit
	CHECK(raised.size() == 1);
	logic.setTickets(1, 5);
	CHECK(raised.size() == 2 && raised[1].second == -3);
}

// The soldier camera's rumble source (0x00611fc0): an occupied mobile
// control object of 5000 kg or more within 7 m gives (7 - d) / 7; an empty
// one, a light one, the camera's own root or one farther away none.
TEST(GameWorld_HeavyVehicleNearnessForTheCameraRumble)
{
	for (const char* mass : {"6000", "1000"}) {
		const bool heavy = std::string(mass) == "6000";
		Range range;
		range.collisionTemplates.add("crate_mesh", boxMesh(1));
		range.templates.registerType(20, "PlayerControlObject");
		range.templates.registerType(23, "Engine");
		range.templates.create("Engine", "crate_engine")->settings()["engineType"] = "c_ETCar";
		world::ObjectTemplate* crate = range.templates.create("PlayerControlObject", "crate");
		crate->settings()["mass"] = mass;
		range.addEntry(*crate);
		makeMobile(*crate, "crate_mesh");
		crate->children().push_back({"crate_engine", {}, {}});
		CHECK(range.world->spawnPlayer(2) != nullptr);
		const int me = range.world->localPlayer();
		game::GameWorld::PlayerInfo info;
		range.world->playerInfo(me, info);
		world::Object* car = range.objects.create(crate, {info.position.x, 1, info.position.z + 2});
		const auto press = [&](bool use) {
			game::SoldierInput input;
			input.use = use;
			range.world->setPlayerInput(input);
			range.world->tick(1 / 30.0f);
		};
		range.world->tick(1 / 30.0f);
		physics::Vec3 at {};
		for (const auto& v : range.world->vehicleList()) {
			if (v.object == car->id()) at = v.position + physics::Vec3 {3.5f, 0, 0};
		}
		CHECK(range.world->heavyVehicleNearness(at, 0) == 0); // empty
		press(true);
		press(false);
		CHECK(range.world->playerInfo(me, info) && info.vehicle == car->id());
		physics::Vec3 position {};
		for (const auto& v : range.world->vehicleList()) {
			if (v.object == car->id()) position = v.position;
		}
		const physics::Vec3 d = position - at;
		const float expected = heavy ? (7 - std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z)) / 7 : 0.0f;
		CHECK(std::fabs(range.world->heavyVehicleNearness(at, 0) - expected) < 1e-4f);
		CHECK(!heavy || expected > 0.4f);
		CHECK(range.world->heavyVehicleNearness(at, car->id()) == 0);                   // the camera's own root
		CHECK(range.world->heavyVehicleNearness(at + physics::Vec3 {10, 0, 0}, 0) == 0); // out of reach
		// A joined client's: the driven vehicles its ghosts name, by template and object position.
		const physics::Vec3 e = physics::Vec3 {car->position().x, car->position().y, car->position().z} - at;
		const float client = heavy ? (7 - std::sqrt(e.x * e.x + e.y * e.y + e.z * e.z)) / 7 : 0.0f;
		CHECK(std::fabs(range.world->heavyVehicleNearness(at, 0, {car->id()}) - client) < 1e-4f);
		CHECK(!heavy || client > 0.4f);
		CHECK(range.world->heavyVehicleNearness(at, car->id(), {car->id()}) == 0);
		CHECK(range.world->heavyVehicleNearness(at, 0, {}) == 0); // nobody driving
	}
}

// The speed index (0x00586020 -> 0x00588420): standing with a zoomed weapon
// the soldier walks at index 2 (1.5 m/s) in any direction; the strafe is
// shaped as the throttle (0x0058a6d0) and moves at the same speed.
TEST(GameWorld_ZoomedStrafeIsSlowed)
{
	for (const bool zoomed : {false, true}) {
		for (const bool strafing : {false, true}) {
			Range range;
			CHECK(range.world->spawnPlayer(2) != nullptr);
			const int me = range.world->localPlayer();
			range.world->setZoomed(me, zoomed);
			game::SoldierInput input;
			(strafing ? input.strafe : input.throttle) = 1;
			game::GameWorld::PlayerInfo info;
			range.world->playerInfo(me, info);
			physics::Vec3 start = info.position;
			for (int i = 0; i < 60; ++i) {
				if (i == 30) {
					range.world->playerInfo(me, info);
					start = info.position;
				}
				range.world->setPlayerInput(input);
				range.world->tick(1 / 30.0f);
			}
			range.world->playerInfo(me, info);
			const physics::Vec3 d = info.position - start;
			const float speed = std::sqrt(d.x * d.x + d.z * d.z);
			CHECK(std::fabs(speed - (zoomed ? 1.5f : 3.9f)) < 0.1f);
		}
	}
}
