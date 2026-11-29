#include "LogFile.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <thread>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#define BF_DUP _dup
#define BF_DUP2 _dup2
#define BF_READ _read
#define BF_WRITE _write
#define BF_CLOSE _close
#else
#include <unistd.h>
#define BF_DUP dup
#define BF_DUP2 dup2
#define BF_READ read
#define BF_WRITE write
#define BF_CLOSE close
#endif

namespace dice::hfe::logfile {

namespace {

std::FILE* g_file = nullptr;
std::mutex g_mutex;
bool g_atExit = false;

struct Stream {
	int fd = -1;      // 1 or 2
	int saved = -1;   // the terminal's (or whatever it was)
	int readEnd = -1; // of the pipe now on fd
	std::thread reader;
};
Stream g_streams[2];

bool makePipe(int ends[2])
{
#ifdef _WIN32
	return _pipe(ends, 1 << 16, _O_BINARY | _O_NOINHERIT) == 0;
#else
	return pipe(ends) == 0;
#endif
}

std::tm localTime(std::time_t t)
{
	std::tm out {};
#ifdef _WIN32
	localtime_s(&out, &t);
#else
	localtime_r(&t, &out);
#endif
	return out;
}

std::string stampNow()
{
	const auto now = std::chrono::system_clock::now();
	const std::tm tm = localTime(std::chrono::system_clock::to_time_t(now));
	const long long ms =
		std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
	return stamp(((tm.tm_hour * 60LL + tm.tm_min) * 60 + tm.tm_sec) * 1000 + ms);
}

// One stream's pipe to its old destination and, line by line, to the file.
void pump(Stream* stream)
{
	std::string line;
	char buffer[4096];
	for (;;) {
		const auto got = BF_READ(stream->readEnd, buffer, sizeof buffer);
		if (got <= 0) {
			break;
		}
		for (long long sent = 0; sent < got;) {
			const auto wrote = BF_WRITE(stream->saved, buffer + sent, static_cast<unsigned>(got - sent));
			if (wrote <= 0) {
				break; // no terminal (a windowed start): the file still gets it
			}
			sent += wrote;
		}
		for (long long i = 0; i < got; ++i) {
			if (buffer[i] != '\n') {
				line += buffer[i];
				continue;
			}
			const std::lock_guard<std::mutex> lock(g_mutex);
			if (g_file) {
				std::fprintf(g_file, "%s%s\n", stampNow().c_str(), line.c_str());
				std::fflush(g_file);
			}
			line.clear();
		}
	}
	const std::lock_guard<std::mutex> lock(g_mutex);
	if (g_file && !line.empty()) {
		std::fprintf(g_file, "%s%s\n", stampNow().c_str(), line.c_str());
		std::fflush(g_file);
	}
}

} // namespace

std::string stamp(long long ms)
{
	char text[32];
	std::snprintf(text, sizeof text, "%02lld:%02lld:%02lld.%03lld ", ms / 3600000 % 24, ms / 60000 % 60, ms / 1000 % 60,
		ms % 1000);
	return text;
}

std::string commandLine(int argc, char** argv)
{
	std::string out;
	for (int i = 0; i < argc; ++i) {
		std::string arg = argv[i];
		const std::string before = i > 0 ? argv[i - 1] : "";
		if (before == "--login") {
			// name:password[@soldier]: the password out.
			const size_t colon = arg.find(':');
			if (colon != std::string::npos && arg.rfind("--", 0) != 0) {
				const size_t at = arg.find('@', colon);
				arg = arg.substr(0, colon) + ":***" + (at == std::string::npos ? "" : arg.substr(at));
			}
		} else if (before == "--menu-script" && arg.find("type:") != std::string::npos) {
			arg = "*** (a script that types text: left out)"; // it may type a password
		} else if ((before.rfind("-", 0) == 0 || before.rfind("+", 0) == 0) && before.find(' ') == std::string::npos
			&& (before.find("assword") != std::string::npos || before.find("cdkey") != std::string::npos
				|| before.find("cdKey") != std::string::npos)) {
			arg = "***"; // an option named for a password or a CD key: its value
		}
		if (arg.find(' ') != std::string::npos) {
			arg = '"' + arg + '"';
		}
		out += (i ? " " : "") + arg;
	}
	return out;
}

bool start(const std::string& path, const std::vector<std::string>& header)
{
	if (g_file) {
		return true;
	}
	std::FILE* file = std::fopen(path.c_str(), "w");
	if (!file) {
		std::fprintf(stderr, "--log: can't write %s\n", path.c_str());
		return false;
	}
	const std::time_t t = std::time(nullptr);
	const std::tm tm = localTime(t);
	char date[64];
	std::strftime(date, sizeof date, "%Y-%m-%d %H:%M:%S %z", &tm);
	std::fprintf(file, "# bf2142 log, started %s\n", date);
	for (const std::string& line : header) {
		std::fprintf(file, "# %s\n", line.c_str());
	}
	std::fflush(file);
	std::fflush(stdout);
	std::fflush(stderr);
	g_file = file;
	std::FILE* const files[2] = {stdout, stderr};
	for (int i = 0; i < 2; ++i) {
		Stream& s = g_streams[i];
		int ends[2];
		s.fd = i + 1;
		s.saved = BF_DUP(s.fd);
		if (!makePipe(ends)) {
			continue; // this stream stays as it was
		}
		BF_DUP2(ends[1], s.fd);
		BF_CLOSE(ends[1]);
		s.readEnd = ends[0];
		// A pipe isn't a terminal: without this the C library would hold
		// the lines back in its buffer, and a crash would lose them.
#ifdef _WIN32
		std::setvbuf(files[i], nullptr, _IONBF, 0);
#else
		std::setvbuf(files[i], nullptr, i == 0 ? _IOLBF : _IONBF, 0);
#endif
		s.reader = std::thread(pump, &s);
	}
	if (!g_atExit) {
		g_atExit = true;
		std::atexit(stop);
	}
	return true;
}

void stop()
{
	if (!g_file) {
		return;
	}
	std::fflush(stdout);
	std::fflush(stderr);
	for (Stream& s : g_streams) {
		if (s.readEnd < 0) {
			continue;
		}
		BF_DUP2(s.saved, s.fd); // closes the pipe's last write end: the reader sees the end
		s.reader.join();
		BF_CLOSE(s.readEnd);
		BF_CLOSE(s.saved);
		s.readEnd = s.saved = -1;
	}
	const std::lock_guard<std::mutex> lock(g_mutex);
	std::fclose(g_file);
	g_file = nullptr;
}

} // namespace dice::hfe::logfile
