// The bots' navigation mesh: .qtr/.clb parsing, locating points and path
// finding on a small synthetic mesh, then a real level's Infantry mesh when
// $BF2142_GAME_DIR is set.
#include "AI/MineZones.h"
#include "AI/NavMesh.h"
#include "AI/PathFollower.h"
#include "IO/File/ZipArchive.h"
#include "TestMain.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <map>
#include <string>

using namespace dice::hfe;
using ai::Vec3;

namespace {

void put32(std::vector<uint8_t>& out, uint32_t v)
{
	for (int i = 0; i < 4; ++i) {
		out.push_back(static_cast<uint8_t>(v >> (8 * i)));
	}
}

void put16(std::vector<uint8_t>& out, uint16_t v)
{
	out.push_back(static_cast<uint8_t>(v));
	out.push_back(static_cast<uint8_t>(v >> 8));
}

void putF(std::vector<uint8_t>& out, float f)
{
	uint32_t v;
	std::memcpy(&v, &f, 4);
	put32(out, v);
}

void putVec3(std::vector<uint8_t>& out, const Vec3& v)
{
	putF(out, v.x);
	putF(out, v.y);
	putF(out, v.z);
}

// Writes a mesh the way the level tool did.
std::vector<uint8_t> writeQtr(const ai::NavMesh& m)
{
	std::vector<uint8_t> out;
	put32(out, 1);
	put32(out, 3);
	putF(out, m.minX);
	putF(out, m.minZ);
	putF(out, m.maxX);
	putF(out, m.maxZ);
	putF(out, m.rootSize);
	put32(out, static_cast<uint32_t>(m.nodes.size()));
	for (const ai::QuadNode& n : m.nodes) {
		for (uint32_t c : n.children) {
			put32(out, n.leaf ? 0xcdcdcdcd : c);
		}
		out.push_back(n.leaf);
		out.push_back(n.polygonCount);
		out.push_back(0xcd);
		out.push_back(0xcd);
		put32(out, n.firstPolygon);
	}
	put32(out, static_cast<uint32_t>(m.polygons.size()));
	for (const ai::Polygon& p : m.polygons) {
		out.push_back(p.vertexCount);
		out.push_back(p.costClass);
		put16(out, p.cluster);
		put32(out, p.firstEdge);
		putVec3(out, p.normal);
	}
	put32(out, static_cast<uint32_t>(m.leafPolygons.size()));
	for (uint32_t v : m.leafPolygons) {
		put32(out, v);
	}
	put32(out, static_cast<uint32_t>(m.vertices.size()));
	for (const Vec3& v : m.vertices) {
		putVec3(out, v);
	}
	put32(out, static_cast<uint32_t>(m.edgeVertices.size()));
	for (uint32_t v : m.edgeVertices) {
		put32(out, v);
	}
	put32(out, static_cast<uint32_t>(m.edgeNeighbours.size()));
	for (int32_t v : m.edgeNeighbours) {
		put32(out, static_cast<uint32_t>(v));
	}
	return out;
}

std::vector<uint8_t> writeClb(const ai::NavMesh& m)
{
	std::vector<uint8_t> out;
	put32(out, 5);
	put32(out, static_cast<uint32_t>(m.clusters.size()));
	for (const ai::Cluster& c : m.clusters) {
		put32(out, c.firstPolygon);
		put32(out, c.polygonCount);
		put16(out, c.firstLink);
		put16(out, c.linkCount);
		put16(out, c.firstDistance);
		out.push_back(0xcd); // "open", left uninitialised by the tool
		out.push_back(0xcd);
	}
	put32(out, static_cast<uint32_t>(m.clusterPolygons.size()));
	for (uint32_t v : m.clusterPolygons) {
		put32(out, v);
	}
	put32(out, static_cast<uint32_t>(m.links.size()));
	for (const ai::ClusterLink& l : m.links) {
		putVec3(out, l.position);
		put16(out, l.targetCluster);
		put16(out, 0xcdcd);
		put32(out, l.polygon);
	}
	put32(out, static_cast<uint32_t>(m.linkDistances.size()));
	for (float d : m.linkDistances) {
		putF(out, d);
	}
	return out;
}

constexpr int kWidth = 9, kDepth = 5;

// A flat 9 x 5 m floor at y = 0 of two triangles per square metre, in
// three clusters of three columns each. Column 4 is blocked (cost class 0)
// except its top row, so paths along z = 0.5 must go round.
ai::NavMesh buildGrid()
{
	ai::NavMesh m;
	m.minX = 0;
	m.minZ = 0;
	m.maxX = kWidth;
	m.maxZ = kDepth;
	m.rootSize = kWidth;
	for (int z = 0; z <= kDepth; ++z) {
		for (int x = 0; x <= kWidth; ++x) {
			m.vertices.push_back({float(x), 0, float(z)});
		}
	}
	auto vid = [](int x, int z) { return static_cast<uint32_t>(z * (kWidth + 1) + x); };
	std::vector<std::array<uint32_t, 3>> triangles;
	for (int z = 0; z < kDepth; ++z) {
		for (int x = 0; x < kWidth; ++x) {
			// Clockwise seen from above, like the shipped data.
			triangles.push_back({vid(x, z), vid(x, z + 1), vid(x + 1, z + 1)});
			triangles.push_back({vid(x, z), vid(x + 1, z + 1), vid(x + 1, z)});
			for (int t = 0; t < 2; ++t) {
				ai::Polygon p;
				p.vertexCount = 3;
				p.costClass = (x == 4 && z < kDepth - 1) ? 0 : 1;
				p.cluster = static_cast<uint16_t>(x / 3);
				p.firstEdge = static_cast<uint32_t>(m.edgeVertices.size() + t * 3);
				p.normal = {0, 1, 0};
				m.polygons.push_back(p);
			}
			for (int t = 0; t < 2; ++t) {
				for (uint32_t v : triangles[triangles.size() - 2 + t]) {
					m.edgeVertices.push_back(v);
				}
			}
		}
	}
	// Neighbours over shared edges.
	std::map<std::pair<uint32_t, uint32_t>, std::vector<uint32_t>> edges;
	for (uint32_t p = 0; p < triangles.size(); ++p) {
		for (int k = 0; k < 3; ++k) {
			const uint32_t a = triangles[p][k], b = triangles[p][(k + 1) % 3];
			edges[{std::min(a, b), std::max(a, b)}].push_back(p);
		}
	}
	for (uint32_t p = 0; p < triangles.size(); ++p) {
		for (int k = 0; k < 3; ++k) {
			const uint32_t a = triangles[p][k], b = triangles[p][(k + 1) % 3];
			int32_t other = -1;
			for (uint32_t q : edges[{std::min(a, b), std::max(a, b)}]) {
				if (q != p) {
					other = static_cast<int32_t>(q);
				}
			}
			m.edgeNeighbours.push_back(other);
		}
	}
	// A root with four leaf quarters; each leaf lists every polygon (more
	// than needed, which the lookup tolerates).
	m.nodes.resize(5);
	m.nodes[0].children = {1, 2, 3, 4};
	for (int i = 1; i <= 4; ++i) {
		m.nodes[i].leaf = true;
		m.nodes[i].polygonCount = static_cast<uint8_t>(m.polygons.size());
		m.nodes[i].firstPolygon = static_cast<uint32_t>(m.leafPolygons.size());
		for (uint32_t p = 0; p < m.polygons.size(); ++p) {
			m.leafPolygons.push_back(p);
		}
	}
	// Clusters: polygons by cluster, a link each way at every cluster border
	// (on the top row, z = 4..5, the way round the blocked column).
	for (uint16_t c = 0; c < 3; ++c) {
		ai::Cluster cl;
		cl.firstPolygon = static_cast<uint32_t>(m.clusterPolygons.size());
		for (uint32_t p = 0; p < m.polygons.size(); ++p) {
			if (m.polygons[p].cluster == c) {
				m.clusterPolygons.push_back(p);
			}
		}
		cl.polygonCount = static_cast<uint32_t>(m.clusterPolygons.size()) - cl.firstPolygon;
		cl.firstLink = static_cast<uint16_t>(m.links.size());
		cl.firstDistance = static_cast<uint16_t>(m.linkDistances.size());
		// The border polygon: the lower-right triangle of the square left of
		// the border, top row.
		auto border = [&](int x) { return static_cast<uint32_t>(((kDepth - 1) * kWidth + x) * 2 + 1); };
		if (c > 0) {
			m.links.push_back({{float(c * 3), 0, kDepth - 0.5f}, uint16_t(c - 1), border(c * 3 - 1)});
		}
		if (c < 2) {
			m.links.push_back({{float(c * 3 + 3), 0, kDepth - 0.5f}, uint16_t(c + 1), border(c * 3 + 2)});
		}
		cl.linkCount = static_cast<uint16_t>(m.links.size()) - cl.firstLink;
		if (cl.linkCount == 2) {
			m.linkDistances.push_back(3.0f);
		}
		m.clusters.push_back(cl);
	}
	return m;
}

const std::filesystem::path* gameDir()
{
	static std::filesystem::path dir;
	const char* env = std::getenv("BF2142_GAME_DIR");
	if (!env) {
		return nullptr;
	}
	dir = env;
	return &dir;
}

} // namespace

TEST(NavMesh_ParsesWhatItWrites)
{
	const ai::NavMesh grid = buildGrid();
	std::string error;
	const auto mesh = ai::parseNavMesh(writeQtr(grid), writeClb(grid), &error);
	CHECK(mesh.has_value());
	if (!mesh) {
		std::fprintf(stderr, "%s\n", error.c_str());
		return;
	}
	CHECK(mesh->treeCount == 1 && mesh->version == 3 && mesh->clusterVersion == 5);
	CHECK(mesh->polygons.size() == kWidth * kDepth * 2);
	CHECK(mesh->nodes.size() == 5 && !mesh->nodes[0].leaf && mesh->nodes[1].leaf);
	CHECK(mesh->nodes[0].children[3] == 4);
	CHECK(mesh->clusters.size() == 3 && mesh->clusters[1].linkCount == 2 && mesh->clusters[1].open);
	CHECK(mesh->links[0].targetCluster == 1 && mesh->links[1].targetCluster == 0);
	CHECK(mesh->polygons[8].costClass == 0 && mesh->polygons[8].cluster == 1);
	CHECK(mesh->rootSize == kWidth);
}

TEST(NavMesh_RejectsBadFiles)
{
	const ai::NavMesh grid = buildGrid();
	std::vector<uint8_t> qtr = writeQtr(grid), clb = writeClb(grid);
	std::string error;

	std::vector<uint8_t> wrongVersion = qtr;
	wrongVersion[4] = 2;
	CHECK(!ai::parseNavMesh(wrongVersion, clb, &error));
	CHECK(error.find("version") != std::string::npos);

	std::vector<uint8_t> truncated(qtr.begin(), qtr.end() - 1);
	CHECK(!ai::parseNavMesh(truncated, clb, &error));

	std::vector<uint8_t> badClb = clb;
	badClb[0] = 4;
	CHECK(!ai::parseNavMesh(qtr, badClb, &error));

	// A neighbour index past the polygons.
	ai::NavMesh broken = grid;
	broken.edgeNeighbours[0] = 100000;
	CHECK(!ai::parseNavMesh(writeQtr(broken), clb, &error));
}

TEST(NavMesh_UnavailableClusterPortalsKeepPolygonNavigation)
{
	ai::NavMesh grid = buildGrid();
	CHECK(!grid.links.empty());
	for (auto& link : grid.links) {
		link.polygon = 0xffffffffu;
	}
	std::string error;
	const auto parsed = ai::parseNavMesh(writeQtr(grid), writeClb(grid), &error);
	CHECK(parsed.has_value());
	if (!parsed) {
		return;
	}
	CHECK(!ai::findPath(*parsed, {0.2f, 0, 0.2f}, {8.2f, 0, 4.2f}).empty());
	CHECK(ai::entryLink(*parsed, {0, 0}) == nullptr);
	grid.links.front().polygon = static_cast<uint32_t>(grid.polygons.size() + 1);
	CHECK(!ai::parseNavMesh(writeQtr(grid), writeClb(grid), &error));
}

TEST(NavMesh_FindsThePolygonUnderAPoint)
{
	const ai::NavMesh m = buildGrid();
	// (0.3, 0.6) is above the diagonal of the first square: its first triangle.
	CHECK(m.findPolygon({0.3f, 0, 0.6f}) == 0);
	CHECK(m.findPolygon({0.6f, 0, 0.3f}) == 1);
	CHECK(m.findLeaf(8.9f, 4.9f) == 4);
	CHECK(m.findLeaf(1.0f, 4.9f) == 2);
	// Up to the tolerance above the floor, up to 2 m under it.
	float offset = 0;
	CHECK(m.findPolygon({0.3f, 3.0f, 0.6f}, 5.0f, nullptr, &offset) == 0);
	CHECK(std::fabs(offset + 3.0f) < 1e-5f);
	CHECK(m.findPolygon({0.3f, 6.0f, 0.6f}) == -1);
	CHECK(m.findPolygon({0.3f, 3.0f, 0.6f}, 2.5f) == -1);
	CHECK(m.findPolygon({0.3f, -1.5f, 0.6f}) == 0);
	CHECK(m.findPolygon({0.3f, -2.5f, 0.6f}) == -1);
	// Outside the bounds.
	CHECK(m.findPolygon({-0.5f, 0, 0.5f}) == -1);
	// A blocked polygon isn't found for a profile that can't walk on it.
	const ai::CostProfile profile;
	CHECK(m.findPolygon({4.3f, 0, 0.6f}) >= 0);
	CHECK(m.findPolygon({4.3f, 0, 0.6f}, 5.0f, &profile) == -1);
}

TEST(NavMesh_LinkDistancesAreAnUpperTriangle)
{
	ai::NavMesh m;
	ai::Cluster c;
	c.linkCount = 4;
	c.firstDistance = 1;
	m.clusters.push_back(c);
	m.linkDistances = {-9, 0, 1, 2, 3, 4, 5};
	CHECK(m.linkDistance(0, 0, 1) == 0);
	CHECK(m.linkDistance(0, 0, 3) == 2);
	CHECK(m.linkDistance(0, 2, 1) == 3);
	CHECK(m.linkDistance(0, 1, 3) == 4);
	CHECK(m.linkDistance(0, 3, 2) == 5);
	CHECK(m.linkDistance(0, 2, 2) == 0);
}

TEST(NavMesh_ClusterPath)
{
	const ai::NavMesh m = buildGrid();
	const Vec3 from {0.6f, 0, 0.3f}, to {8.6f, 0, 0.3f};
	const int32_t start = m.findPolygon(from), goal = m.findPolygon(to);
	CHECK(m.reverseLink(1) == 0); // cluster 0's link into 1 <-> cluster 1's first
	const auto clusters = ai::findClusterPath(m, start, from, goal, to);
	CHECK(clusters == (std::vector<uint16_t> {0, 1, 2}));
	CHECK(ai::findClusterPath(m, start, from, start, from) == (std::vector<uint16_t> {0}));
	// Closing the middle cluster cuts the way.
	ai::NavMesh closed = m;
	closed.clusters[1].open = false;
	CHECK(ai::findClusterPath(closed, start, from, goal, to).empty());
}

TEST(NavMesh_PathGoesRoundTheBlockedColumn)
{
	const ai::NavMesh m = buildGrid();
	const Vec3 from {0.6f, 0, 0.3f}, to {8.6f, 0, 0.3f};
	const int32_t start = m.findPolygon(from), goal = m.findPolygon(to);
	const auto steps = ai::findPolygonPath(m, start, from, goal, to);
	CHECK(steps.size() > 2);
	if (steps.empty()) {
		return;
	}
	CHECK(steps.front().polygon == uint32_t(start) && steps.front().position == from);
	CHECK(steps.back().polygon == uint32_t(goal));
	bool adjacent = true, walkable = true, crossesTopRow = false;
	for (size_t i = 1; i < steps.size(); ++i) {
		bool found = false;
		for (uint32_t k = 0; k < 3; ++k) {
			if (m.neighbour(steps[i - 1].polygon, k) == int32_t(steps[i].polygon)) {
				found = true;
				const Vec3 mid = m.edgeMidpoint(steps[i - 1].polygon, k);
				adjacent = adjacent && mid == steps[i].position;
			}
		}
		adjacent = adjacent && found;
		walkable = walkable && m.polygons[steps[i].polygon].costClass != 0;
		const Vec3& p = steps[i].position;
		crossesTopRow = crossesTopRow || (p.x > 4 && p.x < 5 && p.z > kDepth - 1);
	}
	CHECK(adjacent);
	CHECK(walkable);
	CHECK(crossesTopRow);

	const auto points = ai::findPath(m, from, to);
	CHECK(points.size() == steps.size() + 1);
	CHECK(!points.empty() && points.front() == from && points.back() == to);
	// The detour climbs diagonally to the gap at (4.5, 4.5) and back down:
	// about 14 m against 8 m straight.
	float length = 0;
	for (size_t i = 1; i < points.size(); ++i) {
		length += ai::distance(points[i - 1], points[i]);
	}
	CHECK(length > 12 && length < 18);

	// Without the gap there is no way.
	ai::NavMesh walled = m;
	for (uint32_t i = 0; i < walled.polygons.size(); ++i) {
		if ((i / 2) % kWidth == 4) {
			walled.polygons[i].costClass = 0;
		}
	}
	CHECK(ai::findPath(walled, from, to).empty());
	// Off the mesh.
	CHECK(ai::findPath(m, {-5, 0, 0}, to).empty());
}

TEST(NavMesh_CostProfileAndSlopes)
{
	const ai::NavMesh m = buildGrid();
	const ai::CostProfile profile;
	CHECK(profile.cost(0) < 0 && profile.cost(1) == 1 && profile.cost(5) == 1000 && profile.cost(7) == 1000);
	// Making class 1 costly doesn't change reachability, only cost.
	ai::PathOptions options;
	options.profile.costs[1] = 3;
	CHECK(!ai::findPath(m, {0.6f, 0, 0.3f}, {8.6f, 0, 0.3f}, options).empty());
	options.vehicle = true;
	CHECK(!ai::findPath(m, {0.6f, 0, 0.3f}, {8.6f, 0, 0.3f}, options).empty());
	// The expansion budget ends a search.
	ai::PathOptions tight;
	tight.maxExpansions = 3;
	tight.useClusters = false;
	CHECK(ai::findPath(m, {0.6f, 0, 0.3f}, {8.6f, 0, 0.3f}, tight).empty());
}

// The real thing: minsk_coop's infantry mesh.
TEST(NavMesh_LoadsALevelAndFindsAPath)
{
	const std::filesystem::path* dir = gameDir();
	if (!dir) {
		return;
	}
	auto zip = io::ZipArchive::open((*dir / "mods/bf2142/Levels/minsk_coop/server.zip").string());
	CHECK(zip != nullptr);
	if (!zip) {
		return;
	}
	std::vector<uint8_t> qtr, clb;
	CHECK(zip->read("AIPathFinding/Infantry.qtr", qtr));
	CHECK(zip->read("AIPathFinding/Infantry.clb", clb));
	std::string error;
	const auto mesh = ai::parseNavMesh(qtr, clb, &error);
	CHECK(mesh.has_value());
	if (!mesh) {
		std::fprintf(stderr, "%s\n", error.c_str());
		return;
	}
	const ai::NavMesh& m = *mesh;
	CHECK(m.treeCount == 1);
	CHECK(m.polygons.size() > 10000 && m.vertices.size() > 10000 && m.nodes.size() > 1000);
	CHECK(m.clusters.size() > 100 && m.links.size() > 100);
	CHECK(m.minX < m.maxX && m.minZ < m.maxZ && m.rootSize >= m.maxX - m.minX);
	CHECK(m.clusterPolygons.size() == m.polygons.size());
	// Every cluster's polygons say they belong to it; links come in pairs.
	bool clustersAgree = true;
	for (uint32_t c = 0; c < m.clusters.size(); ++c) {
		for (uint32_t i = 0; i < m.clusters[c].polygonCount; ++i) {
			clustersAgree = clustersAgree && m.polygons[m.clusterPolygons[m.clusters[c].firstPolygon + i]].cluster == c;
		}
	}
	CHECK(clustersAgree);
	size_t paired = 0;
	for (uint32_t l = 0; l < m.links.size(); ++l) {
		paired += m.reverseLink(l) != 0xffff;
	}
	CHECK(paired * 100 > m.links.size() * 95);
	// Neighbours are mutual.
	bool mutual = true;
	for (uint32_t p = 0; p < m.polygons.size() && mutual; ++p) {
		for (uint32_t k = 0; k < m.polygons[p].vertexCount; ++k) {
			const int32_t q = m.neighbour(p, k);
			if (q < 0) {
				continue;
			}
			bool back = false;
			for (uint32_t j = 0; j < m.polygons[q].vertexCount; ++j) {
				back = back || m.neighbour(q, j) == int32_t(p);
			}
			mutual = mutual && back;
		}
	}
	CHECK(mutual);

	// Two walkable points far apart in one connected area: the last polygon
	// a breadth-first walk from polygon 0 reaches.
	const ai::CostProfile profile;
	uint32_t first = 0;
	while (first < m.polygons.size() && !(m.polygons[first].normal.y > 0.5f)) {
		++first;
	}
	std::vector<bool> seen(m.polygons.size(), false);
	std::deque<uint32_t> queue {first};
	seen[first] = true;
	uint32_t last = first;
	while (!queue.empty()) {
		const uint32_t p = queue.front();
		queue.pop_front();
		last = p;
		for (uint32_t k = 0; k < m.polygons[p].vertexCount; ++k) {
			const int32_t q = m.neighbour(p, k);
			if (q >= 0 && !seen[q] && profile.cost(m.polygons[q].costClass) >= 0 && m.polygons[q].normal.y > 0.5f) {
				seen[q] = true;
				queue.push_back(static_cast<uint32_t>(q));
			}
		}
	}
	const Vec3 from = m.centroid(first), to = m.centroid(last);
	const int32_t start = m.findPolygon(from, 5.0f, &profile);
	const int32_t goal = m.findPolygon(to, 5.0f, &profile);
	CHECK(start >= 0 && goal >= 0);
	CHECK(ai::distance(from, to) > 50);
	if (start < 0 || goal < 0) {
		return;
	}
	CHECK(!ai::findClusterPath(m, start, from, goal, to).empty());

	const auto steps = ai::findPolygonPath(m, start, from, goal, to);
	CHECK(!steps.empty());
	bool continuous = true;
	for (size_t i = 1; i < steps.size(); ++i) {
		bool found = false;
		for (uint32_t k = 0; k < m.polygons[steps[i - 1].polygon].vertexCount; ++k) {
			found = found || m.neighbour(steps[i - 1].polygon, k) == int32_t(steps[i].polygon);
		}
		continuous = continuous && found;
	}
	CHECK(continuous);

	const auto points = ai::findPath(m, from, to);
	CHECK(points.size() >= 2);
	if (points.size() < 2) {
		return;
	}
	CHECK(points.front() == from && points.back() == to);
	float length = 0, longest = 0;
	for (size_t i = 1; i < points.size(); ++i) {
		const float d = ai::distance(points[i - 1], points[i]);
		length += d;
		longest = std::max(longest, d);
	}
	// No jumps: consecutive waypoints lie on one polygon, and the route is
	// at least the straight line and not absurdly longer.
	CHECK(longest < 100);
	CHECK(length >= ai::distance(from, to) - 0.01f);
	CHECK(length < ai::distance(from, to) * 10);
	std::printf("NavMesh: minsk_coop infantry %zu polygons, %zu clusters; path of %zu points, %.0f m (straight %.0f m)\n",
		m.polygons.size(), m.clusters.size(), points.size(), length, ai::distance(from, to));
}

namespace {

// Each polygon's unit normal from its vertices, facing up.
void computeNormals(ai::NavMesh& m)
{
	for (uint32_t p = 0; p < m.polygons.size(); ++p) {
		const Vec3 a = m.vertex(p, 0), b = m.vertex(p, 1), c = m.vertex(p, 2);
		const Vec3 u = b - a, v = c - a;
		Vec3 n {u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x};
		const float l = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
		n = n * ((n.y < 0 ? -1.0f : 1.0f) / l);
		m.polygons[p].normal = n;
	}
}

// A corridor of `columns` x 2 squares of `size` m, two triangles a square,
// clusters of four columns linked along the upper row; the lower row of
// column `wall` is blocked (cost class 0).
ai::NavMesh buildCorridor(int columns, float size, int wall)
{
	ai::NavMesh m;
	const int rows = 2;
	m.minX = 0;
	m.minZ = 0;
	m.maxX = columns * size;
	m.maxZ = rows * size;
	m.rootSize = m.maxX;
	for (int z = 0; z <= rows; ++z) {
		for (int x = 0; x <= columns; ++x) {
			m.vertices.push_back({x * size, 0, z * size});
		}
	}
	auto vid = [columns](int x, int z) { return static_cast<uint32_t>(z * (columns + 1) + x); };
	std::vector<std::array<uint32_t, 3>> triangles;
	for (int z = 0; z < rows; ++z) {
		for (int x = 0; x < columns; ++x) {
			triangles.push_back({vid(x, z), vid(x, z + 1), vid(x + 1, z + 1)});
			triangles.push_back({vid(x, z), vid(x + 1, z + 1), vid(x + 1, z)});
			for (int t = 0; t < 2; ++t) {
				ai::Polygon p;
				p.vertexCount = 3;
				p.costClass = x == wall && z == 0 ? 0 : 1;
				p.cluster = static_cast<uint16_t>(x / 4);
				p.firstEdge = static_cast<uint32_t>(m.edgeVertices.size() + t * 3);
				p.normal = {0, 1, 0};
				m.polygons.push_back(p);
			}
			for (int t = 0; t < 2; ++t) {
				for (uint32_t v : triangles[triangles.size() - 2 + t]) {
					m.edgeVertices.push_back(v);
				}
			}
		}
	}
	std::map<std::pair<uint32_t, uint32_t>, std::vector<uint32_t>> edges;
	for (uint32_t p = 0; p < triangles.size(); ++p) {
		for (int k = 0; k < 3; ++k) {
			const uint32_t a = triangles[p][k], b = triangles[p][(k + 1) % 3];
			edges[{std::min(a, b), std::max(a, b)}].push_back(p);
		}
	}
	for (uint32_t p = 0; p < triangles.size(); ++p) {
		for (int k = 0; k < 3; ++k) {
			const uint32_t a = triangles[p][k], b = triangles[p][(k + 1) % 3];
			int32_t other = -1;
			for (uint32_t q : edges[{std::min(a, b), std::max(a, b)}]) {
				other = q != p ? static_cast<int32_t>(q) : other;
			}
			m.edgeNeighbours.push_back(other);
		}
	}
	// A root with four leaf quarters, each listing every polygon (as buildGrid).
	m.nodes.resize(5);
	m.nodes[0].children = {1, 2, 3, 4};
	for (int i = 1; i <= 4; ++i) {
		m.nodes[i].leaf = true;
		m.nodes[i].polygonCount = static_cast<uint8_t>(std::min<size_t>(m.polygons.size(), 255));
		m.nodes[i].firstPolygon = static_cast<uint32_t>(m.leafPolygons.size());
		for (uint32_t p = 0; p < m.polygons.size(); ++p) {
			m.leafPolygons.push_back(p);
		}
	}
	const int clusters = (columns + 3) / 4;
	for (int c = 0; c < clusters; ++c) {
		ai::Cluster cl;
		cl.firstPolygon = static_cast<uint32_t>(m.clusterPolygons.size());
		for (uint32_t p = 0; p < m.polygons.size(); ++p) {
			if (m.polygons[p].cluster == c) {
				m.clusterPolygons.push_back(p);
			}
		}
		cl.polygonCount = static_cast<uint32_t>(m.clusterPolygons.size()) - cl.firstPolygon;
		cl.firstLink = static_cast<uint16_t>(m.links.size());
		cl.firstDistance = static_cast<uint16_t>(m.linkDistances.size());
		// The upper row's lower-right triangle left of a border.
		auto border = [&](int x) { return static_cast<uint32_t>((columns + x) * 2 + 1); };
		if (c > 0) {
			m.links.push_back({{c * 4 * size, 0, 1.5f * size}, uint16_t(c - 1), border(c * 4 - 1)});
		}
		if (c < clusters - 1) {
			m.links.push_back({{(c * 4 + 4) * size, 0, 1.5f * size}, uint16_t(c + 1), border(c * 4 + 3)});
		}
		cl.linkCount = static_cast<uint16_t>(m.links.size()) - cl.firstLink;
		if (cl.linkCount == 2) {
			m.linkDistances.push_back(4 * size);
		}
		m.clusters.push_back(cl);
	}
	return m;
}

} // namespace

// The climb test of the mesh ray (0x1003ce50 with the map's maxSlope and
// step, 0x1003c220): a 45 degree ramp up from x = 5 on the grid's top row.
TEST(PathFollower_MeshRayRefusesASteepClimb)
{
	ai::NavMesh m = buildGrid();
	for (Vec3& v : m.vertices) {
		v.y = std::max(0.0f, v.x - 5);
	}
	for (ai::Polygon& p : m.polygons) {
		p.costClass = 1;
	}
	computeNormals(m);
	const Vec3 low {1.5f, 0, 4.5f}, high {8.5f, 3.5f, 4.5f};
	const ai::ClimbLimits steep {35 * 3.14159265f / 180, 0.35f}, gentle {50 * 3.14159265f / 180, 0.35f};
	// The slope's normal faces the way up across the ground, 45 degrees from up.
	const int32_t ramp = m.findPolygon({6.5f, 1.5f, 4.5f});
	CHECK(ramp >= 0);
	if (ramp < 0) {
		return;
	}
	CHECK(ai::steepAgainst(m.polygons[ramp].normal, high - low, steep.maxSlope));
	CHECK(!ai::steepAgainst(m.polygons[ramp].normal, low - high, steep.maxSlope)); // downhill
	CHECK(!ai::steepAgainst(m.polygons[ramp].normal, high - low, gentle.maxSlope));
	CHECK(!ai::steepAgainst({0, 1, 0}, high - low, 0.1f));
	CHECK(ai::steepAgainst({0.6f, -0.8f, 0}, {-1, 0, 0}, 1.5f)); // facing down: always
	// Without the test, or with a gentler limit, the ray climbs; with 35
	// degrees it stops where the climb begins, unless the step allows 3 m.
	CHECK(ai::meshRaycast(m, low, high, nullptr, -1));
	CHECK(ai::meshRaycast(m, low, high, nullptr, -1, nullptr, -1, 0, 0, &gentle));
	float reached = 0;
	ai::RayHit hit;
	CHECK(!ai::meshRaycast(m, low, high, nullptr, -1, &reached, -1, 0, 0, &steep, &hit));
	CHECK(hit.started && hit.point.x <= 5.5f && reached < 4.1f);
	const ai::ClimbLimits tall {steep.maxSlope, 4};
	CHECK(ai::meshRaycast(m, low, high, nullptr, -1, nullptr, -1, 0, 0, &tall));
	CHECK(ai::meshRaycast(m, high, low, nullptr, -1, nullptr, -1, 0, 0, &steep)); // down is fine
}

// The soldier's step ahead (0x10093150 -> the pathfinder's slot 0x90,
// 0x1003cb90): the point max(0.5, half the radius) towards the current
// waypoint, behind a near-vertical rise (over 85 degrees, more than
// 0.35 m), makes the follower press jump while it is moved.
// The mover's spot on the map (the courier's record, AIDLL 0x10055650 ->
// 0x100ac5f0; read by the request 0x10095fc0): found on the mesh it takes
// the polygon and the mesh's height there; off the mesh it keeps the last
// one. A request from no spot fails (a spawn off the mesh); from a kept
// spot it plans from where the mover last stood on the mesh.
TEST(PathFollower_StartsFromTheMapSpot)
{
	const ai::NavMesh m = buildGrid();
	ai::MapSpot spot;
	ai::updateMapSpot(m, spot, {-20, 1, 4.5f}, 5, nullptr); // off the mesh
	CHECK(spot.polygon == -1);
	ai::FollowerSettings settings;
	ai::PathFollower follower;
	follower.requestFrom(m, spot, {8.5f, 0, 4.5f}, settings, 0);
	CHECK(follower.planned() && follower.failed());
	ai::updateMapSpot(m, spot, {1.5f, 1.2f, 4.5f}, 5, nullptr);
	CHECK(spot.polygon >= 0 && std::fabs(spot.point.y) < 1e-4f && std::fabs(spot.point.x - 1.5f) < 1e-4f);
	const int32_t kept = spot.polygon;
	ai::updateMapSpot(m, spot, {-20, 1, 4.5f}, 5, nullptr); // walked off: the spot stays
	CHECK(spot.polygon == kept && std::fabs(spot.point.x - 1.5f) < 1e-4f);
	ai::PathFollower again;
	again.requestFrom(m, spot, {8.5f, 0, 4.5f}, settings, 0);
	CHECK(again.planned() && !again.failed() && !again.waypoints().empty());
	// The goal off the mesh fails the request first (0x100966c0).
	ai::PathFollower offGoal;
	offGoal.requestFrom(m, spot, {40, 0, 4.5f}, settings, 0);
	CHECK(offGoal.failed());
}

TEST(PathFollower_SoldierJumpsAStepAhead)
{
	ai::NavMesh m = buildGrid();
	for (Vec3& v : m.vertices) {
		v.y = std::clamp((v.x - 5) * 20, 0.0f, 20.0f); // 87 degrees from x 5 to 6
	}
	for (ai::Polygon& p : m.polygons) {
		p.costClass = 1;
	}
	computeNormals(m);
	ai::RayHit hit;
	const ai::ClimbLimits step {1.4835299f, 0.35f};
	CHECK(!ai::meshRaycast(m, {4.7f, 0, 4.5f}, {5.2f, 4, 4.5f}, nullptr, -1, nullptr, -1, 0, 0, &step, &hit));
	CHECK(hit.climbStopped);
	ai::FollowerSettings settings;
	settings.soldier = true;
	ai::PathFollower follower;
	follower.request(m, {1.5f, 0, 4.5f}, {8.5f, 20, 4.5f}, settings, 0);
	CHECK(follower.planned());
	float now = 0;
	const auto jumps = [&](const Vec3& at, float input) {
		bool jumped = false;
		for (int i = 0; i < 3; ++i) {
			now += 0.1f;
			follower.progress(at, input, now);
			jumped = follower.steer(m, at, now).jump || jumped;
		}
		return jumped;
	};
	CHECK(!jumps({2, 0, 4.5f}, 1));   // the step is farther than the point ahead
	CHECK(!jumps({4.7f, 0, 4.5f}, 0)); // not moved
	CHECK(jumps({4.7f, 0, 4.5f}, 1));
}

// Blocked for 2 s (0x10095720 -> 0x10095470): with a cluster path the
// search goes on from the bot's cluster (no new trip from the start, no
// failure); without one (a trip of 100 m or less) the move fails.
TEST(PathFollower_BlockedGoesOnFromItsCluster)
{
	const ai::NavMesh m = buildCorridor(40, 4, 20); // 160 x 8 m, ten clusters, the wall at x 80-84
	const Vec3 from {2, 0, 2}, to {158, 0, 2};
	ai::PathFollower follower;
	ai::FollowerSettings settings;
	follower.request(m, from, to, settings, 0);
	CHECK(follower.planned() && !follower.failed());
	// The segments follow the bot: with it at the start, more than ten
	// waypoints and 30 m ahead, the next one waits.
	float now = 0;
	for (int i = 0; i < 3; ++i) {
		now += 0.1f;
		CHECK(follower.steer(m, from, now).ok);
	}
	const size_t planned = follower.waypoints().size();
	CHECK(planned > 10 && follower.waypoints().back().p.x < 60);
	// Beyond the wall, out of sight of the current waypoint, in cluster 6.
	const Vec3 beyond {100, 0, 2};
	ai::PathFollower::Steer steer;
	for (int i = 0; i < 25; ++i) {
		now += 0.1f;
		steer = follower.steer(m, beyond, now);
		follower.refresh(beyond, now); // as the bot manager does after the moves
	}
	CHECK(steer.ok && !follower.failed());
	CHECK(!follower.waypoints().empty());
	bool onward = !follower.waypoints().empty();
	for (const ai::Waypoint& w : follower.waypoints()) {
		onward = onward && w.p.x > 90; // from the bot's cluster on, not back to the start
	}
	CHECK(onward);
	// A short trip has no cluster path: blocked, the move fails.
	ai::PathFollower shortTrip;
	shortTrip.request(m, from, {40, 0, 2}, settings, 0);
	CHECK(shortTrip.planned() && !shortTrip.failed());
	const Vec3 behind {90, 0, 2}; // past the wall: the waypoints can't be seen
	float t = 0;
	for (int i = 0; i < 25; ++i) {
		t += 0.1f;
		shortTrip.steer(m, behind, t);
		shortTrip.refresh(behind, t);
	}
	CHECK(shortTrip.failed());
}

// The look-ahead's reach (0x10093522..0x1009352e) is 3-D: a vehicle 19.5 m
// past its waypoint across the ground but 4.9 m above it (20.1 m) skips
// nothing; level with it, it skips ahead.
TEST(PathFollower_LookAheadReachIs3D)
{
	const ai::NavMesh m = buildCorridor(40, 4, 20);
	ai::FollowerSettings settings;
	settings.soldier = false;
	const auto skippedFrom = [&](float height) {
		ai::PathFollower follower;
		follower.request(m, {2, 0, 2}, {158, 0, 2}, settings, 0);
		follower.steer(m, {2, 0, 2}, 0.1f); // steered: due a refresh
		const size_t before = follower.current();
		const ai::Vec3 w = follower.waypoints()[before].p;
		follower.refresh({w.x + 19.5f, height, w.z}, 0.1f);
		return follower.current() > before;
	};
	CHECK(skippedFrom(0));
	CHECK(!skippedFrom(4.9f));
}

// The blocked flag (+0xda) a refresh raised holds until the reroute: its
// timer runs only while the flag is down (0x10095a22 / 0x10095a8f), so clear
// rays afterwards don't hold off the reroute from the bot's cluster. A
// follower not steered for 3 s isn't refreshed (0x10092400).
// The segment search isn't held to its clusters: 0x100962e0 hands the
// search space a set of them (0x10096514), but starting the search resets
// the space (0x100418cd -> 0x100415f0 -> 0x1003e6c0 -> 0x100bc170) and that
// clears the set's pointer (0x100bc1df) before the first expansion.
TEST(PathFollower_SegmentSearchIsNotHeldToItsClusters)
{
	ai::NavMesh m = buildCorridor(40, 4, 20); // 160 x 8 m, clusters 0-9 of 16 m linked on the upper row, a wall at x 80-84
	// The lower row of columns 1-7 (x 4-32) becomes an eleventh cluster with
	// no links: no cluster path runs through it, the straight way does.
	ai::Cluster stray;
	stray.firstPolygon = static_cast<uint32_t>(m.clusterPolygons.size());
	stray.firstLink = static_cast<uint16_t>(m.links.size());
	stray.firstDistance = static_cast<uint16_t>(m.linkDistances.size());
	const uint16_t strayId = static_cast<uint16_t>(m.clusters.size());
	for (uint32_t p = 2; p < 16; ++p) { // lower row: polygon (x, t) is 2x + t
		m.polygons[p].cluster = strayId;
		m.clusterPolygons.push_back(p);
	}
	stray.polygonCount = 14;
	m.clusters.push_back(stray);
	ai::PathFollower follower;
	follower.request(m, {2, 0, 1}, {150, 0, 2}, ai::FollowerSettings(), 0);
	CHECK(follower.planned() && !follower.failed());
	bool crosses = false;
	for (const ai::Waypoint& w : follower.waypoints()) {
		crosses = crosses || (w.polygon >= 0 && m.polygons[static_cast<size_t>(w.polygon)].cluster == strayId);
	}
	CHECK(crosses); // held to clusters 0-2 it would climb to the upper row in column 0
}

TEST(PathFollower_BlockedFlagHoldsUntilTheReroute)
{
	const ai::NavMesh m = buildCorridor(40, 4, 20);
	ai::FollowerSettings settings;
	settings.soldier = false;
	ai::PathFollower follower;
	follower.request(m, {2, 0, 2}, {158, 0, 2}, settings, 0);
	CHECK(!follower.refreshDue(0)); // not steered yet
	float now = 0;
	const auto tick = [&](const Vec3& at) {
		now += 0.1f;
		follower.steer(m, at, now);
		follower.refresh(at, now);
		follower.search(at, now); // as the bot manager does after the refresh
	};
	for (int i = 0; i < 3; ++i) {
		tick({2, 0, 2});
	}
	CHECK(std::fabs(follower.waypoints().front().p.x - 2) < 1e-3f);
	tick({100, 0, 2}); // past the wall: blocked
	for (int i = 0; i < 8; ++i) {
		tick({6, 0, 2}); // in sight again
	}
	CHECK(!follower.failed() && !follower.waypoints().empty());
	CHECK(std::fabs(follower.waypoints().front().p.x - 6) < 0.01f); // planned again from where the bot is
	for (int i = 0; i < 4; ++i) {
		tick({6, 0, 2}); // the next segment's search over: none is refreshed while one runs
	}
	CHECK(!follower.searching());
	CHECK(follower.refreshDue(now + 2.9f) && !follower.refreshDue(now + 3.1f));
}

// A vehicle's searches run in the pass after the refresh (0x100c6ee0): a
// path of 100 m or less is there at the end of the frame that asked for it,
// a longer one (the cluster search first) two frames later; the driver waits.
TEST(PathFollower_VehicleSearchesAfterTheRefresh)
{
	const ai::NavMesh m = buildCorridor(40, 4, 20); // 160 x 8 m, the wall at x 80-84
	ai::FollowerSettings settings;
	settings.soldier = false;
	const auto frames = [&](const Vec3& from, const Vec3& to) {
		ai::PathFollower follower;
		ai::MapSpot spot;
		ai::updateMapSpot(m, spot, from, 5, nullptr);
		follower.requestFrom(m, spot, to, settings, 1);
		for (int frame = 0; frame < 9; ++frame) {
			const ai::PathFollower::Steer steer = follower.steer(m, from, 1 + frame / 30.0f, &spot);
			CHECK(steer.ok && steer.wait);
			CHECK(!follower.refreshDue(1 + frame / 30.0f)); // nothing to refresh yet
			follower.search(from, 1 + frame / 30.0f);
			if (!follower.searching()) {
				CHECK(!follower.waypoints().empty());
				return frame;
			}
		}
		return -1;
	};
	CHECK(frames({70, 0, 1}, {95, 0, 1}) == 0); // round the wall: no straight walk
	CHECK(frames({2, 0, 2}, {158, 0, 2}) == 2);
	// A soldier's path is there at once.
	ai::PathFollower soldier;
	ai::MapSpot spot;
	ai::updateMapSpot(m, spot, {2, 0, 2}, 5, nullptr);
	soldier.requestFrom(m, spot, {158, 0, 2}, ai::FollowerSettings(), 1);
	CHECK(!soldier.searching() && !soldier.waypoints().empty());
}

// The no-progress test in a vehicle's refresh (0x10095ae9 -> 0x10092bc0):
// the flag after 20 s of input without 4 m, down again once the input is
// gone for over 0.5 s, and the refresh stays due to do that for 3 s after
// the last steer.
TEST(PathFollower_VehicleStuckClearsItself)
{
	const ai::NavMesh m = buildCorridor(40, 4, -1);
	ai::FollowerSettings settings;
	settings.soldier = false;
	const Vec3 at {2, 0, 2}, goal {150, 0, 2};
	ai::PathFollower follower;
	follower.request(m, at, goal, settings, 100);
	float now = 100;
	const auto frame = [&](float input) {
		now += 0.1f;
		const bool ok = follower.steer(m, at, now).ok;
		if (follower.refreshDue(now)) {
			follower.refresh(at, now, input);
		}
		follower.search(at, now);
		return ok;
	};
	while (now < 119.9f) {
		CHECK(frame(1) && !follower.stuck());
	}
	while (now < 120.5f) {
		frame(1);
	}
	CHECK(follower.stuck() && follower.failed());
	const float stuckAt = now;
	CHECK(!frame(0)); // refused while the flag stands
	CHECK(follower.stuck());
	while (follower.stuck() && now < stuckAt + 5) {
		frame(0);
	}
	CHECK(now - stuckAt > 0.4f && now - stuckAt < 0.9f);
	CHECK(frame(1) && !follower.failed()); // on along the same path
	// Another 20 s from the moment it cleared, not at once.
	const float clearedAt = now;
	while (!follower.stuck() && now < clearedAt + 30) {
		frame(1);
	}
	CHECK(std::fabs(now - clearedAt - 20) < 0.7f);
	// Moved 4 m: cleared too, with the input held.
	follower.refresh({7, 0, 2}, now, 1);
	CHECK(!follower.stuck() && !follower.failed());
	// Not steered for 3 s: no refresh, the flag would stay.
	CHECK(!follower.refreshDue(now + 25));
}

// The same goal asked for again (0x10095fc0): a stuck vehicle's flag stays
// while its path stands; a new path to that goal clears it but leaves the
// 20 s clock running; another goal starts the clock. A path that can't be
// found isn't the progress test's to clear.
TEST(PathFollower_VehicleRequestKeepsTheClocks)
{
	const ai::NavMesh m = buildCorridor(40, 4, 20); // the wall at x 80-84: no straight walk past it
	ai::FollowerSettings settings;
	settings.soldier = false;
	const auto spotAt = [&](const Vec3& at) {
		ai::MapSpot spot;
		ai::updateMapSpot(m, spot, at, 5, nullptr);
		return spot;
	};
	const Vec3 at {2, 0, 2}, goal {60, 0, 2};
	const auto stuck = [&] { // a straight walk of one waypoint, 20 s without 4 m
		ai::PathFollower follower;
		follower.request(m, at, goal, settings, 100);
		follower.progress(at, 1, 100);
		follower.progress(at, 1, 121);
		CHECK(follower.waypoints().size() == 1 && follower.stuck());
		return follower;
	};
	ai::PathFollower again = stuck();
	CHECK(m.findPolygon(at) != again.waypoints()[0].polygon);
	again.requestFrom(m, spotAt(at), goal, settings, 121); // one waypoint, not on its polygon: planned anew
	CHECK(!again.stuck() && !again.failed());
	again.progress(at, 1, 121.1f);
	CHECK(again.stuck()); // the old clock
	ai::PathFollower other = stuck();
	other.requestFrom(m, spotAt(at), {64, 0, 2}, settings, 121);
	CHECK(!other.stuck());
	other.progress(at, 1, 121.1f);
	other.progress(at, 1, 140.9f);
	CHECK(!other.stuck());
	other.progress(at, 1, 141.2f);
	CHECK(other.stuck());
	// On the path of several waypoints: flag and path stand.
	ai::PathFollower standing;
	standing.request(m, at, {150, 0, 2}, settings, 100);
	standing.progress(at, 1, 100);
	standing.progress(at, 1, 121);
	const size_t count = standing.waypoints().size();
	CHECK(count > 1 && standing.stuck());
	standing.requestFrom(m, spotAt(at), {150, 0, 2}, settings, 121);
	CHECK(standing.stuck() && !standing.searching() && standing.waypoints().size() == count);
	// No path at all: input or not, it stays failed and is never refreshed.
	ai::PathFollower none;
	none.request(m, at, {400, 0, 2}, settings, 100);
	CHECK(none.failed() && !none.stuck() && !none.refreshDue(100));
	none.progress(at, 0, 110);
	CHECK(none.failed());
}

// Blocked for 0.5 s at the wheel (0x10095a55): the tick of the reroute still
// steers for the old waypoint, and at most one search follows a tick. A
// reroute without a way steers that tick for the path's first waypoint and
// the next request runs at once (0x100d13a6).
TEST(PathFollower_VehicleRerouteSteersOnThatTick)
{
	const ai::NavMesh m = buildCorridor(40, 4, 20);
	ai::FollowerSettings settings;
	settings.soldier = false;
	const Vec3 from {2, 0, 2}, beyond {100, 0, 2}; // out of sight past the wall
	ai::PathFollower follower;
	follower.request(m, from, {158, 0, 2}, settings, 1);
	float now = 1;
	int reroutes = 0;
	for (int i = 0; i < 40; ++i) {
		now += 0.1f;
		const Vec3 old = follower.current() < follower.waypoints().size() ? follower.waypoints()[follower.current()].p : Vec3 {};
		const ai::PathFollower::Steer steer = follower.steer(m, beyond, now);
		const bool standing = !follower.waypoints().empty();
		follower.refresh(beyond, now);
		follower.search(beyond, now);
		if (standing && follower.waypoints().empty()) { // the pass dropped the old path
			CHECK(++reroutes > 1 || now > 1.55f);
			CHECK(steer.ok && !steer.wait);
			CHECK(std::fabs(steer.point.x - old.x) < 1e-4f && std::fabs(steer.point.z - old.z) < 1e-4f);
		}
	}
	// The refresh between the reroute and its search looks along the old path
	// and may raise the flag once more, with its clock still old.
	CHECK(reroutes >= 1 && reroutes <= 2);
	CHECK(!follower.failed() && follower.waypoints().front().p.x > 90);
	ai::PathFollower shortTrip; // no cluster path to go on along
	shortTrip.request(m, from, {40, 0, 2}, settings, 1);
	const Vec3 first = shortTrip.waypoints().front().p;
	bool lost = false;
	for (int i = 0; i < 20 && !lost; ++i) {
		now = 1.1f + i * 0.1f;
		const ai::PathFollower::Steer steer = shortTrip.steer(m, beyond, now);
		lost = shortTrip.lost();
		CHECK(steer.ok && (!lost || std::fabs(steer.point.x - first.x) < 1e-4f));
		if (!lost) {
			shortTrip.refresh(beyond, now);
		}
	}
	CHECK(lost && shortTrip.failed() && !shortTrip.stuck() && !shortTrip.refreshDue(now));
	CHECK(!shortTrip.steer(m, beyond, now).ok);
}

// The infantry steering's sidestep (0x100ce860, 0x100e63c0) round a
// vehicle standing on the way: the point on its rim, on the side away from
// it, and the way bent round it; a wreck keeps more room; a goal inside
// the room ends the move once the bot is close.
TEST(PathFollower_SidestepRoundAVehicle)
{
	ai::NavMesh m = buildCorridor(40, 4, -1);
	for (Vec3& v : m.vertices) {
		v.z *= 6; // 48 m across
	}
	m.maxZ *= 6;
	ai::SidestepSense sense;
	sense.position = {20, 0, 24};
	sense.steer = sense.ahead = {60, 0, 24};
	sense.goal = {150, 0, 24};
	sense.mesh = &m;
	ai::SidestepObstacle car;
	car.id = 7;
	car.position = {22.5f, 0, 24.5f};
	car.radius = 2;
	sense.obstacles.push_back(car);
	ai::SidestepState state;
	Vec3 way;
	CHECK(!ai::sidestepSteer(state, sense, way));
	CHECK(state.obstacle == 7 && std::fabs(state.radius - 2) < 1e-5f && std::fabs(state.distance - 2) < 1e-4f);
	// It stands a little to the left (+z) of the way: passed on the right.
	CHECK(std::fabs(state.point.x - 22.5f) < 1e-4f && std::fabs(state.point.z - 22.5f) < 1e-4f);
	CHECK(way.x > 0.5f && way.z < -0.3f && std::fabs(way.x * way.x + way.z * way.z - 1) < 1e-4f);
	// Nothing in the way: straight for the point.
	ai::SidestepState clear;
	ai::SidestepSense open = sense;
	open.obstacles.clear();
	CHECK(!ai::sidestepSteer(clear, open, way) && clear.obstacle == -1 && std::fabs(way.x - 1) < 1e-5f);
	// A wreck (below 0.3 of its health): max(r, min(10, r + 4)) x 1.3 of room.
	ai::SidestepSense wreck = sense;
	wreck.obstacles[0].health = 0.2f;
	ai::SidestepState wrecked;
	ai::sidestepSteer(wrecked, wreck, way);
	CHECK(wrecked.obstacle == 7 && wrecked.still && std::fabs(wrecked.radius - 7.8f) < 1e-4f);
	// The goal beside the car: the move ends once the bot is close.
	ai::SidestepSense near = sense;
	near.goal = near.steer = {23, 0, 24.5f};
	ai::SidestepState s2;
	CHECK(!ai::sidestepSteer(s2, near, way)); // 3 m from the goal
	near.position = {21, 0, 24};
	CHECK(ai::sidestepSteer(s2, near, way));
}

// The mine manager's zones (AIDLL 0x100b94d0, 0x100b9200, 0x10048230): a
// circle and a triangle flood over a 20 x 2 m corridor, and the marks'
// quirk: one zone leaves the cost classes; a polygon under two zones of
// different kinds (counter A and B) turns class 7, and stays so after the
// zones go.
TEST(NavMesh_MineZonesAndMarks)
{
	ai::NavMesh m = buildCorridor(20, 1.0f, -1);
	const auto at = [&](float x, float z) {
		for (uint32_t p = 0; p < m.polygons.size(); ++p) {
			if (m.containsXZ(p, {x, 0, z})) {
				return p;
			}
		}
		return 0u;
	};
	const uint32_t centre = at(10.3f, 1.2f);
	const std::vector<uint32_t> circle = ai::floodCircle(m, centre, {10.3f, 0, 1.2f}, 1.5f);
	CHECK(circle.size() >= 6 && circle.front() == centre);
	for (uint32_t p : circle) {
		const ai::Vec3 c = m.centroid(p);
		CHECK(std::fabs(c.x - 10.3f) < 3.0f); // nothing far off joins
	}
	CHECK(std::find(circle.begin(), circle.end(), at(15.5f, 0.5f)) == circle.end());
	// The cone: 7.5 m along +x from x 2, 22.5 degrees either side.
	const float a = 22.5f * 3.14159265f / 180;
	const ai::Vec3 p0 {2, 0, 1}, p1 {2 + 7.5f * std::cos(a), 0, 1 + 7.5f * std::sin(a)},
		p2 {2 + 7.5f * std::cos(a), 0, 1 - 7.5f * std::sin(a)};
	const std::vector<uint32_t> cone = ai::floodTriangle(m, at(2.2f, 1.0f), p0, p1, p2);
	CHECK(std::find(cone.begin(), cone.end(), at(8.5f, 1.0f)) != cone.end());
	CHECK(std::find(cone.begin(), cone.end(), at(12.5f, 1.0f)) == cone.end());
	CHECK(std::find(cone.begin(), cone.end(), at(0.5f, 1.0f)) == cone.end());
	// Too high: a polygon with a vertex over 2 m off p0 is left out.
	const std::vector<uint32_t> high = ai::floodTriangle(m, at(2.2f, 1.0f), {2, 3, 1}, {9, 3, 4}, {9, 3, -2});
	CHECK(high.size() == 1);
	ai::MineMarks marks;
	const uint32_t shared = at(8.5f, 1.0f);
	marks.mark(m, 0, shared, false);
	CHECK(marks.marked(0, shared) && m.polygons[shared].costClass == 1);
	marks.mark(m, 0, shared, false); // a second cone: counter A at 1, no class
	CHECK(m.polygons[shared].costClass == 1);
	marks.mark(m, 0, shared, true); // a circle's mark: B at 0 -> class 7
	CHECK(m.polygons[shared].costClass == 7);
	marks.unmark(0, shared, false);
	marks.unmark(0, shared, false);
	marks.unmark(0, shared, true);
	CHECK(!marks.marked(0, shared) && m.polygons[shared].costClass == 7);
}
