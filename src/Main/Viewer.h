// The level viewer: a window with a free camera, or one rendered frame
// saved as a PNG (for checking the renderer without a display).
#pragma once

#include "Input/ControlMap.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace dice::hfe::render {
struct LevelSources;
}
namespace dice::hfe::input {
class ControlMaps;
class GameControllers;
}

namespace dice::hfe {

inline float infantryPitchAfterVehicleExit(float pitch, bool wasDriving, bool driving,
	std::optional<float> lastVehicleCameraPitch)
{
	return wasDriving && !driving && lastVehicleCameraPitch ? *lastVehicleCameraPitch : pitch;
}

struct ViewerOptions {
	std::string screenshot; // render one frame to this PNG instead of opening a window
	int width = 1280;
	int height = 720;
	// "x/y/z/yaw/pitch" (degrees); default: looking at the placed objects.
	std::string camera;
	// Called each frame with the number of simulation ticks (30 per second)
	// that passed, as the engine's frame function advances the world.
	// `altSprintEnds`: PlayerInput's altSprint is for the first of them alone.
	std::function<void(int ticks, bool altSprintEnds)> onTicks;

	// Playing: the keyboard and mouse drive the player's soldier instead of
	// the free camera, which follows it.
	struct PlayerInput {
		float throttle = 0, strafe = 0, turnDegrees = 0;
		// In a vehicle: the map's c_PIPitch and c_PIRoll from keys, joystick
		// and gamepad axes and POV hats (-1..1; the mouse's own share comes as
		// turnDegrees and aimPitchDegrees). c_PIYaw is strafe, c_PIThrottle
		// throttle, from the same devices.
		float pitch = 0, roll = 0;
		float aimPitchDegrees = 0;
		bool sprint = false;
		bool altSprint = false; // c_PIAltSprint at the frame's first tick
		bool fire = false;
		bool leftMouse = false, rightMouse = false; // raw buttons for the downed-player HUD
		// The mouse wheel this frame: c_PINextItem (+1) or c_PIPrevItem (-1),
		// inputs 0x30 / 0x31 (0 none).
		int itemStep = 0;
		bool altFire = false; // the right button
		bool flareFire = false; // held: c_PIFlareFire (X), a seat's active defence
		bool toggleWeapon = false; // held: c_PIToggleWeapon (F), next weapon
		bool use = false; // enter or leave a vehicle
		bool toggleFireRate = false; // held: c_PIToggleFireRate (the weapon's next fire mode)
		bool reload = false;         // held: c_PIReload (R), a new magazine on the press
		bool mouseLook = false;      // held: c_PIMouseLook (left Ctrl), a toggleMouseLook camera's free look
		bool scoreboard = false; // held: the scoreboard (Tab)
		bool commanderScreen = false; // pressed: the commander screen (Caps Lock)
		bool ctrl = false, shift = false; // held (c_GILeftCtrl / c_GIRightCtrl, c_GILeftShift / c_GIRightShift)
		bool crouch = false;          // held: crouch (c_PICrouch, left Ctrl)
		bool lie = false;             // held: lie down (c_PILie, Z)
		bool jump = false;            // held: jump (c_PIAction, Space)
		bool voipPushToTalk = false;    // held: c_GIVoipPushToTalk (V)
		bool voipLeaderChannel = false; // held: c_GIVoipUseLeaderChannel (B)
		bool toggleCamera = false;      // held: c_PIToggleCameraMode (C)
		int camera = 0;         // F9..F12: inside, chase, front chase, fly-by
		int seat = 0;           // F1..F8 held: that vehicle seat (1-based)
		int item = 0;            // 1..9 held: the weapon in that kit slot
		bool sayAll = false, sayTeam = false, saySquad = false; // c_GISayAll (K), c_GISayTeam (L), c_GISaySquad
		// The console window's: c_GIToggleConsole (~), and while it is open c_GIUp / c_GIDown (its history)
		// and c_GIPageUp / c_GIPageDown (its pages), the game inputs 0x00670610 reads.
		bool toggleConsole = false, up = false, down = false, pageUp = false, pageDown = false;
		bool radioComm = false, tacticalComm = false; // held: c_GIRadioComm (Q), c_GITacticalComm (T)
		// held: c_GIMapSize (M), c_GIMapZoom (N), c_GI3dMap (left Alt)
		bool mapSize = false, mapZoom = false, map3d = false;
		bool deployment = false; // c_GIEnter: toggle the deployment screen
		bool yes = false, no = false; // c_GIYes / c_GINo: the HUD's questions (0x00754290 → 0x0079e320)
		bool directorHud = false; // held: H, --director's HUD toggle (the raw key)
		bool followHud = false;   // held: J, the followed player's HUD in a first-person follow (enhanced.followFirstPerson)
		bool autoAccept = false;      // c_GIAutoAccept (input 0x31): the commander's order question's latch
	};
	struct PlayerView {
		float x = 0, y = 0, z = 0; // the soldier's feet
		float yawDegrees = 0;
		bool driving = false; // the position and yaw are the vehicle's
		// The vehicle's ObjectTemplate.vehicleCategory: 0 VCLand, 1 VCSea,
		// 2 VCAir, 3 VCHelicopter (its control map, 0x004b141a).
		int vehicleCategory = 0;
		// Given: the window's width over its height.
		float aspect = 16.0f / 9.0f;
		// First person: the camera itself (radians; yaw 0 along +z, pitch up
		// positive) and its vertical field of view.
		bool firstPerson = false;
		uint32_t projectileSerial = 0; // interpolate only this projectile camera
		float eye[3] = {0, 0, 0};
		float eyeYaw = 0, eyePitch = 0;
		float fovY = 1.0f;
		float eyeRoll = 0; // radians (a seat camera's shakes)
		// Third person: the seat camera's worldFOV (0: the viewer's own).
		float chaseFovY = 0;
		// Third person placed by the game (a seat camera's external modes,
		// the death and spectator cameras): eye, eyeYaw, eyePitch, fovY and
		// eyeRoll hold it, drawn with the usual near plane.
		bool external = false;
		// The soldier's own eye (PlayerCamera::View::soldierEye) and the look
		// the next tick will take (degrees: the turn, the pitch's change).
		bool soldierEye = false;
		float lookTurn = 0, lookPitch = 0;
		float eyeCarrierYaw = 0; // radians: the seat's share of eyeYaw (PlayerCamera::View::carrierYaw)
		float eyeHeight = 0, eyeTarget = 0; // the eye over the soldier and its pose's (PlayerCamera::View)
		float blendAlpha = 1; // in: the frame's tick fraction
	};
	std::function<void(const PlayerInput&)> onPlayerInput;
	// Each drawn frame of the window, before the objects are synced: the frame's
	// seconds (1e-5 .. 1/15, as 0x0040bd90 clamps them) and the tick blend's alpha.
	std::function<void(float seconds, float alpha)> onFrame;
	std::function<bool(PlayerView&)> playerView; // false without a player
	// Each drawn frame, before the HUD is built: the drawable's size in
	// pixels (enhanced.hudWidescreen lays the HUD out for its aspect).
	std::function<void(int width, int height)> windowSize;
	// The recoil's kick to the aim since the last call (degrees, up
	// positive): the viewer adds it to its pitch, as the original adds it to
	// the soldier's own angles (GameWorld::takeAimKick).
	std::function<float()> takeAimKick;
	// Menus (the spawn screen): while it says so the mouse is a pointer,
	// and left clicks go to onClick in the HUD's 800 x 600 screen.
	std::function<bool()> wantsPointer;
	// Which term of wantsPointer is true (null when none); only for the log.
	std::function<const char*()> pointerReason;
	std::function<void(float x, float y)> onClick;
	std::function<void(float x, float y)> onRelease; // the left button's release (drag and drop)
	// The right button's clicks and the pointer's moves (the HUD's
	// right-click map menus, button highlights), same screen.
	std::function<void(float x, float y)> onRightClick;
	std::function<void(float x, float y)> onPointerMove;
	std::function<void(float x, float y, int steps)> onPointerWheel;
	// A place the pointer was put (HUD 800 x 600) the system cursor must
	// follow once it shows; true takes it.
	std::function<bool(float& x, float& y)> takePointerWarp;
	// While true the pointer keeps the mouse captured (no system cursor) and
	// its raw moves go to onPointerDelta (window motion units, as the look
	// takes them): the comm roses' pointer moves by mouse counts (0x00753e70).
	std::function<bool()> relativePointer;
	std::function<void(float dx, float dy)> onPointerDelta;

	// A Flash menu: all input goes to it (positions as fractions of the
	// window), Esc included; it asks to quit through wantsQuit.
	struct MenuInput {
		enum class Kind { Move, Down, Up, Wheel, Key, KeyUp, Text } kind;
		float x = 0, y = 0;   // 0..1 across the window
		int key = 0;          // Flash key code (Key, KeyUp; 0 for others); wheel steps (Wheel)
		std::string text;     // typed text, UTF-8 (Text)
	};
	std::function<void(const MenuInput&)> onMenuInput;
	// The HUD's text boxes (chat, the squad name): while wantsText says so,
	// typed text (Text) and pressed keys (Key: Flash codes, Enter 13,
	// Backspace 8, Esc 27) go to onHudText instead of the game.
	std::function<bool()> wantsText;
	std::function<void(const MenuInput&)> onHudText;
	std::function<bool()> wantsQuit;
	// The menu's cursor while it is up (Logic.beginWaitState's index,
	// MenuBindings::waitCursor): 0 the arrow, 1 busy, 2 key binding.
	std::function<int()> menuCursor;
	// A menu over a game: up while this says so (without it, always), and
	// Esc toggles it through onEscape instead of quitting.
	std::function<bool()> menuActive;
	std::function<void()> onEscape;
	// A hosted game: a frame waits for the screen off the tick clock (DrawableProbe.h).
	std::function<bool()> hosting;
	// The mouse while playing (ControlSettings): how fast it turns (1 as
	// the game's default) and whether up looks down. Asked as it moves.
	std::function<float()> mouseScale;
	std::function<bool()> invertMouse;
	// The mouse's own axes (the map's yaw and pitch factors, 0x006802c0):
	// what its X and its Y are multiplied by on top of mouseScale.
	std::function<void(float& x, float& y)> mouseAxes;
	// Told where the camera is and looks each frame (position, forward),
	// before drawing: the game's level-of-detail choices go by it.
	std::function<void(const float position[3], const float forward[3])> onCamera;
	// The same camera in full (radians; yaw 0 along +z, pitch up positive),
	// with the frame's aspect: the 3D name tags project by it.
	std::function<void(const float position[3], float yaw, float pitch, float fovY, float aspect)> onView;
	// The player's keys (Settings/Controls.con); without them W/S/A/D,
	// shift, the mouse buttons, E, Tab, Caps Lock, 1-9 and F1-F8.
	const input::ControlMaps* controls = nullptr;
	// Joysticks and gamepads (IDFGameController_0..7): the window opens
	// them through SDL3 as they are attached and feeds their state here;
	// the control maps' bindings to them drive the player as the keys do.
	// An axis bound to c_PIMouseLookX/Y turns at up to 120 degrees a second
	// (the rewrite's rate; mouseScale applies).
	input::GameControllers* gameControllers = nullptr;
	// With a menu up: a controller's button pressed, or an axis pushed to
	// its end (the controls page's "press the input", 0x006aadf0).
	std::function<void(const std::string& device, const std::string& control, float direction)> onControllerInput;
};

// c_PIAltSprint over the ticks a frame runs, each a step of the triggers
// with the frame's keys: `altSprint` as the first tick has it. Answers
// whether it is over by the last (a delay of 10000 is on for one tick).
inline bool tickAltSprint(const input::ControlMaps& controls, const std::string& map, const input::ControlMaps::Source& source,
	int ticks, bool& altSprint)
{
	if (ticks > 0) {
		controls.tick(source);
	}
	altSprint = controls.triggered(map, "c_PIAltSprint", source);
	for (int i = 1; i < ticks; ++i) {
		controls.tick(source);
	}
	return altSprint && !controls.triggered(map, "c_PIAltSprint", source);
}

// onTicks' loop: the frame's game ticks, all on the one onPlayerInput but
// for an alternate sprint that ends after the first.
template <typename Tick, typename EndAltSprint>
void runFrameTicks(int ticks, bool altSprintEnds, const Tick& tick, const EndAltSprint& endAltSprint)
{
	for (int i = 0; i < ticks; ++i) {
		tick();
		if (i == 0 && altSprintEnds) {
			endAltSprint();
		}
	}
}

// The game's window: one SDL window and GPU device from the menu through
// every map, so that changing levels does not close it.
class Window {
public:
	// Null (and a message) when there is no display or GPU.
	static std::unique_ptr<Window> open(int width, int height);
	~Window();
	Window(const Window&) = delete;
	Window& operator=(const Window&) = delete;

	// Whether it was closed (the run is over).
	bool closed() const;
	// Scripted input for unattended runs: "<seconds>:<command>" items
	// separated by spaces, timed from the window's opening:
	//   key:<name> (press and release; SDL key names, '_' for spaces),
	//   down:<name> / up:<name> (hold), click:<x>,<y> / move:<x>,<y>
	//   (fractions of the window), button:<n>,<0|1> (hold a mouse button),
	//   look:<dx>,<dy> (relative mouse), text:<text>, shot:<file.png>, quit.
	void setScript(const std::string& script);

	// The display's modes as the video options list them ("1024x768@60Hz",
	// ascending; wider than 4:3 only with "+widescreen 1"), and a new size
	// for the window.
	std::vector<std::string> displayModes(bool wideScreen) const;
	// The antialiasing modes the video options list ("Off", then
	// "<n>Samples" for each count the GPU takes; listAntialiasingModes).
	std::vector<std::string> antialiasingModes() const;
	void setSize(int width, int height);

	// A menu drawn alone between other work (the loading screen while a
	// level loads): each frame() handles the window's events and draws
	// `sources.menu` over black. False once the window was closed.
	class MenuScreen {
	public:
		MenuScreen(Window& window, const render::LevelSources& sources);
		~MenuScreen();
		bool frame();

	private:
		struct State;
		std::unique_ptr<State> m_state;
	};

	// A movie drawn alone (the start-up movies, Movie/MovieQueue.h): each
	// frame() shows the picture scaled to fit over black and handles the
	// window's events. Its sound goes to the default playback device.
	class MovieScreen {
	public:
		explicit MovieScreen(Window& window);
		~MovieScreen();
		// False once the window was closed.
		bool frame(const uint8_t* rgba, int width, int height);
		// Pressed since the last frame(): Esc, and any key or button.
		bool escape() const;
		bool anyKey() const;
		// Interleaved stereo floats at `rate` Hz; and how many seconds of
		// them are still to play.
		void queueAudio(const std::vector<float>& samples, int rate);
		double audioQueued() const;

	private:
		struct State;
		std::unique_ptr<State> m_state;
	};

	struct Impl;
	std::unique_ptr<Impl> impl;

private:
	Window();
};

// Sound straight to the default playback device, outside the game's sound
// groups: a menu clip's movie (the Titan tutorial) plays its own sound as
// Bink does in RendDX9 (0x1011df20 picks BinkOpenDirectSound, and
// 0x1011e0d0 opens the file with BinkOpen(path, 0), no BINKNOSOUND, and
// sets no volume), stopped with the clip.
class AudioOut {
public:
	AudioOut() = default;
	~AudioOut();
	AudioOut(const AudioOut&) = delete;
	AudioOut& operator=(const AudioOut&) = delete;
	// Interleaved stereo floats at `rate` Hz, after what is queued.
	void queue(const std::vector<float>& samples, int rate);
	// Drops what is still to play.
	void clear();
	double queued() const; // seconds

private:
	void* m_stream = nullptr; // SDL_AudioStream
	int m_rate = 0;
};

// One movie frame as the movie screen draws it, rendered off screen at
// width x height and saved as a PNG (for checking without a display).
bool saveMovieFrame(const uint8_t* rgba, int frameWidth, int frameHeight, int width, int height, const std::string& png);

// Whether Caps Lock is on (Logic.isCapsLockPressed: GetKeyState(VK_CAPITAL) & 1).
bool capsLockOn();

// Returns the process exit code. With a window it draws there (and leaves
// it open); without one it opens its own for this run.
int runViewer(const render::LevelSources& sources, const ViewerOptions& options, Window* window = nullptr);

// --keys "<s>:<op> ...": the game input a window gives (ViewerOptions'
// onPlayerInput, onHudText, onClick...) driven headless, a tick at a time
// (onTicks(1), then `frame` with the tick's seconds: the HUD's update).
// Ops from that second of the run on: down:<control> / up:<control>
// (held, by the control map's names: c_GIRadioComm, c_GISayTeam, c_GIYes,
// c_PIFire...), press:<control> (for one tick), text:<text> ('_' a space)
// and key:<Flash code> (13 Enter, 27 Esc) to the open text box,
// move:<x>/<y>, click:<x>/<y> (moved there first) and rclick:<x>/<y> on
// the HUD's 800 x 600 screen, console:<line> ('_' a space). A hosted or
// joined game runs in real time (realTime). Prints each op
// and what changed: the rose shown, the say box open, new chat and
// personal rows and the radio messages heard.
struct KeyScriptHooks {
	std::function<std::string(const std::string&)> console;
	std::function<std::string()> rose;
	std::function<int()> typing;
	std::function<std::vector<std::string>()> rows;
	std::function<int()> heard;
	std::function<void(float x, float y)> setPointer;
	bool realTime = false; // a hosted or joined game: 30 ticks a second of the clock
};
void runKeyScript(const std::string& script, const ViewerOptions& viewer, const std::function<void(float seconds)>& frame,
	const KeyScriptHooks& hooks);

} // namespace dice::hfe
