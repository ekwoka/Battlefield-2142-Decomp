#include "Render/Enhanced/RayTracing/RtScene.h"

#include <algorithm>
#include <limits>
#include <array>
#include <cmath>

namespace dice::hfe::render::rt {

namespace {

Vec3f minOf(const Vec3f& a, const Vec3f& b) { return {std::fmin(a.x, b.x), std::fmin(a.y, b.y), std::fmin(a.z, b.z)}; }
Vec3f maxOf(const Vec3f& a, const Vec3f& b) { return {std::fmax(a.x, b.x), std::fmax(a.y, b.y), std::fmax(a.z, b.z)}; }
float axisOf(const Vec3f& v, int axis) { return axis == 0 ? v.x : axis == 1 ? v.y : v.z; }

void store(BvhNode& node, const Aabb& box)
{
	node.min[0] = box.min.x;
	node.min[1] = box.min.y;
	node.min[2] = box.min.z;
	node.max[0] = box.max.x;
	node.max[1] = box.max.y;
	node.max[2] = box.max.z;
}

Vec3f transformPoint(const float m[3][4], const Vec3f& p)
{
	return {m[0][0] * p.x + m[0][1] * p.y + m[0][2] * p.z + m[0][3], m[1][0] * p.x + m[1][1] * p.y + m[1][2] * p.z + m[1][3],
		m[2][0] * p.x + m[2][1] * p.y + m[2][2] * p.z + m[2][3]};
}

Vec3f transformVector(const float m[3][4], const Vec3f& v)
{
	return {m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z, m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z,
		m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z};
}

Vec3f inverseOf(const Vec3f& d)
{
	// A zero component's slab is crossed at +-infinity (the sign keeps the order).
	const auto inv = [](float c) { return std::fabs(c) > 1e-30f ? 1.0f / c : std::copysign(1e30f, c); };
	return {inv(d.x), inv(d.y), inv(d.z)};
}

// Row-vector world (p' = p * M) to the shaders' world-to-mesh rows: the
// affine inverse, mesh = R^-T ... written out as rows over world coordinates.
bool worldToMesh(const Mat4& world, float out[3][4])
{
	// p_world = p_mesh * A + t, A the upper 3x3 (rows = images of the axes).
	const float a[3][3] = {{world.at(0, 0), world.at(0, 1), world.at(0, 2)}, {world.at(1, 0), world.at(1, 1), world.at(1, 2)},
		{world.at(2, 0), world.at(2, 1), world.at(2, 2)}};
	const float det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
		a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
	if (std::fabs(det) < 1e-20f) {
		return false;
	}
	const float d = 1.0f / det;
	float inv[3][3]; // A^-1
	inv[0][0] = (a[1][1] * a[2][2] - a[1][2] * a[2][1]) * d;
	inv[0][1] = (a[0][2] * a[2][1] - a[0][1] * a[2][2]) * d;
	inv[0][2] = (a[0][1] * a[1][2] - a[0][2] * a[1][1]) * d;
	inv[1][0] = (a[1][2] * a[2][0] - a[1][0] * a[2][2]) * d;
	inv[1][1] = (a[0][0] * a[2][2] - a[0][2] * a[2][0]) * d;
	inv[1][2] = (a[0][2] * a[1][0] - a[0][0] * a[1][2]) * d;
	inv[2][0] = (a[1][0] * a[2][1] - a[1][1] * a[2][0]) * d;
	inv[2][1] = (a[0][1] * a[2][0] - a[0][0] * a[2][1]) * d;
	inv[2][2] = (a[0][0] * a[1][1] - a[0][1] * a[1][0]) * d;
	// p_mesh = (p_world - t) * A^-1, so mesh axis j = sum_i (p_world_i - t_i) inv[i][j].
	const float t[3] = {world.at(3, 0), world.at(3, 1), world.at(3, 2)};
	for (int j = 0; j < 3; ++j) {
		out[j][0] = inv[0][j];
		out[j][1] = inv[1][j];
		out[j][2] = inv[2][j];
		out[j][3] = -(t[0] * inv[0][j] + t[1] * inv[1][j] + t[2] * inv[2][j]);
	}
	return true;
}

Vec3f placePoint(const Mat4& m, const Vec3f& p)
{
	return {p.x * m.at(0, 0) + p.y * m.at(1, 0) + p.z * m.at(2, 0) + m.at(3, 0),
		p.x * m.at(0, 1) + p.y * m.at(1, 1) + p.z * m.at(2, 1) + m.at(3, 1),
		p.x * m.at(0, 2) + p.y * m.at(1, 2) + p.z * m.at(2, 2) + m.at(3, 2)};
}

// A tree's SAH cost: every node's area, a leaf's times its count, against
// the root's.
float sahCost(const std::vector<BvhNode>& nodes)
{
	const auto area = [](const BvhNode& n) {
		const float x = n.max[0] - n.min[0], y = n.max[1] - n.min[1], z = n.max[2] - n.min[2];
		return x * y + y * z + z * x;
	};
	float sum = 0;
	for (const BvhNode& n : nodes) {
		sum += area(n) * (n.count == 0 ? 1.0f : static_cast<float>(n.count));
	}
	const float root = nodes.empty() ? 0.0f : area(nodes[0]);
	return root > 0 ? sum / root : 0.0f;
}

// Each node's box grown again from its leaves up (a node's children come
// after it, so from the last node back); `leaf(i)` is primitive i's box.
template <class LeafBox>
void refitNodes(std::vector<BvhNode>& nodes, const LeafBox& leaf)
{
	for (size_t n = nodes.size(); n-- > 0;) {
		BvhNode& node = nodes[n];
		Aabb box;
		if (node.count == 0) {
			for (uint32_t c = node.first; c < node.first + 2; ++c) {
				box.grow(Vec3f {nodes[c].min[0], nodes[c].min[1], nodes[c].min[2]});
				box.grow(Vec3f {nodes[c].max[0], nodes[c].max[1], nodes[c].max[2]});
			}
		} else {
			for (uint32_t i = node.first; i < node.first + node.count; ++i) {
				box.grow(leaf(i));
			}
		}
		store(node, box);
	}
}

} // namespace

void Aabb::grow(const Vec3f& p)
{
	min = minOf(min, p);
	max = maxOf(max, p);
}

void Aabb::grow(const Aabb& b)
{
	min = minOf(min, b.min);
	max = maxOf(max, b.max);
}

float Aabb::halfArea() const
{
	if (!valid()) {
		return 0;
	}
	const Vec3f e = max - min;
	return e.x * e.y + e.y * e.z + e.z * e.x;
}

void buildBvh(const std::vector<Aabb>& boxes, std::vector<BvhNode>& nodes, std::vector<uint32_t>& order, uint32_t maxLeaf)
{
	constexpr int kBins = 16;
	nodes.clear();
	order.resize(boxes.size());
	for (uint32_t i = 0; i < order.size(); ++i) {
		order[i] = i;
	}
	std::vector<Vec3f> centres(boxes.size());
	for (size_t i = 0; i < boxes.size(); ++i) {
		centres[i] = boxes[i].centre();
	}
	nodes.reserve(boxes.empty() ? 1 : boxes.size() * 2);
	nodes.push_back({});
	struct Task {
		uint32_t node, first, count;
		int depth;
	};
	std::vector<Task> tasks {{0, 0, static_cast<uint32_t>(boxes.size()), 0}};
	while (!tasks.empty()) {
		const Task task = tasks.back();
		tasks.pop_back();
		Aabb box, centreBox;
		for (uint32_t i = task.first; i < task.first + task.count; ++i) {
			box.grow(boxes[order[i]]);
			centreBox.grow(centres[order[i]]);
		}
		if (task.count == 0) {
			box.grow(Vec3f {}); // an empty tree: one leaf of nothing at the origin
		}
		store(nodes[task.node], box);
		const auto makeLeaf = [&] {
			nodes[task.node].first = task.first;
			nodes[task.node].count = task.count;
		};
		// At kMaxDepth a leaf of whatever is left: the traversal's stack
		// (kStackSize) then never runs out (a slow leaf, never a lost hit).
		if (task.count <= 1 || task.depth >= kMaxDepth) {
			makeLeaf();
			continue;
		}
		// The best split over every axis's bins (cost: the children's areas
		// times their counts, against the parent's area).
		int bestAxis = -1;
		int bestBin = 0;
		float bestCost = std::numeric_limits<float>::max();
		for (int axis = 0; axis < 3; ++axis) {
			const float lo = axisOf(centreBox.min, axis);
			const float hi = axisOf(centreBox.max, axis);
			if (hi - lo < 1e-9f) {
				continue;
			}
			std::array<Aabb, kBins> binBoxes;
			std::array<uint32_t, kBins> binCounts {};
			const float scale = kBins / (hi - lo);
			for (uint32_t i = task.first; i < task.first + task.count; ++i) {
				const int b = std::min(kBins - 1, static_cast<int>((axisOf(centres[order[i]], axis) - lo) * scale));
				binBoxes[static_cast<size_t>(b)].grow(boxes[order[i]]);
				++binCounts[static_cast<size_t>(b)];
			}
			std::array<float, kBins - 1> leftArea {}, rightArea {};
			std::array<uint32_t, kBins - 1> leftCount {}, rightCount {};
			Aabb left, right;
			uint32_t l = 0, r = 0;
			for (int i = 0; i < kBins - 1; ++i) {
				left.grow(binBoxes[static_cast<size_t>(i)]);
				l += binCounts[static_cast<size_t>(i)];
				leftArea[static_cast<size_t>(i)] = left.halfArea();
				leftCount[static_cast<size_t>(i)] = l;
				right.grow(binBoxes[static_cast<size_t>(kBins - 1 - i)]);
				r += binCounts[static_cast<size_t>(kBins - 1 - i)];
				rightArea[static_cast<size_t>(kBins - 2 - i)] = right.halfArea();
				rightCount[static_cast<size_t>(kBins - 2 - i)] = r;
			}
			for (int i = 0; i < kBins - 1; ++i) {
				const size_t s = static_cast<size_t>(i);
				if (leftCount[s] == 0 || rightCount[s] == 0) {
					continue;
				}
				const float cost = leftArea[s] * static_cast<float>(leftCount[s]) + rightArea[s] * static_cast<float>(rightCount[s]);
				if (cost < bestCost) {
					bestCost = cost;
					bestAxis = axis;
					bestBin = i;
				}
			}
		}
		const float leafCost = box.halfArea() * static_cast<float>(task.count);
		// A split costs a node visit (about a triangle test) plus the children.
		const float splitCost = box.halfArea() * 1.0f + bestCost;
		uint32_t mid = 0;
		if (bestAxis >= 0 && (task.count > maxLeaf || splitCost < leafCost)) {
			const float lo = axisOf(centreBox.min, bestAxis);
			const float scale = kBins / (axisOf(centreBox.max, bestAxis) - lo);
			const auto split = std::partition(order.begin() + task.first, order.begin() + task.first + task.count,
				[&](uint32_t i) {
					return std::min(kBins - 1, static_cast<int>((axisOf(centres[i], bestAxis) - lo) * scale)) <= bestBin;
				});
			mid = static_cast<uint32_t>(split - order.begin()) - task.first;
		} else if (task.count > maxLeaf) {
			mid = task.count / 2; // all centres in one point: halve by order
		} else {
			makeLeaf();
			continue;
		}
		if (mid == 0 || mid == task.count) {
			mid = task.count / 2;
		}
		const uint32_t left = static_cast<uint32_t>(nodes.size());
		nodes.push_back({});
		nodes.push_back({});
		nodes[task.node].first = left;
		nodes[task.node].count = 0;
		tasks.push_back({left + 1, task.first + mid, task.count - mid, task.depth + 1});
		tasks.push_back({left, task.first, mid, task.depth + 1});
	}
}

std::shared_ptr<const Blas> buildBlas(const MeshInput& mesh)
{
	auto blas = std::make_shared<Blas>();
	std::vector<Aabb> boxes;
	std::vector<Triangle> tris;
	for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
		const uint32_t a = mesh.indices[i], b = mesh.indices[i + 1], c = mesh.indices[i + 2];
		if (a >= mesh.positions.size() || b >= mesh.positions.size() || c >= mesh.positions.size()) {
			continue;
		}
		const Vec3f p0 = mesh.positions[a], p1 = mesh.positions[b], p2 = mesh.positions[c];
		const Vec3f n = cross(p1 - p0, p2 - p0);
		if (dot(n, n) <= 0) {
			continue; // degenerate: never hit
		}
		Aabb box;
		box.grow(p0);
		box.grow(p1);
		box.grow(p2);
		boxes.push_back(box);
		const Vec3f e1 = p1 - p0, e2 = p2 - p0;
		tris.push_back({{p0.x, p0.y, p0.z, 0}, {e1.x, e1.y, e1.z, 0}, {e2.x, e2.y, e2.z, 0}});
	}
	std::vector<uint32_t> order;
	buildBvh(boxes, blas->nodes, order, 4);
	blas->triangles.reserve(tris.size());
	for (uint32_t i : order) {
		blas->triangles.push_back(tris[i]);
	}
	return blas;
}

uint32_t Scene::Builder::addBlas(std::shared_ptr<const Blas> blas, bool keep)
{
	m_meshes.push_back(blas ? std::move(blas) : std::make_shared<const Blas>());
	m_keep.push_back(keep);
	return static_cast<uint32_t>(m_meshes.size() - 1);
}

void Scene::Builder::addInstance(uint32_t mesh, const Mat4& world, float tMin)
{
	if (mesh < m_meshes.size()) {
		m_instances.push_back({mesh, world, tMin});
	}
}

Scene Scene::Builder::build() const
{
	Scene scene;
	scene.terrain = m_terrain;
	if (!scene.terrain.empty()) {
		scene.terrain.updateRange();
	}
	const std::vector<std::shared_ptr<const Blas>>& blases = m_meshes;
	// The instances' world boxes (each corner of the mesh box placed).
	std::vector<Aabb> boxes;
	std::vector<GpuInstance> placed;
	for (const Placed& p : m_instances) {
		const Blas& blas = *blases[p.mesh];
		if (blas.triangles.empty()) {
			continue;
		}
		GpuInstance instance {};
		if (!worldToMesh(p.world, instance.worldToMesh)) {
			continue;
		}
		instance.mesh = p.mesh;
		instance.tMin = p.tMin;
		const BvhNode& root = blas.nodes[0];
		Aabb box;
		for (int corner = 0; corner < 8; ++corner) {
			const Vec3f c {corner & 1 ? root.max[0] : root.min[0], corner & 2 ? root.max[1] : root.min[1],
				corner & 4 ? root.max[2] : root.min[2]};
			box.grow(placePoint(p.world, c));
		}
		boxes.push_back(box);
		placed.push_back(instance);
		scene.bounds.grow(box);
	}
	std::vector<uint32_t> order;
	buildBvh(boxes, scene.nodes, order, 2);
	scene.tlasNodes = static_cast<uint32_t>(scene.nodes.size());
	// The BLASes after the TLAS, their indices made absolute.
	std::vector<uint32_t> blasRoot(blases.size(), 0);
	// Only the BLASes some instance places, or kept for the moving objects.
	std::vector<bool> placedMesh(m_keep.begin(), m_keep.end());
	for (const GpuInstance& instance : placed) {
		placedMesh[instance.mesh] = true;
	}
	scene.meshRoots.assign(blases.size(), Scene::kNoRoot);
	if (placed.empty()) {
		scene.nodes.clear();
		scene.tlasNodes = 0;
	}
	for (size_t m = 0; m < blases.size(); ++m) {
		if (!placedMesh[m] || blases[m]->triangles.empty()) {
			continue;
		}
		const uint32_t nodeBase = static_cast<uint32_t>(scene.nodes.size());
		const uint32_t triBase = static_cast<uint32_t>(scene.triangles.size());
		blasRoot[m] = nodeBase;
		scene.meshRoots[m] = nodeBase;
		for (BvhNode node : blases[m]->nodes) {
			node.first += node.count == 0 ? nodeBase : triBase;
			scene.nodes.push_back(node);
		}
		scene.triangles.insert(scene.triangles.end(), blases[m]->triangles.begin(), blases[m]->triangles.end());
	}
	for (uint32_t i : order) {
		GpuInstance instance = placed[i];
		instance.blasRoot = blasRoot[instance.mesh];
		scene.instances.push_back(instance);
	}
	// The moving objects' room, empty until DynamicTlas::update fills it.
	if (m_dynamicCapacity > 0) {
		scene.dynamicCapacity = m_dynamicCapacity;
		scene.dynamicNodes = static_cast<uint32_t>(scene.nodes.size());
		scene.dynamicInstances = static_cast<uint32_t>(scene.instances.size());
		scene.nodes.resize(scene.nodes.size() + 2 * static_cast<size_t>(m_dynamicCapacity), BvhNode {});
		scene.instances.resize(scene.instances.size() + m_dynamicCapacity, GpuInstance {});
	}
	// The deformable BLASes' room: a tree over n triangles has at most
	// 2n - 1 nodes, so twice the triangles' room holds any set of them.
	if (m_deformCapacity > 0) {
		scene.deformCapacity = m_deformCapacity;
		scene.deformNodes = static_cast<uint32_t>(scene.nodes.size());
		scene.deformTriangles = static_cast<uint32_t>(scene.triangles.size());
		scene.nodes.resize(scene.nodes.size() + 2 * static_cast<size_t>(m_deformCapacity), BvhNode {});
		scene.triangles.resize(scene.triangles.size() + m_deformCapacity, Triangle {});
	}
	return scene;
}

bool Scene::allocateDeformable(uint32_t nodeCount, uint32_t triangleCount, uint32_t& nodeBase, uint32_t& triangleBase)
{
	if (nodeCount == 0 || triangleCount == 0 || deformUsedTriangles + triangleCount > deformCapacity ||
		deformUsedNodes + nodeCount > 2 * deformCapacity) {
		return false;
	}
	nodeBase = deformNodes + deformUsedNodes;
	triangleBase = deformTriangles + deformUsedTriangles;
	deformUsedNodes += nodeCount;
	deformUsedTriangles += triangleCount;
	return true;
}

uint32_t Scene::placeDeformable(const Blas& blas)
{
	const uint32_t nodeCount = static_cast<uint32_t>(blas.nodes.size());
	const uint32_t triCount = static_cast<uint32_t>(blas.triangles.size());
	uint32_t nodeBase = 0, triBase = 0;
	if (blas.empty() || deformTriangles < trianglesBase || !allocateDeformable(nodeCount, triCount, nodeBase, triBase)) {
		return kNoRoot;
	}
	for (uint32_t n = 0; n < nodeCount; ++n) {
		BvhNode node = blas.nodes[n];
		node.first += node.count == 0 ? nodeBase : triBase;
		nodes[nodeBase + n] = node;
	}
	std::copy(blas.triangles.begin(), blas.triangles.end(), triangles.begin() + (triBase - trianglesBase));
	deformedOnCpu = true;
	return nodeBase;
}

void Scene::dropStaticTriangles()
{
	const uint32_t keep = deformCapacity > 0 ? deformTriangles : trianglesBase + static_cast<uint32_t>(triangles.size());
	if (keep <= trianglesBase) {
		return;
	}
	std::vector<Triangle> room(triangles.begin() + (keep - trianglesBase), triangles.end());
	triangles = std::move(room);
	triangles.shrink_to_fit();
	trianglesBase = keep;
}

float bvhCost(const std::vector<BvhNode>& nodes)
{
	return sahCost(nodes);
}

void skinPositions(const SkinnedInput& mesh, const std::vector<Mat4>& palette, std::vector<Vec3f>& positions)
{
	positions.resize(mesh.vertices.size());
	for (size_t i = 0; i < mesh.vertices.size(); ++i) {
		const SkinVertex& v = mesh.vertices[i];
		const Vec3f a = v.bones[0] < palette.size() ? placePoint(palette[v.bones[0]], v.position) : v.position;
		const Vec3f b = v.bones[1] < palette.size() ? placePoint(palette[v.bones[1]], v.position) : v.position;
		positions[i] = a * v.weight + b * (1.0f - v.weight);
	}
}

namespace {

// The point of triangle abc nearest p (Ericson, Real-Time Collision
// Detection 5.1.5), its squared distance.
float squaredToTriangle(const Vec3f& p, const Vec3f& a, const Vec3f& b, const Vec3f& c)
{
	const Vec3f ab = b - a, ac = c - a, ap = p - a;
	const float d1 = dot(ab, ap), d2 = dot(ac, ap);
	const auto squared = [&](const Vec3f& q) { return dot(p - q, p - q); };
	if (d1 <= 0 && d2 <= 0) return squared(a);
	const Vec3f bp = p - b;
	const float d3 = dot(ab, bp), d4 = dot(ac, bp);
	if (d3 >= 0 && d4 <= d3) return squared(b);
	const float vc = d1 * d4 - d3 * d2;
	if (vc <= 0 && d1 >= 0 && d3 <= 0) return squared(a + ab * (d1 / (d1 - d3)));
	const Vec3f cp = p - c;
	const float d5 = dot(ab, cp), d6 = dot(ac, cp);
	if (d6 >= 0 && d5 <= d6) return squared(c);
	const float vb = d5 * d2 - d1 * d6;
	if (vb <= 0 && d2 >= 0 && d6 <= 0) return squared(a + ac * (d2 / (d2 - d6)));
	const float va = d3 * d6 - d5 * d4;
	if (va <= 0 && d4 - d3 >= 0 && d5 - d6 >= 0) return squared(b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6))));
	const float denom = 1.0f / (va + vb + vc);
	return squared(a + ab * (vb * denom) + ac * (vc * denom));
}

float squaredToBox(const Vec3f& p, const BvhNode& n)
{
	const float x = std::max({n.min[0] - p.x, 0.0f, p.x - n.max[0]});
	const float y = std::max({n.min[1] - p.y, 0.0f, p.y - n.max[1]});
	const float z = std::max({n.min[2] - p.z, 0.0f, p.z - n.max[2]});
	return x * x + y * y + z * z;
}

} // namespace

float lodSlack(const SkinnedInput& drawn, const SkinnedInput& traced)
{
	MeshInput bind;
	for (const SkinVertex& v : drawn.vertices) {
		bind.positions.push_back(v.position);
	}
	bind.indices = drawn.indices;
	const std::shared_ptr<const Blas> tree = buildBlas(bind);
	if (!tree || tree->empty()) {
		return 0;
	}
	// The nearest drawn triangle's squared distance, the nearer child first.
	const auto nearest = [&](const Vec3f& p) {
		float best = std::numeric_limits<float>::max();
		uint32_t stack[64];
		int top = 0;
		stack[top++] = 0;
		while (top > 0) {
			const BvhNode& n = tree->nodes[stack[--top]];
			if (squaredToBox(p, n) >= best) {
				continue;
			}
			if (n.count == 0) {
				const float a = squaredToBox(p, tree->nodes[n.first]), b = squaredToBox(p, tree->nodes[n.first + 1]);
				if (top + 2 > 64) continue; // deeper than the builder makes
				stack[top++] = a < b ? n.first + 1 : n.first;
				stack[top++] = a < b ? n.first : n.first + 1;
				continue;
			}
			for (uint32_t i = n.first; i < n.first + n.count; ++i) {
				const Triangle& t = tree->triangles[i];
				const Vec3f v0 {t.v0[0], t.v0[1], t.v0[2]};
				best = std::min(best, squaredToTriangle(p, v0, v0 + Vec3f {t.e1[0], t.e1[1], t.e1[2]},
										  v0 + Vec3f {t.e2[0], t.e2[1], t.e2[2]}));
			}
		}
		return best;
	};
	float worst = 0;
	for (size_t i = 0; i + 2 < traced.indices.size(); i += 3) {
		if (traced.indices[i] >= traced.vertices.size() || traced.indices[i + 1] >= traced.vertices.size() ||
			traced.indices[i + 2] >= traced.vertices.size()) {
			continue;
		}
		const Vec3f a = traced.vertices[traced.indices[i]].position, b = traced.vertices[traced.indices[i + 1]].position,
					c = traced.vertices[traced.indices[i + 2]].position;
		for (const Vec3f& p : {a, b, c, (a + b) * 0.5f, (b + c) * 0.5f, (c + a) * 0.5f, (a + b + c) * (1.0f / 3)}) {
			worst = std::max(worst, nearest(p));
		}
	}
	return std::sqrt(worst);
}

std::shared_ptr<const DeformTopology> buildDeformTopology(SkinnedInput mesh, float slack)
{
	auto topology = std::make_shared<DeformTopology>();
	DeformTopology& t = *topology;
	t.slack = slack;
	// Triangles whose corners all exist (a bad index would make a stray one).
	std::vector<uint32_t> kept;
	for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
		if (mesh.indices[i] < mesh.vertices.size() && mesh.indices[i + 1] < mesh.vertices.size() &&
			mesh.indices[i + 2] < mesh.vertices.size()) {
			kept.insert(kept.end(), {mesh.indices[i], mesh.indices[i + 1], mesh.indices[i + 2]});
		}
	}
	mesh.indices = std::move(kept);
	for (const SkinVertex& v : mesh.vertices) {
		t.paletteSize = std::max<uint32_t>(t.paletteSize, std::max<uint32_t>(v.bones[0], v.bones[1]) + 1u);
	}
	t.boneBoxes.assign(t.paletteSize, Aabb {});
	for (const SkinVertex& v : mesh.vertices) {
		t.boneBoxes[v.bones[0]].grow(v.position);
		t.boneBoxes[v.bones[1]].grow(v.position);
	}
	const size_t count = mesh.indices.size() / 3;
	std::vector<Aabb> boxes(count);
	for (size_t i = 0; i < count; ++i) {
		for (int c = 0; c < 3; ++c) {
			boxes[i].grow(mesh.vertices[mesh.indices[i * 3 + static_cast<size_t>(c)]].position);
		}
	}
	t.mesh = std::move(mesh);
	if (count == 0) {
		return topology;
	}
	buildBvh(boxes, t.nodes, t.leafTriangles, 4);
	t.builtCost = sahCost(t.nodes);
	// Each node's depth (children after their parent), then the interior
	// ones grouped by depth, the deepest first.
	std::vector<uint32_t> depth(t.nodes.size(), 0);
	uint32_t deepest = 0;
	for (size_t n = 0; n < t.nodes.size(); ++n) {
		if (t.nodes[n].count == 0) {
			depth[t.nodes[n].first] = depth[t.nodes[n].first + 1] = depth[n] + 1;
			deepest = std::max(deepest, depth[n]);
		}
	}
	for (uint32_t d = deepest + 1; d-- > 0;) {
		t.levelStarts.push_back(static_cast<uint32_t>(t.levels.size()));
		for (size_t n = 0; n < t.nodes.size(); ++n) {
			if (t.nodes[n].count == 0 && depth[n] == d) {
				t.levels.push_back(static_cast<uint32_t>(n));
			}
		}
	}
	t.levelStarts.push_back(static_cast<uint32_t>(t.levels.size()));
	return topology;
}

void deformBlas(const DeformTopology& topology, const std::vector<Mat4>& palette, Blas& out)
{
	std::vector<Vec3f> positions;
	skinPositions(topology.mesh, palette, positions);
	const std::vector<uint32_t>& indices = topology.mesh.indices;
	out.nodes = topology.nodes;
	out.triangles.resize(topology.leafTriangles.size());
	std::vector<Aabb> boxes(topology.leafTriangles.size());
	for (size_t slot = 0; slot < topology.leafTriangles.size(); ++slot) {
		const size_t t = topology.leafTriangles[slot];
		const Vec3f p0 = positions[indices[t * 3]], p1 = positions[indices[t * 3 + 1]], p2 = positions[indices[t * 3 + 2]];
		const Vec3f e1 = p1 - p0, e2 = p2 - p0;
		out.triangles[slot] = {{p0.x, p0.y, p0.z, 0}, {e1.x, e1.y, e1.z, 0}, {e2.x, e2.y, e2.z, 0}};
		boxes[slot].grow(p0);
		boxes[slot].grow(p1);
		boxes[slot].grow(p2);
	}
	refitNodes(out.nodes, [&](uint32_t slot) { return boxes[slot]; });
}

Aabb posedBounds(const DeformTopology& topology, const std::vector<Mat4>& palette)
{
	Aabb box;
	for (size_t b = 0; b < topology.boneBoxes.size(); ++b) {
		const Aabb& local = topology.boneBoxes[b];
		if (!local.valid()) {
			continue;
		}
		for (int corner = 0; corner < 8; ++corner) {
			const Vec3f c {corner & 1 ? local.max.x : local.min.x, corner & 2 ? local.max.y : local.min.y,
				corner & 4 ? local.max.z : local.min.z};
			box.grow(b < palette.size() ? placePoint(palette[b], c) : c);
		}
	}
	return box;
}

Aabb placedBox(const Aabb& local, const Mat4& world)
{
	Aabb box;
	for (int corner = 0; corner < 8; ++corner) {
		box.grow(placePoint(world, {corner & 1 ? local.max.x : local.min.x, corner & 2 ? local.max.y : local.min.y,
			corner & 4 ? local.max.z : local.min.z}));
	}
	return box;
}

bool Scene::meshBox(uint32_t mesh, Aabb& box) const
{
	if (mesh >= meshRoots.size() || meshRoots[mesh] == kNoRoot) {
		return false;
	}
	box = nodeBounds(meshRoots[mesh]);
	return box.valid();
}

DynamicStats DynamicTlas::update(Scene& scene, const std::vector<DynamicInstance>& objects)
{
	DynamicStats stats;
	// The objects that can be placed, their instances and world boxes.
	std::vector<GpuInstance> placed;
	std::vector<Aabb> boxes;
	std::vector<uint64_t> meshes;
	for (const DynamicInstance& object : objects) {
		Aabb local;
		GpuInstance instance {};
		const bool deformed = object.root != Scene::kNoRoot;
		if (deformed) {
			local = object.root < scene.nodes.size() ? object.bounds : Aabb {};
		}
		if (placed.size() >= scene.dynamicCapacity || !(deformed ? local.valid() : scene.meshBox(object.mesh, local)) ||
			!worldToMesh(object.world, instance.worldToMesh)) {
			++stats.leftOut;
			continue;
		}
		instance.blasRoot = deformed ? object.root : scene.meshRoots[object.mesh];
		instance.mesh = object.mesh;
		instance.tMin = object.tMin;
		placed.push_back(instance);
		boxes.push_back(placedBox(local, object.world));
		meshes.push_back(object.key ? object.key : object.mesh);
	}
	const uint32_t count = static_cast<uint32_t>(placed.size());
	scene.dynamicCount = count;
	stats.placed = count;
	if (count == 0) {
		scene.dynamicUsedNodes = 0;
		reset();
		return stats;
	}
	bool refit = meshes == m_meshes && m_slots.size() == count && !m_nodes.empty();
	if (refit) {
		// The same objects: the tree kept, its boxes grown again.
		refitNodes(m_nodes, [&](uint32_t slot) { return boxes[m_slots[slot]]; });
		stats.cost = sahCost(m_nodes);
		refit = stats.cost <= kDynamicRebuild * m_builtCost;
	}
	if (!refit) {
		buildBvh(boxes, m_nodes, m_slots, 2);
		m_builtCost = stats.cost = sahCost(m_nodes);
		m_meshes = std::move(meshes);
		stats.rebuilt = true;
	}
	stats.builtCost = m_builtCost;
	// Into the room, the indices made absolute.
	for (size_t n = 0; n < m_nodes.size(); ++n) {
		BvhNode node = m_nodes[n];
		node.first += node.count == 0 ? scene.dynamicNodes : scene.dynamicInstances;
		scene.nodes[scene.dynamicNodes + n] = node;
	}
	for (uint32_t i = 0; i < count; ++i) {
		scene.instances[scene.dynamicInstances + i] = placed[m_slots[i]];
	}
	scene.dynamicUsedNodes = static_cast<uint32_t>(m_nodes.size());
	return stats;
}

Aabb Scene::nodeBounds(uint32_t node) const
{
	Aabb box;
	if (node < nodes.size()) {
		box.grow(Vec3f {nodes[node].min[0], nodes[node].min[1], nodes[node].min[2]});
		box.grow(Vec3f {nodes[node].max[0], nodes[node].max[1], nodes[node].max[2]});
	}
	return box;
}

int Scene::depth(uint32_t root) const
{
	if (root >= nodes.size()) {
		return -1;
	}
	int deepest = 0;
	std::vector<std::pair<uint32_t, int>> stack {{root, 0}};
	while (!stack.empty()) {
		const auto [node, d] = stack.back();
		stack.pop_back();
		deepest = std::max(deepest, d);
		if (nodes[node].count == 0) {
			stack.push_back({nodes[node].first, d + 1});
			stack.push_back({nodes[node].first + 1, d + 1});
		}
	}
	return deepest;
}

void Heightfield::updateRange()
{
	minHeight = std::numeric_limits<float>::max();
	maxHeight = -std::numeric_limits<float>::max();
	for (float h : heights) {
		minHeight = std::min(minHeight, h);
		maxHeight = std::max(maxHeight, h);
	}
}

bool intersectHeightfield(const Heightfield& f, const Vec3f& o, const Vec3f& d, float tMin, float tMax, float& t,
	TraceStats* stats)
{
	if (f.empty()) {
		return false;
	}
	// The field's box clips the ray (a ray above every height ends here).
	BvhNode box {};
	box.min[0] = f.originX;
	box.min[1] = f.minHeight;
	box.min[2] = f.originZ;
	box.max[0] = f.originX + static_cast<float>(f.width - 1) * f.cellX;
	box.max[1] = f.maxHeight;
	box.max[2] = f.originZ + static_cast<float>(f.height - 1) * f.cellZ;
	const Vec3f inv = inverseOf(d);
	const float enter = intersectBox(box, o, inv, tMin, tMax);
	if (enter < 0) {
		return false;
	}
	// The cell the ray enters at, and the distances to the next cell edge on x and z.
	const int lastX = f.width - 2, lastZ = f.height - 2;
	const float fx = (o.x + d.x * enter - f.originX) / f.cellX, fz = (o.z + d.z * enter - f.originZ) / f.cellZ;
	int cx = std::clamp(static_cast<int>(std::floor(fx)), 0, lastX);
	int cz = std::clamp(static_cast<int>(std::floor(fz)), 0, lastZ);
	const int stepX = d.x > 0 ? 1 : d.x < 0 ? -1 : 0, stepZ = d.z > 0 ? 1 : d.z < 0 ? -1 : 0;
	const auto edge = [](float origin, float cell, int c, int step, float o1, float invD) {
		return step == 0 ? std::numeric_limits<float>::max() : (origin + static_cast<float>(c + (step > 0 ? 1 : 0)) * cell - o1) * invD;
	};
	float nextX = edge(f.originX, f.cellX, cx, stepX, o.x, inv.x), nextZ = edge(f.originZ, f.cellZ, cz, stepZ, o.z, inv.z);
	const float deltaX = stepX == 0 ? 0 : f.cellX * std::fabs(inv.x), deltaZ = stepZ == 0 ? 0 : f.cellZ * std::fabs(inv.z);
	uint64_t tested = 0;
	bool found = false;
	for (int steps = 0; steps < f.width + f.height; ++steps) {
		const float x0 = f.originX + static_cast<float>(cx) * f.cellX, z0 = f.originZ + static_cast<float>(cz) * f.cellZ;
		const Vec3f p00 {x0, f.at(cx, cz), z0}, p10 {x0 + f.cellX, f.at(cx + 1, cz), z0};
		const Vec3f p01 {x0, f.at(cx, cz + 1), z0 + f.cellZ}, p11 {x0 + f.cellX, f.at(cx + 1, cz + 1), z0 + f.cellZ};
		const Triangle a {{p00.x, p00.y, p00.z, 0}, {p10.x - p00.x, p10.y - p00.y, p10.z - p00.z, 0},
			{p01.x - p00.x, p01.y - p00.y, p01.z - p00.z, 0}};
		const Triangle b {{p11.x, p11.y, p11.z, 0}, {p01.x - p11.x, p01.y - p11.y, p01.z - p11.z, 0},
			{p10.x - p11.x, p10.y - p11.y, p10.z - p11.z, 0}};
		float th, u, v;
		tested += 2;
		if (intersectTriangle(a, o, d, tMin, tMax, th, u, v)) {
			tMax = th;
			found = true;
		}
		if (intersectTriangle(b, o, d, tMin, tMax, th, u, v)) {
			tMax = th;
			found = true;
		}
		// A cell's triangles lie over it: a hit here is nearer than any further on.
		const float leave = std::min(nextX, nextZ);
		if (found || leave >= tMax) {
			break;
		}
		if (nextX <= nextZ) {
			cx += stepX;
			nextX += deltaX;
		} else {
			cz += stepZ;
			nextZ += deltaZ;
		}
		if (cx < 0 || cx > lastX || cz < 0 || cz > lastZ) {
			break;
		}
	}
	if (stats) {
		stats->triangles += tested;
	}
	t = tMax;
	return found;
}

bool intersectTriangle(const Triangle& tri, const Vec3f& origin, const Vec3f& direction, float tMin, float tMax,
	float& t, float& u, float& v)
{
	const Vec3f e1 {tri.e1[0], tri.e1[1], tri.e1[2]};
	const Vec3f e2 {tri.e2[0], tri.e2[1], tri.e2[2]};
	const Vec3f p = cross(direction, e2);
	const float det = dot(e1, p);
	if (std::fabs(det) < 1e-12f) {
		return false; // parallel
	}
	const float inv = 1.0f / det;
	const Vec3f s = origin - Vec3f {tri.v0[0], tri.v0[1], tri.v0[2]};
	u = dot(s, p) * inv;
	if (u < 0.0f || u > 1.0f) {
		return false;
	}
	const Vec3f q = cross(s, e1);
	v = dot(direction, q) * inv;
	if (v < 0.0f || u + v > 1.0f) {
		return false;
	}
	t = dot(e2, q) * inv;
	return t > tMin && t < tMax;
}

float intersectBox(const BvhNode& node, const Vec3f& origin, const Vec3f& inverseDirection, float tMin, float tMax)
{
	const float tx0 = (node.min[0] - origin.x) * inverseDirection.x, tx1 = (node.max[0] - origin.x) * inverseDirection.x;
	const float ty0 = (node.min[1] - origin.y) * inverseDirection.y, ty1 = (node.max[1] - origin.y) * inverseDirection.y;
	const float tz0 = (node.min[2] - origin.z) * inverseDirection.z, tz1 = (node.max[2] - origin.z) * inverseDirection.z;
	const float enter = std::fmax(std::fmax(std::fmin(tx0, tx1), std::fmin(ty0, ty1)), std::fmax(std::fmin(tz0, tz1), tMin));
	const float leave = std::fmin(std::fmin(std::fmax(tx0, tx1), std::fmax(ty0, ty1)), std::fmin(std::fmax(tz0, tz1), tMax));
	return enter <= leave ? enter : -1.0f;
}

bool Scene::intersect(const Ray& ray, Hit& hit, bool anyHit, TraceStats* stats, NodeRef start, NodeRef skip, Path* path,
	bool dynamic) const
{
	hit = Hit {};
	TraceStats local;
	local.rays = 1;
	float tMax = ray.tMax;
	if (instances.empty()) {
		if (stats) {
			stats->add(local);
		}
		return false;
	}
	NodeRef current[kMaxPath];
	// A node on the stack: its box was tested by its parent (entry is where
	// the ray enters it), so a pop only checks it is still nearer than the hit.
	struct Entry {
		uint32_t node;
		int depth;
		float entry;
	};
	constexpr int kStack = kStackSize;
	// Both levels' step: a node's children, tested and pushed nearer last.
	const auto pushChildren = [&](const BvhNode& node, const Vec3f& o, const Vec3f& inv, Entry* stack, int& top, int depth,
								  uint32_t skipNode, float tMin) {
		local.nodes += 2;
		const uint32_t a = node.first, b = node.first + 1;
		const float t0 = a == skipNode ? -1.0f : intersectBox(nodes[a], o, inv, tMin, tMax);
		const float t1 = b == skipNode ? -1.0f : intersectBox(nodes[b], o, inv, tMin, tMax);
		if (top + 2 > kStack) {
			++local.overflows; // deeper than any tree the builder makes (kMaxDepth)
			return;
		}
		if (t0 >= 0 && t1 >= 0) {
			const bool firstNear = t0 <= t1;
			stack[top++] = {firstNear ? b : a, depth, firstNear ? t1 : t0};
			stack[top++] = {firstNear ? a : b, depth, firstNear ? t0 : t1};
		} else if (t0 >= 0) {
			stack[top++] = {a, depth, t0};
		} else if (t1 >= 0) {
			stack[top++] = {b, depth, t1};
		}
	};
	// One instance's BLAS from `root` (a node of it), the ray in its space.
	const auto traceBlas = [&](uint32_t instanceIndex, uint32_t root, int depth) -> bool {
		const GpuInstance& instance = instances[instanceIndex];
		const Vec3f o = transformPoint(instance.worldToMesh, ray.origin);
		const Vec3f d = transformVector(instance.worldToMesh, ray.direction);
		const Vec3f inv = inverseOf(d);
		const uint32_t skipNode = skip.instance == instanceIndex ? skip.node : 0xffffffffu;
		if (root == skipNode) {
			return false;
		}
		// The nearest hit it takes (GpuInstance::tMin): t is the same
		// parameter in mesh space (o and d transformed alike).
		const float tMin = std::max(ray.tMin, instance.tMin);
		++local.nodes;
		const float rootEntry = intersectBox(nodes[root], o, inv, tMin, tMax);
		if (rootEntry < 0) {
			return false;
		}
		Entry stack[kStack];
		int top = 0;
		stack[top++] = {root, depth, rootEntry};
		while (top > 0) {
			const Entry e = stack[--top];
			if (e.entry > tMax) {
				continue;
			}
			const BvhNode& node = nodes[e.node];
			if (e.depth < kMaxPath) {
				current[e.depth] = {instanceIndex, e.node};
			}
			if (node.count == 0) {
				pushChildren(node, o, inv, stack, top, e.depth + 1, skipNode, tMin);
				continue;
			}
			for (uint32_t i = node.first; i < node.first + node.count; ++i) {
				if (i < trianglesBase) {
					continue; // dropped (dropStaticTriangles)
				}
				++local.triangles;
				float t, u, v;
				if (intersectTriangle(triangles[i - trianglesBase], o, d, tMin, tMax, t, u, v)) {
					tMax = t;
					hit = {true, t, instanceIndex, i, u, v};
					if (path) {
						path->length = std::min(e.depth + 1, kMaxPath);
						std::copy(current, current + path->length, path->nodes);
					}
					if (anyHit) {
						return true;
					}
				}
			}
		}
		return false;
	};
	// A TLAS from `root`, leaving out `skipNode`'s subtree; true to stop.
	const auto traceTlas = [&](uint32_t root, uint32_t skipNode) -> bool {
		const Vec3f inv = inverseOf(ray.direction);
		++local.nodes;
		const float rootEntry = intersectBox(nodes[root], ray.origin, inv, ray.tMin, tMax);
		Entry stack[kStack];
		int top = 0;
		if (rootEntry >= 0) {
			stack[top++] = {root, 0, rootEntry};
		}
		while (top > 0) {
			const Entry e = stack[--top];
			if (e.entry > tMax) {
				continue;
			}
			const BvhNode& node = nodes[e.node];
			if (e.depth < kMaxPath) {
				current[e.depth] = {kTlas, e.node};
			}
			if (node.count == 0) {
				pushChildren(node, ray.origin, inv, stack, top, e.depth + 1, skipNode, ray.tMin);
				continue;
			}
			for (uint32_t i = node.first; i < node.first + node.count; ++i) {
				if (traceBlas(i, instances[i].blasRoot, e.depth + 1)) {
					return true;
				}
			}
		}
		return false;
	};
	bool done = false;
	if (start.instance != kTlas) {
		if (start.instance < instances.size()) {
			done = traceBlas(start.instance, start.node, 0);
		}
	} else if (start.node < tlasNodes && start != skip) {
		done = traceTlas(start.node, skip.instance == kTlas ? skip.node : 0xffffffffu);
	}
	if (!done && dynamic && dynamicCount > 0) {
		const bool before = hit.hit;
		const uint32_t instance = hit.instance;
		traceTlas(dynamicNodes, 0xffffffffu);
		if (path && hit.hit && (!before || hit.instance != instance) && hit.instance >= dynamicInstances) {
			path->length = 0; // a moving object's: not BMA's
		}
	}
	if (stats) {
		stats->add(local);
	}
	return hit.hit;
}

} // namespace dice::hfe::render::rt
