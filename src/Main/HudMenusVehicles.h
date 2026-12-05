// The HUD's weapon and vehicle parts that the templates' weaponHud.* and
// vehicleHud.* components drive (BF2142.exe's HUD information layer).
//
// The components. WeaponHud (class id 0xc4ee, properties from 0x00556f94,
// written back by 0x006381d0) and VehicleHud (0xc4ea, from 0x005532c2,
// written back by 0x00636440) keep their fields in the template; the HUD
// reads them through the component's slot 0x50 (weapon) / 0x78 (vehicle),
// a block 0x44 bytes below the template's fields (the weapon's guiIndex at
// +0xa8 is the template's +0xec, the vehicle's maxClimbSpeed at +0xf0 its
// +0x134), and their textures through slot 0x4c. Here they are read from
// the template's settings by name; the defaults are the constructors'
// (0x00637b30 for the vehicle's; the weapon's as written back).
//
// The weapon HUD (0x007c1f10, each frame for the gun in hand: the
// soldier's, or the seat's), setting the variables of the HUD information
// layer registered by 0x007bf6f0:
//   - PrimaryAmmoShow while guiIndex is not -1; PrimaryAmmoBarShow
//     weaponHud.showAmmo (default 1), PrimaryClipsShow weaponHud.showClips
//     (1);
//   - PrimaryWeaponNameString the hudName, CrosshairIconPathString the
//     crosshairIcon (the runtime WeaponHud's slot 0x3c, 0x00657bb0: its
//     altCrosshairIcon, block +0x8c, instead while the firearm's fire
//     state is above 0 when that is set: the TV-guided missiles' as_ag /
//     us_ag, the IFV's and hover tank's AA lock icon),
//     PrimaryAmmoBarFront/BackPathString the ammo bar's textures;
//   - with hasMag (1) and a magazine (magSize >= 0) the clip icon
//     (PrimaryClipPathString, PrimaryAmmoIconShow 0), else the ammo icon
//     (PrimaryAmmoIconPathString, PrimaryAmmoIconShow 1);
//   - FireRateIconShow / FireRateIconPathString (0x007be640): with
//     hasFireRate (1) and a fire rate n >= 0 (the firearm's slot 0x14),
//     "Ingame/Weapons/Icons/Hud/firerate_<n>.tga", else firerate_0 hidden;
//   - the ammunition, unless the bar is off or a reload runs (0 < progress
//     < 1, which hides the text: 0x007bede0): without a magazine
//     (magSize < 0) PrimaryEternalShow, the bar full and no text; else
//     PrimaryAmmo rounds / magSize, PrimaryAmmoString the rounds,
//     TotPrimaryAmmoString "/ <rounds + (mags - 1) x magSize>", and a
//     magazine of one round (magSize < 2) shows PrimarySingleFireShow;
//     showBatteryIconInHud shows PrimaryBatteryIconShow instead;
//     PrimaryEternalMagsShow for endless magazines (nrOfMags < 0);
//   - the colours (the HUD manager's slot 0xa8, 0x0074eb60: below a share,
//     (0.949, 0.184, 0.184) 0x00a0bbd0, else white): the ammunition's
//     below 0.3 of a magazine (0.1 for single rounds), the clips' below
//     0.3 of the magazines (no clips: the red);
//   - the clips (0x007be960) with showClips and a magazine:
//     PrimaryClip1..3Show for 1..3 spare magazines, PrimaryClipStringShow
//     and PrimaryClipString "(<spare>)";
//   - the reload (PrimaryReloadTime the progress, PrimaryReloadTimeShow
//     while between 0 and 1) and the heat (PrimaryHeatValue,
//     PrimaryHeatShow above 0);
//   - the distance counter and range finder (0x007c1470: TargetDistance-
//     String, TargetCoordX/Y/ZString) and the scan (0x007be380:
//     HudScanProgress, HudScanInProgress);
//   - the overheat (the firearm's slot 0x2c): once each time it starts,
//     the weapon's HUD component plays its sound (slot 0x44, latched at
//     +0xb0): weaponHud.overheatSound.
//
// The item selection (0x0079bc70.., the HUD manager's +0xf4, menu state
// 0xb): up to ten items, the kit's weapons by their item index
// (0x0079c290: a weapon's 0xc49c slot 0x30 or 0x94c0 slot 0x19c; reversed
// as 10 - index with ItemSelection.setReverseItems), packed from slot 0 at
// the bottom (0x0079be20). Each slot: Item%iIcon the weapon's
// weaponHud.selectIcon, Item%iIndex its index, ItemSlot%iActive, and
// ItemSlot%iAlpha 1 (0.4 for one that can't be used). The mouse wheel
// opens it for 2 s (0x00756601: +0x20 = 2.0; the constructor's 10, 0x0079bfb0)
// and moves the selection (ItemSelectActive); the timer runs down in
// 0x0079c050, which closes it. Here a change of the weapon in hand opens it.
//
// The vehicle HUD (0x007a3180 → 0x007a2e60, 0x007a18a0, 0x007a2b50; the
// variables of 0x0079e5a0):
//   - VehicleNameString the vehicleHud.hudName; TurretIconShow
//     hasTurretIcon;
//   - VehicleArmor the armour's share (with useChildArmor the child's:
//     childArmorTemplate,
//     0x005c6460), VehicleArmorString ceil(share x 100) and its colour
//     below 0.3;
//   - SpeedString round(|velocity|) x 10, AltitudeString ceil(height over
//     the sea) (DAT_00a83e58 slot 0x60), VehicleElevationSpeedAngle eased
//     by 4 pi / maxClimbSpeed (default 10) x the climb x 0.1;
//   - the seat dots (0x007a28e0 → the "OccupiedData" list of 0x007e1620,
//     drawn by BfOccupiedVehicleNode 0x007e1520): per seat its state and
//     OccupyingPlayerPos<seat+1>X/Y, the seat's vehicleHud.vehicleIconPos
//     (state 0 at 0, 0): 4 an empty seat, 1 the local player in a squad,
//     2 the local player, 7 his squad, 5 his team, 6 the enemy.
//
// The map's vehicles (Bf2MenuMapNode 0x00793b60, its textures 0x0077dd70):
// the relation 0x00781680 (the local player's 0x25, a teammate's or his
// team's empty one 0x12, the enemy's 0x13, a neutral empty one 0x10);
// shown when its own, a friend's or neutral, or alwaysShowOnMinimap, or the
// enemy's with showOnEnemyMinimap; Minimap.setPaintVehicle filters by
// vehicleType (0x0077e520). The texture is miniMapIcon (miniMapIconInside
// while the camera is inside a Titan, Renderer slot 0x30), its size
// miniMapIconSize (16 x 16; the inside one), turned by the vehicle; with
// usePlayerIcon a crewed vehicle is drawn as its occupant instead (slot
// 0x138).
#pragma once

#include "Game/GameWorld.h"

#include <array>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace dice::hfe {
class Console;
namespace host {
class HudWorld;
}
namespace hud {
class HudManager;
}
namespace world {
class ObjectTemplate;
}
} // namespace dice::hfe

namespace dice::hfe::world {
class ObjectTemplateManager;
}

namespace dice::hfe::menu {

// Gunship missile indicator: the horizontal compass strip scrolls left
// for positive values. Sweep from the left clipping edge to the right.
inline float missileFuelAngle(float lifeRemaining) { return 340.0f * (2.0f * lifeRemaining - 1.0f); }


// A template's setting, or `otherwise` when it has none.
std::string hudSetting(const world::ObjectTemplate* t, const char* key, const std::string& otherwise = {});
float hudNumber(const world::ObjectTemplate* t, const char* key, float otherwise);

// The shipped pilot HUDs with a thrust indicator. Input is the requested
// signed throttle, not a measurement of engine force.
float aircraftHudThrust(int guiIndex, float throttle);

// The HUD manager's colour pick (slot 0xa8, 0x0074eb60): below
// `threshold` the low colour (0.949, 0.184, 0.184, 1), else white.
std::array<float, 4> hudLevelColor(float value, float threshold);



// A HUD blink (BF2142.exe's blinker, constructor 0x00778040, vtable
// 0x009b264c, its tick 0x00778080 with the frame's time): it watches a
// value and toggles a show flag while the value is below `threshold`. The
// vehicle and player HUD's four (made with its variables by 0x0079e5a0, at
// 0x0079fa9f..0x0079fb89): PlayerHealthBlink (+0x2ae) on PlayerHealth
// (+0x1cc), VehicleArmorBlink (+0x2b9) on VehicleArmor (+0x1d8),
// PlayerStaminaBlink (+0x2aa) on PlayerStamina (+0x1d0) and
// VehicleStaminaBlink (+0x2ac) on VehicleStamina (+0x1d4), each with
// threshold 0.3, floor 0, periods 0.7 / 0.15 and the scaled period.
//   - Below the threshold (and the threshold not 0, the value not below
//     0) the timer runs; once it passes the period ((0.7 - 0.15) / 0.3 x
//     the value + 0.15 scaled, else 0.7) the flag toggles (held off at or
//     below the floor) and the timer starts again: the nearer empty the
//     faster it blinks.
//   - Otherwise a lit flag goes off once the timer passes the period.
// Its twin (constructor 0x007782f0, vtable 0x009b2654, tick 0x00778330)
// watches the other way (`Watch::above`): the timer runs while the value is
// above the threshold (the threshold not 0, the value not below 0), and at
// the period the flag goes off once the value reaches `floor` (here a
// ceiling), else toggles. Without a watched value (the blinker's +4 null:
// TVBlink) both toggle the flag every `slow` seconds (`tickFree`).
//
// The weapon HUD's eight (0x007bee10, at 0x007bf20a..0x007bf393, ticked
// after the frame's update by 0x007c40c0 → 0x00778420):
//   PrimaryAmmoBlink (+0x15e) on PrimaryAmmo (+0xb4)       0.3 / 0   0.7 / 0.15
//   PrimaryClipBlink (+0x165) on PrimaryClips (+0x178)     1.5 / 0   0.3 / 0.15
//   PrimaryHeatBlink (+0x15f) on PrimaryHeatValue (+0xf8)  above 0.7 / 1  0.3 / 0.15
//   TVBlink (+0x15c), no value                              every 0.7 s
//   FlareBlink (+0x1de) on FlaresReloadTime (+0x1e0)       0.98 / 0  0.7 / 0.15
//   SecondaryAmmoBlink (+0x16a) on SecondaryAmmo (+0xc4)   0.3 / 0   0.7 / 0.15
//   SecondaryClipBlink (+0x172) on SecondaryClips (+0x1a4) 0.7 / 0   0.3 / 0.15
//   SecondaryHeatBlink (+0x16b) on SecondaryHeatValue (+0xf4) above 0.7 / 1  0.3 / 0.15
// all scaled but the TV's.
class HudBlink {
public:
	enum class Watch { below, above };
	HudBlink(float threshold = 0.3f, float floor = 0, float slow = 0.7f, float fast = 0.15f, bool scaled = true,
		Watch watch = Watch::below)
		: m_threshold(threshold), m_floor(floor), m_slow(slow), m_fast(fast), m_scaled(scaled), m_watch(watch)
	{
	}
	// One frame (0x00778080 / 0x00778330): returns the flag.
	bool tick(float value, float seconds);
	// One frame without a watched value: the flag toggles once the timer
	// passes `slow`.
	bool tickFree(float seconds);
	bool lit() const { return m_lit; }
	// The owner clearing the flag byte (the timer runs on).
	void off() { m_lit = false; }
	void reset()
	{
		m_lit = false;
		m_timer = 0;
	}

private:
	float m_threshold, m_floor, m_slow, m_fast; // +0xc, +0x10, +0x14, +0x18
	bool m_scaled;                              // +0x1c
	Watch m_watch;                              // the vtable
	float m_timer = 0;                          // +0x20
	bool m_lit = false;                         // *+8
};

bool weaponHasRangeFinder(const world::ObjectTemplate* weapon);

struct WeaponHudInput {
	const world::ObjectTemplate* weapon = nullptr; // its weaponHud.*
	int rounds = 0;      // in the magazine (the firearm's slot 0xbc)
	int magSize = 0;     // slot 0xb8; < 0: no magazine
	int mags = 0;        // magazines with the one in the gun (slot 0xb0)
	// Not known (a followed player's in a joined game: only the rounds in
	// his magazine are sent, PlayerNetState::FireState): no clips or total.
	bool magsKnown = true;
	int nrOfMags = 0;    // slot 0xa8; < 0: endless
	float reload = 0;    // the reload's progress, 0..1 (1 - slot 0x9c)
	float heat = 0;      // slot 0x24
	bool overheated = false; // slot 0x2c
	int fireRate = -1;   // slot 0x14 (-1: none)
	// The range finder's ray (hasRangeFinder): what it met and how far from
	// the controlled object; the distance counter's airburst range (the
	// fire component's +0x17c, GameWorld::burstDistance, 0 off; -1 none);
	// the scan (hasScanProgress, 0..1).
	bool rangeHit = false;
	float targetDistance = 0;
	std::array<float, 3> target {};
	int burstDistance = -1;
	bool scanning = false;
	float scan = 0;
	float seconds = 0; // the frame's time (the blinks)
	// The fire component's state above 0 (the firearm's 0x94c0 slot 0x1c,
	// 0x005c1b60: the fire component's slot 0xd8, 1 pressed, 2 held): the
	// fire input held for the gun in hand.
	bool firing = false;
};

class WeaponHud {
public:
	// Sets the weapon variables (prefix "Primary", or "Secondary" for a
	// seat's second gun, 0x007c2d50); returns the sound to start (the
	// overheat's), or "".
	std::string update(hud::HudManager& hud, const WeaponHudInput& in, bool secondary = false);
	// The weapon's weaponHud.* fields, read once per template.
	struct Fields {
		bool showAmmo = true, showClips = true, hasMag = true, hasFireRate = true, battery = false;
		bool rangeFinder = false, distanceCounter = false, scanProgress = false, ignoreTargetDistance = false;
		bool guiShown = true;
		bool showInfo = true; // weaponHud.showInfo: without it no block at all
		std::string name, crosshair, altCrosshair, barFront, barBack, clipIcon, ammoIcon, overheatSound;
		void read(const world::ObjectTemplate* w);
	};
	const Fields& fields() const { return m_fields; }
	// The HUD hidden (0x007c40c0's other branch: no gun, the commander
	// screen): the ammunition and clip blinks off, their values 0; the
	// blinks aren't ticked.
	void hide(hud::HudManager& hud, bool secondary = false);

private:
	bool m_overheatPlayed = false; // +0xb0
	// The blinks (see HudBlink) and their watched values: the ammunition's
	// share (+0xb4 / +0xc4, kept through a reload), the spare magazines
	// (+0x178 / +0x1a4) and the heat (+0xf8 / +0xf4); one set for the
	// Primary block, one for the Secondary (the two WeaponHud objects).
	HudBlink m_ammoBlink {0.3f, 0, 0.7f, 0.15f};
	HudBlink m_clipBlink {1.5f, 0, 0.3f, 0.15f}; // the secondary's 0.7
	HudBlink m_heatBlink {0.7f, 1, 0.3f, 0.15f, true, HudBlink::Watch::above};
	HudBlink m_tvBlink {0, 0, 0.7f, 0.7f, false};
	bool m_blinksMade = false;
	float m_ammo = 0, m_clips = 0;
	bool m_read = false;
	const world::ObjectTemplate* m_template = nullptr;
	Fields m_fields;
};

// The flares / active defence meter (0x007be490, the first call of the
// weapon HUD's frame 0x007c38c0; HudElementsVehicleBasic.con's flare bar and
// icons, which take the vehicle stamina's place). Per weapon group 0..2 of
// the control object (slot 0x78(g), interface 0x94c0): a firearm whose fire
// input (slot 0x38) is c_PIFlareFire (47) shows the meter, any other firearm
// clears FlaresReloadTimeShow (+0x1dc) and FlareUseShow (+0x1dd), so the
// PIFlareFire group, the last, decides. FlaresReloadTime (+0x1e0):
// - reloading (the ammo's state above 1, slot 0xc8 -> 0x005d7650): the
//   reload's progress, 1 - its share left (slot 0x94 -> 0x005f3830), and
//   the press stamp (+0x1e4) cleared;
// - else since the stamp: 1 - the time since / one round's interval
//   (60 / roundsPerMinute x 30 ticks: the shield's 5 s for ads_land/air);
// - else (no stamp) 1.
// FlaresReloadTimeShow = the value above 0 or FlareUseShow still on;
// FlareUseShow = shown, above 0 and not reloading (the countermeasure icon,
// else the reload icon). The stamp is the time c_PIFlareFire is first held
// (0x007561c1 -> 0x007be360, only while 0), whether or not a round leaves.
// FlareBlink (+0x1de) blinks on the value below 0.98 (see HudBlink).
struct FlareHudInput {
	bool present = false;   // the seat's PIFlareFire group holds a firearm
	bool otherGuns = false; // its PIFire or PIAltFire group does too
	bool reloading = false;
	float reload = 0;    // the reload's progress, 0..1
	float interval = 0;  // one round's interval, seconds
	bool pressed = false; // c_PIFlareFire held
	float seconds = 0;
};
class FlareHud {
public:
	void update(hud::HudManager& hud, const FlareHudInput& in);

private:
	float m_value = 0;     // +0x1e0
	bool m_show = false;   // +0x1dc
	bool m_use = false;    // +0x1dd
	float m_since = -1;    // seconds since the stamp (+0x1e4); -1 none
	HudBlink m_blink {0.98f, 0, 0.7f, 0.15f};
};

// The crosshair's parts (0x007be770, each frame from 0x007c1f10's weapon
// HUD): the spread s is ceil(deviation x deviationFactor) pixels (the
// weapon HUD's +0x104, weaponHud.deviationFactor, 10 by default).
// Cross*Pos (+0x130..+0x13c) take s raw with the part 20 long (+0x140):
// Up = 300 - 20 - s, Down = 301 + s, Left = 399 - 20 - s, Right = 400 + s,
// about the 800 x 600 centre. minVisualDeviation / maxVisualDeviation
// (+0x10c / +0x108) clamp only Crosshair*Pos (+0x110..), which no shipped
// HUD reads, so they move nothing on screen.
// The machine guns' circle parts (CrossCircle*Pos, +0x144..+0x150) take s
// too, with the part 6 wide (+0x154) and 8 out (+0x158):
// Up = 301 - 2*6 - 8 - s, Right = 400 + 8 + s, Down = 300 + 8 - 6 + s,
// Left = 400 - 6 - 8 - s.
struct CrosshairParts {
	float up = 0, down = 0, left = 0, right = 0;
	int offset = 0; // s
	float circleUp = 0, circleDown = 0, circleLeft = 0, circleRight = 0;
};
CrosshairParts crosshairParts(float deviation, int deviationFactor, float length = 20);
// The same with the weapon template's weaponHud.deviationFactor.
CrosshairParts crosshairParts(float deviation, const world::ObjectTemplate* weapon, float length = 20);

// The ability bar (0x007c3af0, each frame from the weapon HUD's frame
// 0x007c40c0 after the weapon block, while the player's soldier lives and
// the commander screen is closed; its other branch clears AbilityBarShow
// and WrenchRepairingShow and stops the kit's AbilityHud sounds, slot
// 0x60). HudElementsPlayer.con's AbilityInfoPlayer (on foot) and
// AbilityInfo (in a vehicle) show by AbilityBarShow (+0x20c) the icon
// AbilityIconPath (+0x210) in a round bar of AbilityBar (+0x208);
// AbilityValue / AbilityValueShow (+0x214 / +0x20d) feed bars the script
// comments out. The variables are the weapon HUD's (0x007bf6f0).
// - In a vehicle (+0x21e) whose control object's slot 0x148 is false (all
//   shipped ones): what the player gave in the last 15 ticks (player slots
//   0x278 / 0x25c, 0x280 / 0x264, 0x284 / 0x26c): a heal the medic icon,
//   a repair the repair icon, ammunition the ammo icon (abilitybar_small*
//   Icon.tga), the bar full. The kit's AbilityHud plays repairingSound
//   (slot 0x40) for the shown bar with the healed and repaired flags,
//   healingSound (0x3c) with healed alone, ammoSound (0x44) with the ammo
//   flag and not healed (the flags, not the ticks: they stay set).
// - On foot, the gun in hand's ReplenishingAmmoComp: the bar shows the
//   armour or ammo share of targets still short of full. Each share is
//   averaged into the running value from the second on. The wrench
//   (WrenchRepairingShow, +0xf2) also shows for armour targets. The kit's
//   Ability decides the icon and the sound (on while the comp treats): ammo (the ammo icon, ammoSound), repairing (repair,
//   repairingSound), healing (medic, healingSound); none (the recon's
//   defuser) the repair icon over 1 - the value, silent. A comp's
//   AbilityValueShow is on with AbilityValue the holder's battery, which
//   also replaces PrimaryAmmo (+0xb4: the tools' ammunition bar is the
//   battery). Dead or man down the bar goes off.
// RTTeam's branch (a ReplenishingType of 2: the targets' first armoured
// part's share summed) and slot 0x284's stamp (0x004bd4d0's) are used by
// no shipped weapon.
class AbilityBar {
public:
	struct Out {
		bool show = false;      // AbilityBarShow
		bool wrench = false;    // WrenchRepairingShow
		bool valueShow = false; // AbilityValueShow
		float bar = 0;          // AbilityBar
		float value = 0;        // AbilityValue (and PrimaryAmmo when valueShow)
		std::string icon;       // AbilityIconPath (kept from the last time it was set)
		int sound = -1;         // the AbilityHud sound on: 0 healing, 1 repairing, 2 ammo
	};
	// `info`: GameWorld::abilityBar for the local player; `inVehicle` the
	// weapon HUD's +0x21e.
	const Out& update(const game::GameWorld::AbilityBarInfo& info, bool inVehicle);
	// The hide branch (0x007c40c0): no bar, no wrench, no sound.
	const Out& hide();
	const Out& out() const { return m_out; }
	// Sets the HUD variables (PrimaryAmmo too when valueShow).
	void apply(hud::HudManager& hud) const;

private:
	Out m_out;
};

// What the treated player hears (0x007a1c30, each HUD frame until his
// death, 0x007a2386), as a mask of the AbilityHud sounds (1 << 0 healing,
// 1 << 1 repairing, 1 << 2 ammo). With the heal stamp's flags clear
// (received: the armour's 0x00655460) and its tick under 15 old, the
// kit's healingSound (slot 0x48), or in a vehicle with the repaired flag
// its repairingSound (slot 0x4c). With the ammo stamp's flag clear
// (0x004bd700, 0x005f5256) and its tick under 15 old, ammoSound (slot
// 0x50), but not in the frame the player got in or out of a vehicle.
int receivedSounds(const game::GameWorld::AbilityBarInfo& info, bool inVehicle, bool vehicleChanged);
int updateReceivedSupplyHud(hud::HudManager& hud, const game::GameWorld::AbilityBarInfo* info, bool inVehicle, bool vehicleChanged);

// The Titans' consoles and shields on the HUD (Friendly/EnemyStrategic-
// Object%iShow, 0..9; the HUD information layer's +0xa89 + (team - 1) x
// 10, copied for the local team and the other by 0x00448850). Every
// entry is 1 from the round's start (0x00448300, 0x00448760); a destroyed
// object (event 0x18, 0x0063c6a0) whose first templated ancestor has
// vehicleHud.sendDestroyedHudEvent (the vehicle block's +0xb3, the
// component's +0xfb, 0 by default) posts event 2/0x32 with itself, and the
// handler (0x0044b680, case 0x32) clears the entry of the root
// PlayerControlObject's team (1 or 2) at the template's vehicleHud.guiIndex
// (0..9; the consoles 1..4, the AS forcefield none so 0, eu_forcefield_small
// 5). Nothing sets an entry back before the next round. The Titan HUD
// (HudElementsTitans.con) shows a team's console row while entry 0 is 0
// (its shield down) and each console lit while its entry is 1.
class StrategicObjects {
public:
	void reset() { m_alive.fill(true); }
	// A part destroyed: `team` the root's (1 or 2), `t` the part's template.
	void destroyed(int team, const world::ObjectTemplate* t);
	bool shown(int team, int index) const
	{
		return team >= 1 && team <= 2 && index >= 0 && index < 10 && m_alive[static_cast<size_t>((team - 1) * 10 + index)];
	}
	// Sets Friendly/EnemyStrategicObject%iShow for the local team.
	void update(hud::HudManager& hud, int localTeam) const;

private:
	std::array<bool, 20> m_alive {true, true, true, true, true, true, true, true, true, true, true, true, true, true,
		true, true, true, true, true, true};
};

void updateTitanSiloHud(hud::HudManager& hud, const std::vector<game::GameWorld::SiloInfo>& silos, int localTeam);

struct SelectItem {
	int index = 0;       // the item index (1 the knife, 2 the sidearm, 3 the primary...)
	std::string icon;    // weaponHud.selectIcon
	bool usable = true;
};

class ItemSelection {
public:
	void bind(Console& console); // ItemSelection.setReverseItems
	void setReverse(bool reverse) { m_reverse = reverse; }
	bool reverse() const { return m_reverse; }
	// Opens the list (for `seconds`, the selection's +0x20) with the item in
	// hand selected.
	void open(const std::vector<SelectItem>& items, int selectedIndex, float seconds = 2.0f);
	// A weapon key's pick (0x0079c190): the slot of that item index (+0x18;
	// the first without one) flashes, its ItemSlot%iActive toggled every
	// 0.1 s six times (+0x1c, +0x28; 0x0079c050 opens the list again for
	// its seconds at each toggle), the last flash's slot shown again.
	void flash(int itemIndex);
	int flashing() const { return m_flash; }
	// The mouse wheel's moves (the HUD's input 0x00755d50: c_PINextItem,
	// input 0x30, 0x0079c1e0; c_PIPrevItem, 0x31, 0x0079c230): the next
	// slot if it is usable, else the first if that is; the previous one if
	// usable, else the last if usable, else the first. A move selects by
	// the item index (0x0079c120: the open time starts again) and plays
	// "weaponOver"; false when nothing was selected (an empty list, or
	// 0x0079c1e0 finding neither usable).
	bool next();
	bool previous();
	// The open time (+0x20) the next opening or move keeps it up for.
	void setSeconds(float seconds) { m_seconds = seconds; }
	// The selected slot's item index (0x0079bdb0; -1 for none).
	int selectedItem() const;
	// Each frame: the timer and the variables.
	void update(hud::HudManager& hud, float dt);
	bool shown() const { return m_shown; }
	int selected() const { return m_selected; }
	struct Slot {
		bool active = false;
		int index = -1;
		std::string icon;
		float alpha = 1;
		bool usable = true; // the entry's +8 (0x0079c290: slot 0x170)
	};
	const std::array<Slot, 10>& slots() const { return m_slots; }

private:
	bool m_reverse = true; // retail constructor 0x0079bfdd; HUD slot 0 is the bottom row
	bool m_shown = false;   // +9
	int m_selected = -1;    // +0xc
	void select(int itemIndex); // 0x0079c120
	int m_flash = -1;       // +0x18: the flashing slot
	int m_flashCount = 0;   // +0x1c: toggles left
	float m_seconds = 10;   // +0x20: how long it stays open (the constructor's 10)
	float m_timer = -1;     // +0x24
	float m_flashTimer = -1; // +0x28: to the next toggle
	std::array<Slot, 10> m_slots;
};

// The HUD's input pass over the item list (part of 0x00755d50), run on
// the frame's input before the soldier takes it. With the list open (menu
// state 0xb: the wheel's, a key's or an activation's) a press of fire
// (input 8) is the pick: the selected item's index + 0xd (0x0079bdb0,
// clamped to 0xe..0x16) is pressed as that PIWeaponSelect key (0x00583880)
// and fire is cleared, and fire stays cleared until 0.3 s after (the
// list's +0x38 = the time + its +0x30, the constructor's 0.3). Without
// fire, a wheel step (c_PINextItem / c_PIPrevItem, inputs 0x30 / 0x31)
// where the list may open opens it for 2 s (+0x20 = 2.0, state 0xb) and
// moves the selection (0x0079c1e0 / 0x0079c230, "weaponOver"). The wheel's
// input still reaches the soldier (a zoomed launcher's airburst distance,
// 0x005d5440).
struct ItemListInput {
	// Whether the list may open (0x00755d50's param_2 byte 3): on foot
	// unless the weapon in hand is zoomed (its firearm's slot 300), in a
	// vehicle only with the control object's vehicleHud.useSelectionIcons
	// (block +0xbc); never in a demo. The active weapon's +0x14 bit 0,
	// which also forbids it, is the object's disabled flag (0x006f68f0
	// flag 1: a soldier's firearm's disable 0x005c42f0 sets it, its enable
	// 0x005c47d0, run when it is made active, clears it); the rewrite's
	// active weapons are never disabled in place, so it is left out.
	bool allowed = false;
	std::vector<SelectItem> items; // 0x0079c470's list
	int inHand = -1;               // the item index in hand (selected at opening)
	double fireBlockUntil = -1;    // +0x38
	// `item` is the frame's weapon key (0 none), set by a pick; returns the
	// sound to play ("" none).
	std::string apply(ItemSelection& list, bool& fire, int& item, int itemStep, double now);
};

// The item list in a seat (0x0079c470): the control object's PIFire
// group (its weapon list 0, slot 0x70(0)) by item index, each dimmed when it
// can't be selected (0x0079c290: slot 0x170, isSelectable); a seat without
// one lists the soldier's own (player slot 0xb4's list: the kit's weapons,
// `carried`); with the seat's vehicleHud.useSelectionIcons (block +0xbc) and
// a PIAltFire group (slot 0x70(1)) longer than that, the PIAltFire group
// (the list's +0x10 = 1). `find` gives a weapon's template (its
// weaponHud.selectIcon). `dimmed`: the kit slots shown unusable
// (GameWorld::dimmedItems: ItemSlot%iAlpha 0.4, skipped by the wheel).
std::vector<SelectItem> kitSelectItems(const std::vector<std::pair<int, std::string>>& carried,
	const std::function<const world::ObjectTemplate*(const std::string&)>& find, const std::vector<int>& dimmed = {});
std::vector<SelectItem> seatSelectItems(const game::GameWorld::SeatLayout& seat, const world::ObjectTemplate* seatTemplate,
	const std::function<const world::ObjectTemplate*(const std::string&)>& find,
	const std::vector<std::pair<int, std::string>>& carried);

// A seat dot's state (0x007a28e0).
int seatDotState(bool occupied, bool local, int squad, int localSquad, bool sameTeam);

// The personal canopy indicator (0x007a28e0); drop pods are excluded.
bool usingPersonalParachute(const world::ObjectTemplate* occupied);

// vehicleHud.displaySelectionOnEnter on entering a seat (0x007a3920, from
// the enter event 0x007a3cb0 for the local player): with the controlled
// object's flag (block +0xbd) the item list opens for 2 s, unless the
// vehicle HUD's +0xb4 is set. 0x007a28e0 (the seat dots, run just before)
// writes +0xb4 for each occupied seat whose occupant and the local player
// are known: 1 when that occupant's controlled object (player slot 0x4c)
// is a Parachute (class 0xc5a8) whose template's isPod (+0x4cc) is 0, else
// 0; so the last occupied seat decides (0x007a3180 clears it off a
// vehicle). The shipped parachutes don't set displaySelectionOnEnter, so
// only the artillery guns open the list. `lastOccupied` is the last
// occupied seat's controlled template (the vehicle's for the driver).
bool displaySelectionOnEnter(const world::ObjectTemplate* controlled, const world::ObjectTemplate* lastOccupied);

struct SeatDot {
	int state = 0;
	float x = 0, y = 0; // vehicleHud.vehicleIconPos of the seat's object
	// Its occupant (the passengers' names): the name, and 0 none, 1 an
	// enemy, 2 a teammate, 3 the local player's squad.
	std::string occupant;
	int relation = 0;
};

// The passengers' names (0x007a34f0, OccupyingPlayerName%iShow/String and
// OccupyingPlayer%iColor*): per occupied seat "%d. %s" with the seat's
// number (counted over every seat from 1; a player whose slot 0x6c says so
// is "R2D2", never in the rewrite), in the colour table 0x00b3c1e0's
// (0.4, 0.6, 1) for the team, (1, 0.4, 0.4) for the enemy, or the squad's
// (0.4, 1, 0) (DAT_00b3c380); packed into the ten lines from the last
// filled one down (the first name in line count - 1, the last in line 0).
struct PassengerLine {
	std::string text; // "" hidden
	std::array<float, 3> colour {1, 1, 1};
};
std::array<PassengerLine, 10> passengerLines(const std::vector<SeatDot>& seats);

// The other seats' turrets on the vehicle HUD (0x007a2b50 → 0x007a1e00 →
// 0x007a07c0): GunnerAngle (+0x20c) and SecondaryGunnerAngle (+0xb0).
// With the local player in a vehicle, every PlayerControlObject of the
// root's list (its slot 0x64) that isn't a soldier (interface 0xc4d7) or
// his own seat is searched (the seat's subtree, depth first) for the first
// RotationalBundle whose maxSpeed turns on the yaw alone (x not 0, y and z
// 0: 0x006147c0); with the controlled object's
// vehicleHud.showOneSecondaryGunnerAngle (block +0xc1: the APCs' drivers)
// the search stops after the first such seat, found or not. Each bundle
// found (its rotation r, degrees: slot 0x188):
//   - the first bundle seen since entering is kept (+0xa8), a second
//     different one too (+0xac); 0x007a1ee0 clears both as the player's
//     controlled object becomes his soldier again;
//   - without a second one, GunnerAngle = clamp(-r, -180, 180);
//   - with one, the second gives SecondaryGunnerAngle = clamp(-(r +
//     1.5708), ...) and the first GunnerAngle = clamp(r - 1.5708, ...)
//     (the exe adds pi / 2 to degrees before turning them to radians).
// The rewrite's HUD keeps angles in degrees (its picture rotations and
// compasses), so the values are the exe's radians x 180 / pi. The angles
// keep their last values while no bundle is found.
struct OtherSeat {
	bool hasBundle = false; // a yaw-only RotationalBundle under the seat
	int bundle = -1;        // which (the node's +0x20: the seat index here)
	float rotation = 0;     // its yaw rotation, degrees
};

struct VehicleHudInput {
	const world::ObjectTemplate* vehicle = nullptr;
	// The controlled object's template (the seat's PlayerControlObject;
	// the vehicle's for the driver): showOneSecondaryGunnerAngle.
	const world::ObjectTemplate* seat = nullptr;
	std::vector<OtherSeat> others; // the other seats in the root's list order
	float armor = 1;      // its share, 0..1
	float speed = 0;      // m/s
	float climb = 0;      // m/s up
	float altitude = 0;   // over the sea
	// The controlled object's matrix y components (0x007a2b50: [edi+4] the
	// right row's, [edi+0x24] the forward row's): VehicleBanking and
	// AngleOfAttack, the gunships' horizon bar.
	float rightY = 0, forwardY = 0;
	std::vector<SeatDot> seats;
	// The signed requested thrust for the aircraft indicators; retail's
	// corresponding HUD source has no identified writer. The control object's sprint (its slots
	// 0x108 stamina, 0x100 sprinting; the rewrite's vehicles have no
	// stamina of their own, so 1 and not sprinting).
	float torque = 0;
	float seconds = 0; // the frame's time (the stamina text's timer)
	float stamina = 1;
	bool sprinting = false;
	// The repair cells (HudWorld::repairCells, 0x007a1e50): cell n up while
	// true. The HUD's RepairCell%iActive bools are registered 0..9 at +0x335
	// on (0x00790000's loop), and cell n is written at +0x336 + n: n's is
	// RepairCell(n+1)Active, which HudElementsBP1.con's seven pictures show
	// (RepairCell0Active is never set). Cells not listed keep their values.
	std::vector<bool> repairCells;
	// MechFootAnimationValue (+0x244, 0x007a0940 for each PlayerControlObject
	// of the root's list, class 0xc4c2, with an animation system, slot
	// 0x180): its walk cycle (GameWorld::walkCycle; `walking` false without
	// a system: the value stays). mechFootValue makes the value.
	bool walking = false;
	float walkLength = -1, walkTime = -1;
};
// 0x007a0940: 0 while the cycle is under 0.3 s long (or none: -1), else
// sin(2 pi x min(time / length, 1)) + 1, 0..2 over a step cycle (the
// mechs' HUD foot pictures).
float mechFootValue(float length, float time);

class VehicleHud {
public:
	void update(hud::HudManager& hud, const VehicleHudInput& in);
	void clear(hud::HudManager& hud);
	// The passengers' names panel (VehiclePassengersShow, +0x2b6) for 5 s:
	// entering a seat (0x007a394e) or a refused position key (game logic
	// event 0/5 ECGameLogicGLFailedToChangePosition, 0x007a3dd1).
	void showPassengers()
	{
		m_passengersOn = true;
		m_passengersTime = 0;
	}

private:
	bool m_passengersOn = false;  // +0x20
	float m_passengersTime = 0;   // +0x18, against +0x1c = 5 s
	float m_climbAngle = 0, m_climbPrevious = 0; // +0x204 / +0x208
	float m_torque = 0, m_secondTorque = 1;     // +0x210 / +0x21c (the constructor's 0, 1)
	float m_staminaWas = 1, m_staminaTimer = -1; // +0x1d4, +0x23c
	HudBlink m_staminaBlink, m_armorBlink;       // +0x2ac, +0x2b9
	int m_firstBundle = -1, m_secondBundle = -1; // +0xa8 / +0xac (-1: none)
	float m_gunnerAngle = 0, m_secondaryAngle = 0; // +0x20c / +0xb0, degrees
	float m_footValue = 0;                         // +0x244 (0 from 0x007a24c0)
	void gunnerBundle(const OtherSeat& seat); // 0x007a07c0
	// The template's fields, read when the vehicle changes.
	const world::ObjectTemplate* m_template = nullptr;
	std::string m_name;
	bool m_turretIcon = false;
	float m_climbSpeed = 10;
};

// The map relation of a vehicle (0x00781680).
enum class MapRelation { Neutral = 0x10, Friendly = 0x12, Enemy = 0x13, Own = 0x25 };
MapRelation vehicleRelation(bool hasOccupant, bool localInside, int occupantTeam, int vehicleTeam, int localTeam);
// Relative map colours; squad applies only to a friendly player or vehicle.
std::array<float, 4> mapRelationColor(MapRelation relation, bool squad = false);
// Whether the map shows the vehicle, its texture and size; false when not.
struct VehicleMarker {
	std::string texture;
	float width = 16, height = 16;
	bool asPlayer = false; // usePlayerIcon: draw the occupant
	// miniMapIconOffset (miniMapIconOffsetInside while inside; block
	// +0x100 / +0x108, 0x0077dd70 into the marker's +0x20): pixels, the icon
	// drawn that far from its point in its own frame and turned about the
	// point (0x0077c610: the rectangle floor(point + offset - size / 2), the
	// turn's pivot the rectangle's centre - offset). The Titans' 0/8 and
	// 0/10.5 (0.94/11.2 the PAC's inside).
	float offsetX = 0, offsetY = 0;
};
bool vehicleMarker(const world::ObjectTemplate& vehicle, MapRelation relation, bool inside, bool spotted, VehicleMarker& out);

// A template's map fields (the VehicleHud component, 0x00637b30's
// defaults), read once per template:
//   - miniMapInfo (0x00636220, lower-cased: "icon" 0, "reload" 1, "all" 2;
//     "Icon" by default): what the map draws (0x00793b60's switch). 0 the
//     icon; 1 the reload icon (slot 0x144, 0x0077dee0: miniMapReloadIcon
//     at miniMapIconSize) with its wipe; 2 (the Titan silos) the
//     background (slot 0x148, 0x0077df60: miniMapBackgroundIcon) and the
//     reload icon, both layers of the icon (mini_reloadComposite, through
//     its texture's slot 0x7c), so the background and the wiped reload
//     ring show.
//   - the wipe (0x0078a990): a fan from the top centre over 2 pi - 2 pi x
//     the seat's gun's progress (slot 0x94), none for a neutral one
//     (relation 0x10); the reload texture's alpha is cleared and the fan
//     written, so the ring shows over the time still to go.
//   - spottedIcon / spottedIconSize (16; 0x0077dd70 with its spotted flag,
//     from 0x0077dfe0 for what spotting reveals): the kits' mini_Soldier.
//   - miniMapIconOffset / miniMapIconOffsetInside (0, 0; VehicleMarker).
//   - zoomOnMinimap (block +0xb0, 0x00793b60 at 0x0079429c): such a
//     vehicle (the Titans) isn't drawn on a map node at zoom index 2
//     (+0x74c) while the local player's overhead view is on (player slot
//     0xdc, +0x8f, set with +0x8e by 0x00593840: the commander's overhead
//     camera), whose picture shows the Titan itself.
//     It also forces size and offset to scale with the projected map
//     (0x00795379 -> 0x0077bdd0), rather than remaining fixed pixels.
// The silo icons' files are numbered frames (mini_titanSilo_01..06,
// mini_reload_01..06); the frame is the silo's place in its control
// points' order here (the frame's pick, through the texture's own frames,
// isn't traced).
struct MapIcons {
	std::string icon, iconInside, reload, background, spotted;
	std::array<float, 2> size {16, 16}, sizeInside {16, 16};
	std::array<float, 2> offset {0, 0}, offsetInside {0, 0};
	float spottedSize = 16;
	bool zoomOnMinimap = false;
	int info = 0;
	int vehicleType = -1;
	bool showOnEnemy = false, always = false, usePlayerIcon = false;
};
// Cached by template (checked against its name and its number of
// settings, as templates can be made again).
const MapIcons& mapIcons(const world::ObjectTemplate& t);
// zoomOnMinimap's test (0x00793b60): hidden on a map at zoom index 2 while
// the local player's overhead view is on.
bool hiddenOnZoomedMap(const MapIcons& icons, int zoomIndex, bool overheadView);

// The controlled object's vehicleHud flags (its template: a seat's
// PlayerControlObject, the vehicle's for the driver, the soldier's on
// foot; 1 by default, 0x00637b30):
//   - standardHelpEnabled (block +0xbb): the help manager's (0x00646cb0)
//     exit-vehicle message 0x48 (case at 0x00648906: in a vehicle that isn't
//     a LadderContainer, 0x9c46) and enter-vehicle message 0x47 (0x006487db:
//     on foot, a vehicle within 3 m, the controlled object not a Ladder,
//     0x9c40) need it; the static guns, the parachute and the bipods set 0.
//   - useVehicleCommRose (block +0xbe): the radio key (0x0075be30) opens
//     the vehicle's radio rose (menu state 6, RadioVehicle) when the
//     controlled object isn't the soldier, that rose is enabled (its slot
//     0x1c, +5: 1 from 0x007b88e0) and the flag is set; else the soldier's
//     (state 5, Radio) if that is enabled. The static AA / AV guns set 1,
//     the parachute, LadderContainer and the bipods 0.
bool standardHelpEnabled(const world::ObjectTemplate* controlled);
bool usesVehicleCommRose(const world::ObjectTemplate* controlled);
// The armour the vehicle HUD shows (0x007a18a0): the first armour up the
// controlled object's parents (+0x34, from the object itself: a gunner's
// seat without one shows its vehicle's); with vehicleHud.useChildArmor
// (block +0xba, the template's +0x102, setter 0x006375f0; executor
// 0x0055427a) the object's own armour or the first of its children's
// with one, depth first (0x005c6460: +0x48, then slot 0xec's first child
// and its +0x38 siblings). The 12 Titan gun hubs (eu_aacannon_hub,
// as_groundcanone3_00_hub ...) set it: the hub has no armour of its own,
// its gun (eu_aacannon ...) has, and the hub's parent is the Titan. The
// template with that armour here (the controlled template itself when it
// has an Armor component), null when the template doesn't set the flag
// or nothing below it has armour.
const world::ObjectTemplate* childArmorTemplate(const world::ObjectTemplate* controlled,
	const world::ObjectTemplateManager& templates);
// The vehicle views' post-processing (the PostProcess component's
// values to PostProductionFrameWork, asked through the HUD manager's slot
// 0x2b8 -> 0x007a0080 with the gui index shown, the HUD's +0xa0): the
// runtime VehicleHud's slot 0x40 (0x006573a0) gives the seat's own when
// its vehicleHud.guiIndex (template slot 0x30, +0x134) and
// vehicleHud.enablePostProcessingOnGuiIndex (slot 0x15c, +0x11c, default
// -1 at 0x00637b30; executor 0x00554a71, setter 0x006376c0) both equal the
// index shown; else its first weapon's (slot 0x78(0)) when that one's
// weaponHud.enablePostProcessingOnGuiIndex (its HUD template's +0xdc)
// equals it; else the second's (0x0042b2f0 slot 0x78(1)) the same way.
// The 48 shipped seats that set the vehicle's set it to 1 with guiIndex 0
// (61 on one), so only the weapons' turn it on.
bool seatPostProcessing(const world::ObjectTemplate* controlled, const world::ObjectTemplate* weapon,
	const world::ObjectTemplate* second, int shownGuiIndex);
// The weapon HUD's gui index (the runtime WeaponHud's slot 0x38,
// 0x00657a70): altGuiIndex (the template's getter slot 0x38) while the
// firearm is zoomed (its slot 300: the zoom level not 0, at once, before
// the field of view gets there), unless it is -1 (unset); else guiIndex
// (slot 0x30). (The block's switchGuiOnCamera branch, slot 0xd8, compares
// the seat camera's id instead; no shipped template sets it.) 0 when
// neither is set. Its first test: with `sprintTest` (guiSprintTest) a
// weapon whose weaponHud.disableOnSprint is set (the block's +0xd8, the
// component's +0x120, getter slot 0x13c 0x00638fd0) shows 0, no overlay
// (79 shipped hand weapons set it: their crosshair overlays go while the
// soldier sprints).
int weaponGuiIndex(const world::ObjectTemplate* weapon, bool zoomed, bool sprintTest = false);
int updateSoldierWeaponHud(hud::HudManager& hud, const world::ObjectTemplate* weapon, float deviation,
	bool zoomed, bool sprintTest, bool crosshairActive);
// The argument 0x007a01e0 hands the gui index getters (VehicleHud slot
// 0x3c, WeaponHud slot 0x38): on (1) unless the HUD's sprint flag is off
// and its weapon flag on. The sprint flag (+0x2a8) is the control
// object's sprint (slot 0x100: the soldier's from the player HUD
// 0x007a0f80, a vehicle's boost from 0x007a2e60); the weapon flag (+0x334,
// 1 from the HUD's constructor 0x007a24c0) the soldier's slot 0xa4
// (0x00586580, on its +0x18c interface): true while no jump timer runs
// (soldier +0x3f4, +0x40c at or below 0), or with a thrown, explosives
// or camouflage weapon in hand (fire comp 0x94de / 0x94df, ammo comp
// 0x94f1). `weaponReady` is that flag.
inline bool guiSprintTest(bool sprinting, bool weaponReady = true)
{
	return sprinting || !weaponReady;
}
// The soldier's slot 0xa4 (0x00586580), the HUD's weapon flag: true
// while neither of the jump hold's timers runs (`jumpHold`, soldier +0x3f4
// and +0x40c: a second after a jump, 0.6 s after rising from prone), or
// with a weapon in hand whose template has a ThrownFireComp (0x94de), an
// ExplosivesFireComp (0x94df) or a CamouflageAmmoComp (0x94f1); false
// otherwise, and with no weapon in hand. The HUD (0x007a0f80) takes it on
// foot only: in a seat it keeps the last value (1 from 0x007a24c0).
bool soldierWeaponFlag(bool jumpHold, const world::ObjectTemplate* weapon);
// The camera modes a HUD component shows its gui index in
// (vehicleHud / weaponHud .showOnCamMode and .addShowOnCamMode: the
// template's list at +0x110 / +0x10c, checked by slot 0xd4 / 0xe4,
// 0x006363f0 / 0x00638180); {1}, the Inside view, unless the template
// changes it. `component` is "vehicleHud" or "weaponHud".
std::vector<int> showOnCamModes(const world::ObjectTemplate* t, const char* component);
// The gui index a seat shows (GuiIndex, the HUD's +0xa0, 0x007a01e0):
// with no VehicleHud on the controlled object, its first weapon's
// (weaponGuiIndex) whatever the camera; with one, the runtime
// VehicleHud's slot 0x3c (0x00657660), by the camera mode of the
// control object's camera (slot 0x48 -> 0x1c; 1 without one):
//   - without vehicleHud.useChildHud, its first weapon's (0x78(0), the
//     WeaponHud at +0x6c) gui index when not -1, shown when the weapon
//     lists the mode (the runtime WeaponHud's slot 0x48, 0x00657c50: the
//     template's list, or the control object's camera being a projectile,
//     interface 0x94c1: the TV missiles' view); otherwise 0 if the list
//     has more than one mode, or only one that isn't -1. A first weapon
//     at -1 (the horn) gives way to the second (0x78(1)), shown only in
//     its listed modes;
//   - with useChildHud, the soldier's weapon (the occupant's, slot 0x10 ->
//     0xb4) the same way, shown only in its listed modes;
//   - without such a weapon, the vehicleHud.guiIndex (slot 0x30), shown
//     only in the vehicle HUD's listed modes.
// So a seat's crosshair overlays go in the Chase and other outside views
// and stay only where the template adds the mode (addShowOnCamMode 2:
// the nose views of the walkers, the gunships' pilot guns, the AA gun).
// The function's first test: with the sprint test on (guiSprintTest) a
// vehicle HUD whose vehicleHud.disableOnSprint is set (+0x107, getter
// slot 0x78 0x00637620) shows 0; the weapons get the same test
// (weaponGuiIndex). No shipped vehicle sets it.
struct VehicleGuiInput {
	const world::ObjectTemplate* controlled = nullptr; // the seat's PCO, the vehicle for its driver
	const world::ObjectTemplate* weapon = nullptr;     // its first weapon (0x78(0))
	const world::ObjectTemplate* second = nullptr;     // the second (0x78(1), the PIAltFire group's)
	const world::ObjectTemplate* child = nullptr;      // the occupant's own weapon (useChildHud)
	int cameraMode = 1;                                // game::camera::Mode (1 Inside, 2 Nose, 3 Chase ...)
	bool projectileCamera = false;                     // the view rides a guided round
	bool zoomed = false;
	bool sprintTest = false; // guiSprintTest: 0x007a01e0's argument
};
int vehicleGuiIndex(const VehicleGuiInput& in);
// vehicleHud.useVehicleCameraRotation (block +0xc0, the template's +0x108,
// getter slot 0xdc; the sentry guns and the drop pod): the map node
// (0x00793b60, at 0x00794f03) turns the object's icon by the yaw of its
// first Camera child (0x005c6430 with class 0x9472, 0x00998670) instead
// of its own. The name of the yaw bundle (a RotationalBundle) that carries
// that camera, depth first from the template; "" when the flag is off, or
// no camera hangs under one (the icon keeps the object's yaw).
std::string cameraRotationBundle(const world::ObjectTemplate& t, const world::ObjectTemplateManager& templates);
// An order's minimap icon (Bf2MenuMapNode 0x0078b110, the textures of
// 0x00786b7a..): the squad's orders through 0x00791090, its leader's
// (squad slot 0x10, 0x004c2ee0; 0x00779e50) from the table at +0x954, the
// commander's (slot 0x14, 0x004c2ef0; 0x0077a1a0) from +0x97c, each by
// the order's kind: 0 orbit_strike, 1 force_strike, 2 icon_UAV, 3
// icon_supplies (Ingame/Commander/tools/ and Ingame/Minimap/Icons/), 4..9
// orderMove, orderAttack, orderDefend, orderRepair, orderDestroy,
// orderMine (+ "Commander" for the commander's). "" past 9 (the
// squad's slot 10 holds orbit_strike again, the commander's nothing:
// +0x97c and +0x9a4 are written twice).
std::string orderMapIcon(int kind, bool commander);
// A numbered frame of an icon without an extension (mini_titanSilo +
// 2 -> mini_titanSilo_02.dds); a name with one stays.
std::string iconFrame(const std::string& icon, int frame);
// The reload wipe's sweep (radians): 2 pi x the share of the reload still
// to go; 0 when loaded or for a neutral one.
float reloadSweep(float reloadLeft, float reloadTime, MapRelation relation);

// Red radar and spot markers: the kit's spotted icon on foot, or the
// occupied vehicle's authored map icon once for its whole crew.
struct RadarMarker {
	std::string texture;
	float x = 0, z = 0, size = 16, yaw = 0;
};
std::optional<RadarMarker> radarContactMarker(game::GameWorld& round, const game::GameWorld::PlayerInfo& contact);
std::vector<RadarMarker> radarMarkers(const host::HudWorld& world, game::GameWorld& round, const std::vector<int>& revealed);

// The radio calls on the map (Bf2MenuMapNode's marker list +0xa94, its
// entries 0x34 bytes from 0x00790d60: the texture, the id, the size, the
// type, the time +0x14 and its total, a delay +0x18):
//   - a call (0x007918d0 case 0x33..0x37: the call's message, the caller's
//     soldier by its ghost; the local player's own from the game's slot
//     0xd8): one of a teammate other than the local player, when the local
//     player's kit can answer it (the kit's slot 0x38 bytes: [0] heal for
//     0x33 medic and 0x36 / 0x37 revive, [2] ammunition for 0x34, [1]
//     repair for 0x35; +0x7f, which would take any call, has no writer but
//     the constructor's 0), drops the caller's marker (0x007845c0) and
//     puts one of type 4 on him for +0xac8 = 12 s (+0xac0 0.5 and +0xac4 1
//     the blink's) in the call's icon (slot 0x110, 0x0077ac70: mini_Medic,
//     mini_Ammo, mini_Repair, mini_Revive). The local player's own call
//     sets +0x7c (medic, revive), +0x7d (ammunition) or +0x7e (repair);
//   - those flags last one draw (0x00795620 clears them at its end): each
//     teammate drawn (the soldiers 0x00792980, a vehicle's rider
//     0x00793b60) whose kit can answer one gets a marker of type 4 in its
//     icon (medic, then repair, then ammunition) with no time and a 12 s
//     delay, unless he has a marker (0x00790d60 adds only for an id
//     without one, but for type 3);
//   - each frame (0x007840c0) a marker's delay counts down, then its time;
//     one with neither left goes;
//   - a teammate with a marker is drawn in its icon, 16 px (0x007841e0 ->
//     slot 0xf0 with 0x10, 0x00781900: a call icon white), the call icons
//     on the map's top layers (0x007829c0: 0x1b medic / revive, 0x1c
//     repair, 0x1d ammunition); how he is drawn is mateMarker's.
// The marker list's other entries (the reports' vehicles, the radar's
// blips) are kept apart here (RadarMarker, GameWorld::radarContacts).
class MapCalls {
public:
	struct Kit {
		bool heal = false, repair = false, ammo = false; // the kit's slot 0x38 bytes [0], [1], [2]
	};
	// A call heard: the caller (a player id) and his team, the code
	// (0x33..0x37), the local player, his team and kit.
	void call(int caller, int callerTeam, int code, int localPlayer, int localTeam, const Kit& local);
	struct Mate {
		int player = -1;
		Kit kit;
	};
	// A draw: the teammates drawn (not the local player) take the local
	// player's own call's flags, which then clear.
	void place(const std::vector<Mate>& drawn);
	void tick(float seconds);
	// The icon a player is drawn in ("" none).
	std::string icon(int player) const;
	void clear() { m_markers.clear(); m_medic = m_ammo = m_repair = false; }
	static std::string iconOf(int code); // 0x0077ac70

private:
	struct Marker {
		int player = -1;
		std::string texture;
		float time = 0, delay = 0;
	};
	bool has(int player) const;
	std::vector<Marker> m_markers;
	bool m_medic = false, m_ammo = false, m_repair = false; // +0x7c, +0x7d, +0x7e
};

// A teammate on the map (Bf2MenuMapNode's players, 0x00792980). Each is
// three markers (the icon at -0xd8, the arrow at -0xa0, the health bar at
// -0x68 of its frame, 0x00792ad0..0x00792be2), the icon's 0x34-byte record
// (0x0077d5d0: the point, colour +8, size +0x18, offset +0x20, angle +0x28,
// texture +0x2c and +0x30, kept on the map):
//   - the icon (slot 0x138, 0x0077d9f0, with toggleShowKits' +0x3c1 off
//     and the kit filter's bit 7 on): a commander (player slot 0x128) 32
//     px in mini_commander2 (+0xa1c; mini_commander1 +0xa18 for another
//     team's), a squad leader (slot 0x150) 16 px in his squad's
//     SquadLeaders/mini_Squad_%d_small (slot 0xfc, 0x0077aa20), both with
//     the arrow; else 16 px mini_Soldier (+0xa28) without it;
//   - turned by his control object's heading (slot 0x4c's matrix, the
//     map's turn +0x80c less atan2 of its forward, 0x007938e5..0x007939f9):
//     the arrow when he has one, else the icon;
//   - its colour (slot 0xf0, 0x00781900, outside the map menus and the
//     commander screen): the squad's (0.4, 1, 0) (0x00b3c360's [2],
//     0x00b3c1c0 = 0x00a0bb60) when he shares the local player's vehicle
//     (the same root, 0x006f1d70) and the local player has a squad, or is
//     in the local player's squad and isn't the commander; the commander
//     on foot or on a ladder (LadderContainer, 0x9c46) in his icon white;
//     else the team's (0.254, 0.552, 0.89) (0x00b3c260's [2] =
//     0x00a0be60). The list +0xad0 that would make him (0, 1, 1)
//     (0x00780290 -> 0x00b3c460) is never filled. Its alpha is the map's
//     icon alpha (+0x79c);
//   - with a call's marker (0x007841e0, type 4) the icon is the call's,
//     white at alpha 1 (0x00781900's first test; +0x14 left at 1), not
//     turned (type 4 clears the turn flag), and for the medic, repair and
//     ammunition icons (not the revive) the arrow is mini_medicArrow at 16
//     px (+0xa5c, 0x00793585), drawn for a plain soldier too; a squad
//     leader's revive call keeps his heading arrow, unturned;
//   - the arrow is mini_headingArrow (+0xa20) at 32 px in black (0, 0, 0,
//     the icon's alpha), at the icon's point (0x00793b22: the icon's,
//     after it is kept on the map). mini_medicArrow is a small black
//     pointer at the top of its 16 px: with the call icon, a pin.
//   - the need disc (mini_Health, +0xa2c, 16 px; the main map's alone,
//     +0xb17): when the local player's kit heals or gives ammunition (its
//     Ability's slot 0x38 bytes [0] / [2], through game slot 0xac and
//     0x00590430) and his control object is within 150 m of the
//     teammate's soldier (slot 0xb4; 0x0077b340, in 3D): a healer measures
//     the soldier's armour (hit points over maxHitPoints, slots 0x3c /
//     0x8c), else an ammunition giver the weapon in his hand (the
//     PlayerControlObject's +0x1f8, firearm 0x94c0 slots 0xb8 magSize and
//     0xa8 nrOfMags both 0 or more: (slot 0xb0, the magazines with the
//     gun's, less 1) over nrOfMags). Below a half it is drawn under the
//     icon in (1, the share, 0) at the icon's alpha (0x00793a45..
//     0x00793af9).
// Drawn in that order: the disc, the arrow, the icon. The kit icons of
// Minimap.toggleShowKits (+0x3c1: 15 px, game slot 0x64, unturned) and
// the kit filter (setPaintKit, +0x3f4, bit 7 the leaders') aren't
// rewritten: no shipped script calls either.
struct MateInput {
	bool commander = false, squadLeader = false;
	int squad = 0;      // his (player slot 0x120); 0 none
	int localSquad = 0; // the local player's
	bool sharesVehicle = false; // the local player's control object has the same root
	bool onFoot = true;         // his control object is his soldier, or a ladder
	float yaw = 0;              // his control object's heading, degrees clockwise from north
	std::string call;           // MapCalls::icon ("" none)
	std::optional<float> need;  // the disc's share (see above), mateNeed
};
struct MateMarker {
	// 0x00781680 types his control object: his soldier 0x17/0x18 (a ladder
	// kept here as on foot), a vehicle seat 0x10..0x13/0x25, which clears
	// the draw (0x00792f9e) unless a call's marker shows (0x007934e8).
	bool drawn = true;
	std::string texture;
	float size = 16;
	float color[4] = {1, 1, 1, 1};
	float yaw = 0;
	bool iconAlpha = true; // takes the map's icon alpha
	bool arrow = false;
	std::string arrowTexture;
	float arrowSize = 32;
	float arrowYaw = 0;
	bool disc = false;
	float discColor[4] = {1, 0, 0, 1};
};
MateMarker mateMarker(const MateInput& in);
// A vehicle icon's colour (0x00793b60 at 0x007950bc -> slot 0xf0,
// 0x00781900, with the player 0x00781680 picked: the local player when
// he is inside, else an occupant): with a player, his colour as a
// teammate's (mateMarker: the squad's green when he shares the local
// player's vehicle or squad, else the team's blue; table 0x00b3c260[1]
// red for another team's); without one, mapRelationColor. So the local
// player's own vehicle, a Titan's gun seat included, stays blue (or
// green), never the neutral white.
std::array<float, 4> vehicleMapColor(MapRelation relation, const MateInput* occupant);
// Another player's radio line (local message 2/0x41 -> 0x007918d0 case
// 0x41, 0x00791bd3) puts a type 1 marker on him (0x00790d60: +0xac8 =
// 12 s); while it lasts his soldier's or vehicle's icon (0x007841e0 case
// 1) turns (1, 1, 0) (0x00a0bf80 via 0x00b3bf40) in the first half of
// each second (+0xab4 by +0xac0 0.5 / +0xac4 1.0, 0x0078f778) and keeps
// its own colour in the second. `clock` the HUD's seconds.
bool radioFlashOn(float flashLeft, float clock);
// The disc's share for a teammate (none: not measured): his soldier's
// health share (-1 without armour) and the weapon in his hand's
// magazines (with the gun's), nrOfMags and magSize (-1 without a
// firearm), with the local player's kit and the distance between them.
std::optional<float> mateNeed(bool localHeals, bool localGivesAmmo, float distance, float health, int magazines, int nrOfMags,
	int magSize);

} // namespace dice::hfe::menu
