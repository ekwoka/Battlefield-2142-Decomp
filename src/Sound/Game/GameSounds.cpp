#include "GameSounds.h"

#include "SoundManager.h"
#include "SoundObjectTemplate.h"
#include "Sound/SoundEngine/EnhancedAudio.h"
#include "Sound/SoundEngine/SoundEnvelope.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>

namespace dice::hfe::sound {

// A loop's place: the engine reads the matrix and velocity each update.
class GameSounds::Transform final : public ISoundTransform {
public:
	const Matrix4* worldTransform() override { return &matrix; }
	const Vec3* velocity() override { return &m_velocity; }

	Matrix4 matrix;
	Vec3 m_velocity;
};

// The template's volume envelope at x times a scale the owner keeps
// (0x007fe010).
class ScaledEnvelope final : public ISoundEnvelope {
public:
	float evaluate(float x, unsigned seed) override
	{
		const float y = base ? base->evaluate(x, seed) : 1.0f;
		return scale ? y * *scale : y;
	}
	ISoundEnvelope* base = nullptr;
	const float* scale = nullptr;
};

struct GameSounds::Loop {
	ISound* sound = nullptr;
	ScaledEnvelope scaled;
	Transform transform;
	float input = 0; // the envelopes' (read through the pointer)
	bool refreshed = true;
};

struct GameSounds::Held {
	ISound* sound = nullptr;
	Transform transform;
	int lastTick = 0; // a bundle's last start
};

GameSounds::GameSounds(SoundManager& manager) : m_manager(manager)
{
	const char* log = std::getenv("BF2142_SOUND_LOG");
	m_log = log && *log && *log != '0';
}

GameSounds::~GameSounds() { stopAll(); }

void GameSounds::stopAll()
{
	for (auto& [user, state] : m_weapons) {
		release(state);
	}
	m_weapons.clear();
	for (auto& [key, state] : m_stowed) {
		release(state);
	}
	m_stowed.clear();
	for (auto& [key, loop] : m_loops) {
		if (loop->sound) {
			loop->sound->stopImmediately();
			loop->sound->release();
		}
	}
	m_loops.clear();
	for (auto& [key, held] : m_held) {
		if (held->sound) {
			held->sound->stopImmediately();
			held->sound->release();
		}
	}
	m_held.clear();
	for (auto& [key, held] : m_bundles) {
		if (held->sound) {
			held->sound->stopImmediately();
			held->sound->release();
		}
	}
	m_bundles.clear();
}

void GameSounds::playOn(uint32_t object, const std::string& templateName, const Vec3& position, const Matrix4& rotation)
{
	if (m_manager.hasSound(templateName)) {
		replay(m_held[{object, templateName}], object, templateName, position, rotation);
	}
}

void GameSounds::playBundle(uint64_t bundle, const std::string& templateName, const Vec3& position)
{
	if (m_manager.hasSound(templateName)) {
		auto& held = m_bundles[{bundle, templateName}];
		replay(held, 0, templateName, position, {});
		held->lastTick = m_tick;
	}
}

void GameSounds::replay(std::unique_ptr<Held>& held, uint32_t object, const std::string& templateName, const Vec3& position,
	const Matrix4& rotation)
{
	if (!held) {
		held = std::make_unique<Held>();
		held->sound = create(templateName, object);
		if (held->sound) {
			held->sound->setTransform(&held->transform);
		}
	}
	held->transform.matrix = rotation;
	held->transform.matrix.m[3][0] = position.x;
	held->transform.matrix.m[3][1] = position.y;
	held->transform.matrix.m[3][2] = position.z;
	if (m_log) {
		std::printf("sound: %s on %u at %.1f %.1f %.1f\n", templateName.c_str(), object, position.x, position.y, position.z);
	}
	if (onTrigger) {
		onTrigger({templateName, position, false, -1});
	}
	if (held->sound) {
		held->sound->play();
	}
}

void GameSounds::placeHeld(const std::function<bool(uint32_t object, Vec3& position, Matrix4& rotation)>& where)
{
	uint32_t last = 0;
	bool here = false;
	Vec3 position;
	Matrix4 rotation;
	for (auto it = m_held.begin(); it != m_held.end();) {
		const uint32_t object = it->first.first;
		if (it == m_held.begin() || object != last) {
			last = object;
			rotation = {};
			here = where(object, position, rotation);
		}
		Held& held = *it->second;
		if (here) {
			held.transform.matrix = rotation;
			held.transform.matrix.m[3][0] = position.x;
			held.transform.matrix.m[3][1] = position.y;
			held.transform.matrix.m[3][2] = position.z;
			++it;
			continue;
		}
		// Released, a playing one-shot detaches (Sound::detach copies the
		// matrix) and plays out there.
		if (held.sound) {
			held.sound->release();
		}
		it = m_held.erase(it);
	}
}

ISound* GameSounds::create(const std::string& templateName, uint32_t owner)
{
	ISoundTemplate* t = m_manager.soundTemplate(templateName);
	ISound* sound = t ? t->createSound() : nullptr;
	if (sound) {
		// 0x007f9340: the owner in parameter 0, 1 and 2 cleared, and a 3D
		// sound asks the manager how obstructed it is.
		sound->setParameter(0, owner);
		sound->setParameter(1, 0);
		sound->setParameter(2, 0);
		if (t->is3dSound()) {
			sound->setOcclusion(m_manager.occlusionHook());
		}
	}
	return sound;
}

const std::string& GameSounds::sameWords(const std::string& templateName) const
{
	const auto known = m_sameWords.find(templateName);
	if (known != m_sameWords.end()) {
		return known->second;
	}
	const auto lowercase = [](std::string text) {
		std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return text;
	};
	const auto words = [&lowercase](const std::string& name) {
		std::vector<std::string> list;
		size_t start = 0;
		for (size_t end; (end = name.find('_', start)) != std::string::npos; start = end + 1) {
			list.push_back(lowercase(name.substr(start, end - start)));
		}
		list.push_back(lowercase(name.substr(start)));
		std::sort(list.begin(), list.end());
		return list;
	};
	const std::vector<std::string> wanted = words(templateName);
	std::string found = templateName;
	for (const auto& t : m_manager.templates().templates()) {
		if (t && t->name().size() == templateName.size() && words(t->name()) == wanted && sampleCount(t->name()) > 0) {
			found = t->name();
			break;
		}
	}
	return m_sameWords[templateName] = found;
}

int GameSounds::sampleCount(const std::string& templateName) const
{
	const auto* t = dynamic_cast<const SoundObjectTemplate*>(m_manager.templates().find(templateName));
	if (!t || !t->hasFiles()) {
		return 0;
	}
	int count = 0;
	bool inName = false;
	for (const char c : t->soundFilenames()) {
		const bool separator = c == ',' || c == ' ' || c == '"';
		if (!separator && !inName) {
			++count;
		}
		inName = !separator;
	}
	return count;
}

bool GameSounds::play(const std::string& templateName, const Vec3& position, uint32_t owner)
{
	if (!m_manager.hasSound(templateName)) {
		return false;
	}
	ISoundTemplate* sound = m_manager.soundTemplate(templateName);
	if (m_log) {
		std::printf("sound: %s at %.1f %.1f %.1f\n", templateName.c_str(), position.x, position.y, position.z);
	}
	if (onTrigger) {
		onTrigger({templateName, position, false, -1});
	}
	if (sound) {
		// A sound of its own, released at once: it plays out where it
		// started (Sound::detach) as an object's component sound would.
		if (ISound* instance = create(templateName, owner)) {
			if (sound->loopCount() != 0) {
				// The place goes in the sound's transform, as an object's
				// sound has it: the detached occlusion is asked at the
				// matrix's translation (BF2142Audio 0x10017350), and the
				// release copies the matrix (Sound::detach), so this one
				// is needed only until then.
				Transform place;
				place.matrix.m[3][0] = position.x;
				place.matrix.m[3][1] = position.y;
				place.matrix.m[3][2] = position.z;
				instance->setTransform(&place);
				instance->play();
				instance->release();
			} else {
				// A loop can't detach; the release stops it at once.
				instance->playAt(&position);
				instance->release();
			}
		}
	}
	return true;
}

bool GameSounds::playFirstPerson(const std::string& templateName, int sample)
{
	if (!m_manager.hasSound(templateName)) {
		return false;
	}
	ISoundTemplate* sound = m_manager.soundTemplate(templateName);
	if (m_log) {
		std::printf("sound: %s (first person)\n", templateName.c_str());
	}
	if (onTrigger) {
		onTrigger({templateName, m_manager.listenerPosition(), true, sample});
	}
	if (sound) {
		if (ISound* instance = sound->createSound()) {
			instance->setHeadRelative(true);
			if (sample >= 0) {
				instance->playSampleLooped(sample, 1);
			} else {
				instance->playLooped(1);
			}
			instance->release();
		}
	}
	return true;
}

void GameSounds::loop(uint64_t owner, const std::string& templateName, const Vec3& position, const Vec3& velocity,
	float input, uint32_t object, const float* volumeScale, const Matrix4& rotation)
{
	Matrix4 matrix = rotation;
	matrix.m[3][0] = position.x;
	matrix.m[3][1] = position.y;
	matrix.m[3][2] = position.z;
	const auto key = std::make_pair(owner, templateName);
	auto it = m_loops.find(key);
	if (it == m_loops.end()) {
		if (!m_manager.hasSound(templateName)) {
			return;
		}
		ISoundTemplate* sound = m_manager.soundTemplate(templateName);
		if (m_log) {
			std::printf("sound: %s loops at %.1f %.1f %.1f\n", templateName.c_str(), position.x, position.y,
				position.z);
		}
		if (onTrigger) {
			onTrigger({templateName, position, false, -1});
		}
		auto loop = std::make_unique<Loop>();
		loop->input = input;
		loop->transform.matrix = matrix;
		loop->transform.m_velocity = velocity;
		if (sound) {
			loop->sound = create(templateName, object);
			if (loop->sound) {
				loop->sound->setTransform(&loop->transform);
				// The template's envelopes, read at the owner's value (the
				// engine audio's rpm, 0x007fe050).
				if (volumeScale) {
					loop->scaled.base = sound->volumeEnvelopeObject();
					loop->scaled.scale = volumeScale;
					loop->sound->setVolumeEnvelope(&loop->scaled, &loop->input);
				} else {
					loop->sound->setVolumeEnvelope(nullptr, &loop->input);
				}
				loop->sound->setPitchEnvelope(nullptr, &loop->input);
				loop->sound->play();
			}
		}
		it = m_loops.emplace(key, std::move(loop)).first;
	}
	Loop& loop = *it->second;
	loop.refreshed = true;
	loop.input = input;
	loop.transform.matrix = matrix;
	loop.transform.m_velocity = velocity;
}

const Vec3* GameSounds::loopVelocity(const std::string& templateName) const
{
	for (const auto& [key, loop] : m_loops) {
		if (key.second == templateName) return &loop->transform.m_velocity;
	}
	return nullptr;
}

void GameSounds::endTick()
{
	++m_tick;
	for (auto it = m_loops.begin(); it != m_loops.end();) {
		Loop& loop = *it->second;
		if (loop.refreshed) {
			loop.refreshed = false;
			++it;
			continue;
		}
		if (loop.sound) {
			// The stop type's ending (an engine's start-stop sample plays
			// its tail), then the instance goes when that has played.
			loop.sound->stop();
			loop.sound->setVolumeEnvelope(nullptr, nullptr);
			loop.sound->setPitchEnvelope(nullptr, nullptr);
			loop.sound->release();
		}
		it = m_loops.erase(it);
	}
	// Weapon components not heard from in a minute (players gone) go,
	// unless an automatic loop still waits for its trigger.
	if (m_tick % 64 == 0) {
		const auto drop = [this](auto& weapons) {
			for (auto it = weapons.begin(); it != weapons.end();) {
				if (!it->second.looping && m_tick - it->second.lastTick > 1800) {
					release(it->second);
					it = weapons.erase(it);
				} else {
					++it;
				}
			}
		};
		drop(m_weapons);
		drop(m_stowed);
		for (auto it = m_bundles.begin(); it != m_bundles.end();) {
			if (m_tick - it->second->lastTick > 1800) {
				if (it->second->sound) {
					it->second->sound->release();
				}
				it = m_bundles.erase(it);
			} else {
				++it;
			}
		}
	}
	// muteOnFire lasts while the weapon fires (0x005db6c0 clears it when
	// the trigger is let go): two ticks without a round.
	if (m_manager.muted(4) && m_tick - m_firingTick > 2) {
		m_manager.setMuted(4, false);
	}
}

void GameSounds::release(WeaponState& state)
{
	// 0x005dbd10: each slot is released; a shot plays out, a loop is cut.
	for (ISound*& sound : state.fire) {
		if (sound) {
			sound->release();
			sound = nullptr;
		}
	}
	for (ISound*& sound : state.reload) {
		if (sound) {
			sound->release();
			sound = nullptr;
		}
	}
	state.looping = false;
	state.loopSlot = -1;
}

void GameSounds::moveWeapon(WeaponState& state, const Vec3& position, const Vec3& velocity)
{
	if (state.place) {
		state.place->matrix.m[3][0] = position.x;
		state.place->matrix.m[3][1] = position.y;
		state.place->matrix.m[3][2] = position.z;
		state.place->m_velocity = velocity;
	}
}

void GameSounds::moveWeapon(uint64_t user, const Vec3& position, const Vec3& velocity)
{
	const auto it = m_weapons.find(user);
	if (it != m_weapons.end()) {
		moveWeapon(it->second, position, velocity);
	}
}

void GameSounds::releaseTrigger(uint64_t user)
{
	// 0x005db6c0: a looping fire sound stops (slot 13, its stop type's end),
	// and reason 4 is lifted. The instances stay held: releasing one still
	// looping would cut it (BF2142Audio 0x10017900: no detach for a loop),
	// so a tapped shot plays out, under the next ones too.
	const auto it = m_weapons.find(user);
	if (it != m_weapons.end() && it->second.looping) {
		for (ISound* sound : it->second.fire) {
			if (sound) {
				sound->stop();
			}
		}
		it->second.looping = false;
		it->second.loopSlot = -1;
	}
	if (m_manager.muted(4)) {
		m_manager.setMuted(4, false);
	}
}

void GameSounds::fire(WeaponState& state, const std::string& prefix, bool firstPerson, const Vec3& position,
	bool muteOnFire, uint32_t object, const FireInfo& info)
{
	int slot = 2;
	// The component's slots (set-up 0x005dc450): each is a sound only when
	// its template's first file name is not empty (0x005f67a0 tests the
	// engine template's soundFilename(), BF2142Audio 0x100179f0, which is ""
	// for a template without files). The generated S_<weapon>_<event>
	// templates (0x005db760) mostly have none: the vanilla heavy walker's
	// main cannon has an empty Fire1P_Outdoor but a Fire1P. With no Fire1P,
	// Fire1P_Outdoor moves into its slot (+0x10 = +0x14, +0x14 = 0).
	std::string names[3] = {prefix + "Fire1P", prefix + "Fire1P_Outdoor", prefix + "Fire3P"};
	bool firstPersonSound = m_manager.hasSound(names[0]);
	bool outdoorSound = m_manager.hasSound(names[1]);
	// Enhanced audio: a 1P sound filed under the same words (a port addition).
	if (enhancedAudioEnabled() && firstPerson && !firstPersonSound && !outdoorSound) {
		names[0] = sameWords(names[0]);
		firstPersonSound = m_manager.hasSound(names[0]);
	}
	if (!firstPersonSound) {
		names[0] = names[1];
		firstPersonSound = outdoorSound;
		outdoorSound = false;
	}
	// 0x005dbe79..0x005dbee9: a 1P slot and the owner's own view pick slot 0,
	// or 1 (+0x14) where the engine says the listener is outdoors; anything
	// else (no 1P sound at all, or another's view) Fire3P.
	if (firstPerson && firstPersonSound) {
		slot = outdoorSound && m_manager.outdoors(m_manager.listenerPosition()) ? 1 : 0;
	}
	// Retail's loop plays on in the slot it started in until the trigger is
	// let go (0x005dbdc0 returns on +0x43 before looking at the view; the
	// slots are set up once, 0x005dc450, and 0x005db6c0 stops all three).
	// Enhanced audio (a port addition) restarts it in the new view's slot
	// when the camera changes mid-loop.
	if (enhancedAudioEnabled() && state.looping && state.loopSlot != slot) {
		const int oldSlot = state.loopSlot;
		if (ISound* sound = state.fire[static_cast<size_t>(oldSlot)]) {
			sound->stopImmediately();
		}
		state.looping = false;
		state.loopSlot = -1;
		if (oldSlot != 2 && m_manager.muted(4)) {
			m_manager.setMuted(4, false);
		}
	}
	// 0x005dbdc0. Sounds a burst already played are skipped (+0x3c); an
	// automatic loop under way (+0x43) plays on.
	if (state.skip > 0) {
		--state.skip;
		return;
	}
	if (state.looping) {
		return;
	}
	// First-person fire ducks the world's effects (reason 4) when a 1P slot
	// was picked (0x005dbecc..0x005dbee7), before the sample is looked at.
	// No 1P sound at all (the right Shepherd gunner's Fire1P is misnamed in
	// both mods' eu_at.tweak): retail plays the Fire3P slot as for anyone
	// else, 3D at the gun, and doesn't duck. Enhanced audio (a port addition)
	// keeps that stand-in head-relative and ducking, so occlusion and HRTF
	// don't treat the player's own gun as distant.
	const bool head = slot != 2 || (firstPerson && enhancedAudioEnabled());
	if (head && muteOnFire) {
		m_manager.setMuted(4, true);
	}
	const std::string& name = names[slot];
	const int samples = sampleCount(name);
	int sample = -1, loops = 1;
	if (samples == 1) {
		if (info.mode == 2) {
			// Automatic: the sample loops until the trigger is let go.
			state.looping = true;
			state.loopSlot = slot;
			loops = 0;
		} else if (info.burstRounds > 1) {
			// A burst: a slow gun (+0x42, under 301 rounds a minute) a
			// sound a round; a fast one plays the sample once for each
			// round now and skips the burst's other rounds (+0x3c).
			if (info.roundsPerMinute >= 301) {
				loops = std::min(info.burstRounds, 0xffff);
				state.skip = info.burstRounds - 1;
			}
		}
	} else if (samples == 4) {
		// Four samples (the grenades' throws): 1 while the fire state is 2
		// (held), and at the end 0 (a single), or after a hold 2, or 3 when
		// the fire component's slot 0xe0 value is at least 0.5 (it is
		// always 1: after a hold, 3).
		if (info.held) {
			state.burst = true;
			sample = 1;
		} else {
			sample = state.burst ? (info.heldValue >= 0.5f ? 3 : 2) : 0;
			state.burst = false;
		}
	} else {
		return; // two, three or no samples: nothing (0x005dbdc0 plays only 1 or 4)
	}
	if (!m_manager.hasSound(name)) {
		return;
	}
	if (m_log) {
		std::printf("sound: %s%s%s\n", name.c_str(), head ? " (first person)" : "", loops == 0 ? " loops" : "");
	}
	if (onTrigger) {
		onTrigger({name, head ? m_manager.listenerPosition() : position, head, sample});
	}
	// The set-up (0x005dc450) makes each slot's sound once, and every shot
	// plays that one: of its two voices (BF2142Audio 0x10017950) a shot takes
	// the free or the older one, so the last shot, or a burst's tail, rings on
	// under it, and a gun never holds more.
	ISound*& sound = state.fire[static_cast<size_t>(slot)];
	if (!sound) {
		sound = create(name, 0);
	}
	if (!sound) {
		return;
	}
	sound->setParameter(0, head ? 0 : object);
	sound->setHeadRelative(head);
	if (head) {
		sound->setTransform(nullptr);
	} else {
		// Retail plays these with no position (slots 4 / 8): the sound sits
		// on its object's transform, so a loop moves with the gun. A copied
		// position left a vehicle's looping 3P fire behind as it moved.
		if (!state.place) {
			state.place = std::make_shared<Transform>();
		}
		moveWeapon(state, position, state.place->m_velocity);
		sound->setTransform(state.place.get());
	}
	if (sample >= 0) {
		sound->playSampleLooped(sample, 1);
	} else {
		sound->playLooped(loops);
	}
}

void GameSounds::reload(WeaponState& state, const std::string& prefix, bool firstPerson, const Vec3& position,
	uint32_t object, int reloadState)
{
	// 0x005dbfe0: state 2 nothing; Reload1P in first person, else
	// Reload3P. With one or two samples sample 0 unless that sound still
	// plays; event 7 sample 1 of two; three samples: a shell reload's
	// first (4) sample 0, its middle (5) sample 1, its last (6) sample 1
	// after a first, else 0. A magazine (3) with three samples: nothing.
	// The burst's skips end (+0x3c = 0).
	if (reloadState == 2) {
		return;
	}
	state.reloaded = true;
	const int slot = firstPerson ? 0 : 1;
	const std::string name = prefix + (firstPerson ? "Reload1P" : "Reload3P");
	state.skip = 0;
	if (!m_manager.hasSound(name)) {
		return;
	}
	const int samples = sampleCount(name);
	int sample = -1;
	ISound*& kept = state.reload[static_cast<size_t>(slot)];
	if (reloadState == 7) {
		if (samples != 2) {
			return;
		}
		sample = 1;
	} else if (samples == 1 || samples == 2) {
		if (kept && kept->isPlaying()) {
			return;
		}
		sample = 0;
	} else if (samples == 3) {
		switch (reloadState) {
		case 4:
			state.reloadPart = 1;
			sample = 0;
			break;
		case 5:
			sample = 1;
			break;
		case 6:
			sample = state.reloadPart != 0 ? 1 : 0;
			state.reloadPart = 2;
			break;
		default:
			return;
		}
	} else {
		return;
	}
	if (m_log) {
		std::printf("sound: %s sample %d%s\n", name.c_str(), sample, firstPerson ? " (first person)" : "");
	}
	if (onTrigger) {
		onTrigger({name, firstPerson ? m_manager.listenerPosition() : position, firstPerson, sample});
	}
	ISound* sound = create(name, firstPerson ? 0 : object);
	if (!sound) {
		return;
	}
	if (firstPerson) {
		sound->setHeadRelative(true);
		sound->playSampleLooped(sample, 1);
	} else {
		sound->playSampleAtLooped(&position, sample, 1);
	}
	if (kept) {
		kept->release();
	}
	kept = sound;
}

void GameSounds::weapon(WeaponEvent event, const std::string& weaponTemplate, bool firstPerson, const Vec3& position,
	bool muteOnFire, uint64_t user, uint32_t object, const FireInfo* fireInfo, int reloadState)
{
	const std::string prefix = "S_" + weaponTemplate + "_";
	WeaponState& state = m_weapons[user];
	if (state.weapon != weaponTemplate) {
		// Another weapon in hand. The last one's component stays with it in the
		// kit: putting it away (0x005dc2d0) lets its loop go and cuts its
		// reload. A draw starts the counters afresh (0x005dc1d0).
		if (!state.weapon.empty()) {
			releaseTrigger(user);
			for (ISound* sound : state.reload) {
				if (sound) {
					sound->stopImmediately();
				}
			}
			m_stowed[{user, state.weapon}] = std::move(state);
		}
		auto kept = m_stowed.extract({user, weaponTemplate});
		state = kept ? std::move(kept.mapped()) : WeaponState {};
		state.weapon = weaponTemplate;
		state.skip = state.reloadPart = 0;
		state.burst = state.reloaded = false;
	}
	state.lastTick = m_tick;
	const auto person = [&](const char* first, const char* third) {
		if (firstPerson) {
			playFirstPerson(prefix + first);
		} else {
			play(prefix + third, position, object);
		}
	};
	switch (event) {
	case WeaponEvent::Fire:
		if (firstPerson && muteOnFire) {
			m_firingTick = m_tick;
		}
		fire(state, prefix, firstPerson, position, muteOnFire, object, fireInfo ? *fireInfo : FireInfo {});
		break;
	case WeaponEvent::Reload:
		reload(state, prefix, firstPerson, position, object, reloadState);
		break;
	case WeaponEvent::Deploy: {
		state.reloaded = false; // 0x005dc1d0 clears +0x41 with each draw
		// Not again within 9 ticks of the last (+0x48).
		const auto last = m_lastDeploy.find(weaponTemplate);
		if (last != m_lastDeploy.end() && m_tick - last->second <= 9) {
			break;
		}
		m_lastDeploy[weaponTemplate] = m_tick;
		person("Deploy1P", "Deploy3P");
		break;
	}
	case WeaponEvent::Zoom:
		// 0x005dc250: first person only.
		if (firstPerson) {
			playFirstPerson(prefix + "Zoom");
		}
		break;
	case WeaponEvent::SwitchFireRate:
		// 0x005dc290: first person only.
		if (firstPerson) {
			playFirstPerson(prefix + "SwitchFireRate");
		}
		break;
	case WeaponEvent::TriggerClick:
		// 0x005dc160: the first click after a reload event since the draw
		// (+0x41) plays BoltClick (its +0x1c, in either view), else
		// TriggerClick (+0x20) in first person only; +0x41 is cleared.
		if (std::exchange(state.reloaded, false)) {
			person("BoltClick", "BoltClick");
		} else if (firstPerson) {
			playFirstPerson(prefix + "TriggerClick");
		}
		break;
	}
}

} // namespace dice::hfe::sound
