// Bots: AIDLL.dll's behaviour selection, sensing, aiming and strategy
// (src/AI/Behaviour, src/AI/Strategy, src/Game/Bots), checked against
// values derived from the decompilation; and, where $BF2142_GAME_DIR is
// set, the game's own AI scripts and a round on Cerbere_Landing (gpm_sp).
#include "AI/Ballistics.h"
#include "AI/Behaviour.h"
#include "AI/Formation.h"
#include "AI/NavMesh.h"
#include "AI/PathFollower.h"
#include "AI/Random.h"
#include "AI/Strategy.h"
#include "Console/Console.h"
#include "Console/ConsoleBinding.h"
#include "Game/Bots.h"
#include "Game/Director.h"
#include "Game/GameWorld.h"
#include "IO/File/FileManager.h"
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
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

using namespace dice::hfe;

namespace dice::hfe::game {
// Drives the real BotManager goal and act paths with deterministic snapshots.
struct BotManagerTestAccess {
	static void idleSquad(BotManager& m, int state = 0) { m.m_squads[{2, 1}].state = state; }
	static void squadArea(BotManager& m, int area) { m.m_squads[{2, 1}].area = area; }
	static auto& bot(BotManager& manager, int id) { return manager.m_bots[id]; }
	static void vehicles(BotManager& manager, const std::vector<GameWorld::VehicleInfo>& v) { manager.m_vehicles = v; }
	static void players(BotManager& manager, const std::vector<GameWorld::PlayerInfo>& p) { manager.m_players = p; }
	static bool driveTo(BotManager& manager, const GameWorld::PlayerInfo& self, const physics::Vec3& to, int id, SoldierInput& input) {
		return manager.drive(bot(manager, self.id), self, to, id, 1.0f / 30, input);
	}
	static void goal(BotManager& manager, const GameWorld::PlayerInfo& self) { manager.updateGoal(bot(manager, self.id), self); }
	static SoldierInput act(BotManager& manager, const GameWorld::PlayerInfo& self) {
		SoldierInput input;
		manager.act(bot(manager, self.id), self, input, 1.0f / 30);
		bot(manager, self.id).usedLast = input.use;
		return input;
	}
	static float seat(BotManager& manager, const GameWorld::PlayerInfo& self, uint32_t vehicle) {
		return manager.seatValue(bot(manager, self.id), self, vehicle, 0, true);
	}
	static void time(BotManager& manager, float t) { manager.m_time = t; }
	static bool repick(BotManager& manager, int id, const ai::BehaviourSetup& b, float u, size_t i) {
		return manager.repickFlag(bot(manager, id), b, u, i);
	}
	static void newPlan(BotManager& manager, const GameWorld::PlayerInfo& self, const std::string& last, bool done, int64_t choice) {
		manager.newPlan(bot(manager, self.id), self, last, done, choice);
	}
	static float idle(BotManager& manager, const GameWorld::PlayerInfo& self) {
		return manager.idleUrgency(bot(manager, self.id), self, 1, manager.m_players);
	}
	static void think(BotManager& manager, const GameWorld::PlayerInfo& self) {
		manager.think(bot(manager, self.id), self, manager.m_players);
	}
	static void heard(BotManager& manager, int id, int type, int sender) {
		BotManager::Bot::Radio radio;
		radio.type = type;
		radio.sender = sender;
		radio.at = manager.m_time;
		bot(manager, id).radio.push_back(radio);
	}
	// A get-in plan for a seat made by the bot, as think makes it on a new choice.
	static void plan(BotManager& manager, const GameWorld::PlayerInfo& self, uint32_t vehicle, int seat) {
		auto& b = bot(manager, self.id);
		const std::string last = b.pattern;
		b.pattern = "BBPChange";
		b.vehicleTarget = vehicle;
		b.seatTarget = seat;
		manager.newPlan(b, self, last, false, (static_cast<int64_t>(vehicle) << 8) | (seat + 2));
	}
	static bool flare(BotManager& manager, const GameWorld::PlayerInfo& self) {
		SoldierInput input;
		manager.useFlareOnLock(bot(manager, self.id), self, input);
		return input.flareFire;
	}
	static void attack(BotManager& manager, int area) { manager.m_sides[2].attacks = {area}; }
	static void addMine(BotManager& manager, uint32_t serial) { manager.m_mines[serial].active = true; }
	static size_t mines(const BotManager& manager) { return manager.m_mines.size(); }
	static void forget(BotManager& manager, uint32_t serial) { manager.forgetObject(serial); }
	static bool firePlanDrive(BotManager& manager, const GameWorld::PlayerInfo& self, const GameWorld::PlayerInfo& target, bool inSight) {
		BotManager::Known known;
		known.player = target.id;
		known.position = target.position;
		WeaponAi weapon;
		weapon.minRange = 0;
		weapon.maxRange = 100;
		SoldierInput input;
		return manager.driveFirePlan(bot(manager, self.id), self, target, known, inSight, weapon, false, 1.0f / 30, input);
	}
	static bool driversSee(const BotManager& manager, uint32_t object) { return manager.driversSee(object); }
	static bool firePlanHolds(const BotManager& manager, const GameWorld::PlayerInfo& self, const GameWorld::PlayerInfo& target) {
		return manager.firePlanHolds(self, target);
	}
	static void fire(BotManager& manager, const GameWorld::PlayerInfo& self) {
		SoldierInput input;
		manager.fire(bot(manager, self.id), self, input, 1.0f / 30);
	}
	static void planFire(BotManager& manager, const GameWorld::PlayerInfo& self) { manager.planFire(bot(manager, self.id), self, true); }
	// One round of the bot's own loop on a snapshot: Bot::think (the weights, the urgencies, the arbiter), then its plan.
	static void thinkAndAct(BotManager& manager, const GameWorld::PlayerInfo& self, const std::vector<GameWorld::PlayerInfo>& players) {
		manager.m_players = players;
		manager.think(bot(manager, self.id), self, players);
		act(manager, self);
	}
	static void routeVia(BotManager& manager, const GameWorld::PlayerInfo& self, int target, int map) {
		manager.routeVia(bot(manager, self.id), self, target, map);
	}
	static void drive(BotManager& manager, const GameWorld::PlayerInfo& self) {
		auto& b = bot(manager, self.id);
		SoldierInput input;
		manager.drive(b, self, b.goal, b.followId, 1.0f / 30, input);
		b.lastInput = input;
	}
	// The frame's follower refresh and search pass, for these players.
	static size_t refresh(BotManager& manager, const std::vector<GameWorld::PlayerInfo>& players) {
		manager.m_players = players;
		manager.m_playerIndex.clear();
		for (size_t i = 0; i < players.size(); ++i) {
			manager.m_playerIndex[players[i].id] = i;
		}
		manager.refreshFollowers();
		manager.searchFollowers();
		return manager.m_refreshCursor;
	}
};
}

namespace {

bool near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }
float horizontal2(const physics::Vec3& d) { return d.x * d.x + d.z * d.z; }

// The bot manager's frames for a while: a bot runs its plan on about half
// of them, thinks after 0.3 s (0.5 s with a plan) of them and senses when
// its turn comes (0x100c91c0, 0x100c95f0, 0x100c9980).
void settle(game::BotManager& bots, float seconds, game::GameWorld* world = nullptr)
{
	for (int tick = 0; tick < static_cast<int>(seconds * 30); ++tick) {
		bots.update(1 / 30.0f);
		if (world) {
			world->tick(1 / 30.0f);
		}
	}
}

// The Infantery set and modifier sets of AI/AIBehaviours.ai.
game::BotSettings scriptedSettings(Console& console)
{
	game::BotSettings settings;
	game::registerBotConsoleMethods(console, settings);
	std::string out;
	for (const char* line : {"aiSettings.createBehaviourModifiers UnitWeights", "aiSettings.setBehaviourModifier Idle 1.0",
			 "aiSettings.createBehaviourModifiers StandardWeights", "aiSettings.setBehaviourModifier Avoid 1.0",
			 "aiSettings.setBehaviourModifier MoveTo 1.0", "aiSettings.setBehaviourModifier Idle 0.1",
			 "aiSettings.setBehaviourModifier Fire 7.5", "aiSettings.setBehaviourModifier Change 1.9",
			 "aiSettings.setBehaviourModifier Revive 3.0", "aiSettings.createBehaviourModifiers AvoidInhibit",
			 "aiSettings.setBehaviourModifier MoveTo 0.3", "aiSettings.setBehaviourModifier MedicAssist 0.5",
			 "aiSettings.createUCConstant UCUnion 1.0", "aiSettings.createUCLinear UCFire -0.22 1.3",
			 "aiSettings.createUCXInverse UCScout 2.5 0.9 1.0 0.5",
			 "aiSettings.setVehicleBehaviour Infantery Avoid BBAvoid BBPAvoidCollisionInfantery 1 UCUnion AvoidInhibit",
			 "aiSettings.setVehicleBehaviour Infantery MoveTo BBMoveTo BBPGotoWaypointInfantery 4 UCUnion UnitWeights",
			 "aiSettings.setVehicleBehaviour Infantery Idle BBIdle BBPIdleInfantery 5 UCUnion UnitWeights",
			 "aiSettings.setVehicleBehaviour Infantery Fire BBFireInfantery BBPFireInfantery 4 UCFire UnitWeights",
			 "aiSettings.setVehicleDefaultBehaviour Infantery Idle", "aiSettings.setViewDistance 120"}) {
		console.execute(line, out);
	}
	return settings;
}

// scriptedSettings plus the Infantery set's assist behaviours and
// StandardWeights' MedicAssist 3 (AI/AIBehaviours.ai).
game::BotSettings assistSettings(Console& console)
{
	game::BotSettings settings = scriptedSettings(console);
	std::string out;
	for (const char* line : {"aiSettings.setVehicleBehaviour Infantery MedicAssist BBMedicAssist BBPMedicAssist 10 UCUnion UnitWeights",
			 "aiSettings.setVehicleBehaviour Infantery AmmoAssist BBAmmoAssist BBPAmmoAssist 12 UCUnion UnitWeights",
			 "aiSettings.setVehicleBehaviour Infantery RepairVehicle BBRepairVehicle BBPRepairVehicle 10 UCUnion UnitWeights",
			 "aiSettings.setVehicleBehaviour Infantery c4 BBC4 BBPC4 11 UCUnion UnitWeights"}) {
		console.execute(line, out);
	}
	settings.modifiers["StandardWeights"]["MedicAssist"] = 3;
	return settings;
}

// Flat ground, a control point per team 200 m apart (PAC's at +x), rifles
// that kill in three hits, and bots placed where a test wants them.
struct Field {
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	io::FileManager files;
	physics::CollisionTemplateManager collisionTemplates;
	std::unique_ptr<game::GameWorld> world;
	std::vector<std::string> events;
	physics::MaterialManager materials;

	Field() : Field(nullptr) {}
	// `setup` runs before the world is made (static objects, materials);
	// with one the world takes the field's materials.
	explicit Field(const std::function<void(Field&)>& setup)
	{
		templates.registerType(3, "Soldier");
		for (const char* name : {"us_light_soldier", "pac_light_soldier"}) {
			templates.create("Soldier", name)->settings()["armor.maxHitPoints"] = "100";
		}
		for (const char* name : {"eu_ar_rifle", "as_ar_rifle"}) {
			world::ObjectTemplate* rifle = templates.create("GenericFireArm", name);
			rifle->settings()["itemIndex"] = "3";
			rifle->settings()["aiTemplate"] = name; // the AI's weaponTemplate, where a test makes one
			rifle->settings()["projectileTemplate"] = "bullet";
			rifle->settings()["velocity"] = "300";
			rifle->settings()["fire.roundsPerMinute"] = "600";
			rifle->settings()["ammo.magSize"] = "30";
			rifle->settings()["ammo.nrOfMags"] = "50";
			// As the shipped rifles: a SoldierDeviationComp (no deviation of its
			// own here), which carries the bots' AI deviation.
			rifle->components().push_back("SoldierDeviationComp");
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
		if (setup) {
			setup(*this);
		}
		world = std::make_unique<game::GameWorld>(templates, objects);
		world->enablePhysics(files, collisionTemplates,
			{[](float, float) { return 0.0f; }, [](float, float, physics::Vec3& normal) {
				 normal = {0, 1, 0};
				 return 0.0f;
			 }},
			setup ? &materials : nullptr);
		world->setEventSink([this](const std::string& event, const game::ScriptArgs&) { events.push_back(event); });
		world->autoRespawn = false;
		world->startRound();
	}
	int soldier(int team, bool ai, float x, float z)
	{
		const int id = world->addPlayer(team == 1 ? "Pac" : "Eu", team, ai);
		world->spawnSoldier(id);
		game::GameWorld::PlayerInfo info;
		world->playerInfo(id, info);
		world->setSoldierPosition(info.soldier, {x, 0, z});
		return id;
	}
	void move(int player, float x, float z)
	{
		game::GameWorld::PlayerInfo info;
		world->playerInfo(player, info);
		world->setSoldierPosition(info.soldier, {x, 0, z});
	}
	int fired(int player) { const auto r = world->playerRounds(player, false, false); return r.empty() ? 0 : r[0].count; }
	int hits(int player) { const auto r = world->playerRounds(player, true, false); return r.empty() ? 0 : r[0].count; }
};

// A single-leaf mesh of disconnected rectangular polygons.
ai::NavMesh goalTestMesh(const std::vector<std::array<float, 4>>& rectangles)
{
	ai::NavMesh mesh;
	mesh.minX = mesh.minZ = -500;
	mesh.maxX = mesh.maxZ = 500;
	mesh.rootSize = 1000;
	mesh.nodes.resize(1);
	mesh.nodes[0].leaf = true;
	mesh.nodes[0].polygonCount = static_cast<uint8_t>(rectangles.size());
	for (const auto& r : rectangles) {
		const uint32_t v = static_cast<uint32_t>(mesh.vertices.size());
		mesh.vertices.insert(mesh.vertices.end(), {{r[0], 0, r[1]}, {r[0], 0, r[3]}, {r[2], 0, r[3]}, {r[2], 0, r[1]}});
		ai::Polygon polygon;
		polygon.vertexCount = 4; polygon.costClass = 1; polygon.normal = {0, 1, 0};
		polygon.firstEdge = static_cast<uint32_t>(mesh.edgeVertices.size());
		mesh.polygons.push_back(polygon);
		mesh.leafPolygons.push_back(static_cast<uint32_t>(mesh.polygons.size() - 1));
		mesh.edgeVertices.insert(mesh.edgeVertices.end(), {v, v + 1, v + 2, v + 3});
		mesh.edgeNeighbours.insert(mesh.edgeNeighbours.end(), 4, -1);
	}
	return mesh;
}

} // namespace

// AI event 3/0x15 (the defuser's, 0x005d8ac0 -> 0x00894860): the mine
// manager takes the mine off at once (IAIMineManager slot 0x10,
// 0x1004b880), not at its next half-second check; other ids are no-ops.
TEST(Bots_ForgottenMineLeavesAtOnce)
{
	Field field;
	game::BotSettings settings;
	game::BotManager bots(*field.world, settings);
	using Access = game::BotManagerTestAccess;
	Access::addMine(bots, 7);
	Access::addMine(bots, 9);
	Access::forget(bots, 8);
	CHECK(Access::mines(bots) == 2);
	Access::forget(bots, 7);
	CHECK(Access::mines(bots) == 1);
}

TEST(Bots_ConsoleSkillUpdatesRunningManager)
{
	Field field;
	Console console;
	game::BotSettings settings;
	game::registerBotConsoleMethods(console, settings);
	std::string output;
	console.execute("aiSettings.setBotSkill 0.5", output);
	CHECK(near(settings.skill, 0.5f));
	{
		game::BotManager bots(*field.world, settings);
		bots.attach(settings);
		CHECK(near(bots.settings().skill, 0.5f));

		console.execute("aiSettings.setBotSkill 2", output);
		CHECK(near(bots.settings().skill, 1.0f));
		CHECK(near(settings.skill, 1.0f));

		console.execute("aiSettings.setBotSkill -1", output);
		CHECK(near(bots.settings().skill, 0.0f));
		CHECK(near(settings.skill, 0.0f));
	}
	CHECK(settings.manager == nullptr);
}

// A driver's order at an area's Vehicle order position, far from its
// flag, still has that area: retail looks the order's area up by the
// areas' score at that position (AIDLL 0x10078570 -> 0x10034a10, area slot
// 0x68) and heads for it through the area's goal for the Mobile part's map
// (0x1005d940 with 0x100a4330), the order position itself for a driver.
// The default path (no enhanced recovery).
TEST(Bots_DriverOrderAtTheVehiclePositionKeepsItsArea)
{
	Field field;
	game::BotSettings settings;
	ai::StrategicArea area;
	area.controlPoint = 1;
	area.hasOrderPosition[0] = area.hasOrderPosition[1] = true;
	area.orderPosition[0][0] = 100;
	area.orderPosition[1][0] = -10; // 110 m from the flag
	settings.strategy.areas.push_back(area);
	Console console;
	game::registerBotConsoleMethods(console, settings);
	std::string out;
	for (const char* line : {"aiTemplatePlugIn.create Mobile GoalCar_Mobile", "aiTemplatePlugIn.maxSpeed 20",
			 "aiTemplate.create GoalCar", "aiTemplate.addType ITGround", "aiTemplate.addPlugIn GoalCar_Mobile"}) console.execute(line, out);
	game::BotManager bots(*field.world, settings);
	game::BotManagerTestAccess::attack(bots, 0);
	const int id = field.soldier(2, true, -30, 0);
	auto* car = field.templates.create("PlayerControlObject", "goal_test_car");
	car->settings()["aiTemplate"] = "GoalCar";
	car->settings()["seatInformation"] = "goal_test_car 0/0/0 0/0/0";
	car->children().push_back({"goal_test_engine", {}, {}});
	field.templates.create("Engine", "goal_test_engine")->settings()["engineType"] = "194";
	const uint32_t vehicle = field.objects.create(car, {-30, 0, 0})->id();
	game::GameWorld::PlayerInfo self;
	CHECK(field.world->playerInfo(id, self));
	self.vehicle = vehicle; self.driving = true; self.seat = 0; self.position = {-30, 0, 0};
	game::GameWorld::VehicleInfo v {};
	v.object = vehicle; v.position = self.position; v.working = true; v.forward = {0, 0, 1};
	v.boxMin = {-1, -1, -2}; v.boxMax = {1, 1, 2};
	game::BotManagerTestAccess::vehicles(bots, {v});
	game::BotManagerTestAccess::goal(bots, self);
	auto& bot = game::BotManagerTestAccess::bot(bots, id);
	CHECK(bot.hasGoal && bot.goalOrder == 0 && bot.goalMap == 1 && bot.goalControlPoint == 1);
	CHECK(!bot.vehicleApproach && near(bot.goal.x, -10));
}

TEST(Bots_GoalRecoveryManagerIntegration)
{
	Field field;
	game::BotSettings settings;
	static const bool recovery = true; // enhanced.botRecovery: the driver's reachable-approach goal (retail 0x1005d940 heads for the order position itself)
	settings.enhanced = &recovery;
	ai::StrategicArea area;
	area.controlPoint = 1;
	area.hasOrderPosition[0] = area.hasOrderPosition[1] = true;
	area.orderPosition[0][0] = 100;
	area.orderPosition[1][0] = -10; // deliberately 110 m from the flag
	settings.strategy.areas.push_back(area);
	Console console;
	game::registerBotConsoleMethods(console, settings);
	std::string out;
	for (const char* line : {"aiTemplatePlugIn.create Mobile GoalCar_Mobile", "aiTemplatePlugIn.maxSpeed 20",
			 "aiTemplate.create GoalCar", "aiTemplate.addType ITGround", "aiTemplate.addPlugIn GoalCar_Mobile"}) console.execute(line, out);
	game::BotManager bots(*field.world, settings);
	game::BotManagerTestAccess::attack(bots, 0);
	const int id = field.soldier(2, true, -30, 0);
	auto* car = field.templates.create("PlayerControlObject", "goal_test_car");
	car->settings()["aiTemplate"] = "GoalCar";
	car->settings()["seatInformation"] = "goal_test_car 0/0/0 0/0/0";
	car->children().push_back({"goal_test_engine", {}, {}});
	field.templates.create("Engine", "goal_test_engine")->settings()["engineType"] = "194";
	const uint32_t vehicle = field.objects.create(car, {-30, 0, 0})->id();
	game::GameWorld::PlayerInfo self;
	CHECK(field.world->playerInfo(id, self));
	self.vehicle = vehicle; self.driving = true; self.seat = 0; self.position = {-30, 0, 0};
	game::GameWorld::VehicleInfo v {};
	v.object = vehicle; v.position = self.position; v.working = true; v.forward = {0, 0, 1};
	v.boxMin = {-1, -1, -2}; v.boxMax = {1, 1, 2};
	game::BotManagerTestAccess::vehicles(bots, {v});
	auto vehicles = goalTestMesh({{-40, -10, 0, 10}, {90, -10, 110, 10}});
	auto infantry = goalTestMesh({{-200, -20, 200, 20}});
	bots.setVehicleNavMesh(&vehicles);
	bots.setNavMesh(&infantry);
	game::BotManagerTestAccess::goal(bots, self);
	auto& bot = game::BotManagerTestAccess::bot(bots, id);
	CHECK(bot.goalOrder == 0 && bot.goalMap == 1 && bot.vehicleApproach);
	CHECK(near(bot.goal.x, -10)); // authored position, not the disconnected flag
	CHECK(ai::findPath(infantry, {-10, 0, 0}, {100, 0, 0}).size() >= 2);
	CHECK(ai::findPath(vehicles, {-30, 0, 0}, {100, 0, 0}).empty());
	// A planned approach may fail during travel. A complete infantry route
	// from the actual stopped vehicle enables an early dismount.
	ai::FollowerSettings driver;
	driver.soldier = false; driver.options.vehicle = true;
	bot.follower.request(vehicles, {400, 0, 400}, {-10, 0, 0}, driver, 0);
	CHECK(bot.follower.failed());
	bot.followId = 1000;
	game::BotManagerTestAccess::drive(bots, self);
	CHECK(bot.vehicleApproach && near(bot.goal.x, -30) && !bot.follower.failed());
	bot.orderRegoal = true;
	game::BotManagerTestAccess::goal(bots, self);
	// The authored position is disconnected too: only a connected centroid may win.
	bots.liveSettings().strategy.areas[0].orderPosition[1][0] = 95;
	bot.orderRegoal = true;
	game::BotManagerTestAccess::goal(bots, self);
	CHECK(bot.goalOrder == 0 && bot.vehicleApproach && bot.goal.x < 0);
	// An infantry island prevents dismount: reject the objective for 30 s.
	auto disconnectedInfantry = goalTestMesh({{-200, -20, 0, 20}, {90, -20, 200, 20}});
	bots.setNavMesh(&disconnectedInfantry);
	bot.orderRegoal = true;
	game::BotManagerTestAccess::goal(bots, self);
	CHECK(!bot.vehicleApproach && bot.rejectedVehiclePoints.count(1) == 1);
	CHECK(near(bot.goal.x, -30));
	game::BotManagerTestAccess::goal(bots, self); // no reachable alternative: hold, do not retry each frame
	CHECK(bot.rejectedVehiclePoints.count(1) == 1 && !bot.orderRegoal);
	game::BotManagerTestAccess::time(bots, 31);
	bots.setNavMesh(&infantry);
	game::BotManagerTestAccess::goal(bots, self);
	CHECK(bot.rejectedVehiclePoints.empty() && bot.vehicleApproach);
	bot.follower.request(vehicles, {400, 0, 400}, {-10, 0, 0}, driver, 0);
	bot.followId = 1000;
	bots.setNavMesh(&disconnectedInfantry);
	game::BotManagerTestAccess::drive(bots, self);
	CHECK(!bot.vehicleApproach && bot.rejectedVehiclePoints.count(1) == 1 && bot.orderRegoal);
	game::BotManagerTestAccess::time(bots, 62);
	bots.setNavMesh(&infantry);
	game::BotManagerTestAccess::goal(bots, self);
	CHECK(bot.vehicleApproach);
	// Recheck the actual arrival, which may be up to 6 m from the planned
	// point. If it cannot reach infantry navigation, stop and reject it.
	bots.setNavMesh(&disconnectedInfantry);
	bot.goal = {-25, 0, 0};
	game::BotManagerTestAccess::act(bots, self);
	CHECK(!bot.vehicleApproach && bot.rejectedVehiclePoints.count(1) == 1 && near(bot.goal.x, -30));
	game::BotManagerTestAccess::time(bots, 93);
	bots.setNavMesh(&infantry);
	game::BotManagerTestAccess::goal(bots, self);
	CHECK(bot.vehicleApproach);
	// An exit request which did not change the observed seat is not abandonment.
	v.position = bot.goal; self.position = bot.goal;
	game::BotManagerTestAccess::vehicles(bots, {v});
	bot.via.clear();
	const auto first = game::BotManagerTestAccess::act(bots, self);
	CHECK(first.use && bot.abandonedVehicle == 0);
	const auto failedExit = game::BotManagerTestAccess::act(bots, self);
	CHECK(!failedExit.use && bot.abandonedVehicle == 0 && bot.approachExitRequested == 0);
	const auto retry = game::BotManagerTestAccess::act(bots, self);
	CHECK(retry.use && bot.abandonedVehicle == 0);
	// Observe an exit and use the manager's actual refresh and seat valuation.
	self.vehicle = 0; self.driving = false; self.seat = -1;
	game::BotManagerTestAccess::goal(bots, self);
	CHECK(bot.goalMap == 0 && !bot.vehicleApproach);
	game::BotManagerTestAccess::act(bots, self);
	CHECK(bot.abandonedVehicle == vehicle && near(bot.abandonedAt, 93));
	CHECK(game::BotManagerTestAccess::seat(bots, self, vehicle) == 0);
	game::BotManagerTestAccess::time(bots, 124);
	CHECK(game::BotManagerTestAccess::seat(bots, self, vehicle) != 0);
	// If another point is reachable, the rejected order gives way to it.
	game::BotManager alternate(*field.world, settings);
	game::BotManagerTestAccess::attack(alternate, 0);
	auto wideVehicles = goalTestMesh({{-120, -10, 0, 10}, {90, -10, 110, 10}});
	alternate.setVehicleNavMesh(&wideVehicles);
	alternate.setNavMesh(&disconnectedInfantry);
	self.vehicle = vehicle; self.driving = true; self.seat = 0; self.position = {-30, 0, 0};
	v.position = self.position;
	game::BotManagerTestAccess::vehicles(alternate, {v});
	game::BotManagerTestAccess::goal(alternate, self);
	auto& alternateBot = game::BotManagerTestAccess::bot(alternate, id);
	CHECK(alternateBot.rejectedVehiclePoints.count(1) == 1);
	game::BotManagerTestAccess::goal(alternate, self);
	CHECK(alternateBot.goal.x < -70 && alternateBot.goalOrder == -1);
	// A connected infantry route beyond the 400 m walking budget is rejected.
	game::BotManager tooFar(*field.world, settings);
	game::BotManagerTestAccess::attack(tooFar, 0);
	auto longVehicles = goalTestMesh({{-400, -10, 0, 10}, {90, -10, 110, 10}});
	auto longInfantry = goalTestMesh({{-450, -20, 200, 20}});
	tooFar.setVehicleNavMesh(&longVehicles);
	tooFar.setNavMesh(&longInfantry);
	self.position = {-350, 0, 0}; v.position = self.position;
	game::BotManagerTestAccess::vehicles(tooFar, {v});
	game::BotManagerTestAccess::goal(tooFar, self);
	auto& farBot = game::BotManagerTestAccess::bot(tooFar, id);
	CHECK(farBot.vehicleApproach);
	farBot.follower.request(longVehicles, {400, 0, 400}, {-10, 0, 0}, driver, 0);
	farBot.followId = 1000;
	game::BotManagerTestAccess::drive(tooFar, self);
	CHECK(!farBot.vehicleApproach && farBot.rejectedVehiclePoints.count(1) == 1);
}

TEST(Bots_EnhancedStuckDriverGetsOut)
{
	Field field;
	game::BotSettings settings;
	game::BotManager bots(*field.world, settings);
	const int id = field.soldier(2, true, -30, 0);
	auto* car = field.templates.create("PlayerControlObject", "stuck_test_car");
	car->settings()["seatInformation"] = "stuck_test_car 0/0/0 0/0/0";
	const uint32_t vehicle = field.objects.create(car, {-30, 0, 0})->id();
	game::GameWorld::PlayerInfo self;
	CHECK(field.world->playerInfo(id, self));
	self.vehicle = vehicle; self.driving = true; self.seat = 0; self.position = {-30, 0, 0};
	game::GameWorld::VehicleInfo v {};
	v.object = vehicle; v.position = self.position; v.working = true; v.forward = {0, 0, 1};
	v.boxMin = {-1, -1, -2}; v.boxMax = {1, 1, 2};
	game::BotManagerTestAccess::vehicles(bots, {v});
	auto vehicles = goalTestMesh({{-40, -10, 0, 10}});
	bots.setVehicleNavMesh(&vehicles);
	auto& bot = game::BotManagerTestAccess::bot(bots, id);
	ai::FollowerSettings driver;
	driver.soldier = false; driver.options.vehicle = true;
	const auto wedge = [&] { // a route, then 21 s trying without moving 4 m
		bot.follower.reset();
		bot.follower.request(vehicles, {-30, 0, 0}, {-5, 0, 0}, driver, 0);
		bot.follower.progress({-30, 0, 0}, 1, 0);
		bot.follower.progress({-29, 0, 0}, 1, 21);
		bot.goal = {-5, 0, 0};
		bot.followId = 1000;
		bot.followTo = {-5, 0, 0}; // as follow() records the request
	};
	wedge();
	CHECK(bot.follower.failed() && bot.follower.stuck());
	// The switch off: the move fails and the flag stays (the same goal, the
	// route standing); no exit.
	game::BotManagerTestAccess::time(bots, 21);
	game::BotManagerTestAccess::drive(bots, self);
	CHECK(bot.stuckExit == 0 && bot.follower.stuck() && bot.moveFailed);
	// A route that can't be planned is not stuck: no exit, enhanced or not.
	bool enhanced = true;
	bots.liveSettings().enhanced = &enhanced;
	bot.follower.reset();
	bot.follower.request(vehicles, {-30, 0, 0}, {300, 0, 300}, driver, 0);
	CHECK(bot.follower.failed() && !bot.follower.stuck());
	bot.goal = {300, 0, 300};
	bot.followId = 1000;
	game::BotManagerTestAccess::drive(bots, self);
	CHECK(bot.stuckExit == 0);
	// Enhanced with enhanced.botRecovery off (the parity check): no exit.
	bool recovery = false;
	bots.liveSettings().botRecovery = &recovery;
	wedge();
	game::BotManagerTestAccess::drive(bots, self);
	CHECK(bot.stuckExit == 0);
	// enhanced.botRecovery on: the stuck driver stops and presses use until it is out.
	recovery = true;
	wedge();
	game::BotManagerTestAccess::drive(bots, self);
	CHECK(bot.stuckExit == vehicle && bot.followId == -1);
	const auto press = game::BotManagerTestAccess::act(bots, self);
	CHECK(press.use && bot.approachExitRequested == vehicle);
	// Out: abandoned, so no seat value for 30 s.
	self.vehicle = 0; self.driving = false; self.seat = -1;
	game::BotManagerTestAccess::act(bots, self);
	CHECK(bot.stuckExit == 0 && bot.abandonedVehicle == vehicle);
	CHECK(game::BotManagerTestAccess::seat(bots, self, vehicle) == 0);
	// A bot riding along gets out with the driver.
	const int rider = field.soldier(2, true, -30, 2);
	game::GameWorld::PlayerInfo passenger;
	CHECK(field.world->playerInfo(rider, passenger));
	passenger.vehicle = vehicle; passenger.seat = 1; passenger.alive = true;
	self.vehicle = vehicle; self.driving = true; self.seat = 0;
	game::BotManagerTestAccess::players(bots, {self, passenger});
	auto& riding = game::BotManagerTestAccess::bot(bots, rider);
	wedge();
	game::BotManagerTestAccess::drive(bots, self);
	CHECK(riding.stuckExit == vehicle);
	CHECK(game::BotManagerTestAccess::act(bots, passenger).use);
}

// A driver wedged on a wall while its squad gives it a new goal every 9 s
// (0x100c0bb0: standing still over 4 m from it): each new goal is a new
// route request, which restarts the follower's 20 s test, so the follower
// is never stuck. enhanced.botRecovery's own watch still gets it out after
// 20 s without 4 m of progress; without the switch it stays, as retail.
TEST(Bots_EnhancedWedgedDriverGetsOutAcrossRequests)
{
	for (const bool on : {false, true}) {
		Field field;
		game::BotSettings settings;
		game::BotManager bots(*field.world, settings);
		const int id = field.soldier(2, true, -30, 0);
		auto* car = field.templates.create("PlayerControlObject", "wedged_test_car");
		car->settings()["seatInformation"] = "wedged_test_car 0/0/0 0/0/0";
		const uint32_t vehicle = field.objects.create(car, {-30, 0, 0})->id();
		game::GameWorld::PlayerInfo self;
		CHECK(field.world->playerInfo(id, self));
		self.vehicle = vehicle; self.driving = true; self.seat = 0; self.position = {-30, 0, 0};
		game::GameWorld::VehicleInfo v {};
		v.object = vehicle; v.position = self.position; v.working = true; v.forward = {1, 0, 0};
		v.boxMin = {-1, -1, -2}; v.boxMax = {1, 1, 2};
		game::BotManagerTestAccess::vehicles(bots, {v});
		auto vehicles = goalTestMesh({{-40, -10, 0, 10}});
		bots.setVehicleNavMesh(&vehicles);
		bool enhanced = true, recovery = on;
		bots.liveSettings().enhanced = &enhanced;
		bots.liveSettings().botRecovery = &recovery;
		auto& bot = game::BotManagerTestAccess::bot(bots, id);
		float exitAt = -1;
		for (int tick = 0; tick <= 30 * 25 && exitAt < 0; ++tick) {
			if (tick % (30 * 9) == 0) { // the squad's regoal: a new spot, a new request
				bot.goal = {-5, 0, tick % (30 * 18) ? 2.0f : -2.0f};
				bot.followId = 1000 + tick;
			}
			game::BotManagerTestAccess::time(bots, tick / 30.0f);
			game::BotManagerTestAccess::drive(bots, self); // the hull never moves
			game::BotManagerTestAccess::refresh(bots, {self});
			CHECK(!bot.follower.stuck());
			if (bot.stuckExit == vehicle) {
				exitAt = tick / 30.0f;
			}
		}
		std::fprintf(stderr, "  botRecovery %d: exit at %.1f s\n", on, exitAt);
		CHECK(on ? exitAt >= 20 && exitAt < 21 : exitAt < 0);
	}
}

// The refresh's round robin (0x100c6cc0): a bot that isn't due moves the
// cursor but doesn't count, and a frame looks at each bot once at most.
TEST(Bots_FollowerRefreshCountsOnlyTheRefreshed)
{
	Field field;
	game::BotSettings settings;
	game::BotManager bots(*field.world, settings);
	CHECK(game::BotManagerTestAccess::refresh(bots, {}) == 0); // no bots
	const auto mesh = goalTestMesh({{-40, -10, 40, 10}});
	std::vector<game::GameWorld::PlayerInfo> players(32);
	for (int i = 0; i < 32; ++i) {
		players[static_cast<size_t>(i)].id = 100 + i;
		game::BotManagerTestAccess::bot(bots, 100 + i);
	}
	// None due: every bot looked at, the cursor back where it was.
	CHECK(game::BotManagerTestAccess::refresh(bots, players) == 0);
	ai::FollowerSettings driver;
	driver.soldier = false; driver.options.vehicle = true;
	const auto route = [&](int id) {
		auto& follower = game::BotManagerTestAccess::bot(bots, id).follower;
		follower.request(mesh, {-30, 0, 0}, {30, 0, 0}, driver, 0);
		follower.steer(mesh, {-30, 0, 0}, 0);
	};
	const auto refreshed = [&] { // whose progress clock ran out: stuck at 21 s, input held
		int n = 0;
		for (int i = 0; i < 32; ++i) {
			n += game::BotManagerTestAccess::bot(bots, 100 + i).follower.stuck();
		}
		return n;
	};
	const auto wind = [&](int id) { // one refresh from being flagged
		auto& bot = game::BotManagerTestAccess::bot(bots, id);
		bot.follower.reset();
		route(id);
		bot.follower.progress({0, 0, 1}, 1, 0);
		bot.follower.steer(mesh, {0, 0, 1}, 21);
		bot.lastInput.throttle = 1;
		players[static_cast<size_t>(id - 100)].position = {0, 0, 1};
	};
	game::BotManagerTestAccess::time(bots, 21);
	wind(117); // one of 32 under way: refreshed at the next frame, wherever the cursor is
	CHECK(refreshed() == 0);
	game::BotManagerTestAccess::refresh(bots, players);
	CHECK(refreshed() == 1);
	// All 32 under way: 32 / 16 + 1 a frame, each once.
	for (int i = 0; i < 32; ++i) {
		wind(100 + i);
	}
	for (int frame = 1; frame <= 10; ++frame) {
		game::BotManagerTestAccess::refresh(bots, players);
		CHECK(refreshed() == 3 * frame);
	}
	// Soldiers under way take turns too: of 16 vehicles and 16 soldiers, in
	// turn, a vehicle or two a frame, and all 16 after 32 / 3 frames.
	for (int i = 0; i < 32; ++i) {
		wind(100 + i);
		if (i % 2) {
			auto& soldier = game::BotManagerTestAccess::bot(bots, 100 + i).follower;
			soldier.reset();
			soldier.request(mesh, {-30, 0, 0}, {30, 0, 0}, ai::FollowerSettings(), 21);
			soldier.steer(mesh, {-30, 0, 0}, 21);
			CHECK(soldier.refreshDue(21));
		}
	}
	for (int frame = 1; frame <= 11; ++frame) {
		const int before = refreshed();
		game::BotManagerTestAccess::refresh(bots, players);
		CHECK(refreshed() - before <= 2);
	}
	CHECK(refreshed() == 16);
	// A player gone from the game doesn't count either.
	for (int i = 0; i < 32; ++i) {
		wind(100 + i);
	}
	game::BotManagerTestAccess::refresh(bots, {players[5]});
	CHECK(refreshed() == 1);
}

// enhanced.botRecovery and the progress clocks that now outlive a request:
// a driver flagged stuck gets out before the refresh clears the flag; one
// that halted 25 s for its goal and drives on isn't put out for it; one
// back at the wheel for the same goal starts with a new clock.
TEST(Bots_EnhancedRecoverySeesStuckOnce)
{
	Field field;
	game::BotSettings settings;
	game::BotManager bots(*field.world, settings);
	const int id = field.soldier(2, true, -30, 0);
	auto* car = field.templates.create("PlayerControlObject", "clock_test_car");
	car->settings()["seatInformation"] = "clock_test_car 0/0/0 0/0/0";
	const uint32_t vehicle = field.objects.create(car, {-30, 0, 0})->id();
	game::GameWorld::PlayerInfo self;
	CHECK(field.world->playerInfo(id, self));
	self.vehicle = vehicle; self.driving = true; self.seat = 0; self.position = {-30, 0, 0};
	game::GameWorld::VehicleInfo v {};
	v.object = vehicle; v.position = self.position; v.working = true; v.forward = {1, 0, 0};
	v.boxMin = {-1, -1, -2}; v.boxMax = {1, 1, 2};
	game::BotManagerTestAccess::vehicles(bots, {v});
	auto vehicles = goalTestMesh({{-40, -10, 0, 10}});
	bots.setVehicleNavMesh(&vehicles);
	bool enhanced = true, recovery = true;
	bots.liveSettings().enhanced = &enhanced;
	bots.liveSettings().botRecovery = &recovery;
	auto& bot = game::BotManagerTestAccess::bot(bots, id);
	bot.goal = {-5, 0, 0};
	bot.followId = 1000;
	float now = 0;
	const auto drive = [&](float seconds) { // on every other frame, as the bots run
		for (const float end = now + seconds; now < end && bot.stuckExit == 0;) {
			now += 2 / 30.0f;
			game::BotManagerTestAccess::time(bots, now);
			bot.wedgedSince = -1; // the other watch aside
			game::BotManagerTestAccess::drive(bots, self);
			game::BotManagerTestAccess::refresh(bots, {self});
		}
	};
	drive(1);
	now += 25; // halted
	drive(5);
	CHECK(bot.stuckExit == 0 && !bot.follower.stuck());
	const float from = now;
	drive(30);
	CHECK(bot.stuckExit == vehicle);
	CHECK(now - from > 14 && now - from < 21);
	bot.stuckExit = 0; // out and in again, for the same goal
	bot.followId = 1000;
	drive(5);
	CHECK(bot.stuckExit == 0 && !bot.follower.stuck());
}

// A vehicle move whose follower failed the no-progress test (0x10092bc0):
// it brakes and ends without arriving, the flag survives a request for the
// same goal while the route stands (0x10095fc0), another goal clears it, and
// a route that can't be planned stays a separate failure. The car (CarMoveTo)
// and the walker (MechMoveTo) alike. Retail's handling as emulated in
// work/suez-stall; not a claim of complete AI parity.
TEST(Bots_StuckVehicleMoveBrakesAndFails)
{
	for (const char* kind : {"Car", "Mech"}) {
		Field field;
		game::BotSettings settings;
		Console console;
		game::registerBotConsoleMethods(console, settings);
		std::string out;
		const std::string t = std::string("Stuck") + kind;
		for (const std::string& line : std::vector<std::string> {"aiTemplatePlugIn.create Mobile " + t + "_Mobile",
				 "aiTemplatePlugIn.maxSpeed 20", "aiTemplatePlugIn.create Unit " + t + "_Unit",
				 "aiTemplatePlugIn.equipmentTypeName " + std::string(kind), "aiTemplate.create " + t, "aiTemplate.addType ITGround",
				 "aiTemplate.addPlugIn " + t + "_Mobile", "aiTemplate.addPlugIn " + t + "_Unit"}) {
			console.execute(line, out);
		}
		game::BotManager bots(*field.world, settings);
		const int id = field.soldier(2, true, -30, 0);
		auto* tmpl = field.templates.create("PlayerControlObject", t);
		tmpl->settings()["aiTemplate"] = t;
		tmpl->settings()["seatInformation"] = t + " 0/0/0 0/0/0";
		const uint32_t vehicle = field.objects.create(tmpl, {-30, 0, 0})->id();
		game::GameWorld::PlayerInfo self;
		CHECK(field.world->playerInfo(id, self));
		self.vehicle = vehicle; self.driving = true; self.seat = 0; self.position = {-30, 0, 0};
		game::GameWorld::VehicleInfo v {};
		v.object = vehicle; v.position = self.position; v.working = true; v.forward = {0, 0, 1}; v.right = {1, 0, 0};
		v.velocity = {0, 0, 3}; // rolling ahead at 3 m/s
		v.boxMin = {-1, -1, -2}; v.boxMax = {1, 1, 2};
		game::BotManagerTestAccess::vehicles(bots, {v});
		auto mesh = goalTestMesh({{-40, -10, 0, 10}});
		bots.setVehicleNavMesh(&mesh);
		auto& bot = game::BotManagerTestAccess::bot(bots, id);
		ai::FollowerSettings driver;
		driver.soldier = false; driver.options.vehicle = true;
		const physics::Vec3 goal {-5, 0, 0};
		// Planned for the goal, then 21 s trying without moving 4 m.
		bot.follower.request(mesh, {-30, 0, 0}, {-5, 0, 0}, driver, 0);
		bot.follower.progress({-30, 0, 0}, 1, 0);
		bot.follower.progress({-29, 0, 0}, 1, 21);
		bot.followId = 1000; bot.followTo = goal; bot.followAt = 0;
		CHECK(bot.follower.stuck());
		game::BotManagerTestAccess::time(bots, 22);
		for (int tick = 0; tick < 3; ++tick) {
			game::SoldierInput input;
			input.throttle = 0.5f; input.strafe = 0.5f;
			CHECK(!game::BotManagerTestAccess::driveTo(bots, self, goal, 1000, input)); // the move is over
			CHECK(bot.moveFailed && bot.follower.stuck()); // not an arrival; the flag stands
			CHECK(input.strafe == 0);                       // no steering
			CHECK(std::string(kind) == "Car" ? input.throttle < 0 : input.throttle == 0); // the car brakes, the walker lets go
		}
		// Another goal clears it (0x100923a0) and the move runs again.
		game::SoldierInput input;
		CHECK(game::BotManagerTestAccess::driveTo(bots, self, {-8, 0, 5}, 1001, input));
		CHECK(!bot.moveFailed && !bot.follower.stuck() && !bot.follower.failed());
		// No path is a separate failure: braking, still running, never moveFailed.
		game::SoldierInput none;
		CHECK(game::BotManagerTestAccess::driveTo(bots, self, {300, 0, 300}, 1002, none));
		CHECK(!bot.moveFailed && bot.follower.failed() && !bot.follower.stuck());
	}
}

// The drivers' rays measure a stop in 3-D from the vehicle's origin, as
// the car's, tank's and mech's machines do (|hit - p|, 0x100e8170,
// 0x100de8a0, 0x100e1f20): an origin 0.8 m over the mesh, 2.2 m across from
// its edge, has 2.34 m of room, more than the 2.30 m a 2.45 m box needs.
TEST(Bots_DriveRayMeasuresStopIn3D)
{
	auto mesh = goalTestMesh({{-40, -10, 0, 10}});
	const ai::ClimbLimits climb;
	const ai::DriveRay stopped = ai::driveRay(mesh, {-2.2f, 0.8f, 0}, {10, 0.8f, 0}, climb);
	CHECK(!stopped.clear);
	CHECK(near(stopped.distance, std::sqrt(2.2f * 2.2f + 0.8f * 0.8f)));
	const ai::DriveRay open = ai::driveRay(mesh, {-20, 0.8f, 0}, {-30, 0.8f, 0}, climb);
	CHECK(open.clear);
}

// A deck of 2 m squares, x -20..40 and z 0..`depth`, with a hole (a wreck's
// cut in the vehicle mesh) at x 16..24, z 0..8; the squares are linked.
ai::NavMesh deckWithHole(int depth)
{
	ai::NavMesh mesh;
	mesh.minX = mesh.minZ = -500;
	mesh.maxX = mesh.maxZ = 500;
	mesh.rootSize = 1000;
	const int columns = 30, rows = depth / 2;
	for (int z = 0; z <= rows; ++z) {
		for (int x = 0; x <= columns; ++x) {
			mesh.vertices.push_back({-20.0f + 2 * x, 0, 2.0f * z});
		}
	}
	const auto vid = [&](int x, int z) { return static_cast<uint32_t>(z * (columns + 1) + x); };
	std::map<std::pair<uint32_t, uint32_t>, std::vector<uint32_t>> owners;
	for (int z = 0; z < rows; ++z) {
		for (int x = 0; x < columns; ++x) {
			const float x0 = -20.0f + 2 * x, z0 = 2.0f * z;
			if (x0 >= 16 && x0 < 24 && z0 < 8) {
				continue; // the hole
			}
			const uint32_t v[4] = {vid(x, z), vid(x, z + 1), vid(x + 1, z + 1), vid(x + 1, z)};
			ai::Polygon polygon;
			polygon.vertexCount = 4; polygon.costClass = 1; polygon.normal = {0, 1, 0};
			polygon.firstEdge = static_cast<uint32_t>(mesh.edgeVertices.size());
			const uint32_t index = static_cast<uint32_t>(mesh.polygons.size());
			mesh.polygons.push_back(polygon);
			mesh.leafPolygons.push_back(index);
			for (int k = 0; k < 4; ++k) {
				mesh.edgeVertices.push_back(v[k]);
				owners[{std::min(v[k], v[(k + 1) % 4]), std::max(v[k], v[(k + 1) % 4])}].push_back(index);
			}
		}
	}
	for (uint32_t p = 0; p < mesh.polygons.size(); ++p) {
		for (int k = 0; k < 4; ++k) {
			const uint32_t a = mesh.edgeVertices[p * 4 + k], b = mesh.edgeVertices[p * 4 + (k + 1) % 4];
			int32_t other = -1;
			for (const uint32_t q : owners[{std::min(a, b), std::max(a, b)}]) {
				other = q != p ? static_cast<int32_t>(q) : other;
			}
			mesh.edgeNeighbours.push_back(other);
		}
	}
	mesh.nodes.resize(1);
	mesh.nodes[0].leaf = true;
	mesh.nodes[0].polygonCount = static_cast<uint8_t>(mesh.polygons.size());
	return mesh;
}

// enhanced.cornerSteer's point (ai::cornerApproach): a FAV refused at a
// hole's corner, facing a steering point beyond it on a line that grazes the
// corner (the long bridge's wreck), gets a point that turns it 28 degrees
// or more away from the hole, on the free side; with a strip narrower than
// its body there is none.
TEST(Bots_CornerApproachTurnsAwayFromTheHole)
{
	ai::DriveSettings fav;
	fav.radius = 2.93f; fav.spaceNeededTweak = 1; fav.width = 2.3f; fav.length = 4.6f;
	const ai::ClimbLimits climb;
	const ai::Vec3 at {12, 0, 8.4f}, point {28, 0, 8.4f};
	{
		const ai::NavMesh mesh = deckWithHole(14); // a 6 m strip beside the hole
		CHECK(mesh.polygons.size() < 256);
		// The body's right side on the straight line runs into the hole.
		CHECK(!ai::driveRay(mesh, {12, 0, 7.25f}, {28, 0, 7.25f}, climb).clear);
		const std::optional<ai::Vec3> q = ai::cornerApproach(mesh, climb, fav, at, point);
		CHECK(q.has_value());
		if (q) {
			const float turn = std::acos(((q->x - at.x) * 16) / (16 * std::hypot(q->x - at.x, q->z - at.z)));
			CHECK(turn >= 27.9f * 3.14159265f / 180);
			CHECK(q->z > at.z); // away from the hole
			CHECK(mesh.findPolygon(*q) >= 0);
		}
	}
	{
		const ai::NavMesh mesh = deckWithHole(10); // 2 m beside the hole, under the 2.3 m body
		CHECK(!ai::cornerApproach(mesh, climb, fav, at, point).has_value());
	}
}

// enhanced.cornerSteer: a tank-wide body (5.3 m) beside the hole. Its full
// band can't stay half a width off a 6 m strip's borders, but the map's
// mesh already lies its generator radius inside the obstacles: narrowed
// by that, the search finds a point on the strip.
TEST(Bots_CornerApproachNarrowsTheBandByTheMeshRadius)
{
	ai::DriveSettings tank;
	tank.radius = 5.36f; tank.spaceNeededTweak = 1; tank.width = 5.31f; tank.length = 8.34f;
	const ai::ClimbLimits climb;
	const ai::NavMesh mesh = deckWithHole(14); // a 6 m strip beside the hole
	const ai::Vec3 at {10, 0, 11}, point {28, 0, 11};
	CHECK(!ai::cornerApproach(mesh, climb, tank, at, point).has_value());
	const std::optional<ai::Vec3> q = ai::cornerApproach(mesh, climb, tank, at, point, 4.35f);
	CHECK(q.has_value());
	if (q) {
		CHECK(mesh.findPolygon(*q) >= 0);
	}
	// A body no wider than the FAV's doesn't need it: the same point either way.
	ai::DriveSettings fav;
	fav.radius = 2.93f; fav.spaceNeededTweak = 1; fav.width = 2.3f; fav.length = 4.6f;
	const std::optional<ai::Vec3> a = ai::cornerApproach(mesh, climb, fav, {12, 0, 8.4f}, point);
	const std::optional<ai::Vec3> b = ai::cornerApproach(mesh, climb, fav, {12, 0, 8.4f}, point, 4.35f);
	CHECK(a.has_value() && b.has_value());
	if (a && b) {
		CHECK(a->x == b->x && a->z == b->z);
	}
}

TEST(Bots_GoalRecoveryConfirmedWorldExit)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	CHECK(gameDir != nullptr);
	if (!gameDir) return;
	Field field([&](Field& f) {
		f.files.setRootPath(gameDir);
		f.files.addSearchPath("mods/bf2142");
		Console console {&f.files};
		bindMethod(console, "fileManager.mountArchive", ConsoleAccess::Anyone,
			[&](std::string archive, std::string mountPoint, bool) { f.files.mountArchive(archive, mountPoint); }, 2);
		std::string out;
		CHECK(console.run("ServerArchives.con", {}, out));
		f.templates.registerType(7, "PlayerControlObject");
		f.templates.registerType(8, "EntryPoint");
		f.templates.registerType(9, "Engine");
		f.templates.registerType(10, "Spring");
		f.collisionTemplates.create("as_fav", "Objects/Vehicles/as_fav/");
		auto* car = f.templates.create("PlayerControlObject", "exit_test_car");
		car->settings()["hasMobilePhysics"] = "1";
		car->settings()["physicsType"] = "Mesh";
		car->settings()["collisionMesh"] = "as_fav";
		car->settings()["seatInformation"] = "exit_test_car 0/0.5/0.4 0/0/0";
		car->settings()["mass"] = "1800";
		car->settings()["aiTemplate"] = "ExitCar";
		car->children().push_back({"exit_test_entry", {-1.5f, 0, 0}, {}});
		car->children().push_back({"exit_test_engine", {0, -0.44f, 0}, {}});
		auto* engine = f.templates.create("Engine", "exit_test_engine");
		engine->settings()["engineType"] = "194";
		auto* wheel = f.templates.create("Spring", "exit_test_wheel");
		wheel->settings()["strength"] = "40"; wheel->settings()["damping"] = "8";
		for (float x : {-0.95f, 0.95f}) for (float z : {-1.4f, 1.6f}) engine->children().push_back({"exit_test_wheel", {x, -0.15f, z}, {}});
		f.templates.create("EntryPoint", "exit_test_entry")->settings()["entryRadius"] = "3";
	});
	const uint32_t vehicle = field.objects.create(field.templates.find("exit_test_car"), {3, 1.2f, 0}, {30, 0, 0})->id();
	const int id = field.soldier(2, true, 0, 0);
	for (int i = 0; i < 90; ++i) field.world->tick(1 / 30.0f);
	game::SoldierInput use;
	use.use = true;
	field.world->setInput(id, use);
	field.world->tick(1 / 30.0f);
	field.world->setInput(id, {});
	field.world->tick(1 / 30.0f);
	game::GameWorld::PlayerInfo self;
	CHECK(field.world->playerInfo(id, self));
	CHECK(self.vehicle == vehicle && self.driving);
	game::BotSettings settings;
	ai::StrategicArea area;
	area.controlPoint = 1; area.hasOrderPosition[0] = true; area.orderPosition[0][0] = 100;
	settings.strategy.areas.push_back(area);
	Console console;
	game::registerBotConsoleMethods(console, settings);
	std::string out;
	for (const char* line : {"aiTemplatePlugIn.create Mobile ExitCar_Mobile", "aiTemplatePlugIn.maxSpeed 20",
			 "aiTemplate.create ExitCar", "aiTemplate.addType ITGround", "aiTemplate.addPlugIn ExitCar_Mobile"}) console.execute(line, out);
	game::BotManager bots(*field.world, settings);
	game::BotManagerTestAccess::attack(bots, 0);
	auto infantry = goalTestMesh({{-200, -200, 200, 200}});
	bots.setNavMesh(&infantry);
	game::BotManagerTestAccess::vehicles(bots, field.world->vehicleList());
	auto& bot = game::BotManagerTestAccess::bot(bots, id);
	bot.hasGoal = true; bot.goalMap = 1; bot.goalOrder = 0; bot.goal = self.position;
	bot.vehicleApproach = true; bot.approachInfantryGoal = {100, 0, 0};
	game::SoldierInput requested = game::BotManagerTestAccess::act(bots, self);
	CHECK(requested.use && bot.abandonedVehicle == 0);
	field.world->setInput(id, requested);
	field.world->tick(1 / 30.0f);
	CHECK(field.world->playerInfo(id, self));
	CHECK(self.vehicle == 0); // the game, not the input request, confirms exit
	CHECK(!ai::findPath(infantry, {self.position.x, self.position.y, self.position.z}, {100, 0, 0}).empty());
	game::BotManagerTestAccess::goal(bots, self);
	CHECK(bot.goalMap == 0 && !bot.vehicleApproach);
	game::BotManagerTestAccess::act(bots, self);
	CHECK(bot.abandonedVehicle == vehicle);
	CHECK(game::BotManagerTestAccess::seat(bots, self, vehicle) == 0);
	game::BotManagerTestAccess::time(bots, 31);
	CHECK(game::BotManagerTestAccess::seat(bots, self, vehicle) > 0);
}

// An EMP'd vehicle keeps its crew: the AI's seat choice (AIDLL 0x1006c520) has no EMP input, so a bot driving a
// vehicle hit by an EMP blast (the APC's EMP launcher: detonation.isEMPWeapon) stays seated.
TEST(Bots_EmpDoesNotTurnDriverOut)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	CHECK(gameDir != nullptr);
	if (!gameDir) return;
	Field field([&](Field& f) {
		f.files.setRootPath(gameDir);
		f.files.addSearchPath("mods/bf2142");
		Console console {&f.files};
		bindMethod(console, "fileManager.mountArchive", ConsoleAccess::Anyone,
			[&](std::string archive, std::string mountPoint, bool) { f.files.mountArchive(archive, mountPoint); }, 2);
		std::string out;
		CHECK(console.run("ServerArchives.con", {}, out));
		f.templates.registerType(7, "PlayerControlObject");
		f.templates.registerType(8, "EntryPoint");
		f.templates.registerType(9, "Engine");
		f.templates.registerType(10, "Spring");
		f.collisionTemplates.create("as_fav", "Objects/Vehicles/as_fav/");
		auto* car = f.templates.create("PlayerControlObject", "emp_test_car");
		car->settings()["hasMobilePhysics"] = "1";
		car->settings()["physicsType"] = "Mesh";
		car->settings()["collisionMesh"] = "as_fav";
		car->settings()["seatInformation"] = "emp_test_car 0/0.5/0.4 0/0/0";
		car->settings()["mass"] = "1800";
		car->settings()["aiTemplate"] = "EmpCar";
		car->settings()["armor.takesEmpDamage"] = "1";
		car->children().push_back({"emp_test_entry", {-1.5f, 0, 0}, {}});
		car->children().push_back({"emp_test_engine", {0, -0.44f, 0}, {}});
		auto* engine = f.templates.create("Engine", "emp_test_engine");
		engine->settings()["engineType"] = "194";
		auto* wheel = f.templates.create("Spring", "emp_test_wheel");
		wheel->settings()["strength"] = "40"; wheel->settings()["damping"] = "8";
		for (float x : {-0.95f, 0.95f}) for (float z : {-1.4f, 1.6f}) engine->children().push_back({"emp_test_wheel", {x, -0.15f, z}, {}});
		f.templates.create("EntryPoint", "emp_test_entry")->settings()["entryRadius"] = "3";
		// The APC's EMP projectile (EU_APC_empLauncher_Projectile): radius 9, material 69.
		auto* emp = f.templates.create("GenericProjectile", "emp_test_projectile");
		emp->components().push_back("DefaultDetonationComp");
		emp->settings()["detonation.isEMPWeapon"] = "1";
		emp->settings()["detonation.explosionRadius"] = "9";
		emp->settings()["detonation.explosionMaterial"] = "69";
	});
	const uint32_t vehicle = field.objects.create(field.templates.find("emp_test_car"), {3, 1.2f, 0}, {30, 0, 0})->id();
	const int id = field.soldier(2, true, 0, 0);
	for (int i = 0; i < 90; ++i) field.world->tick(1 / 30.0f);
	game::SoldierInput use;
	use.use = true;
	field.world->setInput(id, use);
	field.world->tick(1 / 30.0f);
	field.world->setInput(id, {});
	field.world->tick(1 / 30.0f);
	game::GameWorld::PlayerInfo self;
	CHECK(field.world->playerInfo(id, self));
	CHECK(self.vehicle == vehicle && self.driving);
	game::BotSettings settings;
	Console console;
	game::registerBotConsoleMethods(console, settings);
	std::string out;
	for (const char* line : {"aiTemplatePlugIn.create Mobile EmpCar_Mobile", "aiTemplatePlugIn.maxSpeed 20",
			 "aiTemplate.create EmpCar", "aiTemplate.addType ITGround", "aiTemplate.addPlugIn EmpCar_Mobile"}) console.execute(line, out);
	game::BotManager bots(*field.world, settings);
	auto infantry = goalTestMesh({{-200, -200, 200, 200}});
	bots.setNavMesh(&infantry);
	game::BotManagerTestAccess::vehicles(bots, field.world->vehicleList());
	game::BotManagerTestAccess::act(bots, self);
	CHECK(!game::BotManagerTestAccess::act(bots, self).use); // seated and content before the blast
	// The blast on the vehicle (500 at its centre: EMP level 3), then a second.
	const physics::Vec3 at = field.world->vehicleList().front().position;
	CHECK(field.world->detonate("emp_test_projectile", at));
	CHECK(field.world->empLevel(vehicle) == 3);
	for (int i = 0; i < 30; ++i) {
		field.world->tick(1 / 30.0f);
		game::BotManagerTestAccess::vehicles(bots, field.world->vehicleList());
		CHECK(field.world->playerInfo(id, self));
		game::BotManagerTestAccess::time(bots, 10.0f + static_cast<float>(i)); // a second a step: the seat choice's waits pass
		game::BotManagerTestAccess::thinkAndAct(bots, self, field.world->playerList()); // the seat choice too
		CHECK(!game::BotManagerTestAccess::act(bots, self).use);
	}
	CHECK(field.world->vehicleList().front().working);
	CHECK(self.vehicle == vehicle && self.driving);
}

// UseFlareOnMissileLock (AIDLL 0x100d1e80): a heat round locks on the bot's ITAir vehicle; the bot
// presses PIFlareFire once, 1 s after the lock, and not again for the same round.
TEST(Bots_FlareOnMissileLock)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	CHECK(gameDir != nullptr);
	if (!gameDir) return;
	Field field([&](Field& f) {
		f.files.setRootPath(gameDir);
		f.files.addSearchPath("mods/bf2142");
		Console console {&f.files};
		bindMethod(console, "fileManager.mountArchive", ConsoleAccess::Anyone,
			[&](std::string archive, std::string mountPoint, bool) { f.files.mountArchive(archive, mountPoint); }, 2);
		std::string out;
		CHECK(console.run("ServerArchives.con", {}, out));
		f.templates.registerType(7, "PlayerControlObject");
		f.templates.registerType(8, "EntryPoint");
		f.templates.registerType(9, "Engine");
		f.templates.registerType(10, "Spring");
		f.collisionTemplates.create("as_fav", "Objects/Vehicles/as_fav/");
		auto* car = f.templates.create("PlayerControlObject", "flare_test_car");
		car->settings()["hasMobilePhysics"] = "1";
		car->settings()["physicsType"] = "Mesh";
		car->settings()["collisionMesh"] = "as_fav";
		car->settings()["seatInformation"] = "flare_test_car 0/0.5/0.4 0/0/0";
		car->settings()["mass"] = "1800";
		car->settings()["aiTemplate"] = "FlareCar";
		car->settings()["targetType"] = "TTHeat";
		car->children().push_back({"flare_test_entry", {-1.5f, 0, 0}, {}});
		car->children().push_back({"flare_test_engine", {0, -0.44f, 0}, {}});
		auto* engine = f.templates.create("Engine", "flare_test_engine");
		engine->settings()["engineType"] = "194";
		auto* wheel = f.templates.create("Spring", "flare_test_wheel");
		wheel->settings()["strength"] = "40"; wheel->settings()["damping"] = "8";
		for (float x : {-0.95f, 0.95f}) for (float z : {-1.4f, 1.6f}) engine->children().push_back({"flare_test_wheel", {x, -0.15f, z}, {}});
		f.templates.create("EntryPoint", "flare_test_entry")->settings()["entryRadius"] = "3";
		auto* round = f.templates.create("GenericProjectile", "flare_test_missile");
		for (const char* c : {"DefaultDetonationComp", "SeekClosestTargetComp", "DefaultFollowComp"}) round->components().push_back(c);
		round->settings()["seek.targetType"] = "TTHeat";
		round->settings()["seek.maxAngleLock"] = "360";
		round->settings()["seek.maxDistLock"] = "375";
		round->settings()["timeToLive"] = "20";
	});
	const uint32_t vehicle = field.objects.create(field.templates.find("flare_test_car"), {3, 1.2f, 0}, {30, 0, 0})->id();
	const int id = field.soldier(2, true, 0, 0);
	for (int i = 0; i < 90; ++i) field.world->tick(1 / 30.0f);
	game::SoldierInput use;
	use.use = true;
	field.world->setInput(id, use);
	field.world->tick(1 / 30.0f);
	field.world->setInput(id, {});
	field.world->tick(1 / 30.0f);
	game::GameWorld::PlayerInfo self;
	CHECK(field.world->playerInfo(id, self));
	CHECK(self.vehicle == vehicle);
	game::BotSettings settings;
	Console console;
	game::registerBotConsoleMethods(console, settings);
	std::string out;
	for (const char* line : {"aiTemplate.create FlareCar", "aiTemplate.addType ITAir"}) console.execute(line, out);
	game::BotManager bots(*field.world, settings);
	game::BotManagerTestAccess::time(bots, 5);
	CHECK(!game::BotManagerTestAccess::flare(bots, self)); // nothing locked yet
	const physics::Vec3 at = field.world->vehicleList().front().position;
	CHECK(field.world->launchProjectile("flare_test_missile", at + physics::Vec3 {0, 60, 200}, {0, -5, -20}));
	field.world->tick(1 / 30.0f);
	bool locked = false;
	for (const auto& p : field.world->projectiles()) locked = locked || (p.alive && p.lockedOn == vehicle);
	CHECK(locked);
	int presses = 0;
	float pressedAt = -1;
	for (int i = 0; i <= 90; ++i) {
		const float t = 5 + i / 30.0f;
		game::BotManagerTestAccess::time(bots, t);
		if (game::BotManagerTestAccess::flare(bots, self)) {
			++presses;
			pressedAt = t;
		}
	}
	CHECK(presses == 1);
	CHECK(pressedAt >= 6.0f && pressedAt < 6.05f);
}

// armor.empDamageIgnoreRadius (the gunships') drops the falloff, not the sphere query: an EMP far away
// leaves the vehicle alone (0x005a7ab0 only visits what the explosion's query finds), one inside its
// radius takes the modifier's share (explosionDamage 500 x 1 -> the armour's 2 steps).
TEST(Vehicles_EmpIgnoreRadiusStaysWithinBlast)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	CHECK(gameDir != nullptr);
	if (!gameDir) return;
	Field field([&](Field& f) {
		f.files.setRootPath(gameDir);
		f.files.addSearchPath("mods/bf2142");
		Console console {&f.files};
		bindMethod(console, "fileManager.mountArchive", ConsoleAccess::Anyone,
			[&](std::string archive, std::string mountPoint, bool) { f.files.mountArchive(archive, mountPoint); }, 2);
		std::string out;
		CHECK(console.run("ServerArchives.con", {}, out));
		f.templates.registerType(7, "PlayerControlObject");
		f.collisionTemplates.create("as_fav", "Objects/Vehicles/as_fav/");
		auto* car = f.templates.create("PlayerControlObject", "emp_far_car");
		car->settings()["hasMobilePhysics"] = "1";
		car->settings()["physicsType"] = "Mesh";
		car->settings()["collisionMesh"] = "as_fav";
		car->settings()["mass"] = "1800";
		car->settings()["armor.takesEmpDamage"] = "1";
		car->settings()["armor.empDamageNumStep"] = "2";
		car->settings()["armor.empDamageIgnoreRadius"] = "1";
		car->settings()["armor.empDamageIgnoreRadiusModifier"] = "1";
		auto* emp = f.templates.create("GenericProjectile", "emp_far_projectile");
		emp->components().push_back("DefaultDetonationComp");
		emp->settings()["detonation.isEMPWeapon"] = "1";
		emp->settings()["detonation.explosionRadius"] = "9";
		emp->settings()["detonation.explosionDamage"] = "500";
		emp->settings()["detonation.explosionMaterial"] = "69";
	});
	const uint32_t vehicle = field.objects.create(field.templates.find("emp_far_car"), {3, 1.2f, 0}, {30, 0, 0})->id();
	for (int i = 0; i < 30; ++i) field.world->tick(1 / 30.0f);
	const auto placed = field.objects.find(vehicle)->position(); // no seats: not in vehicleList()
	const physics::Vec3 at {placed.x, placed.y, placed.z};
	CHECK(field.world->detonate("emp_far_projectile", {at.x + 100, at.y, at.z}));
	CHECK(field.world->empLevel(vehicle) == 0);
	CHECK(field.world->detonate("emp_far_projectile", {at.x + 5, at.y, at.z}));
	CHECK(field.world->empLevel(vehicle) == 2);
}

TEST(Bots_UrgencyCurves)
{
	// aiSettings.createUCLinear UCFire -0.22 1.3 (0x10087ef0): max(0, -0.22 t + 1.3).
	const ai::UrgencyCurve fire {ai::UrgencyCurve::Kind::Linear, -0.22f, 1.3f, 0, 0};
	CHECK(near(fire.value(0), 1.3f) && near(fire.value(5), 0.2f) && fire.value(6) == 0);
	// createUCXInverse UCScout 2.5 0.9 1.0 0.5 (0x10087f50): 2.5 / (t + 0.9) + 0.5.
	const ai::UrgencyCurve scout {ai::UrgencyCurve::Kind::XInverse, 2.5f, 0.9f, 1.0f, 0.5f};
	CHECK(near(scout.value(0), 2.5f / 0.9f + 0.5f) && near(scout.value(4.1f), 1.0f));
	const ai::UrgencyCurve unit {ai::UrgencyCurve::Kind::Constant, 1.0f, 0, 0, 0};
	CHECK(unit.value(100) == 1);
}

TEST(Bots_FuzzyTable)
{
	// DAT_10139530 (built at 0x100cb6f0), read at round(x * 100).
	CHECK(ai::fuzzy(0) == 0 && ai::fuzzy(-1) == 0 && ai::fuzzy(2) == 1);
	CHECK(near(ai::fuzzy(0.1f), 0.292421f) && near(ai::fuzzy(0.18f), 0.5263579f));
	CHECK(near(ai::fuzzy(0.5f), 0.8947369f) && near(ai::fuzzy(1.0f), 0.9989368f)); // 100 reads entry 99
}

TEST(Bots_WeightsInhibitorsAndCurves)
{
	Console console;
	const game::BotSettings settings = scriptedSettings(console);
	const ai::VehicleSetup& infantry = settings.vehicle("Infantery");
	CHECK(infantry.behaviours.size() == 4 && infantry.defaultBehaviour == "Idle");
	const auto& personality = settings.modifiers.at("StandardWeights");
	ai::Arbitration state;
	// Before the first plan: the personality alone.
	std::vector<float> w = ai::behaviourWeights(infantry.behaviours, state, 0, personality, settings.modifiers, settings.curves);
	CHECK(w[0] == 1 && w[1] == 1 && near(w[2], 0.1f) && near(w[3], 7.5f));
	// Avoiding: AvoidInhibit holds MoveTo to 0.3.
	state.running = 0;
	state.replan = false;
	w = ai::behaviourWeights(infantry.behaviours, state, 0.1f, personality, settings.modifiers, settings.curves);
	CHECK(near(w[1], 0.3f) && near(w[3], 7.5f));
	// Firing: UCFire on the time since the last think (a tick).
	state.running = 3;
	w = ai::behaviourWeights(infantry.behaviours, state, 1 / 30.0f, personality, settings.modifiers, settings.curves);
	CHECK(near(w[3], 7.5f * (1.3f - 0.22f / 30)) && w[1] == 1);
}

TEST(Bots_ArbiterHysteresis)
{
	ai::Arbitration state;
	state.urgency = {0, 1.0f, 0.1f, 0};
	CHECK(ai::arbitrate(state, 2) == 1); // MoveTo
	// Within [0.87, 1.15] of the latched value nothing is picked anew.
	state.urgency = {0, 0.9f, 0.1f, 0};
	CHECK(ai::arbitrate(state, 2) == 1 && near(state.latched[1], 1.0f));
	state.urgency = {0, 0.9f, 1.02f, 0}; // Idle rises 10x: a new pick
	CHECK(ai::arbitrate(state, 2) == 2);
	// Fire appearing (0 -> 50) always picks again.
	state.urgency = {0, 0.9f, 1.02f, 50};
	CHECK(ai::arbitrate(state, 2) == 3);
	// Ties go to the first in the set; nothing above 0 runs the default.
	ai::Arbitration ties;
	ties.urgency = {0, 2, 2, 0};
	CHECK(ai::arbitrate(ties, 2) == 1);
	ai::Arbitration nothing;
	nothing.urgency = {0, 0, 0, 0};
	CHECK(ai::arbitrate(nothing, 2) == 2);
	CHECK(ai::urgencyChanged(1, 0.87f) == false && ai::urgencyChanged(1, 0.86f) && ai::urgencyChanged(1, 1.16f));
	CHECK(ai::urgencyChanged(0, 0) == false && ai::urgencyChanged(0, 0.1f) && ai::urgencyChanged(0.1f, 0));
}

// A behaviour's re-pick flag (the BB's +0x18, slot 0x10 0x100ccdb0) picks
// anew within the hysteresis band (0x100f7030); the pick (0x100f6f10)
// latches every urgency and leaves the flags to the next urgencies.
TEST(Bots_ArbiterRepickFlag)
{
	ai::Arbitration state;
	state.urgency = {0, 1.0f, 0.95f, 0};
	CHECK(ai::arbitrate(state, 2) == 1 && state.picked);
	state.urgency = {0, 0.9f, 1.0f, 0}; // both within [0.87, 1.15] of their latched values
	CHECK(ai::arbitrate(state, 2) == 1 && !state.picked);
	state.force = {0, 0, 1, 0};
	CHECK(ai::arbitrate(state, 2) == 2 && state.picked && near(state.latched[1], 0.9f));
	CHECK(ai::arbitrate(state, 2) == 2 && state.picked); // the flag stays until an urgency rewrites it
	state.force = {0, 0, 0, 0};
	CHECK(ai::arbitrate(state, 2) == 2 && !state.picked);
}

// The urgencies' flags and the plans built anew on a pick (each pattern's
// maker through 0x100cd090).
TEST(Bots_RepickFlagsAndNewPlans)
{
	Field field;
	game::BotSettings settings;
	game::BotManager bots(*field.world, settings);
	using BotManagerTestAccess = game::BotManagerTestAccess;
	game::GameWorld::PlayerInfo self;
	self.id = 7;
	self.team = 2;
	auto& bot = BotManagerTestAccess::bot(bots, self.id);
	bot.arbitration.choice.assign(4, ai::Arbitration::kNoChoice);
	ai::BehaviourSetup change, move, avoid, fire;
	change.pattern = "BBPChange";
	move.pattern = "BBPGotoWaypointInfantery";
	avoid.pattern = "BBPAvoidCollisionInfantery";
	fire.pattern = "BBPFireInfantery";
	// BBChange: a new choice (0x1006d45e) or one dropped (0x1006c797).
	bot.vehicleTarget = 40;
	bot.seatTarget = -1;
	CHECK(BotManagerTestAccess::repick(bots, self.id, change, 5, 0));
	CHECK(!BotManagerTestAccess::repick(bots, self.id, change, 5, 0));
	bot.vehicleTarget = 41;
	CHECK(BotManagerTestAccess::repick(bots, self.id, change, 5, 0));
	bot.seatTarget = 1; // another seat of it
	CHECK(BotManagerTestAccess::repick(bots, self.id, change, 5, 0));
	CHECK(!BotManagerTestAccess::repick(bots, self.id, change, 5, 0));
	CHECK(BotManagerTestAccess::repick(bots, self.id, change, 0, 0));
	CHECK(!BotManagerTestAccess::repick(bots, self.id, change, 0, 0));
	// BBMoveTo: the order's changed mark while it has an urgency
	// (0x10066c88), its goal dropped otherwise (0x10066c42).
	bot.orderChanged = true;
	CHECK(BotManagerTestAccess::repick(bots, self.id, move, 1, 1));
	bot.orderChanged = false;
	CHECK(!BotManagerTestAccess::repick(bots, self.id, move, 1, 1));
	CHECK(BotManagerTestAccess::repick(bots, self.id, move, 0, 1));
	CHECK(!BotManagerTestAccess::repick(bots, self.id, move, 0, 1));
	// BBAvoid: another object to avoid (0x10065173).
	bot.avoidObject = 12;
	CHECK(BotManagerTestAccess::repick(bots, self.id, avoid, 100, 2));
	bot.avoidObject = -1;
	CHECK(BotManagerTestAccess::repick(bots, self.id, avoid, 1000, 2));
	// BBFire: what its urgency set (no kept target).
	bot.forcePick = true;
	CHECK(BotManagerTestAccess::repick(bots, self.id, fire, 0, 3));
	bot.forcePick = false;
	CHECK(!BotManagerTestAccess::repick(bots, self.id, fire, 50, 3));

	// Avoid builds anew on every pick: a new spot to step to.
	bot.pattern = avoid.pattern;
	bot.avoidUntil = 100;
	BotManagerTestAccess::newPlan(bots, self, avoid.pattern, false, 12);
	CHECK(bot.avoidUntil < 0);
	// The get-in plan: req_pickup again for a new choice or a new plan, not
	// for its own plan kept.
	bot.pattern = change.pattern;
	bot.pickupAsked = true;
	BotManagerTestAccess::newPlan(bots, self, "BBPIdleInfantery", false, 5);
	CHECK(!bot.pickupAsked);
	bot.pickupAsked = true;
	BotManagerTestAccess::newPlan(bots, self, change.pattern, false, 5);
	CHECK(bot.pickupAsked);
	BotManagerTestAccess::newPlan(bots, self, change.pattern, false, 6);
	CHECK(!bot.pickupAsked);
	bot.pickupAsked = true;
	BotManagerTestAccess::newPlan(bots, self, change.pattern, true, 6); // its plan done
	CHECK(!bot.pickupAsked);
	// Revive: a fresh crouch-then-fire for another body.
	bot.pattern = "BBPRevive";
	BotManagerTestAccess::newPlan(bots, self, "BBPRevive", false, 3);
	bot.reviveShock = true;
	bot.target = 9; // Fire's target, not Revive's body
	BotManagerTestAccess::newPlan(bots, self, "BBPRevive", false, 3);
	CHECK(bot.reviveShock);
	BotManagerTestAccess::newPlan(bots, self, "BBPRevive", false, 4);
	CHECK(!bot.reviveShock);
	// MoveTo: a new plan looks at the goal; its own plan on a new order
	// only when the goal moved past 4 x the member's speed (no squad: 0).
	bot.pattern = move.pattern;
	bot.goal = {10, 0, 0};
	bot.look.pattern = move.pattern;
	BotManagerTestAccess::newPlan(bots, self, "BBPIdleInfantery", false, 1);
	CHECK(bot.look.pattern.empty() && bot.turnGoal.x == 10);
	bot.look.pattern = move.pattern;
	bot.orderChanged = true;
	BotManagerTestAccess::newPlan(bots, self, move.pattern, false, 1);
	CHECK(!bot.orderChanged && bot.look.pattern == move.pattern); // the same goal: kept
	bot.goal = {11, 0, 0};
	bot.orderChanged = true;
	BotManagerTestAccess::newPlan(bots, self, move.pattern, false, 1);
	CHECK(!bot.orderChanged && bot.look.pattern.empty() && bot.turnGoal.x == 11);
}

TEST(Bots_GotoUrgency)
{
	// 0x1008aaa0: r = max(ceil(radius), bot radius + 1); 0 inside r; else
	// clamp(d2 / (1.5 r^2), 0.1, 1) x the area's factor.
	bool arrived = false;
	const ai::GoalArea plain;
	CHECK(ai::gotoUrgency(1.0f, 0, 0.5f, plain, arrived) == 0 && arrived);
	CHECK(near(ai::gotoUrgency(2.5f, 0, 0.5f, plain, arrived), 2.5f / 3.375f) && !arrived);
	CHECK(near(ai::gotoUrgency(2.3f, 0, 0.5f, plain, arrived), 2.3f / 3.375f));
	CHECK(ai::gotoUrgency(400, 0, 0.5f, plain, arrived) == 1);
	CHECK(near(ai::gotoUrgency(2501, 50, 0.5f, plain, arrived), 2501 / 3750.0f)); // just outside a 50 m order
	ai::GoalArea attack;
	attack.exists = true;
	attack.teamHolds = false;
	CHECK(ai::gotoUrgency(400, 0, 0.5f, attack, arrived) == 2);
	ai::GoalArea held;
	held.exists = true;
	held.inside = true;
	held.radius = 50;
	CHECK(ai::gotoUrgency(400, 0, 0.5f, held, arrived) == 0);
	held.inside = false;
	CHECK(near(ai::gotoUrgency(60 * 60, 0, 0.5f, held, arrived), 1.0f));
	CHECK(near(ai::gotoUrgency(2500.2f, 0, 0.5f, held, arrived), 0.1f)); // d2 - 50^2 is next to nothing

	// A control point's area (0x100629e0): a square of its own radius, not
	// createFromControlPoint's 50 (Minsk's Ghost Town: radius 35).
	const ai::GoalArea corner = ai::controlPointArea(true, -34, 34, 35);
	CHECK(corner.exists && corner.teamHolds && corner.inside); // 48 m away, inside the square's corner
	CHECK(!ai::controlPointArea(true, -20, 35.5f, 35).inside);  // 40.7 m away, past its edge
	CHECK(near(corner.radius, 35 * std::sqrt(2.0f)));
	CHECK(ai::gotoUrgency(48 * 48, 0, 0.5f, corner, arrived) == 0);
	const ai::GoalArea edge = ai::controlPointArea(true, -20, 35.5f, 35);
	CHECK(near(ai::gotoUrgency(60 * 60, 0, 0.5f, edge, arrived), 1.0f));
	CHECK(!ai::controlPointArea(false, 0, 0, 20).teamHolds);
}

TEST(Bots_StrategyConditionsAndValues)
{
	ai::StrategySettings s;
	s.addDefaults();
	ai::SideStatus mine, theirs;
	// basicAttackEnemy: +-20 for each of "the enemy holds a point" and
	// "an area is neutral" (Crisp, Advisory).
	theirs.controlPoints = 1;
	mine.neutralAreas = 1;
	CHECK(ai::prerequisiteValue(s, "basicEnemyPrereq", mine, theirs) == 40);
	mine.neutralAreas = 0;
	CHECK(ai::prerequisiteValue(s, "basicEnemyPrereq", mine, theirs) == 0);
	theirs.controlPoints = 0;
	CHECK(ai::prerequisiteValue(s, "basicEnemyPrereq", mine, theirs) == -40);
	// basicGuard: 4 only with no enemy point and no neutral area (Required).
	CHECK(ai::prerequisiteValue(s, "guardPrereq", mine, theirs) == 4);
	theirs.controlPoints = 2;
	CHECK(ai::prerequisiteValue(s, "guardPrereq", mine, theirs) == 0);
	// Fuzzy conditions give the difference, FuzzySqr its signed square.
	ai::StrategyCondition fuzzy;
	fuzzy.conditional = ai::StrategyCondition::Conditional::FuzzySqr;
	fuzzy.compare = ai::StrategyCondition::Compare::EqualGreater;
	fuzzy.side = 1;
	fuzzy.type = 14;
	fuzzy.constant = 5;
	CHECK(ai::conditionValue(fuzzy, mine, theirs) == -9);
	// The pick sticks while no weight moves by 17 % down or 20 % up.
	CHECK(!ai::strategyWeightsChanged({40, 0}, {40, 0}) && !ai::strategyWeightsChanged({40, 0}, {35, 0}));
	CHECK(ai::strategyWeightsChanged({40, 0}, {48.5f, 0}) && ai::strategyWeightsChanged({40, 0}, {0, 4}));
	// Required strength: 2 x max(enemies, 1), x1.25 for areas not owned, the fraction dropped (0x1005f947: 2.5 is 2).
	CHECK(ai::requiredStrength(0, true) == 2 && ai::requiredStrength(3, true) == 6 && ai::requiredStrength(0, false) == 2);
	// basicAttackEnemy's modifiers: hostile points x10, neutral x12.
	const ai::Strategy& attack = s.strategies.at("basicAttackEnemy");
	CHECK(ai::modifiedTemperature(attack, 50, ai::AreaStatus::Hostile, true, false) == 500);
	CHECK(ai::modifiedTemperature(attack, 50, ai::AreaStatus::Neutral, true, false) == 600);
	CHECK(ai::modifiedTemperature(attack, 50, ai::AreaStatus::Owned, true, true) == 50);
	// Attack value: 100 v / d - 1.5 (frac + 1) x the enemies' strategic strength.
	ai::AreaState area;
	area.status = ai::AreaStatus::Hostile;
	area.temperature = 500;
	area.ownedNeighbour = area.hostileNeighbour = true;
	area.squadDistance = 100;
	CHECK(near(ai::attackValue(area), 500 - 1.5f));
	area.hostileNeighbour = false;
	area.neutralNeighbour = true;
	CHECK(near(ai::attackValue(area), 750 - 1.5f));
	area.ownedNeighbour = false;
	CHECK(ai::attackValue(area) == 0);
	ai::AreaState own;
	own.status = ai::AreaStatus::Owned;
	own.temperature = 500;
	own.enemyStrength = 8;
	own.hostileNeighbour = true;
	CHECK(near(ai::defenceValue(own), (8 + 500) * 2 * 1.5f));
	// The best n, then up to 2n with 0.8 of the n-th's value.
	const std::vector<int> picked = ai::selectAreas({{10, 0}, {100, 1}, {85, 2}, {50, 3}, {60, 4}}, 2, 0.8f);
	CHECK((picked == std::vector<int> {1, 2}));
	// Of equal values the later area comes first (0x100a1f20, then turned round by 0x100a11a0).
	CHECK(ai::selectAreas({{50, 0}, {50, 1}, {50, 2}}, 1, 0.8f) == std::vector<int>({2, 1}));
	const std::vector<int> more = ai::selectAreas({{10, 0}, {100, 1}, {85, 2}, {70, 3}, {69, 4}}, 2, 0.8f);
	CHECK((more == std::vector<int> {1, 2, 3, 4}));
}

TEST(Bots_ScriptsFillTheSettings)
{
	Console console;
	game::BotSettings settings = scriptedSettings(console);
	std::string out;
	for (const char* line : {"weaponTemplate.create eu_sni", "weaponTemplate.weaponType Sniper", "weaponTemplate.minRange 30.0",
			 "weaponTemplate.maxRange 125.0", "weaponTemplate.optimalRangePercentage 90", "weaponTemplate.setFiringPose Lying",
			 "weaponTemplate.setStrength Infantry 6.0", "aiStrategy.createConstantCondition c Fuzzy EqualGreater Enemy Ticket 3",
			 "aiStrategy.setConditionStrength AdvisoryPositive", "aiStrategy.createPrerequisite p", "aiStrategy.addCondition c 2",
			 "aiStrategy.createStrategy hold", "aiStrategy.NumberOfDefences 2", "aiStrategy.setStrategicObjectsModifier ControlPoint 10.0 Owned",
			 "aiStrategy.setStrategicObjectsModifier Front 3", "aiStrategy.setPrerequisite p", "ai.addSAIStrategy 2 hold",
			 "aiStrategicArea.createFromControlPoint A 301 50", "aiStrategicArea.layer 4",
			 "aiStrategicArea.createFromControlPoint B 302 50", "aiStrategicArea.setActive A",
			 "AIStrategicArea.addNeighbour B", "aiStrategicArea.addObjectTypeFlag ControlPoint",
			 "AIStrategicArea.setOrderPosition Infantry 19.7761/106.928/189.227", "aiStrategicArea.setSide 0",
			 "aiStrategicArea.addWayPoint -26.8967/95.053/148.488 Infantry A B"}) {
		console.execute(line, out);
	}
	const game::WeaponAi sniper = settings.weapon("EU_SNI");
	CHECK(sniper.type == game::WeaponAi::Sniper && sniper.minRange == 30 && sniper.maxRange == 125);
	CHECK(near(sniper.optimal, 0.9f) && sniper.firingPose == 3 && sniper.strength[0] == 6 && sniper.deviation == 14);
	CHECK(settings.weapon("Unl_Defibrillator").type == game::WeaponAi::Revive);
	const ai::StrategySettings& s = settings.strategy;
	CHECK(s.conditions.at("c").conditional == ai::StrategyCondition::Conditional::Fuzzy);
	CHECK(s.conditions.at("c").strength == ai::StrategyCondition::Strength::AdvisoryPositive && s.conditions.at("c").type == 13);
	const ai::Strategy& hold = s.strategies.at("hold");
	CHECK(hold.defences == 2 && hold.modifiers[0][ai::kTypeControlPoint] == 10 && hold.modifiers[1][ai::kTypeControlPoint] == 1);
	CHECK(hold.modifiers[0][ai::kTypeFront] == 3 && hold.modifiers[2][ai::kTypeFront] == 3 && hold.prerequisite == "p");
	CHECK(s.sideStrategies.at(2) == std::vector<std::string> {"hold"});
	CHECK(s.areas.size() == 2 && s.areas[0].layer == 4 && s.areas[0].neighbours == std::vector<std::string> {"B"});
	CHECK(s.areas[0].controlPointFlag && s.areas[0].hasOrderPosition[0] && near(s.areas[0].orderPosition[0][2], 189.227f, 1e-3f));
	CHECK(s.waypoints.size() == 1 && s.waypoints[0].from == "A" && s.waypoints[0].to == "B");
}

// The objects' AI templates (Objects/**/ai/Objects.ai): plug-ins made
// first, then the template that lists them; a seat's PlayerControlObject
// names its template (ObjectTemplate.aiTemplate).
TEST(Bots_AiTemplatesFillTheSettings)
{
	Console console;
	game::BotSettings settings = scriptedSettings(console);
	std::string out;
	for (const char* line : {"aiTemplatePlugIn.create Mobile AS_FAV_Mobile", "aiTemplatePlugIn.setPathfindingMap Vehicle",
			 "aiTemplatePlugIn.maxSpeed 30.0", "aiTemplatePlugIn.speedAtZeroSpace 3", "aiTemplatePlugIn.backingSpeed 7",
			 "aiTemplatePlugIn.brakeDistance 25", "aiTemplatePlugIn.lookAheadTime 1.5",
			 "aiTemplatePlugIn.angleSlowDownScale 1.8", "aiTemplatePlugIn.create Physical AS_FAV_Physical",
			 "aiTemplatePlugIn.setStrType LightArmour", "aiTemplatePlugIn.create Unit AS_FAV_Unit",
			 "aiTemplatePlugIn.equipmentTypeName Car", "aiTemplatePlugIn.create ControlInfo AS_FAV_Ctrl",
			 "aiTemplatePlugIn.yawScale 2.0", "aiTemplate.create AS_FAV", "aiTemplate.addType ITGround",
			 "aiTemplate.basicTemp 8", "aiTemplate.addPlugIn AS_FAV_Mobile", "aiTemplate.addPlugIn AS_FAV_Physical",
			 "aiTemplate.addPlugIn AS_FAV_Ctrl", "aiTemplate.addPlugIn AS_FAV_Unit"}) {
		console.execute(line, out);
	}
	const game::AiPlugin* unit = settings.plugin("as_fav", "Unit");
	CHECK(unit && unit->equipmentType == "Car");
	const game::AiPlugin* mobile = settings.plugin("AS_FAV", "mobile");
	CHECK(mobile && mobile->maxSpeed == 30 && mobile->speedAtZeroSpace == 3 && mobile->backingSpeed == 7);
	CHECK(mobile && mobile->brakeDistance == 25 && near(mobile->lookAheadTime, 1.5f) && near(mobile->angleSlowDownScale, 1.8f));
	CHECK(mobile && mobile->pathfindingMap == "Vehicle");
	const game::AiPlugin* physical = settings.plugin("AS_FAV", "Physical");
	CHECK(physical && physical->strengthType == 1);
	const game::AiPlugin* control = settings.plugin("AS_FAV", "ControlInfo");
	CHECK(control && near(control->yawScale, 2.0f));
	CHECK(settings.aiTemplates.at("as_fav").basicTemp == 8 && !settings.plugin("AS_FAV", "Armament"));
}

// The ControlInfo plug-in (BF2142.exe 0x00891d80 and the setters after
// 0x008856e1): the constructor's gains, the inputs as c_PI indices with
// their masks, and the camera-relative limits in radians clamped to +-pi.
TEST(Bots_ControlInfoTuning)
{
	Console console;
	game::BotSettings settings = scriptedSettings(console);
	std::string out;
	for (const char* line : {"aiTemplatePlugIn.create ControlInfo Plain_Ctrl", "aiTemplatePlugIn.create ControlInfo Gun_Ctrl",
			 "aiTemplatePlugIn.driveTurnControl PIYaw", "aiTemplatePlugIn.driveThrottleControl PIThrottle",
			 "aiTemplatePlugIn.aimHorizontalControl PIMouseLookX", "aiTemplatePlugIn.lookVerticalControl PIMouseLookY",
			 "aiTemplatePlugIn.lookHorizontalControl PIRoll", "aiTemplatePlugIn.proportionalConstant -4",
			 "aiTemplatePlugIn.derivativeConstant -1", "aiTemplatePlugIn.angleSpeedConstant 0.5",
			 "aiTemplatePlugIn.setCameraRelativeMinRotationDeg -193.5/-30/0",
			 "aiTemplatePlugIn.setCameraRelativeMaxRotationDeg 39.5/85/0",
			 "aiTemplatePlugIn.setCameraRelativeDofRotationOffsetDeg 90", "aiTemplate.create Plain",
			 "aiTemplate.addPlugIn Plain_Ctrl", "aiTemplate.create Gun", "aiTemplate.addPlugIn Gun_Ctrl"}) {
		console.execute(line, out);
	}
	const game::AiPlugin* plain = settings.plugin("Plain", "ControlInfo");
	CHECK(plain && plain->proportional == -7 && plain->derivative == -1 && near(plain->angleSpeed, 1.5f));
	CHECK(plain && plain->yawScale == 1 && plain->lookHorizontal == 0x40 && plain->driveMask == 0);
	CHECK(plain && near(plain->cameraMin[0], -3.1415927f) && near(plain->cameraMax[2], 3.1415927f));
	const game::AiPlugin* gun = settings.plugin("Gun", "ControlInfo");
	CHECK(gun && gun->proportional == -4 && gun->derivative == -1 && near(gun->angleSpeed, 0.5f));
	CHECK(gun && gun->driveTurn == 0 && gun->driveThrottle == 3 && gun->driveMask == 0x9);
	CHECK(gun && gun->aimHorizontal == 4 && gun->aimMask == 0x10 && gun->aimVertical == 0x40);
	CHECK(gun && gun->lookVertical == 5 && gun->lookHorizontal == 2 && gun->lookMask == 0x24);
	// -193.5 degrees clamps to -pi; 85 degrees is 1.4835 rad.
	CHECK(gun && near(gun->cameraMin[0], -3.1415927f) && near(gun->cameraMin[1], -0.5235988f));
	CHECK(gun && near(gun->cameraMax[0], 0.6894051f) && near(gun->cameraMax[1], 1.4835299f));
	CHECK(gun && near(gun->dofRotationOffset, 1.5707964f));
	CHECK(game::playerInputIndex("c_PIMouseLookY") == 5 && game::playerInputIndex("PIFire") == 0x40);
}

// The SAI's strengths (0x1005f210): the Unit plug-in's battle and strategic
// strengths, the Armament's isAntiAircraft and the kits' kitTemplate; the
// required strength from the enemies' strategic sum and the friendly share.
TEST(Bots_StrengthsAndKitTemplates)
{
	Console console;
	game::BotSettings settings = scriptedSettings(console);
	std::string out;
	for (const char* line : {"aiTemplatePlugIn.create Unit SoldierUnit", "aiTemplatePlugIn.setBattleStrength Infantry 4.0",
			 "aiTemplatePlugIn.setBattleStrength LightArmour 2.0", "aiTemplatePlugIn.setStrategicStrength 0 1",
			 "aiTemplatePlugIn.setStrategicStrength 1 3", "aiTemplatePlugIn.create Armament SoldierArms",
			 "aiTemplatePlugIn.setIsAntiAircraft 2", "aiTemplate.create Soldier", "aiTemplate.addPlugIn SoldierUnit",
			 "aiTemplate.addPlugIn SoldierArms", "kitTemplate.create Anti-Vehicle AT", "kitTemplate.setStrategicStrength 0 2",
			 "kitTemplate.setStrategicStrength 1 2", "kitTemplate.setBattleStrength HeavyArmour 3"}) {
		console.execute(line, out);
	}
	const game::AiPlugin* unit = settings.plugin("Soldier", "Unit");
	CHECK(unit && unit->battleStrength[0] == 4 && unit->battleStrength[1] == 2 && unit->strategicStrength[1] == 3);
	const game::AiPlugin* arms = settings.plugin("Soldier", "Armament");
	CHECK(arms && arms->antiAircraft == 2);
	const auto kit = settings.kitTemplates.find("anti-vehicle");
	CHECK(kit != settings.kitTemplates.end() && kit->second.kitType == 3 && kit->second.strategic[0] == 2);
	CHECK(kit != settings.kitTemplates.end() && kit->second.battle[2] == 3);
	// Owned: 2 x max(sum, 1); not owned: (2 - S(share)) x max(sum, 1) x 1.25.
	CHECK(ai::requiredStrength(4, true, 0.9f) == 8);
	CHECK(ai::requiredStrength(4, false, 0) == 10 && ai::requiredStrength(4, false, 1) == 5);
	CHECK(ai::requiredStrength(4, false, 0.5f) == 7); // (2 - 0.5) x 4 x 1.25 = 7.5, cut (0x1005f947)
}

// The view distance (AIDLL 0x10056b20, BF2142.exe 0x008959f0): set by the
// scripts, or the game's from the level's fog (where it reaches 0.8),
// within the level's view distance and 300 m.
TEST(Bots_ViewDistanceFromTheFog)
{
	// 2142_Shipment: fog 10/40/2/0.5 (0.5 + t^3 = 0.8 at t = 0.67), 250 m.
	CHECK(near(game::gameViewDistance({10, 40, 2, 0.5f}, 250), 10 + 30 * 0.67f, 0.05f));
	// Sidi_Power_Plant: 0/345/0/0 (t^3 = 0.8 at t = 0.93): 321 m, capped at 300.
	CHECK(near(game::gameViewDistance({0, 345, 0, 0}, 345), 300));
	CHECK(near(game::gameViewDistance({0, 345, 0, 0}, 200), 200));
	Field field;
	Console console;
	game::BotSettings settings;
	game::registerBotConsoleMethods(console, settings);
	std::string out;
	console.execute("GameLogic.MaximumLevelViewDistance 250", out);
	settings.levelFog = {10, 40, 2, 0.5f};
	game::BotManager bots(*field.world, settings);
	const int bot = field.soldier(2, true, 0, 0);
	const int near_ = field.soldier(1, false, 0, 20); // 30 cos 50 = 19.4 m: just out
	settle(bots, 1.0f);
	CHECK(!bots.knows(bot, near_));
	field.move(near_, 0, 18);
	settle(bots, 1.0f);
	CHECK(bots.knows(bot, near_));
}

// Sensing (0x100ed700, 0x100ee430): seen within viewDistance x cos(50)
// in the 100 degree frustum; remembered 60 s out of sight, then forgotten.
TEST(Bots_SensingAndForgetting)
{
	Field field;
	Console console;
	game::BotSettings settings = scriptedSettings(console);
	game::BotManager bots(*field.world, settings);
	const int bot = field.soldier(2, true, 0, 0); // facing +z
	const int enemy = field.soldier(1, false, 0, 70);
	settle(bots, 1.5f);
	CHECK(bots.knows(bot, enemy) && bots.behaviour(bot) == "Fire" && bots.target(bot) == enemy);
	// 120 cos 50 = 77 m: not at 80 m, nor behind, nor 60 degrees aside.
	game::BotManager fresh(*field.world, settings);
	field.move(enemy, 0, 80);
	settle(fresh, 0.5f);
	CHECK(!fresh.knows(bot, enemy));
	field.move(enemy, 0, -20);
	settle(fresh, 0.5f);
	CHECK(!fresh.knows(bot, enemy));
	field.move(enemy, 20 * std::sin(1.05f), 20 * std::cos(1.05f));
	settle(fresh, 0.5f);
	CHECK(!fresh.knows(bot, enemy));
	field.move(enemy, 20 * std::sin(0.8f), 20 * std::cos(0.8f)); // 46 degrees: inside
	settle(fresh, 0.5f);
	CHECK(fresh.knows(bot, enemy));
	// Out of sight (300 m off): still known for 60 s, then forgotten.
	field.move(enemy, 0, 300);
	for (int i = 0; i < 59; ++i) {
		bots.update(1.0f);
	}
	CHECK(bots.knows(bot, enemy));
	for (int i = 0; i < 8; ++i) {
		bots.update(1.0f); // sensed, then a think drops the target (a lone bot runs every other frame)
	}
	CHECK(!bots.knows(bot, enemy) && bots.target(bot) == -1);
	// Cloaked enemies only within discoverCloakedEnemiesDistance (3 m) is
	// covered by the GameWorld camouflage test; skill does not change sensing.
}

// The reaction time (0x100777a0): (1 - skill)(1.5 + U[0,1]) s before the
// first round at a new target; and no round within 0.8 s of a pose
// change (Trigger 0x1008f1e0): the bot stands from its idle crouch.
TEST(Bots_ReactionTimeBySkill)
{
	for (const float skill : {0.4f, 1.0f}) {
		Field field;
		Console console;
		game::BotSettings settings = scriptedSettings(console);
		// Seed 2 of the AI's twister: a stream whose draws have the skill-1 bot
		// change its pose first, so its round waits out the 0.8 s.
		settings.random = ai::Random::seeded(2);
		settings.skill = skill;
		game::BotManager bots(*field.world, settings);
		const int bot = field.soldier(2, true, 0, 0);
		const int enemy = field.soldier(1, false, 0, 20);
		game::GameWorld::PlayerInfo info;
		field.world->playerInfo(enemy, info);
		field.world->setHitPoints(info.soldier, 1e6f);
		// From the think that takes the target to the first round.
		int first = -1, acquired = -1;
		for (int tick = 0; tick < 30 * 5 && first < 0; ++tick) {
			bots.update(1 / 30.0f);
			field.world->tick(1 / 30.0f);
			if (acquired < 0 && bots.target(bot) == enemy) {
				acquired = tick;
			}
			if (field.fired(bot) > 0) {
				first = tick;
			}
		}
		CHECK(acquired >= 0);
		first -= acquired;
		const float seconds = static_cast<float>(first) / 30;
		std::printf("  skill %.1f: first round %.2f s after the target\n", skill, seconds);
		if (skill < 1) {
			CHECK(first > 0 && seconds >= (1 - skill) * 1.5f - 0.05f && seconds <= (1 - skill) * 2.5f + 0.5f);
		} else if (bots.keepsToOrder(bot)) {
			// The target lies across the way to the goal's head (the goal
			// about +x, the target +z): the plan walks to that spot while it
			// fights (fireKeepsToOrder), standing, so no pose change waits.
			CHECK(first >= 0 && seconds < 1.0f);
		} else {
			CHECK(first >= 0 && seconds >= 0.75f && seconds < 1.0f);
		}
	}
}

// fuzzy (0x100cbce0) truncates x * 100 (the FPU set to chop) and takes
// the table's entry; scurve (0x100cc930) interpolates its own table.
TEST(Bots_FuzzyTruncatesAndSCurve)
{
	CHECK(near(ai::fuzzy(0.019f), ai::fuzzy(0.01f)) && near(ai::fuzzy(0.01f), 0.02924211f));
	CHECK(near(ai::fuzzy(0.999f), ai::fuzzy(0.99f)));
	CHECK(near(ai::scurve(0.5f), 0.5f) && near(ai::scurve(0.1f), 0.0171289f) && near(ai::scurve(0.75f), 0.912744f, 1e-5f));
	CHECK(near(ai::scurve(0.105f), 0.5f * (0.0171289f + 0.0196096f), 1e-5f));
	CHECK(ai::scurve(-1) == 0 && ai::scurve(2) == 1 && ai::scurve(std::nanf("")) == 0);
}

// The string-pull (0x10093610): a waypoint 5 m or more from the bot moves
// onto its portal where the line from the previous point to the next
// crosses it, kept max(1, 0.8 radius) from the portal's ends; then a last
// pass without the margin where that line crosses the portal itself.
TEST(Bots_PathSmoothingOnPortals)
{
	// A path bending round a corner: portals across the corridor x 0..4 at
	// z 10, then x 0..4 at z 20, the goal off to the side at (30, 0, 30).
	std::vector<ai::Waypoint> path(3);
	path[0].a = {0, 0, 10};
	path[0].b = {4, 0, 10};
	path[0].p = {2, 0, 10};
	path[0].portal = true;
	path[1].a = {0, 0, 20};
	path[1].b = {4, 0, 20};
	path[1].p = {2, 0, 20};
	path[1].portal = true;
	path[2].p = {30, 0, 30};
	ai::smoothWaypoints(path, {2, 0, 0}, 0.5f);
	// The second portal: the line from the first point to the goal crosses
	// beyond its end; kept 1 m from it, then the last pass (which only
	// moves points whose line crosses inside the portal) leaves it there.
	CHECK(near(path[1].p.x, 3, 1e-3f) && near(path[1].p.z, 20));
	// The first: on the line from the bot to the second point.
	CHECK(near(path[0].p.z, 10) && near(path[0].p.x, 2.5f, 1e-3f));
	// Near the bot (within 5 m) a waypoint isn't moved by the margin passes.
	std::vector<ai::Waypoint> close(2);
	close[0].a = {0, 0, 3};
	close[0].b = {4, 0, 3};
	close[0].p = {2, 0, 3};
	close[0].portal = true;
	close[1].p = {40, 0, 3.5f};
	ai::smoothWaypoints(close, {2, 0, 0}, 0.5f);
	CHECK(near(close[0].p.x, 2) && near(close[0].p.z, 3));
	// The 5 m are 3-D (0x100936e6..0x10093707): 3 m away across the ground
	// but 6 m below, the same waypoint is pulled (1 m from the portal's end).
	close[0].p = {2, 0, 3};
	ai::smoothWaypoints(close, {2, 6, 0}, 0.5f);
	CHECK(near(close[0].p.x, 3, 1e-3f) && near(close[0].p.z, 3));
	// The 5 m are 3-D, from the mover's own position (a vehicle's origin
	// above the mesh): 3 m across and 4.5 m up is far enough for the margin
	// passes. The line to the next point crosses the portal's line far
	// beyond its end a, so the point goes to 1 m from a; the last pass
	// (crossing outside the portal) leaves it there.
	std::vector<ai::Waypoint> above(2);
	above[0].a = {0, 0, 3};
	above[0].b = {4, 0, 3};
	above[0].p = {2, 0, 3};
	above[0].portal = true;
	above[1].p = {-40, 0, 3.5f};
	ai::smoothWaypoints(above, {2, 4.5f, 0}, 0.5f);
	CHECK(near(above[0].p.x, 1, 1e-3f) && near(above[0].p.z, 3));
}

// The vehicles' driving (0x100e9d40, 0x100e0540, 0x100e8170): steering
// towards the error less the turn rate, the throttle towards the speed
// wanted; slowing for bends (angleSlowDownScale) and the path's end
// (brakeDistance); a stationary tank does not steer.
TEST(Bots_DriveControl)
{
	ai::DriveSettings car; // the FAV's Mobile plug-in, maxSpeed 15
	car.yawScale = 2;
	ai::DriveState state;
	ai::DriveSense sense;
	sense.error = 0.1f;
	sense.goalDistance = 100;
	sense.speed = 10;
	sense.remaining = 200;
	ai::DriveOutput out = ai::driveControl(car, state, sense);
	CHECK(near(out.turn, 0.6f, 1e-4f) && out.direction == 1 && state.state == 0);
	CHECK(near(out.targetSpeed, 15) && out.throttle > 0.9f);
	sense.yawRate = 0.5f; // already turning: less
	CHECK(near(ai::driveControl(car, state, sense).turn, 0.1f, 1e-4f));
	// A bend of 0.6 rad ahead: 1 - 0.8 min(1, 1.8 (0.6 - 0.2)) = 0.424 of top speed.
	sense.yawRate = 0;
	sense.maxBend = 0.6f;
	CHECK(near(ai::driveControl(car, state, sense).targetSpeed, 0.424f * 15, 1e-3f));
	// 10 m of path left at 10 m/s: space 10 - 2.5 - 0.5 = 7 m of 25:
	// max(0.2, 0.0784)^2 = 0.04.
	sense.maxBend = 0;
	sense.remaining = 10;
	CHECK(near(ai::driveControl(car, state, sense).targetSpeed, 0.04f * 15, 1e-4f));
	// A tank at a standstill does not steer.
	ai::DriveSettings tank = car;
	tank.driver = ai::Driver::Tank;
	ai::DriveState ahead;
	sense.speed = 0;
	sense.error = 0.5f;
	sense.remaining = 200;
	CHECK(ai::driveControl(tank, ahead, sense).turn == 0);
}

// MechMoveTo (0x1008d250, machine 0x100e1f20, controller 0x100e3c00):
// the walker turns on the spot (15/16) until facing within cos 0.9, then
// walks at full throttle, steering at full lock; at its top speed it
// sprints. Stopping lets go of everything (0x100e3f00).
TEST(Bots_MechDrive)
{
	ai::DriveSettings mech; // US_HeavyMech's Mobile plug-in
	mech.driver = ai::Driver::Mech;
	mech.maxSpeed = 8;
	mech.spaceNeededTweak = 0.91f;
	mech.backingSpeed = 6;
	mech.brakeDistance = 7;
	mech.maxBrakePercentage = 0;
	mech.minSpeedForLookAhead = 3;
	mech.minAngleDiffForSlowDown = 0.35f;
	mech.angleSlowDownScale = 2.5f;
	mech.maxAngleDiffSlowDown = 0.7f;
	mech.yawScale = 15;
	ai::DriveState state;
	ai::DriveSense sense;
	sense.goalDistance = 100;
	sense.remaining = 200;
	sense.error = 1.0f; // to the right, cos 0.54: not facing it
	ai::DriveOutput out = ai::driveControl(mech, state, sense);
	CHECK(state.state == 16 && out.direction == 0 && out.throttle == 0 && out.turn == 1);
	sense.now = 0.1f;
	out = ai::driveControl(mech, state, sense);
	CHECK(state.state == 16 && out.direction == 0 && out.throttle == 0 && out.turn == 1);
	// Nearly facing it: back to 0, then ahead at full throttle and lock.
	sense.error = 0.05f;
	sense.now = 0.2f;
	ai::driveControl(mech, state, sense);
	CHECK(state.state == 0);
	sense.now = 0.3f;
	out = ai::driveControl(mech, state, sense);
	CHECK(out.direction == 1 && out.throttle == 1 && out.turn == 1 && !out.sprint);
	// At 7 m/s on a straight: maxSpeed wanted, over 0.7 of it: sprint.
	sense.error = 0;
	sense.speed = 7;
	sense.now = 0.4f;
	out = ai::driveControl(mech, state, sense);
	CHECK(out.sprint && out.throttle == 1 && out.turn == 0 && near(out.targetSpeed, 8));
}

// Boxed in ahead while facing the point (the forward rays short of
// spaceNeededTweak x radius, room behind): the car backs out of state 11
// (0x100e8170 asks for room ahead to go on), while the tank's and the
// mech's state 11 (0x100de8a0, 0x100e1f20) go back to 0 on the facing
// alone, so the mech turns on the spot instead of backing; and state 8's
// way back to 0 drives ahead, the mech's too.
TEST(Bots_DriveBoxedInAhead)
{
	ai::DriveSense sense;
	sense.goalDistance = 100;
	sense.remaining = 200;
	sense.error = 0.05f; // to the right, cos 0.999
	sense.freeFront = 1; // short of 0.94 x 2.5
	sense.freeBack = 20;
	for (const ai::Driver driver : {ai::Driver::Car, ai::Driver::Tank, ai::Driver::Mech}) {
		ai::DriveSettings s;
		s.driver = driver;
		ai::DriveState st;
		st.state = 11;
		const ai::DriveOutput out = ai::driveControl(s, st, sense);
		if (driver == ai::Driver::Car) {
			CHECK(st.state == 11 && out.direction == -1 && out.throttle < 0);
		} else {
			CHECK(st.state == 0);
			CHECK(out.direction == (driver == ai::Driver::Mech ? 0 : 1));
		}
	}
	// State 8 with the goal no longer behind: back to 0, ahead.
	ai::DriveSettings mech;
	mech.driver = ai::Driver::Mech;
	ai::DriveState st;
	st.state = 8;
	sense.freeFront = 20;
	const ai::DriveOutput out = ai::driveControl(mech, st, sense);
	CHECK(st.state == 0 && out.direction == 1 && out.throttle == 1);
}

// The room rays (0x100e8170) start at the vehicle's spot on the map, and
// the cost-class byte the diagonal and side rays share is written only
// by a ray that enters a polygon: a diagonal that leaves the mesh in its
// first polygon reads the class the ray before it ended in. Here the
// front-left diagonal ends entering class 4 and the front-right one
// leaves the mesh at 0.5 m: neither counts, so the car drives on ahead.
TEST(Bots_DriveRoomRaysShareTheClass)
{
	ai::DriveSense sense;
	sense.goalDistance = 100;
	sense.remaining = 200;
	sense.hasRayStart = true;
	sense.rayStart = {0, 1, 0};
	sense.position = {0, 2, 0.3f}; // the origin, over its spot
	bool fromSpot = true;
	sense.ray = [&](const ai::Vec3& from, const ai::Vec3& to) {
		fromSpot = fromSpot && from.x == 0 && from.y == 1 && from.z == 0;
		ai::DriveRay ray;
		const float x = to.x - from.x, z = to.z - from.z;
		if (z > 0.1f && x < -0.1f) {
			ray.clear = false; // front left: into class 4 at 10 m
			ray.distance = 10;
			ray.lastClass = 4;
		} else if (z > 0.1f && x > 0.1f) {
			ray.clear = false; // front right: off the mesh at once
			ray.distance = 0.5f;
		}
		return ray;
	};
	ai::DriveSettings s;
	ai::DriveState st;
	const ai::DriveOutput out = ai::driveControl(s, st, sense);
	CHECK(fromSpot);
	CHECK(st.state == 0 && out.direction == 1 && out.throttle > 0);
	// The front-right ray first: nothing carried, it counts.
	sense.ray = [&](const ai::Vec3& from, const ai::Vec3& to) {
		ai::DriveRay ray;
		const float x = to.x - from.x, z = to.z - from.z;
		if (z > 0.1f && x > 0.1f) {
			ray.clear = false;
			ray.distance = 0.5f;
		}
		return ray;
	};
	ai::DriveState again;
	const ai::DriveOutput blocked = ai::driveControl(s, again, sense);
	CHECK(again.state != 0 || blocked.direction != 1);
}

// A room ray whose output stays (0, 0, 0) (no record to start from, or no
// way out of a later polygon, 0x1003ce50) is skipped by 0x100e8170's
// tests on the output: a diagonal so leaves the room ahead as it was, but
// the front ray's room starts at 0 (local_2c), so without it the car has
// no room ahead and backs.
TEST(Bots_DriveRoomRaysWithoutOutput)
{
	ai::DriveSense sense;
	sense.goalDistance = 100;
	sense.remaining = 200;
	sense.hasRayStart = true;
	const auto diagonalsLost = [](const ai::Vec3& from, const ai::Vec3& to) {
		ai::DriveRay ray;
		const float x = to.x - from.x, z = to.z - from.z;
		if (z > 0.1f && std::fabs(x) > 0.1f) {
			ray.clear = false;
			ray.distance = 0.5f;
			ray.known = false;
		}
		return ray;
	};
	sense.ray = diagonalsLost;
	ai::DriveSettings s;
	ai::DriveState st;
	const ai::DriveOutput out = ai::driveControl(s, st, sense);
	CHECK(st.state == 0 && out.direction == 1 && out.throttle > 0);
	sense.ray = [](const ai::Vec3& from, const ai::Vec3& to) {
		ai::DriveRay ray;
		const float x = to.x - from.x, z = to.z - from.z;
		if (z > 0.1f && std::fabs(x) < 0.1f) {
			ray.clear = false; // straight ahead: nothing written
			ray.known = false;
		}
		return ray;
	};
	ai::DriveState none;
	ai::driveControl(s, none, sense);
	CHECK(none.state == 11); // the point straight ahead (error 0): backing, the point "right"
}

// FloatingTankMoveTo (0x1008c7c0, controller 0x100de350): the hover tank
// strafes. From a standstill it pushes 10 (clamped to 1) along the way on
// both axes; at speed the loop is 3 x (wanted - current - acceleration).
// The speed wanted is at least backingSpeed. The tank's stop (0x100e0930).
TEST(Bots_FloatingTankDrive)
{
	ai::DriveSettings hover; // as_tank's Mobile plug-in
	hover.maxSpeed = 15;
	hover.backingSpeed = 4;
	hover.brakeDistance = 14;
	hover.maxBrakePercentage = 80;
	hover.lookAheadTime = 2.5f;
	hover.minSpeedForLookAhead = 3;
	hover.minAngleDiffForSlowDown = 0.35f;
	hover.angleSlowDownScale = 2;
	hover.maxAngleDiffSlowDown = 0.6f;
	ai::DriveSense sense;
	sense.remaining = 200;
	const float h = std::sqrt(0.5f);
	ai::FloatingTankOutput out = ai::floatingTankControl(hover, sense, {h, 0, h}, {});
	CHECK(out.throttle == 1 && out.strafe == 1 && near(out.targetSpeed, 15));
	// Moving at 14 m/s straight ahead, the way straight ahead: 3 x (15 - 14).
	sense.velocity = {0, 0, 14};
	sense.speed = 14;
	out = ai::floatingTankControl(hover, sense, {0, 0, 1}, {});
	CHECK(out.throttle == 1 && out.strafe == 0);
	sense.velocity = {0, 0, 14.9f};
	out = ai::floatingTankControl(hover, sense, {0, 0, 1}, {});
	CHECK(near(out.throttle, 0.3f, 1e-4f));
	// 1 m of path left: max(0.2, 0)^2 x 15 = 0.6, floored at backingSpeed 4.
	sense.remaining = 1;
	CHECK(near(ai::floatingTankControl(hover, sense, {0, 0, 1}, {}).targetSpeed, 4));
	CHECK(ai::tankStopThrottle(0.03f) == 0 && ai::tankStopThrottle(0.2f) == -0.4f && near(ai::tankStopThrottle(0.5f), -0.5f)
		&& near(ai::tankStopThrottle(5), -0.7f));
}

// The state machine (0x100e8170): a goal far behind with room to turn:
// 11 (the point on the right), backing at the opposite lock; close
// behind (within 10 radii): 8, backing towards it, the error mirrored
// (pi - |e|); behind in a narrow spot: 12, backing straight out. One
// change per time stamp (0x100973b0).
TEST(Bots_DriveStates)
{
	ai::DriveSettings car;
	car.yawScale = 2;
	ai::DriveSense sense;
	sense.goalDistance = 100;
	sense.remaining = 200;
	sense.error = 3.0f;
	ai::DriveState far;
	ai::DriveOutput out = ai::driveControl(car, far, sense);
	CHECK(far.state == 11 && out.direction == 1);
	sense.now = 0.1f;
	out = ai::driveControl(car, far, sense);
	CHECK(far.state == 11 && out.direction == -1 && out.turn == -1 && out.throttle < 0);
	// Close behind.
	ai::DriveState close;
	sense.now = 1;
	sense.remaining = 20;
	ai::driveControl(car, close, sense);
	CHECK(close.state == 8);
	ai::driveControl(car, close, sense); // the same time stamp: no change
	sense.now = 1.1f;
	out = ai::driveControl(car, close, sense);
	CHECK(close.state == 8 && out.direction == -1);
	CHECK(near(out.turn, 3 * 2 * (3.14159265f - 3.0f), 1e-4f));
	// Narrow: 1 m either side.
	ai::DriveState narrow;
	sense.remaining = 200;
	sense.freeLeft = sense.freeRight = 1;
	sense.now = 2;
	ai::driveControl(car, narrow, sense);
	CHECK(narrow.state == 12);
	sense.now = 2.1f;
	out = ai::driveControl(car, narrow, sense);
	CHECK(narrow.state == 12 && out.direction == -1);
	// Facing the goal again: ahead.
	sense.error = 0;
	sense.now = 2.2f;
	ai::driveControl(car, narrow, sense);
	CHECK(narrow.state == 0);
}

// Other vehicles (0x100fbff0, 0x100fc660): one standing 8 m ahead, a
// little to the right, is passed (state 6) on the left: heading for the
// tangent of its sphere (0.8 of its radius + the driver's, seen from a
// quarter of a second ahead); and caps the speed behind it at 2 m/s (its
// speed along the way less 1, at least 2), so the driver brakes.
TEST(Bots_DriveAroundObstacles)
{
	ai::DriveSettings car;
	ai::DriveSense sense;
	sense.goalDistance = 100;
	sense.remaining = 200;
	sense.goal = {0, 0, 100};
	ai::DriveObstacle other;
	other.id = 7;
	other.position = other.centre = {0.5f, 0, 8};
	other.radius = other.centreRadius = 2.5f;
	sense.obstacles.push_back(other);
	ai::DriveState state;
	ai::DriveOutput out = ai::driveControl(car, state, sense);
	CHECK(state.state == 6 && state.avoided == 7 && state.side == 1);
	sense.now = 0.1f;
	out = ai::driveControl(car, state, sense);
	const float toIt = std::atan2(0.5f, 8.0f);
	const float half = std::asin(4.5f / std::sqrt(0.25f + 64));
	CHECK(state.state == 6 && near(out.turn, std::clamp(3 * (toIt - half), -1.0f, 1.0f), 1e-3f));
	// Moving at 10 m/s with it 10 m ahead: capped at 2 m/s.
	ai::DriveState moving;
	sense.obstacles[0].position = sense.obstacles[0].centre = {0, 0, 10};
	sense.velocity = {0, 0, 10};
	sense.speed = 10;
	out = ai::driveControl(car, moving, sense);
	CHECK(moving.brakingFor == 7 && out.throttle == -1);
	sense.obstacles.clear();
	ai::DriveState clear;
	CHECK(ai::driveControl(car, clear, sense).throttle == 1);
	// Something on the goal next to the driver: the move ends.
	other.position = other.centre = {0, 0, 6};
	sense.obstacles.push_back(other);
	sense.goal = {0, 0, 6.5f};
	sense.goalDistance = 6.5f;
	ai::DriveState there;
	CHECK(ai::driveControl(car, there, sense).stop);
}

// The car's controller (0x100e9d40) regulates the horizontal speed signed
// by the motion (|v_xz| x motion, 0x100ea080), not the speed along the
// heading: sliding 3 m/s sideways at 4 m/s ahead it counts 5 m/s.
TEST(Bots_CarThrottleUsesTheHorizontalSpeed)
{
	ai::DriveSettings car;
	car.maxSpeed = 6; // the regulation unsaturated: (6 - 5) / 3, not (6 - 4) / 3
	ai::DriveSense sense;
	sense.goalDistance = 100;
	sense.remaining = 200;
	sense.goal = {0, 0, 100};
	sense.velocity = {3, 0, 4};
	sense.speed = 4;
	ai::DriveState st;
	const ai::DriveOutput out = ai::driveControl(car, st, sense);
	const float t = out.targetSpeed;
	CHECK(st.state == 0 && out.direction == 1 && t > 5 && t < 7);
	CHECK(near(out.throttle, std::clamp(t / 15 + std::min(1.0f, (t - 5) / 3), -1.0f, 1.0f), 1e-5f));
}

// A driver's list of other objects (0x10094df0 through the filter
// 0x10092780): primary objects with a Mobile plug-in, or ITObstacle ones.
// A stationary gun (the Suez bridge locks' STATIC_AA, on the walkways over
// the road) is neither, so the drivers below don't go round it.
TEST(Bots_DriversListOnlyMobileOrObstacleObjects)
{
	Field field;
	game::BotSettings settings;
	Console console;
	game::registerBotConsoleMethods(console, settings);
	std::string out;
	for (const char* line : {"aiTemplatePlugIn.create Mobile SeeCar_Mobile", "aiTemplatePlugIn.create Physical SeeGun_Physical",
			 "aiTemplatePlugIn.create Unit SeeGun_Unit", "aiTemplate.create SeeCar", "aiTemplate.addType ITGround",
			 "aiTemplate.addPlugIn SeeCar_Mobile", "aiTemplate.create SeeGun", "aiTemplate.addType ITUnit",
			 "aiTemplate.addType ITGround", "aiTemplate.addPlugIn SeeGun_Physical", "aiTemplate.addPlugIn SeeGun_Unit",
			 "aiTemplate.create SeeBlock", "aiTemplate.addType ITObstacle", "aiTemplate.addPlugIn SeeGun_Physical",
			 "aiTemplate.create SeeSecond", "aiTemplate.secondary 1", "aiTemplate.addPlugIn SeeCar_Mobile"})
		console.execute(line, out);
	game::BotManager bots(*field.world, settings);
	const auto object = [&](const char* name, const char* ai) {
		auto* t = field.templates.create("PlayerControlObject", name);
		if (ai) {
			t->settings()["aiTemplate"] = ai;
		}
		return field.objects.create(t, {0, 0, 0})->id();
	};
	using Access = game::BotManagerTestAccess;
	CHECK(Access::driversSee(bots, object("see_car", "SeeCar")));
	CHECK(!Access::driversSee(bots, object("see_gun", "SeeGun")));       // the stationary gun
	CHECK(Access::driversSee(bots, object("see_block", "SeeBlock")));    // ITObstacle
	CHECK(!Access::driversSee(bots, object("see_second", "SeeSecond"))); // not primary
	CHECK(Access::driversSee(bots, object("see_bare", nullptr)));        // no AI scripts
}

// Two vehicles: the follower is already avoiding (its side flipped) the
// leader standing 8 m ahead, and is backing round it (13). Retail's
// machines (car 0x100e9571..0x100e9593, tank 0x100dfcfc, mech 0x100e3225)
// give way to driving on (0) round a vehicle a bot drives or nobody does,
// but keep the obstacle state round one a human drives.
TEST(Bots_DriveAvoidingGivesWayExceptForAHuman)
{
	for (const ai::Driver driver : {ai::Driver::Car, ai::Driver::Tank, ai::Driver::Mech}) {
		for (const bool human : {false, true}) {
			ai::DriveSettings settings;
			settings.driver = driver;
			ai::DriveSense sense;
			sense.now = 5;
			sense.goalDistance = 100;
			sense.remaining = 200;
			sense.goal = {0, 0, 100};
			ai::DriveObstacle leader;
			leader.id = 7;
			leader.position = leader.centre = {0.5f, 0, 8};
			leader.radius = leader.centreRadius = 2.5f;
			leader.humanDriven = human;
			sense.obstacles.push_back(leader);
			ai::DriveState st;
			st.state = 13;
			st.changedAt = 4;
			st.avoiding = true;
			st.avoided = 7;
			st.avoidedAt = leader.position;
			ai::driveControl(settings, st, sense);
			CHECK(st.avoiding);
			CHECK(human ? st.state != 0 : st.state == 0);
		}
	}
}

// AIDLL 0x10089000: a new bot joins its side's smallest non-empty squad
// (the later of equals), and a squad of three or more first passes its
// last member on to the empty squad after it, where the new bot follows
// him (esi becomes the next squad at 0x1008914c; append 0x100891e3, join
// 0x100891ff). Eight bots of a side: bot 3 moves bot 2 on and joins him,
// bot 4 takes the later of the two 2s, bot 5 squad 1, bot 6 moves bot 4 on
// and joins him, bot 7 the later 2: squads of 3, 2 and 3, not one full
// squad of six; the moved member leads. Each bot spawns as it is added, as
// the round's start does.
TEST(Bots_AddBotSpreadsSquadsAsRetail)
{
	Field field;
	Console console;
	game::BotManager bots(*field.world, scriptedSettings(console));
	std::vector<int> pac;
	for (int i = 0; i < 8; ++i) {
		pac.push_back(bots.addBot("", 1));
		CHECK(field.world->spawnSoldier(pac.back())); // as the round does: the join order outlives the spawn
		bots.addBot("", 2);
	}
	const auto members = [&](int squad, int team = 1) {
		std::vector<int> in;
		for (const game::GameWorld::PlayerInfo& p : field.world->playerList()) {
			if (p.team == team && p.squad == squad) in.push_back(p.id);
		}
		return in;
	};
	CHECK(members(1) == std::vector<int>({pac[0], pac[1], pac[5]}));
	CHECK(members(2) == std::vector<int>({pac[2], pac[3]}));
	CHECK(members(3) == std::vector<int>({pac[4], pac[6], pac[7]}));
	CHECK(members(4).empty());
	game::GameWorld::PlayerInfo info;
	CHECK(field.world->playerInfo(pac[0], info) && info.squadLeader);
	CHECK(field.world->playerInfo(pac[2], info) && info.squadLeader);
	CHECK(field.world->playerInfo(pac[4], info) && info.squadLeader);
	CHECK(members(1, 2).size() == 3);
}

// 0x10089000 with humans: the member moved on is the one that joined its
// squad last (AIDLL's squad lists append on each join), a human too; a
// human who joined first stays. The joins are the squad manager's
// (requestJoinSquad): a private squad refuses a bot it hasn't invited.
TEST(Bots_AddBotMovesTheLastJoinedAsRetail)
{
	const auto squadOf = [](game::GameWorld& world, int id) {
		game::GameWorld::PlayerInfo info;
		return world.playerInfo(id, info) ? std::make_pair(info.squad, info.squadLeader) : std::make_pair(-1, false);
	};
	{
		// A human first in squad 1: the third bot moves the second bot on
		// and follows him (0x1008914c).
		Field field;
		Console console;
		game::BotManager bots(*field.world, scriptedSettings(console));
		const int human = field.world->addPlayer("H", 1, false);
		CHECK(field.world->joinSquad(human, 1));
		const int b0 = bots.addBot("", 1), b1 = bots.addBot("", 1), b2 = bots.addBot("", 1);
		CHECK(squadOf(*field.world, human) == std::make_pair(1, true));
		CHECK(squadOf(*field.world, b0) == std::make_pair(1, false));
		CHECK(squadOf(*field.world, b1) == std::make_pair(2, true));
		CHECK(squadOf(*field.world, b2) == std::make_pair(2, false));
	}
	{
		// A human in the game before the bots but joining after two of them
		// is the last to join: he moves on and leads, and the new bot
		// follows him.
		Field field;
		Console console;
		game::BotManager bots(*field.world, scriptedSettings(console));
		const int human = field.world->addPlayer("H", 1, false);
		const int b0 = bots.addBot("", 1), b1 = bots.addBot("", 1);
		CHECK(field.world->joinSquad(human, 1));
		const int b2 = bots.addBot("", 1);
		CHECK(squadOf(*field.world, human) == std::make_pair(2, true));
		CHECK(squadOf(*field.world, b0) == std::make_pair(1, true));
		CHECK(squadOf(*field.world, b1) == std::make_pair(1, false));
		CHECK(squadOf(*field.world, b2) == std::make_pair(2, false));
	}
	{
		// A human's private squad (the only one with members) refuses the bot,
		// whose request reaches its leader (2/0x11).
		Field field;
		Console console;
		game::BotManager bots(*field.world, scriptedSettings(console));
		const int human = field.world->addPlayer("H", 1, false);
		CHECK(field.world->joinSquad(human, 1));
		field.world->setSquadPrivate(1, 1, true);
		const int bot = bots.addBot("", 1);
		CHECK(squadOf(*field.world, bot).first == 0);
		auto messages = field.world->takeSquadMessages(human);
		messages.erase(messages.begin()); // his own join's 2/0x16
		CHECK(messages.size() == 1 && messages.front().id == 0x11 && messages.front().value == bot);
	}
}

// A level without AIPathFinding has no bots in the original (no ai.init,
// ai.addBot refused): with a null mesh the manager runs none.
TEST(Bots_NoNavigationMeshNoBots)
{
	Field field;
	Console console;
	game::BotManager bots(*field.world, scriptedSettings(console));
	bots.setNavMesh(nullptr);
	const int bot = field.soldier(2, true, 0, 0);
	field.soldier(1, false, 0, 30);
	settle(bots, 2, field.world.get());
	CHECK(!bots.enabled() && bots.behaviour(bot).empty() && field.fired(bot) == 0);
}

// MedicAssist (0x10070200, plan 0x10070da0): a medic with the hub near a
// wounded human teammate of its squad goes to them and takes the hub,
// which heals round its holder; AIDLL never throws it.
TEST(Bots_MedicAssistHealsATeammate)
{
	Field field;
	world::ObjectTemplate* hub = field.templates.create("GenericFireArm", "test_hub_medic");
	hub->settings()["itemIndex"] = "4";
	hub->settings()["ammo.replenishingType"] = "RTHeal";
	hub->settings()["ammo.abilityRadius"] = "4";
	hub->settings()["ammo.abilityStrength"] = "20";
	hub->settings()["projectileTemplate"] = "test_hub_object";
	hub->settings()["fire.roundsPerMinute"] = "60";
	field.templates.create("SimpleObject", "test_hub_object");
	world::ObjectTemplate* kit = field.templates.create("Kit", "test_medic_kit");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"test_hub_medic", {}, {}});
	Console console;
	game::BotManager bots(*field.world, assistSettings(console));
	const int medic = field.world->addPlayer("Medic", 2, true);
	field.world->setKit(medic, "test_medic_kit", "us_light_soldier");
	field.world->joinSquad(medic, 1);
	field.world->spawnSoldier(medic);
	field.move(medic, -90, 0);
	const int patient = field.world->addPlayer("Patient", 2, false);
	field.world->joinSquad(patient, 1);
	field.world->spawnSoldier(patient);
	field.move(patient, -90, 10);
	game::GameWorld::PlayerInfo info;
	field.world->playerInfo(patient, info);
	field.world->setHitPoints(info.soldier, 40);
	bool assisted = false;
	for (int tick = 0; tick < 30 * 15; ++tick) {
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
		assisted = assisted || bots.behaviour(medic) == "MedicAssist";
	}
	CHECK(assisted);
	CHECK(field.world->supplyObjects().empty());
	CHECK(field.world->hitPoints(info.soldier) > 60);
}

// c4 (0x10083750, plan 0x10083ae0): with a charge in the kit, standing in
// a control point its team holds uncontested: 100, the charge in hand,
// 0.7 s, one press of fire; then the bot carries on.
TEST(Bots_C4InItsOwnControlPoint)
{
	Field field;
	world::ObjectTemplate* c4 = field.templates.create("GenericFireArm", "test_c4");
	c4->settings()["itemIndex"] = "5";
	c4->settings()["projectileTemplate"] = "bullet";
	c4->settings()["ammo.magSize"] = "2";
	c4->settings()["ammo.nrOfMags"] = "1";
	world::ObjectTemplate* kit = field.templates.create("Kit", "test_recon_kit");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"test_c4", {}, {}});
	Console console;
	game::BotManager bots(*field.world, assistSettings(console));
	const int recon = field.world->addPlayer("Recon", 2, true);
	field.world->setKit(recon, "test_recon_kit", "us_light_soldier");
	field.world->joinSquad(recon, 1);
	field.world->spawnSoldier(recon);
	field.move(recon, -100, 3); // EU's point at x -100, radius 10
	bool placing = false;
	int placedAt = -1;
	for (int tick = 0; tick < 30 * 6 && placedAt < 0; ++tick) {
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
		placing = placing || bots.behaviour(recon) == "c4";
		const auto rounds = field.world->playerRounds(recon, false, false);
		for (const auto& r : rounds) {
			if (r.weapon == "test_c4" && r.count > 0) {
				placedAt = tick;
			}
		}
	}
	CHECK(placing && placedAt > 0);
	settle(bots, 2, field.world.get());
	CHECK(bots.behaviour(recon) != "c4");
}

// The goal list of an order (0x10060300): from the area the bot is in to
// the target over the areas' neighbours, a waypoint of the pair
// (aiStrategicArea.addWayPoint) when it lies ahead and closer to the
// target; then a point in each area on the way, then the goal.
TEST(Bots_StrategicWaypointsOnTheWay)
{
	Field field;
	Console console;
	game::BotSettings settings = scriptedSettings(console);
	std::string out;
	for (const char* line : {"aiStrategicArea.createFromControlPoint pac 1 50", "aiStrategicArea.addNeighbour eu",
			 "aiStrategicArea.addObjectTypeFlag ControlPoint", "aiStrategicArea.createFromControlPoint eu 2 50",
			 "aiStrategicArea.addNeighbour pac", "aiStrategicArea.addObjectTypeFlag ControlPoint",
			 "aiStrategicArea.addWayPoint 0/0/40 Infantry pac eu", "aiStrategicArea.addWayPoint 0/0/-40 Vehicle eu pac"}) {
		console.execute(line, out);
	}
	game::BotManager bots(*field.world, settings);
	const int bot = field.world->addPlayer("Eu", 2, true);
	field.world->joinSquad(bot, 1);
	field.world->spawnSoldier(bot);
	field.move(bot, -100, 0); // in EU's area, ordered to PAC's at x 100
	settle(bots, 1, field.world.get());
	const std::vector<physics::Vec3> route = bots.route(bot);
	CHECK(route.size() == 2 && near(route[0].x, 0) && near(route[0].z, 40)); // the infantry waypoint, either direction
	CHECK(route.size() == 2 && route[1].x > 85);
}

// A driver whose fire plan keeps to the order's spot (+0x248) heads for
// the spot, not the target (the plan builds MoveToFinding to the spot in
// place of the chase, 0x1007ae2a / 0x1007c8f1); without it, it chases.
TEST(Bots_DriverFirePlanKeepsToTheOrderSpot)
{
	Field field;
	game::BotSettings settings;
	Console console;
	game::registerBotConsoleMethods(console, settings);
	std::string out;
	for (const char* line : {"aiTemplatePlugIn.create Mobile SpotCar_Mobile", "aiTemplatePlugIn.maxSpeed 20",
			 "aiTemplate.create SpotCar", "aiTemplate.addType ITGround", "aiTemplate.addPlugIn SpotCar_Mobile"}) console.execute(line, out);
	game::BotManager bots(*field.world, settings);
	const int id = field.soldier(2, true, -30, 0);
	const int enemy = field.soldier(1, false, 60, 0);
	auto* car = field.templates.create("PlayerControlObject", "spot_test_car");
	car->settings()["aiTemplate"] = "SpotCar";
	car->settings()["seatInformation"] = "spot_test_car 0/0/0 0/0/0";
	car->children().push_back({"spot_test_engine", {}, {}});
	field.templates.create("Engine", "spot_test_engine")->settings()["engineType"] = "194";
	const uint32_t vehicle = field.objects.create(car, {-30, 0, 0})->id();
	game::GameWorld::PlayerInfo self, target;
	CHECK(field.world->playerInfo(id, self) && field.world->playerInfo(enemy, target));
	self.vehicle = vehicle; self.driving = true; self.seat = 0; self.position = {-30, 0, 0};
	game::GameWorld::VehicleInfo v {};
	v.object = vehicle; v.position = self.position; v.working = true; v.forward = {0, 0, 1};
	v.boxMin = {-1, -1, -2}; v.boxMax = {1, 1, 2};
	game::BotManagerTestAccess::vehicles(bots, {v});
	auto vehicles = goalTestMesh({{-100, -100, 100, 100}});
	bots.setVehicleNavMesh(&vehicles);
	auto& bot = game::BotManagerTestAccess::bot(bots, id);
	bot.orderMove = true;
	bot.orderSpot = {-30, 0, -60};
	game::BotManagerTestAccess::firePlanDrive(bots, self, target, false);
	CHECK(near(bot.followTo.z, -60) && near(bot.followTo.x, -30) && !bot.chase);
	bot.orderMove = false;
	game::BotManagerTestAccess::firePlanDrive(bots, self, target, false);
	CHECK(near(bot.followTo.x, 60) && bot.chase); // out of sight: the chase
}

// The fire plan of a driver whose ControlInfo drives and aims with
// different inputs (0x100795a0's path from 0x10079dff: every shipped vehicle
// seat) is built without its moves against a soldier, or a vehicle with no
// polygon on the driver's mesh (0x10079e2f): no chase, nothing forgotten.
// One that turns and aims with the same input (SoldierCtrl's way) keeps the
// other path's chase unless it floats (the hover tank).
TEST(Bots_DriverFirePlanHoldsForSoldiersAndTargetsOffItsMesh)
{
	Field field;
	game::BotSettings settings;
	Console console;
	game::registerBotConsoleMethods(console, settings);
	std::string out;
	for (const char* line : {"aiTemplatePlugIn.create Mobile HoldCar_Mobile", "aiTemplatePlugIn.maxSpeed 20",
			 "aiTemplatePlugIn.create ControlInfo HoldCar_Ctrl", "aiTemplatePlugIn.driveTurnControl PIYaw",
			 "aiTemplatePlugIn.driveThrottleControl PIThrottle", "aiTemplatePlugIn.aimHorizontalControl PIMouseLookX",
			 "aiTemplatePlugIn.aimVerticalControl PIMouseLookY",
			 "aiTemplatePlugIn.create ControlInfo SharedCar_Ctrl", "aiTemplatePlugIn.driveTurnControl PIMouseLookX",
			 "aiTemplatePlugIn.driveThrottleControl PIThrottle", "aiTemplatePlugIn.aimHorizontalControl PIMouseLookX",
			 "aiTemplatePlugIn.aimVerticalControl PIMouseLookY",
			 "aiTemplatePlugIn.create ControlInfo FloatCar_Ctrl", "aiTemplatePlugIn.driveTurnControl PIRoll",
			 "aiTemplatePlugIn.driveThrottleControl PIThrottle", "aiTemplatePlugIn.aimHorizontalControl PIRoll",
			 "aiTemplatePlugIn.aimVerticalControl PIPitch", "aiTemplatePlugIn.isFloating 1",
			 "aiTemplate.create HoldCar", "aiTemplate.addType ITGround", "aiTemplate.addPlugIn HoldCar_Mobile",
			 "aiTemplate.addPlugIn HoldCar_Ctrl",
			 "aiTemplate.create SharedCar", "aiTemplate.addType ITGround", "aiTemplate.addPlugIn HoldCar_Mobile",
			 "aiTemplate.addPlugIn SharedCar_Ctrl",
			 "aiTemplate.create HoldAir", "aiTemplate.addType ITAir", "aiTemplate.addPlugIn HoldCar_Mobile",
			 "aiTemplate.create FloatCar", "aiTemplate.addType ITGround", "aiTemplate.addPlugIn HoldCar_Mobile",
			 "aiTemplate.addPlugIn FloatCar_Ctrl"}) console.execute(line, out);
	game::BotManager bots(*field.world, settings);
	const int id = field.soldier(2, true, -30, 0);
	const int enemy = field.soldier(1, false, 60, 0);
	field.templates.create("Engine", "hold_test_engine")->settings()["engineType"] = "194";
	const auto car = [&](const char* name, const char* ai, physics::Vec3 at) {
		auto* t = field.templates.create("PlayerControlObject", name);
		t->settings()["aiTemplate"] = ai;
		t->settings()["seatInformation"] = std::string(name) + " 0/0/0 0/0/0";
		t->children().push_back({"hold_test_engine", {}, {}});
		game::GameWorld::VehicleInfo v {};
		v.object = field.objects.create(t, {at.x, at.y, at.z})->id();
		v.position = at; v.working = true; v.forward = {0, 0, 1};
		v.boxMin = {-1, -1, -2}; v.boxMax = {1, 1, 2};
		return v;
	};
	const game::GameWorld::VehicleInfo own = car("hold_test_car", "HoldCar", {-30, 0, 0});
	const game::GameWorld::VehicleInfo shared = car("shared_test_car", "SharedCar", {-30, 0, 20});
	const game::GameWorld::VehicleInfo floats = car("float_test_car", "FloatCar", {-30, 0, 40});
	const game::GameWorld::VehicleInfo onMesh = car("hold_test_enemy", "HoldCar", {60, 0, 0});
	const game::GameWorld::VehicleInfo offMesh = car("hold_test_enemy2", "HoldCar", {60, 0, 150});
	const game::GameWorld::VehicleInfo flying = car("hold_test_air", "HoldAir", {60, 40, 150});
	game::BotManagerTestAccess::vehicles(bots, {own, shared, floats, onMesh, offMesh, flying});
	auto vehicles = goalTestMesh({{-100, -100, 100, 100}});
	bots.setVehicleNavMesh(&vehicles);
	game::GameWorld::PlayerInfo self, target;
	CHECK(field.world->playerInfo(id, self) && field.world->playerInfo(enemy, target));
	self.vehicle = own.object; self.driving = true; self.seat = 0; self.position = own.position;
	using Access = game::BotManagerTestAccess;
	CHECK(Access::firePlanHolds(bots, self, target)); // a soldier
	game::GameWorld::PlayerInfo riding = target;
	riding.vehicle = onMesh.object;
	CHECK(!Access::firePlanHolds(bots, self, riding)); // a vehicle on the mesh: the moves are built
	riding.vehicle = offMesh.object;
	CHECK(Access::firePlanHolds(bots, self, riding)); // one off it
	riding.vehicle = flying.object;
	CHECK(!Access::firePlanHolds(bots, self, riding)); // an aircraft's record isn't known: as before
	game::GameWorld::PlayerInfo other = self;
	other.vehicle = shared.object;
	CHECK(!Access::firePlanHolds(bots, other, target)); // one input turns and aims: the other path
	other.vehicle = floats.object;
	CHECK(Access::firePlanHolds(bots, other, target)); // ... unless it floats
	other.vehicle = 0; other.driving = false;
	CHECK(!Access::firePlanHolds(bots, other, target)); // on foot

	auto& bot = Access::bot(bots, id);
	bot.target = enemy;
	bot.known.push_back({});
	bot.known.back().player = enemy;
	bot.fireHolds = true;
	CHECK(!Access::firePlanDrive(bots, self, target, false)); // not forgotten
	CHECK(!bot.chase && !bot.manoeuvre && bot.target == enemy && bot.known.size() == 1);
	CHECK(!near(bot.followTo.x, 60)); // no move was asked for
	bot.fireHolds = false;
	Access::firePlanDrive(bots, self, target, false);
	CHECK(bot.chase && near(bot.followTo.x, 60)); // the other path's chase

	// The choice is the builder's, made when it runs (0x1007cf10): kept while
	// the plan stands, made again once another behaviour's plan has run or
	// the target or weapon changes; a rebuilt plan's statements start afresh.
	bot.firePlanBuilt = false;
	Access::fire(bots, self);
	CHECK(bot.firePlanBuilt && bot.fireHolds && !bot.chase);
	other = self;
	other.vehicle = shared.object;
	Access::fire(bots, other); // the plan stands: not asked again
	CHECK(bot.fireHolds);
	bot.firePlanBuilt = false; // as the arbitration leaves Fire
	Access::fire(bots, other);
	CHECK(bot.firePlanBuilt && !bot.fireHolds);
	bot.firePlanUnit = onMesh.object; // the target was in a vehicle when the plan was built: another target now
	Access::fire(bots, self);
	CHECK(bot.firePlanBuilt && bot.fireHolds && bot.firePlanUnit == 0);
	bot.planTarget = -1; // a new target or weapon
	Access::planFire(bots, self);
	CHECK(bot.planTarget == enemy && !bot.firePlanBuilt);
}

// The fire plan's choices are the builder's, and the builder runs again
// whenever Fire takes over from another behaviour (0x1007cf10 keeps a plan
// only while it is still the bot's): through the bot's own think and plan,
// with the same enemy and weapon each time. First the way the shipped
// drivers' sets leave Fire, the target lost and found again; then with the
// target kept, a behaviour that outbids Fire (RunOver's 65, in this set).
TEST(Bots_DriverFirePlanIsBuiltAgainWhenFireResumes)
{
	Field field;
	Console console;
	game::BotSettings settings = scriptedSettings(console);
	std::string out;
	for (const char* line : {"aiSettings.setVehicleBehaviour Tank MoveTo BBMoveTo BBPGotoWaypoint2d 4 UCUnion UnitWeights",
			 "aiSettings.setVehicleBehaviour Tank Idle BBIdle BBPIdle2d 5 UCUnion UnitWeights",
			 "aiSettings.setVehicleBehaviour Tank Fire BBFireInfantery BBPFireInfantery 4 UCFire UnitWeights",
			 "aiSettings.setVehicleBehaviour Tank RunOver BBRunOverSoldier BBPRunOverSoldier 6 UCUnion UnitWeights",
			 "aiSettings.setVehicleDefaultBehaviour Tank Idle",
			 "aiTemplatePlugIn.create Mobile ResumeCar_Mobile", "aiTemplatePlugIn.maxSpeed 20",
			 "aiTemplatePlugIn.create Unit ResumeCar_Unit", "aiTemplatePlugIn.equipmentTypeName Tank",
			 "aiTemplatePlugIn.create ControlInfo ResumeCar_Ctrl", "aiTemplatePlugIn.driveTurnControl PIYaw",
			 "aiTemplatePlugIn.driveThrottleControl PIThrottle", "aiTemplatePlugIn.aimHorizontalControl PIMouseLookX",
			 "aiTemplatePlugIn.aimVerticalControl PIMouseLookY",
			 "aiTemplate.create ResumeCar", "aiTemplate.addType ITGround", "aiTemplate.addPlugIn ResumeCar_Mobile",
			 "aiTemplate.addPlugIn ResumeCar_Unit", "aiTemplate.addPlugIn ResumeCar_Ctrl"}) console.execute(line, out);
	game::BotManager bots(*field.world, settings);
	const int id = field.soldier(2, true, -30, 0);
	const int enemy = field.soldier(1, false, 10, 0);
	auto* car = field.templates.create("PlayerControlObject", "resume_test_car");
	car->settings()["aiTemplate"] = "ResumeCar";
	car->settings()["seatInformation"] = "resume_test_car 0/0/0 0/0/0";
	car->children().push_back({"resume_test_engine", {}, {}});
	field.templates.create("Engine", "resume_test_engine")->settings()["engineType"] = "194";
	game::GameWorld::VehicleInfo v {};
	v.object = field.objects.create(car, {-30, 0, 0})->id();
	v.position = {-30, 0, 0}; v.working = true; v.forward = {1, 0, 0}; // facing the enemy
	v.boxMin = {-1, -1, -2}; v.boxMax = {1, 1, 2};
	auto vehicles = goalTestMesh({{-100, -100, 100, 100}});
	bots.setVehicleNavMesh(&vehicles);
	game::GameWorld::PlayerInfo self, target;
	CHECK(field.world->playerInfo(id, self) && field.world->playerInfo(enemy, target));
	self.vehicle = v.object; self.driving = true; self.seat = 0; self.position = v.position;
	using Access = game::BotManagerTestAccess;
	auto& bot = Access::bot(bots, id);
	const auto sees = [&](bool seen) {
		bot.known.clear();
		if (seen) {
			bot.known.push_back({});
			bot.known.back().player = enemy;
			bot.known.back().position = target.position;
			bot.known.back().everSeen = bot.known.back().seenClear = true;
		}
	};
	float now = 10;
	const auto round = [&] {
		Access::time(bots, now += 1.0f / 30);
		Access::vehicles(bots, {v});
		Access::thinkAndAct(bots, self, {self, target});
	};
	const physics::Vec3 spot {-30, 0, -60};

	sees(true);
	round();
	CHECK(bots.behaviour(id) == "Fire" && bot.target == enemy);
	CHECK(bot.firePlanBuilt && bot.fireHolds && !bot.orderMove); // a soldier: no moves; no order spot yet
	const int slot = bot.weaponSlot;

	// The enemy drops out of the bot's memory: Fire's urgency goes, another
	// behaviour's plan runs. The bot gets its order meanwhile.
	sees(false);
	round();
	CHECK(bots.behaviour(id) != "Fire" && !bot.firePlanBuilt && !bot.orderMove);
	bot.fireHolds = false; // what the old plan chose is not what the new one will
	bot.hasGoal = true;
	bot.goal = spot;
	bot.orderPosition = {1, 0, 0};
	sees(true);
	round();
	CHECK(bots.behaviour(id) == "Fire" && bot.target == enemy && bot.weaponSlot == slot);
	CHECK(bot.firePlanBuilt && bot.fireHolds); // chosen again
	CHECK(bot.orderMove && near(bot.orderSpot.x, -30) && near(bot.orderSpot.z, -60));
	// The plan's moves, on what the bot's own round left (this car has no
	// gun the world knows, so fire() itself stops short of them).
	Access::firePlanDrive(bots, self, target, false);
	CHECK(near(bot.followTo.x, -30) && near(bot.followTo.z, -60) && !bot.chase); // it makes for the spot

	// The target kept: the car at speed with the soldier ahead, RunOver outbids Fire.
	bot.hasGoal = false;
	v.velocity = {12, 0, 0};
	round();
	CHECK(bots.behaviour(id) == "RunOver" && bot.target == enemy && bot.planTarget == enemy);
	CHECK(!bot.firePlanBuilt && !bot.orderMove);
	bot.fireHolds = false;
	v.velocity = {};
	round();
	CHECK(bots.behaviour(id) == "Fire" && bot.target == enemy && bot.weaponSlot == slot);
	CHECK(bot.firePlanBuilt && bot.fireHolds && !bot.orderMove); // chosen again: no spot now, it stays where it is
	CHECK(!Access::firePlanDrive(bots, self, target, false)); // out of sight: nothing forgotten
	CHECK(near(bot.followTo.z, -60) && !bot.chase && bot.target == enemy); // and no new move
}

// An area on the way whose points are all off the bot's mesh: after 20
// tries the original takes the area's position for that map (0x10060300 ->
// vt+0x10, 0x1005d7f0: its setOrderPosition for the map), not the control
// point. Suez's InnerBridgeLock: its point stands on high ground off the
// vehicle mesh; its Vehicle order position is on the bridge road.
TEST(Bots_RouteAreaOffTheMeshTakesItsOrderPosition)
{
	Field field([](Field& f) {
		world::ObjectTemplate* point = f.templates.create("ControlPoint", "cp_mid");
		point->settings()["controlPointId"] = "3";
		f.objects.create(point, {0, 0, 0});
	});
	Console console;
	game::BotSettings settings = scriptedSettings(console);
	std::string out;
	for (const char* line : {"aiStrategicArea.createFromControlPoint eu 2 50", "aiStrategicArea.addNeighbour mid",
			 "aiStrategicArea.createFromControlPoint mid 3 50", "aiStrategicArea.addNeighbour eu",
			 "aiStrategicArea.addNeighbour pac", "AIStrategicArea.setOrderPosition Vehicle 0/0/-60",
			 "aiStrategicArea.createFromControlPoint pac 1 50", "aiStrategicArea.addNeighbour mid",
			 "aiStrategicArea.addWayPoint 0/0/80 Infantry eu mid"}) { // the vehicles' route has none
		console.execute(line, out);
	}
	game::BotManager bots(*field.world, settings);
	// The vehicles' road runs south of the middle point, out of its reach.
	auto vehicles = goalTestMesh({{-120, -70, 120, -50}, {-120, -70, -80, 10}});
	bots.setVehicleNavMesh(&vehicles);
	const int id = field.soldier(2, true, -100, 0);
	game::GameWorld::PlayerInfo self;
	CHECK(field.world->playerInfo(id, self));
	game::BotManagerTestAccess::routeVia(bots, self, 2, 1);
	const auto& via = game::BotManagerTestAccess::bot(bots, id).via;
	CHECK(via.size() == 1 && via[0].area == 1);
	CHECK(via.size() == 1 && near(via[0].position.x, 0) && near(via[0].position.z, -60));
}

// The AI deviation (BF2142.exe 0x00892b70): (1 - skill) x 14 at a new
// target. A perfect bot hits nearly every round at 40 m, an unskilled one
// rarely.
TEST(Bots_AimErrorBySkill)
{
	float ratio[2] = {};
	int index = 0;
	for (const float skill : {1.0f, 0.0f}) {
		Field field;
		Console console;
		game::BotSettings settings = scriptedSettings(console);
		settings.skill = skill;
		game::BotManager bots(*field.world, settings);
		const int bot = field.soldier(2, true, 0, 0);
		const int enemy = field.soldier(1, false, 0, 40);
		game::GameWorld::PlayerInfo info;
		field.world->playerInfo(enemy, info);
		field.world->setHitPoints(info.soldier, 1e6f);
		for (int tick = 0; tick < 30 * 6; ++tick) {
			bots.update(1 / 30.0f);
			field.world->tick(1 / 30.0f);
		}
		const int fired = field.fired(bot);
		CHECK(fired > 10);
		ratio[index++] = fired > 0 ? static_cast<float>(field.hits(bot)) / static_cast<float>(fired) : 0;
	}
	CHECK(ratio[0] > 0.8f && ratio[1] < 0.35f);
}

// MoveTo and the SAI: two EU squads on a field where PAC holds a point and
// one is neutral. The side runs basicAttackEnemy (enemy point and a
// neutral area: 40), orders its squads to attack, and they walk there
// (urgency 2: an area the team does not hold).
TEST(Bots_StrategyOrdersSquadsToAttack)
{
	Field field;
	world::ObjectTemplate* neutral = field.templates.create("ControlPoint", "cp_mid");
	neutral->settings()["controlPointId"] = "3";
	neutral->settings()["team"] = "0";
	neutral->settings()["radius"] = "10";
	field.objects.create(neutral, {0, 0, 60});
	field.world = std::make_unique<game::GameWorld>(field.templates, field.objects);
	field.world->enablePhysics(field.files, field.collisionTemplates,
		{[](float, float) { return 0.0f; }, [](float, float, physics::Vec3& normal) {
			 normal = {0, 1, 0};
			 return 0.0f;
		 }});
	field.world->autoRespawn = false;
	field.world->startRound();
	Console console;
	game::BotSettings settings = scriptedSettings(console);
	game::BotManager bots(*field.world, settings);
	std::vector<int> team;
	for (int i = 0; i < 4; ++i) {
		const int id = field.world->addPlayer("Eu", 2, true);
		field.world->joinSquad(id, i < 2 ? 1 : 2);
		field.world->spawnSoldier(id);
		team.push_back(id);
	}
	settle(bots, 1);
	CHECK(bots.strategy(2) == "basicAttackEnemy");
	for (int squad = 1; squad <= 2; ++squad) {
		// The SAI posts its order as the game's commander order to the
		// bot-led squads too (0x10062b80 -> 0x004c5530), and the bot leader
		// taking it orders its squad (the leader's map attack, 0x008968d0).
		const game::GameWorld::SquadOrder* order = bots.squadOrder(2, squad);
		CHECK(order && order->type == game::GameWorld::OrderType::Attack);
		CHECK(order && (near(order->position.z, 60) || near(order->position.x, 100)));
		const game::GameWorld::SquadOrder* posted = field.world->squadOrder(2, squad);
		CHECK(posted && posted->type == game::GameWorld::OrderType::MapAttack && posted->fromCommander);
		CHECK(posted && order && near(posted->position.x, order->position.x) && near(posted->position.z, order->position.z));
		const game::GameWorld::SquadOrder* leader = field.world->squadLeaderOrder(2, squad);
		CHECK(leader && leader->type == game::GameWorld::OrderType::MapAttack && !leader->fromCommander);
		CHECK(leader && order && near(leader->position.x, order->position.x) && near(leader->position.z, order->position.z));
	}
	CHECK(bots.behaviour(team[0]) == "MoveTo");
	for (int tick = 0; tick < 30 * 12; ++tick) {
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
	}
	// Walking to the neutral point at z 60 or PAC's at x 100.
	int closer = 0;
	for (int id : team) {
		game::GameWorld::PlayerInfo info;
		field.world->playerInfo(id, info);
		// (The members walk to their slots beside the leader and trail it:
		// a member's slot is given again only as it idles there or is
		// re-goaled, 0x100c0890.)
		closer += info.position.z > 10 || info.position.x > 10;
	}
	CHECK(closer == 4);
}

// The SAI posts its order through IBFCommander (AIDLL 0x100ccc70 /
// 0x100cccb0 -> 0x00897120 -> squad manager slot 0x4c, 0x004c5530), whose
// 2/0x1a asks a human squad leader to accept it: the game's commander order
// (a map attack or defend) for every squad it picks, bot-led ones too.
TEST(Bots_StrategyOrdersAHumanLeadersSquadThroughTheCommander)
{
	Field field;
	world::ObjectTemplate* neutral = field.templates.create("ControlPoint", "cp_mid");
	neutral->settings()["controlPointId"] = "3";
	neutral->settings()["team"] = "0";
	neutral->settings()["radius"] = "10";
	field.objects.create(neutral, {0, 0, 60});
	field.world = std::make_unique<game::GameWorld>(field.templates, field.objects);
	field.world->enablePhysics(field.files, field.collisionTemplates,
		{[](float, float) { return 0.0f; }, [](float, float, physics::Vec3& normal) {
			 normal = {0, 1, 0};
			 return 0.0f;
		 }});
	field.world->autoRespawn = false;
	field.world->startRound();
	Console console;
	game::BotSettings settings = scriptedSettings(console);
	game::BotManager bots(*field.world, settings);
	const int human = field.world->addPlayer("Me", 2, false);
	field.world->joinSquad(human, 1);
	field.world->spawnSoldier(human);
	for (int i = 0; i < 3; ++i) {
		const int id = field.world->addPlayer("Eu", 2, true);
		field.world->joinSquad(id, i < 1 ? 1 : 2);
		field.world->spawnSoldier(id);
	}
	settle(bots, 1);
	const game::GameWorld::SquadOrder* order = field.world->squadOrder(2, 1);
	CHECK(order && order->type == game::GameWorld::OrderType::MapAttack && order->serial > 0 && !order->accepted);
	const game::GameWorld::SquadOrder* botLed = field.world->squadOrder(2, 2);
	CHECK(botLed && botLed->type == game::GameWorld::OrderType::MapAttack && botLed->fromCommander);
	CHECK(bots.squadOrder(2, 1) && bots.squadOrder(2, 2));
	// The human turns it down: it goes.
	field.world->acceptOrder(human, false);
	CHECK(!field.world->squadOrder(2, 1));
}

// 0x10062b80 skips the post when the picked squad already has the area
// (0x100c0f40) and its leader member has no bot (0x100bf510): a new strategy
// re-picks every squad for the one area, the bot-led squad is posted it
// again, the human leader is not asked a second time.
TEST(Bots_StrategyDoesNotRepostTheSameAreaToAHumanLeader)
{
	Field field;
	world::ObjectTemplate* neutral = field.templates.create("ControlPoint", "cp_mid");
	neutral->settings()["controlPointId"] = "3";
	neutral->settings()["team"] = "0";
	neutral->settings()["radius"] = "10";
	field.objects.create(neutral, {0, 0, 60});
	field.world = std::make_unique<game::GameWorld>(field.templates, field.objects);
	field.world->enablePhysics(field.files, field.collisionTemplates,
		{[](float, float) { return 0.0f; }, [](float, float, physics::Vec3& normal) {
			 normal = {0, 1, 0};
			 return 0.0f;
		 }});
	field.world->autoRespawn = false;
	field.world->startRound();
	Console console;
	game::BotSettings settings = scriptedSettings(console);
	std::string out;
	for (const char* line : {"aiStrategy.createStrategy first", "aiStrategy.NumberOfAttacks 1", "aiStrategy.createStrategy second",
			 "aiStrategy.NumberOfAttacks 1", "ai.addSAIStrategy 2 first", "ai.addSAIStrategy 2 second",
			 "aiStrategy.forceStrategy first 2"}) {
		console.execute(line, out);
	}
	game::BotManager bots(*field.world, settings);
	bots.attach(settings);
	const int human = field.world->addPlayer("Me", 2, false);
	field.world->joinSquad(human, 1);
	field.world->spawnSoldier(human);
	for (int i = 0; i < 3; ++i) {
		const int id = field.world->addPlayer("Eu", 2, true);
		field.world->joinSquad(id, i < 1 ? 1 : 2);
		field.world->spawnSoldier(id);
	}
	settle(bots, 1);
	const game::GameWorld::SquadOrder* mine = field.world->squadOrder(2, 1);
	const game::GameWorld::SquadOrder* theirs = field.world->squadOrder(2, 2);
	CHECK(mine && theirs);
	const uint32_t mineSerial = mine ? mine->serial : 0;
	const uint32_t theirSerial = theirs ? theirs->serial : 0;
	console.execute("aiStrategy.forceStrategy second 2", out);
	settle(bots, 1);
	mine = field.world->squadOrder(2, 1);
	theirs = field.world->squadOrder(2, 2);
	CHECK(mine && mine->serial == mineSerial);
	CHECK(theirs && theirs->serial > theirSerial);
}

// No bot commander exists while a human commands (AIDLL 0x10089fa0's check of
// the SAI's human-commander flag): the same field posts no order to the human
// leader's squad.
TEST(Bots_HumanCommanderGetsNoSaiOrderPosted)
{
	Field field;
	world::ObjectTemplate* neutral = field.templates.create("ControlPoint", "cp_mid");
	neutral->settings()["controlPointId"] = "3";
	neutral->settings()["team"] = "0";
	neutral->settings()["radius"] = "10";
	field.objects.create(neutral, {0, 0, 60});
	field.world = std::make_unique<game::GameWorld>(field.templates, field.objects);
	field.world->enablePhysics(field.files, field.collisionTemplates,
		{[](float, float) { return 0.0f; }, [](float, float, physics::Vec3& normal) {
			 normal = {0, 1, 0};
			 return 0.0f;
		 }});
	field.world->autoRespawn = false;
	field.world->startRound();
	field.world->setCommanderEnabled(true);
	Console console;
	game::BotSettings settings = scriptedSettings(console);
	game::BotManager bots(*field.world, settings);
	const int boss = field.world->addPlayer("Boss", 2, false);
	CHECK(field.world->setCommander(2, boss));
	const int human = field.world->addPlayer("Me", 2, false);
	field.world->joinSquad(human, 1);
	field.world->spawnSoldier(human);
	for (int i = 0; i < 2; ++i) {
		const int id = field.world->addPlayer("Eu", 2, true);
		field.world->joinSquad(id, 1);
		field.world->spawnSoldier(id);
	}
	settle(bots, 1);
	CHECK(!field.world->squadOrder(2, 1));
}

namespace {

// A round on Cerbere_Landing (gpm_sp, 16) with the game's own AI scripts:
// the real terrain, navigation mesh, control points and strategic areas;
// four bots a side in squads. With `staticObjects`, also the level's static
// objects (all of Objects/' templates, then StaticObjects.con) for soldiers
// to collide with, as `bf2142 +level` loads them.
struct CerbereLanding {
	io::FileManager files;
	Console console {&files};
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	terrain::HeightmapCluster heightmaps;
	game::BotSettings settings;
	physics::CollisionTemplateManager collisionTemplates;
	std::unique_ptr<game::GameWorld> world;
	std::optional<ai::NavMesh> mesh;
	std::unique_ptr<game::BotManager> bots;
	std::vector<int> players;
	size_t weaponScripts = 0;
	bool loaded = false;

	CerbereLanding(const char* gameDir, bool staticObjects)
	{
		files.setRootPath(gameDir);
		files.addSearchPath("mods/bf2142");
		files.setMountingAllowed(true);
		const std::string level = "Levels/Cerbere_Landing/";
		CHECK(files.mountArchive(level + "server.zip", level));
		std::string out;
		if (staticObjects) {
			bindMethod(console, "fileManager.mountArchive", ConsoleAccess::Anyone,
				[this](std::string archive, std::string mountPoint, bool) { files.mountArchive(archive, mountPoint); }, 2);
			CHECK(console.run("ServerArchives.con", {}, out));
		} else {
			CHECK(files.mountArchive("Objects/Weapons_server.zip", "Objects\\Weapons"));
		}
		files.setMountingAllowed(false);
		world::registerWorldConsoleMethods(console, templates, objects);
		world::registerUntypedTemplateProperties(console, templates,
			{"controlPointId", "team", "radius", "unableToChangeTeam", "setControlPointId", "timeToGetControl",
				"timeToLoseControl", "areaValueTeam1", "areaValueTeam2", "collisionMesh", "hasMobilePhysics"});
		terrain::registerTerrainConsoleMethods(console, heightmaps, files);
		physics::registerCollisionConsoleMethods(console, collisionTemplates);
		game::registerBotConsoleMethods(console, settings);
		for (const std::string& script : {std::string("AI/AIBehaviours.ai"), std::string("AI/AIDefaultStrategies.ai"),
				 std::string("AI/AIDefaultStrategiesAdd.ai"), level + "GameModes/gpm_sp/16/ai/StrategicAreas.ai"}) {
			CHECK(console.run(script, {}, out));
		}
		for (const std::string& script : world::templateScripts(files, "Objects/Weapons/", true)) {
			if (script.size() > 3 && script.compare(script.size() - 3, 3, ".ai") == 0) {
				console.run(script, {}, out);
				++weaponScripts;
			}
		}
		if (staticObjects) {
			templates.setLoading(true);
			world::loadObjectTemplates(console, files, "Objects/", false);
			templates.setLoading(false);
			console.run(level + "StaticObjects.con", {}, out);
		}

		// The level: terrain, control points and spawn points.
		console.run(level + "Heightdata.con", {}, out);
		console.run(level + "GameModes/gpm_sp/16/GamePlayObjects.con", {"host"}, out);
		const terrain::Heightmap* ground = heightmaps.primary();
		CHECK(ground && ground->loaded());
		if (!ground || !ground->loaded()) {
			return;
		}
		for (const char* name : {"us_light_soldier", "pac_light_soldier"}) {
			world::ObjectTemplate* soldier = templates.find(name) ? templates.find(name) : templates.create("Soldier", name);
			soldier->settings()["armor.maxHitPoints"] = "100";
		}
		for (const char* name : {"eu_ar_rifle", "as_ar_rifle"}) {
			world::ObjectTemplate* gun = templates.find(name) ? templates.find(name) : templates.create("GenericFireArm", name);
			gun->settings()["projectileTemplate"] = "test_bullet";
			gun->settings()["aiTemplate"] = name; // as the shipped rifles: the AI knows them by it
			gun->settings()["velocity"] = "300";
			gun->settings()["fire.roundsPerMinute"] = "600";
			gun->settings()["ammo.magSize"] = "30";
			gun->settings()["ammo.nrOfMags"] = "50";
		}
		templates.create("GenericProjectile", "test_bullet")->settings()["damage"] = "34";
		world = std::make_unique<game::GameWorld>(templates, objects);
		physics::Ground surface;
		surface.height = [ground](float x, float z) { return ground->heightAt(x, z); };
		surface.heightAndNormal = [ground](float x, float z, physics::Vec3& normal) { // as main.cpp
			std::array<float, 3> n {};
			const float height = ground->heightAndNormal(x, z, n);
			normal = {n[0], n[1], n[2]};
			return height;
		};
		world->enablePhysics(files, collisionTemplates, std::move(surface));
		world->startRound();
		std::vector<uint8_t> qtr, clb;
		if (files.readFile(level + "AIPathFinding/Infantry.qtr", qtr) && files.readFile(level + "AIPathFinding/Infantry.clb", clb)) {
			mesh = ai::parseNavMesh(qtr, clb);
		}
		CHECK(mesh.has_value());
		bots = std::make_unique<game::BotManager>(*world, settings);
		bots->setNavMesh(mesh ? &*mesh : nullptr);
		for (int team = 1; team <= 2; ++team) {
			for (int i = 0; i < 4; ++i) {
				const int id = world->addPlayer(team == 1 ? "Pac" : "Eu", team, true);
				world->joinSquad(id, world->openSquad(team));
				CHECK(world->spawnSoldier(id));
				players.push_back(id);
			}
		}
		loaded = true;
	}

	physics::Vec3 position(int id) const
	{
		game::GameWorld::PlayerInfo info;
		world->playerInfo(id, info);
		return info.position;
	}
	int fired(int id) const
	{
		const auto rounds = world->playerRounds(id, false, false);
		return rounds.empty() ? 0 : rounds[0].count;
	}
	void run(float seconds)
	{
		for (int tick = 0; tick < static_cast<int>(seconds * 30); ++tick) {
			bots->update(1 / 30.0f);
			world->tick(1 / 30.0f);
		}
	}
};

} // namespace

// The scripts' settings, the first orders, and a minute: the bots head off
// and meet.
TEST(Bots_CerbereLanding)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	CerbereLanding round(gameDir, false);
	game::BotSettings& settings = round.settings;
	// AIBehaviours.ai: 13 infantry behaviours; Fire on UCFire.
	const ai::VehicleSetup& infantry = settings.vehicle("Infantery");
	CHECK(infantry.behaviours.size() == 13 && settings.modifier("Fire") == 7.5f && settings.modifier("Idle") == 0.1f);
	CHECK(settings.curves.count("UCFire") && near(settings.curves.at("UCFire").a, -0.22f));
	CHECK(settings.vehicle("Tank").behaviours.size() == 7 && settings.vehicle("Car").behaviours.size() == 7);
	// Weapons.ai: the rifles, the sniper rifle and the defibrillator.
	CHECK(round.weaponScripts > 40);
	const game::WeaponAi rifle = settings.weapon("eu_ar_rifle");
	CHECK(rifle.maxRange == 72 && near(rifle.optimal, 0.35f) && rifle.strength[0] == 5 && rifle.firingPose == 2);
	CHECK(settings.weapon("Unl_Defibrillator").type == game::WeaponAi::Revive && settings.weapon("Unl_Defibrillator").maxRange == 60);
	// The strategies and the level's areas.
	CHECK(settings.strategy.strategies.count("basicAttackEnemy") && settings.strategy.strategies.count("basicGuard"));
	CHECK((settings.strategy.sideStrategies[1] == std::vector<std::string> {"basicAttackEnemy", "basicGuard"}));
	CHECK(settings.strategy.areas.size() == 4 && settings.strategy.waypoints.size() == 12);
	if (!round.loaded) {
		return;
	}
	game::GameWorld& world = *round.world;
	game::BotManager& bots = *round.bots;
	CHECK(world.controlPointList().size() == 4);
	bots.update(1 / 30.0f);
	// Both sides attack (the enemy holds points, none is neutral: weight 0
	// for both strategies, the first added runs). PAC (South Offices, 301)
	// goes for its neighbours Roadblock Area or South Town Center; EU for
	// South Offices, the one area next to its own that it doesn't hold.
	CHECK(bots.strategy(1) == "basicAttackEnemy" && bots.strategy(2) == "basicAttackEnemy");
	const auto orderedTo = [&](int team, float x, float z) {
		for (int squad = 1; squad <= 9; ++squad) {
			const game::GameWorld::SquadOrder* order = bots.squadOrder(team, squad);
			if (order && order->type == game::GameWorld::OrderType::Attack && near(order->position.x, x, 0.01f)
				&& near(order->position.z, z, 0.01f)) {
				return true;
			}
		}
		return false;
	};
	CHECK(orderedTo(1, 19.5134f, 83.7731f) || orderedTo(1, 6.79578f, -38.4976f));
	CHECK(orderedTo(2, 58.1218f, -122.23f));
	CHECK(!orderedTo(1, 19.7761f, 189.227f)); // the Command Center has no PAC neighbour
	// A minute: they head off and meet.
	std::vector<physics::Vec3> start;
	for (int id : round.players) {
		start.push_back(round.position(id));
	}
	round.run(60);
	int moved = 0, fired = 0;
	for (size_t i = 0; i < round.players.size(); ++i) {
		game::GameWorld::PlayerInfo info;
		world.playerInfo(round.players[i], info);
		moved += !info.alive || physics::lengthSquared(info.position - start[i]) > 20 * 20;
		fired += round.fired(round.players[i]);
	}
	CHECK(moved >= 6);
	CHECK(fired > 0);
	// Nothing thrown out of the world on the way (finite, within 100 km).
	CHECK(world.objectsOutOfWorld().empty());
}

// The same round among the level's static objects (houses, walls, rocks,
// bushes): the bots must still get through. They used to wedge a few metres
// from their spawns: soldiers collided with collision LODs that are not
// theirs (a bush's projectile-only LOD; 0x006e4880 files LODs by collision
// type), and spheres whose centre lay behind a face were pushed through it
// (0x006c3890 drops those contacts).
TEST(Bots_CerbereLandingAmongStaticObjects)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	CerbereLanding round(gameDir, true);
	CHECK(round.loaded);
	if (!round.loaded) {
		return;
	}
	CHECK(round.world->staticCollision().triangles() > 10000);
	std::vector<physics::Vec3> start;
	for (int id : round.players) {
		start.push_back(round.position(id));
	}
	// Every 10 s, how far each bot walking to its goal got in the last 10 s:
	// tens of metres when it walks; one wedged in geometry gets nowhere.
	std::vector<physics::Vec3> last = start;
	int walking = 0, stuck = 0;
	for (int interval = 0; interval < 6; ++interval) {
		round.run(10);
		for (size_t i = 0; i < round.players.size(); ++i) {
			game::GameWorld::PlayerInfo info;
			round.world->playerInfo(round.players[i], info);
			if (info.alive && !info.vehicle && round.bots->behaviour(info.id) == "MoveTo") {
				++walking;
				stuck += physics::lengthSquared(info.position - last[i]) < 6 * 6;
			}
			last[i] = info.position;
		}
	}
	int moved = 0, fired = 0;
	for (size_t i = 0; i < round.players.size(); ++i) {
		game::GameWorld::PlayerInfo info;
		round.world->playerInfo(round.players[i], info);
		moved += !info.alive || info.vehicle || physics::lengthSquared(info.position - start[i]) > 20 * 20;
		fired += round.fired(round.players[i]);
	}
	std::printf("  %d of %d bots moved over 20 m, %d of %d walking samples stuck, %d rounds fired\n", moved,
		static_cast<int>(round.players.size()), stuck, walking, fired);
	CHECK(moved >= 6);
	CHECK(stuck * 4 <= walking);
	CHECK(fired > 0);
}

// The path follower (0x10095fc0, 0x10095720, 0x10092bc0) on Cerbere_Landing's
// infantry mesh: a path to the Command Center whose waypoints lie on the
// portals they cross; a walker at 5 m/s reaching each within 0.5 m gets
// there; one that pushes and doesn't move fails after 10 s. A move that
// fails on the way (blocked with no cluster path left, 0x10095470) is asked
// for again from where the bot is, as the bots' MoveTo does.
TEST(Bots_PathFollowerOnCerbereLanding)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	CerbereLanding round(gameDir, false);
	CHECK(round.loaded && round.mesh.has_value());
	if (!round.loaded || !round.mesh) {
		return;
	}
	const ai::NavMesh& mesh = *round.mesh;
	const physics::Vec3 start = round.position(round.players[0]);
	const ai::Vec3 from {start.x, start.y, start.z};
	const ai::Vec3 to {19.7761f, 106.928f, 189.227f}; // the Command Center's order position
	ai::PathFollower follower;
	ai::FollowerSettings settings;
	follower.request(mesh, from, to, settings, 0);
	CHECK(follower.planned() && !follower.failed() && follower.waypoints().size() > 3);
	int onPortal = 0, portals = 0;
	for (const ai::Waypoint& w : follower.waypoints()) {
		if (!w.portal) {
			continue;
		}
		++portals;
		const float ex = w.b.x - w.a.x, ez = w.b.z - w.a.z;
		const float cross = std::fabs(ex * (w.p.z - w.a.z) - ez * (w.p.x - w.a.x)) / std::max(std::sqrt(ex * ex + ez * ez), 1e-4f);
		const float t = ((w.p.x - w.a.x) * ex + (w.p.z - w.a.z) * ez) / std::max(ex * ex + ez * ez, 1e-6f);
		onPortal += cross < 0.01f && t >= -1e-3f && t <= 1.001f;
	}
	CHECK(portals > 0 && onPortal == portals);
	// Walk it: 1/6 m a tick, the height from the mesh.
	ai::Vec3 at = from;
	bool arrived = false;
	float now = 0;
	int replans = 0;
	for (int tick = 0; tick < 30 * 120 && !arrived; ++tick) {
		now += 1 / 30.0f;
		ai::PathFollower::Steer steer = follower.steer(mesh, at, now);
		if (!steer.ok && follower.failed() && replans < 30) {
			++replans;
			follower.request(mesh, at, to, settings, now);
			steer = follower.steer(mesh, at, now);
		}
		CHECK(steer.ok);
		if (!steer.ok) {
			break;
		}
		arrived = steer.arrived;
		const float dx = steer.point.x - at.x, dz = steer.point.z - at.z;
		const float d = std::sqrt(dx * dx + dz * dz);
		const float step = std::min(d, 5.0f / 30);
		if (d > 1e-4f) {
			at.x += dx / d * step;
			at.z += dz / d * step;
		}
		const int32_t polygon = mesh.findPolygon(at, 5.0f);
		if (polygon >= 0) {
			at.y = mesh.planeHeight(static_cast<uint32_t>(polygon), at);
		}
		follower.progress(at, 1, now);
	}
	CHECK(arrived);
	std::printf("  arrived at %.1f s after %d replans\n", now, replans);
	CHECK(std::sqrt((at.x - to.x) * (at.x - to.x) + (at.z - to.z) * (at.z - to.z)) < 1);
	// Stuck: pushing without moving fails after 10 s, not before.
	ai::PathFollower stuck;
	stuck.request(mesh, from, to, settings, 0);
	for (float t = 0; t < 9.5f; t += 0.1f) {
		stuck.progress(from, 1, t);
	}
	CHECK(!stuck.failed());
	for (float t = 9.5f; t < 10.5f; t += 0.1f) {
		stuck.progress(from, 1, t);
	}
	CHECK(stuck.failed() && !stuck.steer(mesh, from, 10.5f).ok);
}

// A constant condition (0x100a9620, 0x1005cce0, 0x1005ce20): the friendly
// value for Friendly, the enemy's otherwise (Both too), minus the
// constant (or over it for the Quotient compares) against 0.
TEST(Bots_StrategyConditions)
{
	using C = ai::StrategyCondition;
	ai::SideStatus friendly, enemy;
	friendly.controlPoints = 3;
	enemy.controlPoints = 1;
	C c;
	c.type = 14;
	c.constant = 2;
	c.compare = C::Compare::EqualGreater;
	CHECK(ai::conditionValue(c, friendly, enemy) == 1);
	c.side = 2; // Both: the enemy's
	CHECK(ai::conditionValue(c, friendly, enemy) == -1);
	c.side = 0;
	c.compare = C::Compare::QuotientSmaller; // 3 / 2 <= 0
	CHECK(ai::conditionValue(c, friendly, enemy) == -1);
	c.constant = 0;
	c.compare = C::Compare::QuotientGreater; // no constant: 1
	CHECK(ai::conditionValue(c, friendly, enemy) == 1);
	c.conditional = C::Conditional::Fuzzy;
	CHECK(ai::conditionValue(c, friendly, enemy) == 1000);
	c.constant = 1;
	c.compare = C::Compare::DifferenceSmaller;
	c.conditional = C::Conditional::FuzzySqr; // -(3 - 1) squared, signed
	CHECK(ai::conditionValue(c, friendly, enemy) == -4);
}

// BBPFlee's plan (0x10085fc0, 0x10085de0): under 30 % health with the
// camouflage, the bot takes it in hand, runs to a point 50 m (+-20 m)
// away from the enemy while holding the camouflage for 4 s, and the plan
// is locked until both are done.
TEST(Bots_FleeRunsFiftyMetresAway)
{
	Field field;
	world::ObjectTemplate* camo = field.templates.create("GenericFireArm", "test_camo");
	camo->settings()["itemIndex"] = "5";
	world::ObjectTemplate* kit = field.templates.create("Kit", "test_recon_kit");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"test_camo", {}, {}});
	Console console;
	game::BotSettings settings = scriptedSettings(console);
	std::string out;
	console.execute("aiSettings.setVehicleBehaviour Infantery Flee BBFlee BBPFlee 7 UCUnion UnitWeights", out);
	settings.modifiers["StandardWeights"]["Flee"] = 1;
	game::BotManager bots(*field.world, settings);
	const int bot = field.world->addPlayer("Recon", 2, true);
	field.world->setKit(bot, "test_recon_kit", "us_light_soldier");
	field.world->spawnSoldier(bot);
	field.move(bot, 0, 0);
	const int enemy = field.soldier(1, false, 0, 400);
	settle(bots, 11, field.world.get()); // more than 10 s since spawning
	game::GameWorld::PlayerInfo info;
	field.world->playerInfo(bot, info);
	field.world->setHitPoints(info.soldier, 20);
	game::GameWorld::PlayerInfo enemyInfo;
	field.world->playerInfo(enemy, enemyInfo);
	field.world->setHitPoints(enemyInfo.soldier, 1e6f);
	field.move(enemy, 25, 0); // ahead: the bot walks to the control point at +x
	field.move(bot, 0, 0);
	bool fled = false, camoOn = false;
	for (int tick = 0; tick < 30 * 8; ++tick) {
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
		fled = fled || bots.behaviour(bot) == "Flee";
		game::GameWorld::PlayerInfo now;
		field.world->playerInfo(bot, now);
		camoOn = camoOn || now.cloaked;
	}
	field.world->playerInfo(bot, info);
	std::printf("  fled to (%.1f, %.1f), camouflage %s\n", info.position.x, info.position.z, camoOn ? "on" : "off");
	CHECK(fled);
	CHECK(info.position.x < -15); // away from the enemy
}

// Tap or hold (0x100777a0): the trigger is held only for a weapon whose
// fire mode is 2, the first fire.addFireRate (kept in order as
// fire.addFireRate.list); as_ar_rifle's [2, 0] holds, a single-shot [0]
// taps.
TEST(Bots_FireRateListKeptInOrder)
{
	Console console;
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	world::registerWorldConsoleMethods(console, templates, objects);
	world::registerUntypedTemplateProperties(console, templates, {"fire.addFireRate", "fire.roundsPerMinute"});
	std::string out;
	for (const char* line : {"ObjectTemplate.create GenericFireArm test_rifle", "ObjectTemplate.fire.addFireRate 2",
			 "ObjectTemplate.fire.addFireRate 0", "ObjectTemplate.fire.roundsPerMinute 600"}) {
		console.execute(line, out);
	}
	const world::ObjectTemplate* rifle = templates.find("test_rifle");
	CHECK(rifle && rifle->settings().at("fire.addFireRate.list") == "2 0");
	CHECK(rifle && rifle->settings().count("fire.roundsPerMinute.list") == 0);
}

// The seat value (0x100d3e70) of the bot's own soldier: health x (its
// weapons' strengths against the objects it knows + 0.3 x the soldier's
// maxSpeed 5 x 1.5 x 0.5). The rifle (strength 5 against infantry)
// counts once an enemy soldier is known.
TEST(Bots_SeatValueOfTheSoldier)
{
	Field field;
	Console console;
	game::BotManager bots(*field.world, scriptedSettings(console));
	world::ObjectTemplate* kit = field.templates.create("Kit", "test_rifle_kit");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	const int bot = field.world->addPlayer("Rifleman", 2, true);
	field.world->setKit(bot, "test_rifle_kit", "us_light_soldier");
	field.world->spawnSoldier(bot);
	field.move(bot, 0, 0); // facing +z
	settle(bots, 0.5f);
	CHECK(near(bots.seatValueFor(bot, 0, 0), 1.125f));
	const int enemy = field.soldier(1, false, 0, 20);
	settle(bots, 1.0f);
	CHECK(bots.knows(bot, enemy));
	CHECK(near(bots.seatValueFor(bot, 0, 0), 5 + 1.125f));
	game::GameWorld::PlayerInfo info;
	field.world->playerInfo(bot, info);
	field.world->setHitPoints(info.soldier, 50);
	CHECK(near(bots.seatValueFor(bot, 0, 0), 0.5f * (5 + 1.125f)));
}

// The level's AI/AI.ai pathfinding settings (aiPathfinding.createMap in
// AI/AIPathfinding.ai, then setActiveMap and map.*): the maps' climb
// limits; the infantry map's step is always 0.35 (0x1003f930). And the AI
// templates' InformationTypes (aiTemplate.addType, BF2142.exe 0x0088fbd0).
TEST(Bots_PathfindingMapsAndInformationTypes)
{
	Console console;
	game::BotSettings settings;
	game::registerBotConsoleMethods(console, settings);
	std::string out;
	// No scripts: 90 degrees (cos 0) and 0.35.
	CHECK(near(settings.climbLimits(1).maxSlope, 1.5707964f) && near(settings.climbLimits(1).stepHeight, 0.35f));
	for (const char* line : {"aiPathfinding.createMap Infantry", "aiPathfinding.createMap Vehicle",
			 "aiPathfinding.setActiveMap Infantry", "aiPathfinding.map.maxSlope 35",
			 "aiPathfinding.map.allowedThresholdHeight 1.0", "aiPathfinding.setActiveMap Vehicle",
			 "aiPathfinding.map.maxSlope 24", "aiPathfinding.map.allowedThresholdHeight 0.1",
			 "aiTemplate.create AS_APC", "aiTemplate.addType ITGround", "aiTemplate.addType ITMobile",
			 "aiTemplate.addType ITBiological", "aiTemplate.create Wall", "aiTemplate.addType ITObstacle"}) {
		console.execute(line, out);
	}
	CHECK(settings.pathfindingMaps.size() == 2);
	// The trace map (AI/AIPathfinding.ai's traceMap Infantry): the map the
	// drivers' room rays run on; -666 until set, and for a name unknown.
	CHECK(settings.traceMap == -666);
	console.execute("aiPathfinding.traceMap Infantry", out);
	CHECK(settings.traceMap == 0);
	console.execute("aiPathfinding.traceMap Nowhere", out);
	CHECK(settings.traceMap == -666);
	console.execute("aiPathfinding.traceMap Vehicle", out);
	CHECK(settings.traceMap == 1);
	const ai::ClimbLimits infantry = settings.climbLimits(0), vehicle = settings.climbLimits(1);
	CHECK(near(infantry.maxSlope, 35 * 3.14159265f / 180) && near(infantry.stepHeight, 0.35f));
	CHECK(near(vehicle.maxSlope, 24 * 3.14159265f / 180) && near(vehicle.stepHeight, 0.1f));
	CHECK(settings.typeFlags("as_apc") == (game::kITGround | game::kITMobile)); // ITBiological is none
	CHECK(settings.typeFlags("Wall") == game::kITObstacle && settings.typeFlags("nothing") == 0);
	CHECK(game::informationTypeFlag("ITHelicopter") == 4 && game::informationTypeFlag("ITSoldier") == 0x200);
}

// BBChange's factor on another vehicle's other seats (0x1006b910) and the
// seat value's transport distances (0x100d3730).
TEST(Bots_SeatFactorsAndTransport)
{
	using game::otherSeatFactor;
	CHECK(otherSeatFactor(false, true, game::kITGround) == 0.77f);
	CHECK(otherSeatFactor(false, true, game::kITAir | game::kITHelicopter) == 0.5f);
	CHECK(otherSeatFactor(false, true, game::kITGround | game::kITAir) == 0.77f); // ITGround first
	CHECK(otherSeatFactor(true, true, game::kITGround) == 1);                    // someone drives it
	CHECK(otherSeatFactor(false, false, game::kITGround) == 1);                  // no Mobile part
	CHECK(otherSeatFactor(false, true, game::kITGround | game::kITNaval) == 1);
	bool noMove = false;
	// Far: the bot 80 m from the area's spot, the vehicle 60 m from its own.
	CHECK(!game::transportClose(false, 80 * 80, 60 * 60, noMove) && !noMove);
	// The bot within 50 m of the spot: close (the move doesn't count).
	CHECK(game::transportClose(false, 40 * 40, 60 * 60, noMove) && noMove);
	// The bot 60 m away and the vehicle 65 m: farther than the bot, and the
	// bot under 70 m: close.
	CHECK(game::transportClose(false, 60 * 60, 65 * 65, noMove));
	CHECK(!game::transportClose(false, 60 * 60, 55 * 55, noMove)); // the vehicle nearer
	// In it: close within 5 m of its spot.
	noMove = false;
	CHECK(game::transportClose(true, 1e6f, 4 * 4, noMove) && !noMove);
	CHECK(!game::transportClose(true, 0, 6 * 6, noMove));
}

// The 7 s after a human player of the team gets out of a vehicle (BF2142.exe
// 0x00894860 stamps the unit's per-team time, vt+0x64 0x008a1b10; the seat
// value 0x100d3e70 reads it through vt+0x60): its root seat is worth
// nothing to the team's bots; another team's bots don't care.
TEST(Bots_HumanGettingOutKeepsBotsOffForSevenSeconds)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	io::FileManager files;
	files.setRootPath(gameDir);
	files.addSearchPath("mods/bf2142");
	Console console {&files};
	bindMethod(console, "fileManager.mountArchive", ConsoleAccess::Anyone,
		[&files](std::string archive, std::string mountPoint, bool) { files.mountArchive(archive, mountPoint); }, 2);
	std::string out;
	console.run("ServerArchives.con", {}, out);
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	physics::CollisionTemplateManager collisionTemplates;
	templates.registerType(1, "ControlPoint");
	templates.registerType(2, "SpawnPoint");
	templates.registerType(3, "Soldier");
	templates.registerType(7, "PlayerControlObject");
	templates.registerType(8, "EntryPoint");
	templates.registerType(9, "Engine");
	templates.registerType(10, "Spring");
	for (const char* name : {"us_light_soldier", "pac_light_soldier"}) {
		templates.create("Soldier", name)->settings()["armor.maxHitPoints"] = "100";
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
	// A car on as_fav's collision mesh, with an AI template that has a
	// Mobile part (its root seat: 20 x 1.5 x 0.5 x 0.3 = 4.5).
	collisionTemplates.create("as_fav", "Objects/Vehicles/as_fav/");
	world::ObjectTemplate* car = templates.create("PlayerControlObject", "car");
	car->settings()["hasMobilePhysics"] = "1";
	car->settings()["physicsType"] = "Mesh";
	car->settings()["collisionMesh"] = "as_fav";
	car->settings()["seatInformation"] = "car 0/0.5/0.4 0/0/0";
	car->settings()["mass"] = "1800";
	car->settings()["aiTemplate"] = "TestCar";
	car->children().push_back({"car_entry", {-1.5f, 0, 0}, {}});
	world::ObjectTemplate* engine = templates.create("Engine", "car_engine");
	engine->settings()["engineType"] = "194";
	world::ObjectTemplate* wheel = templates.create("Spring", "car_wheel");
	wheel->settings()["strength"] = "40";
	wheel->settings()["damping"] = "8";
	car->children().push_back({"car_engine", {0, -0.44f, 0}, {}});
	for (float x : {-0.95f, 0.95f}) {
		for (float z : {-1.4f, 1.6f}) {
			engine->children().push_back({"car_wheel", {x, -0.15f, z}, {}});
		}
	}
	templates.create("EntryPoint", "car_entry")->settings()["entryRadius"] = "3";
	game::BotSettings settings;
	game::registerBotConsoleMethods(console, settings);
	for (const char* line : {"aiTemplatePlugIn.create Mobile TestCar_Mobile", "aiTemplatePlugIn.maxSpeed 20",
			 "aiTemplate.create TestCar", "aiTemplate.addType ITGround", "aiTemplate.addPlugIn TestCar_Mobile"}) {
		console.execute(line, out);
	}
	game::GameWorld world(templates, objects);
	world.enablePhysics(files, collisionTemplates,
		{[](float, float) { return 0.0f; }, [](float, float, physics::Vec3& normal) {
			 normal = {0, 1, 0};
			 return 0.0f;
		 }});
	world.autoRespawn = false;
	world.startRound();
	const uint32_t vehicle = objects.create(car, {3, 1.2f, 0}, {30, 0, 0})->id();
	const int human = world.addPlayer("Human", 2, false);
	const int bot = world.addPlayer("Bot", 2, true);
	const int enemyBot = world.addPlayer("EnemyBot", 1, true);
	CHECK(world.spawnSoldier(human)); // the bots stay unspawned: they only weigh the seat
	game::GameWorld::PlayerInfo info;
	world.playerInfo(human, info);
	world.setSoldierPosition(info.soldier, {0, 0, 0});
	game::BotManager bots(world, settings);
	const auto run = [&](float seconds) {
		for (int tick = 0; tick < static_cast<int>(seconds * 30); ++tick) {
			bots.update(1 / 30.0f);
			world.tick(1 / 30.0f);
		}
	};
	const auto press = [&] {
		game::SoldierInput input;
		input.use = true;
		world.setInput(human, input);
		bots.update(1 / 30.0f);
		world.tick(1 / 30.0f);
		world.setInput(human, {});
	};
	run(3); // the car settles
	CHECK(near(bots.seatValueFor(bot, vehicle, 0), 4.5f, 0.05f));
	press();
	run(0.5f);
	world.playerInfo(human, info);
	CHECK(info.vehicle == vehicle);
	press(); // out
	run(0.5f);
	world.playerInfo(human, info);
	CHECK(info.vehicle == 0);
	CHECK(bots.seatValueFor(bot, vehicle, 0) == 0);
	// The other team's stamp isn't set (its bots would still refuse a car
	// with an enemy aboard, but it is empty).
	CHECK(near(bots.seatValueFor(enemyBot, vehicle, 0), 4.5f, 0.05f));
	run(6.0f);
	CHECK(bots.seatValueFor(bot, vehicle, 0) == 0); // 6.5 s after
	run(1.0f);
	CHECK(near(bots.seatValueFor(bot, vehicle, 0), 4.5f, 0.05f)); // 7.5 s after
}

// The grenade warning (AIDLL 0x1004eab0, 0x10092960) and BBAvoid's 1000
// (0x10064850): a teammate's thrown grenade within its explosion radius in
// front of a bot sends it away (15 m, 0x10065360) until 2.8 s after the
// thrower took the grenade in hand. A weapon that explodes on impact
// doesn't warn.
TEST(Bots_GrenadeWarning)
{
	for (bool onImpact : {false, true}) {
		Field field;
		world::ObjectTemplate* frag = field.templates.create("GenericFireArm", "test_frag");
		frag->settings()["itemIndex"] = "4";
		frag->settings()["aiTemplate"] = "test_frag";
		frag->settings()["projectileTemplate"] = "test_frag_shell";
		frag->settings()["velocity"] = "6";
		frag->settings()["ammo.magSize"] = "1";
		frag->settings()["ammo.nrOfMags"] = "3";
		world::ObjectTemplate* shell = field.templates.create("GenericProjectile", "test_frag_shell");
		shell->settings()["physicsType"] = "RotationalPoint";
		shell->settings()["collision.bouncing"] = "1";
		shell->settings()["timeToLive"] = "CRD_NONE/2.8/0/0";
		shell->settings()["detonation.explosionDamage"] = "1";
		shell->settings()["detonation.explosionRadius"] = "9";
		world::ObjectTemplate* kit = field.templates.create("Kit", "test_thrower_kit");
		kit->children().push_back({"eu_ar_rifle", {}, {}});
		kit->children().push_back({"test_frag", {}, {}});
		Console console;
		game::BotSettings settings = scriptedSettings(console);
		std::string out;
		for (const char* line : {"weaponTemplate.create test_frag", "weaponTemplate.isThrown 1",
				 "weaponTemplate.setExplosionRadius 9"}) {
			console.execute(line, out);
		}
		if (onImpact) {
			console.execute("weaponTemplate.explodesOnImpact 1", out);
		}
		CHECK(settings.weapon("test_frag").thrown && settings.weapon("test_frag").explodesOnImpact == onImpact);
		game::BotManager bots(*field.world, settings);
		const int bot = field.soldier(2, true, -90, 0);
		const int thrower = field.world->addPlayer("Thrower", 2, false);
		field.world->setKit(thrower, "test_thrower_kit", "us_light_soldier");
		field.world->spawnSoldier(thrower);
		settle(bots, 0.2f, field.world.get());
		game::GameWorld::PlayerInfo info;
		field.world->playerInfo(bot, info);
		const float yaw = info.yaw * 3.14159265f / 180;
		// Three metres in front of the bot, facing it.
		field.move(thrower, info.position.x + 3 * std::sin(yaw), info.position.z + 3 * std::cos(yaw));
		game::SoldierInput input;
		input.selectItem = 4;
		field.world->setInput(thrower, input);
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
		input = {};
		input.fire = true;
		field.world->setInput(thrower, input);
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
		field.world->setInput(thrower, {});
		bool avoided = false;
		int ticks = 0;
		for (; ticks < 30 * 2; ++ticks) {
			bots.update(1 / 30.0f);
			field.world->tick(1 / 30.0f);
			avoided = avoided || bots.behaviour(bot) == "Avoid";
		}
		CHECK(avoided != onImpact);
		settle(bots, 1.5f, field.world.get()); // past 2.8 s after taking it in hand
		CHECK(bots.behaviour(bot) != "Avoid");
		if (!onImpact) {
			game::GameWorld::PlayerInfo now;
			field.world->playerInfo(bot, now);
			std::printf("  the bot moved %.1f m\n",
				std::sqrt(physics::lengthSquared(now.position - info.position)));
		}
	}
}

// The horn's target (0x100fc660 -> 0x100a5c00): a teammate on foot ahead
// on the line of travel, within 15 m beyond both radii; not an enemy, not
// one behind, not one off to the side.
TEST(Bots_HornTarget)
{
	std::vector<game::GameWorld::PlayerInfo> players(4);
	for (int i = 0; i < 4; ++i) {
		players[static_cast<size_t>(i)].id = i;
		players[static_cast<size_t>(i)].alive = true;
		players[static_cast<size_t>(i)].team = 2;
	}
	players[0].position = {0, 0, 0}; // the driver (in the car)
	players[0].vehicle = 99;
	players[1].position = {0, -1.3f, 12}; // ahead, its chest at the centre's height
	players[2].position = {6, -1.3f, 8};  // off to the side
	players[3].position = {0, -1.3f, -8}; // behind
	const physics::Vec3 centre {0, 0, 0}, way {0, 0, 1};
	CHECK(game::hornTarget(centre, way, 2.5f, 2, 0, players) == 1);
	players[1].position.z = 19; // 19 - 3 = 16 m beyond the radii
	CHECK(game::hornTarget(centre, way, 2.5f, 2, 0, players) == -1);
	players[1].position.z = 12;
	players[1].team = 1; // an enemy
	CHECK(game::hornTarget(centre, way, 2.5f, 2, 0, players) == -1);
	players[1].team = 2;
	CHECK(game::hornTarget(centre, {0, 0, -1}, 2.5f, 2, 0, players) == 3); // backing: the one behind
}

// The soldier's AI radius (BF2142.exe 0x006f6b90 through the AI adaptor's
// vt+0xdc): the built-in Soldier_CollisionMesh's box (0x006e4880: x and z
// +-0.4, y -1..0.8), its farthest corner from the origin (0x006aeda0).
TEST(Bots_SoldierAiRadius)
{
	CHECK(near(game::soldierAiRadius(), std::sqrt(1.32f)));
	CHECK(near(game::soldierAiRadius(), 1.1489f, 1e-3f));
}

// KitType (0x0088f6b0), the AI radio messages' types (BF2142.exe's table
// in 0x0088f000) and their times to live (aiComm.addAIRadioMessage), and a
// seat's select key (aiTemplatePlugIn.setSelectKey).
TEST(Bots_KitTypesRadioAndSelectKeys)
{
	CHECK(game::kitTypeIndex("Recon") == 0 && game::kitTypeIndex("KTAssault") == 1 && game::kitTypeIndex("Support") == 2);
	CHECK(game::kitTypeIndex("AT") == 3 && game::kitTypeIndex("Engineer") == 4 && game::kitTypeIndex("5") == 5);
	CHECK(game::kitTypeIndex("Sniper") == 7 && game::kitTypeIndex("Anti-Vehicle") == -1);
	CHECK(game::radioMessageType("bail_out") == 0 && game::radioMessageType("medic") == 3);
	CHECK(game::radioMessageType("need_repair") == 4 && game::radioMessageType("need_ammo") == 10);
	CHECK(game::radioMessageType("req_new_order") == 14 && game::radioMessageType("move") == 17);
	CHECK(game::radioMessageType("COMMSL_COMRADIO_divide") == 21 && game::radioMessageType("hello") == -1);
	Console console;
	game::BotSettings settings;
	game::registerBotConsoleMethods(console, settings);
	CHECK(near(settings.radioLifeOf(3), 20) && near(settings.radioLifeOf(14), 1));
	std::string out;
	for (const char* line : {"aiComm.addAIRadioMessage \"medic\" 10 20 7", "aiTemplatePlugIn.create Unit Gunner",
			 "aiTemplatePlugIn.setSelectKey PIPositionSelect2"}) {
		console.execute(line, out);
	}
	CHECK(near(settings.radioLifeOf(3), 7));
	CHECK(settings.aiPlugins["gunner"].selectKey == 2);
}

// The explosive's lob (0x100fa440): the higher arc; a round thrown along it
// comes down on the target point.
TEST(Bots_LobDirection)
{
	const float g = -14.73f, v = 20;
	for (const physics::Vec3& d : {physics::Vec3 {15, 0, 5}, physics::Vec3 {-8, 3, 12}, physics::Vec3 {20, -4, 0}}) {
		physics::Vec3 dir;
		CHECK(game::lobDirection(d, v, g, dir));
		CHECK(near(physics::lengthSquared(dir), 1, 1e-4f));
		const float across = std::sqrt(d.x * d.x + d.z * d.z);
		const float horizontal = std::sqrt(dir.x * dir.x + dir.z * dir.z);
		CHECK(dir.y > horizontal * (across > 0 ? std::fabs(d.y) / across : 0)); // above the line of sight
		const float t = across / (v * horizontal);
		CHECK(near(v * dir.y * t + 0.5f * g * t * t, d.y, 0.02f));
		CHECK(near(dir.x / horizontal, d.x / across, 1e-4f) && near(dir.z / horizontal, d.z / across, 1e-4f));
		CHECK(std::atan2(dir.y, horizontal) > 3.14159265f / 4); // the high arc
	}
	physics::Vec3 dir;
	CHECK(!game::lobDirection({40, 0, 0}, v, g, dir)); // beyond v^2 / g = 27 m
}

// The explosive bonus of the weapon choice (0x10074ef0).
TEST(Bots_ExplosivePick)
{
	game::ExplosivePick base;
	base.explosionRadius = 9;
	base.thrown = true;
	base.maxRange = 30;
	base.distance = 20;
	base.now = 100;
	base.seen = true;
	base.secondHand = true;
	base.seenAt = 99;
	CHECK(game::explosivePick(base));
	game::ExplosivePick p = base;
	p.secondHand = false; // seen by the bot itself
	CHECK(!game::explosivePick(p));
	p.heightAbove = 31; // high, but thrown
	CHECK(!game::explosivePick(p));
	p.thrown = false; // a launcher: over 30 m higher counts (the range grows by 1.25 dh)
	CHECK(game::explosivePick(p));
	p = base;
	p.distance = 9; // within 10 m when not more than 3 m higher
	CHECK(!game::explosivePick(p));
	p.heightAbove = 3.5f; // 5 m then
	CHECK(game::explosivePick(p));
	p = base;
	p.lobbing = true;
	p.distance = 9.5f; // the lob widens it by 1 m
	CHECK(game::explosivePick(p));
	p = base;
	p.distance = 31;
	CHECK(!game::explosivePick(p));
	p = base;
	p.seenAt = 89; // seen more than 10 s ago
	CHECK(!game::explosivePick(p));
	p = base;
	p.conditionFailedAt = 95; // the plan's condition failed within 10 s
	CHECK(!game::explosivePick(p));
	p = base;
	p.explosiveShots[0] = 92; // its last explosive round within 10 s
	CHECK(!game::explosivePick(p));
	p.thrown = false;
	p.fireMode2 = true; // automatic: the third last counts
	CHECK(game::explosivePick(p));
	p = base;
	p.targetSoldier = false;
	CHECK(!game::explosivePick(p));
	// In a vehicle: minRange up, seen within 5 s, the vehicle's stamp.
	p = base;
	p.soldierBot = false;
	p.secondHand = false;
	p.minRange = 25;
	CHECK(!game::explosivePick(p));
	p.minRange = 2;
	p.distance = 3;
	CHECK(game::explosivePick(p));
	p.seenAt = 94;
	CHECK(!game::explosivePick(p));
	p.seenAt = 99;
	p.vehicleFailedAt = 96;
	CHECK(!game::explosivePick(p));
}

// A bot's fire plan tells its squad of the target (0x100795a0 ->
// 0x10089b70 -> 0x100c1ce0); a squadmate that can't see the target knows
// it then, from others (flag 8). Its grenade would be lobbed at it (the
// weapon choice's bonus 0x10074ef0, the high arc 0x100fa440, the start
// condition 0x100d8910), but here the fire plan keeps to the order.
TEST(Bots_SquadTargetAndGrenadeLob)
{
	Field field;
	world::ObjectTemplate* frag = field.templates.create("GenericFireArm", "test_frag");
	frag->settings()["itemIndex"] = "4";
	frag->settings()["aiTemplate"] = "test_frag";
	frag->settings()["projectileTemplate"] = "test_frag_shell";
	frag->settings()["velocity"] = "20";
	frag->settings()["ammo.magSize"] = "1";
	frag->settings()["ammo.nrOfMags"] = "3";
	world::ObjectTemplate* shell = field.templates.create("GenericProjectile", "test_frag_shell");
	shell->settings()["physicsType"] = "RotationalPoint";
	shell->settings()["timeToLive"] = "CRD_NONE/3/0/0";
	shell->settings()["collision.bouncing"] = "1";
	shell->settings()["detonation.explosionDamage"] = "1";
	shell->settings()["detonation.explosionRadius"] = "9";
	world::ObjectTemplate* kit = field.templates.create("Kit", "test_grenadier_kit");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"test_frag", {}, {}});
	Console console;
	game::BotSettings settings = scriptedSettings(console);
	// Seed 2 of the AI's twister: a stream whose first weapon choice (before
	// the fire plan keeps to the order) doesn't draw the grenade.
	settings.random = ai::Random::seeded(2);
	std::string out;
	for (const char* line : {"aiSettings.setViewDistance 15", "weaponTemplate.create test_frag", "weaponTemplate.isThrown 1",
			 "weaponTemplate.setExplosionRadius 9", "weaponTemplate.maxRange 40", "weaponTemplate.setStrength Infantry 1",
			 "weaponTemplate.create eu_ar_rifle", "weaponTemplate.maxRange 100", "weaponTemplate.setStrength Infantry 1"}) {
		console.execute(line, out);
	}
	game::BotManager bots(*field.world, settings);
	const int spotter = field.world->addPlayer("Spotter", 2, true);
	const int grenadier = field.world->addPlayer("Grenadier", 2, true);
	field.world->setKit(grenadier, "test_grenadier_kit", "us_light_soldier");
	for (int id : {grenadier, spotter}) { // the grenadier leads: it heads for the order, not a slot
		field.world->joinSquad(id, 1);
		field.world->spawnSoldier(id);
	}
	const int enemy = field.soldier(1, false, 0, 50);
	game::GameWorld::PlayerInfo target;
	field.world->playerInfo(enemy, target);
	field.world->setHitPoints(target.soldier, 1e6f); // the spotter's rounds don't end the fight
	field.move(spotter, 0, 42);   // 8 m from the enemy: within the 9.6 m it sees
	field.move(grenadier, 0, 30); // 20 m: out of its sight
	bool knew = false, picked = false, threw = false;
	for (int tick = 0; tick < 30 * 12 && !threw; ++tick) {
		field.move(enemy, 0, 50);
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
		knew = knew || bots.knows(grenadier, enemy);
		picked = picked || bots.explosive(grenadier);
		for (const game::Projectile& p : field.world->projectiles()) {
			threw = threw || (p.player == grenadier && p.settings && p.settings->bounces);
		}
	}
	// The grenadier's order (EU's attack on cp_pac at 100/0) lies over 30 m
	// away, the enemy on the other side: its fire plan keeps to the order
	// (+0x248, 0x100795a0), which withholds the explosive bonus from the
	// next weapon choice on (the first, before the plan, may give it), so
	// it fights with the rifle on its way and throws nothing.
	CHECK(knew);
	CHECK(bots.keepsToOrder(grenadier));
	CHECK(!threw);
	(void)picked;
}

// MedicAssist and the radio (0x10070200): a human squadmate's "medic"
// (type 3) heard and the best a human within 50 m: urgency 100 (the squad
// factor 1 for the bot's own task). A squadmate with a Medic kit (KitType 5)
// is left to itself (0x100c28e0).
TEST(Bots_MedicRadioAndKitTypes)
{
	for (bool medicKit : {false, true}) {
		Field field;
		world::ObjectTemplate* hub = field.templates.create("GenericFireArm", "test_hub_medic");
		hub->settings()["itemIndex"] = "4";
		hub->settings()["ammo.replenishingType"] = "RTHeal";
		hub->settings()["projectileTemplate"] = "test_hub_object";
		field.templates.create("SimpleObject", "test_hub_object");
		world::ObjectTemplate* kit = field.templates.create("Kit", "test_medic_kit");
		kit->children().push_back({"eu_ar_rifle", {}, {}});
		kit->children().push_back({"test_hub_medic", {}, {}});
		world::ObjectTemplate* patientKit = field.templates.create("Kit", "test_patient_kit");
		patientKit->settings()["kitType"] = medicKit ? "Medic" : "Assault";
		patientKit->children().push_back({"eu_ar_rifle", {}, {}});
		Console console;
		game::BotSettings settings = assistSettings(console);
		std::string out;
		console.execute("weaponTemplate.create test_hub_medic", out);
		console.execute("weaponTemplate.weaponType Healing", out);
		console.execute("weaponTemplate.maxRange 70", out);
		game::BotManager bots(*field.world, settings);
		const int medic = field.world->addPlayer("Medic", 2, true);
		field.world->setKit(medic, "test_medic_kit", "us_light_soldier");
		const int patient = field.world->addPlayer("Patient", 2, false);
		field.world->setKit(patient, "test_patient_kit", "us_light_soldier");
		for (int id : {medic, patient}) {
			field.world->joinSquad(id, 1);
			field.world->spawnSoldier(id);
		}
		field.move(medic, -90, 0);
		field.move(patient, -90, 30);
		game::GameWorld::PlayerInfo info;
		field.world->playerInfo(patient, info);
		field.world->setHitPoints(info.soldier, 90);
		settle(bots, 1.0f);
		const float before = bots.lastUrgency(medic, "MedicAssist");
		bots.radio(patient, "medic");
		settle(bots, 1.0f);
		const float after = bots.lastUrgency(medic, "MedicAssist");
		if (medicKit) {
			CHECK(before == 0 && after == 0);
		} else {
			CHECK(before > 0 && before < 100);
			CHECK(near(after, 100, 1e-3f)); // the bot's own task by then: factor 1
		}
	}
}

// Changing seats inside a vehicle (BBChange 0x1006c520 in a vehicle, the
// plan 0x1006dac0): the driver alone weighs its seat x2 (9), the gunner's
// seat as another's x0.77 (an ITGround root with Mobile, the bot driving:
// 0x1006b910): 2 x 8 x 0.77 = 12.3, and presses that seat's select key
// (setSelectKey PIPositionSelect2).
TEST(Bots_ChangesSeatInsideAVehicle)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	io::FileManager files;
	files.setRootPath(gameDir);
	files.addSearchPath("mods/bf2142");
	Console console {&files};
	bindMethod(console, "fileManager.mountArchive", ConsoleAccess::Anyone,
		[&files](std::string archive, std::string mountPoint, bool) { files.mountArchive(archive, mountPoint); }, 2);
	std::string out;
	console.run("ServerArchives.con", {}, out);
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	physics::CollisionTemplateManager collisionTemplates;
	templates.registerType(1, "ControlPoint");
	templates.registerType(2, "SpawnPoint");
	templates.registerType(3, "Soldier");
	templates.registerType(7, "PlayerControlObject");
	templates.registerType(8, "EntryPoint");
	templates.registerType(9, "Engine");
	templates.registerType(10, "Spring");
	templates.registerType(11, "RotationalBundle");
	templates.registerType(12, "GenericFireArm");
	templates.create("Soldier", "us_light_soldier")->settings()["armor.maxHitPoints"] = "100";
	world::ObjectTemplate* point = templates.create("ControlPoint", "cp_eu");
	point->settings()["controlPointId"] = "2";
	point->settings()["team"] = "2";
	point->settings()["unableToChangeTeam"] = "1";
	objects.create(point, {-100, 0, 0});
	objects.create(templates.create("SpawnPoint", "sp"), {0, 0, 0})->setControlPointId(2);
	collisionTemplates.create("as_fav", "Objects/Vehicles/as_fav/");
	world::ObjectTemplate* car = templates.create("PlayerControlObject", "car");
	car->settings()["hasMobilePhysics"] = "1";
	car->settings()["physicsType"] = "Mesh";
	car->settings()["collisionMesh"] = "as_fav";
	car->settings()["seatInformation"] = "car 0/0.5/0.4 0/0/0";
	car->settings()["mass"] = "1800";
	car->settings()["aiTemplate"] = "TestCar";
	car->children().push_back({"car_entry", {-1.5f, 0, 0}, {}});
	car->children().push_back({"car_second", {0, 0, -0.5f}, {}});
	world::ObjectTemplate* second = templates.create("PlayerControlObject", "car_second");
	second->settings()["seatInformation"] = "car_second 0/0.5/-0.5 0/0/0";
	second->settings()["aiTemplate"] = "TestGunner";
	second->children().push_back({"car_base", {0, 0.8f, 0}, {}});
	world::ObjectTemplate* base = templates.create("RotationalBundle", "car_base");
	base->settings()["inputToYaw"] = "PIMouseLookX";
	base->children().push_back({"car_firearm", {0, 0.1f, 0}, {}});
	templates.create("GenericFireArm", "car_firearm")->settings()["projectileTemplate"] = "bullet";
	world::ObjectTemplate* engine = templates.create("Engine", "car_engine");
	engine->settings()["engineType"] = "194";
	world::ObjectTemplate* wheel = templates.create("Spring", "car_wheel");
	wheel->settings()["strength"] = "40";
	wheel->settings()["damping"] = "8";
	car->children().push_back({"car_engine", {0, -0.44f, 0}, {}});
	for (float x : {-0.95f, 0.95f}) {
		for (float z : {-1.4f, 1.6f}) {
			engine->children().push_back({"car_wheel", {x, -0.15f, z}, {}});
		}
	}
	templates.create("EntryPoint", "car_entry")->settings()["entryRadius"] = "3";
	game::BotSettings settings;
	game::registerBotConsoleMethods(console, settings);
	for (const char* line : {"aiTemplatePlugIn.create Mobile TestCar_Mobile", "aiTemplatePlugIn.maxSpeed 20",
			 "aiTemplate.create TestCar", "aiTemplate.addType ITGround", "aiTemplate.addPlugIn TestCar_Mobile",
			 "aiTemplatePlugIn.create Unit TestGunner_Unit", "aiTemplatePlugIn.equipmentTypeName Fixed",
			 "aiTemplatePlugIn.setSelectKey PIPositionSelect2", "aiTemplatePlugIn.create Armament TestGunner_Arms",
			 "aiTemplate.create TestGunner", "aiTemplate.addPlugIn TestGunner_Unit", "aiTemplate.addPlugIn TestGunner_Arms", "weaponTemplate.create car_firearm",
			 "weaponTemplate.setStrength Infantry 2", "weaponTemplate.setStrength LightArmour 2",
			 "weaponTemplate.setStrength HeavyArmour 2", "weaponTemplate.setStrength Helicopter 2",
			 "aiSettings.createBehaviourModifiers UnitWeights", "aiSettings.setBehaviourModifier Idle 1.0",
			 "aiSettings.createBehaviourModifiers StandardWeights", "aiSettings.setBehaviourModifier Idle 0.1",
			 "aiSettings.setBehaviourModifier Change 1.9", "aiSettings.createUCConstant UCUnion 1.0",
			 "aiSettings.setVehicleBehaviour Car Change BBChange BBPChange 3 UCUnion UnitWeights",
			 "aiSettings.setVehicleBehaviour Car Idle BBIdle BBPIdle2d 5 UCUnion UnitWeights",
			 "aiSettings.setVehicleDefaultBehaviour Car Idle",
			 "aiSettings.setVehicleBehaviour Fixed Idle BBIdle BBPIdle2d 5 UCUnion UnitWeights",
			 "aiSettings.setVehicleDefaultBehaviour Fixed Idle"}) {
		console.execute(line, out);
	}
	CHECK(near(settings.weapon("car_firearm").strength[0], 2));
	game::GameWorld world(templates, objects);
	world.enablePhysics(files, collisionTemplates,
		{[](float, float) { return 0.0f; }, [](float, float, physics::Vec3& normal) {
			 normal = {0, 1, 0};
			 return 0.0f;
		 }});
	world.autoRespawn = false;
	world.startRound();
	const uint32_t vehicle = objects.create(car, {3, 1.2f, 0}, {30, 0, 0})->id();
	const int bot = world.addPlayer("Bot", 2, true);
	CHECK(world.spawnSoldier(bot));
	game::GameWorld::PlayerInfo info;
	world.playerInfo(bot, info);
	world.setSoldierPosition(info.soldier, {0, 0, 0});
	for (int tick = 0; tick < 90; ++tick) {
		world.tick(1 / 30.0f); // the car settles
	}
	game::SoldierInput input;
	input.use = true;
	world.setInput(bot, input);
	world.tick(1 / 30.0f);
	world.setInput(bot, {});
	world.playerInfo(bot, info);
	CHECK(info.vehicle == vehicle && info.seat == 0);
	CHECK(world.vehicleSeats(vehicle).size() == 2);
	game::BotManager bots(world, settings);
	bool changing = false;
	for (int tick = 0; tick < 30 * 5 && info.seat != 1; ++tick) {
		bots.update(1 / 30.0f);
		world.tick(1 / 30.0f);
		changing = changing || bots.behaviour(bot) == "Change";
		world.playerInfo(bot, info);
	}
	CHECK(changing);
	CHECK(info.vehicle == vehicle && info.seat == 1);
	CHECK(near(bots.seatValueFor(bot, vehicle, 0), 4.5f, 0.05f)); // the driver's seat: its move only
	// Gunning now: its own seat 2 x 16 x 0.77 (the driver's seat empty)
	// against the driver's seat's 4.5: it stays.
	for (int tick = 0; tick < 30 * 3; ++tick) {
		bots.update(1 / 30.0f);
		world.tick(1 / 30.0f);
	}
	world.playerInfo(bot, info);
	CHECK(info.seat == 1);
}

// The weapon choice (0x10074ef0): the strength against the target's type,
// the range and ammo weights, the guidance kind and the bot's +0x248 and
// area guard holding the explosive bonus back, close combat taken at once,
// EMP weapons by the target's EMP level, C4 not twice.
TEST(Bots_WeaponChoice)
{
	game::WeaponChoice c;
	c.distance = 50;
	c.pick.now = 100;
	c.pick.seen = true;
	c.pick.secondHand = true;
	c.pick.seenAt = 99;
	game::WeaponOption rifle;
	rifle.strength = 1;
	rifle.minRange = 0;
	rifle.maxRange = 100;
	rifle.rounds = 300;
	rifle.inMag = 30;
	game::WeaponOption pistol = rifle;
	pistol.strength = 0.8f;
	pistol.maxRange = 30; // 20 m short: x (1 - 0.9) = 0.08
	bool explosive = true;
	CHECK(game::chooseWeapon(c, {pistol, rifle}, explosive) == 1 && !explosive);
	// The rifle 10 m beyond its maxRange: x0.1 < the pistol's 0.8 in range.
	c.distance = 25;
	rifle.maxRange = 15;
	CHECK(game::chooseWeapon(c, {pistol, rifle}, explosive) == 0);
	// 1 m beyond: x (1 - 0.9 x 0.2) = 0.82 > 0.8.
	c.distance = 16;
	CHECK(game::chooseWeapon(c, {pistol, rifle}, explosive) == 1);
	// Below minRange: x0.1 (just under) to x0.01.
	game::WeaponOption mortar = rifle;
	mortar.strength = 5;
	mortar.minRange = 30;
	mortar.maxRange = 100;
	CHECK(game::chooseWeapon(c, {pistol, mortar}, explosive) == 0); // 5 x 0.01 = 0.05
	c.distance = 29.9f;
	CHECK(game::chooseWeapon(c, {pistol, mortar}, explosive) == 0); // 5 x 0.0982 = 0.49
	mortar.strength = 9;
	CHECK(game::chooseWeapon(c, {pistol, mortar}, explosive) == 1); // 0.88
	// An empty magazine x0.33; one that reloads by itself in over 1.9 s: 0.1 (then x0.33).
	c.distance = 10;
	rifle.maxRange = 100;
	game::WeaponOption empty = rifle;
	empty.strength = 2.5f;
	empty.inMag = 0;
	CHECK(game::chooseWeapon(c, {pistol, empty}, explosive) == 1); // 0.825 > 0.8
	empty.autoReload = true;
	empty.reloadTime = 3;
	CHECK(game::chooseWeapon(c, {pistol, empty}, explosive) == 0); // 0.033
	empty.rounds = 0; // nothing left at all: dropped
	CHECK(game::chooseWeapon(c, {empty}, explosive) == -1);
	empty.rounds = -1; // no magazines: counts 0x10000
	CHECK(game::chooseWeapon(c, {empty}, explosive) == 0);
	// The explosive bonus x100 (and +0x249): unguided only, not with +0x248
	// or the area guard.
	game::WeaponOption launcher = rifle;
	launcher.strength = 0.1f;
	launcher.explosionRadius = 6;
	launcher.maxRange = 60;
	c.distance = 20;
	CHECK(game::chooseWeapon(c, {pistol, launcher}, explosive) == 1 && explosive);
	launcher.guidance = 3; // wire guided
	CHECK(game::chooseWeapon(c, {pistol, launcher}, explosive) == 0 && !explosive);
	launcher.locked = true; // with a target: x10 = 1 > 0.8
	CHECK(game::chooseWeapon(c, {pistol, launcher}, explosive) == 1 && !explosive);
	launcher.guidance = 0;
	launcher.locked = false;
	c.orderMove = true;
	CHECK(game::chooseWeapon(c, {pistol, launcher}, explosive) == 0 && !explosive);
	c.orderMove = false;
	c.targetInArea = true;
	CHECK(game::chooseWeapon(c, {pistol, launcher}, explosive) == 0 && !explosive);
	c.targetInArea = false;
	// From a vehicle the guards don't count.
	c.soldierBot = false;
	c.areaHold = true;
	CHECK(game::chooseWeapon(c, {pistol, launcher}, explosive) == 1 && explosive);
	c.soldierBot = true;
	c.areaHold = false;
	// Close combat: soldier to soldier within 3 m, taken at once when the
	// mesh ray reaches the target, else dropped beyond 3 m.
	game::WeaponOption knife;
	knife.type = game::WeaponAi::CloseCombat;
	knife.strength = 0.5f;
	knife.maxRange = 2;
	knife.meleeRay = true;
	c.distance = 2.5f;
	CHECK(game::chooseWeapon(c, {pistol, knife}, explosive) == 1);
	knife.meleeRay = false; // then weighed: 0.5 x 0.82 < 0.8
	CHECK(game::chooseWeapon(c, {pistol, knife}, explosive) == 0);
	knife.meleeRay = true;
	knife.meleeReachable = false; // the target off the mesh or in a vehicle's room
	CHECK(game::chooseWeapon(c, {pistol, knife}, explosive) == 0);
	knife.meleeReachable = true;
	c.distance = 5;
	CHECK(game::chooseWeapon(c, {knife}, explosive) == -1);
	// Going in: a human running at the bot with an empty magazine, the
	// bot's own empty, within 20 m.
	c.targetMotion = 3;
	c.targetInHandEmpty = true;
	c.inHandEmpty = true;
	c.targetTargetsMe = true;
	CHECK(game::chooseWeapon(c, {pistol, knife}, explosive) == 1);
	c.targetHuman = false; // never against a bot
	CHECK(game::chooseWeapon(c, {pistol, knife}, explosive) == 0);
	c.targetHuman = true;
	c.targetMotion = 0;
	CHECK(game::chooseWeapon(c, {pistol, knife}, explosive) == 0);
	// The human attending (0x10074ef0's local_9): armed, and the bot's
	// newest sensing record of him under 9995 s old (-1000 with none).
	CHECK(game::humanAttends(true, 60, 50));
	CHECK(game::humanAttends(true, 60, -1e9f)); // no record: -1000
	CHECK(!game::humanAttends(true, 9000, -1e9f));
	CHECK(!game::humanAttends(false, 60, 50)); // nothing in hand
	// EMP: x (3 - level).
	game::WeaponOption emp = rifle;
	emp.emp = true;
	emp.strength = 0.4f;
	c.distance = 10;
	CHECK(game::chooseWeapon(c, {pistol, emp}, explosive) == 1); // 1.2
	c.targetEmpLevel = 1;
	CHECK(game::chooseWeapon(c, {pistol, emp}, explosive) == 0); // 0.8: not above
	// C4: not with the bot's own charge out.
	game::WeaponOption c4 = rifle;
	c4.type = game::WeaponAi::C4;
	c4.strength = 5;
	CHECK(game::chooseWeapon(c, {pistol, c4}, explosive) == 1);
	c.c4Placed = true;
	CHECK(game::chooseWeapon(c, {pistol, c4}, explosive) == 0);
	// A weapon that can't fire through transparent wants a clear sighting.
	rifle.firesThroughTransparent = false;
	c.clearSighting = false;
	CHECK(game::chooseWeapon(c, {pistol, rifle}, explosive) == 0);
}

// The guidance kind (BF2142.exe 0x00892be0 -> 0x008923a0): the target
// component's targetSystem, TSParabellic and none 0; the shipped AV is
// wire guided, the AA heat seeking.
TEST(Bots_GuidanceKind)
{
	world::ObjectTemplateManager templates;
	world::ObjectTemplate* rocket = templates.create("GenericFireArm", "test_rocket");
	CHECK(game::guidanceKind(rocket) == 0);
	CHECK(game::guidanceKind(nullptr) == 0);
	const std::pair<const char*, int> kinds[] = {{"TSNone", 0}, {"TSHeatSeeking", 1}, {"TSLaserGuided", 2},
		{"TSWireGuided", 3}, {"TSTVGuided", 4}, {"TSParabellic", 0}};
	for (const auto& [name, kind] : kinds) {
		rocket->settings()["target.targetSystem"] = name;
		CHECK(game::guidanceKind(rocket) == kind);
	}
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	io::FileManager files;
	files.setRootPath(gameDir);
	files.addSearchPath("mods/bf2142");
	files.setMountingAllowed(true);
	CHECK(files.mountArchive("Objects/Weapons_server.zip", "Objects\\Weapons"));
	Console console {&files};
	world::ObjectTemplateManager shipped;
	world::ObjectManager objects;
	world::registerWorldConsoleMethods(console, shipped, objects);
	world::registerUntypedTemplateProperties(console, shipped, {"target.targetSystem"});
	std::string out;
	for (const char* file : {"Objects/Weapons/Handheld/EU_AV/eu_av.con", "Objects/Weapons/Handheld/EU_AV/eu_av.tweak",
			 "Objects/Weapons/Handheld/EU_AA/eu_aa.con", "Objects/Weapons/Handheld/EU_AA/eu_aa.tweak"}) {
		CHECK(console.run(file, {}, out));
	}
	CHECK(game::guidanceKind(shipped.find("eu_av")) == 3);
	CHECK(game::guidanceKind(shipped.find("eu_aa")) == 1);
}

// The explosive bonus's area guard (0x10034a10, 0x10074ef0): the area
// not held with the most radius / d^2; the bot within 40 m of it pushing
// its controls, or the target inside its radius.
TEST(Bots_StrategicAreaGuard)
{
	game::GuardArea mine, near, far;
	mine.held = true;
	mine.centre = {0, 0, 0};
	mine.radius = 50;
	near.held = false;
	near.centre = {30, 0, 0};
	near.spotX = 30;
	near.radius = 20;
	far.held = false;
	far.centre = {300, 0, 0};
	far.spotX = 300;
	far.radius = 100;
	bool hold = false, inside = false;
	game::strategicAreaGuard({mine, near, far}, {0, 0, 0}, true, {35, 0, 5}, hold, inside);
	CHECK(hold && inside); // 30 m from the near one's centre, moving; the target 7 m from its spot
	game::strategicAreaGuard({mine, near, far}, {0, 0, 0}, false, {35, 0, 5}, hold, inside);
	CHECK(!hold && inside); // standing still
	game::strategicAreaGuard({mine, near, far}, {0, 0, 0}, true, {60, 0, 0}, hold, inside);
	CHECK(hold && !inside);
	// Far from both: the near one still scores more (20/900 > 100/90000),
	// but the bot is over 40 m from it.
	game::strategicAreaGuard({mine, near, far}, {-50, 0, 0}, true, {300, 0, 0}, hold, inside);
	CHECK(!hold && !inside);
	// The far one wins next to it: the target inside its 100 m.
	game::strategicAreaGuard({mine, near, far}, {290, 0, 0}, true, {320, 0, 0}, hold, inside);
	CHECK(hold && inside);
	// Held areas don't count.
	game::strategicAreaGuard({mine}, {0, 0, 0}, true, {0, 0, 0}, hold, inside);
	CHECK(!hold && !inside);
}

// A launcher's lob whose condition holds (0x100d8910 with +0x208 set and
// the weapon not thrown) sets +0x209 (vt+0x20c(1)): the bot's moves stop
// (0x100e6060) while the fire plan runs.
TEST(Bots_LobHoldsTheMove)
{
	Field field;
	world::ObjectTemplate* launcher = field.templates.create("GenericFireArm", "test_launcher");
	launcher->settings()["itemIndex"] = "4";
	launcher->settings()["aiTemplate"] = "test_launcher";
	launcher->settings()["projectileTemplate"] = "test_launcher_shell";
	launcher->settings()["velocity"] = "40";
	launcher->settings()["ammo.magSize"] = "1";
	launcher->settings()["ammo.nrOfMags"] = "5";
	world::ObjectTemplate* shell = field.templates.create("GenericProjectile", "test_launcher_shell");
	shell->settings()["detonation.explosionDamage"] = "1";
	shell->settings()["detonation.explosionRadius"] = "6";
	world::ObjectTemplate* kit = field.templates.create("Kit", "test_launcher_kit");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"test_launcher", {}, {}});
	Console console;
	game::BotSettings settings = scriptedSettings(console);
	std::string out;
	for (const char* line : {"aiSettings.setViewDistance 15", "weaponTemplate.create test_launcher",
			 "weaponTemplate.setExplosionRadius 6", "weaponTemplate.maxRange 60", "weaponTemplate.setStrength Infantry 1",
			 "weaponTemplate.create eu_ar_rifle", "weaponTemplate.maxRange 100", "weaponTemplate.setStrength Infantry 1"}) {
		console.execute(line, out);
	}
	game::BotManager bots(*field.world, settings);
	const int spotter = field.world->addPlayer("Spotter", 2, true);
	const int gunner = field.world->addPlayer("Gunner", 2, true);
	field.world->setKit(gunner, "test_launcher_kit", "us_light_soldier");
	for (int id : {spotter, gunner}) {
		field.world->joinSquad(id, 1);
		field.world->spawnSoldier(id);
	}
	const int enemy = field.soldier(1, false, 0, 50);
	const auto place = [&](int player, float x, float y, float z) {
		game::GameWorld::PlayerInfo info;
		field.world->playerInfo(player, info);
		field.world->setSoldierPosition(info.soldier, {x, y, z});
	};
	place(gunner, 0, 0, 25);
	bool held = false;
	physics::Vec3 heldAt;
	float drift = 0;
	int heldTicks = 0;
	for (int tick = 0; tick < 30 * 15 && heldTicks < 45; ++tick) {
		place(enemy, 0, 12, 50);  // 12 m up: a launcher lobs
		place(spotter, 0, 12, 42); // it sees the enemy and tells the squad
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
		game::GameWorld::PlayerInfo info;
		field.world->playerInfo(gunner, info);
		if (bots.holdingForLob(gunner)) {
			if (!held) {
				heldAt = info.position;
			}
			held = true;
			++heldTicks;
			const float dx = info.position.x - heldAt.x, dz = info.position.z - heldAt.z;
			drift = std::max(drift, std::sqrt(dx * dx + dz * dz));
		}
	}
	CHECK(held);
	CHECK(heldTicks > 0 && drift < 0.3f);
}

// The follower's jump (0x10092bc0, 0x10095720): a soldier pushing its
// controls without moving for half a second asks to jump (PIAction, which
// BotManager::steer holds 0.4 s), not again within 2 s (the follower held
// at its start fails on its blocked look-ahead after 2 s).
TEST(Bots_FollowerJump)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	CerbereLanding round(gameDir, false);
	CHECK(round.loaded && round.mesh.has_value());
	if (!round.loaded || !round.mesh) {
		return;
	}
	const ai::NavMesh& mesh = *round.mesh;
	const physics::Vec3 start = round.position(round.players[0]);
	const ai::Vec3 from {start.x, start.y, start.z};
	ai::PathFollower follower;
	ai::FollowerSettings settings;
	settings.soldier = true;
	follower.request(mesh, from, {19.7761f, 106.928f, 189.227f}, settings, 0);
	CHECK(follower.planned() && !follower.failed());
	std::vector<float> jumps;
	for (float t = 0; t < 2.0f; t += 0.1f) {
		follower.progress(from, 1, t);
		if (follower.steer(mesh, from, t).jump) {
			jumps.push_back(t);
		}
	}
	CHECK(jumps.size() == 1); // once, then not within 2 s
	CHECK(!jumps.empty() && jumps[0] > 0.5f && jumps[0] < 0.75f);
	// A soldier that isn't pushing never jumps.
	ai::PathFollower idle;
	idle.request(mesh, from, {19.7761f, 106.928f, 189.227f}, settings, 0);
	bool jumped = false;
	for (float t = 0; t < 2.0f; t += 0.1f) {
		idle.progress(from, 0, t);
		jumped = jumped || idle.steer(mesh, from, t).jump;
	}
	CHECK(!jumped);
}

namespace {

// Cars on as_fav's collision mesh (the game's files) on flat ground: a
// driver's seat (TestCar, ITGround with a Mobile part, maxSpeed 20) and a
// gunner's (TestGunner, Fixed, select key 2) with `gun`.
struct CarField {
	io::FileManager files;
	Console console {&files};
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	physics::CollisionTemplateManager collisionTemplates;
	game::BotSettings settings;
	std::unique_ptr<game::GameWorld> world;

	explicit CarField(const char* gameDir)
	{
		files.setRootPath(gameDir);
		files.addSearchPath("mods/bf2142");
		bindMethod(console, "fileManager.mountArchive", ConsoleAccess::Anyone,
			[this](std::string archive, std::string mountPoint, bool) { files.mountArchive(archive, mountPoint); }, 2);
		std::string out;
		console.run("ServerArchives.con", {}, out);
		templates.registerType(1, "ControlPoint");
		templates.registerType(2, "SpawnPoint");
		templates.registerType(3, "Soldier");
		templates.registerType(7, "PlayerControlObject");
		templates.registerType(8, "EntryPoint");
		templates.registerType(9, "Engine");
		templates.registerType(10, "Spring");
		templates.registerType(11, "RotationalBundle");
		templates.registerType(12, "GenericFireArm");
		templates.create("Soldier", "us_light_soldier")->settings()["armor.maxHitPoints"] = "100";
		world::ObjectTemplate* point = templates.create("ControlPoint", "cp_eu");
		point->settings()["controlPointId"] = "2";
		point->settings()["team"] = "2";
		point->settings()["unableToChangeTeam"] = "1";
		objects.create(point, {-100, 0, 0});
		objects.create(templates.create("SpawnPoint", "sp"), {0, 0, 0})->setControlPointId(2);
		// A far point and spawn for team 1, for the enemies some tests add.
		world::ObjectTemplate* pac = templates.create("ControlPoint", "cp_pac");
		pac->settings()["controlPointId"] = "1";
		pac->settings()["team"] = "1";
		pac->settings()["unableToChangeTeam"] = "1";
		objects.create(pac, {400, 0, 400});
		objects.create(templates.find("sp"), {400, 0, 380})->setControlPointId(1);
		collisionTemplates.create("as_fav", "Objects/Vehicles/as_fav/");
		templates.create("EntryPoint", "car_entry")->settings()["entryRadius"] = "3";
		world::ObjectTemplate* engine = templates.create("Engine", "car_engine");
		engine->settings()["engineType"] = "194";
		world::ObjectTemplate* wheel = templates.create("Spring", "car_wheel");
		wheel->settings()["strength"] = "40";
		wheel->settings()["damping"] = "8";
		for (float x : {-0.95f, 0.95f}) {
			for (float z : {-1.4f, 1.6f}) {
				engine->children().push_back({"car_wheel", {x, -0.15f, z}, {}});
			}
		}
		addCar("car", "car_firearm");
		addCar("car_b", "car_firearm_b");
		game::registerBotConsoleMethods(console, settings);
		for (const char* line : {"aiTemplatePlugIn.create Mobile TestCar_Mobile", "aiTemplatePlugIn.maxSpeed 20",
				 "aiTemplate.create TestCar", "aiTemplate.addType ITGround", "aiTemplate.addPlugIn TestCar_Mobile",
				 "aiTemplatePlugIn.create Unit TestGunner_Unit", "aiTemplatePlugIn.equipmentTypeName Fixed",
				 "aiTemplatePlugIn.setSelectKey PIPositionSelect2", "aiTemplatePlugIn.create Armament TestGunner_Arms",
				 "aiTemplate.create TestGunner", "aiTemplate.addPlugIn TestGunner_Unit", "aiTemplate.addPlugIn TestGunner_Arms", "weaponTemplate.create car_firearm",
				 "weaponTemplate.setStrength Infantry 2", "weaponTemplate.setStrength LightArmour 2",
				 "weaponTemplate.setStrength HeavyArmour 2", "weaponTemplate.setStrength Helicopter 2",
				 "weaponTemplate.create car_firearm_b", "weaponTemplate.setStrength Infantry 10",
				 "weaponTemplate.setStrength LightArmour 10", "weaponTemplate.setStrength HeavyArmour 10",
				 "weaponTemplate.setStrength Helicopter 10", "aiSettings.createBehaviourModifiers UnitWeights",
				 "aiSettings.setBehaviourModifier Idle 1.0", "aiSettings.createBehaviourModifiers StandardWeights",
				 "aiSettings.setBehaviourModifier Idle 0.1", "aiSettings.setBehaviourModifier Change 1.9",
				 "aiSettings.setBehaviourModifier Avoid 1.0", "aiSettings.createUCConstant UCUnion 1.0",
				 "aiSettings.setVehicleBehaviour Car Change BBChange BBPChange 3 UCUnion UnitWeights",
				 "aiSettings.setVehicleBehaviour Car Idle BBIdle BBPIdle2d 5 UCUnion UnitWeights",
				 "aiSettings.setVehicleDefaultBehaviour Car Idle",
				 "aiSettings.setVehicleBehaviour Fixed Change BBChange BBPChange 3 UCUnion UnitWeights",
				 "aiSettings.setVehicleBehaviour Fixed Idle BBIdle BBPIdle2d 5 UCUnion UnitWeights",
				 "aiSettings.setVehicleDefaultBehaviour Fixed Idle",
				 "aiSettings.setVehicleBehaviour Infantery Avoid BBAvoid BBPAvoidCollisionInfantery 1 UCUnion UnitWeights",
				 "aiSettings.setVehicleBehaviour Infantery Change BBChange BBPChange 3 UCUnion UnitWeights",
				 "aiSettings.setVehicleBehaviour Infantery Idle BBIdle BBPIdleInfantery 5 UCUnion UnitWeights",
				 "aiSettings.setVehicleDefaultBehaviour Infantery Idle"}) {
			console.execute(line, out);
		}
		world = std::make_unique<game::GameWorld>(templates, objects);
		world->enablePhysics(files, collisionTemplates,
			{[](float, float) { return 0.0f; }, [](float, float, physics::Vec3& normal) {
				 normal = {0, 1, 0};
				 return 0.0f;
			 }});
		world->autoRespawn = false;
		world->startRound();
	}
	void addCar(const std::string& name, const std::string& gun, const std::string& seatAi = "TestGunner")
	{
		world::ObjectTemplate* car = templates.create("PlayerControlObject", name);
		car->settings()["hasMobilePhysics"] = "1";
		car->settings()["physicsType"] = "Mesh";
		car->settings()["collisionMesh"] = "as_fav";
		car->settings()["seatInformation"] = name + " 0/0.5/0.4 0/0/0";
		car->settings()["mass"] = "1800";
		car->settings()["aiTemplate"] = "TestCar";
		car->settings()["armor.maxHitPoints"] = "100";
		car->children().push_back({"car_entry", {-1.5f, 0, 0}, {}});
		car->children().push_back({name + "_second", {0, 0, -0.5f}, {}});
		car->children().push_back({"car_engine", {0, -0.44f, 0}, {}});
		world::ObjectTemplate* second = templates.create("PlayerControlObject", name + "_second");
		second->settings()["seatInformation"] = name + "_second 0/0.5/-0.5 0/0/0";
		second->settings()["aiTemplate"] = seatAi;
		second->children().push_back({name + "_base", {0, 0.8f, 0}, {}});
		world::ObjectTemplate* base = templates.create("RotationalBundle", name + "_base");
		base->settings()["inputToYaw"] = "PIMouseLookX";
		base->children().push_back({gun, {0, 0.1f, 0}, {}});
		templates.create("GenericFireArm", gun)->settings()["projectileTemplate"] = "bullet";
	}
	uint32_t car(const std::string& name, float x, float z)
	{
		return objects.create(templates.find(name), {x, 1.2f, z}, {30, 0, 0})->id();
	}
	int soldier(const std::string& name, bool ai, float x, float z)
	{
		const int id = world->addPlayer(name, 2, ai);
		world->spawnSoldier(id);
		game::GameWorld::PlayerInfo info;
		world->playerInfo(id, info);
		world->setSoldierPosition(info.soldier, {x, 0, z});
		return id;
	}
	void ticks(int n, game::BotManager* bots = nullptr)
	{
		for (int i = 0; i < n; ++i) {
			if (bots) {
				bots->update(1 / 30.0f);
			}
			world->tick(1 / 30.0f);
		}
	}
	// Gets a player in (use) and, for seat 1, to the gunner's seat.
	void board(int player, int seat)
	{
		game::SoldierInput input;
		input.use = true;
		world->setInput(player, input);
		world->tick(1 / 30.0f);
		world->setInput(player, {});
		world->tick(1 / 30.0f);
		if (seat > 0) {
			input = {};
			input.switchSeat = seat + 1;
			world->setInput(player, input);
			world->tick(1 / 30.0f);
			world->setInput(player, {});
			world->tick(1 / 30.0f);
		}
	}
	game::GameWorld::PlayerInfo info(int player)
	{
		game::GameWorld::PlayerInfo i;
		world->playerInfo(player, i);
		return i;
	}
};

} // namespace

// A seat whose AI template has no Armament plug-in (Project Remaster's APC
// pod seats) doesn't count the seat's own gun (AIDLL 0x100d3b80 reads the
// AI object's +0x34 only; 0x100d3e70's x2 needs it too): driverless it is
// worth nothing (no move), so the bot gets out rather than sit in it.
TEST(Bots_SeatWithoutArmamentIgnoresItsGun)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	CarField field(gameDir);
	std::string out;
	for (const char* line : {"aiTemplatePlugIn.create Unit TestPod_Unit", "aiTemplatePlugIn.equipmentTypeName Fixed",
			 "aiTemplatePlugIn.setSelectKey PIPositionSelect2", "aiTemplate.create TestPod", "aiTemplate.addPlugIn TestPod_Unit"}) {
		field.console.execute(line, out);
	}
	field.addCar("car_pod", "car_firearm", "TestPod");
	const uint32_t car = field.car("car_pod", 3, 0);
	const int bot = field.soldier("Bot", true, 0, 0);
	field.ticks(90);
	field.board(bot, 1);
	CHECK(field.info(bot).vehicle == car && field.info(bot).seat == 1);
	game::BotManager bots(*field.world, field.settings);
	field.ticks(1, &bots);
	CHECK(bots.seatValueFor(bot, car, 1) == 0);
	bool left = false;
	for (int tick = 0; tick < 30 * 3 && !left; ++tick) {
		field.ticks(1, &bots);
		left = field.info(bot).vehicle == 0;
	}
	CHECK(left);
}

// The radio in BBChange (0x1006c520): a human's bail_out (type 0) makes a
// driving bot's way out x modifier x 100 and it gets out; a human's get_in
// (type 1) from a car makes a bot on foot weigh that car x the modifier.
TEST(Bots_ChangeHearsBailOutAndGetIn)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	{
		CarField field(gameDir);
		const uint32_t car = field.car("car", 3, 0);
		const int bot = field.soldier("Bot", true, 0, 0);
		const int human = field.soldier("Human", false, -10, 0);
		field.ticks(90);
		field.board(bot, 0);
		CHECK(field.info(bot).vehicle == car && field.info(bot).seat == 0);
		game::BotManager bots(*field.world, field.settings);
		field.ticks(60, &bots);
		CHECK(field.info(bot).vehicle == car); // its seat (2 x 4.5) beats the soldier's own
		bots.radio(human, "bail_out");
		bool out = false;
		for (int tick = 0; tick < 30 * 3 && !out; ++tick) {
			field.ticks(1, &bots);
			out = field.info(bot).vehicle == 0;
		}
		CHECK(out);
	}
	{
		CarField field(gameDir);
		const uint32_t car = field.car("car", 3, 0);
		const int human = field.soldier("Human", false, 0, 0);
		const int bot = field.soldier("Bot", true, -30, 0);
		field.ticks(90);
		field.board(human, 0);
		CHECK(field.info(human).vehicle == car);
		game::BotManager bots(*field.world, field.settings);
		field.ticks(30, &bots);
		const float before = bots.lastUrgency(bot, "Change");
		bots.radio(human, "get_in");
		field.ticks(30, &bots);
		const float after = bots.lastUrgency(bot, "Change");
		CHECK(before > 0);
		CHECK(after > 5 * before); // x10, the same distance
	}
}

// The radio's actions (AIDLL 0x10030b20): a human's bail_out closes his
// vehicle to the bots' choice (its root AI adaptor's +8, BF2142.exe slot
// 0x90 0x00498120, which BBChange 0x1006c520 reads first through slot
// 0x94), his get_in opens it again, and so does his leaving it with the
// use key (0x004bb570's event 3/3 -> AIMain slot 23, 0x10056610); a bot's
// bail_out doesn't. A human's req_pickup is kept only by the bots within
// 90 degrees of where he looks.
TEST(Bots_RadioActionsCloseTheVehicleAndFilterThePickup)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	{
		CarField field(gameDir);
		const uint32_t car = field.car("car", 3, 0);
		const int human = field.soldier("Human", false, 0, 0);
		const int bot = field.soldier("Bot", true, -30, 0);
		field.ticks(90);
		field.board(human, 0);
		CHECK(field.info(human).vehicle == car);
		game::BotManager bots(*field.world, field.settings);
		field.ticks(30, &bots);
		const float open = bots.lastUrgency(bot, "Change");
		CHECK(open > 0);
		CHECK(!bots.closedToBots(car));
		bots.radio(human, "bail_out");
		CHECK(bots.closedToBots(car));
		field.ticks(30, &bots);
		CHECK(bots.lastUrgency(bot, "Change") == 0); // the car isn't weighed
		bots.radio(human, "get_in");
		CHECK(!bots.closedToBots(car));
		field.ticks(30, &bots);
		CHECK(bots.lastUrgency(bot, "Change") > open);
		bots.radio(human, "bail_out");
		CHECK(bots.closedToBots(car));
		field.board(human, 0); // out by the use key
		CHECK(field.info(human).vehicle == 0);
		field.ticks(1, &bots);
		CHECK(!bots.closedToBots(car));
	}
	{
		CarField field(gameDir);
		const uint32_t car = field.car("car", 3, 0);
		const int other = field.soldier("Bot2", true, 0, 0);
		const int bot = field.soldier("Bot", true, -30, 0);
		field.ticks(90);
		field.board(other, 0);
		CHECK(field.info(other).vehicle == car);
		game::BotManager bots(*field.world, field.settings);
		bots.radio(other, "bail_out", bot);
		CHECK(!bots.closedToBots(car)); // a bot's message only goes to the comm
	}
	{
		CarField field(gameDir);
		const int human = field.soldier("Human", false, 0, 0);
		field.ticks(10);
		const physics::Vec3 look = field.world->viewForward(human);
		CHECK(physics::lengthSquared(look) > 0.9f);
		const int ahead = field.soldier("Ahead", true, 10 * look.x, 10 * look.z);
		const int behind = field.soldier("Behind", true, -10 * look.x, -10 * look.z);
		field.ticks(10);
		game::BotManager bots(*field.world, field.settings);
		field.ticks(1, &bots);
		bots.radio(human, "req_pickup");
		CHECK(bots.keepsRadio(ahead, 2, human));
		CHECK(!bots.keepsRadio(behind, 2, human));
		bots.radio(human, "medic"); // the other types go to every hearer
		CHECK(bots.keepsRadio(ahead, 3, human) && bots.keepsRadio(behind, 3, human));
	}
}

// AI/AIBehaviours.ai's aiSettings.setVehicleMaterialCost gives each bot
// kind its own cost profile (AIDLL 0x1000be20 -> 0x1004fcf0 -> 0x100bdcc0
// on the kind's profile, the default 0x100bdfb0; the material named by
// 0x10058570): a Tank's, a Mech's and a Car's DeepWater (class 4) is
// impassable, an ArmedCar's costs 2 and an Infantery's 6; their paths and
// the drivers' room rays (0x1003f930 takes the profile by the kind,
// DAT_10139470 vt+0xc0) use it.
TEST(Bots_EquipmentCostProfiles)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	io::FileManager files;
	files.setRootPath(gameDir);
	files.addSearchPath("mods/bf2142");
	Console console {&files};
	game::BotSettings settings;
	game::registerBotConsoleMethods(console, settings);
	std::string out;
	CHECK(console.run("AI/AIBehaviours.ai", {}, out));
	const ai::CostProfile tank = settings.costProfile("Tank");
	CHECK(tank.costs[0] == -1 && tank.costs[1] == 1 && tank.costs[2] == 1);
	CHECK(tank.costs[3] == 1.5f && tank.costs[4] == -1);
	CHECK(tank.costs[5] == 1000 && tank.costs[6] == 1 && tank.costs[7] == 1000); // as the default
	CHECK(settings.costProfile("Mech").costs[4] == -1);
	CHECK(settings.costProfile("Car").costs[3] == 1.8f && settings.costProfile("Car").costs[4] == -1);
	CHECK(settings.costProfile("ArmedCar").costs[3] == 1 && settings.costProfile("ArmedCar").costs[4] == 2);
	CHECK(settings.costProfile("Infantery").costs[3] == 1.5f && settings.costProfile("Infantery").costs[4] == 6);
	CHECK(settings.costProfile("Helicopter").costs[4] == 1); // no material costs: the default
	// A Tank's room ray (vslot 0x84: the profile's passable test 0x100bdd00
	// fails a polygon of class 4) stops where deep water starts, and reports
	// the class it tried to enter; the default profile drives on.
	ai::NavMesh mesh;
	mesh.vertices = {{0, 0, 0}, {10, 0, 0}, {10, 0, 10}, {0, 0, 10}, {20, 0, 0}, {20, 0, 10}};
	const auto polygon = [&](uint8_t costClass, std::vector<uint32_t> v, std::vector<int32_t> n) {
		ai::Polygon p;
		p.vertexCount = 3;
		p.costClass = costClass;
		p.firstEdge = static_cast<uint32_t>(mesh.edgeVertices.size());
		p.normal = {0, 1, 0};
		mesh.polygons.push_back(p);
		mesh.edgeVertices.insert(mesh.edgeVertices.end(), v.begin(), v.end());
		mesh.edgeNeighbours.insert(mesh.edgeNeighbours.end(), n.begin(), n.end());
	};
	polygon(1, {0, 1, 2}, {-1, 3, 1});
	polygon(1, {0, 2, 3}, {0, -1, -1});
	polygon(4, {1, 4, 5}, {-1, -1, 3});
	polygon(4, {1, 5, 2}, {2, -1, 0});
	ai::RayHit hit;
	CHECK(!ai::meshRaycast(mesh, {6, 0, 3}, {18, 0, 5}, &tank, -1, nullptr, 0, 0, 6, nullptr, &hit));
	CHECK(hit.lastClass == 4 && std::fabs(hit.point.x - 10) < 0.01f);
	const ai::CostProfile plain;
	CHECK(ai::meshRaycast(mesh, {6, 0, 3}, {18, 0, 5}, &plain, -1, nullptr, 0, 0, 6, nullptr, &hit));
}

// A driver's goal measures the bot's object (bot +0xa0, vt+0xcc, as
// 0x10066a70 hands 0x1008aaa0 its position and radius): the vehicle, its
// origin and its box's centre radius, so a driver within that radius + 1 m
// of a scripted goal (ai.botMoveTo, 0x100284a0) has arrived, as its path
// ends within the centre radius. With the soldier's radius (1.15 + 1 m) a
// driver there kept MoveTo, braking at its path's end.
TEST(Bots_DriverArrivesWithinItsVehiclesRadius)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	CarField field(gameDir);
	std::string out;
	field.console.execute("aiSettings.setVehicleBehaviour Car MoveTo BBMoveTo BBPGotoWaypoint2d 4 UCUnion UnitWeights", out);
	const uint32_t car = field.car("car", 3, 0);
	const int bot = field.soldier("Bot", true, 0, 0);
	field.ticks(90);
	field.board(bot, 0);
	CHECK(field.info(bot).vehicle == car && field.info(bot).seat == 0);
	physics::Vec3 at, lo, hi;
	for (const auto& v : field.world->vehicleList()) {
		if (v.object == car) {
			at = v.position;
			lo = v.boxMin;
			hi = v.boxMax;
		}
	}
	const physics::Vec3 half = (hi - lo) * 0.5f;
	const float centreRadius = std::sqrt(physics::lengthSquared(half));
	// Between the soldier's reach and the vehicle's, beside the car.
	const float d = 0.5f * ((1.1489125f + 1) + (centreRadius + 1));
	std::fprintf(stderr, "  centre radius %.2f, the goal %.2f m from the car\n", centreRadius, d);
	CHECK(d > 1.1489125f + 1.2f && d < centreRadius + 0.8f);
	game::BotManager bots(*field.world, field.settings);
	bots.attach(field.settings);
	char goal[96];
	std::snprintf(goal, sizeof goal, "ai.botMoveTo 1 %.2f/0/%.2f %d", at.x - d, at.z, bot);
	field.console.execute(goal, out);
	CHECK(bots.scriptedGoal(bot) != nullptr);
	field.ticks(30, &bots);
	CHECK(bots.scriptedGoal(bot) == nullptr); // arrived: the SAI's orders again
	CHECK(bots.behaviour(bot) != "MoveTo");
}

// The entry search (BF2142.exe 0x005a98e0) takes every EntryPoint whose
// root is the vehicle, wherever it hangs (us_heavy_mech's under its pelvis
// and turret bundles); and a bot heading for a car on foot keeps walking
// at it and pressing use (the get-in plan 0x1006dac0: MoveToObjectFinding
// beside a Trigger of PIUse within the two radii + 1 m) until it is in.
TEST(Bots_GetInThroughNestedEntryPoints)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	{
		CarField field(gameDir);
		field.addCar("car_nested", "car_firearm_n");
		world::ObjectTemplate* nested = field.templates.find("car_nested");
		nested->children().erase(nested->children().begin()); // the root's own entry
		world::ObjectTemplate* bundle = field.templates.create("RotationalBundle", "car_nested_bundle");
		bundle->children().push_back({"car_entry", {-1.5f, 0, 0}, {}});
		nested->children().push_back({"car_nested_bundle", {0, 0.2f, 0}, {}});
		const uint32_t car = field.car("car_nested", 3, 0);
		const int human = field.soldier("Human", false, 1, 0);
		field.ticks(60);
		CHECK(field.world->vehicleInReach(human));
		field.board(human, 0);
		CHECK(field.info(human).vehicle == car);
	}
	{
		CarField field(gameDir);
		const uint32_t car = field.car("car", 3, 0);
		const int bot = field.soldier("Bot", true, -12, 0);
		field.ticks(60);
		game::BotManager bots(*field.world, field.settings);
		bool in = false;
		for (int tick = 0; tick < 30 * 20 && !in; ++tick) {
			field.ticks(1, &bots);
			in = field.info(bot).vehicle == car;
		}
		CHECK(in);
	}
}

// From a vehicle BBChange weighs the other vehicles' seats too (0x1006c520):
// a gunner whose own seat is worth 2 x 16 x 0.77 = 24.6 leaves for a car
// whose gun is worth 2 x 40 x 0.77 = 61.6 nearby.
TEST(Bots_ChangeWeighsOtherVehiclesFromInside)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	CarField field(gameDir);
	const uint32_t car = field.car("car", 3, 0);
	const uint32_t other = field.car("car_b", 3, 12);
	const int bot = field.soldier("Bot", true, 0, 0);
	field.ticks(90);
	field.board(bot, 1);
	CHECK(field.info(bot).vehicle == car && field.info(bot).seat == 1);
	game::BotManager bots(*field.world, field.settings);
	bool left = false, boarded = false;
	for (int tick = 0; tick < 30 * 20 && !boarded; ++tick) {
		field.ticks(1, &bots);
		const game::GameWorld::PlayerInfo i = field.info(bot);
		left = left || i.vehicle != car;
		boarded = i.vehicle == other;
	}
	CHECK(left);
	CHECK(boarded);
}

// Change's way out at 10000 (0x1006c520's local_19): only after the bot's
// vehicle has stood 4 s in a commander's strike spot (0x100880e0, its time
// since the strike over 4.0). A driver on an empty mesh-less field stays at
// the wheel; once its side's strike lands on it, it gets out after 4 s.
TEST(Bots_ChangeLeavesAVehicleInAStrikeSpot)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	CarField field(gameDir);
	const uint32_t car = field.car("car", 3, 0);
	const int bot = field.soldier("Bot", true, 0, 0);
	field.ticks(90);
	field.board(bot, 0);
	CHECK(field.info(bot).vehicle == car && field.info(bot).seat == 0);
	game::BotManager bots(*field.world, field.settings);
	for (int tick = 0; tick < 30 * 6; ++tick) {
		field.ticks(1, &bots);
	}
	CHECK(field.info(bot).vehicle == car); // no strike: it keeps its seat
	bots.noteStrike(field.info(bot).team, field.info(bot).position);
	int leftAt = -1;
	for (int tick = 0; tick < 30 * 8 && leftAt < 0; ++tick) {
		field.ticks(1, &bots);
		if (field.info(bot).vehicle != car) {
			leftAt = tick;
		}
	}
	CHECK(leftAt > 30 * 4); // not before 4 s in the spot
}

// The same test on foot (0x1006c726 leaves out ITAir objects only, 0x1006cd2c skips the other vehicles): in the spot he
// weighs none, neither the one he got out of nor an aircraft; the strike over, he gets in. Every mode, Enhanced or not.
TEST(Bots_SoldierInAStrikeSpotTakesNoVehicle)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const char* mode : {"gpm_cq", "gpm_ti"}) {
		for (const bool on : {false, true}) {
			for (const bool aircraft : {false, true}) {
				CarField field(gameDir);
				field.world->setGameMode(mode);
				field.settings.enhanced = field.settings.botTitan = field.settings.botLoneSeat = &on;
				std::string out;
				if (aircraft) {
					field.console.execute("aiTemplate.active TestCar", out);
					for (const char* type : {"ITAir", "ITHelicopter"}) field.console.execute(std::string("aiTemplate.addType ") + type, out);
					CHECK(field.settings.typeFlags("TestCar") & game::kITAir);
				}
				const uint32_t car = field.car("car", 3, 0);
				const int bot = field.soldier("Bot", true, 0, 0);
				field.ticks(90);
				if (!aircraft) field.board(bot, 0);
				game::BotManager bots(*field.world, field.settings);
				if (aircraft) field.world->setSoldierPosition(field.info(bot).soldier, {-20, 0, 0});
				field.ticks(1, &bots);
				bots.noteStrike(2, field.info(bot).position);
				int returns = 0, exits = 0;
				uint32_t last = field.info(bot).vehicle;
				CHECK(last == (aircraft ? 0 : car));
				const auto run = [&](int ticks) {
					for (int tick = 0; tick < ticks; ++tick) {
						// He would run out of the spot, or reach the aircraft before the 4 s are over.
						if (aircraft && bots.time() < 5) field.world->setSoldierPosition(field.info(bot).soldier, {-20, 0, 0});
						field.ticks(1, &bots);
						const uint32_t now = field.info(bot).vehicle;
						returns += now && !last;
						exits += !now && last;
						last = now;
					}
				};
				run(30 * 24); // the spot lasts 25 s
				CHECK(exits == (aircraft ? 0 : 1) && returns == 0);
				run(30 * 10);
				CHECK(returns == 1 && last == car);
			}
		}
	}
}

// An ITAir object isn't tested (0x1006c726): its pilot stays through a strike a car's driver gets out of.
TEST(Bots_PilotStaysInAStrikeSpot)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	for (const char* mode : {"gpm_cq", "gpm_ti"}) {
		for (const bool on : {false, true}) {
			CarField field(gameDir);
			field.world->setGameMode(mode);
			field.settings.enhanced = field.settings.botTitan = &on;
			std::string out;
			field.console.execute("aiTemplate.active TestCar", out);
			field.console.execute("aiTemplate.addType ITAir", out);
			CHECK(field.settings.typeFlags("TestCar") & game::kITAir);
			const uint32_t car = field.car("car", 3, 0);
			const int bot = field.soldier("Bot", true, 0, 0);
			field.ticks(90);
			field.board(bot, 0);
			game::BotManager bots(*field.world, field.settings);
			field.ticks(1, &bots);
			bots.noteStrike(2, field.info(bot).position);
			for (int tick = 0; tick < 30 * 24; ++tick) {
				field.ticks(1, &bots);
				CHECK(field.info(bot).vehicle == car);
				if (field.info(bot).vehicle != car) return;
			}
		}
	}
}

// Avoid (0x10064850): a wreck within reach adds 100, x2 in the level's
// first 5 s (the comm's +0x78 stamp at 0 against the game's clock).
TEST(Bots_AvoidDoubledInTheFirstFiveSeconds)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	CarField field(gameDir);
	const uint32_t car = field.car("car", 3, 0);
	const int bot = field.soldier("Bot", true, 0, 0);
	field.ticks(90);
	field.world->setHitPoints(car, 10); // below 30 %: avoided like a wreck
	game::BotManager bots(*field.world, field.settings);
	float early = 0, late = 0;
	for (int tick = 0; tick < 30 * 8; ++tick) {
		field.world->setSoldierPosition(field.info(bot).soldier, {0, 0, 0});
		field.ticks(1, &bots);
		const float u = bots.lastUrgency(bot, "Avoid");
		if (tick < 30 * 4) {
			early = std::max(early, u);
		} else if (tick > 30 * 6) {
			late = std::max(late, u);
		}
	}
	CHECK(near(early, 200, 1e-3f));
	CHECK(near(late, 100, 1e-3f));
}

namespace {
// Two teams' soldiers on flat ground, for the radio's hand-out.
struct RadioField {
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	std::unique_ptr<game::GameWorld> world;
	RadioField()
	{
		templates.registerType(1, "ControlPoint");
		templates.registerType(2, "SpawnPoint");
		templates.registerType(3, "Soldier");
		templates.create("Soldier", "us_light_soldier")->settings()["armor.maxHitPoints"] = "100";
		templates.create("Soldier", "pac_light_soldier")->settings()["armor.maxHitPoints"] = "100";
		for (int team = 1; team <= 2; ++team) {
			world::ObjectTemplate* point = templates.create("ControlPoint", "cp" + std::to_string(team));
			point->settings()["controlPointId"] = std::to_string(team);
			point->settings()["team"] = std::to_string(team);
			point->settings()["unableToChangeTeam"] = "1";
			objects.create(point, {team == 1 ? -300.0f : 300.0f, 0, 0});
			objects.create(templates.create("SpawnPoint", "sp" + std::to_string(team)), {team == 1 ? -10.0f : 10.0f, 0, 0})
				->setControlPointId(team);
		}
		world = std::make_unique<game::GameWorld>(templates, objects);
		world->autoRespawn = false;
		world->startRound();
	}
	int soldier(const std::string& name, int team, float x, float z, bool ai = false)
	{
		const int id = world->addPlayer(name, team, ai);
		world->spawnSoldier(id);
		game::GameWorld::PlayerInfo info;
		world->playerInfo(id, info);
		world->setSoldierPosition(info.soldier, {x, 0, z});
		world->tick(1 / 30.0f);
		return id;
	}
};
} // namespace

// Who hears a radio message (0x004a6f70): the team channels, the local
// ones by the server's distances (100 m, and 15 m for enemies and the
// revive channels), the squad's, the commander's, a player's.
TEST(Radio_TargetChannelsReachTheirHearers)
{
	CHECK(game::GameWorld::targetChannel("TCTeam") == 1 && game::GameWorld::targetChannel("TCLocalTeam") == 10
		&& game::GameWorld::targetChannel("TCTeamAndLocalEnemies") == 17 && game::GameWorld::targetChannel("TCVehicle") == 11
		&& game::GameWorld::targetChannel("TCLocalGroundVehicle") == 7 && game::GameWorld::targetChannel("nope") == -1);
	RadioField f;
	const int me = f.soldier("Me", 2, 0, 0);
	const int mate = f.soldier("Mate", 2, 50, 0);
	const int far = f.soldier("Far", 2, 150, 0);
	const int enemy = f.soldier("Enemy", 1, 10, 0);
	const int enemyFar = f.soldier("EnemyFar", 1, 60, 0);
	game::GameWorld& w = *f.world;
	CHECK(w.hearsRadio(1, me, mate) && w.hearsRadio(1, me, far) && !w.hearsRadio(1, me, enemy) && !w.hearsRadio(1, me, me));
	CHECK(w.hearsRadio(17, me, enemy) && !w.hearsRadio(17, me, enemyFar) && w.hearsRadio(17, me, far));
	CHECK(w.hearsRadio(10, me, mate) && !w.hearsRadio(10, me, far) && w.hearsRadio(10, me, enemy) && !w.hearsRadio(10, me, enemyFar));
	CHECK(w.hearsRadio(9, me, enemyFar) && !w.hearsRadio(9, me, far));
	CHECK(!w.hearsRadio(16, me, mate) && w.hearsRadio(16, me, enemy));
	CHECK(w.hearsRadio(0, me, enemyFar) && w.hearsRadio(14, me, enemy, enemy) && !w.hearsRadio(14, me, mate, enemy));
	// TCSquad compares the squad ids (slot 0x120): two players in no squad
	// share "squad 0".
	CHECK(w.hearsRadio(3, me, mate) && !w.hearsRadio(3, me, enemy));
	CHECK(!w.hearsRadio(11, me, mate)); // on foot: no vehicle to share
	// Ground vehicles' channel: 15 m for anyone, else teammates aboard.
	CHECK(w.hearsRadio(7, me, enemy) && !w.hearsRadio(7, me, mate) && !w.hearsRadio(8, me, enemy));
	// TCLocalTeamMedic: teammates within 100 m whose kit's Ability
	// component has hasHealingAbility (the kit's +0x74, interface 0xc4b1,
	// slot 0x38: template +0x10), as EU_Assault's and Pac_Assault's.
	f.templates.registerType(6, "Kit");
	world::ObjectTemplate* medic = f.templates.create("Kit", "Radio_Medic");
	medic->components().push_back("Ability");
	medic->settings()["ability.hasHealingAbility"] = "1";
	world::ObjectTemplate* plain = f.templates.create("Kit", "Radio_Plain");
	plain->components().push_back("Ability");
	CHECK(!w.hearsRadio(6, me, mate));
	w.setKit(mate, "Radio_Plain", "");
	CHECK(!w.hearsRadio(6, me, mate));
	w.setKit(mate, "Radio_Medic", "");
	w.setKit(far, "Radio_Medic", "");
	w.setKit(enemy, "Radio_Medic", "");
	// Past 100 m no; anyone within 15 m as AutoLocalRevive.
	CHECK(w.hearsRadio(6, me, mate) && !w.hearsRadio(6, me, far) && w.hearsRadio(6, me, enemy));
	// The hand-out: each hearer once, in player order.
	w.radioMessage(me, 10, "roger_that");
	const auto heard = w.takeRadioHeard();
	CHECK(heard.size() == 2 && heard[0].receiver == mate && heard[1].receiver == enemy && heard[0].voice == "roger_that");
	CHECK(w.takeRadioHeard().empty());
}

// A player's chat line goes where the target channel says (the server's
// 0x004a93b0 → 0x004a6f70): team chat to the sender's team only, squad
// chat to his squad, never back to the sender (his HUD showed it at the
// send); a dead sender's line only to the dead.
TEST(Chat_HandOutByChannel)
{
	RadioField f;
	const int me = f.soldier("Me", 2, 0, 0);
	const int mate = f.soldier("Mate", 2, 50, 0);
	const int enemy = f.soldier("Enemy", 1, 10, 0);
	const int dead = f.soldier("Dead", 1, 20, 0);
	game::GameWorld& w = *f.world;
	CHECK(w.hearsChat(0, me, mate) && w.hearsChat(0, me, enemy) && !w.hearsChat(0, me, me));
	CHECK(w.hearsChat(1, me, mate) && !w.hearsChat(1, me, enemy) && !w.hearsChat(1, me, me));
	CHECK(w.hearsChat(3, me, mate) && !w.hearsChat(3, me, enemy));
	game::GameWorld::PlayerInfo info;
	w.playerInfo(dead, info);
	w.setHitPoints(info.soldier, 0);
	w.tick(1.0f / 30);
	CHECK(w.playerInfo(dead, info) && !info.alive);
	CHECK(w.hearsChat(0, me, dead));             // the living reach the dead
	CHECK(!w.hearsChat(0, dead, me) && !w.hearsChat(0, dead, enemy));
	// TCPlayer (case 0xe): the value's player, not the sender, the dead's
	// only to the dead.
	CHECK(w.hearsChat(14, me, mate, mate) && !w.hearsChat(14, me, me, me) && !w.hearsChat(14, me, enemy, mate));
	CHECK(!w.hearsRadio(14, dead, me, me) && w.hearsRadio(14, me, dead, dead));
	// The server's own messages reach everyone.
	CHECK(w.hearsChat(12, -1, dead) && w.hearsChat(13, -1, mate, 2) && !w.hearsChat(13, -1, enemy, 2));
}

// The dead's team chat (0x004a93b0's down rule, then 0x004a6f70's case 1,
// which needs both players' controlled objects, slot 0x4c 0x00593df0):
// the handle keeps the body, so a dead player's team line reaches his dead
// teammates while both bodies lie, and no one once his is gone. A man-down
// sender counts alive on the revive channels (0xf / 0x10); the bots hear
// only a living or man-down sender (0x004a8a00).
TEST(Chat_DeadTeamChatByTheBodies)
{
	RadioField f;
	const int me = f.soldier("Me", 2, 0, 0);
	const int mate = f.soldier("Mate", 2, 5, 0);
	const int living = f.soldier("Living", 2, 8, 0);
	const int bot = f.soldier("Bot", 2, 6, 0, true);
	game::GameWorld& w = *f.world;
	game::GameWorld::PlayerInfo info;
	for (const int id : {me, mate}) {
		w.playerInfo(id, info);
		w.setHitPoints(info.soldier, 0);
	}
	w.tick(1.0f / 30);
	CHECK(w.playerInfo(me, info) && !info.alive && info.heldVehicle != 0);
	CHECK(w.hearsChat(1, me, mate) && !w.hearsChat(1, me, living) && !w.hearsChat(1, me, bot));
	// Man down on TCAutoLocalRevive (15 m): heard by the living; the bots
	// too, the man-down sender counting alive.
	w.radioMessage(me, 16, "medic");
	const auto heard = w.takeRadioHeard();
	const bool mateHeard = std::any_of(heard.begin(), heard.end(), [&](const auto& h) { return h.receiver == mate; });
	const bool livingHeard = std::any_of(heard.begin(), heard.end(), [&](const auto& h) { return h.receiver == living; });
	const bool botHeard = std::any_of(heard.begin(), heard.end(), [&](const auto& h) { return h.receiver == bot; });
	CHECK(info.manDown && livingHeard && botHeard && mateHeard);
	// A man-down sender's team radio: to the down, not to the living
	// players; the bots' hand-out takes man down as alive.
	w.radioMessage(me, 1, "roger_that");
	const auto team = w.takeRadioHeard();
	CHECK(team.size() == 2 && team[0].receiver == mate && team[1].receiver == bot);
	// His body gone (the corpse removed), his team line reaches no one.
	for (int i = 0; i < 30 * 60 && w.playerInfo(me, info) && info.heldVehicle; ++i) {
		w.tick(1.0f / 30);
	}
	CHECK(w.playerInfo(me, info) && info.heldVehicle == 0 && !info.alive && !info.manDown);
	CHECK(!w.hearsChat(1, me, mate));
	w.radioMessage(me, 0, "roger_that"); // dead: the bots don't hear him
	const auto global = w.takeRadioHeard();
	CHECK(std::none_of(global.begin(), global.end(), [&](const auto& h) { return h.receiver == bot || h.receiver == living; }));
}

// The bots hear through the world's hand-out and answer through their
// comm (0x100a7860 / 0x100a7af0): a get_in from a human's car makes a bot
// on foot head for it and say "roger_that" a second on (0x1006dac0); the
// low-health call says "medic" on TCLocalTeamMedic (0x100a7910), once per
// send period (20 s).
TEST(Bots_RadioHeardAndAnswered)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	{
		CarField field(gameDir);
		const uint32_t car = field.car("car", 3, 0);
		field.car("car_b", -30, 0); // out of the bot's reach (the get-in press, 0x1006dac0)
		const int human = field.soldier("Human", false, 0, 0);
		const int bot = field.soldier("Bot", true, -11, 0);
		field.ticks(90);
		field.board(human, 0);
		CHECK(field.info(human).vehicle == car);
		game::BotManager bots(*field.world, field.settings);
		field.ticks(30, &bots);
		CHECK(field.info(bot).vehicle == 0);
		field.world->takeRadioHeard();
		field.world->radioMessage(human, game::GameWorld::targetChannel("TCLocalTeam"), "get_in");
		field.ticks(60, &bots);
		const auto sent = bots.radioSent(bot);
		CHECK(!sent.empty() && sent.front().type == 6 && sent.front().channel == 6);
		// What the bot said reached the human (TCLocalTeam within 100 m).
		bool humanHeard = false;
		for (const auto& h : field.world->takeRadioHeard()) {
			humanHeard = humanHeard || (h.sender == bot && h.receiver == human && h.voice == "roger_that");
		}
		CHECK(humanHeard);
		field.ticks(30 * 15, &bots);
		CHECK(field.info(bot).vehicle == car); // get_in causes boarding, not just a reply
		field.world->radioMessage(human, game::GameWorld::targetChannel("TCVehicle"), "bail_out");
		field.ticks(30 * 4, &bots);
		CHECK(field.info(bot).vehicle == 0);
	}
	{
		CarField field(gameDir);
		const int bot = field.soldier("Bot", true, 0, 0);
		const int mate = field.soldier("Mate", false, 20, 0);
		(void)mate;
		field.ticks(30);
		game::BotManager bots(*field.world, field.settings);
		const uint32_t soldier = field.info(bot).soldier;
		field.world->setHitPoints(soldier, 30); // 0.3 of 100
		field.ticks(30, &bots);
		auto sent = bots.radioSent(bot);
		CHECK(sent.size() == 1 && sent[0].type == 3 && sent[0].channel == 0);
		field.ticks(30 * 5, &bots);
		CHECK(bots.radioSent(bot).size() == 1); // the 20 s send period
	}
}

// The ballistic lead (AIDLL 0x100fa060 / 0x100fa6f0): a round launched along
// the solved direction meets the target where the solver says, at the time
// it says, against gravity, drag and a moving target; the high arc for an
// indirect weapon; the time with drag (0x100fa100) against the flight
// (0x100fa200).
TEST(Bots_LeadSolverMeetsTheTarget)
{
	using ai::Vec3;
	const auto meets = [](const ai::RoundModel& round, Vec3 offset, Vec3 targetVelocity, bool high, float& angle,
						 int solves = 12) {
		ai::LeadSolver solver;
		Vec3 dir {0, 0, 1}, impact;
		double t = 0;
		bool ok = false;
		for (int i = 0; i < solves; ++i) { // the angle persists between solves, as each aim tick
			solver.setup(offset, targetVelocity, {}, {0, 0, 1}, 0, round);
			ok = solver.solve(0, 0.5f, high, dir, impact, &t);
		}
		angle = solver.angle();
		if (!ok) {
			return 1e9f;
		}
		Vec3 at;
		solver.roundAt(dir, static_cast<float>(t), at);
		const Vec3 target = offset + targetVelocity * static_cast<float>(t);
		const Vec3 d = at - target;
		return std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
	};
	float angle = 0;
	// Straight: no gravity, no drag, the target still.
	ai::RoundModel flat {300, 0, 0};
	CHECK(meets(flat, {0, 10, 200}, {}, false, angle) < 0.2f);
	CHECK(near(angle, std::atan2(10.0f, 200.0f), 0.002f));
	// Gravity: the arc above the line, the round on the target.
	ai::RoundModel rifle {300, 0, -14.73f};
	CHECK(meets(rifle, {0, 0, 400}, {}, false, angle) < 0.5f);
	CHECK(angle > 0.02f);
	// A moving target.
	CHECK(meets(rifle, {50, 0, 300}, {0, 0, 12}, false, angle) < 0.6f);
	// Drag.
	ai::RoundModel slow {120, 0.05f, -14.73f};
	CHECK(meets(slow, {0, 5, 250}, {}, false, angle) < 1.0f);
	// The high arc of an indirect weapon: found on the second solve (the
	// first only starts the search). Each solve pulls the angle halfway to
	// 1.508 before searching (0x100fa88e), so later solves wander round it
	// as the original's do.
	ai::RoundModel mortar {80, 0, -14.73f};
	CHECK(meets(mortar, {0, 0, 300}, {}, true, angle, 2) < 1.5f);
	CHECK(near(angle, 0.5f * (3.14159265f - std::asin(300 * 14.73f / 6400)), 0.01f));
	// The time with drag covers the distance the flight does.
	ai::LeadSolver solver;
	solver.setup({0, 0, 100}, {}, {}, {0, 0, 1}, 0, slow);
	const float t = solver.flightTime(100, 120);
	ai::RoundModel noGravity = slow;
	noGravity.gravity = 0;
	solver.setup({0, 0, 100}, {}, {}, {0, 0, 1}, 0, noGravity);
	CHECK(near(solver.flight({120, 0, 0}, t).x, 100, 1.5f));
	CHECK(solver.flightTime(1e6f, 1) == 1000);
	// The drag the AI weapon keeps (0x00892be0).
	CHECK(near(ai::roundDrag(10, 2, 1), 0.157f, 1e-3f));
	CHECK(ai::roundDrag(10, 2, 3) == 0.3f && ai::roundDrag(0, 2, 3) == 0);
	CHECK(ai::roundDrag(4, 2, 0) == 4);
}

// The on-target condition (0x100dcab0 / 0x100dcb00): within atan(0.0125 d)
// of the solution and a round fired now landing within d of the impact; a
// weapon that isn't automatic fires at the closest approach.
TEST(Bots_OnTargetWaitsForTheClosestApproach)
{
	using ai::Vec3;
	ai::RoundModel round {400, 0, 0};
	const auto aimed = [&](float yaw, ai::LeadSolver& solver, Vec3& dir, Vec3& impact, double& t) {
		solver.setup({0, 0, 200}, {}, {}, {std::sin(yaw), 0, std::cos(yaw)}, 0, round);
		dir = {0, 0, 1};
		return solver.solve(0, 0.5f, false, dir, impact, &t);
	};
	ai::LeadSolver solver;
	Vec3 dir, impact;
	double t = 0;
	ai::OnTargetTest automatic(0.5f, false);
	CHECK(near(automatic.maxAngle(), std::atan(0.00625f)));
	bool ok = aimed(0, solver, dir, impact, t);
	CHECK(automatic.test(ok, solver, dir, impact, t, 0));
	ok = aimed(0.01f, solver, dir, impact, t); // 2 m off at 200 m
	CHECK(!automatic.test(ok, solver, dir, impact, t, 0));
	CHECK(!automatic.test(false, solver, dir, impact, t, 0));
	// Sweeping across: held while closing, fired as the miss grows.
	ai::OnTargetTest single(0.5f, true);
	std::vector<bool> fired;
	for (float yaw : {0.004f, 0.002f, 0.0005f, -0.001f, -0.003f}) {
		ok = aimed(yaw, solver, dir, impact, t);
		fired.push_back(single.test(ok, solver, dir, impact, t, 0));
	}
	CHECK(!fired[0] && !fired[1] && !fired[2] && fired[3] && !fired[4]);
}

// The fire plan's trigger condition (0x100d91d0 with the plan's memos):
// at the target's distance the gun may sit sqrt(0.2) r over the solution
// but only sqrt(0.02) r under it (over: sqrt(0.02) r for a sniper); across
// within r; a vehicle bot at a vehicle within 15 m, or with the explosive
// bonus, is tested across only.
TEST(Bots_AimOnTargetIsRetailsGate)
{
	using ai::Vec3;
	const Vec3 solved {0, 0, 1};
	const auto gun = [](float across, float up) { // metres off at 100 m
		const Vec3 d {across / 100, up / 100, 1};
		const float n = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
		return Vec3 {d.x / n, d.y / n, d.z / n};
	};
	const Vec3 far {0, 0, 100};
	ai::AimGate gate;
	gate.reach = 10;
	gate.selfSoldier = true;
	gate.targetSoldier = true;
	CHECK(ai::aimOnTarget(gate, gun(0, 0), solved, far));
	CHECK(ai::aimOnTarget(gate, gun(0, 4), solved, far));   // under sqrt(20) over
	CHECK(!ai::aimOnTarget(gate, gun(0, 5), solved, far));
	CHECK(ai::aimOnTarget(gate, gun(0, -1.3f), solved, far)); // under sqrt(2) below
	CHECK(!ai::aimOnTarget(gate, gun(0, -1.6f), solved, far));
	CHECK(ai::aimOnTarget(gate, gun(9, 0), solved, far));
	CHECK(!ai::aimOnTarget(gate, gun(11, 0), solved, far));
	gate.sniper = true;
	CHECK(!ai::aimOnTarget(gate, gun(0, 2), solved, far));
	CHECK(ai::aimOnTarget(gate, gun(0, 1.3f), solved, far));
	// The angle: at 1 m, 0.9 m across passes r = 10 but not atan(0.2).
	gate = {};
	gate.reach = 10;
	gate.selfSoldier = true;
	CHECK(!ai::aimOnTarget(gate, gun(40, 0), solved, {0, 0, 2}));
	// A vehicle at a vehicle within 15 m: across only.
	gate.selfSoldier = false;
	CHECK(ai::aimOnTarget(gate, gun(40, -60), solved, {0, 0, 10}));
	CHECK(!ai::aimOnTarget(gate, gun(40, -60), solved, {0, 0, 20}));
	CHECK(!ai::aimOnTarget(gate, gun(40, -60), solved, {0, 6, 10}));
	// A vehicle's explosive bonus at a soldier: across only, within 1 m.
	gate.reach = 1;
	gate.targetSoldier = true;
	gate.explosiveBonus = true;
	CHECK(ai::aimOnTarget(gate, gun(0.5f, -5), solved, far));
	CHECK(!ai::aimOnTarget(gate, gun(1.5f, 0), solved, far));
	gate.selfSoldier = true; // a soldier's bonus doesn't loosen it
	CHECK(!ai::aimOnTarget(gate, gun(0.5f, -5), solved, far));
}

// The bail_out radio in BBChange (0x1006c520 -> 0x100a5990): a driver
// that takes the way out with its vehicle at or under the bot manager's
// floor + 0.1 (+0xdc 0.3, slot 0x68: 0.4) says bail_out (type 0) on the
// AI's channel 7 (TCVehicle).
TEST(Bots_BailOutRadioLeavingAWreck)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	CarField field(gameDir);
	const uint32_t car = field.car("car", 3, 0);
	const int bot = field.soldier("Bot", true, 0, 0);
	field.ticks(90);
	field.board(bot, 0);
	CHECK(field.info(bot).vehicle == car);
	game::BotManager bots(*field.world, field.settings);
	field.world->setHitPoints(car, 5);
	bool out = false;
	for (int tick = 0; tick < 30 * 3 && !out; ++tick) {
		field.ticks(1, &bots);
		out = field.info(bot).vehicle == 0;
	}
	CHECK(out);
	bool said = false;
	for (const game::BotManager::RadioSent& r : bots.radioSent(bot)) {
		said = said || (r.type == 0 && r.channel == 7);
	}
	CHECK(said);
}

// BBChangeLandingCraft (0x1006f460) inside its vehicle: a passenger whose
// driver's seat is free weighs that seat + 100 (a root with a Mobile part)
// and moves to it.
TEST(Bots_LandingCraftTakesTheFreeDriversSeat)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	CarField field(gameDir);
	std::string out;
	field.console.execute("aiSettings.setVehicleBehaviour Fixed Change BBChangeLandingCraft BBPChange 3 UCUnion UnitWeights", out);
	const uint32_t car = field.car("car", 3, 0);
	const int bot = field.soldier("Bot", true, 0, 0);
	field.ticks(90);
	field.board(bot, 1);
	CHECK(field.info(bot).vehicle == car && field.info(bot).seat == 1);
	game::BotManager bots(*field.world, field.settings);
	bool driving = false;
	float urgency = 0;
	for (int tick = 0; tick < 30 * 5 && !driving; ++tick) {
		field.ticks(1, &bots);
		urgency = std::max(urgency, bots.lastUrgency(bot, "Change"));
		driving = field.info(bot).vehicle == car && field.info(bot).seat == 0;
	}
	CHECK(urgency > 0);
	CHECK(driving);
}

// BBFire3d (0x1007e1b0 / 0x1007d6c0): a bot aboard with a Fire3d set
// scores a known enemy soldier and the urgency is fuzzy(2 best) x the
// weight (7.5 here, the fuzzy table saturated); a teammate scores nothing.
TEST(Bots_Fire3dScoresKnownEnemies)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	CarField field(gameDir);
	std::string out;
	for (const char* line : {"aiSettings.createUCConstant UCFire 1.0", "aiSettings.setBehaviourModifier Fire 7.5",
			 "aiSettings.setVehicleBehaviour Car Fire BBFire3d BBPHeliFire3d 2 UCFire UnitWeights",
			 "aiSettings.setVehicleBehaviour Fixed Fire BBFire3d BBPHeliFire3d 2 UCFire UnitWeights",
			 "aiSettings.createBehaviourModifiers UnitWeights", "aiSettings.setBehaviourModifier Idle 1.0",
			 "aiSettings.setBehaviourModifier Fire 1.0", "aiSettings.setViewDistance 200"}) {
		field.console.execute(line, out);
	}
	const uint32_t car = field.car("car", 3, 0);
	const int bot = field.soldier("Bot", true, 0, 0);
	const int mate = field.soldier("Mate", false, 3, 15);
	field.ticks(90);
	field.board(bot, 0);
	CHECK(field.info(bot).vehicle == car);
	game::BotManager bots(*field.world, field.settings);
	field.ticks(60, &bots);
	CHECK(bots.lastUrgency(bot, "Fire") == 0); // a teammate only
	field.templates.create("Soldier", "pac_light_soldier")->settings()["armor.maxHitPoints"] = "100";
	const int enemy = field.world->addPlayer("Enemy", 1, false);
	field.world->spawnSoldier(enemy);
	game::GameWorld::PlayerInfo e;
	field.world->playerInfo(enemy, e);
	const game::GameWorld::PlayerInfo me = field.info(bot);
	field.world->setSoldierPosition(e.soldier,
		{me.position.x + 4, 0, me.position.z + 1}); // close: seen whatever the view
	float urgency = 0;
	for (int tick = 0; tick < 30 * 3; ++tick) {
		field.ticks(1, &bots);
		urgency = std::max(urgency, bots.lastUrgency(bot, "Fire"));
	}
	(void)mate;
	CHECK(bots.knows(bot, enemy));
	CHECK(urgency > 0 && bots.target(bot) == enemy);
}

// The goal objects (src/AI/Goals): a waypoint goal is done within its
// reach (0x1008aaa0); a patrol puts the head to the back within its reach
// (0x1008b6c0, at least 5 m); Patrol3d compares the bot's height with the
// point's x (0x1008b920, as the original does); a fly-to of several points
// moves on within both reaches or once the bot gets farther (0x1008b230).
TEST(Bots_ScriptedGoals)
{
	ai::Goal move = ai::moveToGoal(3, {10, 0, 0});
	CHECK(move.kind == ai::Goal::Kind::Waypoints && move.areaRadius == 60);
	CHECK(ai::goalUrgency(move, {0, 0, 0}, 100, 1.15f) > 0 && !move.done);
	CHECK(ai::goalUrgency(move, {9, 0, 0}, 1, 1.15f) == 0 && move.done);

	ai::Goal patrol = ai::patrolGoal(2, {{0, 0, 0}, {20, 0, 0}});
	CHECK(patrol.radius == 5); // raised to 5
	CHECK(ai::goalUrgency(patrol, {3, 50, 0}, 0, 1) == 1); // within 5 m horizontally
	ai::Vec3 head;
	CHECK(ai::goalPoint(patrol, head) && head.x == 20 && patrol.points.size() == 2);
	CHECK(ai::goalUrgency(patrol, {10, 0, 0}, 0, 1) == 1 && ai::goalPoint(patrol, head) && head.x == 20);

	ai::Goal ring = ai::patrol3dGoal(4, {{30, 0, 0}, {0, 0, 0}});
	ai::goalUrgency(ring, {30, 0, 0}, 0, 1); // y 0 against x 30: no
	CHECK(ai::goalPoint(ring, head) && head.x == 30);
	ai::goalUrgency(ring, {30, 25, 0}, 0, 1); // |25 - 30| under 10
	CHECK(ai::goalPoint(ring, head) && head.x == 0);

	ai::Goal fly = ai::flyToGoal(10, 5, {0, 100, 0});
	CHECK(fly.kind == ai::Goal::Kind::Fly);
	CHECK(ai::goalUrgency(fly, {100, 100, 0}, 0, 1) == 1);
	CHECK(near(ai::goalUrgency(fly, {3, 90, 4}, 0, 1), (100 + 25) / (25 + 100.0f))); // inside both reaches: (dy² + d²) / (h² + r²)
	CHECK(ai::goalUrgency(fly, {3, 90, 4}, 0, 1, true) == 0); // holding within 50 m
	ai::Goal route = ai::flyToGoal(10, 5, {0, 100, 0});
	route.points.push_back({0, 100, 500});
	ai::goalUrgency(route, {0, 100, -300}, 0, 1);
	ai::goalUrgency(route, {0, 100, -200}, 0, 1); // closer: kept
	CHECK(route.points.size() == 2);
	ai::goalUrgency(route, {0, 100, 300}, 0, 1); // farther than at the last look: passed
	CHECK(route.points.size() == 1 && route.newPoint);
}

// A side's knowledge of a unit (0x100a9b60, 0x100a9b90): 1 while sensed,
// then 1 - S(t / degeneration); a degeneration of 0 keeps it at 1. The
// strategy's time (0x100a0130): at once the first time, then after
// timeLimit, 1.5 timeLimit...
TEST(Bots_KnowledgeCertaintyAndStrategyTime)
{
	CHECK(ai::knowledgeCertainty(true, 100, 10) == 1);
	CHECK(near(ai::knowledgeCertainty(false, 5, 10), 1 - ai::scurve(0.5f)));
	CHECK(ai::knowledgeCertainty(false, 20, 10) == 0);
	CHECK(ai::knowledgeCertainty(false, 20, 0) == 1);
	CHECK(ai::strategyTimeUp(0, 0, 100));
	CHECK(!ai::strategyTimeUp(99, 1, 100) && ai::strategyTimeUp(100, 1, 100));
	CHECK(!ai::strategyTimeUp(149, 2, 100) && ai::strategyTimeUp(150, 2, 100));
	CHECK(!ai::strategyTimeUp(1e8f, 5, 1e9f));
}

// The rest of AIDLL's settings commands (src/Game/BotsScript.cpp): the
// bot names (a random order, the first six towards the front; the head
// goes to the back), the auto controllers' templates over their defaults
// (0x100a8ed0), the interpreter table, the scheduling.
TEST(Bots_SettingsCommands)
{
	Console console;
	game::BotSettings settings;
	game::registerBotConsoleMethods(console, settings);
	std::string out;
	for (const char* line : {"aiSettings.addBotName S. Wallberg", "aiSettings.addBotName T. Karlsson",
			 "aiSettings.setNSides 2", "aiSettings.setMaxNAutoControllers 256", "aiSettings.maxBotsIncludeHumans 0",
			 "aiSettings.setInformationGridDimension 16", "aiSettings.setVehicleClusterMapping Car Tank",
			 "aiSettings.setManDownEquipment ManDown", "aiSettings.addInterpreterEntry Tank TankMoveTo",
			 "aiSettings.addInterpreterEntry Tank Sense", "aiSettings.removeInterpreterEntry Tank Sense",
			 "autoControllerTemplate.create SentryGun", "autoControllerTemplate.fov 30",
			 "autoControllerTemplate.viewDistance 63", "autoControllerTemplate.useSiren 1",
			 "aiBotManager.setDecisionMakingInterleave 3 1", "aiBotManager.setPlannedDecisionMakingThreshold -0.25"}) {
		CHECK(console.execute(line, out) == ConsoleResult::Ok);
	}
	CHECK(settings.sides == 2 && settings.maxAutoControllers == 256 && !settings.maxBotsIncludeHumans);
	CHECK(settings.informationGridDimension == 16 && settings.clusterMapping.at("Car") == "Tank");
	CHECK(settings.manDownEquipment == "ManDown");
	CHECK(settings.interpreter.at("Tank") == std::vector<std::string> {"TankMoveTo"});
	CHECK(settings.moveInterpreter("Tank") == "TankMoveTo" && settings.moveInterpreter("Mech") == "MechMoveTo"); // the table, the shipped one
	const game::BotSettings::AutoControllerTemplate* sentry = settings.autoController("sentrygun");
	CHECK(sentry && sentry->fov == 30 && sentry->viewDistance == 63 && sentry->useSiren);
	CHECK(sentry && near(sentry->scanningSpeed, 0.03f) && sentry->accuracy == 0.5f && sentry->maxTrackingInput == 4);
	CHECK(settings.plannedInterleave == 3 && settings.unplannedInterleave == 1 && settings.plannedThreshold == 0.25);
	const std::string first = settings.nextBotName();
	const std::string second = settings.nextBotName();
	CHECK(first != second && (first == "S. Wallberg" || first == "T. Karlsson"));
	CHECK(settings.nextBotName() == first);
	CHECK(console.execute("ai.addUnspawnedBot Someone 1 x", out) == ConsoleResult::Ok && out == "-1");
}

// The scripted-bot commands on a running manager: ai.botMoveTo <radius>
// <x/y/z> <bot> takes the place of the SAI's orders until the bot is
// there (0x100284a0); ai.botSetWaypoints_Patrol walks a ring (0x10028680);
// ai.deactivateBot takes the bot out of the AI (0x10055f80).
TEST(Bots_ScriptedMoveToAndPatrol)
{
	Field field;
	Console console;
	game::BotSettings settings = scriptedSettings(console);
	game::BotManager bots(*field.world, settings);
	bots.attach(settings);
	const int bot = field.soldier(2, true, -100, 0);
	field.world->joinSquad(bot, 1);
	std::string out;
	console.execute("ai.botMoveTo 3 -100/0/50 " + std::to_string(bot), out);
	CHECK(bots.scriptedGoal(bot) != nullptr);
	game::GameWorld::PlayerInfo info;
	float closest = 1e9f;
	for (int tick = 0; tick < 30 * 20; ++tick) {
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
		field.world->playerInfo(bot, info);
		closest = std::min(closest, horizontal2(info.position - physics::Vec3 {-100, 0, 50}));
	}
	CHECK(closest < 4 * 4);
	CHECK(bots.scriptedGoal(bot) == nullptr); // done: the SAI's orders again

	console.execute("ai.botSetWaypoints_Patrol " + std::to_string(bot) + " 5 2 -100/0/30 -70/0/30", out);
	float nearA = 1e9f, nearB = 1e9f;
	int laps = 0;
	bool wasB = false;
	for (int tick = 0; tick < 30 * 40; ++tick) {
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
		field.world->playerInfo(bot, info);
		const float a = horizontal2(info.position - physics::Vec3 {-100, 0, 30});
		const float b = horizontal2(info.position - physics::Vec3 {-70, 0, 30});
		nearA = std::min(nearA, a);
		nearB = std::min(nearB, b);
		if (b < 36 && !wasB) {
			++laps;
		}
		wasB = b < 36;
	}
	CHECK(nearA < 36 && nearB < 36 && laps >= 2);
	CHECK(console.execute("ai.deactivateBot " + std::to_string(bot), out) == ConsoleResult::Ok && out == "1");
	CHECK(bots.deactivated(bot) && bots.behaviour(bot).empty());
	CHECK(console.execute("ai.getNumberOfDeactivedBots", out) == ConsoleResult::Ok && out == "1");
}

// aiStrategy.forceStrategy <name> <side> (0x1003a720): the side runs it at
// every update; an unknown name clears it.
TEST(Bots_ForceStrategy)
{
	Field field;
	Console console;
	game::BotSettings settings = scriptedSettings(console);
	std::string out;
	for (const char* line : {"aiStrategy.createStrategy attack", "aiStrategy.NumberOfAttacks 1", "aiStrategy.createStrategy hold",
			 "aiStrategy.NumberOfDefences 1", "ai.addSAIStrategy 2 attack", "ai.addSAIStrategy 2 hold"}) {
		console.execute(line, out);
	}
	game::BotManager bots(*field.world, settings);
	bots.attach(settings);
	const int bot = field.soldier(2, true, -100, 0);
	field.world->joinSquad(bot, 1);
	settle(bots, 2, field.world.get());
	CHECK(console.execute("aiStrategy.forceStrategy hold 2", out) == ConsoleResult::Ok && out == "Strategy is activated : hold");
	settle(bots, 2, field.world.get());
	CHECK(bots.strategy(2) == "hold");
	CHECK(console.execute("aiStrategy.forceStrategy hold 3", out) == ConsoleResult::Ok
		&& out.rfind("Side must be 1 or 2", 0) == 0);
	console.execute("aiStrategy.forceStrategy nothing 2", out);
	CHECK(out == "No active strategy chosen : nothing" && bots.liveSettings().strategy.forced[2].empty());
}

// A side knows an enemy soldier only once its bots saw it (the side's AI
// object of it, 0x008a2f00 -> 0x1003b900), fully while one sees it, then
// fading over the template's degeneration (0x100a9b90).
TEST(Bots_SideKnowledge)
{
	Field field;
	Console console;
	game::BotSettings settings = scriptedSettings(console);
	std::string out;
	for (const char* line : {"aiTemplate.create SoldierAi", "aiTemplate.degeneration 10"}) {
		console.execute(line, out);
	}
	for (const char* name : {"us_light_soldier", "pac_light_soldier"}) {
		field.templates.find(name)->settings()["aiTemplate"] = "SoldierAi";
	}
	game::BotManager bots(*field.world, settings);
	const int bot = field.soldier(2, true, -100, 0);
	const int enemy = field.soldier(1, false, -100, 300); // far out of sight
	settle(bots, 2, field.world.get());
	CHECK(bots.certainty(2, enemy) == 0 && bots.certainty(1, bot) == 0 && bots.certainty(2, bot) == 1);
	game::GameWorld::PlayerInfo me;
	field.world->playerInfo(bot, me);
	field.move(enemy, me.position.x + 4, me.position.z + 1); // close: seen whatever the view
	settle(bots, 1, field.world.get());
	CHECK(bots.knows(bot, enemy) && bots.certainty(2, enemy) == 1);
	field.move(enemy, -100, 400);
	settle(bots, 6, field.world.get());
	const float fading = bots.certainty(2, enemy);
	CHECK(fading > 0 && fading < 1);
	settle(bots, 10, field.world.get());
	CHECK(bots.certainty(2, enemy) == 0);
}

// The shipped AI scripts give the settings these commands keep: the bot
// names (BotNames.ai), the interpreter table and cluster mappings
// (AIBehaviours.ai), the auto controllers (AutoControllers.ai).
TEST(Bots_ShippedSettingsScripts)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	io::FileManager files;
	files.setRootPath(gameDir);
	files.addSearchPath("mods/bf2142");
	Console console {&files};
	game::BotSettings settings;
	game::registerBotConsoleMethods(console, settings);
	std::string out;
	CHECK(console.run("AI/AIBehaviours.ai", {}, out));
	CHECK(console.run("AI/AIDefault.ai", {}, out));
	CHECK(settings.botNames.size() >= 50);
	CHECK(settings.interpreter.count("Tank") && settings.interpreter.at("Tank").front() == "InfoWrapper");
	CHECK(settings.clusterMapping.count("Car") && settings.clusterMapping.at("Car") == "Tank");
	CHECK(settings.moveInterpreter("ArmedCar") == "CarMoveTo" && settings.moveInterpreter("FloatingTank") == "FloatingTankMoveTo");
	CHECK(settings.moveInterpreter("TransportHelicopter") == "HeliMoveTo");
	CHECK(settings.manDownEquipment == "ManDown" && settings.maxBehaviours == 14 && settings.sides == 2);
	const game::BotSettings::AutoControllerTemplate* uav = settings.autoController("UAVDrone");
	CHECK(uav && uav->fov == 90 && uav->viewDistance == 100 && near(uav->scanningSpeed, 0.13f) && uav->neverAttackDeployer);
	CHECK(uav && uav->onlyAttackNetworkBattlefieldObjects && uav->discoverCloakedEnemiesDistance == 8);
	const game::BotSettings::AutoControllerTemplate* cannon = settings.autoController("CP_CANNON");
	CHECK(cannon && cannon->fov == 179 && cannon->reloadOnTeamChange && cannon->maxTrackingInput == 0.5f);
	CHECK(settings.autoSpawnBots); // setAutoSpawnBots 1: the property autoSpawnBots
}

// A bot against a stationary enemy 30 m off, with the game's AI scripts'
// weapon set-up: the rifle has an aiTemplate naming its weaponTemplate and
// no ObjectTemplate.velocity (as the shipped SMGs and handguns: 600 m/s,
// the GenericFireArm template's default, 0x005c2800); the kit also carries
// a ParachuteLauncher-like item (no aiTemplate, no magazine limit, 0 m/s),
// which AIDLL has no weapon object for and never picks (0x10074ef0). At the
// default skill the AI deviation spreads the rounds by 8.4 x 0.01 rad, yet
// the enemy goes down within 30 s, each hit taking the round's damage.
TEST(Bots_KillsAStationaryEnemy)
{
	Field field;
	for (const char* name : {"eu_ar_rifle", "as_ar_rifle"}) {
		field.templates.find(name)->settings().erase("velocity");
	}
	world::ObjectTemplate* chute = field.templates.create("GenericFireArm", "test_parachute");
	chute->settings()["itemIndex"] = "9";
	chute->settings()["projectileTemplate"] = "bullet";
	chute->settings()["velocity"] = "0";
	chute->settings()["ammo.magSize"] = "-1";
	chute->settings()["ammo.nrOfMags"] = "-1";
	world::ObjectTemplate* kit = field.templates.create("Kit", "test_kit");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"test_parachute", {}, {}});
	Console console;
	game::BotSettings settings = scriptedSettings(console);
	std::string out;
	for (const char* line : {"weaponTemplate.create eu_ar_rifle", "weaponTemplate.maxRange 72",
			 "weaponTemplate.setStrength Infantry 5"}) {
		console.execute(line, out);
	}
	CHECK(settings.skill == 0.4f && settings.weapons.at("eu_ar_rifle").deviation == 14);
	game::BotManager bots(*field.world, settings);
	const int bot = field.world->addPlayer("Bot", 2, true);
	field.world->setKit(bot, "test_kit", "us_light_soldier");
	field.world->spawnSoldier(bot);
	field.move(bot, 0, 0);
	const int enemy = field.soldier(1, false, 0, 30);
	game::GameWorld::PlayerInfo target;
	field.world->playerInfo(enemy, target);
	CHECK(field.world->hitPoints(target.soldier) == 100);
	bool parachute = false, killed = false;
	float firstHit = 0;
	int tick = 0;
	for (; tick < 30 * 30 && !killed; ++tick) {
		field.move(enemy, 0, 30);
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
		game::GameWorld::PlayerInfo self, them;
		field.world->playerInfo(bot, self);
		field.world->playerInfo(enemy, them);
		parachute = parachute || self.inHandSlot == 9;
		if (them.alive && firstHit == 0 && field.world->hitPoints(them.soldier) < 100) {
			firstHit = 100 - field.world->hitPoints(them.soldier);
		}
		killed = !them.alive;
	}
	std::printf("  killed after %.1f s: %d rounds, %d hits\n", tick / 30.0f, field.fired(bot), field.hits(bot));
	CHECK(killed);
	CHECK(!parachute);
	CHECK(near(firstHit, 40)); // the bullet's damage, one hit's worth
	CHECK(field.hits(bot) >= 3 && field.fired(bot) > field.hits(bot));
}

// A seat gun's round leaves from where the bots aim it from
// (GameWorld::gunFrame: the seat's next barrel, turned with the gun and the
// hull), not from over the hull's centre.
TEST(Bots_GunFrameIsWhereTheRoundStarts)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	CarField field(gameDir);
	field.templates.find("car_firearm")->settings()["velocity"] = "100";
	field.templates.create("GenericProjectile", "bullet")->settings()["damage"] = "1";
	const uint32_t car = field.car("car", 3, 0);
	const int gunner = field.soldier("Gunner", false, 0, 0);
	field.ticks(90);
	field.board(gunner, 1);
	CHECK(field.info(gunner).vehicle == car && field.info(gunner).seat == 1);
	game::SoldierInput input;
	input.turn = 40;
	field.world->setInput(gunner, input);
	field.world->tick(1 / 30.0f);
	physics::Vec3 origin;
	physics::Mat3 hull;
	CHECK(field.world->gunFrame(car, 1, origin, hull));
	const size_t before = field.world->projectiles().size();
	input = {};
	input.fire = true;
	field.world->setInput(gunner, input);
	field.world->tick(1 / 30.0f);
	CHECK(field.world->projectiles().size() > before);
	if (field.world->projectiles().size() > before) {
		const game::Projectile& p = field.world->projectiles().back();
		CHECK(physics::lengthSquared(p.origin - origin) < 0.05f * 0.05f);
		float yaw = 0, pitch = 0;
		CHECK(field.world->gunAim(car, 1, yaw, pitch));
		// Its heading is the gun's in the hull's frame.
		const physics::Vec3 local = hull.untransform(p.velocity * (1 / std::sqrt(physics::lengthSquared(p.velocity))));
		CHECK(std::fabs(std::remainder(std::atan2(local.x, local.z) * 57.29578f - yaw, 360.0f)) < 1.0f);
	}
}

// The x3 on the AI deviation (TriggerContinously 0x1008ecd0's last
// argument to BF2142.exe 0x00892b70): a bot object that isn't ITAir or
// ITNaval and isn't primary (aiTemplate.secondary 1: the engine adaptor's
// slot 0xec is 0, vtables 0x009d5db8 / 0x009d5f30) at an ITAir target.
TEST(Bots_DeviationTripledForSecondaryAtAircraft)
{
	using game::aiDeviationFactor;
	const uint32_t ground = game::kITUnit | game::kITGround, air = game::kITAir | game::kITUnit;
	CHECK(aiDeviationFactor(ground, false, air) == 3);
	CHECK(aiDeviationFactor(ground, true, air) == 1);              // a primary object: a driver, a soldier
	CHECK(aiDeviationFactor(ground, false, ground) == 1);          // not at an aircraft
	CHECK(aiDeviationFactor(air, false, air) == 1);                // from the air
	CHECK(aiDeviationFactor(ground | game::kITNaval, false, air) == 1);
	CHECK(aiDeviationFactor(0, false, air) == 3);                  // no types (a pod's ITUnit-less template)
	Console console;
	game::BotSettings settings = scriptedSettings(console);
	std::string out;
	for (const char* line : {"aiTemplate.create AS_APC_Podcannon1", "aiTemplate.addType ITUnit", "aiTemplate.addType ITGround",
			 "aiTemplate.secondary 1", "aiTemplate.create AS_APC", "aiTemplate.addType ITGround"}) {
		console.execute(line, out);
	}
	CHECK(!settings.primary("AS_APC_Podcannon1") && settings.primary("as_apc") && settings.primary("no_such_template"));
}

// The distance kept is the fire plan's (0x100795a0), made again when the
// weapon the choice settles on changes (0x1007cf10 keeps a plan only for
// the same target and weapon): a bot that switches to the knife keeps the
// knife's range, not the rifle's.
TEST(Bots_PreferredRangeFollowsTheWeapon)
{
	game::WeaponAi knife;
	knife.type = game::WeaponAi::CloseCombat;
	knife.maxRange = 1.375f;
	knife.optimal = 0.5f;
	CHECK(near(game::preferredRange(knife, 0.4f, 0.9f, -0.3f), 0.6875f)); // optimal alone for melee
	game::WeaponAi rifle;
	rifle.maxRange = 72;
	rifle.optimal = 0.35f;
	CHECK(near(game::preferredRange(rifle, 0.4f, 0.5f, 0), 72 * 0.35f * 0.4f)); // x max(0.2, skill) x U[0.8, 1.2]
	CHECK(near(game::preferredRange(rifle, 0.1f, 0.5f, 0), 72 * 0.35f * 0.2f));
	// + 0.25 dh above only in the explosive plan (0x100795a0 local_60).
	CHECK(near(game::preferredRange(rifle, 0.4f, 0.5f, 8), (72 + 1.25f * 8) * 0.35f * 0.4f));
	CHECK(near(game::preferredRange(rifle, 0.4f, 0.5f, 8, true), (72 + 1.25f * 8) * 0.35f * 0.4f + 0.25f * 8));
	// A thrown weapon in the explosive plan at a target over 3 m up keeps
	// 5 m at least (and no 1.25 dh or 0.25 dh).
	game::WeaponAi grenade;
	grenade.maxRange = 30;
	grenade.minRange = 1;
	grenade.optimal = 0.5f;
	grenade.thrown = true;
	CHECK(near(game::fireMinRange(grenade, 4, true), 5) && near(game::fireMinRange(grenade, 4, false), 1));
	CHECK(near(game::preferredRange(grenade, 0.4f, 0.5f, 8, true), 5 + 25 * 0.5f * 0.4f));
	CHECK(near(game::fireReach(rifle, 8), 82) && near(game::fireReach(grenade, 8), 30));

	Field field;
	world::ObjectTemplate* blade = field.templates.create("GenericFireArm", "test_knife");
	blade->settings()["itemIndex"] = "1";
	blade->settings()["aiTemplate"] = "test_knife";
	world::ObjectTemplate* kit = field.templates.create("Kit", "test_kit");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"test_knife", {}, {}});
	Console console;
	game::BotSettings settings = scriptedSettings(console);
	std::string out;
	for (const char* line : {"weaponTemplate.create eu_ar_rifle", "weaponTemplate.maxRange 72",
			 "weaponTemplate.setStrength Infantry 5", "weaponTemplate.create test_knife", "weaponTemplate.weaponType CloseCombat",
			 "weaponTemplate.maxRange 1.375", "weaponTemplate.optimalRangePercentage 50", "weaponTemplate.setStrength Infantry 1"}) {
		console.execute(line, out);
	}
	game::BotManager bots(*field.world, settings);
	const int bot = field.world->addPlayer("Bot", 2, true);
	field.world->setKit(bot, "test_kit", "us_light_soldier");
	field.world->spawnSoldier(bot);
	field.move(bot, 0, 0);
	const int enemy = field.soldier(1, false, 0, 30);
	bool rifleFirst = false;
	for (int tick = 0; tick < 30 * 10 && !rifleFirst; ++tick) {
		field.move(enemy, 0, 30);
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
		rifleFirst = bots.planSlot(bot) == 3;
	}
	CHECK(rifleFirst);
	CHECK(bots.preferredRange(bot) > 5);
	// Close by, the choice takes the knife (soldier to soldier within 3 m):
	// the plan, and the distance, are made again for it.
	bool knifeNext = false;
	for (int tick = 0; tick < 30 * 5 && !knifeNext; ++tick) {
		game::GameWorld::PlayerInfo self;
		field.world->playerInfo(bot, self);
		field.move(enemy, self.position.x, self.position.z + 1.5f);
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
		knifeNext = bots.planSlot(bot) == 1;
	}
	CHECK(knifeNext);
	CHECK(bots.preferredRange(bot) <= 1.375f);
}

// Hearing (AIDLL 0x100ca280 -> 0x100ec100 -> 0x100ea820): the source's
// sphere by speed (BF2142.exe 0x008a1880), the dispatcher's reach, the
// roll's odds (a listener with a Mobile part never hears: 0x100317e0 is a
// max), the side's knowledge after a hearing (0x100a9bb0), and BBFire3d's
// unit-count scale (0x1007d6c0 against 0x100d2b30).
TEST(Bots_HearingAndUnitScale)
{
	game::AiPlugin mobile;
	mobile.maxSpeed = 5;
	mobile.soundSphereMin = 0;
	mobile.soundSphereMax = 15; // the soldiers' (Common/ai/Objects.ai)
	CHECK(near(game::soundSphereRadius(&mobile, 0), 0) && near(game::soundSphereRadius(&mobile, 2.5f), 7.5f));
	CHECK(near(game::soundSphereRadius(&mobile, 9), 15) && game::soundSphereRadius(nullptr, 3) == 0);
	game::AiPlugin defaults; // the Mobile constructor's (0x008917b0): 0 .. 30 m, 0.01 .. 0.1
	CHECK(defaults.soundSphereMin == 0 && defaults.soundSphereMax == 30 && near(defaults.hearingNear, 0.01f)
		&& near(defaults.hearingFar, 0.1f) && defaults.cullDistance == 1000);
	CHECK(game::WeaponAi().soundSphere == 50); // weaponTemplate +0x24 (0x0088a7b0)
	// The reach: the weapon's 50 m only within 3 s of taking it in hand.
	CHECK(game::hearingReach(true, 50, 10) == 50 && game::hearingReach(false, 50, 10) == 10);
	CHECK(game::hearingReach(false, 50, 0.05f) == 0);
	// The odds: a listener with no Mobile part (a gun seat) hears for sure
	// inside a sphere; one with a Mobile part never (the speed fraction is
	// at least 1).
	float p = 0;
	CHECK(game::hearingOdds(20, false, 50, 30, nullptr, 0, p) == 1 && p == 1);
	CHECK(game::hearingOdds(40, false, 50, 30, nullptr, 0, p) == 0); // outside both
	CHECK(game::hearingOdds(40, true, 50, 30, nullptr, 0, p) == 1);  // the weapon's 50 m
	CHECK(game::hearingOdds(10, true, 50, 30, &mobile, 0, p) <= 0 && near(p, 0.1f * 0.2f + 0.01f * 0.8f)); // r = 10 / 50
	CHECK(game::hearingOdds(10, true, 50, 30, &mobile, 20, p) <= 0);
	// Heard with certainty c: the last sighting set back 1 / (c deg).
	CHECK(near(game::heardLastSeen(100, 1, 15), 100 - 1 / 15.0f) && near(game::heardLastSeen(100, 0.1f, 10), 99));
	CHECK(game::heardLastSeen(100, 1, 0) == 100 && game::heardLastSeen(100, 0, 10) < -1e8f);
	CHECK(near(ai::knowledgeCertainty(false, 1 / 15.0f, 15), 1 - ai::scurve(1 / 225.0f)));
	// BBFire3d: summed battle strengths against the bot's type of 1 or less: x 0.01.
	CHECK(game::fire3dUnitScale(0) == 0.01f && game::fire3dUnitScale(1) == 0.01f && game::fire3dUnitScale(1.5f) == 1);
	// The commands: the plug-in's sphere and odds, its cull distance; the
	// weapon's sphere is weaponTemplate.soundSphereRadius (the shipped
	// scripts' setSoundSphereRadius is no command).
	Console console;
	game::BotSettings settings;
	game::registerBotConsoleMethods(console, settings);
	std::string out;
	for (const char* line : {"aiTemplatePlugIn.create Mobile M", "aiTemplatePlugIn.setSoundSphereRadius 0.0 75.0",
			 "aiTemplatePlugIn.setHearingProbability 0.01 0.3", "aiTemplatePlugIn.create Unit U",
			 "aiTemplatePlugIn.cullDistance 250", "weaponTemplate.create W", "weaponTemplate.soundSphereRadius 120"}) {
		console.execute(line, out);
	}
	CHECK(settings.aiPlugins.at("m").soundSphereMax == 75 && near(settings.aiPlugins.at("m").hearingFar, 0.3f));
	CHECK(settings.aiPlugins.at("u").cullDistance == 250 && settings.weapons.at("w").soundSphere == 120);
	console.execute("weaponTemplate.setSoundSphereRadius 30", out);
	CHECK(settings.weapons.at("w").soundSphere == 120);
}

// Vehicles are known per side (AIDLL's per-side AI objects, BF2142.exe
// 0x008a2f00): an enemy car no bot of the side has seen counts for
// nothing; seen it is certain, and 2 s after the bots lose it (0x100ee430
// counting the sensor down) its certainty decays by the template's
// degeneration from where the side last placed it (0x100a9b20).
TEST(Bots_VehicleKnowledgePerSide)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	io::FileManager files;
	files.setRootPath(gameDir);
	files.addSearchPath("mods/bf2142");
	Console console {&files};
	bindMethod(console, "fileManager.mountArchive", ConsoleAccess::Anyone,
		[&files](std::string archive, std::string mountPoint, bool) { files.mountArchive(archive, mountPoint); }, 2);
	std::string out;
	console.run("ServerArchives.con", {}, out);
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	physics::CollisionTemplateManager collisionTemplates;
	templates.registerType(1, "ControlPoint");
	templates.registerType(2, "SpawnPoint");
	templates.registerType(3, "Soldier");
	templates.registerType(7, "PlayerControlObject");
	templates.registerType(8, "EntryPoint");
	templates.registerType(9, "Engine");
	templates.registerType(10, "Spring");
	for (const char* name : {"us_light_soldier", "pac_light_soldier"}) {
		templates.create("Soldier", name)->settings()["armor.maxHitPoints"] = "100";
	}
	for (int team = 1; team <= 2; ++team) {
		world::ObjectTemplate* point = templates.create("ControlPoint", team == 1 ? "cp_pac" : "cp_eu");
		point->settings()["controlPointId"] = std::to_string(team);
		point->settings()["team"] = std::to_string(team);
		point->settings()["unableToChangeTeam"] = "1";
		objects.create(point, {team == 1 ? 100.0f : -100.0f, 0, 0});
	}
	world::ObjectTemplate* spawn = templates.create("SpawnPoint", "sp");
	objects.create(spawn, {0, 0, 0}, {0, 0, 0})->setControlPointId(2);
	collisionTemplates.create("as_fav", "Objects/Vehicles/as_fav/");
	world::ObjectTemplate* car = templates.create("PlayerControlObject", "car");
	car->settings()["hasMobilePhysics"] = "1";
	car->settings()["physicsType"] = "Mesh";
	car->settings()["collisionMesh"] = "as_fav";
	car->settings()["seatInformation"] = "car 0/0.5/0.4 0/0/0";
	car->settings()["mass"] = "1800";
	car->settings()["aiTemplate"] = "TestCar";
	car->children().push_back({"car_entry", {-1.5f, 0, 0}, {}});
	world::ObjectTemplate* engine = templates.create("Engine", "car_engine");
	engine->settings()["engineType"] = "194";
	world::ObjectTemplate* wheel = templates.create("Spring", "car_wheel");
	wheel->settings()["strength"] = "40";
	wheel->settings()["damping"] = "8";
	car->children().push_back({"car_engine", {0, -0.44f, 0}, {}});
	for (float x : {-0.95f, 0.95f}) {
		for (float z : {-1.4f, 1.6f}) {
			engine->children().push_back({"car_wheel", {x, -0.15f, z}, {}});
		}
	}
	templates.create("EntryPoint", "car_entry")->settings()["entryRadius"] = "3";
	game::BotSettings settings;
	game::registerBotConsoleMethods(console, settings);
	for (const char* line : {"aiTemplatePlugIn.create Mobile TestCar_Mobile", "aiTemplatePlugIn.maxSpeed 20",
			 "aiTemplate.create TestCar", "aiTemplate.addType ITGround", "aiTemplate.addPlugIn TestCar_Mobile",
			 "aiTemplate.degeneration 10"}) {
		console.execute(line, out);
	}
	game::GameWorld world(templates, objects);
	world.enablePhysics(files, collisionTemplates,
		{[](float, float) { return 0.0f; }, [](float, float, physics::Vec3& normal) {
			 normal = {0, 1, 0};
			 return 0.0f;
		 }});
	world.autoRespawn = false;
	world.startRound();
	world::Object* made = objects.create(car, {0, 1.2f, 400}, {0, 0, 0});
	made->setTeam(1);
	const uint32_t vehicle = made->id();
	const int bot = world.addPlayer("Bot", 2, true);
	CHECK(world.spawnSoldier(bot));
	game::GameWorld::PlayerInfo info;
	world.playerInfo(bot, info);
	world.setSoldierPosition(info.soldier, {0, 0, 0});
	game::BotManager bots(world, settings);
	const auto run = [&](float seconds) {
		for (int tick = 0; tick < static_cast<int>(seconds * 30); ++tick) {
			bots.update(1 / 30.0f);
			world.tick(1 / 30.0f);
		}
	};
	run(2);
	CHECK(bots.vehicleTeam(vehicle) == 1 && bots.vehicleCertainty(2, vehicle) == 0 && bots.vehicleCertainty(1, vehicle) == 1);
	world.playerInfo(bot, info);
	world.setSoldierPosition(info.soldier, {0, 0, 393}); // 7 m off: seen whatever the view
	run(1);
	CHECK(bots.vehicleCertainty(2, vehicle) == 1);
	world.playerInfo(bot, info);
	world.setSoldierPosition(info.soldier, {0, 0, 0});
	run(1.5f);
	CHECK(bots.vehicleCertainty(2, vehicle) == 1); // still sensed: 2 s after losing it
	run(4);
	const float fading = bots.vehicleCertainty(2, vehicle);
	CHECK(fading > 0 && fading < 1);
	run(12);
	CHECK(bots.vehicleCertainty(2, vehicle) == 0);
	// A soldier never hears (its Mobile part): the car is never "heard".
	CHECK(bots.heardVehicles(bot).empty());
}

// ai.botGiveOrder <bot> <behaviour> <modifier set> (AIDLL 0x100065e0 ->
// 0x10028dd0 -> the bot's slot 0x40, 0x10098b80): refused while the bot's
// +0x50 isn't set (no writer of it was found), an unknown behaviour or set
// before that. The fire plan's keep-to-the-order uses the goal object's
// head, so a bot without a goal never keeps to one.
TEST(Bots_GiveOrderRefused)
{
	Field field;
	Console console;
	game::BotSettings settings = scriptedSettings(console);
	settings.behaviours = {"Idle", "MoveTo", "Fire"}; // aiSettings.setBehaviour <id> <name>
	game::BotManager bots(*field.world, settings);
	const int bot = field.soldier(2, true, 0, 0);
	settle(bots, 1, field.world.get());
	CHECK(!bots.giveOrder(bot, "Fire", "StandardWeights") && bots.lastOrder(bot) == "Fire StandardWeights");
	CHECK(!bots.giveOrder(bot, "NoSuchBehaviour", "StandardWeights") && bots.lastOrder(bot) == "Fire StandardWeights");
	CHECK(!bots.giveOrder(bot, "Idle", "NoSuchSet") && bots.lastOrder(bot) == "Fire StandardWeights");
	CHECK(!bots.keepsToOrder(bot));
}

// The weapon handling (AIDLL 0x10099b70, after each execution's plan): out
// of the fire plan (bot +0x188, set by 0x100d4da0) a bot with its primary
// (c_PIWeaponSelect3) in hand presses c_PIReload while the magazine isn't
// full (rounds / magazine size, an integer division, below 0.8): the
// rifle, which has no ammo.autoReload, is topped up once the fight is over.
TEST(Bots_ReloadAfterTheFight)
{
	Field field;
	Console console;
	// A kit carrying the rifle in slot 3 (its itemIndex): the primary.
	field.templates.registerType(60, "Kit");
	field.templates.create("Kit", "EU_Assault")->children().push_back({"eu_ar_rifle", {}, {}});
	game::BotManager bots(*field.world, scriptedSettings(console));
	const int bot = field.soldier(2, true, 0, 0);
	const int enemy = field.soldier(1, false, 0, 25);
	const auto rifle = [&] {
		for (const auto& ammo : field.world->weaponAmmo(bot)) {
			if (ammo.weapon == "eu_ar_rifle") {
				return ammo;
			}
		}
		return game::GameWorld::WeaponAmmo {};
	};
	const int roundsBefore = rifle().rounds; // in the magazine and the spares
	for (int i = 0; i < 30 * 6 && field.fired(bot) < 5; ++i) {
		settle(bots, 1 / 30.0f + 1e-4f, field.world.get());
	}
	CHECK(field.fired(bot) >= 5);
	game::GameWorld::PlayerInfo info;
	field.world->playerInfo(enemy, info);
	field.world->setHitPoints(info.soldier, 0);
	field.move(enemy, 0, 3000);
	for (int i = 0; i < 30 * 8 && rifle().inMag < rifle().magSize; ++i) {
		settle(bots, 1 / 30.0f + 1e-4f, field.world.get());
	}
	std::fprintf(stderr, "  %d rounds fired; the rifle %d/%d, %d -> %d rounds in all (%s)\n", field.fired(bot), rifle().inMag,
		rifle().magSize, roundsBefore, rifle().rounds, bots.behaviour(bot).c_str());
	// Topped up: a fresh magazine in, the partial one's rounds gone with it.
	CHECK(rifle().inMag == rifle().magSize && rifle().rounds < roundsBefore - field.fired(bot));
}

// A driving bot fires its vehicle's guns (the Tank set's Fire is
// BBFireInfantery, whose plan aims with the driver's ControlInfo,
// MouseTurretAimAt on PIMouseLookX / PIMouseLookY, and triggers the gun
// as a gunner's): the turret turns at an enemy off the hull's line, the
// gun's rounds go out from the tank, and the vehicle's plan doesn't drive
// it while the target is nearer than the distance it keeps (the plan's
// preferred range, here 22.9 m: driveFirePlan's manoeuvre past 1.1 times
// it). Its turn held over a skipped frame stops at the target.
// The sight ray passes the vehicle its target rides (AIDLL 0x100ed700 hands
// the seer, the sensed object and that vehicle to the ray's filter,
// BF2142.exe 0x008988f0): a rider inside a closed hull is seen.
TEST(Bots_SeesARiderInsideItsHull)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	CarField field(gameDir);
	field.collisionTemplates.create("eu_tank", "Objects/Vehicles/EU_TANK/");
	world::ObjectTemplate* tank = field.templates.create("PlayerControlObject", "hull");
	for (const auto& [key, value] : field.templates.find("car")->settings()) {
		tank->settings()[key] = value;
	}
	tank->settings()["collisionMesh"] = "eu_tank";
	tank->settings()["seatInformation"] = "hull 0/0.2/0 0/0/0";
	tank->children().push_back({"car_entry", {-1.5f, 0, 0}, {}});
	tank->children().push_back({"car_engine", {0, -0.44f, 0}, {}});
	std::string out;
	field.console.execute("aiSettings.setViewDistance 200", out);
	const uint32_t id = field.objects.create(tank, {0, 1.2f, 9}, {180, 0, 0})->id();
	field.templates.create("Soldier", "pac_light_soldier")->settings()["armor.maxHitPoints"] = "100";
	const int enemy = field.world->addPlayer("Enemy", 1, false);
	field.world->spawnSoldier(enemy);
	field.world->setSoldierPosition(field.info(enemy).soldier, {2, 0, 9});
	const int bot = field.soldier("Bot", true, 0, 0);
	field.ticks(90);
	field.board(enemy, 0);
	CHECK(field.info(enemy).vehicle == id);
	// A ray through the hull stops at it, unless the hull is the rider's.
	// (The shipped hulls hide the rider's point from most sides in play; this
	// one leaves it open, so the bot's own check below passes either way.)
	const physics::Vec3 eye {0, 1.6f, 0}, past {0, 1.6f, 30};
	bool through = false;
	CHECK(!field.world->lineOfSight(eye, past, 0, through));
	CHECK(field.world->lineOfSight(eye, past, 0, through, id));
	game::BotManager bots(*field.world, field.settings);
	bool knew = false;
	for (int tick = 0; tick < 30 * 15 && !knew; ++tick) {
		field.ticks(1, &bots);
		knew = bots.knows(bot, enemy);
	}
	CHECK(knew);
}

TEST(Bots_DriverAimsAndFiresTheTurret)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	CarField field(gameDir);
	field.templates.create("GenericProjectile", "bullet")->settings()["damage"] = "1";
	world::ObjectTemplate* tank = field.templates.create("PlayerControlObject", "tank");
	for (const auto& [key, value] : field.templates.find("car")->settings()) {
		tank->settings()[key] = value;
	}
	tank->settings()["seatInformation"] = "tank 0/0.5/0.4 0/0/0";
	tank->settings()["aiTemplate"] = "TestTank";
	tank->children().push_back({"car_entry", {-1.5f, 0, 0}, {}});
	tank->children().push_back({"car_engine", {0, -0.44f, 0}, {}});
	tank->children().push_back({"tank_turret", {0, 0.9f, 0}, {}});
	world::ObjectTemplate* turret = field.templates.create("RotationalBundle", "tank_turret");
	turret->settings()["inputToYaw"] = "PIMouseLookX";
	turret->children().push_back({"tank_barrel", {0, 0.2f, 0.5f}, {}});
	world::ObjectTemplate* barrel = field.templates.create("RotationalBundle", "tank_barrel");
	barrel->settings()["inputToPitch"] = "PIMouseLookY";
	barrel->settings()["minRotation"] = "0/-20/0";
	barrel->settings()["maxRotation"] = "0/10/0";
	barrel->children().push_back({"tank_gun", {0, 0, 1}, {}});
	world::ObjectTemplate* gun = field.templates.create("GenericFireArm", "tank_gun");
	gun->settings()["projectileTemplate"] = "bullet";
	gun->settings()["velocity"] = "300";
	gun->settings()["aiTemplate"] = "tank_gun";
	gun->settings()["fire.roundsPerMinute"] = "120";
	std::string out;
	for (const char* line : {"aiTemplatePlugIn.create Mobile TestTank_Mobile", "aiTemplatePlugIn.maxSpeed 12",
			 "aiTemplatePlugIn.create Unit TestTank_Unit", "aiTemplatePlugIn.equipmentTypeName Tank",
			 "aiTemplate.create TestTank", "aiTemplate.addType ITGround", "aiTemplate.addPlugIn TestTank_Mobile",
			 "aiTemplate.addPlugIn TestTank_Unit", "weaponTemplate.create tank_gun", "weaponTemplate.setStrength Infantry 5",
			 "weaponTemplate.maxRange 150", "weaponTemplate.weaponType FireArm",
			 "weaponTemplate.allowedDeviation 2", "aiSettings.setBehaviourModifier Fire 7.5",
			 "aiSettings.createBehaviourModifiers UnitWeights", "aiSettings.setBehaviourModifier Idle 1.0",
			 "aiSettings.setBehaviourModifier Fire 1.0",
			 "aiSettings.setVehicleBehaviour Tank Idle BBIdle BBPIdle2d 5 UCUnion UnitWeights",
			 "aiSettings.setVehicleBehaviour Tank Fire BBFireInfantery BBPFireInfantery 4 UCUnion UnitWeights",
			 "aiSettings.setVehicleDefaultBehaviour Tank Idle", "aiSettings.setViewDistance 200"}) {
		field.console.execute(line, out);
	}
	const uint32_t id = field.objects.create(tank, {3, 1.2f, 0}, {0, 0, 0})->id();
	const int bot = field.soldier("Bot", true, 0, 0);
	field.ticks(90);
	field.board(bot, 0);
	CHECK(field.info(bot).vehicle == id && field.info(bot).seat == 0);
	CHECK(field.world->seatTurnsGun(id, 0));
	// An enemy 15 m off, 35 degrees right of the hull's line.
	field.templates.create("Soldier", "pac_light_soldier")->settings()["armor.maxHitPoints"] = "100";
	const int enemy = field.world->addPlayer("Enemy", 1, false);
	field.world->spawnSoldier(enemy);
	const float a = 35 * 3.14159265f / 180;
	const physics::Vec3 at = field.info(bot).position;
	field.world->setSoldierPosition(field.info(enemy).soldier, {at.x + 15 * std::sin(a), 0, at.z + 15 * std::cos(a)});
	game::BotManager bots(*field.world, field.settings);
	const physics::Vec3 start = field.info(bot).position;
	size_t fromTank = 0;
	for (int tick = 0; tick < 30 * 8; ++tick) {
		const size_t before = field.world->projectiles().size();
		field.ticks(1, &bots);
		for (size_t i = before; i < field.world->projectiles().size(); ++i) {
			fromTank += field.world->projectiles()[i].shooter == id;
		}
	}
	float yaw = 0, pitch = 0;
	CHECK(field.world->gunAim(id, 0, yaw, pitch));
	const float hull = field.objects.find(id)->rotation().x;
	const physics::Vec3 now = field.info(bot).position;
	std::printf("  behaviour %s, knows %d, fire urgency %.2f, enemy alive %d\n", bots.behaviour(bot).c_str(),
		bots.knows(bot, enemy), bots.lastUrgency(bot, "Fire"), field.info(enemy).alive);
	std::printf("  the driver bot's turret at %.1f off the hull (the enemy %.1f), %zu rounds from the tank, moved %.1f m\n",
		yaw, std::remainder(35 - hull, 360.0f), fromTank, std::sqrt(physics::lengthSquared(now - start)));
	CHECK(fromTank >= 2);
	CHECK(std::fabs(std::remainder(yaw + hull - 35, 360.0f)) < 8);
	CHECK(physics::lengthSquared(now - start) < 3.0f * 3.0f);
	// Farther than it keeps (30 m, 35 degrees the other side): the plan
	// drives at it while the gun aims. A moving driver's input is held over
	// its skipped frames, the gun's turn too, which stops at the target: the
	// turret settles on it rather than swinging past it each frame.
	const float b = (hull - 35) * 3.14159265f / 180;
	field.world->setSoldierPosition(field.info(enemy).soldier, {now.x + 30 * std::sin(b), 0, now.z + 30 * std::cos(b)});
	float worst = 0;
	for (int tick = 0; tick < 30 * 6; ++tick) {
		field.ticks(1, &bots);
		const physics::Vec3 d = field.info(enemy).position - field.info(bot).position;
		if (tick >= 30 * 2 && field.world->gunAim(id, 0, yaw, pitch)) {
			const float bearing = std::atan2(d.x, d.z) * 180 / 3.14159265f;
			worst = std::max(worst, std::fabs(std::remainder(yaw + field.objects.find(id)->rotation().x - bearing, 360.0f)));
		}
	}
	const physics::Vec3 driven = field.info(bot).position;
	std::printf("  driven %.1f m at the far enemy; the turret's worst error after 2 s %.1f degrees\n",
		std::sqrt(physics::lengthSquared(driven - now)), worst);
	CHECK(physics::lengthSquared(driven - now) > 3.0f * 3.0f);
	CHECK(worst < 8);
}

// A seat whose yaw bundle moves (maxSpeed, acceleration) turns on a bot's
// PIMouseLookX as on a person's: AIDLL's aim writes its controller's
// output, clamped to 3 x skill + 1 and to 4 (0x100e5820), into the
// ControlInfo, and the bundle (0x00565180 -> 0x00563bd0, no AI case)
// runs at input x maxSpeed, reached at acceleration. Here 25 degrees a
// second a unit at 500 a second, a second (eu_tank's turret): the turret
// starts turning at most 500 / 30 / 30 degrees in its first tick (no jump
// to the aim's degrees), turns no faster than the limit's units, and
// settles on the enemy.
TEST(Bots_GunnerDrivesItsYawBundleByItsLookInput)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	CarField field(gameDir);
	field.templates.create("GenericProjectile", "bullet")->settings()["damage"] = "1";
	world::ObjectTemplate* tank = field.templates.create("PlayerControlObject", "tank");
	for (const auto& [key, value] : field.templates.find("car")->settings()) {
		tank->settings()[key] = value;
	}
	tank->settings()["seatInformation"] = "tank 0/0.5/0.4 0/0/0";
	tank->settings()["aiTemplate"] = "TestTank";
	tank->children().push_back({"car_entry", {-1.5f, 0, 0}, {}});
	tank->children().push_back({"car_engine", {0, -0.44f, 0}, {}});
	tank->children().push_back({"tank_turret", {0, 0.9f, 0}, {}});
	world::ObjectTemplate* turret = field.templates.create("RotationalBundle", "tank_turret");
	turret->settings()["inputToYaw"] = "PIMouseLookX";
	turret->settings()["maxSpeed"] = "25/0/0";
	turret->settings()["acceleration"] = "500/0/0";
	turret->children().push_back({"tank_barrel", {0, 0.2f, 0.5f}, {}});
	world::ObjectTemplate* barrel = field.templates.create("RotationalBundle", "tank_barrel");
	barrel->settings()["inputToPitch"] = "PIMouseLookY";
	barrel->settings()["minRotation"] = "0/-20/0";
	barrel->settings()["maxRotation"] = "0/10/0";
	barrel->children().push_back({"tank_gun", {0, 0, 1}, {}});
	world::ObjectTemplate* gun = field.templates.create("GenericFireArm", "tank_gun");
	gun->settings()["projectileTemplate"] = "bullet";
	gun->settings()["velocity"] = "300";
	gun->settings()["aiTemplate"] = "tank_gun";
	gun->settings()["fire.roundsPerMinute"] = "120";
	std::string out;
	for (const char* line : {"aiTemplatePlugIn.create Mobile TestTank_Mobile", "aiTemplatePlugIn.maxSpeed 12",
			 "aiTemplatePlugIn.create Unit TestTank_Unit", "aiTemplatePlugIn.equipmentTypeName Tank",
			 "aiTemplate.create TestTank", "aiTemplate.addType ITGround", "aiTemplate.addPlugIn TestTank_Mobile",
			 "aiTemplate.addPlugIn TestTank_Unit", "weaponTemplate.create tank_gun", "weaponTemplate.setStrength Infantry 5",
			 "weaponTemplate.maxRange 150", "weaponTemplate.weaponType FireArm",
			 "weaponTemplate.allowedDeviation 2", "aiSettings.setBehaviourModifier Fire 7.5",
			 "aiSettings.createBehaviourModifiers UnitWeights", "aiSettings.setBehaviourModifier Idle 1.0",
			 "aiSettings.setBehaviourModifier Fire 1.0",
			 "aiSettings.setVehicleBehaviour Tank Idle BBIdle BBPIdle2d 5 UCUnion UnitWeights",
			 "aiSettings.setVehicleBehaviour Tank Fire BBFireInfantery BBPFireInfantery 4 UCUnion UnitWeights",
			 "aiSettings.setVehicleDefaultBehaviour Tank Idle", "aiSettings.setViewDistance 200"}) {
		field.console.execute(line, out);
	}
	const uint32_t id = field.objects.create(tank, {3, 1.2f, 0}, {0, 0, 0})->id();
	const int bot = field.soldier("Bot", true, 0, 0);
	field.ticks(90);
	field.board(bot, 0);
	CHECK(field.info(bot).vehicle == id && field.info(bot).seat == 0);
	field.templates.create("Soldier", "pac_light_soldier")->settings()["armor.maxHitPoints"] = "100";
	const int enemy = field.world->addPlayer("Enemy", 1, false);
	field.world->spawnSoldier(enemy);
	const float a = 35 * 3.14159265f / 180;
	const physics::Vec3 at = field.info(bot).position;
	field.world->setSoldierPosition(field.info(enemy).soldier, {at.x + 15 * std::sin(a), 0, at.z + 15 * std::cos(a)});
	game::BotManager bots(*field.world, field.settings);
	float yaw = 0, pitch = 0, last = 0, fastest = 0, first = 0;
	CHECK(field.world->gunAim(id, 0, last, pitch));
	for (int tick = 0; tick < 30 * 8; ++tick) {
		field.ticks(1, &bots);
		if (field.world->gunAim(id, 0, yaw, pitch)) {
			const float step = std::fabs(std::remainder(yaw - last, 360.0f));
			fastest = std::max(fastest, step);
			if (first == 0) {
				first = step;
			}
			last = yaw;
		}
	}
	const float hull = field.objects.find(id)->rotation().x;
	const float limit = 3 * field.settings.skill + 1;
	std::printf("  the bundled turret at %.1f off the hull (the enemy %.1f); its first tick %.3f, fastest %.2f degrees (the limit's %.2f)\n",
		yaw, std::remainder(35 - hull, 360.0f), first, fastest, limit * 25 / 30.0f);
	CHECK(first > 0 && first <= 500 / 900.0f + 1e-3f);
	CHECK(fastest <= limit * 25 / 30.0f + 0.01f);
	CHECK(std::fabs(std::remainder(yaw + hull - 35, 360.0f)) < 8);
}

// A seat gun's strength and range are its aiTemplate's weaponTemplate's, whatever the firearm's own name (the
// shipped guns mostly differ: as_fav_Gun -> AS_FAV_MachineGun), and strength 0 is no weapon for that target
// (AIDLL 0x100768af..0x10076a08 for the target, 0x10075450..0x1007546b for the weapon). Only without any AI
// scripts does a seat gun count as strength 1 out to 100 m.
TEST(Bots_SeatGunStrengthComesFromItsAiTemplate)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	struct Result {
		bool targeted = false;
		int gunShots = 0, cannonShots = 0;
	};
	// A bot in a tank whose gun (Infantry 5, HeavyArmour 0, 60 m) names `ai`, eight seconds against an enemy ahead:
	// on foot, or driving a HeavyArmour vehicle. `cannon`: also a HeavyArmour 2 gun on the alternate fire.
	const auto run = [&](const char* ai, bool heavy, float distance, bool scripts = true, bool cannon = false) {
		CarField field(gameDir);
		field.templates.create("GenericProjectile", "bullet")->settings()["damage"] = "0";
		field.templates.create("Soldier", "pac_light_soldier")->settings()["armor.maxHitPoints"] = "100";
		field.addCar("heavy", "heavy_gun");
		field.templates.find("heavy")->settings()["aiTemplate"] = "TestHeavy";
		world::ObjectTemplate* tank = field.templates.create("PlayerControlObject", "tank");
		for (const auto& [key, value] : field.templates.find("car")->settings()) {
			tank->settings()[key] = value;
		}
		tank->settings()["seatInformation"] = "tank 0/0.5/0.4 0/0/0";
		tank->settings()["aiTemplate"] = "TestTank";
		tank->children().push_back({"car_entry", {-1.5f, 0, 0}, {}});
		tank->children().push_back({"car_engine", {0, -0.44f, 0}, {}});
		tank->children().push_back({"tank_turret", {0, 0.9f, 0}, {}});
		world::ObjectTemplate* turret = field.templates.create("RotationalBundle", "tank_turret");
		turret->settings()["inputToYaw"] = "PIMouseLookX";
		turret->children().push_back({"tank_barrel", {0, 0.2f, 0.5f}, {}});
		world::ObjectTemplate* barrel = field.templates.create("RotationalBundle", "tank_barrel");
		barrel->settings()["inputToPitch"] = "PIMouseLookY";
		barrel->settings()["minRotation"] = "0/-20/0";
		barrel->settings()["maxRotation"] = "0/10/0";
		const auto addGun = [&](const char* name, const char* aiTemplate, const char* input) {
			barrel->children().push_back({name, {0, 0, 1}, {}});
			world::ObjectTemplate* gun = field.templates.create("GenericFireArm", name);
			gun->settings()["projectileTemplate"] = "bullet";
			gun->settings()["velocity"] = "300";
			gun->settings()["aiTemplate"] = aiTemplate;
			gun->settings()["fire.fireInput"] = input;
			gun->settings()["fire.roundsPerMinute"] = "120";
			gun->settings()["ammo.magSize"] = "100";
			gun->settings()["ammo.nrOfMags"] = "1";
		};
		addGun("tank_gun", ai, "PIFire");
		if (cannon) {
			addGun("tank_cannon", "TestCannon", "PIAltFire");
		}
		std::string out;
		for (const char* line : {"aiTemplatePlugIn.create Physical TestHeavy_Physical", "aiTemplatePlugIn.setStrType HeavyArmour",
				 "aiTemplate.create TestHeavy", "aiTemplate.addType ITGround", "aiTemplate.addPlugIn TestCar_Mobile",
				 "aiTemplate.addPlugIn TestHeavy_Physical", "aiTemplatePlugIn.create Mobile TestTank_Mobile",
				 "aiTemplatePlugIn.maxSpeed 12", "aiTemplatePlugIn.create Unit TestTank_Unit",
				 "aiTemplatePlugIn.equipmentTypeName Tank", "aiTemplate.create TestTank", "aiTemplate.addType ITGround",
				 "aiTemplate.addPlugIn TestTank_Mobile", "aiTemplate.addPlugIn TestTank_Unit",
				 "weaponTemplate.create TestMachineGun", "weaponTemplate.setStrength Infantry 5",
				 "weaponTemplate.setStrength HeavyArmour 0", "weaponTemplate.maxRange 60", "weaponTemplate.allowedDeviation 2",
				 "weaponTemplate.create TestCannon", "weaponTemplate.setStrength HeavyArmour 2", "weaponTemplate.minRange 45",
				 "weaponTemplate.maxRange 150", "weaponTemplate.allowedDeviation 2", "aiSettings.setBehaviourModifier Fire 7.5",
				 "aiSettings.createBehaviourModifiers UnitWeights", "aiSettings.setBehaviourModifier Idle 1.0",
				 "aiSettings.setBehaviourModifier Fire 1.0",
				 "aiSettings.setVehicleBehaviour Tank Idle BBIdle BBPIdle2d 5 UCUnion UnitWeights",
				 "aiSettings.setVehicleBehaviour Tank Fire BBFireInfantery BBPFireInfantery 4 UCUnion UnitWeights",
				 "aiSettings.setVehicleDefaultBehaviour Tank Idle", "aiSettings.setViewDistance 200"}) {
			field.console.execute(line, out);
		}
		if (std::string(ai) == "tank_gun") {
			field.settings.weapons["tank_gun"] = field.settings.weapon("TestMachineGun");
		}
		if (!scripts) {
			field.settings.weapons.clear();
		}
		const uint32_t id = field.objects.create(tank, {3, 1.2f, 0}, {0, 0, 0})->id();
		const int bot = field.soldier("Bot", true, 0, 0);
		field.ticks(90);
		field.board(bot, 0);
		CHECK(field.info(bot).vehicle == id && field.info(bot).seat == 0);
		const int enemy = field.world->addPlayer("Enemy", 1, false);
		field.world->spawnSoldier(enemy);
		const physics::Vec3 at = field.info(bot).position + physics::Vec3 {0, 0, distance};
		if (heavy) {
			const uint32_t target = field.car("heavy", at.x, at.z);
			field.ticks(60);
			field.world->setSoldierPosition(field.info(enemy).soldier, {at.x - 3, 0, at.z});
			field.board(enemy, 0);
			CHECK(field.info(enemy).vehicle == target);
		} else {
			field.world->setSoldierPosition(field.info(enemy).soldier, {at.x, 0, at.z});
		}
		game::BotManager bots(*field.world, field.settings);
		Result result;
		for (int tick = 0; tick < 30 * 8; ++tick) {
			field.ticks(1, &bots);
			result.targeted = result.targeted || bots.target(bot) == enemy;
		}
		const auto shots = [&](int index) {
			const game::FireArm* gun = field.world->seatFireArm(id, 0, index);
			return gun ? 100 - gun->roundsInAll() : 0;
		};
		result.gunShots = shots(0);
		result.cannonShots = cannon ? shots(1) : 0;
		std::printf("  %s, %s at %.0f m%s%s: targeted %d, gun %d, cannon %d\n", ai, heavy ? "heavy" : "infantry", distance,
			scripts ? "" : ", no scripts", cannon ? ", with a cannon" : "", result.targeted, result.gunShots, result.cannonShots);
		return result;
	};
	for (const char* ai : {"TestMachineGun", "tank_gun"}) { // another name than the firearm's, and the same
		const Result heavy = run(ai, true, 20);
		CHECK(!heavy.targeted && heavy.gunShots == 0);
		const Result infantry = run(ai, false, 20);
		CHECK(infantry.targeted && infantry.gunShots > 0);
		CHECK(!run(ai, false, 85).targeted); // past 1.2 x its 60 m, inside the stand-in's 100
	}
	// The weapon choice too: the cannon scores 0.02 inside its minRange, the machine gun nothing.
	const Result both = run("TestMachineGun", true, 20, true, true);
	CHECK(both.targeted && both.gunShots == 0);
	const Result inReach = run("TestMachineGun", true, 50, true, true);
	CHECK(inReach.cannonShots > 0 && inReach.gunShots == 0);
	// An aiTemplate no script made: no weapon (0x100768b7). No scripts at all: the stand-in.
	CHECK(!run("TestMissing", false, 20).targeted);
	const Result bare = run("TestMissing", true, 20, false);
	CHECK(bare.targeted && bare.gunShots > 0);
}

// The vehicle plan's move (0x100795a0: If NOT ObjectDistance [minRange,
// 1.1 D] then MoveToObjectFinding 0x100cff90): a target nearer than the
// move's near limit min(1.1 minRange, D) sends the driver off to a spot
// ahead of the target (0x100d00e0: its forward, the first of three spots
// clear) rather than at it.
TEST(Bots_DriverBacksOffInsideMinRange)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	CarField field(gameDir);
	field.templates.create("GenericProjectile", "bullet")->settings()["damage"] = "1";
	world::ObjectTemplate* tank = field.templates.create("PlayerControlObject", "tank");
	for (const auto& [key, value] : field.templates.find("car")->settings()) {
		tank->settings()[key] = value;
	}
	tank->settings()["seatInformation"] = "tank 0/0.5/0.4 0/0/0";
	tank->settings()["aiTemplate"] = "TestTank";
	tank->children().push_back({"car_entry", {-1.5f, 0, 0}, {}});
	tank->children().push_back({"car_engine", {0, -0.44f, 0}, {}});
	tank->children().push_back({"tank_turret", {0, 0.9f, 0}, {}});
	world::ObjectTemplate* turret = field.templates.create("RotationalBundle", "tank_turret");
	turret->settings()["inputToYaw"] = "PIMouseLookX";
	turret->children().push_back({"tank_barrel", {0, 0.2f, 0.5f}, {}});
	world::ObjectTemplate* barrel = field.templates.create("RotationalBundle", "tank_barrel");
	barrel->settings()["inputToPitch"] = "PIMouseLookY";
	barrel->settings()["minRotation"] = "0/-20/0";
	barrel->settings()["maxRotation"] = "0/10/0";
	barrel->children().push_back({"tank_gun", {0, 0, 1}, {}});
	world::ObjectTemplate* gun = field.templates.create("GenericFireArm", "tank_gun");
	gun->settings()["projectileTemplate"] = "bullet";
	gun->settings()["velocity"] = "300";
	gun->settings()["aiTemplate"] = "tank_gun";
	gun->settings()["fire.roundsPerMinute"] = "120";
	std::string out;
	for (const char* line : {"aiTemplatePlugIn.create Mobile TestTank_Mobile", "aiTemplatePlugIn.maxSpeed 12",
			 "aiTemplatePlugIn.create Unit TestTank_Unit", "aiTemplatePlugIn.equipmentTypeName Tank",
			 "aiTemplate.create TestTank", "aiTemplate.addType ITGround", "aiTemplate.addPlugIn TestTank_Mobile",
			 "aiTemplate.addPlugIn TestTank_Unit", "weaponTemplate.create tank_gun", "weaponTemplate.setStrength Infantry 5",
			 "weaponTemplate.maxRange 150", "weaponTemplate.minRange 25", "weaponTemplate.weaponType FireArm",
			 "weaponTemplate.allowedDeviation 2", "aiSettings.setBehaviourModifier Fire 7.5",
			 "aiSettings.createBehaviourModifiers UnitWeights", "aiSettings.setBehaviourModifier Idle 1.0",
			 "aiSettings.setBehaviourModifier Fire 1.0",
			 "aiSettings.setVehicleBehaviour Tank Idle BBIdle BBPIdle2d 5 UCUnion UnitWeights",
			 "aiSettings.setVehicleBehaviour Tank Fire BBFireInfantery BBPFireInfantery 4 UCUnion UnitWeights",
			 "aiSettings.setVehicleDefaultBehaviour Tank Idle", "aiSettings.setViewDistance 200"}) {
		field.console.execute(line, out);
	}
	const uint32_t id = field.objects.create(tank, {3, 1.2f, 0}, {0, 0, 0})->id();
	const int bot = field.soldier("Bot", true, 0, 0);
	field.ticks(90);
	field.board(bot, 0);
	CHECK(field.info(bot).vehicle == id && field.info(bot).seat == 0);
	CHECK(field.world->seatTurnsGun(id, 0));
	// An enemy 8 m off, 35 degrees right, facing +z (yaw 0): inside
	// minRange. The spot is ~30 m ahead of the enemy; the tank drives there.
	field.templates.create("Soldier", "pac_light_soldier")->settings()["armor.maxHitPoints"] = "100";
	const int enemy = field.world->addPlayer("Enemy", 1, false);
	field.world->spawnSoldier(enemy);
	const physics::Vec3 at = field.info(bot).position;
	field.world->setSoldierPosition(field.info(enemy).soldier, {at.x + 8 * std::sin(0.6108652f), 0, at.z + 8 * std::cos(0.6108652f)});
	game::BotManager bots(*field.world, field.settings);
	const physics::Vec3 start = field.info(bot).position;
	size_t fromTank = 0;
	for (int tick = 0; tick < 30 * 30; ++tick) {
		const size_t before = field.world->projectiles().size();
		field.ticks(1, &bots);
		for (size_t i = before; i < field.world->projectiles().size(); ++i) {
			fromTank += field.world->projectiles()[i].shooter == id;
		}
	}
	const physics::Vec3 enemyAt = field.info(enemy).position;
	const physics::Vec3 spot = game::backOffSpot(enemyAt, {0, 0, 1}, 25 * 1.1f, bots.preferredRange(bot), [](const physics::Vec3&) { return true; });
	const float before = std::sqrt(horizontal2(start - spot)), after = std::sqrt(horizontal2(field.info(bot).position - spot));
	std::printf("  the driver %.1f m from its back-off spot (%.1f m ahead of an enemy inside minRange 25), then %.1f m\n", before,
		std::sqrt(horizontal2(spot - enemyAt)), after);
	CHECK(after < before - 2);
	// The spot: 1.1 minRange + min(10, 0.2 (D - 1.1 minRange)) along the
	// target's forward, else its right, else its left.
	const physics::Vec3 o {10, 0, 10};
	const auto same = [](const physics::Vec3& a, const physics::Vec3& b) { return std::fabs(a.x - b.x) < 1e-3f && std::fabs(a.z - b.z) < 1e-3f; };
	CHECK(same(game::backOffSpot(o, {0, 0, 2}, 20, 30, [](const physics::Vec3&) { return true; }), {10, 0, 32}));
	CHECK(same(game::backOffSpot(o, {0, 0, 1}, 20, 200, [](const physics::Vec3&) { return true; }), {10, 0, 40}));
	CHECK(same(game::backOffSpot(o, {1, 0, 0}, 20, 30, [](const physics::Vec3& p) { return p.x < 15; }), {10, 0, -12}));
}

// BBRevive leaves out a body in deep water (0x10082760): under 0.5 m over
// the surface where it is more than 0.75 m deep.
TEST(Bots_ReviveSkipsDrownedBodies)
{
	CHECK(game::bodyUnderWater(-1.5f, 0, -2));   // lying 2 m deep
	CHECK(!game::bodyUnderWater(0.5f, 0, -2));   // on a deck 0.5 m over it
	CHECK(!game::bodyUnderWater(-0.5f, 0, -0.7f)); // a shallow ford
	CHECK(game::bodyUnderWater(0.4f, 0, -0.8f));
}

// The assist behaviours' upright test (0x10070200 / 0x10071a10 /
// 0x10073360): the target's up within 45 degrees of the terrain's normal.
TEST(Bots_AssistTargetsStandUpright)
{
	const auto unit = [](const physics::Vec3& v) { return v * (1 / std::sqrt(physics::lengthSquared(v))); };
	CHECK(game::uprightOnGround({0, 1, 0}, {0, 1, 0}));
	CHECK(game::uprightOnGround({0, 1, 0}, unit({0, 1, 0.99f}))); // a 44.7-degree slope
	CHECK(!game::uprightOnGround({0, 1, 0}, unit({0, 1, 1.02f}))); // past 45 degrees
	CHECK(!game::uprightOnGround({1, 0, 0}, {0, 1, 0}));  // a vehicle on its side
	CHECK(!game::uprightOnGround({0, -1, 0}, {0, 1, 0})); // on its roof
}

// BBChange's room ahead of a fixed-wing seat (0x1006c3e0, 0x100ff690):
// +-0.6 of the width and height, from 0.6 lengths behind to 12 ahead, level
// on the heading; a sphere counts by its radius.
TEST(Bots_FixedWingSeatNeedsRoomAhead)
{
	const physics::Vec3 o {0, 0, 0}, ahead {0, 0.5f, 1}; // nose up: the box stays level
	CHECK(game::sphereInRoomBox(o, ahead, 10, 4, 20, {0, 0, 239}, 0));
	CHECK(!game::sphereInRoomBox(o, ahead, 10, 4, 20, {0, 0, 241}, 0));
	CHECK(game::sphereInRoomBox(o, ahead, 10, 4, 20, {0, 0, 241}, 2));
	CHECK(game::sphereInRoomBox(o, ahead, 10, 4, 20, {0, 0, -11.9f}, 0));
	CHECK(!game::sphereInRoomBox(o, ahead, 10, 4, 20, {0, 0, -12.1f}, 0));
	CHECK(!game::sphereInRoomBox(o, ahead, 10, 4, 20, {6.1f, 0, 50}, 0));
	CHECK(!game::sphereInRoomBox(o, ahead, 10, 4, 20, {0, 2.5f, 50}, 0));
	// Turned to +x: the box runs along x.
	CHECK(game::sphereInRoomBox(o, {1, 0, 0}, 10, 4, 20, {200, 0, 0}, 0));
	CHECK(!game::sphereInRoomBox(o, {1, 0, 0}, 10, 4, 20, {0, 0, 200}, 0));
}

// The AI's clock seed (0x100309a0 with the word 0): the game clock's
// seconds x 1e6, rounded, the low 32 bits; the tests' word repeats.
TEST(Bots_SeedFromTheClock)
{
	CHECK(game::clockSeedWord(0) == 0);
	CHECK(game::clockSeedWord(1.5) == 1500000u);
	CHECK(game::clockSeedWord(0.0000004) == 0 && game::clockSeedWord(0.0000006) == 1);
	CHECK(game::clockSeedWord(5000.0) == static_cast<uint32_t>(5000000000ull)); // past 2^32: the low word
	CHECK(game::botRandomSeed(false) == game::botRandomSeed(false));
}

// BF2142_BOT_SEED (Bots.cpp, BotManager's constructor) starts the bots' own
// draws elsewhere: the same seed plays the same round twice over, tick for
// tick; another seed plays a different one.
TEST(Bots_SeedRepeatsTheRound)
{
	auto setSeed = [](const char* seed) {
#ifdef _WIN32
		_putenv_s("BF2142_BOT_SEED", seed);
#else
		setenv("BF2142_BOT_SEED", seed, 1);
#endif
	};
	// Bots_KillsAStationaryEnemy's fight, two bots against a soldier who
	// stands 30 m off: their moves, looks, rounds and hits each tick.
	auto play = [&](const char* seed) {
		setSeed(seed);
		Field field;
		world::ObjectTemplate* kit = field.templates.create("Kit", "test_kit");
		kit->children().push_back({"eu_ar_rifle", {}, {}});
		Console console;
		game::BotSettings settings = scriptedSettings(console);
		std::string out;
		for (const char* line : {"weaponTemplate.create eu_ar_rifle", "weaponTemplate.maxRange 72",
				 "weaponTemplate.setStrength Infantry 5"}) {
			console.execute(line, out);
		}
		game::BotManager bots(*field.world, settings);
		std::vector<int> ids;
		for (const float x : {-3.0f, 3.0f}) {
			const int id = field.world->addPlayer("Bot", 2, true);
			field.world->setKit(id, "test_kit", "us_light_soldier");
			field.world->spawnSoldier(id);
			field.move(id, x, 0);
			ids.push_back(id);
		}
		const int enemy = field.soldier(1, false, 0, 30);
		std::vector<float> trace;
		for (int tick = 0; tick < 10 * 30; ++tick) {
			field.move(enemy, 0, 30);
			bots.update(1 / 30.0f);
			field.world->tick(1 / 30.0f);
			for (const int id : ids) {
				game::GameWorld::PlayerInfo info;
				field.world->playerInfo(id, info);
				trace.push_back(info.position.x);
				trace.push_back(info.position.z);
				trace.push_back(info.yaw);
				trace.push_back(static_cast<float>(field.fired(id)));
				trace.push_back(static_cast<float>(field.hits(id)));
			}
			game::GameWorld::PlayerInfo them;
			field.world->playerInfo(enemy, them);
			trace.push_back(them.alive ? field.world->hitPoints(them.soldier) : -1.0f);
		}
		setSeed(""); // empty: the default sequence
		return trace;
	};
	const std::vector<float> first = play("7"), again = play("7"), other = play("8");
	CHECK(first.size() == again.size());
	CHECK(first == again);
	CHECK(first != other);
	// Something happened: rounds were fired.
	CHECK(first.size() > 11 && (first[first.size() - 8] > 0 || first[first.size() - 3] > 0));
}

// The SAI's status rule for an area without a control point (0x1005f210):
// a side's units alone take it when it is takeable for that side, the
// enemy's alone make it hostile when takeable for them; mixed or empty
// keeps the last status.
TEST(Bots_BoxAreaStatusRule)
{
	using ai::AreaStatus;
	CHECK(ai::boxAreaStatus(AreaStatus::Neutral, 2, 0, true, true) == AreaStatus::Owned);
	CHECK(ai::boxAreaStatus(AreaStatus::Neutral, 2, 0, false, true) == AreaStatus::Neutral);
	CHECK(ai::boxAreaStatus(AreaStatus::Owned, 0, 1, true, true) == AreaStatus::Hostile);
	CHECK(ai::boxAreaStatus(AreaStatus::Owned, 0, 1, true, false) == AreaStatus::Owned);
	CHECK(ai::boxAreaStatus(AreaStatus::Hostile, 1, 1, true, true) == AreaStatus::Hostile);
	CHECK(ai::boxAreaStatus(AreaStatus::Owned, 0, 0, true, true) == AreaStatus::Owned);
}

// aiStrategicArea.create's two points (0x10062e10 -> 0x100623c0): the box's
// corner, then its centre, the area's position; the box spans corner .. 2
// position - corner (0x100a3fc0, isInside 0x1005d3e0).
TEST(Bots_BoxAreaCornerAndCentre)
{
	Console console;
	game::BotSettings settings = scriptedSettings(console);
	std::string out;
	console.execute("aiStrategicArea.create beach -267.15/287.2 -257.15/297.2 15.6769 50", out); // juneau's
	const auto inside = [&](const char* at) {
		std::string answer;
		console.execute(std::string("aiStrategicArea.isInside beach ") + at, answer);
		return answer.find('1') != std::string::npos;
	};
	CHECK(inside("-257.15/297.2"));  // the position, the centre
	CHECK(inside("-248/306"));       // past the second point, within 2 position - corner
	CHECK(inside("-267.15/287.2"));  // the corner
	CHECK(!inside("-268/290"));      // before the corner
	CHECK(!inside("-247/297"));      // past -247.15
	const ai::StrategicArea* area = settings.strategy.findArea("beach");
	CHECK(area && area->insideBox(-250, 300) && !area->insideBox(-250, 308));
}

// The guided weapons' plan on foot (AIDLL 0x10078570, its fire statements
// 0x100781e0, the half-reach distance condition 0x100d4480): the move holds
// between minRange and half the reach, closes to 0.85 maxRange from
// farther and backs off to max(15, 1.1 minRange) from within minRange; a
// soldier bot with a wire-guided launcher fires at a target within [0.9
// minRange, 1.1 maxRange]; a heat-seeking one waits for a lock it can't
// get on a soldier.
TEST(Bots_GuidedPlanOnFoot)
{
	bool engaged = false;
	CHECK(game::guidedMoveStep(engaged, 35, 20, 100) == 0 && !engaged); // holds
	CHECK(game::guidedMoveStep(engaged, 95, 20, 100) == 1 && engaged);  // closes in...
	CHECK(game::guidedMoveStep(engaged, 86, 20, 100) == 1);
	CHECK(game::guidedMoveStep(engaged, 84, 20, 100) == 0 && !engaged); // ...to 85
	CHECK(game::guidedMoveStep(engaged, 60, 20, 100) == 0 && !engaged); // past half the reach but within the band
	CHECK(game::guidedMoveStep(engaged, 90, 20, 100) == 1 && engaged);
	CHECK(game::guidedMoveStep(engaged, 80, 20, 100) == 0 && !engaged);
	CHECK(game::guidedMoveStep(engaged, 12, 20, 100) == -1 && engaged); // within minRange: back
	CHECK(game::guidedMoveStep(engaged, 21, 20, 100) == -1);            // to max(15, 22)
	CHECK(game::guidedMoveStep(engaged, 22.5f, 20, 100) == 0 && !engaged);
	CHECK(game::guidedMoveStep(engaged, 4, 5, 100) == -1 && game::guidedMoveStep(engaged, 14, 5, 100) == -1); // 15 m at least
	CHECK(game::guidedMoveStep(engaged, 15.5f, 5, 100) == 0);

	for (const char* system : {"TSWireGuided", "TSHeatSeeking"}) {
		Field field;
		world::ObjectTemplate* launcher = field.templates.find("eu_ar_rifle");
		launcher->settings()["target.targetSystem"] = system;
		world::ObjectTemplate* kit = field.templates.create("Kit", "test_kit");
		kit->children().push_back({"eu_ar_rifle", {}, {}});
		Console console;
		game::BotSettings settings = scriptedSettings(console);
		std::string out;
		for (const char* line : {"weaponTemplate.create eu_ar_rifle", "weaponTemplate.minRange 20", "weaponTemplate.maxRange 100",
				 "weaponTemplate.setStrength Infantry 5"}) {
			console.execute(line, out);
		}
		game::BotManager bots(*field.world, settings);
		const int bot = field.world->addPlayer("Bot", 2, true);
		field.world->setKit(bot, "test_kit", "us_light_soldier");
		field.world->spawnSoldier(bot);
		field.move(bot, 0, 0);
		const int enemy = field.soldier(1, false, 0, 35);
		int nearRounds = 0;
		for (int tick = 0; tick < 30 * 8; ++tick) {
			// The target 35 m ahead of the bot, then 10 m (within 0.9 minRange).
			game::GameWorld::PlayerInfo self;
			field.world->playerInfo(bot, self);
			const bool close = tick >= 30 * 6;
			field.move(enemy, self.position.x, self.position.z + (close ? 10.0f : 35.0f));
			const int before = field.fired(bot);
			bots.update(1 / 30.0f);
			field.world->tick(1 / 30.0f);
			if (close && tick > 30 * 6 + 5) {
				nearRounds += field.fired(bot) - before;
			}
		}
		const bool wire = std::string(system) == "TSWireGuided";
		std::printf("  %s: %d rounds, %d of them within 0.9 minRange\n", system, field.fired(bot), nearRounds);
		CHECK(wire ? field.fired(bot) > 0 : field.fired(bot) == 0);
		CHECK(nearRounds == 0);
	}
}

// The bots' zoom (0x100d8250 and the moves' 0x100e5f70): a soldier bot
// with a scoped rifle zooms in standing to fire, the world hears it
// (setZoomed), and walking zooms it out again.
TEST(Bots_ZoomScopedWeapon)
{
	CHECK(game::zoomStatementPress(false, false, true));  // still, unzoomed: in
	CHECK(!game::zoomStatementPress(false, true, true));  // still, zoomed: let go
	CHECK(game::zoomStatementPress(true, true, true));    // moving, zoomed: out
	CHECK(!game::zoomStatementPress(true, false, true));
	CHECK(!game::zoomStatementPress(false, false, false)); // not ready
	CHECK(!game::zoomStatementPress(true, true, false));

	Field field;
	world::ObjectTemplate* rifle = field.templates.find("eu_ar_rifle");
	CHECK(!game::zoomSettingsOf(rifle).present()); // no DefaultZoomComp
	rifle->components().push_back("DefaultZoomComp");
	rifle->settings()["zoom.addZoomFactor.list"] = "0 0.4 0.4";
	rifle->settings()["zoom.zoomDelay"] = "0.2";
	const anim::ZoomSettings zoom = game::zoomSettingsOf(rifle);
	CHECK(zoom.present() && zoom.factors.size() == 2 && zoom.factors[1] == 0.4f && zoom.delay == 0.2f);
	world::ObjectTemplate* kit = field.templates.create("Kit", "test_kit");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	Console console;
	game::BotSettings settings = scriptedSettings(console);
	std::string out;
	for (const char* line : {"weaponTemplate.create eu_ar_rifle", "weaponTemplate.minRange 0", "weaponTemplate.maxRange 100",
			 "weaponTemplate.setStrength Infantry 5"}) {
		console.execute(line, out);
	}
	game::BotManager bots(*field.world, settings);
	const int bot = field.world->addPlayer("Bot", 2, true);
	field.world->setKit(bot, "test_kit", "us_light_soldier");
	field.world->spawnSoldier(bot);
	field.move(bot, 0, 0);
	// Towards its goal (PAC's point at +x), within the plan's preferred range
	// whatever its roll (100 x skill x optimal x 0.8..1.2, 10.7 to 16 m
	// here): farther, the bot closes in on a target that keeps its distance.
	const int enemy = field.soldier(1, false, 7, 0);
	bool zoomedFiring = false;
	for (int tick = 0; tick < 30 * 6; ++tick) {
		game::GameWorld::PlayerInfo self;
		field.world->playerInfo(bot, self);
		field.move(enemy, self.position.x + 7, self.position.z);
		const int before = field.fired(bot);
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
		zoomedFiring = zoomedFiring || (field.fired(bot) > before && bots.zoomLevel(bot) > 0);
	}
	std::printf("  zoom level %d, rounds %d\n", bots.zoomLevel(bot), field.fired(bot));
	CHECK(zoomedFiring);
	// The target far off: the plan walks after it and zooms out.
	bool walkedOut = false;
	for (int tick = 0; tick < 30 * 4; ++tick) {
		game::GameWorld::PlayerInfo self;
		field.world->playerInfo(bot, self);
		field.move(enemy, self.position.x + 95, self.position.z);
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
		walkedOut = walkedOut || bots.zoomLevel(bot) == 0;
	}
	CHECK(walkedOut);
}

namespace {

// A wall across z = 10 (both faces) of mesh material 0, 40 m wide.
physics::CollisionMeshFile wallMesh()
{
	physics::CollisionSubGeometry part;
	for (uint32_t type = 0; type < 3; ++type) {
		physics::CollisionLod lod;
		lod.collisionType = type;
		lod.vertices = {{-20, -1, 0}, {20, -1, 0}, {20, 20, 0}, {-20, 20, 0}};
		lod.boundsMin = {-20, -1, 0};
		lod.boundsMax = {20, 20, 0};
		lod.faces = {{{0, 1, 2}, 0}, {{0, 2, 3}, 0}, {{0, 2, 1}, 0}, {{0, 3, 2}, 0}};
		part.lods.push_back(lod);
	}
	physics::CollisionGeometry geometry;
	geometry.subGeometries = {part};
	physics::CollisionMeshFile mesh;
	mesh.version = 10;
	mesh.geometries = {geometry};
	return mesh;
}

} // namespace

// The sight ray passes see-through materials (BF2142.exe 0x00898040 with
// the filter 0x00897d50) and says so; the sighting then isn't clear (flag
// 0x40), and a weapon without setFiresThroughTransparent isn't chosen.
// The scene ray (the halos', the nametags'): a see-through face blocks it as
// any other (RendDX9's halo filter 0x101d53e0 accepts every material); only
// the AI's sight passes glass (Bots_SightThroughSeeThrough).
TEST(GameWorld_SceneRayStopsAtGlass)
{
	for (const bool glass : {false, true}) {
		Field field([glass](Field& f) {
			f.materials.define(7).isSeeThrough = glass;
			f.collisionTemplates.add("wall_mesh", wallMesh());
			world::ObjectTemplate* wall = f.templates.create("SimpleObject", "test_wall");
			wall->settings()["collisionMesh"] = "wall_mesh";
			wall->settings()["mapMaterial.0"] = "7";
			f.objects.create(wall, {0, 0, 10});
		});
		CHECK(!field.world->lineOfSight({0, 1.5f, 0}, {0, 1.5f, 20}));
		CHECK(field.world->lineOfSight({0, 1.5f, 0}, {0, 1.5f, 8}));
		// The light's own object doesn't hide it.
		const uint32_t wall = field.objects.objects().back()->id();
		CHECK(field.world->lineOfSight({0, 1.5f, 0}, {0, 1.5f, 20}, wall));
	}
}

TEST(Bots_SightThroughSeeThrough)
{
	for (const bool glass : {false, true}) {
		for (const bool throughTransparent : {true, false}) {
			Field field([glass](Field& f) {
				f.materials.define(7).isSeeThrough = glass;
				f.collisionTemplates.add("wall_mesh", wallMesh());
				world::ObjectTemplate* wall = f.templates.create("SimpleObject", "test_wall");
				wall->settings()["collisionMesh"] = "wall_mesh";
				wall->settings()["mapMaterial.0"] = "7";
				f.objects.create(wall, {0, 0, 10});
			});
			bool through = false;
			const bool clear = field.world->lineOfSight({0, 1.5f, 0}, {0, 1.5f, 20}, 0, through);
			CHECK(clear == glass && through == glass);
			CHECK(field.world->lineOfSight({0, 1.5f, 0}, {0, 1.5f, 8}, 0, through) && !through);
			world::ObjectTemplate* kit = field.templates.create("Kit", "test_kit");
			kit->children().push_back({"eu_ar_rifle", {}, {}});
			Console console;
			game::BotSettings settings = scriptedSettings(console);
			// Seed 2 of the AI's twister: a stream whose draws let the
			// sighting's rounds go (some streams' aim never fires here).
			settings.random = ai::Random::seeded(2);
			std::string out;
			for (const char* line : {"weaponTemplate.create eu_ar_rifle", "weaponTemplate.minRange 0", "weaponTemplate.maxRange 100",
					 "weaponTemplate.setStrength Infantry 5"}) {
				console.execute(line, out);
			}
			console.execute(throughTransparent ? "weaponTemplate.setFiresThroughTransparent 1" : "weaponTemplate.setFiresThroughTransparent 0", out);
			game::BotManager bots(*field.world, settings);
			const int bot = field.world->addPlayer("Bot", 2, true);
			field.world->setKit(bot, "test_kit", "us_light_soldier");
			field.world->spawnSoldier(bot);
			field.move(bot, 0, 0);
			const int enemy = field.soldier(1, false, 0, 20);
			for (int tick = 0; tick < 30 * 4; ++tick) {
				field.move(bot, 0, 0);
				field.move(enemy, 0, 20);
				bots.update(1 / 30.0f);
				field.world->tick(1 / 30.0f);
			}
			std::printf("  glass %d, firesThroughTransparent %d: knows %d, rounds %d\n", glass, throughTransparent,
				bots.knows(bot, enemy), field.fired(bot));
			CHECK(bots.knows(bot, enemy) == glass);
			// The weapon choice leaves the rifle out without the transparent
			// flag but keeps the targets' loop's choice (none comes back).
			CHECK((field.fired(bot) > 0) == glass);
		}
	}
	// The choice itself (0x10074ef0: the memory item's flags 0x48).
	game::WeaponChoice c;
	c.distance = 20;
	game::WeaponOption o;
	o.usable = true;
	o.strength = 5;
	o.maxRange = 100;
	o.firesThroughTransparent = false;
	bool explosive = false;
	c.clearSighting = false;
	CHECK(game::chooseWeapon(c, {o}, explosive) == -1);
	c.clearSighting = true;
	CHECK(game::chooseWeapon(c, {o}, explosive) == 0);
	o.firesThroughTransparent = true;
	c.clearSighting = false;
	CHECK(game::chooseWeapon(c, {o}, explosive) == 0);
	// C4 against a target moving along the bot's facing at over 4 m/s.
	game::WeaponOption charge = o;
	charge.type = game::WeaponAi::C4;
	c.distance = 2;
	c.targetAlongFacing = -4.5f;
	CHECK(game::chooseWeapon(c, {charge}, explosive) == -1);
	c.targetAlongFacing = 3.5f;
	CHECK(game::chooseWeapon(c, {charge}, explosive) == 0);
}

// The bots' spotting (0x100a5850 -> 0x10030fb0): a first own sighting near
// a strategic area (30 m across for soldiers) is said on TCTeam and
// reported; the team's entry for the area holds the next infantry spot
// for 60 s; far from every area nothing is spotted.
TEST(Bots_SpotSightingsNearAreas)
{
	for (const bool nearArea : {true, false}) {
		Field field;
		Console console;
		game::BotSettings settings = scriptedSettings(console);
		std::string out;
		console.execute(nearArea ? "aiStrategicArea.create spot 10/10 30/30 0 50" : "aiStrategicArea.create spot 200/200 220/220 0 50", out);
		game::BotManager bots(*field.world, settings);
		const int bot = field.soldier(2, true, 0, 0);
		field.soldier(2, false, -5, -5); // a teammate to hear it
		const int first = field.soldier(1, false, 20, 20);
		const int second = field.soldier(1, false, 22, 18);
		field.world->takeRadioHeard();
		int spots = 0;
		bool secondKnown = false;
		for (int tick = 0; tick < 30 * 4; ++tick) {
			field.move(bot, 0, 0);
			field.move(first, 20, 20);
			field.move(second, 22, 18);
			bots.update(1 / 30.0f);
			field.world->tick(1 / 30.0f);
			std::set<std::string> said;
			for (const auto& heard : field.world->takeRadioHeard()) {
				if (heard.sender == bot && heard.channel == 1 && heard.voice.find("spotted") != std::string::npos) {
					said.insert(heard.voice);
				}
			}
			spots += static_cast<int>(!said.empty());
			secondKnown = secondKnown || bots.knows(bot, second);
		}
		std::printf("  near an area %d: knows %d %d, spots %d\n", nearArea, bots.knows(bot, first), secondKnown, spots);
		CHECK(bots.knows(bot, first) && secondKnown);
		CHECK(spots == (nearArea ? 1 : 0));
	}
}

// A squadmate hit by an enemy tells the squad's bots of the attacker
// (IAICollisionHandler slot 0x18, 0x1004f020 -> 0x10089b70), even one far
// out of their sight; a teammate's hit doesn't.
TEST(Bots_HitSharedWithSquad)
{
	for (const bool enemy : {true, false}) {
		Field field;
		Console console;
		game::BotSettings settings = scriptedSettings(console);
		game::BotManager bots(*field.world, settings);
		const int mate = field.world->addPlayer("Mate", 2, true);
		field.world->joinSquad(mate, 1);
		field.world->spawnSoldier(mate);
		field.move(mate, 0, 0);
		const int victim = field.world->addPlayer("Victim", 2, false);
		field.world->joinSquad(victim, 1);
		field.world->spawnSoldier(victim);
		field.move(victim, 5, 0);
		const int attacker = field.soldier(enemy ? 1 : 2, false, 0, 900);
		bots.update(1 / 30.0f);
		CHECK(!bots.knows(mate, attacker));
		game::GameWorld::PlayerInfo info;
		field.world->playerInfo(victim, info);
		field.world->applyDamage(info.soldier, 10, attacker);
		bots.update(1 / 30.0f);
		std::printf("  enemy %d: the mate knows the attacker %d\n", enemy, bots.knows(mate, attacker));
		CHECK(bots.knows(mate, attacker) == enemy);
	}
}

// The two AITemplatePlugIn rows the bipods and ATs set: the Unit's
// setUseNoPathfindingToGetToObject (+0x15, 0x00884eaf; AIDLL 0x100aa570)
// and the Mobile's vehicleNumber (+4, 0x008834f9; AIDLL 0x100a46c0), kept
// on the plug-ins (no longer stubs).
TEST(Bots_PlugInNoPathfindingAndVehicleNumber)
{
	Console console;
	game::BotSettings settings;
	game::registerBotConsoleMethods(console, settings);
	std::string out;
	CHECK(console.execute("aiTemplatePlugIn.create Unit hmg_bipod_unit", out) == ConsoleResult::Ok);
	CHECK(!settings.aiPlugins["hmg_bipod_unit"].noPathfindingToObject);
	CHECK(console.execute("aiTemplatePlugIn.setUseNoPathfindingToGetToObject 1", out) == ConsoleResult::Ok);
	CHECK(settings.aiPlugins["hmg_bipod_unit"].noPathfindingToObject);
	CHECK(console.execute("aiTemplatePlugIn.create Mobile as_at_mobile", out) == ConsoleResult::Ok);
	CHECK(settings.aiPlugins["as_at_mobile"].vehicleNumber == -1);
	CHECK(console.execute("aiTemplatePlugIn.vehicleNumber 2", out) == ConsoleResult::Ok);
	CHECK(settings.aiPlugins["as_at_mobile"].vehicleNumber == 2);
	CHECK(console.execute("aiTemplatePlugIn.vehicleNumber", out) == ConsoleResult::Ok && out.find('2') != std::string::npos);
}

// The squad formation's pure parts (AIDLL 0x100f58c0 / 0x100f53a0,
// 0x100f5c70, 0x100f4d30): a line abreast whose slots alternate right and
// left of their parents at 3 (r + r') apart, turned to the leader's way,
// and the trail dropped every 6 m.
TEST(Bots_FormationLineAndTrail)
{
	ai::Formation f;
	for (int i = 0; i < ai::Formation::kSlots; ++i) {
		ai::takeSlot(f, 10 + i);
	}
	CHECK(f.slots[5].used && f.slots[5].member == 15);
	ai::layOutFormation(f, [](int) { return 1.0f; });
	const float expect[6] = {0, 6, -6, 12, -12, 18};
	const int parents[6] = {0, 0, 0, 1, 2, 3};
	for (int i = 0; i < 6; ++i) {
		CHECK(near(f.slots[static_cast<size_t>(i)].offset.x, expect[i]) && near(f.slots[static_cast<size_t>(i)].offset.z, 0));
		CHECK(f.slots[static_cast<size_t>(i)].parent == parents[i]);
	}
	// Facing +x, the right is -z.
	f.dirX = 1;
	f.dirZ = 0;
	const ai::Vec3 turned = ai::turnOffset(f, {6, 0, 0});
	CHECK(near(turned.x, 0) && near(turned.z, -6));
	const ai::Vec3 ahead = ai::turnOffset(f, {0, 0, 2});
	CHECK(near(ahead.x, 2) && near(ahead.z, 0));
	// The wedge steps back 0.6 per 0.8 aside.
	f.shape = 1;
	ai::layOutFormation(f, [](int) { return 1.0f; });
	CHECK(near(f.slots[1].offset.x, 4.8f) && near(f.slots[1].offset.z, -3.6f));
	// The trail: the first spot is kept, a point dropped past 6 m.
	f.centre = {1, 0, 0};
	ai::dropCrumb(f);
	CHECK(!f.crumbs[0].valid && near(f.lastCrumb.x, 1));
	f.centre = {6, 0, 0};
	ai::dropCrumb(f);
	CHECK(!f.crumbs[0].valid);
	f.centre = {8, 0, 0};
	ai::dropCrumb(f);
	CHECK(f.crumbs[0].valid && near(f.crumbs[0].at.x, 1) && near(f.lastCrumb.x, 8));
	// Moved: forced, or 2 m on after 0.2 s.
	ai::markMoved(f, true, 0);
	CHECK(f.moved && near(f.movedFrom.x, 8));
	f.centre = {9, 0, 0};
	ai::markMoved(f, false, 0.1);
	CHECK(!f.moved);
	f.centre = {11, 0, 0};
	ai::markMoved(f, false, 0.3);
	CHECK(f.moved);
}

// The squad taking an order (0x100c1eb0, 0x100c21b0) and its formation
// (0x100c0890): three EU bots in a squad take the SAI's attack order (on
// PAC's point); the leader accepts it, says attack_position (16) on the
// squad's channel (3) and orders its squad in the game (the leader's map
// attack: the SAI's own order never reaches the game); the leader heads for
// the order, the members for their slots in the line beside its spot
// (3 (r + r) = 6.89 m aside). A second order is ignored while this one is
// under way and no member is near it.
TEST(Bots_SquadTakesAnOrderInFormation)
{
	Field field;
	game::BotSettings settings;
	game::BotManager bots(*field.world, settings);
	std::vector<int> team;
	for (int i = 0; i < 3; ++i) {
		const int id = field.world->addPlayer("Eu", 2, true);
		field.world->joinSquad(id, 1);
		field.world->spawnSoldier(id);
		field.move(id, static_cast<float>(i) * 3, 0);
		team.push_back(id);
	}
	// Over six of the squad's looks (one every 18 frames): the offsets are
	// laid out for the members on the sixth (0x100f6dc0).
	for (int tick = 0; tick < 18 * 7; ++tick) {
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
	}
	const game::BotManager::Squad* squad = bots.squad(2, 1);
	const game::GameWorld::SquadOrder* order = bots.squadOrder(2, 1);
	CHECK(squad && order && squad->members.size() == 3 && squad->state == 2 && squad->kind == 0);
	CHECK(squad && order && std::fabs(squad->orderAt.x - order->position.x) < 1
		&& std::fabs(squad->orderAt.z - order->position.z) < 1);
	const game::GameWorld::SquadOrder* leaderOrder = field.world->squadLeaderOrder(2, 1);
	CHECK(squad && leaderOrder && leaderOrder->type == game::GameWorld::OrderType::MapAttack
		&& std::fabs(squad->orderAt.x - leaderOrder->position.x) < 1 && std::fabs(squad->orderAt.z - leaderOrder->position.z) < 1);
	bool said = false;
	for (const auto& r : bots.radioSent(team[0])) {
		said = said || (r.type == 16 && r.channel == 3);
	}
	CHECK(said);
	physics::Vec3 slot;
	CHECK(!bots.formationGoal(team[0], slot)); // the leader's goal is the order's
	bots.updateSquadNow(2, 1);
	for (int i = 1; i < 3; ++i) {
		// A slot goal, about a spot the squad had at a re-goal (the slot
		// moves with the spot, the goal only when given again).
		CHECK(bots.formationGoal(team[static_cast<size_t>(i)], slot));
		// The line abreast: 3 (r + r') right and left of slot 0.
		const ai::FormationSlot& s = squad->formation.slots[static_cast<size_t>(i)];
		CHECK(s.used && std::fabs(std::fabs(s.offset.x) - 6.8934751f) < 0.01f && s.offset.z == 0);
	}
	CHECK(squad->formation.slots[1].offset.x * squad->formation.slots[2].offset.x < 0);
	CHECK(bots.mayAdvance(team[1]));
	const physics::Vec3 was = squad->orderAt;
	CHECK(field.world->issueOrder(2, 1, game::GameWorld::OrderType::Attack, 0, 100, -1));
	bots.updateSquadNow(2, 1);
	CHECK(squad->state == 2 && std::fabs(squad->orderAt.x - was.x) < 0.01f);
}

// A leader asking for a new order (the Request event's kind 1: 0x00512100 posts AI event 3/0x10 where the AI
// runs in sp1, gpm_sp or gpm_coop; 0x10089fa0): the AI commander repeats the squad's taken order as the game's
// order (a map attack for an attack, 0x008971c0) and says attack_position 2 s on. Only the squad's leader is
// heard, only in those modes, once a squad at a time, and not with a human commander.
TEST(Bots_LeaderRequestsANewOrder)
{
	Field field;
	game::BotSettings settings;
	game::BotManager bots(*field.world, settings);
	std::vector<int> team;
	for (int i = 0; i < 3; ++i) {
		const int id = field.world->addPlayer("Eu", 2, true);
		field.world->joinSquad(id, 1);
		field.world->spawnSoldier(id);
		field.move(id, static_cast<float>(i) * 3, 0);
		team.push_back(id);
	}
	const auto step = [&](float seconds) {
		for (int tick = 0; tick < static_cast<int>(seconds * 30 + 0.5f); ++tick) {
			bots.update(1 / 30.0f);
			field.world->tick(1 / 30.0f);
		}
	};
	step(18 * 7 / 30.0f);
	const game::BotManager::Squad* squad = bots.squad(2, 1);
	game::GameWorld& world = *field.world;
	CHECK(squad && squad->state == 2 && squad->takenKind == 0 && squad->takenFromCommander);
	const auto said = [&] {
		return std::count_if(bots.commanderSaid().begin(), bots.commanderSaid().end(),
			[](const game::BotManager::CommanderLine& l) { return l.team == 2 && l.squad == 1 && l.voice == "attack_position"; });
	};
	// A member's request is refused; the leader's is taken, but outside the AI's modes nothing answers
	// (the order the SAI posted on picking the squad, 0x10062b80, stays as it was).
	world.setAiRunning(true);
	const auto serial = [&] { return world.squadOrder(2, 1) ? world.squadOrder(2, 1)->serial : 0u; };
	const uint32_t picked = serial();
	CHECK(!world.requestNewOrder(team[1], 2, 1, 1));
	CHECK(world.requestNewOrder(team[0], 2, 1, 1));
	step(0.1f);
	CHECK(serial() == picked);
	step(2.5f);
	CHECK(said() == 0);
	// In co-op the order is repeated at once and the line comes 2 s on, once for two requests.
	world.setGameMode("gpm_coop");
	CHECK(world.requestNewOrder(team[0], 2, 1, 1) && world.requestNewOrder(team[0], 2, 1, 1));
	step(0.1f);
	const game::GameWorld::SquadOrder* order = world.squadOrder(2, 1);
	CHECK(order && order->type == game::GameWorld::OrderType::MapAttack && order->fromCommander && order->serial > picked
		&& std::fabs(order->position.x - squad->takenAt.x) < 0.01f && std::fabs(order->position.z - squad->takenAt.z) < 0.01f);
	CHECK(said() == 0);
	step(2.2f);
	CHECK(said() == 1);
	step(1);
	CHECK(said() == 1);
	// A human commander answers for himself: the AI says nothing.
	world.setCommanderEnabled(true);
	const int boss = world.addPlayer("Boss", 2, false);
	CHECK(world.setCommander(2, boss));
	step(0.1f);
	CHECK(world.requestNewOrder(team[0], 2, 1, 1));
	step(3);
	CHECK(said() == 1);
}

// enhanced.botCommander in gpm_ti (not retail): a leader asking for a new order is answered by the virtual commander
// as the co-op SAI answers one: the squad's order repeated as a map attack, "attack_position" 2 s on, said to the
// leader (counted here as the AI says it: its bots' hearing takes a bot leader's radio). The switch off, or a human
// commander, answers nothing.
TEST(Bots_BotCommanderAnswersANewOrderRequest)
{
	Field field;
	bool on = false;
	const bool enhanced = true;
	game::BotSettings settings;
	settings.enhanced = &enhanced;
	settings.botCommander = &on;
	game::BotManager bots(*field.world, settings);
	std::vector<int> team;
	for (int i = 0; i < 3; ++i) {
		const int id = field.world->addPlayer("Eu", 2, true);
		field.world->joinSquad(id, 1);
		field.world->spawnSoldier(id);
		field.move(id, static_cast<float>(i) * 3, 0);
		team.push_back(id);
	}
	const auto step = [&](float seconds) {
		for (int tick = 0; tick < static_cast<int>(seconds * 30 + 0.5f); ++tick) {
			bots.update(1 / 30.0f);
			field.world->tick(1 / 30.0f);
		}
	};
	step(18 * 7 / 30.0f);
	const game::BotManager::Squad* squad = bots.squad(2, 1);
	game::GameWorld& world = *field.world;
	CHECK(squad && squad->state == 2 && squad->takenKind == 0 && squad->takenFromCommander);
	world.setAiRunning(true);
	world.setGameMode("gpm_ti");
	const auto line = [&] {
		return std::count_if(bots.commanderSaid().begin(), bots.commanderSaid().end(),
			[](const game::BotManager::CommanderLine& l) { return l.team == 2 && l.squad == 1 && l.voice == "attack_position"; });
	};
	world.takeRadioHeard();
	// The switch off: taken, nothing answers (the SAI's posted order stays as it was).
	const auto serial = [&] { return world.squadOrder(2, 1) ? world.squadOrder(2, 1)->serial : 0u; };
	const uint32_t picked = serial();
	CHECK(world.requestNewOrder(team[0], 2, 1, 1));
	step(3);
	CHECK(serial() == picked && line() == 0 && !world.virtualCommander(2));
	// On: the order, and the line 2 s on.
	on = true;
	step(0.1f);
	CHECK(world.virtualCommander(2));
	CHECK(world.requestNewOrder(team[0], 2, 1, 1));
	step(0.1f);
	const game::GameWorld::SquadOrder* order = world.squadOrder(2, 1);
	CHECK(order && order->type == game::GameWorld::OrderType::MapAttack && order->fromCommander && order->serial > picked
		&& std::fabs(order->position.x - squad->takenAt.x) < 0.01f && std::fabs(order->position.z - squad->takenAt.z) < 0.01f);
	CHECK(line() == 0);
	step(2.2f);
	CHECK(line() == 1);
	// A human commander answers for himself.
	world.setCommanderEnabled(true);
	const int boss = world.addPlayer("Boss", 2, false);
	CHECK(world.setCommander(2, boss));
	step(0.1f);
	CHECK(!world.virtualCommander(2));
	CHECK(world.requestNewOrder(team[0], 2, 1, 1));
	step(3);
	CHECK(line() == 1);
}

// A squad's strength (0x100c26d0): its members' strategic strengths
// summed, + 0.5, the fraction dropped (0x100c278b sets the control word's
// RC bits before the fistp). Three Remaster soldiers
// (attack 2 each) are 6, not 2 x round(3 + 0.5) = 8 from the member count.
TEST(Bots_SquadStrengthSumsStrategicStrengths)
{
	CHECK(ai::squadStrength(6) == 6);
	CHECK(ai::squadStrength(7) == 7);
	CHECK(ai::squadStrength(2.4f) == 2 && ai::squadStrength(2.5f) == 3);
	CHECK(ai::squadStrength(0) == 0);
}

// An area short of its required strength takes the nearest free squads
// (0x10062b80): each pick adds twice the squad's strength (0x10089730),
// and the picks go on while the assigned strength is not over the required.
TEST(Bots_AreaTakesSquadsUntilOverItsRequiredStrength)
{
	CHECK(ai::squadsToPick(0, 15, {12, 12}) == 1);  // 24 > 15 after one: not two
	CHECK(ai::squadsToPick(0, 24, {12, 12}) == 2);  // 24 is not over 24: one more
	CHECK(ai::squadsToPick(12, 15, {12, 12}) == 1);
	CHECK(ai::squadsToPick(15, 15, {12, 12}) == 0); // holds its strength already
	CHECK(ai::squadsToPick(0, 24, {}) == 0);
}

// What a side's areas get beside their required strength. Points 3 and up
// are neutral or EU's as given; EU's squads of one stand by the centre. A soldier of
// these templates counts 1, so a squad's pick adds 2 (0x10089730); with no
// enemy known a held area requires 2 and one nobody stands in 2.5, cut to 2
// (0x1005f210).
struct ShareField : Field {
	Console console;
	game::BotSettings settings;
	std::unique_ptr<game::BotManager> bots;
	ShareField(const std::vector<std::pair<int, world::Vec3>>& points, const std::vector<const char*>& strategy)
		: Field([&](Field& f) {
			  int id = 3;
			  for (const auto& [team, at] : points) {
				  world::ObjectTemplate* point = f.templates.create("ControlPoint", "cp_" + std::to_string(id));
				  point->settings()["controlPointId"] = std::to_string(id++);
				  point->settings()["team"] = std::to_string(team);
				  point->settings()["radius"] = "10";
				  f.objects.create(point, at);
			  }
		  }),
		  settings(scriptedSettings(console))
	{
		std::string out;
		for (const char* line : strategy) {
			console.execute(line, out);
		}
		bots = std::make_unique<game::BotManager>(*world, settings);
	}
	void squad(int id, float x, float z, bool ai = true)
	{
		const int player = world->addPlayer("Eu", 2, ai);
		CHECK(world->joinSquad(player, id));
		world->spawnSoldier(player);
		move(player, x, z);
	}
	// The z of the spot the side's order sends a squad to, 0 for none.
	float z(int id) const
	{
		const game::GameWorld::SquadOrder* order = bots->squadOrder(2, id);
		return order ? order->position.z : 0;
	}
	uint32_t serial(int id) const
	{
		const game::GameWorld::SquadOrder* order = world->squadOrder(2, id);
		return order ? order->serial : 0;
	}
};

// Every squad left once the areas hold their required strength goes to the
// area with the lowest assigned over required (0x100a2bc4..0x100a2c7e), and keeps
// its order: only single bots leave an area by the 1.1 rule (0x1005ece0).
TEST(Bots_SpareSquadsAreSharedByTheAttacks)
{
	// NumberOfAttacks 1 serves two areas (0x100a2944: up to and with the count).
	ShareField field({{0, {0, 0, 50}}, {0, {0, 0, -50}}},
		{"aiStrategy.createStrategy one", "aiStrategy.NumberOfAttacks 1", "ai.addSAIStrategy 2 one"});
	for (int id = 1; id <= 8; ++id) {
		field.squad(id, static_cast<float>(id) * -2, 0);
	}
	settle(*field.bots, 1, field.world.get());
	int north = 0, south = 0;
	std::map<int, uint32_t> serials;
	for (int id = 1; id <= 8; ++id) {
		north += near(field.z(id), 50);
		south += near(field.z(id), -50);
		serials[id] = field.serial(id);
		CHECK(serials[id] > 0);
	}
	CHECK(north == 4 && south == 4);
	settle(*field.bots, 4, field.world.get());
	for (int id = 1; id <= 8; ++id) {
		const game::BotManager::Squad* squad = field.bots->squad(2, id);
		CHECK(squad && squad->state == 2 && field.serial(id) == serials[id]);
	}
}

// The defence step (0x100a21a0) has no filling pass: two squads for two held
// points that require 2 each go one to each, where filling the first until it
// holds more than 2 took both. It runs before the attack step (0x100a311e,
// 0x100a3158), which finds no squad left.
TEST(Bots_DefencesShareTheSquadsBeforeTheAttacks)
{
	for (const bool attacks : {false, true}) {
		ShareField field({{2, {0, 0, 80}}, {2, {0, 0, -80}}, {0, {10, 0, 0}}},
			{"aiStrategy.createStrategy hold", "aiStrategy.NumberOfDefences 2", attacks ? "aiStrategy.NumberOfAttacks 1" : "aiStrategy.NumberOfAttacks 0",
				"aiStrategy.setStrategicObjectsModifier ControlPoint 1.0 Owned", "ai.addSAIStrategy 2 hold",
				"aiStrategicArea.createFromControlPoint north 3 100", "aiStrategicArea.addNeighbour mid",
				"aiStrategicArea.createFromControlPoint south 4 100", "aiStrategicArea.addNeighbour mid",
				"aiStrategicArea.createFromControlPoint mid 5 5", "aiStrategicArea.addNeighbour north"});
		field.squad(1, -40, 5);
		field.squad(2, -40, 8);
		settle(*field.bots, 1, field.world.get());
		CHECK(near(std::fabs(field.z(1)), 80) && near(field.z(1), -field.z(2)));
	}
}

// A point becoming the side's lets go of every area's squads (0x1009c7c0)
// for a new sharing, but not of one with a member within 30 m of its spot
// (0x100c1e50); a squad on an order is not free (0x100c0f70), so it is posted none.
TEST(Bots_OwnedPointChangeSharesTheSquadsAgain)
{
	ShareField field({{0, {0, 0, 80}}, {1, {0, 0, -80}}, {0, {-60, 0, 0}}},
		{"aiStrategy.createStrategy two", "aiStrategy.NumberOfAttacks 2", "ai.addSAIStrategy 2 two"});
	field.squad(1, 0, 60);
	field.squad(2, 2, 10);
	field.squad(3, -2, -5);
	settle(*field.bots, 2, field.world.get());
	std::map<int, uint32_t> serials;
	for (int id = 1; id <= 3; ++id) {
		const game::BotManager::Squad* squad = field.bots->squad(2, id);
		CHECK(squad && squad->state == 2);
		serials[id] = field.serial(id);
	}
	CHECK(near(field.z(1), 80));
	field.world->setControlPointTeam(5, 2);
	settle(*field.bots, 2, field.world.get());
	CHECK(field.serial(1) == serials[1] && near(field.z(1), 80));
	CHECK(field.serial(2) > serials[2] && field.serial(3) > serials[3]);
	for (int id = 1; id <= 3; ++id) {
		const game::BotManager::Squad* squad = field.bots->squad(2, id);
		CHECK(squad && squad->state == 2 && std::fabs(field.z(id)) > 1);
	}
}

// Only a squad with no order is free (0x100c0f70): one that kept its order
// through a change of strategy, being near its spot, is not posted another.
TEST(Bots_SquadStillOnItsOrderIsNotPicked)
{
	ShareField field({{0, {0, 0, 80}}},
		{"aiStrategy.createStrategy first", "aiStrategy.NumberOfAttacks 1", "aiStrategy.createStrategy second", "aiStrategy.NumberOfAttacks 1",
			"ai.addSAIStrategy 2 first", "ai.addSAIStrategy 2 second", "aiStrategy.forceStrategy first 2"});
	field.squad(1, 0, 60);
	field.squad(2, 0, 10);
	settle(*field.bots, 1, field.world.get());
	const uint32_t near1 = field.serial(1), far2 = field.serial(2);
	CHECK(near1 > 0 && far2 > 0);
	std::string out;
	field.bots->attach(field.settings);
	field.console.execute("aiStrategy.forceStrategy second 2", out);
	settle(*field.bots, 1.2f, field.world.get());
	const game::BotManager::Squad* squad = field.bots->squad(2, 1);
	CHECK(squad && squad->state == 2 && field.serial(1) == near1);
	CHECK(field.serial(2) > far2);
}

// A spare squad led by a human is posted the side's order as any other, and
// the order that human gave stays: the bots keep to it (0x100c0192).
TEST(Bots_SpareSquadKeepsItsHumanLeadersOrder)
{
	ShareField field({{0, {0, 0, 80}}}, {"aiStrategy.createStrategy one", "aiStrategy.NumberOfAttacks 1", "ai.addSAIStrategy 2 one"});
	field.squad(1, 0, 20);
	field.squad(2, -60, 0, false);
	field.squad(2, -57, 0);
	int human = -1;
	for (const game::GameWorld::PlayerInfo& p : field.world->playerList()) {
		human = p.ai ? human : p.id;
	}
	settle(*field.bots, 1, field.world.get());
	CHECK(near(field.z(1), 80) && near(field.z(2), 80) && field.serial(2) > 0);
	CHECK(field.world->issueSquadLeaderOrder(human, game::GameWorld::OrderType::MapMove, -60, -90));
	settle(*field.bots, 4, field.world.get());
	const game::BotManager::Squad* squad = field.bots->squad(2, 2);
	CHECK(squad && squad->formation.humanLeads && near(squad->humanOrderAt.z, -90));
	const game::GameWorld::SquadOrder* given = field.world->squadLeaderOrder(2, 2);
	CHECK(given && given->type == game::GameWorld::OrderType::MapMove && near(given->position.z, -90));
}

// Another point changing hands drops the order of a human leader's squad too
// (0x1009c7c0): given the same area again the squad takes it again, though
// the human is not asked twice (0x10062d5f).
TEST(Bots_HumanLeadersSquadTakesItsAreaAgain)
{
	ShareField field({{0, {0, 0, 80}}, {0, {0, 0, -400}}},
		{"aiStrategy.createStrategy one", "aiStrategy.NumberOfAttacks 1", "ai.addSAIStrategy 2 one"});
	field.squad(1, -45, 40, false);
	field.squad(1, -45, 37);
	settle(*field.bots, 1, field.world.get());
	const game::BotManager::Squad* squad = field.bots->squad(2, 1);
	CHECK(squad && squad->state == 2 && near(squad->orderAt.z, 80));
	const int area = squad ? squad->area : -1;
	const uint32_t serial = field.serial(1);
	CHECK(area >= 0 && serial > 0);
	field.world->setControlPointTeam(4, 2);
	settle(*field.bots, 2.5f, field.world.get());
	CHECK(squad && squad->state == 2 && squad->area == area && field.serial(1) == serial);
}

// The squads left are shared by a whole division (0x10063160: idiv), 1 for an
// area that requires nothing, and the original's own heap (0x1009c3d0,
// 0x1009c440): the sequences are what those functions give when run.
TEST(Bots_SpareSquadsGoByTheWholeRatio)
{
	CHECK(ai::areaRatio(9, 10) == 0 && ai::areaRatio(19, 10) == 1 && ai::areaRatio(5, 0) == 1);
	const auto served = [](const std::vector<int>& required, std::vector<int> assigned, int gain, int squads) {
		std::vector<ai::AreaShare> heap;
		for (size_t i = 0; i < required.size(); ++i) {
			ai::pushArea(heap, {ai::areaRatio(assigned[i], required[i]), static_cast<int>(i)});
		}
		std::vector<int> order;
		for (int k = 0; k < squads; ++k) {
			const int area = ai::popArea(heap).area;
			const size_t i = static_cast<size_t>(area);
			order.push_back(area);
			assigned[i] += gain;
			ai::pushArea(heap, {ai::areaRatio(assigned[i], required[i]), area});
		}
		return order;
	};
	// 9 of 10 and 1 of 10 are both 0: the first is served, then it is at 1.
	CHECK(served({10, 10}, {9, 1}, 2, 3) == std::vector<int>({0, 1, 1}));
	CHECK(served({1, 1, 1}, {0, 0, 0}, 2, 6) == std::vector<int>({0, 1, 2, 0, 1, 2}));
	CHECK(served({6, 6, 6, 6}, {0, 0, 0, 0}, 2, 8) == std::vector<int>({0, 2, 3, 0, 2, 3, 0, 2}));
}

// A squad whose order drops (a human joins it, 0x100c3f10) is free again for
// the SAI (0x10089730 picks state 0 squads; 0x10089a20 counts only orders
// under way), which posts the order to it again, the same spot included.
TEST(Bots_SquadThatLostItsOrderIsOrderedAgain)
{
	Field field;
	game::BotSettings settings;
	game::BotManager bots(*field.world, settings);
	std::vector<int> team;
	for (int i = 0; i < 3; ++i) {
		const int id = field.world->addPlayer("Eu", 2, true);
		field.world->joinSquad(id, 1);
		field.world->spawnSoldier(id);
		field.move(id, static_cast<float>(i) * 3, 0);
		team.push_back(id);
	}
	const auto run = [&](int ticks) {
		for (int tick = 0; tick < ticks; ++tick) {
			bots.update(1 / 30.0f);
			field.world->tick(1 / 30.0f);
		}
	};
	run(18 * 7);
	const game::BotManager::Squad* squad = bots.squad(2, 1);
	CHECK(squad && squad->state == 2 && squad->kind == 0);
	const int human = field.world->addPlayer("Eu", 2, false);
	CHECK(field.world->joinSquad(human, 1)); // no human commander: the order drops
	field.world->spawnSoldier(human);
	field.move(human, 9, 0);
	bots.updateSquadNow(2, 1);
	CHECK(squad->state == 0);
	run(18 * 4);
	CHECK(squad->state == 2 && squad->kind == 0);
}

// A member whose bot idles (+0x4d, set by the Idle statement 0x100d2830
// and cleared by 0x100d28a0) is given its slot again at every look
// (0x100c0890 -> 0x100bff90), so it keeps up with a leader on the move.
TEST(Bots_HumanLeaderOrderAndFollowMe)
{
	Field field;
	game::BotSettings settings;
	game::BotManager bots(*field.world, settings);
	const int human = field.soldier(2, false, -60, 0);
	const int mate = field.soldier(2, true, -57, 0);
	CHECK(field.world->joinSquad(human, 1));
	CHECK(field.world->joinSquad(mate, 1));
	game::GameWorld::PlayerInfo me;
	CHECK(field.world->playerInfo(human, me) && me.squadLeader);
	for (int tick = 0; tick < 18 * 8; ++tick) {
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
	}
	CHECK(field.world->issueSquadLeaderOrder(human, game::GameWorld::OrderType::MapMove, -60, 100));
	game::GameWorld::PlayerInfo beforeOrder;
	CHECK(field.world->playerInfo(mate, beforeOrder));
	for (int tick = 0; tick < 18 * 3; ++tick) {
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
	}
	const auto* squad = bots.squad(2, 1);
	CHECK(squad && squad->formation.humanLeads);
	const auto& ordered = game::BotManagerTestAccess::bot(bots, mate);
	std::printf("  human order: bot goal %.1f %.1f, strategic %.1f %.1f\n", ordered.goal.x, ordered.goal.z,
		squad ? squad->orderAt.x : 0, squad ? squad->orderAt.z : 0);
	CHECK(ordered.hasGoal && std::fabs(ordered.goal.x + 60) < 5 && std::fabs(ordered.goal.z - 100) < 5);
	settle(bots, 5, field.world.get());
	game::GameWorld::PlayerInfo afterOrder;
	CHECK(field.world->playerInfo(mate, afterOrder));
	std::printf("  ordered movement: z %.1f -> %.1f\n", beforeOrder.position.z, afterOrder.position.z);
	CHECK(afterOrder.position.z > beforeOrder.position.z + 5);
	field.world->radioMessage(human, game::GameWorld::targetChannel("TCLocalTeam"), "PLAYER_TACTICS_followme");
	settle(bots, 2, field.world.get());
	CHECK(squad && !squad->formation.humanLeads && squad->formation.slots[0].member == human);

}

TEST(Bots_IdleMemberFollowsItsSlot)
{
	Field field;
	game::BotSettings settings;
	game::BotManager bots(*field.world, settings);
	std::vector<int> team;
	for (int i = 0; i < 2; ++i) {
		const int id = field.world->addPlayer("Eu", 2, true);
		field.world->joinSquad(id, 1);
		field.world->spawnSoldier(id);
		field.move(id, static_cast<float>(i) * 3, 0);
		team.push_back(id);
	}
	int idleLooks = 0;
	for (int look = 0; look < 60; ++look) {
		for (int tick = 0; tick < 17; ++tick) {
			bots.update(1 / 30.0f);
			field.world->tick(1 / 30.0f);
		}
		const bool idle = bots.behaviour(team[1]) == "Idle";
		bots.updateSquadNow(2, 1);
		const game::BotManager::Squad* squad = bots.squad(2, 1);
		physics::Vec3 slot;
		if (idle && squad && squad->formation.slots[0].member == team[0] && bots.formationGoal(team[1], slot)) {
			// The goal is the slot about the spot the squad has now (the
			// look sees the spot of the update before).
			const float aside = std::sqrt(horizontal2(slot - squad->at));
			if (look >= 6) {
				// Past the sixth look the offsets are laid out for the
				// members (3 x (r + r'), 6.89 m).
				CHECK(aside > 6.4f && aside < 7.6f);
				++idleLooks;
			}
		}
	}
	CHECK(idleLooks >= 3);
}

// The sensing agent's look-around (0x100d7840): a bot walking to PAC's
// point with nobody about looks along its walk most of the time and
// glances aside now and then (the sector weights growing 0.0125 off the
// walk), the walk going on by throttle and strafe against the look
// (0x100cd3b0).
TEST(Bots_LookAroundWhileWalking)
{
	Field field;
	game::BotSettings settings;
	game::BotManager bots(*field.world, settings);
	const int id = field.world->addPlayer("Eu", 2, true);
	field.world->joinSquad(id, 1);
	field.world->spawnSoldier(id);
	field.move(id, -60, 0);
	int aside = 0, ticks = 0;
	std::set<int> sectors;
	for (int tick = 0; tick < 30 * 40; ++tick) {
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
		game::GameWorld::PlayerInfo info;
		field.world->playerInfo(id, info);
		if (bots.lookPlanned(id)) {
			sectors.insert(bots.lookSector(id));
		}
		if (bots.behaviour(id) == "MoveTo" && info.velocity.x * info.velocity.x + info.velocity.z * info.velocity.z > 1) {
			++ticks;
			const float walk = std::atan2(info.velocity.x, info.velocity.z) * 57.29578f;
			aside += std::fabs(std::remainder(info.yaw - walk, 360.0f)) > 30;
		}
	}
	game::GameWorld::PlayerInfo info;
	field.world->playerInfo(id, info);
	CHECK(info.position.x > -40); // it made its way east
	CHECK(ticks > 30 * 10);
	CHECK(aside > 0 && aside < ticks / 2);
	CHECK(sectors.size() >= 2);
}

// The SAI's respawn choice (0x100f0590): a dead EU bot gets EU's point
// (the only one it holds with a spawn point) and one of the four kits.
// AIMain refuses bots over aiSettings.setMaxNBots (0x100581a0).
TEST(Bots_RespawnChoiceAndMaxBots)
{
	Field field;
	game::BotSettings settings;
	settings.maxBots = 1;
	game::BotManager bots(*field.world, settings);
	bots.setTeamKits(2, {{"k0", "us_light_soldier"}, {"k1", "us_light_soldier"}, {"k2", "us_light_soldier"},
							{"k3", "us_light_soldier"}});
	const int id = field.world->addPlayer("Eu", 2, true);
	field.world->joinSquad(id, 1);
	field.world->spawnSoldier(id);
	const int other = field.world->addPlayer("Eu2", 2, true);
	field.world->joinSquad(other, 1);
	field.world->spawnSoldier(other);
	field.move(other, 40, 40); // off EU's only point, which it would hold
	bots.update(1 / 30.0f);
	CHECK(!bots.refused(id) && bots.refused(other));
	game::GameWorld::PlayerInfo info;
	field.world->playerInfo(id, info);
	field.world->setHitPoints(info.soldier, 0);
	for (int tick = 0; tick < 5; ++tick) {
		field.world->tick(1 / 30.0f);
		bots.update(1 / 30.0f);
	}
	field.world->playerInfo(id, info);
	CHECK(!info.alive);
	CHECK(bots.respawnPoint(id) == 2);
	const auto groups = field.world->spawnGroups(2, id);
	const int choice = field.world->spawnGroupChoice(id);
	CHECK(choice >= 0 && choice == bots.respawnGroup(id));
	CHECK(std::any_of(groups.begin(), groups.end(), [&](const auto& g) { return g.id == choice && g.controlPoint == 2; }));
	CHECK(bots.respawnKit(id) >= 0 && bots.respawnKit(id) <= 3);
}

// The menu's bot settings against the AI scripts' (0x100010a0, the fill's
// count 0x10056680), as the scripts' lines set them.
TEST(Bots_MenuSettingsAndOverride)
{
	using Menu = game::BotSettings::MenuBots;
	const auto scripts = [](game::BotSettings& settings, const std::vector<std::string>& lines) {
		Console console;
		game::registerBotConsoleMethods(console, settings);
		for (const std::string& line : lines) {
			std::string out;
			CHECK(console.execute(line, out) == ConsoleResult::Ok);
		}
	};
	const std::vector<std::string> vanilla {"aiSettings.setAutoSpawnBots 1", "aiSettings.maxBotsIncludeHumans 1",
		"aiSettings.setMaxNBots 16", "aiSettings.setBotSkill 0.4"};
	const std::vector<std::string> remaster {"aiSettings.setAutoSpawnBots 1", "aiSettings.overrideMenuSettings 1",
		"aiSettings.maxBotsIncludeHumans 1", "aiSettings.setMaxNBots 48", "aiSettings.setBotSkill 0.85"};
	Menu menu;
	menu.maxBots = 16;
	menu.skill = 0.25f;
	{ // no override: the menu's
		game::BotSettings s;
		scripts(s, vanilla);
		CHECK(s.startSingleplay(menu, 1) == 15 && near(s.skill, 0.25f) && s.maxBots == 16);
	}
	{ // override: the scripts', the player counted or not
		game::BotSettings s;
		scripts(s, remaster);
		CHECK(s.startSingleplay(menu, 1) == 47 && near(s.skill, 0.85f) && s.maxBots == 48);
		CHECK(s.startSingleplay(menu, 0) == 48); // --director
		scripts(s, {"aiSettings.maxBotsIncludeHumans 0"});
		CHECK(s.startSingleplay(menu, 1) == 48);
		scripts(s, {"aiSettings.setAutoSpawnBots 0"});
		CHECK(s.startSingleplay(menu, 1) == 0);
	}
	{ // a count and a skill of its own stay, whatever the scripts say
		game::BotSettings s;
		scripts(s, remaster);
		Menu given = menu;
		given.count = 60;
		CHECK(s.startSingleplay(given, 1) == 60 && s.maxBots == 60 && near(s.skill, 0.85f));
		given.count = 5;
		given.skillGiven = true;
		CHECK(s.startSingleplay(given, 1) == 5 && near(s.skill, 0.25f));
	}
}

namespace {
// A second group for EU (setGroup 7), of `points` points 3 m apart.
void addGroup(Field& field, int points)
{
	world::ObjectTemplate* spawn = field.templates.create("SpawnPoint", "sp_b");
	spawn->settings()["controlPointId"] = "2";
	spawn->settings()["group"] = "7";
	for (int i = 0; i < points; ++i) {
		field.objects.create(spawn, {-60, 0, 3.0f * static_cast<float>(i)})->setControlPointId(2);
	}
}
} // namespace

// More bots than points: each waits for a free one, chooses again and is
// alive in the end, none on another's point; the count that starts is the
// count that lives.
TEST(Bots_FirstSpawnWaitsForAFreePoint)
{
	Field field([](Field& f) { addGroup(f, 2); });
	field.world->setGameMode("gpm_sp"); // where bots wait
	field.world->autoRespawn = true;
	game::BotSettings settings;
	game::BotManager bots(*field.world, settings);
	std::vector<int> ids;
	for (int i = 0; i < 8; ++i) {
		ids.push_back(field.world->addPlayer("Eu", 2, true));
		field.world->joinAiSquad(ids.back());
	}
	std::set<int> up;
	bool waited = false;
	for (int tick = 0; tick < 300 && up.size() < ids.size(); ++tick) {
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
		std::vector<physics::Vec3> fresh;
		for (int id : ids) {
			game::GameWorld::PlayerInfo info;
			field.world->playerInfo(id, info);
			if (info.alive && up.insert(id).second) {
				for (const physics::Vec3& other : fresh) {
					CHECK(physics::lengthSquared(other - info.position) > 1);
				}
				fresh.push_back(info.position);
				field.move(id, 60.0f + 4.0f * static_cast<float>(id), 60); // off its point
			}
		}
		CHECK(fresh.size() <= 3); // three points in the two groups
		waited = waited || up.size() < ids.size();
	}
	CHECK(waited);
	CHECK(up.size() == ids.size());
}

// A group that can't take the bot when its wait ends is cleared and the AI
// chooses again; it never spawns outside the group chosen. Someone on the
// point: it waits.
TEST(Bots_RespawnGroupTakenThenFree)
{
	Field field;
	field.world->setGameMode("gpm_sp"); // where bots wait
	field.world->autoRespawn = true;
	field.world->setSpawnTime(1);
	game::BotSettings settings;
	game::BotManager bots(*field.world, settings);
	const int id = field.soldier(2, true, -80, 0);
	const int guard = field.soldier(2, false, 30, 30);
	bots.update(1 / 30.0f);
	game::GameWorld::PlayerInfo info;
	field.world->playerInfo(id, info);
	field.world->setHitPoints(info.soldier, 0);
	bots.update(1 / 30.0f);
	const int group = field.world->spawnGroupChoice(id);
	CHECK(group >= 0);
	field.move(guard, 0, 0); // on EU's only point
	for (int tick = 0; tick < 90; ++tick) {
		field.world->tick(1 / 30.0f);
		bots.update(1 / 30.0f);
	}
	field.world->playerInfo(id, info);
	CHECK(!info.alive && field.world->spawnGroupChoice(id) == -1);
	CHECK(field.world->spawnableGroups(2, guard).size() == 1); // a human may still take it
	CHECK(field.world->spawnableGroups(2, id).empty());
	CHECK(field.world->spawnGroupAvailable(group, id)); // what a host tells its clients: active
	field.move(guard, 30, 30);
	for (int tick = 0; tick < 5; ++tick) {
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
	}
	field.world->playerInfo(id, info);
	CHECK(info.alive && field.world->spawnGroupChoice(id) == group);
}

// A point held for good. In the modes the original runs bots in, a bot waits
// for as long as it takes; in the others, where it has none and the meshes
// miss whole bases, it spawns all the same, and so again after a death.
TEST(Bots_WaitForAFreePointInTheOriginalsBotModes)
{
	for (const char* mode : {"gpm_sp", "gpm_coop", "gpm_cq", "gpm_ti"}) {
		const bool waits = std::string(mode) == "gpm_sp" || std::string(mode) == "gpm_coop";
		Field field;
		field.world->setGameMode(mode);
		field.world->autoRespawn = true;
		field.world->setSpawnTime(1);
		game::BotSettings settings;
		game::BotManager bots(*field.world, settings);
		const int guard = field.soldier(2, false, 0, 0); // on EU's only point
		const int id = field.world->addPlayer("Eu", 2, true);
		const auto run = [&](float seconds, bool held) {
			game::GameWorld::PlayerInfo info;
			for (int tick = 0; tick < static_cast<int>(seconds * 30); ++tick) {
				bots.update(1 / 30.0f);
				field.world->tick(1 / 30.0f);
				field.move(guard, held ? 0.0f : 30.0f, 0);
			}
			field.world->playerInfo(id, info);
			return info;
		};
		CHECK(run(waits ? 60.0f : 2.0f, true).alive == !waits);
		const game::GameWorld::PlayerInfo info = run(2, false);
		CHECK(info.alive);
		field.world->setHitPoints(info.soldier, 0);
		CHECK(run(waits ? 60.0f : 3.0f, true).alive == !waits);
		CHECK(run(3, false).alive);
	}
}

// The countdown's reset while bots wait: they sit it out, choose among the
// new groups and all spawn, none before its end.
TEST(Bots_CountdownResetWhileWaiting)
{
	Field field([](Field& f) { addGroup(f, 3); });
	field.world->setGameMode("gpm_sp"); // where bots wait
	field.world->autoRespawn = true;
	game::BotSettings settings;
	game::BotManager bots(*field.world, settings);
	std::vector<int> ids;
	for (int i = 0; i < 4; ++i) {
		ids.push_back(field.world->addPlayer("Eu", 2, true));
		field.world->holdSpawn(ids.back(), 1);
	}
	const auto run = [&](int ticks) {
		int alive = 0;
		for (int tick = 0; tick < ticks; ++tick) {
			bots.update(1 / 30.0f);
			field.world->tick(1 / 30.0f);
		}
		for (int id : ids) {
			game::GameWorld::PlayerInfo info;
			field.world->playerInfo(id, info);
			alive += info.alive;
		}
		return alive;
	};
	CHECK(run(15) == 0);
	field.world->restartPlayers(1);
	field.world->resetRound();
	for (int id : ids) {
		CHECK(field.world->spawnGroupChoice(id) == -1);
	}
	CHECK(run(27) == 0);
	CHECK(run(10) == 4);
}

// No control point's group in a strategic area (here none has an area): a
// bot still spawns, at one of the groups there are.
TEST(Bots_SpawnsWithoutAnAreaForItsGroups)
{
	Field field([](Field& f) { addGroup(f, 1); });
	field.world->autoRespawn = true;
	game::BotSettings settings;
	ai::StrategicArea box;
	box.name = "box";
	box.box = true;
	settings.strategy.areas.push_back(box);
	game::BotManager bots(*field.world, settings);
	const int id = field.world->addPlayer("Eu", 2, true);
	bots.update(1 / 30.0f);
	CHECK(field.world->spawnGroupChoice(id) >= 0);
	field.world->tick(1 / 30.0f);
	game::GameWorld::PlayerInfo info;
	field.world->playerInfo(id, info);
	CHECK(info.alive);
}

// Both groups of one control point get chosen: the group is the choice,
// not its control point.
TEST(Bots_RespawnChoosesAmongGroups)
{
	Field field([](Field& f) { addGroup(f, 1); });
	game::BotSettings settings;
	settings.maxBots = 64;
	game::BotManager bots(*field.world, settings);
	std::set<int> chosen;
	for (int i = 0; i < 40; ++i) {
		field.world->addPlayer("Eu", 2, true);
	}
	bots.update(1 / 30.0f);
	for (const game::GameWorld::PlayerInfo& p : field.world->playerList()) {
		CHECK(bots.respawnPoint(p.id) == 2);
		chosen.insert(field.world->spawnGroupChoice(p.id));
	}
	CHECK(chosen.size() == 2 && !chosen.count(-1));
}

// SAI steps 10 / 11 (0x100a0420, 0x100a09c0): the shares by Aggression and
// the running split.
TEST(Bots_AggressionSplit)
{
	float a = 0, d = 0;
	ai::aggressionShares(0.7f, 0, 2, 1, a, d);
	CHECK(a == 1 && d == 0); // nothing held: all attack
	ai::aggressionShares(0.7f, 3, 0, 0, a, d);
	CHECK(a == 0 && d == 1); // all held: all defend
	ai::aggressionShares(0.7f, 1, 1, 1, a, d);
	CHECK(near(a, 0.7f) && near(d, 0.3f));
	CHECK(ai::assignsAttack(0.7f, 0.3f, 0, 0));
	CHECK(!ai::assignsAttack(0.4f, 0.6f, 0, 0));
	CHECK(ai::assignsAttack(0.7f, 0.3f, 2, 1));  // 2/3 <= 0.7
	CHECK(!ai::assignsAttack(0.7f, 0.3f, 3, 1)); // 3/4 > 0.7
	CHECK(ai::assignsAttack(1, 0, 5, 0));
	CHECK(!ai::assignsAttack(0, 1, 0, 3));
}

// The squad manager's strike spots (0x10088040, 0x100880e0, 0x100bfcb0,
// 0x10088f20): a strike EU's commander calls on its own squad sends the
// bots 45 m out from it at once (the first way tried, straight out, on no
// mesh here); PAC's strike there reaches them only after its 12.5..25 s;
// after 25 s the spot goes and they get their goals again.
TEST(Bots_SquadLeavesAStrikeSpot)
{
	Field field;
	game::BotSettings settings;
	game::BotManager bots(*field.world, settings);
	std::vector<int> team;
	for (int i = 0; i < 3; ++i) {
		const int id = field.world->addPlayer("Eu", 2, true);
		field.world->joinSquad(id, 1);
		field.world->spawnSoldier(id);
		field.move(id, -10.0f + static_cast<float>(i) * 3, 0);
		team.push_back(id);
	}
	for (int tick = 0; tick < 18 * 7; ++tick) {
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
	}
	// PAC's strike on them: not known to EU yet.
	bots.noteStrike(1, {-5, 0, 0});
	bots.updateSquadNow(2, 1);
	physics::Vec3 at;
	for (int id : team) {
		CHECK(!bots.formationGoal(id, at) || std::fabs(std::sqrt(horizontal2(at - physics::Vec3 {-5, 0, 0})) - 45) > 1);
	}
	// EU's own: every bot heads 45 m out, along the way from the spot to it.
	bots.noteStrike(2, {-5, 0, 0});
	bots.updateSquadNow(2, 1);
	for (int id : team) {
		game::GameWorld::PlayerInfo info;
		field.world->playerInfo(id, info);
		CHECK(bots.formationGoal(id, at));
		CHECK(std::fabs(std::sqrt(physics::lengthSquared(at - physics::Vec3 {-5, 0, 0})) - 45) < 0.1f);
		const physics::Vec3 out = info.position - physics::Vec3 {-5, 0, 0};
		CHECK(out.x * (at.x + 5) + out.z * at.z > 0);
	}
	// 25 s on the spot has gone: given their goals again.
	for (int tick = 0; tick < 30 * 26; ++tick) {
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
	}
	const game::BotManager::Squad* squad = bots.squad(2, 1);
	CHECK(squad != nullptr);
	for (const auto& m : squad->members) {
		CHECK(!m.escaping || horizontal2(m.at - physics::Vec3 {-5, 0, 0}) < 40 * 40);
	}
}

// A human member lagging (0x100f4f30): a human of the squad 40 m behind
// the leader, farther from the order than the squad's spot, lags for
// 10..20 s and the formation isn't together; a bot there never lags.
TEST(Bots_HumanMemberLagsBehind)
{
	Field field;
	game::BotSettings settings;
	game::BotManager bots(*field.world, settings);
	const int leader = field.world->addPlayer("Eu", 2, true);
	field.world->joinSquad(leader, 1);
	field.world->spawnSoldier(leader);
	field.move(leader, -60, 0);
	const int mate = field.world->addPlayer("Eu2", 2, true);
	field.world->joinSquad(mate, 1);
	field.world->spawnSoldier(mate);
	field.move(mate, -57, 0);
	for (int tick = 0; tick < 18 * 7; ++tick) {
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
	}
	const game::BotManager::Squad* squad = bots.squad(2, 1);
	CHECK(squad && squad->state == 2);
	// The human joins and stands 40 m behind (the order is PAC's point, east).
	CHECK(field.world->spawnPlayer(2) != nullptr);
	const int human = field.world->localPlayer();
	field.world->joinSquad(human, 1);
	field.move(leader, -60, 0);
	field.move(mate, -57, 0);
	field.move(human, -100, 0);
	bots.update(1 / 30.0f);
	bots.updateSquadNow(2, 1);
	bots.updateSquadNow(2, 1);
	CHECK(squad->members.size() == 3);
	bool humanLags = false, botLags = false;
	float until = 0;
	for (const ai::FormationSlot& s : squad->formation.slots) {
		if (s.used && s.member == human) {
			humanLags = s.lagging;
			until = s.lagUntil;
		}
		botLags = botLags || (s.used && s.member == mate && s.lagging);
	}
	const game::BotManager::SquadMember* m = nullptr;
	for (const auto& member : squad->members) {
		m = member.player == human ? &member : m;
	}
	std::printf("  the human's slot time %.0f, lagging %d until %.1f s from now\n", m ? m->eta : -1.0f, humanLags,
		until - bots.time());
	CHECK(humanLags && !botLags && !squad->formation.together);
	CHECK(until - bots.time() >= 9.9f && until - bots.time() <= 20.1f);
	// Up with the others: no longer lagging, together again.
	field.move(human, -63, 2);
	bots.update(1 / 30.0f);
	bots.updateSquadNow(2, 1);
	bots.updateSquadNow(2, 1);
	for (const ai::FormationSlot& s : squad->formation.slots) {
		CHECK(!(s.used && s.member == human && s.lagging));
	}
	CHECK(squad->formation.together);
}

// The bot manager's slots 16 and 24 (game events 7 and 0xb): a bot whose
// teammate it killed says "sorry" (9, channel 6) at once (0x100c60c0).
TEST(Bots_TeamKillSaysSorry)
{
	Field field;
	game::BotSettings settings;
	game::BotManager bots(*field.world, settings);
	const int killer = field.soldier(2, true, -60, 0);
	const int victim = field.soldier(2, true, -55, 0);
	for (int tick = 0; tick < 10; ++tick) {
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
	}
	game::GameWorld::PlayerInfo info;
	field.world->playerInfo(victim, info);
	field.world->applyDamage(info.soldier, 1000, killer);
	bool sorry = false;
	for (int tick = 0; tick < 10; ++tick) {
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
	}
	for (const auto& r : bots.radioSent(killer)) {
		sorry = sorry || (r.type == 9 && r.channel == 6);
	}
	field.world->playerInfo(killer, info);
	CHECK(info.teamKills == 1);
	CHECK(sorry);
	for (const auto& r : bots.radioSent(victim)) {
		CHECK(r.type != 9);
	}
}

// An assault kit with a defibrillator for the EU side.
static void defibrillatorKit(Field& f)
{
	f.templates.registerType(6, "Kit");
	world::ObjectTemplate* defib = f.templates.create("GenericFireArm", "unl_defibrillator");
	defib->settings()["itemIndex"] = "5";
	defib->settings()["projectileTemplate"] = "shock";
	defib->settings()["velocity"] = "60";
	defib->settings()["ammo.magSize"] = "1";
	defib->settings()["ammo.reloadTime"] = "0.6";
	world::ObjectTemplate* shock = f.templates.create("GenericProjectile", "shock");
	shock->settings()["damage"] = "1000";
	shock->settings()["damageMandownSoldiers"] = "1";
	shock->settings()["collision.resurrectDamage"] = "20000";
	shock->settings()["collision.restoreHP"] = "120";
	shock->settings()["timeToLive"] = "CRD_NONE/0.05/0/0";
	world::ObjectTemplate* kit = f.templates.create("Kit", "EU_Assault");
	kit->children().push_back({"eu_ar_rifle", {}, {}});
	kit->children().push_back({"unl_defibrillator", {}, {}});
}

// Game event 7 (the soldier's revive, 0x00587b90 event 0x19 ->
// 0x100c5f00): the revived bot says "thankyou" (8, channel 6) a second
// later.
TEST(Bots_RevivedBotSaysThankYou)
{
	Field field(defibrillatorKit);
	game::BotSettings settings;
	game::BotManager bots(*field.world, settings);
	CHECK(field.world->spawnPlayer(2) != nullptr);
	const int bot = field.world->addPlayer("Mate", 2, true);
	CHECK(field.world->spawnSoldier(bot));
	game::GameWorld::PlayerInfo info, me;
	field.world->playerInfo(field.world->localPlayer(), me);
	field.world->playerInfo(bot, info);
	field.world->setSoldierPosition(info.soldier, me.position + physics::Vec3 {0, 0, 1.0f});
	field.world->setSpawnTime(30);
	bots.update(1 / 30.0f);
	field.world->setHitPoints(info.soldier, 0);
	bots.update(1 / 30.0f);
	game::SoldierInput input;
	input.selectItem = 5;
	field.world->setPlayerInput(input);
	field.world->tick(1 / 30.0f);
	input = {};
	input.fire = true;
	input.aimPitch = -58; // down at the body (0.92 m out from the 1.47 m standing eye)
	field.world->setPlayerInput(input);
	for (int i = 0; i < 5; ++i) {
		field.world->tick(1 / 30.0f);
		bots.update(1 / 30.0f);
	}
	field.world->playerInfo(bot, info);
	CHECK(info.alive && !info.manDown);
	field.world->setPlayerInput({});
	bool thanks = false;
	float at = -1;
	for (int i = 0; i < 45; ++i) {
		field.world->tick(1 / 30.0f);
		bots.update(1 / 30.0f);
		for (const auto& r : bots.radioSent(bot)) {
			if (r.type == 8 && r.channel == 6 && !thanks) {
				thanks = true;
				at = r.at;
			}
		}
	}
	CHECK(thanks);
	std::printf("  thankyou at %.2f s\n", at);
}

// A dead or downed bot keeps its place in the plan execution's round robin and its turn is used up, so the
// others' turns stay where they were, and so are its own once it is revived (AIDLL 0x100c9204: the count is
// the whole list's; 0x100c79f0, 0x100c5ea0: neither a death nor a man down takes the entry out; 0x100c9586:
// a dead one is passed over, the cursor and the turns spent moving on).
TEST(Bots_DeadBotKeepsItsTurn)
{
	enum Fate { Lives, Dies, GoesDown };
	const auto turns = [](Fate fate) { // per frame, which of five bots executed; the middle one falls at frame 10
		Field field(defibrillatorKit);
		field.world->setManDownTime(fate == Dies ? 0.0f : 15.0f);
		field.world->setSpawnTime(30);
		game::BotSettings settings;
		game::BotManager bots(*field.world, settings);
		CHECK(field.world->spawnPlayer(2) != nullptr);
		game::GameWorld::PlayerInfo info, me;
		field.world->playerInfo(field.world->localPlayer(), me);
		std::vector<int> ids;
		for (int i = 0; i < 5; ++i) {
			ids.push_back(field.soldier(2, true, me.position.x + (i == 2 ? 0 : 40.0f + 5 * i), me.position.z + 1));
		}
		std::vector<std::string> frames;
		for (int frame = 0; frame < 60; ++frame) {
			field.world->playerInfo(ids[2], info);
			if (frame == 10 && fate != Lives) {
				field.world->setHitPoints(info.soldier, 0);
			}
			game::SoldierInput input; // the medic: the paddles out, then a shock down at the body
			input.selectItem = frame == 30 ? 5 : 0;
			input.fire = frame > 30 && fate == GoesDown && !info.alive;
			input.aimPitch = -58;
			field.world->setPlayerInput(input);
			field.world->tick(1 / 30.0f);
			bots.update(1 / 30.0f);
			std::string executed;
			for (const int id : ids) {
				field.world->playerInfo(id, info);
				executed += !info.alive ? '-' : game::BotManagerTestAccess::bot(bots, id).skips == 0 ? 'x' : '.';
			}
			frames.push_back(executed);
		}
		return frames;
	};
	const auto lives = turns(Lives);
	for (const Fate fate : {Dies, GoesDown}) {
		const auto falls = turns(fate);
		int away = 0, shifted = 0;
		for (size_t frame = 0; frame < lives.size(); ++frame) {
			away += falls[frame][2] == '-';
			for (size_t i = 0; i < 5; ++i) {
				shifted += falls[frame][i] != '-' && falls[frame][i] != lives[frame][i];
			}
		}
		std::printf("  %s: away %d frames, %d turns shifted\n", fate == Dies ? "dead" : "down, revived", away, shifted);
		CHECK(shifted == 0);
		CHECK(fate == Dies ? away == 50 : away > 20 && falls.back()[2] != '-');
	}
}

// The quota's skip leaves the inputs (0x10098c00 called with 0): an automatic's trigger (TriggerContinously
// 0x1008ecd0) stays down to the bot's next turn, so a gun with a fireStartDelay fires; the other triggers are
// pressed on one turn and let go on the next. `bots` counts the unspawned ones, whose turns are spent too.
TEST(Bots_AutomaticHeldOverSkippedTurns)
{
	struct Case {
		const char* name;
		const char* rates; // fire.addFireRate: 0 single, 1 burst, 2 automatic
		const char* delay; // fire.fireStartDelay
		bool forget;       // the AI weapon's FireAndForget
		bool held;
	};
	for (const Case& c : {Case {"automatic", "2", "0", false, true}, Case {"spin-up", "2", "0.5", false, true},
			 Case {"single", "0", "0", false, false}, Case {"burst", "1", "0", false, false}, Case {"fire and forget", "2", "0", true, false}}) {
		for (const int count : {1, 2, 3, 16}) {
			Field field;
			world::ObjectTemplate* rifle = field.templates.find("eu_ar_rifle");
			rifle->settings()["fire.addFireRate.list"] = c.rates;
			rifle->settings()["fire.fireStartDelay"] = std::string("CRD_NONE/") + c.delay + "/0/0";
			rifle->settings()["ammo.magSize"] = "1000";
			Console console;
			game::BotSettings settings = scriptedSettings(console);
			std::string out;
			for (const char* line : {"weaponTemplate.create eu_ar_rifle", "weaponTemplate.maxRange 100", "weaponTemplate.setStrength Infantry 5"}) {
				console.execute(line, out);
			}
			if (c.forget) {
				console.execute("weaponTemplate.weaponType FireAndForget", out);
			}
			settings.maxBots = 64;
			game::BotManager bots(*field.world, settings);
			const int bot = field.soldier(2, true, 0, 0);
			for (int i = 1; i < count; ++i) {
				field.world->addPlayer("Filler" + std::to_string(i), 2, true);
			}
			const int enemy = field.soldier(1, false, 0, 15);
			game::GameWorld::PlayerInfo info;
			field.world->playerInfo(enemy, info);
			field.world->setHitPoints(info.soldier, 1e9f);
			int skipped = 0, kept = 0, turns = 0, wanted = 0, longest = 0, hold = 0;
			for (int tick = 0; tick < 30 * 8; ++tick) {
				bots.update(1 / 30.0f);
				const auto& b = game::BotManagerTestAccess::bot(bots, bot);
				field.world->playerInfo(bot, info);
				if (b.skips == 0) {
					++turns;
					wanted += b.lastInput.fire;
					CHECK(info.firing == b.lastInput.fire);
				} else if (b.lastInput.fire) {
					++skipped;
					kept += info.firing;
				}
				hold = info.firing ? hold + 1 : 0;
				longest = std::max(longest, hold);
				field.world->tick(1 / 30.0f);
			}
			std::printf("  %s, %d bots: %d rounds, fire on %d of %d turns, kept on %d of %d skips, held %d ticks\n", c.name, count,
				field.fired(bot), wanted, turns, kept, skipped, longest);
			CHECK(wanted > 0 && field.fired(bot) > 0);
			CHECK((skipped > 0) == (count != 2)); // two bots run every frame
			CHECK(kept == (c.held ? skipped : 0));
			CHECK(c.held ? longest > 30 : longest <= 1);
		}
	}
}

// A held trigger comes up at the bot's own next turn when its target dies or is lost, and no later than the next
// frame when the weapon in hand changes or the bot dies; the next life starts with it up.
TEST(Bots_HeldTriggerLetsGo)
{
	enum End { TargetDies, TargetLost, WeaponChanges, Respawns, Revived };
	for (const End end : {TargetDies, TargetLost, WeaponChanges, Respawns, Revived}) {
		for (const int count : {1, 2, 3}) {
			Field field([](Field& f) {
				defibrillatorKit(f);
				world::ObjectTemplate* rifle = f.templates.find("eu_ar_rifle");
				rifle->settings()["ammo.magSize"] = "1000";
				rifle->settings()["fire.addFireRate.list"] = "2";
			});
			field.world->setManDownTime(end == Revived ? 15.0f : 0.0f);
			field.world->setSpawnTime(1);
			Console console;
			game::BotSettings settings = scriptedSettings(console);
			std::string out;
			for (const char* line : {"weaponTemplate.create eu_ar_rifle", "weaponTemplate.maxRange 100", "weaponTemplate.setStrength Infantry 5"}) {
				console.execute(line, out);
			}
			game::BotManager bots(*field.world, settings);
			CHECK(field.world->spawnPlayer(2) != nullptr); // the medic
			const int bot = field.soldier(2, true, 0, 0);
			for (int i = 1; i < count; ++i) {
				field.world->addPlayer("Filler" + std::to_string(i), 2, true);
			}
			const int enemy = field.soldier(1, false, 0, 15);
			game::GameWorld::PlayerInfo info, other;
			field.world->playerInfo(enemy, other);
			field.world->setHitPoints(other.soldier, 1e9f);
			const auto down = [&] {
				field.world->playerInfo(bot, info);
				return info.firing;
			};
			int hold = 0;
			for (int tick = 0; tick < 30 * 8 && hold < 20; ++tick) {
				bots.update(1 / 30.0f);
				// Ends on one of its turns: the next frame would hold it.
				hold = down() && (hold < 19 || game::BotManagerTestAccess::bot(bots, bot).skips == 0) ? hold + 1 : down() ? hold : 0;
				if (hold < 20) {
					field.world->tick(1 / 30.0f);
				}
			}
			CHECK(hold == 20);
			const int before = field.fired(bot);
			const float look = info.aimPitch;
			CHECK(std::fabs(look) > 0.1f);
			if (end == WeaponChanges) {
				game::SoldierInput input = bots.lastInputFor(bot);
				input.selectItem = 5;
				field.world->setInput(bot, input);
			} else if (end == TargetDies) {
				field.world->setHitPoints(other.soldier, 0);
			} else if (end == TargetLost) {
				field.move(enemy, 0, -900);
			} else {
				field.world->autoRespawn = end == Respawns;
				field.world->setHitPoints(info.soldier, 0);
			}
			field.world->tick(1 / 30.0f);
			if (end == TargetDies || end == TargetLost || end == WeaponChanges) {
				int frames = 0; // until it is up
				for (; frames < 90; ++frames) {
					bots.update(1 / 30.0f);
					const auto& b = game::BotManagerTestAccess::bot(bots, bot);
					CHECK(!down() || b.lastInput.fire); // never outlasts the bot's own wish
					if (!info.firing) {
						break;
					}
					field.world->tick(1 / 30.0f);
				}
				std::printf("  %s, %d bots: up after %d frames\n", end == TargetDies ? "target dies" : end == TargetLost ? "target lost" : "weapon changes", count, frames);
				CHECK(end == TargetLost ? frames < 90 : frames <= (end == TargetDies ? 1 : 0));
				continue;
			}
			// A round before the new life's first turn is the old life's press.
			bool stale = false, back = false;
			int inputs = 0;
			for (int tick = 0; tick < 30 * 6 && !back; ++tick) {
				if (end == Revived) {
					game::GameWorld::PlayerInfo me;
					field.world->playerInfo(field.world->localPlayer(), me);
					field.world->setSoldierPosition(me.soldier, info.position + physics::Vec3 {0, 0, -1});
					game::SoldierInput input;
					input.selectItem = tick == 5 ? 5 : 0;
					input.fire = tick > 15;
					input.aimPitch = -58;
					field.world->setPlayerInput(input);
				}
				bots.update(1 / 30.0f);
				if (tick == 0) {
					CHECK(!down() && !info.alive && near(info.aimPitch, look, 0.01f)); // the body's look stays
				}
				field.world->tick(1 / 30.0f); // respawned or revived, and stepped
				stale = down() || stale;
				inputs += info.firing;
				back = info.alive;
			}
			std::printf("  %s, %d bots: back %d, old press %d, rounds since its death %d\n", end == Respawns ? "respawns" : "revived", count, back, inputs, field.fired(bot) - before);
			CHECK(back);
			CHECK(!stale && field.fired(bot) <= before + 1); // one may leave as it is hit
		}
	}
}

// Only the simple fire plan stops at heat 0.8 (0x100777a0, the condition 0x100d9000 on the chosen weapon); a guided
// weapon's statements have no heat condition (0x1007a2e6, 0x1007cc27 -> 0x100781e0). So the walkers' rockets on
// PIAltFire neither wait for the hot gun on PIFire nor spare themselves the overheat; nor does static_ap, whose one
// guided gun is on PIFire. Their trigger is pressed on one turn and let go on the next (0x1008f751), the gun's is held.
TEST(Bots_SeatRocketsIgnoreTheGunsHeat)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	for (const int run : {1, 2, 3, 16, -1, -2, -3, -16}) {
		const bool alone = run < 0; // no gun beside the rockets
		const int count = std::abs(run), index = alone ? 0 : 1;
		CarField field(gameDir);
		field.templates.create("GenericProjectile", "bullet")->settings()["damage"] = "1";
		field.templates.create("Soldier", "pac_light_soldier")->settings()["armor.maxHitPoints"] = "100";
		field.addCar("car_c", alone ? "car_rockets" : "car_gun");
		field.templates.create("GenericFireArm", alone ? "car_gun" : "car_rockets")->settings()["projectileTemplate"] = "bullet";
		if (!alone) {
			field.templates.find("car_c_base")->children().push_back({"car_rockets", {0, 0.1f, 0}, {}});
		}
		// The PAC walker's rates and heat, but the gun cools ten times slower: 6 s from 0.8 down to 0.5.
		const std::vector<std::pair<const char*, std::vector<std::pair<const char*, const char*>>>> guns = {
			{"car_gun", {{"fire.fireInput", "PIFire"}, {"fire.roundsPerMinute", "450"}, {"heatAddWhenFire", "0.05"},
							{"coolDownPerSec", "0.05"}, {"overheatPenalty", "2.5"}}},
			{"car_rockets", {{"fire.fireInput", alone ? "PIFire" : "PIAltFire"}, {"fire.roundsPerMinute", "225"}, {"heatAddWhenFire", "0.33"},
								{"coolDownPerSec", "0.2"}, {"overheatPenalty", "1.25"}, {"target.targetSystem", "TSWireGuided"}}}};
		std::string out;
		for (const auto& [name, settings] : guns) {
			auto& s = field.templates.find(name)->settings();
			s["velocity"] = "300";
			s["ammo.magSize"] = "-1";
			s["aiTemplate"] = name;
			for (const auto& [key, value] : settings) {
				s[key] = value;
			}
			for (const std::string& line : {std::string("weaponTemplate.create ") + name, std::string("weaponTemplate.maxRange 100"),
					 std::string("weaponTemplate.allowedDeviation 16")}) {
				field.console.execute(line, out);
			}
		}
		for (const char* line : {"aiSettings.setBotSkill 1", "aiSettings.setBehaviourModifier Fire 7.5",
				 "aiSettings.createBehaviourModifiers UnitWeights", "aiSettings.setBehaviourModifier Idle 1.0",
				 "aiSettings.setBehaviourModifier Change 1.0", "aiSettings.setBehaviourModifier Fire 1.0",
				 "aiSettings.setVehicleBehaviour Fixed Fire BBFireInfantery BBPFireInfantery 4 UCUnion UnitWeights",
				 "aiSettings.setViewDistance 200"}) {
			field.console.execute(line, out);
		}
		field.settings.maxBots = 64;
		const uint32_t id = field.car("car_c", 3, 0);
		const int driver = field.soldier("Driver", false, 0, 0);
		const int gunner = field.soldier("Gunner", true, 0, 1);
		for (int i = 1; i < count; ++i) {
			field.world->addPlayer("Filler" + std::to_string(i), 2, true);
		}
		field.ticks(90);
		field.board(driver, 0);
		field.board(gunner, 1);
		CHECK(field.info(gunner).vehicle == id && field.info(gunner).seat == 1);
		const int enemy = field.world->addPlayer("Enemy", 1, false);
		field.world->spawnSoldier(enemy);
		const physics::Vec3 at = field.info(gunner).position;
		field.world->setSoldierPosition(field.info(enemy).soldier, {at.x + 12, 0, at.z + 16});
		field.world->setHitPoints(field.info(enemy).soldier, 1e9f);
		const auto seats = field.world->vehicleSeats(id);
		game::BotManager bots(*field.world, field.settings);
		const auto& b = game::BotManagerTestAccess::bot(bots, gunner);
		const auto arm = [&](int i) { return field.world->seatFireArm(id, 1, i); };
		const auto strengths = [&](float gun, float rockets) {
			bots.liveSettings().weapons["car_gun"].strength.fill(gun);
			bots.liveSettings().weapons["car_rockets"].strength.fill(rockets);
		};
		const bool built = seats.size() == 2 && static_cast<int>(seats[1].weapons.size()) == index + 1
			&& seats[1].weapons.back().weapon == "car_rockets" && arm(index);
		CHECK(built);
		if (!built) {
			return;
		}
		if (!alone) { // the gun, not guided, stops at 0.8 short of its overheat
			strengths(10, 0);
			for (int tick = 0; tick < 30 * 20 && !b.heatStop; ++tick) {
				field.ticks(1, &bots);
			}
			CHECK(b.heatStop && arm(0)->heat() >= 0.75f && arm(0)->heat() < 1);
		}
		// The rockets then, with the gun still hot.
		strengths(0, 10);
		int chosen = 0;
		for (; chosen < 90 && b.seatWeapon != index; ++chosen) {
			field.ticks(1, &bots);
		}
		const float gunHeat = alone ? 0 : arm(0)->heat();
		CHECK(b.seatWeapon == index && (alone || gunHeat > 0.55f));
		int first = arm(index)->firedThisTick() ? 0 : -1, rockets = first + 1, overheated = -1, down = 0;
		for (int tick = 1; tick <= 30 * 5 && overheated < 0; ++tick) {
			field.ticks(1, &bots);
			down += alone ? b.lastInput.fire : b.lastInput.altFire;
			rockets += arm(index)->firedThisTick();
			first = first < 0 && arm(index)->firedThisTick() ? tick : first;
			overheated = arm(index)->overheated() ? tick : -1;
		}
		std::printf("  %d bots%s: gun at %.2f, the first rocket %d ticks after the choice, overheated after %d (%d rockets), the trigger down for %d ticks\n", count, alone ? ", no other gun" : "", gunHeat, first, overheated, rockets, down);
		CHECK(first >= 0 && first <= 10);
		CHECK(overheated > 0 && !b.heatStop);
		CHECK(down <= overheated / 2 + 3); // half the time, whatever the number of bots
	}
}

// The same on a seat, by either trigger and without the Enhanced settings: the transports' miniguns and the gunships'
// cannon spin up. Out of the seat between two turns, the bot holds nothing.
TEST(Bots_SeatAutomaticHeldOverSkippedTurns)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	for (const char* trigger : {"PIFire", "PIAltFire"}) {
		CarField field(gameDir);
		const bool alt = std::string(trigger) == "PIAltFire";
		field.templates.create("GenericProjectile", "bullet")->settings()["damage"] = "1";
		field.templates.create("Soldier", "pac_light_soldier")->settings()["armor.maxHitPoints"] = "100";
		field.addCar("car_c", "car_firearm_c");
		world::ObjectTemplate* gun = field.templates.find("car_firearm_c");
		gun->settings()["velocity"] = "300";
		gun->settings()["fire.roundsPerMinute"] = "600";
		gun->settings()["fire.fireStartDelay"] = "CRD_NONE/0.5/0/0";
		gun->settings()["fire.fireInput"] = trigger;
		gun->settings()["ammo.magSize"] = "-1";
		gun->settings()["aiTemplate"] = "car_firearm_c";
		if (alt) { // beside a gun on PIFire that is none of the AI's
			field.templates.create("GenericFireArm", "car_firearm_d")->settings()["projectileTemplate"] = "bullet";
			field.templates.find("car_c_base")->children().push_back({"car_firearm_d", {0, 0.1f, 0}, {}});
		}
		std::string out;
		for (const char* line : {"weaponTemplate.create car_firearm_c", "weaponTemplate.setStrength Infantry 5",
				 "weaponTemplate.maxRange 100", "weaponTemplate.allowedDeviation 2", "aiSettings.setBehaviourModifier Fire 7.5",
				 "aiSettings.createBehaviourModifiers UnitWeights", "aiSettings.setBehaviourModifier Idle 1.0",
				 "aiSettings.setBehaviourModifier Change 1.0", "aiSettings.setBehaviourModifier Fire 1.0",
				 "aiSettings.setVehicleBehaviour Fixed Fire BBFireInfantery BBPFireInfantery 4 UCUnion UnitWeights",
				 "aiSettings.setViewDistance 200"}) {
			field.console.execute(line, out);
		}
		const uint32_t id = field.car("car_c", 3, 0);
		const int driver = field.soldier("Driver", false, 0, 0);
		const int gunner = field.soldier("Gunner", true, 0, 1); // the only bot: every other frame is skipped
		field.ticks(90);
		field.board(driver, 0);
		field.board(gunner, 1);
		CHECK(field.info(gunner).vehicle == id && field.info(gunner).seat == 1);
		const int enemy = field.world->addPlayer("Enemy", 1, false);
		field.world->spawnSoldier(enemy);
		const physics::Vec3 at = field.info(gunner).position;
		field.world->setSoldierPosition(field.info(enemy).soldier, {at.x + 12, 0, at.z + 16});
		field.world->setHitPoints(field.info(enemy).soldier, 1e9f);
		game::BotManager bots(*field.world, field.settings);
		const auto& b = game::BotManagerTestAccess::bot(bots, gunner);
		const auto down = [&] { return alt ? field.info(gunner).altFiring : field.info(gunner).firing; };
		int skipped = 0, kept = 0, rounds = 0;
		for (int tick = 0; tick < 30 * 10 || b.skips != 0 || !down(); ++tick) {
			CHECK(tick < 30 * 20);
			if (tick >= 30 * 20) {
				return;
			}
			if (tick) {
				field.world->tick(1 / 30.0f);
				for (const game::Projectile& p : field.world->projectiles()) {
					rounds += p.player == gunner && p.age <= 1 / 30.0f + 1e-4f;
				}
			}
			bots.update(1 / 30.0f);
			if (b.skips != 0 && (b.lastInput.fire || b.lastInput.altFire)) {
				++skipped;
				kept += down();
			}
		}
		std::printf("  %s: %d rounds, kept on %d of %d skips\n", trigger, rounds, kept, skipped);
		CHECK(rounds > 0);
		CHECK(skipped > 30 && kept == skipped);
		game::SoldierInput input = b.lastInput;
		input.use = true;
		field.world->setInput(gunner, input);
		field.world->tick(1 / 30.0f);
		CHECK(field.info(gunner).vehicle == 0);
		bots.update(1 / 30.0f);
		CHECK(b.skips != 0 && !field.info(gunner).firing && !field.info(gunner).altFiring);
	}
}

// The guided plan's trigger is pressed on one turn and let go on the next (BAPATrigger 0x100d3110's release flag,
// 0x100784dd): a launcher busyUntilButtonRelease (eu_aa, as_aa: two rockets) fires the second one too, with two
// bots as well, when no skipped frame comes between.
TEST(Bots_GuidedLauncherFiresItsSecondRocket)
{
	for (const int count : {1, 2, 3, 16}) {
		Field field;
		world::ObjectTemplate* launcher = field.templates.find("eu_ar_rifle");
		launcher->settings()["target.targetSystem"] = "TSWireGuided"; // needs no lock
		launcher->settings()["fire.addFireRate.list"] = "0";
		launcher->settings()["fire.busyUntilButtonRelease"] = "1";
		launcher->settings()["fire.roundsPerMinute"] = "60";
		launcher->settings()["ammo.magSize"] = "2";
		launcher->settings()["ammo.reloadTime"] = "60";
		Console console;
		game::BotSettings settings = scriptedSettings(console);
		std::string out;
		for (const char* line : {"weaponTemplate.create eu_ar_rifle", "weaponTemplate.minRange 20", "weaponTemplate.maxRange 100",
				 "weaponTemplate.setStrength Infantry 5"}) {
			console.execute(line, out);
		}
		settings.maxBots = 64;
		game::BotManager bots(*field.world, settings);
		const int bot = field.soldier(2, true, 0, 0);
		for (int i = 1; i < count; ++i) {
			field.world->addPlayer("Filler" + std::to_string(i), 2, true);
		}
		const int enemy = field.soldier(1, false, 0, 35);
		game::GameWorld::PlayerInfo info;
		field.world->playerInfo(enemy, info);
		field.world->setHitPoints(info.soldier, 1e9f);
		int longest = 0, hold = 0;
		for (int tick = 0; tick < 30 * 8; ++tick) {
			bots.update(1 / 30.0f);
			field.world->playerInfo(bot, info);
			hold = info.firing ? hold + 1 : 0;
			longest = std::max(longest, hold);
			field.world->tick(1 / 30.0f);
		}
		std::printf("  %d bots: %d rockets, held %d ticks\n", count, field.fired(bot), longest);
		CHECK(field.fired(bot) == 2);
		CHECK(longest == 1);
	}
}

// The bots' wired launcher (as_av; eu_av with a batch of 4): one slow rocket short of its target, the reload drops it.
void wiredLauncher(Field& field, int batch)
{
	auto& launcher = field.templates.find("eu_ar_rifle")->settings();
	launcher["target.targetSystem"] = "TSWireGuided";
	launcher["target.disableGuidanceOnReload"] = "1";
	launcher["projectileTemplate"] = "missile";
	launcher["velocity"] = "6";
	launcher["fire.batchSize"] = std::to_string(batch);
	launcher["fire.addFireRate.list"] = "0";
	launcher["fire.busyUntilButtonRelease"] = "1";
	launcher["fire.roundsPerMinute"] = "60";
	launcher["fire.maxProjectilesInWorld"] = "8"; // numbers the rounds
	launcher["ammo.magSize"] = "1";
	launcher["ammo.reloadTime"] = "1";
	auto& missile = field.templates.create("GenericProjectile", "missile")->settings();
	missile["seek.targetType"] = "TTUnique";
	missile["seek.trackingDelay"] = "0.01";
	missile["follow.maxYaw"] = "0.45";
	missile["follow.maxPitch"] = "0.85";
	missile["gravityModifier"] = "0";
	missile["damage"] = "0";
	missile["timeToLive"] = "CRD_NONE/4/0/0";
}

game::BotSettings wiredSettings(Console& console)
{
	game::BotSettings settings = scriptedSettings(console);
	std::string out;
	for (const char* line : {"weaponTemplate.create eu_ar_rifle", "weaponTemplate.minRange 5", "weaponTemplate.maxRange 100",
			 "weaponTemplate.setStrength Infantry 5"}) {
		console.execute(line, out);
	}
	settings.maxBots = 64;
	return settings;
}

const game::Projectile* roundBySerial(const Field& field, uint32_t serial)
{
	for (const game::Projectile& p : field.world->projectiles()) {
		if (p.serial == serial && p.alive) return &p;
	}
	return nullptr;
}

// The guided plan's reload press (0x10079259) waits while the launcher's guided round flies (NOT 0x100da3c0): a wired
// rocket keeps its guidance to its end, then the bot reloads and fires again. A volley's guided round is its main one:
// with that gone the other three don't hold the reload.
TEST(Bots_WiredLauncherReloadsAfterItsRocket)
{
	for (const int batch : {1, 4}) {
		for (const int count : {1, 2, 3, 16}) {
			Field field;
			wiredLauncher(field, batch);
			Console console;
			game::BotManager bots(*field.world, wiredSettings(console));
			const int bot = field.soldier(2, true, 0, 0);
			for (int i = 1; i < count; ++i) {
				field.world->addPlayer("Filler" + std::to_string(i), 2, true);
			}
			game::GameWorld::PlayerInfo info;
			field.world->playerInfo(field.soldier(1, false, 0, 40), info);
			field.world->setHitPoints(info.soldier, 1e9f);
			uint32_t main = 0;
			int flown = 0, early = 0, lost = 0, left = 0, waited = -1, longest = 0;
			for (int tick = 0; tick < 30 * 20 && field.fired(bot) < 3; ++tick) {
				const int before = field.fired(bot);
				bots.update(1 / 30.0f);
				field.world->tick(1 / 30.0f);
				field.world->playerInfo(bot, info);
				if (field.fired(bot) > before) { // the volley's first round is its main one
					main = field.world->projectiles().back().serial - static_cast<uint32_t>(batch) + 1;
					flown = 0;
					waited = 0;
				} else if (const game::Projectile* round = main ? roundBySerial(field, main) : nullptr) {
					early += info.reloading;
					lost += round->wireLost;
					if (++flown == 45 && batch > 1) { // the main round hits something first
						const_cast<game::Projectile*>(round)->alive = false;
					}
				} else if (waited >= 0) {
					left = std::max(left, static_cast<int>(field.world->projectiles().size()));
					if (info.reloading) {
						waited = -1;
					} else {
						longest = std::max(longest, ++waited);
					}
				}
			}
			std::printf("  batch %d, %d bots: %d shots, reloading %d and unguided %d ticks under the main round, %d ticks after it (%d others flying)\n", batch,
				count, field.fired(bot), early, lost, longest, left);
			CHECK(early == 0);
			CHECK(lost == 0);
			CHECK(field.fired(bot) == 3);
			CHECK(longest < 30);
			CHECK(left == batch - 1);
		}
	}
}

// The wired rocket turns after a target that runs across, all the way and not only in the first ticks.
TEST(Bots_WiredRocketFollowsItsTarget)
{
	Field field;
	wiredLauncher(field, 1);
	Console console;
	game::BotManager bots(*field.world, wiredSettings(console));
	field.soldier(2, true, 0, 0);
	const int enemy = field.soldier(1, false, 0, 40);
	game::GameWorld::PlayerInfo info;
	field.world->playerInfo(enemy, info);
	field.world->setHitPoints(info.soldier, 1e9f);
	int flown = 0;
	uint32_t first = 0;
	float early = 0, late = 0;
	for (int tick = 0; tick < 600 && flown < 90; ++tick) {
		if (flown) {
			field.move(enemy, 0.1f * static_cast<float>(flown), 40); // 3 m/s
		}
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
		if (!first && !field.world->projectiles().empty()) {
			first = field.world->projectiles().front().serial;
		}
		if (const game::Projectile* rocket = first ? roundBySerial(field, first) : nullptr) {
			(++flown <= 15 ? early : late) = std::atan2(rocket->velocity.x, rocket->velocity.z) * 57.29578f;
		} else if (first) {
			break;
		}
	}
	std::printf("  the rocket's course: %.1f degrees after 15 ticks, %.1f after %d\n", early, late, flown);
	CHECK(flown == 90);
	CHECK(late - early > 5);
}

// The target's death in the rocket's flight ends the fire plan: with nobody else to fight the weapon handling
// (0x10099b70) reloads at once, rocket or not; with another target the next guided plan goes on steering. (1.51 does
// so when the bot thinks in the frame its plan ends. Else the default Idle plan, 0x1009a65e, runs until the next think
// and the bot reloads; so it does when a think swaps a running plan, 0x1009982c. Neither is modelled.)
TEST(Bots_WiredLauncherAfterItsTargetsDeath)
{
	for (const bool another : {false, true}) {
		Field field;
		wiredLauncher(field, 1);
		Console console;
		game::BotManager bots(*field.world, wiredSettings(console));
		field.templates.create("Kit", "test_wired_kit")->children().push_back({"eu_ar_rifle", {}, {}}); // its primary
		const int bot = field.world->addPlayer("Bot", 2, true);
		field.world->setKit(bot, "test_wired_kit", "us_light_soldier");
		field.world->spawnSoldier(bot);
		field.move(bot, 0, 0);
		const int enemy = field.soldier(1, false, 0, 40);
		if (another) {
			field.soldier(1, false, 4, 45);
		}
		game::GameWorld::PlayerInfo info;
		for (int tick = 0; tick < 300 && field.world->projectiles().empty(); ++tick) {
			bots.update(1 / 30.0f);
			field.world->tick(1 / 30.0f);
		}
		CHECK(field.world->projectiles().size() == 1);
		const int target = game::BotManagerTestAccess::bot(bots, bot).target;
		CHECK(another || target == enemy);
		field.world->playerInfo(target, info);
		field.world->setHitPoints(info.soldier, 0);
		int reloading = 0, lost = 0;
		for (int tick = 0; tick < 90 && !field.world->projectiles().empty(); ++tick) {
			bots.update(1 / 30.0f);
			field.world->tick(1 / 30.0f);
			field.world->playerInfo(bot, info);
			reloading += info.reloading;
			lost += !field.world->projectiles().empty() && field.world->projectiles().front().wireLost;
		}
		std::printf("  %s target: reloading %d ticks, unguided %d ticks\n", another ? "another" : "no other", reloading, lost);
		CHECK((reloading > 0) == !another);
		CHECK((lost > 0) == !another);
	}
}

// The weapon choice's x10 (0x10075a3e) for a launcher whose round it still guides: empty, it would weigh less than the
// handgun (5 x 0.33 against 3), and putting it away would let the rocket go.
TEST(Bots_KeepsTheWiredLauncherUnderItsRocket)
{
	Field field;
	wiredLauncher(field, 1);
	auto& handgun = field.templates.create("GenericFireArm", "eu_handgun")->settings();
	handgun["itemIndex"] = "2";
	handgun["aiTemplate"] = "eu_handgun";
	handgun["projectileTemplate"] = "bullet";
	handgun["ammo.magSize"] = "12";
	auto& items = field.templates.create("Kit", "test_wired_kit")->children();
	items.push_back({"eu_handgun", {}, {}});
	items.push_back({"eu_ar_rifle", {}, {}});
	Console console;
	game::BotSettings settings = wiredSettings(console);
	std::string out;
	for (const char* line : {"weaponTemplate.create eu_handgun", "weaponTemplate.maxRange 100", "weaponTemplate.setStrength Infantry 3"}) {
		console.execute(line, out);
	}
	game::BotManager bots(*field.world, settings);
	const int bot = field.world->addPlayer("Bot", 2, true);
	field.world->setKit(bot, "test_wired_kit", "us_light_soldier");
	field.world->spawnSoldier(bot);
	field.move(bot, 0, 0);
	game::GameWorld::PlayerInfo info;
	field.world->playerInfo(field.soldier(1, false, 0, 40), info);
	field.world->setHitPoints(info.soldier, 1e9f);
	int guided = 0, unguided = 0, after = 0;
	for (int tick = 0; tick < 30 * 10; ++tick) {
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
		field.world->playerInfo(bot, info);
		const auto& rounds = field.world->projectiles();
		const auto rocket = std::find_if(rounds.begin(), rounds.end(), [](const auto& p) { return p.weaponName == "eu_ar_rifle"; });
		if (rocket != rounds.end()) {
			++(rocket->wireLost ? unguided : guided);
		} else if (guided + unguided) {
			after += info.inHandSlot == 2;
		}
	}
	std::printf("  the rocket guided %d ticks, unguided %d; the handgun %d ticks after it\n", guided, unguided, after);
	CHECK(guided > 100);
	CHECK(unguided == 0);
	CHECK(after > 0); // nothing guided any more: the handgun weighs more again
}

// The wait is the guided round's of the weapon in hand (0x100f08f0 -> 0x005e2410): a rocket let go by another weapon
// or by a ride in a vehicle (0x005e2320) still flies, and the bot back at its empty launcher reloads under it.
TEST(Bots_WiredLauncherForgetsAReleasedRocket)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	for (const bool rides : {false, true}) {
		Field field([&](Field& f) {
			f.files.setRootPath(gameDir);
			f.files.addSearchPath("mods/bf2142");
			Console console {&f.files};
			bindMethod(console, "fileManager.mountArchive", ConsoleAccess::Anyone,
				[&](std::string archive, std::string mountPoint, bool) { f.files.mountArchive(archive, mountPoint); }, 2);
			std::string out;
			console.run("ServerArchives.con", {}, out);
			f.templates.registerType(7, "PlayerControlObject");
			f.templates.registerType(8, "EntryPoint");
			f.templates.registerType(9, "Engine");
			f.templates.registerType(10, "Spring");
			f.collisionTemplates.create("as_fav", "Objects/Vehicles/as_fav/");
			auto* car = f.templates.create("PlayerControlObject", "ride");
			car->settings()["mass"] = "1800";
			car->settings()["hasMobilePhysics"] = "1";
			car->settings()["physicsType"] = "Mesh";
			car->settings()["collisionMesh"] = "as_fav";
			car->settings()["seatInformation"] = "ride 0/0.5/0.4 0/0/0";
			car->children().push_back({"ride_entry", {-1.5f, 0, 0}, {}});
			car->children().push_back({"ride_engine", {0, -0.44f, 0}, {}});
			auto* engine = f.templates.create("Engine", "ride_engine");
			engine->settings()["engineType"] = "194";
			f.templates.create("Spring", "ride_wheel")->settings()["strength"] = "40";
			for (float x : {-0.95f, 0.95f}) for (float z : {-1.4f, 1.6f}) engine->children().push_back({"ride_wheel", {x, -0.15f, z}, {}});
			f.templates.create("EntryPoint", "ride_entry")->settings()["entryRadius"] = "3";
		});
		wiredLauncher(field, 1);
		field.templates.find("missile")->settings()["timeToLive"] = "CRD_NONE/15/0/0";
		auto& handgun = field.templates.create("GenericFireArm", "eu_handgun")->settings();
		handgun["itemIndex"] = "2";
		handgun["projectileTemplate"] = "bullet";
		handgun["ammo.magSize"] = "12";
		auto& items = field.templates.create("Kit", "test_wired_kit")->children();
		items.push_back({"eu_handgun", {}, {}});
		items.push_back({"eu_ar_rifle", {}, {}});
		const uint32_t ride = field.objects.create(field.templates.find("ride"), {3, 1.2f, 0}, {30, 0, 0})->id();
		const int bot = field.world->addPlayer("Bot", 2, true);
		field.world->setKit(bot, "test_wired_kit", "us_light_soldier");
		field.world->spawnSoldier(bot);
		field.move(bot, 0, 0);
		game::GameWorld::PlayerInfo info;
		field.world->playerInfo(field.soldier(1, false, 0, 40), info);
		field.world->setHitPoints(info.soldier, 1e9f);
		Console console;
		game::BotManager bots(*field.world, wiredSettings(console));
		const auto tick = [&](bool thinks) {
			if (thinks) bots.update(1 / 30.0f);
			field.world->tick(1 / 30.0f);
			field.world->playerInfo(bot, info);
		};
		for (int i = 0; i < 300 && field.world->projectiles().empty(); ++i) tick(true);
		CHECK(field.world->projectiles().size() == 1 && bots.behaviour(bot) == "Fire" && info.roundsInMag == 0);
		if (field.world->projectiles().size() != 1) return;
		const auto press = [&](const std::function<void(game::SoldierInput&)>& key) { // for a tick, then let go
			game::SoldierInput input;
			key(input);
			field.world->setInput(bot, input);
			tick(false);
			field.world->setInput(bot, {});
			for (int i = 0; i < 15; ++i) tick(false);
		};
		press([](auto&) {});
		CHECK(!field.world->projectiles().front().wireLost);
		if (rides) {
			physics::Vec3 entry;
			CHECK(field.world->entryPoint(ride, entry));
			field.move(bot, entry.x, entry.z);
			press([](game::SoldierInput& i) { i.use = true; });
			CHECK(info.vehicle == ride);
			press([](game::SoldierInput& i) { i.use = true; });
			CHECK(info.vehicle == 0);
		} else {
			press([](game::SoldierInput& i) { i.selectItem = 2; });
			CHECK(info.inHandSlot == 2);
			press([](game::SoldierInput& i) { i.selectItem = 3; });
		}
		CHECK(info.inHandSlot == 3 && info.roundsInMag == 0 && !info.reloading);
		CHECK(field.world->projectiles().front().wireLost);
		int waited = 0;
		for (; waited < 60 && !info.reloading; ++waited) {
			tick(true);
			CHECK(bots.behaviour(bot) == "Fire");
		}
		std::printf("  %s: reloading after %d ticks\n", rides ? "a ride" : "the handgun", waited);
		CHECK(info.reloading);
		CHECK(field.world->projectiles().size() == 1); // the old rocket still up
	}
}

// AIMain's kick on a human's join (slot 7, 0x10056110): over the server's
// maximum with maxBotsIncludeHumans, the last bot of the team with more
// players goes.
TEST(Bots_HumanJoiningKicksABot)
{
	Field field;
	game::BotSettings settings;
	game::BotManager bots(*field.world, settings);
	bots.setServerMaxPlayers(3);
	std::vector<int> ids;
	for (int i = 0; i < 3; ++i) {
		ids.push_back(field.soldier(i == 1 ? 1 : 2, true, -60.0f + static_cast<float>(i) * 3, 0));
	}
	bots.update(1 / 30.0f);
	CHECK(bots.botCount() == 3);
	CHECK(field.world->spawnPlayer(1) != nullptr); // a human joins PAC (2 a side now)
	bots.update(1 / 30.0f);
	CHECK(bots.botCount() == 2);
	game::GameWorld::PlayerInfo info;
	CHECK(!field.world->playerInfo(ids[2], info)); // EU's last bot (a tie: team 2)
	CHECK(field.world->playerInfo(ids[0], info) && field.world->playerInfo(ids[1], info));
	// Without maxBotsIncludeHumans nobody goes.
	Field other;
	game::BotSettings plain;
	plain.maxBotsIncludeHumans = false;
	game::BotManager more(*other.world, plain);
	more.setServerMaxPlayers(2);
	other.soldier(2, true, -60, 0);
	other.soldier(2, true, -57, 0);
	more.update(1 / 30.0f);
	CHECK(other.world->spawnPlayer(1) != nullptr);
	more.update(1 / 30.0f);
	CHECK(more.botCount() == 2);
}

// The Turret sensing pattern (0x1008c120): a tank's driver with nothing
// to fight looks about with the turret, by the look-around's sectors; with
// the Null pattern the turret stays where it is; a ControlInfo with
// camera-relative yaw limits keeps the sectors within them (0x100d5440).
TEST(Bots_TurretLooksAround)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	for (const int mode : {0, 1, 2}) {
		const bool turretPattern = mode != 1;
		CarField field(gameDir);
		world::ObjectTemplate* tank = field.templates.create("PlayerControlObject", "tank");
		for (const auto& [key, value] : field.templates.find("car")->settings()) {
			tank->settings()[key] = value;
		}
		tank->settings()["seatInformation"] = "tank 0/0.5/0.4 0/0/0";
		tank->settings()["aiTemplate"] = "TestTank";
		tank->children().push_back({"car_entry", {-1.5f, 0, 0}, {}});
		tank->children().push_back({"car_engine", {0, -0.44f, 0}, {}});
		// The turret's pivot 2 m behind the seat (mode 0): the look's
		// direction must not depend on where the point is measured from.
		tank->children().push_back({"tank_turret", {0, 0.9f, mode == 0 ? -2.0f : 0.0f}, {}});
		world::ObjectTemplate* turret = field.templates.create("RotationalBundle", "tank_turret");
		turret->settings()["inputToYaw"] = "PIMouseLookX";
		turret->children().push_back({"tank_barrel", {0, 0.2f, 0.5f}, {}});
		world::ObjectTemplate* barrel = field.templates.create("RotationalBundle", "tank_barrel");
		barrel->settings()["inputToPitch"] = "PIMouseLookY";
		barrel->children().push_back({"tank_gun", {0, 0, 1}, {}});
		world::ObjectTemplate* gun = field.templates.create("GenericFireArm", "tank_gun");
		gun->settings()["velocity"] = "300";
		std::string out;
		for (const char* line : {"aiTemplatePlugIn.create Unit TestTank_Unit", "aiTemplatePlugIn.equipmentTypeName Tank",
				 "aiTemplatePlugIn.create ControlInfo TestTank_Ctrl", "aiTemplate.create TestTank",
				 "aiTemplate.addType ITGround", "aiTemplate.addPlugIn TestTank_Unit", "aiTemplate.addPlugIn TestTank_Ctrl",
				 "aiSettings.createBehaviourModifiers UnitWeights", "aiSettings.setBehaviourModifier Idle 1.0",
				 "aiSettings.setVehicleBehaviour Tank Idle BBIdle BBPIdle2d 5 UCUnion UnitWeights",
				 "aiSettings.setVehicleDefaultBehaviour Tank Idle"}) {
			field.console.execute(line, out);
		}
		field.console.execute(turretPattern ? "aiSettings.addSensingAgentPattern Tank Turret"
											: "aiSettings.addSensingAgentPattern Tank Null",
			out);
		if (mode == 2) {
			// Held to -40..40 degrees of the hull (as as_apc's pod cannons,
			// 0x100d5440): only the hull's own sector (+z) may be chosen by
			// weight (a random pick may still fall outside, as the
			// original's; the gun's bundle limits hold it).
			field.console.execute("aiTemplatePlugIn.active TestTank_Ctrl", out);
			field.console.execute("aiTemplatePlugIn.setCameraRelativeMinRotationDeg -40/-20/0", out);
			field.console.execute("aiTemplatePlugIn.setCameraRelativeMaxRotationDeg 40/35/0", out);
		}
		const uint32_t id = field.objects.create(tank, {3, 1.2f, 0}, {0, 0, 0})->id();
		const int bot = field.soldier("Bot", true, 0, 0);
		field.ticks(90);
		field.board(bot, 0);
		CHECK(field.info(bot).vehicle == id);
		game::BotManager bots(*field.world, field.settings);
		float most = 0, last = 1e9f, worstSettled = 0;
		bool planned = false;
		int steady = 0, settled = 0;
		// The sectors' bearings (+z, +x, -z, -x, +x+z, +x-z, -x-z, -x+z).
		const float bearing[8] = {0, 90, 180, -90, 45, 135, -135, -45};
		for (int tick = 0; tick < 30 * 20; ++tick) {
			field.ticks(1, &bots);
			float yaw = 0, pitch = 0;
			if (field.world->gunAim(id, 0, yaw, pitch)) {
				most = std::max(most, std::fabs(std::remainder(yaw, 360.0f)));
				// A look's direction is the sector's offset itself (AIDLL
				// 0x100de290 -> 0x1008e6e0), whatever the gun's origin: a
				// turret settled on a sector faces its bearing.
				steady = std::fabs(std::remainder(yaw - last, 360.0f)) < 0.02f ? steady + 1 : 0;
				last = yaw;
				const int sector = bots.lookSector(bot);
				if (mode == 0 && steady >= 10 && sector >= 0 && sector < 8 && bots.lookPlanned(bot)) {
					++settled;
					const float hull = field.objects.find(id)->rotation().x;
					worstSettled = std::max(worstSettled, std::fabs(std::remainder(yaw + hull - bearing[sector], 360.0f)));
				}
			}
			planned = planned || bots.lookPlanned(bot);
		}
		std::printf("  %s pattern: the turret turned up to %.1f degrees off the hull, looked %d; settled %d ticks, %.2f degrees off the sector at worst\n",
			mode == 2 ? "Limited Turret" : turretPattern ? "Turret" : "Null", most, planned, settled, worstSettled);
		CHECK(planned == turretPattern);
		CHECK(mode != 0 || (settled > 0 && worstSettled < 1));
		CHECK(mode == 2 || (turretPattern ? most > 20 : most < 1));
		// The sectors (+z, +x, -z, -x, +x+z, +x-z, -x-z, -x+z) against the
		// hull facing +z: within 40 degrees only +z.
		for (int sector = 0; sector < 8; ++sector) {
			CHECK(bots.lookSectorAllowed(bot, sector) == (mode != 2 || sector == 0));
		}
	}
}

// The leader's slot given up (0x100f64a0): the member nearest the order
// takes slot 0, and the last used slot moves into the hole it left, so the
// used slots stay packed from slot 0 (the earlier rewrite left the hole,
// and a respawned member took slot 0 back at its spawn, pulling the squad
// there).
TEST(Bots_FormationStaysPackedWhenTheLeaderFalls)
{
	Field field;
	game::BotSettings settings;
	game::BotManager bots(*field.world, settings);
	std::vector<int> team;
	for (int i = 0; i < 6; ++i) {
		const int id = field.world->addPlayer("Eu", 2, true);
		field.world->joinSquad(id, 1);
		field.world->spawnSoldier(id);
		field.move(id, -60.0f - static_cast<float>(i) * 3, static_cast<float>(i));
		team.push_back(id);
	}
	for (int tick = 0; tick < 18 * 7; ++tick) {
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
	}
	const game::BotManager::Squad* squad = bots.squad(2, 1);
	CHECK(squad != nullptr);
	// The member of slot 2 goes nearest the order (east) as the leader
	// falls, so it leaves a middle slot for slot 0.
	const int middle = squad->formation.slots[2].member;
	const int first = squad->formation.slots[0].member;
	CHECK(squad->formation.slots[4].used);
	field.move(middle, -30, 0);
	bots.updateSquadNow(2, 1);
	game::GameWorld::PlayerInfo info;
	CHECK(field.world->playerInfo(first, info));
	field.world->setHitPoints(info.soldier, 0);
	field.world->tick(1 / 30.0f);
	bots.updateSquadNow(2, 1);
	int used = 0;
	bool packed = true;
	for (size_t i = 0; i < squad->formation.slots.size(); ++i) {
		const bool u = squad->formation.slots[i].used;
		packed = packed && (u ? static_cast<int>(i) == used : true);
		used += u ? 1 : 0;
		CHECK(!(u && squad->formation.slots[i].member == first));
	}
	CHECK(used == 5 && packed);
}

// AIDLL's random numbers (AIRandom, DAT_101394cc): the Park-Miller step
// 0x10030810 is x 630360016 mod 2^31 - 1; the seed 0x100309a0 fills the
// 624 words with its run; the twister 0x100308f0 / 0x10046770 tempers with
// DICE's masks (0x56b64a << 7, 0xffffb716 << 15), so its words aren't
// MT19937's (whose first word for this state would differ).
TEST(Bots_AiRandomIsDicesTwister)
{
	uint32_t x = 12345;
	for (int i = 0; i < 1000; ++i) {
		const uint32_t want = static_cast<uint32_t>((static_cast<uint64_t>(x) * 630360016u) % 0x7fffffffu);
		CHECK(ai::parkMillerStep(x) == want);
		x = want;
	}
	CHECK(ai::parkMillerStep(0x7ffffffe) == static_cast<uint32_t>((0x7ffffffeull * 630360016u) % 0x7fffffffu));
	ai::Random random = ai::Random::seeded(1);
	CHECK(random.seedWord() == 1);
	CHECK(random.next() == 0x77f5ba93u);
	CHECK(random.next() == 0x171e5b46u);
	CHECK(random.next() == 0xc38f3094u);
	// aiRandom.seed writes the word only: the draws go on as before.
	ai::Random again = ai::Random::seeded(1);
	again.next();
	again.next();
	again.setSeedWord(99);
	CHECK(again.next() == 0xc38f3094u && again.seedWord() == 99);
	// U[0, 1) stays below 1 as a float.
	float top = 0;
	for (int i = 0; i < 100000; ++i) {
		top = std::max(top, random.uniform());
	}
	CHECK(top < 1.0f && top > 0.999f);
	CHECK(ai::wordToFloat(0xffffffffu) == 4294967296.0f && ai::wordToFloat(0x80000000u) == 2147483648.0f);
}

TEST(Bots_VehicleApproachUsesReachableMeshAndAuthoredPosition)
{
	REMASTER_ONLY();
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) return;
	io::FileManager files;
	files.setRootPath(gameDir);
	files.addSearchPath("mods/Project_Remaster_v17_Final");
	files.setMountingAllowed(true);
	CHECK(files.mountArchive("Levels/Belgrade/server.zip", "Levels/Belgrade/"));
	std::vector<uint8_t> qtr, clb;
	CHECK(files.readFile("Levels/Belgrade/AIPathFinding/Vehicle.qtr", qtr));
	CHECK(files.readFile("Levels/Belgrade/AIPathFinding/Vehicle.clb", clb));
	const auto mesh = ai::parseNavMesh(qtr, clb);
	CHECK(mesh.has_value());
	if (!mesh) return;
	const ai::Vec3 from {57.73f, 48.10f, 216.04f};
	const ai::Vec3 flag {27.027f, 44.051f, 55.890f};
	ai::FollowerSettings settings;
	settings.soldier = false;
	settings.options.vehicle = true;
	settings.radius = 2.5f;
	CHECK(mesh->findPolygon(from) >= 0);
	CHECK(mesh->findPolygon(flag) < 0);
	const auto authored = ai::vehicleApproachPoint(*mesh, from, flag, &from, settings);
	CHECK(authored.has_value());
	if (authored) CHECK(near(authored->x, from.x) && near(authored->z, from.z));
	const auto approach = ai::vehicleApproachPoint(*mesh, from, flag, nullptr, settings);
	CHECK(approach.has_value());
	if (approach) {
		CHECK(mesh->findPolygon(*approach) >= 0);
		ai::PathFollower follower;
		follower.request(*mesh, from, *approach, settings, 0);
		CHECK(follower.planned() && !follower.failed());
		const float dx = approach->x - flag.x, dz = approach->z - flag.z;
		CHECK(dx * dx + dz * dz < 150 * 150);
	}
	const ai::Vec3 offMap {100000, 0, 100000};
	CHECK(!ai::vehicleApproachPoint(*mesh, offMap, flag, nullptr, settings).has_value());
	CHECK(!ai::vehicleApproachPoint(*mesh, from, offMap, &offMap, settings).has_value());
	const auto fallback = ai::vehicleApproachPoint(*mesh, from, flag, &offMap, settings);
	CHECK(fallback.has_value());
	qtr.clear(); clb.clear();
	CHECK(files.readFile("Levels/Belgrade/AIPathFinding/Infantry.qtr", qtr));
	CHECK(files.readFile("Levels/Belgrade/AIPathFinding/Infantry.clb", clb));
	const auto infantry = ai::parseNavMesh(qtr, clb);
	CHECK(infantry.has_value());
	if (infantry) {
		const ai::Vec3 stopped {133.3f, 43.0f, 307.7f};
		const auto foot = ai::findPath(*infantry, stopped, flag);
		float metres = 0;
		for (size_t i = 1; i < foot.size(); ++i) {
			const auto d = foot[i] - foot[i - 1];
			metres += std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
		}
		std::printf("  Belgrade stopped-driver infantry path: %zu points, %.1f m\n", foot.size(), metres);
		CHECK(!foot.empty() && metres < 400);
	}
}

TEST(Bots_ReviewSquadRejectedGoalRetry)
{
	for (int squadState : {0, 1}) {
		Field field;
		game::BotSettings settings;
		static const bool recovery = true; // enhanced.botRecovery: the driver's reachable-approach goal (retail 0x1005d940 heads for the order position itself)
		settings.enhanced = &recovery;
		ai::StrategicArea area;
		area.controlPoint = 1;
		area.hasOrderPosition[0] = area.hasOrderPosition[1] = true;
		area.orderPosition[0][0] = 100;
		area.orderPosition[1][0] = -10; // deliberately 110 m from the flag
		settings.strategy.areas.push_back(area);
		Console console;
		game::registerBotConsoleMethods(console, settings);
		std::string out;
		for (const char* line : {"aiTemplatePlugIn.create Mobile GoalCar_Mobile", "aiTemplatePlugIn.maxSpeed 20",
				 "aiTemplate.create GoalCar", "aiTemplate.addType ITGround", "aiTemplate.addPlugIn GoalCar_Mobile"}) console.execute(line, out);
		game::BotManager bots(*field.world, settings);
		game::BotManagerTestAccess::attack(bots, 0);
		const int id = field.soldier(2, true, -30, 0);
		auto* car = field.templates.create("PlayerControlObject", "goal_test_car");
		car->settings()["aiTemplate"] = "GoalCar";
		car->settings()["seatInformation"] = "goal_test_car 0/0/0 0/0/0";
		car->children().push_back({"goal_test_engine", {}, {}});
		field.templates.create("Engine", "goal_test_engine")->settings()["engineType"] = "194";
		const uint32_t vehicle = field.objects.create(car, {-30, 0, 0})->id();
		game::GameWorld::PlayerInfo self;
		CHECK(field.world->playerInfo(id, self));
		self.vehicle = vehicle; self.driving = true; self.seat = 0; self.position = {-30, 0, 0};
		game::GameWorld::VehicleInfo v {};
		v.object = vehicle; v.position = self.position; v.working = true; v.forward = {0, 0, 1};
		v.boxMin = {-1, -1, -2}; v.boxMax = {1, 1, 2};
		game::BotManagerTestAccess::vehicles(bots, {v});
		auto vehicles = goalTestMesh({{-40, -10, 0, 10}, {90, -10, 110, 10}});
		auto infantry = goalTestMesh({{-200, -20, 200, 20}});
		bots.setVehicleNavMesh(&vehicles);
		bots.setNavMesh(&infantry);
		game::BotManagerTestAccess::goal(bots, self);
		auto& bot = game::BotManagerTestAccess::bot(bots, id);
		CHECK(bot.goalOrder == 0 && bot.goalMap == 1 && bot.vehicleApproach);
		CHECK(near(bot.goal.x, -10)); // authored position, not the disconnected flag
		CHECK(ai::findPath(infantry, {-10, 0, 0}, {100, 0, 0}).size() >= 2);
		CHECK(ai::findPath(vehicles, {-30, 0, 0}, {100, 0, 0}).empty());
		// A planned approach may fail during travel. A complete infantry route
		// from the actual stopped vehicle enables an early dismount.
		ai::FollowerSettings driver;
		driver.soldier = false; driver.options.vehicle = true;
		bot.follower.request(vehicles, {400, 0, 400}, {-10, 0, 0}, driver, 0);
		CHECK(bot.follower.failed());
		bot.followId = 1000;
		game::BotManagerTestAccess::drive(bots, self);
		CHECK(bot.vehicleApproach && near(bot.goal.x, -30) && !bot.follower.failed());
		bot.orderRegoal = true;
		game::BotManagerTestAccess::goal(bots, self);
		// The authored position is disconnected too: only a connected centroid may win.
		bots.liveSettings().strategy.areas[0].orderPosition[1][0] = 95;
		bot.orderRegoal = true;
		game::BotManagerTestAccess::goal(bots, self);
		CHECK(bot.goalOrder == 0 && bot.vehicleApproach && bot.goal.x < 0);
		// An infantry island prevents dismount: reject the objective for 30 s.
		auto disconnectedInfantry = goalTestMesh({{-200, -20, 0, 20}, {90, -20, 200, 20}});
		bots.setNavMesh(&disconnectedInfantry);
		bot.orderRegoal = true;
		game::BotManagerTestAccess::goal(bots, self);
		CHECK(!bot.vehicleApproach && bot.rejectedVehiclePoints.count(1) == 1);
		CHECK(near(bot.goal.x, -30));
		self.squad = 1;
		game::BotManagerTestAccess::idleSquad(bots, squadState);
		game::BotManagerTestAccess::goal(bots, self); // no reachable alternative: hold, do not retry each frame
		CHECK(bot.rejectedVehiclePoints.count(1) == 1 && !bot.orderRegoal);
		// Before the deadline the squad member holds, without choosing again.
		game::BotManagerTestAccess::time(bots, 15);
		game::BotManagerTestAccess::goal(bots, self);
		CHECK(bot.rejectedVehiclePoints.count(1) == 1 && !bot.vehicleApproach && near(bot.goal.x, -30) && near(bot.goalAt, 0));
		// Due, but the approach is still cut off: rejected again for 30 s.
		game::BotManagerTestAccess::time(bots, 31);
		game::BotManagerTestAccess::goal(bots, self);
		CHECK(bot.rejectedVehiclePoints.count(1) == 1 && near(bot.rejectedVehiclePoints[1], 61) && !bot.vehicleApproach);
		game::BotManagerTestAccess::goal(bots, self);
		CHECK(bot.rejectedVehiclePoints.count(1) == 1 && near(bot.rejectedVehiclePoints[1], 61));
		// Due again with the infantry route back: the approach is tried.
		game::BotManagerTestAccess::time(bots, 62);
		bots.setNavMesh(&infantry);
		game::BotManagerTestAccess::goal(bots, self);
		CHECK(bot.rejectedVehiclePoints.empty() && bot.vehicleApproach);
	}
}

// The bots' unlock pools (BF2142.exe's AI player adaptor slot 40,
// 0x008a5b90, sorting by slot 39, 0x008a57b0): a container whose first
// item has no aiTemplate is left out; one whose item's itemIndex is the
// kit's primary slot (Kit +0x2c8, 3) goes to the primary pool, of which one
// is taken at floor((n + 0.999) U) when that is below n (about half the
// time with one); the rest to the main pool, two of which are taken.
TEST(Bots_UnlocksTakeAPrimaryFromItsOwnPool)
{
	Field field([](Field& f) {
		f.templates.registerType(20, "Kit");
		f.templates.registerType(21, "ItemContainer");
		world::ObjectTemplate* kit = f.templates.create("Kit", "EU_Assault");
		kit->settings()["unlockIndex"] = "1";
		const auto item = [&](const char* name, int index, bool ai) {
			world::ObjectTemplate* t = f.templates.create("GenericFireArm", name);
			t->settings()["itemIndex"] = std::to_string(index);
			if (ai) {
				t->settings()["aiTemplate"] = name;
			}
		};
		item("unl_shotgun", 5, true);
		item("unl_smoke", 5, true);
		item("unl_har_rifle", 3, true);
		item("ability_sprint", 0, false);
		const auto add = [&](const char* name, const char* branch, int level, const char* content) {
			world::ObjectTemplate* c = f.templates.create("ItemContainer", name);
			c->settings()["unlockBranch"] = branch;
			c->settings()["unlockLevel"] = std::to_string(level);
			c->children().push_back({content, {}, {}});
			kit->children().push_back({name, {}, {}});
		};
		add("Light0", "UB_First", 0, "unl_shotgun");
		add("Light1", "UB_First", 1, "ability_sprint");
		add("Light2", "UB_First", 2, "unl_har_rifle");
		add("Medic0", "UB_Second", 0, "unl_smoke");
	});
	// A human (owning every unlock: Light0..2 mask 7): UB_First level 4, so
	// Light0 to Light2 are offered; UB_Second level 2 (Medic0, the only one).
	const int human = field.world->addPlayer("Human", 1, false);
	field.world->setOwnedUnlocks(human, {"Light0", "Light1"});
	CHECK(field.world->spawnSoldier(human));
	const int bot = field.world->addPlayer("Bot", 2, true);
	field.world->setKit(bot, "EU_Assault", "us_light_soldier");
	int primaries = 0;
	const int runs = 400;
	for (int run = 0; run < runs; ++run) {
		field.world->chooseBotUnlocks(bot);
		const std::vector<std::string> chosen = field.world->unlocksOf(bot);
		const auto has = [&](const char* name) { return std::find(chosen.begin(), chosen.end(), name) != chosen.end(); };
		CHECK(has("Light0") && has("Medic0")); // the main pool's two
		CHECK(!has("Light1"));                 // no aiTemplate: left out
		primaries += has("Light2") ? 1 : 0;
		CHECK(chosen.size() == (has("Light2") ? 3u : 2u));
	}
	std::fprintf(stderr, "  the primary taken %d of %d\n", primaries, runs);
	CHECK(primaries > runs * 3 / 10 && primaries < runs * 7 / 10);
}

// The use key's entry search for an AI player (BF2142.exe 0x005a98e0,
// 0x005a9909..0x005a9932, 0x005a9cc7..0x005a9cee): the seat its get-in plan
// names, through an EntryPoint within 15 m, or none; a person, and a bot
// without a target, takes the first free one within the entryRadius.
TEST(Bots_UseTakesTheSeatThePlanNames)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	CarField field(gameDir);
	const uint32_t car = field.car("car", 3, 0);
	const uint32_t near = field.car("car_b", -12, 0);
	const int gunner = field.soldier("Gunner", true, 0, 0);
	const int late = field.soldier("Late", true, 0, 0);
	const int human = field.soldier("Human", false, -6, 0);
	field.ticks(90);
	field.world->setAiEntryTarget(gunner, car, 1);
	field.board(gunner, 0);
	CHECK(field.info(gunner).vehicle == car && field.info(gunner).seat == 1);
	CHECK(field.world->vehicleOccupants(car)[0] < 0); // the wheel is left to its driver
	// The seat taken: neither another one of the car nor another car.
	field.world->setAiEntryTarget(late, car, 1);
	field.board(late, 0);
	CHECK(field.info(late).vehicle == 0);
	field.world->setAiEntryTarget(late, car, 7); // no such seat
	field.board(late, 0);
	CHECK(field.info(late).vehicle == 0);
	// 15 m from the entry, not its entryRadius' 3 m.
	field.world->setSoldierPosition(field.info(late).soldier, {3, 0, 20});
	field.world->setAiEntryTarget(late, car, 0);
	field.board(late, 0);
	CHECK(field.info(late).vehicle == 0);
	field.world->setSoldierPosition(field.info(late).soldier, {3, 0, 10});
	field.board(late, 0); // the target was that press's only
	CHECK(field.info(late).vehicle == 0);
	field.world->setAiEntryTarget(late, car, 0);
	field.board(late, 0);
	CHECK(field.info(late).vehicle == car && field.info(late).seat == 0);
	// A person: a target means nothing to him, nor do the 15 m.
	field.world->setAiEntryTarget(human, near, 1);
	field.board(human, 0);
	CHECK(field.info(human).vehicle == 0);
	field.world->setSoldierPosition(field.info(human).soldier, {-14, 0, 0});
	field.board(human, 0);
	CHECK(field.info(human).vehicle == near && field.info(human).seat == 0);
	// A bot without a target, as before.
	const int other = field.soldier("Other", true, -14, 0);
	field.board(other, 0);
	CHECK(field.info(other).vehicle == near && field.info(other).seat == 1);
}

// The gunner first at an empty car sits at its gun (the seat it chose), not
// at the wheel, and the bot after it takes the wheel.
TEST(Bots_GunnerFirstLeavesTheWheelToTheDriver)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	CarField field(gameDir);
	const uint32_t car = field.car("car", 3, 0);
	const int first = field.soldier("First", true, -8, 0);
	field.ticks(60);
	game::BotManager bots(*field.world, field.settings);
	for (int tick = 0; tick < 30 * 20 && field.info(first).vehicle == 0; ++tick) {
		field.ticks(1, &bots);
	}
	CHECK(field.info(first).vehicle == car && field.info(first).seat == 1);
	const int second = field.soldier("Second", true, -8, 0);
	for (int tick = 0; tick < 30 * 20 && field.info(second).vehicle == 0; ++tick) {
		field.ticks(1, &bots);
	}
	CHECK(field.info(second).vehicle == car && field.info(second).seat == 0);
	CHECK(field.info(first).vehicle == car && field.info(first).seat == 1);
}

// A get-in plan reserves its one seat while it lasts (0x100d4a00 /
// 0x100d4a90; read by the seat's value 0x100d3e70): the other seats stay
// open, a reserved driver's seat counts as driven for the gun's
// (0x100d3ab5), and a choice no plan runs for reserves nothing.
TEST(Bots_GetInPlanReservesItsOneSeat)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	using Access = game::BotManagerTestAccess;
	CarField field(gameDir);
	const uint32_t car = field.car("car", 3, 0);
	const int a = field.soldier("A", true, -100, 0); // out of BBChange's 75 m
	const int b = field.soldier("B", true, -100, 5);
	field.ticks(90);
	game::BotManager bots(*field.world, field.settings);
	field.ticks(2, &bots);
	const float wheel = bots.seatValueFor(b, car, 0), gun = bots.seatValueFor(b, car, 1);
	CHECK(wheel > 0 && gun > 0);
	auto& bot = Access::bot(bots, a);
	// Only chosen (another behaviour runs).
	bot.vehicleTarget = car;
	bot.seatTarget = 0;
	CHECK(near(bots.seatValueFor(b, car, 0), wheel) && near(bots.seatValueFor(b, car, 1), gun));
	CHECK(near(bots.seatValueFor(a, car, 0), wheel));
	// The wheel reserved: the gun is worth its move too, not to its holder.
	Access::plan(bots, field.info(a), car, 0);
	CHECK(bots.seatValueFor(b, car, 0) == 0);
	CHECK(bots.seatValueFor(b, car, 1) > gun + 1);
	CHECK(near(bots.seatValueFor(a, car, 0), wheel * 1.15f) && near(bots.seatValueFor(a, car, 1), gun));
	// Switched to the gun: the wheel is open again.
	Access::plan(bots, field.info(a), car, 1);
	CHECK(near(bots.seatValueFor(b, car, 0), wheel) && bots.seatValueFor(b, car, 1) == 0);
	// Another behaviour's plan replaces it (the car is out of reach).
	Access::think(bots, field.info(a));
	CHECK(bot.pattern != "BBPChange" && bot.planVehicle == 0);
	CHECK(near(bots.seatValueFor(b, car, 1), gun));
	// Seated, and out again: each ends the plan.
	Access::plan(bots, field.info(a), car, 0);
	game::GameWorld::PlayerInfo self = field.info(a);
	self.vehicle = car;
	self.seat = 0;
	self.driving = true;
	Access::act(bots, self);
	CHECK(bot.planVehicle == 0);
	Access::plan(bots, self, car, 1);
	CHECK(bots.seatValueFor(b, car, 1) == 0);
	Access::act(bots, field.info(a));
	CHECK(bot.planVehicle == 0);
	// Dead: nothing held.
	Access::plan(bots, field.info(a), car, 1);
	CHECK(bots.seatValueFor(b, car, 1) == 0);
	field.world->setHitPoints(field.info(a).soldier, 0);
	field.ticks(3, &bots);
	CHECK(!field.info(a).alive);
	CHECK(near(bots.seatValueFor(b, car, 1), gun));
}

// The transport test reads the squad's area (+0x28, 0x100d37af), not the
// bot's goal: a member on foot in the formation has a goal in no area, one in
// a vehicle has the order's. By the goal the seat was worth nothing seated and
// something on foot, and the bot got in and out for as long as it stood there.
TEST(Bots_SeatIsWorthTheSameInAndOutOfTheFormation)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	using Access = game::BotManagerTestAccess;
	CarField field(gameDir);
	const uint32_t car = field.car("car", 3, 0);
	const int a = field.soldier("A", true, 0, 0);
	field.world->joinSquad(a, 1);
	field.templates.find("cp_pac")->settings()["unableToChangeTeam"] = "0"; // far from the car
	ai::StrategicArea area;
	area.controlPoint = 1;
	area.hasOrderPosition[0] = area.hasOrderPosition[1] = true; // both spots at the bot
	field.settings.strategy.areas.assign(1, area);
	field.ticks(90);
	game::BotManager bots(*field.world, field.settings);
	field.ticks(1, &bots);
	auto& bot = Access::bot(bots, a);
	Access::squadArea(bots, -1);
	bot.goalOrder = -1;
	CHECK(bots.seatValueFor(a, car, 1) > 0); // no order
	Access::squadArea(bots, 0);
	for (const int goal : {0, -1}) {
		bot.goalOrder = goal;
		CHECK(bots.seatValueFor(a, car, 1) == 0); // at the order's spot, outside its point
	}
}

// The plan's walk ends once its seat is taken (While 0x100d19c0 over
// 0x100d4190): no press, which would pick up a kit, and a new pick.
TEST(Bots_GetInPlanEndsWhenItsSeatIsTaken)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	using Access = game::BotManagerTestAccess;
	CarField field(gameDir);
	const uint32_t car = field.car("car", 3, 0);
	const int a = field.soldier("A", true, 0, 0);
	const int human = field.soldier("Human", false, 0, 1);
	field.ticks(90);
	game::BotManager bots(*field.world, field.settings);
	field.ticks(1, &bots);
	auto& bot = Access::bot(bots, a);
	bot.usedLast = false;
	Access::plan(bots, field.info(a), car, 0);
	bot.arbitration.replan = false;
	CHECK(Access::act(bots, field.info(a)).use);
	field.board(human, 0);
	CHECK(field.info(human).vehicle == car && field.info(human).seat == 0);
	bot.usedLast = false;
	CHECK(!Access::act(bots, field.info(a)).use);
	CHECK(bot.arbitration.replan);
}

// The driver's wait for a bot (0x10069af0): only for one whose live
// req_pickup is for this driver and whose reserved seat is in its vehicle,
// at 30 however it faces. The one asked is fixed as the plan is made
// (0x1006ee64..0x1006ef85): who sits at the wheel, else who reserved it;
// with neither, the plan asks nobody, whoever drives later.
TEST(Bots_DriverWaitsOnlyForThePassengerThatAskedIt)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	using Access = game::BotManagerTestAccess;
	CarField field(gameDir);
	const uint32_t car = field.car("car", 3, 0);
	const int driver = field.soldier("Driver", true, 0, 0);
	const int other = field.soldier("Other", true, -100, 0);
	const int mate = field.soldier("Mate", true, -20, 0);
	const int human = field.soldier("Human", false, -20, 5);
	field.ticks(90);
	game::BotManager bots(*field.world, field.settings);
	field.ticks(1, &bots);
	auto& passenger = Access::bot(bots, mate);
	const auto asked = [&] {
		return std::count_if(passenger.radioQueue.begin(), passenger.radioQueue.end(), [](const auto& r) { return r.type == 2; });
	};
	const auto reset = [&] {
		for (const int id : {driver, other, mate}) {
			auto& b = Access::bot(bots, id);
			b.endPlan();
			b.pattern.clear();
			b.radio.clear();
			b.waitingSince = -1;
		}
		passenger.radioQueue.clear();
		passenger.radioNext.clear();
		passenger.pickupDriver = -1;
	};
	const auto step = [&] { Access::act(bots, field.info(mate)); };

	// Nobody known: no request, not even once a driver sits; nor a wait.
	reset();
	Access::plan(bots, field.info(mate), car, 1);
	CHECK(!passenger.pickupRequest);
	field.board(driver, 0);
	CHECK(field.info(driver).vehicle == car && field.info(driver).seat == 0);
	Access::plan(bots, field.info(mate), car, 1); // picked again, the same choice: the plan is kept
	step();
	CHECK(!passenger.pickupRequest && asked() == 0);

	std::vector<game::GameWorld::PlayerInfo> players {field.info(driver), field.info(other), field.info(mate), field.info(human)};
	players[2].yaw = players[3].yaw = 90; // facing the car
	const auto wait = [&] {
		Access::players(bots, players);
		return Access::idle(bots, players[0]);
	};
	CHECK(wait() == 1); // the weight: it drives off
	// A request heard from one whose plan asked nobody changes nothing.
	Access::heard(bots, driver, 2, mate);
	CHECK(wait() == 1);

	// The driver at the wheel as the plan is made: asked once, and waits.
	reset();
	Access::plan(bots, field.info(mate), car, 1);
	CHECK(passenger.pickupRequest && passenger.pickupDriver == driver);
	step();
	step();
	CHECK(asked() == 1);
	CHECK(wait() == 1); // not heard yet
	Access::heard(bots, driver, 2, mate);
	CHECK(wait() == 30);
	CHECK(Access::bot(bots, driver).idlePassenger == mate);
	// 40 m, in three dimensions.
	players[2].position = players[0].position + physics::Vec3 {-30, 30, 0};
	CHECK(wait() == 1);
	const auto& told = Access::bot(bots, driver).radioQueue;
	CHECK(std::any_of(told.begin(), told.end(), [](const auto& r) { return r.type == 7; })); // "negative"
	players[2].position = field.info(mate).position;
	CHECK(wait() == 30);
	// The plan over, or its request another's: no wait.
	passenger.pickupDriver = other;
	CHECK(wait() == 1);
	passenger.pickupDriver = driver;
	CHECK(wait() == 30);
	passenger.endPlan();
	CHECK(wait() == 1);

	// A person asks as before: 70 facing the car, no seat of his known.
	Access::heard(bots, driver, 2, human);
	Access::bot(bots, driver).waitingSince = -1;
	CHECK(wait() == 70);

	// A get_in or a bail_out held as the plan is made: no request.
	for (const int type : {0, 1}) {
		reset();
		Access::heard(bots, mate, type, human);
		Access::plan(bots, field.info(mate), car, 1);
		CHECK(!passenger.pickupRequest);
	}

	// The wheel only reserved: its holder is asked, once someone sits there.
	field.board(driver, 0); // out
	CHECK(field.info(driver).vehicle == 0);
	Access::players(bots, {field.info(driver), field.info(other), field.info(mate), field.info(human)});
	reset();
	Access::plan(bots, field.info(other), car, 0);
	Access::plan(bots, field.info(mate), car, 1);
	CHECK(passenger.pickupRequest && passenger.pickupDriver == other);
	step();
	CHECK(asked() == 0);
	field.world->setSoldierPosition(field.info(driver).soldier, {0, 0, 0});
	field.board(driver, 0);
	CHECK(field.info(driver).vehicle == car && field.info(driver).seat == 0);
	step();
	CHECK(asked() == 1 && passenger.pickupDriver == other); // and the one at the wheel isn't who was asked
}

// enhanced.botLoneSeat (not retail): a bot alone in a gunner seat with nobody
// driving. Retail's BBChange (0x1006c520) weighs its own gun seat (2 x 16 x
// 0.77) over the empty driver's seat's move (4.5) and BBIdle (0x10069f50)
// gives a passenger 0.5 with no timer, so it sits there for good (as with the
// setting off below). With it on, after 2 s it takes the driver's seat
// (loneSeat) and then keeps it (a lone driver no longer moves over to the
// gun seat).
TEST(Bots_LoneGunnerTakesTheDriversSeat)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	for (const bool on : {true, false}) {
		CarField field(gameDir);
		const bool enhanced = true;
		field.settings.enhanced = &enhanced;
		field.settings.botLoneSeat = &on;
		const uint32_t id = field.car("car", 3, 0);
		const int bot = field.soldier("Bot", true, 0, 0);
		field.ticks(90);
		field.board(bot, 1);
		CHECK(field.info(bot).vehicle == id && field.info(bot).seat == 1);
		game::BotManager bots(*field.world, field.settings);
		float took = -1;
		bool lone = false;
		for (int tick = 0; tick < 30 * 8 && took < 0; ++tick) {
			field.ticks(1, &bots);
			lone = lone || bots.behaviour(bot) == "LoneSeat";
			if (field.info(bot).vehicle == id && field.info(bot).seat == 0) {
				took = static_cast<float>(tick + 1) / 30;
			}
		}
		std::fprintf(stderr, "  botLoneSeat %d: the driver's seat after %.2f s (seat %d)\n", on, took, field.info(bot).seat);
		if (!on) {
			CHECK(took < 0 && !lone);
			CHECK(field.info(bot).vehicle == id && field.info(bot).seat == 1); // retail: there for good
			continue;
		}
		CHECK(lone);
		CHECK(took >= 1.9f && took < 4);
		field.ticks(30 * 6, &bots);
		CHECK(field.info(bot).vehicle == id && field.info(bot).seat == 0);
	}
}

// A gunner with a bot driving shoots at an enemy in its gun's reach: the
// Fixed seat's Fire behaviour (BBFireInfantery) picks the seat's gun
// (seatArmament) and the trigger fires it, the driver keeping its seat.
TEST(Bots_GunnerWithABotDriverFires)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	CarField field(gameDir);
	const bool enhanced = true;
	field.settings.enhanced = &enhanced;
	field.settings.botLoneSeat = &enhanced;
	field.templates.create("GenericProjectile", "bullet")->settings()["damage"] = "1";
	field.addCar("car_c", "car_firearm_c");
	world::ObjectTemplate* gun = field.templates.find("car_firearm_c");
	gun->settings()["velocity"] = "300";
	gun->settings()["fire.roundsPerMinute"] = "300";
	gun->settings()["aiTemplate"] = "car_firearm_c";
	std::string out;
	for (const char* line : {"weaponTemplate.create car_firearm_c", "weaponTemplate.setStrength Infantry 5",
			 "weaponTemplate.maxRange 100", "weaponTemplate.allowedDeviation 2", "aiSettings.setBehaviourModifier Fire 7.5",
			 "aiSettings.createBehaviourModifiers UnitWeights", "aiSettings.setBehaviourModifier Idle 1.0",
			 "aiSettings.setBehaviourModifier Change 1.0", "aiSettings.setBehaviourModifier Fire 1.0",
			 "aiSettings.setVehicleBehaviour Fixed Fire BBFireInfantery BBPFireInfantery 4 UCUnion UnitWeights",
			 "aiSettings.setViewDistance 200"}) {
		field.console.execute(line, out);
	}
	const uint32_t id = field.car("car_c", 3, 0);
	const int driver = field.soldier("Driver", true, 0, 0);
	const int gunner = field.soldier("Gunner", true, 0, 1);
	field.ticks(90);
	field.board(driver, 0);
	field.board(gunner, 1);
	CHECK(field.info(driver).vehicle == id && field.info(driver).seat == 0);
	CHECK(field.info(gunner).vehicle == id && field.info(gunner).seat == 1);
	field.templates.create("Soldier", "pac_light_soldier")->settings()["armor.maxHitPoints"] = "100";
	const int enemy = field.world->addPlayer("Enemy", 1, false);
	field.world->spawnSoldier(enemy);
	const physics::Vec3 at = field.info(gunner).position;
	field.world->setSoldierPosition(field.info(enemy).soldier, {at.x + 12, 0, at.z + 16});
	game::BotManager bots(*field.world, field.settings);
	bool fought = false;
	for (int tick = 0; tick < 30 * 10 && field.info(gunner).gunShots == 0; ++tick) {
		field.ticks(1, &bots);
		fought = fought || bots.behaviour(gunner) == "Fire";
	}
	std::fprintf(stderr, "  gunner %s, target %d, %u rounds; driver in seat %d\n", bots.behaviour(gunner).c_str(),
		bots.target(gunner), field.info(gunner).gunShots, field.info(driver).seat);
	CHECK(fought);
	CHECK(field.info(gunner).gunShots > 0);
	CHECK(field.info(gunner).vehicle == id && field.info(gunner).seat == 1);
	CHECK(field.info(driver).vehicle == id && field.info(driver).seat == 0);
}

// --director (Game/Director.h) on a round of bots: one bot fights an enemy
// in front of it, another stands alone far off. The director's observer sees
// the fight (the fire, the enemy in sight and range) and the idling, and its
// shots end on the fighting bot, leaving the idle one.
TEST(Director_CutsFromIdleBotToFightingOne)
{
	Field field;
	Console console;
	game::BotSettings settings = scriptedSettings(console);
	game::BotManager bots(*field.world, settings);
	const int idle = field.soldier(2, true, 300, 0); // nothing within its 120 m view
	const int fighter = field.soldier(2, true, 0, 0);
	const int enemy = field.soldier(1, false, 0, 30);
	game::GameWorld::PlayerInfo info;
	field.world->playerInfo(enemy, info);
	field.world->setHitPoints(info.soldier, 1e6f); // keeps the fight going
	// The idle bot first: it is the director's subject at the start, before anyone has fired.
	game::director::Director director(*field.world, &bots);
	std::vector<game::director::Cut> cuts;
	director.onCut = [&cuts](const game::director::Cut& cut) { cuts.push_back(cut); };
	int onFighter = 0, ticks = 0;
	for (int tick = 0; tick < 30 * 16; ++tick) {
		bots.update(1 / 30.0f);
		field.world->tick(1 / 30.0f);
		director.tick(1 / 30.0f);
		if (tick >= 30 * 10) {
			++ticks;
			onFighter += director.subject() == fighter;
		}
	}
	const game::director::Sample* f = director.observer().find(fighter);
	const game::director::Sample* i = director.observer().find(idle);
	CHECK(f && i);
	CHECK(director.observer().find(enemy) == nullptr); // a human isn't a subject
	if (!f || !i) {
		return;
	}
	std::printf("  fighter: interest %.1f (fired %.1f s ago, enemy in range %d); idle bot: %.1f, idle %.1f s; %zu cuts\n",
		game::director::interest(*f), f->sinceFired, f->enemyInRange, game::director::interest(*i), i->idleFor, cuts.size());
	std::printf("  idle bot: speed %.2f, behaviour idle %d, target %d, since fired %.1f, hit %.1f, in spawn %d, alive %.0f s\n", i->speed,
		i->idleBehaviour, i->hasTarget, i->sinceFired, i->sinceHit, i->inSpawn, i->aliveFor);
	for (const auto& c : cuts) {
		std::printf("    %.1f s: player %d, %s, %s\n", c.time, c.subject, game::director::modeName(c.mode), c.reason.c_str());
	}
	CHECK(f->sinceFired < 2 && f->enemyInRange && f->hasTarget && game::director::engaged(*f));
	CHECK(i->idleFor > 4 && !game::director::engaged(*i));
	CHECK(game::director::interest(*f) > game::director::interest(*i) + 4);
	CHECK(!cuts.empty() && cuts.back().subject == fighter);
	CHECK(onFighter == ticks);
	// The camera: on the fighter, a few metres from his eye at most (wide shots aside).
	game::camera::Look look;
	float fov = 0;
	CHECK(director.view(look, fov) && fov > 0.5f);
	field.world->playerInfo(fighter, info);
	const float away = std::sqrt(physics::lengthSquared(look.eye - info.position));
	CHECK(director.mode() == game::director::CameraMode::Wide ? away < 60 : away < 6);
}

// --director-mode kills with --director-first-person: the followed bot is
// killed, the death view holds, then the camera travels to the killer (no
// cut for the renderer, his first person and hidden body only on arrival);
// the interest mode cuts to the next bot outright.
TEST(Director_KillsTravelsFromTheDeathViewToTheKiller)
{
	for (const game::director::Policy policy : {game::director::Policy::Kills, game::director::Policy::Interest}) {
		const bool kills = policy == game::director::Policy::Kills;
		Field field;
		Console console;
		game::BotSettings settings = scriptedSettings(console);
		game::BotManager bots(*field.world, settings); // (not run: the bots stand, nobody fires)
		const int a = field.soldier(2, true, 0, 0);
		const int b = field.soldier(1, true, 0, 60);
		const int c = field.soldier(1, true, 60, 0);
		game::director::Settings shots;
		shots.policy = policy;
		shots.firstPersonShare = 1; // --director-first-person
		shots.wideShare = 0;
		game::director::Director director(*field.world, &bots, shots);
		std::vector<game::director::Cut> cuts;
		director.onCut = [&cuts](const game::director::Cut& cut) { cuts.push_back(cut); };
		const auto tick = [&] {
			field.world->tick(1 / 30.0f);
			director.tick(1 / 30.0f);
		};
		for (int i = 0; i < 30; ++i) {
			tick();
		}
		const int victim = director.subject();
		CHECK(victim >= 0);
		if (victim < 0) {
			return;
		}
		// Its killer: an enemy 60 m off.
		const int killer = victim == a ? b : a;
		game::GameWorld::PlayerInfo info;
		field.world->playerInfo(victim, info);
		field.world->applyDamage(info.soldier, 1000, killer);
		const size_t before = cuts.size();
		int cutTicks = 0, travelTicks = 0, shownWhileTravelling = 0, hiddenWhileFar = 0;
		float startGap = -1;
		bool arrived = false;
		game::camera::Look look, deathView;
		float fov = 0;
		for (int i = 0; i < 30 * 8 && !arrived; ++i) {
			const bool wasTravelling = director.travelling();
			tick();
			CHECK(director.view(look, fov));
			if (cuts.size() == before) {
				deathView = look;
				continue;
			}
			if (director.cutLastTick()) {
				++cutTicks;
			}
			if (director.travelling()) {
				++travelTicks;
				if (travelTicks == 1) {
					startGap = std::sqrt(physics::lengthSquared(look.eye - deathView.eye)); // on from the death view
				}
				shownWhileTravelling += director.firstPersonShown();
				field.world->playerInfo(director.subject(), info);
				hiddenWhileFar += !director.hidden().empty() && physics::lengthSquared(look.eye - info.position) > 9;
			} else if (wasTravelling || !kills) {
				arrived = true;
			}
		}
		CHECK(cuts.size() > before);
		if (cuts.size() <= before) {
			return;
		}
		const game::director::Cut& cut = cuts[before];
		std::printf("  %s: %s cut to player %d (killer %d), %d travel ticks (from %.2f m off the death view), %d cut ticks\n",
			game::director::policyName(policy), cut.reason.c_str(), cut.subject, killer, travelTicks, startGap, cutTicks);
		CHECK(cut.reason == (kills ? "killer" : "death"));
		if (kills) {
			CHECK(cut.subject == killer);
			// 60 m or so: 1.4 s or so of travel, never a cut.
			CHECK(travelTicks > 30 && travelTicks < 60 && cutTicks == 0);
			CHECK(shownWhileTravelling == 0 && hiddenWhileFar == 0);
			CHECK(startGap >= 0 && startGap < 0.5f);
		} else {
			CHECK(travelTicks == 0 && cutTicks == 1);
		}
		// There: in the new subject's eye, his first person on.
		CHECK(arrived);
		field.world->playerInfo(director.subject(), info);
		const float away = std::sqrt(physics::lengthSquared(look.eye - info.position));
		CHECK(away < 2.5f && director.firstPersonShown() && !director.hidden().empty());
		(void)c;
	}
}
