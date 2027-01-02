// The 3D name tags and object icons: the names over friendly soldiers and
// vehicles, the medic's health bars, the enemy's name when aimed at, the
// control points' icons with their distances.
//
// In the original these are RendDX9.dll's NametagManager (the class
// dice.hfe.geom.NametagManager, vtable 0x101d6c80; its frame 0x100f3490)
// with its NametagRenderer (the bars 0x1016c1e0, the icon passes from
// 0x10168890, Shaders/Nametag), fed by BF2142.exe's game objects (the
// manager looked up by 0x0043ab00; object tags added through its slot 0x30,
// 0x100f40d0, from the templates' Nametag component, 0x0063b760). The
// rewrite builds them as HUD quads in the 800 x 600 screen, under the HUD.
// See docs/engine.md "Name tags".
#pragma once

#include "Hud/Hud.h"

#include <unordered_map>
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace dice::hfe {
class Console;
namespace io {
class FileManager;
}
namespace world {
class ObjectManager;
class ObjectTemplate;
}
namespace game {
class GameWorld;
}
namespace geom {
struct MeshFile;
}
namespace host {
class HudWorld;
}
} // namespace dice::hfe

namespace dice::hfe::nametags {

// nametags.* (RendDX9's .data defaults; nametags.con sets none of them).
struct Settings {
	float maxFriendlyDistance = 120;        // 0x101f6768
	float maxCallDistance = 150;            // 0x101f673c
	float vehicleNametagOffset = 0.45f;     // 0x101f676c
	float vehicleNametagOffsetFactor = 0.35f; // 0x101f6770
	float deathFadeOutTime = 0.6f;          // 0x101f6778
	float manDownFadeOutTime = 14;          // 0x101f6774
	float playerCullNear = 100;             // getCullDistance(TTPlayer).x, 0x101f67a8
	float playerCullFar = 300;              // getCullDistance(TTPlayer).y, 0x101f67ac
	float aimedFriendlyDistance = 500;      // an aimed-at friendly's range
	float aimCone = 0.99999f;               // DAT_101f6744, 0x100ef4c0
	float circleRadius = 0.65f;             // GSNameTagCircleRadius (glueToEdge)
	// The view's fog (renderer.fogStartEndAndBase: start, end, base, the
	// fourth), which fades the enemies' tags (0x100f09b0 on the fog's
	// FogRange constants, the fog object's +0xb8, 0x100355c0); an end at
	// or before the start: no fog.
	std::array<float, 4> fog {0, 0, 0, 0};
};

// 0x100f09b0: how much of a tag at distance d shows through the fog,
// FogRange (r0..r3 = 1 / (e - s), -base / (e - s), -s / (e - s), e / (e - s)):
// clamp(max(r3, d r1 + r3) - (d r0 + r2)^3, 0, 1) (the CRT pow's exponent
// taken as calcFog's cube); 1 without fog.
float tagFog(const std::array<float, 4>& startEndAndBase, float distance);

// A tag's fade (tag +0xa0 the timer, +0xa8 the alpha).
struct Fade {
	float alpha = 0;
	float timer = 0;
	// 0x100eefd0: waits `delay` while still faded out, then alpha += dt / time.
	void in(float seconds, float delay, float time);
	// 0x100ef070: alpha -= dt / time; the timer starts over.
	void out(float seconds, float time);
};

// The colour indices (tag +0x5c): ColorArray's rows in Shaders/Nametag.
enum Colour { Neutral = 0, Enemy = 1, Team = 2, Squad = 3, Highlight = 4 };

// One player's tag this frame, as 0x100f0e60 / 0x100f0310 decide it.
struct PlayerTagInput {
	bool friendly = false;
	bool sameSquad = false;
	bool commander = false;
	bool alive = true;
	bool manDown = false;
	bool sameVehicle = false; // in the local player's vehicle: no tag
	bool aimedAt = false;
	bool localMedic = false;  // the local kit revives (manDownFadeOutTime)
	float distance = 0;       // horizontal, metres
};
// Advances the fade and returns the tag's alpha (0: not drawn).
float playerTagAlpha(const Settings& settings, const PlayerTagInput& in, Fade& fade, float seconds);
// The colour index (0x100f0310's end).
Colour playerTagColour(const PlayerTagInput& in);
// The network marker (RendDX9 0x10169a70, technique nametag_barIcons, drawn
// after the names, bars and icons): ICNetworkEnemySmallCircle 0xa3 (the
// red diamond) over an enemy, ICNetworkFriendlySmallCircle 0xa0 over a
// friend (0x10169cdf), at the tag's icon point (transform set 0, +0x88),
// in the tag's colour. For a living, uncloaked player tag (vehicle: its
// first occupant's) that is not the crosshair's selection (+0xc4), whose
// text point is in view (+0xc2), not pulled to the screen's edge (+0xc0),
// and that is revealed by a squad report (flag 0x800000), aimed at (+0xc3)
// or of the local squad. Unless revealed, its point is only kept while the
// name shows (0x100f392b: tag alpha over 0.01). The alpha is the renderer's
// player fade only (FadeOut: 1 to playerCullNear, 0 at playerCullFar), not
// the name's.
struct NetworkMarkerInput {
	bool friendly = false, sameSquad = false, alive = false;
	bool revealed = false, aimedAt = false, selected = false;
	bool onScreen = false, clamped = false;
	float tagAlpha = 0; // the name's (playerTagAlpha)
	float distance = 0;
	// An object tag's own range (+0x48: min(maxEnemyDistance, maxDistance)
	// unless inverseTeamSpecific, 0x100f4213): FadeOut 1 to a third of it
	// (0.33), 0 at it; 0 for a player's tag (the cull range above).
	float fadeRange = 0;
};
// The decoy's marker (0x00508590 -> slot 0x1c, 0x100f3d30): the reveal
// marks the reported enemy's decoy (decoyOf) instead, an object tag of flag
// 0x10000000 (0x100f4280: a TargetObject of TTDecoy) that the marker pass
// (0x10169b63) draws for an enemy owner at its text point, its fade range
// the DecoyObject's 60 m; and the soldier keeps none while the decoy is
// within kDecoyCover across (0x9248f0).
constexpr float kDecoyCover = 60;
// The icon id, or -1 for none; `alpha` its alpha.
int networkMarker(const Settings& settings, const NetworkMarkerInput& in, float& alpha);
// The marker's second colour (ColorIndex2, 0x1016a113), which it blinks
// towards by (1 - min(d / 150, 1) / 2) x the blink (CrossFadeValue): white
// with a call's icon (+0x64), the highlight with a radio flash (+0x68;
// white when the tag's own colour is the highlight), else its own colour.
Colour markerSecondColour(Colour own, int callIcon, bool flash);
// The squad's network icon over the same tags (0x101691c0, drawn after the
// markers, 16 px up from the text point at the marker's alpha and colours):
// with a squad member's networkableHudShowKit (ability +0x10) the kit's
// ICObject + KitType (player vt+0x1a4: Recon 0 .. Engineer 4) on foot,
// with networkableHudShowVehicle (+0x11) the vehicle's icon (the
// manager's slot 0x74, vehicleIconId) aboard; -1 for none.
int networkSquadIcon(bool showKit, bool showVehicle, bool aboard, int kitType, int vehicleIcon);
// The distance shown (0x100f0be0 / 0x100ef120): truncated to whole metres,
// kept until it changes by more than 0 / 2 / 5 / 9 m below 25 / 250 / 400
// m / beyond.
int shownDistance(int shown, float distance);

// The player's own icon (tag +0x60, 0x100f0310): a squad leader's
// ICObject + 25 + his squad, the commander's ICObject + 25, a soldier
// ICObject + 10 (0x5a), one in a vehicle the vehicle's (vehicleIconId).
int playerIconId(bool squadLeader, int squad, bool commander);
// A vehicle's icon (0x100f0310 through the vehicle root template's 0xc4c4
// interface → the NametagManager's slot 0x74, 0x100ee590): by its
// setVehicleType (slot 0x34, template +0x3d8, 0x1b by default from
// 0x005cd9e0; the VT names of 0x004d.. 0..0x1a): tanks 0x5f, the APC,
// none, armoured cars and tank hunters 0x5d, scout cars 0x5c, aircraft
// 0x61, AA guns 0x64, stationary MGs 0x65, ships and boats 0x60, AT guns
// 0x66, VTAA 0x5e, attack helicopters 0x62, transport ones 0x63, landing
// craft, snipers and infantry 0x5a; any other by its vehicleCategory
// (slot 0x24: VCLand 0x5b, VCSea 0x60, VCAir 0x61, VCHelicopter 0x62)
// unless the vehicle draws its occupant (vehicleHud.usePlayerIcon, the
// HUD data's +0xb8): 0x5a.
int vehicleIconId(int vehicleType, int vehicleCategory, bool usePlayerIcon);
// setVehicleType's name (VTHeavyTank 0 .. VTInfantry 0x1a), 0x1b for none.
int vehicleTypeOf(const std::string& name);
// An order's 3D icon (0x100f4620): ICSquadOrder 0x3d.. for the squad
// leader's, ICCommanderOrder 0x43.. for the commander's, by the order's
// map kind (MapMove 4 .. MapRepair 7: 0x39 / 0x3f + it).
int orderIconId(bool fromCommander, int kind);
// A request's icon (0x100f44d0: kind 0 the orbital bombardment's 0x7a, 1
// the orbital strike's 0x79, 2 the UAV's 0x7b, 3 the supplies' 0x7c; the
// selected ones 0x7e / 0x7d / 0x7f / 0x80).
int requestIconId(int kind, bool selected);

// An object tag's refresh (RendDX9 0x100f40d0, each time BF2142.exe pushes
// the object's runtime Nametag, vtable 0x00989450, to the manager's slot
// 0x30: as it's made, on its team's change, on each drop of the hit points
// with armor.addNametagOnDestroy). The tag info's block (slot 0x38: the
// template component's +0x10..: the offset, type, colour,
// healthActivationLevel +0x14, useBoundingRadius +0x18, the distances, the
// flags +0x24) and icons (slot 0x44(i), 0x006585a0: 3dMapIcon (component
// +0x38) for 0, secondary3dMapIcon (+0x3c, the component's getter slot
// 0x38) for 1, each plus the object's own offset +0x10 / +0x14, 0 unless
// slot 0x40 sets it).
//   - The icon: with healthActivationLevel under 100, the first armour up
//     from the object (+0x48, then the parents +0x34) whose percent
//     (armour slot 0x40) is at or below the level sets tag flag 0x1000000
//     and takes icon 1, the secondary; else icon 0. (Shipped: the Titans,
//     49 / 50 to 53 / 54 at 60 %.)
int objectTagIcon(int icon, int secondaryIcon, float healthActivationLevel, float percent);
//   - The point: the offset (+0x2c..+0x34), its height raised by the
//     object's radius (object slot 0x8c) when useBoundingRadius (block
//     +0x18, the component's +0x28, getter slot 0x100; 1 by default from
//     0x0063b760). Shipped with it on: the sentry gun, the missile silos,
//     the spawn beacon, the supply hubs and the MiniMed; every other
//     show3dIcon template sets it 0.
std::array<float, 3> objectTagPoint(const std::array<float, 3>& position, const std::array<float, 3>& offset,
	bool useBoundingRadius, float radius);
//   - The bar (RendDX9 0x1016c1e0, the health-bar pass over every tag): an
//     object tag (kind 3) of the local team or of none (tag +0x74 against
//     the player's slot 0xf8) whose template sets Nametag.showArmor (flag
//     0x4000000, the template's +0x33 bit 4) or showSupply (0x8000000, bit
//     8) joins it. At 0x1016c64f: a player whose kit repairs (its Ability's
//     second byte, the engineer), or a showArmor object, goes to the
//     armour branch, which only draws a bar for a tag whose state (+0xc8)
//     another path set: none for these, so no bar; a showSupply object
//     shows its SupplyObject child's (class 0x9c47) storage, +0x194 over
//     the template's sharedStorageSize +0x2bc, at any level (the 0.5 test
//     at 0x1016c7a5 is skipped for showSupply), its state 2 / 4 / 3 by
//     healSpeed / refillAmmoSpeed (the bar icons' pass, nametag_barIcons);
//     a support player (ammo, third byte) reaches that branch only for
//     showSupply objects. The fill (0..1) or -1 for no bar.
//     The object tag's other way in (kind 3 at 0x1016c52e): with the
//     tag's +0xc4 and flag 0x800000 (0x1016c555) it goes straight to the
//     branches above, and with 0x10000000 too (0x1016c59c) to the
//     object's owner (its interface 0x94c1, slot 0x50: a living player of
//     another team), whose control object's armour bar it would show
//     (state 2 on foot, 1 in a vehicle). The template flags (the Nametag
//     component's +0x34, read through the block's +0x24 by 0x100f3ed0 /
//     0x100f40d0; setters 0x0063ac70..0x0063af70, constructor 0x0063b760:
//     0x80000) set neither, but 0x800000 is the squad reports' reveal:
//     BF2142.exe's 0x00508590 calls the manager's slot 0x1c (0x100f3d30,
//     the reported soldier's decoy's object tag, created when missing) and,
//     unless that decoy is within 60 m, 0x20 (0x100f2410, his player tag),
//     which add 0x2000040 and through 0x100f2080 set 0x800000 until the
//     reveal time ends. 0x10000000 is a TargetObject of TTDecoy's
//     (0x100f4280), so this path is a revealed decoy's owner's bar; not
//     ported. showArmor draws no bar of its own.
struct ObjectBarInput {
	bool friendly = false;     // the tag's team the player's, or none
	bool showArmor = false, showSupply = false;
	bool localRepairs = false; // the local player's kit repairs
	bool hasSupply = false;    // a SupplyObject's storage is known (GameWorld::supplyStorage)
	float supply = 0;          // its share, 0..1
};
float objectTagBar(const ObjectBarInput& in);
constexpr float kOrderDistance = 1200; // DAT_101f67b4
// The object tags' pass (type 3) fades in its shader from 0 m to this
// (its FadeOut pair 0x101f67c0: near 0, far 1200), times each tag's own alpha.
constexpr float kObjectFadeFar = 1200;
// An object tag's range while its object is the crosshair's, or below 0
// (0x100f0d30 / 0x100f1330: DAT_101d6c58).
constexpr float kAimedTagRange = 9999;

// What a kit lets its carrier answer (the HUD manager's slot 0xac -> +0x74
// slot 0x38: [0] heal and revive, [1] repair, [2] ammunition); by the
// kit's kitType here (Assault, Engineer, Support).
struct Abilities {
	bool heal = false, repair = false, ammo = false;
};
Abilities kitAbilities(const std::string& kitType);

// The radio calls (the NametagManager's events 0x33..0x37, 0x100f19c0):
// 0x33 medic, 0x34 ammunition, 0x35 repair, 0x36 / 0x37 revive. A call
// from another player within maxCallDistance (150 m) whom the local
// player's kit can answer puts the call's icon on the caller's tag
// (ICMedic 0x2d, ICAmmo 0x2f, ICRepair 0x2e, ICRevive 0x2c) for 12 s (30 s
// for a revive, DAT_101f6740), in the highlight colour, shown off screen
// too; the local player's own call starts a 12 s timer (DAT_10211290 /
// 98 / a0) during which those who can answer it show that icon.
enum CallCode { CallMedic = 0x33, CallAmmo = 0x34, CallRepair = 0x35, CallRevive = 0x36 };
struct CallTimers {
	float medic = 0, ammo = 0, repair = 0; // the local player's own (0x10211290, 0x10211298, 0x102112a0)
	void tick(float seconds);
};
// The icon a player's tag shows for the local player's own call (0x100f0310's
// first branch): -1 none.
int helperIcon(const CallTimers& timers, const Abilities& helper);
// A call's icon on the caller's tag and its time (0x100f19c0's switch); -1
// when the local player can't answer it.
int callIcon(int code, const Abilities& local, float& seconds);
// The rank and veteran icons on the name's line (0x100f0840: tag +0x50
// ICRank + the stats' rank, player slot 0x1a8 +0x20; +0x54 ICVeteran 0x4f
// when the player's slot 0x3ac, +0x402, says so: the online profile's
// "Ent-3" entitlement, 0x0045c8a0 / 0x00513e70, never offline). The
// renderer (0x1016b100) copies them into the tag's text row left of the
// name, each advancing by its width, then 2 pixels, the row centred; in
// white (the squad's colour for a squad member).
struct NameRow {
	int rankIcon = -1, veteranIcon = -1;
};
NameRow nameRow(int rank, bool veteran);

// The BF1942.font bitmap font the tags are written in ("Fonts/BF1942.font":
// a header, then "<char> <x0> <y> <x1>" cells of Height rows).
struct TagFont {
	std::string texture; // "Fonts/BF1942.dds"
	int textureWidth = 128, textureHeight = 128;
	int height = 11;
	int between = 1;
	struct Cell {
		int x0 = 0, y = 0, x1 = -1;
	};
	std::array<Cell, 256> cells {};
	std::array<bool, 256> present {};
	bool parse(const std::string& text);
	float width(const std::string& text) const;
	// Quads for the text from (x, y), its top left, in `colour`.
	void write(const std::string& text, float x, float y, const float colour[4], std::vector<hud::HudQuad>& out) const;
};

// The tags' icons and bars (Menu/Nametag/nametags.con, run by the HUD
// manager's set-up 0x0075cfa0 after HudSetupMain.con): nametags.createIcon
// <NametagItemIDs> (0x10079004) picks an id by its name (the enum of
// 0x10070e1a: ICRank 0 (44 ranks), ICRevive 0x2c, ICMedic, ICRepair,
// ICAmmo, the vehicle ones 0x30-0x33, the bars 0x34-0x36, ICSquadOrder
// 0x3d and ICCommanderOrder 0x43 (6 frames each), ICTarget 0x4e,
// ICVeteran 0x4f, ICObject 0x50 (41 frames), the request orders
// 0x79-0x80, the Titans 0x81-0x88, the silos 0x8c-0x91, 0x92-0x94 the
// selected backgrounds, ICObjectCore 0x96, the consoles 0x97-0x9a, the
// networkables 0xa0-0xa5) and nametags.setTexture <frames> <texture> x y w
// h (0x100790e4 → the manager 0x100ee9a0 → 0x1016b790) its texture: frame
// k of the id + k is the w x h texels at x + k w, y (one frame for 0);
// nametags.createBar <id> <from> <to> starts a bar, its fill (texture 0)
// and base (1) set after.
struct IconRegistry {
	struct Icon {
		std::string texture; // with ".dds" when it had no extension
		float u0 = 0, v0 = 0, u1 = 1, v1 = 1;
		float width = 16, height = 16;
	};
	std::map<int, Icon> icons;
	int current = -1;
	bool bar = false;
	std::map<int, std::pair<int, int>> barSpan; // createBar's texels
	// The textures' sizes (texels), to turn the frames into UVs.
	std::function<bool(const std::string& texture, int& width, int& height)> textureSize;
	static int idOf(const std::string& name); // -1 unknown
	void bind(Console& console);
	void setTexture(int frames, const std::string& texture, int x, int y, int w, int h);
	const Icon* find(int id) const
	{
		const auto it = icons.find(id);
		return it == icons.end() ? nullptr : &it->second;
	}
};

// A mesh object's render radius, as RendDX9's mesh instance answers it
// (slot 0x44, 0x100c7000: its +0x268 box's radius about the centre, +0x1c,
// 0x101a7b10): half the diagonal of the LOD box the file stores, for the
// geometry the instance shows when made (1 when the mesh has two or more,
// 0x100c2b00, else 0) at LOD 0 (0x100c3260). 0 without one.
float meshRenderRadius(const geom::MeshFile& mesh);

// The same radius as the instance's LOD follows the camera: RendDX9's LOD
// pick for a drawn BundledMesh (0x100c3390, once a frame) sets the LOD
// index (+0x274) and, through slot 0x6c (0x100c3260), the box (+0x268)
// that 0x100c7000 reads. `radii` the shown geometry's LOD box radii (LOD 0
// first), `switchDistances` its switch distances (render::lodSwitchDistances
// of the template's setSubGeometryLodDistance), `scale` the renderer's
// globalBundleMeshLodDistanceScale (or the skinned / static one) x the
// geometry quality (+0x974).
struct MeshLods {
	std::vector<float> radii;
	std::vector<float> switchDistances;
	float scale = 1;
};
MeshLods meshLods(const geom::MeshFile& mesh, const std::vector<std::vector<float>>& setDistances, float scale);
// The radius at `cameraDistance` with the view's `zoom` (RenderView slot
// 0x30: the distance over the zoom, less LOD 0's radius, picks the LOD).
float lodRenderRadius(const MeshLods& lods, float cameraDistance, float zoom);

class Nametags {
public:
	explicit Nametags(const io::FileManager& files);

	struct View {
		std::array<float, 3> position {};
		float yaw = 0, pitch = 0; // radians: yaw 0 along +z, pitch up positive
		float fovY = 1;
		float aspect = 4.0f / 3.0f;
		// The HUD pass's x scale about the centre (LevelSources::hudXScale); the
		// tags are drawn through it, so project() places them pre-divided.
		float hudXScale = 1;
	};
	// This frame's tags (back to front of nothing: drawn under the HUD).
	std::vector<hud::HudQuad> frame(game::GameWorld& world, const world::ObjectManager& objects,
		const View& view, float seconds);

	const Settings& settings() const { return m_settings; }
	// The level's fog, for the enemies' fade (Settings::fog).
	void setFog(const std::array<float, 4>& startEndAndBase) { m_settings.fog = startEndAndBase; }
	// The icons nametags.con made (the objects' 3D icons draw with them).
	void setIcons(const IconRegistry* icons) { m_icons = icons; }
	// A joined game's players, control points, requests and armour (the
	// server's, HudWorld.h's RemoteHudWorld: the exe's NametagManager reads
	// the same player manager and objects on a client); nullptr: frame's
	// round. The round still answers the sight lines, seats and orders.
	void setWorld(const host::HudWorld* world) { m_world = world; }
	// The moving objects' drawn positions this frame (LevelSources::drawnPositions):
	// retail projects the tags while the objects are drawn between their ticks
	// (NametagManager in RendDX9's frame, 0x0043f170 .. 0x0043f610).
	void setDrawnPositions(const std::unordered_map<uint32_t, std::array<float, 3>>* drawn) { m_drawn = drawn; }
	// The camera inside a Titan (the objects' showInside / showOutside;
	// RendDX9's object drawer slot 0x40, which the manager's frame reads,
	// 0x100f3490).
	void setInsideTitan(uint32_t titan) { m_insideTitan = titan; }
	// A template's render object LODs (RendDX9's mesh instance slot 0x44,
	// 0x100c7000: its shown LOD's box radius about the centre, lodRenderRadius
	// by the camera's distance), for a vehicle tag's height; without them,
	// 4 m.
	void setMeshLods(std::function<const MeshLods*(const world::ObjectTemplate&)> lods) { m_meshLods = std::move(lods); }
	// Where the order tags stand (the order object 0x005b8b20 hands the
	// manager's slot 0x2c a place: GameWorld::orderTagPoint by the marker's
	// height), per order (0 the squad leader's, 1 the commander's), for
	// the order at `order`; cleared (`set` false) when no marker stands.
	// Without one the tag stands 1.5 m over the order's point.
	void setOrderTag(int which, bool set, const std::array<float, 3>& order = {}, const std::array<float, 3>& tag = {})
	{
		m_orderTags[static_cast<size_t>(which & 1)] = {set, order, tag};
	}
	// A radio call heard (see CallCode); `local` for the local player's own.
	void radioCall(int caller, int code, bool local);
	// Another player's radio line shown with him as its sender (0x0042bef0
	// kind 3, a player's message: local message 2/0x41,
	// ECHudHEFireFlashStart -> 0x100f1abe): his tag's second colour
	// (+0x68) becomes the highlight (none when the tag's own colour is the
	// highlight) until the tag's call timer (+0x6c, started at 12 s,
	// DAT_101f6740, when not running) ends; the name and the network marker
	// blink towards it.
	void radioFlash(int sender);
	// The tag the crosshair selects now (0x100f16c0: the selectable tag
	// nearest the screen's centre within 0.08), its object; 0 none.
	uint32_t selected() const { return m_selectedObject; }
	// The selected tag when it is an object's (retail tag type 3: control points, Titans, silos, hubs...; not a player's or
	// a request's), with the team (the tag's +0x74) and the position (slot 0) the tactical rose orders against
	// (0x00753b40); object 0 for none.
	struct SelectedTarget {
		uint32_t object = 0;
		int team = 0;
		std::array<float, 3> position {};
	};
	const SelectedTarget& selectedTarget() const { return m_selectedTarget; }
	// The request tag the crosshair selects (the commander's), its id
	// squad x 4 + kind; -1 none.
	int selectedRequest() const { return m_selectedRequest; }
	// The tags shown at all (the manager's +0x465, on from its
	// constructor; slots 0x64 / 0x68, 0x100f5f40 / 0x100f5f50): the HUD's
	// c_GI3dMap flips it (0x00754290). Off, frame draws nothing.
	bool shown() const { return m_shown; }
	void setShown(bool shown) { m_shown = shown; }

	// A point in the 800 x 600 screen; false behind the camera. With
	// `glue`, a point off the circle of radius circleRadius (normalised
	// device units) or behind is put on it and `clamped` set (glueToEdge).
	static bool project(const View& view, const std::array<float, 3>& point, float& x, float& y, bool glue,
		float circleRadius, bool* clamped = nullptr);

private:
	struct Tag {
		Fade fade;
		int distance = -1;
		float aimCheck = 0; // until the next look (0.25 s)
		bool aimed = false;
		int callIcon = -1;  // +0x64
		float callTime = 0; // +0x6c
		bool flash = false; // +0x68 set by radioFlash
	};
	// A template's Nametag component (its flags, component +0x30 → the
	// tag's +0xb8: showItem 1, showIcon 2, showName 4, showDistance 8,
	// show3dIcon 0x10, glueToEdge 0x20, teamSpecific 0x200,
	// inverseTeamSpecific 0x400, showIconOnTracker 0x4000, showInside
	// 0x40000, showOutside 0x80000, selectable 0x100000, useTeamColor
	// 0x200000, useAliveArmor 0x1000000; the write-back 0x0063xxxx),
	// read once per template.
	struct TagTemplate {
		bool controlPoint = false;
		bool showItem = false, show3dIcon = false, showDistance = false, glue = false;
		bool teamSpecific = false, inverse = false, tracker = false, showInside = false, showOutside = true;
		bool selectable = false, useTeamColor = false, useAliveArmor = false;
		bool showArmor = false, showSupply = false; // flags 0x4000000 / 0x8000000 (objectTagBar)
		int icon = -1, selectedIcon = -1; // 3dMapIcon, selected3dMapIcon
		int secondaryIcon = -1;           // secondary3dMapIcon (component +0x3c)
		float healthActivationLevel = 100; // component +0x24
		bool useBoundingRadius = true;    // component +0x28
		float maxDistance = 1200, maxEnemyDistance = 1200;
		std::array<float, 3> offset {};
		int vehicleIcon = 0x5a; // vehicleIconId of its setVehicleType / vehicleCategory / usePlayerIcon
		bool tagged() const { return (controlPoint && showItem) || (!controlPoint && show3dIcon); }
	};
	const TagTemplate& tagTemplate(const world::ObjectTemplate* t);
	std::map<const world::ObjectTemplate*, TagTemplate> m_templates;
	std::vector<uint32_t> m_tagged; // the objects with tags, looked for once a second
	// Per tagged object: its radius (with useBoundingRadius, read as the
	// list is made) and the icon chosen at its last refresh (redone as its
	// armour drops: the pushes).
	struct ObjectTag {
		float radius = 0;
		float share = 2; // the armour's share at the last refresh (2: none yet)
		bool secondary = false;
	};
	std::map<uint32_t, ObjectTag> m_objectTags;
	float m_taggedCheck = 0;
	CallTimers m_calls;
	struct PendingCall {
		int caller, code;
		bool local;
	};
	std::vector<PendingCall> m_pendingCalls;
	std::vector<int> m_pendingFlashes; // radioFlash's senders
	uint32_t m_selectedObject = 0;
	SelectedTarget m_selectedTarget;
	int m_selectedRequest = -1;
	bool m_shown = true;
	static constexpr uint32_t kRequestObject = 0x80000000u; // a request's selection (the manager's id - 0x80000000)
	float m_clock = 0; // the manager's +0x10 (the blink)
	Settings m_settings;
	const IconRegistry* m_icons = nullptr;
	const host::HudWorld* m_world = nullptr;
	const std::unordered_map<uint32_t, std::array<float, 3>>* m_drawn = nullptr;
	uint32_t m_insideTitan = 0;
	struct OrderTag {
		bool set = false;
		std::array<float, 3> order {}; // the order's point it was placed for
		std::array<float, 3> tag {};
	};
	std::array<OrderTag, 2> m_orderTags;
	std::function<const MeshLods*(const world::ObjectTemplate&)> m_meshLods;
	TagFont m_font;
	bool m_fontLoaded = false;
	std::map<int, Tag> m_players; // by player id
	float m_crosshairCheck = 0;   // the crosshair ray every 0.5 s (0x100ef5b0)
	uint32_t m_crosshairTarget = 0;
	uint64_t m_crosshairObject = 0; // what the ray meets (manager +0x51c): an object's id, a round's kRoundTagKey | serial
	// The object tags' shown distances (+0x38) by tag: an object's id, a
	// round's kRoundTagKey | serial.
	std::map<uint64_t, int> m_tagDistances;
	static constexpr uint64_t kRoundTagKey = uint64_t {1} << 32;
};

} // namespace dice::hfe::nametags
