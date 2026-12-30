// Whose vehicle one is once its last man has left it by his drop pod (GameWorld::launchPod): dontClearTeamOnExit.
#include "TitanLevel.h"

#include <algorithm>
#include <cstdlib>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace dice::hfe;
using titantest::TitanLevel;

namespace {

uint32_t createVehicle(TitanLevel& level, const char* name, const physics::Vec3& at, int side)
{
	world::ObjectTemplate* t = level.templates.find(name);
	world::Object* transport = t ? level.objects.create(t, {at.x, at.y, at.z}, {}) : nullptr;
	CHECK(transport != nullptr);
	if (!transport) {
		return 0;
	}
	transport->setTeam(side);
	level.run(1 / 30.0f); // its body
	return transport->id();
}

// Up to `crew` players spawned straight into its seats, the first seat's first.
std::vector<int> boardVehicle(TitanLevel& level, uint32_t transport, size_t crew, int side)
{
	std::vector<int> ids;
	// (vehicleOccupants is empty until someone has been in.)
	const size_t seats = std::min(crew, level.world->vehicleSeats(transport).size());
	CHECK(seats > 0);
	for (size_t i = 0; i < seats; ++i) {
		const int id = level.world->addPlayer("Crew" + std::to_string(i), side, false);
		level.world->setSpawnVehicle(id, transport);
		game::GameWorld::PlayerInfo info;
		const bool in = level.world->spawnSoldier(id) && level.world->playerInfo(id, info) && info.vehicle == transport;
		CHECK(in);
		ids.push_back(id);
	}
	return ids;
}

void clearCase(TitanLevel& level, uint32_t transport, const std::vector<int>& crew)
{
	// A pod whose rider is taken out of the world in flight keeps its body there: into the next case's way.
	for (const auto& pod : level.world->pods()) {
		if (level.objects.find(pod.object)) {
			level.objects.remove(pod.object);
		}
	}
	for (int id : crew) {
		level.world->removePlayer(id);
	}
	if (level.objects.find(transport)) {
		level.objects.remove(transport);
	}
	level.run(1);
	CHECK(level.world->pods().empty());
}

} // namespace

// The pod's entry takes its rider out of the vehicle as any exit (the fire 0x005f364c, the entry 0x004b0cae, the exit
// 0x005cea00 to 0x005c95b0): the left seat's dontClearTeamOnExit keeps the emptied vehicle's team. The spawn transports'
// seats have it, so theirs stay a spawn point; the plain transports' have not.
TEST(Titan_PodExitKeepsTheSpawnTransportsTeam)
{
	const char* dir = std::getenv("BF2142_GAME_DIR");
	if (!dir) {
		return;
	}
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) {
			continue;
		}
		TitanLevel level(dir, "Suez_Canal", 48, true, mod);
		CHECK(level.loaded && level.titan(2));
		if (!level.loaded || !level.titan(2)) {
			return;
		}
		const physics::Vec3 off = level.world->titanToWorld(level.titan(2)->object, {200, 0, 0}); // clear of the Titan
		const physics::Vec3 at {off.x, level.world->terrainHeight(off.x, off.z) + 150, off.z};
		for (const auto& [name, side, keeps] : {std::tuple {"eu_at_spawn", 2, true}, std::tuple {"as_at_spawn", 1, true}, std::tuple {"eu_at", 2, false}, std::tuple {"as_at", 1, false}}) {
			const uint32_t transport = createVehicle(level, name, at, side);
			level.objects.find(transport)->setTeam(0);
			const int id = level.world->addPlayer("Pilot", side, false);
			game::GameWorld::PlayerInfo info;
			CHECK(level.world->spawnSoldier(id) && level.world->playerInfo(id, info));
			CHECK(level.world->setSoldierPosition(info.soldier, at));
			game::SoldierInput use;
			use.use = true;
			level.world->setInput(id, use);
			level.run(1 / 30.0f);
			level.world->setInput(id, {});
			level.run(1 / 30.0f);
			CHECK(level.world->playerInfo(id, info) && info.vehicle == transport);
			CHECK(level.objects.find(transport)->team() == side);
			CHECK(level.world->launchPod(id, true, true));
			level.run(0.1f);
			CHECK(level.objects.find(transport)->team() == (keeps ? side : 0));
			const std::vector<uint32_t> spawns = level.world->spawnVehicles(side);
			CHECK((std::find(spawns.begin(), spawns.end(), transport) != spawns.end()) == keeps);
			clearCase(level, transport, {id});
		}
	}
}

// The team an emptied vehicle keeps is the last left seat's to say (dontClearTeamOnExit; retail 0x005c95b0), whichever
// way its rider went: on foot, or in his pod, whose entry takes him out as any exit (the fire 0x005f364c, the entry
// 0x004b0cae, the exit 0x005cea00). The keys as a player presses them, each more than a second after entering.
namespace {

struct TeamCrew {
	TitanLevel& level;
	uint32_t vehicle = 0;
	int side = 2;
	std::vector<int> ids; // by seat, the pilot's or driver's first
	bool seated(int id) const
	{
		game::GameWorld::PlayerInfo info;
		return level.world->playerInfo(id, info) && info.vehicle == vehicle;
	}
	int team() const { return level.objects.find(vehicle)->team(); }
	bool listed(int side) const
	{
		const std::vector<uint32_t> spawns = level.world->spawnVehicles(side);
		return std::find(spawns.begin(), spawns.end(), vehicle) != spawns.end();
	}
	int group() const
	{
		for (int side : {1, 2}) {
			for (const auto& g : level.world->spawnGroups(side)) {
				if (g.mobileObject == vehicle) {
					return g.id;
				}
			}
		}
		return -1;
	}
	// The key let go again: true when it took him out, in a pod or on foot.
	bool leaves(int seat, bool fire, bool pod)
	{
		game::SoldierInput key;
		(fire ? key.altFire : key.use) = true;
		level.world->setInput(ids[seat], key);
		level.run(1 / 30.0f);
		const bool out = !seated(ids[seat]) && level.world->ridingPod(ids[seat]) == pod;
		level.world->setInput(ids[seat], {});
		level.run(1 / 30.0f);
		return out;
	}
};

// `crew` men of team `side` in a vehicle that is team `own`'s when empty, sat for more than the exit's second.
TeamCrew crewed(TitanLevel& level, uint32_t vehicle, int side, int own, size_t crew)
{
	TeamCrew c {level, vehicle, side, {}};
	if (c.vehicle) {
		c.ids = boardVehicle(level, c.vehicle, crew, side); // (of their team now: the spawn choice asks it)
		level.objects.find(c.vehicle)->setTeam(own); // its team before anyone sat in it, taken as the crew's is first seen
		level.run(1.1f);
		CHECK(c.team() == side);
	}
	return c;
}

TeamCrew crewOf(TitanLevel& level, const char* name, const physics::Vec3& at, int side, int own, size_t crew)
{
	return crewed(level, createVehicle(level, name, at, side), side, own, crew);
}

} // namespace

TEST(Titan_LastSeatLeftKeepsTheVehiclesTeam)
{
	const char* dir = std::getenv("BF2142_GAME_DIR");
	if (!dir) {
		return;
	}
	for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
		if (!test::runs(mod)) {
			continue;
		}
		TitanLevel level(dir, "Suez_Canal", 48, true, mod);
		CHECK(level.loaded && level.titan(2));
		if (!level.loaded || !level.titan(2)) {
			return;
		}
		const physics::Vec3 off = level.world->titanToWorld(level.titan(2)->object, {200, 0, 0}); // clear of the Titan
		const float ground = level.world->terrainHeight(off.x, off.z);
		const auto clear = [&](TeamCrew& c) { clearCase(level, c.vehicle, c.ids); };
		game::GameWorld::PlayerInfo info;
		for (const int side : {1, 2}) {
			// The air transports: every seat of a _spawn has the flag, the pilot's and a rider's, the last out by his pod.
			for (const char* name : {"eu_at_spawn", "as_at_spawn"}) {
				for (const int last : {0, 1}) {
					TeamCrew c = crewOf(level, name, {off.x, ground + 150, off.z}, side, 0, 2);
					CHECK(c.leaves(1 - last, false, true));
					CHECK(c.team() == side && c.listed(side)); // the other still aboard
					CHECK(c.leaves(last, false, true));
					CHECK(c.team() == side && c.listed(side) && !c.listed(3 - side));
					clear(c);
				}
			}
			// The pods' APCs: the driver's and the four pod seats have it, the gunner's (the plain APC's own turret) has not.
			for (const char* name : {"eu_apc_pods", "as_apc_pods", "eu_apc_pods_float", "as_apc_pods_float"}) {
				for (const int own : {0, 3 - side}) { // nobody's, or the other side's by its spawner
					const auto driverless = [&] {
						TeamCrew c = crewOf(level, name, {off.x, ground + 1.5f, off.z}, side, own, 3);
						CHECK(c.leaves(0, false, false)); // the driver, on foot
						CHECK(c.team() == side && c.listed(side));
						return c;
					};
					TeamCrew podLast = driverless();
					CHECK(podLast.leaves(1, false, false));
					CHECK(podLast.team() == side && podLast.listed(side));
					CHECK(podLast.leaves(2, true, true));
					CHECK(podLast.team() == side && podLast.listed(side) && !podLast.listed(3 - side));
					clear(podLast);
					TeamCrew gunnerLast = driverless();
					CHECK(gunnerLast.leaves(2, true, true));
					CHECK(gunnerLast.team() == side && gunnerLast.listed(side));
					CHECK(gunnerLast.leaves(1, false, false));
					CHECK(gunnerLast.team() == own && !gunnerLast.listed(side) && gunnerLast.listed(3 - side) == (own != 0));
					clear(gunnerLast);
				}
			}
		}
		// Left by its last pod, it is spawned into by its group as any mobile point: into the first seat, by its own
		// side, while its armour is over criticalDamage, with a seat free.
		// (The round's start registers the vehicles' groups: these stand before it.)
		for (const auto& [name, side, critical, height] : {std::tuple {"eu_at_spawn", 2, 226.0f, 150.0f}, std::tuple {"as_at_spawn", 1, 226.0f, 150.0f},
				 std::tuple {"eu_apc_pods", 2, 181.0f, 1.5f}, std::tuple {"as_apc_pods", 1, 181.0f, 1.5f}}) {
			const bool air = height > 2;
			TitanLevel level(dir, "Suez_Canal", 48, false, mod);
			CHECK(level.loaded);
			world::ObjectTemplate* t = level.loaded ? level.templates.find(name) : nullptr;
			world::Object* made = t ? level.objects.create(t, {off.x, ground + height, off.z}, {}) : nullptr;
			CHECK(made != nullptr);
			if (!made) {
				return;
			}
			made->setTeam(side);
			const uint32_t vehicle = made->id();
			level.world->startRound();
			level.run(1 / 30.0f);
			const auto emptied = [&] {
				TeamCrew c = crewed(level, vehicle, side, 0, 3);
				CHECK(c.leaves(0, false, air));
				CHECK(c.leaves(1, false, air));
				CHECK(c.leaves(2, !air, true));
				return c;
			};
			const auto asks = [&](TeamCrew& c, const char* who, int team) {
				const int id = level.world->addPlayer(who, team, false);
				level.world->requireSpawnConfirmation(id);
				level.world->setSpawnGroupChoice(id, c.group());
				c.ids.push_back(id);
				return id;
			};
			const auto confirms = [&](int id) {
				CHECK(level.world->requestSpawn(id));
				level.run(1 / 30.0f);
				return level.world->playerInfo(id, info) && info.alive;
			};
			TeamCrew c = emptied();
			CHECK(c.group() >= 0);
			const int enemy = asks(c, "Enemy", 3 - side), low = asks(c, "Late", side);
			CHECK(!confirms(enemy));
			const float whole = level.world->hitPoints(c.vehicle);
			level.world->setHitPoints(c.vehicle, critical - 1); // between the choice and its confirmation
			CHECK(!c.listed(side) && !confirms(low));
			CHECK(!level.world->spawnRequested(low));
			level.world->setHitPoints(c.vehicle, whole);
			const int in = asks(c, "Spawner", side);
			CHECK(confirms(in) && info.vehicle == c.vehicle && info.seat == 0);
			const size_t seats = level.world->vehicleSeats(c.vehicle).size();
			for (size_t i = 1; i < seats; ++i) {
				const int id = asks(c, "Next", side);
				CHECK(confirms(id) && info.vehicle == c.vehicle && info.seat == static_cast<int>(i));
			}
			CHECK(!confirms(asks(c, "Full", side)));
			clearCase(level, c.vehicle, c.ids);
		}
	}
}
