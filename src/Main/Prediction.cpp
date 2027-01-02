#include "Prediction.h"

#include "Game/GameWorld.h"
#include "World/ObjectTemplate.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace dice::hfe::host {

namespace {

constexpr float kTick = 1.0f / 30.0f;
constexpr size_t kHistory = 128; // moves remembered past the last record (four seconds)

float setting(const world::ObjectTemplate* t, const char* key)
{
	if (!t) {
		return 0;
	}
	const auto it = t->settings().find(key);
	return it == t->settings().end() ? 0.0f : static_cast<float>(std::atof(it->second.c_str()));
}

} // namespace

void SoldierPrediction::start(const world::ObjectTemplate* soldier, int32_t lastMove, const net::NetworkableState& state,
	const net::Vec3f& feet)
{
	m_control = {};
	m_body = {};
	m_battery = -1;
	m_dead = false;
	// As GameWorld::stepSoldier sets a spawned soldier up: the stamina from
	// the template (0x00645790) and the jump's loss, the static objects'
	// soldier collision; a client runs no segment test (game logic slot
	// 0x144 is the server's).
	m_control.stamina().configure(setting(soldier, "sprintDissipationTime"), setting(soldier, "sprintRecoverTime"),
		setting(soldier, "sprintLimit"));
	m_control.jumpLoss = setting(soldier, "sprintLossAtJump");
	// Lying (the soldier's pose, mask 0x20): a squad spawn where only lying
	// fits stays down until our stance toggle asks otherwise, as the server's.
	if ((state.mask & 0x20) && state.soldierValues[0] == static_cast<int>(game::SoldierPose::Prone)) {
		m_control.holdProne();
	}
	m_body.world = &m_round.staticCollision();
	m_body.server = false;
	m_body.frictionOf = [this](uint32_t own, uint32_t other) { return m_round.soldierFriction(own, other); };
	m_active = true;
	// The moves sent since the record's are stepped on top of it.
	const Stats before = m_stats;
	reconcile(lastMove, state, feet);
	const uint32_t replayed = m_stats.replayed;
	m_stats = before; // a start corrects nothing
	m_stats.replayed = replayed;
	++m_stats.starts;
}

net::Vec3f SoldierPrediction::feet() const
{
	return {m_body.position.x, m_body.position.y - 1.0f, m_body.position.z};
}

net::Vec3f SoldierPrediction::velocity() const { return {m_body.velocity.x, m_body.velocity.y, m_body.velocity.z}; }

void SoldierPrediction::apply(const net::NetworkableState& s, const net::Vec3f& feet)
{
	// What 0x005fcdb0 sets in mode 3: the node's position (the object's,
	// a metre under the physics origin), velocity (slot 0x5c),
	// acceleration (0x78) and velocity change (0xc8); the angles (+0x25c,
	// +0x278, +0x280, +0x270), the eased throttle and strafe (+0x264,
	// +0x260), the stamina and sprinting (PCO vtable 0x10c, 0x104).
	const uint32_t m = s.mask;
	const net::Vec3f at = (m & 1) && s.hasPosition ? s.position : feet;
	m_body.position = {at.x, at.y + 1.0f, at.z};
	if (m & 0x100) {
		m_body.velocity = {s.velocity.x, s.velocity.y, s.velocity.z};
	}
	if (m & 0x200) {
		m_body.acceleration = {s.soldierAcceleration.x, s.soldierAcceleration.y, s.soldierAcceleration.z};
	}
	if (m & 0x80000) {
		m_body.impulse = {s.soldierImpulse.x, s.soldierImpulse.y, s.soldierImpulse.z};
	}
	// The angles are raw floats on the wire: a misread record's NaN or inf
	// would stay in the look (the view's pitch, takeAimKick, and the moves
	// we send from it) after good records came again. Kept as they were.
	const auto finite = [](float v) { return std::isfinite(v); };
	if ((m & 2) && finite(s.yaw)) {
		m_body.yawDegrees = s.yaw;
	}
	m_control.restore((m & 0x800) ? s.soldierLean[0] : m_control.throttle(), (m & 0x1000) ? s.soldierLean[1] : m_control.strafe(),
		(m & 4) && finite(s.pitch) ? s.pitch : m_control.twist(), (m & 8) && finite(s.roll) ? s.roll : m_control.catchUp());
	if ((m & 0x10) && finite(s.aimPitch)) {
		m_input.pitch = s.aimPitch;
	}
	if ((m & 0x8000) && s.stamina >= 0) {
		m_control.stamina().restore(s.stamina, s.sprinting);
	}
	if (m & 0x40000) {
		m_battery = s.battery;
	}
	// Its health (mask 0x40): a dead or downed soldier lies where the server
	// has him, his moves turning and moving nothing (T4: the server's body
	// still at 0 m/s for the 8 s before the revive while ours, stepped,
	// slid and was put back a metre each record).
	if ((m & 0x40) && s.hasHealth) {
		m_dead = s.health <= 0;
	}
	// The pose (mask 0x20, +0x268): T4's revive left the server's soldier
	// lying (pose 2) for the next 10 s, crawling at 0.8 m/s while ours ran
	// at 3.8 and was put back up to 0.4 m each record.
	if ((m & 0x20) && s.soldierValues[0] >= 0 && s.soldierValues[0] <= static_cast<int>(game::SoldierPose::Swim)) {
		m_control.takePose(static_cast<game::SoldierPose>(s.soldierValues[0]));
	}
}

void SoldierPrediction::tick(const net::PlayerMove& move, float kickPitch, float kickTurn)
{
	m_input.stance.prone = m_control.pose() == game::SoldierPose::Prone; // a refused press is spent
	// The recoil (0x0058a6d0): the up kick goes on +0x270 in one sum with the
	// mouse's change, which 0x005890a0 then clamps once (so it goes in before
	// soldierInputFromMove's clamp, and this tick's aim holds it); the
	// left-right kick on the turn after the zoom's look scale, so it twists the
	// look (+0x278) or turns the body as the mouse's turn does.
	if (!m_input.seated) {
		m_input.pitch += kickPitch;
	}
	m_input.lookScale = m_control.lookScale(); // the server's soldier scales the raw look (0x0058ac51)
	game::SoldierInput input = net::soldierInputFromMove(move, m_input);
	if (!m_input.seated) {
		input.turn += kickTurn;
	}
	if (!m_round.ground().height || m_dead) {
		return;
	}
	// The moving objects near it now (GameWorld::stepSoldier's broad phase).
	m_round.soldierMovers(m_body.position, m_team, 0, m_object, m_body.movers);
	// GameWorld::stepSoldier's pose rules: swimming (the response's +0xfa)
	// takes the swimming pose and stops strafing.
	if (m_body.swimming()) {
		input.pose = game::SoldierPose::Swim;
		input.strafe = 0;
	} else {
		if (input.pose == game::SoldierPose::Swim) {
			input.pose = game::SoldierPose::Stand;
		}
		input.pose = m_control.stancePose(input.pose, game::stance::waterTooDeep(m_body.position, m_round.ground()), input.jump);
		const game::SoldierPose previous = m_control.pose();
		if ((previous == game::SoldierPose::Prone && input.pose != previous)
			|| (previous == game::SoldierPose::Crouch && input.pose == game::SoldierPose::Stand)) {
			if (!m_body.hasStanceClearance(static_cast<int>(input.pose))) {
				input.pose = previous;
				input.jump = false;
			}
		}
	}
	m_body.stance = static_cast<int>(input.pose);
	m_control.sprintStrafe = m_round.sprintStrafe();
	m_control.update(input, m_body, kTick);
	if (m_battery >= 0) {
		m_battery = std::min(1.0f, m_battery + m_batteryRate * kTick);
	}
	m_body.step(kTick, m_round.ground());
}

SoldierPrediction::Feel SoldierPrediction::step(const net::PlayerMove& move, float kickPitch, float kickTurn)
{
	const Feel before {onGround(), swimming(), m_control.getUpTime(), m_control.pose() == game::SoldierPose::Prone};
	if (m_active) {
		tick(move, kickPitch, kickTurn);
		++m_stats.steps;
	} else {
		m_input.lookScale = m_control.lookScale();
		net::soldierInputFromMove(move, m_input); // the keys held, as the server's
		kickPitch = kickTurn = 0;
	}
	// Without a soldier the moves are kept too: the first record's move is
	// one of them, and those after it are stepped on top of its state.
	m_history.push_back({move.index, move, m_input, m_control, m_body, m_battery, m_active, kickPitch, kickTurn});
	while (m_history.size() > kHistory) {
		m_history.pop_front();
	}
	return before;
}

void SoldierPrediction::reconcile(int32_t lastMove, const net::NetworkableState& state, const net::Vec3f& feet)
{
	if (!m_active) {
		return;
	}
	++m_stats.records;
	const net::Vec3f before = this->feet();
	m_lastMove = lastMove;
	while (!m_history.empty() && m_history.front().move < lastMove) {
		m_history.pop_front();
	}
	const bool known = !m_history.empty() && m_history.front().move == lastMove;
	m_stats.lastErrorKnown = false;
	if (known && m_history.front().stepped) {
		// The state that move left, corrected by the server's. It stays
		// remembered. (The server writes one record a move taken,
		// 0x00582cd0's +0x20e8; the ticks it steps the last move again
		// with none waiting come in the next move's record.)
		const Snapshot& at = m_history.front();
		const net::Vec3f server = (state.mask & 1) && state.hasPosition ? state.position : feet;
		m_stats.lastErrorKnown = true;
		m_stats.lastErrorPosition = {server.x - at.body.position.x, server.y - (at.body.position.y - 1.0f),
			server.z - at.body.position.z};
		m_stats.lastErrorVelocity = (state.mask & 0x100)
			? net::Vec3f {state.velocity.x - at.body.velocity.x, state.velocity.y - at.body.velocity.y,
				  state.velocity.z - at.body.velocity.z}
			: net::Vec3f {};
		m_stats.lastErrorYaw = (state.mask & 2) ? std::remainder(state.yaw - at.body.yawDegrees, 360.0f) : 0.0f;
		m_stats.lastErrorTwist = (state.mask & 4) ? state.pitch - at.control.twist() : 0.0f;
		m_stats.lastErrorPitch = (state.mask & 0x10) ? state.aimPitch - at.inputState.pitch : 0.0f;
		m_control = at.control;
		m_body = at.body;
		m_input = at.inputState;
		m_battery = at.battery;
	} else if (!known) {
		++m_stats.unknownMoves; // the server's state, and every move remembered on top of it
	}
	apply(state, feet);
	if (known) {
		Snapshot& at = m_history.front();
		at.control = m_control;
		at.body = m_body;
		at.inputState = m_input;
		at.battery = m_battery;
		at.stepped = true;
	}
	// The moves the server hasn't taken yet, again.
	for (size_t i = known ? 1 : 0; i < m_history.size(); ++i) {
		Snapshot& next = m_history[i];
		// Each with the zoom it was stepped with (setZoomed before step), not the record's.
		m_control.setZoomed(next.control.zoomed(), next.control.lookScale());
		tick(next.input, next.kickPitch, next.kickTurn);
		next.inputState = m_input;
		next.control = m_control;
		next.body = m_body;
		next.battery = m_battery;
		next.stepped = true;
		++m_stats.replayed;
	}
	const net::Vec3f after = this->feet();
	const float dx = after.x - before.x, dy = after.y - before.y, dz = after.z - before.z;
	m_stats.lastCorrection = std::sqrt(dx * dx + dy * dy + dz * dz);
	m_stats.maxCorrection = std::max(m_stats.maxCorrection, m_stats.lastCorrection);
	m_stats.sumCorrection += m_stats.lastCorrection;
	if (m_stats.lastCorrection > 0.01f) {
		++m_stats.corrections;
	}
}

physics::Mat3 rotationFromQuaternion(const net::Quat& q)
{
	// The column matrix R of the quaternion; the rows of physics' matrix
	// are R's columns (it acts on row vectors).
	const float x = q.x, y = q.y, z = q.z, w = q.w;
	const float r[3][3] = {
		{1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)},
		{2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)},
		{2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)},
	};
	physics::Mat3 m;
	for (int j = 0; j < 3; ++j) {
		m.rows[static_cast<size_t>(j)] = {r[0][j], r[1][j], r[2][j]};
	}
	return m;
}

bool VehiclePrediction::start(const world::ObjectTemplate* vehicle, int32_t lastMove, const net::NetworkableState& root,
	const net::Vec3f& position)
{
	m_vehicle.reset();
	m_template = vehicle;
	if (!vehicle) {
		return false;
	}
	const physics::Mat3 rotation = root.hasOrientation ? rotationFromQuaternion(root.orientation) : physics::Mat3 {};
	m_vehicle = m_round.makeLoneVehicle(*vehicle, {position.x, position.y, position.z}, rotation);
	if (!m_vehicle) {
		return false;
	}
	const Stats before = m_stats;
	reconcile(lastMove, root, position);
	const uint32_t replayed = m_stats.replayed;
	m_stats = before;
	m_stats.replayed = replayed;
	++m_stats.starts;
	return true;
}

void VehiclePrediction::stop()
{
	m_vehicle.reset();
	m_template = nullptr;
}

net::Vec3f VehiclePrediction::position() const
{
	if (!m_vehicle) {
		return {};
	}
	const physics::Vec3& p = m_vehicle->body().position;
	return {p.x, p.y, p.z};
}

net::Vec3f VehiclePrediction::velocity() const
{
	if (!m_vehicle) {
		return {};
	}
	const physics::Vec3& v = m_vehicle->body().velocity;
	return {v.x, v.y, v.z};
}

physics::Mat3 VehiclePrediction::rotation() const { return m_vehicle ? m_vehicle->body().rotation : physics::Mat3 {}; }

void VehiclePrediction::apply(const net::NetworkableState& s, const net::Vec3f& position)
{
	// What 0x005ffec0 sets on the root's physics node in mode 3: the
	// position (the record's when the group carries none), the
	// orientation, the velocity and the angular velocity.
	physics::RigidBody& body = m_vehicle->body();
	const net::Vec3f at = s.hasPosition ? s.position : position;
	body.position = {at.x, at.y, at.z};
	if (s.hasOrientation) {
		body.rotation = rotationFromQuaternion(s.orientation);
	}
	if (s.hasVelocity) {
		body.velocity = {s.velocity.x, s.velocity.y, s.velocity.z};
	}
	if (s.hasAngularVelocity) {
		body.angularVelocity = {s.angularVelocity.x, s.angularVelocity.y, s.angularVelocity.z};
	}
}

void VehiclePrediction::tick(const net::PlayerMove& move)
{
	// The server's driver: the move as the soldier's input
	// (net::soldierInputFromMove), the seat's inputs from it
	// (GameWorld::driverInput: no EMP or damage scaling on the client),
	// one tick of the vehicle.
	const game::SoldierInput input = net::soldierInputFromMove(move, m_input);
	m_round.stepLoneVehicle(*m_vehicle, game::GameWorld::driverInput(input, 1, m_lastLookPitch), kTick);
	m_lastLookPitch = input.aimPitch;
}

void VehiclePrediction::step(const net::PlayerMove& move)
{
	if (m_vehicle) {
		tick(move);
		++m_stats.steps;
	} else {
		const game::SoldierInput input = net::soldierInputFromMove(move, m_input);
		m_lastLookPitch = input.aimPitch;
	}
	Snapshot snapshot;
	snapshot.move = move.index;
	snapshot.input = move;
	snapshot.inputState = m_input;
	snapshot.lastLookPitch = m_lastLookPitch;
	snapshot.stepped = m_vehicle != nullptr;
	if (m_vehicle) {
		snapshot.state = m_vehicle->save();
	}
	m_history.push_back(std::move(snapshot));
	while (m_history.size() > kHistory) {
		m_history.pop_front();
	}
}

void VehiclePrediction::reconcile(int32_t lastMove, const net::NetworkableState& root, const net::Vec3f& position)
{
	if (!m_vehicle) {
		return;
	}
	++m_stats.records;
	const net::Vec3f before = this->position();
	while (!m_history.empty() && m_history.front().move < lastMove) {
		m_history.pop_front();
	}
	const bool known = !m_history.empty() && m_history.front().move == lastMove;
	if (known && m_history.front().stepped) {
		const Snapshot& at = m_history.front();
		m_vehicle->restore(at.state);
		m_input = at.inputState;
		m_lastLookPitch = at.lastLookPitch;
	} else if (!known) {
		++m_stats.unknownMoves;
	}
	apply(root, position);
	if (known) {
		Snapshot& at = m_history.front();
		at.state = m_vehicle->save();
		at.inputState = m_input;
		at.lastLookPitch = m_lastLookPitch;
		at.stepped = true;
	}
	for (size_t i = known ? 1 : 0; i < m_history.size(); ++i) {
		Snapshot& next = m_history[i];
		tick(next.input);
		next.inputState = m_input;
		next.lastLookPitch = m_lastLookPitch;
		next.state = m_vehicle->save();
		next.stepped = true;
		++m_stats.replayed;
	}
	const net::Vec3f after = this->position();
	const float dx = after.x - before.x, dy = after.y - before.y, dz = after.z - before.z;
	m_stats.lastCorrection = std::sqrt(dx * dx + dy * dy + dz * dz);
	m_stats.maxCorrection = std::max(m_stats.maxCorrection, m_stats.lastCorrection);
	m_stats.sumCorrection += m_stats.lastCorrection;
	if (m_stats.lastCorrection > 0.01f) {
		++m_stats.corrections;
	}
}

} // namespace dice::hfe::host
