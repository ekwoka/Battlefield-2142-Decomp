// The mobile mesh physics between objects (BF2/Physics): the broad phase
// that pairs each moving object with the objects near it (0x006dc7b0) and
// the mobile mesh response's slot 9 (ResponsePhysics.Basic, vtable
// 0x00992cb8, 0x006bb050) that tests one object's vehicle-LOD mesh (A)
// against another's (B) and records the contacts in both responses.
//
// The broad phase, for a mover M and a candidate C (another object's part,
// not of M's tree; each pair once a frame: a candidate that was a mover
// this frame is left out):
//  - their origins within (|vM| + |vC|) * dt + rM + rC, r being the vehicle
//    LOD's radius (the mesh's slot 0x50: its box's farthest corner from the
//    origin);
//  - the smaller one's sphere (that radius plus the motion) touching the
//    other's LOD box (*0x00a8510c = 1, 0x006aecc0);
//  - when the motion is under both radii and both LODs have over 10
//    vertices (*0x00a85104), their boxes overlapping (*0x00a850f4 = 1,
//    0x006aef70);
//  - not both under 4 vertices;
//  - then by rM / rC: from 1/4 to 4 both ways (slot 9 with A = C, B = M,
//    then A = M, B = C); over 4, C into M, and M into C too when both are
//    mobile (else, with C a root and M with a type-4 LOD, M's third pass
//    alone into C); under 1/4, M into C (and with M a root and C with a
//    type-4 LOD, C's third pass alone into M).
//
// Slot 9 (A into B), in order:
//  - nothing unless A has a vehicle LOD and B the LOD A asks for;
//  - A's motion relative to B this tick, d = (vA - vB) * dt (the nodes'
//    average velocities, +0x44), and A's centre of mass a tick ago,
//    last = A's origin + R * com - d (`travel` below is d - R * com);
//  - the small-object pre-trace: a mobile A whose LOD radius is under 0.3
//    (0x00975eb8) traces from `last` to its origin through B's mesh; a
//    crossing moves A back along that way by how far it went past the face;
//  - the helicopter exit (B's root static, A a root PlayerControlObject
//    whose first Engine is a helicopter's, on the server): its origin from
//    where it was to where it is through B's mesh; a crossing destroys it
//    (1e10 damage, material 0x29a) and ends the pair;
//  - a static A with at most 20 vertices (*0x00a84258), no type-4 LOD and
//    under half B's radius is tested as one point: its origin's way from
//    `last` (a Ladder, class 40000, ends the pair instead);
//  - pass 0, A's vertices: a mobile A's from `last` to the vertex now, a
//    static A's from the vertex now less d (plus R * com) to the vertex
//    now; a part of under 4 vertices (wheels, springs, landing gear) probes
//    down instead (wheelProbes), and a static one so, nothing;
//  - pass 1, the edges (A a PlayerControlObject root, B's root static,
//    *0x00a84214 = 1): A's steep faces' edges through B's mesh from either
//    end, a push of 3 at the crossing;
//  - pass 2, the trunks (B a root; A with a type-4 LOD, or with a radius,
//    treeCollisionDiameter / 2, and then a trunk line up its LOD box);
//  - each crossing: the relative point velocity v = vA - vB at it (pass 2
//    needs v . n >= 0), the shares (0x006b6cc0, physics::massShares), then
//    A's response gets (point, v * share, n, depth * depth share) and B's
//    the same with its shares; materials: A's vertex's (the mesh's slot
//    0x44) and B's face's: friction from their cell, elasticity their mean
//    (0x006ba4c0).
//
// Each contact also calls both objects' collision events (object slot 0xac,
// collisionEvent: the game logic's collision damage), records a contact
// effect (0x006b75d0) and wakes sleeping nodes by the shares; pairs sharing
// a collisionGroups bit don't meet, and a team's PlayerControlObject
// passes its team's force fields. A wheel's probes go to the wheel's own
// response (Vehicle::touchObject). Sleeping nodes are no movers.
//
// The response's stuck push (+0x11c, ContactResponse::solve) scales both
// events' velocity (addMeshContact). Not modelled: a static's vertices
// into a wheel's three-vertex LOD.
#include "GameWorld.h"

#include "Physics/CollisionWorld.h"
#include "Physics/MaterialManager.h"
#include "World/ObjectTemplate.h"
#include "World/Object.h"

#include <algorithm>
#include <cstdio>
#include <cmath>
#include <cstdlib>

namespace dice::hfe::game {

using physics::Mat3;
using physics::Vec3;

namespace {

constexpr float kSmallObject = 0.3f;     // 0x00975eb8: the pre-trace under this LOD radius
constexpr size_t kOnePointVertices = 20; // *0x00a84258 (0x008ed770)
constexpr size_t kDetailedVertices = 10; // *0x00a85104 (0x00a84dd8)
constexpr float kEdgePush = 3.0f;        // *0x00a8423c (0x008ed730)
constexpr float kEdgeMinNormal = 0.1f;   // *0x00a84230 (0x008ed750)
constexpr float kStaticCell = 16.0f;     // the rewrite's grid of static parts
constexpr uint32_t kKillMaterial = 0x29a;          // the helicopter exit's material (instant kill)
constexpr float kEventSpeed = 0.1f;                // 0x00920bd8: the events over |v|^2 0.1
constexpr float kSoldierTerrainSpeed = 9.1f;       // *0x00a6a788 "soldier-terrain-speed-limit"
constexpr float kImpactSpeed = 4.0f;               // *0x00a6a790 "collision-impact-speed-limit"
constexpr float kSoldierImpactSpeed = 10.0f;       // *0x00a6a794 "soldier-impact-speed-limit"
constexpr float kSoldierImpactSpeedFaster = 3.0f;  // *0x00a6a778 "soldier-impact-speed-limit-2"
constexpr float kSoldierMass = 200.0f;             // 0x005a2ca0: a soldier counts as 200

float length(const Vec3& v) { return std::sqrt(physics::lengthSquared(v)); }

Vec3 normalised(const Vec3& v)
{
	const float l = length(v);
	return l > 1.1920929e-07f ? v * (1.0f / l) : Vec3 {};
}

int64_t gridKey(int x, int z)
{
	return static_cast<int64_t>((static_cast<uint64_t>(static_cast<uint32_t>(x)) << 32) | static_cast<uint32_t>(z));
}

// 0x006ae680: a half-ray from `start` along `direction` against a box
// (min, max in the frame of `rotation` at `position`): where it enters
// and the face's outward normal. False when it misses or starts inside.
bool rayEntersBox(const Vec3& start, const Vec3& direction, const Vec3& low, const Vec3& high, const Mat3& rotation,
	const Vec3& position, Vec3& point, Vec3& normal)
{
	const Vec3 s = rotation.untransform(start - position);
	const Vec3 d = rotation.untransform(direction);
	const float so[3] = {s.x, s.y, s.z}, dir[3] = {d.x, d.y, d.z};
	const float lo[3] = {low.x, low.y, low.z}, hi[3] = {high.x, high.y, high.z};
	if (so[0] >= lo[0] && so[0] <= hi[0] && so[1] >= lo[1] && so[1] <= hi[1] && so[2] >= lo[2] && so[2] <= hi[2]) {
		return false;
	}
	float enter = 0, leave = 1e30f;
	int axis = -1;
	float sign = 0;
	for (int k = 0; k < 3; ++k) {
		if (std::fabs(dir[k]) < 1e-12f) {
			if (so[k] < lo[k] || so[k] > hi[k]) {
				return false;
			}
			continue;
		}
		float t0 = (lo[k] - so[k]) / dir[k], t1 = (hi[k] - so[k]) / dir[k];
		float faceSign = -1;
		if (t0 > t1) {
			std::swap(t0, t1);
			faceSign = 1;
		}
		if (t0 > enter) {
			enter = t0;
			axis = k;
			sign = faceSign;
		}
		leave = std::min(leave, t1);
		if (enter > leave) {
			return false;
		}
	}
	if (axis < 0) {
		return false;
	}
	point = start + direction * enter;
	Vec3 local {};
	(axis == 0 ? local.x : axis == 1 ? local.y : local.z) = sign;
	normal = rotation.transform(local);
	return true;
}

} // namespace

GameWorld::MeshActor GameWorld::actorOf(Body& body) const
{
	MeshActor a;
	a.body = &body;
	a.points = &body.points;
	a.pointMaterials = &body.pointMaterials;
	a.edges = &body.edges;
	a.mesh = body.vehicleMesh.get();
	a.trunk = body.trunk.get();
	a.trunkFromTypeFour = body.trunkFromTypeFour;
	a.trunkRadius = body.trunkRadius;
	a.boxMin = body.boxMin;
	a.boxMax = body.boxMax;
	a.radius = body.radius;
	a.rotation = body.body.rotation;
	a.position = body.body.position;
	a.centerOfMass = body.body.centerOfMass;
	a.velocity = body.body.averageVelocity;
	a.controlObject = body.controlObject;
	a.helicopter = body.helicopterEngine;
	a.particle = body.particle;
	a.material = body.material;
	a.collisionGroups = body.collisionGroups;
	if (body.controlObject || body.commanderCrate) {
		if (const world::Object* object = m_objects.find(body.object)) {
			a.team = object->team();
		}
	}
	a.node = {body.mass, body.majorActor, asleep(body)};
	a.otherLod = body.otherCollisionLod;
	a.file = body.meshFile;
	a.materials = &body.meshMaterials;
	a.state = body.meshState;
	a.fixed = isCommanderUav(body.object);
	return a;
}

GameWorld::MeshActor GameWorld::actorOf(const StaticPart& part) const
{
	MeshActor a;
	a.part = &part;
	const MeshShape& shape = *part.shape;
	a.points = &shape.points;
	a.pointMaterials = &shape.pointMaterials;
	a.mesh = shape.hasVehicleLod ? shape.mesh.get() : nullptr;
	a.trunkFromTypeFour = shape.trunkFromTypeFour;
	a.trunk = shape.trunkFromTypeFour || part.trunkRadius > 0 ? shape.trunk.get() : nullptr;
	a.trunkRadius = part.trunkRadius;
	a.boxMin = shape.boxMin;
	a.boxMax = shape.boxMax;
	a.radius = shape.radius;
	a.rotation = part.rotation;
	a.position = part.position;
	a.fixed = true;
	a.ladder = part.ladder;
	a.material = part.material;
	a.collisionGroups = part.collisionGroups;
	// A static object's node: never a major actor here, and not awake
	// (0x006b6cc0 then leaves the whole push to the mobile one).
	a.node = {1, false, true};
	a.file = shape.file;
	a.materials = &shape.materials;
	a.geometry = shape.geometry;
	a.state = shape.state;
	return a;
}

// otherCollisionLod (the node's slot 0x1a4, below 0 meaning 1): slot 9
// (0x006bb050) tests A's vehicle-LOD vertices against B's faces at the LOD
// A asks for (slot 0x54(lod)), and only when B's mesh has that LOD (slot
// 0xc4(lod)); the broad phase (0x006dc7b0) takes the candidate's radius at
// it (slot 0x50(lod)) and skips a candidate without it. Shipped 2 (the
// soldiers' LOD) on the parachute, the deployables (the sentry gun, the
// portable shield, the stationary medic hub, the commander's supply crate,
// the spawn beacon) and the drones, 0 on C4, the sonar and the explosive
// shotgun round (projectiles here, not bodies). (With 0, a projectile A
// against a node whose slot 0x164 holds asks for 2 instead: not followed.)
const GameWorld::LodFaces* GameWorld::lodFaces(const physics::CollisionMeshFile& file,
	const std::vector<uint32_t>& materials, int lod, size_t geometry, size_t state)
{
	auto& faces = m_lodFaces[{&file, materials, lod, geometry, state}];
	if (faces) {
		return faces->mesh ? faces.get() : nullptr;
	}
	auto made = std::make_shared<LodFaces>();
	Vec3 low {1e9f, 1e9f, 1e9f}, high {-1e9f, -1e9f, -1e9f};
	bool any = false;
	if (geometry < file.geometries.size()) {
		for (const physics::CollisionSubGeometry& part : physics::collisionParts(file, geometry, state)) {
			if (const physics::CollisionLod* l = physics::collisionLodFor(file, part, static_cast<uint32_t>(lod))) {
				any = true;
				low = {std::min(low.x, l->boundsMin[0]), std::min(low.y, l->boundsMin[1]), std::min(low.z, l->boundsMin[2])};
				high = {std::max(high.x, l->boundsMax[0]), std::max(high.y, l->boundsMax[1]), std::max(high.z, l->boundsMax[2])};
			}
		}
	}
	if (any) {
		made->mesh = std::make_shared<physics::CollisionWorld>();
		made->mesh->addMesh(file, static_cast<physics::CollisionUser>(lod), {}, {}, 0, materials, geometry, state);
		made->boxMin = low;
		made->boxMax = high;
		made->radius = physics::boxRadius({low.x, low.y, low.z}, {high.x, high.y, high.z});
	}
	faces = std::move(made);
	return faces->mesh ? faces.get() : nullptr;
}

bool GameWorld::atLod(MeshActor& actor, int lod)
{
	if (lod == 1 || !actor.file || !actor.materials) {
		return true;
	}
	const LodFaces* faces = lodFaces(*actor.file, *actor.materials, lod, actor.geometry, actor.state);
	if (!faces) {
		return false;
	}
	actor.mesh = faces->mesh.get();
	actor.boxMin = faces->boxMin;
	actor.boxMax = faces->boxMax;
	actor.radius = faces->radius;
	return true;
}

// The mobile mesh physics of a tick: every body is a mover in turn
// (0x006dc7b0), against the static parts near it and the bodies after it,
// then its parts that are movers of their own (partsMove).
void GameWorld::collideBodies(float seconds)
{
	// A sleeping node is no mover (the dispatch 0x006dd0b0 skips it) but
	// stays a candidate for the others; its parts' nodes sleep with it
	// (0x006c9060: a part's node takes its root's counter, slots 0x158 /
	// 0x154).
	for (size_t i = 0; i < m_bodies.size(); ++i) {
		Body& body = m_bodies[i];
		body.rootSolvedBeforeWheels = false;
		if (!isCommanderUav(body.object) && !findDrone(body.object) && !isTitan(body.object) && !isRemoteTitan(body.object) && !body.fixed
			&& m_objects.find(body.object) && !asleep(body)) {
			collideMover(body, i, seconds);
			if (m_objects.find(body.object)) {
				partsMove(body, i, seconds);
			}
		}
	}
	m_retiredMeshes.clear();
}

void GameWorld::collideMover(Body& mover, size_t index, float seconds)
{
	if (!mover.vehicleMesh || mover.points.empty()) {
		groundPass(mover);
		return;
	}
	if (walker(mover)) {
		legsAgainstObjects(mover, seconds);
	}
	MeshActor m = actorOf(mover);
	const bool alive = collideCandidates(mover, index, m, CollisionPass::Root, seconds);
	groundPass(mover);
	if (!alive) {
		return;
	}
	if (mover.vehicle && !mover.vehicle->wheels().empty()) {
		// 0x006dd1b0 resolves the root before visiting its Spring children.
		// Probe from the corrected chassis position, with its push cleared.
		mover.inAir = mover.response.contacts().empty();
		mover.response.solve(mover.body, !m_predicting);
		mover.rootSolvedBeforeWheels = true;
		m = actorOf(mover);
		collideCandidates(mover, index, m, CollisionPass::Wheels, seconds);
	}
}

bool GameWorld::partMoves(const Body& body, const MeshActor& part) const
{
	return part.partMesh >= 0 && body.partMeshes[static_cast<size_t>(part.partMesh)].mover;
}

bool GameWorld::collideCandidates(Body& mover, size_t index, MeshActor& m, CollisionPass pass, float seconds)
{
	const bool mRoot = pass == CollisionPass::Root;
	const bool ownWheels = pass == CollisionPass::Wheels;
	// The motion's speeds are the roots' nodes' (slot 0x58; a part's node
	// has none of its own, 0x006c99a0).
	const float speedM = length(mover.body.velocity);
	// The pair's tests before slot 9 (0x006dc7b0), with the candidate at the
	// LOD the mover asks for (otherCollisionLod).
	const auto paired = [&](const MeshActor& asked, float speedC) {
		MeshActor c = asked;
		if (!atLod(c, m.otherLod)) {
			return false;
		}
		const float motion = (speedM + speedC) * seconds;
		const float reach = motion + m.radius + c.radius;
		if (physics::lengthSquared(c.position - m.position) > reach * reach) {
			return false;
		}
		if (c.radius <= m.radius) {
			if (!physics::sphereTouchesBox(c.position, motion + c.radius, m.boxMin, m.boxMax, m.rotation, m.position)) {
				return false;
			}
		} else if (!physics::sphereTouchesBox(m.position, motion + m.radius, c.boxMin, c.boxMax, c.rotation, c.position)) {
			return false;
		}
		if (motion < std::min(m.radius, c.radius) && m.points->size() > kDetailedVertices
			&& c.points->size() > kDetailedVertices
			&& !physics::boxesOverlap(m.boxMin, m.boxMax, m.rotation, m.position, c.boxMin, c.boxMax, c.rotation, c.position)) {
			return false;
		}
		// collisionGroups (response slot 0x50): pairs sharing a bit don't meet.
		if (m.collisionGroups & c.collisionGroups) {
			return false;
		}
		// The launcher a response ignores (+0xfc, until the tick +0xf8:
		// 0x006b8de0): a drop pod and its Titan or APC.
		if (c.body && ((mover.ignoreSet && mover.ignored == c.body->object && m_ticks <= mover.ignoreUntil)
						  || (c.body->ignoreSet && c.body->ignored == mover.object && m_ticks <= c.body->ignoreUntil))) {
			return false;
		}
		return m.points->size() >= 4 || c.points->size() >= 4;
	};
	// Slot 9 in the orders the radii choose; false when the mover was
	// destroyed (the helicopter exit).
	const auto collide = [&](MeshActor& c, bool cRoot) {
		const float ratio = c.radius > 0 ? m.radius / c.radius : 1e30f;
		// A candidate the pair destroys gets its wreck's meshes (wreckCollision): `c` then points at freed ones.
		const physics::CollisionWorld* was = c.body ? c.body->vehicleMesh.get() : nullptr;
		const auto wrecked = [&] { return c.body && c.body->vehicleMesh.get() != was; };
		const physics::CollisionWorld* own = mover.vehicleMesh.get();
		if (ratio >= 0.25f) {
			meshPair(c, m, seconds, false);
			if (mover.vehicleMesh.get() != own) {
				return false; // and the mover's likewise
			}
			if (wrecked()) {
				return true;
			}
			if (ratio <= 4.0f) {
				return meshPair(m, c, seconds, false);
			}
			if (!c.fixed) {
				return meshPair(m, c, seconds, false);
			}
			if (cRoot && m.trunkFromTypeFour) {
				meshPair(m, c, seconds, true);
			}
			return true;
		}
		const bool alive = meshPair(m, c, seconds, false);
		if (mRoot && c.trunkFromTypeFour && !wrecked()) {
			meshPair(c, m, seconds, true);
		}
		return alive;
	};

	// After a pair: the root's actor again (the small-object pre-trace may
	// have moved it); a part's stays as it was posed.
	const auto refresh = [&] {
		if (mRoot) {
			m = actorOf(mover);
		}
	};

	// The static parts near it.
	++m_staticStamp;
	float reachM = m.radius;
	if (ownWheels) {
		const auto& wheels = mover.vehicle->wheels();
		for (size_t w = 0; w < wheels.size(); ++w) {
			const float part = w < mover.wheelRadii.size() ? mover.wheelRadii[w] : wheels[w].radius;
			reachM = std::max(reachM, length(wheels[w].mount) + part + 2 * std::fabs(wheels[w].radius));
		}
	}
	reachM += speedM * seconds;
	const int x0 = static_cast<int>(std::floor((m.position.x - reachM) / kStaticCell));
	const int x1 = static_cast<int>(std::floor((m.position.x + reachM) / kStaticCell));
	const int z0 = static_cast<int>(std::floor((m.position.z - reachM) / kStaticCell));
	const int z1 = static_cast<int>(std::floor((m.position.z + reachM) / kStaticCell));
	for (int x = x0; x <= x1; ++x) {
		for (int z = z0; z <= z1; ++z) {
			const auto cell = m_staticGrid.find(gridKey(x, z));
			if (cell == m_staticGrid.end()) {
				continue;
			}
			for (const uint32_t i : cell->second) {
				StaticPart& part = m_staticParts[i];
				if (part.stamp == m_staticStamp) {
					continue;
				}
				part.stamp = m_staticStamp;
				MeshActor c = actorOf(part);
				if (!c.mesh) {
					continue;
				}
				if (!ownWheels && paired(c, 0)) {
					if (!collide(c, part.root)) {
						return false;
					}
					refresh(); // the pre-trace may have moved it
				}
				// Its wheels' parts as movers of their own (their probes).
				if (ownWheels) {
					wheelProbes(mover, c, seconds);
				}
			}
		}
	}
	if (m_predicting) {
		return true; // a LoneVehicle meets the static objects only
	}
	// The other bodies but those that were movers already (before it,
	// awake: their roots and their mover parts; 0x006dc7b0 leaves out a
	// candidate whose response's frame, slot 0x44, is this one's).
	std::vector<MeshActor> parts;
	for (size_t j = 0; j < m_bodies.size(); ++j) {
		Body& other = m_bodies[j];
		if (j == index || findDrone(other.object) || !m_objects.find(other.object)) {
			continue;
		}
		const bool moved = j < index && !asleep(other) && !isCommanderUav(other.object);
		// Its parts in their pose now (partActors), each a candidate with
		// a response of its own.
		partActors(other, parts);
		const physics::CollisionWorld* was = other.vehicleMesh.get();
		for (MeshActor& c : parts) {
			if (other.vehicleMesh.get() != was) {
				break; // destroyed by the pair before: its parts' actors are stale
			}
			if (moved && partMoves(other, c)) {
				continue;
			}
			if (!ownWheels && paired(c, length(other.body.velocity))) {
				if (!collide(c, false)) {
					return false;
				}
				refresh();
				if (other.vehicleMesh.get() != was) {
					break;
				}
			}
			if (ownWheels) {
				wheelProbes(mover, c, seconds);
			}
		}
		if (moved) {
			continue;
		}
		if (!other.vehicleMesh || other.points.empty()) {
			continue;
		}
		MeshActor c = actorOf(other);
		if (!ownWheels && paired(c, length(other.body.velocity))) {
			if (!collide(c, true)) {
				return false;
			}
			refresh();
		}
		if (other.vehicleMesh.get() == c.mesh) { // the pair may have wrecked the candidate
			if (ownWheels) {
				wheelProbes(mover, c, seconds);
			} else if (mRoot && !asleep(other)) {
				wheelProbes(other, m, seconds);
			}
		}
	}
	// The Titans' parts (their LODs, Titans.cpp: the one the mover's
	// otherCollisionLod asks for), each a candidate of its own with its
	// collisionGroups: the team forcefields (0x100 the
	// PAC Titan's, 0x200 the EU's) let their own team's vehicles through
	// (meshPair's team rule, 0x006bb050's start). A Titan is a major actor
	// moved by its sync alone: the vehicle takes the whole push and rides
	// along by the Titan's velocity.
	for (const Titan& titan : m_titans) {
		Body* tb = findBody(titan.object);
		if (!tb || tb == &mover || titan.vehicleParts.empty()) {
			continue;
		}
		for (const std::shared_ptr<const Titan::VehiclePart>& shared : titan.vehicleParts) {
			const Titan::VehiclePart& part = *shared;
			if (part.lod != m.otherLod) {
				continue; // the mover asks for this LOD of the others (atLod)
			}
			MeshActor c;
			c.body = tb;
			c.points = &part.points;
			c.pointMaterials = &part.pointMaterials;
			c.mesh = part.mesh.get();
			c.boxMin = part.boxMin;
			c.boxMax = part.boxMax;
			c.radius = part.radius;
			c.rotation = tb->body.rotation;
			c.position = tb->body.position;
			c.velocity = tb->body.velocity;
			c.controlObject = true;
			c.collisionGroups = part.groups;
			c.team = titan.team;
			c.node = {std::max(tb->mass, 1e6f), true, false};
			if (!ownWheels && paired(c, length(tb->body.velocity))) {
				if (!collide(c, true)) {
					return false;
				}
				refresh();
			}
			if (ownWheels) {
				wheelProbes(mover, c, seconds);
			}
		}
	}
	return true;
}

// The parts as movers of their own. A hasMobilePhysics part with a Mesh
// physicsType has a Basic node (0x005f6ba0) and a mobile response
// (0x005f6a60), in its root's chain (0x006c0090, built by 0x006c0030 from
// the children depth first). The dispatch (0x006dd1b0) runs the root's
// response and then each response down the chain (slot 0x5c) whose
// object's node is awake (slots 0x13c, 0x14c): its broad phase (0x006dc7b0
// with the part as param_3), its ground pass (slot 0x28, 0x006b9260), its
// solve (slot 0x30, 0x006ba7d0) and slot 0x34 (0x006b8230: a Spring's
// alone). How the part reaches its root:
//  - its node is never integrated: 0x006c9060 steps only the node that is
//    its own root's (slot 0x17c, 0x006c6d30: the root object's +0x50); any
//    other takes the root's sleep counter (slot 0x158 -> 0x154) and is
//    zeroed while asleep. Its velocity (slot 0x58, 0x006c99a0) is zero for
//    an object with a parent (+0x34), so the broad phase's motion and
//    slot 9's are the roots' nodes' (0x006dc7b0 piVar4, 0x006bb050
//    local_54 / local_5c);
//  - the broad phase gathers candidates only for a root (param_3 +0x34
//    is 0; the parts use the root's), skips the mover's own tree
//    (piVar14 == piVar16) and every response that was a mover this frame
//    (slot 0x44 against the frame), so each pair meets once;
//  - the ground pass puts the part's vehicle-LOD vertices where the part
//    is (its matrix, slot 0x78) and takes each contact's point velocity
//    from the root's node (slot 0xac); the contact's offset is from the
//    part's origin (0x00442760 with the part's slot 0x60); no buoyancy (the
//    root's alone, local_4c == local_48);
//  - the solve swaps in the root's node when its object isn't its root
//    (0x006ba7d0: param_2 = root's +0x50): the push out moves the root and
//    each contact's impulse turns it about its centre of mass (slot 0xd4,
//    0x006c8ca0) at the offset as recorded, from the part's origin.
// Shipped parts with a vehicle LOD of four vertices or more (the springs'
// three are the Vehicle's wheels): eu_tank's barrel base, eu_ifv's tracks,
// us_ag's engines and TAD base, as_hov_light's gunner gun and
// missile_silo_closed's console base; every other part has none and moves
// nothing. Not followed: a part whose origin goes under the heightmap is
// set onto it (the ground pass's start, the part's slot 0x64), and its
// node's water depth (slots 0x140 / 0x144).
void GameWorld::partsMove(Body& mover, size_t index, float seconds)
{
	if (mover.partMeshes.empty() || isTitan(mover.object)) {
		return;
	}
	std::vector<MeshActor> parts;
	partActors(mover, parts);
	for (MeshActor& m : parts) {
		if (!partMoves(mover, m)) {
			continue;
		}
		Body::PartMesh& part = mover.partMeshes[static_cast<size_t>(m.partMesh)];
		if (!collideCandidates(mover, index, m, CollisionPass::Part, seconds)) {
			return;
		}
		// The ground pass after the objects (0x006dd1b0; collisionGroups bit 0: none).
		if (!(part.collisionGroups & 1)) {
			Body& self = mover;
			const std::vector<uint32_t>& materials = *m.pointMaterials;
			const auto touched = [this, &self, &materials, &m](size_t i, const physics::Vec3& point,
									 const physics::Vec3& velocity, const physics::Vec3& normal) {
				const uint32_t own = i < materials.size() ? materials[i] : 0;
				const uint32_t terrain = m_ground.material ? m_ground.material(point.x, point.z) : 0;
				const float speed = physics::lengthSquared(velocity);
				if (self.handleCollisionSpeed < speed) {
					collisionEvent(self.object, 0, velocity, normal, point, own, terrain);
				}
				if (self.handleCollisionSpeed * self.handleCollisionSpeed <= speed) {
					recordContactEffect(self, own, terrain, velocity, point, normal);
				}
			};
			physics::collidePartWithGround(mover.body, part.response, *m.points, m.rotation, m.position, m_ground, {},
				touched, groundMaterial(materials));
		}
	}
}

// The parts' responses after the root's (the chain's order): a mover's
// solve moves the root (0x006ba7d0 with the root's node). A part without a
// mobile node is never dispatched (its static node sleeps, slot 0x14c), so
// what others recorded in its response goes nowhere.
void GameWorld::solveParts(Body& body)
{
	for (Body::PartMesh& part : body.partMeshes) {
		if (part.mover) {
			part.response.solve(body.body, !m_predicting);
		} else {
			part.response.clear();
		}
	}
}

// A walker's legs object as a mover of its own (0x006dc7b0 with it as
// param_3): it holds the MechLegs response (its template's slot 31,
// 0x0062dc20) and no collision mesh instance (MechLegs has no
// collisionPart), so the dispatch takes its radius as 5 (local_8's
// default), skips both box tests (they need the instance) and the
// vertex-count one, and finds its candidates by its origin: within
// (|vM| + |vC|) dt + 5 + rC (rC the candidate's LOD radius at the root's
// otherCollisionLod, slot 0x1a4). The radii's rule then calls its slot 9
// with the legs as A (legsSphere) unless 5 / rC is over 4: a candidate
// under 1.25 m is met only both ways mobile, and the legs have no node of
// their own. The hull is a mover apart (its Basic response, collideMover):
// on a deck the hull's vehicle LOD box (us_heavy_mech's, 1.9 m under its
// origin) stands over the deck's box, so tying the legs to the hull's
// pair tests met the deck only on the ticks the body had sunk far enough:
// every other tick, the walker never at rest.
void GameWorld::legsAgainstObjects(Body& mover, float seconds)
{
	physics::Mat3 frame;
	Vec3 origin;
	if (!mover.vehicle->legsFrame(mover.body, frame, origin)) {
		return;
	}
	constexpr float kLegsRadius = 5.0f; // 0x006dc7b0's local_8 without an instance
	MeshActor m = actorOf(mover);
	const float speedM = length(mover.body.velocity);
	const auto meet = [&](MeshActor& asked, float speedC) {
		MeshActor c = asked;
		if (!atLod(c, m.otherLod) || !c.mesh) {
			return;
		}
		const float reach = (speedM + speedC) * seconds + kLegsRadius + c.radius;
		if (physics::lengthSquared(c.position - origin) > reach * reach) {
			return;
		}
		if (kLegsRadius / std::max(c.radius, 1e-6f) > 4.0f) {
			return;
		}
		legsSphere(mover, m, c);
	};
	// The static parts near the legs.
	++m_staticStamp;
	const float reachM = kLegsRadius + speedM * seconds;
	const int x0 = static_cast<int>(std::floor((origin.x - reachM) / kStaticCell));
	const int x1 = static_cast<int>(std::floor((origin.x + reachM) / kStaticCell));
	const int z0 = static_cast<int>(std::floor((origin.z - reachM) / kStaticCell));
	const int z1 = static_cast<int>(std::floor((origin.z + reachM) / kStaticCell));
	for (int x = x0; x <= x1; ++x) {
		for (int z = z0; z <= z1; ++z) {
			const auto cell = m_staticGrid.find(gridKey(x, z));
			if (cell == m_staticGrid.end()) {
				continue;
			}
			for (const uint32_t i : cell->second) {
				StaticPart& part = m_staticParts[i];
				if (part.stamp == m_staticStamp) {
					continue;
				}
				part.stamp = m_staticStamp;
				MeshActor c = actorOf(part);
				meet(c, 0);
			}
		}
	}
	if (m_predicting) {
		return; // a LoneVehicle meets the static objects only
	}
	// The other bodies (each pair once: the legs are never a candidate,
	// their response being neither a soldier's nor a static's), their parts
	// and roots, and the Titans' parts.
	std::vector<MeshActor> parts;
	for (Body& other : m_bodies) {
		if (&other == &mover || findDrone(other.object) || !m_objects.find(other.object)) {
			continue;
		}
		partActors(other, parts);
		for (MeshActor& c : parts) {
			meet(c, length(other.body.velocity));
		}
		if (other.vehicleMesh && !other.points.empty()) {
			MeshActor c = actorOf(other);
			meet(c, length(other.body.velocity));
		}
	}
	for (const Titan& titan : m_titans) {
		Body* tb = findBody(titan.object);
		if (!tb || tb == &mover) {
			continue;
		}
		for (const std::shared_ptr<const Titan::VehiclePart>& shared : titan.vehicleParts) {
			const Titan::VehiclePart& part = *shared;
			if (part.lod != m.otherLod) {
				continue;
			}
			MeshActor c;
			c.body = tb;
			c.points = &part.points;
			c.pointMaterials = &part.pointMaterials;
			c.mesh = part.mesh.get();
			c.boxMin = part.boxMin;
			c.boxMax = part.boxMax;
			c.radius = part.radius;
			c.rotation = tb->body.rotation;
			c.position = tb->body.position;
			c.velocity = tb->body.velocity;
			c.controlObject = true;
			c.collisionGroups = part.groups;
			c.team = titan.team;
			c.node = {std::max(tb->mass, 1e6f), true, false};
			meet(c, length(tb->body.velocity));
		}
	}
}

// The MechLegs response's object pass (slot 0x24, 0x006cec60), for a pair
// the dispatch met: the legs' sphere (radius +0x14c, its centre length -
// radius under the legs' origin along their up) against B's mesh at its
// vehicle LOD (B's slot 0x60), unless B's response is a walker's too. Each
// contact (any normal: *0x00a84cec is -1) is pushed along the way from
// the contact to the legs' origin (*0x00a84cf0 = 1), its height times 10
// (*0x00a84cf4) when the contact lies stepHeight or more under the legs
// (length - stepHeight below the origin), (0, 1, 0) when that is nil; the
// legs' material is 4250 (*0x00a84d00), 4251 (*0x00a84d04) from a speed
// of 20 (*0x00a84d08). Then as the mesh pass's contacts (the events, the
// shares 0x006b6cc0, both responses: addMeshContact); the normal joins the
// drive's (+0x1b8) and a contact under the legs' half-radius line (its
// height under -(length - radius / 2)) is ground for the drive (+0x1c4,
// +0x21c). A soldier (0xc42d) would lose the normal's height; the
// rewrite's soldiers aren't bodies.
bool GameWorld::walker(const Body& body)
{
	return body.vehicle && body.vehicle->legs() && body.wreckTime < 0;
}

void GameWorld::legsSphere(Body& walker, MeshActor& a, MeshActor& b)
{
	if (!walker.vehicle || !b.mesh || walker.wreckTime >= 0) {
		return;
	}
	if (teamPasses(a, b) || teamPasses(b, a)) {
		return; // the legs pass friendly forcefields like the hull and wheels
	}
	if (b.body && b.body->vehicle && b.body->vehicle->legs()) {
		return; // another walker: its response is the legs' too
	}
	physics::Mat3 frame;
	Vec3 origin;
	if (!walker.vehicle->legsFrame(walker.body, frame, origin)) {
		return;
	}
	const Vehicle::Legs& legs = *walker.vehicle->legs();
	const Vec3 up = frame.rows[1];
	const Vec3 centre = origin - up * (legs.length - legs.radius);
	std::vector<physics::SphereContact> contacts;
	b.mesh->querySphere(b.rotation.untransform(centre - b.position), legs.radius, contacts);
	for (const physics::SphereContact& c : contacts) {
		const Vec3 point = b.rotation.transform(c.point) + b.position;
		const Vec3 faceNormal = b.rotation.transform(c.normal);
		const Vec3 offset = point - origin;
		Vec3 n = offset * -1.0f;
		if (legs.length - legs.stepHeight <= n.y) {
			n.y *= 10.0f;
		}
		const float l = length(n);
		n = l > 1.1920929e-07f ? n * (1.0f / l) : Vec3 {0, 1, 0};
		const Vec3 relative = a.pointVelocity(point) - b.pointVelocity(point);
		const uint32_t material = length(relative) >= 20.0f ? 4251u : 4250u;
		// The events, the other's side and the shares as the mesh pass's;
		// the legs' own contact into their response's list (+0x258,
		// 0x006ce680) at their velocity share, the push out (+0x1ac) the
		// whole depth along the normal (solveLegs).
		const physics::MassShares shares = addMeshContact(a, b, point, n, c.depth, material, c.material, false, false);
		if (shares.velocityA != 0) {
			physics::ContactMaterial contact;
			if (m_materials) {
				contact.elasticity = (m_materials->elasticity(material) + m_materials->elasticity(c.material)) * 0.5f;
			}
			contact.friction = 0; // the legs' solve has none
			walker.legsResponse.addContact(point - a.position, relative * shares.velocityA, n, c.depth, contact);
		}
		walker.vehicle->legsObjectContact(n, faceNormal, offset.y < -(legs.length - legs.radius * 0.5f));
	}
}

// The MechLegs object's update (0x00650e90) tests each foot twice: a
// metre's segment down through the heightmap from 1.7 m (*0x00a055f0) to
// its side and 2.3 m (*0x00a055f4) down (Vehicle::updateLegs), then a
// sphere of 0.5 m (*0x00a05600) round the point 1.7 m to the side and
// 2.3 + 1 - 0.5 m down, so over the same metre, against the objects the
// collision manager finds there (slot 0x44 with the filter 0x006f4b60,
// flags 0x1000100, the legs' object left out): each one's mesh instance
// (+0x4c) at its vehicle LOD (slot 0x60(1, ...)). Either sets the foot's
// counter to 10 (*0x00a055fc), so a walker standing on a bridge or a
// deck has its feet down and isn't pushed sideways as over a drop.
void GameWorld::feetOnObjects(Body& walker)
{
	physics::Mat3 frame;
	Vec3 origin;
	if (!walker.vehicle || !walker.vehicle->legsFrame(walker.body, frame, origin)) {
		return;
	}
	const Vec3 right = frame.rows[0], up = frame.rows[1];
	const float down = Vehicle::kFootDown + Vehicle::kFootProbe - Vehicle::kFootRadius;
	const Vec3 left = origin - right * Vehicle::kFootSide - up * down;
	const Vec3 rightFoot = origin + right * Vehicle::kFootSide - up * down;
	walker.vehicle->touchFeet(sphereTouchesObjects(walker, left, Vehicle::kFootRadius),
		sphereTouchesObjects(walker, rightFoot, Vehicle::kFootRadius));
}

bool GameWorld::sphereTouchesObjects(Body& self, const Vec3& centre, float radius)
{
	std::vector<physics::SphereContact> contacts;
	const auto touches = [&](const MeshActor& c) {
		if (!c.mesh || !c.points || c.points->empty()) {
			return false;
		}
		const float reach = radius + c.radius;
		if (physics::lengthSquared(c.position - centre) > reach * reach) {
			return false;
		}
		contacts.clear();
		c.mesh->querySphere(c.rotation.untransform(centre - c.position), radius, contacts);
		return !contacts.empty();
	};
	const int x0 = static_cast<int>(std::floor((centre.x - radius) / kStaticCell));
	const int x1 = static_cast<int>(std::floor((centre.x + radius) / kStaticCell));
	const int z0 = static_cast<int>(std::floor((centre.z - radius) / kStaticCell));
	const int z1 = static_cast<int>(std::floor((centre.z + radius) / kStaticCell));
	for (int x = x0; x <= x1; ++x) {
		for (int z = z0; z <= z1; ++z) {
			const auto cell = m_staticGrid.find(gridKey(x, z));
			if (cell == m_staticGrid.end()) {
				continue;
			}
			for (const uint32_t i : cell->second) {
				if (touches(actorOf(m_staticParts[i]))) {
					return true;
				}
			}
		}
	}
	std::vector<MeshActor> parts;
	for (Body& other : m_bodies) {
		if (&other == &self || findDrone(other.object) || !m_objects.find(other.object)) {
			continue;
		}
		if (other.vehicleMesh && touches(actorOf(other))) {
			return true;
		}
		const float reach = radius + other.partReach;
		if (other.partMeshes.empty() || physics::lengthSquared(other.body.position - centre) > reach * reach) {
			continue;
		}
		partActors(other, parts);
		for (const MeshActor& c : parts) {
			if (touches(c)) {
				return true;
			}
		}
	}
	return false;
}

// Slot 9 of the mobile mesh response (0x006bb050), A into B.
bool GameWorld::meshPair(MeshActor& a, MeshActor& b, float seconds, bool trunkOnly)
{
	if (!a.mesh || !b.mesh || a.points->empty()) {
		return true;
	}
	// A asks for B at its otherCollisionLod (0x006bb050's local_58).
	if (a.otherLod != 1) {
		MeshActor asked = b;
		if (!atLod(asked, a.otherLod)) {
			return true;
		}
		const int lod = std::exchange(a.otherLod, 1);
		const bool alive = meshPair(a, asked, seconds, trunkOnly);
		a.otherLod = lod;
		return alive;
	}
	// A team's PlayerControlObject passes the other's force fields and
	// doors (0x006bb050's start: interface 0xc4c5 slot 0x9c, team 1 against
	// collisionGroups 0x100, team 2 against 0x200; shipped: as_* 256, eu_* 512).
	// Native commander crates use the same team filter so a friendly
	// Titan shield does not destroy the arriving crate before touchdown.
	const auto passes = [](const MeshActor& actor, const MeshActor& other) {
		return (actor.team == 1 && (other.collisionGroups & 0x100)) || (actor.team == 2 && (other.collisionGroups & 0x200));
	};
	if (passes(a, b) || passes(b, a)) {
		return true;
	}
	const Vec3 motion = (a.velocity - b.velocity) * seconds;
	Vec3 travel = motion - a.rotation.transform(a.centerOfMass); // local_8c
	const Vec3 last = a.position - travel;                       // local_12c: the centre of mass a tick ago

	// The small-object pre-trace (0x6bb47f): its way back to where it is
	// stops at the first face crossed.
	// A part's would move the part (its object's slot 0x64): no shipped
	// part with a vehicle LOD is that small (the smallest, as_hov_light's
	// gunner gun and us_ag's TAD base, 0.64 m).
	if (a.body && a.partMesh < 0 && a.radius < kSmallObject) {
		physics::SphereContact hit;
		const Vec3 end = last + travel;
		if (b.mesh->segmentContact(last, end, b.rotation, b.position, hit)) {
			const Vec3 back = normalised(travel) * length(end - hit.point);
			travel = travel - back;
			a.body->body.position = a.body->body.position - back;
			a.position = a.body->body.position;
		}
	}

	// The helicopter exit, and whether the edge pass runs.
	bool edges = false;
	if (b.fixed && a.body && a.controlObject) {
		edges = true;
		if (a.helicopter && a.body->wreckTime < 0) {
			physics::SphereContact hit;
			if (b.mesh->segmentContact(a.body->lastPosition, a.position, b.rotation, b.position, hit)) {
				if (!m_predicting) {
					damage(a.body->object, 1e10f, 0x29a, 0x29a, -1);
				}
				return false;
			}
		}
	}

	// A small static's vertices as one point (local_25).
	bool onePoint = false;
	if (a.fixed && a.points->size() <= kOnePointVertices && !a.trunkFromTypeFour && a.radius < b.radius * 0.5f) {
		if (a.ladder) {
			return true;
		}
		onePoint = true;
	}

	std::vector<Vec3> turned; // the vertices turned by A's rotation (0x00a842d4)
	for (int pass = trunkOnly ? 2 : 0; pass < 3; ++pass) {
		if (pass == 0) {
			const std::vector<Vec3>& points = *a.points;
			for (size_t i = 0; i < points.size(); ++i) {
				const Vec3 v = a.rotation.transform(points[i]);
				turned.push_back(v);
				Vec3 start = last, along = travel;
				if (!onePoint) {
					if (a.fixed) {
						start = last + v;
					} else {
						along = v + travel;
					}
					if (points.size() < 4) {
						// A part of under 4 vertices probes down (as wheelProbes
						// does for the wheels): from its origin raised by h = |v0.y|
						// (and for i 1 and 2 by 0.1 more, 0.1 forward or back), 2h
						// down its up axis. A static one's way is then nothing
						// (local_8c zeroed, its start not along it).
						travel = {};
						if (a.fixed) {
							continue;
						}
						const float h = std::fabs(points[0].y);
						const Vec3 up = a.rotation.transform({0, 1, 0}), forward = a.rotation.transform({0, 0, 1});
						start = i == 0 ? a.position + up * h
									   : a.position + up * (h + 0.1f) + forward * (i == 1 ? 0.1f : -0.1f);
						along = up * (-2 * h);
					}
				}
				if (physics::lengthSquared(along) <= 1.1920929e-07f * 1.1920929e-07f) {
					continue;
				}
				physics::SphereContact hit;
				if (!b.mesh->segmentContact(start, start + along, b.rotation, b.position, hit)) {
					continue;
				}
				const uint32_t material = i < a.pointMaterials->size() ? (*a.pointMaterials)[i] : 0;
				addMeshContact(a, b, hit.point, hit.normal, hit.depth, material, hit.material, false);
			}
		} else if (pass == 1) {
			// The edges (a PlayerControlObject root against a static's root):
			// a push of 3 at the crossing (node slot 0xa0, 0x006c7b10).
			if (!edges || !a.edges || !a.body) {
				continue;
			}
			const Vec3 origin = b.rotation.untransform(a.position - b.position);
			for (const auto& edge : *a.edges) {
				if (edge[0] >= turned.size() || edge[1] >= turned.size()) {
					continue;
				}
				const Vec3 p0 = b.rotation.untransform(a.position + turned[edge[0]] - b.position);
				const Vec3 p1 = b.rotation.untransform(a.position + turned[edge[1]] - b.position);
				Vec3 point, normal;
				if (b.mesh->edgeContact(p0, p1, origin, kEdgeMinNormal, point, normal)) {
					point = b.position + b.rotation.transform(point);
					normal = b.rotation.transform(normal);
					a.body->body.addForce(point - a.body->body.position, normal * kEdgePush);
				}
			}
		} else {
			// The trunks: A's type-4 faces, or a trunk line, against B's box.
			const bool bRoot = b.body || (b.part && b.part->root);
			if (!bRoot || !a.trunk || (!a.trunkFromTypeFour && a.trunkRadius <= 0)) {
				continue;
			}
			float radius = a.trunkRadius;
			if (a.trunkFromTypeFour && radius < 0.01f) {
				radius = 0.3f;
			}
			const Vec3 c = b.position + b.rotation.transform(b.centerOfMass);
			const Vec3 up = b.rotation.transform({0, 1, 0});
			const Vec3 localC = a.rotation.untransform(c - a.position);
			const float reach = length(b.boxMax - b.boxMin) + length(travel) + radius + 1.0f;
			a.trunk->forEachFaceNear(localC, reach,
				[&](const Vec3& la, const Vec3& lb, const Vec3& lc, uint32_t material, uint32_t) {
					const Vec3 p0 = a.position + a.rotation.transform(la);
					const Vec3 v1 = a.position + a.rotation.transform(lb);
					const Vec3 v2 = a.position + a.rotation.transform(lc);
					const float s0 = physics::dot(p0 - c, up);
					Vec3 p1 = v1;
					float s1 = physics::dot(p1 - c, up);
					if ((s0 < 0) == (s1 < 0)) {
						p1 = v2;
						s1 = physics::dot(p1 - c, up);
						if ((s0 < 0) == (s1 < 0)) {
							return;
						}
					}
					const float t = s1 / (s1 - s0);
					const Vec3 x = p1 + (p0 - p1) * t;
					const Vec3 start = x - travel;
					const Vec3 towards = (c - start) + travel;
					Vec3 point, normal;
					if (!rayEntersBox(start, towards, b.boxMin, b.boxMax, b.rotation, b.position, point, normal)) {
						return;
					}
					normal.y = 0;
					const float l = length(normal);
					if (l < 1e-6f) {
						return;
					}
					normal = normal * (-1.0f / l);
					const float dist = physics::dot(normal, point - x);
					if (std::fabs(dist) > radius) {
						return;
					}
					addMeshContact(a, b, point, normal, radius - dist, material, b.material, true);
				});
		}
	}
	return true;
}

// The contact of a crossing (0x6bc764 on): the shares, then each side's
// response (slot 0x2c, 0x006ba4c0). Pass 2's `depth` is the push (r - dist,
// positive along the normal into B); the others' is <= 0 (how far the end
// lies behind B's face).
physics::MassShares GameWorld::addMeshContact(MeshActor& a, MeshActor& b, const Vec3& point, const Vec3& normal,
	float depth, uint32_t materialA, uint32_t materialB, bool trunkPass, bool toA)
{
	const auto responseOf = [](MeshActor& actor) -> physics::ContactResponse& {
		return actor.partMesh >= 0 ? actor.body->partMeshes[static_cast<size_t>(actor.partMesh)].response
								   : actor.body->response;
	};
	const Vec3 relative = a.pointVelocity(point) - b.pointVelocity(point);
	const float approach = physics::dot(relative, normal);
	if (trunkPass && approach < 0) {
		return {}; // pass 2: only when B comes towards A's trunk
	}
	// The collision events (0x6bc764 on): over |v|^2 0.1, or B's face of
	// material 0x29a, on both objects (their vetoes are never used in the
	// shipped game, see collisionEvent).
	const uint32_t objectA = a.body ? a.body->object : a.part ? a.part->object : 0;
	const uint32_t objectB = b.body ? b.body->object : b.part ? b.part->object : 0;
	const float speed = physics::lengthSquared(relative);
	if (speed > kEventSpeed || materialB == kKillMaterial) {
		// Both events' velocity x (1 + A's response's stuck push), which its
		// last solve set (0x6bc8b4 / 0x6bc8f6 read +0x11c of the mover's
		// response; ContactResponse::solve): a mover pushed out over 0.5 m
		// three solves running hits with many times its speed.
		const float stuck = a.body ? 1.0f + responseOf(a).stuckPush() : 1.0f;
		collisionEvent(objectA, objectB, relative * stuck, normal, point, materialA, materialB);
		collisionEvent(objectB, objectA, -relative * stuck, normal, point, materialB, materialA);
	}
	// The contact effect (0x6bcab2), past both nodes' handleCollisionSpeed:
	// in A's root's response if only A is mobile, B's if A is not, the
	// first's of two mobile ones.
	const float hcsA = a.body ? a.body->handleCollisionSpeed : 1.0f;
	const float hcsB = b.body ? b.body->handleCollisionSpeed : 1.0f;
	if (hcsA * hcsA <= speed && hcsB * hcsB <= speed) {
		Body* record = a.body && !b.body ? a.body : !a.body ? b.body : (a.body->object < b.body->object ? a.body : b.body);
		if (record) {
			recordContactEffect(*record, materialA, materialB, relative, point, normal);
		}
	}
	const physics::MassShares shares =
		physics::massShares(a.node, b.node, approach, a.particle || b.particle, a.fixed, b.fixed);
	const physics::ContactMaterial material = contactMaterial(materialA, materialB);
	if (shares.wakeA && a.body) {
		wake(*a.body);
	}
	if (shares.wakeB && b.body) {
		wake(*b.body);
	}
	// A lighter object on a heavier mobile one keeps it (+0xf4).
	if (a.body && b.body && a.body->mass < b.body->mass) {
		a.body->support = b.body->object;
	}
	// Each side's response: a part's own (the part's slot 0x2c; its solve
	// moves the root, solveParts), else the root's (responseOf).
	if (shares.velocityA != 0 && a.body && toA) {
		responseOf(a).addContact(point - a.position, relative * shares.velocityA, normal, depth * shares.depthA,
			material);
	}
	if (shares.velocityB != 0 && b.body) {
		responseOf(b).addContact(point - b.position, relative * shares.velocityB, normal, depth * shares.depthB,
			material);
	}
	return shares;
}

// A body's wheels as the parts they are in the original (a Spring each
// with a vehicle LOD of three vertices at one height: 73 shipped parts),
// movers against B of their own: their vertex pass probes down (0x6bbbaa:
// local_60 < 4). Per vertex i, from the part's origin P0 raised by h
// (|v0.y|: the wheel's radius) and, for i 1 and 2, by 0.1 more and 0.1
// forward or back, a segment 2h down along the part's up axis; a part
// 0.5 m or more to a side of the root (along the root's right axis) starts
// 0.5 m inwards and ends where it would have. Each crossing is a contact
// as in the vertex pass, here in the vehicle's response. The pair's tests
// with the wheel's own radius: the probe runs unless B is static and over
// four times smaller (then only B's vertices into the wheel's LOD, which
// isn't modelled).
void GameWorld::wheelProbes(Body& body, MeshActor& b, float seconds)
{
	if (!body.vehicle || !b.mesh) {
		return;
	}
	const Mat3& r = body.body.rotation;
	const Vec3 right = r.transform({1, 0, 0}), up = r.transform({0, 1, 0}), forward = r.transform({0, 0, 1});
	MeshActor a = actorOf(body);
	if (teamPasses(a, b) || teamPasses(b, a)) {
		return; // the wheel's probe is the mover of its own: it passes its team's fields as the hull does
	}
	const auto& wheels = body.vehicle->wheels();
	for (size_t w = 0; w < wheels.size(); ++w) {
		const Vehicle::Wheel& wheel = wheels[w];
		const float h = std::fabs(wheel.radius);
		// The part at its rest place: the Spring's step (0x006caef0) reads how
		// far the last solve pushed it, then puts it back at rest (slot 0xe8
		// with +0x260) before the collision passes run.
		const Vec3 p0 = body.body.position + r.transform(wheel.mount);
		const float partRadius = w < body.wheelRadii.size() ? body.wheelRadii[w] : h;
		const float motion = (length(body.body.velocity) + length(b.body ? b.body->body.velocity : Vec3 {})) * seconds;
		const float reach = motion + partRadius + b.radius;
		if (physics::lengthSquared(b.position - p0) > reach * reach || b.points->size() < 4) {
			continue;
		}
		if (b.radius > partRadius
			&& !physics::sphereTouchesBox(p0, motion + partRadius, b.boxMin, b.boxMax, b.rotation, b.position)) {
			continue;
		}
		if (b.fixed && b.radius > 0 && partRadius / b.radius > 4.0f) {
			continue;
		}
		const float side = physics::dot(p0 - body.body.position, right);
		for (int i = 0; i < 3; ++i) {
			// 0x006bb234: the root's rotation, whatever the wheel's own steering.
			Vec3 start = i == 0 ? p0 + up * h : p0 + up * (h + 0.1f) + forward * (i == 1 ? 0.1f : -0.1f);
			Vec3 along = up * (-2 * h);
			if (side <= -0.5f) {
				start = start + right * 0.5f;
				along = along - right * 0.5f;
			} else if (side >= 0.5f) {
				start = start - right * 0.5f;
				along = along + right * 0.5f;
			}
			physics::SphereContact hit;
			if (!b.mesh->segmentContact(start, start + along, b.rotation, b.position, hit)) {
				continue;
			}
			// The contact goes to the wheel's own response (its spring and
			// tyre, Vehicle::touchObject: as deep as its depth share puts it),
			// the mirror to B's. Its material, in the contact (and so its
			// friction cell, 0x006ba4c0) and both collision events, is the
			// probe's vertex's (0x6bc764: slot 0x44(1, i) of the wheel's mesh),
			// not the template's material (0 for the cars, whose cell against
			// a deck has damageMod 1): a FAV's tyre on a deck is Rubber 4550,
			// which takes no damage from it, and a hover tank's air cushion
			// 4351 veh_tank_hover, friction 0.2 multiplied (against 0.725, it
			// crawled along the bridges).
			const uint32_t own = w < body.wheelMaterials.size() ? body.wheelMaterials[w][static_cast<size_t>(i)] : body.material;
			const physics::MassShares shares =
				addMeshContact(a, b, hit.point, hit.normal, hit.depth, own, hit.material, false, false);
			if (shares.velocityA != 0) {
				const float grip = m_materials ? m_materials->friction(own, hit.material) : 0.8f;
				// The wheel's response (0x006ba4c0): its push-out, and the
				// root's as it stands now (contacts added later aren't in it);
				// the Spring's solve takes the difference (0x006ba7d0).
				const physics::Vec3 push = hit.normal * (-hit.depth * shares.depthA);
				// The recorded velocity turns about each root's origin (0x006c7540), not its centre of mass.
				const auto velocityAt = [&hit](const physics::RigidBody& root) {
					return root.velocity + physics::cross(root.angularVelocity, hit.point - root.position);
				};
				const physics::Vec3 slip = (velocityAt(body.body) - (b.body ? velocityAt(b.body->body) : Vec3 {})) * shares.velocityA;
				body.vehicle->touchObject(w, push, body.response.pushOut(), hit.normal, b.pointVelocity(hit.point), grip,
					hit.point - p0, slip);
			}
		}
	}
}

// A static object's parts leave the grid (a broken prop's physics,
// 0x00651c60's slot 0xd4 -> 0xc; a deleted object's, 0x006fdd90). They stay
// in the list, so a pass walking it now keeps them, until
// compactStaticParts.
void GameWorld::removeStaticParts(uint32_t object)
{
	bool any = false;
	for (StaticPart& part : m_staticParts) {
		if (part.object == object && !part.removed) {
			part.removed = true;
			++m_staticPartsRemoved;
			any = true;
		}
	}
	if (!any) {
		return;
	}
	for (auto it = m_staticGrid.begin(); it != m_staticGrid.end();) {
		std::vector<uint32_t>& indices = it->second;
		indices.erase(std::remove_if(indices.begin(), indices.end(), [&](uint32_t index) { return m_staticParts[index].removed; }),
			indices.end());
		it = indices.empty() ? m_staticGrid.erase(it) : std::next(it);
	}
}

void GameWorld::compactStaticParts()
{
	if (m_staticPartsRemoved == 0) {
		return;
	}
	m_staticPartsRemoved = 0;
	std::vector<uint32_t> moved(m_staticParts.size(), 0);
	uint32_t kept = 0;
	for (size_t i = 0; i < m_staticParts.size(); ++i) {
		if (!m_staticParts[i].removed) {
			moved[i] = kept;
			if (kept != i) {
				m_staticParts[kept] = std::move(m_staticParts[i]);
			}
			++kept;
		}
	}
	m_staticParts.resize(kept);
	for (auto& [key, indices] : m_staticGrid) {
		for (uint32_t& index : indices) {
			index = moved[index];
		}
	}
}

// The static objects' parts, each template of a static object's tree with
// a collision mesh, in a grid of 16 m cells by their sphere.
void GameWorld::addStaticPart(StaticPart part)
{
	const uint32_t index = static_cast<uint32_t>(m_staticParts.size());
	const float r = part.shape->radius;
	const int x0 = static_cast<int>(std::floor((part.position.x - r) / kStaticCell));
	const int x1 = static_cast<int>(std::floor((part.position.x + r) / kStaticCell));
	const int z0 = static_cast<int>(std::floor((part.position.z - r) / kStaticCell));
	const int z1 = static_cast<int>(std::floor((part.position.z + r) / kStaticCell));
	for (int x = x0; x <= x1; ++x) {
		for (int z = z0; z <= z1; ++z) {
			m_staticGrid[gridKey(x, z)].push_back(index);
		}
	}
	m_staticParts.push_back(std::move(part));
}

bool GameWorld::treeNear(const physics::Vec3& at, float radius) const
{
	const int x0 = static_cast<int>(std::floor((at.x - radius) / kStaticCell));
	const int x1 = static_cast<int>(std::floor((at.x + radius) / kStaticCell));
	const int z0 = static_cast<int>(std::floor((at.z - radius) / kStaticCell));
	const int z1 = static_cast<int>(std::floor((at.z + radius) / kStaticCell));
	for (int x = x0; x <= x1; ++x) {
		for (int z = z0; z <= z1; ++z) {
			const auto cell = m_staticGrid.find(gridKey(x, z));
			if (cell == m_staticGrid.end()) {
				continue;
			}
			for (const uint32_t i : cell->second) {
				const StaticPart& part = m_staticParts[i];
				if (part.removed || !part.shape || (!part.shape->trunkFromTypeFour && part.trunkRadius <= 0)) {
					continue;
				}
				const float dx = part.position.x - at.x, dz = part.position.z - at.z, r = radius + part.trunkRadius;
				if (dx * dx + dz * dz < r * r) {
					return true;
				}
			}
		}
	}
	return false;
}

bool GameWorld::staticOver(const physics::Vec3& at) const
{
	const auto cell = m_staticGrid.find(gridKey(static_cast<int>(std::floor(at.x / kStaticCell)), static_cast<int>(std::floor(at.z / kStaticCell))));
	if (cell == m_staticGrid.end()) {
		return false;
	}
	const physics::Vec3 from {at.x, at.y + 300, at.z}, to {at.x, at.y + 0.5f, at.z};
	for (const uint32_t i : cell->second) {
		const StaticPart& part = m_staticParts[i];
		if (part.removed || !part.shape || !part.shape->mesh) {
			continue;
		}
		physics::CollisionWorld::Hit hit {};
		if (part.shape->mesh->raycastShared(part.rotation.untransform(from - part.position), part.rotation.untransform(to - part.position), hit)) {
			return true;
		}
	}
	return false;
}

// A collision mesh's vehicle LOD in its object's space, shared by the
// objects that use it with the same materials.
std::shared_ptr<const GameWorld::MeshShape> GameWorld::meshShape(const physics::CollisionMeshFile& file,
	const std::vector<uint32_t>& materials, size_t geometry, size_t state)
{
	auto& shape = m_shapes[{&file, materials, geometry, state}];
	if (shape) {
		return shape;
	}
	auto made = std::make_shared<MeshShape>();
	made->file = &file;
	made->materials = materials;
	made->geometry = geometry;
	made->state = state;
	made->mesh = std::make_shared<physics::CollisionWorld>();
	made->mesh->addMesh(file, physics::CollisionUser::Vehicle, {}, {}, 0, materials, geometry, state);
	Vec3 low {1e9f, 1e9f, 1e9f}, high {-1e9f, -1e9f, -1e9f};
	if (geometry < file.geometries.size()) {
		for (const physics::CollisionSubGeometry& part : physics::collisionParts(file, geometry, state)) {
			if (physics::collisionLodFor(file, part, 4)) {
				made->trunkFromTypeFour = true;
			}
			const physics::CollisionLod* lod = physics::collisionLodFor(file, part, 1);
			if (!lod) {
				continue;
			}
			made->hasVehicleLod = true;
			for (size_t i = 0; i < lod->vertices.size(); ++i) {
				const auto& v = lod->vertices[i];
				made->points.push_back({v[0], v[1], v[2]});
				const uint16_t index = i < lod->vertexMaterials.size() ? lod->vertexMaterials[i] : 0;
				made->pointMaterials.push_back(index < materials.size() ? materials[index] : index);
			}
			low = {std::min(low.x, lod->boundsMin[0]), std::min(low.y, lod->boundsMin[1]), std::min(low.z, lod->boundsMin[2])};
			high = {std::max(high.x, lod->boundsMax[0]), std::max(high.y, lod->boundsMax[1]), std::max(high.z, lod->boundsMax[2])};
		}
	}
	if (made->hasVehicleLod) {
		made->boxMin = low;
		made->boxMax = high;
		made->radius = physics::boxRadius({low.x, low.y, low.z}, {high.x, high.y, high.z});
	}
	made->trunk = std::make_shared<physics::CollisionWorld>();
	if (made->trunkFromTypeFour) {
		made->trunk->addMesh(file, physics::CollisionUser::Tree, {}, {}, 0, materials, geometry, state);
	} else if (made->hasVehicleLod) {
		// The trunk line (0x6bc9xx: one face of three vertices) up the LOD
		// box's middle across x, at z 0: (cx, min y, 0), (cx, max y, 0),
		// (cx + 0.05, min y, 0); its material LOD 1's vertex 0's.
		const float cx = (low.x + high.x) * 0.5f;
		physics::CollisionLod lod;
		lod.collisionType = 4;
		lod.vertices = {{cx, low.y, 0}, {cx, high.y, 0}, {cx + 0.05f, low.y, 0}};
		lod.faces = {{{0, 1, 2}, 0}};
		physics::CollisionSubGeometry part;
		part.lods = {lod};
		physics::CollisionMeshFile line;
		line.version = 10;
		line.geometries.resize(1);
		line.geometries[0].subGeometries = {part};
		made->trunk->addMesh(line, physics::CollisionUser::Tree, {}, {}, 0,
			{made->pointMaterials.empty() ? 0u : made->pointMaterials[0]});
	}
	shape = std::move(made);
	return shape;
}

namespace {


float lengthOf(const Vec3& v) { return std::sqrt(physics::lengthSquared(v)); }

float number(const world::ObjectTemplate& t, const char* name, float fallback)
{
	const auto it = t.settings().find(name);
	return it == t.settings().end() ? fallback : static_cast<float>(std::atof(it->second.c_str()));
}

bool sameName(const std::string& a, const std::string& b)
{
	const world::CaseInsensitiveLess less;
	return !less(a, b) && !less(b, a);
}

} // namespace

void GameWorld::collisionEvent(uint32_t self, uint32_t other, const Vec3& velocity, const Vec3& normal,
	const Vec3& point, uint32_t ownMaterial, uint32_t otherMaterial, bool otherStaticNode)
{
	if (m_predicting) {
		return;
	}
	const world::Object* object = m_objects.find(self);
	const world::ObjectTemplate* t = object ? object->objectTemplate() : nullptr;
	if (!t) {
		return;
	}
	if (sameName(t->typeName(), "Parachute")) {
		parachuteCollision(self, other, normal, otherMaterial); // 0x005cf750 (Parachutes.cpp)
	}
	// A GenericProjectile's own event (slot 0xac, 0x005b4ff0) goes to its
	// collision component (0x005b5373, slot 0x28), never to the base: a
	// mesh round (the thrown hubs) takes no collision damage of its own.
	if (sameName(t->typeName(), "GenericProjectile")) {
		stickBody(self, other, normal, point, otherMaterial);
		return;
	}
	// SupplyObject (object vtable 0x0096ece0, slot 0xac 0x005d0790, server):
	// with hasMobilePhysics (template interface 0xc368 slot 0x34) each
	// contact marks it landed (+0x198) and goes to the commander's
	// 0x0043d9c0 (Commander.cpp). Then the base.
	if (sameName(t->typeName(), "SupplyObject") && number(*t, "hasMobilePhysics", 0) != 0) {
		supplyObjectContact(self, other);
	}
	// PlayerControlObject (0x005c72f0): the other's material 0x29a destroys
	// it (the server's damage, slot 0xe4 -> 0x004c0e40: 1e10, no attacker),
	// anything else the base. The Parachute's (0x005cf750: the pods) sees
	// to its landing and then chains to it. 0x29a is the helicopter exit's
	// and the Titans' force fields' vehicle LOD (eu_forcefield,
	// as_titan_forcefield, the vehicle bays' eu_forcefield_big and
	// as_titan_vb_shield: every face of it); the team rule lets a team's
	// own through, so an enemy pod or vehicle meeting a standing shield is
	// destroyed with its riders. The kill is the game logic's damage with 1e10 and
	// no materials (0x005c72f0 pushes 0 for both, no attacker): the material table's
	// damageMod(0x29a, 0x29a) is 0 and must not scale it. A shield wrecked at 61 per cent of its
	// Titan (destroyOnParentDamageLevel) has left the parts (Titans.cpp).
	if (otherMaterial == kKillMaterial
		&& (sameName(t->typeName(), "PlayerControlObject") || sameName(t->typeName(), "Parachute"))) {
		if (hitPoints(self) > 0) {
			loseHitPoints(self, 1e10f, -1);
		}
		return;
	}
	// The base (0x0063c9e0): the material's veto (slot 0x70) is never set in
	// the shipped game (0x006a10f0 returns 0); the first armour of the
	// object (its own here) remembers the pair for a second (0x00653ef0:
	// by the other's material, the other object and its own material) and
	// only a new pair reaches the game logic.
	if (hitPoints(self) < 0) {
		return;
	}
	std::vector<CollisionMemory>& memory = m_collisionMemory[self];
	for (const CollisionMemory& m : memory) {
		if (m.other == other && m.ownMaterial == ownMaterial && m.otherMaterial == otherMaterial
			&& m.otherStaticNode == otherStaticNode) {
			return;
		}
	}
	memory.push_back({other, ownMaterial, otherMaterial, 1.0f, otherStaticNode});
	// The server's slot 0x104 (0x004ba3f0) with the velocity turned round.
	if (other == 0) {
		groundCollisionDamage(self, -velocity, normal, point, otherMaterial, ownMaterial);
	} else {
		objectCollisionDamage(other, self, -velocity, normal, point, otherMaterial, ownMaterial, otherStaticNode);
	}
}

// The tests are stickProjectile's (the same component, 0x005e84fa on):
// a face within maxStickAngle, a known dry material, terrain or a static
// object (a mobile body only when it is a PlayerControlObject and the
// round sticks to vehicles). Stuck (0x005e8519..0x005e85ac): the frame
// turned so its up is the face's normal, the origin the box's depth
// below it over the face's plane (0x005e87d2), its physics stopped.
void GameWorld::stickBody(uint32_t self, uint32_t other, const Vec3& normal, const Vec3& point, uint32_t otherMaterial)
{
	world::Object* object = m_objects.find(self);
	Body* body = findBody(self);
	const ProjectileSettings* s = object ? projectileFor(object->objectTemplate()->name()) : nullptr;
	if (!body || body->fixed || !s || !s->sticky || soldierPlayer(other)) {
		return;
	}
	physics::RigidBody& r = body->body;
	Vec3 n = normalised(normal);
	if (physics::dot(n, r.position - point) < 0) {
		n = n * -1.0f; // the face's side the round is on
	}
	if (n.y < s->maxStickCos) {
		return;
	}
	if (m_materials && m_materials->materialCount() > 0) {
		const physics::Material* surface = m_materials->find(otherMaterial);
		if (!surface || surface->hasWaterPhysics) {
			return;
		}
	}
	const Body* hit = other ? findBody(other) : nullptr;
	if (hit) {
		const world::Object* root = m_objects.find(other);
		if (!s->stickToVehicles || !root || !root->objectTemplate()
			|| !sameName(root->objectTemplate()->typeName(), "PlayerControlObject")) {
			return;
		}
	} else if (other == 0 ? !s->stickToTerrain : !s->stickToStaticObjects) {
		return;
	}
	r.rotation = stuckFrame(r.rotation, n);
	r.position = r.position + n * (-body->boxMin.y - physics::dot(r.position - point, n));
	body->fixed = true; // shortcut: stuck on a vehicle stays where it met it, no ride (no shipped hub sticks to vehicles)
	r.velocity = r.averageVelocity = r.angularVelocity = {};
	object->setPosition({r.position.x, r.position.y, r.position.z});
	const Vec3 turn = r.rotation.yawPitchRoll();
	object->setRotation({turn.x, turn.y, turn.z});
}

physics::ContactMaterial GameWorld::contactMaterial(uint32_t first, uint32_t second) const
{
	physics::ContactMaterial material;
	if (m_materials) {
		material.friction = m_materials->friction(first, second);
		material.elasticity = (m_materials->elasticity(first) + m_materials->elasticity(second)) * 0.5f;
	}
	return material;
}

physics::GroundMaterial GameWorld::groundMaterial(const std::vector<uint32_t>& pointMaterials) const
{
	if (!m_materials) {
		return {};
	}
	return [this, &pointMaterials](size_t index, const physics::Vec3& point) {
		const uint32_t own = index < pointMaterials.size() ? pointMaterials[index] : 0;
		return contactMaterial(own, m_ground.material ? m_ground.material(point.x, point.z) : 0);
	};
}

// 0x005a3db0: the ground (or nothing) hurting `victim`: the material
// cell's damageMod (slot 0x64) x speed x speed x the angle (|cos| between
// the motion and the normal, at least armor.angleMod); a soldier only
// over 9.1 m/s, and then by the speed over 9.1. No one is credited. The
// impact's material effect and sound are index 0 of the ground/victim cell.
void GameWorld::groundCollisionDamage(uint32_t victim, const Vec3& velocity, const Vec3& normal, const Vec3& point,
	uint32_t groundMaterial, uint32_t victimMaterial)
{
	const world::Object* object = m_objects.find(victim);
	const world::ObjectTemplate* t = object ? object->objectTemplate() : nullptr;
	const float speed = lengthOf(velocity);
	if (!t || speed <= 0) {
		return;
	}
	const bool soldier = soldierPlayer(victim) != nullptr;
	if (soldier && speed < kSoldierTerrainSpeed) {
		return;
	}
	queueMaterialImpact(groundMaterial, victimMaterial, 0, point, normal);
	const float n = lengthOf(normal);
	float angle = n > 0 ? std::fabs(physics::dot(velocity, normal) / (speed * n)) : 1.0f;
	angle = std::max(angle, number(*t, "armor.angleMod", 0)); // armor template +0xf0
	const float mod = m_materials ? m_materials->damageMod(groundMaterial, victimMaterial) : 1.0f;
	const float amount = mod * (soldier ? speed - kSoldierTerrainSpeed : speed) * speed * angle;
	if (amount >= 0.1f) { // 0x004c0e40's least
		loseHitPoints(victim, amount, -1);
	}
}

// 0x005a4690: `attacker` running into `victim`. Soldiers deal none; a
// soldier victim is a road kill. Otherwise the speed over 4 m/s, squared,
// x cos^2 of the angle x the cell's damageMod x the mass factor (x the
// armour's +0xf4, 1, which nothing sets), credited to the attacker's
// driver (0x005a30b0).
void GameWorld::objectCollisionDamage(uint32_t attacker, uint32_t victim, const Vec3& velocity, const Vec3& normal,
	const Vec3& point, uint32_t attackerMaterial, uint32_t victimMaterial, bool attackerStaticNode)
{
	if (soldierPlayer(attacker)) {
		return;
	}
	if (Player* soldier = soldierPlayer(victim)) {
		// 0x005a43c0's tail (0x005a4605..0x005a4625): an attacker or victim with
		// the GenericProjectile interface (0x94c1) sends no damage, so a thrown
		// hub touching its thrower, or anyone, never road-kills (the impact
		// effect and sound before it still play).
		if (const world::Object* a = m_objects.find(attacker); a && a->objectTemplate()
			&& sameName(a->objectTemplate()->typeName(), "GenericProjectile")) {
			return;
		}
		// Retail's base handler (0x0063c4da -> 0x004ba3f0 -> 0x005a4690)
		// sends every object hitting a soldier to the road kill, whose only
		// speed comparison is its limit (0x005a43c0: 3 or 10 m/s). The
		// soldier's speed there is his node's slot 0x58 (0x006c99a0: +0x20,
		// his own motion; 0x006ca3b0 adds a carrying Titan's velocity only
		// into the step's +0x44), the Titan's the world's, so on a moving
		// Titan the 3 m/s limit catches a drop onto its decks (x3 for its
		// 1e6 mass). roadKill measures as retail does.
		// enhanced.softLanding (not retail): a soldier landing on or walking
		// into an object slower than he is (the world's speeds) is the
		// mover, and takes the ground rule (over 9.1 m/s, no mass factor).
		// The death material (the Titans' shields) stays the instant case.
		const Body* body = findBody(attacker);
		if (softLanding() && attackerMaterial != kKillMaterial && body
			&& physics::lengthSquared(body->body.velocity)
				< physics::lengthSquared(soldier->body.velocity + soldier->body.carriedVelocity())) { // the world's speed, carry included
			groundCollisionDamage(victim, velocity, normal, point, attackerMaterial, victimMaterial);
		} else {
			roadKill(attacker, *soldier, velocity, attackerMaterial, victimMaterial, attackerStaticNode);
		}
		return;
	}
	if (attacker == victim || hitPoints(victim) < 0) {
		return;
	}
	queueMaterialImpact(attackerMaterial, victimMaterial, 0, point, normal);
	const float speed = lengthOf(velocity);
	const float n = lengthOf(normal);
	const float angle = speed > 0 && n > 0 ? std::fabs(physics::dot(velocity, normal) / (speed * n)) : 0.0f;
	const float over = std::max(0.0f, speed - kImpactSpeed);
	const float mod = m_materials ? m_materials->damageMod(attackerMaterial, victimMaterial) : 1.0f;
	const float amount = mod * collisionMassFactor(attacker, victim) * over * over * angle * angle;
	if (amount >= 0.1f) {
		const int credit = collisionCredit(attacker, victim, velocity);
		keepShooter(victim, credit);
		loseHitPoints(victim, amount, credit);
	}
}

// 0x005a43c0: a soldier hit by an object. Under 10 m/s nothing (3 m/s when
// the object is mobile and faster than the soldier); then (speed - that) x
// speed x the mass factor (the soldier as 200), no material cell (unless
// 0x29a, then it and 1 for the speed term).
void GameWorld::roadKill(uint32_t attacker, Player& victim, const Vec3& velocity, uint32_t attackerMaterial,
	uint32_t victimMaterial, bool attackerStaticNode)
{
	const float speed = lengthOf(velocity);
	const bool instant = attackerMaterial == kKillMaterial;
	// The soldier's node velocity, relative to a carrying Titan as retail's
	// (0x006ca3b0); a fixed body is a static node (slot 0x164 false).
	const Body* body = findBody(attacker);
	// 0x005a43c0 and 0x005a2ca0 check the contact object's node. A
	// Static cargo-bay node borrows the Titan's transform for collision
	// but has the 10 m/s limit and a mass factor of 1.
	const float limit = !attackerStaticNode && body && !body->fixed
			&& physics::lengthSquared(victim.body.velocity) < physics::lengthSquared(body->body.velocity)
		? kSoldierImpactSpeedFaster
		: kSoldierImpactSpeed;
	if (speed < limit && !instant) {
		return;
	}
	const float term = instant ? 1.0f : (speed - limit) * speed;
	const float mod = instant && m_materials ? m_materials->damageMod(attackerMaterial, victimMaterial) : 1.0f;
	const float mass = attackerStaticNode ? 1.0f : collisionMassFactor(attacker, victim.object);
	float amount = mod * mass * term;
	if (amount >= 0.1f) {
		// Retail's damage dispatcher (0x004c0e40 -> 0x005b7290) scales
		// ordinary impacts by the vehicle's team, independently of kill credit.
		const world::Object* vehicle = !instant && body && body->vehicle ? m_objects.find(attacker) : nullptr;
		if (vehicle && victim.team > 0 && vehicle->team() == victim.team) {
			const float percent = m_friendlyFire.soldier;
			amount *= (percent < 1 ? 0.0f : std::min(percent, 100.0f)) * 0.01f;
		}
		if (amount > 0.0f) {
			loseHitPoints(victim.object, amount, collisionCredit(attacker, victim.object, velocity));
		}
	}
}

// 0x005a2ca0: clamp(attacker's mass / victim's, 0.3, 3) when both have a
// mobile node (slot 0x164: a fixed body's is the static node 0x993218),
// the soldier weighing 200; else, or for a victim's mass of 0 or less, 1.
float GameWorld::collisionMassFactor(uint32_t attacker, uint32_t victim) const
{
	const Body* a = const_cast<GameWorld*>(this)->findBody(attacker);
	if (!a || a->fixed) {
		return 1;
	}
	float victimMass = 0;
	if (soldierPlayer(victim)) {
		victimMass = kSoldierMass;
	} else if (const Body* b = const_cast<GameWorld*>(this)->findBody(victim); b && !b->fixed) {
		victimMass = b->mass;
	} else {
		return 1;
	}
	if (victimMass <= 0) {
		return 1;
	}
	return std::clamp(a->mass / victimMass, 0.3f, 3.0f);
}

// 0x005a30b0: the attacker's driver (its PlayerControlObject's player), or
// nobody when the victim is a teammate who ran into it faster.
int GameWorld::collisionCredit(uint32_t attacker, uint32_t victim, const Vec3& velocity) const
{
	const Body* a = const_cast<GameWorld*>(this)->findBody(attacker);
	if (!a || a->occupants.empty() || a->occupants[0] < 0) {
		return -1;
	}
	const Player* driver = findPlayer(a->occupants[0]);
	if (!driver) {
		return -1;
	}
	const Player* hit = soldierPlayer(victim);
	Vec3 victimVelocity;
	if (hit) {
		victimVelocity = hit->body.velocity;
	} else if (const Body* b = const_cast<GameWorld*>(this)->findBody(victim)) {
		if (!b->occupants.empty() && b->occupants[0] >= 0) {
			hit = findPlayer(b->occupants[0]);
		}
		victimVelocity = b->body.velocity;
	}
	if (hit && hit->team == driver->team) {
		const float l = lengthOf(velocity);
		const Vec3 way = l > 0 ? velocity * (1.0f / l) : Vec3 {};
		if (std::fabs(physics::dot(victimVelocity, way)) > std::fabs(physics::dot(a->body.velocity, way))) {
			return -1;
		}
	}
	return driver->id;
}

// 0x006b75d0: a response keeps one contact effect and one contact sound
// until it has played them and its timer has run out: the material pair's
// cell (or the first material against 0) with a sound (index 0) records
// the sound slot, one without the effect slot; a free slot takes a contact
// faster than the one it holds (in practice the first after a reset).
void GameWorld::recordContactEffect(Body& body, uint32_t first, uint32_t second, const Vec3& velocity,
	const Vec3& point, const Vec3& normal)
{
	if (!m_materials || m_predicting) {
		return;
	}
	const float strength = physics::lengthSquared(velocity);
	if (strength <= 0) {
		return;
	}
	std::string sound;
	for (const uint32_t other : {second, 0u}) {
		const physics::MaterialCell* cell = m_materials->cell(first, other);
		if (cell && !cell->soundTemplates.empty() && !cell->soundTemplates[0].empty()) {
			sound = cell->soundTemplates[0];
			break;
		}
	}
	Body::ContactEffect& slot = sound.empty() ? body.contactEffect : body.contactSound;
	if (slot.state != 0 || slot.strongest >= strength) {
		return;
	}
	slot.state = 1;
	slot.strongest = strength;
	slot.first = first;
	slot.second = second;
	slot.timer = m_contactRandom.unit() + 0.5f;
	slot.point = point;
	slot.normal = normal;
	slot.direction = velocity * (1.0f / std::sqrt(strength));
	slot.sound = sound;
}

// The end of the solve (0x006ba7d0): the effect (the cell's effect index
// 0, 0x006b8c40: at the point, its up the normal and its forward against
// the motion along the surface); the sound (but not for the tracks' and
// big wheels' materials, 61 webMat_Tracked and 67 webMat_wheelBig) 0.05
// out from the point, with the cell's effect. (As the original, playing
// the sound's effect marks the effect slot, not the sound's.)
void GameWorld::playContactEffects(Body& body)
{
	const auto effectOf = [this](uint32_t first, uint32_t second) -> const std::string* {
		for (const uint32_t other : {second, 0u}) {
			const physics::MaterialCell* cell = m_materials->cell(first, other);
			if (cell && !cell->effectTemplates.empty() && !cell->effectTemplates[0].empty()) {
				return &cell->effectTemplates[0];
			}
		}
		return nullptr;
	};
	const auto spawn = [this](const std::string& name, const Body::ContactEffect& e) {
		physics::Mat3 frame;
		if (std::fabs(physics::dot(e.normal, e.direction)) >= 0.0001f) {
			const Vec3 up = normalised(e.normal);
			const Vec3 right = normalised(physics::cross(e.direction, up));
			frame.rows = {right, up, physics::cross(right, up)};
		}
		m_effects.spawn(name, e.point, frame, effects::EffectManager::View::Any, &e.normal);
	};
	if (!m_materials) {
		return;
	}
	if (body.contactEffect.state == 1) {
		if (const std::string* effect = effectOf(body.contactEffect.first, body.contactEffect.second)) {
			spawn(*effect, body.contactEffect);
			body.contactEffect.state = 2;
		}
	}
	Body::ContactEffect& s = body.contactSound;
	if (s.state == 1 && s.first != 0x3d && s.first != 0x43) {
		if (!s.sound.empty()) {
			m_sounds.push_back({s.sound, s.point + s.normal * 0.05f});
			s.state = 2;
		}
		if (const std::string* effect = effectOf(s.first, s.second)) {
			spawn(*effect, s);
			body.contactEffect.state = 2;
		}
	}
}

// Response slot 0x9c (0x006b74e0, from the object's update): each slot's
// timer runs down, four times as fast while the response holds no
// contacts (between solves it never does); out, the slot is free again.
void GameWorld::coolContactEffects(Body& body, float seconds)
{
	for (Body::ContactEffect* slot : {&body.contactEffect, &body.contactSound}) {
		if (slot->timer > 0) {
			slot->timer -= seconds * (body.response.contacts().empty() ? 4.0f : 1.0f);
			if (slot->timer <= 0) {
				slot->state = 0;
				slot->strongest = 0;
			}
		}
	}
}

bool GameWorld::bodyAsleep(uint32_t object) const
{
	const Body* body = const_cast<GameWorld*>(this)->findBody(object);
	return body && asleep(*body);
}

bool GameWorld::bodyMotion(uint32_t object, physics::Vec3& position, physics::Vec3& velocity) const
{
	const Body* body = findBody(object);
	if (!body) {
		return false;
	}
	position = body->body.position;
	velocity = body->body.velocity;
	return true;
}

int GameWorld::seatNearestBot(uint32_t vehicle)
{
	const Body* body = findBody(vehicle);
	if (!body || !m_player) {
		return -1;
	}
	Player* best = nullptr;
	world::Object* bestSoldier = nullptr;
	float bestDistance = 0;
	for (const auto& p : m_players) {
		world::Object* soldier = p && p->ai && p->alive && p->vehicle == 0 && p->team == m_player->team ? m_objects.find(p->object) : nullptr;
		if (!soldier) {
			continue;
		}
		const physics::Vec3 at {soldier->position().x, soldier->position().y, soldier->position().z};
		const float d = physics::lengthSquared(at - body->body.position);
		if (!best || d < bestDistance) {
			best = p.get();
			bestSoldier = soldier;
			bestDistance = d;
		}
	}
	return best && enterOnSpawn(*best, *bestSoldier, body->body.position, 1e9f, vehicle) ? best->id : -1;
}

float GameWorld::bodySubmerged(uint32_t object) const
{
	const Body* body = const_cast<GameWorld*>(this)->findBody(object);
	return body ? body->submerged : 0.0f;
}

// Slot 0x150 (0x006c6de0): asleep, the history cleared, the motion gone.
void GameWorld::sleep(Body& body)
{
	body.sleep.sleep();
	physics::RigidBody& r = body.body;
	r.velocity = r.averageVelocity = r.acceleration = r.impulse = {};
	r.angularVelocity = r.torque = r.angularImpulse = {};
	r.frictionAcceleration = r.frictionTorque = {};
	r.frictionCount = 0;
}

// Slot 0x160 (0x006c5650): the counter back to 30; a sleeping
// PlayerControlObject root also wakes the objects round it (0x006bfad0:
// those a query of its radius, slot 0x90, finds; not major actors).
void GameWorld::wake(Body& body)
{
	if (!body.sleep.wake() || !body.controlObject) {
		return;
	}
	for (Body& other : m_bodies) {
		if (&other == &body || other.majorActor || !asleep(other)) {
			continue;
		}
		const float reach = body.radius + other.radius;
		if (physics::lengthSquared(other.body.position - body.body.position) <= reach * reach) {
			wake(other);
		}
	}
}

// The sleep test of the node's tick (0x006c9060): a still root counts
// down; asleep, its motion is zeroed (slot 0x148 -> 0x006c6080, gravity
// waiting in the acceleration), and it wakes when the heavier object it
// rests on (the response's +0xf4) is gone or awake.
void GameWorld::stepSleep(Body& body, float seconds)
{
	physics::RigidBody& r = body.body;
	if (body.sleep.counter >= 0) {
		body.sleep.sample(r.position, r.angularVelocity, seconds);
	}
	if (!asleep(body)) {
		return;
	}
	r.velocity = r.averageVelocity = r.acceleration = r.impulse = {};
	r.angularVelocity = r.torque = r.angularImpulse = {};
	r.frictionAcceleration = r.frictionTorque = {};
	r.frictionCount = 0;
	r.acceleration.y = physics::tuning::kGravity * r.gravityModifier;
	if (body.support != 0) {
		const Body* under = findBody(body.support);
		if (!under || !asleep(*under)) {
			body.support = 0;
			wake(body);
		}
	}
}


} // namespace dice::hfe::game
