// Soldier movement: standing on the ground, walking, running up to speed.
#include "Game/SoldierControl.h"
#include "Physics/SoldierPhysics.h"
#include "TestMain.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <vector>

namespace physics = dice::hfe::physics;
namespace game = dice::hfe::game;

namespace {

physics::Ground slope(float rise)
{
	physics::Ground ground;
	ground.height = [rise](float x, float) { return x * rise; };
	ground.heightAndNormal = [rise](float x, float, physics::Vec3& normal) {
		const float length = std::sqrt(rise * rise + 1);
		normal = {-rise / length, 1 / length, 0};
		return x * rise;
	};
	return ground;
}

} // namespace

TEST(SoldierPhysics_StandsOnTheGround)
{
	physics::SoldierBody body;
	body.position = {0, 5, 0};
	for (int i = 0; i < 90; ++i) {
		body.step(1 / 30.0f, slope(0));
	}
	// The feet (1 m below the origin) on the ground.
	CHECK(body.onGround());
	CHECK(std::fabs(body.position.y - 1) < 0.1f);
}

TEST(SoldierPhysics_RunsAtThePoseSpeed)
{
	physics::SoldierBody body;
	body.position = {0, 1, 0};
	game::SoldierControl control;
	game::SoldierInput forward;
	forward.throttle = 1;
	for (int i = 0; i < 60; ++i) {
		control.update(forward, body);
		body.step(1 / 30.0f, slope(0));
	}
	const float speed = std::sqrt(body.velocity.x * body.velocity.x + body.velocity.z * body.velocity.z);
	std::printf("  running at %.2f m/s, at z %.2f\n", speed, body.position.z);
	CHECK(speed > 3.5f && speed < 4.1f);
	CHECK(std::fabs(body.velocity.x) < 0.01f && body.velocity.z > 0);

	// Sprinting is faster; letting go stops.
	forward.sprint = true;
	for (int i = 0; i < 60; ++i) {
		control.update(forward, body);
		body.step(1 / 30.0f, slope(0));
	}
	const float sprint = std::sqrt(body.velocity.x * body.velocity.x + body.velocity.z * body.velocity.z);
	CHECK(sprint > 5.5f);
	game::SoldierInput idle;
	for (int i = 0; i < 60; ++i) {
		control.update(idle, body);
		body.step(1 / 30.0f, slope(0));
	}
	CHECK(std::fabs(body.velocity.z) < 0.2f);
}

// The gate (0x004ce000) for either input, PISprint or PIAltSprint.
static void checkSprintRequiresForwardInput(bool game::SoldierInput::*key)
{
	physics::SoldierBody body;
	game::SoldierControl control;
	control.stamina().configure(12, 17, 0.1f);
	game::SoldierInput input;
	input.*key = true;

	const auto checkNoSprint = [&](float throttle, float strafe) {
		input.throttle = throttle;
		input.strafe = strafe;
		for (int tick = 0; tick < 30; ++tick) {
			control.update(input, body);
		}
		CHECK(!control.stamina().sprinting());
		CHECK(control.stamina().stamina() == 1);
	};
	checkNoSprint(0, 0);
	checkNoSprint(-1, 0);
	checkNoSprint(0, 1);

	input.throttle = 1;
	input.strafe = 0;
	control.update(input, body);
	CHECK(control.stamina().sprinting());
	control.update(input, body);
	const float sprintingStamina = control.stamina().stamina();
	CHECK(sprintingStamina < 1);

	input.throttle = 0;
	control.update(input, body);
	CHECK(!control.stamina().sprinting());
	const float stoppedStamina = control.stamina().stamina();
	CHECK(stoppedStamina < sprintingStamina); // retail drains once before clearing the flag
	control.update(input, body);
	CHECK(control.stamina().stamina() > stoppedStamina);

	input.throttle = 1;
	control.update(input, body);
	CHECK(control.stamina().sprinting());
	input.*key = false;
	control.update(input, body);
	CHECK(!control.stamina().sprinting());
}

TEST(SoldierControl_SprintRequiresForwardInput)
{
	checkSprintRequiresForwardInput(&game::SoldierInput::sprint);
	checkSprintRequiresForwardInput(&game::SoldierInput::altSprint);
}

// The alternate sprint for one tick (a delay of 10000 on forward's key):
// the sprint ends with the next, the forward key still held.
TEST(SoldierControl_AltSprintPulseDoesNotLast)
{
	physics::SoldierBody body;
	game::SoldierControl control;
	control.stamina().configure(12, 17, 0.1f);
	game::SoldierInput input;
	input.throttle = 1;
	input.altSprint = true;
	control.update(input, body);
	CHECK(control.stamina().sprinting());
	input.altSprint = false;
	control.update(input, body);
	CHECK(!control.stamina().sprinting() && control.stamina().stamina() > 0.99f);
	for (int tick = 0; tick < 5; ++tick) {
		control.update(input, body);
	}
	CHECK(!control.stamina().sprinting() && control.stamina().stamina() == 1);
}

TEST(SoldierPhysics_ADSAndSprintAreMutuallyExclusiveAcrossTransitions)
{
	physics::SoldierBody body;
	body.position = {0, 1, 0};
	game::SoldierControl control;
	control.stamina().configure(10, 10, 0.1f);
	game::SoldierInput input;
	input.throttle = 1;
	input.sprint = true;
	control.setZoomed(true); // starting sprint while ADS is already active
	for (int i = 0; i < 30; ++i) {
		control.update(input, body);
		body.step(1 / 30.0f, slope(0));
	}
	CHECK(!control.stamina().sprinting());
	CHECK(game::soldierSpeedIndex(game::SoldierPose::Stand, control.stamina().sprinting(), true) == 2);

	control.setZoomed(false);
	control.update(input, body); // held sprint is accepted after zoom ends
	CHECK(control.stamina().sprinting());
	body.step(1 / 30.0f, slope(0));
	control.setZoomed(true); // entering ADS while already sprinting stops it that tick
	control.update(input, body);
	CHECK(!control.stamina().sprinting());
	CHECK(game::soldierSpeedIndex(game::SoldierPose::Stand, control.stamina().sprinting(), true) == 2);

	control.setZoomed(false);
	control.update(input, body); // shift was held through ADS, and can sprint again
	CHECK(control.stamina().sprinting());
}

TEST(SoldierPhysics_CrouchedZoomedSpeedScalesWithLook)
{
	using game::SoldierPose;
	CHECK(std::fabs(game::soldierTargetSpeed(SoldierPose::Crouch, false, true, 0.4f) - 0.8f) < 1e-5f);
	CHECK(std::fabs(game::soldierTargetSpeed(SoldierPose::Crouch, false, false, 0.4f) - 2.0f) < 1e-5f);
	CHECK(std::fabs(game::soldierTargetSpeed(SoldierPose::Stand, false, true, 0.4f) - 1.5f) < 1e-5f);
}

TEST(SoldierPhysics_AnimationMovementUsesTheViewHeading)
{
	constexpr float yaw = 35.0f;
	const float radians = yaw * 3.14159265f / 180.0f;
	const physics::Vec3 velocity {6.3f * std::sin(radians), 0, 6.3f * std::cos(radians)};
	const game::SoldierAnimationDirection direction = game::soldierAnimationDirection(velocity, yaw);
	CHECK(std::fabs(direction.forward - 1.0f) < 1e-4f);
	CHECK(std::fabs(direction.side) < 1e-4f);
	// With the body's yaw before its head twist catches up, the same sprint
	// fails the shipped forward-animation threshold (5.5 m/s).
	const game::SoldierAnimationDirection bodyFrame = game::soldierAnimationDirection(velocity, 0);
	CHECK(6.3f * bodyFrame.forward < 5.5f);
}

// The speed the 3p animation system sees (0x005ef250): crouched x 1.7
// (anim-soldier-1p-speed-crouch), lying x 3 (anim-soldier-1p-speed-prone),
// held within 0 and 0x00586df0(3) (3.9 m/s; crouched times the look's
// scale, 0x00586420); standing and swimming as measured.
TEST(SoldierPhysics_AnimationSpeedCrouchedAndProne)
{
	const auto near = [](float a, float b) { return std::fabs(a - b) < 1e-4f; };
	using game::SoldierPose;
	CHECK(near(game::soldierAnimationSpeed(1.0f, SoldierPose::Stand), 1.0f));
	CHECK(near(game::soldierAnimationSpeed(6.3f, SoldierPose::Stand), 6.3f));
	CHECK(near(game::soldierAnimationSpeed(2.1f, SoldierPose::Swim), 2.1f));
	CHECK(near(game::soldierAnimationSpeed(1.0f, SoldierPose::Crouch), 1.7f));
	CHECK(near(game::soldierAnimationSpeed(2.0f, SoldierPose::Crouch), 3.4f));
	CHECK(near(game::soldierAnimationSpeed(3.0f, SoldierPose::Crouch), 3.9f)); // 5.1 held at 3.9
	CHECK(near(game::soldierAnimationSpeed(0.8f, SoldierPose::Prone), 2.4f));
	CHECK(near(game::soldierAnimationSpeed(2.0f, SoldierPose::Prone), 3.9f)); // 6 held at 3.9
	// Zoomed in crouched, the limit is 3.9 x the look's scale; lying not.
	CHECK(near(game::soldierAnimationSpeed(2.0f, SoldierPose::Crouch, 0.5f), 1.95f));
	CHECK(near(game::soldierAnimationSpeed(2.0f, SoldierPose::Prone, 0.5f), 3.9f));
	CHECK(near(game::soldierAnimationSpeed(0.0f, SoldierPose::Crouch), 0.0f));
}

// The movement sound (0x007fda00): a step each time the walk cycle's time
// crosses half its length or wraps (the half, time < length x 0.5, changes),
// so twice a cycle, while the soldier moves at 0.1 m/s or more; no timer.
TEST(SoldierPhysics_FootstepsAtTheWalkCyclesHalves)
{
	game::SoldierFootsteps steps;
	constexpr float length = 1.2f;
	constexpr float tick = 1 / 30.0f;
	std::vector<int> at;
	float time = 0;
	for (int i = 0; i < 108; ++i) { // three cycles
		if (steps.step(length, time, 1.5f)) {
			at.push_back(i);
		}
		time = std::fmod(time + tick, length);
	}
	// Time starts in the first half (as kept: false -> true at tick 0),
	// then 0.6 s (tick 18) the second half, 1.2 s (tick 36) the first ...
	const std::vector<int> expected {0, 18, 36, 54, 72, 90};
	for (size_t i = 0; i < at.size(); ++i) std::fprintf(stderr, " %d", at[i]);
	std::fprintf(stderr, "\n");
	CHECK(at.size() == expected.size());
	for (size_t i = 0; i < std::min(at.size(), expected.size()); ++i) {
		CHECK(std::abs(at[i] - expected[i]) <= 1);
	}
	// Under 0.1 m/s none, but the half is still kept: moving again in the
	// same half plays nothing until it changes.
	game::SoldierFootsteps slow;
	CHECK(!slow.step(length, 0.1f, 0.09f));
	CHECK(slow.half);
	CHECK(!slow.step(length, 0.2f, 1.0f)); // the same half
	CHECK(slow.step(length, 0.7f, 1.0f));  // the second half
	CHECK(!slow.step(length, 0.1f, 0.0999f)); // a change, but too slow
	CHECK(!slow.step(length, 0.15f, 2.0f));   // and kept
	CHECK(slow.step(length, 0.65f, 0.1f));    // 0.1 m/s is enough
}

// The cycle without an animation's (0x005ef7f0): -1 from the animation is
// none; on a ladder a 0.9 s cycle on the game clock, else 0 and 0, which
// never changes the half: no steps.
TEST(SoldierPhysics_FootstepCycleFallbacks)
{
	float length = 1.1f, time = 0.3f;
	game::soldierStepCycle(length, time, true, 5.0);
	CHECK(length == 1.1f && time == 0.3f); // an animation's cycle stays
	length = time = -1;
	game::soldierStepCycle(length, time, true, 2.0);
	CHECK(std::fabs(length - 0.9f) < 1e-6f && std::fabs(time - 0.2f) < 1e-4f);
	// Climbing: a step at each 0.45 s of the clock.
	game::SoldierFootsteps ladder;
	int ladderSteps = 0;
	for (int i = 0; i < 90; ++i) {
		float l = -1, t = -1;
		game::soldierStepCycle(l, t, true, i / 30.0);
		ladderSteps += ladder.step(l, t, 1.0f) ? 1 : 0;
	}
	std::fprintf(stderr, "  ladder: %d steps in 3 s\n", ladderSteps);
	CHECK(ladderSteps >= 6 && ladderSteps <= 7);
	// No cycle off a ladder: none, however fast.
	game::SoldierFootsteps none;
	int noneSteps = 0;
	for (int i = 0; i < 90; ++i) {
		float l = -1, t = -1;
		game::soldierStepCycle(l, t, false, i / 30.0);
		CHECK(l == 0 && t == 0);
		noneSteps += none.step(l, t, 5.0f) ? 1 : 0;
	}
	CHECK(noneSteps == 0);
}

TEST(SoldierPhysics_WalksUpAHill)
{
	physics::SoldierBody body;
	body.position = {0, 1, 0};
	body.yawDegrees = 90; // facing +x, up the slope
	game::SoldierControl control;
	game::SoldierInput forward;
	forward.throttle = 1;
	for (int i = 0; i < 90; ++i) {
		control.update(forward, body);
		body.step(1 / 30.0f, slope(0.3f));
	}
	// Climbed, and still standing on the surface.
	CHECK(body.position.x > 5);
	CHECK(std::fabs(body.position.y - (body.position.x * 0.3f + 1)) < 0.3f);
}

// A step a couple of centimetres down (a Titan deck's seam) leaves a
// walking soldier a tick in the air. The Soldier asks for no velocity
// there (0x00588420's air path skips slot 0x84) and the movement
// (0x006c2230) returns without clearing the one asked last, so on landing
// it is taken again: the soldier walks on at its speed. Braking to the
// air's "none" instead cost a whole step's speed at every seam (the deck
// walk on Suez_Canal's EU Titan fell to 1.8 m/s for two ticks each time).
TEST(SoldierPhysics_KeepsItsSpeedDownASeam)
{
	physics::Ground seams;
	const auto height = [](float, float z) { return -0.02f * std::floor(z / 1.5f); };
	seams.height = height;
	seams.heightAndNormal = [height](float x, float z, physics::Vec3& normal) {
		normal = {0, 1, 0};
		return height(x, z);
	};
	physics::SoldierBody body;
	body.position = {0, 1, 0};
	game::SoldierControl control;
	game::SoldierInput forward;
	forward.throttle = 1;
	for (int i = 0; i < 60; ++i) {
		control.update(forward, body);
		body.step(1 / 30.0f, seams);
	}
	float slowest = 1e9f, sum = 0;
	int airborne = 0;
	for (int i = 0; i < 90; ++i) {
		const physics::Vec3 before = body.position;
		control.update(forward, body);
		body.step(1 / 30.0f, seams);
		airborne += body.onGround() ? 0 : 1;
		const float speed = std::fabs(body.position.z - before.z) * 30;
		slowest = std::min(slowest, speed);
		sum += speed;
	}
	std::printf("  over the seams: %d ticks in the air, %.2f m/s on average, %.2f at the slowest\n", airborne,
		sum / 90, slowest);
	CHECK(airborne > 0);
	CHECK(slowest > 3.7f && sum / 90 > 3.8f);
}

// The grip (0x006c2230, +0xe0 bit 0x40): holding, the movement corrects up
// to normal.y^5 x friction x 2.3568 m/s a tick; without it, or past that,
// at most x 1.5712, and a correction within that takes hold again.
TEST(SoldierPhysics_GripCorrectsUpToTheLargerLimit)
{
	physics::SoldierBody body;
	body.position = {0, 1, 0};
	const auto stepWanting = [&body](float speed) {
		body.setDesiredVelocity({0, 0, speed});
		body.step(1 / 30.0f, slope(0));
	};
	// The node moves with the previous response (0x004afbee): what a tick
	// asks for shows in the velocity after the next step, which asks the same.
	const auto settle = [&stepWanting](float speed) {
		stepWanting(speed);
		stepWanting(speed);
	};
	// From standing, the first ticks take 1.5712 m/s each (no hold yet).
	settle(3.9f);
	CHECK(std::fabs(body.velocity.z - 1.5712f * 0.99f) < 0.01f);
	for (int i = 0; i < 30; ++i) {
		stepWanting(3.9f);
	}
	CHECK(std::fabs(body.velocity.z - 3.9f * 0.99f) < 0.02f);
	// Holding, a change of 2 m/s goes in one tick.
	settle(1.9f);
	std::printf("  2 m/s slower in a tick: %.3f m/s\n", body.velocity.z);
	CHECK(std::fabs(body.velocity.z - 1.9f * 0.99f) < 0.02f);
	// A change of 3 m/s is past the hold: 1.5712 of it, and the hold is lost.
	for (int i = 0; i < 30; ++i) {
		stepWanting(3.9f);
	}
	const float was = body.velocity.z;
	settle(0.9f);
	CHECK(std::fabs(body.velocity.z - (was - 1.5712f) * 0.99f) < 0.01f);
	// Without the hold a 2 m/s change takes 1.5712 of it: the first ask loses
	// the hold (3 m/s over the limit), the second, made where the first's
	// correction leaves the soldier, is cut to 1.5712 as the hold is gone.
	for (int i = 0; i < 40; ++i) {
		stepWanting(3.9f);
	}
	const float steady = body.velocity.z;
	stepWanting(0.9f);
	const float next = (steady - 1.5712f) * 0.99f;
	stepWanting(next - 2.0f);
	stepWanting(next - 2.0f);
	CHECK(std::fabs(body.velocity.z - (next - 1.5712f) * 0.99f) < 0.01f);
}

namespace {

// A wall across +z at z = 3 (two triangles facing -z, 4 m wide and 3 m high)
// and a 1 m box to stand on at x = 10.
dice::hfe::physics::CollisionMeshFile testMesh()
{
	dice::hfe::physics::CollisionLod lod;
	const auto add = [&lod](std::array<float, 3> a, std::array<float, 3> b, std::array<float, 3> c) {
		const uint16_t i = static_cast<uint16_t>(lod.vertices.size());
		lod.vertices.push_back(a);
		lod.vertices.push_back(b);
		lod.vertices.push_back(c);
		lod.faces.push_back({{i, static_cast<uint16_t>(i + 1), static_cast<uint16_t>(i + 2)}, 0});
	};
	// Wall (normal -z: wound clockwise seen from the front, so that the
	// face normal (c - b) x (b - a) points to -z).
	add({-2, 0, 3}, {2, 3, 3}, {-2, 3, 3});
	add({-2, 0, 3}, {2, 0, 3}, {2, 3, 3});
	// Box top at y = 1 (normal +y).
	add({9, 1, -1}, {11, 1, 1}, {9, 1, 1});
	add({9, 1, -1}, {11, 1, -1}, {11, 1, 1});
	dice::hfe::physics::CollisionSubGeometry part;
	part.lods = {lod, lod, lod};
	dice::hfe::physics::CollisionGeometry geometry;
	geometry.subGeometries = {part};
	dice::hfe::physics::CollisionMeshFile mesh;
	mesh.geometries = {geometry};
	return mesh;
}

} // namespace

TEST(SoldierPhysics_StopsAtWalls)
{
	physics::CollisionWorld world;
	world.addMesh(testMesh(), physics::CollisionUser::Soldier, {}, {});
	CHECK(world.triangles() == 4);
	physics::SoldierBody body;
	body.position = {0, 1, 0};
	body.world = &world;
	game::SoldierControl control;
	game::SoldierInput forward;
	forward.throttle = 1;
	for (int i = 0; i < 90; ++i) {
		control.update(forward, body);
		body.step(1 / 30.0f, slope(0));
	}
	// Stopped with its 0.25 m radius against the wall at z = 3.
	CHECK(body.position.z < 3 - 0.2f && body.position.z > 2.4f);
	CHECK(std::fabs(body.position.y - 1) < 0.1f);
}

TEST(SoldierPhysics_StandsOnObjects)
{
	physics::CollisionWorld world;
	world.addMesh(testMesh(), physics::CollisionUser::Soldier, {}, {});
	physics::SoldierBody body;
	body.position = {10, 3, 0}; // above the box
	body.world = &world;
	for (int i = 0; i < 60; ++i) {
		body.step(1 / 30.0f, slope(0));
	}
	// On the box top (y = 1), feet there: origin at 2.
	CHECK(body.onGround());
	CHECK(std::fabs(body.position.y - 2) < 0.15f);
}

// Each LOD serves the user its collision type names (0x006e4880): a mesh
// with only a projectile LOD (a bush's) gives soldiers and vehicles nothing.
TEST(CollisionWorld_LodsByCollisionType)
{
	physics::CollisionMeshFile mesh = testMesh();
	mesh.version = 10;
	physics::CollisionSubGeometry& part = mesh.geometries[0].subGeometries[0];
	part.lods.resize(1);
	part.lods[0].collisionType = 0;
	physics::CollisionWorld soldiers, projectiles;
	soldiers.addMesh(mesh, physics::CollisionUser::Soldier, {}, {});
	projectiles.addMesh(mesh, physics::CollisionUser::Projectile, {}, {});
	CHECK(soldiers.triangles() == 0);
	CHECK(projectiles.triangles() == 4);
	// Types in any order: the soldiers' is the one marked 2.
	part.lods = {part.lods[0], part.lods[0]};
	part.lods[0].collisionType = 2;
	part.lods[1].collisionType = 0;
	part.lods[1].faces.resize(1);
	physics::CollisionWorld again;
	again.addMesh(mesh, physics::CollisionUser::Soldier, {}, {});
	CHECK(again.triangles() == 4);
	// Version 8 files have no types: by order.
	mesh.version = 8;
	physics::CollisionWorld byOrder;
	byOrder.addMesh(mesh, physics::CollisionUser::Vehicle, {}, {});
	CHECK(byOrder.triangles() == 1);
}

// Faces point out of the object (0x006e8080): a sphere on the box top is
// pushed up, and only a face's front pushes (0x006c3890 drops contacts whose
// sphere centre lies behind the face).
TEST(SoldierPhysics_OnlyFrontFacesPush)
{
	physics::CollisionWorld world;
	world.addMesh(testMesh(), physics::CollisionUser::Soldier, {}, {});
	std::vector<physics::SphereContact> contacts;
	world.querySphere({10.5f, 1.2f, -0.3f}, 0.25f, contacts);
	CHECK(contacts.size() == 1 && contacts[0].normal.y > 0.99f && std::fabs(contacts[0].depth + 0.05f) < 1e-4f);
	// Just behind the wall, the face (seen from behind) still reports a deep
	// contact; edges only touch from the front.
	contacts.clear();
	world.querySphere({-1, 2.2f, 3.1f}, 0.25f, contacts);
	CHECK(contacts.size() == 1 && contacts[0].normal.z < -0.99f && contacts[0].depth < -0.25f);
	contacts.clear();
	world.querySphere({2.1f, 1.5f, 3.1f}, 0.25f, contacts);
	CHECK(contacts.empty());

	// A soldier that starts behind the wall (in it, seen from the object's
	// side) walks on through it instead of being thrown back through the
	// face and held there.
	physics::SoldierBody body;
	body.position = {0, 1, 3.05f};
	body.world = &world;
	game::SoldierControl control;
	game::SoldierInput forward;
	forward.throttle = 1;
	for (int i = 0; i < 60; ++i) {
		control.update(forward, body);
		body.step(1 / 30.0f, slope(0));
	}
	CHECK(body.position.z > 8);
	CHECK(std::fabs(body.position.y - 1) < 0.1f);

	// A face overhead, facing down (a slab's underside at 1.14 m, the 4th
	// sphere's centre just above it): walking under and past it is free.
	physics::CollisionLod lod;
	lod.vertices = {{-3, 1.14f, 5}, {3, 1.14f, 5}, {3, 1.14f, 9}, {-3, 1.14f, 9}};
	lod.faces = {{{0, 2, 1}, 0}, {{0, 3, 2}, 0}};
	physics::CollisionSubGeometry part;
	part.lods = {lod, lod, lod};
	physics::CollisionGeometry geometry;
	geometry.subGeometries = {part};
	physics::CollisionMeshFile slab;
	slab.geometries = {geometry};
	physics::CollisionWorld under;
	under.addMesh(slab, physics::CollisionUser::Soldier, {}, {});
	contacts.clear();
	under.querySphere({-1.5f, 1.0f, 8}, 0.25f, contacts);
	CHECK(contacts.size() == 1 && contacts[0].normal.y < -0.99f);
	physics::SoldierBody walker;
	walker.position = {0, 1, 0};
	walker.world = &under;
	game::SoldierControl walking;
	for (int i = 0; i < 90; ++i) {
		walking.update(forward, walker);
		walker.step(1 / 30.0f, slope(0));
	}
	CHECK(walker.position.z > 10);
	CHECK(std::fabs(walker.position.y - 1) < 0.1f);
}

// A vehicle's collision vertex against static objects (0x006bb050 ->
// slot 22): its segment from the last pose crosses the box top from above:
// a contact at the crossing, normal up, as deep as the end lies below;
// from below (behind the face) nothing.
TEST(CollisionWorld_VertexSegmentContact)
{
	physics::CollisionWorld world;
	world.addMesh(testMesh(), physics::CollisionUser::Vehicle, {}, {});
	physics::SphereContact contact;
	CHECK(world.segmentContact({10, 1.2f, 0}, {10, 0.9f, 0}, contact));
	CHECK(std::fabs(contact.point.y - 1) < 1e-4f && contact.normal.y > 0.99f && std::fabs(contact.depth + 0.1f) < 1e-4f);
	CHECK(!world.segmentContact({10, 0.9f, 0}, {10, 1.2f, 0}, contact));
	CHECK(!world.segmentContact({10, 1.3f, 0}, {10, 1.1f, 0}, contact));
}

// A vehicle's hull edge against static objects (0x006bb050's edge pass):
// through the wall from the front only: the crossing, the wall's normal;
// through a slab (its front and its back): the middle, and with the two
// normals cancelling, from there towards the vehicle's origin.
TEST(CollisionWorld_EdgeContact)
{
	physics::CollisionWorld world;
	world.addMesh(testMesh(), physics::CollisionUser::Vehicle, {}, {});
	physics::Vec3 point, normal;
	CHECK(world.edgeContact({0, 1, 2}, {0, 1, 4}, {0, 1, 0}, 0.1f, point, normal));
	CHECK(std::fabs(point.z - 3) < 1e-4f && normal.z < -0.99f);
	CHECK(!world.edgeContact({0, 1, 4}, {0, 1, 2}, {0, 1, 0}, 0.1f, point, normal)); // from behind
	CHECK(!world.edgeContact({5, 1, 2}, {5, 1, 4}, {0, 1, 0}, 0.1f, point, normal));  // beside it
	// A slab: the wall and a back face at z = 3.5 facing +z.
	physics::CollisionMeshFile slab = testMesh();
	physics::CollisionLod& lod = slab.geometries[0].subGeometries[0].lods[1];
	const uint16_t i = static_cast<uint16_t>(lod.vertices.size());
	for (const std::array<float, 3>& v : {std::array<float, 3> {-2, 0, 3.5f}, {-2, 3, 3.5f}, {2, 3, 3.5f}, {2, 0, 3.5f}}) {
		lod.vertices.push_back(v);
	}
	lod.faces.push_back({{i, static_cast<uint16_t>(i + 1), static_cast<uint16_t>(i + 2)}, 0});
	lod.faces.push_back({{i, static_cast<uint16_t>(i + 2), static_cast<uint16_t>(i + 3)}, 0});
	physics::CollisionWorld both;
	both.addMesh(slab, physics::CollisionUser::Vehicle, {}, {});
	physics::SphereContact back;
	CHECK(both.segmentContact({0, 1, 4.5f}, {0, 1, 2}, back) && back.normal.z > 0.99f);
	CHECK(both.edgeContact({0, 1, 2}, {0, 1, 4.5f}, {0, 1, 0}, 0.1f, point, normal));
	CHECK(std::fabs(point.z - 3.25f) < 1e-4f && normal.z < -0.99f && std::fabs(normal.y) < 1e-6f);
}

// A round against a bone's capsule (0x006bde70): the segment's crossings
// of the capsule (cylinder and end spheres), strictly inside the segment:
// in and out through it, only out from inside, none past it.
TEST(CollisionWorld_SegmentCapsuleCrossings)
{
	float roots[2];
	// The capsule along y from 0 to 1, radius 0.1; a round along x at y 0.5.
	CHECK(physics::segmentCapsuleCrossings({-1, 0.5f, 0}, {1, 0.5f, 0}, {0, 0, 0}, {0, 1, 0}, 0.1f, roots) == 2);
	CHECK(std::fabs(roots[0] - 0.45f) < 1e-4f && std::fabs(roots[1] - 0.55f) < 1e-4f);
	// Over the top: the end sphere.
	CHECK(physics::segmentCapsuleCrossings({-1, 1.05f, 0}, {1, 1.05f, 0}, {0, 0, 0}, {0, 1, 0}, 0.1f, roots) == 2);
	CHECK(std::fabs(roots[0] - (1 - std::sqrt(0.1f * 0.1f - 0.05f * 0.05f)) / 2) < 1e-4f);
	CHECK(physics::segmentCapsuleCrossings({0, 0.5f, 0}, {1, 0.5f, 0}, {0, 0, 0}, {0, 1, 0}, 0.1f, roots) == 1);
	CHECK(std::fabs(roots[0] - 0.1f) < 1e-4f);
	CHECK(physics::segmentCapsuleCrossings({-1, 1.2f, 0}, {1, 1.2f, 0}, {0, 0, 0}, {0, 1, 0}, 0.1f, roots) == 0);
	CHECK(physics::segmentCapsuleCrossings({-1, 0.5f, 0}, {-0.2f, 0.5f, 0}, {0, 0, 0}, {0, 1, 0}, 0.1f, roots) == 0);
}

// The look (0x0058a6d0): standing, a turn twists the head and the body
// stays until the twist reaches 40 degrees (*0x00a68eb0); then the body
// catches the twist up at 4 degrees a tick (*0x00a68ee0). Moving (the
// throttle; strafing doesn't count), any twist is caught up.
TEST(SoldierControl_HeadTwistsBeforeTheBodyTurns)
{
	game::SoldierControl control;
	physics::SoldierBody body;
	game::SoldierInput look;
	look.turn = 10;
	for (int i = 0; i < 3; ++i) {
		control.update(look, body);
	}
	CHECK(body.yawDegrees == 0 && control.twist() == 30); // the head alone
	game::SoldierInput still;
	control.update(still, body);
	CHECK(body.yawDegrees == 0 && control.twist() == 30); // within the limit it stays twisted
	look.turn = 15; // 45: past the limit
	control.update(look, body);
	// The turn and 4; the camera holds the twist at 40 (0x005890a0).
	CHECK(std::fabs(body.yawDegrees - 19) < 1e-4f && std::fabs(control.twist() - 40) < 1e-4f);
	for (int i = 0; i < 20; ++i) {
		control.update(still, body);
	}
	// At the limit the next tick catches up the held 40, not the 41.
	CHECK(std::fabs(control.twist()) < 1e-4f && std::fabs(body.yawDegrees - 59) < 1e-4f);
	// Turning on past the limit: the look moves the turn and 4 a tick, the twist stays at 40.
	control.reset();
	body.yawDegrees = 0;
	look.turn = 10;
	for (int i = 0; i < 5; ++i) {
		control.update(look, body); // 36 after the first catch-up, then held at 40
	}
	CHECK(std::fabs(control.twist() - 40) < 1e-4f);
	float before = body.yawDegrees + control.twist();
	for (int i = 0; i < 10; ++i) {
		control.update(look, body);
		const float after = body.yawDegrees + control.twist();
		CHECK(std::fabs(after - before - 14) < 1e-4f && std::fabs(control.twist() - 40) < 1e-4f);
		before = after;
	}
	control.reset();
	body.yawDegrees = 60;
	// Twisted, then walking forward: caught up at 4 a tick.
	look.turn = 20;
	control.update(look, body);
	CHECK(std::fabs(body.yawDegrees - 60) < 1e-4f && std::fabs(control.twist() - 20) < 1e-4f);
	game::SoldierInput walk;
	walk.throttle = 1;
	control.update(walk, body);
	CHECK(std::fabs(body.yawDegrees - 64) < 1e-4f && std::fabs(control.twist() - 16) < 1e-4f);
	game::SoldierInput strafe;
	strafe.strafe = 1;
	control.reset();
	look.turn = 20;
	control.update(look, body);
	control.update(strafe, body);
	CHECK(std::fabs(control.twist() - 20) < 1e-4f); // strafing: still twisted
}

// The spawn scatter's stance test (0x00585d00 -> 0x006c3340 with the stack
// of 0x006c1b30): on the box (top at 1 m) a soldier fits standing; sunk in
// it, not even prone; under a slab 1.2 m over the floor only prone.
TEST(SoldierPhysics_StanceFitsTheSpot)
{
	physics::CollisionWorld world;
	world.addMesh(testMesh(), physics::CollisionUser::Soldier, {}, {});
	CHECK(physics::soldierFits(world, {10, 2.01f, 0}, 0));  // feet on the box top
	CHECK(!physics::soldierFits(world, {10, 1.5f, 0}, 0));  // in it
	CHECK(!physics::soldierFits(world, {10, 1.5f, 0}, 2));
	CHECK(physics::soldierFits(world, {0, 1, 0}, 0));       // clear of the wall (z = 3)
	CHECK(!physics::soldierFits(world, {0, 1, 2.9f}, 0));   // against it
	// A slab facing down at 1.2 m over a 4 x 4 m floor at x 20.
	physics::CollisionLod lod;
	lod.vertices = {{18, 1.2f, -2}, {22, 1.2f, -2}, {22, 1.2f, 2}, {18, 1.2f, 2}};
	lod.faces = {{{0, 1, 2}, 0}, {{0, 2, 3}, 0}};
	physics::CollisionSubGeometry part;
	part.lods = {lod, lod, lod};
	physics::CollisionGeometry geometry;
	geometry.subGeometries = {part};
	physics::CollisionMeshFile slab;
	slab.geometries = {geometry};
	physics::CollisionWorld low;
	low.addMesh(slab, physics::CollisionUser::Soldier, {}, {});
	CHECK(!physics::soldierFits(low, {20, 1, 0}, 0)); // standing: the upper spheres reach it
	CHECK(!physics::soldierFits(low, {20, 1, 0}, 1)); // crouching too (1.4 m)
	CHECK(physics::soldierFits(low, {20, 1, 0}, 2));  // lying fits
	// The same mesh in a vehicle's frame: turned and moved.
	const physics::Mat3 turned = physics::Mat3::fromYawPitchRoll({90, 0, 0});
	CHECK(!physics::soldierFits(low, {50 + turned.transform({20, 0, 0}).x, 1, turned.transform({20, 0, 0}).z}, 0, turned,
		{50, 0, 0}));
}

namespace {

// A wall in the x-y plane at z = 3 facing -z, from `low` to 3 m up.
dice::hfe::physics::CollisionMeshFile wallFrom(float low)
{
	dice::hfe::physics::CollisionLod lod;
	lod.vertices = {{-2, low, 3}, {2, 3, 3}, {-2, 3, 3}, {2, low, 3}};
	lod.faces = {{{0, 1, 2}, 0}, {{0, 3, 1}, 0}};
	dice::hfe::physics::CollisionSubGeometry part;
	part.lods = {lod, lod, lod};
	dice::hfe::physics::CollisionGeometry geometry;
	geometry.subGeometries = {part};
	dice::hfe::physics::CollisionMeshFile mesh;
	mesh.geometries = {geometry};
	return mesh;
}

} // namespace

// The swept sphere (0x006e2350 with a motion, 0x006be1a0): a sphere moving
// through a face from the front meets it where its centre crosses the face
// pushed out by the radius; one standing behind the face (where a fast
// one lands) is not pushed back through it.
TEST(CollisionWorld_SweptSphere)
{
	physics::CollisionWorld world;
	world.addMesh(wallFrom(0), physics::CollisionUser::Soldier, {}, {});
	std::vector<physics::SphereContact> contacts;
	world.sweepSphere({0, 1, 2.2f}, {0, 1, 3.1f}, 0.25f, contacts);
	CHECK(contacts.size() == 1);
	CHECK(!contacts.empty() && contacts[0].normal.z < -0.99f);
	// The end lies 0.35 behind the plane pushed out by the radius (z 2.75).
	CHECK(!contacts.empty() && std::fabs(contacts[0].depth + 0.35f) < 1e-4f);
	contacts.clear();
	world.querySphere({0, 1, 3.1f}, 0.25f, contacts);
	CHECK(contacts.size() == 1 && contacts[0].depth < 0 && contacts[0].point.z == 3); // from behind: the face's normal
	contacts.clear();
	world.sweepSphere({0, 1, 3.2f}, {0, 1, 2.2f}, 0.25f, contacts); // from behind: nothing
	CHECK(contacts.empty());
}

// Over 0.9 of a radius a tick (6.75 m/s) the soldier's spheres sweep from
// the last tick's place (0x006c3890): a soldier thrown at a wall at 40 m/s
// stops at it instead of passing through between two ticks.
TEST(SoldierPhysics_FastSoldiersDoNotPassWalls)
{
	physics::CollisionWorld world;
	world.addMesh(wallFrom(0), physics::CollisionUser::Soldier, {}, {});
	physics::SoldierBody body;
	body.position = {0, 1, 0.3f};
	body.world = &world;
	body.step(1 / 30.0f, slope(0));
	body.velocity = {0, 0, 40};
	for (int i = 0; i < 30; ++i) {
		body.step(1 / 30.0f, slope(0));
	}
	std::fprintf(stderr, "  the soldier ends at z %.2f (the wall at 3)\n", body.position.z);
	CHECK(body.position.z < 3);
}

// Prone the stack is one sphere at the feet (0x006c1b30): a soldier lying
// down crawls under an overhang 0.6 m up that stops it standing.
TEST(SoldierPhysics_ProneCrawlsUnderAnOverhang)
{
	physics::CollisionWorld world;
	world.addMesh(wallFrom(0.6f), physics::CollisionUser::Soldier, {}, {});
	float ends[2] = {};
	for (int prone = 0; prone < 2; ++prone) {
		physics::SoldierBody body;
		body.position = {0, 1, 1.5f};
		body.world = &world;
		game::SoldierControl control;
		game::SoldierInput forward;
		forward.throttle = 1;
		forward.pose = prone ? game::SoldierPose::Prone : game::SoldierPose::Stand;
		body.stance = static_cast<int>(forward.pose);
		for (int i = 0; i < 120; ++i) {
			control.update(forward, body);
			body.step(1 / 30.0f, slope(0));
		}
		ends[prone] = body.position.z;
	}
	std::fprintf(stderr, "  standing ends at z %.2f, prone at %.2f\n", ends[0], ends[1]);
	CHECK(ends[0] < 3);
	CHECK(ends[1] > 3.5f);
}

// Water (0x006c28c0): deeper than 0.3 m the water lifts the soldier, level
// with its feet a metre under (its origin at the surface); from 0.99 m it
// swims (the ground flat, friction 1) until under 0.9 m.
TEST(SoldierPhysics_SwimsInDeepWater)
{
	physics::Ground ground = slope(0);
	ground.height = [](float, float) { return -5.0f; };
	ground.heightAndNormal = [](float, float, physics::Vec3& normal) {
		normal = {0, 1, 0};
		return -5.0f;
	};
	ground.waterLevel = [](float, float) { return 0.0f; };
	physics::SoldierBody body;
	body.position = {0, -1, 0};
	game::SoldierControl control;
	game::SoldierInput forward;
	forward.throttle = 1;
	forward.pose = game::SoldierPose::Swim;
	for (int i = 0; i < 150; ++i) {
		control.update(forward, body);
		body.step(1 / 30.0f, ground);
	}
	std::fprintf(stderr, "  the swimmer's origin at %.2f, %.2f m deep, %.2f m/s\n", body.position.y, body.waterDepth,
		body.velocity.z);
	CHECK(body.swimming());
	CHECK(std::fabs(body.position.y) < 0.3f);
	CHECK(body.velocity.z > 1.5f && body.velocity.z < 2.3f); // swim speed 2.1
	// On land again, no swimming.
	body.position = {0, 5, 0};
	physics::SoldierBody dry;
	dry.position = {0, 2, 0};
	for (int i = 0; i < 30; ++i) {
		dry.step(1 / 30.0f, slope(0));
	}
	CHECK(!dry.swimming() && dry.waterDepth == 0);
}

// The jump (0x0058a6d0): standing on the ground, PIAction sets the velocity
// to the ground speed x 0.98 and 6 m/s up; crouching it does nothing; it
// costs the template's sprintLossAtJump of stamina.
TEST(SoldierControl_Jumps)
{
	physics::SoldierBody body;
	body.position = {0, 1, 0};
	for (int i = 0; i < 10; ++i) {
		body.step(1 / 30.0f, slope(0));
	}
	game::SoldierControl control;
	control.stamina().configure(12, 17, 0.1f);
	control.jumpLoss = 0.25f;
	game::SoldierInput jump;
	jump.jump = true;
	jump.pose = game::SoldierPose::Crouch;
	control.update(jump, body);
	CHECK(!control.jumped());
	jump.pose = game::SoldierPose::Stand;
	control.update(jump, body);
	CHECK(control.jumped());
	CHECK(std::fabs(control.stamina().stamina() - 0.75f) < 1e-4f);
	body.step(1 / 30.0f, slope(0));
	CHECK(body.velocity.y > 5.5f);
	float peak = 0;
	game::SoldierInput idle;
	bool landed = false;
	for (int i = 0; i < 60; ++i) {
		control.update(idle, body);
		body.step(1 / 30.0f, slope(0));
		peak = std::max(peak, body.position.y - 1);
		landed = landed || body.onGround();
	}
	std::printf("  jumped %.2f m high\n", peak);
	CHECK(peak > 1.2f && peak < 2.0f);
	CHECK(landed && std::fabs(body.position.y - 1) < 0.1f);
}

// The jump hold the HUD's weapon flag tests (the soldier's slot 0xa4,
// 0x00586580): a jump's timer (+0x3f4, 1 s) and the rise from prone's
// (+0x40c, 0.6 s from 0x005889d0), each counted down by 0x00586710.
TEST(SoldierControl_JumpHold)
{
	physics::SoldierBody body;
	body.position = {0, 1, 0};
	for (int i = 0; i < 10; ++i) {
		body.step(1 / 30.0f, slope(0));
	}
	game::SoldierControl control;
	game::SoldierInput idle;
	control.update(idle, body);
	CHECK(!control.jumpHold());
	game::SoldierInput jump;
	jump.jump = true;
	control.update(jump, body);
	CHECK(control.jumped() && control.jumpHold());
	int ticks = 0;
	while (control.jumpHold() && ticks < 100) {
		control.update(idle, body);
		body.step(1 / 30.0f, slope(0));
		++ticks;
	}
	CHECK(ticks >= 29 && ticks <= 31); // a second at 30 Hz
	// Lying down holds nothing; getting up holds for 0.6 s.
	game::SoldierInput prone;
	prone.pose = game::SoldierPose::Prone;
	for (int i = 0; i < 5; ++i) {
		control.update(prone, body);
	}
	CHECK(!control.jumpHold());
	control.update(idle, body);
	CHECK(control.jumpHold());
	ticks = 0;
	while (control.jumpHold() && ticks < 100) {
		control.update(idle, body);
		++ticks;
	}
	CHECK(ticks >= 17 && ticks <= 19);
	control.reset();
	CHECK(!control.jumpHold());
}

// The sprint's stamina (0x006457f0): it drains over sprintDissipationTime
// and the sprint ends when it is out; it starts again only from the limit.
TEST(SoldierControl_SprintStaminaRunsOut)
{
	game::SprintStamina stamina;
	stamina.configure(1, 2, 0.5f);
	stamina.request(false);
	stamina.update(false, 0, 1 / 30.0f);
	CHECK(stamina.sprinting());
	for (int i = 0; i < 31; ++i) {
		stamina.request(true);
		stamina.update(false, 0, 1 / 30.0f);
	}
	CHECK(!stamina.sprinting() && stamina.stamina() < 0.02f);
	stamina.request(false);
	stamina.update(false, 0, 1 / 30.0f);
	CHECK(!stamina.sprinting()); // under the limit
	for (int i = 0; i < 31; ++i) {
		stamina.update(false, 0, 1 / 30.0f);
	}
	stamina.request(false);
	stamina.update(false, 0, 1 / 30.0f);
	CHECK(stamina.sprinting());
	// Crouching (blocked) ends it.
	stamina.request(true);
	stamina.update(true, 0, 1 / 30.0f);
	CHECK(!stamina.sprinting());
}

TEST(SoldierPhysics_SolveFiltersTheOtherSoldiersGroup)
{
	const float dt = 1 / 30.0f;
	const auto touches = [&](uint32_t own, uint32_t other, bool passed) {
		physics::SoldierBody a, b;
		a.position = {0, 1, 0};
		b.position = {0.3f, 1, 0};
		a.collisionGroups = own;
		b.collisionGroups = other;
		// A stamped neighbour without a queued push isolates the solve.
		bool contact = false;
		b.frictionOf = [&](uint32_t, uint32_t) {
			contact = true;
			return 1.0f;
		};
		a.soldiers = {{&b, passed}};
		a.step(dt, slope(0));
		return contact;
	};
	CHECK(touches(16, 16, false));
	CHECK(!touches(16, 16, true));
	CHECK(!touches(0, 24, true));
	CHECK(touches(16, 0, true));
	CHECK(touches(8, 8, true));
}

// Two soldiers closer than two radii push each other apart (0x006c2620):
// one contact, in the pass of the soldier that comes first, gives both
// their push; the second's pass leaves the pair alone.
TEST(SoldierPhysics_SoldiersPushApart)
{
	const float dt = 1 / 30.0f;
	physics::SoldierBody a, b;
	a.position = {0, 1, 0};
	b.position = {0.3f, 1, 0};
	a.step(dt, slope(0));
	b.step(dt, slope(0));
	a.soldiers = {{&b, false}};
	b.soldiers = {{&a, true}};
	a.moveNode(dt);
	b.moveNode(dt);
	a.pass(dt, slope(0));
	b.pass(dt, slope(0));
	a.settle(dt, slope(0));
	b.settle(dt, slope(0));
	CHECK(a.position.x < -0.15f);
	CHECK(std::fabs(a.position.x + b.position.x - 0.3f) < 1e-4f); // the same push each
	// Lying under the other's feet (heights apart) nothing.
	physics::SoldierBody c, d;
	c.position = {0, 1, 0};
	c.step(dt, slope(0));
	d.position = {0.3f, 3, 0};
	c.soldiers = {{&d, false}};
	c.step(dt, slope(0));
	CHECK(std::fabs(c.position.x) < 1e-4f);
	CHECK(std::fabs(d.position.x - 0.3f) < 1e-4f);
}

// A soldier's update clears the contacts its last solve didn't take
// (0x0058dc9b: slot 0x1c, 0x006c1ad0): here a pass with no solve after it
// (killed between the two), with the floor's contact and another's push.
// Revived, it moves like one that met nothing.
TEST(SoldierPhysics_ContactsDontOutliveTheTick)
{
	const float dt = 1 / 30.0f;
	physics::SoldierBody downed, other;
	downed.position = {0, 1, 0};
	for (int i = 0; i < 3; ++i) { // walking: the mean contact velocity counts
		downed.setDesiredVelocity({0, 0, 4});
		downed.step(dt, slope(0));
	}
	physics::SoldierBody control = downed;
	downed.position.y -= 0.1f;
	downed.velocity = {2, -3, 0};
	downed.pass(dt, slope(0));
	other.position = {0.3f, 1, 0};
	other.soldiers = {{&downed, false}};
	other.pass(dt, slope(0));
	downed.position = control.position;
	downed.velocity = control.velocity;
	for (int i = 0; i < 2; ++i) {
		for (physics::SoldierBody* s : {&downed, &control}) {
			s->setDesiredVelocity({0, 0, 4});
			s->step(dt, slope(0));
		}
		CHECK(physics::lengthSquared(downed.position - control.position) == 0);
		CHECK(physics::lengthSquared(downed.velocity - control.velocity) == 0);
		CHECK(physics::lengthSquared(downed.impulse - control.impulse) == 0);
	}
}

namespace {

// A box from `low` to `high` with its faces out.
physics::CollisionMeshFile boxMesh(physics::Vec3 low, physics::Vec3 high)
{
	physics::CollisionLod lod;
	const auto quad = [&lod](physics::Vec3 a, physics::Vec3 b, physics::Vec3 c, physics::Vec3 d) {
		// Faces a b c and a c d: (c - b) x (b - a) points out for a quad
		// listed clockwise seen from outside.
		for (const physics::Vec3& v : {a, b, c, d}) {
			lod.vertices.push_back({v.x, v.y, v.z});
		}
		const uint16_t i = static_cast<uint16_t>(lod.vertices.size() - 4);
		lod.faces.push_back({{i, static_cast<uint16_t>(i + 1), static_cast<uint16_t>(i + 2)}, 0});
		lod.faces.push_back({{i, static_cast<uint16_t>(i + 2), static_cast<uint16_t>(i + 3)}, 0});
	};
	const physics::Vec3 l = low, h = high;
	quad({l.x, l.y, l.z}, {h.x, l.y, l.z}, {h.x, h.y, l.z}, {l.x, h.y, l.z}); // -z
	quad({h.x, l.y, h.z}, {l.x, l.y, h.z}, {l.x, h.y, h.z}, {h.x, h.y, h.z}); // +z
	quad({l.x, l.y, h.z}, {l.x, l.y, l.z}, {l.x, h.y, l.z}, {l.x, h.y, h.z}); // -x
	quad({h.x, l.y, l.z}, {h.x, l.y, h.z}, {h.x, h.y, h.z}, {h.x, h.y, l.z}); // +x
	quad({l.x, h.y, l.z}, {h.x, h.y, l.z}, {h.x, h.y, h.z}, {l.x, h.y, h.z}); // +y
	physics::CollisionSubGeometry part;
	part.lods = {lod, lod, lod};
	physics::CollisionGeometry geometry;
	geometry.subGeometries = {part};
	physics::CollisionMeshFile mesh;
	mesh.geometries = {geometry};
	return mesh;
}

} // namespace

// A soldier contact (0x006c2620) passes 0x2f for both materials to
// 0x006c24b0 (0x006c2841..0x006c288a), which sets the response's friction
// (+0xd4, the movement's grip, 0x006c2230) to the MaterialManager's of the
// pair: two soldiers touching on a deck (a static mesh, the terrain far
// under it) grip with 0x2f's against 0x2f, not with the deck's they met
// before: the last contact's pair holds. Apart, the deck's stays.
TEST(SoldierPhysics_SoldierContactSetsItsOwnFriction)
{
	const float dt = 1 / 30.0f;
	physics::CollisionWorld deck;
	deck.addMesh(boxMesh({-5, -1, -5}, {5, 0, 5}), physics::CollisionUser::Soldier, {}, {});
	physics::Ground below = slope(0);
	below.height = [](float, float) { return -100.0f; };
	below.heightAndNormal = [](float, float, physics::Vec3& normal) {
		normal = {0, 1, 0};
		return -100.0f;
	};
	const auto frictionOf = [](uint32_t a, uint32_t b) {
		return a == physics::kSoldierContactMaterial && b == physics::kSoldierContactMaterial ? 1.0f : 3.05f;
	};
	for (const float apart : {0.3f, 2.0f}) {
		physics::SoldierBody a, b;
		for (physics::SoldierBody* s : {&a, &b}) {
			s->frictionOf = frictionOf;
			s->world = &deck;
		}
		a.position = {0, 0.98f, 0};
		b.position = {apart, 0.98f, 0};
		for (int i = 0; i < 3; ++i) { // settled on the deck
			a.step(dt, below);
			b.step(dt, below);
		}
		CHECK(a.onGround() && a.friction == 3.05f && b.friction == 3.05f); // the deck's
		a.soldiers = {{&b, false}};
		b.soldiers = {{&a, true}};
		a.moveNode(dt);
		b.moveNode(dt);
		a.pass(dt, below);
		b.pass(dt, below);
		const float expected = apart < 0.5f ? 1.0f : 3.05f;
		CHECK(a.friction == expected);
		CHECK(b.friction == 3.05f); // its own pass met the deck after: the last contact's pair holds
	}
}

// The solve (0x006c48c0): a soldier caught between a wall and a heavy
// moving object closer than its width can't be pushed out in eight
// passes: it is put back where it was and, the object moving at it faster
// than 3 m/s with the crush 0.05 m deep, killed with the object's velocity
// x 2.5 for its ragdoll.
TEST(SoldierPhysics_HeavyObjectsCrush)
{
	physics::CollisionWorld wall;
	wall.addMesh(boxMesh({-2, 0, 0.15f}, {2, 3, 1.15f}), physics::CollisionUser::Soldier, {}, {});
	physics::CollisionWorld slab;
	slab.addMesh(boxMesh({-2, 0, -1.15f}, {2, 3, -0.15f}), physics::CollisionUser::Soldier, {}, {});
	physics::SoldierBody body;
	body.position = {0, 1, 0};
	body.step(1 / 30.0f, slope(0));
	body.world = &wall;
	physics::SoldierBody::Mover tank;
	tank.mesh = &slab;
	tank.velocity = {0, 0, 4};
	tank.centerOfMass = {0, 1, -0.65f};
	tank.owner = 7;
	tank.mass = 20000;
	body.movers = {tank};
	uint32_t crushedBy = 0;
	physics::Vec3 push;
	body.onCrushed = [&crushedBy](uint32_t by) { crushedBy = by; };
	body.onPush = [&push](const physics::Vec3& p) { push = p; };
	body.step(1 / 30.0f, slope(0));
	CHECK(body.squashed());
	CHECK(crushedBy == 7);
	CHECK(std::fabs(push.z - 10) < 1e-3f);
	CHECK(std::fabs(body.position.z) < 0.05f);
	// Light (100 or less), it only squashes.
	crushedBy = 0;
	body.movers[0].mass = 100;
	body.step(1 / 30.0f, slope(0));
	CHECK(crushedBy == 0 && body.squashed());
}

// After a free solve, a heavy object's soldier LOD within half a radius of
// a sphere's centre (from inside it, where its faces don't push) at over
// 3 m/s runs the soldier over (0x006c2e50).
TEST(SoldierPhysics_RunOver)
{
	physics::CollisionWorld hull;
	hull.addMesh(boxMesh({-0.1f, 0, -1}, {2, 3, 1}), physics::CollisionUser::Soldier, {}, {});
	physics::SoldierBody body;
	body.position = {0, 1, 0};
	body.step(1 / 30.0f, slope(0));
	physics::SoldierBody::Mover car;
	car.mesh = &hull;
	car.velocity = {0, 0, -5}; // along its side
	car.owner = 3;
	car.mass = 1500;
	uint32_t by = 0;
	body.onCrushed = [&by](uint32_t who) { by = who; };
	body.movers = {car};
	body.step(1 / 30.0f, slope(0));
	CHECK(by == 3 && !body.squashed());
	by = 0;
	body.movers[0].velocity = {0, 0, -2}; // slower than 3 m/s
	body.step(1 / 30.0f, slope(0));
	CHECK(by == 0);
}

// A prone soldier can crawl below geometry that crosses the standing
// origin. The same geometry must block a request to stand underneath it.
TEST(SoldierPhysics_ProneClearsOverhang)
{
	for (const bool movingMesh : {false, true}) {
		physics::CollisionWorld mesh;
		mesh.addMesh(boxMesh({-2, 0.6f, 3}, {2, 1.5f, 5}), physics::CollisionUser::Soldier, {}, {});
		physics::SoldierBody body;
		body.position = {0, 1, 2.8f};
		body.stance = 2;
		if (movingMesh) {
			physics::SoldierBody::Mover mover;
			mover.mesh = &mesh;
			mover.asleep = true;
			body.movers = {mover};
		} else {
			body.world = &mesh;
		}
		body.step(1 / 30.0f, slope(0));
		int killed = 0;
		body.onCrushed = [&](uint32_t) { ++killed; };
		body.velocity = {0, 0, 10};
		for (int i = 0; i < 4; ++i) {
			body.step(1 / 30.0f, slope(0));
		}
		CHECK(killed == 0);
		CHECK(body.position.z > 3.5f && body.position.z < 4.5f);
		CHECK(!body.hasStanceClearance(0));
		body.position.z = 6;
		CHECK(body.hasStanceClearance(0));
	}
}

// The server's segment test (0x006c48c0's end) only tests the Titans'
// hulls (the object manager's query 0x006feec0 returns the two Titans).
// A thrown medic pack still in its launcher-ignore window doesn't hold the
// soldier, who walks through it in a tick: no kill (the native test once
// killed for it, 1000 uncredited). The same crossing of a Titan's own
// soldier LOD kills; of a Titan's collisionPart child, not.
TEST(SoldierPhysics_SegmentTestOnlyTitans)
{
	physics::CollisionWorld plate;
	plate.addMesh(boxMesh({-2, 0, 0.5f}, {2, 3, 0.52f}), physics::CollisionUser::Soldier, {}, {});
	enum class Kind { Pack, Titan, TitanPart };
	for (const Kind kind : {Kind::Pack, Kind::Titan, Kind::TitanPart}) {
		physics::SoldierBody body;
		body.position = {0, 1, 0};
		body.step(1 / 30.0f, slope(0));
		physics::SoldierBody::Mover mover;
		mover.mesh = &plate;
		mover.owner = 9;
		mover.mass = kind == Kind::Pack ? 50.0f : 100000.0f;
		mover.titan = kind != Kind::Pack;
		mover.part = kind == Kind::TitanPart;
		mover.ignoring = mover.ignoresThis = true; // its contacts don't hold the soldier
		body.movers = {mover};
		int killed = 0;
		body.onCrushed = [&](uint32_t by) { killed += by == 0; };
		body.velocity = {0, 0, 30}; // a metre a tick
		body.step(1 / 30.0f, slope(0));
		CHECK(body.position.z > 0.6f); // it did cross the plate
		CHECK(killed == (kind == Kind::Titan ? 1 : 0));
	}
}

// A wall that reaches the prone sphere still stops a fast crawl.
TEST(SoldierPhysics_ProneStopsAtSolidWall)
{
	physics::CollisionWorld world;
	world.addMesh(wallFrom(0), physics::CollisionUser::Soldier, {}, {});
	physics::SoldierBody body;
	body.position = {0, 1, 2};
	body.stance = 2;
	body.world = &world;
	body.velocity = {0, 0, 10};
	for (int i = 0; i < 10; ++i) {
		body.step(1 / 30.0f, slope(0));
	}
	CHECK(body.position.z < 3);
}

// The run-over check's team filter (0x006c2e50's start): the soldier's
// team (its PlayerControlObject's slot 0x9c) passes an object with its
// team's collisionGroups bit (0x100 team 1, 0x200 team 2), and every team
// one with 0x10.
TEST(SoldierPhysics_RunOverTeamFilter)
{
	physics::CollisionWorld hull;
	hull.addMesh(boxMesh({-0.1f, 0, -1}, {2, 3, 1}), physics::CollisionUser::Soldier, {}, {});
	struct Case {
		int team;
		uint32_t groups;
		bool killed;
	};
	for (const Case& c : {Case {1, 0x100, false}, Case {2, 0x100, true}, Case {2, 0x200, false}, Case {1, 0x10, false},
			 Case {0, 0x300, true}}) {
		const int team = c.team;
		const uint32_t groups = c.groups;
		const bool killed = c.killed;
		physics::SoldierBody body;
		body.position = {0, 1, 0};
		body.step(1 / 30.0f, slope(0));
		physics::SoldierBody::Mover car;
		car.mesh = &hull;
		car.velocity = {0, 0, -5};
		car.owner = 3;
		car.mass = 1500;
		car.collisionGroups = groups;
		uint32_t by = 0;
		body.team = team;
		body.onCrushed = [&by](uint32_t who) { by = who; };
		body.movers = {car};
		body.step(1 / 30.0f, slope(0));
		CHECK((by == 3) == killed);
	}
}

// The carry (0x006ca660 / 0x006ca3b0): inside a Titan's hull (0x006c3890's
// start, 0x006f2b00) the soldier node takes the Titan's velocity as its
// carry for 40 ticks and the Titan as its carrier; the integration adds
// the carry to its motion, and its contacts with the Titan leave the
// Titan's point velocity out. So the soldier's own velocity is relative
// to the Titan, and one standing still rides along exactly (with an
// absolute velocity, the damping took 1% of the Titan's speed off each
// tick and the movement made it up: a centimetre a second behind).
TEST(SoldierPhysics_TitanCarriesWhatStandsInIt)
{
	physics::CollisionWorld deck;
	deck.addMesh(boxMesh({-20, -1, -20}, {20, 0, 20}), physics::CollisionUser::Soldier, {}, {});
	physics::Ground below = slope(0);
	below.height = [](float, float) { return -100.0f; };
	below.heightAndNormal = [](float, float, physics::Vec3& normal) {
		normal = {0, 1, 0};
		return -100.0f;
	};
	for (const bool inside : {true, false}) { // in its hull, or on its deck (0x006f23a0's ray)
		physics::SoldierBody body;
		body.position = {3, 1, 7};
		physics::SoldierBody::Mover titan;
		titan.mesh = &deck;
		titan.owner = 9;
		titan.mass = 1e6f;
		titan.titan = true;
		titan.inside = inside;
		const physics::Vec3 v {1.2f, 0, 0.5f};
		game::SoldierControl control;
		game::SoldierInput idle;
		for (int i = 0; i < 30; ++i) { // settle on the still deck
			body.movers = {titan};
			control.update(idle, body);
			body.step(1 / 30.0f, below);
		}
		const float startX = body.position.x - titan.position.x;
		titan.velocity = v;
		for (int i = 0; i < 300; ++i) {
			titan.position += v * (1 / 30.0f);
			titan.centerOfMass = titan.position;
			body.movers = {titan};
			control.update(idle, body);
			body.step(1 / 30.0f, below);
		}
		const float lag = (titan.position.x - body.position.x) + startX;
		std::printf("  %s: own velocity across %.4f m/s, %.2f mm behind after 10 s, carried by %u\n",
			inside ? "in the hull" : "on the deck", std::hypot(body.velocity.x, body.velocity.z), lag * 1000,
			body.carrier());
		CHECK(body.onGround());
		CHECK(body.carrier() == 9);
		CHECK(body.carryTicks() > 0);
		CHECK(physics::lengthSquared(body.carriedVelocity() - v) < 1e-8f);
		CHECK(std::hypot(body.velocity.x, body.velocity.z) < 1e-3f);
		CHECK(std::fabs(lag) < 1e-3f);
		// Off the Titan, the carry runs out after 40 ticks (*0x00a84ae4).
		body.movers.clear();
		int carried = 0;
		for (int i = 0; i < 60; ++i) {
			const float x = body.position.x;
			body.step(1 / 30.0f, below);
			carried += std::fabs(body.position.x - x - v.x / 30) < 1e-4f ? 1 : 0;
		}
		CHECK(carried == physics::soldier::kCarryTicks - 1);
		CHECK(body.carrier() == 0);
	}
}

// What the ray finds under a soldier (0x006f23a0) that is no Titan gives
// the carry, but no carrier: the motion isn't carried (the contacts take
// the vehicle's point velocity), and the run-over check takes the carry
// off the relative velocity too (0x006c2e50, *0x00a84764 = 1).
TEST(SoldierPhysics_VehicleUnderfootCarriesOnlyTheRunOver)
{
	physics::CollisionWorld roof;
	roof.addMesh(boxMesh({-5, -1, -5}, {5, 0, 5}), physics::CollisionUser::Soldier, {}, {});
	physics::SoldierBody body;
	body.position = {0, 1, 0};
	physics::SoldierBody::Mover car;
	car.mesh = &roof;
	car.owner = 4;
	car.mass = 1500;
	car.velocity = {0, 0, 2};
	body.movers = {car};
	body.step(1 / 30.0f, slope(-50));
	CHECK(body.carrier() == 0);
	CHECK(body.carryTicks() == physics::soldier::kCarryTicks - 1);
	CHECK(physics::lengthSquared(body.carryVelocity() - car.velocity) < 1e-8f);
	CHECK(physics::lengthSquared(body.carriedVelocity()) < 1e-12f);
}

// A projectile that ignores its launcher (noInitialCollisionWithLauncher:
// 0x005b48b0 -> 0x006b8de0) doesn't stop it, and touching keeps the
// window open (0x006b8da0, then 0x006b8de0 again); another soldier is
// stopped. Small GenericProjectiles (soldier LOD under 0.6 m) are pushed
// instead of stopping anyone but their own launcher, who neither stops nor
// pushes them (0x006c3890's 0x9539 branch).
TEST(SoldierPhysics_IgnoredAndPushedObjects)
{
	physics::CollisionWorld box;
	box.addMesh(boxMesh({-1, 0, 0.5f}, {1, 2, 1.5f}), physics::CollisionUser::Soldier, {}, {});
	const auto walk = [&](physics::SoldierBody::Mover mover, int& ignored, int& pushes, physics::Vec3& push) {
		physics::SoldierBody body;
		body.position = {0, 1, 0};
		body.step(1 / 30.0f, slope(0));
		body.movers = {mover};
		body.onIgnored = [&ignored](uint32_t owner) { ignored += owner == 9 ? 1 : 100; };
		body.onPushObject = [&](uint32_t owner, const physics::Vec3&, const physics::Vec3&, const physics::Vec3& normal,
								float depth, uint32_t, uint32_t) {
			if (pushes == 0) {
				push = normal * -depth; // the first: against the near face
			}
			pushes += owner == 9 ? 1 : 100;
		};
		game::SoldierControl control;
		game::SoldierInput forward;
		forward.throttle = 1;
		for (int i = 0; i < 30; ++i) {
			control.update(forward, body);
			body.step(1 / 30.0f, slope(0));
		}
		return body.position.z;
	};
	physics::SoldierBody::Mover mover;
	mover.mesh = &box;
	mover.owner = 9;
	mover.mass = 50;
	int ignored = 0, pushes = 0;
	physics::Vec3 push;
	// Stopped at the box's face (z 0.5) by its 0.25 m radius.
	CHECK(walk(mover, ignored, pushes, push) < 0.3f && ignored == 0 && pushes == 0);
	mover.ignoring = mover.ignoresThis = true;
	CHECK(walk(mover, ignored, pushes, push) > 0.6f && ignored > 0 && pushes == 0);
	ignored = 0;
	mover.ignoresThis = false; // another soldier's: only the passes skip it
	CHECK(walk(mover, ignored, pushes, push) < 0.3f && ignored == 0);
	mover.ignoring = false;
	mover.pushed = true;
	CHECK(walk(mover, ignored, pushes, push) > 0.6f && pushes > 0);
	CHECK(push.z > 0); // away from the soldier, into +z
	pushes = 0;
	mover.own = true;
	CHECK(walk(mover, ignored, pushes, push) > 0.6f && pushes == 0);
}

// The speed index (0x00586020): standing, a zoomed weapon in hand
// (0x00585e90) walks at index 2 (1.5 m/s); sprinting wins.
TEST(SoldierControl_ZoomedWalkIsSlowed)
{
	using game::SoldierPose;
	CHECK(game::soldierSpeedIndex(SoldierPose::Stand, false) == 3);
	CHECK(game::soldierSpeedIndex(SoldierPose::Stand, false, true) == 2);
	CHECK(game::soldierSpeedIndex(SoldierPose::Stand, true, true) == 4);
	CHECK(game::soldierSpeedIndex(SoldierPose::Crouch, false, true) == 1);
	CHECK(game::soldierSpeed(2) == 1.5f);
}

TEST(SoldierControl_ViewRelativeDiagonals)
{
	for (float throttle : {-1.0f, 1.0f}) {
		for (float strafe : {-1.0f, 1.0f}) {
			physics::SoldierBody body;
			body.position = {0, 1, 0};
			game::SoldierControl control;
			game::SoldierInput input;
			input.throttle = throttle;
			input.strafe = strafe;
			for (int tick = 0; tick < 90; ++tick) {
				control.update(input, body);
				body.step(1 / 30.0f, slope(0));
			}
			CHECK(body.velocity.x * strafe > 2.5f && body.velocity.z * throttle > 2.5f);
			CHECK(std::sqrt(body.velocity.x * body.velocity.x + body.velocity.z * body.velocity.z) <= 3.91f);
		}
	}
	physics::SoldierBody body;
	body.position = {0, 1, 0};
	game::SoldierControl control;
	game::SoldierInput look;
	look.turn = 30;
	control.update(look, body);
	look = {};
	look.strafe = 1;
	for (int tick = 0; tick < 90; ++tick) {
		control.update(look, body);
		body.step(1 / 30.0f, slope(0));
	}
	CHECK(body.velocity.x > 3 && body.velocity.z < -1.8f);
}

// The ground correction while far from the wanted velocity (0x006c23a2):
// sliding, held to grip x 1.5712 a tick, until it fits and grips (then up
// to grip x 2.3568). Inverted, a soldier pushing into a wall drove at the
// grip limit every tick and shook against it.
TEST(SoldierPhysics_FarFromTheWantedVelocitySlidesAtTheLowLimit)
{
	physics::SoldierBody body;
	body.position = {0, 1, 0};
	for (int i = 0; i < 30; ++i) {
		body.step(1 / 30.0f, slope(0));
	}
	CHECK(body.onGround());
	float largest = 0;
	for (int i = 0; i < 6; ++i) {
		const float before = body.velocity.z;
		body.setDesiredVelocity({0, 0, 20});
		body.step(1 / 30.0f, slope(0));
		largest = std::max(largest, body.velocity.z - before);
	}
	std::printf("  largest change a tick %.3f m/s\n", largest);
	CHECK(largest > 1.4f && largest < 1.6f);
}

// Object and terrain contacts are solved after integrating the node. Each
// published pose must clear the wall and the floor even with forward held.
TEST(SoldierPhysics_ContactStepPublishesTheResolvedPose)
{
	physics::CollisionWorld world;
	world.addMesh(testMesh(), physics::CollisionUser::Soldier, {}, {});
	physics::SoldierBody body;
	body.world = &world;
	body.position = {0, 1, 2.6f};
	game::SoldierControl control;
	game::SoldierInput forward;
	forward.throttle = 1;
	const auto ground = slope(0);
	float nearest = 0;
	float lowest = body.position.y;
	for (int tick = 0; tick < 60; ++tick) {
		control.update(forward, body);
		body.step(1 / 30.0f, ground);
		nearest = std::max(nearest, body.position.z);
		lowest = std::min(lowest, body.position.y);
	}
	const float limit = 3 - physics::soldier::kRadius;
	CHECK(nearest > limit - 0.001f);
	CHECK(nearest <= limit + 0.001f);
	CHECK(lowest >= 1.0f - 0.001f);
}

// The response starts with a minimum normal.y of 0.5 on each tick.
// A steep triangle still pushes the soldier out.
TEST(SoldierPhysics_SteepTerrainPushesWithoutGrantingFooting)
{
	physics::SoldierBody body;
	body.position = {0, 0.98f, 0};
	body.step(1 / 30.0f, slope(2.0f));
	CHECK(body.position.y > 0.98f);
	CHECK(!body.onGround());
}

TEST(SoldierPhysics_ProneLimitsFollowTheStanceKeys)
{
	// 0x005889d0 / 0x00586f40: a second down after lying from standing (only a
	// crouch gets up), a second after getting up before lying again, none
	// after a jump, and none in water over the origin less 0.85 m.
	physics::SoldierBody body;
	body.position = {0, 1, 0};
	game::SoldierControl control;
	const auto tick = [&](game::SoldierPose requested, bool deep = false) {
		game::SoldierInput input;
		input.pose = control.stancePose(requested, deep);
		control.update(input, body);
		return control.pose();
	};
	using Pose = game::SoldierPose;
	CHECK(tick(Pose::Prone) == Pose::Prone);
	CHECK(tick(Pose::Stand) == Pose::Prone); // held down
	for (int i = 0; i < 30; ++i) {
		tick(Pose::Prone);
	}
	CHECK(tick(Pose::Stand) == Pose::Stand);
	CHECK(tick(Pose::Prone) == Pose::Stand); // the second after getting up
	for (int i = 0; i < 30; ++i) {
		tick(Pose::Stand);
	}
	CHECK(tick(Pose::Prone) == Pose::Prone);
	CHECK(tick(Pose::Crouch) == Pose::Crouch); // a crouch gets up at once
	for (int i = 0; i < 31; ++i) {
		tick(Pose::Crouch);
	}
	CHECK(tick(Pose::Prone, true) == Pose::Crouch); // too deep

	physics::Ground water;
	water.waterLevel = [](float, float) { return 0.2f; };
	CHECK(game::stance::waterTooDeep({0, 1.0f, 0}, water));  // 0.2 over the feet
	CHECK(!game::stance::waterTooDeep({0, 1.1f, 0}, water)); // 0.1 over them
}

TEST(SoldierPhysics_ProneSpawnHoldsUntilTheToggleAsks)
{
	// A squad spawn where only lying fits (0x006c3340): down while the input
	// asks only to stand (a joined client before its toggle learns the pose),
	// up at once (no lying-down timer) once it asked for prone or jumped.
	using Pose = game::SoldierPose;
	physics::SoldierBody body;
	body.position = {0, 1, 0};
	const auto tick = [&](game::SoldierControl& control, Pose requested, bool jump = false) {
		game::SoldierInput input;
		input.pose = control.stancePose(requested, false, jump);
		control.update(input, body);
		return control.pose();
	};
	game::SoldierControl control;
	control.holdProne();
	CHECK(tick(control, Pose::Stand) == Pose::Prone);
	CHECK(tick(control, Pose::Stand) == Pose::Prone);
	CHECK(tick(control, Pose::Prone) == Pose::Prone);
	CHECK(tick(control, Pose::Stand) == Pose::Stand);

	game::SoldierControl jumped;
	jumped.holdProne();
	CHECK(tick(jumped, Pose::Stand, true) == Pose::Stand);
	jumped.reset();
	CHECK(tick(jumped, Pose::Stand) == Pose::Stand);
}

// 0x00588420: sprinting (slot 0x100) the strafe is dropped and the soldier
// sprints straight ahead; enhanced.sprintStrafe keeps it (diagonal sprint).
TEST(SoldierControl_SprintDropsStrafe)
{
	for (const bool keep : {false, true}) {
		physics::SoldierBody body;
		body.position = {0, 1, 0};
		game::SoldierControl control;
		control.sprintStrafe = keep;
		game::SoldierInput input;
		input.throttle = 1;
		input.strafe = 1;
		input.sprint = true;
		for (int tick = 0; tick < 90; ++tick) {
			control.update(input, body);
			body.step(1 / 30.0f, slope(0));
		}
		CHECK(control.stamina().sprinting() || !control.stamina().configured());
		CHECK(keep ? body.velocity.x > 3.0f : std::fabs(body.velocity.x) < 0.05f);
		CHECK(body.velocity.z > (keep ? 3.0f : 6.0f));
	}
}
