// The HUD's alerts: the vehicles' missile and mine warnings (the WarningHud
// template component), the help pop-ups (HelpHud, GameLogic.messages.
// addHelpMessage, GeneralSettings.setHelpPopups) and the supply sounds
// (AbilityHud).
//
// Warnings. ObjectTemplate.warningHud.setWarningType <TargetType> <bool>,
// setWarningIcon <TargetType> <texture>, setFirstWarningSound and
// setSecondWarningSound <TargetType> <sound> (the WarningHud component,
// class id 0xc4f6; its console methods from 0x0055a940, 8 target types of
// 0x1c bytes each, written back by 0x00639a40) say what a vehicle warns of.
// The HUD's event 0x2f (0x007a2100, case 0x2f) is a guided projectile's lock
// on the player's vehicle: for a target type the vehicle warns of (TTUnique
// also when TTLaser is on), the component's warning sound (slot 0x3c: 1 the
// first, 2 the second) starts, WarningIconShow comes on and WarningIconPath
// is that type's icon; the projectiles warning are kept in a set (+0x2c0),
// and when the last one lets go (its event's id -1) the sound stops (0) and
// WarningIconShow goes off. Here the game's projectiles locked on the
// vehicle (GameWorld::projectiles, lockedOn) make those events each frame:
// the first warning while a seeker has locked but is not yet chasing (its
// tracking delay), the second once it chases.
//
// Help. A HelpHud's helpStringKey (helpHud.*, class id 0xc4fa, 15
// properties from 0x0055b355) shows when the player takes the weapon or
// vehicle that has it, its lowArmorHelpStringKey when that vehicle's armour
// falls below 0.3 of its maximum (0x00646cb0 case 0x3a), the closeToHelpStringKey{Friendly,Enemy,
// Neutral} when the player comes within closeToDistance of an object that
// has them. Showing (the HUD manager's slot 0x94, 0x0074f2b0) puts the text
// in IngameHelpString, IngameHelpShow on and a timer (+0x238) that the HUD
// manager's update counts down (0x007539c0) before IngameHelpShow goes off.
// The voice: the template's matching help sound key (helpSoundKey,
// lowArmorHelpSoundKey, closeToHelpSoundKey*) goes to the voice hook, the
// sound layer's VoiceMessages::playHelp (gameLogic.messages.addHelpMessage
// <key> <file>, Sound/VoiceMessages_Help.con, keeps the Help_VO files
// there, 0x004d8e40 / 0x004d8280). GeneralSettings.setHelpPopups 0 turns
// the pop-ups off. Each key shows once a round, and once ever: a key shown
// goes to GeneralSettings' played list (0x00645c10 → GeneralSettings slot
// 0x174, GeneralSettings.setPlayedVOHelp, saved in General.con) and a key
// on it (slot 0x178, 0x00645cc0) never shows again.
//
// The help manager (BF2142.exe's per-player helper, the player's +700;
// built by 0x00645d40, ticked by 0x00649d80 from the player's update): 83
// messages (+0x208 + i x 0x1c: HUD_HELP_PLAYER_CONTROLS_*, the squads', the
// commander's tools...), each with a limit of the profile's play time (+0xa8
// + i x 4, seconds; LocalProfileManager slot 0xe0) past which it no longer
// applies and an "event only" flag (+0x53 + i: shown by the game's own
// events, not by the tick). Round start (0x006467f0) marks done those
// already played or past their limit. While the round plays (game logic
// slot 0x164 == 1) the tick waits until 10 s (+0x1f8) have passed since
// the last message, then tries the messages in order (each at most once a
// tick, 0x00645c70) and shows the first whose condition holds (0x00646cb0:
// the menu state, on foot, alive, squad, commander screen, round time...):
// the text for 9 s (HUD manager slot 0x94, 9.0) and its voice. The
// template help keys are among its messages: 0x3a low armour (the armour's
// share below 0.3), 0x3b low ammunition (a kit weapon's rounds below 0.3 of
// a magazine: helpHud.lowAmmoHelpStringKey / lowAmmoHelpSoundKey), 0x50 the
// weapon in hand's help while its HUD shows guiIndex and its alt help
// (altHelpStringKey / altHelpSoundKey) while it shows altGuiIndex (zoomed),
// 0x51 the vehicle's help.
//
// Supply sounds. abilityHud.healingSound, repairingSound and ammoSound
// (class id 0xc4f2, from 0x0055a41f) are the sounds the player's soldier
// or vehicle plays while it is healed, repaired or rearmed.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace dice::hfe {
class Console;
namespace game {
class GameWorld;
}
namespace hud {
class HudManager;
}
namespace world {
class Object;
class ObjectTemplate;
class ObjectTemplateManager;
} // namespace world
} // namespace dice::hfe

namespace dice::hfe::menu {

// TargetType (0x004daf00): TTNone 0, TTLaser 1, TTHeat 2, TTMagnet 3,
// TTUnique 4, TTBeacon 5, TTDecoy 6, TTPod 7; -1 for none of them.
int targetTypeIndex(const std::string& name);
const char* targetTypeName(int index);

// ObjectTemplate.warningHud.* (kept on the template's settings as
// "warningHud.<TargetType>.warn" / ".icon" / ".firstSound" /
// ".secondSound").
void registerWarningHudMethods(Console& console, world::ObjectTemplateManager& templates);

// A vehicle template's warning for a target type (WarningHud's 0x1c
// bytes a type).
struct Warning {
	bool warns = false;
	std::string icon;
	std::string firstSound, secondSound;
};
Warning warningFor(const world::ObjectTemplate& vehicle, int targetType);

// The close-to indications' HUD side (the HUD's handlers of events
// 0x3e / 0x3f, 0x007a2100 and 0x007c1d70, for the local player only;
// GameWorld::CloseToEvent): 0x0079a0e0 sets CloseToObject<type> to 1 on
// 0x3e or 0 on 0x3f; type -1 sets CloseToObject0, 1, ... in turn for as
// long as the variable exists (here the first 16).
void closeToObject(hud::HudManager& hud, int type, bool on);

class WarningHud {
public:
	struct Seeker {
		uint32_t id = 0;       // the projectile or the locking launcher
		int targetType = 0;    // its seek's TargetType
		bool chasing = false;  // a round past its tracking delay: the second warning
	};
	// The warning sounds: start (true) or stop (false) a sound by name.
	using SoundHook = std::function<void(const std::string& sound, bool start)>;
	void setSoundHook(SoundHook hook) { m_sound = std::move(hook); }

	// One frame: the player's vehicle's template (nullptr on foot) and the
	// projectiles locked on it.
	void update(hud::HudManager& hud, const world::ObjectTemplate* vehicle, const std::vector<Seeker>& seekers);
	// What the game logic's slot 0x9c sends the vehicle as event 0x2f: an
	// enemy launcher tracking or locked on it, the first warning
	// (0x005f63e0 -> 0x005f5df0, its +0x55 always set); a round locked on
	// it (0x005ebd10), the first in its tracking delay and the second once
	// it chases (that split is the rewrite's). None on foot (nullptr).
	static std::vector<Seeker> seekersOn(const game::GameWorld& world, const world::Object* vehicle);
	bool warning() const { return !m_warning.empty(); }
	const std::string& playing() const { return m_playing; }

private:
	void play(const std::string& sound);
	std::set<uint32_t> m_warning; // +0x2c0
	std::string m_playing;
	SoundHook m_sound;
};

class HelpPopups {
public:
	// GeneralSettings.setHelpPopups.
	void bind(Console& console);
	void setEnabled(bool enabled) { m_enabled = enabled; }
	bool enabled() const { return m_enabled; }
	void setLocalizer(std::function<std::string(const std::string&)> localize) { m_localize = std::move(localize); }
	// The help voice: its sound key (for the sound layer's playHelp).
	void setVoiceHook(std::function<void(const std::string& key)> hook) { m_voiceHook = std::move(hook); }

	// What the player has this frame.
	struct Context {
		const world::ObjectTemplate* vehicle = nullptr; // entered
		const world::ObjectTemplate* weapon = nullptr;  // in hand (on foot)
		float vehicleHitPoints = 0;                     // the vehicle's armour left
		float vehicleShare = 1;                         // its share of the maximum
		bool zoomed = false;                            // the weapon shows its altGuiIndex
		// The kit's weapons and their magazines' share (rounds / magSize).
		struct Ammo {
			const world::ObjectTemplate* weapon = nullptr;
			float share = 1;
		};
		std::vector<Ammo> ammo;
		// For the help manager's messages.
		bool playing = false;     // the round runs (game logic slot 0x164 == 1)
		bool onFoot = false;      // the player controls his soldier (+0x205)
		bool alive = false;       // player slot 0x74
		bool manDown = false;
		bool inVehicle = false;
		bool spawnScreen = false; // the HUD's menu state 1
		bool menuOpen = false;    // any other menu state (the scoreboard, the maps, the roses)
		bool commanderScreen = false; // HUD manager slot 0x234
		int squad = 0;            // player slot 0x120
		bool squadLeader = false; // slot 0x150
		bool commander = false;   // slot 0x128
		float roundTime = 0;      // 0x00666070
		float playTime = 0;       // the profile's (seconds)
		int menuState = 0;        // the HUD manager's (slot 0x228): 1 kits, 0x12 / 0x13 the members
		bool parachute = false;   // descending under a parachute
		bool ladderNear = false;  // a ladder within 3 m
		bool vehicleNear = false; // an empty vehicle to enter within reach
		// The controlled object's vehicleHud.standardHelpEnabled (block
		// +0xbb, menu::standardHelpEnabled): the enter (0x47) and exit
		// (0x48) messages need it.
		bool standardHelp = true;
		int teamSquads = 0;       // the team's squads (the game manager's slot 0xa4)
		// The objects near the player with closeTo keys: their template, the
		// distance and whose (1 the player's team, 2 the enemy, 0 neutral).
		struct Near {
			const world::ObjectTemplate* object = nullptr;
			float distance = 0;
			int side = 0;
		};
		std::vector<Near> nearby;
	};
	void update(hud::HudManager& hud, const Context& context, float seconds);
	// Shows a help key's text (and plays its voice, `sound`, or the key
	// itself) unless help is off or it was shown already; true when it
	// shows.
	bool show(hud::HudManager& hud, const std::string& key, const std::string& sound = {});
	// IngameHelp.showIngameHelp <text> <seconds> (0x00777cf1 → the HUD
	// manager's slot 0x98 → 0x94, 0x0074f2b0): the text as given for that
	// long; empty text or no time hides it.
	void showText(hud::HudManager& hud, const std::string& text, float seconds);
	void reset()
	{
		m_shown.clear();
		m_tutorialDone.fill(false);
		m_tutorialStarted = false;
		m_eventFlagsSet = false;
	}
	static constexpr float kShowSeconds = 9; // the help manager's (0x00646cb0 hands slot 0x94 9.0)
	// GeneralSettings' played help keys (setPlayedVOHelp), and the hook
	// that records a new one (runs the console line).
	std::function<void(const std::string& key)> onPlayed;
	bool played(const std::string& key) const;
	// The help manager's messages (0x00645d40).
	struct Tutorial {
		const char* key;   // "" for the unused ones
		float limit;       // profile play time (s) past which it is done; 0 none
		bool eventOnly;    // +0x53 + i
		int condition;     // see HudAlerts.cpp (0 never by the tick)
		const char* voice; // its VO ("" the key's own)
	};
	static const Tutorial kTutorials[83];
	// The tick (0x00649d80); true when a message shows.
	bool tutorial(hud::HudManager& hud, const Context& context, float seconds);
	// The HUD manager's slots 0x128 / 0x12c (0x00751540 / 0x00751580): a
	// game event lets the tick show an event-only message (its flag
	// +0x53 + i cleared) or takes that back; nothing for a message done.
	void enableTutorial(int index);
	void disableTutorial(int index);

private:
	bool tutorialHolds(int index, const Context& context) const;
	void startEventFlags();
	std::array<bool, 83> m_eventOnly {}; // +0x53 + i
	bool m_eventFlagsSet = false;
	std::set<std::string> m_shown;
	std::set<std::string> m_played;
	std::array<bool, 83> m_tutorialDone {};
	bool m_tutorialStarted = false;
	bool m_tutorialShowing = false; // +500
	float m_sinceTutorial = 0;      // +0x1fc
	const world::ObjectTemplate* m_zoomedWeapon = nullptr;
	bool m_lowAmmoShown = false;
	bool m_enabled = true;
	float m_timer = 0;
	const world::ObjectTemplate* m_vehicle = nullptr;
	const world::ObjectTemplate* m_weapon = nullptr;
	bool m_lowArmorShown = false;
	std::function<std::string(const std::string&)> m_localize;
	std::function<void(const std::string&)> m_voiceHook;
};

// AbilityHud's sound for what the player receives (0 heal, 1 repair, 2
// ammo); "" when the template has none.
std::string abilitySound(const world::ObjectTemplate& receiver, int what);

// enhanced.squadItemHints (not retail): the help line's text for a weapon
// key that took nothing because of the squad. Retail is silent for a
// squad leader's item when the player leads no squad (mayUseWeapon), and
// has no string for it: the text is ours. A squad too small for the item
// gets the retail help text 0x52 (HUD_HELP_WORLD_PLAYER_Squadleader_
// inventory_selectunlock, which retail shows once, with help on, to a squad
// leader) and the squad's count against the item's need, "(1/2)".
// `localize` gives a string id's text (the id itself when it has none).
std::string squadItemRefusal(bool leaderOnly, bool inSquad, int members, int needed,
	const std::function<std::string(const std::string&)>& localize);
constexpr float kSquadItemHintSeconds = 4;

// The dog tags. A knife kill's tag is the stats script's
// (python/bf2/stats/stats.py, onPlayerKilled: a kill whose weapon's type is
// WEAPON_TYPE_KNIFE, "knife" / "knife_unlock", counts in the attacker's
// stats.dogTags and calls sendGameEvent(attacker, 19, victim.index)):
// host.sgl_sendGameLogicEvent (0x00567d40; its tuple's items 0, 1, 2 the
// player, the event, the data) posts the game category's message 0x13
// (ECGameLogicGLDogTag, 4 bytes: the victim) to the attacker's connection
// (the game's slot 0x98). Its handler (0x004cbea0, category 0 id 0x13), on
// a machine with a screen (0x0042b800) and a local player, posts the HUD
// event 2/0x28 with the victim and, unless it is the server (slot 0x144),
// counts the tag in the local player's map (his slot 0x1a8 object's +0x64,
// 0x005a5f70: victim -> tags; no reader of it was found). The HUD's event
// 0x28 (0x00756b60's case, at 0x00758980) plays the menu sound "dogtag"
// (DAT_00b43878 slot 0x2c, which no shipped MenuSounds.con adds: silent)
// and calls the HUD manager's
// slot 0x9c (0x0074f0d0) with the victim's name and 5 s: ShowMedalIcon and
// ShowRankUpIcon off when on, ShowDogTagMessage on, DogTagMessage the
// HUD_DOG_TAG_MESSAGE text with #PLAYER# the name, and the timer (+0x254)
// that the HUD manager's update (0x007c8c30) counts down to slot 0x9c with
// no time: ShowDogTagMessage off (HudElementsActionIcons.con's DogTagArea,
// large_dogtag.tga and the text).
class DogTags {
public:
	void setLocalizer(std::function<std::string(const std::string&)> localize) { m_localize = std::move(localize); }
	// The event 0x13 for the local player: the victim's id and name.
	void collect(hud::HudManager& hud, int victim, const std::string& name, bool server);
	// 0x0074f0d0.
	void show(hud::HudManager& hud, const std::string& name, float seconds);
	void tick(hud::HudManager& hud, float seconds);
	int tags(int victim) const
	{
		const auto it = m_tags.find(victim);
		return it != m_tags.end() ? it->second : 0;
	}

private:
	std::function<std::string(const std::string&)> m_localize;
	float m_left = 0;            // +0x254
	std::map<int, int> m_tags;   // the local player's, victim -> tags
};

// The radio's lines (0x0042e0c0 → 0x0042d7f0 → 0x0042bef0). A text id
// holding "_important" (DAT_0091e75c, std::string::find, 0x0042e537) is
// one line, the id's text as the important message (0x0042bef0's kind 4).
// Any other id is first, when the strings have "<id>_important" (the
// HUD's slot 0x38, 0x0074e430, localizes it and differs from slot 0x54,
// 0x0074e530, the bare key widened), that text as the important message
// (kind 4), then the id's own text in the chat (the message's kind). The
// 49 shipped "_important" rows go with the Titans' automatic voices'
// ids, "AUTO_TITAN_C_shields25" with "AUTO_TITAN_C_shields25_important"
// ("Our Titan Shield: 25%") over "Our Titan shield is down by three
// quarters!"). `find` is the strings' lookup (null when missing).
struct RadioTextLines {
	std::string important; // the important message's text, "" none
	bool chat = true;      // the id's own line
};
RadioTextLines radioTextLines(const std::string& id, const std::function<const std::string*(const std::string&)>& find);

// The important message: the HUD manager's slot 0x80 (0x0074ec50), from
// 0x0042bef0's kind 4 with 5 s (0x40a00000): with a time over 0 the text
// to HudInformationLayer's ImportantMessage (DAT_00a0f79c slot 0x68,
// 0x0044e240: +0xa8, registered by 0x0044f1a0), ShowImportantMessage on
// and the timer (+0x240), which the HUD manager's update (0x007c8c30)
// counts down to ShowImportantMessage off; with none, off at once.
// HudElementsGameInfo.con's ImportantMessage node shows it.
class ImportantMessage {
public:
	void show(hud::HudManager& hud, const std::string& text, float seconds);
	void tick(hud::HudManager& hud, float seconds);

private:
	float m_left = 0; // +0x240
};

} // namespace dice::hfe::menu
