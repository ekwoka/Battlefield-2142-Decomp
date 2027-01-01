#include "GameWorld.h"
#include "TickProf.h"
#include "KitUnlocks.h"

#include <unordered_set>
#include "Animation/FirstPerson.h"
#include "Animation/Ik.h"

#include "Physics/CollisionTemplateManager.h"
#include "Physics/MaterialManager.h"
#include "World/Object.h"
#include "World/ObjectTemplateManager.h"

#include <sstream>
#include <algorithm>
#include <functional>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace dice::hfe::game {

namespace {

// The ragdoll's script, with the soldiers' animations. Not determinable:
// what runs it. No string in BF2142.exe names it (the exe only names
// ragDollConstraints.inc, which 0x008a8650 writes the constraints to), and no
// .con, .inc, .tweak or .py file in the shipped archives includes it, so
// the loader is not in anything shipped that names the file.
constexpr const char* kRagDollScript = "Objects/Soldiers/Common/Animations/ragDollInit.con";
// The radius trigger's interval (weapon-detonationTriggerFreq, 0x008e7260:
// 0.25 s; read by 0x005e9f60).
constexpr float kDetonationTriggerFrequency = 0.25f;
// A soldier's box for the trigger's and the blast's pyramids (0x005e8aa0, 0x005a6370: the collision
// mesh's slot 0x54(1), its width +0x24 0x00561d30 and height +0x28
// 0x005a6350). Every soldier template names the built-in
// Soldier_CollisionMesh, which 0x006e4880 builds without a file: LOD 1 a
// copy of LOD 0 (0x006e1ea0), whose points span x and z +-0.4 and y -1..0.8
// about the physics origin, a metre over the feet.
constexpr float kSoldierBoxWidth = 0.8f;
constexpr float kSoldierBoxHeight = 1.8f;
constexpr uint32_t kWaterDeepMaterial = 1; // the water's terrain material (0x006b98d7's push 1)

float number(const world::ObjectTemplate& t, const char* name, float fallback)
{
	const auto it = t.settings().find(name);
	return it == t.settings().end() ? fallback : static_cast<float>(std::atof(it->second.c_str()));
}

int integer(const world::ObjectTemplate& t, const char* name, int fallback)
{
	const auto it = t.settings().find(name);
	return it == t.settings().end() ? fallback : std::atoi(it->second.c_str());
}

uint32_t unsignedInteger(const world::ObjectTemplate& t, const char* name, uint32_t fallback)
{
	const auto it = t.settings().find(name);
	if (it == t.settings().end()) return fallback;
	char* end = nullptr;
	const unsigned long long value = std::strtoull(it->second.c_str(), &end, 10);
	return end == it->second.c_str() || *end != '\0' || value > std::numeric_limits<uint32_t>::max()
		? fallback : static_cast<uint32_t>(value);
}

bool flag(const world::ObjectTemplate& t, const char* name, bool fallback)
{
	return integer(t, name, fallback ? 1 : 0) != 0;
}

float distance(const world::Vec3& a, const world::Vec3& b)
{
	const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
	return std::sqrt(dx * dx + dy * dy + dz * dz);
}

physics::Vec3 vectorOf(const world::ObjectTemplate& t, const char* name, physics::Vec3 fallback)
{
	const auto it = t.settings().find(name);
	if (it != t.settings().end()) {
		std::sscanf(it->second.c_str(), "%f/%f/%f", &fallback.x, &fallback.y, &fallback.z);
	}
	return fallback;
}

bool sameName(const std::string& a, const std::string& b)
{
	const world::CaseInsensitiveLess less;
	return !less(a, b) && !less(b, a);
}

physics::Vec3 parseVec3(const std::string& text)
{
	physics::Vec3 v;
	std::sscanf(text.c_str(), "%f/%f/%f", &v.x, &v.y, &v.z);
	return v;
}

// A template's collision mesh. ObjectTemplate.collisionMesh and
// setCollisionMesh are two console methods on one setter: both executors
// (0x00530de1, 0x0051c57b) hand the name to the active template's slot
// 0x8c, whatever its class. The console keeps them under their own names,
// so the last written wins as the .tweak's (run after the .con) does, as
// Titans.cpp's collisionMeshOf. No shipped non-mobile template names two
// different meshes (only Titan roots and mobile projectiles do).
const std::string* collisionMeshName(const world::ObjectTemplate& t)
{
	const auto later = t.settings().find("setCollisionMesh");
	if (later != t.settings().end()) {
		return &later->second;
	}
	const auto it = t.settings().find("collisionMesh");
	return it != t.settings().end() ? &it->second : nullptr;
}

// A SpawnPoint template's settings (dice.bf.SpawnPoint, class 0x948a,
// made by 0x00635590; the console setters 0x00551e37..0x00552619 go
// through its interface 0xc47d at +0x68, vtable 0x00982918): the offset
// added to the point's position (+0x70, (0, 1.02, 0) by default: the
// soldier's origin, a metre over its feet), enterOnSpawn (+0x89),
// AIEnterOnSpawn (+0x8a), scatterSpawnPositions (+0x90), onlyForHuman
// (+0x91), onlyForAI (+0x92) and allowSpawnCloseToVehicle (+0x93).
struct SpawnPointFlags {
	physics::Vec3 offset {0, 1.02f, 0};
	bool enterOnSpawn = false, aiEnterOnSpawn = false, scatter = false;
	bool onlyForHuman = false, onlyForAI = false, allowCloseToVehicle = false;

	static SpawnPointFlags of(const world::ObjectTemplate& t)
	{
		SpawnPointFlags f;
		f.offset = vectorOf(t, "setSpawnPositionOffset", f.offset);
		f.enterOnSpawn = flag(t, "setEnterOnSpawn", false);
		f.aiEnterOnSpawn = flag(t, "setAIEnterOnSpawn", false);
		f.scatter = flag(t, "setScatterSpawnPositions", false);
		f.onlyForHuman = flag(t, "setOnlyForHuman", false);
		f.onlyForAI = flag(t, "setOnlyForAI", false);
		f.allowCloseToVehicle = flag(t, "setAllowSpawnCloseToVehicle", false);
		return f;
	}
};

// The first SpawnPoint in a template's tree and where it sits in the
// root's frame (the vehicles' mobile spawn points).
const world::ObjectTemplate* spawnPointChild(const world::ObjectTemplateManager& templates,
	const world::ObjectTemplate& root, physics::Vec3& offset, int depth = 0)
{
	if (depth > 8) {
		return nullptr;
	}
	for (const world::ChildTemplate& child : root.children()) {
		const world::ObjectTemplate* c = templates.find(child.name);
		if (!c) {
			continue;
		}
		const physics::Vec3 at {child.position.x, child.position.y, child.position.z};
		if (sameName(c->typeName(), "SpawnPoint")) {
			offset = at;
			return c;
		}
		physics::Vec3 inner;
		if (const world::ObjectTemplate* found = spawnPointChild(templates, *c, inner, depth + 1)) {
			offset = at
				+ physics::Mat3::fromYawPitchRoll({child.rotation.x, child.rotation.y, child.rotation.z}).transform(inner);
			return found;
		}
	}
	return nullptr;
}

void spawnPointChildren(const world::ObjectTemplateManager& templates, const world::ObjectTemplate& root,
	std::vector<const world::ObjectTemplate*>& points, std::vector<physics::Vec3>& offsets,
	const physics::Vec3& parentOffset = {}, const physics::Mat3& parentRotation = {}, int depth = 0)
{
	if (depth > 8) return;
	for (const world::ChildTemplate& child : root.children()) {
		const world::ObjectTemplate* c = templates.find(child.name);
		if (!c) continue;
		const physics::Mat3 childRotation = physics::Mat3::fromYawPitchRoll(
			{child.rotation.x, child.rotation.y, child.rotation.z});
		const physics::Vec3 offset = parentOffset + parentRotation.transform(
			{child.position.x, child.position.y, child.position.z});
		if (sameName(c->typeName(), "SpawnPoint")) {
			points.push_back(c);
			offsets.push_back(offset);
		} else {
			spawnPointChildren(templates, *c, points, offsets, offset, parentRotation * childRotation, depth + 1);
		}
	}
}

} // namespace

namespace {
bool meshBox(const physics::CollisionMeshFile& mesh, size_t geometry, physics::Vec3& low, physics::Vec3& high);
} // namespace

SpawnerSettings SpawnerSettings::fromTemplate(const world::ObjectTemplate& t)
{
	SpawnerSettings s;
	s.minSpawnDelay = number(t, "minSpawnDelay", s.minSpawnDelay);
	s.maxSpawnDelay = number(t, "maxSpawnDelay", s.maxSpawnDelay);
	s.timeToLive = number(t, "timeToLive", s.timeToLive);
	s.distance = number(t, "distance", s.distance);
	s.team = integer(t, "team", s.team);
	s.nrOfObjectToSpawn = integer(t, "nrOfObjectToSpawn", s.nrOfObjectToSpawn);
	s.maxNrOfObjectSpawned = integer(t, "maxNrOfObjectSpawned", s.maxNrOfObjectSpawned);
	s.radius = number(t, "radius", s.radius);
	s.useButtonRadius = number(t, "useButtonRadius", s.useButtonRadius);
	s.controlPointId = integer(t, "controlPointId", s.controlPointId);
	s.holdObject = flag(t, "holdObject", s.holdObject);
	s.teamOnVehicle = flag(t, "teamOnVehicle", s.teamOnVehicle);
	s.forwardTeamChangeToSpawnedVehicles =
		flag(t, "forwardTeamChangeToSpawnedVehicles", s.forwardTeamChangeToSpawnedVehicles);
	s.activateOnEvent = integer(t, "activateOnEvent", s.activateOnEvent);
	s.deActivateOnEvent = integer(t, "deActivateOnEvent", s.deActivateOnEvent);
	for (int team = 0; team < 3; ++team) {
		const auto it = t.settings().find("objectTemplate.team" + std::to_string(team));
		if (it != t.settings().end()) {
			s.objectTemplates[team] = it->second;
		}
	}
	return s;
}

// 0x005af6d0 (the object's constructor).
ObjectSpawner::ObjectSpawner(world::Object& object, SpawnerSettings settings)
	: m_object(object)
	, m_settings(std::move(settings))
	, m_team(m_settings.team)
	, m_startTeam(m_settings.team)
	, m_active(m_settings.active)
	, m_remaining(m_settings.nrOfObjectToSpawn)
	, m_spawned(static_cast<size_t>(std::max(m_settings.maxNrOfObjectSpawned, 0)), 0)
{
	// Without a spawn delay at start the first spawn happens at once; the
	// delayed case draws its delay in reset().
	m_countdown = -1;
}

// 0x005ad660.
void ObjectSpawner::startCountdown(Random& random)
{
	m_countdown = (1.0f - random.unit()) * (m_settings.maxSpawnDelay - m_settings.minSpawnDelay) +
		m_settings.minSpawnDelay;
}

void ObjectSpawner::setTeam(int team, RoundState state)
{
	m_team = team;
	if (state == RoundState::BeforeStart) {
		// The round starts with this team and spawns at once.
		m_startTeam = team;
		m_countdown = -1;
	}
	// With forwardTeamChangeToSpawnedVehicles the spawned objects change team
	// too (GameWorld::setControlPointTeam, which owns the objects); the
	// original also ejects their occupants.
}

void ObjectSpawner::reset(Random& random)
{
	m_active = m_settings.active;
	m_lastSpawned = 0;
	m_remaining = m_settings.nrOfObjectToSpawn;
	m_team = m_startTeam;
	std::fill(m_spawned.begin(), m_spawned.end(), 0);
	if (m_active) {
		if (m_settings.spawnDelayAtStart) {
			startCountdown(random);
		} else {
			m_countdown = -1;
		}
	}
	if (m_settings.activateOnEvent != -1) {
		m_active = false;
	}
}

void ObjectSpawner::gameEvent(int event)
{
	if (m_settings.activateOnEvent != -1 && m_settings.activateOnEvent == event) {
		m_active = true;
	} else if (m_settings.deActivateOnEvent != -1 && m_settings.deActivateOnEvent == event) {
		m_active = false;
	}
}

uint32_t ObjectSpawner::spawn(world::ObjectManager& objects, world::ObjectTemplateManager& templates)
{
	world::ObjectTemplate* objectTemplate = templates.find(m_settings.objectTemplates[m_team]);
	if (!objectTemplate) {
		return 0;
	}
	const world::Vec3& at = m_object.position();
	const world::Vec3 position {at.x + m_settings.spawnOffset.x, at.y + m_settings.spawnOffset.y,
		at.z + m_settings.spawnOffset.z};
	// The spot's test (0x005aeb80): an overlapping object in use holds the
	// spawn back (not counted); overlapping ones wait five tries (+0x204),
	// then go unless a soldier (interface 0xc4d7) is within 7 m of the
	// spawner (the object manager's slot 0xa4). Either way nothing spawns
	// this time: the update tries again in a second.
	if (m_spotCheck) {
		const SpotTest test = m_spotCheck(*objectTemplate, position, m_object.rotation(), at);
		if (test.inUse) {
			return 0;
		}
		if (!test.blockers.empty()) {
			if (m_blockedTries < 5) {
				++m_blockedTries;
				return 0;
			}
			if (!test.soldierNear) {
				for (const uint32_t id : test.blockers) {
					objects.remove(id);
				}
			}
			return 0;
		}
	}
	m_blockedTries = 0;
	world::Object* created = objects.create(objectTemplate, position, m_object.rotation());
	if (!created) {
		return 0;
	}
	// Spawned vehicles belong to the spawner's team only with teamOnVehicle;
	// otherwise either side may take them.
	created->setTeam(m_settings.teamOnVehicle ? m_team : 0);
	if (m_remaining > 0) {
		--m_remaining;
	}
	return created->id();
}

void ObjectSpawner::update(float seconds, world::ObjectManager& objects, world::ObjectTemplateManager& templates,
	Random& random)
{
	if (!m_active || m_remaining == 0) {
		return;
	}
	bool maySpawn = true; // one spawn or countdown step per tick
	for (uint32_t& slot : m_spawned) {
		if (m_settings.paused || m_team < 0 || m_team > 2 || m_settings.objectTemplates[m_team].empty()) {
			continue;
		}
		if (slot != 0) {
			// A slot frees up when its object is gone or destroyed.
			if (m_settings.maxSpawnDelay == -1.0f || m_settings.minSpawnDelay == -1.0f) {
				return; // spawns once and never again
			}
			const world::Object* held = objects.find(slot);
			if (!held || held->destroyed()) {
				slot = 0;
			}
			continue;
		}
		if (!maySpawn) {
			continue;
		}
		maySpawn = false;
		if (m_countdown > 0) {
			// The countdown waits while the last spawned object is still
			// standing on the spawn spot.
			bool parked = false;
			if (m_lastSpawned != 0) {
				const world::Object* last = objects.find(m_lastSpawned);
				if (!last) {
					m_lastSpawned = 0;
				} else if (!last->destroyed() && distance(last->position(), m_object.position()) <= m_settings.radius) {
					parked = true;
				}
			}
			if (!parked) {
				m_countdown -= seconds;
			}
			continue;
		}
		// Clear the wreck of the last spawn off the spot.
		if (m_lastSpawned != 0) {
			const world::Object* last = objects.find(m_lastSpawned);
			if (last && last->destroyed() && distance(last->position(), m_object.position()) < m_settings.radius) {
				objects.remove(m_lastSpawned);
				m_lastSpawned = 0;
			}
		}
		if (m_settings.useButtonRadius > 0) {
			continue; // waits for a player to use it: no shipped level sets useButtonRadius, so none is used
		}
		const uint32_t id = spawn(objects, templates);
		slot = id;
		if (id == 0) {
			m_countdown = 1.0f; // retry in a second
			continue;
		}
		m_lastSpawned = id;
		m_justSpawned.push_back(id);
		m_holding = m_settings.holdObject;
		startCountdown(random);
	}
}

GameWorld::GameWorld(world::ObjectTemplateManager& templates, world::ObjectManager& objects, uint32_t seed)
	: m_templates(templates), m_objects(objects), m_random(seed), m_effects(templates, seed)
{
	m_clock = [] {
		return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
	};
}

GameWorld::~GameWorld() = default;

// The template's supply-line settings (see ControlPoint): supplyGroupId,
// supplyValue(Needed)Team1/2 and the "team group optional;" list that
// ObjectTemplate.supplyGroupNeeded keeps (WorldConsole).
void GameWorld::readSupplyLines(const world::ObjectTemplate& t, ControlPoint& point)
{
	point.supplyGroupId = integer(t, "supplyGroupId", -1);
	for (int team = 1; team <= 2; ++team) {
		const std::string n = std::to_string(team);
		// supplyValueNeededTeam1/2 (0x0050399c / 0x00503a5a, +0x318;
		// 0x00503ab0 / 0x00503b6e, +0x31c).
		point.supplyValueNeeded[team] = integer(t, ("supplyValueNeededTeam" + n).c_str(), 0);
		point.supplyValue[team] = integer(t, ("supplyValueTeam" + n).c_str(), 0);
		point.supplyGroupsNeeded[team].clear();
	}
	const auto it = t.settings().find("supplyGroupNeeded.list");
	if (it == t.settings().end()) {
		return;
	}
	std::stringstream list(it->second);
	for (std::string entry; std::getline(list, entry, ';');) {
		std::stringstream fields(entry);
		int team = 0, group = 0, optional = 0;
		if (fields >> team >> group && team >= 1 && team <= 2) {
			fields >> optional;
			point.supplyGroupsNeeded[team].push_back({group, optional != 0});
		}
	}
}

std::vector<uint32_t> GameWorld::controlPointsInGroup(int group) const
{
	std::vector<uint32_t> found;
	for (const ControlPoint& point : m_controlPoints) {
		if (point.supplyGroupId == group) {
			found.push_back(point.object->id());
		}
	}
	return found;
}

void GameWorld::startRound()
{
	resetProps();
	m_controlPoints.clear();
	m_spawners.clear();
	m_titans.clear();
	m_silos.clear();
	m_spawnGroups.clear();
	m_spawnGroupIds.clear();
	m_mobileSpawnGroupIds.clear();
	m_nextSpawnGroupId = 1;
	m_spawnGroupLimitLogged = false;
	for (const auto& player : m_players) {
		if (player && player->present) player->spawnGroupChoice = -1;
	}
	m_seatControllers.clear();
	m_pods.clear();
	m_parachutes.clear();
	m_titanObstacles.clear();
	m_titanObstaclesFound = false;
	m_state = RoundState::BeforeStart;
	const size_t placed = m_objects.objects().size();
	for (size_t i = 0; i < placed; ++i) {
		world::Object& object = *m_objects.objects()[i];
		const world::ObjectTemplate* t = object.objectTemplate();
		if (!t) {
			continue;
		}
		if (t->typeName() == "ControlPoint") {
			ControlPoint point {&object, integer(*t, "controlPointId", -1), integer(*t, "team", 0)};
			point.flag = point.team;
			point.flagHeight = point.team != 0 ? 1.0f : 0.0f;
			readSupplyLines(*t, point);
			object.setTeam(point.team);
			m_controlPoints.push_back(point);
		} else if (t->typeName() == "ObjectSpawner") {
			SpawnerSettings settings = SpawnerSettings::fromTemplate(*t);
			// The object's own control point (Object.setControlPointId) wins.
			if (object.controlPointId() != -1) {
				settings.controlPointId = object.controlPointId();
			}
			auto spawner = std::make_unique<ObjectSpawner>(object, std::move(settings));
			spawner->setSpotCheck([this](const world::ObjectTemplate& objectTemplate, const world::Vec3& spot,
									  const world::Vec3& rotation, const world::Vec3& at) {
				return testSpawnSpot(objectTemplate, spot, rotation, at);
			});
			spawner->reset(m_random);
			m_spawners.push_back(std::move(spawner));
		}
	}
	for (const uint32_t old : m_flagObjects) {
		if (world::Object* gone = m_objects.find(old)) {
			gone->setHidden(true);
		}
	}
	m_flagObjects.clear();
	for (ControlPoint& point : m_controlPoints) {
		createFlagObjects(point);
	}
	// Spawners take their control point's team before the round starts.
	for (const ControlPoint& point : m_controlPoints) {
		for (const auto& spawner : m_spawners) {
			if (spawner->settings().controlPointId == point.id && point.id != -1) {
				spawner->setTeam(point.team, m_state);
			}
		}
	}
	// Retail registers SpawnPoints in level object creation order. The key
	// includes ObjectTemplate.setGroup (U32, default 0), not just the CP id.
	for (const auto& owned : m_objects.objects()) {
		if (owned->objectTemplate() && sameName(owned->objectTemplate()->typeName(), "SpawnPoint")) {
			registerControlSpawnPoint(*owned);
		}
	}
	for (const auto& owned : m_objects.objects()) {
		if (owned->objectTemplate() && sameName(owned->objectTemplate()->typeName(), "PlayerControlObject")) {
			registerMobileSpawnGroupsForObject(owned->id());
		}
	}
	updateSpawnGroups();
	m_state = RoundState::Playing;
	buildStaticCollision();
	linkAmbience();
}

void GameWorld::buildStaticCollision()
{
	m_collision = {};
	m_projectileCollision = {};
	m_staticParts.clear();
	m_staticPartsRemoved = 0;
	m_staticGrid.clear();
	m_ladders.clear();
	m_staticProjectileRadius.clear();
	m_staticCollisionObjects.clear();
	m_staticNextId = m_objects.nextId();
	m_staticRemovals = m_objects.removals();
	if (!m_files) {
		return;
	}
	for (const auto& owned : m_objects.objects()) {
		addStaticObject(*owned);
	}
	// The debris pieces' bodies (Effects.h DebrisPiece): the terrain, the
	// static objects, their collision meshes and the materials' friction
	// and elasticity (as the bodies' contacts take them).
	effects::EffectManager::DebrisWorld debris;
	if (m_ground.height && m_ground.heightAndNormal) {
		debris.ground = m_ground;
	}
	debris.statics = &m_collision;
	debris.collisionMesh = [this](const std::string& name) {
		return m_collisionTemplates && m_files ? m_collisionTemplates->mesh(name, *m_files) : nullptr;
	};
	debris.material = [this](uint32_t piece, uint32_t surface) { return contactMaterial(piece, surface); };
	m_effects.setDebrisWorld(std::move(debris));
}

bool GameWorld::heldWeapon(uint32_t object) const
{
	return object != 0
		&& (std::any_of(m_players.begin(), m_players.end(),
				[object](const auto& p) { return p && p->weaponObject == object; })
			|| std::any_of(m_remoteSoldiers.begin(), m_remoteSoldiers.end(),
				[object](const auto& entry) { return entry.second.weaponObject == object; }));
}

// Supply crates fall under their own script; their mesh must not sit in the
// static snapshot where it would hurt the crate that owns it.
bool GameWorld::movesByScript(uint32_t id)
{
	return findBody(id) || std::any_of(m_crates.begin(), m_crates.end(), [id](const Crate& c) { return c.object == id; })
		|| wornKit(id) || heldWeapon(id);
}

// A static object's collision (its tree's meshes in the soldier and
// projectile worlds and its parts in the static grid), once.
void GameWorld::addStaticObject(const world::Object& object)
{
	const world::ObjectTemplate* t = object.objectTemplate();
	if (!t || flag(*t, "hasMobilePhysics", false) || movesByScript(object.id())) {
		return;
	}
	// A GenericFireArm root is the rewrite's stand-in for a soldier's weapon
	// in hand (Player::weaponObject), which in the original hangs in the
	// soldier's tree: never a static of its own. No shipped level places
	// one. Most name a mesh (setCollisionMesh, collisionMeshName), so they
	// would stand solid at the soldier's feet.
	if (sameName(t->typeName(), "GenericFireArm")) {
		return;
	}
	// Nor is a soldier or his kit: the soldier moves on his own node and the
	// kit (worn, in his tree; wornKit) with him. A joined client's round has
	// no players of its own, so the ghosts' soldiers and kits (HandlePickup's,
	// the control record's) were taken for statics where they were made:
	// T1's own soldier at its spawn point stood inside its kit's weapons
	// (57 contacts, 0.47 m deep), and every soldier left a post where it
	// was first seen.
	if (sameName(t->typeName(), "Soldier") || sameName(t->typeName(), "Kit")) {
		return;
	}
	m_staticCollisionObjects.insert(object.id());
	if (!object.destroyed()) {
		addStaticCollision(*t, physics::Mat3::fromYawPitchRoll({object.rotation().x, object.rotation().y, object.rotation().z}),
			{object.position().x, object.position().y, object.position().z}, object.id(), 0);
	}
}

// Static collision is first built at round start, but ObjectSpawners and
// commander abilities create more non-mobile collision objects later, and
// delete them (a stationary gun swapped by its spawner, a deployable's end).
// Retail's collision is the object's own (its mesh instance, 0x0063ccc0)
// and goes with it: the object manager's delete (slot 0x14, 0x006fdd90)
// takes the object out (slot 0x108, 0x006fa730, releases its slot 0x40 /
// 0x48 components) before it is destroyed. Here the objects made since the
// last pass (the tail of the id-ordered list) are added in place (a full
// rebuild mid-round changed existing bridge collision for the Remaster
// walker), and when anything was deleted the objects whose collision is in
// and are gone take it out with them. A moved static is not followed.
void GameWorld::syncStaticCollision()
{
	if (m_objects.removals() != m_staticRemovals) {
		m_staticRemovals = m_objects.removals();
		for (auto it = m_staticCollisionObjects.begin(); it != m_staticCollisionObjects.end();) {
			if (m_objects.find(*it)) {
				++it;
				continue;
			}
			m_collision.removeOwner(*it);
			m_projectileCollision.removeOwner(*it);
			removeStaticParts(*it);
			m_staticProjectileRadius.erase(*it);
			it = m_staticCollisionObjects.erase(it);
		}
	}
	// What went now or since (a broken prop's, Props.cpp) leaves the storage
	// too, here between the queries.
	m_collision.compact();
	m_projectileCollision.compact();
	const auto& all = m_objects.objects();
	size_t first = all.size();
	while (first > 0 && all[first - 1]->id() >= m_staticNextId) {
		--first;
	}
	m_staticNextId = m_objects.nextId();
	for (size_t i = first; i < all.size(); ++i) {
		addStaticObject(*all[i]);
	}
	compactStaticParts();
}

void GameWorld::addStaticCollision(const world::ObjectTemplate& t, const physics::Mat3& rotation,
	const physics::Vec3& position, uint32_t owner, int depth, const physics::CollisionMeshFile* parts,
	const std::vector<uint32_t>* partMaterials)
{
	if (depth > 8) {
		return;
	}
	const std::string* meshName = collisionMeshName(t);
	std::vector<uint32_t> ownMaterials;
	if (meshName) {
		// A name no CollisionManager.createTemplate made is looked for beside
		// the template's file, as the mesh loader's path (0x006d8740: the
		// template's directory + name + ".collisionMesh").
		const std::string& file = t.creationFile();
		const size_t slash = file.find_last_of("/\\");
		if (const physics::CollisionMeshFile* mesh = m_collisionTemplates->mesh(*meshName, *m_files,
				slash == std::string::npos ? std::string() : file.substr(0, slash + 1))) {
			ownMaterials = materialMap(t);
			addStaticMesh(t, *mesh, ownMaterials, 0, rotation, position, owner, depth == 0);
			// Its children's collisionPart instances are of its mesh
			// (0x0063d720 -> 0x0063ccc0). A fixed body handles the moving
			// parts of stationary guns and silos through raycastBody.
			parts = depth == 0 && stationaryWithMovingParts(t, owner) ? nullptr : mesh;
			partMaterials = &ownMaterials;
		}
	}
	// Children sit at their offsets in the parent's space; a placed
	// object's disabled children (Object.disableChildren: flag 1, out of
	// the scene) have no collision, so no ladder either.
	if (depth == 0) {
		if (const world::Object* placed = m_objects.find(owner); placed && placed->childrenDisabled()) {
			return;
		}
	}
	for (const world::ChildTemplate& child : t.children()) {
		const world::ObjectTemplate* childTemplate = m_templates.find(child.name);
		if (!childTemplate) {
			continue;
		}
		// The template place, then the game's pose of the part (partPose, as
		// lookAtPart and the drawing compose it).
		physics::Mat3 local = physics::Mat3::fromYawPitchRoll({child.rotation.x, child.rotation.y, child.rotation.z});
		physics::Vec3 at {child.position.x, child.position.y, child.position.z};
		world::Vec3 poseOffset, poseRotation;
		if (partPose(owner, child.name, poseOffset, poseRotation)) {
			at = local.transform({poseOffset.x, poseOffset.y, poseOffset.z}) + at;
			local = physics::Mat3::fromYawPitchRoll({poseRotation.x, poseRotation.y, poseRotation.z}) * local;
		}
		const physics::Mat3 childRotation = local * rotation;
		const physics::Vec3 childPosition = rotation.transform(at) + position;
		// 0x0063ccc0's walk: it ends at the first child with a mesh of its
		// own; before that each child with a collisionPart over 0 and a
		// physicsType of Mesh or MechLegs gets an instance of the mesh at
		// that geometry, through the subtree (eu_aacannon's base, barrel and
		// firearm on the Titans; static_aa's cockpit and gun; the missile
		// silo's console and hatch; the commander assets' antennas).
		if (collisionMeshName(*childTemplate)) {
			parts = nullptr;
		} else if (parts && partMaterials) {
			const auto part = childTemplate->settings().find("collisionPart");
			const int geometry = part == childTemplate->settings().end() ? 0 : std::atoi(part->second.c_str());
			if (geometry > 0 && static_cast<size_t>(geometry) < parts->geometries.size() && takesCollisionPart(*childTemplate)) {
				std::vector<uint32_t> materials = materialMap(*childTemplate);
				addStaticMesh(*childTemplate, *parts, materials.empty() ? *partMaterials : materials,
					static_cast<size_t>(geometry), childRotation, childPosition, owner, false);
			}
		}
		addStaticCollision(*childTemplate, childRotation, childPosition, owner, depth + 1, parts, partMaterials);
	}
}

void GameWorld::addStaticMesh(const world::ObjectTemplate& t, const physics::CollisionMeshFile& mesh,
	const std::vector<uint32_t>& materials, size_t geometry, const physics::Mat3& rotation, const physics::Vec3& position,
	uint32_t owner, bool root)
{
	m_collision.addMesh(mesh, physics::CollisionUser::Soldier, rotation, position, owner, materials, geometry);
	m_projectileCollision.addMesh(mesh, physics::CollisionUser::Projectile, rotation, position, owner, materials, geometry);
	// The root's radius over all its geometries (as before), a part's of its own.
	const size_t last = geometry == 0 ? mesh.geometries.size() : geometry + 1;
	for (size_t g = geometry; g < last && g < mesh.geometries.size(); ++g) {
		for (const physics::CollisionSubGeometry& part : physics::collisionParts(mesh, g)) {
			if (const physics::CollisionLod* lod = physics::collisionLodFor(mesh, part, 0)) {
				float& r = m_staticProjectileRadius[owner];
				r = std::max(r, physics::boxRadius(lod->boundsMin, lod->boundsMax));
			}
		}
	}
	// A part for the mobile mesh physics (MeshCollision.cpp). Its
	// trunk radius is the node's +0x198, treeCollisionDiameter / 2
	// (0x005f6ba0, set only above 0); with a type-4 LOD, 0.3 under
	// 0.01 (0x006bb050).
	StaticPart part;
	part.object = owner;
	part.root = root;
	part.ladder = sameName(t.typeName(), "Ladder");
	part.rotation = rotation;
	part.position = position;
	part.shape = meshShape(mesh, materials, geometry);
	part.trunkRadius = std::max(0.0f, number(t, "treeCollisionDiameter", 0) * 0.5f);
	part.material = static_cast<uint32_t>(integer(t, "material", 0));
	part.collisionGroups = static_cast<uint32_t>(integer(t, "collisionGroups", 0));
	if (part.ladder && geometry == 0 && !mesh.geometries.empty()) {
		Ladder ladder;
		ladder.owner = owner;
		ladder.rotation = rotation;
		ladder.position = position;
		physics::Vec3 low {1e9f, 1e9f, 1e9f}, high {-1e9f, -1e9f, -1e9f};
		for (const physics::CollisionSubGeometry& sub : physics::collisionParts(mesh, 0)) {
			if (const physics::CollisionLod* lod = physics::collisionLodFor(mesh, sub, 2)) {
				low = {std::min(low.x, lod->boundsMin[0]), std::min(low.y, lod->boundsMin[1]), std::min(low.z, lod->boundsMin[2])};
				high = {std::max(high.x, lod->boundsMax[0]), std::max(high.y, lod->boundsMax[1]), std::max(high.z, lod->boundsMax[2])};
			}
		}
		if (low.x <= high.x) {
			ladder.boxMin = low;
			ladder.boxMax = high;
			m_ladders.push_back(ladder);
		}
	}
	if (part.shape->hasVehicleLod) { // slot 9 tests nothing of a mesh without one
		addStaticPart(std::move(part));
	}
}

bool GameWorld::stationaryWithMovingParts(const world::ObjectTemplate& t, uint32_t object) const
{
	if (flag(t, "hasMobilePhysics", false) || !sameName(t.typeName(), "PlayerControlObject")) {
		return false;
	}
	return t.settings().count("seatInformation") != 0 || (flag(t, "isMissileSilo", false)
		&& std::any_of(m_silos.begin(), m_silos.end(), [object](const Silo& silo) { return silo.object == object; }));
}

// A stationary object whose RotationalBundle turns by itself (the commander assets' dishes and
// antennas, continousRotationSpeed): the part's update (0x00565a20) runs whatever the root's physics.
bool GameWorld::hasContinuousPart(const world::ObjectTemplate& t, int depth) const
{
	if (depth > 8) {
		return false;
	}
	for (const world::ChildTemplate& child : t.children()) {
		const world::ObjectTemplate* c = m_templates.find(child.name);
		if (!c) {
			continue;
		}
		const auto speed = c->settings().find("continousRotationSpeed");
		if (sameName(c->typeName(), "RotationalBundle") && speed != c->settings().end()) {
			const physics::Vec3 v = parseVec3(speed->second);
			if (v.x != 0 || v.y != 0 || v.z != 0) {
				return true;
			}
		}
		if (hasContinuousPart(*c, depth + 1)) {
			return true;
		}
	}
	return false;
}

ControlPoint* GameWorld::controlPointOf(uint32_t object)
{
	for (ControlPoint& point : m_controlPoints) {
		if (point.object && point.object->id() == object) {
			return &point;
		}
	}
	return nullptr;
}

// The ControlPoint start (0x005bbb30) makes one flag object per team from the
// template's flagTemplateTeam<n> or, without one, the game logic's team flag
// (gameLogic.setTeamFlag: flag_neutral, flag_Pac, flag_EU in every Init.con).
void GameWorld::createFlagObjects(ControlPoint& point)
{
	const world::ObjectTemplate* t = point.object->objectTemplate();
	if (!t) {
		return;
	}
	// The pole's top, from the object's collision box (slot 0x98 +0x10).
	if (m_collisionTemplates && m_files) {
		for (const world::ChildTemplate& child : t->children()) {
			const world::ObjectTemplate* ct = m_templates.find(child.name);
			// flagpole names its mesh with ObjectTemplate.setCollisionMesh.
			const std::string* meshName = ct ? collisionMeshName(*ct) : nullptr;
			if (!meshName) {
				continue;
			}
			const std::string& source = ct->creationFile();
			const size_t slash = source.find_last_of("/\\");
			const std::string directory = slash == std::string::npos ? std::string() : source.substr(0, slash + 1);
			const physics::CollisionMeshFile* mesh = m_collisionTemplates->mesh(*meshName, *m_files, directory);
			physics::Vec3 low, high;
			if (mesh && meshBox(*mesh, 0, low, high)) {
				point.poleHeight = high.y + child.position.y;
				break;
			}
		}
	}
	static const char* const kDefault[3] = {"flag_neutral", "flag_Pac", "flag_EU"};
	for (int team = 0; team < 3; ++team) {
		std::string name = kDefault[team];
		const auto set = t->settings().find("flagTemplateTeam" + std::to_string(team));
		if (set != t->settings().end() && !set->second.empty()) {
			name = set->second;
		}
		world::ObjectTemplate* flagTemplate = m_templates.find(name);
		world::Object* made = flagTemplate ? m_objects.create(flagTemplate, point.object->position(), point.object->rotation()) : nullptr;
		if (!made) {
			std::printf("control point %d: no flag template '%s'\n", point.id, name.c_str());
			continue;
		}
		point.flagObjects[team] = made->id();
		m_flagObjects.push_back(made->id());
	}
	placeFlagObjects(point);
}

// Where the flag cloth hangs (0x005bb760): hoistMin (0.2) .. hoistMax (0.9)
// of the pole's height by the flag's height; only the raised flag's team shows
// (0x005bbc60), and nothing for a point with isVisible 0.
void GameWorld::placeFlagObjects(const ControlPoint& point)
{
	const world::ObjectTemplate* t = point.object->objectTemplate();
	const bool shown = !(t && number(*t, "isVisible", 1) == 0) && !point.object->hidden();
	const float low = 0.2f, high = 0.9f; // the template's +0x380 / +0x384 defaults (none shipped sets them)
	const float height = (low + (high - low) * std::clamp(point.flagHeight, 0.0f, 1.0f)) * point.poleHeight;
	for (int team = 0; team < 3; ++team) {
		world::Object* cloth = point.flagObjects[team] ? m_objects.find(point.flagObjects[team]) : nullptr;
		if (!cloth) {
			continue;
		}
		const world::Vec3& at = point.object->position();
		cloth->setPosition({at.x, at.y + height, at.z});
		cloth->setRotation(point.object->rotation());
		cloth->setHidden(!shown || team != std::clamp(point.flag, 0, 2));
	}
}

// The flag moves by takeOverChangePerSecond, which the game mode's script
// sets from who is near; at the top or the bottom the script hears
// ControlPointChangedOwner(cp, top) and decides the new owner.
void GameWorld::stepControlPoints(float seconds)
{
	for (ControlPoint& point : m_controlPoints) {
		placeFlagObjects(point);
		if (point.takeOverChangePerSecond == 0) {
			continue;
		}
		const float before = point.flagHeight;
		point.flagHeight = std::clamp(before + point.takeOverChangePerSecond * seconds, 0.0f, 1.0f);
		const bool top = point.flagHeight >= 1 && before < 1;
		const bool bottom = point.flagHeight <= 0 && before > 0;
		if (top || bottom) {
			point.takeOverChangePerSecond = 0;
			raise("ControlPointChangedOwner", {ScriptValue::object(point.object->id()), ScriptValue::integer(top ? 1 : 0)});
		}
	}
}

std::string captureVoice(int oldTeam, int newTeam, int localTeam)
{
	if (oldTeam == newTeam || localTeam == 0) {
		return {};
	}
	if (newTeam == localTeam) {
		return "AUTO_RULES_wecapturedacp";
	}
	if (oldTeam == localTeam) {
		return "AUTO_RULES_welostacp";
	}
	// shortcut: neutralizing an enemy point is silent
	return {};
}

void GameWorld::setControlPointTeam(int controlPointId, int team)
{
	for (ControlPoint& point : m_controlPoints) {
		if (point.id == controlPointId) {
			// The commander's capture lines (VoiceMessages_AutomaticallyTriggered.con
			// AUTO_RULES_wecapturedacp / welostacp: the HUD's events 0x48 / 0x49
			// in 0x00756b60, the first's line at 0x007591a0). Not in Titan mode:
			// both cases go on only while the game mode's name (game logic
			// slot 0xf8) has no "ti". A silo's lines,
			// AUTO_TITAN_C_*silo_N, are its Radio's team-change messages
			// (0x00656e80, with SiloSyncEvent's "_N", 0x00514030; GameAudio).
			if (m_player && m_state != RoundState::BeforeStart && m_gameMode.find("ti") == std::string::npos) {
				hearRadio(m_player->id, 2, captureVoice(point.team, team, m_player->team));
			}
			point.team = team;
			point.object->setTeam(team);
		}
	}
	for (const auto& spawner : m_spawners) {
		if (spawner->settings().controlPointId != controlPointId) {
			continue;
		}
		spawner->setTeam(team, m_state);
		if (m_state != RoundState::BeforeStart && spawner->settings().forwardTeamChangeToSpawnedVehicles) {
			for (uint32_t id : spawner->spawned()) {
				if (world::Object* spawned = m_objects.find(id)) {
					spawned->setTeam(team);
				}
			}
		}
	}
}

void GameWorld::tick(float seconds)
{
	m_time += seconds;
	++m_ticks;
	for (const auto& spawner : m_spawners) {
		spawner->update(seconds, m_objects, m_templates, m_random);
		// The spawn's hand-over to a PlayerControlObject root (0x005aeb80:
		// slots 0xc0, 0xa4, 0xb8): the countdown starts half a second on,
		// on the server (0x005c6900).
		for (const uint32_t id : spawner->takeSpawned()) {
			const world::Object* created = m_objects.find(id);
			const world::ObjectTemplate* t = created ? created->objectTemplate() : nullptr;
			if (t && sameName(t->typeName(), "PlayerControlObject")) {
				const float ttl = spawner->settings().timeToLive;
				m_abandonment[id] = {spawner->object().id(), ttl, ttl, m_time + 0.5, m_time};
				// The tree's RCTitan objects (0x005ab390 lists them in any mode) and missile
				// silos (Titans.cpp). Only the Titans' movement tick is gpm_ti's (0x00561e20
				// returns at once in other modes), so Wake's static Titans keep their parts.
				registerTitan(id, spawner->settings().controlPointId);
				if (!titanByObject(id)) registerMobileSpawnGroupsForObject(id);
				registerSilo(*m_objects.find(id));
				registerSeatControllers(*m_objects.find(id));
			}
		}
		holdSpawned(*spawner);
	}
	for (auto& made : m_newSpawners) {
		m_spawners.push_back(std::move(made));
	}
	m_newSpawners.clear();
	{ TP("w.stepAbandoned"); stepAbandoned(); }
	{ TP("w.stepProps"); stepProps(); }
	if (m_files) {
		{ TP("w.syncStaticCollision"); syncStaticCollision(); }
	}
	// The armours' memories of collisions (0x00654d80's part) run out.
	for (auto it = m_collisionMemory.begin(); it != m_collisionMemory.end();) {
		auto& list = it->second;
		for (CollisionMemory& m : list) {
			m.left -= seconds;
		}
		list.erase(std::remove_if(list.begin(), list.end(), [](const CollisionMemory& m) { return m.left < 0; }), list.end());
		it = list.empty() ? m_collisionMemory.erase(it) : std::next(it);
	}
	// Retail's tick (0x004afb20): the objects' updates (ObjectManager slot
	// 0x28: the soldiers' input and drive), then the nodes' move
	// (PhysicsNodeManager slot 0x1c, 0x006daa70), then the collision
	// response (slot 0x24, 0x006dd1b0): the soldiers' passes before the
	// mesh group's turns, which solve as they go, and the soldiers' solves
	// after them.
	{ TP("w.stepPlayersBefore"); stepPlayersBefore(seconds); }
	if (m_files) {
		{ TP("w.addBodies"); addBodies(); }
	}
	// The other objects that fire (the silos, the drones, the strikes'
	// guns) update with the rest, before the nodes' move.
	{ TP("w.stepSilos"); stepSilos(seconds); }
	{ TP("w.stepDrones"); stepDrones(seconds); }
	{ TP("w.stepSentryGuns"); stepSentryGuns(seconds); }
	stepRemoteAutoGuns(seconds);
	{ TP("w.stepSeatControllers"); stepSeatControllers(seconds); }
	{ TP("w.stepCommander"); stepCommander(seconds); }
	{ TP("w.stepTitans"); stepTitans(seconds); }
	if (m_files) {
		{ TP("w.stepRemoteTitans"); stepRemoteTitans(); }
		{ TP("w.stepPhysicsMove"); stepPhysicsMove(seconds); }
	}
	{ TP("w.stepSoldiersPhysics"); stepSoldiersPhysics(seconds); }
	// The Point and RotationalPoint passes (0x006dc430, 0x006dc640) before
	// the mesh group's turns: the rounds, this tick's too, meet the
	// vehicles as moved.
	{ TP("w.stepProjectiles"); stepProjectiles(seconds); }
	if (m_files) {
		{ TP("w.stepPhysicsCollide"); stepPhysicsCollide(seconds); }
	}
	{ TP("w.stepSoldiersSettle"); stepSoldiersSettle(seconds); }
	{ TP("w.setRagDollLevels"); setRagDollLevels(); }
	{ TP("w.stepPlayersAfter"); stepPlayersAfter(seconds); }
	{ TP("w.stepPods"); stepPods(seconds); }
	{ TP("w.stepParachutes"); stepParachutes(seconds); }
	{ TP("w.stepSeatCorpses"); stepSeatCorpses(seconds); }
	{ TP("w.stepDroppedKits"); stepDroppedKits(); }
	{ TP("w.stepTitanRiders"); stepTitanRiders(); }
	{ TP("w.stepCorpses"); stepCorpses(seconds); }
	{ TP("w.stepRemoteBodies"); stepRemoteBodies(seconds); }
	{ TP("w.stepAbilities"); stepAbilities(seconds); }
	{ TP("w.stepCloseTo"); stepCloseTo(seconds); }
	{ TP("w.stepVehicleDamage"); stepVehicleDamage(seconds); }
	{ TP("w.stepUnmannedGuns"); stepUnmannedGuns(seconds); }
	{ TP("w.stepSeatBehaviours"); stepSeatBehaviours(seconds); }
	{ TP("w.followArmorEffects"); followArmorEffects(); }
	{ TP("w.stepVehicleTeams"); stepVehicleTeams(); }
	{ TP("w.stepCombatAreas"); stepCombatAreas(seconds); }
	{ TP("w.stepTitanHullKills"); stepTitanHullKills(); }
	// The minimap's radar sweep (0x00788600): 4 rad/s, wrapping at 2pi.
	m_radarSweep = std::fmod(m_radarSweep + 4.0f * seconds, 6.2831853f);
	{ TP("w.placeTracers"); placeTracers(); }
	{ TP("w.stepControlPoints"); stepControlPoints(seconds); }
	{ TP("w.stepAmbience"); stepAmbience(seconds); }
	m_effects.update(seconds);
	// The nodes' reported velocities (PhysicsNodeManager slot 0x20,
	// 0x006daa00 -> 0x006c5920), at the tick's end.
	const auto flush = [](float x) { return std::fabs(x) < 1e-6f ? 0.0f : x; };
	for (Body& b : m_bodies) {
		const physics::Vec3 d = b.reported ? (b.body.position - b.reportedFrom) * 30.0f : physics::Vec3 {};
		b.reportedVelocity = {flush(d.x), flush(d.y), flush(d.z)};
		b.reportedFrom = b.body.position;
		b.reported = true;
	}
	updateSpawnGroups();
}

void GameWorld::weaponEffectEvent(int id, int effect)
{
	if (const Player* player = findPlayer(id); player && effect >= 0 && effect < 10) {
		startEffectsOn(*player, effect);
	}
}

uint32_t GameWorld::footstepMaterial(int id) const
{
	const Player* player = findPlayer(id);
	return player ? player->footstepMaterial : 0xffffffffu;
}

uint32_t GameWorld::contactMaterial(int id) const
{
	const Player* player = findPlayer(id);
	return player ? player->contactMaterial : 0xffffffffu;
}

bool GameWorld::segmentHit(const physics::Vec3& from, const physics::Vec3& to, uint32_t ignore, float& fraction,
	uint32_t& object) const
{
	float nearest = 2;
	physics::CollisionWorld::Hit hit {};
	if (m_projectileCollision.raycast(from, to, hit)) {
		nearest = hit.fraction;
		object = hit.owner;
	}
	for (const Body& body : m_bodies) {
		if (!body.projectileMesh || (ignore != 0 && body.object == ignore)) {
			continue;
		}
		const physics::Vec3 localFrom = body.body.rotation.untransform(from - body.body.position);
		const physics::Vec3 localTo = body.body.rotation.untransform(to - body.body.position);
		if (raycastBody(body, localFrom, localTo, hit) && hit.fraction < nearest) {
			nearest = hit.fraction;
			object = body.object;
		}
	}
	if (m_ground.height) {
		const float length = std::sqrt(physics::lengthSquared(to - from));
		const int samples = std::max(2, static_cast<int>(length / 2));
		// shortcut: 2 m steps, the crossing interpolated; an exact heightmap ray if thin ridges matter.
		// The end is tested too: a footstep's sound sits 0.9 m under the feet (0/-0.9/0.4).
		float lastF = 0, lastAbove = from.y - m_ground.height(from.x, from.z);
		for (int i = 1; i <= samples; ++i) {
			const float f = static_cast<float>(i) / samples;
			if (f >= nearest) {
				break;
			}
			const physics::Vec3 at = from + (to - from) * f;
			const float above = at.y - m_ground.height(at.x, at.z);
			if (above < 0) {
				nearest = lastAbove > 0 ? lastF + (f - lastF) * lastAbove / (lastAbove - above) : f;
				object = 0;
				break;
			}
			lastF = f;
			lastAbove = above;
		}
	}
	fraction = std::min(nearest, 1.0f);
	return nearest <= 1;
}

std::vector<uint32_t> GameWorld::materialMap(const world::ObjectTemplate& t) const
{
	std::vector<uint32_t> materials;
	for (uint32_t index = 0; index < 64; ++index) {
		const auto it = t.settings().find("mapMaterial." + std::to_string(index));
		if (it == t.settings().end()) {
			break;
		}
		materials.push_back(static_cast<uint32_t>(std::atoi(it->second.c_str())));
	}
	return materials;
}

float GameWorld::hitPoints(uint32_t object) const
{
	const Titan* titan = nullptr;
	int part = 0;
	if (titanPart(object, titan, part)) {
		return titan->parts[static_cast<size_t>(part)].hitPoints;
	}
	const Body* cellBody = nullptr;
	const Body::Cell* cell = nullptr;
	if (shieldCell(object, cellBody, cell)) {
		return cell->hitPoints;
	}
	const auto known = m_hitPoints.find(object);
	if (known != m_hitPoints.end()) {
		return known->second;
	}
	const world::Object* found = m_objects.find(object);
	const world::ObjectTemplate* t = found ? found->objectTemplate() : nullptr;
	if (!t) {
		return -1;
	}
	const auto max = t->settings().find("armor.maxHitPoints");
	if (max == t->settings().end()) {
		return -1;
	}
	const auto set = t->settings().find("armor.hitPoints");
	return static_cast<float>(std::atof((set != t->settings().end() ? set : max)->second.c_str()));
}

void GameWorld::setHitPoints(uint32_t object, float value)
{
	Titan* titan = nullptr;
	int part = 0;
	if (titanPart(object, titan, part)) {
		setTitanPartHitPoints(*titan, part, value, -1); // the scripts' setDamage
		return;
	}
	if (hitPoints(object) < 0) {
		return;
	}
	m_hitPoints[object] = value;
	if (value <= 0 && isCommanderAsset(object)) {
		m_hitPoints[object] = 0; // a wreck until repaired (armor.canBeDestroyed 0)
		return;
	}
	if (value <= 0) {
		if (Player* victim = soldierPlayer(object)) {
			kill(*victim, nullptr, 0);
		} else if (removeDeployed(object) || removeDrone(object) || breakProp(object, -1)) {
		} else if (world::Object* target = m_objects.find(object)) {
			target->setDestroyed(true);
		}
	}
}

// Armor: hit points less the damage times the cell of the projectile's and
// the surface's materials; nothing left destroys the object, or kills the
// soldier of a player.
// An item's firing settings with the unlocks' extra ammunition
// (ability.addExtraAmmoItem <item> <rounds> <mags> <flag>, 0x0054ebed ->
// 0x006316e0: the entry's +8 the first number, +4 the second, +1 the
// flag). The ammo component's getters, vtable slots 55 and 56 of every
// ammo comp (0x005f4270 / 0x005f41b0), give the template's magSize (+0x38)
// and nrOfMags (+0x34), each unless -1, plus the most any entry of the
// holder's player's ability block (slot 0x2a0, the list +0x18) naming the
// weapon's template (0x0065b980, without case) gives: +8 to the magazine,
// +4 to the magazines. The comp's constructor (0x005f4c70) makes the
// template's number (it has no holder yet) and its attachment to the player
// (0x005c3170 -> 0x005f4e00) fills up to these counts, before a round can be
// fired; here the settings carry them from the start. Every reader of the two counts (the
// reloads, the refills, the ammunition's level) goes through the slots.
// So "as_handgun 3 0 0" is a larger sidearm magazine, "unl_grenade_frag
// 0 1 1" one grenade more, "as_smg 10 0 0" and "as_smg 0 1 0" the larger
// and the extra SMG magazine.
FireArmSettings GameWorld::withExtraAmmo(const Player& player, const world::ObjectTemplate& item) const
{
	FireArmSettings settings = FireArmSettings::fromTemplate(item);
	int mags = 0, rounds = 0;
	for (const auto& [name, extra] : player.extraAmmo) {
		if (sameName(name, item.name())) {
			mags = std::max(mags, extra.first);
			rounds = std::max(rounds, extra.second);
		}
	}
	if (settings.nrOfMags != -1) {
		settings.nrOfMags += mags;
	}
	if (settings.magSize != -1) {
		settings.magSize += rounds;
	}
	// The unlocks' overheat modifier for this weapon (0x005c3cb0: each round
	// adds the modifier x heatAddWhenFire, the last pair naming the
	// template winning; else the firearm's own +0x1f0, 1).
	for (const auto& [name, mod] : player.overheatMods) {
		if (sameName(name, item.name())) {
			settings.heatAddWhenFire *= mod;
			break;
		}
	}
	return settings;
}

void GameWorld::damage(uint32_t object, float amount, uint32_t projectileMaterial, uint32_t surfaceMaterial,
	int attacker, bool splash, const physics::Vec3* source)
{
	float mod = m_materials ? m_materials->damageMod(projectileMaterial, surfaceMaterial) : 1.0f;
	float sent = mod; // what 0x004c0e40 is handed: a blast's has its splash percentage off already
	// A wreck's own blast: sent without a giver, it takes the last shooter of
	// what it hits (0x004c106f). The wreck's team, put in as it is dealt
	// (0x004c0fc1), then drops a giver of another (0x005b76e4); friendly fire
	// goes by it too, not by his, at a direct hit's percentages (0x004c1217).
	// shortcut: a soldier's own last shooter isn't kept, so he has none here.
	const bool ofWreck = m_wreckTeam >= 0;
	if (ofWreck) {
		splash = false;
		if (const Body* body = attacker < 0 ? findBody(object) : nullptr) {
			attacker = body->lastShooter.player;
		}
		if (const Player* giver = findPlayer(attacker); giver && m_wreckTeam > 0 && giver->team != m_wreckTeam) {
			attacker = -1;
		}
	}
	// Friendly fire (0x005b7290): an attacker on a team hitting what its
	// team controls (the victim's control object's team, slot 0x9c; the
	// attacker's own things too) does the server's percentage of it. The
	// victim's factor 0.9 / 1.1 (its slot 0xec(4) / (5), 0x005c6af0) counts
	// crew whose kit template lists the vehicle (+0x308), a list nothing in
	// BF2142.exe fills (constructor 0x00570080, getter 0x0056cd80's two
	// readers 0x0058cf00 / 0x00588ed0): always 1, so left out.
	const Player* from = attacker >= 0 ? findPlayer(attacker) : nullptr;
	if (const int fromTeam = ofWreck ? m_wreckTeam : from ? from->team : 0; fromTeam > 0) {
		const Player* victim = soldierPlayer(object);
		const Body* cellBody = nullptr;
		const Body::Cell* cell = nullptr;
		const world::Object* o = m_objects.find(shieldCell(object, cellBody, cell) ? cellBody->object : object);
		const int team = victim ? victim->team : o ? o->team() : 0;
		// 0x005b7290 takes the victim's root (0x006f1d70) and walks up from
		// it (+0x34) to the first object answering interface 0xc4c5: the
		// classes whose QueryInterface does are PlayerControlObject
		// (0x005cc940; Parachute, whose constructor 0x005cf900 builds on the
		// PCO's 0x005cd9e0, with it), Soldier (0x00585af0),
		// LadderContainer (0x0059d2d0) and FreeCamera (0x00616600). With
		// none, nothing is scaled, so a team's own thrown hub
		// (GenericProjectile), supply crate or teamed destructible
		// (SimpleObject, Bundle) takes its full damage whatever the server's
		// setting. The soldier percentages go to a root of class 0x9493
		// (Soldier) or 0x9c46 (LadderContainer), the vehicle ones to the rest.
		const std::string type = o && o->objectTemplate() ? o->objectTemplate()->typeName() : std::string();
		const auto is = [&](const char* name) { return sameName(type, name); };
		const bool hasControl = victim || is("PlayerControlObject") || is("Parachute") || is("Soldier")
			|| is("LadderContainer") || is("FreeCamera");
		if (team == fromTeam && hasControl) {
			const bool soldier = victim || is("Soldier") || is("LadderContainer");
			// The setters keep 0..100, under 1 as 0.
			const auto share = [](float percent) { return (percent < 1 ? 0.0f : std::min(percent, 100.0f)) * 0.01f; };
			// A blast takes both: the splash one as it is queued (0x005a8a48),
			// a direct hit's as it is dealt (0x004c1217).
			if (splash) {
				sent *= share(soldier ? m_friendlyFire.soldierSplash : m_friendlyFire.vehicleSplash);
			}
			mod = sent * share(soldier ? m_friendlyFire.soldier : m_friendlyFire.vehicle);
		}
	}
	// 0x004c0e40's least, between the two: under it a blast does nothing. A
	// wreck's blast with no one left to it leaves the last shooter (0x005b770a).
	if (amount * sent >= 0.1f) {
		if (attacker >= 0 || !ofWreck) {
			keepShooter(object, attacker);
		}
	} else if (splash) {
		mod = 0;
	}
	// The victim's unlocks (ability.setMaterialDamageMod, slot 0x94 of the
	// Ability: the damage a projectile of that material does to it).
	if (const Player* victim = soldierPlayer(object)) {
		if (const auto it = victim->materialDamageMods.find(projectileMaterial); it != victim->materialDamageMods.end()) {
			mod *= it->second;
		}
	}
	// The hit indicator: the game logic's hit handlers (0x004ba440,
	// 0x004ba500, 0x004ba7a0 for a blast, 0x004ba830 for an EMP) hand the
	// shooter's player to slot 0x128 (0x004ba070: with sv.hitIndicator,
	// player slot 0x20c(1)) when the damage (slot 0xe4, 0x004c0e40) says
	// it was dealt: 0.1 or more of it (the materials' cell applied, before
	// the friendly fire) to an armoured object whose control object has a
	// team, a soldier or a vehicle. A wreck's own blast never says so
	// (0x005a9676: its last argument 1).
	if (attacker >= 0 && !ofWreck && amount * (m_materials ? m_materials->damageMod(projectileMaterial, surfaceMaterial) : 1.0f) >= 0.1f) {
		const Body* cellBody = nullptr;
		const Body::Cell* cell = nullptr;
		const uint32_t root = shieldCell(object, cellBody, cell) ? cellBody->object : object;
		const Body* body = findBody(root);
		const world::Object* o = m_objects.find(root);
		// A Titan's parts (guns, consoles, the shield: synthetic ids, no
		// bodies) hang on its tree: the Titan's team is theirs.
		const Titan* titan = nullptr;
		int titanIndex = 0;
		const bool titanHit = titanPart(root, titan, titanIndex);
		const bool armoured = hitPoints(object) >= 0 || cell || isTitan(root);
		if (armoured
			&& (soldierPlayer(object) || (body && body->vehicle && o && o->team() != 0)
				|| (isCommanderAsset(root) && o && o->team() != 0) || titanHit)) {
			showHitIndicator(attacker);
		}
	}
	// The hit direction (0x005b7680): with an attacker, a hit on a living
	// soldier (show-damage-ndicator-for-all, 0 unless set, would take any
	// object's riders) whose share of maxHitPoints (armour slot 0x13c) is
	// over the game logic's 0.02 (+0x2e8, slot 0x278) stores the way to
	// its source (player slot 0x214, 0x00593b30: atan2 of x over z from
	// the soldier's position, 2 records to send) and raises HUD event
	// 0x39. Teammates are kept unless the round says it hurts them
	// (projectile slot 0x6c: true but early in a timed round), so they
	// are kept here.
	if (Player* victim = source && attacker >= 0 ? soldierPlayer(object) : nullptr; victim && !victim->ai) {
		const world::Object* o = m_objects.find(object);
		const float most = o && o->objectTemplate() ? number(*o->objectTemplate(), "armor.maxHitPoints", 0) : 0.0f;
		if (o && most > 0 && hitPoints(object) > 0 && amount * mod / most > 0.02f) {
			victim->hitDirection = std::atan2(source->x - o->position().x, source->z - o->position().z);
			victim->hitDirectionSends = 2;
			++victim->hitDirectionHits;
		}
	}
	loseHitPoints(object, amount * mod, attacker);
}

void GameWorld::keepShooter(uint32_t object, int attacker)
{
	const bool known = findPlayer(attacker) != nullptr;
	if (Body* body = known || m_damageAuto ? findBody(object) : nullptr) {
		body->lastShooter = {known ? attacker : -1, 2.0f, m_damageWeapon};
	}
}

void GameWorld::showHitIndicator(int id)
{
	Player* player = findPlayer(id);
	if (!player || !m_hitIndicatorEnabled) {
		return;
	}
	player->hitIndicatorFlag = true;
	player->hitIndicator = 1;
}

bool GameWorld::takeHitDirection(int id, float& radians)
{
	Player* player = findPlayer(id);
	if (!player || player->hitDirectionSends <= 0) {
		return false;
	}
	--player->hitDirectionSends;
	radians = player->hitDirection;
	return true;
}

bool GameWorld::takeHitIndicator(int id)
{
	Player* player = findPlayer(id);
	return player && std::exchange(player->hitIndicatorFlag, false);
}

void GameWorld::loseHitPoints(uint32_t object, float amount, int attacker)
{
	const bool burning = std::exchange(m_burning, false); // this loss alone, not what its wreck's blast takes
	if (m_noteDamage && amount > 0 && m_damageNotes.size() < 1024) {
		m_damageNotes.push_back({object, attacker, amount});
	}
	if (titanDamage(object, amount, attacker)) {
		return; // a Titan's armour (0x004c0e40's Titan rules)
	}
	if (shieldCellDamage(object, amount, attacker)) {
		return; // a heavy IFV's shield cell (SeatBehaviours.cpp)
	}
	const float left = hitPoints(object);
	if (left < 0) {
		return; // no armor
	}
	const float now = left - amount;
	m_hitPoints[object] = now;
	// A burn or a wreck's blast has no giver from here on for the vehicle he sits in, on foot for himself
	// (0x005b8473: what he controls, his slot 0x4c).
	// shortcut: 1.51 has none for any hit there; only these two are done.
	const Player* last = burning || m_wreckTeam >= 0 ? findPlayer(attacker) : nullptr;
	const int giver = last && (last->vehicle ? last->vehicle : last->object) == object ? -1 : attacker;
	// The armour's damage lists and the team damage test (TeamDamage.cpp:
	// 0x006557a0, then 0x004c0e40's tail).
	if (giver >= 0 && amount > 0) {
		const world::Object* hit = m_objects.find(object);
		const world::ObjectTemplate* t = hit ? hit->objectTemplate() : nullptr;
		const float most = t ? number(*t, "armor.maxHitPoints", 0) : 0.0f;
		const bool onDestroy = t && number(*t, "armor.damagePointOnDestroy", 0) != 0;
		recordArmourDamage(object, object, amount, giver, most);
		checkTeamDamage(object, object, giver, now <= 0, left <= 0, onDestroy, most);
	}
	if (attacker >= 0 && amount > 0 && !burning && m_wreckTeam < 0) { // 0x0089f8d0 hears a round's hits (0x005a523c)
		const auto hit = [this, attacker](int victim) {
			if (victim >= 0 && victim != attacker && m_aiHits.size() < 256) {
				m_aiHits.push_back({victim, attacker});
			}
		};
		if (const Player* victim = soldierPlayer(object)) {
			hit(victim->id);
		} else {
			for (const int rider : vehicleOccupants(object)) {
				hit(rider);
			}
		}
	}
	// The hit's spectacular flag (0x00656320 -> 0x006525f0, armour +0x250):
	// for a hit with a giver (the rewrite: an attacker), else off. One that
	// takes nothing leaves it (0x00656339).
	Body* hitBody = findBody(object);
	if (amount != 0 && hitBody && armoured(*hitBody)) {
		const world::Object* o = m_objects.find(object);
		hitBody->spectacular = giver >= 0 && o && o->objectTemplate()
			&& spectacularHit(object, left, now, armorEffectList(*o->objectTemplate()).hitPoints);
		if (now > 0) { // set once the loss is done (0x006564ef): a death in it (0x006564c8) goes by the hit before
			hitBody->struckSpectacular = hitBody->spectacular;
		}
	}
	if (now > 0) {
		return;
	}
	if (left > 0) {
		pythonWrecked(object, attacker); // 0x005b7680: alive before, a wreck after
	}
	if (isCommanderAsset(object)) {
		m_hitPoints[object] = 0; // a wreck until repaired (armor.canBeDestroyed 0)
		if (left > 0) {
			staticArmorEffectsAfterDamage(object, 0.0f);
			raise("VehicleDestroyed", {ScriptValue::object(object), ScriptValue::player(attacker)});
			if (const world::Object* target = m_objects.find(object); target && target->objectTemplate()) {
				const world::ObjectTemplate& t = *target->objectTemplate();
				destroyedGameEvent(t);
				ProjectileSettings blast;
				blast.explosionDamage = number(t, "armor.explosionDamage", 0);
				blast.explosionRadius = number(t, "armor.explosionRadius", 0);
				blast.explosionMaterial = integer(t, "armor.explosionMaterial", 0);
				if (const auto effect = t.settings().find("armor.explosionEffect"); effect != t.settings().end()) {
					blast.endEffect = effect->second;
				}
				if (blast.explosionRadius > 0) {
					// Any armour's blast goes by its own team (destroyVehicle): the assets are control objects.
					explode({target->position().x, target->position().y, target->position().z}, blast, attacker, 0, object, 0,
						nullptr, std::max(0, target->team()));
				}
			}
		}
		return;
	}
	if (Player* victim = soldierPlayer(object)) {
		kill(*victim, findPlayer(attacker), 0);
		return;
	}
	if (Body* body = findBody(object); body && armoured(*body)) {
		destroyVehicle(*body, attacker);
		return;
	}
	if (removeDeployed(object) || removeDrone(object)) {
		return;
	}
	if (breakProp(object, attacker)) {
		return;
	}
	if (world::Object* target = m_objects.find(object)) {
		target->setDestroyed(true);
	}
}

bool GameWorld::vehicleWreckLook(uint32_t object) const
{
	const world::Object* o = m_objects.find(object);
	if (!o || !o->objectTemplate()) {
		return false;
	}
	if (isCommanderAsset(object)) {
		const float hp = hitPoints(object);
		return hp >= 0 && hp <= 0 && number(*o->objectTemplate(), "armor.dontUseWreck", 0) == 0;
	}
	const Body* body = findBody(object);
	if (!body || !body->vehicle || body->wreckTime < 0 || isTitan(object)) {
		return false;
	}
	const auto& t = *o->objectTemplate();
	const float delay = number(t, "armor.wreckDelay", 0);
	return number(t, "armor.dontUseWreck", 0) == 0 && (delay <= 0.01f || body->wreckAge >= delay);
}

float GameWorld::timeToLiveLeft(uint32_t object) const
{
	const auto it = m_abandonment.find(object);
	return it == m_abandonment.end() ? -1.0f : it->second.left;
}

// The abandoned vehicle's check (0x005c8ba0, event 0x1d). In use (a seat
// taken, 0x005c8b40) it looks again in 5 s; by its spawner (an
// ObjectSpawner, class 0x94a1, nearer than the spawner's `distance`, its
// template's slot 0x4c) it looks again in 5 s with the countdown back at
// timeToLive; with a living soldier on foot within three times its
// armor.explosionRadius (the Armor template's slot 0x98, +0xfc) in 5 s.
// Otherwise every half second the countdown loses 0.5, and once it is
// out the vehicle loses 0.5 x the spawner's +0x2f0 hit points each time
// (25: nothing sets the 50 at +0x2f0, 0x005af920), or 0.5 without its
// spawner, through the game logic's damage (slot 0xe4, 0x004c0e40) with no
// attacker, until it is destroyed.
void GameWorld::stepAbandoned()
{
	for (auto it = m_abandonment.begin(); it != m_abandonment.end();) {
		world::Object* object = m_objects.find(it->first);
		Body* body = findBody(it->first);
		if (!object || object->destroyed() || (body && body->wreckTime >= 0)) {
			it = m_abandonment.erase(it);
			continue;
		}
		Abandonment& a = it->second;
		++it;
		if (m_time + 1e-6 < a.nextCheck) {
			continue;
		}
		const physics::Vec3 at {object->position().x, object->position().y, object->position().z};
		// In use: a seat taken, or a Titan (0x005c8b40 asks the Titan sync first).
		if (isTitan(it->first) || (body && std::any_of(body->occupants.begin(), body->occupants.end(), [](int p) { return p >= 0; }))) {
			a.nextCheck = m_time + 5;
			continue;
		}
		const world::Object* spawner = m_objects.find(a.spawner);
		const world::ObjectTemplate* spawnerTemplate = spawner ? spawner->objectTemplate() : nullptr;
		if (spawnerTemplate && !sameName(spawnerTemplate->typeName(), "ObjectSpawner")) {
			spawnerTemplate = nullptr;
		}
		if (spawnerTemplate && distance(object->position(), spawner->position()) < number(*spawnerTemplate, "distance", 50)) {
			a.nextCheck = m_time + 5;
			a.left = a.timeToLive;
			continue;
		}
		const world::ObjectTemplate* t = object->objectTemplate();
		const float reach = t ? number(*t, "armor.explosionRadius", 0) * 3.0f : 0.0f;
		bool watched = false;
		for (const auto& owned : m_players) {
			const world::Object* soldier = m_objects.find(owned->object);
			if (!owned->alive || owned->manDown || owned->vehicle || !soldier) {
				continue;
			}
			const physics::Vec3 p {soldier->position().x, soldier->position().y + 1, soldier->position().z};
			if (physics::lengthSquared(p - at) < reach * reach) {
				watched = true;
				break;
			}
		}
		if (watched) {
			a.nextCheck = m_time + 5;
			continue;
		}
		a.nextCheck = m_time + 0.5;
		a.left -= 0.5f;
		if (a.left <= 0) {
			loseHitPoints(object->id(), spawnerTemplate ? 0.5f * 50.0f : 0.5f, -1);
		}
	}
}

// holdObject (the end of 0x005af230): while the spawner holds its last
// spawn, the object's armour standing and its first Engine (0x005ad420)
// turning at under 0.1 (+0x25c), its node's motion is stopped (slot 0x148)
// and the object put at the spawner's matrix moved by spawnOffset. With no
// Engine, a wreck, or the engine running, the hold ends: the node is put
// to sleep (slot 0x154 with 0) at rest (the spawner's parent's velocity at
// it, nothing for a placed spawner) and the vehicle's hold flag cleared
// (interface 0xc4c5 slot 0xc8). The rewrite's vehicles without an engine
// model (not newCar2) take the driver's throttle for the engine's turning.
void GameWorld::holdSpawned(ObjectSpawner& spawner)
{
	if (!spawner.holding()) {
		return;
	}
	world::Object* object = m_objects.find(spawner.lastSpawned());
	if (!object) {
		return;
	}
	Body* body = findBody(object->id());
	const world::ObjectTemplate* t = object->objectTemplate();
	bool release = !t || object->destroyed() || (body && body->wreckTime >= 0) || firstEngineType(*t) < 0;
	if (!release && body) {
		if (body->vehicle) {
			release = std::fabs(body->vehicle->rpm()) >= 0.1f;
		} else if (!body->occupants.empty() && body->occupants[0] >= 0) {
			const Player* driver = findPlayer(body->occupants[0]);
			release = driver && std::fabs(driver->input.throttle) >= 0.1f;
		}
	}
	if (release) {
		spawner.stopHolding();
		if (body) {
			body->held = false;
			if (body->vehicle) {
				body->vehicle->keepWheels(); // the last collision pass still left it out
			}
			sleep(*body);
			// Each held tick's slot 0x148(0) left gravity waiting (0x006c614b); slot 0x154 doesn't clear it.
			body->body.acceleration.y = physics::tuning::kGravity * body->body.gravityModifier;
			if (body->collisionWrecked) {
				wake(*body); // release must not pin the replacement wreck above its supports
			}
			// At rest on the spawner's parent: a Titan's motion goes with it.
			for (const Titan& titan : m_titans) {
				for (const Titan::Spawn& carried : titan.carried) {
					if (carried.object == spawner.object().id()) {
						body->body.velocity = titan.velocity;
					}
				}
			}
		}
		return;
	}
	const world::Vec3& p = spawner.object().position();
	const world::Vec3& offset = spawner.settings().spawnOffset;
	object->setPosition({p.x + offset.x, p.y + offset.y, p.z + offset.z});
	object->setRotation(spawner.object().rotation());
	if (body) {
		body->body.position = {p.x + offset.x, p.y + offset.y, p.z + offset.z};
		body->body.rotation = physics::Mat3::fromYawPitchRoll(
			{spawner.object().rotation().x, spawner.object().rotation().y, spawner.object().rotation().z});
		body->body.velocity = {};
		body->body.angularVelocity = {};
		body->body.acceleration = {};
		body->body.torque = {};
		body->body.impulse = {};
		body->body.angularImpulse = {};
		// Its node's motion stopped (slot 0x148): no step and no mover until
		// it is let go; its engines still run (stepPhysics).
		body->held = true;
		if (body->vehicle) {
			body->vehicle->keepWheels(); // no collision pass while held
		}
		body->response = physics::ContactResponse {}; // no contact outlives the hold
		body->lastPosition = body->body.position; // the step it is let go in sweeps from here
	}
}

// A player's firearms go with it (its kit's objects deleted): what they
// left in the world (0x005f1cc0, each firearm's rounds still alive) is
// removed keepProjectiles seconds later: its rounds and mines, its hubs and
// deployables (the gadget's own setting).
void GameWorld::keepProjectilesOf(int id)
{
	if (Player* player = findPlayer(id)) {
		player->inWorld.clear(); // the firearms' lists go with them
	}
	for (Projectile& p : m_projectiles) {
		if (p.player == id && p.alive && p.keepLeft < 0) {
			p.keepLeft = std::max(p.keepProjectiles, 0.0f);
		}
		if (p.player == id) {
			p.player = -1; // its handle on him is empty (0x005b4810, 0x006fa49d): the id goes to the next player
		}
	}
	for (const Supply& supply : m_supplies) {
		if (supply.owner == id) {
			m_keptObjects.push_back({m_time + keepOf(supply.gadget), supply.object});
		}
	}
	for (auto it = m_deployed.begin(); it != m_deployed.end();) {
		const auto deployed = it++;
		if (deployed->first.first != id) {
			continue;
		}
		// A kit's sentry gun waits for its kit.
		if (!m_sentryKits.count(deployed->second)) {
			m_keptObjects.push_back({m_time + keepOf(deployed->first.second), deployed->second});
		}
		// No one's from now on: the id goes to the next player.
		for (Drone& sentry : m_sentryGuns) {
			if (sentry.object == deployed->second) {
				sentry.owner = -1;
			}
		}
		auto node = m_deployed.extract(deployed);
		node.key().first = -1;
		m_deployed.insert(std::move(node));
	}
}

float GameWorld::keepOf(const std::string& gadget) const
{
	const world::ObjectTemplate* t = m_templates.find(gadget);
	return t ? std::max(FireArmSettings::fromTemplate(*t).keepProjectiles, 0.0f) : 5.0f;
}

void GameWorld::stepKeptObjects()
{
	// A kit gone (its time on the ground up, or lost with its wearer)
	// releases its firearms: the deployer's sentry gun gets event 0x21
	// keepProjectiles later (0x005f1cc0), which deletes it (0x0063c6a0).
	for (auto it = m_sentryKits.begin(); it != m_sentryKits.end();) {
		if (m_objects.find(it->second)) {
			++it;
			continue;
		}
		for (const auto& [key, object] : m_deployed) {
			if (object == it->first) {
				m_keptObjects.push_back({m_time + keepOf(key.second), object});
			}
		}
		it = m_sentryKits.erase(it);
	}
	for (auto it = m_keptObjects.begin(); it != m_keptObjects.end();) {
		if (it->first > m_time) {
			++it;
			continue;
		}
		const uint32_t object = it->second;
		it = m_keptObjects.erase(it);
		if (!removeDeployed(object) && m_objects.find(object)) {
			m_objects.remove(object); // a hub: stepAbilities drops its supply
			m_hitPoints.erase(object);
		}
	}
}

// A destroyed deployable (a shot-down shield) is gone at once.
bool GameWorld::removeDeployed(uint32_t object)
{
	for (auto it = m_deployed.begin(); it != m_deployed.end(); ++it) {
		if (it->second == object) {
			m_objects.remove(object);
			m_hitPoints.erase(object);
			m_deployed.erase(it);
			return true;
		}
	}
	return false;
}

// A vehicle's end: its own explosion (armor.explosion*: the FAV's 300
// over 6 m), everyone aboard dies, and the wreck stays for
// armor.timeToStayAsWreck seconds.
void GameWorld::destroyedGameEvent(const world::ObjectTemplate& destroyed)
{
	const int event = integer(destroyed, "Radio.destroyedGameEvent", -1);
	if (event == -1) {
		return;
	}
	for (const auto& spawner : m_spawners) {
		spawner->gameEvent(event);
	}
	for (const auto& spawner : m_newSpawners) {
		spawner->gameEvent(event);
	}
}

void GameWorld::destroyVehicle(Body& body, int attacker)
{
	world::Object* object = m_objects.find(body.object);
	if (!object || body.wreckTime >= 0) {
		return;
	}
	const world::ObjectTemplate& t = *object->objectTemplate();
	object->setDestroyed(true);
	// The wreck (0x00652380): it stands timeToStayAsWreck (20 by default,
	// the template's +0x158) while its armour drains to -wreckHitPoints by
	// wreckHitPoints / (timeToStayAsWreck x 30) a tick, three times that
	// with the AI running in a single-player or co-op mode and the object
	// mobile (every vehicle body is; wreckDrainsFast); drained (or its time up) it
	// fades for timeToStayAfterDestroyed (+0x15c, 0) and goes. With
	// canBeDestroyed 0 or a time of -1 it never drains.
	const float stay = number(t, "armor.timeToStayAsWreck", 20);
	const float after = std::max(0.0f, number(t, "armor.timeToStayAfterDestroyed", 0));
	const bool drains = number(t, "armor.canBeDestroyed", 1) != 0 && stay != -1;
	body.wreckAge = 0;
	body.wreckDrain = drains ? stay / (wreckDrainsFast() ? 3.0f : 1.0f) : 0;
	body.wreckTime = drains ? body.wreckDrain + after : 1e30f;
	// A spectacular death (+0x250 as the death finds it: a hit before the
	// killing one, since the armour's last update): with
	// destroyOnSpectacularDeath (+0x165) the armour's next update starts
	// the level's effects and removes the object, no wreck and no blast
	// (0x006541b2 sets +0x251 and returns, 0x00654d80 -> 0x006549a0,
	// 0x00651db0); with
	// hideChildrenOnSpectacularDeath (+0x164) the wreck's mesh shows its
	// first part alone (0x00651c60: the other parts' matrices zero).
	// shortcut: that one still goes by the killing hit; 0x00651d00 reads
	// the same +0x250, to do with the effects' list (0x00655621).
	if (body.struckSpectacular && number(t, "armor.destroyOnSpectacularDeath", 0) != 0) {
		body.wreckTime = 0;
		body.wreckDrain = 0;
		body.destroyNow = true;
	} else if (body.spectacular && number(t, "armor.hideChildrenOnSpectacularDeath", 0) != 0) {
		body.hideChildren = true;
		m_hiddenChildren.insert(body.object);
	}
	raise("VehicleDestroyed", {ScriptValue::object(body.object), ScriptValue::player(attacker)});
	destroyedGameEvent(t);
	if (body.vehicle) {
		body.vehicle->setInput({});
	}
	for (const int occupant : body.occupants) {
		if (Player* aboard = findPlayer(occupant)) {
			kill(*aboard, findPlayer(attacker), 0);
		}
	}
	ProjectileSettings blast;
	blast.explosionDamage = number(t, "armor.explosionDamage", 0);
	blast.explosionRadius = number(t, "armor.explosionRadius", 0);
	blast.explosionMaterial = integer(t, "armor.explosionMaterial", 0);
	blast.explosionForce = number(t, "armor.explosionForce", 0); // +0x108 (0x0065432c)
	if (const auto effect = t.settings().find("armor.explosionEffect"); effect != t.settings().end()) {
		blast.endEffect = effect->second;
	}
	if (blast.explosionDamage > 0 && !body.destroyNow) { // 0x00654304
		// It leaves its own object out, which goes straight up by the force as it is, at most
		// explosionForceMax (+0x110): 0x00654476..0x006544dc, after the blast there; not a major actor.
		if (!body.majorActor) {
			wake(body);
			body.body.addForce({}, {0, std::min(blast.explosionForce, number(t, "armor.explosionForceMax", 10)), 0});
		}
		// Its giver is the armour's last shooter (0x0065431b), who may have been dropped as the killing hit's
		// (damage); its team the wreck's, the crew being out by now (0x004cd390): a body that is no control
		// object has none (0x004c0fd7). One wrecked by a blast waits for the rest of it: 1.51 deals a blast's
		// hits together, the next one's in the next flush (0x005a8d00).
		const int giver = attacker >= 0 ? attacker : body.lastShooter.player;
		const int team = body.controlObject ? std::max(0, lockTargetTeam(*object)) : 0;
		if (m_dealingBlast) {
			m_wreckBlasts.push_back({body.body.position, blast, giver, body.object, team});
		} else {
			explode(body.body.position, blast, giver, 0, body.object, 0, nullptr, team);
		}
	}
	// The UAV's wreck: 0x00654120 sends the object message 0x18 (slot
	// 0x100), and UAVVehicle's handler (slot 64, 0x005a2130) has the UAV
	// manager delete it (0x005a1d90: ECGameLogicGLUAVVehicleDestroyed, the
	// object manager's slot 0x14), so it neither falls nor drains as a
	// wreck: no wreck blast, no level -100. The armour's level effects of
	// the wreck (0x00653d40 at the function's end: level 0,
	// e_sfx_exp_close and e_vexp_generic_small) are left in the world
	// where it was. The rewrite deletes it in this tick's armour step, as
	// destroyNow does (a spectacular death with destroyOnSpectacularDeath,
	// which returns before the message and goes the same way through
	// 0x00654d80; the manager lets it go, 0x005a20f0, slot 8).
	if (body.uav) {
		body.destroyNow = true;
	}
}

// The engine's generator step pair (0x0042b230: two rounds of a
// Park-Miller-style step, 0x5e30 then 0x661f, by Schrage's method).
static int32_t engineHash(int32_t x)
{
	const auto step = [](int32_t v, uint32_t multiplier) {
		const uint32_t low = (static_cast<uint32_t>(v) & 0xffffu) * multiplier;
		const int32_t high = (v >> 16) * static_cast<int32_t>(multiplier) + (static_cast<int32_t>(low) >> 16);
		int32_t out = static_cast<int32_t>((static_cast<uint32_t>(high) & 0x7fffu) * 0x10000u
			+ static_cast<uint32_t>(high >> 15) - 0x7fffffffu + (low & 0xffffu));
		if (out < 0) {
			out = static_cast<int32_t>(static_cast<uint32_t>(out) + 0x7fffffffu);
		}
		return out;
	};
	return step(step(x, 0x5e30u), 0x661fu);
}

bool GameWorld::spectacularHit(uint32_t id, float before, float after, float hitPoints)
{
	const float amount = before - after;
	const int32_t h = engineHash(static_cast<int32_t>(id & 0x7fffffffu));
	const int32_t k = ((h | 0x80) >> 7) + 1;
	if (static_cast<int>(std::ceil(static_cast<double>(k) * static_cast<double>(1.7881393e-07f))) != 3) {
		return false;
	}
	if (std::fabs(after - amount) > hitPoints * 0.2f) {
		return true;
	}
	return hitPoints * 0.25f < amount;
}

int GameWorld::armorPercent(float hitPoints, float maxHitPoints, float wreckHitPoints)
{
	const float of = hitPoints < 0 ? wreckHitPoints : maxHitPoints;
	if (!(of > 0)) {
		return 0;
	}
	// _ftol's out-of-range result (0x80000000) for the force field's 1e10 loss.
	const float percent = std::ceil(hitPoints / of * 100.0f);
	return percent >= -2147483648.0f && percent < 2147483648.0f ? static_cast<int>(percent) : INT32_MIN;
}

GameWorld::ArmorEffectStep GameWorld::armorEffectStep(const std::vector<int>& levels, int before, int now, int current,
	int& group)
{
	if (levels.empty() || before == now) {
		return ArmorEffectStep::Keep;
	}
	if (levels.front() < now) {
		return current != kNoArmorEffect ? ArmorEffectStep::Stop : ArmorEffectStep::Keep;
	}
	int lowest = levels.front();
	bool passed = false;
	for (const int level : levels) {
		if (level < now) {
			break;
		}
		lowest = level;
		passed = passed || level < before;
	}
	if (!passed || lowest == current) {
		return ArmorEffectStep::Keep;
	}
	group = lowest;
	return ArmorEffectStep::Start;
}

// armor.addArmorEffect / addArmorEffectSpectacular <level> <effect>
// <position> <rotation> (WorldConsole: "armor.addArmorEffect.list" and
// "armor.addArmorEffectSpectacular.list"; the template keeps one map of
// levels, each with its plain and spectacular lists, 0x00652190 /
// 0x006521b0, the save 0x00620xxx telling them apart by a bit set at
// +0x3c), highest level first.
const GameWorld::ArmorEffectList& GameWorld::armorEffectList(const world::ObjectTemplate& t)
{
	const auto known = m_armorEffectLists.find(&t);
	if (known != m_armorEffectLists.end()) {
		return known->second;
	}
	ArmorEffectList& list = m_armorEffectLists[&t];
	list.maxHitPoints = number(t, "armor.maxHitPoints", 0);
	list.hitPoints = number(t, "armor.hitPoints", list.maxHitPoints);
	list.wreckHitPoints = number(t, "armor.wreckHitPoints", 10); // the template's 10 (0x00630040, +0xc0)
	for (const bool spectacular : {false, true}) {
		const auto it = t.settings().find(spectacular ? "armor.addArmorEffectSpectacular.list" : "armor.addArmorEffect.list");
		if (it == t.settings().end()) {
			continue;
		}
		const std::string& text = it->second;
		size_t from = 0;
		while (from < text.size()) {
			const size_t end = std::min(text.find(';', from), text.size());
			char effect[128] = {}, position[64] = {}, turn[64] = {};
			int level = 0;
			if (std::sscanf(text.substr(from, end - from).c_str(), "%d %127s %63s %63s", &level, effect, position, turn) == 4) {
				list.effects.push_back({level, effect, parseVec3(position), physics::Mat3::fromYawPitchRoll(parseVec3(turn)),
					spectacular});
			}
			from = end + 1;
		}
	}
	std::stable_sort(list.effects.begin(), list.effects.end(),
		[](const ArmorEffectList::Effect& a, const ArmorEffectList::Effect& b) { return a.level > b.level; });
	for (const ArmorEffectList::Effect& effect : list.effects) {
		list.levels.push_back(effect.level);
	}
	return list;
}

// A vehicle's armour effects after its hit points moved to `hitPoints`
// (0x006549a0 through 0x00654730, as titanArmorEffects does for a
// Titan's parts): the percents before and now pick the group; a
// spectacular last hit (+0x250) takes the level's spectacular list when it
// has one. Levels 0 and -100 are left in the world where the vehicle is
// (+0x188), the others follow it (slot 0xf0) at their offsets.
void GameWorld::armorEffectsAfterDamage(Body& body, float hitPoints)
{
	const world::Object* object = m_objects.find(body.object);
	if (!object || !object->objectTemplate()) {
		return;
	}
	ArmorEffectState state {body.effectHitPoints, body.effectLevel, body.effectsAttached, body.effectsSeen};
	armorEffectsAfter(armorEffectList(*object->objectTemplate()), state, body.object, body.body.position,
		body.body.rotation, body.spectacular, hitPoints);
}

void GameWorld::armorEffectsAfter(const ArmorEffectList& list, ArmorEffectState state, uint32_t anchor,
	const physics::Vec3& at, const physics::Mat3& turn, bool spectacularHit, float hitPoints)
{
	if (!state.seen) {
		state.seen = true;
		state.hitPoints = list.hitPoints;
	}
	const int before = armorPercent(state.hitPoints, list.maxHitPoints, list.wreckHitPoints);
	const int now = armorPercent(hitPoints, list.maxHitPoints, list.wreckHitPoints);
	state.hitPoints = hitPoints;
	int group = 0;
	const ArmorEffectStep step = armorEffectStep(list.levels, before, now, state.level, group);
	if (step == ArmorEffectStep::Keep) {
		return;
	}
	if (state.attached) {
		stopArmorEffects(anchor);
	}
	state.level = kNoArmorEffect;
	if (step == ArmorEffectStep::Stop) {
		return;
	}
	state.level = group;
	const bool spectacular = spectacularHit
		&& std::any_of(list.effects.begin(), list.effects.end(),
			[&](const ArmorEffectList::Effect& e) { return e.level == group && e.spectacular; });
	const bool world = group == 0 || group == -100;
	for (const ArmorEffectList::Effect& effect : list.effects) {
		if (effect.level != group || effect.spectacular != spectacular) {
			continue;
		}
		if (world) {
			m_effects.spawn(effect.effect, at + turn.transform(effect.position), effect.rotation * turn);
			continue;
		}
		if (!state.attached) {
			state.attached = true;
			m_armorAnchors.push_back(anchor);
		}
		m_effects.setAnchor(anchor, at, turn);
		m_effects.spawnAttached(effect.effect, anchor, effect.position, effect.rotation,
			effects::EffectManager::View::Any, kArmorEffectTag);
		// The bundle's objects with a geometry come with it (its children,
		// created by the template's slot 0x50), placed in the bundle.
		if (const world::ObjectTemplate* bundle = m_templates.find(effect.effect)) {
			for (const world::ChildTemplate& child : bundle->children()) {
				const world::ObjectTemplate* c = m_templates.find(child.name);
				if (c && sameName(c->typeName(), "SimpleObject") && !c->geometry().empty()) {
					const physics::Mat3 local = physics::Mat3::fromYawPitchRoll({child.rotation.x, child.rotation.y, child.rotation.z});
					m_armorMeshes.push_back({anchor, c,
						effect.position + effect.rotation.transform({child.position.x, child.position.y, child.position.z}),
						local * effect.rotation});
				}
			}
		}
	}
}

void GameWorld::stopArmorEffects(uint32_t anchor)
{
	m_effects.stopAttached(anchor, kArmorEffectTag);
	m_armorMeshes.erase(std::remove_if(m_armorMeshes.begin(), m_armorMeshes.end(),
							[anchor](const ArmorMesh& m) { return m.anchor == anchor; }),
		m_armorMeshes.end());
}

void GameWorld::armorEffectMeshes(std::vector<PlacedMesh>& out) const
{
	for (const ArmorMesh& mesh : m_armorMeshes) {
		physics::Vec3 at;
		physics::Mat3 turn;
		if (armorAnchorFrame(mesh.anchor, at, turn)) {
			out.push_back({mesh.objectTemplate, at + turn.transform(mesh.position), mesh.rotation * turn});
		}
	}
}

void GameWorld::staticArmorEffectsAfterDamage(uint32_t object, float hitPoints)
{
	const world::Object* o = m_objects.find(object);
	if (!o || !o->objectTemplate()) {
		return;
	}
	StaticArmorState& tracked = m_staticArmorEffects[object];
	ArmorEffectState state {tracked.hitPoints, tracked.level, tracked.attached, tracked.seen};
	const physics::Vec3 at {o->position().x, o->position().y, o->position().z};
	const physics::Mat3 turn = physics::Mat3::fromYawPitchRoll({o->rotation().x, o->rotation().y, o->rotation().z});
	armorEffectsAfter(armorEffectList(*o->objectTemplate()), state, object, at, turn, false, hitPoints);
}

// Each tick: the vehicles' hit points against what their effects last
// saw (any change: hits, burning, repairs, the scripts), a wreck's as they
// drain from 0 to -wreckHitPoints over its timeToStayAsWreck (the
// armour's wreck update, 0x00652380; the rewrite keeps no wreck hit
// points), and the attached effects moved with their vehicles.
void GameWorld::followArmorEffects()
{
	for (Body& body : m_bodies) {
		if (!armoured(body)) {
			continue;
		}
		const auto known = m_hitPoints.find(body.object);
		if (known == m_hitPoints.end() && !body.effectsSeen) {
			continue; // untouched
		}
		float now = known != m_hitPoints.end() ? known->second : body.effectHitPoints;
		if (body.wreckTime >= 0 && body.wreckDrain > 0) {
			const world::Object* object = m_objects.find(body.object);
			const float wreck = object && object->objectTemplate() ? armorEffectList(*object->objectTemplate()).wreckHitPoints : 0;
			now = std::min(now, 0.0f) - wreck * std::clamp(body.wreckAge / body.wreckDrain, 0.0f, 1.0f);
		}
		if (!body.effectsSeen || now != body.effectHitPoints) {
			armorEffectsAfterDamage(body, now);
		}
	}
	for (const CommanderAsset& asset : m_assets) {
		if (findBody(asset.object)) {
			continue;
		}
		const auto known = m_hitPoints.find(asset.object);
		const auto tracked = m_staticArmorEffects.find(asset.object);
		if (known == m_hitPoints.end() && (tracked == m_staticArmorEffects.end() || !tracked->second.seen)) {
			continue;
		}
		const float now = known != m_hitPoints.end() ? known->second : tracked->second.hitPoints;
		if (tracked == m_staticArmorEffects.end() || !tracked->second.seen || now != tracked->second.hitPoints) {
			staticArmorEffectsAfterDamage(asset.object, now);
		}
	}
	for (auto it = m_staticArmorEffects.begin(); it != m_staticArmorEffects.end();) {
		if (!m_objects.find(it->first)) {
			it = m_staticArmorEffects.erase(it);
		} else {
			++it;
		}
	}
	for (size_t i = 0; i < m_armorAnchors.size();) {
		const uint32_t anchor = m_armorAnchors[i];
		physics::Vec3 at;
		physics::Mat3 turn;
		if (!armorAnchorFrame(anchor, at, turn)) {
			stopArmorEffects(anchor);
			m_armorAnchors.erase(m_armorAnchors.begin() + static_cast<std::ptrdiff_t>(i));
			continue;
		}
		m_effects.setAnchor(anchor, at, turn);
		++i;
	}
}

// Where an armour's attached effects sit now: a vehicle's body, or one of
// the heavy IFV's cells (a child object: the effects are its children,
// 0x006549a0's slot 0xf0 on the cell) at its place on the vehicle.
bool GameWorld::armorAnchorFrame(uint32_t anchor, physics::Vec3& at, physics::Mat3& turn) const
{
	const Body* body = nullptr;
	const Body::Cell* cell = nullptr;
	if (shieldCell(anchor, body, cell)) {
		if (!m_objects.find(body->object)) {
			return false;
		}
		at = body->body.position + body->body.rotation.transform(cell->position);
		turn = cell->rotation * body->body.rotation;
		return true;
	}
	const world::Object* o = m_objects.find(anchor);
	if (!o) {
		return false;
	}
	if (body = findBody(anchor); body) {
		at = body->body.position;
		turn = body->body.rotation;
		return true;
	}
	if (isCommanderAsset(anchor)) {
		at = {o->position().x, o->position().y, o->position().z};
		turn = physics::Mat3::fromYawPitchRoll({o->rotation().x, o->rotation().y, o->rotation().z});
		return true;
	}
	return false;
}

// The tracer rounds' tracers (TracerLook), in groups by mesh, for the
// effects to draw (the tracer objects' own geometry, RendDX9's mesh
// particles; the blend is the rewrite's: added).
void GameWorld::placeTracers()
{
	const bool had = !m_tracerMeshes.empty();
	for (auto& group : m_tracerMeshes) {
		group.second.clear();
	}
	bool any = false;
	for (const PlacedTracerLook& placed : placedTracerLooks(m_projectiles)) {
		auto group = std::find_if(m_tracerMeshes.begin(), m_tracerMeshes.end(),
			[&](const auto& g) { return g.first == placed.geometry; });
		if (group == m_tracerMeshes.end()) {
			m_tracerMeshes.push_back({placed.geometry, {}});
			group = m_tracerMeshes.end() - 1;
		}
		// Keyed by its round: retail's tracer is an object, drawn between ticks.
		group->second.push_back({placed.look.position, placed.look.axes, 1.0f, {1, 1, 1, 1}, 1.0f, placed.serial});
		any = true;
	}
	if (any || had) {
		m_effects.setPlacedMeshes(any ? m_tracerMeshes : decltype(m_tracerMeshes) {});
		if (!any) {
			m_tracerMeshes.clear();
		}
	}
}

// hasRestrictedExit (0x005c7840): the seat's four places (0x005c71a0:
// soldierExitLocation, the same mirrored across x, altSoldierExitPosition
// and it mirrored; a place of zero length takes the vehicle's root
// PlayerControlObject's), in the seat's frame, 0.5 m up. A place is taken
// when nothing lies between the vehicle and it (0x006f2530, from
// exitRayStart's point), the ground is more than 0.5 m below it and a
// standing soldier fits there (interface 0xc4d7 slot 0x14, 0x00585d00 with
// pose 0 -> physics::soldierFits); then, for an air vehicle (the
// template's +0x3d0 2 or 3: VCAir, VCHelicopter) at once, else when there
// is something within 5 m below a point 0.25 m further out along the way
// from the vehicle's centre to it (the terrain's ray, slot 0x8c, then the
// objects', 0x006f2530). The last place that passed all but that is the
// fallback; with none the soldier stays in.
bool GameWorld::restrictedExit(const Body& body, const VehicleLayout& layout, int seat, physics::Vec3& at) const
{
	const SeatLayout& place = layout.seats[static_cast<size_t>(seat)];
	const SeatLayout* root = layout.seats.empty() ? nullptr : &layout.seats.front();
	const physics::Vec3& centre = body.body.position;
	bool fallback = false;
	physics::Vec3 kept;
	for (int i = 0; i < 4; ++i) {
		const bool alt = i >= 2;
		const SeatLayout* from = &place;
		physics::Vec3 local = alt ? place.altExitLocal : place.exitLocal;
		if (physics::lengthSquared(local) <= 0 && root) {
			from = root;
			local = alt ? root->altExitLocal : root->exitLocal;
		}
		if (physics::lengthSquared(local) <= 0) {
			continue;
		}
		if (i == 1 || i == 3) {
			local.x = -local.x;
		}
		physics::Vec3 p = centre + body.body.rotation.transform(from->frameAt + from->frameTurn.transform(local));
		p.y += 0.5f;
		if (!lineOfSight(exitRayStart(body, p), p, body.object)) {
			continue;
		}
		if (m_ground.height && !(m_ground.height(p.x, p.z) < p.y - 0.5f)) {
			continue;
		}
		// A stationary gun's own mesh is also the static world's (Body::fixed): not an obstacle to its own exit.
		if (!soldierFits(p, SoldierPose::Stand, 0, body.fixed ? body.object : 0)) {
			continue;
		}
		if (place.category == 2 || place.category == 3) {
			at = p;
			return true;
		}
		fallback = true;
		kept = p;
		physics::Vec3 out = p - centre;
		const float length = std::sqrt(physics::lengthSquared(out));
		const physics::Vec3 further = length > 1e-4f ? p + out * (0.25f / length) : p;
		if (!m_ground.height || m_ground.height(further.x, further.z) >= further.y - 5.0f
			|| !lineOfSight(further, further - physics::Vec3 {0, 5.0f, 0}, body.object)) {
			at = p;
			return true;
		}
	}
	if (fallback) {
		at = kept;
	}
	return fallback;
}

// Where a restricted exit's ray starts (0x005c6ff0): with the root's
// soldier collision LOD (slot 0xc4(2)), the place in the root's frame and
// the ray from it towards the root's origin; where that first meets the
// LOD's box (slot 0x54(2), the slab test 0x006ae680), back in the world.
// Inside the box, or without one, the root's position.
physics::Vec3 GameWorld::exitRayStart(const Body& body, const physics::Vec3& place)
{
	if (!body.hasSoldierBox) {
		return body.body.position;
	}
	const physics::Vec3 p = body.body.rotation.untransform(place - body.body.position);
	const physics::Vec3 d = p * -1.0f; // to the origin
	float enter = 0, leave = 1;
	const float o[3] = {p.x, p.y, p.z}, v[3] = {d.x, d.y, d.z};
	const float lo[3] = {body.soldierBoxMin.x, body.soldierBoxMin.y, body.soldierBoxMin.z};
	const float hi[3] = {body.soldierBoxMax.x, body.soldierBoxMax.y, body.soldierBoxMax.z};
	for (int k = 0; k < 3; ++k) {
		if (std::fabs(v[k]) < 1e-8f) {
			if (o[k] < lo[k] || o[k] > hi[k]) {
				return body.body.position;
			}
			continue;
		}
		float t0 = (lo[k] - o[k]) / v[k], t1 = (hi[k] - o[k]) / v[k];
		if (t0 > t1) {
			std::swap(t0, t1);
		}
		enter = std::max(enter, t0);
		leave = std::min(leave, t1);
	}
	if (enter > leave || enter <= 0) {
		return body.body.position; // no meeting, or the place is in the box
	}
	return body.body.position + body.body.rotation.transform(p + d * enter);
}

// Each tick: EMP wears off a step at a time; below armor.criticalDamage a
// vehicle burns down (hpLostWhileCriticalDamage a second); wrecks go when
// their time is up.
void GameWorld::stepVehicleDamage(float seconds)
{
	for (const auto& player : m_players) {
		if (player && player->empLevel > 0) {
			const world::Object* object = m_objects.find(player->object);
			const world::ObjectTemplate* t = object ? object->objectTemplate() : nullptr;
			player->empLevel = std::max(0.0f, player->empLevel - seconds / (t ? number(*t, "armor.empLevelTime", 5) : 5));
		}
	}
	for (Body& body : m_bodies) {
		world::Object* object = m_objects.find(body.object);
		if (!object || !armoured(body)) {
			continue;
		}
		const world::ObjectTemplate& t = *object->objectTemplate();
		if (body.empLevel > 0) {
			// 0x00652910: one step every empLevelTime (default 5 s).
			body.empLevel = std::max(0.0f, body.empLevel - seconds / number(t, "armor.empLevelTime", 5));
			if (body.vehicle) {
				body.vehicle->setInput({});
			}
		}
		if (body.destroyNow) {
			// destroyOnSpectacularDeath: the effects of the hit points now,
			// then gone (0x00654d80's first branch).
			armorEffectsAfterDamage(body, std::min(hitPoints(body.object), 0.0f));
			stopArmorEffects(body.object);
			m_objects.remove(body.object);
			continue;
		}
		if (body.wreckTime >= 0) {
			body.wreckTime -= seconds;
			body.wreckAge += seconds;
			if (!body.collisionWrecked && number(t, "armor.dontUseWreck", 0) == 0
				&& body.wreckAge >= number(t, "armor.wreckDelay", 0)) {
				// 0x006539f0, from the death itself (0x00654120, wreckDelay +0x160 at most 0.01) or event 0x27 after
				// the delay (0x00655320). Either way the instances only queue (0x006e5df0) for the end of the tick
				// (0x006daa00), after its collisions: here.
				wreckCollision(body);
			}
			if (body.wreckTime < 0) {
				// The wreck's armour has drained to -wreckHitPoints: its last
				// effects (level -100, left in the world) go off as it goes.
				armorEffectsAfterDamage(body, -armorEffectList(t).wreckHitPoints);
				stopArmorEffects(body.object);
				// Its own blast (0x00654120: at -wreckHitPoints, with
				// armor.wreckExplosionDamage +0x118 above 0): the server game
				// logic's slot 0xe8 at the object's position with
				// wreckExplosionRadius (+0x114), wreckExplosionMaterial
				// (+0x11c), wreckExplosionForce (+0x120), explosionYMod 1, its
				// own armour left out, no instigator (the camera shake's x
				// 0.1) and no hit object. (The giver, the armour's +0x24
				// handle, held 10 s for it by 0x00654266, isn't: no attacker.)
				if (const float wreckDamage = number(t, "armor.wreckExplosionDamage", 0); wreckDamage > 0) {
					ProjectileSettings blast;
					blast.explosionDamage = wreckDamage;
					blast.explosionRadius = number(t, "armor.wreckExplosionRadius", 0);
					blast.explosionMaterial = integer(t, "armor.wreckExplosionMaterial", 0);
					blast.explosionForce = number(t, "armor.wreckExplosionForce", 0);
					explode(body.body.position, blast, -1, 0, body.object);
				}
				m_hiddenChildren.erase(body.object);
				m_objects.remove(body.object); // the body goes with it (stepPhysics)
			}
			continue;
		}
		// What wears a vehicle down: burning below its critical damage,
		// lying upside down (by the second), and water.
		const float left = hitPoints(body.object);
		if (left <= 0) {
			continue;
		}
		// Each loss goes through the game logic's damage (slot 0xe4), as
		// retail's do, in its order: burn, upside down, water (0x00654e09..).
		const auto alive = [&] { return body.wreckTime < 0 && hitPoints(body.object) > 0; };
		// Critical burn (0x00654de9): seconds add up; at 1 s or more, at or
		// below criticalDamage (+0x150) with hpLostWhileCriticalDamage (+0x12c)
		// not 0, the rate x those seconds goes at once; either way they restart.
		body.criticalTime += seconds;
		if (body.criticalTime >= 1) {
			const float rate = number(t, "armor.hpLostWhileCriticalDamage", 0);
			if (left <= number(t, "armor.criticalDamage", 0) && rate != 0) {
				// No shooter of its own: the armour's last one takes it (0x004c106f), his two seconds start again.
				m_burning = true;
				m_damageWeapon = body.lastShooter.weapon;
				keepShooter(body.object, body.lastShooter.player);
				loseHitPoints(body.object, rate * body.criticalTime, body.lastShooter.player);
				m_damageWeapon.clear();
			}
			body.criticalTime = 0;
		}
		if ((body.lastShooter.left -= seconds) < 0) {
			body.lastShooter = {}; // 0x006551fe, after the burn
		}
		// Upside down (0x00652b10): tested once a second; with
		// hpLostWhileUpSideDown (+0x130) over 0.01, the body's up axis under
		// 0.3 of the world's (*0x00975eb8) while it rests on something
		// (0x00652800) is upside down. A test that finds it upright arms the
		// next; the first upside-down test after one only disarms, so the
		// damage starts one to two seconds after the roll.
		body.upsideDownTimer -= seconds;
		if (alive() && body.upsideDownTimer < 0) {
			body.upsideDownTimer = 1;
			if (const float lost = number(t, "armor.hpLostWhileUpSideDown", 0); lost > 0.01f) {
				if (body.body.rotation.transform({0, 1, 0}).y >= 0.3f || !restingOnSomething(body)) {
					body.uprightLastTest = true;
				} else if (body.uprightLastTest) {
					body.uprightLastTest = false;
				} else {
					loseHitPoints(body.object, lost, -1);
				}
			}
		}
		if (!alive()) {
			continue;
		}
		// Water (the armour's 0x006521d0): over armor.waterLevel (metres
		// over its centre; the flag +0x56) a timer starts at waterDamageDelay
		// (+0x13c, 3 s by default), past deepWaterLevel (+0x54) another at
		// deepWaterDamageDelay (+0x140, 1 s by default: as/eu_at 0.01, the
		// tanks, FAVs and others 0); each run out deals its whole
		// hpLostWhileInWater (+0x134) / hpLostWhileInDeepWater (+0x138) at
		// once through the game logic's damage (slot 0xe4) and starts again
		// at 1 s. The two run side by side.
		const float depth = m_hasWater ? m_waterLevel - body.body.position.y : -1;
		// (The delay and the amount are read only in the water: each tick
		// reads every vehicle's template.)
		const auto waterTick = [&](bool in, float& timer, const char* delay, float delayDefault, const char* amount) {
			if (!in) {
				timer = -1;
				return;
			}
			if (timer < 0) {
				timer = number(t, delay, delayDefault);
			}
			timer -= seconds;
			if (timer <= 0) {
				timer = 1;
				if (const float lost = number(t, amount, 0); lost > 0 && alive()) {
					loseHitPoints(body.object, lost, -1);
				}
			}
		};
		// The levels are signed, as retail adds them (0x006527a3: in water when
		// position.y + waterLevel is under the water's height): the shipped
		// -0.3 counts an origin up to 0.3 m over the water as in it.
		// Deep is tested only once in water (0x006527b2 returns before the +0x148 test): Belgrade's static_av
		// (-0.3 / -0.7) stands 0.56 m over the sea, out of water, so never deep.
		const bool inWater = depth > number(t, "armor.waterLevel", 1e9f);
		waterTick(inWater, body.waterTimer, "armor.waterDamageDelay", 3, "armor.hpLostWhileInWater");
		waterTick(inWater && depth > number(t, "armor.deepWaterLevel", 1e9f), body.deepWaterTimer,
			"armor.deepWaterDamageDelay", 1, "armor.hpLostWhileInDeepWater");
		body.struckSpectacular = false; // 0x0065523d, the update's end
	}
}

bool GameWorld::restingOnSomething(const Body& body) const
{
	const physics::Vec3& p = body.body.position;
	const float lowest = p.y - body.objectRadius;
	if (m_hasWater && m_waterLevel > lowest) {
		return true;
	}
	if (m_ground.height && m_ground.height(p.x, p.z) > lowest) {
		return true;
	}
	// 0x006f2530: the object met, past the body itself.
	return !lineOfSight(p, {p.x, p.y - 2 * body.objectRadius, p.z}, body.object);
}

std::vector<GameWorld::VehicleInfo> GameWorld::vehicleList()
{
	std::vector<VehicleInfo> list;
	for (Body& body : m_bodies) {
		const world::Object* object = body.vehicle ? m_objects.find(body.object) : nullptr;
		if (!object || !object->objectTemplate()) {
			continue;
		}
		const VehicleLayout& layout = vehicleLayout(*object->objectTemplate());
		// No EntryPoint (a silo's fixed body): no way in, so no seat free for the bots.
		const bool enterable = !layout.entries.empty();
		int free = 0;
		for (size_t i = 0; enterable && i < layout.seats.size(); ++i) {
			free += i >= body.occupants.size() || body.occupants[i] < 0 ? 1 : 0;
		}
		const bool driverFree = enterable && !layout.seats.empty() && (body.occupants.empty() || body.occupants[0] < 0);
		list.push_back({body.object, body.body.position, body.body.rotation.yawPitchRoll().x, free, driverFree,
			body.wreckTime < 0, // a wreck only: AIDLL 0x1006c520 has no EMP input, so an EMP never turns the crew out
			body.body.velocity, body.body.angularVelocity, body.body.rotation.rows[2], body.body.rotation.rows[0], {}, {}});
		if (!body.points.empty()) {
			physics::Vec3& lo = list.back().boxMin;
			physics::Vec3& hi = list.back().boxMax;
			lo = hi = body.points.front();
			for (const physics::Vec3& p : body.points) {
				lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
				hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
			}
		}
	}
	return list;
}

std::vector<GameWorld::VehicleInfo> GameWorld::mapObjects() const
{
	std::vector<VehicleInfo> list;
	const auto add = [&](uint32_t id, const physics::Vec3& position, float yaw, const physics::Vec3& velocity) {
		const world::Object* object = m_objects.find(id);
		if (!object || !object->objectTemplate()) {
			return;
		}
		for (const Body& body : m_bodies) {
			if (body.object == id && body.vehicle) {
				return; // in vehicleList
			}
		}
		VehicleInfo v {};
		v.object = id;
		v.position = position;
		v.yaw = yaw;
		v.working = true;
		v.velocity = velocity;
		v.cameraYaw = std::numeric_limits<float>::quiet_NaN();
		list.push_back(v);
	};
	for (const auto& [key, id] : m_deployed) {
		const world::Object* object = m_objects.find(id);
		if (object && object->objectTemplate() && sameName(object->objectTemplate()->typeName(), "PlayerControlObject")) {
			add(id, {object->position().x, object->position().y, object->position().z}, object->rotation().x, {});
		}
	}
	for (const Drone& drone : m_drones) {
		add(drone.object, drone.position, drone.yaw, drone.velocity);
		if (!list.empty() && list.back().object == drone.object) {
			list.back().cameraYaw = drone.gunYaw * 180.0f / 3.14159265f; // the gun bundle the camera rides
		}
	}
	// Titans use their own simulation rather than vehicle Bodies. Include
	// their roots so the shared HUD map pass can draw the authored icon.
	for (const Titan& titan : m_titans) {
		const world::Object* object = m_objects.find(titan.object);
		if (object) {
			add(titan.object, {object->position().x, object->position().y, object->position().z},
				object->rotation().x, titan.velocity);
		}
	}
	for (const Pod& pod : m_pods) {
		const world::Object* object = m_objects.find(pod.object);
		add(pod.object, pod.position, object ? object->rotation().x : 0.0f, pod.velocity);
	}
	// The soldiers' parachutes: of the same class as the pods, in the list as a PlayerControlObject is (0x005cf6d0).
	for (const Body& body : m_bodies) {
		if (findParachute(body.object)) {
			add(body.object, body.body.position, body.body.rotation.yawPitchRoll().x, body.body.velocity);
		}
	}
	return list;
}

std::vector<GameWorld::WeaponAmmo> GameWorld::weaponAmmo(int id) const
{
	std::vector<WeaponAmmo> list;
	const Player* player = findPlayer(id);
	if (!player || !player->alive) {
		return list;
	}
	for (size_t i = 0; i < player->carried.size(); ++i) {
		const Player::Carried& c = player->carried[i];
		const FireArm* weapon = c.weapon ? c.weapon.get()
			: static_cast<int>(i) == player->inHand ? player->weapon.get() : nullptr;
		if (!weapon) {
			// Not taken in hand yet: as the kit gives it (with the unlocks'
			// extra ammunition, as the ammo comp is made).
			const world::ObjectTemplate* t = m_templates.find(c.name);
			if (t) {
				const FireArmSettings settings = withExtraAmmo(*player, *t);
				list.push_back({c.name, settings.roundsInAll(), settings.magSize, settings.nrOfMags, settings.magSize,
					settings.spareMagazines(), static_cast<int>(i) == player->inHand});
			}
			continue;
		}
		const FireArmSettings& settings = weapon->settings();
		list.push_back({c.name, weapon->roundsInAll(), settings.magSize, settings.nrOfMags, weapon->roundsInMag(),
			weapon->magsLeft(), static_cast<int>(i) == player->inHand});
	}
	return list;
}

// The PlayerControlObject's input filter (0x005ca2e0) on the driver's
// throttle and steering (inputs 3 and 0; roll and pitch, 2 and 1, too):
// - EMP (an armour with takesEmpDamage and a level, rounded up, above 0,
//   slot 0x14c): x (1 - level / empDamageNumStep); 0, 1/3 and 2/3 at levels
//   3, 2 and 1 with the default 3 steps. With an autoControllerTemplateName
//   (template +0x298 slot 0x110) all inputs go above level 1 instead.
// - Critical damage: with scaleInputOnCriticalDamage, while the armour is
//   below its criticalDamage (slot 0x5c), x criticalDamageScaleModifier.
// (A child seat's own armour, walked to first, scales mouse look too.)
float GameWorld::driverInputScale(float empLevel, float hitPoints, const world::ObjectTemplate& t)
{
	float scale = 1;
	const int level = static_cast<int>(std::ceil(empLevel));
	if (integer(t, "armor.takesEmpDamage", 0) != 0 && level > 0) {
		const auto controller = t.settings().find("autoControllerTemplateName");
		if (controller != t.settings().end() && !controller->second.empty()) {
			if (level > 1) {
				return 0;
			}
		} else {
			const int steps = std::max(1, integer(t, "armor.empDamageNumStep", 3));
			scale *= std::max(0.0f, 1 - static_cast<float>(level) / static_cast<float>(steps));
		}
	}
	const float critical = number(t, "armor.criticalDamage", 0);
	const float left = hitPoints;
	if (integer(t, "scaleInputOnCriticalDamage", 0) != 0 && critical > 0 && left >= 0 && left < critical) {
		scale *= number(t, "criticalDamageScaleModifier", 1);
	}
	return scale;
}

VehicleInput GameWorld::driverInput(const SoldierInput& input, float scale, float lastLookPitch)
{
	VehicleInput driven;
	driven.throttle = input.throttle * scale;
	driven.steer = input.strafe * scale;
	driven.roll = std::clamp(input.turn / 5.0f + input.rollAxis, -1.0f, 1.0f) * scale;
	driven.pitch = (input.hasPitch ? std::clamp(input.pitch, -1.0f, 1.0f)
								   : std::clamp(-(input.aimPitch - lastLookPitch) / 5.0f + input.pitchAxis, -1.0f, 1.0f))
		* scale;
	driven.crouch = input.pose == SoldierPose::Crouch ? 1.0f : 0.0f;
	driven.sprint = input.sprint;
	driven.boost = input.wantsSprint(); // the player's own throttle: the scale is the PCO's (0x005ca2e0)
	return driven;
}

GameWorld::LoneVehicle::LoneVehicle() : m_body(std::make_unique<Body>()) {}
GameWorld::LoneVehicle::~LoneVehicle() = default;

physics::RigidBody& GameWorld::LoneVehicle::body() { return m_body->body; }
const physics::RigidBody& GameWorld::LoneVehicle::body() const { return m_body->body; }
const Vehicle* GameWorld::LoneVehicle::vehicle() const { return m_body->vehicle.get(); }

GameWorld::LoneVehicle::State GameWorld::LoneVehicle::save() const
{
	State s;
	s.body = m_body->body;
	s.response = m_body->response;
	if (m_body->vehicle) {
		s.vehicle = std::make_shared<const Vehicle>(*m_body->vehicle);
	}
	s.sleep = m_body->sleep;
	s.submerged = m_body->submerged;
	s.support = m_body->support;
	return s;
}

void GameWorld::LoneVehicle::restore(const State& s)
{
	m_body->body = s.body;
	m_body->response = s.response;
	if (s.vehicle && m_body->vehicle) {
		*m_body->vehicle = *s.vehicle;
	}
	m_body->sleep = s.sleep;
	m_body->submerged = s.submerged;
	m_body->support = s.support;
}

std::unique_ptr<GameWorld::LoneVehicle> GameWorld::makeLoneVehicle(const world::ObjectTemplate& t,
	const physics::Vec3& position, const physics::Mat3& rotation)
{
	if (!m_collisionTemplates || !m_files || !flag(t, "hasMobilePhysics", false)) {
		return nullptr;
	}
	std::unique_ptr<LoneVehicle> lone(new LoneVehicle());
	Body& b = *lone->m_body;
	if (!buildBody(t, 0, position, rotation, b) || !b.vehicle) {
		return nullptr;
	}
	b.body.position = position; // where the server has it, not lifted
	b.occupants = {0};          // driven: its engines run as an occupied vehicle's
	return lone;
}

void GameWorld::stepLoneVehicle(LoneVehicle& lone, const VehicleInput& driver, float seconds)
{
	Body& b = *lone.m_body;
	if (!b.vehicle || !m_ground.height) {
		return;
	}
	m_predicting = true;
	b.vehicle->setInput(driver);
	if (stepBody(b, seconds)) {
		b.rootSolvedBeforeWheels = false;
		collideMover(b, m_bodies.size(), seconds);
		partsMove(b, m_bodies.size(), seconds);
		if (!b.rootSolvedBeforeWheels) {
			b.response.solve(b.body);
		}
		if (walker(b)) {
			b.legsResponse.solveLegs(b.body);
		}
		solveParts(b);
		if (walker(b)) {
			b.vehicle->legsDrive(b.body);
		}
	}
	m_predicting = false;
}

int GameWorld::empLevel(uint32_t vehicle) const
{
	for (const std::vector<Drone>* list : {&m_drones, &m_sentryGuns}) {
		for (const Drone& drone : *list) {
			if (drone.object == vehicle) {
				return static_cast<int>(std::ceil(drone.empLevel));
			}
		}
	}
	for (const Body& body : m_bodies) {
		if (body.object == vehicle) {
			return static_cast<int>(std::ceil(body.empLevel)); // 0x00652a00
		}
	}
	return 0;
}

// A shock that reaches downed soldiers (damageMandownSoldiers): one with
// a ResurrectCollisionComp (collision.resurrectDamage, the
// defibrillator's) revives a teammate when its resurrect damage times the
// material cell is above 0 (0x004c1960); otherwise, and from an enemy, it
// finishes the body off. (0x004c1960's man-down branch reads no team; the
// team test is the rewrite's, as the caller's 0x005a3bd0 side of it is not
// traced.)
void GameWorld::shockDowned(Player& victim, const ProjectileSettings& shock, float amount, uint32_t surfaceMaterial,
	int attacker)
{
	const float mod = m_materials ? m_materials->damageMod(static_cast<uint32_t>(shock.material), surfaceMaterial) : 1.0f;
	Player* medic = findPlayer(attacker);
	if (shock.resurrect && medic && medic->team == victim.team) {
		if (shock.resurrectDamage * mod > 0) {
			revive(victim, medic, shock.restoreHitPoints);
		}
		return;
	}
	// The paddles' hit (game logic slot 0x100, 0x004ba5c0) goes on to
	// 0x005a3bd0 only for a teammate on a downed body or an enemy on a
	// standing one: an enemy's shock leaves a downed body as it is.
	if (shock.resurrect && medic && medic->team != victim.team) {
		return;
	}
	if (amount * mod > 0) {
		finishDeath(victim);
	}
}

// The fire comp's projectile creation (0x005f2bb0): unless a client's own
// predicted round (0x005f1440), with maxProjectilesInWorld above 0 the
// list drops its dead entries, then deletes the oldest rounds (the game's
// slot 0xa4 -> the object manager's delete, 0x006fdd90: no detonation)
// while the count is at the limit, and the new round joins the list. The
// firearm never refuses to fire. The list is the firearm instance's: a new
// kit's firearms start empty (keepProjectilesOf). Shipped: Unl_c4, the EMP
// and motion mines, the Beacon 5; the anti-personnel mine and unl_sonar 2;
// the sentry gun's deployer, Bp1_Decoy, Bp1_sonar, the drone detonators,
// the hubs and the portable shield 1 (the last four keep one per owner by
// their own paths); eu_aa / eu_av 8. destroyProjectilesOnDestroy (+0x80)
// has no reader besides its setter 0x004e34f2.
void GameWorld::limitInWorld(Player& player, const world::ObjectTemplate& firearm, Projectile& round)
{
	const int most = integer(firearm, "fire.maxProjectilesInWorld", 0);
	if (most <= 0 || round.visual) {
		return;
	}
	std::deque<uint32_t>& list = player.inWorld[firearm.name()];
	const auto find = [this](uint32_t serial) -> Projectile* {
		for (Projectile& p : m_projectiles) {
			if (p.serial == serial && p.alive) {
				return &p;
			}
		}
		return nullptr;
	};
	list.erase(std::remove_if(list.begin(), list.end(), [&](uint32_t serial) { return !find(serial); }), list.end());
	while (!list.empty() && static_cast<int>(list.size()) >= most) {
		if (Projectile* oldest = find(list.front())) {
			oldest->alive = false; // removed where it lies, without its effect
		}
		list.pop_front();
	}
	if (!round.serial) {
		round.serial = ++m_projectileSerial;
	}
	list.push_back(round.serial);
}

// A launch (0x005f31d0): the muzzle speed plus the root node's reported
// velocity (slot 0x64), the sum held to 1500 m/s (0x005f1310 with
// *0x00a71d1c, set to 1500 by 0x008e8200).
static physics::Vec3 launchVelocity(const physics::Vec3& carried, const physics::Vec3& muzzle)
{
	const physics::Vec3 v = carried + muzzle;
	const float speed2 = physics::lengthSquared(v);
	return speed2 > 1500.0f * 1500.0f ? v * (1500.0f / std::sqrt(speed2)) : v;
}

// A round leaves from the soldier's eyes along the aim.
void GameWorld::fire(const Player& player, float aimPitch)
{
	ambientShot(player); // the triggers' event 2
	missileAway(player);  // a locked round's "missile_away" (0x005e1ee0)
	Player& firer = const_cast<Player&>(player);
	const physics::SoldierBody& body = player.body;
	const float look = lookYaw(player);
	const float yaw = look * 3.14159265f / 180.0f;
	const float pitch = aimPitch * 3.14159265f / 180.0f;
	const physics::Vec3 straight {std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
	const physics::Vec3 right {std::cos(yaw), 0, -std::sin(yaw)};
	const physics::Vec3 up = physics::cross(straight, right);
	// The main round's deviation: the weapon's soldier deviation and a
	// bot's AI deviation (setAiDeviation) on top (0x005de980's end).
	const float mainDeviation =
		player.deviation.present ? firer.deviation.deviation() + (player.ai ? player.aiDeviation : 0.0f) : 0.0f;
	const world::ObjectTemplate* gun = m_templates.find(player.weaponTemplate);
	// A passenger's (a seat without a camera of its own) leaves from his
	// camera, the seat's crouch eye (seated is pose 1), carried by the
	// vehicle as its guns' rounds are; his body is a metre over the seat.
	physics::Vec3 seatedEye, carried = body.measuredVelocity;
	LadderView seatView;
	const Body* ride = player.vehicle ? findBody(player.vehicle) : nullptr;
	const bool seated = ride && seatedSoldierView(player.id, seatView);
	if (seated) {
		seatedEye = seatView.position + physics::Vec3 {0, player.eyeAboveBody, 0};
		carried = ride->reportedVelocity;
	}
	// A weapon without fire.fireInCameraDof (the launchers) fires from its
	// own matrix instead (0x005f1a20): the soldier's times its mesh1 bone,
	// which the animation sets as the weapon's local matrix each update
	// (0x005f06b0 -> slot 0xe8 with bone 54 of 1p_setup / 64 of 3p_setup,
	// both mesh1). Here for soldiers posed in third person (weaponPlace);
	// the one seen in first person keeps the camera (its 1P rig is the
	// view's). The direction stays the aim: retail's is the bone's forward
	// (0x005f31d0 takes the frame's +0x20 row), which native's 3P pose
	// does not follow closely enough at steep pitches.
	physics::Vec3 bonePlace;
	physics::Mat3 boneAxes;
	const bool fromBone = !seated && gun && !player.weapon->settings().thrown && number(*gun, "fire.fireInCameraDof", 0) == 0
		&& &player != m_player && player.id != firstPersonPlayer && player.weaponObject
		&& weaponPlace(player, bonePlace, boneAxes);
	// fire.batchSize projectiles (FireComp 0x005f31d0), the first the main
	// round, the rest sub-projectiles.
	const int batch = player.weapon->settings().batchSize;
	uint32_t wireLead = 0;
	for (int index = 0; index < batch; ++index) {
		physics::Vec3 direction = straight;
		// Each strays by the weapon's soldier deviation (0x005f5540): two
		// normal numbers x the deviation x 0.01 along the round's up and
		// right; each adds to the firing's build-up.
		if (player.deviation.present) {
			float alongUp = 0, alongRight = 0;
			const bool strays = batchDeviation(firer.deviation.fire, index > 0, mainDeviation, alongUp, alongRight);
			firer.deviation.fire.fired();
			if (strays) {
				direction = deviateVelocity(direction, right, up, 1, 1, alongUp, alongRight);
				direction = direction * (1 / std::sqrt(physics::lengthSquared(direction)));
			}
		}
		Projectile p;
		// A crouched or prone soldier shoots from its camera, easing to the pose's eye.
		const physics::Vec3 eye = seated ? seatedEye : body.position + physics::Vec3 {0, player.eyeAboveBody, 0};
		// The round's frame is the soldier's control object's (camera) place and axes, plus fire.projectileStartPosition
		// along its right, up and forward (slot 53 0x005f1a20 -> 0x005f1bcd; the rifles author none): no forward offset.
		p.origin = fromBone ? bonePlace : eye;
		if (gun) {
			if (const auto start = gun->settings().find("fire.projectileStartPosition"); start != gun->settings().end()) {
				const physics::Vec3 at = parseVec3(start->second);
				p.origin = fromBone ? bonePlace + boneAxes.transform(at) : eye + right * at.x + up * at.y + straight * at.z;
			}
		}
		p.position = p.origin;
		// The launch (0x005f31d0): the speed along the aim plus the root node's
		// reported velocity (slot 0x64, +0x78: the last step's displacement x 30,
		// 0 standing), the sum held to 1500 m/s (launchVelocity). A throw
		// (0x005e5720) sets its own: the speed x the throw's power (1, or the
		// soft throw's hold) plus the node's velocity (slot 0x58, +0x20).
		const physics::Vec3 muzzle = direction * (player.weapon->settings().velocity * player.weapon->throwPower());
		p.velocity = player.weapon->settings().thrown ? body.velocity + muzzle : launchVelocity(carried, muzzle);
		p.heading = direction;
		p.settings = player.projectile;
		if (player.weapon->settings().thrown && p.settings) {
			// The thrown object's frame and spin (0x005e5720's end); the round's
			// serial stands for its object id as the draws' seed.
			p.serial = ++m_projectileSerial;
			throwFrame(p, straight, player.weapon->settings().startRotation, player.weapon->settings().randomRotationSpeed,
				player.weapon->throwPower(), p.serial);
		}
		p.timeLeft = player.projectile->timeToLive.sample(m_random);
		p.shooter = player.object;
		p.player = player.id;
		p.weaponName = player.weaponTemplate;
		p.team = player.team;
		p.yaw = look;
		p.keepProjectiles = player.weapon->settings().keepProjectiles;
		// The distance counter's range, when on and at least a metre (0x005d4d80).
		p.burstDistance = player.burstDistance >= 1 ? static_cast<float>(player.burstDistance) : 0.0f;
		if (gun) {
			wireSettings(p, *gun);
			const auto system = gun->settings().find("target.targetSystem");
			// Put away, its LPTargetComp lets the round go (0x005e2320); fired
			// from the hip it is guided all the same (0x005e2e20).
			p.wireEndsWithWeapon = p.settings->seek == ProjectileSettings::Seek::Aim
				&& system != gun->settings().end() && sameName(system->second, "TSWireGuided");
			p.wireWeapon = player.weaponObject;
			p.wireVehicle = player.vehicle;
			limitInWorld(firer, *gun, p);
			if (p.wireEndsWithWeapon && batch > 1) {
				p.serial = p.serial ? p.serial : ++m_projectileSerial;
				p.wireLead = wireLead;
				wireLead = wireLead ? wireLead : p.serial;
			}
		}
		launchLocked(p, firer);
		// A tracer round (0x005f2bb0): its tracer starts at the muzzle as
		// drawn (the weapon's e_muzz place, else the round's start) and closes
		// on the round.
		if (!p.settings->tracerGeometry.empty() && player.weapon->takeTracer(p.settings->tracerInterval)) {
			p.tracer = true;
			p.tracerStart = p.origin;
			physics::Vec3 at;
			physics::Mat3 rotation;
			if (player.weaponObject && weaponPlace(player, at, rotation)) {
				const physics::Vec3 offset = at + rotation.transform(player.muzzleOffset) - p.origin;
				p.tracerOffset = physics::lengthSquared(offset) < 9 ? offset : physics::Vec3 {};
			}
		}
		m_projectiles.push_back(p);
	}
	// The third-person shot bundles (fireBundles: the muzzle flash, a
	// launcher's back blast), placed by the weapon's matrix times their own
	// as FireComp places them (0x005f25f0 -> 0x006acfa0), so they follow the
	// gun (their anchor is the weapon object, moved in followSoldier while
	// they burn); the systems shown in third person. Without a posed
	// skeleton, at the eyes along the aim.
	if (!player.muzzles.empty() && (localMuzzleEffects || &player != m_player) && player.id != firstPersonPlayer) {
		physics::Vec3 at;
		physics::Mat3 rotation;
		const bool placed = player.weaponObject && weaponPlace(player, at, rotation);
		if (placed) {
			m_effects.setAnchor(player.weaponObject, at, rotation);
			firer.muzzleUntil = m_time + 1.0;
		}
		for (const FireBundle& muzzle : player.muzzles) {
			if (placed) {
				m_effects.spawnAttached(muzzle.name, player.weaponObject, muzzle.position, muzzle.rotation,
					effects::EffectManager::View::ThirdPerson);
			} else {
				m_effects.spawn(muzzle.name, body.position + physics::Vec3 {0, 0.6f, 0} + straight * 0.8f,
					physics::Mat3::fromYawPitchRoll({look, -aimPitch, 0}));
			}
		}
	}
}

// One projectile of a batch's offset (0x005f5540, before its build-up
// grows): a sub-projectile strays by subProjectileDev and is kept (the
// component's +0xc / +0x10); the main round by its own deviation plus the
// last sub-projectile's (that of the previous firing: the main round comes
// first). False (no offset) at 0.01 or less.
bool GameWorld::batchDeviation(DeviationBuildUp& build, bool sub, float mainDeviation, float& alongUp, float& alongRight)
{
	const float deviation = sub ? build.subDev : mainDeviation;
	if (deviation <= 0.01f) {
		return false;
	}
	alongUp = m_gaussian.next(m_random) * deviation;
	alongRight = m_gaussian.next(m_random) * deviation;
	if (sub) {
		build.subUp = alongUp;
		build.subRight = alongRight;
	} else {
		alongUp += build.subUp;
		alongRight += build.subRight;
	}
	return true;
}

bool GameWorld::weaponPlace(const Player& player, physics::Vec3& at, physics::Mat3& rotation) const
{
	const world::Object* soldier = m_objects.find(player.object);
	const int node = player.weaponNodes.empty() ? -1 : player.weaponNodes[0];
	if (!soldier || node < 0 || static_cast<size_t>(node) >= player.worldPose.size()) {
		return false;
	}
	// The skeleton's model space (D3D row vectors) turned by the soldier's yaw.
	const anim::Matrix& m = player.worldPose[static_cast<size_t>(node)];
	physics::Mat3 local;
	for (size_t r = 0; r < 3; ++r) {
		local.rows[r] = {m[r * 4], m[r * 4 + 1], m[r * 4 + 2]};
	}
	rotation = local * physics::Mat3::fromYawPitchRoll({soldier->rotation().x, 0, 0});
	const float yaw = soldier->rotation().x * 3.14159265f / 180.0f;
	const float c = std::cos(yaw), s = std::sin(yaw);
	at = {soldier->position().x + m[12] * c + m[14] * s, soldier->position().y + m[13],
		soldier->position().z - m[12] * s + m[14] * c};
	return true;
}

namespace {

// A point of the soldier's model space (its skeleton's world matrices;
// D3D row vectors) in the world: the object stands at its feet, turned by
// its yaw (model +z is the facing (sin yaw, 0, cos yaw)).
physics::Vec3 modelToWorld(const world::Object& soldier, const physics::Vec3& v)
{
	const float yaw = soldier.rotation().x * 3.14159265f / 180.0f;
	const float c = std::cos(yaw), s = std::sin(yaw);
	return {soldier.position().x + v.x * c + v.z * s, soldier.position().y + v.y,
		soldier.position().z - v.x * s + v.z * c};
}

physics::Vec3 transformPoint(const anim::Matrix& m, const physics::Vec3& v)
{
	return {v.x * m[0] + v.y * m[4] + v.z * m[8] + m[12], v.x * m[1] + v.y * m[5] + v.z * m[9] + m[13],
		v.x * m[2] + v.y * m[6] + v.z * m[10] + m[14]};
}

} // namespace

// An explosion: the projectile's detonation hands it to the server game
// logic (serverGameLogic vtable 0x009294e8), slot 0xe8 (0x004ba7a0 ->
// 0x005a9090) for a blast and slot 0xec (0x004ba830 -> 0x005a7ab0) for an
// EMP (detonation.isEMPWeapon, read at 0x005e9300). Both do nothing but
// the end effect for explosionMaterial -1 (the detonation's default).
//
// A blast (0x005a9090) finds the objects within explosionRadius:
// - Soldiers (0x005a7530): three of the skeleton's bones are looked for
//   from the blast, the head (47) worth 0.5, bone 11 0.35 and bone 3
//   0.15 (table 0x00a01750); a bone is seen when the ray to it is clear,
//   or one from a point min(0.02 radius, 0.5) m beside the blast (below,
//   left, right, above; itself in sight of the blast). The sum is the
//   soldier's share. A directional charge reaches only soldiers in its
//   cone (0x005a6370: blastConeReaches).
// - Other armoured objects take a share of 1, measured to their centre,
//   all round a directional charge too (only the soldiers' loop asks).
// Damage (0x005a8900) = explosionDamage x falloff x share, x the cell of
// the explosion's material against the target's material in damage();
// 0.1 or less is dropped. The distance is the shorter of the two to the
// object's position (the soldier's physics origin, a metre over its
// feet), its height difference times explosionYMod; the falloff
// (0x005a61a0) is 1 within 0.2 of the radius (0x00a6aab4) and falls
// linearly to 0 at the radius.
// The push (0x005a66e0): explosionForce x falloff x share x the armour's
// explosionForceMod (armor.explosionForceMod, default 1 at the armor
// template's 0x10c; the soldiers' 25), at most explosionForceMax (0x110,
// default 10; the soldiers' 1000); a soldier's is then times 0.8 + 0.005
// x (rand % 100), and its speed counts against the maximum. Its way is
// the soldier's axis (right, up or forward) most along the line from the
// blast plus that line, made a unit, with 5 (0x00a6aac0) added upwards.
// 0x005ee4d0 keeps a soldier's push for 0.5 s for its ragdoll (times
// rd_expForceMod).
// Other objects (0x005a9090) are hidden by a ray: blocked, half the
// damage, or none when the object's radius (slot 0x90, Body::objectRadius)
// is below a fifth of the blast's. The objects come first and the
// soldiers after (0x9493 is put aside), so a soldier's bone hidden only by
// an object that this blast's damage destroys counts half (0x005a7530
// reading 0x005a8900's list). A detonation with a negative
// explosionDamage pushes as a torque pair (BlastPush::twist).
void GameWorld::cameraShake(const ShakeSource& source)
{
	const auto unit = [](float v) { return std::min(v, 1.0f); };
	// The players in the hit object (0x005a6e70's first part).
	if (source.hitObject != 0) {
		if (const Body* hit = findBody(source.hitObject)) {
			const float amount = unit(source.force / 20.0f) * unit(source.damage / 150.0f) * 4.0f;
			for (const int occupant : hit->occupants) {
				if (Player* aboard = findPlayer(occupant); aboard && aboard->alive) {
					aboard->sentShake = amount;
					aboard->sentShakeRecords = 2;
				}
			}
		}
	}
	const Player* local = m_player;
	// A joined client's own player is the server's (setJoinedLocal).
	const PlayerInfo* joined = !local && m_joinedLocal ? &*m_joinedLocal : nullptr;
	if (joined ? !joined->alive : !local || !local->alive) {
		return;
	}
	// The local player's control object: its soldier, or the vehicle it is in.
	const uint32_t self = joined ? joined->soldier : local->object;
	const uint32_t seatedIn = joined ? joined->vehicle : local->vehicle;
	const Body* vehicle = seatedIn ? findBody(seatedIn) : nullptr;
	// shortcut: a joined client has no vehicle bodies, so a blast inside its vehicle's box isn't its own unless it hit the vehicle; give the client the box if that matters.
	const bool onFoot = joined ? seatedIn == 0 : vehicle == nullptr;
	const physics::Vec3 from = joined ? joined->position : onFoot ? local->body.position : vehicle->body.position;
	bool own = !onFoot && source.hitObject != 0 && source.hitObject == seatedIn;
	if (onFoot) {
		own = source.hitObject != 0 && source.hitObject == self;
	} else if (vehicle) {
		// 0x005a60a0: the blast inside the vehicle's box (its frame).
		const physics::Vec3 p = vehicle->body.rotation.untransform(source.at - vehicle->body.position);
		if (p.x >= vehicle->boxMin.x && p.y >= vehicle->boxMin.y && p.z >= vehicle->boxMin.z && p.x <= vehicle->boxMax.x
			&& p.y <= vehicle->boxMax.y && p.z <= vehicle->boxMax.z) {
			own = true;
		}
	}
	const float distance = std::sqrt(physics::lengthSquared(from - source.at));
	float amount = unit(source.damage / 150.0f) * unit(source.force / 20.0f) * 4.0f;
	amount *= source.instigated ? 1.0f : 0.1f;
	amount *= onFoot || own ? 1.0f : 0.2f;
	if (!own) {
		const float share = source.radius > 0 ? distance / (source.radius * 3.0f) : 1.0f;
		amount *= share < 1 ? 1 - share : 0.0f;
	}
	if (amount > 0) {
		m_cameraShake = std::max(m_cameraShake, amount);
	}
	if (source.material != -1 && onFoot && distance < source.radius * 0.6f) {
		m_tinnitus = 1 + 2 + 4; // event 0xd
		m_tinnitusSound = true; // 0x005a718c: SoundManager slot 0x7c first
	}
}

// An EffectBundle starting (0x0061a1c0) with cameraShake (+0x45d): the
// blast's shake at it with cameraShakeRadius (+0x460) as the radius and
// cameraShakeForce (+0x464) as both the damage and the force, material -1
// and no instigator (so x 0.1); only the heavy mechs' footstep bundles set
// it (radius 10, force 90).
void GameWorld::bundleCameraShake(const std::string& bundle, const physics::Vec3& at)
{
	const world::ObjectTemplate* t = m_templates.find(bundle);
	if (!t || integer(*t, "cameraShake", 0) == 0) {
		return;
	}
	ShakeSource shake;
	shake.at = at;
	shake.radius = number(*t, "cameraShakeRadius", 0);
	shake.damage = shake.force = number(*t, "cameraShakeForce", 0);
	cameraShake(shake);
}

void GameWorld::setDogtagCount(int id, int count)
{
	if (Player* player = findPlayer(id)) {
		player->dogtagCount = count;
	}
}

float GameWorld::heavyVehicleNearness(const physics::Vec3& camera, uint32_t ownRoot) const
{
	constexpr float kRadius = 7.0f;    // *0x00a739b8
	constexpr float kHeavy = 5000.0f;  // *0x0097940c
	float nearness = 0;
	for (const Body& body : m_bodies) {
		if (!body.vehicle || body.fixed || body.object == ownRoot || body.vehicle->mass() < kHeavy
			|| body.occupants.empty() || body.occupants[0] < 0) {
			continue;
		}
		const physics::Vec3 d = body.body.position - camera;
		nearness = std::max(nearness, (kRadius - std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z)) / kRadius);
	}
	return nearness;
}

float GameWorld::heavyVehicleNearness(const physics::Vec3& camera, uint32_t ownRoot, const std::vector<uint32_t>& driven) const
{
	constexpr float kRadius = 7.0f;    // *0x00a739b8
	constexpr float kHeavy = 5000.0f;  // *0x0097940c
	float nearness = 0;
	for (const uint32_t id : driven) {
		const world::Object* object = id != ownRoot ? m_objects.find(id) : nullptr;
		const world::ObjectTemplate* t = object ? object->objectTemplate() : nullptr;
		if (!t || !flag(*t, "hasMobilePhysics", false) || number(*t, "mass", 1) < kHeavy) {
			continue;
		}
		const physics::Vec3 d = physics::Vec3 {object->position().x, object->position().y, object->position().z} - camera;
		nearness = std::max(nearness, (kRadius - std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z)) / kRadius);
	}
	return nearness;
}

float GameWorld::takeSentShake(int id)
{
	Player* player = findPlayer(id);
	if (!player || player->sentShakeRecords <= 0) {
		return 0;
	}
	--player->sentShakeRecords;
	return player->sentShake;
}

bool GameWorld::detonate(const std::string& projectileTemplate, const physics::Vec3& at, int attacker)
{
	const ProjectileSettings* settings = projectileFor(projectileTemplate);
	if (!settings || !settings->detonates) {
		return false;
	}
	explode(at, *settings, attacker);
	return true;
}

static physics::Vec3 detonationPoint(const physics::Vec3& point, const physics::Vec3& normal, const physics::Vec3& velocity);

// An effect's frame standing on `up` (the impact effects' way).
static physics::Mat3 standingOn(physics::Vec3 up)
{
	const float length = std::sqrt(physics::lengthSquared(up));
	if (length < 1e-6f) {
		return {};
	}
	up = up * (1.0f / length);
	physics::Mat3 facing;
	const physics::Vec3 other = std::fabs(up.x) < 0.9f ? physics::Vec3 {1, 0, 0} : physics::Vec3 {0, 0, 1};
	physics::Vec3 side = physics::cross(other, up);
	side = side * (1.0f / std::sqrt(physics::lengthSquared(side)));
	facing.rows = {side, up, physics::cross(side, up)};
	return facing;
}

static const std::string* materialImpactTemplate(const physics::MaterialManager* materials, uint32_t first,
	uint32_t second, uint32_t index, std::vector<std::string> physics::MaterialCell::*templates);

// DefaultPenetrateComp (vtable 0x00975884 slot 8, 0x005eaca0), asked by
// the round's +0x184 interface (vtable 0x00969b98 slot 0xd4, 0x005b54e0:
// the component at the round's +0x1ac, base damage the template's +0x30c)
// from the game logic's hit (0x005a4dd0) after the hit's damage, when the
// round doesn't ricochet. Its rules, for the face's material:
// - no object and not water (the terrain): no;
// - without overrideNeverPenetrate (material +0x2c): water without
//   allowLiquidPenetration no, water with it yes at no loss; a solid
//   without allowSolidPenetration no (so overrideNeverPenetrate lets even
//   rounds without the solid flag through: the Titans' shields, bushes);
// - damageLoss -1 (the material default, 0x0060a9b0): no;
// - the damage left (the damage at its range x what is left of it) must
//   stay at or above a tenth of the template's damage, before and after
//   the loss;
// - the loss: minDamageLoss on a one-sided material (from 0.05 m past the
//   face on); otherwise a ray through the object over 2.1 x its radius
//   for the way out: thickness x damageLoss within minDamageLoss and
//   maxDamageLoss, the round going on from 0.01 m past the way out (an
//   impact of the way out's material there, facing back, the game logic's
//   slot 0x114 type 2); no way out (a soldier's capsule): maxDamageLoss,
//   from 0.05 m past the face;
// - the heading turns by penetrationDeviation x (0.5 - U) along the
//   round's right and up, U from a generator started at the tick count
//   mod 0x3ff (*0x00a02e80); the speed is kept.
bool GameWorld::penetrate(Projectile& p, const physics::CollisionWorld::Hit& hit, uint32_t hitObject, const Body* hitBody,
	bool soldier)
{
	if (!m_materials) {
		return false;
	}
	const physics::Material* surface = m_materials->find(hit.material);
	if (!surface) {
		return false;
	}
	const Penetration kind = game::penetration(*p.settings, *surface, hitObject != 0);
	if (kind == Penetration::Free && hitObject == 0) {
		// Resume just under the surface (0x006c0713), so the rest of the
		// tick's segment cannot skip a submerged obstacle.
		p.position = hit.point - p.settings->collisionOffset - physics::Vec3 {0, 0.001f, 0};
	}
	if (kind != Penetration::Loss) {
		return kind == Penetration::Free;
	}
	const float base = p.settings->damageAt(std::sqrt(physics::lengthSquared(hit.point - p.origin)));
	float left = base * p.damageScale;
	if (!penetrationLeft(*p.settings, left)) {
		return false;
	}
	const float speed = std::sqrt(physics::lengthSquared(p.velocity));
	physics::Vec3 d = speed > 1e-6f ? p.velocity * (1.0f / speed) : physics::Vec3 {0, 0, 1};
	physics::Vec3 next = hit.point + d * 0.05f;
	if (surface->isOneSided) {
		left -= penetrationLoss(*surface, false, 0);
	} else {
		bool out = false;
		physics::Vec3 exit = hit.point;
		uint32_t exitMaterial = hit.material;
		// The way out (the object's slot 0x7c at 0x005eb094 over the hit to
		// hit + d x 2.1 r, |t + 2.1 r| its thickness): the first face past the
		// hit; a hit right on a thin pair of faces (Chicken_Wire_Thin's 3 mm)
		// misses its back face that way, so then it is found from the far end
		// back, the first face met from its front.
		if (hitBody && hitBody->projectileMesh && !soldier) {
			const physics::Mat3& turn = hitBody->body.rotation;
			const physics::Vec3 at = hitBody->body.position;
			for (int pass = 0; pass < 2 && !out; ++pass) {
				const physics::Vec3 near = turn.untransform(hit.point + d * 0.01f - at);
				const physics::Vec3 far = turn.untransform(hit.point + d * (2.1f * hitBody->radius) - at);
				physics::Vec3 start = pass == 0 ? near : far;
				const physics::Vec3 end = pass == 0 ? far : turn.untransform(hit.point - at);
				for (int tries = 0; tries < 8; ++tries) {
					physics::CollisionWorld::Hit face {};
					if (!raycastBody(*hitBody, start, end, face, nullptr, pass == 1)) {
						break;
					}
					const physics::Vec3 local = start + (end - start) * face.fraction;
					const uint32_t owner = face.owner ? face.owner : hitBody->object;
					if (owner == hitObject) {
						exit = at + turn.transform(local);
						exitMaterial = face.material;
						out = true;
						break;
					}
					start = local + turn.untransform(d) * (pass == 0 ? 0.01f : -0.01f); // another object's face first: on past it
				}
			}
		} else if (!soldier) {
			const auto r = m_staticProjectileRadius.find(hitObject);
			physics::Vec3 start = hit.point + d * (2.1f * (r != m_staticProjectileRadius.end() ? r->second : 1.0f));
			for (int tries = 0; tries < 8; ++tries) {
				physics::CollisionWorld::Hit face {};
				if (!m_projectileCollision.raycastFront(start, hit.point, face)) {
					break;
				}
				if (face.owner == hitObject) {
					exit = face.point;
					exitMaterial = face.material;
					out = true;
					break;
				}
				start = face.point - d * 0.01f;
			}
		}
		if (out) {
			next = exit + d * 0.01f;
		}
		left -= penetrationLoss(*surface, out, std::sqrt(physics::lengthSquared(exit - hit.point)));
		if (out && penetrationLeft(*p.settings, left)) {
			// The way out's impact (0x005eb2b8: game logic slot 0x114 -> 0x004cd100 -> 0x005a36d0, the hit's own effect, sound
			// and decal routine, with impact index 2), facing back along the round.
			const uint32_t own = static_cast<uint32_t>(p.settings->material);
			queueMaterialImpact(own, exitMaterial, 2, exit, d * -1.0f);
			const std::string* decal = materialImpactInView(exit)
				? materialImpactTemplate(m_materials, own, exitMaterial, 2, &physics::MaterialCell::decalTemplates)
				: nullptr;
			if (decal && !hitBody && !soldier) {
				m_effects.spawnDecal(*decal, exit, d * -1.0f, hitObject);
			}
		}
	}
	if (!penetrationLeft(*p.settings, left)) {
		return false;
	}
	p.damageScale = base > 0 ? left / base : 0.0f;
	// The deviation along the round's right and up.
	if (surface->penetrationDeviation != 0 && speed > 1e-6f) {
		uint32_t state = m_ticks % 0x3ff;
		const auto unit = [&state] {
			return static_cast<float>(static_cast<int32_t>((lehmerNext(state) | 0x80) >> 7) + 1) * 5.9604645e-08f;
		};
		const physics::Vec3 worldUp {0, 1, 0};
		physics::Vec3 right = physics::cross(worldUp, d);
		if (physics::lengthSquared(right) < 1e-8f) {
			right = {1, 0, 0};
		}
		right = right * (1.0f / std::sqrt(physics::lengthSquared(right)));
		const physics::Vec3 up = physics::cross(d, right);
		d = d + right * ((0.5f - unit()) * surface->penetrationDeviation);
		d = d + up * ((0.5f - unit()) * surface->penetrationDeviation);
		d = d * (1.0f / std::sqrt(physics::lengthSquared(d)));
		p.velocity = d * speed;
	}
	p.position = next;
	return true;
}

uint32_t GameWorld::materialImpactIndex(uint32_t first, uint32_t second, const physics::Vec3& velocity,
	const physics::Vec3& normal) const
{
	if (!m_materials) {
		return 0;
	}
	const float speed = std::sqrt(physics::lengthSquared(velocity));
	const float normalLength = std::sqrt(physics::lengthSquared(normal));
	if (speed <= 0 || normalLength <= 0) {
		return 0;
	}
	const float elasticity = m_materials->elasticity(first) * m_materials->elasticity(second);
	if (elasticity <= 0) {
		return 0;
	}
	const float cosine = std::clamp(-physics::dot(velocity, normal) / (speed * normalLength), -1.0f, 1.0f);
	const float rebound = elasticity * std::sqrt(std::max(0.0f, 1.0f - cosine * cosine));
	const float impactAngle = (1.0f - rebound) * 1.57079632679f;
	return std::cos(impactAngle) >= cosine ? 1u : 0u;
}

static const std::string* materialImpactTemplate(const physics::MaterialManager* materials, uint32_t first,
	uint32_t second, uint32_t index, std::vector<std::string> physics::MaterialCell::*templates)
{
	if (!materials) {
		return nullptr;
	}
	// Each cell tries the requested index then 0, before the (first, 0) cell.
	for (const uint32_t surface : {second, 0u}) {
		if (const physics::MaterialCell* cell = materials->cell(first, surface)) {
			const auto& choices = cell->*templates;
			for (const uint32_t variant : {index, 0u}) {
				if (variant < choices.size() && !choices[variant].empty()) {
					return &choices[variant];
				}
			}
		}
	}
	return nullptr;
}

bool GameWorld::materialImpactInView(const physics::Vec3& point) const
{
	// 0x005a36d0 uses the active render view; headless worlds have none.
	return !m_impactView || physics::lengthSquared(point - m_impactView->position)
		<= m_impactView->farDistance * m_impactView->farDistance;
}

void GameWorld::queueMaterialImpact(uint32_t first, uint32_t second, uint32_t index, const physics::Vec3& point,
	const physics::Vec3& normal)
{
	if (!materialImpactInView(point)) {
		return;
	}
	if (const auto* effect = materialImpactTemplate(m_materials, first, second, index, &physics::MaterialCell::effectTemplates)) {
		m_effects.spawn(*effect, point, standingOn(normal), effects::EffectManager::View::Any, &normal);
	}
	if (const auto* sound = materialImpactTemplate(m_materials, first, second, index, &physics::MaterialCell::soundTemplates)) {
		m_sounds.push_back({*sound, point + normal * 0.05f});
		if (m_sounds.size() > 256) {
			m_sounds.erase(m_sounds.begin(), m_sounds.end() - 256);
		}
	}
}

bool GameWorld::detonateHit(Projectile& p, const physics::Vec3& point, const physics::Vec3& normal, uint32_t hitObject,
	std::optional<uint32_t> hitMaterial)
{
	// 0x005e9300: deeper under water than maxDepthForExplosion, nothing.
	if (m_ground.waterLevel && m_ground.waterLevel(point.x, point.z) - point.y > p.settings->maxDepthForExplosion) {
		return false;
	}
	const physics::Vec3 at = detonationPoint(point, normal, p.velocity);
	const physics::Vec3 up = p.settings->useCollisionNormal ? normal : p.velocity;
	if (p.visual) {
		explodeEffects(at, *p.settings, &up, hitObject);
	} else {
		explode(at, *p.settings, p.player, &p, 0, hitObject, &up);
	}
	// DefaultDetonationComp 0x005e9300 always runs the normal blast path (which
	// starts detonation.endEffectTemplate), then, when +0x5e is set, calls
	// gameLogic slot 0x114 (0x004cd100 -> 0x005a36d0) with the projectile's
	// explosion material and the struck surface. This callback follows the
	// normal end-effect path, so it adds the MaterialManager cell's effect and
	// Sound template for the struck material.
	if (p.settings->useMMOnEndEffect && m_materials && hitMaterial) {
		const physics::MaterialCell* cell = m_materials->cell(
			static_cast<uint32_t>(std::max(p.settings->explosionMaterial, 0)), *hitMaterial);
		if (cell) {
			if (!cell->effectTemplates.empty() && !cell->effectTemplates[0].empty()) {
				m_effects.spawn(cell->effectTemplates[0], at, standingOn(normal), effects::EffectManager::View::Any, &normal);
			}
			if (!cell->soundTemplates.empty() && !cell->soundTemplates[0].empty()) {
				m_sounds.push_back({cell->soundTemplates[0], at});
				if (m_sounds.size() > 256) {
					m_sounds.erase(m_sounds.begin(), m_sounds.end() - 256);
				}
			}
		}
	}
	return true;
}

// A round's frame (its matrix, slot 0x7c): stuck, up along the face's normal
// with its x axis kept (stuckFrame, 0x005e83d0); lying, its facing; in
// flight, its heading.
static physics::Mat3 roundFrame(const Projectile& p)
{
	const physics::Mat3 facing = physics::Mat3::fromYawPitchRoll({p.yaw, 0, 0});
	if (p.stuck) {
		return stuckFrame(facing, p.stuckNormal);
	}
	if (!p.resting && physics::lengthSquared(p.velocity) > 1e-6f) {
		const physics::Vec3& v = p.velocity;
		return physics::Mat3::fromYawPitchRoll({std::atan2(v.x, v.z) * 57.29578f,
			-std::atan2(v.y, std::sqrt(v.x * v.x + v.z * v.z)) * 57.29578f, 0});
	}
	return facing;
}

void GameWorld::explode(const physics::Vec3& at, const ProjectileSettings& settings, int attacker, const Projectile* charge,
	uint32_t exclude, uint32_t hitObject, const physics::Vec3* up, int wreckTeam)
{
	struct BlastSelf {
		uint32_t& kept;
		uint32_t was;
		int& keptTeam;
		int wasTeam;
		~BlastSelf()
		{
			kept = was;
			keptTeam = wasTeam;
		}
	} self {m_blastSelf, std::exchange(m_blastSelf, exclude), m_wreckTeam, std::exchange(m_wreckTeam, wreckTeam)};
	const physics::Mat3 frame = charge ? roundFrame(*charge) : physics::Mat3 {}; // a directional charge's
	if (!settings.endEffect.empty()) {
		m_effects.spawn(settings.endEffect, at, up ? standingOn(*up) : physics::Mat3 {});
		bundleCameraShake(settings.endEffect, at);
	}
	ambientExplosion(at); // the triggers' event 8 (0x005a6e70)
	if (settings.explosionMaterial < 0) {
		return;
	}
	const float radius = settings.explosionRadius;
	const float yMod = settings.explosionYMod;
	const auto distanceTo = [&](const physics::Vec3& p) {
		const physics::Vec3 d = p - at;
		return std::sqrt(d.x * d.x + d.y * yMod * d.y * yMod + d.z * d.z);
	};
	// The camera shake and the tinnitus (0x005a9090 starts 0x005a6e70 for
	// a material other than -1; an EMP, 0x005a7ab0, doesn't).
	if (!settings.emp) {
		ShakeSource shake;
		shake.at = at;
		shake.material = settings.explosionMaterial;
		shake.radius = radius;
		shake.damage = settings.explosionDamage;
		shake.force = settings.explosionForce;
		shake.instigated = attacker >= 0 && wreckTeam < 0; // a wreck's own has none (0x005a70eb)
		shake.hitObject = hitObject;
		cameraShake(shake);
	}
	if (settings.emp) {
		empBlast(at, settings, distanceTo);
		return;
	}
	const auto falloff = [&](float distance) { return explosionFalloff(radius, distance); };
	struct Hit {
		uint32_t object;
		float amount;
	};
	std::vector<Hit> hits;
	std::vector<uint32_t> blastVehicles;
	const auto materialOf = [&](uint32_t object) {
		const world::Object* target = m_objects.find(object);
		const world::ObjectTemplate* t = target ? target->objectTemplate() : nullptr;
		return t ? static_cast<uint32_t>(integer(*t, "armor.defaultMaterial", 0)) : 0u;
	};
	const auto staticShare = [&](uint32_t object, const physics::Vec3& position) {
		uint32_t first = 0;
		if (!firstHit(at, position, first, exclude) || first == object) return 1.0f;
		const auto found = m_staticProjectileRadius.find(object);
		const float objectRadius = found == m_staticProjectileRadius.end() ? 0.0f : found->second;
		return objectRadius < radius / 5.0f ? 0.0f : 0.5f;
	};
	// The projectile's detonation with a negative explosionDamage: the push
	// is a torque pair (0x005a66e0's bVar5, see BlastPush).
	const bool twist = settings.detonates && settings.explosionDamage < 0;
	for (Body& body : m_bodies) {
		if (body.object == exclude || findDrone(body.object)) {
			continue;
		}
		const physics::Vec3 position = body.body.position;
		const float distance = distanceTo(position);
		// The retail quadtree sphere query (0x007052b0) selects by the
		// horizontal distance to the object's bounds, not its centre alone.
		// Occupants may be in range even when the vehicle centre is not.
		const float dx = position.x - at.x, dz = position.z - at.z;
		const float reach = radius + body.objectRadius;
		if (dx * dx + dz * dz > reach * reach) continue;
		// The ray test (0x005a9090, DAT_00a85220 slot 0x68): from the blast to
		// the object; something else first (or the object without armour)
		// halves the blast, or stops it when the object's radius (slot 0x90)
		// is under a fifth of the blast's (*0x00a6ab24 = 5).
		float share = 1;
		uint32_t first = 0;
		// A wreck's hit points are below 0 and it keeps its armour (+0x15 set).
		const bool armoured = hitPoints(body.object) >= 0 || body.wreckTime >= 0;
		if (firstHit(at, position, first, exclude) && (first != body.object || !armoured)) {
			if (body.objectRadius < radius / 5) {
				continue;
			}
			share = 0.5f;
		}
		// Retail 0x005a94b1 adds a processed vehicle's occupants to the
		// soldier pass, even if the vehicle centre takes no blast damage.
		if (body.vehicle) blastVehicles.push_back(body.object);
		if (distance >= radius) continue;
		if (hitPoints(body.object) >= 0) {
			hits.push_back({body.object, falloff(distance) * settings.explosionDamage * share});
		}
		// The push on its node (0x005a66e0): not a major actor's (slot 0x1c4).
		const world::Object* object = m_objects.find(body.object);
		const world::ObjectTemplate* t = object ? object->objectTemplate() : nullptr;
		if (!t || body.majorActor) {
			continue;
		}
		BlastPush blast;
		blast.line = position - at;
		blast.line.y *= yMod;
		blast.axes = body.body.rotation;
		blast.falloff = falloff(distance);
		if (!armoured) {
			blast.forceMod = 10000.0f / std::max(body.mass, 100.0f);
			blast.forceMax = 500;
		} else if (body.wreckTime >= 0) {
			blast.forceMod = number(*t, "armor.wreckExplosionForceMod", 1);  // +0x124
			blast.forceMax = number(*t, "armor.wreckExplosionForceMax", 100); // +0x128
		} else {
			blast.forceMod = number(*t, "armor.explosionForceMod", 1);  // +0x10c
			blast.forceMax = number(*t, "armor.explosionForceMax", 10); // +0x110
		}
		blast.explosionForce = settings.explosionForce;
		blast.share = share;
		blast.speed = std::sqrt(physics::lengthSquared(body.body.velocity));
		blast.twist = twist;
		const physics::Vec3 push = blastPush(blast);
		if (physics::lengthSquared(push) >= 0.01f * 0.01f) {
			// Slot 0xa4 at a point between the object and the blast, both over
			// max(distance, 1); it wakes the node (slot 0x160). A twist: the
			// torque pair, not spread.
			wake(body);
			if (twist) {
				for (const BlastForce& f : blastTwist(blast.axes, blast.line, blastPushForce(blast), body.boxWidth)) {
					body.body.addForce(f.at, f.force);
				}
			} else {
				const float spread = 1.0f / std::max(distance, 1.0f);
				body.body.addForce((at - position) * spread, push * spread);
			}
		}
	}
	for (const Drone& drone : m_drones) {
		if (findBody(drone.object)) {
			continue; // counted with the bodies
		}
		const float distance = distanceTo(drone.position);
		if (distance < radius) {
			hits.push_back({drone.object, falloff(distance) * settings.explosionDamage});
		}
	}
	// The commander's assets (static, without bodies): by their position.
	for (const CommanderAsset& asset : m_assets) {
		const world::Object* object = m_objects.find(asset.object);
		if (!object || findBody(asset.object)
			|| std::any_of(hits.begin(), hits.end(), [&](const Hit& hit) { return hit.object == asset.object; })) {
			continue;
		}
		const physics::Vec3 p {object->position().x, object->position().y, object->position().z};
		const float distance = distanceTo(p);
		if (distance < radius && hitPoints(asset.object) > 0) {
			const float share = staticShare(asset.object, p);
			if (share > 0) hits.push_back({asset.object, falloff(distance) * settings.explosionDamage * share});
		}
	}
	// The static objects with armour (0x005a9090's sphere query, objectManager
	// slot 0x44, with the filter vtable 0x00968210: object +0x48, an armour,
	// statics too): the destroyable props, by their position.
	for (const uint32_t prop : props()) {
		const world::Object* object = m_objects.find(prop);
		if (!object || prop == exclude || object->destroyed()) {
			continue;
		}
		const physics::Vec3 p {object->position().x, object->position().y, object->position().z};
		const float distance = distanceTo(p);
		if (distance < radius && hitPoints(prop) > 0) {
			const float share = staticShare(prop, p);
			if (share > 0) hits.push_back({prop, falloff(distance) * settings.explosionDamage * share});
		}
	}
	// Armoured rounds (C4, mines) are objects with armour to the sphere
	// query: a share of 1 by their position; hidden by something nearer the
	// blast, none (their radius is under a fifth of any blast's). Marked
	// here, they go off in the next projectile update, not inside this blast.
	for (Projectile& round : m_projectiles) {
		if (!round.alive || round.visual || !round.settings || round.settings->hitPoints < 0) {
			continue;
		}
		const float distance = distanceTo(round.position);
		if (distance >= radius) {
			continue;
		}
		const physics::Vec3 line = round.position - at;
		const float length = std::sqrt(physics::lengthSquared(line));
		uint32_t first = 0;
		// Stop 5 cm short of the round: the face it lies on is not in the way.
		if (length > 0.05f && firstHit(at, at + line * ((length - 0.05f) / length), first, exclude)) {
			continue;
		}
		damageRound(round, falloff(distance) * settings.explosionDamage, static_cast<uint32_t>(settings.explosionMaterial));
	}
		// The objects come before the soldiers (0x005a9090 puts soldiers,
	// 0x9493, aside for a second loop): what the blast does to them is
	// known when the soldiers' bones are looked for.
	std::vector<std::pair<uint32_t, float>> pending;
	for (const Hit& hit : hits) {
		const float mod = m_materials ? m_materials->damageMod(static_cast<uint32_t>(settings.explosionMaterial),
															  materialOf(hit.object))
									  : 1.0f;
		if (hit.amount * mod > 0.1f) {
			pending.push_back({hit.object, hit.amount * mod});
		}
	}
	for (const auto& owned : m_players) {
		Player& target = *owned;
		const world::Object* soldier = m_objects.find(target.object);
		if (!target.alive || !soldier || (target.vehicle && std::find(blastVehicles.begin(), blastVehicles.end(), target.vehicle) == blastVehicles.end())) {
			continue;
		}
		const physics::Vec3 feet {soldier->position().x, soldier->position().y, soldier->position().z};
		const physics::Vec3 up = target.vehicle
			? physics::Mat3::fromYawPitchRoll({soldier->rotation().x, soldier->rotation().y, soldier->rotation().z}).transform({0, 1, 0})
			: physics::Vec3 {0, 1, 0};
		const physics::Vec3 origin = feet + up;
		if (!blastConeReaches(settings.coneAngle, frame.untransform(origin - at), kSoldierBoxWidth, kSoldierBoxHeight)) continue;
		const float distance = distanceTo(origin);
		if (distance >= radius) {
			continue;
		}
		const float share = blastShare(at, target, std::min(radius * 0.02f, 0.5f), pending);
		if (share <= 0) {
			continue;
		}
		const float amount = falloff(distance) * share * settings.explosionDamage;
		hits.push_back({target.object, amount});
		if (target.vehicle) {
			continue; // no push on what has a parent (0x005a66f7), or it would throw him once he is out
		}
		// The push (0x005a66e0): kept for the ragdoll (0x005ee4d0) and given
		// to the soldier's node (slot 0xa4 -> 0x7c: its acceleration).
		const world::ObjectTemplate* t = soldier->objectTemplate();
		BlastPush blast;
		blast.line = origin - at;
		blast.line.y *= yMod;
		blast.axes = physics::Mat3::fromYawPitchRoll({target.body.yawDegrees, 0, 0});
		blast.falloff = falloff(distance);
		blast.forceMod = t ? number(*t, "armor.explosionForceMod", 1) : 1;
		blast.forceMax = t ? number(*t, "armor.explosionForceMax", 10) : 10;
		blast.explosionForce = settings.explosionForce;
		blast.share = share;
		blast.soldier = true;
		blast.soldierRandom = 0.8f + static_cast<float>(m_random.next() % 100) * 0.005f;
		blast.inWater = target.body.waterDepth > 0;
		blast.speed = std::sqrt(physics::lengthSquared(target.body.velocity));
		blast.twist = twist;
		const physics::Vec3 push = blastPush(blast);
		if (physics::lengthSquared(push) >= 0.01f * 0.01f) {
			target.ragDollForce = push;
			target.ragDollForceAt = m_time;
			if (twist) {
				// The soldier's node takes each of the pair as acceleration
				// (slot 0xa4 -> 0x7c); its box is under 2 m across.
				for (const BlastForce& f : blastTwist(blast.axes, blast.line, blastPushForce(blast), 0)) {
					target.body.acceleration += f.force;
				}
			} else {
				target.body.acceleration += push * (1.0f / std::max(distance, 1.0f));
			}
		}
	}
	const bool outermost = !std::exchange(m_dealingBlast, true);
	for (const Hit& hit : hits) {
		const uint32_t material = materialOf(hit.object);
		const float mod = m_materials ? m_materials->damageMod(static_cast<uint32_t>(settings.explosionMaterial), material) : 1.0f;
		// Retail 0x005a8900 drops the amount after the material cell, before
		// the separate friendly-fire and ability adjustments.
		if (hit.amount * mod <= 0.1f) {
			continue;
		}
		// shortcut: the blast's centre stands for retail's queued point (0x005a9090), close enough for the arrow.
		damage(hit.object, hit.amount, static_cast<uint32_t>(settings.explosionMaterial), material, attacker, true, &at);
	}
	if (!outermost) {
		return;
	}
	m_dealingBlast = false;
	while (!m_wreckBlasts.empty()) { // and those they wreck in turn, in that order
		const WreckBlast next = std::move(m_wreckBlasts.front());
		m_wreckBlasts.erase(m_wreckBlasts.begin());
		explode(next.at, next.settings, next.giver, 0, next.object, 0, nullptr, next.team);
	}
}

// Where a segment enters an armoured round (C4, mines; an object to the
// original's rays whether it lies, sticks or moves, as a motion mine
// chasing): its fraction in [0, 1]. shortcut: a sphere of half the largest side of the
// round's collision box (0.1 m without one), not its mesh; upgrade if
// rounds are seen passing by or hit off their faces.
static bool roundOnSegment(const Projectile& q, const physics::Vec3& from, const physics::Vec3& to, float& t)
{
	if (!q.alive || !q.settings || q.settings->hitPoints < 0) {
		return false;
	}
	const physics::Vec3& box = q.settings->boxSize;
	const float r = physics::lengthSquared(box) > 0 ? 0.5f * std::max({box.x, box.y, box.z}) : 0.1f;
	const physics::Vec3 d = to - from;
	const float a = physics::lengthSquared(d);
	const float b = physics::dot(from - q.position, d);
	const float disc = b * b - a * (physics::lengthSquared(from - q.position) - r * r);
	if (a <= 0 || disc < 0) {
		return false;
	}
	t = (-b - std::sqrt(disc)) / a;
	return t >= 0 && t <= 1;
}

const Projectile* GameWorld::firstRoundHit(const physics::Vec3& from, const physics::Vec3& to, uint32_t ignore) const
{
	const Projectile* nearest = nullptr;
	float best = 2;
	for (const Projectile& round : m_projectiles) {
		float t = 0;
		if ((!round.visual || round.ghostObject) && roundOnSegment(round, from, to, t) && t < best) {
			best = t;
			nearest = &round;
		}
	}
	uint32_t blocking = 0;
	return nearest && !firstHit(from, from + (to - from) * best, blocking, ignore) ? nearest : nullptr;
}

void GameWorld::damageRound(Projectile& round, float amount, uint32_t material)
{
	if (!round.alive || round.visual || !round.settings || round.settings->hitPoints < 0) {
		return;
	}
	const float mod =
		m_materials ? m_materials->damageMod(material, static_cast<uint32_t>(round.settings->armourMaterial)) : 1.0f;
	if (amount * mod > 0.1f) {
		round.damageTaken += amount * mod;
	}
}

void GameWorld::defuseRound(Projectile& round, Player& holder)
{
	const auto same = [&](const std::string& item) {
		const world::ObjectTemplate* t = m_templates.find(item);
		const auto fired = t ? t->settings().find("projectileTemplate") : decltype(t->settings().end()) {};
		return t && fired != t->settings().end() && fired->second.size() == round.settings->name.size()
			&& std::equal(fired->second.begin(), fired->second.end(), round.settings->name.begin(),
				[](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); });
	};
	for (size_t i = 0; i < holder.carried.size(); ++i) {
		FireArm* weapon = static_cast<int>(i) == holder.inHand ? holder.weapon.get() : holder.carried[i].weapon.get();
		if (weapon && same(holder.carried[i].name)) {
			weapon->giveRoundBack();
		}
	}
	// AI event 3/0x15 with the round's id (0x005d8dc8: the AI interface's
	// slot 0x20, its +6, 0 when it runs the server's bots): the AI forgets
	// it (BotManager::forgetObject).
	if (m_aiForgotten.size() < 64) {
		m_aiForgotten.push_back(round.serial);
	}
	round.alive = false; // the object manager's delete (0xa85220 slot 0x14): no effect
	round.keepLeft = -1;
	if (round.ghostObject) {
		m_objects.remove(round.ghostObject);
		round.ghostObject = 0;
	}
}

// How much of a soldier a blast reaches (0x005a7530): the head (bone 47)
// 0.5, bone 11 0.35 and bone 3 0.15 (0x00a01750), each when a ray from
// the blast reaches it, or one from a point `beside` metres off the blast
// across the line to it (below, then left, right, then above when the
// point below isn't in the blast's sight; each point used only when the
// blast sees it). Without a skeleton, retail uses the soldier's physics
// origin for every point (0x00586e50).
float GameWorld::blastShare(const physics::Vec3& at, const Player& target, float beside,
	const std::vector<std::pair<uint32_t, float>>& pending) const
{
	const world::Object* soldier = m_objects.find(target.object);
	if (!soldier) {
		return 0;
	}
	constexpr int kBones[3] = {47, 11, 3};
	constexpr float kWeights[3] = {0.5f, 0.35f, 0.15f};
	const physics::Vec3 feet {soldier->position().x, soldier->position().y, soldier->position().z};
	const physics::Mat3 rotation = physics::Mat3::fromYawPitchRoll({soldier->rotation().x, soldier->rotation().y, soldier->rotation().z});
	const physics::Vec3 origin = feet + (target.vehicle ? rotation.transform({0, 1, 0}) : physics::Vec3 {0, 1, 0});
	physics::Vec3 line = origin - at;
	const float length = std::sqrt(physics::lengthSquared(line));
	line = length > 0 ? line * (1 / length) : physics::Vec3 {0, 0, 1};
	const physics::Vec3 side = physics::Vec3 {-line.z, 0, line.x} * beside;
	const physics::Vec3 below = physics::Vec3 {line.x * line.y, -line.z * line.z - line.x * line.x, line.y * line.z} * beside;
	// Which of the points beside the blast it can see (asked once).
	int seen[4] = {-1, -1, -1, -1};
	const physics::Vec3 points[4] = {at + below, at - side, at + side, at - below};
	// The object the last blocked ray met (0x006f2d20's out, local_14: kept
	// across the rays and the bones, 0 for the terrain).
	uint32_t blocker = 0;
	int traceBone = -1, traceOffset = -1;
	const auto clear = [&](const physics::Vec3& from, const physics::Vec3& to) {
		uint32_t hit = 0;
		// A wreck's or a vehicle's own blast starts inside its hull: the
		// rays pass its own object (the rewrite's reading of 0x006f2d20's
		// object argument, 0x005a7530's param_4).
		const bool blocked = firstHit(from, to, hit, target.object) && !(m_blastSelf != 0 && hit == m_blastSelf
			&& !firstHit(from, to, hit, m_blastSelf));
		if (m_blastRayTraceSink) {
			m_blastRayTraceSink({target.object, traceBone, traceOffset, from, to, !blocked, blocked ? hit : 0});
		}
		if (blocked) {
			blocker = hit;
			return false;
		}
		return true;
	};
	const auto usable = [&](int i) {
		if (seen[i] < 0) {
			seen[i] = clear(at, points[i]) ? 1 : 0;
		}
		return seen[i] == 1;
	};
	float share = 0;
	// Retail 0x005a7530 stops retrying the direct ray for later bones once
	// one is blocked; offset rays retain their own cached visibility.
	bool directBlocked = false;
	for (int i = 0; i < 3; ++i) {
		// 0x00586e50 returns the soldier's object origin when its pose is
		// unavailable, for every requested bone.
		physics::Vec3 bone = origin;
		const size_t node = static_cast<size_t>(kBones[i]);
		if (node < target.worldPose.size()) {
			const physics::Vec3 local = transformPoint(target.worldPose[node], {0, 0, 0});
			bone = target.vehicle ? feet + rotation.transform(local) : modelToWorld(*soldier, local);
		}
		traceBone = kBones[i];
		traceOffset = -1;
		bool visible = !directBlocked && clear(at, bone);
		if (!visible) {
			directBlocked = true;
		}
		for (int j = 0; j < 4 && !visible; ++j) {
			traceBone = -1;
			traceOffset = j;
			if (j == 3 && usable(0)) {
				break; // the point above only when the one below is out of sight
			}
			const bool besideClear = usable(j);
			traceBone = kBones[i];
			traceOffset = j;
			visible = besideClear && clear(points[j], bone);
		}
		if (visible) {
			share += kWeights[i];
		} else if (blocker != 0) {
			// Hidden by an armoured object (the first of it and its parents
			// with armour, +0x48) that this blast's damage so far destroys
			// (its hit points, armour slot 0x3c, at most a recorded amount
			// for the object hit): half the bone's weight.
			const float left = hitPoints(blocker);
			const bool destroyed = left >= 0 && std::any_of(pending.begin(), pending.end(), [&](const auto& p) {
				return p.first == blocker && left <= p.second;
			});
			if (destroyed) {
				share += kWeights[i] * 0.5f;
			}
		}
	}
	return share;
}

// An EMP (0x005a7ab0, per object 0x005a6500). The query's mask 0x1000000
// is the root flag (0x006f7690 sets it on objects without a parent;
// 0x006fe530 does not expand children under it), so only roots are hit,
// never their parts. Distance is to the root's position (slot 0x60, or the
// interpolated physics frame, node slot 0x178), with height times
// explosionYMod. It takes explosionDamage x (1 - distance /
// radius), or x armor.empDamageIgnoreRadiusModifier (default 0.1) with
// armor.empDamageIgnoreRadius; 0.1 or less is dropped. Nothing is hurt.
// The armour (0x00652980) turns it into steps: level = min(empDamageNumStep,
// ceil(level + amount / empDamageStepSize)), the level falling by one
// every empLevelTime seconds (0x00652910; the defaults at the armor
// template's 0x180-0x188: 5 s, 120, 3 steps); its level is that, rounded
// up (0x00652a00). armor.takesEmpDamage gates input filtering, not the
// armour's accumulation of EMP.
void GameWorld::empBlast(const physics::Vec3& at, const ProjectileSettings& settings,
	const std::function<float(const physics::Vec3&)>& distanceTo)
{
	const float radius = settings.explosionRadius;
	const auto amountFor = [&](const world::ObjectTemplate& t, const physics::Vec3& p, float objectRadius) {
		// Only what the sphere query finds (0x005a7ab0 -> DAT_00a85220 slot 0x44, the explosion's own query):
		// armor.empDamageIgnoreRadius only skips the falloff of those, it does not reach the whole map.
		const float dx = p.x - at.x, dz = p.z - at.z;
		const float reach = radius + objectRadius;
		if (dx * dx + dz * dz > reach * reach) {
			return 0.0f;
		}
		const float distance = distanceTo(p);
		const bool ignoreRadius = integer(t, "armor.empDamageIgnoreRadius", 0) != 0;
		if (distance >= radius && !ignoreRadius) {
			return 0.0f;
		}
		const float factor = ignoreRadius ? number(t, "armor.empDamageIgnoreRadiusModifier", 0.1f) : 1 - distance / radius;
		const float amount = factor * settings.explosionDamage;
		return amount > 0.1f ? amount : 0.0f;
	};
	const auto add = [&](float& level, const world::ObjectTemplate& t, float amount) {
		level = addEmpDamage(level, amount, number(t, "armor.empDamageStepSize", 120), integer(t, "armor.empDamageNumStep", 3));
	};
	for (Body& body : m_bodies) {
		const world::Object* object = m_objects.find(body.object);
		const world::ObjectTemplate* t = object ? object->objectTemplate() : nullptr;
		if (!t || findDrone(body.object) || integer(*t, "armor.takesEmpDamage", 0) == 0) {
			continue; // drones below
		}
		if (const float amount = amountFor(*t, body.body.position, body.objectRadius); amount > 0) {
			add(body.empLevel, *t, amount);
		}
	}
	for (std::vector<Drone>* list : {&m_drones, &m_sentryGuns}) {
		for (Drone& drone : *list) {
			const world::Object* object = m_objects.find(drone.object);
			const world::ObjectTemplate* t = object ? object->objectTemplate() : nullptr;
			if (!t || integer(*t, "armor.takesEmpDamage", 0) == 0) {
				continue;
			}
			if (const float amount = amountFor(*t, drone.position, 0); amount > 0) {
				add(drone.empLevel, *t, amount);
			}
		}
	}
	// Soldiers on foot: 0x005a6500 applies EMP to armour regardless of the
	// takesEmpDamage input-filter flag.
	for (const auto& player : m_players) {
		const world::Object* object = player && player->alive && !player->vehicle ? m_objects.find(player->object) : nullptr;
		const world::ObjectTemplate* t = object ? object->objectTemplate() : nullptr;
		if (!t || std::find(t->components().begin(), t->components().end(), "Armor") == t->components().end()) {
			continue;
		}
		if (const float amount = amountFor(*t, player->body.position, 0); amount > 0) {
			add(player->empLevel, *t, amount);
		}
	}
}

// Seekers. A magnet (the motion mine; the projectile's update 0x005b3e60
// with its seek component at +0x1a0 and follow component at +0x1a4) looks
// for a target once armingDelay (3.5 s) and seek.trackingDelay have
// passed since it was thrown (0x005ec260 -> gameLogic slot 0x1c8,
// 0x004cf290): the registered TTMagnet targets (the vehicles'
// MagneticObject children, aimed at, enabled while the vehicle has had
// someone aboard in the last 3 s: disableWhenEmptyVehicle; wrecks stay),
// not its own side's (ignoreFriendly), within maxDistLock, within
// maxAngleLock of its facing, in line of sight; the nearest (cost (1 -
// directionBonus 0) x distance). A held target is kept out to
// distLoseLock. The chase starts trackingDelay after a lock (0x005b2c10).
// The follow (0x005ed1a0 -> 0x005ecb30) heads for the target's position
// plus its velocity x (distance / own speed) x predictionFactor; the
// target's top speed so far arms it past armingSpeed (7.2). The thrust
// (0x005b3e60): acceleration (60 m/s^2) towards that while slower than the
// cap, deAcceleration (50) against the velocity once at it (or, with
// magneticBehaviour, without a target); the cap is maxSpeed, or with
// useTargetSpeed the target's top speed (x speedModifier, 2, once armed):
// a parked vehicle is never chased. It goes off on hitting the vehicle
// (its collision, gameLogic slot 0xf8). An aimed missile turns towards
// where its shooter looks, at most its follow rates.
// SeekClosestTargetComp (template 0x9540, ctor 0x005ec300: maxAngleLock
// +0xc, maxDistLock +0x10 (9999), distLoseLock +0x14, ignoreFriendly
// +0x18, targetType +0x1c, trackingDelay +0x20, reLockTime +0x28 / ticks
// +0x2c), the heat and laser rounds' seek: its update (0x005ec260) from
// trackingDelay after the launch drops a destroyed target, then asks for
// the nearest target object of its type from the round along its heading
// (0x004cf290 as the launchers' lock: within maxDistLock and maxAngleLock,
// ignoreFriendly, in sight; of those the least angle x directionBonus x
// 500 + (1 - directionBonus) x distance, below 9999: with the AA
// missiles' 0.8 a target near the heading wins over a nearer one off it).
// None found while it holds a target and
// distLoseLock is set: asked again out to distLoseLock, the target kept
// only if found. Then (0x005ebea0) with reLockTime 0, nothing found, the
// relock flag clear or its target alive it takes the candidate at once
// (possibly none); otherwise only once the same candidate has lasted
// more than reLockTime ticks, clearing the flag (the shot sets it,
// 0x005b2e70). The follow (DefaultFollowComp, followStep) turns it
// towards its target; without one it flies on.
void GameWorld::steerClosest(Projectile& p, float seconds)
{
	const ProjectileSettings& s = *p.settings;
	const auto alive = [this](uint32_t id) {
		const world::Object* o = id ? m_objects.find(id) : nullptr;
		return o && !o->destroyed() && !o->hidden();
	};
	if (p.lockedOn && !alive(p.lockedOn)) {
		p.lockedOn = 0;
	}
	const float speed = std::sqrt(physics::lengthSquared(p.velocity));
	const physics::Vec3 heading = speed > 1e-4f ? p.velocity * (1.0f / speed) : physics::Vec3 {0, 0, 1};
	// ignoreFriendly (0x004cf337 .. 0x004cf38b): only a target whose root
	// has a control object (0x0042b2f0, interface 0xc4c5: a vehicle, or a
	// soldier, the player's) is friendly, by that one's team (slot 0x9c)
	// against the shooter's control object's (param_6, the round's +0x184
	// slot 0x48 at 0x005ebf2e), or with none (gone) against the round's
	// team (param_13, slot 0x60 at 0x005ebf0a) when above 0. As
	// stepWeaponLock's.
	const auto controlTeam = [this](const world::Object& root, int& team) {
		if (sameName(root.objectTemplate()->typeName(), "PlayerControlObject")) {
			team = lockTargetTeam(root);
			return true;
		}
		for (const auto& player : m_players) {
			if (player->present && player->alive && (player->object == root.id() || player->vehicle == root.id())) {
				team = player->team;
				return true;
			}
		}
		return false;
	};
	int shooterTeam = 0;
	const world::Object* shooter = p.shooter ? m_objects.find(p.shooter) : nullptr;
	const bool shooterControl = shooter && shooter->objectTemplate() && controlTeam(*shooter, shooterTeam);
	const auto friendly = [&](const world::Object& target) {
		int team = 0;
		if (!s.ignoreFriendly || !controlTeam(target, team)) {
			return false;
		}
		return shooterControl ? team == shooterTeam : p.team > 0 && team == p.team;
	};
	const auto query = [&](float range) -> uint32_t {
		uint32_t best = 0;
		float cheapest = 9999; // 0x004cf290's local_28
		for (const auto& owned : m_objects.objects()) {
			const world::Object* o = owned.get();
			if (!o || o->id() == p.shooter || o->destroyed() || o->hidden() || !o->objectTemplate()
				|| !targetObjectOf(*o->objectTemplate(), s.seekTargetType) || !targetEnabled(*o, s.seekTargetType)
				|| friendly(*o)) {
				continue;
			}
			const physics::Vec3 at = targetPosition(*o, s.seekTargetType);
			const physics::Vec3 d = at - p.position;
			const float distance = std::sqrt(physics::lengthSquared(d));
			if (distance < 1e-3f || distance > range) {
				continue;
			}
			const float angle = std::acos(std::clamp(physics::dot(d, heading) / distance, -1.0f, 1.0f));
			if (angle > s.maxAngleLock * 3.14159265f / 180.0f) {
				continue;
			}
			const float cost = seekCost(angle, distance, s.directionBonus);
			if (cost >= cheapest || !lineOfSight(p.position, at, p.shooter, o->id())) {
				continue;
			}
			cheapest = cost;
			best = o->id();
		}
		return best;
	};
	uint32_t candidate = query(s.lockDistance);
	if (!candidate && p.lockedOn && s.loseDistance > 0) {
		candidate = query(s.loseDistance) == p.lockedOn ? p.lockedOn : 0;
	}
	const int64_t now = static_cast<int64_t>(m_ticks);
	const uint32_t held = p.lockedOn;
	if (s.reLockTicks == 0 || !candidate || !p.relockArmed || alive(p.lockedOn)) {
		if (candidate != p.lockedOn) {
			p.newTarget = true;
		}
		p.lockedOn = candidate;
		p.pending = 0;
	} else {
		if (p.pending != candidate) {
			p.pending = candidate;
			p.pendingSince = now;
		}
		if (now - p.pendingSince > s.reLockTicks) {
			p.lockedOn = candidate;
			p.newTarget = true;
			p.relockArmed = false;
			p.pending = 0;
		}
	}
	if (!held && p.lockedOn) {
		p.followFrom = p.age + s.seekDelay; // a lock from none restarts the follow (0x005b3e60)
	}
	if (!p.lockedOn) {
		p.targetTopSpeed = 0; // the follow's setTarget(none), 0x005ed260
		p.armed = false;
	}
	// The update sets the follow's target every tick (0x005b4047) and
	// setTarget (0x005ed260) marks it new only when it changed: a turn
	// after a later tick is capped again.
	if (!followActive(p)) {
		p.newTarget = false;
		return;
	}
	if (const world::Object* target = p.lockedOn ? m_objects.find(p.lockedOn) : nullptr) {
		const Body* body = findBody(p.lockedOn);
		armFollow(p, body ? std::sqrt(physics::lengthSquared(body->body.velocity)) : 0.0f, overridesArming(p));
		p.followTurned = followStep(p, {target->position().x, target->position().y, target->position().z},
			body ? body->body.velocity : physics::Vec3 {}, seconds, p.newTarget);
	}
	p.newTarget = false;
}

// overrideArmingSpeed of the round's target (TargetObject +0x2a7 through
// 0x0058e410; the follow's slot 0x44, 0x005ed310).
bool GameWorld::overridesArming(const Projectile& p) const
{
	const world::Object* o = p.lockedOn ? m_objects.find(p.lockedOn) : nullptr;
	const world::ObjectTemplate* t = o && o->objectTemplate() ? targetObjectOf(*o->objectTemplate(), p.settings ? p.settings->seekTargetType : -1) : nullptr;
	return t && integer(*t, "overrideArmingSpeed", 0) != 0;
}

// The shot of a lock-on weapon (0x005e1ee0): the round gets the target
// only when locked, none otherwise; the seek's relock is armed either way
// (0x005b2e70 -> setTarget(t, 1)). The component forgets its last round
// (+0x50 = -1) and, with target.notifyProjectileOnLostTarget (+0x9c;
// shipped 1 on eu_aa, as_aa, static_aa and the heavy mechs' AA), keeps
// this one's id: the lock's loss sets its target to none (stepWeaponLock).
void GameWorld::launchLocked(Projectile& p, Player& player)
{
	const world::ObjectTemplate* weapon = player.lock.weapon.empty() ? nullptr : m_templates.find(player.lock.weapon);
	// The lock is its weapon's own (its target component): another weapon's shot leaves it alone.
	if (const auto round = weapon ? weapon->settings().find("projectileTemplate") : decltype(weapon->settings().end()) {};
		player.lock.system != 0 && weapon && round != weapon->settings().end() && p.settings && sameName(round->second, p.settings->name)) {
		player.lock.notifyRound = 0;
		if (weapon && integer(*weapon, "target.notifyProjectileOnLostTarget", 0) != 0 && !p.visual) {
			if (!p.serial) {
				p.serial = ++m_projectileSerial;
			}
			player.lock.notifyRound = p.serial;
		}
	}
	if (!p.settings || p.settings->seek != ProjectileSettings::Seek::Closest) {
		return;
	}
	p.lockedOn = player.lock.state == 2 ? player.lock.target : 0;
	p.newTarget = p.lockedOn != 0;
	if (p.lockedOn) {
		p.followFrom = p.age + p.settings->seekDelay;
	}
	p.relockArmed = true;
}

bool GameWorld::seekTargetPoint(const Projectile& p, physics::Vec3& at) const
{
	if (p.lockedBait) {
		for (const Projectile& q : m_projectiles) {
			if (q.serial == p.lockedBait && q.alive) {
				at = q.position;
				return true;
			}
		}
		return false;
	}
	const world::Object* target = p.lockedOn ? m_objects.find(p.lockedOn) : nullptr;
	if (!target || target->destroyed()) {
		return false;
	}
	at = {target->position().x, target->position().y, target->position().z};
	// A magnet's target is the vehicle's MagneticObject child.
	const Body* body = nullptr;
	if (p.settings && p.settings->seek == ProjectileSettings::Seek::Magnet) {
		for (const Body& b : m_bodies) {
			if (b.object == p.lockedOn) {
				body = &b;
			}
		}
	}
	if (body && target->objectTemplate()) {
		at = body->body.position;
		for (const world::ChildTemplate& child : target->objectTemplate()->children()) {
			if (sameName(child.name, "MagneticObject")) {
				at = body->body.position + body->body.rotation.transform({child.position.x, child.position.y, child.position.z});
			}
		}
	}
	return true;
}

// The hovering ForceObject of a round (the IFV's mine): the object's tick
// (0x0062c920) runs while it is enabled (+0x1e8: from the start without
// enableOnStartMessage, else from the round's start message, its event 0,
// to the stop, event 1; 0x0062ab40). Its regulation (0x0062b750, not
// keepUp): the goal is targetPosition; with relativeYCollisionGroupInverse
// 1 its height over the terrain under it, regulated only while the round
// is higher than regulationTolerance + that; with another value a ray down
// regulationTolerance + targetPosition y long (the collision manager's
// slot 0x68, its group bits from the value) and, on a hit, the hit's
// height + targetPosition y; nothing hit, no force. Only the axes with a
// regulator push (the mine's regulatePosY -0.5/1.5): the velocity changes
// by 30 (2a v + (a^2 + b^2)(goal - y)) a second (x 30 / mass of the
// mass-scaled regulator 0x00667710). The start message goes at the launch
// (0x005b3990) or, with follow.targetActivation, when the seek takes a
// target (0x005b2c10, after armingDelay), and the stop when it loses it
// (0x005b2ca0). A resting round so lifted is moving again.
void GameWorld::hoverProjectile(Projectile& p, float seconds, float startVelocityY)
{
	if (!p.settings || !p.settings->hover.present || p.stuck || !p.alive) {
		return;
	}
	const ProjectileSettings::Hover& h = p.settings->hover;
	bool on = true;
	if (h.enableOnStartMessage) {
		on = !p.settings->targetActivation
			|| (p.age >= p.settings->armingDelay && (p.lockedOn != 0 || p.lockedBait != 0));
	}
	if (!on || (h.a == 0 && h.b == 0)) {
		return;
	}
	float goal = h.height;
	if (h.relativeY == 1) {
		const float ground = m_ground.height ? m_ground.height(p.position.x, p.position.z) : 0.0f;
		if (!(p.position.y - ground > h.tolerance + h.height)) {
			return;
		}
		goal = ground + h.height;
	} else if (h.relativeY != 0) {
		const float reach = h.tolerance + h.height;
		const physics::Vec3 below = p.position - physics::Vec3 {0, reach, 0};
		float under = -1e30f;
		if (m_ground.height) {
			const float ground = m_ground.height(p.position.x, p.position.z);
			if (ground >= below.y && ground <= p.position.y) {
				under = ground;
			}
		}
		physics::CollisionWorld::Hit hit {};
		if (m_projectileCollision.raycast(p.position, below, hit)) {
			under = std::max(under, hit.point.y);
		}
		if (under < -1e29f) {
			return;
		}
		goal = under + h.height;
	}
	// Its force joins the round's other forces of the tick (the node's
	// accumulator, slot 0x7c -> 0x006c5bb0, as the follow's thrust through
	// slot 0xa4 in 0x005b3e60): the damping reads the tick's starting
	// velocity, so it doesn't cancel the thrust's pull down to the bait.
	p.velocity.y += hoverVelocity(h, p.position.y, startVelocityY, goal, seconds) - startVelocityY;
	if (p.resting && !p.stuck && p.velocity.y > 0) {
		p.resting = false;
		p.lyingOn = 0;
	}
}

void GameWorld::wireSettings(Projectile& p, const world::ObjectTemplate& firearm) const
{
	p.wireLookAhead = number(firearm, "target.wireGuidedLookAheadDistance", 20);
	p.wireMaxDistance = number(firearm, "target.maxDistance", 0);
	p.wireKeepOnObstruction = integer(firearm, "target.dontLooseGuidanceOnObstruction", 0) != 0;
	p.wireCamera = std::max(integer(firearm, "zoom.startCameraId", 0), 0);
}

void GameWorld::steerSeeker(Projectile& p, float seconds)
{
	if (p.settings && p.settings->seek == ProjectileSettings::Seek::Beacon) {
		steerBeacon(p, seconds); // Titans.cpp
		return;
	}
	if (!p.settings || p.settings->seek == ProjectileSettings::Seek::None || p.age < p.settings->seekDelay) {
		return;
	}
	if (p.settings->seek == ProjectileSettings::Seek::Closest) {
		steerClosest(p, seconds);
		return;
	}
	if (p.settings->seek == ProjectileSettings::Seek::Magnet) {
		const ProjectileSettings& s = *p.settings;
		if (p.age < s.armingDelay) {
			return;
		}
		// The target's MagneticObject: where it is, and whether it counts.
		const auto magnet = [this, &p, &s](const Body& body, physics::Vec3& at) {
			const world::Object* object = m_objects.find(body.object);
			// ignoreFriendly asks the control object's team (0x004cf337): the riders', not the team published at the tick's end.
			if (!body.vehicle || !object || (s.ignoreFriendly && lockTargetTeam(*object) == p.team) || !targetEnabled(*object, 3)) {
				return false;
			}
			physics::Vec3 offset;
			bool found = false;
			for (const world::ChildTemplate& child : object->objectTemplate()->children()) {
				if (sameName(child.name, "MagneticObject")) {
					offset = {child.position.x, child.position.y, child.position.z};
					found = true;
				}
			}
			if (!found) {
				return false;
			}
			at = body.body.position + body.body.rotation.transform(offset);
			return true;
		};
		const auto sees = [&](const Body& body, const physics::Vec3& at, float reach) {
			const physics::Vec3 d = at - p.position;
			const float distance2 = physics::lengthSquared(d);
			if (distance2 > reach * reach) {
				return false;
			}
			const float speed = std::sqrt(physics::lengthSquared(p.velocity));
			if (s.maxAngleLock < 180 && speed > 0.01f && distance2 > 1e-4f) {
				const float angle = std::acos(std::clamp(physics::dot(d, p.velocity) / (speed * std::sqrt(distance2)), -1.0f, 1.0f));
				if (angle > s.maxAngleLock * 3.14159265f / 180.0f) {
					return false;
				}
			}
			return lineOfSight(p.position, at, body.object);
		};
		// A round carrying a TTMagnet TargetObject (the booster's motion
		// mine bait, Bp1_Motion_Mine_Bait_Stationary's MagneticBait:
		// disableWhenEmptyVehicle 0, so always on) is a magnet target as a
		// vehicle's MagneticObject is (the same query, 0x004cf290: the
		// registered target objects of the type), at the round. Never a
		// friendly one: ignoreFriendly (0x004cf337) tests only a target
		// whose root has a control object (a vehicle, a soldier), and the
		// bait's root is the bait round.
		const auto baitAt = [&](const Projectile& q, physics::Vec3& at) -> const world::ObjectTemplate* {
			if (&q == &p || !q.alive || !q.settings) {
				return nullptr;
			}
			const world::ObjectTemplate* round = m_templates.find(q.settings->name);
			for (const world::ChildTemplate& child : round ? round->children() : std::vector<world::ChildTemplate> {}) {
				const world::ObjectTemplate* t = m_templates.find(child.name);
				if (t && targetObjectOf(*t, 3)) { // TTMagnet
					at = q.position;
					return t;
				}
			}
			return nullptr;
		};
		const auto seesPoint = [&](const physics::Vec3& at, float reach) {
			const physics::Vec3 d = at - p.position;
			const float distance2 = physics::lengthSquared(d);
			if (distance2 > reach * reach) {
				return false;
			}
			const float speed = std::sqrt(physics::lengthSquared(p.velocity));
			if (s.maxAngleLock < 180 && speed > 0.01f && distance2 > 1e-4f) {
				const float angle = std::acos(std::clamp(physics::dot(d, p.velocity) / (speed * std::sqrt(distance2)), -1.0f, 1.0f));
				if (angle > s.maxAngleLock * 3.14159265f / 180.0f) {
					return false;
				}
			}
			return lineOfSight(p.position, at, 0);
		};
		const Body* target = p.lockedOn ? findBody(p.lockedOn) : nullptr;
		const Projectile* bait = nullptr;
		const world::ObjectTemplate* baitTarget = nullptr;
		physics::Vec3 aim;
		if (target && !(magnet(*target, aim) && sees(*target, aim, p.settings->loseDistance))) {
			target = nullptr;
		}
		if (p.lockedBait) {
			for (const Projectile& q : m_projectiles) {
				if (q.serial == p.lockedBait) {
					bait = &q;
				}
			}
			baitTarget = bait ? baitAt(*bait, aim) : nullptr;
			if (!baitTarget || !seesPoint(aim, p.settings->loseDistance)) {
				bait = nullptr;
				baitTarget = nullptr;
			}
		}
		if (!target && !bait) {
			p.lockedOn = 0;
			p.lockedBait = 0;
			float best = 1e30f;
			for (const Body& body : m_bodies) {
				physics::Vec3 at;
				if (!magnet(body, at) || !sees(body, at, p.settings->lockDistance)) {
					continue;
				}
				const float distance = physics::lengthSquared(at - p.position);
				if (distance < best) {
					best = distance;
					target = &body;
					aim = at;
				}
			}
			for (const Projectile& q : m_projectiles) {
				physics::Vec3 at;
				const world::ObjectTemplate* t = baitAt(q, at);
				if (!t || !seesPoint(at, p.settings->lockDistance)) {
					continue;
				}
				const float distance = physics::lengthSquared(at - p.position);
				if (distance < best) {
					best = distance;
					target = nullptr;
					bait = &q;
					baitTarget = t;
					aim = at;
				}
			}
			if (target || bait) {
				p.lockedOn = target ? target->object : 0;
				p.lockedBait = bait ? bait->serial : 0;
				p.followFrom = p.age + p.settings->seekDelay; // 0x005b2c10
				p.targetTopSpeed = 0;
				p.armed = false;
			}
			// switchPlayerOnLock (TargetObject +0x2a9 through 0x0058e420, in
			// the round's update 0x005b3e60 when the seek's target changes):
			// the round becomes the bait owner's, of his side (its
			// networkable's slots 0x4c / 0x5c from the target's 0x50 / 0x60).
			// It keeps chasing the bait (never friendly, above).
			if (bait && integer(*baitTarget, "switchPlayerOnLock", 0) != 0) {
				p.player = bait->player;
				p.team = bait->team;
			}
		}
		if (bait) {
			// Reaching the bait doesn't set it off: the mine (groups 0x38,
			// 0x00621b30) and the bait (8) share a bit, which the Mesh and
			// RotationalPoint passes skip (0x006dc90f, 0x006dc640), so the
			// two never collide. It swings over the bait until the bait's
			// pulse.
			if (followActive(p)) {
				// overrideArmingSpeed: the row 0x005009ed, executor 0x00500aab.
				followMagnet(p, aim, bait->velocity, seconds, integer(*baitTarget, "overrideArmingSpeed", 0) != 0);
			}
			return;
		}
		if (!target || !followActive(p)) {
			return;
		}
		followMagnet(p, aim, target->body.velocity, seconds);
		return;
	}
	// Wire-guided (LPTargetComp's update 0x005e2e20 -> 0x005e27a0, every
	// tick: its updateInterval test, now + interval > last, always holds):
	// from the shooter's camera o along its forward f the steering point
	// is o + f x (max(0, (m - o).f) + wireGuidedLookAheadDistance), m the
	// missile. While the missile is beyond target.maxDistance of o, or the
	// terrain or an object (the see-through filter) cuts o-m and not
	// dontLooseGuidanceOnObstruction, the point isn't moved (0x005e2ac5:
	// setTarget unlocked, return before the target's move at 0x005e2d14),
	// but the guided round (+0x64) is kept: the follow (0x005ed1a0 ->
	// 0x005ecb30, which never reads the lock) chases the last point, and
	// guidance comes back once the line clears.
	const Player* shooter = findPlayer(p.player);
	if (!shooter || !shooter->alive || p.wireLost) {
		return;
	}
	// The hand launcher put away (another weapon, or into a vehicle): the
	// firearm's disable (0x005c42f0) calls LPTargetComp's slot 0x64
	// (0x005e2320), which stops the round's guidance and drops it (+0x54).
	if (p.wireEndsWithWeapon && (shooter->vehicle != p.wireVehicle || shooter->weaponObject != p.wireWeapon)) {
		p.wireLost = true;
		return;
	}
	// The volley's main round gone: LPTargetComp (0x005e32e0) deactivates the target the others sought themselves.
	if (p.wireLead && std::none_of(m_projectiles.begin(), m_projectiles.end(),
			[&](const Projectile& lead) { return lead.serial == p.wireLead && lead.alive; })) {
		p.wireLost = true;
		return;
	}
	float yaw = lookYaw(*shooter) * 3.14159265f / 180.0f;
	float pitch = soldierLookPitch(shooter->input.aimPitch) * 3.14159265f / 180.0f;
	physics::Vec3 eye = shooter->body.position + physics::Vec3 {0, shooter->eyeAboveBody, 0};
	// The player's active camera (0x005e2e20: slot 0x1b4(1)): the round's
	// own while it is the view (the projectile camera).
	ProjectileCamera camera;
	const bool fromRound = projectileCamera(shooter->id, camera);
	if (fromRound) {
		yaw = camera.yaw * 3.14159265f / 180.0f;
		pitch = camera.pitch * 3.14159265f / 180.0f;
		eye = camera.position;
	}
	physics::Vec3 aim {std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
	// Seated, the camera is the seat's Camera object, not the soldier's own
	// look (which doesn't turn with the seat).
	physics::Vec3 cameraAt;
	physics::Mat3 cameraTurn;
	bool seatFrame = false;
	if (Body* seated = !fromRound && shooter->vehicle ? findBody(shooter->vehicle) : nullptr;
		seated && seatCameraFrame(*seated, shooter->seat, p.wireCamera, cameraAt, cameraTurn)) {
		aim = cameraTurn.rows[2] * (1 / std::sqrt(physics::lengthSquared(cameraTurn.rows[2])));
		eye = cameraAt;
		seatFrame = true;
	}
	// On foot, the local player's active camera is the view being drawn;
	// remote and bot shooters keep the estimate. Seated, retail reads the
	// seat Camera object's own matrix (slot 0x78), not the chase/fly-by view,
	// so the drawn view must not replace it. The obstruction test stays on `eye`.
	physics::Vec3 origin = eye;
	if (!fromRound && !seatFrame && m_hasCamera && shooter->id == localPlayer()
		&& physics::lengthSquared(m_cameraForward) > 1e-6f) {
		origin = m_cameraPosition;
		aim = m_cameraForward * (1 / std::sqrt(physics::lengthSquared(m_cameraForward)));
	}
	const physics::Vec3 toMissile = p.position - origin;
	if (!(p.wireMaxDistance > 0 && physics::lengthSquared(toMissile) > p.wireMaxDistance * p.wireMaxDistance)
		&& (fromRound || p.wireKeepOnObstruction || lineOfSight(eye, p.position, shooter->vehicle ? shooter->vehicle : shooter->object))) {
		p.wirePoint = origin + aim * (std::max(0.0f, physics::dot(toMissile, aim)) + p.wireLookAhead);
		p.wireHasPoint = true;
	}
	if (!p.wireHasPoint || !followActive(p)) {
		return; // past follow.followTime (the mechs' rockets, 0.35 s)
	}
	// The follow's turn (followStep: follow.maxYaw / maxPitch degrees a
	// tick, the AV missile's 0.4 and 0.7).
	p.followTurned = followStep(p, p.wirePoint, {}, seconds);
}

void GameWorld::startProjectileView(const Player& player, const Projectile& round, const world::ObjectTemplate& firearm)
{
	if (integer(firearm, "zoom.useProjectileCamera", 0) == 0) {
		return;
	}
	const world::ObjectTemplate* projectile = m_templates.find(firearm.settings().count("projectileTemplate")
			? firearm.settings().at("projectileTemplate")
			: std::string());
	if (!projectile || integer(*projectile, "useProjectileCamera", 0) == 0) {
		return;
	}
	// The round's child Camera (0x005b38a0: the first child of class 0x9472).
	for (const world::ChildTemplate& child : projectile->children()) {
		const world::ObjectTemplate* t = m_templates.find(child.name);
		if (!t || t->typeName() != "Camera") {
			continue;
		}
		ProjectileView view;
		view.serial = round.serial;
		view.offset = {child.position.x, child.position.y, child.position.z};
		view.takeOverInput = integer(*t, "takeOverInput", 0) != 0;
		view.snapToZero = integer(*t, "snapToZeroOnNoInput", 0) != 0;
		const auto vec = [t](const char* name) {
			const auto it = t->settings().find(name);
			return it != t->settings().end() ? parseVec3(it->second) : physics::Vec3 {};
		};
		view.minRotation = vec("minRotation");
		view.maxRotation = vec("maxRotation");
		view.maxSpeed = vec("maxSpeed");
		view.fov = number(*t, "insideFOV", 1.1f);
		view.lastAimPitch = player.input.aimPitch;
		view.seatAimPitch = player.input.aimPitch;
		m_projectileViews[player.id] = view;
		return;
	}
}

bool GameWorld::stepProjectileView(Player& player, float seconds)
{
	const auto it = m_projectileViews.find(player.id);
	if (it == m_projectileViews.end()) {
		return false;
	}
	ProjectileView& view = it->second;
	const auto round = std::find_if(m_projectiles.begin(), m_projectiles.end(),
		[&](const Projectile& p) { return p.serial == view.serial && p.alive; });
	if (round == m_projectiles.end() || !player.alive || !player.vehicle) {
		if (player.alive && player.vehicle && m_player && player.id == m_player->id && std::isfinite(view.seatAimPitch)) {
			player.aimKickPitch += view.seatAimPitch - player.input.aimPitch;
			player.input.aimPitch = view.seatAimPitch;
		}
		m_projectileViews.erase(it); // the round went (0x005b4b00): the seat's camera again
		return false;
	}
	if (!view.takeOverInput) {
		view.lastAimPitch = player.input.aimPitch;
		return false;
	}
	// The camera as a rotational bundle on the round (inputToYaw
	// PIMouseLookX, inputToPitch PIMouseLookY): the look's change this tick,
	// at most maxSpeed a second, within min/maxRotation; with no input and
	// snapToZeroOnNoInput straight ahead again.
	const float turn = player.input.turn;
	const float tilt = std::isfinite(view.lastAimPitch) ? player.input.aimPitch - view.lastAimPitch : 0.0f;
	view.lastAimPitch = player.input.aimPitch;
	const auto step = [seconds](float angle, float delta, float speed, float lo, float hi) {
		if (speed > 0) {
			delta = std::clamp(delta, -speed * seconds, speed * seconds);
		}
		return lo < hi ? std::clamp(angle + delta, lo, hi) : angle + delta;
	};
	if (guidedCameraEase()) {
		// enhanced.guidedCameraEase (not retail): each idle axis returns at
		// its configured angular speed, so the view doesn't jump straight
		// when a mouse movement ends.
		const auto recenter = [seconds](float angle, float speed) {
			const float amount = speed > 0 ? speed * seconds : std::fabs(angle);
			return angle > 0 ? std::max(0.0f, angle - amount) : std::min(0.0f, angle + amount);
		};
		view.yaw = view.snapToZero && std::fabs(turn) < 1e-4f
			? recenter(view.yaw, view.maxSpeed.x)
			: step(view.yaw, turn, view.maxSpeed.x, view.minRotation.x, view.maxRotation.x);
		// Bundle pitch is down positive; rise uses the opposite limits.
		view.pitch = view.snapToZero && std::fabs(tilt) < 1e-4f
			? recenter(view.pitch, view.maxSpeed.y)
			: step(view.pitch, tilt, view.maxSpeed.y, -view.maxRotation.y, -view.minRotation.y);
		return true;
	}
	if (view.snapToZero && std::fabs(turn) < 1e-4f && std::fabs(tilt) < 1e-4f) {
		view.yaw = view.pitch = 0;
	} else {
		view.yaw = step(view.yaw, turn, view.maxSpeed.x, view.minRotation.x, view.maxRotation.x);
		// Bundle pitch is down positive, so its limits [min, max] bound the
		// rise (kept up positive here) at [-max, -min].
		view.pitch = step(view.pitch, tilt, view.maxSpeed.y, -view.maxRotation.y, -view.minRotation.y);
	}
	return true;
}

bool GameWorld::projectileCamera(int player, ProjectileCamera& out) const
{
	const auto it = m_projectileViews.find(player);
	if (it == m_projectileViews.end()) {
		return false;
	}
	const ProjectileView& view = it->second;
	for (const Projectile& p : m_projectiles) {
		if (p.serial != view.serial || !p.alive) {
			continue;
		}
		// The Camera is a child of the round's object (0x005b38a0): it sits
		// in the round's matrix, which points along its nose (the launch's
		// facing the follow turns, noseOf; client::roundFrame draws the
		// mesh in it), not along its velocity (a round launched at rest
		// first falls).
		const physics::Vec3 nose = noseOf(p);
		const physics::Vec3 v = physics::lengthSquared(nose) > 1e-6f ? nose : physics::Vec3 {0, 0, 1};
		const float yaw = std::atan2(v.x, v.z) * 57.29578f;
		const float pitch = std::atan2(v.y, std::sqrt(v.x * v.x + v.z * v.z)) * 57.29578f;
		const physics::Mat3 frame = physics::Mat3::fromYawPitchRoll({yaw, -pitch, 0});
		out.position = p.position + frame.transform(view.offset);
		out.yaw = yaw + view.yaw;
		out.pitch = std::clamp(pitch + view.pitch, -89.0f, 89.0f);
		out.fov = view.fov;
		out.takeOverInput = view.takeOverInput;
		out.serial = p.serial;
		out.lifeRemaining = p.age + p.timeLeft > 0 ? std::clamp(p.timeLeft / (p.age + p.timeLeft), 0.0f, 1.0f) : 0.0f;
		// Estimate the unobstructed path remaining using current speed, the
		// authored motor and its speed cap. Steering, gravity and impacts can
		// change the eventual range; the value is an estimate, not a rangefinder.
		const float time = std::max(0.0f, p.timeLeft);
		const float speed = std::sqrt(physics::lengthSquared(p.velocity));
		const float accel = p.settings ? std::max(0.0f, p.settings->acceleration) : 0.0f;
		const float cap = p.settings ? p.settings->maxSpeed : 0.0f;
		const float accelerating = accel > 0 && cap > 0 ? std::clamp((cap - speed) / accel, 0.0f, time) : time;
		const float remaining = speed * time + accel * accelerating * (time - 0.5f * accelerating);
		const float total = p.cameraMissileDistance + remaining;
		out.rangeProgress = total > 1e-5f ? std::clamp(p.cameraMissileDistance / total, 0.0f, 1.0f) : 0.0f;
		return true;
	}
	return false;
}

std::vector<GameWorld::Capsule> GameWorld::soldierCapsules(uint32_t soldier) const
{
	std::vector<Capsule> capsules;
	const Player* player = soldierPlayer(soldier);
	if (!player) {
		player = downedPlayer(soldier);
		if (player && !player->ragDoll) {
			player = nullptr;
		}
	}
	const world::Object* object = m_objects.find(soldier);
	if (!player || !object) {
		return capsules;
	}
	if (player->hitBones.empty() || player->worldPose.empty()) {
		// No skeleton: one upright capsule from the knees to the head.
		const physics::Vec3 feet {object->position().x, object->position().y, object->position().z};
		capsules.push_back({feet + physics::Vec3 {0, 0.5f, 0}, feet + physics::Vec3 {0, 1.5f, 0}, 0.35f, 0});
		return capsules;
	}
	for (const HitBone& bone : player->hitBones) {
		if (bone.node < 0 || static_cast<size_t>(bone.node) >= player->worldPose.size()) {
			continue;
		}
		// The capsule's frame (0x008b6fb0): translate(ox, oy, -+oz) x
		// Rx(+-90) x the bone, by the length's sign: its start in the bone's
		// frame is (ox, oz, oy), or (ox, oz, -oy) for a negative length, and
		// it runs `length` along the bone's -y.
		const anim::Matrix& m = player->worldPose[static_cast<size_t>(bone.node)];
		const physics::Vec3 start {bone.offset.x, bone.offset.z, bone.length >= 0 ? bone.offset.y : -bone.offset.y};
		const physics::Vec3 a = transformPoint(m, start);
		const physics::Vec3 b = transformPoint(m, start + physics::Vec3 {0, -bone.length, 0});
		capsules.push_back({modelToWorld(*object, a), modelToWorld(*object, b), bone.radius, bone.material, bone.node});
	}
	return capsules;
}

// Where a round that hit a face goes off (0x005e9300): off the face along
// its normal by detonation-collface-offset (0.07, *0x00a701a8) plus
// detonation-collface-offset-speedmod (0.05, *0x00a7019c) x the speed into
// the face over detonation-collface-offset-speedmod-max (500, *0x00a701a0),
// at most 1.
static physics::Vec3 detonationPoint(const physics::Vec3& point, const physics::Vec3& normal, const physics::Vec3& velocity)
{
	const float into = std::fabs(physics::dot(normal, velocity));
	return point + normal * (0.07f + 0.05f * std::min(into / 500.0f, 1.0f));
}

std::vector<GameWorld::RadarSource> GameWorld::radarSources(int team) const
{
	std::vector<RadarSource> sources;
	for (const Projectile& p : m_projectiles) {
		if (p.alive && p.settings && p.settings->radarRadius > 0 && p.team == team && !p.tracer) {
			sources.push_back({p.serial, p.position, p.settings->radarRadius, p.settings->radialRadar,
				p.settings->radarShowPlayers, p.settings->radarShowVehicles});
		}
	}
	return sources;
}

bool GameWorld::radarPasses(const RadarSource& source, const physics::Vec3& target, float sweep)
{
	constexpr float kTwoPi = 6.2831853f;
	const float dx = target.x - source.position.x, dz = target.z - source.position.z;
	const float d = std::sqrt(dx * dx + dz * dz);
	if (d > source.radius) {
		return false;
	}
	if (source.radial) {
		float bearing = std::atan2(dx, dz);
		if (bearing < 0) {
			bearing += kTwoPi;
		}
		return std::fabs(sweep - bearing) < 0.1f;
	}
	return std::fabs(d - source.radius * sweep / kTwoPi) < 2.5f;
}

std::vector<GameWorld::RadarContact> GameWorld::radarContacts(int team) const
{
	std::vector<RadarContact> contacts;
	const std::vector<RadarSource> sources = radarSources(team);
	if (sources.empty()) {
		return contacts;
	}
	const auto hidden = [this](uint32_t object) {
		const world::Object* o = m_objects.find(object);
		const world::ObjectTemplate* t = o ? o->objectTemplate() : nullptr;
		return t && (number(*t, "vehicleHud.alwaysShowOnMinimap", 0) != 0 || number(*t, "vehicleHud.canBeSpotted", 1) == 0);
	};
	for (const RadarSource& source : sources) {
		if (source.showPlayers) {
			for (const auto& owned : m_players) {
				const Player& p = *owned;
				if (!p.alive || p.manDown || p.vehicle || p.team == team || p.team <= 0 || hidden(p.object)) {
					continue;
				}
				if (radarPasses(source, p.body.position, m_radarSweep)) {
					contacts.push_back({p.object, p.id, false, p.body.position, source.serial});
				}
			}
		}
		if (source.showVehicles) {
			for (const Body& body : m_bodies) {
				const Player* driver = nullptr;
				for (const int occupant : body.occupants) {
					const Player* p = occupant >= 0 ? findPlayer(occupant) : nullptr;
					if (p && p->alive && !p->manDown) {
						driver = p;
						break;
					}
				}
				if (!driver || driver->team == team || hidden(body.object)) {
					continue;
				}
				if (radarPasses(source, body.body.position, m_radarSweep)) {
					contacts.push_back({body.object, driver->id, true, body.body.position, source.serial});
				}
			}
		}
	}
	return contacts;
}

void GameWorld::stepProjectiles(float seconds)
{
	for (Projectile& p : m_projectiles) {
		if (!p.serial) {
			p.serial = ++m_projectileSerial; // the server's ghosts know it by this
		}
	}
	for (Projectile& p : m_projectiles) {
		// A RotationalPoint round's contacts test the point its
		// centerOfCollisionOffset away (0x006c0f90, 0x006c1220).
		physics::Vec3 offset = p.settings ? p.settings->collisionOffset : physics::Vec3 {};
		// A bouncing Basic (Mesh) round's contacts are its collision mesh's
		// (a ResponsePhysics body in the engine), so it lies on its box's
		// bottom, not its origin: the motion mine sank to its middle. It
		// doesn't turn (drawn upright about its yaw), so the bottom is the
		// box's low y.
		if (p.settings && p.settings->basicNode && p.settings->bounces && p.settings->boxSize.y > 0) {
			offset = {0, p.settings->boxLow.y, 0};
		}
		const physics::Vec3 from = p.position + offset;
		m_damageAuto = p.autoController;
		m_damageWeapon = p.weaponName; // the kills it deals name its weapon, not what is in hand by then (a thrown motion mine)
		if (!p.alive) {
			continue; // set off already (remote charges)
		}
		p.age += seconds;
		if (p.keepLeft >= 0 && (p.keepLeft -= seconds) <= 0) {
			p.alive = false; // 0x005f1cc0's removal (0x20): no effect
			continue;
		}
		// Its armour gone (damageRound): the time-up event 0x18 (0x00654120),
		// with hasOnTimeEffect the detonation (0x005b3500), remote or not.
		if (p.settings && p.settings->hitPoints >= 0 && p.damageTaken >= p.settings->hitPoints) {
			p.alive = false;
			if (!p.visual && p.settings->explosionRadius > 0 && p.settings->onTimeEffect) {
				explode(p.position, *p.settings, p.player, &p);
			}
			continue;
		}
		p.followTurned = false;
		const float startVelocityY = p.velocity.y;
		steerSeeker(p, seconds);
		if (p.settings) {
			thrustProjectile(p, seconds, overridesArming(p));
		}
		hoverProjectile(p, seconds, startVelocityY);
		if (p.resting) {
			p.timeLeft -= seconds;
			p.alive = p.timeLeft > 0;
		} else {
			moveProjectile(p, seconds);
		}
		p.cameraMissileDistance += std::sqrt(physics::lengthSquared(p.position + offset - from)); // the missile view's range bar
		// The airburst (fire.useDistanceCounter's range on the round, +0x26c
		// with flag 0x800): the update's end (0x005b3e60) sets the round off
		// (slot 5, 0x005b6680) once it lies that far from its start.
		if (p.alive && p.burstDistance > 0 && p.settings
			&& physics::lengthSquared(p.position - p.origin) >= p.burstDistance * p.burstDistance) {
			p.alive = false;
			if (p.visual) {
				explodeEffects(p.position, *p.settings);
			} else {
				explode(p.position, *p.settings, p.player, &p);
			}
			continue;
		}
		// Out of time: a fused projectile goes off where it is (with
		// hasOnTimeEffect; without, it is only removed, 0x005b62a0).
		if (!p.alive) {
			if (p.settings && p.settings->explosionRadius > 0 && !p.settings->remote && p.settings->onTimeEffect) {
				if (p.visual) {
					explodeEffects(p.position, *p.settings);
				} else {
					explode(p.position, *p.settings, p.player, &p);
				}
				if (p.settings->useMMOnEndEffect && p.settings->explosionMaterial >= 0 && m_ground.waterLevel) {
					const float surface = m_ground.waterLevel(p.position.x, p.position.z);
					const auto material = static_cast<uint32_t>(p.settings->explosionMaterial);
					// Place the water feedback at the surface above the blast.
					if (p.position.y < surface && terrainHeight(p.position.x, p.position.z) < surface
						&& m_materials && m_materials->cell(material, kWaterDeepMaterial)) {
						queueMaterialImpact(material, kWaterDeepMaterial, 0,
							{p.position.x, surface, p.position.z}, {0, 1, 0});
					}
				}
			}
			continue;
		}
		// A stuck round rides its vehicle; with the vehicle gone it falls
		// again.
		if (p.stuck && p.stuckTo && !rideStuck(p)) {
			p.stuck = false;
			p.stuckTo = 0;
			p.resting = false;
		}
		if (p.resting && !p.stuck && p.lyingOn) {
			const Body* under = findBody(p.lyingOn);
			if (under && (isTitan(p.lyingOn) || isRemoteTitan(p.lyingOn))) {
				// On a Titan's deck it goes with the deck. The mines and
				// sonars are mesh rigid bodies in the engine, which the
				// moving Titan keeps awake (0x005aa0e0 -> 0x006bfad0) and
				// its decks' contacts carry, as they carry a hub here.
				p.position = under->body.position + under->body.rotation.transform(p.stuckLocal);
			} else if (!under || physics::lengthSquared(under->body.position + under->body.rotation.transform(p.stuckLocal) - p.position) > 0.0025f) {
				p.resting = false; // the vehicle moved from under it
				p.lyingOn = 0;
			}
		}
		if (p.ghostObject) {
			// A server projectile's ghost object moves with its round here.
			if (world::Object* ghost = m_objects.find(p.ghostObject)) {
				ghost->setPosition({p.position.x, p.position.y, p.position.z});
			}
		}
		// The radius trigger (the detonation component's update 0x005e9f60,
		// every weapon-detonationTriggerFreq, 0.25 s, 0x008e7260; the
		// countdown +0x14 starts full): with a triggerRadius, everyone with
		// a control object within it (the sphere query, flags 0x1000108;
		// a ladder's soldier for its LadderContainer) is put to the test
		// 0x005e8aa0, and the first that passes sets it off (event 0x1f).
		// It runs in flight as well as lying (the static AA's flak, a
		// triggerAngle 360 proximity fuse). The test:
		//  - by triggerType (+0x64): MTYPersonnel soldiers only, MTYVehicle
		//    neither soldiers nor ladders nor parachutes, MTYPco anyone.
		//  - the owner's side is spared when the one crossing it is a bot
		//    (player slot 0x68, +0xd4), or when the server's
		//    friendlyFireWithMines (DAT_00a3fcc0 +0x58) is off and the mine
		//    has allowFriendlyFireDetonation (+0x7c); a human teammate sets
		//    it off otherwise. A vehicle's player is its driver's (the
		//    control object's slot 0x10); a mine whose owner has gone
		//    spares nobody.
		//  - triggerAngle (+0x78, 0 by default) 0 or less, for all but
		//    soldiers: the point min(distance, triggerRadius) from the mine
		//    towards the object's origin must lie in the object's box
		//    (slot 0x9c, in its frame, 0x005a60a0); and an object touching
		//    nothing (its physics node's +0x249, set each step and cleared
		//    by a contact, slot 0x1b8) only counts with
		//    radiusDetonateWithAirVehicles (+0x5c).
		//  - triggerAngle above 0: in the mine's frame the object's origin
		//    must be ahead (z >= 0) and within tan(angle) x z of the axis
		//    across and up, less half its box's width and height, the edge
		//    included (a pyramid, not a cone; 360 leaves a line ahead as
		//    wide as the box). A soldier's is a metre over his feet, in any
		//    pose (slot 0x60).
		//  - nothing in the way from the mine to its origin (0x006f2530);
		//    for a soldier something in the way is tried again to his body
		//    (0x00586e50 bone 2).
		//  - its speed (the node's velocity, slot 100) at least
		//    triggerVictimMinSpeed (+0x60).
		// The detonation component's update runs only once the round is
		// armed (0x005b3e60: armingDelay, the template's +0x2fc ticks, past
		// its start +0x210): the anti-personnel mine 4 s, the EMP mine 3 s.
		// Its proximity fuse first (detonateDistanceToTarget, +0x50): the
		// seek's target (handed to the component each update, slot 9
		// 0x005e9280) nearer than that sets it off (event 0x1f).
		const bool armed = p.age >= p.settings->armingDelay;
		const bool fused = p.settings->detonateDistanceToTarget > 0;
		const bool radius = p.settings->triggerRadius > 0 && p.settings->triggerType != 0;
		bool triggerTick = false;
		if (p.alive && !p.visual && armed && (fused || radius) && (p.triggerIn -= seconds) < 0) {
			p.triggerIn = kDetonationTriggerFrequency;
			triggerTick = true;
			physics::Vec3 quarry;
			if (fused && seekTargetPoint(p, quarry)
				&& physics::lengthSquared(quarry - p.position)
					< p.settings->detonateDistanceToTarget * p.settings->detonateDistanceToTarget) {
				explode(p.position, *p.settings, p.player, &p);
				p.alive = false;
				continue;
			}
		}
		if (triggerTick && radius) {
			const ProjectileSettings& mine = *p.settings;
			const Player* owner = findPlayer(p.player);
			const auto spared = [&](const Player* who) {
				return owner && who && who->team == owner->team
					&& (who->ai || (!m_friendlyFireWithMines && mine.allowFriendlyFireDetonation));
			};
			const physics::Mat3 frame = roundFrame(p);
			const auto clear = [&](const physics::Vec3& to) {
				physics::CollisionWorld::Hit blocked {};
				return !m_projectileCollision.raycast(p.position, to, blocked);
			};
			const float reach2 = mine.triggerRadius * mine.triggerRadius;
			const int type = mine.triggerType;
			bool tripped = false;
			if (type == 1 || type == 3) {
				for (const auto& owned : m_players) {
					const Player& victim = *owned;
					if (!victim.present || !victim.alive || victim.vehicle || spared(&victim)) {
						continue;
					}
					// The soldier's origin and Soldier_CollisionMesh's box.
					TriggerCandidate c;
					c.soldier = true;
					c.origin = victim.body.position;
					c.boxMin = {-kSoldierBoxWidth / 2, -1.0f, -kSoldierBoxWidth / 2};
					c.boxMax = {kSoldierBoxWidth / 2, kSoldierBoxHeight - 1.0f, kSoldierBoxWidth / 2};
					c.velocity = victim.body.velocity;
					const physics::Vec3 feet = c.origin - physics::Vec3 {0, 1.0f, 0};
					const physics::Vec3 chest = feet + physics::Vec3 {0, 1.2f, 0};
					if (physics::lengthSquared(feet - p.position) > reach2 && physics::lengthSquared(chest - p.position) > reach2) {
						continue;
					}
					if (radiusTriggerShape(mine, p.position, frame, c) && (clear(c.origin) || clear(chest))) {
						tripped = true;
						break;
					}
				}
			}
			if (!tripped && (type == 2 || type == 3)) {
				for (const Body& body : m_bodies) {
					const world::Object* vehicle = m_objects.find(body.object);
					if (!vehicle || vehicle->destroyed() || hitPoints(body.object) == 0) {
						continue;
					}
					const Player* driver = !body.occupants.empty() ? findPlayer(body.occupants.front()) : nullptr;
					if (spared(driver)) {
						continue;
					}
					// The test has no Titan case: a moving Titan (no driver to
					// spare, its node's speed over the motion mine's 0.01 and
					// about the EMP mine's 1, the mine inside its box) sets off
					// the mines lying on its own decks. enhanced.titanDeckMines
					// spares them.
					if (titanDeckMines() && (p.lyingOn == body.object || p.stuckTo == body.object) && isTitan(body.object)) {
						continue;
					}
					// The sphere query: its bounds within the radius.
					const float bound = mine.triggerRadius + body.objectRadius;
					if (physics::lengthSquared(body.body.position - p.position) > bound * bound) {
						continue;
					}
					// Its flag 8 (0x005ea14e): mobile objects only, no static gun or bipod.
					if (!flag(*vehicle->objectTemplate(), "hasMobilePhysics", false)) {
						continue;
					}
					TriggerCandidate c;
					c.origin = body.body.position;
					c.rotation = body.body.rotation;
					c.boxMin = body.boxMin;
					c.boxMax = body.boxMax;
					c.velocity = body.body.velocity;
					c.inAir = body.inAir;
					if (radiusTriggerShape(mine, p.position, frame, c) && clear(c.origin)) {
						tripped = true;
						break;
					}
				}
			}
			if (tripped) {
				explode(p.position, *p.settings, p.player, &p);
				p.alive = false;
				continue;
			}
		}
		if (p.stuck) {
			continue; // the response answers nothing once stuck (0x005e83d0's +0x14 test)
		}
		const physics::Vec3 to = p.position + offset;
		// The nearest of: static objects, vehicles, soldiers, the terrain.
		float best = 2.0f;
		physics::CollisionWorld::Hit hit {};
		uint32_t hitObject = 0;
		uint32_t hitSoldier = 0; // a soldier's capsule hit, and its bone's node
		int hitNode = -1;
		physics::CollisionWorld::Hit candidate {};
		const Body* hitBody = nullptr;
		int hitPart = -1; // the body's collisionPart it met (raycastBody), -1 its root
		// A stationary gun's own mesh is the static world's (Body::fixed):
		// its rounds leave it as a vehicle's leave its hull.
		const Body* stationary = p.shooter ? findBody(p.shooter) : nullptr;
		const uint32_t ownMesh = stationary && stationary->fixed ? p.shooter : 0;
		if (m_projectileCollision.raycast(from, to, candidate, ownMesh) && candidate.fraction < best) {
			best = candidate.fraction;
			hit = candidate;
			hitObject = candidate.owner;
		}
		// The active defence (0x006c07a0, from the projectile's response):
		// a round with activeDefenseEnabled meeting an object whose root has
		// a shield (slot 0x11c) that isn't its firer's root is tested as the
		// segment from its last place against the sphere about the root
		// (0x006bf220: entering from outside, the entry point and the
		// inward normal); entering, it is flagged (+0x268) and the contact
		// is its collision there with the shield's material (0x006c0430,
		// detonateMaterial 2142): it goes off on the shield, short of the hull.
		bool shieldHit = false;
		if (p.settings && p.settings->activeDefenseEnabled) {
			for (const Body& body : m_bodies) {
				if (body.shieldLeft <= 0 || body.shieldRadius <= 0 || body.object == p.shooter) {
					continue;
				}
				const physics::Vec3 c = body.body.position;
				const float r2 = body.shieldRadius * body.shieldRadius;
				if (physics::lengthSquared(from - c) <= r2) {
					continue; // from inside: no entry
				}
				const physics::Vec3 d = to - from;
				const float a = physics::lengthSquared(d);
				const float b = physics::dot(from - c, d);
				const float disc = b * b - a * (physics::lengthSquared(from - c) - r2);
				if (a <= 0 || disc < 0) {
					continue;
				}
				const float t = (-b - std::sqrt(disc)) / a;
				if (t < 0 || t > 1 || t >= best) {
					continue;
				}
				best = t;
				const physics::Vec3 at = from + d * t;
				physics::Vec3 inward = c - at;
				inward = inward * (1.0f / std::max(std::sqrt(physics::lengthSquared(inward)), 1e-5f));
				hit = {t, at, inward * -1.0f, static_cast<uint32_t>(body.shieldMaterial), body.object};
				hitObject = body.object;
				hitBody = &body;
				shieldHit = true;
			}
		}
		// Retail Point projectiles pass a one-sided query to the mesh
		// instance (0x006c0b7b). Closed shells can have inward-facing faces.
		const bool frontOnly = !p.settings->rotationalPoint && !p.settings->basicNode;
		for (const Body& body : m_bodies) {
			if (!body.projectileMesh || body.object == p.shooter) {
				continue;
			}
			const physics::Vec3 localFrom = body.body.rotation.untransform(from - body.body.position);
			const physics::Vec3 localTo = body.body.rotation.untransform(to - body.body.position);
			int part = -1;
			if (raycastBody(body, localFrom, localTo, candidate, &part, frontOnly) && candidate.fraction < best) {
				best = candidate.fraction;
				hitBody = &body;
				hitPart = part;
				hit = candidate;
				hit.point = from + (to - from) * candidate.fraction;
				hit.normal = body.body.rotation.transform(candidate.normal);
				// The face's object: the body's, or a part of a Titan's tree.
				hitObject = candidate.owner ? candidate.owner : body.object;
			}
		}
		// Soldiers on foot: their bones' capsules, the soldier template's
		// setSkeletonCollisionBone records (bone, material, offset, radius,
		// length; 0x004deb29 -> 0x008b7db0 -> 0x008b7d40). The engine cuts
		// the ray to the soldier's bounding sphere first (0x006fa7f0) and
		// takes the roots along that piece; here along the tick's segment.
		// The capsules go in the records' order (0x008b75c0): the first the
		// segment enters (0x006bde70, a root strictly inside the segment)
		// is the hit, not the nearest. The normal is the hit's offset from
		// the capsule's axis.
		for (const auto& owned : m_players) {
			const Player& target = *owned;
			const bool downed = target.manDown && p.settings->damageMandown;
			if ((!target.alive && !downed) || target.object == p.shooter) {
				continue;
			}
			// A soldier seated in an open vehicle (drawn at his seat: seatShown
			// with an animation) is hit where his bones are, as on foot (the
			// original lets the driver of an FAV be shot, the vehicle surviving);
			// one hidden in a closed seat is not, and not by a round fired
			// from his own vehicle.
			if (target.vehicle) {
				const world::Object* seated = m_objects.find(target.object);
				if (!seated || seated->hidden() || !target.seatAnimation || target.vehicle == p.shooter) {
					continue;
				}
				const Player* shooter = soldierPlayer(p.shooter);
				if (shooter && shooter->vehicle == target.vehicle) {
					continue;
				}
			}
			// The soldier's bounding sphere first (0x006fa7f0): a living
			// soldier's bones lie within 4 m of its origin (the rewrite's
			// sphere; a lying body's ragdoll is tested whole).
			if (target.alive && !target.ragDoll) {
				const physics::Vec3 d = to - from;
				const float span = physics::lengthSquared(d);
				const float along = span > 0 ? std::clamp(physics::dot(target.body.position - from, d) / span, 0.0f, 1.0f) : 0.0f;
				if (physics::lengthSquared(from + d * along - target.body.position) > 16.0f) {
					continue;
				}
			}
			std::vector<Capsule> capsules = soldierCapsules(target.object);
			if (downed && !target.ragDoll) {
				// Lying without a ragdoll: along the ground from the feet.
				if (const world::Object* body = m_objects.find(target.object)) {
					const float yaw = body->rotation().x * 3.14159265f / 180.0f;
					const physics::Vec3 feet {body->position().x, body->position().y + 0.25f, body->position().z};
					capsules = {{feet, feet + physics::Vec3 {std::sin(yaw), 0, std::cos(yaw)} * 1.7f, 0.35f, 24}};
				}
			}
			for (const Capsule& capsule : capsules) {
				float roots[2];
				if (physics::segmentCapsuleCrossings(from, to, capsule.a, capsule.b, capsule.radius, roots) == 0) {
					continue;
				}
				const float t = roots[0];
				if (t < best) {
					best = t;
					const physics::Vec3 at = from + (to - from) * t;
					const physics::Vec3 axis = capsule.b - capsule.a;
					const float along = physics::lengthSquared(axis) > 0
						? std::clamp(physics::dot(at - capsule.a, axis) / physics::lengthSquared(axis), 0.0f, 1.0f)
						: 0.0f;
					physics::Vec3 out = at - (capsule.a + axis * along);
					const float length = std::sqrt(physics::lengthSquared(out));
					out = length * length > 1e-5f ? out * (1.0f / length) : physics::Vec3 {0, 1, 0};
					hit = {t, at, out, capsule.material, target.object};
					hitObject = target.object;
					hitSoldier = target.object;
					hitNode = capsule.node;
					hitBody = nullptr;
				}
				break; // the first capsule hit
			}
		}
		// A joined client's rounds meet the others' soldiers too (their
		// impact effects; the server's hits are the server's).
		for (const auto& [soldierObject, remote] : m_remoteSoldiers) {
			if (!p.visual || soldierObject == p.shooter) {
				continue;
			}
			const world::Object* body = m_objects.find(soldierObject);
			if (!body) {
				continue;
			}
			const physics::Vec3 feet {body->position().x, body->position().y, body->position().z};
			const physics::Vec3 d = to - from;
			const float span = physics::lengthSquared(d);
			const float along = span > 0 ? std::clamp(physics::dot(feet - from, d) / span, 0.0f, 1.0f) : 0.0f;
			if (physics::lengthSquared(from + d * along - feet) > 16.0f) {
				continue;
			}
			std::vector<Capsule> capsules;
			for (const HitBone& bone : remote.hitBones) {
				if (bone.node < 0 || static_cast<size_t>(bone.node) >= remote.worldPose.size()) {
					continue;
				}
				const anim::Matrix& m = remote.worldPose[static_cast<size_t>(bone.node)];
				const physics::Vec3 start {bone.offset.x, bone.offset.z, bone.length >= 0 ? bone.offset.y : -bone.offset.y};
				capsules.push_back({modelToWorld(*body, transformPoint(m, start)),
					modelToWorld(*body, transformPoint(m, start + physics::Vec3 {0, -bone.length, 0})), bone.radius,
					bone.material, bone.node});
			}
			if (capsules.empty()) {
				capsules.push_back({feet + physics::Vec3 {0, 0.5f, 0}, feet + physics::Vec3 {0, 1.5f, 0}, 0.35f, 0});
			}
			for (const Capsule& capsule : capsules) {
				float roots[2];
				if (physics::segmentCapsuleCrossings(from, to, capsule.a, capsule.b, capsule.radius, roots) == 0) {
					continue;
				}
				if (roots[0] < best) {
					best = roots[0];
					const physics::Vec3 at = from + (to - from) * best;
					const physics::Vec3 axis = capsule.b - capsule.a;
					const float t = physics::lengthSquared(axis) > 0
						? std::clamp(physics::dot(at - capsule.a, axis) / physics::lengthSquared(axis), 0.0f, 1.0f)
						: 0.0f;
					physics::Vec3 out = at - (capsule.a + axis * t);
					const float length = std::sqrt(physics::lengthSquared(out));
					out = length * length > 1e-5f ? out * (1.0f / length) : physics::Vec3 {0, 1, 0};
					hit = {best, at, out, capsule.material, soldierObject};
					hitObject = soldierObject;
					hitSoldier = soldierObject;
					hitNode = capsule.node;
					hitBody = nullptr;
				}
				break;
			}
		}
		if (m_ground.raycast) {
			float fraction = 0;
			physics::Vec3 normal {}, at {};
			if (m_ground.raycast(from, to, fraction, at, normal) && fraction < best) {
				best = fraction;
				const uint32_t material = m_ground.material ? m_ground.material(at.x, at.z) : 0;
				hit = {best, at, normal, material, 0};
				hitObject = 0;
				hitBody = nullptr;
			}
		} else if (m_ground.height && m_ground.heightAndNormal) {
			// Bracket the terrain crossing, including any nearer object hit, then
			// refine it along the actual path. The previous sample's x/z could be
			// substantially past the contact for a fast, shallow projectile.
			// This still samples the height function; it is not the retail
			// heightmap's cell-by-cell segment traversal (0x006d3210).
			constexpr int kSamples = 8;
			float previous = 0.0f;
			const float limit = std::min(best, 1.0f);
			for (int i = 1; i <= kSamples && previous < limit; ++i) {
				const float t = std::min(static_cast<float>(i) / kSamples, limit);
				const physics::Vec3 point = from + (to - from) * t;
				if (point.y < m_ground.height(point.x, point.z)) {
					float lo = previous, hi = t;
					for (int n = 0; n < 16; ++n) {
						const float mid = (lo + hi) * 0.5f;
						const physics::Vec3 probe = from + (to - from) * mid;
						if (probe.y < m_ground.height(probe.x, probe.z)) hi = mid;
						else lo = mid;
					}
					best = hi;
					physics::Vec3 at = from + (to - from) * best;
					physics::Vec3 normal {0, 1, 0};
					at.y = m_ground.heightAndNormal(at.x, at.z, normal);
					const uint32_t material = m_ground.material ? m_ground.material(at.x, at.z) : 0;
					hit = {best, at, normal, material, 0};
					hitObject = 0;
					hitBody = nullptr;
					break;
				}
				previous = t;
			}
		}
		// Armoured rounds (C4, mines) are objects to the original's ray; the rewrite's live outside the object manager, so
		// they are tested here, nearer than anything above.
		// (roundOnSegment: a sphere, not the mesh).
		Projectile* hitRound = nullptr;
		for (Projectile& q : m_projectiles) {
			float t = 0;
			if (&q == &p || !roundOnSegment(q, from, to, t) || t >= best) {
				continue;
			}
			best = t;
			const physics::Vec3 at = from + (to - from) * t;
			physics::Vec3 out = at - q.position;
			out = out * (1.0f / std::max(std::sqrt(physics::lengthSquared(out)), 1e-5f));
			hit = {t, at, out, static_cast<uint32_t>(q.settings->material), 0};
			hitObject = 0;
			hitSoldier = 0;
			hitBody = nullptr;
			hitRound = &q;
		}
		// Both Point and RotationalPoint detect the exposed water surface
		// (0x006c0560 and 0x006c0f90). Only Point uses it as a solid hit here.
		const bool pointWaterHit = frontOnly && !p.settings->bounces;
		const bool thrownWaterEntry = p.settings->rotationalPoint && p.settings->bounces;
		if ((pointWaterHit || thrownWaterEntry) && m_ground.waterLevel) {
			const float sea = m_ground.waterLevel(from.x, from.z);
			if (from.y >= sea && to.y < sea) {
				const float fraction = (from.y - sea) / (from.y - to.y);
				const physics::Vec3 at = from + (to - from) * fraction;
				if (fraction < best && terrainHeight(at.x, at.z) < sea) {
					const physics::Vec3 surface {at.x, sea, at.z};
					if (thrownWaterEntry) {
						const uint32_t own = static_cast<uint32_t>(std::max(p.settings->material, 0));
						if (m_materials && m_materials->cell(own, kWaterDeepMaterial)) {
							queueMaterialImpact(own, kWaterDeepMaterial, 0, surface, {0, 1, 0});
						}
					} else {
						best = fraction;
						hit = {best, surface, {0, 1, 0}, kWaterDeepMaterial, 0};
						hitObject = hitSoldier = 0;
						hitBody = nullptr;
						hitRound = nullptr;
					}
				}
			}
		}
		// onlyDetonateOnMaterial within its time (0x005b4ff0): an object of
		// another material that is no Titan's is destroyed on the server
		// (3e10 through the game logic's damage) and the projectile flies
		// on; a Titan's any face, or the terrain, sets it off as usual.
		if (best <= 1.0f && p.settings->onlyDetonateOnMaterial >= 0 && hitObject != 0
			&& (p.settings->onlyDetonateOnMaterialTime <= 0 || p.age < p.settings->onlyDetonateOnMaterialTime)
			&& hit.material != static_cast<uint32_t>(p.settings->onlyDetonateOnMaterial)) {
			const Titan* struck = nullptr;
			int part = 0;
			if (!titanPart(hitObject, struck, part)) {
				if (!p.visual) {
					loseHitPoints(hitObject, 3e10f, -1);
				}
				continue;
			}
		}
		if (best <= 1.0f && p.settings->bounces && p.lockedOn && hitObject == p.lockedOn) {
			// A magnet at its quarry: its collision sets it off.
			detonateHit(p, hit.point, hit.normal, hitObject, hit.material);
			p.alive = false;
			continue;
		}
		if (best <= 1.0f && p.settings->bounces) {
			// A thrown object's contact (RotationalPoint: the response
			// 0x006c0cb0, its solve 0x006c0d00): pushed out of the surface,
			// the part of the velocity along the normal reversed times the
			// mean of the two materials' elasticity (MaterialManager slot
			// 0x80), the sliding part times 1 - their friction (slot 0x88,
			// at most 1); none on a material with water physics. A frag
			// grenade (Grenade_hand: friction 0.25, elasticity 0.5) on grass
			// (0.8, 0) keeps 0.475 of its slide and 0.25 of its bounce. The
			// engine has no rest speed (only the spin stops, under
			// |v|^2 0.1); the rewrite's projectiles lie still (for mines'
			// triggers and the fuse) under that on a face turned up. Mesh
			// projectiles (C4, mines, hubs) are rigid bodies in the engine
			// (ResponsePhysics); here they bounce the same way, unless
			// their StickyCollisionComp holds them (stickProjectile). The
			// terrain's material comes from the level's material map.
			const physics::Vec3 n = hit.normal;
			const uint32_t own = static_cast<uint32_t>(std::max(p.settings->material, 0));
			const physics::Material* surface = m_materials ? m_materials->find(hit.material) : nullptr;
			if (surface && surface->hasWaterPhysics) {
				continue;
			}
			if (p.settings->sticky && stickProjectile(p, hit, hitObject, hitBody, hitSoldier != 0)) {
				continue;
			}
			const float elasticity = m_materials ? (m_materials->elasticity(hit.material) + m_materials->elasticity(own)) * 0.5f : 0.25f;
			const float friction = m_materials ? m_materials->friction(own, hit.material) : 0.5f;
			p.velocity = bounceVelocity(p.velocity, n, elasticity, friction);
			if (p.turns) {
				p.spin = bounceSpin(p.spin, p.velocity);
			}
			p.position = hit.point + n * 0.01f - offset;
			p.acceleration = {};
			// A tracer sits on the round from a hit on and grows again from
			// there (0x005b4980's restart of +0x1dc, +0x23c set).
			p.tracerHit = true;
			p.tracerStart = p.position;
			if (physics::lengthSquared(p.velocity) < 0.1f && n.y > 0.7f) {
				p.velocity = {};
				p.resting = true;
				p.lyingOn = hitBody ? hitBody->object : 0;
				if (hitBody) {
					p.stuckLocal = hitBody->body.rotation.untransform(p.position - hitBody->body.position);
				}
			}
			continue;
		}
		if (best <= 1.0f) {
			// A dud (detonateDelay, 0x005b4ff0): hit within that long of its
			// start (its age before this tick's step: 0 at the spawn tick), it
			// meets the face as dudMaterial and is removed without going off
			// or going through (0x005b54e0).
			const bool dud = p.settings->detonateDelay != 0 && p.age - seconds <= p.settings->detonateDelay;
			const uint32_t ownMaterial = static_cast<uint32_t>(dud ? p.settings->dudMaterial : p.settings->material);
			const physics::Vec3 travelled = hit.point - p.origin;
			const float amount = p.settings->damageAt(std::sqrt(physics::lengthSquared(travelled))) * p.damageScale;
			if (hitRound && !p.visual) {
				damageRound(*hitRound, amount, ownMaterial);
			}
			if (hitObject != 0 && !p.visual) {
				Player* shooter = findPlayer(p.player);
				if (shooter && hitObject != shooter->object && hitPoints(hitObject) >= 0) {
					++shooter->roundsHit; // bulletsGivingDamage
				}
				if (Player* downed = downedPlayer(hitObject)) {
					shockDowned(*downed, *p.settings, amount, hit.material, p.player);
				} else if (Player* mate = p.settings->resurrect && hitObject == hitSoldier ? soldierPlayer(hitObject) : nullptr;
						   mate && shooter && mate->team == shooter->team) {
					// The paddles' hit (game logic slot 0x100, 0x004ba5c0) goes
					// on to the damage (0x005a3bd0) only for a teammate on a
					// downed body or an enemy on a standing one: a standing
					// teammate takes nothing.
				} else {
					Player* victim = hitObject == hitSoldier ? soldierPlayer(hitObject) : nullptr;
					if (victim && hitPoints(hitObject) > 0 && physics::lengthSquared(p.velocity) > 0) {
						victim->armourHitNode = hitNode;
						victim->armourHitDirection = p.velocity * (1 / std::sqrt(physics::lengthSquared(p.velocity)));
						victim->armourHitModifier = p.settings->hitImpactModifier;
						victim->armourHitTick = m_ticks;
					}
					damage(hitObject, amount, ownMaterial, hit.material, p.player, false, &p.origin); // +0x1fc, the launch point
					if (victim) {
						playHitReaction(*victim, hitNode, p.velocity);
					}
				}
			}
			m_impacts.push_back({hit.point, hit.normal, hitObject, hit.material, amount});
			++m_impactsTotal;
			// After the hit's damage the game logic's hit (0x005a4dd0) asks
			// the round to go on (the +0x184 interface's slot 0xd4,
			// 0x005b54e0), which hands it to its DefaultPenetrateComp
			// (+0x1ac, 0x005eaca0); refused, the round is removed (slot
			// 0x100 (0x1f)) and goes off.
			// A shield hit (its contact, above) is no face to go through.
			const bool onShield = shieldHit && hitBody && hitBody->shieldLeft > 0 && hitObject == hitBody->object
				&& hit.material == static_cast<uint32_t>(hitBody->shieldMaterial) && hitSoldier == 0;
			const physics::Vec3 impactVelocity = p.velocity;
			const bool through = !dud && !onShield && penetrate(p, hit, hitObject, hitBody, hitSoldier != 0);
			// Any detonation component goes off (0x005e9300 has no radius
			// gate): the silo missile's radius 0 still starts its end effect.
			if (p.settings->detonates && !through && !dud) {
				detonateHit(p, hit.point, hit.normal, hitObject, hit.material);
			}
			// 0x005a4dd0: a sufficiently fast or approaching hit, at least
			// 11 ticks since this projectile's previous impact feedback.
			const bool playImpact = (physics::dot(impactVelocity, hit.normal) < -0.5f
				|| std::sqrt(physics::lengthSquared(impactVelocity)) > 10.0f)
				&& m_ticks - p.lastImpactTick >= 11;
			uint32_t impactIndex = 0;
			if (playImpact) {
				p.lastImpactTick = m_ticks;
				impactIndex = materialImpactIndex(ownMaterial, hit.material, impactVelocity, hit.normal);
				queueMaterialImpact(ownMaterial, hit.material, impactIndex, hit.point, hit.normal);
			}
			// Its decal (the cell's decal template) on the terrain or a static
			// object, or in a vehicle's space; none on soldiers.
			const std::string* decal = playImpact && materialImpactInView(hit.point)
				? materialImpactTemplate(m_materials, ownMaterial, hit.material, impactIndex, &physics::MaterialCell::decalTemplates)
				: nullptr;
			if (decal && !hitBody && !hitRound
				&& std::none_of(m_players.begin(), m_players.end(),
					[hitObject](const auto& player) { return hitObject != 0 && player->object == hitObject; })
				&& !m_remoteSoldiers.count(hitObject)) {
				m_effects.spawnDecal(*decal, hit.point, hit.normal, hitObject);
			} else if (decal && hitBody) {
				// On a vehicle: kept in its space, moving with it (the
				// object's own decal set, 0x0063c000 / RendDX9 0x100e6b70);
				// on one of its collisionPart children, that part's own set
				// and mesh (0x005a36d0 takes the hit object's), in the
				// part's space, moving with the part.
				physics::Mat3 partRotation;
				physics::Vec3 partPosition;
				if (hitPart >= 0 && !shieldHit && collisionPartFrame(hitBody->object, hitPart, partRotation, partPosition)) {
					m_effects.spawnPartDecal(*decal, hit.point, hit.normal, hitBody->object, hitPart,
						hitBody->body.rotation.transform(partPosition) + hitBody->body.position,
						partRotation * hitBody->body.rotation);
				} else if (const world::Object* holder = m_objects.find(hitBody->object)) {
					const world::Vec3& at = holder->position();
					const world::Vec3& turn = holder->rotation();
					m_effects.spawnDecal(*decal, hit.point, hit.normal, hitBody->object,
						{at.x, at.y, at.z}, {turn.x, turn.y, turn.z});
				}
			}
			if (m_impacts.size() > 64) {
				m_impacts.erase(m_impacts.begin());
			}
			p.alive = through;
		}
	}
	m_damageAuto = false;
	m_damageWeapon.clear();
	m_projectiles.erase(std::remove_if(m_projectiles.begin(), m_projectiles.end(),
							[](const Projectile& p) { return !p.alive; }),
		m_projectiles.end());
}

bool GameWorld::stickProjectile(Projectile& p, const physics::CollisionWorld::Hit& hit, uint32_t hitObject,
	const Body* hitBody, bool soldier)
{
	const ProjectileSettings& s = *p.settings;
	// An object answering PlayerControlObject's interface (0xc4c5) whose
	// template isn't exactly one (0xc4c2): a soldier, a parachute, a drone
	// (UAVVehicle, RemoteControlledObject): the round bounces off.
	if (soldier) {
		return false;
	}
	const world::Object* root = hitBody ? m_objects.find(hitBody->object) : nullptr;
	if (hitBody && (!root || !root->objectTemplate() || !sameName(root->objectTemplate()->typeName(), "PlayerControlObject"))) {
		return false;
	}
	// A face steeper than maxStickAngle (its normal's y under the cosine).
	if (hit.normal.y < s.maxStickCos) {
		return false;
	}
	// The surface's material (the manager's slot 0x30): unknown, or with
	// water physics (the material's slot 0x68, +0x2d), no.
	if (m_materials && m_materials->materialCount() > 0) {
		const physics::Material* surface = m_materials->find(hit.material);
		if (!surface || surface->hasWaterPhysics) {
			return false;
		}
	}
	const bool terrain = hitObject == 0 && !hitBody;
	if (terrain) {
		if (!s.stickToTerrain) {
			return false;
		}
	} else {
		// A vehicle (the hit's root answers 0xc4c5) without stickToVehicles,
		// or any object without stickToStaticObjects: no.
		if ((hitBody && !s.stickToVehicles) || !s.stickToStaticObjects) {
			return false;
		}
	}
	// Stuck (+0x14 = 1): at the contact, its up along the face's normal;
	// on a vehicle its place kept in the vehicle's frame (the engine finds
	// the hit part's RotationalBundle, 0x006f2d70(.., 0x947d), and keeps
	// the transform relative to it; here the vehicle's body). A control
	// point's tree (0x94a5) is no parent: the round stays in the world.
	p.stuck = true;
	p.resting = true;
	p.velocity = {};
	p.acceleration = {};
	p.position = hit.point + hit.normal * 0.01f;
	p.stuckNormal = hit.normal;
	p.stuckTo = 0;
	if (hitBody && !(root && root->objectTemplate() && sameName(root->objectTemplate()->typeName(), "ControlPoint"))) {
		p.stuckTo = hitBody->object;
		p.stuckLocal = hitBody->body.rotation.untransform(p.position - hitBody->body.position);
		p.stuckLocalNormal = hitBody->body.rotation.untransform(hit.normal);
	}
	p.tracerHit = true;
	p.tracerStart = p.position;
	return true;
}

bool GameWorld::rideStuck(Projectile& p)
{
	physics::Vec3 at;
	physics::Mat3 rotation;
	if (const Body* body = findBody(p.stuckTo)) {
		at = body->body.position;
		rotation = body->body.rotation;
	} else if (const world::Object* object = p.visual ? m_objects.find(p.stuckTo) : nullptr) {
		// A joined client's: the object of the ghost it stuck to, as the
		// server's updates place it (its body is the server's).
		at = {object->position().x, object->position().y, object->position().z};
		rotation = physics::Mat3::fromYawPitchRoll({object->rotation().x, object->rotation().y, object->rotation().z});
	} else {
		return false;
	}
	p.position = at + rotation.transform(p.stuckLocal);
	p.stuckNormal = rotation.transform(p.stuckLocalNormal);
	p.velocity = {};
	return true;
}

bool GameWorld::soldierPathClear(int team, const physics::Vec3& from, const physics::Vec3& to) const
{
	for (const Body& body : m_bodies) {
		const physics::CollisionWorld* mesh = (team == 1 || team == 2) && body.teamSoldierMesh[team - 1]
			? body.teamSoldierMesh[team - 1].get()
			: body.soldierMesh.get();
		physics::CollisionWorld::Hit hit {};
		if (mesh
			&& mesh->raycast(body.body.rotation.untransform(from - body.body.position),
				body.body.rotation.untransform(to - body.body.position), hit)) {
			return false;
		}
	}
	return true;
}

GameWorld::Player* GameWorld::findPlayer(int id) const
{
	Player* player = id >= 0 && static_cast<size_t>(id) < m_players.size() ? m_players[static_cast<size_t>(id)].get() : nullptr;
	return player && player->present ? player : nullptr;
}

GameWorld::Player* GameWorld::soldierPlayer(uint32_t object) const
{
	if (object == 0) {
		return nullptr;
	}
	for (const auto& player : m_players) {
		if (player->alive && player->object == object) {
			return player.get();
		}
	}
	return nullptr;
}

int GameWorld::playerOf(uint32_t object) const
{
	if (object == 0) {
		return -1;
	}
	for (const auto& player : m_players) {
		if (player->alive && (player->object == object || player->vehicle == object)) {
			return player->id;
		}
	}
	return -1;
}

bool GameWorld::isCloakedObject(uint32_t object) const
{
	if (object == 0) {
		return false;
	}
	for (const auto& player : m_players) {
		if (player->alive && player->cloaked
			&& (player->object == object || player->weaponObject == object || player->kitObject == object)) {
			return true;
		}
	}
	return false;
}

void GameWorld::restartPlayers(float spawnIn)
{
	for (const auto& owned : m_players) {
		Player& player = *owned;
		if (!player.present) {
			continue;
		}
		// Those in the game (a soldier, or a bot's wait) spawn again at the
		// end (autoRespawn); a player yet to spawn still asks to.
		const bool playing = player.alive || player.manDown || player.respawnIn > 0 || player.ai;
		if (player.alive) {
			kill(player, nullptr, 0);
		}
		if (player.manDown) {
			finishDeath(player, BodyFate::Remove);
		}
		player.kills = player.deaths = player.teamKills = 0;
		player.killer = -1;
		player.respawnIn = playing ? spawnIn : 0;
	}
}

void GameWorld::holdSpawn(int id, float spawnIn)
{
	if (Player* player = findPlayer(id); player && !player->alive) {
		player->respawnIn = spawnIn;
	}
}

// The rest of the countdown's reset (GameLogic::reset 0x004ce910, from the
// round's slot 0x24 0x004be630): after the soldiers (0x004ce850, see
// restartPlayers) the object manager drops what the round made (slot 0x98;
// the reset asserts the PlayerControlObject and projectile maps empty
// after it), the Titan sync starts over (0x00561cf0), and the spawners,
// back at their start, make the vehicles anew: so the vehicles, the
// Titans and what they carry, the rounds and mines in the world, the kits
// on the ground, the deployed gadgets, drones, pods and parachutes go, and
// the control points return to the level's teams.
void GameWorld::resetRound()
{
	for (const auto& [id, upgrades] : m_fieldUnlocks) {
		if (Player* player = findPlayer(id)) {
			auto& choices = player->unlocked;
			choices.erase(std::remove_if(choices.begin(), choices.end(), [&](const std::string& name) {
				return std::find(upgrades.containers.begin(), upgrades.containers.end(), name) != upgrades.containers.end()
					&& std::find(player->owned.begin(), player->owned.end(), name) == player->owned.end();
			}), choices.end());
		}
	}
	m_fieldUnlocks.clear();
	m_squadOrderScores.clear();
	std::vector<uint32_t> gone;
	// The Titans' own objects first: their carried spawners and supply
	// points (out of m_spawners with them), and their spawn points.
	for (Titan& titan : m_titans) {
		removeTitanCarried(titan);
		for (const Titan::Spawn& spawn : titan.spawnPoints) {
			gone.push_back(spawn.object);
		}
		gone.push_back(titan.object);
	}
	m_titans.clear();
	m_newSpawners.clear();
	for (const auto& spawner : m_spawners) {
		gone.insert(gone.end(), spawner->spawned().begin(), spawner->spawned().end());
		gone.push_back(spawner->lastSpawned());
	}
	for (const auto& [object, abandonment] : m_abandonment) {
		gone.push_back(object);
	}
	m_abandonment.clear();
	for (const Silo& silo : m_silos) {
		gone.push_back(silo.object);
	}
	m_silos.clear();
	for (const DroppedKit& kit : m_droppedKits) {
		gone.push_back(kit.object);
	}
	m_droppedKits.clear();
	m_titanRiders.clear();
	for (const Supply& supply : m_supplies) {
		gone.push_back(supply.object);
	}
	m_supplies.clear();
	for (const auto& [key, object] : m_deployed) {
		gone.push_back(object);
	}
	m_deployed.clear();
	m_sentryKits.clear();
	m_keptObjects.clear();
	for (const Drone& drone : m_drones) {
		gone.push_back(drone.object);
	}
	m_drones.clear();
	m_sentryGuns.clear();
	m_remoteAutoGuns.clear();
	m_remoteAutoSeats.clear();
	m_seatControllers.clear();
	for (const Pod& pod : m_pods) {
		gone.push_back(pod.object);
	}
	m_pods.clear();
	for (const Parachute& chute : m_parachutes) {
		gone.push_back(chute.object);
	}
	m_parachutes.clear();
	for (const Corpse& corpse : m_corpses) {
		gone.push_back(corpse.object);
	}
	m_corpses.clear();
	for (const SeatCorpse& corpse : m_seatCorpses) {
		gone.push_back(corpse.object);
	}
	m_seatCorpses.clear();
	// The commander's supply drops and the deployed hubs' supplies (the
	// level's own supply points, placed, stay).
	m_crates.erase(std::remove_if(m_crates.begin(), m_crates.end(),
					   [&](const Crate& c) {
						   if (!c.carried) {
							   gone.push_back(c.object);
						   }
						   return !c.carried;
					   }),
		m_crates.end());
	for (Projectile& p : m_projectiles) {
		p.alive = false;
	}
	m_projectiles.clear();
	m_strikes.clear();
	m_strikeFire.clear();
	for (const uint32_t object : gone) {
		if (object && m_objects.find(object)) {
			stopArmorEffects(object);
			m_hiddenChildren.erase(object);
			m_objects.remove(object);
		}
	}
	m_spawnGroups.clear();
	m_spawnGroupIds.clear();
	m_mobileSpawnGroupIds.clear();
	m_nextSpawnGroupId = 1;
	m_spawnGroupLimitLogged = false;
	for (const auto& player : m_players) {
		if (player && player->present) player->spawnGroupChoice = -1;
	}
	for (const auto& owned : m_objects.objects()) {
		if (owned->objectTemplate() && sameName(owned->objectTemplate()->typeName(), "SpawnPoint")) {
			registerControlSpawnPoint(*owned);
		}
	}
	for (const auto& owned : m_objects.objects()) {
		if (owned->objectTemplate() && sameName(owned->objectTemplate()->typeName(), "PlayerControlObject")) {
			registerMobileSpawnGroupsForObject(owned->id());
		}
	}
	// The control points to the level's owners, the spawners to their start
	// (0x005ae580) with their points' teams, as startRound sets them.
	for (ControlPoint& point : m_controlPoints) {
		const world::ObjectTemplate* t = point.object ? point.object->objectTemplate() : nullptr;
		point.team = t ? integer(*t, "team", 0) : 0;
		point.flag = point.team;
		point.flagHeight = point.team != 0 ? 1.0f : 0.0f;
		point.playerId = -1;
		if (point.object) {
			point.object->setTeam(point.team);
		}
	}
	m_state = RoundState::BeforeStart;
	for (const auto& spawner : m_spawners) {
		spawner->reset(m_random);
	}
	for (const ControlPoint& point : m_controlPoints) {
		for (const auto& spawner : m_spawners) {
			if (spawner->settings().controlPointId == point.id && point.id != -1) {
				spawner->setTeam(point.team, m_state);
			}
		}
	}
	m_state = RoundState::Playing;
	updateSpawnGroups();
}

void GameWorld::setPlayerName(int id, const std::string& name)
{
	if (Player* player = findPlayer(id)) {
		player->name = name;
	}
}

int GameWorld::addPlayer(const std::string& name, int team, bool ai)
{
	// The lowest free id (a removed player's), else a new one.
	size_t slot = 0;
	while (slot < m_players.size() && m_players[slot]->present) {
		++slot;
	}
	auto player = std::make_unique<Player>();
	player->id = static_cast<int>(slot);
	player->name = name;
	player->team = team;
	player->ai = ai;
	// Every human owns every unlock; only the chosen ones (none until the kit or customise screen
	// picks some) replace the kit's items, while the owned replaceWithoutEquip ones apply anyway.
	player->allUnlocked = !ai;
	player->unlockChosen = !ai;
	player->created = m_playersMade++;
	if (!ai) {
		player->connectedAt = m_time; // 0x004a8460: slot 0x8c with 1 for a human
	}
	if (slot < m_players.size()) {
		m_players[slot] = std::move(player);
	} else {
		m_players.push_back(std::move(player));
	}
	if (m_addingLocal) {
		m_player = m_players[slot].get(); // the scripts' PlayerConnect sees the local player as such
	}
	raise("PlayerConnect", {ScriptValue::player(static_cast<int>(slot))});
	return static_cast<int>(slot);
}

void GameWorld::setPlayerConnected(int id)
{
	if (Player* player = findPlayer(id)) {
		player->connectedAt = m_time;
	}
}

bool GameWorld::removePlayer(int id)
{
	Player* player = findPlayer(id);
	if (!player) {
		return false;
	}
	if (player->alive) {
		kill(*player, nullptr, 0);
	}
	if (player->manDown) {
		finishDeath(*player);
	}
	if (player->squad != 0) {
		joinSquad(id, 0);
	}
	if (commander(player->team) == id) {
		resignCommander(id);
	}
	raise("PlayerDisconnect", {ScriptValue::player(id)});
	m_fieldUnlocks.erase(id);
	keepProjectilesOf(id);
	for (Body& body : m_bodies) {
		if (body.lastShooter.player == id) {
			body.lastShooter = {};
		}
	}
	// What lingers of it is left to the round (the corpse has its own
	// countdown); the player itself goes.
	player->present = false;
	player->alive = false;
	player->respawnIn = 0;
	player->team = 0;
	player->squad = 0;
	player->input = {};
	player->object = 0;
	player->vehicle = 0;
	player->seat = -1;
	if (m_player == player) {
		m_player = nullptr;
	}
	return true;
}

bool GameWorld::setSpectator(int id, bool spectator)
{
	Player* player = findPlayer(id);
	if (!player) {
		return false;
	}
	player->spectator = spectator; // 0x0059b740
	return true;
}

bool GameWorld::setPlayerTeam(int id, int team)
{
	Player* player = findPlayer(id);
	if (!player || (team != 1 && team != 2) || player->alive) {
		return false;
	}
	if (player->team == team) {
		return true;
	}
	if (player->squad != 0) {
		joinSquad(id, 0);
	}
	if (commander(player->team) == id) {
		resignCommander(id);
	}
	player->team = team;
	raise("PlayerChangeTeams", {ScriptValue::player(id), ScriptValue::integer(0)});
	return true;
}

bool GameWorld::spawnSoldier(int id)
{
	Player* player = findPlayer(id);
	if (!player || player->alive) {
		return false;
	}
	if (player->manDown) {
		finishDeath(*player);
	}
	return spawnSoldier(*player) != nullptr;
}

int GameWorld::joinPlayer(int team)
{
	if (!m_player) {
		m_addingLocal = true;
		const int id = addPlayer("Player", team, false);
		m_addingLocal = false;
		m_player = findPlayer(id);
		if (m_player) {
			m_player->unlocked = localPlayerUnlocks;
			m_player->owned = localPlayerOwned;
		}
	}
	if (!m_player) {
		return -1;
	}
	if (!m_player->alive) {
		m_player->team = team;
	}
	return m_player->id;
}

world::Object* GameWorld::spawnPlayer(int team)
{
	const int id = joinPlayer(team);
	if (id < 0) {
		return nullptr;
	}
	if (m_player->alive) {
		return m_objects.find(m_player->object);
	}
	if (m_player->manDown) {
		finishDeath(*m_player);
	}
	return spawnSoldier(*m_player);
}

std::vector<GameWorld::PlayerInfo> GameWorld::playerList() const
{
	std::vector<PlayerInfo> list;
	for (const auto& player : m_players) {
		if (!player->present) {
			continue;
		}
		PlayerInfo info;
		playerInfo(player->id, info);
		list.push_back(std::move(info));
	}
	return list;
}

bool GameWorld::playerHandles(int id, PlayerHandles& handles) const
{
	const Player* player = findPlayer(id);
	if (!player) {
		return false;
	}
	handles.alive = player->alive;
	handles.soldier = player->alive ? player->object : 0;
	handles.vehicle = player->alive ? player->vehicle : 0;
	handles.weapon = player->alive ? player->weaponObject : 0;
	handles.kit = player->alive ? player->kitObject : 0;
	return true;
}

bool GameWorld::playerInfo(int id, PlayerInfo& info) const
{
	const Player* player = findPlayer(id);
	if (!player) {
		return false;
	}
	PlayerHandles handles;
	playerHandles(id, handles);
	info.id = player->id;
	info.name = player->name;
	info.team = player->team;
	info.ai = player->ai;
	info.created = player->created;
	info.connectedAt = player->connectedAt;
	info.spectator = player->spectator;
	info.gunShots = player->gunShots;
	info.alive = handles.alive;
	info.killer = player->killer;
	info.soldier = handles.soldier;
	info.vehicle = handles.vehicle;
	info.seat = player->alive && player->vehicle ? player->seat : -1;
	info.driving = info.seat == 0 && !isTitan(player->vehicle);
	info.kit = handles.kit;
	if (player->kitObject) {
		info.bodyKit = player->kitObject;
		info.bodyKitWearer = player->object;
	}
	info.weapon = handles.weapon;
	// The host's handles: the soldier (or the corpse) while its object is
	// kept; aboard, the vehicle (its seat's remote-controlled object reads
	// as the soldier: slot 0x148).
	const uint32_t kept = player->object && m_objects.find(player->object) ? player->object
		: player->lastSoldier && m_objects.find(player->lastSoldier) ? player->lastSoldier
																	 : 0;
	info.heldSoldier = player->alive ? player->object : 0;
	info.heldVehicle = player->alive && player->vehicle && m_objects.find(player->vehicle) ? player->vehicle : kept;
	info.respawnIn = player->respawnIn;
	info.manDown = player->manDown;
	info.squad = player->squad;
	const auto score = m_squadOrderScores.find({player->team, player->squad});
	info.squadOrderPoints = score == m_squadOrderScores.end() ? 0 : score->second.points;
	info.squadOrderMax = score == m_squadOrderScores.end() ? 0 : score->second.maximum;
	info.squadOrderBar = score != m_squadOrderScores.end() && score->second.maxSent && score->second.maximum > -1;
	info.fieldUnlockCredits = fieldUnlocks(id);
	info.cloaked = player->alive && player->cloaked;
	info.rank = player->rank;
	info.empLevel = player->alive ? static_cast<int>(std::ceil(player->empLevel)) : 0;
	info.spawnedProne = player->alive && player->spawnedProne;
	info.pose = player->input.pose;
	info.eyeAboveBody = player->eyeAboveBody;
	if (player->alive && player->vehicle) {
		info.seatBodyYaw = player->seatBodyYaw;
		info.seatTwist = player->seatTwist;
	}
	if (player->alive && player->ladder >= 0 && static_cast<size_t>(player->ladder) < m_ladders.size()) {
		info.ladder = player->ladder + 1;
		info.ladderPosition = ladderFraction(m_ladders[static_cast<size_t>(player->ladder)], player->ladderY);
	}
	info.battery = player->battery;
	info.hitIndicator = player->hitIndicator;
	info.hitDirection = player->hitDirection;
	info.hitDirectionHits = player->hitDirectionHits;
	info.squadLeader = player->squadLeader;
	info.commander = commander(player->team) == player->id;
	info.aimPitch = std::clamp(player->input.aimPitch + player->aimKickPitch, -89.0f, 89.0f);
	if (player->alive && player->vehicle) {
		// Aboard: the vehicle's place and heading.
		for (const Body& body : m_bodies) {
			if (body.object == player->vehicle) {
				info.position = body.body.position;
				info.yaw = body.body.rotation.yawPitchRoll().x;
				info.velocity = body.body.velocity;
			}
		}
	} else if (player->alive) {
		info.position = player->body.position - physics::Vec3 {0, 1.0f, 0};
		info.yaw = lookYaw(*player);
		info.velocity = player->body.velocity;
	} else if (const world::Object* body = player->manDown ? m_objects.find(player->object) : nullptr) {
		info.position = {body->position().x, body->position().y, body->position().z}; // where it lies
	}
	for (const Player::Carried& item : player->carried) {
		info.carried.emplace_back(item.slot, item.name);
	}
	info.killWeapon = player->killWeapon;
	if (player->inHand >= 0 && static_cast<size_t>(player->inHand) < player->carried.size()) {
		info.inHandSlot = player->carried[static_cast<size_t>(player->inHand)].slot;
	}
	info.stamina = player->control.stamina().stamina();
	info.sprinting = player->control.stamina().sprinting();
	info.jumpHold = player->control.jumpHold();
	info.zoomLevel = player->alive ? player->zoomLevel : 0;
	info.lookScale = player->alive ? player->lookScale : 1.0f;
	if (player->alive && player->vehicle) {
		const FireArm* seatGun = gun(player->vehicle, player->seat);
		info.heat = seatGun ? seatGun->heat() : 0.0f;
	} else if (player->alive && player->weapon) {
		info.heat = player->weapon->heat();
		info.roundsInMag = player->weapon->roundsInMag();
		info.fireMode = player->weapon->fireMode();
		info.reloading = player->weapon->reloading();
	}
	info.detonatorDrawn = player->alive && player->detonatorDrawn;
	info.firing = player->alive && player->input.fire;
	info.altFiring = player->alive && player->input.altFire;
	info.flareFiring = player->alive && player->input.flareFire;
	info.firePresses = player->firePresses;
	info.reloadPresses = player->reloadPresses;
	info.kills = player->kills;
	info.deaths = player->deaths;
	info.teamKills = player->teamKills;
	return true;
}

// A gadget that sets down an object of its own: its projectile has mesh
// physics and armour, and neither explodes nor holds a beacon.
world::ObjectTemplate* GameWorld::deployableTemplate(const world::ObjectTemplate* weapon) const
{
	if (!weapon) {
		return nullptr;
	}
	const auto projectile = weapon->settings().find("projectileTemplate");
	world::ObjectTemplate* t = projectile != weapon->settings().end() ? m_templates.find(projectile->second) : nullptr;
	if (!t) {
		return nullptr;
	}
	const auto type = t->settings().find("physicsType");
	const bool mesh = type != t->settings().end() && type->second == "Mesh";
	const bool armoured = number(*t, "armor.maxHitPoints", 0) > 0;
	const bool explodes = number(*t, "detonation.explosionDamage", 0) > 0 || number(*t, "detonation.isEMPWeapon", 0) != 0
		|| number(*t, "detonation.triggerRadius", 0) > 0;
	return mesh && armoured && !explodes && integer(*t, "armor.holdsSlBeacon", 0) == 0 ? t : nullptr;
}

// Run by the SentryGun auto controller (eu_sentrygun).
static bool isSentryGun(const world::ObjectTemplate& t)
{
	const auto controller = t.settings().find("autoControllerTemplateName");
	return controller != t.settings().end() && sameName(controller->second, "SentryGun");
}

world::ObjectTemplate* GameWorld::beaconTemplate(const world::ObjectTemplate* weapon) const
{
	if (!weapon) {
		return nullptr;
	}
	const auto projectile = weapon->settings().find("projectileTemplate");
	world::ObjectTemplate* t = projectile != weapon->settings().end() ? m_templates.find(projectile->second) : nullptr;
	return t && integer(*t, "armor.holdsSlBeacon", 0) != 0 ? t : nullptr;
}

const ProjectileSettings* GameWorld::projectileFor(const std::string& projectileTemplate)
{
	auto& projectile = m_projectileSettings[projectileTemplate];
	if (!projectile) {
		if (const world::ObjectTemplate* p = m_templates.find(projectileTemplate)) {
			projectile = std::make_unique<ProjectileSettings>(ProjectileSettings::fromTemplate(*p));
			// The tracer template (+0x2ec once resolved): its geometry is what
			// a tracer draws (0x005b32b0 gives the tracer object it).
			projectile->tracerGeometry = tracerGeometryFor(m_templates, *projectile);
			// A Basic node's box (0x006c9060: the vehicle LOD's bounds).
			// collisionMesh or setCollisionMesh (the motion mine's) name the
			// same field.
			auto meshName = p->settings().find("setCollisionMesh");
			if (meshName == p->settings().end()) {
				meshName = p->settings().find("collisionMesh");
			}
			const physics::CollisionMeshFile* mesh = projectile->basicNode && m_files && m_collisionTemplates
					&& meshName != p->settings().end()
				? m_collisionTemplates->mesh(meshName->second, *m_files)
				: nullptr;
			if (mesh && !mesh->geometries.empty()) {
				physics::Vec3 low {1e30f, 1e30f, 1e30f}, high {-1e30f, -1e30f, -1e30f};
				for (const auto& part : physics::collisionParts(*mesh, 0)) {
					if (const physics::CollisionLod* lod = physics::collisionLodFor(*mesh, part, 1)) {
						low = {std::min(low.x, lod->boundsMin[0]), std::min(low.y, lod->boundsMin[1]), std::min(low.z, lod->boundsMin[2])};
						high = {std::max(high.x, lod->boundsMax[0]), std::max(high.y, lod->boundsMax[1]),
							std::max(high.z, lod->boundsMax[2])};
					}
				}
				if (high.x >= low.x) {
					projectile->boxSize = high - low;
					projectile->boxLow = low;
				}
			}
			// A ForceObject child holding the round over the ground (the
			// IFV's mine's eu_ifv_laserguided_mine_FO; hoverProjectile).
			for (const world::ChildTemplate& child : p->children()) {
				const world::ObjectTemplate* c = m_templates.find(child.name);
				if (c && sameName(c->typeName(), "ForceObject")) {
					projectile->hover = projectileHover(*c);
					break;
				}
			}
		}
	}
	return projectile.get();
}

int GameWorld::playerFireMode() const
{
	if (!m_player || !m_player->alive) {
		return -1;
	}
	if (m_player->vehicle) {
		const FireArm* seatGun = gun(m_player->vehicle, m_player->seat);
		return seatGun ? seatGun->fireMode() : -1;
	}
	return m_player->weapon ? m_player->weapon->fireMode() : -1;
}

void GameWorld::setAiDeviation(int id, float deviation)
{
	Player* player = findPlayer(id);
	if (!player) {
		return;
	}
	player->aiDeviation = deviation;
	if (player->vehicle && player->seat >= 0) {
		if (Body* body = findBody(player->vehicle); body && static_cast<size_t>(player->seat) < body->guns.size()) {
			body->guns[static_cast<size_t>(player->seat)].aiDeviation = deviation;
		}
	}
}

// Switching weapons: the one in hand goes back to the kit (keeping its
// rounds), the slot's comes out, and the held object, the muzzle effect
// and the weapon's animation system change with it.
// A weapon's recoil (SoldierBasedRecoilComp, template 0x005dd730's defaults).
static void loadRecoil(const world::ObjectTemplate& weapon, anim::RecoilSettings& recoil, std::vector<float>& graph,
	RandomDistribution& up, RandomDistribution& side)
{
	const world::ObjectTemplate* t = &weapon;
	recoil = {};
	graph.clear();
	if (std::find(t->components().begin(), t->components().end(), "SoldierBasedRecoilComp") != t->components().end()) {
		recoil.hasRecoilForce = number(*t, "recoil.hasRecoilForce", 0) != 0;
		recoil.goBackOnRecoil = number(*t, "recoil.goBackOnRecoil", 1) != 0;
		recoil.zoomModifier = number(*t, "recoil.zoomModifier", 1);
		recoil.graphFrameCount = static_cast<int>(number(*t, "recoil.recoilGraphFrameCount", 8));
		recoil.graphExponent = number(*t, "recoil.recoilGraphExponent", 2);
		recoil.graphTotalMovement = number(*t, "recoil.recoilGraphTotalMovement", 2);
		graph = recoil.graph();
		const auto u = t->settings().find("recoil.recoilForceUp");
		const auto s = t->settings().find("recoil.recoilForceLeftRight");
		up = u != t->settings().end() ? RandomDistribution::parse(u->second) : RandomDistribution::parse("1");
		side = s != t->settings().end() ? RandomDistribution::parse(s->second) : RandomDistribution::parse("0");
	}
}

// The held weapon's muzzle flash (its e_muzz child) and recoil.
void GameWorld::weaponTraits(Player& player, const world::ObjectTemplate& weapon)
{
	const world::ObjectTemplate* t = &weapon;
	loadRecoil(weapon, player.recoil, player.recoilGraph, player.recoilUp, player.recoilLeftRight);
	player.lastShotTick = -1000;
	player.muzzles = fireBundles(m_templates, *t);
	player.muzzleOffset = player.muzzles.empty() ? physics::Vec3 {} : player.muzzles.front().position;
}

void GameWorld::equip(Player& player, int slot)
{
	int index = -1;
	for (size_t i = 0; i < player.carried.size(); ++i) {
		if (player.carried[i].slot == slot) {
			index = static_cast<int>(i);
			break;
		}
	}
	if (index < 0 || index == player.inHand) {
		return;
	}
	// toggleWhenNoAmmo (0x005f39c0 via the firearm's 0x005c1150): an empty
	// weapon that can't be reloaded can't be selected. Except C4: with the
	// ammo empty, 0x005c1150 asks ExplosivesFireComp's slot 0xb0
	// (0x005e6310: not in charge mode, +0x164 != 1), and the last charge's
	// fire (0x005e6d4f: no mags, one round) queues the detonator mode
	// (0x005e6700, +0x168 = 2), left only when rounds plus mags pass 1
	// (0x005e661f). So the emptied C4 comes back as its detonator.
	if (const auto& kept = player.carried[static_cast<size_t>(index)].weapon) {
		kept->setBattery(std::max(0.0f, player.battery));
		if (!kept->selectable() && !kept->settings().explosives) {
			return;
		}
	}
	// The squad's size (slot 0x188, minimumSquadSizeForSelection): refused,
	// and the key noted for the HUD's message 0x52 (0x004d2ea9).
	if (const world::ObjectTemplate* wanted = m_templates.find(player.carried[static_cast<size_t>(index)].name);
		wanted && squadTooSmall(player.id, *wanted)) {
		player.squadSizeRefused = slot;
		return;
	}
	// The player's may-use test (0x004d2a50 at 0x004d2d70: player slot
	// 0x384, mayUseWeapon): a squad leader's item for one who leads no
	// squad is refused, with no message.
	if (!mayUseWeapon(player, player.carried[static_cast<size_t>(index)].name, true, false)) {
		player.squadLeaderRefused = slot;
		return;
	}
	if (player.inHand >= 0) {
		player.previousSlot = player.carried[static_cast<size_t>(player.inHand)].slot;
		player.carried[static_cast<size_t>(player.inHand)].weapon = std::move(player.weapon);
	}
	player.inHand = index;
	Player::Carried& next = player.carried[static_cast<size_t>(index)];
	world::ObjectTemplate* t = m_templates.find(next.name);
	if (!t) {
		return;
	}
	const FireArmSettings settings = withExtraAmmo(player, *t);
	player.weapon = next.weapon ? std::move(next.weapon) : std::make_unique<FireArm>(settings);
	player.weapon->setBattery(std::max(0.0f, player.battery)); // a hub's instant reload asks it (0x005d79a0)
	player.weapon->enable(true); // the draw (0x005c47d0): delayToUse, instantReloadOnEnable
	player.detonatorDrawn = settings.explosives && !player.weapon->selectable();
	player.projectile = projectileFor(settings.projectileTemplate);
	player.weaponTemplate = next.name;
	weaponSound(WeaponSoundEvent::Deploy, player, player.object, next.name, player.body.position);
	weaponTraits(player, *t);
	const world::Object* soldier = m_objects.find(player.object);
	if (player.weaponObject) {
		m_effects.releaseAnchor(player.weaponObject);
		m_objects.remove(player.weaponObject);
		player.weaponObject = 0;
	}
	if (world::Object* held = soldier ? m_objects.create(t, soldier->position(), soldier->rotation()) : nullptr) {
		player.weaponObject = held->id();
		if (const auto det = t->settings().find("fire.detonatorObject");
			det != t->settings().end() && !player.detonatorDrawn) {
			held->disableChild(det->second);
		}
	}
	player.weaponAnimation.reset();
	if (m_loadAnimationSystem) {
		const auto it = t->settings().find("animationSystem3P");
		if (const anim::AnimationSystemTemplate* system = it != t->settings().end() ? m_loadAnimationSystem(it->second) : nullptr) {
			player.weaponAnimation = std::make_unique<anim::AnimationState>(*m_animationSystems, *system);
		}
	}
}

std::vector<int> GameWorld::squadMembers(int team, int squad) const
{
	std::vector<int> members;
	for (const auto& player : m_players) {
		if (squad != 0 && player->team == team && player->squad == squad) {
			members.push_back(player->id);
		}
	}
	return members;
}

int GameWorld::openSquad(int team) const
{
	for (int squad = 1; squad <= 9; ++squad) {
		const size_t size = squadMembers(team, squad).size();
		if (size > 0 && size < kSquadSize) {
			return squad;
		}
	}
	for (int squad = 1; squad <= 9; ++squad) {
		if (squadMembers(team, squad).empty()) {
			return squad;
		}
	}
	return 0;
}

int GameWorld::joinAiSquad(int id)
{
	const Player* player = findPlayer(id);
	if (!player) {
		return 0;
	}
	int chosen = 1;
	size_t fewest = kSquadSize;
	for (int squad = 1; squad <= 9; ++squad) {
		const size_t size = squadMembers(player->team, squad).size();
		if (size > 0 && size <= fewest) {
			fewest = size;
			chosen = squad;
		}
	}
	// A squad of three or more with an empty squad after it passes its last
	// member on (0x100890fb..0x1008915c), and the new bot follows him: esi,
	// the squad it joins, becomes the next squad at 0x1008914c and is still
	// that squad at the append (0x100891e3) and the join (0x100891ff).
	const std::vector<int> members = squadMembers(player->team, chosen);
	if (chosen < 9 && members.size() >= 3 && squadMembers(player->team, chosen + 1).empty()) {
		const auto last = std::max_element(members.begin(), members.end(),
			[this](int a, int b) { return findPlayer(a)->squadJoinedAt < findPlayer(b)->squadJoinedAt; });
		requestJoinSquad(*last, chosen + 1);
		++chosen;
	}
	return requestJoinSquad(id, chosen) == SquadJoin::Joined ? chosen : 0;
}

bool GameWorld::joinSquad(int id, int squad, bool kicked)
{
	Player* player = findPlayer(id);
	if (!player || squad < 0 || squad > 9 || squad == player->squad) {
		return false;
	}
	if (squad != 0 && squadMembers(player->team, squad).size() >= kSquadSize) {
		return false;
	}
	if (squad != 0 && commander(player->team) == id) {
		return false; // the commander leads no squad and is in none
	}
	const int old = player->squad;
	const bool wasLeader = player->squadLeader;
	player->squad = squad;
	player->squadJoinedAt = ++m_squadJoins;
	player->squadLeader = squad != 0 && squadMembers(player->team, squad).size() == 1;
	// 0x004c7bb0 sends 2/0x15 (2/0x14 for a kick, the leader's removal) with
	// the leaver to every member of the squad's set before erasing him: the
	// squad's players and the leaver.
	if (old != 0) {
		const auto tell = [this](int to, int message, int value) {
			if (const Player* p = findPlayer(to); p && !p->ai) {
				m_squadMessages[to].push_back({message, value});
			}
		};
		tell(id, kicked ? 0x14 : 0x15, id);
		for (int member : squadMembers(player->team, old)) {
			tell(member, kicked ? 0x14 : 0x15, id);
		}
	}
	// A leader leaving hands the squad on at once, no question, to a bot or
	// a player: the lowest id left (the squad's member set's first,
	// 0x004c7bb0 -> slot 0x3c); its beacon goes.
	if (old != 0 && wasLeader) {
		const std::vector<int> rest = squadMembers(player->team, old);
		if (!rest.empty()) {
			setSquadLeader(player->team, old, *std::min_element(rest.begin(), rest.end()));
		}
		if (const auto beacon = m_beacons.find({player->team, old}); beacon != m_beacons.end()) {
			m_objects.remove(beacon->second);
			m_beacons.erase(beacon);
		}
	}
	// The squad left empty goes (0x004c6c80: slot 0x3c when the count is
	// 0), its lock with it.
	if (old != 0 && squadMembers(player->team, old).empty()) {
		m_privateSquads.erase({player->team, old});
		m_squadOrderScores.erase({player->team, old});
	}
	// The join (0x004c6c80) sends 2/0x16 with the joiner to every member of
	// the set once he is in it, himself too: the squad's players.
	if (squad != 0) {
		for (int member : squadMembers(player->team, squad)) {
			if (const Player* p = findPlayer(member); p && !p->ai) {
				m_squadMessages[member].push_back({0x16, id});
			}
		}
	}
	// The join's last step (0x004c6c80, only where AIDLL's +6 is false: sp1,
	// gpm_sp, gpm_coop): a player that is no bot joining a squad of two or
	// more that a bot leads hears 2/0x24, the HUD's question kind 4.
	if (squad != 0 && !player->ai && aiAnswersOrderRequests()) {
		const std::vector<int> members = squadMembers(player->team, squad);
		const bool botLeads = std::any_of(members.begin(), members.end(), [this](int m) {
			const Player* p = findPlayer(m);
			return p->squadLeader && p->ai;
		});
		if (members.size() > 1 && botLeads) {
			m_squadMessages[id].push_back({0x24, id});
		}
	}
	raise("PlayerChangedSquad", {ScriptValue::player(id), ScriptValue::integer(old), ScriptValue::integer(squad)});
	return true;
}

int GameWorld::squadLeader(int team, int squad) const
{
	for (int member : squadMembers(team, squad)) {
		if (findPlayer(member)->squadLeader) {
			return member;
		}
	}
	return -1; // slot 0x40's 0xffffffff
}

bool GameWorld::setSquadLeader(int team, int squad, int id)
{
	const Player* player = findPlayer(id);
	if (!player || squad == 0 || player->team != team || player->squad != squad) {
		return false;
	}
	const std::vector<int> members = squadMembers(team, squad);
	for (int member : members) {
		findPlayer(member)->squadLeader = member == id; // slot 0x3c (0x004c7510 -> 0x004c2fd0)
	}
	// 0x004c7510 sends 2/0x18 (the new leader) to the squad's member set:
	// a new squad's first member joins after it (its set is empty then).
	// 0x004c2fd0's other work, the leaders' SquadLeaderSpawnPoint children
	// (slots 0x20 / 0x24) and the SetBeacon broadcasts (slot 0x30), is
	// spawnAtSquad's reading of the leader flag.
	for (int member : members) {
		if (!findPlayer(member)->ai) {
			m_squadMessages[member].push_back({0x18, id});
		}
	}
	return true;
}

GameWorld::SquadJoin GameWorld::requestJoinSquad(int id, int squad)
{
	const Player* player = findPlayer(id);
	if (!player || squad <= 0 || squad > 9 || squad == player->squad) {
		return SquadJoin::Refused;
	}
	// A message to a player's connection (0xff, the server's own: its
	// event manager); a bot has none.
	const auto post = [this](int to, int message, int value) {
		const Player* p = findPlayer(to);
		if (p && !p->ai) {
			m_squadMessages[to].push_back({message, value});
		}
	};
	const std::vector<int> members = squadMembers(player->team, squad);
	if (members.size() >= kSquadSize) {
		post(id, 0xb, squad); // 0x004c7290: six or more
		return SquadJoin::Full;
	}
	// A private squad (the squad's slot 4) with members takes the player
	// only with its bit (slot 0xc, the squad's id) in his mask.
	if (squadPrivate(player->team, squad) && !members.empty() && (squadInvites(id) & (1u << squad)) == 0) {
		for (int member : members) {
			const Player* p = findPlayer(member);
			if (p && p->squadLeader) {
				post(member, 0x11, id); // the leader (squad +0x24): who asks
			}
		}
		post(id, 0xc, squad);
		return SquadJoin::Private;
	}
	if (!joinSquad(id, squad)) {
		return SquadJoin::Refused;
	}
	setSquadInvite(id, squad, false); // 0x004c6c80's clear of the squad's bit
	return SquadJoin::Joined;
}

void GameWorld::setSquadPrivate(int team, int squad, bool isPrivate)
{
	if (squad <= 0 || squad > 9) {
		return;
	}
	if (isPrivate) {
		m_privateSquads.insert({team, squad});
	} else {
		m_privateSquads.erase({team, squad});
	}
}

void GameWorld::setSquadInvite(int player, int squad, bool invited)
{
	if (squad <= 0 || squad > 31) {
		return;
	}
	uint32_t& mask = m_squadInvites[player];
	mask = invited ? mask | (1u << squad) : mask & ~(1u << squad);
}

uint32_t GameWorld::squadInvites(int player) const
{
	const auto it = m_squadInvites.find(player);
	return it != m_squadInvites.end() ? it->second : 0;
}

std::vector<GameWorld::SquadMessage> GameWorld::takeSquadMessages(int player)
{
	std::vector<SquadMessage> taken;
	if (const auto it = m_squadMessages.find(player); it != m_squadMessages.end()) {
		taken = std::move(it->second);
		m_squadMessages.erase(it);
	}
	return taken;
}

uint32_t GameWorld::squadBeacon(int team, int squad) const
{
	const auto it = m_beacons.find({team, squad});
	return it != m_beacons.end() && m_objects.find(it->second) ? it->second : 0;
}

bool GameWorld::squadLeaderSpawnActive(int playerId) const
{
	const Player* player = findPlayer(playerId);
	if (!player || player->squad == 0) {
		return false;
	}
	for (const int member : squadMembers(player->team, player->squad)) {
		const Player* leader = findPlayer(member);
		const Body* enterBody = nullptr;
		int seat = -1;
		if (leader && squadLeaderSpawnAvailable(*player, *leader, enterBody, seat)) {
			return true;
		}
	}
	return false;
}

bool GameWorld::squadLeaderSpawnAvailable(const Player& player, const Player& leader, const Body*& enterBody,
	int& enterSeat) const
{
	enterBody = nullptr;
	enterSeat = -1;
	if (player.squad == 0 || player.squad != leader.squad || player.team != leader.team || &player == &leader
		|| !leader.squadLeader || !leader.alive || !m_objects.find(leader.object)) {
		return false;
	}
	if (!leader.vehicle) {
		// The on-foot scatter is attempted when selected; availability here
		// follows the living-leader gate without consuming scatter RNG.
		return true;
	}
	const world::Object* soldier = m_objects.find(leader.object);
	const physics::Vec3 at {soldier->position().x, soldier->position().y, soldier->position().z};
	enterBody = spawnSeat(player.team, at, player.ai ? 15.0f : 5.0f, leader.vehicle, enterSeat);
	return enterBody != nullptr;
}

// Spawning with the squad: at the beacon, or a metre behind a living
// leader on foot. In the engine the leader's soldier carries a
// SquadLeaderSpawnPoint child (0x004c7f10 creates it, Common.con: a
// SpawnPoint with setScatterSpawnPositions 1 and no offset), and members
// spawn through it, scattered round the leader (0x005b2200,
// scatterOnLeader below). When none of its tries fits, 0x005b2200
// returns 0 and its caller (0x004bef90) refuses the spawn.
//
// A thrown beacon takes that spawn point over: the throw (0x005e5fd0, the
// ThrownSpawnPointComp's) makes it the beacon's child (slot 0xf0) and
// hands it the thrower's spawn.spawnInPod and spawn.spawnVehicle (slots
// 0x54 / 0x5c; the leader's own spawn gives it back with spawnInPod 0,
// 0x004c8530 / 0x00513240). With spawnInPod its tries are 150 m over the
// beacon (scatterFrom's pod), and the server's spawn (0x004bef90: slot
// 0x58, then the template named by slot 0x60) makes the vehicle
// (eu_pod_drop) at the soldier's spot and seats the soldier in it
// (game server slot 0xa8): the member drops onto the beacon in a pod.
// Without spawnInPod (no shipped beacon) the tries scatter round the
// beacon as round a leader.
bool GameWorld::spawnAtSquad(Player& player, world::Object*& at, physics::Vec3& position, float& yaw, std::string& pod,
	uint32_t& enterVehicle, int& enterSeat)
{
	pod.clear();
	enterVehicle = 0;
	enterSeat = -1;
	if (player.squad == 0 || (player.spawnChoice != kSpawnOnLeader && player.spawnChoice != kSpawnOnBeacon)) {
		return false;
	}
	if (player.spawnChoice == kSpawnOnBeacon) {
		world::Object* beacon = m_objects.find(squadBeacon(player.team, player.squad));
		if (!beacon) {
			return false;
		}
		const auto drop = m_beaconPods.find({player.team, player.squad});
		const std::string vehicle = drop != m_beaconPods.end() ? drop->second : std::string();
		const bool inPod = !vehicle.empty() && m_templates.find(vehicle);
		// The beacon is no soldier: its spot is its own position (no
		// 0.875 off), the tries turn from its heading and face it.
		const physics::Vec3 base {beacon->position().x, beacon->position().y, beacon->position().z};
		bool prone = false;
		if (scatterFrom(base, beacon->rotation().x, base, beacon->id(), position, yaw, &prone, player.ai, inPod)) {
			player.spawnedProne = prone;
			at = beacon;
			if (inPod) {
				pod = vehicle;
			}
		} else {
			at = nullptr; // refused as for the leader (0x004bef90 at 0x4bf36c)
		}
		return true;
	}
	for (const int member : squadMembers(player.team, player.squad)) {
		const Player* leader = findPlayer(member);
		if (leader && leader->squadLeader && leader->alive && leader != &player) {
			const Body* enterBody = nullptr;
			int selectedSeat = -1;
			const bool available = squadLeaderSpawnAvailable(player, *leader, enterBody, selectedSeat);
			at = m_objects.find(leader->object);
			if (!at) {
				return false;
			}
			if (leader->vehicle) {
				// Retail's SquadLeaderSpawnPoint is carried by the soldier and
				// becomes enter-on-spawn while the leader's control object is a
				// vehicle (0x004c7f10, 0x005b19a0). Its seat search is centred
				// on that soldier and uses the human 5 m / bot 15 m radius.
				if (!available || !enterBody) {
					at = nullptr; // no free seat: refuse, with no ground fallback
					return true;
				}
				const physics::Vec3 base {at->position().x, at->position().y, at->position().z};
				enterVehicle = enterBody->object;
				position = base;
				yaw = leader->body.yawDegrees;
				enterSeat = selectedSeat;
				return true;
			}
			bool prone = false;
			if (scatterOnLeader(*leader, position, yaw, &prone, player.ai)) {
				player.spawnedProne = prone;
			} else {
				// No try fits: the spawn is refused (ServerGameLogic's
				// 0x004bef90 at 0x4bf36c: 0x005b2200 returning 0, or a spot
				// at -4000, goes to player slot 0x188(0) and returns 0; the
				// player stays dead and asks again).
				at = nullptr;
			}
			return true;
		}
	}
	return false;
}

// The leader's SquadLeaderSpawnPoint (made by 0x004c7f10, a child of its
// soldier, setScatterSpawnPositions 1: template +0x90) scatters its
// spawns (0x005b2200): from the soldier's origin less 0.875, a heading of
// the leader's +-70 degrees (140 x U - 70) and a distance of
// spawnpoint-scatter-mindist + (maxdist - mindist) x U (3 to 9 m, once a
// call), five tries turning on by 0, 72, 144, 216 and 288 degrees more
// each (cumulative: the last two repeat the first ones), each behind the
// leader. A try (0x005b1e70) at the full and then half the distance: the
// terrain's height and a ray 4 m down from the point at the leader's
// height through the objects; standing on the higher of them plus
// spawnpoint-terrain-offset (1.01) when that is no more than the ray's
// reach below, and with the way from the leader to that spot clear
// (0x006f2d20). Then the stance (the leader's soldier interface 0xc4d7
// slot 0x14, 0x00585d00 -> its response's slot 0x98, 0x006c3340): the
// soldier's spheres fitting there standing, else prone (the spawn point's
// +0x18a: the member starts prone), else the try fails. The member faces
// the leader (0x005b1d30). With its AI flag (the server's spawn
// 0x004bef90 passes the player's slot 0x68, a bot) a try that fits must
// also pass IAIPathfindingCourier slot 0xc (DAT_00b4bb94: on the
// navigation mesh; setAiSpawnTest, scatterFrom), else the next try is
// taken.
bool GameWorld::scatterOnLeader(const Player& leader, physics::Vec3& feet, float& yaw, bool* prone, bool ai)
{
	return scatterFrom(leader.body.position - physics::Vec3 {0, 0.875f, 0}, leader.body.yawDegrees,
		leader.body.position, leader.object, feet, yaw, prone, ai);
}

// The same scatter from any spawn point with setScatterSpawnPositions
// (0x005b2200: `base` is the point's position, less 0.875 when its root
// is a soldier; `heading` its yaw), facing `faceTo`.
//
// With the point's spawnInPod (+0x2b, a beacon's) the spot is raised by
// 150 m (the static 0x008e2e20's 150, *0x00a6b0d8) and the probe reaches
// down by that raised height (to y 0); a try (0x005b1e70's pod flag)
// whose ray meets an object passes when that object is 150 m or more
// below, the spot staying up there (no sight or stance test); one meeting
// nothing passes over terrain at or above y 0 at the raised height plus
// spawnpoint-terrain-offset, with the way from the raised point clear. The
// spawn faces the point from there as 0x005b1d30 does in 3D: asin of the
// unit way's x, from 180 when its z is negative (so a drop 150 m over the
// point faces nearly along z).
bool GameWorld::scatterFrom(const physics::Vec3& base, float heading, const physics::Vec3& faceTo, uint32_t ignore,
	physics::Vec3& feet, float& yaw, bool* prone, bool ai, bool pod)
{
	constexpr float kMinDistance = 3, kMaxDistance = 9; // spawnpoint-scatter-mindist/-maxdist
	constexpr float kTerrainOffset = 1.01f;             // spawnpoint-terrain-offset
	constexpr float kPodHeight = 150;                   // 0x008e2e20 (0x43160000)
	const physics::Vec3 from = pod ? base + physics::Vec3 {0, kPodHeight, 0} : base;
	const float probe = pod ? from.y : 4.0f;
	float angle = heading + 140 * m_random.unit() - 70;
	const float distance = kMinDistance + (kMaxDistance - kMinDistance) * m_random.unit();
	for (int i = 0; i < 5; ++i) {
		angle += static_cast<float>(i) * 72;
		const float a = angle * 3.14159265f / 180.0f;
		const physics::Vec3 way = physics::Vec3 {-std::sin(a), 0, -std::cos(a)} * distance;
		for (int k = 1; k <= 2; ++k) {
			const physics::Vec3 p = from + way * (1.0f / static_cast<float>(k));
			const float ground = m_ground.height ? m_ground.height(p.x, p.z) : 0.0f;
			physics::CollisionWorld::Hit hit;
			float y = 0;
			const bool met = m_collision.triangles() > 0 && m_collision.raycast(p, p - physics::Vec3 {0, probe, 0}, hit);
			if (pod) {
				if (met) {
					if (p.y - hit.point.y < kPodHeight) {
						continue;
					}
					y = p.y;
				} else if (ground >= p.y - probe) {
					y = p.y + kTerrainOffset;
				} else {
					continue;
				}
			} else if (met) {
				y = std::max(ground, hit.point.y) + kTerrainOffset;
			} else if (ground >= p.y - probe) {
				y = ground + kTerrainOffset;
			} else {
				continue;
			}
			const physics::Vec3 spot {p.x, y - 0.875f, p.z};
			if (pod) {
				if (met || lineOfSight(from, spot, ignore)) {
					if (ai && m_aiSpawnTest && !m_aiSpawnTest({p.x, y - 1.0f, p.z})) {
						continue; // the raised spot, as 0x005b2200 hands it
					}
					if (prone) {
						*prone = false;
					}
					feet = {p.x, y - 1.0f, p.z};
					physics::Vec3 to = faceTo - physics::Vec3 {p.x, y, p.z};
					const float length = std::sqrt(physics::lengthSquared(to));
					if (length < 1) {
						yaw = heading;
					} else {
						to = to * (1.0f / length);
						const float s = std::asin(std::clamp(to.x, -1.0f, 1.0f)) * 57.29747f;
						yaw = to.z < 0 ? 180 - s : s;
					}
					return true;
				}
				continue;
			}
			if (!lineOfSight(base, spot, ignore)) {
				continue;
			}
			bool lying = false;
			if (!soldierFits({p.x, y, p.z}, SoldierPose::Stand, ignore)) {
				if (!soldierFits({p.x, y, p.z}, SoldierPose::Prone, ignore)) {
					continue;
				}
				lying = true;
			}
			// A bot's try: on the navigation mesh too (0x005b2200 at the
			// try's point, IAIPathfindingCourier slot 0xc).
			if (ai && m_aiSpawnTest && !m_aiSpawnTest({p.x, y - 1.0f, p.z})) {
				continue;
			}
			if (prone) {
				*prone = lying;
			}
			feet = {p.x, y - 1.0f, p.z}; // the origin a metre over the feet
			const physics::Vec3 toLeader = faceTo - physics::Vec3 {p.x, y, p.z};
			yaw = physics::lengthSquared(toLeader) < 1 ? heading : std::atan2(toLeader.x, toLeader.z) * 57.29578f;
			return true;
		}
	}
	return false;
}

// Whether a soldier fits at `origin` in a stance (physics::soldierFits,
// 0x006c3340): against the soldier collision LOD of the objects nearby,
// the static objects and the vehicles (`ignore`, the soldier's own, aside;
// and the response types 0xc42e/0xc42f, which the rewrite doesn't have).
bool GameWorld::soldierFits(const physics::Vec3& origin, SoldierPose pose, uint32_t ignore, uint32_t ignoreStatic) const
{
	const int stance = static_cast<int>(pose);
	if (!physics::soldierFits(m_collision, origin, stance, {}, {}, ignoreStatic)) {
		return false;
	}
	for (const Body& body : m_bodies) {
		if (body.soldierMesh && body.object != ignore
			&& !physics::soldierFits(*body.soldierMesh, origin, stance, body.body.rotation, body.body.position)) {
			return false;
		}
	}
	return true;
}

// fire.useDistanceCounter (SingleFireComp +0xa8; the rifles' rocket
// launchers EU_AR_Rocket, as_ar_rocket and the unlocks', distanceStep 2,
// minimumDistance 20): the input handler 0x005d5440. With a zoom component
// (all shipped) zooming in turns the range mode on (+0x178) with the
// distance (+0x17c) the view ray's (0x005d4f70: 999 m at most) rounded,
// zooming out turns it off (distance 0); while on, PIPrevItem / PINextItem
// take distanceStep off / add it (stepBurstDistance), never below
// minimumDistance (no upper bound). (Without a zoom component PIAltFire
// toggles the mode; no shipped weapon is one.)
void GameWorld::stepBurstRange(Player& player, const world::ObjectTemplate* inHand)
{
	if (!inHand || integer(*inHand, "fire.useDistanceCounter", 0) == 0) {
		player.burstDistance = 0;
		player.burstZoomWas = player.zoomed;
		return;
	}
	if (player.zoomed && !player.burstZoomWas) {
		const float yaw = lookYaw(player) * 3.14159265f / 180, pitch = soldierLookPitch(player.input.aimPitch) * 3.14159265f / 180;
		const physics::Vec3 eye = player.body.position + physics::Vec3 {0, 1.6f, 0};
		const physics::Vec3 dir {std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
		float lo = 0, hi = 999;
		if (!lineOfSight(eye, eye + dir * hi, player.object)) {
			for (int i = 0; i < 12; ++i) {
				const float mid = (lo + hi) / 2;
				(lineOfSight(eye, eye + dir * mid, player.object) ? lo : hi) = mid;
			}
		}
		player.burstDistance = std::max(static_cast<int>(std::lround(hi)), integer(*inHand, "fire.minimumDistance", 0));
	} else if (!player.zoomed) {
		player.burstDistance = 0;
	}
	player.burstZoomWas = player.zoomed;
}

void GameWorld::stepBurstDistance(int id, int steps)
{
	Player* player = findPlayer(id);
	const world::ObjectTemplate* inHand = player ? m_templates.find(player->weaponTemplate) : nullptr;
	if (!inHand || player->burstDistance <= 0) {
		return;
	}
	player->burstDistance = std::max(player->burstDistance + steps * integer(*inHand, "fire.distanceStep", 0),
		integer(*inHand, "fire.minimumDistance", 0));
}

int GameWorld::burstDistance(int id) const
{
	const Player* player = findPlayer(id);
	return player ? player->burstDistance : 0;
}

void GameWorld::setZoomed(int id, bool zoomed, float lookScale, int level)
{
	if (Player* player = findPlayer(id)) {
		player->zoomed = zoomed;
		player->lookScale = lookScale;
		player->zoomLevel = level >= 0 ? level : zoomed ? 1 : 0;
	}
}

void GameWorld::setFirstPersonWalkCycle(int id, float length, float time)
{
	if (Player* player = findPlayer(id)) {
		player->firstPersonCycleSet = true;
		player->firstPersonCycle[0] = length;
		player->firstPersonCycle[1] = time;
	}
}

void GameWorld::zoomSound(int id, const std::string& weapon)
{
	if (const Player* player = findPlayer(id)) {
		// The object the gun's fire sounds use: the vehicle for a seat's gun.
		weaponSound(WeaponSoundEvent::Zoom, *player, player->vehicle ? player->vehicle : player->object, weapon,
			player->body.position);
	}
}

float GameWorld::weaponDeviation(int id) const
{
	const Player* player = findPlayer(id);
	return player && player->alive && player->deviation.present ? player->deviation.deviation() : 0.0f;
}

void GameWorld::stepWeaponRecoil(Player& player, SoldierInput& turned)
{
	if (player.recoil.hasRecoilForce && !player.recoilGraph.empty()) {
		const int k = static_cast<int>(static_cast<int64_t>(m_ticks) - player.lastShotTick);
		turned.turn += anim::recoilAt(player.recoilGraph, k, player.recoilForceLeftRight);
		player.aimKickPitch -= anim::recoilAt(player.recoilGraph, k, player.recoilForceUp);
	}
}

// The weapon in hand's feel each tick on foot: its gun sway nudges the
// look (0x005e0da0: PIMouseLookX on the turn, PIMouseLookY on the aim's
// pitch, 5 degrees a unit, down positive) and its soldier deviation
// follows the inputs (0x005de980; the misc part while the jump or lie key
// is held, SoldierDeviation::miscFlag).
void GameWorld::stepWeaponFeel(Player& player, SoldierInput& turned, float seconds, bool seated)
{
	if (player.feelFor != player.weaponTemplate) {
		player.feelFor = player.weaponTemplate;
		const world::ObjectTemplate* t = m_templates.find(player.weaponTemplate);
		player.deviation = t ? SoldierDeviation::fromTemplate(*t) : SoldierDeviation {};
		player.sway = t ? GunSway::fromTemplate(*t) : GunSway {};
	}
	constexpr float kDegreesPerUnit = 5;
	const float pitchChange = turned.aimPitch - player.lastSwayPitch;
	player.lastSwayPitch = turned.aimPitch;
	float lookX = turned.turn / kDegreesPerUnit;
	float lookY = -pitchChange / kDegreesPerUnit;
	// A joined client's sway is in the look it sends (its tick 0x00590c00 sways the input,
	// 0x005945b0, before packing the move); the server's step 0x004ac660 sways only its own player.
	const bool joinedClient = !player.ai && &player != m_player;
	if (player.sway.present && !seated && !joinedClient) { // a seated look has no sway to take
		// The nudge goes on the raw look input, which the soldier then scales by the zoom's
		// look scale (0x0058ac51 calls 0x00586420); the port's turn is already scaled.
		const float scale = player.lookScale > 0 ? player.lookScale : 1.0f;
		float rawX = lookX / scale, rawY = lookY / scale;
		const float x = rawX, y = rawY;
		player.sway.update(seconds, player.zoomed, turned.sprint, player.scopeStabilizer, rawX, rawY,
			[this] { return std::max(m_random.unit(), 1e-7f); });
		lookX += (rawX - x) * scale;
		lookY += (rawY - y) * scale;
		turned.turn += (rawX - x) * scale * kDegreesPerUnit;
		player.aimKickPitch -= (rawY - y) * scale * kDegreesPerUnit;
	}
	if (player.deviation.present) {
		const int stance = SoldierDeviation::stanceIndex(
			turned.pose == SoldierPose::Crouch ? 1 : turned.pose == SoldierPose::Prone ? 2 : 0, player.body.onGround(), seated);
		const bool misc = SoldierDeviation::miscFlag(turned.jump || turned.jumpKey, turned.lieKey, player.control.getUpTime(),
			player.body.swimming(), seated);
		player.deviation.update(turned.throttle, turned.strafe, lookX, lookY, misc, turned.fire, stance, player.zoomed);
	}
}

GameWorld::WeaponLockInfo GameWorld::weaponLock(int id) const
{
	const Player* player = findPlayer(id);
	if (!player || !player->alive) {
		return {};
	}
	return {player->lock.target, player->lock.state, player->lock.maxDistance, player->lock.targetType};
}

// The target objects a template's tree carries (its own targetType or a
// child's: HeatObject TTHeat on aircraft, LaserTarget_vehicle TTLaser,
// MagneticObject TTMagnet, Beacon TTBeacon...). Each is registered with
// the game logic on its own (0x004cf290 looks up the registered target
// objects of one type), so a vehicle with several, as us_ag's
// MagneticObject ahead of its HeatObject, is a target of each type.
const world::ObjectTemplate* GameWorld::targetObjectOf(const world::ObjectTemplate& t, int type) const
{
	return targetAttachment(t, type).object;
}

const GameWorld::TargetAttachment& GameWorld::targetAttachment(const world::ObjectTemplate& t, int type) const
{
	const auto key = std::make_pair(&t, type);
	const auto known = m_targetObjects.find(key);
	if (known != m_targetObjects.end()) {
		return known->second;
	}
	return m_targetObjects.emplace(key, findTargetAttachment(t, type, 0)).first->second;
}

GameWorld::TargetAttachment GameWorld::findTargetAttachment(const world::ObjectTemplate& t, int type, int depth) const
{
	if (depth > 6) {
		return {};
	}
	static const char* const kTypes[] = {"TTNone", "TTLaser", "TTHeat", "TTMagnet", "TTUnique", "TTBeacon", "TTDecoy", "TTPod"};
	const auto own = t.settings().find("targetType");
	if (own != t.settings().end() && (type < 0 || (type < 8 && sameName(own->second, kTypes[type])))) {
		return {&t, {}};
	}
	for (const auto& child : t.children()) {
		if (const auto* part = m_templates.find(child.name)) {
			TargetAttachment attachment = findTargetAttachment(*part, type, depth + 1);
			if (attachment.object) {
				const auto& r = child.rotation;
				const auto& p = child.position;
				attachment.offset = physics::Mat3::fromYawPitchRoll({r.x, r.y, r.z}).transform(attachment.offset)
					+ physics::Vec3 {p.x, p.y, p.z};
				return attachment;
			}
		}
	}
	return {};
}

physics::Vec3 GameWorld::targetPosition(const world::Object& root, int type) const
{
	const auto& r = root.rotation();
	const auto& p = root.position();
	return physics::Vec3 {p.x, p.y, p.z}
		+ physics::Mat3::fromYawPitchRoll({r.x, r.y, r.z}).transform(targetAttachment(*root.objectTemplate(), type).offset);
}

// A TargetObject's switch (0x0058eba0, the target's update; template
// TargetObject 0x94be, constructor 0x0058e720): with disableWhenWreck
// (+0x2a4, setter 0x00500883) it is off while the vehicle above it is a
// wreck (its armour's state 1); with disableWhenEmptyVehicle (+0x2a5,
// 0x00500652) it goes off once the vehicle has stood empty for
// disableWhenEmptyVehicleDelay seconds (+0x2ac, 0x00500766; default 0)
// and comes back when someone gets in (0x0058e9a0). The shipped
// HeatObject and LaserTarget_vehicle: both, 5 s; MagneticObject: empty
// only, 3 s; HeatObject_aa / _flare: wrecks only. The delay is -1 (off
// at once) when the target's last rider (+0x1a0: the last to get in, or
// to get out while others stayed; the leave event 3's player, slot 0xf8)
// is the machine's local player (DAT_00a85228 slot 0x30): offline and on
// a listen server, the human's own vehicle goes dark as he gets out.
// Drones and Titans keep theirs: they are never sat in the way a
// vehicle is.
bool GameWorld::targetEnabled(const world::Object& root, int type)
{
	const world::ObjectTemplate* t = root.objectTemplate() ? targetObjectOf(*root.objectTemplate(), type) : nullptr;
	const Body* body = t ? findBody(root.id()) : nullptr;
	const bool drone = std::any_of(m_drones.begin(), m_drones.end(), [&](const Drone& d) { return d.object == root.id(); });
	if (!body || !body->vehicle || drone || isTitan(root.id())) {
		return true;
	}
	if (integer(*t, "disableWhenWreck", 0) != 0 && body->wreckTime >= 0) {
		return false;
	}
	const float delay = body->lastRider >= 0 && body->lastRider == localPlayer() ? -1.0f : number(*t, "disableWhenEmptyVehicleDelay", 0);
	// The delay counts from the vehicle's emptying: while someone sits in it (the local
	// player included, whose -1 is for after he leaves) it is a target.
	const bool occupied = std::any_of(body->occupants.begin(), body->occupants.end(), [](int p) { return p >= 0; });
	return integer(*t, "disableWhenEmptyVehicle", 0) == 0 || occupied || m_time - body->occupiedAt <= delay;
}

// The target query calls the root control object's team getter (0x004cf337
// through 0x004cf38b). Seats may change before stepVehicleTeams publishes
// the new team at the end of the tick.
int GameWorld::lockTargetTeam(const world::Object& target) const
{
	if (const Body* body = findBody(target.id()); body && body->vehicle) {
		const int occupantTeam = vehicleOccupantTeam(*body);
		if (occupantTeam >= 0) {
			return occupantTeam;
		}
		if (body->defaultTeam >= 0 && !body->dontClearTeam) {
			return body->defaultTeam;
		}
	}
	return target.team();
}

// A lock-on weapon's lock each tick: the default target component's
// update (template 0xc50c, runtime 0x005e1a70, interface slot 6
// 0x005e1b30; target.targetSystem +0x80, maxDistance +0x78, lockAngle
// +0x88 degrees, lockDelay +0x8c with round(x 30) ticks at +0x90,
// loseLockDelay +0x94 / ticks +0x98), for TSHeatSeeking and TSLaserGuided
// while the weapon is in use:
// - the candidate (game logic slot 0x1c8, 0x004cf290): of the registered
//   target objects of the round's seek.targetType (not the system's),
//   alive, outside the shooter's own root, with friendly control objects
//   excluded, within min(target.maxDistance, the round's seek.maxDistLock, 9999 by
//   default) and lockAngle of the direction (the camera's with
//   target.useCameraDirectionToTarget +0x7d, else the weapon's), in sight
//   (terrain and the see-through filter): the nearest (directionBonus 0);
// - the candidate the target: any losing cancelled; not locked: the
//   target becomes the candidate at once and its clock restarts; locked
//   and another (or none): after more than loseLockDelay ticks of that
//   the candidate replaces it, unlocked;
// - locked once the tick passes the target's start + lockDelay ticks.
void GameWorld::stepWeaponLock(Player& player, float seconds)
{
	(void)seconds;
	Player::Lock& lock = player.lock;
	std::string weaponName = player.weaponTemplate;
	physics::Vec3 from = player.body.position + physics::Vec3 {0, 0.6f, 0};
	float yaw = lookYaw(player), pitch = std::clamp(player.input.aimPitch + player.aimKickPitch, -89.0f, 89.0f);
	physics::Mat3 frame;
	std::optional<SeatMount> firearmFrame;
	uint32_t ignore = player.object;
	float gunYaw = yaw, gunPitch = pitch;
	if (player.vehicle) {
		const Body* body = findBody(player.vehicle);
		const world::Object* vehicle = m_objects.find(player.vehicle);
		weaponName.clear();
		if (body && vehicle && vehicle->objectTemplate()) {
			const VehicleLayout& layout = vehicleLayout(*vehicle->objectTemplate());
			if (player.seat >= 0 && static_cast<size_t>(player.seat) < layout.seats.size()) {
				const SeatLayout& seat = layout.seats[static_cast<size_t>(player.seat)];
				const int active = seatWeaponIndex(player.vehicle, player.seat);
				const SeatWeapon* selected = active >= 0 && static_cast<size_t>(active) < seat.weapons.size()
					? &seat.weapons[static_cast<size_t>(active)]
					: &seat;
				weaponName = selected->weapon;
				// In use is the seat's weapon in any of its three fire slots
				// (0x005e1630 from 0x005e1ccf): an alt-fire launcher locks too.
				// shortcut: one lock a player, so the first slot's lock-on weapon
				// wins; give each weapon its own if a seat ever ships two.
				const auto locks = [this](const std::string& name) {
					const world::ObjectTemplate* w = name.empty() ? nullptr : m_templates.find(name);
					const auto system = w ? w->settings().find("target.targetSystem") : decltype(w->settings().end()) {};
					return w && system != w->settings().end()
						&& (sameName(system->second, "TSHeatSeeking") || sameName(system->second, "TSLaserGuided"));
				};
				for (int group = 1; group < 3 && !locks(weaponName); ++group) {
					const int other = seatWeaponIndex(player.vehicle, player.seat, group);
					if (other >= 0 && static_cast<size_t>(other) < seat.weapons.size() && locks(seat.weapons[static_cast<size_t>(other)].weapon)) {
						selected = &seat.weapons[static_cast<size_t>(other)];
						weaponName = selected->weapon;
					}
				}
				if (locks(weaponName)) {
					firearmFrame = seatFirearmFrame(*vehicle, player.seat, {body->body.rotation, body->body.position}, *selected, false);
				}
			}
			gunAim(player.vehicle, player.seat, gunYaw, gunPitch);
			from = firearmFrame ? firearmFrame->at : body->body.position;
			frame = body->body.rotation;
			ignore = player.vehicle;
		}
	}
	lock.weapon = weaponName;
	const world::ObjectTemplate* weapon = weaponName.empty() ? nullptr : m_templates.find(weaponName);
	const auto system = weapon ? weapon->settings().find("target.targetSystem") : decltype(weapon->settings().end()) {};
	int systemType = -1;
	if (weapon && system != weapon->settings().end()) {
		systemType = sameName(system->second, "TSHeatSeeking") ? 2 : sameName(system->second, "TSLaserGuided") ? 1 : -1;
	}
	if (systemType < 0) {
		lock = {};
		return;
	}
	lock.system = systemType == 2 ? 1 : 2; // TSHeatSeeking 1, TSLaserGuided 2
	// The round's seek.targetType, range and the weapon's own settings.
	int wanted = systemType;
	float seekRange = 9999;
	if (const auto round = weapon->settings().find("projectileTemplate"); round != weapon->settings().end()) {
		if (const world::ObjectTemplate* r = m_templates.find(round->second)) {
			static const char* const kTypes[] = {"TTNone", "TTLaser", "TTHeat", "TTMagnet", "TTUnique", "TTBeacon", "TTDecoy", "TTPod"};
			if (const auto type = r->settings().find("seek.targetType"); type != r->settings().end()) {
				for (int i = 0; i < 8; ++i) {
					if (sameName(type->second, kTypes[i])) {
						wanted = i;
					}
				}
			}
			seekRange = number(*r, "seek.maxDistLock", seekRange);
		}
	}
	lock.targetType = wanted;
	const float maxDistance = number(*weapon, "target.maxDistance", 0);
	lock.maxDistance = maxDistance;
	const float range = maxDistance > 0 ? std::min(maxDistance, seekRange) : seekRange;
	const float lockAngle = number(*weapon, "target.lockAngle", 45) * 3.14159265f / 180.0f;
	const int lockTicks = static_cast<int>(std::nearbyint(number(*weapon, "target.lockDelay", 0) * 30));
	const int loseTicks = static_cast<int>(std::nearbyint(number(*weapon, "target.loseLockDelay", 0.2f) * 30));
	// The direction: the camera's with useCameraDirectionToTarget (its
	// look, not the gun's), else the weapon's.
	const bool camera = integer(*weapon, "target.useCameraDirectionToTarget", 0) != 0;
	const float aimYaw = player.vehicle && !camera ? gunYaw : yaw;
	const float aimPitch = player.vehicle && !camera ? gunPitch : pitch;
	const float y = aimYaw * 3.14159265f / 180.0f, p = aimPitch * 3.14159265f / 180.0f;
	physics::Vec3 aim {std::sin(y) * std::cos(p), std::sin(p), std::cos(y) * std::cos(p)};
	if (player.vehicle) {
		physics::Vec3 cameraAt;
		physics::Mat3 cameraTurn;
		if (!camera) {
			aim = firearmFrame ? firearmFrame->turn.rows[2] : frame.transform(aim);
		} else if (Body* body = findBody(player.vehicle); body
				   && seatCameraFrame(*body, player.seat, std::max(integer(*weapon, "zoom.startCameraId", 0), 0), cameraAt, cameraTurn)) {
			// In a seat the camera is the seat's Camera object (riding the
			// static AA's turret; the gunship TV missile's camera 11), not
			// the seated soldier's own look.
			aim = cameraTurn.rows[2] * (1 / std::sqrt(physics::lengthSquared(cameraTurn.rows[2])));
		}
	}
	const auto friendlyTarget = [this, &player](const world::Object& target) {
		if (sameName(target.objectTemplate()->typeName(), "PlayerControlObject")) {
			return lockTargetTeam(target) == player.team;
		}
		return std::any_of(m_players.begin(), m_players.end(), [&](const auto& other) {
			return other->present && other->alive && other->team == player.team
				&& (other->vehicle == target.id() || other->object == target.id());
		});
	};
	// The candidate: the nearest.
	uint32_t candidate = 0;
	float best = 1e30f;
	for (const auto& owned : m_objects.objects()) {
		const world::Object* object = owned.get();
		if (!object || object->destroyed() || object->hidden() || object->id() == ignore || !object->objectTemplate()
			|| !targetObjectOf(*object->objectTemplate(), wanted) || friendlyTarget(*object)
			|| !targetEnabled(*object, wanted)) {
			continue;
		}
		const physics::Vec3 at = targetPosition(*object, wanted);
		const physics::Vec3 d = at - from;
		const float distance = std::sqrt(physics::lengthSquared(d));
		if (distance < 1e-3f || distance > range || distance >= best) {
			continue;
		}
		if (std::acos(std::clamp(physics::dot(d, aim) / distance, -1.0f, 1.0f)) > lockAngle
			|| !lineOfSight(from, at, ignore, object->id())) {
			continue;
		}
		best = distance;
		candidate = object->id();
	}
	const int64_t now = static_cast<int64_t>(m_ticks);
	if (candidate == lock.target) {
		lock.losingSince = -1;
	} else if (lock.state != 2) {
		lock.target = candidate;
		lock.lockStart = now;
		lock.losingSince = -1;
	} else {
		if (lock.losingSince < 0) {
			lock.losingSince = now;
		}
		if (now - lock.losingSince > loseTicks) {
			lock.target = candidate;
			lock.lockStart = now;
			lock.losingSince = -1;
			lock.state = 0;
			// target.notifyProjectileOnLostTarget: the last round loses its
			// target too (the round's slot 0xa4(0), 0x005b2e70 -> the seek's
			// setTarget(0, 1): free, its relock armed), once.
			if (lock.notifyRound) {
				for (Projectile& round : m_projectiles) {
					if (round.serial == lock.notifyRound && round.alive) {
						round.lockedOn = 0;
						round.pending = 0;
						round.relockArmed = true;
					}
				}
				lock.notifyRound = 0;
			}
		}
	}
	if (!lock.target) {
		lock.state = 0;
	} else if (lock.state != 2) {
		lock.state = now > lock.lockStart + lockTicks ? 2 : 1;
	}
}

void GameWorld::setBattery(int id, float battery)
{
	if (Player* player = findPlayer(id)) {
		player->battery = battery;
	}
}

void GameWorld::setSquadOrderMax(int id, int maximum)
{
	// 0x004c4ea0: only with the squad's +0x184 (squadOrderPointsOn); it
	// stores (double)(int) as given, no clamp, and sends it to the squad as
	// event 0x56 (flag 0), which shows the HUD's bar when over -1.
	if (const Player* player = findPlayer(id); player && player->squad != 0 && squadOrderPointsOn()) {
		auto& score = m_squadOrderScores[{player->team, player->squad}];
		score.maximum = maximum;
		score.maxSent = true;
	}
}

void GameWorld::addSquadOrderPoints(int id, double points)
{
	if (!squadOrderPointsOn()) {
		return; // 0x004c4c90 tests the squad's +0x184 first
	}
	const Player* player = findPlayer(id);
	// 0x004c4c90 (squad vtable 0x929cd0 +0x3c) adds any amount, zero and
	// negative too, then awards and resets (+0x40, 0x004c4dd0) unless the
	// points are below the maximum (fcomp/test ah,1 at 0x004c4d64): a
	// maximum of 0 awards on any add that leaves the points at 0 or more.
	// Only NaN is refused here; it would stick in the sum for good.
	if (!player || player->squad == 0 || std::isnan(points)) return;
	const auto key = std::make_pair(player->team, player->squad);
	auto& score = m_squadOrderScores[key];
	score.points += points;
	if (!(score.points < score.maximum)) {
		score.points = 0; // 0x004c4dd0 resets the meter after one award.
		raise("SquadBarFilled", {ScriptValue::integer(key.first), ScriptValue::integer(key.second)});
	}
}

void GameWorld::giveFieldUnlock(int id)
{
	// Every unlock owned (every human): nothing to pick, so no credit, and the
	// HUD shows no field upgrade to take.
	if (const Player* player = findPlayer(id); player && !player->allUnlocked) {
		auto& credits = m_fieldUnlocks[id].credits;
		credits = std::min(credits + 1, 255); // FieldUnlock carries one byte.
	}
}

int GameWorld::fieldUnlocks(int id) const
{
	const auto at = m_fieldUnlocks.find(id);
	return at == m_fieldUnlocks.end() ? 0 : at->second.credits;
}

const std::vector<std::string>& GameWorld::fieldUnlockItems(int id) const
{
	static const std::vector<std::string> empty;
	const auto at = m_fieldUnlocks.find(id);
	return at == m_fieldUnlocks.end() ? empty : at->second.containers;
}

const std::vector<std::string>& GameWorld::ownedKitUnlockItems(int id) const
{
	static const std::vector<std::string> empty;
	const Player* player = findPlayer(id);
	return player ? player->owned : empty;
}

bool GameWorld::ownsKitUnlock(int id, const std::string& name) const
{
	const Player* player = findPlayer(id);
	if (!player) return false;
	const auto& field = fieldUnlockItems(id);
	return player->allUnlocked || std::find(player->owned.begin(), player->owned.end(), name) != player->owned.end()
		|| std::find(field.begin(), field.end(), name) != field.end();
}

bool GameWorld::spendFieldUnlock(int id, const GameLogic& logic, int kit, int branch)
{
	const Player* player = findPlayer(id);
	if (!player || player->team < 1 || player->team > 2 || fieldUnlocks(id) <= 0 || kit < 0 || kit >= 7 ||
		branch < 0 || branch >= 4 || static_cast<size_t>(kit) >= logic.team(player->team).kits.size()) {
		return false;
	}
	const auto nextLevel = [&](int team) {
		int next = 8;
		visitKitUnlocks(m_templates, logic.team(team), kit, [&](const std::string& name, int b, int level) {
			if (b == branch && !ownsKitUnlock(id, name)) next = std::min(next, level);
		});
		return next;
	};
	const int localLevel = nextLevel(player->team);
	if (localLevel == 8) return false;
	std::vector<std::string> granted;
	// 0x004baaf0: spend on both factions. The two general branches
	// (UB_Player and UB_SquadLeader) apply across the four classes.
	for (int team : {1, 2}) {
		const int next = team == player->team ? localLevel : nextLevel(team);
		const auto grant = [&](const std::string& name, int b, int level) {
			if (b == branch && level == next && !ownsKitUnlock(id, name) &&
				std::find(granted.begin(), granted.end(), name) == granted.end()) granted.push_back(name);
		};
		if (branch < 2) {
			visitKitUnlocks(m_templates, logic.team(team), kit, grant);
		} else {
			for (size_t k = 0; k < 4; ++k) visitKitUnlocks(m_templates, logic.team(team), k, grant);
		}
	}
	if (granted.empty()) return false;
	auto& upgrades = m_fieldUnlocks[id];
	upgrades.containers.insert(upgrades.containers.end(), granted.begin(), granted.end());
	--upgrades.credits;
	return true;
}

void GameWorld::setKitUnlockSelection(int id, const GameLogic& logic, int kit, const std::array<int, 4>& levels)
{
	Player* player = findPlayer(id);
	if (!player || kit < 0 || static_cast<size_t>(kit) >= logic.team(player->team).kits.size()) return;
	const auto selected = [&](const std::string& name, int branch, int level) {
		auto& chosen = player->unlocked;
		chosen.erase(std::remove(chosen.begin(), chosen.end(), name), chosen.end());
		if ((levels[branch] & (1 << level)) && ownsKitUnlock(id, name)) chosen.push_back(name);
	};
	player->unlockChosen = true; // the kit build (0x00570ab0) applies the chosen masks, not everything owned
	visitKitUnlocks(m_templates, logic.team(player->team), kit, selected);
}

void GameWorld::setOwnedUnlocks(int id, std::vector<std::string> containers)
{
	if (Player* player = findPlayer(id)) {
		player->owned = std::move(containers);
	}
}

std::vector<std::string> GameWorld::unlocksOf(int id, bool owned) const
{
	const Player* player = findPlayer(id);
	return !player ? std::vector<std::string> {} : owned ? player->owned : player->unlocked;
}

void GameWorld::setUnlocks(int id, std::vector<std::string> containers, bool all)
{
	if (Player* player = findPlayer(id)) {
		player->unlocked = std::move(containers);
		if (player->ai) {
			player->allUnlocked = all;
		} else {
			// A human owns everything; a selection (all false) is what applies.
			player->allUnlocked = true;
			player->unlockChosen = !all;
		}
	}
}

void GameWorld::setChosenUnlocks(int id, std::vector<std::string> containers)
{
	if (Player* player = findPlayer(id)) {
		player->unlocked = std::move(containers);
		player->unlockChosen = true;
	}
}

// The bot's unlocks (GameWorld.h). The adaptor's slot 40 (0x008a5b90,
// kit k, levels l0..l3) on the bot's player:
//   - the kit's chosen unlocks cleared (player slot 0x2c4, 0x005995f0);
//   - a squad leader (player slot 0x150) with l3 > 0: one of the
//     UB_SquadLeader containers of levels 0..l3 - 1 at random, chosen
//     (player slot 0x294, 0x00599630: the chosen mask +0x2cc) and owned
//     (slot 0x2b0, 0x00597850: the owned mask +0x2b4);
//   - UB_Player level 0 owned (not chosen: its frag grenade applies by
//     replaceWithoutEquip);
//   - with l0 > 0: the UB_First containers of levels below l0 and the
//     UB_Second ones below l1 (each level's first container of the branch,
//     0x0056fb20), sorted by the adaptor's slot 39 (0x008a57b0) on the
//     container's first item: one without the item interface (0xc49a) or
//     without an aiTemplate (template +0x1a0 empty) is left out (the
//     abilities, HUD upgrades, mines, sonars, shields); an anti-air one
//     (its AI weapon template's isAntiAirWeapon, +0x71) is kept aside
//     (the last such); one whose itemIndex (the item interface's slot
//     0x14: GenericFireArm's 0x00440dc0) is the kit template's +0x2c8
//     (3, the primary's slot: the Kit constructor 0x00570080 sets it and
//     no property writes it) goes to the primary pool (the HAR, LAR,
//     carbine, HMG, shotgun, AV rifle, advanced sniper rifle); the rest
//     to the main pool. Two of the main pool at random are chosen and
//     owned; then the anti-air one, if any, with a coin toss (U > 0.5)
//     when the AI's object environment has an object answering slot
//     0x98(1) (checked once a game, 0x00b4cb7d; here: an air or
//     helicopter vehicle on the map), which ends the choice; otherwise
//     one of the primary pool at floor((n + 0.999) U), none when that
//     comes out n (about half the time with one).
// l2 is not read. Owned bits only add up (a bot keeps what it owned).
std::array<int, 4> GameWorld::chooseBotUnlocks(int id, const std::function<bool(const std::string&)>& antiAir)
{
	std::array<int, 4> levels {0, 0, 0, 0};
	Player* bot = findPlayer(id);
	const world::ObjectTemplate* kit = bot ? m_templates.find(bot->kitTemplate) : nullptr;
	if (!bot || !kit) {
		return levels;
	}
	const auto branchOf = [](const world::ObjectTemplate& c) {
		const auto it = c.settings().find("unlockBranch");
		if (it == c.settings().end()) {
			return 0; // UB_First
		}
		static const char* const names[] = {"UB_First", "UB_Second", "UB_Player", "UB_SquadLeader"};
		for (int b = 0; b < 4; ++b) {
			if (sameName(it->second, names[b])) {
				return b;
			}
		}
		return std::atoi(it->second.c_str());
	};
	const auto containersOf = [this](const world::ObjectTemplate& k) {
		std::vector<const world::ObjectTemplate*> list;
		for (const world::ChildTemplate& child : k.children()) {
			const world::ObjectTemplate* c = m_templates.find(child.name);
			if (c && c->typeName() == "ItemContainer") {
				list.push_back(c);
			}
		}
		return list;
	};
	// 0x100efce0: the humans' owned masks for kits of this unlockIndex. A
	// human owning every unlock (allUnlocked: every human here) owns every
	// level, as with the BF2142Unlocker server Project Remaster ships for
	// offline play, so the bots take level 4; otherwise the recorded
	// unlocks (the owned and chosen lists) make the mask.
	const int unlockIndex = integer(*kit, "unlockIndex", 0);
	std::array<unsigned, 4> best {0, 0, 0, 0};
	for (const auto& owned : m_players) {
		if (!owned || !owned->present || owned->ai || !owned->alive) {
			continue;
		}
		std::array<unsigned, 4> mask {0, 0, 0, 0};
		for (const auto& t : m_templates.templates()) {
			if (!t || t->typeName() != "Kit" || integer(*t, "unlockIndex", 0) != unlockIndex) {
				continue;
			}
			for (const world::ObjectTemplate* c : containersOf(*t)) {
				const bool has = owned->allUnlocked
					|| std::find(owned->owned.begin(), owned->owned.end(), c->name()) != owned->owned.end()
					|| std::find(owned->unlocked.begin(), owned->unlocked.end(), c->name()) != owned->unlocked.end();
				const int level = integer(*c, "unlockLevel", -1);
				const int b = branchOf(*c);
				if (has && level >= 0 && level < 32 && b >= 0 && b < 4) {
					mask[static_cast<size_t>(b)] |= 1u << level;
				}
			}
		}
		for (size_t b = 0; b < 4; ++b) {
			best[b] = std::max(best[b], mask[b]);
		}
	}
	for (size_t b = 0; b < 4; ++b) {
		levels[b] = static_cast<int>(std::min<unsigned>(best[b] + 1, 4)); // 0x100f04a0
	}
	// 0x008a5b90.
	const std::vector<const world::ObjectTemplate*> containers = containersOf(*kit);
	const auto first = [&](int branch, int level) -> const world::ObjectTemplate* { // 0x0056fb20
		for (const world::ObjectTemplate* c : containers) {
			if (branchOf(*c) == branch && integer(*c, "unlockLevel", -1) == level && !c->children().empty()) {
				return c;
			}
		}
		return nullptr;
	};
	std::vector<std::string> chosen;
	for (const std::string& name : bot->unlocked) {
		if (std::none_of(containers.begin(), containers.end(), [&](const world::ObjectTemplate* c) { return sameName(c->name(), name); })) {
			chosen.push_back(name); // another kit's choice stays
		}
	}
	const auto own = [bot](const world::ObjectTemplate* c) {
		if (std::find(bot->owned.begin(), bot->owned.end(), c->name()) == bot->owned.end()) {
			bot->owned.push_back(c->name());
		}
	};
	const auto choose = [&](const world::ObjectTemplate* c) {
		chosen.push_back(c->name());
		own(c);
	};
	const auto pick = [this](size_t n) { // floor((n - 0.001) U), 0 for one
		return n > 1 ? std::min(static_cast<size_t>((static_cast<float>(n) - 0.001f) * m_random.unit()), n - 1) : 0;
	};
	if (bot->squadLeader && levels[3] > 0) {
		std::vector<const world::ObjectTemplate*> pool;
		for (int level = 0; level < levels[3]; ++level) {
			if (const world::ObjectTemplate* c = first(3, level); c && std::find(pool.begin(), pool.end(), c) == pool.end()) {
				pool.push_back(c);
			}
		}
		if (!pool.empty()) {
			choose(pool[pick(pool.size())]);
		}
	}
	if (const world::ObjectTemplate* c = first(2, 0)) {
		own(c);
	}
	if (levels[0] > 0) {
		std::vector<const world::ObjectTemplate*> pool;
		std::vector<const world::ObjectTemplate*> primaries;
		const world::ObjectTemplate* airUnlock = nullptr;
		constexpr int kPrimaryItemIndex = 3; // the Kit template's +0x2c8 (0x00570080)
		const auto addOnce = [](std::vector<const world::ObjectTemplate*>& list, const world::ObjectTemplate* c) {
			if (std::find(list.begin(), list.end(), c) == list.end()) {
				list.push_back(c);
			}
		};
		for (int branch = 0; branch < 2; ++branch) {
			for (int level = 0; level < levels[static_cast<size_t>(branch)]; ++level) {
				const world::ObjectTemplate* c = first(branch, level);
				const world::ObjectTemplate* item = c ? m_templates.find(c->children().front().name) : nullptr;
				const auto ai = item ? item->settings().find("aiTemplate") : decltype(item->settings().end()) {};
				if (!item || ai == item->settings().end() || ai->second.empty()) {
					continue; // 0x008a57b0 returns 0
				}
				if (antiAir && antiAir(ai->second)) {
					airUnlock = c;
				} else if (integer(*item, "itemIndex", 0) == kPrimaryItemIndex) {
					addOnce(primaries, c);
				} else {
					addOnce(pool, c);
				}
			}
		}
		for (int i = 0; i < 2 && !pool.empty(); ++i) {
			const size_t at = pick(pool.size());
			choose(pool[at]);
			pool.erase(pool.begin() + static_cast<std::ptrdiff_t>(at));
		}
		bool air = false;
		for (const Body& b : m_bodies) {
			const world::Object* o = b.vehicle ? m_objects.find(b.object) : nullptr;
			const int category = o && o->objectTemplate() ? vehicleCategory(*o->objectTemplate()) : 0;
			air = air || category == 2 || category == 3; // VCAir, VCHelicopter
		}
		if (airUnlock && air && m_random.unit() > 0.5f) {
			choose(airUnlock);
		} else if (!primaries.empty()) {
			const auto at = static_cast<size_t>(std::floor((static_cast<float>(primaries.size()) + 0.999f) * m_random.unit()));
			if (at < primaries.size()) {
				choose(primaries[at]);
			}
		}
	}
	bot->unlocked = std::move(chosen);
	return levels;
}

void GameWorld::setKit(int id, const std::string& kit, const std::string& soldier)
{
	if (Player* player = findPlayer(id)) {
		player->kitTemplate = kit;
		player->soldierTemplate = soldier;
	}
}

int GameWorld::registerControlSpawnPoint(world::Object& object)
{
	const world::ObjectTemplate* t = object.objectTemplate();
	if (!t || !sameName(t->typeName(), "SpawnPoint")) {
		return -1;
	}
	const int controlPoint = object.controlPointId() != -1 ? object.controlPointId() : integer(*t, "controlPointId", -1);
	if (controlPoint < 0) {
		return -1;
	}
	const uint32_t group = unsignedInteger(*t, "setGroup", unsignedInteger(*t, "group", 0));
	const auto key = std::make_pair(controlPoint, group);
	int id = 0;
	const auto existing = m_spawnGroupIds.find(key);
	if (existing != m_spawnGroupIds.end()) {
		id = existing->second;
	} else {
		// shortcut: retail behaviour past 63 CP groups not traced; no shipped map exceeds 20
		if (m_nextSpawnGroupId > 0x3f) {
			if (!m_spawnGroupLimitLogged) {
				std::fprintf(stderr, "spawn: ignoring CP spawn groups after compact id 63\n");
				m_spawnGroupLimitLogged = true;
			}
			return -1;
		}
		id = m_nextSpawnGroupId++;
		m_spawnGroupIds.emplace(key, id);
		SpawnGroupInfo info;
		info.id = id;
		info.controlPoint = controlPoint;
		info.templateGroup = group;
		m_spawnGroups.emplace(id, std::move(info));
	}
	auto& points = m_spawnGroups.at(id).points;
	if (std::find(points.begin(), points.end(), object.id()) == points.end()) {
		points.push_back(object.id());
	}
	return id;
}

int GameWorld::registerMobileSpawnGroup(uint32_t owner, const std::vector<const world::ObjectTemplate*>& mobilePoints,
	const std::vector<physics::Vec3>& offsets, const std::vector<uint32_t>& points)
{
	retireMissingMobileSpawnGroups();
	const auto found = m_mobileSpawnGroupIds.find(owner);
	if (found != m_mobileSpawnGroupIds.end()) {
		SpawnGroupInfo& group = m_spawnGroups.at(found->second);
		for (size_t i = 0; i < mobilePoints.size(); ++i) {
			group.mobilePoints.push_back(mobilePoints[i]);
			group.mobilePointOffsets.push_back(i < offsets.size() ? offsets[i] : physics::Vec3 {});
		}
		for (uint32_t point : points) {
			if (std::find(group.points.begin(), group.points.end(), point) == group.points.end()) {
				group.points.push_back(point);
			}
		}
		return found->second;
	}
	for (int id = 0xc0; id <= 0xff; ++id) {
		if (m_spawnGroups.count(id)) {
			continue;
		}
		SpawnGroupInfo group;
		group.id = id;
		group.mobileObject = owner;
		group.mobilePoints = mobilePoints;
		group.mobilePointOffsets = offsets;
		group.points = points;
		m_spawnGroups.emplace(id, std::move(group));
		m_mobileSpawnGroupIds.emplace(owner, id);
		return id;
	}
	return -1;
}

void GameWorld::retireMissingMobileSpawnGroups()
{
	for (auto it = m_mobileSpawnGroupIds.begin(); it != m_mobileSpawnGroupIds.end();) {
		if (m_objects.find(it->first)) {
			++it;
			continue;
		}
		const int id = it->second;
		for (const auto& player : m_players) {
			if (player && player->present && player->spawnGroupChoice == id) {
				player->spawnGroupChoice = -1;
				player->spawnRequested = false;
			}
		}
		m_spawnGroups.erase(id);
		it = m_mobileSpawnGroupIds.erase(it);
	}
}

void GameWorld::registerMobileSpawnGroupsForObject(uint32_t owner)
{
	const world::Object* object = m_objects.find(owner);
	if (!object || !object->objectTemplate()) return;
	std::vector<const world::ObjectTemplate*> points;
	std::vector<physics::Vec3> offsets;
	spawnPointChildren(m_templates, *object->objectTemplate(), points, offsets);
	if (!points.empty()) registerMobileSpawnGroup(owner, points, offsets);
}

void GameWorld::updateSpawnGroups()
{
	// Vehicle creation registers groups. Retire removed owners and invalidate
	// pending choices before their first-free ids can be reused.
	retireMissingMobileSpawnGroups();
	for (auto& [id, group] : m_spawnGroups) {
		(void)id;
		physics::Vec3 sum;
		size_t count = 0;
		for (uint32_t objectId : group.points) {
			const world::Object* point = m_objects.find(objectId);
			if (!point) {
				continue;
			}
			sum += {point->position().x, point->position().y, point->position().z};
			++count;
		}
		if (count) {
			const float divisor = static_cast<float>(count);
			group.position = {sum.x / divisor, sum.y / divisor, sum.z / divisor};
		} else if (group.mobileObject && !group.mobilePoints.empty()) {
			const world::Object* root = m_objects.find(group.mobileObject);
			if (root && root->objectTemplate()) {
				const physics::Mat3 rotation = physics::Mat3::fromYawPitchRoll(
					{root->rotation().x, root->rotation().y, root->rotation().z});
				for (const physics::Vec3& offset : group.mobilePointOffsets) {
					sum += physics::Vec3 {root->position().x, root->position().y, root->position().z} + rotation.transform(offset);
					++count;
				}
				if (count) {
					const float divisor = static_cast<float>(count);
					group.position = {sum.x / divisor, sum.y / divisor, sum.z / divisor};
				}
			}
		}
	}
}

void GameWorld::setSpawnChoice(int id, int controlPoint)
{
	if (Player* player = findPlayer(id)) {
		player->spawnChoice = controlPoint;
		player->spawnGroupChoice = -1;
	}
}

void GameWorld::setSpawnGroupChoice(int id, int group)
{
	if (Player* player = findPlayer(id)) {
		player->spawnGroupChoice = group;
		player->spawnChoice = -1;
		player->spawnVehicle = 0;
		player->spawnTitan = 0;
	}
}

void GameWorld::awaitSpawnChoice(int id)
{
	if (Player* player = findPlayer(id)) {
		setSpawnGroupChoice(id, -1);
		player->awaitsSpawnChoice = true;
	}
}

void GameWorld::requireSpawnConfirmation(int id)
{
	if (Player* player = findPlayer(id)) {
		player->spawnConfirmationRequired = true;
		player->spawnRequested = false;
	}
}

bool GameWorld::requestSpawn(int id)
{
	Player* player = findPlayer(id);
	if (!player || player->alive || (player->spawnChoice == -1 && player->spawnGroupChoice < 0)) return false;
	player->spawnRequested = true;
	return true;
}

void GameWorld::cancelSpawnRequest(int id)
{
	if (Player* player = findPlayer(id)) player->spawnRequested = false;
}

bool GameWorld::spawnRequested(int id) const
{
	const Player* player = findPlayer(id);
	return player && player->spawnRequested;
}

int GameWorld::spawnChoice(int id) const
{
	const Player* player = findPlayer(id);
	return player ? player->spawnChoice : -1;
}

int GameWorld::spawnGroupChoice(int id) const
{
	const Player* player = findPlayer(id);
	return player ? player->spawnGroupChoice : -1;
}

uint32_t GameWorld::spawnTitan(int id) const
{
	const Player* player = findPlayer(id);
	return player ? player->spawnTitan : 0;
}

std::vector<int> GameWorld::spawnablePoints(int team) const
{
	std::vector<int> ids;
	for (const auto& owned : m_objects.objects()) {
		const world::ObjectTemplate* t = owned->objectTemplate();
		if (!t || t->typeName() != "SpawnPoint") {
			continue;
		}
		const int controlPoint = owned->controlPointId() != -1 ? owned->controlPointId() : integer(*t, "controlPointId", -1);
		for (const ControlPoint& point : m_controlPoints) {
			if (point.id == controlPoint && point.team == team
				&& std::find(ids.begin(), ids.end(), point.id) == ids.end()) {
				ids.push_back(point.id);
			}
		}
	}
	std::sort(ids.begin(), ids.end());
	return ids;
}

// `spotClear`: with nobody on one of the points, as well.
bool GameWorld::spawnGroupAvailable(const SpawnGroupInfo& group, int team, const Player* player, bool spotClear) const
{
	const auto holdsCp = [this, team](int id) {
		return std::any_of(m_controlPoints.begin(), m_controlPoints.end(), [id, team](const ControlPoint& cp) {
			return cp.id == id && cp.team == team;
		});
	};
	if (!group.mobileObject) {
		if (!holdsCp(group.controlPoint)) return false;
		for (uint32_t pointId : group.points) {
			const world::Object* point = m_objects.find(pointId);
			if (!point || !point->objectTemplate()) continue;
			const world::ObjectTemplate& t = *point->objectTemplate();
			const int cp = point->controlPointId() != -1 ? point->controlPointId() : integer(t, "controlPointId", -1);
			if (cp == group.controlPoint && (!player || spawnPointUsable(*point, *player, spotClear))) return true;
		}
		return false;
	}

	const world::Object* root = m_objects.find(group.mobileObject);
	const Titan* titan = titanByObject(group.mobileObject);
	if (!root || root->destroyed() || root->team() != team || !teamHoldsControlPoint(team) || !spawnParentArmourHolds(*root)) {
		return false;
	}
	if (titan && ((m_gameMode != "gpm_ti" && player && player->ai) || titan->wrecked || titan->spawnPoints.empty()
			|| !holdsCp(titan->controlPoint))) {
		return false;
	}
	if (!player) {
		if (!group.mobilePoints.empty()) return true;
		return titan && std::any_of(titan->spawnPoints.begin(), titan->spawnPoints.end(), [this](const Titan::Spawn& spawn) {
			return m_objects.find(spawn.object) != nullptr;
		});
	}
	if (!group.mobilePoints.empty()) {
		const Body* body = findBody(root->id());
		if (!body || !body->vehicle) return false;
		for (size_t i = 0; i < group.mobilePoints.size(); ++i) {
			const SpawnPointFlags flags = SpawnPointFlags::of(*group.mobilePoints[i]);
			if (player->ai ? flags.onlyForHuman : flags.onlyForAI) continue;
			if (flags.enterOnSpawn || (player->ai && flags.aiEnterOnSpawn)) {
				const physics::Vec3 at = body->body.position + body->body.rotation.transform(
					i < group.mobilePointOffsets.size() ? group.mobilePointOffsets[i] : physics::Vec3 {});
				int seat = -1;
				if (!spawnSeat(team, at, player->ai ? 15.0f : 5.0f, root->id(), seat)) continue;
			}
			return true;
		}
		return false;
	}
	if (!titan) return false;
	for (const Titan::Spawn& spawn : titan->spawnPoints) {
		const world::Object* point = m_objects.find(spawn.object);
		if (point && spawnPointUsable(*point, *player, spotClear)) return true;
	}
	return false;
}

bool GameWorld::spawnGroupAvailable(int groupId, int playerId) const
{
	const auto group = m_spawnGroups.find(groupId);
	const Player* player = findPlayer(playerId);
	return group != m_spawnGroups.end() && player && spawnGroupAvailable(group->second, player->team, player);
}

std::vector<GameWorld::SpawnGroupInfo> GameWorld::spawnGroups(int team, int playerId) const
{
	std::vector<SpawnGroupInfo> result;
	const Player* player = playerId >= 0 ? findPlayer(playerId) : nullptr;
	const auto holdsCp = [this, team](int cpId) {
		return std::any_of(m_controlPoints.begin(), m_controlPoints.end(), [team, cpId](const ControlPoint& cp) {
			return cp.id == cpId && cp.team == team;
		});
	};
	for (const auto& [id, registered] : m_spawnGroups) {
		(void)id;
		SpawnGroupInfo group = registered;
		if (group.mobileObject) {
			const world::Object* root = m_objects.find(group.mobileObject);
			const Titan* titan = titanByObject(group.mobileObject);
			if (!root || root->team() != team || !teamHoldsControlPoint(team)) continue;
			if (titan && (titan->wrecked || titan->spawnPoints.empty() || !holdsCp(titan->controlPoint))) continue;
			if (!titan && (root->destroyed() || !spawnParentArmourHolds(*root))) continue;
		} else if (!holdsCp(group.controlPoint)) {
			continue;
		}
		group.available = spawnGroupAvailable(group, team, player);
		result.push_back(std::move(group));
	}
	return result;
}

std::vector<GameWorld::SpawnGroupInfo> GameWorld::humanSpawnGroups(int team, int playerId) const
{
	std::vector<SpawnGroupInfo> groups = spawnGroups(team, playerId);
	const auto allResolvedPointsAreAiOnly = [this](const SpawnGroupInfo& group) {
		const auto isAiOnly = [](const world::ObjectTemplate* t) {
			return t && SpawnPointFlags::of(*t).onlyForAI;
		};
		if (!group.mobilePoints.empty()) {
			return std::all_of(group.mobilePoints.begin(), group.mobilePoints.end(), isAiOnly);
		}
		return !group.points.empty() && std::all_of(group.points.begin(), group.points.end(), [this, &isAiOnly](uint32_t id) {
			const world::Object* point = m_objects.find(id);
			return point && isAiOnly(point->objectTemplate());
		});
	};
	const Player* player = findPlayer(playerId);
	if (!player || player->ai) return groups;
	groups.erase(std::remove_if(groups.begin(), groups.end(), [&allResolvedPointsAreAiOnly](const SpawnGroupInfo& group) {
		return allResolvedPointsAreAiOnly(group);
	}), groups.end());
	return groups;
}

std::vector<GameWorld::SpawnGroupInfo> GameWorld::spawnableGroups(int team, int playerId) const
{
	std::vector<SpawnGroupInfo> result;
	// A bot's AI waits for a free point, or takes another group (0x00633060
	// runs the points' whole test 0x005b24f0).
	const Player* player = findPlayer(playerId);
	for (SpawnGroupInfo& group : spawnGroups(team, playerId)) {
		if (group.available && (!player || spawnGroupAvailable(group, team, player, waitsForFreePoint(player->ai)))) {
			result.push_back(std::move(group));
		}
	}
	return result;
}

bool GameWorld::spawnGroupActive(int controlPoint, int playerId) const
{
	// 0x00633060 with a human: the group enabled (+0x78, never cleared by
	// the rewrite), not all onlyForAI (+0x8e), one point's slot 0x1c true.
	const Player* player = findPlayer(playerId);
	if (!player) {
		return true;
	}
	for (const auto& owned : m_objects.objects()) {
		const world::ObjectTemplate* t = owned->objectTemplate();
		if (t && t->typeName() == "SpawnPoint"
			&& (owned->controlPointId() != -1 ? owned->controlPointId() : integer(*t, "controlPointId", -1)) == controlPoint
			&& spawnPointUsable(*owned, *player, true)) {
			return true;
		}
	}
	return false;
}

bool GameWorld::lineOfSight(const physics::Vec3& from, const physics::Vec3& to, uint32_t ignore, uint32_t alsoIgnore) const
{
	TP("lineOfSight");
	physics::CollisionWorld::Hit hit {};
	// A stationary gun (Body::fixed) is also in the static world: `ignore` leaves its faces out there too.
	if (m_projectileCollision.raycastFront(from, to, hit, ignore, alsoIgnore)) {
		return false;
	}
	for (const Body& body : m_bodies) {
		if (!body.projectileMesh || body.object == ignore || (alsoIgnore && body.object == alsoIgnore)) {
			continue;
		}
		const physics::Vec3 localFrom = body.body.rotation.untransform(from - body.body.position);
		const physics::Vec3 localTo = body.body.rotation.untransform(to - body.body.position);
		if (raycastBody(body, localFrom, localTo, hit, nullptr, true)) {
			return false;
		}
	}
	if (m_ground.height) {
		// The terrain, sampled every two metres or so.
		const float length = std::sqrt(physics::lengthSquared(to - from));
		const int samples = std::max(2, static_cast<int>(length / 2));
		for (int i = 1; i < samples; ++i) {
			const physics::Vec3 at = from + (to - from) * (static_cast<float>(i) / samples);
			if (at.y < m_ground.height(at.x, at.z)) {
				return false;
			}
		}
	}
	return true;
}

bool GameWorld::lineOfSight(const physics::Vec3& from, const physics::Vec3& to, uint32_t ignore, bool& seenThrough, uint32_t alsoIgnore) const
{
	TP("lineOfSight2");
	seenThrough = false;
	// A mesh's faces from `a` to `b`, see-through ones passed (each pass
	// starts a hair past the face it went through).
	const auto blocked = [&](const auto& raycast, physics::Vec3 a, const physics::Vec3& b) {
		physics::CollisionWorld::Hit hit {};
		for (int pass = 0; pass < 16 && raycast(a, b, hit); ++pass) {
			const physics::Material* material = m_materials ? m_materials->find(hit.material) : nullptr;
			if (!material || !material->isSeeThrough) {
				return true;
			}
			seenThrough = true;
			const physics::Vec3 d = b - a;
			const float length = std::sqrt(physics::lengthSquared(d));
			if (length <= 1e-4f) {
				break;
			}
			a = hit.point + d * (0.01f / length);
			if (physics::dot(b - a, d) <= 0) {
				break;
			}
		}
		return false;
	};
	const auto statics = [this](const physics::Vec3& a, const physics::Vec3& b, physics::CollisionWorld::Hit& hit) {
		return m_projectileCollision.raycastFront(a, b, hit);
	};
	if (blocked(statics, from, to)) {
		return false;
	}
	for (const Body& body : m_bodies) {
		if (!body.projectileMesh || body.object == ignore || (alsoIgnore && body.object == alsoIgnore)) {
			continue;
		}
		const physics::Vec3 localFrom = body.body.rotation.untransform(from - body.body.position);
		const physics::Vec3 localTo = body.body.rotation.untransform(to - body.body.position);
		const auto parts = [this, &body](const physics::Vec3& a, const physics::Vec3& b, physics::CollisionWorld::Hit& hit) {
			return raycastBody(body, a, b, hit, nullptr, true);
		};
		if (blocked(parts, localFrom, localTo)) {
			return false;
		}
	}
	if (m_ground.height) {
		const float length = std::sqrt(physics::lengthSquared(to - from));
		const int samples = std::max(2, static_cast<int>(length / 2));
		for (int i = 1; i < samples; ++i) {
			const physics::Vec3 at = from + (to - from) * (static_cast<float>(i) / samples);
			if (at.y < m_ground.height(at.x, at.z)) {
				return false;
			}
		}
	}
	return true;
}

// The spawn spot's test (0x005aeb80 with 0x006f2e90 per object). The
// template's collision mesh (the collision manager's by the template's
// slot 0x90 name, 0x005ad4d0) placed at the spot by the spawner's matrix
// (its position plus spawnOffset, unturned) against the PlayerControlObjects
// whose bounds come within 10 m of the spot (the scene's slot 0x44 with
// interface 0xc4c5): one overlaps when it is not being deleted, its
// response is a mesh one (0xc42d, 0xc430, 0xc431), it has a soldier LOD
// (slot 0xc4(2)) and a segment from the spot to any vertex of the
// template's vehicle LOD (type 1) placed there crosses that soldier LOD
// (0x006f2760: the instance's slot 22, 0x006e5920, both sides of the
// faces), the spot dropped first (dropSpawnSpot); a template with
// MechLegs probes down too (0x006f28e0). An existing walker's legs'
// objects (0x006f2e90's loop through the responses, slot 0x5c) aren't
// bodies here: its hull alone is tested. The objects a global
// list holds are passed (0x005628f0 / 0x00561d90: the Titan sync manager
// ECPhysicsETitanSync's two Titans, 0x00561c00, in gpm_ti alone:
// isTitan, Titans.cpp).
// The spot's drop (0x005ad8b0, before the test): along the spawner's up
// axis (its matrix's second row) from the template's vehicle-LOD box top
// (slot 0x54(1): max y) to its bottom (min y), the scene's ray (slot
// 0x68, 0x00700b80) through objects with flags (+0x14) 0x1000100 and
// without 8 (0x006f4aa0 / 0x006f4ac0; 8 marks the mobile ones, set with
// their node: 0x005f6ba0, 0x00621b50): static objects alone (the
// rewrite asks their projectile LOD, front faces only as 0x006fb610). A hit puts the box's bottom on it. Without one, a box bottom
// under the terrain (DAT_00a83e58 slot 0x6c) is lifted onto it. Only the
// test moves: the spawn itself is at the spawner's spot (0x005aeb80's
// end, the game logic's slot 0x120).
float GameWorld::orderMarkerHeight(const physics::Vec3& order, float radius) const
{
	const physics::Vec3 probe {order.x, order.y + 1, order.z};
	float height = terrainHeight(probe.x, probe.z);
	if (m_hasWater) {
		height = std::max(height, m_waterLevel);
	}
	physics::CollisionWorld::Hit hit {};
	if (m_projectileCollision.raycastFront(probe, probe + physics::Vec3 {0, -100, 0}, hit)) {
		height = std::max(height, probe.y - 100 * hit.fraction);
	}
	return height + radius * 0.5f;
}

physics::Vec3 GameWorld::orderTagPoint(const physics::Vec3& order, float markerHeight)
{
	if (std::fabs(markerHeight - order.y) >= 1.5f) {
		return order;
	}
	return {order.x, markerHeight + 1.5f, order.z};
}

physics::Vec3 GameWorld::dropSpawnSpot(const physics::Vec3& spot, const physics::Vec3& up, float bottom, float top) const
{
	const physics::Vec3 high = spot + up * top;
	const physics::Vec3 low = spot + up * bottom;
	physics::CollisionWorld::Hit hit {};
	if (m_projectileCollision.raycastFront(high, low, hit)) {
		return high + (low - high) * hit.fraction - up * bottom;
	}
	if (m_ground.height) {
		const float ground = m_ground.height(spot.x, spot.z);
		if (spot.y - ground < -(up.y * bottom)) {
			return {spot.x, ground - up.y * bottom, spot.z};
		}
	}
	return spot;
}

std::vector<physics::Vec3> GameWorld::vehicleLodVertices(const world::ObjectTemplate& objectTemplate,
	const physics::CollisionLod** lod) const
{
	std::vector<physics::Vec3> vertices;
	const auto meshName = objectTemplate.settings().find("collisionMesh");
	const physics::CollisionMeshFile* mesh = (!m_files || !m_collisionTemplates || meshName == objectTemplate.settings().end())
		? nullptr
		: m_collisionTemplates->mesh(meshName->second, *m_files);
	if (!mesh || mesh->geometries.empty()) {
		return vertices;
	}
	for (const auto& part : physics::collisionParts(*mesh, 0)) {
		if (const physics::CollisionLod* found = physics::collisionLodFor(*mesh, part, 1)) {
			if (lod) {
				*lod = found;
			}
			for (const auto& v : found->vertices) {
				vertices.push_back({v[0], v[1], v[2]});
			}
		}
	}
	return vertices;
}

ObjectSpawner::SpotTest GameWorld::testSpawnSpot(const world::ObjectTemplate& objectTemplate, const world::Vec3& spot,
	const world::Vec3& rotation, const world::Vec3& spawner) const
{
	ObjectSpawner::SpotTest test;
	const physics::CollisionLod* vehicleLod = nullptr;
	const std::vector<physics::Vec3> vertices = vehicleLodVertices(objectTemplate, &vehicleLod);
	if (!vehicleLod) {
		return test; // 0x005ad4d0 finds none: no test
	}
	const physics::Mat3 turn = physics::Mat3::fromYawPitchRoll({rotation.x, rotation.y, rotation.z});
	physics::Vec3 from {spot.x, spot.y, spot.z};
	if (vehicleLod) {
		from = dropSpawnSpot(from, turn.rows[1], vehicleLod->boundsMin[1], vehicleLod->boundsMax[1]);
	}
	const auto legs = m_legsBottom.find(&objectTemplate);
	const float legsBottom = legs != m_legsBottom.end() ? legs->second : 0.0f;
	for (const Body& body : m_bodies) {
		// A Titan never blocks a spawn (0x005aeb80 asks the Titan sync).
		if (!body.controlObject || !body.soldierMesh || body.soldierMesh->triangles() == 0 || isTitan(body.object)) {
			continue;
		}
		// (A wreck counts: only an object being deleted, +0x14 bit 0, doesn't.)
		if (!m_objects.find(body.object)) {
			continue;
		}
		if (std::sqrt(physics::lengthSquared(body.body.position - from)) > 10.0f + body.objectRadius) {
			continue;
		}
		const physics::Vec3 localFrom = body.body.rotation.untransform(from - body.body.position);
		bool overlaps = false;
		for (const physics::Vec3& v : vertices) {
			const physics::Vec3 to = from + turn.transform(v);
			physics::CollisionWorld::Hit hit {};
			if (body.soldierMesh->raycast(localFrom, body.body.rotation.untransform(to - body.body.position), hit)) {
				overlaps = true;
				break;
			}
		}
		// A walker's legs (0x006f28e0, with the template's +0x4c4 not 0):
		// three segments from the spot and 1.7 m either side along the
		// spawner's x axis, down (world y) by the box bottom.
		for (int side = -1; side <= 1 && !overlaps && std::fabs(legsBottom) >= 1.1920929e-07f; ++side) {
			const physics::Vec3 start = from + turn.rows[0] * (1.7f * static_cast<float>(side));
			const physics::Vec3 end = start + physics::Vec3 {0, legsBottom, 0};
			physics::CollisionWorld::Hit hit {};
			overlaps = body.soldierMesh->raycast(body.body.rotation.untransform(start - body.body.position),
				body.body.rotation.untransform(end - body.body.position), hit);
		}
		if (!overlaps) {
			continue;
		}
		test.blockers.push_back(body.object);
		if (std::any_of(body.occupants.begin(), body.occupants.end(), [](int id) { return id >= 0; })) {
			test.inUse = true;
		}
	}
	// A soldier is a PlayerControlObject with a mesh response (0xc42d) and a
	// soldier LOD too, so standing on the spot holds the spawn back as an
	// object in use does (0x005c87b0's +0x14; held either way: a soldier
	// there is also within 7 m of the spawner).
	// shortcut: a standing capsule stands in for the soldier mesh's LOD; use the mesh if crouched/prone soldiers matter.
	for (const auto& owned : m_players) {
		const world::Object* soldier = m_objects.find(owned->object);
		if (test.inUse || !soldier || owned->vehicle || soldierPlayer(owned->object) != owned.get()) {
			continue;
		}
		const physics::Vec3 feet {soldier->position().x, soldier->position().y, soldier->position().z};
		if (std::sqrt(physics::lengthSquared(feet - from)) > 11.0f) {
			continue;
		}
		const physics::Vec3 low = feet + physics::Vec3 {0, 0.35f, 0}, high = feet + physics::Vec3 {0, 1.45f, 0};
		float roots[2];
		for (const physics::Vec3& v : vertices) {
			if (physics::segmentCapsuleCrossings(from, from + turn.transform(v), low, high, 0.35f, roots) > 0) {
				test.inUse = true;
				break;
			}
		}
		for (int side = -1; side <= 1 && !test.inUse && std::fabs(legsBottom) >= 1.1920929e-07f; ++side) {
			const physics::Vec3 start = from + turn.rows[0] * (1.7f * static_cast<float>(side));
			test.inUse = physics::segmentCapsuleCrossings(start, start + physics::Vec3 {0, legsBottom, 0}, low, high,
				0.35f, roots) > 0;
		}
	}
	if (!test.blockers.empty()) {
		const physics::Vec3 at {spawner.x, spawner.y, spawner.z};
		for (const auto& owned : m_players) {
			const world::Object* soldier = m_objects.find(owned->object);
			if (soldier && !owned->vehicle) {
				const physics::Vec3 feet {soldier->position().x, soldier->position().y, soldier->position().z};
				if (std::sqrt(physics::lengthSquared(feet - at)) < 7.0f) {
					test.soldierNear = true;
				}
			}
		}
	}
	return test;
}

bool GameWorld::firstHit(const physics::Vec3& from, const physics::Vec3& to, uint32_t& object) const
{
	return firstHit(from, to, object, 0);
}

// The landing's ray (0x005ef250 -> 0x005eef80; also the GroundEffectBundles',
// 0x0061de40): the scene's (slot 0x68, objects with flags 0x100: their
// projectile LOD here, faces crossed from the front only, 0x006fb610), else
// the heightmap cluster's (slot 0x8c); the material of what it meets.
bool GameWorld::groundMaterialAlong(const physics::Vec3& from, const physics::Vec3& to, uint32_t ignore,
	uint32_t& material) const
{
	float nearest = 2;
	physics::CollisionWorld::Hit hit {};
	if (m_projectileCollision.raycastFront(from, to, hit)) {
		nearest = hit.fraction;
		material = hit.material;
	}
	for (const Body& body : m_bodies) {
		if (!body.projectileMesh || body.object == ignore) {
			continue;
		}
		const physics::Vec3 localFrom = body.body.rotation.untransform(from - body.body.position);
		const physics::Vec3 localTo = body.body.rotation.untransform(to - body.body.position);
		if (raycastBody(body, localFrom, localTo, hit, nullptr, true) && hit.fraction < nearest) {
			nearest = hit.fraction;
			material = hit.material;
		}
	}
	if (nearest <= 1) {
		return true;
	}
	if (m_ground.height) {
		const float length = std::sqrt(physics::lengthSquared(to - from));
		const int samples = std::max(2, static_cast<int>(length / 2));
		for (int i = 1; i <= samples; ++i) {
			const physics::Vec3 at = from + (to - from) * (static_cast<float>(i) / samples);
			if (at.y < m_ground.height(at.x, at.z)) {
				material = m_ground.material ? m_ground.material(at.x, at.z) : 0;
				return true;
			}
		}
	}
	return false;
}

bool GameWorld::objectRayHit(const physics::Vec3& from, const physics::Vec3& to, uint32_t ignore, float& fraction,
	uint32_t& object) const
{
	float nearest = 2;
	physics::CollisionWorld::Hit hit {};
	if (m_projectileCollision.raycastFront(from, to, hit, ignore)) {
		nearest = hit.fraction;
		object = hit.owner;
	}
	for (const Body& body : m_bodies) {
		if (!body.projectileMesh || (ignore != 0 && body.object == ignore)) {
			continue;
		}
		const physics::Vec3 localFrom = body.body.rotation.untransform(from - body.body.position);
		const physics::Vec3 localTo = body.body.rotation.untransform(to - body.body.position);
		if (raycastBody(body, localFrom, localTo, hit, nullptr, true) && hit.fraction < nearest) {
			nearest = hit.fraction;
			object = body.object;
		}
	}
	fraction = nearest;
	return nearest <= 1;
}

bool GameWorld::groundRayHit(const physics::Vec3& from, const physics::Vec3& to, float& fraction) const
{
	if (m_ground.raycast) {
		physics::Vec3 normal {}, point {};
		return m_ground.raycast(from, to, fraction, point, normal);
	}
	if (m_ground.height) {
		const float length = std::sqrt(physics::lengthSquared(to - from));
		const int samples = std::max(2, static_cast<int>(length / 2));
		for (int i = 1; i < samples; ++i) {
			fraction = static_cast<float>(i) / samples;
			const physics::Vec3 at = from + (to - from) * fraction;
			if (at.y < m_ground.height(at.x, at.z)) {
				return true;
			}
		}
	}
	return false;
}

bool GameWorld::firstHit(const physics::Vec3& from, const physics::Vec3& to, uint32_t& object, uint32_t ignore) const
{
	float nearest = 2;
	objectRayHit(from, to, ignore, nearest, object);
	if (m_ground.raycast) {
		float fraction = 0;
		physics::Vec3 normal {}, point {};
		if (m_ground.raycast(from, to, fraction, point, normal) && fraction < nearest) {
			nearest = fraction;
			object = 0;
		}
	} else if (m_ground.height) {
		const float length = std::sqrt(physics::lengthSquared(to - from));
		const int samples = std::max(2, static_cast<int>(length / 2));
		for (int i = 1; i < samples; ++i) {
			const float fraction = static_cast<float>(i) / samples;
			if (fraction >= nearest) {
				break;
			}
			const physics::Vec3 at = from + (to - from) * fraction;
			if (at.y < m_ground.height(at.x, at.z)) {
				nearest = fraction;
				object = 0;
				break;
			}
		}
	}
	return nearest <= 1;
}

std::vector<GameWorld::ControlPointInfo> GameWorld::controlPointList() const
{
	std::vector<ControlPointInfo> list;
	for (const ControlPoint& point : m_controlPoints) {
		const world::ObjectTemplate* t = point.object->objectTemplate();
		const world::Vec3& p = point.object->position();
		std::string name = t ? t->name() : std::string();
		if (t) {
			for (const char* key : {"controlPointName", "name"}) {
				const auto it = t->settings().find(key);
				if (it != t->settings().end() && !it->second.empty()) {
					name = it->second;
					if (name.size() >= 2 && name.front() == '"' && name.back() == '"') {
						name = name.substr(1, name.size() - 2);
					}
					break;
				}
			}
		}
		list.push_back({point.id, point.team, {p.x, p.y, p.z}, t ? number(*t, "radius", 10) : 10,
			!(t && number(*t, "unableToChangeTeam", 0) != 0), !(t && number(*t, "isVisible", 1) == 0),
			!(t && number(*t, "showOnMinimap", 1) == 0), std::move(name), point.flagHeight, point.takeOverChangePerSecond});
		for (int team = 1; team <= 2; ++team) {
			list.back().allowCapture[team] = point.allowCapture[team];
			list.back().needsSupply[team] = !point.supplyGroupsNeeded[team].empty();
		}
	}
	return list;
}

bool GameWorld::setSoldierPosition(uint32_t soldier, const physics::Vec3& feet)
{
	Player* player = soldierPlayer(soldier);
	world::Object* object = m_objects.find(soldier);
	if (!player || !object || player->vehicle) {
		return false;
	}
	player->body.position = feet + physics::Vec3 {0, 1.0f, 0};
	player->body.velocity = {};
	object->setPosition({feet.x, feet.y, feet.z});
	followSoldier(*player, *object);
	return true;
}

float GameWorld::takeAimKick(int id)
{
	Player* player = findPlayer(id);
	return player ? std::exchange(player->aimKickPitch, 0.0f) : 0.0f;
}

float GameWorld::aimPitchOf(int id) const
{
	const Player* player = findPlayer(id);
	return player ? std::clamp(player->input.aimPitch + player->aimKickPitch, -89.0f, 89.0f) : 0.0f;
}

void GameWorld::setAiAbilityTarget(int player, uint32_t object)
{
	if (Player* p = findPlayer(player)) {
		p->aiAbilityTarget = object;
	}
}

void GameWorld::setAiEntryTarget(int player, uint32_t vehicle, int seat)
{
	if (Player* p = findPlayer(player)) {
		p->aiEntryVehicle = vehicle;
		p->aiEntrySeat = seat;
	}
}

void GameWorld::setInput(int id, const SoldierInput& input)
{
	if (Player* player = findPlayer(id)) {
		if (player == m_player) {
			m_playerInput = input;
		} else {
			player->input = input;
		}
	}
}

// Spawn points of the team's control points; any spawn point otherwise.
// A spawn point's control point is its object's (Object.setControlPointId)
// or else its template's (ObjectTemplate.setControlPointId).
world::Object* GameWorld::spawnSoldier(Player& player)
{
	if (!player.present) {
		return nullptr;
	}
	const int team = player.team;
	player.spawnedProne = false;
	const Titan* selectedTitan = nullptr;
	const SpawnGroupInfo* selectedGroup = nullptr;
	if (player.spawnGroupChoice >= 0) {
		const auto found = m_spawnGroups.find(player.spawnGroupChoice);
		if (found == m_spawnGroups.end() || !spawnGroupAvailable(found->second, team, &player, waitsForFreePoint(player.ai))) {
			player.spawnRequested = false;
			return nullptr;
		}
		selectedGroup = &found->second;
		if (selectedGroup->mobileObject) selectedTitan = titanByObject(selectedGroup->mobileObject);
	}
	if (player.spawnChoice == kSpawnOnTitan) {
		const auto it = std::find_if(m_titans.begin(), m_titans.end(), [&player, team](const Titan& titan) {
			return titan.object == player.spawnTitan && titan.team == team && !titan.wrecked && !titan.parts.empty()
				&& !titan.spawnPoints.empty();
		});
		if ((m_gameMode != "gpm_ti" && player.ai) || player.spawnTitan == 0 || it == m_titans.end()) {
			player.spawnRequested = false;
			return nullptr; // never turn a failed Titan choice into an ordinary spawn
		}
		selectedTitan = &*it;
	}
	std::vector<world::Object*> points, fallback;
	for (const auto& owned : m_objects.objects()) {
		world::Object& object = *owned;
		const world::ObjectTemplate* t = object.objectTemplate();
		if (!t || t->typeName() != "SpawnPoint" || !spawnPointUsable(object, player, false)) {
			continue;
		}
		fallback.push_back(&object);
		const int controlPoint = object.controlPointId() != -1 ? object.controlPointId() : integer(*t, "controlPointId", -1);
		for (const ControlPoint& point : m_controlPoints) {
			if (point.id == controlPoint && point.team == team) {
				points.push_back(&object);
			}
		}
	}
	// The spawn menu's choice narrows them to one control point's.
	std::vector<world::Object*> chosen;
	const auto isTitanSpawn = [this](uint32_t id) {
		return std::any_of(m_titans.begin(), m_titans.end(), [id](const Titan& titan) {
			return std::any_of(titan.spawnPoints.begin(), titan.spawnPoints.end(), [id](const Titan::Spawn& spawn) {
				return spawn.object == id;
			});
		});
	};
	if (selectedTitan) {
		for (world::Object* point : points) {
			if (std::any_of(selectedTitan->spawnPoints.begin(), selectedTitan->spawnPoints.end(),
					[point](const Titan::Spawn& spawn) { return spawn.object == point->id(); })) {
				chosen.push_back(point);
			}
		}
		if (chosen.empty()) {
			return nullptr; // the Titan died, lost its points, or its CP is no longer owned
		}
	} else if (selectedGroup && !selectedGroup->mobileObject) {
		for (world::Object* point : points) {
			if (!isTitanSpawn(point->id())
				&& std::find(selectedGroup->points.begin(), selectedGroup->points.end(), point->id()) != selectedGroup->points.end()) {
				chosen.push_back(point);
			}
		}
	} else if (selectedTitan && selectedGroup) {
		for (world::Object* point : points) {
			if (std::find(selectedGroup->points.begin(), selectedGroup->points.end(), point->id()) != selectedGroup->points.end()) {
				chosen.push_back(point);
			}
		}
	} else if (player.spawnChoice >= 0 && player.spawnGroupChoice < 0) {
		for (world::Object* point : points) {
			const world::ObjectTemplate* t = point->objectTemplate();
			const int controlPoint = point->controlPointId() != -1 ? point->controlPointId() : integer(*t, "controlPointId", -1);
			if (controlPoint == player.spawnChoice && (player.ai || !isTitanSpawn(point->id()))) {
				chosen.push_back(point);
			}
		}
	}
	if (player.spawnConfirmationRequired && (player.spawnChoice >= 0 || player.spawnGroupChoice >= 0) && chosen.empty()
		&& !(selectedGroup && !selectedGroup->mobilePoints.empty())) {
		player.spawnRequested = false; // retail 0x004bff13 clears an unavailable group
		return nullptr;
	}
	if (selectedGroup && selectedGroup->mobilePoints.empty() && chosen.empty()) {
		player.spawnRequested = false;
		return nullptr;
	}
	std::vector<world::Object*> choices = selectedTitan ? chosen : !chosen.empty() ? chosen : points.empty() ? fallback : points;
	// Points with someone standing on them wait (0x005b24f0's last test);
	// when all of them have, the rewrite takes one anyway.
	std::vector<world::Object*> clear;
	for (world::Object* point : choices) {
		if (spawnPointUsable(*point, player, true)) {
			clear.push_back(point);
		}
	}
	if (!clear.empty()) {
		choices = std::move(clear);
	} else if (waitsForFreePoint(player.ai) && selectedGroup && selectedGroup->mobilePoints.empty()) {
		return nullptr;
	}
	// The kit (the spawn menu's choice, else the team's assault kit), its
	// soldier, and its primary weapon: the GenericFireArm child with
	// itemIndex 3 (knife 1, sidearm 2).
	world::ObjectTemplate* soldier = m_templates.find(
		!player.soldierTemplate.empty() ? player.soldierTemplate : team == 1 ? "pac_light_soldier" : "us_light_soldier");
	world::ObjectTemplate* kitTemplate =
		m_templates.find(!player.kitTemplate.empty() ? player.kitTemplate : team == 1 ? "Pac_Assault" : "EU_Assault");
	world::ObjectTemplate* primary = nullptr;
	if (kitTemplate) {
		for (const world::ChildTemplate& child : kitTemplate->children()) {
			world::ObjectTemplate* item = m_templates.find(child.name);
			if (item && item->typeName() == "GenericFireArm" && integer(*item, "itemIndex", 0) == 3) {
				primary = item;
				break;
			}
		}
	}
	if (!primary) {
		primary = m_templates.find(team == 1 ? "as_ar_rifle" : "eu_ar_rifle");
	}
	world::Object* squadAt = nullptr;
	physics::Vec3 squadPosition;
	float squadYaw = 0;
	std::string squadPod;
	uint32_t squadEnterVehicle = 0;
	int squadEnterSeat = -1;
	const bool withSquad = spawnAtSquad(player, squadAt, squadPosition, squadYaw, squadPod, squadEnterVehicle, squadEnterSeat);
	if (withSquad && !squadAt) {
		return nullptr; // the leader's spawn point found no room
	}
	// A mobile spawn point: the chosen vehicle's SpawnPoint, where it sits
	// on the vehicle now.
	const world::ObjectTemplate* mobile = nullptr;
	physics::Vec3 mobileAt;
	if (!withSquad && ((selectedGroup && !selectedGroup->mobilePoints.empty()) || player.spawnChoice == kSpawnInVehicle)) {
		uint32_t vehicleId = player.spawnVehicle;
		if (selectedGroup && !selectedGroup->mobilePoints.empty()) {
			vehicleId = selectedGroup->mobileObject;
		}
		const world::Object* vehicle = m_objects.find(vehicleId);
		const Body* body = findBody(vehicleId);
		physics::Vec3 offset;
		const world::ObjectTemplate* selectedMobilePoint = nullptr;
		std::vector<size_t> viable;
		if (selectedGroup && !selectedGroup->mobilePoints.empty() && vehicle && body) {
			for (size_t i = 0; i < selectedGroup->mobilePoints.size(); ++i) {
				const SpawnPointFlags flags = SpawnPointFlags::of(*selectedGroup->mobilePoints[i]);
				if (player.ai ? flags.onlyForHuman : flags.onlyForAI) continue;
				const physics::Vec3 pointOffset = i < selectedGroup->mobilePointOffsets.size()
					? selectedGroup->mobilePointOffsets[i] : physics::Vec3 {};
				const physics::Vec3 at = body->body.position + body->body.rotation.transform(pointOffset);
				if (flags.enterOnSpawn || (player.ai && flags.aiEnterOnSpawn)) {
					int seat = -1;
					if (!spawnSeat(team, at, player.ai ? 15.0f : 5.0f, vehicleId, seat)) continue;
				}
				viable.push_back(i);
			}
		}
		if (selectedGroup && !selectedGroup->mobilePoints.empty() && !viable.empty()) {
			const size_t index = viable[m_spawnRandom.next() % viable.size()];
			selectedMobilePoint = selectedGroup->mobilePoints[index];
			if (index < selectedGroup->mobilePointOffsets.size()) offset = selectedGroup->mobilePointOffsets[index];
		}
		if (vehicle && body && body->vehicle && !vehicle->destroyed() && vehicle->team() == team && teamHoldsControlPoint(team)
			&& spawnParentArmourHolds(*vehicle)
			&& (mobile = selectedGroup && !selectedGroup->mobilePoints.empty()
				? selectedMobilePoint : spawnPointChild(m_templates, *vehicle->objectTemplate(), offset)) != nullptr) {
			mobileAt = body->body.position + body->body.rotation.transform(offset);
			squadAt = const_cast<world::Object*>(vehicle);
			// A full vehicle's enterOnSpawn point fails its test (0x005b24f0
			// -> 0x005a98e0): no spawn standing inside its hull.
			const SpawnPointFlags flags = SpawnPointFlags::of(*mobile);
			int seat = -1;
			if ((flags.enterOnSpawn || (player.ai && flags.aiEnterOnSpawn))
				&& !spawnSeat(team, mobileAt, player.ai ? 15.0f : 5.0f, vehicle->id(), seat)) {
				mobile = nullptr;
			}
		}
	}
	if (selectedGroup && !selectedGroup->mobilePoints.empty() && !mobile) {
		player.spawnRequested = false;
		return nullptr; // an unavailable mobile group never falls through to ground
	}
	if (player.spawnConfirmationRequired && !withSquad && !mobile
		&& (player.spawnChoice == kSpawnOnLeader || player.spawnChoice == kSpawnOnBeacon || player.spawnChoice == kSpawnInVehicle)) {
		player.spawnRequested = false;
		return nullptr;
	}
	if ((!withSquad && !mobile && choices.empty()) || !soldier) {
		return nullptr;
	}
	const world::Object* at = withSquad || mobile ? squadAt : choices[m_spawnRandom.next() % choices.size()];
	// Where on the point (0x005b2200): scattered round it with
	// setScatterSpawnPositions, else at its position plus its offset (the
	// soldier's origin). The squad's spot is its own (spawnAtSquad).
	const SpawnPointFlags pointFlags = mobile ? SpawnPointFlags::of(*mobile)
		: !withSquad && at->objectTemplate() ? SpawnPointFlags::of(*at->objectTemplate())
											 : SpawnPointFlags {};
	const physics::Vec3 pointAt = mobile ? mobileAt : physics::Vec3 {at->position().x, at->position().y, at->position().z};
	world::Vec3 where;
	float facing = 0;
	if (withSquad) {
		where = {squadPosition.x, squadPosition.y, squadPosition.z};
		facing = squadYaw;
	} else {
		facing = at->rotation().x;
		physics::Vec3 feet = pointAt + pointFlags.offset - physics::Vec3 {0, 1.0f, 0};
		bool prone = false;
		if (pointFlags.scatter && !mobile && scatterFrom(pointAt, facing, pointAt, at->id(), feet, facing, &prone, player.ai)) {
			player.spawnedProne = prone;
		}
		where = {feet.x, feet.y, feet.z};
	}
	world::Object* created = m_objects.create(soldier, where, {facing, 0, 0});
	if (!created) {
		return nullptr;
	}
	created->setTeam(team);
	// A fresh soldier: what the previous one had goes with it.
	const int id = player.id;
	const std::string name = player.name;
	const bool ai = player.ai;
	const int kills = player.kills, deaths = player.deaths, teamKills = player.teamKills;
	const int fired = player.roundsFired, hits = player.roundsHit;
	const bool confirmationRequired = player.spawnConfirmationRequired;
	const int spawnChoice = player.spawnChoice;
	const int spawnGroupChoice = player.spawnGroupChoice;
	const uint32_t spawnVehicle = player.spawnVehicle;
	const uint32_t spawnTitan = player.spawnTitan;
	const bool spawnedProne = player.spawnedProne;
	const std::string kitName = player.kitTemplate, soldierName = player.soldierTemplate;
	const std::vector<std::string> unlocked = player.unlocked;
	const std::vector<std::string> owned = player.owned;
	const int squad = player.squad;
	const bool squadLeader = player.squadLeader;
	const uint64_t squadJoinedAt = player.squadJoinedAt;
	const bool allUnlocked = player.allUnlocked;
	const bool unlockChosen = player.unlockChosen;
	const int dogtagCount = player.dogtagCount;
	player = Player();
	player.dogtagCount = dogtagCount;
	player.id = id;
	player.name = name;
	player.ai = ai;
	player.kills = kills;
	player.deaths = deaths;
	player.teamKills = teamKills;
	player.roundsFired = fired;
	player.roundsHit = hits;
	player.spawnConfirmationRequired = confirmationRequired;
	player.spawnChoice = spawnChoice;
	player.spawnGroupChoice = spawnGroupChoice;
	player.spawnVehicle = spawnVehicle;
	player.spawnTitan = spawnTitan;
	player.spawnedProne = spawnedProne;
	player.kitTemplate = kitName;
	player.soldierTemplate = soldierName;
	player.unlocked = unlocked;
	player.owned = owned;
	player.squad = squad;
	player.squadLeader = squadLeader;
	player.squadJoinedAt = squadJoinedAt;
	player.allUnlocked = allUnlocked;
	player.unlockChosen = unlockChosen;
	player.alive = true;
	player.object = created->id();
	player.lastSoldier = player.object;
	player.team = team;
	// The physics origin is a metre above the feet (the soldier collision
	// mesh's lowest point is at -1); the mesh's origin is at the feet.
	player.body.position = {where.x, where.y + 1.0f, where.z};
	player.body.yawDegrees = facing;
	player.body.collisionGroups = static_cast<uint32_t>(integer(*soldier, "collisionGroups", 0));
	player.control.reset();
	if (player.spawnedProne && !player.ai) { // bots ask their pose held, not by a toggle
		player.control.holdProne();
	}
	player.body.world = &m_collision;
	// The kit's rifle (EU_Assault / Pac_Assault) and what else it carries.
	fillKit(player, kitTemplate, primary);
	// The friction until the first contact (the response's +0xd4, 1 from its
	// constructor, 0x006c1ca0) and at each contact the
	// pair's of the soldier mesh's Human_body and what it touches.
	player.body.friction = 1;
	if (m_materials) {
		player.body.frictionOf = [this](uint32_t own, uint32_t other) { return m_materials->friction(own, other); };
	}
	if (m_loadAnimationSystem) {
		const auto system = [this](const world::ObjectTemplate* t) -> const anim::AnimationSystemTemplate* {
			if (!t) {
				return nullptr;
			}
			const auto it = t->settings().find("animationSystem3P");
			return it != t->settings().end() ? m_loadAnimationSystem(it->second) : nullptr;
		};
		const auto skeletonPath = soldier->settings().find("skeleton3P");
		if (skeletonPath != soldier->settings().end()) {
			player.skeleton = m_animationSystems->skeleton(skeletonPath->second);
		}
		if (player.skeleton) {
			for (int part = 1; part <= 16; ++part) {
				player.weaponNodes.push_back(player.skeleton->find("mesh" + std::to_string(part)));
			}
		}
		if (const anim::AnimationSystemTemplate* body = system(soldier)) {
			player.bodyAnimation = std::make_unique<anim::AnimationState>(*m_animationSystems, *body);
		}
		if (const anim::AnimationSystemTemplate* weapon = system(primary)) {
			player.weaponAnimation = std::make_unique<anim::AnimationState>(*m_animationSystems, *weapon);
		}
	}
	// Hit capsules: "bone material offset radius length" per bone.
	if (player.skeleton) {
		for (int index = 0;; ++index) {
			const auto it = soldier->settings().find("skeletonCollisionBone." + std::to_string(index));
			if (it == soldier->settings().end()) {
				break;
			}
			char bone[64] = {};
			unsigned material = 0;
			HitBone hitBone {};
			if (std::sscanf(it->second.c_str(), "%63s %u %f/%f/%f %f %f", bone, &material, &hitBone.offset.x,
					&hitBone.offset.y, &hitBone.offset.z, &hitBone.radius, &hitBone.length)
				== 7) {
				hitBone.node = player.skeleton->find(bone);
				hitBone.material = material;
				player.hitBones.push_back(hitBone);
			}
		}
	}
	player.lastYaw = player.body.yawDegrees;
	// The kit (an object of its own, as in the original; what the scripts'
	// player.getKit() returns), picked up as the soldier appears.
	if (world::ObjectTemplate* kit = kitTemplate) {
		if (world::Object* worn = m_objects.create(kit, created->position(), created->rotation())) {
			player.kitObject = worn->id();
		}
	}
	// A fresh kit's battery is empty (kit +0x1bc, 0 from 0x00562a80),
	// taken by the soldier as it picks the kit up (0x0058b680).
	if (player.kitObject) {
		player.battery = 0;
	}
	if (squadEnterVehicle) {
		// The free seat was selected before creating the soldier. Seat it before
		// any PickupKit / PlayerSpawn callback can occupy the vehicle or force a
		// ground fallback after the squad spawn point accepted the spawn.
		if (Body* body = findBody(squadEnterVehicle)) {
			seatPlayer(player, *body, squadEnterSeat);
			created->setHidden(true);
		}
	}
	if (player.kitObject) {
		raise("PickupKit", {ScriptValue::player(player.id), ScriptValue::object(player.kitObject)});
	}
	raise("PlayerSpawn", {ScriptValue::player(player.id), ScriptValue::object(created->id())});
	// The rifle in the soldier's hands, drawn by its skeleton's mesh nodes.
	if (world::ObjectTemplate* rifle = m_templates.find(player.weaponTemplate)) {
		if (world::Object* held = m_objects.create(rifle, created->position(), created->rotation())) {
			player.weaponObject = held->id();
		}
	}
	if (squadEnterVehicle) {
		raise("EnterVehicle", {ScriptValue::player(player.id), ScriptValue::object(squadEnterVehicle)});
	}
	// setEnterOnSpawn (a human, 5 m) / setAIEnterOnSpawn (15 m): straight
	// into the nearest free seat of a vehicle of the team near the point
	// (0x005a98e0, which the point's test 0x005b24f0 also asks: no such
	// vehicle, no spawn there). The spawn's seating (0x005b18e0: the
	// point's slot 0x20, enterOnSpawn, else the template's +0x8a,
	// aiEnterOnSpawn, for an AI only) searches 5 m for a human at an
	// enterOnSpawn point and 15 m for a bot at either kind; a human at an
	// aiEnterOnSpawn-only point stands.
	if (!squadEnterVehicle && !withSquad && (pointFlags.enterOnSpawn || (player.ai && pointFlags.aiEnterOnSpawn))) {
		enterOnSpawn(player, *created, pointAt, player.ai ? 15.0f : 5.0f, mobile ? at->id() : 0);
	}
	// A beacon's pod (0x004bef90: the spawn point's slot 0x58, its vehicle
	// by the template slot 0x60 names): made at the soldier's spot with
	// its rotation, the soldier seated in it (game server slot 0xa8, seat
	// 0); eu_pod_drop's copySoldierRotationOnEnter keeps the soldier's
	// heading. The pod then drops as a fired one does, without a push.
	// The pod's PlayerControlObject then takes the spawn point template's
	// disablePodControls (+0x95, 1 by default: ctor 0x00635590; executor
	// 0x00552a2b) through its slot 0x178 (0x0059d2a0: the interface's
	// +0x2c0, the object's +0x444), which the input filter (0x005ca2e0)
	// reads: on, the pod's inputs 0..3 (steering, pitch, roll, throttle)
	// are zeroed, so a beacon's pod drops unsteered. The beacon's spawn
	// point is its SpawnPoint child (none of the shipped ones sets it).
	if (withSquad && !squadPod.empty() && startPod(player, squadPod, player.body.position, {}, 0, facing)) {
		bool off = true;
		if (const world::ObjectTemplate* beacon = at && at->objectTemplate() ? at->objectTemplate() : nullptr) {
			for (const world::ChildTemplate& child : beacon->children()) {
				const world::ObjectTemplate* c = m_templates.find(child.name);
				if (c && sameName(c->typeName(), "SpawnPoint")) {
					off = integer(*c, "disablePodControls", 1) != 0;
					break;
				}
			}
		}
		m_pods.back().controlsOff = off;
	}
	return created;
}

// A spawn point's test for a player (0x005b24f0, the point's vtable
// 0x00969008 slot 7, which the spawn manager asks of each point,
// 0x00634fc0): not a human's when onlyForAI, not a bot's when
// onlyForHuman; with enterOnSpawn, only with a vehicle to enter near it;
// otherwise, unless it scatters or allows spawning close to vehicles, not
// while a living soldier or a vehicle is within a metre of it. Its
// template's +0x8c height test is off: the constructor (0x00635590) sets
// -1 and no console command sets it (the interface's setter, slot 0x58,
// has no executor; the writer 0x00635810 prints no such line). The
// parent armour test is spawnParentArmourHolds, run for the mobile
// points (their vehicle); the rewrite's objects keep no parent chain for
// the other points (a Titan's are carried by Titans.cpp).
bool GameWorld::spawnPointUsable(const world::Object& point, const Player& player, bool spotClear) const
{
	const world::ObjectTemplate* t = point.objectTemplate();
	if (!t) {
		return false;
	}
	const SpawnPointFlags f = SpawnPointFlags::of(*t);
	if (player.ai ? f.onlyForHuman : f.onlyForAI) {
		return false;
	}
	const physics::Vec3 at {point.position().x, point.position().y, point.position().z};
	if (f.enterOnSpawn || (player.ai && f.aiEnterOnSpawn)) {
		int seat = -1;
		return spawnSeat(player.team, at, player.ai ? 15.0f : 5.0f, 0, seat) != nullptr; // 0x005b26c9: a free seat
	}
	if (f.scatter || f.allowCloseToVehicle || !spotClear) {
		return true;
	}
	for (const auto& other : m_players) {
		if (other && other->alive && !other->vehicle
			&& physics::lengthSquared(other->body.position - at - physics::Vec3 {0, 1, 0}) < 1) {
			return false;
		}
	}
	// The first PlayerControlObject met decides (0x005b24f0): usable
	// unless its disableCloseSpawnPoints (template +0x34c, 1 by default;
	// the Titans and the AA and ground cannons set 0).
	for (const Body& body : m_bodies) {
		if (body.vehicle) {
			const float reach = 1 + body.objectRadius;
			if (physics::lengthSquared(body.body.position - at) < reach * reach) {
				const world::Object* vehicle = m_objects.find(body.object);
				const world::ObjectTemplate* vt = vehicle ? vehicle->objectTemplate() : nullptr;
				return vt && number(*vt, "disableCloseSpawnPoints", 1) == 0;
			}
		}
	}
	return true;
}

// Seats a fresh soldier in the nearest free seat of a team vehicle whose
// entry lies within `radius` of the spawn point (0x005a98e0 with the
// EntryComp objects, class 0x9477; `only`: that vehicle alone).
bool GameWorld::enterOnSpawn(Player& player, world::Object& soldier, const physics::Vec3& from, float radius, uint32_t only)
{
	int freeSeat = -1;
	Body* nearest = const_cast<Body*>(spawnSeat(player.team, from, radius, only, freeSeat));
	if (!nearest) {
		return false;
	}
	seatPlayer(player, *nearest, freeSeat);
	soldier.setHidden(true);
	raise("EnterVehicle", {ScriptValue::player(player.id), ScriptValue::object(nearest->object)});
	return true;
}

// The vehicle and seat enterOnSpawn takes: 0x005a98e0 passes over a vehicle
// with no free seat (its seats' slot 0x18 at 0x005a9ce9), so a full one is
// no spawn (the point's test 0x005b24f0 asks it too).
const GameWorld::Body* GameWorld::spawnSeat(int team, const physics::Vec3& from, float radius, uint32_t only, int& freeSeat) const
{
	GameWorld& self = const_cast<GameWorld&>(*this); // the layouts' cache
	const Body* nearest = nullptr;
	freeSeat = -1;
	float best = radius * radius;
	for (const Body& body : m_bodies) {
		const world::Object* object = body.vehicle ? m_objects.find(body.object) : nullptr;
		if (!object || !object->objectTemplate() || object->destroyed() || (only && body.object != only)
			|| !mayEnter(body, team)) {
			continue;
		}
		const VehicleLayout& layout = self.vehicleLayout(*object->objectTemplate());
		int seat = -1;
		for (size_t i = 0; i < layout.seats.size() && seat < 0; ++i) {
			if (i >= body.occupants.size() || body.occupants[i] < 0) {
				seat = static_cast<int>(i);
			}
		}
		if (seat < 0) {
			continue;
		}
		for (const VehicleLayout::Entry& entry : layout.entries) {
			const physics::Vec3 at = body.body.position + body.body.rotation.transform(entry.position);
			const float d = physics::lengthSquared(at - from);
			if (d <= best || (only && !nearest)) {
				best = d;
				nearest = &body;
				freeSeat = seat;
			}
		}
	}
	return nearest;
}

void GameWorld::setSpawnVehicle(int id, uint32_t vehicle)
{
	if (Player* player = findPlayer(id)) {
		player->spawnChoice = kSpawnInVehicle;
		player->spawnGroupChoice = -1;
		player->spawnVehicle = vehicle;
	}
}

void GameWorld::setSpawnTitan(int id, uint32_t titan)
{
	if (Player* player = findPlayer(id)) {
		player->spawnChoice = kSpawnOnTitan;
		player->spawnGroupChoice = -1;
		player->spawnTitan = titan;
	}
}

// The PlayerControlObject's team (slot 0x9c, 0x005c9500): the root's
// seats in order, the first with a player gives that player's team (slot
// 0xf8); none, the default team (+0xd0: the spawner's with teamOnVehicle,
// else 0). Entering an empty neutral APC makes it the soldier's team's
// (its SpawnPoint then a mobile spawn of that team), leaving it empty
// gives it back its own. (The server's branch of 0x005c9500 returns +0xcc,
// set by setTeam 0x005cc320: by the spawners, 0x005ae490, and a
// parachute's entering, 0x005cfaf0; the rewrite keeps the one team every
// side reads.) Titans keep theirs. After an exit (0x005c95b0) the
// left seat's dontClearTeamOnExit (+0x34f) keeps an emptied vehicle's
// team as it was.
int GameWorld::vehicleOccupantTeam(const Body& body) const
{
	for (const int id : body.occupants) {
		if (const Player* p = id >= 0 ? findPlayer(id) : nullptr; p && p->present) {
			return p->team;
		}
	}
	return -1;
}

void GameWorld::stepVehicleTeams()
{
	for (Body& body : m_bodies) {
		if (!body.vehicle) {
			continue;
		}
		world::Object* object = m_objects.find(body.object);
		if (!object) {
			continue;
		}
		int team = vehicleOccupantTeam(body);
		if (team >= 0) {
			if (body.defaultTeam < 0) {
				body.defaultTeam = object->team();
			}
		} else {
			if (body.defaultTeam < 0) {
				continue; // empty: its own (whatever sets it, the spawners)
			}
			if (body.dontClearTeam) {
				continue; // dontClearTeamOnExit: it keeps the last sitter's team
			}
			team = body.defaultTeam;
			body.defaultTeam = -1;
		}
		if (object->team() != team) {
			object->setTeam(team);
		}
	}
}

// A mobile spawn point (its spawn group 0xc0 and on, slot 0x30) is
// usable only while its player's team holds a control point: the point's
// test (0x005b24f0) walks the game logic's control points (slot 0x180)
// for one whose team (its object's +0x184 slot 0x1c) is the player's,
// none refusing it (the flag *0x00a6b0c4 it also asks is never written).
bool GameWorld::teamHoldsControlPoint(int team) const
{
	return std::any_of(m_controlPoints.begin(), m_controlPoints.end(), [team](const ControlPoint& cp) { return cp.team == team; });
}

// The point's parent test (0x005b24f0): the nearest object up its tree
// with an armour decides; its armour wrecked (slot 0x60, 0x00651c20: hit
// points at or under 0) or under its criticalDamage (slot 0x5c,
// 0x00655fc0: +0x16, set while the hit points are below the template's
// +0x150) refuses the point. A mobile point's is its vehicle's.
bool GameWorld::spawnParentArmourHolds(const world::Object& vehicle) const
{
	const float left = hitPoints(vehicle.id());
	if (left <= 0) {
		return false;
	}
	const world::ObjectTemplate* t = vehicle.objectTemplate();
	return !t || left >= number(*t, "armor.criticalDamage", 0);
}

std::vector<uint32_t> GameWorld::spawnVehicles(int team) const
{
	std::vector<uint32_t> found;
	if (!teamHoldsControlPoint(team)) {
		return found; // 0x005b24f0: no control point of the team, no mobile spawn
	}
	for (const Body& body : m_bodies) {
		const world::Object* object = body.vehicle ? m_objects.find(body.object) : nullptr;
		physics::Vec3 offset;
		if (object && object->objectTemplate() && !object->destroyed() && object->team() == team
			&& spawnParentArmourHolds(*object) && spawnPointChild(m_templates, *object->objectTemplate(), offset)) {
			found.push_back(body.object);
		}
	}
	return found;
}

// What a kit carries, by slot, with its primary in hand (a new kit: the
// spawn's, or a revive's that finds none on the ground).
void GameWorld::fillKit(Player& player, world::ObjectTemplate* kitTemplate, world::ObjectTemplate* primary)
{
	player.carried.clear();
	player.inHand = -1;
	player.extraAmmo.clear();
	player.materialDamageMods.clear();
	player.scopeStabilizer = false;
	player.zoomUpgrade = false;
	player.hudRevealTime = 3;
	player.hudShowCloaked = false;
	player.sprintRechargeModifier = player.sprintUseModifier = player.beaconSpawnTimeMod = 1;
	player.overheatMods.clear();
	// The kit's add-item (0x00589510): an item goes to its itemIndex; if
	// that slot is held, to its altItemIndex (the GenericFireArm template's
	// +0x2e4, -1 by default; the firearm's override +0x60, read by slot
	// 0x19c) when above 0 and free; otherwise it isn't added.
	const auto place = [&player](const world::ObjectTemplate& item, int slot) {
		const auto held = [&player](int s) {
			return std::any_of(player.carried.begin(), player.carried.end(), [s](const Player::Carried& c) { return c.slot == s; });
		};
		if (!held(slot)) {
			player.carried.push_back({item.name(), slot, nullptr});
			return true;
		}
		const int alt = integer(item, "altItemIndex", -1);
		if (alt > 0 && !held(alt)) {
			player.carried.push_back({item.name(), alt, nullptr});
			return true;
		}
		return false;
	};
	// What the kit carries, by slot. The original's kit object prepares
	// this when it is made (Kit vtable 0x00963c78 slot 7, 0x00571220): its
	// children hidden, each with its ItemContainer (an unlock's items, the
	// containers' children of interface 0xc4b3) in a list by template
	// (+0x19c), each container with the kit items its replaceItem names
	// (the map +0x1ac, matched without case, 0x0065b980), and a hidden
	// "recycle bin" ItemContainer (+0x1b8, found or made by name) where the
	// replaced items wait; then the build (0x00570ab0) below, from the
	// templates directly.
	if (kitTemplate) {
		for (const world::ChildTemplate& child : kitTemplate->children()) {
			const world::ObjectTemplate* item = m_templates.find(child.name);
			const int slot = item && item->typeName() == "GenericFireArm" ? integer(*item, "itemIndex", 0) : 0;
			if (slot > 0 && place(*item, slot)) {
				if (item == primary) {
					player.inHand = static_cast<int>(player.carried.size()) - 1;
				}
			}
		}
		// Unlocked items, in free slots.
		for (const world::ChildTemplate& child : kitTemplate->children()) {
			const world::ObjectTemplate* container = m_templates.find(child.name);
			// A dog-tag replacement (isDogtagReplacement, +0x2e2: the knife
			// unlock) is applied for 50 dog tags (0x00570ab0), unlocked or not.
			const bool dogtags = container && container->typeName() == "ItemContainer"
				&& integer(*container, "isDogtagReplacement", 0) != 0 && player.dogtagCount >= 50;
			if (!container || container->typeName() != "ItemContainer") {
				continue;
			}
			// The kit build (0x00570ab0): a container applies when chosen
			// (the SelectKit mask, kit[0x70 + branch]); with
			// replaceWithoutEquip (+0x2e0) when owned (player slot 0x2a8);
			// with isFirearmReplacement (+0x2c0) when its firearmReplacement
			// (+0x2c4) and its first replaceItem are both the player's
			// (0x0056dc10: a base item, or its container chosen); the retail
			// replacement (+0x2e1) needs the online stats' flag (+0x403),
			// never set offline.
			const auto chosen = [&player](const std::string& name) {
				return std::find(player.unlocked.begin(), player.unlocked.end(), name) != player.unlocked.end();
			};
			const auto owned = [this, &player, &chosen](const std::string& name) {
				return chosen(name) || ownsKitUnlock(player.id, name);
			};
			const auto available = [&](const std::string& item) {
				for (const world::ChildTemplate& base : kitTemplate->children()) {
					if (sameName(base.name, item)) {
						return true;
					}
					const world::ObjectTemplate* other = m_templates.find(base.name);
					if (other && other->typeName() == "ItemContainer") {
						for (const world::ChildTemplate& inner : other->children()) {
							if (sameName(inner.name, item)) {
								return chosen(other->name());
							}
						}
					}
				}
				return false;
			};
			// --unlock-all with nothing chosen applies every container, but not
			// a firearm replacement: that one keeps the retail rule below (its
			// rifle and the item it replaces are the player's, base or chosen),
			// else every swap applied at once and the last one won.
			const bool firearmReplacement = integer(*container, "isFirearmReplacement", 0) != 0;
			bool applies = (player.allUnlocked && !player.unlockChosen && !firearmReplacement) || dogtags || chosen(container->name());
			if (!applies && integer(*container, "replaceWithoutEquip", 0) != 0) {
				applies = owned(container->name());
			}
			if (!applies && firearmReplacement) {
				const auto replacement = container->settings().find("firearmReplacement");
				const auto list = container->settings().find("replaceItem.list");
				if (replacement != container->settings().end() && list != container->settings().end()) {
					const std::string first = list->second.substr(0, list->second.find(';'));
					applies = available(replacement->second) && !first.empty() && available(first);
				}
			}
			// The kit build's last pass (0x00570ab0 after the items) applies
			// the Ability component (0x005706b0) of each container the
			// player owns (slot 0x2a8, 0x00597760: the owned masks +0x2b4),
			// chosen or not.
			const bool abilityOwned = player.allUnlocked || owned(container->name());
			if (!applies && !abilityOwned) {
				continue;
			}
			if (abilityOwned) {
				// An unlock's Ability component: its increasedRepairAbility
				// goes to the player when above 0 (0x005706b0), the last one
				// taken winning.
				if (const float modifier = number(*container, "ability.increasedRepairAbility", 0); modifier > 0) {
					player.abilityModifier = modifier;
				}
				// The scope stabilizer (the gun sway's steadying, 0x005e0da0).
				if (integer(*container, "ability.hasScopeStabilizerAbility", 0) != 0) {
					player.scopeStabilizer = true;
				}
				if (integer(*container, "ability.hasZoomUpgradeAbility", 0) != 0) {
					player.zoomUpgrade = true; // 0x005706b0: once set it stays
				}
				// The squad reports' reading (0x005706b0: +0xc when not 3, +0x12
				// when set).
				if (const int reveal = integer(*container, "ability.networkableHudRevealTime", 3); reveal != 3) {
					player.hudRevealTime = reveal;
				}
				if (integer(*container, "ability.networkableHudShowCloaked", 0) != 0) {
					player.hudShowCloaked = true;
				}
				if (integer(*container, "ability.networkableHudShowKit", 0) != 0) {
					player.hudShowKit = true; // +0x10 (0x005708a7)
				}
				if (integer(*container, "ability.networkableHudShowVehicle", 0) != 0) {
					player.hudShowVehicle = true; // +0x11 (0x005708b1)
				}
				// The sprint and beacon modifiers (template +0x5c / +0x60 / +0x64,
				// setters 0x0054e02d / 0x0054e27f / 0x0054e156 through slots 0xb4
				// / 0xc4 / 0xbc), each that isn't 1 (0x005706b0).
				for (const auto& [name, kept] : {std::pair<const char*, float*> {"ability.sprintRechargeModifier",
													 &player.sprintRechargeModifier},
						 {"ability.sprintUseModifier", &player.sprintUseModifier},
						 {"ability.beaconSpawnTimeMod", &player.beaconSpawnTimeMod}}) {
					if (const float modifier = number(*container, name, 1); modifier != 1) {
						*kept = modifier;
					}
				}
				// ability.setOverheatMod's pairs, appended (0x005706b0's +0x24 list).
				if (const auto mods = container->settings().find("ability.setOverheatMod.list");
					mods != container->settings().end()) {
					std::stringstream list(mods->second);
					for (std::string entry; std::getline(list, entry, ';');) {
						char weapon[128] = {};
						float mod = 1;
						if (std::sscanf(entry.c_str(), "%127s %f", weapon, &mod) == 2) {
							player.overheatMods[weapon] = mod;
						}
					}
				}
				// Damage taken by projectile material, and extra ammunition.
				if (const auto mods = container->settings().find("ability.setMaterialDamageMod.list");
					mods != container->settings().end()) {
					std::stringstream list(mods->second);
					for (std::string entry; std::getline(list, entry, ';');) {
						unsigned material = 0;
						float mod = 1;
						if (std::sscanf(entry.c_str(), "%u %f", &material, &mod) == 2) {
							player.materialDamageMods[material] = mod;
						}
					}
				}
				if (const auto extra = container->settings().find("ability.addExtraAmmoItem.list");
					extra != container->settings().end()) {
					std::stringstream list(extra->second);
					for (std::string entry; std::getline(list, entry, ';');) {
						char item[128] = {};
						int rounds = 0, mags = 0;
						if (std::sscanf(entry.c_str(), "%127s %d %d", item, &rounds, &mags) == 3) {
							auto& [m, r] = player.extraAmmo[item];
							m = std::max(m, mags);
							r = std::max(r, rounds);
						}
					}
				}
			}
			if (!applies) {
				continue;
			}
			// replaceItem (the container's list +0x2b4, 0x005bdd80): a chosen
			// unlock's item takes the place of the kit items it names (the
			// customise screen's equipped unlocks; not every unlock of `all`).
			std::vector<std::string> replaces;
			if (const auto list = container->settings().find("replaceItem.list");
				list != container->settings().end() && ((!player.allUnlocked || player.unlockChosen) || integer(*container, "isFirearmReplacement", 0) != 0)) {
				std::stringstream names(list->second);
				for (std::string name; std::getline(names, name, ';');) {
					if (!name.empty()) {
						replaces.push_back(name);
					}
				}
			}
			for (const world::ChildTemplate& inner : container->children()) {
				const world::ObjectTemplate* item = m_templates.find(inner.name);
				const int slot = item && item->typeName() == "GenericFireArm" ? integer(*item, "itemIndex", 0) : 0;
				if (slot <= 0) {
					continue;
				}
				const auto replaced = std::find_if(player.carried.begin(), player.carried.end(), [&](const Player::Carried& c) {
					return std::any_of(replaces.begin(), replaces.end(), [&c](const std::string& r) { return sameName(r, c.name); });
				});
				if (replaced != player.carried.end()) {
					if (primary && sameName(replaced->name, primary->name())) {
						primary = m_templates.find(item->name()); // the new item is the one in hand
					}
					// The replaced item leaves its slot and the new one goes through the
					// add-item rule (0x00589510): its itemIndex, else its altItemIndex
					// (a rocket at 6 under the defibrillator's 5 stays at 6).
					const int freed = replaced->slot;
					player.carried.erase(replaced);
					if (!place(*item, slot)) {
						player.carried.push_back({item->name(), freed, nullptr});
					}
					continue;
				}
				place(*item, slot);
			}
		}
		std::stable_sort(player.carried.begin(), player.carried.end(),
			[](const Player::Carried& a, const Player::Carried& b) { return a.slot < b.slot; });
		for (size_t i = 0; i < player.carried.size(); ++i) {
			if (primary && player.carried[i].name == primary->name()) {
				player.inHand = static_cast<int>(i);
			}
		}
	}
	// Retail's kit build also merges abilities from its carried objects
	// (0x00571022..0x00571062 -> 0x005706b0), not only unlock containers.
	// Inspect the final inventory so replaced or unselected weapons cannot
	// grant abilities. fillKit resets these flags when a different kit is built.
	for (const Player::Carried& carried : player.carried) {
		if (const auto* item = m_templates.find(carried.name)) {
			player.zoomUpgrade |= integer(*item, "ability.hasZoomUpgradeAbility", 0) != 0;
			player.scopeStabilizer |= integer(*item, "ability.hasScopeStabilizerAbility", 0) != 0;
		}
	}
	if (world::ObjectTemplate* rifle = primary) {
		player.weaponTemplate = rifle->name();
		const FireArmSettings settings = withExtraAmmo(player, *rifle);
		player.projectile = projectileFor(settings.projectileTemplate);
		player.weapon = std::make_unique<FireArm>(settings);
		player.weapon->setBattery(std::max(0.0f, player.battery));
		player.weapon->enable(true); // the spawn draws it (0x005c47d0)
		weaponTraits(player, *rifle);
	}
}

// A soldier's death: the scripts hear PlayerKilled (victim, attacker,
// weapon, assists, the victim's soldier) and PlayerDeath (victim, soldier);
// the kit and the weapon go, the body lies as a ragdoll while man down,
// and the player waits the spawn time.
void GameWorld::kill(Player& victim, Player* attacker, uint32_t weapon)
{
	if (!victim.alive) {
		return;
	}
	const uint32_t soldier = victim.object;
	if (attacker == &victim) {
		attacker = nullptr;
	}
	++victim.deaths;
	victim.diedAt = m_time;
	victim.killer = attacker ? attacker->id : -1;
	// Death is the Soldier template's generated Death sound event. Queue it
	// at the kill transition (not at PlayerDeath, which can be delayed by the
	// revive window) while the soldier object and its position still exist.
	if (const world::Object* body = m_objects.find(soldier)) {
		const world::ObjectTemplate* t = body->objectTemplate();
		if (!t && !victim.soldierTemplate.empty()) {
			t = m_templates.find(victim.soldierTemplate);
		}
		if (t) {
			const world::Vec3& at = body->position();
			m_sounds.push_back({"S_" + t->name() + "_Death", {at.x, at.y, at.z}});
		}
	}
	if (attacker) {
		if (attacker->team == victim.team) {
			++attacker->teamKills;
		} else {
			++attacker->kills;
		}
		if (!weapon) {
			weapon = attacker->weaponObject;
		}
		attacker->killWeapon = m_damageWeapon;
	}
	raise("PlayerKilled", {ScriptValue::player(victim.id),
							  attacker ? ScriptValue::player(attacker->id) : ScriptValue::none(),
							  weapon ? ScriptValue::object(weapon) : ScriptValue::none(), ScriptValue::makeList({}),
							  ScriptValue::object(soldier)});
	// Killed in a seat of a vehicle that still stands (the seat's "occupant
	// died" exit, interface 0xc4c5 slot 10 -> 0x005cea00 with died = 1):
	// the seat's animation system plays its "die" trigger (0x008b9790; the
	// bundle fades in over 0.4 s and holds its last frame), the soldier
	// keeps it as its dead seat (+0x244, 0x005c7790) and is posed by it
	// from then on (0x005ef250): the body stays slumped there, no ragdoll.
	// A seat without one throws the body out at the seat's exit (as a
	// living soldier leaves) as a ragdoll pushed along its forward by
	// rd_dieInVehicleForce (100, 0x005f0f50 with +0x2eb); the body then
	// outlives the player's death (PlayerDeath at once: no man down in a
	// vehicle) as a corpse (stepCorpses). In a vehicle that is destroyed,
	// the occupants die and are deleted (0x005cacf0): gone at once.
	bool slumped = false, thrown = false, deleted = false;
	if (victim.vehicle) {
		deleted = true;
		if (Body* body = findBody(victim.vehicle);
			body && victim.seat >= 0 && static_cast<size_t>(victim.seat) < body->occupants.size()) {
			const int seat = victim.seat;
			body->occupants[static_cast<size_t>(seat)] = -1;
			if (seat == 0 && body->vehicle) {
				body->vehicle->setInput({});
			}
			if (body->wreckTime >= 0) {
				// Deleted with the vehicle; an exit like any other for its team (0x005c97af).
				const world::Object* wreck = m_objects.find(body->object);
				if (wreck && wreck->objectTemplate()) {
					const VehicleLayout& layout = vehicleLayout(*wreck->objectTemplate());
					body->dontClearTeam = static_cast<size_t>(seat) < layout.seats.size()
						&& layout.seats[static_cast<size_t>(seat)].dontClearTeamOnExit;
				}
			} else if (ridingPod(victim.id)) {
				// A pod's rider is hidden (flag 1, set on entering a seat with
				// no seat parent, 0x005ce178), so the died exit does nothing
				// (0x005cef07): he stays in the pod, its occupant, until the
				// pod's timer event 0x21 throws him out (throwSeatCorpse).
				SeatCorpse corpse;
				corpse.object = soldier;
				corpse.vehicle = victim.vehicle;
				corpse.seat = victim.seat;
				corpse.player = victim.id;
				corpse.skeleton = victim.skeleton;
				if (victim.skeleton) {
					// Not posed while hidden (poseSeated): the skeleton's setup pose.
					corpse.pose = anim::setupPose(*victim.skeleton);
					corpse.worldPose = anim::worldMatrices(*victim.skeleton, corpse.pose);
				}
				corpse.diedAt = victim.diedAt;
				m_seatCorpses.push_back(std::move(corpse));
				slumped = true;
				deleted = false;
			} else if (victim.seatAnimation && victim.skeleton && victim.seatAnimation->play("die")) {
				SeatCorpse corpse;
				corpse.object = soldier;
				corpse.vehicle = victim.vehicle;
				corpse.seat = victim.seat;
				corpse.player = victim.id;
				corpse.animation = std::move(victim.seatAnimation);
				corpse.skeleton = victim.skeleton;
				corpse.pose = victim.pose;
				corpse.worldPose = victim.worldPose;
				corpse.diedAt = victim.diedAt;
				if (const world::Object* o = m_objects.find(soldier); o && o->objectTemplate()) {
					corpse.stayAsWreck = number(*o->objectTemplate(), "armor.timeToStayAsWreck", 20);
					corpse.afterDestroyed = number(*o->objectTemplate(), "armor.timeToStayAfterDestroyed", 0);
				}
				m_seatCorpses.push_back(std::move(corpse));
				victim.seatAnimationPath.clear();
				slumped = true;
				deleted = false;
			} else if (world::Object* corpse = m_objects.find(soldier)) {
				// Out at the seat's exit, facing as the vehicle (enterOrLeaveVehicle's
				// placement), in the pose it had in the seat.
				physics::Vec3 exit {-2.5f, 0, 0};
				const world::Object* vehicleObject = m_objects.find(body->object);
				if (const world::ObjectTemplate* t = vehicleObject ? vehicleObject->objectTemplate() : nullptr) {
					const VehicleLayout& layout = vehicleLayout(*t);
					if (static_cast<size_t>(seat) < layout.seats.size() && layout.seats[static_cast<size_t>(seat)].hasExit) {
						exit = layout.seats[static_cast<size_t>(seat)].exit;
					} else if (const auto it = t->settings().find("altSoldierExitPosition"); it != t->settings().end()) {
						exit = parseVec3(it->second);
					}
				}
				physics::Vec3 at = body->body.position + body->body.rotation.transform(exit) + physics::Vec3 {0, 0.5f, 0};
				at.y = std::max(at.y, m_ground.height ? m_ground.height(at.x, at.z) + 1.0f : at.y);
				victim.body.position = at;
				victim.body.velocity = {};
				victim.body.yawDegrees = body->body.rotation.yawPitchRoll().x;
				corpse->setPosition({at.x, at.y - 1.0f, at.z});
				corpse->setRotation({victim.body.yawDegrees, 0, 0});
				corpse->setHidden(false);
				victim.seatAnimation.reset();
				victim.seatAnimationPath.clear();
				thrown = startRagDoll(victim, true);
				deleted = false;
			}
		}
	}
	const bool onFoot = !victim.vehicle;
	// Killed in a seat, whatever becomes of the body, the kit goes at once:
	// the died exit drops it (0x005cef04 -> 0x0058a590) before it lets the
	// soldier go, and with a parent still, event 0x1d takes it with no delay.
	// On foot it falls to the ground (finishDeath, Kits.cpp).
	if (!onFoot && victim.kitObject) {
		raise("DropKit", {ScriptValue::player(victim.id), ScriptValue::object(victim.kitObject)});
	}
	victim.alive = false;
	victim.spawnRequested = false;
	victim.aiAbilityTarget = 0; // revived, its AI names the target again (a new life starts from Player(): spawnSoldier)
	victim.vehicle = 0;
	victim.seat = -1;
	// The wait (0x004bb220: player slot 0x108 x sv.spawnTime x 30 ticks):
	// slot 0x108 (0x005913c0) is the squad leader's beaconSpawnTimeMod
	// (+0x360) when the chosen spawn (slot 0x18c) is the squad's beacon,
	// else 1.
	float spawnMod = 1;
	if (victim.spawnChoice == kSpawnOnBeacon && victim.squad > 0) {
		for (const auto& other : m_players) {
			if (other->squadLeader && other->team == victim.team && other->squad == victim.squad) {
				spawnMod = other->beaconSpawnTimeMod;
			}
		}
	}
	victim.respawnIn = m_spawnTime * spawnMod;
	for (const uint32_t object : {victim.weaponObject, onFoot ? 0u : victim.kitObject}) {
		if (object) {
			m_hitPoints.erase(object);
			m_effects.releaseAnchor(object);
			m_objects.remove(object);
		}
	}
	victim.weaponObject = 0;
	if (!onFoot) {
		victim.kitObject = 0;
	}
	// Man down (sv.manDownTime): the body lies where it fell and a medic
	// may revive it; killed in a vehicle, the soldier is gone at once.
	if (onFoot && m_manDownTime > 0 && !m_giveUp) {
		victim.manDown = true;
		victim.manDownLeft = m_manDownTime;
		if (world::Object* body = m_objects.find(soldier)) {
			body->setHidden(false);
			if (!startRagDoll(victim)) {
				// No skeleton or ragdoll script: lying on its back.
				body->setRotation({body->rotation().x, -90, 0});
				body->setPosition({body->position().x, body->position().y + 0.25f, body->position().z});
			}
		}
	} else {
		if (onFoot && !victim.ragDoll) {
			startRagDoll(victim); // without man down the body falls at once (0x005f0f50)
		}
		(void)thrown;
		finishDeath(victim, slumped ? BodyFate::Seat : deleted ? BodyFate::Remove : BodyFate::Corpse);
	}
}

bool GameWorld::bodyLanded(int player) const
{
	const Player* p = findPlayer(player);
	if (!p || !p->ragDoll) {
		return true;
	}
	const world::ObjectTemplate* t = p->soldierTemplate.empty() ? nullptr : m_templates.find(p->soldierTemplate);
	const float delay = t ? number(*t, "ragdollLandedDelay", 4) : 4.0f;
	return p->ragDoll->touched() && m_time > p->diedAt + delay;
}

uint32_t GameWorld::seatCorpse(uint32_t vehicle, int seat) const
{
	for (const SeatCorpse& corpse : m_seatCorpses) {
		if (corpse.vehicle == vehicle && corpse.seat == seat) {
			return corpse.object;
		}
	}
	return 0;
}

// The slumped bodies ride in their seats, posed by the seat's system
// (its root's still bundle under the die bundle). One goes when the
// vehicle is wrecked or gone or when someone takes the seat, else by its
// armour's countdown (0x00652380): a soldier with a parent skips the
// landed test, so timeToStayAsWreck after the death (or 60 s,
// *0x00a79388) it fades over timeToStayAfterDestroyed and goes
// (0x00651db0): the shipped soldiers' 6 and 1.
void GameWorld::stepSeatCorpses(float seconds)
{
	for (auto it = m_seatCorpses.begin(); it != m_seatCorpses.end();) {
		Body* body = findBody(it->vehicle);
		world::Object* soldier = m_objects.find(it->object);
		const world::Object* vehicleObject = body ? m_objects.find(body->object) : nullptr;
		const bool taken = body && static_cast<size_t>(it->seat) < body->occupants.size()
			&& body->occupants[static_cast<size_t>(it->seat)] >= 0;
		if (soldier && it->fadeFrom < 0 && (m_time > it->diedAt + it->stayAsWreck || m_time > it->diedAt + 60)) {
			it->fadeFrom = m_time;
		}
		if (soldier && it->fadeFrom >= 0 && it->afterDestroyed > 0) {
			const double left = it->fadeFrom + it->afterDestroyed - m_time;
			soldier->setFade(std::clamp(static_cast<float>(left / it->afterDestroyed), 0.0f, 1.0f));
		}
		const bool gone = it->fadeFrom >= 0 && it->afterDestroyed + it->fadeFrom - m_time <= 0;
		// A parachute or pod put out of the collision (its landing timer's
		// end, 0x005cff20) still has its occupant until its event 0x21.
		if (!body && soldier && !gone && m_objects.find(it->vehicle)) {
			++it;
			continue;
		}
		if (!body || !soldier || !vehicleObject || body->wreckTime >= 0 || taken || gone) {
			if (soldier) {
				m_objects.remove(it->object);
			}
			it = m_seatCorpses.erase(it);
			continue;
		}
		if (!it->animation) {
			// The pod's hidden rider goes with it.
			soldier->setPosition({body->body.position.x, body->body.position.y, body->body.position.z});
			++it;
			continue;
		}
		const VehicleLayout& layout = vehicleLayout(*vehicleObject->objectTemplate());
		if (static_cast<size_t>(it->seat) < layout.seats.size()) {
			const SeatLayout& seat = layout.seats[static_cast<size_t>(it->seat)];
			const physics::Mat3 rotation = physics::Mat3::fromYawPitchRoll(seat.rotation) * body->body.rotation;
			const physics::Vec3 at
				= body->body.position + body->body.rotation.transform(seat.position) + rotation.transform({0, -1, 0});
			soldier->setPosition({at.x, at.y, at.z});
			soldier->setRotation({rotation.yawPitchRoll().x, rotation.yawPitchRoll().y, rotation.yawPitchRoll().z});
		}
		it->animation->update({}, seconds);
		std::vector<bool> touched;
		it->animation->apply(*it->skeleton, it->pose, touched);
		it->worldPose = anim::worldMatrices(*it->skeleton, it->pose);
		++it;
	}
}

// The timer event 0x21 (0x005cff90) with the occupant (+0x1a4) still set,
// which only the died exit leaves so: the seat lets the body go (+0x280
// slot 0xf4), and it falls as a ragdoll, thrown (+0x2eb = 1, then
// 0x005f0a00: rd_dieInVehicleForce along its forward). 0x005f0a00 seeds
// it with the soldier node's velocity measured from its moves (+0x78, node
// slot 0x19c), or its own (+0x20) if far larger; the node is then given
// the vehicle's (0x005d003f). The port seeds it with the vehicle's
// velocity: the measured one of a body that moved with it, if slot 0x19c
// runs for an attached soldier (not traced; less likely for a pod's hidden
// rider, whose node is out of the manager). A player who is gone, or has a
// body again, leaves it to go with the vehicle.
void GameWorld::throwSeatCorpse(uint32_t vehicle, const physics::Vec3& velocity)
{
	const auto it = std::find_if(m_seatCorpses.begin(), m_seatCorpses.end(),
		[vehicle](const SeatCorpse& c) { return c.vehicle == vehicle; });
	if (it == m_seatCorpses.end()) {
		return;
	}
	Player* victim = findPlayer(it->player);
	world::Object* soldier = m_objects.find(it->object);
	if (!victim || victim->alive || victim->object || !soldier) {
		return;
	}
	victim->object = it->object;
	victim->skeleton = it->skeleton;
	victim->pose = std::move(it->pose);
	victim->worldPose = std::move(it->worldPose);
	m_seatCorpses.erase(it);
	victim->body.velocity = velocity;
	soldier->setHidden(false);
	if (startRagDoll(*victim, true)) {
		keepCorpse(*victim);
	} else {
		m_hitPoints.erase(victim->object);
		m_objects.remove(victim->object);
	}
	victim->ragDoll.reset();
	victim->object = 0;
}

// The end of man down (its time is up, the body is finished off, or the
// player spawns again): the scripts hear PlayerDeath (a ticket lost in
// conquest). The body stays as a corpse with its ragdoll until its
// armour's countdown removes it (stepCorpses), unless it is slumped in a
// seat or deleted with a destroyed vehicle.
void GameWorld::finishDeath(Player& victim, BodyFate fate)
{
	const uint32_t soldier = victim.object;
	victim.manDown = false;
	victim.manDownLeft = 0;
	raise("PlayerDeath", {ScriptValue::player(victim.id), ScriptValue::object(soldier)});
	// The final death (0x004cd390: man down over, a suicide, leaving the game)
	// takes the player out of his soldier, which drops the kit there and then
	// (0x004a96a0 -> 0x0058a590), landed or not; only man down waits for the
	// landing (0x0058da3f, stepPlayersAfter). A seat's is gone already (kill).
	if (victim.kitObject) {
		dropKit(victim);
	}
	if (soldier) {
		if (fate == BodyFate::Corpse && m_objects.find(soldier)) {
			keepCorpse(victim);
		} else {
			m_hitPoints.erase(soldier);
			if (fate == BodyFate::Remove) {
				m_objects.remove(soldier);
			}
		}
	}
	victim.ragDoll.reset();
	victim.object = 0;
}

void GameWorld::keepCorpse(Player& victim)
{
	const uint32_t soldier = victim.object;
	// A wreck: its armour stays at 0 or below.
	m_hitPoints[soldier] = std::min(0.0f, m_hitPoints.count(soldier) ? m_hitPoints[soldier] : 0.0f);
	Corpse corpse;
	corpse.object = soldier;
	corpse.ragDoll = std::move(victim.ragDoll);
	corpse.skeleton = victim.skeleton;
	corpse.pose = victim.pose;
	corpse.worldPose = victim.worldPose;
	corpse.diedAt = victim.diedAt;
	// The soldier object's own template (its armour's).
	const world::ObjectTemplate* t = m_objects.find(soldier)->objectTemplate();
	if (!t && !victim.soldierTemplate.empty()) {
		t = m_templates.find(victim.soldierTemplate);
	}
	if (t) {
		corpse.landedDelay = number(*t, "ragdollLandedDelay", 4);
		corpse.stayAsWreck = number(*t, "armor.timeToStayAsWreck", 20);       // 0x00630040: 20
		corpse.afterDestroyed = number(*t, "armor.timeToStayAfterDestroyed", 0); // and 0
	}
	m_corpses.push_back(std::move(corpse));
}

// The soldier's armour once it is a wreck (0x00654d80 -> 0x00652380 while
// its hit points are 0 or less, the template's +0x166 set and
// timeToStayAsWreck not -1): the countdown begins (+0x64) once
// timeToStayAsWreck seconds have passed since the death and the body has
// landed (0x005eda20: no ragdoll, or one that touched something
// ragdollLandedDelay after the death; a body still in a vehicle needn't
// land), or after 60 s (*0x00a79388) whatever; timeToStayAfterDestroyed
// later the server removes the object (0x00651db0). Meanwhile the body
// fades out: its geometry's (+0x44) game alpha (+0x28, slot 0x104 with it
// times the view-distance fade +0x2c) is the time left over
// timeToStayAfterDestroyed, clamped to 0..1, for soldiers only (class
// 0x9493; vehicle wrecks don't fade); the object's fade() here, which the
// renderer draws blended. Soldiers' armour sets 6 and 1 (the .tweak
// files): six seconds after landing, gone in a second. The body neither
// sinks nor shrinks, and the ragdoll keeps stepping meanwhile.
void GameWorld::stepCorpses(float seconds)
{
	for (auto it = m_corpses.begin(); it != m_corpses.end();) {
		Corpse& corpse = *it;
		world::Object* body = m_objects.find(corpse.object);
		if (!body) {
			m_hitPoints.erase(corpse.object);
			it = m_corpses.erase(it);
			continue;
		}
		if (corpse.ragDoll && corpse.skeleton) {
			const anim::Vec mid = corpse.ragDoll->update(seconds, ragDollWorld(corpse.ragDoll->middle()));
			corpse.ragDoll->pose(*corpse.skeleton, corpse.pose, corpse.worldPose);
			playRagDollImpact(*corpse.ragDoll, mid);
			body->setPosition({mid[0], mid[1], mid[2]});
			body->setRotation({0, 0, 0});
		}
		const bool landed = !corpse.ragDoll || (corpse.ragDoll->touched() && m_time > corpse.diedAt + corpse.landedDelay);
		const bool begin = (m_time > corpse.diedAt + corpse.stayAsWreck && landed) || m_time > corpse.diedAt + 60;
		if (begin && corpse.fadeFrom < 0) {
			corpse.fadeFrom = m_time;
		}
		if (corpse.fadeFrom >= 0 && corpse.afterDestroyed > 0) {
			// The fade: linear from 1 to 0 over timeToStayAfterDestroyed
			// (0x00402dd0 clamps it), the geometry's game alpha (+0x28).
			const double left = corpse.fadeFrom + corpse.afterDestroyed - m_time;
			body->setFade(std::clamp(static_cast<float>(left / corpse.afterDestroyed), 0.0f, 1.0f));
		}
		if (corpse.fadeFrom >= 0 && corpse.afterDestroyed + corpse.fadeFrom - m_time <= 0) {
			m_hitPoints.erase(corpse.object);
			m_objects.remove(corpse.object);
			it = m_corpses.erase(it);
			continue;
		}
		++it;
	}
}

// A remote soldier's body (see GameWorld.h): started from the skeleton's
// setup pose turned by the object's yaw at its feet (the first update puts
// the networked particles where the server has them, and the constraints
// pull the rest along), network-driven from then on.
bool GameWorld::driveRemoteRagDoll(uint32_t object, const std::vector<physics::Vec3>& particles)
{
	world::Object* body = m_objects.find(object);
	if (!body || particles.empty()) {
		return false;
	}
	std::vector<anim::Vec> targets;
	for (const physics::Vec3& p : particles) {
		targets.push_back({p.x, p.y, p.z});
	}
	for (RemoteBody& remote : m_remoteBodies) {
		if (remote.object == object) {
			remote.ragDoll->receive(targets);
			return true;
		}
	}
	const anim::RagDollTemplate* ragDoll = m_animationSystems ? m_animationSystems->ragDoll(kRagDollScript) : nullptr;
	const world::ObjectTemplate* t = body->objectTemplate();
	if (!ragDoll || !t || !t->settings().count("skeleton3P")) {
		return false;
	}
	const anim::Skeleton* skeleton = m_animationSystems->skeleton(t->settings().at("skeleton3P"));
	if (!skeleton) {
		return false;
	}
	RemoteBody remote;
	remote.object = object;
	remote.skeleton = skeleton;
	remote.pose = anim::setupPose(*skeleton);
	std::vector<anim::Matrix> pose = anim::worldMatrices(*skeleton, remote.pose);
	const float yaw = body->rotation().x * 3.14159265f / 180.0f;
	const float c = std::cos(yaw), s = std::sin(yaw);
	for (anim::Matrix& m : pose) {
		for (int row = 0; row < 4; ++row) {
			const float x = m[row * 4], z = m[row * 4 + 2];
			m[row * 4] = x * c + z * s;
			m[row * 4 + 2] = -x * s + z * c;
		}
		m[12] += body->position().x;
		m[13] += body->position().y;
		m[14] += body->position().z;
	}
	remote.ragDoll = std::make_unique<anim::RagDoll>();
	remote.ragDoll->start(*ragDoll, pose, {0, 0, 0});
	remote.ragDoll->setNetworkDriven(true);
	remote.ragDoll->receive(targets);
	const anim::Vec mid = remote.ragDoll->middle();
	for (anim::Matrix& m : pose) {
		m[12] -= mid[0];
		m[13] -= mid[1];
		m[14] -= mid[2];
	}
	remote.worldPose = std::move(pose);
	remote.ragDoll->pose(*skeleton, remote.pose, remote.worldPose);
	body->setPosition({mid[0], mid[1], mid[2]});
	body->setRotation({0, 0, 0});
	m_remoteBodyStarted[object] = m_time;
	m_remoteBodies.push_back(std::move(remote));
	return true;
}

void GameWorld::removeRemoteRagDoll(uint32_t object)
{
	m_remoteBodies.erase(std::remove_if(m_remoteBodies.begin(), m_remoteBodies.end(),
							 [object](const RemoteBody& b) { return b.object == object; }),
		m_remoteBodies.end());
	m_remoteBodyStarted.erase(object);
}

const anim::RagDoll* GameWorld::remoteRagDoll(uint32_t object) const
{
	for (const RemoteBody& remote : m_remoteBodies) {
		if (remote.object == object) {
			return remote.ragDoll.get();
		}
	}
	return nullptr;
}

void GameWorld::stepRemoteBodies(float seconds)
{
	for (auto it = m_remoteBodies.begin(); it != m_remoteBodies.end();) {
		if (!m_objects.find(it->object)) {
			m_remoteBodyStarted.erase(it->object);
			it = m_remoteBodies.erase(it);
			continue;
		}
		++it;
	}
	// The manager's frame (0x008ae120) updates the bodies nearest the
	// camera first; a network-driven body whose turn comes after
	// ragdoll_clientMaxUpdateTime milliseconds of the frame's updates (by
	// the performance counter, from before the first) takes level 2. On a
	// client every body is a remote one, so this is the frame's order.
	std::vector<RemoteBody*> order;
	for (RemoteBody& remote : m_remoteBodies) {
		order.push_back(&remote);
	}
	if (m_hasCamera) {
		std::stable_sort(order.begin(), order.end(), [this](const RemoteBody* a, const RemoteBody* b) {
			return ragDollDistance(*a->ragDoll) < ragDollDistance(*b->ragDoll);
		});
	}
	for (RemoteBody* remote : order) {
		world::Object* body = m_objects.find(remote->object);
		anim::RagDoll& ragDoll = *remote->ragDoll;
		const anim::RagDollTemplate* t = ragDoll.ragDollTemplate();
		if (m_hasCamera && ragDoll.networkDriven() && t
			&& (m_clock() - m_ragDollFrameStart) * 1000.0 > t->settings.clientMaxUpdateTime) {
			ragDoll.setLevelOfDetail(2);
		}
		const anim::Vec mid = ragDoll.update(seconds, ragDollWorld(ragDoll.middle()));
		ragDoll.pose(*remote->skeleton, remote->pose, remote->worldPose);
		playRagDollImpact(ragDoll, mid);
		body->setPosition({mid[0], mid[1], mid[2]});
		body->setRotation({0, 0, 0});
	}
	stepRemoteWrecks();
}

void GameWorld::setRemoteHealth(uint32_t object, float health, bool playerAttached)
{
	world::Object* body = m_objects.find(object);
	if (!body) {
		m_remoteWrecks.erase(object);
		return;
	}
	const auto found = m_remoteWrecks.find(object);
	if (health > 0) {
		// Whole again (0x00654120's other branch): the fade back to 1, the
		// times cleared.
		if (found != m_remoteWrecks.end()) {
			body->setFade(1);
			m_remoteWrecks.erase(found);
		}
		return;
	}
	if (found != m_remoteWrecks.end()) {
		found->second.attached = playerAttached;
		return;
	}
	RemoteWreck wreck;
	wreck.wreckedAt = m_time;
	wreck.attached = playerAttached;
	if (const world::ObjectTemplate* t = body->objectTemplate()) {
		wreck.soldier = sameName(t->typeName(), "Soldier");
		wreck.landedDelay = number(*t, "ragdollLandedDelay", 4);
		wreck.stayAsWreck = number(*t, "armor.timeToStayAsWreck", 20);
		wreck.afterDestroyed = number(*t, "armor.timeToStayAfterDestroyed", 0);
		if (!flag(*t, "armor.canBeDestroyed", true) || wreck.stayAsWreck == -1) {
			return; // no countdown (0x00654d80 needs the template's +0x166 and timeToStayAsWreck not -1)
		}
	}
	m_remoteWrecks[object] = wreck;
}

// The armour's countdown on a client (0x00652380 for a soldier, class
// 0x9493): it begins timeToStayAsWreck after the wreck once the body has
// landed (0x005eda20: no ragdoll, or one that touched something
// ragdollLandedDelay after it began) and no player is attached, or after
// 60 s (*0x00a79388) whatever; the soldier's geometry then fades over
// timeToStayAfterDestroyed. Other objects' countdowns only end in the
// removal, which is the server's (no fade: soldiers only), so they are
// left out here.
void GameWorld::stepRemoteWrecks()
{
	for (auto it = m_remoteWrecks.begin(); it != m_remoteWrecks.end();) {
		RemoteWreck& wreck = it->second;
		world::Object* body = m_objects.find(it->first);
		if (!body) {
			it = m_remoteWrecks.erase(it);
			continue;
		}
		if (!wreck.soldier) {
			++it;
			continue;
		}
		const anim::RagDoll* ragDoll = remoteRagDoll(it->first);
		const auto started = m_remoteBodyStarted.find(it->first);
		const double diedAt = started != m_remoteBodyStarted.end() ? started->second : wreck.wreckedAt;
		const bool landed = !ragDoll || (ragDoll->touched() && m_time > diedAt + wreck.landedDelay);
		bool begin = m_time > wreck.wreckedAt + wreck.stayAsWreck && landed && !wreck.attached;
		if (m_time > wreck.wreckedAt + 60) {
			begin = true;
		}
		if (begin && wreck.fadeFrom < 0) {
			wreck.fadeFrom = m_time;
		}
		if (wreck.fadeFrom >= 0 && wreck.afterDestroyed > 0) {
			const double left = wreck.fadeFrom + wreck.afterDestroyed - m_time;
			body->setFade(std::clamp(static_cast<float>(left / wreck.afterDestroyed), 0.0f, 1.0f));
		}
		++it;
	}
}

std::vector<uint32_t> GameWorld::corpses() const
{
	std::vector<uint32_t> objects;
	for (const Corpse& corpse : m_corpses) {
		objects.push_back(corpse.object);
	}
	return objects;
}

void GameWorld::setCamera(const physics::Vec3& position, const physics::Vec3& forward)
{
	m_hasCamera = true;
	m_cameraPosition = position;
	m_cameraForward = forward;
}

void GameWorld::setImpactView(const physics::Vec3& position, float farDistance)
{
	m_impactView = ImpactView {position, farDistance};
}

// The ragdolls' levels of detail (the manager's frame 0x008ae120): with a
// camera, each body's distance to it (its middle particle, +0x20), three
// times as far when behind it; level 1 for each with three awake bodies
// nearer (anim::ragDollLevels). Level 2 is for network-driven bodies
// (remote soldiers', driveRemoteRagDoll) whose update comes after
// ragdoll_clientMaxUpdateTime of the frame (stepRemoteBodies); the frame's
// time starts here.
float GameWorld::ragDollDistance(const anim::RagDoll& body) const
{
	const anim::Vec mid = body.middle();
	const physics::Vec3 d = physics::Vec3 {mid[0], mid[1], mid[2]} - m_cameraPosition;
	float distance = std::sqrt(physics::lengthSquared(d));
	if (physics::dot(d, m_cameraForward) < 0) {
		distance *= 3;
	}
	return distance;
}

void GameWorld::setRagDollLevels()
{
	std::vector<anim::RagDoll*> bodies;
	for (const auto& owned : m_players) {
		if (owned->ragDoll) {
			bodies.push_back(owned->ragDoll.get());
		}
	}
	for (Corpse& corpse : m_corpses) {
		if (corpse.ragDoll) {
			bodies.push_back(corpse.ragDoll.get());
		}
	}
	for (RemoteBody& remote : m_remoteBodies) {
		bodies.push_back(remote.ragDoll.get());
	}
	if (!m_hasCamera) {
		for (anim::RagDoll* body : bodies) {
			body->setLevelOfDetail(0);
		}
		return;
	}
	std::vector<float> distances;
	std::vector<bool> awake;
	for (const anim::RagDoll* body : bodies) {
		distances.push_back(ragDollDistance(*body));
		awake.push_back(!body->sleeping());
	}
	const std::vector<int> levels = anim::ragDollLevels(distances, awake);
	for (size_t i = 0; i < bodies.size(); ++i) {
		bodies[i]->setLevelOfDetail(levels[i]);
	}
	m_ragDollFrameStart = m_clock();
}

// A medic's shock brings a downed soldier back where it lies (the
// server's game logic 0x004c1960, reached from the projectile's
// ResurrectCollisionComp 0x005e7a70 through 0x005a3bd0): the shock's
// collision.resurrectDamage times the material cell goes to the downed
// soldier's armour, which is up again; then its hit points are raised to
// the shock's collision.restoreHP when lower (the defibrillator's: 120)
// through the armour's setter (slot 0x38, 0x00655780 -> 0x00655460),
// which clamps to the template's maxHitPoints (template +0xc8, getter
// 0x00630370): a revived soldier is back at its full 100. Its kit and
// weapon come back.
void GameWorld::revive(Player& victim, Player* medic, float restoreHitPoints)
{
	if (!victim.manDown) {
		return;
	}
	world::Object* body = m_objects.find(victim.object);
	if (!body) {
		return;
	}
	victim.manDown = false;
	victim.alive = true;
	victim.respawnIn = 0;
	if (victim.ragDoll) {
		// Up where the body lies (its middle particle, over the ground),
		// facing from it towards the head. The soldier only leaves its
		// ragdoll mode (0x005f0f20 with 0, from the soldier's update
		// 0x0058d3xx once its armour is no longer man down): BF2142.exe
		// never names the 3p system's reviveOnBack / reviveOnStomach (or
		// specialMoves) triggers, and its named trigger lookups (0x008c0e70)
		// are only the prone transitions (0x008b9840), so no get-up
		// animation plays. The medic is heard saying "get_up" (radio
		// event 9, 0x004c1960).
		const anim::Vec mid = victim.ragDoll->middle();
		const anim::RagDoll::Particle* head = nullptr;
		for (const anim::RagDoll::Particle& particle : victim.ragDoll->particles()) {
			if (particle.bone == 47) {
				head = &particle;
			}
		}
		if (head) {
			victim.body.yawDegrees = std::atan2(head->position[0] - mid[0], head->position[2] - mid[2]) * 57.29578f;
		}
		const float ground = m_ground.height ? m_ground.height(mid[0], mid[2]) : mid[1] - 0.2f;
		victim.body.position = {mid[0], std::max(ground, mid[1] - 0.3f) + 1.0f, mid[2]};
		body->setPosition({mid[0], victim.body.position.y - 1.0f, mid[2]});
		body->setRotation({victim.body.yawDegrees, 0, 0});
		victim.lastYaw = victim.body.yawDegrees;
		victim.control.reset();
		victim.ragDoll.reset();
		if (victim.skeleton) {
			victim.pose = anim::setupPose(*victim.skeleton);
		}
	}
	float& hitPoints = m_hitPoints[victim.object];
	hitPoints = std::max(hitPoints, restoreHitPoints);
	if (const world::ObjectTemplate* t = body->objectTemplate(); t && number(*t, "armor.maxHitPoints", 0) > 0) {
		hitPoints = std::min(hitPoints, number(*t, "armor.maxHitPoints", 0));
	}
	victim.body.velocity = {};
	// The revived soldier's kit (its event 0x19, 0x00587b90): the closest
	// on the ground within 10 m (his own, as a rule), else a new one of the
	// player's choice (0x004bfcc0).
	// shortcut: revived before his body landed he keeps the kit he still wears; retail's revive asks for a ground kit
	// regardless (its worn-kit outcome unexamined), revisit if a medic's early revive shows a different kit.
	if (victim.kitObject) {
		if (world::ObjectTemplate* inHand = m_templates.find(victim.weaponTemplate)) {
			if (world::Object* held = m_objects.create(inHand, body->position(), body->rotation())) {
				victim.weaponObject = held->id();
			}
		}
	} else if (!pickUpClosestKit(victim, 10.0f)) {
		world::ObjectTemplate* kit = m_templates.find(
			victim.kitTemplate.empty() ? (victim.team == 1 ? "Pac_Assault" : "EU_Assault") : victim.kitTemplate);
		if (kit) {
			if (world::Object* worn = m_objects.create(kit, body->position(), body->rotation())) {
				victim.kitObject = worn->id();
			}
			world::ObjectTemplate* primary = nullptr;
			for (const world::ChildTemplate& child : kit->children()) {
				world::ObjectTemplate* item = m_templates.find(child.name);
				if (item && item->typeName() == "GenericFireArm" && integer(*item, "itemIndex", 0) == 3) {
					primary = item;
					break;
				}
			}
			fillKit(victim, kit, primary);
			victim.battery = 0;
			raise("PickupKit", {ScriptValue::player(victim.id), ScriptValue::object(victim.kitObject)});
		}
		if (world::ObjectTemplate* inHand = m_templates.find(victim.weaponTemplate)) {
			if (world::Object* held = m_objects.create(inHand, body->position(), body->rotation())) {
				victim.weaponObject = held->id();
			}
		}
	}
	raise("PlayerRevived", {ScriptValue::player(victim.id), medic ? ScriptValue::player(medic->id) : ScriptValue::none()});
}

GameWorld::Player* GameWorld::downedPlayer(uint32_t object) const
{
	for (const auto& player : m_players) {
		if (player->manDown && player->object == object && object != 0) {
			return player.get();
		}
	}
	return nullptr;
}



// At death (0x005f0a00): the skeleton's last pose in world space (the model
// turned by the soldier's yaw at its feet) starts the ragdoll with the
// body's velocity and the explosion's push, if any (addForce, bone -2).
// From then on the object sits at the middle particle, unturned, and the
// pose is relative to it.
int ragDollHitBone(int bone)
{
	switch (bone) {
	case 1: return 1;
	case 2: case 3: return 2;
	case 6: return 6;
	case 7: case 8: return 7;
	case 0xb: case 0xc: case 0x2f: return 0x2f;
	case 0xf: return 0xf;
	case 0x11: return 0x10;
	case 0x1f: return 0x1f;
	case 0x21: return 0x20;
	default: return 0x2f;
	}
}

physics::Vec3 ragDollHitForce(physics::Vec3 direction, float hitUp, float hitForce, float modifier)
{
	direction.y = std::max(0.0f, direction.y) * hitUp;
	const float l2 = physics::lengthSquared(direction);
	if (l2 <= 0 || hitForce == 0) {
		return {};
	}
	return direction * (hitForce * modifier / std::sqrt(l2));
}

bool GameWorld::startRagDoll(Player& victim, bool thrown)
{
	world::Object* body = m_objects.find(victim.object);
	const anim::RagDollTemplate* ragDoll = m_animationSystems ? m_animationSystems->ragDoll(kRagDollScript) : nullptr;
	if (!body || !ragDoll || !victim.skeleton || victim.worldPose.size() != victim.skeleton->nodes.size()) {
		return false;
	}
	const float yaw = body->rotation().x * 3.14159265f / 180.0f;
	const float c = std::cos(yaw), s = std::sin(yaw);
	std::vector<anim::Matrix> pose = victim.worldPose;
	for (anim::Matrix& m : pose) {
		for (int row = 0; row < 4; ++row) {
			const float x = m[row * 4], z = m[row * 4 + 2];
			m[row * 4] = x * c + z * s;
			m[row * 4 + 2] = -x * s + z * c;
		}
		m[12] += body->position().x;
		m[13] += body->position().y;
		m[14] += body->position().z;
	}
	victim.ragDoll = std::make_unique<anim::RagDoll>();
	// 0x005f0a00: the soldier's velocity, or the last hit's push (x 2.5)
	// within 16 ticks of it (0x005ee2b0).
	const physics::Vec3 v = m_time < victim.hitPushUntil ? victim.hitPush : victim.body.velocity;
	victim.hitPushUntil = -1;
	victim.ragDoll->start(*ragDoll, pose, {v.x, v.y, v.z});
	if (thrown) {
		// 0x005f0f50: thrown out of its seat, pushed along the object's
		// forward (its matrix's z row) by rd_dieInVehicleForce, bone -1.
		const float force = ragDoll->settings.dieInVehicleForce;
		victim.ragDoll->addForce(-1, {s * force, 0, c * force});
	} else {
		// 0x005ee4d0 keeps the push for 0.5 s.
		const physics::Vec3 push = victim.ragDollForceAt >= 0 && m_time - victim.ragDollForceAt <= 0.5
			? victim.ragDollForce * ragDoll->settings.expForceMod
			: physics::Vec3 {};
		if (physics::lengthSquared(push) > 0) {
			victim.ragDoll->addForce(-2, {push.x, push.y, push.z});
		} else if (victim.armourHitNode != -1 || physics::lengthSquared(victim.armourHitDirection) > 0) {
			// 0x005f0f50 without a blast's push: the armour's hit direction
			// (slot 0xe4), its up part x rd_hitUp (and none down), at
			// rd_hitForce x the hit's modifier (slot 0xec: the round's
			// hitImpactModifier on the tick of the hit and the next, else
			// 1), on the hit bone's particle (ragDollHitBone), pushed again.
			const float mod = m_ticks <= victim.armourHitTick + 1 ? victim.armourHitModifier : 1.0f;
			const physics::Vec3 f = ragDollHitForce(victim.armourHitDirection, ragDoll->settings.hitUp,
				ragDoll->settings.hitForce, mod);
			if (physics::lengthSquared(f) > 0) {
				victim.ragDoll->addForce(ragDollHitBone(victim.armourHitNode), {f.x, f.y, f.z}, true);
			}
		}
	}
	victim.armourHitNode = -1;
	victim.armourHitDirection = {};
	victim.ragDollForce = {};
	victim.ragDollForceAt = -1;
	const anim::Vec mid = victim.ragDoll->middle();
	for (anim::Matrix& m : pose) {
		m[12] -= mid[0];
		m[13] -= mid[1];
		m[14] -= mid[2];
	}
	victim.worldPose = std::move(pose);
	victim.ragDoll->pose(*victim.skeleton, victim.pose, victim.worldPose);
	body->setPosition({mid[0], mid[1], mid[2]});
	body->setRotation({0, 0, 0});
	return true;
}

// The ragdoll's world: the terrain, and the objects with collision (slot
// 0xc4 with 2) the object manager finds (slot 0x44) within
// ragdoll_completeCollRadius (1.5 m) of the middle particle (0x008ab6b0,
// each solve), each tested in its own frame at its current pose: the
// static objects (one merged mesh here, first in the list) and what a
// soldier there meets (soldierMovers, with no team rule: 0x008ab6b0 keeps
// every object with a soldier LOD), each body's soldier LOD and its
// collisionPart children's. A Titan's decks are such
// parts (its own objects in the original's grid), so a body falls onto
// them, not through the Titan.
anim::RagDollWorld GameWorld::ragDollWorld(const anim::Vec& middle) const
{
	anim::RagDollWorld world;
	if (m_ground.heightAndNormal) {
		world.ground = [this](float x, float z, anim::Vec& normal) {
			physics::Vec3 n;
			const float height = m_ground.heightAndNormal(x, z, n);
			normal = {n.x, n.y, n.z};
			return height;
		};
	} else if (m_ground.height) {
		world.ground = [this](float x, float z, anim::Vec& normal) {
			normal = {0, 1, 0};
			return m_ground.height(x, z);
		};
	}
	if (m_ground.material) {
		world.groundMaterial = [this](float x, float z) { return m_ground.material(x, z); };
	}
	const physics::Vec3 mid {middle[0], middle[1], middle[2]};
	auto near = std::make_shared<std::vector<physics::SoldierBody::Mover>>();
	soldierMovers(mid, 0, 0, 0, *near); // no team: every forcefield too
	const auto toVec = [](const physics::Vec3& v) { return anim::Vec {v.x, v.y, v.z}; };
	const auto fromVec = [](const anim::Vec& v) { return physics::Vec3 {v[0], v[1], v[2]}; };
	world.raycast = [this, near, toVec, fromVec](const anim::Vec& from, const anim::Vec& to, anim::Vec& point,
						anim::Vec& normal, uint32_t& material) {
		const physics::Vec3 a = fromVec(from), b = fromVec(to);
		physics::CollisionWorld::Hit hit;
		if (m_collision.triangles() > 0 && m_collision.raycast(a, b, hit) && physics::dot(b - a, hit.faceNormal) < 0) {
			point = toVec(hit.point);
			normal = toVec(hit.faceNormal);
			material = hit.material;
			return true;
		}
		for (const physics::SoldierBody::Mover& m : *near) {
			const physics::Vec3 la = m.rotation.untransform(a - m.position);
			const physics::Vec3 lb = m.rotation.untransform(b - m.position);
			if (m.mesh->raycast(la, lb, hit) && physics::dot(lb - la, hit.faceNormal) < 0) {
				point = toVec(a + (b - a) * hit.fraction);
				normal = toVec(m.rotation.transform(hit.faceNormal));
				material = hit.material;
				return true;
			}
		}
		return false;
	};
	world.capsule = [this, near, toVec, fromVec](const anim::Vec& a, const anim::Vec& b, float radius,
						std::vector<std::pair<anim::Vec, float>>& contacts) {
		std::vector<physics::SphereContact> found;
		if (m_collision.triangles() > 0) {
			m_collision.capsuleEdgeContacts(fromVec(a), fromVec(b), radius, found);
		}
		for (const physics::SphereContact& c : found) {
			contacts.push_back({toVec(c.normal), c.depth});
		}
		for (const physics::SoldierBody::Mover& m : *near) {
			found.clear();
			m.mesh->capsuleEdgeContacts(m.rotation.untransform(fromVec(a) - m.position),
				m.rotation.untransform(fromVec(b) - m.position), radius, found);
			for (const physics::SphereContact& c : found) {
				contacts.push_back({toVec(m.rotation.transform(c.normal)), c.depth});
			}
		}
	};
	world.movingNear = [near](const anim::Vec&, float) {
		return std::any_of(near->begin(), near->end(),
			[](const physics::SoldierBody::Mover& m) { return physics::lengthSquared(m.velocity) >= 0.001f * 0.001f; });
	};
	world.carriedBy = [near, toVec, fromVec](const anim::Vec& from, anim::Vec& velocity) {
		const physics::Vec3 a = fromVec(from);
		const physics::Vec3 b = a - physics::Vec3 {0, 2, 0};
		for (const physics::SoldierBody::Mover& m : *near) {
			physics::CollisionWorld::Hit hit;
			if (m.mesh->raycast(m.rotation.untransform(a - m.position), m.rotation.untransform(b - m.position), hit)) {
				const physics::Vec3 at = a + (b - a) * hit.fraction;
				velocity = toVec(m.velocity + physics::cross(m.angularVelocity, at - m.centerOfMass));
				return true;
			}
		}
		return false;
	};
	return world;
}

void GameWorld::stepRagDoll(Player& player, float seconds)
{
	world::Object* body = m_objects.find(player.object);
	if (!player.ragDoll || !body || !player.skeleton) {
		return;
	}
	const anim::Vec mid = player.ragDoll->update(seconds, ragDollWorld(player.ragDoll->middle()));
	player.ragDoll->pose(*player.skeleton, player.pose, player.worldPose);
	playRagDollImpact(*player.ragDoll, mid);
	body->setPosition({mid[0], mid[1], mid[2]});
	body->setRotation({0, 0, 0});
}

// The soldier's sound 0 (its sound set +0x324, 0x007fd970): the footstep
// set's sound loaded for what it stands on (0x007fd840: the cell of
// material 0x157c against it, templates 0-3; 0x007fda00 picks the
// material, see Player::footstepMaterial): template 3, else 0.
// $BF2142_SOUND_LOG set (and not "0"): the local player's step, jump and land sounds go to stdout.
static bool footstepTrace()
{
	static const bool trace = [] {
		const char* log = std::getenv("BF2142_SOUND_LOG");
		return log && *log && *log != '0';
	}();
	return trace;
}

void GameWorld::playAnimationSound(const Player& player, int)
{
	if (!m_materials) {
		return;
	}
	const physics::Vec3& at = player.body.position;
	const uint32_t surface = player.footstepMaterial;
	for (const size_t index : {size_t {3}, size_t {0}}) {
		for (const uint32_t material : {surface, 0u}) {
			const auto* cell = m_materials->cell(kSoldierFootStepsMaterial, material);
			if (cell && cell->soundTemplates.size() > index && !cell->soundTemplates[index].empty()) {
				if (footstepTrace() && player.id == localPlayer()) {
					std::printf("jump/land sound: tick=%u surface=%u slot=%zu sound=%s onGround=%d vy=%.2f\n", m_ticks, surface,
						index, cell->soundTemplates[index].c_str(), player.body.onGround() ? 1 : 0, player.body.velocity.y);
				}
				m_sounds.push_back({cell->soundTemplates[index], {at.x, at.y - 1, at.z}, player.object});
				return;
			}
		}
	}
}

// The movement sound selector in 0x007fdc21 chooses a material slot by
// stance and actual sprint state. The material manager (0x0060a670) falls
// back to surface 0 independently for each requested slot.
void GameWorld::playMovementSound(const Player& player)
{
	if (!m_materials) return;
	const bool sprinting = player.control.stamina().configured() ? player.control.stamina().sprinting()
		: player.input.wantsSprint() && !player.zoomed;
	const size_t index = player.input.pose == SoldierPose::Prone ? 2
		: player.input.pose == SoldierPose::Crouch ? 1 : sprinting ? 3 : 0;
	const bool logStep = footstepTrace() && player.id == localPlayer();
	for (const uint32_t material : {player.footstepMaterial, 0u}) {
		const auto* cell = m_materials->cell(kSoldierFootStepsMaterial, material);
		if (cell && cell->soundTemplates.size() > index && !cell->soundTemplates[index].empty()) {
			const auto& at = player.body.position;
			if (logStep) {
				std::printf("footstep: tick=%u surface=%u selected=%u slot=%zu sound=%s at %.1f %.1f %.1f\n",
					m_ticks, player.footstepMaterial, material, index, cell->soundTemplates[index].c_str(), at.x, at.y - 1, at.z);
			}
			m_sounds.push_back({cell->soundTemplates[index], {at.x, at.y - 1, at.z}, player.object});
			return;
		}
	}
	if (logStep) std::printf("footstep: surface=%u slot=%zu no sound template\n", player.footstepMaterial, index);
}

// The impact sound (polled each soldier tick, 0x0058d350 -> 0x008a79f0;
// played by 0x007fd780): the material manager's slot 0x74 (0x0060a6d0)
// with material 0x157c (5500, Soldier_FootSteps) against the surface's,
// its sound template 4 (S_Soldier_RagDoll_Impact), falling back to the
// cell against material 0 when that cell has none.
void GameWorld::playRagDollImpact(anim::RagDoll& ragDoll, const anim::Vec& at)
{
	float speed = 0;
	uint32_t material = 0;
	if (!ragDoll.takeImpact(speed, material) || !m_materials) {
		return;
	}
	const std::string* sound = nullptr;
	for (const uint32_t surface : {material, 0u}) {
		const physics::MaterialCell* cell = m_materials->cell(kSoldierFootStepsMaterial, surface);
		if (cell && cell->soundTemplates.size() > 4 && !cell->soundTemplates[4].empty()) {
			sound = &cell->soundTemplates[4];
			break;
		}
	}
	if (sound) {
		m_sounds.push_back({*sound, {at[0], at[1], at[2]}});
	}
}

const anim::RagDoll* GameWorld::ragDoll(uint32_t soldier) const
{
	const Player* player = downedPlayer(soldier);
	if (player) {
		return player->ragDoll.get();
	}
	for (const Corpse& corpse : m_corpses) {
		if (corpse.object == soldier) {
			return corpse.ragDoll.get();
		}
	}
	return nullptr;
}

// Seated: the soldier at its seat (seatInformation's position and
// rotation in the vehicle's frame), posed by the seat's animation system
// (seatAnimationSystem, its "root" trigger: the seat's still bundle) and
// drawn; seats without one keep the soldier out of sight, and the
// handheld weapon is put away.
// The soldier's input in a seat (0x0058a6d0, seated: the parent +0x34
// set; the vehicle hands every occupant its input, 0x005ca2e0 -> slot
// 0xfc): no movement, the mouse's x on the head's twist (+0x278); within
// 40 degrees the twist takes it all, beyond it stays at 40 and the body
// (+0x25c) turns instead, held within the seat's left and right limits
// (seatLeftRotationLimit / seatRightRotationLimit; 0x005890a0 then keeps
// the camera's yaw within the limits plus 40). The pitch is the aim's.
void GameWorld::stepSeatedLook(Player& player, const SeatLayout& seat, const SoldierInput& input)
{
	constexpr float kTwist = 40; // *0x00a68eb0
	const float in = input.turn;
	player.seatTwist += in;
	float bodyTurn = in;
	if (player.seatTwist > -kTwist && player.seatTwist < kTwist) {
		bodyTurn = 0;
	} else {
		player.seatTwist = std::clamp(player.seatTwist, -kTwist, kTwist);
	}
	float yaw = std::remainder(player.seatBodyYaw + bodyTurn, 360.0f);
	player.seatBodyYaw = std::clamp(yaw, std::min(seat.leftLimit, seat.rightLimit), std::max(seat.leftLimit, seat.rightLimit));
}

bool GameWorld::seatedSoldierView(int id, LadderView& view)
{
	const Player* player = findPlayer(id);
	const Body* body = player && player->alive && player->vehicle ? findBody(player->vehicle) : nullptr;
	const world::Object* vehicleObject = body ? m_objects.find(body->object) : nullptr;
	if (!body || !vehicleObject || !vehicleObject->objectTemplate()) {
		return false;
	}
	const VehicleLayout& layout = vehicleLayout(*vehicleObject->objectTemplate());
	if (player->seat < 0 || static_cast<size_t>(player->seat) >= layout.seats.size()) {
		return false;
	}
	const SeatLayout& seat = layout.seats[static_cast<size_t>(player->seat)];
	const SeatMount mount = seatMount(*body, layout, seat.seatAnchor);
	const physics::Mat3 rotation = physics::Mat3::fromYawPitchRoll({player->seatBodyYaw + player->seatTwist, 0, 0})
		* physics::Mat3::fromYawPitchRoll(seat.rotation) * mount.turn * body->body.rotation;
	view.position = body->body.position + body->body.rotation.transform(mount.place(seat.position));
	view.yaw = rotation.yawPitchRoll().x;
	view.pitch = std::clamp(player->input.aimPitch + (passengerWeapon(seat) ? player->aimKickPitch : 0.0f), -85.0f, 85.0f);
	view.lookYaw = player->seatBodyYaw + player->seatTwist;
	return true;
}

void GameWorld::pendingLook(float& turn, float& pitch)
{
	turn = m_playerInput.turn;
	pitch = m_player ? m_playerInput.aimPitch - m_player->input.aimPitch : 0.0f;
	const Body* body = m_player && m_player->alive && m_player->vehicle ? findBody(m_player->vehicle) : nullptr;
	const world::Object* vehicleObject = body ? m_objects.find(body->object) : nullptr;
	if (!vehicleObject || !vehicleObject->objectTemplate() || m_player->seat < 0) {
		return;
	}
	const VehicleLayout& layout = vehicleLayout(*vehicleObject->objectTemplate());
	if (static_cast<size_t>(m_player->seat) >= layout.seats.size()) {
		return;
	}
	const SeatLayout& seat = layout.seats[static_cast<size_t>(m_player->seat)];
	turn = seatedLookPreview(m_player->seatTwist, turn, m_player->seatBodyYaw, std::min(seat.leftLimit, seat.rightLimit),
		std::max(seat.leftLimit, seat.rightLimit));
}

physics::Mat3 GameWorld::placeSeated(Player& player, world::Object& soldier, const Body& body, const SeatLayout& seat)
{
	// The seat rides what carries it (seatMount: another seat's turret, a
	// bone part).
	const world::Object* vehicleObject = m_objects.find(body.object);
	const SeatMount mount = vehicleObject && vehicleObject->objectTemplate()
		? seatMount(body, vehicleLayout(*vehicleObject->objectTemplate()), seat.seatAnchor)
		: SeatMount {};
	// The soldier's body turned from the seat by its own look (0x00587a30:
	// Ry(+0x25c) x the seat's matrix).
	const physics::Mat3 rotation = physics::Mat3::fromYawPitchRoll({player.seatBodyYaw, 0, 0})
		* physics::Mat3::fromYawPitchRoll(seat.rotation) * mount.turn * body.body.rotation;
	// The seat is where the soldier's object would be: the physics origin a
	// metre over the skeleton's (0x005f0a00 poses the skeleton at 0/-1/0
	// from it), so the model goes a metre below, in the seat's frame.
	const physics::Vec3 seatAt = body.body.position + body.body.rotation.transform(mount.place(seat.position));
	player.body.position = seatAt + physics::Vec3 {0, 1, 0};
	player.body.velocity = body.body.velocity;
	const physics::Vec3 at = seatAt + rotation.transform({0, -1, 0});
	const physics::Vec3 angles = rotation.yawPitchRoll();
	soldier.setPosition({at.x, at.y, at.z});
	soldier.setRotation({angles.x, angles.y, angles.z});
	return rotation;
}

void GameWorld::poseSeated(Player& player, world::Object& soldier, const Body& body, const SeatLayout& seat, float seconds)
{
	const physics::Mat3 rotation = placeSeated(player, soldier, body, seat);
	const world::Object* vehicleObject = m_objects.find(body.object);
	if (player.seatAnimationPath != seat.animationSystem) {
		player.seatAnimationPath = seat.animationSystem;
		player.seatAnimation.reset();
		if (!seat.animationSystem.empty() && m_loadAnimationSystem && m_animationSystems) {
			if (const anim::AnimationSystemTemplate* system = m_loadAnimationSystem(seat.animationSystem)) {
				player.seatAnimation = std::make_unique<anim::AnimationState>(*m_animationSystems, *system);
			}
		}
		if (player.skeleton) {
			player.pose = anim::setupPose(*player.skeleton);
		}
	}
	soldier.setHidden(!seat.seatShown || !player.seatAnimation || !player.skeleton);
	if (world::Object* held = player.weaponObject ? m_objects.find(player.weaponObject) : nullptr) {
		held->setHidden(true);
	}
	if (!player.seatAnimation || !player.skeleton) {
		return;
	}
	// The seat's LookAroundTrigger (0x005ef250's seated branch): the
	// vector's y is the body's turn / 360 (wrapped, within 1) on top of the
	// RotationalBundles' share above it (not kept here: 0), its x their
	// pitch (0); 3p_passenger_C's lookAround scrubs to (y x 0.5 + 0.5) of
	// its clip.
	anim::AnimationInput look;
	look.lookAroundY = std::clamp(std::remainder(player.seatBodyYaw / 360.0f, 2.0f), -1.0f, 1.0f);
	// The seat's ducking (PCO +0x18c): a seat with allowDucking (+0x468)
	// ducks on kPICrouch (0x005ca2e0), and its setDucking (0x005c7cf0) sets
	// the pose of the seat's system instance (+0x284, the
	// seatAnimationSystem's, whose slot 0x18 plays "die" at 0x005cee90)
	// through its slot 0x28: 1 ducking, 0 risen. The bipods' PoseTrigger
	// root takes its child by it (stand, duck: lookAroundDuck).
	bool ducking = false;
	if (player.input.pose == SoldierPose::Crouch) {
		const world::ObjectTemplate* seatTemplate = m_templates.find(seat.name);
		ducking = seatTemplate && number(*seatTemplate, "allowDucking", 0) != 0;
	}
	look.pose = ducking ? 1 : 0;
	look.messages = player.seatMessages;
	if (vehicleObject && vehicleObject->objectTemplate()) {
		look.messages = ikWeaponMessages(*vehicleObject->objectTemplate(), seat, player.zoomed, player.input.fire, look.messages);
	}
	player.seatAnimation->update(look, seconds);
	std::vector<bool> touched;
	player.seatAnimation->apply(*player.skeleton, player.pose, touched);
	// The weapon in hand over the seat (0x005ef250): its system takes the
	// seat's pose and turn (0x008b99a0), no movement; the seat's clip leaves
	// the spine and the arms to it.
	const bool inHand = seat.weaponInHand() && player.weaponObject != 0;
	if (inHand) {
		anim::AnimationInput held;
		held.pose = look.pose;
		held.turn = held.lookAroundY = look.lookAroundY;
		if (player.weapon && passengerWeapon(seat)) { // elsewhere his firearm isn't stepped: its last pulses are old
			weaponAnimationInput(player, held);
			held.pulses = (held.pulses & ~1u) | player.weapon->animationPulses();
		}
		stepWeaponAnimation(player, held, seconds);
		if (player.weaponAnimation) {
			player.weaponAnimation->apply(*player.skeleton, player.pose, touched);
		}
	}
	// With no weapon in hand, the hands on the seat's grips (the IK object 0x005ee910 found at
	// entering, its targets set each frame by 0x005efc00), unless the
	// soldier's IK is off (+0x2ea, 0x005ed890; read by the soldier's pose
	// 0x005ef250 before it solves): the seat's setDucking (PCO slot 0x12c,
	// 0x005c7cf0) hands its ducking (+0x18c) to its soldier's flag, so a
	// seat with allowDucking (+0x468) ducking on kPICrouch (0x005ca2e0)
	// lets go of the grips until it rises; dying in the seat sets it too
	// (0x005cee90's die bundle; the seated corpses here have no IK).
	std::vector<anim::IkTarget> targets;
	const auto& at = soldier.position();
	const physics::Vec3 place {at.x, at.y, at.z};
	if (!inHand && !ducking && seatIkTargets(player.vehicle, player.skeleton, seat, rotation, place, targets)) {
		player.worldPose = anim::worldMatricesWithIk(*player.skeleton, player.pose, targets);
	} else {
		player.worldPose = anim::worldMatrices(*player.skeleton, player.pose);
	}
	if (inHand) {
		followSoldier(player, soldier);
	}
}

namespace {

// A template child's frame in its parent's: its place, then the part's
// turn as the game turns it now (partPose), as PlayerCamera places seat
// cameras.
struct PartFrame {
	physics::Mat3 rotation;
	physics::Vec3 position;
	// this in `parent`'s frame, in the parent's space.
	PartFrame in(const PartFrame& parent) const
	{
		return {rotation * parent.rotation, parent.rotation.transform(position) + parent.position};
	}
};

bool hasIk(const world::ObjectTemplate& t)
{
	for (const std::string& c : t.components()) {
		if (c.size() == 2 && (c[0] == 'I' || c[0] == 'i') && (c[1] == 'k' || c[1] == 'K')) {
			return true;
		}
	}
	return false;
}

physics::Vec3 vec3Setting(const world::ObjectTemplate& t, const char* key)
{
	physics::Vec3 v;
	const auto it = t.settings().find(key);
	if (it != t.settings().end()) {
		std::sscanf(it->second.c_str(), "%f/%f/%f", &v.x, &v.y, &v.z);
	}
	return v;
}

} // namespace

bool GameWorld::seatPartPose(uint32_t object, const std::string& part, world::Vec3& offset, world::Vec3& rotation,
	bool remote) const
{
	if (remote && m_remotePartPose && m_remotePartPose(object, part, offset, rotation)) {
		return true;
	}
	return !remote && partPose(object, part, offset, rotation);
}

// A seat's IK object (0x005ee910 finds it as the soldier enters; the tree
// doesn't change, so its path is kept by template and seat).
const GameWorld::IkPath& GameWorld::seatIkPath(const world::ObjectTemplate& root, const SeatLayout& seat) const
{
	const auto key = std::make_pair(&root, seat.name);
	auto cached = m_ikPaths.find(key);
	if (cached == m_ikPaths.end()) {
		IkPath found;
		std::vector<const world::ChildTemplate*> path;
		// 0x005ed8c0: depth first from a child on, over children and the
		// later siblings, not into other seats (PlayerControlObject 0xc4c2)
		// or parachutes (0xc5a8); the first object with the component.
		std::function<bool(const world::ObjectTemplate&, size_t, int)> search =
			[&](const world::ObjectTemplate& t, size_t from, int depth) {
				if (depth > 12) {
					return false;
				}
				const auto& children = t.children();
				for (size_t i = from; i < children.size(); ++i) {
					const world::ObjectTemplate* c = m_templates.find(children[i].name);
					if (!c) {
						continue;
					}
					path.push_back(&children[i]);
					if (hasIk(*c)) {
						found.ik = c;
						found.path = path;
						return true;
					}
					if (!(c->typeName() == "PlayerControlObject" || c->typeName() == "Parachute"
							|| c->settings().count("seatInformation"))
						&& search(*c, 0, depth + 1)) {
						return true;
					}
					path.pop_back();
				}
				return false;
			};
		// The seat in the tree (the root is the driver's), then from its
		// first child; else from its next sibling (0x005ee910's second walk).
		std::function<bool(const world::ObjectTemplate&, int)> seek = [&](const world::ObjectTemplate& t, int depth) {
			if (depth > 12) {
				return false;
			}
			const auto& children = t.children();
			for (size_t i = 0; i < children.size(); ++i) {
				const world::ObjectTemplate* c = m_templates.find(children[i].name);
				if (!c) {
					continue;
				}
				if (c->name() == seat.name) {
					path.push_back(&children[i]);
					if (search(*c, 0, depth + 1)) {
						return true;
					}
					path.pop_back();
					return search(t, i + 1, depth);
				}
				path.push_back(&children[i]);
				if (seek(*c, depth + 1)) {
					return true;
				}
				path.pop_back();
			}
			return false;
		};
		if (root.name() == seat.name) {
			search(root, 0, 0);
		} else {
			seek(root, 0);
		}
		if (found.ik) {
			const char* keys[2][3] = {{"ik.positionLeft", "ik.rotationLeft", "ik.poleVectorLeft"},
				{"ik.positionRight", "ik.rotationRight", "ik.poleVectorRight"}};
			for (int side = 0; side < 2; ++side) {
				for (int k = 0; k < 3; ++k) {
					found.grips[side][k] = vec3Setting(*found.ik, keys[side][k]);
				}
			}
		}
		cached = m_ikPaths.emplace(key, std::move(found)).first;
	}
	return cached->second;
}

// 0x005ef250's third-person branch: with an IK object (+0x2d0, found by
// 0x005ee910) of an Ik component (+0x2d4) that is a firearm (interface
// 0x94c0: the bipods' as_mg_stationary, eu_mg_stationary and
// unl_hmg_stationary, the only shipped firearms with one), the system
// gets message 4 while the firearm is zoomed (its slot 300, 0x005c1ba0:
// the zoom component's level) and 1 while its fire state is above 0 (slot
// 0x1c, 0x005c1b60: 1 pressed, 2 held), each cleared otherwise (the
// system's slots 0x2c / 0x34), whatever the soldier's IK flag.
uint32_t GameWorld::ikWeaponMessages(const world::ObjectTemplate& vehicle, const SeatLayout& seat, bool zoomed, bool firing,
	uint32_t messages) const
{
	const world::ObjectTemplate* ik = seatIkPath(vehicle, seat).ik;
	if (!ik || ik->typeName() != "GenericFireArm") {
		return messages;
	}
	messages = zoomed ? messages | 4u : messages & ~4u;
	return firing ? messages | 1u : messages & ~1u;
}

bool GameWorld::seatIkTargets(uint32_t vehicleId, const anim::Skeleton* skeleton, const SeatLayout& seat,
	const physics::Mat3& soldierRotation, const physics::Vec3& soldierPosition, std::vector<anim::IkTarget>& targets,
	bool remote) const
{
	const world::Object* vehicle = vehicleId ? m_objects.find(vehicleId) : nullptr;
	if (!vehicle || !vehicle->objectTemplate() || !skeleton) {
		return false;
	}
	const anim::IkArms arms = anim::ikArms(*skeleton);
	if (arms.leftBone < 0 && arms.rightBone < 0) {
		return false;
	}
	const uint32_t object = vehicle->id();
	const auto childFrame = [&](const world::ChildTemplate& child, const PartFrame& parent) {
		PartFrame f {physics::Mat3::fromYawPitchRoll({child.rotation.x, child.rotation.y, child.rotation.z}),
			{child.position.x, child.position.y, child.position.z}};
		f = f.in(parent);
		world::Vec3 offset, turn;
		if (seatPartPose(object, child.name, offset, turn, remote)) {
			const PartFrame posed {physics::Mat3::fromYawPitchRoll({turn.x, turn.y, turn.z}), {offset.x, offset.y, offset.z}};
			f = posed.in(f);
		}
		return f;
	};
	// The IK object's place in the tree (seatIkPath).
	const world::ObjectTemplate& root = *vehicle->objectTemplate();
	const IkPath& ikPath = seatIkPath(root, seat);
	const world::ObjectTemplate* found = ikPath.ik;
	if (!found) {
		return false;
	}
	PartFrame foundFrame {
		physics::Mat3::fromYawPitchRoll({vehicle->rotation().x, vehicle->rotation().y, vehicle->rotation().z}),
		{vehicle->position().x, vehicle->position().y, vehicle->position().z}};
	for (const world::ChildTemplate* child : ikPath.path) {
		foundFrame = childFrame(*child, foundFrame);
	}
	// R = the IK object's world x the soldier's inverse (0x006acfa0): into
	// the skeleton's space (the rewrite's soldier object sits where the
	// exe's skeleton root does, a metre below the seat).
	PartFrame relative;
	for (size_t r = 0; r < 3; ++r) {
		relative.rotation.rows[r] = soldierRotation.untransform(foundFrame.rotation.rows[r]);
	}
	relative.position = soldierRotation.untransform(foundFrame.position - soldierPosition);
	const IkPath& grips = ikPath;
	const auto target = [&](int side, int bone, int end) {
		if (bone < 0) {
			return;
		}
		anim::IkTarget t;
		t.bone = bone;
		t.end = end;
		const physics::Mat3 local = physics::Mat3::fromYawPitchRoll(grips.grips[side][1]);
		const physics::Mat3 turned = local * relative.rotation;
		const physics::Vec3 at = relative.rotation.transform(grips.grips[side][0]) + relative.position;
		t.target = {turned.rows[0].x, turned.rows[0].y, turned.rows[0].z, 0, turned.rows[1].x, turned.rows[1].y,
			turned.rows[1].z, 0, turned.rows[2].x, turned.rows[2].y, turned.rows[2].z, 0, at.x, at.y, at.z, 1};
		const physics::Vec3 p = relative.rotation.transform(grips.grips[side][2]);
		t.pole = {p.x, p.y, p.z};
		targets.push_back(t);
	};
	target(0, arms.leftBone, arms.leftEnd);
	target(1, arms.rightBone, arms.rightEnd);
	return !targets.empty();
}

// An effect event N of the held weapon's animation (0x0061a4e0 per
// EffectBundle under the weapon): the bundles whose startOnEffects
// (template +0x454) has bit 9 + N start, placed by their offset from the
// weapon where its rounds leave (the muzzle's spot). stopOnEffects (+0x458)
// would end a looping one; the rewrite's effects are one-shot. A bundle
// already running (+0x18e) isn't started again unless the template's
// +0x3f4 is below 0; the rewrite doesn't track it.
void GameWorld::startEffectsOn(const Player& player, int effect)
{
	const world::ObjectTemplate* weapon = m_templates.find(player.weaponTemplate);
	if (!weapon) {
		return;
	}
	const float look = lookYaw(player);
	const float pitch = soldierLookPitch(player.input.aimPitch);
	const physics::Mat3 turn = physics::Mat3::fromYawPitchRoll({look, -pitch, 0});
	const physics::Vec3 origin = player.body.position + physics::Vec3 {0, 0.6f, 0} + turn.transform({0, 0, 0.5f});
	startWeaponEffects(weapon->name(), origin, turn, effect);
}

void GameWorld::startWeaponEffects(const std::string& weaponName, const physics::Vec3& origin, const physics::Mat3& turn,
	int effect)
{
	const world::ObjectTemplate* weapon = m_templates.find(weaponName);
	if (!weapon) {
		return;
	}
	const uint32_t bit = 1u << (9 + effect);
	const std::function<void(const world::ObjectTemplate&, const physics::Vec3&, int)> visit =
		[&](const world::ObjectTemplate& t, const physics::Vec3& offset, int depth) {
			if (depth > 8) {
				return;
			}
			for (const world::ChildTemplate& child : t.children()) {
				const world::ObjectTemplate* ct = m_templates.find(child.name);
				if (!ct) {
					continue;
				}
				const physics::Vec3 at = offset + physics::Vec3 {child.position.x, child.position.y, child.position.z};
				if (sameName(ct->typeName(), "EffectBundle")) {
					const uint32_t start = static_cast<uint32_t>(
						integer(*ct, "setStartOnEffects", integer(*ct, "startOnEffects", 0)));
					if (start & bit) {
						m_effects.spawn(ct->name(), origin + turn.transform(at), turn);
						bundleCameraShake(ct->name(), origin + turn.transform(at));
					}
				}
				visit(*ct, at, depth + 1);
			}
		};
	visit(*weapon, {}, 0);
}

void GameWorld::setAnimationSystems(anim::AnimationSystems* systems, AnimationLoader load)
{
	m_animationSystems = systems;
	m_loadAnimationSystem = std::move(load);
}

// What the weapon in hand sends its systems: the zoom, the reload's start and
// the shots since the last step (taken here).
void GameWorld::weaponAnimationInput(Player& player, anim::AnimationInput& input)
{
	if (player.zoomed) {
		input.messages |= 4; // the shipped body graph's zoom message
	}
	// The reload message once, as the reload starts (0x005e0fd0's kind 3;
	// see PlayerCamera::tick).
	const bool reloading = player.weapon && player.weapon->reloading();
	if (reloading && !player.reloadingWas && player.weapon->settings().reloadAmount == 0) {
		input.pulses |= 2;
		// ThrownAnimationComp's reload (0x005e1410): the system reset first.
		if (player.weapon->settings().thrown && player.weaponAnimation) {
			player.weaponAnimation->reset();
		}
	}
	player.reloadingWas = reloading;
	if (player.fired) {
		if (!player.weapon || !player.weapon->settings().loopingFire) {
			input.pulses |= 1; // fire
		}
		player.fired = false;
	}
	if (player.weapon) {
		input.pulses |= player.weapon->animationPulses() & ~1u;
		input.messages |= player.weapon->animationMessages();
	}
}

// The held weapon's own system (animationSystem3P) a step on.
void GameWorld::stepWeaponAnimation(Player& player, const anim::AnimationInput& input, float seconds)
{
	if (player.weaponAnimation) {
		player.weaponAnimation->update(input, seconds);
		// The weapon's effect events (0x2c + N) go down its tree (the base
		// handler 0x0063ca60 passes each event to the children's slot
		// 0x100); an EffectBundle (vtable 0x0097b658's 0x0061a4e0) starts
		// when its startOnEffects has bit 9 + N (1 << (event - 0x23)).
		for (const anim::AnimationState::FiredEvent& event : player.weaponAnimation->takeEvents()) {
			if (event.type == anim::Bundle::EffectEvent && event.id >= 0 && event.id < 10) {
				startEffectsOn(player, event.id);
			}
		}
	}
}

// What the soldier's animation systems see (the soldier's state the
// triggers read, 0x008b9...): pose, messages, the movement's direction in
// the soldier's frame, speed and turn rate.
void GameWorld::stepAnimation(Player& player, float seconds)
{
	// The footstep set (0x007fda00 -> 0x007fd840): on a ladder 0x19c8; on
	// the ground or swimming (the response's +0xf9, stance 3) the material
	// of the last collision event (the soldier's +0x32c through its +0x18c
	// slot 0x60, 0x0063a0f0: the terrain's or the object's face's); in the
	// air the set stays.
	if (player.ladder >= 0) {
		player.footstepMaterial = 0x19c8u;
	} else if (player.body.onGround() || player.body.stance == 3) {
		player.footstepMaterial = player.contactMaterial;
	}
	if (!player.bodyAnimation) {
		return;
	}
	anim::AnimationInput input;
	// The movement the systems see is the node's reported velocity (slot
	// 0x64, the measured displacement; the node has no getter for its
	// integrated one, which holds a pending push into the floor) relative
	// to a moving floor: a soldier held still on a slope or on a moving
	// Titan stands instead of walking on the spot.
	const physics::Vec3 m = player.body.animationVelocity();
	const float speed = std::sqrt(m.x * m.x + m.z * m.z);
	// Third person (+0x2f0 == 1) takes the unscaled horizontal speed
	// (0x005ef56a skips crouch/prone scaling outside first person; 3p has
	// its own 3p_crouch_move and 3p_prone_move value holders).
	input.speed = speed;
	const SoldierAnimationDirection direction = soldierAnimationDirection(m, lookYaw(player));
	input.forward = direction.forward;
	input.side = direction.side;
	// The up value (0x005ef250 / 0x005eef80): the jump state; standing (or
	// on a ladder) 0. The jump and land sounds are the footstep set's
	// (0x007fd970, see playAnimationSound). It reads the same measured
	// velocity (0x005ef4b7 passes slot 0x64's), so a hop of a centimetre or
	// two off a seam or an edge falls too slowly to start a landing.
	{
		const float velocity[3] = {m.x, m.y, m.z};
		const physics::Vec3 feet = player.body.position - physics::Vec3 {0, 1, 0};
		const uint32_t self = player.object;
		anim::SoldierJumpAnimation::Sound sound;
		uint32_t landedOn = player.contactMaterial;
		input.upSpeed = player.jumpAnimation.update(player.body.onGround() || player.ladder >= 0, velocity,
			[this, feet, self, &landedOn](const float way[3]) {
				return groundMaterialAlong(feet, feet + physics::Vec3 {way[0], way[1], way[2]}, self, landedOn);
			},
			sound);
		if (sound == anim::SoldierJumpAnimation::Sound::Land) {
			// The landing (0x005ef250): the ray's material becomes the
			// soldier's +0x32c (the footstep set's next material), and the
			// sound plays through 0x007fdcd0 only for the local player
			// (player slot 0x1bc, 0x00591510: the PlayerManager's local one,
			// slot 0x30, in a first-person view, its camera's kind 1 or 2;
			// the rewrite has no view kinds).
			player.contactMaterial = landedOn;
			if (player.id == localPlayer()) {
				playAnimationSound(player, 0);
			}
		} else if (sound != anim::SoldierJumpAnimation::Sound::None) {
			playAnimationSound(player, 0);
		}
	}
	input.movementSeconds = seconds;
	// TurnTrigger's value: the soldier's rotational velocity in degrees per
	// second (at most 1499, 0x0058a6d0) times 0.01 (0x005ef250).
	float turn = player.body.yawDegrees - player.lastYaw;
	turn = std::remainder(turn, 360.0f);
	input.turn = std::clamp(turn / seconds, -1499.0f, 1499.0f) * 0.01f;
	player.lastYaw = player.body.yawDegrees;
	input.pose = static_cast<int>(player.input.pose);
	weaponAnimationInput(player, input);
	player.bodyAnimation->update(input, seconds);
	if (player.weapon) { // its own shots in place of the body's
		input.pulses = (input.pulses & ~1u) | player.weapon->animationPulses();
	}
	stepWeaponAnimation(player, input, seconds);
	// The body's events go to the soldier's handler (0x00587b90): sound 0
	// (event 0x36) plays the footstep set's sound through 0x007fd970 (its
	// slot 3, else 0; see playAnimationSound). The shipped soldier and
	// weapon systems declare it on the jump bundles only.
	for (const anim::AnimationState::FiredEvent& event : player.bodyAnimation->takeEvents()) {
		if (event.type == anim::Bundle::SoundEvent && event.id == 0) {
			playAnimationSound(player, 0);
		}
	}
	// The movement sound (0x007fda00, from the soldier's update 0x0058d350;
	// apart from the animation's sound events above): on a ladder, on the
	// ground (the response's +0xf9) or swimming; elsewhere it returns before
	// the cycle's half is kept. The walk cycle (0x005ef7f0) by the
	// soldier's view (+0x2f0: 0 first person, 1 third, as the template's
	// 1P then 3P systems at +0x2c4 / +0x2cc): in first person the held
	// weapon's first-person system (+0x188 slot 0x14(+0x218) -> component
	// slot 0x18(0) -> 0x1c), else the soldier's own, which the view hands
	// over (setFirstPersonWalkCycle); otherwise the weapon's 3p system,
	// else the body's; see soldierStepCycle for the fallbacks.
	const bool onLadder = player.ladder >= 0;
	const bool firstPersonCycle = std::exchange(player.firstPersonCycleSet, false);
	if (onLadder || player.body.onGround() || player.body.stance == 3) {
		float length = -1, time = -1;
		if (firstPersonCycle) {
			// Seen in first person: the first-person systems' cycle (their
			// forward run plays slower than the third-person one's).
			length = player.firstPersonCycle[0];
			time = player.firstPersonCycle[1];
		} else if (const anim::AnimationState* cycle = player.weaponAnimation ? player.weaponAnimation.get()
				: player.bodyAnimation.get()) {
			cycle->walkCycle(length, time);
		}
		soldierStepCycle(length, time, onLadder, m_time);
		const physics::Vec3& moved = player.body.measuredVelocity;
		const float movedSpeed = std::sqrt(moved.x * moved.x + moved.y * moved.y + moved.z * moved.z);
		// Swimming it sets the set's slot 6 / 7 sound going instead (slot
		// 0x1c); the rewrite has no swim steps.
		if (player.footsteps.step(length, time, movedSpeed) && player.body.stance != 3) {
			if (footstepTrace() && player.id == localPlayer()) {
				std::printf("footstep cycle: tick=%u length=%.3f time=%.3f speed=%.2f firstPerson=%d\n", m_ticks, length, time,
					movedSpeed, firstPersonCycle ? 1 : 0);
			}
			playMovementSound(player);
		}
	}
	// The pose, kept for drawing, hits and the weapon's parts.
	if (const anim::Skeleton* skeleton = player.skeleton) {
		anim::LocalPose& pose = player.pose;
		if (pose.rotations.size() != skeleton->nodes.size()) {
			pose = anim::setupPose(*skeleton);
		}
		std::vector<bool> touched;
		player.bodyAnimation->apply(*skeleton, pose, touched);
		if (player.weaponAnimation) {
			player.weaponAnimation->apply(*skeleton, pose, touched);
		}
		player.worldPose = anim::worldMatrices(*skeleton, pose,
			soldierAimBend(skeleton->nodes.size(), aimPitchOf(player.id), player.control.twist(), player.body.stance));
	}
}

GameWorld::RemoteSoldier* GameWorld::startRemoteSoldier(uint32_t object)
{
	const world::Object* soldier = m_objects.find(object);
	const world::ObjectTemplate* t = soldier ? soldier->objectTemplate() : nullptr;
	if (!t || !m_animationSystems || !m_loadAnimationSystem) {
		return nullptr;
	}
	RemoteSoldier& remote = m_remoteSoldiers[object];
	if (!remote.started) {
		// As a soldier's set-up (spawnSoldier): skeleton3P, its mesh nodes
		// for the weapon's parts, the body's animationSystem3P.
		remote.started = true;
		const auto path = t->settings().find("skeleton3P");
		remote.skeleton = path != t->settings().end() ? m_animationSystems->skeleton(path->second) : nullptr;
		if (remote.skeleton) {
			for (int part = 1; part <= 16; ++part) {
				remote.weaponNodes.push_back(remote.skeleton->find("mesh" + std::to_string(part)));
			}
		}
		const auto body = t->settings().find("animationSystem3P");
		if (const anim::AnimationSystemTemplate* system = body != t->settings().end() ? m_loadAnimationSystem(body->second) : nullptr) {
			remote.body = std::make_unique<anim::AnimationState>(*m_animationSystems, *system);
		}
		remote.lastYaw = soldier->rotation().x;
		// Its hit capsules, as spawnSoldier reads them (the client's rounds
		// hit the others' soldiers for their impact effects).
		for (int index = 0; remote.skeleton; ++index) {
			const auto it = t->settings().find("skeletonCollisionBone." + std::to_string(index));
			if (it == t->settings().end()) {
				break;
			}
			char bone[64] = {};
			unsigned material = 0;
			HitBone hitBone {};
			if (std::sscanf(it->second.c_str(), "%63s %u %f/%f/%f %f %f", bone, &material, &hitBone.offset.x,
					&hitBone.offset.y, &hitBone.offset.z, &hitBone.radius, &hitBone.length)
				== 7) {
				hitBone.node = remote.skeleton->find(bone);
				hitBone.material = material;
				remote.hitBones.push_back(hitBone);
			}
		}
	}
	return &remote;
}

// The seat's (or the ladder container's) system for a remote soldier: a
// new path starts it and the pose over (as poseSeated / poseOnLadder).
bool GameWorld::remoteSeatSystem(RemoteSoldier& remote, const std::string& path)
{
	if (remote.seatPath != path) {
		remote.seatPath = path;
		remote.seat.reset();
		if (!path.empty()) {
			if (const anim::AnimationSystemTemplate* system = m_loadAnimationSystem(path)) {
				remote.seat = std::make_unique<anim::AnimationState>(*m_animationSystems, *system);
			}
		}
		if (remote.skeleton) {
			remote.pose = anim::setupPose(*remote.skeleton);
		}
	}
	return remote.seat && remote.skeleton;
}

// Off the seat or the ladder: the body's system again, the weapon in hand.
void GameWorld::leaveRemoteSeat(RemoteSoldier& remote, world::Object& soldier)
{
	if (!remote.seatPath.empty() || remote.seat) {
		remote.seat.reset();
		remote.seatPath.clear();
		if (remote.skeleton) {
			remote.pose = anim::setupPose(*remote.skeleton);
		}
	}
	remote.onLadder = false;
	if (remote.hiddenBySeat) {
		remote.hiddenBySeat = false;
		soldier.setHidden(false);
	}
}

// The weapon in a remote soldier's hands ("" none).
void GameWorld::holdRemoteWeapon(RemoteSoldier& remote, const world::Object& soldier, const std::string& name)
{
	if (name == remote.weaponName) {
		return;
	}
	// The weapon in hand changed (selectItem's object, 0x00582xxx): its
	// object and its animationSystem3P.
	remote.weaponName = name;
	remote.rounds = -1; // its magazine starts full
	remote.reloadLeft = 0;
	remote.burstLeft = 0;
	if (remote.weaponObject) {
		m_objects.remove(remote.weaponObject);
		remote.weaponObject = 0;
	}
	remote.weapon.reset();
	if (world::ObjectTemplate* held = name.empty() ? nullptr : m_templates.find(name)) {
		if (world::Object* made = m_objects.create(held, soldier.position(), soldier.rotation())) {
			remote.weaponObject = made->id();
		}
		const auto path = held->settings().find("animationSystem3P");
		if (const anim::AnimationSystemTemplate* weapon = path != held->settings().end() ? m_loadAnimationSystem(path->second) : nullptr) {
			remote.weapon = std::make_unique<anim::AnimationState>(*m_animationSystems, *weapon);
		}
		loadRecoil(*held, remote.recoil, remote.recoilGraph, remote.recoilUp, remote.recoilLeftRight);
		remote.deviation = SoldierDeviation::fromTemplate(*held);
	} else {
		remote.deviation = {};
	}
}

void GameWorld::placeRemoteWeapon(const RemoteSoldier& remote, const world::Object& soldier)
{
	if (world::Object* held = remote.weaponObject ? m_objects.find(remote.weaponObject) : nullptr) {
		held->setPosition(soldier.position());
		held->setRotation(soldier.rotation());
		held->setHidden(soldier.hidden());
	}
}

void GameWorld::animateRemoteSeated(uint32_t object, uint32_t vehicle, int seatIndex, float bodyYaw, float seconds,
	bool ducking, const std::string& weapon)
{
	RemoteSoldier* started = startRemoteSoldier(object);
	world::Object* soldier = m_objects.find(object);
	const world::Object* carrier = vehicle ? m_objects.find(vehicle) : nullptr;
	if (!started || !soldier) {
		return;
	}
	RemoteSoldier& remote = *started;
	if (!carrier || !carrier->objectTemplate()) {
		// The vehicle isn't here (out of our scope: 0x0057bb10 hides its
		// tree, the seat's soldier with it): neither is he.
		holdRemoteWeapon(remote, *soldier, {});
		remote.hiddenBySeat = true;
		soldier->setHidden(true);
		remote.worldPose.clear();
		return;
	}
	remote.onLadder = false;
	const VehicleLayout& layout = vehicleLayout(*carrier->objectTemplate());
	const SeatLayout* seat = seatIndex >= 0 && static_cast<size_t>(seatIndex) < layout.seats.size()
		? &layout.seats[static_cast<size_t>(seatIndex)]
		: nullptr;
	// A personal parachute's rider hangs under it, shown (rideParachute's seat).
	SeatLayout chute;
	if (sameName(carrier->objectTemplate()->typeName(), "Parachute") && number(*carrier->objectTemplate(), "isPod", 0) == 0) {
		chute = parachuteSeat(*carrier->objectTemplate());
		seat = &chute;
	}
	// 0x00587a30: Ry(+0x25c) x the seat's matrix (the seat's turn on the
	// vehicle's), the seat riding the turret that carries it (seatMount:
	// the carrier seat's yaw bundle about its pivot, the bundle's turn as
	// its ghost's RotationalBundle networkable has it, read 0x00602070).
	SeatMount mounted;
	if (seat && seat->seatAnchor.yawSeat >= 0 && static_cast<size_t>(seat->seatAnchor.yawSeat) < layout.seats.size()) {
		const SeatLayout& turret = layout.seats[static_cast<size_t>(seat->seatAnchor.yawSeat)];
		world::Vec3 offset, turn;
		if (!turret.yawBundle.empty() && seatPartPose(vehicle, turret.yawBundle, offset, turn, true)) {
			mounted.turn = physics::Mat3::fromYawPitchRoll({turn.x, 0, 0});
			mounted.at = turret.yawPivot - mounted.turn.transform(turret.yawPivot);
		}
	}
	// The bone part it rides (the mechs' torsospring), as the client's own
	// bundle animation poses it (animateRemoteVehicle).
	if (seat) {
		boneMount(vehicle, seat->seatAnchor, mounted);
	}
	const physics::Mat3& mount = mounted.turn;
	const world::Vec3& turned = carrier->rotation();
	const physics::Mat3 hull = physics::Mat3::fromYawPitchRoll({turned.x, turned.y, turned.z});
	const physics::Mat3 rotation = physics::Mat3::fromYawPitchRoll({bodyYaw, 0, 0})
		* physics::Mat3::fromYawPitchRoll(seat ? seat->rotation : physics::Vec3 {}) * mount * hull;
	// The place is the seat's: a seated soldier is the seat's child
	// (0x005cdd60 hangs him under the seat's object at its place), and a
	// retail server sends his ghost no update while he sits (T6: player
	// 230's soldier ghost 796, none from his EnterVehicle to his
	// ExitVehicle 18 s later; the seat's ghost 929, 52). As poseSeated: the
	// seat's point on the vehicle, the model a metre under it in the seat's
	// frame. The vehicle object stands where its ghost (or our prediction)
	// put it this frame.
	const physics::Vec3 hullAt {carrier->position().x, carrier->position().y, carrier->position().z};
	const physics::Vec3 at = hullAt + hull.transform(mounted.place(seat ? seat->position : physics::Vec3 {}))
		+ rotation.transform({0, -1, 0});
	soldier->setPosition({at.x, at.y, at.z});
	const physics::Vec3 ypr = rotation.yawPitchRoll();
	soldier->setRotation({ypr.x, ypr.y, ypr.z});
	remote.lastYaw = ypr.x;
	// His weapon: in hand or put away by the seat (poseSeated). Its rounds and
	// presses start over when he is back on foot.
	holdRemoteWeapon(remote, *soldier, seat && seat->seatShown && seat->weaponInHand() ? weapon : std::string());
	remote.rounds = -1;
	remote.reloadLeft = 0;
	remote.burstLeft = 0;
	const std::string path = seat ? seat->animationSystem : std::string();
	// A seat that doesn't show its sitter (no seatInformation object: the
	// enter disables him, updateFlags (1, 0)) or has no seatAnimationSystem:
	// he isn't drawn (poseSeated).
	if (!seat || !seat->seatShown || !remoteSeatSystem(remote, path)) {
		remote.hiddenBySeat = true;
		soldier->setHidden(true);
		placeRemoteWeapon(remote, *soldier);
		remote.worldPose.clear();
		return;
	}
	if (remote.hiddenBySeat) {
		remote.hiddenBySeat = false;
		soldier->setHidden(false);
	}
	// The seat's LookAroundTrigger: the body's turn / 360 (poseSeated).
	anim::AnimationInput look;
	look.lookAroundY = std::clamp(std::remainder(bodyYaw / 360.0f, 2.0f), -1.0f, 1.0f);
	// The ghost's ducking reaches the seat's setDucking (0x005ffec0 ->
	// 0x005c7cf0), which sets the seat system's pose (slot 0x28) as on the
	// server (poseSeated).
	look.pose = ducking ? 1 : 0;
	remote.seat->update(look, seconds);
	remote.seat->takeEvents();
	std::vector<bool> touched;
	remote.seat->apply(*remote.skeleton, remote.pose, touched);
	if (remote.weapon) { // in hand over the seat (poseSeated)
		anim::AnimationInput held;
		held.pose = look.pose;
		held.turn = held.lookAroundY = look.lookAroundY;
		remote.weapon->update(held, seconds);
		remote.weapon->takeEvents();
		remote.weapon->apply(*remote.skeleton, remote.pose, touched);
	}
	placeRemoteWeapon(remote, *soldier);
	// The hands on the grips (0x005efc00 each frame, on the client as on the
	// server: the IK object's world matrix, its parts turned as their ghosts
	// turn them). The soldier object stands where the ghost put it. A
	// ducking seat's soldier has its IK off (+0x2ea: the ghost's ducking
	// reaches the seat's setDucking, 0x005ffec0 -> slot 0x12c, 0x005c7cf0,
	// as on the server; 0x005ef250 skips the solve).
	std::vector<anim::IkTarget> targets;
	const physics::Vec3 place {soldier->position().x, soldier->position().y, soldier->position().z};
	if (!remote.weaponObject && !ducking && seatIkTargets(vehicle, remote.skeleton, *seat, rotation, place, targets, true)) {
		remote.worldPose = anim::worldMatricesWithIk(*remote.skeleton, remote.pose, targets);
	} else {
		remote.worldPose = anim::worldMatrices(*remote.skeleton, remote.pose);
	}
}

void GameWorld::animateRemoteSoldier(uint32_t object, const RemoteSoldierState& state, float seconds)
{
	RemoteSoldier* started = startRemoteSoldier(object);
	world::Object* soldier = m_objects.find(object);
	if (!started || !soldier) {
		return;
	}
	RemoteSoldier& remote = *started;
	// On a ladder (0x20000): the container's climb at the networked height.
	if (state.ladder > 0 && static_cast<size_t>(state.ladder) <= m_ladders.size()) {
		Ladder& ladder = m_ladders[static_cast<size_t>(state.ladder - 1)];
		measureLadder(ladder);
		const float y = ladderHeight(ladder, state.ladderPosition);
		const float upSpeed = remote.onLadder && seconds > 0 ? (y - remote.ladderY) / seconds : 0.0f;
		remote.onLadder = true;
		remote.ladderY = y;
		if (world::Object* held = remote.weaponObject ? m_objects.find(remote.weaponObject) : nullptr) {
			held->setPosition(soldier->position());
			held->setHidden(true); // put away (0x005878b0)
		}
		if (!remoteSeatSystem(remote, ladderAnimationPath())) {
			return;
		}
		anim::AnimationInput in;
		float phase = 0;
		ladderPoseInput(ladder, y, upSpeed, in, phase);
		remote.seat->setTimeOverride(phase);
		remote.seat->update(in, seconds);
		remote.seat->takeEvents();
		std::vector<bool> touched;
		remote.seat->apply(*remote.skeleton, remote.pose, touched);
		remote.worldPose = anim::worldMatrices(*remote.skeleton, remote.pose);
		remote.lastYaw = state.yaw;
		return;
	}
	leaveRemoteSeat(remote, *soldier);
	remote.posture = state.pose;
	holdRemoteWeapon(remote, *soldier, state.weapon);
	// Another's deviation, a tick (0x005c3ecf..0x005c3f43: the firearm's
	// update when no input stepped it, an all-zero input, the firing flag,
	// the stance and the zoom); our own is the moves' (main.cpp's).
	if (!state.hasEye && remote.deviation.present) {
		const int stance = state.pose == SoldierPose::Crouch ? 1 : state.pose == SoldierPose::Prone ? 2 : 0;
		remote.deviation.update(0, 0, 0, 0, false, state.firing, SoldierDeviation::stanceIndex(stance, state.onGround, false),
			state.zoomed);
	}
	// Our own soldier's recoil kick (as stepWeaponRecoil): 0x0058a6d0 adds
	// 0x00586140's (the firearm's vt+0x120, the left-right force) to the turn
	// and 0x005861a0's (vt+0x11c, the up force) to +0x270 on whichever machine
	// steps the soldier, the server and our prediction alike: k ticks after
	// the last shot the graph times the forces drawn.
	if (state.own && remote.recoil.hasRecoilForce && !remote.recoilGraph.empty()) {
		remote.ticksSinceShot = std::min(remote.ticksSinceShot + 1, 1000);
		m_ownKickTurn += anim::recoilAt(remote.recoilGraph, remote.ticksSinceShot, remote.recoilForceLeftRight);
		m_ownKickPitch -= anim::recoilAt(remote.recoilGraph, remote.ticksSinceShot, remote.recoilForceUp);
	}
	// stepAnimation's input from the networked state.
	anim::AnimationInput input;
	const physics::Vec3& v = state.velocity;
	const float speed = std::sqrt(v.x * v.x + v.z * v.z);
	const float yaw = state.yaw * 3.14159265f / 180.0f;
	input.speed = speed; // 0x005ef56a scales crouch/prone in first person only
	if (speed > 0.01f) {
		input.forward = (v.x * std::sin(yaw) + v.z * std::cos(yaw)) / speed;
		input.side = (v.x * std::cos(yaw) - v.z * std::sin(yaw)) / speed;
	}
	input.upSpeed = state.onGround ? 0.0f : v.y;
	input.movementSeconds = seconds;
	const float turn = std::remainder(state.yaw - remote.lastYaw, 360.0f);
	input.turn = seconds > 0 ? std::clamp(turn / seconds, -1499.0f, 1499.0f) * 0.01f : 0.0f;
	remote.lastYaw = state.yaw;
	input.pose = static_cast<int>(state.pose);
	if (state.fired) {
		input.pulses |= 1;
	}
	// One begun since the last step may be through within this one.
	bool reloadingNow = state.reloading || (remote.reloadLeft > 0 && !remote.reloadingWas);
	// The look: the muzzle's point and turn (as startEffectsOn's), lower
	// crouched and prone.
	const float eye = state.pose == SoldierPose::Prone ? 0.35f : state.pose == SoldierPose::Crouch ? 1.1f : 1.6f;
	const physics::Mat3 turnTo = physics::Mat3::fromYawPitchRoll({state.yaw, -state.aimPitch, 0});
	const physics::Vec3 feet {soldier->position().x, soldier->position().y, soldier->position().z};
	const physics::Vec3 muzzle = state.hasEye ? state.eye : feet + physics::Vec3 {0, eye, 0} + turnTo.transform({0, 0, 0.5f});
	if (state.remoteFire && !remote.weaponName.empty()) {
		int soundMode = -1; // the fire mode the Fire sound plays (GameAudio::weapons)
		const auto round = [&](WeaponSoundEvent::Kind kind) {
			m_weaponSounds.push_back({kind, state.player, object, remote.weaponName, muzzle, kind == WeaponSoundEvent::Fire ? soundMode : -1});
			if (m_weaponSounds.size() > 256) {
				m_weaponSounds.erase(m_weaponSounds.begin(), m_weaponSounds.end() - 256);
			}
		};
		FireArmSettings& arm = remote.fireArm;
		if (remote.rounds < 0) {
			arm = FireArmSettings {};
			if (const world::ObjectTemplate* held = m_templates.find(remote.weaponName)) {
				arm = FireArmSettings::fromTemplate(*held);
			}
			remote.rounds = arm.magSize > 0 ? arm.magSize : 1;
			remote.presses = state.firePresses;
		}
		// The server's rounds while it fires (0x00595c60 hands them to the
		// firearm's magazine list): a reload done there ends ours.
		if (state.predicted) {
			// After our reload the server's state says the old rounds for up
			// to a round trip: kept off until it rises (its reload done) or a
			// second has gone.
			if (remote.sinceOwnReload >= 0) {
				remote.sinceOwnReload += seconds;
				if (remote.sinceOwnReload > 1.0f || (state.rounds >= 0 && state.rounds > remote.serverRoundsWas)) {
					remote.sinceOwnReload = -1;
				}
			}
			if (remote.reloadLeft > 0 && state.rounds >= 0 && remote.serverRoundsWas >= 0 && state.rounds > remote.serverRoundsWas) {
				remote.reloadLeft = 0; // the server's reload done: its magazine
				remote.rounds = state.rounds;
			}
			if (state.rounds >= 0 && remote.sinceOwnReload < 0 && remote.reloadLeft <= 0
				&& (state.rounds < remote.rounds || !state.firing)) {
				remote.rounds = state.rounds;
			}
			remote.serverRoundsWas = state.rounds;
		} else if (state.firing && state.rounds >= 0) {
			if (state.rounds > remote.rounds) {
				remote.reloadLeft = 0;
			}
			remote.rounds = state.rounds;
		}
		bool pressed = state.firing && !remote.wasFiring;
		if (state.firePresses >= 0 && remote.presses >= 0 && state.firePresses != remote.presses) {
			pressed = true; // a press between two updates (+0x24c)
		}
		remote.presses = state.firePresses;
		remote.wasFiring = state.firing;
		const int mode = state.fireMode >= 0 ? state.fireMode : arm.fireRates.empty() ? kFireAutomatic : arm.fireRates.front();
		soundMode = mode;
		if (pressed && mode != kFireAutomatic) {
			remote.burstLeft = mode == kFireBurst ? std::max(1, arm.burstSize) : 1;
		}
		remote.nextRound = std::max(0.0f, remote.nextRound - seconds);
		if (remote.reloadLeft > 0) {
			remote.reloadLeft -= seconds;
			if (remote.reloadLeft <= 0) {
				remote.reloadLeft = 0;
				remote.rounds = arm.magSize > 0 ? arm.magSize : 1;
				if (state.predicted) {
					remote.sinceOwnReload = 0;
				}
			}
		} else if (remote.nextRound <= 0 && remote.rounds != 0
			&& (mode == kFireAutomatic ? state.firing : remote.burstLeft > 0)) {
			input.pulses |= 1;
			round(WeaponSoundEvent::Fire);
			++remote.shots;
			fireRemoteRound(remote, object, muzzle, turnTo, state.velocity,
				state.hasEye ? state.deviation : remote.deviation.present ? remote.deviation.deviation() : 0.0f);
			if (state.own && remote.recoil.hasRecoilForce) { // the shot's forces (0x005dd3f0)
				const float zoomScale = state.zoomed ? remote.recoil.zoomModifier : 1.0f;
				remote.recoilForceUp = remote.recoilUp.sample(m_random) * zoomScale;
				remote.recoilForceLeftRight = remote.recoilLeftRight.sample(m_random) * zoomScale;
				remote.ticksSinceShot = 0;
			}
			remote.nextRound = arm.roundsPerMinute > 0 ? 60.0f / static_cast<float>(arm.roundsPerMinute) : 0.1f;
			remote.burstLeft = std::max(0, remote.burstLeft - 1);
			if (arm.magSize > 0 && remote.rounds > 0) {
				--remote.rounds;
			}
			// Only ammo.autoReload reloads by itself (0x005f45e0 / 0x005f4a40);
			// the others wait for the server's reload (reloadRemoteSoldier).
			if (remote.rounds == 0 && arm.magSize > 0 && arm.autoReload) {
				remote.reloadLeft = arm.reloadSeconds();
				round(WeaponSoundEvent::Reload);
			}
		}
		reloadingNow = reloadingNow || remote.reloadLeft > 0;
	}
	// The reload message once, as the reload starts (0x005e0fd0's kind 3;
	// see PlayerCamera::tick).
	if (reloadingNow && !remote.reloadingWas) {
		input.pulses |= 2;
		++remote.reloads;
	}
	remote.reloadingWas = reloadingNow;
	if (remote.body) {
		remote.body->update(input, seconds);
		remote.body->takeEvents();
	}
	if (remote.weapon) {
		remote.weapon->update(input, seconds);
		// The weapon's effect events (the muzzle's flash and smoke), as
		// stepAnimation hands them to startEffectsOn.
		for (const anim::AnimationState::FiredEvent& event : remote.weapon->takeEvents()) {
			if (event.type == anim::Bundle::EffectEvent && event.id >= 0 && event.id < 10 && state.muzzleEffects) {
				startWeaponEffects(remote.weaponName, muzzle, turnTo, event.id);
			}
		}
	}
	if (remote.skeleton && remote.body) {
		if (remote.pose.rotations.size() != remote.skeleton->nodes.size()) {
			remote.pose = anim::setupPose(*remote.skeleton);
		}
		std::vector<bool> touched;
		remote.body->apply(*remote.skeleton, remote.pose, touched);
		if (remote.weapon) {
			remote.weapon->apply(*remote.skeleton, remote.pose, touched);
		}
		// The model turns by the body's yaw; the look's twist past it and
		// the aim bend the spine.
		const float twist = std::remainder(state.yaw - soldier->rotation().x, 360.0f);
		remote.worldPose = anim::worldMatrices(*remote.skeleton, remote.pose,
			soldierAimBend(remote.skeleton->nodes.size(), state.aimPitch, twist, static_cast<int>(state.pose)));
	}
	placeRemoteWeapon(remote, *soldier);
}

bool GameWorld::remoteWeapon(uint32_t object, RemoteWeapon& out) const
{
	const auto it = m_remoteSoldiers.find(object);
	if (it == m_remoteSoldiers.end() || it->second.weaponName.empty()) {
		return false;
	}
	out.shots = it->second.shots;
	out.reloads = it->second.reloads;
	out.reloading = it->second.reloadLeft > 0;
	out.rounds = it->second.rounds;
	return true;
}

void GameWorld::removeRemoteSoldier(uint32_t object)
{
	const auto it = m_remoteSoldiers.find(object);
	if (it == m_remoteSoldiers.end()) {
		return;
	}
	if (it->second.weaponObject) {
		m_objects.remove(it->second.weaponObject);
	}
	if (it->second.hiddenBySeat) {
		if (world::Object* soldier = m_objects.find(object)) {
			soldier->setHidden(false);
		}
	}
	m_remoteSoldiers.erase(it);
}

namespace {

// Whether a projectile template has a networkable info (its vt+0x88 -> +0x14).
bool networkedRound(const world::ObjectTemplate& t)
{
	const auto info = t.settings().find("networkableInfo");
	return info != t.settings().end() && !info->second.empty();
}

} // namespace

void GameWorld::buildUpOwnShots(uint32_t object, uint32_t& seen, DeviationBuildUp& build) const
{
	const auto it = m_remoteSoldiers.find(object);
	if (it == m_remoteSoldiers.end() || it->second.weaponName.empty()) {
		return;
	}
	const RemoteSoldier& remote = it->second;
	const world::ObjectTemplate* round = m_templates.find(remote.fireArm.projectileTemplate);
	const bool made = round && (!networkedRound(*round) || flag(*round, "localPredictOnClient", false));
	for (; made && seen < remote.shots; ++seen) {
		for (int i = 0; i < remote.fireArm.batchSize; ++i) {
			build.fired();
		}
	}
	seen = remote.shots;
}

// A remote soldier's round on a joined client: FireComp's fire (0x005f31d0)
// makes each projectile through 0x005f2bb0 when the template has no
// networkable info (its vt+0x88 -> +0x14 empty), on the server, or for a
// client's own networked projectile it predicts (0x005f1440); the others'
// networked ones come as ghosts (launchRemoteProjectile). So a client
// makes the bullets and shells of everyone's firing itself, with their
// tracers (the fire comp's +0x78 count, the first round with one), from
// the muzzle along the networked aim, fire.batchSize of them a round, each
// straying (0x005f5540) and building the client's own deviation up as
// GameWorld::fire's do. A networked one leaves an empty place in the batch
// (0x005f3659), which 0x005f5540 skips: no build-up either.
void GameWorld::fireRemoteRound(RemoteSoldier& remote, uint32_t object, const physics::Vec3& muzzle,
	const physics::Mat3& turn, const physics::Vec3& velocity, float deviation)
{
	const FireArmSettings& arm = remote.fireArm;
	if (arm.projectileTemplate.empty()) {
		return;
	}
	const world::ObjectTemplate* t = m_templates.find(arm.projectileTemplate);
	if (!t) {
		return;
	}
	if (networkedRound(*t)) {
		return; // the server's ghost brings it
	}
	const ProjectileSettings* settings = projectileFor(arm.projectileTemplate);
	if (!settings) {
		return;
	}
	const physics::Vec3 right = turn.transform({1, 0, 0}), up = turn.transform({0, 1, 0});
	for (int index = 0; index < arm.batchSize; ++index) {
		physics::Vec3 direction = turn.transform({0, 0, 1});
		float alongUp = 0, alongRight = 0;
		const bool strays = batchDeviation(remote.deviation.fire, index > 0, deviation, alongUp, alongRight);
		remote.deviation.fire.fired();
		if (strays) {
			direction = deviateVelocity(direction, right, up, 1, 1, alongUp, alongRight);
			direction = direction * (1 / std::sqrt(physics::lengthSquared(direction)));
		}
		Projectile p;
		p.visual = true;
		p.origin = muzzle;
		p.position = muzzle;
		p.velocity = velocity + direction * arm.velocity;
		p.settings = settings;
		p.timeLeft = settings->timeToLive.sample(m_random);
		p.shooter = object;
		p.yaw = std::atan2(direction.x, direction.z) * 57.29578f;
		p.keepProjectiles = arm.keepProjectiles;
		if (!settings->tracerGeometry.empty() && --remote.tracerCount < 1) {
			remote.tracerCount = settings->tracerInterval;
			p.tracer = true;
			p.tracerStart = p.origin;
		}
		p.serial = ++m_projectileSerial;
		m_projectiles.push_back(p);
	}
}

bool GameWorld::fireRemoteSeatRound(uint32_t vehicle, int seat, const std::string& weapon, const physics::Vec3& velocity,
	int& barrel, int& tracerCount, physics::Vec3* muzzle, DeviationBuildUp* deviation, bool zoomed)
{
	const world::Object* object = m_objects.find(vehicle);
	if (!object || !object->objectTemplate() || seat < 0) {
		return false;
	}
	const VehicleLayout& tree = vehicleLayout(*object->objectTemplate());
	if (static_cast<size_t>(seat) >= tree.seats.size()) {
		return false;
	}
	const SeatLayout& layout = tree.seats[static_cast<size_t>(seat)];
	const auto found = std::find_if(layout.weapons.begin(), layout.weapons.end(),
		[&](const SeatWeapon& w) { return sameName(w.weapon, weapon); });
	if (found == layout.weapons.end()) {
		return false;
	}
	// The bundles as the server turned them (yaw x; the pitch bundle's y is
	// down positive, partPose's convention).
	const auto bundle = [&](const std::string& part, bool yaw) {
		world::Vec3 offset, rotation;
		if (part.empty() || !seatPartPose(vehicle, part, offset, rotation, true)) {
			return 0.0f;
		}
		return yaw ? rotation.x : -rotation.y;
	};
	const float gunYaw = bundle(layout.yawBundle, true);
	const float gunPitch = bundle(layout.pitchBundle, false);
	// The turret it rides (the carrier seat's yaw bundle about its pivot)
	// and the bone part above it (seatMount, from the ghosts here).
	SeatMount mount;
	if (layout.gunAnchor.yawSeat >= 0 && static_cast<size_t>(layout.gunAnchor.yawSeat) < tree.seats.size()) {
		const SeatLayout& carrier = tree.seats[static_cast<size_t>(layout.gunAnchor.yawSeat)];
		mount.turn = physics::Mat3::fromYawPitchRoll({bundle(carrier.yawBundle, true), 0, 0});
		mount.at = carrier.yawPivot - mount.turn.transform(carrier.yawPivot);
	}
	boneMount(vehicle, layout.gunAnchor, mount);
	physics::Vec3 position {object->position().x, object->position().y, object->position().z};
	physics::Mat3 hull = physics::Mat3::fromYawPitchRoll({object->rotation().x, object->rotation().y, object->rotation().z});
	if (const Body* body = findBody(vehicle)) {
		position = body->body.position;
		hull = body->body.rotation;
	}
	const SeatMount worldFrame {hull, position};
	std::optional<SeatMount> launchFrame;
	if (!found->fireInCameraDof) {
		launchFrame = seatWeaponFrame(*object, seat, worldFrame, *found, barrel, true);
	} else if (!found->fireInCameraDofLocked) {
		launchFrame = seatCameraFrame(*object, tree, seat, std::max(found->startCameraId, 0), worldFrame, true);
	}
	const physics::Vec3 origin = launchFrame
		? launchFrame->place(found->hasStartPosition ? found->startPosition : physics::Vec3 {0, 0, 1})
		: worldFrame.place(mount.place(seatGunOrigin(layout, *found, gunYaw, gunPitch, barrel)));
	if (muzzle) {
		*muzzle = origin;
	}
	const world::ObjectTemplate* firearm = m_templates.find(found->weapon);
	if (!firearm) {
		return false;
	}
	const FireArmSettings arm = FireArmSettings::fromTemplate(*firearm);
	const world::ObjectTemplate* round = arm.projectileTemplate.empty() ? nullptr : m_templates.find(arm.projectileTemplate);
	if (!round) {
		return false;
	}
	if (networkedRound(*round)) {
		return false; // the server's ghost brings it (launchRemoteProjectile)
	}
	const ProjectileSettings* settings = projectileFor(arm.projectileTemplate);
	if (!settings) {
		return false;
	}
	const float yaw = (layout.frameYaw + gunYaw) * 3.14159265f / 180.0f;
	const float pitch = (gunPitch + layout.restPitch) * 3.14159265f / 180.0f;
	const physics::Vec3 local {std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
	physics::Vec3 straight = (mount.turn * hull).transform(local);
	if (launchFrame) {
		const auto& forward = launchFrame->turn.rows[2];
		straight = forward * (1 / std::sqrt(physics::lengthSquared(forward)));
	}
	const float across = std::sqrt(straight.x * straight.x + straight.z * straight.z);
	const physics::Vec3 right =
		across > 1e-4f ? physics::Vec3 {straight.z / across, 0, -straight.x / across} : physics::Vec3 {1, 0, 0};
	const physics::Vec3 up = physics::cross(straight, right);
	// The batch leaves one frame (0x005f31d0 takes it before its loop) and
	// strays by the client's own deviation (0x005f5540, as fireSeatWeapon):
	// the main round by what it was before the batch, 0 zoomed (0x005dedb0).
	const float mainDeviation = deviation && !zoomed ? deviation->deviation() : 0.0f;
	for (int index = 0; index < arm.batchSize; ++index) {
		physics::Vec3 direction = straight;
		if (deviation) {
			float alongUp = 0, alongRight = 0;
			const bool strays = batchDeviation(*deviation, index > 0, mainDeviation, alongUp, alongRight);
			deviation->fired();
			if (strays) {
				direction = deviateVelocity(direction, right, up, 1, 1, alongUp, alongRight);
				direction = direction * (1 / std::sqrt(physics::lengthSquared(direction)));
			}
		}
		Projectile p;
		p.visual = true;
		p.origin = origin;
		p.position = origin;
		p.velocity = velocity + direction * arm.velocity;
		p.settings = settings;
		p.timeLeft = settings->timeToLive.sample(m_random);
		p.shooter = vehicle;
		p.yaw = std::atan2(direction.x, direction.z) * 57.29578f;
		p.keepProjectiles = arm.keepProjectiles;
		if (!settings->tracerGeometry.empty() && --tracerCount < 1) {
			tracerCount = settings->tracerInterval;
			p.tracer = true;
			p.tracerStart = p.origin;
		}
		p.serial = ++m_projectileSerial;
		m_projectiles.push_back(p);
	}
	return true;
}

void GameWorld::explodeEffects(const physics::Vec3& at, const ProjectileSettings& settings, const physics::Vec3* up,
	uint32_t hitObject)
{
	if (!settings.endEffect.empty()) {
		m_effects.spawn(settings.endEffect, at, up ? standingOn(*up) : physics::Mat3 {});
	}
	ambientExplosion(at); // the triggers' event 8 (0x005a6e70)
	// The client's game logic slot 0xe8 (0x004cc4c0) hands the detonation
	// to the blast shake as the server's does (explode); an EMP doesn't.
	if (!settings.emp) {
		ShakeSource shake;
		shake.at = at;
		shake.material = settings.explosionMaterial;
		shake.radius = settings.explosionRadius;
		shake.damage = settings.explosionDamage;
		shake.force = settings.explosionForce;
		// shortcut: a remote round doesn't carry its shooter here, so it counts as instigated (x 1, not x 0.1); send the owner if unowned rounds matter.
		shake.instigated = true;
		shake.hitObject = hitObject;
		cameraShake(shake);
	}
}

void GameWorld::reloadRemoteSoldier(uint32_t object, int serverRounds, int player)
{
	const auto it = m_remoteSoldiers.find(object);
	if (it == m_remoteSoldiers.end() || it->second.weaponName.empty()) {
		return;
	}
	RemoteSoldier& remote = it->second;
	const FireArmSettings& arm = remote.fireArm;
	// 0x00595c60 first hands the firearm the server's rounds (all groups'
	// fields with mask 0x10000), then the reload message goes to it; a
	// firearm reloading or full refuses it (FireArm::startReload).
	if (serverRounds >= 0 && remote.reloadLeft <= 0) {
		remote.rounds = serverRounds;
	}
	if (remote.reloadLeft > 0 || arm.magSize <= 0 || (remote.rounds >= arm.magSize && remote.rounds >= 0)) {
		return;
	}
	remote.reloadLeft = arm.reloadSeconds();
	remote.burstLeft = 0;
	const world::Object* soldier = m_objects.find(object);
	const physics::Vec3 at = soldier ? physics::Vec3 {soldier->position().x, soldier->position().y, soldier->position().z}
									 : physics::Vec3 {};
	m_weaponSounds.push_back({WeaponSoundEvent::Reload, player, object, remote.weaponName, at});
	if (m_weaponSounds.size() > 256) {
		m_weaponSounds.erase(m_weaponSounds.begin(), m_weaponSounds.end() - 256);
	}
}

void GameWorld::launchRemoteProjectile(uint32_t ghostObject, const std::string& projectileTemplate, const physics::Vec3& at,
	const physics::Vec3& velocity)
{
	const ProjectileSettings* settings = projectileFor(projectileTemplate);
	if (!settings || hasRemoteProjectile(ghostObject)) {
		return;
	}
	Projectile p;
	p.visual = true;
	p.ghostObject = ghostObject;
	p.origin = at;
	p.position = at;
	p.velocity = velocity;
	p.settings = settings;
	// Its end is the server's (the ghost going), not a fuse of its own.
	p.timeLeft = 1e9f;
	p.yaw = std::atan2(velocity.x, velocity.z) * 57.29578f;
	p.serial = ++m_projectileSerial;
	m_projectiles.push_back(p);
}

bool GameWorld::launchProjectile(const std::string& projectileTemplate, const physics::Vec3& at,
	const physics::Vec3& velocity, int player)
{
	const ProjectileSettings* settings = projectileFor(projectileTemplate);
	if (!settings) {
		return false;
	}
	Projectile p;
	p.origin = at;
	p.position = at;
	p.velocity = velocity;
	p.settings = settings;
	p.timeLeft = settings->timeToLive.sample(m_random);
	p.yaw = std::atan2(velocity.x, velocity.z) * 57.29578f;
	if (const Player* owner = findPlayer(player)) {
		p.player = owner->id;
		p.team = owner->team;
		p.shooter = owner->object;
	}
	p.serial = ++m_projectileSerial;
	m_projectiles.push_back(p);
	return true;
}

bool GameWorld::hasRemoteProjectile(uint32_t ghostObject) const
{
	return std::any_of(m_projectiles.begin(), m_projectiles.end(),
		[ghostObject](const Projectile& p) { return p.alive && p.ghostObject == ghostObject; });
}

bool GameWorld::stickRemoteProjectile(uint32_t ghostObject, uint32_t target, const physics::Vec3& local, const physics::Vec3& up)
{
	for (Projectile& p : m_projectiles) {
		if (!p.alive || p.ghostObject != ghostObject) {
			continue;
		}
		p.stuck = true;
		p.resting = true;
		p.velocity = {};
		p.acceleration = {};
		p.stuckTo = target;
		if (target) {
			p.stuckLocal = local;
			p.stuckLocalNormal = up;
			if (!rideStuck(p)) {
				p.stuckTo = 0; // its parent isn't here: where the ghost put it
			}
		} else {
			p.position = local;
			p.stuckNormal = up;
		}
		p.tracerHit = true;
		p.tracerStart = p.position;
		return true;
	}
	return false;
}

bool GameWorld::remoteProjectileStuck(uint32_t ghostObject) const
{
	return std::any_of(m_projectiles.begin(), m_projectiles.end(),
		[ghostObject](const Projectile& p) { return p.alive && p.ghostObject == ghostObject && p.stuck; });
}

void GameWorld::moveRemoteProjectile(uint32_t ghostObject, const physics::Vec3& at, const physics::Vec3* velocity)
{
	for (Projectile& p : m_projectiles) {
		if (p.alive && p.ghostObject == ghostObject) {
			if (p.stuck) {
				return; // placed by its StickyProjectile event (0x0050f5d0 stops its physics)
			}
			p.position = at;
			if (velocity) {
				p.velocity = *velocity;
				p.resting = false;
			}
			return;
		}
	}
}

void GameWorld::endRemoteProjectile(uint32_t ghostObject)
{
	for (Projectile& p : m_projectiles) {
		if (p.alive && p.ghostObject == ghostObject) {
			p.alive = false;
			if (p.settings && (p.settings->explosionRadius > 0 || !p.settings->endEffect.empty())) {
				explodeEffects(p.position, *p.settings);
			}
		}
	}
}

bool GameWorld::skeletonPose(uint32_t object, const anim::Skeleton& skeleton, std::vector<anim::Matrix>& world)
{
	// A worn kit's mesh is skinned to its wearer's skeleton.
	for (const auto& wearer : m_players) {
		if (wearer && object != 0 && wearer->kitObject == object) {
			object = wearer->object;
			break;
		}
	}
	if (const auto worn = m_wornKits.find(object); worn != m_wornKits.end()) {
		object = worn->second;
	}
	if (const auto remote = m_remoteSoldiers.find(object);
		remote != m_remoteSoldiers.end() && remote->second.worldPose.size() == skeleton.nodes.size()) {
		world = remote->second.worldPose;
		return true;
	}
	// A parachute's canopy (its AnimatedBundle child's skinned mesh, drawn
	// with the parachute's id): its own system's pose (stepCanopy).
	if (const Parachute* chute = findParachute(object)) {
		if (chute->canopySkeleton && chute->canopyWorld.size() == skeleton.nodes.size()) {
			world = chute->canopyWorld;
			return true;
		}
		return false;
	}
	const Player* player = soldierPlayer(object);
	if (!player) {
		player = downedPlayer(object); // the ragdoll's pose
	}
	if (!player) {
		for (const SeatCorpse& corpse : m_seatCorpses) {
			if (corpse.object == object && corpse.worldPose.size() == skeleton.nodes.size()) {
				world = corpse.worldPose;
				return true;
			}
		}
		for (const Corpse& corpse : m_corpses) {
			if (corpse.object == object && corpse.worldPose.size() == skeleton.nodes.size()) {
				world = corpse.worldPose;
				return true;
			}
		}
		for (const RemoteBody& remote : m_remoteBodies) {
			if (remote.object == object && remote.worldPose.size() == skeleton.nodes.size()) {
				world = remote.worldPose;
				return true;
			}
		}
	}
	if (!player || player->worldPose.size() != skeleton.nodes.size()) {
		return false;
	}
	world = player->worldPose;
	return true;
}

// A LookAtObject (template class 0x948d; nameToLookAt +0x240,
// offsetToLookAt +0x25c; the EU FAV's rear arms EU_FAV_Arm_LB / _RB under
// the rear wheels' Springs). Its update (0x0064bc00) finds, once, the
// object of that name in its root's tree (0x006f1f90: the root first) and
// sets its own world matrix: at its parent's matrix times its own offset
// (its template place, its own rotation dropped), its z towards the target
// object's matrix times offsetToLookAt, its y = z x the parent's x and its
// x = y x z (0x006ac530, each made a unit; the parent's matrix where that
// fails, and (0, 1, 0) for a zero way, 0x004481a0). So the arm swings with
// the wheel's travel, its far end held on the hull. Here: the part's matrix
// in its parent's frame for the drawing, the frames composed from the
// template places and the game's part poses (partPose: the spring's
// travel and spin).
bool GameWorld::lookAtPart(uint32_t object, const std::string& part, anim::Matrix& local) const
{
	const world::ObjectTemplate* self = m_templates.find(part);
	if (!self || !sameName(self->typeName(), "LookAtObject")) {
		return false;
	}
	const world::Object* root = m_objects.find(object);
	if (!root || !root->objectTemplate()) {
		return false;
	}
	struct Frame {
		physics::Mat3 r;
		physics::Vec3 t;
	};
	const auto compose = [](const Frame& child, const Frame& parent) {
		return Frame {child.r * parent.r, parent.r.transform(child.t) + parent.t};
	};
	// Each part's frame in the root's (the drawing's collectParts: the game's
	// pose, then the template place, then the parent's).
	const auto placed = [&](const world::ChildTemplate& child, const Frame& parent) {
		Frame f {physics::Mat3::fromYawPitchRoll({child.rotation.x, child.rotation.y, child.rotation.z}),
			{child.position.x, child.position.y, child.position.z}};
		world::Vec3 offset, rotation;
		if (partPose(object, child.name, offset, rotation)) {
			const physics::Mat3 turn = physics::Mat3::fromYawPitchRoll({rotation.x, rotation.y, rotation.z});
			f = {turn * f.r, f.r.transform({offset.x, offset.y, offset.z}) + f.t};
		}
		return compose(f, parent);
	};
	const Frame identity {};
	// The part (its parent's frame and its own place) and the target's frame.
	bool foundSelf = false, foundTarget = false;
	Frame parentFrame, targetFrame;
	physics::Vec3 ownOffset;
	const auto targetName = self->settings().find("nameToLookAt");
	if (targetName == self->settings().end()) {
		return false;
	}
	if (sameName(root->objectTemplate()->name(), targetName->second)) {
		foundTarget = true;
		targetFrame = identity;
	}
	const std::function<void(const world::ObjectTemplate&, const Frame&, int)> walk =
		[&](const world::ObjectTemplate& t, const Frame& frame, int depth) {
			if (depth > 12) {
				return;
			}
			for (const world::ChildTemplate& child : t.children()) {
				const world::ObjectTemplate* c = m_templates.find(child.name);
				if (!c) {
					continue;
				}
				if (!foundSelf && sameName(child.name, part)) {
					foundSelf = true;
					parentFrame = frame;
					ownOffset = {child.position.x, child.position.y, child.position.z};
				}
				const Frame here = placed(child, frame);
				if (!foundTarget && sameName(child.name, targetName->second)) {
					foundTarget = true;
					targetFrame = here;
				}
				walk(*c, here, depth + 1);
			}
		};
	walk(*root->objectTemplate(), identity, 0);
	if (!foundSelf || !foundTarget) {
		return false; // the original removes a LookAtObject without its target (object manager slot 0x124)
	}
	physics::Vec3 aimAt;
	if (const auto offset = self->settings().find("offsetToLookAt"); offset != self->settings().end()) {
		std::sscanf(offset->second.c_str(), "%f/%f/%f", &aimAt.x, &aimAt.y, &aimAt.z);
	}
	const physics::Vec3 at = parentFrame.r.transform(ownOffset) + parentFrame.t;
	const physics::Vec3 target = targetFrame.r.transform(aimAt) + targetFrame.t;
	const Frame own {physics::lookAtRotation(target - at, parentFrame.r), at};
	// In the parent's frame.
	physics::Mat3 r;
	for (int i = 0; i < 3; ++i) {
		r.rows[static_cast<size_t>(i)] = parentFrame.r.untransform(own.r.rows[static_cast<size_t>(i)]);
	}
	const physics::Vec3 t = parentFrame.r.untransform(own.t - parentFrame.t);
	local = {r.rows[0].x, r.rows[0].y, r.rows[0].z, 0, r.rows[1].x, r.rows[1].y, r.rows[1].z, 0,
		r.rows[2].x, r.rows[2].y, r.rows[2].z, 0, t.x, t.y, t.z, 1};
	return true;
}

bool GameWorld::partBone(uint32_t object, const std::string& part, anim::Matrix& local) const
{
	if (lookAtPart(object, part, local)) {
		return true; // a LookAtObject's (0x0064bc00)
	}
	if (!m_bonedObjects.count(object)) {
		return false;
	}
	for (const Body& body : m_bodies) {
		if (body.object != object) {
			continue;
		}
		// The skeleton's bones (0x0063d2f0's 0x008b8880), then each bone
		// part's local matrix from its bone's record (0x0063d470: instance
		// +4, 0x48 bytes a bone, the bone's local matrix; the shipped bundle
		// skeletons' bones are all roots, so that is the object's frame).
		// The exe poses them each update; nothing but the drawing reads them
		// here, so they are posed once a tick when first asked.
		if (!body.bonesPosed && body.animation && body.bundleSkeleton) {
			Body& b = const_cast<Body&>(body);
			poseBoneParts(*b.animation, *b.bundleSkeleton, b.bonePose, b.boneParts);
			b.bonesPosed = true;
		}
		for (const Body::BonePart& bone : body.boneParts) {
			if (sameName(bone.part, part)) {
				local = bone.matrix;
				return true;
			}
		}
		return false;
	}
	// A deployable's (stepDeployableAnimations).
	for (const ObjectAnimation& a : m_objectAnimations) {
		if (a.object != object || !a.animation || !a.skeleton) {
			continue;
		}
		if (!a.posed) {
			ObjectAnimation& m = const_cast<ObjectAnimation&>(a);
			poseBoneParts(*m.animation, *m.skeleton, m.pose, m.boneParts);
			m.posed = true;
		}
		for (const Body::BonePart& bone : a.boneParts) {
			if (sameName(bone.part, part)) {
				local = bone.matrix;
				return true;
			}
		}
		return false;
	}
	return false;
}

bool GameWorld::partTransforms(uint32_t object, std::vector<anim::Matrix>& parts) const
{
	if (object == 0) {
		return false;
	}
	// A spectacular wreck with hideChildrenOnSpectacularDeath (0x00651c60):
	// the render object's parts 1.. take the zero matrix (0x006ae320), the
	// first stays where it is.
	if (m_hiddenChildren.count(object)) {
		for (const Body& body : m_bodies) {
			if (body.object == object && body.hideChildren && body.wreckTime >= 0) {
				for (size_t i = 1; i < parts.size(); ++i) {
					parts[i] = {};
				}
				return true;
			}
		}
	}
	for (const auto& [soldier, remote] : m_remoteSoldiers) {
		if (remote.weaponObject != object || remote.worldPose.empty()) {
			continue;
		}
		for (size_t i = 0; i < parts.size() && i < remote.weaponNodes.size(); ++i) {
			const int node = remote.weaponNodes[i];
			if (node >= 0 && static_cast<size_t>(node) < remote.worldPose.size()) {
				parts[i] = remote.worldPose[static_cast<size_t>(node)];
			}
		}
		return true;
	}
	for (const auto& owned : m_players) {
		const Player& player = *owned;
		if (!player.alive || player.weaponObject != object || player.worldPose.empty()) {
			continue;
		}
		for (size_t i = 0; i < parts.size() && i < player.weaponNodes.size(); ++i) {
			const int node = player.weaponNodes[i];
			if (node >= 0 && static_cast<size_t>(node) < player.worldPose.size()) {
				parts[i] = player.worldPose[static_cast<size_t>(node)];
			}
		}
		return true;
	}
	return false;
}

std::vector<std::string> GameWorld::playingAnimations(uint32_t object) const
{
	if (const Parachute* chute = findParachute(object); chute && chute->canopy) {
		return chute->canopy->playing();
	}
	const Player* player = soldierPlayer(object);
	if (player && player->vehicle && player->seatAnimation) {
		return player->seatAnimation->playing();
	}
	if (!player || !player->bodyAnimation) {
		return {};
	}
	return player->bodyAnimation->playing();
}

std::string GameWorld::animationFor(uint32_t object) const
{
	if (std::find(m_flagObjects.begin(), m_flagObjects.end(), object) != m_flagObjects.end()) {
		return "Objects/Common/Flags/Animation/flag_idle.baf";
	}
	const Player* player = soldierPlayer(object);
	if (!player || player->bodyAnimation) {
		return {};
	}
	// Lower body by speed (without the animation systems loaded).
	const physics::Vec3& v = player->body.velocity;
	const float speed = std::sqrt(v.x * v.x + v.z * v.z);
	const char* base = "Objects/Soldiers/Common/Animations/3P/";
	if (speed < 0.5f) {
		return std::string(base) + "3p_stand.baf";
	}
	const float yaw = player->body.yawDegrees * 3.14159265f / 180.0f;
	const float forward = v.x * std::sin(yaw) + v.z * std::cos(yaw);
	if (forward < 0) {
		return std::string(base) + "3p_runBackward.baf";
	}
	return std::string(base) + (speed > 5.0f ? "3p_Sprint.baf" : "3p_runForward.baf");
}

world::Object* GameWorld::player() const { return m_objects.find(playerObject()); }

bool GameWorld::wantsAutoReload(const FireArm& arm)
{
	const FireArmSettings& s = arm.settings();
	return !s.autoReload && s.magSize > 0 && arm.roundsInMag() <= 0 && !arm.reloading() && !arm.readying()
		&& !arm.cycling() && !arm.busyUntilRelease() && (arm.magsLeft() > 0 || s.nrOfMags < 0);
}

void GameWorld::stepPlayers(float seconds)
{
	stepPlayersBefore(seconds);
	stepSoldiersPhysics(seconds);
	stepSoldiersSettle(seconds);
	stepPlayersAfter(seconds);
}

void GameWorld::stepPlayersBefore(float seconds)
{
	if (m_player) {
		m_player->input = m_playerInput;
		m_playerInput.turn = 0; // a turn is used once
		// The auto reload (0x00594280): the control object's weapons (its
		// interface 0xc4c5 slot 0x78, three: on foot the one in hand, in a
		// seat each group's active one), the first wanting a reload by hand
		// presses c_PIReload (input 32, +0x80 = 1).
		if (autoReload && m_player->alive && !m_player->manDown) {
			bool wanted = false;
			// enhanced.passengerWeapons (not retail): the seat's control object
			// is the pod launcher's, so the soldier's own weapon in hand is the
			// one the same test (0x00594280) reads.
			const Body* seated = m_player->vehicle ? findBody(m_player->vehicle) : nullptr;
			const world::Object* seatedObject = seated ? m_objects.find(seated->object) : nullptr;
			const VehicleLayout* seatedLayout = seatedObject ? &vehicleLayout(*seatedObject->objectTemplate()) : nullptr;
			const bool ownWeapon = !m_player->vehicle
				|| (seatedLayout && m_player->seat >= 0 && static_cast<size_t>(m_player->seat) < seatedLayout->seats.size()
					&& passengerWeapon(seatedLayout->seats[static_cast<size_t>(m_player->seat)]));
			if (ownWeapon) {
				// A round in flight doesn't hold the reload (0x00594280 reads only
				// the weapon's slot 0x80): a wire launcher (as_av / eu_av,
				// busyUntilButtonRelease) is guided only while fire is held, and
				// the reload on release drops its round (disableGuidanceOnReload).
				wanted = m_player->weapon && wantsAutoReload(*m_player->weapon);
			} else if (const Body* body = findBody(m_player->vehicle);
					   body && m_player->seat >= 0 && static_cast<size_t>(m_player->seat) < body->guns.size()) {
				const Body::Gun& gun = body->guns[static_cast<size_t>(m_player->seat)];
				wanted = gun.weapon && wantsAutoReload(*gun.weapon);
				for (int group = 1; group < 3 && !wanted; ++group) {
					const int index = gun.active[group];
					wanted = index >= 0 && static_cast<size_t>(index) < gun.arms.size()
						&& gun.arms[static_cast<size_t>(index)].weapon
						&& wantsAutoReload(*gun.arms[static_cast<size_t>(index)].weapon);
				}
			}
			if (wanted) {
				m_player->input.reload = true;
			}
		}
	}
	for (size_t i = 0; i < m_players.size(); ++i) {
		Player& player = *m_players[i];
		player.steppedAlive = player.alive;
		player.physicsPending = false;
		if (player.alive) {
			stepSoldier(player, seconds); // seated too: the seat's input and guns
		}
	}
}

// Every node moves (0x006daa70), then each soldier's pass in turn
// (0x006dd1b0's first loop): a pair of soldiers meets once, in the pass
// of the one that comes first.
void GameWorld::stepSoldiersPhysics(float seconds)
{
	for (const auto& player : m_players) {
		player->physicsPassed = false;
		if (player->physicsPending && player->alive) {
			player->body.moveNode(seconds);
		}
	}
	for (size_t i = 0; i < m_players.size(); ++i) {
		Player& player = *m_players[i];
		if (player.physicsPending && player.alive) {
			gatherSoldierContacts(player);
			player.body.pass(seconds, m_ground);
			player.physicsPassed = true;
		}
	}
}

// The soldiers' solves and drives, after the mesh group's turns
// (0x006dd1b0): their passes look again where everything is now
// (0x006c48c0's own broad phase).
void GameWorld::stepSoldiersSettle(float seconds)
{
	for (size_t i = 0; i < m_players.size(); ++i) {
		Player& player = *m_players[i];
		if (player.physicsPending && player.alive) {
			gatherSoldierContacts(player);
			player.body.settle(seconds, m_ground);
		}
	}
}

void GameWorld::stepPlayersAfter(float seconds)
{
	for (size_t i = 0; i < m_players.size(); ++i) {
		Player& player = *m_players[i];
		if (player.steppedAlive) {
			stepSoldierAfter(player, seconds);
			if (player.alive) {
				const uint32_t lockedBefore = player.lock.target;
				const int lockBefore = player.lock.state;
				stepWeaponLock(player, seconds);
				lockFeedback(player, lockedBefore, lockBefore);
			}
			player.input.turn = 0;
		} else {
			if (player.manDown) {
				stepRagDoll(player, seconds);
				if (player.kitObject) {
					if (const world::Object* body = m_objects.find(player.object)) {
						followKit(player, *body);
					}
					// 0x0058da3f: the downed soldier's kit goes once his body has landed (0x005eda20).
					if (bodyLanded(player.id)) {
						dropKit(player);
					}
				}
				player.manDownLeft -= seconds;
				if (player.manDownLeft <= 0) {
					finishDeath(player);
				}
			}
			const bool hadRespawnTimer = player.respawnIn > 0;
			if (hadRespawnTimer) {
				player.respawnIn = std::max(0.0f, player.respawnIn - seconds);
			}
			// Retail 0x004bfff8 requires a confirmed group even after the
			// countdown ends. Bots and diagnostic callers retain autoRespawn.
			// One revived this tick has his group chosen already; a player who is
			// up is passed by first (0x004bff9e, slots 0x74 and 0x114).
			const bool hasChoice = player.spawnChoice != -1 || player.spawnGroupChoice != -1;
			if (autoRespawn && !player.alive && player.respawnIn <= 0
				&& (player.spawnConfirmationRequired ? player.spawnRequested
						: player.awaitsSpawnChoice	 ? hasChoice
													 : hadRespawnTimer)) {
				if (player.manDown) finishDeath(player);
				if (!spawnSoldier(player) && player.awaitsSpawnChoice) awaitSpawnChoice(player.id);
			}
		}
	}
	stepLockTone();
}

void GameWorld::stepSoldier(Player& player, float seconds)
{
	if (!m_ground.height) {
		return;
	}
	world::Object* object = m_objects.find(player.object);
	if (!object) {
		player.alive = false;
		player.respawnIn = m_spawnTime;
		return;
	}
	SoldierInput& input = player.input;
	const bool cycleWeapon = input.toggleWeapon && !player.cycleWeaponHeld;
	player.cycleWeaponHeld = input.toggleWeapon;
	if (input.use && !player.useHeld) {
		enterOrLeaveVehicle(player, *object);
	}
	player.useHeld = input.use;
	if (player.vehicle) {
		// Any parent makes the camera's pose crouching (0x005890a0: +0x34).
		player.eyeAboveBody = easeSoldierEye(player.eyeAboveBody, SoldierPose::Crouch);
		// Preserve the one-shot mouse delta until the later pod update.
		for (Pod& pod : m_pods) {
			if (pod.player == player.id && pod.object == player.vehicle) pod.mouseInput = input.turn;
		}
		Body* body = findBody(player.vehicle);
		if (!body || !m_objects.find(body->object)) { // its object gone: the body goes in stepPhysicsMove
			player.vehicle = 0;
			object->setHidden(false);
		} else if (findParachute(player.vehicle)) {
			rideParachute(player, *object, *body, seconds); // Parachutes.cpp
			return;
		} else {
			// Changing seats (0x004bda00's position keys, seatKey): allowTogglePosition
			// is the template's +0x491, 1 by default.
			const auto togglable = [&](int index) {
				const world::Object* vehicleObject = m_objects.find(body->object);
				if (!vehicleObject || !vehicleObject->objectTemplate()) {
					return true;
				}
				const VehicleLayout& layout = vehicleLayout(*vehicleObject->objectTemplate());
				if (index < 0 || static_cast<size_t>(index) >= layout.seats.size()) {
					return true;
				}
				const world::ObjectTemplate* seatTemplate = m_templates.find(layout.seats[static_cast<size_t>(index)].name);
				return !seatTemplate || number(*seatTemplate, "allowTogglePosition", 1) != 0;
			};
			if (input.switchSeat > 0 && !player.switchHeld) {
				SeatKeyInput key;
				key.current = player.seat;
				key.wanted = input.switchSeat - 1;
				key.seats = body->occupants.size();
				key.currentToggles = togglable(player.seat);
				key.wantedToggles = togglable(key.wanted);
				key.firing = input.fire;
				key.requesterAi = player.ai;
				if (key.wanted < static_cast<int>(key.seats)) {
					key.occupant = body->occupants[static_cast<size_t>(key.wanted)];
				}
				Player* occupant = key.occupant >= 0 ? findPlayer(key.occupant) : nullptr;
				key.occupantAi = occupant && occupant->ai;
				const SeatKey outcome = seatKey(key);
				if (outcome == SeatKey::Move || (outcome == SeatKey::Swap && occupant)) {
					if ((player.seat == 0 || key.wanted == 0) && body->vehicle) {
						body->vehicle->setInput({});
					}
					const int old = player.seat;
					if (outcome == SeatKey::Swap) {
						occupant->seat = -1; // out of the wanted seat without clearing it (seatPlayer)
					}
					seatPlayer(player, *body, key.wanted);
					player.seatedAt = 0; // 0x004be36e, 0x004be420: a seat change waits no second
					if (outcome == SeatKey::Swap) {
						seatPlayer(*occupant, *body, old); // the bot gets the old seat (0x004be451)
						occupant->seatedAt = 0; // 0x004be457
					}
				}
			}
			player.switchHeld = input.switchSeat > 0;
			if (player.seat == 0 && body->vehicle && body->wreckTime < 0) {
				const world::Object* vehicleObject = m_objects.find(body->object);
				const float scale = vehicleObject
					? driverInputScale(body->empLevel, hitPoints(body->object), *vehicleObject->objectTemplate())
					: 1.0f;
				// The land and air maps: the mouse's x is PIRoll and its y
				// PIPitch (a tick's look over 5 degrees, as PIMouseLook's
				// units), A/D PIYaw, W/S PIThrottle, Z PICrouch.
				body->vehicle->setInput(driverInput(input, scale, player.lastLookPitch));
				// The driver's guns. The fire inputs go to the control object
				// the player drives as to any seat's (0x004bda00 -> 0x004cc7a0
				// -> the PCO's event handler 0x005cacf0, case 6: each group's
				// active weapon, 0x005c50e0), with no test of what kind of
				// vehicle it is: a tank's, an APC's, a walker's driver fires
				// the guns of the root's subtree (the turret, the torso's
				// cannon, the rocket rack, the EMP launcher, the ads) as the
				// pilot fires the gunship's. Their bundles take the driver's
				// look as a gunner's take his (the bundle's input pass
				// 0x00565700 under the root PCO): in the land map the mouse
				// gives PIRoll / PIPitch and, from
				// defaultPlayerInputControlMap, PIMouseLookX / PIMouseLookY at
				// once (eu_tank's turret on PIMouseLookX beside the steering's
				// PIYaw; the hover tank's hull turns on PIRoll and its barrel
				// on PIPitch). A pilot's guns are fixed along the hull (the
				// mouse flies it): they keep their aim.
				if (!body->guns.empty()) {
					stepGunner(player, *body, seconds, seatAims(*body, 0), 7u, scale);
				}
			} else if (body->wreckTime < 0 && !isTitan(body->object) && player.seat != 0 && input.altFire && launchPod(player.id)) {
				return; // a pod seat's alternate fire (Titans.cpp): off in a drop pod
			} else if (body->wreckTime < 0 && (player.seat != 0 || !body->vehicle)) {
				// The guns under EMP keep firing: the PlayerControlObject's
				// input filter (0x005ca2e0) scales only the driver's throttle,
				// yaw, pitch and roll and leaves PIFire and a gunner's aim
				// (PIMouseLook) alone, unless the seat's armour is its own
				// (a child's), which the rewrite's vehicles don't have; no
				// firearm component reads the level (only the active defence's
				// ammo, 0x005d9560, and the camouflage's drain, 0x005d9030).
				// An auto-controlled one loses every input above level 1 (see
				// the sentry drone's gun).
				const uint32_t aboard = player.vehicle;
				stepGunner(player, *body, seconds);
				if (player.vehicle != aboard) return; // off in a pod, whose body may have moved this one in m_bodies
				if (isTitan(body->object) && (input.fire || input.altFire) && launchPod(player.id)) return;
			}
			stepSeatCamera(player, *body, seconds);
			// The soldier rides in the seat.
			const SeatLayout* seat = nullptr;
			if (const world::Object* vehicleObject = m_objects.find(body->object)) {
				const VehicleLayout& layout = vehicleLayout(*vehicleObject->objectTemplate());
				if (player.seat >= 0 && static_cast<size_t>(player.seat) < layout.seats.size()) {
					seat = &layout.seats[static_cast<size_t>(player.seat)];
				}
			}
			SoldierInput turned = input;
			if (seat && passengerWeapon(*seat)) {
				stepWeaponRecoil(player, turned);
			}
			if (seat) {
				stepSeatedLook(player, *seat, turned);
			}
			followSoldier(player, *object);
			if (seat) {
				poseSeated(player, *object, *body, *seat, seconds);
			} else {
				const physics::Vec3& seatAt = body->body.position;
				player.body.position = seatAt + physics::Vec3 {0, 1, 0};
				player.body.velocity = body->body.velocity;
				object->setPosition({seatAt.x, seatAt.y, seatAt.z});
				object->setRotation({body->body.rotation.yawPitchRoll().x, 0, 0});
				object->setHidden(true);
			}
			followKit(player, *object); // the kit is the soldier's child: where the seat put him this tick
			if (seat && passengerWeapon(*seat)) {
				// enhanced.passengerWeapons (not retail): passengers use whatever
				// weapons they have: it fires along the seat's look, from the seat.
				LadderView look;
				if (seatedSoldierView(player.id, look)) {
					player.body.yawDegrees = look.yaw;
				}
				if (input.selectItem > 0 && !player.selectHeld) {
					equip(player, input.selectItem);
				}
				player.selectHeld = input.selectItem > 0;
				// The weapon's deviation follows the seated soldier's inputs
				// (seated is the crouch pose; not moving, not in the air).
				turned.throttle = turned.strafe = 0;
				turned.pose = SoldierPose::Crouch;
				stepWeaponFeel(player, turned, seconds, true);
				stepSoldierWeapon(player, seconds);
			}
			return;
		}
	}
	// The choice (0x004d2a50): key 9 (input 22) held, or the jump key held
	// while the soldier falls (his slot 0x78, +0x328: under -10 m/s), takes
	// item 9, the kit's ParachuteLauncher, which may be taken only while its
	// fire test passes (0x005c1150 -> the SpawnObjectFireComp's slot 7,
	// 0x005e4750); taken, it opens (Parachutes.cpp). The inputs are read
	// held (0x004bba40: over 0.5), not on their press, so a key held from
	// the jump opens it once the test passes; AIDLL's bots hold input 22
	// while falling at 1 m/s or more (0x10099b70, BotManager::handleWeapon).
	const bool parachuteKey = input.selectItem == 9 || (input.jump && soldierFalling(player.id));
	if (parachuteKey && openParachute(player)) {
		player.selectHeld = input.selectItem > 0;
		return;
	}
	// The launcher itself is never held: its fire test is its selectable
	// test, and passing it opens the parachute above.
	std::string launched;
	physics::Vec3 launchAt;
	const bool launcher = input.selectItem == 9 && parachuteLauncher(player, launched, launchAt);
	if (input.selectItem > 0 && !player.selectHeld && !launcher) {
		equip(player, input.selectItem);
	} else if (input.selectItem == 0 && cycleWeapon && !player.body.swimming() && player.inHand >= 0
		&& static_cast<size_t>(player.inHand) < player.carried.size()) {
		// Retail's c_PIToggleWeapon walks the item-index order from the
		// active weapon, wraps, and skips weapons the soldier cannot use.
		const size_t current = static_cast<size_t>(player.inHand);
		const size_t count = player.carried.size();
		for (size_t next = (current + 1) % count; next != current; next = (next + 1) % count) {
			const Player::Carried& item = player.carried[next];
			const auto* wanted = m_templates.find(item.name);
			if (!wanted || (item.slot == 9 && parachuteLauncher(player, launched, launchAt))
				|| squadTooSmall(player.id, *wanted) || !mayUseWeapon(player, item.name, true, false)) {
				continue;
			}
			equip(player, item.slot);
			if (player.inHand != static_cast<int>(current)) {
				break;
			}
		}
	}
	player.selectHeld = input.selectItem > 0;
	// Swimming (the response's +0xfa, soldier +0x30c; 0x0058a6d0): the pose
	// is the swimming one (3) and back to standing out of the water; the
	// stance keys do nothing (0x005889d0), strafing stops (0x00588420) and
	// the weapon is put away (0x005878b0).
	if (player.body.swimming()) {
		input.pose = SoldierPose::Swim;
		input.strafe = 0;
		input.fire = false;
		input.altFire = false;
	} else {
		if (input.pose == SoldierPose::Swim) {
			input.pose = SoldierPose::Stand;
		}
		input.pose = player.control.stancePose(input.pose, stance::waterTooDeep(player.body.position, m_ground), input.jump);
		const SoldierPose previous = player.control.pose();
		if ((previous == SoldierPose::Prone && input.pose != previous)
			|| (previous == SoldierPose::Crouch && input.pose == SoldierPose::Stand)) {
			soldierMovers(player.body.position, player.team, player.vehicle, player.object, player.body.movers);
			if (!player.body.hasStanceClearance(static_cast<int>(input.pose))) {
				input.pose = previous;
				input.jump = false;
			}
		}
	}
	player.body.stance = static_cast<int>(input.pose);
	player.eyeAboveBody = easeSoldierEye(player.eyeAboveBody, input.pose);
	// A ladder: the soldier sits in its container and climbs (0x0059f6b0)
	// instead of moving; getting on is the ladder's collision with it
	// (0x0059fd40).
	if (player.ladder < 0) {
		tryLadder(player, input);
	}
	if (player.ladder >= 0) {
		climbLadder(player, input, seconds);
	}
	if (player.ladder >= 0) {
		input.fire = false;
		input.altFire = false;
		player.body.velocity = {};
		const physics::Vec3 p = player.body.position;
		object->setPosition({p.x, p.y - 1.0f, p.z});
		object->setRotation({player.body.yawDegrees, 0, 0});
		poseOnLadder(player, *object, seconds);
		followSoldier(player, *object);
		return;
	}
	// The hit's push a ragdoll starts with within 16 ticks (0x005ee2b0),
	// and the solve's crush, run-over and segment kills (1000 through the
	// game logic, slot 0xe4; the crushing object's driver credited). The
	// crush (0x006c4dcd) and the run-over (0x006c32ff) pass the damage's
	// 19th argument as 1, so 0x004c0e40 hands it to 0x005b7290 without the
	// friendly fire: the object's team (its PlayerControlObject's slot 0x9c,
	// a friendly walker's) doesn't matter, and the soldier's armour
	// (takeDamageFromOwnTeam, armour slot 0xbc = template +0xdc, 1 unless
	// set; only the Titans' parts set 0) doesn't spare its own team either.
	// (A friendly vehicle's ordinary contact goes by the road kill instead,
	// 0x005a43c0, whose damage does take the friendly fire: roadKill.)
	Player* self = &player;
	player.body.onPush = [this, self](const physics::Vec3& push) {
		self->hitPush = push;
		self->hitPushUntil = m_time + 16 / 30.0;
	};
	player.body.onCrushed = [this, self](uint32_t attacker) {
		if (!self->alive) {
			return;
		}
		int credit = -1;
		if (Body* crusher = attacker ? findBody(attacker) : nullptr; crusher && !crusher->occupants.empty()) {
			credit = crusher->occupants[0];
		}
		loseHitPoints(self->object, physics::soldier::kCrushDamage, credit);
	};
	// A launcher's projectile keeps ignoring it while they touch
	// (0x006b8de0 again: the tick + 2); soldiers push a small projectile
	// (its response's slot 0x2c, 0x006ba4c0; an awake one: a sleeping node
	// isn't solved).
	player.body.team = player.team;
	player.body.onIgnored = [this](uint32_t owner) {
		if (Body* b = findBody(owner)) {
			b->ignoreUntil = m_ticks + 2;
		}
	};
	player.body.onPushObject = [this](uint32_t owner, const physics::Vec3& point, const physics::Vec3& velocity,
								   const physics::Vec3& normal, float depth, uint32_t ownMaterial, uint32_t otherMaterial) {
		Body* b = findBody(owner);
		if (!b || asleep(*b)) {
			return;
		}
		b->response.addContact(point - b->body.position, velocity, normal, depth, contactMaterial(ownMaterial, otherMaterial));
	};
	// The collision events: the ground's and each object's on the soldier
	// (0x00586a90 -> the base), and the object's own (0x006c3890).
	const uint32_t soldierId = player.object;
	player.body.onContact = [this, soldierId, self](const physics::SoldierBody::Contact& c) {
		self->contactMaterial = c.otherMaterial; // 0x00586a90: +0x32c
		collisionEvent(soldierId, c.owner, c.velocity, c.normal, c.point, c.ownMaterial, c.otherMaterial, c.otherStaticNode);
		if (c.owner != 0 && m_objects.find(soldierId)) {
			collisionEvent(c.owner, soldierId, -c.velocity, c.normal, c.point, c.otherMaterial, c.ownMaterial);
		}
		return m_objects.find(soldierId) != nullptr;
	};
	if (const world::ObjectTemplate* t = object->objectTemplate()) {
		// The contacts' own material is the soldier mesh's (SoldierBody::material,
		// Human_body), not the template's (the soldier templates set none).
		// The sprint's stamina from the soldier template (0x00645790 from
		// 0x0058b680 on spawning, with the unlocks' modifiers: player slot
		// 0x2a0's +0x50 the use, +0x4c the recharge) and the jump's loss
		// (+0x308). The kit's sprintStaminaDissipationFactor (+0x304,
		// 0x004f879a) is read by nothing.
		if (!player.control.stamina().configured()) {
			player.control.stamina().configure(number(*t, "sprintDissipationTime", 0),
				number(*t, "sprintRecoverTime", 0), number(*t, "sprintLimit", 0), player.sprintUseModifier,
				player.sprintRechargeModifier);
			player.control.jumpLoss = number(*t, "sprintLossAtJump", 0);
		}
	}
	// The recoil kick (0x0058a6d0, while the weapon has hasRecoilForce):
	// k ticks after the last shot the graph's value times the forces drawn
	// (0x005dd5d0); the left-right one (0x00586140) is added to the turn,
	// the up one (0x005861a0) to the pitch (+0x270, down positive: the graph
	// is negative, so the aim rises; with goBackOnRecoil it comes back).
	SoldierInput turned = input;
	stepWeaponRecoil(player, turned);
	stepWeaponFeel(player, turned, seconds);
	player.control.setZoomed(player.zoomed, player.lookScale);
	player.control.sprintStrafe = sprintStrafe();
	player.control.update(turned, player.body, seconds);
	player.physicsPending = true; // moved and passed after the nodes' move, solved after the turns
	stepSoldierWeapon(player, seconds);
}

// The soldier's collision pass and solve (0x006dcce0 with the soldier
// response, slot 0x24 / 0x30), after every node has moved and before the
// mesh group's turns: it meets the vehicles where their move put them, and
// its pushes reach their responses before they solve.
void GameWorld::gatherSoldierContacts(Player& player)
{
	// The moving objects near it (the soldier's broad phase 0x006dcce0): their
	// soldier LOD in their own frame.
	soldierMovers(player.body.position, player.team, player.vehicle, player.object, player.body.movers);
	// The other soldiers near it on foot (0x006c2620: a soldier's response
	// in the broad phase's list; one with a parent, in a seat or on a
	// ladder's container, is left out).
	player.body.soldiers.clear();
	for (const auto& owned : m_players) {
		Player& other = *owned;
		if (&other == &player || !other.alive || other.manDown || other.vehicle != 0 || other.ladder >= 0) {
			continue;
		}
		const physics::Vec3 d = other.body.position - player.body.position;
		if (physics::lengthSquared(d) > 3.0f * 3.0f) {
			continue;
		}
		player.body.soldiers.push_back({&other.body, other.physicsPassed});
	}
}

void GameWorld::stepSoldierAfter(Player& player, float seconds)
{
	if (player.alive && player.vehicle && player.seat >= 0 && !findParachute(player.vehicle)) {
		const Body* body = findBody(player.vehicle);
		const world::Object* vehicle = body ? m_objects.find(body->object) : nullptr;
		world::Object* soldier = m_objects.find(player.object);
		if (soldier && vehicle && vehicle->objectTemplate()) {
			const VehicleLayout& layout = vehicleLayout(*vehicle->objectTemplate());
			if (static_cast<size_t>(player.seat) < layout.seats.size()) {
				// The pose used during the tick was placed before the carrier moved.
				// Publish it, the weapon in hand and the worn kit in the solved
				// vehicle frame for drawing.
				const SeatLayout& seat = layout.seats[static_cast<size_t>(player.seat)];
				placeSeated(player, *soldier, *body, seat);
				if (seat.weaponInHand()) {
					followSoldier(player, *soldier);
				} else {
					followKit(player, *soldier);
				}
			}
		}
	}
	if (!player.physicsPending) {
		return;
	}
	player.physicsPending = false;
	if (!player.alive) {
		return; // killed by a collision (a fall, a road kill) or a round
	}
	world::Object* object = m_objects.find(player.object);
	if (!object) {
		return;
	}
	stepAnimation(player, seconds);
	const physics::Vec3& p = player.body.position;
	object->setPosition({p.x, p.y - 1.0f, p.z});
	object->setRotation({player.body.yawDegrees, 0, 0});
	followSoldier(player, *object);
}

// The soldier's weapon (its children's updates in the objects' update,
// ObjectManager slot 0x28): before the nodes' move, so a round fired now
// moves and meets the others this tick (its node joins the move list as
// it is made: 0x005f6ba0 -> PhysicsNodeManager slot 0x14, 0x006dbb20).
void GameWorld::stepSoldierWeapon(Player& player, float seconds)
{
	world::Object* object = m_objects.find(player.object);
	if (!player.alive || !object) {
		return;
	}
	SoldierInput& input = player.input;
	// Alternate fire sets off the soldier's remote charges (C4) when holding
	// an explosives / remote-charge weapon (or unarmed in tests); primary fire
	// also triggers when the detonator itself is drawn.
	const bool canDetonate = !player.weapon || player.weapon->settings().explosives
		|| (player.projectile && player.projectile->remote) || player.detonatorDrawn;
	const bool detonatePressed = (input.altFire && canDetonate) || (input.fire && player.detonatorDrawn);
	if (detonatePressed) {
		bool detonated = false;
		for (Projectile& charge : m_projectiles) {
			if (charge.alive && charge.player == player.id && charge.settings->remote) {
				explode(charge.position, *charge.settings, player.id, &charge);
				charge.alive = false;
				detonated = true;
			}
		}
		if (detonated && !player.weaponTemplate.empty()) {
			std::string soundTemplate = player.weaponTemplate;
			if (const world::ObjectTemplate* held = m_templates.find(player.weaponTemplate)) {
				if (const auto det = held->settings().find("fire.detonatorObject"); det != held->settings().end()) {
					soundTemplate = det->second;
				}
			}
			weaponSound(WeaponSoundEvent::Fire, player, player.object, soundTemplate, player.body.position);
		}
		if (!player.alive) {
			return; // its own blast: the soldier's object is gone
		}
	}
	// Active camouflage (a weapon with CamouflageAmmoComp): cloaked while
	// the trigger is held and it has heat to spare. The soldier is hidden
	// from the world pass and the renderer draws it into the camouflage
	// mask, the refraction (LevelRenderer::drawCamouflage).
	{
		const world::ObjectTemplate* held = player.weaponTemplate.empty() ? nullptr : m_templates.find(player.weaponTemplate);
		const auto& components = held ? held->components() : std::vector<std::string> {};
		const bool camouflage = std::find(components.begin(), components.end(), "CamouflageAmmoComp") != components.end();
		if (camouflage) {
			const bool on = input.fire && player.weapon && !player.weapon->overheated();
			const bool ready = player.weapon && !player.weapon->readying();
			player.weapon->tick(seconds, on);
			const bool was = player.cloaked;
			player.cloaked = on && ready && !player.weapon->overheated();
			if (was != player.cloaked) {
				// Toggled: reported to each enemy squad leader's squad
				// (0x005d92c0, type 2).
				for (const auto& other : m_players) {
					if (other->squadLeader && other->team != player.team) {
						reportBattlefieldObjects(other->id, {player.id}, 3, 2);
					}
				}
			}
			if (player.weapon && player.weapon->fireSoundThisTick()) {
				if (WeaponSoundEvent* e = weaponSound(WeaponSoundEvent::Fire, player, player.object, player.weaponTemplate,
						player.body.position + physics::Vec3 {0, 0.6f, 0})) {
					e->fireHeld = player.weapon->fireSoundHeld();
				}
			}
			player.triggerWas = input.fire;
			object->setHidden(player.cloaked);
			return; // no firing anything else while it is in hand
		}
		if (player.cloaked) {
			player.cloaked = false;
			object->setHidden(false);
			for (const auto& other : m_players) {
				if (other->squadLeader && other->team != player.team) {
					reportBattlefieldObjects(other->id, {player.id}, 3, 2);
				}
			}
		}
	}
	// Replenishing ammo uses the soldier's current battery for selection
	// as well as firing and reload (0x005d79a0, 0x005d81d0).
	if (player.weapon) {
		player.weapon->setBattery(std::max(0.0f, player.battery));
	}
	// toggleWhenNoAmmo after the last round (0x005f4a40, after each round):
	// the soldier switches to the item before (0x005883d0: soldier +0x1f4
	// if selectable; the selection 0x00589dc0 keeps the PIFire group's
	// item in hand there before it changes), else to soldier +0x1f8: the
	// kit's primary. The kit's add-item (0x0058c840, soldier subobject
	// +0x184 slot 27) stores there, while the kit is being given
	// (0x0058b680: soldier +0x22c), the PIFire weapon whose itemIndex is
	// the player's kit template's +0x2c8 (3, the Kit constructor
	// 0x00570080's). None: no switch. Done here at the next tick, once the
	// round is away.
	if (player.weapon && !player.weapon->selectable() && !player.weapon->throwing() && !player.vehicle
		&& !player.detonatorDrawn) {
		const int from = player.inHand;
		if (player.previousSlot > 0) {
			equip(player, player.previousSlot);
		}
		const auto primary = std::find_if(player.carried.begin(), player.carried.end(),
			[](const Player::Carried& c) { return c.slot == kPrimaryItemIndex; });
		if (player.inHand == from && primary != player.carried.end()) {
			if (const world::ObjectTemplate* t = m_templates.find(primary->name)) {
				const auto input = t->settings().find("fire.fireInput");
				if (input == t->settings().end() || sameName(input->second, "PIFire")) {
					equip(player, kPrimaryItemIndex);
				}
			}
		}
	}
	// Gadgets: a hub is thrown out when "fired"; the repair tool works
	// while the trigger is held. A gadget without onlyActiveWhileFiring
	// (the hubs) works round its holder while it is in hand, as the
	// ReplenishingAmmoComp's update does (0x005d8740 from the comp's tick
	// when the template's +0x88 flag is off; the flag's own path
	// 0x005d84a0 runs while firing).
	Ability ability;
	bool whileFiring = false;
	world::ObjectTemplate* inHand = player.weaponTemplate.empty() ? nullptr : m_templates.find(player.weaponTemplate);
	const bool gadget = inHand && abilityOf(*inHand, ability, whileFiring);
	player.abilityActive = gadget && (!whileFiring || input.fire);
	// c_PIToggleFireRate (the firearm's action 0xb, 0x005c50e0): the next
	// fire mode, and the weapon's SwitchFireRate sound when it changed
	// (the sound component's slot 0x40, 0x005dc290).
	if (player.weapon && input.toggleFireRate && !player.toggleFireWas && player.weapon->toggleFireMode()) {
		weaponSound(WeaponSoundEvent::SwitchFireRate, player, player.object, player.weaponTemplate, player.body.position);
	}
	player.toggleFireWas = input.toggleFireRate;
	const bool wasReloading = player.weapon && player.weapon->reloading();
	// c_PIReload's press: a fresh magazine (Weapons.h, startReload); the
	// Reload sound goes below as for an empty one.
	if (input.reload && !player.reloadWas) {
		++player.reloadPresses; // 0x004bda00 -> 0x0059b330 (mask 0x10000 next snapshot)
	}
	if (player.weapon && input.reload && !player.reloadWas) {
		player.weapon->startReload();
	}
	player.reloadWas = input.reload;
	const bool emptyBefore = player.weapon && player.weapon->roundsInMag() <= 0 && !wasReloading;
	stepBurstRange(player, inHand);
	// The wheel's c_PINextItem / c_PIPrevItem (inputs 48 / 49) on the input
	// handler 0x005d5440: while the range is on, a step up or down.
	if (input.itemStep != 0 && player.burstDistance > 0) {
		stepBurstDistance(player.id, input.itemStep > 0 ? 1 : -1);
	}
	const bool held = input.fire && !activeMissile(player, player.object, player.weaponTemplate, player.projectile);
	const int roundsBefore = player.weapon ? player.weapon->roundsInMag() : 0;
	const int magsBefore = player.weapon ? player.weapon->magsLeft() : 0;
	const bool shot = player.weapon && player.weapon->tick(seconds, held, input.altFire); // the alternate: a soft throw
	if (player.weapon) {
		if (const float cost = player.weapon->takeBatteryCost(); cost > 0 && player.battery >= 0) {
			player.battery = std::max(0.0f, player.battery - cost);
		}
	}
	if (player.weapon && !player.weapon->settings().magLinkWeapon.empty()
		&& (player.weapon->roundsInMag() != roundsBefore || player.weapon->magsLeft() != magsBefore)) {
		// ammo.magLinkWeapon (0x005f45e0, 0x005f46f0): the linked sibling
		// takes this magazine (the rounds, and the magazines on a reload).
		for (size_t i = 0; i < player.carried.size(); ++i) {
			Player::Carried& other = player.carried[i];
			if (static_cast<int>(i) != player.inHand
				&& sameName(other.name, player.weapon->settings().magLinkWeapon)) {
				const world::ObjectTemplate* sibling = other.weapon ? nullptr : m_templates.find(other.name);
				if (sibling) { // not drawn yet: retail's kit has it from the start
					other.weapon = std::make_unique<FireArm>(withExtraAmmo(player, *sibling));
				}
				if (!other.weapon) {
					continue;
				}
				other.weapon->shareMagazine(*player.weapon, player.weapon->magsLeft() != magsBefore);
			}
		}
	}
	if (player.weapon && player.weapon->takeClick()) {
		// The empty magazine's click (0x005c2ee0 -> the sound component's
		// 0x005dc160): no reload starts by itself without ammo.autoReload.
		weaponSound(WeaponSoundEvent::TriggerClick, player, player.object, player.weaponTemplate, player.body.position);
	}
	const bool reloadSound = player.weapon && player.weapon->reloading() && !wasReloading;
	if (reloadSound) {
		// The reload's start (0x005c0f40) tells each component (slot 0x48):
		// LPTargetComp's (0x005e23b0) with target.disableGuidanceOnReload
		// (+0xb1, as_av / eu_av) lets its missile in flight go unguided.
		if (inHand && integer(*inHand, "target.disableGuidanceOnReload", 0) != 0) {
			for (Projectile& round : m_projectiles) {
				if (round.player == player.id && round.settings && round.settings->seek == ProjectileSettings::Seek::Aim) {
					round.wireLost = true;
				}
			}
		}
		// The reload re-arms the weapon's fail and use messages (0x005c58a0,
		// 0x005c1010 through the component's slots 0x3c / 0x44).
		player.radioFailArmed = player.radioUseArmed = true;
	}
	// The weapon's Radio (its object component, 0x00656ac0 / 0x00656b90):
	// a pull of the trigger refused for want of ammo says failMessage, a
	// shot useMessage, once each until re-armed, on TCLocalTeam (10) as
	// the player's own message (0x005c2ee0, game slot 0x50).
	if (inHand && input.fire && !player.triggerWas && emptyBefore && !shot && player.radioFailArmed) {
		const auto it = inHand->settings().find("radio.failMessage");
		if (it != inHand->settings().end() && !it->second.empty()) {
			player.radioFailArmed = false;
			radioMessage(player.id, 10, it->second);
		}
	}
	if (inHand && shot && player.radioUseArmed) {
		const auto it = inHand->settings().find("radio.useMessage");
		if (it != inHand->settings().end() && !it->second.empty()) {
			player.radioUseArmed = false;
			radioMessage(player.id, 10, it->second);
		}
	}
	if (input.fire && !player.triggerWas) {
		++player.firePresses; // 0x0059b260: +0x250 on the fire's rising edge
	}
	player.triggerWas = input.fire;
	// The reload sound (which ends a burst's skips, 0x005dbfe0) follows the last round's fire sound.
	const bool fireSound = player.weapon && player.weapon->fireSoundThisTick();
	const int reloadEvent = player.weapon ? player.weapon->takeReloadSoundEvent() : 0;
	if (reloadEvent && !fireSound) {
		if (WeaponSoundEvent* e = weaponSound(WeaponSoundEvent::Reload, player, player.object, player.weaponTemplate,
				player.body.position)) {
			e->reloadState = reloadEvent;
		}
	}
	if (fireSound) {
		if (WeaponSoundEvent* e = weaponSound(WeaponSoundEvent::Fire, player, player.object, player.weaponTemplate,
				player.body.position + physics::Vec3 {0, 0.6f, 0})) {
			e->fireHeld = player.weapon->fireSoundHeld();
		}
		if (reloadEvent) {
			if (WeaponSoundEvent* e = weaponSound(WeaponSoundEvent::Reload, player, player.object, player.weaponTemplate,
					player.body.position)) {
				e->reloadState = reloadEvent;
			}
		}
	}
	if (shot) {
		if (gadget && !whileFiring) {
			for (auto it = m_supplies.begin(); it != m_supplies.end();) {
				if (it->owner == player.id && it->gadget == inHand->name()) {
					m_objects.remove(it->object);
					it = m_supplies.erase(it);
				} else {
					++it;
				}
			}
			const FireArmSettings& settings = player.weapon->settings();
			const float pitch = std::clamp(input.aimPitch + player.aimKickPitch, -89.0f, 89.0f);
			const physics::Mat3 aim = physics::Mat3::fromYawPitchRoll({lookYaw(player), -pitch, 0});
			// ThrownFireComp (0x005e4f80) uses the infantry view frame. Its
			// clearance rays use only projectileStartPosition.z as their reach.
			// Both stock hubs author zero, so they start at the view origin.
			const float eye = input.pose == SoldierPose::Prone ? -0.5f : input.pose == SoldierPose::Crouch ? 0.08f : 0.6f;
			physics::Vec3 at = player.body.position + physics::Vec3 {0, eye, 0};
			const auto start = inHand->settings().find("fire.projectileStartPosition");
			const float reach = start != inHand->settings().end() ? parseVec3(start->second).z : 0.0f;
			if (reach != 0.0f) {
				const physics::Vec3 forward = aim.rows[2] * reach;
				const physics::Vec3 right = aim.rows[0] * reach;
				const auto clear = [&](const physics::Vec3& offset) {
					float hit = 1;
					uint32_t object = 0;
					return !objectRayHit(at, at + offset * 1.1f, player.object, hit, object);
				};
				bool found = false;
				for (const physics::Vec3& offset : {forward, right, -right, -forward,
						 (forward + right) * 0.707f, (forward - right) * 0.707f,
						 (-forward + right) * 0.707f, (-forward - right) * 0.707f}) {
					if (clear(offset)) {
						at = at + offset;
						found = true;
						break;
					}
				}
				if (!found) {
					at.y += 1.0f;
				}
			}
			const physics::Vec3 rotation = (physics::Mat3::fromYawPitchRoll(settings.startRotation) * aim).yawPitchRoll();
			const auto projectile = inHand->settings().find("projectileTemplate");
			world::ObjectTemplate* hub = projectile != inHand->settings().end() ? m_templates.find(projectile->second) : nullptr;
			if (world::Object* placed = hub ? m_objects.create(hub, {at.x, at.y, at.z}, {rotation.x, rotation.y, rotation.z}) : nullptr) {
				placed->setTeam(player.team);
				// The thrown component sets the node's velocity after creation
				// (0x005e583c): throw speed times power plus root velocity.
				m_meshLaunches[placed->id()] = {player.object,
					player.body.velocity + aim.rows[2] * (settings.velocity * player.weapon->throwPower())};
				Supply supply {placed->id(), player.id, player.team, ability, inHand->name()};
				// A hub that carries a SupplyObject works as one (the
				// supply crates' update, 0x005d1710; stepCrates).
				for (const world::ChildTemplate& child : hub->children()) {
					const world::ObjectTemplate* c = m_templates.find(child.name);
					if (c && sameName(c->typeName(), "SupplyObject")) {
						Crate crate;
						crate.object = placed->id();
						crate.team = player.team;
						crate.storage = number(*c, "sharedStorageSize", 0) + number(*c, "healStorageSize", 0)
							+ number(*c, "ammoStorageSize", 0);
						crate.timeLeft = 1e9f;
						crate.settings = c;
						m_crates.push_back(std::move(crate));
						supply.crate = true;
						break;
					}
				}
				m_supplies.push_back(std::move(supply));
			}
		} else if (world::ObjectTemplate* beacon = beaconTemplate(inHand)) {
			// A squad leader's spawn beacon (armor.holdsSlBeacon): set down a
			// metre ahead, one per squad.
			if (player.squadLeader) {
				if (const auto old = m_beacons.find({player.team, player.squad}); old != m_beacons.end()) {
					m_objects.remove(old->second);
				}
				const float yaw = lookYaw(player) * 3.14159265f / 180.0f;
				physics::Vec3 at = player.body.position + physics::Vec3 {std::sin(yaw), 0, std::cos(yaw)};
				at.y = restHeight(player, at.x, at.z);
				if (world::Object* placed = m_objects.create(beacon, {at.x, at.y, at.z}, {lookYaw(player), 0, 0})) {
					placed->setTeam(player.team);
					m_beacons[{player.team, player.squad}] = placed->id();
					// The throw hands the squad's spawn point the pod
					// (0x005e5fd0: spawn.spawnInPod, spawn.spawnVehicle).
					const auto vehicle = inHand->settings().find("spawn.spawnVehicle");
					m_beaconPods[{player.team, player.squad}] =
						integer(*inHand, "spawn.spawnInPod", 0) != 0 && vehicle != inHand->settings().end() ? vehicle->second
																											: std::string();
				}
			}
		} else if (world::ObjectTemplate* drone = droneTemplate(inHand)) {
			// A squad leader's drone: launched to hover by its owner.
			if (player.squadLeader) {
				launchDrone(player, *inHand, *drone);
			}
		} else if (world::ObjectTemplate* deployable = deployableTemplate(inHand)) {
			// A deployable (the portable shield): set down a metre ahead,
			// one per owner and gadget; it stands until shot to pieces. A
			// sentry gun is one per deployer: its kit's (m_sentryKits), or
			// without a kit one per owner too.
			const auto key = std::make_pair(player.id, std::string(inHand->name()));
			const uint32_t sentryKit = isSentryGun(*deployable) ? player.kitObject : 0;
			if (sentryKit) {
				const auto old = std::find_if(m_sentryKits.begin(), m_sentryKits.end(),
					[sentryKit](const auto& sentry) { return sentry.second == sentryKit; });
				if (old != m_sentryKits.end()) {
					removeDeployed(old->first);
					m_sentryKits.erase(old);
				}
			} else {
				const auto [first, last] = m_deployed.equal_range(key);
				const auto old = std::find_if(first, last, [this](const auto& own) { return !m_sentryKits.count(own.second); });
				if (old != last) {
					removeDeployed(old->second);
				}
			}
			const float yaw = lookYaw(player) * 3.14159265f / 180.0f;
			physics::Vec3 at = player.body.position + physics::Vec3 {std::sin(yaw), 0, std::cos(yaw)};
			float surface = 0;
			uint32_t under = 0;
			at.y = surfaceBelow({at.x, player.body.position.y, at.z}, player.object, surface, under)
				? surface
				: restHeight(player, at.x, at.z);
			// Its frame as the ThrownFireComp's launch leaves it (0x005e5720,
			// after the fire 0x005f31d0): fire.projectileStartRotation
			// (+0xb4..+0xbc) turns the fire frame in the object's own frame
			// (0x006adb30(-roll, -pitch, -yaw) x the frame, 0x006acfa0). The
			// portable shield's 90/0/0 sets its panel (its root's geometry 0,
			// in its y-z plane) across the deployer's view, so the rounds
			// from that side meet its face, not its edge; the sentry gun's
			// deployer has none. Set down level (the fire frame's yaw).
			const physics::Vec3 frame = (physics::Mat3::fromYawPitchRoll(player.weapon->settings().startRotation)
				* physics::Mat3::fromYawPitchRoll({lookYaw(player), 0, 0}))
											.yawPitchRoll();
			if (world::Object* placed = m_objects.create(deployable, {at.x, at.y, at.z}, {frame.x, frame.y, frame.z})) {
				placed->setTeam(player.team);
				m_deployed.emplace(key, placed->id());
				if (sentryKit) {
					m_sentryKits[placed->id()] = sentryKit;
				}
				// Set down by its origin on a Titan's floor, the shield's and
				// the sentry gun's lowest vehicle-LOD vertices start 0.28 /
				// 0.21 m under it and the mesh test (each vertex traced from
				// the centre of mass, 0.2 / 0.25 m under the origin) never
				// meets the deck: the body falls through the hull.
				// enhanced.titanKitFloors stands it on the floor, held there
				// (addBodies). An item without a body here (the sonars, the
				// decoy) rides the Titan either way (stepTitanRiders).
				const bool titanFloor = under && titanByObject(under);
				m_meshLaunches[placed->id()] = {player.object, {}, titanFloor && titanKitFloors()};
				if (titanFloor) {
					rideTitanIfOn(placed->id(), under);
				}
				addSentryGun(player, *placed);
			}
		} else if (!gadget && player.projectile) {
			fire(player, std::clamp(input.aimPitch + player.aimKickPitch, -89.0f, 89.0f));
		}
		// The shot's recoil forces (0x005dd3f0): both drawn forces times the zoomModifier
		// while zoomed (0x005dd090).
		if (player.recoil.hasRecoilForce) {
			const float zoomScale = player.zoomed ? player.recoil.zoomModifier : 1.0f;
			player.recoilForceUp = player.recoilUp.sample(m_random) * zoomScale;
			player.recoilForceLeftRight = player.recoilLeftRight.sample(m_random) * zoomScale;
			player.lastShotTick = static_cast<int64_t>(m_ticks);
		}
		player.fired = true;
		++player.roundsFired;
	}
}

float GameWorld::lookYaw(const Player& player) const { return player.body.yawDegrees + player.control.twist(); }

void GameWorld::followSoldier(const Player& player, const world::Object& soldier)
{
	if (world::Object* held = player.weaponObject ? m_objects.find(player.weaponObject) : nullptr) {
		held->setPosition(soldier.position());
		held->setRotation(soldier.rotation());
		// A thrown weapon put away until it shows again (FireArm::hidden);
		// put away while swimming (0x005878b0: pose 3 or +0x30c, which
		// entering a seat clears, 0x0058cf00).
		held->setHidden(soldier.hidden() || (player.weapon && player.weapon->hidden())
			|| (player.body.swimming() && !player.vehicle));
		// The muzzle flash still burning follows the gun.
		physics::Vec3 at;
		physics::Mat3 rotation;
		if (player.muzzleUntil > m_time && weaponPlace(player, at, rotation)) {
			m_effects.setAnchor(player.weaponObject, at, rotation);
		}
	}
	followKit(player, soldier);
}

// A worn kit is its wearer's helmet, vest and pack: drawn with the
// soldier's skeleton (skeletonPose), where he is (0x00571230).
void GameWorld::followKit(const Player& player, const world::Object& soldier)
{
	if (world::Object* kit = player.kitObject ? m_objects.find(player.kitObject) : nullptr) {
		kit->setPosition(soldier.position());
		kit->setRotation(soldier.rotation());
		kit->setHidden(soldier.hidden());
	}
}

const physics::CollisionWorld* GameWorld::projectileCollision(uint32_t object) const
{
	if (object == 0) {
		return &m_projectileCollision;
	}
	for (const Body& body : m_bodies) {
		if (body.object == object) {
			return body.projectileMesh.get();
		}
	}
	return nullptr;
}

bool GameWorld::walkCycle(uint32_t vehicle, float& length, float& time) const
{
	for (const Body& body : m_bodies) {
		if (body.object == vehicle && body.animation) {
			body.animation->walkCycle(length, time);
			return true;
		}
	}
	for (const ObjectAnimation& a : m_objectAnimations) {
		if (a.object == vehicle && a.animation) {
			a.animation->walkCycle(length, time); // a joined client's ghost
			return true;
		}
	}
	return false;
}

bool GameWorld::entryPoint(uint32_t vehicle, physics::Vec3& at) const
{
	const Body* body = findBody(vehicle);
	const world::Object* object = body ? m_objects.find(vehicle) : nullptr;
	if (!object || !object->objectTemplate()) {
		return false;
	}
	const VehicleLayout& layout = const_cast<GameWorld*>(this)->vehicleLayout(*object->objectTemplate());
	if (layout.entries.empty()) {
		return false;
	}
	// The driver's own entry, else one for any seat, else the first.
	const VehicleLayout::Entry* pick = &layout.entries.front();
	for (const VehicleLayout::Entry& entry : layout.entries) {
		if (entry.seat == 0 || (entry.seat < 0 && pick->seat != 0)) {
			pick = &entry;
			if (entry.seat == 0) {
				break;
			}
		}
	}
	at = body->body.position + body->body.rotation.transform(pick->position);
	return true;
}

bool GameWorld::objectBox(uint32_t object, physics::Vec3& low, physics::Vec3& high) const
{
	const Body* body = findBody(object);
	if (!body || body->boxMax.x < body->boxMin.x) {
		return false;
	}
	low = body->boxMin;
	high = body->boxMax;
	return true;
}

float GameWorld::objectRadius(uint32_t object) const
{
	for (const Body& body : m_bodies) {
		if (body.object == object) {
			return body.objectRadius;
		}
	}
	return 0;
}

GameWorld::Body* GameWorld::findBody(uint32_t object)
{
	for (Body& body : m_bodies) {
		if (body.object == object) {
			return &body;
		}
	}
	return nullptr;
}

std::vector<uint32_t> GameWorld::vehicleObjects() const
{
	std::vector<uint32_t> found;
	for (const Body& body : m_bodies) {
		if (body.vehicle && m_objects.find(body.object)) {
			found.push_back(body.object);
		}
	}
	std::sort(found.begin(), found.end());
	found.erase(std::unique(found.begin(), found.end()), found.end());
	return found;
}

const Vehicle* GameWorld::vehicle(uint32_t object) const
{
	for (const Body& body : m_bodies) {
		if (body.object == object) {
			return body.vehicle.get();
		}
	}
	for (const Spinner& spinner : m_spinners) {
		if (spinner.object == object) {
			return spinner.vehicle.get();
		}
	}
	return nullptr;
}

float GameWorld::soldierFriction(uint32_t own, uint32_t other) const { return m_materials ? m_materials->friction(own, other) : 1.0f; }

const SoldierControl* GameWorld::soldierControl(int id) const
{
	const Player* player = findPlayer(id);
	return player && player->alive ? &player->control : nullptr;
}

const physics::SoldierBody* GameWorld::soldierBody(int id) const
{
	const Player* player = findPlayer(id);
	return player && player->alive ? &player->body : nullptr;
}

bool GameWorld::posesParts(uint32_t object) const
{
	return m_bonedObjects.count(object) || vehicle(object) || isTitan(object) || isDrone(object)
		|| std::any_of(m_sentryGuns.begin(), m_sentryGuns.end(), [object](const Drone& d) { return d.object == object; })
		|| std::any_of(m_pods.begin(), m_pods.end(), [object](const Pod& p) { return p.object == object; });
}

const FireArm* GameWorld::playerWeapon(int id) const
{
	const Player* player = findPlayer(id);
	return player && player->alive ? player->weapon.get() : nullptr;
}

bool GameWorld::partPose(uint32_t object, const std::string& part, world::Vec3& offset, world::Vec3& rotation, int preferredSeat) const
{
	// "<bundle>/<part>" (LevelRenderer): the seat whose yaw bundle that is
	// asks for the part, as several seats' parts share a name (a Titan's
	// guns' barrels, each under its own gun's base).
	if (const size_t slash = part.rfind('/'); slash != std::string::npos) {
		const std::string parent = part.substr(0, slash);
		const world::Object* placed = preferredSeat < 0 ? m_objects.find(object) : nullptr;
		const auto known = placed && placed->objectTemplate() ? m_layouts.find(placed->objectTemplate()->name()) : m_layouts.end();
		for (size_t i = 0; known != m_layouts.end() && i < known->second.seats.size(); ++i) {
			if (sameName(known->second.seats[i].yawBundle, parent)) {
				preferredSeat = static_cast<int>(i);
				break;
			}
		}
		return partPose(object, part.substr(slash + 1), offset, rotation, preferredSeat);
	}
	const bool siloBase = sameName(part, "Missile_Silo_base");
	if (siloBase || sameName(part, "Missile_Silo_Barrel")) {
		for (const Silo& silo : m_silos) {
			if (silo.object == object) {
				offset = {};
				rotation = siloBase ? world::Vec3 {silo.yaw, 0, 0} : world::Vec3 {0, silo.pitch, 0};
				return true;
			}
		}
		if (m_remotePartPose && m_remotePartPose(object, part, offset, rotation)) {
			return true;
		}
		// A placed silo used as scenery keeps its existing upright pose.
		if (!siloBase) {
			const world::Object* placed = m_objects.find(object);
			if (placed && placed->objectTemplate() && placed->objectTemplate()->name().compare(0, 12, "missile_silo") == 0) {
				offset = {};
				rotation = {0, -90, 0};
				return true;
			}
		}
	}
	// A drone's or sentry's parts: the auto controller turns its yaw bundle
	// (fireSentry's gunYaw, a world heading, against the body's) and tilts
	// its pitch bundle (down positive, as a seat gun's), and the rotor spins.
	for (const std::vector<Drone>* list : {&m_drones, &m_sentryGuns}) {
		for (const Drone& drone : *list) {
			if (drone.object != object) {
				continue;
			}
			const bool yaws = !drone.yawBundle.empty() && sameName(drone.yawBundle, part);
			const bool pitches = !drone.pitchBundle.empty() && sameName(drone.pitchBundle, part);
			if (yaws || pitches) {
				offset = {};
				rotation = {yaws ? std::remainder(drone.gunYaw * 57.29578f - drone.yaw, 360.0f) : 0.0f,
					pitches ? drone.gunPitch : 0.0f, 0};
				return true;
			}
			for (const Drone::Spin& spin : drone.spins) {
				if (sameName(spin.bundle, part)) {
					offset = {};
					rotation = {spin.angle[0], spin.angle[1], spin.angle[2]};
					return true;
				}
			}
		}
	}
	const Vehicle* state = vehicle(object);
	const bool pod = std::any_of(m_pods.begin(), m_pods.end(), [object](const Pod& p) { return p.object == object; });
	if (!state && !isTitan(object) && !pod) {
		return false;
	}
	// A gunner's bundles: the yaw one turns, the pitch one tilts (down positive).
	for (const Body& body : m_bodies) {
		if (body.object != object || body.guns.empty()) {
			continue;
		}
		const auto known = m_layouts.find(m_objects.find(object)->objectTemplate()->name());
		// A seat's camera turned by the mouse, about its pivot.
		for (size_t n = 0; known != m_layouts.end() && n <= known->second.seats.size(); ++n) {
			const int index = n == 0 ? preferredSeat : static_cast<int>(n - 1);
			if (index < 0 || static_cast<size_t>(index) >= known->second.seats.size() || static_cast<size_t>(index) >= body.looks.size() || (n > 0 && index == preferredSeat)) continue;
			const size_t i = static_cast<size_t>(index);
			const SeatLayout& seat = known->second.seats[i];
			if (!seat.camera.empty() && sameName(seat.camera, part)) {
				const Body::Look& look = body.looks[i];
				const physics::Mat3 turn = physics::Mat3::fromYawPitchRoll({look.yaw, look.pitch, 0});
				const physics::Vec3 o = seat.cameraPivot - turn.transform(seat.cameraPivot);
				offset = {o.x, o.y, o.z};
				rotation = {look.yaw, look.pitch, 0};
				return true;
			}
		}
		for (size_t n = 0; known != m_layouts.end() && n <= known->second.seats.size(); ++n) {
			const int index = n == 0 ? preferredSeat : static_cast<int>(n - 1);
			if (index < 0 || static_cast<size_t>(index) >= known->second.seats.size() || static_cast<size_t>(index) >= body.guns.size() || (n > 0 && index == preferredSeat)) continue;
			const size_t i = static_cast<size_t>(index);
			const SeatLayout& seat = known->second.seats[i];
			if (!seat.yawBundle.empty() && sameName(seat.yawBundle, part)) {
				// One bundle may take both inputs (the bipods' eu_down: yaw
				// and pitch, its child eu_bipod_toprotation set 40 up, so
				// the barrel and the camera under it hold look - restPitch
				// + 40 = the look).
				const bool pitches = !seat.pitchBundle.empty() && sameName(seat.pitchBundle, part);
				offset = {};
				rotation = {body.guns[i].yaw, pitches ? -body.guns[i].pitch : 0.0f, 0};
				return true;
			}
			if (!seat.pitchBundle.empty() && sameName(seat.pitchBundle, part)) {
				offset = {};
				rotation = {0, -body.guns[i].pitch, 0};
				return true;
			}
			for (const SeatLayout::PitchPart& more : seat.moreYawBundles) {
				if (sameName(more.name, part)) {
					offset = {};
					rotation = {std::clamp(body.guns[i].yaw, std::min(more.minPitch, more.maxPitch), std::max(more.minPitch, more.maxPitch)), 0, 0};
					return true;
				}
			}
			for (const SeatLayout::PitchPart& more : seat.morePitchBundles) {
				if (sameName(more.name, part)) {
					// Its own limits on the same input (down positive).
					const float low = std::min(more.minPitch, more.maxPitch), high = std::max(more.minPitch, more.maxPitch);
					offset = {};
					rotation = {0, std::clamp(-body.guns[i].pitch, low, high), 0};
					return true;
				}
			}
			// The gun's recoil slide along its own z (GunRecoil, 0x005ddd80).
			const int recoiled = body.guns[i].recoilWeapon;
			const std::string& slid = recoiled >= 0 && static_cast<size_t>(recoiled) < seat.weapons.size()
				? seat.weapons[static_cast<size_t>(recoiled)].weapon
				: seat.weapon;
			if (i < body.gunRecoil.size() && !slid.empty() && sameName(slid, part)) {
				const float back = body.gunRecoil[i].slide(m_ticks);
				if (back != 0) {
					offset = {0, 0, -back};
					rotation = {};
					return true;
				}
			}
		}
	}
	if (!state) {
		return false;
	}
	for (const Vehicle::Wheel& wheel : state->wheels()) {
		if (wheel.spring == part) {
			offset = {0, wheel.compression, 0};
			rotation = {0, wheel.angle * 57.29578f, 0};
			return true;
		}
		if (!wheel.steering.empty() && wheel.steering == part) {
			offset = {};
			rotation = {wheel.steer, 0, 0};
			return true;
		}
	}
	// The moving parts (RotationalBundle, Engine, Wing: rotors, thrusters,
	// flaps, turrets) turn by their axes' angles (degrees) in their own
	// frame, as Vehicle::updateParts composes them (turn * base * parent).
	for (const Vehicle::Part& p : state->parts()) {
		if (p.moves && sameName(p.name, part)) {
			offset = {};
			const physics::Vec3 turn = p.turnAngles();
			rotation = {turn.x, turn.y, turn.z};
			return true;
		}
	}
	return false;
}

std::vector<GameWorld::RoundCount> GameWorld::playerRounds(int id, bool hits, bool clear)
{
	Player* player = findPlayer(id);
	if (!player || player->weaponTemplate.empty()) {
		return {};
	}
	int& count = hits ? player->roundsHit : player->roundsFired;
	std::vector<RoundCount> counts {{player->weaponTemplate, count}};
	if (clear) {
		count = 0;
	}
	return counts;
}

world::Object* GameWorld::playerVehicle() const
{
	return m_objects.find(playerVehicleObject());
}

const Vehicle* GameWorld::playerVehicleState() const
{
	const uint32_t object = playerVehicleObject();
	return object ? vehicle(object) : nullptr;
}


const GameWorld::VehicleLayout& GameWorld::vehicleLayout(const world::ObjectTemplate& vehicle)
{
	const auto known = m_layouts.find(vehicle.name());
	if (known != m_layouts.end()) {
		return known->second;
	}
	VehicleLayout& layout = m_layouts[vehicle.name()];
	// seatInformation is optional: a vehicle that names no seat (eu_tank,
	// as_tank, the walkers, the APCs, as_ag) has a seat at each
	// PlayerControlObject of its tree, at its place; one that names any (the
	// Titans' gun hubs, the transports) has those alone.
	const std::function<bool(const world::ObjectTemplate&, int)> namesSeats = [&](const world::ObjectTemplate& t, int depth) {
		if (depth > 12) {
			return false;
		}
		if (t.typeName() == "PlayerControlObject" && t.settings().count("seatInformation")) {
			return true;
		}
		for (const world::ChildTemplate& child : t.children()) {
			const world::ObjectTemplate* c = m_templates.find(child.name);
			if (c && namesSeats(*c, depth + 1)) {
				return true;
			}
		}
		return false;
	};
	const bool named = namesSeats(vehicle, 0);
	// A bundle on the driver's PIRoll / PIPitch counts as the seat's look
	// only with a firearm under it (the hover tank's barrel), not another
	// seat's (the rotor heads' PIPitch / PIRoll fly the transports).
	const std::function<bool(const world::ObjectTemplate&, int)> armsBelow = [&](const world::ObjectTemplate& t, int depth) {
		if (depth > 12) {
			return false;
		}
		for (const world::ChildTemplate& child : t.children()) {
			const world::ObjectTemplate* c = m_templates.find(child.name);
			if (c && c->typeName() == "GenericFireArm") {
				return true;
			}
			if (c && c->typeName() != "PlayerControlObject" && armsBelow(*c, depth + 1)) {
				return true;
			}
		}
		return false;
	};
	// What carries the node being walked (SeatLayout::Anchor): the bone
	// part above it (boneIndex, with the template's bundleSkeleton: the
	// skeleton helper 0x0063d340 keeps such parts, 0x0063d5e0) and the
	// seat whose yaw bundle it sits under; and the seat whose pitch bundle
	// it is under (its other pitch bundles there would turn twice).
	const bool skeleton = vehicle.settings().count("bundleSkeleton") != 0;
	SeatLayout::Anchor carried;
	int pitchSeat = -1;
	std::vector<bool> anchored;
	std::vector<physics::Mat3> pitchFrames; // each seat's pitch bundle's frame (SeatLayout::restPitch)
	// Where each node of the tree lies (by name, the first), for the seats'
	// seatInformation objects; and each seat's place as written.
	std::map<std::string, std::pair<physics::Vec3, physics::Mat3>, world::CaseInsensitiveLess> places;
	std::vector<physics::Vec3> seatPlaces;
	// Depth first from the root; `seat` is the seat whose subtree this is.
	// Each child sits at its offset turned by its parents' rotations, and
	// adds its own rotation (as Vehicle::fromTemplate places the wheels).
	std::vector<std::pair<int, size_t>> yawParts; // the seats' moreYawBundles above the node walked
	// The nearest node with an Armor component on the path to the node
	// walked, itself included (SeatLayout::yawArmour).
	const world::ObjectTemplate* armoured = nullptr;
	std::vector<size_t> partPath;
	const std::function<void(const world::ObjectTemplate&, physics::Vec3, physics::Mat3, int, int)> walk =
		[&](const world::ObjectTemplate& t, physics::Vec3 at, physics::Mat3 turn, int seat, int depth) {
			if (depth > 12) {
				return;
			}
			const size_t yawPartsBefore = yawParts.size();
			const world::ObjectTemplate* const armouredBefore = armoured;
			if (std::any_of(t.components().begin(), t.components().end(),
					[](const std::string& c) { return sameName(c, "Armor"); })) {
				armoured = &t;
			}
			const auto& settings = t.settings();
			places.emplace(t.name(), std::make_pair(at, turn));
			const auto info = settings.find("seatInformation");
			// Titan pod arrays have their own entry points but no seatInformation.
			const bool ownEntry = std::any_of(t.children().begin(), t.children().end(), [&](const auto& child) {
				const auto* c = m_templates.find(child.name);
				return c && c->typeName() == "EntryPoint";
			});
			const bool controlObject = t.typeName() == "PlayerControlObject"
				|| (t.typeName() == "Parachute" && number(t, "isPod", 0) != 0);
			if (controlObject && (info != settings.end() || !named || (ownEntry && armsBelow(t, 0)))) {
				if (info == settings.end()) {
					seatPlaces.push_back({});
				}
				SeatLayout added;
				added.name = t.name();
				if (info != settings.end()) {
					char name[128] = {};
					char position[64] = {};
					char rotation[64] = {};
					std::sscanf(info->second.c_str(), "%127s %63s %63s", name, position, rotation);
					added.position = at + turn.transform(parseVec3(position));
					// The seat's matrix is seatInformation's in the
					// PlayerControlObject's frame (0x00587a30's seat matrix):
					// a seat placed turned (eu_fav_openPosition, setRotation
					// 180: the kneeling passenger looks out over the tail)
					// takes its placement's turn too.
					added.rotation = (physics::Mat3::fromYawPitchRoll(parseVec3(rotation)) * turn).yawPitchRoll();
					added.seatParent = name;
					seatPlaces.push_back(parseVec3(position));
				} else {
					added.position = at;
					added.rotation = turn.yawPitchRoll();
				}
				const auto animation = settings.find("seatAnimationSystem");
				if (animation != settings.end()) {
					added.animationSystem = animation->second;
				}
				added.leftLimit = number(t, "seatLeftRotationLimit", 0);
				added.rightLimit = number(t, "seatRightRotationLimit", 0);
				const auto exit = settings.find("soldierExitLocation");
				if (exit != settings.end()) {
					added.exit = at + turn.transform(parseVec3(exit->second));
					added.hasExit = true;
					added.exitLocal = parseVec3(exit->second);
				}
				added.frameAt = at;
				added.frameTurn = turn;
				if (const auto alt = settings.find("altSoldierExitPosition"); alt != settings.end()) {
					added.altExitLocal = parseVec3(alt->second);
				}
				added.restrictedExit = number(t, "hasRestrictedExit", 0) != 0;
				added.maintainCameraOnExit = number(t, "maintainCameraOnExit", 0) != 0;
				added.maintainCameraOnExitToOther = number(t, "maintainCameraOnExitToOtherVehicle", 0) != 0;
				added.dontClearTeamOnExit = number(t, "dontClearTeamOnExit", 0) != 0;
				added.exitSpeedMod = number(t, "exitSpeedMod", 1);
				added.category = vehicleCategory(vehicle);
				if (const auto toggle = settings.find("specialToggleWeaponInput"); toggle != settings.end()) {
					added.specialToggleInput = sameName(toggle->second, "PIAltFire") ? 31
						: sameName(toggle->second, "PIFlareFire")                 ? 47
						: sameName(toggle->second, "PIFire")                      ? 8
																				  : -1;
				}
				added.seatAnchor = carried;
				layout.seats.push_back(added);
				anchored.push_back(false);
				seat = static_cast<int>(layout.seats.size()) - 1;
			}
			const auto anchorGun = [&](SeatLayout& owner) {
				if (!anchored[static_cast<size_t>(seat)]) {
					anchored[static_cast<size_t>(seat)] = true;
					owner.gunAnchor = carried;
				}
			};
			bool yawHere = false, pitchHere = false;
			if (seat >= 0) {
				SeatLayout& owner = layout.seats[static_cast<size_t>(seat)];
				const auto look = [&](const char* key, const char* input) {
					const auto it = settings.find(key);
					return it != settings.end() && sameName(it->second, input);
				};
				// 0x00563bd0's axes (Vehicle.h's RotationAxis), x for yaw, y for pitch.
				const auto vec = [&](const char* key) {
					const auto it = settings.find(key);
					return it != settings.end() ? parseVec3(it->second) : physics::Vec3 {};
				};
				const auto axis = [&](int i, bool on) {
					RotationAxis a;
					if (!on) {
						return a;
					}
					const auto pick = [i](const physics::Vec3& v) { return i == 0 ? v.x : v.y; };
					a.minRotation = pick(vec("minRotation"));
					a.maxRotation = pick(vec("maxRotation"));
					a.maxSpeed = pick(vec("maxSpeed"));
					a.acceleration = pick(vec("acceleration"));
					a.deAcceleration = pick(vec("deAcceleration"));
					a.continuousSpeed = pick(vec("continousRotationSpeed"));
					a.automaticReset = number(t, "automaticReset", 0) != 0;
					a.snapToZero = number(t, "snapToZeroOnNoInput", 0) != 0;
					a.useDeAcceleration = number(t, "useDeAcceleration", 0) != 0;
					a.capMaxSpeed = number(t, "capMaxSpeed", 0) != 0;
					a.maxSpeedMod = number(t, "maxSpeedMod", 0);
					return a;
				};
				if (t.typeName() == "Camera" && owner.camera.empty()
					&& (look("inputToYaw", "PIMouseLookX") || look("inputToPitch", "PIMouseLookY"))) {
					owner.camera = t.name();
					owner.cameraRegulateYaw = vec("regulateVector").x;
					owner.cameraIgnoreYaw = vec("ignoreParentRotation").x;
					owner.cameraIgnorePitch = vec("ignoreParentRotation").y;
					owner.cameraYaw = axis(0, look("inputToYaw", "PIMouseLookX"));
					owner.cameraPitch = axis(1, look("inputToPitch", "PIMouseLookY"));
					owner.cameraPivot = vec("pivotPosition");
					owner.cameraToggleMouseLook = number(t, "toggleMouseLook", 0) != 0;
				}
				if (t.typeName() == "Camera") {
					SeatLayout::SeatCamera camera;
					camera.name = t.name();
					camera.id = static_cast<int>(number(t, "CameraId", -1));
					camera.at = at;
					camera.turn = turn;
					camera.ridesGun = carried.yawSeat == seat || pitchSeat == seat;
					owner.cameras.push_back(std::move(camera));
				}
				if (t.typeName() == "GenericFireArm") {
					anchorGun(owner);
					for (const auto& [partSeat, part] : yawParts) {
						if (partSeat == seat) {
							owner.moreYawBundles[part].carriesGun = true;
						}
					}
					if (owner.weapons.empty() && !owner.pitchBundle.empty()
						&& static_cast<size_t>(seat) < pitchFrames.size()) {
						// turn = rest x the bundle's frame (rows compose as
						// local x parent): rest = turn x frame^T.
						const physics::Mat3& f = pitchFrames[static_cast<size_t>(seat)];
						physics::Mat3 back;
						back.rows[0] = {f.rows[0].x, f.rows[1].x, f.rows[2].x};
						back.rows[1] = {f.rows[0].y, f.rows[1].y, f.rows[2].y};
						back.rows[2] = {f.rows[0].z, f.rows[1].z, f.rows[2].z};
						owner.restPitch = -(turn * back).yawPitchRoll().y;
					}
					SeatWeapon w;
					w.weapon = t.name();
					w.weaponPosition = at;
					w.weaponPath = partPath;
					// fire.fireInput (the fire component's template +0x50, PIFire
					// by default) picks the group (0x005cc5e0).
					const auto input = settings.find("fire.fireInput");
					const std::string fireInput = input != settings.end() ? input->second : std::string("PIFire");
					// Some tank parts are GenericFireArm geometry holders without
					// a fire component (AS_TANK_TurretSmallFirearm). They have no
					// fire input and must not displace the actual cannon in group 0.
					const bool hasFire = std::any_of(t.components().begin(), t.components().end(), [&](const auto& c) {
						return c.size() >= 8 && sameName(c.substr(c.size() - 8), "FireComp");
					}) || settings.count("projectileTemplate") || settings.count("fire.fireInput")
						|| settings.count("fire.roundsPerMinute") || settings.count("ammo.magSize");
					const bool geometryOnly = settings.count("geometryPart") && !hasFire;
					w.group = geometryOnly ? -1 : sameName(fireInput, "PIFire") ? 0
						: sameName(fireInput, "PIAltFire") ? 1
						: sameName(fireInput, "PIFlareFire") ? 2 : -1;
					w.itemIndex = static_cast<int>(number(t, "itemIndex", -1));
					w.selectable = number(t, "isSelectable", 1) != 0;
					w.podLauncher = number(t, "fire.isPodLauncher", 0) != 0;
					if (const auto ai = settings.find("aiTemplate"); ai != settings.end()) {
						w.aiTemplate = ai->second;
					}
					w.fireInCameraDof = number(t, "fire.fireInCameraDof", 0) != 0;
					w.fireInCameraDofLocked = number(t, "fire.fireInCameraDofLocked", 0) != 0;
					if (const auto start = settings.find("fire.projectileStartPosition"); start != settings.end()) {
						w.startPosition = parseVec3(start->second);
						w.hasStartPosition = true;
					}
					// 0x005d6d20: the gun's own children named by fire.addBarrelName, in the tree's order.
					if (const auto names = settings.find("fire.addBarrelName.list"); names != settings.end()) {
						std::vector<std::string> wanted;
						for (size_t i = 0; i < names->second.size();) {
							const size_t end = std::min(names->second.find(' ', i), names->second.size());
							if (end > i) {
								wanted.push_back(names->second.substr(i, end - i));
							}
							i = end + 1;
						}
						for (size_t i = 0; i < t.children().size(); ++i) {
							const world::ChildTemplate& child = t.children()[i];
							if (std::any_of(wanted.begin(), wanted.end(), [&](const std::string& n) { return sameName(n, child.name); })) {
								w.barrels.push_back({at + turn.transform({child.position.x, child.position.y, child.position.z}), i});
							}
						}
					}
					const auto& components = t.components();
					const auto has = [&](const char* c) { return std::find(components.begin(), components.end(), c) != components.end(); };
					if (has("WeaponBasedRecoilComp")) {
						w.cameraRecoilSpeed = number(t, "recoil.cameraRecoilSpeed", 0);
						w.cameraRecoilSize = number(t, "recoil.cameraRecoilSize", 0);
						w.gunRecoil = GunRecoil::fromTemplate(t);
					}
					if (has("ToggleCameraComp")) {
						w.startCameraId = static_cast<int>(number(t, "zoom.startCameraId", -1));
						w.startCameraViewMode = static_cast<int>(number(t, "zoom.startCameraViewMode", 2));
					}
					if (has("SimpleDeviationComp")) {
						w.deviation = DeviationBuildUp::fromTemplate(t);
						w.hasDeviation = true;
					}
					// ActiveDefenseAmmoComp: protectionRadius (executor 0x004e75e5,
					// +0x6c) and detonateMaterial (0x004e7720, +0x68).
					if (has("ActiveDefenseAmmoComp")) {
						w.activeDefense = true;
						w.protectionRadius = number(t, "ammo.protectionRadius", 0);
						w.detonateMaterial = static_cast<int>(number(t, "ammo.detonateMaterial", 0));
					}
					owner.weapons.push_back(std::move(w));
				}
				if (t.typeName() == "RotationalBundle") {
					const bool mouseYaw = look("inputToYaw", "PIMouseLookX") || (look("inputToYaw", "PIRoll") && armsBelow(t, 0));
					const bool driverPitch = look("inputToPitch", "PIPitch") && armsBelow(t, 0);
					const bool mousePitch = look("inputToPitch", "PIMouseLookY") || driverPitch;
					if (mouseYaw && owner.yawBundle.empty()) {
						anchorGun(owner);
						yawHere = true;
						owner.yawBundle = t.name();
						owner.yawArmour = armoured;
						owner.yawPivot = at;
						owner.frameYaw = turn.yawPitchRoll().x;
						owner.yawAxis = axis(0, true);
						if (const auto reg = settings.find("regulateVector"); reg != settings.end()) {
							owner.regulateYaw = parseVec3(reg->second).x;
						}
						if (const auto speed = settings.find("maxSpeed"); speed != settings.end()) {
							owner.yawSpeed = parseVec3(speed->second).x;
						}
						if (const auto ignore = settings.find("ignoreParentRotation"); ignore != settings.end()) {
							owner.ignoreParentYaw = parseVec3(ignore->second).x;
						}
						owner.yawStabilized = number(t, "automaticYawStabilization", 0) != 0;
						if (const auto suppress = settings.find("surpressPlayerInputVector"); suppress != settings.end()) {
							owner.suppressYaw = parseVec3(suppress->second).x;
						}
						const auto low = settings.find("minRotation");
						const auto high = settings.find("maxRotation");
						if (low != settings.end() && high != settings.end()
							&& parseVec3(low->second).x < parseVec3(high->second).x) {
							owner.minYaw = parseVec3(low->second).x;
							owner.maxYaw = parseVec3(high->second).x;
						}
					}
					if (mouseYaw && !owner.yawBundle.empty() && !sameName(owner.yawBundle, t.name())) {
						SeatLayout::PitchPart part;
						part.name = t.name();
						part.minPitch = -360;
						part.maxPitch = 360;
						if (const auto low = settings.find("minRotation"); low != settings.end()) {
							part.minPitch = parseVec3(low->second).x;
						}
						if (const auto high = settings.find("maxRotation"); high != settings.end()) {
							part.maxPitch = parseVec3(high->second).x;
						}
						part.restYaw = std::remainder(turn.yawPitchRoll().x - owner.frameYaw, 360.0f);
						owner.moreYawBundles.push_back(part);
						yawParts.emplace_back(seat, owner.moreYawBundles.size() - 1);
					}
					if (mousePitch && owner.pitchBundle.empty()) {
						anchorGun(owner);
						pitchHere = true;
						owner.pitchBundle = t.name();
						owner.pitchArmour = armoured;
						owner.pitchUsesDriverInput = driverPitch;
						owner.pitchAxis = axis(1, true);
						owner.pitchFrame = turn;
						owner.hasPitchFrame = true;
						pitchFrames.resize(layout.seats.size());
						pitchFrames[static_cast<size_t>(seat)] = turn;
						if (const auto ignore = settings.find("ignoreParentRotation"); ignore != settings.end()) {
							owner.ignoreParentPitch = parseVec3(ignore->second).y;
						}
						const auto low = settings.find("minRotation");
						const auto high = settings.find("maxRotation");
						if (low != settings.end()) {
							owner.minPitch = parseVec3(low->second).y;
						}
						if (high != settings.end()) {
							owner.maxPitch = parseVec3(high->second).y;
						}
					} else if (mousePitch && pitchSeat != seat) {
						SeatLayout::PitchPart part;
						part.name = t.name();
						if (const auto low = settings.find("minRotation"); low != settings.end()) {
							part.minPitch = parseVec3(low->second).y;
						}
						if (const auto high = settings.find("maxRotation"); high != settings.end()) {
							part.maxPitch = parseVec3(high->second).y;
						}
						owner.morePitchBundles.push_back(part);
					}
				}
			}
			// Under this seat's yaw bundle the parts ride its turret; under
			// its pitch bundle its other pitch bundles are left alone.
			const SeatLayout::Anchor carriedBefore = carried;
			const int pitchSeatBefore = pitchSeat;
			if (yawHere) {
				carried.yawSeat = seat;
			}
			if (pitchHere) {
				pitchSeat = seat;
			}
			for (const world::ChildTemplate& child : t.children()) {
				const world::ObjectTemplate* c = m_templates.find(child.name);
				if (!c) {
					continue;
				}
				const physics::Vec3 childAt = at + turn.transform({child.position.x, child.position.y, child.position.z});
				const physics::Mat3 childTurn =
					physics::Mat3::fromYawPitchRoll({child.rotation.x, child.rotation.y, child.rotation.z}) * turn;
				// The vehicle's EntryPoints anywhere in its tree (the entry
				// search 0x005a98e0 takes every EntryPoint object, class
				// 0x9477, whose root is the vehicle: us_heavy_mech's hang
				// under its pelvis and turret bundles), and a seat's own (the
				// Titans' gun hubs: EntryPoint children of each seat's
				// PlayerControlObject, setEntryRadius 5, at its console),
				// which lead to that seat.
				if (c->typeName() == "EntryPoint") {
					const float radius = number(*c, "entryRadius", number(*c, "setEntryRadius", 3));
					const bool seatOwn = depth > 0 && seat >= 0 && t.typeName() == "PlayerControlObject";
					layout.entries.push_back({childAt, radius, seatOwn ? seat : -1});
					continue;
				}
				const SeatLayout::Anchor above = carried;
				if (skeleton && number(*c, "boneIndex", -1) >= 0) {
					// A bone part (and its subtree) sits where its bone puts it.
					carried.bone = c->name();
					carried.boneAt = childAt;
					carried.boneTurn = childTurn;
				}
				partPath.push_back(static_cast<size_t>(&child - t.children().data()));
				walk(*c, childAt, childTurn, seat, depth + 1);
				partPath.pop_back();
				carried = above;
			}
			carried = carriedBefore;
			pitchSeat = pitchSeatBefore;
			yawParts.resize(yawPartsBefore);
			armoured = armouredBefore;
		};
	walk(vehicle, {}, physics::Mat3 {}, -1, 0);
	// The object each seat's soldier sits on (SeatLayout::seatParent): found
	// in the tree, he is shown there; on another node (the static guns'
	// cockpits) his place is that node's, and when that node is a seat's
	// yaw bundle he turns with it.
	for (size_t i = 0; i < layout.seats.size(); ++i) {
		SeatLayout& seat = layout.seats[i];
		const auto found = seat.seatParent.empty() ? places.end() : places.find(seat.seatParent);
		seat.seatShown = found != places.end();
		if (!seat.seatShown || sameName(seat.seatParent, seat.name) || i >= seatPlaces.size()) {
			continue;
		}
		seat.position = found->second.first + found->second.second.transform(seatPlaces[i]);
		for (size_t k = 0; k < layout.seats.size(); ++k) {
			if (sameName(layout.seats[k].yawBundle, seat.seatParent)) {
				seat.seatAnchor.yawSeat = static_cast<int>(k);
			}
		}
	}
	// Each seat's SeatWeapon part: its first PIFire weapon, else its first.
	for (SeatLayout& seat : layout.seats) {
		for (size_t i = 0; i < seat.weapons.size() && seat.primary < 0; ++i) {
			seat.primary = seat.weapons[i].group == 0 ? static_cast<int>(i) : -1;
		}
		if (seat.primary < 0 && !seat.weapons.empty()) {
			seat.primary = 0;
		}
		if (seat.primary >= 0) {
			static_cast<SeatWeapon&>(seat) = seat.weapons[static_cast<size_t>(seat.primary)];
		}
	}
	return layout;
}

std::vector<GameWorld::SeatLayout> GameWorld::vehicleSeats(uint32_t object)
{
	const world::Object* found = m_objects.find(object);
	if (!found || !found->objectTemplate()) {
		return {};
	}
	std::vector<SeatLayout> seats = vehicleLayout(*found->objectTemplate()).seats;
	// Each seat's weapon as it has selected it.
	for (const Body& body : m_bodies) {
		if (body.object != object) {
			continue;
		}
		for (size_t i = 0; i < seats.size() && i < body.guns.size(); ++i) {
			const int active = body.guns[i].active[0];
			if (active >= 0 && static_cast<size_t>(active) < seats[i].weapons.size() && active != seats[i].primary) {
				static_cast<SeatWeapon&>(seats[i]) = seats[i].weapons[static_cast<size_t>(active)];
			}
		}
		break;
	}
	return seats;
}

int GameWorld::firstSeatPart(uint32_t object)
{
	const world::Object* found = m_objects.find(object);
	if (!found || !found->objectTemplate()) {
		return 0;
	}
	const std::vector<SeatLayout>& seats = vehicleLayout(*found->objectTemplate()).seats;
	return !seats.empty() && seats.front().name != found->objectTemplate()->name() ? 1 : 0;
}

int GameWorld::seatWeaponIndex(uint32_t vehicle, int seat, int group) const
{
	for (const Body& body : m_bodies) {
		if (body.object == vehicle && seat >= 0 && static_cast<size_t>(seat) < body.guns.size() && group >= 0 && group < 3) {
			return body.guns[static_cast<size_t>(seat)].active[group];
		}
	}
	return -1;
}

void GameWorld::killTemplates(const PlayerInfo& killer, const world::ObjectTemplate*& vehicle,
	const world::ObjectTemplate*& weapon)
{
	vehicle = weapon = nullptr;
	if (const world::Object* object = m_objects.find(killer.vehicle ? killer.vehicle : killer.soldier)) {
		vehicle = object->objectTemplate();
	}
	if (killer.vehicle) {
		const int index = killer.seat >= 0 ? seatWeaponIndex(killer.vehicle, killer.seat) : -1;
		const auto seats = vehicleSeats(killer.vehicle);
		if (index >= 0 && static_cast<size_t>(killer.seat) < seats.size()
			&& static_cast<size_t>(index) < seats[static_cast<size_t>(killer.seat)].weapons.size()) {
			weapon = m_templates.find(seats[static_cast<size_t>(killer.seat)].weapons[static_cast<size_t>(index)].weapon);
		}
		return;
	}
	if (!killer.killWeapon.empty()) {
		weapon = m_templates.find(killer.killWeapon);
		return;
	}
	for (const auto& [slot, name] : killer.carried) {
		if (slot == killer.inHandSlot) {
			weapon = m_templates.find(name);
		}
	}
}

bool GameWorld::seatDucking(uint32_t vehicle, int seat) const
{
	const world::Object* object = m_objects.find(vehicle);
	const std::vector<int> occupants = vehicleOccupants(vehicle);
	if (!object || !object->objectTemplate() || seat < 0 || static_cast<size_t>(seat) >= occupants.size()) {
		return false;
	}
	const Player* player = findPlayer(occupants[static_cast<size_t>(seat)]);
	const auto known = m_layouts.find(object->objectTemplate()->name());
	if (!player || known == m_layouts.end() || static_cast<size_t>(seat) >= known->second.seats.size()) {
		return false;
	}
	const world::ObjectTemplate* seatTemplate = m_templates.find(known->second.seats[static_cast<size_t>(seat)].name);
	return player->input.pose == SoldierPose::Crouch && seatTemplate && number(*seatTemplate, "allowDucking", 0) != 0;
}

const FireArm* GameWorld::seatFireArm(uint32_t vehicle, int seat, int index) const
{
	for (const Body& body : m_bodies) {
		if (body.object != vehicle || seat < 0 || static_cast<size_t>(seat) >= body.guns.size()) {
			continue;
		}
		const Body::Gun& gun = body.guns[static_cast<size_t>(seat)];
		if (index >= 0 && index == gun.active[0]) {
			return gun.weapon.get();
		}
		return index >= 0 && static_cast<size_t>(index) < gun.arms.size() ? gun.arms[static_cast<size_t>(index)].weapon.get()
																		  : nullptr;
	}
	return nullptr;
}

float GameWorld::shieldRadius(uint32_t vehicle) const
{
	for (const Body& body : m_bodies) {
		if (body.object == vehicle) {
			return body.shieldLeft > 0 ? body.shieldRadius : 0.0f;
		}
	}
	return 0;
}

std::vector<int> GameWorld::vehicleOccupants(uint32_t object) const
{
	for (const Body& body : m_bodies) {
		if (body.object == object) {
			return body.occupants;
		}
	}
	return {};
}

float GameWorld::animationDurationFor(uint32_t object) const
{
	if (std::find(m_flagObjects.begin(), m_flagObjects.end(), object) == m_flagObjects.end()
		|| !m_animationSystems || !m_loadAnimationSystem) {
		return 0.0f;
	}
	const world::Object* flag = m_objects.find(object);
	const world::ObjectTemplate* t = flag ? flag->objectTemplate() : nullptr;
	if (!t) {
		return 0.0f;
	}
	const auto systemPath = t->settings().find("animationSystem1P");
	if (systemPath == t->settings().end()) {
		return 0.0f;
	}
	const anim::AnimationSystemTemplate* system = m_loadAnimationSystem(systemPath->second);
	const int clipIndex = system ? system->findClip(animationFor(object)) : -1;
	return clipIndex >= 0 ? system->clips()[static_cast<size_t>(clipIndex)].length : 0.0f;
}

bool GameWorld::gunAim(uint32_t vehicle, int seat, float& yaw, float& pitch) const
{
	static const std::vector<SeatLayout::PitchPart> kNoParts;
	for (const Body& body : m_bodies) {
		if (body.object == vehicle && seat >= 0 && static_cast<size_t>(seat) < body.guns.size()
			&& body.guns[static_cast<size_t>(seat)].weapon) {
			const auto known = m_layouts.find(m_objects.find(vehicle)->objectTemplate()->name());
			const bool laid = known != m_layouts.end() && static_cast<size_t>(seat) < known->second.seats.size();
			const float frame = laid ? known->second.seats[static_cast<size_t>(seat)].frameYaw : 0.0f;
			const float turned = body.guns[static_cast<size_t>(seat)].yaw;
			yaw = frame + turned;
			// The yaw parts on the same look above the firearm turn the barrel
			// too, each within its own limits (partPose): AIDLL aims from the
			// weapon's own frame (0x1008e940), which they carry.
			for (const SeatLayout::PitchPart& more : laid ? known->second.seats[static_cast<size_t>(seat)].moreYawBundles : kNoParts) {
				if (more.carriesGun) {
					yaw += more.restYaw + std::clamp(turned, std::min(more.minPitch, more.maxPitch), std::max(more.minPitch, more.maxPitch));
				}
			}
			yaw = std::remainder(yaw, 360.0f);
			pitch = body.guns[static_cast<size_t>(seat)].pitch;
			return true;
		}
	}
	return false;
}

bool GameWorld::seatYaw(uint32_t vehicle, int seat, float& yaw) const
{
	const world::Object* object = m_objects.find(vehicle);
	if (!object || !object->objectTemplate() || seat < 0) {
		return false;
	}
	const auto known = m_layouts.find(object->objectTemplate()->name());
	if (known == m_layouts.end() || static_cast<size_t>(seat) >= known->second.seats.size()
		|| known->second.seats[static_cast<size_t>(seat)].yawBundle.empty()) {
		return false;
	}
	for (const Body& body : m_bodies) {
		if (body.object == vehicle) {
			if (static_cast<size_t>(seat) >= body.guns.size()) {
				return false;
			}
			yaw = body.guns[static_cast<size_t>(seat)].yaw;
			return true;
		}
	}
	return false;
}

bool GameWorld::drivesSeat(uint32_t vehicle, int seat) const { return seat == 0 && this->vehicle(vehicle) != nullptr; }

bool GameWorld::gadgetScan(const world::ObjectTemplate& gadget, float& radius, bool& ammo, bool& whileFiring)
{
	Ability ability;
	if (!abilityOf(gadget, ability, whileFiring)) {
		return false;
	}
	radius = ability.radius;
	ammo = ability.ammo;
	return true;
}

bool GameWorld::abilityOf(const world::ObjectTemplate& gadget, Ability& ability, bool& whileFiring)
{
	const auto type = gadget.settings().find("ammo.replenishingType");
	if (type == gadget.settings().end()) {
		return false;
	}
	ability.ammo = type->second == "RTAmmo";
	ability.radius = number(gadget, "ammo.abilityRadius", 0);
	ability.strength = number(gadget, "ammo.abilityStrength", 0);
	ability.material = static_cast<uint32_t>(integer(gadget, "ammo.abilityMaterial", 0));
	ability.drain = number(gadget, "ammo.abilityDrain", 0);
	whileFiring = integer(gadget, "ammo.onlyActiveWhileFiring", 0) != 0;
	return true;
}

int GameWorld::soldierAmmoLevel(const Player& player) const
{
	float level = 1;
	bool first = true;
	const auto weigh = [&](const world::ObjectTemplate* t, const FireArmSettings& settings, int count) {
		// Slot 0xb8 -1 (no magazines), or none to measure by.
		if ((t && integer(*t, "ammo.allowReplenish", 1) == 0) || settings.nrOfMags <= 0 || settings.magSize < 0) {
			return;
		}
		const float share = static_cast<float>(count) / static_cast<float>(settings.nrOfMags);
		level = first ? share : (share + level) * 0.5f;
		first = false;
	};
	// In the kit's order, drawn or not.
	for (size_t i = 0; i < player.carried.size(); ++i) {
		const Player::Carried& c = player.carried[i];
		const world::ObjectTemplate* t = m_templates.find(c.name);
		const FireArm* weapon = c.weapon ? c.weapon.get() : static_cast<int>(i) == player.inHand ? player.weapon.get() : nullptr;
		if (weapon) {
			weigh(t, weapon->settings(), weapon->magazines() - (weapon->roundsInMag() == 0 ? 1 : 0));
		} else if (t) {
			const FireArmSettings settings = withExtraAmmo(player, *t);
			weigh(t, settings, settings.nrOfMags);
		}
	}
	return static_cast<int>(std::floor(std::clamp(level * 15.0f, 0.0f, 15.0f)));
}

float GameWorld::vehicleAmmoShare(const Body& body) const
{
	if (!body.vehicle || body.wreckTime >= 0 || body.guns.empty()) {
		return 1;
	}
	const auto share = [](const FireArm* weapon) {
		if (!weapon || weapon->settings().magSize < 0) {
			return 1.0f;
		}
		const FireArmSettings& settings = weapon->settings();
		if (settings.nrOfMags < 0 || !weapon->canReplenish()) {
			return 1.0f; // 0x005c8060: without end left out, one that takes nothing full
		}
		const bool rounds = settings.nrOfMags == 1;
		const int capacity = rounds ? settings.magSize : settings.nrOfMags;
		const int count = rounds ? weapon->roundsInMag() : weapon->magazines();
		return capacity > 0 ? std::clamp(static_cast<float>(count) / capacity, 0.0f, 1.0f) : 1.0f;
	};
	const Body::Gun& root = body.guns.front();
	float level = share(root.weapon.get());
	for (const Body::Arm& arm : root.arms) {
		level = std::min(level, share(arm.weapon.get()));
	}
	return level;
}

void GameWorld::abilityBarKit(const world::ObjectTemplate& kit, AbilityBarInfo& out)
{
	for (const std::string& component : kit.components()) {
		if (component.size() == 7 && std::equal(component.begin(), component.end(), "ability",
				[](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == b; })) {
			out.kitAbility = true;
		}
	}
	out.kitHealing = integer(kit, "ability.hasHealingAbility", 0) != 0;
	out.kitRepairing = integer(kit, "ability.hasRepairingAbility", 0) != 0;
	out.kitAmmo = integer(kit, "ability.hasAmmoAbility", 0) != 0;
}

bool GameWorld::abilityBarGadget(const world::ObjectTemplate& gun, AbilityBarInfo& out)
{
	Ability ability;
	bool whileFiring = false;
	if (!abilityOf(gun, ability, whileFiring)) {
		return false;
	}
	const auto type = gun.settings().find("ammo.replenishingType");
	out.replenishingType = type == gun.settings().end() || type->second == "RTHeal" ? 0 : type->second == "RTAmmo" ? 1 : 2;
	return true;
}

bool GameWorld::abilityBar(int id, AbilityBarInfo& out) const
{
	const Player* player = findPlayer(id);
	if (!player) {
		return false;
	}
	out = {};
	out.alive = player->alive && !player->manDown; // slots 0x74 and 0x114
	const int64_t now = static_cast<int64_t>(m_ticks);
	out.healFlag = player->gaveHeal;
	out.repairFlag = player->gaveRepair;
	out.ammoFlag = player->gaveAmmo;
	out.sinceHeal = player->gaveHealTick >= 0 ? now - player->gaveHealTick : -1;
	out.sinceAmmo = player->gaveAmmoTick >= 0 ? now - player->gaveAmmoTick : -1;
	const world::Object* worn = player->kitObject ? m_objects.find(player->kitObject) : nullptr;
	const world::ObjectTemplate* kit = worn && worn->objectTemplate() ? worn->objectTemplate()
		: player->kitTemplate.empty()                                 ? nullptr
																	   : m_templates.find(player->kitTemplate);
	if (kit) {
		abilityBarKit(*kit, out);
	}
	// The gun in hand (0x007beac0: the control object's slot 0x78(0); a
	// seat's guns carry no ReplenishingAmmoComp).
	const world::ObjectTemplate* gun = player->vehicle ? nullptr : m_templates.find(player->weaponTemplate);
	if (!gun || !abilityBarGadget(*gun, out)) {
		return true;
	}
	out.battery = std::max(0.0f, player->battery);
	const auto scan = m_abilityScans.find(id);
	if (scan == m_abilityScans.end()) {
		return true;
	}
	out.active = player->abilityActive && !scan->second.targets.empty();
	for (const uint32_t target : scan->second.targets) {
		if (out.kitAmmo) {
			const Player* soldier = soldierPlayer(target);
			if (soldier) {
				out.targets.push_back(static_cast<float>(soldierAmmoLevel(*soldier)) / 15.0f);
			} else if (const Body* body = findBody(target)) {
				out.targets.push_back(vehicleAmmoShare(*body));
			}
			continue;
		}
		// 0x007c3af0: the target's own armour (+0x48), its hit points (slot
		// 0x3c, +0x10) over maxHitPoints (slot 0x8c, template +0xc8). A Titan
		// part has its armour in the tree (a gun mended at its station): a
		// wreck's hit points are below 0, so the ring stays empty until it works.
		const Titan* titan = nullptr;
		int index = 0;
		const bool part = titanPart(target, titan, index);
		const world::ObjectTemplate* t = armourTemplate(target);
		const float left = hitPoints(target);
		const float most = t ? number(*t, "armor.maxHitPoints", 0) : 0;
		out.targets.push_back(most > 0 && (part || left >= 0) ? left / most : std::nanf(""));
	}
	return true;
}

std::vector<uint32_t> GameWorld::supplyObjects() const
{
	std::vector<uint32_t> objects;
	for (const Supply& supply : m_supplies) {
		objects.push_back(supply.object);
	}
	return objects;
}

// A ReplenishingAmmoComp's work (the object's update 0x005d8ac0): for
// each target, strength / 30 a tick (the template keeps abilityStrength x
// 0.033333, setter 0x005d7b00) times the material table's cell of the
// ability's material and the target's armour material, times the
// holder's increasedRepairAbility when above 0 (0x005d7a40: player slot
// 0x2a0 -> +0x30c, +0x48):
// - RTHeal (gameLogic slot 0x108 -> 0x004cc380 -> armour slot 0x48
//   0x00655a00): that many per cent of the target's maximum hit points,
//   for one of the team that can be repaired, alive and not full;
// - RTAmmo (slot 0x10c -> 0x004cf7b0): min(100, it) per cent of a
//   magazine for each of the target's weapons (0x005f5110: magSize x
//   per cent / 100 rounds, the fraction kept).
// Only the holder's team or team 0 (0x005d7d40). The targets come from a
// sphere of abilityRadius round the holder (0x005d8740), rescanned every
// second with none and every two seconds with some, those held treated
// in between even out of reach. In hand it runs twice a tick (the firearm's
// update 0x005c58a0: stepAbilities), so there twice as often.
// The battery: nothing is treated unless the holder's battery holds
// abilityDrain / 30 (template +0x6c, setter 0x005d7ae0; read through
// 0x005d8160 -> 0x005d7fe0 -> soldier component 0xc4d7 slot 0x90), and
// each target treated takes that much (0x005d81b0 -> slot 0x98 0x00586310,
// only when it is there). The battery is the soldier's whose player owns
// the object: a hub's owner off foot or dead has none (0).
// RTTeam (slot 0x110) is used by no ammo in the game's data: not here.
// The template test of 0x004cc380 (checkOnly: the ability's target filter
// 0x005d7d40, the seated kit's first pass 0x00599f30) and the armour's own
// gates in 0x00655a00 (every heal: tools, hubs, crates, pads): shipped,
// the Titans' cores, their doors and shield generators and the force
// fields have canBeRepaired 0; the Titans' gun bundles, the commander's
// assets and a bridge piece canBeRepairedWhenWreck 1 (their wrecks come
// back to working above 0 hit points, 0x00654120).
bool GameWorld::repairable(uint32_t object) const
{
	const world::ObjectTemplate* t = armourTemplate(object);
	if (!t || isTitan(object)) {
		return false;
	}
	if (integer(*t, "armor.canBeRepaired", 1) == 0) {
		return false;
	}
	return hitPoints(object) > 0 || integer(*t, "armor.canBeRepairedWhenWreck", 0) != 0;
}

const char* GameWorld::replenishNotice(int kind)
{
	// 0x00759bf0's case 10: its strings by the message's kind (0x0075ae91..0x0075b041).
	switch (kind) {
	case 0: return "HUD_HUD_REPLENISH_GOT_HEALING_POINT";
	case 1: return "HUD_HUD_REPLENISH_GOT_REPAIR_POINT";
	case 2: return "HUD_HUD_REPLENISH_GOT_AMMO_POINT";
	case 3: return "HUD_HUD_REPLENISH_DRIVER";
	case 4: return "HUD_HUD_REPLENISH_REVIVE_SCORE";
	default: return nullptr;
	}
}

void GameWorld::replenishPoint(Player& giver, int kind, float percent, uint32_t object)
{
	// 0x005a53d0 / 0x005a53e0 (0x005a54c0 / 0x005a54d0 for ammo): the sum grows by what
	// was given, and a point takes one limit off it (one point a call).
	float& owed = giver.replenishOwed[kind];
	owed += percent;
	if (owed < m_replenishLimits[kind]) {
		return;
	}
	owed -= m_replenishLimits[kind];
	static constexpr const char* kEvents[3] = {"PlayerHealPoint", "PlayerRepairPoint", "PlayerGiveAmmoPoint"}; // Python events 0x22, 0x21, 0x23
	raise(kEvents[kind], {ScriptValue::player(giver.id), ScriptValue::object(object)});
}

void GameWorld::applyAbility(const Ability& ability, const physics::Vec3& at, int team, float seconds, uint32_t skip,
	AbilityScan* scan, Player* holder, bool soldiersOnly, bool vehiclesOnly, Player* giver, const physics::Vec3* rayEnd,
	std::vector<uint32_t>* treated, bool checkOnly)
{
	if (!giver) {
		giver = holder;
	}
	const float drain = ability.drain * seconds;
	float noBattery = 0;
	float& battery = holder && holder->alive && !holder->vehicle && holder->battery >= 0 ? holder->battery : noBattery;
	const float modifier = holder && holder->abilityModifier > 0 ? holder->abilityModifier : 1.0f;
	const auto cellOf = [&](uint32_t object) {
		const world::ObjectTemplate* t = armourTemplate(object);
		const uint32_t material = t ? static_cast<uint32_t>(integer(*t, "armor.defaultMaterial", 0)) : 0;
		return m_materials ? m_materials->damageMod(ability.material, material) : 1.0f;
	};
	const auto amountFor = [&](uint32_t object) { return modifier * ability.strength * seconds * cellOf(object); };
	const int repairer = giver ? giver->id : -1;
	const auto heal = [&](uint32_t object, float percent) {
		if (object >= kTitanPartIds) {
			return healTitanPart(object, percent, repairer);
		}
		const world::Object* target = m_objects.find(object);
		const world::ObjectTemplate* t = target ? target->objectTemplate() : nullptr;
		const float left = hitPoints(object);
		if (!t || left < 0 || percent <= 0 || !repairable(object)) {
			return false;
		}
		const float most = number(*t, "armor.maxHitPoints", left);
		if (left >= most) {
			return false;
		}
		healHitPoints(object, left + percent * 0.01f * most, most, repairer);
		return true;
	};
	// Each target treated draws on the battery, when it holds that much.
	const auto draw = [&] {
		if (battery >= drain) {
			battery -= drain;
		}
	};
	const auto inReach = [&](const physics::Vec3& p) { return physics::lengthSquared(p - at) <= ability.radius * ability.radius; };
	// 0x004cc380 (through 0x005d7d40, checkOnly): a heal or repair target has
	// hit points below its maximum; the ammo scan takes anyone of the team.
	const auto hurt = [&](uint32_t object) {
		if (ability.ammo) {
			if (const Body* body = findBody(object)) {
				// 0x004cf853: test the root control object's ammo.
				return vehicleAmmoShare(*body) < 1;
			}
			return true;
		}
		Titan* titan = nullptr;
		int index = 0;
		if (titanPart(object, titan, index)) {
			const TitanPart& part = titan->parts[static_cast<size_t>(index)];
			return part.hitPoints < part.maxHitPoints;
		}
		const world::Object* o = m_objects.find(object);
		const world::ObjectTemplate* t = o ? o->objectTemplate() : nullptr;
		const float left = hitPoints(object);
		return t && left >= 0 && left < number(*t, "armor.maxHitPoints", left);
	};
	// The targets: held ones between rescans.
	std::vector<uint32_t> found;
	const bool rescan = !scan || scan->timer >= (scan->targets.empty() ? 1.0f : 2.0f);
	// With onlyActiveWhileFiring (the repair tool, 0x005d84a0): the first
	// thing the ray along the holder's look meets within abilityRadius
	// (the object manager's ray, DAT_00a85220 slot 0x68, the holder left
	// out), when it passes the filter (0x005d7d40). A bot whose ray meets
	// nothing takes its AI's target instead (the AI interface's slot 8:
	// setAiAbilityTarget); one without takes the sphere's, as before.
	bool sphere = rescan;
	// An armoured round first along the ray (C4, mines: GenericProjectile,
	// interface 0x94c1). The filter (0x005d7880) passes a round of either
	// team for RTHeal and the heal's test (0x004cc380) asks the cell of the
	// ability's material against its armour above 0 (Engineer_Defuse 132
	// against 90: 20) and its hit points under the maximum (1000 of 10000);
	// the treatment (0x005d8ac0) then deletes a round whose armour isn't
	// destroyed (+0x16) whatever the heal did.
	if (rescan && rayEnd && holder && !ability.ammo && !soldiersOnly && battery >= drain) {
		Projectile* nearest = nullptr;
		float best = 2;
		for (Projectile& round : m_projectiles) {
			float t = 0;
			if (round.visual || !roundOnSegment(round, at, *rayEnd, t) || t >= best
				|| round.damageTaken >= round.settings->hitPoints
				|| round.settings->hitPoints - round.damageTaken >= round.settings->maxHitPoints
				|| !m_materials
				|| m_materials->damageMod(ability.material, static_cast<uint32_t>(round.settings->armourMaterial)) <= 0) {
				continue;
			}
			best = t;
			nearest = &round;
		}
		uint32_t blocking = 0;
		if (nearest && !firstHit(at, at + (*rayEnd - at) * best, blocking, holder->object)) {
			defuseRound(*nearest, *holder);
			draw();
			if (scan) {
				scan->targets.clear();
				scan->timer = 1; // 0x005d8e13: looked at again soon
			}
			return;
		}
	}
	if (rescan && rayEnd) {
		uint32_t hitObject = 0;
		const bool met = firstHit(at, *rayEnd, hitObject, holder ? holder->object : 0) && hitObject;
		// The ray's hit walks up its tree (0x005d84a0: node = node+0x34 until
		// one with armour, +0x48, whose owner the filter takes): on a Titan
		// the part owning the face it met (a gun's control station inside the
		// hull is its gun's), not the root, which is never repaired (0x00561d90).
		const Titan* titan = nullptr;
		if (const Body* body = met && isTitan(hitObject) ? findBody(hitObject) : nullptr) {
			physics::CollisionWorld::Hit hit {};
			if (raycastBody(*body, body->body.rotation.untransform(at - body->body.position),
					body->body.rotation.untransform(*rayEnd - body->body.position), hit) && hit.owner) {
				hitObject = hit.owner;
			}
		}
		int index = 0;
		const bool part = met && titanPart(hitObject, titan, index) && index > 0 && titan->team == team;
		const world::Object* object = met && !part ? m_objects.find(hitObject) : nullptr;
		if ((part || (object && (object->team() == team || object->team() == 0))) && !ability.ammo && !soldiersOnly
			&& repairable(hitObject) && hurt(hitObject)) {
			found.push_back(hitObject);
		}
		// A bot whose ray meets nothing to treat takes its AI's target, through the same filter.
		if (const uint32_t target = found.empty() && holder && holder->ai ? holder->aiAbilityTarget : 0; target && !ability.ammo && !soldiersOnly) {
			const world::Object* o = m_objects.find(target);
			const bool own = titanPart(target, titan, index) ? index > 0 && titan->team == team : o && (o->team() == team || o->team() == 0);
			// Within the ability's reach of the eyes (a part's: of one of its meshes), 3 m over for where the
			// bot's walk stops (titanRepair: within reach + 1.5 m of a mesh, its eyes a metre over the cell).
			// 0x005d84a0 asks no distance, its AI naming the target only there; the port's guard, for a
			// target a stale claim kept.
			const float slackReach = ability.radius + 3;
			const auto within = [&](const physics::Vec3& p, float extra) {
				return physics::lengthSquared(p - at) <= (slackReach + extra) * (slackReach + extra);
			};
			bool close = false;
			if (target >= kTitanPartIds) {
				for (const physics::Vec3& mesh : titanPartMeshes(target)) {
					close = close || within(mesh, 0);
				}
			} else if (o) {
				const Body* body = findBody(target);
				close = within({o->position().x, o->position().y, o->position().z}, body ? body->objectRadius : 0);
			}
			if (own && close && repairable(target) && hurt(target)) {
				found.push_back(target);
			}
		}
		sphere = found.empty() && holder && holder->ai;
		if (!sphere && scan) {
			scan->targets = found;
			scan->timer = 0;
		}
	}
	if (sphere) {
		for (const auto& owned : m_players) {
			const Player& target = *owned;
			if (!vehiclesOnly && target.alive && (!target.vehicle || soldiersOnly) && target.team == team && target.object != skip
				&& hurt(target.object) && inReach(target.body.position - physics::Vec3 {0, 1.0f, 0})) {
				found.push_back(target.object);
			}
		}
		// The ammo tool in hand: its sphere (0x005d8740, the object manager's
		// query slot 0x44 with mask 0x1000400, bounds touching it as in
		// 0x00599f30) meets vehicles too. The filter (0x005d7d40) passes an
		// RTAmmo target of any team (0x005d7880, 0x005d7951..0x005d797d) whose
		// control object is short of ammo (slot 0x110, 0x004bd5f0 checking:
		// 0x004cf853) and whose cell gives some (0x004cf803). In hand only:
		// a thrown hub is a SupplyObject (stepCrates).
		if (ability.ammo && scan && !soldiersOnly) {
			for (const Body& body : m_bodies) {
				const float reach = ability.radius + body.objectRadius;
				if (physics::lengthSquared(body.body.position - at) <= reach * reach && hurt(body.object) && amountFor(body.object) > 0) {
					found.push_back(body.object);
				}
			}
		}
		if (!ability.ammo && !soldiersOnly) {
			for (const Body& body : m_bodies) {
				const world::Object* object = m_objects.find(body.object);
				// 0x005d7d40 asks 0x004cc380's test: one that can't be
				// repaired is never picked (nor held).
				if (object && (object->team() == team || object->team() == 0) && inReach(body.body.position)
					&& repairable(body.object) && hurt(body.object)) {
					found.push_back(body.object);
				}
			}
			// A Titan's parts are objects of its tree to the sphere (each
			// node one): those of the team, repairable (the gun hubs'
			// wrecks too: canBeRepairedWhenWreck 1).
			for (const TitanPartInfo& part : titanParts(team)) {
				if (part.id >= kTitanPartIds && inReach(part.position) && repairable(part.id) && hurt(part.id)) {
					found.push_back(part.id);
				}
			}
			// The commander's assets are mended as well (wrecks too: their
			// armor.canBeRepairedWhenWreck 1).
			for (const CommanderAsset& asset : m_assets) {
				const world::Object* object = m_objects.find(asset.object);
				if (object && !findBody(asset.object) && (object->team() == team || object->team() == 0) && hurt(asset.object)
					&& inReach({object->position().x, object->position().y, object->position().z})) {
					found.push_back(asset.object);
				}
			}
		}
		if (scan) {
			scan->targets = found;
			scan->timer = 0;
		}
	} else if (!rescan) {
		found = scan->targets;
	}
	if (scan) {
		scan->timer += seconds;
	}
	if (drain > battery) {
		return; // flat: nothing treated
	}
	// The giver's stamps for the ability bar (0x004bc410 after a heal
	// that moved the hit points: a soldier of his team, or a vehicle of
	// his team whose control object has a player; 0x004bd5f0 after each
	// refill: the giver, and the soldier rearmed).
	const auto stampHeal = [&](uint32_t object) {
		bool repaired = false;
		if (const Player* receiver = soldierPlayer(object)) {
			if (receiver->team != giver->team) {
				return;
			}
		} else {
			const world::Object* o = m_objects.find(object);
			const std::vector<int> crew = vehicleOccupants(object);
			if (!o || crew.empty() || crew.front() < 0 || o->team() != giver->team) {
				return;
			}
			repaired = true;
		}
		giver->gaveHeal = true;
		giver->gaveRepair = repaired;
		giver->gaveHealTick = static_cast<int64_t>(m_ticks);
	};
	// 0x004bc410 after the stamp: a soldier of the giver's team other than himself, or a
	// vehicle of his team whose first occupant is another, gives a point for each
	// limit's worth of the target's maximum hit points healed (the change x 100 /
	// the maximum, 0x004bc4e8..0x004bc505).
	const auto healPoint = [&](uint32_t object, float before) {
		const world::Object* o = m_objects.find(object);
		const world::ObjectTemplate* t = o ? o->objectTemplate() : nullptr;
		const float most = t ? number(*t, "armor.maxHitPoints", 0) : 0;
		const float after = hitPoints(object);
		if (most <= 0 || before < 0 || after <= before) {
			return;
		}
		int kind = 0;
		if (const Player* receiver = soldierPlayer(object)) {
			if (receiver->team != giver->team || receiver->id == giver->id) {
				return;
			}
		} else {
			const std::vector<int> crew = vehicleOccupants(object);
			if (crew.empty() || crew.front() < 0 || crew.front() == giver->id || o->team() != giver->team) {
				return;
			}
			kind = 1;
		}
		replenishPoint(*giver, kind, (after - before) * 100.0f / most, object);
	};
	for (const uint32_t object : found) {
		if (checkOnly) {
			if (amountFor(object) > 0 && hurt(object) && treated) {
				treated->push_back(object);
			}
			continue;
		}
		if (!ability.ammo) {
			const float before = hitPoints(object);
			if (heal(object, amountFor(object))) {
				draw();
				if (giver) {
					stampHeal(object);
					healPoint(object, before);
				}
				if (treated) {
					treated->push_back(object);
				}
			}
			continue;
		}
		if (Body* vehicle = findBody(object)) {
			// Chosen by its ammo level (hurt); the dose doesn't ask it again
			// but goes to every gun with room (0x004cf871).
			const float percent = std::min(100.0f, amountFor(object));
			bool refilled = false;
			for (size_t seat = 0; seat < vehicle->guns.size(); ++seat) {
				Player* user = seat < vehicle->occupants.size() ? findPlayer(vehicle->occupants[seat]) : nullptr;
				const auto refill = [&](FireArm* weapon) {
					if (!weapon || percent <= 0 || !weapon->resupply(percent, m_ticks)) {
						return;
					}
					refilled = true;
					if (user) {
						user->gaveAmmo = false;
						user->gaveAmmoTick = static_cast<int64_t>(m_ticks);
					}
				};
				Body::Gun& gun = vehicle->guns[seat];
				refill(gun.weapon.get());
				for (Body::Arm& arm : gun.arms) {
					refill(arm.weapon.get());
				}
			}
			// The creation-time PCO list includes empty seats, but not the
			// soldiers attached on boarding. Their kits are separate targets.
			if (refilled) {
				draw();
				if (treated) {
					treated->push_back(object);
				}
			}
			const Player* driver = vehicle->occupants.empty() ? nullptr : findPlayer(vehicle->occupants.front());
			if (giver) {
				// 0x004bd5f0: nothing refilled stamps the giver (0, 1); a refill
				// (now, 1) only with a driver of his team (0x004bd66b..0x004bd691).
				if (!refilled) {
					giver->gaveAmmo = true;
					giver->gaveAmmoTick = -1;
				} else if (driver && driver->team == giver->team) {
					giver->gaveAmmo = true;
					giver->gaveAmmoTick = static_cast<int64_t>(m_ticks);
				}
				const world::Object* target = m_objects.find(object);
				if (refilled && driver && driver->id != giver->id && driver->team == giver->team
					&& target && target->team() == giver->team) {
					replenishPoint(*giver, 2, percent, object);
				}
			}
			// 0x004bd735: then every occupant is stamped as receiving (slot
			// 0x260(now, 0)) but those whose seat's VehicleHud has useChildHud
			// (seat +0x64 slot 0x78, the template's block +0xb9): they fight
			// with their own kit, not the vehicle's guns.
			if (refilled) {
				const world::Object* vehicleObject = m_objects.find(object);
				const VehicleLayout* layout =
					vehicleObject && vehicleObject->objectTemplate() ? &vehicleLayout(*vehicleObject->objectTemplate()) : nullptr;
				for (size_t seat = 0; seat < vehicle->occupants.size(); ++seat) {
					Player* occupant = findPlayer(vehicle->occupants[seat]);
					const world::ObjectTemplate* seatTemplate =
						layout && seat < layout->seats.size() ? m_templates.find(layout->seats[seat].name) : nullptr;
					if (occupant && !(seatTemplate && integer(*seatTemplate, "vehicleHud.useChildHud", 0) != 0)) {
						occupant->gaveAmmo = false;
						occupant->gaveAmmoTick = static_cast<int64_t>(m_ticks);
					}
				}
			}
			continue;
		}
		Player* target = soldierPlayer(object);
		if (!target || !target->alive) {
			continue;
		}
		const float percent = std::min(100.0f, amountFor(object));
		const auto refill = [&](FireArm* weapon) {
			return weapon && percent > 0 && weapon->resupply(percent, m_ticks);
		};
		// Every firearm of the soldier's kit (0x004cf7b0: the player's
		// item containers, slot 0x64, each one's items, slot 0x74, through
		// interface 0x94c0 slot 0x88, 0x005f5110), the one in hand and
		// those put away (a kit item never drawn is full).
		bool refilled = false;
		for (size_t i = 0; i < target->carried.size(); ++i) {
			FireArm* weapon = static_cast<int>(i) == target->inHand ? target->weapon.get() : target->carried[i].weapon.get();
			refilled = refill(weapon) || refilled;
		}
		if (target->inHand < 0 || static_cast<size_t>(target->inHand) >= target->carried.size()) {
			refilled = refill(target->weapon.get()) || refilled;
		}
		if (refilled) {
			draw();
			if (treated) {
				treated->push_back(object);
			}
		}
		if (giver) {
			giver->gaveAmmo = true;
			giver->gaveAmmoTick = refilled && giver->team == target->team ? static_cast<int64_t>(m_ticks) : refilled ? giver->gaveAmmoTick : -1;
			if (refilled) {
				// 0x004bd700: the rearmed soldier's player is stamped as
				// receiving (slot 0x260(now, 0)), the giver too when he is the
				// target: 0x007a1c30 plays his kit's ammoSound by it.
				target->gaveAmmo = false;
				target->gaveAmmoTick = static_cast<int64_t>(m_ticks);
				// 0x004bd5f0 (0x004bd681..0x004bd6d6): a player of the giver's team
				// other than himself gives a point for each limit of what was given.
				if (giver->team == target->team && target->id != giver->id) {
					replenishPoint(*giver, 2, percent, object);
				}
			}
		}
	}
}

void GameWorld::stepAbilities(float seconds)
{
	stepKeptObjects();
	m_supplies.erase(std::remove_if(m_supplies.begin(), m_supplies.end(),
						 [this](const Supply& supply) {
							 const world::Object* object = m_objects.find(supply.object);
							 return !object || object->destroyed();
						 }),
		m_supplies.end());
	for (const Supply& supply : m_supplies) {
		if (supply.crate) {
			continue; // a SupplyObject: stepCrates
		}
		const world::Vec3& p = m_objects.find(supply.object)->position();
		applyAbility(supply.ability, {p.x, p.y, p.z}, supply.team, seconds, 0, nullptr, findPlayer(supply.owner));
	}
	for (const auto& owned : m_players) {
		Player& player = *owned;
		// The hit indicator fades, 3 a second (the player's update,
		// 0x005912c0), to 0 under 0.0001.
		player.hitIndicator -= seconds * 3;
		if (player.hitIndicator < 0.0001f) {
			player.hitIndicator = 0;
		}
		// The battery fills by the kit's abilityRestoreRate / 30 a tick
		// (kit +0x31c, setter 0x0056cd90) up to 1, in the soldier's
		// update (0x0058d350).
		if (player.alive && player.battery >= 0) {
			const world::Object* worn = player.kitObject ? m_objects.find(player.kitObject) : nullptr;
			const world::ObjectTemplate* kit = worn && worn->objectTemplate() ? worn->objectTemplate()
				: m_templates.find(player.kitTemplate.empty() ? (player.team == 1 ? "Pac_Assault" : "EU_Assault")
																: player.kitTemplate);
			const float rate = kit ? number(*kit, "abilityRestoreRate", 0) : 0;
			player.battery = std::min(1.0f, player.battery + rate * seconds);
		}
		if (player.alive && player.vehicle) {
			stepVehicleAbility(player, seconds);
		}
		if (!player.alive || !player.abilityActive) {
			m_abilityScans.erase(player.id);
			continue;
		}
		Ability ability;
		bool whileFiring = false;
		if (const world::ObjectTemplate* t = m_templates.find(player.weaponTemplate); t && abilityOf(*t, ability, whileFiring)) {
			// Round the point a metre ahead of the soldier's hands; with
			// onlyActiveWhileFiring along the look from the eyes, as far as
			// abilityRadius (0x005d84a0: the camera's position and forward).
			const float yaw = lookYaw(player) * 3.14159265f / 180.0f;
			auto scan = m_abilityScans.try_emplace(player.id).first;
			if (scan->second.targets.empty() && scan->second.timer == 0) {
				scan->second.timer = 1; // the first scan at once
			}
			// The selected firearm's update (0x005c58a0) runs its ammo
			// component's update (+0x1c4 slot 0x18, 0x005d8ac0) twice a tick,
			// at 0x005c5d87 and again at 0x005c6018: a tool in hand treats,
			// draws on the battery and counts its rescan time twice against
			// the soldier's one fill (0x0058d943), so a held repair drains.
			for (int pass = 0; pass < 2; ++pass) {
				if (whileFiring) {
					const float pitch = std::clamp(player.input.aimPitch + player.aimKickPitch, -89.0f, 89.0f) * 3.14159265f / 180.0f;
					const physics::Vec3 eye = player.body.position + physics::Vec3 {0, player.eyeAboveBody, 0};
					const physics::Vec3 look {std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
					const physics::Vec3 end = eye + look * ability.radius;
					applyAbility(ability, eye, player.team, seconds, 0, &scan->second, &player, false, false, nullptr, &end);
					continue;
				}
				const physics::Vec3 at = player.body.position + physics::Vec3 {std::sin(yaw), -0.5f, std::cos(yaw)} * 1.0f;
				applyAbility(ability, at, player.team, seconds, 0, &scan->second, &player);
			}
		}
	}
}

// 0x00599f30 (on the server, while the player's control object is a
// vehicle's, class 0xc4c2, and his soldier has a kit with one of the
// three abilities): the targets, then per tick (30 a second) the strength
// in per cent times the material table's cell of the kit's material and
// the target's armour material, as the in-hand abilities' (applyAbility,
// without the battery):
// - The object manager's sphere (DAT_00a85220 slot 0x44 with the query
//   slot 0x60 of the vehicle: abilityInVehicleRadius, Kit +0x328) takes
//   the control objects (class 0xc4c2: the vehicles and their seats);
//   each one's player (interface 0xc4c5 slot 0x10) other than ours gives
//   his soldier (player slot 0xb4), but with the player's
//   increasedRepairAbility (slot 0x2a0's +0x48) at 0 only one in our own
//   vehicle (the same root, 0x006f1d70): the passengers.
// - With it above 0, the sphere again (0x005910c0: message 0x400 with the
//   kit's material) takes everything in it as well: the soldiers on foot,
//   the vehicles (the rewrite's: those of the bodies, the soldiers on
//   foot as applyAbility's sphere has them).
// - Each target: repairing alone (neither of the others) takes a root
//   (the object's +0x17 bit 0, which 0x006f1d70 answers with the object
//   itself) of the team or of none; healing or ammo treats a soldier
//   (0x9493) of the team (0x108 heal, 0x10c ammo). With ammo a vehicle not
//   ours of the team or of none takes slot 0x10c too, rearming its seat
//   weapons.
// - Never the engineer's own vehicle: slot 0x108 is the server logic's
//   (vtable 0x009294e8 slot 66) 0x004bc410, whose eighth argument is
//   0x004cc380's param_9; both passes push it 0 (0x0059a45c, 0x0059a571),
//   and with it 0 0x004cc380 refuses a target that is the root
//   (0x006f1d70) of the giver's control object (player slot 0x4c) and not
//   a soldier. So the vehicle he sits in fails the first pass's check and
//   is never treated (the second sphere still finds it).
// So an engineer's repair in a vehicle needs the unlock, a medic heals
// and a supporter rearms only their own passengers without it.
// - All of it only from a seat with autoUseAbility: the control object's
//   0xc4c5 interface (0x0042b2f0, the seat's own PlayerControlObject)
//   slot 0x13c (0x005c6bd0: its template's +0x46a, 0 from the template's
//   constructor 0x005cd9e0). The shipped ground vehicles and gunships set
//   it on their seats (as_at on 5 of 7), the Titans' and stationary guns
//   don't.
// - One dose a tick, as an ability in hand gives. The first pass only
//   checks: 0x108 gets (target, strength, giver, material, armour, 0,
//   1, 0) (0x0059a45c..0x0059a481) and 0x004bc410 hands its seventh to
//   0x004cc380 as param_8 (which then also wants the armour's
//   canBeRepaired and hit points under the most) and returns right after
//   it when set (0x004bc43b); 0x10c (0x004bd5f0) gets (..., 0, 1)
//   (0x0059a41e) and returns after 0x004cf7b0 when its seventh is set
//   (0x004bd638). Each target that passes (the set 0x0056e4d0) is treated
//   in the next pass, both flags 0 (0x0059a538, 0x0059a571): the strength
//   times the seat's slot 0x17c (0x005c6d60 -> the template's interface
//   +0x298 slot 0x168, 0x0059dbd0: abilityInVehicleStrengthModifier,
//   template +0x4b0, 1 by default and in every shipped vehicle), for
//   healing and repair shared by the count of those targets, for ammo
//   whole.
void GameWorld::stepVehicleAbility(Player& player, float seconds)
{
	const world::Object* worn = player.kitObject ? m_objects.find(player.kitObject) : nullptr;
	const world::ObjectTemplate* kit = worn && worn->objectTemplate() ? worn->objectTemplate()
		: player.kitTemplate.empty()                                   ? nullptr
																		: m_templates.find(player.kitTemplate);
	const Body* vehicle = findBody(player.vehicle);
	if (!kit || !vehicle) {
		return;
	}
	const world::Object* vehicleObject = m_objects.find(vehicle->object);
	const VehicleLayout* layout = vehicleObject && vehicleObject->objectTemplate() ? &vehicleLayout(*vehicleObject->objectTemplate()) : nullptr;
	const world::ObjectTemplate* seat = layout && player.seat >= 0 && static_cast<size_t>(player.seat) < layout->seats.size()
		? m_templates.find(layout->seats[static_cast<size_t>(player.seat)].name)
		: nullptr;
	if (!seat || integer(*seat, "autoUseAbility", 0) == 0) {
		return;
	}
	const float radius = number(*kit, "abilityInVehicleRadius", 0);
	const float strength = number(*kit, "abilityInVehicleStrength", 0);
	const bool healing = integer(*kit, "ability.hasHealingAbility", 0) != 0;
	const bool repairing = integer(*kit, "ability.hasRepairingAbility", 0) != 0;
	const bool ammo = integer(*kit, "ability.hasAmmoAbility", 0) != 0;
	if (radius <= 0 || strength <= 0 || (!healing && !repairing && !ammo)) {
		return;
	}
	Ability ability;
	ability.ammo = ammo && !healing && !repairing;
	ability.radius = radius;
	ability.strength = strength * 30; // per tick
	ability.material = static_cast<uint32_t>(integer(*kit, "abilityInVehicleMaterial", 0));
	const physics::Vec3 at = vehicle->body.position;
	const bool increased = player.abilityModifier > 0;
	const auto inSphere = [&](const physics::Vec3& p, float bound) {
		return physics::lengthSquared(p - at) <= (radius + bound) * (radius + bound);
	};
	std::vector<uint32_t> found;
	const auto take = [&found](uint32_t object) {
		if (object && std::find(found.begin(), found.end(), object) == found.end()) {
			found.push_back(object);
		}
	};
	const bool repairOnly = repairing && !healing && !ammo;
	// The first sphere: the seats' players, ours left out.
	for (const Body& body : m_bodies) {
		const bool own = body.object == vehicle->object;
		if (!own && (!increased || !inSphere(body.body.position, body.objectRadius))) {
			continue;
		}
		for (const int occupant : body.occupants) {
			const Player* rider = occupant >= 0 && occupant != player.id ? findPlayer(occupant) : nullptr;
			if (rider && rider->alive) {
				take(rider->object);
			}
		}
	}
	// The second, with the unlock: what else is in it.
	if (increased) {
		for (const auto& owned : m_players) {
			const Player& p = *owned;
			if (p.alive && !p.vehicle && inSphere(p.body.position - physics::Vec3 {0, 1.0f, 0}, 0)) {
				take(p.object);
			}
		}
		for (const Body& body : m_bodies) {
			// 0x004cc380 with param_9 0 refuses the giver's own root to a
			// repair (see above): it is never a repair-only target.
			if ((!repairOnly || body.object != vehicle->object) && inSphere(body.body.position, body.objectRadius)) {
				take(body.object);
			}
		}
	}
	// Each target by the kit's abilities.
	std::vector<uint32_t> targets;
	for (const uint32_t object : found) {
		const Player* soldier = soldierPlayer(object);
		if (repairOnly) {
			const world::Object* o = m_objects.find(object);
			if (!soldier && findBody(object) && o && (o->team() == player.team || o->team() == 0) && repairable(object)) {
				targets.push_back(object);
			}
		} else if (soldier && soldier->team == player.team) {
			targets.push_back(object);
		} else if (ability.ammo && object != vehicle->object) {
			const world::Object* o = m_objects.find(object);
			const Body* body = findBody(object);
			if (body && body->vehicle && body->wreckTime < 0 && o && (o->team() == player.team || o->team() == 0)) {
				targets.push_back(object);
			}
		}
	}
	// Those targets exactly (a scan held, not run again), checked only.
	AbilityScan fixed;
	fixed.targets = std::move(targets);
	std::vector<uint32_t> treated;
	applyAbility(ability, at, player.team, seconds, 0, &fixed, nullptr, false, false, &player, nullptr, &treated, true);
	if (treated.empty()) {
		return;
	}
	// The one dose, to those that passed.
	Ability second = ability;
	second.strength *= number(*seat, "abilityInVehicleStrengthModifier", 1);
	if (!ability.ammo) {
		second.strength /= static_cast<float>(treated.size());
	}
	AbilityScan again;
	again.targets = std::move(treated);
	applyAbility(second, at, player.team, seconds, 0, &again, nullptr, false, false, &player);
}

const FireArm* GameWorld::gun(uint32_t vehicle, int seat) const
{
	for (const Body& body : m_bodies) {
		if (body.object == vehicle && seat >= 0 && static_cast<size_t>(seat) < body.guns.size()) {
			return body.guns[static_cast<size_t>(seat)].weapon.get();
		}
	}
	return nullptr;
}

// Takes a seat (or leaves the current one for it): the seat's gun is made
// on first use from its GenericFireArm.
GameWorld::SeatKey GameWorld::seatKey(const SeatKeyInput& in)
{
	if (!in.currentToggles) {
		return SeatKey::Ignored; // 0x004be24a
	}
	if (in.wanted == in.current || in.firing) {
		return SeatKey::Refused; // 0x004be29a / 0x004be2a4
	}
	if (in.wanted < 0 || static_cast<size_t>(in.wanted) >= in.seats) {
		return SeatKey::Ignored; // 0x004be302
	}
	if (in.occupant < 0 && in.wantedToggles) {
		return SeatKey::Move; // 0x004be353
	}
	if (in.requesterAi) {
		return SeatKey::Ignored; // 0x004be3a6
	}
	return in.occupant >= 0 && in.occupantAi ? SeatKey::Swap : SeatKey::Refused;
}

void GameWorld::seatPlayer(Player& player, Body& body, int seat)
{
	const world::Object* object = m_objects.find(body.object);
	const VehicleLayout& layout = vehicleLayout(*object->objectTemplate());
	body.occupants.resize(layout.seats.size(), -1);
	body.guns.resize(layout.seats.size());
	body.looks.resize(layout.seats.size());
	body.looks[static_cast<size_t>(seat)] = {}; // restoreRotationOnExit: a new sitter looks ahead
	player.seatBodyYaw = player.seatTwist = 0;
	// The head's twist is one field (+0x278), on foot and seated: the seat
	// starts it at 0, so a twist kept on foot doesn't turn a passenger's aim.
	player.control.reset();
	player.lastLookPitch = player.input.aimPitch;
	if (player.vehicle == body.object && player.seat >= 0 && static_cast<size_t>(player.seat) < body.occupants.size()) {
		body.occupants[static_cast<size_t>(player.seat)] = -1;
	}
	if (player.vehicle == 0) {
		player.kitGeometry = -1; // out of any seat since (the exit's reset)
	}
	player.vehicle = body.object;
	player.seat = seat;
	player.seatedAt = m_time;
	body.occupants[static_cast<size_t>(seat)] = player.id;
	const SeatLayout& place = layout.seats[static_cast<size_t>(seat)];
	// crewKitIndex (the enter 0x005cdd60: the seat's +0x47c when not -1,
	// through the soldier's kit, 0x0056cf50).
	if (const world::ObjectTemplate* seatTemplate = m_templates.find(place.name)) {
		const int crewKit = integer(*seatTemplate, "crewKitIndex", -1);
		if (crewKit != -1) {
			player.kitGeometry = crewKit;
		}
	}
	enterSeatWeapons(body, seat, place);
}

void GameWorld::enterSeatWeapons(Body& body, int seat, const SeatLayout& place)
{
	Body::Gun& gun = body.guns[static_cast<size_t>(seat)];
	if (gun.arms.empty() && !place.weapons.empty()) {
		// Each of the seat's firearms, and each group's first as its active
		// one (the add-weapon order, 0x005cc5e0).
		gun.arms.resize(place.weapons.size());
		for (size_t i = 0; i < place.weapons.size(); ++i) {
			const SeatWeapon& w = place.weapons[i];
			if (const world::ObjectTemplate* t = m_templates.find(w.weapon)) {
				const FireArmSettings settings = FireArmSettings::fromTemplate(*t);
				gun.arms[i].projectile = projectileFor(settings.projectileTemplate);
				gun.arms[i].weapon = std::make_unique<FireArm>(settings);
				gun.arms[i].deviation = w.deviation;
			}
			if (w.group >= 0 && gun.active[w.group] < 0) {
				gun.active[w.group] = static_cast<int>(i);
			}
		}
		if (gun.active[0] >= 0) {
			static_cast<Body::Arm&>(gun) = std::move(gun.arms[static_cast<size_t>(gun.active[0])]);
		}
	}
	// Each entry starts every group at its first weapon again (the enter
	// methods, interface 0xc4c5 slots 7 and 8, 0x005cdd60 / 0x005ce600:
	// for each of the three lists at +0x7c the first one added through
	// slot 0x7c, 0x005c9840, which changes nothing for the one already
	// active): a gunner who left on the TV missile comes back to the gun.
	for (int group = 0; group < 3; ++group) {
		for (size_t i = 0; i < place.weapons.size(); ++i) {
			if (place.weapons[i].group == group) {
				activateSeatWeapon(body, seat, place, static_cast<int>(i));
				break;
			}
		}
	}
}

void GameWorld::activateSeatWeapon(Body& body, int seat, const SeatLayout& layout, int index)
{
	if (seat < 0 || static_cast<size_t>(seat) >= body.guns.size() || index < 0
		|| static_cast<size_t>(index) >= layout.weapons.size()) {
		return;
	}
	Body::Gun& gun = body.guns[static_cast<size_t>(seat)];
	const int group = layout.weapons[static_cast<size_t>(index)].group;
	if (group < 0 || gun.active[group] == index || gun.arms.size() != layout.weapons.size()) {
		return;
	}
	if (group == 0) {
		// The Arm part is the active one's: back to its entry, the new one's in.
		if (gun.active[0] >= 0) {
			gun.arms[static_cast<size_t>(gun.active[0])] = std::move(static_cast<Body::Arm&>(gun));
		}
		static_cast<Body::Arm&>(gun) = std::move(gun.arms[static_cast<size_t>(index)]);
	}
	gun.active[group] = index;
	// The new weapon's enable (slot 0x1a4, 0x005c47d0): its delayToUse,
	// instantReloadOnEnable.
	FireArm* taken = group == 0 ? gun.weapon.get() : gun.arms[static_cast<size_t>(index)].weapon.get();
	if (taken) {
		taken->enable(false);
	}
}

int GameWorld::kitGeometry(uint32_t kitObject) const
{
	for (const auto& player : m_players) {
		if (player && kitObject != 0 && player->kitObject == kitObject) {
			return player->vehicle != 0 ? player->kitGeometry : -1; // every exit resets it
		}
	}
	return -1;
}

bool GameWorld::mayEnter(const Body& body, int team) const
{
	const world::Object* object = m_objects.find(body.object);
	const world::ObjectTemplate* t = object ? object->objectTemplate() : nullptr;
	if (!t || object->team() == team || object->team() == 0 || !sameName(t->typeName(), "PlayerControlObject")) {
		return true;
	}
	const bool manned = isTitan(body.object)
		|| std::any_of(body.occupants.begin(), body.occupants.end(), [](int p) { return p >= 0; });
	return !manned && !flag(*t, "lockToTeam", false);
}

// Entering: inside an EntryPoint's radius (entryRadius, 3 m) of a vehicle
// with a free seat (and of a team that lets him in, mayEnter); the soldier takes the first free one (the driver's
// first). A bot whose get-in plan names a seat (setAiEntryTarget) takes that
// one or none, through the nearest EntryPoint within 15 m whatever its
// entryRadius (0x005a9909..0x005a9932, 0x005a9cc7..0x005a9cee). Leaving: to the seat's setSoldierExitLocation, else the
// vehicle's altSoldierExitPosition, else 2.5 m to the left.
void GameWorld::enterOrLeaveVehicle(Player& player, world::Object& soldier)
{
	if (std::any_of(m_pods.begin(), m_pods.end(), [&](const Pod& pod) { return pod.player == player.id; })
		|| ridingParachute(player.id)) {
		return; // a drop pod's or a parachute's rider stays in until it lands (dontAllowExit)
	}
	if (player.vehicle) {
		Body* body = findBody(player.vehicle);
		const int seat = player.seat;
		// hasRestrictedExit (0x005c7840): only where a soldier fits; with no
		// such place the soldier stays in.
		const world::Object* from = body ? m_objects.find(body->object) : nullptr;
		const VehicleLayout* fromLayout = from && from->objectTemplate() ? &vehicleLayout(*from->objectTemplate()) : nullptr;
		const SeatLayout* leaving = fromLayout && seat >= 0 && static_cast<size_t>(seat) < fromLayout->seats.size()
			? &fromLayout->seats[static_cast<size_t>(seat)]
			: nullptr;
		// exitThroughPodLauncher (template +0x490; the AT walkers' seats, the
		// pod arrays): the exit key (0x004bda00, mask 0x400) fires the
		// seat's pod launcher when the room over the seat is clear (a ray up
		// 3 m and four more at the (+-1, +-1) corners, DAT_00a85220 slot
		// 0x68), else the soldier leaves as usual (0x004bb570). (The
		// exe's second since entering, FUN_0083cf10() + 0xf8, isn't kept.)
		if (body && leaving) {
			const world::ObjectTemplate* seatTemplate = m_templates.find(leaving->name);
			// 0x004bda00: only more than a second after entering (0x90dd98).
			if (seatTemplate && number(*seatTemplate, "exitThroughPodLauncher", 0) != 0 && podExitReady(player.id)) {
				// The room in front of the launcher (3 m along its firing
				// direction, the middle ray and four at +-1) is checked in launchPod.
				if (launchPod(player.id, true, true)) {
					return;
				}
			}
		}
		physics::Vec3 restrictedAt;
		const bool restricted = leaving && leaving->restrictedExit;
		if (restricted && !restrictedExit(*body, *fromLayout, seat, restrictedAt)) {
			return;
		}
		// maintainCameraOnExit (0x005cea00, PlayerControlObject +0x480): the
		// soldier leaves facing where the seat's camera looked (its matrix's
		// yaw, 0x006ad2a0), not the vehicle's way.
		float exitYaw = body ? body->body.rotation.yawPitchRoll().x : 0.0f;
		if (body && leaving && leaving->maintainCameraOnExit) {
			float gunYaw = 0, gunPitch = 0;
			if (gunAim(body->object, seat, gunYaw, gunPitch)) {
				exitYaw += gunYaw;
			} else if (static_cast<size_t>(seat) < body->looks.size()) {
				exitYaw += body->looks[static_cast<size_t>(seat)].yaw;
			}
		}
		// The soldier keeps the vehicle's velocity times the seat's
		// exitSpeedMod (0x004bb570: PlayerControlObject +0x40c, 1).
		const physics::Vec3 exitVelocity = body && leaving ? body->body.velocity * leaving->exitSpeedMod : physics::Vec3 {};
		player.vehicle = 0;
		player.seat = -1;
		player.kitGeometry = -1; // the soldier's exit (0x00587540 -> 0x0056cf50 with -1)
		soldier.setHidden(false);
		player.seatAnimation.reset();
		player.seatAnimationPath.clear();
		if (player.skeleton) {
			player.pose = anim::setupPose(*player.skeleton);
		}
		if (!body) {
			return;
		}
		if (seat >= 0 && static_cast<size_t>(seat) < body->occupants.size()) {
			body->occupants[static_cast<size_t>(seat)] = -1;
		}
		body->dontClearTeam = leaving && leaving->dontClearTeamOnExit;
		physics::Vec3 exit {-2.5f, 0, 0};
		const world::Object* vehicleObject = m_objects.find(body->object);
		if (const world::ObjectTemplate* t = vehicleObject ? vehicleObject->objectTemplate() : nullptr) {
			const VehicleLayout& layout = vehicleLayout(*t);
			if (seat >= 0 && static_cast<size_t>(seat) < layout.seats.size() && layout.seats[static_cast<size_t>(seat)].hasExit) {
				exit = layout.seats[static_cast<size_t>(seat)].exit;
			} else if (const auto it = t->settings().find("altSoldierExitPosition"); it != t->settings().end()) {
				exit = parseVec3(it->second);
			}
		}
		// 0x005c71a0: the exit place 0.5 m up becomes the soldier's matrix
		// translation (0x005cea00), his physics origin, a metre over his
		// feet: the feet land half a metre under the exit place.
		physics::Vec3 at = body->body.position + body->body.rotation.transform(exit) + physics::Vec3 {0, 0.5f, 0};
		if (restricted) {
			at = restrictedAt; // already 0.5 over the seat's place, the origin soldierFits tested
		}
		at.y = std::max(at.y, m_ground.height(at.x, at.z) + 1.0f); // port: feet not under the terrain
		player.body.position = at;
		player.body.velocity = exitVelocity;
		player.body.yawDegrees = exitYaw;
		player.control.reset();
		if (seat == 0 && body->vehicle) {
			body->vehicle->setInput({});
		}
		soldier.setPosition({at.x, at.y - 1.0f, at.z});
		if (m_useKeyExits.size() < 64) {
			m_useKeyExits.push_back({player.id, body->object});
		}
		raise("ExitVehicle", {ScriptValue::player(player.id), ScriptValue::object(body->object)});
		return;
	}
	Body* nearest = nullptr;
	int freeSeat = -1;
	float best = 1e30f;
	const auto freeAt = [](const Body& body, size_t i) { return i >= body.occupants.size() || body.occupants[i] < 0; };
	const uint32_t aimed = player.ai ? std::exchange(player.aiEntryVehicle, 0u) : 0; // for this press only
	for (Body& body : m_bodies) {
		if (aimed && body.object != aimed) {
			continue;
		}
		// A vehicle, or a Titan (its gun seats, Titans.cpp).
		const Titan* titan = body.vehicle ? nullptr : titanByObject(body.object);
		const world::Object* object = body.vehicle || (titan && !titan->wrecked) ? m_objects.find(body.object) : nullptr;
		// 0x005a98e0 skips an entry point whose first armoured parent is
		// destroyed (the armour's slot 0x58, 0x005a9b6a): no getting into a wreck.
		if (!object || !object->objectTemplate() || object->destroyed() || !mayEnter(body, player.team)) {
			continue;
		}
		const VehicleLayout& layout = vehicleLayout(*object->objectTemplate());
		int seat = -1;
		for (size_t i = 0; i < layout.seats.size() && seat < 0; ++i) {
			if (freeAt(body, i) && (!aimed || static_cast<int>(i) == player.aiEntrySeat)) {
				seat = static_cast<int>(i);
			}
		}
		if (seat < 0) {
			continue;
		}
		// Only through its EntryPoints (0x005a98e0); a silo or a seat part has none.
		for (const VehicleLayout::Entry& entry : layout.entries) {
			// A seat's own entry leads to that seat only; a Titan has no other.
			if ((entry.seat >= 0 && (aimed ? entry.seat != seat : !freeAt(body, static_cast<size_t>(entry.seat))))
				|| (titan && entry.seat < 0)) {
				continue;
			}
			const physics::Vec3 at = body.body.position + body.body.rotation.transform(entry.position);
			const float distance = physics::lengthSquared(at - player.body.position);
			if (distance <= (aimed ? 225.0f : entry.radius * entry.radius) && distance < best) {
				best = distance;
				nearest = &body;
				freeSeat = entry.seat >= 0 ? entry.seat : seat;
			}
		}
	}
	if (nearest) {
		seatPlayer(player, *nearest, freeSeat);
		soldier.setHidden(true);
		raise("EnterVehicle", {ScriptValue::player(player.id), ScriptValue::object(nearest->object)});
	} else if (pickUpPlaced(player)) {
		// A placed item of his taken back (0x004bce30, Kits.cpp): no kit.
	} else if (m_time - player.kitTimeStamp > 2.0) {
		// No vehicle takes him: the closest kit on the ground within 3 m
		// (0x004bda00 -> pickUpClosestKit, Kits.cpp).
		pickUpClosestKit(player, 3.0f);
	}
}

bool GameWorld::vehicleInReach(int id) const
{
	const Player* player = findPlayer(id);
	if (!player || !player->alive || player->vehicle || player->manDown) {
		return false;
	}
	GameWorld& self = const_cast<GameWorld&>(*this); // the layouts' cache
	for (const Body& body : m_bodies) {
		const Titan* titan = body.vehicle ? nullptr : titanByObject(body.object);
		const world::Object* object = (body.vehicle && body.wreckTime < 0) || (titan && !titan->wrecked)
			? m_objects.find(body.object)
			: nullptr;
		if (!object || !object->objectTemplate() || !mayEnter(body, player->team)) {
			continue;
		}
		const VehicleLayout& layout = self.vehicleLayout(*object->objectTemplate());
		const auto freeAt = [&](size_t i) { return i >= body.occupants.size() || body.occupants[i] < 0; };
		bool anyFree = false;
		for (size_t i = 0; i < layout.seats.size() && !anyFree; ++i) {
			anyFree = freeAt(i);
		}
		if (!anyFree) {
			continue;
		}
		for (const VehicleLayout::Entry& entry : layout.entries) {
			if ((entry.seat >= 0 && !freeAt(static_cast<size_t>(entry.seat))) || (titan && entry.seat < 0)) {
				continue;
			}
			const physics::Vec3 at = body.body.position + body.body.rotation.transform(entry.position);
			if (physics::lengthSquared(at - player->body.position) <= entry.radius * entry.radius) {
				return true;
			}
		}
	}
	return false;
}

// The share of a parent's turn since last time at a child's angles
// (0x00563180: the old world matrix in the new parent's frame, 0x006ad420
// / 0x006ad2a0): the direction at `yaw` / `pitch` (degrees, pitch up
// positive) in the old hull, seen from the new one, less the angles.
void GameWorld::parentTurn(const physics::Mat3& before, const physics::Mat3& now, float yaw, float pitch, float& yawTurn,
	float& pitchTurn)
{
	yawTurn = pitchTurn = 0;
	const auto same = [](const physics::Vec3& a, const physics::Vec3& b) { return a.x == b.x && a.y == b.y && a.z == b.z; };
	if (same(before.rows[0], now.rows[0]) && same(before.rows[1], now.rows[1]) && same(before.rows[2], now.rows[2])) {
		return; // unmoved (no rounding's drift)
	}
	const float y = yaw * 3.14159265f / 180.0f, x = pitch * 3.14159265f / 180.0f;
	const physics::Vec3 local {std::sin(y) * std::cos(x), std::sin(x), std::cos(y) * std::cos(x)};
	const physics::Vec3 d = now.untransform(before.transform(local));
	yawTurn = std::remainder(std::atan2(d.x, d.z) * 57.29578f - yaw, 360.0f);
	pitchTurn = std::asin(std::clamp(d.y, -1.0f, 1.0f)) * 57.29578f - pitch;
}

// The seat's camera on the mouse (a Camera bundle with inputToYaw
// PIMouseLookX / inputToPitch PIMouseLookY; the axis update 0x00563bd0,
// rotationAxisStep): PIMouseLookX is the turn this tick over 5 degrees,
// PIMouseLookY the pitch's change over 5 (down positive), as the mouse's
// look units are (net::kDegreesPerMouseLookUnit). The drivers' cameras
// (eu_fav_driver_camera: -125..120 / -20..40 at 90 a second) turn and
// stay; the FAV gunners' (eu_fav_MachineGun_Camera: +-1 / +-0.5,
// automaticReset) lean with the mouse and settle back. PlayerCamera poses
// them through partPose.
void GameWorld::stepSeatCamera(Player& player, Body& body, float seconds)
{
	const float pitchChange = player.input.aimPitch - player.lastLookPitch;
	player.lastLookPitch = player.input.aimPitch;
	const world::Object* object = m_objects.find(body.object);
	if (!object || player.seat < 0 || static_cast<size_t>(player.seat) >= body.looks.size()) {
		return;
	}
	const VehicleLayout& layout = vehicleLayout(*object->objectTemplate());
	if (static_cast<size_t>(player.seat) >= layout.seats.size()) {
		return;
	}
	const SeatLayout& seat = layout.seats[static_cast<size_t>(player.seat)];
	if (seat.camera.empty()) {
		return;
	}
	// An axis input is -1..1 (what goes past is lost: the axis step
	// 0x00563bd0 banks it only with rememberExcessInput, which no shipped
	// Camera sets; the shipped ones are RotationalBundles and an Engine,
	// Vehicle::Part::rememberExcess).
	Body::Look& look = body.looks[static_cast<size_t>(player.seat)];
	// The camera's ignoreParentRotation (0x00563180, as the gunners'
	// bundles: eu_fav_driver_camera and as_fav_PilotCamera 0/0.6/0, the
	// as_apc pod cannons' cameras 0/0.3/0): its angles take back that share
	// of the hull's turn since its last step, within the axis' limits
	// unless both are 0 with a maxSpeed. The camera's angles are kept here
	// (Body::Look), not in the mouse's look, so the share is turned in them.
	if (look.tick + 1 == m_ticks && (seat.cameraIgnoreYaw != 0 || seat.cameraIgnorePitch != 0)) {
		float yawTurn = 0, pitchTurn = 0;
		parentTurn(look.hullTurn, body.body.rotation, look.yaw, -look.pitch, yawTurn, pitchTurn);
		const auto bound = [](const RotationAxis& a, float angle) {
			if (a.minRotation == 0 && a.maxRotation == 0 && a.maxSpeed != 0) {
				return angle;
			}
			return std::clamp(angle, std::min(a.minRotation, a.maxRotation), std::max(a.minRotation, a.maxRotation));
		};
		look.yaw = bound(seat.cameraYaw, look.yaw + seat.cameraIgnoreYaw * yawTurn);
		look.pitch = bound(seat.cameraPitch, look.pitch - seat.cameraIgnorePitch * pitchTurn); // the bundle's pitch is down positive
	}
	look.hullTurn = body.body.rotation;
	look.tick = m_ticks;
	// toggleMouseLook (the camera's input handler 0x00611c80): unless the
	// player holds PIMouseLook (the input's bit 0x800 and its value over
	// 0.5), the camera takes no input that tick: its speeds (+0x194..) go
	// to 0 and its angles (+0x188..) come back a quarter of the way to
	// rest (x 0.75), so the driver's view springs back to ahead of the hull.
	// The handler is skipped in the camera's mode 6 (+0x250, Trace: setMode
	// 0x00612eb0 takes it only with CVMTrace, template +0x37b, executor
	// 0x00524dee, default 0 at 0x00610fd0; the one shipped script that
	// names it sets 0), so no shipped camera reaches it.
	if (seat.cameraToggleMouseLook && !player.input.mouseLook) {
		look.yawSpeed = look.pitchSpeed = 0;
		look.yaw *= 0.75f;
		look.pitch *= 0.75f;
		return;
	}
	float yawIn = std::clamp(player.input.turn / 5.0f, -1.0f, 1.0f);
	yawIn = regulatedInput(yawIn, regulation(seat.cameraRegulateYaw, body.body));
	rotationAxisStep(seat.cameraYaw, yawIn, seconds, look.yaw, look.yawSpeed);
	rotationAxisStep(seat.cameraPitch, std::clamp(-pitchChange / 5.0f, -1.0f, 1.0f), seconds, look.pitch, look.pitchSpeed);
}

// A bundle's regulation of its yaw (0x005644b0, regulateFromParent -1 as
// every shipped bundle has it): the root node's angular velocity (slot
// 0x68, rad/s) about the yaw axis (the hull's up) times regulateVector.x,
// within +-1. The original carries the angular velocity through the
// bundle's and the root's matrices first (0x006acfa0, 0x004b9d60); for a
// bundle upright in its hull that is the up component.
float GameWorld::regulation(float regulate, const physics::RigidBody& body)
{
	if (regulate == 0) {
		return 0;
	}
	return std::clamp(regulate * physics::dot(body.angularVelocity, body.rotation.rows[1]), -1.0f, 1.0f);
}

// The handler's merge (0x00565180): the regulated value replaces an input
// that is 0, or of the same sign and smaller.
float GameWorld::regulatedInput(float input, float regulated)
{
	if (regulated == 0) {
		return input;
	}
	const auto sign = [](float x) { return x > 0 ? 1 : x < 0 ? -1 : 0; };
	if (input == 0 || (sign(input) == sign(regulated) && std::fabs(input) < std::fabs(regulated))) {
		return regulated;
	}
	return input;
}


// A gunner turns the seat's bundles with the mouse within their limits
// and fires the seat's guns along them.
void GameWorld::stepGunner(Player& player, Body& body, float seconds, bool aims, unsigned groups, float driverScale)
{
	if (player.seat < 0 || static_cast<size_t>(player.seat) >= body.guns.size()) {
		return;
	}
	Body::Gun& gun = body.guns[static_cast<size_t>(player.seat)];
	const world::Object* object = m_objects.find(body.object);
	const VehicleLayout& tree = vehicleLayout(*object->objectTemplate());
	const SeatLayout& seat = tree.seats[static_cast<size_t>(player.seat)];
	// A bounded bundle stores its angle relative to its mount. Transport
	// door guns have stops beyond +/-180, so wrapping would jump to the
	// opposite stop as they sweep across the rearward seam.
	const auto constrainYaw = [&seat](float yaw) {
		return std::isfinite(seat.minYaw) ? std::clamp(yaw, seat.minYaw, seat.maxYaw) : std::remainder(yaw, 360.0f);
	};
	// The frame the seat's bundles turn in: the hull, or the turret the
	// seat rides (eu_tank's cupola on the driver's turret) and the bone
	// part under it (the mechs' torso).
	const physics::Mat3 hull = gunHull(body, tree, seat);
	// This tick's PIMouseLookY (stepSeatCamera moves lastLookPitch on after
	// us), taken before the view restores below move aimPitch.
	const float lookPitchChange = player.input.aimPitch - player.lastLookPitch;
	// The projectile camera with takeOverInput: the input goes to the
	// round's camera and stops (0x005ca2e0); the guns neither turn nor fire.
	if (stepProjectileView(player, seconds)) {
		aims = false;
		player.input.fire = player.input.altFire = player.input.flareFire = false;
	}
	// regulateVector (0x005644b0 through the input handler 0x00565180 or
	// the input pass 0x00565700): the bundle's yaw input becomes
	// clamp(regulateVector.x x the hull's yaw rate, -1, 1) where the
	// gunner's is 0 or weaker the same way, so a turret holds its heading
	// while the hull turns (eu_tank's -0.5 at 90 degrees a second). The
	// rewrite's gunner turns by degrees a tick: the regulation's are the
	// input x maxSpeed x the tick.
	// ignoreParentRotation (RotationalBundle +0x344; 0x00562bc0 turns it on
	// under a PlayerControlObject, 0x00563180 runs it from the world-matrix
	// getters while the seat is taken or with ignoreParentRotationAlways
	// +0x350, which nothing ships): the bundle takes back that share of the
	// parent's turn since last time, within its limits, so it holds part
	// of its aim in the world (EU_TANK_Cupola_Gun 0.5, EU_FAV_MachineGun_Base
	// 0.7). The yaw bundle's yaw is taken back from the hull's heading; the
	// pitch bundle's pitch (its y: EU_TANK_Cupola_Gun 0/0.5/0, 21 bundles at
	// 0.7) from the hull's turn about the gun's right, kept as an offset on
	// the look's pitch (the gunner's pitch is the look, input.aimPitch).
	const bool continuing = gun.gunnedTick + 1 == m_ticks;
	const float hullYaw = hull.yawPitchRoll().x;
	if (seat.ignoreParentYaw != 0 && continuing && std::isfinite(gun.hullYaw)) {
		const float turned = std::remainder(hullYaw - gun.hullYaw, 360.0f);
		gun.yaw = constrainYaw(gun.yaw - seat.ignoreParentYaw * turned);
	}
	// A bot's aimPitch is the bundle's angle it wants (its aim's closed
	// loop, the ControlInfo adaptor's PID on PIMouseLookY, takes any turn
	// of the hull back itself), so it keeps no offset.
	if (!continuing) {
		gun.yawRate = gun.pitchRate = 0;
	}
	if (!continuing || player.ai) {
		gun.pitchOffset = 0;
	} else if (seat.ignoreParentPitch != 0) {
		float yawTurn = 0, pitchTurn = 0;
		parentTurn(gun.hullTurn, hull, seat.frameYaw + gun.yaw, gun.pitch, yawTurn, pitchTurn);
		gun.pitchOffset += seat.ignoreParentPitch * pitchTurn;
	}
	gun.hullYaw = hullYaw;
	gun.hullTurn = hull;
	gun.gunnedTick = m_ticks;
	// blockInputOnRotBundle (GenericFireArm +0x324, executor 0x004e1d2b):
	// the firearm's enable (0x005c47d0 -> 0x005c4220(1)) finds the bundle of
	// that name in its root's tree and gives it the holder's player
	// (+0x204), its disable (0x005c42f0) none; the bundle's input handler
	// (0x00565180) zeroes the input of that player (no turn, no
	// regulateVector): while the TV-guided launcher is the seat's active
	// weapon, us_ag's US_AG_TADbase, as_ag's AS_SecondPosition_Gun_Base,
	// the hover bike's AS_Hov_light_Gunner_Turret and static_av's cockpit
	// (the scope launcher) hold still.
	if (aims) {
		const auto blocks = [&](const std::string& bundle) {
			if (bundle.empty()) {
				return false;
			}
			for (int group = 0; group < 3; ++group) {
				const int index = gun.active[group];
				const std::string* weapon = index >= 0 && static_cast<size_t>(index) < seat.weapons.size()
					? &seat.weapons[static_cast<size_t>(index)].weapon
					: group == 0 ? &seat.weapon : nullptr;
				const world::ObjectTemplate* t = weapon && !weapon->empty() ? m_templates.find(*weapon) : nullptr;
				const auto named = t ? t->settings().find("blockInputOnRotBundle") : decltype(t->settings().end()) {};
				if (t && named != t->settings().end() && sameName(named->second, bundle)) {
					return true;
				}
			}
			return false;
		};
		gun.yawBlocked = blocks(seat.yawBundle);
		gun.pitchBlocked = blocks(seat.pitchBundle);
	}
	// The selected projectile-camera launcher blocks its turret while the
	// viewer still accumulates absolute mouse pitch. Preserve the look the
	// gunner had on selection, and restore it when returning to the cannon.
	if (!continuing) gun.cameraLauncherPitchAnchor = NAN;
	if (m_player && player.id == m_player->id && !player.ai) {
		const int active = gun.active[0];
		const world::ObjectTemplate* selected = active >= 0 && static_cast<size_t>(active) < seat.weapons.size()
			? m_templates.find(seat.weapons[static_cast<size_t>(active)].weapon) : nullptr;
		const bool cameraLauncher = selected && integer(*selected, "zoom.useProjectileCamera", 0) != 0;
		if (cameraLauncher && !std::isfinite(gun.cameraLauncherPitchAnchor)) {
			gun.cameraLauncherPitchAnchor = player.input.aimPitch;
		} else if (!cameraLauncher && std::isfinite(gun.cameraLauncherPitchAnchor)) {
			player.aimKickPitch += gun.cameraLauncherPitchAnchor - player.input.aimPitch;
			player.input.aimPitch = gun.cameraLauncherPitchAnchor;
			gun.cameraLauncherPitchAnchor = NAN;
		}
	}
	if (aims) {
		// A person's look drives the bundles as retail's does (0x00565180
		// puts the raw PIMouseLookX / Y, 5 degrees a unit, on the bundle;
		// 0x00565a20 -> 0x00563bd0 per axis): a target speed of input x
		// maxSpeed reached at `acceleration`, so a turret keeps turning after
		// the mouse stops (eu_tank's 25 degrees a second a unit at 500 a
		// second, a second). A bot's PIMouseLookX goes the same way: AIDLL
		// writes its aim controller's output into the same input record
		// (0x100e5820) and 0x00565180 has no AI case (Bots.cpp sends the
		// unit as 5 degrees). A bot's pitch stays the angle it wants.
		const auto moves = [](const RotationAxis& a) { return a.acceleration != 0 || a.continuousSpeed != 0; };
		const bool yawBundled = !seat.yawBundle.empty() && moves(seat.yawAxis);
		const bool pitchBundled = !player.ai && !seat.pitchBundle.empty() && moves(seat.pitchAxis);
		// The bundles' input handler (0x00565180) puts every control input,
		// the mouse looks (+0x10, +0x14) among them, times the EMP step
		// 1 - level / empDamageNumStep of the first armour (+0x48) on the way
		// up from the bundle through its parents (+0x34), so a turret and
		// its barrel slow and stop under EMP; the PCO filter (0x005ca2e0)
		// leaves those two inputs alone. The way up passes a seat's own PCO:
		// no shipped seat PCO has an Armor component, so every gunner's
		// bundles (eu_tank's cupola, the APCs' and FAVs' guns) take the
		// vehicle's EMP. The other armoured parts above a look bundle (the
		// Titans' gun hubs) don't take EMP damage.
		const world::ObjectTemplate& root = *object->objectTemplate();
		const auto bundleEmp = [&](const world::ObjectTemplate* armour) {
			if (armour != &root || integer(root, "armor.takesEmpDamage", 0) == 0) {
				return 1.0f;
			}
			const int level = static_cast<int>(std::ceil(body.empLevel));
			const int steps = std::max(1, integer(root, "armor.empDamageNumStep", 3));
			return level > 0 ? std::max(0.0f, 1 - static_cast<float>(level) / static_cast<float>(steps)) : 1.0f;
		};
		const float yawEmp = bundleEmp(seat.yawArmour);
		const float pitchEmp = bundleEmp(seat.pitchArmour);
		float turn = (gun.yawBlocked ? 0.0f : yawBundled ? player.input.turn / 5.0f : player.input.turn) * yawEmp;
		// surpressPlayerInputVector (the input pass 0x00565700): while the
		// seat's weapon is zoomed (its zoom component's index, slot 0xa0,
		// not 0) each axis's input is times its component, 0 leaving it be.
		// The yaw bundle's here; the pitch bundles' (their y) isn't taken
		// over: the gunner's pitch is the look's own.
		if (seat.suppressYaw != 0 && player.zoomed) {
			turn *= seat.suppressYaw;
		}
		if (yawBundled && seat.regulateYaw != 0 && !gun.yawBlocked) {
			turn = regulatedInput(turn, regulation(seat.regulateYaw, body.body)); // both in input units
		} else if (seat.regulateYaw != 0 && seat.yawSpeed != 0 && !gun.yawBlocked) {
			const float reg = regulation(seat.regulateYaw, body.body) * seat.yawSpeed * seconds;
			turn = regulatedInput(turn, reg);
		}
		// A pitch-only mount has no horizontal articulation. Mouse X may
		// steer the hull instead (the hover tank); it must not also rotate
		// an invisible gun yaw away from the rendered barrel.
		if (yawBundled) {
			rotationAxisStep(seat.yawAxis, turn, seconds, gun.yaw, gun.yawRate);
			gun.yaw = constrainYaw(gun.yaw);
		} else if (!seat.yawBundle.empty()) {
			gun.yaw = constrainYaw(gun.yaw + turn);
		}
		// Bundle pitch is down positive: its limits [min, max] bound the aim
		// at [-max, -min]; the offset no further than the limits let it.
		const float low = -seat.maxPitch, high = -seat.minPitch;
		// The PAC hover tank's barrel uses the filtered PIPitch axis (the
		// chassis scale); mounts on PIMouseLookY take the bundle's EMP step.
		const float pitchScale = seat.pitchUsesDriverInput ? driverScale : pitchEmp;
		if (pitchBundled) {
			// The bundle's own angle (down positive) takes this tick's look
			// change and this tick's ignoreParentRotation take-back.
			const float tilt = gun.pitchBlocked || !continuing ? 0.0f : -lookPitchChange / 5.0f * pitchScale;
			float angle = -(gun.pitch + gun.pitchOffset);
			gun.pitchOffset = 0;
			rotationAxisStep(seat.pitchAxis, tilt, seconds, angle, gun.pitchRate);
			gun.pitch = low <= high ? std::clamp(-angle, low, high) : -angle;
		} else {
			gun.pitchOffset = seat.ignoreParentPitch != 0 && low <= high
				? std::clamp(gun.pitchOffset, low - player.input.aimPitch, high - player.input.aimPitch)
				: 0.0f;
			// The filter scales the pitch input (0x005ca2e0), not the angle:
			// a person's barrel takes pitchScale of this tick's look change,
			// and the rest stays lost (held back from the look, within the
			// limits). A bot's pitch is the angle it wants: its step there
			// this tick is the input, scaled the same way.
			if (!continuing || (!seat.pitchUsesDriverInput && pitchEmp == 1 && gun.pitchInputLost == 0)) {
				gun.pitchInputLost = 0;
			} else if (!player.ai && !gun.pitchBlocked) {
				gun.pitchInputLost += lookPitchChange * (1 - pitchScale);
				if (low <= high) {
					const float aim = player.input.aimPitch + gun.pitchOffset - seat.restPitch;
					gun.pitchInputLost = std::clamp(gun.pitchInputLost, aim - high, aim - low);
				}
			}
			if (!gun.pitchBlocked) {
				const float wanted =
					std::clamp(player.input.aimPitch + gun.pitchOffset - gun.pitchInputLost - seat.restPitch, low, high);
				gun.pitch = player.ai ? gun.pitch + (wanted - gun.pitch) * pitchScale : wanted;
			}
		}
	}
	selectSeatWeapons(player, body, seat);
	// A Titan's gun whose armour is out (disableInputOnDestroy) doesn't fire.
	const bool working = !isTitan(body.object) || titanGunWorks(body.object, player.seat);
	// The PIFire group's active weapon.
	const SeatWeapon& primary = gun.active[0] >= 0 && static_cast<size_t>(gun.active[0]) < seat.weapons.size()
		? seat.weapons[static_cast<size_t>(gun.active[0])]
		: static_cast<const SeatWeapon&>(seat);
	// c_PIToggleFireRate: the seat's gun's next fire mode and its
	// SwitchFireRate sound (0x005c50e0 case 0xb, 0x005dc290).
	if (gun.weapon && player.input.toggleFireRate && !player.toggleFireWas && gun.weapon->toggleFireMode()) {
		weaponSound(WeaponSoundEvent::SwitchFireRate, player, body.object, primary.weapon, body.body.position);
	}
	player.toggleFireWas = player.input.toggleFireRate;
	// c_PIReload: the game's player update (0x00590e10) sends event 10 to
	// the player's control object (slot 0x100) when the press is down
	// (player slot 0x200); the seat's PlayerControlObject (0x005cacf0)
	// hands it down its tree (0x0063ca60), and each firearm that is active
	// (0x005c62c0: +0x204) starts its reload (0x005c50e0 case 10 ->
	// 0x005c0f40): the active weapon of each of the three groups. A
	// weapon reloading, full or without a magazine to take does nothing
	// (FireArm::startReload).
	if (player.input.reload && !player.reloadWas && !passengerWeapon(seat)) {
		if (gun.weapon && gun.weapon->startReload()) {
			const int state = gun.weapon->takeReloadSoundEvent();
			if (WeaponSoundEvent* e = weaponSound(WeaponSoundEvent::Reload, player, body.object, primary.weapon, body.body.position)) {
				e->reloadState = state;
			}
		}
		for (int group = 1; group < 3; ++group) {
			const int index = gun.active[group];
			if (index >= 0 && static_cast<size_t>(index) < gun.arms.size() && static_cast<size_t>(index) < seat.weapons.size()
				&& gun.arms[static_cast<size_t>(index)].weapon && gun.arms[static_cast<size_t>(index)].weapon->startReload()) {
				const int state = gun.arms[static_cast<size_t>(index)].weapon->takeReloadSoundEvent();
				if (WeaponSoundEvent* e = weaponSound(WeaponSoundEvent::Reload, player, body.object,
						seat.weapons[static_cast<size_t>(index)].weapon, body.body.position)) {
					e->reloadState = state;
				}
			}
		}
	}
	if (!passengerWeapon(seat)) {
		player.reloadWas = player.input.reload; // a passenger's reload edge is the soldier's own (stepSoldierWeapon)
	}
	// The fire event goes to each group's active weapon (0x004cc7a0 ->
	// 0x005cacf0), which fires on its own input only (0x005c50e0); an input
	// that is the seat's specialToggleWeaponInput fires nothing while held
	// (0x005c69a0).
	const auto pressed = [&](int input, bool held) { return held && working && input != seat.specialToggleInput; };
	if (groups & 1) {
		if (passengerWeapon(seat)) {
			// The soldier's own weapon takes the primary fire (stepSoldierWeapon).
		} else if (gun.active[0] >= 0 && primary.podLauncher) {
			// A pod launcher on PIFire (the air transports' seats'
			// air_pod_launcher, a ThrownFireComp): its round is the pod, a
			// Parachute PCO with enterOnSpawn, which seats the soldier who
			// fired it as the parachute launcher's does (Titans.cpp).
			if (pressed(8, player.input.fire) && launchPod(player.id, true)) {
				return;
			}
		} else {
			fireSeatWeapon(player, body, seat, primary, gun, gun.active[0], seconds, pressed(8, player.input.fire));
		}
	}
	for (int group = 1; group < 3; ++group) {
		const int index = gun.active[group];
		if (!(groups & (1u << group)) || index < 0 || static_cast<size_t>(index) >= seat.weapons.size()
			|| static_cast<size_t>(index) >= gun.arms.size() || seat.weapons[static_cast<size_t>(index)].podLauncher) {
			continue; // the pod launchers fire from the pod seats' own path (launchPod)
		}
		const bool held = group == 1 ? pressed(31, player.input.altFire) : pressed(47, player.input.flareFire);
		fireSeatWeapon(player, body, seat, seat.weapons[static_cast<size_t>(index)], gun.arms[static_cast<size_t>(index)],
			index, seconds, held);
	}
}

// 0x004d2a50 for a seat: c_PIWeaponSelect1..9 (inputs 14..22) pick, in
// each of the three groups, the weapon whose item index (slot 0x19c) is
// the key's and that can be selected (slot 0x170 0x005c1150: isSelectable
// +0x31c and its ammo) and that the player may use (player slot 0x384,
// mayUseWeapon); the key of the weapon already active sends it event 0xb,
// the fire-rate toggle. A weapon taken so opens the local player's item
// selection on the key (seatItemSelect). Else c_PIToggleWeapon (input
// 45) or a press of the seat's specialToggleWeaponInput (0x005c7f80: the
// edge of PCO +0x14c) moves each group with an active weapon to the next
// of its weapons by item index (the sort 0x004d2010 by LAB_004cc640, the
// item interface's slot 0x30), round from the last, without the
// selectable test: as_ag's and us_ag's gunners (both weapons isSelectable
// 0) and the hover bike's take their TV missile so on PIAltFire.
// The player's may-use test (player vtable 0x00966cd8 slot 0x384,
// 0x005921e0(weapon, forced)): none without the weapon interface 0x94c0
// or, unless `forced`, when it can't be selected (slot 0x170). Then,
// unless the game's slot 0xe4 holds (the client's 0x004b3170, a demo
// playing; the server's 0x006a10f0 returns 0): on a client, another
// player's weapons pass; and a player who doesn't lead a squad (slot
// 0x150, 0x0059b3d0: +0x10d, the networkable's "isql"; a bot as much as a
// human) fails when the game logic's slot 0x2c4 (0x004d68d0 with 3) finds
// the weapon a squad leader's item (squadLeaderItem). A vehicle's guns are
// never a kit's: every seat weapon passes for every player.
bool GameWorld::mayUseWeapon(const Player& player, const std::string& weapon, bool selectable, bool forced) const
{
	if (!selectable && !forced) {
		return false;
	}
	return player.squadLeader || !squadLeaderItem(player, weapon);
}

// 0x004d68d0(player, weapon, 3): the player's controlled object's soldier
// interface (slot 0xb4, 0xc4d7) and its kit (slot 0x58); each of the kit's
// item containers (the map +0x1ac the kit's constructor 0x00571220 fills)
// of unlockBranch 3 (UB_SquadLeader, template +0x2b0) whose first item
// (the template's +0x23c list, slot 0x20 with 0: what
// ObjectTemplate.addTemplate reads back, 0x00520d30) is the weapon by
// name (0x0065ba00, without case). Shipped: the Beacon and the two drone
// detonators (UnlockEU_AssaultSquadLeader0..2 and the like). In a vehicle
// (no soldier interface) nothing is.
bool GameWorld::squadLeaderItem(const Player& player, const std::string& weapon) const
{
	if (player.vehicle) {
		return false;
	}
	// The kit worn (its object's template), else the one the next spawn takes.
	const world::Object* worn = player.kitObject ? m_objects.find(player.kitObject) : nullptr;
	const world::ObjectTemplate* kit = worn && worn->objectTemplate() ? worn->objectTemplate()
		: player.kitTemplate.empty()                                 ? nullptr
																	 : m_templates.find(player.kitTemplate);
	return kit && kitSquadLeaderItem(m_templates, *kit, weapon);
}

bool GameWorld::kitSquadLeaderItem(const world::ObjectTemplateManager& templates, const world::ObjectTemplate& kit,
	const std::string& weapon)
{
	for (const world::ChildTemplate& child : kit.children()) {
		const world::ObjectTemplate* c = templates.find(child.name);
		if (!c || c->typeName() != "ItemContainer" || c->children().empty() || !sameName(c->children().front().name, weapon)) {
			continue;
		}
		const auto branch = c->settings().find("unlockBranch");
		if (branch != c->settings().end() && (branch->second == "3" || sameName(branch->second, "UB_SquadLeader"))) {
			return true;
		}
	}
	return false;
}

void GameWorld::selectSeatWeapons(Player& player, Body& body, const SeatLayout& seat)
{
	Body::Gun& gun = body.guns[static_cast<size_t>(player.seat)];
	if (gun.arms.size() != seat.weapons.size()) {
		return;
	}
	const bool special = seat.specialToggleInput == 31 ? player.input.altFire
		: seat.specialToggleInput == 47                ? player.input.flareFire
		: seat.specialToggleInput == 8                 ? player.input.fire
													   : false;
	const bool specialPress = special && !gun.specialHeld;
	gun.specialHeld = special;
	const bool togglePress = player.input.toggleWeapon && !gun.toggleWas;
	gun.toggleWas = player.input.toggleWeapon;
	const int key = player.input.selectItem;
	const bool keyPress = key > 0 && !gun.selectWas;
	gun.selectWas = key > 0;
	const auto firearm = [&](int i) -> FireArm* {
		return i == gun.active[0] ? gun.weapon.get() : gun.arms[static_cast<size_t>(i)].weapon.get();
	};
	if (keyPress) {
		for (int group = 0; group < 3; ++group) {
			for (size_t i = 0; i < seat.weapons.size(); ++i) {
				const SeatWeapon& w = seat.weapons[i];
				FireArm* arm = firearm(static_cast<int>(i));
				if (w.group != group || w.itemIndex != key || !w.selectable || !arm || !arm->selectable()
					|| !mayUseWeapon(player, w.weapon, w.selectable && arm->selectable(), false)) {
					continue;
				}
				if (gun.active[group] == static_cast<int>(i)) {
					if (arm->toggleFireMode()) {
						weaponSound(WeaponSoundEvent::SwitchFireRate, player, body.object, w.weapon, body.body.position);
					}
				} else {
					activateSeatWeapon(body, player.seat, seat, static_cast<int>(i));
					// The local player's item selection (0x004d2a50 at
					// 0x004d2dfe): unless the player's controlled object's
					// active PIFire weapon has object flag 1 (+0x14 bit 0, the
					// disabled flag of 0x006f68f0: set by a soldier's firearm's
					// disable 0x005c42f0, cleared by its enable 0x005c47d0,
					// which the slot 0x7c just ran, so clear here), the HUD's
					// selection (HUD manager slot 0x2c8) gets 0.4 s (+0x20),
					// the menu state 0xb (slot 0x224(0xb, 1)) and the key
					// (0x0079c190: the slot of that item index selected, +0x18,
					// flashing 6 times 0.1 s apart).
					player.seatItemSelect = key;
				}
			}
		}
		return;
	}
	if (!togglePress && !specialPress) {
		return;
	}
	for (int group = 0; group < 3; ++group) {
		const int current = gun.active[group];
		if (current < 0) {
			continue;
		}
		std::vector<int> order;
		for (size_t i = 0; i < seat.weapons.size(); ++i) {
			if (seat.weapons[i].group == group) {
				order.push_back(static_cast<int>(i));
			}
		}
		std::stable_sort(order.begin(), order.end(),
			[&](int a, int b) { return seat.weapons[static_cast<size_t>(a)].itemIndex < seat.weapons[static_cast<size_t>(b)].itemIndex; });
		const auto at = std::find(order.begin(), order.end(), current);
		if (at == order.end() || order.size() < 2) {
			continue;
		}
		for (size_t step = 1; step < order.size(); ++step) {
			const int next = order[(static_cast<size_t>(at - order.begin()) + step) % order.size()];
			if (firearm(next)) {
				activateSeatWeapon(body, player.seat, seat, next);
				break;
			}
		}
	}
}

// One seat weapon's tick: its trigger, reload sound and deviation, and a
// round fired (or, for the active defence, its shield raised).
bool GameWorld::activeMissile(const Player& player, uint32_t shooter, const std::string& firearm,
	const ProjectileSettings* projectile) const
{
	const world::ObjectTemplate* t = projectile ? m_templates.find(firearm) : nullptr;
	if (!t || integer(*t, "target.disableFireWhenActiveMissile", 0) == 0) {
		return false;
	}
	return std::any_of(m_projectiles.begin(), m_projectiles.end(), [&](const Projectile& p) {
		return p.alive && !p.visual && p.player == player.id && p.shooter == shooter && p.settings == projectile
			&& p.settings->seek == ProjectileSettings::Seek::Aim && !p.wireLost;
	});
}

void GameWorld::fireSeatWeapon(Player& player, Body& body, const SeatLayout& seat, const SeatWeapon& w, Body::Arm& arm,
	int index, float seconds, bool trigger)
{
	Body::Gun& gun = body.guns[static_cast<size_t>(player.seat)];
	if (!arm.weapon || w.podLauncher) {
		return; // pods transfer the occupant through launchPod, never GenericProjectile
	}
	// The active defence can't fire while the vehicle's EMP level is up
	// (0x005d9560: the root's slot 0x14c).
	if (w.activeDefense && body.empLevel > 0) {
		trigger = false;
	}
	// target.disableFireWhenActiveMissile (LPTargetComp +0xb0): the press
	// is refused (slot 13, 0x005e2430) while the component's guided round
	// (+0x54) is still in the world; a reload with disableGuidanceOnReload
	// lets go of it (0x005e23b0), as does the rewrite's lost wire.
	if (trigger && activeMissile(player, body.object, w.weapon, arm.projectile)) {
		trigger = false;
	}
	const bool shot = arm.weapon->tick(seconds, trigger);
	if (arm.weapon->fireSoundThisTick() && (!shot || w.activeDefense || !arm.projectile)) {
		if (WeaponSoundEvent* e = weaponSound(WeaponSoundEvent::Fire, player, body.object, w.weapon, body.body.position,
				arm.weapon->fireMode())) {
			e->fireHeld = arm.weapon->fireSoundHeld();
		}
	}
	// The reload starts after the round (ammo slot 0x3c, then the firearm's update 0x005c58a0): its
	// sound (0x005dbfe0, which ends a burst's skips) follows the last round's fire sound.
	const int reloadEvent = arm.weapon->takeReloadSoundEvent();
	const auto sayReload = [&] {
		if (reloadEvent) {
			if (WeaponSoundEvent* e = weaponSound(WeaponSoundEvent::Reload, player, body.object, w.weapon, body.body.position)) {
				e->reloadState = reloadEvent;
			}
		}
	};
	// The gun's SimpleDeviationComp (0x005dedb0, a tick): the firing's
	// build-up decays off the trigger.
	if (w.hasDeviation) {
		arm.deviation.update(trigger);
	}
	if (shot && w.activeDefense) {
		raiseShield(body, w, *arm.weapon);
		sayReload();
		// The fire's event 0 to the ads' children too: e_ActiveDef_shield is one.
		if (auto& fires = m_objectWeaponFires[body.object]; fires.size() < 8) {
			fires.push_back({w.weapon, seat.name});
		}
		return;
	}
	if (!shot || !arm.projectile) {
		sayReload();
		return;
	}
	// A pitch bundle frame already includes the mount heading. Apply that
	// heading once: the unframed fallback still needs frameYaw directly.
	const float yaw = (seat.hasPitchFrame ? 0.0f : seat.frameYaw) * 3.14159265f / 180.0f;
	const float pitch = (gun.pitch + seat.restPitch) * 3.14159265f / 180.0f;
	const physics::Vec3 local {std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
	const world::Object* vehicleObject = m_objects.find(body.object);
	const VehicleLayout* tree = vehicleObject && vehicleObject->objectTemplate()
		? &vehicleLayout(*vehicleObject->objectTemplate())
		: nullptr;
	const SeatMount mount = tree ? seatMount(body, *tree, seat.gunAnchor) : SeatMount {};
	// The pitch mount rotates with the turret. Apply its rest frame before
	// the live yaw; applying it after yaw tilts shots by a heading-dependent
	// amount (static_aa's mount is pitched 30 degrees). Matrices compose
	// local to parent, followed by any carrier mount and the hull.
	const physics::Mat3 pitchFrame = seat.hasPitchFrame ? seat.pitchFrame : physics::Mat3 {};
	const physics::Mat3 yawTurn = physics::Mat3::fromYawPitchRoll({gun.yaw, 0, 0});
	physics::Vec3 direction = (pitchFrame * yawTurn * mount.turn * body.body.rotation).transform(local);
	// Unlocked camera fire uses the posed camera's entire world frame
	// (MultiFireComp 0x005d5fb0). A shared gun axis does not make the
	// camera's pivot or its other axes the same as the gun's.
	const SeatLayout::SeatCamera* camera = w.fireInCameraDof ? fireCamera(seat, w) : nullptr;
	physics::Vec3 cameraAt;
	physics::Mat3 cameraTurn;
	const bool cameraFrame = camera && !w.fireInCameraDofLocked
		&& seatCameraFrame(body, player.seat, std::max(w.startCameraId, 0), cameraAt, cameraTurn);
	if (cameraFrame) {
		direction = cameraTurn.rows[2] * (1 / std::sqrt(physics::lengthSquared(cameraTurn.rows[2]))); // the hull's drift
	} else if (camera && !camera->ridesGun) {
		physics::Mat3 facing = camera->turn;
		const size_t seatIndex = static_cast<size_t>(player.seat);
		if (!seat.camera.empty() && sameName(seat.camera, camera->name) && seatIndex < body.looks.size()) {
			const Body::Look& look = body.looks[seatIndex];
			facing = physics::Mat3::fromYawPitchRoll({look.yaw, look.pitch, 0}) * facing;
		}
		direction = (facing * mount.turn * body.body.rotation).rows[2];
	}
	const physics::Vec3 straight = direction;
	// The rounds stray by the deviation (0x005f5540): (minDev + the
	// build-up) and, for a bot, its AI deviation (0x005dedb0's end); two
	// normal numbers x that x 0.01 along its up and right. Zoomed, the
	// component's deviation is 0 (0x005dedb0: its +0x2c, the firearm's zoom
	// level over 0 by 0x005dee60, puts both modifiers to 0); the seat's zoom
	// is the PIFire group's weapon's (PlayerCamera::zoomLevel). A batch
	// (fire.batchSize, FireComp 0x005f31d0) makes that many projectiles,
	// each from the next barrel; the rest stray by subProjectileDev.
	const bool zoomed = player.zoomed && &arm == static_cast<Body::Arm*>(&gun);
	const float mainDeviation =
		w.hasDeviation ? (zoomed ? 0.0f : arm.deviation.deviation()) + (player.ai ? gun.aiDeviation : 0.0f) : 0.0f;
	const world::ObjectTemplate* firearm = m_templates.find(w.weapon);
	physics::Vec3 firstOrigin;
	if (arm.projectile->seek == ProjectileSettings::Seek::Aim) {
		// The LPTargetComp guides one firing, the last one (its +0x1c,
		// slot 0xbc, which the update 0x005e2e20 steers): an earlier round
		// of the same gun goes on unguided.
		for (Projectile& earlier : m_projectiles) {
			if (earlier.player == player.id && earlier.shooter == body.object && earlier.settings == arm.projectile) {
				earlier.wireLost = true;
			}
		}
	}
	// The fire event of a weapon's target component (0x005e1ee0), once a
	// shot: a seat's lock-on launcher says "missile_away" as the soldier's.
	if (player.lock.system != 0 && sameName(player.lock.weapon, w.weapon)) {
		missileAway(player);
	}
	const int batch = arm.weapon->settings().batchSize;
	for (int round = 0; round < batch; ++round) {
		std::optional<SeatMount> launchFrame;
		if (cameraFrame) {
			launchFrame = SeatMount {cameraTurn, cameraAt};
		} else if (!w.fireInCameraDof && tree) {
			// MultiFireComp 0x005d5fb0 reads the selected barrel's world
			// matrix, or the firearm's when it has no named barrels.
			launchFrame = seatWeaponFrame(*vehicleObject, player.seat, {body.body.rotation, body.body.position}, w, arm.barrel, false);
		}
		direction = straight;
		if (launchFrame) {
			const auto& forward = launchFrame->turn.rows[2];
			direction = forward * (1 / std::sqrt(physics::lengthSquared(forward)));
		}
		if (w.hasDeviation) {
			const float across = std::hypot(direction.x, direction.z);
			const physics::Vec3 right = across > 1e-4f ? physics::Vec3 {direction.z / across, 0, -direction.x / across}
													 : physics::Vec3 {1, 0, 0};
			const physics::Vec3 up = physics::cross(direction, right);
			float alongUp = 0, alongRight = 0;
			const bool strays = batchDeviation(arm.deviation, round > 0, mainDeviation, alongUp, alongRight);
			arm.deviation.fired();
			if (strays) {
				direction = deviateVelocity(direction, right, up, 1, 1, alongUp, alongRight);
				direction = direction * (1 / std::sqrt(physics::lengthSquared(direction)));
			}
		}
		Projectile p;
		p.origin = launchFrame ? launchFrame->place(w.hasStartPosition ? w.startPosition : physics::Vec3 {0, 0, 1})
			: body.body.position + body.body.rotation.transform(mount.place(seatGunOrigin(seat, w, gun.yaw, gun.pitch, arm.barrel)));
		p.position = p.origin;
		p.velocity = launchVelocity(body.reportedVelocity, direction * arm.weapon->settings().velocity); // the vehicle's (0x005f31d0)
		p.heading = direction;
		p.settings = arm.projectile;
		p.timeLeft = arm.projectile->timeToLive.sample(m_random);
		p.shooter = body.object;
		p.player = player.id;
		p.autoController = player.id < 0;
		p.team = player.team;
		if (firearm) {
			wireSettings(p, *firearm);
		}
		launchLocked(p, player);
		if (!p.settings->tracerGeometry.empty() && arm.weapon->takeTracer(p.settings->tracerInterval)) {
			p.tracer = true;
			p.tracerStart = p.origin;
		}
		if (!p.serial) {
			p.serial = ++m_projectileSerial;
		}
		if (round == 0) {
			firstOrigin = p.origin;
		}
		m_projectiles.push_back(p);
		if (firearm && round == 0) {
			startProjectileView(player, m_projectiles.back(), *firearm);
		}
	}
	// WeaponBasedRecoilComp (0x005ddfc0): the gun's slide, and its push on
	// the vehicle (slot 0xa0: -forward x recoilForce at the gun, no mass).
	if (w.gunRecoil.any()) {
		if (body.gunRecoil.size() <= static_cast<size_t>(player.seat)) {
			body.gunRecoil.resize(static_cast<size_t>(player.seat) + 1);
		}
		GunRecoil& recoil = body.gunRecoil[static_cast<size_t>(player.seat)];
		if ((recoil.speed == 0 && recoil.force == 0) || gun.recoilWeapon != index) {
			recoil = w.gunRecoil;
			gun.recoilWeapon = index;
		}
		recoil.fired(m_ticks);
		if (recoil.force > 0) {
			const physics::Vec3 at = body.body.rotation.transform(w.weaponPosition);
			body.body.addForce(at, straight * -recoil.force);
			wake(body);
		}
		// Above 5 the round also starts 0x005a6e70 at the gun (its slot
		// 0x60): radius min(recoilForce, 12), material 0, no damage (so no
		// shake): a soldier on foot within 0.6 x the radius hears the
		// tinnitus (a tank's 90 reaches 7.2 m).
		if (recoil.force > 5) {
			ShakeSource gunBlast;
			gunBlast.at = body.body.position + body.body.rotation.transform(w.weaponPosition);
			gunBlast.material = 0;
			gunBlast.radius = std::min(recoil.force, 12.0f);
			gunBlast.force = recoil.force; // [ebp+0x24]
			cameraShake(gunBlast);
		}
	}
	++player.roundsFired;
	++player.gunShots;
	if (arm.weapon->fireSoundThisTick()) {
		if (WeaponSoundEvent* e = weaponSound(WeaponSoundEvent::Fire, player, body.object, w.weapon, firstOrigin,
				arm.weapon->fireMode())) {
			e->fireHeld = arm.weapon->fireSoundHeld();
		}
	}
	sayReload(); // the reload's sound follows the last round's fire sound
	// The weapon's event 0 (ObjectEffects), kept short where nothing takes
	// them (a dedicated server draws no effects).
	if (auto& fires = m_objectWeaponFires[body.object]; fires.size() < 8) {
		fires.push_back({w.weapon, seat.name});
	}
}

// ActiveDefenseAmmoComp's update (0x005d97f0): while the ADS weapon's fire
// state is 4 (0x005c14d0: from the round for one round's interval, 60 /
// roundsPerMinute, 5 s for ads_land and ads_air) the root has the shield
// (slot 0x118) {detonateMaterial, min(protectionRadius, the root's radius
// (slot 0x90, 0x006f6b90: its tree's) - 0.1)}; out of state 4 it is
// cleared (slot 0x118 with 0). "ads-draw-sphere" (a debug switch) draws it.
void GameWorld::raiseShield(Body& body, const SeatWeapon& w, const FireArm& firearm)
{
	// The tree's radius (objectRadius), not the hull LOD's: the walker's
	// hull reaches past its own LOD's radius - 0.1 and its legs farther.
	body.shieldRadius = std::min(w.protectionRadius, body.objectRadius - 0.1f);
	body.shieldMaterial = w.detonateMaterial;
	body.shieldLeft = 60.0f / static_cast<float>(std::max(firearm.settings().roundsPerMinute, 1));
}

// The round's start in the vehicle's frame, for the bots' aim (gunFrame;
// fireSeatWeapon fires along fireCamera's frame with fireInCameraDof): the
// camera's rest place with fireInCameraDof, else the next barrel's (0x005d64a0: one barrel is
// always the first; more go in turn, +0x1a8, from the first again past
// the last), else the gun's; turned with the gun's aim about the yaw
// bundle (the rewrite's parts sit at rest in the layout), then
// projectileStartPosition along the frame's right, up and forward (the
// rewrite's 1 m ahead without one). The camera's frame is the seat's
// (0x005f1a20's player camera slot 0x1b4): Locked (+0x45, one gun)
// is left out.
physics::Vec3 GameWorld::seatGunOrigin(const SeatLayout& seat, const SeatWeapon& weapon, Body::Gun& gun, int& barrel)
{
	return seatGunOrigin(seat, weapon, gun.yaw, gun.pitch, barrel);
}

GameWorld::SeatMount GameWorld::seatMount(const Body& body, const VehicleLayout& layout, const SeatLayout::Anchor& anchor) const
{
	SeatMount m;
	// The turret it rides: about that seat's yaw pivot by its gun's yaw
	// (the bundle's input turns it, 0x00565700, whoever sits there).
	if (anchor.yawSeat >= 0 && static_cast<size_t>(anchor.yawSeat) < layout.seats.size()
		&& static_cast<size_t>(anchor.yawSeat) < body.guns.size()) {
		const SeatLayout& carrier = layout.seats[static_cast<size_t>(anchor.yawSeat)];
		m.turn = physics::Mat3::fromYawPitchRoll({body.guns[static_cast<size_t>(anchor.yawSeat)].yaw, 0, 0});
		m.at = carrier.yawPivot - m.turn.transform(carrier.yawPivot);
	}
	boneMount(body.object, anchor, m);
	return m;
}

void GameWorld::boneMount(uint32_t object, const SeatLayout::Anchor& anchor, SeatMount& m) const
{
	// The bone part: its bone's local matrix takes the place of the part's
	// placement (0x0063d470 -> slot 0xe8), so a point at rest under it is
	// taken into the part's frame and out by the bone's.
	anim::Matrix bone;
	if (!anchor.bone.empty() && partBone(object, anchor.bone, bone)) {
		physics::Mat3 posed;
		posed.rows[0] = {bone[0], bone[1], bone[2]};
		posed.rows[1] = {bone[4], bone[5], bone[6]};
		posed.rows[2] = {bone[8], bone[9], bone[10]};
		const physics::Vec3 boneAt {bone[12], bone[13], bone[14]};
		physics::Mat3 back; // the part's turn at rest, inverted (orthonormal: its transpose)
		back.rows[0] = {anchor.boneTurn.rows[0].x, anchor.boneTurn.rows[1].x, anchor.boneTurn.rows[2].x};
		back.rows[1] = {anchor.boneTurn.rows[0].y, anchor.boneTurn.rows[1].y, anchor.boneTurn.rows[2].y};
		back.rows[2] = {anchor.boneTurn.rows[0].z, anchor.boneTurn.rows[1].z, anchor.boneTurn.rows[2].z};
		const physics::Mat3 delta = back * posed;
		// v -> ((v - boneAt0) * back) * posed + boneAt, after the turret's.
		m.at = (m.at - anchor.boneAt);
		m.at = delta.transform(m.at) + boneAt;
		m.turn = m.turn * delta;
	}
}

bool GameWorld::seatAims(const Body& body, int seat) const
{
	const world::Object* object = m_objects.find(body.object);
	if (!object || !object->objectTemplate() || seat < 0) {
		return false;
	}
	const auto known = m_layouts.find(object->objectTemplate()->name());
	if (known == m_layouts.end() || static_cast<size_t>(seat) >= known->second.seats.size()) {
		return false;
	}
	const SeatLayout& layout = known->second.seats[static_cast<size_t>(seat)];
	if (layout.yawBundle.empty() && layout.pitchBundle.empty()) {
		return false;
	}
	return seat != 0 || !body.vehicle || !body.vehicle->flies();
}

bool GameWorld::seatTurnsGun(uint32_t vehicle, int seat) const
{
	for (const Body& body : m_bodies) {
		if (body.object == vehicle) {
			return seat >= 0 && static_cast<size_t>(seat) < body.guns.size() && body.guns[static_cast<size_t>(seat)].weapon
				&& seatAims(body, seat);
		}
	}
	return false;
}

bool GameWorld::vehicleStamina(uint32_t vehicle, float& stamina, bool& sprinting) const
{
	for (const Body& body : m_bodies) {
		if (body.object == vehicle && body.vehicle) {
			stamina = body.vehicle->sprint().stamina();
			sprinting = body.vehicle->sprint().sprinting();
			return true;
		}
	}
	return false;
}

int GameWorld::takeSeatItemSelect(int player)
{
	Player* p = findPlayer(player);
	return p ? std::exchange(p->seatItemSelect, 0) : 0;
}

bool GameWorld::squadTooSmall(int player, const world::ObjectTemplate& weapon) const
{
	const Player* p = findPlayer(player);
	const auto it = weapon.settings().find("minimumSquadSizeForSelection");
	if (!p || p->squad == 0 || it == weapon.settings().end()) {
		return false;
	}
	const int needed = std::atoi(it->second.c_str()) - (p->ai ? 1 : 0);
	return needed > 0 && static_cast<int>(squadMembers(p->team, p->squad).size()) < needed;
}

int GameWorld::takeSquadSizeRefused(int player)
{
	Player* p = findPlayer(player);
	return p ? std::exchange(p->squadSizeRefused, 0) : 0;
}

bool GameWorld::squadLeaderOnly(int player, const world::ObjectTemplate& weapon) const
{
	const Player* p = findPlayer(player);
	return p && !mayUseWeapon(*p, weapon.name(), true, false);
}

int GameWorld::takeSquadLeaderRefused(int player)
{
	Player* p = findPlayer(player);
	return p ? std::exchange(p->squadLeaderRefused, 0) : 0;
}

std::pair<int, int> GameWorld::squadSizeFor(int player, const world::ObjectTemplate& weapon) const
{
	const Player* p = findPlayer(player);
	if (!p) {
		return {0, 0};
	}
	const int members = p->squad == 0 ? 0 : static_cast<int>(squadMembers(p->team, p->squad).size());
	const auto it = weapon.settings().find("minimumSquadSizeForSelection");
	const int needed = it == weapon.settings().end() ? 0 : std::max(0, std::atoi(it->second.c_str()) - (p->ai ? 1 : 0));
	return {members, needed};
}

// 0x0079c290 (the item selection's fill): each kit weapon's +8 is its slot
// 0x170 (0x005c1150: selectable, its ammo, the squad's size 0x188); then
// with a WeaponHud component (template slot 0x5c, 0xc4ef) and the local
// player (the object manager's slot 0x30) not a squad leader (slot 0x150)
// or in no squad (slot 0x120), it is instead whether the game logic's
// slot 0x2c4 (0x004d68d0 with 3) finds it no squad leader's item. Dimmed
// (alpha 0.4, 0x3ecccccd) when false.
std::vector<int> GameWorld::dimmedItems(int player) const
{
	std::vector<int> dimmed;
	const Player* p = findPlayer(player);
	if (!p) {
		return dimmed;
	}
	for (const Player::Carried& item : p->carried) {
		const world::ObjectTemplate* t = m_templates.find(item.name);
		if (!t) {
			continue;
		}
		const FireArm* arm = p->inHand >= 0 && &p->carried[static_cast<size_t>(p->inHand)] == &item ? p->weapon.get()
																									 : item.weapon.get();
		bool usable = (!arm || arm->selectable() || arm->settings().explosives) && !squadTooSmall(p->id, *t);
		if (hasWeaponHud(*t) && (!p->squadLeader || p->squad == 0)) {
			usable = !squadLeaderItem(*p, item.name);
		}
		if (!usable) {
			dimmed.push_back(item.slot);
		}
	}
	return dimmed;
}

bool GameWorld::hasWeaponHud(const world::ObjectTemplate& weapon)
{
	const auto& components = weapon.components();
	return std::any_of(components.begin(), components.end(), [](const std::string& c) { return sameName(c, "WeaponHud"); })
		|| std::any_of(weapon.settings().begin(), weapon.settings().end(),
			[](const auto& s) { return s.first.size() > 10 && sameName(s.first.substr(0, 10), "weaponHud."); });
}

bool GameWorld::gunFrame(uint32_t vehicle, int seat, physics::Vec3& origin, physics::Mat3& hull) const
{
	for (const Body& body : m_bodies) {
		if (body.object != vehicle || seat < 0 || static_cast<size_t>(seat) >= body.guns.size()
			|| !body.guns[static_cast<size_t>(seat)].weapon) {
			continue;
		}
		const world::Object* object = m_objects.find(vehicle);
		const auto known = object ? m_layouts.find(object->objectTemplate()->name()) : m_layouts.end();
		if (known == m_layouts.end() || static_cast<size_t>(seat) >= known->second.seats.size()) {
			return false;
		}
		const Body::Gun& gun = body.guns[static_cast<size_t>(seat)];
		const SeatLayout& layout = known->second.seats[static_cast<size_t>(seat)];
		const SeatWeapon& weapon = gun.active[0] >= 0 && static_cast<size_t>(gun.active[0]) < layout.weapons.size()
			? layout.weapons[static_cast<size_t>(gun.active[0])]
			: static_cast<const SeatWeapon&>(layout);
		int barrel = gun.barrel;
		const SeatMount mount = seatMount(body, known->second, layout.gunAnchor);
		origin = body.body.position
			+ body.body.rotation.transform(mount.place(seatGunOrigin(layout, weapon, gun.yaw, gun.pitch, barrel)));
		hull = mount.turn * body.body.rotation;
		return true;
	}
	return false;
}

const GameWorld::SeatLayout::SeatCamera* GameWorld::fireCamera(const SeatLayout& seat, const SeatWeapon& weapon)
{
	for (const SeatLayout::SeatCamera& camera : seat.cameras) {
		if (weapon.startCameraId >= 0 && camera.id == weapon.startCameraId) {
			return &camera;
		}
	}
	return seat.cameras.empty() ? nullptr : &seat.cameras.front();
}

// Compose the same authored placement and live bone/bundle pose used by
// the camera and by LevelRenderer::posedLocal.
GameWorld::SeatMount GameWorld::posedSeatChild(uint32_t object, int seat, const SeatMount& parent,
	const world::ChildTemplate& child, bool remote) const
{
	anim::Matrix bone;
	if (partBone(object, child.name, bone)) {
		const physics::Mat3 turn {{physics::Vec3 {bone[0], bone[1], bone[2]}, physics::Vec3 {bone[4], bone[5], bone[6]},
			physics::Vec3 {bone[8], bone[9], bone[10]}}};
		return {turn * parent.turn, parent.place({bone[12], bone[13], bone[14]})};
	}
	const physics::Mat3 turn = physics::Mat3::fromYawPitchRoll({child.rotation.x, child.rotation.y, child.rotation.z});
	SeatMount frame {turn * parent.turn, parent.place({child.position.x, child.position.y, child.position.z})};
	world::Vec3 offset, rotation;
	if (remote ? remotePartPose(object, child.name, offset, rotation) : partPose(object, child.name, offset, rotation, seat)) {
		frame.at = frame.place({offset.x, offset.y, offset.z});
		frame.turn = physics::Mat3::fromYawPitchRoll({rotation.x, rotation.y, rotation.z}) * frame.turn;
	}
	return frame;
}

std::optional<GameWorld::SeatMount> GameWorld::seatFirearmFrame(const world::Object& vehicle, int seat, const SeatMount& hull,
	const SeatWeapon& weapon, bool remote) const
{
	const world::ObjectTemplate* part = vehicle.objectTemplate();
	SeatMount frame = hull;
	for (size_t index : weapon.weaponPath) {
		if (index >= part->children().size()) return std::nullopt;
		const auto& child = part->children()[index];
		part = m_templates.find(child.name);
		if (!part) return std::nullopt;
		frame = posedSeatChild(vehicle.id(), seat, frame, child, remote);
	}
	if (!sameName(part->name(), weapon.weapon)) return std::nullopt;
	return frame;
}

std::optional<GameWorld::SeatMount> GameWorld::seatWeaponFrame(const world::Object& vehicle, int seat, const SeatMount& hull,
	const SeatWeapon& weapon, int& barrel, bool remote) const
{
	auto frame = seatFirearmFrame(vehicle, seat, hull, weapon, remote);
	if (!frame) return std::nullopt;

	if (!weapon.barrels.empty()) {
		const size_t chosen = barrel >= 0 && static_cast<size_t>(barrel) < weapon.barrels.size() ? static_cast<size_t>(barrel) : 0;
		const size_t index = weapon.barrels[chosen].childIndex;
		const auto* part = m_templates.find(weapon.weapon);
		if (!part || index >= part->children().size()) return std::nullopt;
		frame = posedSeatChild(vehicle.id(), seat, *frame, part->children()[index], remote);
		barrel = static_cast<int>(chosen + 1);
	}
	return frame;
}

bool GameWorld::seatCameraFrame(const Body& body, int seat, int cameraId, physics::Vec3& at, physics::Mat3& turn)
{
	const world::Object* vehicle = m_objects.find(body.object);
	if (!vehicle || !vehicle->objectTemplate()) {
		return false;
	}
	const VehicleLayout& layout = vehicleLayout(*vehicle->objectTemplate());
	const auto frame = seatCameraFrame(*vehicle, layout, seat, cameraId, {body.body.rotation, body.body.position}, false);
	if (!frame) return false;
	at = frame->at;
	turn = frame->turn;
	return true;
}

std::optional<GameWorld::SeatMount> GameWorld::seatCameraFrame(const world::Object& vehicle, const VehicleLayout& layout,
	int seat, int cameraId, const SeatMount& hull, bool remote) const
{
	if (seat < 0 || static_cast<size_t>(seat) >= layout.seats.size()) {
		return std::nullopt;
	}
	const auto isSeat = [&](const std::string& name) {
		return std::any_of(layout.seats.begin(), layout.seats.end(), [&](const SeatLayout& s) { return sameName(s.name, name); });
	};
	const std::string& seatName = layout.seats[static_cast<size_t>(seat)].name;
	SeatMount found, first;
	bool ok = false, haveFirst = false;
	std::function<void(const world::ObjectTemplate&, const SeatMount&, bool, int)> walk = [&](const world::ObjectTemplate& t,
																						 const SeatMount& parent, bool inSeat, int depth) {
		if (ok || depth > 10) {
			return;
		}
		for (const world::ChildTemplate& child : t.children()) {
			const world::ObjectTemplate* c = m_templates.find(child.name);
			if (!c) {
				continue;
			}
			const SeatMount m = posedSeatChild(vehicle.id(), inSeat ? seat : -1, parent, child, remote);
			const bool aSeat = isSeat(c->name());
			if (inSeat && aSeat) {
				continue; // another seat's cameras
			}
			if (inSeat && c->typeName() == "Camera") {
				if (!haveFirst) {
					first = m;
					haveFirst = true;
				}
				if (static_cast<int>(number(*c, "CameraId", 0)) == cameraId) {
					found = m;
					ok = true;
					return;
				}
				continue;
			}
			walk(*c, m, inSeat || (aSeat && sameName(c->name(), seatName)), depth + 1);
			if (ok) {
				return;
			}
		}
	};
	const world::ObjectTemplate& root = *vehicle.objectTemplate();
	walk(root, hull, sameName(root.name(), seatName), 0);
	if (!ok && !haveFirst) {
		return std::nullopt;
	}
	return ok ? found : first;
}

physics::Vec3 GameWorld::seatGunOrigin(const SeatLayout& seat, const SeatWeapon& weapon, float gunYaw, float gunPitch, int& barrel)
{
	physics::Vec3 from = weapon.weaponPosition;
	if (const SeatLayout::SeatCamera* camera = weapon.fireInCameraDof ? fireCamera(seat, weapon) : nullptr) {
		from = camera->at;
	} else if (!weapon.barrels.empty()) {
		if (barrel < 0 || static_cast<size_t>(barrel) >= weapon.barrels.size()) {
			barrel = 0;
		}
		from = weapon.barrels[static_cast<size_t>(barrel)].restAt;
		++barrel;
	}
	const float yaw = (seat.frameYaw + gunYaw) * 3.14159265f / 180.0f;
	const float pitch = gunPitch * 3.14159265f / 180.0f; // the bundle's turn of the rest offset
	const float aim = (gunPitch + seat.restPitch) * 3.14159265f / 180.0f; // the barrel's
	const physics::Vec3 forward {std::sin(yaw) * std::cos(aim), std::sin(aim), std::cos(yaw) * std::cos(aim)};
	const physics::Vec3 right {std::cos(yaw), 0, -std::sin(yaw)};
	const physics::Vec3 up {-std::sin(yaw) * std::sin(aim), std::cos(aim), -std::cos(yaw) * std::sin(aim)};
	if (!seat.yawBundle.empty() && physics::lengthSquared(from - seat.yawPivot) > 1e-8f) {
		// The rest offset from the pivot, turned by the aim's yaw about the
		// vertical and its pitch about the turned right.
		const physics::Vec3 d = from - seat.yawPivot;
		const float turnBy = gunYaw * 3.14159265f / 180.0f;
		const physics::Vec3 yawed {d.x * std::cos(turnBy) + d.z * std::sin(turnBy), d.y,
			-d.x * std::sin(turnBy) + d.z * std::cos(turnBy)};
		const float c = std::cos(pitch), s = std::sin(pitch);
		const float along = physics::dot(yawed, physics::Vec3 {std::sin(yaw), 0, std::cos(yaw)});
		const float side = physics::dot(yawed, right);
		from = seat.yawPivot + right * side
			+ physics::Vec3 {std::sin(yaw), 0, std::cos(yaw)} * (along * c - yawed.y * s)
			+ physics::Vec3 {0, 1, 0} * (along * s + yawed.y * c);
	}
	if (weapon.hasStartPosition) {
		return from + right * weapon.startPosition.x + up * weapon.startPosition.y + forward * weapon.startPosition.z;
	}
	return from + forward * 1.0f;
}

GameWorld::WeaponSoundEvent* GameWorld::weaponSound(WeaponSoundEvent::Kind kind, const Player& player,
	uint32_t object, const std::string& weapon, const physics::Vec3& position, int fireMode)
{
	if (weapon.empty()) {
		return nullptr;
	}
	m_weaponSounds.push_back({kind, player.id, object, weapon, position, fireMode});
	if (player.id < 0) {
		m_weaponSounds.back().gun = player.seat;
	}
	if (m_weaponSounds.size() > 256) {
		m_weaponSounds.erase(m_weaponSounds.begin(), m_weaponSounds.end() - 256);
	}
	return &m_weaponSounds.back();
}

void GameWorld::enablePhysics(const io::FileManager& files, physics::CollisionTemplateManager& collisionTemplates,
	physics::Ground ground, const physics::MaterialManager* materials)
{
	m_materials = materials;
	m_files = &files;
	m_collisionTemplates = &collisionTemplates;
	m_ground = std::move(ground);
	if (m_hasWater && !m_ground.waterLevel) {
		m_ground.waterLevel = [this](float, float) { return m_waterLevel; };
	}
}

// The template setup that creates physics nodes (0x005f6ba0): mobile mesh
// physics gets a PhysicsNode.Basic with the template's mass, centre of mass,
// inertia and gravity modifiers.
namespace {

int engineTypeOf(const std::string& text)
{
	// The c_ET constants (symbols/BF2142.exe.constants.csv), or a number.
	static const std::pair<const char*, int> kTypes[] = {{"c_etcar", 2}, {"c_ethelicopter", 33}, {"c_etnewcar", 66},
		{"c_etnewcar2", 194}, {"c_etnewtank", 70}, {"c_etplane", 1}, {"c_etrocket", 17}, {"c_etship", 9},
		{"c_ettank", 6}, {"c_ettorpedo", 25}};
	std::string l = text;
	std::transform(l.begin(), l.end(), l.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
	for (const auto& [name, value] : kTypes) {
		if (l == name) {
			return value;
		}
	}
	return std::atoi(text.c_str());
}

// 0x006b6c50 -> 0x005c63b0: the first Engine (ObjectTemplate class 0x9476)
// of the tree, checking a node, then its next siblings, then its first
// child's chain: a template's children are all checked before any of
// theirs. Its engineType (template +0x6e8 through slot 0x1a8), or -1.
int firstEngineIn(const world::ObjectTemplateManager& templates, const std::vector<world::ChildTemplate>& list, size_t i,
	int depth)
{
	if (i >= list.size() || depth > 8) {
		return -1;
	}
	const world::ObjectTemplate* t = templates.find(list[i].name);
	if (t && t->typeName() == "Engine") {
		const auto type = t->settings().find("engineType");
		return type == t->settings().end() ? 0 : engineTypeOf(type->second);
	}
	if (const int found = firstEngineIn(templates, list, i + 1, depth); found >= 0) {
		return found;
	}
	return t ? firstEngineIn(templates, t->children(), 0, depth + 1) : -1;
}

// A collision mesh instance's radius (slot 0x74, 0x006dedb0 on the
// instance's geometry, +0xc): its first sub-geometry with a LOD, that
// one's LOD of the lowest collision type, its radius (+0xc0, the box's
// farthest corner). The instance's state (+0x14) is not read: the wreck's
// sub-geometry doesn't change it.
float meshRadius(const physics::CollisionMeshFile& mesh, size_t geometry = 0)
{
	if (geometry >= mesh.geometries.size()) {
		return 0;
	}
	for (const physics::CollisionSubGeometry& part : mesh.geometries[geometry].subGeometries) {
		for (uint32_t type = 0; type < part.lods.size(); ++type) {
			if (const physics::CollisionLod* lod = physics::collisionLodFor(mesh, part, type)) {
				return physics::boxRadius(lod->boundsMin, lod->boundsMax);
			}
		}
	}
	return 0;
}

// A collision mesh instance's box (slot 0x78, 0x006deeb0 on its
// geometry: every sub-geometry's LODs' boxes together); false without one.
bool meshBox(const physics::CollisionMeshFile& mesh, size_t geometry, physics::Vec3& low, physics::Vec3& high)
{
	bool found = false;
	if (geometry < mesh.geometries.size()) {
		for (const physics::CollisionSubGeometry& part : mesh.geometries[geometry].subGeometries) {
			for (const physics::CollisionLod& lod : part.lods) {
				const physics::Vec3 a {lod.boundsMin[0], lod.boundsMin[1], lod.boundsMin[2]};
				const physics::Vec3 b {lod.boundsMax[0], lod.boundsMax[1], lod.boundsMax[2]};
				low = found ? physics::Vec3 {std::min(low.x, a.x), std::min(low.y, a.y), std::min(low.z, a.z)} : a;
				high = found ? physics::Vec3 {std::max(high.x, b.x), std::max(high.y, b.y), std::max(high.z, b.z)} : b;
				found = true;
			}
		}
	}
	return found;
}

// The width across x of a collision mesh's box (slot 0x78, 0x006deeb0).
float meshWidth(const physics::CollisionMeshFile& mesh)
{
	physics::Vec3 low, high;
	return meshBox(mesh, 0, low, high) && high.x > low.x ? high.x - low.x : 0.0f;
}

// Whether a child of the tree is of `type` (0x005c63b0's search: a
// template's children before any of theirs).
bool childOfType(const world::ObjectTemplateManager& templates, const world::ObjectTemplate& t, const char* type, int depth)
{
	if (depth > 8) {
		return false;
	}
	for (const world::ChildTemplate& child : t.children()) {
		const world::ObjectTemplate* ct = templates.find(child.name);
		if (ct && ct->typeName() == type) {
			return true;
		}
	}
	for (const world::ChildTemplate& child : t.children()) {
		const world::ObjectTemplate* ct = templates.find(child.name);
		if (ct && childOfType(templates, *ct, type, depth + 1)) {
			return true;
		}
	}
	return false;
}

// The object's box at rest (slot 0x98(0), 0x006f7050): its mesh
// instance's (0x006deeb0) and each child's, by the child's offset and
// rotation (slot 0xe4); a child's instance is the root's mesh's geometry
// its collisionPart names (0x0063ccc0, the collision manager's slot 0x28).
bool objectBoxOf(const world::ObjectTemplateManager& templates, const world::ObjectTemplate& t,
	const physics::CollisionMeshFile& mesh, int geometry, physics::Vec3& low, physics::Vec3& high, int depth)
{
	bool found = geometry >= 0 && meshBox(mesh, static_cast<size_t>(geometry), low, high);
	if (depth > 8) {
		return found;
	}
	for (const world::ChildTemplate& child : t.children()) {
		const world::ObjectTemplate* ct = templates.find(child.name);
		if (!ct) {
			continue;
		}
		physics::Vec3 a, b;
		if (!objectBoxOf(templates, *ct, mesh, static_cast<int>(number(*ct, "collisionPart", -1)), a, b, depth + 1)) {
			continue;
		}
		const physics::Mat3 turn = physics::Mat3::fromYawPitchRoll({child.rotation.x, child.rotation.y, child.rotation.z});
		const physics::Vec3 offset {child.position.x, child.position.y, child.position.z};
		for (int corner = 0; corner < 8; ++corner) {
			const physics::Vec3 c = turn.transform({corner & 1 ? b.x : a.x, corner & 2 ? b.y : a.y, corner & 4 ? b.z : a.z})
				+ offset;
			low = found ? physics::Vec3 {std::min(low.x, c.x), std::min(low.y, c.y), std::min(low.z, c.z)} : c;
			high = found ? physics::Vec3 {std::max(high.x, c.x), std::max(high.y, c.y), std::max(high.z, c.z)} : c;
			found = true;
		}
	}
	return found;
}

// An object's radius (slot 0x90, 0x006f6b90): its mesh instance's (above)
// plus its slot 0x94 or, when farther, a child's: the length of its offset
// (slot 0xdc) plus the child's own radius, for children with a radius. A
// child's instance is the root's mesh's geometry its collisionPart names
// (0x0063ccc0); the rewrite builds the tree from the templates. Slot 0x94
// is 0 (0x005b6b80) but for a PlayerControlObject (0x005c6be0): its
// template's boundingRadiusModifierWhenOccupied (+0x48c, 0 by default),
// whether or not anyone sits in it (the bipods' 2).
float objectRadiusOf(const world::ObjectTemplateManager& templates, const world::ObjectTemplate& t,
	const physics::CollisionMeshFile& mesh, int geometry, int depth)
{
	float result = geometry >= 0 ? meshRadius(mesh, static_cast<size_t>(geometry)) : 0.0f;
	if (sameName(t.typeName(), "PlayerControlObject")) {
		result += number(t, "boundingRadiusModifierWhenOccupied", 0);
	}
	if (depth > 8) {
		return result;
	}
	for (const world::ChildTemplate& child : t.children()) {
		const world::ObjectTemplate* ct = templates.find(child.name);
		if (!ct) {
			continue;
		}
		const int part = static_cast<int>(number(*ct, "collisionPart", -1));
		const float own = objectRadiusOf(templates, *ct, mesh, part, depth + 1);
		if (own > 0) {
			const float offset = std::sqrt(child.position.x * child.position.x + child.position.y * child.position.y
				+ child.position.z * child.position.z);
			result = std::max(result, offset + own);
		}
	}
	return result;
}

} // namespace

float GameWorld::templateRadius(const world::ObjectTemplate& root) const
{
	if (const auto found = m_templateRadii.find(&root); found != m_templateRadii.end()) {
		return found->second;
	}
	const auto ownMesh = [&](const world::ObjectTemplate& t) -> const physics::CollisionMeshFile* {
		auto name = t.settings().find("collisionMesh");
		if (name == t.settings().end()) {
			name = t.settings().find("setCollisionMesh");
		}
		return name == t.settings().end() || !m_collisionTemplates || !m_files ? nullptr
			: m_collisionTemplates->mesh(name->second, *m_files);
	};
	// objectRadiusOf's walk, but each child object with a collision component of
	// its own (+0x4c) is measured by it: a Titan AA gun's control station.
	const auto radius = [&](const auto& self, const world::ObjectTemplate& t, const physics::CollisionMeshFile* mesh,
							int part, int depth) -> float {
		if (const physics::CollisionMeshFile* own = ownMesh(t)) {
			mesh = own;
			part = 0;
		}
		float result = mesh && part >= 0 ? meshRadius(*mesh, static_cast<size_t>(part)) : 0.0f;
		if (sameName(t.typeName(), "PlayerControlObject")) {
			result += number(t, "boundingRadiusModifierWhenOccupied", 0);
		}
		if (depth > 8) {
			return result;
		}
		for (const world::ChildTemplate& child : t.children()) {
			const world::ObjectTemplate* ct = m_templates.find(child.name);
			if (!ct) {
				continue;
			}
			const float own = self(self, *ct, mesh, static_cast<int>(number(*ct, "collisionPart", -1)), depth + 1);
			if (own > 0) {
				const float offset = std::sqrt(child.position.x * child.position.x + child.position.y * child.position.y
					+ child.position.z * child.position.z);
				result = std::max(result, offset + own);
			}
		}
		return result;
	};
	return m_templateRadii[&root] = radius(radius, root, nullptr, -1, 0);
}

int GameWorld::firstEngineType(const world::ObjectTemplate& root) const
{
	if (const auto found = m_engineTypes.find(&root); found != m_engineTypes.end()) {
		return found->second;
	}
	int type = -1;
	if (root.typeName() == "Engine") {
		const auto setting = root.settings().find("engineType");
		type = setting == root.settings().end() ? 0 : engineTypeOf(setting->second);
	} else {
		type = firstEngineIn(m_templates, root.children(), 0, 0);
	}
	m_engineTypes[&root] = type;
	return type;
}

// The LODs of a body's root instance at sub-geometry `state` (0x006e5d70's
// +0x14, which every per-LOD query goes through, slots 10-28): the vehicle
// LOD's points and their materials, its edges, box and radius (the ground
// pass 0x006b9260 reads them through the instance each tick, slot
// 0x3c(1)), its faces, and the soldier LOD's faces and box. A wreck's
// sub-geometry (0x006539f0 -> 0x006e5df0) has the shipped vehicles'
// vehicle LOD of the wreck's shape and no soldier LOD.
bool GameWorld::setBodyLods(Body& body, const physics::CollisionMeshFile& mesh, const std::vector<uint32_t>& materials,
	size_t state)
{
	std::vector<physics::Vec3> points;
	std::vector<uint32_t> pointMaterials;
	std::vector<std::array<uint16_t, 2>> edges;
	physics::Vec3 low {1e9f, 1e9f, 1e9f}, high {-1e9f, -1e9f, -1e9f};
	body.hasSoldierBox = false;
	for (const auto& part : physics::collisionParts(mesh, 0, state)) {
		// The soldier LOD's box over the parts (slot 0x54(2)).
		if (const physics::CollisionLod* soldier = physics::collisionLodFor(mesh, part, 2)) {
			const physics::Vec3 lo {soldier->boundsMin[0], soldier->boundsMin[1], soldier->boundsMin[2]};
			const physics::Vec3 hi {soldier->boundsMax[0], soldier->boundsMax[1], soldier->boundsMax[2]};
			if (!body.hasSoldierBox) {
				body.soldierBoxMin = lo;
				body.soldierBoxMax = hi;
				body.hasSoldierBox = true;
			} else {
				body.soldierBoxMin = {std::min(body.soldierBoxMin.x, lo.x), std::min(body.soldierBoxMin.y, lo.y),
					std::min(body.soldierBoxMin.z, lo.z)};
				body.soldierBoxMax = {std::max(body.soldierBoxMax.x, hi.x), std::max(body.soldierBoxMax.y, hi.y),
					std::max(body.soldierBoxMax.z, hi.z)};
			}
		}
		const physics::CollisionLod* found = physics::collisionLodFor(mesh, part, 1);
		if (!found) {
			continue;
		}
		const physics::CollisionLod& lod = *found;
		const size_t base = points.size();
		for (size_t i = 0; i < lod.vertices.size(); ++i) {
			const uint16_t index = i < lod.vertexMaterials.size() ? lod.vertexMaterials[i] : 0;
			pointMaterials.push_back(index < materials.size() ? materials[index] : index);
		}
		for (const auto& v : lod.vertices) {
			points.push_back({v[0], v[1], v[2]});
		}
		// The edge list (0x006e1430): a face whose normal (degenerate:
		// up) has |y| <= cos 30 degrees (*0x00a85178) gives its edges
		// v0-v1, v1-v2, v2-v0.
		for (const physics::CollisionFace& face : lod.faces) {
			const auto& v = lod.vertices;
			if (face.vertices[0] >= v.size() || face.vertices[1] >= v.size() || face.vertices[2] >= v.size()) {
				continue;
			}
			const physics::Vec3 p0 {v[face.vertices[0]][0], v[face.vertices[0]][1], v[face.vertices[0]][2]};
			const physics::Vec3 a = physics::Vec3 {v[face.vertices[1]][0], v[face.vertices[1]][1], v[face.vertices[1]][2]} - p0;
			const physics::Vec3 b = physics::Vec3 {v[face.vertices[2]][0], v[face.vertices[2]][1], v[face.vertices[2]][2]} - p0;
			float ny = 1;
			if (physics::lengthSquared(a) > 1e-8f && physics::lengthSquared(b) > 1e-8f) {
				const physics::Vec3 n = physics::cross(a, b);
				const float l = std::sqrt(physics::lengthSquared(n));
				ny = l > 0 ? n.y / l : 0;
			}
			if (std::fabs(ny) > 0.866f) { // 0x3f5db22d
				continue;
			}
			for (int k = 0; k < 3; ++k) {
				edges.push_back({static_cast<uint16_t>(base + face.vertices[k]),
					static_cast<uint16_t>(base + face.vertices[(k + 1) % 3])});
			}
		}
		low = {std::min(low.x, lod.boundsMin[0]), std::min(low.y, lod.boundsMin[1]), std::min(low.z, lod.boundsMin[2])};
		high = {std::max(high.x, lod.boundsMax[0]), std::max(high.y, lod.boundsMax[1]), std::max(high.z, lod.boundsMax[2])};
	}
	if (points.empty()) {
		return false;
	}
	body.points = std::move(points);
	body.pointMaterials = std::move(pointMaterials);
	body.edges = std::move(edges);
	body.boxMin = low;
	body.boxMax = high;
	// For the mobile mesh physics (MeshCollision.cpp): slot 0x50's radius of the LOD.
	body.radius = physics::boxRadius({low.x, low.y, low.z}, {high.x, high.y, high.z});
	body.vehicleMesh = std::make_shared<physics::CollisionWorld>();
	body.vehicleMesh->addMesh(mesh, physics::CollisionUser::Vehicle, {}, {}, body.object, materials, 0, state);
	body.soldierMesh = std::make_shared<physics::CollisionWorld>();
	body.soldierMesh->addMesh(mesh, physics::CollisionUser::Soldier, {}, {}, body.object, materials, 0, state);
	body.meshState = state;
	return true;
}

// A body for a mobile mesh object of template `t` (physicsType Mesh with
// hasMobilePhysics and a collision mesh): its vehicle LOD's points, edges
// and box, the meshes the other tests use, its rigid body at `position`
// and `rotation`, and its engines and wheels. False for a template without
// one.
bool GameWorld::buildBody(const world::ObjectTemplate& tRef, uint32_t id, const physics::Vec3& position,
	const physics::Mat3& rotation, Body& body)
{
	const world::ObjectTemplate* t = &tRef;
	const auto meshName = t->settings().find("collisionMesh");
	const physics::CollisionMeshFile* mesh = meshName == t->settings().end()
		? nullptr
		: m_collisionTemplates->mesh(meshName->second, *m_files);
	if (!mesh || mesh->geometries.empty()) {
		return false;
	}
	// LOD 1 is the vehicles' (0 projectiles', 2 soldiers').
	body.object = id;
	const std::vector<uint32_t> materials = materialMap(*t);
	bool typeFour = false;
	for (const auto& part : physics::collisionParts(*mesh, 0)) {
		typeFour = typeFour || physics::collisionLodFor(*mesh, part, 4) != nullptr;
	}
	if (!setBodyLods(body, *mesh, materials, 0)) {
		return false;
	}
	const physics::Vec3 low = body.boxMin, high = body.boxMax;
	body.helicopterEngine = firstEngineType(*t) == 33;
	body.objectRadius = objectRadiusOf(m_templates, *t, *mesh, 0, 0);
	// A template with MechLegs keeps its object's box bottom
	// (0x005cd4f0: the PlayerControlObject template's +0x4c4 from slot
	// 0x98(0)'s min y) for the spawn spot's probes (0x006f28e0).
	if (sameName(t->typeName(), "PlayerControlObject") && childOfType(m_templates, *t, "MechLegs", 0)) {
		physics::Vec3 low, high;
		if (objectBoxOf(m_templates, *t, *mesh, 0, low, high, 0)) {
			m_legsBottom[t] = low.y;
		}
	}
	body.boxWidth = meshWidth(*mesh);
	body.mass = number(*t, "mass", 1); // the template's +0x94 (1: 0x005f... ctor)
	body.majorActor = flag(*t, "isMajorActor", false);
	// Parachute derives from PlayerControlObject in retail (including drop pods).
	body.controlObject = sameName(t->typeName(), "PlayerControlObject") || sameName(t->typeName(), "Parachute");
	body.commanderCrate = sameName(t->typeName(), "SupplyObject") && sameName(t->name(), "supply_crate");
	body.particle = sameName(t->typeName(), "Particle");
	body.uav = sameName(t->typeName(), "UAVVehicle");
	body.material = static_cast<uint32_t>(integer(*t, "material", 0));
	body.collisionGroups = static_cast<uint32_t>(integer(*t, "collisionGroups", 0));
	// otherCollisionLod (+0xec, -1 by default: 1; MeshCollision.cpp).
	body.otherCollisionLod = static_cast<int>(integer(*t, "otherCollisionLod", -1));
	if (body.otherCollisionLod < 0 || body.otherCollisionLod > 2) {
		body.otherCollisionLod = 1;
	}
	body.meshFile = mesh;
	body.meshMaterials = materials;
	body.handleCollisionSpeed = number(*t, "handleCollisionSpeed", 1);
	body.drag = number(*t, "drag", 0);
	body.dragModifier = vectorOf(*t, "dragModifier", {1, 1, 1});
	body.floaterMod = number(*t, "floaterMod", 1);
	body.trunkRadius = std::max(0.0f, number(*t, "treeCollisionDiameter", 0) * 0.5f);
	body.trunkFromTypeFour = typeFour;
	if (typeFour || body.trunkRadius > 0) {
		body.trunk = std::const_pointer_cast<MeshShape>(meshShape(*mesh, materials))->trunk;
	}
	body.projectileMesh = std::make_shared<physics::CollisionWorld>();
	body.projectileMesh->addMesh(*mesh, physics::CollisionUser::Projectile, {}, {}, id, materialMap(*t));
	buildCollisionParts(body, *t, *mesh); // the collisionPart children's (0x0063ccc0)
	// Soldiers push a small projectile (0x006c3890: class 0x9539, the
	// soldier LOD's radius, slot 0x50(2) -> 0x006de7d0, under 0.6 m).
	if (sameName(t->typeName(), "GenericProjectile")) {
		const physics::CollisionSubGeometry* part = physics::collisionPart(*mesh, 0);
		const physics::CollisionLod* lod = part ? physics::collisionLodFor(*mesh, *part, 2) : nullptr;
		body.pushedBySoldiers = lod && physics::boxRadius(lod->boundsMin, lod->boundsMax) < 0.6f;
	}
	const auto vector = [t](const char* name, physics::Vec3 fallback) {
		const auto it = t->settings().find(name);
		if (it != t->settings().end()) {
			std::sscanf(it->second.c_str(), "%f/%f/%f", &fallback.x, &fallback.y, &fallback.z);
		}
		return fallback;
	};
	physics::RigidBody& rigid = body.body;
	rigid.position = position;
	rigid.rotation = rotation;
	rigid.setBounds(high - low);
	rigid.centerOfMass = vector("centerOfMassOffset", {});
	rigid.inertiaModifier = vector("inertiaModifier", {1, 1, 1});
	rigid.gravityModifier = number(*t, "gravityModifier", 1);
	body.vehicle = Vehicle::fromTemplate(*t, m_templates, mesh);
	if (body.vehicle) {
		body.vehicle->setObjectRadius(body.objectRadius); // rotationalForce's arm (0x0062ac00)
		if (!body.vehicle->gears().empty()) {
			// The gear's scene ray (0x00650120 -> 0x00a85220 slot 0x68): roofs and decks count.
			body.vehicle->setObjectRay([this, self = id](const physics::Vec3& from, const physics::Vec3& to,
											float& fraction) {
				uint32_t hit = 0;
				return objectRayHit(from, to, self, fraction, hit);
			});
		}
	} else if (!(sameName(t->typeName(), "Parachute") && number(*t, "isPod", 0) != 0)) {
		// The parachutes' Wing and ForceObjects on the mobile root's node
		// (a drop pod's ForceObjects are stepPods'). Parachutes.cpp.
		body.canopy = Vehicle::fromTemplate(*t, m_templates, mesh, Vehicle::Accept::Flight);
		if (body.canopy) {
			body.canopy->setObjectRadius(body.objectRadius);
		}
	}
	// A vehicle placed with its box's bottom under the terrain (the
	// shipped spawners stand on the ground and spawn at their spot,
	// 0x005aeb80) is lifted onto it, as the spawn spot's test drops it
	// (dropSpawnSpot). A deviation: the original spawns it sunk and its
	// responses come out of the ground without the rewrite's kick (the
	// whole push out in a tick, the springs' rate after it) that wrecked
	// the gunships and APCs on their pads.
	if (body.vehicle && m_ground.height) {
		const float up = rigid.rotation.rows[1].y;
		const float ground = m_ground.height(rigid.position.x, rigid.position.z);
		if (up > 0 && rigid.position.y + up * low.y < ground) {
			rigid.position.y = ground - up * low.y;
		}
	}
	if (body.vehicle) {
		// Each wheel's part radius: its geometry's vehicle LOD's (slot 0x50),
		// and its material (its first face's, through mapMaterial). The
		// wheel's probes on objects take their vertex's own material
		// (0x006bb050: slot 0x44(1, i) of the part's mesh, through
		// mapMaterial), as the hull's vertices do: the FAVs' Rubber 4550,
		// whose cells against the decks' and the terrain's materials have
		// damageMod 0.
		const auto& wheels = body.vehicle->wheels();
		const auto mapped = [materials](uint32_t index) { return index < materials.size() ? materials[index] : index; };
		body.vehicle->setTyreFriction([this, mapped](uint32_t own, uint32_t ground) {
			return m_materials ? m_materials->friction(mapped(own), ground) : 0.8f;
		});
		for (size_t w = 0; w < wheels.size(); ++w) {
			const Vehicle::Wheel& wheel = wheels[w];
			float radius = std::fabs(wheel.radius);
			std::array<uint32_t, 3> pointMaterials {body.material, body.material, body.material};
			if (wheel.collisionPart >= 0 && static_cast<size_t>(wheel.collisionPart) < mesh->geometries.size()) {
				for (const auto& part : physics::collisionParts(*mesh, static_cast<size_t>(wheel.collisionPart))) {
					if (const physics::CollisionLod* lod = physics::collisionLodFor(*mesh, part, 1)) {
						radius = physics::boxRadius(lod->boundsMin, lod->boundsMax);
						if (!lod->faces.empty()) {
							body.vehicle->setWheelMaterial(w, mapped(lod->faces.front().material));
						}
						for (size_t i = 0; i < pointMaterials.size() && i < lod->vertexMaterials.size(); ++i) {
							pointMaterials[i] = mapped(lod->vertexMaterials[i]);
						}
					}
				}
			}
			body.wheelRadii.push_back(radius);
			body.wheelMaterials.push_back(pointMaterials);
		}
	}
	return true;
}

void GameWorld::addBodies()
{
	std::vector<uint32_t> supplied;
	for (const auto& owned : m_objects.objects()) {
		world::Object& object = *owned;
		// A worn kit or held weapon follows its soldier and has no independent
		// collision. Do not mark it checked: a dropped kit must acquire its own body.
		if (wornKit(object.id()) || heldWeapon(object.id())) {
			continue;
		}
		const auto checked = std::lower_bound(m_checked.begin(), m_checked.end(), object.id());
		if (checked != m_checked.end() && *checked == object.id()) {
			continue;
		}
		m_checked.insert(checked, object.id());
		const auto launch = m_meshLaunches.extract(object.id());
		const world::ObjectTemplate* t = object.objectTemplate();
		if (t && !flag(*t, "hasMobilePhysics", false) && sameName(t->typeName(), "Bundle")) {
			supplied.push_back(object.id());
		}
		// Stationary guns and silos use a fixed body for their moving parts.
		const bool fixed = t && stationaryWithMovingParts(*t, object.id());
		if (t && !fixed && !flag(*t, "hasMobilePhysics", false) && sameName(t->typeName(), "PlayerControlObject")
			&& hasContinuousPart(*t)) {
			// Its bundles update on their own (0x00565a20); the root stays in the static world.
			if (auto spinner = Vehicle::fromTemplate(*t, m_templates, nullptr, Vehicle::Accept::Seats)) {
				m_spinners.push_back({object.id(), std::move(spinner)});
			}
			continue;
		}
		if (!t || (!flag(*t, "hasMobilePhysics", false) && !fixed)) {
			continue;
		}
		const auto type = t->settings().find("physicsType");
		if (type == t->settings().end() || (type->second != "Mesh" && type->second != "mesh" && type->second != "3")) {
			continue;
		}
		Body body {};
		if (!buildBody(*t, object.id(), {object.position().x, object.position().y, object.position().z},
				physics::Mat3::fromYawPitchRoll({object.rotation().x, object.rotation().y, object.rotation().z}), body)) {
			continue;
		}
		if (fixed) {
			body.fixed = true;
			body.body.position = {object.position().x, object.position().y, object.position().z}; // where it stands
			body.canopy.reset();
			if (!body.vehicle) {
				body.vehicle = Vehicle::fromTemplate(*t, m_templates, body.meshFile, Vehicle::Accept::Seats);
				if (body.vehicle) {
					body.vehicle->setObjectRadius(body.objectRadius);
				}
			}
		}
		// The node's start (0x005f6ba0, the template's +0xf1 flags): on the
		// server a mobile node is woken (slot 0x160) unless the template is
		// isSleeping (bit 0x1; 0x2 hasMobilePhysics, 0x4 hasCollisionPhysics, as
		// the saver 0x005f6e60 reads them),
		// which puts it to sleep (slot 0x150), as every
		// node starts on a client. Only the retail Titans set it: theirs
		// sleeps until a hit wakes it (massShares), so until then the soldier
		// physics doesn't take it for a heavy mover (no run-over or crush).
		if (flag(*t, "isSleeping", false)) {
			sleep(body);
		}
		// Its launcher (0x005b48b0, the projectile interface's slot 17):
		// with noInitialCollisionWithLauncher (template +0x355) and a mesh
		// response, the response ignores the launcher's root for two ticks
		// on the server (0x006b8de0; *0x00a84284 = 2).
		if (!launch.empty()) {
			body.launcher = launch.mapped().launcher;
			body.body.velocity = launch.mapped().velocity;
			if (flag(*t, "noInitialCollisionWithLauncher", false)) {
				body.ignored = body.launcher;
				body.ignoreUntil = m_ticks + 2;
				body.ignoreSet = true;
			}
			if (launch.mapped().onTitanFloor && !body.points.empty()) {
				// Standing on its lowest vertices and held there, riding the
				// Titan (stepTitanRiders): the mesh test can't hold the sentry
				// gun on a deck however it starts (its centre of mass, 0.25 m
				// under its origin, lies under its feet, and each vertex is
				// traced from it), so it would sink through as soon as it
				// rested.
				float lowest = 0;
				for (const physics::Vec3& p : body.points) {
					lowest = std::min(lowest, body.body.rotation.transform(p).y);
				}
				body.body.position.y -= lowest;
				body.body.velocity = body.body.averageVelocity = body.body.angularVelocity = {};
				body.lastPosition = body.body.position;
				body.fixed = true;
				object.setPosition({object.position().x, body.body.position.y, object.position().z});
				for (TitanRider& rider : m_titanRiders) {
					if (rider.object == object.id()) {
						if (const Body* titan = findBody(rider.titan)) {
							rider.offset = titan->body.rotation.untransform(body.body.position - titan->body.position);
						}
					}
				}
			}
		}
		m_bodies.push_back(std::move(body));
	}
	if (!supplied.empty()) {
		addStaticSupplies(supplied);
	}
}

void GameWorld::addStaticSupplies(const std::vector<uint32_t>& objects)
{
	for (const uint32_t id : objects) {
		const world::Object* object = m_objects.find(id);
		const world::ObjectTemplate* t = object ? object->objectTemplate() : nullptr;
		if (!t) {
			continue;
		}
		for (const world::ChildTemplate& child : t->children()) {
			world::ObjectTemplate* c = m_templates.find(child.name);
			if (!c || !sameName(c->typeName(), "SupplyObject")) {
				continue;
			}
			const physics::Mat3 turn =
				physics::Mat3::fromYawPitchRoll({object->rotation().x, object->rotation().y, object->rotation().z});
			const physics::Vec3 at = physics::Vec3 {object->position().x, object->position().y, object->position().z}
				+ turn.transform({child.position.x, child.position.y, child.position.z});
			world::Object* made = m_objects.create(c, {at.x, at.y, at.z}, object->rotation());
			if (!made) {
				continue;
			}
			m_checked.insert(std::lower_bound(m_checked.begin(), m_checked.end(), made->id()), made->id());
			Crate crate;
			crate.object = made->id();
			crate.team = object->team();
			crate.storage = 1e30f;
			crate.timeLeft = 1e30f;
			crate.carried = true; // placed: not lowered
			crate.teamFromClosestCP = number(*c, "teamFromClosestCP", 0) != 0;
			m_crates.push_back(crate);
		}
	}
}

// A walker's own animation system (bundleAnimationSystem; the object
// 0x0063d340 builds for the template, whose update 0x0063d2f0 runs
// 0x0063ce30 and the system's update, slot 0xc). 0x0063ce30 gives it:
// - the movement: the root node's velocity (slot 0x64) less the velocity
//   of what it stands on (slot 0xd8; nothing moves under a walker here, so
//   the 0.7 m/s floor that subtraction brings never applies), flattened
//   into the object's frame (x along its right, z its forward, y 0; not
//   normalised) for a root object, its length the speed divided by the
//   system's speed factor (slot 0x54) when that is over 0; the vector is
//   the node's angular velocity (slot 0x68);
// - the slope (slot 0x3c): the terrain's normal at the object's position
//   (the heightmap's slot 0x7c) against the object's forward and right,
//   times 3.2 (*0x00a75504), each within +-1 (the forward one not zeroed:
//   *0x00a75510 is 0);
// - the messages: 0x800 while the control object is occupied (interface
//   0xc4c5 slot 0x18), 0x10 while its crouch flag is up (slot 0x138, set by
//   the legs in state 5), 0x20 once its armour is destroyed (+0x48 slot
//   0x58: the walkers' "alive" switch takes its first child, "dead"),
//   0x40 a landing gear's down (+0x18, 0x00650010: none on a walker), and
//   the legs' movement messages (0x00650530).
// Its effect events go to the object's tree (takeObjectEffectEvents).
bool GameWorld::loadBundleAnimation(const world::ObjectTemplate& t, std::unique_ptr<anim::AnimationState>& animation,
	const anim::Skeleton*& skeleton, anim::LocalPose& pose, std::vector<Body::BonePart>& parts)
{
	if (!m_loadAnimationSystem || !m_animationSystems) {
		return false;
	}
	const auto found = t.settings().find("bundleAnimationSystem");
	if (found == t.settings().end() || found->second.empty()) {
		return false;
	}
	if (const anim::AnimationSystemTemplate* system = m_loadAnimationSystem(found->second)) {
		animation = std::make_unique<anim::AnimationState>(*m_animationSystems, *system);
	}
	if (!animation) {
		return false;
	}
	// The skeleton helper (0x0063d340): the template's bundleSkeleton
	// (+0x274) as the system's skeleton instance (+0x24), and the parts it
	// poses: the object's tree with a boneIndex (template slot 0xc8,
	// SimpleObject +0x60; 0x0063d5e0), each by its bone.
	const auto bones = t.settings().find("bundleSkeleton");
	skeleton = bones != t.settings().end() ? m_animationSystems->skeleton(bones->second) : nullptr;
	if (skeleton) {
		pose = anim::setupPose(*skeleton);
		const std::function<void(const world::ObjectTemplate&, int)> collect = [&](const world::ObjectTemplate& node, int depth) {
			if (depth > 12) {
				return;
			}
			for (const world::ChildTemplate& child : node.children()) {
				const world::ObjectTemplate* c = m_templates.find(child.name);
				if (!c) {
					continue;
				}
				const int bone = static_cast<int>(number(*c, "boneIndex", -1));
				if (bone >= 0 && static_cast<size_t>(bone) < skeleton->nodes.size()) {
					parts.push_back({c->name(), bone, {}});
				}
				collect(*c, depth + 1);
			}
		};
		collect(t, 0);
	}
	return true;
}

void GameWorld::poseBoneParts(anim::AnimationState& animation, const anim::Skeleton& skeleton, anim::LocalPose& pose,
	std::vector<Body::BonePart>& parts)
{
	std::vector<bool> touched;
	animation.apply(skeleton, pose, touched);
	for (Body::BonePart& bone : parts) {
		const size_t i = static_cast<size_t>(bone.bone);
		if (i < pose.rotations.size() && i < pose.positions.size()) {
			bone.matrix = anim::matrixFromRotationTranslation(pose.rotations[i], pose.positions[i]);
		}
	}
}

// The deployables' systems each tick (0x0063d5b0 -> 0x0063d470 -> 0x0063d2f0
// for an object with the helper). Their messages (0x0063ce30): 0x20 once
// the object's armour is destroyed (the sentry gun's "alive" switch takes
// "dead"), 0x800 while a control object of its tree is occupied (none of
// these is); message 1, the sentry's "still" switch ("fire" with it,
// "stand" without), comes from its gun's DefaultAnimationComp, which
// 0x0063ce30 hands the system (fireMessage, gunMessages). Each plays its
// "idle" CountTrigger once through ("open", then "stand"): the beacon's
// covers and arm unfold, the hubs' lids open, the shield's arms spread,
// the sentry's legs and mainframe rise.
void GameWorld::stepDeployableAnimations(float seconds)
{
	if (!m_loadAnimationSystem || !m_animationSystems) {
		return;
	}
	struct Live {
		uint32_t first;  // the object
		uint32_t second; // its messages held
		uint32_t pulses = 0;
	};
	std::vector<Live> live;
	for (const Supply& supply : m_supplies) {
		live.push_back({supply.object, 0});
	}
	for (const auto& [key, object] : m_beacons) {
		live.push_back({object, 0});
	}
	for (const auto& [key, object] : m_deployed) {
		live.push_back({object, 0});
	}
	for (const Drone& drone : m_drones) {
		live.push_back({drone.object, 0});
	}
	for (Live& entry : live) {
		entry.second |= gunMessages(entry.first, entry.pulses);
	}
	for (auto& [object, messages, pulses] : live) {
		if (const auto hp = m_hitPoints.find(object); hp != m_hitPoints.end() && hp->second <= 0) {
			messages |= 0x20;
		}
	}
	// Gone: dropped.
	for (auto it = m_objectAnimations.begin(); it != m_objectAnimations.end();) {
		const bool kept = m_objects.find(it->object)
			&& (it->remote || std::any_of(live.begin(), live.end(), [&](const auto& l) { return l.first == it->object; }));
		if (kept) {
			++it;
			continue;
		}
		m_bonedObjects.erase(it->object);
		it = m_objectAnimations.erase(it);
	}
	for (const auto& entry : live) {
		const uint32_t object = entry.first;
		const uint32_t messages = entry.second;
		const uint32_t pulses = entry.pulses;
		auto it = std::find_if(m_objectAnimations.begin(), m_objectAnimations.end(),
			[&](const ObjectAnimation& a) { return a.object == object; });
		if (it == m_objectAnimations.end()) {
			const world::Object* o = m_objects.find(object);
			if (!o || !o->objectTemplate()) {
				continue;
			}
			ObjectAnimation added;
			added.object = object;
			loadBundleAnimation(*o->objectTemplate(), added.animation, added.skeleton, added.pose, added.boneParts);
			if (added.animation && added.skeleton && !added.boneParts.empty()) {
				m_bonedObjects.insert(object);
			}
			m_objectAnimations.push_back(std::move(added));
			it = std::prev(m_objectAnimations.end());
		}
		if (!it->animation) {
			continue;
		}
		anim::AnimationInput input;
		input.movementSeconds = seconds;
		input.messages = messages;
		input.pulses = pulses;
		it->animation->update(input, seconds);
		it->animation->takeEvents();
		posedAfterUpdate(*it);
	}
}

// The bone parts posed with each update, as the exe's (0x0063d2f0: the
// system's update, then 0x008b8880 and 0x0063d470): once an update, so
// asking for them more than once a tick (the drawing, the rounds' and the
// soldiers' meeting the parts, poseCollisionParts) doesn't blend the pose
// on again (each apply slerps from the last pose by the system's weight).
void GameWorld::posedAfterUpdate(ObjectAnimation& a)
{
	a.posed = false;
	if (a.animation && a.skeleton) {
		poseBoneParts(*a.animation, *a.skeleton, a.pose, a.boneParts);
		a.posed = true;
	}
}

void GameWorld::placeRemoteBody(uint32_t object, const physics::Vec3& position, const physics::Mat3& rotation,
	const physics::Vec3& velocity)
{
	if (Body* body = findBody(object)) {
		body->body.position = position;
		body->body.rotation = rotation;
		body->body.velocity = velocity;
	}
}

void GameWorld::animateRemoteVehicle(uint32_t object, const physics::Vec3& velocity, bool occupied, float seconds,
	int legMessages)
{
	const world::Object* o = m_objects.find(object);
	if (!o || !o->objectTemplate() || seconds <= 0) {
		return;
	}
	const float yaw = o->rotation().x;
	// A body of the client's round (a ghost with mobile physics): its own
	// system, fed from the ghost (stepObjectAnimation).
	if (Body* body = findBody(object)) {
		Body::RemoteDrive& drive = body->remoteDrive;
		drive.turn = drive.on ? std::remainder(yaw - drive.lastYaw, 360.0f) * 3.14159265f / 180.0f / seconds : 0.0f;
		drive.on = true;
		drive.lastYaw = yaw;
		drive.velocity = velocity;
		drive.occupied = occupied;
		drive.legMessages = legMessages;
		return;
	}
	auto it = std::find_if(m_objectAnimations.begin(), m_objectAnimations.end(),
		[&](const ObjectAnimation& a) { return a.object == object; });
	if (it == m_objectAnimations.end()) {
		ObjectAnimation added;
		added.object = object;
		added.remote = true;
		added.lastYaw = o->rotation().x;
		loadBundleAnimation(*o->objectTemplate(), added.animation, added.skeleton, added.pose, added.boneParts);
		if (added.animation && added.skeleton && !added.boneParts.empty()) {
			m_bonedObjects.insert(object);
		}
		m_objectAnimations.push_back(std::move(added));
		it = std::prev(m_objectAnimations.end());
	}
	if (!it->animation) {
		return;
	}
	// stepObjectAnimation's input, from the ghost: the heading's frame,
	// the speed along and across it, the turn rate (radians a second).
	const physics::Mat3 m = physics::Mat3::fromYawPitchRoll({o->rotation().x, o->rotation().y, o->rotation().z});
	anim::AnimationInput input;
	input.movementSeconds = seconds;
	float speed = std::sqrt(physics::lengthSquared(velocity));
	if (speed > 0.001f) {
		input.forward = velocity.x * m.rows[2].x + velocity.z * m.rows[2].z;
		input.side = velocity.x * m.rows[0].x + velocity.z * m.rows[0].z;
		speed = std::sqrt(input.forward * input.forward + input.side * input.side);
	}
	const float factor = it->animation->speedFactor();
	input.speed = factor > 0 ? speed / factor : speed;
	const float turn = std::remainder(o->rotation().x - it->lastYaw, 360.0f) * 3.14159265f / 180.0f / seconds;
	it->lastYaw = o->rotation().x;
	input.turn = turn;
	input.lookAroundY = turn;
	if (m_ground.heightAndNormal) {
		physics::Vec3 n {0, 1, 0};
		m_ground.heightAndNormal(o->position().x, o->position().z, n);
		input.slopeForward = std::clamp(physics::dot(n, m.rows[2]) * 3.2f, -1.0f, 1.0f);
		input.slopeSide = std::clamp(physics::dot(n, m.rows[0]) * 3.2f, -1.0f, 1.0f);
	}
	input.messages = (occupied ? 0x800u : 0u) | (legMessages > 0 ? static_cast<uint32_t>(legMessages) : 0u);
	it->animation->update(input, seconds);
	it->animation->takeEvents();
	posedAfterUpdate(*it);
}

void GameWorld::stepObjectAnimation(Body& b, float seconds)
{
	if (!b.animation) {
		if (b.animationTried || !m_loadAnimationSystem || !m_animationSystems) {
			return;
		}
		b.animationTried = true;
		const world::Object* object = m_objects.find(b.object);
		const world::ObjectTemplate* t = object ? object->objectTemplate() : nullptr;
		std::string path;
		if (t) {
			const auto found = t->settings().find("bundleAnimationSystem");
			path = found != t->settings().end() ? found->second : std::string();
		}
		if (path.empty() || !loadBundleAnimation(*t, b.animation, b.bundleSkeleton, b.bonePose, b.boneParts)) {
			return;
		}
		if (!b.boneParts.empty()) {
			m_bonedObjects.insert(b.object);
		}
	}
	static const Vehicle::Legs kNoLegs {};
	const Vehicle::Legs& legs = b.vehicle && b.vehicle->legs() ? *b.vehicle->legs() : kNoLegs;
	const physics::Mat3& m = b.body.rotation;
	const Body::RemoteDrive& drive = b.remoteDrive;
	const physics::Vec3& v = drive.on ? drive.velocity : b.body.velocity;
	anim::AnimationInput input;
	input.movementSeconds = seconds;
	float speed = std::sqrt(physics::lengthSquared(v));
	if (speed > 0.001f) {
		input.forward = v.x * m.rows[2].x + v.z * m.rows[2].z;
		input.side = v.x * m.rows[0].x + v.z * m.rows[0].z;
		speed = std::sqrt(input.forward * input.forward + input.side * input.side);
	}
	const float factor = b.animation->speedFactor();
	input.speed = factor > 0 ? speed / factor : speed;
	input.lookAroundX = drive.on ? 0.0f : b.body.angularVelocity.x;
	input.turn = drive.on ? drive.turn : b.body.angularVelocity.y;
	input.lookAroundY = input.turn;
	if (m_ground.heightAndNormal) {
		physics::Vec3 n {0, 1, 0};
		m_ground.heightAndNormal(b.body.position.x, b.body.position.z, n);
		input.slopeForward = std::clamp(physics::dot(n, m.rows[2]) * 3.2f, -1.0f, 1.0f);
		input.slopeSide = std::clamp(physics::dot(n, m.rows[0]) * 3.2f, -1.0f, 1.0f);
	}
	const bool occupied = drive.on ? drive.occupied
								   : std::any_of(b.occupants.begin(), b.occupants.end(), [](int p) { return p >= 0; });
	// 0x40 by the landing gear (0x00650010 at 0x0063ce30's +0x18): up with
	// its up delay run out, or down with its down delay still running.
	bool gear = false;
	if (b.vehicle) {
		for (const Vehicle::GearPart& g : b.vehicle->gears()) {
			gear = gear || (g.up ? g.upTimer <= 0 : g.downTimer > 0);
		}
	}
	// A joined client's walker: the server's legs' messages (its own legs
	// have no input here).
	const uint32_t legMessages = drive.on && drive.legMessages >= 0 ? static_cast<uint32_t>(drive.legMessages)
		: legs.messages | (legs.crouching ? 0x10u : 0u);
	input.messages = legMessages | (occupied ? 0x800u : 0u)
		| (b.wreckTime >= 0 ? 0x20u : 0u) | (gear ? 0x40u : 0u);
	// A deployed sentry gun is a body too: its gun's message 1.
	input.messages |= gunMessages(b.object, input.pulses);
	b.animation->update(input, seconds);
	// The bone parts posed with the update (posedAfterUpdate).
	b.bonesPosed = false;
	if (b.bundleSkeleton) {
		poseBoneParts(*b.animation, *b.bundleSkeleton, b.bonePose, b.boneParts);
		b.bonesPosed = true;
	}
	for (const anim::AnimationState::FiredEvent& event : b.animation->takeEvents()) {
		if (event.type == anim::Bundle::EffectEvent && event.id >= 0 && event.id < 10) {
			m_objectEffectEvents[b.object] |= 1u << (9 + event.id);
		}
	}
}

std::vector<std::string> GameWorld::objectAnimation(uint32_t object) const
{
	for (const Body& b : m_bodies) {
		if (b.object == object && b.animation) {
			return b.animation->playing();
		}
	}
	for (const ObjectAnimation& a : m_objectAnimations) {
		if (a.object == object && a.animation) {
			return a.animation->playing();
		}
	}
	return {};
}

void GameWorld::setSeatTriggers(Body& b)
{
	const world::Object* object = m_objects.find(b.object);
	if (!b.vehicle || !object || !object->objectTemplate()) {
		return;
	}
	const VehicleLayout& layout = vehicleLayout(*object->objectTemplate());
	const std::vector<std::string>& controllers = b.vehicle->controllers();
	for (size_t c = 0; c < controllers.size(); ++c) {
		bool fire = false, altFire = false;
		for (size_t s = 0; s < b.occupants.size() && s < layout.seats.size(); ++s) {
			if (b.occupants[s] < 0 || !sameName(layout.seats[s].name, controllers[c])) {
				continue;
			}
			if (const Player* player = findPlayer(b.occupants[s])) {
				fire = player->input.fire;
				altFire = player->input.altFire;
			}
		}
		b.vehicle->setTriggers(c, fire, altFire);
	}
}

// One body's own step in stepPhysics (before the bodies meet): the sleep
// test, its engines and wheels, the drag, the integration, a walker's
// legs. The ground and the water wait for groundPass, after its objects.
// False while it sleeps.
bool GameWorld::stepBody(Body& b, float seconds)
{
	b.groundPending = false;
	physics::RigidBody& body = b.body;
	if (b.vehicle && asleep(b)) {
		// The engine wakes its node (0x0064e920): a throttle or the
		// engine still turning.
		if (std::fabs(b.vehicle->input().throttle) > 0.001f || std::fabs(b.vehicle->rpm()) >= 0.05f) {
			wake(b);
		}
		// A walker's legs (the MechLegs object's update 0x00650e90 runs
		// while its node sleeps) wake the node (slot 0x160) in any state but
		// standing (+0x1bc): walking, backing, turning on the spot or
		// crouching; occupied, as the state is 0 otherwise.
		const VehicleInput& in = b.vehicle->input();
		if (b.vehicle->legs() && std::any_of(b.occupants.begin(), b.occupants.end(), [](int p) { return p >= 0; })
			&& (std::fabs(in.throttle) > 0.001f || in.steer != 0 || in.crouch > 0)) {
			wake(b);
		}
	}
	stepSleep(b, seconds);
	if (asleep(b)) {
		// A resting node's bundles still turn: each is an object of its own
		// whose update (0x00565a20, from the object manager's 0x006ffa30 ->
		// slot 0xa8) never asks the physics node's sleep, occupied or not.
		// The Hachimoto's camera mount rides PIPitch with its gun; an exit
		// stops a startAutoRotateOnEnter part (and puts it back) at rest too.
		if (b.vehicle) {
			b.vehicle->setOccupied(!b.occupants.empty() && b.occupants[0] >= 0);
			setSeatTriggers(b);
			b.vehicle->tickParts(body, seconds);
		}
		return false;
	}
	const bool legs = walker(b); // a dead one's response is off (0x00650810's event 0x18): its hull lands
	if (b.vehicle) {
		// The terrain's material under the vehicle (the level's material
		// map) against material 0; the other models' wheels against their
		// parts' materials (the hover tanks' air cushions, 4351, multiply).
		// A newCar2 wheel asks for its own at each contact (setTyreFriction).
		const uint32_t ground = m_ground.material ? m_ground.material(body.position.x, body.position.z) : 0;
		const float grip = m_materials ? m_materials->friction(0, ground) : 0.8f;
		const auto& wheels = b.vehicle->wheels();
		for (size_t w = 0; w < wheels.size(); ++w) {
			if (!wheels[w].newCar2 && wheels[w].material && m_materials) {
				b.vehicle->setWheelGrip(w, m_materials->friction(wheels[w].material, ground));
			}
		}
		// The root PCO's own seat, the pilot's: the engines' thrust (0x0064df20), the ForceObjects
		// (0x0062c920) and the input regulator ask it with 0 (0x005c87b0), not the other seats.
		b.vehicle->setOccupied(!b.occupants.empty() && b.occupants[0] >= 0);
		setSeatTriggers(b);
		if (b.animation) {
			b.vehicle->setLegsAnimation(b.animation->blocksInput(), b.animation->speedFactor());
		}
		if (b.vehicle->legs()) {
			feetOnObjects(b);
		}
		b.vehicle->tick(body, m_ground, seconds, grip);
		if (b.collisionWrecked) {
			// Only now the wheels' shapes: 1.51's ground pass had met them whole before they turned with the
			// hull's (wreckCollision), and here the springs' own step, above, is that pass.
			b.vehicle->setWheelCollisionState(*b.meshFile, 1);
		}
	}
	if (b.canopy) {
		// The rider's input is set by stepParachutes; occupied while he
		// hangs under it (the ForceObjects' onlyWhenOccupied).
		b.canopy->setOccupied(std::any_of(b.occupants.begin(), b.occupants.end(), [](int p) { return p >= 0; }));
		b.canopy->tick(body, m_ground, seconds, 0.8f);
	}
	b.lastPosition = body.position;
	physics::applyDrag(body, b.drag, b.mass, b.dragModifier, b.boxMax - b.boxMin, b.submerged);
	body.step(seconds);
	if (legs) {
		// A walker's response is its legs' (MechLegs 0xc432), not the
		// hull's points.
		b.vehicle->legsRespond(body, m_ground, seconds);
	}
	// The response's slot 0x9c (0x006b74e0) runs from the object's update,
	// not the ground pass (0x006b9260 never calls it): walkers and
	// collisionGroups bit 0 bodies free their contact sound slots too.
	coolContactEffects(b, seconds);
	// The ground pass waits for the object pass (groundPass); collisionGroups
	// bit 0: none (0x006b9260's start).
	b.groundPending = !(b.collisionGroups & 1) && !legs;
	return true;
}

// A body's ground pass (slot 0x28, 0x006b9260). The dispatch (0x006dd1b0)
// runs it after the object pass (0x006dc7b0) and before the solve: a push
// up combines with one down by the order they come in (0x006b6b60).
void GameWorld::groundPass(Body& b)
{
	const bool pending = b.groundPending;
	b.groundPending = false;
	if (!pending || b.fixed) {
		return; // a round its object pass stuck keeps the place it got (0x005e81a0)
	}
	// Each contact (0x006b9260): the collision event while |v|^2 is
	// over handleCollisionSpeed (compared unsquared, as the original
	// does) and the contact effect from handleCollisionSpeed^2 on,
	// with the point's material against the terrain's.
	Body& self = b;
	const auto touched = [this, &self](size_t index, const physics::Vec3& point, const physics::Vec3& velocity,
							 const physics::Vec3& normal) {
		const uint32_t own = index < self.pointMaterials.size() ? self.pointMaterials[index] : 0;
		const uint32_t terrain = m_ground.material ? m_ground.material(point.x, point.z) : 0;
		const float speed = physics::lengthSquared(velocity);
		if (self.handleCollisionSpeed < speed) {
			collisionEvent(self.object, 0, velocity, normal, point, own, terrain);
		}
		if (self.handleCollisionSpeed * self.handleCollisionSpeed <= speed) {
			recordContactEffect(self, own, terrain, velocity, point, normal);
		}
	};
	physics::collideWithGround(b.body, b.response, b.points, m_ground, {}, touched, groundMaterial(b.pointMaterials));
	// Buoyancy, after the ground's points (0x006b9260).
	if (m_ground.waterLevel) {
		const float level = m_ground.waterLevel(b.body.position.x, b.body.position.z);
		bool entered = false;
		b.submerged = physics::applyBuoyancy(b.body, b.boxMin, b.boxMax, b.points, level, b.floaterMod,
			physics::tuning::kGravity, b.submerged, true, &entered);
		// Going under (0x006b98a5): the collision event with no other,
		// straight up, at the surface over it, the first point's material
		// against the terrain material 1 (Water_deep, hasWaterPhysics):
		// a parachute or pod lands on the water (0x005cf750).
		if (entered) {
			const uint32_t own = b.pointMaterials.empty() ? 0 : b.pointMaterials[0];
			collisionEvent(b.object, 0, b.body.velocity, {0, 1, 0}, {b.body.position.x, level, b.body.position.z}, own,
				kWaterDeepMaterial);
		}
	}
}

void GameWorld::stepPhysics(float seconds)
{
	stepPhysicsMove(seconds);
	stepPhysicsCollide(seconds);
}

void GameWorld::stepPhysicsMove(float seconds)
{
	// Each body's step, then the mobile mesh physics between the objects and
	// each mover's ground contact (MeshCollision.cpp), then each response.
	m_spinners.erase(std::remove_if(m_spinners.begin(), m_spinners.end(),
						 [this](const Spinner& s) { return !m_objects.find(s.object); }),
		m_spinners.end());
	for (Spinner& spinner : m_spinners) {
		if (isCommanderAsset(spinner.object) && hitPoints(spinner.object) == 0) {
			continue;
		}
		spinner.vehicle->tickParts(physics::RigidBody {}, seconds);
	}
	for (auto it = m_bodies.begin(); it != m_bodies.end();) {
		world::Object* object = m_objects.find(it->object);
		if (!object) {
			it = m_bodies.erase(it);
			continue;
		}
		if (it->fixed) {
			// Stationary: no node to move (what hits it meets the static world's mesh).
			it->body.velocity = it->body.angularVelocity = it->body.acceleration = it->body.torque = {};
			it->body.impulse = it->body.angularImpulse = {};
			++it;
			continue;
		}
		if (isCommanderUav(it->object) || findDrone(it->object) || isTitan(it->object) || isRemoteTitan(it->object)) {
			++it; // held in the air by its ForceObject (stepDrones), or a Titan moved by its sync (stepTitans, stepTitanSync)
			continue;
		}
		physics::RigidBody& body = it->body;
		if (std::any_of(it->occupants.begin(), it->occupants.end(), [](int p) { return p >= 0; })) {
			it->occupiedAt = m_time;
		}
		{
			std::vector<int> riders;
			for (const int p : it->occupants) {
				if (p >= 0) {
					riders.push_back(p);
				}
			}
			std::sort(riders.begin(), riders.end());
			if (riders != it->ridersSeen) {
				for (const int p : riders) {
					if (!std::binary_search(it->ridersSeen.begin(), it->ridersSeen.end(), p)) {
						it->lastRider = p; // got in
					}
				}
				for (const int p : it->ridersSeen) {
					if (!riders.empty() && !std::binary_search(riders.begin(), riders.end(), p)) {
						it->lastRider = p; // got out, others stay
					}
				}
				it->ridersSeen = std::move(riders);
			}
		}
		if (it->held) {
			// Held by its spawner: the engines turn (the hold lets go at 0.1),
			// the forces go nowhere.
			if (it->vehicle) {
				it->vehicle->setOccupied(!it->occupants.empty() && it->occupants[0] >= 0);
				setSeatTriggers(*it);
				it->vehicle->tick(body, m_ground, seconds, 0.8f);
			}
			body.velocity = body.angularVelocity = body.acceleration = body.torque = {};
			body.impulse = body.angularImpulse = body.frictionAcceleration = body.frictionTorque = {};
			body.frictionCount = 0;
			++it;
			continue;
		}
		if (!stepBody(*it, seconds)) {
			++it; // neither steps nor collides (0x006c9060, 0x006dd0b0)
			continue;
		}
		++it;
	}
}

void GameWorld::stepPhysicsCollide(float seconds)
{
	// The objects' own animation systems (the walkers', after their legs'
	// state; the AT's landing legs, the deployables').
	for (Body& b : m_bodies) {
		if (!b.held && (b.animation || !b.animationTried)) {
			stepObjectAnimation(b, seconds);
		}
	}
	stepDeployableAnimations(seconds);
	collideBodies(seconds);
	for (Body& b : m_bodies) {
		if (isTitan(b.object) || isRemoteTitan(b.object)) {
			// Moved by its sync, asleep or not: its node's +0x249 is on from
			// the constructor (0x006c7342) and no contact here clears it.
			b.inAir = true;
			continue;
		}
		world::Object* object = m_objects.find(b.object);
		if (!object || isCommanderUav(b.object) || findDrone(b.object) || asleep(b) || b.fixed) {
			continue;
		}
		// The physics node's +0x249 (slot 0x1b8): set at its step, cleared
		// by a contact (0x006b9260, 0x006bb050 -> slot 0x1b4(0)); the
		// rewrite's wheels touching the ground count as contacts.
		b.inAir = (!b.rootSolvedBeforeWheels || b.inAir)
			&& b.response.contacts().empty() && b.legsResponse.contacts().empty()
			&& std::all_of(b.partMeshes.begin(), b.partMeshes.end(),
				[](const Body::PartMesh& p) { return !p.mover || p.response.contacts().empty(); })
			&& !(b.vehicle && std::any_of(b.vehicle->wheels().begin(), b.vehicle->wheels().end(),
				[](const Vehicle::Wheel& w) { return w.contact; }));
		// A later mover can still add a contact (e.g. a walker's legs).
		// Apply that response without solving an empty chassis twice.
		if (!b.rootSolvedBeforeWheels || !b.response.contacts().empty()
			|| physics::lengthSquared(b.response.pushOut()) != 0) {
			b.response.solve(b.body, !m_predicting); // the server keeps the stuck push
		}
		// The legs object's response after the hull's (0x006ce740).
		if (walker(b)) {
			b.legsResponse.solveLegs(b.body);
		}
		// The parts' after it, down its chain (0x006dd1b0, MeshCollision.cpp).
		solveParts(b);
		if (walker(b)) {
			b.vehicle->legsDrive(b.body);
		}
		// A body thrown out of the world (a non-finite or absurd state) is
		// stopped where it last was sane rather than carried on.
		const auto sane = [](const physics::Vec3& v, float limit) {
			return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::fabs(v.x) < limit
				&& std::fabs(v.y) < limit && std::fabs(v.z) < limit;
		};
		if (!sane(b.body.position, 1e5f) || !sane(b.body.velocity, 1e4f) || !sane(b.body.angularVelocity, 1e4f)) {
			if (!m_reportedBlowUp) {
				m_reportedBlowUp = true;
				std::fprintf(stderr, "physics: %s left the world (position %g %g %g)\n",
					object->objectTemplate() ? object->objectTemplate()->name().c_str() : "?", b.body.position.x,
					b.body.position.y, b.body.position.z);
			}
			b.body.position = b.lastPosition;
			if (!sane(b.body.position, 1e5f)) {
				b.body.position = {object->position().x, object->position().y, object->position().z};
			}
			b.body.velocity = b.body.angularVelocity = {};
			b.body.rotation = sane(b.body.rotation.rows[0], 2) && sane(b.body.rotation.rows[1], 2) ? b.body.rotation : physics::Mat3 {};
		}
		playContactEffects(b);
		object->setPosition({b.body.position.x, b.body.position.y, b.body.position.z});
		const physics::Vec3 angles = b.body.rotation.yawPitchRoll();
		object->setRotation({angles.x, angles.y, angles.z});
		b.partsPosed = 0xffffffffu; // the legs' drive and the turrets moved since the soldiers' passes posed them
	}
}


// Squad leader drones (the recon and sentry drones' detonators): the
// detonator's projectile is a PlayerControlObject that carries a
// ForceObject child (unl_drone_recon_hover, unl_drone_sentry_ForceObjectFollow).
world::ObjectTemplate* GameWorld::droneTemplate(const world::ObjectTemplate* weapon) const
{
	if (!weapon) {
		return nullptr;
	}
	const auto projectile = weapon->settings().find("projectileTemplate");
	world::ObjectTemplate* t = projectile != weapon->settings().end() ? m_templates.find(projectile->second) : nullptr;
	// ForceObject is also used by hovering projectiles (motion mines and
	// Remaster's magnetic grenades). Only vehicle ammunition is a drone;
	// GenericProjectile ammunition must pass through the normal fire path.
	if (!t || (!sameName(t->typeName(), "PlayerControlObject") && !sameName(t->typeName(), "UAVVehicle"))) {
		return nullptr;
	}
	for (const world::ChildTemplate& child : t->children()) {
		const world::ObjectTemplate* c = m_templates.find(child.name);
		if (c && sameName(c->typeName(), "ForceObject")) {
			return t;
		}
	}
	return nullptr;
}

namespace {

// The first template of a type in a template's tree (children first, then
// their children), for the drones' ForceObject and firearm.
const world::ObjectTemplate* findInTree(const world::ObjectTemplateManager& templates, const world::ObjectTemplate& t,
	const char* type, int depth = 0)
{
	if (depth > 8) {
		return nullptr;
	}
	for (const world::ChildTemplate& child : t.children()) {
		const world::ObjectTemplate* c = templates.find(child.name);
		if (c && sameName(c->typeName(), type)) {
			return c;
		}
	}
	for (const world::ChildTemplate& child : t.children()) {
		const world::ObjectTemplate* c = templates.find(child.name);
		if (const world::ObjectTemplate* found = c ? findInTree(templates, *c, type, depth + 1) : nullptr) {
			return found;
		}
	}
	return nullptr;
}

// The auto controllers of AI/AutoControllers.ai the rewrite runs here
// (BotSettings holds the script's templates, the bots' side; GameWorld
// keeps the shipped values): UAVDrone for the sentry drone, its yaw
// unl_drone_sentry_cam's setMaxSpeed 250 x maxTrackingInput 1; SentryGun
// for the deployed eu_sentrygun, its yaw EU_Sentrygun_rotation's
// setMaxSpeed 1500 x maxTrackingInput 1 (neverAttackDeployer and
// onlyAttackNetworkBattlefieldObjects unset). Both have useSiren and
// reportEnemiesToTeam; their sendFireWarning (+0, a flashing icon on the
// clients' minimap, by kEvAutoControllerFire) isn't done yet.
constexpr GameWorld::AutoControl kUavDrone {100, 8, 90, 0.13f, 0.25f, 0, 250, true, true, true, 0, true, true};
constexpr GameWorld::AutoControl kSentryGun {63, 5, 30, 0.03f, 0.05f, 1, 1500, false, false, true, 0.25f, true, true};
constexpr float kSquadKnowledgeTime = 3.0f;         // 0x100bea30

} // namespace

// The detonator "fires" its drone: one per owner (the old one goes), set
// out at the detonator's fire.projectileStartPosition (1/1.75/1 from the
// soldier's feet, turned by its heading) and moving off at its velocity.
void GameWorld::launchDrone(Player& player, const world::ObjectTemplate& detonator, world::ObjectTemplate& t)
{
	for (auto it = m_drones.begin(); it != m_drones.end(); ++it) {
		if (it->owner == player.id) {
			removeDrone(it->object);
			break;
		}
	}
	const world::Object* soldier = m_objects.find(player.object);
	if (!soldier) {
		return;
	}
	const physics::Vec3 start = parseVec3(detonator.settings().count("fire.projectileStartPosition")
			? detonator.settings().find("fire.projectileStartPosition")->second
			: "0/1.75/0");
	const float yaw = lookYaw(player) * 3.14159265f / 180.0f;
	const float c = std::cos(yaw), s = std::sin(yaw);
	const physics::Vec3 feet {soldier->position().x, soldier->position().y, soldier->position().z};
	Drone drone;
	drone.owner = player.id;
	drone.team = player.team;
	drone.position = feet + physics::Vec3 {start.x * c + start.z * s, start.y, -start.x * s + start.z * c};
	drone.velocity = physics::Vec3 {s, 0, c} * number(detonator, "velocity", 0);
	drone.yaw = lookYaw(player);
	drone.gunYaw = drone.yaw * 3.14159265f / 180.0f;
	if (const world::ObjectTemplate* carrier = soldier->objectTemplate()) {
		drone.targetOffset = carrierTargetOffset(*carrier);
	}
	drone.control = &kUavDrone;
	setUpDroneParts(t, drone);
	if (const world::ObjectTemplate* force = findInTree(m_templates, t, "ForceObject")) {
		const char* axes[3] = {"regulatePosX", "regulatePosY", "regulatePosZ"};
		for (int axis = 0; axis < 3; ++axis) {
			if (const auto it = force->settings().find(axes[axis]); it != force->settings().end()) {
				std::sscanf(it->second.c_str(), "%f/%f", &drone.force.regulatePos[axis][0], &drone.force.regulatePos[axis][1]);
			}
		}
		drone.force.positionToleranceXZ = number(*force, "positionToleranceXZ", 0);
		drone.force.warningDistance = number(*force, "warningDistance", 0);
		drone.force.destroyDistance = number(*force, "destroyDistance", 0);
		drone.force.minHeightAdjustDistance = number(*force, "minHeightAdjustDistance", 0);
		drone.force.destroyWhenTargetLost = flag(*force, "destroyWhenTargetLost", false);
	}
	if (const world::ObjectTemplate* gun = autoControlledGun(t, nullptr)) {
		const FireArmSettings settings = FireArmSettings::fromTemplate(*gun);
		drone.weapon = std::make_unique<FireArm>(settings);
		drone.gunDeviation = DeviationBuildUp::fromTemplate(*gun);
		drone.projectile = projectileFor(settings.projectileTemplate);
		const auto& components = gun->components();
		drone.pulse = std::find_if(components.begin(), components.end(), [](const std::string& c) {
			return sameName(c, "PulseMeterAmmoComp");
		}) != components.end();
		drone.animated = std::find_if(components.begin(), components.end(), [](const std::string& c) {
			return sameName(c, "DefaultAnimationComp");
		}) != components.end();
		drone.loopingFire = flag(*gun, "animation.loopingFire", false);
		drone.pulseDistance = number(*gun, "pulse.viewDistance", 0);
		drone.revealTime = number(*gun, "pulse.revealTime", 10); // 10 by default (0x005d9a70)
	}
	world::Object* placed = m_objects.create(&t, {drone.position.x, drone.position.y, drone.position.z}, {drone.yaw, 0, 0});
	if (!placed) {
		return;
	}
	placed->setTeam(player.team);
	drone.object = placed->id();
	m_drones.push_back(std::move(drone));
}

// The moving objects a soldier at `origin` meets (the soldier's broad phase
// 0x006dcce0 -> the response's object pass 0x006c5140): each body's
// soldier LOD (a team's forcefields with its team's mesh) in its own frame
// now, and its collisionPart children's in theirs; not the vehicle the
// soldier sits in, nor a drone. stepSoldier takes them for the server's
// soldiers; a joined client's prediction for its own, against the bodies
// of the ghosts as they were last placed (placeRemoteBody), as the exe's
// replay (0x004b5000) steps the control object's tree alone among the
// objects where the ghost updates put them.
void GameWorld::soldierMovers(const physics::Vec3& origin, int team, uint32_t vehicle, uint32_t soldier,
	std::vector<physics::SoldierBody::Mover>& movers) const
{
	movers.clear();
	for (const Body& b : m_bodies) {
		if ((!b.soldierMesh && b.partMeshes.empty()) || b.object == vehicle || isDrone(b.object)) {
			continue;
		}
		const float reach = std::max(b.radius, b.partReach) + 3.0f;
		if (physics::lengthSquared(b.body.position - origin) > reach * reach) {
			continue;
		}
		physics::SoldierBody::Mover mover;
		mover.keep = (team == 1 || team == 2) && b.teamSoldierMesh[team - 1]
			? b.teamSoldierMesh[team - 1] // a Titan's forcefields
			: b.soldierMesh;
		mover.mesh = mover.keep.get();
		mover.rotation = b.body.rotation;
		mover.position = b.body.position;
		mover.velocity = b.body.velocity;
		mover.angularVelocity = b.body.angularVelocity;
		mover.centerOfMass = b.body.worldCenterOfMass();
		mover.owner = b.object;
		mover.mass = b.mass;
		mover.asleep = asleep(b); // a spawner-held node is stopped (holdObject): no crush or run-over
		mover.collisionGroups = b.collisionGroups;
		mover.ignoring = b.ignoreSet && m_ticks <= b.ignoreUntil;
		mover.ignoresThis = mover.ignoring && b.ignored == soldier;
		mover.pushed = b.pushedBySoldiers;
		mover.own = b.launcher != 0 && b.launcher == soldier;
		// A Titan (0x00561d90 on the candidate's root): what stands in its
		// hull (the candidate with LOD type 5, 0x006c3890's start with
		// 0x006f2b00) or on it (0x006f23a0's ray) is carried by it
		// (0x006ca660 / 0x006ca3b0, SoldierBody::carry).
		const Titan* titan = titanByObject(b.object);
		if (!titan) {
			for (const Titan& remote : m_remoteTitans) {
				titan = remote.object == b.object ? &remote : titan;
			}
		}
		if (titan) {
			mover.titan = true;
			mover.inside = insideTitanHull(*titan, origin);
		}
		if (mover.mesh) {
			movers.push_back(mover);
		}
		mover.inside = false; // the hull is the root's, not its parts'
		// Its collisionPart children, each a response of its root's chain
		// (0x006c0090) whose soldier LOD the soldier meets in the part's
		// frame now (0x006c3890 with the part's instance, PartCollision.cpp).
		if (!b.partMeshes.empty()) {
			poseCollisionParts(b);
			for (const Body::PartMesh& part : b.partMeshes) {
				const size_t state = b.collisionWrecked || part.wrecked ? 1 : 0;
				if (part.off || !part.physics[state].soldier) {
					continue;
				}
				physics::SoldierBody::Mover p = mover;
				p.part = true;
				p.keep = part.physics[state].soldier;
				p.mesh = p.keep.get();
				p.rotation = part.rotation * b.body.rotation;
				p.position = b.body.position + b.body.rotation.transform(part.position);
				movers.push_back(p);
			}
		}
	}
}

bool GameWorld::isDrone(uint32_t object) const
{
	return std::any_of(m_drones.begin(), m_drones.end(), [object](const Drone& d) { return d.object == object; });
}

GameWorld::Drone* GameWorld::findDrone(uint32_t object)
{
	for (Drone& drone : m_drones) {
		if (drone.object == object) {
			return &drone;
		}
	}
	return nullptr;
}

// A drone shot down, lost or recalled is gone at once.
bool GameWorld::removeDrone(uint32_t object)
{
	for (auto it = m_drones.begin(); it != m_drones.end(); ++it) {
		if (it->object == object) {
			m_objects.remove(object);
			m_hitPoints.erase(object);
			m_drones.erase(it);
			return true;
		}
	}
	return false;
}

uint32_t GameWorld::drone(int owner) const
{
	for (const Drone& drone : m_drones) {
		if (drone.owner == owner) {
			return drone.object;
		}
	}
	return 0;
}

bool GameWorld::droneWarning(int owner) const
{
	for (const Drone& drone : m_drones) {
		if (drone.owner == owner) {
			return drone.warning;
		}
	}
	return false;
}

bool GameWorld::isRevealed(int player, int byTeam) const
{
	const auto it = m_revealed.find({player, byTeam});
	return it != m_revealed.end() && it->second > 0;
}

std::vector<int> GameWorld::revealedPlayers(int byTeam) const
{
	std::vector<int> players;
	for (const auto& [key, left] : m_revealed) {
		if (key.second == byTeam && left > 0) {
			players.push_back(key.first);
		}
	}
	return players;
}

// The ForceObject's update (0x0062b750, called from 0x0062c920 each tick)
// holds a drone by its target, the owner's soldier (the detonator's
// ParentTargetComp):
// - Lost target: with destroyWhenTargetLost the drone is destroyed once
//   the target's handle (0x1b0) is empty. The handle is the owner's
//   soldier; here it counts as gone from the soldier's death, as when its
//   object goes the ParentTargetComp's handle empties (whether the
//   original's downed soldier still holds it isn't settled by this code).
// - The goal: across the ground, the point positionToleranceXZ short of
//   the target, or where the drone is when it is that near already; in
//   height, the target's position, taken again only while the target is
//   more than minHeightAdjustDistance off across the ground (0x1a8). The
//   target is the carrier's first TargetObject (ParentTargetComp's init,
//   0x005e3920): the soldiers' UAVTarget, 1.5 m over the soldier's physics
//   origin, itself a metre over its feet (0x005f0a00 poses the skeleton
//   0/-1/0 from it; our soldier's object stands at its feet). The child is
//   fixed to the soldier, so the drone holds as high standing as prone
//   (carrierTargetOffset).
// - Farther than destroyDistance from the goal the drone is destroyed;
//   past warningDistance the owner hears "uav_warning" (0x1e9 while on).
// - Each axis has a regulator (0x00667710, set up by 0x0062cf60 with the
//   object's mass m and regulatePos (a, b)): force = 2am v + (a² + b²) m
//   (goal - p).
// - The force goes to the physics node's slot 0xa0 (0x006c7b10: added to
//   the acceleration, the moment to the torque) times 30 over the mass,
//   so each 30 Hz tick changes the velocity by 2a v + (a² + b²)(goal - p);
//   the node's step (0x006c8380) adds gravity (Physics.gravity times
//   gravityModifier) and damps by 0.99.
// - EMP: while its armour's level (rounded up) is above 1 the update ends
//   before any force, so the drone falls (and its height held becomes
//   where it is).
// - The drone turns to face where it is going.
void GameWorld::stepDrones(float seconds)
{
	for (auto it = m_revealed.begin(); it != m_revealed.end();) {
		it->second -= seconds;
		it = it->second <= 0 ? m_revealed.erase(it) : std::next(it);
	}
	pruneMapSpots();
	std::vector<uint32_t> lost;
	for (Drone& drone : m_drones) {
		world::Object* object = m_objects.find(drone.object);
		const Player* owner = findPlayer(drone.owner);
		const world::Object* target = owner && owner->alive ? m_objects.find(owner->object) : nullptr;
		if (!object || (!target && drone.force.destroyWhenTargetLost)) {
			lost.push_back(drone.object);
			continue;
		}
		const world::ObjectTemplate* t = object->objectTemplate();
		if (drone.empLevel > 0) {
			drone.empLevel = std::max(0.0f, drone.empLevel - seconds / (t ? number(*t, "armor.empLevelTime", 5) : 5));
		}
		const bool stunned = std::ceil(drone.empLevel) > 1;
		physics::Vec3 goal = drone.position;
		bool held = true;
		if (target) {
			const float turn = target->rotation().x * 3.14159265f / 180.0f;
			const float c = std::cos(turn), s = std::sin(turn);
			const physics::Vec3& o = drone.targetOffset;
			const physics::Vec3 at {target->position().x + o.x * c + o.z * s, target->position().y + o.y,
				target->position().z - o.x * s + o.z * c};
			const float dx = at.x - drone.position.x, dz = at.z - drone.position.z;
			const float across = std::sqrt(dx * dx + dz * dz);
			const float tolerance = drone.force.positionToleranceXZ;
			if (across >= tolerance && across > 0) {
				goal.x = drone.position.x + dx / across * (across - tolerance);
				goal.z = drone.position.z + dz / across * (across - tolerance);
			}
			if (across > drone.force.minHeightAdjustDistance || !drone.hasHeight) {
				drone.height = at.y;
				drone.hasHeight = true;
			} else if (stunned) {
				drone.height = drone.position.y;
			}
			goal.y = drone.height;
			if (stunned) {
				held = false;
			} else {
				const float off = physics::lengthSquared(goal - drone.position);
				const float destroy = drone.force.destroyDistance, warning = drone.force.warningDistance;
				if (destroy > 0 && off > destroy * destroy) {
					lost.push_back(drone.object);
					continue;
				}
				drone.warning = warning > 0 && off > warning * warning;
			}
		}
		float* p[3] = {&drone.position.x, &drone.position.y, &drone.position.z};
		float* v[3] = {&drone.velocity.x, &drone.velocity.y, &drone.velocity.z};
		const float want[3] = {goal.x, goal.y, goal.z};
		const float gravity = physics::tuning::kGravity * (t ? number(*t, "gravityModifier", 1) : 1);
		for (int axis = 0; axis < 3; ++axis) {
			const float a = drone.force.regulatePos[axis][0], b = drone.force.regulatePos[axis][1];
			float acceleration = held ? 30 * (2 * a * *v[axis] + (a * a + b * b) * (want[axis] - *p[axis])) : 0;
			if (axis == 1) {
				acceleration += gravity;
			}
			const float previous = *v[axis];
			*v[axis] = (*v[axis] + acceleration * seconds) * physics::tuning::kLinearDamping;
			*p[axis] += (previous + *v[axis]) * 0.5f * seconds;
		}
		if (m_ground.height) {
			const float floor = m_ground.height(drone.position.x, drone.position.z) + 0.5f;
			if (drone.position.y < floor) {
				drone.position.y = floor;
				drone.velocity.y = std::max(drone.velocity.y, 0.0f);
			}
		}
		if (drone.velocity.x * drone.velocity.x + drone.velocity.z * drone.velocity.z > 0.01f * 0.01f) {
			drone.yaw = std::atan2(drone.velocity.x, drone.velocity.z) * 57.29578f;
		}
		object->setPosition({drone.position.x, drone.position.y, drone.position.z});
		object->setRotation({drone.yaw, 0, 0});
		if (Body* body = findBody(drone.object)) {
			body->body.position = drone.position;
			body->body.velocity = drone.velocity;
			body->body.rotation = physics::Mat3::fromYawPitchRoll({drone.yaw, 0, 0});
		}
		stepDroneParts(drone, seconds);
		// Its weapon, run by its auto controller: the recon drone's
		// (ReconDrone: simpleFirePlan) fires all the time; the sentry's
		// (UAVDrone) at an enemy. Under EMP above level 1 the sentry's
		// controller inputs are cut (fireSentry, 0x005ca2e0).
		if (drone.weapon && drone.pulse) {
			const bool trigger = autoTrigger(drone, true);
			const bool fired = drone.weapon->tick(seconds, trigger);
			fireMessage(drone, trigger, fired);
			if (fired) {
				pulse(drone);
				autoGunFired(drone);
			}
		} else if (drone.weapon) {
			fireSentry(drone, seconds);
		}
	}
	for (const uint32_t object : lost) {
		removeDrone(object);
	}
}

// A recon drone's pulse (PulseMeterAmmoComp's fire, 0x005d9cf0): with
// pulse.fov below 0 it reaches round about, every player whose object is
// within pulse.viewDistance (+0.01) of the drone, with no line of sight
// needed. The server sends them to the drone's team with pulse.revealTime
// (seconds) to show on its minimap; the team's own are left out here.
bool GameWorld::autoTrigger(Drone& drone, bool want)
{
	const bool automatic = drone.weapon && drone.weapon->fireMode() == kFireAutomatic;
	const bool press = want && (automatic || !drone.tapped);
	drone.tapped = press;
	return press;
}

void GameWorld::pulse(const Drone& drone)
{
	const float reach = drone.pulseDistance + 0.01f;
	std::vector<int> reported;
	for (const auto& owned : m_players) {
		const Player& player = *owned;
		if (!player.alive || player.team == drone.team) {
			continue;
		}
		const world::Object* object = m_objects.find(player.vehicle ? player.vehicle : player.object);
		if (!object) {
			continue;
		}
		const physics::Vec3 at {object->position().x, object->position().y, object->position().z};
		if (physics::lengthSquared(at - drone.position) <= reach * reach) {
			float& left = m_revealed[{player.id, drone.team}];
			left = std::max(left, drone.revealTime);
			reported.push_back(player.id);
		}
	}
	// The pulse reports them as its owner's (0x005d9cf0, type 0).
	if (!reported.empty()) {
		reportBattlefieldObjects(drone.owner, reported, drone.revealTime);
	}
}

void GameWorld::reportBattlefieldObjects(int reporter, const std::vector<int>& players, float seconds, int kind)
{
	const Player* from = findPlayer(reporter);
	if (!from) {
		return;
	}
	if (m_battlefieldReports.size() < 64) {
		m_battlefieldReports.push_back({reporter, from->team, from->squad, static_cast<int>(std::lround(seconds)), kind, players});
	}
	auto& known = m_squadKnowledge[{from->team, from->squad}];
	for (const int id : players) {
		const Player* player = findPlayer(id);
		if (!player || player->team == from->team) {
			continue;
		}
		known[id] = m_time;
		if (player->vehicle) {
			for (const int occupant : vehicleOccupants(player->vehicle)) {
				if (occupant >= 0) {
					known[occupant] = m_time;
				}
			}
		}
	}
	// The squad's minimaps (the server's 0x005088f0 posts it to each of the
	// reporter's squad, the reporter alone without one; the client's
	// 0x00508590 lists it): it lasts the longest networkableHudRevealTime
	// among them; a cloak (kind 2) goes on as kind 1 when one of them has
	// networkableHudShowCloaked, else to no one; only kind 0 marks enemies
	// (so a cloak's never does), and one alive in a vehicle has the vehicle
	// listed too over 5 s. Kind 1 reveals the name tags only (m_tagReveals).
	pruneMapSpots();
	int reveal = static_cast<int>(std::lround(seconds));
	bool showCloaked = false;
	for (const auto& owned : m_players) {
		const Player& p = *owned;
		if (p.team == from->team && (from->squad == 0 ? p.id == reporter : p.squad == from->squad)) {
			reveal = std::max(reveal, p.hudRevealTime);
			showCloaked = showCloaked || p.hudShowCloaked;
		}
	}
	if (kind == 2 && showCloaked) {
		kind = 1;
	}
	if (kind == 1) {
		for (const int id : players) {
			const Player* player = findPlayer(id);
			if (!player || player->team == from->team) {
				continue;
			}
			const MapSpot spot {from->team, from->squad, reporter, id, 0, m_time + reveal};
			auto same = std::find_if(m_tagReveals.begin(), m_tagReveals.end(), [&](const MapSpot& s) {
				return s.team == spot.team && s.squad == spot.squad && s.enemy == id
					&& (s.squad != 0 || s.reporter == reporter);
			});
			if (same != m_tagReveals.end()) {
				*same = spot; // 0x100f2080: now + the seconds, even if sooner
			} else if (m_tagReveals.size() < kMapSpotLimit) {
				m_tagReveals.push_back(spot);
			}
		}
		return;
	}
	if (kind != 0) {
		return;
	}
	for (const int id : players) {
		const Player* player = findPlayer(id);
		if (player && player->team != from->team) {
			const uint32_t vehicle = player->alive && player->vehicle && reveal > 5 ? player->vehicle : 0;
			addMapSpot({from->team, from->squad, reporter, id, vehicle, m_time + reveal}, true);
		}
	}
}

void GameWorld::radioSpot(int reporter, int enemy, uint32_t value)
{
	reportBattlefieldObjects(reporter, {enemy});
	const Player* from = findPlayer(reporter);
	const Player* player = findPlayer(enemy);
	if (!from || !player || player->team == from->team) {
		return; // 0x00791faa: only an object of another team
	}
	addMapSpot({from->team, -1, reporter, player->vehicle ? -1 : enemy, player->vehicle, m_time + 12}, false);
	if (m_radioSpots.size() < 64) { // none taken without a server
		m_radioSpots.push_back({reporter, enemy, value});
	}
}

void GameWorld::pruneMapSpots()
{
	m_mapSpots.erase(std::remove_if(m_mapSpots.begin(), m_mapSpots.end(),
						 [this](const MapSpot& s) { return s.until <= m_time; }),
		m_mapSpots.end());
	m_tagReveals.erase(std::remove_if(m_tagReveals.begin(), m_tagReveals.end(),
						   [this](const MapSpot& s) { return s.until <= m_time; }),
		m_tagReveals.end());
}

// One entry per list and object, as each minimap's list is (0x00790d60
// adds an object only when 0x007800f0 doesn't find it in +0xa94, so a
// radio spot of an object already listed leaves its time be). A battlefield
// report's entry (the radar list's slot 0x20 on the client, not traced)
// takes the later end instead. The list is fed by joined clients' Spotted
// events (HostedGame::spotted), so it holds at most kMapSpotLimit entries,
// the one ending soonest giving way: a port bound, as the round's other
// client-fed lists have (the original's per-client lists are bounded by
// the objects there are).
void GameWorld::addMapSpot(const MapSpot& spot, bool refresh)
{
	pruneMapSpots();
	const int scope = spot.squad == 0 ? spot.reporter : -1;
	for (MapSpot& s : m_mapSpots) {
		if (s.team == spot.team && s.squad == spot.squad && (s.squad == 0 ? s.reporter : -1) == scope
			&& s.enemy == spot.enemy && s.vehicle == spot.vehicle) {
			if (refresh && spot.until > s.until) {
				s.until = spot.until;
				s.reporter = spot.reporter;
			}
			return;
		}
	}
	if (m_mapSpots.size() >= kMapSpotLimit) {
		m_mapSpots.erase(std::min_element(m_mapSpots.begin(), m_mapSpots.end(),
			[](const MapSpot& x, const MapSpot& y) { return x.until < y.until; }));
	}
	m_mapSpots.push_back(spot);
}

bool GameWorld::mapSpotSeenBy(const MapSpot& spot, int viewer) const
{
	const Player* me = findPlayer(viewer);
	return me && spot.until > m_time && spot.team == me->team
		&& (spot.squad < 0 || (spot.squad == 0 ? spot.reporter == viewer : spot.squad == me->squad));
}

std::vector<int> GameWorld::mapSpottedPlayers(int viewer) const
{
	std::vector<int> out;
	for (const MapSpot& spot : m_mapSpots) {
		if (spot.enemy >= 0 && mapSpotSeenBy(spot, viewer) && std::find(out.begin(), out.end(), spot.enemy) == out.end()) {
			out.push_back(spot.enemy);
		}
	}
	return out;
}

std::vector<int> GameWorld::squadReportedPlayers(int viewer) const
{
	std::vector<int> out;
	for (const auto* list : {&m_mapSpots, &m_tagReveals}) {
		for (const MapSpot& spot : *list) {
			// A squad report's entry has its squad (0: the reporter alone); a radio spot's -1.
			if (spot.squad >= 0 && spot.enemy >= 0 && mapSpotSeenBy(spot, viewer)
				&& std::find(out.begin(), out.end(), spot.enemy) == out.end()) {
				out.push_back(spot.enemy);
			}
		}
	}
	return out;
}

const world::ObjectTemplate* GameWorld::decoyOf(int player, physics::Vec3& at) const
{
	for (const Projectile& q : m_projectiles) {
		if (player < 0 || q.player != player || !q.alive || !q.settings) {
			continue;
		}
		const world::ObjectTemplate* round = m_templates.find(q.settings->name);
		if (const world::ObjectTemplate* decoy = round ? targetObjectOf(*round, 6) : nullptr) { // TTDecoy
			at = q.position;
			return decoy;
		}
	}
	return nullptr;
}

void GameWorld::squadNetworkHud(int viewer, bool& showKit, bool& showVehicle) const
{
	showKit = showVehicle = false;
	const Player* me = findPlayer(viewer);
	if (!me) {
		return;
	}
	for (const auto& owned : m_players) {
		const Player& p = *owned;
		if (p.team == me->team && (me->squad == 0 ? p.id == viewer : p.squad == me->squad)) {
			showKit = showKit || p.hudShowKit;
			showVehicle = showVehicle || p.hudShowVehicle;
		}
	}
}

std::vector<uint32_t> GameWorld::mapSpottedVehicles(int viewer) const
{
	std::vector<uint32_t> out;
	for (const MapSpot& spot : m_mapSpots) {
		if (spot.vehicle && mapSpotSeenBy(spot, viewer) && std::find(out.begin(), out.end(), spot.vehicle) == out.end()) {
			out.push_back(spot.vehicle);
		}
	}
	return out;
}

std::string GameWorld::spottedMessageOf(const world::ObjectTemplate* t)
{
	if (!t) {
		return {};
	}
	const auto it = t->settings().find("radio.spottedMessage");
	if (it == t->settings().end()) {
		return {};
	}
	std::string name = it->second;
	if (name.size() >= 2 && name.front() == '"' && name.back() == '"') {
		name = name.substr(1, name.size() - 2);
	}
	return name;
}

// The fire plan's reportEnemiesToTeam statement (AIDLL 0x100d7ff0): on its
// first execution and then each one 5 s or more after the last report
// (the AIDLL clock), IAIGame slot 0x68 (BF2142.exe 0x00895ab0) with the
// auto controller's player (the bot's slot 0xb0 then slot 8: the player
// the auto controllers' manager made for it, 0x1004d8e0, an id of 256 or
// more, Player.cpp +0x3d1) and the target's object:
// - the game's slot 0xd4 (0x0042d110, type 0x1b): the spam check (counted,
//   as he isn't the local player; a report every 5 s never reaches the
//   limit) and the target reported, as a bot's spot (BotManager::
//   spotSighting): the reporter's squad, which an auto controller's player
//   hasn't (squad 0, so no client's squad radar gets it);
// - the target's voice (slot 0xd0: its radio.spottedMessage, the kit's for
//   a soldier on foot, else its own; "spotted" without one) said by him on
//   TCTeam (slot 0x54, channel 1, no spam check): the team's players whose
//   controlled object stands hear it, the living bots among them (the
//   server's hand-out 0x004ab600, 0x004a6f70's channel 1). The rewrite's
//   sentries have no player: the message carries the team and the object.
void GameWorld::autoControllerReport(Drone& drone, const Player& target)
{
	if (drone.reportedAt != 0 && m_time <= drone.reportedAt + 5) {
		return;
	}
	drone.reportedAt = m_time;
	auto& known = m_squadKnowledge[{drone.team, 0}];
	known[target.id] = m_time;
	const auto templateOf = [this](uint32_t id) -> const world::ObjectTemplate* {
		const world::Object* o = id ? m_objects.find(id) : nullptr;
		return o ? o->objectTemplate() : nullptr;
	};
	std::string voice = target.vehicle ? spottedMessageOf(templateOf(target.vehicle)) : spottedMessageOf(templateOf(target.kitObject));
	if (voice.empty() && !target.vehicle) {
		const world::ObjectTemplate* kit = target.kitTemplate.empty() ? nullptr : m_templates.find(target.kitTemplate);
		voice = spottedMessageOf(kit);
		if (voice.empty()) {
			voice = spottedMessageOf(templateOf(target.object));
		}
	}
	if (voice.empty()) {
		voice = "spotted";
	}
	for (const auto& player : m_players) {
		if (player->team != drone.team) {
			continue;
		}
		PlayerInfo to;
		if (!playerInfo(player->id, to) || !to.heldVehicle || (player->ai && !player->alive && !player->manDown)) {
			continue;
		}
		RadioHeard heard;
		heard.receiver = player->id;
		heard.channel = 1;
		heard.voice = voice;
		heard.senderTeam = drone.team;
		heard.senderObject = drone.object;
		m_radioHeard.push_back(heard);
	}
	if (m_radioHeard.size() > 256) {
		m_radioHeard.erase(m_radioHeard.begin(), m_radioHeard.end() - 256);
	}
}

// The siren: the GenericFireArm on PIAltFire in the object's tree
// (Car_horn_Alt under eu_sentrygun and unl_drone_sentry, a SingleFireComp:
// one sound a press, looping while it is held), its fire sound at the gun.
void GameWorld::autoControllerSiren(const Drone& drone)
{
	const world::Object* object = m_objects.find(drone.object);
	if (!object || !object->objectTemplate()) {
		return;
	}
	std::vector<const world::ObjectTemplate*> open {object->objectTemplate()};
	for (size_t i = 0; i < open.size() && i < 64; ++i) {
		for (const world::ChildTemplate& child : open[i]->children()) {
			const world::ObjectTemplate* c = m_templates.find(child.name);
			if (!c) {
				continue;
			}
			const auto input = c->settings().find("fire.fireInput");
			if (sameName(c->typeName(), "GenericFireArm") && input != c->settings().end() && sameName(input->second, "PIAltFire")) {
				autoGunSound(drone, c->name(), -1, true);
				return;
			}
			open.push_back(c);
		}
	}
}

// A fire sound (0x005c3cb0 -> 0x005dbdc0) from a gun no player of the round's
// holds, a drone's or a deployed sentry's.
void GameWorld::autoGunSound(const Drone& drone, const std::string& weapon, int fireMode, bool altFire)
{
	WeaponSoundEvent e {WeaponSoundEvent::Fire, -1, drone.object, weapon, drone.position, fireMode};
	e.altFire = altFire;
	m_weaponSounds.push_back(std::move(e));
	if (m_weaponSounds.size() > 256) {
		m_weaponSounds.erase(m_weaponSounds.begin(), m_weaponSounds.end() - 256);
	}
}

// Its gun's round (a recon drone's pulse too): the sound any firearm's makes,
// whoever holds the trigger, and the fire's event 0 to the gun's children
// (0x005f31d0), its muzzle bundles.
void GameWorld::autoGunFired(const Drone& drone)
{
	const world::Object* object = m_objects.find(drone.object);
	const world::ObjectTemplate* gun = object ? autoControlledGun(*object->objectTemplate(), nullptr) : nullptr;
	if (!gun) {
		return;
	}
	if (drone.weapon->fireSoundThisTick()) {
		autoGunSound(drone, gun->name(), drone.weapon->fireMode());
	}
	if (auto& fires = m_objectWeaponFires[drone.object]; fires.size() < 8) {
		fires.push_back({gun->name(), {}});
	}
}

bool GameWorld::squadKnows(int team, int squad, int player) const
{
	const auto it = m_squadKnowledge.find({team, squad});
	if (it == m_squadKnowledge.end()) {
		return false;
	}
	const auto at = it->second.find(player);
	return at != it->second.end() && m_time - at->second < kSquadKnowledgeTime;
}

// The sentry drone's gun (unl_drone_sentry_FireArm: 600 a minute, rounds
// of 10 falling to 5 from 15 to 40 m) aimed by its auto controller
// (UAVDrone). Without a target the ScanForEnemies statement (AIDLL
// 0x100f9a90, 0x100f9cf0) turns the camera's yaw (an unlimited bundle:
// round and round one way) by scanningSpeed x 30 radians a second. It
// sees in a frustum of fov (90 degrees: +-45 about the gun's facing each
// way) out to viewDistance / cos(fov / 2) (0x100feea0): enemy soldiers
// on foot in line of sight, cloaked ones within
// discoverCloakedEnemiesDistance (8 m), never its deployer
// (neverAttackDeployer). With onlyAttackNetworkBattlefieldObjects
// (0x100ea470) one counts only when the owner's squad had it reported in
// the last 3 s (squadKnows; an owner without a squad attacks anyone). A
// target out of sight for targetLostTimeout (0.25 s) is dropped. While
// tracking, the yaw turns at most maxTrackingInput (1) x the bundle's 250
// degrees a second; the gun fires once it points within 2 degrees (the
// rewrite's gate; the fire plan's own is the bots' aim gate).
void GameWorld::fireSentry(Drone& drone, float seconds)
{
	const AutoControl& control = drone.control ? *drone.control : kUavDrone;
	const float half = control.fov * 0.5f * 3.14159265f / 180.0f;
	const float far = control.viewDistance / std::cos(half);
	const Player* ownerPlayer = findPlayer(drone.owner);
	const int ownerSquad = ownerPlayer ? ownerPlayer->squad : 0;
	const auto visible = [&](const Player& player, physics::Vec3& chest, bool inView) {
		if (!player.alive || player.vehicle || player.team == drone.team
			|| (control.neverAttackDeployer && player.id == drone.owner)) {
			return false;
		}
		const world::Object* soldier = m_objects.find(player.object);
		if (!soldier) {
			return false;
		}
		chest = {soldier->position().x, soldier->position().y + 1.3f, soldier->position().z};
		const physics::Vec3 d = chest - drone.position;
		const float flat = std::sqrt(d.x * d.x + d.z * d.z);
		const float depth = d.x * std::sin(drone.gunYaw) + d.z * std::cos(drone.gunYaw);
		if (inView && (depth <= 0.01f || depth > far || std::fabs(std::remainder(std::atan2(d.x, d.z) - drone.gunYaw, 6.2831853f)) > half
			|| std::fabs(std::atan2(d.y, flat)) > half)) {
			return false;
		}
		if (player.cloaked && physics::lengthSquared(d) > control.discoverCloaked * control.discoverCloaked) {
			return false;
		}
		if (control.onlyAttackNetworkBattlefieldObjects && ownerSquad != 0 && !squadKnows(drone.team, ownerSquad, player.id)) {
			return false;
		}
		return lineOfSight(drone.position, chest, drone.object);
	};
	physics::Vec3 aim;
	const Player* best = nullptr;
	if (const Player* held = drone.target >= 0 ? findPlayer(drone.target) : nullptr) {
		if (visible(*held, aim, false)) {
			best = held;
			drone.targetSeenAt = static_cast<float>(m_time);
		} else if (m_time - drone.targetSeenAt > control.targetLostTimeout || !held->alive) {
			drone.target = -1;
		}
	} else {
		drone.target = -1;
	}
	if (drone.target < 0) {
		float bestDistance = far * far;
		for (const auto& owned : m_players) {
			physics::Vec3 chest;
			if (!visible(*owned, chest, true)) {
				continue;
			}
			const float distance = physics::lengthSquared(chest - drone.position);
			if (distance < bestDistance) {
				best = owned.get();
				bestDistance = distance;
				aim = chest;
			}
		}
		if (best) {
			drone.target = best->id;
			drone.targetSeenAt = static_cast<float>(m_time);
			// The fire plan's trigger starts reactionTime on (AIDLL
			// 0x100777a0: an auto controller's delay is its template's
			// +0x18, BAPATrigger 0x100d3110's +0x28 = now + delay).
			drone.fireFrom = static_cast<float>(m_time) + control.reactionTime;
			// A new plan: its siren and report statements start afresh.
			drone.planFrom = static_cast<float>(m_time);
			drone.reportedAt = 0;
		}
	}
	// Under EMP (the PlayerControlObject's input filter 0x005ca2e0): an
	// auto-controlled one (setAutoControllerTemplateName, UAVDrone on the
	// sentry) has every input its controller gives cut above level 1: the
	// look (PIMouseLookX) and PIFire too. The gun neither turns nor fires.
	const world::Object* droneObject = m_objects.find(drone.object);
	const world::ObjectTemplate* droneTemplate = droneObject ? droneObject->objectTemplate() : nullptr;
	const bool autoControlled = droneTemplate && droneTemplate->settings().count("autoControllerTemplateName")
		&& !droneTemplate->settings().at("autoControllerTemplateName").empty();
	// Flipping out (the bot's slot 0x280, AIDLL 0x10097d60): an auto
	// controller whose object's health (its armour's slot 0x10, the share
	// of maxHitPoints) is under flipOutAtHealth (template +0x30; the
	// sentry gun's 0.25) takes no target (the targets' loop 0x10075fb0
	// scores none) and the scan statement (0x100f9cf0) holds PIFire and
	// PIAltFire at 1 and the yaw bundle's input at -1: the gun spins at
	// its full speed and fires wherever it points.
	bool flipping = false;
	if (control.flipOutAtHealth > 0 && droneTemplate) {
		const float most = number(*droneTemplate, "armor.maxHitPoints", 0);
		const auto hp = m_hitPoints.find(drone.object);
		flipping = most > 0 && hp != m_hitPoints.end() && hp->second / most < control.flipOutAtHealth;
	}
	// The plan's report (not an input: EMP doesn't stop it).
	if (!flipping && control.reportEnemiesToTeam) {
		if (const Player* target = drone.target >= 0 ? findPlayer(drone.target) : nullptr) {
			autoControllerReport(drone, *target);
		}
	}
	if (autoControlled && std::ceil(drone.empLevel) > 1) {
		drone.gunDeviation.update(false);
		drone.weapon->tick(seconds, autoTrigger(drone, false));
		fireMessage(drone, false, false);
		drone.altFireHeld = false;
		return;
	}
	// PIAltFire: held by the siren's statement (0x100d80f0) for the plan's
	// first second, and by the flip-out (0x100f9cf0); the siren sounds as
	// it is pressed.
	const bool altFire = flipping || (control.useSiren && drone.target >= 0 && m_time - drone.planFrom < 1.0);
	if (altFire && !drone.altFireHeld) {
		autoControllerSiren(drone);
	}
	drone.altFireHeld = altFire;
	if (flipping) {
		drone.target = -1;
		best = nullptr;
		drone.gunYaw = std::remainder(drone.gunYaw - control.yawSpeed * 3.14159265f / 180.0f * seconds, 6.2831853f);
		aim = drone.position + physics::Vec3 {std::sin(drone.gunYaw), 0, std::cos(drone.gunYaw)} * 50.0f;
	}
	bool onTarget = flipping;
	if (best) {
		const float want = std::atan2(aim.x - drone.position.x, aim.z - drone.position.z);
		const float error = std::remainder(want - drone.gunYaw, 6.2831853f);
		const float most = control.yawSpeed * 3.14159265f / 180.0f * seconds;
		drone.gunYaw += std::clamp(error, -most, most);
		onTarget = std::fabs(error) <= most + 2 * 3.14159265f / 180.0f;
		// Its pitch bundle tilts the guns to the target within the bundle's
		// limits at its speed x maxTrackingInput (held while it scans).
		if (drone.pitchSpeed != 0) {
			const float across = std::hypot(aim.x - drone.position.x, aim.z - drone.position.z);
			const float down = std::atan2(drone.position.y - aim.y, across) * 57.29578f;
			const float step = std::fabs(drone.pitchSpeed) * control.maxTrackingInput * seconds;
			const float want = std::clamp(down, drone.pitchMin, drone.pitchMax);
			drone.gunPitch += std::clamp(want - drone.gunPitch, -step, step);
		}
	} else if (!flipping) {
		drone.gunYaw = std::remainder(drone.gunYaw + control.scanningSpeed * 30 * seconds, 6.2831853f);
	}
	// checkLineOfFire (template +0x28): the fire plan's condition 0x100db150
	// tests an auto controller's line only with it set (both shipped ones
	// do), through 0x100dad90: no teammate's soldier on foot (the AI
	// players of the bot's team whose controlled object is a soldier,
	// neither the bot's nor the target's) within 0.5 + 0.02 t of the line
	// from the gun to the target's position, 0 <= t <= its length; a
	// cloaked one (the adaptor's slot 0x90, 0x008a5230: player +0x3d4 at
	// most 0.4) only within discoverCloakedEnemiesDistance of the gun.
	// The second's hold for a teammate within 5 m is a soldier bot's only.
	bool blocked = false;
	if (best && control.checkLineOfFire) {
		const world::Object* targetBody = m_objects.find(best->object);
		const physics::Vec3 to = targetBody ? physics::Vec3 {targetBody->position().x, targetBody->position().y, targetBody->position().z} : aim;
		blocked = teammateInLineOfFire(drone.position, to, drone.team, control.discoverCloaked, best->id);
	}
	const bool want = flipping || (onTarget && !blocked && m_time >= drone.fireFrom);
	drone.gunDeviation.update(want); // the auto controller holds the trigger while on target
	const bool trigger = autoTrigger(drone, want);
	const bool fired = drone.weapon->tick(seconds, trigger);
	fireMessage(drone, trigger, fired);
	if (!fired || !onTarget || !drone.projectile) {
		return;
	}
	physics::Vec3 direction = aim - drone.position;
	direction = direction * (1.0f / std::sqrt(physics::lengthSquared(direction)));
	const world::Object* object = m_objects.find(drone.object);
	const world::ObjectTemplate* gun = object ? autoControlledGun(*object->objectTemplate(), nullptr) : nullptr;
	// The round strays by the gun's deviation component (0x005f5540): two
	// normal numbers x (minDev + the firing's build-up) x 0.01 x its
	// velocity, along its up and right; the round adds to the build-up.
	const float deviation = gun ? drone.gunDeviation.deviation() : 0;
	drone.gunDeviation.fired();
	if (deviation > 0.01f) {
		const physics::Vec3 right = physics::lengthSquared(physics::Vec3 {direction.z, 0, -direction.x}) > 1e-8f
			? physics::Vec3 {direction.z, 0, -direction.x} * (1 / std::sqrt(direction.z * direction.z + direction.x * direction.x))
			: physics::Vec3 {1, 0, 0};
		const physics::Vec3 up = physics::cross(direction, right);
		const float alongUp = m_gaussian.next(m_random), alongRight = m_gaussian.next(m_random);
		direction = deviateVelocity(direction, right, up, 1, deviation, alongUp, alongRight);
		direction = direction * (1 / std::sqrt(physics::lengthSquared(direction)));
	}
	const float yaw = std::atan2(direction.x, direction.z);
	Projectile p;
	p.origin = drone.position + direction * 0.5f;
	p.position = p.origin;
	const Body* carrier = findBody(drone.object);
	p.velocity = launchVelocity(carrier ? carrier->reportedVelocity : physics::Vec3 {}, direction * drone.weapon->settings().velocity);
	p.heading = direction;
	p.settings = drone.projectile;
	p.timeLeft = drone.projectile->timeToLive.sample(m_random);
	p.shooter = drone.object;
	p.player = drone.owner;
	p.autoController = true;
	p.team = drone.team;
	p.yaw = yaw * 57.29578f;
	if (!p.settings->tracerGeometry.empty() && drone.weapon->takeTracer(p.settings->tracerInterval)) {
		p.tracer = true;
		p.tracerStart = p.origin;
	}
	p.serial = ++m_projectileSerial;
	m_projectiles.push_back(p);
	autoGunFired(drone);
}

bool GameWorld::autoTriggerHeld(uint32_t object, int gun, bool altFire) const
{
	for (const std::vector<Drone>* list : {&m_drones, &m_sentryGuns, &m_remoteAutoGuns}) {
		for (const Drone& drone : *list) {
			if (drone.object == object) {
				return altFire ? drone.altFireHeld : drone.tapped;
			}
		}
	}
	return std::any_of(m_seatControllers.begin(), m_seatControllers.end(), [&](const SeatController& c) {
		return c.vehicle == object && c.seat == gun && c.driving && c.tapped;
	}) || std::any_of(m_remoteAutoSeats.begin(), m_remoteAutoSeats.end(), [&](const RemoteAutoSeat& s) {
		return s.vehicle == object && s.seat == gun && s.held;
	});
}

std::map<std::pair<uint32_t, int>, int> GameWorld::autoFires() const
{
	std::map<std::pair<uint32_t, int>, int> held;
	for (const std::vector<Drone>* list : {&m_drones, &m_sentryGuns}) {
		for (const Drone& drone : *list) {
			// A tap counts as its round goes (the fire component's state,
			// 0x005c1b60), not each try between the rounds.
			const bool fire = drone.weapon && drone.tapped
				&& (drone.weapon->fireMode() == kFireAutomatic || drone.weapon->firedThisTick());
			if (fire || drone.altFireHeld) {
				held[{drone.object, -1}] = (fire ? 1 : 0) | (drone.altFireHeld ? 2 : 0);
			}
		}
	}
	for (const Drone& silo : m_remoteAutoGuns) {
		if (silo.tapped) {
			held[{silo.object, -1}] = 1;
		}
	}
	for (const SeatController& c : m_seatControllers) {
		// The fire component's state (0x005d5b90): up from the press, over
		// the spin-up and a whole burst, to the last round's interval. A
		// person in the seat has their own fire state on the wire.
		const Body* body = c.driving ? findBody(c.vehicle) : nullptr;
		const size_t seat = static_cast<size_t>(c.seat);
		if (body && seat < body->guns.size() && body->guns[seat].weapon && body->guns[seat].weapon->cycling()) {
			held[{c.vehicle, c.seat}] = 1;
		}
	}
	return held;
}

void GameWorld::remoteAutoFire(uint32_t object, bool fire, bool altFire, int seat)
{
	if (seat >= 0) {
		auto gun = std::find_if(m_remoteAutoSeats.begin(), m_remoteAutoSeats.end(),
			[&](const RemoteAutoSeat& s) { return s.vehicle == object && s.seat == seat; });
		if (gun == m_remoteAutoSeats.end()) {
			gun = m_remoteAutoSeats.insert(gun, {object, seat});
		}
		gun->presses += fire && !gun->held;
		gun->held = fire;
		return;
	}
	auto it = std::find_if(m_remoteAutoGuns.begin(), m_remoteAutoGuns.end(), [object](const Drone& d) { return d.object == object; });
	const world::Object* placed = m_objects.find(object);
	float height = 0;
	const world::ObjectTemplate* gun = placed ? autoControlledGun(*placed->objectTemplate(), &height) : nullptr;
	if (!gun) {
		return;
	}
	if (it == m_remoteAutoGuns.end()) {
		it = m_remoteAutoGuns.emplace(it);
		it->object = object;
		it->gunHeight = height;
	}
	it->position = {placed->position().x, placed->position().y + height, placed->position().z};
	if (fire && !it->tapped) {
		it->pressed = true;
		it->weapon = std::make_unique<FireArm>(FireArmSettings::fromTemplate(*gun)); // the server's was ready
	}
	if (altFire && !it->altFireHeld) {
		autoControllerSiren(*it);
	}
	it->tapped = fire;
	it->altFireHeld = altFire;
}

void GameWorld::stepRemoteAutoGuns(float seconds)
{
	m_remoteAutoSeats.erase(std::remove_if(m_remoteAutoSeats.begin(), m_remoteAutoSeats.end(),
		[this](const RemoteAutoSeat& s) { return !m_objects.find(s.vehicle); }), m_remoteAutoSeats.end());
	for (auto it = m_remoteAutoGuns.begin(); it != m_remoteAutoGuns.end();) {
		// A tap's press and release can come together: its round goes all the same.
		const bool trigger = std::exchange(it->pressed, false) || it->tapped;
		const world::Object* placed = m_objects.find(it->object);
		if (!placed || (!trigger && !it->altFireHeld)) {
			it = m_remoteAutoGuns.erase(it);
			continue;
		}
		it->position = {placed->position().x, placed->position().y + it->gunHeight, placed->position().z}; // a drone flies on
		// With a fire.fireLaunchDelay (a silo's) event 0 goes out at the press
		// too (0x005d4d80), as the sound does, then with the round.
		if (trigger && (it->weapon->tick(seconds, true) || it->weapon->fireSoundThisTick())) {
			autoGunFired(*it);
		}
		++it;
	}
}

// checkLineOfFire's test (0x100dad90): a teammate's soldier on foot, not
// the target, within 0.5 + 0.02 t of the line from `from` to `to`, 0 <= t
// <= its length; a cloaked one only within discoverCloaked of `from`.
bool GameWorld::teammateInLineOfFire(const physics::Vec3& from, const physics::Vec3& to, int team, float discoverCloaked,
	int targetPlayer) const
{
	const physics::Vec3 line = to - from;
	const float length = std::sqrt(physics::lengthSquared(line));
	const physics::Vec3 along = length > 0.0001f ? line * (1 / length) : line;
	for (const auto& mate : m_players) {
		if (!mate->alive || mate->vehicle || mate->team != team || mate->id == targetPlayer) {
			continue;
		}
		const world::Object* body = m_objects.find(mate->object);
		if (!body) {
			continue;
		}
		const physics::Vec3 rel = physics::Vec3 {body->position().x, body->position().y, body->position().z} - from;
		if (mate->cloaked && physics::lengthSquared(rel) > discoverCloaked * discoverCloaked) {
			continue;
		}
		const float t = physics::dot(rel, along);
		const float radius = 0.5f + 0.02f * t;
		if (t >= 0 && t <= length && physics::lengthSquared(rel - along * t) < radius * radius) {
			return true;
		}
	}
	return false;
}

// The gun's DefaultAnimationComp (vtables 0x00973120 / 0x00973080, made by
// 0x005e12e0 with the template 0x005e1260: useShiftAnimation +0x10,
// loopingFire +0x1c) is handed the deployable's animation system
// (0x0063ce30: each weapon of the control object above it, interface
// 0xc49e, component 0xc502, slot 0x8c 0x007a73e0). Each shot (the
// firearm's fire 0x005c3cb0 -> slot 0x38 0x005e0f30) sets message 1 with
// loopingFire (system slot 0x2c), else pulses it (slot 0x30); the
// trigger's release (0x005c1010 -> slot 0x30 0x005e0f60, not for the
// altFire input) clears it. eu_sentrygun's gun has loopingFire 1, so its
// "still" switch takes "fire" from the first round until the trigger
// lets go.
void GameWorld::fireMessage(Drone& drone, bool trigger, bool fired)
{
	if (!drone.animated) {
		return;
	}
	drone.firePulse = fired && !drone.loopingFire; // seen by the next tick's animation step
	if (fired && drone.loopingFire) {
		drone.fireHeld = true;
	}
	if (!trigger) {
		drone.fireHeld = false;
	}
}

// Message 1 for an auto-controlled gun's object (fireMessage): held, and
// pulsed into `pulses`.
uint32_t GameWorld::gunMessages(uint32_t object, uint32_t& pulses) const
{
	for (const std::vector<Drone>* list : {&m_drones, &m_sentryGuns}) {
		for (const Drone& drone : *list) {
			if (drone.object == object) {
				pulses |= drone.firePulse ? 1u : 0u;
				return drone.fireHeld ? 1u : 0u;
			}
		}
	}
	return 0;
}

// An auto-controlled object's gun: the first GenericFireArm of its tree
// (depth first, in the children's order) on PIFire (fire.fireInput); the
// siren beside it (Car_horn_Alt under eu_sentrygun and unl_drone_sentry)
// is on PIAltFire. `height` takes the sum of the child positions' y down
// to it.
const world::ObjectTemplate* GameWorld::autoControlledGun(const world::ObjectTemplate& t, float* height) const
{
	const world::ObjectTemplate* gun = nullptr;
	const std::function<bool(const world::ObjectTemplate&, float, int)> find = [&](const world::ObjectTemplate& at, float y, int depth) {
		for (const world::ChildTemplate& child : at.children()) {
			const world::ObjectTemplate* c = depth < 8 ? m_templates.find(child.name) : nullptr;
			if (!c) {
				continue;
			}
			const float here = y + child.position.y;
			const auto input = c->settings().find("fire.fireInput");
			if (sameName(c->typeName(), "GenericFireArm") && (input == c->settings().end() || sameName(input->second, "PIFire"))) {
				gun = c;
				if (height) {
					*height = here;
				}
				return true;
			}
			if (find(*c, here, depth + 1)) {
				return true;
			}
		}
		return false;
	};
	find(t, 0, 0);
	return gun;
}

// Where a squad leader's drone holds, against its owner's feet. The detonator's
// ParentTargetComp (its init, 0x005e3920) takes the first TargetObject of the
// carrying soldier's tree (0x005c63b0) as the target the drone's ForceObject
// follows, so the drone holds over that child (the soldiers' UAVTarget, 1.5 m
// over the physics origin, the same standing or prone), not over the origin
// (a metre over the feet, 0x005f0a00), which is where it holds with no such
// child (a carrier without one).
// shortcut: child rotations are not applied; no shipped soldier turns the
// child, upgrade if a mod does.
physics::Vec3 GameWorld::carrierTargetOffset(const world::ObjectTemplate& carrier) const
{
	const physics::Vec3 origin {0, 1.0f, 0};
	physics::Vec3 found = origin;
	const std::function<bool(const world::ObjectTemplate&, const physics::Vec3&, int)> walk = [&](const world::ObjectTemplate& at,
																								   const physics::Vec3& placed, int depth) {
		for (const world::ChildTemplate& child : at.children()) {
			const world::ObjectTemplate* c = depth < 8 ? m_templates.find(child.name) : nullptr;
			if (!c) {
				continue;
			}
			const physics::Vec3 here = placed + physics::Vec3 {child.position.x, child.position.y, child.position.z};
			if (sameName(c->typeName(), "TargetObject")) {
				found = origin + here;
				return true;
			}
			if (walk(*c, here, depth + 1)) {
				return true;
			}
		}
		return false;
	};
	walk(carrier, {}, 0);
	return found;
}

// The bundles of a drone's or sentry's parts that move (partPose). Above the
// auto controller's gun: the outermost RotationalBundle whose maxSpeed has a
// yaw (x) component is the one its yaw turns, the innermost with a pitch (y)
// component the one its pitch tilts, as a seat's yawBundle and pitchBundle
// are (unl_drone_sentry_cam over unl_drone_sentry_guns; eu_sentrygun's
// EU_Sentrygun_rotation and EU_Sentrygun_gun). Anywhere in the tree, a
// bundle with startAutoRotateOnEnter spins from the start: the auto
// controller is what enters the object (the rotor).
void GameWorld::setUpDroneParts(const world::ObjectTemplate& t, Drone& drone) const
{
	const world::ObjectTemplate* gun = autoControlledGun(t, nullptr);
	std::vector<const world::ObjectTemplate*> bundles; // above the gun, outermost first
	const std::function<bool(const world::ObjectTemplate&, int)> toGun = [&](const world::ObjectTemplate& at, int depth) {
		for (const world::ChildTemplate& child : at.children()) {
			const world::ObjectTemplate* c = depth < 8 ? m_templates.find(child.name) : nullptr;
			if (!c) {
				continue;
			}
			if (c == gun) {
				return true;
			}
			const bool bundle = sameName(c->typeName(), "RotationalBundle");
			if (bundle) {
				bundles.push_back(c);
			}
			if (toGun(*c, depth + 1)) {
				return true;
			}
			if (bundle) {
				bundles.pop_back();
			}
		}
		return false;
	};
	const auto speedOf = [](const world::ObjectTemplate& b) {
		const auto speed = b.settings().find("maxSpeed");
		return speed == b.settings().end() ? physics::Vec3 {} : parseVec3(speed->second);
	};
	if (gun && toGun(t, 0)) {
		for (const world::ObjectTemplate* b : bundles) {
			if (speedOf(*b).x != 0) {
				drone.yawBundle = b->name();
				break;
			}
		}
		for (auto it = bundles.rbegin(); it != bundles.rend(); ++it) {
			if (const float speed = speedOf(**it).y; speed != 0) {
				const auto low = (*it)->settings().find("minRotation"), high = (*it)->settings().find("maxRotation");
				if (low != (*it)->settings().end() && high != (*it)->settings().end()
					&& parseVec3(low->second).y < parseVec3(high->second).y) {
					drone.pitchMin = parseVec3(low->second).y;
					drone.pitchMax = parseVec3(high->second).y;
				}
				drone.pitchBundle = (*it)->name();
				drone.pitchSpeed = speed;
				break;
			}
		}
	}
	const std::function<void(const world::ObjectTemplate&, int)> spins = [&](const world::ObjectTemplate& at, int depth) {
		for (const world::ChildTemplate& child : at.children()) {
			const world::ObjectTemplate* c = depth < 8 ? m_templates.find(child.name) : nullptr;
			if (!c) {
				continue;
			}
			if (sameName(c->typeName(), "RotationalBundle") && number(*c, "startAutoRotateOnEnter", 0) != 0) {
				Drone::Spin spin;
				spin.bundle = c->name();
				const physics::Vec3 speed = speedOf(*c);
				const auto accel = c->settings().find("acceleration");
				const physics::Vec3 a = accel == c->settings().end() ? physics::Vec3 {} : parseVec3(accel->second);
				const float speeds[3] = {speed.x, speed.y, speed.z}, accels[3] = {a.x, a.y, a.z};
				for (int axis = 0; axis < 3; ++axis) {
					spin.axes[axis].maxSpeed = speeds[axis];
					spin.axes[axis].acceleration = accels[axis];
				}
				drone.spins.push_back(std::move(spin));
			}
			spins(*c, depth + 1);
		}
	};
	spins(t, 0);
}

// The auto-rotating bundles run up to their speed at their acceleration, input 1.
void GameWorld::stepDroneParts(Drone& drone, float seconds)
{
	for (Drone::Spin& spin : drone.spins) {
		for (int axis = 0; axis < 3; ++axis) {
			if (spin.axes[axis].maxSpeed != 0) {
				rotationAxisStep(spin.axes[axis], 1.0f, seconds, spin.angle[axis], spin.rate[axis]);
			}
		}
	}
}

// A deployed sentry gun (Unl_Deployer_Sentrygun's eu_sentrygun,
// setAutoControllerTemplateName SentryGun): its PlayerControlObject is
// run by the SentryGun auto controller as the sentry drone's is by
// UAVDrone (fireSentry), from where it was set down. Its gun is the
// GenericFireArm in its tree, at the sum of the child positions down to
// it (eu_sentrygun: 0.41 m over its origin).
void GameWorld::addSentryGun(const Player& player, const world::Object& placed)
{
	const world::ObjectTemplate* t = placed.objectTemplate();
	if (!t || !isSentryGun(*t)) {
		return;
	}
	float gunHeight = 0;
	const world::ObjectTemplate* gun = autoControlledGun(*t, &gunHeight);
	if (!gun) {
		return;
	}
	Drone sentry;
	sentry.object = placed.id();
	sentry.owner = player.id;
	sentry.team = player.team;
	sentry.control = &kSentryGun;
	sentry.stationary = true;
	sentry.gunHeight = gunHeight;
	sentry.position = physics::Vec3 {placed.position().x, placed.position().y + sentry.gunHeight, placed.position().z};
	sentry.yaw = placed.rotation().x;
	sentry.gunYaw = sentry.yaw * 3.14159265f / 180.0f;
	setUpDroneParts(*t, sentry);
	const FireArmSettings settings = FireArmSettings::fromTemplate(*gun);
	sentry.weapon = std::make_unique<FireArm>(settings);
	sentry.gunDeviation = DeviationBuildUp::fromTemplate(*gun);
	sentry.projectile = projectileFor(settings.projectileTemplate);
	const auto& components = gun->components();
	sentry.animated = std::find_if(components.begin(), components.end(), [](const std::string& c) {
		return sameName(c, "DefaultAnimationComp");
	}) != components.end();
	sentry.loopingFire = flag(*gun, "animation.loopingFire", false);
	m_sentryGuns.erase(std::remove_if(m_sentryGuns.begin(), m_sentryGuns.end(),
						   [&](const Drone& d) { return d.object == sentry.object; }),
		m_sentryGuns.end());
	m_sentryGuns.push_back(std::move(sentry));
}

// Each deployed sentry gun: gone with its object (shot to pieces, taken
// back, the owner's new one); its EMP level falls as a drone's; its auto
// controller aims and fires (fireSentry).
void GameWorld::stepSentryGuns(float seconds)
{
	for (auto it = m_sentryGuns.begin(); it != m_sentryGuns.end();) {
		const world::Object* object = m_objects.find(it->object);
		const auto hp = m_hitPoints.find(it->object);
		if (!object || (hp != m_hitPoints.end() && hp->second <= 0)) {
			it = m_sentryGuns.erase(it);
			continue;
		}
		Drone& sentry = *it++;
		stepDroneParts(sentry, seconds);
		const world::ObjectTemplate* t = object->objectTemplate();
		if (sentry.empLevel > 0) {
			sentry.empLevel = std::max(0.0f, sentry.empLevel - seconds / (t ? number(*t, "armor.empLevelTime", 5) : 5));
		}
		sentry.position = physics::Vec3 {object->position().x, object->position().y + sentry.gunHeight, object->position().z};
		if (sentry.weapon) {
			fireSentry(sentry, seconds);
		}
	}
}

// The spawn's hand-over (BF2142.exe 0x004a98c0, from the spawner's
// 0x004ab8a0): each PlayerControlObject of the vehicle's seat list (its
// root's vt+0x64) whose template names an auto controller (template
// +0x298 slot 0x110) goes to the manager's add (slot 8, AIDLL 0x1004dba0),
// which takes the template by name (0x10033a80) and, the manager running,
// activates it (0x1004d8e0): the Titans' gun hubs in Project Remaster. The
// silos, the drones and the deployed sentry guns keep their own paths.
// The activation enters the bot only with operatesAlone (+1, the bot's
// active flag); else it waits for a player in another of the vehicle's
// seats, which isn't done here.
void GameWorld::registerSeatControllers(const world::Object& vehicle)
{
	const world::ObjectTemplate* t = vehicle.objectTemplate();
	if (!t || !autoControllerTemplate || integer(*t, "isMissileSilo", 0) != 0) {
		return;
	}
	const VehicleLayout& layout = vehicleLayout(*t);
	for (size_t seat = 0; seat < layout.seats.size(); ++seat) {
		const world::ObjectTemplate* pco = m_templates.find(layout.seats[seat].name);
		const auto name = pco ? pco->settings().find("autoControllerTemplateName") : t->settings().end();
		if (!pco || name == pco->settings().end() || name->second.empty()) {
			continue;
		}
		const bool held = std::any_of(m_seatControllers.begin(), m_seatControllers.end(),
			[&](const SeatController& c) { return c.vehicle == vehicle.id() && c.seat == static_cast<int>(seat); });
		SeatController c;
		if (held || !autoControllerTemplate(name->second, pco->name(), c.control) || !c.control.operatesAlone) {
			continue;
		}
		c.vehicle = vehicle.id();
		c.seat = static_cast<int>(seat);
		c.player = std::make_unique<Player>();
		c.player->id = -1; // no player of the round's: its rounds credit no one, as the silos'
		c.player->name = "AutoController";
		c.player->ai = true;
		c.player->alive = true;
		m_seatControllers.push_back(std::move(c));
	}
}

// The target choice's limit (AIDLL 0x10075fb0 -> 0x100cf780, the
// ControlInfo's slot 0x78 -> 0x74): the way to the target against the up and
// the forward of the seat's camera at rest (ControlInfo +0x7c, 0x00892140:
// the camera in its PlayerControlObject as the first one is made), within
// the camera-relative pitches (down positive), then yaws; a pair of zeros
// lets every way through. The choice asks it of no gun with a Mobile plug-in,
// nor of one whose AI object is ITAir and not ITHelicopter (freeAim).
bool GameWorld::seatAimAllowed(const AutoControl& control, const physics::Vec3& way, const physics::Mat3& rest)
{
	if (control.freeAim) {
		return true;
	}
	const float length = std::sqrt(physics::lengthSquared(way));
	if (length * length < 1.1920929e-7f) { // 0x004481a0 makes no unit of it
		return false;
	}
	if (control.cameraMinPitch != 0 || control.cameraMaxPitch != 0) {
		const float pitch = -std::asin(std::clamp(rest.untransform(way).y / length, -1.0f, 1.0f));
		if (pitch < control.cameraMinPitch || pitch > control.cameraMaxPitch) {
			return false;
		}
	}
	if (control.cameraMinYaw == 0 && control.cameraMaxYaw == 0) {
		return true;
	}
	// 0x008a49f0 takes the arc of the world's ground parts of two 3D unit vectors as they are, so a steep way
	// reads wider behind the gun: 100 degrees round and 20 down is 112. Its half turn (0x009d742c) is a float,
	// 4e-8 over acos(0): straight behind reads 180, not 0.
	const float c = std::cos(control.dofRotationOffset), s = std::sin(control.dofRotationOffset);
	const physics::Vec3 f = rest.transform({0, 0, 1});
	const float ax = c * f.x + s * f.z, az = c * f.z - s * f.x;
	const double side = (static_cast<double>(az) * way.x - static_cast<double>(ax) * way.z) / length;
	double yaw = 1.5707964f - std::acos(std::clamp(side, -1.0, 1.0));
	if (static_cast<double>(ax) * way.x + static_cast<double>(az) * way.z < 0) {
		yaw = (yaw > 0 ? 3.1415927f : -3.1415927f) - yaw;
	}
	return yaw >= control.cameraMinYaw && yaw <= control.cameraMaxYaw;
}

// A seat's auto controller (an AIDLL bot, 0x100c8d20 with its +0x264 set)
// drives the seat's inputs through the seat's own update (stepGunner):
//   - sensing (0x100ed700): enemy players within viewDistance of the gun
//     (+0x10, the agent's +0xbc), in a frustum of fov (+0xc) about its aim
//     (0x100feea0), in line of sight; a cloaked one within
//     discoverCloakedEnemiesDistance (+0x2c); a player in a vehicle by the
//     vehicle;
//   - the target (BBFire, 0x10075fb0): the weapon's strength against the
//     target's type x max(0, 1 - d / (1.2 maxRange)), the best one,
//     another taking over at 1.2 times the current's; one out of sight for
//     targetLostTimeout (+0x1c) is dropped, and so, at the next choice, is
//     one outside the gun's camera-relative limits (seatAimAllowed): the
//     choice asks them of where a target is now (its pose, slot 0x38, on the
//     sensed point), in sight or not, the current one's too;
//   - the aim (0x100e5820): yaw and pitch, each input at most
//     maxTrackingInput (+0x24) while tracking, the yaw's scanningInputScale
//     (+0x34) while scanning (0x100f9a90 / 0x100f9cf0: the point moves on
//     at scanningSpeed, +4, and turns at the bundle's limits);
//   - the trigger (0x100777a0 / BAPATrigger 0x100d3110): reactionTime
//     (+0x18) after the target is taken, held for an automatic gun and
//     tapped otherwise; with checkLineOfFire (+0x28) not through a
//     teammate (0x100db150).
// A person who enters the seat takes it over (allowTakeOver, +0x22, read
// by the seat search 0x005a98e0 through the manager's slot 0x40): the
// manager takes the AI player out and stops the bot (slot 0x38,
// 0x1004d470 -> 0x1004d140) and puts it back as they leave (slot 0x3c,
// 0x1004d500). With autoControllerTemplateName the seat's input filter
// cuts every input above EMP level 1 (0x005ca2e0, driverInputScale).
// The lead is the AI's ballistic solver (AI/Ballistics.h, 0x100fa060 /
// 0x100fa6f0: the round's speed, drag and gravity, the high arc for an
// indirect weapon), as the gunner bots' turret aim (0x100d9a60) takes it:
// the Titans' ground cannons (75 m/s, gravityModifier 0.75) drop 60 m
// over 300 m, so a straight aim put every shell short in one spot.
// The trigger is the fire plan's on-target condition (ai::aimOnTarget,
// 0x100d91d0) with r 10 m for an auto controller (bot vt+0x27c), 1 m for a
// weapon with an explosion radius (adaptor slot 0xac) at a soldier on foot
// (flag bit 9), whose explosive bonus (bot +0x249, vt+0x264) the weapon
// choice then gives (guidance 0 taken).
void GameWorld::stepSeatControllers(float seconds)
{
	for (auto it = m_seatControllers.begin(); it != m_seatControllers.end();) {
		const world::Object* object = m_objects.find(it->vehicle);
		if (!object || !object->objectTemplate()) {
			it = m_seatControllers.erase(it);
			continue;
		}
		SeatController& c = *it++;
		Body* body = findBody(c.vehicle);
		const VehicleLayout& layout = vehicleLayout(*object->objectTemplate());
		if (!body || static_cast<size_t>(c.seat) >= layout.seats.size()) {
			continue;
		}
		const size_t index = static_cast<size_t>(c.seat);
		const SeatLayout& place = layout.seats[index];
		if (index < body->guns.size()) {
			body->guns[index].autoControlled = false;
		}
		const world::ObjectTemplate* pco = m_templates.find(place.name);
		const auto hp = m_hitPoints.find(c.vehicle);
		const bool taken = index < body->occupants.size() && body->occupants[index] >= 0;
		const bool works = pco && body->wreckTime < 0 && (hp == m_hitPoints.end() || hp->second > 0)
			&& (!isTitan(c.vehicle) || titanGunWorks(c.vehicle, c.seat)) && driverInputScale(body->empLevel, -1, *pco) > 0;
		if (taken || !works) {
			c.driving = false;
			c.target = -1;
			continue;
		}
		Player& self = *c.player;
		if (!c.driving) {
			body->occupants.resize(std::max(body->occupants.size(), layout.seats.size()), -1);
			body->guns.resize(std::max(body->guns.size(), layout.seats.size()));
			body->looks.resize(std::max(body->looks.size(), layout.seats.size()));
			enterSeatWeapons(*body, c.seat, place);
			self.vehicle = c.vehicle;
			self.seat = c.seat;
			c.target = -1;
			c.tapped = false;
			c.driving = true;
		}
		self.team = object->team();
		Body::Gun& gun = body->guns[index];
		float gunYaw = 0, gunPitch = 0;
		physics::Vec3 eye;
		physics::Mat3 hull;
		if (!gunAim(c.vehicle, c.seat, gunYaw, gunPitch) || !gunFrame(c.vehicle, c.seat, eye, hull)) {
			continue;
		}
		const float aimPitch = gunPitch + place.restPitch;
		const auto angles = [&](const physics::Vec3& at, float& yaw, float& pitch) {
			const physics::Vec3 d = hull.untransform(at - eye);
			yaw = std::atan2(d.x, d.z) * 57.29578f;
			pitch = std::atan2(d.y, std::sqrt(d.x * d.x + d.z * d.z)) * 57.29578f;
		};
		const AutoControl& control = c.control;
		const float half = control.fov * 0.5f;
		// Where an enemy is now, and the object that is it.
		const auto locate = [&](const Player& p, physics::Vec3& at, physics::Vec3& velocity, uint32_t& ignore) {
			if (!p.present || !p.alive || p.manDown || p.spectator || p.team == self.team) {
				return false;
			}
			ignore = p.object;
			if (const Body* carrier = p.vehicle ? findBody(p.vehicle) : nullptr) {
				at = carrier->body.worldCenterOfMass();
				velocity = carrier->body.velocity;
				ignore = p.vehicle;
			} else if (const world::Object* soldier = p.vehicle ? nullptr : m_objects.find(p.object)) {
				at = {soldier->position().x, soldier->position().y + 1.3f, soldier->position().z};
				velocity = {};
			} else {
				return false;
			}
			return true;
		};
		const auto visible = [&](const Player& p, physics::Vec3& at, physics::Vec3& velocity, bool inView) {
			uint32_t ignore = 0;
			if (!locate(p, at, velocity, ignore)) {
				return false;
			}
			const float distance2 = physics::lengthSquared(at - eye);
			if (distance2 > control.viewDistance * control.viewDistance) {
				return false;
			}
			if (inView) {
				float yaw = 0, pitch = 0;
				angles(at, yaw, pitch);
				if (std::fabs(std::remainder(yaw - gunYaw, 360.0f)) > half || std::fabs(pitch - aimPitch) > half) {
					return false;
				}
			}
			if (p.cloaked && distance2 > control.discoverCloaked * control.discoverCloaked) {
				return false;
			}
			return lineOfSight(eye, at, c.vehicle, ignore);
		};
		// The seat's camera at rest: the frame of the ControlInfo's limits (a
		// seat without a camera has none to hold it to).
		const SeatLayout::SeatCamera* camera = place.cameras.empty() ? nullptr : &place.cameras.front();
		const physics::Mat3 rest = camera ? camera->turn * body->body.rotation : hull;
		const physics::Vec3 restEye = camera ? body->body.position + body->body.rotation.transform(camera->at) : eye;
		const auto inLimits = [&](const physics::Vec3& at) { return !camera || seatAimAllowed(control, at - restEye, rest); };
		const SeatWeapon& primary = gun.active[0] >= 0 && static_cast<size_t>(gun.active[0]) < place.weapons.size()
			? place.weapons[static_cast<size_t>(gun.active[0])]
			: static_cast<const SeatWeapon&>(place);
		if (const Player* held = c.target >= 0 ? findPlayer(c.target) : nullptr) {
			if (visible(*held, c.seenAt, c.seenVelocity, false)) {
				c.targetSeenAt = static_cast<float>(m_time);
			} else if (m_time - c.targetSeenAt > control.targetLostTimeout) {
				c.target = -1;
			}
		} else {
			c.target = -1;
		}
		// The sensing and the choice, at the bots' planned decision interval.
		if (autoControllerStrength && m_time - c.sensedAt >= 0.5) {
			c.sensedAt = static_cast<float>(m_time);
			const Player* best = nullptr;
			float bestScore = 0, current = 0;
			physics::Vec3 bestAt, bestVelocity;
			uint32_t ignore = 0;
			if (const Player* held = c.target >= 0 ? findPlayer(c.target) : nullptr;
				held && locate(*held, bestAt, bestVelocity, ignore) && !inLimits(bestAt)) {
				c.target = -1;
			}
			for (const auto& p : m_players) {
				float range = 0;
				const float strength = p->team != self.team ? autoControllerStrength(primary.weapon, p->id, range) : 0.0f;
				physics::Vec3 at, velocity;
				if (strength <= 0 || range <= 0 || !visible(*p, at, velocity, p->id != c.target) || !inLimits(at)) {
					continue;
				}
				const float score = strength * std::max(0.0f, 1 - std::sqrt(physics::lengthSquared(at - eye)) / (1.2f * range));
				if (p->id == c.target) {
					current = score;
				}
				if (score > bestScore) {
					best = p.get();
					bestScore = score;
					bestAt = at;
					bestVelocity = velocity;
				}
			}
			if (best && best->id != c.target && bestScore > 1.2f * current) {
				c.target = best->id;
				c.seenAt = bestAt;
				c.seenVelocity = bestVelocity;
				c.targetSeenAt = static_cast<float>(m_time);
				c.fireFrom = static_cast<float>(m_time) + control.reactionTime;
			}
		}
		SoldierInput& input = self.input;
		input = {};
		input.aimPitch = aimPitch;
		const bool yawBundled = !place.yawBundle.empty() && (place.yawAxis.acceleration != 0 || place.yawAxis.continuousSpeed != 0);
		const float yawSpeed = yawBundled ? place.yawAxis.maxSpeed : place.yawSpeed;
		// A yaw input in the seat's units (stepGunner: 5 degrees a unit on a
		// bundle, else degrees this tick).
		const auto yawInput = [&](float unit) { return yawBundled ? unit * 5 : unit * yawSpeed * seconds; };
		bool onTarget = false;
		if (c.target >= 0) {
			physics::Vec3 want = c.seenAt;
			bool indirect = false;
			float explosionRadius = 0;
			const ai::RoundModel round = autoControllerRound ? autoControllerRound(primary.weapon, indirect, explosionRadius) : ai::RoundModel {};
			const float yr = gunYaw * 0.017453292f, pr = aimPitch * 0.017453292f;
			const physics::Vec3 forward = hull.transform({std::sin(yr) * std::cos(pr), std::sin(pr), std::cos(yr) * std::cos(pr)});
			const physics::Vec3 offset = c.seenAt - eye;
			const float reach = std::sqrt(physics::lengthSquared(offset));
			physics::Vec3 wantDir = offset * (1 / std::max(reach, 1e-3f));
			bool solved = round.speed <= 0; // no AI round: the straight line
			if (round.speed > 0) {
				const auto toAi = [](const physics::Vec3& v) { return ai::Vec3 {v.x, v.y, v.z}; };
				c.lead.setup(toAi(offset), toAi(c.seenVelocity), toAi(body->body.velocity), toAi(forward), m_time, round);
				ai::Vec3 direction = toAi(wantDir), impact;
				solved = c.lead.solve(m_time, 0.5f, indirect, direction, impact);
				if (solved) {
					wantDir = {direction.x, direction.y, direction.z};
					want = eye + wantDir * reach;
				}
			}
			float wantYaw = 0, wantPitch = 0;
			angles(want, wantYaw, wantPitch);
			const float yawError = std::remainder(wantYaw - gunYaw, 360.0f);
			const float pitchError = wantPitch - aimPitch;
			const float limit = control.maxTrackingInput;
			if (yawSpeed > 0 && seconds > 0) {
				input.turn = yawInput(std::clamp(yawError / (yawSpeed * seconds), -limit, limit));
			}
			const float pitchStep = place.pitchAxis.maxSpeed > 0 ? limit * place.pitchAxis.maxSpeed * seconds : std::fabs(pitchError);
			input.aimPitch = aimPitch + std::clamp(pitchError, -pitchStep, pitchStep);
			const Player* aimed = findPlayer(c.target);
			ai::AimGate gate;
			gate.targetSoldier = aimed && !aimed->vehicle;
			gate.explosiveBonus = explosionRadius != 0 && gate.targetSoldier;
			gate.reach = gate.explosiveBonus ? 1.0f : 10.0f;
			const auto toAi = [](const physics::Vec3& v) { return ai::Vec3 {v.x, v.y, v.z}; };
			onTarget = solved && ai::aimOnTarget(gate, toAi(forward), toAi(wantDir), toAi(offset));
		} else if (control.scanningSpeed > 0 && yawSpeed > 0) {
			if (std::isfinite(place.minYaw)) {
				if (gun.yaw >= place.maxYaw - 0.5f) {
					c.scanTurn = -1;
				} else if (gun.yaw <= place.minYaw + 0.5f) {
					c.scanTurn = 1;
				}
			}
			const float most = control.scanningSpeed * 30 * 57.29578f / yawSpeed; // the scan point's own speed
			input.turn = yawInput(c.scanTurn * std::min(control.scanningInputScale, most));
		}
		const bool want = onTarget && m_time >= c.fireFrom
			&& !(control.checkLineOfFire && teammateInLineOfFire(eye, c.seenAt, self.team, control.discoverCloaked, c.target));
		const bool automatic = gun.weapon && gun.weapon->fireMode() == kFireAutomatic;
		input.fire = want && (automatic || !c.tapped);
		c.tapped = input.fire;
		self.lastLookPitch = input.aimPitch;
		gun.autoControlled = true;
		stepGunner(self, *body, seconds, true, 1u, 1.0f);
	}
}

} // namespace dice::hfe::game
