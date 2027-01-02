#include "PlayerCamera.h"

#include "HudWorld.h"

#include "Game/Bots.h"
#include "Game/GameWorld.h"
#include "Render/RenderMath.h"
#include "World/Object.h"
#include "World/ObjectTemplateManager.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <sstream>

namespace dice::hfe {

namespace {

// BF2142_INPUT_TRACE: the weapon input and reload animation traces, read once at startup.
const bool kInputTrace = std::getenv("BF2142_INPUT_TRACE") != nullptr;

constexpr float kDegrees = 3.14159265f / 180.0f;

float number(const world::ObjectTemplate& t, const std::string& key, float otherwise)
{
	const auto it = t.settings().find(key);
	return it != t.settings().end() ? static_cast<float>(std::atof(it->second.c_str())) : otherwise;
}

std::string text(const world::ObjectTemplate& t, const std::string& key)
{
	const auto it = t.settings().find(key);
	return it != t.settings().end() ? it->second : std::string();
}

bool vec3(const std::string& value, float out[3])
{
	return std::sscanf(value.c_str(), "%f/%f/%f", &out[0], &out[1], &out[2]) == 3;
}

render::Mat4 placement(const world::Vec3& position, const world::Vec3& rotation)
{
	return render::Mat4::yawPitchRoll(rotation.x, rotation.y, rotation.z) *
		render::Mat4::translation({position.x, position.y, position.z});
}

// The view's yaw and pitch (radians) of a world matrix's forward row.
void anglesOf(const render::Mat4& m, float& yaw, float& pitch)
{
	const float x = m.at(2, 0), y = m.at(2, 1), z = m.at(2, 2);
	yaw = std::atan2(x, z);
	pitch = std::asin(std::clamp(y, -1.0f, 1.0f));
}

// The matrix's roll about its forward axis, as render::Camera::view turns the
// world's up about the view axis: the angle from the level up (the world's up
// off the forward axis) to the matrix's own up. A seat camera fixed to a
// banking hull rolls with it, so the cockpit stays put on screen.
float rollOf(const render::Mat4& m)
{
	const float kx = m.at(2, 0), ky = m.at(2, 1), kz = m.at(2, 2);
	float u0x = -kx * ky, u0y = 1 - ky * ky, u0z = -kz * ky; // (0,1,0) - k k.y
	const float len = std::sqrt(u0x * u0x + u0y * u0y + u0z * u0z);
	if (len < 1e-4f) {
		return 0; // looking straight up or down: no level up to measure from
	}
	u0x /= len, u0y /= len, u0z /= len;
	const float sx = ky * u0z - kz * u0y, sy = kz * u0x - kx * u0z, sz = kx * u0y - ky * u0x; // k x u0
	const float ux = m.at(1, 0), uy = m.at(1, 1), uz = m.at(1, 2);
	return std::atan2(ux * sx + uy * sy + uz * sz, ux * u0x + uy * u0y + uz * u0z);
}

// RendDX9's setFov (0x10066ac0): for a = height / width of 0.8 or more
// (5:4 and squarer) the vertical field of view shrinks to keep 4:3's
// width (fov x a x 4/3); under 0.05625 (the binary's constant) x a x 16/9;
// in between (4:3 to 16:9) it is kept and the view widens.
float aspectFov(float fov, float aspect)
{
	const float a = aspect > 0 ? 1.0f / aspect : 0.75f;
	if (a >= 0.8f) {
		return fov * a * (4.0f / 3.0f);
	}
	if (a <= 0.05625f) {
		return fov * a * (16.0f / 9.0f);
	}
	return fov;
}

bool isCamera(const world::ObjectTemplate& t)
{
	return t.typeName() == "Camera";
}

game::camera::Frame frameOf(const render::Mat4& m)
{
	game::camera::Frame f;
	for (int r = 0; r < 3; ++r) {
		f.rotation.rows[static_cast<size_t>(r)] = {m.at(r, 0), m.at(r, 1), m.at(r, 2)};
	}
	f.position = {m.at(3, 0), m.at(3, 1), m.at(3, 2)};
	return f;
}

game::camera::Vec3 vec3Of(const std::string& value, game::camera::Vec3 fallback)
{
	float v[3];
	return vec3(value, v) ? game::camera::Vec3 {v[0], v[1], v[2]} : fallback;
}

// An object's bounding radius (slot 0x90, the hierarchy's): the rewrite
// takes a vehicle's box (its collision LOD's farthest corner) and 1 m for
// anything else (a soldier).
float radiusOf(game::GameWorld& round, uint32_t object)
{
	for (const auto& v : round.vehicleList()) {
		if (v.object == object) {
			const auto far = [](const physics::Vec3& a) { return std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z); };
			return std::max(far(v.boxMin), far(v.boxMax));
		}
	}
	return 1.0f;
}

// A soldier hanging under his own parachute (not a pod): its seat has no
// camera, and retail keeps that view first person.
bool soldierParachute(game::GameWorld& round, uint32_t vehicle)
{
	const world::Object* object = vehicle ? round.objects().find(vehicle) : nullptr;
	const world::ObjectTemplate* t = object ? object->objectTemplate() : nullptr;
	return t && t->typeName() == "Parachute" && number(*t, "isPod", 0) == 0;
}

} // namespace

PlayerCamera::PlayerCamera(game::GameWorld& round, anim::AnimationSystems& systems, Loader load)
	: m_round(round), m_systems(systems), m_load(std::move(load)), m_effects(round.templates())
{
}

PlayerCamera::~PlayerCamera() = default;

bool PlayerCamera::kitSeat(const Me& me) const
{
	if (!me.vehicle || me.seat < 0) {
		return false;
	}
	const auto seats = m_round.vehicleSeats(me.vehicle);
	return static_cast<size_t>(me.seat) < seats.size() && m_round.passengerWeapon(seats[static_cast<size_t>(me.seat)]);
}

// Whether the soldier's own first-person systems run (arms and the weapon in
// hand). Retail's soldier update (0x0058d350) puts the local soldier in his
// first-person view (+0x2f0 = 0, 0x005f0f20) whenever the player looks
// through the Inside view (player slot 0x1bc, 0x00591510); being seated
// doesn't change that. It hides him altogether (updateFlags(0, 2)) only
// with no item in hand, a disabled one, a weapon put away (+0x3e9) or a
// GenericFireArm with setHideFirstPerson (template +0x2c4). So a rider
// under his own parachute keeps his weapon in view. The rewrite runs them
// on foot, in a passenger-weapon seat and under a soldier's parachute.
bool PlayerCamera::soldierFirstPerson(const Me& me) const
{
	return !me.vehicle || kitSeat(me) || soldierParachute(m_round, me.vehicle);
}

bool PlayerCamera::current(Me& me) const
{
	if (m_remote) {
		Remote remote;
		if (!m_remote(remote)) {
			return false;
		}
		me.alive = remote.alive;
		me.soldier = remote.soldier;
		me.weapon = remote.weapon;
		me.kit = remote.kit;
		me.soldierTemplate = remote.soldierTemplate;
		me.weaponTemplate = remote.weaponTemplate;
		me.origin = {remote.feet[0], remote.feet[1] + 1.0f, remote.feet[2]};
		me.velocity = remote.velocity;
		me.bodyYaw = me.yaw = remote.yaw;
		me.aimPitch = remote.aimPitch;
		me.stance = remote.stance;
		me.firing = remote.firing;
		me.reloading = remote.reloading;
		me.vehicle = remote.vehicle;
		me.seat = remote.seat;
		me.zoomLevel = remote.zoomLevel;
		me.reloads = remote.reloads;
		if (remote.weaponRun) {
			me.shotsKnown = true;
			me.shots = remote.shots;
			me.rounds = remote.rounds;
		}
		return true;
	}
	game::GameWorld::PlayerInfo info;
	if (!m_round.playerInfo(self(), info)) {
		return false;
	}
	// The local player's soldier, or a followed player's (setSubject).
	const world::Object* soldier = m_subject < 0 ? m_round.player()
		: info.alive                             ? m_round.objects().find(info.soldier)
												 : nullptr;
	const physics::SoldierBody* body = m_subject < 0 ? m_round.playerBody() : m_round.soldierBody(m_subject);
	if (!soldier || !body) {
		return false;
	}
	if (m_subject >= 0 && m_zoomOf) {
		me.zoomLevel = m_zoomOf(m_subject);
	}
	me.alive = info.alive;
	me.soldier = info.soldier;
	me.weapon = info.weapon;
	me.kit = info.kit;
	me.vehicle = info.vehicle;
	me.seat = info.seat;
	me.soldierTemplate = soldier->objectTemplate();
	const world::Object* weapon = info.weapon ? m_round.objects().find(info.weapon) : nullptr;
	me.weaponTemplate = weapon ? weapon->objectTemplate() : nullptr;
	if (info.detonatorDrawn && me.weaponTemplate) {
		if (const auto det = me.weaponTemplate->settings().find("fire.detonatorObject");
			det != me.weaponTemplate->settings().end()) {
			if (const world::ObjectTemplate* detonator = m_round.templates().find(det->second)) {
				me.weaponTemplate = detonator;
			}
		}
	}
	me.origin = {body->position.x, body->position.y, body->position.z};
	// The first-person systems see what the third-person ones do: the
	// measured movement (GameWorld::stepAnimation).
	const physics::Vec3 moving = body->animationVelocity();
	me.velocity = {moving.x, moving.y, moving.z};
	me.bodyYaw = body->yawDegrees;
	me.yaw = info.yaw;
	me.aimPitch = info.aimPitch;
	me.stance = body->stance;
	if (const game::FireArm* firearm = m_subject < 0 ? m_round.playerWeapon() : m_round.playerWeapon(m_subject)) {
		me.reloading = firearm->reloading();
		me.thrown = firearm->settings().thrown;
		me.overheated = firearm->overheated();
		me.zoomBusy = firearm->zoomBusy();
		me.rounds = firearm->roundsInMag();
		me.fired = firearm->firedThisTick();
		me.weaponPulses = firearm->animationPulses();
		me.weaponMessages = firearm->animationMessages();
	}
	return true;
}

void PlayerCamera::resetSoldier()
{
	m_effects.releaseAnchor(kWeaponAnchor);
	m_rig.reset();
	m_soldierTemplate = nullptr;
	m_weaponTemplate = nullptr;
	m_zoom.reset();
	m_seatZoom = {};
	m_seatGun = nullptr;
	m_inSeat = false;
	m_roundsWas = -1;
	m_shotsWasKnown = false;
	m_reloadingWas = m_zoomMessageWas = m_reloadPulseNext = false;
	m_springState = {};
	m_springOffset = {};
}

struct PlayerCamera::SeatView {
	uint32_t vehicle = 0;
	const world::ObjectTemplate* seat = nullptr;
	const world::ObjectTemplate* camera = nullptr;
	render::Mat4 world;
	// The camera's frames up its tree, in the world: [0] the camera, [1]
	// its parent ... the last the vehicle (chaseParentIndex counts these).
	std::vector<render::Mat4> chain;
};

void PlayerCamera::stepShakes(float seconds)
{
	m_clock += seconds;
	// The hit shake (0x00610450 then 0x00610240's last part), started by a
	// blast's 0x005a6e70 through the player's camera, slot 0x4c: on foot
	// (the SoldierCamera is a Camera too) and in a seat.
	// (The local camera's alone: taken once a tick, not by a followed view.)
	const float hit = m_subject < 0 ? m_round.takeCameraShake() : 0.0f;
	if (hit > 0) {
		m_hitLeft = anim::kCameraHitShakeTime;
		m_hitStrength = hit;
	}
	m_hitShake = 0;
	if (m_hitLeft > 0) {
		m_hitLeft = std::max(0.0f, m_hitLeft - seconds);
		m_hitShake = anim::cameraHitShake(m_hitLeft, m_hitStrength);
	}
	SeatView seat;
	game::GameWorld::PlayerInfo me;
	const bool alive = m_round.playerInfo(self(), me) && me.alive;
	if (!alive) {
		m_hitShake = m_hitLeft = 0;
	}
	// The soldier camera's rumble (0x00610240 then, every second, 0x00611fc0
	// from the camera update 0x00612511, on every machine). The scan clears
	// the nearness, then looks only in the Inside and Nose views (+0x250 1 / 2).
	Me eye;
	if (current(eye) && eye.alive) {
		if (m_rumbleScan > 1.0f) { // 1 / *0x00a73a00
			m_rumbleNearness = 0;
			if (m_mode == game::camera::Mode::Inside || m_mode == game::camera::Mode::Nose) {
				const physics::Vec3 at {eye.origin[0], eye.origin[1] + m_eye.current, eye.origin[2]}; // origin: a metre over the feet
				m_rumbleNearness = !m_remote ? m_round.heavyVehicleNearness(at, eye.vehicle)
					: m_remoteDriven         ? m_round.heavyVehicleNearness(at, eye.vehicle, m_remoteDriven())
											 : 0.0f;
			}
			m_rumbleScan = 0;
		} else {
			m_rumbleScan += seconds;
		}
	} else {
		m_rumbleNearness = m_rumbleScan = 0;
	}
	if (m_rumbleNearness > 0) {
		m_rumblePhase += seconds * anim::kCameraProximityRate;
		if (m_rumblePhase > 1) {
			m_rumblePhase -= 1;
		}
		m_rumble = anim::cameraProximityShake(m_rumblePhase, m_rumbleNearness);
	} else {
		m_rumblePhase = m_rumble = 0;
	}
	if (!alive || !me.vehicle || !findSeatCamera(seat)) {
		m_speedShake = m_shakeTime = 0;
		m_shakeVehicle = 0;
		m_cameraRecoil = {};
		m_recoilShake = 0;
		m_lastGunShots = me.gunShots;
		return;
	}
	// The gun's camera recoil (0x00610180 on each round, taken in the
	// inside and nose views; 0x006101c0 each update).
	if (me.gunShots != m_lastGunShots && (m_mode == game::camera::Mode::Inside || m_mode == game::camera::Mode::Nose)) {
		const auto seats = m_round.vehicleSeats(me.vehicle);
		if (me.seat >= 0 && static_cast<size_t>(me.seat) < seats.size()
			&& seats[static_cast<size_t>(me.seat)].cameraRecoilSize > 0) {
			m_cameraRecoil.start(seats[static_cast<size_t>(me.seat)].cameraRecoilSpeed,
				seats[static_cast<size_t>(me.seat)].cameraRecoilSize);
		}
	}
	m_lastGunShots = me.gunShots;
	m_recoilShake = m_cameraRecoil.update(seconds);
	const world::ObjectTemplate& camera = *seat.camera;
	// The speed shake.
	const float start = number(camera, "cameraShakeStartSpeed", 0), most = number(camera, "cameraShakeMaxSpeed", 0);
	float speed = 0;
	for (const auto& v : m_round.vehicleList()) {
		if (v.object == me.vehicle) {
			speed = std::sqrt(v.velocity.x * v.velocity.x + v.velocity.y * v.velocity.y + v.velocity.z * v.velocity.z);
		}
	}
	if (start > 0 && speed > start) {
		m_shakeTime += seconds;
	}
	m_speedShake = anim::cameraSpeedShake(m_shakeTime, speed, start, most);
	m_shakeVehicle = me.vehicle;
}

float PlayerCamera::seatFov(bool inside) const
{
	SeatView seat;
	if (!findSeatCamera(seat)) {
		return 0;
	}
	return number(*seat.camera, inside ? "insideFOV" : "worldFOV", 1.1f);
}

bool PlayerCamera::insideSun(InsideSun& sun) const
{
	SeatView seat;
	if (!insideView() || !findSeatCamera(seat)) {
		return false;
	}
	const world::ObjectTemplate& c = *seat.camera;
	if (number(c, "allowInsideStaticSun", 0) == 0) {
		return false;
	}
	sun.dynamicLights = number(c, "allowInsideDynamicLights", 1) != 0;
	const auto vec = [&c](const char* name, std::array<float, 3> fallback) {
		const auto it = c.settings().find(name);
		if (it != c.settings().end()) {
			std::sscanf(it->second.c_str(), "%f/%f/%f", &fallback[0], &fallback[1], &fallback[2]);
		}
		return fallback;
	};
	sun.direction = vec("insideStaticSunDirection", sun.direction);
	sun.color = vec("insideStaticSunColor", sun.color);
	sun.ambient = vec("insideStaticSunAmbientColor", sun.ambient);
	const world::Object* vehicle = m_round.objects().find(seat.vehicle);
	const float maxHp = vehicle && vehicle->objectTemplate() ? number(*vehicle->objectTemplate(), "armor.maxHitPoints", 0) : 0;
	const float share = maxHp > 0 ? m_round.hitPoints(seat.vehicle) / maxHp : 1;
	if (share < number(c, "insideDamageThreshold", 0.15f)) {
		const float frequency = number(c, "insideDamageFrequency", 3);
		if (std::fmod(m_clock * frequency, 1.0f) < 0.5f) {
			sun.color = vec("insideStaticSunDamageColor", {1, 0, 0});
		}
	}
	return true;
}

game::camera::Ground PlayerCamera::ground() const
{
	game::camera::Ground g;
	g.terrain = [this](float x, float z) { return m_round.terrainHeight(x, z); };
	float sea = 0;
	if (m_round.waterLevel(sea)) {
		g.sea = [sea](float, float) { return sea; };
	}
	return g;
}

game::camera::ModeRules PlayerCamera::modeRules() const
{
	game::camera::ModeRules rules;
	rules.allowNoseCam = allowNoseCam;
	rules.allowExternalViews = allowExternalViews;
	SeatView seat;
	if (findSeatCamera(seat)) {
		const world::ObjectTemplate& c = *seat.camera;
		rules.inside = number(c, "CVMInside", 1) != 0;
		rules.nose = number(c, "CVMNose", 0) != 0;
		rules.chase = number(c, "CVMChase", 1) != 0;
		rules.frontChase = number(c, "CVMFrontChase", 1) != 0;
		rules.flyBy = number(c, "CVMFlyBy", 1) != 0;
		rules.trace = number(c, "CVMTrace", 0) != 0;
		rules.externTrace = number(c, "CVMExternTrace", 0) != 0;
	}
	return rules;
}

bool PlayerCamera::setMode(game::camera::Mode mode)
{
	using game::camera::Mode;
	if (mode == Mode::FirstPerson) {
		mode = Mode::Inside;
	}
	if (!game::camera::modeAllowed(mode, modeRules())) {
		return false;
	}
	// 0x00612eb0: Chase and FrontChase start over (0x006105c0), FlyBy drops
	// its points, Trace puts its point 20 m ahead.
	m_mode = mode;
	m_chase.reset();
	m_flyBy.reset();
	m_traceStarted = false;
	return true;
}

bool PlayerCamera::missileLauncherSelected() const
{
	if (m_remote) return false;
	game::GameWorld::PlayerInfo me;
	if (!m_round.playerInfo(self(), me) || !me.alive || !me.vehicle || me.seat < 0) return false;
	const auto seats = m_round.vehicleSeats(me.vehicle);
	if (static_cast<size_t>(me.seat) >= seats.size()) return false;
	const auto* weapon = m_round.templates().find(seats[static_cast<size_t>(me.seat)].weapon);
	return weapon && number(*weapon, "zoom.useProjectileCamera", 0) != 0;
}

bool PlayerCamera::selectView(int shortcut)
{
	using game::camera::Mode;
	static constexpr Mode modes[] = {Mode::Inside, Mode::Chase, Mode::FrontChase, Mode::FlyBy};
	if (shortcut < 1 || shortcut > 4) return false;
	game::GameWorld::ProjectileCamera projectile;
	if (missileLauncherSelected() || (!m_remote && m_round.projectileCamera(self(), projectile) && projectile.takeOverInput)) return false;
	Me me;
	if (!current(me) || !me.alive) return false;
	if (!me.vehicle) {
		firstPerson = true;
		return shortcut == 1;
	}
	if (soldierParachute(m_round, me.vehicle)) {
		firstPerson = true;
		return shortcut == 1;
	}
	if (!setMode(modes[shortcut - 1])) return false;
	firstPerson = shortcut == 1;
	return true;
}

void PlayerCamera::toggleMode(bool backwards)
{
	game::GameWorld::ProjectileCamera projectile;
	if (missileLauncherSelected() || (!m_remote && m_round.projectileCamera(self(), projectile) && projectile.takeOverInput)) return;
	Me me;
	const bool alive = current(me) && me.alive;
	if (!m_remote && !alive && m_spectating == Spectating::Follow) {
		nextPlayer();
		return;
	}
	if (!m_remote && !alive && m_spectating == Spectating::Death && allowFreeCam) {
		// 0x00615e00: the key picks a teammate to follow.
		nextPlayer();
		if (m_followPlayer >= 0) {
			m_spectating = Spectating::Follow;
			m_follow = {};
		}
		return;
	}
	if (alive && soldierParachute(m_round, me.vehicle)) {
		firstPerson = true;
		return;
	}
	if (alive && me.vehicle) {
		const game::camera::Mode next = game::camera::nextMode(m_mode, modeRules(), backwards);
		setMode(next);
		firstPerson = next == game::camera::Mode::Inside;
		return;
	}
	if (alive) {
		firstPerson = true; // living infantry has no external camera hotkey
		return;
	}
	firstPerson = !firstPerson || !allowExternalViews;
}

bool PlayerCamera::viewColor(std::array<float, 3>& tint, float& saturation) const
{
	SeatView seat;
	if (!findSeatCamera(seat) || number(*seat.camera, "useColorTransform", 0) == 0) {
		return false;
	}
	float c[3] = {1, 1, 1};
	vec3(text(*seat.camera, "colorTransform"), c);
	tint = {c[0], c[1], c[2]};
	saturation = number(*seat.camera, "saturation", 1);
	return true;
}

bool PlayerCamera::insideView() const
{
	if (!m_alive) {
		return false;
	}
	game::GameWorld::PlayerHandles me;
	if (!m_remote && m_round.playerHandles(self(), me) && me.vehicle) {
		game::GameWorld::ProjectileCamera round;
		return m_mode == game::camera::Mode::Inside || m_round.projectileCamera(self(), round);
	}
	return firstPerson;
}

void PlayerCamera::nextPlayer()
{
	// 0x00615ce0: the living teammates (not spectators) in the players'
	// order, the one after the followed one, else the first.
	game::GameWorld::PlayerInfo me;
	const bool joined = m_remote && m_players;
	if (joined ? !m_players->playerInfo(m_players->localPlayer(), me) : !m_round.playerInfo(self(), me)) {
		return;
	}
	int first = -1;
	bool passed = false;
	for (const auto& p : joined ? m_players->playerList() : m_round.playerList()) {
		if (p.team != me.team || !p.alive || p.id == me.id || p.spectator) {
			continue;
		}
		if (p.id == m_followPlayer) {
			passed = true;
			continue;
		}
		if (first == -1) {
			first = p.id;
		}
		if (passed) {
			m_followPlayer = p.id;
			return;
		}
	}
	if (first != -1) {
		m_followPlayer = first;
	}
}

void PlayerCamera::spectatorAction()
{
	// 0x00616110: only for the dead (the camera not attached), with
	// sv.allowFreeCam; it swaps flying free (mode 1) and mode 6.
	game::GameWorld::PlayerInfo me;
	if (m_remote || !allowFreeCam || !m_round.playerInfo(self(), me) || me.alive
		|| m_spectating == Spectating::None) {
		return;
	}
	if (m_spectating != Spectating::Free) {
		// From the view now (the matrix +0x2a0 handed over).
		m_free.position = m_external.eye;
		float yaw = 0, pitch = 0;
		game::camera::anglesOf(m_external, yaw, pitch);
		m_free.yaw = yaw / kDegrees;
		m_free.pitch = pitch / kDegrees;
		m_spectating = Spectating::Free;
		return;
	}
	// setMode 6 with no object (0x00615f10): the kept one (+0x198) again,
	// else the next teammate; none, and it stays free.
	if (m_deathObject && m_round.objects().find(m_deathObject)) {
		const world::Object* o = m_round.objects().find(m_deathObject);
		game::camera::deathStart(m_death, {o->position().x, o->position().y, o->position().z},
			game::camera::normalized(m_external.at - m_external.eye), radiusOf(m_round, m_deathObject));
		m_spectating = Spectating::Death;
		return;
	}
	nextPlayer();
	if (m_followPlayer >= 0) {
		m_spectating = Spectating::Follow;
		m_follow = {};
	}
}

int PlayerCamera::toggleSpectatorCamera()
{
	if (!spectator) {
		return 0;
	}
	if (m_spectating == Spectating::Free && (!m_remote || m_players)) {
		nextPlayer();
		if (m_followPlayer >= 0) {
			m_spectating = Spectating::Follow;
			m_follow = {};
			return 6;
		}
		return 1;
	}
	if (m_spectating != Spectating::Free) {
		m_free.position = m_external.eye;
		float yaw = 0, pitch = 0;
		game::camera::anglesOf(m_external, yaw, pitch);
		m_free.yaw = yaw / kDegrees;
		m_free.pitch = pitch / kDegrees;
		m_spectating = Spectating::Free;
	}
	return 1;
}

namespace {

// The followed player's view (0x00614d00 from his frame: his vehicle's, else
// his soldier camera's at the eye).
game::camera::Look followLookOf(game::GameWorld& round, game::camera::FollowState& state,
	const game::GameWorld::PlayerInfo& other, const game::camera::Ground& g)
{
	using namespace game::camera;
	Frame frame;
	const uint32_t object = other.vehicle ? other.vehicle : other.soldier;
	const world::Object* o = object ? round.objects().find(object) : nullptr;
	if (other.vehicle && o) {
		frame.rotation = Mat3::fromYawPitchRoll({o->rotation().x, o->rotation().y, o->rotation().z});
		frame.position = {o->position().x, o->position().y, o->position().z};
	} else {
		// Its soldier camera: at the eye, turned by the look.
		frame.rotation = Mat3::fromYawPitchRoll({other.yaw, -other.aimPitch, 0});
		frame.position = {other.position.x, other.position.y + 1.47f, other.position.z};
	}
	const Vec3 velocity = other.velocity;
	return follow(state, frame, radiusOf(round, object), &velocity, g);
}

} // namespace

int PlayerCamera::self() const
{
	return m_subject >= 0 ? m_subject : m_round.localPlayer();
}

void PlayerCamera::setSubject(int player, std::function<int(int)> zoomOf)
{
	m_zoomOf = std::move(zoomOf);
	if (player == m_subject) {
		return;
	}
	// Another player: his soldier, weapon and seat from the start, as a
	// spawn's (the deploy plays), and none of the last one's shakes.
	m_subject = player;
	resetSoldier();
	m_alive = false;
	m_mode = game::camera::Mode::Inside;
	m_modeVehicle = 0;
	m_modeSeat = -1;
	firstPerson = spawnFirstPerson = true;
	m_speedShake = m_hitShake = m_shakeTime = m_hitLeft = m_hitStrength = 0;
	m_cameraRecoil = {};
	m_recoilShake = 0;
	m_rumblePhase = m_rumbleNearness = m_rumbleScan = m_rumble = 0;
	m_lastGunShots = 0;
	m_shakeVehicle = 0;
	m_reloadsKnown = false;
	m_recoilForce = m_recoilNow = 0;
	m_lastShotTick = -1000;
}

void PlayerCamera::direct(const game::camera::Look& look, float fovY, bool cut, std::vector<uint32_t> hidden)
{
	m_directedPrevious = cut || !m_directed ? look : m_directedLook;
	m_directedLook = look;
	m_directedFov = fovY;
	m_directedHidden = std::move(hidden);
	m_directed = true;
}

void PlayerCamera::stepViews(float seconds)
{
	using namespace game::camera;
	m_hasExternal = false;
	if (m_directed) {
		// --director: its shot over every other view.
		m_external = m_directedLook;
		m_externalFov = m_directedFov;
		m_externalRoll = 0;
		m_lastLook = m_external;
		m_hasExternal = true;
		return;
	}
	if (m_remote) {
		// A joined game's views stay the first person and the chase; a
		// spectator flies the free camera (following another needs the
		// ghosts' players, which the remote view doesn't take).
		if (!spectator && m_players) {
			// Our own death, as the local round's: the death camera on the object we controlled
			// (the exe's PlayerDead handler runs on the client too: 0x004b6630 case 10 -> 0x004cd390).
			game::GameWorld::PlayerInfo own;
			if (m_players->playerInfo(m_players->localPlayer(), own)) {
				if (own.alive) {
					m_lastControlObject = own.vehicle ? own.vehicle : own.soldier;
					m_spectating = Spectating::None;
				} else if (m_lastControlObject) {
					const world::Object* o = m_round.objects().find(m_lastControlObject);
					if (m_spectating != Spectating::Death) {
						const float yaw = own.yaw * kDegrees, pitch = own.aimPitch * kDegrees;
						const Vec3 at = o ? Vec3 {o->position().x, o->position().y, o->position().z} : own.position;
						deathStart(m_death, at, {std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)},
							radiusOf(m_round, m_lastControlObject));
						m_spectating = Spectating::Death;
					}
					Vec3 body;
					if (o) {
						body = {o->position().x, o->position().y, o->position().z};
					}
					m_external = death(m_death, o ? &body : nullptr, nullptr, seconds, ground());
					m_lastLook = m_external;
					m_externalFov = m_baseFov;
					m_hasExternal = true;
					return;
				}
			}
		}
		Remote r;
		if (spectator && !(m_remote(r) && r.alive) && m_spectating == Spectating::Follow && m_players) {
			// Following another player: his ghost's place and look, as the
			// local round's (0x00614d00); gone, the next one, else free.
			game::GameWorld::PlayerInfo other;
			if (!m_players->playerInfo(m_followPlayer, other) || !other.alive) {
				const int was = m_followPlayer;
				m_followPlayer = -1;
				nextPlayer();
				if (m_followPlayer < 0 || m_followPlayer == was || !m_players->playerInfo(m_followPlayer, other)) {
					m_followPlayer = -1;
					m_free.position = m_lastLook.eye;
					m_spectating = Spectating::Free;
				}
			}
			if (m_spectating == Spectating::Follow) {
				m_external = followLookOf(m_round, m_follow, other, ground());
				m_lastLook = m_external;
				m_externalFov = m_baseFov;
				m_hasExternal = true;
				return;
			}
		}
		if (spectator && !(m_remote(r) && r.alive)) {
			if (m_spectating != Spectating::Free) {
				m_free.position = m_lastLook.eye;
				m_spectating = Spectating::Free;
			}
			game::camera::freeMove(m_free, m_freeInput, seconds, ground());
			m_freeInput.turnDegrees = m_freeInput.pitchDegrees = 0;
			m_external = game::camera::freeLook(m_free);
			m_externalFov = m_baseFov;
			m_hasExternal = true;
		}
		return;
	}
	game::GameWorld::PlayerInfo me;
	if (!m_round.playerInfo(self(), me) || (m_subject >= 0 && !me.alive)) {
		return; // (a followed player dead: whoever follows him places the view)
	}
	const Ground g = ground();
	if (me.alive) {
		m_spectating = Spectating::None;
		m_followPlayer = -1;
		m_deathObject = 0;
		m_lastControlObject = me.vehicle ? me.vehicle : me.soldier;
		SeatView seat;
		if (!me.vehicle || !findSeatCamera(seat)) {
			// A seat's Chase/FlyBy choice is local to that seat. Once the
			// living soldier leaves it, restore the configured on-foot view;
			// otherwise the stale seat choice leaves infantry in the debug
			// third-person path even though infantry has no camera toggle.
			if (!me.vehicle && m_modeVehicle) {
				firstPerson = spawnFirstPerson;
			}
			m_modeVehicle = 0;
			if (soldierParachute(m_round, me.vehicle)) {
				firstPerson = true; // retail: no third person under a parachute
				m_modeVehicle = me.vehicle; // so landing restores the configured view
			}
			m_modeSeat = -1;
			m_mode = Mode::Inside;
			const float yaw = me.yaw * kDegrees, pitch = me.aimPitch * kDegrees;
			m_lastLook.eye = {me.position.x, me.position.y + 1.0f + m_eye.current, me.position.z};
			m_lastLook.at = m_lastLook.eye
				+ Vec3 {std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
			return;
		}
		if (me.vehicle != m_modeVehicle || me.seat != m_modeSeat) {
			// A new seat: Inside (its camera is set up so on entering), or
			// Chase for a third-person player.
			m_modeVehicle = me.vehicle;
			m_modeSeat = me.seat;
			m_mode = Mode::Inside;
			// A ToggleCameraComp's startCameraViewMode (0x005db260: the
			// camera's slot 0x18) wins over the player's choice.
			const auto seats = m_round.vehicleSeats(me.vehicle);
			const int forced = static_cast<size_t>(me.seat) < seats.size() && seats[static_cast<size_t>(me.seat)].startCameraId >= 0
				? seats[static_cast<size_t>(me.seat)].startCameraViewMode
				: -1;
			if (forced >= static_cast<int>(Mode::Inside) && forced <= static_cast<int>(Mode::Trace)
				&& setMode(static_cast<Mode>(forced))) {
			} else if (!firstPerson ? !setMode(Mode::Chase) : !setMode(Mode::Inside)) {
				setMode(nextMode(Mode::Inside, modeRules()));
			}
		} else if (!modeAllowed(m_mode, modeRules())) {
			setMode(Mode::Inside);
		}
		m_flyBy.clock += seconds;
		const Frame camera = frameOf(seat.world);
		const Frame parent = seat.chain.size() > 1 ? frameOf(seat.chain[1]) : camera;
		const Frame root = frameOf(seat.chain.back());
		const world::ObjectTemplate& c = *seat.camera;
		Vec3 velocity;
		for (const auto& v : m_round.vehicleList()) {
			if (v.object == me.vehicle) {
				velocity = v.velocity;
			}
		}
		const float radius = radiusOf(m_round, me.vehicle);
		Look look;
		switch (m_mode) {
		case Mode::Nose: look = nose(camera, parent.rotation, vec3Of(text(c, "nosePos"), {})); break;
		case Mode::Chase:
		case Mode::FrontChase: {
			ChaseSettings settings;
			settings.distance = number(c, "chaseDistance", -1);
			settings.angle = number(c, "chaseAngle", 0.3f);
			settings.offset = vec3Of(text(c, "chaseOffset"), {});
			settings.stiffness = number(c, "followStiffness", 1);
			const int index = static_cast<int>(number(c, "chaseParentIndex", -1));
			const Frame chaseParent = index == -1 ? root
				: frameOf(seat.chain[static_cast<size_t>(std::min<int>(index, static_cast<int>(seat.chain.size()) - 1))]);
			look = chase(m_chase, settings, chaseParent, root.position, radius, m_mode == Mode::FrontChase, seconds, g);
			break;
		}
		case Mode::FlyBy: look = flyBy(m_flyBy, camera.position, root, velocity, radius, g); break;
		case Mode::Trace: {
			if (!m_traceStarted) {
				traceStart(m_trace, camera.position, parent);
				m_traceStarted = true;
			}
			// The player's slot 0x338 player (its killer) while it lives.
			game::GameWorld::PlayerInfo other;
			Vec3 at;
			const bool target = me.killer >= 0 && m_round.playerInfo(me.killer, other) && other.alive;
			if (target) {
				at = other.position;
			}
			look = trace(m_trace, camera.position, parent, target ? &at : nullptr);
			break;
		}
		default:
			look.eye = camera.position;
			look.at = camera.position + camera.forward();
			break;
		}
		m_lastLook = look;
		if (m_mode != Mode::Inside) {
			m_external = look;
			m_externalFov = number(c, "worldFOV", 1.1f); // 0x00610150
			// The nose view is the camera's own matrix moved by nosePos
			// (0x00610800: its slot 0x78 world matrix copied), so it banks
			// with the hull; Chase and FrontChase look at the root with the
			// world's up (0x006108e0 -> lookAt 0x006ae080 with (0, 1, 0)), so
			// they stay level. enhanced.chaseRoll (not retail, asked for by
			// the user) banks a flying vehicle's chase views too.
			const game::Vehicle* flier = m_subject < 0 ? m_round.playerVehicleState() : m_round.vehicle(me.vehicle);
			const bool chaseBanks = chaseRoll() && (m_mode == Mode::Chase || m_mode == Mode::FrontChase) && flier && flier->flies();
			m_externalRoll = m_mode == Mode::Nose || chaseBanks ? rollOf(seat.chain.back()) : 0.0f;
			m_hasExternal = true;
		}
		return;
	}
	// Dead: the death camera starts on the object the player was in (the
	// death 0x004cd390: setMode 6 with the player's control object).
	if (m_spectating == Spectating::None && spectator) {
		// A spectator starts flying free where the view is.
		m_free.position = m_lastLook.eye;
		m_spectating = Spectating::Free;
	}
	if (m_spectating == Spectating::None) {
		if (!m_alive || !m_lastControlObject) {
			return; // never spawned yet: the before-spawn camera
		}
		m_deathObject = m_lastControlObject;
		const world::Object* o = m_round.objects().find(m_deathObject);
		const Vec3 at = o ? Vec3 {o->position().x, o->position().y, o->position().z} : m_lastLook.eye;
		deathStart(m_death, at, normalized(m_lastLook.at - m_lastLook.eye), radiusOf(m_round, m_deathObject));
		m_spectating = Spectating::Death;
	}
	Look look;
	if (m_spectating == Spectating::Follow) {
		game::GameWorld::PlayerInfo other;
		if (!m_round.playerInfo(m_followPlayer, other) || !other.alive) {
			const int was = m_followPlayer;
			m_followPlayer = -1;
			nextPlayer();
			if (m_followPlayer < 0 || m_followPlayer == was) {
				m_followPlayer = -1;
				m_spectating = Spectating::Death;
			}
		}
	}
	if (m_spectating == Spectating::Follow) {
		game::GameWorld::PlayerInfo other;
		m_round.playerInfo(m_followPlayer, other);
		look = followLookOf(m_round, m_follow, other, g);
	} else if (m_spectating == Spectating::Free) {
		freeMove(m_free, m_freeInput, seconds, g);
		m_freeInput.turnDegrees = m_freeInput.pitchDegrees = 0;
		look = freeLook(m_free);
	} else {
		const world::Object* o = m_deathObject ? m_round.objects().find(m_deathObject) : nullptr;
		Vec3 body, killer;
		if (o) {
			body = {o->position().x, o->position().y, o->position().z};
		}
		game::GameWorld::PlayerInfo other;
		const bool hasKiller = me.killer >= 0 && m_round.playerInfo(me.killer, other) && other.alive;
		if (hasKiller) {
			const world::Object* k = m_round.objects().find(other.vehicle ? other.vehicle : other.soldier);
			killer = k ? Vec3 {k->position().x, k->position().y, k->position().z} : other.position;
		}
		look = death(m_death, o ? &body : nullptr, hasKiller ? &killer : nullptr, seconds, g);
	}
	m_external = look;
	m_externalFov = m_baseFov;
	m_hasExternal = true;
}

bool PlayerCamera::externalView(View& view, float aspect) const
{
	if (!m_hasExternal) {
		return false;
	}
	if (m_directed) {
		// Between the last two ticks (the objects are drawn so too).
		const float a = std::clamp(m_blendAlpha, 0.0f, 1.0f);
		game::camera::Look look;
		look.eye = m_directedPrevious.eye + (m_directedLook.eye - m_directedPrevious.eye) * a;
		look.at = m_directedPrevious.at + (m_directedLook.at - m_directedPrevious.at) * a;
		view.position = {look.eye.x, look.eye.y, look.eye.z};
		game::camera::anglesOf(look, view.yaw, view.pitch);
		view.fovY = aspectFov(m_directedFov, aspect);
		view.roll = 0;
		return true;
	}
	view.position = {m_external.eye.x, m_external.eye.y, m_external.eye.z};
	game::camera::anglesOf(m_external, view.yaw, view.pitch);
	// The nose view through a zoomed seat gun: the player's field of view.
	const bool zoomable = m_inSeat && m_mode == game::camera::Mode::Nose && m_seatGun && m_seatZoom.settings.present();
	view.fovY = aspectFov(zoomable ? m_seatZoom.fov.current : m_externalFov, aspect);
	view.roll = m_externalRoll;
	return true;
}


void PlayerCamera::stepSeatZoom(const Me& me, bool altPressed, float seconds)
{
	const world::ObjectTemplate* gun = nullptr;
	if (me.vehicle) {
		// (A joined game's seat too: its gun's zoom is the client's own, the
		// firearm's DefaultZoomComp on the client; the server keeps none.)
		const auto seats = m_round.vehicleSeats(me.vehicle);
		if (me.seat >= 0 && static_cast<size_t>(me.seat) < seats.size()) {
			gun = m_round.templates().find(seats[static_cast<size_t>(me.seat)].weapon);
		}
	}
	m_inSeat = me.vehicle != 0 && !kitSeat(me);
	// The seat camera's own field of view (slot 0x58 of the active camera,
	// 0x00610150: insideFOV in the inside view, else worldFOV).
	const float camera = m_inSeat && gun ? seatFov(m_mode == game::camera::Mode::Inside) : 0.0f;
	const float base = camera > 0 ? camera : m_baseFov;
	if (gun != m_seatGun) {
		// Another seat, gun or none: a new zoom component at level 0.
		m_seatGun = gun;
		m_seatZoom.reset(game::zoomSettingsOf(gun), base);
	}
	const game::FireArm* firearm = gun ? m_round.gun(me.vehicle, me.seat) : nullptr;
	const bool looking = m_mode == game::camera::Mode::Inside || m_mode == game::camera::Mode::Nose;
	const int levelWas = m_seatZoom.state.level();
	const bool pressed = altPressed && !duckingDisablesInput();
	m_seatZoom.step(pressed, firearm && firearm->reloading(), looking, base, seconds,
		firearm && firearm->overheated(), firearm && firearm->zoomBusy());
	if (pressed && gun && m_seatZoom.state.level() != levelWas) {
		m_round.zoomSound(m_round.localPlayer(), gun->name()); // 0x005c0da0; a reload's zoom-out is silent
	}
}

void PlayerCamera::tick(float seconds)
{
	m_effects.update(seconds);
	stepShakes(seconds);
	stepViews(seconds);
	++m_tick; // the game's tick counter (0x00666090)
	m_recoilNow = 0;
	const bool altPressed = std::exchange(m_altFirePending, false);
	Me me;
	if (!current(me) || !me.alive || !me.soldierTemplate) {
		if (m_alive) {
			resetSoldier();
		}
		m_alive = false;
		return;
	}
	if (kInputTrace && (altPressed || me.fired || me.reloading != m_reloadingWas || m_tick % 30 == 0)) {
		const auto* gun = m_subject < 0 ? m_round.playerWeapon() : m_round.playerWeapon(m_subject);
		std::printf("input-trace tick=%d weapon=%s rounds=%d mags=%d reload=%d busy=%d alt=%d zoom=%d vehicle=%u seat=%d mode=%d first=%d\n",
			m_tick, me.weaponTemplate ? me.weaponTemplate->name().c_str() : "none", me.rounds, gun ? gun->magsLeft() : -99,
			me.reloading, me.zoomBusy, altPressed, zoomLevel(), me.vehicle, me.seat, static_cast<int>(m_mode), firstPerson);
	}
	const bool spawned = !m_alive;
	m_alive = true;
	if (missileLauncherSelected() && m_mode != game::camera::Mode::Inside) {
		setMode(game::camera::Mode::Inside);
		firstPerson = true;
	}
	if (spawned) {
		// A seat's Chase/FlyBy choice or the death camera's toggle left this false; every new soldier starts in the configured view.
		firstPerson = spawnFirstPerson;
	}
	// The soldier: its first-person skeleton and system, its camera's field
	// of view and start (the soldier's first child camera, 0x005890a0).
	const world::ObjectTemplate* soldierTemplate = me.soldierTemplate;
	if (spawned || soldierTemplate != m_soldierTemplate) {
		resetSoldier();
		m_soldierTemplate = soldierTemplate;
		const std::string skeletonPath = text(*soldierTemplate, "skeleton1P");
		const anim::Skeleton* skeleton = skeletonPath.empty() ? nullptr : m_systems.skeleton(skeletonPath);
		const std::string systemPath = text(*soldierTemplate, "animationSystem1P");
		const anim::AnimationSystemTemplate* system = systemPath.empty() || !m_load ? nullptr : m_load(systemPath);
		if (skeleton) {
			m_rig = std::make_unique<anim::FirstPersonRig>(m_systems, *skeleton, system);
		}
		for (int pose = 0; pose < 3; ++pose) {
			float p[3];
			if (vec3(text(*soldierTemplate, "poseCameraPosition." + std::to_string(pose)), p)) {
				m_eye.poses[pose] = p[1]; // x and z are dropped (0x005c0c70)
			}
		}
		m_baseFov = game::soldierCameraFov(m_round.templates(), soldierTemplate);
		m_cameraStart = 0;
		for (const world::ChildTemplate& child : soldierTemplate->children()) {
			const world::ObjectTemplate* t = m_round.templates().find(child.name);
			if (t && isCamera(*t)) {
				m_cameraStart = child.position.y;
				break;
			}
		}
		m_eye.current = m_cameraStart;
		if (m_subject >= 0) {
			// A followed player is already up: the eye at his pose (the local
			// soldier's drops from the camera's start as he spawns).
			m_eye.current = m_eye.poses[me.vehicle ? 1 : std::clamp(me.stance, 0, 2)];
		}
		m_fov.set(m_baseFov, 0);
		m_lastYaw = me.yaw;
		m_lastPitch = me.aimPitch;
	}
	// The held weapon: its first-person system, zoom and muzzle flash.
	const world::ObjectTemplate* weaponTemplate = me.weaponTemplate;
	if (weaponTemplate != m_weaponTemplate) {
		m_reloadingWas = m_zoomMessageWas = m_reloadPulseNext = false;
		m_shotsWasKnown = false;
		m_weaponTemplate = weaponTemplate;
		const std::string systemPath = weaponTemplate ? text(*weaponTemplate, "animationSystem1P") : std::string();
		if (m_rig) {
			m_rig->setWeapon(systemPath.empty() || !m_load ? nullptr : m_load(systemPath));
		}
		m_zoomSettings = {};
		m_muzzles.clear();
		m_zoomMuzzles.clear();
		m_weaponBundles.clear();
		m_recoil = {};
		m_recoilGraph.clear();
		m_lastShotTick = -1000;
		if (weaponTemplate) {
			const auto& has = weaponTemplate->components();
			if (std::find(has.begin(), has.end(), "SoldierBasedRecoilComp") != has.end()) {
				m_recoil.hasRecoilForce = number(*weaponTemplate, "recoil.hasRecoilForce", 0) != 0;
				m_recoil.goBackOnRecoil = number(*weaponTemplate, "recoil.goBackOnRecoil", 1) != 0;
				m_recoil.zoomModifier = number(*weaponTemplate, "recoil.zoomModifier", 1);
				m_recoil.graphFrameCount = static_cast<int>(number(*weaponTemplate, "recoil.recoilGraphFrameCount", 8));
				m_recoil.graphExponent = number(*weaponTemplate, "recoil.recoilGraphExponent", 2);
				m_recoil.graphTotalMovement = number(*weaponTemplate, "recoil.recoilGraphTotalMovement", 2);
				m_recoilGraph = m_recoil.graph();
				m_recoilForceUp = game::RandomDistribution::parse(text(*weaponTemplate, "recoil.recoilForceUp"));
			}
			// The effect bundles its events start, anywhere in its tree.
			const std::function<void(const world::ObjectTemplate&, std::array<float, 3>, int)> bundles =
				[&](const world::ObjectTemplate& t, std::array<float, 3> at, int depth) {
					if (depth > 8) {
						return;
					}
					for (const world::ChildTemplate& child : t.children()) {
						const world::ObjectTemplate* c = m_round.templates().find(child.name);
						if (!c) {
							continue;
						}
						const std::array<float, 3> place {at[0] + child.position.x, at[1] + child.position.y,
							at[2] + child.position.z};
						if (c->typeName() == "EffectBundle") {
							std::string start = text(*c, "setStartOnEffects");
							if (start.empty()) {
								start = text(*c, "startOnEffects");
							}
							const uint32_t bits = static_cast<uint32_t>(std::strtoul(start.c_str(), nullptr, 10));
							if (bits != 0) {
								m_weaponBundles.push_back({c->name(), place, bits});
							}
							continue;
						}
						bundles(*c, place, depth + 1);
					}
				};
			bundles(*weaponTemplate, {0, 0, 0}, 0);
			m_zoomSettings = game::zoomSettingsOf(weaponTemplate);
			m_muzzles = game::fireBundles(m_round.templates(), *weaponTemplate);
			m_zoomMuzzles = game::fireBundles(m_round.templates(), *weaponTemplate, true);
		}
		m_zoom = {}; // the new weapon's zoom component (its fine tuning too)
		m_fov.set(m_baseFov, 0);
		m_roundsWas = -1;
	}
	const bool reloading = me.reloading;
	const int rounds = me.rounds;
	// Audio and first-person effects follow the same accepted-shot tick.
	// Magazine deltas miss the first shot and guns whose ammo is unlimited.
	bool fired = m_remote ? m_roundsWas >= 0 && rounds >= 0 && rounds < m_roundsWas : me.fired;
	m_roundsWas = rounds;
	if (!m_remote || !me.shotsKnown) {
		m_shotsWasKnown = false;
	}
	if (m_remote && me.shotsKnown) {
		// Our own soldier's weapon as the client runs it (its rate of fire,
		// fire mode, magazine and reload; GameWorld::remoteWeapon): a new
		// round is a shot. A new weapon (or soldier) starts its count again.
		fired = m_shotsWasKnown && me.shots > m_shotsWas;
		m_shotsWas = me.shots;
		m_shotsWasKnown = true;
	} else if (m_remote && me.firing && weaponTemplate) {
		// A joined game's shots without the client's weapon: the held fire
		// input fires at the weapon's rate (fire.roundsPerMinute).
		const float perMinute = number(*weaponTemplate, "fire.roundsPerMinute", 600);
		const int interval = std::max(1, static_cast<int>(1800.0f / std::max(perMinute, 1.0f)));
		if (m_tick - m_lastRemoteShot >= interval) {
			fired = true;
			m_lastRemoteShot = m_tick;
		}
	}
	// A shot's recoil force (0x005dd3f0): recoilForceUp, times zoomModifier
	// while zoomed in (0x005dd090).
	if (fired && m_recoil.hasRecoilForce && (!me.vehicle || kitSeat(me))) {
		m_recoilForce = m_recoilForceUp.sample(m_random) * (m_zoom.level() > 0 ? m_recoil.zoomModifier : 1.0f);
		m_lastShotTick = m_tick;
	}
	if (m_recoil.hasRecoilForce) {
		m_recoilNow = anim::recoilAt(m_recoilGraph, m_tick - m_lastShotTick, m_recoilForce);
	}
	// The zoom: the alternate fire's press steps it (0x005da670), a reload
	// zooms out (0x005da630); the player's field of view follows over
	// zoomDelay (0x005da3f0 -> 0x00591740).
	// A followed player's reload seen only as a count (a joined game's
	// player state, mask 0x10000): each new one starts the reload.
	const bool countedReload = m_reloadsKnown && me.reloads != m_reloadsWas;
	m_reloadsWas = me.reloads;
	m_reloadsKnown = true;
	if ((!me.vehicle || kitSeat(me)) && m_zoomSettings.present()) {
		const int step = std::exchange(m_itemStep, 0);
		if (me.zoomLevel >= 0) {
			// A followed player's zoom, as its own weapon has it (the bots'
			// zoom, a soldier ghost's level): the levels stepped to it, the
			// field of view easing there over zoomDelay as a press's would.
			const int levels = m_zoomSettings.useFineTuning
				? std::min<int>(2, static_cast<int>(m_zoomSettings.factors.size()))
				: static_cast<int>(m_zoomSettings.factors.size());
			const int target = std::clamp(me.zoomLevel, 0, std::max(0, levels - 1));
			for (int guard = 0; m_zoom.level() != target && guard < levels; ++guard) {
				const float factor = m_zoom.cycle(m_zoomSettings);
				m_fov.set(factor > 0 ? factor : m_baseFov, m_zoomSettings.delay);
			}
		} else if (altPressed && m_zoomSettings.takesPress(reloading || me.zoomBusy, me.overheated)) { // 0x005c50e0, 0x005d3c40
			const int levelWas = m_zoom.level();
			const float factor = m_zoom.cycle(m_zoomSettings);
			m_fov.set(factor > 0 ? factor : m_baseFov, m_zoomSettings.delay);
			if (weaponTemplate && m_zoom.level() != levelWas) {
				m_round.zoomSound(m_round.localPlayer(), weaponTemplate->name()); // 0x005c0da0
			}
		} else if (step != 0 && m_zoom.level() > 0 && !m_remote
			&& m_zoom.fineTune(m_zoomSettings, step, m_round.zoomUpgrade(self()))) {
			// The wheel's fine tuning (0x005da890): the new field of view at
			// once (0x005da290). (Unzoomed the wheel is the item list's.)
			m_fov.set(m_zoom.factor(m_zoomSettings), 0);
		} else if (reloading && !m_reloadingWas && m_zoom.level() > 0 && m_zoomSettings.zoomOutOnReload) {
			m_zoom.reset();
			m_fov.set(m_baseFov, m_zoomSettings.delay);
		}
	}
	const bool reloadStarted = (reloading && !m_reloadingWas) || countedReload;
	m_reloadingWas = reloading;
	if (me.vehicle && !kitSeat(me) && m_zoom.level() > 0) {
		m_zoom.reset();
		m_fov.set(m_baseFov, 0);
	}
	m_zoom.tick();
	m_fov.update(seconds);
	stepSeatZoom(me, altPressed, seconds);
	// The eye's height by pose (seated counts as crouching).
	const int pose = me.vehicle ? 1 : me.stance >= 0 && me.stance < 3 ? me.stance : 0;
	m_eye.tick(pose);
	m_eyePose = pose;
	if (!m_rig || !soldierFirstPerson(me)) {
		m_lastYaw = me.yaw;
		m_lastPitch = me.aimPitch;
		return;
	}
	// The first-person systems see pose, movement in the soldier's frame,
	// fire, reload, and zoom (message 4). Retail 0x005ef56a scales speed in
	// first person (+0x2f0 == 0) for crouch (x1.7) and prone (x3.0) because
	// 1p uses 1p_move rather than separate crouch/prone value holders.
	anim::AnimationInput input;
	const physics::Vec3 v {me.velocity[0], me.velocity[1], me.velocity[2]};
	const float speed = me.vehicle ? 0.0f : std::sqrt(v.x * v.x + v.z * v.z); // a seat's ride is not a walk
	const float yaw = me.bodyYaw * kDegrees;
	const auto stancePose = me.stance == 1 ? game::SoldierPose::Crouch
		: me.stance == 2 ? game::SoldierPose::Prone
		: me.stance == 3 ? game::SoldierPose::Swim
		: game::SoldierPose::Stand;
	input.speed = me.vehicle ? 0.0f : game::soldierAnimationSpeed(speed, stancePose, mouseScale());
	if (speed > 0.01f) {
		input.forward = (v.x * std::sin(yaw) + v.z * std::cos(yaw)) / speed;
		input.side = (v.x * std::cos(yaw) - v.z * std::sin(yaw)) / speed;
	}
	input.movementSeconds = seconds;
	input.pose = me.stance;
	// Whole-magazine reloads pulse message 2; incremental reloads hold it.
	// A reload begun zoomed zooms out on its start (zoomOutOnReload): the
	// zoom message going makes the root SwitchMessageTrigger queue its
	// transition at priority 10000, which stops every bundle queued that
	// update (0x008c43f0 -> 0x008bb770 slot 0x58), the reload with it. The
	// rewrite sends the reload message the update after, so the reload
	// plays from the zoom-out; the order of the exe's own firearm, zoom and
	// animation updates within its frame isn't settled.
	const bool zoomMessage = m_zoom.level() > 0;
	const bool zoomDropped = m_zoomMessageWas && !zoomMessage;
	const bool incrementalReload = (me.weaponMessages & 2u) != 0;
	if (m_reloadPulseNext || (reloadStarted && !zoomDropped && !incrementalReload)) {
		input.pulses |= 2;
	}
	m_reloadPulseNext = reloadStarted && zoomDropped && !incrementalReload;
	// ThrownAnimationComp's reload (0x005e1410) resets the weapon's system
	// first: the throw it holds (playForever) goes, the next one is drawn.
	if (reloadStarted && me.thrown && !m_remote) {
		m_rig->resetWeapon();
	}
	m_zoomMessageWas = zoomMessage;
	if (zoomMessage) {
		input.messages |= 4;
	}
	if (m_remote) {
		if (fired) {
			input.pulses |= 1;
		}
	} else {
		input.pulses |= me.weaponPulses;
		input.messages |= me.weaponMessages;
	}
	std::vector<anim::FirstPersonRig::Event> events;
	m_rig->update(input, seconds, &events);
	if (m_subject < 0 && !m_remote && firstPerson && !me.vehicle) {
		// The local soldier seen in first person steps by these systems (0x005ef7f0, view 0);
		// a followed one keeps his third-person cycle (following only reads the round).
		float length = -1, time = -1;
		m_rig->walkCycle(length, time);
		m_round.setFirstPersonWalkCycle(m_round.localPlayer(), length, time);
	}
	if (kInputTrace && (reloadStarted || (reloading && m_tick % 15 == 0))) {
		std::printf("reload-animation tick=%d pulse=%d playing", m_tick, reloadStarted);
		for (const auto& name : m_rig->playing()) std::printf(" %s", name.c_str());
		std::printf("\n");
	}
	// The camera spring (0x005ee980): the look's turn and pitch this tick,
	// the velocity along the look's right, up and forward, a shot's kick.
	if (const anim::CameraSpring* spring = m_rig->spring()) {
		anim::CameraSpringState::Input springInput;
		springInput.yawDelta = std::remainder(me.yaw - m_lastYaw, 360.0f);
		springInput.pitchDelta = me.aimPitch - m_lastPitch;
		const float look = me.yaw * kDegrees;
		springInput.right = v.x * std::cos(look) - v.z * std::sin(look);
		springInput.up = v.y;
		springInput.forward = v.x * std::sin(look) + v.z * std::cos(look);
		springInput.recoil = m_recoilNow;
		const float zoomedFov = m_zoom.factor(m_zoomSettings);
		springInput.zoom = zoomedFov > 0 && zoomedFov < m_baseFov
			? std::clamp((m_baseFov - m_fov.current) / (m_baseFov - zoomedFov), 0.0f, 1.0f)
			: 0.0f;
		m_springOffset = m_springState.update(*spring, springInput, seconds);
	}
	m_lastYaw = me.yaw;
	m_lastPitch = me.aimPitch;
	// The weapon's bundles follow its root on the animated first-person
	// skeleton (mesh1): the anchor goes there each tick.
	View eye;
	if (view(eye, 4.0f / 3.0f, false)) { // the camera itself, not the bone's ride (0x005ee980)
		const anim::Skeleton& skeleton = m_rig->skeleton();
		const int mesh1 = skeleton.find("mesh1");
		const anim::Matrix place = anim::firstPersonPlacement(skeleton, m_rig->pose(), m_rig->cameraNode(),
			eye.position, eye.yaw, eye.pitch, m_springOffset);
		const anim::Matrix part = mesh1 >= 0 ? anim::multiply(m_rig->pose()[static_cast<size_t>(mesh1)], place) : place;
		physics::Mat3 rotation;
		for (int r = 0; r < 3; ++r) {
			rotation.rows[static_cast<size_t>(r)] = {part[static_cast<size_t>(r * 4)],
				part[static_cast<size_t>(r * 4 + 1)], part[static_cast<size_t>(r * 4 + 2)]};
		}
		m_effects.setAnchor(kWeaponAnchor, {part[12], part[13], part[14]}, rotation);
	}
	// The shot's bundles (the muzzle flash, a launcher's back blast): the
	// weapon's children at their places on it, the zoomed ones while zoomed
	// in with disableMuzzleWhenZoomed; the systems shown in first person.
	if (fired && firstPerson) {
		for (const game::FireBundle& muzzle : m_zoomSettings.disableMuzzle && zoomed() ? m_zoomMuzzles : m_muzzles) {
			m_effects.spawnAttached(muzzle.name, kWeaponAnchor, muzzle.position, muzzle.rotation,
				effects::EffectManager::View::FirstPerson);
		}
	}
	// The weapon's first-person effect events (0x2c + N) start its bundles
	// with bit 9 + N (0x0061a4e0); the soldier's first-person system has no
	// events in the shipped data (its sound events would be the soldier's,
	// 0x00587b90).
	for (const anim::FirstPersonRig::Event& event : events) {
		if (event.weapon && event.type == anim::Bundle::EffectEvent && event.id >= 0 && event.id < 10 && firstPerson) {
			startWeaponEffects(event.id);
		}
	}
}

void PlayerCamera::startWeaponEffects(int effect)
{
	const uint32_t bit = 1u << (9 + effect);
	for (const WeaponBundle& bundle : m_weaponBundles) {
		if (bundle.startOnEffects & bit) {
			m_effects.spawnAttached(bundle.name, kWeaponAnchor, {bundle.offset[0], bundle.offset[1], bundle.offset[2]}, {},
				effects::EffectManager::View::FirstPerson);
		}
	}
}

bool PlayerCamera::seatMapHeading(float& degrees) const
{
	Me me;
	View eye;
	// Any seat's camera, not only a Titan gun's: retail's minimap takes the player camera's
	// position and look (0x00752640 from the HUD update 0x00753700); the exact source is unproven.
	if (!current(me) || !me.alive || !me.vehicle || !view(eye, 4.0f / 3.0f)) {
		return false;
	}
	degrees = eye.yaw / kDegrees;
	return true;
}

bool PlayerCamera::view(View& view, float aspect, bool cameraBone) const
{
	if (!insideView()) {
		return false;
	}
	Me me;
	if (!current(me) || !me.alive) {
		return false;
	}
	// Under a parachute (no seat camera): the soldier's own eye, below.
	if (me.vehicle && !soldierParachute(m_round, me.vehicle)) {
		// The round's camera while it is the player's (useProjectileCamera,
		// GameWorld::projectileCamera).
		game::GameWorld::ProjectileCamera round;
		if (!m_remote && m_round.projectileCamera(self(), round)) {
			view.position = {round.position.x, round.position.y, round.position.z};
			view.yaw = round.yaw * kDegrees;
			view.pitch = round.pitch * kDegrees;
			view.fovY = aspectFov(round.fov, aspect);
			view.roll = 0;
			return true;
		}
		if (m_mode != game::camera::Mode::Inside) {
			return false;
		}
		if (!seatCamera(view)) {
			// A seat without a camera of its own (the FAVs' open position, the
			// air transports' side seats): the seated soldier's camera
			// (0x005c7cb0 -> the occupant's, 0x005890a0), at the crouch
			// pose's eye (seated is pose 1).
			game::GameWorld::LadderView seated;
			if (m_remote || !m_round.seatedSoldierView(self(), seated)) {
				return false;
			}
			view.position = {seated.position.x, seated.position.y + m_eye.poses[1], seated.position.z};
			view.yaw = seated.yaw * kDegrees;
			view.pitch = seated.pitch * kDegrees;
			view.fovY = aspectFov(kitSeat(me) ? m_fov.current : m_baseFov, aspect); // a passenger's weapon zooms
			// The soldier camera is the view's parent, so its bone ride and
			// shakes apply: a local player in the Inside view is first person
			// (0x0058d7c5, player slot 0x1bc). The rewrite poses the rig only
			// where the soldier holds his weapon.
			view.roll = 0;
			if (cameraBone && cameraShake && m_rig && kitSeat(me)) {
				anim::rideCameraBone(anim::cameraBoneDelta(m_rig->skeleton(), m_rig->pose(), m_rig->cameraNode()),
					view.position, view.yaw, view.pitch, view.roll);
			}
			view.roll += (m_hitShake + m_rumble) * kDegrees; // rolled after (0x00610745)
			view.soldierEye = true;
			view.carrierYaw = (seated.yaw - seated.lookYaw) * kDegrees;
			view.eyeHeight = view.eyeTarget = m_eye.poses[1];
			return true;
		}
		view.fovY = aspectFov(view.fovY, aspect);
		return true;
	}
	// On a ladder the LadderContainer's camera (GameWorld::ladderView): the
	// seat's, held by maintainCameraOnEnter / OnExit.
	game::GameWorld::LadderView ladder;
	if (!m_remote && m_round.ladderView(self(), ladder)) {
		view.position = {ladder.position.x, ladder.position.y, ladder.position.z};
		view.yaw = ladder.yaw * kDegrees;
		view.pitch = ladder.pitch * kDegrees;
		view.fovY = aspectFov(m_fov.current, aspect);
		view.roll = m_hitShake * kDegrees;
		return true;
	}
	// The soldier camera: its local position is (0, eye, 0) in the body's
	// frame, turned by the look (the body's yaw plus the head's twist) and
	// the aim's pitch (0x005890a0: Rx(pitch) x Ry(yaw), slot 0xe8).
	// Under a parachute the rider is seated (0x005c7cb0 -> 0x005890a0, seated
	// is pose 1): the eye sits at the seat (body less its 1 m) plus pose 1's,
	// as in the camera-less seats above, not the standing eye 1 m higher.
	const bool chute = me.vehicle != 0;
	const float eye = chute ? m_eye.poses[1] - 1.0f : m_eye.current;
	view.position = {me.origin[0], me.origin[1] + eye, me.origin[2]};
	view.yaw = me.yaw * kDegrees;
	view.pitch = std::clamp(me.aimPitch, -85.0f, 85.0f) * kDegrees;
	view.fovY = aspectFov(m_fov.current, aspect);
	view.roll = 0;
	// The soldier camera is only a local pitch x yaw (0x005890a0) under the
	// soldier, who sits on the chute's seat: the view banks and pitches with
	// the canopy as it is steered.
	if (const world::Object* canopy = chute ? m_round.objects().find(me.vehicle) : nullptr) {
		const world::Vec3 turn = canopy->rotation();
		const render::Mat4 frame = render::Mat4::yawPitchRoll(me.yaw - turn.x, -std::clamp(me.aimPitch, -85.0f, 85.0f), 0)
			* render::Mat4::yawPitchRoll(turn.x, turn.y, turn.z);
		anglesOf(frame, view.yaw, view.pitch);
		view.roll = rollOf(frame);
	}
	// GSCameraShake: the view rides the animated camera bone (0x005edeb0).
	// Retail rides it under a parachute too (first person in the Inside
	// view); the rewrite doesn't pose the rig there.
	if (cameraBone && cameraShake && m_rig && !me.vehicle) {
		anim::rideCameraBone(anim::cameraBoneDelta(m_rig->skeleton(), m_rig->pose(), m_rig->cameraNode()), view.position,
			view.yaw, view.pitch, view.roll);
	}
	view.roll += (m_hitShake + m_rumble) * kDegrees; // the SoldierCamera's hit shake and rumble, rolled after (0x00610745)
	view.soldierEye = true;
	view.eyeHeight = chute ? m_eye.poses[1] : m_eye.current;
	view.eyeTarget = chute ? m_eye.poses[1] : m_eye.poses[m_eyePose];
	return true;
}

// A seat's camera (Player::getCamera 0x005948e0 -> the seat's 0x005c7cb0):
// the seat's cameras by CameraId (0x0058bdb0 maps the seat's subtree, its
// nested seats left out), id 0, or 1 while ducking (0x005c7cf0 selects
// camera 1 when the seat has more than one); placed by the template tree
// (the guns' bundles turned as the game turns them), its insideFOV.

bool PlayerCamera::findSeatCamera(SeatView& out) const
{
	game::GameWorld::PlayerInfo me;
	if (m_remote) {
		// A joined game's seat (Remote::vehicle / seat).
		Me remote;
		if (!current(remote)) {
			return false;
		}
		me.vehicle = remote.vehicle;
		me.seat = remote.seat;
	} else {
		m_round.playerInfo(self(), me);
	}
	const world::Object* vehicle = m_round.objects().find(me.vehicle);
	if (!vehicle || !vehicle->objectTemplate()) {
		return false;
	}
	const auto seats = m_round.vehicleSeats(vehicle->id());
	if (me.seat < 0 || static_cast<size_t>(me.seat) >= seats.size()) {
		return false;
	}
	const std::string& seatName = seats[static_cast<size_t>(me.seat)].name;
	// The vehicle's seats as the round lays them out (GameWorld::vehicleLayout:
	// the PlayerControlObjects with seatInformation, or every one of them
	// when the vehicle names none, as eu_ifv's gun positions): the camera
	// map leaves the nested seats' subtrees out (0x0058bdb0).
	const auto sameName = [](const std::string& a, const std::string& b) {
		const world::CaseInsensitiveLess less;
		return !less(a, b) && !less(b, a);
	};
	const auto isSeat = [&seats](const std::string& name) {
		const world::CaseInsensitiveLess less;
		return std::any_of(seats.begin(), seats.end(), [&](const auto& s) { return !less(s.name, name) && !less(name, s.name); });
	};
	const world::ObjectTemplateManager& templates = m_round.templates();
	const uint32_t object = vehicle->id();
	// The gun's ToggleCameraComp (0x005db260): taken up, the seat's camera
	// is its zoom.startCameraId (the static AV's scope, the hover bike's
	// missile camera, CameraId 11), ducking aside.
	const int start = seats[static_cast<size_t>(me.seat)].startCameraId;
	const int wanted = ducking() ? 1 : start >= 0 ? start : 0;
	// Depth-first through the tree: find the seat, then its cameras.
	struct Found {
		bool ok = false;
		render::Mat4 local;
		const world::ObjectTemplate* camera = nullptr;
		std::vector<render::Mat4> path; // the root's .. the camera's parent's
	} found, first;
	const world::ObjectTemplate* seatTemplate = nullptr;
	std::vector<render::Mat4> path;
	std::function<void(const world::ObjectTemplate&, const render::Mat4&, bool, int)> walk =
		[&](const world::ObjectTemplate& t, const render::Mat4& local, bool inSeat, int depth) {
			path.push_back(local);
			struct Pop {
				std::vector<render::Mat4>& path;
				~Pop() { path.pop_back(); }
			} pop {path};
			if (found.ok || depth > 10) {
				return;
			}
			for (const world::ChildTemplate& child : t.children()) {
				const world::ObjectTemplate* c = templates.find(child.name);
				if (!c) {
					continue;
				}
				render::Mat4 m = placement(child.position, child.rotation) * local;
				world::Vec3 offset, rotation;
				anim::Matrix bone;
				if (m_round.partBone(object, child.name, bone)) {
					// A bone part (boneIndex: the mechs' torso) where its bone
					// puts it, as the drawing places it (0x0063d470 -> slot 0xe8).
					render::Mat4 boned;
					std::copy(bone.begin(), bone.end(), boned.m.begin());
					m = boned * local;
				} else if (m_remote ? m_round.remotePartPose(object, child.name, offset, rotation)
									: m_round.partPose(object, child.name, offset, rotation, inSeat ? me.seat : -1)) {
					m = placement(offset, rotation) * m; // a joined game's: as the bundles' ghosts turn them
				}
				// Many shipped seats (walkers, tanks, APCs) omit seatInformation.
				const bool seat = isSeat(c->name());
				if (inSeat && seat) {
					continue; // another seat's cameras
				}
				if (inSeat && isCamera(*c)) {
					const Found here {true, m, c, path};
					if (!first.ok) {
						first = here;
					}
					if (static_cast<int>(number(*c, "CameraId", 0)) == wanted) {
						found = here;
						return;
					}
					continue;
				}
				const bool entering = seat && sameName(c->name(), seatName);
				if (entering) {
					seatTemplate = c;
				}
				walk(*c, m, inSeat || entering, depth + 1);
				if (found.ok) {
					return;
				}
			}
		};
	const world::ObjectTemplate& root = *vehicle->objectTemplate();
	if (sameName(root.name(), seatName)) {
		seatTemplate = &root;
	}
	walk(root, render::Mat4 {}, sameName(root.name(), seatName), 0);
	if (!found.ok) {
		found = first;
	}
	if (!found.ok) {
		return false;
	}
	out.vehicle = object;
	out.seat = seatTemplate;
	out.camera = found.camera;
	const render::Mat4 place = placement(vehicle->position(), vehicle->rotation());
	out.world = found.local * place;
	out.chain.clear();
	out.chain.push_back(out.world);
	for (auto it = found.path.rbegin(); it != found.path.rend(); ++it) {
		out.chain.push_back(*it * place);
	}
	return true;
}

bool PlayerCamera::seatCamera(View& view) const
{
	SeatView seat;
	if (!findSeatCamera(seat)) {
		return false;
	}
	view.position = {seat.world.at(3, 0), seat.world.at(3, 1), seat.world.at(3, 2)};
	anglesOf(seat.world, view.yaw, view.pitch);
	// The player's field of view (+0xc4): the seat gun's zoom, else the
	// camera's insideFOV.
	view.fovY = m_seatGun && m_seatZoom.settings.present() ? m_seatZoom.fov.current : number(*seat.camera, "insideFOV", 1.1f);
	view.roll = rollOf(seat.world) + shakeDegrees() * kDegrees;
	return true;
}

bool PlayerCamera::ducking() const
{
	if (!m_crouch || !m_alive) {
		return false;
	}
	game::GameWorld::PlayerInfo me;
	if (!m_round.playerInfo(self(), me) || !me.vehicle) {
		return false;
	}
	const auto seats = m_round.vehicleSeats(me.vehicle);
	if (me.seat < 0 || static_cast<size_t>(me.seat) >= seats.size()) {
		return false;
	}
	// The seat's template allowDucking (+0x468, read by 0x005ca2e0).
	const world::ObjectTemplate* seat = m_round.templates().find(seats[static_cast<size_t>(me.seat)].name);
	return seat && number(*seat, "allowDucking", 0) != 0;
}

bool PlayerCamera::duckingDisablesInput() const
{
	if (!ducking()) {
		return false;
	}
	game::GameWorld::PlayerInfo me;
	m_round.playerInfo(self(), me);
	const auto seats = m_round.vehicleSeats(me.vehicle);
	const world::ObjectTemplate* seat = m_round.templates().find(seats[static_cast<size_t>(me.seat)].name);
	return seat && number(*seat, "disableInputWhileDucking", 1) != 0; // +0x469, 1 by default
}

bool PlayerCamera::cockpit(Cockpit& cockpit, uint32_t object) const
{
	Me me;
	if (!insideView() || !current(me) || !me.alive || (object && object != me.vehicle)) {
		return false;
	}
	game::GameWorld::ProjectileCamera round;
	if (!m_remote && m_round.projectileCamera(self(), round)) {
		return false; // through a round's camera: no cockpit
	}
	SeatView seat;
	if (!findSeatCamera(seat)) {
		return false;
	}
	// 0x00612880, first person (camera modes 0 and 1): the camera's
	// cockpitSubGeom / cockpitLod unless -1, else the seat's.
	const int cameraGeometry = static_cast<int>(number(*seat.camera, "cockpitSubGeom", -1));
	const int cameraLod = static_cast<int>(number(*seat.camera, "cockpitLod", -1));
	cockpit.vehicle = seat.vehicle;
	cockpit.subGeometry = cameraGeometry != -1 ? cameraGeometry
		: seat.seat                            ? static_cast<int>(number(*seat.seat, "cockpitSubGeom", 0))
											   : 0;
	cockpit.lod = cameraLod != -1 ? cameraLod : seat.seat ? static_cast<int>(number(*seat.seat, "cockpitLod", 0)) : 0;
	const world::Object* vehicle = m_round.objects().find(seat.vehicle);
	const world::ObjectTemplate* root = vehicle ? vehicle->objectTemplate() : nullptr;
	cockpit.seat = seat.seat && seat.seat != root ? seat.seat->name() : std::string();
	cockpit.seatHasGeometry = !seat.seat || seat.seat->settings().count("geometry") > 0;
	return true;
}

bool PlayerCamera::cockpitCovers(const Cockpit& cockpit, const std::string& source)
{
	std::vector<std::string> path;
	for (size_t start = 0; !source.empty() && start <= source.size();) {
		const size_t slash = std::min(source.find('/', start), source.size());
		path.push_back(source.substr(start, slash - start));
		start = slash + 1;
	}
	if (cockpit.seat.empty()) {
		return path.size() <= 1; // the root and its children
	}
	const world::CaseInsensitiveLess less;
	const auto isSeat = [&](size_t i) { return !less(path[i], cockpit.seat) && !less(cockpit.seat, path[i]); };
	if (path.empty()) {
		return !cockpit.seatHasGeometry;
	}
	return isSeat(path.size() - 1) || (path.size() >= 2 && isSeat(path.size() - 2));
}

std::vector<PlayerCamera::Model> PlayerCamera::models() const
{
	std::vector<Model> out;
	View eye;
	Me me;
	if (!m_rig || !view(eye, 4.0f / 3.0f, false) || !current(me) || !soldierFirstPerson(me)) {
		return out;
	}
	// On a ladder the weapon is put away (0x005878b0) and the first-person
	// system has no ladder states: nothing of the soldier is drawn.
	if (!m_remote && m_round.onLadder(self())) {
		return out;
	}
	// Swimming puts it away too (0x005878b0: pose 3 or +0x30c); the
	// system's swim bundles have no clips.
	if (me.stance == static_cast<int>(game::SoldierPose::Swim)) {
		return out;
	}
	const anim::Skeleton& skeleton = m_rig->skeleton();
	const std::vector<anim::Matrix>& pose = m_rig->pose();
	const anim::Matrix place =
		anim::firstPersonPlacement(skeleton, pose, m_rig->cameraNode(), eye.position, eye.yaw, eye.pitch, m_springOffset);
	// The arms: the soldier mesh's first-person geometry.
	if (m_soldierTemplate && !m_soldierTemplate->geometry().empty()) {
		Model arms;
		arms.geometry = m_soldierTemplate->geometry();
		arms.world = place;
		arms.pose = pose;
		out.push_back(std::move(arms));
	}
	// The weapon's first-person geometry, its parts on mesh1, mesh2...
	// (none while a thrown one is put away, GameWorld::weaponHidden).
	if (m_weaponTemplate && !m_weaponTemplate->geometry().empty()
		&& (m_remote || !m_round.weaponHidden(self()))) {
		Model weapon;
		weapon.geometry = m_weaponTemplate->geometry();
		weapon.lod = m_zoom.lod(m_zoomSettings);
		weapon.world = place;
		const anim::Matrix identity {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
		for (int part = 1; part <= 16; ++part) {
			const int node = skeleton.find("mesh" + std::to_string(part));
			weapon.parts.push_back(node >= 0 ? pose[static_cast<size_t>(node)] : identity);
		}
		out.push_back(std::move(weapon));
	}
	return out;
}

bool PlayerCamera::hides(uint32_t object) const
{
	if (m_directed) {
		return object != 0 && std::find(m_directedHidden.begin(), m_directedHidden.end(), object) != m_directedHidden.end();
	}
	if (!insideView() || object == 0) {
		return false;
	}
	if (!m_remote) {
		// current()'s handles (the followed player's while following), without its
		// full PlayerInfo (asked per object per frame).
		game::GameWorld::PlayerHandles me;
		if (!m_round.playerHandles(self(), me) || !me.alive || !m_round.objects().find(me.soldier)) {
			return false;
		}
		return object == me.soldier || object == me.weapon || object == me.kit;
	}
	Me me;
	if (!current(me) || !me.alive) {
		return false;
	}
	return object == me.soldier || object == me.weapon || object == me.kit;
}

bool PlayerCamera::zoomed() const
{
	if (m_inSeat) {
		return m_seatZoom.zoomed();
	}
	return m_zoom.level() > 0 && m_fov.current == m_fov.target;
}

float PlayerCamera::mouseScale() const
{
	if (m_inSeat || m_zoom.level() <= 0 || m_baseFov <= 0) {
		return 1;
	}
	return m_fov.current / m_baseFov * m_zoomSettings.mouseSpeedMod;
}

std::vector<std::string> PlayerCamera::playing() const
{
	return m_rig ? m_rig->playing() : std::vector<std::string> {};
}

} // namespace dice::hfe
