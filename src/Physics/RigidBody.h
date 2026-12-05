// Rigid-body physics of mobile objects: dice.hfe.world.PhysicsNode.Basic
// (vtable 0x009938a0) and its collision response,
// dice.hfe.world.ResponsePhysics.Basic (vtable 0x00992cb8).
//
// A tick (PhysicsNode slot 0xf4, 0x006c9060): the angular step
// (0x006c8690), then the linear step (0x006c8380), then gravity is added to
// the next tick's acceleration. Velocities change by impulses that are
// velocity changes (contacts do not divide by the mass); turning divides by
// a box inertia from the collision bounds, scaled by inertiaModifier.
//
// Ground contact (ResponsePhysics slot 0x28, 0x006b9260) tests the points
// of the object's vehicle collision LOD against the heightmap and records a
// contact per point below it (slot 0x2c, 0x006ba4c0); the end-of-tick
// solve (slot 0x30, 0x006ba7d0) pushes the body out of the ground and
// applies an impulse per contact.
//
// Constants without names in the original (static data at 0x00a84b54...,
// 0x00a83ea0...) are given names here.
//
// Engines and wheels are in Game/Vehicle, the mobile mesh physics between
// objects (0x006dc7b0, 0x006bb050) in Game/MeshCollision.cpp, soldiers in
// SoldierPhysics. Sleeping (SleepState), drag (applyDrag) and buoyancy
// (applyBuoyancy) are here; the point and rotational point node types are
// PointBody.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

namespace dice::hfe::physics {

struct Vec3 {
	float x = 0, y = 0, z = 0;

	Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
	Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
	Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
	Vec3 operator-() const { return {-x, -y, -z}; }
	Vec3& operator+=(const Vec3& o) { return *this = *this + o; }
};

float dot(const Vec3& a, const Vec3& b);
Vec3 cross(const Vec3& a, const Vec3& b);
float lengthSquared(const Vec3& v);
// How the responses gather their contacts' push outs and cancelled
// velocities (0x006b6bd0, per axis 0x006b6b60): into 0 the new value; of
// the same sign the larger; of opposite signs the sum. So two contacts
// pushing opposite ways (the two sides of a vehicle on uneven ground, a
// soldier between two faces) cancel instead of the larger one winning.
Vec3 combineAxes(const Vec3& into, const Vec3& value);

// Rotation as rows (the engine's matrices act on row vectors: v * M).
struct Mat3 {
	std::array<Vec3, 3> rows {Vec3 {1, 0, 0}, Vec3 {0, 1, 0}, Vec3 {0, 0, 1}};

	// v * M (0x004b9d60).
	Vec3 transform(const Vec3& v) const;
	// v * M^T: back into the rotated space (rotations are orthonormal).
	Vec3 untransform(const Vec3& v) const { return {dot(v, rows[0]), dot(v, rows[1]), dot(v, rows[2])}; }
	static Mat3 axisAngle(const Vec3& unitAxis, float radians);
	// The engine's yaw/pitch/roll in degrees: roll about z, then pitch about
	// x, then yaw about y.
	static Mat3 fromYawPitchRoll(const Vec3& degrees);
	Vec3 yawPitchRoll() const;
	Mat3 operator*(const Mat3& o) const;
};

// A rotation whose z points along `way`, made from `reference`'s x
// (0x006ac530, the LookAtObject's 0x0064bc00): y = z x x, x = y x z, z = x x
// y, each made a unit. A zero `way` points z up (0x004481a0's failure);
// where the cross products fail, `reference` itself.
Mat3 lookAtRotation(const Vec3& way, const Mat3& reference);

// A rotation between two as the original's frame blends them (0x0043ef30):
// quaternions (0x006ac740 / 0x0043de60) slerped the short way by `alpha`
// (0x006ac980), back to a matrix (0x006ac870). The rows' lengths, which
// retail's matrices don't carry, are lerped so a scaled one keeps its size.
// A row of length 0 gives `to`.
Mat3 slerpRotation(const Mat3& from, const Mat3& to, float alpha);

namespace tuning {
constexpr float kGravity = -14.73f;             // PhysicsSystem default (0x006da810), "Physics.gravity"
constexpr float kLinearDamping = 0.99f;         // per tick (0x00a84b54)
constexpr float kAngularDamping = 0.99f;        // per tick (0x00a84b58)
constexpr float kInertiaScale = 1.5f;           // 0x00a84b70
constexpr float kVerticalImpulseScale = 0.5f;   // contact impulses' y (0x00a84b74)
constexpr float kMaxAcceleration = 10000;       // 0x00a84b9c, 0x00a84ba0
constexpr float kMaxSpeed = 1500;               // 0x00a84ae8
constexpr float kMaxContactImpulse = 1000;      // 0x00a83ea4
constexpr float kFrictionScale = 1;             // 0x00a83eb8
constexpr float kElasticityScale = 1;           // 0x00a83ebc
constexpr float kStuckPush = 0.5f;              // *0x00a84238 (static_init 0x008ed7b0)
constexpr float kStuckPushScale = 100;          // *0x00a8425c (0x008ed7d0)
constexpr int kStuckCount = 3;                  // *0x00a84224 (0x008ed7f0)
} // namespace tuning

// The material properties a contact uses (MaterialManager slots 0x80-0x88:
// physics::MaterialManager's friction and elasticity; the defaults when a
// caller has no material manager).
struct ContactMaterial {
	float friction = 0.8f;
	float elasticity = 0.0f;
};

class RigidBody {
public:
	Vec3 position;
	Mat3 rotation;
	Vec3 centerOfMass;      // object space (centerOfMassOffset)
	Vec3 inertiaModifier {1, 1, 1};
	Vec3 inverseBoxInertia {1, 1, 1}; // per unit mass: 3 / (b^2 + c^2) from the box size (slot 0x188)
	float gravityModifier = 1;

	Vec3 velocity;        // 0x20
	// The tick's average velocity (node +0x44, slot 0xb4: the old and new
	// velocity's mean that moved the position, 0x006c8380): the mobile mesh
	// physics' motion this tick (0x006bb050).
	Vec3 averageVelocity;
	Vec3 acceleration;    // 0x2c, cleared each tick (gravity, forces / mass)
	Vec3 impulse;         // 0x38, velocity change applied next tick
	Vec3 angularVelocity; // 0xbc
	Vec3 torque;          // 0xc8, angular acceleration for the next tick
	Vec3 angularImpulse;  // 0xd4
	// Wheel friction: the mean of the tyre forces this tick (0xec, torque
	// 0xf8, count 0x11c), added to the acceleration and the torque.
	Vec3 frictionAcceleration;
	Vec3 frictionTorque;
	int frictionCount = 0;

	// Box inertia from the size (max - min) of the collision bounds
	// (0x006aeda0 keeps the size at bounds + 0x24).
	void setBounds(const Vec3& size);

	// Slot 0x60 / 0x70: immediate velocity changes.
	void addVelocity(const Vec3& change);
	void addAngularVelocity(const Vec3& change);
	// Slot 0xd4: an impulse (a velocity change) at a point given relative
	// to the position.
	void applyImpulse(const Vec3& offset, const Vec3& change);
	// Slot 0xa4 (0x006c7c00): a force (an acceleration: no mass division) at
	// a point given relative to the position, adding its torque about the
	// centre of mass. Springs push their parents with it.
	void addForce(const Vec3& offset, const Vec3& force);
	// Slot 0xa8 (0x006c7980): a tyre's force at a world point, averaged with
	// the others of this tick.
	void addFriction(const Vec3& worldPoint, const Vec3& force);
	// The velocity of a world point moving with the body (slot 0xac).
	Vec3 pointVelocity(const Vec3& worldPoint) const;
	Vec3 worldCenterOfMass() const { return position + rotation.transform(centerOfMass); }

	// One tick (slot 0xf4 without the sleep tracking).
	void step(float seconds, float gravity = tuning::kGravity);

private:
	void stepAngular(float seconds); // 0x006c8690
	void stepLinear(float seconds);  // 0x006c8380
};

// Collision response of one body (ResponsePhysics.Basic).
class ContactResponse {
public:
	struct Contact {
		Vec3 offset;       // from the body's position
		Vec3 normal;
		Vec3 awayVelocity; // minus the point's velocity
		float approachSpeed; // speed into the surface
		float elasticity;
		float friction;
	};

	// Slot 0x2c: a contact at `offset` (from the position) moving at
	// `pointVelocity`, `depth` (negative) into a surface with `normal`.
	void addContact(const Vec3& offset, const Vec3& pointVelocity, const Vec3& normal, float depth,
		const ContactMaterial& material);
	// Slot 0x30: push the body out and apply the contacts' impulses. On
	// the server (`server`, the game logic's slot 0x144) it also keeps the
	// stuck push (0x006ba7d0): a counter (+0x118, -1 each solve and held
	// within -1..3, +2 for a push over *0x00a84238 = 0.5 m) that, at
	// *0x00a84224 = 3 or more, makes the stuck push (+0x11c, 0 at each
	// solve's start) (sqrt(the largest push^2 yet, +0x114) - 0.5) x
	// *0x00a8425c = 100: from the third solve running with such a push.
	void solve(RigidBody& body, bool server = false);
	// +0x11c: the mesh pass's collision events (0x006bb050, 0x6bc8b4 /
	// 0x6bc8f6) take the mover's relative velocity x (1 + this).
	float stuckPush() const { return m_stuckPush; }
	// The MechLegs response's slot 0x30 (0x006ce740), for a walker whose
	// contacts are its legs' sphere's only: nothing at all unless the push
	// out (+0x1ac) is non-zero; then the push and each contact's impulse as
	// solve's but without friction ((1 - cos) x 0.0 x *0x00a84cc8), at the
	// contact's offset (its x and z x *0x00a84cf8, 1). The contacts go
	// either way.
	void solveLegs(RigidBody& body);

	// What was recorded, dropped unsolved.
	void clear()
	{
		m_contacts.clear();
		m_pushOut = {};
	}

	const std::vector<Contact>& contacts() const { return m_contacts; }
	const Vec3& pushOut() const { return m_pushOut; }

private:
	Vec3 m_pushOut; // 0x94: the largest push per axis
	float m_largestPush = 0; // 0x114: the largest |push|^2 since its creation (0x006ba0d0)
	int m_stuckCount = -1;   // 0x118
	float m_stuckPush = 0;   // 0x11c
	std::vector<Contact> m_contacts;
};

// The heightmap as the ground contact sees it (HeightmapCluster slots
// 0x68 and 0x80).
struct Ground {
	std::function<float(float x, float z)> height;
	std::function<float(float x, float z, Vec3& normal)> heightAndNormal;
	// The terrain's physics material under a point (the material map,
	// HeightmapCluster slot 0x80 / the ray 0x8c); empty: material 0.
	std::function<uint32_t(float x, float z)> material;
	// The water's height (HeightmapCluster slot 0x98 -> the heightmap's
	// slot 0xe4: the sea level, heightmapcluster.setSeaWaterLevel, -10000
	// without one), for buoyancy and swimming; empty: none.
	std::function<float(float x, float z)> waterLevel;
	// First terrain face hit, if a heightmap segment query is available.
	std::function<bool(const Vec3& from, const Vec3& to, float& fraction, Vec3& point, Vec3& normal)> raycast;
};

// The shares of a contact between two objects' nodes (0x006b6cc0, called
// by the mobile mesh physics 0x006bb050 for each contact it finds between
// A's and B's meshes). `velocityA` / `velocityB` scale the contact's
// relative point velocity for A's and B's responses, `depthA` / `depthB`
// its depth; a share of 0 adds no contact. The node's side:
struct ShareNode {
	float mass = 1;          // slot 0x114 (+0x54: the template's mass)
	bool majorActor = false; // slot 0x1c4 (+0x24a: the template's isMajorActor)
	bool asleep = false;     // slots 0x14c / 0x158: its sleep counter (+0x68) run out
};
struct MassShares {
	float velocityA = 0, velocityB = 0;
	float depthA = 0, depthB = 0;
	bool wakeA = false, wakeB = false; // slot 0x160: the counter set back (woken)
};
namespace tuning {
constexpr float kMassShareLimit = 0.05f;       // *0x00a84240 (0x008ed5f0): the shares kept within 0.05..0.95
constexpr float kWakeMomentum = 1.0f;          // *0x00a84248 (0x008ed530)
constexpr float kHardContactSpeed = 10.0f;     // *0x00a84278 (0x008ed610): faster, the depths split 0.5 / -0.5
} // namespace tuning
// `approach` is the relative velocity along the contact's normal (negative
// closing), `particle` whether A or B is a Particle (template class
// 0x947b: no limit on the shares), `fixedA` / `fixedB` whether the object's
// response is the non-mobile one (0xc430: static objects).
MassShares massShares(const ShareNode& a, const ShareNode& b, float approach, bool particle, bool fixedA, bool fixedB);

// The broad phase's tests before two objects' meshes are tested
// (0x006dc7b0): a sphere against a box (0x006aecc0: the sphere's centre in
// the box's frame within the box grown by the radius on each axis), and two
// boxes (0x006aef70: the separating axis test of two oriented boxes). Boxes
// are given in their object's space with its rotation and position.
bool sphereTouchesBox(const Vec3& center, float radius, const Vec3& low, const Vec3& high, const Mat3& rotation,
	const Vec3& position);
bool boxesOverlap(const Vec3& lowA, const Vec3& highA, const Mat3& rotationA, const Vec3& positionA, const Vec3& lowB,
	const Vec3& highB, const Mat3& rotationB, const Vec3& positionB);

// Sleeping (PhysicsNode.Basic, 0x006c9060 and slots 0x14c-0x160). The
// counter (+0x68) is set to 30 (*0x00a84adc, +0x64) when the node wakes
// (slot 0x160; the constructors wake it) and counts down a tick at a time
// while the node is still: the mean of its last three position changes
// over the tick (+0x1c0, a ring at +0x1cc) under 0.5 m/s (*0x00a84b68, the
// sum's square against 0.25 x 9) and of its last five angular velocities
// (+0x174, a ring at +0x180) under 0.5 rad/s (*0x00a84b6c, against 0.25 x
// 25); either over wakes it. Asleep (slot 0x14c) below 1: the node neither
// steps, nor feels gravity, drag or contacts (the dispatch 0x006dd0b0 skips
// it), and its motion is zeroed each tick (slot 0x148 -> 0x006c6080).
// Putting it to sleep (slot 0x150, 0x006c6de0) clears the history.
struct SleepState {
	static constexpr int kReset = 30;          // *0x00a84adc
	static constexpr float kLinear = 0.5f;     // *0x00a84b68
	static constexpr float kAngular = 0.5f;    // *0x00a84b6c
	int counter = kReset;                      // +0x68
	bool sampled = false;                      // +0x164
	Vec3 lastPosition;                         // +0x168
	std::array<Vec3, 3> linear {};             // +0x1cc, index +0x1f0
	Vec3 linearSum;                            // +0x1c0
	int linearIndex = 0;
	std::array<Vec3, 5> angular {};            // +0x180, index +0x1bc
	Vec3 angularSum;                           // +0x174
	int angularIndex = 0;

	bool asleep() const { return counter < 1; }
	// Slot 0x160: true when it was asleep.
	bool wake()
	{
		const bool was = asleep();
		counter = kReset;
		return was;
	}
	// Slot 0x150.
	void sleep() { *this = SleepState {}; counter = 0; }
	// The tick's test (0x006c9060's start): the position now and the
	// angular velocity; true when it woke the node.
	bool sample(const Vec3& position, const Vec3& angularVelocity, float seconds);
};

// Drag of a PhysicsNode.Basic with drag above 0 (in 0x006c9060): the
// vehicle LOD's box (size) gives the areas of its faces times 0.785
// (*0x993a7c) and dragModifier per body axis, and the drag is 25 times
// (0x993410) as strong in water by the part of the box's height under it
// (`submerged`, the node's +0x5c, 0..1 m). Linear (0x006c7e00): along each
// body axis, drag / mass x |v| x the area across it, at most the velocity's
// own component each way in a tick, as a force at the position (slot 0xa4);
// angular (0x006c8110): the same of the angular velocity with the sums of
// two areas (the third row reusing the second's), into the torque. Wind
// (PhysicsSystem slot 0x24) is 0.
void applyDrag(RigidBody& body, float drag, float mass, const Vec3& dragModifier, const Vec3& boxSize, float submerged);

// Buoyancy (the end of the ground pass 0x006b9260): the vehicle LOD's
// lowest point under the water's level makes the node `submerged` (its
// depth, at most 1); a root with floaterMod pushes up by
// -(gravity x gravityModifier) x floaterMod x the largest weight of the
// box's corners under the water (each the sum over the body's axes of
// |axis.y| x min(depth / the box's size along it, 1)), at the corners'
// weighted mean (slot 0xa4). `entered`: it was dry before (the splash's
// collision event). Returns the new depth.
float applyBuoyancy(RigidBody& body, const Vec3& boxMin, const Vec3& boxMax, const std::vector<Vec3>& points,
	float waterLevel, float floaterMod, float gravity, float submerged, bool root, bool* entered = nullptr);

// The point node types (PhysicsNode.Point, vtable 0x00993418, tick
// 0x006c6170 / step 0x006c57a0; PhysicsNode.RotationalPoint, vtable
// 0x00993610, tick 0x006c6b20 with the angular step 0x006c6860), made by
// physicsType Point (1) and RotationalPoint (2) with hasMobilePhysics
// (0x005f6ba0): shipped, the projectiles (Point), grenades, mines and
// debris particles (RotationalPoint). No damping, no sleep test. In water
// (drag above 0) the drag of a sphere of 0.1 m (0x006c5730: drag / mass x
// 0.01 x -pi x m, m 25 times as much by min(10 x depth, 1)).
class PointBody {
public:
	Vec3 position;
	Mat3 rotation;          // RotationalPoint only
	Vec3 velocity;          // +0x20
	Vec3 averageVelocity;   // +0x44
	Vec3 acceleration;      // +0x2c
	Vec3 impulse;           // +0x38
	Vec3 angularVelocity;   // +0xb8
	Vec3 torque;            // +0xd0 (+0xe8 the second)
	float mass = 1;
	float drag = 0;
	float gravityModifier = 1;
	float submerged = 0;    // +0x5c
	bool rotational = false;

	void step(float seconds, float gravity = tuning::kGravity);
};

// Slot 0x28: the body's contact points (object space) against the ground.
// `touched` hears each contact added (the point's index, the world point,
// the point's velocity and the ground's normal): the collision events and
// the contact effects.
using GroundTouch = std::function<void(size_t index, const Vec3& point, const Vec3& velocity, const Vec3& normal)>;
// The contact's material, when set, instead of `material`: the original's
// ground pass (0x006b9260) hands the response's slot 0x2c (0x006ba4c0) the
// point's material and the terrain's under it, which looks up the pair's
// friction and the mean of their elasticities.
using GroundMaterial = std::function<ContactMaterial(size_t index, const Vec3& point)>;
void collideWithGround(RigidBody& body, ContactResponse& response, const std::vector<Vec3>& points,
	const Ground& ground, const ContactMaterial& material, const GroundTouch& touched = {},
	const GroundMaterial& materialAt = {});
// The same for a part of `root` (a mover part's slot 0x28, 0x006b9260 on
// the part): its points at the part's world frame (`rotation`, `position`),
// each contact's point velocity the root's, its offset from the part's
// origin (as the original records it, 0x00442760 with the part's slot
// 0x60); the solve applies it to the root. The root isn't lifted.
void collidePartWithGround(const RigidBody& root, ContactResponse& response, const std::vector<Vec3>& points,
	const Mat3& rotation, const Vec3& position, const Ground& ground, const ContactMaterial& material,
	const GroundTouch& touched = {}, const GroundMaterial& materialAt = {});

} // namespace dice::hfe::physics
