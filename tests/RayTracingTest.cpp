// The enhanced mode's ray tracing (Render/Enhanced/RayTracing): the BVH
// builder's invariants, closest and any hit against brute force over
// random instanced scenes, the start/skip partition BMA relies on, BMA's
// exact mode matching plain traversal ray for ray, its mapping, the RTAO
// reference and the image metrics. No GPU and no game files.
#include "Render/Enhanced/RayTracing/RtAo.h"
#include "Render/Enhanced/RayTracing/RtBma.h"
#include "Render/Enhanced/RayTracing/RtScene.h"
#include "Render/Enhanced/RayTracing/RtTestScenes.h"
#include "TestMain.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

using namespace dice::hfe::render;
using namespace dice::hfe::render::rt;

namespace {

struct Rng {
	uint64_t state;
	float next()
	{
		state = state * 6364136223846793005ull + 1442695040888963407ull;
		return static_cast<float>(static_cast<uint32_t>(state >> 40)) / 16777216.0f;
	}
	float range(float a, float b) { return a + (b - a) * next(); }
	Vec3f unit()
	{
		for (;;) {
			const Vec3f v {range(-1, 1), range(-1, 1), range(-1, 1)};
			const float l = dot(v, v);
			if (l > 1e-3f && l <= 1) {
				return v * (1 / std::sqrt(l));
			}
		}
	}
};

Triangle makeTriangle(const Vec3f& a, const Vec3f& b, const Vec3f& c)
{
	const Vec3f e1 = b - a, e2 = c - a;
	return {{a.x, a.y, a.z, 0}, {e1.x, e1.y, e1.z, 0}, {e2.x, e2.y, e2.z, 0}};
}

Vec3f placePoint(const Mat4& m, const Vec3f& p)
{
	return {p.x * m.at(0, 0) + p.y * m.at(1, 0) + p.z * m.at(2, 0) + m.at(3, 0),
		p.x * m.at(0, 1) + p.y * m.at(1, 1) + p.z * m.at(2, 1) + m.at(3, 1),
		p.x * m.at(0, 2) + p.y * m.at(1, 2) + p.z * m.at(2, 2) + m.at(3, 2)};
}

// A random scene kept in the open for brute force: meshes, placements.
struct Reference {
	std::vector<MeshInput> meshes;
	std::vector<std::pair<uint32_t, Mat4>> placed;
	std::vector<Triangle> world; // every placed triangle in world space
	Scene scene;
};

MeshInput randomSoup(Rng& rng, int count, float size)
{
	MeshInput m;
	for (int i = 0; i < count; ++i) {
		const Vec3f c {rng.range(-size, size), rng.range(-size, size), rng.range(-size, size)};
		const float s = rng.range(0.05f, 0.6f) * size;
		for (int k = 0; k < 3; ++k) {
			m.positions.push_back(c + rng.unit() * s);
			m.indices.push_back(static_cast<uint32_t>(m.positions.size() - 1));
		}
	}
	return m;
}

Reference randomScene(uint64_t seed, int meshes, int instances)
{
	Rng rng {seed};
	Reference r;
	Scene::Builder b;
	for (int i = 0; i < meshes; ++i) {
		MeshInput m = i % 3 == 0 ? boxMesh({-1, -1, -1}, {1, 1, 1}, 1 + i % 4) : i % 3 == 1 ? sphereMesh(1, 6, 10) : randomSoup(rng, 40 + i * 7, 1.0f);
		r.meshes.push_back(m);
		b.addMesh(m);
	}
	for (int i = 0; i < instances; ++i) {
		const uint32_t mesh = static_cast<uint32_t>(rng.next() * static_cast<float>(meshes)) % static_cast<uint32_t>(meshes);
		Mat4 scale;
		scale.at(0, 0) = rng.range(0.3f, 3.0f);
		scale.at(1, 1) = rng.range(0.3f, 3.0f);
		scale.at(2, 2) = rng.range(0.3f, 3.0f);
		const Mat4 world = scale * Mat4::yawPitchRoll(rng.range(0, 360), rng.range(-90, 90), rng.range(0, 360)) *
			Mat4::translation({rng.range(-40, 40), rng.range(-10, 10), rng.range(-40, 40)});
		r.placed.push_back({mesh, world});
		b.addInstance(mesh, world);
		const MeshInput& m = r.meshes[mesh];
		for (size_t k = 0; k + 2 < m.indices.size(); k += 3) {
			r.world.push_back(makeTriangle(placePoint(world, m.positions[m.indices[k]]), placePoint(world, m.positions[m.indices[k + 1]]),
				placePoint(world, m.positions[m.indices[k + 2]])));
		}
	}
	r.scene = b.build();
	return r;
}

// The nearest hit over every world triangle (or any, with anyHit).
bool bruteForce(const Reference& r, const Ray& ray, bool anyHit, float& nearest)
{
	nearest = ray.tMax;
	bool found = false;
	for (const Triangle& tri : r.world) {
		float t, u, v;
		if (intersectTriangle(tri, ray.origin, ray.direction, ray.tMin, nearest, t, u, v)) {
			nearest = t;
			found = true;
			if (anyHit) {
				return true;
			}
		}
	}
	return found;
}

Ray randomRay(Rng& rng, float length)
{
	Ray ray;
	ray.origin = {rng.range(-50, 50), rng.range(-15, 15), rng.range(-50, 50)};
	if (rng.next() < 0.5f) {
		// Aimed into the scene's middle, so most rays hit.
		const Vec3f target {rng.range(-30, 30), rng.range(-8, 8), rng.range(-30, 30)};
		ray.direction = normalize(target - ray.origin) * rng.range(0.5f, 2.0f); // not unit: t in its units
	} else {
		ray.direction = rng.unit();
	}
	ray.tMin = 0;
	ray.tMax = length;
	return ray;
}

bool nearlyEqual(float a, float b) { return std::fabs(a - b) <= 1e-3f * std::max(1.0f, std::fabs(b)); }

// Every node of the two-level tree, as BMA may start from it.
std::vector<NodeRef> allNodes(const Scene& s)
{
	std::vector<NodeRef> out;
	for (uint32_t n = 0; n < s.tlasNodes; ++n) {
		out.push_back({kTlas, n});
	}
	// The static instances only: the moving objects' room isn't BMA's.
	const uint32_t statics = s.dynamicCapacity > 0 ? s.dynamicInstances : static_cast<uint32_t>(s.instances.size());
	for (uint32_t i = 0; i < statics; ++i) {
		// The instance's BLAS: from its root, every node reachable.
		std::vector<uint32_t> stack {s.instances[i].blasRoot};
		while (!stack.empty()) {
			const uint32_t n = stack.back();
			stack.pop_back();
			out.push_back({i, n});
			if (s.nodes[n].count == 0) {
				stack.push_back(s.nodes[n].first);
				stack.push_back(s.nodes[n].first + 1);
			}
		}
	}
	return out;
}

bool contains(const BvhNode& outer, const BvhNode& inner)
{
	for (int a = 0; a < 3; ++a) {
		if (inner.min[a] < outer.min[a] - 1e-4f || inner.max[a] > outer.max[a] + 1e-4f) {
			return false;
		}
	}
	return true;
}

} // namespace

TEST(RayTracing_TriangleEdgeCases)
{
	const Triangle tri = makeTriangle({0, 0, 0}, {1, 0, 0}, {0, 1, 0});
	float t, u, v;
	CHECK(intersectTriangle(tri, {0.25f, 0.25f, -1}, {0, 0, 1}, 0, 10, t, u, v));
	CHECK(nearlyEqual(t, 1) && nearlyEqual(u, 0.25f) && nearlyEqual(v, 0.25f));
	// The back face too (AO and shadows count either side).
	CHECK(intersectTriangle(tri, {0.25f, 0.25f, 1}, {0, 0, -1}, 0, 10, t, u, v));
	// Outside the edges, parallel, behind the origin, past tMax, before tMin.
	CHECK(!intersectTriangle(tri, {0.6f, 0.6f, -1}, {0, 0, 1}, 0, 10, t, u, v));
	CHECK(!intersectTriangle(tri, {0.2f, 0.2f, -1}, {1, 0, 0}, 0, 10, t, u, v));
	CHECK(!intersectTriangle(tri, {0.2f, 0.2f, 1}, {0, 0, 1}, 0, 10, t, u, v));
	CHECK(!intersectTriangle(tri, {0.2f, 0.2f, -1}, {0, 0, 1}, 0, 0.5f, t, u, v));
	CHECK(!intersectTriangle(tri, {0.2f, 0.2f, -1}, {0, 0, 1}, 1.5f, 10, t, u, v));
	// t is in the direction's units.
	CHECK(intersectTriangle(tri, {0.2f, 0.2f, -4}, {0, 0, 2}, 0, 10, t, u, v) && nearlyEqual(t, 2));
	// The slab test: entry distance, misses negative, axis-parallel rays.
	const BvhNode box {{-1, -1, -1}, 0, {1, 1, 1}, 0};
	CHECK(nearlyEqual(intersectBox(box, {-3, 0, 0}, {1, 1.0f / 0.0f, 1.0f / 0.0f}, 0, 100), 2));
	CHECK(intersectBox(box, {-3, 2, 0}, {1, 1.0f / 0.0f, 1.0f / 0.0f}, 0, 100) < 0);
	CHECK(intersectBox(box, {0, 0, 0}, {1, 1, 1}, 0, 100) >= 0); // from inside
	CHECK(intersectBox(box, {-3, 0, 0}, {1, 1.0f / 0.0f, 1.0f / 0.0f}, 0, 1) < 0); // too short
}

TEST(RayTracing_BvhInvariants)
{
	const Reference r = randomScene(11, 9, 120);
	const Scene& s = r.scene;
	CHECK(!s.empty());
	CHECK(s.instances.size() == 120);
	CHECK(s.tlasNodes % 2 == 1); // children in pairs: 2 x leaves - 1
	// Every interior node's box holds its children's; leaves cover each primitive once.
	std::vector<int> triangleSeen(s.triangles.size(), 0), instanceSeen(s.instances.size(), 0);
	bool boxesNest = true, leavesSmall = true;
	for (uint32_t i = 0; i < s.tlasNodes; ++i) {
		const BvhNode& n = s.nodes[i];
		if (n.count == 0) {
			boxesNest = boxesNest && n.first + 1 < s.tlasNodes && contains(n, s.nodes[n.first]) && contains(n, s.nodes[n.first + 1]);
		} else {
			leavesSmall = leavesSmall && n.count <= 2;
			for (uint32_t k = n.first; k < n.first + n.count; ++k) {
				++instanceSeen[k];
			}
		}
	}
	for (uint32_t i = s.tlasNodes; i < s.nodes.size(); ++i) {
		const BvhNode& n = s.nodes[i];
		if (n.count == 0) {
			boxesNest = boxesNest && contains(n, s.nodes[n.first]) && contains(n, s.nodes[n.first + 1]);
		} else {
			leavesSmall = leavesSmall && n.count <= 4;
			for (uint32_t k = n.first; k < n.first + n.count; ++k) {
				++triangleSeen[k];
				// The triangle lies in its leaf's box.
				const Triangle& t = s.triangles[k];
				BvhNode tb {{t.v0[0], t.v0[1], t.v0[2]}, 0, {t.v0[0], t.v0[1], t.v0[2]}, 0};
				for (int c = 0; c < 2; ++c) {
					const float* e = c == 0 ? t.e1 : t.e2;
					for (int a = 0; a < 3; ++a) {
						tb.min[a] = std::min(tb.min[a], t.v0[a] + e[a]);
						tb.max[a] = std::max(tb.max[a], t.v0[a] + e[a]);
					}
				}
				boxesNest = boxesNest && contains(n, tb);
			}
		}
	}
	CHECK(boxesNest);
	CHECK(leavesSmall);
	bool once = true;
	for (int c : triangleSeen) {
		once = once && c == 1;
	}
	for (int c : instanceSeen) {
		once = once && c == 1;
	}
	CHECK(once);
	// Each instance's world box (the TLAS) holds its placed triangles.
	CHECK(s.bounds.valid());
	CHECK(s.bytes() == s.nodes.size() * 32 + s.triangles.size() * 48 + s.instances.size() * 64);
}

TEST(RayTracing_ClosestHitMatchesBruteForce)
{
	const Reference r = randomScene(21, 12, 150);
	Rng rng {99};
	int mismatches = 0, hits = 0;
	for (int i = 0; i < 4000; ++i) {
		const Ray ray = randomRay(rng, 1e30f);
		float expected;
		const bool want = bruteForce(r, ray, false, expected);
		Hit hit;
		const bool got = r.scene.intersect(ray, hit, false);
		hits += want ? 1 : 0;
		if (want != got || (want && !nearlyEqual(hit.t, expected))) {
			++mismatches;
		}
	}
	CHECK(hits > 1000);
	CHECK(mismatches == 0);
}

// An input SAH splits a few triangles at a time (sizes and places in a
// geometric series over float's range: about as deep as binned SAH gets,
// some 30 levels). The builder stops at kMaxDepth all the same, so the
// traversal's fixed stack (here and in rt_trace.glsl) never runs out.
TEST(RayTracing_DeepInputStaysWithinTheStack)
{
	MeshInput m;
	Reference r;
	const float ratio = 1.2f;
	const int count = static_cast<int>(36 / std::log10(ratio));
	for (int i = 0; i < count; ++i) {
		const float x = std::pow(ratio, static_cast<float>(i)), s = 0.15f * x;
		const Vec3f a {x, 0, 0}, b {x + s, s, 0}, c {x, s, s};
		for (const Vec3f& p : {a, b, c}) {
			m.indices.push_back(static_cast<uint32_t>(m.positions.size()));
			m.positions.push_back(p);
		}
		r.world.push_back(makeTriangle(a, b, c));
	}
	Scene::Builder builder;
	builder.addInstance(builder.addMesh(m), Mat4 {});
	r.scene = builder.build();
	const int depth = r.scene.depth(r.scene.instances[0].blasRoot);
	std::printf("  BLAS depth %d (at most %d)\n", depth, kMaxDepth);
	CHECK(depth > 20 && depth <= kMaxDepth);
	Rng rng {5};
	int mismatches = 0, hits = 0;
	TraceStats stats;
	for (int i = 0; i < 3000; ++i) {
		Ray ray;
		// From around a random triangle, mostly towards it.
		const int k = static_cast<int>(rng.next() * static_cast<float>(count)) % count;
		const float x = std::pow(ratio, static_cast<float>(k));
		const Vec3f target {x * 1.05f, 0.1f * x, 0.05f * x}; // its centroid
		ray.origin = target + rng.unit() * (2 * x);
		const Vec3f d = target - ray.origin + rng.unit() * (0.05f * x);
		ray.direction = d * (1 / std::sqrt(dot(d, d)));
		ray.tMax = 1e30f;
		float expected;
		const bool want = bruteForce(r, ray, false, expected);
		Hit hit;
		const bool got = r.scene.intersect(ray, hit, false, &stats);
		hits += want ? 1 : 0;
		if (want != got || (want && !nearlyEqual(hit.t, expected))) {
			++mismatches;
		}
	}
	std::printf("  %d of 3000 rays hit, %d differ\n", hits, mismatches);
	CHECK(hits > 500);
	CHECK(mismatches == 0);
	CHECK(stats.overflows == 0);
}

TEST(RayTracing_AnyHitMatchesBruteForce)
{
	const Reference r = randomScene(31, 8, 200);
	Rng rng {7};
	int mismatches = 0, hits = 0;
	for (int i = 0; i < 4000; ++i) {
		const Ray ray = randomRay(rng, rng.range(0.5f, 30.0f));
		float t;
		const bool want = bruteForce(r, ray, true, t);
		Hit hit;
		const bool got = r.scene.intersect(ray, hit, true);
		hits += want ? 1 : 0;
		// An any hit lies on the segment and on a real triangle.
		if (want != got || (got && (hit.t <= ray.tMin || hit.t >= ray.tMax))) {
			++mismatches;
		}
	}
	CHECK(hits > 300);
	CHECK(mismatches == 0);
}

TEST(RayTracing_EmptyAndDegenerate)
{
	Scene::Builder empty;
	const Scene none = empty.build();
	CHECK(none.empty());
	Hit hit;
	CHECK(!none.intersect(Ray {{0, 0, 0}, {0, 0, 1}, 0, 100}, hit, false));
	// A mesh of degenerate triangles is never hit, and its instance is dropped.
	Scene::Builder b;
	MeshInput flat;
	flat.positions = {{0, 0, 0}, {1, 0, 0}, {2, 0, 0}, {0, 0, 0}};
	flat.indices = {0, 1, 2, 0, 3, 0, 0, 1, 7};
	b.addInstance(b.addMesh(flat), Mat4 {});
	b.addInstance(b.addMesh(boxMesh({-1, -1, -1}, {1, 1, 1})), Mat4::translation({0, 0, 5}));
	const Scene s = b.build();
	CHECK(s.instances.size() == 1);
	CHECK(s.intersect(Ray {{0, 0, 0}, {0, 0, 1}, 0, 100}, hit, false) && nearlyEqual(hit.t, 4));
	// A singular placement is dropped too.
	Scene::Builder c;
	Mat4 zero;
	zero.at(0, 0) = zero.at(1, 1) = zero.at(2, 2) = 0;
	c.addInstance(c.addMesh(boxMesh({-1, -1, -1}, {1, 1, 1})), zero);
	CHECK(c.build().empty());
}

// BMA's soundness rests on this: a search from a node plus a search of the
// rest of the tree with that node skipped finds what the whole search finds.
TEST(RayTracing_StartSkipPartition)
{
	const Reference r = randomScene(41, 6, 60);
	const std::vector<NodeRef> all = allNodes(r.scene);
	Rng rng {3};
	int mismatches = 0;
	for (int i = 0; i < 3000; ++i) {
		const Ray ray = randomRay(rng, 1e30f);
		const NodeRef node = all[static_cast<size_t>(rng.next() * static_cast<float>(all.size())) % all.size()];
		Hit whole, inside, rest;
		const bool w = r.scene.intersect(ray, whole, false);
		const bool a = r.scene.intersect(ray, inside, false, nullptr, node);
		const bool b = r.scene.intersect(ray, rest, false, nullptr, kRoot, node);
		const float best = a && b ? std::min(inside.t, rest.t) : a ? inside.t : rest.t;
		if (w != (a || b) || (w && !nearlyEqual(whole.t, best))) {
			++mismatches;
		}
	}
	CHECK(mismatches == 0);
}

TEST(RayTracing_PathIsTheHitLeafsAncestry)
{
	const Reference r = randomScene(51, 6, 80);
	const Scene& s = r.scene;
	Rng rng {5};
	int checked = 0;
	bool ok = true;
	for (int i = 0; i < 4000; ++i) {
		const Ray ray = randomRay(rng, 1e30f);
		Hit hit;
		Path path;
		if (!s.intersect(ray, hit, false, nullptr, kRoot, kNoNode, &path) || path.length >= kMaxPath) {
			continue;
		}
		++checked;
		ok = ok && path.length >= 2 && path.nodes[0] == kRoot;
		for (int d = 1; d < path.length; ++d) {
			const NodeRef parent = path.nodes[d - 1], child = path.nodes[d];
			const BvhNode& p = s.nodes[parent.node];
			if (parent.instance == kTlas && child.instance != kTlas) {
				// Into an instance's BLAS: the TLAS leaf holds it, the child is its root.
				ok = ok && p.count > 0 && child.instance >= p.first && child.instance < p.first + p.count &&
					child.node == s.instances[child.instance].blasRoot;
			} else {
				ok = ok && parent.instance == child.instance && p.count == 0 && (child.node == p.first || child.node == p.first + 1);
			}
		}
		const BvhNode& leaf = s.nodes[path.nodes[path.length - 1].node];
		ok = ok && path.nodes[path.length - 1].instance == hit.instance && leaf.count > 0 && hit.triangle >= leaf.first &&
			hit.triangle < leaf.first + leaf.count;
	}
	CHECK(checked > 400);
	CHECK(ok);
}

TEST(RayTracing_BmaExactModeMatchesExactTraversal)
{
	const Reference r = randomScene(61, 10, 140);
	const std::vector<NodeRef> all = allNodes(r.scene);
	Rng rng {17};
	int mismatches = 0;
	TraceStats plain, bma;
	for (int i = 0; i < 4000; ++i) {
		const bool anyHit = i % 2 == 1;
		const Ray ray = randomRay(rng, anyHit ? rng.range(1.0f, 20.0f) : 1e30f);
		const NodeRef start = i % 5 == 0 ? kRoot : all[static_cast<size_t>(rng.next() * static_cast<float>(all.size())) % all.size()];
		Hit want, got;
		const bool w = r.scene.intersect(ray, want, anyHit, &plain);
		const bool g = bmaIntersect(r.scene, ray, got, anyHit, start, false, &bma);
		if (w != g || (w && !anyHit && !nearlyEqual(want.t, got.t))) {
			++mismatches;
		}
	}
	CHECK(mismatches == 0);
	CHECK(plain.rays == bma.rays); // the fallback is the same ray
	// The paper's approximate mode never finds what is not there.
	int phantom = 0;
	for (int i = 0; i < 2000; ++i) {
		const Ray ray = randomRay(rng, 1e30f);
		const NodeRef start = all[static_cast<size_t>(rng.next() * static_cast<float>(all.size())) % all.size()];
		Hit want, got;
		const bool w = r.scene.intersect(ray, want, false);
		if (bmaIntersect(r.scene, ray, got, false, start, true) && (!w || got.t < want.t - 1e-3f)) {
			++phantom;
		}
	}
	CHECK(phantom == 0);
}

TEST(RayTracing_BmaMapping)
{
	// A 5 x 4 grid of tiles whose paths share root -> A -> B; one corner tile
	// goes root -> A -> C, and the last column hits nothing.
	const NodeRef a {kTlas, 1}, b {kTlas, 3}, c {kTlas, 4}, leaf {kTlas, 9};
	std::vector<Path> paths(20);
	for (int i = 0; i < 20; ++i) {
		Path& p = paths[static_cast<size_t>(i)];
		if (i % 5 == 4) {
			continue;
		}
		p.nodes[0] = kRoot;
		p.nodes[1] = a;
		p.nodes[2] = i == 0 ? c : b;
		p.nodes[3] = {kTlas, static_cast<uint32_t>(10 + i)}; // every leaf its own
		p.length = 4;
	}
	(void)leaf;
	const std::vector<NodeRef> all = bmaMapping(paths, 5, 4, 1.0f);
	// Interior tiles away from the misses and the odd corner: everyone agrees on B.
	CHECK(all[static_cast<size_t>(1 * 5 + 2)] == b);
	// Next to the corner: B fails (the corner disagrees), A holds.
	CHECK(all[static_cast<size_t>(1 * 5 + 1)] == a);
	// Next to the misses: nothing everyone shares but the root.
	CHECK(all[static_cast<size_t>(1 * 5 + 3)] == kRoot);
	// A miss maps to the root.
	CHECK(all[static_cast<size_t>(4)] == kRoot);
	// A lower threshold lets the majority's node through next to the corner.
	const std::vector<NodeRef> loose = bmaMapping(paths, 5, 4, 0.75f);
	CHECK(loose[static_cast<size_t>(1 * 5 + 1)] == b);
	// Never a leaf of one sample alone: leaves are unique here, so none is chosen.
	bool noLeaf = true;
	for (const NodeRef& n : loose) {
		noLeaf = noLeaf && n.node < 10;
	}
	CHECK(noLeaf);
	const BmaStats st = bmaStats(all, paths);
	CHECK(st.tiles == 20 && st.mapped > 0 && st.mapped < 20 && st.blasStarts == 0);
}

TEST(RayTracing_ImageMetrics)
{
	const uint32_t w = 64, h = 48;
	std::vector<float> a(w * h), noisy(w * h), shifted(w * h);
	Rng rng {1};
	for (uint32_t i = 0; i < w * h; ++i) {
		a[i] = 0.5f + 0.4f * std::sin(static_cast<float>(i % w) * 0.3f) * std::cos(static_cast<float>(i / w) * 0.2f);
		noisy[i] = std::clamp(a[i] + rng.range(-0.2f, 0.2f), 0.0f, 1.0f);
		shifted[i] = a[i] + 0.1f;
	}
	CHECK(ssim(a, a, w, h) > 0.9999);
	CHECK(std::isinf(psnr(a, a)));
	CHECK(nearlyEqual(static_cast<float>(psnr(a, shifted)), 20.0f)); // MSE 0.01
	const double s = ssim(a, noisy, w, h);
	CHECK(s < 0.9 && s > 0.0);
	CHECK(psnr(a, noisy) < 25 && psnr(a, noisy) > 15);
}

TEST(RayTracing_RtaoReference)
{
	// A floor and a wall: open floor is unoccluded, the corner is dark.
	Scene::Builder b;
	b.addInstance(b.addMesh(heightfieldMesh(-20, -20, 40, 8, [](float, float) { return 0.0f; })), Mat4 {});
	b.addInstance(b.addMesh(boxMesh({-20, 0, 5}, {20, 6, 6})), Mat4 {});
	const Scene s = b.build();
	const View view = withSize(View::lookAt({0, 2.5f, -2}, {0, 0, 5}, 1.2f, 1, 1), 96, 64);
	const GBuffer g = renderGBuffer(s, view);
	// The floor's normals face up in the world.
	Vec3f o, n;
	CHECK(aoSurface(view, g, 48, 60, o, n) && n.y > 0.99f);
	AoSettings settings;
	settings.rays = 16;
	const AoResult r = rtao(s, view, g, settings);
	float open = 1, corner = 0, darkest = 1;
	int openCount = 0, cornerCount = 0;
	for (int y = 0; y < 64; ++y) {
		for (int x = 0; x < 96; ++x) {
			if (!aoSurface(view, g, x, y, o, n) || n.y < 0.9f) {
				continue;
			}
			const float ao = r.ao[static_cast<size_t>(y * 96 + x)];
			if (o.z < 2.5f) {
				open = std::min(open, ao);
				++openCount;
			} else if (o.z > 4.2f) {
				darkest = std::min(darkest, ao);
				corner += ao;
				++cornerCount;
			}
		}
	}
	CHECK(openCount > 100);
	CHECK(cornerCount > 20);
	CHECK(open == 1.0f); // nothing within 1.5 m but the floor itself
	// Within 0.8 m of the wall; at its foot half the hemisphere is the wall.
	// Occlusion fades with the hit's distance (aoFalloff), so even there
	// it is short of a half.
	CHECK(corner / static_cast<float>(cornerCount) < 0.95f);
	if (!(darkest < 0.8f)) {
		std::printf("  darkest %.3f, corner mean %.3f\n", darkest, corner / static_cast<float>(cornerCount));
	}
	CHECK(darkest < 0.8f);
	CHECK(r.stats.rays > 0 && r.sampling.rays == 0);
}

// On the synthetic game-like scenes: BMA's exact mode gives the very same
// AO as plain traversal, both ways of sampling; the paper's approximate
// mode differs only where an occluder lies outside a tile's subtree.
TEST(RayTracing_RtaoBmaExactOnGameScenes)
{
	for (TestScene (*make)() : {cityBlockScene, corridorScene}) {
		const TestScene t = make();
		const View view = withSize(t.views[0], 160, 90);
		const GBuffer g = renderGBuffer(t.scene, view);
		AoSettings settings;
		settings.rays = 2;
		const AoResult exact = rtao(t.scene, view, g, settings);
		for (BmaSettings::Sample sample : {BmaSettings::Sample::AoRay, BmaSettings::Sample::CameraRay}) {
			BmaSettings bma;
			bma.sample = sample;
			const AoResult same = rtao(t.scene, view, g, settings, &bma);
			CHECK(same.ao == exact.ao);
			bma.approximate = true;
			const AoResult approx = rtao(t.scene, view, g, settings, &bma);
			bool neverDarker = true;
			for (size_t i = 0; i < exact.ao.size(); ++i) {
				neverDarker = neverDarker && approx.ao[i] >= exact.ao[i];
			}
			CHECK(neverDarker); // it only loses occluders
		}
	}
}

TEST(RayTracing_GtaoPortSane)
{
	// GTAO on a floor alone: no horizon rises above it, so close to 1.
	Scene::Builder b;
	b.addInstance(b.addMesh(heightfieldMesh(-50, -50, 100, 10, [](float, float) { return 0.0f; })), Mat4 {});
	const Scene s = b.build();
	const View view = withSize(View::lookAt({0, 2, -6}, {0, 0, 6}, 1.2f, 1, 1), 96, 64);
	const GBuffer g = renderGBuffer(s, view);
	const std::vector<float> ao = aoBlur(gtao(view, g, 0), g);
	double sum = 0;
	int n = 0;
	for (int y = 40; y < 64; ++y) {
		for (int x = 10; x < 86; ++x) {
			sum += ao[static_cast<size_t>(y * 96 + x)];
			++n;
		}
	}
	CHECK(sum / n > 0.9);
}

// Moving objects: a static scene plus a room (reserveDynamic) that
// DynamicTlas fills each frame must trace exactly like the same objects
// placed as static instances, through refits, rebuilds and set changes;
// small moves refit, a scattered set or a new set rebuilds, and what doesn't
// fit the room is left out. BMA's exact mode stays exact with them.
TEST(RayTracing_DynamicTlas)
{
	Rng rng {91};
	std::vector<MeshInput> meshes {boxMesh({-1, -1, -1}, {1, 1, 1}, 2), sphereMesh(1, 6, 10), randomSoup(rng, 60, 1.0f)};
	std::vector<std::shared_ptr<const Blas>> blases;
	for (const MeshInput& m : meshes) {
		blases.push_back(buildBlas(m));
	}
	// The static part: one of each mesh scattered about (the third kept too).
	std::vector<std::pair<uint32_t, Mat4>> statics;
	for (int i = 0; i < 30; ++i) {
		const uint32_t mesh = static_cast<uint32_t>(i % 3);
		statics.push_back({mesh, Mat4::yawPitchRoll(rng.range(0, 360), 0, 0) *
				Mat4::translation({rng.range(-40, 40), rng.range(-10, 10), rng.range(-40, 40)})});
	}
	constexpr uint32_t kCapacity = 48;
	const auto sceneWith = [&](const std::vector<std::pair<uint32_t, Mat4>>& extra, bool room, bool withStatics) {
		Scene::Builder b;
		for (size_t m = 0; m < blases.size(); ++m) {
			b.addBlas(blases[m], room);
		}
		if (withStatics) {
			for (const auto& [mesh, world] : statics) {
				b.addInstance(mesh, world);
			}
		}
		for (const auto& [mesh, world] : extra) {
			b.addInstance(mesh, world);
		}
		if (room) {
			b.reserveDynamic(kCapacity);
		}
		return b.build();
	};

	for (const bool withStatics : {true, false}) {
		Scene scene = sceneWith({}, true, withStatics);
		CHECK(scene.dynamicCapacity == kCapacity);
		CHECK(scene.dynamicCount == 0);
		DynamicTlas dynamic;
		// 40 objects drifting about; frame 6 scatters them; frame 9 swaps the set.
		std::vector<DynamicInstance> objects;
		std::vector<Vec3f> at, velocity;
		for (int i = 0; i < 40; ++i) {
			objects.push_back({static_cast<uint32_t>(i % 3), {}});
			at.push_back({rng.range(-30, 30), rng.range(-8, 8), rng.range(-30, 30)});
			velocity.push_back(rng.unit() * 0.3f);
		}
		int refits = 0, rebuilds = 0, mismatches = 0;
		for (int frame = 0; frame < 12; ++frame) {
			if (frame == 6) {
				for (Vec3f& p : at) {
					p = {rng.range(-45, 45), rng.range(-12, 12), rng.range(-45, 45)};
				}
			}
			if (frame == 9) {
				objects.pop_back();
				objects[0].mesh = 1;
				at.pop_back();
			}
			for (size_t i = 0; i < objects.size(); ++i) {
				at[i] = at[i] + velocity[i];
				objects[i].world = Mat4::yawPitchRoll(static_cast<float>(frame * 7 + i * 13), static_cast<float>(i % 5) * 9, 0) *
					Mat4::translation(at[i]);
			}
			const DynamicStats stats = dynamic.update(scene, objects);
			CHECK(stats.placed == objects.size());
			CHECK(stats.leftOut == 0);
			CHECK(scene.dynamicCount == objects.size());
			if (frame == 0 || frame == 6 || frame == 9) {
				CHECK(stats.rebuilt); // first, scattered, a new set
			} else if (frame < 6) {
				CHECK(!stats.rebuilt); // drifting: refitted
			}
			(stats.rebuilt ? rebuilds : refits) += 1;

			// The same objects placed static: every ray alike.
			std::vector<std::pair<uint32_t, Mat4>> placed;
			for (const DynamicInstance& o : objects) {
				placed.push_back({o.mesh, o.world});
			}
			const Scene reference = sceneWith(placed, false, withStatics);
			for (int i = 0; i < 400; ++i) {
				const bool anyHit = i % 2 == 1;
				const Ray ray = randomRay(rng, anyHit ? rng.range(1.0f, 30.0f) : 1e30f);
				Hit want, got;
				const bool w = reference.intersect(ray, want, anyHit);
				const bool g = scene.intersect(ray, got, anyHit);
				if (w != g || (w && !anyHit && !nearlyEqual(want.t, got.t))) {
					++mismatches;
				}
			}
			// Without the moving objects: the static scene alone.
			const Scene alone = sceneWith({}, false, withStatics);
			for (int i = 0; i < 100; ++i) {
				const Ray ray = randomRay(rng, 1e30f);
				Hit want, got;
				const bool w = alone.intersect(ray, want, false);
				const bool g = scene.intersect(ray, got, false, nullptr, kRoot, kNoNode, nullptr, false);
				if (w != g || (w && !nearlyEqual(want.t, got.t))) {
					++mismatches;
				}
			}
		}
		CHECK(mismatches == 0);
		CHECK(refits >= 5);
		CHECK(rebuilds >= 3);

		// BMA's exact mode from any static node, the moving objects in place.
		if (withStatics) {
			const std::vector<NodeRef> all = allNodes(scene);
			int bmaMismatches = 0;
			for (int i = 0; i < 2000; ++i) {
				const bool anyHit = i % 2 == 1;
				const Ray ray = randomRay(rng, anyHit ? rng.range(1.0f, 20.0f) : 1e30f);
				const NodeRef start = all[static_cast<size_t>(rng.next() * static_cast<float>(all.size())) % all.size()];
				Hit want, got;
				Path path;
				const bool w = scene.intersect(ray, want, anyHit, nullptr, kRoot, kNoNode, &path);
				const bool g = bmaIntersect(scene, ray, got, anyHit, start, false);
				if (w != g || (w && !anyHit && !nearlyEqual(want.t, got.t))) {
					++bmaMismatches;
				}
				if (w && !anyHit && want.instance >= scene.dynamicInstances && path.length != 0) {
					++bmaMismatches; // a moving object's hit maps nothing
				}
			}
			CHECK(bmaMismatches == 0);
		}

		// Past the room: the first kCapacity placed, the rest left out.
		std::vector<DynamicInstance> crowd;
		for (uint32_t i = 0; i < kCapacity + 7; ++i) {
			crowd.push_back({i % 3, Mat4::translation({static_cast<float>(i) * 3 - 80, 0, 50})});
		}
		crowd.push_back({99, Mat4::translation({0, 0, 0})}); // no such mesh
		const DynamicStats full = dynamic.update(scene, crowd);
		CHECK(full.placed == kCapacity);
		CHECK(full.leftOut == 8);
		CHECK(scene.dynamicUsedNodes <= 2 * kCapacity);
		// None: nothing moving is hit.
		const DynamicStats none = dynamic.update(scene, {});
		CHECK(none.placed == 0);
		CHECK(scene.dynamicCount == 0);
		Hit h;
		Ray down;
		down.origin = {-80, 0, 40};
		down.direction = {0, 0, 1};
		const Scene alone = sceneWith({}, false, withStatics);
		Hit want;
		const bool w = alone.intersect(down, want, false);
		CHECK(scene.intersect(down, h, false) == w);
	}
	// No room reserved: update places nothing and the scene is untouched.
	Scene plain = sceneWith({}, false, true);
	const size_t nodes = plain.nodes.size();
	DynamicTlas dynamic;
	const DynamicStats s = dynamic.update(plain, {{0, Mat4::translation({0, 0, 0})}});
	CHECK(s.placed == 0);
	CHECK(s.leftOut == 1);
	CHECK(plain.nodes.size() == nodes);
}

// A LOD change isn't a new object: with keys, a vehicle part that swaps its
// mesh (another LOD) keeps the tree and refits.
TEST(RayTracing_DynamicTlasKeysRefitAcrossLods)
{
	Scene::Builder b;
	const uint32_t fine = b.addBlas(buildBlas(sphereMesh(1, 12, 16)), true);
	const uint32_t coarse = b.addBlas(buildBlas(sphereMesh(1, 4, 6)), true);
	b.reserveDynamic(8);
	Scene scene = b.build();
	DynamicTlas dynamic;
	std::vector<DynamicInstance> objects;
	for (int i = 0; i < 4; ++i) {
		DynamicInstance o;
		o.mesh = fine;
		o.world = Mat4::translation({static_cast<float>(i) * 3, 0, 0});
		o.key = 100 + static_cast<uint64_t>(i);
		objects.push_back(o);
	}
	CHECK(dynamic.update(scene, objects).rebuilt);
	objects[2].mesh = coarse; // its LOD changed
	DynamicStats stats = dynamic.update(scene, objects);
	CHECK(!stats.rebuilt);
	CHECK(scene.instances[scene.dynamicInstances].blasRoot != Scene::kNoRoot);
	bool coarsePlaced = false;
	for (uint32_t i = 0; i < scene.dynamicCount; ++i) {
		coarsePlaced |= scene.instances[scene.dynamicInstances + i].blasRoot == scene.meshRoots[coarse];
	}
	CHECK(coarsePlaced);
	// Without keys the mesh names the object: the same change rebuilds.
	for (DynamicInstance& o : objects) {
		o.key = 0;
		o.mesh = fine;
	}
	CHECK(dynamic.update(scene, objects).rebuilt);
	objects[2].mesh = coarse;
	CHECK(dynamic.update(scene, objects).rebuilt);
}

// Deformable BLASes (enhanced.rtaoSkinned): the soldier's tree built once
// over the bind pose and refitted to each pose traces exactly as a tree
// built afresh over the same skinned triangles; the bones' box holds every
// posed vertex; the refitted tree's SAH cost stays near the rebuilt one's.
// Placed in a scene's deformable room and its TLAS, it traces as the same
// triangles placed static, beside rigid moving objects, with the static
// triangles dropped from the CPU copy.
TEST(RayTracing_DeformBlasMatchesRebuilt)
{
	const TestSoldier soldier = testSoldier();
	const std::shared_ptr<const DeformTopology> topology = buildDeformTopology(soldier.mesh);
	CHECK(!topology->empty());
	const size_t triangles = topology->leafTriangles.size();
	CHECK(triangles >= 2000 && triangles <= 5000);
	CHECK(topology->paletteSize == soldier.joints.size());
	CHECK(!topology->levelStarts.empty() && topology->levelStarts.back() == topology->levels.size());
	Rng rng {17};
	int mismatches = 0, outside = 0;
	float worstRatio = 0;
	for (const float seconds : {0.0f, 0.13f, 0.37f, 0.5f, 0.71f}) {
		const std::vector<Mat4> palette = testSoldierPose(soldier, seconds);
		Blas deformed;
		deformBlas(*topology, palette, deformed);
		CHECK(deformed.nodes.size() == topology->nodes.size());
		CHECK(deformed.triangles.size() == triangles);
		MeshInput posed;
		skinPositions(topology->mesh, palette, posed.positions);
		posed.indices = topology->mesh.indices;
		const std::shared_ptr<const Blas> rebuilt = buildBlas(posed);
		const Aabb bones = posedBounds(*topology, palette);
		for (const Vec3f& p : posed.positions) {
			outside += p.x < bones.min.x - 1e-4f || p.y < bones.min.y - 1e-4f || p.z < bones.min.z - 1e-4f ||
					p.x > bones.max.x + 1e-4f || p.y > bones.max.y + 1e-4f || p.z > bones.max.z + 1e-4f
				? 1
				: 0;
		}
		worstRatio = std::max(worstRatio, bvhCost(deformed.nodes) / bvhCost(rebuilt->nodes));
		Scene::Builder a, r;
		a.addInstance(a.addBlas(std::make_shared<Blas>(deformed)), Mat4 {});
		r.addInstance(r.addBlas(rebuilt), Mat4 {});
		const Scene refitted = a.build(), fresh = r.build();
		for (int i = 0; i < 600; ++i) {
			const bool anyHit = i % 3 == 2;
			Ray ray;
			ray.origin = Vec3f {0, 1, 0} + rng.unit() * 2.5f;
			const Vec3f target {rng.range(-0.35f, 0.35f), rng.range(0, 1.85f), rng.range(-0.4f, 0.7f)};
			ray.direction = normalize(target - ray.origin);
			ray.tMax = anyHit ? rng.range(1.0f, 3.0f) : 1e30f;
			Hit want, got;
			const bool w = fresh.intersect(ray, want, anyHit);
			const bool g = refitted.intersect(ray, got, anyHit);
			if (w != g || (w && !anyHit && !nearlyEqual(want.t, got.t))) {
				++mismatches;
			}
		}
	}
	if (std::getenv("BF2142_RT_VERBOSE")) {
		std::fprintf(stderr, "  %zu triangles, %zu nodes, %zu levels; refit/rebuilt SAH at worst %.2f\n", triangles,
			topology->nodes.size(), topology->levelStarts.size() - 1, worstRatio);
	}
	CHECK(mismatches == 0);
	CHECK(outside == 0);
	CHECK(worstRatio < 2.0f);

	// In a scene: soldiers in the deformable room, a rigid ball moving too.
	const std::shared_ptr<const Blas> ground = buildBlas(boxMesh({-10, -1, -10}, {10, 0, 10}, 2));
	const std::shared_ptr<const Blas> ball = buildBlas(sphereMesh(0.5f, 6, 10));
	Scene::Builder b;
	b.addInstance(b.addBlas(ground), Mat4 {});
	const uint32_t ballMesh = b.addBlas(ball, true);
	b.reserveDynamic(16);
	b.reserveDeformable(static_cast<uint32_t>(triangles * 3));
	Scene scene = b.build();
	CHECK(scene.deformCapacity == triangles * 3);
	DynamicTlas dynamic;
	for (int frame = 0; frame < 3; ++frame) {
		scene.clearDeformable();
		std::vector<DynamicInstance> objects;
		std::vector<std::pair<std::shared_ptr<const Blas>, Mat4>> reference;
		for (int i = 0; i < 4; ++i) {
			const std::vector<Mat4> palette = testSoldierPose(soldier, 0.1f * static_cast<float>(frame) + 0.3f * static_cast<float>(i));
			Blas deformed;
			deformBlas(*topology, palette, deformed);
			DynamicInstance o;
			o.root = scene.placeDeformable(deformed);
			o.world = Mat4::yawPitchRoll(40.0f * static_cast<float>(i), 0, 0) *
				Mat4::translation({-4.5f + 3.0f * static_cast<float>(i), 0, 0.2f * static_cast<float>(frame)});
			o.bounds = posedBounds(*topology, palette);
			o.mesh = 1000 + static_cast<uint32_t>(i);
			if (i == 3) {
				CHECK(o.root == Scene::kNoRoot); // the room holds three
				continue;
			}
			CHECK(o.root != Scene::kNoRoot);
			objects.push_back(o);
			MeshInput posed;
			skinPositions(topology->mesh, palette, posed.positions);
			posed.indices = topology->mesh.indices;
			reference.push_back({buildBlas(posed), o.world});
		}
		const Mat4 ballAt = Mat4::translation({0, 0.5f, 2.0f + 0.3f * static_cast<float>(frame)});
		objects.push_back({ballMesh, ballAt});
		CHECK(scene.deformedOnCpu);
		const DynamicStats stats = dynamic.update(scene, objects);
		CHECK(stats.placed == 4);
		Scene::Builder rb;
		rb.addInstance(rb.addBlas(ground), Mat4 {});
		rb.addInstance(rb.addBlas(ball), ballAt);
		for (const auto& [blas, world] : reference) {
			rb.addInstance(rb.addBlas(blas), world);
		}
		const Scene placed = rb.build();
		int sceneMismatches = 0, hits = 0;
		for (int i = 0; i < 800; ++i) {
			const bool anyHit = i % 3 == 2;
			Ray ray;
			ray.origin = {rng.range(-8, 8), rng.range(0.2f, 4), rng.range(-6, 6)};
			const Vec3f target {rng.range(-6, 6), rng.range(0, 1.8f), rng.range(-1, 3)};
			ray.direction = normalize(target - ray.origin);
			ray.tMax = anyHit ? rng.range(1.0f, 8.0f) : 1e30f;
			Hit want, got;
			const bool w = placed.intersect(ray, want, anyHit);
			const bool g = scene.intersect(ray, got, anyHit);
			hits += w ? 1 : 0;
			if (w != g || (w && !anyHit && !nearlyEqual(want.t, got.t))) {
				++sceneMismatches;
			}
		}
		CHECK(hits > 200);
		CHECK(sceneMismatches == 0);
	}
	// The static triangles dropped (the GPU has them): the room stays, its BLASes still traced.
	const uint32_t room = scene.deformTriangles;
	scene.dropStaticTriangles();
	CHECK(scene.trianglesBase == room);
	CHECK(scene.triangles.size() == scene.deformCapacity);
	Ray down;
	down.origin = {-4.5f, 3, 0.4f};
	down.direction = {0, -1, 0};
	Hit hit;
	CHECK(scene.intersect(down, hit, false) && hit.instance >= scene.dynamicInstances);
}

namespace {

// Soldiers on the ground, posed, their BLASes from `lod`'s mesh (the
// coarser stand-ins of testSoldier); `soldiers` 0: the ground alone.
Scene soldierScene(int lod, int soldiers, float tMin = 0)
{
	const TestSoldier soldier = testSoldier(lod);
	const std::shared_ptr<const DeformTopology> topology = buildDeformTopology(soldier.mesh);
	Scene::Builder b;
	b.addInstance(b.addBlas(buildBlas(boxMesh({-6, -1, -2}, {6, 0, 8}, 4))), Mat4 {});
	for (int i = 0; i < soldiers; ++i) {
		Blas posed;
		deformBlas(*topology, testSoldierPose(soldier, 0.29f * static_cast<float>(i)), posed);
		b.addInstance(b.addBlas(std::make_shared<Blas>(std::move(posed))),
			Mat4::yawPitchRoll(40.0f * static_cast<float>(i) - 50.0f, 0, 0) *
				Mat4::translation({-1.2f + 1.2f * static_cast<float>(i), 0, 1.6f + 0.5f * static_cast<float>(i % 2)}),
			tMin);
	}
	return b.build();
}

} // namespace

// A coarser LOD traced under the drawn one's G-buffer (enhanced.rtaoSkinnedLod):
// where its surface stands out of the drawn one, a ray from a pixel on the
// soldier starts inside it and is blocked at once (false self-occlusion).
TEST(RayTracing_SkinnedLodSelfOcclusion)
{
	const View view = withSize(View::lookAt({0.3f, 1.5f, -1.6f}, {0, 1.0f, 2.0f}, 1.0f, 1, 1), 192, 128);
	const Scene ground = soldierScene(0, 0), drawn = soldierScene(0, 3);
	const GBuffer g = renderGBuffer(drawn, view), bare = renderGBuffer(ground, view);
	AoSettings settings;
	settings.rays = 16;
	settings.frame = 1;
	const AoResult want = rtao(drawn, view, g, settings);
	std::vector<bool> onSoldier(want.ao.size());
	size_t soldierPixels = 0;
	for (size_t i = 0; i < onSoldier.size(); ++i) {
		onSoldier[i] = std::fabs(g.texels[i][3] - bare.texels[i][3]) > 1e-3f;
		soldierPixels += onSoldier[i] ? 1 : 0;
	}
	CHECK(soldierPixels > want.ao.size() / 20);
	// Per LOD, without the cut and with it: the soldiers' pixels darker by
	// 0.1 than with the drawn LOD traced, their mean change, and elsewhere
	// (the ground round them) pixels lighter by 0.1 (contact shade lost).
	size_t darkerWithout[3] = {}, darkerWith[3] = {};
	for (int run = 0; run < 4; ++run) {
		const int lod = 1 + run / 2;
		const bool slack = run % 2 == 1;
		const float h = slack ? lodSlack(testSoldier(0).mesh, testSoldier(lod).mesh) : 0.0f;
		const Scene traced = soldierScene(lod, 3, h);
		const AoResult got = rtao(traced, view, g, settings);
		double meanOn = 0, meanOff = 0;
		size_t darker = 0, lighterOff = 0, off = 0;
		for (size_t i = 0; i < got.ao.size(); ++i) {
			const float d = got.ao[i] - want.ao[i];
			if (onSoldier[i]) {
				meanOn += d;
				darker += d < -0.1f ? 1 : 0;
			} else {
				meanOff += d;
				lighterOff += d > 0.1f ? 1 : 0;
				++off;
			}
		}
		meanOn /= static_cast<double>(soldierPixels);
		meanOff /= static_cast<double>(std::max<size_t>(off, 1));
		(slack ? darkerWith : darkerWithout)[lod] = darker;
		if (std::getenv("BF2142_RT_VERBOSE")) {
			std::fprintf(stderr,
				"  LOD %d (%zu triangles), nearest hit %.3f m: on the soldiers (%zu px) mean %+.4f, %zu darker by 0.1; "
				"elsewhere mean %+.4f, %zu lighter by 0.1\n",
				lod, buildDeformTopology(testSoldier(lod).mesh)->leafTriangles.size(), h, soldierPixels, meanOn, darker,
				meanOff, lighterOff);
		}
		if (slack) {
			CHECK(h > 0.0f && h < 0.1f);
			CHECK(std::fabs(meanOn) < 0.005);
		}
		CHECK(std::fabs(meanOff) < 0.002);
		CHECK(lighterOff <= off / 1000);
	}
	// The cut takes away most of the false shade where there is much.
	CHECK(darkerWithout[2] > soldierPixels / 100);
	CHECK(darkerWith[2] * 3 < darkerWithout[2]);
	CHECK(darkerWith[1] <= darkerWithout[1]);
}
