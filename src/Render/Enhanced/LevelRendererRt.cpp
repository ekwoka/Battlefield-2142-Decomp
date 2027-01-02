// LevelRenderer's enhanced.rtao (Enhanced/RayTracing): the ambient occlusion
// ray traced in compute against a BVH of the level's static opaque meshes and
// its terrain, in place of GTAO (LevelRendererEnhanced.cpp's prepass draws
// one or the other, never both, into the same blur and the same AO binding).
//
// Nothing here runs, and nothing is allocated, unless enhanced.enabled,
// enhanced.ssao and enhanced.rtao are all on: the BVH, its GPU buffers and the
// AO targets are made on the first frame that wants them and released when
// rtao, ssao or the enhanced mode goes off (not for a frame without the
// prepass, such as the commander's overhead view). The simulation never sees
// any of it (hit detection and physics keep their own collision meshes).
//
// The static tree: static meshes (Static kind, LOD as drawn, opaque materials
// only) where they stood when the scene was built, and the primary heightmap
// as a heightfield. Bundled and skinned meshes (vehicles, soldiers), the
// Titans' hulls, debris and a round's placed templates move, so they aren't
// in it; enhanced.rtaoDynamic and enhanced.rtaoSkinned (below, both on by
// default) add all but the debris.
// The scene is rebuilt when the static instances (which meshes, where) have
// changed and then held for kRtSettle frames; each mesh's BLAS is built once
// and kept, so a rebuild redoes only the top level.
//
// enhanced.rtaoDynamic 1 adds what moves rigidly: a vehicle's or a Titan's
// bundled mesh part by part (hull, turret, gun each a BLAS instance placed by
// its part transform), the Titans' static hulls and rooms, and a round's
// placed templates; a hidden object (destroyed, or a Titan part gone) drops
// out. Each such geometry's file is read once, every LOD's BLASes built and
// kept in the scene (Scene::Builder::addBlas keep), and a second, small TLAS
// over this frame's placements (rt::DynamicTlas) is refitted or rebuilt and
// uploaded before the RTAO passes; the static TLAS, the BLASes and the
// denoiser's history stay as they are. The LOD is the one drawn this frame
// (the G-buffer's surface, so a mesh doesn't shade itself from a coarser
// copy), else the instance's own. A geometry read for the first time is in
// the scene from the next rebuild, once none has come for kRtSettle frames.
// Soldiers (skinned) occlude with enhanced.rtaoSkinned, deformed on the GPU
// each frame (RtGpu::deform); debris doesn't yet.
//
// enhanced.rtaoResolutionScale 0.5 traces and denoises on a half-size grid
// (RtHalfRes) and upsamples into the same full-size target; its textures
// exist only while it is 0.5.
#include "Render/Enhanced/RayTracing/RtGpu.h"
#include "Render/Enhanced/RayTracing/RtLevel.h"
#include "Render/FrameStats.h"
#include "Render/LevelRenderer.h"

#include "Geometry/GeometryTemplateManager.h"
#include "Geometry/MeshFile.h"
#include "IO/File/FileManager.h"
#include "Scene/EnhancedSettings.h"
#include "Terrain/Heightmap.h"

#include <SDL3/SDL_timer.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace dice::hfe::render {

namespace {

constexpr float kRtaoRadius = 1.5f;      // as GTAO's (LevelRendererEnhanced.cpp kAORadius)
constexpr int kTerrainMaxCells = 1024;   // along a side: every sample of a 1025 heightmap
constexpr unsigned kRtSettle = 30;       // frames the static instances must hold before a rebuild
constexpr uint32_t kRtDynamicCapacity = 4096; // moving BLAS instances (parts): 512 KB of room on the GPU
// enhanced.rtaoSkinned: the soldiers' deformable BLASes' room, in triangles
// (about 30 soldiers of 4,000; their trees twice as many nodes): 14 MB on
// the GPU, and as much on the CPU, which never writes it (the scene's arrays).
constexpr uint32_t kRtSkinnedCapacity = 131072;

// FNV-1a over raw bytes.
void mix(uint64_t& hash, const void* data, size_t size)
{
	const auto* bytes = static_cast<const uint8_t*>(data);
	for (size_t i = 0; i < size; ++i) {
		hash = (hash ^ bytes[i]) * 1099511628211ull;
	}
}

// What the BVH holds (LevelRenderer::Instance's, a private type).
template <class Instance>
bool isRtStatic(const Instance& instance)
{
	const auto* mesh = instance.mesh;
	return !instance.hidden && !instance.debris && !instance.placed && mesh && !mesh->bundled && !mesh->skinned &&
		!mesh->titanInterior && !mesh->titanExterior && !mesh->road;
}

// What moves rigidly and so goes in the moving objects' tree
// (enhanced.rtaoDynamic).
template <class Instance>
bool isRtDynamic(const Instance& instance)
{
	const auto* mesh = instance.mesh;
	return !instance.hidden && !instance.debris && mesh && !mesh->skinned && !mesh->road &&
		(mesh->bundled || mesh->titanInterior || mesh->titanExterior || instance.placed);
}

// The geometry, its index and LOD that LevelRenderer::mesh's key names:
// "name" (geometry -1, LOD 0) or "name#g/l"; false for the overgrowth's.
bool parseMeshKey(const std::string& key, std::string& name, int& geometry, int& lod)
{
	if (key.find("#overgrowth") != std::string::npos) {
		return false;
	}
	const size_t hash = key.find('#');
	geometry = -1;
	lod = 0;
	name = key.substr(0, hash);
	if (hash == std::string::npos) {
		return true;
	}
	const size_t slash = key.find('/', hash);
	if (slash == std::string::npos) {
		return false;
	}
	geometry = std::atoi(key.c_str() + hash + 1);
	lod = std::atoi(key.c_str() + slash + 1);
	return true;
}

} // namespace

uint64_t LevelRenderer::rtaoBytes() const
{
	return (m_enh.rt ? m_enh.rt->bytes() : 0) + (m_enh.rtHalf ? m_enh.rtHalf->bytes() : 0);
}

bool LevelRenderer::rtaoByMotion() const
{
	return m_enh.rt && m_enh.rt->executed().motion;
}

void LevelRenderer::releaseRtao()
{
	if (m_enh.rtRaw) {
		SDL_ReleaseGPUTexture(m_gpu.device(), m_enh.rtRaw);
		m_enh.rtRaw = nullptr;
	}
	m_enh.rt.reset();
	m_enh.rtHalf.reset();
	m_enh.rtMeshes.reset();
	m_enh.rtDynamic.reset();
	m_enh.rtDynamicQuiet = 0;
	m_enh.rtDynamicStats = {};
	m_enh.rtSize[0] = m_enh.rtSize[1] = 0;
	m_enh.rtBuilt = false;
	m_enh.rtBuiltSignature = m_enh.rtSeenSignature = 0;
	m_enh.rtSettled = 0;
	m_enh.rtLastValid = false;
}

bool LevelRenderer::planRtao(uint32_t width, uint32_t height)
{
	if (m_enh.rtFailed || !m_sources) {
		return false;
	}
	if (!m_enh.rt) {
		auto rt = std::make_shared<rt::RtGpu>(m_gpu.device());
		if (!rt->ready()) {
			std::fprintf(stderr, "enhanced.rtao: no compute pipelines (%s); GTAO instead\n", rt->error().c_str());
			m_enh.rtFailed = true;
			return false;
		}
		m_enh.rt = std::move(rt);
		m_enh.rtMeshes = std::make_shared<rt::MeshCache>();
	}
	if (!m_enh.rtRaw || m_enh.rtSize[0] != width || m_enh.rtSize[1] != height) {
		if (m_enh.rtRaw) {
			SDL_ReleaseGPUTexture(m_gpu.device(), m_enh.rtRaw);
		}
		m_enh.rtRaw = m_enh.rt->createAoTarget(width, height);
		m_enh.rtSize[0] = m_enh.rtRaw ? width : 0;
		m_enh.rtSize[1] = m_enh.rtRaw ? height : 0;
		if (!m_enh.rtRaw) {
			return false;
		}
	}
	// The static instances change (a building destroyed or moved, the
	// level's objects streaming in): which meshes and where, hashed; rebuilt
	// once a change has held a while.
	uint64_t signature = 14695981039346656037ull;
	for (const Instance& instance : m_instances) {
		if (isRtStatic(instance)) {
			const GpuMesh* mesh = instance.mesh;
			mix(signature, &mesh, sizeof mesh);
			mix(signature, &instance.world, sizeof instance.world);
		}
	}
	m_enh.rtSettled = signature == m_enh.rtSeenSignature ? m_enh.rtSettled + 1 : 0;
	m_enh.rtSeenSignature = signature;
	// enhanced.rtaoDynamic: turned on or off rebuilds at once; a moving
	// geometry read since the build, once none has come for a while.
	const scene::EnhancedSettings* settings = m_sources->enhanced;
	const bool dynamic = settings && settings->rtaoDynamic > 0;
	const bool skinned = dynamic && settings->rtaoSkinned > 0;
	if (dynamic && !m_enh.rtDynamic) {
		m_enh.rtDynamic = std::make_shared<rt::DynamicMeshes>();
	}
	const bool hasRoom = m_enh.rtDynamic && m_enh.rtDynamic->inScene;
	const bool hasSkinnedRoom = m_enh.rtDynamic && m_enh.rtDynamic->skinnedInScene;
	m_enh.rtDynamicQuiet = m_enh.rtDynamic && m_enh.rtDynamic->added ? m_enh.rtDynamicQuiet + 1 : 0;
	if (!m_enh.rtBuilt || dynamic != hasRoom || skinned != hasSkinnedRoom ||
		(signature != m_enh.rtBuiltSignature && m_enh.rtSettled >= kRtSettle) ||
		(dynamic && m_enh.rtDynamicQuiet >= kRtSettle)) {
		// What the rays see changed (the static meshes, or the moving ones
		// switched on or off) where the G-buffer may not have: a history kept
		// over it fades out over ~4 kRtaoHistoryFrames frames, so start over. A
		// rebuild for moving geometry read since keeps it: only the new
		// objects' AO changes, fading in as a moving object's does.
		const bool restart =
			!m_enh.rtBuilt || dynamic != hasRoom || skinned != hasSkinnedRoom || signature != m_enh.rtBuiltSignature;
		buildRtScene(dynamic, skinned);
		if (restart) {
			m_enh.rt->resetHistory();
		}
		m_enh.rtBuiltSignature = signature;
		m_enh.rtDynamicQuiet = 0;
	}
	if (!dynamic) {
		m_enh.rtDynamicStats = {};
	}
	return m_enh.rt->hasScene();
}

void LevelRenderer::buildRtScene(bool dynamic, bool skinned)
{
	FrameStats::Load timed("enhanced.rtao scene");
	const uint64_t start = SDL_GetTicksNS();
	rt::MeshCache& cache = *m_enh.rtMeshes;
	// Which file each mesh was read from (m_meshes is keyed by it).
	std::unordered_map<const GpuMesh*, const std::string*> keys;
	for (const auto& [key, mesh] : m_meshes) {
		if (mesh) {
			keys.emplace(mesh.get(), &key);
		}
	}
	rt::Scene::Builder builder;
	std::unordered_map<const GpuMesh*, uint32_t> built; // into the builder
	size_t statics = 0, unread = 0, read = 0;
	for (const Instance& instance : m_instances) {
		if (!isRtStatic(instance)) {
			continue;
		}
		const GpuMesh* mesh = instance.mesh;
		++statics;
		auto cached = cache.meshes.find(mesh);
		if (cached == cache.meshes.end()) {
			rt::MeshInput input;
			std::string name;
			int geometryIndex = -1, lod = 0;
			const auto key = keys.find(mesh);
			const geom::GeometryTemplate* geometry = key != keys.end() &&
					parseMeshKey(*key->second, name, geometryIndex, lod)
				? m_sources->geometries.find(name)
				: nullptr;
			std::vector<uint8_t> data;
			if (geometry && geometry->kind == geom::MeshKind::Static && m_sources->files.readFile(geometry->path, data)) {
				if (const auto file = geom::parseMesh(data, geometry->kind)) {
					input = rt::staticMeshInput(*file, geometryIndex < 0 ? 0 : static_cast<size_t>(geometryIndex),
						static_cast<size_t>(std::max(lod, 0)));
				}
			}
			unread += input.indices.empty() ? 1 : 0;
			++read;
			cached = cache.meshes.emplace(mesh, input.indices.empty() ? nullptr : rt::buildBlas(input)).first;
		}
		if (!cached->second) {
			continue;
		}
		auto at = built.find(mesh);
		if (at == built.end()) {
			at = built.emplace(mesh, builder.addBlas(cached->second)).first;
		}
		builder.addInstance(at->second, instance.world);
	}
	// The primary heightmap, as a heightfield in world space.
	if (!cache.terrainRead) {
		cache.terrainRead = true;
		if (const terrain::Heightmap* ground = m_sources->heightmaps.primary(); ground && ground->loaded()) {
			const float ox = ground->originX(), oz = ground->originZ();
			const auto& scale = ground->scale();
			cache.terrain = rt::gridHeightfield(ground->width(), ground->height(),
				[&](int x, int y) {
					return Vec3f {ox + static_cast<float>(x) * scale[0], ground->sample(x, y),
						oz + static_cast<float>(y) * scale[2]};
				},
				rt::gridStep(ground->width(), ground->height(), kTerrainMaxCells));
		}
	}
	builder.setTerrain(cache.terrain);
	// The moving geometries' BLASes, every LOD's and part's, kept for the
	// moving objects' tree, and its room.
	size_t kept = 0;
	if (dynamic && m_enh.rtDynamic) {
		for (auto& [key, geometry] : m_enh.rtDynamic->geometries) {
			geometry.meshes.assign(geometry.lods.size(), {});
			for (size_t lod = 0; lod < geometry.lods.size(); ++lod) {
				for (const std::shared_ptr<const rt::Blas>& blas : geometry.lods[lod]) {
					geometry.meshes[lod].push_back(blas ? builder.addBlas(blas, true) : rt::Scene::kNoRoot);
					kept += blas ? 1 : 0;
				}
			}
		}
		builder.reserveDynamic(kRtDynamicCapacity);
		if (skinned) {
			builder.reserveDeformable(kRtSkinnedCapacity);
		}
	}
	rt::Scene scene = builder.build();
	const bool uploaded = m_enh.rt->upload(scene);
	m_enh.rtBuilt = true;
	std::fprintf(stderr,
		"enhanced.rtao: %zu static instances (%zu meshes, %zu read now, %zu unread), terrain %dx%d%s: %zu triangles, "
		"%.1f MB, %.0f ms%s\n",
		statics, built.size(), read, unread, scene.terrain.width, scene.terrain.height,
		dynamic ? (", moving: " + std::to_string(kept) + " BLASes kept, room for " + std::to_string(kRtDynamicCapacity) +
					  (skinned ? " and " + std::to_string(kRtSkinnedCapacity) + " skinned triangles" : ""))
					  .c_str()
				: "",
		scene.triangles.size(), static_cast<double>(scene.bytes()) / (1024.0 * 1024.0),
		static_cast<double>(SDL_GetTicksNS() - start) * 1e-6, uploaded ? "" : " (upload failed: GTAO instead)");
	if (!dynamic) {
		// Off: the moving geometries' BLASes and the soldiers' topologies go
		// too (read again if it is turned back on).
		m_enh.rtDynamic.reset();
		m_enh.rt->releaseDeform();
	} else if (m_enh.rtDynamic) {
		rt::DynamicMeshes& d = *m_enh.rtDynamic;
		d.inScene = true;
		d.skinnedInScene = skinned;
		d.added = false;
		d.tlas.reset();
		if (!skinned) {
			d.skinned.clear();
			m_enh.rt->releaseDeform();
		}
		// The CPU side of the room: the moving objects' tree is written there
		// and uploaded from there. Nothing traces on the CPU, so the static
		// triangles go; the nodes stay (the BLAS roots' boxes, the room).
		scene.dropStaticTriangles();
		d.scene = std::move(scene);
	}
}

void LevelRenderer::placeRtDynamic(SDL_GPUCommandBuffer* commands, uint32_t cullStep)
{
	rt::DynamicMeshes* d = m_enh.rtDynamic.get();
	RtaoDynamicStats& stats = m_enh.rtDynamicStats;
	stats = {};
	if (!d || !d->inScene || !m_sources) {
		return;
	}
	stats.on = true;
	const uint64_t start = SDL_GetTicksNS();
	const rt::View view = rt::View::fromMatrices(m_enh.view, m_enh.projection, m_enh.size[0], m_enh.size[1]);
	// A drawn mesh's geometry and LOD: its file read once, every LOD's
	// BLASes by part built (all LODs, so the next one drawn is in the scene).
	const auto geometryOf = [&](const GpuMesh* mesh, size_t& lod) -> const rt::DynamicMeshes::Geometry* {
		auto known = d->byMesh.find(mesh);
		if (known == d->byMesh.end()) {
			auto key = d->keys.find(mesh);
			if (key == d->keys.end()) {
				d->keys.clear(); // a mesh loaded since: m_meshes again
				for (const auto& [name, gpuMesh] : m_meshes) {
					if (gpuMesh) {
						d->keys.emplace(gpuMesh.get(), name);
					}
				}
				key = d->keys.find(mesh);
			}
			FrameStats::Load timed("enhanced.rtao moving mesh");
			std::pair<const rt::DynamicMeshes::Geometry*, size_t> found {nullptr, 0};
			std::string name;
			int geometryIndex = -1, wantedLod = 0;
			const geom::GeometryTemplate* geometry = key != d->keys.end() &&
					parseMeshKey(key->second, name, geometryIndex, wantedLod)
				? m_sources->geometries.find(name)
				: nullptr;
			std::vector<uint8_t> data;
			if (geometry && (geometry->kind == geom::MeshKind::Static || geometry->kind == geom::MeshKind::Bundled) &&
				m_sources->files.readFile(geometry->path, data)) {
				if (const auto file = geom::parseMesh(data, geometry->kind)) {
					const bool bundled = geometry->kind == geom::MeshKind::Bundled;
					// The geometry LevelRenderer::mesh draws for that key.
					const size_t index = geometryIndex >= 0 ? static_cast<size_t>(geometryIndex)
						: bundled && file->geometries.size() > 1 ? 1 : 0;
					if (index < file->geometries.size() && !file->geometries[index].lods.empty()) {
						const std::string at = geometry->path + "#" + std::to_string(index);
						auto [it, added] = d->geometries.try_emplace(at);
						if (added) {
							for (size_t l = 0; l < file->geometries[index].lods.size(); ++l) {
								std::vector<std::shared_ptr<const rt::Blas>> parts;
								for (const rt::MeshInput& part : rt::partMeshInputs(*file, index, l, bundled)) {
									parts.push_back(part.indices.empty() ? nullptr : rt::buildBlas(part));
								}
								it->second.lods.push_back(std::move(parts));
							}
							d->added = true;
						}
						found = {&it->second,
							std::min(static_cast<size_t>(std::max(wantedLod, 0)), file->geometries[index].lods.size() - 1)};
					}
				}
			}
			known = d->byMesh.emplace(mesh, found).first;
		}
		lod = known->second.second;
		return known->second.first;
	};
	// The LOD drawn this frame, where it was drawn.
	std::unordered_map<const Instance*, const GpuMesh*> drawn;
	for (const DrawItem& item : m_drawList) {
		drawn.emplace(item.instance, item.mesh);
	}
	d->objects.clear();
	for (const Instance& instance : m_instances) {
		if (!isRtDynamic(instance)) {
			continue;
		}
		const auto shown = drawn.find(&instance);
		const GpuMesh* mesh = shown != drawn.end() && shown->second && !shown->second->skinned ? shown->second : instance.mesh;
		size_t lod = 0;
		const rt::DynamicMeshes::Geometry* geometry = geometryOf(mesh, lod);
		if (!geometry || lod >= geometry->meshes.size()) {
			stats.leftOut += geometry ? 1 : 0; // read, not in the scene yet
			continue;
		}
		const std::vector<uint32_t>& parts = geometry->meshes[lod];
		for (size_t part = 0; part < parts.size(); ++part) {
			if (parts[part] == rt::Scene::kNoRoot) {
				continue;
			}
			// A bundled mesh's vertex: its part's transform (relative to the
			// object), then the object's; a static one's the object's alone.
			const bool posed = mesh->bundled && part < instance.parts.size();
			rt::DynamicInstance object;
			object.mesh = parts[part];
			object.world = posed ? instance.parts[part] * instance.world : instance.world;
			// The object and its part, whichever LOD it draws: a LOD change refits.
			object.key = (static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&instance)) << 8) | part;
			d->objects.push_back(object);
		}
	}
	if (d->skinnedInScene) {
		placeRtSkinned(commands, view, cullStep);
	}
	const rt::DynamicStats placed = d->tlas.update(d->scene, d->objects);
	stats.placed = placed.placed;
	stats.leftOut += placed.leftOut;
	stats.rebuilt = placed.rebuilt;
	stats.geometries = static_cast<uint32_t>(d->geometries.size());
	m_enh.rt->updateDynamic(commands, d->scene, &stats.uploadBytes);
	stats.cpuMs = static_cast<double>(SDL_GetTicksNS() - start) * 1e-6;
}

void LevelRenderer::placeRtSkinned(SDL_GPUCommandBuffer* commands, const rt::View& view, uint32_t cullStep)
{
	const Vec3f eye = view.eye;
	rt::DynamicMeshes& d = *m_enh.rtDynamic;
	RtaoDynamicStats& stats = m_enh.rtDynamicStats;
	stats.skinnedOn = true;
	d.scene.clearDeformable();
	// enhanced.rtaoSkinnedLod: traced that many LODs coarser than drawn; a
	// change builds every topology again (RtGpu keeps them by address).
	const int lodOffset = m_sources->enhanced ? m_sources->enhanced->rtaoSkinnedLod : 0;
	if (lodOffset != d.skinnedLod) {
		d.skinned.clear();
		d.skinnedRigs.clear();
		m_enh.rt->releaseDeform();
		d.skinnedLod = lodOffset;
	}
	// A drawn skinned mesh's topology (that LOD's file read once, its tree
	// built once over the bind pose; at a coarser LOD with its slack and rigs).
	const auto topologyOf = [&](const GpuMesh* mesh) -> std::shared_ptr<const rt::DeformTopology> {
		auto known = d.skinned.find(mesh);
		if (known != d.skinned.end()) {
			return known->second;
		}
		auto key = d.keys.find(mesh);
		if (key == d.keys.end()) {
			d.keys.clear(); // a mesh loaded since: m_meshes again
			for (const auto& [name, gpuMesh] : m_meshes) {
				if (gpuMesh) {
					d.keys.emplace(gpuMesh.get(), name);
				}
			}
			key = d.keys.find(mesh);
		}
		FrameStats::Load timed("enhanced.rtao skinned mesh");
		std::shared_ptr<const rt::DeformTopology> topology;
		std::string name;
		int geometryIndex = -1, lod = 0;
		const geom::GeometryTemplate* geometry =
			key != d.keys.end() && parseMeshKey(key->second, name, geometryIndex, lod) ? m_sources->geometries.find(name)
																					   : nullptr;
		std::vector<uint8_t> data;
		if (geometry && geometry->kind == geom::MeshKind::Skinned && m_sources->files.readFile(geometry->path, data)) {
			if (const auto file = geom::parseMesh(data, geometry->kind)) {
				// The geometry LevelRenderer::mesh draws for that key (1, the
				// third person's, when there are more).
				const size_t index = geometryIndex >= 0 ? static_cast<size_t>(geometryIndex)
					: file->geometries.size() > 1 ? 1 : 0;
				const size_t drawnLod = static_cast<size_t>(std::max(lod, 0));
				const size_t lodCount = index < file->geometries.size() ? file->geometries[index].lods.size() : 0;
				const size_t tracedLod = lodCount > 0
					? std::min(drawnLod + static_cast<size_t>(d.skinnedLod), lodCount - 1)
					: drawnLod;
				rt::SkinnedInput input = rt::skinnedMeshInput(*file, index, tracedLod);
				if (!input.empty() && tracedLod > drawnLod) {
					const rt::SkinnedInput drawnInput = rt::skinnedMeshInput(*file, index, drawnLod);
					const float slack = drawnInput.empty() ? 0.0f : rt::lodSlack(drawnInput, input);
					auto& rigs = d.skinnedRigs[mesh];
					for (const auto& rig : file->geometries[index].lods[tracedLod].rigs) {
						for (const geom::Bone& bone : rig) {
							rigs.emplace_back(bone.id, bone.matrix);
						}
					}
					topology = rt::buildDeformTopology(std::move(input), slack);
				} else if (!input.empty()) {
					topology = rt::buildDeformTopology(std::move(input));
				}
			}
		}
		if (topology && topology->empty()) {
			topology = nullptr;
		}
		d.skinned.emplace(mesh, topology);
		return topology;
	};
	// The drawn skinned meshes the prepass posed this frame, the nearest first.
	struct Drawn {
		const Instance* instance;
		const GpuMesh* mesh;
		float distance;
	};
	std::vector<Drawn> drawn;
	std::unordered_set<const Instance*> seen;
	for (const DrawItem& item : m_drawList) {
		if (!item.mesh || !item.mesh->skinned || item.instance->hidden || !seen.insert(item.instance).second) {
			continue;
		}
		const Mat4& w = item.instance->world;
		const Vec3f off = Vec3f {w.at(3, 0), w.at(3, 1), w.at(3, 2)} - eye;
		drawn.push_back({item.instance, item.mesh, dot(off, off)});
	}
	std::sort(drawn.begin(), drawn.end(), [](const Drawn& a, const Drawn& b) { return a.distance < b.distance; });
	std::vector<rt::DeformJob> jobs;
	std::vector<Mat4> palette;
	const size_t firstObject = d.objects.size();
	uint32_t triangles = 0;
	for (const Drawn& s : drawn) {
		const auto pose = m_poses.find(s.instance);
		const std::shared_ptr<const rt::DeformTopology> topology = topologyOf(s.mesh);
		if (pose == m_poses.end() || pose->second.empty() || !topology) {
			continue; // unposed (a dropped kit), or nothing opaque
		}
		rt::DeformJob job;
		job.topology = topology;
		const uint32_t count = static_cast<uint32_t>(topology->leafTriangles.size());
		if (!d.scene.allocateDeformable(static_cast<uint32_t>(topology->nodes.size()), count, job.nodeBase,
				job.triangleBase)) {
			++stats.skinnedLeftOut; // the room is full: the farther ones go
			continue;
		}
		// The rigs' palettes end to end, as skinnedMeshInput numbers the
		// bones (skinPalette's: mesh -> bone -> the object).
		std::vector<Mat4> own;
		const auto place = [&](int node, const anim::Matrix& meshToBone) {
			const anim::Matrix skin = node >= 0 && static_cast<size_t>(node) < pose->second.size()
				? anim::multiply(meshToBone, pose->second[static_cast<size_t>(node)])
				: meshToBone;
			Mat4 m;
			std::copy(skin.begin(), skin.end(), m.m.begin());
			own.push_back(m);
		};
		// A coarser LOD traced (enhanced.rtaoSkinnedLod): its own rigs.
		const auto coarser = d.skinnedRigs.find(s.mesh);
		if (coarser != d.skinnedRigs.end()) {
			for (const auto& [node, meshToBone] : coarser->second) {
				place(node, meshToBone);
			}
		} else {
			for (const auto& rig : s.mesh->rigs) {
				for (const RigBone& bone : rig) {
					place(bone.node, bone.meshToBone);
				}
			}
		}
		own.resize(topology->paletteSize);
		job.paletteFirst = static_cast<uint32_t>(palette.size());
		palette.insert(palette.end(), own.begin(), own.end());
		rt::DynamicInstance object;
		object.root = job.nodeBase;
		object.bounds = rt::posedBounds(*topology, own);
		object.world = s.instance->world;
		object.tMin = topology->slack;
		if (cullStep > 0) {
			job.reach = rt::surfaceReach(view, rt::placedBox(object.bounds, object.world), kRtaoRadius);
		}
		object.key = (static_cast<uint64_t>(reinterpret_cast<uintptr_t>(s.instance)) << 8) | 0xffu;
		d.objects.push_back(object);
		jobs.push_back(std::move(job));
		triangles += count;
	}
	rt::DeformGpuStats gpu;
	// enhanced.rtaoCull: the G-buffer is drawn; the trace reads every
	// cullStep-th texel of it.
	rt::DeformCull cull;
	cull.normalDepth = m_enh.normalDepth;
	cull.sampler = m_gpu.pointSampler();
	cull.step = cullStep;
	if (!jobs.empty() && !m_enh.rt->deform(commands, jobs, palette, &gpu, cullStep > 0 ? &cull : nullptr)) {
		// Not written: their room holds nothing this frame, so they stay out.
		d.objects.resize(firstObject);
		stats.skinnedLeftOut += static_cast<uint32_t>(jobs.size());
		jobs.clear();
		triangles = 0;
	}
	stats.skinnedPlaced = static_cast<uint32_t>(jobs.size());
	stats.skinnedTriangles = triangles;
	stats.skinnedUploadBytes = gpu.frameBytes + gpu.topologyBytes;
	stats.skinnedModels = static_cast<uint32_t>(
		std::count_if(d.skinned.begin(), d.skinned.end(), [](const auto& entry) { return entry.second != nullptr; }));
}

bool LevelRenderer::dispatchRtao(SDL_GPUCommandBuffer* commands)
{
	const scene::EnhancedSettings* settings = m_sources ? m_sources->enhanced : nullptr;
	const rt::View view = rt::View::fromMatrices(m_enh.view, m_enh.projection, m_enh.size[0], m_enh.size[1]);
	rt::AoSettings ao;
	ao.radius = kRtaoRadius;
	ao.rays = settings ? settings->rtaoRays : 1;
	// The directions turn each frame; the denoiser's history gathers them.
	ao.frame = m_enh.frame;
	rt::BmaSettings bma; // exact only: the approximate mode is rtbench's
	// Camera rays sample the tiles (the AO rays' own mostly miss: RtBma.h).
	bma.sample = rt::BmaSettings::Sample::CameraRay;
	const bool useBma = settings && settings->rtaoBma > 0;
	// enhanced.rtaoHistory 1: the adaptive history (rtao_temporal.comp). Both
	// keep the same history, so switching needs no restart.
	const bool adaptive = settings && settings->rtaoHistory > 0;
	// enhanced.rtaoGhost 1: the history held locally to this frame's rays
	// where a moving occluder left a ghost (rtao_temporal.comp).
	const bool local = settings && settings->rtaoGhost > 0;
	// enhanced.rtaoMotion 1: last frame's texel by the prepass's motion
	// vectors, the moving meshes' included, not by the camera alone. At a
	// cut the motion is none (beginEnhancedFrame), so the camera's instead.
	// The moving objects' tree (enhanced.rtaoDynamic) is placed from the
	// same Instance::world and parts the motion pass reads.
	const bool byMotion = settings && settings->rtaoMotion > 0 && m_enh.motionVectors && !m_enh.motionCut;
	SDL_GPUTexture* motion = byMotion ? m_enh.motion : nullptr;
	const float jitterX = m_enh.jitter.at(3, 0), jitterY = m_enh.jitter.at(3, 1);
	// enhanced.rtaoResolutionScale 0.5: traced and denoised on the half grid,
	// then upsampled into rtRaw.
	bool half = settings && settings->rtaoResolutionScale < 0.75f && !m_enh.rtHalfFailed;
	if (half && !m_enh.rtHalf) {
		auto made = std::make_shared<rt::RtHalfRes>(m_gpu.device());
		if (!made->ready()) {
			std::fprintf(stderr, "enhanced.rtaoResolutionScale: no compute pipelines (%s); the full size instead\n",
				made->error().c_str());
			m_enh.rtHalfFailed = true;
			half = false;
		} else {
			m_enh.rtHalf = std::move(made);
		}
	}
	if (half && !m_enh.rtHalf->ensure(m_enh.size[0], m_enh.size[1])) {
		std::fprintf(stderr, "enhanced.rtaoResolutionScale: no half-size targets (%s); the full size instead\n",
			m_enh.rtHalf->error().c_str());
		m_enh.rtHalfFailed = true; // not remade (pipelines and all) every frame
		half = false;
	}
	if (!half) {
		m_enh.rtHalf.reset(); // back at 1 (or unmade): its targets go
	}
	if (settings && settings->rtaoDynamic > 0) {
		// enhanced.rtaoCull: the texels the trace reads, every one or (at
		// half size) every second each way (rtao_downsample.comp's).
		placeRtDynamic(commands, settings->rtaoCull > 0 ? (half ? 2u : 1u) : 0u);
	}
	// The history reprojects from the last frame RTAO ran, if that was the
	// one before at the same size.
	const bool continued = m_enh.rtLastValid && m_enh.rtLastFrame + 1 == m_enh.frame && m_enh.rtLastHalf == half;
	const rt::View last = rt::View::fromMatrices(m_enh.rtLastView, m_enh.rtLastProjection, m_enh.size[0], m_enh.size[1]);
	bool ok = false;
	if (half) {
		const rt::HalfGrid grid = rt::halfGrid(view, jitterX, jitterY);
		const rt::HalfGrid lastGrid = rt::halfGrid(last, m_enh.rtLastJitter[0], m_enh.rtLastJitter[1]);
		const rt::RtAoUniforms uniforms = rt::rtaoUniforms(
			grid.view, ao, useBma ? &bma : nullptr, m_enh.rt->tlasNodes(), grid.jitterX, grid.jitterY);
		rt::RtDenoiseUniforms denoise = rt::rtDenoiseUniforms(grid.view, grid.jitterX, grid.jitterY,
			continued ? &lastGrid.view : nullptr, lastGrid.jitterX, lastGrid.jitterY, adaptive);
		rt::rtaoLocalHistory(denoise, local);
		rt::rtaoMotionVectors(denoise, m_enh.size[0], m_enh.size[1], 2, jitterX, jitterY, m_enh.rtLastJitter[0],
			m_enh.rtLastJitter[1]);
		rt::RtHalfRes& h = *m_enh.rtHalf;
		ok = h.downsample(commands, m_enh.normalDepth, m_gpu.pointSampler())
			&& m_enh.rt->dispatch(commands, h.normalDepth(), m_gpu.pointSampler(), h.ao(), uniforms, &denoise, motion)
			&& h.upsample(commands, m_enh.normalDepth, m_gpu.pointSampler(), h.ao(), m_enh.rtRaw, view, jitterX, jitterY);
	} else {
		const rt::RtAoUniforms uniforms =
			rt::rtaoUniforms(view, ao, useBma ? &bma : nullptr, m_enh.rt->tlasNodes(), jitterX, jitterY);
		rt::RtDenoiseUniforms denoise = rt::rtDenoiseUniforms(view, jitterX, jitterY, continued ? &last : nullptr,
			m_enh.rtLastJitter[0], m_enh.rtLastJitter[1], adaptive);
		rt::rtaoLocalHistory(denoise, local);
		rt::rtaoMotionVectors(denoise, m_enh.size[0], m_enh.size[1], 1, jitterX, jitterY, m_enh.rtLastJitter[0],
			m_enh.rtLastJitter[1]);
		ok = m_enh.rt->dispatch(commands, m_enh.normalDepth, m_gpu.pointSampler(), m_enh.rtRaw, uniforms, &denoise, motion);
	}
	m_enh.rtLastValid = ok;
	m_enh.rtLastHalf = half;
	m_enh.rtLastFrame = m_enh.frame;
	m_enh.rtLastView = m_enh.view;
	m_enh.rtLastProjection = m_enh.projection;
	m_enh.rtLastJitter[0] = jitterX;
	m_enh.rtLastJitter[1] = jitterY;
	return ok;
}

} // namespace dice::hfe::render
