// The enhanced mode's ray-tracing scene (not retail; enhanced.rtao): a
// two-level bounding volume hierarchy over the level's static opaque
// geometry, built on the CPU and packed into flat arrays that the compute
// shaders (Shaders/Enhanced/rt_trace.glsl, rt_terrain.glsl) read unchanged.
//
//   BLAS  one per mesh (a static mesh's opaque triangles),
//         in the mesh's own space; shared by all of its instances.
//   TLAS  one over the instances' world boxes; a leaf names instances,
//         each a BLAS and the world-to-mesh transform.
//
//   dynamic  the rigid objects that move (vehicles, their turrets, the
//         Titans): instances of BLASes the scene holds, in a small TLAS of
//         their own (DynamicTlas), refitted or rebuilt each frame in room
//         the scene reserves after its own arrays; the static TLAS and every
//         BLAS stay as built.
//
//   deformable  what bends (soldiers, enhanced.rtaoSkinned): a BLAS each,
//         in its mesh's space, the tree shared by every instance of a
//         model (DeformTopology) and only its boxes and triangles each
//         instance's, skinned and refitted each frame (on the GPU by
//         rt_skin.comp, deformBlas the CPU's same) in a room of their own
//         after the moving objects' (Scene::allocateDeformable), placed by
//         the moving objects' TLAS like any of them: moving is the TLAS's,
//         bending the BLAS's.
//
//   terrain  the primary heightmap as it is, a grid of heights, crossed
//         cell by cell (intersectHeightfield): no triangles stored.
//
// Both trees are built by the same binned-SAH builder. All of it is GPU-free so the
// tests and tools/rtbench run it anywhere. Nothing here is built while
// enhanced.rtao is off (LevelRenderer builds it on first use), and the
// simulation never sees it: physics and hit detection keep their own
// collision meshes and never use the BMA shortcut (RtBma.h).
#pragma once

#include "Render/RenderMath.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

namespace dice::hfe::render::rt {

struct Aabb {
	Vec3f min {std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
	Vec3f max {-std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};

	void grow(const Vec3f& p);
	void grow(const Aabb& b);
	bool valid() const { return min.x <= max.x && min.y <= max.y && min.z <= max.z; }
	float halfArea() const;
	Vec3f centre() const { return (min + max) * 0.5f; }
};

// 32 bytes (std430: vec3 + uint, twice). count 0: an interior node whose
// children are first and first + 1; else a leaf of `count` primitives from
// `first` (triangles in a BLAS, instances in the TLAS).
struct BvhNode {
	float min[3];
	uint32_t first;
	float max[3];
	uint32_t count;
};
static_assert(sizeof(BvhNode) == 32, "the shaders' layout");

// 48 bytes: a vertex and the two edges from it (Moller-Trumbore's form).
struct Triangle {
	float v0[4];
	float e1[4];
	float e2[4];
};
static_assert(sizeof(Triangle) == 48, "the shaders' layout");

// 64 bytes: the world-to-mesh transform as three rows (mesh = (dot(row.xyz,
// world) + row.w) per axis), the instance's BLAS root node, and the
// nearest hit it takes (a soldier traced at a coarser LOD than it is drawn
// with: within its slack a hit may be the soldier's own surface; 0 else).
struct GpuInstance {
	float worldToMesh[3][4];
	uint32_t blasRoot;
	uint32_t mesh; // the index of the mesh it places (RtScene::Builder::addMesh)
	float tMin;
	uint32_t pad;
};
static_assert(sizeof(GpuInstance) == 64, "the shaders' layout");

struct MeshInput {
	std::vector<Vec3f> positions;
	std::vector<uint32_t> indices; // three per triangle
};

struct TraceStats;

// One mesh's bottom level, built once and shared by every scene its mesh is
// placed in (LevelRenderer keeps them across rebuilds of the TLAS).
struct Blas {
	std::vector<BvhNode> nodes;
	std::vector<Triangle> triangles; // in leaf order
	bool empty() const { return triangles.empty(); }
	size_t bytes() const { return nodes.size() * sizeof(BvhNode) + triangles.size() * sizeof(Triangle); }
};
std::shared_ptr<const Blas> buildBlas(const MeshInput& mesh);

// A heightmap's samples in world space: sample (x, z) at (originX + x *
// cellX, heights[z * width + x], originZ + z * cellZ), each cell two
// triangles split along h10-h01 (as terrain::Heightmap::heightAndNormal).
struct Heightfield {
	float originX = 0, originZ = 0, cellX = 1, cellZ = 1;
	int width = 0, height = 0; // samples
	std::vector<float> heights;
	float minHeight = 0, maxHeight = 0;

	bool empty() const { return width < 2 || height < 2 || heights.size() < static_cast<size_t>(width) * height; }
	float at(int x, int z) const { return heights[static_cast<size_t>(z) * static_cast<size_t>(width) + static_cast<size_t>(x)]; }
	size_t bytes() const { return heights.size() * sizeof(float); }
	// After the heights are set: their range (the field's box).
	void updateRange();
};

// The nearest crossing of the heightfield in (tMin, tMax), walking the cells
// the ray passes over in order (both faces). rt_trace.glsl's
// rtHeightfield is the same walk.
bool intersectHeightfield(const Heightfield& field, const Vec3f& origin, const Vec3f& direction, float tMin, float tMax,
	float& t, TraceStats* stats = nullptr);

// A ray: origin, direction (need not be unit length; t is in its units) and
// the interval searched.
struct Ray {
	Vec3f origin;
	Vec3f direction;
	float tMin = 0;
	float tMax = std::numeric_limits<float>::max();
};

struct Hit {
	bool hit = false;
	float t = 0;
	uint32_t instance = 0; // into Scene::instances
	uint32_t triangle = 0; // into Scene::triangles
	float u = 0, v = 0;
};

// What a traversal did (BMA's measure; the paper counts the same).
struct TraceStats {
	uint64_t rays = 0;
	uint64_t nodes = 0;     // nodes whose box was tested (TLAS and BLAS)
	uint64_t triangles = 0; // ray-triangle tests (terrain cells' included)
	uint64_t overflows = 0; // children left out for want of stack (never, with kMaxDepth)
	void add(const TraceStats& o)
	{
		rays += o.rays;
		nodes += o.nodes;
		triangles += o.triangles;
		overflows += o.overflows;
	}
};

// The traversal's stack (both levels have their own, rt_trace.glsl's
// RT_STACK too) and the depth the builder keeps each tree within: a node's
// visit pops one entry and pushes at most two, so a tree of depth D needs
// D + 1 entries and nothing is ever left out.
constexpr int kStackSize = 64;
constexpr int kMaxDepth = 48;

// A node in the two-level tree: a TLAS node (instance kTlas) or a node of an
// instance's BLAS. BMA records and starts from these.
constexpr uint32_t kTlas = 0xffffffffu;
struct NodeRef {
	uint32_t instance = kTlas;
	uint32_t node = 0;
	bool operator==(const NodeRef& o) const { return instance == o.instance && node == o.node; }
	bool operator!=(const NodeRef& o) const { return !(*this == o); }
};
constexpr NodeRef kRoot {kTlas, 0};
constexpr NodeRef kNoNode {kTlas, 0xffffffffu};

// The ancestors of the leaf that held a hit, from the root down (BMA's
// sampling path). Capped at kMaxPath; deeper levels are left out.
constexpr int kMaxPath = 24;
struct Path {
	NodeRef nodes[kMaxPath];
	int length = 0;
};

class Scene {
public:
	class Builder {
	public:
		// Returns the mesh's index; an empty mesh still gets one (it is never hit).
		uint32_t addMesh(const MeshInput& mesh) { return addBlas(buildBlas(mesh)); }
		// A BLAS built before (buildBlas), shared rather than built again.
		// `keep`: packed even if no instance here places it (a moving
		// object's, placed later by DynamicTlas).
		uint32_t addBlas(std::shared_ptr<const Blas> blas, bool keep = false);
		// `world` places the mesh (row vectors, as RenderMath's Mat4).
		void addInstance(uint32_t mesh, const Mat4& world, float tMin = 0); // tMin: GpuInstance's
		void setTerrain(Heightfield terrain) { m_terrain = std::move(terrain); }
		// Room for `capacity` moving instances (DynamicTlas); none by default.
		void reserveDynamic(uint32_t capacity) { m_dynamicCapacity = capacity; }
		// Room for `triangles` of deformable BLASes (placeDeformable) and
		// their nodes; none by default.
		void reserveDeformable(uint32_t triangles) { m_deformCapacity = triangles; }
		Scene build() const;

	private:
		std::vector<std::shared_ptr<const Blas>> m_meshes;
		std::vector<bool> m_keep;
		Heightfield m_terrain;
		uint32_t m_dynamicCapacity = 0;
		uint32_t m_deformCapacity = 0;
		struct Placed {
			uint32_t mesh;
			Mat4 world;
			float tMin;
		};
		std::vector<Placed> m_instances;
	};

	// The packed arrays: nodes holds the TLAS from 0 to tlasNodes, then each
	// BLAS (their `first` already absolute), then the moving objects' room;
	// triangles all BLASes' in leaf order; instances the static ones in the
	// TLAS leaves' order, then the moving objects' room.
	std::vector<BvhNode> nodes;
	std::vector<Triangle> triangles;
	std::vector<GpuInstance> instances;
	uint32_t tlasNodes = 0;
	// The moving objects' room (DynamicTlas): their TLAS from node
	// dynamicNodes (its root; twice dynamicCapacity nodes of room), their
	// instances from dynamicInstances (dynamicCapacity of room).
	// dynamicCount are placed now (0: none); dynamicUsedNodes of the room's
	// nodes are in use.
	uint32_t dynamicNodes = 0, dynamicInstances = 0, dynamicCapacity = 0, dynamicCount = 0, dynamicUsedNodes = 0;
	// The deformable BLASes' room (placeDeformable): deformCapacity
	// triangles from deformTriangles, twice as many nodes from deformNodes;
	// deformUsedTriangles and deformUsedNodes of them written this frame.
	uint32_t deformNodes = 0, deformTriangles = 0, deformCapacity = 0, deformUsedNodes = 0, deformUsedTriangles = 0;
	// triangles[0] is triangle trianglesBase (dropStaticTriangles); 0 as built.
	uint32_t trianglesBase = 0;
	// Each mesh's BLAS root (Builder::addBlas's index), kNoRoot if it isn't packed.
	static constexpr uint32_t kNoRoot = 0xffffffffu;
	std::vector<uint32_t> meshRoots;
	Aabb bounds;
	Heightfield terrain; // empty: none

	bool empty() const { return instances.empty() && terrain.empty(); }
	// The world box of mesh `mesh`'s BLAS (its root's), in mesh space.
	bool meshBox(uint32_t mesh, Aabb& box) const;
	size_t bytes() const
	{
		return nodes.size() * sizeof(BvhNode) + triangles.size() * sizeof(Triangle) +
			instances.size() * sizeof(GpuInstance) + terrain.bytes();
	}

	// Closest hit (anyHit false) or any hit in (tMin, tMax). `start` begins the
	// search at that node instead of the root (only its subtree is searched);
	// `skip` leaves that node's subtree out. `path`, if given, receives the
	// hit leaf's ancestors (closest hit: the final one's). Exact: with the
	// defaults the result is the true nearest (or any) intersection.
	// The moving objects (DynamicTlas) are searched whole after the static
	// tree unless `dynamic` is false; `start` and `skip` name static nodes
	// only, and a hit on a moving object leaves `path` empty (BMA maps the
	// static tree alone).
	bool intersect(const Ray& ray, Hit& hit, bool anyHit, TraceStats* stats = nullptr, NodeRef start = kRoot,
		NodeRef skip = kNoNode, Path* path = nullptr, bool dynamic = true) const;

	// The deformable room emptied (each frame, before placing anew).
	void clearDeformable()
	{
		deformUsedNodes = deformUsedTriangles = 0;
		deformedOnCpu = false;
	}
	// Room for a BLAS of `nodes` and `triangles` after what's there: its
	// first node (its root) and triangle, false when it doesn't fit. The
	// GPU writes it (RtGpu::deform).
	bool allocateDeformable(uint32_t nodeCount, uint32_t triangleCount, uint32_t& nodeBase, uint32_t& triangleBase);
	// A BLAS written into the deformable room on the CPU (deformBlas's),
	// its indices made absolute: its root node, or kNoRoot when it doesn't
	// fit. RtGpu::updateDynamic then uploads the room's nodes and triangles.
	uint32_t placeDeformable(const Blas& blas);
	bool deformedOnCpu = false; // placeDeformable wrote the room this frame
	// The triangles nothing writes again dropped (all but the deformable
	// room's): what LevelRenderer keeps once they're uploaded. Traversal
	// skips a dropped triangle.
	void dropStaticTriangles();

	// The world box of a node.
	Aabb nodeBounds(uint32_t node) const;
	// The deepest node's depth (the root's is 0) of the TLAS or one BLAS.
	int depth(uint32_t root) const;
};

// A moving object for DynamicTlas: a mesh (Builder::addBlas's index, kept)
// and where it is (row vectors). Or, with `root` set, a deformable BLAS
// (Scene::placeDeformable's root) in place of the mesh's. The same objects
// in the same order refit the tree: an object is its `key` when set (a
// vehicle's part, whichever LOD it draws: a LOD change is no new object),
// else its mesh.
struct DynamicInstance {
	uint32_t mesh = 0;
	Mat4 world;
	uint32_t root = Scene::kNoRoot;
	Aabb bounds; // with `root`: its box in mesh space (posedBounds; the GPU writes the BLAS)
	uint64_t key = 0;
	float tMin = 0; // GpuInstance's (a coarser LOD's DeformTopology::slack)
};

// What DynamicTlas::update did.
struct DynamicStats {
	uint32_t placed = 0;    // instances in the tree
	uint32_t leftOut = 0;   // past the room, unpacked meshes or singular transforms
	bool rebuilt = false;   // built afresh (else refitted)
	float cost = 0;         // the tree's SAH cost now, against its root's area
	float builtCost = 0;    // its cost when last built
};

// A refitted tree whose SAH cost has grown past this times its cost when
// built is built again.
constexpr float kDynamicRebuild = 1.5f;

// The moving objects' TLAS, written into the room Scene::Builder reserved
// (reserveDynamic) each frame: refitted (the same meshes in the same order
// as last time, the tree kept and its boxes grown from the instances up)
// or built afresh (the set changed, or the refit's cost passed
// kDynamicRebuild times the built tree's). The static TLAS and the BLASes
// are never touched.
class DynamicTlas {
public:
	DynamicStats update(Scene& scene, const std::vector<DynamicInstance>& objects);
	// Forget the tree: the next update builds afresh (a new scene).
	void reset()
	{
		m_meshes.clear();
		m_slots.clear();
	}

private:
	std::vector<uint64_t> m_meshes; // last update's placed objects (keys, or meshes), in order
	std::vector<uint32_t> m_slots;  // instance slot -> index among the placed
	std::vector<BvhNode> m_nodes;   // the tree, room-relative
	float m_builtCost = 0;
};

// A skinned mesh's opaque triangles (enhanced.rtaoSkinned) and how each
// vertex follows the skeleton, as mesh.vert skins it: its position through
// two palette matrices, w x the first's + (1 - w) x the second's.
struct SkinVertex {
	Vec3f position;
	uint16_t bones[2] = {0, 0}; // into the palette
	float weight = 1;           // the first bone's
};
struct SkinnedInput {
	std::vector<SkinVertex> vertices;
	std::vector<uint32_t> indices; // three per triangle
	bool empty() const { return indices.size() < 3; }
};

// The vertices placed by `palette` (row vectors, as RenderMath's Mat4: a
// skinned mesh's bone x pose, LevelRenderer::skinPalette's); a bone past
// the palette's end stays where it is.
void skinPositions(const SkinnedInput& mesh, const std::vector<Mat4>& palette, std::vector<Vec3f>& positions);

// A deformable mesh's BLAS topology (enhanced.rtaoSkinned), one per skinned
// model and LOD, shared by every instance of it: the tree built once over
// the bind pose, its leaves' triangles, and the order a refit takes. Each
// instance keeps only its own boxes and triangles (deformBlas on the CPU,
// rt_skin.comp on the GPU): the tree is never built again as it bends.
struct DeformTopology {
	SkinnedInput mesh;
	std::vector<BvhNode> nodes;          // a leaf's first: its slot in leafTriangles; boxes the bind pose's
	std::vector<uint32_t> leafTriangles; // slot -> triangle (mesh.indices / 3), in leaf order
	// The interior nodes by depth, the deepest first: level i is
	// levels[levelStarts[i] .. levelStarts[i + 1]) (a node's children are
	// one level deeper, so each level's boxes need only the one before).
	std::vector<uint32_t> levels;
	std::vector<uint32_t> levelStarts;
	// Per palette entry, the bind positions of the vertices that use it:
	// posed by its matrix, the union holds every skinned vertex (one
	// between two bones lies between their images).
	std::vector<Aabb> boneBoxes;
	uint32_t paletteSize = 0;
	float builtCost = 0; // the tree's SAH cost over the bind pose
	// Traced in place of a finer LOD that is drawn (enhanced.rtaoSkinnedLod):
	// how far its surface stands off the drawn one's (lodSlack); each
	// instance takes no hit nearer (DynamicInstance::tMin). 0: the drawn LOD.
	float slack = 0;
	bool empty() const { return nodes.empty(); }
};
std::shared_ptr<const DeformTopology> buildDeformTopology(SkinnedInput mesh, float slack = 0);

// How far a coarser LOD's surface (`traced`) stands off the drawn one's in
// the bind pose: the farthest of its triangles' corners, edges' middles and
// centres from the drawn triangles (a tree over them, once per model). An
// AO ray from a drawn pixel starts at most that far inside the coarser
// surface, so its hits on its own soldier nearer than this may be false.
float lodSlack(const SkinnedInput& drawn, const SkinnedInput& traced);

// One instance's BLAS: `topology`'s tree with its boxes refitted over the
// vertices placed by `palette`, its triangles in leaf order (indices
// relative, as buildBlas's). What rt_skin.comp writes on the GPU.
void deformBlas(const DeformTopology& topology, const std::vector<Mat4>& palette, Blas& out);

// The posed mesh's box, in mesh space, from the bones alone (no vertex
// skinned): holds what deformBlas's root box holds, a little larger.
Aabb posedBounds(const DeformTopology& topology, const std::vector<Mat4>& palette);

// `local`'s box placed by `world` (v_world = v_local * world): its corners'.
Aabb placedBox(const Aabb& local, const Mat4& world);

// A tree's SAH cost: every node's area, a leaf's times its count, against
// its root's (DynamicStats::cost's measure).
float bvhCost(const std::vector<BvhNode>& nodes);

// The binned-SAH builder both levels use: `boxes` per primitive, a node array
// and the primitives' order out. Leaves hold at most `maxLeaf`, except at
// kMaxDepth, where a node becomes a leaf of whatever is left.
void buildBvh(const std::vector<Aabb>& boxes, std::vector<BvhNode>& nodes, std::vector<uint32_t>& order, uint32_t maxLeaf);

// Moller-Trumbore, both faces; t in the ray's units, within (tMin, tMax).
bool intersectTriangle(const Triangle& tri, const Vec3f& origin, const Vec3f& direction, float tMin, float tMax,
	float& t, float& u, float& v);

// The slab test: the entry distance, or a negative number for a miss.
float intersectBox(const BvhNode& node, const Vec3f& origin, const Vec3f& inverseDirection, float tMin, float tMax);

} // namespace dice::hfe::render::rt
