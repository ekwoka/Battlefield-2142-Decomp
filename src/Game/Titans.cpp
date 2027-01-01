// Titan mode (gpm_ti): the Titans, their armour and parts, their movement,
// the missile silos and their missiles, the drop pods (docs/engine.md,
// "Titans"). GameWorld's members kept apart from GameWorld.cpp.
//
// In BF2142.exe the Titans are kept by the Titan sync manager, a static at
// DAT_00a67410 (0x005628f0 makes it; vtable 0x00962698). 0x00561c00 (run by
// the round's start, 0x00561cf0) registers it for the physics event 9
// ("ECPhysicsETitanSync") and makes one sync object a team (0x005ac0a0,
// vtable 0x009682f4, team at +0x10) at +8 and +0xc. The server's frame
// (0x004afb20) and the client's (0x00590e10) run 0x00561e20 with the tick,
// which does nothing unless the game mode is "gpm_ti". 0x005ab390 finds the
// team's Titan: the RemoteControlledObject of rcType RCTitan (7, its
// template's +0x29c) of the team whose armour is no wreck; its root is the
// Titan, and the object's minTimeBetweenActivation (+0x2a0, 5 s) is kept
// in ticks at +0x18. 0x00561d90 answers whether an object is either team's
// Titan; the engine asks it all over (the list is in docs/engine.md).
//
// The move (0x005aca70, a tick at a time): the commander's targets wait in
// a map by tick (+0x3c; 0x005abba0 adds one 2 s ahead, 0x005ab4b0 finds the
// one in force). Towards it the Titan pushes with min(*0x00a6afd0 = 0.33,
// (distance - *0x00a6af98 = 5) x *0x00a6afa4 = 5) while it may move
// (+0x35: its armour above *0x00a6afbc = 60 %); other Titans and the tall
// static objects (0x00562360) within *0x00a6af9c = 50 m of its edge push
// it off by (50 - gap) x *0x00a6afc0 = 10 / distance, and a combat area's
// border within 1.25 radii by *0x00a6afb0 = 10; the sum keeps the push's
// length (only its way changes). Then velocity = *0x00a6afb8 = 0.99 x
// (velocity + push x tick) and the position moves by it, x and z only
// (0x005aa0e0 sets the object's position and the node's velocity); with
// sv.allowTitanMovement off it stands. It never turns.
#include "CombatAreas.h"
#include "TickProf.h"
#include "GameWorld.h"

#include "Physics/CollisionMeshFile.h"
#include "Physics/CollisionTemplateManager.h"
#include "Physics/MaterialManager.h"
#include "World/Object.h"
#include "World/ObjectTemplateManager.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <functional>

namespace dice::hfe::game {

namespace {

const std::string* setting(const world::ObjectTemplate& t, const char* name)
{
	const auto it = t.settings().find(name);
	return it == t.settings().end() ? nullptr : &it->second;
}

float number(const world::ObjectTemplate& t, const char* name, float fallback)
{
	const std::string* value = setting(t, name);
	return value ? static_cast<float>(std::atof(value->c_str())) : fallback;
}

int integer(const world::ObjectTemplate& t, const char* name, int fallback)
{
	const std::string* value = setting(t, name);
	return value ? std::atoi(value->c_str()) : fallback;
}

bool sameName(const std::string& a, const std::string& b)
{
	const world::CaseInsensitiveLess less;
	return !less(a, b) && !less(b, a);
}

physics::Vec3 vec3Of(const std::string& text)
{
	physics::Vec3 v;
	std::sscanf(text.c_str(), "%f/%f/%f", &v.x, &v.y, &v.z);
	return v;
}

// The node's collision mesh: ObjectTemplate.collisionMesh and
// setCollisionMesh set the same field, the .tweak's (included last) wins
// (eu_titan_playtest's .con names eu_titan_exterior_bellytexturing_combined3,
// its .tweak eu_titan_exterior_main_back).
const std::string* collisionMeshOf(const world::ObjectTemplate& t)
{
	if (const std::string* later = setting(t, "setCollisionMesh")) {
		return later;
	}
	return setting(t, "collisionMesh");
}

// An armour component (createComponent Armor, or armor.* settings).
bool hasArmour(const world::ObjectTemplate& t)
{
	for (const std::string& component : t.components()) {
		if (sameName(component, "Armor")) {
			return true;
		}
	}
	return t.settings().count("armor.maxHitPoints") || t.settings().count("armor.hitPoints");
}

// The tree's RemoteControlledObject of rcType RCTitan (0x004daf74's names:
// RCTitan is 7).
const world::ObjectTemplate* titanControl(const world::ObjectTemplateManager& templates, const world::ObjectTemplate& t,
	int depth)
{
	if (depth > 8) {
		return nullptr;
	}
	if (sameName(t.typeName(), "RemoteControlledObject")) {
		if (const std::string* type = setting(t, "rcType"); type && (sameName(*type, "RCTitan") || *type == "7")) {
			return &t;
		}
	}
	for (const world::ChildTemplate& child : t.children()) {
		if (const world::ObjectTemplate* c = templates.find(child.name)) {
			if (const world::ObjectTemplate* found = titanControl(templates, *c, depth + 1)) {
				return found;
			}
		}
	}
	return nullptr;
}

// A mesh's box at a LOD (the vehicle's, else the projectiles'), its first
// geometry's parts.
bool meshBox(const physics::CollisionMeshFile& mesh, physics::Vec3& low, physics::Vec3& high)
{
	low = {1e9f, 1e9f, 1e9f};
	high = {-1e9f, -1e9f, -1e9f};
	for (const uint32_t type : {1u, 0u, 2u}) {
		for (const physics::CollisionSubGeometry& part : physics::collisionParts(mesh, 0)) {
			if (const physics::CollisionLod* lod = physics::collisionLodFor(mesh, part, type)) {
				low = {std::min(low.x, lod->boundsMin[0]), std::min(low.y, lod->boundsMin[1]), std::min(low.z, lod->boundsMin[2])};
				high = {std::max(high.x, lod->boundsMax[0]), std::max(high.y, lod->boundsMax[1]), std::max(high.z, lod->boundsMax[2])};
			}
		}
		if (low.x <= high.x) {
			return true;
		}
	}
	return false;
}

// The Python component's events by id: the host module's event names
// (the table at 0x009fce60, name and id pairs; 64 ends it and is the
// component's "none", ctor 0x00631ad0), numbered as the shipped templates use them (Python.onDamageEvent 26 on
// the Titans, onDestroyEvent 46 on the consoles, 48 on the cores, 50 on the
// Titans' guns, 52 on the missile silos, 54 on the silo missile).
const char* pythonEvent(int id)
{
	switch (id) {
	case 25: return "VehicleDestroyed";
	case 26: return "VehicleDamage";
	case 27: return "VehicleRepair";
	case 28: return "VehicleSpawn";
	case 46: return "TitanPartDestroyed";
	case 47: return "TitanPartRepaired";
	case 48: return "TitanCoreDestroyed";
	case 49: return "TitanCoreRepaired";
	case 50: return "TitanWeaponDestroyed";
	case 51: return "TitanWeaponRepaired";
	case 52: return "GroundCannonDestroyed";
	case 53: return "GroundCannonRepaired";
	case 54: return "MissileDestroyed";
	case 55: return "CommanderAssetRepaired";
	case 56: return "VehicleShieldDestroyed";
	case 57: return "RemoteSettings";
	case 58: return "PlayerDisconnectResponse"; // the drones' and sentry gun's onDestroyEvent
	case 59: return "PrePlayerConnect";
	case 60: return "AutoControllerDestroyed";
	default: return nullptr;
	}
}

// The silos' auto controller (AI/AutoControllers.ai, CP_CANNON): fov 179,
// viewDistance 2000, reloadOnTeamChange 1; its weapon's AI template
// (missile_silo_Weapon): minRange 10, maxRange 2000, strength only against
// Titans.
constexpr float kSiloRangeMin = 10;
constexpr float kSiloRangeMax = 2000;
constexpr float kSiloFov = 179;
constexpr float kSiloTrackingInput = 0.5f; // CP_CANNON.maxTrackingInput
constexpr float kSiloCaptureDelay = 5; // AIDLL 0x10096970, checked by both trigger statements

// The Titan sync's tunables (static initialisers 0x008e2b40-0x008e2d20).
constexpr float kArrival = 5;          // *0x00a6af98
constexpr float kPushPerMetre = 5;     // *0x00a6afa4
constexpr float kPush = 0.33f;         // *0x00a6afd0 (0x3ea8f5c3)
constexpr float kDamping = 0.99f;      // *0x00a6afb8 (0x3f7d70a4)
constexpr float kAvoidRange = 50;      // *0x00a6af9c
constexpr float kAvoidStrength = 10;   // *0x00a6afc0
constexpr float kBorderStrength = 10;  // *0x00a6afb0
constexpr float kMoveAbove = 60;       // *0x00a6afbc: the armour's percent above which it moves
constexpr float kOrderDelay = 2;       // 0x0050f1f0 / 0x005aca70: the tick + round(2 / tick length)

} // namespace

bool GameWorld::titanModeOn() const { return sameName(m_gameMode, "gpm_ti"); }

GameWorld::Titan* GameWorld::titanByObject(uint32_t object)
{
	for (Titan& titan : m_titans) {
		if (titan.object == object) {
			return &titan;
		}
	}
	return nullptr;
}

const GameWorld::Titan* GameWorld::titanByObject(uint32_t object) const
{
	for (const Titan& titan : m_titans) {
		if (titan.object == object) {
			return &titan;
		}
	}
	return nullptr;
}

bool GameWorld::titanPart(uint32_t id, Titan*& titan, int& part)
{
	const Titan* found = nullptr;
	if (!static_cast<const GameWorld*>(this)->titanPart(id, found, part)) {
		return false;
	}
	titan = const_cast<Titan*>(found);
	return true;
}

bool GameWorld::titanPart(uint32_t id, const Titan*& titan, int& part) const
{
	if (m_titans.empty() || id == 0) {
		return false;
	}
	if (const Titan* t = titanByObject(id)) {
		titan = t;
		part = 0;
		return true;
	}
	if (id < kTitanPartIds) {
		return false;
	}
	const uint32_t serial = (id - kTitanPartIds) >> 12, index = (id - kTitanPartIds) & 0xfff;
	for (const Titan& t : m_titans) {
		if (t.serial == serial && index < t.parts.size()) {
			titan = &t;
			part = static_cast<int>(index);
			return true;
		}
	}
	return false;
}

bool GameWorld::isTitan(uint32_t object) const { return titanByObject(object) != nullptr; }

// A Titan gun seat fires while its Titan stands and its armour, with
// armor.disableInputOnDestroy (+0x194; the 12 gun Bundles 1), is whole:
// its destruction (0x00654120 -> the PlayerControlObject's slot 0xb4,
// 0x005cc570) rebuilds the input parts (0x0058bfd0) without those whose
// armour is out.
bool GameWorld::titanGunWorks(uint32_t object, int seat) const
{
	const Titan* titan = titanByObject(object);
	if (!titan || titan->wrecked) {
		return false;
	}
	if (seat < 0 || static_cast<size_t>(seat) >= titan->seatParts.size()) {
		return true;
	}
	const int part = titan->seatParts[static_cast<size_t>(seat)];
	if (part < 0) {
		return true;
	}
	const TitanPart& armour = titan->parts[static_cast<size_t>(part)];
	return armour.state == 0 || !armour.t || number(*armour.t, "armor.disableInputOnDestroy", 0) == 0;
}

bool GameWorld::titanSeatHub(uint32_t object, int seat, uint32_t& id, physics::Vec3& at, bool& wreck) const
{
	const Titan* titan = titanByObject(object);
	const world::Object* o = m_objects.find(object);
	if (!titan || !o || seat < 0 || static_cast<size_t>(seat) >= titan->seatParts.size() || titan->seatParts[static_cast<size_t>(seat)] < 0) {
		return false;
	}
	const TitanPart& part = titan->parts[static_cast<size_t>(titan->seatParts[static_cast<size_t>(seat)])];
	const physics::Mat3 rotation = physics::Mat3::fromYawPitchRoll({o->rotation().x, o->rotation().y, o->rotation().z});
	id = part.id;
	at = physics::Vec3 {o->position().x, o->position().y, o->position().z} + rotation.transform(part.position);
	wreck = part.state != 0 || part.hitPoints <= 0;
	return true;
}

// The Titan's wreck puts its gunners out at their seats' exits (the hubs'
// soldierExitLocation, at the consoles inside).
void GameWorld::titanSeatsOut(Titan& titan)
{
	Body* body = findBody(titan.object);
	if (!body) {
		return;
	}
	for (const int occupant : std::vector<int>(body->occupants)) {
		Player* player = occupant >= 0 ? findPlayer(occupant) : nullptr;
		world::Object* soldier = player ? m_objects.find(player->object) : nullptr;
		if (player && soldier && player->vehicle == titan.object) {
			enterOrLeaveVehicle(*player, *soldier);
		}
	}
}

uint32_t GameWorld::titanOf(int team) const
{
	for (const Titan& titan : m_titans) {
		if (titan.team == team && !titan.wrecked) {
			return titan.object;
		}
	}
	return 0;
}

// The armour's percent (vtable 0x40, 0x00651f90): of maxHitPoints above
// 0, of wreckHitPoints below.
float GameWorld::titanPercent(const TitanPart& part) const
{
	if (part.hitPoints >= 0) {
		return part.maxHitPoints > 0 ? part.hitPoints / part.maxHitPoints * 100.0f : 0.0f;
	}
	return part.wreckHitPoints > 0 ? part.hitPoints / part.wreckHitPoints * 100.0f : -100.0f;
}

// A spawned object whose tree holds the team's RCTitan object (0x005ab390).
void GameWorld::registerTitan(uint32_t id, int controlPoint)
{
	world::Object* object = m_objects.find(id);
	const world::ObjectTemplate* t = object ? object->objectTemplate() : nullptr;
	if (!t || titanByObject(id)) {
		return;
	}
	const world::ObjectTemplate* control = titanControl(m_templates, *t, 0);
	if (!control) {
		return;
	}
	Titan titan;
	titan.object = id;
	titan.team = object->team();
	titan.controlPoint = controlPoint;
	titan.orderInterval = number(*control, "minTimeBetweenActivation", 5);
	titan.stayAsWreck = number(*t, "armor.timeToStayAsWreck", 20);         // 0x00630040: 20
	titan.afterDestroyed = number(*t, "armor.timeToStayAfterDestroyed", 0); // and 0
	titan.canBeDestroyed = integer(*t, "armor.canBeDestroyed", 1) != 0;     // +0x166, 1
	titan.serial = m_titanSerial++;
	m_titans.push_back(std::move(titan));
	buildTitanParts(m_titans.back());
	// Retail gives each mobile PCO with SpawnPoint children its own first-free
	// id in 0xc0..0xff. The Titan's interior points leave their spawner CP's
	// stationary group and follow the Titan as one group.
	{
		std::vector<uint32_t> points;
		for (const Titan::Spawn& spawn : m_titans.back().spawnPoints) {
			points.push_back(spawn.object);
		}
		registerMobileSpawnGroup(id, {}, {}, points);
	}
	// The Python component's onSpawnEvent (28, VehicleSpawn): gpm_ti.py
	// sets the team's tickets from the Titan's armour, scoringCommon.py
	// keeps it in its Titans' list.
	if (const int event = integer(*t, "Python.onSpawnEvent", 0); event > 0) {
		if (const char* name = pythonEvent(event)) {
			raise(name, {ScriptValue::object(id)});
		}
	}
}

bool GameWorld::addRemoteTitan(uint32_t id)
{
	const world::Object* object = m_objects.find(id);
	const world::ObjectTemplate* t = object ? object->objectTemplate() : nullptr;
	if (!t || !titanControl(m_templates, *t, 0)
		|| std::any_of(m_remoteTitans.begin(), m_remoteTitans.end(), [id](const Titan& r) { return r.object == id; })) {
		return false;
	}
	Titan titan;
	titan.object = id;
	titan.team = object->team();
	titan.serial = m_titanSerial++;
	m_remoteTitans.push_back(std::move(titan));
	buildTitanParts(m_remoteTitans.back(), true);
	return true;
}

// The joined client's Titans: gone with their ghosts' objects; their
// meshes built once addBodies has made the root's body (as stepTitans
// builds the server's).
void GameWorld::stepRemoteTitans()
{
	m_remoteTitans.erase(std::remove_if(m_remoteTitans.begin(), m_remoteTitans.end(),
							 [this](const Titan& t) { return !m_objects.find(t.object); }),
		m_remoteTitans.end());
	for (Titan& titan : m_remoteTitans) {
		if (titan.meshesDirty) {
			rebuildTitanMeshes(titan);
		}
	}
}

// The Titan's tree: each node with armour is a part (ArmorGLComp with the
// template's settings, ctor 0x00630040's defaults: 10 hit points, 10 wreck
// hit points, parentDamage 0, destroyOnParentDamageLevel and
// destroyOnRootParentDamageLevel -1, onlyDamageFromChildrenLevel -100);
// each node with a collision mesh adds its LODs in the Titan's frame (the
// node is an object of the tree in the engine, so a hit on it is the
// node's, its armour that of the node or the nearest armoured ancestor,
// 0x004c0e40's start). SpawnPoint nodes are the Titan's spawn points.
// Each mesh keeps its node's collisionGroups: the team forcefields (0x100
// the PAC Titan's, 0x200 the EU's) let their own team through (0x006c3890
// for soldiers, 0x006bb050 for meshes; see rebuildTitanMeshes and
// MeshCollision.cpp).
void GameWorld::buildTitanParts(Titan& titan, bool remote)
{
	world::Object* object = m_objects.find(titan.object);
	if (!object) {
		return;
	}
	titan.parts.clear();
	titan.meshes.clear();
	titan.nodes.clear();
	std::string nodePath;
	std::vector<const world::ObjectTemplate*> carriedTemplates;
	const auto addPart = [&](const world::ObjectTemplate& t, int parent, const physics::Mat3& rotation,
							   const physics::Vec3& position) {
		TitanPart part;
		part.t = &t;
		part.parent = parent;
		part.rotation = rotation;
		part.position = position;
		part.armoured = true;
		part.maxHitPoints = number(t, "armor.maxHitPoints", 10);
		part.hitPoints = number(t, "armor.hitPoints", part.maxHitPoints);
		part.effectHitPoints = part.hitPoints;
		part.wreckHitPoints = number(t, "armor.wreckHitPoints", 10);
		part.criticalDamage = number(t, "armor.criticalDamage", 0);
		part.hpLostWhileCritical = number(t, "armor.hpLostWhileCriticalDamage", 0);
		part.parentDamageAlive = number(t, "armor.parentDamageAlive", 0);
		part.parentDamageWreck = number(t, "armor.parentDamageWreck", 0);
		part.destroyOnParentLevel = number(t, "armor.destroyOnParentDamageLevel", -1);
		part.destroyOnRootLevel = number(t, "armor.destroyOnRootParentDamageLevel", -1);
		part.onlyFromChildrenLevel = number(t, "armor.onlyDamageFromChildrenLevel", -100);
		part.destroyEvent = integer(t, "Python.onDestroyEvent", 0);
		part.repairEvent = integer(t, "Python.onRepairEvent", 0);
		part.addNametagOnDestroy = integer(t, "armor.addNametagOnDestroy", 0) != 0;
		part.healthActivationLevel = number(t, "nametag.healthActivationLevel", 100);
		// The armour effects, highest level first (the list's order).
		if (const std::string* list = setting(t, "armor.addArmorEffect.list")) {
			size_t from = 0;
			while (from < list->size()) {
				const size_t end = std::min(list->find(';', from), list->size());
				char effect[128] = {}, position[64] = {}, turn[64] = {};
				int level = 0;
				if (std::sscanf(list->substr(from, end - from).c_str(), "%d %127s %63s %63s", &level, effect, position, turn) == 4) {
					const physics::Vec3 r = vec3Of(turn);
					part.effects.push_back({level, effect, vec3Of(position), physics::Mat3::fromYawPitchRoll(r)});
				}
				from = end + 1;
			}
			std::stable_sort(part.effects.begin(), part.effects.end(),
				[](const TitanPart::ArmorEffect& a, const TitanPart::ArmorEffect& b) { return a.level > b.level; });
		}
		part.kind = part.destroyEvent == 46 ? TitanPartInfo::Console
			: part.destroyEvent == 48      ? TitanPartInfo::Core
			: part.destroyEvent == 50      ? TitanPartInfo::Gun
			: part.destroyOnParentLevel > 0 ? TitanPartInfo::Shield
											: TitanPartInfo::Other;
		const size_t index = titan.parts.size();
		part.id = index == 0 ? titan.object : kTitanPartIds + (titan.serial << 12) + static_cast<uint32_t>(index);
		titan.parts.push_back(part);
		return static_cast<int>(index);
	};
	const physics::CollisionMeshFile* inheritedMesh = nullptr;
	std::vector<uint32_t> inheritedMaterials;
	std::function<void(const world::ObjectTemplate&, const physics::Mat3&, const physics::Vec3&, int,
		std::vector<int>, int, std::string)>
		visit = [&](const world::ObjectTemplate& t, const physics::Mat3& rotation, const physics::Vec3& position,
					int parentPart, std::vector<int> chain, int depth, std::string seat) {
			if (depth > 8) {
				return;
			}
			if (depth > 0 && sameName(t.typeName(), "PlayerControlObject") && setting(t, "seatInformation")) {
				seat = t.name();
			}
			int node = parentPart;
			int own = -1;
			if (depth == 0 || hasArmour(t)) {
				node = addPart(t, parentPart, rotation, position);
				titan.parts[static_cast<size_t>(node)].seat = seat;
				chain.push_back(node);
				own = node;
			}
			const std::string savedPath = nodePath;
			if (depth > 0) {
				std::string n = t.name();
				std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				nodePath += (nodePath.empty() ? "" : "/") + n;
				titan.nodes[nodePath] = {chain, own};
			}
			if (sameName(t.typeName(), "SpawnPoint") && depth > 0) {
				titan.spawnPoints.push_back({0, position, rotation.yawPitchRoll().x});
			}
			if ((sameName(t.typeName(), "ObjectSpawner") || sameName(t.typeName(), "SupplyObject")) && depth > 0) {
				carriedTemplates.push_back(&t);
				titan.carried.push_back({0, position, rotation.yawPitchRoll().x});
			}
			const std::string* meshName = collisionMeshOf(t);
			const physics::CollisionMeshFile* savedMesh = inheritedMesh;
			const std::vector<uint32_t> savedMaterials = inheritedMaterials;
			// A child with no mesh of its own is the ancestor's mesh's
			// geometry its collisionPart names (a gun's base and barrel).
			if (!meshName && inheritedMesh && depth > 0 && integer(t, "hasCollisionPhysics", 0) != 0) {
				const int geometry = static_cast<int>(number(t, "collisionPart", -1));
				if (geometry > 0 && static_cast<size_t>(geometry) < inheritedMesh->geometries.size()) {
					TitanMesh m;
					m.mesh = inheritedMesh;
					m.geometry = geometry;
					m.materials = inheritedMaterials;
					m.rotation = rotation;
					m.position = position;
					m.node = node;
					m.chain = chain;
					m.groups = integer(t, "collisionGroups", 0);
					titan.meshes.push_back(std::move(m));
				}
			}
			if (meshName && integer(t, "hasCollisionPhysics", 1) != 0 && m_collisionTemplates && m_files) {
				const std::string& file = t.creationFile();
				const size_t slash = file.find_last_of("/\\");
				if (const physics::CollisionMeshFile* mesh = m_collisionTemplates->mesh(*meshName, *m_files,
						slash == std::string::npos ? std::string() : file.substr(0, slash + 1))) {
					TitanMesh m;
					m.t = &t;
					m.mesh = mesh;
					m.materials = materialMap(t);
					m.rotation = rotation;
					m.position = position;
					m.node = node;
					m.chain = chain;
					m.groups = integer(t, "collisionGroups", 0);
					titan.meshes.push_back(std::move(m));
					inheritedMesh = mesh;
					inheritedMaterials = materialMap(t);
				}
			}
			for (const world::ChildTemplate& child : t.children()) {
				const world::ObjectTemplate* c = m_templates.find(child.name);
				if (!c) {
					continue;
				}
				const physics::Mat3 local =
					physics::Mat3::fromYawPitchRoll({child.rotation.x, child.rotation.y, child.rotation.z});
				visit(*c, local * rotation,
					rotation.transform({child.position.x, child.position.y, child.position.z}) + position, node, chain,
					depth + 1, seat);
			}
			inheritedMesh = savedMesh;
			inheritedMaterials = savedMaterials;
			nodePath = savedPath;
		};
	visit(*object->objectTemplate(), physics::Mat3 {}, physics::Vec3 {}, -1, {}, 0, std::string());
	// The gun seats' armour: the first armoured node under each seat's hub
	// (eu_groundcanone3 / eu_aacannon under their _hub: Python.onDestroyEvent
	// 50, disableInputOnDestroy 1).
	titan.seatParts.clear();
	for (const SeatLayout& seat : vehicleLayout(*object->objectTemplate()).seats) {
		int found = -1;
		for (size_t i = 1; i < titan.parts.size() && found < 0; ++i) {
			if (!titan.parts[i].seat.empty() && sameName(titan.parts[i].seat, seat.name)) {
				found = static_cast<int>(i);
			}
		}
		titan.seatParts.push_back(found);
	}
	// The pod arrays: PlayerControlObjects below the root with EntryPoints
	// and a pod-launching firearm in their subtree.
	titan.podArrays.clear();
	std::function<void(const world::ObjectTemplate&, const physics::Mat3&, const physics::Vec3&, int)> arrays =
		[&](const world::ObjectTemplate& t, const physics::Mat3& rotation, const physics::Vec3& position, int depth) {
			if (depth > 8) {
				return;
			}
			Titan::PodArray array;
			array.seat = t.name();
			bool launcher = false;
			if (depth > 0 && sameName(t.typeName(), "PlayerControlObject")) {
				std::function<void(const world::ObjectTemplate&, const physics::Mat3&, const physics::Vec3&, int)> scan =
					[&](const world::ObjectTemplate& node, const physics::Mat3& r, const physics::Vec3& at, int d) {
						for (const world::ChildTemplate& child : node.children()) {
							const world::ObjectTemplate* c = m_templates.find(child.name);
							if (!c || d > 4) {
								continue;
							}
							const physics::Mat3 local =
								physics::Mat3::fromYawPitchRoll({child.rotation.x, child.rotation.y, child.rotation.z}) * r;
							const physics::Vec3 here = r.transform({child.position.x, child.position.y, child.position.z}) + at;
							if (d == 0 && sameName(c->typeName(), "EntryPoint")) {
								array.entries.push_back({here, number(*c, "entryRadius", number(*c, "setEntryRadius", 2))});
							}
							std::string projectile;
							float velocity = 0;
							physics::Vec3 start;
							if (!launcher && podLauncherOf(*c, projectile, velocity, start, false)) {
								launcher = true;
								array.projectile = projectile;
								array.weapon = c->name();
								array.velocity = velocity;
								array.launcher = here + local.transform(start);
								array.direction = local.transform({0, 0, 1});
								array.maxTilt = number(*c, "fire.maximumVehicleTiltForFire", 0);
							}
							scan(*c, local, here, d + 1);
						}
					};
				scan(t, rotation, position, 0);
			}
			if (launcher && !array.entries.empty()) {
				titan.podArrays.push_back(array);
				return;
			}
			for (const world::ChildTemplate& child : t.children()) {
				if (const world::ObjectTemplate* c = m_templates.find(child.name)) {
					arrays(*c, physics::Mat3::fromYawPitchRoll({child.rotation.x, child.rotation.y, child.rotation.z}) * rotation,
						rotation.transform({child.position.x, child.position.y, child.position.z}) + position, depth + 1);
				}
			}
		};
	arrays(*object->objectTemplate(), physics::Mat3 {}, physics::Vec3 {}, 0);
	// The doors bundle: the part the consoles hang from.
	for (TitanPart& part : titan.parts) {
		if (part.kind == TitanPartInfo::Console && part.parent > 0
			&& titan.parts[static_cast<size_t>(part.parent)].kind == TitanPartInfo::Other) {
			titan.parts[static_cast<size_t>(part.parent)].kind = TitanPartInfo::CoreDoors;
		}
	}
	if (remote) {
		titan.spawnPoints.clear();
		titan.carried.clear();
		titan.meshesDirty = true;
		return;
	}
	// Its spawn points: SpawnPoint objects of the Titan's control point,
	// carried with it (stepTitanSpawnPoints).
	for (Titan::Spawn& spawn : titan.spawnPoints) {
		world::ObjectTemplate* t = nullptr;
		const std::function<void(const world::ObjectTemplate&, int)> find = [&](const world::ObjectTemplate& node, int depth) {
			for (const world::ChildTemplate& child : node.children()) {
				world::ObjectTemplate* c = m_templates.find(child.name);
				if (!t && c && sameName(c->typeName(), "SpawnPoint")) {
					t = c;
				} else if (!t && c && depth < 8) {
					find(*c, depth + 1);
				}
			}
		};
		find(*object->objectTemplate(), 0);
		if (t) {
			if (world::Object* point = m_objects.create(t, object->position(), object->rotation())) {
				point->setControlPointId(titan.controlPoint);
				point->setTeam(titan.team);
				spawn.object = point->id();
			}
		}
	}
	// Its object spawners and supply point: objects of their own at their
	// places, carried with it (stepTitanSpawnPoints). A spawner's held spawn
	// (holdObject) is put at the spawner each tick, so it rides along.
	for (size_t i = 0; i < titan.carried.size() && i < carriedTemplates.size(); ++i) {
		world::ObjectTemplate* t = m_templates.find(carriedTemplates[i]->name());
		const physics::Vec3 at = physics::Mat3::fromYawPitchRoll({object->rotation().x, object->rotation().y,
									 object->rotation().z}).transform(titan.carried[i].offset)
			+ physics::Vec3 {object->position().x, object->position().y, object->position().z};
		world::Object* made = t ? m_objects.create(t, {at.x, at.y, at.z},
			{object->rotation().x + titan.carried[i].yaw, 0, 0}) : nullptr;
		if (!made) {
			continue;
		}
		titan.carried[i].object = made->id();
		if (sameName(t->typeName(), "ObjectSpawner")) {
			made->setTeam(integer(*t, "team", titan.team));
			auto spawner = std::make_unique<ObjectSpawner>(*made, SpawnerSettings::fromTemplate(*t));
			spawner->setSpotCheck([this](const world::ObjectTemplate& objectTemplate, const world::Vec3& spot,
									  const world::Vec3& rotation, const world::Vec3& place) {
				return testSpawnSpot(objectTemplate, spot, rotation, place);
			});
			spawner->reset(m_random);
			m_newSpawners.push_back(std::move(spawner));
		} else {
			// The supply point: its storage left at -1, never spent
			// (0x005d0650 / 0x005d06a0).
			Crate crate;
			crate.object = made->id();
			crate.team = integer(*t, "team", titan.team);
			made->setTeam(crate.team);
			crate.storage = 1e30f;
			crate.timeLeft = 1e30f;
			crate.settings = t;
			crate.carried = true;
			m_crates.push_back(crate);
		}
	}
	stepTitanSpawnPoints(titan);
	titan.meshesDirty = true;
}

// A Titan mesh's parts at the projectile, vehicle and soldier LODs (in
// that order; a LOD the mesh lacks gives none) of its sub-geometry
// `state` (0 whole, 1 a wreck's, 0x006e5df0): each its points and their
// materials, its box and radius about the Titan's origin, its
// collisionGroups and its own collision world at that LOD.
std::vector<std::shared_ptr<const GameWorld::TitanLodPart>> GameWorld::titanLodParts(const TitanMesh& m, uint32_t owner, size_t state)
{
	std::vector<std::shared_ptr<const TitanLodPart>> parts;
	for (const physics::CollisionUser user :
		{physics::CollisionUser::Projectile, physics::CollisionUser::Vehicle, physics::CollisionUser::Soldier}) {
		if (m.geometry > 0 && user != physics::CollisionUser::Projectile) {
			// A child's geometry gives the rounds' LOD here only: its other
			// LODs are the Titan body's collision parts. Retail gives such a
			// child a full mesh instance of the cannon's mesh at that
			// geometry (0x0063ccc0 -> 0x006d8180 -> 0x006e5d70), a response
			// of the root's chain (0x006c0090, with no Titan exception), so
			// the soldiers meet its soldier LOD (0x006c3890 with the part's
			// instance) and the vehicles its vehicle LOD where the gun turns
			// it. buildTitanCollisionParts makes those parts (Body::
			// partMeshes, posed by poseCollisionParts) and soldierMovers and
			// partActors take them, so a copy here at the rest pose would be
			// a second, unturned one.
			continue;
		}
		auto part = std::make_shared<TitanLodPart>();
		part->lod = static_cast<int>(user);
		part->groups = static_cast<uint32_t>(m.groups);
		for (const physics::CollisionSubGeometry& sub : physics::collisionParts(*m.mesh, static_cast<size_t>(m.geometry), state)) {
			const physics::CollisionLod* lod = physics::collisionLodFor(*m.mesh, sub, static_cast<uint32_t>(user));
			if (!lod || lod->faces.empty()) {
				continue;
			}
			for (size_t i = 0; i < lod->vertices.size(); ++i) {
				const auto& v = lod->vertices[i];
				const physics::Vec3 p = m.rotation.transform({v[0], v[1], v[2]}) + m.position;
				part->boxMin = part->points.empty() ? p : physics::Vec3 {std::min(part->boxMin.x, p.x), std::min(part->boxMin.y, p.y), std::min(part->boxMin.z, p.z)};
				part->boxMax = part->points.empty() ? p : physics::Vec3 {std::max(part->boxMax.x, p.x), std::max(part->boxMax.y, p.y), std::max(part->boxMax.z, p.z)};
				part->points.push_back(p);
				const uint16_t index = i < lod->vertexMaterials.size() ? lod->vertexMaterials[i] : 0;
				part->pointMaterials.push_back(index < m.materials.size() ? m.materials[index] : index);
			}
			if (user == physics::CollisionUser::Vehicle) {
				break; // the vehicles' parts as before: the first sub-geometry's points
			}
		}
		if (part->points.empty()) {
			continue;
		}
		part->mesh = std::make_shared<physics::CollisionWorld>();
		// The merged soldier mesh moves with the Titan, but retail's
		// contact callback receives the actual child (0x006c4513). A
		// non-mobile Mesh child has a Static node (0x005f6c68).
		const bool staticNode = user == physics::CollisionUser::Soldier && m.t
			&& integer(*m.t, "hasMobilePhysics", 0) == 0;
		part->mesh->addMesh(*m.mesh, user, m.rotation, m.position, owner, m.materials, static_cast<size_t>(m.geometry), state,
			staticNode);
		for (const physics::Vec3& p : part->points) {
			part->radius = std::max(part->radius, std::sqrt(physics::lengthSquared(p)));
		}
		parts.push_back(std::move(part));
	}
	return parts;
}

namespace {

// A mesh instance's sub-geometry under a wreck (0x006e5df0(1)): its
// geometry's second when it has more than one, else none (-1: the object's
// flag 0x100 cleared, out of the scene's rays).
int wreckState(const physics::CollisionMeshFile& mesh, size_t geometry)
{
	return geometry < mesh.geometries.size() && mesh.geometries[geometry].subGeometries.size() > 1 ? 1 : -1;
}

// Where the segment a-b comes nearest the point c, squared (as PartCollision.cpp's).
float segmentDistanceSquared(const physics::Vec3& a, const physics::Vec3& b, const physics::Vec3& c)
{
	const physics::Vec3 d = b - a;
	const float span = physics::lengthSquared(d);
	const float along = span > 0 ? std::clamp(physics::dot(c - a, d) / span, 0.0f, 1.0f) : 0.0f;
	return physics::lengthSquared(a + d * along - c);
}

} // namespace

// A part's wreck (0x00654120 -> 0x00654070) runs 0x006539f0(node, 1) over
// its subtree: each node's collision instance (+0x4c) goes to its wreck
// sub-geometry (slot 0x30, 0x006e5df0), or with a single one out of the
// rays (slot 0x54(0, 0x100)); a repair runs it with 0 (sub-geometry 0, back
// in the rays). Every node of a shipped Titan part's subtree has two, the
// second its wreck's shape: none for the forcefields (the corridor and
// spawn room fields; a single face for the shields), the consoles' and the
// core room doors' wrecks, the guns' and their control stations' (the
// gun's only place within the repair tool's reach inside the hull,
// 0x004cc380 walking a hit node up to the nearest armour).
int GameWorld::titanMeshState(const Titan& titan, const TitanMesh& m)
{
	const bool wrecked = std::any_of(m.chain.begin(), m.chain.end(),
		[&](int part) { return part > 0 && titan.parts[static_cast<size_t>(part)].off; });
	return wrecked ? wreckState(*m.mesh, static_cast<size_t>(m.geometry)) : 0;
}

// The Titan's body (made by addBodies from its root's mesh) gets the whole
// tree's soldier and projectile LODs, each face reporting its part, at the
// sub-geometry its parts' wrecks leave it (titanMeshState).
void GameWorld::rebuildTitanMeshes(Titan& titan)
{
	TP("rebuildTitanMeshes");
	++titan.meshVersion;
	// Unknown until the soldier faces are compared below.
	titan.meshChanges.push_back({titan.meshVersion, false, true, {}, {}});
	if (titan.meshChanges.size() > 16) {
		titan.meshChanges.erase(titan.meshChanges.begin());
	}
	Body* body = findBody(titan.object);
	const world::Object* object = m_objects.find(titan.object);
	if (!body && object && m_files && m_collisionTemplates) {
		// A root mesh without a vehicle LOD (eu_titan_exterior_main_back) gets
		// no body from addBodies; the Titan's is made here: its box from the
		// root's mesh, no points of its own (it meets other objects as a
		// candidate's faces only).
		const world::ObjectTemplate& t = *object->objectTemplate();
		const std::string* name = collisionMeshOf(t);
		const physics::CollisionMeshFile* mesh = name ? m_collisionTemplates->mesh(*name, *m_files) : nullptr;
		physics::Vec3 low, high;
		if (mesh && meshBox(*mesh, low, high)) {
			Body made {};
			made.object = titan.object;
			made.boxMin = low;
			made.boxMax = high;
			made.radius = physics::boxRadius({low.x, low.y, low.z}, {high.x, high.y, high.z});
			made.objectRadius = made.radius;
			made.mass = number(t, "mass", 1);
			made.majorActor = integer(t, "isMajorActor", 0) != 0;
			made.controlObject = true;
			made.vehicleMesh = std::make_shared<physics::CollisionWorld>();
			made.body.position = {object->position().x, object->position().y, object->position().z};
			made.body.rotation =
				physics::Mat3::fromYawPitchRoll({object->rotation().x, object->rotation().y, object->rotation().z});
			made.body.setBounds(high - low);
			made.body.gravityModifier = 0;
			if (integer(t, "isSleeping", 0) != 0) {
				sleep(made); // 0x005f6ba0, as addBodies
			}
			m_bodies.push_back(std::move(made));
			body = &m_bodies.back();
		}
	}
	if (!body) {
		return;
	}
	// The team forcefields (collisionGroups 0x100 on the PAC Titan's doors,
	// spawn room, corridor and vehicle bay fields and its outer shield, 0x200
	// on the EU Titan's): an object of a team passes what carries its own
	// team's bit (0x006c3890 for a soldier, 0x006bb050 mesh against mesh;
	// the team the first PlayerControlObject up the object's tree's, slot
	// 0x9c; team 1 has 0x100, team 2 0x200); so each team's soldiers meet the
	// soldier mesh and the other team's fields' soldier LODs. The shipped
	// fields use their vehicle LOD for soldiers via the retail loader fallback.
	// The team rule also sorts vehicles (the vehicle bay's shield,
	// material 4117, lets its own team's in). A projectile has no
	// PlayerControlObject and group 8: rounds meet every field, and only a
	// penetrable material lets them through (the projectiles' penetration).
	auto soldier = std::make_shared<physics::CollisionWorld>();
	auto projectile = std::make_shared<physics::CollisionWorld>();
	std::shared_ptr<physics::CollisionWorld> teams[2];
	std::vector<std::shared_ptr<const Titan::VehiclePart>> vehicleParts;
	const auto soldierLod = [](const physics::CollisionMeshFile& mesh) {
		for (const physics::CollisionSubGeometry& part : physics::collisionParts(mesh, 0)) {
			if (physics::collisionLodFor(mesh, part, static_cast<uint32_t>(physics::CollisionUser::Soldier))) {
				return true;
			}
		}
		return false;
	};
	const auto live = [&](const TitanMesh& m) { return titanMeshState(titan, m) >= 0; };
	const bool teamFaces = std::any_of(titan.meshes.begin(), titan.meshes.end(),
		[&](const TitanMesh& m) { return (m.groups & 0x300) != 0 && live(m) && soldierLod(*m.mesh); });
	for (int team = 0; team < 2 && teamFaces; ++team) {
		teams[team] = std::make_shared<physics::CollisionWorld>();
	}
	for (TitanMesh& m : titan.meshes) {
		const int state = titanMeshState(titan, m);
		if (state < 0) {
			continue;
		}
		const uint32_t owner = m.node >= 0 ? titan.parts[static_cast<size_t>(m.node)].id : titan.object;
		// Its LODs: a part the bodies meet at the LOD they ask for (with its
		// own groups): the vehicle LOD for the vehicles, the soldier LOD
		// (the decks and floors) for the parachute and the dropped objects
		// (otherCollisionLod 2), the projectile LOD for 0. Made once per
		// mesh and sub-geometry: a rebuild (a part down or back) only picks
		// the live ones, and the merged worlds below take the parts' faces
		// (each part's world is the mesh's addMesh at that LOD; a LOD
		// without a part adds no faces).
		if (!m.lodPartsMade[state]) {
			m.lodParts[state] = titanLodParts(m, owner, static_cast<size_t>(state));
			m.lodPartsMade[state] = true;
		}
		const std::vector<std::shared_ptr<const TitanLodPart>>& lodParts = m.lodParts[state];
		const auto faces = [&lodParts](physics::CollisionUser user) -> const physics::CollisionWorld* {
			for (const std::shared_ptr<const TitanLodPart>& part : lodParts) {
				if (part->lod == static_cast<int>(user)) {
					return part->mesh.get();
				}
			}
			return nullptr;
		};
		const int field = m.groups & 0x300;
		if (const physics::CollisionWorld* lod = faces(physics::CollisionUser::Soldier)) {
			if (field == 0) {
				soldier->append(*lod);
			}
			for (int team = 0; team < 2 && teamFaces; ++team) {
				if (field == 0 || (field & (0x100 << team)) == 0) {
					teams[team]->append(*lod);
				}
			}
		}
		if (const physics::CollisionWorld* lod = faces(physics::CollisionUser::Projectile)) {
			projectile->append(*lod);
		}
		vehicleParts.insert(vehicleParts.end(), lodParts.begin(), lodParts.end());
	}
	titan.vehicleParts = std::move(vehicleParts);
	// The soldier faces that came or went: those of each mesh whose state
	// changed, its old sub-geometry's and its new one's (a mesh's LOD parts
	// sit in the Titan's frame).
	std::vector<int> nowLive(titan.meshes.size());
	for (size_t i = 0; i < titan.meshes.size(); ++i) {
		nowLive[i] = titanMeshState(titan, titan.meshes[i]);
	}
	if (titan.meshesLive.size() == nowLive.size() && body->soldierMesh) {
		Titan::MeshChange& change = titan.meshChanges.back();
		change.known = true;
		change.changed = false;
		for (size_t i = 0; i < nowLive.size(); ++i) {
			const TitanMesh& m = titan.meshes[i];
			if (nowLive[i] == titan.meshesLive[i]) {
				continue;
			}
			for (const int state : {titan.meshesLive[i], nowLive[i]}) {
				if (state < 0) {
					continue;
				}
				if (!m.lodPartsMade[state]) {
					change.known = false;
					break;
				}
				for (const std::shared_ptr<const TitanLodPart>& part : m.lodParts[state]) {
					if (part->lod != static_cast<int>(physics::CollisionUser::Soldier) || !part->mesh) {
						continue;
					}
					part->mesh->forEachFace([&](const physics::Vec3& a, const physics::Vec3& b, const physics::Vec3& c) {
						for (const physics::Vec3& p : {a, b, c}) {
							if (!change.changed) {
								change.low = change.high = p;
								change.changed = true;
							}
							change.low = {std::min(change.low.x, p.x), std::min(change.low.y, p.y), std::min(change.low.z, p.z)};
							change.high = {std::max(change.high.x, p.x), std::max(change.high.y, p.y), std::max(change.high.z, p.z)};
						}
					});
				}
			}
			if (!change.known) {
				break;
			}
		}
	}
	titan.meshesLive = std::move(nowLive);
	// The bots' shots at its parts (TitanCollision::shot, off the main thread) walk finer cells.
	{
		TP("w.titanFineIndex");
		projectile->buildFineIndex(2.0f);
	}
	body->teamSoldierMesh[0] = teams[0];
	body->teamSoldierMesh[1] = teams[1];
	body->soldierMesh = soldier;
	body->projectileMesh = projectile;
	// The cannons' collisionPart children, posed with the guns; under a
	// wrecked part each at its own instance's wreck sub-geometry
	// (0x006539f0 over the tree), or out with a single one.
	if (!titan.collisionPartsBuilt) {
		buildTitanCollisionParts(titan, *body);
		titan.collisionPartsBuilt = true;
	}
	for (Body::PartMesh& part : body->partMeshes) {
		const bool under = part.source >= 0 && static_cast<size_t>(part.source) < titan.meshes.size()
			&& titanMeshState(titan, titan.meshes[static_cast<size_t>(part.source)]) != 0;
		const int state = under && part.file ? wreckState(*part.file, part.geometry) : 0;
		part.off = state < 0;
		part.wrecked = state > 0;
	}
	// The radius (0x00562090): half the diagonal of the root's box across x
	// and z; its bottom (0x005aa090: the box's lowest y).
	titan.radius = 0.5f * std::sqrt((body->boxMax.x - body->boxMin.x) * (body->boxMax.x - body->boxMin.x)
									 + (body->boxMax.z - body->boxMin.z) * (body->boxMax.z - body->boxMin.z));
	titan.bottom = body->boxMin.y;
	titan.meshesDirty = false;
}

void GameWorld::stepTitanSpawnPoints(Titan& titan)
{
	const world::Object* object = m_objects.find(titan.object);
	if (!object) {
		return;
	}
	const physics::Mat3 rotation =
		physics::Mat3::fromYawPitchRoll({object->rotation().x, object->rotation().y, object->rotation().z});
	const physics::Vec3 at {object->position().x, object->position().y, object->position().z};
	for (const std::vector<Titan::Spawn>* list : {&titan.spawnPoints, &titan.carried}) {
		for (const Titan::Spawn& spawn : *list) {
			if (world::Object* point = m_objects.find(spawn.object)) {
				const physics::Vec3 p = at + rotation.transform(spawn.offset);
				point->setPosition({p.x, p.y, p.z});
				point->setRotation({object->rotation().x + spawn.yaw, 0, 0});
			}
		}
	}
}

// A Titan's carried objects go with it: its spawners first (they hold
// their objects by reference), its supply point.
void GameWorld::removeTitanCarried(Titan& titan)
{
	for (const Titan::Spawn& spawn : titan.carried) {
		const auto erase = [&](auto& list) {
			list.erase(std::remove_if(list.begin(), list.end(),
						   [&](const std::unique_ptr<ObjectSpawner>& s) { return s->object().id() == spawn.object; }),
				list.end());
		};
		erase(m_spawners);
		erase(m_newSpawners);
		m_crates.erase(std::remove_if(m_crates.begin(), m_crates.end(), [&](const Crate& c) { return c.object == spawn.object; }),
			m_crates.end());
		m_objects.remove(spawn.object);
	}
	titan.carried.clear();
}

std::vector<uint32_t> GameWorld::titanSpawnPoints(int team) const
{
	std::vector<uint32_t> list;
	for (const Titan& titan : m_titans) {
		if (titan.team == team) {
			for (const Titan::Spawn& spawn : titan.spawnPoints) {
				if (spawn.object) {
					list.push_back(spawn.object);
				}
			}
		}
	}
	return list;
}

physics::Vec3 GameWorld::titanAim(const Titan& titan) const
{
	const world::Object* object = m_objects.find(titan.object);
	if (!object) {
		return {};
	}
	const physics::Vec3 at {object->position().x, object->position().y, object->position().z};
	if (const Body* body = const_cast<GameWorld*>(this)->findBody(titan.object)) {
		return at + body->body.rotation.transform((body->boxMin + body->boxMax) * 0.5f);
	}
	return at;
}

std::vector<GameWorld::TitanInfo> GameWorld::titans() const
{
	std::vector<TitanInfo> list;
	for (const Titan& titan : m_titans) {
		const world::Object* object = m_objects.find(titan.object);
		if (!object || titan.parts.empty()) {
			continue;
		}
		TitanInfo info;
		info.object = titan.object;
		info.team = titan.team;
		info.controlPoint = titan.controlPoint;
		info.position = {object->position().x, object->position().y, object->position().z};
		info.velocity = titan.velocity;
		const TitanPart& root = titan.parts[0];
		info.hitPoints = root.hitPoints;
		info.maxHitPoints = root.maxHitPoints;
		info.percent = titanPercent(root);
		info.shield = info.percent > kMoveAbove;
		info.canMove = info.percent > kMoveAbove;
		info.wreck = titan.wrecked;
		info.radius = titan.radius;
		info.effectLevel = root.effectLevel;
		info.coreExplosion = titan.coreExplosion;
		info.healthActivationLevel = root.healthActivationLevel;
		info.nametagPushes = root.nametagPushes;
		for (auto it = titan.targets.rbegin(); it != titan.targets.rend(); ++it) {
			if (it->first <= m_ticks) {
				info.hasTarget = true;
				info.target = {it->second.first, 0, it->second.second};
				break;
			}
		}
		for (const TitanPart& part : titan.parts) {
			if (part.kind == TitanPartInfo::Console) {
				++info.consoles;
				info.consolesLeft += part.state == 0 ? 1 : 0;
			} else if (part.kind == TitanPartInfo::CoreDoors) {
				info.coreExposed = info.coreExposed || part.state != 0;
			} else if (part.kind == TitanPartInfo::Core) {
				info.coreDestroyed = info.coreDestroyed || part.state != 0;
			}
		}
		list.push_back(info);
	}
	return list;
}

bool GameWorld::titanLocalRay(uint32_t titan, int team, const physics::Vec3& from, const physics::Vec3& to, float& fraction) const
{
	TP("titanLocalRay");
	fraction = 1;
	const Body* body = findBody(titan);
	if (!body) {
		return false;
	}
	const physics::CollisionWorld* mesh = (team == 1 || team == 2) && body->teamSoldierMesh[team - 1]
		? body->teamSoldierMesh[team - 1].get()
		: body->soldierMesh.get();
	physics::CollisionWorld::Hit hit {};
	if (!mesh || !mesh->raycast(from, to, hit)) {
		return false;
	}
	fraction = hit.fraction;
	return true;
}

uint32_t GameWorld::titanLocalShot(uint32_t titan, const physics::Vec3& from, const physics::Vec3& to) const
{
	TP("titanLocalShot");
	const Body* body = findBody(titan);
	physics::CollisionWorld::Hit hit {};
	if (!body || !raycastBody(*body, from, to, hit)) {
		return 0;
	}
	// A part's face of another material than its armour's is a child's it carries (a console's corridor forcefield,
	// veh_titan_shield_blue_in 4115, which stops the rounds and takes no damage): the hull's, as far as the aim goes.
	const Titan* t = nullptr;
	int index = 0;
	if (hit.owner && hit.owner != titan && titanPart(hit.owner, t, index)) {
		const auto& settings = t->parts[static_cast<size_t>(index)].t->settings();
		const auto armour = settings.find("armor.defaultMaterial");
		if (armour == settings.end() || static_cast<uint32_t>(std::atoi(armour->second.c_str())) != hit.material) {
			return titan;
		}
	}
	return hit.owner ? hit.owner : titan;
}

std::shared_ptr<const GameWorld::TitanCollision> GameWorld::titanCollision(uint32_t titan) const
{
	const Body* body = findBody(titan);
	if (!body) {
		return nullptr;
	}
	auto made = std::make_shared<TitanCollision>();
	made->titan = titan;
	made->soldier = body->soldierMesh;
	made->teamSoldier[0] = body->teamSoldierMesh[0];
	made->teamSoldier[1] = body->teamSoldierMesh[1];
	made->projectile = body->projectileMesh;
	if (!body->partMeshes.empty()) {
		poseCollisionParts(*body);
		made->partReach = body->partReach;
		for (const Body::PartMesh& part : body->partMeshes) {
			const std::shared_ptr<const physics::CollisionWorld>& lod = part.lod[body->collisionWrecked || part.wrecked ? 1 : 0];
			if (lod && !part.off) {
				made->parts.push_back({lod, part.rotation, part.position, part.radius});
			}
		}
	}
	for (const Titan& t : m_titans) {
		for (const TitanPart& part : t.parts) {
			const auto& settings = part.t->settings();
			const auto armour = settings.find("armor.defaultMaterial");
			made->armour[part.id] = armour == settings.end() ? -1 : static_cast<int64_t>(static_cast<uint32_t>(std::atoi(armour->second.c_str())));
		}
	}
	return made;
}

bool GameWorld::TitanCollision::ray(int team, const physics::Vec3& from, const physics::Vec3& to, float& fraction) const
{
	fraction = 1;
	const physics::CollisionWorld* mesh = (team == 1 || team == 2) && teamSoldier[team - 1] ? teamSoldier[team - 1].get() : soldier.get();
	physics::CollisionWorld::Hit hit {};
	if (!mesh || !mesh->raycastShared(from, to, hit)) {
		return false;
	}
	fraction = hit.fraction;
	return true;
}

// titanLocalShot on the copy: raycastBody's root LOD and posed parts, then the armour's test.
uint32_t GameWorld::TitanCollision::shot(const physics::Vec3& from, const physics::Vec3& to) const
{
	physics::CollisionWorld::Hit hit {}, candidate {};
	float best = 2;
	if (projectile && projectile->raycastShared(from, to, candidate)) {
		best = candidate.fraction;
		hit = candidate;
	}
	if (!parts.empty() && segmentDistanceSquared(from, to, {}) <= partReach * partReach) {
		for (const Part& part : parts) {
			if (segmentDistanceSquared(from, to, part.position) > part.radius * part.radius) {
				continue;
			}
			const physics::Vec3 a = part.rotation.untransform(from - part.position);
			const physics::Vec3 b = part.rotation.untransform(to - part.position);
			if (part.lod->raycastShared(a, b, candidate) && candidate.fraction < best) {
				best = candidate.fraction;
				hit = candidate;
			}
		}
	}
	if (best > 1) {
		return 0;
	}
	if (hit.owner && hit.owner != titan) {
		if (const auto found = armour.find(hit.owner); found != armour.end() && found->second != static_cast<int64_t>(hit.material)) {
			return titan;
		}
	}
	return hit.owner ? hit.owner : titan;
}

bool GameWorld::titanPartAimPoint(uint32_t id, physics::Vec3& local) const
{
	const Titan* titan = nullptr;
	int index = 0;
	const Body* body = titanPart(id, titan, index) ? findBody(titan->object) : nullptr;
	if (!body || !body->projectileMesh) {
		return false;
	}
	const auto& settings = titan->parts[static_cast<size_t>(index)].t->settings();
	const auto found = settings.find("armor.defaultMaterial");
	const uint32_t armour = found == settings.end() ? 0 : static_cast<uint32_t>(std::atoi(found->second.c_str()));
	physics::Vec3 sum;
	float area = 0;
	body->projectileMesh->forEachFaceNear(titan->parts[static_cast<size_t>(index)].position, 25,
		[&](const physics::Vec3& a, const physics::Vec3& b, const physics::Vec3& c, uint32_t material, uint32_t owner) {
			if (owner == id && material == armour) {
				const float w = std::sqrt(physics::lengthSquared(physics::cross(b - a, c - a))) + 1e-6f;
				sum = sum + (a + b + c) * (w / 3);
				area += w;
			}
		});
	if (area <= 0) {
		return false;
	}
	local = sum * (1 / area);
	return true;
}

physics::Vec3 GameWorld::titanToLocal(uint32_t titan, const physics::Vec3& world) const
{
	const Body* body = findBody(titan);
	return body ? body->body.rotation.untransform(world - body->body.position) : world;
}

physics::Vec3 GameWorld::titanToWorld(uint32_t titan, const physics::Vec3& local) const
{
	const Body* body = findBody(titan);
	return body ? body->body.position + body->body.rotation.transform(local) : local;
}

uint32_t GameWorld::titanMeshVersion(uint32_t titan) const
{
	for (const Titan& t : m_titans) {
		if (t.object == titan) {
			return t.meshVersion;
		}
	}
	return 0;
}

bool GameWorld::titanMeshChange(uint32_t titan, uint32_t since, physics::Vec3& low, physics::Vec3& high, bool& changed) const
{
	changed = false;
	for (const Titan& t : m_titans) {
		if (t.object != titan) {
			continue;
		}
		if (since > t.meshVersion) {
			return false;
		}
		// Every rebuild after `since` must be on record and known.
		uint32_t next = since + 1;
		for (const Titan::MeshChange& change : t.meshChanges) {
			if (change.version < next) {
				continue;
			}
			if (change.version != next || !change.known) {
				return false;
			}
			if (change.changed) {
				low = changed ? physics::Vec3 {std::min(low.x, change.low.x), std::min(low.y, change.low.y), std::min(low.z, change.low.z)} : change.low;
				high = changed ? physics::Vec3 {std::max(high.x, change.high.x), std::max(high.y, change.high.y), std::max(high.z, change.high.z)} : change.high;
				changed = true;
			}
			++next;
		}
		return next == t.meshVersion + 1;
	}
	return false;
}

std::vector<GameWorld::TitanPartInfo> GameWorld::titanParts(int team, uint32_t objectId) const
{
	std::vector<TitanPartInfo> list;
	for (const Titan& titan : m_titans) {
		const world::Object* object = m_objects.find(titan.object);
		if (titan.team != team || !object || (objectId && titan.object != objectId)) {
			continue;
		}
		const physics::Mat3 rotation =
			physics::Mat3::fromYawPitchRoll({object->rotation().x, object->rotation().y, object->rotation().z});
		const physics::Vec3 at {object->position().x, object->position().y, object->position().z};
		for (size_t i = 1; i < titan.parts.size(); ++i) {
			const TitanPart& part = titan.parts[i];
			TitanPartInfo info;
			info.name = part.t->name();
			info.id = part.id;
			info.kind = part.kind;
			info.hitPoints = part.hitPoints;
			info.maxHitPoints = part.maxHitPoints;
			info.wreck = part.state != 0;
			info.position = at + rotation.transform(part.position);
			info.percent = titanPercent(part);
			info.healthActivationLevel = part.healthActivationLevel;
			info.nametagPushes = part.nametagPushes;
			for (size_t s = 0; s < titan.seatParts.size(); ++s) {
				info.seat = titan.seatParts[s] == static_cast<int>(i) ? static_cast<int>(s) : info.seat;
			}
			list.push_back(info);
		}
	}
	return list;
}

// The combat areas binding the Titans (vehicle category 4, 0x004d9cc0):
// the point must lie inside them (0x004ca7d0) and, near a border, not
// closer to it than 1.25 radii (0x005aba40 -> 0x005ab740 -> 0x004cad50).
bool GameWorld::titanTerrainClear(const Titan&, float x, float z) const
{
	if (!m_combatAreas || !m_combatAreas->use || !m_combatAreas->any(4)) {
		return true;
	}
	if (!m_combatAreas->inside(x, z, 4)) {
		return false;
	}
	return true;
}

GameWorld::TitanMove GameWorld::moveTitan(int team, float x, float z)
{
	Titan* titan = nullptr;
	for (Titan& t : m_titans) {
		if (t.team == team && !t.wrecked) {
			titan = &t;
		}
	}
	if (!titan) {
		return TitanMove::NoTitan;
	}
	if (m_time - titan->lastOrder < titan->orderInterval) {
		return TitanMove::TooSoon;
	}
	if (!titanTerrainClear(*titan, x, z) || !allowTitanMovement) {
		return TitanMove::Unable;
	}
	titan->lastOrder = m_time;
	titan->targets[m_ticks + static_cast<uint32_t>(std::lround(kOrderDelay * 30.0f))] = {x, z};
	// The order to everyone (0x0050f1f0: 0x005ab040, 0x00509990(9, 0)).
	m_titanSyncOut.push_back(titanSyncOf(*titan, true));
	return TitanMove::Accepted;
}

// The tall static objects (0x00562360, made once at the manager's start):
// objects with a static response whose box reaches up to the lowest
// Titan's bottom; with the Titans themselves, what a Titan steers round
// (0x005626a0), each by its position and radius (0x00562090).
void GameWorld::findTitanObstacles()
{
	m_titanObstacles.clear();
	m_titanObstaclesFound = true;
	if (!m_collisionTemplates || !m_files) {
		return;
	}
	// A joined client's are its ghosts' Titans (stepTitanSync).
	const std::vector<Titan>& titans = m_titans.empty() ? m_remoteTitans : m_titans;
	float lowest = 1e30f;
	for (const Titan& titan : titans) {
		if (const world::Object* object = m_objects.find(titan.object)) {
			lowest = std::min(lowest, object->position().y + titan.bottom);
		}
	}
	for (const auto& owned : m_objects.objects()) {
		const world::ObjectTemplate* t = owned->objectTemplate();
		if (!t || titanByObject(owned->id()) || isRemoteTitan(owned->id()) || integer(*t, "hasMobilePhysics", 0) != 0) {
			continue;
		}
		const std::string* name = collisionMeshOf(*t);
		const physics::CollisionMeshFile* mesh = name ? m_collisionTemplates->mesh(*name, *m_files) : nullptr;
		physics::Vec3 low, high;
		if (!mesh || !meshBox(*mesh, low, high) || owned->position().y + high.y < lowest) {
			continue;
		}
		const float radius = 0.5f * std::sqrt((high.x - low.x) * (high.x - low.x) + (high.z - low.z) * (high.z - low.z));
		m_titanObstacles.push_back({{owned->position().x, owned->position().y, owned->position().z}, radius});
	}
}

// Moves the Titan's object and body (0x005aa0e0: the position, then the
// node's velocity across x and z); its spawn points follow. Soldiers
// standing in or on it ride along by its velocity (the node's, which the
// soldier node's step 0x006ca660 takes as its carry and 0x006ca3b0 adds:
// SoldierBody::carry).
void GameWorld::moveTitanBody(Titan& titan, const physics::Vec3& delta)
{
	world::Object* object = m_objects.find(titan.object);
	if (!object) {
		return;
	}
	const world::Vec3 at = object->position();
	object->setPosition({at.x + delta.x, at.y + delta.y, at.z + delta.z});
	if (Body* body = findBody(titan.object)) {
		body->lastPosition = body->body.position;
		body->body.position = body->body.position + delta;
		body->body.velocity = titan.velocity;
		body->body.angularVelocity = {};
		body->response = physics::ContactResponse {}; // the sync moves it, no contact does
	}
	// Moving (|vx| + |vz| at least *0x00a6afc4 = 1e-4), it wakes every
	// node round it (0x006bfad0: the sphere query of its radius, 0x00562090,
	// flags 0x1000108; slot 0x160 on each but itself and the major actors,
	// slot 0x1c4), so what lies on its decks (a hub, a sentry gun, a
	// shield) is a mover again and its contacts with the moving decks
	// carry it along; asleep, the decks would slide out from under it.
	if (std::fabs(titan.velocity.x) + std::fabs(titan.velocity.z) >= 1e-4f) {
		const physics::Vec3 centre {object->position().x, object->position().y, object->position().z};
		for (Body& other : m_bodies) {
			if (other.object != titan.object && !other.majorActor && !other.held && other.sleep.asleep() && !isTitan(other.object)
				&& physics::lengthSquared(other.body.position - centre) <= titan.radius * titan.radius) {
				wake(other);
			}
		}
	}
	stepTitanSpawnPoints(titan);
}

void GameWorld::rideTitanIfOn(uint32_t object, uint32_t surfaceObject)
{
	const Titan* titan = surfaceObject ? titanByObject(surfaceObject) : nullptr;
	const world::Object* placed = m_objects.find(object);
	const Body* body = titan ? findBody(titan->object) : nullptr;
	if (!body || !placed) {
		return;
	}
	const physics::Vec3 at {placed->position().x, placed->position().y, placed->position().z};
	m_titanRiders.push_back({object, titan->object, body->body.rotation.untransform(at - body->body.position)});
}

void GameWorld::stepTitanRiders()
{
	for (auto it = m_titanRiders.begin(); it != m_titanRiders.end();) {
		world::Object* placed = m_objects.find(it->object);
		const Body* titan = findBody(it->titan);
		Body* own = findBody(it->object);
		if (!placed || !titan || (own && !own->fixed)) {
			if (own && !titan) {
				own->fixed = false; // held by a Titan that has gone: it falls
			}
			it = m_titanRiders.erase(it);
			continue;
		}
		const physics::Vec3 at = titan->body.position + titan->body.rotation.transform(it->offset);
		placed->setPosition({at.x, at.y, at.z});
		if (own) {
			own->lastPosition = own->body.position;
			own->body.position = at;
		}
		++it;
	}
}

void GameWorld::stepTitans(float seconds)
{
	TP("stepTitans");
	if (m_titans.empty()) {
		return;
	}
	for (auto it = m_titans.begin(); it != m_titans.end();) {
		if (!m_objects.find(it->object)) {
			for (const Titan::Spawn& spawn : it->spawnPoints) {
				m_objects.remove(spawn.object);
			}
			removeTitanCarried(*it);
			it = m_titans.erase(it);
		} else {
			++it;
		}
	}
	for (Titan& titan : m_titans) {
		if (titan.meshesDirty) {
			rebuildTitanMeshes(titan);
		}
	}
	if (!m_titanObstaclesFound && std::all_of(m_titans.begin(), m_titans.end(), [](const Titan& t) { return !t.meshesDirty; })) {
		findTitanObstacles();
	}
	// In the sync object's order, team 1's Titan then team 2's (0x00561e20:
	// +8, then +0xc), each steering off the other where it now stands.
	std::vector<Titan*> ordered;
	for (Titan& titan : m_titans) {
		ordered.push_back(&titan);
	}
	std::stable_sort(ordered.begin(), ordered.end(), [](const Titan* a, const Titan* b) { return a->team < b->team; });
	for (Titan* each : ordered) {
		Titan& titan = *each;
		// The parts' armour update (0x00654d80 on the server): destroyed
		// with the root's or the parent's armour at or below their levels,
		// and burning down below their critical damage
		// (hpLostWhileCriticalDamage a second, taken each whole second).
		// In every game mode: it is each armour's own update (the object
		// manager's, 0x006ffa30 -> slot 0xa8), gated on the server alone
		// (slot 0x144), while only the movement is gpm_ti's (0x00561e20).
		for (size_t i = 1; i < titan.parts.size(); ++i) {
			TitanPart& part = titan.parts[i];
			if (part.state != 0) {
				continue;
			}
			const TitanPart& parent = titan.parts[static_cast<size_t>(std::max(part.parent, 0))];
			if ((part.destroyOnRootLevel >= 0 && titanPercent(titan.parts[0]) <= part.destroyOnRootLevel)
				|| (part.destroyOnParentLevel >= 0 && titanPercent(parent) <= part.destroyOnParentLevel)) {
				titanDamage(part.id, part.hitPoints, -1, true);
				continue;
			}
			if (part.criticalDamage > 0 && part.hpLostWhileCritical > 0 && part.hitPoints < part.criticalDamage) {
				part.criticalTime += seconds;
				if (part.criticalTime >= 1.0f) {
					const float loss = part.hpLostWhileCritical * part.criticalTime;
					part.criticalTime = 0;
					titanDamage(part.id, loss, -1, true);
				}
			} else {
				part.criticalTime = 0;
			}
		}
		if (titan.meshesDirty) {
			rebuildTitanMeshes(titan);
		}
		world::Object* object = m_objects.find(titan.object);
		if (object) {
			// Its armour effects follow it.
			m_effects.setAnchor(titan.object, {object->position().x, object->position().y, object->position().z},
				physics::Mat3::fromYawPitchRoll({object->rotation().x, object->rotation().y, object->rotation().z}));
		}
		if (object && titan.wrecked) {
			// The wreck coasts to a stop (no push: velocity x 0.99 a tick).
			titan.velocity = titan.velocity * std::pow(kDamping, seconds * 30.0f);
			moveTitanBody(titan, titan.velocity * seconds);
			stepTitanWreck(titan, seconds);
			continue;
		}
		if (!object || !titanModeOn()) {
			titan.velocity = {};
			if (Body* body = findBody(titan.object)) {
				body->body.velocity = {};
			}
			continue;
		}
		// The order in force (0x005ab4b0): the latest whose tick has come.
		auto target = titan.targets.end();
		for (auto it = titan.targets.begin(); it != titan.targets.end() && it->first <= m_ticks; ++it) {
			target = it;
		}
		if (target == titan.targets.end()) {
			// None yet: the server gives the Titan one at its own place, two
			// seconds on, once it has none at all (0x005aca70's server side:
			// +0x44 empty -> 0x005abba0 with the tick + round(2 / tick length),
			// then the order event to everyone, 0x00509990(9, 0)); till then
			// it hangs where it was spawned.
			const float x = object->position().x, z = object->position().z;
			if (titan.targets.empty() && titanTerrainClear(titan, x, z)) {
				titan.targets[m_ticks + static_cast<uint32_t>(std::lround(kOrderDelay * 30.0f))] = {x, z};
				m_titanSyncOut.push_back(titanSyncOf(titan, true));
			}
			moveTitanBody(titan, {});
			continue;
		}
		const bool canMove = titanPercent(titan.parts[0]) > kMoveAbove;
		const Titan::SyncState from {titan.velocity.x, titan.velocity.z, object->position().x, object->position().z};
		const Titan::SyncState to =
			titanMoveTick(titan, m_titans, from, target->second.first, target->second.second, true, canMove, seconds);
		titan.velocity = {to.velocityX, 0, to.velocityZ};
		moveTitanBody(titan, {to.x - from.x, 0, to.z - from.z});
		object->setPosition({to.x, object->position().y, to.z}); // the state's own place, as a client's sync takes it
	}
	// Every 30 ticks (*0x00a6746c) with both Titans there, the server sends
	// both their states (0x00561e20's case 3 -> 0x005ab040, 0x00509990(9, 2)).
	if (titanModeOn() && m_titans.size() >= 2 && m_ticks >= m_titanSyncSent + 30) {
		m_titanSyncSent = m_ticks;
		for (const Titan* titan : titansByTeam(m_titans)) {
			if (!titan->targets.empty()) {
				m_titanSyncOut.push_back(titanSyncOf(*titan, false));
			}
		}
	}
}

// 0x005aca70's loop body. The push towards the target is min(0.33, (distance
// - 5) x 5) while the Titan may move, nothing before the order's tick
// (local_c / local_8 start at 0); the others within 50 m of its edge
// (0x005626a0) and a combat area's border within 1.25 radii (0x005ab740)
// turn it, the sum scaled back to the push's length; then velocity = 0.99
// x (velocity + push x tick) and the place moves by it. With
// sv.allowTitanMovement off (+0x59) the velocity is 0 and it stays.
GameWorld::Titan::SyncState GameWorld::titanMoveTick(const Titan& titan, const std::vector<Titan>& titans,
	const Titan::SyncState& from, float targetX, float targetZ, bool pushing, bool canMove, float seconds) const
{
	const float x = from.x, z = from.z;
	float ax = 0, az = 0;
	if (pushing) {
		float dx = targetX - x, dz = targetZ - z;
		const float distance = std::sqrt(dx * dx + dz * dz);
		if (distance > 0) {
			dx /= distance;
			dz /= distance;
		}
		const float push = std::min(canMove ? kPush : 0.0f, std::max(distance - kArrival, 0.0f) * kPushPerMetre);
		ax = dx * push;
		az = dz * push;
	}
	// Steering off the others (0x005626a0): the other Titans and the tall
	// static objects within the avoidance range of its edge.
	float avoidX = 0, avoidZ = 0;
	const auto avoid = [&](float ox, float oz, float radius) {
		const float px = x - ox, pz = z - oz;
		const float d2 = px * px + pz * pz;
		const float d = std::sqrt(d2);
		if (d > titan.radius + radius + kAvoidRange) {
			return;
		}
		const float gap = std::clamp(d - (titan.radius + radius), 0.0f, kAvoidRange);
		if (d2 > 0) {
			const float f = (kAvoidRange - gap) * kAvoidStrength / d;
			avoidX += px * f;
			avoidZ += pz * f;
		}
	};
	for (const Titan& other : titans) {
		const world::Object* o = &other != &titan ? m_objects.find(other.object) : nullptr;
		if (o) {
			avoid(o->position().x, o->position().z, other.radius);
		}
	}
	for (const auto& [at, radius] : m_titanObstacles) {
		avoid(at.x, at.z, radius);
	}
	// A combat area's border within 1.25 radii (0x005ab740) pushes it in.
	float borderX = 0, borderZ = 0;
	if (m_combatAreas && m_combatAreas->use) {
		float d = 0, bx = 0, bz = 0;
		if (m_combatAreas->nearestBorder(x, z, titan.radius * 1.25f, 4, d, bx, bz) && d < titan.radius * 1.25f) {
			borderX = -bx * kBorderStrength;
			borderZ = -bz * kBorderStrength;
		}
	}
	Titan::SyncState to = from;
	if (!allowTitanMovement) {
		to.velocityX = to.velocityZ = 0;
		return to;
	}
	const float wanted = std::sqrt(ax * ax + az * az);
	float sx = ax + avoidX + borderX, sz = az + avoidZ + borderZ;
	const float sum = std::sqrt(sx * sx + sz * sz);
	if (sum > 0) {
		sx *= wanted / sum;
		sz *= wanted / sum;
	}
	to.velocityX = kDamping * (sx * seconds + from.velocityX);
	to.velocityZ = kDamping * (sz * seconds + from.velocityZ);
	to.x = from.x + to.velocityX * seconds;
	to.z = from.z + to.velocityZ * seconds;
	return to;
}

// The sync object's two Titans in its order: team 1's (+8), then team 2's
// (+0xc).
std::vector<GameWorld::Titan*> GameWorld::titansByTeam(std::vector<Titan>& list)
{
	std::vector<Titan*> sorted;
	for (int team = 1; team <= 2; ++team) {
		for (Titan& titan : list) {
			if (titan.team == team && m_objects.find(titan.object)) {
				sorted.push_back(&titan);
				break;
			}
		}
	}
	return sorted;
}

// 0x005ab040: the team, the last order (+0x40's last) and the last state
// (+0x4c's last; the server's is the Titan as it stands after this tick).
GameWorld::TitanSync GameWorld::titanSyncOf(const Titan& titan, bool order) const
{
	TitanSync m;
	m.order = order;
	m.team = titan.team;
	if (!titan.targets.empty()) {
		m.orderTick = titan.targets.rbegin()->first;
		m.targetX = titan.targets.rbegin()->second.first;
		m.targetZ = titan.targets.rbegin()->second.second;
	}
	m.stateTick = m_ticks;
	m.velocityX = titan.velocity.x;
	m.velocityZ = titan.velocity.z;
	if (const world::Object* object = m_objects.find(titan.object)) {
		m.x = object->position().x;
		m.z = object->position().z;
	}
	return m;
}

std::vector<GameWorld::TitanSync> GameWorld::titanSyncState() const
{
	std::vector<TitanSync> list;
	for (const Titan& titan : m_titans) {
		if (!titan.targets.empty() && m_objects.find(titan.object)) {
			list.push_back(titanSyncOf(titan, true));
		}
	}
	return list;
}

// A client's message (0x00562100, category 9). Id 0: the order goes in
// (0x005abba0: unless one is there for that tick, and only for a point
// inside the combat areas binding the Titans, 0x005aba40) and the state at
// its tick, the states after it dropped (0x005ab670). Id 2 (0x005ab8a0):
// kept among the server's (+0x54); once the client has states, at the
// earlier of the server's last tick and its own (the server's state there,
// else none) a velocity or position differing by more than FLT_EPSILON
// (*0x00a6af94, *0x00a6afc8: 0x34000000) replaces the client's state there
// and drops those after, so the next step goes on from it.
void GameWorld::titanSyncMessage(const TitanSync& m)
{
	Titan* titan = nullptr;
	for (Titan& t : m_remoteTitans) {
		if (t.team == m.team) {
			titan = &t;
		}
	}
	if (!titan) {
		return;
	}
	const Titan::SyncState state {m.velocityX, m.velocityZ, m.x, m.z};
	if (m.order) {
		if (!titan->targets.count(m.orderTick) && titanTerrainClear(*titan, m.targetX, m.targetZ)) {
			titan->targets[m.orderTick] = {m.targetX, m.targetZ};
		}
		titan->states.erase(titan->states.lower_bound(m.stateTick), titan->states.end());
		titan->states[m.stateTick] = state;
		return;
	}
	titan->serverStates[m.stateTick] = state;
	if (titan->states.empty()) {
		return;
	}
	const uint32_t at = std::min(titan->serverStates.rbegin()->first, titan->states.rbegin()->first);
	const auto server = titan->serverStates.find(at);
	const auto own = titan->states.find(at);
	if (server == titan->serverStates.end() || own == titan->states.end()) {
		return;
	}
	const float epsilon = 1.1920929e-7f; // 0x34000000
	const Titan::SyncState& a = server->second;
	const Titan::SyncState& b = own->second;
	if (std::fabs(a.velocityZ - b.velocityZ) > epsilon || std::fabs(a.velocityX - b.velocityX) > epsilon
		|| std::fabs(a.z - b.z) > epsilon || std::fabs(a.x - b.x) > epsilon) {
		const Titan::SyncState taken = a;
		titan->states.erase(titan->states.lower_bound(at), titan->states.end());
		titan->states[at] = taken;
	}
}

// 0x005aa0e0 on a client's Titan: the object across x and z (its y kept),
// the node's velocity across x and z.
void GameWorld::placeSyncedTitan(Titan& titan, const Titan::SyncState& state)
{
	world::Object* object = m_objects.find(titan.object);
	if (!object) {
		return;
	}
	const world::Vec3 at = object->position();
	object->setPosition({state.x, at.y, state.z});
	if (Body* body = findBody(titan.object)) {
		body->lastPosition = body->body.position;
		body->body.position.x = state.x;
		body->body.position.z = state.z;
		body->body.velocity = {state.velocityX, 0, state.velocityZ};
		body->body.angularVelocity = {};
	}
}

// 0x005aca70 on a client (its server-only first order left out): with an
// order in force at `tick` (0x005ab4b0) the Titan goes from its last state
// before `tick` (placed there, 0x005aa0e0) a tick at a time up to it, each
// state kept (0x005ab670, dropping those after) and placed.
void GameWorld::stepRemoteTitanSync(Titan& titan, uint32_t tick)
{
	auto order = titan.targets.end();
	for (auto it = titan.targets.begin(); it != titan.targets.end() && it->first <= tick; ++it) {
		order = it;
	}
	auto base = titan.states.lower_bound(tick);
	if (order == titan.targets.end() || base == titan.states.begin()) {
		return;
	}
	--base;
	// +0x35: its armour's percent above 60 (the first armour's vtable 0x40).
	const bool canMove = titan.parts.empty() || titanPercent(titan.parts[0]) > kMoveAbove;
	Titan::SyncState state = base->second;
	placeSyncedTitan(titan, state);
	for (uint32_t at = base->first + 1; at <= tick; ++at) {
		state = titanMoveTick(titan, m_remoteTitans, state, order->second.first, order->second.second, order->first <= at,
			canMove, 1.0f / 30.0f);
		titan.states.erase(titan.states.lower_bound(at), titan.states.end());
		titan.states[at] = state;
		placeSyncedTitan(titan, state);
	}
	titan.velocity = {state.velocityX, 0, state.velocityZ};
	titan.syncPlaced = true;
}

// 0x00561e20 on a client (gpm_ti only). With one Titan, its step to the
// tick; with both (case 3) each goes back to the earlier of their last
// states (0x005aa570, 0x005ab840 keeping it and dropping those after,
// 0x005aab10 placing it) and both step on together a tick at a time, so a
// state the server replaced moves the other Titan's steering too. States
// 1000 ticks old (*0x00a67470) go (0x005aaab0). The rewrite takes the
// earlier only of the Titans with states (a client without an order for
// one would go back to tick 0 each frame).
void GameWorld::stepTitanSync(uint32_t tick)
{
	for (Titan& titan : m_remoteTitans) {
		titan.syncPlaced = false;
	}
	if (!titanModeOn()) {
		return;
	}
	if (!m_titanObstaclesFound && !m_remoteTitans.empty()
		&& std::all_of(m_remoteTitans.begin(), m_remoteTitans.end(), [](const Titan& t) { return !t.meshesDirty; })) {
		findTitanObstacles();
	}
	const std::vector<Titan*> titans = titansByTeam(m_remoteTitans);
	if (titans.size() == 1) {
		stepRemoteTitanSync(*titans.front(), tick);
	} else if (titans.size() == 2) {
		uint32_t from = tick;
		bool any = false;
		for (const Titan* titan : titans) {
			if (!titan->states.empty()) {
				from = any ? std::min(from, titan->states.rbegin()->first) : titan->states.rbegin()->first;
				any = true;
			}
		}
		if (any) {
			for (Titan* titan : titans) {
				if (const auto it = titan->states.find(from); it != titan->states.end()) {
					titan->states.erase(std::next(it), titan->states.end());
					placeSyncedTitan(*titan, it->second);
					titan->velocity = {it->second.velocityX, 0, it->second.velocityZ};
					titan->syncPlaced = true;
				}
			}
			for (uint32_t at = from + 1; at <= tick; ++at) {
				for (Titan* titan : titans) {
					stepRemoteTitanSync(*titan, at);
				}
			}
		}
	}
	for (Titan* titan : titans) {
		if (tick > 1000) {
			titan->states.erase(titan->states.begin(), titan->states.lower_bound(tick - 1000));
			titan->serverStates.erase(titan->serverStates.begin(), titan->serverStates.lower_bound(tick - 1000));
		}
	}
}

bool GameWorld::titanSyncPlaced(uint32_t object, physics::Vec3* velocity) const
{
	for (const Titan& titan : m_remoteTitans) {
		if (titan.object == object && titan.syncPlaced) {
			if (velocity) {
				*velocity = titan.velocity;
			}
			return true;
		}
	}
	return false;
}

void GameWorld::setRemoteTitanHitPoints(uint32_t object, float hitPoints)
{
	for (Titan& titan : m_remoteTitans) {
		if (titan.object == object && !titan.parts.empty()) {
			titan.parts[0].hitPoints = hitPoints;
		}
	}
}

// The game logic's damage (0x004c0e40) on the Titan's tree. The armour is
// the hit node's or its nearest armoured ancestor's; under 0.1 nothing;
// the Titan itself takes none once its hit points are out (the sync's
// check). A part's onlyDamageFromChildrenLevel above -100 caps what it
// takes directly at what leaves it at that level (the Titan's 0: shots
// bring it down to 0 and no further; only its children's damage, the
// core's, goes below). takeDamageFromOwnTeam 0 spares the team's own.
// Then (the function's end): a part turning wreck hands its parent
// parentDamageWreck % of the parent's maxHitPoints (the consoles' 20: 2 of
// the doors' 10; the doors' and the core's 1); a part alive before or
// after hands it parentDamageAlive x the damage over its hit points before
// x the parent's hit points (the core's 1: the Titan loses the share of
// its hit points the core loses of its own). The Python component's
// onDamageEvent (VehicleDamage) is raised with the damage before the
// armour takes it, as gpm_ti.py subtracts it from getDamage.
bool GameWorld::titanDamage(uint32_t id, float amount, int attacker, bool fromChild, bool drain)
{
	Titan* titan = nullptr;
	int index = 0;
	if (!titanPart(id, titan, index)) {
		return false;
	}
	TitanPart& part = titan->parts[static_cast<size_t>(index)];
	if (amount < 0.1f) {
		return true;
	}
	// The sync's check (0x4c0eb6) lets the wreck's drain (damage type -5) by.
	if (index == 0 && part.hitPoints <= 0 && !drain) {
		return true;
	}
	if (const Player* by = attacker >= 0 ? findPlayer(attacker) : nullptr;
		by && by->team == titan->team && number(*part.t, "armor.takeDamageFromOwnTeam", 1) == 0) {
		return true;
	}
	if (!fromChild && part.onlyFromChildrenLevel > -100) {
		const float level = part.onlyFromChildrenLevel;
		const float percent = titanPercent(part);
		if (percent <= level) {
			return true;
		}
		float cap = 0;
		if (percent < 0) {
			cap = std::fabs(percent) * part.wreckHitPoints * 0.01f;
		} else if (level < 0) {
			cap = (percent * part.maxHitPoints + std::fabs(level)) * part.wreckHitPoints * 0.01f;
		} else {
			cap = part.hitPoints - part.maxHitPoints * level * 0.01f;
		}
		amount = std::min(amount, cap);
		if (amount <= 0) {
			return true;
		}
	}
	// The killing blow (the armour's damage, 0x00656320, on the server):
	// what goes past the hit points left is limited, so a part lands a
	// wreck rather than destroyed: hit points + min(0.8 x wreckHitPoints,
	// (damage - hit points) x 0.5); 0.1 and 0.1 for a mobile object, 0.9 and
	// 0.9 without canBeDestroyed; a Titan's root takes its hit points and
	// stops at 0. So an overkilled console is a wreck (state 1) and its
	// parent, the core room's doors, gets its parentDamageWreck share.
	if (part.hitPoints > 0 && amount > part.hitPoints) {
		if (index == 0) {
			amount = part.hitPoints;
		} else {
			const bool mobile = integer(*part.t, "hasMobilePhysics", 0) != 0;
			const bool destroyable = integer(*part.t, "armor.canBeDestroyed", 1) != 0;
			const float k = !destroyable ? 0.9f : mobile ? 0.1f : 0.8f;
			const float f = !destroyable ? 0.9f : mobile ? 0.1f : 0.5f;
			amount = part.hitPoints + std::min(k * part.wreckHitPoints, (amount - part.hitPoints) * f);
		}
	}
	const int stateBefore = part.state;
	const float before = part.hitPoints;
	if (const int event = integer(*part.t, "Python.onDamageEvent", 0); event > 0) {
		if (const char* name = pythonEvent(event)) {
			raise(name, {ScriptValue::player(attacker), ScriptValue::object(titan->object), ScriptValue::number(amount)});
		}
	}
	const uint32_t serial = titan->serial;
	setTitanPartHitPoints(*titan, index, before - amount, attacker);
	// The scripts may have changed the world: find the Titan again.
	if (!titanPart(id, titan, index) || titan->serial != serial) {
		return true;
	}
	const TitanPart after = titan->parts[static_cast<size_t>(index)];
	if (after.parent < 0) {
		return true;
	}
	const TitanPart& parent = titan->parts[static_cast<size_t>(after.parent)];
	const uint32_t parentId = parent.id;
	const float parentMax = parent.maxHitPoints, parentLeft = parent.hitPoints;
	if (after.state == 1 && stateBefore == 0 && after.parentDamageWreck > 0) {
		titanDamage(parentId, after.parentDamageWreck * 0.01f * parentMax, attacker, true);
	}
	if ((after.state == 0 || stateBefore == 0) && after.parentDamageAlive > 0 && before > 0) {
		titanDamage(parentId, after.parentDamageAlive / before * amount * parentLeft, attacker, true);
	}
	return true;
}

// The armour's setter (0x00655460: kept within -wreckHitPoints and
// maxHitPoints) and its state change (0x00654120).
void GameWorld::setTitanPartHitPoints(Titan& titan, int index, float value, int attacker)
{
	TitanPart& part = titan.parts[static_cast<size_t>(index)];
	const float before = part.hitPoints;
	part.hitPoints = std::clamp(value, -part.wreckHitPoints, part.maxHitPoints);
	// addNametagOnDestroy: each drop re-pushes the name tag (0x00655460).
	if (part.addNametagOnDestroy && part.hitPoints < before) {
		++part.nametagPushes;
	}
	const int state = part.hitPoints > 0 ? 0 : part.hitPoints <= -part.wreckHitPoints ? 2 : 1;
	const bool wrecked = part.state == 0 && state != 0;
	part.state = state;
	titanArmorEffects(titan, index);
	if (wrecked) {
		titanPartWrecked(titan, index, attacker);
	}
}

// The armour effects (0x00654730, then 0x006549a0, after each change of
// the hit points): the percents before (+0x254) and now, each
// ceil(hit points / maxHitPoints x 100) at or above 0 and of
// wreckHitPoints below. With the highest level under the percent now, the
// group started is stopped (0x00652aa0) and none starts; otherwise, when a
// level was passed on the way down (before > level >= now), the group of
// the lowest level at or above the percent now starts, in place of the
// last (one group at a time; skipped levels' groups never start). Its
// effects follow the object (slot 0xf0), except at levels 0 and -100
// (+0x188), which are left in the world. For a Titan's root, the percent
// passing -38 (*0x00a7938c) sends ECGameLogicGLTitanCoreExplosion (event
// 0x14) while the round runs or has ended (no listener of it was found).
void GameWorld::titanArmorEffects(Titan& titan, int index)
{
	TitanPart& part = titan.parts[static_cast<size_t>(index)];
	const auto percentOf = [&](float hitPoints) {
		const float of = hitPoints < 0 ? part.wreckHitPoints : part.maxHitPoints;
		return of > 0 ? static_cast<int>(std::ceil(hitPoints / of * 100.0f)) : 0;
	};
	const int before = percentOf(part.effectHitPoints), now = percentOf(part.hitPoints);
	part.effectHitPoints = part.hitPoints;
	if (index == 0 && before > -38 && now <= -38 && !titan.coreExplosion) {
		titan.coreExplosion = true;
	}
	if (part.effects.empty() || before == now) {
		return;
	}
	const uint32_t tag = 0x7e000000u + static_cast<uint32_t>(index);
	if (part.effects.front().level < now) {
		if (part.effectLevel != kNoArmorEffect) {
			m_effects.stopAttached(titan.object, tag);
			part.effectLevel = kNoArmorEffect;
		}
		return;
	}
	int group = part.effects.front().level;
	bool passed = false;
	for (const TitanPart::ArmorEffect& effect : part.effects) {
		if (effect.level < now) {
			break;
		}
		group = effect.level;
		passed = passed || effect.level < before;
	}
	if (!passed || group == part.effectLevel) {
		return;
	}
	m_effects.stopAttached(titan.object, tag);
	part.effectLevel = group;
	const world::Object* object = m_objects.find(titan.object);
	if (!object) {
		return;
	}
	const physics::Mat3 turn =
		physics::Mat3::fromYawPitchRoll({object->rotation().x, object->rotation().y, object->rotation().z});
	const physics::Vec3 at {object->position().x, object->position().y, object->position().z};
	m_effects.setAnchor(titan.object, at, turn);
	for (const TitanPart::ArmorEffect& effect : part.effects) {
		if (effect.level != group) {
			continue;
		}
		const physics::Vec3 offset = part.position + part.rotation.transform(effect.position);
		const physics::Mat3 rotation = effect.rotation * part.rotation;
		if (group == 0 || group == -100) {
			m_effects.spawn(effect.effect, at + turn.transform(offset), rotation * turn);
		} else {
			m_effects.spawnAttached(effect.effect, titan.object, offset, rotation, effects::EffectManager::View::Any, tag);
		}
	}
}

// The wreck (the armour's update, 0x00654d80's wreck branch -> 0x00652380,
// for a root that is no soldier, with canBeDestroyed and timeToStayAsWreck
// not -1): on the server its hit points drain by wreckHitPoints /
// (timeToStayAsWreck x 30) a tick (the game logic's damage, type -5),
// three times that with the AI running and the object mobile; the Titan's
// 3,000,000 over 100 s: 1 % a second (3 % with bots), its explosions
// (addArmorEffect -1 to -36) going off on the way. Once timeToStayAsWreck
// has passed or the hit points reach -wreckHitPoints, the countdown starts
// (+0x64) and timeToStayAfterDestroyed (0) later the object is deleted
// (0x00651db0; 0x004a5f90 only logs a Titan deleted while the round runs).
// Meanwhile the sync still moves it (the RCTitan object has no armour, so
// 0x005ab390 keeps the wreck its team's Titan): with no push (its armour is
// under 60 %), its velocity dies away by 0.99 a tick and it coasts to a
// stop at its height. Nothing in the binary makes it fall (gravityModifier
// 0; 0x005aa0e0 keeps the object's y and sets the node's velocity's y to
// 0).
void GameWorld::stepTitanWreck(Titan& titan, float seconds)
{
	if (titan.wreckedAt < 0) {
		titan.wreckedAt = m_time;
	}
	const TitanPart& root = titan.parts[0];
	if (titan.removeFrom < 0 && titan.canBeDestroyed && titan.stayAsWreck != -1) {
		if (m_time > titan.wreckedAt + titan.stayAsWreck || root.hitPoints <= -root.wreckHitPoints) {
			titan.removeFrom = m_time;
		} else if (titan.stayAsWreck > 0) {
			// 0x00652380 as for any wreck: x 3 only with the AI in a single-player
			// or co-op mode (wreckDrainsFast; the Titan is mobile, hasMobilePhysics
			// 1). In gpm_ti it is 1x with bots, so the core explosion (-38 %) comes
			// after ~38 s, past the 25 s sgl_endGame delay.
			const float perTick = root.wreckHitPoints / (titan.stayAsWreck * 30.0f) * (wreckDrainsFast() ? 3.0f : 1.0f);
			titanDamage(titan.object, perTick * seconds * 30.0f, -1, true, true);
		}
	}
	if (titan.removeFrom >= 0 && m_time >= titan.removeFrom + titan.afterDestroyed) {
		m_effects.releaseAnchor(titan.object);
		m_objects.remove(titan.object);
	}
}

// A part's armour out (0x00654120's wreck branch): its subtree's nodes
// take their wreck look and collision (0x00651c60 / 0x006539f0,
// titanPartLook / titanMeshState), its Python component's onDestroyEvent is raised
// with the Titan (the scripts take the root: TitanPartDestroyed for a
// console, TitanCoreDestroyed, TitanWeaponDestroyed). The Titan's own: it
// is a wreck, out of the sync's list (0x005ab390 skips wrecks); its
// destruction is VehicleDestroyed, on which gpm_ti.py ends the round.
void GameWorld::titanPartWrecked(Titan& titan, int index, int attacker)
{
	TitanPart& part = titan.parts[static_cast<size_t>(index)];
	if (index == 0) {
		titan.wrecked = true;
		titan.wreckedAt = m_time;
		titanSeatsOut(titan);
		const uint32_t object = titan.object;
		for (const Titan::Spawn& spawn : titan.spawnPoints) {
			m_objects.remove(spawn.object);
		}
		titan.spawnPoints.clear();
		if (world::Object* o = m_objects.find(object)) {
			o->setDestroyed(true);
		}
		raise("VehicleDestroyed", {ScriptValue::object(object), ScriptValue::player(attacker)});
		if (part.t) {
			destroyedGameEvent(*part.t); // its message 0x18 (the shipped Titans' Radio has no event)
		}
		return;
	}
	part.off = true;
	titan.meshesDirty = true;
	// The wreck's message 0x18 (0x00654120 -> 0x0063c6a0): the forcefield's
	// Radio destroyedGameEvent goes to the spawners.
	if (part.t) {
		destroyedGameEvent(*part.t);
	}
	// 0x005b7680: once until a repair has gone; the repair's flag cleared.
	const bool sent = part.destroySent;
	part.repairSent = false;
	if (!sent && part.destroyEvent > 0 && part.destroyEvent != 64) {
		part.destroySent = true;
		raiseTitanEvent(part.destroyEvent, titan.object, attacker);
	}
}

std::vector<physics::Vec3> GameWorld::titanPartMeshes(uint32_t id) const
{
	std::vector<physics::Vec3> at;
	const Titan* titan = nullptr;
	int index = 0;
	if (!titanPart(id, titan, index)) {
		return at;
	}
	for (const TitanMesh& m : titan->meshes) {
		if (m.node == index && m.t) {
			at.push_back(titanToWorld(titan->object, m.position));
		}
	}
	return at;
}

// The heal of a Titan part (the armour's 0x00655a00 on the node's own
// armour: canBeRepaired, a wreck only with canBeRepairedWhenWreck; the
// Titan's root never, 0x00561d90). Out of the wreck (0x00654120's
// repaired branch: 0x00654070 puts the subtree's nodes back, +0x15 off)
// the part's collision is whole again and, as 0x004bc410 has it after the
// heal, its Python component's onRepairEvent goes with the Titan and the
// repairer (the gun hubs' TitanWeaponRepaired; the consoles' and cores'
// TitanPart/CoreRepaired can't, their wrecks being unrepairable).
bool GameWorld::healTitanPart(uint32_t id, float percent, int repairer)
{
	Titan* titan = nullptr;
	int index = 0;
	if (percent <= 0 || !titanPart(id, titan, index) || index == 0 || titan->wrecked) {
		return false;
	}
	TitanPart& part = titan->parts[static_cast<size_t>(index)];
	if (!part.t || !part.armoured || integer(*part.t, "armor.canBeRepaired", 1) == 0) {
		return false;
	}
	if (part.state != 0 && integer(*part.t, "armor.canBeRepairedWhenWreck", 0) == 0) {
		return false;
	}
	if (part.hitPoints >= part.maxHitPoints) {
		return false;
	}
	const int before = part.state;
	setTitanPartHitPoints(*titan, index, part.hitPoints + percent * 0.01f * part.maxHitPoints, repairer);
	if (before == 1 && part.state == 0) {
		part.off = false;
		titan->meshesDirty = true;
		const bool sent = part.repairSent;
		part.destroySent = false;
		if (!sent && part.repairEvent > 0 && part.repairEvent != 64) {
			part.repairSent = true;
			raiseTitanEvent(part.repairEvent, titan->object, repairer);
		}
	}
	return true;
}

bool GameWorld::repair(uint32_t object, float percent, int repairer)
{
	if (object >= kTitanPartIds) {
		return healTitanPart(object, percent, repairer);
	}
	const world::ObjectTemplate* t = armourTemplate(object);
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
}

const world::ObjectTemplate* GameWorld::armourTemplate(uint32_t id) const
{
	const Titan* titan = nullptr;
	int index = 0;
	if (titanPart(id, titan, index)) {
		return titan->parts[static_cast<size_t>(index)].t;
	}
	const world::Object* object = m_objects.find(id);
	return object ? object->objectTemplate() : nullptr;
}

void GameWorld::pythonWrecked(uint32_t object, int attacker)
{
	const world::Object* o = m_objects.find(object);
	const world::ObjectTemplate* t = o ? o->objectTemplate() : nullptr;
	if (!t) {
		return;
	}
	PythonSent& sent = m_pythonSent[object];
	const int event = integer(*t, "Python.onDestroyEvent", 64);
	if (event != 64 && !sent.destroyed) {
		sent.destroyed = true;
		if (const char* name = pythonEvent(event)) {
			raise(name, {ScriptValue::object(object), ScriptValue::player(attacker)});
		}
	}
	sent.repaired = false; // the component's slot 0x44(0)
}

void GameWorld::pythonRepaired(uint32_t object, int repairer)
{
	const world::Object* o = m_objects.find(object);
	const world::ObjectTemplate* t = o ? o->objectTemplate() : nullptr;
	if (!t) {
		return;
	}
	PythonSent& sent = m_pythonSent[object];
	const int event = integer(*t, "Python.onRepairEvent", 64);
	if (event != 64 && !sent.repaired) {
		sent.repaired = true; // slot 0x44(1)
		if (const char* name = pythonEvent(event)) {
			raise(name, {ScriptValue::object(object), ScriptValue::player(repairer)});
		}
	}
	sent.destroyed = false; // slot 0x3c(0)
}

void GameWorld::healHitPoints(uint32_t object, float value, float most, int repairer)
{
	const float before = hitPoints(object);
	// 0x00655460 clamps to the maximum only after its stamp test below.
	m_hitPoints[object] = std::min(value, most);
	// 0x00655a00: the heal (its whole share, +0x264) clears the damage list past 50 or at full.
	if (const world::Object* o = m_objects.find(object); o && o->objectTemplate()) {
		armourHealed(object, value - before, value >= most);
		// 0x00655460 on the server: a rise past the old hit points' ceiling,
		// up to the maximum, stamps the treated as receiving (player slot
		// 0x258(now, 0, vehicle)): a soldier's player, or each occupant of a
		// vehicle. 0x007a1c30 plays the kit's healing / repairing sound by it.
		// The test is on the unclamped value: a heal overshooting the
		// maximum (the last one) does not stamp.
		if (value > std::ceil(before) && value <= most) {
			const auto received = [this](Player* p, bool repaired) {
				if (p) {
					p->gaveHeal = false;
					p->gaveRepair = repaired;
					p->gaveHealTick = static_cast<int64_t>(m_ticks);
				}
			};
			if (Player* soldier = soldierPlayer(object)) {
				received(soldier, false);
			} else {
				for (const int id : vehicleOccupants(object)) {
					received(findPlayer(id), true);
				}
			}
		}
	}
	// The armour's state: a wreck at no hit points left (the commander's
	// assets hold at 0), working above.
	if (before <= 0 && value > 0) {
		pythonRepaired(object, repairer);
	}
}

void GameWorld::raiseTitanEvent(int eventId, uint32_t object, int attacker)
{
	if (const char* name = eventId > 0 ? pythonEvent(eventId) : nullptr) {
		raise(name, {ScriptValue::object(object), ScriptValue::player(attacker)});
	}
}

// Missile silos: a PlayerControlObject template with isMissileSilo, its
// GenericFireArm's projectile (msilo_missile), the auto controller's
// rules (AI/AutoControllers.ai's CP_CANNON).
void GameWorld::registerSilo(world::Object& object)
{
	const world::ObjectTemplate* t = object.objectTemplate();
	if (!t || integer(*t, "isMissileSilo", 0) == 0) {
		return;
	}
	for (const Silo& silo : m_silos) {
		if (silo.object == object.id()) {
			return;
		}
	}
	Silo silo;
	silo.object = object.id();
	silo.team = object.team();
	// Keep the authored path to the firearm so the launch uses the same
	// moving base, barrel and muzzle as the scene.
	const std::function<const world::ObjectTemplate*(const world::ObjectTemplate&, int)> findFirearm =
		[&](const world::ObjectTemplate& node, int depth) -> const world::ObjectTemplate* {
			if (depth > 6) {
				return nullptr;
			}
			for (const world::ChildTemplate& child : node.children()) {
				const world::ObjectTemplate* t = m_templates.find(child.name);
				if (!t) {
					continue;
				}
				silo.firearmPath.push_back(child);
				if (sameName(t->typeName(), "GenericFireArm") && setting(*t, "projectileTemplate")) {
					return t;
				}
				if (const world::ObjectTemplate* firearm = findFirearm(*t, depth + 1)) {
					return firearm;
				}
				silo.firearmPath.pop_back();
			}
			return nullptr;
		};
	const world::ObjectTemplate* firearm = findFirearm(*t, 0);
	if (!firearm) {
		return;
	}
	const auto axisOf = [](const world::ObjectTemplate& part, bool yaw) {
		RotationAxis axis;
		const auto component = [&](const char* property) {
			const std::string* value = setting(part, property);
			const physics::Vec3 vector = value ? vec3Of(*value) : physics::Vec3 {};
			return yaw ? vector.x : vector.y;
		};
		axis.minRotation = component("minRotation");
		axis.maxRotation = component("maxRotation");
		axis.maxSpeed = component("maxSpeed");
		axis.acceleration = component("acceleration");
		return axis;
	};
	physics::Vec3 position;
	physics::Mat3 rotation;
	for (const world::ChildTemplate& child : silo.firearmPath) {
		position += rotation.transform({child.position.x, child.position.y, child.position.z});
		rotation = physics::Mat3::fromYawPitchRoll({child.rotation.x, child.rotation.y, child.rotation.z}) * rotation;
		if (sameName(child.name, "Missile_Silo_base")) {
			silo.yawAxis = axisOf(*m_templates.find(child.name), true);
			silo.yawPivot = position;
			silo.yawFrame = rotation;
		} else if (sameName(child.name, "Missile_Silo_Barrel")) {
			const world::ObjectTemplate& barrel = *m_templates.find(child.name);
			if (integer(barrel, "startAutoRotateOnEnter", 0) != 0) {
				silo.pitchAxis = axisOf(barrel, false);
			}
		}
	}
	if (const std::string* start = setting(*firearm, "fire.projectileStartPosition")) {
		silo.projectileStart = vec3Of(*start);
	}
	silo.reloadTime = number(*firearm, "ammo.reloadTime", 120);
	silo.launchDelay = number(*firearm, "fire.fireLaunchDelay", 0);
	silo.fireTime = silo.launchDelay + 60 / std::max(1.0f, number(*firearm, "fire.roundsPerMinute", 600));
	silo.velocity = number(*firearm, "velocity", 4);
	if (const std::string* m = setting(*firearm, "radio.friendlyFireMessage")) {
		silo.friendlyFire = *m;
	}
	if (const std::string* m = setting(*firearm, "radio.enemyFireMessage")) {
		silo.enemyFire = *m;
	}
	silo.missile = projectileFor(*setting(*firearm, "projectileTemplate"));
	silo.loaded = true; // a full magazine (ammo.magSize 1)
	silo.number = static_cast<int>(m_silos.size()) + 1;
	m_silos.push_back(std::move(silo));
}

std::vector<GameWorld::SiloInfo> GameWorld::missileSilos() const
{
	std::vector<SiloInfo> list;
	for (const Silo& silo : m_silos) {
		const world::Object* object = m_objects.find(silo.object);
		if (!object) {
			continue;
		}
		SiloInfo info;
		info.object = silo.object;
		info.team = object->team();
		info.position = {object->position().x, object->position().y, object->position().z};
		info.loaded = silo.loaded;
		info.reloadLeft = silo.loaded ? 0 : silo.reloadLeft;
		info.reloadTime = silo.reloadTime;
		info.launched = silo.launched;
		info.number = silo.number;
		for (const auto& spawner : m_spawners) {
			if (std::find(spawner->spawned().begin(), spawner->spawned().end(), silo.object) != spawner->spawned().end()) {
				info.controlPoint = spawner->settings().controlPointId;
			}
		}
		list.push_back(info);
	}
	return list;
}

// The retail team change resets the weapon's reload state and preserves
// its magazine (0x005cc320 -> AIDLL 0x1004c2a0 -> 0x005f3a40). While the
// controller's five-second timer is active it keeps resetting the reload
// and inhibits both trigger statements (AIDLL 0x1009a6d5 and 0x1008f1e0).
void GameWorld::stepSilos(float seconds)
{
	for (auto it = m_silos.begin(); it != m_silos.end();) {
		world::Object* object = m_objects.find(it->object);
		if (!object || object->destroyed()) {
			it = m_silos.erase(it);
			continue;
		}
		Silo& silo = *it;
		++it;
		if (object->team() != silo.team) {
			silo.team = object->team();
			silo.captureDelay = kSiloCaptureDelay;
			silo.reloadLeft = silo.loaded ? 0 : silo.reloadTime;
			silo.launchIn = -1;
			silo.firing = std::min(silo.firing, seconds); // let go below
		}
		if (silo.firing > 0 && (silo.firing -= seconds) <= 0) {
			remoteAutoFire(silo.object, false, false);
		}
		const float reloadStep = std::max(0.0f, seconds - silo.captureDelay);
		silo.captureDelay = std::max(0.0f, silo.captureDelay - seconds);
		if (!silo.loaded) {
			silo.reloadLeft -= reloadStep;
			if (silo.reloadLeft <= 0) {
				silo.loaded = true;
				silo.reloadLeft = 0;
			}
		}
		const float oldYaw = silo.yaw, oldPitch = silo.pitch;
		const bool owned = (silo.team == 1 || silo.team == 2) && titanModeOn();
		if (owned) {
			rotationAxisStep(silo.pitchAxis, 1, seconds, silo.pitch, silo.pitchRate);
		}
		const Titan* enemy = nullptr;
		if (owned) {
			for (const Titan& titan : m_titans) {
				if (titan.team == 3 - silo.team && !titan.wrecked) {
					enemy = &titan;
				}
			}
		}
		float yawInput = 0;
		if (enemy) {
			const physics::Vec3 from {object->position().x, object->position().y, object->position().z};
			const physics::Vec3 d = titanAim(*enemy) - from;
			const float range = std::sqrt(physics::lengthSquared(d));
			const float up = range > 0 ? std::asin(std::clamp(d.y / range, -1.0f, 1.0f)) * 57.29578f : 90.0f;
			if (range < kSiloRangeMin || range > kSiloRangeMax || 90.0f - up > kSiloFov * 0.5f) {
				enemy = nullptr;
			} else if (silo.yawAxis.maxSpeed > 0) {
				const physics::Mat3 turn = physics::Mat3::fromYawPitchRoll(
					{object->rotation().x, object->rotation().y, object->rotation().z});
				const physics::Vec3 local = silo.yawFrame.untransform(turn.untransform(d) - silo.yawPivot);
				const float bearing = std::atan2(local.x, local.z) * 57.29578f;
				const float error = std::remainder(bearing - silo.yaw, 360.0f);
				yawInput = std::clamp(error / 5.0f, -kSiloTrackingInput, kSiloTrackingInput);
			}
		}
		rotationAxisStep(silo.yawAxis, yawInput, seconds, silo.yaw, silo.yawRate);
		if (oldYaw != silo.yaw || oldPitch != silo.pitch) {
			if (Body* body = findBody(silo.object)) {
				body->partsPosed = 0; // an earlier query may have cached this tick's pose
			}
		}
		if (silo.launchIn >= 0) {
			silo.launchIn -= seconds;
			if (silo.launchIn <= 0) {
				silo.launchIn = -1;
				const Titan* target = titanByObject(silo.target);
				if (target && !target->wrecked) {
					launchMissile(silo, *target);
				}
			}
			continue;
		}
		if (!silo.loaded || !silo.missile || !enemy || silo.captureDelay > 0 || silo.pitch > silo.pitchAxis.minRotation) {
			continue;
		}
		silo.target = enemy->object;
		// The shot: the firearm's batch fire (0x005c3cb0) in fire state 4
		// calls its Radio's fire message (slot 0x54, 0x00656dd0): from the
		// server on TCServerTeamMessage, friendly to its team and enemy to
		// the other. No timer gates it (fire.radioMessageDelay is the laser
		// painter's, 0x005e1730).
		radioMessage(-1, 13, silo.friendlyFire, silo.team);
		radioMessage(-1, 13, silo.enemyFire, 3 - silo.team);
		// Its firearm's effects (stepRemoteAutoGuns), here and on the clients.
		remoteAutoFire(silo.object, true, false);
		silo.firing = silo.fireTime;
		silo.launchIn = silo.launchDelay;
		if (silo.launchIn <= 0) {
			silo.launchIn = -1;
			launchMissile(silo, *enemy);
		}
	}
}

// The barrel auto-rotates to its upright limit. Launch from the firearm's
// posed muzzle, then let the projectile's Titan beacon guide it in flight.
void GameWorld::launchMissile(Silo& silo, const Titan& target)
{
	const world::Object* object = m_objects.find(silo.object);
	if (!object || !silo.missile) {
		return;
	}
	physics::Vec3 muzzle {object->position().x, object->position().y, object->position().z};
	physics::Mat3 turn = physics::Mat3::fromYawPitchRoll(
		{object->rotation().x, object->rotation().y, object->rotation().z});
	for (const world::ChildTemplate& child : silo.firearmPath) {
		muzzle += turn.transform({child.position.x, child.position.y, child.position.z});
		const physics::Mat3 placed = physics::Mat3::fromYawPitchRoll(
			{child.rotation.x, child.rotation.y, child.rotation.z});
		world::Vec3 offset, pose;
		if (partPose(silo.object, child.name, offset, pose)) {
			turn = physics::Mat3::fromYawPitchRoll({pose.x, pose.y, pose.z}) * placed * turn;
		} else {
			turn = placed * turn;
		}
	}
	const physics::Vec3 direction = turn.rows[2];
	Projectile p;
	p.origin = muzzle + turn.transform(silo.projectileStart);
	p.position = p.origin;
	p.velocity = direction * silo.velocity;
	p.settings = silo.missile;
	p.timeLeft = silo.missile->timeToLive.sample(m_random);
	p.shooter = silo.object;
	p.player = -1;
	p.team = silo.team;
	p.lockedOn = target.object;
	p.newTarget = true; // the follow's target set (0x005ed260)
	p.yaw = std::atan2(direction.x, direction.z) * 57.29578f;
	m_projectiles.push_back(p);
	silo.loaded = false;
	silo.reloadLeft = silo.reloadTime;
	++silo.launched;
}

// A TTBeacon missile's flight (FixedTargetComp, DefaultFollowComp; the
// projectile's update 0x005b3e60): from seek.trackingDelay on it turns
// towards the locked Titan's middle (followStep: msilo_missile's
// follow.maxYaw 4 and maxPitch 1 degrees a tick, predictionFactor 0.3 by
// default, magneticBehaviour 1: a Titan behind it is turned to at the full
// rates). The uncapped turn of a new target is the launch tick's alone: the
// update sets the follow's target every tick (0x005b4047), setTarget
// (0x005ed260) marks it new only when it changed, and the follow starts
// trackingDelay later (0x005b2c84), so the climb out of the silo bends over
// at 1 degree a tick instead of snapping at the Titan. The speed is
// kept along the new heading (hasDirection). From startDelay on its
// acceleration pushes it along its heading up to maxSpeed, unless its
// target is gone (magneticBehaviour without a target: it coasts).
void GameWorld::steerBeacon(Projectile& p, float seconds)
{
	const ProjectileSettings& s = *p.settings;
	const Titan* titan = titanByObject(p.lockedOn);
	if (p.age >= s.seekDelay && titan) {
		p.followTurned = followStep(p, titanAim(*titan), titan->velocity, seconds, p.newTarget);
	}
	p.newTarget = false;
	const float speed = std::sqrt(physics::lengthSquared(p.velocity));
	if (p.age < s.startDelay || speed <= 0.01f || speed >= s.maxSpeed || (s.magneticBehaviour && !titan)) {
		return;
	}
	p.velocity = p.velocity * ((speed + std::min(s.acceleration * seconds, s.maxSpeed - speed)) / speed);
}

// Drop pods. A pod launcher is a GenericFireArm with fire.isPodLauncher
// (ThrownFireComp): titan_pod_launcher's on the Titans' pod arrays (left
// button), pod_launcher on the APCs' pod seats (fire.fireInput PIAltFire);
// its projectile is the pod, a Parachute PlayerControlObject with isPod and
// enterOnSpawn that the soldier rides (dontAllowExit) until it lands. The
// pod is a rigid body of its own (its Mesh physics: gravityModifier 1.5,
// drag 1, dragModifier 3/1/3); its ForceObjects steer it: eu_pod_FOFWD
// pushes on PIThrottle with force 35, eu_pod_FOStrafe on PIYaw with 20,
// applied at their offsets to the physics node's acceleration (slot 0xa0).
bool GameWorld::podLauncherOf(const world::ObjectTemplate& node, std::string& projectile, float& velocity,
	physics::Vec3& start, bool altFire) const
{
	if (!sameName(node.typeName(), "GenericFireArm") || integer(node, "fire.isPodLauncher", 0) == 0) {
		return false;
	}
	const std::string* input = setting(node, "fire.fireInput");
	if (altFire != (input && sameName(*input, "PIAltFire"))) {
		return false;
	}
	const std::string* name = setting(node, "projectileTemplate");
	if (!name || !m_templates.find(*name)) {
		return false;
	}
	projectile = *name;
	velocity = number(node, "velocity", 100);
	const std::string* from = setting(node, "fire.projectileStartPosition");
	start = from ? vec3Of(*from) : physics::Vec3 {};
	return true;
}

bool GameWorld::startPod(Player& player, const std::string& projectile, const physics::Vec3& from,
	const physics::Vec3& velocity, uint32_t launcher, float heading)
{
	world::ObjectTemplate* t = m_templates.find(projectile);
	world::Object* soldier = m_objects.find(player.object);
	if (!t || !soldier) {
		return false;
	}
	const float yaw = std::isnan(heading) ? std::atan2(velocity.x, velocity.z) * 57.29578f : heading;
	world::Object* pod = m_objects.create(t, {from.x, from.y, from.z}, {yaw, 0, 0});
	if (!pod) {
		return false;
	}
	pod->setTeam(player.team);
	addBodies();
	if (Body* body = findBody(pod->id())) {
		body->body.velocity = velocity;
		// Clear of what launched it (noInitialCollisionWithLauncher's way,
		// for as long as they touch).
		body->ignored = launcher;
		body->ignoreUntil = m_ticks + 30;
		body->ignoreSet = launcher != 0;
		wake(*body);
	}
	Pod p;
	p.object = pod->id();
	p.player = player.id;
	p.position = from;
	p.velocity = velocity;
	p.mass = std::max(number(*t, "mass", 1), 1.0f);
	for (const world::ChildTemplate& child : t->children()) {
		const world::ObjectTemplate* c = m_templates.find(child.name);
		const std::string* input = c ? setting(*c, "input") : nullptr;
		if (c && input && sameName(c->typeName(), "ForceObject")) {
			const physics::Vec3 at {child.position.x, child.position.y, child.position.z};
			const physics::Vec3 direction = physics::Mat3::fromYawPitchRoll(
				{child.rotation.x, child.rotation.y, child.rotation.z}).rows[2];
			if (sameName(*input, "PIThrottle")) {
				p.forward = number(*c, "force", 0);
				p.forwardConstant = number(*c, "constantForce", 0);
				p.forwardMax = number(*c, "maxForceOnObject", 0);
				p.forwardAt = at;
				p.forwardDirection = direction;
			} else if (sameName(*input, "PIYaw")) {
				p.strafe = number(*c, "force", 0);
				p.strafeConstant = number(*c, "constantForce", 0);
				p.strafeMax = number(*c, "maxForceOnObject", 0);
				p.strafeAt = at;
				p.strafeDirection = direction;
			} else if (sameName(*input, "PIMouseLookX")) {
				p.mouseTurn = number(*c, "force", 0);
				p.mouseTurnConstant = number(*c, "constantForce", 0);
				p.mouseTurnMax = number(*c, "maxForceOnObject", 0);
				p.mouseTurnAt = {child.position.x, child.position.y, child.position.z};
				p.mouseTurnDirection = physics::Mat3::fromYawPitchRoll(
					{child.rotation.x, child.rotation.y, child.rotation.z}).rows[2];
			}
		}
		if (c && sameName(c->typeName(), "ForceObject") && number(*c, "keepUp", 0) != 0 && !p.keepUp) {
			p.keepUp = true;
			p.keepUpAt = {child.position.x, child.position.y, child.position.z};
			const char* names[3] = {"regulatePosX", "regulatePosY", "regulatePosZ"};
			for (size_t i = 0; i < 3; ++i) {
				if (const std::string* v = setting(*c, names[i])) {
					const physics::Vec3 ab = vec3Of(*v);
					p.a[i] = ab.x;
					p.b[i] = ab.y;
					p.regulated[i] = ab.x != 0 || ab.y != 0;
				}
			}
		}
	}
	// lookAtClosestTitanOnEnter (PlayerControlObject +0x298, read as the
	// soldier enters by GameServer 0x004b0b90; eu_pod's 250): the nearest
	// Titan (the game logic's objects of type 7) within it by the
	// horizontal distance turns the pod and its rider to face it (a look-at
	// 0x006ae080 with y left out). Its second look-at, the rider's camera
	// pitch towards the Titan's foot (y 0), is left out.
	if (const float reach = number(*t, "lookAtClosestTitanOnEnter", 0); reach > 0) {
		float best = reach * reach;
		const world::Object* closest = nullptr;
		for (const Titan& titan : m_titans) {
			const world::Object* o = m_objects.find(titan.object);
			if (!o) {
				continue;
			}
			const float dx = o->position().x - from.x, dz = o->position().z - from.z;
			if (dx * dx + dz * dz < best) {
				best = dx * dx + dz * dz;
				closest = o;
			}
		}
		if (closest && best > 1e-6f) {
			const float face = std::atan2(closest->position().x - from.x, closest->position().z - from.z) * 57.29578f;
			pod->setRotation({face, 0, 0});
			if (Body* body = findBody(pod->id())) {
				body->body.rotation = physics::Mat3::fromYawPitchRoll({face, 0, 0});
			}
			player.body.yawDegrees = face;
		}
	}
	m_pods.push_back(p);
	if (Body* body = findBody(pod->id())) {
		seatPlayer(player, *body, 0);
	} else {
		player.vehicle = pod->id();
		player.seat = 0;
	}
	soldier->setHidden(true);
	player.body.position = from + physics::Vec3 {0, 1, 0};
	player.body.velocity = {};
	raise("EnterVehicle", {ScriptValue::player(player.id), ScriptValue::object(pod->id())});
	return true;
}

bool GameWorld::launchPod(int id, bool exitKey, bool checkRoom)
{
	Player* player = findPlayer(id);
	if (!player || !player->alive || player->manDown) {
		return false;
	}
	for (const Pod& pod : m_pods) {
		if (pod.player == id) {
			return false;
		}
	}
	// Titan arrays are ordinary occupied control-object seats. Fire uses
	// the launcher's current posed transform, including its mouse yaw.
	if (Titan* titan = titanByObject(player->vehicle)) {
		Body* body = findBody(player->vehicle);
		const auto* root = m_objects.find(player->vehicle);
		if (!body || !root || titan->wrecked || player->seat < 0) return false;
		const auto& seats = vehicleLayout(*root->objectTemplate()).seats;
		if (static_cast<size_t>(player->seat) >= seats.size()) return false;
		for (const auto& array : titan->podArrays) {
			if (!sameName(array.seat, seats[player->seat].name)) continue;
			if (!tiltAllowsFire(body->body.rotation, array.maxTilt)) return false;
			physics::Vec3 from, direction;
			if (!podArrayAim(id, from, direction)) return false;
			const auto velocity = direction * array.velocity + titan->velocity;
			const auto turn = physics::Mat3::fromYawPitchRoll({
				std::atan2(direction.x, direction.z) * 57.29578f,
				-std::asin(std::clamp(direction.y, -1.0f, 1.0f)) * 57.29578f, 0});
			const auto* weapon = m_templates.find(array.weapon);
			if (!weapon || !m_templates.find(array.projectile)) return false;
			const auto carrier = body->object;
			body->occupants[player->seat] = -1;
			raise("ExitVehicle", {ScriptValue::player(player->id), ScriptValue::object(carrier)});
			player->body.yawDegrees = std::atan2(direction.x, direction.z) * 57.29578f;
			player->vehicle = 0;
			player->seat = -1;
			player->seatAnimation.reset();
			player->seatAnimationPath.clear();
			if (!startPod(*player, array.projectile, from, velocity, carrier)) return false;
			effects::ObjectEffects(m_templates).weaponFiredAt(*weapon, from, turn, m_effects);
			return true;
		}
		return false; // a Titan gun is not a pod launcher
	}
	if (!player->vehicle) return false;

	// A seat with a pod launcher on alternate fire (the APCs' pod seats):
	// the pod leaves along the soldier's aim from the seat.
	Body* body = findBody(player->vehicle);
	const world::Object* vehicle = body ? m_objects.find(body->object) : nullptr;
	if (!body || !vehicle || player->seat < 0) {
		return false;
	}
	const VehicleLayout& layout = vehicleLayout(*vehicle->objectTemplate());
	if (static_cast<size_t>(player->seat) >= layout.seats.size()) {
		return false;
	}
	const SeatLayout& seat = layout.seats[static_cast<size_t>(player->seat)];
	const world::ObjectTemplate* seatTemplate = m_templates.find(seat.name);
	std::string projectile;
	float velocity = 0, maxTilt = 0;
	physics::Vec3 start;
	// The seat's pod launchers on PIAltFire in the order they were added;
	// the group's active weapon is the first (each entry resets it,
	// seatPlayer), the pod seats' pod_launcher_cq. The exit key's
	// (exitThroughPodLauncher) is the seat's weapon with interface 0x94c0
	// whose fire is a pod launcher, on any input: the air transports'
	// air_pod_launcher (PIFire, the pilot's and every seat's).
	const auto launches = [this, exitKey](const world::ObjectTemplate& node, std::string& p, float& v, physics::Vec3& s) {
		return podLauncherOf(node, p, v, s, true) || (exitKey && podLauncherOf(node, p, v, s, false));
	};
	std::vector<const world::ObjectTemplate*> launchers;
	std::function<void(const world::ObjectTemplate&, int)> scan = [&](const world::ObjectTemplate& node, int depth) {
		for (const world::ChildTemplate& child : node.children()) {
			const world::ObjectTemplate* c = m_templates.find(child.name);
			if (!c || depth > 4) {
				continue;
			}
			std::string p;
			float v = 0;
			physics::Vec3 s;
			// The exit key (0x004bda00) takes the first launcher whose fire
			// component isPodLauncher, whatever its fire input (the Shepherd's
			// air_pod_launcher has none).
			if (podLauncherOf(*c, p, v, s, true) || (exitKey && podLauncherOf(*c, p, v, s, false))) {
				launchers.push_back(c);
			}
			scan(*c, depth + 1);
		}
	};
	if (seatTemplate) {
		scan(*seatTemplate, 0);
	}
	const world::ObjectTemplate* launcher = launchers.empty() ? nullptr : launchers.front();
	// setIfTitanChangeToWeapon <weapon> <distance> (GenericFireArm +0x354
	// on, +0x344 the name, +0x35c the distance; pod_launcher_cq's
	// "pod_launcher 250"): the firearm's fire press (its handler 0x005c50e0,
	// event 7) measures from the vehicle to each remote-controlled object of
	// rcType 7 (the Titans' control objects, 0x0058e400) across x and z;
	// within the distance of the nearest it selects the seat's weapon of
	// that name (slot 0x1a4) and fires that one instead (event 6): the pod
	// seats launch the Titan-boarding eu_pod near a Titan, the Conquest pod
	// elsewhere. A seat without that weapon (eu_apc's) fires its own.
	if (launcher) {
		const std::string* change = setting(*launcher, "setIfTitanChangeToWeapon");
		char wanted[128] = {};
		float reach = 0;
		if (change && std::sscanf(change->c_str(), "%127s %f", wanted, &reach) == 2) {
			float nearest = 65000.0f; // the handler's start
			for (const Titan& titan : m_titans) {
				if (const world::Object* o = m_objects.find(titan.object)) {
					const float dx = o->position().x - body->body.position.x, dz = o->position().z - body->body.position.z;
					nearest = std::min(nearest, dx * dx + dz * dz);
				}
			}
			if (nearest < reach * reach) {
				for (const world::ObjectTemplate* other : launchers) {
					if (sameName(other->name(), wanted)) {
						launcher = other;
						break;
					}
				}
			}
		}
	}
	const bool found = launcher && (podLauncherOf(*launcher, projectile, velocity, start, true)
		|| (exitKey && podLauncherOf(*launcher, projectile, velocity, start, false)));
	if (found) {
		maxTilt = number(*launcher, "fire.maximumVehicleTiltForFire", 0);
	}
	if (!found || !tiltAllowsFire(body->body.rotation, maxTilt)) {
		return false; // the press refused: the vehicle tilted too far (air_pod_launcher's 70)
	}
	const float yaw = body->body.rotation.yawPitchRoll().x * 3.14159265f / 180.0f;
	float gunYaw = 0, gunPitch = soldierLookPitch(player->input.aimPitch);
	gunAim(body->object, player->seat, gunYaw, gunPitch);
	const float y = yaw + gunYaw * 3.14159265f / 180.0f, p = gunPitch * 3.14159265f / 180.0f;
	physics::Vec3 direction {std::sin(y) * std::cos(p), std::sin(p), std::cos(y) * std::cos(p)};
	// The pod leaves along the launcher's own axis, as the Titans' pod arrays'
	// do (array.direction): the APC pod seats mount pod_launcher at
	// setRotation 0/-90/0, straight up, and the rider steers the pod down
	// (shortcut: the seat's own mounting rotation in the vehicle is taken as none).
	// A launcher mounted unturned keeps the soldier's aim.
	physics::Vec3 launcherPlace; // in the seat template's frame
	if (launcher && seatTemplate) {
		bool turned = false;
		physics::Mat3 launcherTurn;
		const std::function<bool(const world::ObjectTemplate&, const physics::Mat3&, const physics::Vec3&, int)> find =
			[&](const world::ObjectTemplate& node, const physics::Mat3& r, const physics::Vec3& base, int depth) {
				for (const world::ChildTemplate& child : node.children()) {
					const world::ObjectTemplate* c = m_templates.find(child.name);
					if (!c || depth > 4) {
						continue;
					}
					const physics::Mat3 local =
						physics::Mat3::fromYawPitchRoll({child.rotation.x, child.rotation.y, child.rotation.z}) * r;
					if (c == launcher) {
						launcherTurn = local;
						launcherPlace = r.transform({child.position.x, child.position.y, child.position.z}) + base;
						return true;
					}
					if (find(*c, local, r.transform({child.position.x, child.position.y, child.position.z}) + base, depth + 1)) {
						return true;
					}
				}
				return false;
			};
		if (find(*seatTemplate, physics::Mat3 {}, physics::Vec3 {}, 0)) {
			const physics::Vec3 axis = launcherTurn.transform({0, 0, 1});
			turned = std::fabs(axis.z - 1.0f) > 1e-3f;
			if (turned) {
				direction = body->body.rotation.transform(axis);
			}
		}
	}
	// setCheckObstruction (0x005c2310 from 0x005c50e0): anything along the
	// launcher refuses the press (pod_launcher, pod_launcher_cq,
	// eu_apc_alps': -1.5 2 1). The launcher's place: its seat weapon's,
	// riding the seat's mount.
	if (const std::string* check = launcher ? setting(*launcher, "checkObstruction") : nullptr) {
		const physics::Vec3 limits = vec3Of(*check);
		physics::Vec3 at = seat.position;
		for (const SeatWeapon& w : seat.weapons) {
			if (sameName(w.weapon, launcher->name())) {
				at = w.weaponPosition;
			}
		}
		at = body->body.position + body->body.rotation.transform(seatMount(*body, layout, seat.gunAnchor).place(at));
		const physics::Vec3 right {std::cos(y), 0, -std::sin(y)};
		const physics::Vec3 up = physics::cross(direction, right);
		if (fireObstructed(at, direction, right, up, limits.x, limits.y, limits.z, body->object)) {
			return false; // obstructed: the press is a release (event 9)
		}
	}
	physics::Vec3 from = body->body.position + body->body.rotation.transform(seat.position) + direction * (start.z + 1.5f)
		+ physics::Vec3 {0, 1.5f, 0};
	// The Shepherd's air_pod_launcher (no fire input, velocity 10) hangs
	// under the hull pointing down: the pod drops from it.
	if (checkRoom && !setting(*launcher, "fire.fireInput")) { // the Shepherd's air_pod_launcher has no input at all
		from = body->body.position + body->body.rotation.transform(seat.position + launcherPlace) + direction * start.z; // the launcher's own place (projectileStartPosition, none: 0)
		// 0x004bda00: rays from the launcher's place along its firing direction,
		// 3 m, the middle one and four at (+-1, +-1) (the terrain's and the
		// objects'); any hit and the soldier walks out instead.
		physics::Vec3 across = physics::cross(direction, physics::Vec3 {0, 1, 0});
		const float acrossLength = std::sqrt(physics::lengthSquared(across));
		across = acrossLength > 1e-3f ? across * (1.0f / acrossLength) : physics::Vec3 {1, 0, 0}; // straight down or up
		const physics::Vec3 up = physics::cross(across, direction);
		if (fireObstructed(from, direction, across, up, 0.0f, 3.0f, 1.0f, body->object)) {
			return false;
		}
	} else if (checkRoom) {
		// The pod seats' launchers (pointing up): 3 m over the seat, as the
		// exit key's rays do there (a ray up and four at the corners).
		const physics::Vec3 at = body->body.position + body->body.rotation.transform(seat.position);
		for (const physics::Vec3 corner : {physics::Vec3 {0, 0, 0}, physics::Vec3 {1, 0, 1}, physics::Vec3 {-1, 0, 1},
				 physics::Vec3 {1, 0, -1}, physics::Vec3 {-1, 0, -1}}) {
			uint32_t blocker = 0;
			const physics::Vec3 start = at + body->body.rotation.transform(corner) + physics::Vec3 {0, 0.5f, 0};
			if (firstHit(start, start + physics::Vec3 {0, 3, 0}, blocker) && blocker != body->object) {
				return false;
			}
		}
	}
	// Out of the seat first.
	if (static_cast<size_t>(player->seat) < body->occupants.size()) {
		body->occupants[static_cast<size_t>(player->seat)] = -1;
	}
	body->dontClearTeam = seat.dontClearTeamOnExit; // the pod's entry takes its rider out as any exit (0x005f364c, 0x004b0cae, 0x005c97af)
	raise("ExitVehicle", {ScriptValue::player(player->id), ScriptValue::object(body->object)});
	// Straight into another vehicle (GameServer 0x004b0b90): the seat's
	// maintainCameraOnExitToOtherVehicle stands in for maintainCameraOnExit
	// for this exit (0x005cea00): the soldier faces the way the seat's
	// camera looked, else the vehicle's way.
	player->body.yawDegrees = body->body.rotation.yawPitchRoll().x
		+ (seat.maintainCameraOnExitToOther || seat.maintainCameraOnExit ? gunYaw : 0.0f);
	player->vehicle = 0;
	player->seat = -1;
	player->seatAnimation.reset();
	player->seatAnimationPath.clear();
	const auto launchRotation = body->body.rotation;
	if (!startPod(*player, projectile, from, direction * velocity + body->body.velocity, body->object)) return false;
	if (launcher) effects::ObjectEffects(m_templates).weaponFiredAt(*launcher, from, launchRotation, m_effects);
	return true;
}

bool GameWorld::fireObstructed(const physics::Vec3& at, const physics::Vec3& forward, const physics::Vec3& right,
	const physics::Vec3& up, float start, float end, float radius, uint32_t ignore) const
{
	// The middle ray from start to end along the gun, then the four at the
	// corners of the radius (0x005c2310: local_6c / local_7c).
	// (lineOfSight samples the terrain between the ends; the ray's own ends
	// count here too: one under the ground has met it.)
	const auto met = [&](const physics::Vec3& a, const physics::Vec3& b) {
		if (m_ground.height && (a.y < m_ground.height(a.x, a.z) || b.y < m_ground.height(b.x, b.z))) {
			return true;
		}
		return !lineOfSight(a, b, ignore);
	};
	const physics::Vec3 from = at + forward * start, along = forward * (end - start);
	if (met(from, from + along)) {
		return true;
	}
	const float across[4] = {radius, radius, -radius, -radius}, upward[4] = {radius, -radius, -radius, radius};
	for (int i = 0; i < 4; ++i) {
		const physics::Vec3 moved = from + right * across[i] + up * upward[i];
		if (met(moved, moved + along)) {
			return true;
		}
	}
	return false;
}

std::vector<GameWorld::PodInfo> GameWorld::pods() const
{
	std::vector<PodInfo> list;
	for (const Pod& pod : m_pods) {
		list.push_back({pod.object, pod.player, pod.position, pod.velocity, pod.controlsOff});
	}
	return list;
}

// Pods share the Parachute collision landing (0x005cf750): contact starts
// a 0.05 s exit timer, then the pod is hidden and removed 0.1 s later.
void GameWorld::stepPods(float seconds)
{
	for (auto it = m_pods.begin(); it != m_pods.end();) {
		Pod& pod = *it;
		if (pod.removeIn >= 0) {
			pod.removeIn -= seconds;
			if (pod.removeIn <= 0) {
				throwSeatCorpse(pod.object, pod.velocity); // event 0x21 (0x005cff90), as a parachute's
				// Deleting it (0x004a5f90 -> ObjectManager slot 0x14) runs its
				// armour's removal (0x00655720): in a running round (game slot
				// 0x164 == 1), unless the deleter cleared its flag (+0x284, slot
				// 0x158) as the quiet removals do, the hit points go to
				// -wreckHitPoints (slot 0x38) and the armour effects play
				// (0x006549a0): the pod's level 0, p_wreck_eu_pod, bursting where
				// it landed.
				if (const world::Object* o = m_objects.find(pod.object); o && o->objectTemplate() && m_state == RoundState::Playing) {
					staticArmorEffectsAfterDamage(pod.object, -armorEffectList(*o->objectTemplate()).wreckHitPoints);
				}
				m_objects.remove(pod.object);
				it = m_pods.erase(it);
				continue;
			}
			++it;
			continue;
		}
		Player* player = findPlayer(pod.player);
		Body* body = findBody(pod.object);
		world::Object* soldier = player ? m_objects.find(player->object) : nullptr;
		bool done = !player || !player->alive || player->vehicle != pod.object || !soldier;
		pod.age += seconds;
		if (body && !done) {
			pod.position = body->body.position;
			pod.velocity = body->body.velocity;
			const float throttle = pod.controlsOff ? 0.0f : player->input.throttle;
			const float strafe = pod.controlsOff ? 0.0f : player->input.strafe;
			// Retail ForceObjects (0x0062c920) push force x input +
			// constantForce, within maxForceOnObject (slot 0x168), along
			// their own z at the child's offset (slot 0xa0 at slot 0x60's
			// point), not at the pod centre, so the same force accelerates
			// and tilts the rigid body.
			const auto thrust = [&](const physics::Vec3& at, const physics::Vec3& direction, float force, float constant,
									float most, float in) {
				float push = force * in + constant;
				if (most != 0) {
					push = std::clamp(push, -most, most);
				}
				body->body.addForce(body->body.rotation.transform(at), body->body.rotation.transform(direction) * push);
			};
			thrust(pod.forwardAt, pod.forwardDirection, pod.forward, pod.forwardConstant, pod.forwardMax, throttle);
			thrust(pod.strafeAt, pod.strafeDirection, pod.strafe, pod.strafeConstant, pod.strafeMax, strafe);
			// The shipped pod's third ForceObject (eu_pod_FOTurn: force 5,
			// maxForceOnObject 5) takes PIMouseLookX, offset behind the
			// centre, so it turns the pod. Its input is the raw axis (+0x180,
			// no clamp of its own): the soldier's turn at 5 degrees a unit,
			// as the seat bundles take it.
			const float mouse = pod.controlsOff ? 0.0f : pod.mouseInput / 5.0f;
			thrust(pod.mouseTurnAt, pod.mouseTurnDirection, pod.mouseTurn, pod.mouseTurnConstant, pod.mouseTurnMax, mouse);
			// keepUp (0x0062b750): the regulators' couple turns the
			// ForceObject's offset p back over the centre: out = 2a (w x p) +
			// (a^2 + b^2) ((0, |p|, 0) - p) on each regulated axis, x 15,
			// pushed at p and its opposite at -p (as Vehicle::updateForce).
			// Without one it is held upright.
			if (pod.keepUp) {
				const physics::Vec3 at = body->body.rotation.transform(pod.keepUpAt);
				const physics::Vec3 v = physics::cross(body->body.angularVelocity, at);
				const physics::Vec3 goal {0, std::sqrt(physics::lengthSquared(at)), 0};
				const float pv[3] = {at.x, at.y, at.z}, vv[3] = {v.x, v.y, v.z}, gv[3] = {goal.x, goal.y, goal.z};
				float out[3] = {};
				for (size_t i = 0; i < 3; ++i) {
					if (pod.regulated[i]) {
						out[i] = (2 * pod.a[i] * vv[i] + (pod.a[i] * pod.a[i] + pod.b[i] * pod.b[i]) * (gv[i] - pv[i])) * 15;
					}
				}
				const physics::Vec3 force {out[0], out[1], out[2]};
				body->body.addForce(at, force);
				body->body.addForce(-at, -force);
			} else {
				body->body.rotation = physics::Mat3::fromYawPitchRoll({body->body.rotation.yawPitchRoll().x, 0, 0});
				body->body.angularVelocity = {};
			}
			player->body.position = body->body.position + physics::Vec3 {0, 1, 0};
			player->body.velocity = {};
			soldier->setPosition({body->body.position.x, body->body.position.y, body->body.position.z});
			if (pod.landing > 0) {
				pod.landing -= seconds;
				if (pod.landing <= 0) { pod.landing = 0; done = true; }
			}
		} else if (!body) {
			done = true;
		} else if (player && !player->alive && pod.removeIn < 0) {
			// Its rider died in it: the died slot (0x005cfe40) starts the
			// landing timer (0.05 s, *0x00a02004) unless it runs; it runs on
			// with the pod empty, then the pod is put out as after a landing.
			if (pod.landing < 0) {
				pod.landing = 0.05f;
			}
			pod.velocity = body->body.velocity;
			pod.landing -= seconds;
			if (pod.landing > 0) {
				++it;
				continue;
			}
			pod.landing = 0;
		}
		if (done) {
			if (player && player->vehicle == pod.object) {
				player->vehicle = 0;
				player->seat = -1;
				if (soldier) {
					soldier->setHidden(false);
					// The place (0x005cea00's matrix): the occupant exit (0x005cfd70)
					// keeps the soldier's own matrix translation (slot 0x60, pod
					// +0x26c, flag +0x278), which 0x005cea00 takes over the
					// interface's exit location (0x005c71a0) and clears; so he comes
					// out where he sat, his physics origin at the pod's (a metre over
					// his feet, as a seat's exit, GameWorld::enterOrLeaveVehicle).
					physics::Vec3 at = pod.position;
					if (m_ground.height) {
						at.y = std::max(at.y, m_ground.height(at.x, at.z) + 1.0f); // port: feet not under the terrain
					}
					player->body.position = at;
					// The rider leaves at rest. Retail puts him out at the landing
					// timer's end (0x005d01c0 below 0 -> 0x005cff20 -> the game's
					// slot 0xac, 0x004a96a0). Its occupant exit (0x005cfd70) does set
					// his node's velocity to the pod node's (0x005cfe06), but once
					// it returns, 0x004a96a0 resets the player's new control object,
					// the soldier (0x0057bb40 -> node slot 0x148, 0x006c9a00 ->
					// 0x006c6080), which zeroes that velocity before his first step.
					// A Titan or vehicle under him still carries him from the next
					// tick (SoldierBody::carry). A seat exit (0x004bb570) writes its
					// exitSpeedMod velocity after slot 0xac, so it keeps it.
					player->body.velocity = {};
					soldier->setPosition({at.x, at.y - 1.0f, at.z});
				}
				raise("ExitVehicle", {ScriptValue::player(player->id), ScriptValue::object(pod.object)});
			}
			if (pod.landing >= 0) {
				putOutOfCollision(pod.object);
				pod.player = -1;
				pod.removeIn = 0.1f;
				++it;
			} else {
				it = m_pods.erase(it);
			}
			continue;
		}
		++it;
	}
}

bool GameWorld::ridingPod(int player) const
{
	return std::any_of(m_pods.begin(), m_pods.end(), [player](const Pod& pod) { return pod.player == player; });
}

bool GameWorld::podExitReady(int id) const
{
	const Player* player = findPlayer(id);
	return player && player->vehicle && m_time - player->seatedAt > 1.0;
}

float GameWorld::podSteerLead(float above, float vy, float gravity)
{
	const float g = -gravity;
	if (g <= 0) {
		return 1.5f;
	}
	return std::clamp((vy + std::sqrt(std::max(vy * vy + 2 * g * above, 0.0f))) / g, 0.0f, 1.5f);
}

float GameWorld::podLead(int player, const physics::Vec3& spot) const
{
	for (const Pod& pod : m_pods) {
		// The pod's rigid body (its Mesh physics' gravityModifier); Pod::gravityModifier is not filled.
		if (const Body* body = pod.player == player ? const_cast<GameWorld*>(this)->findBody(pod.object) : nullptr) {
			return podSteerLead(body->body.position.y - spot.y, body->body.velocity.y, physics::tuning::kGravity * body->body.gravityModifier);
		}
	}
	return 1.5f;
}

const GameWorld::Titan::PodArray* GameWorld::podArrayOf(const Player& player, const Body*& body, int& seat, physics::Vec3& pivot) const
{
	// His seat's array, else (on foot) his Titan's nearest.
	const Titan::PodArray* array = nullptr;
	float best = 1e30f;
	for (const Titan& titan : m_titans) {
		const world::Object* root = m_objects.find(titan.object);
		const Body* b = const_cast<GameWorld*>(this)->findBody(titan.object);
		if (!root || !b || titan.wrecked || titan.team != player.team || (player.vehicle && player.vehicle != titan.object)) {
			continue;
		}
		const auto& seats = const_cast<GameWorld*>(this)->vehicleLayout(*root->objectTemplate()).seats;
		for (const Titan::PodArray& a : titan.podArrays) {
			for (size_t i = 0; i < seats.size(); ++i) {
				if (!sameName(seats[i].name, a.seat)) {
					continue;
				}
				const physics::Vec3 at = b->body.position + b->body.rotation.transform(seats[i].yawPivot);
				const float d = player.vehicle ? (static_cast<int>(i) == player.seat ? 0.0f : 1e31f)
											   : physics::lengthSquared(at - player.body.position);
				if (d < best) {
					best = d;
					array = &a;
					body = b;
					seat = static_cast<int>(i);
					pivot = at;
				}
			}
		}
	}
	return array;
}

float GameWorld::podArrayMiss(int id, const physics::Vec3& spot) const
{
	const Player* player = findPlayer(id);
	const Body* body = nullptr;
	int seat = -1;
	physics::Vec3 pivot;
	const Titan::PodArray* array = player ? podArrayOf(*player, body, seat, pivot) : nullptr;
	const world::Object* root = body ? m_objects.find(body->object) : nullptr;
	const world::ObjectTemplate* pod = array ? m_templates.find(array->projectile) : nullptr;
	const Titan* titan = body ? titanByObject(body->object) : nullptr;
	if (!root || !pod || !titan) {
		return std::numeric_limits<float>::infinity();
	}
	const SeatLayout& s = const_cast<GameWorld*>(this)->vehicleLayout(*root->objectTemplate()).seats[static_cast<size_t>(seat)];
	if (!std::isfinite(s.minYaw)) {
		return 0;
	}
	// As a bot turns it (Bots.cpp, in the array's seat): from the bundle's angle now, the shortest way
	// round to the heading from the launcher to the spot, held at its limits.
	const auto turned = [&](float yaw) { return body->body.rotation.transform(physics::Mat3::fromYawPitchRoll({yaw, 0, 0}).transform(array->direction)); };
	const auto heading = [&](float yaw) { const physics::Vec3 way = turned(yaw); return std::atan2(way.x, way.z) * 57.29578f; };
	const auto launcher = [&](float yaw) {
		return body->body.position
			+ body->body.rotation.transform(s.yawPivot + physics::Mat3::fromYawPitchRoll({yaw, 0, 0}).transform(array->launcher - s.yawPivot));
	};
	world::Vec3 offset, angles;
	const float now = partPose(body->object, s.yawBundle, offset, angles, seat) ? angles.x : 0.0f;
	const float sense = std::remainder(heading(now + 1) - heading(now), 360.0f) < 0 ? -1.0f : 1.0f;
	const physics::Vec3 at = launcher(now);
	const float aimed = now + sense * std::remainder(std::atan2(spot.x - at.x, spot.z - at.z) * 57.29578f - heading(now), 360.0f);
	if (aimed >= s.minYaw && aimed <= s.maxYaw) {
		return 0;
	}
	const float stops = std::clamp(aimed, s.minYaw, s.maxYaw);
	const auto miss = [&](float yaw) {
		physics::Vec3 landing;
		return podFlight(*pod, launcher(yaw), turned(yaw) * array->velocity + titan->velocity, spot.y, true, &spot, landing)
			? std::hypot(landing.x - spot.x, landing.z - spot.z)
			: std::numeric_limits<float>::infinity();
	};
	// Against one fired straight at it: the flight model's own miss (a few metres short) is no limit's.
	return miss(stops) - miss(aimed);
}

bool GameWorld::podArrayArc(int id, float& now, float& lo, float& hi) const
{
	const Player* player = findPlayer(id);
	const Body* body = nullptr;
	int seat = -1;
	physics::Vec3 pivot;
	const Titan::PodArray* array = player ? podArrayOf(*player, body, seat, pivot) : nullptr;
	const world::Object* root = body ? m_objects.find(body->object) : nullptr;
	if (!array || !root) {
		return false;
	}
	const SeatLayout& s = const_cast<GameWorld*>(this)->vehicleLayout(*root->objectTemplate()).seats[static_cast<size_t>(seat)];
	if (!std::isfinite(s.minYaw)) {
		return false;
	}
	const auto heading = [&](float yaw) {
		const physics::Vec3 way = body->body.rotation.transform(physics::Mat3::fromYawPitchRoll({yaw, 0, 0}).transform(array->direction));
		return std::atan2(way.x, way.z) * 57.29578f;
	};
	world::Vec3 offset, angles;
	const float yaw = partPose(body->object, s.yawBundle, offset, angles, seat) ? angles.x : 0.0f;
	const float sense = std::remainder(heading(yaw + 1) - heading(yaw), 360.0f) < 0 ? -1.0f : 1.0f;
	now = heading(yaw);
	lo = std::min(sense * (s.minYaw - yaw), sense * (s.maxYaw - yaw));
	hi = std::max(sense * (s.minYaw - yaw), sense * (s.maxYaw - yaw));
	return true;
}

float GameWorld::podArrayReach(int id, float groundY, bool steered, physics::Vec3* leaves) const
{
	const Player* player = findPlayer(id);
	const Body* body = nullptr;
	int seat = -1;
	physics::Vec3 pivot;
	const Titan::PodArray* array = player ? podArrayOf(*player, body, seat, pivot) : nullptr;
	const world::ObjectTemplate* pod = array ? m_templates.find(array->projectile) : nullptr;
	if (!pod || !body) {
		return 0;
	}
	// The array turns its launcher about the pivot to aim: measured from the pivot, the reach
	// is the flight's plus how far ahead of it the launcher leaves (at its rest yaw: the
	// flight hardly turns with it). ThrownFireComp's launch (0x005e5720): the way x the speed
	// (the root node's velocity, a moving Titan's, left out).
	const physics::Vec3 from = body->body.position + body->body.rotation.transform(array->launcher);
	const physics::Vec3 way = body->body.rotation.transform(array->direction);
	const float across = std::hypot(way.x, way.z);
	const float lead = across > 1e-3f ? ((from.x - pivot.x) * way.x + (from.z - pivot.z) * way.z) / across : 0.0f;
	if (leaves) {
		*leaves = pivot;
	}
	return podFlightReach(*pod, from, way * array->velocity, groundY, steered) + lead;
}

float GameWorld::podFlightReach(const world::ObjectTemplate& pod, physics::Vec3 from, physics::Vec3 velocity, float groundY,
	bool steered) const
{
	physics::Vec3 landing;
	return podFlight(pod, from, velocity, groundY, steered, nullptr, landing) ? std::hypot(landing.x - from.x, landing.z - from.z) : 0.0f;
}

bool GameWorld::podFlight(const world::ObjectTemplate& pod, physics::Vec3 from, physics::Vec3 velocity, float groundY, bool steered,
	const physics::Vec3* steerTo, physics::Vec3& landing) const
{
	const auto meshName = pod.settings().find("collisionMesh");
	const physics::CollisionMeshFile* mesh = meshName == pod.settings().end() || !m_collisionTemplates || !m_files
		? nullptr
		: m_collisionTemplates->mesh(meshName->second, *m_files);
	Body box;
	if (!mesh || !const_cast<GameWorld*>(this)->setBodyLods(box, *mesh, materialMap(pod), 0)) {
		return false;
	}
	float push = 0, strafe = 0;
	for (const world::ChildTemplate& child : pod.children()) {
		const world::ObjectTemplate* c = m_templates.find(child.name);
		const std::string* input = c ? setting(*c, "input") : nullptr;
		if (c && input && sameName(c->typeName(), "ForceObject") && (sameName(*input, "PIThrottle") || sameName(*input, "PIYaw"))) {
			float& f = sameName(*input, "PIThrottle") ? push : strafe;
			f = number(*c, "force", 0) + number(*c, "constantForce", 0);
			if (const float most = number(*c, "maxForceOnObject", 0); most != 0) {
				f = std::clamp(f, -most, most);
			}
		}
	}
	physics::RigidBody body;
	body.position = from;
	body.velocity = velocity;
	body.gravityModifier = number(pod, "gravityModifier", 1);
	body.acceleration.y = physics::tuning::kGravity * body.gravityModifier; // the last tick's gravity
	const float drag = number(pod, "drag", 0), mass = number(pod, "mass", 1);
	const std::string* modifier = setting(pod, "dragModifier");
	const physics::Vec3 dragModifier = modifier ? vec3Of(*modifier) : physics::Vec3 {1, 1, 1};
	const float h = std::atan2(velocity.x, velocity.z);
	const physics::Vec3 ahead {std::sin(h), 0, std::cos(h)}, right {std::cos(h), 0, -std::sin(h)};
	for (int tick = 0; tick < 30 * 60 && (body.position.y > groundY || body.velocity.y > 0); ++tick) {
		physics::applyDrag(body, drag, mass, dragModifier, box.boxMax - box.boxMin, 0);
		const float across = std::sqrt(body.velocity.x * body.velocity.x + body.velocity.z * body.velocity.z);
		if (steerTo) {
			// As a bot steers (BotManager::steerPod), its thrusters fixed to the way it left.
			const physics::Vec3 want = *steerTo - body.position
				- body.velocity * podSteerLead(body.position.y - steerTo->y, body.velocity.y, physics::tuning::kGravity * body.gravityModifier);
			body.acceleration += ahead * (push * std::clamp(physics::dot(want, ahead) / 8, -1.0f, 1.0f))
				+ right * (strafe * std::clamp(physics::dot(want, right) / 8, -1.0f, 1.0f));
		} else if (steered && across > 1e-3f) {
			body.acceleration += physics::Vec3 {body.velocity.x, 0, body.velocity.z} * (std::fabs(push) / across);
		}
		body.step(1 / 30.0f);
	}
	landing = body.position;
	return true;
}

bool GameWorld::podArrayAim(int id, physics::Vec3& from, physics::Vec3& direction) const
{
	const Player* player = findPlayer(id);
	const Titan* titan = player ? titanByObject(player->vehicle) : nullptr;
	const Body* body = titan ? const_cast<GameWorld*>(this)->findBody(player->vehicle) : nullptr;
	const auto* root = titan ? m_objects.find(player->vehicle) : nullptr;
	if (!body || !root || player->seat < 0) return false;
	const auto& seats = const_cast<GameWorld*>(this)->vehicleLayout(*root->objectTemplate()).seats;
	if (static_cast<size_t>(player->seat) >= seats.size()) return false;
	const auto& seat = seats[player->seat];
	for (const auto& array : titan->podArrays) {
		if (!sameName(array.seat, seat.name)) continue;
		world::Vec3 offset, angles;
		if (!partPose(body->object, seat.yawBundle, offset, angles, player->seat)) return false;
		const auto yaw = physics::Mat3::fromYawPitchRoll({angles.x, 0, 0});
		direction = body->body.rotation.transform(yaw.transform(array.direction));
		from = body->body.position + body->body.rotation.transform(seat.yawPivot + yaw.transform(array.launcher - seat.yawPivot));
		return true;
	}
	return false;
}

bool GameWorld::titanPodEntry(int id, physics::Vec3& entry, float& radius) const
{
	const Player* player = findPlayer(id);
	if (!player || !player->alive || player->vehicle) {
		return false;
	}
	for (const Titan& titan : m_titans) {
		const world::Object* object = m_objects.find(titan.object);
		const Body* body = const_cast<GameWorld*>(this)->findBody(titan.object);
		if (!object || !body || titan.wrecked || titan.team != player->team || titan.podArrays.empty()) {
			continue;
		}
		const physics::Vec3 at {object->position().x, object->position().y, object->position().z};
		const physics::Vec3 local = body->body.rotation.untransform(player->body.position - at);
		if (local.x < body->boxMin.x - 5 || local.x > body->boxMax.x + 5 || local.y < body->boxMin.y - 5
			|| local.y > body->boxMax.y + 5 || local.z < body->boxMin.z - 5 || local.z > body->boxMax.z + 5) {
			continue;
		}
		float best = 1e30f;
		for (const Titan::PodArray& array : titan.podArrays) {
			const auto layout = m_layouts.find(object->objectTemplate()->name());
			bool taken = false;
			if (layout != m_layouts.end()) {
				for (size_t i = 0; i < layout->second.seats.size(); ++i) {
					if (sameName(layout->second.seats[i].name, array.seat)
						&& i < body->occupants.size() && body->occupants[i] >= 0) taken = true;
				}
			}
			if (taken) continue;
			for (const auto& [offset, r] : array.entries) {
				const physics::Vec3 e = at + body->body.rotation.transform(offset);
				const float d = physics::lengthSquared(e - player->body.position);
				if (d < best) {
					best = d;
					entry = e;
					radius = r;
				}
			}
		}
		return best < 1e29f;
	}
	return false;
}

bool GameWorld::titanGunEntry(int id, physics::Vec3& entry, float& radius, int& seat, const std::vector<int>& skip) const
{
	const int wanted = seat;
	const Player* player = findPlayer(id);
	if (!player || !player->alive || player->vehicle) {
		return false;
	}
	for (const Titan& titan : m_titans) {
		const world::Object* object = m_objects.find(titan.object);
		const Body* body = const_cast<GameWorld*>(this)->findBody(titan.object);
		if (!object || !body || titan.wrecked || titan.team != player->team) {
			continue;
		}
		const physics::Vec3 at {object->position().x, object->position().y, object->position().z};
		const physics::Vec3 local = body->body.rotation.untransform(player->body.position - at);
		if (local.x < body->boxMin.x - 5 || local.x > body->boxMax.x + 5 || local.y < body->boxMin.y - 5
			|| local.y > body->boxMax.y + 5 || local.z < body->boxMin.z - 5 || local.z > body->boxMax.z + 5) {
			continue;
		}
		const auto layout = m_layouts.find(object->objectTemplate()->name());
		if (layout == m_layouts.end()) {
			continue;
		}
		float best = 1e30f;
		for (const VehicleLayout::Entry& e : layout->second.entries) {
			if (e.seat >= 0 && static_cast<size_t>(e.seat) < layout->second.seats.size()
				&& layout->second.seats[e.seat].podLauncher) continue;
			const bool taken = e.seat < 0 || (static_cast<size_t>(e.seat) < body->occupants.size() && body->occupants[static_cast<size_t>(e.seat)] >= 0);
			if (taken || !titanGunWorks(titan.object, e.seat) || (wanted >= 0 && e.seat != wanted)
				|| std::find(skip.begin(), skip.end(), e.seat) != skip.end()) {
				continue;
			}
			const physics::Vec3 w = at + body->body.rotation.transform(e.position);
			const float d = physics::lengthSquared(w - player->body.position);
			if (d < best) {
				best = d;
				entry = w;
				radius = e.radius;
				seat = e.seat;
			}
		}
		return best < 1e29f;
	}
	return false;
}

} // namespace dice::hfe::game

namespace dice::hfe::game {

// The server tick's combat-area loop (0x004bbf60) ends, in gpm_ti, with a
// check of one player a tick: the player at index i of the player
// manager's list (slot 0x40) when (tick & 0x3f) == i, alive (slot 0x74)
// and on a team, its controlled object (slot 0x4c: its vehicle or soldier)
// tested against the enemy Titan (3 - team; 0x005628f0 -> 0x00561d50 ->
// 0x005aa030) while that Titan's forcefield (the first object of its tree
// with a LOD-0 vertex of material 4112 / 4118, 0x006f2170) stands: inside
// its hull (0x006f2b00), the player's soldier (slot 0xb4) takes 1e10 with
// no attacker through the game logic's slot 0xe4, the combat area's call.
void GameWorld::stepTitanHullKills()
{
	if (!titanModeOn() || m_titans.empty()) {
		return;
	}
	const size_t index = m_ticks & 0x3f;
	if (index >= m_players.size()) {
		return;
	}
	Player& player = *m_players[index];
	if (!player.present || !player.alive || player.team <= 0 || !player.object) {
		return;
	}
	const Titan* enemy = nullptr;
	for (const Titan& titan : m_titans) {
		if (titan.team == 3 - player.team && !titan.wrecked) {
			enemy = &titan;
		}
	}
	if (!enemy) {
		return;
	}
	const bool shieldUp = std::any_of(enemy->parts.begin(), enemy->parts.end(),
		[](const TitanPart& part) { return part.kind == TitanPartInfo::Shield && part.state == 0; });
	if (!shieldUp) {
		return;
	}
	const Body* vehicle = player.vehicle ? findBody(player.vehicle) : nullptr;
	const physics::Vec3 at = vehicle ? vehicle->body.position : player.body.position;
	if (insideTitanHull(*enemy, at)) {
		loseHitPoints(player.object, 1e10f, -1);
	}
}

uint32_t GameWorld::enclosingTitan(int player) const
{
	const Player* p = findPlayer(player);
	if (!p || !p->alive || p->vehicle || !p->object) {
		return 0;
	}
	for (const Titan& titan : m_titans) {
		if (insideTitanHull(titan, p->body.position)) {
			return titan.object;
		}
	}
	return 0;
}

uint32_t GameWorld::cameraTitan(const physics::Vec3& camera) const
{
	// A joined client's Titans are the remote ones.
	for (const auto* titans : {&m_titans, &m_remoteTitans}) {
		for (const Titan& titan : *titans) {
			if (insideTitanHull(titan, camera)) {
				return titan.object;
			}
		}
	}
	return 0;
}

// 0x006f2b00: the hull is the first object of the Titan's tree with a LOD
// of collision type 5 (the coreroom's closed shell, 240 faces). From the
// point a ray to the hull's origin raised by the hull object's radius +
// 0.1 (slot 0x90) looks for the nearest face crossed from inside (the
// normals negated, flag 0); none: outside. A second ray to that crossing
// with the normals as stored (flag 1): a face entered on the way means
// outside. So: inside when the nearest face the ray crosses is crossed on
// its way out.
uint32_t GameWorld::titanHolding(const physics::Vec3& point, bool near) const
{
	for (const Titan& titan : m_titans) {
		if (!titan.wrecked && insideTitanHull(titan, point)) {
			return titan.object;
		}
	}
	uint32_t best = 0;
	float bestDistance = 1e30f;
	for (const Titan& titan : m_titans) {
		const world::Object* object = near && !titan.wrecked ? m_objects.find(titan.object) : nullptr;
		if (!object) {
			continue;
		}
		const float d = std::hypot(point.x - object->position().x, point.z - object->position().z);
		if (d <= titan.radius && d < bestDistance) {
			best = titan.object;
			bestDistance = d;
		}
	}
	return best;
}

bool GameWorld::insideTitanHull(const Titan& titan, const physics::Vec3& point) const
{
	const world::Object* object = m_objects.find(titan.object);
	if (!object) {
		return false;
	}
	const physics::Mat3 turn =
		physics::Mat3::fromYawPitchRoll({object->rotation().x, object->rotation().y, object->rotation().z});
	const physics::Vec3 origin {object->position().x, object->position().y, object->position().z};
	for (const TitanMesh& m : titan.meshes) {
		if (!m.mesh || m.geometry != 0) {
			continue; // a child's geometry (the guns') holds no hull
		}
		for (const physics::CollisionSubGeometry& sub : physics::collisionParts(*m.mesh, 0)) {
			const physics::CollisionLod* hull = physics::collisionLodFor(*m.mesh, sub, 5);
			if (!hull) {
				continue;
			}
			// The object's radius: its mesh's first LOD's (+0xc0).
			float radius = 0;
			for (const physics::CollisionLod& lod : sub.lods) {
				if (!lod.vertices.empty()) {
					for (const auto& v : lod.vertices) {
						radius = std::max(radius, std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]));
					}
					break;
				}
			}
			const physics::Vec3 from = m.rotation.untransform(turn.untransform(point - origin) - m.position);
			const physics::Vec3 to {0, radius + 0.1f, 0};
			const physics::Vec3 d = to - from;
			float nearest = 2;
			bool leaving = false;
			for (const physics::CollisionFace& face : hull->faces) {
				const auto& va = hull->vertices[face.vertices[0]];
				const auto& vb = hull->vertices[face.vertices[1]];
				const auto& vc = hull->vertices[face.vertices[2]];
				const physics::Vec3 a {va[0], va[1], va[2]}, b {vb[0], vb[1], vb[2]}, c {vc[0], vc[1], vc[2]};
				const physics::Vec3 e1 = b - a, e2 = c - a;
				const physics::Vec3 p = physics::cross(d, e2);
				const float det = physics::dot(e1, p);
				if (std::fabs(det) < 1e-9f) {
					continue;
				}
				const physics::Vec3 s = from - a;
				const float u = physics::dot(s, p) / det;
				const physics::Vec3 q = physics::cross(s, e1);
				const float v = physics::dot(d, q) / det;
				const float t = physics::dot(e2, q) / det;
				if (u < 0 || v < 0 || u + v > 1 || t < 0 || t > 1 || t >= nearest) {
					continue;
				}
				nearest = t;
				// The face's outward normal (c - b) x (b - a) (0x006e8080).
				leaving = physics::dot(physics::cross(c - b, b - a), d) > 0;
			}
			return nearest <= 1 && leaving;
		}
	}
	return false;
}

} // namespace dice::hfe::game


namespace dice::hfe::game {

int GameWorld::titanPartLook(uint32_t object, const std::string& path) const
{
	for (const Titan& titan : m_titans) {
		if (titan.object != object) {
			continue;
		}
		// Lowered only for a Titan's part: the renderer asks for every object's child parts each frame.
		std::string key = path;
		std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		const auto found = titan.nodes.find(key);
		if (found == titan.nodes.end()) {
			return 0;
		}
		// A wrecked part's subtree, its own node among them, switches to the
		// wreck (0x00654120 -> 0x00651c60(node, 1) over the tree, slot 0xec's
		// children): a node whose render object has two geometries or more
		// (slot 0x74) shows its wreck geometry (slot 0xcc(1)), one of fewer
		// is hidden (slot 0x54(0, 2), the drawn flag), which the drawing
		// tells by the mesh. Every shipped Titan node under an armoured part
		// (the guns, their control stations and wreck HUDs, the consoles'
		// forcefields, the shields, the core doors) has three.
		for (const int index : found->second.chain) {
			if (index <= 0) {
				continue;
			}
			const TitanPart& part = titan.parts[static_cast<size_t>(index)];
			if (part.off || part.state >= 1) {
				return 1;
			}
		}
		return 0;
	}
	return 0;
}

} // namespace dice::hfe::game

namespace dice::hfe::game {
bool GameWorld::setBodyVelocity(uint32_t object, const physics::Vec3& velocity)
{
	Body* body = findBody(object);
	if (body) {
		wake(*body); // the test fixture must not have its velocity cleared by sleep
		body->body.velocity = velocity;
	}
	return body != nullptr;
}
} // namespace dice::hfe::game
