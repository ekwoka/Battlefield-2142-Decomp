// The main menu's way into the game: the natives of SwiffPlayer.dll
// (Natives.h) that the login, soldier, multiplayer and join pages of
// mainMenu.dfm call, bound to the account service (Net/Fesl.h), the
// master server (Net/ServerBrowser.h) and the game connection.
//
// The menu polls: a script starts a job with one call and then asks every
// frame (its updateManager callbacks) until the job is done, so the
// blocking network parts run on worker threads here and the natives only
// look at their state.
//
//   Version check (Logic, 0x1003e0c0): checkVersion(true) starts it,
//     checkVersion(false) is true while it runs (0x1003b540);
//     getVersionResult() is -1 when a newer patch exists, else 0
//     (0x1003b5a0). There is no patch server: done, no patch.
//   Online check (Profile, 0x100516b0): checkOnlineStatus(true) starts it,
//     (false) is true once it is over (0x1004b430); isOnline() is its result
//     unless offline mode was forced (0x10049ab0).
//   Account login: connectToMasterAccount(name, password, remember)
//     (0x1004bc20) and connectToSubAccount(soldier) (0x100510c0) start
//     transactions; isTransactionComplete() (0x10049bf0), getLastError()
//     (0x10049f40, the ProfileManager's error index, kProfileError*) and
//     getLastErrorString() (0x1004d8e0, its localized text: BF2142.exe
//     0x004a0980) report them. The login page shows the text with
//     HEADER_loginerror, except for 2, 3 and 38 (EA Online unreachable: it
//     offers offline mode), 20 and 21.
//   Retrieve details (the login page's retrieveAccount frame):
//     retrieveAccountName(email) (0x1004bec0 -> ProfileManager slot 0x8c
//     -> EAOnlineManager 0x004a36f0) and retrievePassword(name)
//     (0x1004bf40 -> slot 0x90 -> 0x004a37b0) start transactions: the
//     connection unless there is one, then SendAccountName / SendPassword.
//     The page polls isTransactionComplete and shows
//     HEADER_accountretrieved / TEXT_accountretrieved, or
//     HEADER_retrieveaccounterror with getLastErrorString(): FESL's 21
//     (and 142 for the name) are LOCERROR_emailnotfound for the name and
//     LOCERROR_accountnotfound for the password (0x004a1d70 cases 0x11
//     and 0x12), the rest 0x004a1730's.
//   Offline mode: Logic.setOfflineMode(account) (0x1003dc70) picks the
//     soldiers kept locally for an account (the game caches them from
//     online logins); with no name it leaves offline mode.
//   Messages (dice.MessageHandler, 0x1003f7d0): a queue the menu empties
//     (checkForMessages): type 1 error text, 2 warning text, 3 the key of
//     a LOCERROR_ string (type 4, the anti-cheat's, never comes: the
//     rewrite has none).
//   Server lists (dice.bf2.List): fillList(true)/refreshList(true) start a
//     query, (false) is true while it runs; rows (0x10079770) are cell0
//     name, cell1 "players/max (queue)", cell2 the ping bar (a clip),
//     cell3 map, cell4 mode. The quick and advanced lists hold "Favorites",
//     the favourite servers (GeneralSettings' list), a gap and "Live
//     servers" before the servers listed (0x10035e70). selectRow(n) returns the row's server (0x100743xx):
//     serverAddress "ip gameport queryport", password, sameMod, version,
//     punkbuster, maxRank, hasReservedSlots, isBoosterPackMap,
//     isCustomPackMap, customMapLink.
//   Joining: Multiplay.joinServer(serverAddress) (0x10043ed0) is false
//     when the address cannot be used (the menu then shows
//     TEXT_servererror). Here it calls onJoin, and the game makes the one
//     connection (the original's 0x00404780 -> 0x004b4d10) and reports a
//     failure with joinFailed; without onJoin (no game) it tries the
//     server's handshake itself. A refusal, no answer or a server gone
//     silent comes back as a type 3 message (joinFailureKey:
//     LOCERROR_srvpunkbuster, ..._connectionfailed, ..._connection) that
//     replaces the menu's "joining server" popup.
#pragma once

#include "Net/Fesl.h"
#include "Net/GameConnection.h"
#include "Net/ServerBrowser.h"
#include "Stats/Stats.h"
#include "UI/Avm1/Value.h"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace dice::hfe {
class Console;
}
namespace dice::hfe::ui {
class NativeRegistry;
class CreditsScroller;
class Player;
}
namespace dice::hfe::input {
class ControlMaps;
}

namespace dice::hfe::menu {

struct RoundSummary;
struct MenuHost;
class SettingsObjects;
class LocalProfileManager;

// The ProfileManager's error indices (BF2142.exe 0x004a0980's table).
enum ProfileError : int {
	kProfileErrorNone = 0,
	kProfileErrorNoConnection = 2,
	kProfileErrorTimeout = 3,
	kProfileErrorInvalidParameter = 5,
	kProfileErrorPasswordWrong = 8,
	kProfileErrorPasswordsNotIdentical = 9,
	kProfileErrorPasswordInvalid = 13,
	kProfileErrorAccountNameExists = 14,
	kProfileErrorAccountNotFound = 15,
	kProfileErrorBirthDateInvalid = 27,
	kProfileErrorCountryRequired = 28,
	kProfileErrorNoMoreSoldiers = 32,
	kProfileErrorSoldierNameExists = 34,
	kProfileErrorAccountDisabled = 20,
	kProfileErrorAccountBanned = 21,
	kProfileErrorEmailNotFound = 23,
	kProfileErrorSystem = 38,
	kProfileErrorUnhandled = 39,
};
// The index for a FESL errorCode (0x004a1730).
int profileErrorFromFesl(long code);
// The localization key of an index ("" for none).
const char* profileErrorKey(int error);
// The key for a field error of AddAccount / AddSubAccount (0x004a0fe0):
// "LOCERROR_" + the field (accountname, password, email, zip, country,
// birthdate, parentalemail) + what is wrong (invalid, tooshort, toolong,
// mustbeginwithletter, required, containsdisallowedtext, exists);
// Account.BirthDate with 15 is LOCERROR_underage.
std::string profileFieldErrorKey(const std::string& field, long code);

// What the account service answered. `reached` is false when it could not
// be reached at all; `error` is FESL's errorCode (0 for success).
struct AccountReply {
	bool reached = true;
	long error = 0;
	std::vector<std::string> soldiers; // the account's soldiers (login)
	long profileId = 0;                // the soldier's profile (soldier login)
	uint32_t nameChecksum = 0;         // of the soldier's name (0x00579410)
	std::string loginTicket;           // GameSpy Presence's, the auth a game server is shown
	// Which request failed (AddAccount, AddSubAccount, ...) and its field
	// errors (errorContainer.N).
	std::string failedRequest;
	std::vector<std::pair<std::string, long>> fieldErrors;
	// prepareCreateMasterAccount's: GetTos's text as shown, GetCountryList's.
	std::string termsOfService;
	std::vector<net::FeslCountry> countries;
};

// A level the menu can start: its folder name, a game mode it has and a
// size (Levels/<level>/server.zip has GameModes/<gameMode>/<size>/).
struct MenuMap {
	std::string level;
	std::string gameMode;
	int size = 0;
};

// What Multiplay.createServer starts: the map list and the settings.
struct GameSetup {
	std::vector<MenuMap> maps; // the first is played first
	int maxPlayers = 64;         // the host page's defaults: ServerSettings.con's (0x00499430)
	int bots = 16;               // GeneralSettings.setMaxBots
	bool botsIncludeHumans = true; // the bots fill up to `bots` players
	float botSkill = 0.5f;       // 0..1
	// The command line's (LevelStart), which the AI scripts don't override.
	bool botsGiven = false, botSkillGiven = false;
	int ticketRatio = 100;       // percent
	int spawnTime = 15;          // seconds
	int timeLimit = 0;           // minutes, 0 for none
	int scoreLimit = 0;
	std::optional<bool> friendlyFire; // what the page's setFriendlyFire gave; none: the settings files' (loadLocalFriendlyFire)
	int roundsPerMap = 3;
	std::string serverName; // the create page's ServerSettings.setServerName / setPassword
	std::string password;
	// enhanced.singleplayBotCount: the singleplayer page's target of
	// players (MenuBindings::singleplayBotCount), 0 when it doesn't apply
	// (retail: `bots` for every map).
	int playerTarget = 0;
};

// A map's bots and server maximum for a game the menu started. Retail
// (no playerTarget): MaxBots less the player with MaxBotsIncludeHumans,
// the same for every map, and the setup's maxPlayers. With a target:
// min(target, the map's size) players with the player counted, so
// min(target, size) - 1 bots; without MaxBotsIncludeHumans the target
// counts the bots alone, still under the map's size with the player in
// it (min(target, size - 1)). A size of 0 (unknown) caps nothing. The
// maximum is raised to the players there will be, so the bot manager's
// kick on a human's join (BotManager::population) keeps them.
struct MapPlayers {
	int bots = 0;
	int maxPlayers = 0;
};
MapPlayers playersForMap(const GameSetup& setup, int mapSize);

// The network behind the menu, replaceable (tests use fakes). Each
// function blocks and runs on a worker thread.
struct MenuServices {
	// Whether the account service can be reached.
	std::function<bool()> checkOnline;
	// Why it can't, when there is more to say than "unreachable" (the
	// real services without --online). Optional.
	std::function<std::string()> unreachableReason;
	// The account pages (net::OnlineSession): the creation page's terms
	// and countries (the connection made if need be), a new account
	// (logged in, no soldiers), a new soldier (logged in as it), a soldier
	// removed (`soldiers` what is left).
	std::function<AccountReply()> prepareAccount;
	std::function<AccountReply(const net::FeslNewAccount& account)> createAccount;
	std::function<AccountReply(const std::string& soldier)> createSoldier;
	std::function<AccountReply(const std::string& soldier)> disableSoldier;
	// The login page's RETRIEVE DETAILS: the account name mailed to an
	// address, an account's password mailed to its address (the
	// connection made if need be).
	std::function<AccountReply(const std::string& email)> retrieveAccountName;
	std::function<AccountReply(const std::string& name)> retrievePassword;
	// Logs in to an EA account and lists its soldiers.
	std::function<AccountReply(const std::string& name, const std::string& password)> loginAccount;
	// Picks a soldier of the account logged in last.
	std::function<AccountReply(const std::string& soldier)> loginSoldier;
	std::function<void()> logoutAccount;
	// The master server's list.
	std::function<std::optional<net::ServerList>(std::string* error)> fetchServers;
	// The LOCAL page's search (serverListLAN; the "lan" browser,
	// 0x00467d40 -> 0x00715900): the servers on the local network that
	// answer the query port probe (net/ServerQuery.h).
	std::function<std::vector<net::ServerEntry>()> browseLan;
	// Tries a game server's connect handshake (empty: not tried).
	std::function<net::ConnectResult(const std::string& host, uint16_t port)> connectServer;

	// The services net::onlineConfig() names (OpenSpy with --online: FESL
	// at fesl.openspy.net, GP at gpcm.openspy.net, the master at
	// stella.ms5.openspy.net; else the local emulators on 127.0.0.1), the
	// handshake with GameConnection.
	static MenuServices openSpy();
};

class MenuBindings {
public:
	// Binds the natives in `natives` (they stay bound to this object:
	// keep it alive while the menu runs).
	MenuBindings(ui::NativeRegistry& natives, MenuServices services = MenuServices::openSpy());
	~MenuBindings();
	MenuBindings(const MenuBindings&) = delete;
	MenuBindings& operator=(const MenuBindings&) = delete;

	// The award definitions (Stats.h, from awards.con).
	void setAwards(std::vector<stats::AwardDefinition> awards) { m_awards = std::move(awards); }
	const std::vector<stats::AwardDefinition>& awards() const { return m_awards; }
	// The awardProgress list's rows for an award id (its fillList).
	void fillAwardProgress(const std::string& id);

	// Called when the menu joins a server (host and game port). The game
	// takes over from here (no probe of the menu's own: see joinFailed).
	std::function<void(const std::string& host, uint16_t port)> onJoin;
	// Logic.quit.
	std::function<void()> onQuit;
	// Multiplay.createServer: the game takes over with this setup.
	std::function<void(const GameSetup&)> onStartGame;
	// enhanced.singleplayAllModes (Scene/EnhancedSettings.h): while this
	// answers true, the singleplayer page (the gpm_sp filter) lists every
	// level's every mode and size, each row naming its mode. Unset or
	// false: the gpm_sp layouts only, as retail.
	std::function<bool()> singleplayAllModes;
	// enhanced.singleplayBotCount (Scene/EnhancedSettings.h): while this
	// answers true, the singleplayer page has a players slider
	// (MenuSingleplayBots.h) and a game its startServer starts fills each
	// map with min(target, the map's size) players, the player included
	// (GameSetup::playerTarget, playersForMap). Unset or false: 16 players
	// on every map, as retail's page sets.
	std::function<bool()> singleplayBotCount;
	// The target: total players with you, kSingleplayPlayersMin..Max;
	// kept in the profile (GeneralSettings.SingleplayBotCount, the
	// rewrite's own Enhanced.con: SettingsObjects.h).
	static constexpr int kSingleplayPlayersMin = 1;
	static constexpr int kSingleplayPlayersMax = 64;
	static constexpr int kSingleplayPlayersDefault = 16;
	int singleplayPlayers() const;
	void setSingleplayPlayers(int players);
	// Set while the singleplayer page's startServer runs (its playlist
	// button and instant action), so its createServer takes the target;
	// the create-server page's doesn't.
	void setSingleplayStarting(bool starting) { m_singleplayStarting = starting; }
	// Logic.disconnectGame: leave the running game for the menu.
	std::function<void()> onDisconnect;
	// Whether a game runs under the menu (Logic.isGameRunning).
	void setGameRunning(bool running) { m_gameRunning = running; }
	// Told what happens (logins, lists, joins), one line each.
	std::function<void(const std::string&)> onLog;

	// Where accounts used offline are kept between runs ("" keeps them in
	// memory only). Read at once, written on changes.
	void setProfileFile(const std::string& path);
	// The default file: <config dir>/bf2142-recomp/profiles.txt.
	static std::string defaultProfileFile();

	// Where the soldiers' stats (Stats/Stats.h: rank, unlocks, totals) are
	// kept ("" in memory only). Read at once, written on changes.
	void setStatsFile(const std::string& path) { m_stats.setFile(path); }
	// <config dir>/bf2142-recomp/stats.txt.
	static std::string defaultStatsFile() { return stats::StatsStore::defaultFile(); }
	stats::StatsStore& stats() { return m_stats; }
	// Whether the Northern Strike unlocks can be chosen (on: the booster
	// ships with 1.51).
	void setBoosterPack(bool owned) { m_booster = owned; }
	// The soldier logged in (nullptr when none).
	stats::SoldierStats* soldierStats();
	// The unlocks the soldier chose (none without one).
	std::vector<int> soldierUnlocks();
	// The round just over, added to the soldier's record (saved): the
	// summary's rank fields (roundExp, totalExp, rank, rankedUp) follow.
	// Nothing is recorded without a soldier.
	void recordRound(RoundSummary& summary);

	// Where the settings pages' applied values are kept ("" in memory
	// only). Read at once, written on apply.
	void setSettingsFile(const std::string& path);
	// <config dir>/bf2142-recomp/settings.txt.
	static std::string defaultSettingsFile();
	// A settings page applied its values (read them with setting()).
	std::function<void()> onSettingsApplied;
	// A setting by "Object.Name" ("AudioSettings.EffectsVolume") as a number.
	double setting(const std::string& name, double fallback) const;
	// The mod's game modes for the "gameModes" select box, each once.
	std::vector<std::string> allGameModes() const;
	int serverInfoRows(const std::string& host, int port);
	std::vector<std::string> selectBoxGameModes() const;
	// The video page's preset (VideoSettings.setVideoOptionScheme: 0 low,
	// 1 medium, 2 high) into the page's qualities, resolution, antialiasing,
	// view distance and bloom.
	void applyVideoScheme(int scheme);
	// Sets a setting as if a page had applied it (written down at once).
	void storeSetting(const std::string& name, const ui::avm1::Value& value);
	// The same as text ("" when unset or not text).
	std::string text(const std::string& name) const;

	// The controls page's maps (ControlSettings), and the key or button the
	// player pressed last ("IDKey_Q"), which mapInput binds.
	void setControls(input::ControlMaps* controls) { m_controls = controls; }
	void setLastInput(const std::string& control)
	{
		m_lastInput = control;
		m_lastDevice = control.compare(0, 9, "IDButton_") == 0 ? "IDFMouse" : "IDFKeyboard";
		m_lastDirection = 1;
	}
	// A game controller's (GameControllers::lastInput): "IDFGameController_0"
	// with "IDButton_3", or "IDAxis_1" and the way it was pushed (-1, +1).
	void setLastInput(const std::string& device, const std::string& control, float direction)
	{
		m_lastDevice = device;
		m_lastInput = control;
		m_lastDirection = direction;
	}

	// The game's settings objects (SettingsObjects.h): their values (read
	// from the profile's .con files) become the pages' starting values, and
	// each page's apply() writes its values back to them and saves the
	// files. The names match but for a few the pages spell differently
	// (AudioSettings.VoiceOverVolume is helpVoiceVolume, NumberOfVoices
	// forceNumberOfVoices, VideoSettings.BloomEnabled setUseBloom).
	void setSettingsObjects(SettingsObjects* objects);
	// The local profiles (SettingsObjects.h's LocalProfileManager): the
	// offline accounts (createOfflineAccount, loginOfflineAccount, the
	// localProfiles list, deleteLocalProfile) and each soldier's own
	// profile, selected or made when it logs in (SwiffPlayer
	// isTransactionComplete 0x10049bf0, connectToSubAccount 0x100510c0);
	// a profile's settings become the pages' (onSettingsApplied is told).
	void setLocalProfiles(LocalProfileManager* profiles);

	// The display modes the video page offers ("1280x720@60Hz").
	void setDisplayModes(const std::vector<std::string>& modes);
	// The antialiasing modes the video page offers (Window::antialiasingModes;
	// "Off" alone until told).
	void setAntialiasingModes(std::vector<std::string> modes) { m_antialiasingModes = std::move(modes); }

	// The levels the map lists offer (all game modes; the menu filters).
	void setMaps(std::vector<MenuMap> maps);
	// The setup createServer would start now.
	GameSetup gameSetup() const;

	// A level started from the command line (--menu with +level): what the
	// singleplayer page's instant action starts with that one map chosen,
	// the profile's settings for the rest, and the command line's bots,
	// bot skill and time limit over them where given.
	struct LevelStart {
		MenuMap map;          // the level (any case), its mode and size
		int bots = -1;        // AI players, the player not counted; -1: the profile's
		float botSkill = -1;  // 0..1; -1: the profile's
		int timeLimit = -1;   // seconds; -1: the profile's
	};
	// Starts it as createServer does (onStartGame), with the installed
	// map's spelling, in its mode, at that size or the nearest the level
	// has. False (and nothing started) when the level or the mode isn't
	// installed.
	bool startLevel(const LevelStart& start);

	// A message for the menu to show (dice.MessageHandler).
	void raiseMessage(int type, const std::string& text, int code = 0);

	// --- The offline natives of MenuBindingsOffline.cpp

	// A mod as ModInfo keeps it (BF2142.exe's record of 0x138 bytes, read
	// from each mods/<name>/Mod.desc; SwiffHost slot 0x1a8 0x00486270
	// copies one out): its folder and the desc file's tags.
	struct ModEntry {
		std::string path; // "mods/bf2142"
		std::string title, desc, url, logo, icon, music, version;
	};
	// A Mod.desc's tags (<title> HEADER_MODTITLE </title> ...), trimmed.
	static ModEntry parseModDesc(const std::string& path, const std::string& text);
	// The lists' time cells: TEXT_timeformat_hhmm's text ("#HH#:#MM#")
	// with its first #HH# and first #MM# replaced by %02d of the hours and
	// the minutes past them. From minutes (0x100657b0, the end-of-round
	// debriefing's) or from seconds (0x1006a840 / 0x1007ada0, the stats').
	static std::string hoursMinutes(std::string format, int minutes);
	static std::string hoursMinutesFromSeconds(const std::string& format, int seconds)
	{
		return hoursMinutes(format, seconds / 3600 * 60 + seconds / 60 % 60);
	}
	// Every <gameDir>/mods/<name>/Mod.desc, in folder order.
	static std::vector<ModEntry> findMods(const std::string& gameDir);
	// The mods the Mod page lists (dice.bf2.Mod, its "mods" list) and the
	// mod running (GSModDirectory, "mods/bf2142").
	void setMods(std::vector<ModEntry> mods, const std::string& currentModPath);
	// Mod.activateMod: the original restarts the game with "+modPath
	// <path> +multi 1" (0x00477fb0 posts host event 0xc, 0x00403fa0).
	std::function<void(const std::string& modPath)> onActivateMod;

	// --- The command line (MenuBindingsOffline.cpp)

	// What BF2142.exe's start-up (0x00404780) leaves for the menu when the
	// game is started with a server to join or host: GSJoinAddress
	// (+joinServer, resolved by SwiffHost slot 0x284), GSPort (+port, 17567
	// without), GSPassword (+password), and the activation type SwiffHost
	// slot 0x2f8 keeps (+0xd94): 2 to join a server on the internet, 3 one
	// on the local network (slot 0x288, 0x0046b8a0: 10/8, 172.16/12,
	// 192.168/16), 4 to host on the internet and 5 on the local network
	// (GSIsServer, +hostServer: the server settings' internet flag +0x54),
	// 0 for none. The main page reads it once logged in
	// (Logic.getCommandLine, 0x1003c5a0) and then calls
	// joinCommandlineServer or startCommandlineServer.
	struct CommandLine {
		std::string joinAddress; // "" none
		int port = 0x449f;       // GSPort's default
		std::string password;
		bool hostServer = false;
		// Hosting: the level the game names (GSLoadLevel, GSGameMode; the
		// size from the server's players, 0x00431690), "" for the menu's list.
		std::string level, gameMode = "gpm_cq";
	};
	void setCommandLine(const CommandLine& commandLine);
	// The activation type for an address and the host flag (0x00404780).
	static int commandLineActivation(const CommandLine& commandLine, bool internet);
	int commandLineType() const { return m_commandLineType; }

	// --- Local demos (DemoLibrary, BF2142.exe vtable 0x009276b0, singleton
	// 0x00a0f7d4, reached through SwiffHost slot 0x50)

	// A demo of the library (its record of 0x94 bytes, filled by the scan
	// 0x0049e1e0 from each file's header, 0x005793b0).
	struct LocalDemo {
		std::string path;       // +0x20, the file
		std::string name;       // +0x3c, the file's name without ".bf2142demo"
		std::string serverName; // +0x04
		uint32_t started = 0;   // +0x58, time_t
		std::string level;      // +0x5c
		std::string gameMode;   // +0x78
	};
	// The scan (slot 0x10): every *.bf2142demo in `directory` (the
	// original's @HOME@/Profiles/Default/demos/) whose header reads, in
	// the folder's order.
	static std::vector<LocalDemo> findDemos(const std::string& directory);
	void setDemoDirectory(const std::string& directory);
	const std::vector<LocalDemo>& demos() const { return m_demos; }
	// Multiplay.playDemo (0x10046f40): the demo's file to host event 0xd
	// (SwiffHost slot 0x30): the game plays it.
	std::function<void(const std::string& path)> onPlayDemo;
	// The library's new-bookmark flag (+0xb0, slots 0x40 / 0x44; set when
	// a bookmark is added, 0x004b4710).
	void setHasNewBookmark(bool value) { m_hasNewBookmark = value; }
	// A joined client's notice of the server's demo (data block 9;
	// 0x004b4710): LocalProfileManager slot 0xd0 adds the bookmark (the
	// server's name from SwiffHost slot 0x338, the map, the URL, the time),
	// slot 0x34(1) saves the profile, and the DemoLibrary's slot 0x44(1)
	// sets the new-bookmark flag. Nothing without a profile's objects.
	// The texts are made safe for Profile.con's line and the list kept to
	// the newest kMaxDemoBookmarks (port additions).
	void addDemoBookmark(const std::string& serverName, const std::string& map, const std::string& url, uint32_t time);
	static constexpr size_t kMaxDemoBookmarks = 100;

	// --- The window and the game's files

	// Logic.isCapsLockPressed (0x1003c540: GetKeyState(VK_CAPITAL) & 1):
	// the window's Caps Lock (false without one).
	std::function<bool()> capsLock;
	// Reads a file of the game (Levels/<level>/Info/<level>.desc for the
	// map texts, the kits and Weapon.desc files, the credits' images);
	// false when missing.
	std::function<bool(const std::string& path, std::string& text)> readFile;
	// What menuTeams.con gave MenuTeamManager (the teams and their kit
	// files), for Profile's equipment natives; none without.
	const MenuHost* menuHost = nullptr;

	// MenuTeamManager's kit records as addKit (0x00494da0) reads them from
	// a kit file (0x00492dc0): the kit's name (ObjectTemplate.create Kit),
	// ObjectTemplate.sprintStaminaDissipationFactor (+0x58, 0 unless set)
	// and an equipment record (0x88 bytes) per ObjectTemplate.addTemplate:
	// the template (+0x1c) and its Weapon.desc's <name> and <description>
	// (+0x38 / +0x54: the locid, else the text; the name defaults to the
	// template).
	struct MenuEquipment {
		std::string templateName, name, description;
	};
	struct MenuKit {
		std::string name;
		float sprintStaminaDissipationFactor = 0;
		std::vector<MenuEquipment> equipment;
	};
	static MenuKit parseMenuKit(const std::string& text, const std::function<bool(const std::string&, std::string&)>& readFile);
	// A game mode's name from the mod (ModInfo slot 0x48, "N/A" unknown).
	std::function<std::string(const std::string& mode)> gameModeName;
	// Client.get/setPlayerName (SwiffHost slots 0x98 / 0x9c: GSPlayerName).
	void setPlayerName(const std::string& name) { m_playerName = name; }
	const std::string& playerName() const { return m_playerName; }

	// The game running now (Multiplay.getCurrentMap*, SwiffHost slots
	// 0x70..0x7c over the game logic 0x00a1b5d8; "$noCurrentGame" without
	// one): createServer and joinServer set it, disconnectGame clears it;
	// the game may set each map of a playlist.
	void setCurrentGame(const MenuMap& map, int maxPlayers);
	void clearCurrentGame() { m_currentGame.reset(); }

	// The favourite servers (GeneralSettings' list, slots 0x17c add, 0x190
	// remove, 0x194 find; written to General.con as addFavouriteServer
	// "ip" port "name" queryPort) and the history (addServerHistory).
	struct FavouriteServer {
		std::string ip;
		int port = 0; // the game port
		std::string name;
		int queryPort = 0;
	};
	std::vector<FavouriteServer> favouriteServers(bool history = false) const;
	// Slot 0x190 (0x0049ca90): that address and game port's favourite
	// removed, the lists shown again; true when there was one.
	bool removeFavouriteServer(const std::string& ip, int port);

	// The menu's wait state (Logic.beginWaitState n / endWaitState,
	// SwiffHost slots 0x2e8 / 0x2ec: +0xd90, the cursor slot 0x84 picks:
	// 0 the arrow, 1 busy, 2 key binding; the .ani files it loads are not
	// shipped) and dice.bf2.Cursor's state: whether setCursor cleared the
	// window's hide flag, and enableCursor's switch.
	int waitCursor() const { return m_waitCursor; }
	bool cursorEnabled() const { return m_cursorEnabled; }
	bool cursorShown() const { return m_cursorShown; }
	// SwiffPlayer's action names for the duplicate prompt (0x10014ef0):
	// "HEADER_forward" for the infantry map's c_PIThrottle, "" for none.
	static std::string controlHeader(const std::string& map, const std::string& input, bool negative);

	// --- State (for the game and tests)

	bool online() const;
	bool loggedIn() const { return m_account.loggedIn; }
	bool offlineMode() const { return m_offline; }
	const std::string& accountName() const { return m_account.name; }
	const std::string& soldierName() const { return m_soldier; }
	// The account a login would start from: the last one logged in to,
	// else the first kept for offline play ("" none).
	std::string defaultLoginName() const { return !m_lastUser.empty() || m_local.empty() ? m_lastUser : m_local.front().name; }
	// The soldier's online login (profile id 0 when offline or not logged in).
	const AccountReply& soldierLogin() const { return m_soldierLogin; }
	// A login made before the menu (the command line's --login): the menu
	// starts logged in to this account as this soldier, as after its own
	// account and soldier logins (getLoginStatus 2; the soldier's login
	// goes to a server the menu joins). A remembered password is kept.
	void adoptLogin(const std::string& account, const std::vector<std::string>& soldiers, const std::string& soldier,
		const AccountReply& login);
	// An adopted login's menu leaves its login page for the main one (once,
	// when the movie first shows it: its root's gotoPage("start", ""), the
	// page a soldier's login goes on to). Call each menu tick.
	void showAdoptedLogin(ui::Player& player);
	size_t serverCount() const { return m_servers.size(); }
	// The last server the menu joined ("" before).
	const std::string& joinedHost() const { return m_joinHost; }
	uint16_t joinedPort() const { return m_joinPort; }
	// Its map as the server browser listed it (empty level when unknown).
	const MenuMap& joinedMap() const { return m_joinMap; }
	const std::string& joinPassword() const { return m_joinPassword; } // Multiplay.setJoinPassword
	// The outcome of the last handshake probe ("" while none finished).
	std::string joinOutcome() const;
	// The menu's message (a LOCERROR_ key without the prefix) for a join
	// that failed with this connect result, as the original picks it: the
	// refusal's reason -> 0x004b4d10's result -> 0x00404780's activate
	// reason -> mainMenu's checkForMessages (e.g. 0x1f srvpunkbuster).
	static const char* joinFailureKey(const net::ConnectResult& result);
	// The game's join failed (after onJoin): logs `why` and shows the
	// message `key` (type 3) when the menu comes back, e.g. "connection"
	// (LOCERROR_connection, activate reason 3, 0x004b52e0's answer to the
	// connection's time-out, event 10) for a server that went silent.
	void joinFailed(const std::string& key, int code, const std::string& why);
	// Waits for the jobs running now (tests).
	void finishJobs();

private:
	struct Job;
	struct LocalAccount {
		std::string name;
		std::vector<std::string> soldiers;
		std::string remembered; // the password, scrambled, when "remember me" was ticked
	};
	struct Server {
		net::ServerEntry entry;
		uint16_t gamePort = 0;
	};

	void bindLogic();
	void bindProfile();
	void bindProfileStats();
	void bindMessages();
	void bindLists();
	// The BFHQ details page's rows for a category (statsTypes' order).
	std::vector<std::vector<std::string>> statsRows(int category);
	void bindMultiplay();
	void bindServerSettings();
	// MenuBindingsOffline.cpp: favourites, the direct IP, the browser's
	// filters and password, the map list's own natives, the current game,
	// dice.bf2.Mod, Cursor, Singleplay, and Logic's and the settings
	// objects' small natives.
	void bindOffline();
	void bindFavourites();
	void bindMods();
	// MenuBindingsOffline.cpp: the command line, the demos and bookmarks,
	// the map texts, the server info popup and the small rest.
	void bindCommandLine();
	void bindDemos();
	void bindMapTexts();
	void showDemos();
	// The demo bookmarks (LocalProfile.addDemoBookmark's entries, the
	// LocalProfileManager's slots 0xd4 count, 0xd8 one, 0xdc delete).
	std::vector<std::string> demoBookmarks() const;
	void showDemoBookmarks();
	// A level's Info/<level>.desc (LevelDescription's parts, ModInfo's
	// level record of 0xa4 bytes), parsed once; nullptr when unreadable.
	struct LevelText {
		std::string name, briefing, briefingKey;
		std::vector<std::string> modes;
		std::vector<std::vector<int>> sizes; // each mode's maptype players (+0x90 records' +0x20)
	};
	const LevelText* levelText(const std::string& level) const;
	mutable std::map<std::string, std::optional<LevelText>> m_levelTexts;
	// SwiffHost slots 0x124 joinServer and 0x128 createServer.
	bool joinServer(const std::string& host, int port);
	bool createServer();
	// The server the ServerInfo popup's texts read (0x10053860): the one
	// joined last, else the one setCurrentServerId named.
	const Server* infoServer() const;
	void storeFavourites(bool history, const std::vector<FavouriteServer>& servers);
	// The favourites as server rows (with the browser's fields when it
	// lists the same server), then the lists that show them.
	void refreshFavourites();
	// GeneralSettings' resets (0x0049bdf0 HUD, 0x0049a170 general,
	// 0x0049a1a0 messages): the values set and applied, the profile saved.
	void resetGeneralValues(const std::vector<std::pair<std::string, ui::avm1::Value>>& values);
	void showMapLists();
	std::vector<MenuMap> availableMaps() const;
	bool listsAllModes() const;
	// A mode as the game modes' box shows it: TEXT_<id> translated, else
	// its name in the mod unless "N/A", else the id.
	std::string gameModeText(const std::string& mode) const;

	void startAccountLogin(const std::string& name, const std::string& password, bool remember);
	void finishAccountLogin();
	void finishSoldierLogin();
	enum class Transaction {
		None, Account, Soldier, Prepare, CreateAccount, CreateSoldier, DisableSoldier, RetrieveAccountName, RetrievePassword
	};
	void bindAccountPages();
	// A finished online check's answer taken (and logged).
	void takeOnlineCheck();
	// Starts a transaction of the account pages on a worker.
	void startTransaction(Transaction kind, const std::string& name, std::function<AccountReply()> work);
	// The finished transaction's reply (empty when none ran); sets the
	// last error from it, with the account pages' own mapping.
	std::optional<AccountReply> takeTransaction();
	void finishAccountPage(Transaction kind);
	// The account logged in (a login, a new account).
	void accountLoggedIn(const AccountReply& reply);
	void startServerQuery();
	bool finishServerQuery();
	void showServers();
	LocalAccount* localAccount(const std::string& name);
	void loadProfiles();
	void saveProfiles();
	static std::string loginToken(const LocalAccount& local);
	void pollJoin();
	void setSoldierRows(const std::vector<std::string>& soldiers);
	// The soldier's local profile (isTransactionComplete 0x10049bf0): the
	// one whose accounts match, else a new one (master the account).
	void takeProfile(const std::string& account, const std::string& soldier);
	// A profile was loaded: its settings to the pages and the game.
	void profileLoaded();
	// The localProfiles list (0x100396b0): the profiles without an account
	// or GameSpy nick, each row's profileIndex its place in all of them.
	void showLocalProfiles();
	LocalProfileManager* m_profiles = nullptr;
	std::vector<int> m_localProfileIndices;
	void log(const std::string& line) const;

	ui::NativeRegistry& m_natives;
	std::vector<std::string> m_antialiasingModes {"Off"};
	MenuServices m_services;

	// Startup checks.
	std::shared_ptr<Job> m_onlineCheck;
	bool m_online = false;
	bool m_offline = false; // forced offline mode (Logic.setOfflineMode)

	// The account: an EA login (online) or a local one (offline).
	struct Account {
		std::string name;
		std::vector<std::string> soldiers;
		bool loggedIn = false;
		bool connected = false; // to the account service
	} m_account;
	std::string m_soldier, m_namePrefix;
	AccountReply m_soldierLogin;
	bool m_adoptedLoginPending = false; // adoptLogin: the login page still to leave
	std::shared_ptr<Job> m_transaction; // the running login
	// The running transaction: a login (account, soldier) or one of the
	// account pages' (prepareCreateMasterAccount, createMasterAccount,
	// createSubAccount, disableSubAccount).
	Transaction m_transactionKind = Transaction::None;
	bool m_transactionRemember = false;
	std::string m_transactionName, m_transactionPassword;
	int m_lastError = 0;
	long m_lastFeslError = 0;
	// Error 5's field errors (EAOnlineManager +0x110), the first shown;
	// #MIN_AGE# of LOCERROR_underage (+0xf4).
	std::vector<std::string> m_fieldErrors;
	std::string m_minimumAge;
	// The account page's: GetTos's text, GetCountryList's countries, the
	// new account's country (an index into them, -1 none).
	std::string m_termsOfService;
	std::vector<net::FeslCountry> m_countries;
	int m_accountCountry = -1;
	int m_newAccountCountry = -1;

	std::vector<LocalAccount> m_local;
	std::string m_lastUser;
	std::string m_profileFile;

	// The soldiers' stats.
	stats::StatsStore m_stats;
	bool m_booster = true;
	int m_rankNotification = 0; // PlayerStats.getRankNotification: 1 up, 2 down

	struct Message {
		int type = 0;
		int code = 0;
		std::string text;
	};
	std::vector<Message> m_messages;

	// Servers.
	std::shared_ptr<Job> m_query;
	std::vector<Server> m_servers;
	// Awards (awards.con): none is held offline (the stats server granted
	// them); the pages show each locked, with its criteria.
	std::vector<stats::AwardDefinition> m_awards;
	std::string m_selectedAward;
	struct AwardRow {
		bool check = false;    // mcIconCheck shown
		float progress = -1;   // mcProgress.setValue, -1 none
	};
	std::vector<AwardRow> m_awardRows;
	std::shared_ptr<Job> m_lanQuery;
	std::vector<Server> m_lanServers; // the LOCAL page's
	void startLanQuery();
	bool finishLanQuery();
	void showLanServers();
	// The server a list's row shows (nullptr: a header or no server); the
	// quick and advanced lists hold "Favorites", the favourites, a gap,
	// "Live servers" and the live ones. `favourite` tells which kind.
	const Server* serverAt(const std::string& listId, int row, bool* favourite = nullptr) const;
	bool isHeaderRow(const std::string& listId, int row) const;
	std::vector<Server> m_favouriteServers, m_historyServers;
	std::vector<FavouriteServer> m_favourites, m_history; // without settings objects
	std::map<int, std::string> m_toggleFilterValues;      // Multiplay.setToggleFilter's query texts by bit
	std::string m_joinPassword;
	std::string m_connectHost; // GSConnectToIpHost / Port without settings objects
	int m_connectPort = 17567;

	std::vector<ModEntry> m_mods;
	std::string m_currentModPath = "mods/bf2142";
	int m_selectedMod = -1; // Mod.selectMod (SwiffPlayer 0x101189ec)

	struct CurrentGame {
		MenuMap map;
		int maxPlayers = 0;
	};
	std::optional<CurrentGame> m_currentGame;

	int m_activateReason = 0;
	std::string m_frameLabel;
	int m_waitCursor = 0;
	bool m_cursorShown = false; // Cursor.setCursor cleared the window's hide flag
	// Profile's equipment natives: the kits per team (read once), the
	// selections (0x1012bd48 / 0x1012bcb4).
	std::vector<std::vector<MenuKit>> m_menuKits;
	bool m_menuKitsRead = false;
	std::string m_selectedEquipment, m_selectedUnlockEquipment;
	const MenuEquipment* findEquipment(const std::string& templateName);
	// SwiffRender's credits textures (+0x45c, Logic.cacheCredits).
	std::vector<std::string> m_creditTextures;
	bool m_cursorEnabled = true;

	std::string m_infoHost; // the server info popup's server
	int m_serverInfoRows = 0; // the rules rows with values (0x10068080's +0x24)

	CommandLine m_commandLine;
	int m_commandLineType = 0;         // SwiffHost +0xd94
	bool m_async = false;              // the player's +0x48 (Logic.get/setAsync)
	bool m_isLoading = false;          // SwiffHost +0x7b4 (Logic.setIsLoading)
	std::string m_currentServerHost;   // SwiffHost slot 0x130's (setCurrentServerId)
	int m_currentServerPort = 0, m_currentServerQueryPort = 0;
	int m_serverInfoRevision[2] = {0, 0}; // slots 0x138 / 0x13c
	std::array<std::string, 2> m_teamNames; // 0x1012bc3c / 0x1012bc58 (cacheExtendedServerInfo's)
	std::string m_playerName;
	std::string m_demoDirectory;
	std::vector<LocalDemo> m_demos;
	bool m_hasNewBookmark = false;

	// The controls page.
	void bindControls();
	input::ControlMaps* m_controls = nullptr;
	std::string m_lastInput, m_lastDevice;
	float m_lastDirection = 1;
	int m_controlMap = 0;
	// mapInput's refusal (error 1): the input asked for and the one the
	// key is on already, until forceSetLastInput binds it anyway.
	struct PendingInput {
		std::string map, input, device, control;
		int slot = 0;
		float sign = 1;
		std::string duplicateMap, duplicateInput;
		float duplicateSign = 1;
	};
	std::optional<PendingInput> m_pendingInput;
	// Binds m_pendingInput (its duplicate's key taken off first).
	void bindPendingInput();

	// Starting a game.
	bool m_gameRunning = false;
	bool m_singleplayStarting = false; // setSingleplayStarting
	std::vector<MenuMap> m_maps;
	std::string m_filterGameMode = "gpm_sp";
	std::vector<MenuMap> m_mapList;
	// ServerSettings and GeneralSettings values by name ("MaxPlayers").
	std::map<std::string, ui::avm1::Value> m_settings;
	std::map<std::string, ui::avm1::Value> m_appliedSettings;
	std::string m_settingsFile;
	void saveSettings() const;
	SettingsObjects* m_objects = nullptr;
	void exportSettings(const std::string& prefix);

	std::shared_ptr<Job> m_joinProbe;
	bool m_joinReported = false;
	std::string m_joinHost;
	uint16_t m_joinPort = 0;
	MenuMap m_joinMap;
};

// What the menu's scripts give the game (credits.con, gameModes.con and
// menuTeams.con, run once when the menu starts: SwiffHost slot 5
// 0x004697c0, MenuTeamManager slot 4 0x004957f0), as the console objects
// SwiffHost (singleton 0x00a0f7ac, vtable 0x00924d50) and MenuTeamManager
// (0x00a0f7b8, vtable 0x00925c40) keep it. SwiffHost's page listeners
// (slot 241 0x00475cd0), its online news line (slot 247 0x00475d60) and
// its data copies (0x0047a8e0, the end-of-round block 0x0047ac90 /
// 0x0047af00) the menu bindings replace with their own state.
struct MenuHost {
	// SwiffHost.addCredit, setScroll*, enableScroller (Scroller.h).
	ui::CreditsScroller* scroller = nullptr;
	// SwiffHost.addGameMode (0x0046a580) into ModInfo's map (+0x1c, slot
	// 0x44 0x00461740): its name by id (slot 0x48 0x00460ff0, the id
	// lower-cased; "N/A" when unknown).
	std::map<std::string, std::string> gameModes;
	std::string gameModeName(const std::string& id) const;
	// SwiffHost.addAward (0x0046a6e0 into PlayerAwards slot 0x28,
	// 0x00459250; the first argument unused): kind 1 below id 200, 0 to
	// 299, 2 to 399, 3 above; keys AWARD_NAME_<id>[_<level> for kind 1].
	struct Award {
		int id = 0, level = 0, kind = 0, value = 0;
		std::string nameKey, descriptionKey;
	};
	std::vector<Award> awards;
	// SwiffHost.setLatestGameVersion.
	std::string latestGameVersion;
	// SwiffHost.loadImage (0x0046bfa0): the texture loads (a precache).
	std::function<bool(const std::string& path)> loadImage;
	// SwiffHost.joinServer "ip" port queryPort and disconnectGame.
	std::function<bool(const std::string& host, int port, int queryPort)> joinServer;
	std::function<bool()> disconnectGame;
	// MenuTeamManager.addTeam (0x00495be0) name and kit folder, addKit
	// (0x00494da0) a kit file of the last team, addWeapon (0x00491a60) a
	// weapon's damage, accuracy and rate of fire (by template, any case).
	struct Team {
		std::string name, path;
		std::vector<std::string> kits;
	};
	std::vector<Team> teams;
	struct WeaponStats {
		int damage = 0, accuracy = 0, rateOfFire = 0;
	};
	std::map<std::string, WeaponStats> weapons; // lower-cased template
};
// SwiffHost.* and MenuTeamManager.* into `host`.
void registerMenuHostConsole(Console& console, MenuHost& host);

} // namespace dice::hfe::menu
