// The player's controls: control maps as the profile's Controls/*.con
// scripts build them (the engine's "ControlMap" console object):
//   ControlMap.create defaultPlayerInputControlMap
//   ControlMap.addKeysToAxisMapping c_PIThrottle IDFKeyboard IDKey_W IDKey_S
//   ControlMap.addKeyToTriggerMapping c_PIUse IDFKeyboard IDKey_E c_CMPushAndHold
//   ControlMap.addButtonToTriggerMapping c_PIFire IDFMouse IDButton_0 c_CMPushAndHold
//   ControlMap.addAxisToTriggerMapping c_PINextItem c_PIPrevItem IDFMouse IDAxis_2
//   ControlMap.addAxisToAxisMapping c_PIMouseLookX IDFMouse IDAxis_0 0
// 2142's own Settings/Controls.con ends the trigger mappings with a repeat
// delay and the binding's slot (0 primary, 1 secondary) instead of BF2's
// c_CMPushAndHold / c_CMNonRepetive:
//   ControlMap.addKeyToTriggerMapping c_PIUse IDFKeyboard IDKey_E 0 0
//   ControlMap.addKeyToTriggerMapping c_PIReload IDFKeyboard IDKey_R 10000 0
//   ControlMap.addKeyToTriggerMapping c_PIAltSprint IDFKeyboard IDKey_W 1000 0
// (10000: once per press, 1000: held from a double tap, 0: while held). Each map binds the player inputs
// (c_PI...) or game inputs (c_GI...) to keys ("IDKey_W"), mouse buttons
// ("IDButton_0") and mouse axes ("IDAxis_2", the wheel). The game switches
// the player map with what the player controls (on foot
// InfantryPlayerInputControlMap, LandPlayerInputControlMap,
// AirPlayerInputControlMap, HelicopterPlayerInputControlMap,
// SeaPlayerInputControlMap); defaultPlayerInputControlMap holds the player
// inputs common to all, defaultGameControlMap the game's (menu, map,
// scoreboard, chat, the commander screen c_GILeader).
//
// Devices are named, not read here: the window answers whether a named
// key or button is down. Joysticks and gamepads are IDFGameController_0..7
// (GameControllers.h): their buttons bind as triggers and key pairs'
// halves, their axes to axis inputs
//   ControlMap.addAxisToAxisMapping c_PIThrottle IDFGameController_0 IDAxis_1 1 0
// (input, device, axis, inverted, slot; read by 0x006802c0: the device's
// axis, negated when inverted).
//
// An input's value (0x00680dc0 for each mapping, 0x00680b00 by its kind):
// an axis input (c_PIYaw..c_PICameraY, numbers 0..7) takes its primary
// mapping, or the secondary one while the primary is at rest (|v| under
// 0.0001 and the secondary's above); a trigger is down while either is.
// Keys and buttons on an axis ramp (0x00680990): while the first key is
// held the value rises by the frame's time over the map's +0x40, while
// only the second is held it falls by as much, and with neither it goes
// back towards 0 by the time over +0x44, within -1..1 (both 0.001 s, set
// by the map's slots 23 and 24, which no console method or script calls:
// a key reaches 1 in a millisecond). A POV hat on an axis pair (kind 4,
// 0x006807f0) ramps the same way towards its direction: the X input by the
// sine of the hat's angle, the Y input by minus its cosine (up is -1),
// past +-0.001; it is made by the map's slot 12 (0x00682db0), which no
// console method or script reaches either (the profile writer skips it).
#pragma once

#include <functional>
#include <cmath>
#include <algorithm>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace dice::hfe {
class Console;
}

namespace dice::hfe::input {

// DirectInput numbers the right button before the middle button; SDL does
// the reverse. Keep this translation shared with input regression tests.
constexpr int sdlMouseButton(int directInputButton)
{
	return directInputButton == 1 ? 3 : directInputButton == 2 ? 2 : directInputButton + 1;
}

// SDL trackpads report fractional wheel steps; retain them across events.
class WheelSteps {
public:
	int add(float delta) {
		m_pending += delta;
		const int steps = static_cast<int>(m_pending);
		m_pending -= static_cast<float>(steps);
		return steps;
	}
private:
	float m_pending = 0;
};

// Flash list rows are discrete. Trackpad acceleration must not turn one
// event into dozens of rows, or queue momentum after the gesture stops.
class MenuWheelSteps {
public:
	int add(float delta) {
		if (delta == 0) return 0;
		const int direction = delta > 0 ? 1 : -1;
		if (direction != m_direction) m_pending = 0;
		m_direction = direction;
		m_pending = std::clamp(m_pending + std::clamp(delta, -1.0f, 1.0f), -1.0f, 1.0f);
		if (std::abs(m_pending) < 0.9999f) return 0;
		m_pending = 0;
		return direction;
	}
private:
	float m_pending = 0;
	int m_direction = 0;
};

// The wheel in play: whole notches only (a trackpad's small or accelerated
// events must not step the item list every frame they touch), summed over
// the frame; the frame's sign presses c_PINextItem / c_PIPrevItem.
class PlayWheel {
public:
	void add(float delta) { m_frame += m_steps.add(delta); }
	float take() { return std::exchange(m_frame, 0.0f); }
private:
	MenuWheelSteps m_steps;
	float m_frame = 0;
};

// One binding of a player input.
struct Binding {
	enum class Kind { Key, Button, Axis, Pov } kind = Kind::Key;
	std::string device;  // "IDFKeyboard", "IDFMouse"
	std::string control; // "IDKey_W", "IDButton_0", "IDAxis_2"
	float sign = 1;      // a key pair's halves: +1 the first key, -1 the second
	bool hold = true;    // while held (c_CMPushAndHold, delay 0), else once per press
	int slot = 0;        // 0 primary, 1 secondary
	// A POV hat on an axis (Kind::Pov; control "IDPov_<n>"): true for the
	// X input (the angle's sine), false for the Y input (minus its cosine).
	bool povX = false;
	bool doubleTap = false; // c_CMDoubleTap, delay 1000 (then `hold` is false)
	// A trigger's state between ticks (ControlMaps::tick; the mapping's +0x18 and +0x20):
	// the ticks since its last press, the key then, and whether the trigger is on.
	static constexpr int kLongAgo = 1000;
	mutable int ticksSincePress = kLongAgo;
	mutable bool wasDown = false, on = false;
};

class ControlMaps {
public:
	bool hasBinding(const std::string& map, const std::string& input) const { return bindings(map, input) != nullptr; }
	// Whether a mouse wheel turn of `amount` (positive up) presses the axis-to-trigger input (IDAxis_2: the
	// first name of addAxisToTriggerMapping for up, the second for down). Looked up like value(): the
	// player map, then defaultPlayerInputControlMap, where the shipped Controls.con binds c_PINextItem.
	bool wheelPresses(const std::string& map, const std::string& input, float amount) const;
	// Maps by name, each from a player input (c_PIThrottle) to its bindings.
	using Map = std::map<std::string, std::vector<Binding>>;

	Map& create(const std::string& name);
	const Map* find(const std::string& name) const;
	const std::map<std::string, Map>& maps() const { return m_maps; }
	// The map the next mappings go to (the last created, or setActive's).
	Map* current() { return m_current; }
	void setActive(const std::string& name);
	// No maps (before another profile's Controls.con runs).
	void clear()
	{
		m_maps.clear();
		m_settings.clear();
		m_ramps.clear();
		m_current = nullptr;
		m_currentName.clear();
	}
	const std::string& currentName() const { return m_currentName; }

	// A map's own settings (the control map object's +0x4c..+0x6c, written
	// by 0x00680f90 when not at their defaults): ControlMap.invertMouse,
	// mouseSensitivity (0..10, 0x006802a0), keyboardSensitivity (the
	// keys-to-axis ramp), setYawFactor and setPitchFactor (the mouse's X
	// and Y scaled by their ratio, 0x006802c0).
	struct MapSettings {
		bool invertMouse = false;
		float mouseSensitivity = 1;
		float keyboardSensitivity = 0.1f;
		float yawFactor = 1, pitchFactor = 1;
		// The keys' ramp (0x00680990): seconds from 0 to 1 while a key is
		// held (+0x40) and back to 0 once released (+0x44).
		float rampUp = 0.001f, rampDown = 0.001f;
	};
	MapSettings& settings(const std::string& map) { return m_settings[map]; }
	MapSettings settingsOf(const std::string& map) const
	{
		const auto it = m_settings.find(map);
		return it == m_settings.end() ? MapSettings() : it->second;
	}

	// An input's value in a map, else in the common maps (player inputs
	// in defaultPlayerInputControlMap, game inputs in
	// defaultGameControlMap): an axis from
	// its keys (-1..1), a trigger 1 while one of its keys/buttons is down.
	// `down` tells whether a named key or button is pressed.
	// Only keyboard and mouse bindings are asked (`down` names no device).
	using IsDown = std::function<bool(const std::string& control)>;
	float value(const std::string& map, const std::string& input, const IsDown& down) const;
	bool pressed(const std::string& map, const std::string& input, const IsDown& down) const
	{
		return value(map, input, down) != 0;
	}
	// Every device: `down` for keys and buttons, `axis` for an axis
	// binding's value (-1..1, before its inversion; mouse axes are the
	// window's own and may answer 0).
	struct Source {
		std::function<bool(const Binding&)> down;
		std::function<float(const Binding&)> axis;
		// A POV hat's angle in hundredths of a degree (-1 centred; the
		// device's slot 0x6c).
		std::function<int(const Binding&)> pov;
		// The frame's time for the ramps (0: no ramp, keys answer -1..1 at
		// once and the ramps keep their state).
		float seconds = 0;
	};
	float value(const std::string& map, const std::string& input, const Source& source) const;
	bool pressed(const std::string& map, const std::string& input, const Source& source) const
	{
		return value(map, input, source) != 0;
	}

	// The triggers with a delay, once a game tick (the
	// engine updates every map each tick, 0x00680dc0 -> 0x006803f0): 10000
	// is on for the tick of the press; 1000 from a press within the window
	// of the one before (a keyboard's 0.2 s, the map's +0x48; other devices'
	// 0.1 s, 0x0098eae0) until the key is let go.
	void tick(const Source& source) const;
	// A trigger as the last tick left it (delay 0: while held).
	bool triggered(const std::string& map, const std::string& input, const Source& source) const;
	// The keys go to a menu or the chat: the taps are forgotten, and a key still
	// down has to be let go first.
	void resetTriggers() const;

	// A POV hat on two axis inputs (the map's slot 12, 0x00682db0): its X
	// to `inputX`, its Y to `inputY` ("" for none), negated when inverted.
	void addPovToAxisMapping(const std::string& map, const std::string& inputX, const std::string& inputY,
		const std::string& device, int pov, bool inverted, int slot = 0);
	// Whether an input is one of the axes (c_PIYaw..c_PICameraY).
	static bool isAxisInput(const std::string& input);

	// The control a player input is bound to first ("IDKey_E"; "" for
	// none), for the controls page (ControlSettings.getMappedString).
	std::string firstControl(const std::string& map, const std::string& input) const;
	// Rebinds a trigger input's primary binding to one key or button.
	void rebind(const std::string& map, const std::string& input, const std::string& control)
	{
		bind(map, input, control, 0, 1);
	}
	// Binds a key or button to an input's slot (0 primary, 1 secondary) and
	// side (a key pair's -1 half), replacing what was there
	// (ControlSettings.mapInput). A key on a player map's primary forward
	// goes on c_PIAltSprint too, as a double tap (0x00693bc3).
	void bind(const std::string& map, const std::string& input, const std::string& control, int slot, float sign);
	// The same on a named device: a game controller's button
	// ("IDFGameController_0", "IDButton_3") or axis ("IDAxis_1", bound as
	// an axis mapping, inverted when `sign` is -1).
	void bind(const std::string& map, const std::string& input, const std::string& device, const std::string& control,
		int slot, float sign);
	// The localization key the controls page shows for a binding
	// (0x00498750: "CONTROLLER_IDKey_W", "CONTROLLER_IDFMouse_IDButton_0",
	// "CONTROLLER_IDFGameController_IDAxis_1").
	static std::string displayKey(const Binding& binding);
	// Text with its "#PISprint#" and "#GIYes#" put as the keys bound to
	// them (0x00752b70, which the help pop-ups' and the HUD's strings go
	// through; 0x00753060 is its twin for the localized wide strings): #PI<input># from `playerMap` (the player's map, else
	// defaultPlayerInputControlMap), #GI<input># from
	// defaultGameControlMap, the primary key; "_2" after the name (#PIYaw_2#)
	// is the axis' negative key. The key's CONTROLLER_ text is localized;
	// one the localizer doesn't know shows without its IDKey_ part, and a
	// name with no key keeps the text as it was.
	std::string withKeyNames(const std::string& text, const std::function<std::string(const std::string&)>& localize,
		const std::string& playerMap = kInfantry) const;
	// All maps as the scripts that build them (2142's format), to keep
	// rebound keys between runs.
	std::string script() const;

	// The binding in a slot and side, if any (an axis binding answers
	// either side).
	const Binding* binding(const std::string& map, const std::string& input, int slot, float sign) const;

	static constexpr const char* kGame = "defaultGameControlMap";
	static constexpr const char* kPlayer = "defaultPlayerInputControlMap";
	static constexpr const char* kInfantry = "InfantryPlayerInputControlMap";
	static constexpr const char* kLand = "LandPlayerInputControlMap";
	static constexpr const char* kAir = "AirPlayerInputControlMap";
	static constexpr const char* kHelicopter = "HelicopterPlayerInputControlMap";
	static constexpr const char* kSea = "SeaPlayerInputControlMap";
	// The player's map: the infantry one on foot, in a vehicle (any seat)
	// the map of its root's vehicleCategory (VCLand, VCSea, VCAir,
	// VCHelicopter; the land one for none), as the input manager holds it
	// (DAT_00a0f7c8 slot 0x48, which 0x00752b70's #PI keys read too).
	static const char* playerMapFor(bool inVehicle, const std::string& vehicleCategory);

private:
	const std::vector<Binding>* bindings(const std::string& map, const std::string& input,
		const std::string** found = nullptr) const;
	float slotValue(const std::string& map, const std::string& input, const std::vector<Binding>& list, int slot,
		const Source& source) const;
	// The ramps' values (the mapping's +0x40) by map, input and slot.
	mutable std::map<std::string, float> m_ramps;
	std::map<std::string, Map> m_maps;
	std::map<std::string, MapSettings> m_settings;
	Map* m_current = nullptr;
	std::string m_currentName;
};

// The engine's number of an input constant ("c_PIFire"; -1 for none),
// and the player (c_PI) or game (c_GI) input of a number.
int inputNumber(const std::string& name);
std::string inputNamed(int number, bool player);

// ControlMap.create and the ControlMap.add*Mapping methods into `maps`.
void registerControlMapConsoleMethods(Console& console, ControlMaps& maps);

} // namespace dice::hfe::input
