// enhanced.rtao's level side (Render/Enhanced/RayTracing/RtLevel.h,
// Render/Enhanced/LevelRendererRt.cpp): a static mesh's opaque triangles read
// from its file, the heightmap's cells in chunks, and the whole of it in
// LevelRenderer on a small synthetic level (no game files): RTAO replaces
// GTAO, only darkens, BMA's exact mode draws the same frame, and turning it
// off frees its buffers. The level test is skipped without a GPU device;
// BF2142_RT_PNG_DIR saves its frames (no AO, GTAO, RTAO, RTAO with BMA~).
#include "Render/Enhanced/RayTracing/RtLevel.h"
#include "TestMain.h"

#include "Geometry/MeshFile.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifdef BF2142_RENDER_TESTS
#include "Geometry/GeometryTemplateManager.h"
#include "IO/File/FileManager.h"
#include "Render/Enhanced/RayTracing/RtGpu.h"
#include "Render/LevelRenderer.h"
#include "Render/PngWriter.h"
#include "Scene/EnhancedSettings.h"
#include "Terrain/Heightmap.h"
#include "World/Object.h"
#include "World/ObjectTemplateManager.h"

#include <SDL3/SDL.h>
#endif

using namespace dice::hfe;
using namespace dice::hfe::render;
using namespace dice::hfe::render::rt;

namespace {

struct TestMaterial {
	uint32_t alphaMode = 0;
	std::string technique = "Base";
	std::vector<Vec3f> boxMin, boxMax; // boxes, both windings (the renderer culls one)
};

// A version 10 .staticMesh with one geometry, one LOD and these materials:
// position, normal and uv per vertex, each face's four corners with its
// outward normal. `bundled`: a .bundledMesh instead, each box its own part
// (the blend indices' first byte).
std::vector<uint8_t> staticMeshBytes(const std::vector<TestMaterial>& materials, bool bundled = false)
{
	std::vector<uint8_t> bytes;
	const auto write = [&bytes](auto value) {
		const auto* data = reinterpret_cast<const uint8_t*>(&value);
		bytes.insert(bytes.end(), data, data + sizeof(value));
	};
	const auto u32 = [&](uint32_t value) { write(value); };
	const auto text = [&](const std::string& value) {
		u32(static_cast<uint32_t>(value.size()));
		bytes.insert(bytes.end(), value.begin(), value.end());
	};
	struct Range {
		uint32_t vertexStart, indexStart, indexCount, vertexCount;
	};
	const size_t floats = bundled ? 9 : 8; // a bundled vertex's blend indices ride in a ninth
	std::vector<float> vertices;
	std::vector<uint16_t> indices;
	std::vector<Range> ranges;
	uint32_t parts = 0;
	for (const TestMaterial& m : materials) {
		Range r {static_cast<uint32_t>(vertices.size() / floats), static_cast<uint32_t>(indices.size()), 0, 0};
		for (size_t b = 0; b < m.boxMin.size(); ++b, ++parts) {
			const float lo[3] = {m.boxMin[b].x, m.boxMin[b].y, m.boxMin[b].z};
			const float hi[3] = {m.boxMax[b].x, m.boxMax[b].y, m.boxMax[b].z};
			for (int axis = 0; axis < 3; ++axis) {
				for (int side = 0; side < 2; ++side) {
					const int u = (axis + 1) % 3, v = (axis + 2) % 3;
					const uint32_t base = static_cast<uint32_t>(vertices.size() / floats) - r.vertexStart;
					for (int corner = 0; corner < 4; ++corner) {
						float p[3];
						p[axis] = side ? hi[axis] : lo[axis];
						p[u] = corner == 1 || corner == 2 ? hi[u] : lo[u];
						p[v] = corner >= 2 ? hi[v] : lo[v];
						float n[3] = {0, 0, 0};
						n[axis] = side ? 1.0f : -1.0f;
						vertices.insert(vertices.end(), {p[0], p[1], p[2], n[0], n[1], n[2], 0, 0});
						if (bundled) {
							const uint8_t blend[4] = {static_cast<uint8_t>(parts), 0, 0, 0};
							float packed;
							std::memcpy(&packed, blend, sizeof packed);
							vertices.push_back(packed);
						}
					}
					for (uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u, 0u, 2u, 1u, 0u, 3u, 2u}) {
						indices.push_back(static_cast<uint16_t>(base + i));
					}
				}
			}
		}
		r.vertexCount = static_cast<uint32_t>(vertices.size() / floats) - r.vertexStart;
		r.indexCount = static_cast<uint32_t>(indices.size()) - r.indexStart;
		ranges.push_back(r);
	}
	u32(0); u32(10); u32(0); u32(0); u32(0); write(uint8_t {0});
	u32(1); // geometries
	u32(1); // LODs
	u32(bundled ? 5 : 4); // vertex elements
	const auto element = [&](uint16_t stream, uint16_t offset, uint16_t type, uint16_t usage) {
		write(stream); write(offset); write(type); write(usage);
	};
	element(0, 0, 2, 0);   // position, Float3
	element(0, 12, 2, 3);  // normal
	element(0, 24, 1, 5);  // uv, Float2
	if (bundled) element(0, 32, 4, 2); // blend indices, D3DColor
	element(255, 0, 17, 0);
	u32(4);
	u32(static_cast<uint32_t>(floats * 4));
	u32(static_cast<uint32_t>(vertices.size() / floats));
	for (float f : vertices) write(f);
	u32(static_cast<uint32_t>(indices.size()));
	for (uint16_t i : indices) write(i);
	u32(0);
	for (float f : {-100.0f, -100.0f, -100.0f, 100.0f, 100.0f, 100.0f}) write(f); // the LOD's bounds
	if (bundled) {
		u32(parts);
	} else {
		u32(1); // nodes
		for (int i = 0; i < 16; ++i) write(i % 5 == 0 ? 1.0f : 0.0f);
	}
	u32(static_cast<uint32_t>(materials.size()));
	for (size_t i = 0; i < materials.size(); ++i) {
		u32(materials[i].alphaMode);
		text(bundled ? "BundledMesh.fx" : "StaticMesh.fx");
		text(materials[i].technique);
		u32(0); // maps
		u32(ranges[i].vertexStart); u32(ranges[i].indexStart);
		u32(ranges[i].indexCount); u32(ranges[i].vertexCount);
		u32(0); u32(0);
	}
	return bytes;
}

bool hitsAt(const Scene& scene, float x, float z, float& y)
{
	Ray ray;
	ray.origin = {x, 100, z};
	ray.direction = {0, -1, 0};
	Hit hit;
	if (!scene.intersect(ray, hit, false)) {
		return false;
	}
	y = 100 - hit.t;
	return true;
}

} // namespace

TEST(RayTracing_StaticMeshInputReadsOpaqueMaterials)
{
	TestMaterial wall;
	wall.boxMin = {{0, 0, 0}};
	wall.boxMax = {{2, 3, 1}};
	TestMaterial fence; // alpha tested: lets light through
	fence.alphaMode = 2;
	fence.boxMin = {{5, 0, 0}};
	fence.boxMax = {{6, 1, 1}};
	TestMaterial glow; // opaque but additive
	glow.technique = "Base_alpha_one";
	glow.boxMin = {{8, 0, 0}};
	glow.boxMax = {{9, 1, 1}};
	TestMaterial glass; // blended
	glass.alphaMode = 1;
	glass.boxMin = {{10, 0, 0}};
	glass.boxMax = {{11, 1, 1}};
	const auto file = geom::parseMesh(staticMeshBytes({wall, fence, glow, glass}), geom::MeshKind::Static);
	CHECK(file.has_value());
	if (!file) return;
	const MeshInput mesh = staticMeshInput(*file, 0, 0);
	CHECK(mesh.indices.size() == 6 * 4 * 3); // the wall's six faces, two windings
	CHECK(mesh.positions.size() == 6 * 4);    // the corners once each
	Aabb box;
	for (const Vec3f& p : mesh.positions) box.grow(p);
	CHECK(box.min.x == 0 && box.min.y == 0 && box.min.z == 0);
	CHECK(box.max.x == 2 && box.max.y == 3 && box.max.z == 1);
	// Past the end, and a geometry it hasn't: the last LOD, and nothing.
	CHECK(staticMeshInput(*file, 0, 7).indices.size() == mesh.indices.size());
	CHECK(staticMeshInput(*file, 1, 0).indices.empty());
	// A bundled mesh by part (enhanced.rtaoDynamic): the wall's two boxes as
	// parts 0 and 1, the fence's (part 2) let through, so two; a static file
	// all in part 0.
	wall.boxMin.push_back({0, 3, 0});
	wall.boxMax.push_back({1, 4, 1});
	const auto bundled = geom::parseMesh(staticMeshBytes({wall, fence}, true), geom::MeshKind::Bundled);
	CHECK(bundled.has_value());
	if (bundled) {
		const std::vector<MeshInput> parts = partMeshInputs(*bundled, 0, 0, true);
		CHECK(parts.size() == 2);
		for (size_t p = 0; p < parts.size(); ++p) {
			CHECK(parts[p].indices.size() == 6 * 4 * 3);
			Aabb partBox;
			for (const Vec3f& v : parts[p].positions) partBox.grow(v);
			CHECK(partBox.min.y == (p == 0 ? 0.0f : 3.0f) && partBox.max.y == (p == 0 ? 3.0f : 4.0f));
		}
		CHECK(partMeshInputs(*bundled, 0, 0, false).size() == 1); // not split: all part 0
	}
	CHECK(partMeshInputs(*file, 0, 0, true).size() == 1); // no blend indices: part 0
	// A hit on the wall, none on the others.
	Scene::Builder b;
	b.addInstance(b.addMesh(mesh), Mat4 {});
	const Scene scene = b.build();
	float y = 0;
	CHECK(hitsAt(scene, 1, 0.5f, y) && std::fabs(y - 3) < 1e-4f);
	CHECK(!hitsAt(scene, 5.5f, 0.5f, y));
	CHECK(!hitsAt(scene, 8.5f, 0.5f, y));
	CHECK(!hitsAt(scene, 10.5f, 0.5f, y));
}

// A skinned mesh's triangles for enhanced.rtaoSkinned: each vertex's two
// bones (the blend indices' first two bytes) and the first's weight, the
// material's rig laid after the ones before it; a triangle on a bone past
// its rig is left out, as is a blended material's. A tree over it is built
// once, its palette the rigs end to end.
TEST(RayTracing_SkinnedMeshInputReadsBonesByRig)
{
	std::vector<uint8_t> bytes;
	const auto write = [&bytes](auto value) {
		const auto* data = reinterpret_cast<const uint8_t*>(&value);
		bytes.insert(bytes.end(), data, data + sizeof(value));
	};
	const auto u32 = [&](uint32_t value) { write(value); };
	const auto text = [&](const std::string& value) {
		u32(static_cast<uint32_t>(value.size()));
		bytes.insert(bytes.end(), value.begin(), value.end());
	};
	// Vertex: position, weight, blend indices (four bytes in a float's room).
	struct Vertex {
		float p[3];
		float weight;
		uint8_t bones[4];
	};
	std::vector<Vertex> vertices;
	std::vector<uint16_t> indices;
	// Material 0 (rig of 2): a quad on bones 1 and 0, weight 0.75.
	// Material 1 (rig of 3): a quad on bone 2 (weight 1), then a triangle on bone 5 (past its rig).
	// Material 2 (rig of 1, alpha_one): a glow, left out.
	const auto quad = [&](float x, uint8_t a, uint8_t b, float w) {
		const uint16_t base = static_cast<uint16_t>(vertices.size());
		for (int c = 0; c < 4; ++c) {
			vertices.push_back({{x + (c == 1 || c == 2 ? 1.0f : 0.0f), c >= 2 ? 1.0f : 0.0f, 0}, w, {a, b, 0, 0}});
		}
		for (uint16_t i : {0, 1, 2, 0, 2, 3}) indices.push_back(i);
		return base;
	};
	quad(0, 1, 0, 0.75f);
	const uint32_t second = static_cast<uint32_t>(vertices.size());
	quad(2, 2, 2, 1.0f);
	for (int c = 0; c < 3; ++c) {
		vertices.push_back({{4.0f + static_cast<float>(c), 0, 0}, 1.0f, {5, 0, 0, 0}});
	}
	for (uint16_t i : {4, 5, 6}) indices.push_back(i);
	const uint32_t third = static_cast<uint32_t>(vertices.size());
	quad(8, 0, 0, 1.0f);
	u32(0); u32(10); u32(0); u32(0); u32(0); write(uint8_t {0});
	u32(1); // geometries
	u32(1); // LODs
	u32(4); // vertex elements
	const auto element = [&](uint16_t stream, uint16_t offset, uint16_t type, uint16_t usage) {
		write(stream); write(offset); write(type); write(usage);
	};
	element(0, 0, 2, 0);  // position, Float3
	element(0, 12, 0, 1); // blend weight, Float1
	element(0, 16, 4, 2); // blend indices, D3DColor
	element(255, 0, 17, 0);
	u32(4);
	u32(static_cast<uint32_t>(sizeof(Vertex)));
	u32(static_cast<uint32_t>(vertices.size()));
	for (const Vertex& v : vertices) write(v);
	u32(static_cast<uint32_t>(indices.size()));
	for (uint16_t i : indices) write(i);
	for (float f : {-10.0f, -10.0f, -10.0f, 10.0f, 10.0f, 10.0f}) write(f);
	const uint32_t rigSizes[3] = {2, 3, 1};
	u32(3);
	for (uint32_t size : rigSizes) {
		u32(size);
		for (uint32_t b = 0; b < size; ++b) {
			write(static_cast<int32_t>(b));
			for (int i = 0; i < 16; ++i) write(i % 5 == 0 ? 1.0f : 0.0f);
		}
	}
	struct Range {
		uint32_t vertexStart, indexStart, indexCount, vertexCount;
		const char* technique;
	};
	const Range ranges[3] = {{0, 0, 6, 4, "Base"}, {second, 6, 9, 7, "Base"}, {third, 15, 6, 4, "Alpha_One"}};
	u32(3);
	for (const Range& r : ranges) {
		text("SkinnedMesh.fx");
		text(r.technique);
		u32(0); // maps
		u32(r.vertexStart); u32(r.indexStart); u32(r.indexCount); u32(r.vertexCount);
		u32(0); u32(0);
	}
	std::string error;
	const auto file = geom::parseMesh(bytes, geom::MeshKind::Skinned, &error);
	if (!file) std::fprintf(stderr, "  parse: %s\n", error.c_str());
	CHECK(file.has_value());
	if (!file) return;
	const SkinnedInput mesh = skinnedMeshInput(*file, 0, 0);
	CHECK(mesh.indices.size() == 12); // the two quads; the stray triangle and the glow left out
	CHECK(mesh.vertices.size() == 8);
	if (mesh.vertices.size() == 8) {
		CHECK(mesh.vertices[0].bones[0] == 1 && mesh.vertices[0].bones[1] == 0);
		CHECK(std::fabs(mesh.vertices[0].weight - 0.75f) < 1e-6f);
		CHECK(mesh.vertices[4].bones[0] == 4 && mesh.vertices[4].bones[1] == 4); // rig 1's bone 2, after rig 0's two
		CHECK(mesh.vertices[4].weight == 1.0f);
		CHECK(mesh.vertices[4].position.x == 2.0f);
	}
	const auto topology = buildDeformTopology(mesh);
	CHECK(!topology->empty());
	CHECK(topology->paletteSize == 5);
	CHECK(topology->leafTriangles.size() == 4);
}

TEST(RayTracing_GridChunksCoverTheHeightmap)
{
	CHECK(gridStep(1025, 1025, 1024) == 1);
	CHECK(gridStep(2049, 2049, 1024) == 2);
	CHECK(gridStep(513, 257, 100) == 6);
	// 6 x 5 samples, heights x + 10 y, 2 m cells; chunks of 2 x 2 cells.
	const auto at = [](int x, int y) {
		return Vec3f {2.0f * static_cast<float>(x), static_cast<float>(x + 10 * y), 2.0f * static_cast<float>(y)};
	};
	const std::vector<MeshInput> chunks = gridChunks(6, 5, at, 1, 2);
	CHECK(chunks.size() == 3 * 2);
	size_t triangles = 0;
	for (const MeshInput& c : chunks) triangles += c.indices.size() / 3;
	CHECK(triangles == 5 * 4 * 2);
	Scene::Builder b;
	for (const MeshInput& c : chunks) b.addInstance(b.addMesh(c), Mat4 {});
	const Scene scene = b.build();
	// A plane: every point at x / 2 + 5 z.
	for (float x : {0.3f, 3.9f, 7.1f, 9.7f}) {
		for (float z : {0.2f, 2.5f, 5.0f, 7.8f}) {
			float y = 0;
			CHECK(hitsAt(scene, x, z, y) && std::fabs(y - (x / 2 + 5 * z)) < 1e-3f);
		}
	}
	// The split is Heightmap::heightAndNormal's: one raised corner (x + 1, y).
	const auto bump = [](int x, int y) {
		return Vec3f {static_cast<float>(x), x == 1 && y == 0 ? 1.0f : 0.0f, static_cast<float>(y)};
	};
	Scene::Builder c;
	for (const MeshInput& m : gridChunks(2, 2, bump, 1, 4)) c.addInstance(c.addMesh(m), Mat4 {});
	const Scene cell = c.build();
	float y = 0;
	CHECK(hitsAt(cell, 0.75f, 0.75f, y) && std::fabs(y - 0.25f) < 1e-4f); // h11 + (1 - fz)(h10 - h11)
	CHECK(hitsAt(cell, 0.25f, 0.25f, y) && std::fabs(y - 0.25f) < 1e-4f); // h00 + fx (h10 - h00)
	// Every other sample, and the last row and column kept.
	const std::vector<MeshInput> coarse = gridChunks(6, 5, at, 2, 8);
	CHECK(coarse.size() == 1);
	if (!coarse.empty()) {
		Aabb box;
		for (const Vec3f& p : coarse[0].positions) box.grow(p);
		CHECK(box.max.x == 10 && box.max.z == 8);
		CHECK(coarse[0].indices.size() / 3 == 3 * 2 * 2); // columns 0 2 4 5, rows 0 2 4
	}
	CHECK(gridChunks(1, 5, at, 1, 2).empty());
}

// The terrain as a heightfield, crossed cell by cell, finds what the same
// grid as triangles does: random rays, and AO-like short ones off the ground.
TEST(RayTracing_HeightfieldMatchesTheTerrainMesh)
{
	const auto at = [](int x, int y) {
		const float fx = static_cast<float>(x), fy = static_cast<float>(y);
		const uint32_t h = static_cast<uint32_t>(x * 73856093) ^ static_cast<uint32_t>(y * 19349663);
		return Vec3f {-20.0f + 2.0f * fx, 3.0f * std::sin(fx * 0.3f) * std::cos(fy * 0.4f) + static_cast<float>(h % 100) * 0.004f,
			-15.0f + 2.0f * fy};
	};
	constexpr int kW = 33, kH = 29;
	Scene::Builder mesh;
	for (const MeshInput& c : gridChunks(kW, kH, at, 1, 8)) mesh.addInstance(mesh.addMesh(c), Mat4 {});
	const Scene triangles = mesh.build();
	const Heightfield field = gridHeightfield(kW, kH, at, 1);
	CHECK(field.width == kW && field.height == kH && field.cellX == 2.0f && field.cellZ == 2.0f);
	CHECK(field.originX == -20.0f && field.originZ == -15.0f);
	CHECK(field.minHeight < -2.5f && field.maxHeight > 2.5f);
	uint64_t state = 12345;
	const auto next = [&] {
		state = state * 6364136223846793005ull + 1442695040888963407ull;
		return static_cast<float>(static_cast<uint32_t>(state >> 40)) / 16777216.0f;
	};
	int mismatches = 0, hits = 0, rays = 0;
	TraceStats stats;
	for (int i = 0; i < 6000; ++i) {
		Ray ray;
		if (i % 2 == 0) {
			ray.origin = {-30 + 80 * next(), -5 + 15 * next(), -25 + 70 * next()};
			ray.tMax = 0.5f + 80 * next();
		} else {
			// Just above the ground, a short ray (as RTAO's).
			const float gx = 1 + 30 * next(), gz = 1 + 26 * next();
			float y = 0;
			const float px = -20 + 2 * gx, pz = -15 + 2 * gz;
			if (!hitsAt(triangles, px, pz, y)) continue;
			ray.origin = {px, y + 0.02f, pz};
			ray.tMax = 1.5f;
		}
		Vec3f d {next() * 2 - 1, next() * 2 - 1, next() * 2 - 1};
		if (i % 7 == 0) d = {next() - 0.5f, -1, next() - 0.5f}; // steep
		if (i % 11 == 0) d = {next() * 2 - 1, 0, next() * 2 - 1}; // level
		const float l = std::sqrt(dot(d, d));
		if (l < 1e-3f) continue;
		ray.direction = d * (1 / l);
		++rays;
		Hit hit;
		const bool want = triangles.intersect(ray, hit, false);
		float t = 0;
		const bool got = intersectHeightfield(field, ray.origin, ray.direction, ray.tMin, ray.tMax, t, &stats);
		hits += want ? 1 : 0;
		if (want != got || (want && std::fabs(t - hit.t) > 1e-3f * std::max(1.0f, hit.t))) {
			++mismatches;
		}
	}
	std::printf("  %d rays, %d hits, %d differ; %.1f triangle tests a ray\n", rays, hits, mismatches,
		static_cast<double>(stats.triangles) / std::max(rays, 1));
	CHECK(hits > 1500);
	CHECK(mismatches <= rays / 1000); // a ray through a shared edge or corner
	// Every other sample.
	const Heightfield coarse = gridHeightfield(kW, kH, at, 2);
	CHECK(coarse.width == 17 && coarse.height == 15 && coarse.cellX == 4.0f);
	CHECK(coarse.at(3, 2) == at(6, 4).y);
	// In a scene: alone it is a scene, and it counts in its size.
	Scene::Builder b;
	b.setTerrain(field);
	const Scene ground = b.build();
	CHECK(!ground.empty() && ground.tlasNodes == 0 && ground.bytes() == field.bytes());
	CHECK(gridHeightfield(1, 5, at, 1).empty());
}

#ifdef BF2142_RENDER_TESTS
TEST(RayTracing_LevelRendererRtao)
{
	if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
		SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
		if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
			std::fprintf(stderr, "  no video: %s\n", SDL_GetError());
			test::skipped() = true;
			return;
		}
	}
	{
		std::string error;
		auto gpu = GpuContext::create(nullptr, error);
		if (!gpu) {
			std::fprintf(stderr, "  no GPU device: %s\n", error.c_str());
			test::skipped() = true;
			SDL_QuitSubSystem(SDL_INIT_VIDEO);
			return;
		}
		// A yard: a floor, a wall with a pillar before it, and a low beam
		// across the floor; one mesh each, two placed twice.
		io::FileManager files;
		world::ObjectTemplateManager templates;
		world::ObjectManager objects;
		geom::GeometryTemplateManager geometries;
		const auto addMesh = [&](const char* name, const TestMaterial& m) {
			geom::GeometryTemplate* g = geometries.create("StaticMesh", name, "test/");
			CHECK(g);
			if (!g) return;
			files.addMemoryFile(g->path, staticMeshBytes({m}));
			world::ObjectTemplate* t = templates.create("SimpleObject", name);
			t->setGeometry(name);
		};
		TestMaterial floor, wall, pillar, beam;
		floor.boxMin = {{-15, -0.2f, -15}};
		floor.boxMax = {{15, 0, 15}};
		wall.boxMin = {{-6, 0, 0}};
		wall.boxMax = {{6, 4, 0.5f}};
		pillar.boxMin = {{-0.4f, 0, -0.4f}};
		pillar.boxMax = {{0.4f, 3, 0.4f}};
		beam.boxMin = {{-0.15f, 0.25f, -3}};
		beam.boxMax = {{0.15f, 0.55f, 3}};
		addMesh("rt_floor", floor);
		addMesh("rt_wall", wall);
		addMesh("rt_pillar", pillar);
		addMesh("rt_beam", beam);
		objects.create(templates.find("rt_floor"), {0, 0, 0});
		objects.create(templates.find("rt_wall"), {0, 0, 4});
		objects.create(templates.find("rt_pillar"), {-2, 0, 2.5f});
		objects.create(templates.find("rt_pillar"), {2.5f, 0, 3});
		objects.create(templates.find("rt_beam"), {1, 0, 0});
		// A moving thing (enhanced.rtaoDynamic): a bundled mesh of two parts,
		// a body and a turret on it.
		TestMaterial crate;
		crate.boxMin = {{-0.7f, 0, -0.7f}, {-0.3f, 0.8f, -0.3f}};
		crate.boxMax = {{0.7f, 0.8f, 0.7f}, {0.3f, 1.3f, 0.3f}};
		{
			geom::GeometryTemplate* g = geometries.create("BundledMesh", "rt_crate", "test/");
			CHECK(g);
			if (g) files.addMemoryFile(g->path, staticMeshBytes({crate}, true));
			templates.create("SimpleObject", "rt_crate")->setGeometry("rt_crate");
		}
		world::Object* mover = objects.create(templates.find("rt_crate"), {-3, 0, 0.5f});
		terrain::HeightmapCluster heightmaps;
		scene::LightSettings lights;
		lights.fogStartEndAndBase = {1000, 2000, 1, 0};
		lights.sunColor = {0.2f, 0.2f, 0.2f};
		lights.skyColor = {0.8f, 0.8f, 0.8f};
		lights.ambientColor = {0.6f, 0.6f, 0.6f};
		scene::SkySettings sky;
		scene::WaterSettings water;
		scene::RendererSettings settings;
		settings.drawSkyDome = settings.drawTerrain = false;
		scene::EnhancedSettings enhanced;
		enhanced.enabled = true;
		enhanced.taa = false;
		// enhanced.rtao alone brings the preset; the steps below switch each
		// setting from the plain one (full size, camera history, static scene).
		CHECK(enhanced.rtaoResolutionScale == 0.5f);
		CHECK(enhanced.rtaoHistory == 1 && enhanced.rtaoMotion == 1 && enhanced.rtaoGhost == 1);
		CHECK(enhanced.rtaoDynamic == 1 && enhanced.rtaoSkinned == 1 && enhanced.rtaoSkinnedLod == 1);
		CHECK(enhanced.rtaoCull == 1 && enhanced.rtaoRays == 1 && enhanced.rtaoBma == 0);
		enhanced.rtaoResolutionScale = 1.0f;
		enhanced.rtaoHistory = enhanced.rtaoMotion = enhanced.rtaoGhost = 0;
		enhanced.rtaoDynamic = enhanced.rtaoSkinned = enhanced.rtaoSkinnedLod = enhanced.rtaoCull = 0;
		enhanced.csm = false;
		LevelSources sources {files, templates, objects, geometries, heightmaps, nullptr, lights, sky, water, "", ""};
		sources.renderer = &settings;
		sources.enhanced = &enhanced;
		bool commander = false; // the commander's overhead view: no prepass, so no AO
		sources.overheadView = [&](OverheadView&) { return commander; };
		LevelRenderer renderer(*gpu);
		renderer.build(sources);
		Camera camera;
		camera.position = {0.5f, 2.2f, -4.5f};
		camera.pitch = -0.32f;
		constexpr uint32_t kWidth = 320, kHeight = 180;
		auto target = gpu->createOffscreenTarget(kWidth, kHeight);
		const auto frame = [&] {
			renderer.syncObjects();
			auto* commands = SDL_AcquireGPUCommandBuffer(gpu->device());
			renderer.draw(commands, target.color, target, camera, lights);
			CHECK(SDL_SubmitGPUCommandBuffer(commands));
			std::vector<uint8_t> pixels;
			CHECK(gpu->readPixels(target, pixels));
			return pixels;
		};
		// Two frames each: the first after a switch builds what it needs.
		const auto settled = [&] {
			frame();
			return frame();
		};
		// RTAO's rays turn every frame, its history gathering them: as many
		// frames as it averages.
		const auto converged = [&] {
			std::vector<uint8_t> last;
			for (uint32_t i = 0; i <= rt::kRtaoHistoryFrames; ++i) last = frame();
			return last;
		};
		const auto luma = [](const std::vector<uint8_t>& p, size_t i) {
			return (int(p[i]) * 3 + int(p[i + 1]) * 6 + int(p[i + 2])) / 10;
		};
		struct Diff {
			size_t darker = 0, brighter = 0, differ = 0;
			double meanDrop = 0;
		};
		const auto compare = [&](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
			Diff d;
			if (a.size() != b.size()) {
				d.differ = size_t(-1);
				return d;
			}
			for (size_t i = 0; i + 3 < a.size(); i += 4) {
				const int la = luma(a, i), lb = luma(b, i);
				d.darker += lb < la - 2 ? 1 : 0;
				d.brighter += lb > la + 2 ? 1 : 0;
				d.differ += a[i] != b[i] || a[i + 1] != b[i + 1] || a[i + 2] != b[i + 2] ? 1 : 0;
				d.meanDrop += la - lb;
			}
			d.meanDrop /= static_cast<double>(a.size() / 4);
			return d;
		};
		const char* pngDir = std::getenv("BF2142_RT_PNG_DIR");
		const auto save = [&](const char* name, const std::vector<uint8_t>& pixels) {
			if (pngDir) CHECK(writePng(std::string(pngDir) + "/level-" + name + ".png", kWidth, kHeight, pixels));
		};

		enhanced.ssao = false;
		const auto noAo = settled();
		CHECK(renderer.rtaoBytes() == 0);
		enhanced.ssao = true;
		const auto gtao = settled();
		CHECK(renderer.rtaoBytes() == 0); // nothing built for GTAO
		// enhanced.gtaoResolutionScale 0.5 (the default, as above): GTAO and its
		// blur on the half grid, upsampled; at 1 the full-size pass. Both
		// darken the same places by about as much, and neither brightens.
		CHECK(enhanced.gtaoResolutionScale == 0.5f);
		enhanced.gtaoResolutionScale = 1.0f;
		const auto gtaoFull = settled();
		enhanced.gtaoResolutionScale = 0.5f;
		const Diff halfAo = compare(noAo, gtao), fullAo = compare(noAo, gtaoFull), halfVsFull = compare(gtaoFull, gtao);
		std::fprintf(stderr,
			"  gtao vs no AO: half darkens %zu px (mean %.2f), full %zu (%.2f); half vs full: %zu px differ by more than 2\n",
			halfAo.darker, halfAo.meanDrop, fullAo.darker, fullAo.meanDrop, halfVsFull.darker + halfVsFull.brighter);
		CHECK(halfVsFull.differ > 0); // the half path ran
		CHECK(fullAo.darker > 0 && halfAo.brighter == 0 && fullAo.brighter == 0);
		CHECK(halfAo.darker * 4 >= fullAo.darker * 3 && halfAo.darker * 3 <= fullAo.darker * 4);
		CHECK(halfAo.meanDrop * 4 >= fullAo.meanDrop * 3 && halfAo.meanDrop * 3 <= fullAo.meanDrop * 4);
		enhanced.rtao = true;
		const auto rtaoFirst = settled(); // one ray a pixel, two frames gathered
		const auto rtao = converged();
		// Stable once gathered: the next frame's own ray moves few pixels.
		const Diff still = compare(rtao, frame()), early = compare(rtaoFirst, frame());
		const uint64_t bytes = renderer.rtaoBytes();
		std::fprintf(stderr, "  rtao: %llu bytes on the GPU; frame to frame %zu px change by more than 2 (%zu at the start)\n",
			static_cast<unsigned long long>(bytes), still.darker + still.brighter, early.darker + early.brighter);
		CHECK(bytes > 0);
		CHECK(still.darker + still.brighter <= kWidth * kHeight / 1000);
		// The commander's view draws no AO but keeps the scene for coming back.
		commander = true;
		settled();
		CHECK(renderer.rtaoBytes() == bytes);
		commander = false;
		// Gathered again (other directions: the noise's rest moves a few pixels).
		const Diff resumed = compare(rtao, converged());
		std::fprintf(stderr, "  after the commander's view: %zu px differ by more than 2\n", resumed.darker + resumed.brighter);
		CHECK(resumed.darker + resumed.brighter <= kWidth * kHeight / 100);
		enhanced.rtaoBma = 1;
		const auto bmaExact = converged();
		CHECK(renderer.rtaoBytes() > bytes); // BMA's buffers
		enhanced.rtaoBma = 0;
		enhanced.rtaoRays = 4;
		const auto rtao4 = converged();
		CHECK(renderer.rtaoBytes() == bytes); // BMA's buffers released
		enhanced.rtaoRays = 1;
		// enhanced.rtaoResolutionScale 0.5: traced at half size, upsampled;
		// its targets go again at 1.
		enhanced.rtaoResolutionScale = 0.5f;
		const auto rtaoHalf = converged();
		CHECK(renderer.rtaoBytes() != bytes); // the half targets (and the denoiser's, a quarter the size)
		const Diff halfStill = compare(rtaoHalf, frame());
		enhanced.rtaoResolutionScale = 1.0f;
		settled();
		CHECK(renderer.rtaoBytes() == bytes);
		// enhanced.rtaoHistory 1: the adaptive history, the same AO, as still,
		// and nothing more on the GPU.
		enhanced.rtaoHistory = 1;
		const auto adaptive = converged();
		const Diff adaptiveStill = compare(adaptive, frame());
		const Diff adaptiveVsOld = compare(rtao, adaptive);
		CHECK(renderer.rtaoBytes() == bytes);
		// enhanced.rtaoMotion 1 (TAA is off): the motion vectors drawn for RTAO
		// alone; a still view, so the same AO, and nothing more on the GPU.
		CHECK(!renderer.rtaoByMotion());
		enhanced.rtaoMotion = 1;
		const auto byMotion = converged();
		CHECK(renderer.rtaoByMotion());
		const Diff motionStill = compare(byMotion, frame());
		const Diff motionVsAdaptive = compare(adaptive, byMotion);
		CHECK(renderer.rtaoBytes() == bytes);
		enhanced.rtaoMotion = 0;
		settled();
		CHECK(!renderer.rtaoByMotion());
		// enhanced.rtaoDynamic 1: the crate occludes too, where it is now.
		// Its geometry is read on the first frame and in the scene once none
		// has come for a while (kRtSettle frames); then each frame refits its
		// two parts' tree, uploading only that.
		CHECK(!renderer.rtaoDynamic().on);
		// Gathered long enough for the history to forget what came before
		// (four of its lengths): the far floor's settles slowly.
		const auto lasting = [&] {
			std::vector<uint8_t> last;
			for (uint32_t i = 0; i < 4 * (rt::kRtaoHistoryFrames + 1); ++i) last = frame();
			return last;
		};
		const auto staticLeft = lasting(); // the crate drawn, but not occluding
		// Darker by more than 2 in the left and right halves.
		const auto darkerLeftRight = [&](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, size_t& left,
										 size_t& right) {
			left = right = 0;
			for (size_t i = 0; i + 3 < a.size(); i += 4) {
				const size_t x = (i / 4) % kWidth;
				if (luma(b, i) < luma(a, i) - 2) (x < kWidth / 2 ? left : right) += 1;
			}
		};
		enhanced.rtaoDynamic = 1;
		frame();
		CHECK(renderer.rtaoDynamic().on);
		CHECK(renderer.rtaoDynamic().geometries == 1);
		CHECK(renderer.rtaoDynamic().leftOut == 1); // read, not in the scene yet
		for (int i = 0; i < 40; ++i) frame();
		const LevelRenderer::RtaoDynamicStats moving = renderer.rtaoDynamic();
		CHECK(moving.placed == 2); // body and turret
		CHECK(moving.leftOut == 0);
		CHECK(moving.uploadBytes >= 2 * 64 + 32 && moving.uploadBytes <= 2 * 64 + 3 * 32); // two instances, their tree
		const uint64_t dynamicBytes = renderer.rtaoBytes();
		CHECK(dynamicBytes > bytes && dynamicBytes < bytes + (1u << 20)); // the room (512 KB) and the crate's BLASes
		const auto atLeft = lasting();
		CHECK(!renderer.rtaoDynamic().rebuilt); // still: refitted
		// Driven across to the right in small steps, turning: refitted, never rebuilt.
		int rebuilds = 0;
		for (int i = 1; i <= 20; ++i) {
			mover->setPosition({-3 + 0.35f * static_cast<float>(i), 0, 0.5f});
			mover->setRotation({static_cast<float>(i) * 0.05f, 0, 0});
			frame();
			rebuilds += renderer.rtaoDynamic().rebuilt ? 1 : 0;
		}
		// The floor it uncovered keeps its old AO a while (the history's,
		// static or moving: the ghosting a later stage takes on); counted
		// after one history's frames, then long enough to fade.
		const auto ghostRight = converged();
		const auto atRight = lasting();
		// Hidden (destroyed): it leaves the tree.
		mover->setHidden(true);
		const auto hiddenMoving = lasting();
		CHECK(renderer.rtaoDynamic().placed == 0);
		// Against the static scene with the crate where it is: off again (its
		// room, BLASes and the geometry read for them go).
		enhanced.rtaoDynamic = 0;
		const auto hiddenStatic = lasting();
		CHECK(!renderer.rtaoDynamic().on);
		CHECK(renderer.rtaoBytes() == bytes);
		mover->setHidden(false);
		const auto staticRight = lasting();
		size_t leftL, leftR, rightL, rightR, ghostL, ghostR;
		darkerLeftRight(staticLeft, atLeft, leftL, leftR);
		darkerLeftRight(staticRight, atRight, rightL, rightR);
		darkerLeftRight(staticRight, ghostRight, ghostL, ghostR);
		const Diff leftBrighter = compare(staticLeft, atLeft), rightBrighter = compare(staticRight, atRight);
		const Diff gone = compare(hiddenStatic, hiddenMoving);
		std::fprintf(stderr,
			"  moving crate: %u parts, %.3f ms CPU, %u bytes a frame, %d rebuilds driving; darker than static-only at the "
			"left %zu | %zu px, at the right %zu | %zu (%zu | %zu after %u frames); brighter %zu, %zu; hidden: %zu px differ\n",
			moving.placed, moving.cpuMs, moving.uploadBytes, rebuilds, leftL, leftR, rightL, rightR, ghostL, ghostR,
			rt::kRtaoHistoryFrames + 1, leftBrighter.brighter, rightBrighter.brighter, gone.darker + gone.brighter);
		CHECK(rebuilds == 0);
		CHECK(leftL > 100 && leftL > 4 * leftR);   // its occlusion on the floor where it stood
		CHECK(rightR > 100 && rightR > 4 * rightL); // and where it went, none left behind
		CHECK(leftBrighter.brighter + rightBrighter.brighter < kWidth * kHeight / 500);
		CHECK(gone.darker + gone.brighter <= kWidth * kHeight / 100);
		// Back on (its geometry read again, as the first time), occluding a
		// while, then off: the history starts over, so the static AO is back
		// within one history's frames rather than fading out over four.
		enhanced.rtaoDynamic = 1;
		for (int i = 0; i < 40 && renderer.rtaoDynamic().placed < 2; ++i) frame();
		CHECK(renderer.rtaoDynamic().placed == 2 && renderer.rtaoDynamic().leftOut == 0);
		lasting();
		enhanced.rtaoDynamic = 0;
		const Diff offAgain = compare(staticRight, converged());
		std::fprintf(stderr, "  switched off while occluding: %zu px differ from static after %u frames\n",
			offAgain.darker + offAgain.brighter, rt::kRtaoHistoryFrames + 1);
		mover->setPosition({-3, 0, 0.5f});
		mover->setRotation({0, 0, 0});
		CHECK(offAgain.darker + offAgain.brighter <= kWidth * kHeight / 100);
		std::fprintf(stderr, "  by motion against by camera: %zu px differ by more than 2; %zu change frame to frame\n",
			motionVsAdaptive.darker + motionVsAdaptive.brighter, motionStill.darker + motionStill.brighter);
		CHECK(motionVsAdaptive.darker + motionVsAdaptive.brighter <= kWidth * kHeight / 100);
		CHECK(motionStill.darker + motionStill.brighter <= kWidth * kHeight / 1000);
		enhanced.rtaoHistory = 0;
		std::fprintf(stderr, "  adaptive history against the old: %zu px differ by more than 2; %zu change frame to frame\n",
			adaptiveVsOld.darker + adaptiveVsOld.brighter, adaptiveStill.darker + adaptiveStill.brighter);
		CHECK(adaptiveVsOld.darker + adaptiveVsOld.brighter <= kWidth * kHeight / 100);
		CHECK(adaptiveStill.darker + adaptiveStill.brighter <= kWidth * kHeight / 1000);
		enhanced.rtao = false;
		const auto gtaoAgain = settled();
		CHECK(renderer.rtaoBytes() == 0); // released

		const Diff g = compare(noAo, gtao), r = compare(noAo, rtao), r4 = compare(noAo, rtao4);
		const Diff exact = compare(rtao, bmaExact), back = compare(gtao, gtaoAgain);
		const Diff methods = compare(gtao, rtao), halved = compare(rtao, rtaoHalf);
		std::fprintf(stderr, "  half size against full: %zu px darker, %zu brighter by more than 2 (mean %.2f); %zu change frame to frame\n",
			halved.darker, halved.brighter, halved.meanDrop, halfStill.darker + halfStill.brighter);
		CHECK(halved.darker + halved.brighter <= kWidth * kHeight / 6); // edges, at 160 x 90
		CHECK(std::fabs(halved.meanDrop) < 1.0);
		CHECK(halfStill.darker + halfStill.brighter <= kWidth * kHeight / 500);
		std::fprintf(stderr,
			"  vs no AO: GTAO darkens %zu px (mean %.2f), RTAO %zu (%.2f), RTAO x4 %zu (%.2f); brighter %zu / %zu\n"
			"  RTAO vs GTAO: %zu px differ; BMA exact vs RTAO: %zu by more than 2; GTAO again: %zu\n",
			g.darker, g.meanDrop, r.darker, r.meanDrop, r4.darker, r4.meanDrop, r.brighter, r4.brighter, methods.differ,
			exact.darker + exact.brighter, back.differ);
		CHECK(g.darker > 500);   // GTAO works on this level
		CHECK(r.darker > 500);   // and RTAO does
		CHECK(r4.darker > 500);
		CHECK(r.brighter == 0);  // AO only takes light away
		CHECK(r4.brighter == 0);
		CHECK(methods.differ > 500); // RTAO, not GTAO, drew it
		CHECK(exact.darker + exact.brighter <= kWidth * kHeight / 100); // BMA's exact mode: the same AO, gathered again
		CHECK(compare(gtaoAgain, rtao).differ > 500); // GTAO again
		CHECK(std::fabs(back.meanDrop) < 0.1 * std::fabs(g.meanDrop) + 0.05);
		// With TAA, the enhanced mode's default: the jitter moves the samples,
		// which the history reprojects. RTAO with the rest at their defaults,
		// as enhanced.rtao alone turns it on in the game.
		{
			const scene::EnhancedSettings preset;
			enhanced.rtaoResolutionScale = preset.rtaoResolutionScale;
			enhanced.rtaoHistory = preset.rtaoHistory;
			enhanced.rtaoMotion = preset.rtaoMotion;
			enhanced.rtaoGhost = preset.rtaoGhost;
			enhanced.rtaoDynamic = preset.rtaoDynamic;
			enhanced.rtaoSkinned = preset.rtaoSkinned;
			enhanced.rtaoSkinnedLod = preset.rtaoSkinnedLod;
			enhanced.rtaoCull = preset.rtaoCull;
		}
		enhanced.taa = true;
		const auto gathered = [&] {
			std::vector<uint8_t> last;
			for (int i = 0; i < 16; ++i) last = frame();
			return last;
		};
		enhanced.ssao = false;
		const auto noAoTaa = gathered();
		enhanced.ssao = true;
		const auto gtaoTaa = gathered();
		enhanced.rtao = true;
		const auto rtaoTaa = gathered();
		CHECK(renderer.rtaoDynamic().on);
		CHECK(renderer.rtaoByMotion());
		enhanced.rtao = false;
		const Diff gt = compare(noAoTaa, gtaoTaa), rt = compare(noAoTaa, rtaoTaa);
		std::fprintf(stderr, "  with TAA vs no AO: GTAO darkens %zu px (mean %.2f), RTAO %zu (%.2f), brighter %zu\n",
			gt.darker, gt.meanDrop, rt.darker, rt.meanDrop, rt.brighter);
		CHECK(rt.darker > 500);
		CHECK(rt.brighter < kWidth * kHeight / 200); // the jitter's edges
		save("noao-taa", noAoTaa);
		save("gtao-taa", gtaoTaa);
		save("rtao-taa", rtaoTaa);
		save("noao", noAo);
		save("gtao", gtao);
		save("rtao", rtao);
		save("rtao-first", rtaoFirst);
		save("rtao-4rays", rtao4);
		gpu->releaseTarget(target);
	}
	SDL_QuitSubSystem(SDL_INIT_VIDEO);
}
#endif
