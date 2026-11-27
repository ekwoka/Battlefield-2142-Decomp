// What the HUD reads of the game it shows: the players, the teams'
// tickets, the control points and spawn groups, the squads' requests and
// the local player's soldier, vehicle and weapon. BF2142.exe's HUD reads
// the same objects on a server and on a client: the player manager's
// players, the team manager's teams (the teams' networkable on a client,
// Networkables.h TeamNetState), the control points' objects and the spawn
// manager's groups, which a client has from the server's ghosts and events
// (CreatePlayer and the players' networkables, ghost 0x201, the control
// points' ghosts, CreateSpawnGroup, IssueSquadOrder). The rewrite's local
// round keeps them in game::GameWorld / GameLogic, a joined game in
// net::RemoteWorld: LocalHudWorld and RemoteHudWorld give the one HUD
// update (main.cpp's updateHud and its parts) either.
//
// What only the local round has (the bodies' gun aims, projectiles, Titans,
// silos, the commanders' assets) the HUD still asks the round for: a
// client's round has the level's objects (the ghosts as objects) and
// answers those empty.
#pragma once

#include "Game/GameWorld.h"
#include "PlayerCamera.h"

#include <cstdint>
#include <functional>
#include <map>
#include <vector>

namespace dice::hfe::game {
class GameLogic;
} // namespace dice::hfe::game

namespace dice::hfe::render {
struct PostEffects;
} // namespace dice::hfe::render

namespace dice::hfe::net {
class RemoteWorld;
struct RemotePlayer;
} // namespace dice::hfe::net

namespace dice::hfe::host {

class HudWorld {
public:
	using PlayerInfo = game::GameWorld::PlayerInfo;
	using ControlPointInfo = game::GameWorld::ControlPointInfo;
	using VehicleInfo = game::GameWorld::VehicleInfo;
	using SquadRequest = game::GameWorld::SquadRequest;
	virtual ~HudWorld() = default;

	// Whether the game is a server's (a joined game).
	virtual bool joined() const = 0;
	// The player whose own HUD this is (localPlayer, soldier, vehicle,
	// health, the weapons): the local player, or with viewedPlayer set a
	// followed one's (enhanced.followFirstPerson, not retail: retail's
	// spectator and demo cameras show no player's HUD). main.cpp sets it
	// for the HUD's update only. A joined game knows another player's
	// soldier, seat, weapon in hand and health from the ghosts, not his
	// ammunition (rounds and magazines -1) nor his ability bar.
	int viewedPlayer = -1;
	virtual int localPlayer() const = 0;
	virtual bool playerInfo(int player, PlayerInfo& out) const = 0;
	virtual std::vector<PlayerInfo> playerList() const = 0;
	// The local player's team (0 without one).
	int playerTeam() const;
	// The scoreboard's numbers (the player's networkable on a client: score,
	// rplScore, ping; the scripts' score locally). skillScore (stats +8,
	// one of the order's keys) isn't in the networkable (0x005981a0), so a
	// client's stays 0; locally the scripts'.
	struct Scores {
		int score = 0, teamwork = 0, ping = -1;
		int skillScore = 0;
	};
	virtual Scores scores(int player) const = 0;
	virtual float tickets(int team) const = 0;
	virtual int commander(int team) const = 0; // -1: none
	virtual std::vector<ControlPointInfo> controlPointList() const = 0;
	// The local player is inside a control point's trigger (the scripts'
	// setIsInsideCP), which the capture bar shows on.
	virtual bool insideControlPoint() const { return false; }
	// The control points a team may spawn at (the spawn manager's groups)
	// and the one a player picked.
	virtual std::vector<int> spawnablePoints(int team) const = 0;
	// Not greyed out (spawn_*Inactive, 0x0078e9b0). A joined client's
	// group finds no server interface (0x918c30) and answers true (0x006330ee).
	virtual bool spawnGroupActive(int /*group*/, int /*player*/) const { return true; }
	virtual int spawnChoice(int player) const = 0;
	virtual bool spawnRequested(int /*player*/) const { return false; }
	// The team's mobile spawn points (GameWorld::spawnVehicles): vehicles.
	virtual std::vector<uint32_t> spawnVehicles(int) const { return {}; }
	virtual std::vector<VehicleInfo> vehicleList() const = 0;
	virtual std::vector<int> vehicleOccupants(uint32_t vehicle) const = 0;
	// Local pilot's requested thrust, not engine output.
	virtual float pilotThrust(uint32_t vehicle) const { (void)vehicle; return 0; }
	virtual float hitPoints(uint32_t object) const = 0;
	// An object's armour as a fraction of its maxHitPoints, -1 for none
	// (no armour, or a ghost whose health hasn't come): the name tags' bars
	// and useAliveArmor (RendDX9 0x1016a950: the armour's slot 0x60).
	virtual float objectHealth(uint32_t object) const = 0;
	// A vehicle's repair cells (the vehicle HUD's 0x007a1e50: each armored
	// object of the root's list with a hudRepairCellNo other than -1, up
	// while its armour state is 0): the local round's (GameWorld::
	// repairCells), a joined game's from the root's synced armour (mask
	// 0x800000). Empty for none.
	virtual std::vector<bool> repairCells(uint32_t vehicle) const
	{
		(void)vehicle;
		return {};
	}
	// A seat's gun turn for the vehicle HUD: the yaw on the vehicle (degrees,
	// the seat's frame included) and the pitch (up positive). The exe's HUD
	// reads the world matrices of the active weapon and of the other seats'
	// yaw bundles (VehicleTurretAngle +0x1f8: the weapon's heading less the
	// vehicle's, 0x007a1fb0's end; GunnerAngle, 0x007a07c0: the bundle's
	// slot 0x188), which a client's RotationalBundles take from their
	// networkables (0x00602070). The local round's gun aims (GameWorld::
	// gunAim / seatYaw); a joined game's from the seat's bundle ghosts
	// (net::RemoteWorld::partPose). False for a seat without a gun (gunTurn)
	// or a yaw bundle (seatYaw).
	virtual bool gunTurn(uint32_t vehicle, int seat, float& yaw, float& pitch) const
	{
		(void)vehicle, (void)seat, (void)yaw, (void)pitch;
		return false;
	}
	virtual bool seatYaw(uint32_t vehicle, int seat, float& yaw) const
	{
		(void)vehicle, (void)seat, (void)yaw;
		return false;
	}
	virtual std::vector<SquadRequest> squadRequests(int team) const = 0;
	// A squad's order: its leader's own (fromCommander false) or the
	// commander's; false for none.
	using SquadOrder = game::GameWorld::SquadOrder;
	virtual bool squadOrder(int team, int squad, bool fromCommander, SquadOrder& out) const = 0;
	// The squad's state on the commander's map (2/0x19): 1 asking for orders.
	virtual int squadOrderState(int team, int squad) const = 0;
	// The local player's soldier and the vehicle it sits in, as objects of
	// the level (nullptr: none, or dead).
	virtual const world::Object* soldier() const = 0;
	virtual const world::Object* vehicle() const = 0;
	// The team's overhead camera as the server placed it (its OverheadCamera
	// ghost, 0x00603980): the commander's view at the map's zoom 2
	// (0x00779680). False offline (the local view is the camera) or before
	// the server made one.
	virtual bool overheadCamera(int team, float& x, float& z) const
	{
		(void)team, (void)x, (void)z;
		return false;
	}
	// The soldier's health, 0..1 (the player's own state on a client).
	virtual float health() const = 0;
	// The weapon in hand: the local round's firearm, or (a joined game) its
	// template and the rounds and magazines the server's record of our
	// player carries (PlayerOwnState's weapon groups).
	struct Weapon {
		const world::ObjectTemplate* weapon = nullptr;
		const game::FireArm* gun = nullptr;
		int rounds = -1, mags = -1;
	};
	virtual Weapon heldWeapon() const = 0;
	// The active weapon of a group of the local player's seat (0 PIFire, 1
	// PIAltFire, 2 PIFlareFire; the control object's slot 0x78(group)): the
	// local round's firearm, or a joined game's template by our own state's
	// place in that group and its rounds and magazines. Empty on foot.
	virtual Weapon seatGroupWeapon(int group) const = 0;
	// The enemies on the team's minimap: a local round's revealed ones (the
	// recon drones' pulses), a joined game's from the squad's battlefield
	// reports (event 0x41, the client's 0x00508590).
	virtual std::vector<int> revealedPlayers(int team) const
	{
		(void)team;
		return {};
	}
	// The vehicles (objects) those reports spotted, a joined game's (the
	// local 2/0x2e of 0x00508590 for a reported player in a vehicle).
	virtual std::vector<uint32_t> spottedVehicles() const { return {}; }
	// The enemies a joined game's squad reports reveal (event 0x41 kind 0,
	// without the radio spots): the name tags' network markers.
	virtual std::vector<int> squadReportedPlayers() const { return {}; }
	// The local player outside the combat area (the HUD information layer's
	// frame 0x0044c7b0): the seconds left before the damage, max(0, the
	// controlled object's timer (0x004cac70) - the time outside (player
	// slot 0xf0, +0x294)), -1 while inside, dead, without the manager's use
	// flag (+0x14) or while the game doesn't run (game logic slot 0x164 not
	// 1). A joined game's time outside is the server's, whole seconds in
	// the player networkable's 0x800 part (0x599209), and the timer the
	// level's own areas'.
	virtual float combatAreaTimeLeft() const { return -1; }
	// The ability bar's inputs (GameWorld::abilityBar) for the local player:
	// a local round's, or a joined game's (RemoteHudWorld::abilityBar).
	virtual bool abilityBar(game::GameWorld::AbilityBarInfo& out) const
	{
		(void)out;
		return false;
	}
	// The local soldier's sprint stamina (0..1) and whether it sprints (the
	// soldier's slots 0x108 / 0x100): the round's, or a joined game's
	// prediction (restored from the soldier networkable's 0x8000 part).
	virtual bool soldierStamina(float& stamina, bool& sprinting) const
	{
		PlayerInfo me;
		if (!playerInfo(localPlayer(), me) || !me.alive) {
			return false;
		}
		stamina = me.stamina;
		sprinting = me.sprinting;
		return true;
	}
	// The local soldier's jump hold (SoldierControl::jumpHold: the timers
	// 0x00586580 tests), false without one: the round's, or a joined game's
	// prediction.
	virtual bool soldierJumpHold() const
	{
		PlayerInfo me;
		return playerInfo(localPlayer(), me) && me.alive && me.jumpHold;
	}
	// The item selection's dimmed kit slots (GameWorld::dimmedItems, 0x0079c290).
	virtual std::vector<int> dimmedItems(int player) const
	{
		(void)player;
		return {};
	}
};

// A local round (also a hosting server's own player).
class LocalHudWorld : public HudWorld {
public:
	LocalHudWorld(game::GameWorld& round, const game::GameLogic& logic) : m_round(round), m_logic(logic) {}
	std::function<int(int)> scoreOf; // the scripts' scores (else kills x 2 - team kills x 4)
	std::function<int(int)> skillScoreOf; // the scripts' skillScore (else 0)

	bool joined() const override { return false; }
	int localPlayer() const override { return viewedPlayer >= 0 ? viewedPlayer : m_round.localPlayer(); }
	bool playerInfo(int player, PlayerInfo& out) const override { return m_round.playerInfo(player, out); }
	std::vector<PlayerInfo> playerList() const override { return m_round.playerList(); }
	Scores scores(int player) const override;
	float tickets(int team) const override;
	int commander(int team) const override { return m_round.commander(team); }
	std::vector<ControlPointInfo> controlPointList() const override { return m_round.controlPointList(); }
	bool insideControlPoint() const override { return viewedPlayer < 0 && m_round.playerInsideControlPoint; }
	std::vector<int> spawnablePoints(int team) const override { return m_round.spawnablePoints(team); }
	bool spawnGroupActive(int group, int player) const override { return m_round.spawnGroupActive(group, player); }
	int spawnChoice(int player) const override { return m_round.spawnChoice(player); }
	bool spawnRequested(int player) const override { return m_round.spawnRequested(player); }
	std::vector<uint32_t> spawnVehicles(int team) const override { return m_round.spawnVehicles(team); }
	// The vehicle bodies and the map's other PlayerControlObjects (the
	// sentry gun, the drones, the pods: GameWorld::mapObjects), as the
	// game's list of them holds both (0x00793b60).
	std::vector<VehicleInfo> vehicleList() const override
	{
		std::vector<VehicleInfo> list = m_round.vehicleList();
		const std::vector<VehicleInfo> others = m_round.mapObjects();
		list.insert(list.end(), others.begin(), others.end());
		return list;
	}
	std::vector<int> vehicleOccupants(uint32_t vehicle) const override { return m_round.vehicleOccupants(vehicle); }
	float pilotThrust(uint32_t vehicle) const override;
	float hitPoints(uint32_t object) const override { return m_round.hitPoints(object); }
	float objectHealth(uint32_t object) const override;
	std::vector<bool> repairCells(uint32_t vehicle) const override { return m_round.repairCells(vehicle); }
	bool gunTurn(uint32_t vehicle, int seat, float& yaw, float& pitch) const override
	{
		return m_round.gunAim(vehicle, seat, yaw, pitch);
	}
	bool seatYaw(uint32_t vehicle, int seat, float& yaw) const override { return m_round.seatYaw(vehicle, seat, yaw); }
	std::vector<SquadRequest> squadRequests(int team) const override { return m_round.squadRequests(team); }
	int squadOrderState(int team, int squad) const override { return m_round.squadOrderState(team, squad); }
	bool squadOrder(int team, int squad, bool fromCommander, SquadOrder& out) const override
	{
		const SquadOrder* o = fromCommander ? m_round.squadOrder(team, squad) : m_round.squadLeaderOrder(team, squad);
		if (o) {
			out = *o;
		}
		return o != nullptr;
	}
	const world::Object* soldier() const override;
	const world::Object* vehicle() const override;
	float health() const override;
	Weapon heldWeapon() const override;
	Weapon seatGroupWeapon(int group) const override;
	std::vector<int> revealedPlayers(int team) const override;
	std::vector<uint32_t> spottedVehicles() const override { return m_round.mapSpottedVehicles(localPlayer()); }
	float combatAreaTimeLeft() const override;
	bool abilityBar(game::GameWorld::AbilityBarInfo& out) const override { return m_round.abilityBar(localPlayer(), out); }
	std::vector<int> dimmedItems(int player) const override { return m_round.dimmedItems(player); }

private:
	game::GameWorld& m_round;
	const game::GameLogic& m_logic;
};

// A joined game: the server's players (CreatePlayer and their
// networkables), tickets (ghost 0x201), control points (their ghosts:
// position, team; the ids of the spawn groups at them), spawn groups,
// requests, and our own soldier (the control-object record, our player's
// own state), the ghosts as the level's objects (`ghostObjects`: ghost ->
// object, kept by main.cpp's remote step).
class RemoteHudWorld : public HudWorld {
public:
	RemoteHudWorld(const net::RemoteWorld& world, game::GameWorld& round, const std::map<uint16_t, uint32_t>& ghostObjects)
		: m_world(world), m_round(round), m_ghostObjects(ghostObjects)
	{
	}
	void setTerrainExtent(float originX, float originZ, float extent)
	{
		m_terrainOrigin[0] = originX;
		m_terrainOrigin[1] = originZ;
		m_terrainExtent = extent;
	}
	// Our soldier's feet and look as the client has them (its prediction and
	// the mouse's aim); false: the server's.
	std::function<bool(physics::Vec3& feet, float& yaw, float& pitch)> ownLook;
	// Our soldier's stamina and sprint as the prediction has them; false: none.
	std::function<bool(float& stamina, bool& sprinting)> ownStamina;
	bool soldierStamina(float& stamina, bool& sprinting) const override
	{
		return ownStamina && ownStamina(stamina, sprinting);
	}
	// Our soldier's jump hold as the prediction has it; false: none.
	std::function<bool()> ownJumpHold;
	bool soldierJumpHold() const override { return ownJumpHold && ownJumpHold(); }
	// The spawn group the local player asked for (6/6), -1 none.
	int chosenSpawn = -1;
	int chosenSpawnMarker = -1;
	// The level's map (the primary terrain's origin and size, x and z): a
	// retail server's spawn group names its place only in map bytes
	// (CreateSpawnGroup, 0x006329c0: (position - origin) / size x 255), its
	// ghost being the group's own networkable, not the control point's.
	float mapOrigin[2] = {0, 0}, mapSize[2] = {0, 0};
	bool requestedSpawn = false;
	// Our soldier's ability battery as the prediction has it (the control
	// record's, filled between records); false: none.
	std::function<bool(float& battery)> ownBattery;
	// The scan of our tool in hand, run here as the exe's client runs the
	// ReplenishingAmmoComp's update (0x005d8ac0 on every machine; only the
	// treating is the server's, game logic slot 0x144): while the tool
	// works (a hub in hand; the repair tool while firing, `fire`), every
	// second with no targets and every two with some (0x00a6db70 /
	// 0x00a6db68), the targets of 0x005d8740 (a sphere of abilityRadius
	// round the hands: our team's soldiers on foot; the objects of our team
	// or none that can be mended, 0x005d7d40) or of 0x005d84a0 (the first
	// object along the look within abilityRadius), as GameWorld's own scan.
	void stepAbility(float seconds, bool fire);
	// The bar's inputs (0x007c3af0 runs on the client too): our own state's
	// gift flags (0x00596ed0: +0x16a, +0x168, +0x169) without their ticks
	// (nothing sends +0x15c / +0x160, and the constructor's 0 keeps the
	// vehicle branch off), the kit's and the tool's flags, our battery, and
	// the targets: a soldier's networked health or an object's hit points
	// over maxHitPoints. Ammo progress is unavailable because other
	// soldiers' reserve magazines are not synchronized.
	bool abilityBar(game::GameWorld::AbilityBarInfo& out) const override;
	// A joined game's: the squad's size and the squad leader's items from
	// the players' ghosts (each weapon's ammunition is the server's).
	std::vector<int> dimmedItems(int player) const override;
	// Our hit indicator's alpha: 1 when our own state's flag comes
	// (0x00596ed0 -> player slot 0x20c(1)), falling 3 a second
	// (0x005912c0); PlayerInfo::hitIndicator of the local player.
	float hitIndicator = 0;
	// Our fire input as our moves take it up (any fire state the server sends
	// of our own player comes a round trip late): our playerInfo's firing,
	// which holds our weapon's fire sound (GameAudio::weapons).
	bool ownFiring = false;
	// Our hit direction (0x00596ed0: a record carrying it raises HUD event
	// 0x39 when its count +0x1d4 was 0, then sets it to 2; each record
	// counts it down): PlayerInfo::hitDirection / hitDirectionHits.
	float hitDirection = 0;
	uint32_t hitDirectionHits = 0;
	int hitDirectionRecords = 0;
	void ownHitDirection(bool has, float radians)
	{
		if (has) {
			hitDirection = radians;
			if (hitDirectionRecords == 0) {
				++hitDirectionHits;
			}
			hitDirectionRecords = 2;
		}
		if (hitDirectionRecords > 0) {
			--hitDirectionRecords;
		}
	}

	bool joined() const override { return true; }
	int localPlayer() const override;
	bool playerInfo(int player, PlayerInfo& out) const override;
	std::vector<PlayerInfo> playerList() const override;
	Scores scores(int player) const override;
	float tickets(int team) const override;
	int commander(int team) const override;
	bool overheadCamera(int team, float& x, float& z) const override;
	std::vector<ControlPointInfo> controlPointList() const override;
	bool insideControlPoint() const override;
	std::vector<int> spawnablePoints(int team) const override;
	int spawnChoice(int player) const override { return player == localPlayer() ? chosenSpawn : -1; }
	bool spawnRequested(int player) const override { return player == localPlayer() && requestedSpawn; }
	// The vehicles the server's spawn groups ride (their ghosts' objects).
	std::vector<uint32_t> spawnVehicles(int team) const override;
	// The server's spawn group placed at an object here (a squad leader's
	// soldier or a vehicle: the groups the spawn manager makes as the round
	// goes, ids from 0xc0), -1 none: what the spawn screen's squad leader
	// and vehicle markers ask for (6/6).
	int spawnGroupAt(uint32_t object) const;
	std::vector<VehicleInfo> vehicleList() const override;
	std::vector<int> vehicleOccupants(uint32_t vehicle) const override;
	float pilotThrust(uint32_t vehicle) const override;
	float hitPoints(uint32_t object) const override;
	float objectHealth(uint32_t object) const override;
	std::vector<bool> repairCells(uint32_t vehicle) const override;
	bool gunTurn(uint32_t vehicle, int seat, float& yaw, float& pitch) const override;
	bool seatYaw(uint32_t vehicle, int seat, float& yaw) const override;
	std::vector<SquadRequest> squadRequests(int team) const override;
	bool squadOrder(int team, int squad, bool fromCommander, SquadOrder& out) const override;
	int squadOrderState(int team, int squad) const override;
	const world::Object* soldier() const override;
	const world::Object* vehicle() const override;
	float health() const override;
	Weapon heldWeapon() const override;
	Weapon seatGroupWeapon(int group) const override;
	std::vector<int> revealedPlayers(int team) const override;
	std::vector<uint32_t> spottedVehicles() const override;
	std::vector<int> squadReportedPlayers() const override;
	float combatAreaTimeLeft() const override;

	// A followed player as the ghosts have him, for his first person
	// (enhanced.followFirstPerson; PlayerCamera::setRemote): his soldier's
	// place, look (the body's yaw and the twist on it, the aim's pitch),
	// pose, selected weapon and zoom (the soldier networkable's, 0x005fc1a0),
	// his seat (EnterVehicle's ghost) and its vehicle, his fire state and
	// reloads (the player networkable's, 0x005981a0). Not his exact shots
	// (the held fire fires at the weapon's rate, as for our own soldier).
	// False while he is dead or his soldier (or vehicle) has no object here.
	bool followed(int player, PlayerCamera::Remote& me) const;
	// The object of a ghost (0 none) and the ghost of an object.
	uint32_t objectOf(uint16_t ghost) const;
	uint16_t ghostOf(uint32_t object) const;

private:
	void fill(const net::RemotePlayer& p, PlayerInfo& out) const;
	std::vector<uint32_t> scanAbilityTargets(const PlayerInfo& me, float radius, bool ammo, bool whileFiring) const;
	// The followed player's seat's active weapon in a group (its ghost's), -1 none.
	int viewedSeatWeapon(int group) const;
	struct AbilityScan {
		bool active = false; // the tool works (abilityActive)
		float timer = 0;
		std::vector<uint32_t> targets;
	} m_abilityScan;
	const net::RemoteWorld& m_world;
	game::GameWorld& m_round;
	const std::map<uint16_t, uint32_t>& m_ghostObjects;
	float m_terrainOrigin[2] {};
	float m_terrainExtent = 0;
};

// The view through a guided round's camera (useProjectileCamera,
// GameWorld::projectileCamera): RendDX9's TVEffect pass (0x10048f80,
// PostProduction's "TVEffect") is on while the player looks through it, but
// only with enhanced.tvEffect: nothing in RendDX9 calls 0x10048f80 or names the
// technique elsewhere (no direct call, no pointer to it in the DLL), so retail
// shows the plain colour view, and the pass shifts each row sideways by up to
// ~2% of the width, which leans vertical edges (a diagonal tear).
void roundCameraEffects(game::GameWorld& round, int player, render::PostEffects& effects, bool tvEffect);

} // namespace dice::hfe::host
