// Ground vehicles: the newCar2 tyre and spin functions, and a car on flat
// ground settling on its springs, driving, turning and braking.
#include "Console/Console.h"
#include "Game/GameWorld.h"
#include "Game/Vehicle.h"
#include "IO/File/FileManager.h"
#include "Physics/CollisionMeshFile.h"
#include "Physics/CollisionWorld.h"
#include "Render/MeshQueues.h"
#include "TestMain.h"
#include "World/Object.h"
#include "World/ObjectTemplate.h"
#include "World/ObjectTemplateManager.h"
#include "World/WorldConsole.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace dice::hfe;
using physics::Vec3;

namespace {

bool near(float a, float b, float tolerance = 1e-4f) { return std::fabs(a - b) <= tolerance; }

physics::Ground flatGround()
{
	physics::Ground ground;
	ground.height = [](float, float) { return 0.0f; };
	ground.heightAndNormal = [](float, float, Vec3& normal) {
		normal = {0, 1, 0};
		return 0.0f;
	};
	return ground;
}

// A car like eu_fav: an engine with two steering front wheels and two rear
// wheels, all springs.
struct Car {
	world::ObjectTemplateManager templates;
	std::unique_ptr<game::Vehicle> vehicle;
	physics::RigidBody body;
	physics::ContactResponse response;
	std::vector<Vec3> chassis;
	physics::Ground ground = flatGround();

	explicit Car(bool boost = false, const char* sprintFactor = "2.25")
	{
		templates.registerType(1, "PlayerControlObject");
		templates.registerType(2, "Engine");
		templates.registerType(3, "RotationalBundle");
		templates.registerType(4, "Spring");
		world::ObjectTemplate* root = templates.create("PlayerControlObject", "car");
		root->settings()["mass"] = "1800";
		if (boost) { // eu_fav.tweak's
			root->settings()["sprintRecoverTime"] = "15";
			root->settings()["sprintDissipationTime"] = "5";
			root->settings()["sprintLimit"] = "0.2";
			root->settings()["sprintFactor"] = sprintFactor;
		}
		world::ObjectTemplate* engine = templates.create("Engine", "car_engine");
		engine->settings()["engineType"] = "194";
		engine->settings()["torque"] = "100";
		engine->settings()["differential"] = "3";
		engine->settings()["numberOfGears"] = "4";
		engine->settings()["newCar2.maxRpm"] = "3250";
		engine->settings()["newCar2.minRpm"] = "500";
		engine->settings()["newCar2.brakeTorque"] = "300";
		engine->settings()["newCar2.engineFeedbackMod"] = "0.1";
		engine->settings()["newCar2.frictionTorque"] = "50";
		engine->settings()["newCar2.wheelLatScale"] = "0.05";
		engine->settings()["newCar2.wheelLatPeakAt"] = "0.3";
		engine->settings()["newCar2.wheelLatFrictionMod"] = "1.2";
		engine->settings()["newCar2.wheelLatDriveFrictionMod"] = "1.4";
		world::ObjectTemplate* steering = templates.create("RotationalBundle", "car_nav");
		steering->settings()["inputToYaw"] = "PIYaw";
		steering->settings()["maxRotation"] = "32/0/0";
		steering->settings()["minRotation"] = "-32/0/0";
		steering->settings()["maxSpeed"] = "1/0/0";
		steering->settings()["acceleration"] = "100/0/0";
		steering->settings()["automaticReset"] = "1";
		steering->settings()["snapToZeroOnNoInput"] = "1";
		world::ObjectTemplate* wheel = templates.create("Spring", "car_wheel");
		wheel->settings()["strength"] = "40";
		wheel->settings()["damping"] = "8";
		root->children().push_back({"car_engine", {0, -0.44f, 0}, {}});
		engine->children().push_back({"car_nav", {-0.95f, 0, 1.6f}, {}});
		engine->children().push_back({"car_nav", {0.95f, 0, 1.6f}, {}});
		engine->children().push_back({"car_wheel", {-0.95f, -0.15f, -1.4f}, {}});
		engine->children().push_back({"car_wheel", {0.95f, -0.15f, -1.4f}, {}});
		steering->children().push_back({"car_wheel", {0, -0.15f, 0}, {}});
		vehicle = game::Vehicle::fromTemplate(*root, templates, nullptr);

		body.position = {0, 1.5f, 0};
		body.setBounds({2.8f, 1.5f, 4.4f});
		body.gravityModifier = 2;
		body.centerOfMass = {0, 0, 0.5f};
		for (float x : {-1.2f, 1.2f}) {
			for (float z : {-2.0f, 2.2f}) {
				chassis.push_back({x, -0.5f, z});
				chassis.push_back({x, 0.9f, z});
			}
		}
	}

	void run(int ticks, game::VehicleInput input = {})
	{
		vehicle->setInput(input);
		for (int i = 0; i < ticks; ++i) {
			vehicle->tick(body, ground, 1 / 30.0f, 0.8f);
			body.step(1 / 30.0f);
			physics::collideWithGround(body, response, chassis, ground, {});
			response.solve(body);
		}
	}

	float forwardSpeed() const { return physics::dot(body.velocity, body.rotation.rows[2]); }
};

} // namespace

TEST(Vehicle_TyreCurve)
{
	CHECK(near(game::tyreCurve(0.05f, 0.1f, 0.7f), 0.5f));
	CHECK(near(game::tyreCurve(0.1f, 0.1f, 0.7f), 1.0f));
	CHECK(near(game::tyreCurve(1.0f, 0.1f, 0.7f), 0.7f));
	CHECK(near(game::tyreCurve(0.55f, 0.1f, 0.7f), 0.85f));
	CHECK(near(game::tyreCurve(-0.55f, 0.1f, 0.7f), -0.85f));
	CHECK(near(game::tyreCurve(5.0f, 0.1f, 0.7f), 0.7f)); // no lower than minDynamic
	CHECK(game::tyreCurve(0, 0.1f, 0.7f) == 0);
}

TEST(Vehicle_WheelSpinStep)
{
	CHECK(near(game::wheelSpinStep(0, 24.5f, 0, 24.5f, 1), 1));
	CHECK(near(game::wheelSpinStep(2, 0, 24.5f, 24.5f, 1), 1));
	CHECK(game::wheelSpinStep(0.5f, 0, 49, 24.5f, 1) == 0); // friction stops, not reverses
	CHECK(near(game::wheelSpinStep(-2, 0, 24.5f, 24.5f, 1), -1));
}

TEST(Vehicle_RotationalBundleAxis)
{
	// eu_fav's steering (EU_FAV_nav_LF): automaticReset, so the angle heads
	// for input x maxRotation at |acceleration| (100) degrees a second.
	game::RotationAxis nav;
	nav.minRotation = -32;
	nav.maxRotation = 32;
	nav.maxSpeed = 1;
	nav.acceleration = 100;
	nav.automaticReset = true;
	nav.snapToZero = true;
	float angle = 0, speed = 0;
	game::rotationAxisStep(nav, 1, 0.1f, angle, speed);
	CHECK(near(angle, 10));
	for (int i = 0; i < 5; ++i) {
		game::rotationAxisStep(nav, 1, 0.1f, angle, speed);
	}
	CHECK(near(angle, 32)); // at the limit
	game::rotationAxisStep(nav, 0.5f, 0.1f, angle, speed);
	CHECK(near(angle, 22)); // back towards half the lock
	game::rotationAxisStep(nav, 0, 0.1f, angle, speed);
	CHECK(angle == 0); // snapToZeroOnNoInput
	game::rotationAxisStep(nav, -1, 0.1f, angle, speed);
	CHECK(near(angle, -10));
	game::rotationAxisStep(nav, 1, 0.1f, angle, speed);
	CHECK(near(angle, 10)); // the other way: snapped to 0 first
	// Without automaticReset (a turret): the speed heads for input x
	// maxSpeed at |acceleration|, and the angle moves by it.
	game::RotationAxis turret;
	turret.maxSpeed = 90;
	turret.acceleration = 450;
	angle = speed = 0;
	game::rotationAxisStep(turret, 1, 0.1f, angle, speed);
	CHECK(near(speed, 45) && near(angle, 4.5f));
	game::rotationAxisStep(turret, 1, 0.1f, angle, speed);
	game::rotationAxisStep(turret, 1, 0.1f, angle, speed);
	CHECK(near(speed, 90) && near(angle, 4.5f + 9 + 9));
}

TEST(Vehicle_GearRatios)
{
	game::EngineSettings engine;
	CHECK(engine.gearRatio(1) == 1); // without setGearRatios every gear is 1
	engine.numberOfGears = 5;
	engine.setGearRatios({4, 3, 2, 1.5f, 1});
	CHECK(near(engine.gearRatio(1), 4));
	CHECK(near(engine.gearRatio(3), 2));
	CHECK(near(engine.gearRatio(5), 1));
	CHECK(near(engine.gearRatio(0), 4.8f)); // reverse
	engine.numberOfGears = 4; // gear 1 at 0.25: between the keys at 0.2 and 0.4
	CHECK(near(engine.gearRatio(1), 3.75f));
}

TEST(Vehicle_TyreForceOpposesSliding)
{
	game::EngineSettings engine;
	game::TyreContact contact;
	float along = 0, across = 0;
	// Sliding right over the ground: slip (wheel less ground) points left.
	const Vec3 force = game::tyreForce(engine, contact, {-0.5f, 0, 0}, {0, 0, 1}, {1, 0, 0}, &along, &across);
	CHECK(force.x < 0 && near(force.z, 0));
	CHECK(near(across, -1.0f)); // -0.5 * wheelLatScale 0.1 = half the peak, times wheelLatFrictionMod 2
	// Tilted ground grips less: the fourth power of the normal's height (retail 0x006b71f0).
	contact.normalY = 0.5f;
	const Vec3 tilted = game::tyreForce(engine, contact, {-0.5f, 0, 0}, {0, 0, 1}, {1, 0, 0});
	CHECK(near(tilted.x, force.x * 0.0625f));
}

// Expected values are retail BF2142.exe 0x006b71f0's own output, run in unicorn with the EU FAV's
// shipped newCar2 wheel settings (friLatBrakeMod 0.5 to exercise it) and the debug variables'
// initial values (grip scale 1, load exponent 3, slip-ratio mode off).
TEST(Vehicle_TyreForceMatchesRetailRoutine)
{
	game::EngineSettings e;
	e.wheelLongFrictionMod = 0.94f;
	e.wheelLongDriveFrictionMod = 1.5f;
	e.wheelLongPeakAt = 0.1f;
	e.wheelLongMinDynamicFriction = 0.7f;
	e.wheelLongScale = 0.1f;
	e.friLatBrakeMod = 0.5f;
	e.wheelLatFrictionMod = 1.2f;
	e.wheelLatDriveFrictionMod = 1.4f;
	e.wheelLatPeakAt = 0.3f;
	e.wheelLatMinDynamicFriction = 0.7f;
	e.wheelLatScale = 0.05f;
	const auto close = [](float a, float b) { return std::fabs(a - b) < 1e-5f; };
	game::TyreContact c;
	c.normalY = 0.8f;
	c.grip = 0.9f;
	c.drive = true;
	Vec3 f = game::tyreForce(e, c, {3, 0, -12}, {0, 0, 1}, {1, 0, 0});
	CHECK(close(f.x, 0.309657604f) && close(f.y, 0) && close(f.z, -0.363847673f));
	c = {};
	c.normalY = 0.6f;
	c.brakeLatMod = true;
	f = game::tyreForce(e, c, {-2.5f, 0, 4}, {0, 0, 1}, {1, 0, 0});
	CHECK(close(f.x, -0.0324000046f) && close(f.y, 0) && close(f.z, 0.109641619f));
}

TEST(Vehicle_CarSettlesDrivesTurnsAndBrakes)
{
	Car car;
	CHECK(car.vehicle != nullptr);
	if (!car.vehicle) {
		return;
	}
	CHECK(car.vehicle->wheels().size() == 4);
	CHECK(car.vehicle->wheels()[0].maxSteer == 32 && car.vehicle->wheels()[2].maxSteer == 0);

	// Resting on its springs: the chassis clear of the ground.
	car.run(90);
	const float rest = car.body.position.y;
	std::fprintf(stderr, "  at rest at %.3f (wheel compression %.3f)\n", rest, car.vehicle->wheels()[0].compression);
	CHECK(rest > 0.6f && rest < 1.5f);
	CHECK(std::fabs(car.body.velocity.y) < 0.05f);
	CHECK(std::fabs(car.body.position.x) < 0.01f && std::fabs(car.body.position.z) < 0.05f);

	// Standing with no throttle it holds the brake (0x0064e810), and the
	// clutch, which starts out, stays out while braking.
	CHECK(car.vehicle->braking() && car.vehicle->clutch() == 0 && car.vehicle->gear() == 1);
	// Throttle: the clutch comes in at 2 / gearChangeTime a second.
	car.run(1, {1, 0});
	CHECK(!car.vehicle->braking() && car.vehicle->clutch() > 0 && car.vehicle->clutch() < 0.2f);

	// Full throttle for three seconds.
	car.run(89, {1, 0});
	const float speed = car.forwardSpeed();
	std::fprintf(stderr, "  after 3 s: %.1f m/s, at z %.1f, gear %d, rpm %.2f\n", speed, car.body.position.z,
		car.vehicle->gear(), car.vehicle->rpm());
	CHECK(speed > 5);
	CHECK(car.body.position.z > 5);
	CHECK(std::fabs(car.body.position.x) < 1);

	// Steering right turns the heading right (yaw grows).
	const float yaw = car.body.rotation.yawPitchRoll().x;
	car.run(30, {1, 1});
	const float turned = car.body.rotation.yawPitchRoll().x - yaw;
	std::fprintf(stderr, "  turned %.1f degrees in 1 s\n", turned);
	CHECK(turned > 5);

	// Throttle back brakes.
	const float before = car.forwardSpeed();
	car.run(30, {-1, 0});
	std::fprintf(stderr, "  braking: %.1f -> %.1f m/s\n", before, car.forwardSpeed());
	CHECK(car.forwardSpeed() < before - 2);
	CHECK(car.vehicle->braking() || car.vehicle->gear() == 0);
}

// The FAV's boost: the PCO's own sprint (0x005c8e70 -> 0x006457f0 with no
// block or delay; the key's events 0x005cacf0 -> 0x00645760) drains over
// sprintDissipationTime and recovers over sprintRecoverTime; while it
// sprints the driven wheels' torque is x sprintFactor (0x006b7910). A car
// without the times never boosts (no dissipation time, 0x006457f0).
TEST(Vehicle_SprintBoost)
{
	float speeds[2] {};
	for (const bool boost : {false, true}) {
		Car car(boost);
		CHECK(car.vehicle != nullptr);
		if (!car.vehicle) {
			return;
		}
		car.vehicle->setOccupied(true);
		car.run(60);
		game::VehicleInput input;
		input.throttle = 1;
		input.boost = true;
		car.run(60, input); // two seconds, sprinting held
		speeds[boost] = car.forwardSpeed();
		const game::SprintStamina& sprint = car.vehicle->sprint();
		std::fprintf(stderr, "  %s: %.1f m/s after 2 s, stamina %.2f%s\n", boost ? "boosted" : "plain", speeds[boost],
			sprint.stamina(), sprint.sprinting() ? " (sprinting)" : "");
		if (!boost) {
			CHECK(!sprint.sprinting() && sprint.stamina() == 1);
			continue;
		}
		CHECK(sprint.sprinting());
		CHECK(std::fabs(sprint.stamina() - (1 - 2.0f / 5)) < 0.03f); // 5 s from full to empty
		int ticks = 60;
		while (sprint.sprinting() && ticks < 300) {
			car.run(1, input);
			++ticks;
		}
		std::fprintf(stderr, "  the boost ran out after %.2f s\n", ticks / 30.0f);
		CHECK(ticks >= 148 && ticks <= 156); // empty after 5 s: no more boost
		CHECK(!sprint.sprinting() && sprint.stamina() < 0.005f);
		input.boost = false;
		car.run(30, input); // a second's recovery: 1/15
		CHECK(std::fabs(sprint.stamina() - 1.0f / 15) < 0.01f);
		// Not again until past sprintLimit (0.2).
		input.boost = true;
		car.run(1, input);
		CHECK(!sprint.sprinting());
	}
	CHECK(speeds[1] > speeds[0] + 1);
}

// The PCO's update (0x005c8e70) steps its sprint (0x006457f0, the boost's
// events 0x2a / 0x2b) only while its slot 0x114 (0x005c6bb0: sprintFactor,
// +0x464) is over 0: with the FAV's times but a sprintFactor of 0 the boost
// never starts and the stamina neither drains nor recovers.
TEST(Vehicle_SprintNeedsASprintFactor)
{
	Car car(true, "0");
	CHECK(car.vehicle != nullptr);
	if (!car.vehicle) {
		return;
	}
	car.vehicle->setOccupied(true);
	game::VehicleInput input;
	input.throttle = 1;
	input.boost = true;
	car.run(60, input);
	CHECK(!car.vehicle->sprint().sprinting());
	CHECK(car.vehicle->sprint().stamina() == 1);
}

// The boost's request is the infantry's gate (0x004ce000): the sprint key
// with the player's own forward throttle, a new one each time the two come
// together, whatever the speed.
TEST(Vehicle_AltSprintBoosts)
{
	game::SoldierInput input;
	input.altSprint = true;
	for (const float throttle : {0.0f, -1.0f, 1.0f}) {
		input.throttle = throttle;
		const game::VehicleInput driven = game::GameWorld::driverInput(input, 1, 0);
		CHECK(driven.boost == (throttle > 0));
		CHECK(!driven.sprint); // the parts that read PISprint itself
	}
}

TEST(Vehicle_SprintNeedsForwardThrottle)
{
	Car car(true);
	CHECK(car.vehicle != nullptr);
	if (!car.vehicle) {
		return;
	}
	car.vehicle->setOccupied(true);
	car.run(60);
	const game::SprintStamina& sprint = car.vehicle->sprint();
	const auto keys = [&car](float throttle, bool shift, int ticks, float scale = 1) {
		game::SoldierInput input;
		input.throttle = throttle;
		input.sprint = shift;
		car.run(ticks, game::GameWorld::driverInput(input, scale, 0));
	};
	keys(0, true, 60); // standing
	CHECK(!sprint.sprinting() && sprint.stamina() == 1);
	keys(-1, true, 60); // backwards
	CHECK(!sprint.sprinting() && sprint.stamina() == 1);
	keys(1, true, 1); // forward with the key already down, still rolling back
	CHECK(car.forwardSpeed() < 0);
	CHECK(sprint.sprinting() && sprint.stamina() == 1); // the first tick drains nothing
	keys(1, true, 30);
	const float drained = sprint.stamina();
	CHECK(near(drained, 1 - 1.0f / 5, 1e-3f));
	keys(0, true, 1); // the throttle let go: ends the same tick, its drain the last
	CHECK(!sprint.sprinting() && near(sprint.stamina(), drained - 1.0f / 150, 1e-3f));
	keys(0, true, 30);
	CHECK(!sprint.sprinting() && near(sprint.stamina(), drained - 1.0f / 150 + 1.0f / 15, 1e-3f));
	keys(1, true, 1); // again, the key never let go
	CHECK(sprint.sprinting());
	keys(1, true, 160); // empty: holding both doesn't bring it back past the limit
	CHECK(!sprint.sprinting());
	keys(1, true, 150);
	CHECK(!sprint.sprinting() && sprint.stamina() > 0.2f);
	keys(0, true, 1);
	keys(1, true, 1);
	CHECK(sprint.sprinting());
	keys(0, false, 1);
	keys(1, true, 1, 0); // the EMP's scale comes after the gate
	CHECK(car.vehicle->input().throttle == 0 && sprint.sprinting());
}

// Off the ground the driven wheel still runs (0x006b8230 -> 0x006b7910
// with zero contact sums): no tyre force, but the engine spins the wheels
// up (no 0.99 decay) and their rpm still counts; with the throttle off
// the friction and engine brake torques slow them.
TEST(Vehicle_WheelsSpinInTheAir)
{
	Car car;
	if (!car.vehicle) {
		return;
	}
	car.ground.height = [](float, float) { return -100.0f; };
	car.ground.heightAndNormal = [](float, float, Vec3& normal) {
		normal = {0, 1, 0};
		return -100.0f;
	};
	car.body.gravityModifier = 0; // held in the air
	car.run(30, {1, 0});
	const float spun = car.vehicle->wheels()[2].spin;
	std::fprintf(stderr, "  in the air: spin %.2f rad/s, rpm %.2f, gear %d\n", spun, car.vehicle->rpm(), car.vehicle->gear());
	CHECK(!car.vehicle->wheels()[2].contact && spun > 1);
	CHECK(std::fabs(car.body.velocity.z) < 1e-3f); // no tyre force
	car.run(30, {0, 0});
	CHECK(car.vehicle->wheels()[2].spin < spun);
}

// An object's face under a wheel (the Spring's solve, 0x006ba7d0): the
// wheel moves out by its push-out less its root's, as the root's stood
// when the latest contact was added, along their mean normal, within
// 0..1 m. The spring then takes that as its compression.
TEST(Vehicle_ObjectContactCompressesTheSpringByThePushLessTheRoots)
{
	Car car;
	if (!car.vehicle) {
		return;
	}
	car.ground.height = [](float, float) { return -100.0f; };
	car.ground.heightAndNormal = [](float, float, Vec3& normal) {
		normal = {0, 1, 0};
		return -100.0f;
	};
	car.body.gravityModifier = 0;
	const Vec3 up {0, 1, 0};
	// The root was shoved 0.2 m down before the wheel's contact: 0.3 + 0.2.
	car.vehicle->touchObject(2, {0, 0.3f, 0}, {0, -0.2f, 0}, up, {}, 0.8f);
	Vec3 normal;
	CHECK(std::fabs(car.vehicle->objectCompression(car.vehicle->wheels()[2], normal) - 0.5f) < 1e-5f);
	car.run(1);
	CHECK(std::fabs(car.vehicle->wheels()[2].compression - 0.5f) < 1e-5f);
	CHECK(car.vehicle->wheels()[2].contact);
	// The latest contact's root push counts; pushes combine per axis.
	car.vehicle->touchObject(2, {0, 0.3f, 0}, {0, -0.2f, 0}, up, {}, 0.8f);
	car.vehicle->touchObject(2, {0, 0.4f, 0}, {}, up, {}, 0.8f);
	CHECK(std::fabs(car.vehicle->objectCompression(car.vehicle->wheels()[2], normal) - 0.4f) < 1e-5f);
	car.run(1);
	// Within 1 m however far the root went.
	car.vehicle->touchObject(2, {0, 0.6f, 0}, {0, -0.9f, 0}, up, {}, 0.8f);
	CHECK(std::fabs(car.vehicle->objectCompression(car.vehicle->wheels()[2], normal) - 1.0f) < 1e-5f);
	car.run(1);
	CHECK(std::fabs(car.vehicle->wheels()[2].compression - 1.0f) < 1e-5f);
	// The root pushed up past the wheel's own push: no compression.
	car.vehicle->touchObject(2, {0, 0.1f, 0}, {0, 0.3f, 0}, up, {}, 0.8f);
	CHECK(car.vehicle->objectCompression(car.vehicle->wheels()[2], normal) == 0.0f);
}

// A wheel no collision pass probed because its node was held stays as far pushed as it was and pushes the
// body by that alone; without the hold a wheel nothing touches is back at rest.
TEST(Vehicle_HeldWheelKeepsItsCompression)
{
	float speed[2] = {};
	for (const bool held : {false, true}) {
		Car car;
		if (!car.vehicle) {
			return;
		}
		car.ground.height = [](float, float) { return -100.0f; };
		car.ground.heightAndNormal = [](float, float, Vec3& normal) {
			normal = {0, 1, 0};
			return -100.0f;
		};
		car.body.gravityModifier = 0;
		const auto touch = [&] { car.vehicle->touchObject(2, {0, 0.3f, 0}, {}, {0, 1, 0}, {}, 0.8f); };
		const auto& wheel = car.vehicle->wheels()[2];
		touch();
		car.run(1);
		CHECK(std::fabs(wheel.compression - 0.3f) < 1e-5f && !wheel.firstStep);
		const float before = car.body.velocity.y;
		if (held) {
			car.vehicle->keepWheels();
		} else {
			touch();
		}
		car.run(1);
		CHECK(std::fabs(wheel.compression - 0.3f) < 1e-5f && !wheel.firstStep && wheel.contact == !held);
		speed[held] = car.body.velocity.y - before;
		car.run(1); // for one tick alone
		CHECK(wheel.compression == 0 && !wheel.contact);
	}
	std::fprintf(stderr, "  the kept wheel pushes by %.4f m/s, a touched one by %.4f\n", speed[1], speed[0]);
	CHECK(speed[1] > 0.01f && std::fabs(speed[1] - speed[0]) < 0.001f);
}

// The tyre's force acts at the contact's offset put on the wheel the solve has
// moved out (0x006b8129..0x006b8187): the contact point plus the compression
// along the normal, on the ground and on an object alike.
TEST(Vehicle_TyreForceActsWhereTheSpringMovedTheWheel)
{
	for (const bool object : {false, true}) {
		Car car;
		if (!car.vehicle) {
			return;
		}
		const float depth = 0.2f;
		const auto& wheel = car.vehicle->wheels()[2];
		car.body.position = {0, wheel.radius - wheel.mount.y - depth, 0}; // every wheel at one height
		Vec3 normal {0, 1, 0};
		if (object) {
			car.ground.height = [](float, float) { return -100.0f; };
			car.ground.heightAndNormal = [](float, float, Vec3& n) {
				n = {0, 1, 0};
				return -100.0f;
			};
			normal = {0.28f, 0.96f, 0}; // a sloping face: the wheel moves aside too
			car.vehicle->touchObject(2, normal * depth, {}, normal, {}, 0.8f);
		}
		car.body.velocity = {3, 0, 0}; // sliding sideways
		car.vehicle->tick(car.body, car.ground, 1 / 30.0f, 0.8f);
		CHECK(std::fabs(wheel.compression - depth) < 1e-4f);
		const Vec3 force = car.body.frictionAcceleration;
		CHECK(force.x < -1);
		// The mean moment about the length: x * fy - y * fx, the wheels' x cancelling on the ground.
		const Vec3 contact {object ? wheel.mount.x : 0.0f, wheel.mount.y - wheel.radius + depth, 0};
		const Vec3 arm = contact + normal * depth;
		const float expected = arm.x * force.y - arm.y * force.x;
		std::fprintf(stderr, "  %s: roll moment %.3f, at the moved wheel %.3f, at the contact %.3f\n", object ? "object" : "ground",
			car.body.frictionTorque.z, expected, contact.x * force.y - contact.y * force.x);
		CHECK(std::fabs(car.body.frictionTorque.z - expected) < 0.01f);
	}
}

// The Spring's solve (0x006ba7d0) moves an old-path wheel out by at most a metre, however deep the ground has
// it. The depths about a metre, and the force of as_tank's Spring (14 / 5) with the hull pushed out of the
// 2.08 m Test_range's stands in: the exe's step (0x006caef0) gives -5.46 a wheel, unlimited -167.84.
TEST(Vehicle_GroundMovesAnOldWheelAtMostAMetre)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "PlayerControlObject");
	templates.registerType(4, "Spring");
	world::ObjectTemplate* root = templates.create("PlayerControlObject", "hover");
	root->settings()["mass"] = "6000";
	world::ObjectTemplate* spring = templates.create("Spring", "hover_pad");
	spring->settings()["strength"] = "14";
	spring->settings()["damping"] = "5";
	root->children().push_back({"hover_pad", {0, 0, 0}, {}});
	float surface = 0;
	physics::Ground ground;
	ground.height = [&](float, float) { return surface; };
	ground.heightAndNormal = [&](float, float, Vec3& normal) {
		normal = {0, 1, 0};
		return surface;
	};
	struct Case { float depth, moved; };
	for (const Case c : {Case {-0.1f, 0}, {0.4f, 0.4f}, {0.999f, 0.999f}, {1.0f, 1.0f}, {1.001f, 1.0f}, {2.0825f, 1.0f}}) {
		const auto vehicle = game::Vehicle::fromTemplate(*root, templates, nullptr, game::Vehicle::Accept::Seats);
		CHECK(vehicle && vehicle->wheels().size() == 1);
		if (!vehicle || vehicle->wheels().size() != 1) return;
		const auto& wheel = vehicle->wheels()[0];
		CHECK(!wheel.newCar2);
		physics::RigidBody body;
		const auto tick = [&](float depth) {
			surface = depth - wheel.radius;
			body.acceleration = {};
			vehicle->tick(body, ground, 1 / 30.0f, 0.8f);
			return body.acceleration.y;
		};
		const float still = tick(c.depth);
		CHECK(near(wheel.compression, c.moved, 1e-5f) && wheel.contact == (c.depth > 0));
		CHECK(near(still, c.moved * 14 * 1.5f, 0.01f)); // the first step's rate is 0
		if (c.depth > 2) {
			const float out = tick(0.8452873f);
			std::fprintf(stderr, "  moved %.4f of %.4f m, then the hull comes out: %.2f\n", c.moved, c.depth, out);
			CHECK(near(out, -5.46f, 0.02f));
		}
	}
	// A moving object under the wheel too, its push past a metre: at the limit both the ground keeps the wheel, as without one.
	for (const float depth : {0.9f, 1.0f, 2.0825f}) {
		const auto vehicle = game::Vehicle::fromTemplate(*root, templates, nullptr, game::Vehicle::Accept::Seats);
		physics::RigidBody body;
		surface = depth - vehicle->wheels()[0].radius;
		vehicle->touchObject(0, {0, 1.5f, 0}, {}, {0, 1, 0}, {3, 0, 0}, 0.8f);
		vehicle->tick(body, ground, 1 / 30.0f, 0.8f);
		body.step(1 / 30.0f);
		CHECK(vehicle->wheels()[0].compression == 1);
		CHECK(depth < 1 ? body.velocity.x > 0.1f : body.velocity.x == 0);
	}
}

// The grip of the contact a tyre stands on: the last terrain vertex accepted
// (0x006ba66c) with its own material and the ground's under it, the deeper
// object's instead, the wreck's vertices once wrecked, and the vehicle's grip
// without a material table.
TEST(Vehicle_TyreGripFollowsTheContactItUses)
{
	physics::CollisionLod lod;
	lod.collisionType = 1;
	lod.vertices = {{-0.1f, -0.50f, 0}, {0, -0.55f, 0}, {0.1f, -0.52f, 0}}; // the second is the last to deepen
	lod.vertexMaterials = {5, 6, 7};
	lod.boundsMin = {-0.1f, -0.55f, 0};
	lod.boundsMax = {0.1f, -0.5f, 0};
	physics::CollisionLod wreck = lod;
	wreck.vertexMaterials = {8, 9, 8};
	physics::CollisionMeshFile mesh;
	mesh.version = 10;
	mesh.geometries = {{{{{lod}}, {{wreck}}}}};

	using Pairs = std::vector<std::pair<uint32_t, uint32_t>>;
	Pairs asked;
	const auto grip = [&](bool table, float objectDepth, size_t state) {
		Car car;
		car.templates.find("car_wheel")->settings()["collisionPart"] = "0";
		car.vehicle = game::Vehicle::fromTemplate(*car.templates.find("car"), car.templates, &mesh);
		CHECK(car.vehicle && car.vehicle->wheels().size() == 4);
		car.vehicle->setWheelCollisionState(mesh, state);
		const auto& wheel = car.vehicle->wheels()[2];
		const float side = wheel.mount.x;
		car.body.position = {0, 0.55f - wheel.mount.y - 0.1f, 0};
		car.ground.material = [side](float x, float) { return x < side - 0.05f ? 2u : 4u; }; // between the first two vertices
		asked.clear();
		if (table) {
			car.vehicle->setTyreFriction([&asked](uint32_t own, uint32_t ground) {
				asked.emplace_back(own, ground);
				return 0.01f * static_cast<float>(own) + 0.1f * static_cast<float>(ground);
			});
		}
		if (objectDepth > 0) {
			car.vehicle->touchObject(2, {0, objectDepth, 0}, {}, {0, 1, 0}, {}, 0.6f);
		}
		car.vehicle->tick(car.body, car.ground, 1 / 30.0f, 0.8f);
		CHECK(wheel.contact);
		return wheel.grip;
	};
	const auto was = [&asked](uint32_t own, uint32_t ground) {
		return std::find(asked.begin(), asked.end(), std::make_pair(own, ground)) != asked.end();
	};
	CHECK(std::fabs(grip(true, 0, 0) - 0.46f) < 1e-5f); // vertex 6 on ground 4
	CHECK(was(5, 2) && was(6, 4) && !was(7, 4));         // the third is shallower
	CHECK(std::fabs(grip(true, 0, 1) - 0.49f) < 1e-5f);
	CHECK(was(8, 2) && was(9, 4));
	CHECK(grip(true, 0.2f, 0) == 0.6f);                   // a deeper object
	CHECK(std::fabs(grip(true, 0.05f, 0) - 0.46f) < 1e-5f); // a shallower one
	CHECK(grip(false, 0, 0) == 0.8f);
	CHECK(grip(false, 0.2f, 0) == 0.6f);
}

// One wheel's contacts of a tick, and what BF2142.exe 1.51's passes, solve
// and drive (0x006bb050, 0x006b9260, 0x006ba7d0, 0x006b7910) make of them on
// the Car above, level at the origin. `at` is from the hub.
struct WheelTick {
	struct Hit {
		Vec3 at;
		float depth;
	};
	const char* name;
	Vec3 face; // the object's normal
	std::vector<Hit> hits;
	float share; // the mass share of the vehicle's velocity
	Vec3 faceVelocity;
	Vec3 slope;        // the ground's normal,
	float height;      // and its height under the hub
	float moved;       // the exe's: how far the solve moved the wheel,
	Vec3 point, force; // where the tyre pushes and how hard
};

// Car with only wheel `index` over that ground, moving and turning; three-vertex wheels to one side of their hubs.
struct WheelBench : Car {
	size_t index;

	WheelBench(size_t wheel, const WheelTick& tick) : index(wheel)
	{
		physics::CollisionLod lod;
		lod.collisionType = 1;
		lod.vertices = {{-0.35f, -0.5f, 0}, {-0.25f, -0.5f, 0.1f}, {-0.35f, -0.5f, -0.1f}};
		lod.boundsMin = {-0.35f, -0.5f, -0.1f};
		lod.boundsMax = {-0.25f, 0.5f, 0.1f};
		physics::CollisionMeshFile mesh;
		mesh.version = 10;
		mesh.geometries = {{{{{lod}}}}};
		templates.find("car_wheel")->settings()["collisionPart"] = "0";
		vehicle = game::Vehicle::fromTemplate(*templates.find("car"), templates, &mesh);
		vehicle->setTyreFriction([](uint32_t, uint32_t) { return 1.0f; });
		body.position = {};
		body.velocity = {2, -0.5f, 6};
		body.angularVelocity = {0.1f, 0.4f, -0.2f};
		const Vec3 hub = vehicle->wheels()[index].mount, slope = tick.slope;
		const float height = tick.height;
		ground.heightAndNormal = [hub, slope, height](float x, float z, Vec3& normal) {
			normal = {0, 1, 0};
			if (x * hub.x < 0 || z * hub.z < 0) {
				return -100.0f;
			}
			normal = slope;
			return height - (slope.x * (x - hub.x) + slope.z * (z - hub.z)) / slope.y;
		};
	}
	void check(const WheelTick& tick)
	{
		vehicle->tick(body, ground, 1 / 30.0f, 0.8f);
		const auto length = [](const Vec3& v) { return std::sqrt(physics::lengthSquared(v)); };
		const float moved = vehicle->wheels()[index].compression;
		const Vec3 torque = physics::cross(tick.point, tick.force);
		const float force = length(body.frictionAcceleration - tick.force), turn = length(body.frictionTorque - torque);
		std::fprintf(stderr, "  %s: moved %.4f (%.4f), force off by %.4f of %.1f, torque by %.4f of %.1f\n", tick.name, moved,
			tick.moved, force, length(tick.force), turn, length(torque));
		CHECK(near(moved, tick.moved, 1e-5f));
		CHECK(vehicle->wheels()[index].contact);
		CHECK(force < 1e-3f && turn < 2e-3f);
	}
};

// A Spring's vertices turn with the root, whatever its own steering (0x006b94b6): a wheel steered on a slope stands
// where a straight one does, and only its tyre's directions turn.
TEST(Vehicle_SteeringLeavesTheWheelsContactsInPlace)
{
	const std::vector<WheelTick> ticks {
		{"the ground alone", {}, {}, 1, {0, 0, 0}, {0.19518f, 0.9759f, 0.09759f}, -0.89f, 0.2799999f, {-1.24535f, -0.541748f, -1.42267f}, {-9.12834f, 0, -33.4571f}},
		{"steered on a slope", {}, {}, 1, {0, 0, 0}, {0.357771f, 0.894427f, 0.268328f}, -0.89f, 0.3699999f, {-1.16762f, -0.404062f, 1.64928f}, {-3.22123f, 0, -16.8409f}},
	};
	WheelBench straight(2, ticks[0]);
	straight.check(ticks[0]);
	WheelBench steered(0, ticks[1]);
	game::VehicleInput input;
	input.steer = 1;
	steered.vehicle->setInput(input);
	steered.body.position.y = 100;
	for (int i = 0; i < 60; ++i) {
		steered.vehicle->tick(steered.body, steered.ground, 1 / 30.0f, 0.8f);
	}
	CHECK(steered.vehicle->wheels()[0].steer == 32);
	steered.body.position = {};
	steered.check(ticks[1]);
}

// A wheel on an object and the ground at once: the object pass and the ground pass fill one response (0x006ba4c0), so
// the push combines per axis, the point, normal and velocity are means over both and the last contact's grip counts.
TEST(Vehicle_ObjectAndGroundContactsShareTheWheelsResponse)
{
	const std::vector<WheelTick> ticks {
		{"the ground deeper", {0.286039f, 0.953463f, 0.0953463f}, {{{0.0434783f, -0.413043f, 0}, 0.09534626f}, {{0.00434783f, -0.391304f, -0.1f}, 0.009534626f}}, 1, {0, 0, 0}, {-0.19518f, 0.9759f, -0.09759f}, -0.89f, 0.1546095f, {-1.08077f, -0.814149f, -1.40018f}, {-10.6512f, 0, -36.8298f}},
		{"opposing slopes", {0.668965f, 0.743294f, 0}, {{{0.0517241f, -0.396552f, 0}, 0.1114941f}, {{0.0172414f, -0.365517f, 0.1f}, 0.03716471f}, {{0.0172414f, -0.365517f, -0.1f}, 0.03716471f}}, 1, {0, 0, 0}, {-0.565916f, 0.808452f, 0.16169f}, -0.64f, 0.1993522f, {-1.08083f, -0.715917f, -1.37938f}, {-10.1856f, 0, -35.8936f}},
		{"both a metre deep", {0.0995037f, 0.995037f, 0}, {{{0.452381f, 0.404762f, 0}, 0.9452853f}, {{0.404762f, 0.409524f, 0.1f}, 0.8457816f}, {{0.404762f, 0.409524f, -0.1f}, 0.8457816f}}, 1, {0, 0, 0}, {-0.0995037f, 0.995037f, 0}, 0.31f, 1, {-0.797623f, 1.00256f, -1.38f}, {-12.2689f, 0, -36.9794f}},
		{"a free object moving away", {0, 0.957826f, 0.287348f}, {{{0.05f, -0.4f, 0}, 0.09578263f}, {{0.015f, -0.37f, -0.1f}, 0.02873479f}}, 0.4f, {3, 0.5f, -1}, {0, 0.995037f, -0.0995037f}, -0.91f, 0.1863783f, {-1.08375f, -0.754478f, -1.38215f}, {-2.34618f, 0, -38.758f}},
	};
	const auto touch = [](WheelBench& bench, const WheelTick& tick) {
		const physics::RigidBody& body = bench.body;
		for (const WheelTick::Hit& hit : tick.hits) {
			const Vec3 point = bench.vehicle->wheels()[bench.index].mount + hit.at;
			const Vec3 slip = (body.velocity + physics::cross(body.angularVelocity, point) - tick.faceVelocity) * tick.share;
			bench.vehicle->touchObject(bench.index, tick.face * (hit.depth * tick.share), {}, tick.face,
				tick.faceVelocity, 0.6f, hit.at, slip);
		}
	};
	for (const WheelTick& tick : ticks) {
		WheelBench bench(2, tick);
		touch(bench, tick);
		bench.check(tick);
	}
	// Ground no deeper than the object's push is refused (0x006b965b): the object holds the wheel alone.
	const WheelTick refused {"the object deeper", {0, 0.980581f, 0.196116f}, {{{0.15f, -0.2f, 0}, 0.2941742f}, {{0.09f, -0.22f, 0.1f}, 0.1765045f}, {{0.11f, -0.18f, -0.1f}, 0.2157277f}}, 1, {0, 0, 0}, {0.0995037f, 0.995037f, 0}, -0.99f, 0.2941742f, {-0.833333f, -0.501539f, -1.34231f}, {-5.97382f, 0, -20.6815f}};
	WheelBench bench(2, refused);
	touch(bench, refused);
	bench.vehicle->tick(bench.body, bench.ground, 1 / 30.0f, 0.8f);
	CHECK(near(bench.vehicle->wheels()[2].compression, refused.moved, 1e-5f));
	CHECK(bench.vehicle->wheels()[2].grip == 0.6f);
}

// The shipped FAVs' wheels and their collision parts. A Spring's
// collisionPart is a geometry of the vehicle's collision mesh (0x0063ccc0
// hands the template's +0x74 to the collision manager's slot 0x28,
// 0x006d8180, which picks the geometry by it); the mesh instance's +0x14
// is the sub-geometry, the state (0 normal, 1 wreck). The files lead every
// geometry with an empty sub-geometry, which the loader drops (0x006d8740
// → 0x006e5820), so the normal shape is sub-geometry 0 and the wreck 1, and
// the trailing geometries without LODs go.
TEST(Vehicle_ShippedWheelsResolveToTheirCollisionParts)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	io::FileManager files;
	files.setRootPath(gameDir);
	files.addSearchPath("mods/bf2142");
	files.setMountingAllowed(true);
	CHECK(files.mountArchive("Objects/Vehicles_server.zip", "Objects\\Vehicles"));
	files.setMountingAllowed(false);
	Console console {&files};
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	world::registerWorldConsoleMethods(console, templates, objects);
	world::registerUntypedTemplateProperties(console, templates, {"collisionPart", "strength", "damping"});
	struct Case {
		const char* name;
		const char* script;
		const char* mesh;
		std::vector<int> parts; // the wheels' in the tree's order
		float radius;           // the contact face's depth below the wheel's centre
	};
	for (const Case& c : {Case {"as_fav", "Objects/Vehicles/as_fav/as_fav.con", "Objects/Vehicles/as_fav/meshes/as_fav.collisionmesh",
							  {8, 10, 11, 12}, 0.49f},
			 Case {"eu_fav", "Objects/Vehicles/eu_fav/eu_fav.con", "Objects/Vehicles/eu_fav/meshes/eu_fav.collisionmesh",
				 {8, 10, 11, 13}, 0.55f}}) {
		std::string out;
		console.run(c.script, {}, out);
		const world::ObjectTemplate* root = templates.find(c.name);
		CHECK(root != nullptr);
		std::vector<uint8_t> data;
		CHECK(files.readFile(c.mesh, data));
		const auto mesh = physics::parseCollisionMesh(data);
		CHECK(mesh.has_value());
		if (!root || !mesh) {
			continue;
		}
		CHECK(mesh->geometries.size() == 15); // 46 in the file, 31 empty at the end
		// Geometry 0: the hull and its wreck, the first sub-geometry gone.
		CHECK(mesh->geometries[0].subGeometries.size() == 2);
		const physics::CollisionSubGeometry* hull = physics::collisionPart(*mesh, 0);
		const physics::CollisionSubGeometry* wreck = physics::collisionPart(*mesh, 0, 1);
		CHECK(hull && wreck && physics::collisionLodFor(*mesh, *hull, 1) && physics::collisionLodFor(*mesh, *wreck, 1));
		CHECK(physics::collisionLodFor(*mesh, *hull, 2));
		CHECK(physics::collisionLodFor(*mesh, *wreck, 2) == physics::collisionLodFor(*mesh, *wreck, 1));
		// Only the hull collides: its vehicle LOD's faces, not the wreck's too.
		physics::CollisionWorld world;
		world.addMesh(*mesh, physics::CollisionUser::Vehicle, {}, {}, 1, {});
		CHECK(world.triangles() <= physics::collisionLodFor(*mesh, *hull, 1)->faces.size());
		CHECK(world.triangles() + 4 > physics::collisionLodFor(*mesh, *hull, 1)->faces.size());

		const auto vehicle = game::Vehicle::fromTemplate(*root, templates, &*mesh);
		CHECK(vehicle != nullptr);
		if (!vehicle) {
			continue;
		}
		CHECK(vehicle->wheels().size() == c.parts.size());
		for (size_t i = 0; i < vehicle->wheels().size() && i < c.parts.size(); ++i) {
			const game::Vehicle::Wheel& wheel = vehicle->wheels()[i];
			CHECK(wheel.collisionPart == c.parts[i]);
			// The part is the wheel: a projectile LOD round it and a vehicle
			// LOD of one face, the contact, under its centre.
			const physics::CollisionSubGeometry* part = physics::collisionPart(*mesh, static_cast<size_t>(wheel.collisionPart));
			CHECK(part != nullptr);
			if (!part) {
				continue;
			}
			const physics::CollisionLod* contact = physics::collisionLodFor(*mesh, *part, 1);
			CHECK(contact && contact->faces.size() == 1 && physics::collisionLodFor(*mesh, *part, 0));
			CHECK(near(wheel.radius, c.radius, 0.02f));
			CHECK(wheel.spinRadius > 0.9f && wheel.spinRadius < 1.1f);
			std::printf("  %s %s: part %d radius %.3f spin %.3f\n", c.name, wheel.spring.c_str(), wheel.collisionPart,
				wheel.radius, wheel.spinRadius);
		}
	}
}

// An idle FAV shows no EMP lightning: its eu_fav_EMP_trigger EffectBundle
// (startOnEffects bit 17, not at creation) holds e_EMP_Fav, whose meshes
// only the effect system draws once the bundle starts (0x0061a4e0); the
// object's own drawing doesn't go into bundles (render::drawnWithObject).
TEST(Vehicles_IdleBundlesAreNotDrawnWithTheObject)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	io::FileManager files;
	files.setRootPath(gameDir);
	files.addSearchPath("mods/bf2142");
	files.setMountingAllowed(true);
	CHECK(files.mountArchive("Objects/Vehicles_server.zip", "Objects\\Vehicles"));
	files.setMountingAllowed(false);
	Console console {&files};
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	world::registerWorldConsoleMethods(console, templates, objects);
	std::string out;
	console.run("Objects/Vehicles/eu_fav/eu_fav.con", {}, out);
	const world::ObjectTemplate* fav = templates.find("eu_fav");
	CHECK(fav != nullptr);
	if (!fav) {
		return;
	}
	const world::ObjectTemplate* trigger = templates.find("eu_fav_EMP_trigger");
	CHECK(trigger && trigger->typeName() == "EffectBundle");
	const auto reaches = [&](bool filtered) {
		bool found = false;
		std::function<void(const world::ObjectTemplate&, int)> walk = [&](const world::ObjectTemplate& t, int depth) {
			for (const world::ChildTemplate& child : t.children()) {
				if (child.name == "e_EMP_Fav") {
					found = true;
				}
				const world::ObjectTemplate* c = templates.find(child.name);
				if (c && depth < 8 && (!filtered || render::drawnWithObject(c->typeName()))) {
					walk(*c, depth + 1);
				}
			}
		};
		walk(*fav, 0);
		return found;
	};
	CHECK(reaches(false));
	CHECK(!reaches(true));
	CHECK(render::drawnWithObject("PlayerControlObject") && render::drawnWithObject("RotationalBundle"));
}

// startAutoRotateOnEnter (0x00565600, 0x00565a20): a bundle with it (the
// APC's flaps, bay doors, rotors) turns with an input of 1 on each axis
// while someone is aboard; on the exit its speeds go to 0 and
// restoreRotationOnExit puts it back.
TEST(Vehicle_AutoRotateOnEnter)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "PlayerControlObject");
	templates.registerType(2, "RotationalBundle");
	world::ObjectTemplate* root = templates.create("PlayerControlObject", "apc");
	world::ObjectTemplate* flap = templates.create("RotationalBundle", "apc_flap");
	flap->settings()["maxRotation"] = "0/90/0";
	flap->settings()["minRotation"] = "0/0/0";
	flap->settings()["maxSpeed"] = "0/45/0";
	flap->settings()["acceleration"] = "0/1000/0";
	flap->settings()["startAutoRotateOnEnter"] = "1";
	flap->settings()["restoreRotationOnExit"] = "1";
	templates.registerType(3, "Engine");
	templates.create("Engine", "apc_engine")->settings()["engineType"] = "c_ETCar";
	root->children().push_back({"apc_engine", {}, {}});
	root->children().push_back({"apc_flap", {0, 1, 0}, {}});
	auto vehicle = game::Vehicle::fromTemplate(*root, templates, nullptr);
	CHECK(vehicle != nullptr);
	if (!vehicle) {
		return;
	}
	physics::RigidBody body;
	body.position = {0, 1, 0};
	const physics::Ground ground = flatGround();
	const auto flapAngle = [&] {
		for (const auto& part : vehicle->parts()) {
			if (part.name == "apc_flap") {
				return part.angle[1];
			}
		}
		return -1.0f;
	};
	for (int i = 0; i < 30; ++i) {
		vehicle->tick(body, ground, 1 / 30.0f, 0);
	}
	CHECK(flapAngle() == 0);
	vehicle->setOccupied(true);
	for (int i = 0; i < 30; ++i) {
		vehicle->tick(body, ground, 1 / 30.0f, 0);
	}
	std::fprintf(stderr, "  the flap after a second aboard: %.1f\n", flapAngle());
	CHECK(flapAngle() > 40 && flapAngle() <= 90);
	vehicle->setOccupied(false);
	vehicle->tick(body, ground, 1 / 30.0f, 0);
	CHECK(flapAngle() == 0);
}

// rememberExcessInput (0x00563bd0): an input past 1 is banked (within
// +-40) and drained 1 a tick; an input against the bank empties it and is
// taken as it is.
TEST(Vehicle_RememberExcessInputEmptiesOnAReversal)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "PlayerControlObject");
	templates.registerType(2, "RotationalBundle");
	templates.registerType(3, "Engine");
	world::ObjectTemplate* root = templates.create("PlayerControlObject", "gunship");
	world::ObjectTemplate* rotor = templates.create("RotationalBundle", "gunship_engine");
	rotor->settings()["inputToYaw"] = "PIRoll";
	rotor->settings()["maxRotation"] = "90/0/0";
	rotor->settings()["minRotation"] = "-90/0/0";
	rotor->settings()["maxSpeed"] = "30/0/0";
	rotor->settings()["acceleration"] = "1000/0/0";
	rotor->settings()["rememberExcessInput"] = "1";
	templates.create("Engine", "gunship_motor")->settings()["engineType"] = "c_ETCar";
	root->children().push_back({"gunship_motor", {}, {}});
	root->children().push_back({"gunship_engine", {0, 1, 0}, {}});
	auto vehicle = game::Vehicle::fromTemplate(*root, templates, nullptr);
	CHECK(vehicle != nullptr);
	if (!vehicle) {
		return;
	}
	vehicle->setOccupied(true);
	physics::RigidBody body;
	body.position = {0, 1, 0};
	const physics::Ground ground = flatGround();
	const auto bank = [&] {
		for (const auto& part : vehicle->parts()) {
			if (part.name == "gunship_engine") {
				return part.excess[0];
			}
		}
		return -100.0f;
	};
	game::VehicleInput input;
	input.roll = 5;
	vehicle->setInput(input);
	vehicle->tick(body, ground, 1 / 30.0f, 0);
	CHECK(near(bank(), 4));
	input.roll = 0;
	vehicle->setInput(input);
	vehicle->tick(body, ground, 1 / 30.0f, 0);
	CHECK(near(bank(), 3)); // drained 1
	input.roll = -0.5f;
	vehicle->setInput(input);
	vehicle->tick(body, ground, 1 / 30.0f, 0);
	CHECK(near(bank(), 0)); // against the bank: emptied
	input.roll = 50;
	vehicle->setInput(input);
	vehicle->tick(body, ground, 1 / 30.0f, 0);
	CHECK(near(bank(), 39)); // held at 40, less the tick's 1
}

// The PCO's rotational regulators (0x005c9ec0's indices 0..2: regulatePitch,
// regulateYaw, regulateRoll on their inputs): out = clamp(((R_i . w) /
// seconds x b + R_i . w) x a, -1, 1), replacing an input that is 0 or of
// the same sign and smaller.
// A liftRegulated wing (0x0064fd40, 0x006cb780's tail): the node's
// regulator replaces the flap's pitch input the next tick. At rest the lift
// is 0, so the input is (0 + regulateToLift 4.91) x -14.73 x 0.101833,
// within -1: the flap turns down at full rate with no input given. The
// template defaults are wingLift 1 and flapLift 0.1 (0x0062a2c0).
TEST(Vehicle_WingLiftRegulated)
{
	const auto flapAfter = [](bool regulated) {
		world::ObjectTemplateManager templates;
		templates.registerType(1, "PlayerControlObject");
		templates.registerType(2, "Wing");
		world::ObjectTemplate* root = templates.create("PlayerControlObject", "jetski");
		world::ObjectTemplate* wing = templates.create("Wing", "jetski_wing");
		wing->settings()["maxRotation"] = "0/30/0";
		wing->settings()["minRotation"] = "0/-30/0";
		wing->settings()["maxSpeed"] = "0/60/0";
		wing->settings()["acceleration"] = "0/600/0";
		if (regulated) {
			wing->settings()["liftRegulated"] = "1";
		}
		root->children().push_back({"jetski_wing", {}, {}});
		auto vehicle = game::Vehicle::fromTemplate(*root, templates, nullptr, game::Vehicle::Accept::Flight);
		if (!vehicle) {
			return 1e9f;
		}
		vehicle->setOccupied(true);
		const physics::Ground ground = flatGround();
		physics::RigidBody body;
		body.position = {0, 1, 0};
		for (int i = 0; i < 3; ++i) {
			vehicle->tick(body, ground, 1 / 30.0f, 0);
		}
		for (const auto& part : vehicle->parts()) {
			if (part.type == "Wing") {
				return part.angle[1];
			}
		}
		return 1e9f;
	};
	CHECK(near(flapAfter(false), 0.0f));
	CHECK(flapAfter(true) < -0.5f);
}

TEST(Vehicle_RotationalRegulators)
{
	world::ObjectTemplateManager templates;
	templates.registerType(1, "PlayerControlObject");
	templates.registerType(2, "Engine");
	world::ObjectTemplate* root = templates.create("PlayerControlObject", "boat");
	root->settings()["regulateYawInput"] = "PIYaw";
	root->settings()["regulateYaw"] = "-0.1/0.01";
	templates.create("Engine", "boat_engine")->settings()["engineType"] = "c_ETCar";
	root->children().push_back({"boat_engine", {}, {}});
	auto vehicle = game::Vehicle::fromTemplate(*root, templates, nullptr);
	CHECK(vehicle != nullptr);
	if (!vehicle) {
		return;
	}
	vehicle->setOccupied(true);
	const physics::Ground ground = flatGround();
	const auto steered = [&](float steer) {
		physics::RigidBody body;
		body.position = {0, 1, 0};
		body.angularVelocity = {0, 2, 0};
		game::VehicleInput input;
		input.steer = steer;
		vehicle->setInput(input);
		vehicle->tick(body, ground, 1 / 30.0f, 0);
		return vehicle->regulatedInput().steer;
	};
	// (2 x 30 x 0.01 + 2) x -0.1 = -0.26
	CHECK(near(steered(0), -0.26f, 1e-4f));
	CHECK(near(steered(-0.1f), -0.26f, 1e-4f));
	CHECK(near(steered(-0.5f), -0.5f));
	CHECK(near(steered(0.5f), 0.5f));
}

// 0x006539f0 switches only parts with a collision instance, and 0x006e5df0
// leaves a geometry with one sub-geometry unswitched: a wheel without its
// own collision part, or whose part has no wreck state, keeps holding the
// hull at its radius once the vehicle is a wreck.
TEST(Vehicle_WreckLeavesWheelsWithoutWreckGeometry)
{
	for (const bool ownPart : {false, true}) {
		Car car;
		if (ownPart) {
			car.templates.find("car_wheel")->settings()["collisionPart"] = "0";
		}
		physics::CollisionMeshFile mesh;
		mesh.version = 9;
		mesh.geometries.resize(1);
		mesh.geometries[0].subGeometries.resize(1); // no wreck state
		car.vehicle = game::Vehicle::fromTemplate(*car.templates.find("car"), car.templates, &mesh);
		CHECK(car.vehicle->wheels()[0].collisionPart == (ownPart ? 0 : -1));
		const float radius = car.vehicle->wheels()[0].radius;
		car.vehicle->setWheelCollisionState(mesh, 1);
		CHECK(car.vehicle->wheels()[0].contactEnabled);
		CHECK(car.vehicle->wheels()[0].radius == radius);
		car.body.position.y = 0.7f;
		car.vehicle->tick(car.body, car.ground, 1 / 30.0f, 0.8f);
		CHECK(car.body.acceleration.y > 0);
		CHECK(car.vehicle->wheels()[0].contact);
	}
}

TEST(Vehicle_WheelTriangleContactsGroundWhenItsCentreProbeClearsIt)
{
	Car car;
	car.templates.find("car_wheel")->settings()["collisionPart"] = "0";
	physics::CollisionMeshFile mesh;
	mesh.version = 9;
	mesh.geometries.resize(1);
	mesh.geometries[0].subGeometries.resize(1);
	physics::CollisionLod hull;
	hull.boundsMin = {-0.4f, -0.5f, -0.1f};
	hull.boundsMax = {0.4f, 0.5f, 0.1f};
	physics::CollisionLod triangle;
	triangle.collisionType = 1;
	triangle.vertices = {{{-0.4f, -0.5f, 0}}, {{-0.3f, -0.5f, 0.1f}}, {{-0.4f, -0.5f, -0.1f}}};
	triangle.boundsMin = {-0.4f, -0.5f, -0.1f};
	triangle.boundsMax = {-0.3f, -0.5f, 0.1f};
	mesh.geometries[0].subGeometries[0].lods = {hull, triangle};
	car.vehicle = game::Vehicle::fromTemplate(*car.templates.find("car"), car.templates, &mesh);
	car.body.rotation = physics::Mat3::fromYawPitchRoll({0, 0, 5});
	const auto& wheel = car.vehicle->wheels().front();
	// Place the wheel centre 0.51 m up. Its LOD extends to the side, so
	// the rotated triangle penetrates the ground with the centre probe clear.
	car.body.position.y = 0.51f - car.body.rotation.transform(wheel.mount).y;
	CHECK(0.51f - car.body.rotation.rows[1].y * wheel.radius > 0);
	car.vehicle->tick(car.body, car.ground, 1 / 30.0f, 0.8f);
	CHECK(wheel.contact);
	CHECK(wheel.compression > 0.02f);
}

TEST(Vehicle_WreckCanKeepAuthoredWheelSupport)
{
	Car car;
	car.templates.find("car_wheel")->settings()["collisionPart"] = "0";
	physics::CollisionMeshFile mesh;
	mesh.version = 9;
	mesh.geometries.resize(1);
	mesh.geometries[0].subGeometries.resize(2);
	physics::CollisionLod lod;
	lod.collisionType = 1;
	lod.vertices = {{{-0.1f, -0.3f, 0}}, {{0.1f, -0.3f, 0}}, {{0, -0.3f, 0.1f}}};
	lod.boundsMin = {-0.1f, -0.3f, 0};
	lod.boundsMax = {0.1f, -0.3f, 0.1f};
	mesh.geometries[0].subGeometries[1].lods.push_back(lod);
	car.vehicle = game::Vehicle::fromTemplate(*car.templates.find("car"), car.templates, &mesh);
	car.vehicle->setWheelCollisionState(mesh, 1);
	car.body.position.y = 0.7f;
	car.vehicle->tick(car.body, car.ground, 1/30.0f, 0.8f);
	CHECK(car.body.acceleration.y > 0);
	CHECK(car.vehicle->wheels()[0].contact);

	// Switching to an empty state drops the ground and the object under the
	// wheels, not the springs' displacement (+0x26c): they come back to rest in
	// one step, which their damping alone answers (0x006caef0), and then push nothing.
	float rebound = 0;
	for (const auto& wheel : car.vehicle->wheels()) {
		CHECK(wheel.compression > 0.01f && !wheel.firstStep);
		rebound -= wheel.compression * 30 * wheel.damping;
	}
	car.vehicle->touchObject(0, {0, 0.5f, 0}, {}, {0, 1, 0}, {}, 0.8f);
	car.vehicle->setWheelCollisionState(mesh, 0);
	for (const float expected : {rebound, 0.0f}) {
		car.body.acceleration = {};
		car.vehicle->tick(car.body, car.ground, 1/30.0f, 0.8f);
		CHECK(near(car.body.acceleration.y, expected, 1e-3f));
		CHECK(!car.vehicle->wheels()[0].contact);
		CHECK(car.vehicle->wheels()[0].objectGround.count == 0);
	}
}

#include "TitanLevel.h"

namespace {

struct HoverRun {
	bool entered = false;
	float rest = 0;            // the hull's origin over the surface, settled
	float lowest = 1e9f;       // the same, lowest while driving
	float highest = -1e9f;
	float distance = 0;        // along its heading in the drive
};

// as_tank set down at (x, z) facing +z over a surface at `surfaceY` (the
// heightmap or a static mesh), entered by a player, left to settle and then
// driven forward (W) for `seconds`.
HoverRun driveHoverTank(titantest::TitanLevel& level, float x, float z, float surfaceY, float seconds)
{
	HoverRun r;
	world::Object* tank = level.objects.create(level.templates.find("as_tank"), {x, surfaceY + 2.5f, z});
	tank->setTeam(2);
	level.run(3);
	r.rest = tank->position().y - surfaceY;
	const int player = level.world->addPlayer("Hover", 2, false);
	CHECK(level.world->spawnSoldier(player));
	game::GameWorld::PlayerInfo info;
	level.world->playerInfo(player, info);
	const world::Vec3 at = tank->position();
	level.world->setSoldierPosition(info.soldier, {at.x + 3.0f, surfaceY + 0.2f, at.z});
	level.run(0.5f);
	game::SoldierInput use;
	use.use = true;
	level.world->setInput(player, use);
	level.run(0.2f);
	level.world->setInput(player, {});
	level.run(0.5f);
	level.world->playerInfo(player, info);
	r.entered = info.vehicle == tank->id();
	const world::Vec3 start = tank->position();
	game::SoldierInput drive;
	drive.throttle = 1;
	for (int i = 0; i < static_cast<int>(seconds * 30); ++i) {
		level.world->setInput(player, drive);
		level.world->tick(1 / 30.0f);
		const float c = tank->position().y - surfaceY;
		r.lowest = std::min(r.lowest, c);
		r.highest = std::max(r.highest, c);
	}
	r.distance = tank->position().z - start.z;
	level.world->setInput(player, {});
	level.objects.remove(tank->id());
	level.run(0.2f);
	return r;
}

} // namespace

// Remaster's Test_range holds an as_tank (holdObject) 2.08 m in the ground. Let go by its driver, its hull
// comes out in a tick while its Springs count a metre at most (0x006ba7d0). Their damping still throws
// it back down, at 5.35 m/s; for the whole move out it was 19 m/s.
TEST(Vehicles_TankHeldInTheGroundIsLetGoGently)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	const char* mod = "mods/Project_Remaster_v17_Final";
	if (!gameDir || !test::runs(mod)) {
		return;
	}
	titantest::TitanLevel level(gameDir, "Test_range", 1, false, mod, true, nullptr, "gpm_cq");
	CHECK(level.loaded);
	if (!level.loaded) {
		return;
	}
	level.world->startRound();
	level.run(3);
	const game::ObjectSpawner* spawner = nullptr;
	for (const auto& s : level.world->spawners()) {
		const world::Object* object = level.objects.find(s->lastSpawned());
		if (object && s->holding() && object->objectTemplate()->name() == "as_tank") {
			spawner = s.get();
		}
	}
	CHECK(spawner != nullptr);
	if (!spawner) {
		return;
	}
	const uint32_t id = spawner->lastSpawned();
	const world::Vec3 at = level.objects.find(id)->position();
	const int driver = level.world->addPlayer("Driver", level.objects.find(id)->team() == 1 ? 1 : 2, false);
	CHECK(level.world->spawnSoldier(driver));
	game::GameWorld::PlayerInfo info;
	game::SoldierInput use;
	use.use = true;
	for (int k = 0; k < 64 && info.vehicle != id; ++k) {
		level.world->playerInfo(driver, info);
		level.world->setSoldierPosition(info.soldier, {at.x + (k / 8) * std::sin(k * 0.785f), at.y, at.z + (k / 8) * std::cos(k * 0.785f)});
		level.world->setInput(driver, use);
		level.run(1 / 30.0f);
		level.world->setInput(driver, {});
		level.run(1 / 30.0f);
		level.world->playerInfo(driver, info);
	}
	CHECK(info.vehicle == id && spawner->holding());
	const float hp = level.world->hitPoints(id);
	float deepest = 0, down = 0, hpLow = hp;
	int out = 0;
	game::SoldierInput drive;
	drive.throttle = 0.5f;
	level.world->setInput(driver, drive);
	for (int tick = 0; tick < 200 && out < 60; ++tick) {
		level.run(1 / 30.0f);
		for (const auto& wheel : level.world->vehicle(id)->wheels()) {
			deepest = std::max(deepest, wheel.compression);
		}
		if (!spawner->holding()) {
			++out;
			physics::Vec3 position, velocity;
			level.world->bodyMotion(id, position, velocity);
			down = std::min(down, velocity.y);
			hpLow = std::min(hpLow, level.world->hitPoints(id));
		}
	}
	std::fprintf(stderr, "  wheels moved out %.4f m, let go: down %.2f m/s, hp %.1f of %.1f\n", deepest, down, hpLow, hp);
	CHECK(out == 60);
	CHECK(deepest <= 1);
	CHECK(down > -8);      // the springs' damping of an unlimited move: -19
	CHECK(hp - hpLow < 15); // thrown out by it: 27
}

// The hover tank over a bridge deck (a static mesh) floats and drives as it
// does over the heightmap. Its antigravs are Springs whose vehicle LODs probe
// down into the deck (GameWorld::wheelProbes); their contacts' friction is
// the antigrav part's material against the deck's (4351 veh_tank_hover,
// friction 0.2 multiplied: 0.14 on the deck's concrete), as the vertex pass
// records them (0x006bb050, A's vertex material), not the root template's
// material 0 against it (0.725), which held it to a crawl over the deck.
TEST(Vehicles_HoverTankFloatsOverABridgeDeck)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	titantest::TitanLevel level(gameDir, "Suez_Canal", 48, true, nullptr, true);
	if (!level.loaded || !level.templates.find("as_tank")) {
		return;
	}
	// The first surface under a point: a static mesh's or the heightmap's.
	const auto surface = [&](float x, float z) {
		float fraction = 1;
		uint32_t object = 0;
		return level.world->segmentHit({x, 100, z}, {x, 0, z}, 0, fraction, object) ? 100 - 100 * fraction : -1.0f;
	};
	// The reference: a flat 60 m run of bare heightmap.
	float fx = 0, fz = 0;
	bool found = false;
	for (float z = -400; z < 400 && !found; z += 10) {
		for (float x = -700; x < 700 && !found; x += 10) {
			float lo = 1e9f, hi = -1e9f;
			bool bare = true;
			for (float d = -10; d <= 60 && bare; d += 2) {
				for (float w = -6; w <= 6; w += 3) {
					const float h = level.world->terrainHeight(x + w, z + d);
					lo = std::min(lo, h);
					hi = std::max(hi, h);
					bare = bare && std::fabs(surface(x + w, z + d) - h) < 0.05f;
				}
			}
			if (bare && hi - lo < 0.05f && lo > 5) {
				fx = x, fz = z, found = true;
			}
		}
	}
	CHECK(found);
	if (!found) {
		return;
	}
	const HoverRun ground = driveHoverTank(level, fx, fz, level.world->terrainHeight(fx, fz), 4);
	// bridge_industrial_01_c's deck over the canal (the span at -99, -128 of
	// Titan_WalkerSweepsTheSuezBridges): 50.34 from z -160 to -95, the canal
	// bed 5 m and more below it.
	const float deckY = surface(-99, -150);
	CHECK(deckY > level.world->terrainHeight(-99, -150) + 5);
	const HoverRun deck = driveHoverTank(level, -99, -150, deckY, 4);
	std::fprintf(stderr, "  as_tank on the heightmap at %.0f %.0f: rest %.2f, %.2f..%.2f driving, %.1f m in 4 s\n", fx, fz,
		ground.rest, ground.lowest, ground.highest, ground.distance);
	std::fprintf(stderr, "  as_tank on the deck at %.2f: rest %.2f, %.2f..%.2f driving, %.1f m in 4 s\n", deckY, deck.rest,
		deck.lowest, deck.highest, deck.distance);
	CHECK(ground.entered && deck.entered);
	// It floats as high over the deck as over the ground, its hull clear of it...
	CHECK(std::fabs(deck.rest - ground.rest) < 0.1f);
	CHECK(deck.lowest > ground.rest - 0.3f);
	// ...and drives off as fast.
	CHECK(ground.distance > 15);
	CHECK(deck.distance > 0.8f * ground.distance);
}
