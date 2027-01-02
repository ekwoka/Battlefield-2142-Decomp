#include "SettingsObjects.h"

#include "Console/Console.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>

namespace dice::hfe::menu {

static std::string audioQualityName(std::string name)
{
	std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return name;
}

int audioQualityIndex(const std::string& quality)
{
	const std::string name = audioQualityName(quality);
	if (name == "low") return 2;
	if (name == "high" || name == "ultrahigh") return 0;
	return 1; // Medium and unknown profile values use the ordinary default.
}

int audioVoiceCount(const std::string& quality, double overrideCount)
{
	if (overrideCount >= 1 && overrideCount <= std::numeric_limits<int>::max()) {
		return static_cast<int>(overrideCount);
	}
	// 0x00925e28: Low 16, Medium 32, High 64, UltraHigh 128. The port's provider
	// is always the software one ("0"), and for a provider other than 3 or 4
	// 0x00496830 first rewrites UltraHigh as High: 64.
	const std::string name = audioQualityName(quality);
	if (name == "low") return 16;
	if (name == "high" || name == "ultrahigh") return 64;
	return 32;
}

std::string consoleQuotable(const std::string& text, size_t maxLength)
{
	std::string out;
	out.reserve(std::min(text.size(), maxLength));
	for (const char c : text) {
		const auto u = static_cast<unsigned char>(c);
		if (c == '"') {
			out += '\'';
		} else if (u < 0x20 || u == 0x7f) {
			out += ' ';
		} else {
			if (c == '>') {
				while (!out.empty() && out.back() == ' ') {
					out.pop_back();
				}
			}
			out += c;
		}
	}
	if (out.size() > maxLength) {
		size_t end = maxLength;
		while (end > 0 && (static_cast<unsigned char>(out[end]) & 0xc0) == 0x80) {
			--end; // not inside a UTF-8 sequence
		}
		out.resize(end);
	}
	return out;
}

std::string quotedConsoleArgument(const std::string& text, size_t maxLength)
{
	return "\"" + consoleQuotable(text, maxLength) + "\"";
}


namespace {

// One console call of a settings object: its name, its arguments' types
// (i int, f float, b bool, s text written bare, q text written in
// quotes), its default (the constructors' values: GeneralSettings
// 0x0049bd20 / 0x0049bdf0; the others as the menu's pages start), and
// whether each call adds an entry (lists) instead of setting a value.
struct Field {
	const char* method; // "GeneralSettings.setMaxBots"
	const char* types;
	const char* fallback;
	bool list = false;
	bool property = false; // a console property (AudioSettings.voipEnabled)
};

// In each writer's order.
const Field kGeneral[] = {
	{"GeneralSettings.setPlayedVOHelp", "q", "", true},
	{"GeneralSettings.setSortOrder", "i", "0"},
	{"GeneralSettings.setSortKey", "q", ""},
	{"GeneralSettings.setNumRoundsPlayed", "i", "0"},
	{"GeneralSettings.setServerFilter", "q", ""},
	{"GeneralSettings.addFavouriteServer", "qiqi", "", true},
	{"GeneralSettings.addServerHistory", "qiqi", "", true},
	{"GeneralSettings.setHUDTransparency", "f", "255"},
	{"GeneralSettings.setCrosshairColor", "iiii", "255 255 255 255"},
	{"GeneralSettings.setBuddytagColor", "iii", "0 0 0"},
	{"GeneralSettings.setSquadtagColor", "iii", "0 255 0"},
	{"GeneralSettings.setMinimapRotate", "b", "1"},
	{"GeneralSettings.setMinimapTransparency", "f", "170"},
	{"GeneralSettings.setViewIntroMovie", "b", "1"},
	{"GeneralSettings.setOutOfVoting", "b", "0"},
	{"GeneralSettings.setBFTVSaveDirectory", "q", ""},
	{"GeneralSettings.setConfirmQuit", "b", "0"},
	{"GeneralSettings.setMapIconAlphaTransparency", "f", "255"},
	{"GeneralSettings.setMaxBots", "i", "16"},
	{"GeneralSettings.setMaxBotsIncludeHumans", "b", "1"},
	{"GeneralSettings.setBotSkill", "f", "0.5"},
	{"GeneralSettings.setAutoScreenshot", "i", "0"},
	{"GeneralSettings.setIgnoreBuddyRequests", "i", "0"},
	{"GeneralSettings.setCameraShake", "i", "1"},
	{"GeneralSettings.setColorBlindFriendly", "i", "0"},
	{"GeneralSettings.setHelpPopups", "i", "1"},
	{"GeneralSettings.setKillMessagesFilter", "i", "1"}, // +0x100..0x108 = 1 (0x0049a1a0, the constructor's slot 0x2c)
	{"GeneralSettings.setRadioMessagesFilter", "i", "1"},
	{"GeneralSettings.setChatMessagesFilter", "i", "1"},
	{"GeneralSettings.setLastAwardsCheckDate", "i", "0"},
	{"GeneralSettings.setAllowPunkBuster", "b", "1"},
	{"GeneralSettings.setItemSelectionReverseItems", "b", "1"}, // +0xb5 = 1 (0x0049a170, the constructor's slot 0x28)
	{"GeneralSettings.setToggleFilters", "i", "312194"}, // 0x4c382
	{"GeneralSettings.setAutoReload", "b", "1"}, // +0xb6 = 1 (0x0049a170)
	{"GeneralSettings.setConnectionType", "i", "5"}, // +0xc4 = 5 (0x0049a170)
	{"GeneralSettings.setLCDDisplayModes", "i", "0"},
	{"GeneralSettings.setConfirmLaunchEADownloader", "b", "0"},
	{"GeneralSettings.setConfirmLaunchBFWeb", "b", "0"},
	{"GeneralSettings.setConfirmDuplicateKey", "b", "0"},
	{"GeneralSettings.setConfirmLogout", "b", "0"},
	{"GeneralSettings.setConfirmDiscardBuddyMessages", "b", "0"},
	{"GeneralSettings.setConfirmInstantAction", "b", "0"},
	{"GeneralSettings.setConfirmReservedSlotsWarning", "b", "0"},
};

// Properties in the console (0x004112c0..0x00412254); the writer writes
// them as setX, which the console maps to property X.
const Field kAudio[] = {
	{"AudioSettings.voipEnabled", "b", "0", false, true},
	{"AudioSettings.voipPlaybackVolume", "f", "0.5", false, true},
	{"AudioSettings.voipCaptureVolume", "f", "0.5", false, true},
	{"AudioSettings.voipCaptureThreshold", "f", "0.5", false, true},
	{"AudioSettings.voipBoostEnabled", "b", "0", false, true},
	{"AudioSettings.voipUsePushToTalk", "b", "1", false, true},
	{"AudioSettings.provider", "q", "software", false, true}, // 0x004960a0
	{"AudioSettings.soundQuality", "q", "Medium", false, true},
	{"AudioSettings.effectsVolume", "f", "1", false, true},
	{"AudioSettings.musicVolume", "f", "1", false, true},
	{"AudioSettings.helpVoiceVolume", "f", "1", false, true},
	{"AudioSettings.englishOnlyVoices", "b", "0", false, true},
	{"AudioSettings.enableEAX", "b", "0", false, true},
	{"AudioSettings.alwaysAllowSystemOpenAL", "b", "0", false, true},
	{"AudioSettings.forceNumberOfVoices", "i", "0", false, true},
};

const Field kVideo[] = {
	{"VideoSettings.setTerrainQuality", "i", "3"},
	{"VideoSettings.setGeometryQuality", "i", "3"},
	{"VideoSettings.setLightingQuality", "i", "3"},
	{"VideoSettings.setDynamicLightingQuality", "i", "2"},
	{"VideoSettings.setDynamicShadowsQuality", "i", "2"},
	{"VideoSettings.setEffectsQuality", "i", "3"},
	{"VideoSettings.setTextureQuality", "i", "3"},
	{"VideoSettings.setTextureFilteringQuality", "i", "3"},
	{"VideoSettings.setResolution", "s", "1280x720@60Hz"},
	{"VideoSettings.setAntialiasing", "s", "Off"},
	{"VideoSettings.setViewDistanceScale", "f", "1"},
	{"VideoSettings.setUseBloom", "b", "1"},
	{"VideoSettings.setVideoOptionScheme", "i", "3"},
};

const Field kGlobal[] = {
	{"GlobalSettings.setDefaultUser", "q", ""},
	{"GlobalSettings.setLastOnlineUser", "q", ""},
	{"GlobalSettings.setEncryptedLogin", "q", ""},
	{"GlobalSettings.setNamePrefix", "q", ""},
};

// LocalProfile's are properties named set... in the console table.
const Field kProfile[] = {
	{"LocalProfile.setName", "q", "", false, true},
	{"LocalProfile.setGamespyNick", "q", "", false, true},
	{"LocalProfile.setEAOnlineMasterAccount", "q", "", false, true},
	{"LocalProfile.setEAOnlineSubAccount", "q", "", false, true},
	{"LocalProfile.setEmail", "q", "", false, true},
	{"LocalProfile.setTotalPlayedTime", "f", "0"},
	{"LocalProfile.setNumTimesLoggedIn", "i", "0", false, true},
	{"LocalProfile.setRank", "i", "0", false, true},
	{"LocalProfile.setCareerPoints", "i", "0", false, true},
	{"LocalProfile.setLastBaseUpdate", "i", "0", false, true},
	{"LocalProfile.setCurrentProfileLatestAwards", "qqq", "", true},
	{"LocalProfile.setCurrentProfileMuted", "i", "", true},
	{"LocalProfile.setCurrentProfileHeavyArmor", "iib", "", true},
	{"LocalProfile.setCurrentProfileKitSetting", "iiii", "", true},
	{"LocalProfile.addDemoBookmark", "qqqi", "", true},
};

// The rewrite's own file in the profile, Enhanced.con (port addition): the
// enhanced mode's menu settings, kept out of General.con so that file
// stays as the original writes it (an unknown line there would be a
// console error to the original).
const Field kEnhanced[] = {
	{"GeneralSettings.setSingleplayBotCount", "i", "16"}, // enhanced.singleplayBotCount's target (MenuBindings)
};

// "GeneralSettings.setMaxBots" -> "GeneralSettings.MaxBots",
// "AudioSettings.voipEnabled" -> "AudioSettings.VoipEnabled".
std::string keyOf(const std::string& method)
{
	const size_t dot = method.find('.');
	std::string name = method.substr(dot + 1);
	if ((name.compare(0, 3, "set") == 0 || name.compare(0, 3, "add") == 0) && name.size() > 3
		&& std::isupper(static_cast<unsigned char>(name[3]))) {
		name = name.substr(3);
	}
	name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
	return method.substr(0, dot) + "." + name;
}

// The writer's spelling: properties as setX.
std::string writtenName(const Field& field)
{
	if (!field.property) {
		return field.method;
	}
	const std::string key = keyOf(field.method);
	const size_t dot = key.find('.');
	return key.substr(0, dot) + ".set" + key.substr(dot + 1);
}

// An argument as the writer puts it: numbers as typed, bools 0/1, quoted
// text in quotes. Text is made safe for the console first
// (consoleQuotable), so no value ends its argument or its line.
std::string formatArgs(const char* types, const std::vector<std::string>& args)
{
	std::string out;
	for (size_t i = 0; types[i]; ++i) {
		const std::string arg = i < args.size() ? args[i] : std::string();
		if (i) {
			out += ' ';
		}
		switch (types[i]) {
		case 'q': out += quotedConsoleArgument(arg); break;
		case 's': {
			std::string bare = consoleQuotable(arg);
			bare.erase(0, bare.find_first_not_of('>')); // a bare '>' after the blank would redirect
			out += bare;
			break;
		}
		case 'b': out += std::atoi(arg.c_str()) != 0 ? "1" : "0"; break;
		case 'i': out += std::to_string(std::atol(arg.c_str())); break;
		case 'f': {
			std::ostringstream number;
			number << std::atof(arg.c_str()); // ostream's float, as the writer's <<
			out += number.str();
			break;
		}
		default: out += arg; break;
		}
	}
	return out;
}

// A list entry's arguments as Console::tokenize splits them: words
// between blanks, or text between quotes (a quote always opens or closes
// one; an unclosed one runs to the end).
std::vector<std::string> splitEntry(const std::string& entry)
{
	std::vector<std::string> words;
	size_t pos = 0;
	while (pos < entry.size()) {
		while (pos < entry.size() && std::isspace(static_cast<unsigned char>(entry[pos]))) {
			++pos;
		}
		if (pos >= entry.size()) {
			break;
		}
		std::string word;
		bool quoted = false;
		while (pos < entry.size()) {
			const char c = entry[pos++];
			if (!quoted && (c == ' ' || c == '\t')) {
				break;
			}
			if (c == '"') {
				if (quoted) {
					break;
				}
				quoted = true;
				continue;
			}
			word.push_back(c);
		}
		words.push_back(std::move(word));
	}
	return words;
}

std::vector<std::string> splitValue(const std::string& value, size_t count)
{
	if (count <= 1) {
		return {value};
	}
	std::istringstream words(value);
	std::vector<std::string> out;
	for (std::string word; words >> word;) {
		out.push_back(word);
	}
	return out;
}

template <size_t N>
std::string writeFields(const SettingsObjects& self, const Field (&fields)[N],
	const std::map<std::string, std::vector<std::string>>& lists)
{
	std::string out;
	for (const Field& field : fields) {
		const std::string key = keyOf(field.method);
		const size_t count = std::char_traits<char>::length(field.types);
		if (field.list) {
			if (const auto it = lists.find(key); it != lists.end()) {
				// Each entry's arguments as the console splits them, written
				// again by their types: whatever an entry holds, its line is
				// that one call (port addition, see consoleQuotable).
				for (const std::string& entry : it->second) {
					out += std::string(field.method) + " " + formatArgs(field.types, splitEntry(entry)) + "\n";
				}
			}
			continue;
		}
		out += writtenName(field) + " " + formatArgs(field.types, splitValue(self.get(key), count)) + "\n";
	}
	return out;
}

} // namespace

SettingsObjects::SettingsObjects()
{
	const auto defaults = [this](const auto& fields) {
		for (const Field& field : fields) {
			if (!field.list && *field.fallback) {
				m_values[keyOf(field.method)] = field.fallback;
			} else if (!field.list) {
				m_values[keyOf(field.method)] = "";
			}
		}
	};
	defaults(kGeneral);
	defaults(kAudio);
	defaults(kVideo);
	defaults(kGlobal);
	defaults(kProfile);
	defaults(kEnhanced);
}

void SettingsObjects::resetProfile()
{
	// The settings objects' resets (0x0048f490 resets General,
	// ServerSettings, Audio and Video before a profile's files run); the
	// global ones and SettingsManager's stay.
	const auto defaults = [this](const auto& fields) {
		for (const Field& field : fields) {
			if (field.list) {
				m_lists.erase(keyOf(field.method));
			} else {
				m_values[keyOf(field.method)] = field.fallback;
			}
		}
	};
	defaults(kGeneral);
	defaults(kAudio);
	defaults(kVideo);
	defaults(kProfile);
	defaults(kEnhanced);
}

void SettingsObjects::registerConsole(Console& console)
{
	const auto add = [this, &console](const Field& field) {
		const std::string key = keyOf(field.method);
		const size_t count = std::char_traits<char>::length(field.types);
		const bool list = field.list;
		const std::string types = field.types;
		ConsoleMethod method;
		method.name = field.method;
		method.access = ConsoleAccess::Anyone;
		method.kind = field.property ? ConsoleMethodKind::ReadWriteProperty : ConsoleMethodKind::Method;
		method.minArgs = field.property ? 0 : static_cast<int>(count);
		method.maxArgs = static_cast<int>(count);
		// A system's own method of the same name runs after this one.
		std::function<std::string(const std::vector<std::string>&)> previous;
		if (const ConsoleMethod* existing = console.findMethod(key.substr(0, key.find('.')), method.name.substr(method.name.find('.') + 1));
			existing && !existing->stub) {
			previous = existing->invoke;
			method.replaces = true;
		}
		method.invoke = [this, key, count, list, types, previous](const std::vector<std::string>& args) -> std::string {
			if (args.empty() && count > 0) {
				return get(key);
			}
			if (list) {
				auto& entries = m_lists[key];
				std::string entry = formatArgs(types.c_str(), args);
				// A played help key is listed once, matched without regard to case.
				const auto same = [&entry](const std::string& other) {
					return other.size() == entry.size() && std::equal(other.begin(), other.end(), entry.begin(), [](char a, char b) {
						return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
					});
				};
				if (key == "GeneralSettings.PlayedVOHelp" && std::any_of(entries.begin(), entries.end(), same)) {
					return std::string();
				}
				entries.push_back(std::move(entry));
			} else {
				std::string value;
				for (size_t i = 0; i < args.size() && i < count; ++i) {
					value += (i ? " " : "") + args[i];
				}
				m_values[key] = value;
			}
			if (onChange) {
				onChange(key);
			}
			return previous ? previous(args) : std::string();
		};
		console.registerMethod(std::move(method));
	};
	for (const Field& field : kGeneral) {
		add(field);
	}
	for (const Field& field : kAudio) {
		add(field);
	}
	for (const Field& field : kVideo) {
		add(field);
	}
	for (const Field& field : kGlobal) {
		add(field);
	}
	for (const Field& field : kProfile) {
		add(field);
	}
	for (const Field& field : kEnhanced) {
		add(field);
	}
	// LocalProfile.save (0x00410af9): Profile.con.
	ConsoleMethod save;
	save.name = "LocalProfile.save";
	save.access = ConsoleAccess::Anyone;
	save.invoke = [this](const std::vector<std::string>&) { return std::string(saveProfile() ? "1" : "0"); };
	console.registerMethod(std::move(save));

	// SettingsManager (0x0066cee1..0x0066df35): typed GS* settings.
	for (const char* type : {"string", "bool", "int", "float", "U32"}) {
		ConsoleMethod set;
		set.name = std::string("SettingsManager.") + type + "Set";
		set.access = ConsoleAccess::Anyone;
		set.minArgs = set.maxArgs = 2;
		set.invoke = [this, type = std::string(type)](const std::vector<std::string>& args) {
			std::string value = args[1];
			if (type == "bool") {
				value = std::atoi(value.c_str()) != 0 ? "1" : "0";
			}
			m_game[args[0]] = {type, value};
			return std::string("1");
		};
		console.registerMethod(std::move(set));
		ConsoleMethod get;
		get.name = std::string("SettingsManager.") + type + "Get";
		get.access = ConsoleAccess::Anyone;
		get.minArgs = get.maxArgs = 1;
		get.invoke = [this, type = std::string(type)](const std::vector<std::string>& args) {
			const auto it = m_game.find(args[0]);
			if (it == m_game.end()) {
				return std::string(type == "string" ? "" : "0");
			}
			return it->second.value;
		};
		console.registerMethod(std::move(get));
	}
}

std::string SettingsObjects::get(const std::string& key) const
{
	const auto it = m_values.find(key);
	return it == m_values.end() ? std::string() : it->second;
}

double SettingsObjects::number(const std::string& key, double fallback) const
{
	const auto it = m_values.find(key);
	if (it == m_values.end() || it->second.empty()) {
		return fallback;
	}
	char* end = nullptr;
	const double value = std::strtod(it->second.c_str(), &end);
	return end == it->second.c_str() ? fallback : value;
}

bool SettingsObjects::removeFavouriteServer(const std::string& ip, int port)
{
	const auto it = m_lists.find("GeneralSettings.FavouriteServer");
	if (it == m_lists.end()) {
		return false;
	}
	// An entry: "ip" port "name" queryPort.
	const auto matches = [&](const std::string& entry) {
		size_t at = entry.find_first_not_of(" \t");
		if (at == std::string::npos) {
			return false;
		}
		std::string address;
		if (entry[at] == '"') {
			const size_t end = entry.find('"', at + 1);
			address = entry.substr(at + 1, end == std::string::npos ? std::string::npos : end - at - 1);
			at = end == std::string::npos ? entry.size() : end + 1;
		} else {
			const size_t end = entry.find_first_of(" \t", at);
			address = entry.substr(at, end == std::string::npos ? std::string::npos : end - at);
			at = end == std::string::npos ? entry.size() : end;
		}
		return address == ip && std::atoi(entry.c_str() + std::min(at, entry.size())) == port;
	};
	const size_t before = it->second.size();
	it->second.erase(std::remove_if(it->second.begin(), it->second.end(), matches), it->second.end());
	return it->second.size() != before;
}

const std::vector<std::string>& SettingsObjects::list(const std::string& key) const
{
	static const std::vector<std::string> none;
	const auto it = m_lists.find(key);
	return it == m_lists.end() ? none : it->second;
}

std::string SettingsObjects::gameSetting(const std::string& name, const std::string& fallback) const
{
	const auto it = m_game.find(name);
	return it == m_game.end() ? fallback : it->second.value;
}

bool SettingsObjects::has(const std::string& key) const
{
	return m_values.count(key) != 0;
}

void SettingsObjects::set(const std::string& key, const std::string& value)
{
	m_values[key] = value;
}

std::string SettingsObjects::generalScript() const
{
	return writeFields(*this, kGeneral, m_lists);
}

std::string SettingsObjects::audioScript() const
{
	return writeFields(*this, kAudio, m_lists);
}

std::string SettingsObjects::videoScript() const
{
	return writeFields(*this, kVideo, m_lists);
}

std::string SettingsObjects::globalScript() const
{
	return writeFields(*this, kGlobal, m_lists);
}

std::string SettingsObjects::profileScript() const
{
	return writeFields(*this, kProfile, m_lists);
}

std::string SettingsObjects::enhancedScript() const
{
	return writeFields(*this, kEnhanced, m_lists);
}

// The format of the shipped Settings/Usersettings.con (the
// SettingsManager's save, 0x00676c10: the header, then each setting as
// "SettingsManager.<type>Set <name> <value>").
std::string SettingsObjects::userSettingsScript() const
{
	std::string out = "rem\nrem Settingsfile automatically saved by bf2142\nrem\n";
	for (const auto& [name, typed] : m_game) {
		out += "SettingsManager." + typed.type + "Set " + name + " " +
			(typed.type == "string" ? quotedConsoleArgument(typed.value) : consoleQuotable(typed.value)) + "\n";
	}
	return out;
}

void SettingsObjects::setDirectory(const std::string& profilesDirectory, const std::string& profile)
{
	m_directory = profilesDirectory;
	m_profile = profile;
}

std::string SettingsObjects::defaultDirectory()
{
	// BF2142_CONFIG_DIR stands for <config dir>/bf2142-recomp (scratch runs).
	if (const char* dir = std::getenv("BF2142_CONFIG_DIR"); dir && *dir) {
		return (std::filesystem::path(dir) / "Profiles").string();
	}
	const char* home = std::getenv("HOME");
#ifdef _WIN32
	if (const char* appData = std::getenv("APPDATA")) {
		home = appData;
	}
#endif
	if (!home || !*home) {
		return std::string();
	}
#ifdef __APPLE__
	const std::filesystem::path base = std::filesystem::path(home) / "Library" / "Application Support";
#elif defined(_WIN32)
	const std::filesystem::path base = home;
#else
	const char* xdg = std::getenv("XDG_CONFIG_HOME");
	const std::filesystem::path base = xdg && *xdg ? std::filesystem::path(xdg) : std::filesystem::path(home) / ".config";
#endif
	return (base / "bf2142-recomp" / "Profiles").string();
}

std::string SettingsObjects::file(const std::string& name, bool global) const
{
	if (m_directory.empty()) {
		return std::string();
	}
	const std::filesystem::path dir = global ? std::filesystem::path(m_directory) : std::filesystem::path(m_directory) / m_profile;
	return (dir / name).string();
}

bool SettingsObjects::load(Console& console)
{
	bool any = false;
	for (const auto& [name, global] : std::vector<std::pair<const char*, bool>> {{"Global.con", true}, {"Usersettings.con", true},
			 {"Profile.con", false}, {"General.con", false}, {"Audio.con", false}, {"Video.con", false}, {"Enhanced.con", false}}) {
		const std::string path = file(name, global);
		std::ifstream in(path);
		if (path.empty() || !in) {
			continue;
		}
		any = true;
		std::string output;
		for (std::string line; std::getline(in, line);) {
			if (!line.empty() && line.back() == '\r') {
				line.pop_back();
			}
			console.execute(line, output, ConsoleAccess::Anyone);
		}
	}
	return any;
}

bool SettingsObjects::write(const std::string& path, const std::string& text) const
{
	if (path.empty()) {
		return false;
	}
	std::error_code error;
	std::filesystem::create_directories(std::filesystem::path(path).parent_path(), error);
	std::ofstream out(path, std::ios::binary);
	out << text;
	return static_cast<bool>(out);
}

bool SettingsObjects::save() const
{
	bool ok = write(file("Global.con", true), globalScript());
	ok = write(file("General.con"), generalScript()) && ok;
	ok = write(file("Audio.con"), audioScript()) && ok;
	ok = write(file("Video.con"), videoScript()) && ok;
	ok = write(file("Enhanced.con"), enhancedScript()) && ok;
	ok = saveProfile() && ok;
	if (!m_game.empty()) {
		ok = saveUserSettings() && ok;
	}
	return ok;
}

bool SettingsObjects::saveGeneral() const
{
	return write(file("General.con"), generalScript());
}

bool SettingsObjects::saveProfile() const
{
	return write(file("Profile.con"), profileScript());
}

bool SettingsObjects::saveUserSettings() const
{
	return write(file("Usersettings.con", true), userSettingsScript());
}

// --- The local profiles (LocalProfileManager)

namespace {

bool sameText(const std::string& a, const std::string& b)
{
	return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
		return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
	});
}

// A Profile.con's LocalProfile.set* strings.
LocalProfileManager::Entry readProfileFile(const std::filesystem::path& file)
{
	LocalProfileManager::Entry entry;
	std::ifstream in(file);
	for (std::string line; std::getline(in, line);) {
		const size_t space = line.find(' ');
		if (space == std::string::npos) {
			continue;
		}
		const std::string method = line.substr(0, space);
		std::string value = line.substr(space + 1);
		while (!value.empty() && (value.back() == '\r' || value.back() == ' ')) {
			value.pop_back();
		}
		if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
			value = value.substr(1, value.size() - 2);
		}
		if (method == "LocalProfile.setName") {
			entry.name = value;
		} else if (method == "LocalProfile.setGamespyNick") {
			entry.gamespyNick = value;
		} else if (method == "LocalProfile.setEmail") {
			entry.email = value;
		} else if (method == "LocalProfile.setEAOnlineMasterAccount") {
			entry.master = value;
		} else if (method == "LocalProfile.setEAOnlineSubAccount") {
			entry.sub = value;
		}
	}
	return entry;
}

} // namespace

std::vector<LocalProfileManager::Entry> LocalProfileManager::list() const
{
	std::vector<Entry> out;
	std::error_code error;
	if (m_directory.empty() || !std::filesystem::is_directory(m_directory, error)) {
		return out;
	}
	for (const auto& item : std::filesystem::directory_iterator(m_directory, error)) {
		if (!item.is_directory(error)) {
			continue;
		}
		const std::string folder = item.path().filename().string();
		if (sameText(folder, "Default")) {
			continue;
		}
		bool valid = true;
		for (const char* name : {"Profile.con", "General.con", "Audio.con", "Video.con"}) {
			valid = valid && std::filesystem::exists(item.path() / name, error);
		}
		if (!valid) {
			continue;
		}
		Entry entry = readProfileFile(item.path() / "Profile.con");
		entry.directory = folder;
		out.push_back(std::move(entry));
	}
	// The FileManager's order on the original; by name here.
	std::sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) { return a.directory < b.directory; });
	return out;
}

std::string LocalProfileManager::nextDirectory(const std::vector<std::string>& taken)
{
	for (int n = 1;; ++n) {
		char name[16];
		std::snprintf(name, sizeof name, "%.4d", n);
		if (std::none_of(taken.begin(), taken.end(), [&name](const std::string& t) { return sameText(t, name); })) {
			return name;
		}
	}
}

void LocalProfileManager::ensureDefault()
{
	std::error_code error;
	if (m_directory.empty() || std::filesystem::exists(std::filesystem::path(m_directory) / "Default" / "Profile.con", error)) {
		return;
	}
	const std::string previous = m_settings.profile();
	m_settings.setDirectory(m_directory, "Default");
	m_settings.set("LocalProfile.Name", "Default");
	m_currentDirectory = "Default";
	save();
	m_currentDirectory.clear();
	m_settings.setDirectory(m_directory, previous);
}

int LocalProfileManager::create(const std::string& name, bool offline, bool reset)
{
	if (m_directory.empty() || name.empty() || (offline && m_current >= 0)) {
		return -1;
	}
	// Every folder counts for the number (slot 15 without validate).
	std::vector<std::string> taken;
	std::error_code error;
	for (const auto& item : std::filesystem::directory_iterator(m_directory, error)) {
		if (item.is_directory(error)) {
			taken.push_back(item.path().filename().string());
		}
	}
	const std::string folder = nextDirectory(taken);
	if (reset) {
		m_settings.resetProfile();
		if (onResetControls) {
			onResetControls();
		}
	}
	m_settings.set("LocalProfile.Name", name);
	m_settings.set("LocalProfile.GamespyNick", "");
	m_settings.set("LocalProfile.Email", "");
	if (offline) {
		m_settings.set("GlobalSettings.DefaultUser", folder);
		m_settings.set("LocalProfile.EAOnlineMasterAccount", "");
		m_settings.set("LocalProfile.EAOnlineSubAccount", "");
	} else {
		m_settings.set("LocalProfile.EAOnlineMasterAccount", m_settings.get("GlobalSettings.LastOnlineUser"));
		m_settings.set("LocalProfile.EAOnlineSubAccount", name);
	}
	m_settings.setDirectory(m_directory, folder);
	m_currentDirectory = folder;
	save();
	const std::vector<Entry> entries = list();
	m_current = -1;
	for (size_t i = 0; i < entries.size(); ++i) {
		if (entries[i].directory == folder) {
			m_current = static_cast<int>(i);
		}
	}
	return m_current;
}

bool LocalProfileManager::load(const std::string& folder)
{
	m_settings.resetProfile();
	m_settings.setDirectory(m_directory, folder);
	m_settings.set("GlobalSettings.DefaultUser", folder);
	if (onLoad) {
		onLoad(folder);
	}
	const double times = m_settings.number("LocalProfile.NumTimesLoggedIn", 0);
	m_settings.set("LocalProfile.NumTimesLoggedIn", std::to_string(static_cast<int>(times) + 1));
	return true;
}

bool LocalProfileManager::select(int index)
{
	if (m_current >= 0) {
		return false;
	}
	const std::vector<Entry> entries = list();
	if (index < 0 || index >= static_cast<int>(entries.size())) {
		return false;
	}
	m_currentDirectory = entries[static_cast<size_t>(index)].directory;
	m_current = index;
	load(m_currentDirectory);
	save();
	return true;
}

bool LocalProfileManager::remove(int index)
{
	if (m_current >= 0) {
		return false;
	}
	const std::vector<Entry> entries = list();
	if (index < 0 || index >= static_cast<int>(entries.size())) {
		return false;
	}
	const std::string folder = entries[static_cast<size_t>(index)].directory;
	if (m_settings.get("GlobalSettings.DefaultUser") == folder) {
		m_settings.set("GlobalSettings.DefaultUser", "");
	}
	std::ofstream(std::filesystem::path(m_directory) / "Global.con", std::ios::binary) << m_settings.globalScript();
	std::error_code error;
	std::filesystem::remove_all(std::filesystem::path(m_directory) / folder, error);
	return !error;
}

void LocalProfileManager::release()
{
	m_current = -1;
	m_currentDirectory.clear();
}

bool LocalProfileManager::save()
{
	if (m_directory.empty() || m_currentDirectory.empty()) {
		return false;
	}
	if (m_currentDirectory == "Default") {
		const std::filesystem::path dir = std::filesystem::path(m_directory) / "Default";
		std::error_code error;
		std::filesystem::create_directories(dir, error);
		bool ok = static_cast<bool>(std::ofstream(dir / "Profile.con", std::ios::binary) << m_settings.profileScript());
		ok = static_cast<bool>(std::ofstream(dir / "Audio.con", std::ios::binary) << m_settings.audioScript()) && ok;
		ok = static_cast<bool>(std::ofstream(dir / "Video.con", std::ios::binary) << m_settings.videoScript()) && ok;
		return ok;
	}
	const bool ok = m_settings.save();
	if (onSaveControls) {
		onSaveControls(m_currentDirectory);
	}
	return ok;
}

int LocalProfileManager::findBySub(const std::string& sub) const
{
	const std::vector<Entry> entries = list();
	for (size_t i = 0; i < entries.size(); ++i) {
		if (entries[i].sub == sub) {
			return static_cast<int>(i);
		}
	}
	return -1;
}

} // namespace dice::hfe::menu
