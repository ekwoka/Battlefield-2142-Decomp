#pragma once

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace test {

// A file of silence for a voice to play, mono, 16 bits at 22050 Hz. Its own
// name: the runner runs the tests side by side.
inline std::filesystem::path silentWav(uint32_t seconds)
{
	const std::filesystem::path path = std::filesystem::temp_directory_path()
		/ ("bf2142_silence_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".wav");
	const uint32_t rate = 22050, second = rate * 2, bytes = second * seconds, riff = 36 + bytes, format = 16;
	const uint16_t mono[] = {1, 1}, sample[] = {2, 16};
	if (std::FILE* f = std::fopen(path.string().c_str(), "wb")) {
		std::fwrite("RIFF", 1, 4, f);
		std::fwrite(&riff, 4, 1, f);
		std::fwrite("WAVEfmt ", 1, 8, f);
		std::fwrite(&format, 4, 1, f);
		std::fwrite(mono, 2, 2, f);
		std::fwrite(&rate, 4, 1, f);
		std::fwrite(&second, 4, 1, f);
		std::fwrite(sample, 2, 2, f);
		std::fwrite("data", 1, 4, f);
		std::fwrite(&bytes, 4, 1, f);
		const std::vector<char> silence(bytes, 0);
		std::fwrite(silence.data(), 1, silence.size(), f);
		std::fclose(f);
	}
	return path;
}

} // namespace test
