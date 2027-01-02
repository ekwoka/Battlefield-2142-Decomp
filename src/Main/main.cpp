// bf2142: the native executable.
//
// For now this boots the engine as far as the rewrite goes: it sets up the
// virtual file system for the mod, runs the start-up scripts in the order
// the original does (FUN_00406420 and FUN_0040d270 in 1.51), and reports
// which console methods the scripts called that aren't implemented yet.
//
// usage: bf2142 [--game <install dir>] [--api <console method csv>] [--verbose]
//               [+modPath mods/bf2142] [+dedicated 1]
//               [+level Camp_Gibraltar [+gameMode gpm_cq] [+mapSize 32]]
//               [--view | --screenshot out.png] [--camera x/y/z/yaw/pitch]
//               [--nosound] [--sound] [--play-sound <name>]
//               [--play [team]] [--drive <vehicle template>]
//               [--director] (with --bots N: a match of bots, a spectator camera cutting between them)
//               [--director-mode interest|kills|kills-rotate] [--director-idle <seconds>] [--director-streak <seconds>]
//               [--director-travel <seconds|off>]
//               [--record-demo <name>] [--demo <file|name>] [--demo-stats <file>]
//               [--log <file>] (everything printed, also in the file, each line with the time)
//               [--director-first-person] [--follow-hud] [--demo-follow <player>] [--demo-first-person]
// --view opens a window showing the level (needs a build with SDL3);
// --screenshot renders one frame to a PNG instead.
// --director runs a match of bots only (the local player spectates) and
// places the camera itself (Game/Director.h): it cuts between the bots most
// worth watching (fighting, capturing, assaulting a Titan; not idling or in
// spawn), in chase, first-person and wide shots, for an outside screen
// recorder; the HUD is hidden (H shows it), Space cuts to the next shot,
// and each cut is logged. In the kills modes a cut to a killer (or off a
// death) travels there instead, eased over 1 to 3 s (--director-travel: the
// longest, or off), a hard cut when the new shot is over 400 m off.
// --record-demo records the round (singleplayer, --simulate or --host) as
// demo.recordDemo does, into ./Demos/<name>.bf2142demo; --demo plays one
// back (a bare name from ./Demos/).
// The install directory defaults to $BF2142_GAME_DIR. The API tables are
// symbols/*.console.csv (one --api each): methods listed there but not
// implemented are registered as stubs with the original's argument counts.
#include "Animation/AnimationConsole.h"
#include "DemoCamera.h"
#include "LogFile.h"
#include "Console/Console.h"
#include "Console/ConsoleWindow.h"
#include "Console/ConsoleBinding.h"
#include "Game/CombatAreas.h"
#include "Game/TickProf.h"
#include "Game/GameLogic.h"
#include "Game/KitUnlocks.h"
#include "Hud/Hud.h"
#include "Hud/Widescreen.h"
#include "Input/ControlMap.h"
#include "Input/GameControllers.h"
#include "Net/Fesl.h"
#include "Net/OnlineConfig.h"
#include "Platform/Platform.h"
#include "Net/OnlineSession.h"
#include "Net/OpenSpyEmulator.h"
#include "Net/Demo.h"
#include "Net/GameClient.h"
#include "Net/GameConnection.h"
#include "Net/GhostLayout.h"
#include "Net/Networkables.h"
#include "Net/RemoteInput.h"
#include "Net/GameEvents.h"
#include "Net/ServerBrowser.h"
#include "Net/ServerQuery.h"
#include "AI/NavMesh.h"
#include "Console/ConsoleBinding.h"
#include "Game/Bots.h"
#include "Game/Director.h"
#include "UI/Player/Player.h"
#include "IO/Localization/Localization.h"
#include "HostedGame.h"
#include "HudWorld.h"
#include "ServerAdmin.h"
#include "ServerScriptBridge.h"
#include "Net/RemoteConsole.h"
#if BF2142_HAS_PYTHON
#include "AdminScript.h"
#endif
#include "Prediction.h"
#include "RemoteGuns.h"
#include "RoundVisuals.h"
#include "Movie/MovieDecoder.h"
#include "Movie/MovieQueue.h"
#include "Movie/MenuVideo.h"
#include "HudAlerts.h"
#include "HudCombatArea.h"
#include "HudMenus.h"
#include "DeploymentLifecycle.h"
#include "DeploymentTeam.h"
#include "Game/StanceKeys.h"
#include "HudMenusChat.h"
#include "HudMenusComm.h"
#include "HudMenusKits.h"
#include "HudMenusVehicles.h"
#include "MapCommanderMarkers.h"
#include "MapControlPointIcon.h"
#include "MapPlayerMarker.h"
#include "MapOrderMarker.h"
#include "SpawnGroupMarkers.h"
#include "MenuBindings.h"
#include "MenuGameState.h"
#include "MenuSignIn.h"
#include "MenuSingleplayBots.h"
#include "SettingsObjects.h"
#include "PlayerCamera.h"
#include "EndOfRoundBindings.h"
#include "Game/GameWorld.h"
#include "Stats/Stats.h"
#include "Game/ScriptBridge.h"
#if BF2142_HAS_PYTHON
#include "Python/ScriptHost.h"
#endif
#include "Physics/CollisionTemplateManager.h"
#include "Physics/MaterialManager.h"
#include "IO/File/FileManager.h"
#include "IO/File/ZipArchive.h"
#include "Geometry/GeometryTemplateManager.h"
#include "Scene/EffectSettings.h"
#include "Scene/EnhancedSettings.h"
#include "Scene/LightSettings.h"
#include "Scene/OvergrowthSettings.h"
#include "Scene/PostProductionSettings.h"
#include "Sound/Game/SoundConsole.h"
#include "Sound/Game/GameSounds.h"
#include "Sound/Game/SoundManager.h"
#include "Sound/Game/VoiceMessages.h"
#include "Sound/Game/VfsSoundFileSystem.h"
#include "Sound/SoundEngine/EnhancedAudio.h"
#if BF2142_HAS_STEAM_AUDIO
#include "Sound/Enhanced/SteamAudioOcclusion.h"
#endif
#include "GameAudio.h"
#include "Terrain/Heightmap.h"
#include "Terrain/TerrainData.h"
#include "World/Object.h"
#include "World/ObjectTemplateManager.h"
#include "World/TemplateFiles.h"
#include "World/WorldConsole.h"
#include "Voip/VoiceChat.h"
#include "Voip/VoipNatives.h"

#include "Nametags.h"
#include "Render/OverheadView.h" // header-only: the camera's placement, renderer or not
#if BF2142_HAS_RENDERER
#include "Render/LevelRenderer.h"
#include "Viewer.h"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <ctime>
#include <chrono>
#include <csignal>
#include <functional>
#include <cmath>
#include <filesystem>
#include <optional>
#include <thread>
#include <tuple>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace dice::hfe;

struct Options {
	std::string gameDir;
	std::vector<std::string> apiTables;
	std::string modPath = "mods/bf2142";
	std::string level;           // e.g. "Camp_Gibraltar"
	std::string gameMode = "gpm_cq";
	int mapSize = 32;
	bool dedicated = false;
	bool verbose = false;
	bool view = false;
	bool viewAsked = false; // --view given: keep the window even with --simulate
	std::string screenshot;
	std::string camera;
	bool sound = false;          // create the audio engine (on with a window)
	bool noSound = false;        // --nosound: no audio engine, even with a window
	std::string playSound;       // play a named sound after start-up
	std::vector<std::string> spawns; // "<template>@x/y/z[/yaw]" objects to add for viewing
	std::string animation;       // .baf played by skinned objects in the viewer
	int playTeam = 0;            // --play: control a soldier of this team (1 PAC, 2 EU)
	std::string drive;           // --drive <vehicle>: put one before the player and drive it
	std::string kit;             // --kit <name|n>: the player's kit (the team's kit list, by name or from 1)
	int bots = 0;                // --bots N: AI players, alternately PAC and EU
	bool botsGiven = false;      // --bots given (a direct start from the menu takes it over the profile's)
	int simulate = 0;            // --simulate N: run N seconds headless, then show the scores
	bool enhanced = false;       // --enhanced: start with enhanced.enabled 1 (Scene/EnhancedSettings.h)
	std::string language = "English"; // --language: the registry's Language (0x00405360), strings.csv's column
	bool servers = false;        // --servers: list the servers OpenSpy's master server knows
	std::string connect;         // --connect host[:port] (the original's +joinServer): play on a game server
	std::string joinServer;      // +joinServer <address>: with the menu, its command-line join (GSJoinAddress)
	std::string joinPassword;    // +password <text>: that server's (GSPassword)
	bool hostServer = false;     // +hostServer 1: with the menu, its command-line host (GSIsServer)
	std::string demo;            // --demo <file.bf2142demo>: play a recorded game back (Net/Demo.h)
	std::string demoCamera;      // --demo-camera <file.bf2142cam>: the demo's camera from a file (demo.cameramode playback)
	std::string demoRecordCamera; // --demo-record-camera <file.bf2142cam>: record the demo's camera (demo.cameramode record)
	std::string recordDemo;      // --record-demo <name>: demo.recordDemo <name> as the round starts (singleplayer, --simulate, --host)
	std::string demoStats;       // --demo-stats <file>: print a demo's ghost update rates and size, then quit
	std::vector<std::string> serverSettings; // +sv.<setting> <value>: set once sv.* is bound (a local round's own too)
	bool host = false;           // --host: serve the local game to other clients (HostedGame.h)
	bool playTeamGiven = false;  // --play 1|2: on a server, ask for that team (PostRemote 6/7)
	bool walk = false;           // --walk: on a server without a window, walk and turn (the prediction's check)
	bool spectate = false;       // --spectate: on a server, join as a spectator (the menu's SPECTATOR)
	bool director = false;       // --director: a match of bots only, the camera cutting between them (Game/Director.h)
	game::director::Settings directorSettings; // --director-mode interest|kills|kills-rotate, --director-idle <s>, --director-streak <s>
	bool directorFirstPerson = false; // --director-first-person: every infantry shot in first person (Settings::firstPersonShare 1, no wide shots)
	bool followHud = false;      // --follow-hud: a first-person follow (enhanced.followFirstPerson) shows the followed player's HUD from the start (J toggles it)
	std::string demoFollow;      // --demo-follow <player name|id>: the demo camera follows that player
	bool demoFirstPerson = false; // --demo-first-person: the demo's followed player in his own first person (enhanced.followFirstPerson)
	// --remote-actions "<s>:<op> ...": on a server without a window, the
	// inputs from that second of the round on (crouch, prone, stand, fire,
	// hold (stop firing), reload, forward, stop, turn:<deg a tick>,
	// face:<player name> (turn towards that soldier; "enemy" the nearest,
	// or an object by its template), goto:<the same> (and walk up to it),
	// still (no turning), zoom (the alternate fire's press), pitch:<deg>
	// (the aim, up positive), and the rest the README lists: presses
	// (use, seat:<n>, item:<n>, ...) and requests (team, kit, spawn, ...)).
	std::string remoteActions;
	std::string maps;            // --maps level[:mode[:size]],...: a playlist for --host (map changes on the same connections)
	uint16_t hostPort = 17567;   // +port N (the original's "specifies the network port to be used")
	uint16_t queryPort = 29900;  // --query-port N: the LAN query responder's (0: none)
	bool hostPortGiven = false, queryPortGiven = false, timeLimitGiven = false; // given on the command line (over sv.*)
	std::string configFile;      // +config <file>: a server's settings (default <mod>/Settings/ServerSettings.con)
	std::string mapListFile;     // +mapList <file>: a server's map list (default <mod>/Settings/maplist.con)
	std::string overlayPath;     // +overlayPath <dir/>: the original's GSOverlayPath (its Settings/, admin/default.cfg)
	std::string rcon;            // --rcon host[:port]: talk to a server's remote console (admin/default.py)
	std::string rconPassword;    // --rcon-password <password> (admin/default.cfg's)
	std::vector<std::string> rconCommands; // --rcon-command "<console command>" (repeatable; "exec" is added)
	bool movies = true;          // --no-movies: no start-up movies (Init.con's bf2Engine.playMovie)
	std::string movie;           // --movie <file>: play that movie (Movies/<name>.bik under the mod)
	float movieSeconds = 1;      // --movie-seconds: with --screenshot, the movie's frame at that time
	std::string lanAddress = "255.255.255.255"; // --lan <address>: where the LOCAL page's search probes
	std::string playerName;      // --name N: our name on a server (ChangePlayerName)
	bool wideScreen = false;     // +widescreen 1: WideScreenEx (0x00409950 case 0x13), modes wider than 4:3 listed
	std::string probe;           // --probe host[:port]: shake hands and show what the server sends
	// Network diagnostics for a joined game (Net/NetDiagnostics.h):
	std::string netLog;          // --net-log <file>: every datagram in and out, hex and decoded, and the problems
	std::string logFile;         // --log <file>: everything printed, also in this file, each line with the wall clock (LogFile.h)
	bool netStrict = false;      // --net-strict: each problem on stderr as found, a summary at the end
	int joinDelay = 0;            // --join-delay <s>: with --login, wait this long after the login before --connect (live tests)
	std::string netCapture;      // --net-capture <file>: the datagrams, for --net-replay
	std::string netReplay;       // --net-replay <file>: play a capture into the client (offline, nothing sent)
	int netReplaySession = 1;    // --net-replay-session <n>: the capture's nth connect (a menu run may hold several)
	bool netReplayHold = false;  // --net-replay-hold: at the recording's end the replay stays connected (to look at its end)
	uint32_t profileId = 0xffffffff; // the soldier's profile from --login
	bool fesl = false;           // --fesl: greet the account service (no login)
	bool scoreboard = false;     // --scoreboard: show it (as Tab does)
	bool spawnScreen = false;    // --spawn-screen: begin at deployment before creating a soldier
	bool commanderScreen = false; // --commander-screen: take command and open its screen
	std::vector<std::string> unlocks; // --unlocks a,b: the ItemContainers chosen (the customise screen's)
	bool squadLeader = false;    // --squad-leader: lead a squad the team's bots join
	std::string menu;            // --menu [mainMenu|endOfRound]: the Flash menu over everything
	float menuSeconds = 10;      // --menu-seconds: how long a screenshot lets the menu play first
	std::vector<std::string> console; // --console "<command>": run once the round has started
	std::vector<std::string> enhancedSettings; // +enhanced.<setting> <value>: set at startup (Scene/EnhancedSettings.h)
	bool offline = false;        // --offline: the menu finds no account service (offline mode)
	// --hud-click x/y[/right|/move] (repeatable): a click (or a pointer
	// move) on the HUD's 800 x 600 screen before the screenshot.
	std::vector<std::string> hudClicks;
	std::string inputScript;     // --input-script "<s>:<command> ...": scripted input in the window (Viewer.h)
	// --keys "<s>:<op> ...": the window's game input without a window (the
	// game's controls held and released, the HUD's text boxes typed into,
	// HUD clicks, console lines), run after the round starts (runKeyScript).
	std::string keys;
	std::string actions;         // --actions "<command> ...": the soldier's inputs before a screenshot (off screen)
	std::string menuScript;      // --menu-script "wait:12 click:x,y type:text ...": drive the menu headless
	std::string login;           // --login [name:password[@soldier]]: log in (FESL, then GameSpy Presence); bare: the configured credentials
	bool online = false;         // --online: the live services (OpenSpy); without it only this machine (Net/OnlineConfig.h)
	bool openspyEmulator = false; // --openspy-emulator: run the local stand-ins of OpenSpy's services (Net/OpenSpyEmulator.h)
	std::vector<std::string> emulatorAccounts; // --emulator-account name:password@soldier[,soldier]
	std::vector<std::string> emulatorCdKeys;   // --emulator-cdkey KEY: the CD-key service takes only these
	std::vector<std::string> emulatorServers;  // --emulator-list host:gameport[:queryport]: what the master lists
	bool requireLogin = false;   // --require-login: a host checks logins as a retail server (HostSetup::login)
	// The login's results for the game connection (Net/OnlineSession.h).
	std::string onlineSoldier, onlineTicket;
	uint32_t onlineNameChecksum = 0;
	std::string onlineAccount;               // --login's account (for --menu: the menu starts logged in)
	std::vector<std::string> onlineSoldiers; // and its soldiers
	std::string dumpTemplate;    // --dump-template: print a template's tree and settings
	std::string cameraMode = "first"; // --camera-mode first|third: the player's initial/debug view
	bool zoom = false;           // --zoom: a screenshot's soldier zooms in after its burst
	int seat = 0;                // --seat N: with --drive, stay aboard in seat N (1 the driver)
	bool botDriver = false;      // --bot-driver: with --drive and --seat, the nearest teammate bot takes the free driver seat
	// Set by a game started from the menu (server settings).
	float botSkill = -1;         // 0..1, -1 for the AI scripts' own
	int ticketRatio = 100;
	int timeLimit = 0;
	int scoreLimit = 0;
	int maxPlayers = 64;
};

bool parseOptions(int argc, char** argv, Options& options)
{
	if (const char* dir = std::getenv("BF2142_GAME_DIR")) {
		options.gameDir = dir;
	}
	for (int i = 1; i < argc; ++i) {
		const std::string arg = argv[i];
		const bool hasValue = i + 1 < argc;
		if (arg == "--game" && hasValue) {
			options.gameDir = argv[++i];
		} else if (arg == "--api" && hasValue) {
			options.apiTables.push_back(argv[++i]);
		} else if (arg == "--view") {
			options.view = true;
			options.viewAsked = true;
			options.sound = true;
		} else if (arg == "--nosound") {
			options.noSound = true;
		} else if (arg == "--sound") {
			options.sound = true; // the audio engine without a window (with --simulate or --screenshot)
		} else if (arg == "--play-sound" && hasValue) {
			options.playSound = argv[++i];
			options.sound = true;
		} else if (arg == "--screenshot" && hasValue) {
			options.screenshot = argv[++i];
		} else if (arg == "--camera" && hasValue) {
			options.camera = argv[++i];
		} else if (arg == "--connect" && hasValue) {
			options.connect = argv[++i];
			options.view = options.screenshot.empty();
		} else if (arg == "--demo" && hasValue) {
			// A demo plays as a joined game whose payloads come from the
			// file (the client pump with no socket, 0x004b52e0).
			options.demo = argv[++i];
			options.connect = "demo";
			options.view = options.screenshot.empty();
		} else if (arg == "--demo-camera" && hasValue) {
			// The original's demo options file: demo.cameramode playback
			// with demo.camerafile (0x0043a3a0, 0x00517490 -> 0x00516830).
			options.demoCamera = argv[++i];
		} else if (arg == "--demo-record-camera" && hasValue) {
			// demo.cameramode record (0x00517490 -> 0x005171f0).
			options.demoRecordCamera = argv[++i];
		} else if (arg == "--record-demo" && hasValue) {
			options.recordDemo = argv[++i];
		} else if (arg == "--demo-stats" && hasValue) {
			options.demoStats = argv[++i];
		} else if (arg == "--probe" && hasValue) {
			options.probe = argv[++i];
		} else if (arg == "--log" && hasValue) {
			options.logFile = argv[++i];
		} else if (arg == "--net-log" && hasValue) {
			options.netLog = argv[++i];
		} else if (arg == "--join-delay" && hasValue) {
			options.joinDelay = std::max(0, std::atoi(argv[++i]));
		} else if (arg == "--net-strict") {
			options.netStrict = true;
		} else if (arg == "--net-capture" && hasValue) {
			options.netCapture = argv[++i];
		} else if (arg == "--net-replay" && hasValue) {
			// A capture plays as a joined game whose datagrams come from the
			// file (the connect reply on); nothing is sent.
			options.netReplay = argv[++i];
			options.connect = "replay";
			options.view = options.screenshot.empty();
		} else if (arg == "--net-replay-session" && hasValue) {
			options.netReplaySession = std::max(1, std::atoi(argv[++i]));
		} else if (arg == "--net-replay-hold") {
			options.netReplayHold = true;
		} else if (arg == "--servers") {
			options.servers = true;
		} else if (arg == "--simulate" && hasValue) {
			options.simulate = std::atoi(argv[++i]);
		} else if (arg == "--language" && hasValue) {
			options.language = argv[++i]; // German, Russian, Chinese_Simplified, ... (strings.csv's header)
		} else if (arg == "--bots" && hasValue) {
			options.bots = std::atoi(argv[++i]);
			options.botsGiven = true;
		} else if (arg == "--bot-skill" && hasValue) {
			options.botSkill = std::clamp(static_cast<float>(std::atof(argv[++i])), 0.0f, 1.0f);
		} else if (arg == "--team" && hasValue) {
			// The team the player joins (--play's, or a direct start's from the menu).
			const int team = std::atoi(argv[++i]);
			if (team == 1 || team == 2) {
				options.playTeam = team;
				options.playTeamGiven = true;
			}
		} else if (arg == "--menu") {
			options.menu = hasValue && argv[i + 1][0] != '-' && argv[i + 1][0] != '+' ? argv[++i] : "mainMenu";
			options.view = options.screenshot.empty();
		} else if (arg == "--console" && hasValue) {
			options.console.push_back(argv[++i]);
		} else if (arg == "--enhanced") {
			options.enhanced = true;
		} else if (arg == "--offline") {
			options.offline = true;
		} else if (arg == "--hud-click" && hasValue) {
			options.hudClicks.push_back(argv[++i]);
		} else if (arg == "--input-script" && hasValue) {
			options.inputScript = argv[++i];
		} else if (arg == "--keys" && hasValue) {
			options.keys = argv[++i];
		} else if (arg == "--actions" && hasValue) {
			options.actions = argv[++i];
		} else if (arg == "--remote-actions" && hasValue) {
			options.remoteActions = argv[++i];
		} else if (arg == "--menu-script" && hasValue) {
			options.menuScript = argv[++i];
			if (options.menu.empty()) {
				options.menu = "mainMenu";
			}
		} else if (arg == "--menu-seconds" && hasValue) {
			options.menuSeconds = static_cast<float>(std::atof(argv[++i]));
		} else if (arg == "--unlock-all") {
			// Accepted for old scripts: every unlock is always owned.
		} else if (arg == "--squad-leader") {
			options.squadLeader = true;
		} else if (arg == "--unlocks" && hasValue) {
			std::stringstream list(argv[++i]);
			for (std::string name; std::getline(list, name, ',');) {
				if (!name.empty()) {
					options.unlocks.push_back(name);
				}
			}
		} else if (arg == "--spawn-screen") {
			options.spawnScreen = true;
		} else if (arg == "--commander-screen") {
			options.commanderScreen = true;
		} else if (arg == "--scoreboard") {
			options.scoreboard = true;
		} else if (arg == "--fesl") {
			options.fesl = true;
		} else if (arg == "--login") {
			options.login = hasValue && argv[i + 1][0] != '-' && argv[i + 1][0] != '+' ? argv[++i] : "config";
		} else if (arg == "--online") {
			options.online = true;
		} else if (arg == "--openspy-emulator") {
			options.openspyEmulator = true;
		} else if (arg == "--emulator-account" && hasValue) {
			options.emulatorAccounts.push_back(argv[++i]);
		} else if (arg == "--emulator-cdkey" && hasValue) {
			options.emulatorCdKeys.push_back(argv[++i]);
		} else if (arg == "--emulator-list" && hasValue) {
			options.emulatorServers.push_back(argv[++i]);
		} else if (arg == "--require-login") {
			options.requireLogin = true;
		} else if (arg == "--kit" && hasValue) {
			options.kit = argv[++i];
		} else if (arg == "--drive" && hasValue) {
			options.drive = argv[++i];
			if (options.playTeam == 0) {
				options.playTeam = 2;
			}
		} else if (arg == "--spawn" && hasValue) {
			options.spawns.push_back(argv[++i]);
		} else if (arg == "--play") {
			if (!options.playTeamGiven) {
				options.playTeam = 2; // else --team's
			}
			if (hasValue && (std::string(argv[i + 1]) == "1" || std::string(argv[i + 1]) == "2")) {
				options.playTeam = std::atoi(argv[++i]);
				options.playTeamGiven = true;
			}
			options.view = true;
		} else if (arg == "--seat" && hasValue) {
			options.seat = std::atoi(argv[++i]);
		} else if (arg == "--bot-driver") {
			options.botDriver = true;
		} else if (arg == "--zoom") {
			options.zoom = true;
		} else if (arg == "--camera-mode" && hasValue) {
			options.cameraMode = argv[++i];
		} else if (arg == "--dump-template" && hasValue) {
			options.dumpTemplate = argv[++i];
		} else if (arg == "--animation" && hasValue) {
			options.animation = argv[++i];
		} else if (arg == "--verbose") {
			options.verbose = true;
		} else if (arg == "+modPath" && hasValue) {
			options.modPath = argv[++i];
		} else if (arg == "+level" && hasValue) {
			options.level = argv[++i];
		} else if (arg == "+gameMode" && hasValue) {
			options.gameMode = argv[++i];
		} else if (arg == "+mapSize" && hasValue) {
			options.mapSize = std::atoi(argv[++i]);
		} else if (arg == "+joinServer" && hasValue) {
			options.connect = options.joinServer = argv[++i];
		} else if (arg == "+password" && hasValue) {
			options.joinPassword = argv[++i];
		} else if (arg == "+hostServer" && hasValue) {
			options.hostServer = std::atoi(argv[++i]) != 0;
		} else if (arg == "+port" && hasValue) {
			options.hostPort = static_cast<uint16_t>(std::atoi(argv[++i]));
			options.hostPortGiven = true;
		} else if (arg == "+config" && hasValue) {
			options.configFile = argv[++i];
		} else if (arg == "+mapList" && hasValue) {
			options.mapListFile = argv[++i];
		} else if (arg == "+overlayPath" && hasValue) {
			options.overlayPath = argv[++i];
			if (!options.overlayPath.empty() && options.overlayPath.back() != '/' && options.overlayPath.back() != '\\') {
				options.overlayPath += '/';
			}
		} else if (arg == "--dedicated") {
			options.dedicated = true;
		} else if (arg == "--rcon" && hasValue) {
			options.rcon = argv[++i];
		} else if (arg == "--rcon-password" && hasValue) {
			options.rconPassword = argv[++i];
		} else if (arg == "--rcon-command" && hasValue) {
			options.rconCommands.push_back(argv[++i]);
		} else if (arg == "--no-movies") {
			options.movies = false;
		} else if (arg == "--movie" && hasValue) {
			options.movie = argv[++i];
		} else if (arg == "--movie-seconds" && hasValue) {
			options.movieSeconds = static_cast<float>(std::atof(argv[++i]));
		} else if (arg == "--host") {
			options.host = true;
		} else if (arg == "--walk") {
			options.walk = true;
		} else if (arg == "--director") {
			options.director = true;
			options.view = options.screenshot.empty();
		} else if (arg == "--director-mode" && hasValue) {
			if (!game::director::parsePolicy(argv[++i], options.directorSettings.policy)) {
				std::fprintf(stderr, "--director-mode: interest, kills or kills-rotate, not %s\n", argv[i]);
				return false;
			}
		} else if (arg == "--director-idle" && hasValue) {
			options.directorSettings.followIdle = static_cast<float>(std::atof(argv[++i]));
		} else if (arg == "--director-streak" && hasValue) {
			options.directorSettings.streak = static_cast<float>(std::atof(argv[++i]));
			options.directorSettings.titanGunStreak = options.directorSettings.streak / 2;
		} else if (arg == "--director-travel" && hasValue) {
			const std::string value = argv[++i];
			options.directorSettings.travel = value == "off" ? 0.0f : std::max(static_cast<float>(std::atof(value.c_str())), 0.0f);
		} else if (arg == "--director-first-person") {
			options.directorFirstPerson = true;
		} else if (arg == "--follow-hud") {
			options.followHud = true;
		} else if (arg == "--demo-follow" && hasValue) {
			options.demoFollow = argv[++i];
		} else if (arg == "--demo-first-person") {
			options.demoFirstPerson = true;
		} else if (arg == "--spectate") {
			options.spectate = true;
		} else if (arg == "--maps" && hasValue) {
			options.maps = argv[++i];
		} else if (arg == "--time-limit" && hasValue) {
			options.timeLimit = std::atoi(argv[++i]);
			options.timeLimitGiven = true;
		} else if (arg == "--query-port" && hasValue) {
			options.queryPort = static_cast<uint16_t>(std::atoi(argv[++i]));
			options.queryPortGiven = true;
		} else if (arg == "--lan" && hasValue) {
			options.lanAddress = argv[++i];
		} else if (arg == "--name" && hasValue) {
			options.playerName = argv[++i];
		} else if (arg == "+widescreen" && hasValue) {
			options.wideScreen = std::atoi(argv[++i]) != 0;
		} else if (arg == "+dedicated" && hasValue) {
			options.dedicated = std::atoi(argv[++i]) != 0;
		} else if (arg.rfind("+enhanced.", 0) == 0 && hasValue) {
			options.enhancedSettings.push_back(arg.substr(1) + " " + argv[++i]);
		} else if (arg.rfind("+sv.", 0) == 0 && hasValue) {
			options.serverSettings.push_back(arg.substr(1) + " " + argv[++i]);
		} else if (arg[0] == '+' && hasValue) {
			++i; // other "+setting value" options are not used yet
		} else {
			std::fprintf(stderr, "unknown option %s\n", arg.c_str());
			return false;
		}
	}
	if ((options.simulate > 0 || !options.keys.empty()) && options.screenshot.empty() && !options.viewAsked) {
		// A game run for a while without a picture stays headless, whatever
		// else asked for the viewer (--play, --connect, --drive): only --view
		// opens a window with it.
		options.view = false;
	}
	// Every window has sound, not only --view's: --menu, --play, --connect and
	// --demo open one too (run-windows.cmd passes no --view).
	if (options.view) {
		options.sound = true;
	}
	if (options.noSound) {
		options.sound = false;
	}
	if (options.gameDir.empty() && options.rcon.empty()) {
		std::fprintf(stderr, "usage: bf2142 --game <BF2142 install dir> [--api symbols/BF2142.exe.console.csv]\n");
		return false;
	}
	// Without --api, the engine's console tables from symbols/ (here, else
	// the source tree's): the game's scripts call methods the rewrite only
	// answers through them, and a level goes wrong without (no control
	// points, a team losing at once).
	if (options.apiTables.empty()) {
		std::vector<std::filesystem::path> roots {"."};
#ifdef BF2142_SOURCE_DIR
		roots.emplace_back(BF2142_SOURCE_DIR);
#endif
		for (const std::filesystem::path& root : roots) {
			const std::filesystem::path exe = root / "symbols" / "BF2142.exe.console.csv";
			const std::filesystem::path rend = root / "symbols" / "RendDX9_ori.dll.console.csv";
			std::error_code error;
			if (std::filesystem::exists(exe, error) && std::filesystem::exists(rend, error)) {
				options.apiTables = {exe.string(), rend.string()};
				break;
			}
		}
	}
	return true;
}

// Unimplemented methods: calls are counted per method.
class StubMethods {
public:
	// Reads object,method,kind,access,min,max,... rows.
	int load(Console& console, const std::string& path)
	{
		std::ifstream in(path);
		std::string line;
		std::getline(in, line); // header
		int count = 0;
		while (std::getline(in, line)) {
			std::vector<std::string> cols;
			std::stringstream row(line);
			for (std::string col; std::getline(row, col, ',');) {
				cols.push_back(col);
			}
			if (cols.size() < 6 || cols[0] == "?") {
				continue;
			}
			const std::string name = cols[0] + "." + cols[1];
			if (console.hasMethod(name)) {
				continue; // implemented
			}
			// Properties, and one-argument methods (setters such as "team" on
			// ControlPoint templates), keep their values on the template.
			const bool setter = cols[2] == "method" && cols[4] == "1" && cols[5] == "1";
			if (cols[0] == "ObjectTemplate" && (cols[2] == "property" || setter)) {
				m_untypedTemplateProperties.push_back(cols[1]);
				continue; // kept on the template, see registerUntypedTemplateProperties
			}
			ConsoleMethod method;
			method.name = name;
			method.kind = cols[2] == "property" ? ConsoleMethodKind::ReadWriteProperty
				: cols[2] == "readonly"         ? ConsoleMethodKind::ReadOnlyProperty
				: cols[2] == "writeonly"        ? ConsoleMethodKind::WriteOnlyProperty
												: ConsoleMethodKind::Method;
			method.access = ConsoleAccess::Anyone;
			method.minArgs = std::atoi(cols[4].c_str());
			method.maxArgs = std::atoi(cols[5].c_str());
			method.invoke = [this, name](const std::vector<std::string>&) {
				++m_calls[name];
				return std::string();
			};
			method.stub = true;
			console.registerMethod(std::move(method));
			++count;
		}
		return count;
	}

	const std::vector<std::string>& untypedTemplateProperties() const { return m_untypedTemplateProperties; }

	void report(size_t top) const
	{
		std::vector<std::pair<std::string, int>> calls(m_calls.begin(), m_calls.end());
		std::sort(calls.begin(), calls.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
		long total = 0;
		for (const auto& [name, count] : calls) {
			total += count;
		}
		std::printf("%ld calls to %zu unimplemented methods; most used:\n", total, calls.size());
		for (size_t i = 0; i < calls.size() && i < top; ++i) {
			std::printf("  %7d %s\n", calls[i].second, calls[i].first.c_str());
		}
	}

private:
	std::map<std::string, int> m_calls;
	std::vector<std::string> m_untypedTemplateProperties;
};

// What the HUD shows of the game (the HUD variables the engine sets each
// frame; the names are the HUD scripts').
// The scoreboard's lists (data 2 friendly and 1 enemy players, 10 and 9
// the teams' totals): name, score, teamwork, kills, deaths, ping, players
// by score. The columns sit under the header icons
// (Ingame/Scoreboard/scoreboard_icons.tga at x 233, 143 wide: score,
// teamwork, kills, deaths, ping); the list's own drawing (RendDX9.dll) is
// not decompiled, so the layout is read off the scripts.
std::function<std::string(const std::string&)> g_localize; // strings.csv
// The local player's control map now (the input manager's, DAT_00a0f7c8
// slot 0x48): the texts' #PI keys come from it (0x00752b70), so a seat's
// "#PIFlareFire#" is the land or air map's key, which the infantry map
// hasn't. Set by updateHud from the vehicle's category, as Viewer picks
// the map it reads.
std::string g_playerControlMap = input::ControlMaps::kInfantry;

constexpr float tabKickColumn = 279; // the KICKVOTE label's 285..373 less the list's 10, the 12-pixel box centred near its start

void setupScoreboard(hud::HudManager& hud)
{
	const std::vector<hud::HudManager::ListColumn> columns {
		{8, 200, 0}, {214, 30, 2}, {245, 30, 2}, {278, 30, 2}, {308, 30, 2}, {342, 30, 2}};
	for (int data : {9, 10}) {
		hud.setListColumns(data, columns);
	}
	// The players' lists add the voice box (column 6, a click toggles the
	// player's mute: 0x007bc590 type 7; where the exe draws it isn't known,
	// so it sits at the name's end), the kit icon (column 7, 15 pixels
	// square as the row filler 0x007bb540 draws it, from the HUD manager's
	// slot 0x64, 0x0074e940: menu::scoreboardIcon; before the voice box)
	// and the Manage tab's kick-vote button (column 8, 0x007bc590 types
	// 10 / 11, under the tab's HUD_TEXT_MENU_SQUAD_MANAGE_KICKVOTE label at
	// 285 / 675, the lists at 10 / 402), and keep the player's id in cell 9.
	auto players = columns;
	players[0].width = 160; // the name, clear of the icons
	players.push_back({196, 0, 0, 12});
	players.push_back({176, 0, 0, 15, {0, 0, 0, 1}}); // black (0x00b3bec0)
	players.push_back({tabKickColumn, 0, 0, 12});
	for (int data : {1, 2}) {
		hud.setListColumns(data, players);
	}	// The "Players" tab first (scoreboard.setToggleShow picks the others).
	hud.set("ToggleScore", 1);
}

void updateTeams(hud::HudManager& hud, const host::HudWorld& world, const game::GameLogic& logic)
{
	const int friendly = world.playerTeam() == 1 ? 1 : 2;
	for (int team = 1; team <= 2; ++team) {
		const std::string prefix = "Team" + std::to_string(team);
		hud.set(prefix + "Selected", world.playerTeam() == team ? 1 : 0);
		hud.setString(prefix + "NameString", team == 1 ? "HUD_TEXT_MENU_SPAWN_ARMY_MEC" : "HUD_TEXT_MENU_SPAWN_ARMY_USMC");
		hud.setString(prefix + "FlagIconPathString", "Ingame/Flags/Icons/Hud/Score/" + logic.team(team).name + "/scoreBoard_Flag.tga");
	}
	// The teams' names and flags (0x0079a5f0: HUD_TEXT_MENU_SPAWN_ARMY_MEC
	// and _USMC for PAC and EU, flags by the team's name).
	for (int side = 0; side < 2; ++side) {
		const int team = side == 0 ? friendly : 3 - friendly;
		const std::string prefix = side == 0 ? "Friendly" : "Enemy";
		hud.setString(prefix + "TeamNameString", team == 1 ? "HUD_TEXT_MENU_SPAWN_ARMY_MEC" : "HUD_TEXT_MENU_SPAWN_ARMY_USMC");
		hud.setString(prefix + "FlagIconPathString", "Ingame/Flags/Icons/Hud/Score/" + logic.team(team).name + "/scoreBoard_Flag.tga");
		hud.setString(prefix + "TeamWinsString", "0");
	}
}

// A player's voice box on the scoreboard (column 6: the voice client's
// mute and talk state; "" none), set while a joined game has voice.
std::function<std::string(int player)> g_scoreboardVoice;
// A joined game's voice: the player talks now and isn't muted (player slots 0x2f4 / 0x2f0); unset without voice.
std::function<bool(int player)> g_mapVoiceTalking;

void updateScoreboard(hud::HudManager& hud, const host::HudWorld& world, const world::ObjectManager& objects)
{
	const int friendly = world.playerTeam() == 1 ? 1 : 2;
	game::GameWorld::PlayerInfo me;
	world.playerInfo(world.localPlayer(), me);
	const std::vector<game::GameWorld::PlayerInfo> everyone = world.playerList();
	for (int side = 0; side < 2; ++side) {
		const int team = side == 0 ? friendly : 3 - friendly;
		std::vector<game::GameWorld::PlayerInfo> players;
		for (const game::GameWorld::PlayerInfo& player : everyone) {
			if (player.team == team) {
				players.push_back(player);
			}
		}
		const auto score = [&world](const game::GameWorld::PlayerInfo& p) { return world.scores(p.id).score; };
		// The team's list in the player manager's order, then 0x004b94a0's
		// (menu::scoreboardOrder: score, skillScore, deaths, the later
		// connection).
		std::stable_sort(players.begin(), players.end(), [](const auto& a, const auto& b) { return a.created < b.created; });
		{
			std::vector<dice::hfe::menu::ScoreboardKey> keys;
			for (const game::GameWorld::PlayerInfo& p : players) {
				const host::HudWorld::Scores n = world.scores(p.id);
				keys.push_back({n.score, n.skillScore, p.deaths, p.connectedAt});
			}
			std::vector<game::GameWorld::PlayerInfo> sorted;
			for (size_t i : dice::hfe::menu::scoreboardOrder(keys)) {
				sorted.push_back(players[i]);
			}
			players = std::move(sorted);
		}
		std::vector<std::vector<std::string>> rows;
		std::vector<std::array<float, 4>> colors, backgrounds;
		int totalScore = 0, totalTeamwork = 0, totalKills = 0, totalDeaths = 0;
		for (const game::GameWorld::PlayerInfo& p : players) {
			// The cells in the list's font 1 (0x007bb540: "\xa71%s\xa70" 0x009b4f1c,
			// "\xa71%d\xa70" 0x009b6854), then the voice box and the id.
			const auto f1 = [](const std::string& text) { return "\xa7" "1" + text + "\xa7" "0"; };
			const host::HudWorld::Scores n = world.scores(p.id);
			// The Manage tab (ToggleManage): the score columns give way to
			// its VOIP, buddy and kick-vote boxes; the kick box for the
			// others' rows.
			const bool manage = hud.number("ToggleManage") != 0;
			const auto cell = [&](const std::string& text) { return manage ? std::string() : f1(text); };
			rows.push_back({f1(p.name), cell(std::to_string(n.score)), cell(std::to_string(n.teamwork)), cell(std::to_string(p.kills)),
				cell(std::to_string(p.deaths)), cell(p.ai ? "BOT" : std::to_string(std::max(n.ping, 0))),
				g_scoreboardVoice && !p.ai && p.id != world.localPlayer() ? g_scoreboardVoice(p.id) : std::string(),
				dice::hfe::menu::scoreboardIcon(p, me.id == world.localPlayer() ? me.team : 0,
					p.kit && objects.find(p.kit) ? objects.find(p.kit)->objectTemplate() : nullptr),
				manage && p.id != world.localPlayer() ? "Ingame/Scoreboard/Icons/kickbutton_up.tga" : std::string(),
				std::to_string(p.id)});
			totalTeamwork += n.teamwork;
			// The row's colours (0x007bb540; see menu::scoreboardStyle).
			dice::hfe::menu::ScoreboardRow look;
			look.alive = p.alive; // the rewrite's man down isn't alive (the HUD's 0x410)
			look.hidden = p.spectator;
			look.friendlyList = side == 0;
			look.local = p.id == world.localPlayer();
			look.sameSquad = me.squad > 0 && p.squad == me.squad;
			look.localCommands = me.commander;
			const dice::hfe::menu::ScoreboardStyle style = dice::hfe::menu::scoreboardStyle(look, static_cast<int>(colors.size()));
			colors.push_back(style.text);
			backgrounds.push_back(style.background);
			totalScore += score(p);
			totalKills += p.kills;
			totalDeaths += p.deaths;
		}
		if (hud.number("ToggleSquads") != 0) {
			// The "Squads" tab: grouped under the squads' header rows
			// (menu::scoreboardBySquad, 0x007baed0 / 0x007ba570).
			std::vector<dice::hfe::menu::ScoreboardMember> members;
			for (size_t i = 0; i < players.size(); ++i) {
				const auto& p = players[i];
				const host::HudWorld::Scores n = world.scores(p.id);
				members.push_back({static_cast<int>(i), p.squad, p.commander, n.score, n.teamwork, p.kills, p.deaths, std::max(n.ping, 0)});
			}
			std::vector<std::vector<std::string>> grouped;
			std::vector<std::array<float, 4>> groupedColors, groupedBackgrounds;
			const auto text = [](const std::string& id) { return g_localize ? g_localize(id) : id; };
			const auto f1 = [](const std::string& t) { return "\xa7" "1" + t + "\xa7" "0"; };
			int memberRow = 0;
			for (const auto& line : dice::hfe::menu::scoreboardBySquad(members)) {
				if (line.member >= 0) {
					grouped.push_back(rows[static_cast<size_t>(line.member)]);
					groupedColors.push_back(colors[static_cast<size_t>(line.member)]);
					const bool local = players[static_cast<size_t>(line.member)].id == world.localPlayer();
					groupedBackgrounds.push_back(local ? std::array<float, 4> {0.392157f, 0.392157f, 0.392157f, 0.35f}
						: memberRow % 2 != 0           ? std::array<float, 4> {0.65098f, 0.65098f, 0.65098f, 0.8f}
													   : std::array<float, 4> {0, 0, 0, 0});
					++memberRow;
					continue;
				}
				const std::string name = line.squad < 0 ? text("HUD_HUD_MENU_COMMANDER_HEADING")
					: line.squad == 0                   ? text("HUD_TEXT_MENU_SPAWN_SQUAD_UNASSIGNED")
														: std::to_string(line.squad) + "  " + dice::hfe::menu::squadName(line.squad);
				if (line.totals) {
					grouped.push_back({f1(name), f1(std::to_string(line.score)), f1(std::to_string(line.teamwork)),
						f1(std::to_string(line.kills)), f1(std::to_string(line.deaths)), f1(std::to_string(line.ping))});
				} else {
					grouped.push_back({f1(name), "", "", "", "", ""});
				}
				const bool mine = side == 0 && line.squad > 0 && line.squad == me.squad;
				groupedColors.push_back(mine ? std::array<float, 4> {0.1412f, 0.502f, 0.2588f, 1} : std::array<float, 4> {0.5f, 0.5f, 0.5f, 1});
				groupedBackgrounds.push_back({0.8431f, 0.8471f, 0.8471f, 0.9f});
			}
			rows = std::move(grouped);
			colors = std::move(groupedColors);
			backgrounds = std::move(groupedBackgrounds);
		}
		if (!dice::hfe::menu::scoreboardListsPlayers(hud.number("ToggleServer") != 0 ? 3 : 0)) {
			rows.clear();
			colors.clear();
			backgrounds.clear();
		}
		hud.setList(side == 0 ? 2 : 1, std::move(rows));
		hud.setListRowColors(side == 0 ? 2 : 1, std::move(colors));
		hud.setListRowBackgrounds(side == 0 ? 2 : 1, std::move(backgrounds));
		hud.setList(side == 0 ? 10 : 9, {{"", std::to_string(totalScore), std::to_string(totalTeamwork),
											   std::to_string(totalKills), std::to_string(totalDeaths), ""}});
	}
}

// Map markers that pick squad spawns (control points use their ids).
constexpr int kMarkerLeader = 100000;
constexpr int kMarkerBeacon = 100001;

// The map: the minimap while playing, the big map with the spawn choices
// while dead (the spawn screen). Markers: control points by owner (with
// the spawn icons on the spawn screen, clickable), the team's soldiers,
// and the player's heading arrow.
// Where the commander's zoom buttons put the commander's view (0x007d8e00:
// the asset's position); the commander screen's map centres on it.
std::optional<std::pair<float, float>> g_commanderView;
// The demo being played (its speed, fov and camera), null otherwise.
std::shared_ptr<dice::hfe::host::DemoPlayback> g_demo;
// The modifiers as of the last input (the commander's squad list clicks).
bool g_ctrlHeld = false, g_shiftHeld = false;
// The team's overhead camera (MultiPlayerOverheadCamera: fOV, height), the
// commander screen's view at its map zoom 2 (render::OverheadView).
float g_overheadFov = 0.3f, g_overheadHeight = 260.0f;
// The map's right-click menu open (the HUD manager's menu states: 0x14
// MapMenuShow, 0x15 SquadLeaderMenuShow, 0x16 CommanderMenuShow; 0 none).
int g_mapMenu = 0;
// BF2142_INPUT_TRACE: the input and HUD traces, read once at startup.
const bool g_inputTrace = std::getenv("BF2142_INPUT_TRACE") != nullptr;
const bool g_predictionTrace = std::getenv("BF2142_PREDICTION_TRACE") != nullptr;
// The weapon, item selection and vehicle parts of the HUD
// (HudMenusVehicles.h) and the sound the weapon HUD starts (its overheat).
dice::hfe::menu::WeaponHud g_weaponHud;
dice::hfe::menu::AbilityBar g_abilityBar;
int g_receivedSounds = 0; // menu::receivedSounds for the local player
dice::hfe::menu::ItemSelection g_itemSelection;
dice::hfe::menu::StrategicObjects g_strategicObjects;
dice::hfe::menu::VehicleHud g_vehicleHud;
std::function<void(const std::string&)> g_hudSound;
int g_inHandSlot = -1;
// A joined game's weapon key pressed this frame (0 none) and held.
int g_remoteItemKey = 0;
// The local position key pressed this frame (1-based, 0 none) and held.
int g_positionKey = 0;
bool g_positionKeyHeld = false;
bool g_positionKeyFiring = false; // the fire button down with the press
// The tactical rose opened by the commander or a squad's player
// (0x00754290 → the squad panel's +0x1e4, SELECTED_ALL_SQUADS).
bool g_allSquads = false;
bool g_remoteItemHeld = false;
// A weapon key pressed on foot (0 none), until the weapon in hand changes
// to it: the key's pick (0x004d2a50 -> 0x0079c190) opens the list.
int g_footItemKey = 0;
// The HUD's input pass over the item list (0x00755d50, ItemListInput),
// which the input handlers run on the frame's input before the soldier
// gets it; updateHud keeps what it needs.
dice::hfe::menu::ItemListInput g_itemList;
bool g_weaponZoomed = false;
// The wheel's steps (PINextItem +1, PIPrevItem -1) since the HUD last took
// them: a joined game's airburst range (updateHud).
int g_burstWheel = 0;
// The seat camera's view mode (game::camera::Mode; 1 Inside on foot): the
// runtime VehicleHud's camera test (0x00657660).
int g_cameraMode = 1;
// The HUD's weapon flag (+0x334: 1 from the HUD's constructor 0x007a24c0,
// the soldier's slot 0xa4 taken on foot by 0x007a0f80, kept in a seat):
// menu::soldierWeaponFlag.
bool g_hudWeaponFlag = true;
#if BF2142_HAS_RENDERER
void itemListInput(ViewerOptions::PlayerInput& in)
{
	const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
	const std::string sound = g_itemList.apply(g_itemSelection, in.fire, in.item, in.itemStep, now);
	g_burstWheel += in.itemStep;
	if (!sound.empty() && g_hudSound) {
		g_hudSound(sound);
	}
}
#endif
float g_hudTime = -1;
// What the HUD shows now (HudWorld.h): the local round's, and a joined
// game's while one runs (the console's HUD methods ask it).
host::HudWorld* g_hudWorld = nullptr;
host::RemoteHudWorld* g_remoteHud = nullptr;
// The profile's auto reload (GeneralSettings.setAutoReload, GameWorld::autoReload).
bool g_autoReload = true;

// A joined client's auto reload: the player's input (0x00594280) runs
// where the input is gathered and its c_PIReload goes to the server with
// the rest. The weapon in hand by our own state (PlayerOwnState's active
// group: its rounds and magazines) empty, with a magazine to take, and
// without ammo.autoReload (the ammo's slot 0x94, 0x005f37f0). The server
// takes a press as it comes down (and refuses one while the weapon is
// drawn or busy), so the press is let go one tick in 15 to come again, and
// isn't made while the trigger is held (a busyUntilButtonRelease
// launcher keeps its wire till then).
bool joinedAutoReload(bool fireHeld, int tick)
{
	if (!g_remoteHud || !g_autoReload || fireHeld || tick % 15 == 0) {
		return false;
	}
	const host::HudWorld::Weapon w = g_remoteHud->heldWeapon();
	if (!w.weapon || w.rounds != 0 || w.mags <= 0) {
		return false;
	}
	const auto setting = [&w](const char* name, int fallback) {
		const auto it = w.weapon->settings().find(name);
		return it == w.weapon->settings().end() ? fallback : std::atoi(it->second.c_str());
	};
	return setting("ammo.magSize", 30) > 0 && setting("ammo.autoReload", 0) == 0;
}
// A joined game's soldier deviation now (the client's own weapon feel,
// -1 none), for the crosshair.
float g_remoteDeviation = -1;
// The name tags' icons (Menu/Nametag/nametags.con).
nametags::IconRegistry g_tagIcons;
// The name tags of the game running now (the radio calls reach them).
nametags::Nametags* g_nametags = nullptr;
// The map's radio call markers (HudMenusVehicles.h MapCalls): the calls
// heard since the last draw (the caller, the code), and the markers'
// clock (the round's time).
dice::hfe::menu::MapCalls g_mapCalls;
dice::hfe::menu::MapPointSpots g_mapPointSpots;
std::vector<std::pair<int, int>> g_mapCallsHeard;
float g_mapCallsTime = -1;
// The radio lines' map flashes (menu::radioFlashOn): the speaker, the seconds left.
std::map<int, float> g_mapRadioFlashes;
// A radio call heard (0x33..0x37): the caller's name tag (0x100f19c0) and
// the map's marker (0x007918d0); `local` the local player's own.
void heardCall(int caller, int code, bool local)
{
	if (g_nametags) {
		g_nametags->radioCall(caller, code, local);
	}
	g_mapCallsHeard.push_back({caller, code});
}
// A call's radio line (0x0042d220's switch): its voice and target channel.
struct CallVoice {
	int channel;
	const char* voice;
};
const CallVoice* callVoice(int code)
{
	static const CallVoice voices[] = {{6, "medic"}, {1, "need_ammo"}, {1, "need_repair"},
		{0xf, "revive"} /* TCLocalRevive */, {0x10, "revive"} /* TCAutoLocalRevive */};
	return code >= 0x33 && code <= 0x37 ? &voices[code - 0x33] : nullptr;
}
// The local player's call (set with the radio's console methods).
std::function<void(int code)> g_sayCall = [](int) {};
// The revive calls of soldiers that are down (HudMenusComm.h ReviveCalls).
dice::hfe::menu::ReviveCalls g_reviveCalls;
// A kit's answers to the calls (the kit's slot 0x38 bytes) by its kitType.
dice::hfe::menu::MapCalls::Kit mapCallKit(game::GameWorld& round, uint32_t kit)
{
	const world::Object* object = kit ? round.objects().find(kit) : nullptr;
	const world::ObjectTemplate* t = object ? object->objectTemplate() : nullptr;
	const auto type = t ? t->settings().find("kitType") : decltype(t->settings().end()) {};
	const nametags::Abilities a = nametags::kitAbilities(t && type != t->settings().end() ? type->second : std::string());
	return {a.heal, a.repair, a.ammo};
}
// The big map (the HUD's menu state 2, MapShow at full size): c_GIMapSize
// toggles it while alive (0x00754290 → 0x0074fd90(2)).
bool g_bigMap = false;
float g_pointerX = 0, g_pointerY = 0; // the last HUD pointer position (800 x 600)
bool g_pointerWarp = false; // the system cursor still has to be put on g_pointerX/Y
// Enter opens deployment without killing the soldier; Redeploy is explicit.
bool g_deploymentOpen = false;
bool g_initialDeploymentPending = false;
// Dead: Enter hid the spawn screen; the respawn timer runs on (0x00754d74, 0x004bfe40).
bool g_spawnScreenHidden = false;
// --director: the HUD shown (H toggles it; hidden for clean footage).
bool g_directorHud = false;
// enhanced.followFirstPerson (not retail; PlayerCamera::setSubject): the
// view is a followed player's own first person this tick (the director's
// first-person shot of a bot, a demo's followed player with
// --demo-first-person), drawn by the follow camera; `player` is his id.
// g_followHud (J, --follow-hud) shows his HUD then, even while the
// director's HUD is hidden: footage with or without it.
struct FollowView {
	bool active = false;
	int player = -1;
};
FollowView g_follow;
bool g_followHud = false;
// The gui index the vehicle HUD shows (the HUD manager's +0xa0; 0 on foot),
// which the seat's post-processing asks with (0x007a0080).
int g_guiIndex = 0;
const dice::hfe::world::ObjectTemplate* g_guiSecondWeapon = nullptr; // the seat's second group's gun
// The commander screen's selected squads (CommanderMenu::selected), whose
// orders the commander's map draws.
const std::set<int>* g_commanderSquads = nullptr;
// The local round's overhead camera (the commander's, HudMenus.h): its
// point is g_commanderView's.
dice::hfe::menu::OverheadCamera g_overheadCamera;

// The template of the object a player controls in a vehicle (player slot
// 0x4c: the seat's PlayerControlObject, the vehicle itself for the
// driver); null on foot or when the vehicle isn't known here.
const world::ObjectTemplate* controlledTemplate(game::GameWorld& round, const game::GameWorld::PlayerInfo& player)
{
	const world::Object* vehicle = player.vehicle ? round.objects().find(player.vehicle) : nullptr;
	if (!vehicle || !vehicle->objectTemplate()) {
		return nullptr;
	}
	if (player.seat > 0) {
		const auto seats = round.vehicleSeats(player.vehicle);
		if (static_cast<size_t>(player.seat) < seats.size()) {
			if (const world::ObjectTemplate* seat = round.templates().find(seats[static_cast<size_t>(player.seat)].name)) {
				return seat;
			}
		}
	}
	return vehicle->objectTemplate();
}

// Whether a joined game shows its spawn screen: our player dead or down
// with the screen not hidden (DeploymentLifecycle.h). The control record
// goes on naming the soldier while he lies there (T4: ghost 897, kit 0,
// for the 8 s before the revive), so a control object alone doesn't say
// we are playing.
bool joinedSpawnScreenShown()
{
	game::GameWorld::PlayerInfo me;
	if (!g_remoteHud || !g_remoteHud->playerInfo(g_remoteHud->localPlayer(), me)) {
		return false;
	}
	return (!me.alive || me.manDown) && dice::main::deploymentScreenShown(me.alive, g_deploymentOpen, g_spawnScreenHidden);
}

void updateMap(hud::HudManager& hud, const host::HudWorld& world, game::GameWorld& round, const game::GameLogic& logic,
	bool commanderScreen, std::optional<float> viewHeading, uint32_t insideTitan)
{
	game::GameWorld::PlayerInfo me;
	const bool known = world.playerInfo(world.localPlayer(), me);
	const bool spawning = known && dice::main::deploymentScreenShown(me.alive, g_deploymentOpen, g_spawnScreenHidden);
	const bool big = spawning || commanderScreen || g_bigMap;
	const uint32_t minimapTitan = known && me.alive && !big ? insideTitan : 0;
	hud.setMapInsideTitan(minimapTitan != 0);
	hud.set("MapShow", known ? 1 : 0);
	hud.set("MapMinSize", big ? 0 : 1);
	hud.set("MapFullSize", big ? 1 : 0);
	hud.set("MapFullSizeAndSpawnShow", spawning ? 1 : 0);
	hud.set("MapMenuShow", g_mapMenu == 0x14 ? 1 : 0);
	hud.set("SquadLeaderMenuShow", g_mapMenu == 0x15 ? 1 : 0);
	hud.set("SpawnShow", spawning ? 1 : 0);
	hud.set("SuicideButtonShow", known && me.alive && g_deploymentOpen ? 1 : 0);
	std::vector<hud::HudManager::MapMarker> markers;
	if (!known) {
		hud.appendSatelliteContacts(markers, 0, round.roundTime(), {});
		return;
	}
	const auto folder = [&logic](int team) { return team == 0 ? std::string("Neutral") : logic.team(team).name; };
	std::vector<hud::HudManager::SatelliteTarget> satelliteTargets;
	const bool scanMap = me.commander && commanderScreen;
	const int enemyTeam = me.team == 1 ? 2 : 1;
	const auto scanEligible = [](const world::Object* object) {
		if (!object || object->destroyed()) {
			return false;
		}
		const world::ObjectTemplate* t = object->objectTemplate();
		return dice::hfe::menu::hudNumber(t, "vehicleHud.alwaysShowOnMinimap", 0) == 0
			&& dice::hfe::menu::hudNumber(t, "vehicleHud.canBeSpotted", 1) != 0;
	};
	const int legacyChosen = world.spawnChoice(me.id);
	const int localGroupChoice = round.spawnGroupChoice(me.id);
	const int chosen = world.joined() ? legacyChosen : localGroupChoice;
	const int localChosen = legacyChosen;
	const auto controlPoints = world.controlPointList();
	// The spawn icons are drawn over the vehicles, silos and teammates (0x00796379
	// after 0x00796143 and 0x0079629f), so they are collected and added below.
	std::vector<hud::HudManager::MapMarker> spawnMarkers;
	const bool assaultLines = round.gameMode().find("sl") != std::string::npos; // 0x00796148
	for (const auto& point : controlPoints) {
		// The flags only of the points with showOnMinimap (slot 0x44 in 0x0078bd00): the
		// Titan maps' silo and Titan points have none. Their spawn icons stay.
		if (point.showOnMinimap) {
			hud::HudManager::MapMarker flag {dice::hfe::main::mapControlPointIcon(point, folder(point.team), assaultLines),
				// 0x0077dc72 / 0x0077dd04 construct 32x32 on both maps.
				point.position.x, point.position.z, 32};
			flag.upright = true; // 0x0077c610 nets the map's turn out; the flag never sets an angle (+0x28)
			flag.label = point.name;
			markers.push_back(flag);
		}
	}
	// A local SpawnGroup is keyed by (control point, setGroup), and its marker
	// sits at the mean of its points. Mobile APC and Titan groups use the same
	// map path and their live group position.
	if (spawning && !world.joined()) {
		const auto groups = round.humanSpawnGroups(me.team, me.id);
		for (const main::SpawnGroupMarker& mapped : main::spawnGroupMarkers(groups, chosen)) {
			hud::HudManager::MapMarker spawn {std::string("Ingame/Minimap/Icons/")
					+ (mapped.selected ? "spawn_Selected" : "spawn_UnSelected")
					+ (mapped.active ? ".dds" : "Inactive.dds"),
				mapped.x, mapped.z, hud::HudManager::kSpawnMarkerSize};
			spawn.id = mapped.id;
			spawnMarkers.push_back(std::move(spawn));
		}
	}
	// A joined client receives every team's groups independently of the ghosts
	// for their carrying objects. Draw the networked position and submit the
	// compact group id directly, as the original spawn screen does.
	if (spawning && world.joined()) {
		const auto groups = world.spawnGroups();
		for (const main::SpawnGroupMarker& mapped : main::joinedSpawnGroupMarkers(groups, me.team, me.squad, chosen)) {
			hud::HudManager::MapMarker spawn {main::joinedSpawnGroupTexture(mapped),
				mapped.x, mapped.z, hud::HudManager::kSpawnMarkerSize};
			spawn.id = mapped.id;
			spawnMarkers.push_back(std::move(spawn));
		}
	}
	// The squad leader's beacon (the leader, to spawn on, is drawn with the team below).
	if (spawning && !world.joined() && me.squad != 0) {
		if (const world::Object* beacon = round.objects().find(round.squadBeacon(me.team, me.squad))) {
			const menu::SquadSpawnMarkerStyle style =
				menu::squadSpawnMarkerStyle(localChosen == game::GameWorld::kSpawnOnBeacon, true);
			hud::HudManager::MapMarker spawn {style.texture,
				beacon->position().x, beacon->position().z, hud::HudManager::kSpawnMarkerSize};
			spawn.id = kMarkerBeacon;
			spawnMarkers.push_back(spawn);
		}
	}
	// The local squad's leader is its own spawn group, separate from any APC
	// marker at the same position. Joined games keep their network group path.
	if (spawning && !world.joined() && me.squad != 0) {
		for (const auto& player : world.playerList()) {
			if (!player.alive || player.team != me.team || player.squad != me.squad || !player.squadLeader || player.id == me.id) {
				continue;
			}
			const bool selected = localChosen == game::GameWorld::kSpawnOnLeader;
			const bool active = round.squadLeaderSpawnActive(me.id);
			const menu::SquadSpawnMarkerStyle style = menu::squadSpawnMarkerStyle(selected, active);
			hud::HudManager::MapMarker spawn {style.texture, player.position.x,
				player.position.z, hud::HudManager::kSpawnMarkerSize};
			spawn.id = kMarkerLeader;
			spawnMarkers.push_back(spawn);
			break;
		}
	}
	// A player as a teammate on the map (menu::mateMarker), for the soldiers and the vehicles' riders.
	const auto mateInput = [&me](const game::GameWorld::PlayerInfo& player) {
		dice::hfe::menu::MateInput in;
		in.commander = player.commander;
		in.squadLeader = player.squadLeader;
		in.squad = player.squad;
		in.localSquad = me.squad;
		in.sharesVehicle = me.alive && me.vehicle != 0 && player.vehicle == me.vehicle;
		in.onFoot = player.vehicle == 0 || player.ladder != 0;
		in.yaw = player.yaw;
		return in;
	};
	// A teammate talking on the voice gets the same 12 s marker as a radio line, not restarted while
	// it lasts (0x00793364 / 0x00794a60: not the local player, not muted; 0x00790d60).
	const auto radioFlash = [&hud, &me](int player) {
		if (g_mapVoiceTalking && player != me.id && g_mapVoiceTalking(player)) {
			g_mapRadioFlashes.emplace(player, 12.0f);
		}
		const auto flash = g_mapRadioFlashes.find(player);
		return flash != g_mapRadioFlashes.end() && dice::hfe::menu::radioFlashOn(flash->second, hud.clock());
	};
	constexpr float kRadioFlashColor[4] = {1, 1, 0, 1}; // 0x00a0bf80
	// The local player's icons go over his view cone (see below).
	std::vector<hud::HudManager::MapMarker> localPlayerMarkers;
	// The vehicles (Bf2MenuMapNode 0x00793b60; see HudMenusVehicles.h): by
	// their relation to the player, filtered by Minimap.setPaintVehicle's
	// vehicleType bits, tinted by the table 0x00b3be30 (no team
	// white, a team 0.7 grey), turned by the vehicle.
	for (const auto& vehicle : world.vehicleList()) {
		const world::Object* object = round.objects().find(vehicle.object);
		if (!object || !object->objectTemplate()) {
			continue;
		}
		const world::ObjectTemplate& t = *object->objectTemplate();
		const dice::hfe::menu::MapIcons& icons = dice::hfe::menu::mapIcons(t);
		if (icons.info != 0 || !hud.paintsVehicle(icons.vehicleType)) {
			continue; // the reload icons (the silos) are drawn below
		}
		// zoomOnMinimap (the Titans): not on the map at zoom 2 while the
		// player's overhead view shows the Titan itself (0x0079429c).
		if (dice::hfe::menu::hiddenOnZoomedMap(icons, commanderScreen ? hud.commanderMapZoom() : hud.mapZoom(),
				commanderScreen && hud.commanderMapZoom() == 2)) {
			continue;
		}
		// 0x00781680's player: of the players in the seats of the vehicle's own PlayerControlObject
		// (0x0042b2f0, its slot 0x64 list), the local player, else one of them. A seat of a
		// PlayerControlObject under it (a Titan's gun hubs, a tank's cupola) has its own list, so
		// its gunner is no rider: the Titan stays the team's blue, squad or not.
		const auto seats = round.vehicleSeats(vehicle.object);
		const auto rootSeat = [&](const game::GameWorld::PlayerInfo& who) {
			if (who.seat < 0 || static_cast<size_t>(who.seat) >= seats.size()) {
				return true; // the seat unknown (a joined game's): as before
			}
			const std::string& a = seats[static_cast<size_t>(who.seat)].name;
			const std::string& b = t.name();
			return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
				return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
			});
		};
		game::GameWorld::PlayerInfo rider;
		bool occupied = false;
		for (const int occupant : world.vehicleOccupants(vehicle.object)) {
			game::GameWorld::PlayerInfo who;
			if (occupant >= 0 && world.playerInfo(occupant, who) && rootSeat(who)) {
				if (!occupied || who.id == me.id) {
					rider = who;
				}
				occupied = true;
			}
		}
		const bool mine = me.alive && me.vehicle == vehicle.object && rootSeat(me);
		if (mine) {
			rider = me;
		}
		// The rider's radio or voice marker (0x007841e0 by his soldier); never the local
		// player's own vehicle (0x00794a29, relation 0x25).
		const bool flashing = occupied && !mine && radioFlash(rider.id);
		const int occupantTeam = rider.team;
		const auto relation = dice::hfe::menu::vehicleRelation(occupied, mine, occupantTeam, object->team(), me.team);
		if (scanMap && (occupied ? occupantTeam : object->team()) == enemyTeam && scanEligible(object)) {
			satelliteTargets.push_back({vehicle.object, vehicle.position.x, vehicle.position.z});
		}
		dice::hfe::menu::VehicleMarker look;
		// miniMapIconInside (0x0077dd70: slot 0x50 with Renderer slot 0x30,
		// the camera inside a Titan): every vehicle that has one while the
		// camera is inside any Titan, on any map; whose vehicle it is plays
		// no part.
		const bool inside = insideTitan != 0;
		if (!dice::hfe::menu::vehicleMarker(t, relation, inside, false, look)) {
			continue;
		}
		dice::hfe::menu::MateInput riderIn = mateInput(rider);
		auto color = dice::hfe::menu::vehicleMapColor(relation, occupied || mine ? &riderIn : nullptr);
		if (flashing) {
			std::copy(kRadioFlashColor, kRadioFlashColor + 4, color.begin());
		}
		// vehicleHud.usePlayerIcon (the stationary AA; 0x00794e53 -> 0x00794f9e): its rider's own
		// icon (slot 0x138, 0x0077d9f0) at his soldier, and his heading arrow when he has one,
		// turned by his camera (player slot 0x1b4(0)); the vehicle's icon not at all, an empty one
		// (0x00794fa5) nothing.
		if (look.asPlayer) {
			const bool local = rider.id == me.id;
			// Out already (0x007817f3: a landed pod keeps its seat for 0.1 s), or under his call's marker (0x00794e3e):
			// drawn with the soldiers below.
			if (!(occupied || mine) || !rider.alive || rider.vehicle != vehicle.object
				|| (!local && !g_mapCalls.icon(rider.id).empty())) {
				continue;
			}
			// His camera (player slot 0x1b4(0)) turns with the vehicle and his seat's yaw bundle, if it has one.
			float seatTurn = 0;
			world.seatYaw(vehicle.object, rider.seat, seatTurn);
			riderIn.yaw = local ? viewHeading.value_or(me.yaw) : vehicle.yaw + seatTurn;
			const dice::hfe::menu::MateMarker seated = dice::hfe::menu::mateMarker(riderIn);
			auto& list = local ? localPlayerMarkers : markers;
			if (seated.arrow) {
				hud::HudManager::MapMarker arrow {seated.arrowTexture, rider.position.x, rider.position.z, seated.arrowSize,
					seated.arrowYaw};
				arrow.color[0] = arrow.color[1] = arrow.color[2] = 0;
				arrow.clamp = true;
				arrow.iconAlpha = seated.iconAlpha;
				list.push_back(arrow);
			}
			hud::HudManager::MapMarker icon {seated.texture, rider.position.x, rider.position.z, seated.size, seated.yaw};
			std::copy(color.begin(), color.end(), icon.color);
			icon.clamp = true;
			icon.iconAlpha = seated.iconAlpha;
			icon.upright = seated.arrow;
			list.push_back(icon);
			continue;
		}
		// vehicleHud.useVehicleCameraRotation (0x00794f03): turned by its
		// camera's yaw bundle, a seat's look, instead of its body.
		float iconYaw = vehicle.yaw;
		if (const std::string bundle = dice::hfe::menu::cameraRotationBundle(t, round.templates()); !bundle.empty()
			&& !std::isnan(vehicle.cameraYaw)) {
			iconYaw = vehicle.cameraYaw; // a sentry drone's gun (GameWorld::mapObjects)
		} else if (!bundle.empty()) {
			for (size_t i = 0; i < seats.size(); ++i) {
				float turn = 0;
				if (seats[i].yawBundle == bundle && round.seatYaw(vehicle.object, static_cast<int>(i), turn)) {
					iconYaw += turn;
					break;
				}
			}
		}
		hud::HudManager::MapMarker icon {look.texture, vehicle.position.x, vehicle.position.z, look.width, iconYaw};
		icon.height = look.height;
		icon.offsetX = look.offsetX;
		icon.offsetY = look.offsetY;
		icon.zoomWithMap = icons.zoomOnMinimap;
		std::copy(color.begin(), color.end(), icon.color);
		markers.push_back(icon);
	}
	// The Titan silos (miniMapInfo "all"; HudMenusVehicles.h MapIcons): the
	// background (0x0077df60) under the reload ring wiped over the time
	// still to go (0x0077dee0, 0x0078a990), in the vehicles' tint.
	const auto silos = round.missileSilos();
	for (size_t i = 0; i < silos.size(); ++i) {
		const game::GameWorld::SiloInfo& silo = silos[i];
		const world::Object* object = round.objects().find(silo.object);
		if (!object || !object->objectTemplate()) {
			continue;
		}
		const dice::hfe::menu::MapIcons& icons = dice::hfe::menu::mapIcons(*object->objectTemplate());
		const auto relation = dice::hfe::menu::vehicleRelation(false, false, 0, silo.team, me.team);
		if (icons.info == 0 || !hud.paintsVehicle(icons.vehicleType)
			|| (relation == dice::hfe::menu::MapRelation::Enemy && !icons.showOnEnemy && !icons.always)) {
			continue;
		}
		const int frame = silo.number; // the numbered frames _01.._05 (0x006574d0)
		// Both layers take the vehicles' tint by relation (the switch of 0x00793b60 on
		// 0x00781680's relation): blue friendly, red enemy, white neutral. The table
		// 0x00b3be30 is the teammates' (0x00792ab4), not the vehicles'.
		const auto tint = dice::hfe::menu::mapRelationColor(relation);
		const auto layer = [&](const std::string& texture, float sweep) {
			hud::HudManager::MapMarker m {dice::hfe::menu::iconFrame(texture, frame), silo.position.x, silo.position.z,
				icons.size[0]};
			m.height = icons.size[1];
			m.sweep = sweep;
			m.upright = true;
			std::copy(tint.begin(), tint.end(), m.color);
			markers.push_back(m);
		};
		if (icons.info == 2 && !icons.background.empty()) {
			layer(icons.background, -1);
		}
		const float sweep = dice::hfe::menu::reloadSweep(silo.reloadLeft, silo.reloadTime, relation);
		if (!icons.reload.empty() && sweep > 0) {
			layer(icons.reload, sweep);
		}
	}
	// The radio calls heard since the last draw (0x007918d0 case
	// 0x33..0x37), the markers' time (0x007840c0), then the local
	// player's own call's helpers among the teammates drawn (0x00792980).
	{
		const float now = round.roundTime();
		g_mapPointSpots.tick(g_mapCallsTime < 0 || now < g_mapCallsTime ? 0.0f : now - g_mapCallsTime);
		g_mapCalls.tick(g_mapCallsTime < 0 || now < g_mapCallsTime ? 0.0f : now - g_mapCallsTime);
		for (auto flash = g_mapRadioFlashes.begin(); flash != g_mapRadioFlashes.end();) {
			flash->second -= g_mapCallsTime < 0 || now < g_mapCallsTime ? 0.0f : now - g_mapCallsTime;
			flash = flash->second > 0 ? std::next(flash) : g_mapRadioFlashes.erase(flash);
		}
		g_mapCallsTime = now;
		const dice::hfe::menu::MapCalls::Kit myKit = mapCallKit(round, me.kit);
		for (const auto& [caller, code] : g_mapCallsHeard) {
			game::GameWorld::PlayerInfo from;
			if (world.playerInfo(caller, from)) {
				g_mapCalls.call(caller, from.team, code, me.id, me.team, myKit);
			}
		}
		g_mapCallsHeard.clear();
	}
	std::vector<dice::hfe::menu::MapCalls::Mate> drawnMates;
	std::vector<hud::HudManager::MapMarker> callMarkers;
	// One list for the frame: the order lines point into it (from), so it outlives their loop.
	const std::vector<game::GameWorld::PlayerInfo> players = world.playerList();
	for (const auto& player : players) {
		if (!player.alive || player.team != me.team || player.id == me.id) {
			continue;
		}
		drawnMates.push_back({player.id, mapCallKit(round, player.kit)});
	}
	g_mapCalls.place(drawnMates);
	// The teammates (0x00792980; menu::mateMarker): the need disc, the
	// arrow and the icon, kept on the map; one with a call's marker over
	// the rest (0x007841e0, 0x007829c0).
	const dice::hfe::menu::MapCalls::Kit localKit = mapCallKit(round, me.kit);
	for (const auto& player : players) {
		if (!player.alive || player.team != me.team) {
			continue;
		}
		const bool local = player.id == me.id;
		dice::hfe::menu::MateInput in = mateInput(player);
		if (!local) {
			in.call = g_mapCalls.icon(player.id);
		}
		if (!local && (localKit.heal || localKit.ammo)) {
			int magazines = -1, nrOfMags = -1, magSize = -1;
			for (const game::GameWorld::WeaponAmmo& ammo : round.weaponAmmo(player.id)) {
				if (ammo.inHand) {
					magazines = ammo.magsLeft + 1;
					nrOfMags = ammo.magazines;
					magSize = ammo.magSize;
				}
			}
			const float dx = player.position.x - me.position.x, dy = player.position.y - me.position.y,
						dz = player.position.z - me.position.z;
			in.need = dice::hfe::menu::mateNeed(localKit.heal, localKit.ammo, std::sqrt(dx * dx + dy * dy + dz * dz),
				player.soldier ? world.objectHealth(player.soldier) : -1, magazines, nrOfMags, magSize);
		}
		const dice::hfe::menu::MateMarker look = dice::hfe::menu::mateMarker(in);
		// 0x0078c250 (from 0x00791380, a teammate's soldier or vehicle but not our own): a 30 x 30
		// mini_Squad_request in the state's colour (1: DAT_00a0c060, amber) under a squad leader whose
		// squad asks for orders (the map node's state 1, 2/0x19), blinking half a second in each
		// (+0xac0 0.5, +0xac4 1.0; 0x0078f680).
		if (!local && player.squadLeader && player.squad > 0 && std::fmod(hud.clock(), 1.0f) <= 0.5f
			&& world.squadOrderState(me.team, player.squad) == 1) {
			hud::HudManager::MapMarker request {"Ingame/Player/Icons/Minimap/mini_Squad_request.tga", player.position.x,
				player.position.z, 30};
			request.color[0] = 1;
			request.color[1] = 0.792157f;
			request.color[2] = 0.043137f;
			markers.push_back(request);
		}
		if (!look.drawn) {
			continue; // seated: the vehicle's icon stands for him
		}
		auto& list = local ? localPlayerMarkers : (in.call.empty() ? markers : callMarkers);
		if (look.disc) {
			hud::HudManager::MapMarker disc {"Ingame/Player/Icons/Minimap/mini_Health.tga", player.position.x, player.position.z, 16};
			std::copy(look.discColor, look.discColor + 4, disc.color);
			disc.clamp = true;
			disc.iconAlpha = look.iconAlpha;
			list.push_back(disc);
		}
		if (look.arrow) {
			hud::HudManager::MapMarker arrow {look.arrowTexture, player.position.x, player.position.z, look.arrowSize, look.arrowYaw};
			arrow.color[0] = arrow.color[1] = arrow.color[2] = 0; // 0x00792b0d: (0, 0, 0)
			arrow.clamp = true; // at the icon's point, which is kept on the map
			arrow.iconAlpha = look.iconAlpha;
			arrow.upright = !in.call.empty(); // a call's arrow has no turn (mateMarker)
			list.push_back(arrow);
		}
		hud::HudManager::MapMarker mate {look.texture, player.position.x, player.position.z, look.size, look.yaw};
		std::copy(look.color, look.color + 4, mate.color);
		if (in.call.empty() && radioFlash(player.id)) {
			std::copy(kRadioFlashColor, kRadioFlashColor + 4, mate.color);
		}
		mate.clamp = true;
		mate.iconAlpha = look.iconAlpha;
		mate.upright = look.arrow || !in.call.empty(); // the heading is on the arrow, or there is none
		list.push_back(mate);
	}
	// The commander screen's mini-map tab (HudManager::drawMiniMap): the
	// team's players as dots coloured by 0x007e7580 (the local player's
	// squad (0.4, 1, 0), its leader white, the team (0.254, 0.552, 0.89)),
	// the local player's mark the commander map's zoom square.
	std::vector<hud::HudManager::MiniMapDot> dots;
	for (const auto& player : players) {
		// The player pass (0x00792980) scans enemy infantry on foot.
		if (scanMap && player.alive && !player.manDown && !player.vehicle && player.team == enemyTeam
			&& scanEligible(round.objects().find(player.soldier))) {
			satelliteTargets.push_back({player.soldier, player.position.x, player.position.z});
		}
		if (!player.alive || player.team != me.team || player.id == me.id) {
			continue;
		}
		hud::HudManager::MiniMapDot dot;
		dot.x = player.position.x;
		dot.z = player.position.z;
		dot.squad = me.squad != 0 && player.squad == me.squad;
		const float squad[4] = {0.4f, 1, 0, 1}, team[4] = {0.254f, 0.552f, 0.89f, 1}, white[4] = {1, 1, 1, 1};
		const float* color = !dot.squad ? team : player.squadLeader ? white : squad;
		std::copy(color, color + 4, dot.color);
		dots.push_back(dot);
	}
	hud.setMiniMapDots(std::move(dots), commanderScreen);
	dice::hfe::main::appendCommanderMapMarkers(markers, round, me.team);
	// The squad's leader order and commander order, each by its kind
	// (menu::orderMapIcon: 0x00779e50 / 0x0077a1a0 → 0x00791090 →
	// 0x0078b110); the commander's map (player slot 0x128) those of the
	// squads selected in his screen (DAT_00b2d148 slot 0x2c4, slot 0x34).
	std::vector<int> orderSquads;
	const int commander = g_remoteHud ? g_remoteHud->commander(me.team) : round.commander(me.team);
	if (known && commander == me.id) {
		if (g_commanderSquads) {
			orderSquads.assign(g_commanderSquads->begin(), g_commanderSquads->end());
		}
	} else if (me.squad) {
		orderSquads.push_back(me.squad);
	}
	std::vector<hud::HudManager::MapMarker> orderLines;
	for (const int squad : orderSquads) {
		// The line's start (0x00779cc0): a commander's selected squad's leader, else our own soldier, or his squad's leader
		// while we have none; no soldier, no line.
		const game::GameWorld::PlayerInfo* from = nullptr;
		const bool asCommander = known && commander == me.id;
		if (!asCommander && me.alive) {
			from = &me;
		} else {
			for (const auto& player : players) {
				if (player.alive && player.team == me.team && player.squad == squad && player.squadLeader) {
					from = &player;
				}
			}
		}
		for (const bool fromCommander : {false, true}) {
			game::GameWorld::SquadOrder order;
			if (world.squadOrder(me.team, squad, fromCommander, order)) {
				if (auto marker = dice::hfe::main::mapOrderMarker(static_cast<int>(order.type), fromCommander, order.position.x, order.position.z)) {
					markers.push_back(*marker);
					if (from) {
						if (auto line = dice::hfe::main::mapOrderLine(static_cast<int>(order.type), order.accepted, from->position.x, from->position.z,
								order.position.x, order.position.z)) {
							orderLines.push_back(*line);
						}
					}
				}
			}
		}
	}
	// The line goes on layer 8, under the pins and icons (0x00791090 -> 0x0078a110).
	markers.insert(markers.begin(), orderLines.begin(), orderLines.end());
	// Sat Track is a private map contact, separate from the team's spot list.
	if (hud.appendSatelliteContacts(markers, me.commander ? me.team : 0, round.roundTime(), satelliteTargets)) {
		if (g_hudSound) {
			g_hudSound("HUD_Satellite_target");
		}
		if (g_inputTrace) {
			std::printf("hud-satellite contact t=%.2f\n", round.roundTime());
		}
	}
	std::vector<int> revealed = world.revealedPlayers(me.team);
	// The radar rings of the team's sonars, radar grenades and recon
	// drones (GameWorld::radarSources; 0x0078f060: icon_uav_circle, a full
	// ring turned by the sweep with radialRadar, else one growing to the
	// radius over the sweep's turn and fading as 1 - sweep / 2 pi), and
	// the enemies the rings pass (radarContacts) with the reported ones.
	{
		const float sweep = round.radarSweep();
		for (const game::GameWorld::RadarSource& source : round.radarSources(me.team)) {
			hud::HudManager::MapMarker ring {"Ingame/Minimap/icon_uav_circle.tga", source.position.x, source.position.z, 1};
			if (source.radial) {
				ring.worldSize = 2 * source.radius;
				ring.yaw = sweep * 57.29578f;
			} else {
				ring.worldSize = std::max(2 * source.radius * sweep / 6.2831853f, 0.01f);
				ring.color[3] = 1 - sweep / 6.2831853f;
			}
			markers.push_back(ring);
		}
	}
	for (const game::GameWorld::RadarContact& contact : round.radarContacts(me.team)) {
		if (contact.player >= 0 && std::find(revealed.begin(), revealed.end(), contact.player) == revealed.end()) {
			revealed.push_back(contact.player);
		}
	}
	// The squad radar's enemies (their kits' spotted icons, a decoy's place
	// for one on foot near it) and the vehicles the reports spotted, in red
	// (menu::radarMarkers).
	for (const dice::hfe::menu::RadarMarker& m : dice::hfe::menu::radarMarkers(world, round, revealed)) {
		hud::HudManager::MapMarker spotted {m.texture, m.x, m.z, m.size, m.yaw};
		spotted.color[1] = 0.3f;
		spotted.color[2] = 0.3f;
		markers.push_back(spotted);
	}
	for (const auto& point : g_mapPointSpots.markers()) {
		hud::HudManager::MapMarker marker {point.texture, point.x, point.z, 16};
		marker.upright = true;
		// Retail's positional-report tint (DAT_00b3c270, 0x008f2c50).
		marker.color[0] = 0.87f;
		marker.color[1] = marker.color[2] = 0.094f;
		markers.push_back(marker);
	}
	markers.insert(markers.end(), callMarkers.begin(), callMarkers.end());
	for (hud::HudManager::MapMarker& spawn : spawnMarkers) {
		spawn.upright = true;
	}
	markers.insert(markers.end(), spawnMarkers.begin(), spawnMarkers.end());
	hud.setMapInVehicle(me.alive && me.vehicle != 0);
	if (me.alive) {
		// Retail's local view layer (0x0078e510), following the active camera.
		markers.push_back(dice::hfe::menu::localViewMapMarker(me, viewHeading.value_or(me.yaw)));
		// The soldier icon stays legible over the cone at their shared point.
		markers.insert(markers.end(), localPlayerMarkers.begin(), localPlayerMarkers.end());
		hud.setMapFocus(me.position.x, me.position.z);
	}
	if (commanderScreen && g_commanderView) {
		hud.setMapFocus(g_commanderView->first, g_commanderView->second);
	}
	// The overhead view over the commander's point (else his own), its
	// ground width 2 tan(fov / 2) height (0x0077c4b0).
	const bool overhead = commanderScreen && hud.commanderMapZoom() == 2;
	float viewX = g_commanderView ? g_commanderView->first : me.position.x;
	float viewZ = g_commanderView ? g_commanderView->second : me.position.z;
	// Joined: the team's overhead camera where the server put it (its
	// ghost, moved by our CommanderCam), as 0x00779680 takes it.
	if (overhead && world.joined()) {
		world.overheadCamera(me.team, viewX, viewZ);
	}
	hud.setOverhead(overhead, viewX, viewZ, 2 * std::tan(g_overheadFov / 2) * g_overheadHeight);
	hud.set("MinimapZoomDisplay", static_cast<float>(commanderScreen ? hud.commanderMapZoom() : hud.mapZoom()));
	hud.setMapMarkers(std::move(markers));
}

// The commander's tools on the HUD (HudElementsCommander*.con): whether
// the screen shows, which tools have their asset, its armour, and the
// recharge bars.
void updateCommander(hud::HudManager& hud, const host::HudWorld& world, const game::GameWorld& round, bool screen)
{
	game::GameWorld::PlayerInfo me;
	const bool commander = world.playerInfo(world.localPlayer(), me) && me.commander;
	// (CommanderInterfaceShow is the commander's tactical rose, menu state
	// 9: the comm roses show it.)
	hud.set("CommanderShow", commander && screen ? 1 : 0);
	// The right-click menu (state 0x16), not the screen.
	hud.set("CommanderMenuShow", commander && screen && g_mapMenu == 0x16 ? 1 : 0);
	if (!commander) {
		hud.setSatelliteSweep(std::nullopt);
		return;
	}
	using Ability = game::GameWorld::CommanderAbility;
	struct Tool {
		Ability ability;
		const char* name;      // CommanderNo<name>Show, <name>Armor
		const char* reloading; // <reloading>Reloading, <reloading>TimeUntilReloaded, <reloading>ShowFullStatus
	};
	for (const Tool& tool : {Tool {Ability::OrbitalStrike, "OrbitalStrike", "OrbitalStrike"},
			 Tool {Ability::Artillery, "Artillery", "Artillery"}, Tool {Ability::Uav, "UAV", "MinimapUAV"},
			 Tool {Ability::Satellite, "Satellite", "MinimapSatellite"}, Tool {Ability::Supplies, "Supply", "Supply"}}) {
		const auto state = round.commanderInterfaceState(me.team, tool.ability);
		if (tool.ability == Ability::Satellite) {
			hud.setSatelliteSweep(state.satelliteSweep);
		}
		hud.set(std::string("CommanderNo") + tool.name + "Show", state.available ? 0 : 1);
		hud.set(std::string(tool.name) + "Armor", state.armor);
		hud.set(std::string(tool.reloading) + "Reloading", state.ready ? 0 : 1);
		hud.set(std::string(tool.reloading) + "TimeUntilReloaded", state.reloaded);
		hud.set(std::string(tool.reloading) + "ShowFullStatus", state.ready ? 1 : 0);
	}
}

// The spawn screen's kit buttons show the upgrades the player has for each
// kit (Kit%iAbilityIcon%iShow / PathString, seven a kit, the HUD manager's
// variables of 0x0044f1a0): the kit's unlocked ItemContainers' items with
// a weaponHud.specialAbilityIcon (unl_scope_zoom, unl_stabilizer, ...), in
// the kit's order.
void updateKitAbilities(hud::HudManager& hud, const game::GameWorld& round, const game::GameLogic& logic,
	const world::ObjectTemplateManager& templates)
{
	const int team = round.playerTeam() == 1 ? 1 : 2;
	const auto& kits = logic.team(team).kits;
	for (size_t kit = 0; kit < 5; ++kit) {
		std::vector<std::string> icons;
		const world::ObjectTemplate* kitTemplate = kit < kits.size() ? templates.find(kits[kit].name) : nullptr;
		for (size_t c = 0; kitTemplate && c < kitTemplate->children().size(); ++c) {
			const std::string& name = kitTemplate->children()[c].name;
			const world::ObjectTemplate* container = templates.find(name);
			if (!container) { // every unlock is owned
				continue;
			}
			for (const auto& item : container->children()) {
				const world::ObjectTemplate* itemTemplate = templates.find(item.name);
				const auto icon = itemTemplate ? itemTemplate->settings().find("weaponHud.specialAbilityIcon") : decltype(itemTemplate->settings().end()) {};
				if (itemTemplate && icon != itemTemplate->settings().end() && !icon->second.empty()
					&& std::find(icons.begin(), icons.end(), icon->second) == icons.end()) {
					icons.push_back(icon->second);
				}
			}
		}
		for (size_t i = 0; i < 7; ++i) {
			const std::string prefix = "Kit" + std::to_string(kit) + "AbilityIcon" + std::to_string(i);
			hud.set(prefix + "Show", i < icons.size() ? 1 : 0);
			hud.setString(prefix + "PathString", i < icons.size() ? icons[i] : std::string());
		}
	}
}

// The HUD's variables from the game it shows (HudWorld.h: the local round
// or a joined game's server; `round` the level's objects either way).
// The seat's second gun's block (0x007c2d50; see updateHud): its own
// WeaponHud, so neither block reads its template's fields again each frame.
dice::hfe::menu::WeaponHud g_secondaryWeaponHud;

void updateSecondaryWeapon(hud::HudManager& hud, const host::HudWorld& world, const world::Object* vehicle,
	bool commanderScreen, float dt)
{
	const host::HudWorld::Weapon second = vehicle && !commanderScreen ? world.seatGroupWeapon(1) : host::HudWorld::Weapon {};
	if (!second.weapon || (!second.gun && second.rounds < 0)) {
		hud.set("SecondaryAmmoShow", 0);
		return;
	}
	const game::FireArmSettings gun = second.gun ? second.gun->settings() : game::FireArmSettings::fromTemplate(*second.weapon);
	dice::hfe::menu::WeaponHudInput in;
	in.weapon = second.weapon;
	in.seconds = dt;
	in.magSize = gun.magSize;
	in.nrOfMags = gun.nrOfMags;
	in.rounds = second.rounds;
	in.mags = second.mags >= 0 ? second.mags : 0;
	in.magsKnown = second.gun || second.mags >= 0 || gun.nrOfMags < 0;
	if (const game::FireArm* arm = second.gun) {
		if (const float left = arm->reloadShareLeft(); left > 0) {
			in.reload = 1 - left; // 0x007c296f: 1 - the firearm's slot 0x9c
		}
		in.heat = gun.heatAddWhenFire > 0 ? arm->heat() : 0;
		in.overheated = arm->overheated();
	}
	const std::string sound = g_secondaryWeaponHud.update(hud, in, true);
	if (!sound.empty() && g_hudSound) {
		g_hudSound(sound);
	}
}

// The flares / active defence meter (0x007be490, see FlareHud), each frame
// whatever the commander screen. A joined game's seat has no firearm here:
// its meter stays at ready.
dice::hfe::menu::FlareHud g_flareHud;

void updateFlares(hud::HudManager& hud, const host::HudWorld& world, const world::Object* vehicle, float dt)
{
	dice::hfe::menu::FlareHudInput in;
	in.seconds = dt;
	const host::HudWorld::Weapon flare = vehicle ? world.seatGroupWeapon(2) : host::HudWorld::Weapon {};
	if (flare.weapon) {
		in.present = true;
		in.otherGuns = world.seatGroupWeapon(0).weapon || world.seatGroupWeapon(1).weapon;
		const game::FireArmSettings gun = flare.gun ? flare.gun->settings() : game::FireArmSettings::fromTemplate(*flare.weapon);
		in.interval = 60.0f / static_cast<float>(std::max(gun.roundsPerMinute, 1));
		if (flare.gun && flare.gun->reloading()) {
			in.reloading = true;
			in.reload = gun.reloadTime > 0 ? 1 - flare.gun->reloadLeft() / gun.reloadTime : 0;
		}
	}
	if (game::GameWorld::PlayerInfo me; world.playerInfo(world.localPlayer(), me)) {
		in.pressed = me.flareFiring;
	}
	g_flareHud.update(hud, in);
	if (g_inputTrace && in.present) {
		static int last = -1;
		const int now = static_cast<int>(hud.number("FlaresReloadTime") * 20) * 4 + static_cast<int>(hud.number("FlareUseShow")) * 2
			+ static_cast<int>(hud.number("FlaresReloadTimeShow"));
		if (now != last) {
			std::printf("hud-flare value=%.2f show=%d use=%d reloading=%d\n", hud.number("FlaresReloadTime"),
				static_cast<int>(hud.number("FlaresReloadTimeShow")), static_cast<int>(hud.number("FlareUseShow")), in.reloading ? 1 : 0);
			last = now;
		}
	}
}

void updateHud(hud::HudManager& hud, const host::HudWorld& world, game::GameWorld& round, const game::GameLogic& logic,
	bool scoreboard, bool commanderScreen, std::optional<float> viewHeading, uint32_t insideTitan,
	const nametags::Nametags::View* rangeView)
{
	updateCommander(hud, world, round, commanderScreen);
	updateMap(hud, world, round, logic, commanderScreen, viewHeading, insideTitan);
	updateTeams(hud, world, logic);
	dice::hfe::menu::showScoreboard(hud, scoreboard);
	if (scoreboard) {
		updateScoreboard(hud, world, round.objects());
	}
	const world::Object* soldier = world.soldier();
	const bool alive = soldier != nullptr;
	const world::Object* const playerVehicle = world.vehicle();
	const bool inVehicle = playerVehicle != nullptr;
	game::GameWorld::PlayerInfo seatedPlayer;
	const auto playerSeats = inVehicle ? round.vehicleSeats(playerVehicle->id()) : std::vector<game::GameWorld::SeatLayout> {};
	const bool kitSeat = inVehicle && world.playerInfo(world.localPlayer(), seatedPlayer) && seatedPlayer.seat >= 0
		&& static_cast<size_t>(seatedPlayer.seat) < playerSeats.size()
		&& round.passengerWeapon(playerSeats[static_cast<size_t>(seatedPlayer.seat)]);
	{
		const world::ObjectTemplate* t = inVehicle ? playerVehicle->objectTemplate() : nullptr;
		const auto category = t ? t->settings().find("vehicleCategory") : decltype(t->settings().end()) {};
		g_playerControlMap =
			input::ControlMaps::playerMapFor(inVehicle, t && category != t->settings().end() ? category->second : std::string());
	}
	// The in-game HUD stays up while dead (the spawn screen is part of it);
	// the soldier's own items have their own show variables.
	const bool connected = world.localPlayer() >= 0;
	hud.set("ShowIngameHud", connected ? 1 : 0);
	hud.set("ShowSoldierHud", connected ? 1 : 0);
	hud.set("ShowVehicleHud", inVehicle ? 1 : 0);
	hud.set("InVehicle", inVehicle ? 1 : 0);
	game::GameWorld::ProjectileCamera missileView;
	const bool ridingMissile = !world.joined() && round.projectileCamera(world.localPlayer(), missileView);
	// The authored gunship indicator is a compass strip showing estimated range progress.
	hud.set("BombFuelAngle", ridingMissile ? dice::hfe::menu::missileFuelAngle(1.0f - 0.5f * (missileView.rangeProgress + 1.0f - missileView.lifeRemaining)) : 0.0f);
	hud.set("MenuBackgroundAlpha", 1);
	// The crosshair (CrosshairIconShow, the weapon HUD's +0xec, 0x007be6e0)
	// needs CrosshairActive (+0xed), which the HUD's menu state sets
	// (0x007c1bf0): on with no menu while alive, off for the spawn screen
	// (1), the scoreboard and the roses (2..6, 8, 9, 0xc) and the
	// commander screen and its states (0x10, 0x12.., 0x17.., 0x21, 0x22).
	const bool crosshairActive = !scoreboard && !commanderScreen && !g_bigMap && !g_deploymentOpen;
	hud.set("CrosshairIconShow", alive && !inVehicle && crosshairActive ? 1 : 0);
	// The hit indicator (0x007be6e0, with the crosshair): its alpha is the
	// local player's +0x2a4 (slot 0x90), shown while not 0; set below once
	// the crosshair's show is known.
	hud.set("HitIndicatorIconShow", 0);
	// In a vehicle: its icon and armour, and a gunner's gun (its HUD by
	// the firearm's weaponHud.guiIndex, the turret's direction).
	hud.set("PrimaryHeatShow", 0);
	hud.set("TurretIconShow", 0);
	// The frame's time (the item selection's timer).
	const float now = round.roundTime();
	const float dt = g_hudTime < 0 || now < g_hudTime ? 0.0f : now - g_hudTime;
	g_hudTime = now;
	// The gun in hand (the soldier's or the seat's) for the weapon HUD.
	const game::FireArm* heldGun = nullptr;
	const world::ObjectTemplate* heldGunTemplate = nullptr;
	const host::HudWorld::Weapon held = world.heldWeapon();
	bool childHud = false; // the seat's vehicleHud.useChildHud
	if (const world::Object* vehicle = playerVehicle) {
		const auto& settings = vehicle->objectTemplate()->settings();
		const auto icon = settings.find("vehicleHud.vehicleIcon");
		hud.setString("VehicleIconPathString", icon != settings.end() ? icon->second : std::string());
		const float left = world.hitPoints(vehicle->id());
		const auto most = settings.find("armor.maxHitPoints");
		const float max = most != settings.end() ? static_cast<float>(std::atof(most->second.c_str())) : 0;
		// The vehicle's own HUD (0x007a3180 → 0x007a2e60, 0x007a18a0,
		// 0x007a2b50): name, armour, speed, altitude, the seat dots.
		dice::hfe::menu::VehicleHudInput look;
		look.vehicle = vehicle->objectTemplate();
		look.armor = max > 0 ? left / max : 1.0f;
		{
			// Matrix rows' y (Mat3::yawPitchRoll's inverse): forward.y = -sin(pitch),
			// right.y = sin(roll) cos(pitch).
			const float rad = 3.14159265f / 180.0f, pitch = vehicle->rotation().y * rad;
			look.forwardY = -std::sin(pitch);
			look.rightY = std::sin(vehicle->rotation().z * rad) * std::cos(pitch);
		}
		// The walkers' step (0x007a0940): the vehicle's own animation system's
		// walk cycle (a joined client's: its ghost's, animateRemoteVehicle).
		look.walking = round.walkCycle(vehicle->id(), look.walkLength, look.walkTime);
		// vehicleHud.useChildArmor (0x007a18a0 -> 0x005c6460): the
		// controlled seat's own armour or its first armoured child's: a
		// Titan gun hub shows its gun's (the Titan's part of that name),
		// not the Titan's.
		if (game::GameWorld::PlayerInfo seated; world.playerInfo(world.localPlayer(), seated)) {
			if (const world::ObjectTemplate* armour =
					dice::hfe::menu::childArmorTemplate(controlledTemplate(round, seated), round.templates())) {
				if (armour != vehicle->objectTemplate()) {
					for (const auto& part : round.titanParts(seated.team)) {
						if (part.maxHitPoints > 0 && part.name.size() == armour->name().size() &&
							std::equal(part.name.begin(), part.name.end(), armour->name().begin(),
								[](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); })) {
							look.armor = part.hitPoints / part.maxHitPoints;
							break;
						}
					}
				}
			}
		}
		look.seconds = dt;
		// The control object's sprint (slots 0x108 / 0x100: the boost's
		// stamina): the root PCO's for its driver, a seat's own (never
		// configured: 1) for the others; a joined game's vehicles carry
		// none to the client, 1.
		if (game::GameWorld::PlayerInfo driver; !world.joined() && world.playerInfo(world.localPlayer(), driver) && driver.seat == 0) {
			round.vehicleStamina(vehicle->id(), look.stamina, look.sprinting);
		}
		for (const auto& info : world.vehicleList()) {
			if (info.object == vehicle->id()) {
				const physics::Vec3& v = info.velocity;
				look.speed = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
				look.climb = v.y;
			}
		}
		float sea = 0;
		look.altitude = vehicle->position().y - (round.waterLevel(sea) ? sea : 0.0f);
		game::GameWorld::PlayerInfo me;
		const bool known = world.playerInfo(world.localPlayer(), me);
		const auto seats = round.vehicleSeats(vehicle->id());
		const auto occupants = world.vehicleOccupants(vehicle->id());
		for (size_t i = 0; i < seats.size(); ++i) {
			dice::hfe::menu::SeatDot dot;
			const world::ObjectTemplate* part = round.templates().find(seats[i].name);
			const std::string pos = dice::hfe::menu::hudSetting(part, "vehicleHud.vehicleIconPos");
			if (!pos.empty()) {
				dot.x = static_cast<float>(std::atof(pos.c_str()));
				const size_t slash = pos.find('/');
				dot.y = slash == std::string::npos ? dot.x : static_cast<float>(std::atof(pos.c_str() + slash + 1));
			}
			const int occupant = i < occupants.size() ? occupants[i] : -1;
			game::GameWorld::PlayerInfo who;
			const bool occupied = occupant >= 0 && world.playerInfo(occupant, who);
			dot.state = dice::hfe::menu::seatDotState(occupied, occupied && who.id == me.id, occupied ? who.squad : 0,
				known && me.team == who.team ? me.squad : 0, occupied && who.team == me.team);
			if (occupied) {
				dot.occupant = who.name;
				dot.relation = who.team != me.team ? 1 : who.squad != 0 && who.squad == me.squad ? 3 : 2;
			}
			look.seats.push_back(dot);
		}
		// The controlled object (the seat's PlayerControlObject, the vehicle
		// for the driver) and the other seats' yaw bundles (0x007a2b50).
		look.seat = known && me.seat > 0 && static_cast<size_t>(me.seat) < seats.size()
			? round.templates().find(seats[static_cast<size_t>(me.seat)].name)
			: vehicle->objectTemplate();
		for (size_t i = 0; known && i < seats.size(); ++i) {
			if (static_cast<int>(i) == me.seat) {
				continue;
			}
			dice::hfe::menu::OtherSeat other;
			other.bundle = static_cast<int>(i);
			other.hasBundle = world.seatYaw(vehicle->id(), static_cast<int>(i), other.rotation);
			look.others.push_back(other);
		}
		look.repairCells = world.repairCells(vehicle->id());
		// Read the seat's active PIFire group, not the legacy first gun in
		// the layout (which can be an alternate-fire machine gun on tanks).
		const host::HudWorld::Weapon primary = kitSeat ? held : world.seatGroupWeapon(0);
		if (primary.weapon) {
			heldGun = primary.gun;
			heldGunTemplate = primary.weapon;
			hud.set("CrosshairIconShow", crosshairActive ? 1 : 0);
		}
		float yaw = 0, pitch = 0;
		if (known && world.gunTurn(vehicle->id(), me.seat, yaw, pitch)) {
			// VehicleHud already applied the authored hasTurretIcon flag.
			// Having an aim angle must not enable this icon on every vehicle.
			hud.set("VehicleTurretAngle", yaw);
		}
		// The seat's vehicleHud.useChildHud (block +0xb9; the weapon HUD's
		// frame 0x007c38c0): a seat without a gun shows the soldier's own
		// (0x007c1f10 run again for player slot 0xb4) and either way the
		// weapon block takes the soldier's place (UsingChildHud, +0x176).
		childHud = dice::hfe::menu::hudNumber(look.seat, "vehicleHud.useChildHud", 0) != 0 || kitSeat;
		const bool personalChute = dice::hfe::menu::usingPersonalParachute(look.vehicle);
		if (childHud && !heldGunTemplate && held.weapon && (!world.joined() || personalChute)) {
			heldGun = held.gun;
			heldGunTemplate = held.weapon;
			dice::hfe::menu::updateSoldierWeaponHud(hud, held.weapon,
				world.joined() ? std::max(g_remoteDeviation, 0.0f) : round.weaponDeviation(world.localPlayer()),
				g_weaponZoomed, false, crosshairActive);
		}
		// The gui index (0x007a01e0 -> the runtime VehicleHud's 0x00657660,
		// HudMenusVehicles.h vehicleGuiIndex): by the seat camera's mode and
		// the HUD components' showOnCamMode lists, so the overlays go in the
		// outside views. It replaces the guns' own set above.
		if (known) {
			dice::hfe::menu::VehicleGuiInput gui;
			gui.controlled = look.seat;
			gui.weapon = primary.weapon;
			gui.second = world.seatGroupWeapon(1).weapon;
			gui.child = !world.joined() || personalChute ? held.weapon : nullptr;
			gui.cameraMode = g_cameraMode;
			game::GameWorld::ProjectileCamera riding;
			gui.projectileCamera = !world.joined() && round.projectileCamera(world.localPlayer(), riding);
			gui.zoomed = g_weaponZoomed;
			// The HUD's sprint flag in a seat: the vehicle's boost (0x007a2e60);
			// its weapon flag the last on foot.
			gui.sprintTest = dice::hfe::menu::guiSprintTest(look.sprinting, g_hudWeaponFlag);
			g_guiIndex = kitSeat
				? dice::hfe::menu::updateSoldierWeaponHud(hud, held.weapon,
					world.joined() ? std::max(g_remoteDeviation, 0.0f) : round.weaponDeviation(world.localPlayer()),
					g_weaponZoomed, false, crosshairActive)
				: dice::hfe::menu::vehicleGuiIndex(gui);
			g_guiSecondWeapon = gui.second;
			hud.set("GuiIndex", static_cast<float>(g_guiIndex));
		}
		// Gunship pilot indices come from the selected weapon; transport
		// indices come from the vehicle. Use the resolved HUD for both.
		look.torque = dice::hfe::menu::aircraftHudThrust(static_cast<int>(hud.number("GuiIndex")),
			world.pilotThrust(vehicle->id()));
		g_vehicleHud.update(hud, look);
	} else {
		g_guiIndex = 0;
		g_guiSecondWeapon = nullptr;
		g_vehicleHud.clear(hud);
	}
	// Compass headings, degrees clockwise from north (+z): the vehicle's
	// and, for the minimap's ring, the Titan gun camera or soldier.
	const auto heading = [](float yaw) { return yaw - 360.0f * std::floor(yaw / 360.0f); };
	if (const world::Object* vehicle = playerVehicle) {
		hud.set("VehicleAngle", heading(vehicle->rotation().x));
	}
	{
		// The minimap turns with the player (HudManager::tickMapTurn,
		// 0x0078f680): the HUD's update hands the map the view's heading,
		// 0 unless the local player is alive (0x00752640), then the map's
		// update eases its angles, alive and not man down (slots 0x74,
		// 0x114). A static map (MapStatic, the profile's minimapRotate off)
		// holds them at 0. <map>DelayedMapAngle is +0x800 (registered by
		// the map's constructor 0x00784cf0 with <map>RMBMenuState,
		// MapFilter%iActive, SatelliteActive and the CPNames* ones): the
		// compass strip's value, in degrees.
		game::GameWorld::PlayerInfo me;
		const bool known = world.playerInfo(world.localPlayer(), me);
		const float seen = viewHeading.value_or(me.yaw); // a seat's camera turns the map with the view
		const float yaw = known && me.alive ? seen - 360.0f * std::floor(seen / 360.0f + 0.5f) : 0.0f;
		hud.setMapHeading(yaw * 3.14159265f / 180.0f);
		hud.tickMapTurn(dt, known && me.alive && !me.manDown);
		if (dice::hfe::main::appendCommanderUavContacts(hud, world, round, known ? me.team : 0) && g_hudSound) {
			g_hudSound("HUD_Uav_target");
		}
		hud.set("MinimapDelayedMapAngle", heading(hud.mapDelayedAngle() * 57.29578f));
	}
	hud.set("PlayerHealthShow", alive ? 1 : 0);
	const float health = world.health();
	hud.set("PlayerHealth", health);
	// PlayerHealthString: ceil(health x 100) (0x007a0f80).
	hud.setString("PlayerHealthString", std::to_string(static_cast<int>(std::ceil(health * 100 - 1e-4f))));
	const game::FireArm* weapon = held.gun;
	// The ladder's container has no weapon and no useChildHud, so the weapon
	// block shows none (0x007c394b: PrimaryAmmoShow and UsingChildHud off).
	const bool onLadder = world.onLadder();
	if (weapon && !inVehicle && !onLadder) {
		heldGun = weapon;
		heldGunTemplate = held.weapon;
	} else if (!inVehicle && !onLadder && held.weapon) {
		heldGunTemplate = held.weapon; // a joined game's: the template and the server's counts
	}
	// UsingChildHud (0x007c38c0): on foot with a gun, or in a seat with
	// useChildHud.
	hud.set("UsingChildHud", heldGunTemplate && (!inVehicle || childHud) ? 1 : 0);
	// The sprint's stamina (the player HUD's 0x007a0f80, PlayerStamina +0x1d0
	// from the soldier's slot 0x108; PlayerStaminaShow +0x2a9 while
	// sprinting, slot 0x100, or below 1; PlayerStaminaTextStringShow +0x2b2
	// for 3 s after it last fell, the timer +0x238 run by 0x007a05c0).
	{
		float stamina = 1;
		bool sprinting = false;
		const bool has = alive && !inVehicle && world.soldierStamina(stamina, sprinting);
		static float staminaWas = 1, staminaTimer = -1;
		if (staminaTimer >= 0) {
			staminaTimer += dt;
			if (staminaTimer >= 3) {
				staminaTimer = -1;
			}
		}
		if (has && stamina < staminaWas) {
			staminaTimer = 0;
		}
		staminaWas = has ? stamina : 1;
		hud.set("PlayerStamina", has ? stamina : 1);
		hud.set("PlayerStaminaShow", has && (sprinting || stamina < 1) ? 1 : 0);
		hud.set("PlayerStaminaTextStringShow", has && staminaTimer >= 0 ? 1 : 0);
		// The blinks (0x00778040 / 0x00778080, made by 0x0079e5a0):
		// below 0.3, faster the nearer empty.
		static dice::hfe::menu::HudBlink staminaBlink, healthBlink;
		hud.set("PlayerStaminaBlink", staminaBlink.tick(has ? stamina : 1, dt) ? 1 : 0);
		hud.set("PlayerHealthBlink", healthBlink.tick(alive ? health : 1, dt) ? 1 : 0);
	}
	hud.set("PrimaryAmmoShow", 0);
	// A seat's second gun (0x007c2d50, the control object's slot 0x78(1):
	// the active weapon of its PIAltFire group, +0x88; the PIFlareFire
	// group has the flare meter instead) sets the Secondary* block as 0x007c1f10 the Primary*
	// ones; without one, or with weaponHud.showInfo 0 (block +0xd0), the
	// block's show (+0x16d) is cleared. A joined game's from our own state's group 1
	// (its place in the group, rounds and magazines).
	updateSecondaryWeapon(hud, world, playerVehicle, commanderScreen, dt);
	updateFlares(hud, world, playerVehicle, dt);
	// With the commander screen open (the HUD manager's slot 0x234) the
	// weapon HUD's frame (0x007c40c0) skips the update and clears its show
	// flags (PrimaryAmmoShow +0x15d, the clips, the reload, the crosshair
	// +0xec...), so the ammunition doesn't draw over the screen.
	if (!commanderScreen && (heldGun || (heldGunTemplate && held.rounds >= 0))) {
		// The weapon HUD (0x007c1f10; see HudMenusVehicles.h). The game's
		// magazines count the one in the gun (the firearm's slot 0xb0). A
		// joined game's counts are our player's own state's (the server's
		// firearm: PlayerOwnState's rounds and magazines).
		const game::FireArmSettings gun = heldGun ? heldGun->settings() : game::FireArmSettings::fromTemplate(*heldGunTemplate);
		dice::hfe::menu::WeaponHudInput in;
		in.weapon = heldGunTemplate;
		in.seconds = dt;
		// The fire state (0x005c1b60): the fire held for the gun in hand.
		if (game::GameWorld::PlayerInfo shooter; world.playerInfo(world.localPlayer(), shooter)) {
			in.firing = shooter.firing;
		}
		in.magSize = gun.magSize;
		in.nrOfMags = gun.nrOfMags;
		if (heldGun) {
			in.rounds = heldGun->roundsInMag();
			in.mags = heldGun->magazines();
			if (const float left = heldGun->reloadShareLeft(); left > 0) {
				in.reload = 1 - left; // 0x007c296f: 1 - the firearm's slot 0x9c
			}
			in.heat = gun.heatAddWhenFire > 0 ? heldGun->heat() : 0;
			in.overheated = heldGun->overheated();
			in.fireRate = heldGun->fireMode(); // the fire component's mode (FireArm::fireMode)
			in.scanning = heldGun->scanning(); // the pulse meter's (0x007be380 → 0xc4f2 slots 0xf8 / 0xfc)
			in.scan = heldGun->scan();
		} else {
			in.rounds = held.rounds;
			in.mags = held.mags >= 0 ? held.mags : 0;
			in.magsKnown = held.mags >= 0 || gun.nrOfMags < 0; // (a followed player's: not sent)
		}
		// The range finder's ray and the distance counter's airburst range
		// (0x007c1470), only for the weapons with them (read once per
		// template); the ray (999 m from the eye along the look, bisected
		// against GameWorld::lineOfSight to a metre) at most ten times a
		// second.
		static const world::ObjectTemplate* rangeTemplate = nullptr;
		static bool rangeFinder = false, distanceCounter = false;
		const bool rangeWeaponChanged = heldGunTemplate != rangeTemplate;
		if (rangeWeaponChanged) {
			rangeTemplate = heldGunTemplate;
			rangeFinder = dice::hfe::menu::weaponHasRangeFinder(heldGunTemplate);
			distanceCounter = dice::hfe::menu::hudNumber(heldGunTemplate, "weaponHud.hasDistanceCounter", 0) != 0;
		}
		game::GameWorld::PlayerInfo me;
		// A joined game's the same: our soldier's look (the prediction's) and
		// the level's sight lines; the distance counter's range is the
		// server's (a client's round has no player, so 0).
		if ((rangeFinder || distanceCounter) && world.playerInfo(world.localPlayer(), me) && me.alive) {
			static float rangeAt = -1;
			static bool rangeHit = false;
			static float rangeDistance = 0;
			static std::array<float, 3> rangePoint {};
			const bool useView = rangeView && !me.vehicle;
			const float yaw = useView ? rangeView->yaw : me.yaw * 3.14159265f / 180;
			const float pitch = useView ? rangeView->pitch : me.aimPitch * 3.14159265f / 180;
			const physics::Vec3 eye = useView
				? physics::Vec3 {rangeView->position[0], rangeView->position[1], rangeView->position[2]}
				: me.position + physics::Vec3 {0, 1.6f, 0};
			const physics::Vec3 dir {std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
			const auto at = [&](float d) { return physics::Vec3 {eye.x + dir.x * d, eye.y + dir.y * d, eye.z + dir.z * d}; };
			const uint32_t self = me.vehicle ? me.vehicle : me.soldier;
			// The view ray's first hit, 999 m out, bisected to a metre (999 a miss).
			const auto viewRay = [&]() -> float {
				if (round.lineOfSight(eye, at(999), self)) {
					return 999;
				}
				float lo = 0, hi = 999;
				for (int i = 0; i < 10; ++i) {
					const float mid = (lo + hi) / 2;
					(round.lineOfSight(eye, at(mid), self) ? lo : hi) = mid;
				}
				return hi;
			};
			if (rangeFinder && (rangeWeaponChanged || now - rangeAt > 0.1f || now < rangeAt)) {
				rangeAt = now;
				const float hi = viewRay();
				rangeHit = hi < 999;
				if (rangeHit) {
					const physics::Vec3 hit = at(hi);
					rangePoint = {hit.x, hit.y, hit.z};
					const float dx = hit.x - me.position.x, dy = hit.y - me.position.y - 1, dz = hit.z - me.position.z;
					rangeDistance = std::sqrt(dx * dx + dy * dy + dz * dz);
				}
			}
			in.rangeHit = rangeHit;
			in.targetDistance = rangeDistance;
			in.target = rangePoint;
			if (distanceCounter && !g_remoteHud) {
				in.burstDistance = round.burstDistance(world.localPlayer());
			} else if (distanceCounter) {
				// A joined game's: the server keeps its own, so ours as the
				// client's firearm's input handler (0x005d5440): zooming in
				// takes the view ray's distance, the wheel steps it by
				// distanceStep while zoomed, never below minimumDistance;
				// zooming out turns it off (GameWorld::stepBurstRange).
				static int burst = 0;
				static bool zoomWas = false;
				const int minimum = static_cast<int>(dice::hfe::menu::hudNumber(heldGunTemplate, "fire.minimumDistance", 0));
				if (g_weaponZoomed && !zoomWas) {
					burst = std::max(static_cast<int>(std::lround(viewRay())), minimum);
				} else if (!g_weaponZoomed) {
					burst = 0;
				} else if (g_burstWheel != 0) {
					const int step = static_cast<int>(dice::hfe::menu::hudNumber(heldGunTemplate, "fire.distanceStep", 0));
					burst = std::max(burst + (g_burstWheel > 0 ? step : -step), minimum);
				}
				zoomWas = g_weaponZoomed;
				in.burstDistance = burst;
			}
		}
		const std::string sound = g_weaponHud.update(hud, in);
		if (g_inputTrace) {
			static int lastRounds = -999, lastMags = -999;
			if (in.rounds != lastRounds || in.mags != lastMags) {
				std::printf("hud-ammo rounds=%d mags=%d text=%s clips=%s\n", in.rounds, in.mags,
					hud.string("PrimaryAmmoString").c_str(), hud.string("PrimaryClipString").c_str());
				lastRounds = in.rounds;
				lastMags = in.mags;
			}
		}
		if (!sound.empty() && g_hudSound) {
			g_hudSound(sound);
		}
		// showInfo 0: 0x007c1b90's argument, the local player not the
		// commander (slot 0x128), also takes CrosshairActive (+0xed) off.
		if (!g_weaponHud.fields().showInfo) {
			game::GameWorld::PlayerInfo self;
			if (!world.playerInfo(world.localPlayer(), self) || !self.commander) {
				hud.set("CrosshairIconShow", 0);
			}
		}
	} else {
		g_weaponHud.hide(hud);
	}
	g_burstWheel = 0; // taken (or not wanted) this frame
	// The hit direction arrow (HitDirectionHud: HUD event 0x39 per hit
	// taken, 0x00449d80 each frame with the view's heading).
	{
		static dice::hfe::menu::HitDirectionHud arrow;
		game::GameWorld::PlayerInfo self;
		const bool known = world.playerInfo(world.localPlayer(), self);
		arrow.update(dt, known ? self.hitDirectionHits : arrow.hits, self.hitDirection, viewHeading.value_or(self.yaw));
		hud.set("HitDirectionShow", arrow.show ? 1 : 0);
		hud.set("HitDirectionAngle", arrow.angle);
	}
	// The hit indicator (0x007be6e0): with the crosshair shown, its alpha
	// the local player's (slot 0x90, +0x2a4), shown while not 0.
	if (hud.number("CrosshairIconShow") != 0) {
		game::GameWorld::PlayerInfo self;
		const float alpha = world.playerInfo(world.localPlayer(), self) ? self.hitIndicator : 0.0f;
		hud.set("HitIndicatorIconAlpha", alpha);
		hud.set("HitIndicatorIconShow", alpha != 0 ? 1 : 0);
	}
	// The ability bar (0x007c3af0, after the weapon block; see
	// HudMenusVehicles.h): the gifts in a vehicle, the tool's targets on
	// foot, the tools' battery as PrimaryAmmo. Its sound is the kit's
	// AbilityHud's (updateHud's caller plays it).
	game::GameWorld::AbilityBarInfo ability;
	const bool abilityKnown = alive && world.abilityBar(ability);
	if (abilityKnown && !commanderScreen) {
		g_abilityBar.update(ability, inVehicle);
	} else {
		g_abilityBar.hide();
	}
	// The treated player's sounds (0x007a1c30, commander screen or not; its
	// +0x2fb is the vehicle state, the frame it changes mutes the ammo).
	static bool wasInVehicle = false;
	g_receivedSounds = dice::hfe::menu::updateReceivedSupplyHud(hud, abilityKnown ? &ability : nullptr,
		inVehicle, inVehicle != wasInVehicle);
	wasInVehicle = inVehicle;
	g_abilityBar.apply(hud);
	// The item selection on foot: the kit's weapons by slot (their
	// weaponHud.selectIcon). A weapon key's pick opens it for 0.4 s with
	// the key's slot flashing (0x004d2a50 -> 0x0079c190; the HUD's input
	// 0x00755d50 sets +0x20 = 0.4 and state 0xb when the new weapon is the
	// key's); the weapon-change event 2/0x20 (0x0079fd30(0)) for 2 s when
	// the new weapon has weaponHud.displaySelectOnActivation.
	g_itemList.allowed = false;
	g_itemList.items.clear();
	g_itemList.inHand = -1;
	if (game::GameWorld::PlayerInfo me; world.playerInfo(world.localPlayer(), me) && me.alive && !inVehicle) {
		auto items = dice::hfe::menu::kitSelectItems(
			me.carried, [&round](const std::string& name) { return round.templates().find(name); },
			world.dimmedItems(world.localPlayer()));
		if (g_inHandSlot >= 0 && me.inHandSlot != g_inHandSlot) {
			const world::ObjectTemplate* now = nullptr;
			for (const auto& [slot, name] : me.carried) {
				now = slot == me.inHandSlot ? round.templates().find(name) : now;
			}
			if (g_footItemKey > 0 && g_footItemKey == me.inHandSlot) {
				g_itemSelection.open(items, me.inHandSlot, 0.4f);
				g_itemSelection.flash(me.inHandSlot);
			} else if (dice::hfe::menu::hudNumber(now, "weaponHud.displaySelectOnActivation", 0) != 0) {
				g_itemSelection.open(items, me.inHandSlot, 2.0f);
			}
			g_footItemKey = 0;
		}
		g_inHandSlot = me.inHandSlot;
		g_itemList.allowed = !g_weaponZoomed;
		g_itemList.items = std::move(items);
		g_itemList.inHand = me.inHandSlot;
	} else {
		g_inHandSlot = -1;
		g_footItemKey = 0;
	}
	// In a seat a weapon key's pick opens it (0x004d2a50 -> 0x0079c190): the
	// list is the seat's PIFire group (0x0079c470: the control object's
	// weapon list 0, the soldier's when it has none) by item index, each
	// dimmed when it can't be selected (0x0079c290: slot 0x170), open
	// 0.4 s (+0x20 = 0x3ecccccd) with the key's slot flashing.
	// A joined client runs the same pick for its own control object: the
	// key's PIFire weapon by item index, selectable (isSelectable), not the
	// one our own state has active already (the server's record of our
	// group 0).
	int seatKey = 0;
	if (inVehicle && !world.joined()) {
		seatKey = round.takeSeatItemSelect(world.localPlayer());
	} else if (inVehicle && g_remoteItemKey > 0) {
		game::GameWorld::PlayerInfo me;
		if (world.playerInfo(world.localPlayer(), me) && me.vehicle) {
			const auto seats = round.vehicleSeats(me.vehicle);
			const world::ObjectTemplate* active = world.seatGroupWeapon(0).weapon;
			if (me.seat >= 0 && static_cast<size_t>(me.seat) < seats.size()) {
				for (const game::GameWorld::SeatWeapon& w : seats[static_cast<size_t>(me.seat)].weapons) {
					const world::ObjectTemplate* t = round.templates().find(w.weapon);
					if (w.group == 0 && w.itemIndex == g_remoteItemKey && w.selectable && t && t != active) {
						seatKey = g_remoteItemKey;
					}
				}
			}
		}
	}
	g_remoteItemKey = 0;
	// The seat's weapon-change event (2/0x20, 0x00756b60's case: 0x0079fd30(0))
	// opens the list for 2 s (+0x20 = 2.0, menu state 0xb) when the control
	// object's new active PIFire weapon has weaponHud.displaySelectOnActivation
	// (block +0xd9; the useSelectionIcons half of 0x0079fd30 is skipped by the
	// 0 it is called with).
	static const world::ObjectTemplate* seatActiveWas = nullptr;
	static uint32_t seatVehicleWas = 0;
	static int seatWas = -1;
	bool seatActivation = false;
	// Entering a seat (0x007a3920, from the enter event 0x007a3cb0 for the
	// local player): with the controlled object's
	// vehicleHud.displaySelectionOnEnter (block +0xbd; the artillery guns
	// as_ag / us_ag) the list opens for 2 s (+0x20 = 2.0, menu state 0xb).
	bool seatEntered = false;
	const int positionKey = std::exchange(g_positionKey, 0);
	game::GameWorld::PlayerInfo seated;
	if (inVehicle && world.playerInfo(world.localPlayer(), seated) && seated.vehicle) {
		// The server's refusal of a position key (GameWorld::seatKey) sends
		// event 0/5, which shows the passengers' names (0x007a3d70); the
		// same rule here from the HUD world's seats, so a joined client too.
		if (positionKey > 0) {
			const auto occupants = world.vehicleOccupants(seated.vehicle);
			const auto seats = round.vehicleSeats(seated.vehicle);
			const auto toggles = [&](int index) {
				return index < 0 || static_cast<size_t>(index) >= seats.size()
					|| dice::hfe::menu::hudNumber(round.templates().find(seats[static_cast<size_t>(index)].name),
						   "allowTogglePosition", 1) != 0;
			};
			game::GameWorld::SeatKeyInput key;
			key.current = seated.seat;
			key.wanted = positionKey - 1;
			key.seats = occupants.size();
			key.currentToggles = toggles(key.current);
			key.wantedToggles = toggles(key.wanted);
			key.firing = g_positionKeyFiring;
			key.requesterAi = seated.ai;
			if (key.wanted < static_cast<int>(occupants.size())) {
				key.occupant = occupants[static_cast<size_t>(key.wanted)];
			}
			game::GameWorld::PlayerInfo occupant;
			key.occupantAi = key.occupant >= 0 && world.playerInfo(key.occupant, occupant) && occupant.ai;
			if (game::GameWorld::seatKey(key) == game::GameWorld::SeatKey::Refused) {
				g_vehicleHud.showPassengers();
			}
		}
		if (seated.vehicle != seatVehicleWas || seated.seat != seatWas) {
			g_vehicleHud.showPassengers(); // 0x007a3920, before displaySelectionOnEnter
			// The vehicle HUD's +0xb4 (0x007a28e0): the last occupied seat's
			// controlled object a parachute that isn't a pod holds it back.
			const auto seats = round.vehicleSeats(seated.vehicle);
			const auto occupants = world.vehicleOccupants(seated.vehicle);
			const world::ObjectTemplate* lastOccupied = nullptr;
			for (size_t i = 0; i < occupants.size(); ++i) {
				game::GameWorld::PlayerInfo who;
				if (occupants[i] >= 0 && world.playerInfo(occupants[i], who)) {
					const world::Object* root = round.objects().find(seated.vehicle);
					lastOccupied = i > 0 && i < seats.size() ? round.templates().find(seats[i].name)
						: root ? root->objectTemplate()
							   : nullptr;
				}
			}
			seatEntered = dice::hfe::menu::displaySelectionOnEnter(controlledTemplate(round, seated), lastOccupied);
		}
		const world::ObjectTemplate* active = world.seatGroupWeapon(0).weapon;
		if (active && active != seatActiveWas && seated.vehicle == seatVehicleWas && seated.seat == seatWas) {
			seatActivation = dice::hfe::menu::hudNumber(active, "weaponHud.displaySelectOnActivation", 0) != 0;
		}
		seatActiveWas = active;
		seatVehicleWas = seated.vehicle;
		seatWas = seated.seat;
	} else {
		seatActiveWas = nullptr;
		seatVehicleWas = 0;
		seatWas = -1;
	}
	// In a seat the wheel's list is the seat's (0x0079c470), only with the
	// seat's vehicleHud.useSelectionIcons; the active PIFire weapon selected.
	if (game::GameWorld::PlayerInfo me; inVehicle && world.playerInfo(world.localPlayer(), me) && me.vehicle) {
		const auto seats = round.vehicleSeats(me.vehicle);
		if (me.seat >= 0 && static_cast<size_t>(me.seat) < seats.size()) {
			const auto& seat = seats[static_cast<size_t>(me.seat)];
			const world::ObjectTemplate* seatTemplate = round.templates().find(seat.name);
			g_itemList.allowed = dice::hfe::menu::hudNumber(seatTemplate, "vehicleHud.useSelectionIcons", 0) != 0;
			g_itemList.items = dice::hfe::menu::seatSelectItems(seat, seatTemplate,
				[&round](const std::string& name) { return round.templates().find(name); }, me.carried);
			g_itemList.inHand = static_cast<int>(dice::hfe::menu::hudNumber(world.seatGroupWeapon(0).weapon, "itemIndex", -1));
		}
	}
	if (seatKey > 0 || seatActivation || seatEntered) {
		game::GameWorld::PlayerInfo me;
		if (world.playerInfo(world.localPlayer(), me) && me.vehicle) {
			const auto seats = round.vehicleSeats(me.vehicle);
			if (me.seat >= 0 && static_cast<size_t>(me.seat) < seats.size()) {
				const auto& seat = seats[static_cast<size_t>(me.seat)];
				const world::ObjectTemplate* seatTemplate = round.templates().find(seat.name);
				const auto items = dice::hfe::menu::seatSelectItems(seat, seatTemplate,
					[&round](const std::string& name) { return round.templates().find(name); }, me.carried);
				if (seatKey > 0) {
					g_itemSelection.open(items, seatKey, 0.4f);
					g_itemSelection.flash(seatKey);
				} else {
					const int index = static_cast<int>(dice::hfe::menu::hudNumber(seatActiveWas, "itemIndex", -1));
					g_itemSelection.open(items, index, 2.0f);
				}
			}
		}
	}
	g_itemSelection.update(hud, dt);
	// Leaving the combat area (0x0044c7b0, alive): the seconds left, ceiled
	// (0x004480f0), as "%d" for #TIME# in HUD_CENTERINFOBOX_timeuntildamage
	// (the layer's +0xa70, SpawnInfoString: the spawn screen's bar) and, while
	// the game runs, HUD_TEXT_MENU_LEAVING_COMBATAREA through the HUD
	// manager's slot 0x144 (0x007c6fd0: PauseMessageActive +0x4d and the
	// layer's DisconnectMessage, +0xa4, HudElementsGameInfo.con's centre
	// line); the playing frame first takes it down (slot 0x148, 0x007c7020).
	// The voice is the radio's (GameWorld's "leaving_the_combat_area").
	{
		const float areaLeft = alive ? world.combatAreaTimeLeft() : -1.0f;
		const int seconds = areaLeft >= 0 ? static_cast<int>(std::ceil(areaLeft)) : -1;
		game::GameWorld::PlayerInfo respawnInfo;
		const int respawnSeconds = !alive && world.playerInfo(world.localPlayer(), respawnInfo)
			? static_cast<int>(std::ceil(std::max(0.0f, respawnInfo.respawnIn))) : -1;
		// The shipped SpawnInfo node is gated separately from its text.
		hud.set("SpawnInfoShow", seconds >= 0 || respawnSeconds >= 0 ? 1 : 0);
		{
			const auto text = [](const char* key) { return g_localize ? g_localize(key) : std::string(key); };
			const auto withTime = [&](const char* key, int value) {
				std::string s = text(key);
				const size_t at = s.find("#TIME#");
				return at == std::string::npos ? s : s.replace(at, 6, std::to_string(value));
			};
			hud.set("PauseMessageActive", seconds >= 0 ? 1 : 0);
			hud.setString("DisconnectMessage", seconds >= 0 ? withTime("HUD_TEXT_MENU_LEAVING_COMBATAREA", seconds) : std::string());
		}
		{
			const auto text = [](const char* key) { return g_localize ? g_localize(key) : std::string(key); };
			const auto withTime = [&](const char* key, int value) {
				std::string s = text(key);
				const size_t at = s.find("#TIME#");
				return at == std::string::npos ? s : s.replace(at, 6, std::to_string(value));
			};
			if (seconds >= 0) hud.setString("SpawnInfoString", withTime("HUD_CENTERINFOBOX_timeuntildamage", seconds));
			else if (respawnSeconds >= 0) {
				const int localGroupChoice = round.spawnGroupChoice(world.localPlayer());
				const int selected = world.spawnChoice(world.localPlayer());
				const std::vector<int> availablePoints = world.spawnablePoints(respawnInfo.team);
				const bool valid = world.joined()
					? selected < 0 || std::find(availablePoints.begin(), availablePoints.end(), selected) != availablePoints.end()
					: localGroupChoice >= 0 ? round.spawnGroupAvailable(localGroupChoice, world.localPlayer())
						: selected < 0 || std::find(availablePoints.begin(), availablePoints.end(), selected) != availablePoints.end();
				const bool hasSelection = selected != -1 || localGroupChoice >= 0;
				hud.setString("SpawnInfoString", withTime(dice::main::deploymentSpawnInfo(hasSelection,
					world.spawnRequested(world.localPlayer()), respawnInfo.respawnIn, valid), respawnSeconds));
			}
			else hud.setString("SpawnInfoString", std::string());
		}
		// The centred killed lines (KilledState, DeathMessage, TimeToSpawnString of HudElementsKilled.con):
		// man down says "critically wounded" (0x007516e5), dead "you were killed" (0x00751a04); the timer is
		// "%s %2d" of HUD_TEXT_MENU_TIME_TO_RESPAWN and the seconds, 0..1000 (0x0044cd25..0x0044cd5d).
		const bool killed = respawnSeconds >= 0
			&& dice::main::killedInfoShown(respawnInfo.manDown, respawnInfo.respawnIn, g_deploymentOpen, g_spawnScreenHidden,
				g_initialDeploymentPending);
		hud.set("KilledState", killed ? 1 : 0);
		if (killed) {
			const auto text = [](const char* key) { return g_localize ? g_localize(key) : std::string(key); };
			char number[16];
			std::snprintf(number, sizeof number, " %2d", std::min(respawnSeconds, 1000));
			hud.setString("DeathMessage", text(respawnInfo.manDown ? "HUD_TEXT_MENU_YOU_ARE_IN_MAN_DOWN" : "HUD_TEXT_MENU_YOU_WERE_KILLED"));
			hud.setString("TimeToSpawnString", text("HUD_TEXT_MENU_TIME_TO_RESPAWN") + number);
		}
	}
	// The capture bar (HudElementsConquest.con "Controlpoint Info": shown
	// while the scripts hold the player inside a point (setIsInsideCP, from
	// its radius trigger), the closest capturable one; the flag's height 0..1 on the "taken" bar as it
	// rises on a neutral point, on the "neutral" bar as an owned flag is
	// lowered; the Titan bars read the same variables, "Retargeting" /
	// "Deactivating"). shortcut: which bar a stalled flag uses is a guess.
	{
		dice::hfe::menu::CaptureBar bar;
		if (alive || inVehicle) {
			physics::Vec3 at {};
			game::GameWorld::PlayerInfo self;
			if (world.playerInfo(world.localPlayer(), self)) {
				at = self.position;
				bar = dice::hfe::menu::captureBar(world.controlPointList(), at, world.insideControlPoint());
			}
		}
		hud.set("CPInterfaceEnabled", bar.enabled ? 1 : 0);
		hud.set("PreCPIsNeutralShow", bar.neutralShow ? 1 : 0);
		hud.set("PreCPIsTakenShow", bar.takenShow ? 1 : 0);
		hud.set("TimePreCPIsNeutral", bar.value);
		hud.set("TimePreCPIsTaken", bar.value);
		// The Titan HUD's uplink state (UplinkHud): the original's per-frame clock is the frame time.
		static dice::hfe::menu::UplinkHud uplink;
		static std::chrono::steady_clock::time_point lastUplink = std::chrono::steady_clock::now();
		const auto nowUplink = std::chrono::steady_clock::now();
		const float frameSeconds = std::min(0.1f, std::chrono::duration<float>(nowUplink - lastUplink).count());
		lastUplink = nowUplink;
		uplink.update(frameSeconds, bar.enabled, bar.value);
		hud.set("ShowTimePreUplink", uplink.show ? 1 : 0);
		hud.set("ShowTimePreUplinkLost", uplink.showLost ? 1 : 0);
		hud.set("TimePreUplinkComplete", uplink.complete);
		hud.set("CaptureComplete", uplink.captureComplete ? 1 : 0);
	}
	const int team = world.playerTeam() == 1 ? 1 : 2, enemy = 3 - team;
	float friendlyTickets = world.tickets(team), enemyTickets = world.tickets(enemy);
	if (round.gameMode() == "gpm_ti") {
		std::array<float, 3> titanHealth {};
		std::array<bool, 3> titanKnown {};
		for (const game::GameWorld::TitanInfo& titan : round.titans()) {
			if (titan.team == 1 || titan.team == 2) {
				titanHealth[static_cast<size_t>(titan.team)] = dice::hfe::menu::titanHudHealth(titan);
				titanKnown[static_cast<size_t>(titan.team)] = true;
			}
		}
		if (titanKnown[static_cast<size_t>(team)]) {
			friendlyTickets = titanHealth[static_cast<size_t>(team)];
		}
		if (titanKnown[static_cast<size_t>(enemy)]) {
			enemyTickets = titanHealth[static_cast<size_t>(enemy)];
		}
	}
	hud.setString("FriendlyTicketsString", std::to_string(static_cast<int>(friendlyTickets)));
	hud.setString("EnemyTicketsString", std::to_string(static_cast<int>(enemyTickets)));
	// The ticket bars' values (HudElementsTitans.con: in Titan mode the
	// tickets are the Titan's armour, the shield span 60-100, the hull 0-60).
	hud.set("FriendlyTickets", friendlyTickets);
	hud.set("EnemyTickets", enemyTickets);
	hud.set("MiddleTicketsShow", dice::hfe::menu::middleTicketsShown(friendlyTickets, enemyTickets) ? 1 : 0);
	// PlayerTeam is the HUD manager's +0x2c8 (BF2142.exe 0x00451a10): the local team; the Titan health nodes pick their Titan by it.
	hud.set("PlayerTeam", static_cast<float>(team));
	// The ticket colours the Titan nodes tint by (HUD manager +0x1c4..0x1dc, copied from runtime globals at 0x00449480
	// whose values are not recovered): taken from the Conquest ticket bars' own blue and red, so the Titans are not black.
	// shortcut: inferred colours, not the retail values.
	for (const auto& [name, rgba] : std::vector<std::pair<const char*, std::array<float, 4>>> {
			 {"FriendlyTicket", {0.165f, 0.55f, 1.0f, 1.0f}}, {"EnemyTicket", {0.63f, 0.15f, 0.17f, 1.0f}}}) {
		hud.set(std::string(name) + "Red", rgba[0]);
		hud.set(std::string(name) + "Green", rgba[1]);
		hud.set(std::string(name) + "Blue", rgba[2]);
		hud.set(std::string(name) + "Alpha", rgba[3]);
	}
	if (round.gameMode() == "gpm_ti") {
		// The Titan HUD shows for GameMode 1 or 3 (the conquest one for 0, 2,
		// 4-7); the consoles' lights (*StrategicObject1-4Show: that console
		// destroyed; 0: the Titan gone), the HUD manager's variables of
		// 0x0044f1a0.
		hud.set("GameMode", 1);
		dice::hfe::menu::updateTitanSiloHud(hud, round.missileSilos(), team);
		// The consoles and shields (StrategicObject%iShow, HudMenusVehicles.h's
		// StrategicObjects: 1 from the round's start, cleared by a destroyed
		// part with vehicleHud.sendDestroyedHudEvent at its guiIndex,
		// 0x0044b680 case 0x32; shown for the local team by 0x00448850).
		static float strategicAt = -1;
		if (now < strategicAt) {
			g_strategicObjects.reset();
		}
		strategicAt = now;
		for (const int side : {1, 2}) {
			for (const auto& part : round.titanParts(side)) {
				if (part.wreck) {
					g_strategicObjects.destroyed(side, round.templates().find(part.name));
				}
			}
		}
		g_strategicObjects.update(hud, team);
	}
	if (soldier && !inVehicle) {
		// The HUD's weapon flag from the soldier's slot 0xa4 (0x007a0f80,
		// with the soldier the control object: not in a seat).
		if (!inVehicle) {
			g_hudWeaponFlag = dice::hfe::menu::soldierWeaponFlag(world.soldierJumpHold(), held.weapon);
		}
		if (const world::ObjectTemplate* rifle = held.weapon) {
			// 0x007a01e0 on foot: the weapon's gui index (0x00657a70) with
			// the sprint test, the HUD's sprint flag the soldier's sprint
			// (0x007a0f80) and its weapon flag: a disableOnSprint weapon's
			// overlay goes while sprinting, and for a second after a jump or
			// 0.6 s after rising from prone.
			float stamina = 1;
			bool sprinting = false;
			world.soldierStamina(stamina, sprinting);
			const bool sprintTest = dice::hfe::menu::guiSprintTest(sprinting, g_hudWeaponFlag);
			// The crosshair's parts (0x007be770): the spread in pixels is
			// the deviation (degrees) times weaponHud.deviationFactor
			// (default 10); the parts are 20 long, about the 800 x 600
			// centre. The deviation is the weapon's soldier deviation now
			// (GameWorld::weaponDeviation: the turn, speed, stance and
			// firing), its minimum without one.
			// min/maxVisualDeviation move nothing (menu::crosshairParts).
			const float now = world.joined() ? std::max(g_remoteDeviation, 0.0f) : round.weaponDeviation(world.localPlayer());
			dice::hfe::menu::updateSoldierWeaponHud(hud, rifle, now, false,
				sprintTest, hud.number("CrosshairIconShow") != 0);
		}
		if (onLadder) {
			hud.set("GuiIndex", 0); // the ladder's own HUD, not the weapon's
		}
	}
}

// The levels the menu offers: every Levels/<level>/server.zip's
// GameModes/<mode>/<size>/ with gameplay objects.
std::vector<dice::hfe::menu::MenuMap> scanMenuMaps(const Options& options)
{
	namespace fs = std::filesystem;
	std::vector<dice::hfe::menu::MenuMap> maps;
	std::error_code error;
	for (const auto& entry : fs::directory_iterator(fs::path(options.gameDir) / options.modPath / "Levels", error)) {
		const auto zip = io::ZipArchive::open((entry.path() / "server.zip").string());
		if (!zip) {
			continue;
		}
		for (const std::string& name : zip->listRecursive("gamemodes")) {
			// gamemodes/<mode>/<size>/gameplayobjects.con
			const size_t mode = name.find('/') + 1, size = name.find('/', mode) + 1, file = name.find('/', size) + 1;
			if (mode == 0 || size == 0 || file == 0 || name.compare(file, std::string::npos, "gameplayobjects.con") != 0) {
				continue;
			}
			maps.push_back({entry.path().filename().string(), name.substr(mode, size - mode - 1),
				std::atoi(name.substr(size, file - size - 1).c_str())});
		}
	}
	return maps;
}

// The end-of-round movie's account of the round just over: the outcome,
// the scoreboard (scripts' scores) and the local player's totals. Ranks,
// awards and bonuses stay a recruit's (no stats server).
dice::hfe::menu::RoundSummary roundSummary(const Options& options, const game::GameWorld& round,
	const game::GameLogic& logic, const std::function<int(int)>& scoreOf, const std::string& serverName)
{
	dice::hfe::menu::RoundSummary summary;
	summary.validRound = true;
	summary.mapPath = summary.previousMapPath = options.level;
	summary.gameMode = summary.previousGameMode = options.gameMode;
	summary.mapSize = summary.previousMapSize = options.mapSize;
	summary.maxPlayers = options.maxPlayers;
	summary.serverName = serverName;
	summary.roundsLeft = 999; // a local game's (0x004d3450)
	for (int team = 1; team <= 2; ++team) {
		if (!logic.team(team).name.empty()) {
			summary.teamNames[static_cast<size_t>(team - 1)] = logic.team(team).name;
		}
	}
	summary.winningTeam = logic.winner();
	if (summary.winningTeam == 1 || summary.winningTeam == 2) {
		summary.victories[static_cast<size_t>(summary.winningTeam - 1)] = 1;
	}
	const float minutes = std::max(logic.elapsed / 60.0f, 1.0f / 60.0f);
	summary.roundSeconds = logic.elapsed;
	for (const auto& player : round.playerList()) {
		dice::hfe::menu::EndOfRoundPlayer row;
		row.name = player.name;
		row.team = player.team;
		row.score = scoreOf ? scoreOf(player.id) : player.kills * 2;
		row.kills = player.kills;
		row.deaths = player.deaths;
		row.scorePerMinute = static_cast<float>(row.score) / minutes;
		row.squad = player.squad;
		row.squadLeader = player.squadLeader;
		if (player.id == round.localPlayer()) {
			summary.localPlayer = static_cast<int>(summary.players.size());
			summary.myTeam = player.team == 1 ? 1 : 2;
			summary.score = row.score;
			summary.kills = row.kills;
			summary.deaths = row.deaths;
			summary.scorePerMinute = row.scorePerMinute;
			summary.roundExp = std::max(0, row.score);
			summary.totalExp = summary.roundExp;
		}
		summary.players.push_back(row);
	}
	return summary;
}

// dice.bf2.Sound.playSound/stopSound: the menu sounds Menu/MenuSounds.con
// added (sound.addMenuSound), by name.
void bindMenuSounds(ui::Player& movie, sound::SoundManager& sounds)
{
	movie.natives().setFunction("dice.bf2.Sound", "playSound", [&sounds](ui::avm1::Interpreter& vm, const std::vector<ui::avm1::Value>& args) {
		if (!args.empty()) {
			sounds.playSound(vm.toString(args[0]));
		}
		return ui::avm1::Value();
	});
	movie.natives().setFunction("dice.bf2.Sound", "stopSound", [&sounds](ui::avm1::Interpreter& vm, const std::vector<ui::avm1::Value>& args) {
		if (!args.empty()) {
			sounds.stopSound(vm.toString(args[0]));
		}
		return ui::avm1::Value();
	});
}

// The mod's menu music: Mod.desc's <music> (ModInfo +0x8c; bf2142's
// "sound/music/2142MenuMusic.ogg").
std::string menuMusicFile(const io::FileManager& files)
{
	std::vector<uint8_t> data;
	if (!files.readFile("Mod.desc", data)) {
		return std::string();
	}
	const std::string text(data.begin(), data.end());
	const size_t open = text.find("<music>"), close = text.find("</music>");
	if (open == std::string::npos || close == std::string::npos || close < open) {
		return std::string();
	}
	std::string file = text.substr(open + 7, close - open - 7);
	file.erase(0, file.find_first_not_of(" \t\r\n"));
	file.erase(file.find_last_not_of(" \t\r\n") + 1);
	return file;
}

// 0x007fd060 for the menu's two requests: play (0) starts the mod's track
// when nothing plays (0x007fce80), stop (1) fades it out over 5 s. The
// game asks for play when the menu comes up alone (0x004032b0) and for
// stop when a game takes over (0x00403370); the menu's
// Sound.playMenuMusic / stopMenuMusic (SwiffPlayer 0x10059dd0 / 0x10059df0,
// SwiffHost slots 102 / 103: events 0x16 / 0x15, 0x00404590) the same.
// State 2 (the level's track) gives way to the menu's at once
// (0x007fd112) and fades on stop like the menu's.
void menuMusic(int& state, bool play, sound::SoundManager& sounds, const io::FileManager& files)
{
	if (play && state != 1) {
		const std::string track = menuMusicFile(files);
		if (!track.empty() && sounds.loadMusic(track) && sounds.playMusic()) {
			std::printf("menu music %s\n", track.c_str());
			state = 1;
		}
	} else if (!play && state != 0) {
		sounds.stopMusic(5.0f);
		state = 0;
	}
}

// 0x007fd200 on ECMenuMenuEvent_InitLoadingScreen (event 0xa/3, posted by
// the level load at 0x004cbc59): whatever plays stops at once and the
// level's .desc <music> starts (0x007fcf00, state 2). RemoveLoadingScreen
// (0xa/5, JOIN GAME: 0x0040cf44) fades it over 5 s, menuMusic(false).
void levelMusic(int& state, const std::string& track, sound::SoundManager& sounds)
{
	if (!track.empty() && sounds.loadMusic(track) && sounds.playMusic()) {
		std::printf("level music %s\n", track.c_str());
		state = 2;
	}
}

// endOfRound.dfm's files: "$/Levels/..." and "/Levels/..." (the map's
// pictures) from the game's root, the rest beside the movie.
std::function<bool(const std::string&, std::vector<uint8_t>&)> endOfRoundReader(const io::FileManager& files)
{
	return [&files](const std::string& requested, std::vector<uint8_t>& out) {
		const std::string path = requested.rfind('$', 0) == 0 ? requested.substr(1) : requested;
		return path.rfind('/', 0) == 0 ? files.readFile(path.substr(1), out)
									   : files.readFile("Menu/External/FlashMenu/" + path, out);
	};
}

// The same for a joined game: the server's players, its end-of-round
// block (data block 8: each player's kills, deaths and scores) and the
// winner from its EndOfRound event.
dice::hfe::menu::RoundSummary remoteRoundSummary(const Options& options, const net::RemoteWorld& world)
{
	dice::hfe::menu::RoundSummary summary;
	summary.validRound = true;
	summary.mapPath = summary.previousMapPath = options.level;
	summary.gameMode = summary.previousGameMode = options.gameMode;
	summary.mapSize = summary.previousMapSize = options.mapSize;
	summary.serverName = world.serverName();
	summary.roundsLeft = static_cast<int>(world.endOfRound().roundsLeft);
	summary.winningTeam = static_cast<int>(world.endOfRound().winner);
	if (summary.winningTeam == 1 || summary.winningTeam == 2) {
		summary.victories[static_cast<size_t>(summary.winningTeam - 1)] = 1;
	}
	net::RemoteWorld::EndOfRoundData data;
	const bool haveData = world.endOfRoundData(data);
	for (const net::RemotePlayer& player : world.playerList()) {
		dice::hfe::menu::EndOfRoundPlayer row;
		row.name = player.name;
		row.team = player.team;
		row.score = player.score;
		row.kills = player.kills;
		row.deaths = player.deaths;
		row.teamwork = player.teamwork;
		row.squad = player.squad;
		row.squadLeader = player.squadLeader;
		row.commander = player.commander;
		for (const auto& stats : data.players) {
			if (haveData && stats.id == player.id) {
				row.score = stats.score;
				row.kills = stats.kills;
				row.deaths = stats.deaths;
				row.teamwork = stats.teamworkScore;
			}
		}
		if (player.id == world.localPlayer()) {
			summary.localPlayer = static_cast<int>(summary.players.size());
			summary.myTeam = player.team == 1 ? 1 : 2;
			summary.score = row.score;
			summary.kills = row.kills;
			summary.deaths = row.deaths;
		}
		summary.players.push_back(row);
	}
	return summary;
}

// Plays the menu headless: "wait:<seconds>" ("realwait:<seconds>" in real
// time), "click:<x>,<y>" (stage
// pixels), "drag:<x>,<y>,<x2>,<y2>", "press:<target>", "type:<text>", "key:<code>",
// "call:<clip>.<method>,<args>", and for checks "print:<path>",
// "clickables[:<part>]" and "unbound", separated by spaces; stops early
// once `done`.
void runMenuScript(ui::Player& menu, const std::string& script, const std::function<bool()>& done)
{
	std::istringstream commands(script);
	for (std::string command; commands >> command && !done();) {
		const size_t colon = command.find(':');
		const std::string op = command.substr(0, colon);
		const std::string arg = colon == std::string::npos ? std::string() : command.substr(colon + 1);
		if (op == "wait") {
			for (float t = 0; t < std::atof(arg.c_str()) && !done(); t += 1.0f / 30) {
				menu.advance(1.0f / 30);
			}
		} else if (op == "click") {
			const float x = static_cast<float>(std::atof(arg.c_str()));
			const float y = static_cast<float>(std::atof(arg.substr(arg.find(',') + 1).c_str()));
			menu.mouseMove(x, y);
			menu.advance(1.0f / 30);
			menu.mouseDown();
			menu.advance(1.0f / 30);
			menu.mouseUp();
		} else if (op == "realwait") {
			// realwait:<seconds>: the same in real time, for the jobs the
			// natives poll (a LAN search, a server's probe).
			const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(static_cast<int>(std::atof(arg.c_str()) * 1000));
			while (std::chrono::steady_clock::now() < until && !done()) {
				menu.advance(1.0f / 30);
				std::this_thread::sleep_for(std::chrono::milliseconds(33));
			}
		} else if (op == "drag") {
			// drag:<x>,<y>,<x2>,<y2>: pressed at the first point, moved to
			// the second over a few frames, released there a second later.
			float v[4] = {};
			std::istringstream numbers(arg);
			for (float& n : v) {
				std::string part;
				std::getline(numbers, part, ',');
				n = static_cast<float>(std::atof(part.c_str()));
			}
			menu.mouseMove(v[0], v[1]);
			menu.advance(1.0f / 30);
			menu.mouseDown();
			for (int i = 1; i <= 8; ++i) {
				menu.advance(1.0f / 30);
				menu.mouseMove(v[0] + (v[2] - v[0]) * i / 8, v[1] + (v[3] - v[1]) * i / 8);
			}
			// Held a second there: the sliders report on their update
			// manager's ticks (dice.UIs.Forms.Slider's slide), not on release.
			for (int i = 0; i < 30; ++i) {
				menu.advance(1.0f / 30);
			}
			menu.mouseUp();
		} else if (op == "press") {
			// press:<target>: a click in the middle of the topmost visible
			// clickable whose target ends so ("FlashMenu.btnOptions").
			bool found = false;
			for (const ui::Player::Clickable& c : menu.clickables()) {
				if (c.target.size() >= arg.size() && c.target.compare(c.target.size() - arg.size(), arg.size(), arg) == 0) {
					menu.mouseMove(c.x + c.width / 2, c.y + c.height / 2);
					menu.advance(1.0f / 30);
					menu.mouseDown();
					menu.advance(1.0f / 30);
					menu.mouseUp();
					found = true;
					break;
				}
			}
			if (!found) {
				std::fprintf(stderr, "menu script: nothing to press for %s\n", arg.c_str());
			}
		} else if (op == "print") {
			// print:<path>: a value by path from _root, on stdout.
			std::printf("menu print %s = %s\n", arg.c_str(), menu.vm().toString(menu.evaluate(arg)).c_str());
		} else if (op == "clickables") {
			// clickables[:<substring>]: the visible clickables, on stdout.
			for (const ui::Player::Clickable& c : menu.clickables()) {
				if (arg.empty() || c.target.find(arg) != std::string::npos) {
					std::printf("menu clickable %s %.0f,%.0f %.0fx%.0f\n", c.target.c_str(), c.x, c.y, c.width, c.height);
				}
			}
		} else if (op == "unbound") {
			// unbound: the natives called so far that nothing binds, on stdout.
			for (const std::string& call : menu.natives().unboundCalls()) {
				std::printf("menu unbound %s\n", call.c_str());
			}
		} else if (op == "key") {
			// key:<Flash key code>: a key pressed and released (13 Enter, 27 Esc).
			const int code = std::atoi(arg.c_str());
			menu.keyDown(code, code < 128 ? static_cast<uint32_t>(code) : 0);
			menu.keyUp(code);
		} else if (op == "type") {
			for (const unsigned char c : arg) {
				// '.', '-' and ',' by their own keys: their codes (46, 45,
				// 44) are Delete, Insert and Print Screen.
				const uint32_t key = c == '.' ? 190 : c == '-' ? 189 : c == ',' ? 188 : static_cast<uint32_t>(std::toupper(c));
				menu.keyDown(key, c);
				menu.keyUp(key);
			}
		} else if (op == "call") {
			// call:<clip path>.<method>[,<arg>...]: a method of a clip, for
			// off-screen checks of what no click reaches offline (numbers as
			// numbers, the rest as text): call:_root.createEmptyMovieClip,v,9999
			// call:v.loadMovie,?titan_tutorial.bik
			std::vector<std::string> parts;
			std::istringstream items(arg);
			for (std::string item; std::getline(items, item, ',');) {
				parts.push_back(item);
			}
			if (parts.empty() || parts[0].rfind('.') == std::string::npos) {
				continue;
			}
			const size_t dot = parts[0].rfind('.');
			const ui::avm1::Value target = menu.evaluate(parts[0].substr(0, dot));
			std::vector<ui::avm1::Value> values;
			for (size_t i = 1; i < parts.size(); ++i) {
				char* end = nullptr;
				const double number = std::strtod(parts[i].c_str(), &end);
				values.push_back(!parts[i].empty() && *end == 0 ? ui::avm1::Value(number) : ui::avm1::Value(parts[i]));
			}
			const ui::avm1::Value result = menu.vm().callMember(target, parts[0].substr(dot + 1), values);
			if (!result.isUndefined()) {
				std::printf("menu call %s = %s\n", parts[0].c_str(), menu.vm().toString(result).c_str());
			}
		} else {
			std::fprintf(stderr, "menu script: unknown command %s\n", command.c_str());
		}
	}
}

// Where rebound keys were kept before the profiles had them: Controls.con's
// format, next to the menu's settings (read when a profile has none).
std::string controlsFile()
{
	const std::string settings = dice::hfe::menu::MenuBindings::defaultSettingsFile();
	return settings.empty() ? std::string() : (std::filesystem::path(settings).parent_path() / "controls.con").string();
}

// A Flash key code (Key.getCode) as the control maps name the key
// ("IDKey_Q"; "" for keys they do not name).
std::string controlForFlashKey(int key)
{
	if ((key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9')) {
		return std::string("IDKey_") + static_cast<char>(key);
	}
	if (key >= 112 && key <= 123) {
		return "IDKey_F" + std::to_string(key - 111);
	}
	static const std::pair<int, const char*> named[] = {{32, "Space"}, {16, "LeftShift"}, {17, "LeftCtrl"}, {18, "LeftAlt"},
		{9, "Tab"}, {13, "Enter"}, {8, "Backspace"}, {46, "Delete"}, {45, "Insert"}, {36, "Home"}, {35, "End"},
		{33, "PageUp"}, {34, "PageDown"}, {38, "ArrowUp"}, {40, "ArrowDown"}, {37, "ArrowLeft"}, {39, "ArrowRight"},
		{20, "Capital"}, {192, "Grave"}};
	for (const auto& [code, name] : named) {
		if (key == code) {
			return std::string("IDKey_") + name;
		}
	}
	return std::string();
}

#if BF2142_HAS_RENDERER
// The viewer's mouse and keys to the Flash menu.
std::function<void(const ViewerOptions::MenuInput&)> menuInput(ui::Player& menu, std::function<void(int flashKey)> onKey = {})
{
	return [&menu, onKey](const ViewerOptions::MenuInput& input) {
		using Kind = ViewerOptions::MenuInput::Kind;
		switch (input.kind) {
		case Kind::Move:
			menu.mouseMove(input.x * menu.stageWidth(), input.y * menu.stageHeight());
			break;
		case Kind::Down:
			menu.mouseMove(input.x * menu.stageWidth(), input.y * menu.stageHeight());
			menu.mouseDown();
			break;
		case Kind::Up:
			menu.mouseMove(input.x * menu.stageWidth(), input.y * menu.stageHeight());
			menu.mouseUp();
			break;
		case Kind::Wheel:
			menu.mouseWheel(input.key);
			break;
		case Kind::Key:
			if (onKey && input.key) {
				onKey(input.key);
			}
			if (input.key) {
				// Keys that type something come again as Text.
				const bool control = input.key < 32 || (input.key >= 33 && input.key <= 46 && input.key != 32);
				menu.keyDown(input.key, control ? static_cast<uint32_t>(input.key == 13 ? 13 : input.key == 8 ? 8 : 0) : 0);
			}
			break;
		case Kind::KeyUp:
			if (input.key) {
				menu.keyUp(input.key);
			}
			break;
		case Kind::Text:
			for (const unsigned char c : input.text) {
				if (c >= 32 && c < 127) {
					menu.keyDown(0, c);
					menu.keyUp(0);
				}
			}
			break;
		}
	};
}
#endif

// What carries over from one map to the next: the menu (its login and
// pages stay as they were) and its playlist.
struct Session {
	input::ControlMaps controls;
	input::GameControllers gameControllers; // IDFGameController_0..7
	ui::Player menu;
	std::unique_ptr<dice::hfe::menu::MenuBindings> menuBindings;
	bool menuQuit = false;
	std::string restartModPath; // Mod.activateMod: restart with "+modPath <path> +multi 1"
	std::optional<dice::hfe::menu::GameSetup> startedGame;
	bool disconnect = false; // Logic.disconnectGame: back to the menu
	std::vector<dice::hfe::menu::MenuMap> playlist;
	size_t current = 0;
	int roundsPerMap = 1;
	int roundsOnMap = 0;
	bool nextMap = false; // the round ended: the playlist goes on
	bool joinSpawn = false; // --play on a server: ask to spawn once in the game
	bool joinSpectate = false; // --spectate on a server: Logic.readyToPlay(true) once in the game
	uint32_t joinedGameState = 0; // the server's game status last seen (0/1)
	bool spectating = false;   // the server said our player spectates (JoinAsSpectator back)
	int joinTeam = 0;       // --play 1|2 on a server: the team asked for first
	// --play: when that team was asked for (SelectTeam); the kit and the
	// group wait for the server to move us (the player networkable's team).
	std::optional<std::chrono::steady_clock::time_point> joinTeamAsked;
	// A game on a server (--connect, or the menu's join): the connection
	// and the replicated world, for as long as it lasts.
	// --net-log / --net-strict / --net-capture, for every client: before
	// the client, which still sends its disconnect as it goes.
	std::unique_ptr<net::NetDiagnostics> netDiagnostics;
	std::unique_ptr<net::GameClient> client;
	// A client whose server ended the connection mid-game: kept until the
	// game's frame is done with it (the joined HUD's world, the name tags
	// and the menus read its RemoteWorld until runGame returns).
	std::unique_ptr<net::GameClient> endedClient;
	bool joinRequested = false; // the menu joined a server
	bool levelChange = false;   // the server changed maps: load its new level
	// --host: the server, kept from map to map so the clients stay
	// connected through a map change (HostedGame::changeLevel).
	std::unique_ptr<host::HostedGame> hosted;
	// --host: the server's configuration (sv.*, maplist.*, the bans) and
	// its admin script (the remote console), kept from map to map
	// (ServerAdmin.h, AdminScript.h); the installed maps the map list names.
	std::unique_ptr<host::ServerAdmin> admin;
	// A local round's sv.* (retail's singleplayer is a local gameServer):
	// sv.demoQuality and sv.autoRecord for its demo recorder, and its
	// friendly fire (loadLocalFriendlyFire).
	net::ServerSettings localSettings;
#if BF2142_HAS_PYTHON
	host::AdminScript adminScript;
#endif
	std::vector<dice::hfe::menu::MenuMap> installedMaps;
	long serverTicksLeft = -1; // --host --dedicated --simulate N: the ticks left over every map (-1: no end)
	// The start-up movies Init.con queues (bf2Engine.playMovie), played
	// once before the menu (Movie/MovieQueue.h).
	dice::hfe::movie::MovieQueue movies;
	bool moviesQueued = false;
	// GeneralSettings, AudioSettings, VideoSettings, GlobalSettings,
	// LocalProfile, SettingsManager (SettingsObjects.h): read from the
	// profile's files once, kept for the next maps.
	dice::hfe::menu::SettingsObjects settings;
	bool settingsLoaded = false;
	// The local profiles (Profiles/0001...), each with its settings and
	// controls (LocalProfileManager).
	dice::hfe::menu::LocalProfileManager profiles {settings};
	// SwiffHost's and MenuTeamManager's (credits.con, gameModes.con,
	// menuTeams.con), run once when the menu first starts.
	dice::hfe::menu::MenuHost menuHost;
	bool menuScriptsRun = false;
	// The menu's music object (0x007fd030, the game's +0xf4): 0 silent,
	// 1 the mod's menu track playing, 2 the loading level's track.
	int menuMusic = 0;
	// Voice chat (Voip/VoiceChat.h): the menu's settings and mic test, the
	// joined server's voice; updated on its own thread.
	std::unique_ptr<dice::hfe::voip::VoiceChat> voice;
#if BF2142_HAS_RENDERER
	std::unique_ptr<Window> window; // opened by the first view, kept for the next maps
	AudioOut menuVideoAudio; // a menu clip's movie's own sound (RendDX9's Bink)
#endif
};

int runGame(Options& options, Session& session);

// A dedicated server runs until Ctrl+C or a console "quit".
std::atomic<bool> g_stopServer {false};
void stopServer(int) { g_stopServer = true; }

// --rcon: a remote console client (admin/default.py's protocol).
int runRemoteConsole(const Options& options);
// --movie: one movie, in a window or (with --screenshot) one frame of it.
int runMovieCommand(const Options& options);
int runOpenSpyEmulator(const Options& options);
// --host: the server's settings and map list, and its playlist from them.
bool setupServer(Options& options, Session& session);
// Without --host: the friendly fire of the game about to start, from the
// settings file, the open profile and the menu's page (ServerAdmin.h).
void loadLocalFriendlyFire(const Options& options, Session& session);
// A map list entry as a level to load: the level folder's own name and a
// size its mode has (none for a level that isn't installed).
std::optional<dice::hfe::menu::MenuMap> serverMap(const Session& session, const net::MapListEntry& entry);

} // namespace

int main(int argc, char** argv)
{
	if (g_inputTrace) std::setvbuf(stdout, nullptr, _IOLBF, 0);
	Options options;
	if (!parseOptions(argc, argv, options)) {
		return 2;
	}
	if (!options.logFile.empty() && !logfile::start(options.logFile, {"command: " + logfile::commandLine(argc, argv)})) {
		return 2;
	}
	if (!options.rcon.empty()) {
		return runRemoteConsole(options);
	}
	if (!options.movie.empty()) {
		return runMovieCommand(options);
	}
	if (!options.demoStats.empty()) {
		// A demo's ghost traffic (net::demoStats): the update gaps, the rate, the size.
		net::DemoHeader header;
		std::vector<net::DemoRecord> records;
		const std::string file = net::demoFileToPlay(options.demoStats);
		if (!net::readDemo(file, header, records)) {
			std::printf("%s: not a demo\n", file.c_str());
			return 1;
		}
		std::error_code size;
		std::printf("%s: %s (%s)\n%s\n", file.c_str(), header.level.c_str(), header.gameMode.c_str(),
			net::formatDemoStats(net::demoStats(records), static_cast<size_t>(std::filesystem::file_size(file, size))).c_str());
		return 0;
	}
	if (options.host) {
		std::setvbuf(stdout, nullptr, _IOLBF, 0); // a server's log as it happens
	}
	// Where the online services are and who logs in (Net/OnlineConfig.h):
	// this machine's emulators unless --online.
	net::setOnlineConfig(net::loadOnlineConfig(options.online));
	if (options.online) {
		std::printf("online: the live services (%s, %s, %s)\n", net::onlineConfig().endpoints.fesl.text().c_str(),
			net::onlineConfig().endpoints.gpcm.text().c_str(), net::onlineConfig().endpoints.master.text().c_str());
	}
	if (options.openspyEmulator) {
		return runOpenSpyEmulator(options);
	}
	// The account service: a greeting, or the whole login (FESL, the
	// soldier, GameSpy Presence) whose profile id, name checksum and login
	// ticket go to the game server.
	uint32_t profileId = 0xffffffff;
	static net::OnlineSession onlineSession; // open while the game runs
	if (options.fesl) {
		net::FeslClient fesl;
		std::string error;
		const net::ServiceEndpoint endpoint = net::onlineConfig().endpoints.fesl;
		if (!fesl.connectConfigured(10, &error)) {
			std::printf("%s: %s\n", endpoint.text().c_str(), error.c_str());
			return 1;
		}
		const auto hello = fesl.hello();
		if (!hello) {
			std::printf("%s: no greeting\n", endpoint.text().c_str());
			return 1;
		}
		std::printf("%s greeted us:\n", endpoint.text().c_str());
		for (const auto& [key, value] : hello->fields) {
			std::printf("  %s = %s\n", key.c_str(), net::feslUnquote(value).c_str());
		}
		fesl.goodbye();
		if (options.connect.empty() && options.probe.empty() && options.login.empty()) {
			return 0;
		}
	}
	if (!options.login.empty()) {
		net::OnlineCredentials credentials = net::onlineConfig().credentials;
		if (options.login != "config") {
			const size_t colon = options.login.find(':');
			const size_t at = options.login.rfind('@');
			credentials.account = options.login.substr(0, colon);
			credentials.password = colon == std::string::npos
				? std::string()
				: options.login.substr(colon + 1, (at == std::string::npos || at < colon ? options.login.size() : at) - colon - 1);
			credentials.soldier = at == std::string::npos || at < colon ? std::string() : options.login.substr(at + 1);
		}
		if (!credentials.complete()) {
			std::printf("login: no account and password (BF2142_ACCOUNT / BF2142_PASSWORD, or bf2142-online.cfg: see README)\n");
			return 1;
		}
		onlineSession.onLog = [](const std::string& line) { std::printf("online: %s\n", line.c_str()); };
		std::string error;
		const auto account = onlineSession.loginAccount(credentials.account, credentials.password, &error);
		if (!account) {
			std::printf("login failed: %s\n", error.c_str());
			return 1;
		}
		options.onlineAccount = account->displayName.empty() ? credentials.account : account->displayName;
		options.onlineSoldiers = account->soldiers;
		std::printf("logged in as %s (user %ld); soldiers:", account->displayName.c_str(), account->userId);
		for (const std::string& s : account->soldiers) {
			std::printf(" %s", s.c_str());
		}
		std::printf("\n");
		if (!onlineSession.loginSoldier(credentials.soldier, &error)) {
			std::printf("login failed: %s\n", error.c_str());
			return 1;
		}
		const net::OnlineIdentity identity = onlineSession.identity();
		std::printf("playing as %s (profile %ld, name checksum %08x, GP login ticket %s)\n", identity.soldier.c_str(),
			identity.profileId, identity.nameChecksum, identity.loginTicket.empty() ? "missing" : "received");
		profileId = static_cast<uint32_t>(identity.profileId);
		options.onlineSoldier = identity.soldier;
		options.onlineTicket = identity.loginTicket;
		options.onlineNameChecksum = identity.nameChecksum;
		if (options.playerName.empty()) {
			options.playerName = identity.soldier;
		}
		// Nothing to join or probe: done, unless the menu follows (--menu),
		// which then starts logged in as this soldier (T3 logged in and
		// quit here before the menu opened).
		if (options.connect.empty() && options.probe.empty() && options.menu.empty()) {
			onlineSession.logout();
			return 0;
		}
		onlineSession.keepAlive();
		if (options.joinDelay > 0 && !options.connect.empty()) {
			// As the menu joins: seconds after the login, its connections kept
			// open meanwhile (to tell a stale login from the menu's own doing).
			std::printf("--join-delay: connecting %d s after the login\n", options.joinDelay);
			std::this_thread::sleep_for(std::chrono::seconds(options.joinDelay));
		}
	}
	options.profileId = profileId;
	if (!options.probe.empty()) {
		const size_t colon = options.probe.rfind(':');
		const std::string host = options.probe.substr(0, colon);
		const uint16_t port = colon == std::string::npos ? net::kGamePort
														  : static_cast<uint16_t>(std::atoi(options.probe.c_str() + colon + 1));
		if (!net::hostAllowed(host)) {
			std::printf("%s\n", net::hostRefusal(host).c_str());
			return 1;
		}
		net::GameConnection connection;
		const net::ConnectResult result = connection.connect(host, port, {}, 6000);
		switch (result.outcome) {
		case net::ConnectResult::Outcome::Accepted: {
			std::printf("%s:%u accepted us as connection %u (server clock %u ms)\n", host.c_str(), port,
				result.connection, result.serverClock);
			// Stay connected for a while (answering pings), showing the
			// game data the server sends.
			size_t received = 0;
			uint32_t eventSequence = 0;
			connection.pump(options.verbose ? 30000 : 3000, [&](const net::ConnectedPacket& packet) {
				++received;
				// The payload after its 16-bit length.
				if (packet.payload.size() > 2) {
					const std::vector<uint8_t> payload(packet.payload.begin() + 2, packet.payload.end());
					const net::EventBlock block = net::readEventBlock(payload);
					std::printf("  data #%u: event block %u (%zu events)\n", packet.sequence, block.sequence, block.events.size());
					for (const net::ReceivedEvent& event : block.events) {
						std::printf("  event %u%s%s\n", event.type, event.challenge.empty() ? "" : ": CD-key challenge ",
							event.challenge.c_str());
						if (event.type == net::kDataTransfer) {
							if (event.transferStart) {
								std::printf("    transfer %u of %u bytes\n", event.transferType, event.transferSize);
							} else {
								std::string shown;
								for (char c : event.chunk) {
									shown += c >= 32 && c < 127 ? c : '.';
								}
								std::printf("    %zu bytes: %s\n", event.chunk.size(), shown.c_str());
							}
						}
						if (event.type == net::kCdKeyChallenge) {
							// Answer with a key (this tool has none of its own: a fixed test key).
							const uint32_t random = static_cast<uint32_t>(std::rand()) << 16 ^ static_cast<uint32_t>(std::rand());
							const std::string key = net::onlineConfig().credentials.cdKey;
							const std::string response = net::cdKeyResponse(key.empty() ? "XXXX-XXXX-XXXX-XXXX" : key, event.challenge, random);
							connection.sendData(net::cdKeyResponsePayload(eventSequence++, response,
								static_cast<uint32_t>(std::rand()), profileId));
							std::printf("  answered the challenge\n");
							connection.sendData(net::connectionTypePayload(eventSequence++, 4));
						}
					}
					if (!block.complete) {
						std::printf("  (event %u and the rest not decoded yet; input block %d)\n",
							block.events.empty() ? 0 : block.events.back().type, block.inputPresent);
					}
				}
				if (options.verbose && false) {
					std::printf("  data #%u, %zu bytes:", packet.sequence, packet.payload.size());
					for (size_t b = 0; b < packet.payload.size() && b < 40; ++b) {
						std::printf(" %02x", packet.payload[b]);
					}
					std::printf("%s\n", packet.payload.size() > 40 ? " ..." : "");
				}
			});
			if (!connection.connected()) {
				std::printf("the server disconnected us (reason %u)\n", connection.disconnectReason());
			} else {
				std::printf("still connected after %zu data packets\n", received);
			}
			connection.disconnect(net::kLeaveReason);
			return 0;
		}
		case net::ConnectResult::Outcome::Refused:
			std::printf("%s:%u refused: %s (%u)%s%s\n", host.c_str(), port, net::refusalReason(result.reason), result.reason,
				result.message.empty() ? "" : ": ", result.message.c_str());
			return 1;
		case net::ConnectResult::Outcome::NoAnswer:
			std::printf("%s:%u did not answer\n", host.c_str(), port);
			return 1;
		case net::ConnectResult::Outcome::Error:
			std::printf("%s:%u: %s\n", host.c_str(), port, result.message.empty() ? "unexpected reply" : result.message.c_str());
			return 1;
		}
	}
	if (options.servers) {
		// The server browser's query (fields as the game's browser asks).
		const std::vector<std::string> fields {"hostname", "gamever", "mapname", "gametype", "gamevariant", "numplayers",
			"maxplayers", "password", "hostport"};
		const net::ServiceEndpoint master = net::onlineConfig().endpoints.master;
		const std::string host = master.text();
		std::string error;
		const auto list = net::fetchServerList(master.host, "", fields, 15, &error, master.port);
		if (!list) {
			std::fprintf(stderr, "%s: %s\n", host.c_str(), error.c_str());
			return 1;
		}
		std::printf("%s: %zu servers (we are %s)\n", host.c_str(), list->servers.size(), list->publicIp.c_str());
		for (const net::ServerEntry& server : list->servers) {
			const auto field = [&server](const char* name) {
				const auto it = server.fields.find(name);
				return it == server.fields.end() ? std::string() : it->second;
			};
			std::printf("  %-15s %5s  %-40s %-24s %s/%s  %s\n", server.ip.c_str(), field("hostport").c_str(),
				field("hostname").c_str(), field("mapname").c_str(), field("numplayers").c_str(), field("maxplayers").c_str(),
				field("gametype").c_str());
		}
		return 0;
	}

	// Map after map: a playlist started from the menu goes on until the
	// window is closed.
	Session session;
	// --maps: a host's playlist (level[:mode[:size]], comma separated).
	for (size_t at = 0; !options.maps.empty() && at <= options.maps.size();) {
		const size_t end = std::min(options.maps.find(',', at), options.maps.size());
		const std::string entry = options.maps.substr(at, end - at);
		at = end + 1;
		if (entry.empty()) {
			continue;
		}
		dice::hfe::menu::MenuMap map;
		const size_t first = entry.find(':');
		map.level = entry.substr(0, first);
		map.gameMode = options.gameMode;
		map.size = options.mapSize;
		if (first != std::string::npos) {
			const size_t second = entry.find(':', first + 1);
			map.gameMode = entry.substr(first + 1, second == std::string::npos ? std::string::npos : second - first - 1);
			if (second != std::string::npos) {
				map.size = std::atoi(entry.c_str() + second + 1);
			}
		}
		session.playlist.push_back(map);
	}
	if (options.host && !setupServer(options, session)) {
		return 1;
	}
	// +level in a window: a map list of that one map, so the end of round's JOIN GAME (and sv.endDelay)
	// starts it again, as a game the player starts does (getNumRoundsLeft 999, 0x004d3450). Not for
	// headless or screenshot runs, which end with the round.
	if (session.playlist.empty() && !options.level.empty() && options.view && options.connect.empty() && options.simulate == 0 &&
		options.screenshot.empty()) {
		session.playlist.push_back({options.level, options.gameMode, options.mapSize});
	}
	if (!session.playlist.empty()) {
		options.level = session.playlist.front().level;
		options.gameMode = session.playlist.front().gameMode;
		options.mapSize = session.playlist.front().size;
	}
	for (;;) {
		const int result = runGame(options, session);
		if (!session.restartModPath.empty()) {
			// Mod.activateMod's restart (0x00403fa0): the same command line
			// with "+modPath <path> +multi 1" in place of its own.
			std::vector<std::string> args;
			for (int i = 0; i < argc; ++i) {
				const std::string arg = argv[i];
				if ((arg == "+modPath" || arg == "+multi") && i + 1 < argc) {
					++i;
					continue;
				}
				args.push_back(arg);
			}
			args.insert(args.end(), {"+modPath", session.restartModPath, "+multi", "1"});
			std::printf("restarting with +modPath %s\n", session.restartModPath.c_str());
#if BF2142_HAS_RENDERER
			session.window.reset();
#endif
			platform::restartProcess(argv[0], args);
			std::fprintf(stderr, "cannot restart %s\n", argv[0]);
			return 1;
		}
#if BF2142_HAS_RENDERER
		if (session.window && session.window->closed()) {
			return result;
		}
#endif
		if (session.disconnect) {
			// The menu again, on its own (without one, the run is over).
			session.disconnect = false;
			if (session.voice) {
				session.voice->leave();
			}
			session.client.reset();
			session.endedClient.reset();
			session.hosted.reset(); // the host left: its server closes with it
			session.joinRequested = false;
			options.connect.clear();
			if (options.menu.empty()) {
				return result;
			}
			session.startedGame.reset();
			if (session.menuBindings) {
				dice::hfe::menu::updateMenuGameState(session.menu, *session.menuBindings, false);
			}
			session.playlist.clear();
			options.level.clear();
			continue;
		}
		if (session.levelChange && session.client) {
			// The server's next level, on the same connection.
			session.levelChange = false;
			const auto& level = session.client->world().level();
			const std::string wanted = level.name(); // the directory + the map name (0x00515650)
			options.level = wanted;
			for (const dice::hfe::menu::MenuMap& installed : scanMenuMaps(options)) {
				if (installed.level.size() == wanted.size() &&
					std::equal(wanted.begin(), wanted.end(), installed.level.begin(), [](char x, char y) {
						return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
					})) {
					options.level = installed.level;
				}
			}
			if (!level.gameMode.empty()) {
				options.gameMode = level.gameMode;
			}
			continue;
		}
		if (!session.nextMap || session.playlist.empty() || g_stopServer) {
			return result;
		}
		session.nextMap = false;
		if (session.admin) {
			// The server's map list (ServerAdmin::nextRound).
			const net::MapListEntry next = session.admin->nextRound();
			const auto map = serverMap(session, next);
			if (!map) {
				std::fprintf(stderr, "next map %s (%s) is not installed\n", next.level.c_str(), next.gameMode.c_str());
				return 1;
			}
			options.level = map->level;
			options.gameMode = map->gameMode;
			options.mapSize = map->size;
			std::printf("next map: %s (%s, %d), map list entry %d of %d\n", options.level.c_str(), options.gameMode.c_str(),
				options.mapSize, session.admin->maps.current() + 1, session.admin->maps.count());
			continue;
		}
		if (++session.roundsOnMap >= session.roundsPerMap) {
			session.roundsOnMap = 0;
			session.current = (session.current + 1) % session.playlist.size();
		}
		const dice::hfe::menu::MenuMap& map = session.playlist[session.current];
		options.level = map.level;
		options.gameMode = map.gameMode;
		options.mapSize = map.size;
		if (session.startedGame) {
			// This map's own count (playersForMap): the last one's may be the AI
			// scripts' (BotSettings::startSingleplay).
			const dice::hfe::menu::MapPlayers players = dice::hfe::menu::playersForMap(*session.startedGame, map.size);
			options.bots = players.bots;
			if (options.director && (session.startedGame->botsIncludeHumans || session.startedGame->playerTarget > 0)) {
				++options.bots; // --director: the spectator's place goes to a bot too
			}
			options.maxPlayers = players.maxPlayers;
		}
		std::printf("next map: %s (%s, %d)\n", options.level.c_str(), options.gameMode.c_str(), options.mapSize);
	}
}

namespace {

int runRemoteConsole(const Options& options)
{
	// --rcon host[:port] [--rcon-password p] [--rcon-command "..."]...:
	// the greeting, the seeded login, then each command through "exec".
	const size_t colon = options.rcon.find(':');
	const std::string address = options.rcon.substr(0, colon);
	const uint16_t port = colon == std::string::npos ? 4711 : static_cast<uint16_t>(std::atoi(options.rcon.c_str() + colon + 1));
	net::RemoteConsoleClient rcon;
	std::string error;
	if (!rcon.connect(address, port, 5, &error)) {
		std::fprintf(stderr, "%s:%u: %s\n", address.c_str(), port, error.c_str());
		return 1;
	}
	std::printf("%s\n", rcon.greeting().c_str());
	std::string reply;
	if (!rcon.login(options.rconPassword, &reply)) {
		std::fprintf(stderr, "%s", reply.empty() ? "no answer to the login\n" : reply.c_str());
		return 1;
	}
	std::printf("%s", reply.c_str());
	for (const std::string& command : options.rconCommands) {
		if (!rcon.exec(command, reply)) {
			std::fprintf(stderr, "%s: no answer\n", command.c_str());
			return 1;
		}
		std::printf("> %s\n%s", command.c_str(), reply.c_str());
	}
	return 0;
}

// A movie's file: a queued name ("Movies\\EA.bik") under the mod, or a
// bare name ("Intro") as Movies/<name>.bik; matched without case.
std::string moviePath(const Options& options, std::string file)
{
	std::replace(file.begin(), file.end(), '\\', '/');
	if (file.find('/') == std::string::npos && file.find('.') == std::string::npos) {
		file = "Movies/" + file + ".bik";
	}
	const std::filesystem::path given(file);
	if (given.is_absolute() || std::filesystem::exists(given)) {
		return file;
	}
	return host::findFileNoCase(options.gameDir + "/" + options.modPath + "/" + file);
}

#if BF2142_HAS_RENDERER
// Plays the queued movies in the window, as the main loop does (0x0040bd90,
// 0x00408680): each in turn, one that won't open dropped, to its end or
// to Esc when its mode lets it. False when the window was closed.
bool playMovies(Window& window, dice::hfe::movie::MovieQueue& queue, const Options& options)
{
	while (!queue.empty()) {
		const dice::hfe::movie::QueuedMovie movie = queue.takeNext();
		dice::hfe::movie::MovieDecoder decoder;
		std::string error;
		if (!decoder.open(moviePath(options, movie.file), &error)) {
			std::printf("movie %s: %s\n", movie.file.c_str(), error.c_str());
			continue;
		}
		std::printf("movie %s: %dx%d, %.1f s%s\n", movie.file.c_str(), decoder.width(), decoder.height(), decoder.duration(),
			movie.skippable() ? " (Esc skips)" : "");
		Window::MovieScreen screen(window);
		dice::hfe::movie::VideoFrame shown, next;
		bool more = decoder.nextFrame(next);
		const auto start = std::chrono::steady_clock::now();
		while (more || !shown.rgba.empty()) {
			const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
			while (more && next.time <= now) {
				std::swap(shown, next);
				more = decoder.nextFrame(next);
			}
			screen.queueAudio(decoder.takeAudio(), decoder.sampleRate());
			if (!screen.frame(shown.rgba.empty() ? nullptr : shown.rgba.data(), shown.width, shown.height)) {
				return false;
			}
			if (screen.escape() && movie.skippable()) {
				break;
			}
			if (!more && screen.audioQueued() <= 0.0) {
				break; // the picture and the sound are over
			}
		}
	}
	return true;
}
#endif

// --openspy-emulator: OpenSpy's services on 127.0.0.1 (Net/OpenSpyEmulator.h)
// at their usual ports, until Ctrl+C (or --simulate N seconds).
int runOpenSpyEmulator(const Options& options)
{
	std::setvbuf(stdout, nullptr, _IOLBF, 0);
	net::OpenSpyEmulatorOptions e;
	const net::OnlineEndpoints ports = net::localEndpoints();
	e.feslPort = ports.fesl.port;
	e.gpcmPort = ports.gpcm.port;
	e.masterPort = ports.master.port;
	e.stellaPort = ports.stella.port;
	e.cdkeyPort = ports.cdkey.port;
	long id = 1001;
	std::vector<std::string> accounts = options.emulatorAccounts;
	if (accounts.empty()) {
		const net::OnlineCredentials& c = net::onlineConfig().credentials;
		accounts.push_back(c.complete() ? c.account + ":" + c.password + "@" + (c.soldier.empty() ? c.account : c.soldier)
										: "tester:secret@Tester");
	}
	for (const std::string& spec : accounts) {
		e.accounts.push_back(net::OpenSpyEmulator::account(spec, id, id * 1000));
		++id;
	}
	e.cdKeys = options.emulatorCdKeys;
	std::vector<std::string> servers = options.emulatorServers;
	if (servers.empty()) {
		servers.push_back("127.0.0.1:17567:29900");
	}
	for (const std::string& spec : servers) {
		net::ServerEntry server;
		const size_t a = spec.find(':');
		const size_t b = a == std::string::npos ? std::string::npos : spec.find(':', a + 1);
		server.ip = spec.substr(0, a);
		const std::string gamePort = a == std::string::npos ? "17567" : spec.substr(a + 1, b == std::string::npos ? std::string::npos : b - a - 1);
		server.port = static_cast<uint16_t>(b == std::string::npos ? 29900 : std::atoi(spec.c_str() + b + 1));
		server.fields = {{"hostname", "local test server"}, {"gamever", "1.51"}, {"mapname", ""}, {"gametype", "gpm_cq"},
			{"numplayers", "0"}, {"maxplayers", "32"}, {"password", "0"}, {"hostport", gamePort}};
		e.servers.push_back(server);
	}
	net::OpenSpyEmulator emulator;
	emulator.onLog = [](const std::string& line) { std::printf("emulator: %s\n", line.c_str()); };
	std::string error;
	if (!emulator.start(e, &error)) {
		std::fprintf(stderr, "%s\n", error.c_str());
		return 1;
	}
	const net::OnlineEndpoints at = emulator.endpoints();
	std::printf("OpenSpy emulator on 127.0.0.1: FESL %u (plain TCP), GP %u, master %u, stats %u (HTTP), CD key %u (UDP)\n",
		at.fesl.port, at.gpcm.port, at.master.port, at.stella.port, at.cdkey.port);
	for (const net::EmulatorAccount& a : e.accounts) {
		std::printf("  account %s, soldiers:", a.name.c_str());
		for (const net::EmulatorSoldier& s : a.soldiers) {
			std::printf(" %s (profile %ld)", s.nick.c_str(), s.profileId);
		}
		std::printf("\n");
	}
	std::fflush(stdout);
	const auto started = std::chrono::steady_clock::now();
	while (options.simulate <= 0 || std::chrono::steady_clock::now() - started < std::chrono::seconds(options.simulate)) {
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
	}
	emulator.stop();
	return 0;
}

int runMovieCommand(const Options& options)
{
	// --movie <file> [--screenshot out.png --movie-seconds t]
	dice::hfe::movie::MovieDecoder decoder;
	std::string error;
	const std::string path = moviePath(options, options.movie);
	if (!decoder.open(path, &error)) {
		std::fprintf(stderr, "%s\n", error.c_str());
		return 1;
	}
	std::printf("%s: %dx%d, %.2f fps, %.1f s, %s\n", path.c_str(), decoder.width(), decoder.height(), decoder.frameRate(),
		decoder.duration(), decoder.hasAudio() ? (std::to_string(decoder.sampleRate()) + " Hz stereo").c_str() : "no sound");
#if BF2142_HAS_RENDERER
	if (!options.screenshot.empty()) {
		dice::hfe::movie::VideoFrame frame;
		size_t samples = 0;
		int frames = 0;
		while (decoder.nextFrame(frame) && frame.time + 1e-6 < options.movieSeconds) {
			samples += decoder.takeAudio().size() / 2;
			++frames;
		}
		std::printf("frame %d at %.2f s (%zu sound samples before it)\n", frames, frame.time, samples);
		return saveMovieFrame(frame.rgba.data(), frame.width, frame.height, 1280, 720, options.screenshot) ? 0 : 1;
	}
	auto window = Window::open(1280, 720);
	if (!window) {
		return 1;
	}
	window->setScript(options.inputScript);
	dice::hfe::movie::MovieQueue queue;
	queue.playMovie(options.movie, 0);
	decoder.close();
	return playMovies(*window, queue, options) ? 0 : 0;
#else
	std::fprintf(stderr, "built without the renderer: nothing to show the movie in\n");
	return 1;
#endif
}

std::optional<dice::hfe::menu::MenuMap> serverMap(const Session& session, const net::MapListEntry& entry)
{
	const auto same = [](const std::string& a, const std::string& b) {
		return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
			return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
		});
	};
	std::optional<dice::hfe::menu::MenuMap> found;
	for (const dice::hfe::menu::MenuMap& map : session.installedMaps) {
		if (!same(map.level, entry.level) || !same(map.gameMode, entry.gameMode)) {
			continue;
		}
		if (!found || map.size == entry.size) {
			found = map; // the size asked for, else the first the mode has
		}
	}
	return found;
}

void loadLocalFriendlyFire(const Options& options, Session& session)
{
	// 0x0048f490 runs a named profile's file, not Default's (sv.save's own).
	std::string profileFile;
	if (const std::string& dir = session.settings.directory(); !dir.empty() && session.settings.profile() != "Default") {
		profileFile = dir + "/" + session.settings.profile() + "/ServerSettings.con";
	}
	host::loadLocalFriendlyFire(session.localSettings, options.configFile, options.gameDir + "/" + options.modPath, options.overlayPath,
		profileFile, session.startedGame ? session.startedGame->friendlyFire : std::nullopt);
}

bool setupServer(Options& options, Session& session)
{
	// The files (0x00409950): +config / +mapList, else the mod's
	// Settings/ServerSettings.con and maplist.con; then the command line's
	// choices over them.
	auto admin = std::make_unique<host::ServerAdmin>();
	admin->settings.configFile = options.configFile;
	admin->maps.configFile = options.mapListFile;
	admin->setDefaultFiles(options.gameDir + "/" + options.modPath, options.overlayPath);
	session.installedMaps = scanMenuMaps(options);
	const Session* installed = &session;
	admin->maps.validate = [installed](const net::MapListEntry& entry, std::string& error) {
		if (serverMap(*installed, entry)) {
			return true;
		}
		error = "map not found: " + entry.level + " gameMode: " + entry.gameMode;
		return false;
	};
	Console console;
	admin->registerConsole(console);
	const bool settings = admin->loadSettings(console);
	std::printf("server settings %s%s\n", admin->settings.configFile.c_str(), settings ? "" : " (not found: the defaults)");
	admin->loadBanList(console);
	if (!session.playlist.empty() || !options.level.empty()) {
		// --maps or +level: those maps, not the map list file's.
		admin->maps.clear();
		if (session.playlist.empty()) {
			session.playlist.push_back({options.level, options.gameMode, options.mapSize});
		}
		for (const dice::hfe::menu::MenuMap& map : session.playlist) {
			std::string error;
			if (!admin->maps.append({map.level, map.gameMode, map.size}, &error)) {
				std::fprintf(stderr, "could not add to maplist. %s\n", error.c_str());
			}
		}
	} else if (admin->loadMapList(console)) {
		std::printf("map list %s: %d maps\n", admin->maps.configFile.c_str(), admin->maps.count());
	}
	if (admin->maps.count() == 0) {
		std::fprintf(stderr, "no maps to host (+level, --maps or %s)\n", admin->maps.configFile.c_str());
		return false;
	}
	net::ServerSettings& sv = admin->settings;
	if (options.hostPortGiven) {
		sv.serverPort = options.hostPort;
	}
	if (options.queryPortGiven) {
		sv.gameSpyPort = options.queryPort;
	}
	if (options.timeLimitGiven) {
		sv.timeLimit = options.timeLimit;
	}
	options.hostPort = static_cast<uint16_t>(sv.serverPort);
	options.queryPort = static_cast<uint16_t>(sv.gameSpyPort);
	options.timeLimit = sv.timeLimit;
	options.ticketRatio = sv.ticketRatioInForce(); // 0x00430fa0: 100 ranked
	options.scoreLimit = sv.scoreLimit;
	options.maxPlayers = sv.maxPlayers;
	if (options.botSkill < 0) {
		options.botSkill = sv.botSkill;
	}
	session.roundsPerMap = std::max(sv.roundsPerMap, 1);
	session.playlist.clear();
	for (const net::MapListEntry& entry : admin->maps.entries()) {
		if (const auto map = serverMap(session, entry)) {
			session.playlist.push_back(*map);
		}
	}
	if (session.playlist.empty()) {
		std::fprintf(stderr, "none of the map list's maps is installed\n");
		return false;
	}
	if (options.dedicated) {
		if (options.simulate > 0) {
			session.serverTicksLeft = static_cast<long>(options.simulate) * 30;
		}
		std::signal(SIGINT, stopServer);
		std::signal(SIGTERM, stopServer);
	}
	std::printf("%s server \"%s\": %d maps, %d rounds a map, port %d, query port %d, admin script %s\n",
		options.dedicated ? "dedicated" : "hosted", sv.serverName.c_str(), admin->maps.count(), session.roundsPerMap,
		sv.serverPort, sv.gameSpyPort, sv.adminScript.empty() ? "none" : sv.adminScript.c_str());
	session.admin = std::move(admin);
	return true;
}

// One level's round (after the menu, when it runs first). Every manager
// lives here, so the next map starts from nothing.
int runGame(Options& options, Session& session)
{
	// A joined game's player hasn't spawned yet: no killed lines until he
	// has lived (killedInfoShown). T5: joined, the server's spawn tick 14 s
	// ahead, and the HUD said "you were killed".
	g_initialDeploymentPending = session.client != nullptr;
	g_spawnScreenHidden = false;
	g_deploymentOpen = false;
	io::FileManager files;
	files.setRootPath(options.gameDir);
	files.addSearchPath(options.modPath);
	if (options.modPath != "mods/bf2142") {
		files.addSearchPath("mods/bf2142"); // loose base-game files not replaced by the mod
	}

	Console console(&files);
	// The ~ window (MainConsole's print buffer and typed line); its keys are fed in by the game input below.
	ConsoleWindow consoleWindow;
	std::string consoleTyped; // the frame's typed characters (the exe's WM_CHAR ring, 0x00401000)
	std::map<std::string, int> errors;
	console.setScriptOutput(true, true);
	console.setPrintHandler([&](const std::string& text) {
		if (text.compare(0, 7, "Error: ") == 0) {
			// "Error: <message> (<file>:<line>: <text>)": count by message.
			++errors[text.substr(7, text.find(" (") - 7)];
		} else {
			consoleWindow.print(text); // scripts' errors stay out of the window: retail's are silent
		}
		if (options.verbose || text.compare(0, 7, "Error: ") != 0) {
			std::printf("%s\n", text.c_str());
		}
	});

	bindMethod(console, "fileManager.mountArchive", ConsoleAccess::Anyone,
		[&files](std::string archive, std::string mountPoint, bool) { files.mountArchive(archive, mountPoint); }, 2);

	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	templates.setCurrentFileProvider([&console] { return console.currentFile(); });
	world::registerWorldConsoleMethods(console, templates, objects);
	geom::GeometryTemplateManager geometries;
	geom::registerGeometryConsoleMethods(console, geometries);
	physics::CollisionTemplateManager collisionTemplates;
	physics::registerCollisionConsoleMethods(console, collisionTemplates);
	physics::MaterialManager materials;
	physics::registerMaterialConsoleMethods(console, materials);
	terrain::HeightmapCluster heightmaps;
	terrain::registerTerrainConsoleMethods(console, heightmaps, files);
	std::optional<terrain::TerrainData> terrainData;
	terrain::registerTerrainDataConsoleMethods(console, files, terrainData);
	scene::LightSettings lights;
	scene::registerLightConsoleMethods(console, lights);
	scene::SkySettings sky;
	scene::registerSkyConsoleMethods(console, sky);
	scene::WaterSettings water;
	scene::registerWaterConsoleMethods(console, water);
	scene::RainSettings rain;
	scene::registerRainConsoleMethods(console, rain);
	scene::RendererSettings rendererSettings;
	scene::registerRendererConsoleMethods(console, rendererSettings);
	scene::EnhancedSettings enhancedSettings;
	enhancedSettings.enabled = options.enhanced;
	scene::registerEnhancedConsoleMethods(console, enhancedSettings);
	// enhanced.singleplayAllModes and enhanced.singleplayBotCount for the
	// menu's singleplayer page. The menu outlives these settings, so its
	// checks go as runGame returns.
	const auto menuAllModes = [&enhancedSettings] { return enhancedSettings.enabled && enhancedSettings.singleplayAllModes; };
	const auto menuBotCount = [&enhancedSettings] { return enhancedSettings.enabled && enhancedSettings.singleplayBotCount; };
	struct MenuAllModesReset {
		Session& session;
		~MenuAllModesReset()
		{
			if (session.menuBindings) {
				session.menuBindings->singleplayAllModes = nullptr;
				session.menuBindings->singleplayBotCount = nullptr;
			}
		}
	} menuAllModesReset {session};
	// The launcher's Enhanced options, before the audio, the renderer and the
	// bots read them (--console runs only once a round has started).
	for (const std::string& line : options.enhancedSettings) {
		std::string output;
		console.execute(line, output);
	}
	// The post-production, the dynamic shadows and the hemi maps (RendDX9).
	scene::PostProductionSettings postSettings;
	scene::registerPostProductionConsoleMethods(console, postSettings);
	scene::ShadowSettings shadowSettings;
	scene::registerShadowConsoleMethods(console, shadowSettings);
	scene::HemiMapSettings hemiSettings;
	scene::registerHemiMapConsoleMethods(console, hemiSettings);
	// The particle systems' manager, the wind, the video quality levels and
	// the cold breath (scene/EffectSettings.h).
	scene::ParticleSystemSettings particleSettings;
	scene::registerParticleSystemConsoleMethods(console, particleSettings);
	scene::WindSettings windSettings;
	scene::registerWindConsoleMethods(console, windSettings);
	scene::QualitySettings qualitySettings;
	scene::registerQualityConsoleMethods(console, qualitySettings);
	scene::ColdBreathSettings coldBreath;
	scene::registerColdBreathConsoleMethods(console, coldBreath);
	// The overgrowth's rows (Overgrowth.con; scene/OvergrowthSettings.h).
	scene::OvergrowthSettings overgrowthSettings;
	scene::registerOvergrowthConsoleMethods(console, overgrowthSettings);

	// Sound, as 0x007fcd50: the engine from getSoundEngine() reading files
	// through the virtual file system, wrapped by the game's sound manager.
	sound::VfsSoundFileSystem soundFiles(files);
	sound::ISoundEngine* soundEngine = options.sound ? sound::getSoundEngine() : nullptr;
#if defined(_WIN32)
	// Native 64-bit Windows cannot load retail's 32-bit BF2OpenAL.dll.
	constexpr const char* defaultAudioProvider = "3"; // Default Device / System OpenAL
#else
	constexpr const char* defaultAudioProvider = "0";
#endif
	if (soundEngine) {
		soundEngine->setFileSystem(&soundFiles);
		sound::setEnhancedAudio(enhancedSettings.enabled); // HRTF and filters: read when the provider opens
		if (soundEngine->initialize(2, defaultAudioProvider, 32) != 0) {
			std::printf("sound: engine initialisation failed, continuing without sound\n");
			sound::shutdownSoundEngine();
			soundEngine = nullptr;
		}
	}
	sound::SoundManager sounds(soundEngine, templates);
	sounds.registerTemplateType();
	if (enhancedSettings.enabled && soundEngine) {
		templates.onMissingSound = [&sounds](world::ObjectTemplate& created) { sounds.applyEventDefaults(created); };
	}
	sound::registerSoundConsoleMethods(console, sounds);
	// The game logic's voice messages (0x004cdab0: made once the level has
	// set the teams' languages) and the objects' sounds (GameAudio.h).
	sound::VoiceMessages voices(sounds);
	sound::registerVoiceMessageConsoleMethods(console, voices);
	sound::GameSounds gameSounds(sounds);

	// Engine constants: symbols/<module>.constants.csv next to each API table.
	for (const std::string& table : options.apiTables) {
		const size_t suffix = table.rfind(".console.csv");
		if (suffix == std::string::npos) {
			continue;
		}
		std::ifstream in(table.substr(0, suffix) + ".constants.csv");
		std::string line;
		std::getline(in, line); // header
		while (std::getline(in, line)) {
			const size_t comma = line.find(',');
			if (comma != std::string::npos) {
				console.registerConstant(line.substr(0, comma), line.substr(comma + 1));
			}
		}
	}
	// The HUD, built by Menu/HUD/HudSetup/HudSetupMain.con.
	hud::HudManager hudManager([&files](const std::string& path, std::string& text) {
		std::vector<uint8_t> data;
		if (!files.readFile(path, data)) {
			return false;
		}
		text.assign(data.begin(), data.end());
		return true;
	});
	hud::registerHudConsoleMethods(console, hudManager);
	// The vehicles' warnings, the help pop-ups and their voices (HudAlerts.h).
	dice::hfe::menu::registerWarningHudMethods(console, templates);
	dice::hfe::menu::WarningHud warningHud;
	dice::hfe::menu::HelpPopups helpPopups;
	helpPopups.bind(console);
	dice::hfe::menu::DogTags dogTags; // the knife kills' tags (HudAlerts.h)
	dice::hfe::menu::ImportantMessage importantMessage; // the radio's "_important" lines (HudAlerts.h)
	g_itemSelection.bind(console);
	bindMethod(console, "IngameHelp.showIngameHelp", ConsoleAccess::Anyone,
		[&helpPopups, &hudManager](std::string text, float seconds) { helpPopups.showText(hudManager, text, seconds); });
	g_tagIcons.bind(console);
	g_tagIcons.textureSize = [&files](const std::string& texture, int& width, int& height) {
		std::vector<uint8_t> data;
		if (!files.readFile(texture, data) || data.size() < 20) {
			return false;
		}
		height = static_cast<int>(data[12] | data[13] << 8 | data[14] << 16 | data[15] << 24);
		width = static_cast<int>(data[16] | data[17] << 8 | data[18] << 16 | data[19] << 24);
		return true;
	};
	g_hudSound = [&sounds](const std::string& sound) { sounds.playSound(sound); };
	// The warning tones through the sound layer (by sound name), the help
	// voices through its voice messages (VoiceMessages::playHelp).
	warningHud.setSoundHook([&sounds](const std::string& sound, bool start) {
		start ? sounds.playSound(sound) : sounds.stopSound(sound);
	});
	helpPopups.setVoiceHook([&voices](const std::string& key) { voices.playHelp(key); });
	// A help key shown goes on GeneralSettings' played list (saved with
	// General.con; the settings object chains back to helpPopups).
	helpPopups.onPlayed = [&console, &session](const std::string& key) {
		std::string output;
		console.execute("GeneralSettings.setPlayedVOHelp " + dice::hfe::menu::quotedConsoleArgument(key), output);
		session.settings.saveGeneral(); // remembered across launches
	};
	// The player's controls (Settings/Controls.con builds the maps once;
	// the controls page's changes stay for the next maps).
	input::ControlMaps& controls = session.controls;
	input::registerControlMapConsoleMethods(console, controls);
	session.menuHost.scroller = &session.menu.scroller();
	dice::hfe::menu::registerMenuHostConsole(console, session.menuHost);
	// Localized text (0x00405360: Localization/strings.csv in the
	// registry's Language, here --language, kept as GSLanguage; English
	// when the file has no such column; the game reads no other file).
	// The fonts follow it (hud::language: Fonts/<language>/).
	io::Localization localization;
	{
		std::vector<uint8_t> data;
		if (files.readFile("Localization/strings.csv", data)) {
			std::string language = options.language;
			if (!localization.load(data, language)) {
				language = "English";
				localization.load(data, language);
			}
			hud::setLanguage(language);
		}
	}
	// The texts' "#PISprint#" and "#GIYes#" as the keys bound to them
	// (0x00752b70).
	const auto localizeWithKeys = [&localization, &controls](const std::string& id) {
		std::string text = localization.text(id);
		if (text.find("#PI") != std::string::npos || text.find("#GI") != std::string::npos) {
			text = controls.withKeyNames(text, [&localization](const std::string& key) { return localization.text(key); },
				g_playerControlMap);
		}
		return text;
	};
	hudManager.setLocalizer(localizeWithKeys);
	g_localize = localizeWithKeys;
	helpPopups.setLocalizer(localizeWithKeys);
	dogTags.setLocalizer(localizeWithKeys);
	setupScoreboard(hudManager);
	// The comm roses, filled by the HUD's Communication scripts (HudMenusComm.h).
	dice::hfe::menu::CommRoses commRoses(hudManager);
	commRoses.setLocalizer([&localization](const std::string& id) { return localization.text(id); });
	commRoses.bind(console, [&console](const std::string& line) {
		std::string output;
		console.execute(line, output);
	});

	game::GameLogic gameLogic;
	game::registerGameLogicConsoleMethods(console, gameLogic);
	// The level's combat areas (CombatArea.*): the Titans keep inside them.
	game::CombatAreas combatAreas;
	dice::hfe::menu::CombatAreaLayer combatAreaLayer; // the minimap's (HudCombatArea.h)
	game::registerCombatAreaConsoleMethods(console, combatAreas);
	gameLogic.mapSize = options.mapSize;

	// The bots' settings (AI/AIBehaviours.ai, AI/AIDefault.ai).
	game::BotSettings botSettings;
	// The AI's random numbers, made at its start before the scripts
	// (0x10001740 -> 0x100309a0): seeded from the clock, but for
	// --simulate's measured rounds (Bots.h, botRandomSeed).
	botSettings.random = ai::Random::seeded(game::botRandomSeed(options.simulate <= 0));
	botSettings.enhanced = &enhancedSettings.enabled;
	botSettings.botRecovery = &enhancedSettings.botRecovery;
	botSettings.botMovement = &enhancedSettings.botMovement;
	botSettings.botTitan = &enhancedSettings.botTitan;
	botSettings.botOffMesh = &enhancedSettings.botOffMesh;
	botSettings.botAsyncPaths = &enhancedSettings.botAsyncPaths;
	botSettings.botCommander = &enhancedSettings.botCommander;
	botSettings.botPilots = &enhancedSettings.botPilots;
	botSettings.botLoneSeat = &enhancedSettings.botLoneSeat;
	botSettings.botThreat = &enhancedSettings.botThreat;
	botSettings.botTitanRepair = &enhancedSettings.botTitanRepair;
	botSettings.cornerSteer = &enhancedSettings.cornerSteer;
	game::registerBotConsoleMethods(console, botSettings);
	// NetworkableInfo.* (Objects/Common/Networkables.con): the ghosts' infos.
	host::registerNetworkableInfoConsoleMethods(console);
	// Ranks (rankSettings.setRank; Settings/RankSettings.con, 0x0043ac80).
	stats::registerRankConsoleMethods(console);
	// The kits' unlock properties the unlock ids come from (also without --api).
	world::registerUntypedTemplateProperties(console, templates,
		{"unlockIndex", "unlockLevel", "unlockBranch", "detonation.useMMOnEndEffect"});

	anim::AnimationSystems animationSystems(
		[&files](const std::string& path, std::vector<uint8_t>& data) { return files.readFile(path, data); });
	anim::registerAnimationConsoleMethods(console, animationSystems);

	// bf2Engine.playMovie (0x004082a0): Init.con queues the start-up
	// movies, the first time it runs.
	session.movies.dedicated = options.dedicated;
	session.movies.northAmerica = dice::hfe::movie::MovieQueue::userInNorthAmerica();
	bindMethod(console, "bf2Engine.playMovie", ConsoleAccess::Anyone, [&session](std::string file, int mode) {
		if (!session.moviesQueued) {
			session.movies.playMovie(file, mode);
		}
	});
	// --host: sv.*, maplist.*, admin.* on the server's configuration
	// (ServerAdmin.h); "quit" ends a dedicated server.
	if (session.admin) {
		session.admin->registerConsole(console);
		if (options.dedicated) {
			console.setExitHandler([] { g_stopServer = true; });
		}
	} else {
		host::registerServerSettingsConsole(console, session.localSettings);
	}
	const auto commandLineSettings = [&options, &console] { // +sv.<setting> <value>
		for (const std::string& line : options.serverSettings) {
			std::string output;
			console.execute(line, output);
		}
	};
	commandLineSettings();
	// The settings and profile objects (after the systems that bind some of
	// their methods themselves: help pop-ups, bloom, shadows).
	session.settings.registerConsole(console);
	session.settings.onChange = [&hudManager, &session](const std::string& key) {
		// GeneralSettings.setCrosshairColor r g b a (0..255): the HUD's
		// crosshair colour variables, as game.setCrossHairColor sets them.
		if (key == "GeneralSettings.CrosshairColor") {
			float c[4] = {255, 255, 255, 255};
			std::sscanf(session.settings.get(key).c_str(), "%f %f %f %f", &c[0], &c[1], &c[2], &c[3]);
			const char* names[] = {"CrossHairColorRed", "CrossHairColorGreen", "CrossHairColorBlue", "CrossHairColorAlpha"};
			for (int i = 0; i < 4; ++i) {
				hudManager.set(names[i], std::clamp(c[i] / 255.0f, 0.0f, 1.0f));
			}
		}
		// The HUD page's other values, as GeneralSettings' slot 6
		// (0x0049bad0) hands them to the HUD: MapStatic is "not
		// minimapRotate" (+0x74, 0x0079a0a0, the map's event 10 then reads
		// it, 0x00779890), and MenuBackgroundAlpha, MenuMapAlpha and
		// MenuMapIconAlpha the HUD, minimap and map icon alphas (+0x48,
		// +0x78, +0x7c) over 255.
		if (key == "GeneralSettings.MinimapRotate") {
			hudManager.set("MapStatic", session.settings.number(key, 1) != 0 ? 0 : 1);
		}
		static const std::pair<const char*, const char*> kAlphas[] = {
			{"GeneralSettings.HUDTransparency", "MenuBackgroundAlpha"},
			{"GeneralSettings.MinimapTransparency", "MenuMapAlpha"},
			{"GeneralSettings.MapIconAlphaTransparency", "MenuMapIconAlpha"},
		};
		for (const auto& [setting, variable] : kAlphas) {
			if (key == setting) {
				hudManager.set(variable, std::clamp(static_cast<float>(session.settings.number(key, 255)) / 255.0f, 0.0f, 1.0f));
			}
		}
	};
	StubMethods stubs;
	for (const std::string& table : options.apiTables) {
		std::printf("%d console methods stubbed from %s\n", stubs.load(console, table), table.c_str());
	}
	world::registerUntypedTemplateProperties(console, templates, stubs.untypedTemplateProperties());

	// Start-up scripts, in the original's order.
	const auto run = [&](const char* script, std::vector<std::string> args = {}) {
		std::string output;
		const bool ok = console.run(script, args, output);
		std::printf("run %-24s %s\n", script, ok ? "ok" : output.c_str());
	};
	run("ServerArchives.con");
	if (!options.dedicated) {
		run("ClientArchives.con");
	}
	files.setMountingAllowed(false);
	std::printf("%zu archives mounted\n", files.mountedArchiveCount());
	if (!options.dedicated) {
		run("Settings/Sound.con");
		run("Menu/MenuSounds.con");
	}
	run("Init.con");
	session.moviesQueued = true;
	run("Settings/RankSettings.con");
	// The game logic's start-up script (0x004cbea0 runs it on the game
	// logic's event 2): its "run Common/FreeCamera/Object.con" makes the
	// FreeCamera templates MultiPlayerFreeCamera and defaultCamera, the
	// first network-shared ids (0 and 1) before any level's. Left out,
	// every template id was 3 under a retail server's (with "sunlight",
	// below) and its CreateObjects named the wrong templates.
	run("GameLogicInit.con");
	// Remaster's widescreen HUD fix: its replacement PortedMenuShader.fx
	// multiplies every HUD vertex's x by fAspectComp (12/16) about the
	// screen's centre (the HUD in 4:3, pillarboxed), and its HudRotation.con
	// moves the side pieces out by 120. Native doesn't run the .fx; the HUD
	// pass and its pointer mapping apply the same scale (LevelSources::hudXScale).
	float hudXScale = 1.0f;
	bool hudfixMarkers = false; // its alpha-0.01 markers (LevelSources::hudfixMarkers)
	if (std::string menuShader; files.readText("Shaders/PortedMenuShader.fx", menuShader)
		&& menuShader.find("fAspectComp = 12.0/16.0") != std::string::npos) {
		hudXScale = 12.0f / 16.0f;
		hudfixMarkers = true;
		std::printf("native HUD: Direct3D widescreen patch, x scaled by 12/16\n");
	}
	run("Menu/HUD/HudSetup/HudSetupMain.con");
	// Explicit repair of the shipped layout; retail also draws these siblings
	// in authored order. Do not promote all HUD text or alter ready state.
	hudManager.repairSupplyLabelOrder();
	// enhanced.hudWidescreen: the same 4:3 HUD for a mod without the patch,
	// squeezed for the window's own aspect, with its sides and gunner frames
	// laid out to match (hud::widescreenLayout: the hudfix's 12/16, 120 and
	// -134..1233 at 16:9). The window hands its size over each frame it
	// draws (viewer.windowSize), so a resize re-lays the HUD. The commander
	// screen, which Remaster also re-cut into left/right/middle, stays
	// centred. With the hudfix installed its fixed 16:9 layout stands.
	const bool hudWidescreen = enhancedSettings.enabled && enhancedSettings.hudWidescreen && hudXScale == 1.0f;
	hud::WidescreenLayout hudWidescreenApplied; // the authored HUD to start
	if (hudWidescreen) {
		std::printf("native HUD: enhanced widescreen, x scaled for the window's aspect\n");
	}
	// The name tags' icons and bars (the HUD manager's set-up, 0x0075cfa0).
	run("Menu/Nametag/nametags.con");
	if (!options.dedicated) {
		// The player profile's options (the crosshair colour among them).
		hudManager.set("CrossHairColorAlpha", 1);
		run("Settings/Profiles/Default/GeneralOptions.con");
		// A profile's controls: its Controls.con (0x0048f490 runs it after the
		// maps' reset), else the keys kept before profiles had them, else the
		// game's.
		const auto loadControls = [&controls, &console, &run](const std::string& profileFile) {
			controls.clear();
			for (const std::string& path : {profileFile, controlsFile()}) {
				std::ifstream saved(path);
				if (path.empty() || !saved) {
					continue;
				}
				std::string output;
				for (std::string line; std::getline(saved, line);) {
					console.execute(line, output, ConsoleAccess::Anyone);
				}
				std::printf("controls from %s\n", path.c_str());
				return;
			}
			run("Settings/Controls.con");
		};
		const auto profileControls = [&session](const std::string& folder) {
			const std::string& dir = session.profiles.directory();
			return dir.empty() || folder.empty() ? std::string() : (std::filesystem::path(dir) / folder / "Controls.con").string();
		};
		session.profiles.onLoad = [&session, &console, loadControls, profileControls](const std::string& folder) {
			if (session.settings.load(console)) {
				std::printf("settings from %s/%s\n", session.settings.directory().c_str(), folder.c_str());
			}
			loadControls(profileControls(folder));
		};
		session.profiles.onSaveControls = [&controls, profileControls](const std::string& folder) {
			const std::string path = profileControls(folder);
			if (!controls.maps().empty() && !path.empty()) {
				std::ofstream(path) << controls.script();
			}
		};
		session.profiles.onResetControls = [&controls, &run] {
			controls.clear();
			run("Settings/Controls.con");
		};
		// The profile's settings files (Global.con, Profile.con, General.con,
		// Audio.con, Video.con, Usersettings.con), as the original runs them
		// after the defaults; later maps keep the values. At start-up the
		// original loads Default (0x0048fc30, made when missing); the rewrite
		// then takes Global.con's default user, the profile last logged in,
		// so that a run without the menu has its options (the menu's login
		// selects the soldier's own again).
		if (!session.settingsLoaded) {
			session.settingsLoaded = true;
			const std::string dir = dice::hfe::menu::SettingsObjects::defaultDirectory();
			session.profiles.setDirectory(dir);
			session.profiles.ensureDefault();
			session.settings.setDirectory(dir, "Default");
			session.settings.load(console);
			std::string folder = session.settings.get("GlobalSettings.DefaultUser");
			std::error_code missing;
			if (folder.empty() || dir.empty() || !std::filesystem::exists(std::filesystem::path(dir) / folder / "Profile.con", missing)) {
				folder = "Default";
			}
			if (folder != "Default") {
				session.settings.resetProfile();
				session.settings.setDirectory(dir, folder);
			}
			session.profiles.onLoad(folder);
			loadLocalFriendlyFire(options, session); // +level's; a game the menu starts takes it again
			commandLineSettings();
		} else {
			if (controls.maps().empty()) {
				loadControls(profileControls(session.settings.profile()));
			}
			if (session.settings.get("GeneralSettings.CrosshairColor") != "255 255 255 255") {
				session.settings.onChange("GeneralSettings.CrosshairColor");
			}
			for (const char* key : {"GeneralSettings.MinimapRotate", "GeneralSettings.HUDTransparency",
					 "GeneralSettings.MinimapTransparency", "GeneralSettings.MapIconAlphaTransparency"}) {
				session.settings.onChange(key);
			}
		}
	}
	// Apply the profile before loading the remaining sound files. The
	// bootstrap initializes audio before the profile scripts are available.
	int appliedVoiceCount = 0;
	const auto applyAudioProfile = [&](const std::string& quality) {
		const int index = menu::audioQualityIndex(quality);
		const int voices = menu::audioVoiceCount(quality, session.settings.number("AudioSettings.ForceNumberOfVoices", 0));
		if (soundEngine->isInitialized() && soundEngine->qualityLevel() == index && appliedVoiceCount == voices) {
			return;
		}
		if (sounds.initialize(index, defaultAudioProvider, voices) != 0) {
			std::fprintf(stderr, "sound: failed to apply profile quality %s (index %d), %d voices\n", quality.c_str(), index, voices);
			return;
		}
		appliedVoiceCount = voices;
		std::printf("sound: profile quality %s (index %d), %d requested voices\n", quality.c_str(), index, voices);
	};
	if (soundEngine && session.settingsLoaded) {
		applyAudioProfile(session.settings.get("AudioSettings.SoundQuality"));
	}
	sounds.reloadSoundFiles();

	// The Flash menu (SwiffPlayer): the movie from Menu_server.zip, its
	// images from Menu_client.zip, its text through the localization.
	ui::Player& menu = session.menu;
	bool& menuQuit = session.menuQuit;
	std::optional<dice::hfe::menu::GameSetup>& startedGame = session.startedGame;
	// Over the game: from the start with --menu and +level, else on Esc.
	bool showMenu = !startedGame;
	if (!options.menu.empty()) {
		menu.setFileReader([&files, &options](const std::string& path, std::vector<uint8_t>& out) {
			// "/Levels/..." (map pictures) from the game's root, the rest
			// beside the movie.
			const bool found = path.rfind('/', 0) == 0 ? files.readFile(path.substr(1), out)
													  : files.readFile("Menu/External/FlashMenu/" + path, out);
			if (options.verbose || !found) {
				std::printf("menu reads %s: %s\n", path.c_str(), found ? "ok" : "missing");
			}
			return found;
		});
		menu.natives().setLocalizer([&localization](const std::string& key) { return localization.text(key); });
		bindMenuSounds(menu, sounds);
		// The scripts SwiffHost (slot 5, 0x004697c0: credits.con, once) and
		// MenuTeamManager (0x004957f0: menuTeams.con, gameModes.con) run.
		if (!session.menuScriptsRun) {
			session.menuScriptsRun = true;
			run("Menu/External/FlashMenu/credits.con");
			run("Menu/External/FlashMenu/menuTeams.con");
			run("Menu/External/FlashMenu/gameModes.con");
		}
		// The credits page: Logic.enableScroller (0x1003be40) and
		// setScrollSpeed (0x1003be90), SwiffHost slots 0x368 and 0x364.
		menu.natives().setFunction("dice.bf2.Logic", "enableScroller",
			[&session](ui::avm1::Interpreter&, const std::vector<ui::avm1::Value>& args) {
				session.menu.scroller().enable(!args.empty() && ui::avm1::toBoolean(args[0]));
				return ui::avm1::Value();
			});
		menu.natives().setFunction("dice.bf2.Logic", "setScrollSpeed",
			[&session](ui::avm1::Interpreter& vm, const std::vector<ui::avm1::Value>& args) {
				if (!args.empty()) {
					session.menu.scroller().setSpeed(static_cast<float>(vm.toNumber(args[0])));
				}
				return ui::avm1::Value();
			});
		// 0x100425c0: the fade speed setScrollFadeSpeed kept.
		menu.natives().setFunction("dice.bf2.Multiplay", "getScrollFadeSpeed",
			[&session](ui::avm1::Interpreter&, const std::vector<ui::avm1::Value>&) {
				return ui::avm1::Value(session.menu.scroller().fadeSpeed());
			});
		// The menu's music (not in an off-screen shot).
		if (options.screenshot.empty()) {
			for (const bool play : {true, false}) {
				menu.natives().setFunction("dice.bf2.Sound", play ? "playMenuMusic" : "stopMenuMusic",
					[&session, &sounds, &files, play](ui::avm1::Interpreter&, const std::vector<ui::avm1::Value>&) {
						// The Flash menu can remain loaded over a round (Esc).
						// Its music requests must not restart the menu track in battle.
						menuMusic(session.menuMusic, play && !session.startedGame, sounds, files);
						return ui::avm1::Value();
					});
			}
			// A new manager for each map: what played before is gone.
			session.menuMusic = 0;
			if (!startedGame) {
				menuMusic(session.menuMusic, true, sounds, files);
			} else {
				sounds.stopMusic(5.0f); // a game took over (0x00403370)
			}
		}
		// The menu's movies in their clips ("?titan_tutorial.bik"): through
		// the Bink decoder, unless the movies are off.
		if (options.movies) {
			// Its sound to the playback device while the menu is in a window
			// (RendDX9's Bink plays it itself, 0x1011e0d0).
			menu.setVideoOpener([&options, &session](const std::string& url) -> std::shared_ptr<ui::VideoSource> {
				dice::hfe::movie::MenuVideo::AudioSink sink;
#if BF2142_HAS_RENDERER
				if (session.window) {
					AudioOut* audio = &session.menuVideoAudio;
					sink.play = [audio](const std::vector<float>& samples, int rate) { audio->queue(samples, rate); };
					sink.stop = [audio] { audio->clear(); };
				}
#endif
				auto video = std::make_shared<dice::hfe::movie::MenuVideo>(std::move(sink));
				std::string error;
				const std::string path = moviePath(options, dice::hfe::movie::menuVideoFile(url));
				if (!video->open(path, &error)) {
					std::printf("menu movie %s: %s\n", url.c_str(), error.c_str());
					return nullptr;
				}
				std::printf("menu movie %s\n", url.c_str());
				return video;
			});
		}
	}
	// Voice chat's settings from the audio page (AudioSettings.Voip*; unset
	// ones keep their value).
	const auto applyVoiceSettings = [&session] {
		if (!session.voice || !session.menuBindings) {
			return;
		}
		const dice::hfe::menu::MenuBindings& settings = *session.menuBindings;
		dice::hfe::voip::VoiceSettings voice = session.voice->settings();
		voice.enabled = settings.setting("AudioSettings.VoipEnabled", voice.enabled) != 0;
		voice.playbackVolume = static_cast<float>(settings.setting("AudioSettings.VoipPlaybackVolume", voice.playbackVolume));
		voice.captureVolume = static_cast<float>(settings.setting("AudioSettings.VoipCaptureVolume", voice.captureVolume));
		voice.captureThreshold = static_cast<float>(settings.setting("AudioSettings.VoipCaptureThreshold", voice.captureThreshold));
		voice.boost = settings.setting("AudioSettings.VoipBoostEnabled", voice.boost) != 0;
		voice.pushToTalk = settings.setting("AudioSettings.VoipUsePushToTalk", voice.pushToTalk) != 0;
		session.voice->setSettings(voice);
	};
	// The options pages' applied values, now and whenever applied again:
	// the volumes and the window's size. AudioSettings' apply (0x00496830)
	// sets the master volume to 1, then the sound manager's groups (slot
	// 45, 0x007f9a80, clamps to 0..1): effectsVolume (+0xf8, console
	// property 0x00411bf4) to groups 0, 4 (first-person weapon sounds,
	// 0x005db760) and 3 (other menu sounds); musicVolume (+0xfc,
	// 0x00411cfb) to group 1 (the music and interface menu sounds,
	// 0x007fb2f0); helpVoiceVolume (+0x100, the page's VoiceOverVolume) to
	// group 2 (Sound/VoiceMessages.con's voice messages, 0x004d8f00). The
	// VOIP values go to Bf2VoipClient directly, not through groups.
	const auto applySettings = [&] {
		if (soundEngine && session.settingsLoaded) {
			const std::string quality = session.menuBindings
				? session.menuBindings->text("AudioSettings.SoundQuality")
				: session.settings.get("AudioSettings.SoundQuality");
			applyAudioProfile(quality);
		}
		if (!session.menuBindings) {
			// No menu: the profile's AudioSettings (Audio.con) as the audio
			// page's apply sets them (0x00496830).
			if (session.settingsLoaded && !options.dedicated) {
				const auto& objects = session.settings;
				sounds.setMasterVolume(1);
				for (const int group : {0, 4, 3}) {
					sounds.setVolumeForGroup(group, static_cast<float>(objects.number("AudioSettings.EffectsVolume", 1)));
				}
				sounds.setVolumeForGroup(1, static_cast<float>(objects.number("AudioSettings.MusicVolume", 1)));
				sounds.setVolumeForGroup(2, static_cast<float>(objects.number("AudioSettings.HelpVoiceVolume", 1)));
			}
			return;
		}
		applyVoiceSettings();
		const dice::hfe::menu::MenuBindings& settings = *session.menuBindings;
		// The HUD page's values to the HUD (0x0049bad0 runs on the apply).
		if (session.settings.onChange) {
			for (const char* key : {"GeneralSettings.CrosshairColor", "GeneralSettings.MinimapRotate", "GeneralSettings.HUDTransparency",
					 "GeneralSettings.MinimapTransparency", "GeneralSettings.MapIconAlphaTransparency"}) {
				session.settings.onChange(key);
			}
		}
		// The controls page's keys into the profile's Controls.con.
		if (session.profiles.onSaveControls) {
			session.profiles.onSaveControls(session.settings.profile());
		}
		const auto effects = static_cast<float>(settings.setting("AudioSettings.EffectsVolume", 1));
		sounds.setMasterVolume(1);
		for (const int group : {0, 4, 3}) {
			sounds.setVolumeForGroup(group, effects);
		}
		sounds.setVolumeForGroup(1, static_cast<float>(settings.setting("AudioSettings.MusicVolume", 1)));
		sounds.setVolumeForGroup(2, static_cast<float>(settings.setting("AudioSettings.VoiceOverVolume", 1)));
#if BF2142_HAS_RENDERER
		int width = 0, height = 0;
		// The video page's dynamic shadows (0 off .. 3 high) and bloom.
		shadowSettings.quality = std::clamp(static_cast<int>(settings.setting("VideoSettings.DynamicShadowsQuality", 2)), 0, 3);
		postSettings.useBloom = settings.setting("VideoSettings.BloomEnabled", 1) != 0;
		// The antialiasing: the world's sample count (LevelRenderer::draw).
		qualitySettings.antialiasingSamples = scene::antialiasingSampleCount(settings.text("VideoSettings.Antialiasing"));
		const std::string resolution = settings.text("VideoSettings.Resolution");
		if (session.window && std::sscanf(resolution.c_str(), "%dx%d", &width, &height) == 2 && width > 0 && height > 0) {
			session.window->setSize(width, height);
		}
#endif
	};
	if (session.menuBindings) {
		session.menuBindings->setControls(&controls);
		session.menuBindings->singleplayAllModes = menuAllModes;
		session.menuBindings->singleplayBotCount = menuBotCount;
	}
	if (session.menuBindings) {
		session.menuBindings->onSettingsApplied = applySettings;
	}
	if (session.menuBindings || options.menu.empty()) {
		applySettings();
	}
	if (!options.menu.empty() && !session.menuBindings) {
		std::vector<uint8_t> dfm;
		std::string error;
		const std::string movie = "Menu/External/FlashMenu/" + options.menu + ".dfm";
		// What the menu calls in the game (MenuBindings.h).
		dice::hfe::menu::MenuServices services = dice::hfe::menu::MenuServices::openSpy();
		// The LOCAL page's search: --lan picks where it probes.
		services.browseLan = [address = options.lanAddress] { return net::browseLan(address); };
		if (options.offline) {
			services.checkOnline = [] { return false; };
			services.loginAccount = [](const std::string&, const std::string&) {
				dice::hfe::menu::AccountReply reply;
				reply.reached = false;
				return reply;
			};
			services.fetchServers = [](std::string* error) {
				*error = "offline";
				return std::optional<net::ServerList>();
			};
		}
		session.menuBindings = std::make_unique<dice::hfe::menu::MenuBindings>(menu.natives(), services);
		dice::hfe::menu::MenuBindings* menuBindings = session.menuBindings.get();
		menuBindings->setSettingsObjects(&session.settings);
		menuBindings->setLocalProfiles(&session.profiles);
		// The controls page's maps and the settings' hook: the two lines
		// above only reach bindings made by an earlier map, so the first
		// menu needs them here (without them its controls page shows no keys).
		menuBindings->setControls(&controls);
		menuBindings->onSettingsApplied = applySettings;
		// The voice natives (dice.bf2.Sound.voip*) in place of MenuBindings' stand-ins.
		if (!session.voice) {
			session.voice = std::make_unique<dice::hfe::voip::VoiceChat>();
			session.voice->runInBackground(true);
		}
		dice::hfe::voip::VoipSettingsStore voiceStore;
		voiceStore.store = [menuBindings](const std::string& name, double value) {
			menuBindings->storeSetting(name, name == "AudioSettings.VoipEnabled" || name == "AudioSettings.VoipBoostEnabled"
					? dice::hfe::ui::avm1::Value(value != 0)
					: dice::hfe::ui::avm1::Value(value));
		};
		voiceStore.read = [menuBindings](const std::string& name, double fallback) {
			return menuBindings->setting(name, fallback);
		};
		dice::hfe::voip::bindVoipNatives(menu.natives(), *session.voice, voiceStore);
		applyVoiceSettings();
		menuBindings->setProfileFile(dice::hfe::menu::MenuBindings::defaultProfileFile());
		menuBindings->setStatsFile(dice::hfe::menu::MenuBindings::defaultStatsFile());
		menuBindings->onQuit = [&session]() { session.menuQuit = true; };
		menuBindings->onLog = [](const std::string& line) { std::printf("menu: %s\n", line.c_str()); };
		menuBindings->singleplayAllModes = menuAllModes;
		menuBindings->singleplayBotCount = menuBotCount;
		// The singleplayer page's players slider (MenuSingleplayBots.h).
		menu.setTickHook([&session](ui::Player& player) {
			if (session.menuBindings) {
				dice::hfe::menu::updateSingleplayBotCount(player, *session.menuBindings);
				session.menuBindings->showAdoptedLogin(player); // --login before --menu
			}
		});
		menuBindings->setMaps(scanMenuMaps(options));
		// The Mod page's mods (ModInfo, each mods/<name>/Mod.desc).
		menuBindings->setMods(dice::hfe::menu::MenuBindings::findMods(options.gameDir), options.modPath);
		// The award definitions (0x0046a0c0 runs awards.con at start-up).
		if (std::string awards; files.readText("Menu/External/FlashMenu/awards.con", awards)) {
			menuBindings->setAwards(stats::parseAwards(awards));
			std::printf("%zu award definitions\n", menuBindings->awards().size());
		}
		menuBindings->onStartGame = [&session, &sounds, &files](const dice::hfe::menu::GameSetup& setup) {
			session.startedGame = setup;
			menuMusic(session.menuMusic, false, sounds, files);
		};
		menuBindings->onDisconnect = [&session] { session.disconnect = true; };
		menuBindings->onJoin = [&session, &options](const std::string& host, uint16_t port) {
			options.connect = host + ":" + std::to_string(port);
			session.joinRequested = true;
		};
		// The command line's server (0x00404780): the main page joins or
		// hosts it once logged in (Logic.getCommandLine).
		{
			dice::hfe::menu::MenuBindings::CommandLine commandLine;
			const size_t colon = options.joinServer.rfind(':');
			commandLine.joinAddress = options.joinServer.substr(0, colon);
			commandLine.port = colon != std::string::npos ? std::atoi(options.joinServer.c_str() + colon + 1) : options.hostPort;
			commandLine.password = options.joinPassword;
			commandLine.hostServer = options.hostServer;
			menuBindings->setCommandLine(commandLine);
		}
		// Mod.activateMod: the original restarts with "+modPath <path>
		// +multi 1" (host event 0xc, 0x00403fa0); main() does once the menu
		// is left.
		menuBindings->onActivateMod = [&session](const std::string& path) {
			session.restartModPath = path;
			session.menuQuit = true;
		};
		// Multiplay.playDemo (host event 0xd): the demo plays as --demo does.
		menuBindings->onPlayDemo = [&session, &options](const std::string& path) {
			options.demo = path;
			options.connect = "demo";
			session.joinRequested = true;
		};
		// The library: <profiles>/Default/demos/ (the original's
		// @HOME@/Profiles/Default/demos/, 0x0049e1e0).
		if (const std::string profiles = dice::hfe::menu::SettingsObjects::defaultDirectory(); !profiles.empty()) {
			menuBindings->setDemoDirectory((std::filesystem::path(profiles) / "Default" / "demos").string());
		}
		menuBindings->readFile = [&files](const std::string& path, std::string& text) { return files.readText(path, text); };
		menuBindings->menuHost = &session.menuHost;
		menuBindings->gameModeName = [&session](const std::string& mode) { return session.menuHost.gameModeName(mode); };
		menuBindings->setPlayerName(options.playerName);
		// --login before the menu: it starts logged in as that soldier.
		if (!options.onlineSoldier.empty()) {
			dice::hfe::menu::AccountReply login;
			login.profileId = static_cast<long>(options.profileId);
			login.nameChecksum = options.onlineNameChecksum;
			login.loginTicket = options.onlineTicket;
			menuBindings->adoptLogin(options.onlineAccount, options.onlineSoldiers, options.onlineSoldier, login);
		}
#if BF2142_HAS_RENDERER
		menuBindings->capsLock = [] { return capsLockOn(); };
#endif
		if (!files.readFile(movie, dfm) || !menu.loadDfm(dfm, &error)) {
			std::fprintf(stderr, "cannot load %s: %s\n", movie.c_str(), error.c_str());
		} else {
			std::printf("menu %s: %.0f fps, %.0f x %.0f\n", options.menu.c_str(), menu.frameRate(), menu.stageWidth(),
				menu.stageHeight());
			if (!options.screenshot.empty()) {
				for (float t = 0; t < options.menuSeconds; t += 0.5f) {
					menu.advance(0.5);
				}
				for (const std::string& error : menu.scriptErrors()) {
					std::printf("  script error: %s\n", error.c_str());
				}
				if (options.verbose) {
					const ui::MenuFrame frame = menu.frame();
					for (const auto& batch : frame.batches) {
						if (batch.image) {
							const ui::MenuVertex& v = batch.vertices.front();
							std::printf("  image %ux%u, %zu vertices, repeat %d, first at %.0f,%.0f mult %.2f %.2f %.2f %.2f add %.2f %.2f %.2f %.2f\n",
								batch.image->width, batch.image->height, batch.vertices.size(), batch.repeat, v.x, v.y, v.mult[0], v.mult[1],
								v.mult[2], v.mult[3], v.add[0], v.add[1], v.add[2], v.add[3]);
						}
					}
				}
			}
		}
	}
	// --menu with +level in a window: the level starts at once, as the
	// singleplayer page's instant action would start it with that map
	// chosen (the profile's settings; --bots, --bot-skill and --time-limit
	// over them). The game is then the menu's: Esc opens the in-game menu,
	// the end of round goes on to the next round, and leaving the game
	// returns to the main menu. A screenshot or a menu script keeps the
	// menu over the level instead.
	if (menu.loaded() && session.menuBindings && !startedGame && !options.level.empty() && options.menu == "mainMenu" &&
		options.view && options.screenshot.empty() && options.menuScript.empty() && options.connect.empty() && !options.host &&
		!options.dedicated && !session.client && !session.hosted) {
		// First the login a player would make (MenuSignIn.h): the last
		// account, offline, its first soldier. Without one the game still
		// starts, and Esc shows the login page.
		std::string account = session.menuBindings->defaultLoginName();
		if (account.empty()) {
			account = "Player";
		}
		if (dice::hfe::menu::signInForDirectStart(menu, *session.menuBindings, account)) {
			std::printf("logged in as %s (account %s%s)\n", session.menuBindings->soldierName().c_str(),
				session.menuBindings->accountName().c_str(), session.menuBindings->offlineMode() ? ", offline" : "");
			// Esc then shows the singleplayer page, as for a game it started.
			if (!dice::hfe::menu::showSingleplayPage(menu)) {
				std::printf("the menu's singleplayer page didn't open: Esc shows the main page\n");
			}
		} else {
			std::printf("no login for the direct start: the menu's login page stays\n");
		}
		dice::hfe::menu::MenuBindings::LevelStart start;
		start.map = {options.level, options.gameMode, options.mapSize};
		start.bots = options.botsGiven ? std::max(options.bots, 0) : -1;
		start.botSkill = options.botSkill;
		start.timeLimit = options.timeLimitGiven ? std::max(options.timeLimit, 0) : -1;
		if (!session.menuBindings->startLevel(start)) {
			std::fprintf(stderr, "cannot start %s (%s, %d): the main menu instead\n", options.level.c_str(), options.gameMode.c_str(),
				options.mapSize);
		}
		session.playlist.clear();
		options.level.clear(); // the menu's game below (or the menu alone)
		// No start-up movies, now or when the game returns to the menu.
		while (!session.movies.empty()) {
			session.movies.takeNext();
		}
	}
	// The menu before any level: it runs alone until it quits or starts a
	// game (Multiplay.createServer), which then loads like +level.
	if (menu.loaded() && !startedGame && options.level.empty() && (!options.menuScript.empty() || (options.screenshot.empty() && options.view))) {
		const auto over = [&] { return menuQuit || startedGame.has_value() || session.joinRequested; };
		if (!options.menuScript.empty()) {
			runMenuScript(menu, options.menuScript, over);
#if BF2142_HAS_RENDERER
			if (!options.screenshot.empty() && !over()) {
				// The menu where the script left it, rendered off screen.
				render::LevelSources sources {files, templates, objects, geometries, heightmaps, nullptr, lights, sky, water, "", ""};
				sources.menu = [&menu](float) { return menu.frame(); };
				ViewerOptions viewer;
				viewer.screenshot = options.screenshot;
				return runViewer(sources, viewer);
			}
#endif
		} else {
#if BF2142_HAS_RENDERER
			render::LevelSources sources {files, templates, objects, geometries, heightmaps, nullptr, lights, sky, water, "", ""};
			sources.menu = [&menu](float seconds) {
				menu.advance(seconds);
				return menu.frame();
			};
			ViewerOptions viewer;
			viewer.onMenuInput = menuInput(menu, [&session](int key) {
				session.menuBindings->setLastInput(controlForFlashKey(key));
			});
			viewer.gameControllers = &session.gameControllers;
			viewer.onControllerInput = [&session](const std::string& device, const std::string& control, float direction) {
				session.menuBindings->setLastInput(device, control, direction);
			};
			viewer.wantsQuit = over;
			viewer.menuCursor = [&session] { return session.menuBindings->waitCursor(); };
			viewer.onTicks = [&sounds](int ticks, bool) { sounds.update(ticks); };
			if (!session.window) {
				session.window = Window::open(viewer.width, viewer.height);
				if (session.window) {
					session.window->setScript(options.inputScript);
				}
			}
			if (!session.window) {
				return 1;
			}
			session.menuBindings->setDisplayModes(session.window->displayModes(options.wideScreen));
			session.menuBindings->setAntialiasingModes(session.window->antialiasingModes());
			applySettings();
			// The start-up movies first (Esc skips the skippable ones).
			if (options.movies && !playMovies(*session.window, session.movies, options)) {
				return 0;
			}
			runViewer(sources, viewer, session.window.get());
			if (session.window->closed()) {
				return 0;
			}
#endif
		}
		if (session.joinRequested) {
			// The level the browser listed for the server (the connection
			// below may name it otherwise).
			const dice::hfe::menu::MenuMap& map = session.menuBindings->joinedMap();
			options.level = map.level;
			if (!map.gameMode.empty()) {
				options.gameMode = map.gameMode;
			}
			if (map.size > 0) {
				options.mapSize = map.size;
			}
		} else if (!startedGame) {
			std::printf("the menu started no game\n");
			return 0;
		}
	}
	// A game the menu has just started (later maps come from the playlist).
	if (startedGame && options.level.empty() && !session.joinRequested) {
		session.playlist = startedGame->maps;
		session.current = 0;
		session.roundsPerMap = startedGame->roundsPerMap;
		const dice::hfe::menu::MenuMap& map = startedGame->maps.front();
		options.level = map.level;
		options.gameMode = map.gameMode;
		options.mapSize = map.size;
		// The bots fill the server up to their number, the player included;
		// with enhanced.singleplayBotCount up to the page's target, at most
		// the map's size, again for each map (the playlist's "next map").
		const dice::hfe::menu::MapPlayers players = dice::hfe::menu::playersForMap(*startedGame, map.size);
		options.maxPlayers = players.maxPlayers;
		options.bots = players.bots;
		if (options.director && (startedGame->botsIncludeHumans || startedGame->playerTarget > 0)) {
			++options.bots; // --director: the player only spectates, so his place is a bot's too
		}
		options.botSkill = startedGame->botSkill;
		options.ticketRatio = startedGame->ticketRatio;
		options.timeLimit = startedGame->timeLimit;
		options.scoreLimit = startedGame->scoreLimit;
		options.playTeam = options.playTeam ? options.playTeam : 2;
		// 0x00477d3e: createServer treats a first map in gpm_sp as the
		// singleplayer page's game; any other mode is the Multiplay create
		// page's, a server other machines join.
		options.host = map.gameMode != "gpm_sp";
		loadLocalFriendlyFire(options, session);
		commandLineSettings(); // still over the files and the page
		showMenu = false;
		gameLogic.mapSize = options.mapSize;
		std::printf("starting %s (%s, %d) with %d bots\n", options.level.c_str(), options.gameMode.c_str(), options.mapSize,
			options.bots);
	}
	// A game on a server: connect, answer the challenge, and wait for the
	// server's level block (data block 2); that level loads here as for a
	// local game, and the server's objects come in as ghosts.
	if (!options.connect.empty() && !session.client) {
		const size_t colon = options.connect.rfind(':');
		const std::string host = options.connect.substr(0, colon);
		const uint16_t port = colon == std::string::npos ? net::kGamePort
														  : static_cast<uint16_t>(std::atoi(options.connect.c_str() + colon + 1));
		// A capture or a demo plays from its file: no host to guard.
		if (options.netReplay.empty() && options.demo.empty() && !net::hostAllowed(host)) {
			std::printf("%s\n", net::hostRefusal(host).c_str());
			return 1;
		}
		session.client = std::make_unique<net::GameClient>();
		if (!session.voice) {
			// Voice chat for a game joined without the menu.
			session.voice = std::make_unique<dice::hfe::voip::VoiceChat>();
			session.voice->runInBackground(true);
		}
		net::GameClientOptions clientOptions;
		clientOptions.profileId = options.profileId;
		clientOptions.playerName = options.playerName;
		clientOptions.contentRoot = options.gameDir; // a pure server's content check (Net/ContentCheck.h)
		clientOptions.modDirectory = options.modPath;
		// The password the join sends: the menu's (its prompt or +password, joinCommandlineServer), else +password.
		clientOptions.password = session.menuBindings && session.joinRequested ? session.menuBindings->joinPassword() : options.joinPassword;
		if (clientOptions.playerName.empty() && session.menuBindings) {
			clientOptions.playerName = session.menuBindings->soldierName(); // the soldier the menu plays as
		}
		// The login's part (Net/PlayerAuth.h): the CD key for the challenge,
		// the player info's checksum and GP login ticket, from --login or
		// the menu's soldier login.
		if (const std::string key = net::onlineConfig().credentials.cdKey; !key.empty()) {
			clientOptions.cdKey = key;
		}
		clientOptions.nameChecksum = options.onlineNameChecksum;
		clientOptions.auth = options.onlineTicket;
		if (session.menuBindings && session.menuBindings->soldierLogin().profileId > 0) {
			const dice::hfe::menu::AccountReply& login = session.menuBindings->soldierLogin();
			clientOptions.profileId = static_cast<uint32_t>(login.profileId);
			clientOptions.nameChecksum = login.nameChecksum;
			clientOptions.auth = login.loginTicket;
		}
		showMenu = false; // the menu's join hands over to the game
		net::GameClient& client = *session.client;
		if (!session.netDiagnostics && (!options.netLog.empty() || options.netStrict || !options.netCapture.empty())) {
			session.netDiagnostics = std::make_unique<net::NetDiagnostics>();
			session.netDiagnostics->strict = options.netStrict;
			if (!options.netLog.empty() && !session.netDiagnostics->openLog(options.netLog)) {
				std::printf("%s: cannot write the net log\n", options.netLog.c_str());
			}
			session.netDiagnostics->captureTo(options.netCapture);
		}
		client.setDiagnostics(session.netDiagnostics.get());
		// One line per stage of the join, with the ms since the connect.
		client.onJoinStage = [](net::GameClient::JoinStage stage, uint32_t ms, const std::string& detail) {
			std::printf("join: %6u ms %s%s%s\n", ms, net::GameClient::joinStageName(stage), detail.empty() ? "" : ": ",
				detail.c_str());
		};
		client.answerLoadAfterLevel = true; // LoadComplete once our level has loaded (0x004b5eb0 case 2)
		if (!options.netReplay.empty()) {
			std::vector<net::CaptureRecord> records;
			if (!net::readCapture(options.netReplay, records)) {
				std::printf("%s: not a capture\n", options.netReplay.c_str());
				session.client.reset();
				return 1;
			}
			// Its sessions: each starts with a connect request (type 1) we sent.
			std::vector<size_t> starts;
			for (size_t r = 0; r < records.size(); ++r) {
				if (records[r].outgoing && !records[r].datagram.empty() && (records[r].datagram[0] & 0x0f) == 1
					&& (r == 0 || !records[r - 1].outgoing || (records[r - 1].datagram[0] & 0x0f) != 1)) {
					starts.push_back(r);
				}
			}
			std::printf("capture %s: %zu datagrams, %zu sessions\n", options.netReplay.c_str(), records.size(), starts.size());
			if (starts.size() > 1 || options.netReplaySession > 1) {
				const size_t n = static_cast<size_t>(options.netReplaySession);
				if (n > starts.size()) {
					std::printf("%s: no session %zu\n", options.netReplay.c_str(), n);
					session.client.reset();
					return 1;
				}
				const size_t end = n < starts.size() ? starts[n] : records.size();
				records = std::vector<net::CaptureRecord>(records.begin() + static_cast<std::ptrdiff_t>(starts[n - 1]),
					records.begin() + static_cast<std::ptrdiff_t>(end));
				std::printf("replaying session %zu: %zu datagrams\n", n, records.size());
			}
			client.playCapture(std::move(records), true, clientOptions);
			client.holdCaptureEnd = options.netReplayHold;
		} else if (!options.demo.empty()) {
			net::DemoHeader header;
			std::vector<net::DemoRecord> records;
			options.demo = net::demoFileToPlay(options.demo); // a bare name: Demos/<name>.bf2142demo
			if (!net::readDemo(options.demo, header, records)) {
				std::printf("%s: not a demo\n", options.demo.c_str());
				session.client.reset();
				return 1;
			}
			std::printf("demo %s: %s, %s (%s), %zu records\n", options.demo.c_str(), header.serverName.c_str(),
				header.level.c_str(), header.gameMode.c_str(), records.size());
			// The clock: 30 ticks a second of real time (or of the
			// simulation's, which steps the client as fast as it runs).
			auto player = std::make_shared<net::DemoPlayer>(std::move(records));
			auto started = std::make_shared<std::chrono::steady_clock::time_point>(std::chrono::steady_clock::now());
			auto ticked = std::make_shared<int>(0);
			auto playback = std::make_shared<host::DemoPlayback>();
			auto carry = std::make_shared<double>(0);
			g_demo = playback;
			// Without a window the demo's clock is the run's steps
			// (DemoPlayback::steppedTicks), whatever the machine's speed.
			playback->steppedTicks = options.view ? -1 : 0;
			// demo.cameramode (DemoCamera.h): a camera file played
			// (0x00516830) or recorded (0x005171f0), then the user's
			// Settings/demo-playcam.con or demo-recordcam.con.
			if (!options.demoCamera.empty()) {
				std::vector<net::CameraKeyframe> frames;
				if (!net::readCameraFile(options.demoCamera, frames)) {
					std::printf("%s: not a camera file\n", options.demoCamera.c_str());
				} else {
					std::printf("demo camera %s: %zu frames\n", options.demoCamera.c_str(), frames.size());
					playback->cameraTrack = host::DemoCameraTrack(std::move(frames));
					playback->playingCamera = true;
					std::string output;
					console.run("Settings/demo-playcam.con", {}, output);
				}
			} else if (!options.demoRecordCamera.empty()) {
				playback->recordingCamera = true;
				playback->cameraRecordPath = options.demoRecordCamera;
				std::string output;
				console.run("Settings/demo-recordcam.con", {}, output);
			}
			const net::GameClient* reader = &client;
			client.playDemo([player, started, ticked, playback, carry, reader](std::vector<uint8_t>& payload) {
				// Past the level block the records wait for the game's loop
				// (the original reads the demo a frame at a time, 0x00432ee0,
				// once the level is loaded): read during the load, the round's
				// first ghosts were made before this level's templates could
				// name them and lay out their state, and never moved.
				if (!playback->running) { // loading: the clock waits (DemoPlayback::running)
					*started = std::chrono::steady_clock::now()
						- std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(*ticked / 30.0));
					if (reader->world().hasLevel()) {
						return 0;
					}
				}
				const auto elapsed = std::chrono::steady_clock::now() - *started;
				int due = !playback->running ? *ticked
					: playback->steppedTicks >= 0 ? playback->steppedTicks
												  : static_cast<int>(std::chrono::duration<double>(elapsed).count() * 30.0);
				// A stall of over half a second (a hitch) doesn't count
				// either: counted, the demo raced through its records at
				// once and a camera file played out before the next frame.
				if (playback->steppedTicks < 0 && due - *ticked > 15) {
					*started += std::chrono::duration_cast<std::chrono::steady_clock::duration>(
						std::chrono::duration<double>((due - *ticked - 1) / 30.0));
					due = *ticked + 1;
				}
				if (due > *ticked) {
					// The game speed (0x004b3b90: the time manager's scale).
					const int ticks = playback->advance(due - *ticked, *carry);
					// The camera recorded once the demo's clock runs
					// (0x005f9630 waits for the reader's +0xdc), a frame
					// for each tick gone by.
					// Headless (no view drawn) the camera's own state is
					// recorded: its follow values, at the origin unturned
					// until a view is set.
					if (playback->recordingCamera && player->started() && (playback->hasView || playback->steppedTicks >= 0)) {
						playback->cameraRecorder.record(ticks, static_cast<uint32_t>(player->tick()), playback->cameraFrame());
					}
					player->advance(ticks);
					*ticked = due;
				}
				playback->tick = static_cast<uint32_t>(player->tick());
				playback->fraction = static_cast<float>(*carry);
				// A camera file played out ends the demo (0x00516bb0 ->
				// 0x005f8c70 in 0x00432ee0).
				if (playback->playingCamera && playback->cameraTrack.ended()) {
					player->finish();
				}
				playback->ended = player->finished();
				if (playback->ended) {
					playback->saveCamera();
				}
				return player->next(payload);
			});
			// The playback controls (the demo interface 0x00928fa8 through
			// QueryInterface 0x1d4c2) and the demo camera: DemoCamera.h. The
			// view follows the camera (playerView); free, it is the viewer's.
			bindMethod(console, "demo.toggleDemoPauseOrPlay", ConsoleAccess::Anyone, [playback] { playback->togglePause(); });
			bindMethod(console, "demo.restartDemo", ConsoleAccess::Anyone, [player, started, ticked, playback] {
				player->restart();
				playback->restart();
				*started = std::chrono::steady_clock::now();
				*ticked = 0;
			});
			bindMethod(console, "demo.shutdownDemo", ConsoleAccess::Anyone, [player, playback] {
				playback->speed = 100;
				player->finish();
			});
			bindProperty<int>(console, "Game.simulationRate", ConsoleAccess::Anyone, [playback] { return playback->speed; },
				[playback](const int& v) { playback->speed = std::max(v, 0); });
			bindMethod(console, "demo.adjustDemoFov", ConsoleAccess::Anyone, [playback](float fov) { playback->fov = fov; });
			net::GameClient* demoClient = &client;
			const auto eligible = [demoClient](int id) {
				const net::RemotePlayer* p = demoClient->world().player(id);
				return p && p->alive && p->soldierGhost != 0;
			};
			bindMethod(console, "demo.togglePlayerDemo", ConsoleAccess::Anyone,
				[playback, eligible](bool next) { playback->camera.step(next ? 1 : -1, eligible); });
			bindMethod(console, "demo.toggleCameraDemo", ConsoleAccess::Anyone,
				[playback, eligible] { playback->camera.toggle(eligible); });
			// Not retail (enhanced.followFirstPerson): the followed player in
			// his own first person (--demo-first-person), and whom to follow
			// (--demo-follow: a name or an id, followed once he lives).
			playback->firstPerson = options.demoFirstPerson;
			playback->followWanted = options.demoFollow;
			bindMethod(console, "demo.toggleFirstPerson", ConsoleAccess::Anyone, [playback] {
				playback->firstPerson = !playback->firstPerson;
				std::printf("demo: the followed player in %s\n", playback->firstPerson ? "first person" : "the follow camera");
			});
		} else {
			client.connect(host, port, clientOptions);
		}
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
		// Until the level block (data block 2: the level to load; nothing else
		// names one, 0x004b5eb0 case 2). A server silent for 10 s ends it
		// as the original's time-out does (0x0068f280, event 10).
		bool silent = false;
		bool dataStopped = false, pongsStopped = false;
		while (std::chrono::steady_clock::now() < deadline && !client.world().hasLevel()) {
			if (!client.update() && client.state() != net::GameClient::State::Connecting &&
				client.state() != net::GameClient::State::Connected) {
				break;
			}
			// A server whose data stops while it still answers our pings:
			// its network thread is alive (it acknowledges and pongs), its
			// game no longer serves us (live: L2, S1). Said once each.
			if (client.state() == net::GameClient::State::Connected) {
				if (!dataStopped && client.sinceData() > 2000 && client.sinceHeard() < 1000) {
					dataStopped = true;
					std::printf("join: %6u ms the server's data stopped %u ms ago (its last data packet: sequence %u, %zu in all), "
								"but it still answers our pings\n",
						client.joinElapsed(), client.sinceData(), client.lastDataSequence(), client.packetsReceived());
				}
				if (dataStopped && !pongsStopped && client.sinceHeard() > 2000) {
					pongsStopped = true;
					std::printf("join: %6u ms and now nothing at all: its last pong came %u ms ago\n", client.joinElapsed(),
						client.sinceHeard());
				}
			}
			if (client.silent()) {
				silent = true;
				break;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
		const auto maps = client.world().mapList();
		const net::ConnectResult& connectResult = client.connectResult();
		std::string failure;
		std::string failureKey = "connection"; // LOCERROR_connection (activate reason 3)
		int failureCode = 0;
		if (client.state() == net::GameClient::State::Refused) {
			std::printf("%s:%u refused: %s (0x%x)\n", host.c_str(), port, net::refusalReason(connectResult.reason),
				connectResult.reason);
			failure = std::string("refused: ") + net::refusalReason(connectResult.reason);
			failureKey = dice::hfe::menu::MenuBindings::joinFailureKey(connectResult);
			failureCode = static_cast<int>(connectResult.reason);
		} else if (client.state() == net::GameClient::State::Connecting
			|| (client.state() == net::GameClient::State::Failed && connectResult.outcome != net::ConnectResult::Outcome::Accepted)) {
			failure = "no answer to the connect";
			failureKey = dice::hfe::menu::MenuBindings::joinFailureKey(connectResult);
		} else if (client.state() != net::GameClient::State::Connected) {
			failure = client.disconnectReason() != 0 || client.state() == net::GameClient::State::Disconnected
				? std::string("the server disconnected us: ") + net::disconnectReason(client.disconnectReason())
				: std::string("the connection failed");
		} else if (!client.world().hasLevel() && (options.demo.empty() || options.level.empty())) {
			// Connected, but the server never named a level: no game to load
			// (neither the browser's map nor the server's map list is a
			// substitute: the original loads only the level block's level).
			failure = client.joinFailure(silent);
		}
		if (!failure.empty()) {
			std::printf("%s:%u: no game: %s\n", host.c_str(), port, failure.c_str());
			if (session.joinRequested && session.menuBindings) {
				session.menuBindings->joinFailed(failureKey, failureCode, failure);
			}
			session.client.reset();
			if (session.joinRequested) {
				session.joinRequested = false;
				session.disconnect = true; // back to the menu
				options.connect.clear();
				return 0;
			}
			return 1;
		}
		std::printf("%s:%u: %s, %zu maps\n", host.c_str(), port, client.world().serverName().c_str(), maps.size());
		// The server's level: its block, else the browser's map, else the
		// map list's current entry.
		std::string wanted = options.level;
		if (client.world().hasLevel()) {
			const auto& level = client.world().level();
			wanted = level.name(); // the directory ("Levels/") + the map name (0x00515650)
			if (!level.gameMode.empty()) {
				options.gameMode = level.gameMode;
			}
		}
		const int index = client.world().currentMapIndex();
		const size_t current = index < 0 || maps.empty() ? 0 : std::min<size_t>(static_cast<size_t>(index), maps.size() - 1);
		if (!client.world().hasLevel() && wanted.empty() && !maps.empty()) {
			wanted = maps[current].name;
			options.gameMode = maps[current].gameMode;
		}
		if (!maps.empty()) {
			if (maps[current].size > 0) {
				options.mapSize = static_cast<int>(maps[current].size);
			}
		}
		if (!wanted.empty()) {
			options.level.clear();
			// The level's folder as installed (the server names it in lower case).
			for (const dice::hfe::menu::MenuMap& installed : scanMenuMaps(options)) {
				const std::string& a = installed.level;
				const std::string& b = wanted;
				if (a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
						return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
					})) {
					options.level = installed.level;
				}
			}
			if (options.level.empty()) {
				options.level = wanted;
			}
		}
		options.bots = 0;     // the server's players
		// --play: ask to spawn (the first kit, any point) once in the game.
		session.joinSpawn = options.playTeam != 0 && !options.spectate;
		session.joinSpectate = options.spectate;
		session.joinTeam = options.playTeamGiven ? options.playTeam : 0;
		options.playTeam = 0; // our soldier is the server's
		gameLogic.mapSize = options.mapSize;
	}
	const dice::hfe::menu::GameSetup* singleplay =
		session.startedGame && !session.client && !options.host && options.gameMode == "gpm_sp" ? &*session.startedGame : nullptr;
	if (options.bots > 0 || (singleplay && singleplay->bots > 0)) {
		run("AI/AIBehaviours.ai");
		run("AI/AIDefault.ai");
		if (singleplay) {
			game::BotSettings::MenuBots menuBots;
			menuBots.maxBots = singleplay->bots;
			menuBots.includeHumans = singleplay->botsIncludeHumans;
			menuBots.skill = singleplay->botSkill;
			menuBots.count = singleplay->botsGiven || singleplay->playerTarget > 0 ? options.bots : -1;
			menuBots.skillGiven = singleplay->botSkillGiven;
			options.bots = botSettings.startSingleplay(menuBots, options.director ? 0 : 1);
			// Retail fills up after the player joined; here he joins them, and
			// must not cost one its place (BotManager::population).
			options.maxPlayers = std::max(options.maxPlayers, options.bots + 1);
		} else {
			if (options.botSkill >= 0) {
				botSettings.skill = options.botSkill;
			}
			// --bots and a host's count are what plays: AIDefault.ai's setMaxNBots 16
			// would refuse those past 16, its setAutoSpawnBots add some later.
			botSettings.maxBots = std::max(botSettings.maxBots, options.bots);
			botSettings.autoSpawnBots = false;
		}
		std::printf("bots: skill %.2f, Fire weight %.1f, %d to start with\n", botSettings.skill, botSettings.modifier("Fire"), options.bots);
	} else if (!session.client) {
		// A server without bots still runs the AI's multiplayer settings
		// (BF2142.exe 0x004d3450 takes AIDefaultMultiplayer.ai in place of
		// AIDefault.ai): no bots, but AutoControllers.ai for the auto
		// controllers (the Titan gun hubs, GameWorld::stepSeatControllers).
		run("AI/AIDefaultMultiplayer.ai");
	}
	templates.setLoading(true);
	// The loading screen (endOfRound.dfm while a level loads) when the
	// window is up already: from the menu, or between maps.
	ui::Player loadingMovie;
	dice::hfe::menu::EndOfRoundBindings loadingBindings(loadingMovie.natives());
	loadingBindings.gameModeName = [&session](const std::string& mode) { return session.menuHost.gameModeName(mode); };
	// A game started from the menu waits on the loaded level's JOIN GAME (retail's endOfRound.dfm, Logic.readyToPlay):
	// set at the end of the build, cleared by the button. Not for --screenshot, --simulate,
	// demos, a game we host or a joined server, which enter the game at once as before.
	bool joinPending = false;
	std::string loadingTrack; // the level's .desc <music>, played once its archives are mounted
	loadingBindings.onReadyToPlay = [&joinPending, &session, &sounds, &files](bool) {
		joinPending = false;
		menuMusic(session.menuMusic, false, sounds, files); // RemoveLoadingScreen: the level's track fades
	};
#if BF2142_HAS_RENDERER
	std::optional<render::LevelSources> loadingSources;
	std::unique_ptr<Window::MenuScreen> loadingScreen;
	if (session.window && !options.level.empty()) {
		loadingMovie.setFileReader(endOfRoundReader(files));
		loadingMovie.natives().setLocalizer([&localization](const std::string& key) { return localization.text(key); });
		dice::hfe::menu::RoundSummary summary;
		summary.loading = true;
		summary.firstLoad = session.current == 0 && session.roundsOnMap == 0;
		summary.mapPath = options.level;
		summary.gameMode = options.gameMode;
		summary.mapSize = options.mapSize;
		summary.maxPlayers = options.maxPlayers;
		summary.roundsLeft = 999; // a local game's (0x004d3450)
		std::string desc;
		if (files.readText("Levels/" + options.level + "/Info/" + options.level + ".desc", desc)) {
			const dice::hfe::menu::LevelDescription level =
				dice::hfe::menu::parseLevelDescription(desc, options.gameMode, options.mapSize);
			summary.mapName = level.name;
			summary.mapDescriptionKey = level.briefingKey;
			summary.gameModeDescriptionKey = level.gameModeKey;
			if (options.screenshot.empty()) {
				loadingTrack = level.music;
			}
		}
		loadingBindings.setSummary(summary);
		std::vector<uint8_t> dfm;
		if (files.readFile("Menu/External/FlashMenu/endOfRound.dfm", dfm) && loadingMovie.loadDfm(dfm)) {
			loadingSources.emplace(render::LevelSources {files, templates, objects, geometries, heightmaps, nullptr, lights, sky,
				water, "", ""});
			loadingSources->menu = [&loadingMovie](float) {
				loadingMovie.advance(1.0f / 30.0f);
				return loadingMovie.frame();
			};
			loadingScreen = std::make_unique<Window::MenuScreen>(*session.window, *loadingSources);
		}
	}
#endif
	// Shows how far loading got (a few frames of the loading screen).
	const auto loadingStep = [&](float progress, [[maybe_unused]] int frames = 3) {
		loadingBindings.setLoading(progress);
#if BF2142_HAS_RENDERER
		for (int i = 0; loadingScreen && i < frames; ++i) {
			loadingScreen->frame();
			// 0x0040c1ed, each frame: the loading screen mutes groups 0 and 2 (reason 2).
			sounds.setMuted(2, true);
			sounds.update(1);
		}
#endif
	};
	loadingStep(0);
	if (session.client) {
		session.client->loadingLevel(); // pings answered while the level loads
	}
	std::set<uint32_t> levelObjects; // the static objects, before the game mode's
	// The level whose AI data the bots take (ai/AI.ai, AIPathFinding/): this
	// one, or with enhanced.botTwinNav its coop twin's (game::aiTwinLevel).
	std::string aiLevel = options.level;
	// Level loading, after FUN_004d3450: the level's archives are mounted at
	// its directory, then materials, static objects and the game mode's
	// gameplay objects are created.
	if (!options.level.empty()) {
		const std::string levelPath = "Levels/" + options.level + "/";
		if (options.bots > 0 && enhancedSettings.enabled && enhancedSettings.botTwinNav) {
			const std::string twin =
				game::aiTwinLevel((std::filesystem::path(options.gameDir) / options.modPath / "Levels").string(), options.level);
			if (!twin.empty()) {
				files.setMountingAllowed(true);
				if (files.mountArchive("Levels/" + twin + "/server.zip", "Levels/" + twin + "/")) {
					aiLevel = twin;
					std::printf("bots: %s's AI navigation data, the same map's (enhanced.botTwinNav)\n", twin.c_str());
				}
				files.setMountingAllowed(false);
			}
		}
		// Mounting stays allowed (file manager slot 0x78) across the
		// level's own archive lists: server.zip, ServerArchives.con, then
		// client.zip and ClientArchives.con on a game with a view, and only
		// then is it turned off. The HEAT levels mount their _HEAT
		// textures this way.
		files.setMountingAllowed(true);
		files.mountArchive(levelPath + "server.zip", levelPath);
		if (files.exists(levelPath + "ServerArchives.con")) {
			run((levelPath + "ServerArchives.con").c_str());
		}
		if (!options.dedicated) {
			files.mountArchive(levelPath + "client.zip", levelPath);
			if (files.exists(levelPath + "ClientArchives.con")) {
				run((levelPath + "ClientArchives.con").c_str());
			}
		}
		files.setMountingAllowed(false);
		// 0x004d3ad7: InitLoadingScreen (and its music) after the level's
		// archives, which may hold the track (Wake: levels/wake_island_2142/Music).
		levelMusic(session.menuMusic, loadingTrack, sounds);
		loadingStep(0.1f);
		// 0x004d3450 -> game slot 0x2f8 (0x004cbd30), before "Loading
		// Templates..": the LightSource "sunlight" (made once, found after),
		// a network-shared id before the Objects/ templates'.
		world::createSunlight(templates);
		std::printf("%zu template scripts run from Objects/\n",
			world::loadObjectTemplates(console, files, "Objects/", options.bots > 0 || !session.client)); // the AI's weapon templates
		loadingStep(0.5f);
		run("Common/Material/MaterialManagerSettings.con");
		run((levelPath + "Init.con").c_str());
		loadingStep(0.6f);
		objects.setGameMode(options.gameMode); // Object.notInAI's test
		run((levelPath + "StaticObjects.con").c_str());
		// The level's own objects: a client loads them too (no ghosts).
		for (const auto& object : objects.objects()) {
			levelObjects.insert(object->id());
		}
		loadingStep(0.8f);
		// 0x004d2250, between the static objects and the game mode's: an
		// ObjectSpawner template of each destroyable's (network-shared ids
		// before the GamePlayObjects' templates).
		world::createDynamicObjectSpawners(templates, objects);
		if (session.client) {
			// And takes those objects out (slot 0x30, on every machine): a
			// server's spawners make them again as its ghosts. A joined
			// client kept its own beside them (T4: 36 props twice).
			// (A local game's host keeps its static ones: its props aren't
			// spawned by the spawners.)
			const std::vector<uint32_t> gone = world::dynamicLevelObjects(objects);
			for (const uint32_t id : gone) {
				objects.remove(id);
				levelObjects.erase(id);
			}
			if (options.verbose) {
				std::printf("%zu destroyable level objects left to the server's ghosts\n", gone.size());
			}
		}
		// v_arg1 is "host" on the server (a local game hosts) and "client"
		// otherwise; spawners and control points only exist on the host
		// (on a server's game they come as its ghosts).
		run((levelPath + "GameModes/" + options.gameMode + "/" + std::to_string(options.mapSize) +
				"/GamePlayObjects.con").c_str(),
			{session.client ? "client" : "host"});
		if (!options.dedicated) {
			// The level loaded (the sound manager's event 5/3, 0x007fb6c0):
			// Sound/GameSounds.con's S_Game_* sounds (0x007fbb90), then
			// Sound/AudioTweak.con's template tweaks. Then the voice
			// messages in the teams' languages (0x004cdab0).
			run("Sound/GameSounds.con");
			run("Sound/AudioTweak.con");
			voices.reset(gameLogic.team(1).language, gameLogic.team(2).language);
			run("Sound/VoiceMessages.con");
			voices.build(options.dedicated);
			std::printf("voice messages: %zu, team prefixes %s %s\n", voices.messageCount(), voices.teamPrefix(1).c_str(),
				voices.teamPrefix(2).c_str());
		} else if (options.host) {
			// A dedicated server has the game logic's message table too
			// (0x004cdab0 runs Sound/VoiceMessages.con on every machine; its
			// sounds, 0x004d8f00, leave out the local voices there): the
			// RadioMessage events carry the messages' indices in it.
			voices.reset(gameLogic.team(1).language, gameLogic.team(2).language);
			run("Sound/VoiceMessages.con");
		}
		if (options.bots > 0) {
			// The level's AI settings (ai/AI.ai: ai.init and the pathfinding
			// maps' slope and step limits), then the bots' strategies and the
			// level's strategic areas.
			const std::string aiPath = "Levels/" + aiLevel + "/ai/AI.ai";
			if (files.exists(aiPath)) {
				run(aiPath.c_str());
			}
			run("AI/AIDefaultStrategies.ai");
			run("AI/AIDefaultStrategiesAdd.ai");
			const std::string areas = levelPath + "GameModes/" + options.gameMode + "/" + std::to_string(options.mapSize) +
				"/ai/StrategicAreas.ai";
			if (files.exists(areas)) {
				run(areas.c_str());
			}
		}
	}

	templates.setLoading(false);
	sounds.reloadSoundFiles();
	loadingStep(0.9f);

	if (!options.playSound.empty() && soundEngine) {
		// Plays for two seconds and reports what the engine did.
		sounds.playSound(options.playSound);
		int maxPlaying = 0;
		for (int tick = 0; tick < 60; ++tick) {
			sounds.update(1);
			maxPlaying = std::max(maxPlaying, soundEngine->statistics()->playingSamples);
			std::this_thread::sleep_for(std::chrono::milliseconds(33));
		}
		const sound::SoundStatistics* stats = soundEngine->statistics();
		std::printf("sound: played \"%s\": at most %d samples playing, %d files loaded (%s)\n",
			options.playSound.c_str(), maxPlaying, stats->loadedFiles,
			stats->providerDescription ? stats->providerDescription : "?");
	}
	std::printf("%zu object templates, %zu objects, %zu geometry templates\n", templates.count(),
		objects.objects().size(), geometries.count());

	stubs.report(25);
	std::vector<std::pair<std::string, int>> sorted(errors.begin(), errors.end());
	std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
	if (!options.dumpTemplate.empty()) {
		std::function<void(const world::ObjectTemplate&, const std::string&, int)> dump;
		dump = [&](const world::ObjectTemplate& t, const std::string& indent, int depth) {
			std::printf("%s%s %s (id %u)\n", indent.c_str(), t.typeName().c_str(), t.name().c_str(), t.id());
			for (const auto& [key, value] : t.settings()) {
				std::printf("%s  .%s = %s\n", indent.c_str(), key.c_str(), value.c_str());
			}
			for (const world::ChildTemplate& child : t.children()) {
				std::printf("%s  @ %g/%g/%g rot %g/%g/%g\n", indent.c_str(), child.position.x, child.position.y,
					child.position.z, child.rotation.x, child.rotation.y, child.rotation.z);
				if (const world::ObjectTemplate* c = templates.find(child.name); c && depth < 6) {
					dump(*c, indent + "    ", depth + 1);
				} else {
					std::printf("%s    (%s)\n", indent.c_str(), child.name.c_str());
				}
			}
		};
		if (options.dumpTemplate == "*") {
			// Every template's network id in creation order (the numbering a
			// server's CreateObject uses), with its type and file.
			for (const auto& t : templates.templates()) {
				std::printf("%u %s %s %s\n", t->id(), t->typeName().c_str(), t->name().c_str(), t->creationFile().c_str());
			}
		} else if (const world::ObjectTemplate* t = templates.find(options.dumpTemplate)) {
			dump(*t, "", 0);
		}
		return 0;
	}
	std::printf("%zu materials, %zu material cells, %zu collision mesh templates\n", materials.materialCount(),
		materials.cellCount(), collisionTemplates.count());
	std::printf("%zu kinds of script errors:\n", sorted.size());
	for (size_t i = 0; i < sorted.size() && i < 15; ++i) {
		std::printf("  %7d %s\n", sorted[i].second, sorted[i].first.c_str());
	}

	if (options.view || !options.screenshot.empty() || options.simulate > 0 || !options.keys.empty()
		|| (options.dedicated && session.admin)) {
		// Start the round: spawners take their control points' teams and
		// put their vehicles out on the first tick.
		game::GameWorld round(templates, objects);
		round.setSpawnSeed(game::botRandomSeed(options.simulate <= 0));
		round.setGuidedCameraEase(&enhancedSettings.enabled, &enhancedSettings.guidedCameraEase);
		round.setSoftLanding(&enhancedSettings.enabled, &enhancedSettings.softLanding);
		round.setTitanKitFloors(&enhancedSettings.enabled, &enhancedSettings.titanKitFloors);
		round.setSprintStrafe(&enhancedSettings.enabled, &enhancedSettings.sprintStrafe);
		round.setTitanDeckMines(&enhancedSettings.enabled, &enhancedSettings.titanDeckMines);
		round.setSquadOrderPointsOffline(&enhancedSettings.enabled, &enhancedSettings.squadOrderPoints);
		// The players as the HUD has them (HudWorld.h): a joined game's,
		// the server's (g_remoteHud, set while one runs), else the round's.
		const auto hudPlayer = [&round](int id, game::GameWorld::PlayerInfo& out) {
			return g_remoteHud ? g_remoteHud->playerInfo(id, out) : round.playerInfo(id, out);
		};
		const auto hudLocal = [&round] { return g_remoteHud ? g_remoteHud->localPlayer() : round.localPlayer(); };
		const auto hudPlayers = [&round] { return g_remoteHud ? g_remoteHud->playerList() : round.playerList(); };
		// A squad's commander order (store 1), a joined game's or the round's.
		const auto hudOrder = [&round](int team, int squad, game::GameWorld::SquadOrder& out) {
			if (g_remoteHud) {
				return g_remoteHud->squadOrder(team, squad, true, out);
			}
			const game::GameWorld::SquadOrder* o = round.squadOrder(team, squad);
			if (o) {
				out = *o;
			}
			return o != nullptr;
		};
		// The server of a joined game (nullptr: a local round, or a host).
		const auto joinedServer = [&session]() -> net::GameClient* {
			return g_remoteHud && session.client ? session.client.get() : nullptr;
		};
		// Titan mode's Titans and silos run in gpm_ti (the Titan sync's
		// 0x00561e20 checks the server's game mode).
		round.setGameMode(options.gameMode);
		round.setCombatAreas(&combatAreas);
		round.setPassengerWeapons(&enhancedSettings.enabled, &enhancedSettings.passengerWeapons);
		if (session.admin || !session.client) {
			// Whoever runs the round: 0x005b7290 reads sv +0x128..+0x134 and
			// the mines +0x288 without asking for the role.
			const net::ServerSettings& sv = session.admin ? session.admin->settings : session.localSettings;
			round.setFriendlyFire({static_cast<float>(sv.soldierFriendlyFire), static_cast<float>(sv.vehicleFriendlyFire),
				static_cast<float>(sv.soldierSplashFriendlyFire), static_cast<float>(sv.vehicleSplashFriendlyFire)});
			round.setFriendlyFireWithMines(sv.friendlyFireWithMines);
			std::printf("friendly fire: soldiers %d %%, vehicles %d %%, blasts %d / %d %%, mines %d\n", sv.soldierFriendlyFire,
				sv.vehicleFriendlyFire, sv.soldierSplashFriendlyFire, sv.vehicleSplashFriendlyFire, sv.friendlyFireWithMines);
		}
		if (session.admin) {
			round.setHitIndicatorEnabled(session.admin->settings.hitIndicator);
		}
		// The bots see as far as the level's fog lets them (AIDLL 0x10056b20).
		botSettings.levelFog = lights.fogStartEndAndBase;
		round.viewDistance = [&botSettings] { return botSettings.levelViewDistance; }; // the spot pick's reach
		game::BotManager bots(round, botSettings);
		bots.attach(botSettings); // the scripted-bot commands (ai.botMoveTo...)
		bots.setServerMaxPlayers(options.maxPlayers); // AIMain's kick and fill (sv.maxPlayers when hosting)
		// The profile's auto reload (GeneralSettings.setAutoReload, taken by
		// the local player through 0x00591e50).
		round.autoReload = session.settings.number("GeneralSettings.AutoReload", 1) != 0;
		g_autoReload = round.autoReload;
		if (heightmaps.hasSea()) {
			round.setWaterLevel(heightmaps.seaWaterLevel());
		}
		std::vector<std::string> remoteKitSelection;
		std::vector<std::string> remoteKitSent; // the unlocks the last SelectKit chose (the server's kit build takes them)
		const auto selectRemoteKit = [&](net::GameClient& server, int team, int kit) {
			std::array<int32_t, 4> masks {-1, -1, -1, -1};
			remoteKitSent.clear();
			game::visitKitUnlocks(templates, gameLogic.team(team), kit, [&](const std::string& name, int branch, int level) {
				if (std::find(remoteKitSelection.begin(), remoteKitSelection.end(), name) != remoteKitSelection.end()) {
					masks[branch] = std::max(0, masks[branch]) | (1 << level);
					remoteKitSent.push_back(name);
				}
			});
			server.selectKit(kit, masks);
		};
		// The spawn screen's kit buttons: the kit (by the team's kit index,
		// gameLogic.setKit) of the local player's next spawn.
		int localKit = 1;
		bindMethod(console, "spawnManager.setPlayerKit", ConsoleAccess::Anyone, [&](int index) {
			if (net::GameClient* server = joinedServer()) {
				// A joined game's (SelectKit, 0x0050ae90): the server's round
				// takes it by the team's index (0x0050b010).
				game::GameWorld::PlayerInfo me;
				const int team = hudPlayer(hudLocal(), me) && me.team == 1 ? 1 : 2;
				if (index >= 0 && static_cast<size_t>(index) < gameLogic.team(team).kits.size()) {
					localKit = index;
					selectRemoteKit(*server, team, index);
				}
				return;
			}
			const game::Team& team = gameLogic.team(round.playerTeam() == 1 ? 1 : 2);
			if (index >= 0 && static_cast<size_t>(index) < team.kits.size() && round.localPlayer() >= 0) {
				localKit = index;
				round.setKit(round.localPlayer(), team.kits[static_cast<size_t>(index)].name,
					team.kits[static_cast<size_t>(index)].soldier);
			}
		});
		// The shipped deployment screen's faction buttons. A team change is
		// accepted only before deployment or after death, as in GameWorld.
		bindMethod(console, "spawnManager.setPlayerTeam", ConsoleAccess::Anyone, [&](int team) {
			if (team != 1 && team != 2) return;
			if (net::GameClient* server = joinedServer()) {
				server->selectTeam(team);
				return;
			}
			dice::main::selectDeploymentTeam(round, gameLogic, team, localKit);
		});
		// The commander (Commander.con's buttons and rose): applying and
		// resigning, a tool or an order armed by its button and used where
		// the map is clicked next, the satellite scan at once.
		using Ability = game::GameWorld::CommanderAbility;
		bool commanderScreen = false;
		bool commanderKeyWas = false; // Caps Lock as of the last input
		std::optional<std::pair<float, float>> mapMenuPoint;
		std::function<bool(float, float)> placeAt;
		std::function<bool(float, float)> placeAtWorld; // the same, at a world x/z (the comm rose's point)
		std::optional<Ability> armedTool;
		std::optional<game::GameWorld::OrderType> armedOrder;
		uint32_t armedObject = 0;   // the armed order's target object (the HUD record's +0x288)
		uint32_t mapMenuObject = 0; // what the right-click menu's point is on (the map node's +0xdc4, 0x00782d90)
		const auto myTeam = [&] {
			game::GameWorld::PlayerInfo me;
			return hudPlayer(hudLocal(), me) && me.team == 1 ? 1 : 2;
		};
		// A joined game's tools go to the server (GameProtocol.h's
		// CommanderToolUse: the HUD's uses send the event, 0x007d88d0..).
		const auto toolOf = [](Ability ability) {
			switch (ability) {
			case Ability::OrbitalStrike: return net::CommanderToolUse::OrbitalStrike;
			case Ability::Uav: return net::CommanderToolUse::Uav;
			case Ability::Satellite: return net::CommanderToolUse::Satellite;
			case Ability::Supplies: return net::CommanderToolUse::Supplies;
			default: return net::CommanderToolUse::Artillery;
			}
		};
		struct PendingStrike {
			int team;
			int squad;
			uint32_t sentAt;
			float x, z;
		};
		std::map<Ability, PendingStrike> pendingStrikes;
		const auto isStrike = [](Ability ability) {
			return ability == Ability::OrbitalStrike || ability == Ability::Artillery;
		};
		const auto strikePending = [&](Ability ability) {
			const auto pending = pendingStrikes.find(ability);
			// Allow retry if a server never sends a status.
			return pending != pendingStrikes.end() && pending->second.team == myTeam()
				&& round.ticks() - pending->second.sentAt < 5 * 30;
		};
		const auto tellRequestLeader = [&](net::GameClient& server, int team, int squad, const std::string& voice) {
			for (const auto& p : g_remoteHud->playerList()) {
				if (p.team == team && p.squad == squad && p.squadLeader && voices.message(voice) >= 0) {
					server.radioMessage(14, voices.message(voice), p.id);
				}
			}
		};
		const auto acceptJoinedRequest = [&](net::GameClient& server, int team, int squad, int kind) {
			const std::string tool = dice::hfe::menu::SquadRequests::toolName(kind);
			for (const auto& other : g_remoteHud->squadRequests(team)) {
				if (other.kind == kind) {
					server.answerRequest(other.squad, kind);
					tellRequestLeader(server, team, other.squad, tool + (other.squad == squad ? "_accept" : "_deny"));
				}
			}
			std::printf("request of squad %d (%s) accepted\n", squad, tool.c_str());
		};
		const auto useTool = [&](Ability ability, float x, float z, int squad = -1) {
			if (net::GameClient* server = joinedServer()) {
				const int team = myTeam();
				if (!round.commanderInterfaceState(team, ability).ready || strikePending(ability)) {
					return false;
				}
				server->commanderTool(toolOf(ability), x, z);
				if (isStrike(ability)) {
					pendingStrikes.insert_or_assign(ability, PendingStrike {team, squad, round.ticks(), x, z});
				} else {
					round.noteCommanderUse(team, ability, x, z);
					// The supply drop's HUD timer: retail starts it on the
					// server's 2/0x53 reply, which isn't parsed here yet.
					round.noteCommanderStrikeAccepted(team, ability);
				}
				return true;
			}
			return round.useCommanderAbility(myTeam(), ability, x, z);
		};
		bindMethod(console, "Commander.commanderResign", ConsoleAccess::Anyone, [&] {
			if (net::GameClient* server = joinedServer()) {
				server->resignCommander(); // kind 2
				return;
			}
			round.resignCommander(round.localPlayer());
		});
		// A tool that can't be used says why to the commander alone
		// (commanderToolRefusal: 0x007d73a0.. on arming, 0x007d88d0.. on
		// use); a use that goes ahead plays "mapAction".
		const auto toolRefused = [&](Ability tool) {
			const auto state = round.commanderInterfaceState(myTeam(), tool);
			const std::string why = dice::hfe::menu::commanderToolRefusal(static_cast<int>(tool), state.available,
				state.ready && !strikePending(tool));
			if (!why.empty()) {
				round.hearRadio(hudLocal(), 2, why);
			}
			return !why.empty();
		};
		const auto arm = [&](Ability tool) {
			armedTool = armedTool == tool || toolRefused(tool) ? std::nullopt : std::optional<Ability>(tool);
			armedOrder.reset();
			if (mapMenuPoint && armedTool && placeAt) {
				const auto point = *mapMenuPoint;
				mapMenuPoint.reset();
				g_mapMenu = 0;
				placeAt(point.first, point.second);
			}
		};
		for (const auto& [command, tool] : std::vector<std::pair<std::string, Ability>> {
				 {"Commander.toggleOrbitalStrikeState", Ability::OrbitalStrike}, {"Commander.orbitalStrike", Ability::OrbitalStrike},
				 {"Commander.toggleArtilleryState", Ability::Artillery}, {"Commander.artillery", Ability::Artillery},
				 {"Commander.toggleUAVState", Ability::Uav}, {"Commander.uav", Ability::Uav},
				 {"Commander.toggleSupplyState", Ability::Supplies}, {"Commander.supplies", Ability::Supplies}}) {
			const Ability armed = tool;
			bindMethod(console, command, ConsoleAccess::Anyone, [&arm, armed] { arm(armed); });
		}
		bindMethod(console, "Commander.satellite", ConsoleAccess::Anyone,
			[&] {
				if (!toolRefused(Ability::Satellite)) {
					useTool(Ability::Satellite, 0, 0);
				}
			});
		// The Titan's move (Commander.moveTitan / toggleMoveTitanState: the
		// HUD manager's slots 0x328 / 0x334 arm it; the map's next click
		// orders the Titan there, 0x0050f1f0 on the server).
		bool moveTitanArmed = false;
		for (const char* command : {"Commander.moveTitan", "Commander.toggleMoveTitanState"}) {
			bindMethod(console, command, ConsoleAccess::Anyone, [&] {
				moveTitanArmed = !moveTitanArmed;
				armedTool.reset();
				armedOrder.reset();
			});
		}
		// sendOrder <kind> <add>: the order kind (0..3 move, attack, defend,
		// repair from the issue-order menu, 4..7 the same placed on the map,
		// 10 or more drops it), sent where the map is clicked next. Both the
		// squad leader's and the commander's run the same handler
		// (0x00770889 → 0x007d6ab0). The commander's goes to the squads
		// selected in the screen's squad list (CommanderMenu), else to the
		// squad whose leader is nearest the click; the squad leader's to his
		// own squad.
		bool leaderOrder = false;
		// The right-click menu's point (the map node's +0xdbc, the click in
		// the screen): an order picked from the menu goes there at once.
		const auto armOrder = [&](int kind, bool leader) {
			const game::GameWorld::OrderType type = game::GameWorld::orderTypeFromKind(kind);
			armedOrder = type == game::GameWorld::OrderType::None ? std::nullopt : std::optional(type);
			armedObject = mapMenuPoint ? mapMenuObject : 0; // 0x00780820 -> 0x0077f460: the order record's object
			leaderOrder = leader;
			armedTool.reset();
			if (mapMenuPoint && armedOrder && placeAt) {
				const auto point = *mapMenuPoint;
				mapMenuPoint.reset();
				g_mapMenu = 0;
				placeAt(point.first, point.second);
			}
		};
		bindMethod(console, "Commander.sendOrder", ConsoleAccess::Anyone, [&armOrder](int kind, int) { armOrder(kind, false); });
		bindMethod(console, "SquadLeader.sendOrder", ConsoleAccess::Anyone, [&armOrder](int kind, int) { armOrder(kind, true); });
		bindMethod(console, "Commander.issueOrder", ConsoleAccess::Anyone, [&armOrder] { armOrder(4, false); });
		// The offer of command after applying (0x004c8c20 accepts it).
		bindMethod(console, "Commander.accept", ConsoleAccess::Anyone, [&](int accept) {
			if (net::GameClient* server = joinedServer()) {
				server->answerCommanderOffer(accept != 0); // the Commander event, kind 0 / 1
				return;
			}
			round.answerCommanderOffer(round.localPlayer(), accept != 0);
		});
		// The squad leaders' requests (SquadLeader.sendRequest <kind> <add>,
		// 0x007708d4 → HUD slot 0x3f8 0x007d6d20) and the commander's
		// answer: Commander.commRoseAccept on a selected request tag (slot
		// 0x390, 0x007d8d30 → 0x007c7e20), else the leader's answer to an
		// order.
		dice::hfe::menu::SquadRequests squadRequests(round);
		bool uavWasUp = false;
		int uavTeam = 0; // the team whose UAV uavWasUp watched
		struct OrderMarker {
			int kind = -1;
			physics::Vec3 at;
			uint32_t object = 0;
		};
		std::array<OrderMarker, 2> orderMarkers; // the leader's, the commander's
		// A mesh object's render radius (RendDX9's instance slot 0x44,
		// nametags::meshRenderRadius), for the order markers: the marker's
		// height is taken as it is made, its instance still at LOD 0 (the
		// LOD pick 0x100c3390 runs as it is drawn); read once a template.
		// A marker's radius (its
		// object's slot 0x8c, 0x006f7ec0): these Bundles have no collision
		// mesh, so the render object's plus its geometry template's slot
		// 0xe4 (the BundledMesh's 0x100a7da0: 0) and the object's slot 0x94
		// (0). 0x006f7ec0 also takes the larger of that and each child's
		// radius plus its offset's length (light sources, 0xc4ca, left out);
		// the marker's one child, e_marker_* 0.08 m up, is an EffectBundle
		// (vtable 0x0097b658, the same getter, no mesh of its own) whose
		// particle systems' radii are RendDX9's emitters', which the rewrite
		// doesn't keep: the mesh's alone here.
		std::map<std::string, float> markerRadii;
		const auto markerRadius = [&markerRadii, &geometries, &files](const world::ObjectTemplate& t) {
			const auto known = markerRadii.find(t.name());
			if (known != markerRadii.end()) {
				return known->second;
			}
			float radius = 0;
			const geom::GeometryTemplate* geometry = geometries.find(t.geometry());
			std::vector<uint8_t> data;
			if (geometry && files.readFile(geometry->path, data)) {
				if (const std::optional<geom::MeshFile> mesh = geom::parseMesh(data, geometry->kind)) {
					radius = nametags::meshRenderRadius(*mesh);
				}
			}
			markerRadii[t.name()] = radius;
			return radius;
		};
		squadRequests.localize = [&localization](const std::string& id) { return localization.text(id); };
		squadRequests.noCommanderNeeded = options.gameMode == "sp1" || options.gameMode == "gpm_sp" || options.gameMode == "gpm_coop";
		// The rose's point (0x00753b40: the view's ray out to 1000 m, HUD
		// slot 0x18c, into the order record's +0x28c): where the look meets
		// the scene (the heightmap, objects, a soldier: GameWorld::crosshairTarget,
		// 0x0075bfe0), else the ground along the look, else 1000 m along it.
		const auto rosePoint = [&round, &hudPlayer, &hudLocal](float& x, float& z) {
			game::GameWorld::PlayerInfo me;
			if (!hudPlayer(hudLocal(), me)) {
				return false;
			}
			if (!g_remoteHud) {
				physics::Vec3 hit {-4000, -4000, -4000};
				round.crosshairTarget(round.localPlayer(), 1000, &hit);
				if (hit.x > -3999.0f) {
					x = hit.x;
					z = hit.z;
					return true;
				}
			}
			const float yaw = me.yaw * 3.14159265f / 180, pitch = me.aimPitch * 3.14159265f / 180;
			const float dx = std::sin(yaw) * std::cos(pitch), dy = std::sin(pitch), dz = std::cos(yaw) * std::cos(pitch);
			physics::Vec3 at = me.position + physics::Vec3 {0, 1.6f, 0};
			for (float d = 0; d < 1000; d += 2) {
				const physics::Vec3 p = at + physics::Vec3 {dx * d, dy * d, dz * d};
				x = p.x;
				z = p.z;
				if (p.y <= round.terrainHeight(p.x, p.z)) {
					break;
				}
			}
			return true;
		};
		// The T press (0x00753b40, HUD slot 0x250): the tactical rose's order, taken then from the view and the object tag
		// under the crosshair; SquadLeader.issueSquadRequest places it (0x007d6820).
		dice::hfe::menu::RoseOrder roseOrder;
		const auto prepareRoseOrder = [&] {
			float x = 0, z = 0;
			game::GameWorld::PlayerInfo me;
			const bool point = rosePoint(x, z);
			const nametags::Nametags::SelectedTarget tag = g_nametags ? g_nametags->selectedTarget() : nametags::Nametags::SelectedTarget {};
			roseOrder = dice::hfe::menu::prepareRoseOrder(point, x, z, tag.object != 0, tag.team, tag.position[0], tag.position[2],
				hudPlayer(hudLocal(), me) ? me.team : 0, tag.object);
		};
		bindMethod(console, "SquadLeader.sendRequest", ConsoleAccess::Anyone, [&](int kind, int add) {
			float x = 0, z = 0;
			bool placed = false;
			if (session.client && g_remoteHud) {
				// A joined game (0x007d6d20 on a client): alive, under the
				// count's limit, then the ClientSquadManager's slot 0x50
				// sends it to the server (IssueSquadOrder, store 2) at the
				// map menu's point or the rose's aim; the server's 2/0x1e
				// brings the leader's line; a team without a commander gets
				// no_commander_available as radio, to the leader alone.
				game::GameWorld::PlayerInfo me;
				if (!g_remoteHud->playerInfo(g_remoteHud->localPlayer(), me)) {
					return;
				}
				if (!me.alive) {
					if (squadRequests.onPersonal) {
						squadRequests.onPersonal(localization.text("HUD_HUD_SQUAD_ALIVE_TO_REQUEST"));
					}
					return;
				}
				if (!squadRequests.count()) {
					return;
				}
				// 0x007d6d20: refused here, by the client's own commander lookup. The host's virtual commander
				// (enhanced.botCommander) is not known to a client, so it does not lift this.
				if (!squadRequests.noCommanderNeeded && g_remoteHud->commander(me.team) < 0) {
					round.hearRadio(me.id, 2, "no_commander_available");
					return;
				}
				if (!me.squadLeader || kind < 0 || kind >= game::GameWorld::kRequestKinds) {
					return;
				}
				if (add) {
					placed = mapMenuPoint && hudManager.mapWorldAt(mapMenuPoint->first, mapMenuPoint->second, x, z);
					if (placed) {
						mapMenuPoint.reset();
						g_mapMenu = 0;
					}
				} else {
					const float yaw = me.yaw * 3.14159265f / 180, pitch = me.aimPitch * 3.14159265f / 180;
					const float dx = std::sin(yaw) * std::cos(pitch), dy = std::sin(pitch), dz = std::cos(yaw) * std::cos(pitch);
					const physics::Vec3 eye = me.position + physics::Vec3 {0, 1.6f, 0};
					for (float d = 0; d < 1000; d += 2) {
						const physics::Vec3 p = eye + physics::Vec3 {dx * d, dy * d, dz * d};
						x = p.x;
						z = p.z;
						if (p.y <= round.terrainHeight(p.x, p.z)) {
							break;
						}
					}
					placed = true;
				}
				if (placed) {
					session.client->requestAsset(kind, {x, round.terrainHeight(x, z), z});
				}
				return;
			}
			if (add) {
				// The map's point (0x00780820): the right-click menu's.
				if (mapMenuPoint && hudManager.mapWorldAt(mapMenuPoint->first, mapMenuPoint->second, x, z)) {
					placed = true;
					mapMenuPoint.reset();
					g_mapMenu = 0;
				}
			} else {
				placed = rosePoint(x, z);
			}
			if (placed) {
				squadRequests.send(round.localPlayer(), kind, x, z);
			}
		});
		bindMethod(console, "Commander.commRoseAccept", ConsoleAccess::Anyone, [&](int accept) {
			if (net::GameClient* server = joinedServer()) {
				// A joined game's commander (0x007c7e20 on a client): the
				// request is the selected tag's (the server's requests are
				// the name tags' there too), else the team's first standing
				// one. Accepted, the tool is used quietly at the request's
				// point (its use goes to the server); then each squad with a
				// request of the kind is answered (the squad manager's slot
				// 0x24: SetAcceptOrder) and its leader told, on TCPlayer
				// (0x007c7810 → the client's slot 0x50): "<tool>_accept" to
				// the one answered, "<tool>_deny" to the others. Refused, the
				// leader hears "<tool>_deny"; a tool that can't be used says
				// "<tool>_unavailable" to the commander alone and the
				// request stays.
				game::GameWorld::PlayerInfo me;
				if (!g_remoteHud->playerInfo(g_remoteHud->localPlayer(), me)) {
					return;
				}
				if (!me.commander) {
					// A squad leader's answer to the commander's order
					// (SetAcceptOrder, store 1: 0x004c2f60 keeps it accepted
					// or takes it off).
					game::GameWorld::SquadOrder order;
					if (me.squadLeader && g_remoteHud->squadOrder(me.team, me.squad, true, order)) {
						server->answerOrder(me.squad, static_cast<int>(order.type), accept != 0);
					}
					return;
				}
				int squad = -1, kind = -1;
				const auto standing = g_remoteHud->squadRequests(me.team);
				if (const int tag = g_nametags ? g_nametags->selectedRequest() : -1; tag >= 0) {
					squad = tag / 4;
					kind = tag % 4;
				} else if (!standing.empty()) {
					squad = standing.front().squad;
					kind = standing.front().kind;
				}
				const auto request = std::find_if(standing.begin(), standing.end(),
					[&](const game::GameWorld::SquadRequest& r) { return r.squad == squad && r.kind == kind; });
				if (request == standing.end()) {
					return;
				}
				const std::string tool = dice::hfe::menu::SquadRequests::toolName(kind);
				if (!accept) {
					server->answerRequest(squad, kind);
					tellRequestLeader(*server, me.team, squad, tool + "_deny");
					std::printf("request of squad %d (%s) denied\n", squad, tool.c_str());
					return;
				}
				const Ability ability = game::GameWorld::requestAbility(kind);
				if (!useTool(ability, request->position.x, request->position.z, squad)) {
					round.hearRadio(me.id, 2, tool + "_unavailable");
					std::printf("request of squad %d (%s): the tool is unavailable\n", squad, tool.c_str());
					return;
				}
				if (isStrike(ability)) {
					return; // answer the squad when the server accepts the strike
				}
				if (g_hudSound) {
					g_hudSound("mapAction");
				}
				acceptJoinedRequest(*server, me.team, squad, kind);
				return;
			}
			const int request = g_nametags ? g_nametags->selectedRequest() : -1;
			if (request >= 0) {
				squadRequests.answer(round.localPlayer(), request / 4, request % 4, accept != 0);
			} else {
				round.acceptOrder(round.localPlayer(), accept != 0);
			}
		});
		// The commander screen's tabs and squad list (CommanderMenu.*).
		dice::hfe::menu::CommanderMenu commanderMenu(round, hudManager);
		commanderMenu.bind(console);
		g_commanderSquads = &commanderMenu.selected();
		const struct CommanderSquadsReset {
			~CommanderSquadsReset() { g_commanderSquads = nullptr; }
		} commanderSquadsReset;
		commanderMenu.ctrlHeld = [] { return g_ctrlHeld; };
		commanderMenu.shiftHeld = [] { return g_shiftHeld; };
		// The leader's voice on or off (as the scoreboard's mute box), and
		// VoipPlayerMute to the server (0x00510de0: the bit, our id, his).
		commanderMenu.localize = [&localization](const std::string& id) { return localization.text(id); };
		commanderMenu.onTutorial = [&helpPopups](int index) { helpPopups.enableTutorial(index); };
		// A leader's voice (player slots 0x2e4 / 0x2f0 / 0x2f4): a joined
		// game's voice client's mute and talk; bots and an offline round
		// have none.
		commanderMenu.voice = [&](int player) {
			if (!session.voice || !session.client) {
				return 0;
			}
			const net::RemotePlayer* p = session.client->world().player(player);
			if (!p || p->ai || p->local) {
				return 0;
			}
			return session.voice->client().muted(player) ? 1 : session.voice->client().talking(player) ? 2 : 3;
		};
		commanderMenu.onMuteLeader = [&](int leader) {
			if (!session.voice) {
				return;
			}
			const bool mute = !session.voice->client().muted(leader);
			session.voice->client().setMuted(leader, mute);
			if (net::GameClient* server = joinedServer()) {
				net::GameEvent e;
				e.type = net::kEvVoipPlayerMute;
				e.values = {mute ? 1u : 0u, static_cast<uint32_t>(server->world().localPlayer()) & 0xff,
					static_cast<uint32_t>(leader) & 0xff};
				server->sendEvent(e);
			}
		};
		// The assets' defend buttons (Commander.defend<Asset>: HUD manager
		// slots 0x374, 0x37c, 0x384, ..., 0x007d7a30 / 0x007d7ac0 /
		// 0x007d7b50): the asset object (0x007d92f0: the team's object of
		// class 0x9c42 whose +0x29c is the asset's kind, 1 artillery, 2 the
		// satellite, 3 the UAV) is where a defend order (kind 6, placed on
		// the map) goes to the selected squads (slot 0x3f4); here the squad
		// whose leader is nearest the asset, as for a map click. The zoom
		// buttons (<asset>Zoom, slots 0x370 / 0x378 / 0x380 → 0x398,
		// 0x007d8e00) move the commander's camera to the asset (the "0xf"
		// there is a local dispatch): CommanderCam to a server, a local
		// round's own camera (g_overheadCamera) here.
		const auto assetAt = [&](Ability ability, float& x, float& z) {
			const auto state = round.abilityState(myTeam(), ability);
			const world::Object* asset = state.available ? round.objects().find(state.asset) : nullptr;
			if (asset) {
				x = asset->position().x;
				z = asset->position().z;
			}
			return asset != nullptr;
		};
		// An order to the squads (a joined game's to the server: the
		// commander's IssueSquadOrder, store 1).
		// The commander's own 2/0x1b (0x00756b60 case 0x1b): set below, after sayRadio.
		std::function<void(int squad, game::GameWorld::OrderType type)> orderSent;
		const auto orderSquad = [&](int squad, game::GameWorld::OrderType type, float x, float z, uint32_t object = 0) {
			if (net::GameClient* server = joinedServer()) {
				server->issueOrder(1, squad, static_cast<int>(type), {x, round.terrainHeight(x, z), z},
					g_remoteHud && object ? g_remoteHud->ghostOf(object) : 0);
				return;
			}
			if (round.issueOrder(myTeam(), squad, type, x, z, round.localPlayer(), object) && orderSent) {
				orderSent(squad, type); // the local round posts it to itself (0xff)
			}
		};
		// The squad whose leader is nearest a point (the HUD's players).
		const auto nearestSquad = [&](float x, float z) {
			int squad = 0;
			float best = 1e30f;
			for (const auto& player : hudPlayers()) {
				const float dx = player.position.x - x, dz = player.position.z - z;
				if (player.team == myTeam() && player.squadLeader && player.squad && dx * dx + dz * dz < best) {
					best = dx * dx + dz * dz;
					squad = player.squad;
				}
			}
			return squad;
		};
		const auto defendAt = [&](float x, float z) {
			if (!commanderMenu.selected().empty()) {
				for (const int squad : commanderMenu.selected()) {
					orderSquad(squad, game::GameWorld::orderTypeFromKind(6), x, z);
				}
				return;
			}
			if (const int squad = nearestSquad(x, z)) {
				orderSquad(squad, game::GameWorld::orderTypeFromKind(6), x, z);
			}
		};
		for (const auto& [name, ability] : std::vector<std::pair<std::string, Ability>> {{"Artillery", Ability::Artillery},
				 {"Satellite", Ability::Satellite}, {"UAV", Ability::Uav}, {"OrbitalStrike", Ability::OrbitalStrike}}) {
			const Ability tool = ability;
			bindMethod(console, "Commander.defend" + name, ConsoleAccess::Anyone, [&, tool] {
				float x = 0, z = 0;
				if (assetAt(tool, x, z)) {
					defendAt(x, z);
				}
			});
		}
		// The Titan's (defendMoveTitan): at the team's Titan.
		bindMethod(console, "Commander.defendMoveTitan", ConsoleAccess::Anyone, [&] {
			if (const world::Object* titan = round.objects().find(round.titanOf(myTeam()))) {
				defendAt(titan->position().x, titan->position().z);
			}
		});
		// The spawn screen's kit and squad halves (SpawnManager.toggleMembers
		// 0/1, 0x007b8b80: menu states 1 and 0x12/0x13, which show KitsShow
		// or MembersShow) and its squad menu.
		bool membersShown = false;
		bindMethod(console, "SpawnManager.toggleMembers", ConsoleAccess::Anyone, [&](bool members) { membersShown = members; });
		bindMethod(console, "spawnManager.commitSuicide", ConsoleAccess::Anyone,
			[&] { if (session.client) session.client->suicide(); else round.suicide(round.playerObject()); });
		// The kit buttons, the customise and the unlock screens (HudMenusKits.h).
		dice::hfe::menu::KitMenu kitMenu(round, gameLogic, templates, hudManager);
		kitMenu.setLocalizer([&localization](const std::string& id) { return localization.text(id); });
		kitMenu.bind(console);
		kitMenu.onSpendFieldUpgrade = [&](int kit, int branch) {
			if (net::GameClient* server = joinedServer()) {
				const auto& remote = server->world();
				if (remote.localPlayer() < 0 || remote.fieldUnlockCredits() <= 0) return false;
				server->sendEvent(net::makeFieldUnlock(remote.localPlayer(), 0, kit, branch));
				return true;
			}
			return round.spendFieldUnlock(round.localPlayer(), gameLogic, kit, branch);
		};
		kitMenu.onEquip = [&](const std::vector<std::string>& containers) {
			if (net::GameClient* server = joinedServer()) {
				game::GameWorld::PlayerInfo me;
				if (!hudPlayer(hudLocal(), me)) return;
				remoteKitSelection = containers;
				selectRemoteKit(*server, me.team, localKit);
				return;
			}
			if (round.localPlayer() < 0) {
				return;
			}
			round.setChosenUnlocks(round.localPlayer(), containers);
			const game::Team& team = gameLogic.team(round.playerTeam() == 1 ? 1 : 2);
			if (localKit >= 0 && static_cast<size_t>(localKit) < team.kits.size()) {
				const game::Kit& kit = team.kits[static_cast<size_t>(localKit)];
				round.setKit(round.localPlayer(), kit.name,
					kitMenu.heavyArmor() && !kit.heavySoldier.empty() ? kit.heavySoldier : kit.soldier);
			}
		};
		// The radio's console methods (HudMenusComm.h): the local player's
		// messages, heard by whom the target channel reaches.
		// game.radioMessage (0x00423e61 → the game's slot 0x50 with the
		// spam check and the local echo on: 0x004a5a80 on a server,
		// 0x004b2b60 on a client): to the server of a joined game, else
		// heard in the round; the sender hears his own at once (0x0042e0c0).
		// The spam check (player slot 0x340, HudMenusComm.h's RadioSpam) on
		// the game's timer (RadioSpamGate) with the server's limits (data
		// block 0, else our own settings).
		dice::hfe::menu::RadioSpamGate radioSpam(round);
		std::function<void(const std::string&)> spamLine; // the personal line (the chat, set below)
		const auto spamLimits = [&] {
			if (net::GameClient* server = joinedServer(); server && server->world().dataBlocks().count(0)) {
				const net::RemoteWorld::ServerSettings sv = server->world().settings();
				radioSpam.spam.interval = sv.radioSpamInterval;
				radioSpam.spam.maxCount = sv.radioMaxSpamFlagCount;
				radioSpam.spam.blockedTime = sv.radioBlockedDurationTime;
			} else if (session.admin) {
				radioSpam.spam.interval = session.admin->settings.radioSpamInterval;
				radioSpam.spam.maxCount = session.admin->settings.radioMaxSpamFlagCount;
				radioSpam.spam.blockedTime = session.admin->settings.radioBlockedDurationTime;
			}
			game::GameWorld::PlayerInfo me;
			return hudPlayer(hudLocal(), me) && me.commander;
		};
		// A radio message's check (0x004b2b60): refused, the local "spam"
		// voice (game slot 0x60) and the line.
		const auto spamRefused = [&] {
			return radioSpam.message(spamLimits(), [&](int secondsLeft) {
				round.hearRadio(hudLocal(), 2, "spam");
				if (spamLine) {
					std::string line = localization.text("HUD_HUD_MENU_CHAT_SPAM_MESSAGE");
					if (const size_t at = line.find("#SEC#"); at != std::string::npos) {
						line.replace(at, 5, std::to_string(secondsLeft));
					}
					spamLine(line);
				}
			});
		};
		// A spot's (0x007c8160, 0x0042d110): not counted and silent.
		const auto spotRefused = [&] { return radioSpam.spot(spamLimits()); };
		const auto sayRadio = [&](int channel, const std::string& voice, int value, bool checkSpam = true) {
			if (channel < 0 || voice.empty()) {
				return;
			}
			if (checkSpam && spamRefused()) {
				return;
			}
			if (net::GameClient* server = joinedServer()) {
				const int index = voices.message(voice);
				if (index >= 0) {
					server->radioMessage(channel, index, value);
					round.hearRadio(hudLocal(), channel, voice, hudLocal());
				}
				return;
			}
			round.radioMessage(round.localPlayer(), channel, voice, value);
			round.hearRadio(round.localPlayer(), channel, voice, round.localPlayer());
		};
		bindMethod(console, "game.radioMessage", ConsoleAccess::Anyone, [sayRadio](std::string channel, std::string voice) {
			sayRadio(game::GameWorld::targetChannel(channel), voice, 0);
		});
		// The local player's call (the game's slot 0xd8, 0x0042d220): the
		// Spotted event with its code (the caller's soldier and team: to the
		// server from a client, handed out by a server, 0x0050e910: the
		// team's name tags and maps), then the game's slot 0x54 (the radio,
		// as slot 0x50 without the spam check); the NametagManager
		// (0x100f19c0) and the map take it as the local player's own.
		g_sayCall = [sayRadio, &hudLocal, &joinedServer, &session, &round](int code) {
			const CallVoice* v = callVoice(code);
			if (!v) {
				return;
			}
			net::SpottedInfo call;
			call.message = static_cast<uint32_t>(code);
			if (net::GameClient* server = joinedServer()) {
				if (const net::RemotePlayer* me = server->world().player(server->world().localPlayer())) {
					call.team = me->team;
				}
				server->sendEvent(net::makeSpotted(call));
			} else if (session.hosted && round.localPlayer() >= 0) {
				session.hosted->spotted(call, round.localPlayer());
			}
			sayRadio(v->channel, v->voice, 0, false);
			heardCall(hudLocal(), code, true);
		};
		// The console's Radio.callFor* outlive this round's locals the call holds.
		struct SayCallReset {
			~SayCallReset() { g_sayCall = [](int) {}; }
		} sayCallReset;
		for (const auto& [command, code] : std::vector<std::pair<const char*, int>> {
				 {"Radio.callForMedic", nametags::CallMedic}, {"Radio.callForAmmo", nametags::CallAmmo},
				 {"Radio.callForRepair", nametags::CallRepair}}) {
			bindMethod(console, command, ConsoleAccess::Anyone, [c = code] { g_sayCall(c); });
		}
		// The crosshair's enemy reported to the squad (0x007c8160: the game's
		// slot 0xd4, 0x0042d110: the spam check, then the Spotted event with
		// message 0x2e and the spotted object's network id) as the rose
		// closes; with its first argument the spotted object's voice
		// (radio.spottedMessage: "apc_spotted", "infantry_spotted", ...; the
		// game's slot 0xd0 then 0x50 on TCTeam; HudMenusComm.h SpotChoice).
		// A joined client picks the object from its own view (its ghost's
		// id goes up); the host uses the same saved object and point.
		dice::hfe::menu::SpotChoice capturedSpot;
		physics::Vec3 capturedPoint {-4000, -4000, -4000};
		const auto captureSpot = [&] {
			capturedSpot = {};
			capturedPoint = {-4000, -4000, -4000};
			const host::LocalHudWorld local(round, gameLogic);
			const host::HudWorld& world = g_remoteHud ? static_cast<const host::HudWorld&>(*g_remoteHud) : local;
			float mapX = 0, mapZ = 0;
			int enemy = -1;
			if (mapMenuPoint && hudManager.mapWorldAt(mapMenuPoint->first, mapMenuPoint->second, mapX, mapZ)) {
				capturedPoint = {mapX, round.terrainHeight(mapX, mapZ), mapZ};
				const float eye[3] = {mapX, capturedPoint.y + g_overheadHeight, mapZ};
				const float dir[3] = {0, -1, 0};
				enemy = dice::hfe::menu::crosshairEnemy(world, round, hudLocal(), eye, dir, g_overheadHeight + 100, 1);
			} else if (g_remoteHud) {
				game::GameWorld::PlayerInfo me;
				if (world.playerInfo(hudLocal(), me) && me.alive) {
					const float yaw = me.yaw * 3.14159265f / 180.0f, pitch = me.aimPitch * 3.14159265f / 180.0f;
					const float eye[3] = {me.position.x, me.position.y + 1.6f, me.position.z};
					const float dir[3] = {std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
					float point[3] = {-4000, -4000, -4000};
					enemy = dice::hfe::menu::crosshairEnemy(world, round, me.id, eye, dir, round.spotReach(), 0.995f, point);
					capturedPoint = {point[0], point[1], point[2]};
				}
			} else {
				enemy = round.crosshairTarget(round.localPlayer(), round.spotReach(), &capturedPoint);
			}
			capturedSpot = dice::hfe::menu::spotChoice(world, round, enemy);
		};
		commRoses.onOpenRadio = [&] { mapMenuPoint.reset(); captureSpot(); };
		bindMethod(console, "Radio.sendSpottedMessage", ConsoleAccess::Anyone,
			[&, spotRefused, sayRadio](bool say, std::string type) {
				// 0x0075be30 captures on opening; 0x007c8160 sends the saved
				// object, world x/z and VehicleType even after the target moves.
				const auto choice = capturedSpot;
				commRoses.close();
				if (!spotRefused() && (choice.object || capturedPoint.x != -4000 || capturedPoint.z != -4000)) {
					net::SpottedInfo spot;
					spot.message = 0x2e;
					spot.value = static_cast<uint32_t>(nametags::vehicleTypeOf(type));
					spot.x = capturedPoint.x;
					spot.z = capturedPoint.z;
					if (net::GameClient* server = joinedServer()) {
						if (const net::RemotePlayer* me = server->world().player(server->world().localPlayer())) spot.team = me->team;
						spot.spotted = g_remoteHud && choice.object ? g_remoteHud->ghostOf(choice.object) : 0;
						server->sendEvent(net::makeSpotted(spot));
					} else if (session.hosted && round.localPlayer() >= 0) {
						spot.spotted = choice.object ? session.hosted->ghostOfObject(choice.object) : 0;
						session.hosted->spotted(spot, round.localPlayer());
					} else if (choice.player >= 0) {
						round.radioSpot(round.localPlayer(), choice.player, spot.value);
					} else {
						g_mapPointSpots.add(spot.x, spot.z, spot.value);
					}
				}
				if (say) sayRadio(1, choice.voice, 0);
			});
		dice::hfe::menu::SquadMenu squadMenu(round, hudManager);
		squadMenu.setLocalizer([&localization](const std::string& id) { return localization.text(id); });
		squadMenu.onMessage = [](const std::string& id) { std::printf("squad menu: %s\n", id.c_str()); };
		squadMenu.bind(console);
		// The chat and kill lines, the say boxes, the squad name box, the map
		// vote and the VOIP list (HudMenusChat.h).
		dice::hfe::menu::HudChat chat(hudManager);
		// 0x00756b60 case 0x1b, the commander's: "Order sent to <squad> squad", then
		// his voice for the order (0x007c7690: TCPlayer to the squad's leader).
		orderSent = [&, sayRadio](int squad, game::GameWorld::OrderType type) {
			if (spotRefused()) {
				return; // player slot 0x340 (the radio's spam block, not counted) ends 0x00756b60 case 0x1b
			}
			std::string sent = localization.text("HUD_HUD_SQUAD_ORDER_SENT_SQUAD");
			if (const size_t at = sent.find("#SQUADNAME#"); at != std::string::npos) {
				sent.replace(at, 11, dice::hfe::menu::squadName(squad));
			}
			chat.addPersonal(sent);
			game::GameWorld::PlayerInfo me;
			if (!hudPlayer(hudLocal(), me)) {
				return;
			}
			for (const game::GameWorld::PlayerInfo& p : hudPlayers()) {
				if (p.team == me.team && p.squad == squad && p.squadLeader) {
					sayRadio(14, dice::hfe::menu::leaderOrderVoice(static_cast<int>(type), false), p.id);
				}
			}
		};
		chat.setLocalizer([&localization](const std::string& id) { return localization.text(id); });
		dice::hfe::menu::SquadNameBox squadNameBox(hudManager);
		squadMenu.typedName = [&squadNameBox] { return squadNameBox.take(); };
		squadMenu.botsTakeInvites = [&enhancedSettings] { return enhancedSettings.enabled && enhancedSettings.botSquadInvites; };
		bindMethod(console, "SquadMenu.setSquadNameSelect", ConsoleAccess::Anyone, [&squadNameBox] { squadNameBox.select(); });
		dice::hfe::menu::MapVoteList mapVote(hudManager);
		using Box = dice::hfe::menu::HudChat::Box;
		const auto sayLocal = [&](Box box, const std::string& line) {
			// A line said: to the server, else into our own list.
			const uint32_t channel = box == Box::kTeam ? net::kChatTeam : box == Box::kSquad ? net::kChatSquad : net::kChatGlobal;
			if (box == Box::kPlayer) {
				// A whisper (0x007d9e20): to the server as chat channel 14
				// for the HUD manager's player (+0x48: -1, which nothing in
				// BF2142.exe changes after 0x0075c6b0), and into our own list
				// (its slot 0x158).
				if (session.client) {
					session.client->whisper(line, -1);
				}
				chat.addChat(localization.text("HUD_TEXT_CHAT_WHIPSER"), line, static_cast<int>(net::kChatGlobal),
					dice::hfe::menu::HudChat::Speaker::Neutral);
				return;
			}
			// The line goes out (a client's to its server, a host's own
			// player's through the server's hand-out, HostedGame::localSay)
			// and into our own list at once (0x007d9b50: slot 0x158), as the
			// server never sends it back (0x004a6f70).
			game::GameWorld::PlayerInfo me;
			if (!hudPlayer(hudLocal(), me)) {
				return;
			}
			if (session.client) {
				session.client->say(line, channel);
			} else if (session.hosted) {
				net::ChatMessage said;
				said.channel = channel;
				said.text = line;
				session.hosted->localSay(me.id, said);
			}
			chat.addChat(me.name, line, static_cast<int>(channel),
				box == Box::kSquad ? dice::hfe::menu::HudChat::Speaker::Squad : dice::hfe::menu::HudChat::Speaker::Team, !me.alive);
		};
		chat.onSay = sayLocal;
		bindMethod(console, "HudManager.enableSayAllChatBox", ConsoleAccess::Anyone, [&chat](bool) { chat.open(Box::kAll); });
		bindMethod(console, "HudManager.enableSayTeamChatBox", ConsoleAccess::Anyone, [&chat](bool) { chat.open(Box::kTeam); });
		bindMethod(console, "HudManager.enableSaySquadChatBox", ConsoleAccess::Anyone, [&chat](bool) { chat.open(Box::kSquad); });
		bindMethod(console, "HudManager.enableSayPlayerChatBox", ConsoleAccess::Anyone, [&chat](bool) { chat.open(Box::kPlayer); });
		// HudManager.addFavouriteServer (0x00760987 → slot 0x434 →
		// 0x00752580 → the HUD information layer's slot 0xa8, 0x00449180):
		// 1 adds the joined server to GeneralSettings' favourites (its slot
		// 0x17c with the address, the port, the name and time()), 0 removes
		// it (slot 0x190, 0x0049ca90: by the address and the game port,
		// the menu's lists told); ServerIsFavourite (+0xb24) follows the
		// list. Both only in a joined game (+0xb14 / +0xb18 set).
		bindMethod(console, "HudManager.addFavouriteServer", ConsoleAccess::Anyone, [&](bool add) {
			hudManager.set("ServerIsFavourite", add ? 1 : 0);
			if (!session.client) {
				return;
			}
			std::string host = options.connect;
			int port = 17567;
			if (const size_t colon = host.rfind(':'); colon != std::string::npos) {
				port = std::atoi(host.c_str() + colon + 1);
				host.resize(colon);
			}
			if (!add) {
				if (session.menuBindings) {
					session.menuBindings->removeFavouriteServer(host, port);
				} else {
					session.settings.removeFavouriteServer(host, port);
				}
				return;
			}
			// The server's name made safe for the console line, so it stays
			// the one argument (consoleQuotable; port addition).
			std::string output;
			console.execute("GeneralSettings.addFavouriteServer "
					+ dice::hfe::menu::quotedConsoleArgument(host, dice::hfe::menu::kMaxServerText) + " " + std::to_string(port) + " "
					+ dice::hfe::menu::quotedConsoleArgument(session.client->world().serverName(), dice::hfe::menu::kMaxServerText)
					+ " " + std::to_string(static_cast<long long>(std::time(nullptr))),
				output);
		});
		bindMethod(console, "Chat.sayAll", ConsoleAccess::Anyone, [sayLocal](std::string line) { sayLocal(Box::kAll, line); });
		bindMethod(console, "Chat.sayTeam", ConsoleAccess::Anyone, [sayLocal](std::string line) { sayLocal(Box::kTeam, line); });
		// The map vote (LevelsList): the playlist's maps, or the server's.
		bindMethod(console, "levelsList.setVoteMapShow", ConsoleAccess::Anyone, [&mapVote](int show) { mapVote.setShow(show != 0); });
		bindMethod(console, "levelsList.singleClick", ConsoleAccess::Anyone, [&mapVote, &hudManager](int) {
			mapVote.click(hudManager.lastListClick().row, hudManager.lastListClick().column);
		});
		// The votes' HUD lines (0x005740e0 / 0x005725e0), from the server's
		// Vote events.
		dice::hfe::menu::VoteMessages voteMessages;
		voteMessages.localize = localizeWithKeys;
		voteMessages.onLine = [&chat](const std::string& line) { chat.addPersonal(line); };
		dice::hfe::menu::CommanderMessages commanderMessages;
		commanderMessages.localize = localizeWithKeys;
		commanderMessages.teamName = [&localization, &gameLogic](int team) {
			return localization.text("HUD_TEAMNAME_" + gameLogic.team(team == 1 ? 1 : 2).name);
		};
		commanderMessages.onLine = [&chat](const std::string& line) { chat.addPersonal(line); };
		commanderMessages.onVoice = [&](const std::string& voice) { round.hearRadio(hudLocal(), 2, voice); };
		const auto closeCommander = [&] {
			commanderScreen = false;
			armedTool.reset();
			armedOrder.reset();
			moveTitanArmed = false;
			mapMenuPoint.reset();
			g_mapMenu = 0;
			g_commanderView.reset();
		};
		commanderMessages.onLost = closeCommander;
		// Commander.commanderApply (0x007d7050): refused while barred after a
		// mutiny (VoteMessages::mayApplyForCommander), else the Commander
		// event's kind 4 (or the round's own application).
		bindMethod(console, "Commander.commanderApply", ConsoleAccess::Anyone, [&] {
			game::GameWorld::PlayerInfo me;
			if (!hudPlayer(hudLocal(), me) || me.commander || !voteMessages.mayApplyForCommander()) {
				return;
			}
			// 0x007d70c7..0x007d70e3: applying enables the application
			// tutorial and retires the spawn-screen suggestion to apply.
			helpPopups.enableTutorial(0x18);
			helpPopups.disableTutorial(0x19);
			if (net::GameClient* server = joinedServer()) {
				server->applyForCommander(); // the Commander event, kind 4
			} else {
				round.applyForCommander(round.localPlayer());
			}
			// 0x007d71bb..0x007d71da: acknowledge immediately, including
			// a repeated application; the election offer arrives later.
			commanderMessages.applied(me.team);
		});
		// Commander.commanderMutiny (HUD 0x007d7390 → the vote object's
		// 0x00573cb0): a mutiny vote (kind 3) against the team's commander,
		// from the local player, unless one runs or the last start is too
		// recent (else the line, 0x005725e0); a client sends it to the
		// server (Vote, phase 0), a host's goes to its own votes.
		bindMethod(console, "Commander.commanderMutiny", ConsoleAccess::Anyone, [&] {
			game::GameWorld::PlayerInfo me;
			if (!hudPlayer(hudLocal(), me)) {
				return;
			}
			const int commander = g_remoteHud ? g_remoteHud->commander(me.team) : round.commander(me.team);
			if (commander < 0 || !voteMessages.mayStart(3, commander, false)) {
				return;
			}
			if (net::GameClient* server = joinedServer()) {
				server->startVote(3, commander);
			} else if (session.hosted) {
				session.hosted->localVote(me.id, game::Votes::kMutiny, 0, commander, 0);
			}
		});
		squadRequests.onPersonal = [&chat](const std::string& line) { chat.addPersonal(line); };
		spamLine = [&chat](const std::string& line) { chat.addPersonal(line); };
		// The HUD's questions (HudMenusChat.h): an invite to a squad (2/0x10)
		// and the offer of command (2/0x23), answered with Radio.answer and
		// c_GIYes / c_GINo (0x0079e320); their answers (0x0079d6e0).
		dice::hfe::menu::HudQuestions questions;
		dice::hfe::menu::CommanderOrderPrompt orderPrompt;
		dice::hfe::menu::RequestIconBlink requestIconBlink;
		// The auto-accepted order (0x00756b60 case 0x1a with +0x261 set; the
		// c_GIAutoAccept key, 0x00754290): roger_that to the commander and
		// SetAcceptOrder with flag 1, store 1 (the order stays the commander's,
		// accepted); the key also passes it on to the squad (slot 0x48).
		const auto autoAcceptOrder = [&](bool passOn) {
			game::GameWorld::PlayerInfo me;
			game::GameWorld::SquadOrder order;
			if (!hudPlayer(hudLocal(), me) || !me.squadLeader || !hudOrder(me.team, me.squad, order)) {
				return;
			}
			for (const game::GameWorld::PlayerInfo& p : hudPlayers()) {
				if (p.team == me.team && p.commander) {
					sayRadio(14, "roger_that", p.id);
				}
			}
			if (net::GameClient* server = joinedServer()) {
				server->answerOrder(me.squad, static_cast<int>(order.type), true);
				if (passOn) {
					server->issueOrder(0, me.squad, static_cast<int>(order.type), {order.position.x, order.position.y, order.position.z});
				}
				return;
			}
			round.acceptOrder(round.localPlayer(), true);
			if (passOn && round.issueSquadLeaderOrder(round.localPlayer(), order.type, order.position.x, order.position.z)) {
				if (!spotRefused()) { // player slot 0x340 (0x00756b60 case 0x1c)
					chat.addPersonal(localization.text("HUD_HUD_SQUAD_ORDER_SENT_MEMBERS"));
					sayRadio(3, dice::hfe::menu::leaderOrderVoice(static_cast<int>(order.type), false), 0);
				}
			}
		};
		// The prompts' '#GIYes#' / '#GINo#' as the bound keys (0x00752b70).
		questions.localize = localizeWithKeys;
		questions.onLine = [&chat](const std::string& line) { chat.addPersonal(line); };
		questions.onQuestion = [&chat, &options](const std::string& line) {
			chat.addQuestion(line);
			if (options.verbose) {
				std::printf("question: %s\n", line.c_str());
			}
		};
		questions.onClear = [&chat] { chat.clearQuestions(); };
		commanderMessages.onPositionFilled = [&questions] {
			questions.forget(dice::hfe::menu::HudQuestions::CommanderOffer);
		};
		// Made commander (2/0x21 for our player, 0x00756e07): the pending
		// questions answered no as retail does (their refusals sent, their
		// lines not), an offer of command kept; the scoreboard on its
		// Squads tab (+0xc8's 0x007ba1a0(1), scoreboard.setToggleShow 1);
		// the EMP, artillery and supply timers start (0x00756eb7..0x00756ed1).
		commanderMessages.onAssigned = [&] {
			questions.becameCommander();
			if (game::GameWorld::PlayerInfo me; hudPlayer(hudLocal(), me)) {
				round.noteCommanderAssigned(me.team);
			}
			const char* tabs[] = {"ToggleScore", "ToggleSquads", "ToggleManage", "ToggleServer"};
			for (int i = 0; i < 4; ++i) {
				hudManager.set(tabs[i], i == 1 ? 1.0f : 0.0f);
			}
		};
		const auto commanderMessage = [&](int id, int player) {
			game::GameWorld::PlayerInfo me, other;
			if (!hudPlayer(hudLocal(), me)) return;
			const bool known = hudPlayer(player, other);
			commanderMessages.handle(id, me.team, player == me.id, known && other.team == me.team);
		};
		// The squad manager's messages to our player (SquadMenu::squadMessage):
		// the lines, and a request to join our private squad as the
		// question's kind 0.
		squadMenu.onLine = [&chat](const std::string& line) { chat.addPersonal(line); };
		squadMenu.teamName = [&localization, &gameLogic](int team) {
			return localization.text("HUD_TEAMNAME_" + gameLogic.team(team == 1 ? 1 : 2).name);
		};
		squadMenu.onJoinRequest = [&questions](int player, const std::string& line) {
			questions.ask(dice::hfe::menu::HudQuestions::JoinRequest, player, line);
		};
		squadMenu.onLeaderOffer = [&questions, &localization] {
			questions.ask(dice::hfe::menu::HudQuestions::SquadLeader, 1, localization.text("HUD_HUD_SQUADLEADER_ACCEPTED")); // 0x00756d48
		};
		squadMenu.onLeftSquad = [&questions] { questions.leftSquad(); };
		squadMenu.onSound = [&sounds](const std::string& name) { sounds.playSound(name); }; // none shipped: silent, as retail
		squadMenu.onNewLeaderRadio = [&sayRadio] { sayRadio(3, "new_squadleader", 0); }; // TCSquad, 0x007580e3
		squadRequests.leaderRadio = [sayRadio](const std::string& voice, int value) { sayRadio(14, voice, value); };
		questions.onAnswer = [&](const dice::hfe::menu::HudQuestions::Question& q, bool yes, bool quiet) {
			using Q = dice::hfe::menu::HudQuestions;
			net::GameClient* server = joinedServer();
			if (q.kind == Q::SquadLeader) {
				// Kind 4 (0x0079d6e0): only a yes, and only while a bot leads
				// our squad and we do not: slot 0x3c (team, squad, us), the
				// server's own at once, a client's as SetSquadLeader.
				game::GameWorld::PlayerInfo me;
				const auto& all = hudPlayers();
				const bool botLeads = hudPlayer(hudLocal(), me) && std::any_of(all.begin(), all.end(), [&](const auto& p) {
					return p.team == me.team && p.squad == me.squad && p.squadLeader && p.ai;
				});
				if (yes && botLeads && me.squad > 0 && !me.squadLeader) {
					if (server) {
						server->setSquadLeader(me.squad);
					} else {
						round.setSquadLeader(me.team, me.squad, me.id);
					}
				}
				return;
			}
			if (q.kind == Q::JoinRequest) {
				// Kind 0 (0x0079d6e0): the leader's answer to the player who
				// asked: 2/0x13 or 2/0x12 with our squad to him (a client's
				// through the server), with yes the invite (slot 0x30); the
				// leader's line unless timed out, and a no answered puts the
				// player on the squad menu's list (0x007a7d10).
				game::GameWorld::PlayerInfo me, asking;
				if (!hudPlayer(hudLocal(), me) || !me.squadLeader || !hudPlayer(q.value, asking)) {
					return;
				}
				if (server) {
					server->answerJoinRequest(q.value, me.squad, yes);
				} else if (session.hosted) {
					session.hosted->answerJoinRequest(me.id, q.value, yes);
				} else if (yes) {
					round.setSquadInvite(q.value, me.squad, true); // a bot never answers it
				}
				if (!quiet) {
					if (!yes) {
						squadMenu.denyJoinRequest(q.value);
					}
					std::string line = localization.text(yes ? "HUD_HUD_SQUAD_GRANTED_TO_ACCESS_SQUAD" : "HUD_HUD_SQUAD_DENIED_TO_ACCESS_SQUAD");
					if (const size_t at = line.find("#PLAYERNAME#"); at != std::string::npos) {
						line.replace(at, 12, asking.name);
					}
					chat.addPersonal(line);
				}
				return;
			}
			if (q.kind == Q::Invite) {
				// Kind 1: yes joins the squad (the squad menu's 0x007a5410:
				// JoinSquad), no clears the invite (squad manager slot 0x30
				// with false: Invite without the leader bit); the leader
				// hears roger_that or negative (TCPlayer, slot 0x40's leader).
				int leader = -1;
				for (const game::GameWorld::PlayerInfo& p : hudPlayers()) {
					game::GameWorld::PlayerInfo me;
					if (hudPlayer(hudLocal(), me) && p.team == me.team && p.squad == q.value && p.squadLeader) {
						leader = p.id;
					}
				}
				if (server) {
					if (yes) {
						server->joinSquad(q.value);
					} else {
						server->invite(server->world().localPlayer(), q.value, false);
					}
				} else if (yes) {
					round.requestJoinSquad(round.localPlayer(), q.value);
				}
				if (!quiet && leader >= 0) {
					sayRadio(14, yes ? "roger_that" : "negative", leader);
				}
			} else if (q.kind == Q::Vote) {
				dice::hfe::menu::VoteMessages::Cast cast;
				game::GameWorld::PlayerInfo me;
				if (!voteMessages.castVote(q.value, yes, cast)) {
					return;
				}
				if (server) {
					server->castVote(cast.kind, cast.target, cast.choice);
				} else if (session.hosted && hudPlayer(hudLocal(), me)) {
					session.hosted->localVote(me.id, cast.kind, 4, cast.target, cast.choice);
				}
			} else if (q.kind == Q::CommanderOrder) {
				// Kind 2 (0x0079d6e0): yes passes the commander's order on as the
				// leader's own to his squad (slot 0x48; a client sends the
				// IssueSquadOrder, store 0), the commander hearing roger_that,
				// no says negative to him (TCPlayer, slot 0x78's commander; not
				// for a timed-out one); both then clear the commander's order
				// (SetAcceptOrder, flag 0, store 1, slot 0x24) and a client sends
				// the Request event's 2 / 3 (slot 0x318, 0x00511f80). Only for
				// the order asked about, and while we lead.
				game::GameWorld::PlayerInfo me;
				game::GameWorld::SquadOrder order;
				if (!hudPlayer(hudLocal(), me) || !me.squadLeader || !hudOrder(me.team, me.squad, order)
					|| !orderPrompt.current(me.team, me.squad, order.serial)) {
					return;
				}
				orderPrompt.clear();
				int commander = -1;
				for (const game::GameWorld::PlayerInfo& p : hudPlayers()) {
					if (p.team == me.team && p.commander) {
						commander = p.id;
					}
				}
				if (server) {
					if (yes) {
						server->issueOrder(0, me.squad, static_cast<int>(order.type), {order.position.x, order.position.y, order.position.z});
					}
					if (!quiet && commander >= 0) {
						sayRadio(14, yes ? "roger_that" : "negative", commander);
					}
					server->squadRequest(yes ? 2 : 3);
					server->answerOrder(me.squad, static_cast<int>(order.type), false);
				} else {
					round.answerOrder(round.localPlayer(), yes);
					if (yes) {
						// Slot 0x48's 2/0x1c to the leader himself (0x004c5360 -> 0x00756b60 case 0x1c), as a client hears it from the host.
						if (!spotRefused()) { // player slot 0x340 (0x00756b60 case 0x1c)
							chat.addPersonal(localization.text("HUD_HUD_SQUAD_ORDER_SENT_MEMBERS"));
							sayRadio(3, dice::hfe::menu::leaderOrderVoice(static_cast<int>(order.type), false), 0);
						}
					}
					if (!quiet && commander >= 0) {
						sayRadio(14, yes ? "roger_that" : "negative", commander);
					}
				}
			} else if (q.kind == Q::CommanderOffer) {
				// Kind 3: squad manager slot 0x68 (take it) or 0x6c (pass it
				// on) with HUD_HUD_DECLINED_COMMANDER.
				if (!yes && !quiet) {
					chat.addPersonal(localization.text("HUD_HUD_DECLINED_COMMANDER"));
				}
				if (server) {
					server->answerCommanderOffer(yes);
				} else {
					round.answerCommanderOffer(round.localPlayer(), yes);
				}
			}
		};
		// A vote's start for a voter is the question of kind 6 (0x005725e0
		// line 7 → 0x0079e440); its answer casts the vote (0x0079d6e0 case 6
		// → 0x00572390): a client's Vote event (phase 4), a host's to its
		// own votes.
		voteMessages.onVoteQuestion = [&questions](int kind, const std::string& line) {
			questions.ask(dice::hfe::menu::HudQuestions::Vote, kind, line);
		};
		voteMessages.onVoteQuestionGone = [&questions] { questions.forget(dice::hfe::menu::HudQuestions::Vote); };
		bindMethod(console, "Radio.answer", ConsoleAccess::Anyone, [&questions](bool yes) { questions.answer(yes); });
		int localOfferAsked = -1; // the local round's offer to our player, asked once
		const auto askCommanderOffer = [&questions, &localization, &gameLogic](int team) {
			std::string line = localization.text("HUD_HUD_COMMANDER_ACCEPTED");
			if (const size_t at = line.find("#TEAMNAME#"); at != std::string::npos) {
				line.replace(at, 10, localization.text("HUD_TEAMNAME_" + gameLogic.team(team == 1 ? 1 : 2).name));
			}
			questions.ask(dice::hfe::menu::HudQuestions::CommanderOffer, team, line);
		};
		squadRequests.onInfo = [&chat](const std::string& line) { chat.addInfo(line); };
		mapVote.onVote = [&](int map) {
			if (session.client && voteMessages.mayStart(1, map, false)) {
				session.client->startVote(1, map); // a map vote (0x00573df0, kind 1)
			} else if (!session.playlist.empty() && static_cast<size_t>(map) < session.playlist.size()) {
				// Offline the only voter carries it: the playlist goes on there.
				session.current = (static_cast<size_t>(map) + session.playlist.size() - 1) % session.playlist.size();
				session.roundsOnMap = session.roundsPerMap;
			}
		};
		// The scoreboard's boxes (Scoreboard.singleClick → 0x007bc590, by the
		// clicked column's type; the player's id in cell 9): the mute box
		// (column 6, type 7) turns a player's voice on or off; the Manage
		// tab's kick box (column 8, types 10 / 11) starts a kick vote
		// against him (the vote object 0x00572320, its gate 0x005722e0 and
		// start 0x00573f20: not oneself, not the host, none running or
		// within the wait, else the line; a client sends the Vote event,
		// kind 2, a host's goes to its own votes, 0x00573f20's event 0/0xf).
		bindMethod(console, "Scoreboard.singleClick", ConsoleAccess::Anyone, [&](int list) {
			const auto& click = hudManager.lastListClick();
			const std::string id = hudManager.listCell(list, click.row, 9);
			if (id.empty()) {
				return;
			}
			const int player = std::atoi(id.c_str());
			if (click.column == 6 && session.voice) {
				session.voice->client().setMuted(player, !session.voice->client().muted(player));
			}
			if (click.column == 8 && hudManager.number("ToggleManage") != 0
				&& !hudManager.listCell(list, click.row, 8).empty()) {
				if (!voteMessages.mayStartKick(player, false)) {
					return;
				}
				if (net::GameClient* server = joinedServer()) {
					server->startVote(game::Votes::kKick, player);
				} else if (session.hosted) {
					game::GameWorld::PlayerInfo me;
					if (hudPlayer(hudLocal(), me)) {
						session.hosted->localVote(me.id, game::Votes::kKick, 0, player, 0);
					}
				}
			}
		});
		// The commander's zoom buttons (Commander.<asset>Zoom, slots 0x370..
		// 0x380 → 0x398, 0x007d8e00): the view to the asset; on a server
		// the CommanderCam event (0x24: x, the camera's height, z).
		const auto zoomTo = [&](float x, float z) {
			// A local round's camera keeps 80 m inside the terrain (0x005f8170).
			if (!session.client) {
				g_overheadCamera.moveTo(x, z);
				x = g_overheadCamera.x;
				z = g_overheadCamera.z;
			}
			g_commanderView = std::make_pair(x, z);
			hudManager.setCommanderMapZoom(2); // the overhead view (0x007d7f90: the map's zoom 2)
			if (session.client) {
				net::GameEvent cam;
				cam.type = net::kEvCommanderCam;
				const float xyz[3] = {x, 80.0f, z}; // HudManager +0x2d0: 80 until the camera template says
				for (const float v : xyz) {
					uint32_t bits = 0;
					std::memcpy(&bits, &v, 4);
					cam.values.push_back(bits);
				}
				session.client->sendEvent(cam);
			}
		};
		for (const auto& [name, ability] : std::vector<std::pair<std::string, Ability>> {{"artilleryZoom", Ability::Artillery},
				 {"satelliteZoom", Ability::Satellite}, {"uavZoom", Ability::Uav}, {"orbitalStrikeZoom", Ability::OrbitalStrike}}) {
			const Ability tool = ability;
			bindMethod(console, "Commander." + name, ConsoleAccess::Anyone, [&, tool] {
				float x = 0, z = 0;
				if (assetAt(tool, x, z)) {
					zoomTo(x, z);
				}
			});
		}
		bindMethod(console, "Commander.moveTitanZoom", ConsoleAccess::Anyone, [&] {
			if (const world::Object* titan = round.objects().find(round.titanOf(myTeam()))) {
				zoomTo(titan->position().x, titan->position().z);
			}
		});
		// Commander.zoomCommander (0x0077168e -> HUD slot 0x39c, 0x007d7be0;
		// the CommanderZoomFCT button): the map's zoom index steps
		// (0x0077e850(-1, 1): up while below the last, then back to 0; the
		// overhead view at 2), the map's cursor becomes the world's point
		// (slot 0x3a0, 0x007d8ec0) and the camera goes there (slot 0x398:
		// CommanderCam).
		const auto sendCommanderCam = [&](float x, float z) {
			if (!joinedServer()) {
				g_overheadCamera.moveTo(x, z);
				x = g_overheadCamera.x;
				z = g_overheadCamera.z;
			}
			g_commanderView = std::make_pair(x, z);
			if (net::GameClient* server = joinedServer()) {
				net::GameEvent cam;
				cam.type = net::kEvCommanderCam;
				const float xyz[3] = {x, 80.0f, z};
				for (const float v : xyz) {
					uint32_t bits = 0;
					std::memcpy(&bits, &v, 4);
					cam.values.push_back(bits);
				}
				server->sendEvent(cam);
			}
		};
		bindMethod(console, "Commander.zoomCommander", ConsoleAccess::Anyone, [&] {
			const int zoom = hudManager.commanderMapZoom();
			float x = 0, z = 0;
			const auto point = mapMenuPoint.value_or(std::make_pair(hudManager.pointerX(), hudManager.pointerY()));
			const bool at = hudManager.mapWorldAt(point.first, point.second, x, z);
			hudManager.setCommanderMapZoom(dice::hfe::menu::commanderZoomStep(zoom));
			if (at) {
				sendCommanderCam(x, z);
			}
			return true;
		});
		// Commander.detailedView (0x0077161d -> slot 0x394, 0x007d8db0; the
		// Commander rose's DETAILVIEW): HUD +0x2f4 holds the commander screen
		// open (0x00754290 forces its input while set) and keeps the overhead
		// camera's point (+0x2f8..+0x300); leaving the screen sends
		// CommanderCam there and sets the map's zoom 2.
		bindMethod(console, "Commander.detailedView", ConsoleAccess::Anyone, [&] {
			game::GameWorld::PlayerInfo me;
			const bool known = hudPlayer(hudLocal(), me);
			const auto [x, z] = dice::hfe::menu::detailedViewPoint(g_commanderView ? &*g_commanderView : nullptr, known ? &me : nullptr);
			sendCommanderCam(x, z);
			hudManager.setCommanderMapZoom(2);
			commanderScreen = true;
		});
		// Commander.spottedMouseOver <n> (0x00771b67 -> slot 0x450,
		// 0x00751f80): Spotted<i>MouseOver = (i == n) for i 1..11.
		bindMethod(console, "Commander.spottedMouseOver", ConsoleAccess::Anyone,
			[&](int n) { dice::hfe::menu::spottedMouseOver(hudManager, n); });
		// CommanderMenu.sendRadioMessage <voice> <channel> (0x00771fe2 ->
		// slot 0x2c4 -> 0x007a9f60): the message to each selected squad
		// (Game slot 0x50, the spam check on the first only), then no squad
		// shows (+0xac) and state 0x11 goes back to 0x10.
		bindMethod(console, "CommanderMenu.sendRadioMessage", ConsoleAccess::Anyone,
			[&](std::string voice, std::string channel) {
				const int target = game::GameWorld::targetChannel(channel);
				commanderMenu.sendRadioMessage([&](int squad, bool first) { sayRadio(target, voice, squad, first); });
			});
		// SquadManager.joinSquad <squad> / leaveSquad <squad> (0x004192c1 /
		// 0x004193a3 -> Game slots 0xb4 / 0xb8 -> the squad manager's 0x34 /
		// 0x38 with our team and id: a client's JoinSquad / LeaveSquad).
		bindMethod(console, "SquadManager.joinSquad", ConsoleAccess::Anyone, [&](int squad) {
			if (net::GameClient* server = joinedServer()) {
				server->joinSquad(squad);
			} else {
				round.requestJoinSquad(round.localPlayer(), squad); // 0x34: 0x004c7290
			}
		});
		const auto leave = [&](int squad) {
			if (net::GameClient* server = joinedServer()) {
				server->leaveSquad(squad);
				return;
			}
			game::GameWorld::PlayerInfo me;
			if (round.playerInfo(round.localPlayer(), me) && me.squad == squad && squad > 0) {
				round.joinSquad(round.localPlayer(), 0);
			}
		};
		bindMethod(console, "SquadManager.leaveSquad", ConsoleAccess::Anyone, leave);
		// Squad.leaveSquad (0x00771bdd -> slot 0x30c, 0x007d6750): out of our
		// squad (slot 0x38) and its invite cleared (slot 0x30, no leader bit).
		bindMethod(console, "Squad.leaveSquad", ConsoleAccess::Anyone, [&] {
			game::GameWorld::PlayerInfo me;
			if (!hudPlayer(hudLocal(), me) || me.squad <= 0) {
				return;
			}
			leave(me.squad);
			if (net::GameClient* server = joinedServer()) {
				server->invite(server->world().localPlayer(), me.squad, false);
			}
		});
		// SquadManager.changeSquadName <name> <bool> (0x004195aa -> slot
		// 0xc4, 0x0042cff0; the bool unused): our squad named, the server
		// refusing a squad that isn't empty (0x004c6720) with 2/0xf. So in
		// effect it names a new squad.
		bindMethod(console, "SquadManager.changeSquadName", ConsoleAccess::Anyone, [&](std::string name, bool) {
			game::GameWorld::PlayerInfo me;
			if (!hudPlayer(hudLocal(), me)) {
				return;
			}
			// Offline the local round's squad has us in it: refused, as
			// the server would.
			if (net::GameClient* server = joinedServer()) {
				server->setSquadName(me.squad, name);
			}
		}, 1);
		// SquadLeader.sendRequestForOrder (0x00770a7e -> slot 0x314,
		// 0x007c7cd0; the SquadLeader rose's needorders): req_new_order to
		// the commander, then the Request event of kind 1 (0x007c7d50).
		bindMethod(console, "SquadLeader.sendRequestForOrder", ConsoleAccess::Anyone, [&] {
			dice::hfe::menu::sendRequestForOrder([&](int channel, const std::string& voice) { sayRadio(channel, voice, 0, true); },
				[&](int kind) {
					if (net::GameClient* server = joinedServer()) {
						server->squadRequest(kind);
						return;
					}
					// A server's own player (0x007c7d50 applies the event at once): the same handler as a client's.
					game::GameWorld::PlayerInfo me;
					if (hudPlayer(hudLocal(), me)) {
						round.requestNewOrder(round.localPlayer(), me.team, me.squad, kind);
					}
				});
		});
		// SquadLeader.issueSquadRequest (0x00770b5f -> slot 0x3b0,
		// 0x007d6820): the rose's order (+0x284 at +0x28c, as the T press
		// prepared it), through sendOrder's handler.
		bindMethod(console, "SquadLeader.issueSquadRequest", ConsoleAccess::Anyone, [&] {
			dice::hfe::menu::issueSquadRequest(roseOrder, [&](int kind, float x, float z, uint32_t object) {
				if (placeAtWorld) {
					armedTool.reset();
					armedObject = object;
					armedOrder = game::GameWorld::orderTypeFromKind(kind);
					leaderOrder = true;
					placeAtWorld(x, z);
				}
			});
		});
		// Death counters tell us which players died this frame. Read each
		// victim's recorded killer so simultaneous deaths are credited separately.
		std::map<int, int> deathCounts;
		const auto trackKills = [&] {
			const auto players = round.playerList();
			game::GameWorld::PlayerInfo me;
			round.playerInfo(round.localPlayer(), me);
			for (const auto& v : players) {
				if (v.deaths <= std::exchange(deathCounts[v.id], v.deaths)) {
					continue;
				}
				game::GameWorld::PlayerInfo k;
				const bool byOther = v.killer >= 0 && v.killer != v.id && round.playerInfo(v.killer, k);
				std::string weapon;
				if (byOther) {
					const world::ObjectTemplate *vehicle = nullptr, *gun = nullptr;
					round.killTemplates(k, vehicle, gun);
					weapon = dice::hfe::menu::HudChat::killWeapon(vehicle, gun,
						enhancedSettings.enabled && enhancedSettings.killWeaponNames);
				}
				const auto speaker = !byOther                ? dice::hfe::menu::HudChat::Speaker::Neutral
					: k.team == me.team && k.squad && k.squad == me.squad ? dice::hfe::menu::HudChat::Speaker::Squad
					: k.team == me.team                     ? dice::hfe::menu::HudChat::Speaker::Team
															: dice::hfe::menu::HudChat::Speaker::Enemy;
				chat.addKill(byOther ? k.name : std::string(), v.name, weapon, byOther && k.team == v.team, speaker);
				// HUD event 3/14 (0x0075a07a): the local, non-commander killer, enemy team only.
				if (byOther && k.id == round.localPlayer() && k.team != v.team && !k.commander) {
					chat.addKillScore(v.name);
				}
				// Retail (0x0075a268) says it only for another player's kill: none with no
				// killer (a commander's strike, the world) or our own (HUD_HUD_KILLEDBY_MYSELF).
				if (v.id == round.localPlayer() && byOther) {
					chat.setKilledBy(k.name);
				}
			}
			if (me.alive) {
				chat.setKilledBy("");
			}
		};
		// A click on the map with a tool or order armed: used there.
		const auto commanderClick = [&](float x, float y) {
			float worldX = 0, worldZ = 0;
			// The mini-map tab (0x007e7d00, button 1): the commander's camera
			// to the point under the click (slot 0x398).
			if (commanderScreen && hudManager.miniMapWorldAt(x, y, worldX, worldZ)) {
				sendCommanderCam(worldX, worldZ);
				return true;
			}
			if (moveTitanArmed && hudManager.mapWorldAt(x, y, worldX, worldZ)) {
				moveTitanArmed = false;
				if (net::GameClient* server = joinedServer()) {
					server->commanderTool(net::CommanderToolUse::MoveTitan, worldX, worldZ); // Titan, kind 1 (0x0050f1f0)
					return true;
				}
				const auto answer = round.moveTitan(myTeam(), worldX, worldZ);
				std::printf("titan move: %s\n", answer == game::GameWorld::TitanMove::Accepted ? "AUTO_TITAN_CC_moveaccepted"
						: answer == game::GameWorld::TitanMove::Unable                  ? "AUTO_TITAN_CC_unablemove"
																						: "refused");
				if (answer == game::GameWorld::TitanMove::Accepted || answer == game::GameWorld::TitanMove::Unable) {
					round.hearRadio(round.localPlayer(), 2,
						answer == game::GameWorld::TitanMove::Accepted ? "AUTO_TITAN_CC_moveaccepted" : "AUTO_TITAN_CC_unablemove");
				}
				return true;
			}
			if ((!armedTool && !armedOrder) || !hudManager.mapWorldAt(x, y, worldX, worldZ)) {
				return false;
			}
			return placeAtWorld(worldX, worldZ);
		};
		placeAtWorld = [&](float worldX, float worldZ) {
			if (!armedTool && !armedOrder) {
				return false;
			}
			if (armedTool) {
				// 0x007d8370: a UAV sent lets 0x16 UAVplaced through and holds
				// 0x13 place_UAV again (neither has a case in 0x00646cb0, so
				// neither shows).
				const bool used = !toolRefused(*armedTool) && useTool(*armedTool, worldX, worldZ);
				if (used && g_hudSound && !(joinedServer() && isStrike(*armedTool))) {
					g_hudSound("mapAction");
				}
				if (used && *armedTool == Ability::Uav) {
					helpPopups.enableTutorial(0x16);
					helpPopups.disableTutorial(0x13);
				}
			} else {
				if (leaderOrder) {
					// The leader's own squad's (a joined game's: IssueSquadOrder store 0).
					game::GameWorld::PlayerInfo me;
					if (net::GameClient* server = joinedServer()) {
						if (hudPlayer(hudLocal(), me) && me.squadLeader) {
							server->issueOrder(0, me.squad, static_cast<int>(*armedOrder),
								{worldX, round.terrainHeight(worldX, worldZ), worldZ},
								g_remoteHud && armedObject ? g_remoteHud->ghostOf(armedObject) : 0);
						}
					} else if (round.issueSquadLeaderOrder(round.localPlayer(), *armedOrder, worldX, worldZ, armedObject)) {
						// 0x00756b60 case 0x1c: the leader's own line and his voice (the squad's members hear it as 0x17).
						if (!spotRefused()) { // player slot 0x340 (0x00756b60 case 0x1c)
							chat.addPersonal(localization.text("HUD_HUD_SQUAD_ORDER_SENT_MEMBERS"));
							sayRadio(3, dice::hfe::menu::leaderOrderVoice(static_cast<int>(*armedOrder), armedObject != 0), 0);
						}
					}
				} else if (!commanderMenu.selected().empty()) {
					// The squads selected on the commander screen (0x007d6ab0).
					for (const int squad : commanderMenu.selected()) {
						orderSquad(squad, *armedOrder, worldX, worldZ, armedObject);
					}
				} else if (const int squad = nearestSquad(worldX, worldZ)) {
					orderSquad(squad, *armedOrder, worldX, worldZ, armedObject);
				}
			}
			armedTool.reset();
			armedOrder.reset();
			armedObject = 0;
			return true;
		};
		placeAt = commanderClick;
		// The map's right click (Bf2MenuMapNode's event handler 0x00788a90,
		// its case for event 0x15 at 0x00788c00):
		// OrderMenuPosX/Y the click, MinimapRMBMenuState what is under it
		// (0x00782d90: 2 / 3 the player's / the enemy's Titan, 4 / 5 / 6 a
		// control point of his team / the enemy's / neutral, 0 one of his
		// commander's assets, 7 nothing), then the menu for his role: the
		// commander's (state 0x16), a squad leader's (0x15), the others'
		// (0x14); the HUD lists stack each menu's rows there.
		const auto mapRightClick = [&](float x, float y) {
			float worldX = 0, worldZ = 0;
			game::GameWorld::PlayerInfo me;
			if (!hudManager.mapWorldAt(x, y, worldX, worldZ) || !hudPlayer(hudLocal(), me)) {
				g_mapMenu = 0;
				mapMenuPoint.reset();
				return false;
			}
			hudManager.set("OrderMenuPosX", std::floor(x));
			hudManager.set("OrderMenuPosY", std::floor(y));
			// What is under it: within 16 pixels of the map (as its icons).
			float sx0 = 0, sz0 = 0, sx1 = 0, sz1 = 0;
			hudManager.mapWorldAt(x - 16, y - 16, sx0, sz0);
			hudManager.mapWorldAt(x + 16, y + 16, sx1, sz1);
			const float reach = std::max(std::abs(sx1 - sx0), std::abs(sz1 - sz0)) * 0.5f;
			const auto near = [&](float px, float pz) {
				return (px - worldX) * (px - worldX) + (pz - worldZ) * (pz - worldZ) < reach * reach;
			};
			int state = 7;
			mapMenuObject = 0;
			for (const int side : {me.team, 3 - me.team}) {
				if (const world::Object* titan = round.objects().find(round.titanOf(side))) {
					if (state == 7 && near(titan->position().x, titan->position().z)) {
						state = side == me.team ? 2 : 3;
						mapMenuObject = titan->id();
					}
				}
			}
			for (const auto& point : round.controlPointList()) {
				if (state == 7 && near(point.position.x, point.position.z)) {
					state = point.team == me.team ? 4 : point.team != 0 ? 5 : 6;
					for (const auto& cp : round.controlPoints()) {
						mapMenuObject = cp.id == point.id && cp.object ? cp.object->id() : mapMenuObject; // +0xdc4 (0x00782d90)
					}
				}
			}
			for (const Ability tool : {Ability::Artillery, Ability::Uav, Ability::Satellite, Ability::OrbitalStrike}) {
				float ax = 0, az = 0;
				if (state == 7 && assetAt(tool, ax, az) && near(ax, az)) {
					state = 0;
				}
			}
			hudManager.set("MinimapRMBMenuState", static_cast<float>(state));
			g_mapMenu = me.commander ? 0x16 : me.squadLeader ? 0x15 : 0x14;
			mapMenuPoint = std::make_pair(x, y);
			captureSpot();
			return true;
		};
		// The bots' navigation mesh (coop and single-player levels have one).
		std::optional<ai::NavMesh> navMesh, vehicleNavMesh;
		std::optional<ai::AerialHeights> aerialHeights;
		if (options.bots > 0) {
			std::vector<uint8_t> qtr, clb;
			const std::string base = "Levels/" + aiLevel + "/AIPathFinding/Infantry";
			if (files.readFile(base + ".qtr", qtr) && files.readFile(base + ".clb", clb)) {
				std::string error;
				navMesh = ai::parseNavMesh(qtr, clb, &error);
				std::printf("navigation mesh: %s\n", navMesh ? "loaded" : error.c_str());
			} else {
				std::printf("navigation mesh: none for this level\n");
			}
			bots.setNavMesh(navMesh ? &*navMesh : nullptr);
			const std::string vehicleBase = "Levels/" + aiLevel + "/AIPathFinding/Vehicle";
			if (files.readFile(vehicleBase + ".qtr", qtr) && files.readFile(vehicleBase + ".clb", clb)) {
				vehicleNavMesh = ai::parseNavMesh(qtr, clb);
			}
			bots.setVehicleNavMesh(vehicleNavMesh ? &*vehicleNavMesh : nullptr);
			std::vector<uint8_t> ahm;
			if (files.readFile("Levels/" + aiLevel + "/AIPathFinding/AerialHeighMap.ahm", ahm)) {
				aerialHeights = ai::parseAerialHeights(ahm);
			}
			std::printf("flight heights: %s\n", aerialHeights ? "loaded" : "none for this level, the terrain's");
			bots.setAerialHeights(aerialHeights ? &*aerialHeights : nullptr);
		}
		// Animation systems are built by their scripts when a soldier or
		// weapon first needs one, after the global value holders.
		bool valueHoldersLoaded = false;
		const auto loadAnimationSystem = [&](const std::string& path) {
			std::string output;
			if (!valueHoldersLoaded) {
				valueHoldersLoaded = true;
				console.run("Objects/Soldiers/Common/Animations/ValueHolders.inc", {}, output);
			}
			return animationSystems.get(path, [&] { console.run(path, {}, output); });
		};
		round.setAnimationSystems(&animationSystems, loadAnimationSystem);
		// The player's camera: first person by default (--camera-mode third
		// for the chase view), its first-person systems built the same way.
		PlayerCamera playerCamera(round, animationSystems, loadAnimationSystem);
		playerCamera.setChaseRoll(&enhancedSettings.enabled, &enhancedSettings.chaseRoll);
		playerCamera.firstPerson = playerCamera.spawnFirstPerson = options.cameraMode != "third";
		// enhanced.followFirstPerson: a followed player's own first person
		// (g_follow, PlayerCamera::setSubject), drawn instead of the local
		// player's camera while g_follow.active (the view, the first-person
		// pass, the cockpit, the HUD's zoom and camera mode).
		PlayerCamera followCamera(round, animationSystems, loadAnimationSystem);
		g_follow = {};
		g_followHud = options.followHud;
		const auto shownCamera = [&]() -> PlayerCamera& { return g_follow.active ? followCamera : playerCamera; };
		// The followed player's first person for the viewer: his eye or his
		// seat's camera at the tick, blended between ticks as a seat's view
		// is (not as the local soldier's eye, which the local mouse turns).
		const auto followView = [&followCamera](ViewerOptions::PlayerView& view) {
			followCamera.setBlend(view.blendAlpha);
			PlayerCamera::View eye;
			if (!g_follow.active || !followCamera.view(eye, view.aspect)) {
				return false;
			}
			const float aspect = view.aspect, alpha = view.blendAlpha;
			view = {eye.position[0], eye.position[1], eye.position[2], eye.yaw * 57.29578f};
			view.aspect = aspect;
			view.blendAlpha = alpha;
			view.firstPerson = true;
			std::copy(eye.position.begin(), eye.position.end(), view.eye);
			view.eyeYaw = eye.yaw;
			view.eyePitch = eye.pitch;
			view.fovY = eye.fovY;
			view.eyeRoll = eye.roll;
			view.eyeHeight = view.eyeTarget = eye.eyeHeight;
			return true;
		};
		// FreeCam.* (the HUD manager's slots 0x130 / 0x134, 0x00752050 /
		// 0x00752150): the next player to follow, the free and following
		// cameras swapped.
		// For a spectator on a server each change goes up as JoinAsSpectator
		// (kind 6 with the player followed; the new mode).
		bindMethod(console, "FreeCam.togglePlayer", ConsoleAccess::Anyone, [&playerCamera, &session](bool) {
			playerCamera.nextPlayer();
			if (session.client && playerCamera.spectator) {
				session.client->spectatorCamera(net::JoinAsSpectatorInfo::kCameraFollow, playerCamera.followedPlayer());
			}
		});
		bindMethod(console, "FreeCam.toggleCamera", ConsoleAccess::Anyone, [&playerCamera, &session] {
			if (const int mode = playerCamera.toggleSpectatorCamera(); mode != 0 && session.client) {
				session.client->spectatorCamera(mode, playerCamera.followedPlayer());
			}
		});
		if (session.admin) {
			// A hosted or local game's own sv.* camera rules.
			playerCamera.allowExternalViews = session.admin->settings.allowExternalViews;
			playerCamera.allowNoseCam = session.admin->settings.allowNoseCam;
			playerCamera.allowFreeCam = session.admin->settings.allowFreeCam;
		}
		// The effect bundles the world's objects carry (engines, exhausts,
		// trails), following them (effects::ObjectEffects).
		effects::EffectManager objectEffects(templates, 0x2f6b1d3u);
		// The round can emit particles before the renderer's first frame,
		// including all the simulation ticks for a scripted screenshot.
		objectEffects.setWater(heightmaps.hasSea(), heightmaps.seaWaterLevel());
		round.effects().setWater(heightmaps.hasSea(), heightmaps.seaWaterLevel());
		effects::ObjectEffects objectEffectBundles(templates);
		// Bone parts carry their bundles as the renderer draws them.
		objectEffectBundles.setPartBone([&round](uint32_t object, const std::string& part, std::array<float, 16>& local) {
			return round.partBone(object, part, local);
		});
		// The rounds' own bundles (trails) and meshes (client::RoundVisuals).
		client::RoundVisuals roundVisuals(templates);
		// The wheel and draft bundles' ground: the water, else what the
		// projectiles' collision meets (its point taken on the terrain under
		// it, or the ray's middle on an object), and the materials' effect.
		objectEffectBundles.setGround(
			[&round](const physics::Vec3& from, const physics::Vec3& to, uint32_t ignore, physics::Vec3& hit,
				uint32_t& material) {
				float sea = 0;
				if (round.waterLevel(sea) && from.y >= sea && to.y < sea) {
					const float t = (from.y - sea) / std::max(from.y - to.y, 1e-4f);
					const float ground = round.terrainHeight(from.x + (to.x - from.x) * t, from.z + (to.z - from.z) * t);
					if (ground < sea) {
						hit = from + (to - from) * t;
						material = 1; // the water's (MaterialManager's cells x/1: the *_water effects)
						return true;
					}
				}
				if (!round.groundMaterialAlong(from, to, ignore, material)) {
					return false;
				}
				const float ground = round.terrainHeight(to.x, to.z);
				hit = ground >= to.y && ground <= from.y ? physics::Vec3 {to.x, ground, to.z} : (from + to) * 0.5f;
				return true;
			},
			[&materials](uint32_t bundle, uint32_t ground) {
				return materials.groundEffectTemplate(bundle, ground);
			});
		client::RemoteStrikes remoteStrikes; // a joined client's strikes (RemoteGuns.h)
		std::map<const world::ObjectTemplate*, bool> projectileEffectTemplates;
		std::map<uint32_t, uint32_t> projectileEffectIds;
		uint32_t nextProjectileEffectId = 0x80000000u;
		const auto stepObjectEffects = [&] {
			std::vector<effects::ObjectEffects::ObjectState> states;
			states.reserve(objects.objects().size());
			std::set<uint32_t> usedEffectIds;
			const std::map<uint32_t, uint32_t> fired = round.takeObjectEffectEvents();
			auto weaponFires = round.takeObjectWeaponFires();
			for (const auto& object : objects.objects()) {
				usedEffectIds.insert(object->id());
				effects::ObjectEffects::ObjectState state;
				state.id = object->id();
				state.objectTemplate = object->objectTemplate();
				state.position = {object->position().x, object->position().y, object->position().z};
				state.rotation = physics::Mat3::fromYawPitchRoll(
					{object->rotation().x, object->rotation().y, object->rotation().z});
				// A player in a control object (event 4; soldiers get none).
				state.occupied = state.objectTemplate && state.objectTemplate->typeName() != "Soldier"
					&& round.playerOf(state.id) >= 0;
				// The cold breath (0x00588830): not the local player's own
				// soldier seen in first person, not with a kit that has
				// disableBreathEffect (+0x384), not in a vehicle (+0x264).
				state.coldBreath = coldBreath.useColdBreath && state.objectTemplate
					&& state.objectTemplate->typeName() == "Soldier"
					&& !(state.id == round.playerObject() && playerCamera.firstPerson);
				if (state.coldBreath) {
					game::GameWorld::PlayerInfo info;
					const int player = round.playerOf(state.id);
					if (player >= 0 && round.playerInfo(player, info) && info.soldier == state.id) {
						const world::Object* kit = info.kit ? objects.find(info.kit) : nullptr;
						bool disabled = false;
						if (kit && kit->objectTemplate()) {
							const auto& kitSettings = kit->objectTemplate()->settings();
							const auto it = kitSettings.find("disableBreathEffect");
							disabled = it != kitSettings.end() && std::atoi(it->second.c_str()) != 0;
						}
						state.coldBreath = info.vehicle == 0 && !disabled;
					}
				}
				// A soldier seated in a vehicle: his depth-gated bundles
				// (e_sold_swim) stay off (0x0061a760).
				if (state.objectTemplate && state.objectTemplate->typeName() == "Soldier") {
					game::GameWorld::PlayerInfo seat;
					const int player = round.playerOf(state.id);
					state.seated = player >= 0 && round.playerInfo(player, seat) && seat.soldier == state.id && seat.vehicle != 0;
				}
				// A vehicle's wheels and throttle (the wheel bundles' contact
				// and FromEngine).
				if (const game::Vehicle* vehicle = round.vehicle(state.id)) {
					state.boosting = vehicle->sprint().sprinting();
					state.engine = state.occupied ? std::min(std::fabs(vehicle->input().throttle), 1.0f) : 0.0f;
					const physics::Vec3 up = state.rotation.rows[1];
					for (const game::Vehicle::Wheel& wheel : vehicle->wheels()) {
						effects::ObjectEffects::ObjectState::WheelContact contact;
						contact.spring = wheel.spring;
						contact.contact = wheel.contact;
						contact.point = state.position + state.rotation.transform(wheel.mount) + up * (wheel.compression - wheel.radius);
						state.wheels.push_back(contact);
					}
				}
				// The local player's vehicle seen from inside (the inside or
				// nose view): its bundles' first-person form, unless it or his
				// seat is neverDrawAs1p (the Titans) (0x006187c0).
				state.firstPerson = state.occupied
					&& (playerCamera.mode() == game::camera::Mode::Inside || playerCamera.mode() == game::camera::Mode::Nose)
					&& round.firstPersonEffects(state.id);
				if (!fired.empty()) {
					const auto it = fired.find(state.id);
					state.effects = it != fired.end() ? it->second : 0;
				}
				if (const auto it = weaponFires.find(state.id); it != weaponFires.end()) {
					for (const auto& fire : it->second) {
						state.firedWeapons.push_back({fire.weapon, fire.seat});
					}
				}
				states.push_back(state);
			}
			roundVisuals.appendEffectStates(round.projectiles(), states);
			objectEffectBundles.update(states, objectEffects,
				[&round](uint32_t object, const std::string& part, physics::Vec3& offset, physics::Vec3& rotation) {
					world::Vec3 o, r;
					if (!round.partPose(object, part, o, r)) {
						return false;
					}
					offset = {o.x, o.y, o.z};
					rotation = {r.x, r.y, r.z};
					return true;
				});
			// The commanders' strike firearms, fired where 0x005a0bf0 moved
			// them: event 0 to their children there (the EMP strike's
			// GEB_emp_strike), turned as the firearm sits in its asset. A
			// host tells its clients of each (HostedGame::strikeFired); a
			// joined client fires the asset's firearm as the server's
			// event says (client::RemoteStrikes, 0x0050eeb0).
			const auto strikeAt = [&](uint32_t assetId, const std::string& fireArmName, const physics::Vec3& at) {
				const world::ObjectTemplate* fireArm = templates.find(fireArmName);
				const world::Object* asset = objects.find(assetId);
				if (!fireArm) {
					return;
				}
				physics::Mat3 turn;
				if (asset && asset->objectTemplate()) {
					turn = physics::Mat3::fromYawPitchRoll({asset->rotation().x, asset->rotation().y, asset->rotation().z});
					for (const world::ChildTemplate& child : asset->objectTemplate()->children()) {
						if (child.name.size() == fireArmName.size()
							&& std::equal(child.name.begin(), child.name.end(), fireArmName.begin(), [](char a, char b) {
								   return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
							   })) {
							turn = physics::Mat3::fromYawPitchRoll({child.rotation.x, child.rotation.y, child.rotation.z}) * turn;
							break;
						}
					}
				}
				objectEffectBundles.weaponFiredAt(*fireArm, at, turn, objectEffects);
			};
			for (const game::GameWorld::StrikeFired& strike : round.takeStrikeFires()) {
				if (session.hosted) {
					session.hosted->strikeFired(strike);
				}
				strikeAt(strike.asset, strike.fireArm, strike.at);
			}
			for (const client::RemoteStrikes::Round& strike : remoteStrikes.step(1.0f / 30.0f)) {
				strikeAt(strike.asset, strike.fireArm, strike.at);
			}
			// The WindManager's local winds: the objects' WindAffectors.
			windSettings.localWinds = objectEffectBundles.localWinds();
			round.effects().appendLocalWinds(windSettings.localWinds); // the explosions'
			objectEffects.update(1.0f / 30.0f);
		};
		// Sound, once a tick (GameAudio.h): the listener at the camera, what
		// the round and the effects started, then the manager's update.
		GameAudio gameAudio(round, objects, templates, sounds, gameSounds, options.dedicated ? nullptr : &voices);
#if BF2142_HAS_STEAM_AUDIO
		// Enhanced mode: the 3D sounds' occlusion through the level's static
		// meshes (their soldier LOD; not the terrain).
		sound::SteamAudioOcclusion steamAudio; // built once the round's static collision is (startRound)
#endif
		// The calls the local player hears go on the callers' name tags
		// (events 0x33..0x37, 0x100f19c0; a man-down player's "medic" is the
		// revive call).
		// The radio's text (0x0042d7f0 -> 0x0042bef0): a sender's as his
		// chat line (slot 0x158, ChatList 0x007b4cd0), else a game line;
		// before it, or instead of it, the important message
		// (menu::radioTextLines, 0x0042e0c0).
		gameAudio.onRadioText = [&hudPlayer, &hudLocal, &chat, &localization, &importantMessage, &hudManager](
									int sender, int, const std::string& id) {
			const dice::hfe::menu::RadioTextLines lines = dice::hfe::menu::radioTextLines(id,
				[&localization](const std::string& key) { return localization.find(key); });
			if (!lines.important.empty()) {
				importantMessage.show(hudManager, lines.important, 5.0f);
			}
			if (!lines.chat) {
				return;
			}
			const std::string line = localization.text(id);
			game::GameWorld::PlayerInfo from, me;
			if (sender < 0 || !hudPlayer(sender, from)) {
				chat.addInfo(line);
				return;
			}
			hudPlayer(hudLocal(), me);
			// Another player's message (0x0042bef0 kind 3) flashes his tag
			// (local message 2/0x41, ECHudHEFireFlashStart).
			if (sender != me.id) {
				if (g_nametags) {
					g_nametags->radioFlash(sender);
				}
				// The map's marker for him (0x007918d0 case 0x41): one at a time, not restarted.
				g_mapRadioFlashes.emplace(sender, 12.0f);
				if (g_inputTrace) {
					std::printf("map-radio-flash player=%d id=%s\n", sender, id.c_str());
				}
			}
			using Speaker = dice::hfe::menu::HudChat::Speaker;
			const Speaker speaker = from.commander ? Speaker::Commander
				: from.team == me.team && from.squad && from.squad == me.squad ? Speaker::Squad
				: from.team == me.team ? Speaker::Team : Speaker::Enemy;
			chat.addChat(from.name, line, 0, speaker, !from.alive);
		};
		// The name tags' calls come only through the game's slot 0xd8
		// (0x0042d220: Radio.callFor*, and the revive calls 0x36 / 0x37,
		// 0x00585df0 / 0x00587b90: ReviveCalls, g_sayCall and onTicks' bots)
		// and, joined, the Spotted event's message;
		// nothing of AIDLL's calls it: a bot's "medic" is a plain
		// RadioMessage (AIDLL's send, 0x00896270, event 6 / vtable 0x009284b0),
		// whose handler 0x0042e0c0 plays the voice and the text and lights no
		// tag.
		// The indoor level's rays (0x007fa100) against the level, the hit's
		// distance found by halving.
		sounds.setRayTest([&round](const sound::Vec3& from, const sound::Vec3& to, float& distance) {
			const physics::Vec3 a {from.x, from.y, from.z}, b {to.x, to.y, to.z};
			if (round.lineOfSight(a, b)) {
				return false;
			}
			float lo = 0, hi = 1;
			for (int i = 0; i < 5; ++i) {
				const float mid = (lo + hi) * 0.5f;
				(round.lineOfSight(a, a + (b - a) * mid) ? lo : hi) = mid;
			}
			distance = (to - from).length() * hi;
			return true;
		});
		// The obstruction rays (0x007fa350's line test): the first object
		// met, a Titan counting as over 50 m across (slot 0x90).
		sounds.setObstructionTest([&round](const sound::Vec3& from, const sound::Vec3& to, uint32_t ignore,
									  sound::SoundManager::RayHit& hit) {
			uint32_t object = 0;
			if (!round.segmentHit({from.x, from.y, from.z}, {to.x, to.y, to.z}, ignore, hit.fraction, object)) {
				return false;
			}
			hit.root = object;
			hit.large = object != 0 && round.isTitan(object);
			return true;
		});
		// Leaving the round: its loops stop and the rays no longer reach it.
		struct RoundSounds {
			sound::SoundManager& manager;
			sound::GameSounds& sounds;
			~RoundSounds()
			{
				manager.setObstructionTest({});
				manager.setRayTest({});
				manager.setMuted(4, false);
				manager.stopSound("HUD_Satellite_scan");
				sounds.stopAll();
			}
		} roundSounds {sounds, gameSounds};
		double soundSeconds = 0;
		int soundTicks = 0;
		const auto stepSounds = [&] {
			if (options.dedicated) {
				return;
			}
			// A blast's ringing ears (0x005a718c -> 0x007f9720 -> BF2142Audio
			// 0x10004830); the tinnitus level also muffles the other sounds.
			if (round.takeTinnitusSound()) {
				sounds.startTinnitus();
			}
			const auto started = std::chrono::steady_clock::now();
			GameAudio::Camera camera;
			PlayerCamera::View eye;
			game::GameWorld::PlayerInfo me;
			// A joined game's player is the server's (the remote HUD's).
			const bool alive = g_remoteHud ? g_remoteHud->playerInfo(g_remoteHud->localPlayer(), me)
										   : round.playerInfo(round.localPlayer(), me);
			float yaw = alive ? me.yaw * 3.14159265f / 180.0f : 0, pitch = alive ? me.aimPitch * 3.14159265f / 180.0f : 0;
			if (alive && playerCamera.firstPerson && playerCamera.view(eye, 4.0f / 3.0f)) {
				camera.position = {eye.position[0], eye.position[1], eye.position[2]};
				yaw = eye.yaw;
				pitch = eye.pitch;
				camera.firstPerson = true;
			} else if (playerCamera.externalView(eye, 4.0f / 3.0f)) {
				camera.position = {eye.position[0], eye.position[1], eye.position[2]};
				yaw = eye.yaw;
				pitch = eye.pitch;
			} else if (const world::Object* at = round.playerVehicle() ? round.playerVehicle() : round.player()) {
				// The chase camera behind (as the screenshot frames it).
				camera.position = {at->position().x - std::sin(yaw) * 5, at->position().y + 2.5f,
					at->position().z - std::cos(yaw) * 5};
			} else if (alive) { // a joined game's (no soldier of the local round)
				camera.position = {me.position.x - std::sin(yaw) * 5, me.position.y + 2.5f, me.position.z - std::cos(yaw) * 5};
			}
			camera.forward = {std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
			camera.up = {-std::sin(yaw) * std::sin(pitch), std::cos(pitch), -std::cos(yaw) * std::sin(pitch)};
			if (alive) {
				camera.velocity = {me.velocity.x, me.velocity.y, me.velocity.z};
			}
			if (commanderScreen && hudManager.commanderMapZoom() == 2) {
				render::OverheadView view;
				view.x = hudManager.overheadX();
				view.z = hudManager.overheadZ();
				view.height = g_overheadHeight;
				float origin[2] = {0, 0}, extent = 0, xs[5], zs[5], heights[5] = {};
				const auto* ground = heightmaps.primary();
				if (ground) {
					origin[0] = ground->originX();
					origin[1] = ground->originZ();
					extent = ground->worldWidth();
				}
				render::overheadGroundPoints(view, origin, extent, xs, zs);
				for (int i = 0; ground && i < 5; ++i) heights[i] = ground->heightAt(xs[i], zs[i]);
				float sea = 0;
				round.waterLevel(sea);
				const auto at = render::overheadCameraPosition(view, origin, extent, heights, sea);
				camera.position = {at.x, at.y, at.z};
				camera.forward = {0, -1, 0};
				camera.up = {0, 0, 1};
				camera.velocity = {};
				camera.firstPerson = false;
			}
			for (const auto& sound : playerCamera.takeSounds()) {
				gameAudio.effectSound(sound);
			}
			followCamera.takeSounds(); // (a followed player's bundles sound in the world already: his third person's)
			for (const auto& sound : objectEffects.takeSounds()) {
				gameAudio.effectSound(sound);
			}
			// The bundles' looping start sounds, at their sound intensity.
			for (const auto& loop : objectEffects.bundleLoops()) {
				gameAudio.effectLoop(loop.key, loop.name, {loop.position.x, loop.position.y, loop.position.z},
					loop.intensity);
			}
			for (const auto& loop : round.effects().bundleLoops()) { // the armour's (burning aircraft)
				gameAudio.effectLoop(loop.key | (1ull << 48), loop.name, {loop.position.x, loop.position.y, loop.position.z},
					loop.intensity);
			}
			gameAudio.tick(camera);
			soundSeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
			++soundTicks;
		};
		// The scoreboard's server tab's map (ActiveLevel, 0x00448300).
		hudManager.setString("ActiveLevel", dice::hfe::menu::activeLevelText(options.level));
		// The HUD's map: the level's ingameMap.dds over the primary terrain.
		if (const terrain::Heightmap* ground = heightmaps.primary(); ground && ground->loaded()) {
			hudManager.setMap("Levels/" + options.level + "/Hud/Minimap/ingameMap.dds", ground->originX(), ground->originZ(),
				ground->worldWidth(), ground->worldDepth());
			combatAreaLayer.setLevel(options.level, ground->originX(), ground->originZ(), ground->worldWidth(),
				ground->worldDepth());
			g_overheadCamera.originX = ground->originX();
			g_overheadCamera.originZ = ground->originZ();
			g_overheadCamera.width = ground->worldWidth();
			g_overheadCamera.depth = ground->worldDepth();
		}
		if (const terrain::Heightmap* ground = heightmaps.primary(); ground && ground->loaded()) {
			physics::Ground surface;
			surface.height = [ground](float x, float z) { return ground->heightAt(x, z); };
			surface.raycast = [ground](const physics::Vec3& from, const physics::Vec3& to, float& fraction, physics::Vec3& point, physics::Vec3& normal) {
				std::array<float, 3> n {}, p {};
				if (!ground->raycast({from.x, from.y, from.z}, {to.x, to.y, to.z}, fraction, n, &p)) return false;
				point = {p[0], p[1], p[2]};
				normal = {n[0], n[1], n[2]};
				return true;
			};
			// The terrain's material under a point (heightmap.loadMaterialData).
			surface.material = [&heightmaps](float x, float z) { return heightmaps.materialAt(x, z); };
			surface.heightAndNormal = [ground](float x, float z, physics::Vec3& normal) {
				std::array<float, 3> n {};
				const float height = ground->heightAndNormal(x, z, n);
				normal = {n[0], n[1], n[2]};
				return height;
			};
			round.enablePhysics(files, collisionTemplates, std::move(surface), &materials);
		}
		// The game logic's supply drop settings (GameLogicInit.con).
		round.commanderSettings.supplyDropHeight = gameLogic.supplyDropHeight;
		round.commanderSettings.supplyDropNumSecsToLive = gameLogic.supplyDropNumSecsToLive;
		round.startRound();
#if BF2142_HAS_STEAM_AUDIO
		if (soundEngine && sound::enhancedAudioEnabled()) {
			std::vector<sound::Vec3> corners;
			corners.reserve(round.staticCollision().triangles() * 3);
			round.staticCollision().forEachFace([&corners](const physics::Vec3& a, const physics::Vec3& b, const physics::Vec3& c) {
				corners.insert(corners.end(), {{a.x, a.y, a.z}, {b.x, b.y, b.z}, {c.x, c.y, c.z}});
			});
			if (steamAudio.build(corners)) {
				sound::setEnhancedOcclusion(&steamAudio);
			}
		}
#endif
		// --host: the round served to clients (HostedGame.h).
		host::HostedGame* hosted = nullptr;
		if (options.host && !session.client) {
			host::HostSetup setup;
			setup.level = options.level;
			setup.gameMode = options.gameMode;
			setup.mapSize = options.mapSize;
			setup.maxPlayers = options.maxPlayers;
			setup.gamePort = options.hostPort;
			setup.queryPort = options.queryPort;
			setup.loopbackOnly = false; // every interface, as retail's server: clients join from other machines
			if (startedGame) {
				setup.serverName = startedGame->serverName.empty() ? setup.serverName : startedGame->serverName;
				setup.password = startedGame->password;
			}
			setup.soldierFriendlyFire = session.localSettings.soldierFriendlyFire;
			setup.friendlyFireWithMines = session.localSettings.friendlyFireWithMines;
			setup.contentRoot = options.gameDir; // pure with the mod's std_archive.md5 (Net/ContentCheck.h)
			setup.modDirectory = options.modPath;
			if (options.requireLogin) {
				// The retail pre-authorisation against the configured
				// services' CD-key and stats hosts (the local emulators).
				const net::OnlineEndpoints& e = net::onlineConfig().endpoints;
				setup.login.required = true;
				setup.login.cdKeyHost = e.cdkey.host;
				setup.login.cdKeyPort = e.cdkey.port;
				setup.login.statsHost = e.stella.host;
				setup.login.statsPort = e.stella.port;
			}
			if (session.admin) {
				const net::ServerSettings& sv = session.admin->settings;
				setup.serverName = sv.serverName;
				setup.password = sv.password;
				setup.settings = &sv;
				setup.maps = &session.admin->maps;
				setup.bans = &session.admin->bans;
				setup.reserved = &session.admin->reserved;
			}
			// The terrain the teams' overhead cameras stay over (0x005f8170).
			const auto overheadTerrain = [&heightmaps](host::HostedGame& host) {
				if (const terrain::Heightmap* primary = heightmaps.primary(); primary && primary->loaded()) {
					host.setTerrainBounds(primary->originX(), primary->originZ(), primary->worldWidth(), primary->worldDepth());
				}
			};
			if (session.hosted) {
				// The next map on the same connections.
				session.hosted->changeLevel(round, gameLogic, templates, setup);
				session.hosted->setStaticObjects(levelObjects);
				overheadTerrain(*session.hosted);
				hosted = session.hosted.get();
			} else {
				session.hosted = std::make_unique<host::HostedGame>(round, gameLogic, templates, setup);
				session.hosted->setStaticObjects(levelObjects);
				overheadTerrain(*session.hosted);
				session.hosted->onLog = [](const std::string& line) { std::printf("host: %s\n", line.c_str()); std::fflush(stdout); };
				if (session.hosted->start()) {
					hosted = session.hosted.get();
					std::printf("hosting %s (%s, %d) on port %u (all interfaces), LAN query port %u\n", options.level.c_str(),
						options.gameMode.c_str(), options.mapSize, hosted->gamePort(), options.queryPort);
				} else {
					std::fprintf(stderr, "cannot host on port %u\n", options.hostPort);
					session.hosted.reset();
				}
			}
		}
		// The round goes with this run: the server waits for the next one.
		struct Detach {
			host::HostedGame* hosted;
			~Detach()
			{
				if (hosted) {
					hosted->detach();
					hosted->onRemoteCommand = nullptr; // this round's scripts
					hosted->onChat = nullptr;
					hosted->onLocalChat = nullptr;
					hosted->onRequestStored = nullptr;
					hosted->onSpotted = nullptr;
					hosted->onVoteReply = nullptr;
					hosted->radioIndex = nullptr;
					hosted->radioVoice = nullptr;
					hosted->setEnhancedDemo(nullptr, nullptr);
				}
			}
		} detachHosted {hosted};
		if (hosted) {
			// The host's own player: a squad's request for him as commander
			// (2/0x1d), and his vote object (the replies, 0x005740e0), his
			// map votes going to the server's votes as a client's would.
			// The radio's message table (the voices' indices, both ways).
			hosted->radioIndex = [&voices](const std::string& voice) { return voices.message(voice); };
			hosted->radioVoice = [&voices](int index) { return voices.messageName(index); };
			// The Spotted event's message for the host's own player (0x0050e910
			// posts it there): a client's radio call on its name tag.
			hosted->onSpotted = [hosted, &round](const net::SpottedInfo& spot) {
				if (spot.message == 0x2e && !spot.spotted) g_mapPointSpots.add(spot.x, spot.z, spot.value);
				const int caller = hosted->playerOfGhost(spot.spotter);
				if (caller >= 0 && caller != round.localPlayer() && spot.message >= 0x33 && spot.message <= 0x37) {
					heardCall(caller, static_cast<int>(spot.message), false);
				}
			};
			hosted->onRequestStored = [&squadRequests, &round](int team, int squad, int kind) {
				if (round.commander(team) == round.localPlayer() && round.localPlayer() >= 0) {
					squadRequests.received(team, squad, kind);
				}
			};
			voteMessages.localPlayer = round.localPlayer();
			voteMessages.playerName = [&round](int id) {
				game::GameWorld::PlayerInfo p;
				return round.playerInfo(id, p) ? p.name : std::string();
			};
			voteMessages.mapName = [&session](int map) {
				if (session.admin && map >= 0 && map < session.admin->maps.count()) {
					return session.admin->maps.entries()[static_cast<size_t>(map)].level;
				}
				return std::string();
			};
			hosted->onVoteReply = [&voteMessages](const game::Votes::Reply& r) {
				dice::hfe::menu::VoteMessages::Event v;
				v.target = r.target;
				v.choice = r.choice;
				v.needed = r.needed;
				v.voter = r.voter;
				v.phase = r.phase;
				v.kind = r.kind;
				v.seconds = r.seconds;
				voteMessages.handle(v);
			};
			mapVote.onVote = [&voteMessages, hosted, &round](int map) {
				if (voteMessages.mayStart(1, map, false)) {
					hosted->localVote(round.localPlayer(), 1, 0, map, 0); // a map vote (0x00573df0, kind 1)
				}
			};
		}
		// admin.* on this round (ServerAdmin.h): the players, kicks, and the
		// map changes it asks for, which end the map at once.
		bool serverNextMap = false;
		if (!hosted && !session.client) {
			// A local game is its own server (the menu's ServerSettings.TimeLimit,
			// or --time-limit): the game logic raises TimeLimitReached at it, as
			// it does for sv.timeLimit below.
			gameLogic.timeLimit = static_cast<float>(std::max(options.timeLimit, 0));
		}
		if (hosted && session.admin) {
			host::ServerAdmin& admin = *session.admin;
			// The round's sv settings: the time limit (seconds), spawn and
			// man-down times.
			gameLogic.timeLimit = static_cast<float>(admin.settings.timeLimit);
			round.setSpawnTime(admin.settings.spawnTimeInForce());     // 0x00430f60: 15 ranked
			round.setManDownTime(admin.settings.manDownTimeInForce()); // 0x00430f80: 15 ranked
			admin.hooks.players = [&round, hosted] {
				std::vector<host::AdminHooks::Player> out;
				const auto clients = hosted->clientPlayers();
				for (const game::GameWorld::PlayerInfo& p : round.playerList()) {
					host::AdminHooks::Player row;
					row.id = p.id;
					row.name = p.name;
					row.ai = p.ai;
					for (const host::HostedGame::ClientPlayer& c : clients) {
						if (c.player == p.id) {
							row.remote = true;
							row.name = c.name;
							row.address = c.address;
							row.cdKeyHash = c.cdKeyHash;
						}
					}
					out.push_back(row);
				}
				return out;
			};
			admin.hooks.kick = [hosted](int player, bool ban) { return hosted->kickPlayer(player, ban); };
			admin.hooks.runNextLevel = [&admin, &serverNextMap] {
				admin.request = host::ServerAdmin::Request::NextLevel;
				serverNextMap = true;
			};
			admin.hooks.restartMap = [&admin, &serverNextMap] {
				admin.request = host::ServerAdmin::Request::Restart;
				serverNextMap = true;
			};
			admin.hooks.runLevel = [&admin, &serverNextMap, &session](const net::MapListEntry& map) {
				if (!serverMap(session, map)) {
					std::printf("admin.runLevel: %s (%s) is not installed\n", map.level.c_str(), map.gameMode.c_str());
					return;
				}
				admin.request = host::ServerAdmin::Request::RunLevel;
				admin.requestedLevel = map;
				serverNextMap = true;
			};
			// A passed map vote runs that map (DAT_00a1c170 slot 0x30, 0x2c);
			// a mutiny removes the team's commander (DAT_00a1c174 slot 0x70).
			hosted->onMapVote = [&admin](int index) {
				if (index >= 0 && index < admin.maps.count()) {
					admin.hooks.runLevel(admin.maps.entries()[static_cast<size_t>(index)]);
				}
			};
			hosted->onMutiny = [&round](int team) {
				const int commander = round.commander(team);
				if (commander >= 0) {
					round.resignCommander(commander);
				}
			};
			admin.hooks.sayAll = [hosted](const std::string& text) { hosted->sayAll(text); };
			admin.hooks.sayTeam = [hosted](int team, const std::string& text) { hosted->sayTeam(team, text); };
		}
		// Demo recording (demo.recordDemo <name> / demo.stopRecording,
		// 0x004246fb -> 0x00432cc0 -> the server's 0x004afcc0; 0x00403080 ->
		// 0x004afdb0; sv.autoRecord). A local round (singleplayer,
		// --simulate) is its own server in retail, so it records too:
		// through a HostedGame never start()ed (no socket, no clients but
		// the demo's), made when a recording starts and gone when it ends.
		// It is never session.hosted: the chat, radio, votes and the rest
		// stay a local round's.
		std::unique_ptr<host::HostedGame> localRecorder;
		std::function<bool(net::CameraKeyframe&)> demoLocalCamera; // the local player's view (set below)
		const auto demoHost = [&]() -> host::HostedGame* {
			if (hosted || session.client) {
				return hosted;
			}
			if (!localRecorder) {
				host::HostSetup setup;
				setup.serverName = "bf2142-recomp local game";
				setup.level = options.level;
				setup.gameMode = options.gameMode;
				setup.mapSize = options.mapSize;
				setup.modDirectory = options.modPath;
				setup.settings = &session.localSettings;
				localRecorder = std::make_unique<host::HostedGame>(round, gameLogic, templates, setup);
				localRecorder->setStaticObjects(levelObjects);
				if (const terrain::Heightmap* primary = heightmaps.primary(); primary && primary->loaded()) {
					localRecorder->setTerrainExtent(primary->originX(), primary->originZ(),
						std::min(primary->worldWidth(), primary->worldDepth()));
				}
				localRecorder->onLog = [](const std::string& line) { std::printf("demo: %s\n", line.c_str()); };
				localRecorder->localCamera = [&demoLocalCamera](net::CameraKeyframe& f) { return demoLocalCamera && demoLocalCamera(f); };
				localRecorder->prime();
			}
			localRecorder->setEnhancedDemo(&enhancedSettings.enabled, &enhancedSettings.demoQuality);
			return localRecorder.get();
		};
		const auto recordDemo = [&](const std::string& name) {
			host::HostedGame* recorder = demoHost();
			if (!recorder) {
				return std::string("no game to record");
			}
			const std::string path = net::demoPath(name);
			if (recorder->recordingDemo()) {
				return std::string("already recording");
			}
			if (!recorder->recordDemo(path, host::demoCameraPath(name))) {
				return "Failed to record demo. Maybe the demo '" + path + "' already exists.";
			}
			if (recorder->recordingCamera()) {
				std::string output; // 0x005172f0: the user's camera settings
				console.run("Settings/demo-recordcam.con", {}, output);
			}
			return "recording demo " + path;
		};
		bindMethod(console, "demo.recordDemo", ConsoleAccess::Anyone, [recordDemo](std::string name) { return recordDemo(name); });
		bindMethod(console, "demo.stopRecording", ConsoleAccess::Anyone, [&hosted, &localRecorder] {
			if (host::HostedGame* recorder = hosted ? hosted : localRecorder.get()) {
				recorder->stopDemo();
			}
		});
		if (hosted) {
			hosted->setEnhancedDemo(&enhancedSettings.enabled, &enhancedSettings.demoQuality); // cleared by detachHosted
		} else if (!session.client && session.localSettings.autoRecord) {
			demoHost(); // sv.autoRecord: the recorder starts the demo as the round plays
		}
		struct ClearHooks {
			host::ServerAdmin* admin;
			~ClearHooks()
			{
				if (admin) {
					admin->hooks = {};
				}
			}
		} clearHooks {session.admin.get()};
		gameLogic.startRound();
		std::function<int(int)> scoreOf; // the scripts' scores, by player
		std::function<int(int)> skillScoreOf; // and skillScore (the scoreboard's order)
		bool scoreboardHeld = options.scoreboard;
		// The end-of-round movie (endOfRound.dfm, its own player: its lists
		// are not the main menu's), shown once the round is over until the
		// next map.
		ui::Player endOfRound;
		dice::hfe::menu::EndOfRoundBindings endOfRoundBindings(endOfRound.natives());
		endOfRoundBindings.gameModeName = [&session](const std::string& mode) { return session.menuHost.gameModeName(mode); };
		bool endOfRoundShown = false;
		endOfRound.setFileReader(endOfRoundReader(files));
		endOfRound.natives().setLocalizer([&localization](const std::string& key) { return localization.text(key); });
		bindMenuSounds(endOfRound, sounds);
		// On a server: its ghosts become objects of the level (by their
		// templates), moved as their updates come; our input goes up.
		if (session.client) {
			// This level's templates name the server's ghosts and lay out
			// their state groups (GhostLayout.h).
			session.client->world().setTemplateResolver([&templates](uint32_t id) {
				const world::ObjectTemplate* t = templates.findById(id);
				return t ? t->name() : std::string();
			});
			session.client->world().setGhostTemplates([&templates](uint32_t id) {
				const world::ObjectTemplate* t = templates.findById(id);
				return t ? net::ghostTemplateFrom(templates, *t) : net::GhostTemplateNode {};
			});
		}
		std::map<uint16_t, uint32_t> ghostObjects; // ghost -> object
		if (session.client) {
			// Which of our control object's active weapons send their heat in
			// our own state (0x005c1360: heatAddWhenFire): a seat's by the
			// weapon's index in the seat's list (0x005a98b0), the soldier's
			// the kit's firearm in hand (the record's mask 0x2000, group 0).
			session.client->world().setOwnStateHeat([&session, &templates, &round, &ghostObjects](uint16_t ghost,
														 const std::vector<net::NetworkableState>& groups, int group, int index) {
				const net::RemoteWorld& w = session.client->world();
				const net::RemoteObject* o = w.object(ghost);
				if (!o) {
					return false;
				}
				const world::ObjectTemplate* firearm = nullptr;
				if (o->kind == net::NetworkableKind::Soldier) {
					const int slot = !groups.empty() && (groups.front().mask & 0x2000) ? groups.front().weapon : o->weapon;
					const net::RemoteObject* kit = w.object(w.controlObject().kit);
					const world::ObjectTemplate* kitTemplate = kit ? templates.findById(kit->templateId) : nullptr;
					if (group != 0 || !kitTemplate) {
						return false;
					}
					const int wanted = slot > 0 ? slot : 3;
					for (const world::ChildTemplate& child : kitTemplate->children()) {
						const world::ObjectTemplate* t = templates.find(child.name);
						if (t && t->typeName() == "GenericFireArm") {
							const auto item = t->settings().find("itemIndex");
							if (item != t->settings().end() && std::atoi(item->second.c_str()) == wanted) {
								firearm = t;
							}
						}
					}
				} else {
					const auto vehicle = ghostObjects.find(o->rootGhost ? o->rootGhost : ghost);
					if (vehicle == ghostObjects.end() || index < 0) {
						return false;
					}
					const std::vector<game::GameWorld::SeatLayout> seats = round.vehicleSeats(vehicle->second);
					const int seat = o->part - round.firstSeatPart(vehicle->second);
					if (seat < 0 || static_cast<size_t>(seat) >= seats.size()
						|| static_cast<size_t>(index) >= seats[static_cast<size_t>(seat)].weapons.size()) {
						return false;
					}
					firearm = templates.find(seats[static_cast<size_t>(seat)].weapons[static_cast<size_t>(index)].weapon);
				}
				return firearm && net::firearmSendsHeat(*firearm);
			});
		}
		// A joined game's own soldier, predicted from our moves and corrected
		// by the server's records (Prediction.h).
		host::SoldierPrediction prediction(round);
		// And the vehicle we drive: a record of the driver's seat (its
		// root's SimpleObject state, record.vehicle its ghost).
		host::VehiclePrediction carPrediction(round);
		// The radio messages' emotes (GameAudio::onEmote): the round's own
		// sender, or in a joined game the sender's soldier ghost (ours with
		// the prediction's sprint).
		gameAudio.onEmote = [&round, &prediction](int sender, const std::string& emote) {
			if (!g_remoteHud) {
				round.playEmote(sender, emote);
				return;
			}
			game::GameWorld::PlayerInfo p;
			if (g_remoteHud->playerInfo(sender, p) && p.soldier && !p.vehicle) {
				const bool own = sender == g_remoteHud->localPlayer();
				round.playRemoteEmote(p.soldier, emote, own && prediction.active() && prediction.control().stamina().sprinting());
			}
		};
		uint32_t recordsSeen = 0;
		double lastRecordAt = -1e9; // gameLogic.elapsed at the last control record
		// A joined game's soldier deviation for the crosshair (the client
		// runs its own soldier's weapon feel, as the server's soldier does,
		// 0x005de980): each move's inputs into the weapon in hand's
		// SoldierDeviation (GameWorld::stepWeaponFeel's, without the sway).
		struct RemoteDeviation {
			net::MoveInputState inputs;
			game::SoldierDeviation deviation;
			const world::ObjectTemplate* weapon = nullptr;
			float lastPitch = 0;
			uint32_t shots = 0; // our weapon's rounds built up so far (GameWorld::RemoteWeapon::shots)
		} remoteDeviation;
		// Our soldier's fire and reload as each move takes them up (what the
		// server steps; a replay's are the recording's): the client's run of
		// its own weapon (GameWorld::animateRemoteSoldier) fires and reloads
		// on them, as the exe's client steps its player with the input.
		struct OwnMoves {
			bool fire = false, reload = false;
			uint32_t reloadPresses = 0, reloadsTaken = 0;
			bool known = false;
			float sentPitch = 0; // the pitch the moves sent turned, summed (BF2142_PREDICTION_TRACE)
		} ownMoves;
		g_remoteDeviation = -1;
		if (session.client) {
			session.client->onMoveSent = [&prediction, &round, &carPrediction, &remoteDeviation, &playerCamera, &ownMoves](
											 const net::PlayerMove& move) {
				// The soldier as the move finds him, as the server's stepWeaponFeel reads him before the step.
				// Our recoil since the last move goes on it (GameWorld::animateRemoteSoldier's kick): as
				// the client's own stepping (0x0058a6d0) adds it to +0x270 and the turn, so the view
				// (followPredictedLook) climbs and swings at once and the server's record, its own kick
				// in it, takes its place.
				const float kickPitch = round.takeOwnKickPitch(), kickTurn = round.takeOwnKickTurn();
				prediction.setZoomed(playerCamera.zoomLevel() > 0, playerCamera.mouseScale());
				const host::SoldierPrediction::Feel feel = prediction.step(move, kickPitch, kickTurn);
				carPrediction.step(move);
				remoteDeviation.inputs.stance.prone = feel.prone;
				remoteDeviation.inputs.lookScale = prediction.control().lookScale(); // as the server's stepWeaponFeel reads it
				const game::SoldierInput in = net::soldierInputFromMove(move, remoteDeviation.inputs);
				ownMoves.reloadPresses += in.reload && !ownMoves.reload;
				ownMoves.fire = in.fire;
				ownMoves.reload = in.reload;
				ownMoves.known = true;
				ownMoves.sentPitch -= move.axis(net::kPIMouseLookY) * net::kDegreesPerMouseLookUnit * prediction.control().lookScale();
				const world::ObjectTemplate* weapon = g_remoteHud && prediction.active() ? g_remoteHud->heldWeapon().weapon : nullptr;
				if (weapon != remoteDeviation.weapon) {
					remoteDeviation.weapon = weapon;
					remoteDeviation.deviation = weapon ? game::SoldierDeviation::fromTemplate(*weapon) : game::SoldierDeviation {};
				}
				if (!weapon || !remoteDeviation.deviation.present) {
					g_remoteDeviation = -1;
					return;
				}
				constexpr float kDegreesPerUnit = 5;
				const float lookX = in.turn / kDegreesPerUnit, lookY = -(in.aimPitch - remoteDeviation.lastPitch) / kDegreesPerUnit;
				remoteDeviation.lastPitch = in.aimPitch;
				const int stance = game::SoldierDeviation::stanceIndex(
					in.pose == game::SoldierPose::Crouch ? 1 : in.pose == game::SoldierPose::Prone ? 2 : 0, feel.onGround, false);
				const bool misc = game::SoldierDeviation::miscFlag(in.jumpKey, in.lieKey, feel.getUp, feel.swimming, false);
				remoteDeviation.deviation.update(in.throttle, in.strafe, lookX, lookY, misc, in.fire, stance,
					playerCamera.zoomLevel() > 0);
				g_remoteDeviation = remoteDeviation.deviation.deviation();
			};
			session.client->sendOnTicks = true; // a move a tick (remoteStep's simulatedTick)
		}
		// The connection outlives this level (a map change): its hook doesn't.
		struct Unhook {
			Session& session;
			~Unhook()
			{
				if (session.client) {
					session.client->onMoveSent = nullptr;
					session.client->beforeMove = nullptr;
					session.client->sendOnTicks = false;
					session.client->world().setOwnStateHeat(nullptr);
				}
			}
		} unhook {session};
		// Where our soldier is drawn and seen from: the prediction's, else the server's.
		const auto ownFeet = [&prediction, &carPrediction, &session]() -> net::Vec3f {
			if (prediction.active()) {
				return prediction.feet();
			}
			if (carPrediction.active()) {
				return carPrediction.position();
			}
			return session.client ? session.client->world().controlPlace() : net::Vec3f {};
		};
		// A joined game's look, as our input turns it (PlayerCamera::Remote).
		struct RemoteLook {
			bool started = false;
			float yaw = 0, pitch = 0;
			bool fire = false;
			int stance = 0;
		} remoteLook;
		// The window's pitch (degrees, up positive) the joined input last
		// sent its movement from (viewer.takeAimKick below).
		float joinedWindowPitch = 0;
		// Our gun sway, as the exe's client sways its own player's input each tick
		// before the move is packed (0x00590c00 -> player slot 0x3c, 0x005945b0: the
		// held firearm's DefaultGunSwayComp, 0x005e0da0), so the server gets the
		// swayed look (it sways only its own player). On foot only, as
		// GameWorld::stepWeaponFeel; the nudge on the raw look we send, which the
		// server's soldier scales by the zoom (net::swayInput).
		struct OwnSway {
			const world::ObjectTemplate* weapon = nullptr;
			game::GunSway sway;
			game::Random random;
		} ownSway;
		if (session.client) {
			session.client->beforeMove = [&session, &prediction, &playerCamera, &ownSway, &round, &remoteKitSent](net::PlayerInput& input) {
				const net::GameClient& client = *session.client;
				const bool onFoot = prediction.active() && client.world().hasControlObject() && client.world().controlObject().vehicle == 0;
				const world::ObjectTemplate* weapon = g_remoteHud && onFoot ? g_remoteHud->heldWeapon().weapon : nullptr;
				if (weapon != ownSway.weapon) {
					ownSway.weapon = weapon;
					ownSway.sway = weapon ? game::GunSway::fromTemplate(*weapon) : game::GunSway {};
				}
				if (!ownSway.sway.present) {
					return;
				}
				// The scope stabilizer: a chosen unlock with the ability, as the
				// server's kit build reads our SelectKit (only unl_stabilizer has it).
				bool stabilizer = false;
				for (const std::string& name : remoteKitSent) {
					if (const world::ObjectTemplate* t = round.templates().find(name)) {
						const auto it = t->settings().find("ability.hasScopeStabilizerAbility");
						stabilizer |= it != t->settings().end() && std::atoi(it->second.c_str()) != 0;
					}
				}
				net::swayInput(ownSway.sway, ownSway.random, input, playerCamera.zoomLevel() > 0, stabilizer);
				// The view takes the sway, its pitch and turn, through the prediction, which
				// steps this move as sent (onMoveSent; followPredictedLook).
			};
		}
		// On foot the view's yaw is the predicted soldier's look: its body's
		// yaw and the look's twist (0x005890a0 turns the soldier's camera by
		// +0x25c and +0x278; the movement reads its direction back from that
		// camera, 0x00589000 in 0x0058a6d0), and the turn not yet in a move
		// on top. A free sum of the mouse's turns drifted from the server's:
		// the spawn point's and a revive's heading, and 0x0058a6d0 turning
		// the body by the turn as well while the twist is at its 40-degree
		// limit (T4: the server's look 17 degrees past the turns sent after
		// the first standing turn, 90 after the revive), so W walked off the
		// view's forward. In a replay it follows the recorded moves.
		// The pitch likewise: the soldier's +0x270, which 0x005890a0 pitches
		// the camera by, is the server's sum of our PIMouseLookY and its own
		// kicks (0x0058a6d0 adds the firearm's recoil, 0x005861a0), clamped
		// at 85 degrees; the window's own pitch knew neither (T6: the
		// server's look 4.6 degrees over ours after one burst). The moves
		// the server hasn't answered carry our own kick and gun sway
		// (onMoveSent, beforeMove), so the view climbs and sways at once,
		// and the records' pitch, the server's kicks in it, replaces them.
		const auto followPredictedLook = [&session, &prediction, &remoteLook, &playerCamera] {
			if (!session.client || !prediction.active() || !session.client->world().hasControlObject()
				|| session.client->world().controlObject().vehicle != 0) {
				return false;
			}
			// The look not yet sent is raw: the zoom's scale, as its move will be stepped with (onMoveSent).
			const float scale = playerCamera.mouseScale();
			const float pending = session.client->pendingLook(0) * net::kDegreesPerMouseLookUnit * scale;
			remoteLook.yaw = std::remainder(prediction.lookYaw() + pending, 360.0f);
			remoteLook.pitch = net::predictedViewPitch(prediction.aimPitch(), session.client->pendingLook(1), scale);
			remoteLook.started = true;
			return true;
		};
		// The seated players' guns on a joined client (RemoteGuns.h).
		client::RemoteSeatGuns remoteSeatGuns;
		// What the HUD shows (HudWorld.h): this round, or the server's game.
		host::LocalHudWorld localHud(round, gameLogic);
		std::optional<host::RemoteHudWorld> remoteHud;
		if (session.client) {
			if (const terrain::Heightmap* primary = heightmaps.primary(); primary && primary->loaded()) {
				session.client->world().setTerrainBounds(primary->originX(), primary->originZ(),
					primary->worldWidth(), primary->worldDepth());
			}
			remoteHud.emplace(session.client->world(), round, ghostObjects);
			// The vehicles' turrets as their ghosts turn them, for the seated
			// players' mounts and hands (GameWorld::animateRemoteSeated).
			round.setRemotePartPose([&session, &ghostObjects](uint32_t object, const std::string& part, world::Vec3& offset,
										world::Vec3& rotation) {
				if (!session.client) {
					return false;
				}
				for (const auto& [ghost, id] : ghostObjects) {
					net::Vec3f o, r;
					if (id == object && session.client->world().partPose(ghost, part, o, r)) {
						offset = {o.x, o.y, o.z};
						rotation = {r.x, r.y, r.z};
						return true;
					}
				}
				return false;
			});
			remoteHud->ownStamina = [&prediction](float& stamina, bool& sprinting) {
				if (!prediction.active()) {
					return false;
				}
				stamina = prediction.control().stamina().stamina();
				sprinting = prediction.control().stamina().sprinting();
				return true;
			};
			remoteHud->ownJumpHold = [&prediction] { return prediction.active() && prediction.control().jumpHold(); };
			remoteHud->ownBattery = [&prediction](float& battery) {
				battery = prediction.battery();
				return prediction.active();
			};
			remoteHud->ownLook = [&ownFeet, &remoteLook, &session, &followPredictedLook](physics::Vec3& feet, float& yaw, float& pitch) {
				followPredictedLook();
				if (!session.client || !session.client->world().hasControlObject() || !remoteLook.started) {
					return false;
				}
				const net::Vec3f f = ownFeet();
				feet = {f.x, f.y, f.z};
				yaw = remoteLook.yaw;
				pitch = remoteLook.pitch;
				return true;
			};
		}
		const auto hudWorld = [&]() -> const host::HudWorld& {
			if (session.client && remoteHud) {
				return *remoteHud;
			}
			return localHud;
		};
		struct HudWorldHook {
			~HudWorldHook() { g_hudWorld = nullptr; g_remoteHud = nullptr; }
		} hudWorldHook;
		g_hudWorld = &localHud;
		g_remoteHud = remoteHud ? &*remoteHud : nullptr;
		gameAudio.setHudWorld(g_remoteHud); // a joined game's radio: the server's players
		playerCamera.setPlayers(g_remoteHud); // a joined spectator follows the server's players
		// A joined game's squad and commander menus: the server's players,
		// the squad changes sent as the ClientSquadManager's events.
		commanderMenu.setWorld(g_remoteHud);
		if (g_remoteHud) {
			dice::hfe::menu::SquadMenu::Remote squads;
			squads.world = g_remoteHud;
			squads.join = [&session](int squad) {
				if (session.client) {
					session.client->joinSquad(squad);
				}
			};
			squads.leave = [&session](int squad) {
				if (session.client) {
					session.client->leaveSquad(squad);
				}
			};
			squads.create = [&session](int squad, const std::string& name) {
				if (session.client) {
					session.client->createSquad(squad, name);
				}
			};
			squads.lock = [&session](int squad, bool locked) {
				if (session.client) {
					session.client->setPrivateSquad(squad, locked);
				}
			};
			squads.invite = [&session](int player, int squad) {
				if (session.client) {
					session.client->invite(player, squad);
				}
			};
			squads.kick = [&session](int player, int squad) {
				if (session.client) {
					session.client->leaveSquad(squad, player);
				}
			};
			squadMenu.setRemote(std::move(squads));
			dice::hfe::menu::SquadRequests::Remote requests;
			requests.world = g_remoteHud;
			requests.takeOff = [&session](int squad, int kind) {
				if (session.client) {
					session.client->answerRequest(squad, kind);
				}
			};
			requests.say = [&session, &voices](int leader, const std::string& voice) {
				if (session.client && voices.message(voice) >= 0) {
					session.client->radioMessage(14, voices.message(voice), leader);
				}
			};
			squadRequests.setRemote(std::move(requests));
		} else {
			squadMenu.setRemote({});
			squadRequests.setRemote({});
		}
		struct MenusUnhook {
			dice::hfe::menu::SquadMenu& squads;
			dice::hfe::menu::CommanderMenu& commander;
			dice::hfe::menu::SquadRequests& requests;
			~MenusUnhook()
			{
				squads.setRemote({});
				commander.setWorld(nullptr);
				requests.setRemote({});
			}
		} menusUnhook {squadMenu, commanderMenu, squadRequests};
		// A joined game's soldier for the first-person view.
		if (session.client) {
			// The vehicles whose driver seat (the root ghost's, part 0) is taken.
			playerCamera.setRemoteDriven([&session, &ghostObjects] {
				std::vector<uint32_t> driven;
				if (session.client) {
					for (const net::RemoteObject& ghost : session.client->world().objectList()) {
						const auto object = ghostObjects.find(ghost.ghost);
						if ((!ghost.rootGhost || ghost.rootGhost == ghost.ghost) && ghost.occupant >= 0 && object != ghostObjects.end()) {
							driven.push_back(object->second);
						}
					}
				}
				return driven;
			});
			playerCamera.setRemote([&session, &ghostObjects, &objects, &templates, &remoteLook, &ownFeet, &prediction, &round, &followPredictedLook](
									   PlayerCamera::Remote& me) {
				if (!session.client || !session.client->world().hasControlObject()) {
					return false;
				}
				const net::RemoteWorld& world = session.client->world();
				const net::ControlObjectRecord& control = world.controlObject();
				const net::RemoteObject* ghost = world.object(control.ghost);
				const auto object = ghostObjects.find(control.ghost);
				const world::Object* soldier = object != ghostObjects.end() ? objects.find(object->second) : nullptr;
				if (ghost && control.vehicle != 0) {
					// In a seat: the control object is the seat's ghost (a
					// PlayerControlObject of the vehicle's tree); the view is
					// the seat's camera (the client's 0x005948e0 -> the seat's
					// 0x005c7cb0), placed by the vehicle ghost and the bundles'.
					const net::RemotePlayer* player = world.player(world.localPlayer());
					const auto vehicleObject = ghostObjects.find(ghost->rootGhost ? ghost->rootGhost : ghost->ghost);
					const auto soldierObject = player ? ghostObjects.find(player->soldierGhost) : ghostObjects.end();
					const world::Object* seated = soldierObject != ghostObjects.end() ? objects.find(soldierObject->second) : nullptr;
					const world::Object* vehicle =
						vehicleObject != ghostObjects.end() ? objects.find(vehicleObject->second) : nullptr;
					if (!player || !vehicle || !seated || !seated->objectTemplate()) {
						return false;
					}
					me.alive = player->alive;
					me.soldier = seated->id();
					me.weapon = round.remoteSoldierWeapon(seated->id()); // in hand in a seat without a camera
					me.soldierTemplate = seated->objectTemplate();
					me.vehicle = vehicle->id();
					me.seat = ghost->part - round.firstSeatPart(me.vehicle);
					me.feet = {vehicle->position().x, vehicle->position().y, vehicle->position().z};
					if (ghost->hasVelocity) {
						me.velocity = {ghost->velocity.x, ghost->velocity.y, ghost->velocity.z};
					}
					me.yaw = remoteLook.yaw;
					me.aimPitch = remoteLook.pitch;
					me.firing = remoteLook.fire;
					return true;
				}
				// Our soldier (its template's kind; the ghost's networkable kind
				// comes with its first update).
				if (!ghost || !soldier || !soldier->objectTemplate() || soldier->objectTemplate()->typeName() != "Soldier"
					|| control.vehicle != 0) {
					return false;
				}
				followPredictedLook();
				if (!remoteLook.started && ghost->hasAngles) {
					remoteLook.yaw = ghost->yaw;
					remoteLook.started = true;
				}
				me.alive = ghost->health != 0;
				me.soldier = soldier->id();
				me.weapon = round.remoteSoldierWeapon(soldier->id()); // its third-person weapon (not in the eye's view)
				// The client's run of its weapon (animateRemoteSoldier): its
				// shots and reloads play in the first person.
				if (game::GameWorld::RemoteWeapon run; round.remoteWeapon(soldier->id(), run)) {
					me.weaponRun = true;
					me.shots = run.shots;
					me.reloading = run.reloading;
					me.rounds = run.rounds;
				}
				me.soldierTemplate = soldier->objectTemplate();
				const net::Vec3f feet = ownFeet();
				me.feet = {feet.x, feet.y, feet.z};
				if (prediction.active()) {
					const net::Vec3f v = prediction.velocity();
					me.velocity = {v.x, v.y, v.z};
				} else if (ghost->hasVelocity) {
					me.velocity = {ghost->velocity.x, ghost->velocity.y, ghost->velocity.z};
				}
				me.yaw = remoteLook.yaw;
				me.aimPitch = remoteLook.pitch;
				me.stance = remoteLook.stance;
				me.firing = remoteLook.fire;
				// The held weapon: the kit's firearm in the selected slot (the
				// soldier's mask 0x2000; itemIndex, 3 the primary).
				if (const net::RemotePlayer* player = world.player(world.localPlayer()); player && player->kitGhost) {
					if (const auto kit = ghostObjects.find(player->kitGhost); kit != ghostObjects.end()) {
						me.kit = kit->second;
						if (const world::Object* kitObject = objects.find(kit->second); kitObject && kitObject->objectTemplate()) {
							const int wanted = ghost->weapon >= 0 ? ghost->weapon : 3;
							const world::ObjectTemplate* first = nullptr;
							for (const world::ChildTemplate& child : kitObject->objectTemplate()->children()) {
								const world::ObjectTemplate* t = templates.find(child.name);
								if (!t || t->typeName() != "GenericFireArm") {
									continue;
								}
								const auto index = t->settings().find("itemIndex");
								if (index != t->settings().end() && std::atoi(index->second.c_str()) == wanted) {
									me.weaponTemplate = t;
								}
								first = first ? first : t;
							}
							if (!me.weaponTemplate) {
								me.weaponTemplate = first;
							}
						}
					}
				}
				return true;
			});
			// enhanced.followFirstPerson: a demo's followed player (g_follow)
			// as the ghosts have him (RemoteHudWorld::followed).
			followCamera.setRemote([](PlayerCamera::Remote& me) {
				return g_remoteHud && g_follow.player >= 0 && g_remoteHud->followed(g_follow.player, me);
			});
		}
		std::map<uint16_t, uint32_t> ragdollUpdates; // ghost -> the ragdoll update last applied
		// Seated soldiers' ghosts -> their last positionTick while seated (a
		// retail server sends a seated soldier's ghost nothing): out of the
		// seat, the soldier stays at the seat's place until a newer one.
		std::map<uint16_t, uint32_t> seatedSoldierTick;
		std::map<uint16_t, uint32_t> projectileUpdates; // a projectile ghost -> the update last applied to its round
		// A Titan's ghost carries no velocity (its SimpleObject writer,
		// 0x005ff5d0, skips the node's vectors for a Titan, 0x00561d90): the
		// exe's client moves its Titans itself (the Titan sync's tick,
		// 0x00561e20 -> 0x005aca70, runs in the client's frame 0x00590e10
		// too; GameWorld::stepTitanSync). Until its sync has an order in
		// force, the velocity comes from its updates' positions and ticks,
		// and the body goes on at it between updates, so what stands on its
		// decks is carried (the predicted soldier's step takes the body's
		// velocity as its carry, 0x006ca660 / 0x006ca3b0).
		struct TitanGhost {
			uint32_t tick = 0;
			net::Vec3f position;
			physics::Vec3 velocity;
			int framesSince = 0;
		};
		std::map<uint16_t, TitanGhost> titanGhosts;
		uint32_t titanSyncBlock = 0, titanSyncFrames = 0, titanSyncTick = 0; // the Titan sync's clock (server ticks)
		uint32_t titanRecordTick = 0; // the server tick of the last control-object record
		std::map<int, uint32_t> reloadsSeen;          // a player -> the reloads (mask 0x10000) already shown
		struct TimedCommand {
			float at;
			std::string command;
		};
		std::vector<TimedCommand> timedConsole;
		const auto runTimedConsole = [&] {
			for (auto it = timedConsole.begin(); it != timedConsole.end();) {
				if (gameLogic.elapsed < it->at) {
					++it;
					continue;
				}
				std::string output;
				console.execute(it->command, output, ConsoleAccess::Anyone);
				std::printf("console at %.0f s: %s%s%s\n", gameLogic.elapsed, it->command.c_str(), output.empty() ? "" : " -> ",
					output.c_str());
				it = timedConsole.erase(it);
			}
		};
		float remoteActionsPitch = 0; // the aim the last --remote-actions move carried
		bool actProne = false;      // the scripted pose Prone as last sent
		std::set<size_t> remoteActionsDone; // --remote-actions' requests already sent (by their place in the list)
		bool joinedLevelLoaded = false; // told the client (LoadComplete goes now)
		const auto remoteStep = [&] {
			runTimedConsole();
			if (g_demo) {
				g_demo->running = true; // the demo's clock from the game's first tick
				if (g_demo->steppedTicks >= 0) {
					++g_demo->steppedTicks; // a headless run's: one a step
				}
			}
			if (!session.client) {
				return;
			}
			net::GameClient& client = *session.client;
			{ // our player, for the blasts' shake and tinnitus here (0x004cc4c0)
				game::GameWorld::PlayerInfo me;
				round.setJoinedLocal(g_remoteHud && g_remoteHud->playerInfo(g_remoteHud->localPlayer(), me) ? &me : nullptr);
			}
			if (!joinedLevelLoaded) {
				joinedLevelLoaded = true;
				client.levelLoaded();
			}
			round.setAmbienceClient(true); // the networked ambient areas are the server's
			// --walk without a window: forward, turning, sprinting now and
			// then (a check on the prediction against the server).
			if (options.walk && !options.view) {
				game::SoldierInput walk;
				const int t = static_cast<int>(gameLogic.elapsed * 30);
				walk.throttle = (t / 90) % 4 == 3 ? 0.0f : 1.0f;
				walk.strafe = (t / 150) % 2 == 0 ? 0.0f : 0.5f;
				walk.turn = (t / 60) % 3 == 0 ? 3.0f : 0.0f;
				walk.sprint = (t / 120) % 3 == 1;
				walk.jump = t % 200 == 100;
				client.setInput(net::playerInputFrom(walk));
			}
			if (!options.remoteActions.empty()) {
				// --remote-actions: the inputs held from each step's second.
				game::SoldierInput act;
				bool reloadNow = false;
				std::string facing; // face:<name>: turn towards that player's soldier
				bool approach = false; // goto:<name>: and walk up to it
				std::istringstream steps(options.remoteActions);
				size_t stepIndex = 0;
				for (std::string step; steps >> step; ++stepIndex) {
					const size_t colon = step.find(':');
					if (colon == std::string::npos || std::atof(step.c_str()) > gameLogic.elapsed) {
						continue;
					}
					const std::string op = step.substr(colon + 1, step.find(':', colon + 1) - colon - 1);
					const size_t second = step.find(':', colon + 1);
					const float arg = second == std::string::npos ? 0.0f : static_cast<float>(std::atof(step.c_str() + second + 1));
					const bool pressNow = gameLogic.elapsed - std::atof(step.c_str()) < 0.05; // a key's press: its second's tick
					// The requests go once (spawn, spawn:<group>, kit:<index>,
					// team:<n>, suicide, say:<word>).
					if (op == "spawn" || op == "kit" || op == "team" || op == "suicide" || op == "say" || op == "squad"
						|| op == "joinsquad" || op == "leader" || op == "commander" || op == "accept" || op == "titan") {
						if (remoteActionsDone.insert(stepIndex).second) {
							if (op == "commander") {
								client.applyForCommander();
							} else if (op == "accept") {
								client.answerCommanderOffer(true); // the command offered
							} else if (op == "titan") {
								// titan:<x>:<z>: the commander's Titan move (Titan event kind 1).
								float x = 0, z = 0;
								if (second != std::string::npos
									&& std::sscanf(step.c_str() + second + 1, "%f:%f", &x, &z) == 2) {
									client.commanderTool(net::CommanderToolUse::MoveTitan, x, z);
								}
							} else if (op == "spawn") {
								client.selectSpawnGroup(second == std::string::npos ? -1 : static_cast<int>(arg));
							} else if (op == "kit") {
								localKit = static_cast<int>(arg);
								selectRemoteKit(client, myTeam(), localKit);
							} else if (op == "team") {
								client.selectTeam(static_cast<int>(arg));
							} else if (op == "suicide") {
								client.suicide();
							} else if (op == "squad") {
								client.createSquad(static_cast<int>(arg), "");
							} else if (op == "joinsquad") {
								client.joinSquad(static_cast<int>(arg));
							} else if (op == "leader") {
								// The server's received squad group is the joined equivalent
								// of the leader marker; no carrier ghost lookup is needed.
								game::GameWorld::PlayerInfo me;
								const int group = g_remoteHud && g_remoteHud->playerInfo(g_remoteHud->localPlayer(), me)
									? main::joinedOwnSquadSpawnGroup(g_remoteHud->spawnGroups(), me.team, me.squad) : -1;
								if (group >= 0) {
									selectRemoteKit(client, myTeam(), localKit);
									client.selectSpawnGroup(group);
								}
								if (options.verbose) {
									std::printf("remote action leader: spawn group %d\n", group);
								}
							} else if (second != std::string::npos) {
								client.say(step.substr(second + 1));
							}
						}
						continue;
					}
					if (op == "use") {
						act.use = pressNow;
					} else if (op == "seat") {
						act.switchSeat = pressNow ? static_cast<int>(arg) : 0;
					} else if (op == "item") {
						act.selectItem = pressNow ? static_cast<int>(arg) : 0;
					} else if (op == "jump") {
						act.jump = pressNow;
					} else if (op == "nextitem" || op == "previtem") {
						act.itemStep = pressNow ? (op == "nextitem" ? 1 : -1) : 0;
					} else if (op == "weapon") {
						act.toggleWeapon = pressNow; // F: next weapon
					} else if (op == "firemode") {
						act.toggleFireRate = pressNow;
					} else if (op == "flare") {
						act.flareFire = pressNow;
					} else if (op == "altfire") {
						act.altFire = true; // held, until altstop
					} else if (op == "altstop") {
						act.altFire = false;
					} else if (op == "sprint") {
						act.sprint = true;
					} else if (op == "walk") {
						act.sprint = false;
					} else if (op == "back") {
						act.throttle = -1;
					} else if (op == "strafe") {
						act.strafe = arg;
					} else if (op == "throttle") {
						act.throttle = arg;
					}
					if (op == "crouch") {
						act.pose = game::SoldierPose::Crouch;
					} else if (op == "prone") {
						act.pose = game::SoldierPose::Prone;
					} else if (op == "stand") {
						act.pose = game::SoldierPose::Stand;
					} else if (op == "fire") {
						act.fire = true;
					} else if (op == "hold") {
						act.fire = false;
					} else if (op == "forward") {
						act.throttle = 1;
					} else if (op == "stop") {
						act.throttle = 0;
						act.strafe = 0;
						act.turn = 0;
					} else if (op == "still") {
						act.turn = 0;
						facing.clear();
					} else if (op == "turn") {
						act.turn = arg;
					} else if (op == "face" || op == "goto") {
						facing = second == std::string::npos ? std::string() : step.substr(second + 1);
						approach = op == "goto";
					} else if (op == "reload") {
						// A press on the tick of its second only.
						reloadNow = gameLogic.elapsed - std::atof(step.c_str()) < 0.05;
					} else if (op == "pitch") {
						act.aimPitch = arg; // degrees, up positive
					} else if (op == "zoom") {
						// The alternate fire's press (a rifle's sight).
						act.altFire = pressNow;
					}
				}
				// The player's auto reload, as a window's input has it.
				act.reload = reloadNow || joinedAutoReload(act.fire, static_cast<int>(gameLogic.elapsed * 30));
				// face:enemy: the nearest living soldier of the other team;
				// an underscore in a name stands for a space ("P._Soderlund").
				std::string facingName = facing;
				std::replace(facingName.begin(), facingName.end(), '_', ' ');
				const net::RemoteObject* facedSoldier = nullptr;
				bool facedDown = false; // a man-down soldier: aimed at where it lies
				float facedDistance = 1e9f;
				const net::RemotePlayer* self = client.world().player(client.world().localPlayer());
				for (const net::RemotePlayer& p : facing.empty() || !prediction.active() ? std::vector<net::RemotePlayer> {}
																						: client.world().playerList()) {
					const bool wanted = facing == "enemy" ? self && p.team != self->team && p.alive && !p.manDown : p.name == facingName;
					const net::RemoteObject* them = wanted ? client.world().object(p.soldierGhost) : nullptr;
					if (them && them->hasPosition) {
						const net::Vec3f me = prediction.feet();
						const float d = std::hypot(them->position.x - me.x, them->position.z - me.z);
						if (d < facedDistance) {
							facedDistance = d;
							facedSoldier = them;
							facedDown = p.manDown;
						}
					}
				}
				// Else an object by its template's name (a vehicle to walk up to).
				if (!facedSoldier && !facing.empty() && prediction.active()) {
					for (const net::RemoteObject& o : client.world().objectList()) {
						const auto object = ghostObjects.find(o.ghost);
						const world::Object* found = object != ghostObjects.end() ? objects.find(object->second) : nullptr;
						if (o.part != 0 || !o.hasPosition || !found || !found->objectTemplate()
							|| !std::equal(found->objectTemplate()->name().begin(), found->objectTemplate()->name().end(),
								facing.begin(), facing.end(), [](char a, char b) {
									return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
								})) {
							continue;
						}
						const net::Vec3f me = prediction.feet();
						const float d = std::hypot(o.position.x - me.x, o.position.z - me.z);
						if (d < facedDistance) {
							facedDistance = d;
							facedSoldier = client.world().object(o.ghost); // the list is a copy
						}
					}
				}
				if (facedSoldier && approach) {
					// goto: up to a soldier (1.2 m: a medic's or an engineer's
					// reach) or 3 m from an object.
					const float reach = facedSoldier->kind == net::NetworkableKind::Soldier ? 1.2f : 3.0f;
					act.throttle = facedDistance > reach ? 1.0f : 0.0f;
				}
				if (options.verbose && !facing.empty() && static_cast<int>(gameLogic.elapsed * 30) % 30 == 0) {
					std::printf("remote action %s %s: %s\n", approach ? "goto" : "face", facing.c_str(),
						facedSoldier ? (std::to_string(facedDistance) + " m").c_str() : "not seen");
				}
				if (facedSoldier) {
					const net::Vec3f me = prediction.feet();
					const float want = std::atan2(facedSoldier->position.x - me.x, facedSoldier->position.z - me.z) * 57.29578f;
					// From where the predicted soldier looks (the spawn point's
					// heading on, which the camera's own sum of turns lacks).
					const float looking = prediction.active() ? prediction.lookYaw() : remoteLook.yaw;
					act.turn = std::clamp(std::remainder(want - looking, 360.0f), -10.0f, 10.0f);
					// The aim's pitch at the soldier's chest (1.2 m over its feet),
					// or down at where a man-down body lies (a medic's shock, as
					// the bots' revive looks, BBPRevive), from the eyes the
					// rounds leave from (GameWorld::fire: 1.6 m over the feet).
					const float rise = facedSoldier->position.y + (facedDown ? 0.0f : 1.2f) - (me.y + 1.6f);
					act.aimPitch = std::atan2(rise, std::max(facedDistance, 0.1f)) * 57.29578f;
				}
				remoteLook.yaw = std::remainder(remoteLook.yaw + act.turn, 360.0f); // the camera's, as the window's mouse turns it
				remoteLook.pitch = act.aimPitch;
				const float actScale = playerCamera.mouseScale(); // the server's soldier scales the look we send
				playerCamera.setAltFire(act.altFire);
				remoteLook.fire = act.fire;
				remoteLook.stance = act.pose == game::SoldierPose::Prone ? 2 : act.pose == game::SoldierPose::Crouch ? 1 : 0;
				// A scripted pose is a latched one: the lie key (a toggle on its press)
				// is held while the pose asked for and the soldier's differ. The
				// soldier's is the server's (our ghost's pose); before it has sent
				// one, the last asked for. A refused press stays held, so it can't
				// toggle twice.
				const bool wantProne = act.pose == game::SoldierPose::Prone;
				{
					const net::ControlObjectRecord& control = client.world().controlObject();
					const net::RemoteObject* own = control.vehicle == 0 ? client.world().object(control.ghost) : nullptr;
					if (own && own->kind == net::NetworkableKind::Soldier) {
						actProne = own->pose == static_cast<int>(game::SoldierPose::Prone);
					}
				}
				act.lieKey = wantProne != actProne;
				client.setInput(net::playerInputFrom(act, remoteActionsPitch, actScale));
				remoteActionsPitch = act.aimPitch;
			}
			client.update();
			// The server's camera rules (its settings block): no chase view
			// without sv.allowExternalViews, no nose view without sv.allowNoseCam.
			if (client.world().dataBlocks().count(0)) {
				const net::RemoteWorld::ServerSettings sv = client.world().settings();
				playerCamera.allowExternalViews = sv.allowExternalViews;
				playerCamera.allowNoseCam = sv.allowNoseCam;
				playerCamera.allowFreeCam = sv.allowFreeCam;
				if (!sv.allowExternalViews) {
					playerCamera.firstPerson = playerCamera.spawnFirstPerson = true;
				}
			}
			// A new control-object record: the prediction takes the server's
			// state (or starts from it); none in the last block: no soldier.
			const net::RemoteWorld& own = client.world();
			if (options.verbose && own.controlRecords() != recordsSeen) {
				// What we control (the record's ghost: the soldier, or the
				// seat with its vehicle), as it changes.
				static std::pair<uint16_t, uint16_t> controlled;
				const net::ControlObjectRecord& record = own.controlObject();
				if (std::make_pair(record.ghost, record.vehicle) != controlled) {
					controlled = {record.ghost, record.vehicle};
					const auto nameOf = [&](uint16_t ghost) {
						const auto it = ghostObjects.find(ghost);
						const world::Object* o = it != ghostObjects.end() ? objects.find(it->second) : nullptr;
						return o && o->objectTemplate() ? o->objectTemplate()->name() : "ghost " + std::to_string(ghost);
					};
					std::printf("controlling %s%s%s at %.0f s\n", nameOf(record.ghost).c_str(),
						record.vehicle ? " in " : "", record.vehicle ? nameOf(record.vehicle).c_str() : "", gameLogic.elapsed);
				}
			}
			if (const net::RemotePlayer* me = options.verbose ? own.player(own.localPlayer()) : nullptr) {
				// Our player as the server has him, as it changes: alive, down,
				// and the tick he may spawn at (+0xdc, the player's mask 0x20).
				static std::tuple<bool, bool, uint32_t> was {false, false, 0};
				if (std::make_tuple(me->alive, me->manDown, me->spawnTick) != was) {
					was = {me->alive, me->manDown, me->spawnTick};
					std::printf("%.2f own player: alive %d, down %d, spawn tick %u (%.1f s from server tick %u)\n", gameLogic.elapsed,
						me->alive ? 1 : 0, me->manDown ? 1 : 0, me->spawnTick,
						static_cast<int32_t>(me->spawnTick - own.serverTick()) / 30.0f, own.serverTick());
				}
			}
			if (own.controlRecords() != recordsSeen) {
				recordsSeen = own.controlRecords();
				lastRecordAt = gameLogic.elapsed;
				titanRecordTick = own.serverTick();
				// The new record's state, though a block without one came
				// after it in the same frame (T5: 7 of the soldier's records
				// in the first 70 s; each had stopped the prediction).
				const net::ControlState* state = own.lastRecordState();
				const net::ControlObjectRecord& record = own.controlObject();
				// Our own state's hit indicator flag (0x00596ed0: player
				// slot 0x20c(1), the alpha to 1).
				if (state && state->hasOwn && state->own.hitIndicator && remoteHud) {
					remoteHud->hitIndicator = 1;
				}
				if (state && state->hasOwn && remoteHud) {
					remoteHud->ownHitDirection(state->own.hasHitDirection, state->own.hitDirection);
				}
				if (state && record.vehicle != 0 && !state->groups.empty()
					&& state->groups.front().kind == net::NetworkableKind::SimpleObject) {
					prediction.stop();
					const net::RemoteObject* car = own.object(record.vehicle);
					const world::ObjectTemplate* t = car ? templates.findById(car->templateId) : nullptr;
					if (carPrediction.active() && carPrediction.vehicleTemplate() == t) {
						carPrediction.reconcile(record.lastMove, state->groups.front(), record.position);
						if (g_predictionTrace) {
							const net::NetworkableState& g = state->groups.front();
							const net::Vec3f p = carPrediction.position();
							std::printf("predict vehicle %.3f move %d (next %d) server %.3f/%.3f/%.3f v %.2f/%.2f/%.2f now %.3f/%.3f/%.3f "
										"correction %.3f\n",
								gameLogic.elapsed, record.lastMove, client.nextMove(), g.position.x, g.position.y, g.position.z,
								g.velocity.x, g.velocity.y, g.velocity.z, p.x, p.y, p.z, carPrediction.stats().lastCorrection);
						}
					} else if (!t || !carPrediction.start(t, record.lastMove, state->groups.front(), record.position)) {
						carPrediction.stop();
					}
				} else if (state && record.vehicle == 0 && !state->groups.empty()
					&& state->groups.front().kind == net::NetworkableKind::Soldier && !(state->groups.front().mask & 0x10000)) {
					carPrediction.stop();
					// Our team and soldier object: the moving objects it meets
					// (a Titan's own team's forcefields).
					{
						const auto object = ghostObjects.find(record.ghost);
						int team = 0;
						uint16_t kitGhost = 0;
						for (const net::RemotePlayer& p : own.playerList()) {
							if (p.local) {
								team = p.team;
								kitGhost = p.kitGhost;
							}
						}
						prediction.setOwner(team, object != ghostObjects.end() ? object->second : 0);
						// The worn kit's abilityRestoreRate (kit +0x31c), which
						// fills the battery between records (0x0058d350).
						const auto kit = ghostObjects.find(kitGhost);
						const world::Object* worn = kitGhost && kit != ghostObjects.end() ? objects.find(kit->second) : nullptr;
						float rate = 0;
						if (const world::ObjectTemplate* kitTemplate = worn ? worn->objectTemplate() : nullptr) {
							if (const auto it = kitTemplate->settings().find("abilityRestoreRate"); it != kitTemplate->settings().end()) {
								rate = static_cast<float>(std::atof(it->second.c_str()));
							}
						}
						prediction.setBatteryRate(rate);
					}
					if (!prediction.active()) {
						const auto object = ghostObjects.find(record.ghost);
						const world::Object* soldier = object != ghostObjects.end() ? objects.find(object->second) : nullptr;
						const net::RemoteObject* ghost = own.object(record.ghost);
						const world::ObjectTemplate* t = soldier ? soldier->objectTemplate()
							: ghost ? templates.findById(ghost->templateId) : nullptr;
						prediction.start(t, record.lastMove, state->groups.front(), own.controlPlace());
						if (g_predictionTrace) {
							const net::Vec3f f = prediction.feet();
							std::printf("predict %.3f start at move %d: feet %.3f/%.3f/%.3f look %.2f\n", gameLogic.elapsed, record.lastMove, f.x,
								f.y, f.z, prediction.lookYaw());
						}
					} else {
						prediction.reconcile(record.lastMove, state->groups.front(), own.controlPlace());
						if (g_predictionTrace) {
							// BF2142_PREDICTION_TRACE: each record against our prediction of its move.
							const host::SoldierPrediction::Stats& s = prediction.stats();
							const net::NetworkableState& g = state->groups.front();
							std::printf("predict %.3f move %d (next %d) tick %u mask %05x server %.3f/%.3f/%.3f yaw %.2f v %.2f/%.2f/%.2f",
								gameLogic.elapsed, record.lastMove, client.nextMove(), own.controlTick(), g.mask, g.position.x, g.position.y, g.position.z,
								g.yaw, g.velocity.x, g.velocity.y, g.velocity.z);
							std::printf(" twist %.2f", g.pitch);
							if (s.lastErrorKnown) {
								std::printf(" error %.3f/%.3f/%.3f yaw %.2f v %.2f/%.2f/%.2f", s.lastErrorPosition.x,
									s.lastErrorPosition.y, s.lastErrorPosition.z, s.lastErrorYaw, s.lastErrorVelocity.x,
									s.lastErrorVelocity.y, s.lastErrorVelocity.z);
								std::printf(" twist %.2f", s.lastErrorTwist);
							}
							std::printf(" look %.2f", prediction.lookYaw());
							if (g.mask & 0x10) {
								std::printf(" pitch %.2f", g.aimPitch);
								if (s.lastErrorKnown) {
									std::printf(" error %.2f", s.lastErrorPitch);
								}
							}
							std::printf(" sent %.2f shown %.2f", ownMoves.sentPitch, remoteLook.pitch);
							std::printf(" pose %d/%d", (g.mask & 0x20) ? g.soldierValues[0] : -1, static_cast<int>(prediction.control().pose()));
							if (const net::RemotePlayer* me = own.player(own.localPlayer())) {
								std::printf(" alive %d down %d", me->alive ? 1 : 0, me->manDown ? 1 : 0);
							}
							std::printf(" correction %.3f\n", s.lastCorrection);
						}
						if (options.verbose && prediction.stats().lastCorrection > 0.5f) {
							const net::Vec3f f = prediction.feet();
							std::printf("prediction: corrected by %.2f m at move %d (now at %.2f/%.2f/%.2f)\n",
								prediction.stats().lastCorrection, record.lastMove, f.x, f.y, f.z);
						}
					}
				} else {
					prediction.stop();
					carPrediction.stop();
				}
			} else if (!own.controlInLastBlock() && (prediction.active() || carPrediction.active())) {
				// A block without a record is no soldier gone: the server
				// writes one for each move it took (0x00582cd0's +0x20e8), so
				// a packet after none of ours came in likely carries none (T6:
				// 13 such blocks in the first 50 s, each stopping the soldier's
				// prediction for two frames, the view back on the ghost's
				// lagging place and look). The soldier is gone when the
				// records stop or we are dead.
				const net::RemotePlayer* me = own.player(own.localPlayer());
				if (gameLogic.elapsed - lastRecordAt > 0.5 || !me || !me->alive) {
					prediction.stop();
				}
				carPrediction.stop();
			}
			// The Titans move here as on the server (the client's frame
			// 0x00590e10 runs the Titan sync, 0x00561e20 -> 0x005aca70, before
			// the control object's update), up to the server tick at which
			// the move about to be predicted will be stepped: the last
			// record's (its move stepped against the Titan of that block)
			// plus the moves sent since, one a tick; without a record, the
			// last ghost block's tick and the ticks run since. It only goes
			// forward (a state the server corrects is stepped again).
			{
				const uint32_t block = client.world().serverTick();
				titanSyncFrames = block == titanSyncBlock ? titanSyncFrames + 1 : 0;
				titanSyncBlock = block;
				uint32_t wanted = block + titanSyncFrames;
				if (client.world().controlRecords() && (prediction.active() || carPrediction.active())) {
					const int32_t ahead = client.nextMove() - client.world().controlObject().lastMove;
					if (ahead > 0 && ahead < 90) {
						wanted = titanRecordTick + static_cast<uint32_t>(ahead);
					}
				}
				titanSyncTick = wanted + 30 < titanSyncTick ? wanted : std::max(titanSyncTick, wanted);
				if (block) {
					round.stepTitanSync(titanSyncTick);
				}
			}
			client.simulatedTick(); // this tick's move goes up (and is predicted)
			// The view looks where the predicted soldier does (body and twist,
			// as the host's camera, GameWorld::lookYaw), plus the turn not sent
			// yet: a turn past the twist's limit in one move turns him further
			// than the mouse did (SoldierControl), and W walks his way.
			if (prediction.active() && remoteLook.started) {
				remoteLook.yaw = std::remainder(
					prediction.lookYaw() + client.world().input().get(net::kPIMouseLookX) * net::kDegreesPerMouseLookUnit, 360.0f);
			}
			if (remoteHud) {
				// The player's update (0x005912c0): 3 a second, 0 under 0.0001.
				remoteHud->hitIndicator -= 3.0f / 30.0f;
				if (remoteHud->hitIndicator < 0.0001f) {
					remoteHud->hitIndicator = 0;
				}
				// Our tool's scan (the ReplenishingAmmoComp's update, here too).
				remoteHud->ownFiring = ownMoves.known ? ownMoves.fire : remoteLook.fire;
				remoteHud->stepAbility(1.0f / 30.0f, remoteLook.fire);
			}
			std::set<uint16_t> seen;
			// Soldiers with a player: their wrecks wait for the player (0x00652380).
			std::set<uint16_t> attached;
			std::set<uint16_t> occupied; // vehicle ghosts with a seat taken
			for (const net::RemotePlayer& p : client.world().playerList()) {
				if (p.soldierGhost) {
					attached.insert(p.soldierGhost);
				}
				if (p.alive && p.vehicleGhost) {
					const net::RemoteObject* seat = client.world().object(p.vehicleGhost);
					occupied.insert(seat && seat->rootGhost ? seat->rootGhost : p.vehicleGhost);
				}
			}
			for (const net::RemoteObject& ghost : client.world().objectList()) {
				seen.insert(ghost.ghost);
				if (ghost.part > 0 || !ghost.hasPosition) {
					continue; // a seat of a vehicle ghost (drawn with its vehicle), or not placed yet
				}
				world::Vec3 at {ghost.position.x, ghost.position.y, ghost.position.z};
				world::Vec3 turned {ghost.rotation.x, ghost.rotation.y, ghost.rotation.z};
				const bool predicted = prediction.active() && ghost.ghost == client.world().controlObject().ghost;
				if (predicted) {
					const net::Vec3f feet = prediction.feet();
					at = {feet.x, feet.y, feet.z};
				}
				// The networked orientation (SimpleObject's quaternion) or a
				// soldier's yaw, over CreateObject's rotation.
				if (ghost.hasOrientation) {
					host::yawPitchRollFromQuaternion(ghost.orientation, turned.x, turned.y, turned.z);
				} else if (ghost.hasAngles) {
					turned = {ghost.yaw, 0, 0};
				}
				if (predicted) {
					turned = {prediction.yaw(), 0, 0};
				}
				// The car we drive: where its prediction has it.
				if (carPrediction.active() && ghost.ghost == client.world().controlObject().vehicle) {
					const net::Vec3f p = carPrediction.position();
					const physics::Vec3 ypr = carPrediction.rotation().yawPitchRoll();
					at = {p.x, p.y, p.z};
					turned = {ypr.x, ypr.y, ypr.z};
				}
				if (const auto it = ghostObjects.find(ghost.ghost); it != ghostObjects.end()) {
					// A soldier's networked health: clients run the corpse
					// countdown and fade themselves (0x005fcdb0 → 0x00655460).
					if (ghost.kind == net::NetworkableKind::Soldier && ghost.health >= 0) {
						round.setRemoteHealth(it->second, ghost.health, attached.count(ghost.ghost) > 0);
					}
					// A dead soldier's body follows the server's networked
					// ragdoll particles; GameWorld places it meanwhile.
					if (ghost.ragdoll) {
						if (ragdollUpdates[ghost.ghost] != ghost.ragdollUpdates) {
							ragdollUpdates[ghost.ghost] = ghost.ragdollUpdates;
							std::vector<physics::Vec3> particles;
							for (const net::Vec3f& p : ghost.ragdollParticles) {
								particles.push_back({p.x, p.y, p.z});
							}
							round.driveRemoteRagDoll(it->second, particles);
						}
					} else if (round.remoteRagDoll(it->second)) {
						round.removeRemoteRagDoll(it->second); // revived
						ragdollUpdates.erase(ghost.ghost);
					}
					// A server projectile's ghost (GenericProjectile): its round
					// here flies on from each update's place and velocity, and
					// moves the object (GameWorld::launchRemoteProjectile).
					const bool flying = round.hasRemoteProjectile(it->second);
					if (flying && ghost.positionTick && projectileUpdates[ghost.ghost] != ghost.positionTick) {
						projectileUpdates[ghost.ghost] = ghost.positionTick;
						const physics::Vec3 v {ghost.velocity.x, ghost.velocity.y, ghost.velocity.z};
						round.moveRemoteProjectile(it->second, {at.x, at.y, at.z}, ghost.hasVelocity ? &v : nullptr);
					}
					// Its StickyProjectile event (0x0050f5d0): it stops and lies
					// where the server stuck it, riding the object it stuck to.
					if (flying && !round.remoteProjectileStuck(it->second)) {
						if (const net::StickyProjectileInfo* stuck = client.world().stuckProjectile(ghost.ghost)) {
							const auto target = stuck->target ? ghostObjects.find(stuck->target) : ghostObjects.end();
							const net::Vec3f place = stuck->rows[3], up = stuck->rows[1];
							if (!stuck->target) {
								round.stickRemoteProjectile(it->second, 0, {place.x, place.y, place.z}, {up.x, up.y, up.z});
							} else if (target != ghostObjects.end()) { // once its parent is placed here
								round.stickRemoteProjectile(it->second, target->second, {place.x, place.y, place.z},
									{up.x, up.y, up.z});
							}
						}
					}
					if (world::Object* object = round.remoteRagDoll(it->second) || flying ? nullptr : objects.find(it->second)) {
						// A Titan the client's sync moves stays where it put it
						// (its ghost's place isn't the exe client's to take).
						physics::Vec3 titanVelocity;
						const bool titanSynced = round.titanSyncPlaced(it->second, &titanVelocity);
						if (titanSynced) {
							at = object->position();
						}
						// A soldier out of his seat stays where it had him (its
						// place, its turn) until his ghost sends a place again:
						// the one it holds is from before he sat down.
						bool keep = false;
						if (const auto sat = seatedSoldierTick.find(ghost.ghost); sat != seatedSoldierTick.end()) {
							keep = !predicted && ghost.positionTick <= sat->second; // (ours: where the prediction has him)
							if (!keep) {
								seatedSoldierTick.erase(sat);
							}
						}
						if (!keep) {
							object->setPosition(at);
							object->setRotation(turned);
						}
						if (ghost.kind != net::NetworkableKind::Soldier) {
							physics::Vec3 v = ghost.hasVelocity
								? physics::Vec3 {ghost.velocity.x, ghost.velocity.y, ghost.velocity.z}
								: physics::Vec3 {};
							physics::Vec3 place {at.x, at.y, at.z};
							if (round.isRemoteTitan(it->second) && ghost.health >= 0) {
								round.setRemoteTitanHitPoints(it->second, ghost.health);
							}
							if (titanSynced) {
								v = titanVelocity;
							} else if (round.isRemoteTitan(it->second)) {
								// Before the sync has an order in force and a state
								// (a Titan with none yet), its updates' places: the
								// velocity from them, the body moved on at it.
								TitanGhost& titan = titanGhosts[ghost.ghost];
								if (ghost.positionTick != titan.tick) {
									if (titan.tick != 0 && ghost.positionTick > titan.tick) {
										const float seconds = static_cast<float>(ghost.positionTick - titan.tick) / 30.0f;
										titan.velocity = {(ghost.position.x - titan.position.x) / seconds,
											(ghost.position.y - titan.position.y) / seconds,
											(ghost.position.z - titan.position.z) / seconds};
									}
									titan.tick = ghost.positionTick;
									titan.position = ghost.position;
									titan.framesSince = 0;
								} else {
									++titan.framesSince;
								}
								v = titan.velocity;
								place = place + v * (static_cast<float>(titan.framesSince) / 30.0f);
								at = {place.x, place.y, place.z};
								object->setPosition(at);
							}
							round.placeRemoteBody(it->second, place,
								physics::Mat3::fromYawPitchRoll({turned.x, turned.y, turned.z}), v);
						}
						// A control point taken (its networkable's team, 0x006084b0):
						// the object's team follows, as the exe's client sets it
						// (the team-change radio, the name tags, the assets').
						if (object->team() != ghost.team) {
							object->setTeam(ghost.team);
						}
						// The heavy IFV's shield cells' hit points (the root's
						// 0x800000 eighths, 0x005ffec0's apply): their armour
						// effects run here as on the host.
						if (!ghost.repairCellEighths.empty()) {
							round.setRemoteRepairCells(it->second, ghost.repairCellEighths);
						}
						// A walker's bundle animation, run here as the exe's
						// client runs it (GameWorld::animateRemoteVehicle): its
						// legs and the seats on its torso follow.
						if (ghost.kind != net::NetworkableKind::Soldier && object->objectTemplate()
							&& object->objectTemplate()->settings().count("bundleAnimationSystem")) {
							const physics::Vec3 v = ghost.hasVelocity
								? physics::Vec3 {ghost.velocity.x, ghost.velocity.y, ghost.velocity.z}
								: physics::Vec3 {};
							// The legs' own messages from the server's MechLegs
							// state (0x00650530 on the client, net::mechLegsMessages).
							int legMessages = -1;
							for (const net::RemotePart& part : ghost.parts) {
								if (part.kind == net::NetworkableKind::MechLegs && part.legState >= 0) {
									legMessages = static_cast<int>(net::mechLegsMessages(part.legState, part.legHolds));
								}
							}
							round.animateRemoteVehicle(it->second, v, occupied.count(ghost.ghost) > 0, 1.0f / 30.0f, legMessages);
						}
					}
				} else if (world::ObjectTemplate* t = ghost.templateName.empty() ? templates.findById(ghost.templateId)
																			   : templates.find(ghost.templateName)) {
					if (world::Object* object = objects.create(t, at, turned)) {
						object->setTeam(ghost.team);
						ghostObjects[ghost.ghost] = object->id();
						round.addRemoteTitan(object->id()); // its decks' collision (a Titan's ghost)
						if (t->typeName() == "GenericProjectile") {
							const physics::Vec3 v = ghost.hasVelocity
								? physics::Vec3 {ghost.velocity.x, ghost.velocity.y, ghost.velocity.z}
								: physics::Vec3 {};
							round.launchRemoteProjectile(object->id(), t->name(), {at.x, at.y, at.z}, v);
							projectileUpdates[ghost.ghost] = ghost.updates;
						}
						if (options.verbose) {
							std::printf("ghost %u: %s\n", ghost.ghost, t->name().c_str());
						}
					}
				}
				if (ghost.supplyLanded) {
					const auto placed = ghostObjects.find(ghost.ghost);
					world::Object* object = placed != ghostObjects.end() ? objects.find(placed->second) : nullptr;
					if (object && !object->childDisabled("supply_parachute")) {
						object->disableChild("supply_parachute");
					}
				}
			}
			// The players' living soldiers on foot, animated from their ghosts
			// (GameWorld::animateRemoteSoldier: posed and holding the weapon
			// in hand, the kit's firearm of the selected item, mask 0x2000;
			// ours from its prediction).
			// The weapon a player holds: his kit's firearm of the item index
			// (-1 unknown: 3, the primary), else its first.
			const auto heldWeapon = [&](const net::RemotePlayer& p, int item) -> std::string {
				const auto kit = ghostObjects.find(p.kitGhost);
				const world::Object* worn = p.kitGhost && kit != ghostObjects.end() ? objects.find(kit->second) : nullptr;
				if (!worn || !worn->objectTemplate()) {
					return {};
				}
				const int wanted = item >= 0 ? item : 3;
				std::string first, held;
				for (const world::ChildTemplate& child : worn->objectTemplate()->children()) {
					const world::ObjectTemplate* t = templates.find(child.name);
					if (!t || t->typeName() != "GenericFireArm") {
						continue;
					}
					const auto index = t->settings().find("itemIndex");
					if (index != t->settings().end() && std::atoi(index->second.c_str()) == wanted) {
						held = t->name();
					}
					first = first.empty() ? t->name() : first;
				}
				return held.empty() ? first : held;
			};
			std::set<uint32_t> animated;
			std::vector<client::RemoteSeatGuns::Seat> gunners;
			for (const net::RemotePlayer& p : client.world().playerList()) {
				uint16_t ghost = p.soldierGhost;
				if (p.local && !ghost && client.world().hasControlObject() && !client.world().controlObject().vehicle) {
					ghost = client.world().controlObject().ghost;
				}
				const net::RemoteObject* body = ghost ? client.world().object(ghost) : nullptr;
				const auto found = ghost ? ghostObjects.find(ghost) : ghostObjects.end();
				if (p.alive && p.vehicleGhost && p.soldierGhost && body && !body->ragdoll && found != ghostObjects.end()) {
					// Seated: posed by the seat's system with its own look
					// (GameWorld::animateRemoteSeated). The seat's occupant
					// state (0x00605b00) carries the soldier's +0x25c, else
					// the soldier's own networkable does.
					const net::RemoteObject* seatGhost = client.world().object(p.vehicleGhost);
					const auto vehicle = seatGhost ? ghostObjects.find(seatGhost->rootGhost ? seatGhost->rootGhost : p.vehicleGhost)
												   : ghostObjects.end();
					if (seatGhost && vehicle != ghostObjects.end()) {
						float bodyYaw = body->hasAngles ? body->yaw : 0;
						if (seatGhost->hasOccupantState && (seatGhost->occupantState.mask & 2)) {
							bodyYaw = seatGhost->occupantState.yaw;
						}
						client::RemoteSeatGuns::Seat gunner = client::RemoteSeatGuns::seatOf(p, *seatGhost, vehicle->second, round);
						const bool seatSaysItem = seatGhost->hasOccupantState && (seatGhost->occupantState.mask & 0x2000);
						round.animateRemoteSeated(found->second, vehicle->second, gunner.seat, bodyYaw, 1.0f / 30.0f,
							seatGhost->seatDucking, heldWeapon(p, seatSaysItem ? seatGhost->occupantState.weapon : body->weapon));
						animated.insert(found->second);
						seatedSoldierTick[ghost] = body->positionTick;
						if (options.verbose) {
							// Where the seated are drawn: a line a second each.
							static std::map<int, int> shownAt;
							const int second = static_cast<int>(gameLogic.elapsed);
							const world::Object* drawn = objects.find(found->second);
							const world::Object* carrier = objects.find(vehicle->second);
							if (drawn && carrier && shownAt[p.id] != second) {
								shownAt[p.id] = second;
								const world::Vec3 a = drawn->position(), b = carrier->position();
								std::printf("seated %s%s: %s seat %d, soldier at %.1f/%.1f/%.1f%s, vehicle at %.1f/%.1f/%.1f (%.1f m)\n",
									p.name.c_str(), p.local ? " (us)" : "",
									carrier->objectTemplate() ? carrier->objectTemplate()->name().c_str() : "?", gunner.seat, a.x,
									a.y, a.z, drawn->hidden() ? " hidden" : "", b.x, b.y, b.z,
									std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)));
							}
						}
						// The seat's guns from the player's fire states (the
						// client's 0x00590e10 -> 0x004cc7a0: the control
						// object's input): their rounds' sound and muzzle
						// effects (RemoteSeatGuns). Our own from the fire held.
						if (const net::RemoteObject* root = client.world().object(seatGhost->rootGhost ? seatGhost->rootGhost : p.vehicleGhost);
							root && root->hasVelocity) {
							gunner.velocity = {root->velocity.x, root->velocity.y, root->velocity.z};
						}
						if (p.local) {
							gunner.firing[0] = remoteLook.fire;
							gunner.firing[1] = gunner.firing[2] = false;
							gunner.presses = -1;
							gunner.zoomed = playerCamera.zoomLevel() > 0;
						}
						gunners.push_back(gunner);
					} else {
						// His vehicle isn't here (out of our scope): nor is he.
						round.animateRemoteSeated(found->second, 0, -1, 0, 1.0f / 30.0f);
						animated.insert(found->second);
					}
					continue;
				}
				if (!p.alive || p.vehicleGhost || !body || body->ragdoll || found == ghostObjects.end()) {
					continue;
				}
				game::GameWorld::RemoteSoldierState state;
				// The look: the body's yaw and the twist ahead of it (masks 2
				// and 4, +0x25c / +0x278), the aim (0x10, +0x270); the pose
				// (0x20, +0x268); the fire state from the player's networkable.
				state.yaw = body->hasAngles ? body->yaw + body->pitch : 0;
				state.aimPitch = body->aimPitch;
				if (body->hasVelocity) {
					state.velocity = {body->velocity.x, body->velocity.y, body->velocity.z};
				}
				state.pose = body->pose == 2 ? game::SoldierPose::Prone
					: body->pose == 1        ? game::SoldierPose::Crouch
					: body->pose == 3        ? game::SoldierPose::Swim
											 : game::SoldierPose::Stand;
				state.ladder = body->ladder; // 0x20000: the ladder and the place on it
				state.ladderPosition = body->ladderPosition;
				state.remoteFire = true;
				state.player = p.id;
				state.firing = p.fire[0].on;
				state.firePresses = p.firePresses;
				state.rounds = p.fire[0].on ? p.fire[0].rounds : -1;
				state.fireMode = p.fire[0].on ? p.fire[0].fireMode : -1;
				state.zoomed = body->weaponZoom > 0; // the soldier's weapon zoom (0x005fc1a0)
				if (p.local && prediction.active()) {
					// The look as the view has it (followPredictedLook: the
					// prediction's, with the turn not yet sent), and the eye the
					// camera stands at: our rounds leave from there along it, as
					// the soldier's firearm fires from his camera (0x005f1a20 ->
					// 0x005f1bcd, GameWorld::fire). T6 replayed: the rounds had
					// gone along the body's yaw without the head's twist (13 degrees
					// off the view on average, up to the twist's 40) and the
					// ghost's pitch with its sign turned (a recoil's climb sent
					// them down).
					followPredictedLook();
					state.yaw = remoteLook.yaw;
					state.aimPitch = remoteLook.pitch;
					{
						const net::Vec3f f = prediction.feet();
						state.hasEye = true;
						state.eye = {f.x, f.y + 1.0f + playerCamera.eyeHeight(), f.z};
						state.deviation = std::max(g_remoteDeviation, 0.0f);
					}
					state.onGround = prediction.onGround();
					const net::Vec3f v = prediction.velocity();
					state.velocity = {v.x, v.y, v.z};
					state.pose = remoteLook.stance == 2 ? game::SoldierPose::Prone
						: remoteLook.stance == 1     ? game::SoldierPose::Crouch
													 : game::SoldierPose::Stand;
					// Our own: the client runs its soldier's weapon from our
					// input, as the exe's client steps its own player with it
					// (0x00590c00) and hands the firearm what the server's own
					// state says (0x00595d90 -> slot 0x68: the fire mode; the
					// rounds and magazines, PlayerOwnState): the fire held now,
					// the server's rounds and fire mode of the active group,
					// no muzzle effects seen from inside (the first person's
					// own, PlayerCamera). Its rounds are visual: the server's
					// hit.
					state.firing = ownMoves.known ? ownMoves.fire : remoteLook.fire;
					state.firePresses = -1;
					state.predicted = true;
					state.rounds = -1;
					state.fireMode = -1;
					if (const net::ControlState* own = client.world().controlState(); own && own->hasOwn) {
						for (const auto& g : own->own.weapons) {
							if (g.active) {
								state.rounds = g.ammo;
								state.fireMode = g.value1fc;
								break;
							}
						}
					}
					state.muzzleEffects = !playerCamera.insideView();
					state.own = true;
					state.zoomed = playerCamera.zoomLevel() > 0;
				}
				if (g_follow.active && p.id == g_follow.player) {
					state.muzzleEffects = false; // a followed player in his first person: the follow camera's own
				}
				state.weapon = heldWeapon(p, body->weapon);
				round.animateRemoteSoldier(found->second, state, 1.0f / 30.0f);
				animated.insert(found->second);
				if (p.local) {
					// Each of our projectiles builds the deviation up (0x005f5540,
					// on whichever machine makes it); the next move's update takes it in.
					round.buildUpOwnShots(found->second, remoteDeviation.shots, remoteDeviation.deviation.fire);
					// Our reload press (c_PIReload, the firearm's action 10 on
					// the press, as the server's soldier takes it): our weapon
					// reloads at once, unless reloading or full; the server's
					// rounds follow when its reload is done.
					if (ownMoves.reloadPresses != ownMoves.reloadsTaken) {
						ownMoves.reloadsTaken = ownMoves.reloadPresses;
						round.reloadRemoteSoldier(found->second, -1, p.id);
					}
					if (options.verbose) {
						// Our weapon as the client runs it: a line when it changes.
						static std::string shown;
						game::GameWorld::RemoteWeapon run;
						const bool known = round.remoteWeapon(found->second, run);
						char line[220];
						std::snprintf(line, sizeof line,
							"own weapon %s: fire %d, server rounds %d mode %d; ours %d%s, %u shots, %u reloads",
							state.weapon.c_str(), state.firing ? 1 : 0, state.rounds, state.fireMode, known ? run.rounds : -1,
							known && run.reloading ? " reloading" : "", run.shots, run.reloads);
						if (shown != line) {
							shown = line;
							std::printf("%.2f %s\n", gameLogic.elapsed, line);
						}
					}
				}
				// A reload pressed on the server (mask 0x10000): the weapon in
				// its hands reloads (0x00590e10's message 10). The local
				// soldier already handled the press above.
				if (!p.local) {
					uint32_t& reloads = reloadsSeen.try_emplace(p.id, p.reloads).first->second;
					if (p.reloads < reloads) {
						reloads = p.reloads; // a new level's player
					} else if (p.reloads != reloads) {
						reloads = p.reloads;
						round.reloadRemoteSoldier(found->second, p.fire[0].rounds, p.id);
					}
				}
				if (options.verbose && !p.local) {
					// What the others' soldiers show: a line when it changes.
					static std::map<int, std::string> shown;
					char line[160];
					std::snprintf(line, sizeof line, "pose %d firing %d presses %d rounds %d weapon %s at %.0f/%.0f/%.0f aim %.0f/%.0f",
						body->pose, state.firing ? 1 : 0, state.firePresses, p.fire[0].rounds, state.weapon.c_str(), body->position.x,
						body->position.y, body->position.z, state.yaw, state.aimPitch);
					if (shown[p.id] != line) {
						shown[p.id] = line;
						std::printf("remote soldier %s: %s\n", p.name.c_str(), line);
					}
				}
			}
			client::takeAutoFires(client.world(), ghostObjects, round);
			remoteSeatGuns.step(round, gunners, 1.0f / 30.0f);
			// The server's strikes (kEvArtillery kind 2, 0x0050eeb0): the
			// asset's firearm fires here for its effects.
			for (const net::StrikeFireInfo& strike : client.world().takeStrikeFires()) {
				const auto asset = ghostObjects.find(strike.asset);
				const world::Object* object = asset != ghostObjects.end() ? objects.find(asset->second) : nullptr;
				if (object && object->objectTemplate()) {
					remoteStrikes.fired(templates, object->id(), *object->objectTemplate(), strike.x, strike.z,
						round.commanderSettings.orbitalBombardmentHeight);
				}
				if (options.verbose) {
					std::printf("strike fired at %.0f/%.0f by ghost %u (%s)\n", strike.x, strike.z, strike.asset,
						object && object->objectTemplate() ? object->objectTemplate()->name().c_str() : "unknown");
				}
			}
			for (const auto& [ghost, id] : ghostObjects) {
				if (round.isRemoteSoldier(id) && !animated.count(id)) {
					round.removeRemoteSoldier(id);
				}
			}
			if (options.verbose) {
				// The client's own rounds of everyone's firing (fireRemoteRound)
				// and the server's projectile ghosts flying here: a line a second.
				static int shownAt = -1;
				const int second = static_cast<int>(gameLogic.elapsed);
				if (second != shownAt) {
					shownAt = second;
					size_t rounds = 0, tracers = 0, ghosts = 0;
					for (const game::Projectile& p : round.projectiles()) {
						if (p.visual && p.alive) {
							(p.ghostObject ? ghosts : rounds) += 1;
							tracers += p.tracer && !p.ghostObject;
						}
					}
					static size_t impactsSeen = 0;
					const auto& impacts = round.impacts();
					if (rounds || ghosts || impacts.size() != impactsSeen) {
						std::printf("client rounds: %zu in flight (%zu tracers), %zu projectile ghosts, %zu impacts", rounds, tracers,
							ghosts, impacts.size());
						if (!impacts.empty()) {
							const auto& last = impacts.back();
							const world::Object* on = last.object ? objects.find(last.object) : nullptr;
							std::printf(" (last at %.1f/%.1f/%.1f on %s%s)", last.point.x, last.point.y, last.point.z,
								last.object == 0 ? "the terrain" : round.isRemoteSoldier(last.object) ? "a soldier " : "an object ",
								on && on->objectTemplate() ? on->objectTemplate()->name().c_str() : "");
						}
						for (auto p = round.projectiles().rbegin(); p != round.projectiles().rend(); ++p) {
							if (p->visual && p->alive && !p->ghostObject) {
								std::printf(" newest from %.1f/%.1f/%.1f at %.0f/%.0f/%.0f m/s", p->origin.x, p->origin.y,
									p->origin.z, p->velocity.x, p->velocity.y, p->velocity.z);
								break;
							}
						}
						std::printf("\n");
						impactsSeen = impacts.size();
					}
				}
			}
			// A player's kit is his soldier's child (0x005718d0 -> 0x00571d10),
			// dead or alive, until HandleDrop lets it go (the body landed,
			// 0x0058da3f): it follows him and is skinned to his skeleton
			// (GameWorld::followKit); a dropped one stays (geometry.dropGeom).
			std::map<uint32_t, uint32_t> wornKits;
			for (const net::RemotePlayer& p : client.world().playerList()) {
				const auto kit = p.kitGhost ? ghostObjects.find(p.kitGhost) : ghostObjects.end();
				const auto body = p.soldierGhost ? ghostObjects.find(p.soldierGhost) : ghostObjects.end();
				const world::Object* soldier = body != ghostObjects.end() ? objects.find(body->second) : nullptr;
				if (world::Object* worn = kit != ghostObjects.end() && soldier ? objects.find(kit->second) : nullptr) {
					worn->setPosition(soldier->position());
					worn->setRotation(soldier->rotation());
					worn->setHidden(soldier->hidden());
					wornKits[kit->second] = body->second;
				}
			}
			std::set<uint32_t> droppedKits; // a kit ghost no one wears: no parent (0x0056cc50 without one)
			for (const auto& [ghost, id] : ghostObjects) {
				const net::RemoteObject* o = client.world().object(ghost);
				if (o && o->kit && !wornKits.count(id)) {
					droppedKits.insert(id);
				}
			}
			round.setRemoteKits(std::move(wornKits), std::move(droppedKits));
			// The control points' allowCaptureByTeam from their ghosts (masks 8 /
			// 0x10, every set: 0x006084b0 -> 0x005bcd00), for the takeable
			// radio of the local player (GameAudio::autoRadio).
			for (const net::RemoteWorld::TakeableSet& set : client.world().takeTakeable()) {
				const auto it = ghostObjects.find(set.ghost);
				if (const game::ControlPoint* cp = it != ghostObjects.end() ? round.controlPointOf(it->second) : nullptr) {
					round.noteTakeable(cp->id, set.team, set.allowed);
				}
			}
			for (auto it = ghostObjects.begin(); it != ghostObjects.end();) {
				if (!seen.count(it->first)) {
					round.endRemoteProjectile(it->second); // its detonation, unless it went off here
					projectileUpdates.erase(it->first);
					round.removeRemoteRagDoll(it->second);
					round.removeRemoteSoldier(it->second);
					ragdollUpdates.erase(it->first);
					seatedSoldierTick.erase(it->first);
					objects.remove(it->second);
					it = ghostObjects.erase(it);
				} else {
					++it;
				}
			}
			// The game status 0/1 (0x00759bf0 case 1): Playing starts the
			// commander HUD's EMP, artillery and supply timers (0x00753500).
			if (client.world().gameState() != session.joinedGameState) {
				session.joinedGameState = client.world().gameState();
				if (session.joinedGameState == 1) {
					round.startCommanderRound();
				}
			}
			if (session.joinSpectate && client.world().gameState() == 1 && client.world().localPlayer() >= 0) {
				// The menu's SPECTATOR (Logic.readyToPlay(true), 0x0046c780).
				session.joinSpectate = false;
				client.joinAsSpectator();
			}
			if (const net::RemotePlayer* me = client.world().player(client.world().localPlayer())) {
				if (me->spectator != session.spectating) {
					session.spectating = me->spectator;
					std::printf("%s\n", me->spectator ? "spectating" : "no longer spectating");
				}
				playerCamera.spectator = me->spectator;
			}
			if (session.joinSpawn && client.world().gameState() == 1 && client.world().localPlayer() >= 0) {
				const net::RemotePlayer* me = client.world().player(client.world().localPlayer());
				const auto now = std::chrono::steady_clock::now();
				if (session.joinTeam != 0 && me && me->team != session.joinTeam && !session.joinTeamAsked) {
					client.selectTeam(session.joinTeam); // PostRemote 6/7, before the kit (the team's)
					session.joinTeamAsked = now;
				}
				// The server sets the team (0x004bbd50: player slot 0xf4) and
				// says nothing unless it refused (PostRemote 0/8 back); the
				// change comes with the player networkable. Up to 3 s for it,
				// then the team we are on.
				const bool teamPending = session.joinTeamAsked && me && me->team != session.joinTeam
					&& now - *session.joinTeamAsked < std::chrono::seconds(3);
				// A group the server has for our team (6/6 with any other id,
				// -1 included, never spawns: 0x004bfe40 / 0x004bef90).
				const int myTeam = me ? me->team : session.joinTeam;
				const int group = client.world().spawnGroupFor(myTeam);
				if (!teamPending && group >= 0) {
					session.joinSpawn = false;
					// The spawn screen's kit (spawnManager.setPlayerKit; the
					// original's spawn screen sends the kit selected there, as
					// the local round takes it: not always the team's first, the
					// recon's); --kit's (by name or its number from 1) when given.
					// The team's own kits: the team we are on now.
					const int team = myTeam == 1 ? 1 : 2;
					if (!options.kit.empty()) {
						const auto& kits = gameLogic.team(team).kits;
						for (size_t i = 0; i < kits.size(); ++i) {
							if (kits[i].name == options.kit || std::to_string(i + 1) == options.kit) {
								localKit = static_cast<int>(i);
							}
						}
					}
					std::printf("--play: kit %d of team %d, spawn group %d\n", localKit + 1, team, group);
					selectRemoteKit(client, team, localKit);
					client.selectSpawnGroup(group);
				}
			}
			const net::RemotePlayer* self = client.world().player(client.world().localPlayer());
			const auto speakerOf = [self](const net::RemotePlayer* p) {
				using Speaker = dice::hfe::menu::HudChat::Speaker;
				if (!p || !self) {
					return Speaker::Neutral;
				}
				return p->commander && p->team == self->team ? Speaker::Commander
					: p->team == self->team && p->squad && p->squad == self->squad ? Speaker::Squad
					: p->team == self->team ? Speaker::Team
											: Speaker::Enemy;
			};
			for (const net::ChatLine& line : client.world().takeChat()) {
				const net::RemotePlayer* from = client.world().player(line.player);
				std::printf("chat %s: %s\n", from ? from->name.c_str() : "server", line.text.c_str());
				if (from) {
					chat.addChat(from->name, line.text, static_cast<int>(line.channel), speakerOf(from), !from->alive);
				} else {
					chat.addInfo(line.text);
				}
			}
			for (const net::KillReport& kill : client.world().takeKills()) {
				const net::RemotePlayer* victim = client.world().player(kill.victim);
				if (!victim) {
					continue;
				}
				if (kill.selfDeath) {
					chat.addKill("", victim->name, "", false, speakerOf(victim));
					continue;
				}
				const net::RemotePlayer* killer = client.world().player(kill.attacker);
				if (!killer) {
					chat.addUnresolvedKill(kill.rawAttacker, victim->name);
					continue;
				}
				const std::string weapon = killer != victim
					? dice::hfe::menu::HudChat::killWeapon(templates.findById(kill.vehicleTemplate),
						  templates.findById(kill.weaponTemplate), enhancedSettings.enabled && enhancedSettings.killWeaponNames)
					: std::string();
				chat.addKill(killer != victim ? killer->name : std::string(), victim->name, weapon,
					killer->team == victim->team, speakerOf(killer));
				if (self && kill.attacker == client.world().localPlayer() && !killer->commander && killer->team != victim->team) {
					chat.addKillScore(victim->name); // 0x0075a07a
				}
			}
			// The squads' requests (0x004c5720's messages): 2/0x1e to the
			// leader that asked (his line; his radio to the commander comes
			// as a RadioMessage), 2/0x1d to the commander (the squad and the
			// kind).
			// The server's demo just recorded (data block 9, 0x004b5eb0 case
			// 9 → 0x004b4710): a bookmark in the profile, the library's flag.
			if (net::RemoteWorld::DemoNotice notice; client.world().takeDemoNotice(notice) && session.menuBindings) {
				session.menuBindings->addDemoBookmark(client.world().serverName(), notice.map, notice.url,
					static_cast<uint32_t>(std::time(nullptr)));
			}
			// The server's rcon answers (data block 7, 0x004b5eb0 case 7): to
			// the console's output.
			for (const std::string& line : client.world().takeConsoleLines()) {
				std::fputs(line.c_str(), stdout);
			}
			std::vector<net::PostRemoteInfo> offers;
			// The HUD's tool answers: distance from our control object's root (0x007e5150).
			const auto controlDistance = [&client](const net::Vec3f& to) {
				const net::RemoteWorld& w = client.world();
				if (!w.hasControlObject()) {
					return INFINITY;
				}
				const net::ControlObjectRecord& control = w.controlObject();
				const net::RemoteObject* root = w.object(control.vehicle ? control.vehicle : control.ghost);
				const net::Vec3f at = root && root->hasPosition ? root->position : control.position;
				const float dx = at.x - to.x, dy = at.y - to.y, dz = at.z - to.z;
				return std::sqrt(dx * dx + dy * dy + dz * dz);
			};
			for (const net::PostRemoteInfo& message : client.world().takeMessages()) {
				if (message.category == 2 && (message.id == 0x29 || message.id == 0x53) && message.payload.size() == 12) {
					// A UAV launched (0x007585ee) or a supply drop (0x0075834b) of our team.
					net::Vec3f at;
					std::memcpy(&at, message.payload.data(), 12);
					if (const net::RemotePlayer* me = client.world().player(client.world().localPlayer())) {
						round.hearRadio(me->id, 2, game::GameWorld::strikeStatusVoice(message.id == 0x29 ? Ability::Uav : Ability::Supplies,
							me->commander, me->ai, controlDistance(at)));
					}
				}
				if (net::CommanderStrikeStatus status; net::parseCommanderStrikeStatus(message, status)) {
					const Ability ability = status.tool == net::CommanderToolUse::OrbitalStrike ? Ability::OrbitalStrike : Ability::Artillery;
					const net::RemotePlayer* me = client.world().player(client.world().localPlayer());
					const auto pending = pendingStrikes.find(ability);
					const bool matches = pending != pendingStrikes.end() && me && pending->second.team == me->team
						&& (!status.accepted || (pending->second.x == status.target.x && pending->second.z == status.target.z));
					const int squad = matches ? pending->second.squad : -1;
					if (matches) {
						pendingStrikes.erase(pending);
					}
					// The HUD's answer (0x007581b3 / 0x007583e4): distance from our control object's root.
					if (me && status.accepted) {
						round.hearRadio(me->id, 2, game::GameWorld::strikeStatusVoice(ability, me->commander, me->ai, controlDistance(status.target)));
					}
					if (me && me->commander) {
						const int kind = ability == Ability::OrbitalStrike ? 1 : 0;
						if (status.accepted) {
							round.noteCommanderStrikeAccepted(me->team, ability);
							if (matches && g_hudSound) {
								g_hudSound("mapAction");
							}
							if (squad >= 0) {
								acceptJoinedRequest(client, me->team, squad, kind);
							}
						} else if (matches) {
							const std::string tool = dice::hfe::menu::SquadRequests::toolName(kind);
							round.hearRadio(me->id, 2, tool + (squad >= 0 ? "_unavailable" : "_in_use"));
						}
					}
					continue;
				}
				if (message.category == 2 && message.id == 0x23) {
					offers.push_back(message);
				}
				if (message.category == 2 && (message.id == 0x21 || message.id == 0x22 || message.id == 0x25)) {
					commanderMessage(static_cast<int>(message.id), message.payloadInt(0));
				}
				// The Titan sync's (ECPhysicsETitanSync, 0x00562100): an order
				// and the state at its tick (id 0), the server's states (id 2).
				if (net::TitanSyncInfo sync; message.category == net::kMsgPhysicsCategory
					&& (message.id == net::kTitanSyncOrder || message.id == net::kTitanSyncState)
					&& net::parseTitanSync(message.payload, sync)) {
					round.titanSyncMessage({message.id == net::kTitanSyncOrder, sync.team, sync.orderTick, sync.targetX,
						sync.targetZ, sync.stateTick, sync.velocityX, sync.velocityZ, sync.x, sync.z});
				}
				// An invite (2/0x10, the squad: 0x004c3190's message): the
				// question's kind 1 (HUD_HUD_SQUAD_INVITED_TO, #SQUADNAME#).
				// The squad manager's join answers (0x004c7290: 2/0xb full,
				// 2/0xc private; 2/0x11 to a private squad's leader) and a
				// leader's answer handed on (0x004a5750: 2/0x12, 2/0x13), our
				// own leaving (2/0x15), the others' joins, leavings and kicks
				// (2/0x16, 0x15, 0x14) and a new leader (2/0x18, 0x004c7510).
				if (message.category == 2
					&& (message.id == 0xb || message.id == 0xc || message.id == 0x11 || message.id == 0x12 || message.id == 0x13
					|| message.id == 0x14 || message.id == 0x15 || message.id == 0x16 || message.id == 0x18 || message.id == 0x24)) {
					squadMenu.squadMessage(static_cast<int>(message.id), message.payloadInt(0));
				}
				// The dog tag (the game category's 0x13, 0x004cbea0): the
				// victim's id; a client counts it.
				if (message.category == net::kMsgGameCategory && message.id == 0x13 && message.payload.size() >= 4) {
					const net::RemotePlayer* victim = client.world().player(message.payloadInt(0));
					dogTags.collect(hudManager, message.payloadInt(0), victim ? victim->name : std::string(), false);
				}
				if (message.category == 2 && message.id == 0x1a) {
					orderPrompt.notice(); // the commander's order (0x00756b60 case 0x1a)
				}
				if (message.category == 2 && message.id == 0x10) {
					std::string line = localization.text("HUD_HUD_SQUAD_INVITED_TO");
					if (const size_t at = line.find("#SQUADNAME#"); at != std::string::npos) {
						line.replace(at, 11, dice::hfe::menu::squadName(message.payloadInt(0)));
					}
					questions.ask(dice::hfe::menu::HudQuestions::Invite, message.payloadInt(0), line);
				}
				// The Spotted event's messages (0x0050e910): a radio call's
				// code on the caller's name tag (the NametagManager's events
				// 0x33..0x37, 0x100f19c0); the caller by its soldier's ghost.
				net::SpottedInfo spot;
				if (message.category == 2 && message.id == 0x2e && net::parseSpottedPayload(message.payload, message.id, spot) && !spot.spotted) {
					g_mapPointSpots.add(spot.x, spot.z, spot.value);
				}
				if (message.category == 2 && message.id >= 0x33 && message.id <= 0x37
					&& net::parseSpottedPayload(message.payload, message.id, spot)) {
					for (const net::RemotePlayer& p : client.world().playerList()) {
						if (spot.spotter && p.soldierGhost == spot.spotter && !p.local) {
							heardCall(p.id, static_cast<int>(message.id), false);
							if (options.verbose) {
								std::printf("spotted message 0x%x: %s's call\n", message.id, p.name.c_str());
							}
						}
					}
				}
				// The close-to indications (2/0x3e in, 2/0x3f out: the
				// player and the type, 0x0059a6c0) for our player.
				if (message.category == 2 && (message.id == 0x3e || message.id == 0x3f) && message.payload.size() >= 8
					&& message.payloadInt(0) == client.world().localPlayer()) {
					dice::hfe::menu::closeToObject(hudManager, message.payloadInt(1), message.id == 0x3e);
				}
				// Team damage (0/0xb {kind, victim, attacker}, TeamDamage.cpp):
				// the HUD's answer (0x00759bf0 case 0xb). The victim's own
				// call goes to the server as our radio; the other's voice
				// (the client's slot 0x54, a radio in the victim's name) has
				// no message of ours to carry it.
				// The replenish message (0/10 {kind}, 0x00759bf0 case 10): a personal
				// line, not for a commander.
				if (message.category == net::kMsgGameCategory && message.id == 10 && message.payload.size() >= 4) {
					const net::RemotePlayer* self = client.world().player(client.world().localPlayer());
					if (const char* key = self && !self->commander ? game::GameWorld::replenishNotice(message.payloadInt(0)) : nullptr) {
						chat.addPersonal(localization.text(key));
					}
				}
				if (message.category == net::kMsgGameCategory && message.id == 0xb && message.payload.size() >= 12) {
					game::GameWorld::TeamDamage e;
					e.kind = message.payloadInt(0);
					e.victim = message.payloadInt(1);
					e.attacker = message.payloadInt(2);
					const net::RemotePlayer* victim = client.world().player(e.victim);
					const bool up = victim && victim->alive && !victim->manDown;
					using Notice = game::GameWorld::TeamDamageNotice;
					switch (game::GameWorld::teamDamageNotice(e, client.world().localPlayer(), up)) {
					case Notice::SayFriendlyFire:
						if (voices.message(game::GameWorld::kFriendlyFireVoice) >= 0) {
							client.radioMessage(14, voices.message(game::GameWorld::kFriendlyFireVoice), e.attacker);
						}
						break;
					case Notice::PlayerLine:
						chat.addPersonal(localization.text("HUD_HUD_TEAM_DAMAGE_PLAYER"));
						break;
					case Notice::VehicleLine:
						chat.addPersonal(localization.text("HUD_HUD_TEAM_DAMAGE_VEHICLE"));
						break;
					case Notice::VictimSaysFriendlyFire:
					case Notice::None:
						break;
					}
				}
				// A leader's order heard (0x00756b60 cases 0x17 / 0x1c from the squad manager's 0x004c5360): a member's line, the
				// leader's line and his voice for it.
				if (message.category == 2 && message.id == 0x17) {
					const net::RemotePlayer* me = client.world().player(client.world().localPlayer());
					if (me && me->squad != 0 && !me->squadLeader) {
						chat.addPersonal(localization.text("HUD_HUD_SQUAD_RECIEVED_NEW_ORDER_SQUADLEADER"));
					}
				} else if (message.category == 2 && message.id == 0x1c) {
					game::GameWorld::SquadOrder order;
					const net::RemotePlayer* me = client.world().player(client.world().localPlayer());
					if (me && g_remoteHud && g_remoteHud->squadOrder(me->team, me->squad, false, order)) {
						if (!spotRefused()) { // player slot 0x340 (0x00756b60 case 0x1c)
							chat.addPersonal(localization.text("HUD_HUD_SQUAD_ORDER_SENT_MEMBERS"));
							sayRadio(3, dice::hfe::menu::leaderOrderVoice(static_cast<int>(order.type), false), 0);
						}
					}
				}
				if (message.category == 2 && message.id == 0x1b && orderSent) {
					// Our order went to the squad (0x004c5530's 2/0x1b to the commander).
					game::GameWorld::SquadOrder order;
					const net::RemotePlayer* me = client.world().player(client.world().localPlayer());
					if (me && me->commander && g_remoteHud && g_remoteHud->squadOrder(me->team, message.payloadInt(0), true, order)) {
						orderSent(message.payloadInt(0), order.type);
					}
				}
				if (message.category == 2 && message.id == 0x1e) {
					if (squadRequests.onPersonal) {
						squadRequests.onPersonal(localization.text("HUD_HUD_SQUAD_REQUEST_TO_COMMANDER"));
					}
					// 0x007c7690: our radio to the commander (value 0 with none).
					const net::RemotePlayer* me = client.world().player(client.world().localPlayer());
					const int commander = me && g_remoteHud ? g_remoteHud->commander(me->team) : -1;
					if (squadRequests.leaderRadio && message.payload.size() >= 4) {
						squadRequests.leaderRadio(dice::hfe::menu::SquadRequests::requestVoice(message.payloadInt(0)), commander >= 0 ? commander : 0);
					}
				} else if (message.category == 2 && message.id == 0x1d) {
					// 0x007c8f10 as on the host: the line with the tool usable
					// (the assets are our round's ghosts, the reloads our own
					// uses'), else the 4 s turn-down.
					if (const net::RemotePlayer* me = client.world().player(client.world().localPlayer())) {
						squadRequests.received(me->team, message.payloadInt(0), message.payloadInt(1));
					}
				}
			}
			// Voice chat: the server's voice settings (data block 0), its
			// VoipSession and mute events (not used by the world), our squad.
			// The server's Vote events (0x005740e0): target, choice, yes,
			// target, no, needed, voter, phase, kind, seconds.
			std::vector<net::GameEvent> unhandled = client.world().takeUnhandled();
			voteMessages.localPlayer = client.world().localPlayer();
			voteMessages.playerName = [&client](int id) {
				const net::RemotePlayer* p = client.world().player(id);
				return p ? p->name : std::string();
			};
			voteMessages.mapName = [&client](int map) {
				const auto& maps = client.world().mapList();
				return map >= 0 && static_cast<size_t>(map) < maps.size() ? maps[static_cast<size_t>(map)].name : std::string();
			};
			for (const net::GameEvent& event : unhandled) {
				if (event.type == net::kEvVote) {
					dice::hfe::menu::VoteMessages::Event v;
					v.target = static_cast<int>(event.u(0));
					v.choice = static_cast<int>(event.u(1));
					v.needed = static_cast<int>(event.u(5));
					v.voter = static_cast<int>(event.u(6));
					v.phase = static_cast<int>(event.u(7));
					v.kind = static_cast<int>(event.u(8));
					v.seconds = event.f(9);
					voteMessages.handle(v);
				}
			}
			game::GameWorld::PlayerInfo commanding;
			voteMessages.setCommanding(hudPlayer(hudLocal(), commanding) && commanding.commander);
			voteMessages.tick(1.0f / 30.0f);
			// The radio messages we hear (RadioMessage, 0x0050d300 → the
			// event manager's category 6 → 0x0042e0c0): the voice and its
			// text, the name tags' calls (GameAudio's radio).
			for (const net::GameEvent& event : unhandled) {
				net::RadioMessageInfo radio;
				if (net::parseRadioMessage(event, radio) && client.world().localPlayer() >= 0) {
					const std::string voice = voices.messageName(radio.index);
					if (!voice.empty()) {
						round.hearRadio(client.world().localPlayer(), radio.channel, voice,
							radio.sender == 0xff || radio.source == 0 ? -1 : radio.sender);
					}
				}
			}
			// The offer of command (2/0x23, 0x004c5070): the question's kind 3
			// (0x0075xxxx's case 0x23 → 0x0079e440), answered by Radio.answer /
			// c_GIYes / c_GINo, or Commander.accept.
			for (const net::PostRemoteInfo& message : offers) {
				(void)message;
				if (const net::RemotePlayer* me = client.world().player(client.world().localPlayer())) {
					std::printf("the server offers us command (Radio.answer 1 takes it)\n");
					askCommanderOffer(me->team);
				}
			}
			// The server's ambient effects (AmbientEffectArea, 0x00510230).
			for (const net::GameEvent& event : unhandled) {
				if (event.type == net::kEvAmbientEffectArea) {
					const world::Object* on = nullptr;
					if (const auto it = ghostObjects.find(static_cast<uint16_t>(event.u(2))); event.u(2) && it != ghostObjects.end()) {
						on = objects.find(it->second);
					}
					const physics::Vec3 at = on ? physics::Vec3 {on->position().x, on->position().y, on->position().z}
												: physics::Vec3 {};
					round.playAmbientEvent(event.u(0), event.i(1), {event.f(3), event.f(4), event.f(5)}, on ? &at : nullptr);
				}
			}
			if (session.voice) {
				if (const auto block = client.world().dataBlocks().find(0); block != client.world().dataBlocks().end()) {
					session.voice->setServerSettingsBlock(block->second, options.connect.substr(0, options.connect.rfind(':')));
				}
				for (const net::GameEvent& event : unhandled) {
					session.voice->handleEvent(event, client.world().localPlayer());
				}
				if (const net::RemotePlayer* me = client.world().player(client.world().localPlayer())) {
					session.voice->setRole(me->commander, me->squadLeader, me->squad);
				}
			}
			// A new level block: the server changed maps (the connection stays).
			for (const auto& level : client.world().takeLevelChanges()) {
				if (client.world().levelsReceived() > 1) {
					std::printf("the server loads %s\n", level.mapName.c_str());
					session.levelChange = true;
				}
			}
			for (const net::KickInfo& kick : client.world().takeKicks()) {
				const net::RemotePlayer* who = client.world().player(kick.player);
				const std::string name = who ? who->name : "player " + std::to_string(kick.player);
				std::printf("%s was %s\n", name.c_str(), kick.banned ? "banned" : "kicked");
				chat.addInfo(name + (kick.banned ? " was banned" : " was kicked"));
			}
			if (client.state() != net::GameClient::State::Connected) {
				std::printf("the server ended the connection (reason %u: %s)\n", client.disconnectReason(),
					net::disconnectReason(client.disconnectReason()));
				if (session.voice) {
					session.voice->leave();
				}
				gameAudio.setHudWorld(nullptr); // its world goes with the client
				// Not freed yet: the remote HUD world (g_remoteHud) and what
				// was handed it still read the client's world this frame
				// (a demo's end drawn by --screenshot read it freed).
				session.endedClient = std::move(session.client);
				session.disconnect = true;
				// The menu's "joining server" box (up since the join) gives way to
				// the reason, as a refused join's does (MenuBindings::pollJoin).
				if (session.menuBindings) {
					const uint32_t reason = session.endedClient->disconnectReason();
					session.menuBindings->raiseMessage(3, reason == 0x16 ? "banned" : "connection", static_cast<int>(reason));
				}
			}
		};
		// --director (Game/Director.h): made once the bots are in; each tick,
		// after the world's, it places the spectator's camera.
		std::optional<game::director::Director> director;
		const auto stepDirector = [&director, &playerCamera] {
			if (!director) {
				return;
			}
			director->tick(1.0f / 30.0f);
			game::camera::Look look;
			float fovY = 1;
			if (director->view(look, fovY)) {
				playerCamera.direct(look, fovY, director->cutLastTick(), director->hidden());
			}
		};
		// enhanced.demoCamera: a director of its own for a demo's camera file
		// (demoLocalCamera below) while one records and --director isn't on.
		// It only reads the world, and only the file takes its view.
		std::optional<game::director::Director> demoDirector;
		const auto stepDemoDirector = [&] {
			const bool recording = (hosted && hosted->recordingCamera()) || (localRecorder && localRecorder->recordingCamera());
			if (director || !recording || !enhancedSettings.enabled || !enhancedSettings.demoCamera) {
				demoDirector.reset();
				return;
			}
			if (!demoDirector) {
				// Chases and wide shots only: a camera file can't hide the
				// followed soldier's body nor show his first person.
				game::director::Settings shots;
				shots.firstPersonShare = 0;
				demoDirector.emplace(round, &bots, shots);
			}
			demoDirector->tick(1.0f / 30.0f);
		};
		// enhanced.followFirstPerson (g_follow): whom the view shows in his
		// own first person this tick, after the world, the director and the
		// local camera: the director's first-person subject while he lives,
		// or a demo's followed player (--demo-first-person). The follow
		// camera only reads the round (no simulation state changes with it).
		const auto stepFollow = [&] {
			if (g_demo && !g_demo->followWanted.empty() && session.client) {
				// --demo-follow: the demo camera on that player (by name, any
				// case, or id) whenever he lives, as demo.togglePlayerDemo's
				// follow (0x005f9e30) would put it.
				const std::string& wanted = g_demo->followWanted;
				const auto named = [&wanted](const net::RemotePlayer& p) {
					if (std::to_string(p.id) == wanted) {
						return true;
					}
					return p.name.size() == wanted.size()
						&& std::equal(p.name.begin(), p.name.end(), wanted.begin(), [](char a, char b) {
							   return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
						   });
				};
				for (const net::RemotePlayer& p : session.client->world().playerList()) {
					if (named(p) && p.alive && p.soldierGhost
						&& !(g_demo->camera.mode == host::DemoCamera::Mode::Follow && g_demo->camera.followed == p.id)) {
						g_demo->camera.mode = host::DemoCamera::Mode::Follow;
						g_demo->camera.followed = p.id;
						std::printf("demo: following %s (player %d)%s\n", p.name.c_str(), p.id,
							g_demo->firstPerson ? " in first person" : "");
						break;
					}
				}
			}
			static bool hinted = false;
			if (!hinted && !(enhancedSettings.enabled && enhancedSettings.followFirstPerson)
				&& ((director && options.directorFirstPerson) || (g_demo && g_demo->firstPerson))) {
				hinted = true;
				std::printf("follow: a followed player's own first person (arms, weapon, seat camera, HUD) needs --enhanced "
							"(enhanced.followFirstPerson)\n");
			}
			int subject = -1;
			if (enhancedSettings.enabled && enhancedSettings.followFirstPerson) {
				if (director && director->firstPersonShown()) { // (not while it travels there)
					game::GameWorld::PlayerInfo info;
					if (round.playerInfo(director->subject(), info) && info.alive) {
						subject = info.id;
					}
				} else if (g_demo && g_demo->firstPerson && g_demo->camera.mode == host::DemoCamera::Mode::Follow
					&& session.client) {
					const net::RemotePlayer* p = session.client->world().player(g_demo->camera.followed);
					if (p && p->alive && p->soldierGhost) {
						subject = p->id;
					}
				}
			}
			g_follow.player = subject;
			if (subject < 0) {
				g_follow.active = false;
				followCamera.setSubject(-1); // the next follow starts afresh (his deploy, no stale shakes)
				return;
			}
			// The bots' zoom (BotManager::zoomLevel); a demo's comes with the ghosts.
			followCamera.setSubject(subject, session.client ? std::function<int(int)> {}
															: std::function<int(int)> {[&bots](int id) { return bots.zoomLevel(id); }});
			followCamera.cameraShake = playerCamera.cameraShake;
			followCamera.tick(1.0f / 30.0f);
			PlayerCamera::View eye;
			g_follow.active = followCamera.view(eye, 4.0f / 3.0f);
		};
#if BF2142_HAS_PYTHON
		// The game mode's Python script runs the round (python/bf2 and
		// mods/<mod>/python/game/gamemodes/<mode>.py).
		game::ServerSettings serverSettings;
		serverSettings.gameMode = options.gameMode;
		serverSettings.mapName = options.level;
		serverSettings.ticketRatio = options.ticketRatio;
		serverSettings.timeLimit = options.timeLimit;
		serverSettings.scoreLimit = options.scoreLimit;
		serverSettings.maxPlayers = options.maxPlayers;
		// On a server, ss_getParam reads its sv settings and rcon_invoke runs
		// its console (ServerScriptBridge.h).
		host::ServerScriptBridge bridge(round, gameLogic, serverSettings, options.modPath,
			hosted ? session.admin.get() : nullptr, &console);
		bridge.overlay = options.overlayPath.empty() ? options.gameDir + "/" : options.overlayPath;
		bridge.onFeedback = [hosted](int player, const std::string& text) {
			if (hosted && player >= 0) {
				hosted->sendRemoteFeedback(player, text);
			} else {
				std::printf("rcon: %s", text.c_str());
			}
		};
		scoreOf = [&bridge](int player) { return static_cast<int>(bridge.playerScore(player, "score").asInt()); };
		skillScoreOf = [&bridge](int player) { return static_cast<int>(bridge.playerScore(player, "skillScore").asInt()); };
		// The scripts' game logic events (0x00567d40): to the player's
		// client, or handled here for our own (0x004cbea0: the dog tag's
		// 0x13; this machine is the server, so its count isn't kept).
		bridge.onGameLogicEvent = [&round, &hudManager, &dogTags, &chat, &localization, hosted](int player, int event, int data) {
			if (hosted && hosted->gameLogicEvent(player, event, data)) {
				return;
			}
			// The replenish message (0x00759bf0 case 10, scoringCommon.py's
			// sendGameEvent(player, 10, kind)): the local player's personal line,
			// not for a commander.
			game::GameWorld::PlayerInfo victim;
			if (event == 10 && player >= 0 && player == round.localPlayer() && round.playerInfo(player, victim) && !victim.commander) {
				if (const char* key = game::GameWorld::replenishNotice(data)) {
					chat.addPersonal(localization.text(key));
				}
				return;
			}
			if (event == 0x13 && player >= 0 && player == round.localPlayer() && round.playerInfo(data, victim)) {
				dogTags.collect(hudManager, data, victim.name, true);
			}
		};
		script::ScriptHost scripts(bridge,
			{options.gameDir + "/python", options.gameDir + "/" + options.modPath + "/python"},
			[&options](const std::string& line) {
				if (options.verbose || line.find("Error") != std::string::npos || line.find("Traceback") != std::string::npos
					|| line.compare(0, 7, "stderr:") == 0) {
					std::printf("python: %s\n", line.c_str());
				}
			});
		const auto raise = [&scripts](const std::string& event, const game::ScriptArgs& args) { scripts.raise(event, args); };
		round.setEventSink(raise);
		gameLogic.setEventSink(raise);
		bridge.events = raise;
		// The players' ranks (stats +0x20): stats.py gives each 0 as it
		// connects; rank.py asks the stats server for those with a profile
		// id and sets its "rnk". The local store plays the stats server for
		// the local soldier (Stats.h); bots and remote players without an
		// account keep 0, as the original's did.
		bridge.profileOf = [&round, &session](int player) -> int64_t {
			if (player != round.localPlayer() || !session.menuBindings || !session.menuBindings->soldierStats()) {
				return 0;
			}
			return stats::localProfileId(session.menuBindings->soldierName());
		};
		bridge.statsServer = [&session](int64_t profile, game::ScriptBridge::StatsRecord& record) {
			stats::SoldierStats* soldier = session.menuBindings ? session.menuBindings->soldierStats() : nullptr;
			if (!soldier || stats::localProfileId(session.menuBindings->soldierName()) != profile) {
				return false;
			}
			record = stats::playerInfoKeys(*soldier);
			return true;
		};
		gameLogic.onEndGame = [&](int winner, int victoryType) {
			std::printf("round over: team %d won (victory type %d)\n", winner, victoryType);
			scripts.setGameStatus(game::GameStatus::EndGame);
		};
		// The scripts' ticket state (gpm_ti: the Titans' shields and hulls)
		// announced to the local player (0x0044b7e8 -> 0x00449070, slot 0x60).
		gameLogic.onTicketState = [&round](int team, int state) {
			const int local = round.localPlayer();
			game::GameWorld::PlayerInfo me;
			if (local < 0 || !round.playerInfo(local, me)) {
				return;
			}
			const std::string message = GameAudio::ticketStateMessage(team, state, me.team, round.gameMode());
			if (!message.empty()) {
				std::printf("ticket state: team %d -> %d: %s\n", team, state, message.c_str());
				round.hearRadio(local, 13, message);
			}
		};
		if (session.client) {
			std::printf("on %s: the server runs the round\n", session.client->world().serverName().c_str());
		} else if (scripts.ok() && scripts.startGameMode(options.gameMode)) {
			scripts.setGameStatus(game::GameStatus::PreGame);
			if (hosted && session.admin) {
				// A server waits for sv.numPlayersNeededToStart, counts down
				// sv.startDelay, then plays (0x004c03b0's states 1-3).
				const net::ServerSettings& sv = session.admin->settings;
				gameLogic.waitToStart(sv.numPlayersNeededToStart, static_cast<float>(sv.startDelay),
					sv.notEnoughPlayersRestartDelay, [&round] { return static_cast<int>(round.playerList().size()); });
				// The status is Playing from the first tick (0x004bd2a0 after
				// the load's PreGame), so the game mode sets its tickets and
				// triggers before the vehicles spawn (gpm_ti's Titan tickets
				// come from their VehicleSpawn); the handlers hear the round's
				// events once it plays (state 3).
				scripts.setGameStatus(game::GameStatus::Playing);
				round.startCommanderRound();
				scripts.setRoundPlaying(false);
				gameLogic.onPlaying = [&scripts] { scripts.setRoundPlaying(true); };
				// The countdown's restart (the round's slot 0x24, 0x004be630):
				// the status PreGame (the game modes drop their triggers),
				// GameLogic::reset (0x004ce910: the soldiers, then what the
				// round made, the control points and the spawners back at
				// their start, GameWorld::restartPlayers and resetRound), the
				// scripts' Reset event (0x00444140 with event 0 and a 0, 0x00442f90;
				// stats.py's onReset always hears it), then Playing
				// again (0x004bd2a0): the game modes set their tickets and
				// triggers anew, and the vehicles spawn after it (gpm_ti's
				// Titan tickets come from their VehicleSpawn). The spawns
				// wait for its end; the round steps before the game logic
				// here (the original's logic first), so a tick more lets the
				// round be playing when they come.
				gameLogic.onCountdown = [&round, &gameLogic, &scripts] {
					scripts.setGameStatus(game::GameStatus::PreGame);
					round.restartPlayers(gameLogic.startCountdown() + 2.0f / 30.0f);
					round.resetRound();
					scripts.raise("Reset", {game::ScriptValue::integer(0)});
					scripts.setGameStatus(game::GameStatus::Playing);
					round.startCommanderRound();
				};
				std::printf("waiting for %d players, then %d s to the start\n", sv.numPlayersNeededToStart, sv.startDelay);
			} else {
				scripts.setGameStatus(game::GameStatus::Playing);
				round.startCommanderRound();
			}
			std::printf("game mode %s started: tickets %d / %d\n", options.gameMode.c_str(),
				static_cast<int>(gameLogic.team(1).tickets), static_cast<int>(gameLogic.team(2).tickets));
			// The server's admin script (sv.adminScript: admin/default.py's
			// remote console, standard_admin's auto-balance and TK punish).
			if (hosted && session.admin && !session.admin->settings.adminScript.empty()
				&& session.adminScript.start(scripts, options.gameDir, session.admin->settings.adminScript, true)) {
				std::printf("admin script %s running\n", session.admin->settings.adminScript.c_str());
			}
			if (hosted) {
				hosted->onRemoteCommand = [&scripts](int player, const std::string& command) {
					scripts.raise("RemoteCommand", {game::ScriptValue::integer(player), game::ScriptValue::string(command)});
				};
				// A client's line our own player gets (0x004a7800 → its HUD).
				hosted->onLocalChat = [&chat, &round](const net::ChatMessage& line) {
					game::GameWorld::PlayerInfo from, me;
					if (!round.playerInfo(line.player, from)) {
						return;
					}
					round.playerInfo(round.localPlayer(), me);
					using Speaker = dice::hfe::menu::HudChat::Speaker;
					const Speaker speaker = from.commander && from.team == me.team ? Speaker::Commander
						: from.team == me.team && from.squad && from.squad == me.squad ? Speaker::Squad
						: from.team == me.team ? Speaker::Team
											   : Speaker::Enemy;
					chat.addChat(from.name, line.text, static_cast<int>(line.channel), speaker, !from.alive);
				};
				hosted->onChat = [&scripts](int player, const net::ChatMessage& line) {
					scripts.raise("ChatMessage", {game::ScriptValue::integer(player), game::ScriptValue::string(line.text),
													 game::ScriptValue::integer(line.channel), game::ScriptValue::integer(0)});
				};
			}
		} else {
			std::fprintf(stderr, "game mode %s did not start\n", options.gameMode.c_str());
		}
		// Diagnostic, BF2142_DRIVE_TRACE=1: where the local player's vehicle is, twice a second (a way out of a base).
		auto driveTrace = [&round, on = std::getenv("BF2142_DRIVE_TRACE") != nullptr, tick = 0]() mutable {
			if (!on || ++tick % 15 != 0) {
				return;
			}
			game::GameWorld::PlayerInfo me;
			if (round.playerInfo(round.localPlayer(), me) && me.alive && me.vehicle) {
				std::printf("drive-trace: %.1f %.1f %.1f yaw %.0f\n", me.position.x, me.position.y, me.position.z, me.yaw);
				std::fflush(stdout);
			}
		};
		long profTick = 0;
		const auto step = [&] {
			tickprof::beginTick();
			struct TickEnd {
				long& n;
				~TickEnd() { tickprof::endTick(n++); }
			} tickEnd {profTick};
			tickprof::Scope tickTotal(0);
			remoteStep();
			if (hosted) {
				hosted->tick();
				game::GameWorld::PlayerInfo commanding;
				voteMessages.setCommanding(round.playerInfo(round.localPlayer(), commanding) && commanding.commander);
				voteMessages.tick(1.0f / 30.0f); // the host's own vote object
			} else if (localRecorder) { // a local round's demo
				TP("demo");
				localRecorder->tick();
				if (localRecorder->idle()) {
					localRecorder.reset();
				}
			}
			{ TP("bots"); bots.update(1.0f / 30.0f); }
			round.localMuzzleEffects = !playerCamera.insideView();
			round.firstPersonPlayer = g_follow.active ? g_follow.player : -1;
			round.setZoomed(round.localPlayer(), playerCamera.zoomLevel() > 0, playerCamera.mouseScale(), playerCamera.zoomLevel());
			g_autoReload = round.autoReload = session.settings.number("GeneralSettings.AutoReload", 1) != 0; // the settings page may change it
			{ TP("round"); round.tick(1.0f / 30.0f); }
			stepDirector();
			stepDemoDirector();
			driveTrace();
			playerCamera.cameraShake = session.settings.number("GeneralSettings.CameraShake", 1) != 0; // GSCameraShake
			playerCamera.tick(1.0f / 30.0f);
			stepFollow();
			stepObjectEffects();
			{ TP("logic"); gameLogic.tick(1.0f / 30.0f); }
			{ TP("scripts"); scripts.update(); }
			bridge.deliverStatsResponses();
			session.adminScript.update(scripts);
			stepSounds();
		};
#else
		if (!session.client) {
			std::printf("built without Python: no game-mode script (no control point capture, tickets or scoring)\n");
		}
		long profTick = 0;
		const auto step = [&] {
			tickprof::beginTick();
			struct TickEnd {
				long& n;
				~TickEnd() { tickprof::endTick(n++); }
			} tickEnd {profTick};
			tickprof::Scope tickTotal(0);
			remoteStep();
			if (hosted) {
				hosted->tick();
				game::GameWorld::PlayerInfo commanding;
				voteMessages.setCommanding(round.playerInfo(round.localPlayer(), commanding) && commanding.commander);
				voteMessages.tick(1.0f / 30.0f); // the host's own vote object
			} else if (localRecorder) { // a local round's demo
				TP("demo");
				localRecorder->tick();
				if (localRecorder->idle()) {
					localRecorder.reset();
				}
			}
			{ TP("bots"); bots.update(1.0f / 30.0f); }
			round.localMuzzleEffects = !playerCamera.insideView();
			round.firstPersonPlayer = g_follow.active ? g_follow.player : -1;
			g_autoReload = round.autoReload = session.settings.number("GeneralSettings.AutoReload", 1) != 0; // the settings page may change it
			{ TP("round"); round.tick(1.0f / 30.0f); }
			stepDirector();
			stepDemoDirector();
			playerCamera.cameraShake = session.settings.number("GeneralSettings.CameraShake", 1) != 0; // GSCameraShake
			playerCamera.tick(1.0f / 30.0f);
			stepFollow();
			stepObjectEffects();
			{ TP("logic"); gameLogic.tick(1.0f / 30.0f); }
			stepSounds();
		};
#endif
		// After the round, the countdown to the next round (0x004ba250 sets
		// +0x284, 0x004bd390 counts it down and then restarts the round or,
		// after roundsPerMap rounds, goes to the next map): the end-of-round
		// delay (sv.endOfRoundDelay, 15 in gpm_ti), plus sv.endDelay on the
		// map's last round. A game the menu started runs on the shipped
		// ServerSettings.con's values (3 and 15; 0x00499430).
		const net::ServerSettings menuSettings;
		const net::ServerSettings& sv = session.admin ? session.admin->settings : menuSettings;
		const int roundsPlayed = session.admin ? session.admin->roundsOnMap : session.roundsOnMap;
		const float kEndDelay = sv.roundEndCountdown(options.gameMode, roundsPlayed + 1 >= session.roundsPerMap);
		float sinceEnd = 0;
		const auto nextMapDue = [&] {
			return (serverNextMap && !session.playlist.empty()) || (!session.playlist.empty() && sinceEnd >= kEndDelay);
		};
		// The scripts' end-of-round text (the debriefing's records): a
		// joined game's comes in data block 8, which can follow the round's
		// end; the debriefing takes it when it comes (0x0047c7a0).
		const auto endOfRoundText = [&] {
			net::RemoteWorld::EndOfRoundData data;
			return !session.client ? gameLogic.endOfRoundData()
				: session.client->world().endOfRoundData(data) ? data.text : std::string();
		};
		const auto showEndOfRound = [&] {
			if (endOfRoundShown && endOfRoundBindings.summary().endOfRoundText != endOfRoundText()) {
				dice::hfe::menu::RoundSummary summary = endOfRoundBindings.summary();
				summary.endOfRoundText = endOfRoundText();
				endOfRoundBindings.setSummary(summary);
			}
			if (endOfRoundShown || options.dedicated) {
				return;
			}
			endOfRoundShown = true;
			// The round's data first: the movie's first frame reads it
			// (getMyTeam, isValidEOR) and keeps what it got.
			dice::hfe::menu::RoundSummary summary = session.client
				? remoteRoundSummary(options, session.client->world())
				: roundSummary(options, round, gameLogic, scoreOf, "BF2142 server");
			summary.endOfRoundText = endOfRoundText();
			if (session.menuBindings) {
				session.menuBindings->recordRound(summary); // the soldier's stats and rank
			}
			// The played level's texts (EndOfRound.getPreviousMap*Description).
			if (std::string desc; files.readText("Levels/" + summary.previousMapPath + "/Info/" + summary.previousMapPath + ".desc", desc)) {
				const dice::hfe::menu::LevelDescription level =
					dice::hfe::menu::parseLevelDescription(desc, summary.previousGameMode, summary.previousMapSize);
				summary.previousMapDescriptionKey = level.briefingKey.empty() ? level.briefing : level.briefingKey;
				summary.previousGameModeDescriptionKey = level.gameModeKey.empty() ? level.gameModeText : level.gameModeKey;
			}
			summary.playerName = options.playerName;
			endOfRoundBindings.setSummary(summary);
			std::vector<uint8_t> dfm;
			std::string error;
			if (!files.readFile("Menu/External/FlashMenu/endOfRound.dfm", dfm) || !endOfRound.loadDfm(dfm, &error)) {
				std::fprintf(stderr, "cannot load endOfRound.dfm: %s\n", error.c_str());
				return;
			}
			// JOIN GAME: on to the next map without waiting out sv.endDelay.
			// SPECTATOR (readyToPlay(true): the host's event 0x10 -> SwiffHost
			// slot 0x3c0, 0x0046c780): JoinAsSpectator to the server; a game
			// of our own runs the server's handler (0x005142a0) itself.
			endOfRoundBindings.onReadyToPlay = [&](bool asSpectator) {
				std::printf("end of round: readyToPlay(%d), %zu playlist maps, %.0f of %.0f s\n", asSpectator, session.playlist.size(),
					sinceEnd, kEndDelay);
				sinceEnd = std::max(sinceEnd, kEndDelay);
				if (!asSpectator) {
					return;
				}
				if (session.client) {
					session.client->joinAsSpectator();
				} else if (session.admin && !session.admin->settings.ranked && session.admin->settings.allowSpectators) {
					round.setSpectator(round.localPlayer(), true);
					playerCamera.spectator = true;
				}
			};
			showMenu = false;
		};
		// --spawn: the objects to look at (or shoot at: placed before the
		// player's --actions, and settled with the round's own).
		std::vector<uint32_t> spawnedIds;
		for (const std::string& spawn : options.spawns) {
			const size_t at = spawn.find('@');
			world::ObjectTemplate* spawned = templates.find(spawn.substr(0, at));
			float x = 0, y = 0, z = 0, yaw = 0;
			if (!spawned || at == std::string::npos
				|| std::sscanf(spawn.c_str() + at + 1, "%f/%f/%f/%f", &x, &y, &z, &yaw) < 3) {
				std::fprintf(stderr, "cannot spawn %s\n", spawn.c_str());
				continue;
			}
			if (const world::Object* made = objects.create(spawned, {x, y, z}, {yaw, 0, 0})) {
				spawnedIds.push_back(made->id());
			}
		}
		const size_t before = objects.objects().size();
		// For a screenshot, let the spawned vehicles settle for 3 seconds.
		const int ticks = options.screenshot.empty() ? 1 : 90;
		for (int i = 0; i < ticks; ++i) {
			step();
		}
		// A screenshot of a joined game waits (in real time, up to 5 s; 25 s
		// with --play, the server's start delay and spawn time) for the
		// server's first control-object record and a second more of
		// updates, so the view has our soldier.
		// (Not for a demo: it has no control object of its own.)
		if (session.client && !options.screenshot.empty() && !g_demo) {
			const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(options.playTeam != 0 ? 25 : 5);
			int after = -1;
			while (std::chrono::steady_clock::now() < until && after != 0 && session.client) {
				step();
				if (after < 0 && session.client && session.client->world().hasControlObject()) {
					after = 30;
				} else if (after > 0) {
					--after;
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(33));
			}
		}
		std::printf("round started: %zu control points, %zu spawners, %zu objects spawned, %zu with physics\n",
			round.controlPoints().size(), round.spawners().size(), objects.objects().size() - before,
			round.physicsBodies());
		if (options.bots > 0 && !bots.enabled()) {
			// As the original: a level without AI data (no AI/AI.ai, no
			// navigation mesh) has no bots.
			std::printf("no bots on this level (it has no AI navigation data)\n");
		}
		// The AI runs on this server (AIDLL's interface; in sp1, gpm_sp and
		// gpm_coop a wreck's armour drains three times as fast, 0x00652380).
		round.setAiRunning(bots.enabled() && options.bots > 0);
		if (bots.enabled() && options.bots > 0) {
			bots.prepareTitanGrids(); // the Titans stand after the first step
		}
		// The SAI's kit choice at a bot's respawn (AIDLL 0x100f04a0) draws
		// from the team's kits.
		for (int team = 1; team <= 2; ++team) {
			std::vector<std::pair<std::string, std::string>> teamKits;
			for (const game::Kit& kit : gameLogic.team(team).kits) {
				teamKits.push_back({kit.name, kit.soldier});
			}
			bots.setTeamKits(team, std::move(teamKits));
		}
		// A hosted round's countdown began in the first step, its reset
		// (onCountdown) before anyone below joined: they wait out its end as
		// the reset's players do (0x004bd2a0), so their first spawn comes with
		// the round playing and the game mode's PlayerSpawn handler hears it
		// (gpm_cq's onCPTrigger reads the `killed` it sets).
		const auto countdownSpawnIn = [&] {
			return hosted && gameLogic.roundState() == 2 ? gameLogic.startCountdown() + 2.0f / 30.0f : 0.0f;
		};
		for (int i = 0; i < (bots.enabled() ? options.bots : 0); ++i) {
			const int team = i % 2 == 0 ? (options.playTeam == 1 ? 2 : 1) : (options.playTeam == 1 ? 1 : 2);
			// A bot's name: the next of AI/BotNames.ai's (aiSettings.addBotName,
			// AIDLL 0x10050a20 from the AI player factory 0x0089e7a0).
			std::string botName = botSettings.nextBotName();
			const int bot = round.addPlayer(botName.empty() ? "Bot" + std::to_string(i + 1) : botName, team, true);
			// Bots take the team's kits in turn.
			const auto& kits = gameLogic.team(team).kits;
			if (!kits.empty()) {
				const game::Kit& kit = kits[static_cast<size_t>(i / 2) % kits.size()];
				round.setKit(bot, kit.name, kit.soldier);
			}
			round.joinAiSquad(bot); // AIDLL 0x10089000
			// It spawns once its AI chose where (BotManager::chooseRespawn), or
			// after the countdown.
			round.holdSpawn(bot, countdownSpawnIn());
		}
		if (options.director && session.client) {
			std::printf("director: only for a game of our own (not on a server): --spectate there\n");
		}
		if (options.director && !session.client) {
			// --director: the local player joins as a spectator (JoinAsSpectator's
			// flag: no soldier, left out of the teams' lists), so every soldier
			// is a bot's; the director then follows them.
			const int local = round.joinPlayer(options.playTeam == 1 ? 1 : 2);
			round.setSpectator(local, true);
			playerCamera.spectator = true;
			g_spawnScreenHidden = true;
			if (!bots.enabled() || options.bots <= 0) {
				std::printf("director: no bots to watch (give --bots N on a level with AI navigation data)\n");
			}
			game::director::Settings shots = options.directorSettings;
			if (options.directorFirstPerson) {
				// Every infantry shot in the bot's own eye (with
				// enhanced.followFirstPerson, his arms and weapon); no orbits.
				shots.firstPersonShare = 1;
				shots.wideShare = 0;
			}
			director.emplace(round, &bots, shots);
			director->onCut = [&round](const game::director::Cut& cut) {
				game::GameWorld::PlayerInfo who;
				const bool known = round.playerInfo(cut.subject, who);
				const world::Object* vehicle = known && who.vehicle ? round.objects().find(who.vehicle) : nullptr;
				const std::string in = vehicle && vehicle->objectTemplate() ? ", in " + vehicle->objectTemplate()->name() : "";
				std::printf("director: %7.1f s cut to %s (player %d%s) %s, %s, interest %.1f%s\n", cut.time,
					known ? who.name.c_str() : "?", cut.subject, in.c_str(), game::director::modeName(cut.mode),
					cut.reason.c_str(), cut.score, cut.engaged ? ", engaged" : "");
				std::fflush(stdout);
			};
			director->onTravel = [&director](float seconds, float metres) {
				if (seconds > 0) {
					std::printf("director: %7.1f s travel %.0f m in %.1f s\n", director->time(), metres, seconds);
				} else {
					std::printf("director: %7.1f s cut (%.0f m: too far to travel)\n", director->time(), metres);
				}
				std::fflush(stdout);
			};
			std::printf("director: player %d spectates; %d bots play; following %s\n", local, bots.enabled() ? options.bots : 0,
				game::director::policyName(options.directorSettings.policy));
		}
		if (options.playTeam != 0 && !options.director) {
			// The soldier's chosen unlocks (every unlock is owned anyway).
			if (session.menuBindings) {
				// The profile's unlocks are both the soldier's chosen ones and
				// those it owns (player slot 0x2a8; the kit menu's equip below
				// changes only the chosen).
				round.localPlayerUnlocks = stats::containersFor(stats::unlockContainers(templates), session.menuBindings->soldierUnlocks());
				round.localPlayerOwned = round.localPlayerUnlocks;
			}
			const bool enterDeploymentFirst = options.view && options.drive.empty() && options.simulate == 0 && !hosted
				&& (options.spawnScreen || (options.screenshot.empty() && options.actions.empty() && options.remoteActions.empty()
					&& options.inputScript.empty() && options.menuScript.empty() && options.hudClicks.empty() && options.console.empty())) && options.kit.empty();
			if (enterDeploymentFirst) {
				round.joinPlayer(options.playTeam);
			}
			if (!options.unlocks.empty()) {
				// --unlocks: these containers chosen and owned, as the customise
				// screen's equipped unlocks (the rest stay owned).
				round.localPlayerUnlocks = options.unlocks;
				round.localPlayerOwned = options.unlocks;
			}
			// Play (not a diagnostic wanting the soldier now) waits out a hosted
			// round's countdown as the bots do.
			const float heldFor = enterDeploymentFirst || !options.drive.empty() || !options.actions.empty()
					|| !options.screenshot.empty()
				? 0.0f
				: countdownSpawnIn();
			if (heldFor > 0) {
				round.holdSpawn(round.joinPlayer(options.playTeam), heldFor);
			}
			// In the window his spawn wants deployment's Done (the viewer's
			// requireSpawnConfirmation), as a local round's first deployment.
			const bool deployHeld = heldFor > 0 && options.simulate == 0;
			const world::Object* player = enterDeploymentFirst || heldFor > 0 ? nullptr : round.spawnPlayer(options.playTeam);
			if ((player || heldFor > 0) && !options.kit.empty()) {
				// --kit: the kit of the team's list, taken as the spawn screen's
				// choice and spawned with at once (the first soldier is let go).
				const auto& kits = gameLogic.team(options.playTeam).kits;
				const game::Kit* chosen = nullptr;
				for (size_t i = 0; i < kits.size(); ++i) {
					if (kits[i].name == options.kit || std::to_string(i + 1) == options.kit) {
						chosen = &kits[i];
					}
				}
				if (!chosen) {
					std::fprintf(stderr, "no kit %s; the team's kits:", options.kit.c_str());
					for (const game::Kit& kit : kits) {
						std::fprintf(stderr, " %s", kit.name.c_str());
					}
					std::fprintf(stderr, "\n");
				} else {
					round.setKit(round.localPlayer(), chosen->name, chosen->soldier);
					if (player) {
						round.setHitPoints(round.playerObject(), 0);
						step();
						player = round.spawnPlayer(options.playTeam);
					}
				}
			}
			if (enterDeploymentFirst || player || heldFor > 0) {
				// Our soldier's name, as a client sends it (--name, else the menu's soldier).
				const std::string name = !options.playerName.empty() ? options.playerName
					: session.menuBindings ? session.menuBindings->soldierName() : std::string();
				if (!name.empty()) {
					round.setPlayerName(round.localPlayer(), name);
				}
				if (enterDeploymentFirst || deployHeld) {
					const std::vector<int> points = round.spawnablePoints(options.playTeam);
					round.setSpawnChoice(round.localPlayer(), points.empty() ? -1 : points.front());
				}
				g_initialDeploymentPending = enterDeploymentFirst || deployHeld;
				if (enterDeploymentFirst || deployHeld) {
					std::printf("player joined team %d; awaiting initial deployment (player %d)\n", options.playTeam, round.localPlayer());
				}
				round.joinSquad(round.localPlayer(), round.openSquad(options.playTeam));
				if (options.squadLeader) {
					// --squad-leader: lead a squad of our own, which the team's
					// bots join (the squad leader's items want members).
					int own = 0;
					const auto everyone = round.playerList();
					for (int squad = 1; squad <= 9 && own == 0; ++squad) {
						if (std::none_of(everyone.begin(), everyone.end(), [&](const game::GameWorld::PlayerInfo& p) {
								return p.team == options.playTeam && p.squad == squad;
							})) {
							own = squad;
						}
					}
					if (own != 0 && round.joinSquad(round.localPlayer(), own)) {
						int joined = 0;
						for (const auto& p : everyone) {
							if (p.ai && p.team == options.playTeam && joined < 5 && round.joinSquad(p.id, own)) {
								++joined;
							}
						}
					}
				}
				if (player) {
					std::printf("playing %s at %.1f/%.1f/%.1f\n", player->objectTemplate()->name().c_str(),
						player->position().x, player->position().y, player->position().z);
				} else if (heldFor > 0 && !deployHeld) {
					std::printf("player joined team %d; spawns as the round starts, in %.1f s\n", options.playTeam, heldFor);
				}
				// --actions: the player's inputs, a tick each unless a count
				// follows ("fire:30 altfire:3 reload wait:60 item:2 firemode prone:20
				// crouch:20 jump turn:90 pitch:-10 sprint:30 forward:30 up:150"), and
				// what the weapon in hand says after each.
				const auto runActions = [&] {
					std::istringstream actions(options.actions);
					size_t impactsSeen = round.impactsTotal();
					// The objects there are now: each action lists the new ones
					// (a thrown or placed gadget, a deployed gun, a drone).
					std::set<uint32_t> objectsSeen;
					for (const auto& o : objects.objects()) {
						objectsSeen.insert(o->id());
					}
					// What the kit carries, and the squad.
					if (game::GameWorld::PlayerInfo me; round.playerInfo(round.localPlayer(), me)) {
						std::printf("carries:");
						for (const auto& [slot, name] : me.carried) {
							std::printf(" %d:%s", slot, name.c_str());
						}
						const auto everyone = round.playerList();
						std::printf("; squad %d of %zu%s\n", me.squad,
							me.squad == 0 ? size_t {0}
										  : static_cast<size_t>(std::count_if(everyone.begin(), everyone.end(),
												[&me](const game::GameWorld::PlayerInfo& p) { return p.team == me.team && p.squad == me.squad; })),
							me.squadLeader ? ", leader" : "");
					}
					for (std::string command; actions >> command;) {
						const size_t colon = command.find(':');
						const std::string op = command.substr(0, colon);
						const float value = colon == std::string::npos ? 1.0f : static_cast<float>(std::atof(command.c_str() + colon + 1));
						const int ticks = std::max(1, static_cast<int>(value));
						game::GameWorld::PlayerInfo me;
						round.playerInfo(round.localPlayer(), me);
						game::SoldierInput act;
						// The look so far, with the recoil's kick taken into it
						// (as the window's mouse look does, Viewer's takeAimKick).
						act.aimPitch = me.aimPitch;
						round.takeAimKick(round.localPlayer());
						bool known = true;
						if (op == "fire" || op == "altfire" || op == "flare" || op == "wait" || op == "forward" || op == "sprint"
							|| op == "prone" || op == "crouch") {
							act.fire = op == "fire";
							act.altFire = op == "altfire";
							act.flareFire = op == "flare"; // c_PIFlareFire: a seat's flares or active defence
							act.throttle = op == "forward" || op == "sprint" ? 1.0f : 0.0f;
							act.sprint = op == "sprint";
							act.pose = op == "prone" ? game::SoldierPose::Prone : op == "crouch" ? game::SoldierPose::Crouch
																							   : game::SoldierPose::Stand;
							for (int i = 0; i < ticks; ++i) {
								round.setPlayerInput(act);
								playerCamera.setAltFire(act.altFire); // the zoom, as the window's right button
								step();
							}
							playerCamera.setAltFire(false);
						} else if (op == "reload" || op == "firemode" || op == "jump" || op == "item" || op == "use" || op == "nextitem"
							|| op == "previtem") {
							act.reload = op == "reload";
							act.itemStep = op == "nextitem" ? 1 : op == "previtem" ? -1 : 0; // the wheel
							act.toggleFireRate = op == "firemode";
							act.jump = op == "jump";
							act.use = op == "use";
							act.selectItem = op == "item" ? ticks : 0;
							round.setPlayerInput(act);
							step();
							round.setPlayerInput({});
							step();
						} else if (op == "up") {
							// Lifted that many metres (to open a parachute from height).
							round.setSoldierPosition(me.soldier, me.position + physics::Vec3 {0, value, 0});
							step();
						} else if (op == "goto") {
							// Placed at x/y/z, facing yaw degrees (a known spot to shoot from).
							float x = 0, y = 0, z = 0, yaw = me.yaw;
							if (std::sscanf(command.c_str() + colon + 1, "%f/%f/%f/%f", &x, &y, &z, &yaw) >= 3) {
								round.setSoldierPosition(me.soldier, {x, y, z});
								for (int i = 0; i < 8; ++i) {
									round.playerInfo(round.localPlayer(), me);
									const float left = std::remainder(yaw - me.yaw, 360.0f);
									if (std::fabs(left) < 0.5f) {
										break;
									}
									act.turn = left * 0.5f;
									round.setPlayerInput(act);
									step();
								}
								round.setSoldierPosition(me.soldier, {x, y, z});
							}
						} else if (op == "turn" || op == "pitch") {
							act.turn = op == "turn" ? value : 0.0f;
							act.aimPitch = op == "pitch" ? value : me.aimPitch;
							round.setPlayerInput(act);
							step();
						} else {
							known = false;
							std::fprintf(stderr, "actions: unknown command %s\n", command.c_str());
						}
						if (known) {
							round.playerInfo(round.localPlayer(), me);
							const game::FireArm* gun = round.playerWeapon();
							std::string held;
							for (const auto& [slot, name] : me.carried) {
								if (slot == me.inHandSlot) {
									held = name;
								}
							}
							std::printf("action %s: %s slot %d %s, %d rounds, %d magazines, fire mode %d%s%s; at %.1f/%.1f/%.1f yaw %.0f\n",
								command.c_str(), me.alive ? "alive" : "dead", me.inHandSlot, held.c_str(), gun ? gun->roundsInMag() : -1,
								gun ? gun->magsLeft() : -1, gun ? gun->fireMode() : -1, gun && gun->reloading() ? ", reloading" : "",
								me.vehicle ? ", in a vehicle" : "", me.position.x, me.position.y, me.position.z, me.yaw);
							if (round.projectilesInFlight() > 0) {
								std::printf("  %zu rounds in flight\n", round.projectilesInFlight());
							}
							std::printf("  %.1f hit points, battery %.2f%s\n", round.hitPoints(me.soldier), me.battery,
								me.cloaked ? ", cloaked" : "");
							if (me.vehicle && me.seat >= 0) {
								// The seat's active weapon of each group (PIFire, PIAltFire, PIFlareFire).
								const auto seats = round.vehicleSeats(me.vehicle);
								std::printf("  vehicle %.1f hit points; seat guns:", round.hitPoints(me.vehicle));
								for (int group = 0; group < 3; ++group) {
									const int index = round.seatWeaponIndex(me.vehicle, me.seat, group);
									if (index < 0 || static_cast<size_t>(me.seat) >= seats.size()
										|| static_cast<size_t>(index) >= seats[static_cast<size_t>(me.seat)].weapons.size()) {
										continue;
									}
									const game::FireArm* arm = round.seatFireArm(me.vehicle, me.seat, index);
									std::printf(" [%d] %s %d/%d%s", group,
										seats[static_cast<size_t>(me.seat)].weapons[static_cast<size_t>(index)].weapon.c_str(),
										arm ? arm->roundsInMag() : -1, arm ? arm->magsLeft() : -1, arm && arm->reloading() ? " reloading" : "");
								}
								std::printf("\n");
							}
							std::string fresh;
							for (const auto& o : objects.objects()) {
								if (objectsSeen.insert(o->id()).second && o->objectTemplate()) {
									char line[160];
									std::snprintf(line, sizeof line, " %s@%.1f/%.1f/%.1f", o->objectTemplate()->name().c_str(),
										o->position().x, o->position().y, o->position().z);
									fresh += line;
								}
							}
							if (!fresh.empty()) {
								std::printf("  new objects:%s\n", fresh.c_str());
							}
							// The rounds' hits since the last action, and the
							// --spawn targets' hit points.
							if (round.impactsTotal() > impactsSeen) {
								const size_t fresh = std::min(round.impactsTotal() - impactsSeen, round.impacts().size());
								std::printf("  %zu hits:", round.impactsTotal() - impactsSeen);
								for (size_t i = round.impacts().size() - fresh; i < round.impacts().size(); ++i) {
									const auto& hit = round.impacts()[i];
									const world::Object* struck = hit.object ? objects.find(hit.object) : nullptr;
									std::printf(" %s %.0f", struck ? struck->objectTemplate()->name().c_str() : "terrain", hit.damage);
								}
								std::printf("\n");
								impactsSeen = round.impactsTotal();
							}
							for (uint32_t id : spawnedIds) {
								if (const world::Object* target = objects.find(id)) {
									std::printf("  target %s: %.1f hit points at %.1f/%.1f/%.1f%s\n", target->objectTemplate()->name().c_str(),
										round.hitPoints(id), target->position().x, target->position().y, target->position().z,
										target->destroyed() ? ", destroyed" : "");
								}
							}
						}
					}
				};
				if (!options.drive.empty()) {
					// A leading goto: places the soldier before the vehicle comes
					// (a roof to start from); the other actions run in the seat.
					if (options.actions.rfind("goto:", 0) == 0) {
						const size_t end = options.actions.find(' ');
						const std::string rest = end == std::string::npos ? "" : options.actions.substr(end + 1);
						options.actions = options.actions.substr(0, end);
						runActions();
						options.actions = rest;
					}
					// A vehicle 2.5 m ahead of the soldier: enter it and drive.
					world::ObjectTemplate* vehicle = templates.find(options.drive);
					const float yaw = player->rotation().x * 3.14159265f / 180.0f;
					const terrain::Heightmap* terrainHeights = heightmaps.primary();
					const auto terrainAt = [&](float x, float z) {
						return terrainHeights && terrainHeights->loaded() ? terrainHeights->heightAt(x, z) : player->position().y;
					};
					// What is under a spot: the first surface a segment down from
					// 3 m over the soldier's feet meets (an object's projectile
					// LOD, a roof or a deck, or the terrain), and whether 3 m over
					// it are clear (no wall or ceiling for the vehicle to land in).
					const float feet = player->position().y;
					const auto surfaceAt = [&](float x, float z, float& y) {
						const float ground = terrainAt(x, z);
						const physics::Vec3 from {x, std::max(feet, ground) + 3.0f, z};
						const physics::Vec3 to {x, ground - 1.0f, z};
						float fraction = 1;
						uint32_t hitObject = 0;
						y = round.segmentHit(from, to, round.playerObject(), fraction, hitObject)
							? from.y + (to.y - from.y) * fraction
							: ground;
						float above = 1;
						return !round.segmentHit({x, y + 0.3f, z}, {x, y + 3.0f, z}, round.playerObject(), above, hitObject);
					};
					// A spot takes the vehicle when its middle and a 4 x 6 m
					// footprint's corners (facing the soldier's way) are clear
					// and level with each other (within 1 m): no edge of a
					// roof or a tower's platform under it.
					const auto footprint = [&](float cx, float cz, float& cy) {
						if (!surfaceAt(cx, cz, cy)) {
							return false;
						}
						for (const float side : {-2.0f, 2.0f}) {
							for (const float along : {-3.0f, 3.0f}) {
								const float px = cx + std::cos(yaw) * side + std::sin(yaw) * along;
								const float pz = cz - std::sin(yaw) * side + std::cos(yaw) * along;
								float py = 0;
								if (!surfaceAt(px, pz, py) || std::fabs(py - cy) > 1.0f) {
									return false;
								}
							}
						}
						return true;
					};
					// The spot ahead when it takes the vehicle at about the
					// soldier's level; else the nearest such spot round him (up
					// to 10 m); else the nearest open ground (the terrain itself)
					// within 60 m.
					float x = player->position().x + std::sin(yaw) * 2.5f, z = player->position().z + std::cos(yaw) * 2.5f;
					float y = terrainAt(x, z);
					bool placed = false;
					for (int pass = 0; pass < 2 && !placed; ++pass) {
						const float maxRadius = pass == 0 ? 10.0f : 60.0f;
						for (float r = 2.5f; r <= maxRadius && !placed; r += pass == 0 ? 1.5f : 4.0f) {
							for (int k = 0; k < 16 && !placed; ++k) {
								const float a = yaw + static_cast<float>(k) * 0.3926991f; // ahead first, then round
								const float cx = player->position().x + std::sin(a) * r, cz = player->position().z + std::cos(a) * r;
								float cy = 0;
								if (!footprint(cx, cz, cy)) {
									continue;
								}
								const bool ok = pass == 0 ? std::fabs(cy - feet) < 1.5f : std::fabs(cy - terrainAt(cx, cz)) < 0.2f;
								if (ok) {
									x = cx;
									y = cy;
									z = cz;
									placed = true;
								}
							}
						}
					}
					if (!placed) {
						surfaceAt(x, z, y);
					}
					const world::Object* made = vehicle ? objects.create(vehicle, {x, y + 1.5f, z}, {player->rotation().x, 0, 0}) : nullptr;
					const uint32_t madeId = made ? made->id() : 0;
					if (!made) {
						std::fprintf(stderr, "cannot spawn %s\n", options.drive.c_str());
					} else {
						// Stand at its left side, out of its way while it lands (a
						// wide one, the IFV, crushed a soldier 2.5 m ahead), and
						// again once it has (it may have been pushed out of a
						// tight spot).
						const auto standBeside = [&](float away) {
						// (The one made here, not the level's own of that kind.)
						if (const world::Object* car = objects.find(madeId)) {
							// Clear of its hull: half a metre past its box's left side
							// (`away` m while it lands: falling, a wide one, the IFV,
							// ran over a soldier at its side).
							const float carYaw = car->rotation().x * 3.14159265f / 180.0f;
							physics::Vec3 low, high;
							const float out = away > 0 ? away
								: round.objectBox(car->id(), low, high)          ? std::max(1.8f, -low.x + 0.5f)
																				  : 1.8f;
							const physics::Vec3 side {car->position().x - std::cos(carYaw) * out, car->position().y,
								car->position().z + std::sin(carYaw) * out};
							physics::Vec3 entry;
							if (away <= 0 && round.entryPoint(car->id(), entry)) {
								// At its entry point, where the use key reaches.
								round.setSoldierPosition(round.playerObject(),
									{entry.x, std::max(entry.y - 1.0f, terrainHeights ? terrainHeights->heightAt(entry.x, entry.z) : entry.y),
										entry.z});
								return;
							}
							round.setSoldierPosition(round.playerObject(),
								{side.x, std::max(side.y - 0.5f, terrainHeights ? terrainHeights->heightAt(side.x, side.z) : side.y), side.z});
						}
						};
						standBeside(10);
						// Let it land (briefly: on a slope it would roll out of reach).
						for (int i = 0; i < 15; ++i) {
							step();
						}
						standBeside(0);
						game::SoldierInput use;
						use.use = true;
						round.setPlayerInput(use);
						step();
						const world::Object* car = round.playerVehicle();
						std::printf("drive: %s\n", car ? "entered" : "could not enter");
						const auto report = [&](const char* what) {
							const world::Object* v = round.playerVehicle();
							const game::Vehicle* state = round.playerVehicleState();
							if (v && state) {
								std::printf("  %s: at %.1f/%.1f/%.1f yaw %.0f, gear %d, rpm %.2f\n", what, v->position().x,
									v->position().y, v->position().z, v->rotation().x, state->gear(), state->rpm());
							} else if (v) {
								std::printf("  %s: at %.1f/%.1f/%.1f yaw %.0f pitch %.0f roll %.0f, %.0f hit points\n", what,
									v->position().x, v->position().y, v->position().z, v->rotation().x, v->rotation().y,
									v->rotation().z, round.hitPoints(v->id()));
							} else {
								std::printf("  %s: not aboard\n", what);
							}
						};
						report("parked");
						const auto drive = [&](float throttle, float steer, int ticks) {
							game::SoldierInput input;
							input.throttle = throttle;
							input.strafe = steer;
							for (int i = 0; i < ticks; ++i) {
								round.setPlayerInput(input);
								step();
							}
						};
						if (options.seat == 0) { // --seat: stay parked (an aircraft would fly off and crash)
						drive(1, 0, 90);
						report("after 3 s of throttle");
						drive(-1, 0, 30);
						report("after 1 s braking");
						drive(0.5f, 1, 45);
						report("after 1.5 s turning right");
						}
						if (options.seat > 0) {
							// --seat N: stay aboard in that seat for the screenshot.
							game::SoldierInput seat;
							seat.switchSeat = options.seat;
							round.setPlayerInput(seat);
							step();
							for (int i = 0; i < 30; ++i) {
								round.setPlayerInput({});
								step();
							}
							game::GameWorld::PlayerInfo me;
							round.playerInfo(round.localPlayer(), me);
							std::printf("  in seat %d of %zu\n", me.seat + 1, round.vehicleSeats(me.vehicle).size());
							if (options.botDriver) {
								const int bot = round.seatNearestBot(me.vehicle);
								std::printf("  bot driver: %d\n", bot);
							}
							runActions(); // --actions in the seat
						} else {
						// The gunner's seat (F2): turn the gun a quarter round and fire.
						game::SoldierInput gunner;
						gunner.switchSeat = 2;
						round.setPlayerInput(gunner);
						step();
						game::GameWorld::PlayerInfo me;
						round.playerInfo(round.localPlayer(), me);
						const size_t impactsBefore = round.impacts().size();
						for (int i = 0; i < 30; ++i) {
							game::SoldierInput aim;
							aim.turn = i < 15 ? 6.0f : 0.0f;
							aim.aimPitch = 5;
							aim.fire = i >= 15;
							round.setPlayerInput(aim);
							step();
						}
						float yaw = 0, pitch = 0;
						const bool armed = round.gunAim(me.vehicle, me.seat, yaw, pitch);
						std::printf("  seat %d of %zu%s; gun at yaw %.0f pitch %.0f; %d rounds fired, %zu hit something\n", me.seat + 1,
							round.vehicleSeats(me.vehicle).size(), armed ? " (a gunner)" : "", yaw, pitch,
							round.playerRounds(false, false).empty() ? 0 : round.playerRounds(false, false)[0].count,
							round.impacts().size() - impactsBefore);
						// Critical damage: below armor.criticalDamage it burns down, and
						// the soldier aboard dies with it (not before a screenshot:
						// the picture is of the player aboard).
						const uint32_t carId = me.vehicle;
						if (options.screenshot.empty()) {
						round.setHitPoints(carId, 100);
						int burnt = 0;
						for (; burnt < 30 * 20 && !objects.find(carId)->destroyed(); ++burnt) {
							round.setPlayerInput({});
							step();
						}
						round.playerInfo(round.localPlayer(), me);
						std::printf("  at 100 hit points it burnt out after %.1f s; the gunner is %s\n", burnt / 30.0f,
							me.alive ? "alive" : "dead");
						}
						}
					}
				} else if (!options.screenshot.empty() && player) { // (--spawn-screen has no soldier yet)
					// Run forward for two seconds to show the soldier moving.
					game::SoldierInput forward;
					forward.throttle = 1;
					for (int i = 0; i < 60; ++i) {
						round.setPlayerInput(forward);
						step();
					}
					const world::Object* moved = round.player();
					std::printf("after 2 s: %.1f/%.1f/%.1f\n", moved->position().x, moved->position().y,
						moved->position().z);
					const auto printAnimations = [&] {
						std::printf("  animations:");
						for (const std::string& name : round.playingAnimations(moved->id())) {
							std::printf(" %s", name.c_str());
						}
						std::printf("\n");
					};
					printAnimations();
					// And fire a burst slightly down.
					game::SoldierInput shoot;
					shoot.fire = true;
					shoot.aimPitch = -3;
					for (int i = 0; i < 30; ++i) {
						round.setPlayerInput(shoot);
						step();
					}
					std::printf("fired: %d rounds left in the magazine, %zu impacts, %zu effect emitters\n",
						round.playerWeapon() ? round.playerWeapon()->roundsInMag() : -1, round.impacts().size(),
						round.effects().emitters());
					printAnimations();
					if (!round.impacts().empty()) {
						const auto& last = round.impacts().back();
						std::printf("  last impact at %.1f/%.1f/%.1f on object %u (material %u), damage %.1f\n",
							last.point.x, last.point.y, last.point.z, last.object, last.material, last.damage);
					}
					if (options.zoom) {
						// The right button once: the weapon's zoom, a second to settle.
						playerCamera.setAltFire(true);
						round.setPlayerInput({});
						step();
						playerCamera.setAltFire(false);
						for (int i = 0; i < 30; ++i) {
							round.setPlayerInput({});
							step();
						}
					}
					runActions();
					std::printf("first person: %s, eye %.2f m over the origin, field of view %.3f rad, zoom level %d%s;"
								" playing",
						playerCamera.firstPerson ? "on" : "off", playerCamera.eyeHeight(), playerCamera.fieldOfView(),
						playerCamera.zoomLevel(), playerCamera.zoomed() ? " (zoomed in)" : "");
					for (const std::string& name : playerCamera.playing()) {
						std::printf(" %s", name.c_str());
					}
					std::printf("\n");
				}
			} else {
				std::fprintf(stderr, "no spawn point for team %d\n", options.playTeam);
			}
		}
		// (Set before the headless run below: a hosted --simulate's
		// demo.recordDemo records the local player's camera too.)
		nametags::Nametags::View tagView;
		bool tagViewSeen = false; // a frame drawn (tagView is the camera's)
		{
			// The demo's camera file on a server with a local player
			// (0x005f9630): the player's view as last drawn; without a
			// window its soldier's eye, looking its way; without a control
			// object (0, 100, 0) unturned. A local round's recorder too.
			// Not retail: with --director (the local player spectates) the
			// file takes the director's view, what the screen shows; with
			// enhanced.demoCamera the demo's own director's while the local
			// player has no living soldier, and throughout a headless
			// --simulate (nobody plays the local player; with none at all
			// the file is made too).
			demoLocalCamera = [&](net::CameraKeyframe& frame) {
				const int local = round.localPlayer();
				const bool directed = enhancedSettings.enabled && enhancedSettings.demoCamera;
				const bool headless = options.simulate > 0 && !options.view && !options.dedicated;
				if (local < 0 && !(directed && headless)) {
					return false;
				}
				game::GameWorld::PlayerInfo info;
				const bool alive = local >= 0 && round.playerInfo(local, info) && info.alive;
				if (director || (directed && (!alive || headless))) {
					const game::director::Director* filming = director ? &*director : demoDirector ? &*demoDirector : nullptr;
					game::camera::Look look;
					float fovY = 1;
					if (filming && filming->view(look, fovY)) {
						const float eye[3] = {look.eye.x, look.eye.y, look.eye.z}, at[3] = {look.at.x, look.at.y, look.at.z};
						frame = host::demo_camera::lookFrame(eye, at);
						return true;
					}
				}
				frame = {};
				frame.followed = 0xffffffffu;
				if (!alive) {
					frame.position[1] = 100;
					return true;
				}
				float position[3] = {info.position.x, info.position.y + 1.6f, info.position.z};
				float yaw = info.yaw * 3.14159265f / 180.0f, pitch = info.aimPitch * 3.14159265f / 180.0f;
				if (tagViewSeen) {
					std::copy(tagView.position.begin(), tagView.position.end(), position);
					yaw = tagView.yaw;
					pitch = tagView.pitch;
				}
				float rows[9];
				host::demo_camera::rowsFromYawPitch(yaw, pitch, rows);
				host::demo_camera::quaternionFromRows(rows, frame.rotation);
				std::copy(position, position + 3, frame.position);
				return true;
			};
		}
		if (hosted) {
			hosted->localCamera = demoLocalCamera;
		}
		struct LocalCameraReset {
			host::HostedGame* hosted;
			std::function<bool(net::CameraKeyframe&)>& local;
			~LocalCameraReset()
			{
				if (hosted) {
					hosted->localCamera = nullptr;
				}
				local = nullptr;
			}
		} localCameraReset {hosted, demoLocalCamera};
		// --console "<command>" runs now, "<seconds>:<command>" once the round
		// is that old.
		for (const std::string& command : options.console) {
			const size_t colon = command.find(':');
			if (colon != std::string::npos && colon > 0 &&
				command.find_first_not_of("0123456789.", 0) == colon) {
				timedConsole.push_back({static_cast<float>(std::atof(command.c_str())), command.substr(colon + 1)});
				continue;
			}
			std::string output;
			console.execute(command, output, ConsoleAccess::Anyone);
			std::printf("console: %s%s%s\n", command.c_str(), output.empty() ? "" : " -> ", output.c_str());
		}
		if (!options.recordDemo.empty() && !session.client && !options.level.empty()) {
			// --record-demo <name>: demo.recordDemo <name> as the first round starts.
			std::printf("--record-demo: %s\n", recordDemo(std::exchange(options.recordDemo, {})).c_str());
		}
		// A dedicated server (--host --dedicated) runs on until stopped, or
		// for --simulate seconds over all its maps.
		const bool serverRun = options.dedicated && hosted;
		if (options.simulate > 0 || serverRun) {
			auto due = std::chrono::steady_clock::now();
			for (long i = 0; serverRun ? session.serverTicksLeft != 0 && !g_stopServer : i < options.simulate * 30L; ++i) {
				if (serverRun && session.serverTicksLeft > 0) {
					--session.serverTicksLeft;
				}
				if (hosted || session.client) {
					// A server (or a joined game) runs in real time: 30 ticks a second.
					due += std::chrono::microseconds(33333);
					std::this_thread::sleep_until(due);
				}
				step();
				if (gameLogic.ended() || (session.client && session.client->world().roundEnded())) {
					sinceEnd += 1.0f / 30.0f;
					showEndOfRound();
					if (endOfRound.loaded()) {
						endOfRound.advance(1.0f / 30.0f);
					}
				}
				if (nextMapDue()) {
					session.nextMap = true;
					if (serverNextMap) {
						std::printf("the admin asked for the next map\n");
					} else {
						std::printf("round over %.0f s ago: the next map\n", sinceEnd);
					}
					break;
				}
				// A joined game's map change: the new level loads now (the
				// window's loop leaves on it too), with the run's seconds left.
				if (session.client && session.levelChange && !serverRun) {
					options.simulate = std::max(1, options.simulate - static_cast<int>(i / 30));
					break;
				}
			}
#if BF2142_HAS_PYTHON
			if (serverRun && g_stopServer) {
				std::printf("the server stops\n");
				session.adminScript.shutdown(scripts);
			}
#endif
			if (endOfRound.loaded()) {
				std::printf("end of round shown: %zu script errors\n", endOfRound.scriptErrors().size());
				for (const std::string& error : endOfRound.scriptErrors()) {
					std::printf("  end of round script error: %s\n", error.c_str());
				}
			}
			if (soundTicks > 0) {
				std::printf("sound: %d ticks, %.3f ms a tick (%d weapon sounds, %d radio messages heard, %d voice-overs, "
							"%zu loops at the end)\n",
					soundTicks, soundSeconds * 1000.0 / soundTicks, gameAudio.weaponSounds, gameAudio.radioHeard,
					gameAudio.voiceOvers, gameSounds.loops());
				if (sound::enhancedAudioEnabled()) {
					std::printf("enhanced audio: HRTF status %d", sound::enhancedHrtfStatus());
#if BF2142_HAS_STEAM_AUDIO
					const sound::SteamAudioOcclusion::Stats& sa = steamAudio.stats();
					std::printf(", Steam Audio scene %zu triangles (built in %.0f ms), %.3f ms a tick for %.1f sources a tick (%.1f%% muffled)",
						sa.triangles, sa.buildSeconds * 1000.0, sa.simulateSeconds * 1000.0 / soundTicks,
						static_cast<double>(sa.sources) / soundTicks, sa.sources ? 100.0 * sa.muffled / sa.sources : 0.0);
#endif
					std::printf("\n");
				}
			}
			if (session.client) {
				// A joined game's: the server's tickets (ghost 0x201's) and
				// control points (their ghosts), as the HUD shows them.
				const net::RemoteWorld& world = session.client->world();
				std::printf("after %d s: tickets PAC %d, EU %d; control points:", options.simulate, world.tickets(1),
					world.tickets(2));
				for (const net::RemoteObject& o : world.objectList()) {
					if (o.kind == net::NetworkableKind::ControlPoint) {
						std::printf(" %u:%s", o.ghost, o.team == 1 ? "PAC" : o.team == 2 ? "EU" : "-");
					}
				}
				std::printf("; spawn groups:");
				for (const auto& [id, group] : world.spawnGroups()) {
					std::printf(" %d:%s", id, group.team == 1 ? "PAC" : group.team == 2 ? "EU" : "-");
				}
			} else {
				std::printf("after %d s: tickets PAC %.0f, EU %.0f; control points:", options.simulate,
					gameLogic.team(1).tickets, gameLogic.team(2).tickets);
				for (const auto& point : round.controlPointList()) {
					std::printf(" %d:%s", point.id, point.team == 1 ? "PAC" : point.team == 2 ? "EU" : "-");
				}
			}
			std::printf("\n");
			tickprof::report();
			if (director) {
				// --director: how often it cut and how much it watched a fight.
				const auto& cuts = director->cuts();
				const size_t engagedCuts = static_cast<size_t>(std::count_if(cuts.begin(), cuts.end(), [](const auto& c) { return c.engaged; }));
				std::map<std::string, int> reasons, modes;
				for (const auto& c : cuts) {
					++reasons[c.reason];
					++modes[game::director::modeName(c.mode)];
				}
				std::printf("director: %zu cuts in %.0f s (a shot every %.1f s), %zu (%.0f %%) to an engaged bot; "
							"the subject engaged at %.0f %% of %d decisions; reasons:",
					cuts.size(), director->time(), cuts.empty() ? 0.0 : director->time() / cuts.size(), engagedCuts,
					cuts.empty() ? 0.0 : 100.0 * engagedCuts / cuts.size(),
					director->decisions ? 100.0 * director->engagedDecisions / director->decisions : 0.0, director->decisions);
				for (const auto& [reason, n] : reasons) std::printf(" %s %d", reason.c_str(), n);
				std::printf("; modes:");
				for (const auto& [mode, n] : modes) std::printf(" %s %d", mode.c_str(), n);
				std::printf("\n");
				const game::director::Summary sum = game::director::summarize(cuts, director->time());
				std::printf("director: %d shots on a subject, %.1f s on average (median %.1f, longest %.1f), %d angle changes; "
							"%d follows of a killer, %.1f s on average (longest %.1f, %.0f %% of the time), %d chained, longest chain %d\n",
					sum.shots, sum.meanShot, sum.medianShot, sum.longestShot, sum.angles, sum.follows, sum.meanFollow,
					sum.longestFollow, 100 * sum.followShare, sum.chained, sum.longestChain);
			}
			std::printf("  state fingerprint %016llx\n", static_cast<unsigned long long>(round.stateFingerprint()));
			if (const auto lost = round.objectsOutOfWorld(); !lost.empty()) {
				std::printf("  %zu objects out of the world\n", lost.size());
			}
			for (const auto& titan : round.titans()) {
				std::printf("  titan %s: %.0f / %.0f hit points (%.1f %%%s), consoles %d of %d, core %s, at %.0f/%.0f/%.0f\n",
					titan.team == 1 ? "PAC" : "EU", titan.hitPoints, titan.maxHitPoints, titan.percent,
					titan.wreck ? ", a wreck" : titan.shield ? ", shield up" : ", shield down", titan.consolesLeft,
					titan.consoles, titan.coreDestroyed ? "destroyed" : titan.coreExposed ? "exposed" : "closed",
					titan.position.x, titan.position.y, titan.position.z);
			}
			// The spawners waiting on a game event (activateOnEvent: the Titan
			// shields' destroyedGameEvent switches them on).
			int eventOn = 0, eventOff = 0;
			for (const auto& spawner : round.spawners()) {
				if (spawner->settings().activateOnEvent != -1 || spawner->settings().deActivateOnEvent != -1) {
					(spawner->active() ? eventOn : eventOff) += 1;
				}
			}
			if (eventOn + eventOff > 0) {
				std::printf("  spawners on game events: %d on, %d off\n", eventOn, eventOff);
			}
			for (const auto& silo : round.missileSilos()) {
				std::printf("  silo %d: %s, %s, %d missiles fired\n", silo.controlPoint,
					silo.team == 1 ? "PAC" : silo.team == 2 ? "EU" : "neutral",
					silo.loaded ? "loaded" : ("reloading " + std::to_string(static_cast<int>(silo.reloadLeft)) + " s").c_str(),
					silo.launched);
			}
			if (session.client) {
				// A joined game: the server's players as we see them, and how
				// the prediction of our own soldier went.
				const net::RemoteWorld& world = session.client->world();
				for (const net::RemotePlayer& p : world.playerList()) {
					const net::RemoteObject* soldier = p.soldierGhost ? world.object(p.soldierGhost) : nullptr;
					if (p.local && prediction.active()) {
						const net::Vec3f f = prediction.feet();
						std::printf("  %-8s %s (ours) predicted at %.2f/%.2f/%.2f, server at %.2f/%.2f/%.2f", p.name.c_str(),
							p.team == 1 ? "PAC" : "EU ", f.x, f.y, f.z, world.controlPlace().x,
							world.controlPlace().y, world.controlPlace().z);
					} else if (soldier && soldier->hasPosition) {
						std::printf("  %-8s %s at %.2f/%.2f/%.2f health %.2f (tick %u)", p.name.c_str(), p.team == 1 ? "PAC" : "EU ",
							soldier->position.x, soldier->position.y, soldier->position.z, soldier->health, soldier->lastTick);
					} else {
						std::printf("  %-8s %s %s", p.name.c_str(), p.team == 1 ? "PAC" : "EU ", p.alive ? "alive" : "dead");
					}
					// The scoreboard's columns.
					std::printf(" score %d kills %d deaths %d%s%s\n", p.score, p.kills, p.deaths,
						p.squad ? (" squad " + std::to_string(p.squad) + (p.squadLeader ? " (leader)" : "")).c_str() : "",
						p.commander ? " commander" : "");
					if (options.verbose) {
						// What is drawn of him: his soldier ghost's object here,
						// whether it is posed (animated) or a body, his kit's.
						const auto body = p.soldierGhost ? ghostObjects.find(p.soldierGhost) : ghostObjects.end();
						const world::Object* o = body != ghostObjects.end() ? objects.find(body->second) : nullptr;
						const auto kit = p.kitGhost ? ghostObjects.find(p.kitGhost) : ghostObjects.end();
						std::printf("    %s ghost %u%s%s, vehicle ghost %u, kit ghost %u%s: %s%s%s%s\n", p.alive ? "alive" : "dead",
							p.soldierGhost, soldier ? "" : " (not held)", soldier && !soldier->hasPosition ? " (not placed)" : "",
							p.vehicleGhost, p.kitGhost, p.kitGhost && kit == ghostObjects.end() ? " (no object)" : "",
							o && o->objectTemplate() ? o->objectTemplate()->name().c_str() : "no object",
							o && o->hidden() ? " hidden" : "", o && round.isRemoteSoldier(o->id()) ? " posed" : "",
							soldier && soldier->ragdoll ? " ragdoll" : "");
					}
				}
				const host::SoldierPrediction::Stats& st = prediction.stats();
				std::printf("  prediction: %u moves stepped, %u replayed, %u records (%u for moves not remembered), "
							"correction mean %.4f m, max %.4f m, %u over 1 cm; %u of %u records with a mode-3 state\n",
					st.steps, st.replayed, st.records, st.unknownMoves, st.records ? st.sumCorrection / st.records : 0.0,
					st.maxCorrection, st.corrections, world.controlStates(), world.controlRecords());
				const host::VehiclePrediction::Stats& vt = carPrediction.stats();
				if (vt.steps || vt.records) {
					std::printf("  vehicle prediction%s: %u moves stepped, %u replayed, %u records (%u for moves not remembered), "
								"correction mean %.4f m, max %.4f m, %u over 1 cm\n",
						carPrediction.active() ? " (driving)" : "", vt.steps, vt.replayed, vt.records, vt.unknownMoves,
						vt.records ? vt.sumCorrection / vt.records : 0.0, vt.maxCorrection, vt.corrections);
				}
			}
			for (const auto& player : round.playerList()) {
				const auto fired = round.playerRounds(player.id, false, false);
				const auto hit = round.playerRounds(player.id, true, false);
				const std::string seated = player.vehicle && round.isTitan(player.vehicle)
					? " (Titan gun " + std::to_string(player.seat + 1) + ")"
					: player.vehicle ? " (seat " + std::to_string(player.seat + 1) + ")" : "";
				std::printf("  %-8s %s %-6s at %.2f/%.2f/%.2f kills %d deaths %d, %d rounds fired, %d hit%s%s%s\n",
					player.name.c_str(), player.team == 1 ? "PAC" : "EU ", player.alive ? "alive" : "dead", player.position.x,
					player.position.y, player.position.z, player.kills, player.deaths,
					fired.empty() ? 0 : fired[0].count, hit.empty() ? 0 : hit[0].count, player.ai ? "  " : "",
					player.ai ? bots.behaviour(player.id).c_str() : "", seated.c_str());
				if (std::getenv("BF2142_BOT_STATS") && player.alive && !player.vehicle) {
					// The weapons' magazines (in hand marked *): the bots' reloads.
					std::string list;
					for (const auto& ammo : round.weaponAmmo(player.id)) {
						if (ammo.magSize > 0) {
							const bool held = std::any_of(player.carried.begin(), player.carried.end(), [&](const auto& c) {
								return c.first == player.inHandSlot && c.second == ammo.weapon;
							});
							list += " " + ammo.weapon + (held ? "*" : "") + " " + std::to_string(ammo.inMag) + "/"
								+ std::to_string(ammo.rounds);
						}
					}
					std::printf("    magazines:%s\n", list.c_str());
				}
			}
			if (session.nextMap || (!options.view && options.screenshot.empty() && options.keys.empty())) {
				return 0;
			}
		}
#if BF2142_HAS_RENDERER
		render::LevelSources sources {files, templates, objects, geometries, heightmaps,
			terrainData ? &*terrainData : nullptr, lights, sky, water,
			"Levels/" + options.level + "/", options.animation};
		sources.hudXScale = hudXScale;
		sources.hudfixMarkers = hudfixMarkers;
		// The console window (RendDX9 0x1002ba20): the last 20 of MainConsole's lines (slot 0x20) in
		// Fonts/BF1942.font at x 2, a line every height + 1 from y 2, over an OverlayTexture of
		// Menu/Console/white the screen's width and lines x (height + 1) + 4 high at alpha 0.8 (0x10028a20).
		// PortedFontShader's Text: colour = glyph x the font's colour, the Font.Ported default 0xff000000
		// (0x10180c90), alpha = the glyph's brightness: black writing, i.e. the frame x (1 - glyph).
		// Laid out in the window's pixels as an 800 x 600 screen, the HUD pass's x squeeze undone.
		sources.console = [&consoleWindow, &files, &sources, font = std::optional<nametags::TagFont>()](
							  std::vector<hud::HudQuad>& quads) mutable {
			if (!consoleWindow.open()) {
				return;
			}
			if (!font) {
				font.emplace();
				std::vector<uint8_t> data;
				if (!files.readFile("Fonts/BF1942.font", data) || !font->parse(std::string(data.begin(), data.end()))) {
					std::fprintf(stderr, "console: Fonts/BF1942.font not loaded\n");
				}
			}
			const std::vector<std::string> lines = consoleWindow.lines(20);
			const float step = static_cast<float>(font->height + 1);
			const size_t first = quads.size();
			hud::HudQuad band {};
			band.texture = "Menu/Console/white.dds";
			band.x0 = 0, band.y0 = 0, band.x1 = 800;
			band.y1 = static_cast<float>(lines.size()) * step + 4;
			band.u1 = band.v1 = 1;
			band.color[0] = band.color[1] = band.color[2] = 1;
			band.color[3] = 0.8f;
			quads.push_back(band);
			const float white[4] = {1, 1, 1, 1};
			for (size_t i = 0; i < lines.size(); ++i) {
				const size_t from = quads.size();
				font->write(lines[i], 2, step * static_cast<float>(i) + 2, white, quads);
				for (size_t q = from; q < quads.size(); ++q) {
					quads[q].blend[0] = 1; // ZERO
					quads[q].blend[1] = 4; // INVSRCCOLOR
				}
			}
			const float squeeze = sources.hudXScale; // changes with the window under enhanced.hudWidescreen
			for (size_t q = first; q < quads.size(); ++q) {
				quads[q].x0 = 400 + (quads[q].x0 - 400) / squeeze;
				quads[q].x1 = 400 + (quads[q].x1 - 400) / squeeze;
			}
		};
		sources.animationFor = [&round](uint32_t object) { return round.animationFor(object); };
		sources.animationDurationFor = [&round](uint32_t object) { return round.animationDurationFor(object); };
		// The loading screen stays up while the renderer builds the level
		// (its last tenth), then the level's renderer takes the window.
		sources.buildProgress = [&](float done) {
			if (!loadingScreen) {
				return;
			}
			loadingStep(0.9f + 0.1f * done, 1);
			if (done >= 1) {
				// Not for a game we host: its clients would wait on our click (onTicks stops).
				if (startedGame && !session.client && !session.hosted && !g_demo && options.screenshot.empty() &&
					options.simulate == 0) {
					loadingBindings.setLevelLoaded(); // 0x004cbea0: the movie now offers JOIN GAME
					joinPending = true;
				} else {
					menuMusic(session.menuMusic, false, sounds, files); // no JOIN GAME wait: the screen goes now
				}
				loadingScreen.reset();
			}
		};
		sources.effects = &round.effects();
		sources.rain = &rain;
		sources.renderer = &rendererSettings;
		sources.post = &postSettings;
		sources.shadows = &shadowSettings;
		// RendDX9's halo ray (0x100c4ad6): the scene ray, glass blocking (its
		// filter 0x101d53e0 passes no see-through face, unlike the AI's).
		sources.glowVisible = [&round](const render::Vec3f& eye, const render::Vec3f& light, uint32_t owner) {
			const world::Object* cameraObject = round.playerVehicle() ? round.playerVehicle() : round.player();
			return round.lineOfSight({eye.x, eye.y, eye.z}, {light.x, light.y, light.z}, owner,
				cameraObject ? cameraObject->id() : 0);
		};
		sources.enhanced = &enhancedSettings;
		std::unordered_map<uint32_t, std::array<float, 3>> drawnPositions; // filled by syncObjects, read by the tags
		sources.drawnPositions = &drawnPositions;
		sources.hemi = &hemiSettings;
		sources.particles = &particleSettings;
		sources.overgrowth = &overgrowthSettings;
		// The decals' surfaces: the hit object's collision faces.
		sources.collisionFaces = [&round](uint32_t object, uint32_t owner, int part, const effects::Vec3& center,
									 float radius, std::vector<std::array<effects::Vec3, 3>>& faces) {
			const physics::CollisionWorld* mesh =
				part >= 0 ? round.partCollision(object, part) : round.projectileCollision(object);
			if (!mesh) {
				return;
			}
			mesh->forEachFaceNear(center, radius,
				[&](const physics::Vec3& a, const physics::Vec3& b, const physics::Vec3& c, uint32_t, uint32_t by) {
					if (owner == 0 || by == owner) {
						faces.push_back({a, b, c});
					}
				});
		};
		sources.collisionPartFrame = [&round](uint32_t object, int part, effects::Mat3& rotation, effects::Vec3& position) {
			return round.collisionPartFrame(object, part, rotation, position);
		};
		sources.wind = &windSettings;
		sources.quality = &qualitySettings;
		// GSViewDistance (GameLogic.maximumLevelViewDistance, 0x004cc870):
		// where the objects' distance fade cuts (render/DistanceFade.h).
		sources.viewDistance = [&botSettings] { return botSettings.levelViewDistance; };
		sources.impactView = [&round](const render::Vec3f& position, float farDistance) {
			round.setImpactView({position.x, position.y, position.z}, farDistance);
		};
		// The seat camera's static interior sun (PlayerCamera::insideSun).
		sources.insideSun = [&shownCamera](render::InsideSun& sun) {
			PlayerCamera::InsideSun inside;
			if (!shownCamera().insideSun(inside)) {
				return false;
			}
			sun.dynamicLights = inside.dynamicLights;
			sun.direction = inside.direction;
			sun.color = inside.color;
			sun.ambient = inside.ambient;
			return true;
		};
		// The commander's overhead view (the map node's rectangle as drawn).
		if (const world::ObjectTemplate* camera = templates.find("MultiPlayerOverheadCamera")) {
			const auto value = [camera](const char* name, float fallback) {
				const auto it = camera->settings().find(name);
				return it != camera->settings().end() ? static_cast<float>(std::atof(it->second.c_str())) : fallback;
			};
			g_overheadFov = value("fOV", g_overheadFov);
			g_overheadHeight = value("height", g_overheadHeight);
			g_overheadCamera.speed = value("speed", g_overheadCamera.speed);
		}
		sources.titanObject = [&round](int team) { return round.titanOf(team); };
		sources.cameraInTitan = [&round](const render::Vec3f& camera) {
			return round.cameraTitan({camera.x, camera.y, camera.z}) != 0;
		};
		sources.overheadView = [&hudManager](render::OverheadView& view) {
			if (!hudManager.overheadRect(view.rect)) {
				return false;
			}
			view.x = hudManager.overheadX();
			view.z = hudManager.overheadZ();
			view.fovY = g_overheadFov;
			view.height = g_overheadHeight;
			return true;
		};
		// Cloaked soldiers and their held weapon/kit (GameWorld hides them)
		// drawn as active camouflage.
		sources.cloaked = [&round](uint32_t object) {
			return round.isCloakedObject(object);
		};
		// What the post-production follows: the vehicle's EMP, a Titan's core
		// exploding, and a zoomed vehicle weapon's camera effect
		// (weaponHud.enablePostProcessingOnGuiIndex naming the HUD shown).
		sources.postEffects = [&round, &shownCamera, &enhancedSettings, cores = std::vector<uint32_t> {}](render::PostEffects& effects) mutable {
			game::GameWorld::PlayerInfo me;
			const int shown = g_follow.active ? g_follow.player : round.localPlayer(); // a followed player's own (enhanced.followFirstPerson)
			// The soldier's own EMP on foot, and a tinnitus from an explosion near.
			if (round.playerInfo(shown, me) && me.alive && !me.vehicle) {
				effects.soldierEmpLevel = me.empLevel;
			}
			effects.tinnitusSeconds = round.takeTinnitus();
			// Through a guided round's camera (useProjectileCamera): the
			// TVEffect pass (RendDX9 0x10048f80, PostProduction's "TVEffect"),
			// which retail never runs: only with enhanced.tvEffect.
			host::roundCameraEffects(round, shown, effects,
				enhancedSettings.enabled && enhancedSettings.tvEffect);
			effects.viewTinted = shownCamera().viewColor(effects.viewTint, effects.viewSaturation);
			if (round.playerInfo(shown, me) && me.alive && me.vehicle) {
				effects.vehicleEmpLevel = round.empLevel(me.vehicle);
				const auto seats = round.vehicleSeats(me.vehicle);
				const world::ObjectTemplate* gun = me.seat >= 0 && static_cast<size_t>(me.seat) < seats.size()
					? round.templates().find(seats[static_cast<size_t>(me.seat)].weapon)
					: nullptr;
				// The seat's or its guns' enablePostProcessingOnGuiIndex naming
				// the gui index shown (HudMenusVehicles.h seatPostProcessing).
				if (shownCamera().insideView()) {
					effects.cameraEffect =
						dice::hfe::menu::seatPostProcessing(controlledTemplate(round, me), gun, g_guiSecondWeapon, g_guiIndex);
				}
			}
			for (const auto& titan : round.titans()) {
				const bool seen = std::find(cores.begin(), cores.end(), titan.object) != cores.end();
				if (titan.coreExplosion && !seen) {
					cores.push_back(titan.object);
					effects.titanExplosion = true;
				} else if (!titan.coreExplosion && seen) {
					cores.erase(std::find(cores.begin(), cores.end(), titan.object));
				}
			}
		};
		sources.objectEffects = &objectEffects;
		std::vector<client::RoundVisuals::Mesh> roundMeshes;
		std::vector<game::GameWorld::PlacedMesh> armorMeshes;
		sources.placedTemplates = [&](std::vector<render::LevelSources::PlacedTemplate>& out) {
			roundMeshes.clear();
			game::GameWorld::ProjectileCamera view;
			const bool fromRound = round.projectileCamera(round.localPlayer(), view);
			roundVisuals.meshes(round.projectiles(), roundMeshes, fromRound ? view.serial : 0);
			for (const client::RoundVisuals::Mesh& mesh : roundMeshes) {
				out.push_back({mesh.objectTemplate, mesh.position, mesh.rotation, mesh.serial, mesh.geometryIndex});
			}
			armorMeshes.clear();
			round.armorEffectMeshes(armorMeshes); // the armour effects' own meshes (the IFV cells' glow)
			for (const game::GameWorld::PlacedMesh& mesh : armorMeshes) {
				out.push_back({mesh.objectTemplate, mesh.position, mesh.rotation});
			}
		};
		nametags::Nametags nametags(files);
		// The vehicles' render LODs for their tags' height (0x100c7000 at the
		// LOD 0x100c3390 picks; read once a template).
		std::map<std::string, nametags::MeshLods> tagLods;
		nametags.setMeshLods([&tagLods, &geometries, &files, &rendererSettings, &qualitySettings](const world::ObjectTemplate& t) {
			auto known = tagLods.find(t.name());
			if (known == tagLods.end()) {
				nametags::MeshLods lods;
				const geom::GeometryTemplate* geometry = geometries.find(t.geometry());
				std::vector<uint8_t> data;
				if (geometry && files.readFile(geometry->path, data)) {
					if (const std::optional<geom::MeshFile> mesh = geom::parseMesh(data, geometry->kind)) {
						const scene::RendererSettings& r = rendererSettings;
						const float scale = geometry->kind == geom::MeshKind::Skinned ? r.skinnedMeshLodDistanceScale
							: geometry->kind == geom::MeshKind::Bundled            ? r.bundleMeshLodDistanceScale
																				   : r.staticMeshLodDistanceScale;
						lods = nametags::meshLods(*mesh, geometry->lodDistances, scale * qualitySettings.geometryLodFactor());
					}
				}
				known = tagLods.emplace(t.name(), std::move(lods)).first;
			}
			return &known->second;
		});
		nametags.setIcons(&g_tagIcons);
		nametags.setFog(lights.fogStartEndAndBase); // the enemies' fog fade (0x100f09b0)
		nametags.setWorld(g_remoteHud); // a joined game's: the server's players and requests
		nametags.setDrawnPositions(&drawnPositions);
		g_nametags = &nametags;
		g_mapPointSpots.clear();
		g_mapCalls.clear(); // a new map node's list (0x00784cf0)
		g_reviveCalls.clear();
		g_mapCallsHeard.clear();
		g_mapRadioFlashes.clear();
		g_mapCallsTime = -1;
		struct TagsReset {
			~TagsReset() { g_nametags = nullptr; }
		} tagsReset;
		// The lock-on weapons' markers (Bf2ObjectMarkerNode, 0x007e6520):
		// the enemy objects carrying a target object of the marker's type
		// (HeatObject TTHeat on the aircraft, LaserTarget_vehicle TTLaser,
		// Beacon TTBeacon; -1 any of them) in front of the camera, inside the
		// marker's rectangle and within reach, nearest first. Their state is 0
		// (a candidate), or the local weapon's lock on it
		// (GameWorld::weaponLock: locking 1, locked 2); the reach is the
		// weapon's target.maxDistance when it has one.
		// A template's target objects' types (bit i: TT index i; a tree may
		// carry several, as us_ag's MagneticObject and HeatObject).
		std::map<const world::ObjectTemplate*, unsigned> targetTypes;
		std::function<unsigned(const world::ObjectTemplate*, int)> targetTypesOf = [&](const world::ObjectTemplate* t, int depth) {
			if (!t || depth > 6) {
				return 0u;
			}
			const auto known = targetTypes.find(t);
			if (known != targetTypes.end()) {
				return known->second;
			}
			unsigned types = 0;
			const auto own = t->settings().find("targetType");
			if (own != t->settings().end()) {
				const int type = dice::hfe::menu::targetTypeIndex(own->second);
				types |= type >= 0 ? 1u << type : 0u;
			}
			for (const world::ChildTemplate& child : t->children()) {
				types |= targetTypesOf(round.templates().find(child.name), depth + 1);
			}
			targetTypes[t] = types;
			return types;
		};
		hudManager.setMarkerSource([&](const hud::HudManager::MarkerQuery& query) {
			std::vector<hud::HudManager::MarkerTarget> targets;
			const int team = round.playerTeam();
			const game::GameWorld::WeaponLockInfo lock = round.weaponLock(round.localPlayer());
			const float kReach = lock.maxDistance > 0 ? lock.maxDistance : 600;
			for (const auto& object : round.objects().objects()) {
				if (!object || object->destroyed() || object->hidden() || object->team() == 0 || object->team() == team) {
					continue;
				}
				const unsigned types = targetTypesOf(object->objectTemplate(), 0);
				if (!types || (query.lockOnType >= 0 && !(types >> query.lockOnType & 1u))) {
					continue;
				}
				const auto& at = object->position();
				const float dx = at.x - tagView.position[0], dy = at.y - tagView.position[1], dz = at.z - tagView.position[2];
				const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
				float x = 0, y = 0;
				if (distance > kReach || !nametags::Nametags::project(tagView, {at.x, at.y, at.z}, x, y, false, 0)) {
					continue;
				}
				if (x < query.x0 || x > query.x1 || y < query.y0 || y > query.y1) {
					continue;
				}
				targets.push_back({x, y, object->id() == lock.target ? lock.state : 0, distance});
			}
			std::sort(targets.begin(), targets.end(), [](const auto& a, const auto& b) { return a.distance < b.distance; });
			return targets;
		});
		int previousFieldUnlockCredits = 0;
		game::UnlockMasks lastOwnedMasks {}, lastFieldMasks {};
		std::vector<std::string> remoteOwned, remoteFieldItems;
		sources.overlay = [&](float seconds) {
			// Leaving the spawn screen closes the customise screen (HudManager's menu hide calls 0x00798070, e.g. 0x00754df4);
			// CustomInfoShow otherwise keeps the minimap's MapItems node hidden (HudElementsMap.con: AND CustomInfoShow 0).
			if (hudManager.number("SpawnShow") == 0) {
				if (kitMenu.customOpen()) kitMenu.closeCustomInterface();
				if (hudManager.number("UnlocksShow") != 0) kitMenu.closeFieldUpgrades();
			}
			game::GameWorld::PlayerInfo kitPlayer;
			const bool hasKitPlayer = hudPlayer(hudLocal(), kitPlayer);
			if (session.client) {
				const auto& remote = session.client->world();
				if (lastOwnedMasks != remote.ownedUnlockMasks()) {
					lastOwnedMasks = remote.ownedUnlockMasks();
					remoteOwned = game::kitUnlockNames(templates, gameLogic, lastOwnedMasks);
				}
				if (lastFieldMasks != remote.fieldUnlockMasks()) {
					lastFieldMasks = remote.fieldUnlockMasks();
					remoteFieldItems = game::kitUnlockNames(templates, gameLogic, lastFieldMasks);
				}
				kitMenu.setUnlocked(remoteOwned, false);
				kitMenu.setFieldUpgrades(kitPlayer.fieldUnlockCredits, remoteFieldItems);
			} else {
				kitMenu.setUnlocked(round.ownedKitUnlockItems(round.localPlayer()), true);
				kitMenu.setFieldUpgrades(kitPlayer.fieldUnlockCredits, round.fieldUnlockItems(round.localPlayer()));
			}
			if (kitPlayer.fieldUnlockCredits > previousFieldUnlockCredits) {
				chat.addPersonal(localization.text("HUD_TEXT_FIELDUPGRADE"));
				sounds.playSound("fieldunlock");
			}
			previousFieldUnlockCredits = kitPlayer.fieldUnlockCredits;
			kitMenu.setKit(localKit);
			kitMenu.skipUnchanged = enhancedSettings.enabled;
			kitMenu.setAlive(hasKitPlayer && kitPlayer.alive);
			kitMenu.update(hasKitPlayer ? kitPlayer.team : round.playerTeam());
			kitMenu.commit();
			trackKills();
			chat.update(seconds);
			mapVote.setMaps([&] {
				std::vector<std::string> names;
				if (session.client) {
					for (const auto& map : session.client->world().mapList()) {
						names.push_back(map.name);
					}
				} else {
					for (const auto& map : session.playlist) {
						names.push_back(map.level);
					}
					if (names.empty()) {
						names.push_back(options.level);
					}
				}
				return names;
			}());
			mapVote.update();
			{
				std::vector<dice::hfe::menu::VoipSpeaker> talking;
				bool sending = false, commanding = false;
				if (session.client && session.voice) {
					sending = session.voice->sendingVoice();
					for (const net::RemotePlayer& p : session.client->world().playerList()) {
						if (!p.local && session.voice->client().talking(p.id)) {
							talking.push_back({p.name, p.commander, p.squad});
						}
						commanding = commanding || (p.local && p.commander);
					}
				}
				dice::hfe::menu::updateVoipList(hudManager, talking, sending, commanding);
			}
			// A joined game's scoreboard has the players' voice boxes.
			g_scoreboardVoice = nullptr;
			g_mapVoiceTalking = nullptr;
			squadMenu.voiceState = nullptr;
			if (session.client && session.voice) {
				g_mapVoiceTalking = [&session](int id) {
					return session.voice->client().talking(id) && !session.voice->client().muted(id);
				};
				squadMenu.voiceState = [&session, &squadMenu](int id) {
					game::GameWorld::PlayerInfo info;
					if (!squadMenu.playerInfoFor(id, info) || info.ai) {
						return -1; // a bot has no voice
					}
					return session.voice->client().muted(id) ? 2 : session.voice->client().talking(id) ? 1 : 0;
				};
				g_scoreboardVoice = [&session](int id) -> std::string {
					const bool muted = session.voice->client().muted(id);
					const bool talking = session.voice->client().talking(id);
					return muted ? "Ingame/Scoreboard/Icons/checkbox_voipMute.tga"
						: talking ? "Ingame/Scoreboard/Icons/checkbox_voipTalk.tga"
								  : "Ingame/Scoreboard/Icons/checkbox_voipInactive.tga";
				};
			}
			localHud.scoreOf = scoreOf;
			localHud.skillScoreOf = skillScoreOf;
			// enhanced.followFirstPerson: in a followed player's first person
			// the HUD is his (HudWorld::viewedPlayer) for this update, with his
			// camera's zoom and mode.
			host::HudWorld& hudShown = session.client && remoteHud ? static_cast<host::HudWorld&>(*remoteHud) : localHud;
			// Shown with J (g_followHud), or the director's whole HUD (H) in his shot.
			const bool followHudShown = g_follow.active && (g_followHud || (director && g_directorHud));
			hudShown.viewedPlayer = followHudShown ? g_follow.player : -1;
			struct Unview {
				host::HudWorld& world;
				~Unview() { world.viewedPlayer = -1; }
			} unview {hudShown};
			PlayerCamera& hudCamera = followHudShown ? followCamera : playerCamera;
			g_weaponZoomed = hudCamera.zoomLevel() > 0; // the firearm's slot 300 (its zoom)
			// The seat camera's mode; a third-person choice not yet given to
			// the seat's camera (it starts in Chase, PlayerCamera.h) is Chase.
			g_cameraMode = static_cast<int>(hudCamera.mode());
			if (!hudCamera.firstPerson && hudCamera.mode() == game::camera::Mode::Inside) {
				g_cameraMode = static_cast<int>(game::camera::Mode::Chase);
			}
			float gunHeading = 0;
			const std::optional<float> mapHeading = hudCamera.seatMapHeading(gunHeading)
				? std::optional<float>(gunHeading) : std::nullopt;
			// Loss of command also arrives through votes, team changes or
			// disconnects, without a resignation notification. Close the
			// privileged screen as soon as the authoritative role changes.
			if (commanderScreen) {
				game::GameWorld::PlayerInfo me;
				if (!hudPlayer(hudLocal(), me) || !me.commander) closeCommander();
			}
			const auto& eye = tagView.position;
			// The frame's camera inside a Titan (RendDX9 +0x895, set as each scene
			// begins in 0x1002cef0; Renderer slot 0x30, 0x10030880): the commander
			// screen's overhead picture leaves the camera the player's.
			const uint32_t insideTitan = tagViewSeen ? round.cameraTitan({eye[0], eye[1], eye[2]}) : 0;
			const bool wasScanning = hudManager.satelliteSweepActive();
			updateHud(hudManager, hudWorld(), round, gameLogic, scoreboardHeld, commanderScreen, mapHeading, insideTitan,
				tagViewSeen && hudCamera.firstPerson ? &tagView : nullptr);
			const bool scanning = hudManager.satelliteSweepActive();
			if (scanning != wasScanning) {
				scanning ? sounds.playSound("HUD_Satellite_scan") : sounds.stopSound("HUD_Satellite_scan");
				if (g_inputTrace) {
					std::printf("hud-satellite %s t=%.2f\n", scanning ? "start" : "end", round.roundTime());
				}
			}
			// The minimap's combat-area layer and framing (HudCombatArea.h):
			// the areas that apply to the local player's team and the
			// category of what he controls (0 on foot).
			{
				game::GameWorld::PlayerInfo me;
				int category = 0;
				const bool known = hudWorld().playerInfo(hudWorld().localPlayer(), me);
				if (known && me.alive && me.vehicle) {
					if (const world::ObjectTemplate* controlled = controlledTemplate(round, me)) {
						category = game::GameWorld::vehicleCategory(*controlled);
					}
				}
				combatAreaLayer.update(files, combatAreas, known ? me.team : 0, category, hudManager);
			}
			{
				const world::Object* vehicle = round.playerVehicle();
				warningHud.update(hudManager, vehicle ? vehicle->objectTemplate() : nullptr,
					dice::hfe::menu::WarningHud::seekersOn(round, vehicle));
				// The help pop-ups: the vehicle or the weapon taken, low
				// armour, the objects with closeTo help within reach (looked
				// for twice a second).
				dice::hfe::menu::HelpPopups::Context help;
				help.vehicle = vehicle ? vehicle->objectTemplate() : nullptr;
				help.vehicleHitPoints = vehicle ? round.hitPoints(vehicle->id()) : 0;
				if (vehicle) {
					const float most = static_cast<float>(
						dice::hfe::menu::hudNumber(vehicle->objectTemplate(), "armor.maxHitPoints", 0));
					help.vehicleShare = most > 0 ? help.vehicleHitPoints / most : 1;
				}
				if (const world::Object* held = round.objects().find(round.playerWeaponObject())) {
					help.weapon = held->objectTemplate();
				}
				// The help manager's state (0x00649d80 / 0x00646cb0).
				{
					game::GameWorld::PlayerInfo self;
					const bool known = hudPlayer(hudLocal(), self);
					help.playing = known;
					help.alive = known && self.alive;
					help.manDown = known && self.manDown;
					help.inVehicle = vehicle != nullptr;
					help.onFoot = help.alive && !vehicle;
					help.spawnScreen = known && dice::main::deploymentScreenShown(self.alive, g_deploymentOpen, g_spawnScreenHidden);
					help.commanderScreen = commanderScreen;
					help.menuOpen = scoreboardHeld || commanderScreen || g_mapMenu != 0;
					help.squad = known ? self.squad : 0;
					help.squadLeader = known && self.squadLeader;
					help.roundTime = round.roundTime();
					help.zoomed = hudCamera.zoomed();
					// The menu state (0x007b8b80: the spawn screen's members half
					// 0x12 for a squad leader, 0x13 for the rest; the kits 1).
					// The commander screen is 0x10, its artillery's and orbital
					// strike's placement 0x17 and 0x22 (toggleArtilleryState →
					// slot 0x360, 0x007d73a0; toggleOrbitalStrikeState → slot
					// 0x340, 0x007d77a0).
					const int commanderState = armedTool == Ability::Artillery ? 0x17
						: armedTool == Ability::OrbitalStrike                 ? 0x22
																			  : 0x10;
					help.menuState = help.spawnScreen ? (membersShown ? (help.squadLeader ? 0x12 : 0x13) : 1)
						: commanderScreen              ? commanderState
						: help.menuOpen                ? -1
													   : 0;
					// The parachute's (case 0x0d): the controlled object as a
					// soldier (0x0074e8c0: the player's slot 0xb4 as 0xc4d7)
					// falling (its slot 0x78, +0x328: under -10 m/s).
					help.parachute = known && round.soldierFalling(round.localPlayer());
					help.commander = known && self.commander;
					// The game's reach tests (cases 0x43, 0x47).
					help.ladderNear = help.onFoot && round.ladderInReach(round.localPlayer(), 3);
					help.vehicleNear = help.onFoot && round.vehicleInReach(round.localPlayer());
					// The controlled object's standardHelpEnabled (0x00648872 /
					// 0x00648948): the seat's or vehicle's, on foot the soldier's.
					{
						const world::ObjectTemplate* controlled = nullptr;
						if (known && self.vehicle) {
							controlled = controlledTemplate(round, self);
						} else if (const world::Object* soldier = round.player()) {
							controlled = soldier->objectTemplate();
						}
						help.standardHelp = dice::hfe::menu::standardHelpEnabled(controlled);
					}
					// Event-only messages the HUD lets through (slot 0x128,
					// 0x00751540): 0x33 captureFlag as the player comes into a
					// control point's area outside Titan mode (0x0044b560 on the
					// capture state). Commander application is raised by its
					// command above, rather than by a role transition.
					static bool wasInArea = false;
					bool inArea = false;
					if (help.alive && options.gameMode.find("ti") == std::string::npos) {
						// The control points as the HUD has them (a joined game's
						// are the server's ghosts).
						for (const auto& cp : hudWorld().controlPointList()) {
							const float dx = cp.position.x - self.position.x, dz = cp.position.z - self.position.z;
							inArea = inArea || dx * dx + dz * dz <= cp.radius * cp.radius;
						}
					}
					if (inArea && !wasInArea) {
						helpPopups.enableTutorial(0x33);
					}
					wasInArea = inArea;
					// A weapon key whose weapon the squad is too small for
					// (0x004d2a50 at 0x004d2ea9: slot 0x188,
					// minimumSquadSizeForSelection) lets through 0x52
					// Squadleader_inventory_selectunlock (shown to a squad
					// leader, case 22).
					// A squad leader's item for one who leads no squad
					// (mayUseWeapon, 0x005921e0) is refused with nothing shown.
					// enhanced.squadItemHints (not retail): either refusal says
					// why on the help line, each time, instead.
					const int sizeKey = round.takeSquadSizeRefused(round.localPlayer());
					const int leaderKey = round.takeSquadLeaderRefused(round.localPlayer());
					if (enhancedSettings.enabled && enhancedSettings.squadItemHints && (sizeKey > 0 || leaderKey > 0)) {
						const int key = sizeKey > 0 ? sizeKey : leaderKey;
						const world::ObjectTemplate* item = nullptr;
						for (const auto& [slot, name] : self.carried) {
							item = slot == key ? round.templates().find(name) : item;
						}
						if (item) {
							// Too small and no leader either: the leadership is
							// what's missing first.
							const bool leaderOnly = leaderKey > 0 || round.squadLeaderOnly(round.localPlayer(), *item);
							const auto [members, needed] = round.squadSizeFor(round.localPlayer(), *item);
							helpPopups.showText(hudManager,
								dice::hfe::menu::squadItemRefusal(leaderOnly, self.squad != 0, members, needed, localizeWithKeys),
								dice::hfe::menu::kSquadItemHintSeconds);
						}
					} else if (sizeKey > 0) {
						helpPopups.enableTutorial(0x52);
					}
					// The commander HUD's asset updates (0x007aa9b0 each frame):
					// a damaged asset (its armour share below 1, above 0) lets
					// through 0x36 uavDamaged (0x007aa780), 0x37 radarDamaged
					// (0x007aa6e0), 0x38 artilleryDamaged (0x007aa500), 0x39
					// bombardmentDamaged (0x007a9500), unless the player leads
					// a squad of a team without a commander (0x007a9240).
					if (known && (help.commander || !help.squadLeader || hudWorld().commander(self.team) >= 0)) {
						static const std::pair<Ability, int> kDamaged[] = {{Ability::Uav, 0x36},
							{Ability::Satellite, 0x37}, {Ability::Artillery, 0x38}, {Ability::OrbitalStrike, 0x39}};
						for (const auto& [ability, index] : kDamaged) {
							const auto state = round.abilityState(self.team, ability);
							if (state.available && state.armor > 0 && state.armor < 1) {
								helpPopups.enableTutorial(index);
							}
						}
					}
					// The map's zoom step in the commander screen (0x0077e850):
					// 0x1e ZOOM_inOut is held again, 0x2a SATELLITEVIEW_moveKeys
					// let through once zoomed in.
					static int commanderZoomWas = -1;
					if (commanderScreen && hudManager.commanderMapZoom() != commanderZoomWas && commanderZoomWas >= 0) {
						helpPopups.disableTutorial(0x1e);
						if (hudManager.commanderMapZoom() > 0) {
							helpPopups.enableTutorial(0x2a);
						}
					}
					commanderZoomWas = commanderScreen ? hudManager.commanderMapZoom() : -1;
					std::set<int> squads;
					for (const auto& p : round.playerList()) {
						if (known && p.team == self.team && p.squad > 0) {
							squads.insert(p.squad);
						}
					}
					help.teamSquads = static_cast<int>(squads.size());
					help.playTime = session.menuBindings && session.menuBindings->soldierStats()
						? static_cast<float>(session.menuBindings->soldierStats()->timePlayed)
						: 0;
					// The kit's weapons' magazines (case 0x3b): the one in hand.
					if (const game::FireArm* gun = round.playerWeapon(); gun && help.weapon && gun->settings().magSize > 0) {
						help.ammo.push_back({help.weapon, static_cast<float>(gun->roundsInMag()) / static_cast<float>(gun->settings().magSize)});
					}
				}
				static float nearbyCheck = 0;
				static std::vector<uint32_t> helpful;
				nearbyCheck -= seconds;
				const world::Object* me = round.player();
				if (nearbyCheck <= 0 && me) {
					nearbyCheck = 0.5f;
					helpful.clear();
					for (const auto& object : round.objects().objects()) {
						if (object && object->objectTemplate()
							&& object->objectTemplate()->settings().count("helpHud.closeToDistance")) {
							helpful.push_back(object->id());
						}
					}
				}

				for (const uint32_t id : me ? helpful : std::vector<uint32_t> {}) {
					if (const world::Object* object = round.objects().find(id)) {
						const float dx = object->position().x - me->position().x, dz = object->position().z - me->position().z;
						const int side = object->team() == 0 ? 0 : object->team() == round.playerTeam() ? 1 : 2;
						help.nearby.push_back({object->objectTemplate(), std::sqrt(dx * dx + dz * dz), side});
					}
				}
				helpPopups.update(hudManager, help, seconds);
				if (!help.spawnScreen) helpPopups.tutorial(hudManager, help, seconds);
				if (followHudShown) {
					hudManager.set("IngameHelpShow", 0); // (a followed player's HUD: the local help is no one's)
				}
				dogTags.tick(hudManager, seconds);
				importantMessage.tick(hudManager, seconds);
				// The lock tones (GameWorld::takeLockTones, 0x00657ce0).
				for (const auto& tone : round.takeLockTones()) {
					tone.play ? sounds.playSound(tone.sound) : sounds.stopSound(tone.sound);
				}
				// The close-to indications of the server's own player (the
				// local event manager's 2/0x3e and 2/0x3f, 0x0059a6c0): its
				// CloseToObject<type> variables (0x0079a0e0). A joined
				// client's come as PostRemote messages (below).
				if (!session.client) {
					for (const auto& e : round.takeCloseToEvents(round.localPlayer())) {
						dice::hfe::menu::closeToObject(hudManager, e.type, e.enter);
					}
					// The squad manager's messages to the server's own player
					// (0xff: its event manager, 0x004c7290).
					for (const auto& m : round.takeSquadMessages(round.localPlayer())) {
						commanderMessage(m.id, m.value);
						squadMenu.squadMessage(m.id, m.value);
					}
					// The team damage limits (sgl_setParam, scoringCommon.py's
					// setTeamDamagePointLimit) and the server's own player's
					// team damage events (0/0xb, TeamDamage.cpp).
					const auto limit = [&gameLogic](const char* name, float fallback) {
						const auto it = gameLogic.limits.find(name);
						return it != gameLogic.limits.end() ? static_cast<float>(it->second.asNumber()) : fallback;
					};
					round.setTeamDamageLimits(limit("teamDamageScoreLimit", 50), limit("teamVehicleDamageScoreLimit", 25));
					round.setReplenishLimits(limit("healScoreLimit", 100), limit("repairScoreLimit", 100), limit("giveAmmoScoreLimit", 100));
					for (const auto& e : round.takeTeamDamage(round.localPlayer())) {
						game::GameWorld::PlayerInfo victim;
						const bool up = round.playerInfo(e.victim, victim) && victim.alive && !victim.manDown;
						using Notice = game::GameWorld::TeamDamageNotice;
						switch (game::GameWorld::teamDamageNotice(e, round.localPlayer(), up)) {
						case Notice::SayFriendlyFire:
							sayRadio(14, game::GameWorld::kFriendlyFireVoice, e.attacker); // TCPlayer
							break;
						case Notice::VictimSaysFriendlyFire:
							round.radioMessage(e.victim, 14, game::GameWorld::kFriendlyFireVoice, round.localPlayer());
							break;
						case Notice::PlayerLine:
							chat.addPersonal(localization.text("HUD_HUD_TEAM_DAMAGE_PLAYER"));
							break;
						case Notice::VehicleLine:
							chat.addPersonal(localization.text("HUD_HUD_TEAM_DAMAGE_VEHICLE"));
							break;
						case Notice::None:
							break;
						}
					}
				}
				// AbilityHud (on the kits: S_Heal, S_Repair, S_Resupply): the
				// ability bar's (0x007c3af0 through the kit's AbilityHud
				// slots 0x3c / 0x40 / 0x44): in a vehicle while what the
				// player gave shows, on foot while the tool in hand treats;
				// and the treated player's (0x007a1c30, slots 0x48 / 0x4c /
				// 0x50). Retail keeps the two apart; one loop per name here.
				static std::set<std::string> supplySounds;
				std::set<std::string> wanted;
				game::GameWorld::PlayerInfo self;
				const world::Object* kit = round.playerInfo(round.localPlayer(), self) ? round.objects().find(self.kit) : nullptr;
				for (const int what : {g_abilityBar.out().sound, g_receivedSounds & 1 ? 0 : -1, g_receivedSounds & 2 ? 1 : -1,
						 g_receivedSounds & 4 ? 2 : -1}) {
					if (kit && what >= 0) {
						if (std::string name = dice::hfe::menu::abilitySound(*kit->objectTemplate(), what); !name.empty()) {
							wanted.insert(name);
						}
					}
				}
				for (const std::string& name : supplySounds) {
					if (!wanted.count(name)) {
						sounds.stopSound(name);
					}
				}
				for (const std::string& name : wanted) {
					if (!supplySounds.count(name)) {
						sounds.playSound(name);
					}
				}
				supplySounds = std::move(wanted);
			}
			squadMenu.update(hudLocal());
			updateKitAbilities(hudManager, round, gameLogic, templates);
			commanderMenu.allSquads = g_allSquads;
			commanderMenu.update(hudLocal());
			squadRequests.localPlayer = hudLocal();
			squadRequests.tick(seconds);
			questions.tick(seconds);
			{
				// 0x0079fe10: the commander's blinking request icon.
				game::GameWorld::PlayerInfo me;
				const host::HudWorld& shown = hudWorld();
				bool any = false;
				if (hudPlayer(hudLocal(), me) && me.commander) {
					any = !shown.squadRequests(me.team).empty();
					for (int squad = 1; squad < 10 && !any; ++squad) {
						any = shown.squadOrderState(me.team, squad) == 1;
					}
				}
				hudManager.set("ShowSquadLeaderRequestOrderIcon", requestIconBlink.update(any, seconds) ? 1.0f : 0.0f);
			}
			{
				// The commander's order to our squad as the leader's question
				// (2/0x1a: a joined game's message, a local round's order).
				game::GameWorld::PlayerInfo me;
				game::GameWorld::SquadOrder order;
				const bool leader = hudPlayer(hudLocal(), me) && me.squadLeader && me.squad > 0;
				if (orderPrompt.poll(joinedServer() != nullptr, leader, me.team, me.squad,
						leader && hudOrder(me.team, me.squad, order) ? order.serial : 0)) {
					if (orderPrompt.autoAccept) {
						// 0x00756b60 case 0x1a with +0x261: both lines, the answer yes.
						chat.addPersonal(localization.text("HUD_HUD_SQUAD_RECIEVED_NEW_ORDER_COMMANDER"));
						questions.onQuestion(questions.localize("HUD_HUD_SQUAD_RECIEVED_ACCEPT_REJECT"));
						autoAcceptOrder(false);
						orderPrompt.clear();
					} else {
						questions.ask(dice::hfe::menu::HudQuestions::CommanderOrder, 1,
							localization.text("HUD_HUD_SQUAD_RECIEVED_NEW_ORDER_COMMANDER"));
					}
				}
			}
			// The local round's offer of command to our player (offline the
			// game posts 2/0x23 itself, 0x004c5070).
			if (!joinedServer() && round.localPlayer() >= 0) {
				const int team = round.playerTeam();
				const int offered = round.commanderOffer(team) == round.localPlayer() ? round.localPlayer() : -1;
				if (offered >= 0 && localOfferAsked != offered) {
					askCommanderOffer(team);
				}
				localOfferAsked = offered;
			}
			{
				game::GameWorld::PlayerInfo me;
				const host::HudWorld& shown = hudWorld();
				const bool known = shown.playerInfo(shown.localPlayer(), me);
				dice::hfe::menu::updateSquadInfo(hudManager, known, me, commanderScreen,
					[&localization](const std::string& id) { return localization.text(id); });
			}
			{
				// The minimap's UAV (0x00788600): its time run out or its
				// asset gone, the local player hears "uav_offline" (game
				// slot 0x58).
				// Retail arms this only from its own team's 2/0x29 (0x005a2570)
				// and clears it silently (0x00753605): no myTeam() fallback, and
				// a team change or an unknown local player says nothing.
				physics::Vec3 uavAt;
				float uavRadius = 0;
				game::GameWorld::PlayerInfo me;
				const int team = hudPlayer(hudLocal(), me) && (me.team == 1 || me.team == 2) ? me.team : 0;
				const bool uavUp = team != 0 && round.uavArea(team, uavAt, uavRadius);
				if (uavWasUp && !uavUp && team == uavTeam) {
					round.hearRadio(round.localPlayer(), 1, "uav_offline");
				}
				uavWasUp = uavUp;
				uavTeam = team;
			}
			{
				// The squad's orders in the world (the order object
				// 0x005b8b20): a placed order (kind 4 move, 5 attack, 6 / 7
				// defend and repair, 8 / 9 attack) with no target object sets
				// the Bundle ordermarker_move / _attack / _defend (its
				// e_marker_* effects) on the ground at its point; the name tag
				// (0x100f4620) draws its icon. Replaced when the order changes,
				// gone with it.
				game::GameWorld::PlayerInfo me;
				const bool known = hudPlayer(hudLocal(), me) && me.squad > 0;
				// The squad's orders as the HUD has them (a joined game's: the
				// server's IssueSquadOrder).
				game::GameWorld::SquadOrder held[2];
				const game::GameWorld::SquadOrder* orders[2] = {
					known && hudWorld().squadOrder(me.team, me.squad, false, held[0]) ? &held[0] : nullptr,
					known && hudWorld().squadOrder(me.team, me.squad, true, held[1]) ? &held[1] : nullptr};
				for (size_t i = 0; i < 2; ++i) {
					OrderMarker want;
					const int kind = orders[i] ? static_cast<int>(orders[i]->type) : -1;
					if (kind >= 4 && kind <= 9 && !orders[i]->object) { // an order on an object has no ground marker (0x005b8b20)
						want.kind = kind;
						want.at = orders[i]->position;
					}
					OrderMarker& have = orderMarkers[i];
					if (have.kind == want.kind && have.at.x == want.at.x && have.at.z == want.at.z) {
						continue;
					}
					if (have.object) {
						round.objects().remove(have.object);
					}
					have = want;
					const char* name = want.kind == 4 ? "ordermarker_move"
						: want.kind == 6 || want.kind == 7 ? "ordermarker_defend"
						: want.kind >= 0                   ? "ordermarker_attack"
														   : nullptr;
					nametags.setOrderTag(static_cast<int>(i), false);
					if (world::ObjectTemplate* t = name ? templates.find(name) : nullptr) {
						// On the ground, the water or a static object under the
						// point, up by half its radius (GameWorld::orderMarkerHeight);
						// its tag by it (orderTagPoint).
						const float height = round.orderMarkerHeight(want.at, markerRadius(*t));
						if (world::Object* marker = round.objects().create(t, {want.at.x, height, want.at.z})) {
							have.object = marker->id();
						}
						const physics::Vec3 tag = game::GameWorld::orderTagPoint(want.at, height);
						nametags.setOrderTag(static_cast<int>(i), true, {want.at.x, want.at.y, want.at.z}, {tag.x, tag.y, tag.z});
					}
				}
			}
			{
				// ShowCommanderAcceptReject (0x00753b40): the commander's rose
				// over a request of his team, its Accept and Reject.
				game::GameWorld::PlayerInfo me;
				const bool commands = hudPlayer(hudLocal(), me) && me.commander;
				hudManager.set("ShowCommanderAcceptReject", commands && g_nametags && g_nametags->selectedRequest() >= 0 ? 1 : 0);
			}
			hudManager.set("KitsShow", membersShown ? 0 : 1);
			hudManager.set("MembersShow", membersShown ? 1 : 0);
			// Zoomed in, the weapon's zoomed HUD (weaponHud.altGuiIndex: the
			// scopes' dots and reticles).
			// The shown world's: a joined client's round holds no player of ours.
			const world::ObjectTemplate* zoomedGun = hudShown.heldWeapon().weapon;
			if (hudCamera.zoomed() && !hudShown.vehicle() && !hudShown.onLadder()) {
				if (zoomedGun) {
					const auto& settings = zoomedGun->settings();
					const auto alt = settings.find("weaponHud.altGuiIndex");
					if (alt != settings.end()) {
						hudManager.set("GuiIndex", static_cast<float>(std::atoi(alt->second.c_str())));
					}
				}
			}
			// The 3D name tags under the HUD (RendDX9's NametagManager).
			nametags.setInsideTitan(insideTitan);
			std::vector<hud::HudQuad> quads = nametags.frame(round, round.objects(), tagView, seconds);
			if (!rendererSettings.drawNametags) {
				quads.clear(); // renderer.drawNametags (+0x697, 0x1002cef0)
			}
			for (hud::HudQuad& tag : quads) {
				tag.underPost = true;
			}
			std::vector<hud::HudQuad> hud = hudManager.frame(seconds);
			if (g_inputTrace) {
				static int lastGui = -999, lastDeployment = -1;
				const int gui = static_cast<int>(hudManager.number("GuiIndex"));
				if (gui != lastGui || lastDeployment != static_cast<int>(g_deploymentOpen)) {
					lastGui = gui; lastDeployment = g_deploymentOpen;
					std::printf("hud-trace gui=%d camera=%d deployment=%d map=%g custom=%g\n", gui, g_cameraMode, g_deploymentOpen, hudManager.number("MapShow"), hudManager.number("CustomInfoShow"));
					std::printf("spawn-info show=%g text=%s\n", hudManager.number("SpawnInfoShow"), hudManager.string("SpawnInfoString").c_str());
					for (const auto& q : hud) {
						if (q.texture.find("ingameMap") != std::string::npos || q.texture.find("combatArea") != std::string::npos)
							std::printf("hud-map %s rect=%g/%g/%g/%g uv=%g/%g/%g/%g\n", q.texture.c_str(), q.x0,q.y0,q.x1,q.y1,q.u0,q.v0,q.u1,q.v1);
					}
				}
			}
			quads.insert(quads.end(), hud.begin(), hud.end());
			// The commander screen's pointer (the system cursor is hidden
			// there): over the map the armed tool's (HudManager.setMouseTexture*),
			// else the map's.
			float mapX = 0, mapZ = 0;
			if (commanderScreen && !(showMenu && startedGame)) {
				using Pointer = hud::HudManager::Pointer;
				Pointer kind = Pointer::Full;
				const bool overMap = hudManager.mapWorldAt(hudManager.pointerX(), hudManager.pointerY(), mapX, mapZ);
				if (overMap && moveTitanArmed) {
					kind = Pointer::MoveTitan;
				} else if (overMap && armedTool) {
					kind = *armedTool == Ability::Artillery ? Pointer::Artillery
						: *armedTool == Ability::Uav         ? Pointer::Uav
						: *armedTool == Ability::Supplies    ? Pointer::Supply
															 : Pointer::OrbitalStrike;
				}
				hud::HudQuad pointer;
				if (hudManager.pointerQuad(kind, pointer)) {
					quads.push_back(pointer);
				}
			}
			if (hud::HudQuad dragged; hudManager.dragQuad(dragged)) {
				quads.push_back(dragged); // the kit screen's taken item
			}
			if (director && !g_directorHud && !followHudShown) {
				quads.clear(); // --director: clean footage (no HUD, name tags, map or crosshair) until H (or J in a bot's first person)
			}
			return quads;
		};
		// A game started from the menu shows it on Esc (Logic.isGameRunning).
		if (session.menuBindings) {
			dice::hfe::menu::updateMenuGameState(menu, *session.menuBindings, startedGame.has_value());
		}
		{
			sources.menu = [&menu, &options, &showMenu, &endOfRound, &joinPending, &loadingMovie](float seconds) {
				ui::Player* shown = joinPending ? &loadingMovie : showMenu && menu.loaded() ? &menu : endOfRound.loaded() ? &endOfRound : nullptr;
				if (!shown) {
					return ui::MenuFrame();
				}
				if (options.screenshot.empty()) {
					shown->advance(seconds);
				}
				return shown->frame();
			};
			// A game joined from the menu has playTeam 0 too (its soldier is the
			// server's) and its HUD all the same.
			if (!dice::main::levelHudShown(menu.loaded(), options.playTeam, session.client != nullptr)) {
				sources.overlay = nullptr; // no soldier: no HUD under the menu
			}
		}
		sources.skeletonPose = [&round](uint32_t object, const anim::Skeleton& skeleton, std::vector<anim::Matrix>& world) {
			return round.skeletonPose(object, skeleton, world);
		};
		sources.objectRadius = [&round](uint32_t object) { return round.objectRadius(object); };
		sources.templateRadius = [&round](const world::ObjectTemplate& t) { return round.templateRadius(t); };
		sources.partTransforms = [&round](uint32_t object, std::vector<anim::Matrix>& parts) {
			return round.partTransforms(object, parts);
		};
		sources.partBone = [&round](uint32_t object, const std::string& part, anim::Matrix& local) {
			return round.partBone(object, part, local);
		};
		sources.partLook = [&round](uint32_t object, const std::string& part) { return round.titanPartLook(object, part); };
		// A joined game's vehicles are posed from their ghosts (partPose below): ask for every part there.
		sources.partsPosed = [&round, &session](uint32_t object) { return session.client || round.posesParts(object); };
		sources.vehicleWreckLook = [&round](uint32_t object) { return round.vehicleWreckLook(object); };
		sources.partPose = [&round, &session, &ghostObjects](uint32_t object, const std::string& part, world::Vec3& offset,
							   world::Vec3& rotation) {
			if (round.partPose(object, part, offset, rotation)) {
				return true;
			}
			// A joined game's vehicle: its ghost groups' turrets and wheels.
			if (!session.client) {
				return false;
			}
			for (const auto& [ghost, id] : ghostObjects) {
				net::Vec3f o, r;
				if (id == object && session.client->world().partPose(ghost, part.substr(part.rfind('/') + 1), o, r)) {
					offset = {o.x, o.y, o.z};
					rotation = {r.x, r.y, r.z};
					return true;
				}
			}
			return false;
		};
		// The first-person pass: the arms and the weapon at the eye, the
		// player's own soldier left out of the world.
		sources.hiddenInView = [&shownCamera](uint32_t object) { return shownCamera().hides(object); };
		sources.cockpitVehicle = [&shownCamera]() -> uint32_t {
			PlayerCamera::Cockpit cockpit;
			return shownCamera().cockpit(cockpit) ? cockpit.vehicle : 0;
		};
		// Inside a vehicle in first person its cockpit geometry (0x00612880).
		sources.geometryFor = [&shownCamera, &round, &objects](uint32_t object, const std::string& source,
			bool playerView, int& geometry, int& lod) {
			// A kit on the ground: its template's geometry.dropGeom.
			const world::Object* kit = round.isDroppedKit(object) ? objects.find(object) : nullptr;
			if (kit && kit->objectTemplate()) {
				const auto& settings = kit->objectTemplate()->settings();
				const auto drop = settings.find("geometry.dropGeom");
				if (drop != settings.end()) {
					geometry = std::atoi(drop->second.c_str());
					lod = 0;
					return true;
				}
			}
			// A seated crew's kit: its seat's crewKitIndex (0x0056cc50).
			if (const int crew = round.kitGeometry(object); crew >= 0) {
				geometry = crew;
				lod = 0;
				return true;
			}
			// A worn kit: its template's geometry.kit (0x0056cc50 with a parent).
			if (const world::Object* worn = objects.find(object); worn && worn->objectTemplate() &&
				worn->objectTemplate()->typeName() == "Kit") {
				const auto& settings = worn->objectTemplate()->settings();
				if (const auto index = settings.find("geometry.kit"); index != settings.end()) {
					geometry = std::atoi(index->second.c_str());
					lod = 0;
					return true;
				}
			}
			// A broken prop of two geometries or more: its second (Props.cpp).
			if (const int wreck = round.propGeometry(object); wreck >= 0) {
				geometry = wreck;
				lod = 0;
				return true;
			}
			PlayerCamera::Cockpit cockpit;
			if (!playerView || !shownCamera().cockpit(cockpit, object) || !PlayerCamera::cockpitCovers(cockpit, source)) {
				return false;
			}
			geometry = cockpit.subGeometry;
			lod = cockpit.lod;
			return true;
		};
		sources.firstPerson = [&shownCamera, &hudPlayer, &hudLocal](render::FirstPersonScene& scene) {
			const std::vector<PlayerCamera::Model> models = shownCamera().models();
			if (models.empty()) {
				return false;
			}
			for (const PlayerCamera::Model& model : models) {
				render::FirstPersonModel drawn;
				drawn.geometry = model.geometry;
				drawn.geometryIndex = model.geometryIndex;
				drawn.lod = model.lod;
				std::copy(model.world.begin(), model.world.end(), drawn.world.m.begin());
				drawn.pose = model.pose;
				for (const anim::Matrix& part : model.parts) {
					render::Mat4 m;
					std::copy(part.begin(), part.end(), m.m.begin());
					drawn.parts.push_back(m);
				}
				scene.models.push_back(std::move(drawn));
			}
			scene.effects = &shownCamera().effects();
			scene.weaponZoomed = shownCamera().zoomed();
			game::GameWorld::PlayerInfo me;
			const int shown = g_follow.active ? g_follow.player : hudLocal();
			scene.cloaked = hudPlayer(shown, me) && me.alive && !me.vehicle && me.cloaked;
			// The weapon and hands sit at the tick's eye; drawn through the
			// blended view with its per-frame look, they are carried along
			// (LevelRenderer: tickBlendViewAdjustment).
			{
				PlayerCamera::View eye;
				if (shownCamera().view(eye, 4.0f / 3.0f)) {
					render::Camera placement;
					placement.position = {eye.position[0], eye.position[1], eye.position[2]};
					placement.yaw = eye.yaw;
					placement.pitch = eye.pitch;
					placement.roll = eye.roll;
					scene.placementCamera = placement;
				}
			}
			return true;
		};
		ViewerOptions viewer;
		viewer.screenshot = options.screenshot;
		viewer.camera = options.camera;
		viewer.hosting = [&session] { return session.hosted != nullptr; };
		if (hudWidescreen) {
			viewer.windowSize = [&](int width, int height) {
				const hud::WidescreenLayout layout = hud::widescreenLayout(width, height);
				hud::applyWidescreenLayout(hudManager, hudWidescreenApplied, layout);
				sources.hudXScale = layout.xScale;
			};
		}
		if (viewer.screenshot.empty()) {
			// A window draws frames: the particles move by them, as RendDX9's (EffectManager::frame).
			round.setEffectsPerFrame(true);
			objectEffects.setParticlesPerFrame(true); // the objects' own (engines, exhausts, wakes)
			playerCamera.setEffectsPerFrame(true);
			followCamera.setEffectsPerFrame(true);
			viewer.onFrame = [&round, &objectEffects, &playerCamera, &followCamera](float seconds, float alpha) {
				round.frameEffects(seconds, alpha);
				objectEffects.frame(seconds, alpha);
				playerCamera.frameEffects(seconds);
				followCamera.frameEffects(seconds);
			};
		}
		// Before the first spawn the view is the level's before-spawn camera
		// (GameLogic.setBeforeSpawnCamera); a joined game's soldier is the
		// server's control object, which the view follows once it has one.
		// (Not a demo's: its own camera, or a camera file, is the view.)
		if (viewer.camera.empty() && gameLogic.beforeSpawnCamera.set && !round.player() && !g_demo && !director &&
			!(session.client && session.client->world().hasControlObject())) {
			const auto& c = gameLogic.beforeSpawnCamera;
			char text[128];
			std::snprintf(text, sizeof(text), "%f/%f/%f/%f/%f", c.position[0], c.position[1], c.position[2], c.rotation[0],
				c.rotation[1]);
			viewer.camera = text;
		}
		{
			// Input to the menu while it is up, else to the end-of-round movie.
			const auto toMenu = menuInput(menu, [&session](int key) {
				if (session.menuBindings) {
					session.menuBindings->setLastInput(controlForFlashKey(key));
				}
			});
			const auto toEndOfRound = menuInput(endOfRound);
			const auto toLoading = menuInput(loadingMovie);
			viewer.onMenuInput = [toMenu, toEndOfRound, toLoading, &showMenu, &menu, &joinPending](const ViewerOptions::MenuInput& input) {
				(joinPending ? toLoading : showMenu && menu.loaded() ? toMenu : toEndOfRound)(input);
			};
			if (menu.loaded() && !startedGame && !session.client) {
				viewer.menuActive = [&showMenu] { return showMenu; }; // --menu over a level: always up
			} else {
				viewer.menuActive = [&showMenu, &menu, &endOfRound, &joinPending] {
					return joinPending || (showMenu && menu.loaded()) || endOfRound.loaded();
				};
			}
			if (startedGame || (session.client && menu.loaded())) {
				viewer.onEscape = [&showMenu, &joinPending] { if (joinPending) return; if (g_deploymentOpen) g_deploymentOpen = false; else showMenu = !showMenu; };
			}
			viewer.menuCursor = [&session, &showMenu] {
				return showMenu && session.menuBindings ? session.menuBindings->waitCursor() : 0;
			};
		}
		if (!controls.maps().empty()) {
			// The mouse look's map settings, as the controls page's common tab
			// sets them (the on-foot map; MenuBindings::bindControls): its
			// sensitivity scales the mouse (0x006802c0: 1 the default), the
			// larger of the yaw and pitch factors over the other scales its
			// axis (X with the yaw's, Y with the pitch's), and it can invert Y.
			viewer.mouseScale = [&controls, &playerCamera] {
				return controls.settingsOf(input::ControlMaps::kInfantry).mouseSensitivity * playerCamera.mouseScale();
			};
			viewer.invertMouse = [&controls] { return controls.settingsOf(input::ControlMaps::kInfantry).invertMouse; };
			viewer.mouseAxes = [&controls](float& x, float& y) {
				const input::ControlMaps::MapSettings s = controls.settingsOf(input::ControlMaps::kInfantry);
				if (s.pitchFactor < s.yawFactor && s.pitchFactor > 0) {
					x = s.yawFactor / s.pitchFactor;
				}
				if (s.yawFactor < s.pitchFactor && s.yawFactor > 0) {
					y = s.pitchFactor / s.yawFactor;
				}
			};
		}
		if (!controls.maps().empty()) {
			viewer.controls = &controls;
		}
		viewer.gameControllers = &session.gameControllers;
		if (session.menuBindings) {
			viewer.onControllerInput = [&session](const std::string& device, const std::string& control, float direction) {
				session.menuBindings->setLastInput(device, control, direction);
			};
		}
		if (!viewer.mouseScale) {
			viewer.mouseScale = [&playerCamera] { return playerCamera.mouseScale(); }; // zoomed in: slower (0x00586420)
		}
		// Ragdolls' level of detail goes by the camera (GameWorld::setCamera).
		viewer.onCamera = [&round](const float position[3], const float forward[3]) {
			round.setCamera({position[0], position[1], position[2]}, {forward[0], forward[1], forward[2]});
		};
		viewer.onView = [&tagView, &tagViewSeen, &sources](const float position[3], float yaw, float pitch, float fovY, float aspect) {
			tagView = {{position[0], position[1], position[2]}, yaw, pitch, fovY, aspect, sources.hudXScale};
			tagViewSeen = true;
			if (g_demo) {
				// The view a camera recording takes (0x005f9630: the camera's
				// matrix +0x18 and position +0x48).
				g_demo->setView(position, yaw, pitch);
			}
		};
		viewer.wantsQuit = [&] {
			session.nextMap = nextMapDue();
			return menuQuit || session.nextMap || session.disconnect || session.levelChange ||
				(session.window && session.window->closed());
		};
		if (session.client) {
			// Our soldier is the server's: the camera follows the control
			// object (in first person at its eye, PlayerCamera::Remote), the
			// keys go up as moves, a click on a spawn point asks for it (with
			// the first kit).
			viewer.playerView = [&session, &playerCamera, &ownFeet, &followView](ViewerOptions::PlayerView& view) {
				playerCamera.setBlend(view.blendAlpha); // the first-person skeleton between its ticks
				if (followView(view)) {
					return true; // a demo's followed player in his own first person (--demo-first-person)
				}
				// A demo's camera following a player (0x005f8f40), with the
				// demo's fov (0x00434610); free, the viewer's own camera.
				// A camera file played (0x005fa4a0 -> 0x005fa210): its free
				// frames as they are, its follow frames as the follow view
				// (attached: that eye with the file's rotation).
				if (session.client && g_demo && g_demo->playingCamera) {
					host::DemoCameraTrack::Pose pose;
					if (g_demo->cameraTrack.update(g_demo->tick, g_demo->fraction, g_demo->camera, pose)) {
						g_demo->cameraPose = pose;
						g_demo->hasCameraPose = true;
					}
					if (g_demo->hasCameraPose) {
						const host::DemoCameraTrack::Pose& at = g_demo->cameraPose;
						float rows[9];
						host::demo_camera::rowsFromQuaternion(at.rotation, rows);
						float yaw = 0, pitch = 0;
						host::demo_camera::yawPitchOfRows(rows, yaw, pitch);
						float eye[3] = {at.position[0], at.position[1], at.position[2]};
						bool placed = !at.follow;
						if (at.follow) {
							const net::RemotePlayer* p = session.client->world().player(g_demo->camera.followed);
							const net::RemoteObject* o =
								p ? session.client->world().object(p->vehicleGhost ? p->vehicleGhost : p->soldierGhost) : nullptr;
							if (o && o->hasPosition) {
								const float target[3] = {o->position.x, o->position.y + 1.6f, o->position.z};
								const host::DemoCamera::Look look =
									g_demo->camera.follow(target, o->hasAngles ? o->yaw : o->rotation.x);
								std::copy(look.eye, look.eye + 3, eye);
								if (!at.attached) {
									yaw = look.yaw;
									pitch = look.pitch;
								}
								placed = true;
							}
						}
						if (placed) {
							const float aspect = view.aspect;
							view = {eye[0], eye[1], eye[2], 0};
							view.aspect = aspect;
							view.external = true;
							std::copy(eye, eye + 3, view.eye);
							view.eyeYaw = yaw;
							view.eyePitch = pitch;
							view.fovY = g_demo->fovY();
							return true;
						}
					}
				}
				if (session.client && g_demo && g_demo->camera.mode == host::DemoCamera::Mode::Follow) {
					const net::RemotePlayer* p = session.client->world().player(g_demo->camera.followed);
					const net::RemoteObject* o =
						p ? session.client->world().object(p->vehicleGhost ? p->vehicleGhost : p->soldierGhost) : nullptr;
					if (o && o->hasPosition) {
						const float at[3] = {o->position.x, o->position.y + 1.6f, o->position.z};
						const host::DemoCamera::Look look = g_demo->camera.follow(at, o->hasAngles ? o->yaw : o->rotation.x);
						const float aspect = view.aspect;
						view = {at[0], o->position.y, at[2], 0};
						view.aspect = aspect;
						view.external = true;
						std::copy(look.eye, look.eye + 3, view.eye);
						view.eyeYaw = look.yaw;
						view.eyePitch = look.pitch;
						view.fovY = g_demo->fovY();
						return true;
					}
				}
				if (!session.client || !session.client->world().hasControlObject()) {
					return false;
				}
				const net::Vec3f p = ownFeet();
				const float aspect = view.aspect;
				view = {p.x, p.y, p.z, 0};
				view.aspect = aspect;
				PlayerCamera::View eye;
				if (playerCamera.view(eye, aspect)) {
					view.firstPerson = true;
					std::copy(eye.position.begin(), eye.position.end(), view.eye);
					view.eyeYaw = eye.yaw;
					view.eyePitch = eye.pitch;
					view.fovY = eye.fovY;
					view.eyeRoll = eye.roll;
					view.soldierEye = eye.soldierEye; // its look is already the frame's (remoteLook)
					view.eyeCarrierYaw = eye.carrierYaw;
					view.eyeHeight = eye.eyeHeight;
					view.eyeTarget = eye.eyeTarget;
				}
				return true;
			};
			// The window's pitch is kept on the view's (followPredictedLook:
			// the server's soldier with our moves on top), as its aim kick
			// (Viewer::takeAimKick) and not sent: only the mouse's own
			// movement goes up as PIMouseLookY. Else the server's recoil and
			// clamp left the window's pitch elsewhere, and its 85-degree stop
			// cut the mouse short of the soldier's.
			viewer.takeAimKick = [&followPredictedLook, &remoteLook, &joinedWindowPitch] {
				if (!followPredictedLook()) {
					return 0.0f;
				}
				const float kick = remoteLook.pitch - joinedWindowPitch;
				if (!std::isfinite(kick)) {
					return 0.0f; // a NaN taken in stays in the window's pitch and the moves sent
				}
				joinedWindowPitch += kick;
				return kick;
			};
			viewer.onPlayerInput = [&session, &scoreboardHeld, &options, &playerCamera, &remoteLook, &prediction,
										&commanderScreen, &commanderKeyWas, &hudPlayer, &hudLocal,
										&lastAimPitch = joinedWindowPitch, toggleCameraWas = false, cameraWas = 0, autoReloadTick = 0,
										stance = ProneToggle{},
										stanceSteps = 0u](const ViewerOptions::PlayerInput& raw) mutable {
				scoreboardHeld = options.scoreboard || raw.scoreboard;
				if (!session.client) {
					return;
				}
				if (raw.commanderScreen && !commanderKeyWas) {
					game::GameWorld::PlayerInfo me;
					commanderScreen = !commanderScreen && hudPlayer(hudLocal(), me) && me.commander;
				}
				commanderKeyWas = raw.commanderScreen;
				ViewerOptions::PlayerInput in = raw;
				// The zoom's look scale the window turned this input with (Viewer's mouseScale),
				// before this input's alternate fire changes it: the move carries the raw look.
				const float zoomScale = playerCamera.mouseScale();
				itemListInput(in); // the HUD's pass first (0x00755d50)
				// The look as we turn it (the server's angles lag behind).
				remoteLook.yaw = std::remainder(remoteLook.yaw + in.turnDegrees, 360.0f);
				// The window's pitch, which on foot takeAimKick keeps on the
				// predicted soldier's (followPredictedLook: our recoil and sway
				// are in its moves); the seat's own otherwise.
				remoteLook.pitch = in.aimPitchDegrees;
				remoteLook.fire = in.fire;
				// The stance keys as the local round's (StanceKeys.h), the
				// toggle taking the pose our prediction last stepped to (the
				// server applies the same SoldierControl::stancePose).
				const net::RemoteWorld& remote = session.client->world();
				const net::RemotePlayer* own = remote.player(remote.localPlayer());
				if (!own || !own->alive || own->vehicleGhost != 0) {
					stance.prone = false; // dead, not spawned or seated: up on foot again
				} else if (prediction.active() && prediction.stats().steps != stanceSteps) {
					stance.prone = prediction.control().pose() == game::SoldierPose::Prone;
					stanceSteps = prediction.stats().steps;
				}
				stance.update(in.lie, in.crouch, in.jump);
				remoteLook.stance = stance.prone ? 2 : in.crouch ? 1 : 0;
				if (in.toggleCamera && !toggleCameraWas) {
					playerCamera.toggleMode();
					if (g_inputTrace) std::printf("camera-toggle mode=%d first=%d\n", static_cast<int>(playerCamera.mode()), playerCamera.firstPerson);
				}
				toggleCameraWas = in.toggleCamera;
				if (in.camera && in.camera != cameraWas) playerCamera.selectView(in.camera);
				cameraWas = in.camera;
				playerCamera.setAltFire(in.altFire);
				if (session.voice) {
					session.voice->setKeys(in.voipPushToTalk, in.voipLeaderChannel);
				}
				game::SoldierInput input;
				input.throttle = in.throttle;
				input.strafe = in.strafe;
				input.pitchAxis = in.pitch;
				input.rollAxis = in.roll;
				input.sprint = in.sprint;
				input.altSprint = in.altSprint;
				input.turn = in.turnDegrees;
				input.aimPitch = in.aimPitchDegrees;
				input.fire = in.fire;
				input.altFire = in.altFire;
				input.flareFire = in.flareFire;
				input.toggleWeapon = in.toggleWeapon;
				input.use = in.use;
				input.toggleFireRate = in.toggleFireRate;
				input.reload = in.reload || joinedAutoReload(in.fire, autoReloadTick++);
				input.mouseLook = in.mouseLook;
				// The raw keys go on the wire; the server and our prediction toggle prone from them.
				input.jump = in.jump;
				input.lieKey = in.lie;
				input.pose = in.crouch ? game::SoldierPose::Crouch : game::SoldierPose::Stand;
				// The position and weapon keys go to the server as
				// PIPositionSelect1..8 / PIWeaponSelect1..9; a weapon key's
				// press is also our own 0x004d2a50's (the seat's item popup,
				// updateHud).
				input.switchSeat = in.seat;
				if (in.seat > 0 && !g_positionKeyHeld) {
					g_positionKey = in.seat;
					g_positionKeyFiring = in.fire;
				}
				g_positionKeyHeld = in.seat > 0;
				input.selectItem = in.item;
				input.itemStep = in.itemStep;
				if (in.item > 0 && !g_remoteItemHeld) {
					g_remoteItemKey = in.item;
					g_footItemKey = in.item;
				}
				g_remoteItemHeld = in.item > 0;
				session.client->setInput(net::playerInputFrom(input, lastAimPitch, zoomScale));
				lastAimPitch = input.aimPitch;
			};
			viewer.wantsPointer = [&session, &commanderScreen] {
				return commanderScreen || g_deploymentOpen || joinedSpawnScreenShown() || (session.client && !session.client->world().hasControlObject());
			};
			viewer.onClick = [&session, &hudManager, &commanderScreen, &commanderClick, &mapMenuPoint](float x, float y) {
				if (!session.client) {
					return;
				}
				if (commanderScreen) {
					if (g_mapMenu != 0) {
						hudManager.click(x, y);
						g_mapMenu = 0;
						mapMenuPoint.reset();
					} else if (!commanderClick(x, y)) {
						hudManager.click(x, y);
					}
					return;
				}
				const int point = hudManager.mapMarkerAt(x, y);
				if (dice::hfe::menu::joinedClick(session.client->world().hasControlObject() && !joinedSpawnScreenShown(), point)
					== dice::hfe::menu::JoinedClick::SpawnAt && g_remoteHud) {
					const auto groups = g_remoteHud->spawnGroups();
					game::GameWorld::PlayerInfo me;
					const bool knownPlayer = g_remoteHud->playerInfo(g_remoteHud->localPlayer(), me);
					const auto group = std::find_if(groups.begin(), groups.end(), [point, &me, knownPlayer](const auto& candidate) {
						return knownPlayer && candidate.id == point && candidate.team == me.team;
					});
					if (group != groups.end()) {
						g_remoteHud->chosenSpawnMarker = group->id;
						g_remoteHud->chosenSpawn = group->id;
					}
				} else {
					hudManager.click(x, y);
				}
			};
			// The right button's alternate commands and the pointer's moves
			// (the roses' mouse-over) as in a local round.
			viewer.onRightClick = [&hudManager, &commanderScreen, &mapRightClick](float x, float y) {
				if (!commanderScreen || !mapRightClick(x, y)) {
					hudManager.click(x, y, true);
				}
			};
			viewer.onRelease = [&hudManager, &kitMenu](float x, float y) {
				hudManager.release(x, y); // the kit screen's drop slots
				kitMenu.endDrag();
			};
			viewer.onPointerMove = [&hudManager](float x, float y) { hudManager.setPointer(x, y); };
		} else if (round.localPlayer() >= 0) {
			round.requireSpawnConfirmation(round.localPlayer());
			// Deployment already owns input before the first soldier exists.
			viewer.onPlayerInput = [&round, &hudPlayer, &hudLocal, &scoreboardHeld, &options, &showMenu, &startedGame, &endOfRound, &joinPending, &commanderScreen,
										&session, &hudManager,
										&commanderKeyWas, &playerCamera, wasAlive = false, stance = ProneToggle{}, stanceTick = 0u,
										toggleCameraWas = false, cameraWas = 0, actionWas = false, lastPitch = 0.0f, itemHeld = false](
										const ViewerOptions::PlayerInput& raw) mutable {
				scoreboardHeld = options.scoreboard || raw.scoreboard;
				ViewerOptions::PlayerInput in = raw;
				// Caps Lock opens and closes the commander's screen.
				if (in.commanderScreen && !commanderKeyWas) {
					game::GameWorld::PlayerInfo me;
					commanderScreen = !commanderScreen && hudPlayer(hudLocal(), me) && me.commander;
				}
				commanderKeyWas = in.commanderScreen;
				if (joinPending || (showMenu && startedGame) || endOfRound.loaded()) {
					round.setPlayerInput({}); // the menu has the keys
					return;
				}
				// The local round's commander on the overhead view pans its
				// camera with the movement keys (0x005f8510), which then
				// don't reach the soldier.
				{
					static auto last = std::chrono::steady_clock::now();
					const auto now = std::chrono::steady_clock::now();
					const float seconds = std::min(std::chrono::duration<float>(now - last).count(), 0.1f);
					last = now;
					if (commanderScreen && !session.client && g_commanderView && hudManager.commanderMapZoom() == 2) {
						g_overheadCamera.x = g_commanderView->first;
						g_overheadCamera.z = g_commanderView->second;
						g_overheadCamera.pan(in.strafe, in.throttle, seconds);
						g_commanderView = std::make_pair(g_overheadCamera.x, g_overheadCamera.z);
						in.strafe = in.throttle = 0;
					}
				}
				itemListInput(in); // the HUD's pass first (0x00755d50)
				if (in.item > 0 && !itemHeld) {
					g_footItemKey = in.item;
				}
				itemHeld = in.item > 0;
				game::SoldierInput input;
				input.throttle = in.throttle;
				input.strafe = in.strafe;
				input.pitchAxis = in.pitch;
				input.rollAxis = in.roll;
				input.sprint = in.sprint;
				input.altSprint = in.altSprint;
				input.turn = in.turnDegrees;
				input.aimPitch = in.aimPitchDegrees;
				input.fire = in.fire;
				input.altFire = in.altFire;
				input.flareFire = in.flareFire;
				input.toggleWeapon = in.toggleWeapon;
				input.use = in.use;
				input.toggleFireRate = in.toggleFireRate;
				input.reload = in.reload;
				input.mouseLook = in.mouseLook;
				input.switchSeat = in.seat;
				if (in.seat > 0 && !g_positionKeyHeld) {
					g_positionKey = in.seat;
					g_positionKeyFiring = in.fire;
				}
				g_positionKeyHeld = in.seat > 0;
				input.selectItem = in.item;
				input.itemStep = in.itemStep;
				// C: first person or the chase view; the right button's press
				// steps a zoomed weapon's zoom.
				if (in.toggleCamera && !toggleCameraWas) {
					playerCamera.toggleMode();
					if (g_inputTrace) std::printf("camera-toggle mode=%d first=%d\n", static_cast<int>(playerCamera.mode()), playerCamera.firstPerson);
				}
				toggleCameraWas = in.toggleCamera;
				if (in.camera && in.camera != cameraWas) playerCamera.selectView(in.camera);
				cameraWas = in.camera;
				playerCamera.setAltFire(in.altFire);
				playerCamera.setItemStep(in.itemStep);
				// Crouch in a seat with allowDucking ducks (0x005ca2e0), and the
				// seat's inputs are cleared while it does (0x005c9ec0).
				playerCamera.setCrouch(in.crouch);
				if (playerCamera.duckingDisablesInput()) {
					input.throttle = input.strafe = input.turn = input.pitchAxis = input.rollAxis = 0;
					input.fire = input.altFire = input.flareFire = false;
				}
				// Stance (StanceKeys.h): a lie press toggles prone, crouch is
				// held. A spawn where only lying fits (the squad leader's
				// scatter, 0x006c3340) starts prone.
				game::GameWorld::PlayerInfo me;
				const bool alive = round.playerInfo(round.localPlayer(), me) && me.alive;
				// A press the soldier refused or held off is spent, as the
				// original's: the toggle takes the pose the last tick gave.
				if (round.ticks() != stanceTick) {
					stance.prone = me.pose == game::SoldierPose::Prone;
					stanceTick = round.ticks();
				}
				if (alive && !wasAlive) {
					stance.prone = me.spawnedProne;
				}
				if (me.seat >= 0) {
					stance.prone = false; // seated: leave the vehicle standing
				}
				wasAlive = alive;
				if (!alive) {
					// Dead: the keys fly the free camera, c_PIAction (Space)
					// swaps it with the death / followed view (sv.allowFreeCam).
					game::camera::FreeInput free;
					free.strafe = in.strafe;
					free.throttle = in.throttle;
					free.turnDegrees = in.turnDegrees;
					free.pitchDegrees = in.aimPitchDegrees - lastPitch;
					free.up = in.lie;
					free.down = in.crouch;
					free.slow = in.sprint;
					playerCamera.setFreeInput(free);
					if (in.jump && !actionWas) {
						playerCamera.spectatorAction();
					}
				}
				actionWas = in.jump;
				lastPitch = in.aimPitchDegrees;
				// Jumping while lying gets up (a crouch press), else jumps.
				const bool wasProne = stance.prone;
				stance.update(in.lie, in.crouch, in.jump);
				input.jump = in.jump && !wasProne && !stance.prone;
				input.lieKey = in.lie;
				input.jumpKey = in.jump; // the raw key: 0x0058ac66 reads the flag before 0x005889d0's get-up
				input.pose = stance.prone ? game::SoldierPose::Prone
					: in.crouch           ? game::SoldierPose::Crouch
										  : game::SoldierPose::Stand;
				round.setPlayerInput(input);
			};
			// The spawn screen: a pointer, and clicking a spawn icon picks it.
			const auto pointerReason = [&hudPlayer, &hudLocal, &showMenu, &startedGame, &endOfRound, &joinPending, &commanderScreen]() -> const char* {
				game::GameWorld::PlayerInfo me;
				if (joinPending) return "join-game";
				if (showMenu && startedGame) return "esc-menu";
				if (endOfRound.loaded()) return "end-of-round";
				if (commanderScreen) return "commander-screen";
				if (g_deploymentOpen) return "deployment";
				if (hudPlayer(hudLocal(), me) && !me.alive) return "dead-or-no-player";
				return nullptr;
			};
			viewer.wantsPointer = [pointerReason] { return pointerReason() != nullptr; };
			viewer.pointerReason = pointerReason;
			viewer.onClick = [&round, &hudManager, &commanderClick, &mapMenuPoint](float x, float y) {
				if (g_mapMenu != 0) {
					// An open right-click menu takes the click (its rows'
					// buttons), and closes unless a row armed an order there.
					hudManager.click(x, y);
					g_mapMenu = 0;
					mapMenuPoint.reset();
					return;
				}
				if (commanderClick(x, y)) {
					return;
				}
				const int point = hudManager.mapMarkerAt(x, y);
				if (point == kMarkerLeader || point == kMarkerBeacon) {
					round.setSpawnChoice(round.localPlayer(),
						point == kMarkerLeader ? game::GameWorld::kSpawnOnLeader : game::GameWorld::kSpawnOnBeacon);
				} else if (point >= 0) {
					const auto groups = round.spawnableGroups(round.playerTeam(), round.localPlayer());
					if (std::any_of(groups.begin(), groups.end(),
							[point](const game::GameWorld::SpawnGroupInfo& group) { return group.id == point && group.available; })) {
						round.setSpawnGroupChoice(round.localPlayer(), point);
					}
				} else {
					hudManager.click(x, y);
				}
			};
			viewer.onRightClick = [&hudManager, &mapRightClick](float x, float y) {
				if (!mapRightClick(x, y)) {
					hudManager.click(x, y, true); // the buttons' alternate commands
				}
			};
			viewer.onRelease = [&hudManager, &kitMenu](float x, float y) {
				hudManager.release(x, y); // the kit screen's drop slots
				kitMenu.endDrag();
			};
			viewer.onPointerWheel = [&](float x, float y, int steps) {
				float worldX = 0, worldZ = 0;
				if (!commanderScreen || g_mapMenu || !hudManager.mapWorldAt(x, y, worldX, worldZ)) return;
				const int zoom = hudManager.commanderMapZoom();
				const int next = dice::hfe::menu::commanderWheelZoom(zoom, steps);
				if (next != zoom) {
					sendCommanderCam(worldX, worldZ);
					hudManager.setCommanderMapZoom(next);
				}
			};
			viewer.onPointerMove = [&hudManager, &commRoses](float x, float y) {
				// A shown rose keeps the pointer in its box (0x00753e70); the cursor is put back on
				// the edge so moving back answers at once, as retail's clamped relative pointer does.
				if (commRoses.clampPointer(x, y)) {
					g_pointerWarp = true;
				}
				g_pointerX = x;
				g_pointerY = y;
				hudManager.setPointer(x, y);
			};
			viewer.takePointerWarp = [](float& x, float& y) {
				x = g_pointerX;
				y = g_pointerY;
				return std::exchange(g_pointerWarp, false);
			};
			viewer.takeAimKick = [&round] { return round.takeAimKick(round.localPlayer()); };
			viewer.playerView = [&round, &playerCamera, &hudPlayer, &hudLocal, &followView](ViewerOptions::PlayerView& view) {
				playerCamera.setBlend(view.blendAlpha); // the first-person skeleton between its ticks
				if (followView(view)) {
					return true; // a followed bot's own first person (enhanced.followFirstPerson)
				}
				// The soldier and its vehicle as the HUD has them (a joined
				// game's: the server's ghosts as the level's objects).
				const world::Object* player = g_remoteHud ? g_remoteHud->soldier() : round.player();
				const world::Object* const playerVehicle = g_remoteHud ? g_remoteHud->vehicle() : round.playerVehicle();
				const auto external = [&playerCamera](ViewerOptions::PlayerView& view) {
					// The game's own third person: a seat camera's external
					// modes, the death and spectator cameras (Cameras.h).
					PlayerCamera::View placed;
					if (!playerCamera.externalView(placed, view.aspect)) {
						return false;
					}
					view.external = true;
					std::copy(placed.position.begin(), placed.position.end(), view.eye);
					view.eyeYaw = placed.yaw;
					view.eyePitch = placed.pitch;
					view.fovY = placed.fovY;
					view.eyeRoll = placed.roll;
					return true;
				};
				if (!player) {
					// Dead: the death camera (or the free / followed one).
					const float aspect = view.aspect;
					view = {};
					view.aspect = aspect;
					if (!external(view)) {
						return false;
					}
					view.x = view.eye[0];
					view.y = view.eye[1];
					view.z = view.eye[2];
					return true;
				}
				const float aspect = view.aspect;
				// The camera turns with the look (the head turns before the body, 0x0058a6d0).
				game::GameWorld::PlayerInfo look;
				const float lookYaw = hudPlayer(hudLocal(), look) ? look.yaw : player->rotation().x;
				view = {player->position().x, player->position().y, player->position().z, lookYaw};
				if (const world::Object* vehicle = playerVehicle) {
					// A gunner looks along the gun.
					game::GameWorld::PlayerInfo me;
					float gunYaw = 0, gunPitch = 0;
					hudPlayer(hudLocal(), me);
					round.gunAim(vehicle->id(), me.seat, gunYaw, gunPitch);
					view = {vehicle->position().x, vehicle->position().y, vehicle->position().z, vehicle->rotation().x + gunYaw};
					view.driving = true;
					// The seat camera's worldFOV for the chase view (0x00610150).
					view.chaseFovY = playerCamera.seatFov(false);
					// Its category (VCNoVehicleCategory: the root vehicle's).
					static const char* kCategories[] = {"VCLand", "VCSea", "VCAir", "VCHelicopter"};
					const auto& settings = vehicle->objectTemplate()->settings();
					const auto category = settings.find("vehicleCategory");
					for (int i = 0; i < 4 && category != settings.end(); ++i) {
						if (category->second == kCategories[i]) {
							view.vehicleCategory = i;
						}
					}
				}
				// First person: the soldier camera at the eye, or the seat's.
				PlayerCamera::View eye;
				view.aspect = aspect;
				if (playerCamera.view(eye, aspect)) {
					view.firstPerson = true;
					game::GameWorld::ProjectileCamera missile;
					if (!g_remoteHud && round.projectileCamera(round.localPlayer(), missile)) view.projectileSerial = missile.serial;
					std::copy(eye.position.begin(), eye.position.end(), view.eye);
					view.eyeYaw = eye.yaw;
					view.eyePitch = eye.pitch;
					view.fovY = eye.fovY;
					view.eyeRoll = eye.roll;
					view.soldierEye = eye.soldierEye;
					view.eyeCarrierYaw = eye.carrierYaw;
					view.eyeHeight = eye.eyeHeight;
					view.eyeTarget = eye.eyeTarget;
					if (eye.soldierEye) {
						round.pendingLook(view.lookTurn, view.lookPitch);
					}
				} else {
					external(view);
				}
				return true;
			};
			if (!options.screenshot.empty() && options.camera.empty() && !playerCamera.firstPerson && !session.client) {
				// Frame the soldier (or the vehicle) from behind (along a gunner's gun).
				// No soldier yet (the spawn screen): the death camera frames it.
				const world::Object* player = round.playerVehicle() ? round.playerVehicle() : round.player();
				game::GameWorld::PlayerInfo me;
				float gunYaw = 0, gunPitch = 0;
				round.playerInfo(round.localPlayer(), me);
				round.gunAim(me.vehicle, me.seat, gunYaw, gunPitch);
				if (player) {
				const float yawDegrees = (me.vehicle ? player->rotation().x : me.yaw) + gunYaw;
				const float yaw = yawDegrees * 3.14159265f / 180.0f;
				char camera[128];
				std::snprintf(camera, sizeof(camera), "%f/%f/%f/%f/-12", player->position().x - std::sin(yaw) * 5,
					player->position().y + 2.5f, player->position().z - std::cos(yaw) * 5, yawDegrees);
				viewer.camera = camera;
				}
			}
		}
		// The HUD's text boxes: the say keys open the chat's (0x00755020: not
		// over a menu), and while a box is open the keys type into it and the
		// soldier gets no input.
		viewer.wantsText = [&chat, &squadNameBox, &consoleWindow] {
			return consoleWindow.open() || chat.typing() != Box::kNone || squadNameBox.typing();
		};
		viewer.onHudText = [&chat, &squadNameBox, &consoleWindow, &consoleTyped](const ViewerOptions::MenuInput& in) {
			const bool text = in.kind == ViewerOptions::MenuInput::Kind::Text;
			if (consoleWindow.open()) {
				// Queued like WM_CHAR codes; the game input below feeds them in (or drops them when ~ closes it).
				if (text) {
					for (const char c : in.text) {
						if (c >= 0x20 && c < 0x7f) { // the font's characters; 0xa7 is never fed (0x00435dc0)
							consoleTyped += c;
						}
					}
				} else if (in.key == 13 || in.key == 8 || in.key == 9) { // Enter, Backspace, Tab: '\r' '\b' '\t'
					consoleTyped += static_cast<char>(in.key == 13 ? '\r' : in.key);
				}
				return;
			}
			if (squadNameBox.typing()) {
				text ? squadNameBox.type(in.text) : squadNameBox.key(in.key);
			} else {
				text ? chat.type(in.text) : chat.key(in.key);
			}
		};
		if (viewer.onPlayerInput) {
			// The comm roses while their keys are held (Q the radio, T the
			// tactical rose), with the pointer to pick an entry.
			viewer.onPlayerInput = [inner = viewer.onPlayerInput, &commRoses, &round, &hudPlayer, &hudLocal, &helpPopups, &hudManager, &playerCamera, &showMenu, &startedGame,
										&questions, &orderPrompt, &autoAcceptOrder, &chat, &session, &localKit, &membersShown, &kitMenu, &selectRemoteKit, &prepareRoseOrder, radioWas = false, tacticalWas = false, mapSizeWas = false, mapZoomWas = false,
										map3dWas = false, yesWas = false, noWas = false, autoAcceptWas = false, deploymentWas = false, rightMouseWas = false, manDownWas = false, spawnWasRequested = false, fireHeldByMenu = false](const ViewerOptions::PlayerInput& in) mutable {
				g_ctrlHeld = in.ctrl;
				g_shiftHeld = in.shift;
				game::GameWorld::PlayerInfo me;
				const bool playerPresent = hudPlayer(hudLocal(), me);
				const bool alive = playerPresent && me.alive;
				const bool manDown = playerPresent && me.manDown;
				if (manDown && !manDownWas) {
					g_deploymentOpen = false;
					g_spawnScreenHidden = true;
					helpPopups.show(hudManager, "HUD_HELP_MENU_CONTROLS_callMedicWhenManDown", "man_down_help");
				}
				manDownWas = manDown;
				const bool deploymentWasShown = dice::main::deploymentScreenShown(alive, g_deploymentOpen, g_spawnScreenHidden);
				const bool menuOpen = showMenu && startedGame;
				const bool openFromManDown = manDown && !deploymentWasShown && !menuOpen && in.rightMouse && !rightMouseWas;
				rightMouseWas = in.rightMouse;
				// The local soldier's revive calls (ReviveCalls): going down, and
				// the fire presses that reach him while down (not the menus').
				if (playerPresent) {
					const bool held = in.fire || (manDown && in.leftMouse);
					fireHeldByMenu = dice::main::pressHeldByMenu(fireHeldByMenu, held, deploymentWasShown || menuOpen);
					const bool fire = held && !fireHeldByMenu;
					if (const int code = g_reviveCalls.step(me.id, me.soldier, me.manDown, fire, true)) {
						g_sayCall(code);
					}
				}
				if (spawnWasRequested && !session.client && !round.spawnRequested(round.localPlayer()) && !alive) {
					g_spawnScreenHidden = false; // rejected point: return to the selection screen
				}
				const bool deploymentPressed = (in.deployment && !deploymentWas) || openFromManDown;
				if (alive) {
					g_initialDeploymentPending = false;
					g_spawnScreenHidden = false;
					if (g_remoteHud) g_remoteHud->requestedSpawn = false;
				}
				const bool enterConfirms = dice::main::deploymentConfirmPressed(false,
					deploymentPressed && playerPresent, deploymentWasShown, membersShown);
				if (deploymentPressed && playerPresent) {
					// Retail toggles menu state 1, not every visible deployment
					// tab: from squad states 18/19 the first Enter returns to KIT.
					membersShown = false;
					if (alive) g_deploymentOpen = !enterConfirms;
					else g_spawnScreenHidden = enterConfirms;
					g_bigMap = false;
					// Retail 0x00754e88..0x00754eac: opening deployment cancels the
					// submitted group, retaining the highlighted point.
					if (dice::main::deploymentScreenShown(alive, g_deploymentOpen, g_spawnScreenHidden)) {
						if (session.client) {
							session.client->selectSpawnGroup(0);
							if (g_remoteHud) g_remoteHud->requestedSpawn = false;
						} else round.cancelSpawnRequest(round.localPlayer());
					}
				}
				deploymentWas = in.deployment;
				const bool done = hudManager.number("HudDone") != 0 || enterConfirms;
				const auto action = dice::main::deploymentDoneAction(done, playerPresent, alive, g_initialDeploymentPending, me.respawnIn);
				if ((done && alive) || action != dice::main::DeploymentDoneAction::None) {
					bool joinedPickCanSubmit = true;
					if ((!alive || manDown) && session.client && g_remoteHud && g_remoteHud->chosenSpawnMarker >= 0) {
						// F3 stores the compact id directly from the clicked received group.
						const int group = g_remoteHud->chosenSpawnMarker;
						const net::SpawnGroupInfo* received = session.client->world().spawnGroup(group);
						joinedPickCanSubmit = dice::main::joinedSpawnPickCanSubmit(true, group,
							received && received->team == me.team);
						if (joinedPickCanSubmit) {
							kitMenu.commit();
							selectRemoteKit(*session.client, me.team, localKit);
							session.client->selectSpawnGroup(group);
							g_remoteHud->requestedSpawn = true;
						}
					} else if (!alive && !session.client) {
						kitMenu.commit();
						round.requestSpawn(round.localPlayer());
					} else {
						kitMenu.commit();
					}
					if (!joinedPickCanSubmit) {
						// Dead players' deployment visibility is controlled by this
						// flag, since g_deploymentOpen applies to living players.
						g_spawnScreenHidden = false;
					} else {
						// setDone(true) closes even with no highlighted spawn group.
						g_deploymentOpen = false;
						if (!alive) g_spawnScreenHidden = true;
					}
				}
				if ((deploymentPressed || done) && g_inputTrace) {
					std::printf("deployment-input: enter=%d was-shown=%d confirms=%d alive=%d queued=%d\n",
						deploymentPressed, deploymentWasShown, done, alive,
						session.client ? g_remoteHud && g_remoteHud->requestedSpawn : round.spawnRequested(round.localPlayer()));
				}
				spawnWasRequested = !session.client && round.spawnRequested(round.localPlayer());
				hudManager.set("HudDone", 0);
				if (!alive) g_deploymentOpen = false;
				if (alive && ((in.radioComm && !radioWas) || (in.tacticalComm && !tacticalWas))) {
					// A rose opens with the pointer on its middle entry (HudManager.setCommMousePos 400 300, the
					// centre of RadioMiddle: Spotted, request/issue order), so a tap of Q or T picks that entry.
					const std::array<float, 4> at = hudManager.setting("HudManager.setCommMousePos");
					g_pointerX = at[0] > 0 ? at[0] : 400.0f;
					g_pointerY = at[1] > 0 ? at[1] : 300.0f;
					hudManager.setPointer(g_pointerX, g_pointerY);
					g_pointerWarp = true;
				}
				if (alive && in.radioComm && !radioWas) {
					// The vehicle's rose with the controlled object's
					// useVehicleCommRose (0x0075bf68), else the soldier's.
					commRoses.openRadio(me.vehicle != 0
						&& dice::hfe::menu::usesVehicleCommRose(controlledTemplate(round, me)));
					// 0x0075be30 opens the radio rose (menu state 5 / 6) and
					// lets 0x35 specificSpotted through.
					helpPopups.enableTutorial(0x35);
				} else if (alive && in.tacticalComm && !tacticalWas) {
					commRoses.openTactical(me.commander, me.squadLeader, me.squad != 0);
					prepareRoseOrder(); // 0x00753b40 at the press
					g_allSquads = me.commander || me.squad != 0;
				} else if ((!in.radioComm && radioWas) || (!in.tacticalComm && tacticalWas) || !alive) {
					// Releasing the rose key chooses the entry under the pointer, as a click would (the user's mouse clicks
					// do not reach the rose); a tap leaves it on the middle entry.
					if (alive && !commRoses.shown().empty() && !in.radioComm && !in.tacticalComm) {
						hudManager.click(g_pointerX, g_pointerY);
					}
					if (!commRoses.shown().empty() && !in.radioComm && !in.tacticalComm) {
						commRoses.close();
					}
				}
				radioWas = in.radioComm;
				tacticalWas = in.tacticalComm;
				g_allSquads = g_allSquads && in.tacticalComm && alive;
				// The map keys (0x00754290): c_GIMapSize toggles the big map
				// (menu state 2) while alive; c_GIMapZoom steps the minimap's
				// zoom 0, 1, 2 (0x0079a040 / 0x00799fb0) outside the spawn
				// screen (state 1), with event 2/9 and tutorial 0x3d off;
				// c_GI3dMap flips the 3D name tags and icons (the
				// NametagManager's slots 0x64 / 0x68).
				if (in.mapSize && !mapSizeWas && alive) {
					g_bigMap = !g_bigMap;
				}
				if (!alive) {
					g_bigMap = false;
				}
				if (in.mapZoom && !mapZoomWas && alive) {
					hudManager.cycleMapZoom();
					helpPopups.disableTutorial(0x3d);
				}
				if (in.map3d && !map3dWas && g_nametags) {
					g_nametags->setShown(!g_nametags->shown());
				}
				// c_GIYes / c_GINo answer the HUD's front question (0x0079e320).
				if (in.yes && !yesWas) {
					questions.answer(true);
				}
				if (in.no && !noWas) {
					questions.answer(false);
				}
				// c_GIAutoAccept (0x00754290, with a commander order's question
				// up): on, the order is taken at once and the later ones too;
				// pressed while on, the latch drops with its line.
				if (in.autoAccept && !autoAcceptWas && questions.has(dice::hfe::menu::HudQuestions::CommanderOrder)) {
					const bool wasOn = orderPrompt.autoAccept;
					orderPrompt.autoAccept = !wasOn;
					questions.forget(dice::hfe::menu::HudQuestions::CommanderOrder);
					orderPrompt.clear();
					if (wasOn) {
						chat.addPersonal("Autoaccept disabled");
					} else {
						autoAcceptOrder(true);
					}
				}
				autoAcceptWas = in.autoAccept;
				yesWas = in.yes;
				noWas = in.no;
				mapSizeWas = in.mapSize;
				mapZoomWas = in.mapZoom;
				map3dWas = in.map3d;
				if (g_deploymentOpen) {
					ViewerOptions::PlayerInput idle;
					idle.aimPitchDegrees = in.aimPitchDegrees;
					inner(idle);
				} else {
					inner(in);
				}
			};
			viewer.wantsPointer = [inner = viewer.wantsPointer, &commRoses] {
				return !commRoses.shown().empty() || (inner && inner());
			};
			viewer.pointerReason = [inner = viewer.pointerReason, &commRoses]() -> const char* {
				return !commRoses.shown().empty() ? "comm-rose" : inner ? inner() : nullptr;
			};
			// A rose's pointer moves by the mouse's counts (0x00753e70): the game control map's
			// c_GIMouseLookX/Y (0x006802c0: counts x axis scale x mouseSensitivity, the yaw/pitch
			// ratio, Y negated when inverted) x setCommMouseSensitivity, in HUD units, then the box.
			viewer.relativePointer = [&commRoses] { return !commRoses.shown().empty(); };
			viewer.onPointerDelta = [&commRoses, &hudManager, &controls](float dx, float dy) {
				const input::ControlMaps::MapSettings s = controls.settingsOf(input::ControlMaps::kGame);
				float ax = 1, ay = s.invertMouse ? -1.0f : 1.0f;
				if (s.pitchFactor < s.yawFactor && s.pitchFactor > 0) ax *= s.yawFactor / s.pitchFactor;
				if (s.yawFactor < s.pitchFactor && s.yawFactor > 0) ay *= s.pitchFactor / s.yawFactor;
				commRoses.movePointer(g_pointerX, g_pointerY, dx * s.mouseSensitivity * ax, dy * s.mouseSensitivity * ay);
				g_pointerWarp = false; // the system cursor stays hidden
				hudManager.setPointer(g_pointerX, g_pointerY);
			};
			viewer.onPlayerInput = [inner = viewer.onPlayerInput, &chat, &squadNameBox, &round, &session, &console, &consoleWindow,
										&consoleTyped, keysWere = std::array<bool, 3> {},
										consoleKeysWere = std::array<bool, 5> {}](const ViewerOptions::PlayerInput& in) mutable {
				// The console window (the game input handler 0x004043e0): ~ opens or closes it and drops the
				// characters typed meanwhile; while it is open it takes c_GIUp/Down/PageUp/PageDown (0x00670610)
				// and the typed characters (0x00435dc0), and the rest of the game gets no input.
				const std::array<bool, 5> consoleKeys {in.toggleConsole, in.up, in.down, in.pageUp, in.pageDown};
				const auto pressed = [&](size_t i) { return consoleKeys[i] && !consoleKeysWere[i]; };
				if (pressed(0) && chat.typing() == Box::kNone && !squadNameBox.typing()) {
					consoleWindow.setOpen(!consoleWindow.open());
					consoleTyped.clear();
				}
				if (consoleWindow.open()) {
					static constexpr char kNavigation[] = {0x10, 0x0e, 0x02, 0x06};
					for (size_t i = 1; i < consoleKeys.size(); ++i) {
						if (pressed(i)) {
							consoleWindow.type(kNavigation[i - 1], console);
						}
					}
					for (const char c : std::exchange(consoleTyped, std::string())) {
						consoleWindow.type(c, console);
					}
				}
				consoleKeysWere = consoleKeys;
				if (consoleWindow.open()) {
					keysWere = {in.sayAll, in.sayTeam, in.saySquad};
					ViewerOptions::PlayerInput idle;
					idle.aimPitchDegrees = in.aimPitchDegrees;
					inner(idle);
					return;
				}
				const std::array<bool, 3> keys {in.sayAll, in.sayTeam, in.saySquad};
				for (int i = 0; i < 3; ++i) {
					if (keys[static_cast<size_t>(i)] && !keysWere[static_cast<size_t>(i)] && chat.typing() == Box::kNone) {
						// The squad's box needs a squad (player slot 0x120).
						game::GameWorld::PlayerInfo me;
						const bool squad = session.client ? (session.client->world().player(session.client->world().localPlayer())
																   && session.client->world().player(session.client->world().localPlayer())->squad)
														  : round.playerInfo(round.localPlayer(), me) && me.squad;
						if (i < 2 || squad) {
							chat.open(i == 0 ? Box::kAll : i == 1 ? Box::kTeam : Box::kSquad);
						}
					}
				}
				keysWere = keys;
				if (chat.typing() != Box::kNone || squadNameBox.typing()) {
					ViewerOptions::PlayerInput idle;
					idle.aimPitchDegrees = in.aimPitchDegrees;
					inner(idle);
					return;
				}
				inner(in);
			};
		}
		if (director && viewer.onPlayerInput) {
			// --director: H shows or hides the HUD, Space cuts to the next shot;
			// the spectator's own keys reach nothing else (its camera is the director's).
			viewer.onPlayerInput = [inner = viewer.onPlayerInput, &director, hudWas = false, cutWas = false](const ViewerOptions::PlayerInput& in) mutable {
				if (in.directorHud && !hudWas) {
					g_directorHud = !g_directorHud;
					std::printf("director: HUD %s\n", g_directorHud ? "shown" : "hidden");
				}
				if (in.jump && !cutWas && director) {
					director->forceCut();
				}
				hudWas = in.directorHud;
				cutWas = in.jump;
				g_spawnScreenHidden = true;
				g_deploymentOpen = false;
				ViewerOptions::PlayerInput idle;
				idle.scoreboard = in.scoreboard;
				idle.aimPitchDegrees = in.aimPitchDegrees;
				idle.followHud = in.followHud;
				inner(idle);
			};
		}
		if ((director || g_demo) && viewer.onPlayerInput) {
			// enhanced.followFirstPerson: J shows or hides the followed
			// player's HUD in his first person (g_followHud).
			viewer.onPlayerInput = [inner = viewer.onPlayerInput, followWas = false](const ViewerOptions::PlayerInput& in) mutable {
				if (in.followHud && !followWas) {
					g_followHud = !g_followHud;
					std::printf("follow: the followed player's HUD %s\n", g_followHud ? "shown" : "hidden");
				}
				followWas = in.followHud;
				inner(in);
			};
		}
		std::array<int, 3> remoteTicketState {-1, -1, -1}; // a joined game's last seen team +0x8c
		viewer.onTicks = [&](int ticks, bool altSprintEnds) {
			sounds.setMuted(2, joinPending); // 0x0040c1ed: muted while the loading screen is up
			if (joinPending) {
				sounds.update(ticks); // the mute's fade (0x007f9f50) runs while the world waits
				return; // the loaded level waits on JOIN GAME: nothing runs yet
			}
			runFrameTicks(ticks, altSprintEnds, [&] {
				step(); // its sounds too (stepSounds)
				// A server's bots going down call for a revive (0x37, ReviveCalls):
				// the Spotted event to their team (the host's own map and tags
				// through onSpotted), else straight to the local player's, then
				// "revive" on TCAutoLocalRevive.
				if (!session.client) {
					game::GameWorld::PlayerInfo local;
					const bool known = round.playerInfo(round.localPlayer(), local);
					for (const game::GameWorld::PlayerInfo& p : round.playerList()) {
						const int code = p.ai ? g_reviveCalls.step(p.id, p.soldier, p.manDown, false, true) : 0;
						const CallVoice* v = callVoice(code);
						if (!v) {
							continue;
						}
						net::SpottedInfo call;
						call.message = static_cast<uint32_t>(code);
						if (session.hosted) {
							session.hosted->spotted(call, p.id);
						} else if (known && local.team == p.team) {
							heardCall(p.id, code, false);
						}
						round.radioMessage(p.id, v->channel, v->voice, 0);
					}
				}
				if (gameLogic.ended() || (session.client && session.client->world().roundEnded())) {
					sinceEnd += 1.0f / 30.0f;
					showEndOfRound();
				}
			}, [&] {
				if (session.client) {
					session.client->endAltSprint();
				} else {
					round.endAltSprint();
				}
			});
			if (session.client && g_remoteHud) {
				// The server's ticket state, sent with the tickets, announced
				// as it changes (0x0044b7e8 -> 0x00449070); not the first seen.
				game::GameWorld::PlayerInfo me;
				const int local = g_remoteHud->localPlayer();
				for (int team = 1; team <= 2; ++team) {
					const int state = session.client->world().teamState().ticketState(team);
					const int was = std::exchange(remoteTicketState[static_cast<size_t>(team)], state);
					if (state < 0 || was < 0 || state == was || !g_remoteHud->playerInfo(local, me)) {
						continue;
					}
					const std::string message = GameAudio::ticketStateMessage(team, state, me.team, round.gameMode());
					if (!message.empty()) {
						round.hearRadio(local, 13, message);
					}
				}
			}
		};
		if (options.commanderScreen && round.localPlayer() >= 0) {
			// Command the player's team (the game mode enables it) with its
			// screen open.
			round.setCommanderEnabled(true);
			commanderScreen = round.setCommander(round.playerTeam() == 1 ? 1 : 2, round.localPlayer());
		}
		if (options.spawnScreen && session.client && session.client->world().hasControlObject()) {
			// A joined game: ask the server to die (6/0xc) and wait for it
			// (the player's networkable turns dead), as long as two seconds.
			session.client->suicide();
			for (int i = 0; i < 60 && session.client; ++i) {
				step();
				const net::RemotePlayer* me = session.client ? session.client->world().player(session.client->world().localPlayer()) : nullptr;
				if (me && !me->alive && i >= 30) {
					break;
				}
			}
		}
		if (options.spawnScreen && round.player()) {
			// Die (and pick the first point to spawn at) to show the spawn screen.
			const std::vector<int> points = round.spawnablePoints(round.playerTeam());
			round.setSpawnChoice(round.localPlayer(), points.empty() ? -1 : points.front());
			round.setHitPoints(round.playerObject(), 0);
			// A second dead: the death camera (0x00615970) out from the body,
			// the view behind the spawn screen.
			for (int i = 0; i < 30; ++i) {
				step();
			}
		}
		for (const std::string& click : options.hudClicks) {
			// The HUD as drawn first (the map's view the clicks land on).
			if (sources.overlay) {
				sources.overlay(0);
			}
			float x = 0, y = 0;
			char button[16] = "left";
			std::sscanf(click.c_str(), "%f/%f/%15s", &x, &y, button);
			hudManager.setPointer(x, y);
			if (std::strcmp(button, "right") == 0 && viewer.onRightClick) {
				viewer.onRightClick(x, y);
			} else if (std::strcmp(button, "left") == 0 && viewer.onClick) {
				viewer.onClick(x, y);
			}
		}
		if (!options.hudClicks.empty() && sources.overlay) {
			sources.overlay(1); // a second for the menus' fades to finish
		}
		if (!options.keys.empty()) {
			// --keys: the window's game input headless, through the same
			// layers (the roses, the say boxes, the questions, the map keys).
			KeyScriptHooks hooks;
			hooks.console = [&console](const std::string& line) {
				std::string output;
				console.execute(line, output, ConsoleAccess::Anyone);
				return output;
			};
			hooks.rose = [&commRoses] { return commRoses.shown(); };
			hooks.typing = [&chat] { return static_cast<int>(chat.typing()); };
			hooks.rows = [&chat] {
				std::vector<std::string> rows = chat.chatRows();
				for (const std::string& row : chat.personalRows()) {
					rows.push_back("(personal) " + row);
				}
				return rows;
			};
			hooks.heard = [&gameAudio] { return gameAudio.radioHeard; };
			hooks.setPointer = [&hudManager](float x, float y) { hudManager.setPointer(x, y); };
			hooks.realTime = session.hosted != nullptr || session.client != nullptr;
			runKeyScript(options.keys, viewer, [&sources](float seconds) {
				if (sources.overlay) {
					sources.overlay(seconds);
				}
			}, hooks);
			if (options.screenshot.empty()) {
				return 0;
			}
		}
		if (!options.screenshot.empty()) {
			return runViewer(sources, viewer);
		}
		if (!session.window) {
			session.window = Window::open(viewer.width, viewer.height);
			if (session.window) {
				session.window->setScript(options.inputScript);
				if (session.menuBindings) {
					// A game started without the menu's own window first (--menu
					// with +level): the in-game menu's video page gets the modes,
					// and the profile's resolution applies, as the menu's would.
					session.menuBindings->setDisplayModes(session.window->displayModes(options.wideScreen));
					session.menuBindings->setAntialiasingModes(session.window->antialiasingModes());
					applySettings();
				}
			}
		}
		return session.window ? runViewer(sources, viewer, session.window.get()) : 1;
#else
		std::fprintf(stderr, "built without the renderer (SDL3 not found)\n");
		return 1;
#endif
	}
	return 0;
}

} // namespace
