#pragma once

#include "Game/GameWorld.h"
#include "Main/GameAudio.h"
#include "SilentWav.h"
#include "Sound/Game/GameSounds.h"
#include "Sound/Game/SoundManager.h"
#include "Sound/Game/SoundObjectTemplate.h"
#include "Sound/SoundEngine/ISoundEngine.h"
#include "TestMain.h"
#include "World/ObjectTemplateManager.h"

#include <filesystem>
#include <initializer_list>
#include <map>
#include <optional>
#include <string>

namespace test {

// A round's guns through GameAudio on the null device. Only the named guns have
// a third-person fire sound: a second of silence that stops dead (stop type 0)
// with its trigger, so what plays is what is held.
struct GunEars {
	std::filesystem::path wav = silentWav(1);
	dice::hfe::sound::ISoundEngine* engine = nullptr;
	std::optional<dice::hfe::sound::SoundManager> manager;
	std::optional<dice::hfe::sound::GameSounds> sounds;
	std::optional<dice::hfe::GameAudio> audio;
	std::map<std::string, int> started; // by weapon: its fire sounds begun
	GunEars(dice::hfe::game::GameWorld& world, dice::hfe::world::ObjectManager& objects,
		dice::hfe::world::ObjectTemplateManager& templates, std::initializer_list<std::string> weapons)
	{
		namespace sound = dice::hfe::sound;
		setEnv("ALSOFT_DRIVERS", "null");
		engine = sound::getSoundEngine();
		CHECK(engine->initialize(0, "Software Audio", 32) == 0);
		manager.emplace(engine, templates);
		manager->registerTemplateType();
		sounds.emplace(*manager);
		for (const std::string& weapon : weapons) {
			const std::string name = "S_" + weapon + "_Fire3P";
			auto* t = dynamic_cast<sound::SoundObjectTemplate*>(templates.create(sound::SoundObjectTemplate::kClassId, name));
			CHECK(t != nullptr);
			if (t) {
				t->setSoundFilenames(wav.string());
				manager->soundTemplate(name)->setIs3dSound(true);
				manager->soundTemplate(name)->setStopType(0);
			}
		}
		engine->reloadSoundFiles();
		sounds->onTrigger = [this](const sound::GameSounds::Triggered& t) { ++started[t.name.substr(2, t.name.size() - 9)]; };
		audio.emplace(world, objects, templates, *manager, *sounds, nullptr);
	}
	GunEars(const GunEars&) = delete;
	~GunEars()
	{
		audio.reset();
		sounds.reset();
		manager.reset();
		engine->shutdown();
		dice::hfe::sound::shutdownSoundEngine();
		std::error_code ignored;
		std::filesystem::remove(wav, ignored);
	}
	// What the round's last tick set off; the sounds playing after it.
	int tick(const dice::hfe::sound::Vec3& from = {})
	{
		dice::hfe::GameAudio::Camera camera;
		camera.position = from;
		audio->tick(camera);
		return engine->statistics()->playingSamples;
	}
};

} // namespace test
