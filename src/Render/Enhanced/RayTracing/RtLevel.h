// The level's geometry for the ray-tracing scene (enhanced.rtao): what
// LevelRenderer feeds RtScene::Builder. GpuMesh keeps only GPU buffers, so a
// static mesh's triangles are read again from its file (as LevelRenderer::mesh
// reads them), and the terrain's from the primary heightmap's samples.
#pragma once

#include "Render/Enhanced/RayTracing/RtScene.h"

#include <array>
#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dice::hfe::geom {
struct MeshFile;
}

namespace dice::hfe::render::rt {

// The opaque triangles (alpha mode 0, no additive "alpha_one" technique) of
// one LOD of one geometry, in mesh space; empty when there are none.
MeshInput staticMeshInput(const geom::MeshFile& file, size_t geometry, size_t lod);

// The same triangles split by part, each in its part's space: a bundled
// mesh's part is the first byte of a vertex's blend indices (as
// LevelRenderer::mesh reads it, 0..63), a triangle going with its first
// corner's; anything else is all part 0. One MeshInput per part index up to
// the highest used (empty for a part with none).
std::vector<MeshInput> partMeshInputs(const geom::MeshFile& file, size_t geometry, size_t lod, bool bundled);

// A skinned mesh's opaque triangles of one LOD (enhanced.rtaoSkinned), in
// mesh space, each vertex with its two bones and the first's weight (as
// LevelRenderer::mesh reads them: the blend indices' first two bytes and the
// blend weight, 1 when there is none). Material m uses rig m (lod.rigs, as
// LevelRenderer's GpuMesh::rigs), so a bone is an index into the rigs laid
// end to end: rig m's bone b is the palette's entry (the sizes of rigs 0 to
// m - 1) + b. A triangle on a bone past its rig's end is left out.
SkinnedInput skinnedMeshInput(const geom::MeshFile& file, size_t geometry, size_t lod);

// A sample grid (width x height samples, `position(x, y)` in world space) cut
// into chunks of at most `chunk` x `chunk` cells, taking every `step`th sample
// (the last row and column always). One mesh per chunk, in world space.
std::vector<MeshInput> gridChunks(int width, int height, const std::function<Vec3f(int, int)>& position, int step,
	int chunk);

// The same grid as a heightfield (rt::Heightfield, traced cell by cell
// rather than as triangles): every `step`th sample, the grid assumed regular
// (position(x, y)'s x and z a multiple of the spacing); a remainder of fewer
// than `step` samples at the far edges is left out.
Heightfield gridHeightfield(int width, int height, const std::function<Vec3f(int, int)>& position, int step);

// What LevelRenderer keeps while enhanced.rtao is on: each static mesh's
// BLAS (by the GpuMesh it was read for; null when its file gave no opaque
// triangles), so a rebuild after objects come, go or move reads no file and
// builds no BLAS twice, only the top level; and the terrain's heightfield.
//
// And, with enhanced.rtaoDynamic, each moving mesh's BLASes by part (the
// drawn LOD's; null for a part with no opaque triangles), kept in the scene
// (Scene::Builder::addBlas keep) for DynamicTlas to place each frame.
struct MeshCache {
	std::unordered_map<const void*, std::shared_ptr<const Blas>> meshes;
	Heightfield terrain;
	bool terrainRead = false;
};

// What LevelRenderer keeps for enhanced.rtaoDynamic: each moving geometry's
// BLASes by LOD and part (read once, every LOD at a time, so a vehicle
// coming nearer finds its next LOD already in the scene), the scene as last
// built (the CPU side of the moving objects' room; its triangles dropped
// once uploaded) and the moving objects' tree.
struct DynamicMeshes {
	struct Geometry {
		std::vector<std::vector<std::shared_ptr<const Blas>>> lods; // by LOD, by part (null: no opaque triangles)
		std::vector<std::vector<uint32_t>> meshes; // their Scene::Builder index at the last build, by LOD and part (Scene::kNoRoot: none)
	};
	std::map<std::string, Geometry> geometries; // by "<file>#<geometry index>"
	// A drawn mesh (GpuMesh) to its geometry and LOD; null: nothing to read.
	std::unordered_map<const void*, std::pair<const Geometry*, size_t>> byMesh;
	std::unordered_map<const void*, std::string> keys; // a GpuMesh's LevelRenderer::m_meshes key
	bool added = false;  // a geometry read since the last build
	bool inScene = false; // the last build reserved the room
	Scene scene;
	DynamicTlas tlas;
	std::vector<DynamicInstance> objects; // this frame's
	// enhanced.rtaoSkinned: each drawn skinned mesh's (GpuMesh, one LOD)
	// topology, read and built once (null: nothing opaque to trace); whether
	// the last build reserved the deformable room.
	std::unordered_map<const void*, std::shared_ptr<const DeformTopology>> skinned;
	// enhanced.rtaoSkinnedLod: what `skinned` was built for (LODs coarser
	// than drawn), and per mesh traced at a coarser LOD that LOD's rigs, one
	// after another (each bone's node and mesh-to-bone matrix), for its
	// palette; none: the drawn mesh's.
	int skinnedLod = 0;
	std::unordered_map<const void*, std::vector<std::pair<int, std::array<float, 16>>>> skinnedRigs;
	bool skinnedInScene = false;
};

// The step that keeps a grid's cells at most `maxCells` along each side.
int gridStep(int width, int height, int maxCells);

} // namespace dice::hfe::render::rt
