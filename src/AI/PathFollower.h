// AIDLL.dll's path follower (the bot's +0xd8 object, 0x178 bytes,
// constructor 0x10094f10) and the drivers that turn its steering point into
// input (the interpreter entries InfanteryMoveTo 0x1008fc90, CarMoveTo
// 0x10091050, TankMoveTo 0x10091b40, MechMoveTo 0x1008d250,
// FloatingTankMoveTo 0x1008c7c0), rewritten.
//
// The BBPGotoWaypoint patterns plan Turn(0.5) then MoveToFinding (0x100d11c0)
// to the goal (radius: the goal's; half of it at the wheel, 0x10068980).
// MoveToFinding asks the follower for a path when the goal changes
// (0x100966c0 -> 0x10095fc0):
//   - a straight walk over the mesh first, under 200 m, the ray not
//     entering cost class 5 (0x100952c0); otherwise over 100 m the cluster
//     search, then polygon searches in segments of three clusters
//     (0x100962e0, see planSegment); 100 m or less one polygon search in
//     the start's and the goal's clusters;
//   - the polygon path's portals become waypoints (0x10095b20), smoothed
//     onto the portals keeping max(1, 0.8 radius) from their ends
//     (0x10093610, below).
// Each tick (getSteer 0x10095720):
//   - off the path: back onto the waypoint whose polygon the bot is in,
//     up to 20 ahead (0x10093a20);
//   - a waypoint is reached within 3 m (soldier) / 5 m (vehicle) of height
//     and 0.5 m (soldier) / max(1, approach) m (vehicle; the last one also
//     within the vehicle's radius) horizontally (0x10094050);
//   - the next segment while the cluster path goes on (0x10095720);
//   - look-ahead (0x10093420): within 10 m (20 m) of the waypoint the
//     follower skips to the next while the mesh ray to it is clear (one
//     waypoint a tick on foot, up to four at the wheel); when none was
//     skipped and the waypoint itself can't be seen, it is blocked, and
//     blocked for 2 s (0.5 s) the search goes on from the bot's cluster on
//     the cluster path, or else the move fails (0x10095470);
//   - progress (0x10092bc0): a bot that pushes its controls and doesn't get
//     2 m (4 m) further for 10 s (20 s) fails; the move ends and the
//     behaviour plans again. A soldier standing still half a second jumps.
// The jump is the caller's: Steer::jump asks for PIAction (input 9), held
// for 0.4 s (0x10095720 presses it, 0x10092bc0 lets go).
// A vehicle's follower takes these in the original's order: the move steers
// (steer), then the refresh looks ahead and tests the progress (refresh),
// then the search pass runs (search, 0x100c6ee0, one step a frame; its
// real-time budget isn't reproduced: every search runs to its end). The
// original has the same code for soldiers. Here a soldier's searches run at
// once and its progress test goes with its moves: the original's order was
// checked against its code for vehicles only.
// A segment search the
// original fails falls back to the whole mesh here (see planSegment).
#pragma once

#include "NavMesh.h"

#include <functional>
#include <optional>
#include <vector>

namespace dice::hfe::ai {

// The climb test of a map's mesh rays (0x1003ce50's last argument and the
// map's settings object, map +0x24, built by 0x100b0440): the level's
// AI/AI.ai sets them per map after `aiPathfinding.setActiveMap`, with
// `aiPathfinding.map.maxSlope` (degrees; stored as its cosine, +0xc, by
// 0x1003bfb0 -> 0x100afdf0, read back as an angle by 0x100afe00) and
// `aiPathfinding.map.allowedThresholdHeight` (+0x18, 0x1003c050; the map's
// vt+0x2c). The step a ray may climb is that threshold, except on map 0
// (Infantry), whose rays always take 0.35 (0x1003f930, 0x1003f810). The
// defaults (no script): cos 0 (90 degrees, so only a polygon facing
// down counts as steep) and 0.35.
struct ClimbLimits {
	float maxSlope = 1.5707964f; // radians
	float stepHeight = 0.35f;
};

// What a ray reached (the output point of 0x1003ce50 / 0x1003d1c0): the
// end when clear, else the last exit point (the start when it failed in
// the first polygon; (0, 0, 0) when the edge step 0x100b82a0 found no way
// out of a later polygon, the exit point the ray zeroed before the step). `started` is false when the start isn't on the mesh
// (the original then leaves its output untouched: zeros). `lastClass` is
// the cost class of the last polygon it tried to enter (param_11).
struct RayHit {
	bool started = false;
	Vec3 point;
	int lastClass = -1;
	bool climbStopped = false; // stopped by the climb test (a run of steep polygons rising past stepHeight)
};

// A ray over the mesh (the pathfinder's vslot 0x84, 0x1003f930 ->
// 0x1003ce50, and without the climb test 0x1003d1c0): from the start
// polygon, polygon by polygon where the ray (x/z, from `from` towards
// `to`) leaves each one, at most `maxPolygons` (-1: 1000). True once the
// exit point is within 0.05 m of the end (3-D) or 0.16 m of it across;
// false when it leaves the mesh, enters a polygon the profile can't walk
// on or of the cost class `stopClass` (5 and 6 stop at 7 too; 0 for none),
// runs out of polygons, or (with a `width`) crosses an edge with less than
// `width` beside the crossing point on either side. `reached` gets how far
// it got (metres, x/z).
// With `climb` (0x1003ce50): the start is first put on its polygon's
// surface when it doesn't stand on it within 2.5 m (0x100b88e0), and a
// climb is refused: over a run of polygons steeper than maxSlope against
// the ray (0x1003c220: the normal facing the ray across the ground and
// tilted past the limit, or facing down), the exit point may not rise more
// than stepHeight above where the run began.
bool meshRaycast(const NavMesh& mesh, const Vec3& from, const Vec3& to, const CostProfile* profile, int maxPolygons,
	float* reached = nullptr, int32_t startPolygon = -1, float width = 0, uint8_t stopClass = 0,
	const ClimbLimits* climb = nullptr, RayHit* hit = nullptr);

// Whether a polygon is steep for a ray going `dir` (0x1003c220): its
// normal faces the ray across the ground (dot < 0) and is tilted more than
// `maxSlope` from up, or faces down.
bool steepAgainst(const Vec3& normal, const Vec3& dir, float maxSlope);

// A waypoint (0x28 bytes): the portal it crosses (a, b), where the bot
// steers (p) and the polygon it enters.
struct Waypoint {
	Vec3 a, b;
	Vec3 p;
	int32_t polygon = -1;
	bool portal = false; // the last one (the goal) has none
};

// The waypoints of a polygon path (0x10095b20): one per polygon entered,
// at the step's point (the edge's midpoint) with the edge as its portal,
// then the goal.
std::vector<Waypoint> pathWaypoints(const NavMesh& mesh, const std::vector<PathStep>& steps, const Vec3& to);

// The string-pull (0x10093610). Twice, for waypoints 5 m or more from the
// bot (3-D: the squared distance from the unit's position against 25,
// 0x100936e6..0x10093707): where the line from the previous waypoint to the next crosses the
// portal, kept max(1, 0.8 radius) (at most half the portal) from its ends.
// Then once more without the margin where the line crosses the portal
// itself. The previous point carries over between the first two passes
// (as the original).
void smoothWaypoints(std::vector<Waypoint>& waypoints, const Vec3& bot, float radius);

// An object's spot on a map (AIDLL's per-map record, 0x100a4510 / 0x100a46c0:
// polygon, tree, point): the polygon it was last found standing on and its
// point at the mesh's height; no polygon until it is first found there.
// Paths start from it (0x10095fc0), not from the object.
struct MapSpot {
	int32_t polygon = -1;
	Vec3 point;
};

// The courier's update of a spot (0x10055650 -> the pathfinder's slot 0x34,
// 0x1003f370 -> 0x100ac5f0): the polygon kept while the object still stands
// on it (0x100b88e0), else the polygon it stands on (0x100ac590); found,
// the point goes to the mesh's height there. Off the mesh the spot keeps
// what it had: there is no search for the nearest polygon. True when found.
bool updateMapSpot(const NavMesh& mesh, MapSpot& spot, const Vec3& position, float heightTolerance,
	const CostProfile* profile);

struct FollowerSettings {
	bool soldier = true;
	float radius = 0.5f;   // the bot's (+0x100: its physical part's centre radius, vt+0x30)
	float approach = 0;    // +4: 0 for MoveTo, 1.1 x the target's radius for MoveToObject
	PathOptions options;
	// The climb test of the straight walk and the look-ahead's rays (both
	// pass it on, 0x100952c0, 0x10093420): the map's limits.
	ClimbLimits climb;
};

class PathFollower {
public:
	struct Steer {
		bool ok = false;      // false: failed (no path, or stuck)
		bool wait = false;    // a search is under way
		bool arrived = false; // the last waypoint is reached
		bool jump = false;    // the soldier would jump here
		Vec3 point;           // where to steer
	};

	// Drops the path and the goal (0x100962a0): the next request starts the
	// progress clocks anew, whatever its goal.
	void reset();
	// The progress clocks started anew and the stuck flag cleared
	// (0x100923a0): another goal, an arrival, the end of a move.
	void restartClocks(float now);
	// Plans a path to `to` unless it already follows one there (0x10095fc0).
	// A vehicle's request for the goal it has, off its path, searches on
	// from its cluster (0x100960f7); a new path to that goal clears the
	// stuck flag but leaves the clocks (0x10096155).
	// The path starts from the mover's spot on the map; without one (never
	// on the mesh) the request fails (0x10095fc0: the record's polygon -1).
	// `position` is the mover's own (vslot 0x2c), which the string-pull
	// measures from (0x10093610); the spot's point when not given.
	void requestFrom(const NavMesh& mesh, const MapSpot& start, const Vec3& to, const FollowerSettings& settings, float now,
		const Vec3* position = nullptr);
	// The same from a point, located on the mesh as the courier would, its
	// searches run to the end.
	void request(const NavMesh& mesh, const Vec3& from, const Vec3& to, const FollowerSettings& settings, float now);
	// The steering point this tick (getSteer 0x10095720). It doesn't look
	// ahead: that is the refresh's. `spot` is the mover's spot on the
	// follower's map now (the courier's record, 0x100a46c0 / 0x100927c0),
	// which the look-ahead's rays start from and the path's polygons are
	// matched against; when not given, the follower keeps one from
	// `position` as the courier would.
	Steer steer(const NavMesh& mesh, const Vec3& position, float now, const MapSpot* spot = nullptr);
	// The follower refresh (0x100c6cc0 -> 0x10095ac0's look-ahead), for a
	// follower steered within the last 3 s (0x10092400) on the mesh it was
	// steered on. The bot manager runs it round robin after the moves.
	// A stuck vehicle stays due: the refresh is what clears its flag.
	bool refreshDue(float now) const
	{
		return m_planned && (!m_failed || (m_stuck && !m_settings.soldier)) && m_steerMesh && now - m_lastSteer < 3.0f;
	}
	// For a vehicle also the progress check, with the `input` it holds now
	// (0x10095ae9), and its `spot` now.
	void refresh(const Vec3& position, float now, float input = 0, const MapSpot* spot = nullptr);
	// The search pass (0x100c6ee0, after the refresh): one step of a
	// vehicle's search. A path of 100 m or less is there at the end of the
	// frame that asked for it, the next segment or a reroute a frame later,
	// a longer path two frames later.
	void search(const Vec3& position, float now);
	bool searching() const { return m_search != Search::None; }
	// The progress check (0x10092bc0): `input` is the largest of |throttle|,
	// sprint and |yaw| this tick. A vehicle's flag clears again once it
	// holds no input for 0.5 s or has moved 4 m.
	void progress(const Vec3& position, float input, float now);
	// What is left of the path (0x10093e50).
	float remaining(const Vec3& position) const;
	// The first waypoint from the current one farther than `distance`
	// (x/z) from `position`, else the last; `position` without waypoints
	// (0x100941c0).
	Vec3 pointAhead(const Vec3& position, float distance) const;
	// The sharpest bend (radians, signed) of the path within max(3,
	// speed x lookAheadTime) metres ahead against `forward` (0x10093c00,
	// kept for 0.5 s).
	float maxBend(const Vec3& position, const Vec3& forward, float speed, float lookAheadTime, float now);

	bool planned() const { return m_planned; }
	bool failed() const { return m_failed || m_lost; }
	bool lost() const { return m_lost; } // the reroute found no way (0x10095120): asked for again at once
	bool soldier() const { return m_settings.soldier; }
	bool stuck() const { return m_stuck; } // failed by the no-progress test, not by planning
	const Vec3& goal() const { return m_goal; }
	const std::vector<Waypoint>& waypoints() const { return m_waypoints; }
	size_t current() const { return m_current; }

private:
	void plan(const NavMesh& mesh, const MapSpot& start, float now, const Vec3& position);
	bool planSegment(const NavMesh& mesh, const Vec3& position, float now);
	bool resync(const NavMesh& mesh, const Vec3& position);
	bool reroute(const NavMesh& mesh, const Vec3& position, float now);
	float pathLeft(const Vec3& position) const; // +0x14c (3-D, 0x10093e50)
	void lookAhead(const NavMesh& mesh, const Vec3& position, float now);
	bool nextSegment(const NavMesh& mesh, const Vec3& position, float now);
	bool reached(const Vec3& position, float now);
	void lose();
	int rayPolygons() const { return m_settings.soldier ? 8 : 30; }

	FollowerSettings m_settings;
	bool m_planned = false;
	bool m_failed = false;  // +0xd8
	bool m_stuck = false;   // m_failed by the progress test
	bool m_lost = false;    // +0xd9 cleared by a reroute without a way
	// A vehicle's search: the cluster search wanted (+0x8c), a segment
	// wanted (+0x50), or its search started (+0x38 at 0 or 1).
	enum class Search { None, Clusters, Segment, Started };
	Search m_search = Search::None;
	bool m_reroute = false; // +0xdb: the segment starts the path anew
	float m_left = 0;       // +0x14c: what the last refresh or search left of the path
	Vec3 m_goal;            // +0x2c
	std::vector<Waypoint> m_waypoints; // +0x78
	int32_t m_startPolygon = -1;       // +0x14
	int32_t m_goalPolygon = -1;        // +0x24
	Vec3 m_requestFrom;                // +0x18
	MapSpot m_spot;                    // the mover's record on the follower's map (+0x5c)
	std::vector<ClusterStep> m_clusterPath; // +0x90 +0x14
	size_t m_cursor = 0;                    // +0x90 +0
	size_t m_current = 0;              // +0x88
	bool m_blocked = false;            // +0xda
	float m_lastClear = 0;
	// Progress.
	float m_lastInput = 0;    // +0xb0
	float m_lastProgress = 0; // +0xa8
	Vec3 m_progressAt;        // +0x130
	float m_jumpAt = -100;    // +0xc0
	Vec3 m_sample;            // +0xc8
	bool m_jump = false;
	float m_inputLevel = 0; // the last move input handed to progress
	// The bend look-ahead's cache.
	float m_bendAt = -100;
	float m_lastSteer = -100;              // +0x110
	const NavMesh* m_steerMesh = nullptr;
	float m_bend = 0;
};

// The infantry steering (0x100ce860, run by InfanteryMoveTo 0x1008fc90,
// FloatingTankMoveTo 0x1008c7c0 and the MoveToObject interpreter) and its
// sidestep round other objects (0x100e63c0), for the moves that enable it
// (vt+0x48: MoveToFinding and MoveToObjectFinding, 0x100f9ce0).
//
// An object in the bots' world list (the follower's +0x64 vector) as the
// sidestep sees it.
struct SidestepObstacle {
	int id = -1;
	Vec3 position;          // its origin (vt+0x2c)
	float radius = 0;       // its physical part's centre radius (+0x40 vt+0x30)
	float health = 1;       // +0x40 vt+0x10
	bool soldier = false;   // ITSoldier (flag 0x200): never stepped round
	bool fixed = false;     // ITObstacle (flag 0x2000)
	bool mobile = true;     // has a Mobile part (+0x3c); without one only an ITObstacle counts
};

// The move's sidestep state (+0x64..+0x80).
struct SidestepState {
	int obstacle = -1;  // +0x64
	Vec3 point;         // +0x68: where to pass it (x/z)
	float radius = 0;   // +0x70: the room kept round it
	float distance = 0; // +0x74: how far beside it the point lies
	Vec3 at;            // +0x78: where it stood (x/z)
	bool still = false; // +0x80: fixed, or below the wreck health
};

struct SidestepSense {
	Vec3 position;            // the bot's (its controlled object's)
	int self = -1;            // that object
	Vec3 steer;               // the follower's steering point
	Vec3 ahead;               // its first waypoint over 10 m on (0x100941c0)
	Vec3 goal;                // the move's goal (+0x1c)
	int target = -1;          // a MoveToObject's object (ce860's param_5), -1 for a MoveTo
	bool avoidTarget = false; // MoveToObjectFinding's vt+0x20 (+0xf5): step round it too
	// The bot's +0xe8 and +0xec (vt+0x198, vt+0x1a0): the objects its
	// orders head for (an assist's or repair's target, a vehicle to enter).
	int related[2] = {-1, -1};
	float wreckHealth = 0.3f; // AIMain +0xdc (DAT_10139500 vt+0x68)
	std::vector<SidestepObstacle> obstacles;
	// The bot's map, for the rays beside an obstacle (no mesh: no room).
	const NavMesh* mesh = nullptr;
	const CostProfile* profile = nullptr;
	float heightTolerance = 5.0f;
};

// 0x100ce860: the way to steer (unit, x/z; (1, 0) on the point) in
// `direction`. True when the move ends here: the goal lies inside the
// obstacle's room and the bot is as close as it gets (the interpreters
// then stop the soldier and end the move), or the sidestep met a fixed
// obstacle off the mesh (`direction` is then left as it was).
bool sidestepSteer(SidestepState& state, const SidestepSense& sense, Vec3& direction);

// The ground vehicles' driving from the Mobile and ControlInfo plug-ins:
// CarMoveTo 0x10091050 (state machine 0x100e8170, controller 0x100e9d40),
// TankMoveTo 0x10091b40 (0x100de8a0, 0x100e0540) and MechMoveTo 0x1008d250
// (0x100e1f20, 0x100e3c00). The tank's and the mech's machines are the
// car's with differences (see driveControl). FloatingTankMoveTo has no
// machine: floatingTankControl.
// Find a vehicle-mesh approach to an objective when its direct goal is off
// the mesh. The optional authored position is tried first. Every returned
// point is checked with the same follower used by drivers.
std::optional<Vec3> vehicleApproachPoint(const NavMesh& mesh, const Vec3& from, const Vec3& objective,
	const Vec3* authored, const FollowerSettings& settings, const std::function<bool(const Vec3&)>& acceptable = {});

enum class Driver { Car, Tank, Mech };

struct DriveSettings {
	float maxSpeed = 15;
	float spaceNeededTweak = 0.94f;
	float speedAtZeroSpace = 3;
	float backingSpeed = 7;
	float brakeDistance = 25;
	float maxBrakePercentage = 80;
	float lookAheadTime = 1.5f;
	float minSpeedForLookAhead = 1;
	float minAngleDiffForSlowDown = 0.2f;
	float angleSlowDownScale = 1.8f;
	float maxAngleDiffSlowDown = 0.8f;
	float yawScale = 1;
	// The AI object's box (its vt+0x24, 0x100fe990): the farthest corner
	// from the object's origin (vt+0x28), from the box's centre (vt+0x30),
	// and the box's width (x) and length (z), which give the diagonal rays.
	float radius = 2.5f;
	float centreRadius = 2.5f;
	float width = 2, length = 4;
	Driver driver = Driver::Car;
};

// Another object in the bots' world list (the AI objects of the driver's
// world, its +0xd8 object's vector at +0x64) as the driver sees it.
// Soldiers (objects flagged 0x200) are not steered round, so the list
// holds the vehicles.
struct DriveObstacle {
	int id = -1;
	Vec3 position;          // its origin (vt+0x2c)
	Vec3 centre;            // its box's centre in the world
	Vec3 velocity;
	float radius = 0;       // vt+0x28
	float centreRadius = 0; // vt+0x30
	// A human sits in its driver's seat: no bot controls it (bot manager
	// slot 0x14, 0x100c79a0: the map of the bots' controlled objects'
	// adaptors, BF2142.exe 0x008a50d0) and its root PlayerControlObject is
	// in use by a player (Unit slot 0x44, 0x008a1b30 -> 0xc4c5 slots 0x18 /
	// 0x10). The machines then don't count it as avoided this tick.
	bool humanDriven = false;
};

// A mesh ray for the driver: whether it is clear to the end, else how far
// it got (3-D, from the start to the ray's output point: the machines'
// SQRT of the three differences), and the cost class of the last polygon
// it tried to enter (the rays' param_11; -1 for none). `known` is false
// when the output is (0, 0, 0) (the ray didn't start, or found no way out
// of a later polygon): the machines skip such a ray, the front, back and
// side rays leaving their room at 0. The drivers' room rays (0x100e8170
// and the tank's and mech's machines) stop at cost class 6 (and 7) and
// take the climb test.
struct DriveRay {
	bool clear = true;
	float distance = 0;
	int lastClass = -1;
	bool known = true;
	bool started = true; // false: no record to start from (the polygon -1)
};

// What the driver sees this tick.
struct DriveSense {
	float now = 0;          // the game time (the state changes at most once per time stamp)
	float error = 0;        // radians from the heading to the steering point, + to the right
	float goalDistance = 0; // to the steering point
	float speed = 0;        // along the heading (m/s, backwards negative)
	// Radians per second, + to the right: the object's world angular
	// velocity's y (the Mobile part's slot 0x20, AIDLL 0x100ab490 -> the
	// Mobile plug-in's slot 0x1c, BF2142.exe 0x008a1870 -> the object's slot
	// 0x68), read by the car's controller (0x100e9f68) and the hover tank's
	// (0x100de382).
	float yawRate = 0;
	float tilt = 0;         // max(|pitch rate|, |roll rate|)
	float remaining = 1e8f; // of the path
	float maxBend = 0;      // ahead (PathFollower::maxBend)
	// Where the vehicle is and goes: its origin, its forward and right
	// axes across the ground (unit, y = 0), its velocity, the move's goal.
	Vec3 position;
	Vec3 forward {0, 0, 1}, right {1, 0, 0};
	Vec3 velocity;
	Vec3 goal;
	std::vector<DriveObstacle> obstacles;
	// The room rays (the pathfinder's vslot 0x84 with 1: on the trace map,
	// see BotManager::drive). Without it the free space below is given.
	std::function<DriveRay(const Vec3& from, const Vec3& to)> ray;
	// The rays from an obstacle that choose the side to pass it on (vslot
	// 0x88 on the driver's own map, no stop class, the climb test).
	// Unset: `ray`.
	std::function<DriveRay(const Vec3& from, const Vec3& to)> sideRay;
	// Where the room rays start: the vehicle's spot on the trace map
	// (0x100e8170 reads the Mobile part's record for the pathfinder's map
	// +0x5c, 0x100a4510: its point at the mesh's height, kept from the last
	// time the vehicle was found on the mesh). Unset: the position.
	bool hasRayStart = false;
	Vec3 rayStart;
	// Free mesh ahead and behind (the forward and diagonal rays, the
	// backward ones) and to the sides, out to radius + 10 m.
	float freeFront = 1e9f, freeBack = 1e9f, freeLeft = 1e9f, freeRight = 1e9f;
};

struct DriveState {
	// 0 ahead; 2/3 ahead at full lock right/left of the goal; 4/5, 13/14
	// round an obstacle (back at 13/14); 6 passing an obstacle; 8 backing
	// towards a goal close behind; 9/11 backing, then turning; 12 backing
	// out of a narrow spot. The bot's +0x20c.
	int state = 0;
	float changedAt = -1;   // +0x218: one change per time stamp
	int side = 0;           // +0x210: the side an obstacle is passed on (1, 2)
	bool sideFlipped = false; // +0x214
	bool avoiding = false;  // +0x230: the side flipped: drive on, the speed capped
	int avoided = -1;       // +0x220: the obstacle in the way
	Vec3 avoidedAt;         // +0x224: where it was
	int brakingFor = -1;    // +0x234: the object ahead the speed is capped for
};

struct DriveOutput {
	float throttle = 0;
	float turn = 0; // PIYaw, + right
	int direction = 1; // +1 ahead, -1 backing
	float targetSpeed = 0;
	bool sprint = false; // PISprint (input 13): flat out near the top speed
	bool stop = false; // an obstacle sits on the goal: brake, the move is over
};

DriveOutput driveControl(const DriveSettings& settings, DriveState& state, const DriveSense& sense);

// The drivers' mesh ray (the car's, tank's and mech's machines 0x100e8170,
// 0x100de8a0, 0x100e1f20: vslot 0x84 with 1000 polygons, no width, stopping
// at cost class 6, the climb test on). A stopped ray's distance is the 3-D
// one from the origin to where it stopped (|hit - p|, then fsqrt, in each
// machine), not the distance across the ground.
DriveRay driveRay(const NavMesh& mesh, const Vec3& from, const Vec3& end, const ClimbLimits& climb);

// enhanced.cornerSteer, not retail: a steering point the vehicle's body can
// reach and leave. First 28 to 60 degrees off the way to `point` (5 to 12 m
// out, the smallest turn first), so that the controller turns while it
// backs; then beside `point` (up to 6 m across). The line to it, from the
// vehicle or from a point up to two clearances behind it, must keep half
// the box's width off the mesh's border (five parallel driveRays across the
// body; cost class 6, the map's climb test), and so must the line on to
// `point`, narrowing onto it (the follower's own point, which retail's
// portal margins allow); at it, facing `point`, the forward
// and diagonal rays must have the controller's own clearance
// (spaceNeededTweak x radius). With none, and `meshShrunk` (the map's
// generator radius: the mesh already lies that far inside the obstacles),
// the band is narrowed by it (a centre line for any vehicle up to twice
// as wide) and the search runs again, so wide vehicles aren't held to
// the border twice. None: no safe approach.
std::optional<Vec3> cornerApproach(const NavMesh& mesh, const ClimbLimits& climb, const DriveSettings& settings,
	const Vec3& position, const Vec3& point, float meshShrunk = 0);

// The tank's reset (0x100e0930, TankMoveTo's and FloatingTankMoveTo's stop):
// a throttle against the speed along the heading, t = -clamp(speed, +-0.7):
// none within 0.05, 0.4 within 0.4, else t; no turning.
float tankStopThrottle(float forwardSpeed);

// FloatingTankMoveTo (0x1008c7c0): the hover tank strafes to its steering
// point with a velocity loop (0x100de350) and never turns its hull (its
// turn control, PIRoll, is the look's). `direction` is the unit 2-D way
// from the infantry steering (sidestepSteer, 0x100ce860),
// `acceleration` the change of velocity since the last call over its time.
struct FloatingTankOutput {
	float throttle = 0; // PIThrottle
	float strafe = 0;   // PIYaw (input 0, hard-coded): sideways on the hover tank
	float targetSpeed = 0;
};
FloatingTankOutput floatingTankControl(const DriveSettings& settings, const DriveSense& sense, const Vec3& direction,
	const Vec3& acceleration);

} // namespace dice::hfe::ai
