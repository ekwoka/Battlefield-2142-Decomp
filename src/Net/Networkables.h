// The state a ghost update carries: the networkables of a replicated object
// (BF2142.exe "dice.bf2.Networkable.*", registered by 0x00518628 with the class ids at 0x00918d88; each
// class's vtable has the writer in slot 11 and the reader in slot 12, called
// by 0x0057f420 / 0x0057f670).
//
// How a ghost is laid out (0x0067c690, cached per template): the object
// tree is walked in pre-order (0x0067a5e0) and its networkables are
// grouped, identical non-unique ones sharing a group (0x00678070); every
// PlayerControlObject in the tree starts a ghost of its own with the next
// ghost id (0x0067a270). An update holds each group's state in turn (at
// most 12), and the subtree root's networkable is the first group, so the
// root's position and rotation can be read without the rest of the tree.
// Groups after the first are left undecoded.
//
// Which networkable an object gets is its class's (object vtable slot 94,
// e.g. 0x005c77f0): Soldier for soldiers, SimpleObject for most objects
// and for a root PlayerControlObject (a vehicle), PlayerControlObject for a
// PlayerControlObject with a parent, and so on. Players are networkables too
// (the player object +0xc, vtable 0x00966c80); CreatePlayer gives their
// ghost id.
//
// Ghost updates use mode 2 (0x0057fce0 passes 2); the control-object
// record's prediction state uses mode 3 (0x00580830 writes it, 0x00580cd0
// reads it: every group of the client's own soldier or seat). Only three
// readers lay mode 3 out differently: the Soldier's (0x005fcdb0: its
// physics node and control state at full precision), RotationalBundle's
// (0x00602070: 16 bits an angle) and a seat's occupant (0x00605b00 hands
// the mode to the soldier's reader). The others (SimpleObject, Engine,
// Spring, a seat's weapons) read the same bits and only apply them
// differently (the PCO's reader skips its "is the seat mine" check). Fields after something the
// reader takes from the client's own copy of the object (whether its
// physics moves, its armor's hit points, its weapon count...) need
// NetworkableHints; without them decoding stops there (`complete` false).
#pragma once

#include "BitStream.h"
#include "GameProtocol.h"

#include <array>
#include <functional>
#include <memory>
#include <vector>
#include <cstdint>
#include <string>

namespace dice::hfe::net {

struct Quat {
	float x = 0, y = 0, z = 0, w = 1;
};

enum class NetworkableKind : uint8_t {
	Unknown,
	SimpleObject,             // 0x9858, vtable 0x009403b0: write 0x005ff5d0, read 0x005ffec0
	RotationalBundle,         // 0x9859, 0x00940410: 0x006015a0 / 0x00602070
	FreeCamera,               // 0x985a, 0x00940470
	OverheadCamera,           // 0x9871, 0x009404d0
	Item,                     // 0x985d, 0x00940530
	DestroyableObject,        // 0x9876, 0x00940578: 0x006044e0 / 0x006048c0
	DestroyableWindowsBundle, // 0x9877, 0x009405c0
	Spring,                   // 0x985c, 0x00940608
	PlayerControlObject,      // 0x985f, 0x00940650 (only for a PCO with a parent)
	Kit,                      // 0x985e, 0x00940698: 0x00605f90 / 0x00606030
	GenericProjectile,        // 0x986d, 0x009406f8: 0x006067c0 / 0x00606f20
	ControlPoint,             // 0x9862, 0x00940740: 0x006082b0 / 0x006084b0
	Engine,                   // 0x9863, 0x009407a0
	TargetObject,             // 0x986a, 0x00940800
	MechLegs,                 // 0x9872, 0x00940848
	Soldier,                  // 0x985b, 0x00978430: 0x005fb8c0 / 0x005fcdb0
	Player,                   // the player's networkable, 0x00966c80: 0x00596100 / 0x005981a0
};
const char* networkableKindName(NetworkableKind kind);
// The networkable an object of a template type gets as the root of a ghost.
// A DestroyableObject with hasMobilePhysics gets a SimpleObject one (0x005bf200).
NetworkableKind networkableKindForTemplateType(const std::string& templateType, bool hasParent = false,
	bool hasMobilePhysics = false);

// What the reader takes from the client's copy of the object (its
// template's settings: see ghostTemplateFrom in GhostLayout.h).
struct NetworkableHints {
	NetworkableKind kind = NetworkableKind::Unknown;
	bool mobile = false;       // SimpleObject: a physics node that moves (object +0x50 vtable 0x164): hasCollisionPhysics,
	                           // hasMobilePhysics and a physicsType of Point, RotationalPoint or Mesh
	bool hasArmor = false;     // an armor component (object +0x48)
	int maxHitPoints = 0;      // armor.maxHitPoints, truncated (armor vtable 0x8c)
	int wreckHitPoints = 0;    // armor.wreckHitPoints, truncated (vtable 0x90)
	int soldierItemSlots = -1; // Soldier mask 0x2000: the soldier's item count (template +0x298 slot 4); -1 unknown
	// RotationalBundle: maxSpeed scales the rotation speeds (template +0x2bc).
	Vec3f maxSpeed;
	// Engine (0x00609340): numberOfGears (+0x520) sizes the gear; engineType
	// (+0x36c; 0x20 helicopter, 0x80 newCar2) adds fields; the rest scale.
	int engineGears = 0;
	int engineType = 0;
	Vec3f minRotation, maxRotation;
	float maxAngleOfAttack = 0;
	float minRpm = 0, maxRpm = 0; // newCar2.minRpm / maxRpm
	// The flags of the object's ResponsePhysics (+0x54; vtable 0x7c): the
	// template's grip, for a Mesh with collision and mobile physics; else 0.
	int responseGrip = 0;
	// Spring (0x00604f10): an extra field when its engine is a newCar2 one
	// and its ResponsePhysics has flag 8 (EngineGrip).
	bool springExtra = false;
	// PlayerControlObject with a parent (a seat, 0x00605b00): the cameras
	// in its PCO map (interface +0x2c; see networkableHintsFrom); 0 carries
	// the occupant soldier's state, more the seat's weapon fields.
	int seatCameras = -1;
	// DestroyableWindowsBundle: ObjectTemplate.numWindows (+0x2a4).
	int windows = -1;
	// SimpleObject: a TeamChange component (object +0x5c, mask 0x40); a
	// PlayerControlObject on the parent chain (0x00600560: the vehicle
	// fields), and whether the object is a Parachute.
	bool hasTeamChange = false;
	bool inVehicle = false;
	bool parachute = false;
	// SimpleObject mask 0x800000 and DestroyableObject mask 4: the armored
	// objects below the root (object vtable 0x14c, filled by 0x0060ec00 in
	// post-order), each with its armor.fullChildSync.
	std::vector<bool> armoredChildren;
	bool armoredChildrenKnown = false;
	// Of those, the ones with an armor.hudRepairCellNo other than -1 (armour
	// slot 0x168): the vehicle HUD's repair cells (0x007a1e50), in the same
	// order.
	std::vector<bool> armoredRepairCells;
	// OverheadCamera mask 1: the template's speed (+0x2a0; times a runtime
	// factor at object +0x270, taken as 1).
	float overheadRange = 0;
};

// The player's networkable (0x00596100 writes, 0x005981a0 reads on the
// player's interface at +0xc; player vtable 0x00966cd8). Mask 8 fields go
// to the player's stats (*(player +0x100): score +0, rplScore +4, deaths
// +0x10, kills +0x14, TKs +0x18, rank +0x20; the scripts' getters, 0x0056b6f0).
struct PlayerNetState {
	bool hasAlive = false;
	bool alive = false;         // mask 1: player +0xd5 (vtable 0x70 sets, 0x74 is the scripts' "alive")
	int spawnGroup = -1;        // mask 2: 0-255, player +0xe8 (vtable 0x188/0x18c; the spawn code reads it)
	bool hasStats = false;      // mask 8
	int score = 0, deaths = 0, kills = 0;
	int teamwork = 0;           // rplScore (stats +4), 12 bits signed
	int teamKills = 0;
	int value104 = 0;           // player +0x104 (11 bits; no script name)
	int ping = -1;              // mask 0x100: ms, 0-1023 (player +0xf0; vtable 0x198 clamps, 0x19c is the scripts' "ping";
	                            // the server sets it from the connection's round trip, 0x0057ab30)
	int team = -1;              // mask 0x200: player vtable 0xf4
	int kit = -1;               // mask 0x1000: 0-15, the selected kit (player +0x58; vtable 0x1a0)
	int squad = -1;             // mask 0x2000: 0-15 in 5 bits, player +0x108 (vtable 0x11c sets, 0x120 the scripts' "sqid")
	int rank = -1;              // mask 0x4000: rank + 1 in 6 bits (stats +0x20, 0x005a53b0)
	int value294 = -1;          // mask 0x800: 0-255, the float at player +0x294 (vtable 0xf0; zeroed on respawn; no script name)
	bool hasSpawnTick = false;  // mask 0x20
	uint32_t spawnTick = 0;     // player +0xdc: the tick the player may spawn at (vtable 0x100; the scripts' "tts")
	bool manDown = false;       // and player +0xe0 (vtable 0x114, "mandown")
	uint32_t value400 = 0;      // mask 0x400: 0-8 and a bit (player vtable 0x1b4(0) -> 0x18)
	bool hasFlagHolder = false; // mask 0x400000
	bool flagHolder = false;    // player +0x154 (vtable 0x1ac, "fholder")
	bool squadLeader = false;   // always sent: player +0x10d (vtable 0x150, "isql")
	bool hasCommander = false;  // mask 0x8000000
	bool commander = false;     // player +0x10c (vtable 0x128 "commander", set through 0x124)
	// The fire states of the player's weapon groups 0-2 (masks 0x40, 0x80,
	// 0x20000; 0x10000 all): on, the player's +0x19c / +0x19d / +0x19e
	// (vtable 0x1d4 / 0x1dc / 0x1e4, which the server's input handling
	// 0x004bda00 sets from c_PIFire, c_PIAltFire and a third trigger held,
	// and a client's reader 0x005981a0 sets for the others' players), then
	// the group's firearm (PCO slot 0x78(g), interface 0x94c0), which the
	// reader hands back to it (0x00595c60): the rounds in its magazine
	// (7 bits, index + 1 of -1..62; slot 0x50 0x005c3c40 into the
	// magazines' list), its fire mode (2 bits; slot 0x54 0x005c1cd0, the
	// fire comp's 0xe4 "fire_mode_changed"), a flag (slot 0xac 0x005c4900:
	// two magazines kept when set, else one), a value of 0..10 (8 bits)
	// or 0..1 (6 bits; slot 0x28 0x005c12c0, the heat's +0x4c) and 4 bits
	// (slot 0x13c 0x005c2550: the fire comp's 0xf0 and 0xa0).
	struct FireState {
		bool on = false;
		int rounds = -1;
		int fireMode = 0;
		bool twoMagazines = false;
		float heat = 0;
		int flags = 0;
	};
	std::array<FireState, 3> fire {};
	uint32_t fireMask = 0;      // which of 0x40, 0x80, 0x20000 the state carried
	// Mask 0x4000000: the fire's presses, two bits (player +0x250, counted
	// by 0x0059b260 on each rising edge); a change sets a client's +0x24c,
	// so a press between two updates still fires (vtable 0x1d8 reads
	// +0x19c or +0x24c).
	int firePresses = -1;
};

// A Soldier's place on the wire (its mask 1, and the control-object record's
// position when the record is the soldier's) is the object's, which is its
// physics node's origin: the Soldier's mode-3 reader 0x005fcdb0 puts the
// record's place into one matrix and hands it to the object (vtable 0x80 /
// 0xe8) and its physics node (+0x50, vtable 0x4c) alike, and the node's
// collision mesh has the feet a metre under that origin (0x006e4880). The
// captures show it: R1's soldiers standing on flat terrain at 50.00 m are at
// y 51.00; T1's soldier at 21.62 over terrain at 20.59. The rewrite's
// soldier objects stand at their feet, so the codec takes this off as it
// reads and puts it on as it writes.
constexpr float kSoldierOriginHeight = 1.0f;

struct NetworkableState {
	NetworkableKind kind = NetworkableKind::Unknown;
	uint32_t mask = 0;
	bool flag = false; // SimpleObject: the bit after the mask (0x00561d90; skips the physics fields)

	bool hasPosition = false;
	Vec3f position;
	bool hasVelocity = false;
	Vec3f velocity;
	bool hasAngularVelocity = false;
	Vec3f angularVelocity;
	bool hasOrientation = false; // SimpleObject, GenericProjectile: a quaternion
	Quat orientation;
	bool hasAngles = false;      // Soldier: degrees
	float yaw = 0, pitch = 0, roll = 0, aimPitch = 0;
	// aimPitch here is up positive, as the game's look; the wire carries the
	// soldier's +0x270 itself, down positive: 0x0058a6d0 adds PIMouseLookY
	// x 5 to it (the mouse moved down is positive) and 0x005890a0 pitches
	// the camera by it. T6: the first look's moves summed +11.45 degrees of
	// PIMouseLookY and the record said +11.45 while the view looked down.
	bool hasHealth = false;      // Soldier: a fraction of maxHitPoints; others: hit points
	float health = 0;
	int team = -1;               // ControlPoint mask 1
	int weaponZoom = -1;         // Soldier: the weapon's zoom level 0-3 (DefaultZoomComp +0xc)
	int weaponFireState = -1;    // Soldier: 0-1, the active weapon's fire comp mode (weapon +0x1a0 vtable 0x5c -> comp
	                             // vtable 0xa0; only ExplosivesFireComp's 0x005e6350 uses it: +0x164 = 2 for 1, else 1)
	int weapon = -1;             // Soldier mask 0x2000: the active item's index (-1 none)
	float soldierLean[2] {};     // Soldier 0x800, 0x1000: ±50 (+0x264, +0x260)
	float stamina = -1;          // Soldier 0x8000: 0..1, sprint stamina (soldier +0x378; PCO vtable 0x108/0x10c)
	// Soldier in mode 3 (the control-object record), for the prediction:
	// the node's vectors after the velocity (0x005fc1a0 fills them from node
	// slots 0x74, 0x88 and 0xc4; 0x005fcdb0 sets them back with 0x78, 0x8c
	// and 0xc8): the acceleration the next integration takes (0x200), a
	// vector whose meaning wasn't established (0x400) and the velocity
	// change for the next tick (0x80000; a jump's node slots, see
	// physics::SoldierBody::jump). In mode 3 `pitch` and `roll` are the
	// look's twist ahead of the body (+0x278) and the twist the body still
	// has to catch up (+0x280), the leans the eased throttle (+0x264) and
	// strafe (+0x260) (game::SoldierControl's fields of those offsets).
	Vec3f soldierAcceleration;
	Vec3f soldierNode88;
	Vec3f soldierImpulse;
	bool sprinting = false;      // mode 3, with 0x8000: PCO vtable 0x100 (0x104 sets it)
	// mode 3, 0x40000: -1..1 in 7 bits, the kit's ability battery (soldier
	// +0x338 through its +0x18c interface, vtable 0x90 0x0064aad0 / 0x94
	// 0x00586300; the snapshot 0x005fc1a0 takes it, -1 without a kit)
	float battery = 0;
	int ladder = -1;             // Soldier 0x20000: the ladder's id (0 none)
	float ladderPosition = 0;    // and the position on it, 0..1
	int soldierValues[3] {};     // Soldier 0x20 (+0x268, +0x26c, 0..4), 0x4000 (+0x284)
	uint32_t soldierBits = 0;    // Soldier: bit 0 armor +0x21c, bits 1-3 +0x328, +0x30c, +0x3e9
	size_t ragdollBits = 0;      // Soldier 0x10000: dead, a ragdoll's state (0x008a9ce0)
	// Its networked particles (ragdoll_net_boneEnable's: the hips and
	// shoulders, in particle order), the first as floats, the others delta3
	// of 0.01 from it; `position` is the second (the middle particle, bone
	// 6), where the body sits.
	std::vector<Vec3f> ragdollParticles;
	int empLevel = -1;           // SimpleObject 0x20, Soldier 0x80: the armor's EMP level 0-15
	int changePoints = -1;       // SimpleObject 0x40: TeamChange changePoints (rounded up)
	int spawnTeam = -1;          // SimpleObject 0x1000: 2 bits, object +0x168 (base object vtable 0x1a8 sets, 0x1ac gets;
	                             // which code sets it on a server wasn't found: the name is a guess)
	bool sleeping = false;       // SimpleObject 0x200: the physics node sleeps
	bool supplyFlag = false;     // SimpleObject 0x20000: SupplyObject +0x198
	bool responseFlag = false;   // SimpleObject 0x1000000, Soldier: ResponsePhysics
	int parachuteState = -1;     // SimpleObject 0x8000 on a Parachute: 0-7
	int vehicleValue = -1;       // SimpleObject 0x40000, Soldier 0x100000: PCO +0x190 (0-15)
	bool ducking = false;        // SimpleObject 0x100000: PCO +0x18c (object +0x310): ducking (vtable 0x12c, 0x005c7cf0;
	                             // 0x005ca2e0 sets it from kPICrouch when allowDucking)
	bool vehicleFlag = false;    // SimpleObject 0x200000: PCO +0x2be
	std::vector<int> childDamage; // SimpleObject 0x800000, DestroyableObject 4: per armored child, eighths of its hit points (8 intact, 0 wrecked)

	// ControlPoint (0x006084b0; the interface at cp +0x184). `team` is mask 1.
	bool cpNeutralStart = false; // mask 2: cp +0x1a0, set by reset (0x005bb980) when the point starts with team 0;
	                             // interface slots 0x10/0x14 then give the template's +0x2e4/+0x2e8
	float cpValues[2] {};        // mask 4: the flag's height (capture progress 0..1, cp +0x19c) and its rate per second (+0x194, vtable 0x4c); ±1.25 in 16 bits
	bool cpAllowTeam1 = false, cpAllowTeam2 = false; // masks 8, 0x10: cp +0x1b4 / +0x1b5, allowCaptureByTeam 1 / 2 (vtable 0x30/0x34)
	int cpValue = 0;             // mask 0x20: whose flag is raised, 0-2 (cp +0x1b0; the scripts' "flag", vtable 0x5c/0x60)

	PlayerNetState player;

	// RotationalBundle (0x00602070): rotation yaw/pitch/roll in degrees
	// (masks 1, 2, 4; object +0x188), rotation speeds (8, 0x10, 0x20; +0x194),
	// 0x40 a value of ±41 (+0x1b0: the pitch's banked input, the
	// rememberExcessInput bank +0x1ac.. that the axis step 0x00563bd0 fills
	// within ±40, zeroed by 0x00562a80/0x00562ee0; the rewrite's host leaves
	// it out, as its clients turn parts by the angles), and with a PlayerControlObject above it (object vtable 0xd8)
	// the ignore-parent rotation: angles (0x200-0x800) and a quaternion (0x100).
	float rotation[3] {};
	float rotationSpeed[3] {};
	float excessInput = 0;
	float parentRotation[3] {};
	Quat parentOrientation;

	// Engine (0x00609340).
	int gear = -1;               // mask 2 (object +0x280)
	float engineRotation[2] {};  // masks 8, 4: the rotation speed x, z (vtable 0x184)
	float engineTarget = 0;      // mask 0x10 (vtable 0x18c, z)
	// masks 0x20, 0x40, 0x80: ±1.25 (0x0064d4f0, 0x0064dd10): the output
	// throttle (+0x25c, after the engine-on and overheat checks), the
	// rotation over the template's +0x2a4 (+0x26c, a normalised speed) and
	// the frame's averaged input request (+0x260).
	float engineInputs[3] {};
	float angleOfAttack = 0;     // mask 0x100, helicopters (+0x270)
	int engineDirection = 0;     // mask 0x200: -1, 0, 1 (+0x29c)
	float rpm = 0;               // mask 0x400, newCar2: signed rpm
	float clutch = 0;            // its 8-bit 0..1 (+0x27c)
	int carGear = 0;             // and the gear (vtable 0x1b0)

	// Spring (0x00605320): the offset (vtable 0xe0) and velocity, 2 mm steps.
	bool springPresent = false;
	Vec3f springOffset, springVelocity;
	float springExtra = 0;       // newCar2: ±256 (physics +0x27c)

	// MechLegs (0x0060a100). No console or script accessor reads these
	// fields, so they keep the names of their offsets.
	int legState = -1;           // mask 1: 4 bits (+0x1bc)
	bool legFlag1 = false, legFlag2 = false; // masks 2 (+0x1c0), 4 (+0x19c)

	// TargetObject (0x00609d50): position (1), active (2), a byte (4; +0x194).
	bool targetActive = false;
	int targetValue = 0;

	// Item (0x00604120): the item interface's value (2; +8), active (8;
	// vtable 0x28/0x2c), the unlock (0x10; +0x198 with unlockBranch).
	int itemValue = 0;
	bool itemActive = false;
	int itemUnlock = 0;

	// FreeCamera (0x00602c50) and OverheadCamera (0x00603980).
	int cameraValue = 0;         // FreeCamera 4 (+0x220), OverheadCamera 4 (+0x29c)
	float cameraPan[2] {};       // OverheadCamera 1: the pan velocity x, z (each -1..1 times 0x005f8120: speed x +0x270)
	bool cameraFlag = false;     // OverheadCamera 8 (a global, 0x00a032ac)

	// DestroyableWindowsBundle (0x00604e00): one bit per window, set = intact
	// (the constructor sets +0x188 to all ones; 0x005be010 breaks those cleared).
	uint32_t windowBits = 0;

	// DestroyableObject (0x006048c0): mask 2's value 0..100 (armor vtable 0xe8).
	float destroyValue = 0;

	// PlayerControlObject with a parent (0x00605b00). A seat with weapons:
	// the active weapon of groups 0-2 (masks 1, 2, 4; -1 none; a vehicle
	// root's SimpleObject has them at 0x2000, 0x4000, 0x80000) and a flag
	// (8): ducking (PCO vtable 0x12c, object +0x310, as SimpleObject 0x100000).
	// Without: the occupant soldier's state (an 11-bit length, then the
	// Soldier networkable's bits), decoded into `occupant` when it can be.
	int seatWeapon[3] {-1, -1, -1};
	bool seatDucking = false;
	size_t occupantBits = 0;
	std::shared_ptr<NetworkableState> occupant;

	bool complete = false;       // read to the end of this networkable's state
};

// Reads the first group of a ghost update for a networkable of `hints.kind`.
// `reference` is the stream's reference position (the control-object
// record's position in this ghost block, else the origin).
// `mode` 2 for ghost updates, 3 for the control-object record.
// A control-object record's history slot keeps, per SimpleObject in the
// record (0x005fe230 stores it: 0x24 bytes each, the slot's cursor +0x400),
// the node's position, velocity and angular velocity; a relative record's
// SimpleObjects are written as deltas from that copy (0x005ff5d0 /
// 0x005ffec0 with the slot). The other networkables in the shipped game
// keep none.
struct MotionHistory {
	Vec3f position, velocity, angularVelocity;
};

bool decodeNetworkable(BitReader& in, const NetworkableHints& hints, const Vec3f& reference, NetworkableState& out,
	unsigned mode = 2, const MotionHistory* history = nullptr);
// Writes one as the original writer does for the fields NetworkableState
// holds (others present in the mask are written as zero), for tests and the
// loopback server. `reference` nullptr: positions go as raw floats.
void encodeNetworkable(BitWriter& out, const NetworkableHints& hints, const Vec3f* reference, const NetworkableState& state,
	unsigned mode = 2, const MotionHistory* history = nullptr);

// A networkable's fields as the server's snapshot compares them (slot 0x28,
// e.g. the Soldier's 0x005fc1a0, the player's 0x005929f0: each field
// against its value the frame before, setting its mask bit when it
// differs): the bits each of the state's mask bits writes (mode 2, from
// the origin), and those every update writes whatever the mask.
struct NetworkableFields {
	uint32_t mask = 0;
	bool any = false; // false: no state yet (everything changed)
	std::vector<uint8_t> base;
	size_t baseBits = 0;
	std::vector<std::pair<std::vector<uint8_t>, size_t>> bits; // per set bit of `mask`, lowest first
};
NetworkableFields networkableFields(const NetworkableHints& hints, const NetworkableState& state);
// The mask bits whose fields differ (a bit new to the mask included). A
// change in the fields written whatever the mask (the soldier's always
// bits, the player's squad leader bit) marks every bit: the rewrite's
// snapshot can't tell which of its fields the original files them under.
uint32_t changedFields(const NetworkableFields& before, const NetworkableFields& now);

// The player's own state, the last part of the control-object record
// (after its 10-bit length): the player's vtable 0x1c8 writes it
// (0x00594cc0), 0x1cc reads it (0x00596ed0) with the client's control
// object. The weapon part is there only when that object (or a parent) is
// a PlayerControlObject (interface 0xc4c5: a soldier or a seat).
struct PlayerOwnState {
	// The hit indicator: player vtable 0x210 (0x0059b480) reads and clears
	// +0x2a8, which slot 0x20c(1) sets with the alpha +0x2a4 at a hit the
	// player dealt (0x004ba070, with sv.hitIndicator); the reader calls
	// 0x20c(1) when set, lighting the client's crosshair indicator.
	bool hitIndicator = false;
	bool flag16a = false, flag168 = false, flag169 = false, flag16b = false; // player +0x16a, +0x168, +0x169, +0x16b
	int value14c = 0;              // 8 bits, player +0x14c (vtable 0x228 sets it)
	// Where the last hit came from (+0x1d0, radians -pi..pi), sent in the
	// two records after a hit (+0x1d4 counts them down); the reader posts
	// message 2/0x39 (the hit indicator) for a new one.
	bool hasHitDirection = false;
	float hitDirection = 0;
	// The hit's strength (+0x1d8, 0..25), sent twice as well (+0x1dc); the
	// reader hands it to the control object's vtable 0x1b4(0) slot 0x4c.
	bool hasHitStrength = false;
	float hitStrength = 0;
	// Weapon groups 0-2 (player +0x1e0 + g: one is active): the selected
	// weapon's index in the group (5 bits of index + 1, 0x005a98b0), three
	// 2-bit values the snapshot 0x00595e50 takes from the firearm's 0x94c0
	// interface: +0x208 its slot 300 (the zoom level), +0x238 slot 0x140
	// (0x005c3120: the fire component's slot 0xf4 bit, with its slot 0xa4
	// and the +0x1cc component's slot 0x90 shifted up one), +0x1fc slot
	// 0x14 (0x005c1b20: the fire component's mode, slot 0xdc); a client
	// hands them back to the firearm (0x00595d90 -> slot 0x68, 0x005c25b0);
	// the rewrite's host sends the hand weapon's mode and zoom level. The rounds
	// (+0x1e4, 11 bits of value + 1) and the magazines (+0x214, 10 bits of
	// value + 1); with a heat-carrying firearm (PlayerOwnStateHints) its
	// 0..6 (+0x22c) in 8 bits.
	struct Weapon {
		bool active = false;
		int index = -1;
		int value208 = 0, value238 = 0, value1fc = 0;
		int ammo = -1;
		int magazines = -1;
		int heat = 0;
	};
	Weapon weapons[3];
	// Group 0's weapon's component 0xc506 (a 1 bit, then 0..1 in 8 bits;
	// non-zero only with a template component of class 0x94e5 whose +0x48
	// flag is set: its slot 0xcc).
	bool hasCharge = false;
	float charge = 0;
	uint32_t spawnTick = 0;        // player +0xdc (as the player networkable's mask 0x20)
	bool manDown = false;          // +0xe0
	float health = 0;              // the player's soldier's hit points over maxHitPoints, a sign bit and 8 bits
	bool flag124 = false, flag19f = false, flag1a0 = false; // player +0x124, +0x19f, +0x1a0
	bool commander = false;        // +0x10c
	bool complete = false;
};
struct PlayerOwnStateHints {
	bool controlObject = true;     // the control object has a PlayerControlObject on its parent chain
	// Per weapon group: the selected firearm answers interface 0x94c0 slot
	// 0x30 (0x005c1360: its template's +0x2cc over 0, GenericFireArm's
	// heatAddWhenFire; see net::firearmSendsHeat): the walkers' and the
	// tanks' guns, the stationary and handheld machine guns.
	bool weaponHeat[3] {};
	// When set, asked instead for each active group as it is read, with the
	// group's weapon's index as just read (0x005a98b0: its place in the
	// control object's whole weapon list, interface 0xc4c5 slot 0x74; T6's
	// walker driver: 0 the minigun, 1 the rockets, 2 the active defence).
	std::function<bool(int group, int index)> weaponHeatOf;
	bool heat(int group, int index) const
	{
		return weaponHeatOf ? weaponHeatOf(group, index) : weaponHeat[group];
	}
};
bool decodePlayerOwnState(BitReader& in, const PlayerOwnStateHints& hints, PlayerOwnState& out);
void encodePlayerOwnState(BitWriter& out, const PlayerOwnStateHints& hints, const PlayerOwnState& state);

// The teams' networkable (the class of interface 0xc4b8, constructor
// 0x00560e00, networkable vtable 0x009625f8: writer 0x0055fe30, reader
// 0x00560ff0): the two teams (0x94 bytes each at networkable +0x5c and
// +0xf0, team 1 and 2; the team manager DAT_00a209d8's slot 0x10 hands
// them out) as one ghost. Its ghost id is fixed: 0x0042b8b0 registers it
// with id 0x201 (0x0067d3d0 → 0x00678610, which then hands out ids from
// 0x202), on the server as it starts (GameServer.cpp's 0x004ab030) and on
// a client as it connects (0x004b4d10) or plays a demo (0x004b4a80), so it
// needs no CreateObject. The state: a 32-bit mask, then per set bit sign + 17 bits
// (0x0050a460 / 0x0050a410), the last two bits' sign + 2. The tickets are
// team +0x84 (0x0055f180 clamps them to 0..9999; the HUD's 0x00449860
// shows them, and over 100 as low, team +0x90 and +0x8c beside them): bit
// 0x400 for team 1, 0x400000 for team 2, each followed by a bit (team
// +0x90) and a value (team +0x8c). The other bits' fields (the history
// record at +0x184 + 0xa4 slot) are kept by bit but not named.
constexpr uint16_t kTeamStateGhost = 0x201;
struct TeamNetState {
	uint32_t mask = 0;
	// Per mask bit, its values (most bits one; 0x10, 0x10000, 0x1000000,
	// 0x2000000 two; the tickets' a value, a bit, a value; 0x80000000 a
	// sign + 2 and two sign + 17s).
	std::array<std::array<int32_t, 3>, 32> values {};
	int tickets(int team) const;   // -1 when this state hasn't them
	int ticketState(int team) const; // the value after them (team +0x8c, the scripts' ticketState); -1 without
	void setTickets(int team, int tickets, bool flag = false, int value = 0);
	bool complete = false;
};
bool decodeTeamState(BitReader& in, TeamNetState& out);
void encodeTeamState(BitWriter& out, const TeamNetState& state);

// --- the quantizations, shared with the tests

// 2-bit mode, then three floats or three signed values of the table's bits
// times `scale` from `reference` (0x006876c0 / 0x00687510: 20, 16, 12 bits;
// 0x00687920 / 0x00687770: 12, 10, 8 bits).
enum class DeltaTable { Wide, Narrow };
Vec3f readDelta(BitReader& in, DeltaTable table, float scale, const Vec3f& reference);
void writeDelta(BitWriter& out, DeltaTable table, float scale, const Vec3f& value, const Vec3f* reference);
// 3-bit mode (0x00687c20 / 0x006879d0): 0 floats, 1-6 values of 24, 20, 16,
// 12, 10 or 8 bits, 7 the reference itself.
Vec3f readDelta3(BitReader& in, float scale, const Vec3f& reference);
void writeDelta3(BitWriter& out, float scale, const Vec3f& value, const Vec3f& reference);
// A unit quaternion as w, x, y, z of `bits` each ((v + 1) / 2 in 0..1,
// truncated; 0x00687dc0 / 0x00687f40), normalised when read.
Quat readQuaternion(BitReader& in, unsigned bits);
void writeQuaternion(BitWriter& out, const Quat& q, unsigned bits);

} // namespace dice::hfe::net
