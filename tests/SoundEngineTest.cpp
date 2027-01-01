// Runs real BF2142 sound files through the engine. Needs extracted game
// sounds in $BF2142_SOUND_TEST_DIR (skipped otherwise) and plays them on
// OpenAL Soft's silent "null" driver.
#include "Sound/SoundEngine/EnhancedAudio.h"
#include "Sound/SoundEngine/ISoundEngine.h"
#include "Sound/SoundEngine/Music.h"
#include "Sound/SoundEngine/SoundEnvelope.h"
#include "Sound/SoundEngine/OpenALSample.h"
#include "Sound/SoundEngine/Sound.h"
#include "Sound/SoundEngine/SoundFile.h"
#include "Sound/SoundEngine/WavFileFormat.h"
#include "SilentWav.h"
#include "TestMain.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace snd = dice::hfe::sound;

namespace {

const char* testDir() { return std::getenv("BF2142_SOUND_TEST_DIR"); }

std::string path(const char* relative) { return std::string(testDir()) + "/" + relative; }

} // namespace

TEST(Music_ClearingTrackCannotRestartPreviousSong)
{
	if (!testDir()) {
		return;
	}
#ifdef _WIN32
	_putenv_s("ALSOFT_DRIVERS", "null");
#else
	test::setEnv("ALSOFT_DRIVERS", "null");
#endif
	auto* engine = snd::getSoundEngine();
	CHECK(engine->initialize(0, "Software Audio", 16) == 0);
	const std::string song = path("Music/2142MenuMusic.ogg");
	CHECK(snd::music::playTrack(song.c_str()));
	CHECK(snd::music::start());
	CHECK(snd::music::playTrack(nullptr));
	CHECK(!snd::music::start());
	snd::music::stop(0);
	engine->shutdown();
	snd::shutdownSoundEngine();
}

TEST(Music_ReplacingTrackStopsPreviousPlayer)
{
	if (!testDir()) {
		return;
	}
#ifdef _WIN32
	_putenv_s("ALSOFT_DRIVERS", "null");
#else
	test::setEnv("ALSOFT_DRIVERS", "null");
#endif
	auto* engine = snd::getSoundEngine();
	CHECK(engine->initialize(0, "Software Audio", 16) == 0);
	CHECK(snd::music::playTrack(path("Music/2142MenuMusic.ogg").c_str()));
	CHECK(snd::music::start());
	CHECK(snd::music::setTrack(path("Ambient/Cerbere.ogg").c_str()));
	CHECK(!snd::music::stop(0)); // selecting another track must have joined the old player
	CHECK(snd::music::start());
	CHECK(snd::music::playTrack(nullptr));
	engine->shutdown();
	snd::shutdownSoundEngine();
}

TEST(Wav_LoopPointsFromCueAndLabel)
{
	if (!testDir()) {
		return;
	}
	snd::WavData wav;
	CHECK(snd::readWavFile(path("Effects/Grenade_fuse_loop.wav").c_str(), wav));
	CHECK(wav.channels >= 1 && wav.sampleRate > 0);
	CHECK(wav.hasLoop);
	CHECK(wav.loopStart >= 0 && wav.loopStart < wav.loopEnd);
	CHECK(wav.loopEnd <= static_cast<int32_t>(wav.frames) + 1);

	snd::WavData plain;
	CHECK(snd::readWavFile(path("Cockpits/Missile_Warning.wav").c_str(), plain));
	CHECK(!plain.hasLoop && plain.loopEnd == static_cast<int32_t>(plain.frames));
}

// A synthetic WAV with a cue point and an "adtl ltxt" region: 1000 frames of
// start block, a 2000 frame loop block, 3000 frames of end block.
TEST(Wav_LoopRegionSplitsStartLoopAndEndBlocks)
{
	const auto u32 = [](std::vector<uint8_t>& v, uint32_t x) { for (int i = 0; i < 4; ++i) v.push_back(uint8_t(x >> (8 * i))); };
	const auto tag = [](std::vector<uint8_t>& v, const char* t) { v.insert(v.end(), t, t + 4); };
	std::vector<uint8_t> riff;
	tag(riff, "WAVE");
	tag(riff, "fmt "); u32(riff, 16);
	riff.insert(riff.end(), {1, 0, 1, 0}); u32(riff, 44100); u32(riff, 88200); riff.insert(riff.end(), {2, 0, 16, 0});
	tag(riff, "cue "); u32(riff, 28); u32(riff, 1); u32(riff, 1); u32(riff, 1000); tag(riff, "data"); u32(riff, 0); u32(riff, 0); u32(riff, 1000);
	tag(riff, "LIST"); u32(riff, 32); tag(riff, "adtl"); tag(riff, "ltxt"); u32(riff, 20); u32(riff, 1); u32(riff, 2000);
	tag(riff, "rgn "); u32(riff, 0); u32(riff, 0);
	tag(riff, "data"); u32(riff, 6000 * 2); riff.resize(riff.size() + 6000 * 2);
	std::vector<uint8_t> file;
	tag(file, "RIFF"); u32(file, uint32_t(riff.size())); file.insert(file.end(), riff.begin(), riff.end());
	const std::string tmp = std::string(std::getenv("TMPDIR") ? std::getenv("TMPDIR") : "/tmp") + "/bf2142_loop_region.wav";
	FILE* f = std::fopen(tmp.c_str(), "wb");
	CHECK(f != nullptr);
	if (!f) {
		return;
	}
	std::fwrite(file.data(), 1, file.size(), f);
	std::fclose(f);
	snd::WavData wav;
	CHECK(snd::readWavFile(tmp.c_str(), wav));
	std::remove(tmp.c_str());
	CHECK(wav.hasLoop && wav.loopStart == 1000 && wav.loopEnd == 3000 && wav.frames == 6000);
}

// The walker cannon (as_heavy_mech main cannon, loopCount 0, stopType 1): a
// 0.15 s loop block followed by a 1.4 s tail. Held fire loops the block
// (the whole file lasts 1.5 s) and the release plays the tail out.
TEST(SoundEngine_WalkerCannonLoopsBlockAndPlaysTailOnRelease)
{
	if (!testDir()) {
		return;
	}
	snd::WavData wav;
	CHECK(snd::readWavFile(path("Weapons/300rpm_medium_cannon/300rpm_medium_cannon_3p.wav").c_str(), wav));
	CHECK(wav.hasLoop && wav.loopStart == 0 && wav.loopEnd > 0 && wav.loopEnd < int32_t(wav.frames) / 4);

	test::setEnv("ALSOFT_DRIVERS", "null");
	snd::ISoundEngine* engine = snd::getSoundEngine();
	CHECK(engine->initialize(0, "Software Audio", 16) == 0);
	snd::ISoundTemplate* templ = engine->createTemplate();
	templ->setSoundFilename(path("Weapons/300rpm_medium_cannon/300rpm_medium_cannon_1p.wav").c_str());
	templ->setIs3dSound(false);
	templ->setLoopCount(0);
	templ->setStopType(1);
	snd::ISound* gun = templ->createSound();
	engine->reloadSoundFiles();
	const auto run = [&](int ms) {
		for (int t = 0; t < ms; t += 20) {
			engine->update(1);
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		}
	};
	gun->playLooped(0);
	run(2200); // longer than the whole file
	CHECK(gun->isPlaying());
	gun->stop();
	run(400);
	CHECK(gun->isPlaying()); // the tail, not a cut
	run(2400);
	CHECK(!gun->isPlaying());
	gun->release();
	templ->release();
	engine->shutdown();
	snd::shutdownSoundEngine();
}

TEST(SoundEngine_PlaysWavAndOgg)
{
	if (!testDir()) {
		return;
	}
#ifdef _WIN32
	_putenv_s("ALSOFT_DRIVERS", "null");
#else
	test::setEnv("ALSOFT_DRIVERS", "null");
#endif
	snd::ISoundEngine* engine = snd::getSoundEngine();
	CHECK(engine->initialize(0, "Software Audio", 16) == 0);
	CHECK(engine->isInitialized());

	const snd::Vec3 listener {0, 0, 0};
	const snd::Vec3 forward {0, 0, 1};
	const snd::Vec3 up {0, 1, 0};
	engine->setListenerPosition(&listener);
	engine->setListenerOrientation(&forward, &up);

	// A 3D one-shot, a looping WAV with start/loop/end blocks, and a 2D Ogg stream.
	const std::string oneShotFile = path("Cockpits/Missile_Warning.wav");
	snd::ISoundTemplate* oneShot = engine->createTemplate();
	oneShot->setSoundFilename(oneShotFile.c_str());
	oneShot->setMinDistance(2.0f);
	oneShot->setHalfVolumeDistance(10.0f);

	const std::string loopFile = path("Effects/Grenade_fuse_loop.wav");
	snd::ISoundTemplate* loop = engine->createTemplate();
	loop->setSoundFilename(loopFile.c_str());
	loop->setLoopCount(0);

	const std::string streamFile = path("Ambient/Cerbere.ogg");
	snd::ISoundTemplate* stream = engine->createTemplate();
	stream->setSoundFilename(streamFile.c_str());
	stream->setIs3dSound(false);
	stream->setLoopCount(0);

	snd::ISound* a = oneShot->createSound();
	snd::ISound* b = loop->createSound();
	snd::ISound* c = stream->createSound();
	engine->reloadSoundFiles();

	const snd::Vec3 nearby {0, 0, 3};
	a->playAt(&nearby);
	b->play();
	c->play();
	int maxPlaying = 0;
	for (int frame = 0; frame < 30; ++frame) {
		engine->update(1);
		maxPlaying = std::max(maxPlaying, engine->statistics()->playingSamples);
	}
	CHECK(maxPlaying == 3);
	CHECK(b->isPlaying() && c->isPlaying());
	CHECK(engine->statistics()->streamingBuffers > 0);

	b->stop();
	c->stopImmediately();
	for (int frame = 0; frame < 120; ++frame) {
		engine->update(1);
	}
	CHECK(!c->isPlaying());

	a->release();
	b->release();
	c->release();
	oneShot->release();
	loop->release();
	stream->release();
	engine->shutdown();
	CHECK(!engine->isInitialized());
	snd::shutdownSoundEngine();
}

TEST(SoundEngine_RandomEnvelopeVariantsStayWithinAuthoredBounds)
{
	const snd::EnvelopePoint point {0.0f, 0.99f, 1.02f};
	snd::SoundEnvelope envelope(0, 1, 0.9f, 1.1f, true, &point, 1);
	for (unsigned seed = 0; seed < snd::SoundEnvelope::VariantCount; ++seed) {
		const float value = envelope.evaluate(0, seed);
		CHECK(value >= 0.99f && value <= 1.02f);
	}
}

// Enhanced audio: actual source offsets, not a simulated tick clock: the
// Shepherd gun has a long loop and pitch 0.8. At medium quality it must
// advance in 22050-Hz source frames and reroll only after a real loop, not
// four times too fast.
TEST(SoundEngine_StaticLoopTracksActualPitchedPlayback)
{
	if (!testDir()) return;
	test::setEnv("ALSOFT_DRIVERS", "null");
	snd::setEnhancedAudio(true);
	auto* engine = snd::getSoundEngine();
	CHECK(engine->initialize(1, "Software Audio", 16) == 0);
	auto* templ = engine->createTemplate();
	templ->setSoundFilename(path("Weapons/Miniguns/Drone_gun_mono.wav").c_str());
	templ->setIs3dSound(false);
	templ->setPitch(0.8f);
	auto* sound = static_cast<snd::Sound*>(templ->createSound());
	sound->setPlayFlags(snd::Sound::SkipStartBlock);
	engine->reloadSoundFiles();
	{
		snd::StaticSample sample(nullptr);
		sample.setSound(sound);
		auto* file = sample.soundFile();
		CHECK(file && file->loaded() && file->sampleRate() == 22050);
		if (file && file->loaded()) {
			CHECK(sample.start(file->loopStart(), 0) == snd::Sample::StartResult::Started);
			const auto seed = sample.pitchSeed;
			std::this_thread::sleep_for(std::chrono::milliseconds(220));
			sample.update();
			const int advanced = sample.playOffset() - file->loopStart();
			CHECK(advanced > 2000 && advanced < 6000);
			CHECK(sample.pitchSeed == seed);
			for (int i = 0; i < 80; ++i) {
				std::this_thread::sleep_for(std::chrono::milliseconds(20));
				sample.update();
			}
			CHECK(sample.pitchSeed > seed);
		}
	}
	sound->release();
	templ->release();
	engine->shutdown();
	snd::shutdownSoundEngine();
	snd::setEnhancedAudio(false);
}

// Retail (enhanced audio off): StaticSample's play offset (0x100133c0) asks
// OpenAL nothing. It is the loop's start while the loop plays, however far
// the source got, and the loop's end once stopped; the loop progress
// (0x10015e70) comes from the engine's ticks, so with the clock held the
// variation seeds never reroll.
TEST(SoundEngine_RetailStaticLoopOffsetFromFlags)
{
	if (!testDir()) return;
	test::setEnv("ALSOFT_DRIVERS", "null");
	snd::setEnhancedAudio(false);
	auto* engine = snd::getSoundEngine();
	CHECK(engine->initialize(1, "Software Audio", 16) == 0);
	auto* templ = engine->createTemplate();
	templ->setSoundFilename(path("Weapons/Miniguns/Drone_gun_mono.wav").c_str());
	templ->setIs3dSound(false);
	templ->setPitch(0.8f);
	auto* sound = static_cast<snd::Sound*>(templ->createSound());
	sound->setPlayFlags(snd::Sound::SkipStartBlock);
	engine->reloadSoundFiles();
	{
		snd::StaticSample sample(nullptr);
		sample.setSound(sound);
		auto* file = sample.soundFile();
		CHECK(file && file->loaded());
		if (file && file->loaded()) {
			CHECK(sample.start(file->loopStart(), 0) == snd::Sample::StartResult::Started);
			const auto seed = sample.pitchSeed;
			std::this_thread::sleep_for(std::chrono::milliseconds(220));
			sample.update();
			CHECK(sample.playOffset() == file->loopStart());
			for (int i = 0; i < 80; ++i) {
				std::this_thread::sleep_for(std::chrono::milliseconds(20));
				sample.update();
			}
			CHECK(sample.pitchSeed == seed);
			sample.stop(false);
			CHECK(sample.playOffset() == file->loopEnd());
		}
	}
	sound->release();
	templ->release();
	engine->shutdown();
	snd::shutdownSoundEngine();
}

// stopType 2 empties the queue and plays only the end block from offset 0.
// Enhanced audio's offset must read that as past the loop (progress 1), as
// retail's flags do: the start/loop bookkeeping from before the cut no
// longer describes the queue.
TEST(SoundEngine_StopType2OffsetIsPastTheLoop)
{
	if (!testDir()) return;
	test::setEnv("ALSOFT_DRIVERS", "null");
	for (const bool enhanced : {false, true}) {
		snd::setEnhancedAudio(enhanced);
		auto* engine = snd::getSoundEngine();
		CHECK(engine->initialize(0, "Software Audio", 16) == 0);
		auto* templ = engine->createTemplate();
		templ->setSoundFilename(path("Weapons/miniguns/AA_Gun_Rapid_fire_1p.wav").c_str());
		templ->setIs3dSound(false);
		templ->setLoopCount(0);
		templ->setStopType(2);
		auto* sound = static_cast<snd::Sound*>(templ->createSound());
		sound->setPlayFlags(snd::Sound::SkipStartBlock);
		engine->reloadSoundFiles();
		{
			snd::StaticSample sample(nullptr);
			sample.setSound(sound);
			auto* file = sample.soundFile();
			CHECK(file && file->loaded() && file->endBuffer()
				&& file->loopEnd() != static_cast<int32_t>(file->frames()));
			if (file && file->loaded()) {
				CHECK(sample.start(file->loopStart(), 0) == snd::Sample::StartResult::Started);
				std::this_thread::sleep_for(std::chrono::milliseconds(100));
				sample.update();
				CHECK(sample.playOffset() < file->loopEnd());
				CHECK(!sample.stop(false)); // the end block plays on
				for (int i = 0; i < 5; ++i) {
					CHECK(sample.playOffset() >= file->loopEnd());
					sample.update();
					CHECK(sample.loopProgress == 1.0f);
					std::this_thread::sleep_for(std::chrono::milliseconds(20));
				}
			}
		}
		sound->release();
		templ->release();
		engine->shutdown();
		snd::shutdownSoundEngine();
	}
	snd::setEnhancedAudio(false);
}

// stopType 2 (the walkers' AA guns, loopCount 0): the release cuts to the
// end block at once, a decaying echo (the PAC gun's 0.74 s, the US gun's
// 1.67 s), not the loop block again first. A looping OpenAL source reports
// no buffer processed, so the loop block was never unqueued and the gun
// fired another whole loop after the trigger was let go.
TEST(SoundEngine_StopType2CutsToTheEndBlock)
{
	if (!testDir()) return;
	test::setEnv("ALSOFT_DRIVERS", "null");
	snd::ISoundEngine* engine = snd::getSoundEngine();
	CHECK(engine->initialize(0, "Software Audio", 16) == 0);
	struct Gun { const char* file; float tail; };
	for (const Gun& gun : {Gun {"Weapons/miniguns/MiniGuns_fire_1p_HiTech_short_decay.wav", 0.74f},
			 Gun {"Weapons/miniguns/AA_Gun_Rapid_fire_1p.wav", 1.67f}}) {
		snd::ISoundTemplate* templ = engine->createTemplate();
		templ->setSoundFilename(path(gun.file).c_str());
		templ->setIs3dSound(false);
		templ->setLoopCount(0);
		templ->setStopType(2);
		snd::ISound* sound = templ->createSound();
		engine->reloadSoundFiles();
		const auto pump = [&] { engine->update(1); std::this_thread::sleep_for(std::chrono::milliseconds(10)); };
		sound->playLooped(0);
		const auto start = std::chrono::steady_clock::now();
		while (std::chrono::steady_clock::now() - start < std::chrono::milliseconds(300)) pump();
		sound->stop();
		const auto stopped = std::chrono::steady_clock::now();
		while (sound->isPlaying() && std::chrono::steady_clock::now() - stopped < std::chrono::seconds(5)) pump();
		const float played = std::chrono::duration<float>(std::chrono::steady_clock::now() - stopped).count();
		std::fprintf(stderr, "  %s: %.2f s after the stop (end block %.2f s)\n", gun.file, played, gun.tail);
		CHECK(played > gun.tail - 0.2f && played < gun.tail + 0.3f);
		sound->release();
		templ->release();
	}
	engine->shutdown();
	snd::shutdownSoundEngine();
}

// A released one-shot still playing detaches (BF2142Audio 0x10017900 ->
// 0x10017350): the matrix is copied, and the occlusion asked once more at
// its translation (the state's +0x38), not at the template's position plus
// the play offset.
TEST(SoundEngine_DetachedOcclusionAtTheMatrixTranslation)
{
	// A second of silence, 16-bit mono.
	const std::filesystem::path wavPath = std::filesystem::temp_directory_path() / "bf2142_detach_test.wav";
	{
		const uint32_t rate = 22050, frames = rate, bytes = frames * 2;
		std::FILE* f = std::fopen(wavPath.string().c_str(), "wb");
		CHECK(f != nullptr);
		if (!f) return;
		const auto u32 = [f](uint32_t v) { std::fwrite(&v, 4, 1, f); };
		const auto u16 = [f](uint16_t v) { std::fwrite(&v, 2, 1, f); };
		std::fwrite("RIFF", 1, 4, f);
		u32(36 + bytes);
		std::fwrite("WAVEfmt ", 1, 8, f);
		u32(16);
		u16(1);
		u16(1);
		u32(rate);
		u32(rate * 2);
		u16(2);
		u16(16);
		std::fwrite("data", 1, 4, f);
		u32(bytes);
		const std::vector<char> silence(bytes, 0);
		std::fwrite(silence.data(), 1, silence.size(), f);
		std::fclose(f);
	}
	struct Place final : snd::ISoundTransform {
		snd::Matrix4 matrix;
		snd::Vec3 v {};
		const snd::Matrix4* worldTransform() override { return &matrix; }
		const snd::Vec3* velocity() override { return &v; }
	} place;
	place.matrix.m[3][0] = 10;
	place.matrix.m[3][1] = 2;
	place.matrix.m[3][2] = -4;
	struct Query final : snd::ISoundOcclusion {
		std::vector<snd::Vec3> asked;
		float occlusion(snd::ISound*, const snd::Vec3* position) override
		{
			asked.push_back(*position);
			return 0.25f;
		}
	} query;
	test::setEnv("ALSOFT_DRIVERS", "null");
	snd::ISoundEngine* engine = snd::getSoundEngine();
	CHECK(engine->initialize(0, "Software Audio", 16) == 0);
	snd::ISoundTemplate* templ = engine->createTemplate();
	templ->setSoundFilename(wavPath.string().c_str());
	const snd::Vec3 templatePosition {1, 0, 0};
	templ->setPosition(&templatePosition);
	snd::ISound* sound = templ->createSound();
	engine->reloadSoundFiles();
	sound->setTransform(&place);
	sound->setOcclusion(&query);
	const snd::Vec3 offset {0, 3, 0};
	sound->playAt(&offset);
	engine->update(1);
	CHECK(sound->isPlaying());
	query.asked.clear();
	sound->release(); // detaches: the one-shot plays out
	CHECK(query.asked.size() == 1);
	if (!query.asked.empty()) {
		CHECK(query.asked[0].x == 10 && query.asked[0].y == 2 && query.asked[0].z == -4);
	}
	templ->release();
	engine->shutdown();
	snd::shutdownSoundEngine();
	std::error_code ignored;
	std::filesystem::remove(wavPath, ignored);
}

namespace {

// Four voices on the null device and two seconds of silence to play on them.
struct FewVoices {
	std::filesystem::path wav = test::silentWav(2);
	snd::ISoundEngine* engine = nullptr;
	std::vector<snd::ISoundTemplate*> templates;
	std::vector<snd::ISound*> sounds;
	FewVoices()
	{
		test::setEnv("ALSOFT_DRIVERS", "null");
		engine = snd::getSoundEngine();
		CHECK(engine->initialize(0, "Software Audio", 4) == 0);
	}
	~FewVoices()
	{
		for (snd::ISound* sound : sounds) {
			sound->stopImmediately();
			sound->release();
		}
		for (snd::ISoundTemplate* templ : templates) {
			templ->release();
		}
		engine->shutdown();
		snd::shutdownSoundEngine();
		std::error_code ignored;
		std::filesystem::remove(wav, ignored);
	}
	// At the listener: its priority is its volume, or 2 for a 2D sound. It
	// loops until stopped and then plays its pass out, as a rifle's shot.
	snd::ISound* play(float volume, bool is3d = true)
	{
		snd::ISoundTemplate* templ = engine->createTemplate();
		templ->setSoundFilename(wav.string().c_str());
		templ->setIs3dSound(is3d);
		templ->setVolume(volume);
		templ->setLoopCount(0);
		templ->setStopType(1);
		templates.push_back(templ);
		sounds.push_back(templ->createSound());
		engine->reloadSoundFiles();
		sounds.back()->play();
		return sounds.back();
	}
	void tick(int count = 1)
	{
		for (int i = 0; i < count; ++i) {
			engine->update(1);
		}
	}
	int playing() { return engine->statistics()->playingSamples; }
	int waiting() { return engine->statistics()->virtualSamples; }
	// Those that lost their voice, until they ask again five ticks later.
	int stolen() { return engine->statistics()->pendingSamples; }
	// Whether the sound has a voice: a waiting one leaves `playing` as it is.
	bool hasVoice(snd::ISound* sound)
	{
		const int before = playing();
		sound->stopImmediately();
		return playing() == before - 1;
	}
};

} // namespace

// With every voice taken, the loudest waiting sound is measured against the
// back of the playing list (BF2142Audio 0x100073ee), the quietest; one just
// started joins the front (0x10005f3e), so the next is not measured against
// it. A shot left waiting when its trigger is let go is never heard.
TEST(SoundEngine_TwoLoudSoundsInOneTickBothTakeAVoice)
{
	FewVoices v;
	for (int i = 0; i < 4; ++i) {
		v.play(0.2f);
	}
	v.tick();
	CHECK(v.playing() == 4 && v.waiting() == 0);
	snd::ISound* first = v.play(0.9f);
	snd::ISound* second = v.play(0.8f);
	v.tick();
	CHECK(v.playing() == 4 && v.waiting() == 0 && v.stolen() == 2);
	first->stop();
	second->stop();
	v.tick();
	CHECK(first->isPlaying() && second->isPlaying()); // both shots play out
}

// Equal priority: only a newer sound takes the voice (0x10007406), and the
// older ones it took them from don't take them back.
TEST(SoundEngine_EqualSoundTakesOnlyAnOlderVoice)
{
	FewVoices v;
	for (int i = 0; i < 5; ++i) {
		v.play(0.5f);
	}
	v.tick();
	CHECK(v.playing() == 4 && v.waiting() == 1 && v.stolen() == 0);
	snd::ISound* first = v.play(0.5f);
	snd::ISound* second = v.play(0.5f);
	v.tick();
	CHECK(v.playing() == 4 && v.waiting() == 1 && v.stolen() == 2);
	v.tick(10);
	CHECK(v.playing() == 4 && v.waiting() == 3 && v.stolen() == 0);
	CHECK(v.hasVoice(first) && v.hasVoice(second));
}

// Stopping a sound that waits for a voice ends it (0x100063c0..0x100063d3).
TEST(SoundEngine_SoundStoppedWhileWaitingNeverStarts)
{
	FewVoices v;
	snd::ISound* loud = nullptr;
	for (int i = 0; i < 4; ++i) {
		loud = v.play(0.9f);
	}
	snd::ISound* quiet = v.play(0.2f);
	v.tick();
	CHECK(v.playing() == 4 && v.waiting() == 1 && quiet->isPlaying());
	quiet->stop();
	CHECK(v.waiting() == 0 && !quiet->isPlaying());
	loud->stopImmediately();
	v.tick(10);
	CHECK(v.playing() == 3 && v.waiting() == 0 && v.stolen() == 0);
}

// The wound's voice (S_Injury, 2D) and the shots of the same tick all sound,
// and no later shot takes the wound's.
TEST(SoundEngine_WoundVoiceKeepsItsVoiceAmongShots)
{
	FewVoices v;
	for (int i = 0; i < 4; ++i) {
		v.play(0.2f);
	}
	v.tick();
	snd::ISound* wound = v.play(1.0f, false);
	v.play(0.8f);
	v.play(0.8f);
	v.tick();
	CHECK(v.playing() == 4 && v.waiting() == 0 && v.stolen() == 3);
	for (int i = 0; i < 4; ++i) {
		v.play(1.0f);
	}
	v.tick();
	CHECK(v.playing() == 4 && v.waiting() == 1 && v.stolen() == 6);
	CHECK(v.hasVoice(wound));
}

// However many come in one tick, they take the quieter voices and no more.
TEST(SoundEngine_LouderVoicesAreNotStolen)
{
	FewVoices v;
	snd::ISound* loud = v.play(0.9f);
	snd::ISound* louder = v.play(1.0f);
	v.play(0.2f);
	v.play(0.2f);
	v.tick();
	for (int i = 0; i < 4; ++i) {
		v.play(0.5f);
	}
	v.tick();
	CHECK(v.playing() == 4 && v.waiting() == 2 && v.stolen() == 2);
	v.tick(10);
	CHECK(v.playing() == 4 && v.waiting() == 4 && v.stolen() == 0);
	CHECK(v.hasVoice(loud) && v.hasVoice(louder));
}
