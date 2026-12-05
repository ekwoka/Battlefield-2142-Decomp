// A joined game's own soldier, predicted: the client steps its soldier
// with each move it sends, using the same soldier simulation the server
// runs (game::SoldierControl and physics::SoldierBody against the round's
// ground and static collision, as GameWorld::stepSoldier), and takes the
// server's word whenever a control-object record comes.
//
// BF2142.exe's ghost block reader (0x00580cd0) reads the record: the last
// move the server took (sign + 31 bits), the control object's state in mode
// 3 (the Soldier's reader 0x005fcdb0 with its last argument 3: the position,
// the physics node's velocity, acceleration and velocity change, the body's
// yaw, the look's twist and catch-up, the aim, the eased throttle and
// strafe, the stamina and sprinting) and the player's own state; then it
// hands the stream, the record's ghost, that move and the server's tick
// to the local player's interface 0x1d4c2 (`DAT_00a1b5d8` slot 0xc, then
// its slot 0x10 with 1/30 s, 0x005811ee-0x0058122a), which runs the
// moves the server hasn't taken yet again on top of that state. That
// replay (0x004b5000) keeps the record's move in the player's move list
// (0x00583710) and steps every move left, the record's own included: the
// clock set to the server's tick and one on each move, the move as the
// player's input, one tick of the control object's tree (0x0057b7f0,
// 0x0057b960, 0x0057ba00) and of the physics managers. This one follows
// what the rewrite's own server sends (its last move already stepped):
//   - the soldier meets the static objects and, as the exe's soldier
//     response does on a client too (its object pass 0x006c5140 over the
//     broad phase's movers, 0x006dcce0), the moving objects near it: the
//     client round's bodies of the ghosts (a Titan's decks, a vehicle's
//     roof), where their last updates put them and moving at their
//     networked velocity, which carries the soldier standing on them
//     (the contacts' relative velocity, 0x006c3890); the replay steps the
//     soldier alone, the ghosts staying put, as 0x004b5000 steps only the
//     control object's tree;
//   - each move sent is stepped once (one 1/30 s tick, as the server's
//     HostedGame takes one move a tick) and remembered with the state it
//     left behind;
//   - a record for move L puts the remembered state of L right where the
//     server's differs (every field the mode-3 state carries; the timers
//     and contacts it doesn't carry stay the client's own), then steps the
//     moves after L again.
// The correction (how far the prediction stood from the corrected one)
// is kept for diagnostics.
#pragma once

#include "Game/GameWorld.h"
#include "Game/SoldierControl.h"
#include "Net/GameProtocol.h"
#include "Net/Networkables.h"
#include "Net/RemoteInput.h"
#include "Physics/SoldierPhysics.h"

#include <cstdint>
#include <deque>
#include <memory>

namespace dice::hfe::world {
class ObjectTemplate;
}

namespace dice::hfe::host {

class SoldierPrediction {
public:
	explicit SoldierPrediction(const game::GameWorld& round) : m_round(round) {}

	// Who the soldier is in the client's round: its team (a Titan's team
	// forcefields) and its object (the ghost's), for the moving objects
	// it meets (GameWorld::soldierMovers).
	void setOwner(int team, uint32_t object)
	{
		m_team = team;
		m_object = object;
	}

	// Starts predicting a soldier of this template at the server's state
	// after `lastMove` (its feet, the record's position), with the moves
	// sent since then on top.
	void start(const world::ObjectTemplate* soldier, int32_t lastMove, const net::NetworkableState& state,
		const net::Vec3f& feet);
	void stop() { m_active = false; }
	bool active() const { return m_active; }

	// The soldier as a move finds him: what the weapon feel reads before the
	// tick's step (GameWorld::stepWeaponFeel, 0x005de980).
	struct Feel {
		bool onGround = false, swimming = false;
		float getUp = 0;
		bool prone = false;
	};
	// A move just sent (GameClient::onMoveSent): one tick of it. Returns the
	// soldier's state from before the step. `kickPitch` (degrees, up
	// positive) and `kickTurn` (degrees, as the mouse's turn) are our
	// firearm's recoil that tick (GameWorld::takeOwnKickPitch, takeOwnKickTurn):
	// 0x0058a6d0 adds 0x005861a0's kick to +0x270 and 0x00586140's to the
	// turn (+0x278's twist, or the body's yaw) on whichever machine steps
	// the soldier, the server's and the client's replay (0x004b5000) alike,
	// so the moves the server hasn't answered carry it and a record's angles
	// already hold the server's own for the moves it took.
	Feel step(const net::PlayerMove& move, float kickPitch = 0, float kickTurn = 0);
	// The weapon's zoom for the moves to come (the zoomed speed and no
	// sprint), as the server's soldier takes it (HostedGame::stepZoom).
	void setZoomed(bool zoomed, float lookScale) { m_control.setZoomed(zoomed, lookScale); }
	// A control-object record: the server's state after move `lastMove`.
	void reconcile(int32_t lastMove, const net::NetworkableState& state, const net::Vec3f& feet);

	// The predicted soldier: its feet, yaw (the body's) and the look.
	net::Vec3f feet() const;
	net::Vec3f velocity() const;
	float yaw() const { return m_body.yawDegrees; }
	float lookYaw() const { return m_body.yawDegrees + m_control.twist(); }
	float aimPitch() const { return m_input.pitch; }
	bool onGround() const { return m_body.onGround(); }
	bool swimming() const { return m_body.swimming(); }
	const game::SoldierControl& control() const { return m_control; }
	int32_t lastMove() const { return m_lastMove; }
	// The kit's ability battery (soldier +0x338, 0..1, -1 without a kit):
	// the record's (mode 3's 0x40000, which the reader hands to the
	// soldier's +0x18c interface, vtable 0x94 0x00586300), filled between
	// records as the soldier's update does on every machine (0x0058d350:
	// the kit's abilityRestoreRate / 30 a tick, up to 1, while not below
	// 0). `perSecond`: the worn kit's abilityRestoreRate.
	void setBatteryRate(float perSecond) { m_batteryRate = perSecond; }
	float battery() const { return m_battery; }

	struct Stats {
		uint32_t steps = 0;        // moves stepped as they were sent
		uint32_t replayed = 0;     // moves stepped again after a record
		uint32_t starts = 0;       // soldiers started from a record (spawns)
		uint32_t records = 0;      // records taken after the start
		uint32_t unknownMoves = 0; // records for a move no longer (or not yet) remembered
		float lastCorrection = 0;  // metres the last record moved the present prediction
		float maxCorrection = 0;
		double sumCorrection = 0;
		uint32_t corrections = 0;  // records that moved it over 1 cm
		// The last record against what we had predicted for its own move
		// (the server's minus ours; set when that move was stepped):
		// the feet, the velocity and the body's yaw.
		bool lastErrorKnown = false;
		net::Vec3f lastErrorPosition, lastErrorVelocity;
		float lastErrorYaw = 0;
		float lastErrorTwist = 0; // the look's twist (+0x278), the server's minus ours
		float lastErrorPitch = 0; // the aim.s pitch (+0x270), the server.s minus ours
	};
	const Stats& stats() const { return m_stats; }

private:
	struct Snapshot {
		int32_t move = 0;
		net::PlayerMove input;
		net::MoveInputState inputState; // after the move
		game::SoldierControl control;
		physics::SoldierBody body;
		float battery = -1;
		bool stepped = false; // a predicted state (moves sent before the soldier carry only their input)
		float kickPitch = 0, kickTurn = 0; // our recoil on the move's tick (step), stepped again with it
	};
	void tick(const net::PlayerMove& move, float kickPitch, float kickTurn);
	void apply(const net::NetworkableState& state, const net::Vec3f& feet);

	const game::GameWorld& m_round;
	int m_team = 0;
	uint32_t m_object = 0;
	bool m_active = false;
	game::SoldierControl m_control;
	physics::SoldierBody m_body;
	net::MoveInputState m_input;
	float m_battery = -1;
	float m_batteryRate = 0;
	bool m_dead = false; // the last record's soldier had no health left
	std::deque<Snapshot> m_history; // the moves after the last record's, oldest first
	int32_t m_lastMove = -1;
	Stats m_stats;
};

// The vehicle a joined client drives, predicted the same way: the
// driver's moves step the client's own copy of it (GameWorld::LoneVehicle,
// the round's vehicle physics for one body against the ground and the
// static objects), and a record of the driver's seat (its ghost's groups in
// mode 3: the root's SimpleObject state, 0x005ffec0 with mode 3: the
// position, the orientation, the velocity and the angular velocity) puts
// the state remembered for its move where the server's differs and steps
// the later moves again. The engines' and wheels' own state (the rpm, the
// gear, the springs and the wheels' spin) isn't in the record and stays the
// client's. The exe's replay steps whatever the control object is, so a
// vehicle's tree too (see SoldierPrediction above).
class VehiclePrediction {
public:
	explicit VehiclePrediction(game::GameWorld& round) : m_round(round) { m_input.seated = true; }

	// Starts predicting a vehicle of this template from the server's
	// state after `lastMove` (`position` the record's), the moves sent
	// since then on top. False when the template has no vehicle physics.
	bool start(const world::ObjectTemplate* vehicle, int32_t lastMove, const net::NetworkableState& root,
		const net::Vec3f& position);
	void stop();
	bool active() const { return m_vehicle != nullptr; }
	const world::ObjectTemplate* vehicleTemplate() const { return m_template; }

	void step(const net::PlayerMove& move);
	void reconcile(int32_t lastMove, const net::NetworkableState& root, const net::Vec3f& position);

	net::Vec3f position() const;
	net::Vec3f velocity() const;
	physics::Mat3 rotation() const;

	using Stats = SoldierPrediction::Stats;
	const Stats& stats() const { return m_stats; }

private:
	struct Snapshot {
		int32_t move = 0;
		net::PlayerMove input;
		net::MoveInputState inputState;
		float lastLookPitch = 0;
		game::GameWorld::LoneVehicle::State state;
		bool stepped = false;
	};
	void tick(const net::PlayerMove& move);
	void apply(const net::NetworkableState& root, const net::Vec3f& position);

	game::GameWorld& m_round;
	const world::ObjectTemplate* m_template = nullptr;
	std::unique_ptr<game::GameWorld::LoneVehicle> m_vehicle;
	net::MoveInputState m_input;
	float m_lastLookPitch = 0;
	std::deque<Snapshot> m_history;
	Stats m_stats;
};

// A record's orientation (the SimpleObject's quaternion, written from the
// object's yaw/pitch/roll by HostedGame) as the rigid body's rotation.
physics::Mat3 rotationFromQuaternion(const net::Quat& q);

} // namespace dice::hfe::host
