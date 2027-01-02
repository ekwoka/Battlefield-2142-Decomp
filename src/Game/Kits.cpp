// Kits on the ground.
//
// A soldier's kit is an object of its own (class 0x9496) that the soldier
// holds (+0x228). What the original does with it:
//
//  - The drop (0x00589890, Soldier.cpp): the kit's items go back into it
//    (slot 0xf0 for each weapon), the kit is let go by the soldier (kit
//    interface 0xc49c slot 0x14, 0x0056d0a0) and a ray from the soldier's
//    position 1000 m straight down (the scene's slot 0x68, flags 0x1000100,
//    the soldier itself left out; the projectile LOD, front faces only:
//    surfaceBelow) places it where it meets something
//    (slot 100); the Titan records are asked whether that is a Titan's
//    (0x00561b20: 0x005aa030 compares the hit object's root with each
//    team's Titan; 0x005ad2e0 then keeps {kit, kit position - Titan
//    position}). A soldier drops his kit when he picks up another
//    (0x0058b680 calls the drop first) and, man down, once his body has
//    landed: the soldier's tick (0x0058da3f) asks, on the server, whether
//    his player is down (slot 0x114) and the body landed (0x005eda20: no
//    ragdoll, or one that touched something ragdollLandedDelay after the
//    death), then the game logic's slot 0xf4 (0x004b9fd0 -> 0x0058b650)
//    drops it. Until then the body wears it. The final death (0x004cd390)
//    drops it at once (0x0058a590); one in a seat, whose soldier still has a
//    parent, also deletes it (event 0x1d with no delay).
//  - Its life on the ground: once let go it is enabled as a kit lying
//    about (0x0056cf90 for the game mode 0x1d4c1) and the collision
//    manager's timer (slot 0xd0, event 0x1d) removes it
//    timeToLiveAfterDeath (kit template +0x2b8; 30 s by default, the
//    template constructor 0x00570080; the shipped kits leave it) later.
//  - The pick-up (ServerGameLogic::pickUpClosestKit, 0x004bcd80): the
//    closest kit within the radius (the scene's sphere query slot 0x44
//    with flags 0x200, a kit without a soldier holding it) whose kit
//    interface's slot 0x24 matches the holder's slot 0x20 (the soldier
//    template's +0x2bc against the kit template's +0x2a4, neither set by a
//    shipped script: every kit matches) goes to the game logic's
//    handlePickup (slot 0xf0, 0x004bb350 -> the soldier's 0x0058c650 ->
//    0x0058b680): the soldier drops his own kit, takes the new one's
//    items and selects the first from slot 3 up (its primary), takes its
//    battery (+0x1bc) and the player's kit time stamp is set (+0x230). The
//    Titan record lets the kit go (0x00561b80 from the kit's 0x005718d0).
//    It is asked for:
//      * by the use key (the player's input flag 4 over 0.5, 0x004bda00):
//        when the soldier lives, no vehicle takes him (0x004bce30) and 2 s
//        have passed since the time stamp (player slot 0x234), within 3 m;
//      * by a revive (the soldier's event 0x19, 0x00587b90): within 10 m,
//        else a new kit of the player's choice (0x004bfcc0).
//  - The Titan's tick (0x00561e20; also 0x0043f170 -> 0x00561bb0) puts each
//    kit it carries at the Titan's position plus its offset (0x005aa5b0).
//
// The kits' contents are the player's `carried` list with each weapon's
// state (its rounds), as the original's items keep theirs.
#include "GameWorld.h"

#include "World/Object.h"
#include "World/ObjectTemplateManager.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstdlib>

namespace dice::hfe::game {

namespace {

constexpr float kDropRay = 1000;        // 0x00589890: (0, -1000, 0)
constexpr float kDefaultKitLife = 30;   // 0x00570080: +0x2b8 = 30.0
constexpr float kUseRadius = 3;         // 0x004bda00: 3.0
constexpr double kUseInterval = 2;      // 0x004bda00: 2.0 s since the time stamp
constexpr float kReviveRadius = 10;     // 0x00587b90: 10.0

float templateNumber(const world::ObjectTemplate& t, const char* name, float fallback)
{
	const auto it = t.settings().find(name);
	return it == t.settings().end() ? fallback : static_cast<float>(std::atof(it->second.c_str()));
}

} // namespace

std::vector<uint32_t> GameWorld::droppedKits() const
{
	std::vector<uint32_t> list;
	for (const DroppedKit& kit : m_droppedKits) {
		list.push_back(kit.object);
	}
	return list;
}

std::vector<uint32_t> GameWorld::objectsOutOfWorld(float limit) const
{
	std::vector<uint32_t> list;
	for (const auto& owned : m_objects.objects()) {
		const world::Vec3& p = owned->position();
		if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) || std::fabs(p.x) > limit
			|| std::fabs(p.y) > limit || std::fabs(p.z) > limit) {
			list.push_back(owned->id());
		}
	}
	return list;
}

uint64_t GameWorld::stateFingerprint() const
{
	uint64_t hash = 14695981039346656037ull; // FNV-1a over the raw bytes
	const auto mix = [&hash](const void* data, size_t size) {
		for (size_t i = 0; i < size; ++i) {
			hash = (hash ^ static_cast<const unsigned char*>(data)[i]) * 1099511628211ull;
		}
	};
	for (const auto& owned : m_objects.objects()) {
		const uint32_t id = owned->id();
		mix(&id, sizeof id);
		mix(&owned->position(), sizeof(world::Vec3));
		mix(&owned->rotation(), sizeof(world::Vec3));
	}
	return hash;
}

bool GameWorld::isDroppedKit(uint32_t object) const
{
	return m_remoteDroppedKits.count(object) != 0 || std::any_of(
		m_droppedKits.begin(), m_droppedKits.end(), [object](const DroppedKit& kit) { return kit.object == object; });
}

bool GameWorld::wornKit(uint32_t object) const
{
	return object != 0
		&& std::any_of(m_players.begin(), m_players.end(), [object](const auto& p) { return p && p->kitObject == object; });
}

// The first surface straight down from `from` (up to kDropRay): the nearest
// of the static objects', the bodies' (a Titan's decks among them; not
// `ignore`'s) and the terrain. False with none in reach. As the scene ray
// (0x006fb610): the projectile LOD, faces crossed from the front only (its
// two-sided argument is a constant 0), so a floor's underside or a hull's
// inside is passed through. enhanced.titanKitFloors adds a Titan's
// soldier-LOD floors.
bool GameWorld::surfaceBelow(const physics::Vec3& from, uint32_t ignore, float& surface, uint32_t& object) const
{
	const physics::Vec3 to {from.x, from.y - kDropRay, from.z};
	float nearest = 2;
	object = 0;
	physics::CollisionWorld::Hit hit {};
	if (m_projectileCollision.raycastFront(from, to, hit)) {
		nearest = hit.fraction;
	}
	for (const Body& body : m_bodies) {
		if (!body.projectileMesh || body.object == ignore) {
			continue;
		}
		const physics::Vec3 localFrom = body.body.rotation.untransform(from - body.body.position);
		const physics::Vec3 localTo = body.body.rotation.untransform(to - body.body.position);
		if (raycastBody(body, localFrom, localTo, hit, nullptr, true) && hit.fraction < nearest) {
			nearest = hit.fraction;
			object = body.object;
		}
		if (body.soldierMesh && titanKitFloors() && titanByObject(body.object)
			&& body.soldierMesh->raycastFront(localFrom, localTo, hit) && hit.fraction < nearest) {
			nearest = hit.fraction;
			object = body.object;
		}
	}
	if (m_ground.height) {
		const float ground = (from.y - m_ground.height(from.x, from.z)) / kDropRay;
		if (ground >= 0 && ground < nearest) {
			nearest = ground;
			object = 0;
		}
	}
	surface = from.y - kDropRay * nearest;
	return nearest <= 1;
}

float GameWorld::restHeight(const Player& player, float x, float z) const
{
	float surface = 0;
	uint32_t object = 0;
	if (surfaceBelow({x, player.body.position.y, z}, player.object, surface, object)) {
		return surface;
	}
	return m_ground.height ? m_ground.height(x, z) : player.body.position.y;
}

void GameWorld::dropKit(Player& player)
{
	if (!player.kitObject || !m_objects.find(player.kitObject)) {
		player.kitObject = 0;
		return;
	}
	const uint32_t body = player.object;
	layKit(packKit(player), player.id, body);
}

// The kit's items with what they hold, taken from the player; the kit
// itself stays where it is (worn by his body until layKit).
GameWorld::DroppedKit GameWorld::packKit(Player& player)
{
	DroppedKit dropped;
	dropped.object = player.kitObject;
	dropped.team = player.team;
	// Its items with what they hold: the one in hand goes back in first.
	if (player.inHand >= 0 && static_cast<size_t>(player.inHand) < player.carried.size() && player.weapon) {
		player.carried[static_cast<size_t>(player.inHand)].weapon = std::move(player.weapon);
	}
	dropped.carried = std::move(player.carried);
	dropped.inHand = player.inHand;
	dropped.battery = player.battery;
	dropped.abilityModifier = player.abilityModifier;
	player.carried.clear();
	player.inHand = -1;
	player.weapon.reset();
	player.weaponTemplate.clear();
	player.battery = -1;
	if (player.weaponObject) {
		m_effects.releaseAnchor(player.weaponObject);
		m_objects.remove(player.weaponObject);
		player.weaponObject = 0;
	}
	player.kitObject = 0;
	return dropped;
}

// The kit let go by its soldier's body (`body`, which may be gone) onto the
// ground, its life (timeToLiveAfterDeath) starting now (0x0058a590).
void GameWorld::layKit(DroppedKit dropped, int player, uint32_t body)
{
	world::Object* kit = m_objects.find(dropped.object);
	if (!kit) {
		return;
	}
	raise("DropKit", {findPlayer(player) ? ScriptValue::player(player) : ScriptValue::none(), ScriptValue::object(dropped.object)});
	const world::ObjectTemplate* t = kit->objectTemplate();
	dropped.removeAt = m_time + (t ? templateNumber(*t, "timeToLiveAfterDeath", kDefaultKitLife) : kDefaultKitLife);
	const world::Object* soldier = m_objects.find(body);

	// Straight down from the soldier: the nearest surface.
	const world::Vec3 at = soldier ? soldier->position() : kit->position();
	uint32_t hitObject = 0;
	float surface = at.y;
	const bool landed = surfaceBelow({at.x, at.y, at.z}, body, surface, hitObject);
	if (landed) {
		kit->setPosition({at.x, surface, at.z});
		// 0x00561b20: on a Titan, it rides with it.
		if (const Titan* titan = hitObject ? titanByObject(hitObject) : nullptr) {
			if (const world::Object* root = m_objects.find(titan->object)) {
				dropped.titan = titan->object;
				dropped.offset = {kit->position().x - root->position().x, kit->position().y - root->position().y,
					kit->position().z - root->position().z};
			}
		}
	}
	kit->setHidden(false);
	kit->setFade(1);
	m_droppedKits.push_back(std::move(dropped));
}

// The use key's pick-up of a placed item (0x004bce30, from 0x004bda00 at
// 0x4be038; the squad's beacon first, 0x004c5950, below): the nearest
// object within 1.3 m (*0x009fe420) of the soldier and in front of him (the horizontal direction's dot with his facing at
// least 0.9), of his team, that one of his carried items fired: the item
// (interface 0x94c0) has pickupEnabled (the GenericFireArm template's
// +0x2ec, slot 0xc0 0x005c1830) and its projectile template (slot 0x1b4)
// is the object's. The item gets a round back (slot 0x84(1, 0, 0, 0)),
// the object goes (the object manager's slot 0x14), and no kit is picked
// up. Shipped: the squad leader's Beacon, Unl_c4, the mines, the sonars,
// Bp1_Decoy, the sentry gun's deployer, the shield.
bool GameWorld::pickUpPlaced(Player& player)
{
	if (!player.alive || player.vehicle) {
		return false;
	}
	constexpr float kReach = 1.3f; // *0x009fe420
	const float yaw = lookYaw(player) * 3.14159265f / 180.0f;
	const physics::Vec3 facing {std::sin(yaw), 0, std::cos(yaw)};
	const physics::Vec3 feet = player.body.position - physics::Vec3 {0, 1.0f, 0};
	const auto near = [&](const physics::Vec3& at, float& distance) {
		const physics::Vec3 d = at - feet;
		distance = std::sqrt(physics::lengthSquared(d));
		const float across = std::sqrt(d.x * d.x + d.z * d.z);
		return distance <= kReach && (across < 1e-4f || (d.x * facing.x + d.z * facing.z) / across >= 0.9f);
	};
	// The carried item that fired `name` with pickupEnabled.
	const auto source = [&](const std::string& name) -> int {
		for (size_t i = 0; i < player.carried.size(); ++i) {
			const world::ObjectTemplate* item = m_templates.find(player.carried[i].name);
			if (!item || templateNumber(*item, "pickupEnabled", 0) == 0) {
				continue;
			}
			const auto round = item->settings().find("projectileTemplate");
			if (round != item->settings().end() && round->second.size() == name.size()
				&& std::equal(name.begin(), name.end(), round->second.begin(),
					[](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); })) {
				return static_cast<int>(i);
			}
		}
		return -1;
	};
	// First the squad's beacon (the squad manager's slot 0xb4, 0x004c5950,
	// before 0x004bce30 at 0x4be027): for the squad leader (player slot
	// 0x150, +0x10d) on foot as a soldier, of a squad with a beacon down
	// (the squad's slot 0x2c, +0x2f), whose spawn point (+0x180) is within
	// 3 m (0x004bb1b0's squared distance under 9) of the soldier and sits
	// on a deployable (its parent, not a soldier): the spawn point goes
	// back to the soldier, the deployable is deleted (slot 0xa4) and the
	// squad's beacon cleared (slot 0x30 with 0, 0x004c30b0). Then the item
	// that fired the deployable (pickupEnabled, its projectile template
	// the deployable's) gets a round back (slot 0x84(1, 0, 0, 0)) and the
	// use is spent; without such an item the use goes on to 0x004bce30.
	if (player.squadLeader && player.squad > 0) {
		const auto beacon = m_beacons.find({player.team, player.squad});
		const world::Object* placed = beacon != m_beacons.end() ? m_objects.find(beacon->second) : nullptr;
		const world::Object* soldier = m_objects.find(player.object);
		if (placed && placed->objectTemplate() && soldier) {
			const world::Vec3& a = placed->position();
			const world::Vec3& b = soldier->position();
			const float d2 = (a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z);
			if (d2 < 9.0f) {
				const std::string name = placed->objectTemplate()->name();
				m_objects.remove(beacon->second);
				m_beaconPods.erase(beacon->first);
				m_beacons.erase(beacon);
				const int from = source(name);
				if (from >= 0) {
					FireArm* weapon = from == player.inHand ? player.weapon.get() : player.carried[static_cast<size_t>(from)].weapon.get();
					if (weapon) {
						weapon->giveRoundBack();
					}
					return true;
				}
			}
		}
	}
	float best = 1e9f;
	int item = -1;
	uint32_t object = 0;
	size_t projectile = SIZE_MAX;
	const auto consider = [&](uint32_t id, size_t round) {
		const world::Object* o = m_objects.find(id);
		float distance = 0;
		if (!o || !o->objectTemplate() || o->team() != player.team
			|| !near({o->position().x, o->position().y, o->position().z}, distance) || distance >= best) {
			return;
		}
		const int from = source(o->objectTemplate()->name());
		if (from >= 0) {
			best = distance;
			item = from;
			object = id;
			projectile = round;
		}
	};
	for (const auto& [key, id] : m_beacons) {
		consider(id, SIZE_MAX);
	}
	for (const auto& [key, id] : m_deployed) {
		if (key.first == player.id) {
			consider(id, SIZE_MAX);
		}
	}
	for (size_t i = 0; i < m_projectiles.size(); ++i) {
		const Projectile& p = m_projectiles[i];
		float distance = 0;
		if (!p.alive || !p.settings || p.team != player.team || !near(p.position, distance) || distance >= best) {
			continue;
		}
		const int from = source(p.settings->name);
		if (from >= 0) {
			best = distance;
			item = from;
			object = 0;
			projectile = i;
		}
	}
	if (item < 0) {
		return false;
	}
	FireArm* weapon = item == player.inHand ? player.weapon.get() : player.carried[static_cast<size_t>(item)].weapon.get();
	if (weapon) {
		weapon->giveRoundBack(); // a fresh one (never drawn) is full already
	}
	if (projectile != SIZE_MAX) {
		m_projectiles[projectile].alive = false;
		m_projectiles[projectile].keepLeft = -1;
		if (m_projectiles[projectile].ghostObject) {
			m_objects.remove(m_projectiles[projectile].ghostObject);
			m_projectiles[projectile].ghostObject = 0;
		}
		return true;
	}
	for (auto it = m_beacons.begin(); it != m_beacons.end(); ++it) {
		if (it->second == object) {
			m_beacons.erase(it);
			break;
		}
	}
	for (auto it = m_deployed.begin(); it != m_deployed.end(); ++it) {
		if (it->second == object) {
			m_deployed.erase(it);
			break;
		}
	}
	m_objects.remove(object);
	return true;
}

bool GameWorld::pickUpClosestKit(Player& player, float radius)
{
	const world::Object* soldier = m_objects.find(player.object);
	if (!soldier || !player.alive) {
		return false;
	}
	const world::Vec3& p = soldier->position();
	auto closest = m_droppedKits.end();
	float best = radius * radius;
	for (auto it = m_droppedKits.begin(); it != m_droppedKits.end(); ++it) {
		const world::Object* kit = m_objects.find(it->object);
		if (!kit) {
			continue;
		}
		const world::Vec3& k = kit->position();
		const float d = (k.x - p.x) * (k.x - p.x) + (k.y - p.y) * (k.y - p.y) + (k.z - p.z) * (k.z - p.z);
		if (d < best) {
			best = d;
			closest = it;
		}
	}
	if (closest == m_droppedKits.end()) {
		return false;
	}
	DroppedKit taken = std::move(*closest);
	m_droppedKits.erase(closest);
	// 0x0058b680: his own kit goes first (0x00589890).
	if (player.kitObject) {
		dropKit(player);
	}
	player.kitObject = taken.object;
	if (world::Object* kit = m_objects.find(taken.object)) {
		kit->setPosition(soldier->position());
	}
	player.carried = std::move(taken.carried);
	player.inHand = -1;
	player.battery = taken.battery;
	player.abilityModifier = taken.abilityModifier;
	// The first item from slot 3 up (the primary), else the first.
	int slot = -1;
	for (const Player::Carried& c : player.carried) {
		if (c.slot >= 3 && (slot < 0 || c.slot < slot)) {
			slot = c.slot;
		}
	}
	if (slot < 0 && !player.carried.empty()) {
		slot = player.carried.front().slot;
	}
	if (slot >= 0) {
		equip(player, slot);
	}
	player.kitTimeStamp = m_time;
	raise("PickupKit", {ScriptValue::player(player.id), ScriptValue::object(player.kitObject)});
	return true;
}

// Each tick: kits whose time is up go, and those on a Titan ride with it.
void GameWorld::stepDroppedKits()
{
	for (auto it = m_droppedKits.begin(); it != m_droppedKits.end();) {
		world::Object* kit = m_objects.find(it->object);
		if (!kit || m_time >= it->removeAt) {
			if (kit) {
				m_hitPoints.erase(it->object);
				m_objects.remove(it->object);
			}
			it = m_droppedKits.erase(it);
			continue;
		}
		if (it->titan) {
			if (const world::Object* titan = m_objects.find(it->titan)) {
				const world::Vec3& at = titan->position();
				kit->setPosition({at.x + it->offset.x, at.y + it->offset.y, at.z + it->offset.z});
			} else {
				it->titan = 0;
			}
		}
		++it;
	}
}

} // namespace dice::hfe::game
