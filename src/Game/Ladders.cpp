// Ladders (BF2/Game/Objects: the Ladder object 0x0059fb00, vtable
// 0x009678c8, and the LadderContainer 0x0059dec0, class 0x9c46, vtable
// 0x009673d8). The soldier response knows nothing of ladders: a soldier who
// touches one (the ladder's collision callback, slot 43, 0x0059fd40) facing
// it is seated in a LadderContainer the game spawns at the ladder, which
// then moves itself up and down by the throttle (slot 42, 0x0059f6b0) and
// puts the soldier off at the ends (0x0059e210, 0x0059e820).
//
// The tweakables (named by 0x004238a0's registrations, 0x008e1607 on):
// offset-top 0.36, soldier-start-getoff 1.8, top-exit-offset and
// exit-offset 0.75, bottom-marginal 0.05, skid-speed-mod 4, climb-speed-mod
// 0.045, water-limit 1.2, getoff-speed-mod 1.15, soldier-dist 0.6,
// down-angle-limit 35.
//
// The rays (0x0059ed10) that stop the container or put the soldier off on
// the way, the bottom's ray down (0x0059d550), the jump key (PIAction)
// that leaves the ladder anywhere and the soldier's place in the container
// (the LadderContainer template's seat, 0/1/0), the climbing animation
// (0x0059f380) and the camera (LadderContainerCamera, 0x0059e730) are
// rewritten; not the nudge (slot 103).
#include "GameWorld.h"

#include "Physics/MaterialManager.h"
#include "World/Object.h"
#include "World/ObjectTemplateManager.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace dice::hfe::game {

using physics::Vec3;

namespace {

constexpr float kOffsetTop = 0.36f;      // offset-top (0x00a69c1c)
constexpr float kStartGetOff = 1.8f;     // soldier-start-getoff (0x00a69c04)
constexpr float kExitOffset = 0.75f;     // top-exit-offset, exit-offset (0x00a69c10, 0x00a69c14)
constexpr float kBottomMarginal = 0.05f; // bottom-marginal (0x00a69bfc)
constexpr float kSkidSpeed = 4.0f;       // skid-speed-mod (0x00a69c08)
constexpr float kClimbSpeed = 0.045f;    // climb-speed-mod (0x00a69c4c): per tick at 30 Hz
constexpr float kWaterLimit = 1.2f;      // water-limit (0x00a69c20)
constexpr float kGetOffSpeed = 1.15f;    // getoff-speed-mod (0x00a69c48)
constexpr float kSoldierDistance = 0.6f; // soldier-dist (0x00a69c34)
constexpr float kDownAngle = 35.0f;      // down-angle-limit (0x00a69c00), degrees
constexpr float kOriginOverFeet = 1.01f; // 0x0059e820's exit height
constexpr float kDownRay = 0.2f;         // ladder-down-ray-mag (0x00a69c50)
constexpr float kDownRaySkid = 0.3f;     // ladder-down-ray-mag-skid (0x00a69c28)
constexpr float kUpRay = 1.7f;           // ladder-up-ray-mag-skid (0x00a69c18)
constexpr float kGetOffRayMin = 0.3f;    // ladder-getoff-ray-min (0x00a69c38)
constexpr float kLadderStepSize = 0.3f;  // ladder-step-size (0x00a69c30)
constexpr float kEndCameraOffset = 0.4f; // ladder-end-camera-offset (0x00a69c2c)
// LadderContainerCamera (DummyObjects.con): setPosition 0/1.5/-0.4,
// setMinRotation -130/-60/0, setMaxRotation 140/60/0.
const Vec3 kCameraOffset {0, 1.5f, -0.4f};
constexpr float kCameraMinYaw = -130, kCameraMaxYaw = 140, kCameraPitch = 60;

float length(const Vec3& v) { return std::sqrt(physics::lengthSquared(v)); }

} // namespace

// 0x0059d550 (once): the top at the soldier box's highest point; the bottom
// at its lowest, but no lower than the terrain or 1.2 m under the water.
void GameWorld::measureLadder(Ladder& ladder) const
{
	if (ladder.measured) {
		return;
	}
	ladder.measured = true;
	ladder.top = ladder.position.y + ladder.boxMax.y;
	ladder.bottom = ladder.position.y + ladder.boxMin.y;
	if (m_hasWater) {
		ladder.bottom = std::max(ladder.bottom, m_waterLevel - kWaterLimit);
	}
	if (m_ground.height) {
		ladder.bottom = std::max(ladder.bottom, m_ground.height(ladder.position.x, ladder.position.z));
	}
	// The ray down where the soldier hangs (soldier-dist behind the
	// ladder's axis, along -z) from the top to the bottom, against the
	// objects (collision manager slot 0x68, filter 0x100 / 8; the ladder's
	// own faces left out): what it meets is the bottom, 0.01 over it; or,
	// for an object with a water material (its template's flag 2,
	// 0x005f7ce0), 1.2 under it if that is higher.
	const Vec3& forward = ladder.rotation.rows[2];
	const Vec3 at = ladder.position - forward * kSoldierDistance;
	physics::CollisionWorld::Hit hit {};
	if (m_collision.raycast({at.x, ladder.top, at.z}, {at.x, ladder.bottom, at.z}, hit, ladder.owner)) {
		const physics::Material* material = m_materials ? m_materials->find(hit.material) : nullptr;
		if (material && material->hasWaterPhysics) {
			ladder.bottom = std::max(ladder.bottom, hit.point.y - kWaterLimit);
		} else {
			ladder.bottom = hit.point.y + 0.01f;
		}
	}
}

// Where the soldier sits in the container: the LadderContainer template's
// seatInformation (0/1/0), in the container's frame (the ladder's
// rotation, at the container's height).
Vec3 GameWorld::ladderSeat() const
{
	if (const world::ObjectTemplate* container = m_templates.find("LadderContainer")) {
		const auto info = container->settings().find("seatInformation");
		if (info != container->settings().end()) {
			char name[128] = {};
			Vec3 at;
			if (std::sscanf(info->second.c_str(), "%127s %f/%f/%f", name, &at.x, &at.y, &at.z) == 4) {
				return at;
			}
		}
	}
	return {0, 1, 0};
}

// 0x0059ed10: rays from `p` (the container's new place, or a soldier
// getting on: its origin) against the objects (the ladder's own faces
// left out), `back` 0.75 m (ladder-exit-offset) against the way the ladder
// (or the soldier) faces. Going down or skidding (or without a
// container): a ray down 0.2 m (0.3 skidding) from p + back, else one from
// p along back; either meeting something gives 1 (put off there). Going
// up (or without a container): a ray up 0.2 m from p + back + 1.7 m
// (without a container from p + back, 1.9 m), else one from 1.7 m over p
// along back; either meeting something gives 2 (stay). Otherwise within
// 1.8 m of the top (soldier-start-getoff): the container's soldier
// fitting at the top's exit goes on (0); else a ray from the ladder's
// axis, s = max(0.3, 1 - the way left / 1.8) over the top, forward by
// 0.75 x s plus 0.75 meeting something gives 2.
int GameWorld::ladderRays(const Ladder& ladder, const Vec3& p, const Vec3& back, bool container, bool up, bool down,
	bool skid) const
{
	physics::CollisionWorld::Hit hit {};
	const auto ray = [&](const Vec3& from, const Vec3& way) { return m_collision.raycast(from, from + way, hit, ladder.owner); };
	int result = 0;
	if (!container || down || skid) {
		const float reach = skid ? kDownRaySkid : kDownRay;
		if (ray(p + back, {0, -reach, 0}) || ray(p, back)) {
			result = 1;
		}
	}
	if (!container || up) {
		const Vec3 start = p + back + Vec3 {0, container ? kUpRay : 0.0f, 0};
		const float reach = container ? 0.2f : kUpRay + 0.2f;
		const bool blocked = ray(start, {0, reach, 0}) || ray(p + Vec3 {0, kUpRay, 0}, back);
		if (blocked) {
			return 2;
		}
		const float left = ladder.top - p.y;
		if (kStartGetOff > 0 && left < kStartGetOff) {
			const Vec3& forward = ladder.rotation.rows[2];
			if (container) {
				Vec3 exit = ladder.position + forward * kExitOffset;
				exit.y = ladder.top + forward.y * kExitOffset;
				if (soldierFits(exit + Vec3 {0, kOriginOverFeet, 0}, SoldierPose::Stand, 0)) {
					return result;
				}
			}
			const float s = std::max(kGetOffRayMin, 1.0f - left / kStartGetOff);
			const Vec3 from {ladder.position.x, ladder.top + s, ladder.position.z};
			if (ray(from, forward * (s * kExitOffset) - back)) {
				result = 2;
			}
		}
	}
	return result;
}

// 0x0059fd40: a soldier touching the ladder's box gets on when, above its
// bottom, it faces the ladder within 60 degrees from either side, looks up
// (or, within 1.2 m of the top, down by 35 degrees or more) and fits where
// it would be put off sideways.
bool GameWorld::tryLadder(Player& player, SoldierInput& input)
{
	const Vec3 origin = player.body.position;
	const float yaw = player.body.yawDegrees * 3.14159265f / 180.0f;
	const Vec3 facing {std::sin(yaw), 0, std::cos(yaw)};
	const float pitch = -input.aimPitch; // looking down positive (0x004a6b80)
	for (size_t i = 0; i < m_ladders.size(); ++i) {
		Ladder& ladder = m_ladders[i];
		const Vec3 local = ladder.rotation.untransform(origin - ladder.position);
		const float r = physics::soldier::kRadius + 0.05f; // its spheres touching the ladder's mesh
		if (local.x < ladder.boxMin.x - r || local.x > ladder.boxMax.x + r || local.z < ladder.boxMin.z - r
			|| local.z > ladder.boxMax.z + r || local.y - 1.0f > ladder.boxMax.y
			|| local.y - 1.0f + physics::soldier::kHeight < ladder.boxMin.y) {
			continue;
		}
		measureLadder(ladder);
		if (origin.y < ladder.bottom) {
			continue;
		}
		const Vec3& forward = ladder.rotation.rows[2];
		const Vec3 towards = ladder.position - origin;
		const float l = length(towards);
		const bool front = l > 0 && physics::dot(towards * (1.0f / l), forward) > 0;
		const float along = physics::dot(facing, forward);
		if (!((front && along >= 0.5f) || (!front && along <= -0.5f))) {
			continue;
		}
		const float at = std::max(std::min(origin.y - 1.0f, ladder.top), ladder.bottom + kBottomMarginal);
		const bool nearTop = ladder.top - kWaterLimit < at;
		if (nearTop ? pitch < kDownAngle : pitch >= 0) {
			continue;
		}
		// Under the terrain or 1.2 m under the water there (0x0059e210 with
		// neither way; not near the top), or the rays (no container) meeting
		// anything: not on.
		if (!nearTop && m_ground.height) {
			float floor = m_ground.height(origin.x, origin.z);
			if (m_hasWater) {
				floor = std::max(floor, m_waterLevel - kWaterLimit);
			}
			if (origin.y < floor) {
				continue;
			}
		}
		if (ladderRays(ladder, origin, facing * -kExitOffset, false, false, false, false) != 0) {
			continue;
		}
		const Vec3 side = Vec3 {ladder.position.x, at, ladder.position.z} - forward * kExitOffset
			+ Vec3 {0, kOriginOverFeet, 0};
		if (!soldierFits(side, SoldierPose::Stand, 0)) {
			continue;
		}
		// 0x0059fbf0: seated in the container at the ladder.
		player.ladder = static_cast<int>(i);
		player.ladderY = at;
		player.ladderLook = 0;
		player.ladderSpeed = 0;
		player.body.velocity = {};
		return true;
	}
	return false;
}

// 0x0059f6b0: the container climbs by the throttle, 0.045 m a tick (1.35
// m/s), 1.15 times as fast within 1.8 m of the top; looking down by 35
// degrees or more turns the throttle round, and sprinting down skids at 4
// times. Past the top less 0.36 going up, under the bottom going down, or
// under the terrain or 1.2 m under the water, the soldier is put off
// (if it fits there; else the container stays).
void GameWorld::climbLadder(Player& player, SoldierInput& input, float seconds)
{
	if (player.ladder < 0 || static_cast<size_t>(player.ladder) >= m_ladders.size()) {
		player.ladder = -1;
		return;
	}
	Ladder& ladder = m_ladders[static_cast<size_t>(player.ladder)];
	measureLadder(ladder);
	const Vec3& forward = ladder.rotation.rows[2];
	const auto seat = [&] {
		if (player.ladder >= 0) {
			player.body.position = Vec3 {ladder.position.x, player.ladderY, ladder.position.z}
				+ ladder.rotation.transform(ladderSeat());
			player.body.yawDegrees = std::atan2(forward.x, forward.z) * 57.29578f;
		}
	};
	// The jump key (the container's +0x460, PIAction): off anywhere, 0.75 m
	// back, if the soldier fits there.
	if (input.jump && leaveLadder(player, 3)) {
		return;
	}
	const float yBefore = player.ladderY;
	const auto speedOut = [&] { player.ladderSpeed = seconds > 0 ? (player.ladderY - yBefore) / seconds : 0.0f; };
	// The camera's yaw (PIMouseLookX, 250 degrees a second at most).
	player.ladderLook = std::clamp(player.ladderLook + std::clamp(input.turn, -250 * seconds, 250 * seconds),
		kCameraMinYaw, kCameraMaxYaw);
	const float pitch = -input.aimPitch;
	float sign = pitch >= kDownAngle ? -1.0f : 1.0f;
	float in = std::clamp(input.throttle, -1.0f, 1.0f);
	// 0x0059f1f0: sprinting (either input) while going down, short of the top: a skid.
	if ((input.sprint || input.altSprint) && player.ladderY <= ladder.top - kStartGetOff && sign * in < 0) {
		in = kSkidSpeed;
		sign = -1;
	}
	const bool skid = in == kSkidSpeed;
	const bool up = sign * in > 0, down = sign * in < 0;
	const float k = player.ladderY > ladder.top - kStartGetOff ? kGetOffSpeed : 1.0f;
	const float y = player.ladderY + in * sign * kClimbSpeed * seconds * 30.0f * k;
	// 0x0059e210.
	int mode = 0;
	float floor = m_ground.height ? m_ground.height(ladder.position.x, ladder.position.z) : -1e9f;
	if (m_hasWater) {
		floor = std::max(floor, m_waterLevel - kWaterLimit);
	}
	if (y > ladder.top - kOffsetTop && up) {
		mode = 1;
	} else if (y < ladder.bottom - kBottomMarginal && down) {
		mode = 2;
	} else if (y < floor) {
		mode = 3;
	}
	if (mode != 0) {
		leaveLadder(player, mode);
		seat();
		return;
	}
	// The rays (0x0059ed10): 0 the container moves (slot 0x80), 1 the
	// soldier is put off where it is (mode 3), 2 it stays.
	const int rays = ladderRays(ladder, {ladder.position.x, y, ladder.position.z}, forward * -kExitOffset, true, up,
		down, skid);
	if (rays == 0) {
		player.ladderY = y;
	} else if (rays == 1) {
		leaveLadder(player, 3);
	}
	speedOut();
	seat();
}

// The climb's pose (0x0059f380, from the container's update slot 40,
// 0x0059fac0): the LadderContainer's seat system
// (Objects/Common/Ladder/animationSystemHandles.inc: message 1
// normal_climb's climb, 3p_climbup; message 2 getoff_climb's climbgetoff,
// 3p_climbendofladderhandles; the skid, 3p_climbdownfast, on the up value
// at -3 or less) at a phase the height sets, not the time: within 1.8 m
// (soldier-start-getoff) of the top the get-off at 1 - (top - y) / 1.8,
// else the climb at (y - bottom) / (2 x ladder-step-size 0.3), wrapped
// past 1 (0.6 m a cycle); still, the pose holds. The soldier hands the
// seat system its own vertical speed (0x005ef250 -> 0x008b99a0): 1.35 m/s
// climbing, 4 times that down a skid. The first-person system has no
// ladder states.
std::string GameWorld::ladderAnimationPath() const
{
	if (const world::ObjectTemplate* container = m_templates.find("LadderContainer")) {
		if (const auto it = container->settings().find("seatAnimationSystem"); it != container->settings().end()) {
			return it->second;
		}
	}
	return "Objects/Common/Ladder/animationSystemHandles.inc";
}

void GameWorld::ladderPoseInput(const Ladder& ladder, float y, float upSpeed, anim::AnimationInput& in, float& phase)
{
	if (kStartGetOff > 0 && ladder.top - kStartGetOff < y) {
		in.messages = 2;
		phase = 1 - (ladder.top - y) / kStartGetOff;
	} else {
		in.messages = 1;
		phase = (y - ladder.bottom) / (2 * kLadderStepSize);
		if (phase > 1) {
			phase -= std::floor(phase);
		}
	}
	in.upSpeed = upSpeed;
}

// 0x0059ebf0: the container's height (the soldier's 0xc378 object, its
// matrix's y) less the ladder's bottom (+0x198), over the ladder's length
// (+0x18c: its box's height, 0x0059d550), clamped to 0..1 (0x00402dd0).
float GameWorld::ladderFraction(const Ladder& ladder, float y)
{
	const float length = ladder.boxMax.y - ladder.boxMin.y;
	return length > 0 ? std::clamp((y - ladder.bottom) / length, 0.0f, 1.0f) : 0.0f;
}

// 0x0059ec80: the fraction times the length over the bottom.
float GameWorld::ladderHeight(const Ladder& ladder, float fraction)
{
	return fraction * (ladder.boxMax.y - ladder.boxMin.y) + ladder.bottom;
}

void GameWorld::poseOnLadder(Player& player, world::Object& soldier, float seconds)
{
	const Ladder& ladder = m_ladders[static_cast<size_t>(player.ladder)];
	const std::string path = ladderAnimationPath();
	if (player.seatAnimationPath != path) {
		player.seatAnimationPath = path;
		player.seatAnimation.reset();
		if (m_loadAnimationSystem && m_animationSystems) {
			if (const anim::AnimationSystemTemplate* system = m_loadAnimationSystem(path)) {
				player.seatAnimation = std::make_unique<anim::AnimationState>(*m_animationSystems, *system);
			}
		}
		if (player.skeleton) {
			player.pose = anim::setupPose(*player.skeleton);
		}
	}
	if (world::Object* held = player.weaponObject ? m_objects.find(player.weaponObject) : nullptr) {
		held->setHidden(true); // put away (0x005878b0)
	}
	if (!player.seatAnimation || !player.skeleton) {
		return;
	}
	anim::AnimationInput in;
	float phase = 0;
	ladderPoseInput(ladder, player.ladderY, player.ladderSpeed, in, phase);
	player.seatAnimation->setTimeOverride(phase);
	player.seatAnimation->update(in, seconds);
	std::vector<bool> touched;
	player.seatAnimation->apply(*player.skeleton, player.pose, touched);
	player.worldPose = anim::worldMatrices(*player.skeleton, player.pose);
	(void)soldier;
}

bool GameWorld::ladderView(int id, LadderView& view) const
{
	const Player* player = findPlayer(id);
	if (!player || player->ladder < 0 || static_cast<size_t>(player->ladder) >= m_ladders.size()) {
		return false;
	}
	const Ladder& ladder = m_ladders[static_cast<size_t>(player->ladder)];
	const Vec3 container {ladder.position.x, player->ladderY, ladder.position.z};
	const Vec3& forward = ladder.rotation.rows[2];
	const float ladderYaw = std::atan2(forward.x, forward.z) * 57.29578f;
	const physics::Mat3 turn = physics::Mat3::fromYawPitchRoll({ladderYaw, 0, 0});
	view.position = container + turn.transform(kCameraOffset);
	// 0x0059e730 (the Inside camera's 0x00610620, through the seat's slot
	// 0x140): past the get-off height the camera moves on along the
	// container's forward by ladder-end-camera-offset (0.4) x (1 - cos(the
	// metres over it, as radians)).
	const float over = player->ladderY - (ladder.top - kStartGetOff);
	if (over > 0) {
		view.position = view.position + turn.rows[2] * (kEndCameraOffset * (1 - std::cos(over)));
	}
	view.yaw = ladderYaw + player->ladderLook;
	view.pitch = std::clamp(player->input.aimPitch, -kCameraPitch, kCameraPitch);
	return true;
}

// 0x0059e820 / 0x0059ea20: the ends' exits (1 the top: over it, 0.75 m on
// the ladder's front side; 2 the bottom: 0.75 m back; 3 anywhere: 0.75 m
// back from the container), the origin 1.01 m over the point, if the
// soldier fits there (then 0x0059d440 ends the container).
bool GameWorld::leaveLadder(Player& player, int mode)
{
	const Ladder& ladder = m_ladders[static_cast<size_t>(player.ladder)];
	const Vec3& forward = ladder.rotation.rows[2];
	Vec3 at;
	if (mode == 1) {
		at = ladder.position + forward * kExitOffset;
		at.y = ladder.top + forward.y * kExitOffset;
	} else if (mode == 2) {
		at = ladder.position - forward * kExitOffset;
		at.y = ladder.bottom - forward.y * kExitOffset;
	} else {
		at = Vec3 {ladder.position.x, player.ladderY, ladder.position.z} - forward * kExitOffset;
	}
	const Vec3 origin = at + Vec3 {0, kOriginOverFeet, 0};
	if (!soldierFits(origin, SoldierPose::Stand, 0)) {
		return false;
	}
	player.body.position = origin;
	player.body.velocity = {};
	player.ladder = -1;
	player.seatAnimation.reset(); // the container's system goes with it
	player.seatAnimationPath.clear();
	if (player.skeleton) {
		player.pose = anim::setupPose(*player.skeleton);
	}
	return true;
}

bool GameWorld::onLadder(int id) const
{
	const Player* player = findPlayer(id);
	return player && player->ladder >= 0;
}

bool GameWorld::weaponHidden(int id) const
{
	const Player* player = findPlayer(id);
	return player && player->weapon && player->weapon->hidden() && !player->detonatorDrawn;
}

bool GameWorld::zoomUpgrade(int id) const
{
	const Player* player = findPlayer(id);
	return player && player->zoomUpgrade;
}

bool GameWorld::squadReportAbility(int id, int& revealTime, bool& showCloaked) const
{
	const Player* player = findPlayer(id);
	if (!player) {
		return false;
	}
	revealTime = player->hudRevealTime;
	showCloaked = player->hudShowCloaked;
	return true;
}

std::string GameWorld::radioFilter(int id) const
{
	const Player* player = findPlayer(id);
	const world::Object* vehicle = player && player->vehicle ? m_objects.find(player->vehicle) : nullptr;
	if (!vehicle || !vehicle->objectTemplate()) {
		return {};
	}
	const world::ObjectTemplate* control = vehicle->objectTemplate();
	if (player->seat > 0) {
		const auto seats = const_cast<GameWorld*>(this)->vehicleSeats(player->vehicle); // its layout cache
		const world::ObjectTemplate* seat = static_cast<size_t>(player->seat) < seats.size()
			? m_templates.find(seats[static_cast<size_t>(player->seat)].name)
			: nullptr;
		if (seat && seat->typeName() == "PlayerControlObject") {
			control = seat;
		}
	}
	// The PlayerControlObject's soundFilter row (0x004fd04b, executor
	// 0x004fd14e; the other template classes' row 0x004ded1d).
	const auto filter = control->settings().find("soundFilter");
	return filter != control->settings().end() ? filter->second : std::string();
}

bool GameWorld::firstPersonEffects(uint32_t object) const
{
	const Player* player = m_player;
	if (!player || !player->alive || player->vehicle != object) {
		return false;
	}
	const auto never = [](const world::ObjectTemplate* t) {
		const auto it = t ? t->settings().find("neverDrawAs1p") : decltype(t->settings().end()) {};
		return t && it != t->settings().end() && std::atoi(it->second.c_str()) != 0;
	};
	const world::Object* vehicle = m_objects.find(object);
	if (!vehicle || never(vehicle->objectTemplate())) {
		return false;
	}
	if (player->seat > 0) {
		const auto seats = const_cast<GameWorld*>(this)->vehicleSeats(object); // its layout cache
		if (static_cast<size_t>(player->seat) < seats.size()
			&& never(m_templates.find(seats[static_cast<size_t>(player->seat)].name))) {
			return false;
		}
	}
	return true;
}

bool GameWorld::ladderInReach(int id, float radius) const
{
	const Player* player = findPlayer(id);
	if (!player || !player->alive || player->vehicle) {
		return false;
	}
	for (const Ladder& ladder : m_ladders) {
		if (physics::lengthSquared(ladder.position - player->body.position) <= radius * radius) {
			return true;
		}
	}
	return false;
}

} // namespace dice::hfe::game
