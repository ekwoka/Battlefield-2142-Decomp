#include "SoldierPhysics.h"

#include <algorithm>
#include <cmath>

namespace dice::hfe::physics {

namespace {

float flush(float v) { return std::fabs(v) < 1e-6f ? 0.0f : v; }
Vec3 flush(const Vec3& v) { return {flush(v.x), flush(v.y), flush(v.z)}; }

Vec3 project(const Vec3& v, const Vec3& axis)
{
	const float squared = lengthSquared(axis);
	return squared <= 1.1920929e-07f ? Vec3 {} : axis * (dot(v, axis) / squared);
}

// Shortens `v` to `limit`; true if it was longer (0x006b6fd0).
bool clampTo(Vec3& v, float limit)
{
	const float squared = lengthSquared(v);
	if (squared > limit * limit && squared > 0) {
		v = v * (limit / std::sqrt(squared));
		return true;
	}
	return false;
}

} // namespace

// 0x006c28c0 at `scale` (the points scaled towards the origin): each
// point at or under the ground pushes out along the normal and cancels the
// velocity into it. In the solve's passes (scale under 1) the depth counts
// double over the scale (*0x00a84794) and the water is left alone. Returns
// the deepest point's depth.
float SoldierBody::collideWithGround(const Ground& ground, float gravity, float scale)
{
	const float c = std::cos(yawDegrees * 3.14159265f / 180), s = std::sin(yawDegrees * 3.14159265f / 180);
	float lowest = 1e30f;
	float deepest = 0;
	for (int i = 0; i < 5; ++i) {
		const Vec3 p = soldier::kGroundPoints[i] * scale;
		const Vec3 world {position.x + p.x * c + p.z * s, position.y + p.y, position.z - p.x * s + p.z * c};
		lowest = std::min(lowest, world.y);
		Vec3 normal {0, 1, 0};
		const float height = ground.heightAndNormal(world.x, world.z, normal);
		float depth = world.y - height;
		if (depth > 0) {
			continue;
		}
		deepest = std::min(deepest, depth);
		if (scale < 1) {
			depth *= soldier::kSolvePush / scale;
		}
		// The collision event (object slot 0xac) over |v|^2 0.1 (*0x00a8477c).
		const uint32_t terrain = ground.material ? ground.material(world.x, world.z) : 0;
		if (onContact && lengthSquared(velocity) > soldier::kContactSpeed) {
			onContact({0, velocity, normal, {world.x, height, world.z}, material, terrain});
		}
		addContact(normal, normal.y * depth, velocity);
		touchMaterial(terrain);
		if (i == 0 && m_groundNormal.y < normal.y) {
			m_groundNormal = normal;
			m_onGround = true;
			groundVelocity = {};
		}
	}
	if (scale < 1) {
		return deepest;
	}
	// Water (0x6c2bf4-0x6c2dfb): the feet's depth under it; deeper than 0.3
	// the water lifts by gravity x gravityModifier x -depth^2 (under a metre)
	// or -depth (a metre on: level at a metre, the origin at the surface)
	// through the node's acceleration (slot 0xa4 -> 0x7c). Swimming from
	// 0.99 deep until under 0.9: the ground counts as flat with friction 1
	// and the velocity as the contacts', so the movement steers along the
	// surface.
	const float level = ground.waterLevel ? ground.waterLevel(position.x, position.z) : -10000.0f;
	const float d = lowest - level;
	if (d >= 0) {
		waterDepth = 0;
		m_swim = false;
		return deepest;
	}
	waterDepth = -d;
	if (waterDepth > soldier::kBuoyancyDepth) {
		const float k = waterDepth < 1.0f ? -std::min(d * d, 1.0f) : d;
		acceleration.y += gravity * gravityModifier * k;
	}
	if (waterDepth >= soldier::kSwimOn) {
		m_swim = true;
	} else if (waterDepth < soldier::kSwimOff) {
		m_swim = false;
	}
	if (m_swim) {
		m_groundNormal = {0, 1, 0};
		m_contactVelocity = velocity;
	}
	return deepest;
}

// 0x006c24b0's last part: with the soldier's material set, the friction
// from MaterialManager slot 0x88 (the pair's). Slot 0x80's mean elasticity
// isn't read by the movement; slot 0x84's mean resistance is (0x006c2349: a
// drag of -error x resistance through node slot 0xa4), not modelled here:
// 0.01 to 0.1 in the shipped materials, under 1 cm/s a tick.
void SoldierBody::touchMaterial(uint32_t other)
{
	if (material != 0 && frictionOf) {
		friction = frictionOf(material, other);
	}
}

void SoldierBody::touchSoldier()
{
	if (frictionOf) {
		friction = frictionOf(kSoldierContactMaterial, kSoldierContactMaterial);
	}
}

// 0x006c24b0: push out along the normal, stop motion into the surface.
// `relative`: the soldier's velocity relative to what it touches.
void SoldierBody::addContact(const Vec3& normal, float depth, const Vec3& relative)
{
	m_pushOut = combineAxes(m_pushOut, normal * -depth);
	m_cancel = combineAxes(m_cancel, project(-relative, normal));
	m_contactVelocity = flush((m_contactVelocity * static_cast<float>(m_contacts) + relative) *
		(1.0f / static_cast<float>(m_contacts + 1)));
	++m_contacts;
}

// A stack of spheres from the feet up (0x006c1b30: five while standing)
// against the static objects' meshes (0x006c3890, with 0x00a84ac4 set). The
// contacts are filtered before they count:
//   - a contact above half a spacing over the lowest sphere's centre with a
//     normal pointing up (y >= 0.95, 0x00a8471c) loses the normal's height,
//     and so does one below the top with a normal pointing down: the upper
//     spheres only push sideways off floors, and ceilings never press the
//     soldier into the ground;
//   - of the contacts below the lowest centre with an upward normal, within
//     a radius of it, the first counts and each nearer one after it is
//     dropped (0x006c4180, literally);
//   - a contact whose sphere centre lies behind the face (the normal points
//     from the centre to the contact) is dropped (0x00a846fc): a face seen
//     from behind does not push the soldier through it.
// Prone (one sphere at the feet) a floor contact (y > 0.95, *0x00a84788)
// pushes straight up. The stack sweeps from its last place when it moved
// over 0.9 of a radius in the tick (6.75 m/s).
float soldier::stanceHeight(int stance)
{
	if (stance == 1 || stance == 3) {
		return 1.4f; // *0x00a84798
	}
	return stance == 2 ? 0.8f : soldier::kHeight; // *0x00a84778
}

bool soldierFits(const CollisionWorld& world, const Vec3& origin, int stance, const Mat3& rotation, const Vec3& position, uint32_t ignore)
{
	int count = 5;
	float height = soldier::kHeight;
	if (stance == 1 || stance == 3) {
		count = 3;
		height = 1.4f; // *0x00a84798
	} else if (stance == 2) {
		count = 1;
		height = 0.8f; // *0x00a84778 (one sphere: no spacing)
	}
	const float spacing = count > 1 ? (height - 2 * soldier::kRadius) / static_cast<float>(count - 1) : 0.0f;
	std::vector<SphereContact> contacts;
	for (int i = 0; i < count; ++i) {
		// origin.y + i x spacing + (radius - *0x00a84768, 1)
		const Vec3 centre {origin.x, origin.y + spacing * static_cast<float>(i) + soldier::kRadius - 1.0f, origin.z};
		world.querySphere(rotation.untransform(centre - position), soldier::kRadius, contacts, ignore);
		if (!contacts.empty()) {
			return false;
		}
	}
	return true;
}

void SoldierBody::collideWithObjects(float seconds)
{
	float deepest = 0;
	if (world && !collideWithMesh(*world, nullptr, seconds, 1, true, deepest)) {
		return;
	}
	for (size_t i = 0; i < movers.size(); ++i) {
		const Mover& mover = movers[i];
		// 0x006c3890's start: a candidate holding the Titan's hull (its
		// slot 0xc4(5)) with the soldier inside it (0x006f2b00) becomes
		// the object the soldier stands in (+0x120, the node's slot 0xf0).
		if (mover.inside) {
			m_standingIn = static_cast<int>(i);
		}
		if (mover.mesh && !collideWithMesh(*mover.mesh, &mover, seconds, 1, true, deepest)) {
			return;
		}
	}
}

// Another soldier (0x006c2620; the pass with scale 1, the solve's passes
// with 0.999): when their heights overlap (each from its feet, a metre
// under the origin, to its stance's height) and their origins are within
// twice this soldier's radius x the scale across (x, z), each is pushed
// away from the other by the overlap with no velocity (0x006c24b0 twice,
// material 0x2f both sides: 0x006c2841..0x006c288a); 0.01 apart or nearer,
// along z. Each contact also sets both responses' friction (+0xd4, which
// the movement 0x006c2230 grips with) to the MaterialManager's of 0x2f
// against 0x2f (slot 0x88: Flare's 1), not the floor's: on a Titan's
// deck (veh_titan_armor, 5: 3.05 against Human_body) a soldier pressed
// into a crowd, whose zero-velocity contacts drag the mean contact
// velocity the grip compares with the wanted one towards 0, was otherwise
// thrown at 20 m/s and road-killed by the hull. The other's push waits
// in its response for its solve this tick; what comes after that solve is
// dropped by its next update (0x0058dc9b: slot 0x1c, 0x006c1ad0; moveNode).
// `pass`: only the soldiers whose pass is still to come.
void SoldierBody::collideWithSoldiers(float scale, bool pass)
{
	const float top = position.y - 1.0f + soldier::stanceHeight(stance);
	for (const Neighbour& neighbour : soldiers) {
		SoldierBody& other = *neighbour.body;
		// The first pass admits other soldiers even with overlapping masks
		// (0x006dce87). Solve tests the candidate's bit before type dispatch
		// (0x006c4b48), independently of the stamp and our own mask.
		if (pass ? neighbour.passed : (neighbour.body->collisionGroups & 0x10) != 0) {
			continue;
		}
		const float otherTop = other.position.y - 1.0f + soldier::stanceHeight(other.stance);
		if (position.y - 1.0f > otherTop || other.position.y - 1.0f > top) {
			continue;
		}
		Vec3 away {other.position.x - position.x, 0, other.position.z - position.z};
		const float reach = 2 * soldier::kRadius * scale;
		const float squared = lengthSquared(away);
		if (squared > reach * reach) {
			continue;
		}
		const float distance = std::sqrt(squared);
		away = distance >= 0.01f ? away * (1.0f / distance) : Vec3 {0, 0, 1};
		addContact(away, reach - distance, {});
		other.addContact(away * -1.0f, reach - distance, {});
		touchSoldier();
		other.touchSoldier();
	}
}

// One object (0x006c3890; slot 9 with scale 1 and the contacts' normals).
// The stack and the filters' heights are taken where the soldier was
// before the last integration (the node's saved matrix), less how the
// object itself moved the soldier's old point; a stack that moved over 0.9
// of a radius sweeps each sphere from its old centre (put back by 0.45 of
// a radius x the scale along the way) to its new one, otherwise each is
// tested where it is now. A moving object's mesh is tested in its own
// frame. False when a collision event vetoed (the loop ends).
// In the solve's passes (scale 0.999): the spheres are the scale's size,
// the floor and ceiling filter is off (*0x00a8479c 0), a contact counts
// double over the scale (*0x00a84794), with no velocity, no collision
// events and no standing on it; past the first three passes (`normals`
// false) each pushes back along the way the soldier came (the motion's
// direction turned round) by how far the sphere went past the face (the
// mesh query's second depth: the sweep's distance beyond the crossing,
// 0x006bd070 / 0x006be300; the depth itself when not swept).
bool SoldierBody::collideWithMesh(const CollisionWorld& mesh, const Mover* mover, float seconds, float scale,
	bool normals, float& deepest)
{
	int count = 5;
	float height = soldier::kHeight;
	if (stance == 1 || stance == 3) {
		count = 3;
		height = 1.4f; // *0x00a84798
	} else if (stance == 2) {
		count = 1;     // prone: one sphere at the feet
		height = 0.8f; // *0x00a84778
	}
	const float r = soldier::kRadius;
	const float spacing = count > 1 ? (height - 2 * r) / static_cast<float>(count - 1) : 0.0f;
	const Vec3 otherMotion = mover ? mover->pointVelocity(m_lastPosition) * seconds : Vec3 {};
	const Vec3 motion = position - m_lastPosition - otherMotion;
	const Vec3 previous = position - motion;
	const bool sweep = lengthSquared(motion) > (r * soldier::kSweepFactor) * (r * soldier::kSweepFactor);
	Vec3 way;
	if (sweep) {
		way = motion * (1.0f / std::sqrt(lengthSquared(motion)));
	}
	const Vec3 back = way * (r * soldier::kSweepFactor * scale * 0.5f);
	const float lowest = previous.y + r - 1.0f; // the origin is a metre above the feet
	const auto toMesh = [mover](const Vec3& p) { return mover ? mover->rotation.untransform(p - mover->position) : p; };
	std::vector<SphereContact> contacts;
	std::vector<Vec3> centres; // each contact's sphere, where it was
	for (int i = 0; i < count; ++i) {
		const Vec3 centre {previous.x, lowest + spacing * static_cast<float>(i), previous.z};
		const Vec3 start = centre - back;
		const Vec3 end = centre + motion;
		const size_t before = contacts.size();
		if (sweep) {
			mesh.sweepSphere(toMesh(start), toMesh(end), r * scale, contacts);
		} else {
			mesh.querySphere(toMesh(end), r * scale, contacts);
		}
		if (mover) {
			for (size_t k = before; k < contacts.size(); ++k) {
				contacts[k].point = mover->position + mover->rotation.transform(contacts[k].point);
				contacts[k].normal = mover->rotation.transform(contacts[k].normal);
			}
		}
		centres.resize(contacts.size(), centre);
	}
	// A moving object's response that ignores the soldier (0x006c3890 once
	// the faces are found, mesh responses 0xc42d): in the main pass when it
	// ignores this soldier (0x006b8da0), which keeps it ignoring
	// (0x006b8de0); in the solve's passes whenever its window is open
	// (0x006b6c30: any soldier).
	if (mover && !contacts.empty()) {
		if (scale < 1) {
			if (mover->ignoring) {
				return true;
			}
		} else if (mover->ignoresThis) {
			if (onIgnored) {
				onIgnored(mover->owner);
			}
			return true;
		}
	}
	const auto normalize = [](Vec3& v) { // 0x004481a0
		const float squared = lengthSquared(v);
		if (std::fabs(squared - 1.0f) >= 1.1920929e-07f) {
			v = std::fabs(squared) < 1.1920929e-07f ? Vec3 {} : v * (1.0f / std::sqrt(squared));
		}
	};
	const float upper = lowest + spacing * soldier::kUpperContact;
	const float top = lowest + spacing * static_cast<float>(count);
	for (SphereContact& contact : contacts) {
		if (scale < 1) {
			break; // *0x00a8479c: not in the passes
		}
		bool flattened = false;
		if (contact.point.y >= upper && contact.normal.y >= soldier::kFlatNormal) {
			contact.normal.y = 0;
			flattened = true;
		}
		if (contact.point.y <= top && contact.normal.y < -soldier::kFlatNormal) {
			contact.normal.y = 0;
			flattened = true;
		}
		if (flattened) {
			normalize(contact.normal);
		}
	}
	bool floorFound = false;
	float nearest = r;
	for (size_t i = 0; i < contacts.size(); ++i) {
		const SphereContact& contact = contacts[i];
		if (contact.point.y >= lowest || contact.normal.y <= 0) {
			continue;
		}
		const float distance = std::sqrt(lengthSquared(contact.point - Vec3 {previous.x, lowest, previous.z}));
		if (distance < nearest) {
			if (floorFound) {
				contacts[i].depth = 1;
			}
			floorFound = true;
			nearest = distance;
		}
	}
	Vec3 backward = motion * -1.0f; // the way back (0x004481a0 leaves a zero motion zero)
	normalize(backward);
	for (size_t i = 0; i < contacts.size(); ++i) {
		SphereContact& contact = contacts[i];
		if (contact.depth >= 0) {
			continue;
		}
		deepest = std::min(deepest, contact.depth);
		Vec3 normal = backward;
		float depth = contact.travel;
		if (normals) {
			normal = contact.normal;
			depth = contact.depth;
			// Prone, a floor counts as level (*0x00a84788, *0x00a84744).
			if (stance == 2 && normal.y > soldier::kFlatNormal) {
				normal = {0, 1, 0};
			}
			if (dot(contact.point - centres[i], normal) > 0) {
				continue;
			}
		}
		if (scale < 1) {
			if (mover && mover->pushed) {
				if (!mover->own && onPushObject) {
					onPushObject(mover->owner, contact.point, {}, normal, -depth * (soldier::kSolvePush / scale), material,
						contact.material);
				}
				continue;
			}
			addContact(normal, depth * (soldier::kSolvePush / scale), {});
			continue;
		}
		// The Titan carrying the soldier (slot 0xe4, its root against the
		// candidate's, 0x006f1d70) leaves its point velocity out: the
		// soldier's own velocity is relative to it already.
		// Any other mover is met in the world's frame: the soldier's velocity
		// is relative to the carry, so the carry is added back.
		const bool carrying = mover && m_carrierTicks > 0 && mover->owner == m_carrier;
		const Vec3 relative = mover && !carrying ? velocity + carriedVelocity() - mover->pointVelocity(contact.point) : velocity;
		if (lengthSquared(relative) > 0) {
			// 0x005ee2b0 between the two objects' events: the other's point
			// velocity x 2.5 when faster than 1 m/s relative (a static
			// object's is none).
			if (onPush && lengthSquared(relative) > 1) {
				onPush((mover ? mover->pointVelocity(contact.point) : Vec3 {}) * soldier::kPushScale);
			}
			if (onContact
				&& !onContact({mover ? mover->owner : 0, relative, normal, contact.point, material, contact.material, contact.staticNode})) {
				return false;
			}
		}
		if (mover && mover->pushed) {
			if (!mover->own && onPushObject) {
				onPushObject(mover->owner, contact.point, relative * -1.0f, normal, -depth, material, contact.material);
			}
			continue;
		}
		addContact(normal, depth, relative);
		touchMaterial(contact.material);
		// Something underfoot holds the soldier up like the ground.
		if (contact.point.y < lowest + soldier::kFloorTolerance && m_groundNormal.y < normal.y) {
			m_groundNormal = normal;
			m_onGround = true;
			groundVelocity = mover ? mover->pointVelocity(contact.point) : Vec3 {};
		}
	}
	return true;
}

// 0x006c48c0: the contacts so far push the soldier out; the velocity into
// them is cancelled (an impulse) once the soldier is free. Then the passes
// (at most eight, *0x00a84738): the objects (the static ones, the moving
// ones, the other soldiers) and the ground again at 0.999 of the size,
// each pass's contacts pushing out at once (the nested solve: its push
// only), until a pass finds none. Free: the impulse, then the run-over
// check (0x006c2e50). Still stuck after eight: squashed (node slot
// 0x148(0): no velocity, impulse or input; gravity only), standing on
// flat ground (+0xf9, the normal up, one contact at no speed), back where
// it was before the last integration (slot 0x48); a heavy object (over
// 100, awake) moving over 3 m/s against it with the crush 0.05 deep or
// more (the objects' contacts in every pass, the ground's past the third)
// throws it at that object's velocity x 2.5 (0x006c1db0 -> 0x005ee2b0)
// and kills it (1000, the object's owner credited). Then the server's
// segment test.
void SoldierBody::solve(float seconds, const Ground& ground, float gravity)
{
	position += m_pushOut;
	const Vec3 cancel = m_cancel;
	m_pushOut = {};
	m_cancel = {};
	m_squashed = false;
	const Vec3 savedVelocity = m_contactVelocity;
	const int savedContacts = m_contacts;
	float deepest = 0;
	bool heavy = false;
	uint32_t crusher = 0;
	Vec3 heavyVelocity;
	int pass = 0;
	for (; pass < soldier::kSolvePasses; ++pass) {
		m_contacts = 0;
		m_contactVelocity = {};
		const bool normals = pass < soldier::kNormalPasses;
		float depth = 0;
		if (world) {
			collideWithMesh(*world, nullptr, seconds, soldier::kSolveScale, normals, depth);
		}
		for (const Mover& mover : movers) {
			if (mover.mass > soldier::kHeavyMass && !mover.asleep) {
				heavy = true;
				heavyVelocity = mover.velocity;
				if (lengthSquared(mover.pointVelocity(position) - velocity) > soldier::kCrushSpeed * soldier::kCrushSpeed) {
					crusher = mover.owner;
				}
			}
			if (mover.mesh) {
				collideWithMesh(*mover.mesh, &mover, seconds, soldier::kSolveScale, normals, depth);
			}
		}
		collideWithSoldiers(soldier::kSolveScale, false);
		deepest = std::min(deepest, depth);
		const float groundDepth = collideWithGround(ground, gravity, soldier::kSolveScale);
		if (!normals) {
			deepest = std::min(deepest, groundDepth);
		}
		if (m_contacts == 0) {
			break;
		}
		position += m_pushOut;
		m_pushOut = {};
		m_cancel = {};
	}
	if (pass < soldier::kSolvePasses) {
		if (lengthSquared(cancel) > 0) {
			// The elasticity of the ground (0) plus one, times 0x00a8478c (1).
			impulse = flush(impulse + cancel * soldier::kCancelScale);
		}
		m_contactVelocity = savedVelocity;
		m_contacts = savedContacts;
		runOver();
	} else {
		m_squashed = true;
		velocity = {};
		impulse = {};
		acceleration = {0, gravity * gravityModifier, 0};
		m_inputAcceleration = {};
		m_inputs = 0;
		m_onGround = true;
		m_groundNormal = {0, 1, 0};
		m_contacts = 1;
		m_contactVelocity = {};
		position = m_lastPosition;
		if (heavy && crusher != 0 && deepest <= -soldier::kSquashDepth) {
			if (onPush) {
				onPush(heavyVelocity * soldier::kPushScale);
			}
			if (onCrushed) {
				onCrushed(crusher);
			}
		}
	}
	m_pushOut = {};
	m_cancel = {};
	segmentTest(seconds);
}

// 0x006c2e50: each heavy moving object (mass 100 or more, awake) whose
// soldier LOD comes within half a radius of a centre of the stance's
// spheres where the soldier is now, its point velocity there over 3 m/s
// from the soldier's, runs it over: 1000 damage, its owner credited. (The
// original spares an owner under 10 in mass of the Particle class, which
// the 100 already rules out.) With *0x00a84764 = 1 the soldier node's
// slot 0xd8 comes off the relative velocity too (0x00562920): the carry
// (0x006c56e0, the node's +0x90 while its ticks +0x9c run; see carry()).
void SoldierBody::runOver()
{
	if (!onCrushed) {
		return;
	}
	int count = 5;
	if (stance == 1 || stance == 3) {
		count = 3;
	} else if (stance == 2) {
		count = 1;
	}
	const float r = soldier::kRadius;
	const float height = soldier::stanceHeight(stance);
	const float spacing = count > 1 ? (height - 2 * r) / static_cast<float>(count - 1) : 0.0f;
	std::vector<SphereContact> contacts;
	for (const Mover& mover : movers) {
		if (!mover.mesh || mover.mass < soldier::kHeavyMass || mover.asleep) {
			continue;
		}
		// The team filter (0x006c2e50's start: the soldier's first
		// PlayerControlObject, itself, and its slot 0x9c): an object with
		// collisionGroups 0x10, or its team's bit, is passed.
		if ((mover.collisionGroups & 0x10) || (team == 1 && (mover.collisionGroups & 0x100))
			|| (team == 2 && (mover.collisionGroups & 0x200))) {
			continue;
		}
		for (int i = 0; i < count; ++i) {
			const Vec3 centre {position.x, position.y + spacing * static_cast<float>(i) + r - 1.0f, position.z};
			contacts.clear();
			mover.mesh->querySphere(mover.rotation.untransform(centre - mover.position), r * 0.5f, contacts);
			if (contacts.empty()) {
				continue;
			}
			const Vec3 carried = m_carryTicks > 0 ? m_carry : Vec3 {};
			if (lengthSquared(mover.pointVelocity(centre) - velocity - carried)
				> soldier::kCrushSpeed * soldier::kCrushSpeed) {
				onCrushed(mover.owner);
				return;
			}
		}
	}
}

bool SoldierBody::hasStanceClearance(int nextStance) const
{
	const float currentTop = stance == 2 ? 2 * soldier::kRadius : soldier::stanceHeight(stance);
	const float nextTop = nextStance == 2 ? 2 * soldier::kRadius : soldier::stanceHeight(nextStance);
	if (nextTop <= currentTop) {
		return true;
	}
	const Vec3 from = position + Vec3 {0, currentTop - soldier::kRadius - 1, 0};
	const Vec3 to = position + Vec3 {0, nextTop - soldier::kRadius - 1, 0};
	std::vector<SphereContact> contacts;
	if (world) {
		world->sweepSphere(from, to, soldier::kRadius * soldier::kSolveScale, contacts);
	}
	for (const Mover& mover : movers) {
		if (!contacts.empty()) {
			return false;
		}
		if (mover.mesh && !mover.ignoresThis) {
			mover.mesh->sweepSphere(mover.rotation.untransform(from - mover.position),
				mover.rotation.untransform(to - mover.position), soldier::kRadius * soldier::kSolveScale, contacts);
		}
	}
	return contacts.empty();
}

// The server's segment test (0x006c48c0's end, top-level solve only,
// game logic slot 0x144): the origin's way from before the last
// integration to now, less the object's own motion, crossing a face of a
// Titan's soldier LOD (slot 0xc4(2), mesh slot 0x58 with LOD 2) kills the
// soldier (1000, no one credited). Only the Titans: the object manager's
// query (slot 0x134 = 0x006feec0) returns the two teams' Titans
// (0x005628f0 -> 0x00561d50) whose radius holds the soldier, nothing
// else; the static world and other movers (a thrown medic pack) are never
// tested. While prone, trace the centre of the contact sphere: retail's
// fixed origin can cross a low overhang that the sphere clears.
void SoldierBody::segmentTest(float seconds)
{
	if (!server || !onCrushed) {
		return;
	}
	const Vec3 offset {0, stance == 2 ? soldier::kRadius - 1.0f : 0, 0};
	const Vec3 from = m_lastPosition + offset;
	const Vec3 way = position - m_lastPosition;
	SphereContact contact;
	for (const Mover& mover : movers) {
		if (!mover.titan || mover.part || !mover.mesh) {
			continue;
		}
		const Vec3 relative = way - mover.pointVelocity(mover.position) * seconds;
		if (lengthSquared(relative) > 0
			&& mover.mesh->segmentContact(from, from + relative, mover.rotation, mover.position, contact)) {
			onCrushed(0);
			return;
		}
	}
}

// 0x006c2230. Neither standing (+0xf9) nor swimming (+0xfa), it returns at
// once with +0xe0 set to 1 (the grip bit 0x40 off) and leaves the
// wanted velocity (+0xac, slot 0x84's) as it was: the Soldier doesn't ask
// for one in the air (0x00588420), so the one asked on the ground before
// is taken again on landing, not none (which would brake the soldier to
// a stop on the tick it lands: a step off a deck's seam a centimetre down
// cost a third of a walking soldier's speed).
void SoldierBody::move(float gravity)
{
	if (!m_onGround && !m_swim) {
		m_gripping = false;
		m_contactVelocity = {};
		m_contacts = 0;
		return;
	}
	const float ny = m_groundNormal.y;
	const float grip = ny * ny * ny * ny * ny * (m_swim ? 1.0f : friction);
	// How far the ground velocity is from the wanted one; gravity's tick is
	// part of the vertical error.
	Vec3 error = m_contactVelocity - m_desired;
	error.y += gravity / 30.0f;
	error = error - project(error, m_groundNormal);
	const Vec3 wanted = -error;
	Vec3 correction = wanted;
	// +0xe0 bit 0x40, the grip: without it the correction is at most the
	// static limit, and one within it takes hold; holding, up to the larger
	// limit (2.3568), and one past that loses it, cut to the static limit
	// (0x006b6fd0: true when it shortened the vector).
	if (!m_gripping) {
		if (!clampTo(correction, grip * soldier::kStaticGrip)) {
			m_gripping = true;
		}
	} else if (clampTo(correction, grip * soldier::kSlidingGrip)) {
		m_gripping = false;
		clampTo(correction, grip * soldier::kStaticGrip);
	}
	// Node slot 0xa8: averaged with other requests this tick.
	const Vec3 acceleration = correction * 30.0f;
	m_inputAcceleration = (m_inputAcceleration * static_cast<float>(m_inputs) + acceleration) *
		(1.0f / static_cast<float>(m_inputs + 1));
	++m_inputs;
	m_desired = {};
	m_contactVelocity = {};
	m_contacts = 0;
}

// Slot 0xdc (0x006c5df0): the carry for 40 ticks (*0x00a84ae4), at most
// 1500 m/s long (*0x00a84ae8, 0x005f1310).
void SoldierBody::setCarry(const Vec3& v)
{
	m_carry = v;
	m_carryTicks = soldier::kCarryTicks;
	clampTo(m_carry, soldier::kMaxCarry);
}

// The node's step 0x006ca660 before its integration. Standing in a Titan
// (+0x120's root a Titan, 0x00561d90): the Titan node's velocity (slot
// 0x58) becomes the carry (slot 0xdc) and the Titan the carrier (slot
// 0xe8, 0x006c6290: 40 ticks). Otherwise 0x006f23a0: the object manager's
// ray (DAT_00a85220 slot 0x68) from the soldier's origin 2 m down (prone,
// the pose +0x18c slot 0x3c = 2: from the soldier's radius less a metre
// under it, *0x00a68e34 through slot 0x6c, to the same end) past the
// soldier's own tree; an object found gives its root node's point velocity
// at the hit (slot 0xac) as the carry, and a Titan becomes the carrier.
// Nothing found leaves both running out. The rewrite's ray meets the
// moving objects' soldier LODs (the movers). Then +0x120 is cleared (slot
// 0xf0(0)).
void SoldierBody::carry()
{
	if (m_standingIn >= 0 && static_cast<size_t>(m_standingIn) < movers.size() && movers[m_standingIn].titan) {
		const Mover& titan = movers[m_standingIn];
		setCarry(titan.velocity);
		m_carrier = titan.owner;
		m_carrierTicks = soldier::kCarryTicks;
	} else {
		Vec3 from = position;
		float down = -soldier::kCarryRay;
		if (stance == 2) {
			from.y += soldier::kRadius - 1.0f;
			down -= soldier::kRadius - 1.0f;
		}
		const Vec3 to = from + Vec3 {0, down, 0};
		const Mover* found = nullptr;
		float nearest = 2;
		for (const Mover& mover : movers) {
			if (!mover.mesh) {
				continue;
			}
			CollisionWorld::Hit hit {};
			const Vec3 a = mover.rotation.untransform(from - mover.position);
			const Vec3 b = mover.rotation.untransform(to - mover.position);
			if (mover.mesh->raycast(a, b, hit) && hit.fraction < nearest) {
				nearest = hit.fraction;
				found = &mover;
			}
		}
		if (found) {
			setCarry(found->pointVelocity(from + (to - from) * nearest));
			if (found->titan) {
				m_carrier = found->owner;
				m_carrierTicks = soldier::kCarryTicks;
			}
		}
	}
	m_standingIn = -1;
}

void SoldierBody::integrate(float seconds)
{
	if (lengthSquared(acceleration) > 1e6f) {
		acceleration = acceleration * (1000.0f / std::sqrt(lengthSquared(acceleration)));
	}
	if (lengthSquared(m_inputAcceleration) > soldier::kMaxInputAcceleration * soldier::kMaxInputAcceleration) {
		m_inputAcceleration = {};
	}
	const auto addVelocity = [this](const Vec3& change) {
		velocity = flush(velocity + change);
		if (lengthSquared(velocity) > tuning::kMaxSpeed * tuning::kMaxSpeed) {
			velocity = velocity * (tuning::kMaxSpeed / std::sqrt(lengthSquared(velocity)));
		}
	};
	m_lastPosition = position; // slot 0x4c: the matrix before the step
	if (m_jumping) {
		// 0x0058a6d0: slot 0xc8 (no impulse), 0x78 (the acceleration) and
		// 0x5c (the velocity), all the jump's.
		m_jumping = false;
		impulse = {};
		velocity = {};
		addVelocity(m_jump);
		acceleration = m_jump;
	}
	addVelocity(impulse);
	const Vec3 previous = velocity;
	addVelocity((m_inputAcceleration + acceleration) * seconds);
	float water = std::min(waterDepth, 1.0f);
	if (water > 0.05f && water < 0.5f) {
		water = 0.5f;
	}
	velocity = velocity * (water * soldier::kWaterDamping + (1.0f - water) * soldier::kLandDamping);
	// While a Titan carries the soldier (slot 0xe4's root a Titan), the
	// carry (slot 0xd8) joins the tick's mean velocity.
	m_carriedStep = carriedVelocity();
	const Vec3 average = flush((previous + velocity) * 0.5f) + m_carriedStep;
	position += average * seconds;
	if (m_carryTicks > 0) {
		--m_carryTicks;
	}
	if (m_carrierTicks > 0) {
		--m_carrierTicks;
	}
	acceleration = {};
	impulse = {};
	m_inputAcceleration = {};
	m_inputs = 0;
}

void SoldierBody::step(float seconds, const Ground& ground, float gravity)
{
	moveNode(seconds, gravity);
	pass(seconds, ground, gravity);
	settle(seconds, ground, gravity);
}

// The node advances with the previous response (0x004afbee).
void SoldierBody::moveNode(float seconds, float gravity)
{
	m_start = position;
	carry(); // 0x006ca660 reads +0x120 set by the previous tick's object pass
	integrate(seconds);
	acceleration.y += gravity * gravityModifier;
	// Every soldier's reset comes before any pass: a push given in another's
	// pass this tick is kept.
	m_pushOut = {};
	m_cancel = {};
	m_contactVelocity = {};
	m_contacts = 0;
	m_onGround = false;
	m_groundNormal = {0, 0.5f, 0}; // reset 0x006c1ad0, threshold set by 0x008edda0
	groundVelocity = {};
}

// The response's contacts (0x006dcce0: objects, soldiers; slot 0x28: the
// ground).
void SoldierBody::pass(float seconds, const Ground& ground, float gravity)
{
	collideWithObjects(seconds);
	collideWithSoldiers(1, true);
	collideWithGround(ground, gravity);
}

// The solve resolves this tick's position and the drive accumulates the
// impulse and input for the next node tick (0x006dd1b0's last loops).
void SoldierBody::settle(float seconds, const Ground& ground, float gravity)
{
	solve(seconds, ground, gravity);
	move(gravity);
	if (seconds > 0) {
		const Vec3 moved = (position - m_start) * (1.0f / seconds); // x 30 at the 1/30 s tick
		measuredVelocity = {flush(moved.x), flush(moved.y), flush(moved.z)};
	}
}

} // namespace dice::hfe::physics
