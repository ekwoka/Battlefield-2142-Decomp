// The control maps (Input/ControlMap.h): both script formats, the common
// maps behind a player map, rebinding, and (with $BF2142_GAME_DIR) the
// shipped Settings/Controls.con.
#include "Console/Console.h"
#include "IO/File/FileManager.h"
#include "Input/ControlMap.h"
#include "TestMain.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>

using namespace dice::hfe;

namespace {

input::ControlMaps::IsDown pressedKeys(std::set<std::string> keys)
{
	return [keys](const std::string& control) { return keys.count(control) != 0; };
}

// c_PIAltSprint of the infantry map over a row of key states ('1' down),
// `step` game ticks each (as the last of them has it).
std::string altSprint(const input::ControlMaps& maps, const std::string& keys, int step = 1)
{
	std::string on;
	for (const char key : keys) {
		input::ControlMaps::Source source;
		source.down = [key](const input::Binding&) { return key == '1'; };
		for (int i = 0; i < step; ++i) {
			maps.tick(source);
		}
		on += maps.triggered(input::ControlMaps::kInfantry, "c_PIAltSprint", source) ? '1' : '0';
	}
	return on;
}

void runLines(input::ControlMaps& maps, const std::string& script)
{
	Console console;
	input::registerControlMapConsoleMethods(console, maps);
	std::string out;
	for (size_t start = 0; start < script.size();) {
		const size_t end = std::min(script.find('\n', start), script.size());
		CHECK(console.execute(script.substr(start, end - start), out, ConsoleAccess::Anyone) != ConsoleResult::Error);
		start = end + 1;
	}
}

// The maps of a c_PIAltSprint line's tail ("IDFKeyboard IDKey_W 1000 0").
input::ControlMaps altSprintOn(const std::string& tail)
{
	input::ControlMaps maps;
	runLines(maps, "ControlMap.create InfantryPlayerInputControlMap\nControlMap.add" +
		std::string(tail.find("IDButton_") != std::string::npos ? "Button" : "Key") + "ToTriggerMapping c_PIAltSprint " + tail);
	return maps;
}

bool near(float a, float b) { return std::fabs(a - b) < 1e-4f; }

} // namespace

TEST(ControlMap_Formats)
{
	Console console;
	input::ControlMaps maps;
	input::registerControlMapConsoleMethods(console, maps);
	std::string out;
	for (const char* line : {
			 // BF2's profile format
			 "ControlMap.create defaultPlayerInputControlMap",
			 "ControlMap.addKeyToTriggerMapping c_PIUse IDFKeyboard IDKey_E c_CMPushAndHold",
			 "ControlMap.addAxisToTriggerMapping c_PINextItem c_PIPrevItem IDFMouse IDAxis_2",
			 // 2142's: repeat delay and slot
			 "ControlMap.create InfantryPlayerInputControlMap",
			 "ControlMap.addKeysToAxisMapping c_PIThrottle IDFKeyboard IDKey_W IDKey_S 0",
			 "ControlMap.addButtonToTriggerMapping c_PIFire IDFMouse IDButton_0 0 0",
			 "ControlMap.addKeyToTriggerMapping c_PIReload IDFKeyboard IDKey_R 10000 0",
			 "ControlMap.addKeyToTriggerMapping c_PILie IDFKeyboard IDKey_Z 0 0",
			 "ControlMap.addButtonToTriggerMapping c_PILie IDFMouse IDButton_3 0 1",
			 "ControlMap.create defaultGameControlMap",
			 "ControlMap.addKeyToTriggerMapping c_GILeader IDFKeyboard IDKey_Capital 10000 0",
		 }) {
		const bool ok = console.execute(line, out, ConsoleAccess::Anyone) != ConsoleResult::Error;
		if (!ok) {
			std::fprintf(stderr, "  %s: %s\n", line, out.c_str());
		}
		CHECK(ok);
	}
	const std::string infantry = input::ControlMaps::kInfantry;
	CHECK(maps.value(infantry, "c_PIThrottle", pressedKeys({"IDKey_W"})) == 1);
	CHECK(maps.value(infantry, "c_PIThrottle", pressedKeys({"IDKey_S"})) == -1);
	// Both keys: the first one wins (0x00680990 tests it first).
	CHECK(maps.value(infantry, "c_PIThrottle", pressedKeys({"IDKey_W", "IDKey_S"})) == 1);
	CHECK(maps.pressed(infantry, "c_PIFire", pressedKeys({"IDButton_0"})));
	// From the common maps.
	CHECK(maps.pressed(infantry, "c_PIUse", pressedKeys({"IDKey_E"})));
	CHECK(maps.pressed(infantry, "c_GILeader", pressedKeys({"IDKey_Capital"})));
	CHECK(!maps.pressed(infantry, "c_PIUse", pressedKeys({"IDKey_Q"})));
	// Hold and once-per-press, slots.
	const auto& lie = maps.find(infantry)->at("c_PILie");
	CHECK(lie.size() == 2 && lie[0].hold && lie[1].slot == 1);
	CHECK(!maps.find(infantry)->at("c_PIReload")[0].hold);
	CHECK(maps.firstControl(infantry, "c_PILie") == "IDKey_Z");
	// Rebinding the primary keeps the secondary.
	maps.rebind(infantry, "c_PILie", "IDKey_X");
	CHECK(maps.firstControl(infantry, "c_PILie") == "IDKey_X");
	CHECK(maps.pressed(infantry, "c_PILie", pressedKeys({"IDButton_3"})));
	CHECK(!maps.pressed(infantry, "c_PILie", pressedKeys({"IDKey_Z"})));
}

// The keys' ramp on an axis (0x00680990), the primary-or-secondary rule
// (0x00680dc0) and a POV hat on an axis pair (0x006807f0).
TEST(ControlMap_RampAndPov)
{
	Console console;
	input::ControlMaps maps;
	input::registerControlMapConsoleMethods(console, maps);
	std::string out;
	for (const char* line : {
			 "ControlMap.create AirPlayerInputControlMap",
			 "ControlMap.addKeysToAxisMapping c_PIRoll IDFKeyboard IDKey_D IDKey_A 0",
			 "ControlMap.addAxisToAxisMapping c_PIRoll IDFGameController_0 IDAxis_0 0 1",
		 }) {
		CHECK(console.execute(line, out, ConsoleAccess::Anyone) != ConsoleResult::Error);
	}
	const std::string air = input::ControlMaps::kAir;
	std::set<std::string> keys;
	float stick = 0;
	int hat = -1;
	input::ControlMaps::Source source;
	source.down = [&keys](const input::Binding& b) { return keys.count(b.control) != 0; };
	source.axis = [&stick](const input::Binding&) { return stick; };
	source.pov = [&hat](const input::Binding&) { return hat; };
	// With the default 0.001 s a frame's time takes a key to its end.
	source.seconds = 1.0f / 60.0f;
	keys = {"IDKey_D"};
	CHECK(maps.value(air, "c_PIRoll", source) == 1);
	keys.clear();
	CHECK(maps.value(air, "c_PIRoll", source) == 0);
	// A slower ramp: 0.5 s up, 0.25 s back.
	maps.settings(air).rampUp = 0.5f;
	maps.settings(air).rampDown = 0.25f;
	source.seconds = 0.1f;
	keys = {"IDKey_A"};
	CHECK(near(maps.value(air, "c_PIRoll", source), -0.2f));
	CHECK(near(maps.value(air, "c_PIRoll", source), -0.4f));
	keys.clear();
	CHECK(near(maps.value(air, "c_PIRoll", source), 0.0f));
	// The primary at rest: the secondary (the stick) counts; the keys win
	// once they move the value.
	maps.settings(air).rampUp = maps.settings(air).rampDown = 0.001f;
	stick = 0.7f;
	CHECK(near(maps.value(air, "c_PIRoll", source), 0.7f));
	keys = {"IDKey_A"};
	CHECK(maps.value(air, "c_PIRoll", source) == -1);
	keys.clear();
	stick = 0;
	// The hat on pitch and roll: right is roll +1, up is pitch -1, the
	// diagonal both.
	maps.addPovToAxisMapping(air, "c_PIRoll", "c_PIPitch", "IDFGameController_0", 0, false, 1);
	hat = 9000;
	CHECK(maps.value(air, "c_PIRoll", source) == 1);
	CHECK(maps.value(air, "c_PIPitch", source) == 0);
	hat = 0;
	CHECK(maps.value(air, "c_PIPitch", source) == -1);
	hat = 22500; // down-left
	CHECK(maps.value(air, "c_PIRoll", source) == -1);
	CHECK(maps.value(air, "c_PIPitch", source) == 1);
	hat = -1;
	CHECK(maps.value(air, "c_PIRoll", source) == 0);
	// Not written back (the profile writer has no POV mapping).
	CHECK(maps.script().find("IDPov_") == std::string::npos);
}

TEST(ControlMap_Shipped)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	io::FileManager files;
	files.setRootPath(gameDir);
	files.addSearchPath("mods/bf2142");
	Console console(&files);
	input::ControlMaps maps;
	input::registerControlMapConsoleMethods(console, maps);
	std::string out;
	CHECK(console.run("Settings/Controls.con", {}, out));
	for (const char* map : {input::ControlMaps::kInfantry, input::ControlMaps::kLand, input::ControlMaps::kAir,
			 input::ControlMaps::kHelicopter, input::ControlMaps::kSea, input::ControlMaps::kGame,
			 input::ControlMaps::kPlayer}) {
		CHECK(maps.find(map) != nullptr);
	}
	const std::string infantry = input::ControlMaps::kInfantry;
	CHECK(maps.firstControl(infantry, "c_PIFire") == "IDButton_0");
	CHECK(maps.firstControl(infantry, "c_PISprint") == "IDKey_LeftShift");
	// Aircraft double tap W; the infantry's does in the Remaster's file.
	for (const char* map : {input::ControlMaps::kAir, input::ControlMaps::kHelicopter}) {
		const input::Binding* alt = maps.binding(map, "c_PIAltSprint", 0, 1);
		CHECK(alt && alt->control == "IDKey_W" && alt->doubleTap && !alt->hold);
	}
	const input::Binding* alt = maps.binding(infantry, "c_PIAltSprint", 0, 1);
	CHECK(alt && alt->control == "IDKey_LeftShift" && !alt->doubleTap && !alt->hold);
	CHECK(maps.firstControl(infantry, "c_PIUse") == "IDKey_E");
	CHECK(maps.firstControl(infantry, "c_GILeader") == "IDKey_Capital");
	CHECK(maps.value(infantry, "c_PIYaw", pressedKeys({"IDKey_D"})) == 1);
	// A text's #PI key from the player's map (0x00752b70): in a land
	// vehicle the flares' X, which the infantry map hasn't.
	const auto bare = [](const std::string& key) { return key; };
	const std::string help = "Press #PIFlareFire# to deploy Countermeasures.";
	CHECK(maps.withKeyNames(help, bare, input::ControlMaps::playerMapFor(false, "")) == help);
	CHECK(maps.withKeyNames(help, bare, input::ControlMaps::playerMapFor(true, "VCLand")) == "Press X to deploy Countermeasures.");
	CHECK(std::string(input::ControlMaps::playerMapFor(true, "VCHelicopter")) == input::ControlMaps::kHelicopter);
}

// The Remaster's file has the infantry double tap forward as well.
TEST(ControlMap_ShippedRemasterAltSprint)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	const char* mod = "mods/Project_Remaster_v17_Final";
	if (!gameDir || !test::runs(mod)) {
		return;
	}
	io::FileManager files;
	files.setRootPath(gameDir);
	files.addSearchPath(mod);
	Console console(&files);
	input::ControlMaps maps;
	input::registerControlMapConsoleMethods(console, maps);
	std::string out;
	CHECK(console.run("Settings/Controls.con", {}, out));
	for (const char* map : {input::ControlMaps::kInfantry, input::ControlMaps::kAir, input::ControlMaps::kHelicopter}) {
		const input::Binding* alt = maps.binding(map, "c_PIAltSprint", 0, 1);
		CHECK(alt && alt->control == "IDKey_W" && alt->doubleTap && !alt->hold);
	}
	CHECK(altSprint(maps, "0111111") == "0000000");
	CHECK(altSprint(maps, "010111") == "000111");
}

// The maps written out (ControlMaps::script) build the same maps again.
TEST(ControlMap_ScriptRoundTrip)
{
	Console console;
	input::ControlMaps maps;
	input::registerControlMapConsoleMethods(console, maps);
	std::string out;
	for (const char* line : {"ControlMap.create InfantryPlayerInputControlMap",
			 "ControlMap.addKeysToAxisMapping c_PIThrottle IDFKeyboard IDKey_W IDKey_S 0",
			 "ControlMap.addButtonToTriggerMapping c_PIFire IDFMouse IDButton_0 0 0",
			 "ControlMap.addKeyToTriggerMapping c_PIReload IDFKeyboard IDKey_R 10000 0",
			 "ControlMap.addAxisToTriggerMapping c_PINextItem -1 IDFMouse IDAxis_2 0",
			 "ControlMap.addAxisToAxisMapping c_PIMouseLookX IDFMouse IDAxis_0 0 0"}) {
		console.execute(line, out, ConsoleAccess::Anyone);
	}
	maps.bind(input::ControlMaps::kInfantry, "c_PIFire", "IDKey_Q", 1, 1);
	const std::string script = maps.script();
	Console again;
	input::ControlMaps copy;
	input::registerControlMapConsoleMethods(again, copy);
	size_t start = 0;
	while (start < script.size()) {
		const size_t end = script.find('\n', start);
		again.execute(script.substr(start, end - start), out, ConsoleAccess::Anyone);
		start = end + 1;
	}
	CHECK(copy.script() == script);
	const std::string infantry = input::ControlMaps::kInfantry;
	CHECK(copy.value(infantry, "c_PIThrottle", [](const std::string& c) { return c == "IDKey_S"; }) == -1);
	CHECK(copy.pressed(infantry, "c_PIFire", [](const std::string& c) { return c == "IDKey_Q"; }));
	CHECK(!copy.find(infantry)->at("c_PIReload")[0].hold);
}

// A trigger's delay (0x006803f0). The rows are what BF2142.exe 1.51's own
// 0x00680dc0 answered a tick at a time for the same keys.
TEST(ControlMap_TriggerDelays)
{
	const auto check = [](const char* tail, const char* keys, const char* expected, int step = 1) {
		const std::string on = altSprint(altSprintOn(tail), keys, step);
		if (on != expected) {
			std::fprintf(stderr, "  %s, keys %s: %s, not %s\n", tail, keys, on.c_str(), expected);
		}
		CHECK(on == expected);
	};
	const char* hold = "IDFKeyboard IDKey_W 0 0";
	const char* tap = "IDFKeyboard IDKey_W 1000 0";
	const char* once = "IDFKeyboard IDKey_W 10000 0";
	check(hold, "011001111000", "011001111000");
	check(once, "011001111000", "010001000000");
	check(tap, "01111111111000", "00000000000000"); // one long press
	check(tap, "011001111000", "000001111000");     // on until let go
	// The window, press to press: 5 ticks, not 6.
	check(tap, "10111100", "00111100");
	check(tap, "10000111100", "00000111100");
	check(tap, "100000111100", "000000000000");
	check(tap, "11111111110111100", "00000000000000000"); // from the press, not the release
	check(tap, "1011111111110111100", "0011111111110000000"); // over: two new taps
	check(tap, "100100111100", "000100111100"); // the press that fired counts as a first
	check(tap, "100000100100", "000000000100"); // so does the one too late
	// Frames of several ticks: the ticks count, not the frames.
	check(once, "0110", "0000", 2); // over by the second
	check(tap, "1011", "0011", 2);
	check(tap, "1011", "0000", 3);
	// Other devices: 0.1 s, so 2 ticks.
	check("IDFMouse IDButton_3 1000 0", "1011", "0011");
	check("IDFMouse IDButton_3 1000 0", "10011", "00000");
	// BF2's words.
	check("IDFKeyboard IDKey_W c_CMDoubleTap", "010110", "000110");
	check("IDFKeyboard IDKey_W c_CMNonRepetive", "010110", "010100");
	check("IDFKeyboard IDKey_W c_CMPushAndHold", "010110", "010110");
}

// Taps from before a menu don't count after it, nor a key held through it.
TEST(ControlMap_ResetTriggers)
{
	const input::ControlMaps maps = altSprintOn("IDFKeyboard IDKey_W 1000 0");
	CHECK(altSprint(maps, "10") == "00");
	maps.resetTriggers();
	CHECK(altSprint(maps, "011") == "000");
	CHECK(altSprint(maps, "01") == "01");
	maps.resetTriggers(); // on, the key still down
	CHECK(altSprint(maps, "111") == "000");
	CHECK(altSprint(maps, "0101") == "0001");
}

// The delays as a profile keeps them: each comes back as it was, a
// 10000 on forward's key too.
TEST(ControlMap_DelaysRoundTrip)
{
	const std::string infantry = input::ControlMaps::kInfantry;
	for (const char* delay : {"0", "1000", "10000"}) {
		const std::string line = std::string("ControlMap.addKeyToTriggerMapping c_PIAltSprint IDFKeyboard IDKey_W ") + delay + " 0\n";
		const input::ControlMaps maps = altSprintOn(std::string("IDFKeyboard IDKey_W ") + delay + " 0");
		CHECK(maps.script().find(line) != std::string::npos);
		input::ControlMaps copy;
		runLines(copy, maps.script());
		CHECK(copy.script() == maps.script());
	}
	// Reading a profile sets nothing but its lines (forward moves the
	// alternate sprint only when the player binds it).
	input::ControlMaps old;
	runLines(old, "ControlMap.create InfantryPlayerInputControlMap\n"
		"ControlMap.addKeyToTriggerMapping c_PIAltSprint IDFKeyboard IDKey_W 10000 0\n"
		"ControlMap.addKeysToAxisMapping c_PIThrottle IDFKeyboard IDKey_W IDKey_S 0");
	CHECK(!old.find(infantry)->at("c_PIAltSprint")[0].doubleTap);
	CHECK(altSprint(old, "01111") == "01000"); // never held
	// Forward itself reads the key, tapped or not.
	const auto w = pressedKeys({"IDKey_W"});
	CHECK(old.value(infantry, "c_PIThrottle", w) == 1);
	CHECK(!altSprintOn("IDFKeyboard IDKey_W 1000 0").pressed(infantry, "c_PIAltSprint", w));
}

// Binding forward (0x00693bc3): a key on the primary takes the alternate
// sprint along as a double tap; nothing else does.
TEST(ControlMap_ForwardMovesAltSprint)
{
	const auto alt = [](const input::ControlMaps& maps, const char* map) {
		const input::Binding* b = maps.binding(map, "c_PIAltSprint", 0, 1);
		return b ? b->control + (b->hold ? " 0" : b->doubleTap ? " 1000" : " 10000") : std::string();
	};
	using input::ControlMaps;
	for (const char* before : {"IDFKeyboard IDKey_LeftShift 10000 0", "IDFKeyboard IDKey_W 10000 0", "IDFKeyboard IDKey_W 1000 0"}) {
		ControlMaps maps = altSprintOn(before);
		const std::string was = alt(maps, ControlMaps::kInfantry);
		maps.bind(ControlMaps::kInfantry, "c_PIThrottle", "IDKey_X", 0, -1);
		maps.bind(ControlMaps::kInfantry, "c_PIThrottle", "IDKey_Up", 1, 1);
		maps.bind(ControlMaps::kInfantry, "c_PIYaw", "IDKey_D", 0, 1);
		maps.bind(ControlMaps::kInfantry, "c_PIThrottle", "IDButton_3", 0, 1);
		maps.bind(ControlMaps::kInfantry, "c_PIThrottle", "IDFGameController_0", "IDAxis_1", 0, 1);
		CHECK(alt(maps, ControlMaps::kInfantry) == was);
		maps.bind(ControlMaps::kInfantry, "c_PIThrottle", "IDKey_T", 0, 1);
		CHECK(alt(maps, ControlMaps::kInfantry) == "IDKey_T 1000");
		CHECK(maps.find(ControlMaps::kInfantry)->at("c_PIAltSprint").size() == 1);
		CHECK(altSprint(maps, "010110") == "000110");
	}
	ControlMaps maps;
	maps.bind(ControlMaps::kAir, "c_PIThrottle", "IDKey_T", 0, 1); // none before
	CHECK(alt(maps, ControlMaps::kAir) == "IDKey_T 1000");
	maps.bind(ControlMaps::kGame, "c_PIThrottle", "IDKey_T", 0, 1);
	CHECK(alt(maps, ControlMaps::kGame).empty());
	// The alternate sprint rebound itself keeps its kind.
	maps.bind(ControlMaps::kAir, "c_PIAltSprint", "IDKey_G", 0, 1);
	CHECK(alt(maps, ControlMaps::kAir) == "IDKey_G 1000");
}

TEST(ControlMap_WheelBindingFallsBackToDefaultPlayerMap)
{
	Console console;
	input::ControlMaps maps;
	input::registerControlMapConsoleMethods(console, maps);
	std::string out;
	// As the shipped Controls.con: the wheel only in defaultPlayerInputControlMap.
	for (const char* line : {"ControlMap.create InfantryPlayerInputControlMap",
			 "ControlMap.addKeyToTriggerMapping c_PIUse IDFKeyboard IDKey_E 0 0",
			 "ControlMap.create defaultPlayerInputControlMap",
			 "ControlMap.addAxisToTriggerMapping c_PINextItem -1 IDFMouse IDAxis_2 0",
			 "ControlMap.addAxisToTriggerMapping -1 c_PIPrevItem IDFMouse IDAxis_2 0"}) {
		CHECK(console.execute(line, out) != ConsoleResult::Error);
	}
	for (const char* map : {input::ControlMaps::kInfantry, input::ControlMaps::kLand}) {
		CHECK(maps.wheelPresses(map, "c_PINextItem", 1) && !maps.wheelPresses(map, "c_PINextItem", -1));
		CHECK(maps.wheelPresses(map, "c_PIPrevItem", -1) && !maps.wheelPresses(map, "c_PIPrevItem", 1));
		CHECK(!maps.wheelPresses(map, "c_PINextItem", 0));
	}
}

TEST(ControlMap_NativeMouseAndTrackpad)
{
	CHECK(input::sdlMouseButton(0) == 1);
	CHECK(input::sdlMouseButton(1) == 3); // RMB, not the SDL middle button
	CHECK(input::sdlMouseButton(2) == 2);
	input::WheelSteps wheel;
	CHECK(wheel.add(-0.25f) == 0);
	CHECK(wheel.add(-0.5f) == 0);
	CHECK(wheel.add(-0.5f) == -1);
	CHECK(wheel.add(0.25f) == 0);
	CHECK(wheel.add(2.5f) == 2);
	CHECK(wheel.add(0.5f) == 1);
	Console console;
	input::ControlMaps maps;
	input::registerControlMapConsoleMethods(console, maps);
	std::string out;
	CHECK(console.execute("ControlMap.create defaultPlayerInputControlMap", out) != ConsoleResult::Error);
	CHECK(console.execute("ControlMap.addKeyToTriggerMapping c_PIToggleCameraMode IDFKeyboard IDKey_C 10000 0", out) != ConsoleResult::Error);
	CHECK(maps.pressed(input::ControlMaps::kInfantry, "c_PIToggleCamera", pressedKeys({"IDKey_C"})));
	CHECK(maps.script().find("c_PIToggleCamera ") != std::string::npos);
}

TEST(ControlMap_MenuWheelRejectsAccelerationBursts)
{
	input::MenuWheelSteps wheel;
	CHECK(wheel.add(-30) == -1);
	CHECK(wheel.add(-30) == -1); // consecutive events must not be discarded
	CHECK(wheel.add(1) == 1); // reversal responds immediately
	CHECK(wheel.add(0) == 0);
	CHECK(wheel.add(0.25f) == 0);
	CHECK(wheel.add(0.25f) == 0);
	CHECK(wheel.add(0.5f) == 1);
	CHECK(wheel.add(0.5f) == 0);
	CHECK(wheel.add(-0.5f) == 0); // reverse clears the old gesture
	CHECK(wheel.add(-0.5f) == -1);
}

TEST(ControlMap_PlayWheelStepsOneNotchNotOnePerFrame)
{
	input::PlayWheel wheel;
	// A trackpad flick: forty frames of small events must not step the item
	// list forty times (a raw per-frame sign test did).
	int steps = 0;
	for (int frame = 0; frame < 40; ++frame) {
		wheel.add(0.05f);
		steps += wheel.take() > 0 ? 1 : 0;
	}
	CHECK(steps == 2);
	// A mouse wheel: one notch per frame is one step each, the way it turned.
	CHECK((wheel.add(1), wheel.take()) == 1);
	CHECK((wheel.add(-1), wheel.take()) == -1);
	CHECK(wheel.take() == 0); // nothing carried over to an idle frame
	// An accelerated burst in one frame still presses once.
	wheel.add(30);
	wheel.add(30);
	CHECK(wheel.take() > 0);
	CHECK(wheel.take() == 0);
}
