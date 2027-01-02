// The comm roses (BF2142.exe's HUD manager's radio interfaces, class
// vtable 0x009b6528, built by 0x007b88e0): the radio menu (Q, c_GIRadioComm)
// on foot (RadioInterface) and in a vehicle (RadioVehicleInterface), the
// tactical roses (T, c_GITacticalComm: SquadInterface, SquadLeaderInterface,
// CommanderInterface) and the cameras'. The HUD manager names each and
// gives its entry count after creating them (slot 0, 0x007b7070, from
// 0x0075e1f0): Radio 11, RadioVehicle 11, SquadLeader 11, Squad 11,
// Lonewolf 0, Commander 11, DemoCamera 3, DemoRecorder 9, Camera 3.
//
// Menu/HUD/HudSetup/Communication/<Rose>.con fills a rose with
//   <name>Interface.setStringMap Interface_1:<n> <text id> "<command>"
// (slot 0x20, 0x007b8310: the text localised through the HUD manager's
// slot 0x38 into the text map at +8, the command into the map at +0x14)
// and setVariableMap (slot 0x24, 0x007b8520: a value per key at +0x20).
// A rose's level is its path (+0x2c, "1" at the start: keys are
// "Interface_<path>:<n>").
//
// - Opening (slot 0x14, 0x007b7130): the path back to "1", each entry's
//   text and value into the HUD variables <name><n>String and
//   <name><n>Variable, Radio<n>MouseOver cleared.
// - RadioInterface.mouseOver <n> (slot 0x10, 0x007b70b0): Radio<n>MouseOver
//   1 for that entry, 0 for the others (every rose's buttons call it).
// - <name>Interface.selectOrder <n> (slot 0xc, 0x007b73d0): when the level
//   below the entry ("Interface_<path>:<n>:<i>") has texts, they replace
//   the entries' (the others blank) and the path goes down to it; else
//   the entry's command runs through the console with a new line (the HUD
//   manager's slot 0x420) and the rose closes (+4).
//
// The Radio.* methods behind the entries (the HUD manager's slots):
// callForMedic (0x198 -> 0x007c7c10), callForAmmo (0x1a0 -> 0x007c7c70)
// and callForRepair (0x1a4 -> 0x007c7ca0) hand the game's slot 0xd8
// (0x0042d220) the codes 0x33, 0x34 and 0x35, which say "medic" on
// TCLocalTeamMedic, "need_ammo" and "need_repair" on TCTeam;
// sendSpottedMessage <bool> <vehicle type> (0x17c) and
// setSpottedMenuActive (0x268, the middle button's alternate command)
// open the spotted rose (SpottedInterfaceShow, HudElementsSpottedComm.con,
// whose buttons say "game.radioMessage TCTeam <kind>_spotted").
// game.radioMessage <TargetChannel> <voice> (0x00423e61) is the local
// player's message on that channel.
#pragma once

#include <cmath>
#include <cstdint>

#include <functional>
#include <map>
#include <string>
#include <vector>

namespace dice::hfe {
class Console;
namespace hud {
class HudManager;
}
namespace host {
class HudWorld;
}
namespace game {
class GameWorld;
}
namespace world {
class ObjectTemplate;
}
} // namespace dice::hfe

namespace dice::hfe::menu {

class CommRose {
public:
	CommRose(hud::HudManager& hud, std::string name, int entries);
	const std::string& name() const { return m_name; }
	int entries() const { return m_entries; }

	void setLocalizer(std::function<std::string(const std::string&)> localize) { m_localize = std::move(localize); }
	// slot 0x20 / 0x24.
	void setStringMap(const std::string& key, const std::string& text, const std::string& command);
	void setVariableMap(const std::string& key, const std::string& value);
	// slot 0x14: back to the first level, the entries' texts shown.
	void reset();
	// slot 0xc: the command the entry runs ("" when it went a level down
	// or has none). Closes the rose when it runs one.
	std::string selectOrder(const std::string& entry);
	const std::string& path() const { return m_path; }
	bool open() const { return m_open; }
	void setOpen(bool open) { m_open = open; } // slot 0x30 (+4)

	// The entry's text and command at the current level (n from 1).
	std::string text(int entry) const;
	std::string command(int entry) const;

private:
	std::string key(const std::string& path, int entry) const;
	void showLevel(const std::string& path);

	hud::HudManager& m_hud;
	std::string m_name;
	int m_entries;
	std::string m_path = "1"; // +0x2c
	bool m_open = false;      // +4
	std::map<std::string, std::string> m_texts;     // +8
	std::map<std::string, std::string> m_commands;  // +0x14
	std::map<std::string, std::string> m_variables; // +0x20
	std::function<std::string(const std::string&)> m_localize;
};

// The roses of the HUD manager and their console methods.
class CommRoses {
public:
	explicit CommRoses(hud::HudManager& hud);
	// <name>Interface.setStringMap / setVariableMap / selectOrder and
	// RadioInterface.mouseOver; `run` executes a selected command line.
	void bind(Console& console, std::function<void(const std::string&)> run);
	void setLocalizer(const std::function<std::string(const std::string&)>& localize);
	CommRose* find(const std::string& name);

	// What the keys open (the HUD manager's menu states, 0x0079ab90 hides
	// them: 5/6 the radio, 7 spotted, 4 Squad, 8 SquadLeader, 9 Commander,
	// 3 Lonewolf): the radio rose (RadioVehicle aboard) or the tactical
	// one for the player's role, its <name>InterfaceShow 1 and the rest 0.
	std::function<void()> onOpenRadio; // capture the ray before the pointer moves
	void openRadio(bool inVehicle);
	void openTactical(bool commander, bool squadLeader, bool inSquad);
	void openSpotted();
	void close();
	// The rose shown ("" for none).
	const std::string& shown() const { return m_shown; }
	// The HUD pointer's box while a rose is shown (0x00753e70, menu states
	// 3-6, 8, 9: HudManager.setCommPos + setCommSize, 150 150 + 490 300;
	// state 7, spotted: setSpottedMenuPos + setSpottedMenuSize). Clamps x/y
	// (800 x 600) into it; true when it moved them.
	bool clampPointer(float& x, float& y) const;
	// The pointer moved by mouse counts already scaled by the control map
	// (mouseSensitivity, yaw/pitch ratio, invert): x the axis scale 0.03
	// (0x006abbe0) x setCommMouseSensitivity (+0x12c, 22), then clamped.
	void movePointer(float& x, float& y, float dx, float dy) const;

private:
	void show(const std::string& name);

	hud::HudManager& m_hud;
	std::vector<CommRose> m_roses;
	std::string m_shown;
	std::function<void(const std::string&)> m_run;
};

// The radio's spam check (player slot 0x340, 0x00591d40; its reset in
// the player's tick, 0x0059bd80), before a player's radio message goes out
// (the client's game slot 0x50, 0x004b2b60; a server's 0x004a5a80) and a
// spot (0x0042d110). The limits are the server's (data block 0):
// sv.radioSpamInterval (DAT_00a3fcc0 +0x44, 6 s), radioMaxSpamFlagCount
// (+0x48, 6) and radioBlockedDurationTime (+0x4c, 30 s); a commander
// (player slot 0x128) may send twice as many and is blocked half as long.
// - check (count): with the count (+0x17c, slots 0x344 / 0x348) at the
//   limit the message is refused: the first refusal starts the block's
//   clock (+0x184, slot 0x354) and the refusals are counted (+0x180,
//   slots 0x34c / 0x350); else, when `count` (the callers pass whether
//   to count it), the first message starts the clock and the count goes up.
// - tick: under the limit, the count goes (all three cleared, the clock
//   -1) once radioSpamInterval has passed since the clock started; at the
//   limit, once radioBlockedDurationTime has.
// A refused message plays the local "spam" voice and the personal line
// HUD_HUD_MENU_CHAT_SPAM_MESSAGE with #SEC# the seconds left: clock +
// radioBlockedDurationTime + 1 - now, rounded (0x004b2b60).
struct RadioSpam {
	int interval = 6, maxCount = 6, blockedTime = 30;
	int count = 0, refused = 0;
	double clock = -1;
	bool check(bool countIt, bool commander, double now)
	{
		const int limit = commander ? maxCount * 2 : maxCount;
		if (limit <= count) {
			if (refused == 0) {
				clock = now;
			}
			++refused;
			return true;
		}
		if (countIt) {
			if (clock < 0) {
				clock = now;
			}
			++count;
		}
		return false;
	}
	void tick(bool commander, double now)
	{
		const int limit = commander ? maxCount * 2 : maxCount;
		const int blocked = commander ? blockedTime / 2 : blockedTime;
		const double elapsed = now - clock;
		const bool reset = count < limit ? clock != now && !(static_cast<double>(interval) > elapsed)
										 : !(static_cast<double>(blocked) > elapsed);
		if (reset) {
			count = refused = 0;
			clock = -1;
		}
	}
	int secondsLeft(double now) const
	{
		return static_cast<int>(std::lround(clock + blockedTime + 1.0 - now));
	}
};

// The local player's RadioSpam on the game's timer (0x00666070: the
// float at 0x00a7d1f0, the ticks × 1/30 s GameWorld::roundTime counts),
// which both the check (0x00591d40) and the block's line (0x004b2b60)
// read; a paused or slowed game holds the limits with it.
// - message: the radio message's check (the client's game slot 0x50,
//   0x004b2b60: slot 0x340 with 1, counted); a refusal plays the local
//   "spam" voice and the personal line through `tell` (the seconds left).
// - spot: the spot's (0x007c8160 without an object or a point: slot 0x340
//   with 0; 0x0042d110: with "not the local player", 0 for him), neither
//   counted nor told: only slot 0x50's refusal speaks, so a spot whose
//   voice is refused too (Radio.sendSpottedMessage 1) is told once.
class RadioSpamGate {
public:
	explicit RadioSpamGate(const game::GameWorld& round) : m_round(round) {}
	RadioSpam spam;
	bool message(bool commander, const std::function<void(int secondsLeft)>& tell);
	bool spot(bool commander);

private:
	double now() const;
	const game::GameWorld& m_round;
};

// The calls a soldier that is down makes (BF2142.exe), each through the
// game's slot 0xd8 (0x0042d220) as Radio.callForMedic's: "revive" on
// TCLocalRevive or TCAutoLocalRevive, and the Spotted event to the team.
// - 0x37, as it goes down (its event 0x18 in 0x00587b90, 0x00587de8..
//   0x00587e2e): when it has made no call yet (+0x330 0), said by a
//   server for a bot (game logic slot 0x144, player slot 0x68) or by the
//   local player's own game; it counts (+0x330 1);
// - 0x36, while down (0x00585df0): a fresh press of c_PIFire (input 8,
//   the latch +0x358 at 0x00645720), the local player's only, while
//   +0x330 < 3 (so 2 after the automatic call), each counting.
// The revive (event 0x19, +0x320 back to 0) clears +0x330; a new soldier
// starts at 0 too.
class ReviveCalls {
public:
	// A look at `player` (its living soldier, 0 while down; man down or not, the fire held;
	// `sends`: this game says his calls). The call to make, 0 none.
	int step(int player, uint32_t soldier, bool down, bool fire, bool sends);
	void clear() { m_players.clear(); } // a new round: its object handles count from 1 again

private:
	struct State {
		uint32_t soldier = 0;
		int count = 0; // +0x330
		bool down = false, fire = false;
	};
	std::map<int, State> m_players;
};

// What Radio.sendSpottedMessage spots and says (0x007c8160).
// - The crosshair object (0x0075be30 with the HUD's ray 0x0075bfe0): the
//   ray meets an object; when it and its root are canBeSpotted (vehicleHud
//   block +0xc2, 1 by default) the root is taken; the last player in the
//   seats of its first seat holder up the parents (0x0042b2f0, component
//   0xc4c5), when of the other team, makes it the spotted object, which
//   becomes that player's soldier (slot 0xb4) when the object's template
//   has usePlayerIcon (+0xb8). Its network id goes to the event (+0x1f0).
//   An empty vehicle is never spotted. Here the vehicle is the root (the
//   rewrite's vehicles are whole objects); one that isn't canBeSpotted
//   leaves its rider's soldier spotted.
// - The voice (with the method's first argument; the comm rose's "Radio.
//   sendSpottedMessage 1 VTNoVehicleType"): the game's slot 0xd0
//   (0x0042e9d0) names it, then slot 0x50 says it on channel 1 (TCTeam,
//   with its own spam check). The name is the radio.spottedMessage
//   (comp 0xc4b7 +0x74, executor 0x0054fb6d) of the spotted object's
//   Radio component's owner: a soldier's kit (Pac_Recon "sniper_spotted",
//   the other kits "infantry_spotted"), a vehicle's own template
//   (apc_spotted, titan_spotted, heli_spotted ...; 40 templates); an object
//   without one with usePlayerIcon takes its occupants' soldiers' kits';
//   empty or nothing spotted, "spotted". The voice is said even when the
//   spot itself was refused (no object and no point, or the spam check).
struct SpotChoice {
	int player = -1;     // the enemy reported (-1: none)
	uint32_t object = 0; // the spotted object: the vehicle or the soldier
	std::string voice = "spotted";
};
// For the enemy player `enemy` under the crosshair (-1 for none).
SpotChoice spotChoice(const host::HudWorld& world, game::GameWorld& round, int enemy);
// The radio.spottedMessage of a template (its quotes taken off), "" without one.
std::string spottedMessage(const world::ObjectTemplate* t);
// The crosshair's enemy of `viewer` as a joined client sees it (GameWorld::
// viewTarget over the HudWorld's players from `eye` along the unit `dir`
// within `reach`, `cone` its view cosine); -1 for none.
int crosshairEnemy(const host::HudWorld& world, game::GameWorld& round, int viewer, const float eye[3], const float dir[3],
	float reach = 500, float cone = 0.995f, float* point = nullptr);

// Unresolved radio reports (0x007921b2): fixed points, type 3, 12 s.
// Unlike object reports, repeated points are separate entries (0x00790d69).
class MapPointSpots {
public:
	struct Marker { std::string texture; float x, z, left; };
	void add(float x, float z, uint32_t type);
	void tick(float seconds);
	void clear() { m_markers.clear(); }
	const std::vector<Marker>& markers() const { return m_markers; }
private:
	std::vector<Marker> m_markers;
};

// Where a joined game's left click goes (the HUD's input, 0x00754290: the
// pointer's buttons for the HUD's own nodes while playing). Playing (a
// soldier of ours and no spawn screen: a downed soldier's record goes on,
// main.cpp's joinedSpawnScreenShown): the HUD (HudManager::click: the
// roses' entries, the scoreboard, the map's menus); else the spawn screen: a spawn icon picks
// that point locally; elsewhere the HUD receives the click (including DONE).
enum class JoinedClick { Hud, SpawnAt };
inline JoinedClick joinedClick(bool playing, int marker)
{
	if (playing) {
		return JoinedClick::Hud;
	}
	return marker >= 0 ? JoinedClick::SpawnAt : JoinedClick::Hud;
}

} // namespace dice::hfe::menu
