#include "Render/Enhanced/RayTracing/RtTestScenes.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace dice::hfe::render::rt {

namespace {

constexpr float kPi = 3.14159265358979f;

struct Rng {
	uint64_t state;
	float next()
	{
		state = state * 6364136223846793005ull + 1442695040888963407ull;
		return static_cast<float>(static_cast<uint32_t>(state >> 40)) / 16777216.0f;
	}
	float range(float a, float b) { return a + (b - a) * next(); }
};

void quad(MeshInput& m, const Vec3f& a, const Vec3f& b, const Vec3f& c, const Vec3f& d)
{
	const uint32_t i = static_cast<uint32_t>(m.positions.size());
	m.positions.insert(m.positions.end(), {a, b, c, d});
	m.indices.insert(m.indices.end(), {i, i + 1, i + 2, i, i + 2, i + 3});
}

// A face subdivided n x n: corner o, edges u and v.
void face(MeshInput& m, const Vec3f& o, const Vec3f& u, const Vec3f& v, int n)
{
	for (int j = 0; j < n; ++j) {
		for (int i = 0; i < n; ++i) {
			const float a = static_cast<float>(i) / static_cast<float>(n), b = static_cast<float>(i + 1) / static_cast<float>(n);
			const float c = static_cast<float>(j) / static_cast<float>(n), d = static_cast<float>(j + 1) / static_cast<float>(n);
			quad(m, o + u * a + v * c, o + u * b + v * c, o + u * b + v * d, o + u * a + v * d);
		}
	}
}

float terrainHeight(float x, float z)
{
	return 1.2f * std::sin(x * 0.045f) * std::cos(z * 0.06f) + 0.6f * std::sin(x * 0.13f + z * 0.07f) +
		0.25f * std::sin(x * 0.41f) * std::sin(z * 0.37f);
}

float flatHeight(float, float) { return 0.0f; }

Mat4 place(const Vec3f& at, float yawDegrees)
{
	return Mat4::yawPitchRoll(yawDegrees, 0, 0) * Mat4::translation(at);
}

// A building: a shell of walls with a row of window recesses, a roof slab and a ledge.
MeshInput building(float w, float d, float h, int floors)
{
	MeshInput m;
	append(m, boxMesh({0, 0, 0}, {w, h, d}, 2));
	append(m, boxMesh({-0.3f, h, -0.3f}, {w + 0.3f, h + 0.4f, d + 0.3f}));
	for (int f = 0; f < floors; ++f) {
		const float y = (static_cast<float>(f) + 0.35f) * h / static_cast<float>(floors);
		// Window sills and lintels standing out of the front and back walls.
		for (float x = 1.0f; x + 1.2f < w; x += 2.5f) {
			append(m, boxMesh({x, y - 0.1f, -0.25f}, {x + 1.2f, y, 0.0f}));
			append(m, boxMesh({x, y + 1.3f, -0.25f}, {x + 1.2f, y + 1.45f, 0.0f}));
			append(m, boxMesh({x, y - 0.1f, d}, {x + 1.2f, y, d + 0.25f}));
		}
	}
	return m;
}

uint32_t triangleCount(const MeshInput& m) { return static_cast<uint32_t>(m.indices.size() / 3); }

} // namespace

void append(MeshInput& to, const MeshInput& from)
{
	const uint32_t base = static_cast<uint32_t>(to.positions.size());
	to.positions.insert(to.positions.end(), from.positions.begin(), from.positions.end());
	for (uint32_t i : from.indices) {
		to.indices.push_back(base + i);
	}
}

MeshInput boxMesh(const Vec3f& a, const Vec3f& b, int n)
{
	MeshInput m;
	const Vec3f dx {b.x - a.x, 0, 0}, dy {0, b.y - a.y, 0}, dz {0, 0, b.z - a.z};
	face(m, a, dy, dx, n);
	face(m, a + dz, dx, dy, n);
	face(m, a, dz, dy, n);
	face(m, a + dx, dy, dz, n);
	face(m, a, dx, dz, n);
	face(m, a + dy, dz, dx, n);
	return m;
}

MeshInput cylinderMesh(float r, float h, int sides)
{
	MeshInput m;
	for (int i = 0; i < sides; ++i) {
		const float a = 2 * kPi * static_cast<float>(i) / static_cast<float>(sides);
		const float b = 2 * kPi * static_cast<float>(i + 1) / static_cast<float>(sides);
		const Vec3f p {r * std::cos(a), 0, r * std::sin(a)}, q {r * std::cos(b), 0, r * std::sin(b)};
		quad(m, p, q, q + Vec3f {0, h, 0}, p + Vec3f {0, h, 0});
		const uint32_t c = static_cast<uint32_t>(m.positions.size());
		m.positions.insert(m.positions.end(), {Vec3f {0, h, 0}, p + Vec3f {0, h, 0}, q + Vec3f {0, h, 0}});
		m.indices.insert(m.indices.end(), {c, c + 1, c + 2});
	}
	return m;
}

MeshInput sphereMesh(float r, int rings, int segments)
{
	MeshInput m;
	for (int j = 0; j <= rings; ++j) {
		const float t = kPi * static_cast<float>(j) / static_cast<float>(rings);
		for (int i = 0; i <= segments; ++i) {
			const float p = 2 * kPi * static_cast<float>(i) / static_cast<float>(segments);
			m.positions.push_back({r * std::sin(t) * std::cos(p), r * std::cos(t), r * std::sin(t) * std::sin(p)});
		}
	}
	const uint32_t row = static_cast<uint32_t>(segments + 1);
	for (uint32_t j = 0; j < static_cast<uint32_t>(rings); ++j) {
		for (uint32_t i = 0; i < static_cast<uint32_t>(segments); ++i) {
			const uint32_t a = j * row + i;
			m.indices.insert(m.indices.end(), {a, a + row, a + row + 1, a, a + row + 1, a + 1});
		}
	}
	return m;
}

MeshInput heightfieldMesh(float ox, float oz, float size, int quads, float (*height)(float, float))
{
	MeshInput m;
	const float step = size / static_cast<float>(quads);
	for (int j = 0; j <= quads; ++j) {
		for (int i = 0; i <= quads; ++i) {
			const float x = ox + step * static_cast<float>(i), z = oz + step * static_cast<float>(j);
			m.positions.push_back({x, height(x, z), z});
		}
	}
	const uint32_t row = static_cast<uint32_t>(quads + 1);
	for (uint32_t j = 0; j < static_cast<uint32_t>(quads); ++j) {
		for (uint32_t i = 0; i < static_cast<uint32_t>(quads); ++i) {
			const uint32_t a = j * row + i;
			m.indices.insert(m.indices.end(), {a, a + row, a + row + 1, a, a + row + 1, a + 1});
		}
	}
	return m;
}

View withSize(View view, uint32_t width, uint32_t height)
{
	const float aspect = static_cast<float>(width) / static_cast<float>(height);
	view.xScale = view.yScale / aspect;
	view.width = width;
	view.height = height;
	return view;
}

TestScene cityBlockScene() { return cityBlockScene(CityVehicles {}); }

TestScene cityBlockScene(const CityVehicles& vehicles)
{
	const bool moving = vehicles.room > 0 || !vehicles.baked.empty();
	TestScene t;
	t.name = "cityblock";
	Scene::Builder b;
	Rng rng {0x2142};
	const auto add = [&](const MeshInput& mesh) {
		t.meshTriangles += triangleCount(mesh);
		return b.addMesh(mesh);
	};
	const auto put = [&](uint32_t mesh, const MeshInput& source, const Mat4& world) {
		t.worldTriangles += triangleCount(source);
		b.addInstance(mesh, world);
	};
	// Terrain: 8 x 8 chunks of 32 m, 1 m quads (each its own mesh, as patches are).
	for (int cz = 0; cz < 8; ++cz) {
		for (int cx = 0; cx < 8; ++cx) {
			const MeshInput chunk = heightfieldMesh(-128 + 32.0f * cx, -128 + 32.0f * cz, 32, 32, terrainHeight);
			put(add(chunk), chunk, Mat4 {});
		}
	}
	// Three building types around a square, instanced.
	const MeshInput types[3] = {building(12, 9, 10, 3), building(8, 8, 14, 4), building(20, 10, 7, 2)};
	uint32_t typeMesh[3];
	for (int i = 0; i < 3; ++i) {
		typeMesh[i] = add(types[i]);
	}
	for (int i = 0; i < 24; ++i) {
		const float angle = 2 * kPi * static_cast<float>(i) / 24.0f + rng.range(-0.05f, 0.05f);
		const float radius = 34 + rng.range(0, 30);
		const Vec3f at {radius * std::cos(angle), terrainHeight(radius * std::cos(angle), radius * std::sin(angle)) - 0.5f,
			radius * std::sin(angle)};
		const int type = i % 3;
		put(typeMesh[type], types[type], place(at, -angle * 180 / kPi + 90));
	}
	// A colonnade.
	const MeshInput column = cylinderMesh(0.4f, 6, 16);
	const uint32_t columnMesh = add(column);
	for (int i = 0; i < 32; ++i) {
		const float angle = 2 * kPi * static_cast<float>(i) / 32.0f;
		const Vec3f at {22 * std::cos(angle), terrainHeight(22 * std::cos(angle), 22 * std::sin(angle)) - 0.2f, 22 * std::sin(angle)};
		put(columnMesh, column, place(at, 0));
	}
	// Crates, some stacked.
	const MeshInput crate = boxMesh({-0.6f, 0, -0.6f}, {0.6f, 1.2f, 0.6f}, 6);
	const uint32_t crateMesh = add(crate);
	for (int i = 0; i < 300; ++i) {
		const float x = rng.range(-30, 30), z = rng.range(-30, 30);
		const float y = terrainHeight(x, z) - 0.05f + (rng.next() < 0.25f ? 1.2f : 0.0f);
		put(crateMesh, crate, place({x, y, z}, rng.range(0, 90)));
	}
	// A vehicle: a dense hull and a turret.
	MeshInput tank = boxMesh({-1.8f, 0.4f, -3.5f}, {1.8f, 1.6f, 3.5f}, 12);
	MeshInput turret = sphereMesh(1.3f, 24, 48);
	for (Vec3f& p : turret.positions) {
		p = p + Vec3f {0, 1.9f, 0};
	}
	append(tank, turret);
	append(tank, cylinderMesh(0.15f, 4, 12));
	if (!moving) {
		const uint32_t tankMesh = add(tank);
		for (int i = 0; i < 3; ++i) {
			const float x = -10.0f + 10 * i, z = 6.0f - 5 * i;
			put(tankMesh, tank, place({x, terrainHeight(x, z) - 0.1f, z}, 30.0f * i));
		}
	} else {
		MeshInput hull = boxMesh({-1.8f, 0.4f, -3.5f}, {1.8f, 1.6f, 3.5f}, 12);
		MeshInput gun = sphereMesh(1.3f, 24, 48);
		append(gun, cylinderMesh(0.15f, 4, 12));
		const MeshInput* parts[2] = {&hull, &gun};
		for (int part = 0; part < 2; ++part) {
			t.meshTriangles += triangleCount(*parts[part]);
			(part == 0 ? t.hullMesh : t.turretMesh) = b.addBlas(buildBlas(*parts[part]), vehicles.room > 0);
		}
		for (const auto& [part, world] : vehicles.baked) {
			put(part == 0 ? t.hullMesh : t.turretMesh, *parts[part == 0 ? 0 : 1], world);
		}
		b.reserveDynamic(vehicles.room);
	}
	b.reserveDeformable(vehicles.deformable);
	t.scene = b.build();
	t.views.push_back(View::lookAt({-6, terrainHeight(-6, -26) + 1.8f, -26}, {4, 1.0f, 6}, 70 * kPi / 180, 1, 1));
	t.walk = t.views[0].right;
	t.views.push_back(View::lookAt({30, 14, -40}, {0, 0, 0}, 60 * kPi / 180, 1, 1));
	return t;
}

TestScene corridorScene()
{
	TestScene t;
	t.name = "corridor";
	Scene::Builder b;
	Rng rng {0x7174};
	const auto add = [&](const MeshInput& mesh) {
		t.meshTriangles += triangleCount(mesh);
		return b.addMesh(mesh);
	};
	const auto put = [&](uint32_t mesh, const MeshInput& source, const Mat4& world) {
		t.worldTriangles += triangleCount(source);
		b.addInstance(mesh, world);
	};
	// A 60 m deck, 6 m wide, 4 m high, in 6 m sections; a rib frame every 3 m.
	MeshInput section;
	append(section, heightfieldMesh(-3, 0, 6, 12, flatHeight));
	append(section, boxMesh({-3.4f, 0, 0}, {-3.0f, 4, 6}, 4));
	append(section, boxMesh({3.0f, 0, 0}, {3.4f, 4, 6}, 4));
	append(section, boxMesh({-3.4f, 4, 0}, {3.4f, 4.3f, 6}, 4));
	const uint32_t sectionMesh = add(section);
	MeshInput rib;
	append(rib, boxMesh({-3.0f, 0, 0}, {-2.6f, 4, 0.4f}, 2));
	append(rib, boxMesh({2.6f, 0, 0}, {3.0f, 4, 0.4f}, 2));
	append(rib, boxMesh({-3.0f, 3.6f, 0}, {3.0f, 4, 0.4f}, 2));
	const uint32_t ribMesh = add(rib);
	const MeshInput pipe = cylinderMesh(0.12f, 6, 12);
	const uint32_t pipeMesh = add(pipe);
	for (int i = 0; i < 10; ++i) {
		put(sectionMesh, section, Mat4::translation({0, 0, 6.0f * i}));
		for (int k = 0; k < 2; ++k) {
			put(ribMesh, rib, Mat4::translation({0, 0, 6.0f * i + 3.0f * k}));
		}
		for (int p = 0; p < 3; ++p) {
			// Pipes along the ceiling corners: a cylinder turned to lie along z.
			put(pipeMesh, pipe,
				Mat4::rotationX(kPi / 2) * Mat4::translation({-2.4f + 0.3f * p, 3.4f, 6.0f * i}));
		}
	}
	const MeshInput crate = boxMesh({-0.5f, 0, -0.5f}, {0.5f, 1, 0.5f}, 6);
	const uint32_t crateMesh = add(crate);
	for (int i = 0; i < 40; ++i) {
		const float side = rng.next() < 0.5f ? -1.0f : 1.0f;
		put(crateMesh, crate, place({side * rng.range(1.6f, 2.4f), rng.next() < 0.3f ? 1.0f : 0.0f, rng.range(1, 58)}, rng.range(0, 30)));
	}
	const MeshInput console = sphereMesh(0.7f, 16, 32);
	const uint32_t consoleMesh = add(console);
	for (int i = 0; i < 6; ++i) {
		put(consoleMesh, console, Mat4::translation({0, 0.4f, 8.0f + 9.0f * i}));
	}
	t.scene = b.build();
	t.views.push_back(View::lookAt({0.5f, 1.7f, 1.5f}, {0, 1.2f, 20}, 70 * kPi / 180, 1, 1));
	t.walk = t.views[0].forward;
	return t;
}

namespace {

enum SoldierBone : int {
	kPelvis, kSpine, kChest, kNeck, kHead,
	kLeftShoulder, kLeftElbow, kLeftHand, kRightShoulder, kRightElbow, kRightHand,
	kLeftHip, kLeftKnee, kLeftFoot, kRightHip, kRightKnee, kRightFoot,
	kRifle, kPack, kHelmet, kSoldierBones
};

// A tube from a to b (radius r, `sides` round, `rings` along), skinned to
// `bone`; its quarter nearest a blends towards `parent` (none: -1).
void skinnedTube(SkinnedInput& m, const Vec3f& a, const Vec3f& b, float r, int sides, int rings, int bone, int parent)
{
	const Vec3f axis = b - a;
	const Vec3f dir = normalize(axis);
	const Vec3f side = normalize(cross(std::fabs(dir.y) < 0.9f ? Vec3f {0, 1, 0} : Vec3f {1, 0, 0}, dir));
	const Vec3f other = cross(dir, side);
	const uint32_t base = static_cast<uint32_t>(m.vertices.size());
	for (int j = 0; j <= rings; ++j) {
		const float f = static_cast<float>(j) / static_cast<float>(rings);
		// Tapered a little towards b, so limbs aren't plain cylinders.
		const float radius = r * (1.0f - 0.2f * f);
		for (int i = 0; i < sides; ++i) {
			const float t = 2 * kPi * static_cast<float>(i) / static_cast<float>(sides);
			SkinVertex v;
			v.position = a + axis * f + side * (radius * std::cos(t)) + other * (radius * std::sin(t));
			v.bones[0] = static_cast<uint16_t>(bone);
			v.bones[1] = static_cast<uint16_t>(parent >= 0 ? parent : bone);
			v.weight = parent >= 0 && f < 0.25f ? 0.5f + 2.0f * f : 1.0f;
			m.vertices.push_back(v);
		}
	}
	const uint32_t n = static_cast<uint32_t>(sides);
	for (uint32_t j = 0; j < static_cast<uint32_t>(rings); ++j) {
		for (uint32_t i = 0; i < n; ++i) {
			const uint32_t p = base + j * n + i, q = base + j * n + (i + 1) % n;
			m.indices.insert(m.indices.end(), {p, p + n, q + n, p, q + n, q});
		}
	}
	// The ends closed by a fan.
	for (int end = 0; end < 2; ++end) {
		const uint32_t ring = base + (end ? static_cast<uint32_t>(rings) * n : 0u);
		SkinVertex centre;
		centre.position = end ? b : a;
		centre.bones[0] = centre.bones[1] = static_cast<uint16_t>(end || parent < 0 ? bone : parent);
		const uint32_t c = static_cast<uint32_t>(m.vertices.size());
		m.vertices.push_back(centre);
		for (uint32_t i = 0; i < n; ++i) {
			m.indices.insert(m.indices.end(), {c, ring + i, ring + (i + 1) % n});
		}
	}
}

void skinnedMesh(SkinnedInput& m, const MeshInput& mesh, int bone)
{
	const uint32_t base = static_cast<uint32_t>(m.vertices.size());
	for (const Vec3f& p : mesh.positions) {
		SkinVertex v;
		v.position = p;
		v.bones[0] = v.bones[1] = static_cast<uint16_t>(bone);
		m.vertices.push_back(v);
	}
	for (uint32_t i : mesh.indices) {
		m.indices.push_back(base + i);
	}
}

MeshInput moved(MeshInput mesh, const Vec3f& by)
{
	for (Vec3f& p : mesh.positions) {
		p = p + by;
	}
	return mesh;
}

} // namespace

TestSoldier testSoldier(int lod)
{
	lod = std::clamp(lod, 0, 2);
	TestSoldier s;
	s.joints = {{0, 1.0f, 0}, {0, 1.15f, 0}, {0, 1.35f, 0}, {0, 1.55f, 0}, {0, 1.62f, 0},
		{0.2f, 1.48f, 0}, {0.24f, 1.2f, 0}, {0.26f, 0.95f, 0.02f}, {-0.2f, 1.48f, 0}, {-0.24f, 1.2f, 0},
		{-0.26f, 0.95f, 0.02f}, {0.1f, 0.95f, 0}, {0.11f, 0.52f, 0.02f}, {0.12f, 0.1f, 0}, {-0.1f, 0.95f, 0},
		{-0.11f, 0.52f, 0.02f}, {-0.12f, 0.1f, 0}, {-0.26f, 0.95f, 0.1f}, {0, 1.35f, -0.15f}, {0, 1.72f, 0}};
	s.parents = {-1, kPelvis, kSpine, kChest, kNeck, kChest, kLeftShoulder, kLeftElbow, kChest, kRightShoulder,
		kRightElbow, kPelvis, kLeftHip, kLeftKnee, kPelvis, kRightHip, kRightKnee, kRightHand, kChest, kHead};
	const auto& j = s.joints;
	SkinnedInput& m = s.mesh;
	const int sides = 16 >> lod, rings = lod == 0 ? 6 : lod == 1 ? 3 : 1;
	const int box = lod == 0 ? 2 : 1, bigBox = lod == 0 ? 3 : 1;
	// A coarser LOD's round parts keep their area across (as a decimator
	// keeps the volume): its corners stand out of the finer surface, its
	// edges' middles sink into it.
	const auto keep = [](float r, int n) {
		return r * std::sqrt(2 * kPi / (static_cast<float>(n) * std::sin(2 * kPi / static_cast<float>(n))));
	};
	const auto lodRadius = [&](float r, int n) { return lod == 0 ? r : keep(r, n); };
	// The body: pelvis to chest to neck, thick.
	skinnedTube(m, j[kPelvis] - Vec3f {0, 0.08f, 0}, j[kSpine], lodRadius(0.16f, sides), sides, rings, kPelvis, -1);
	skinnedTube(m, j[kSpine], j[kChest], lodRadius(0.17f, sides), sides, rings, kSpine, kPelvis);
	skinnedTube(m, j[kChest], j[kNeck], lodRadius(0.19f, sides), sides, rings, kChest, kSpine);
	skinnedTube(m, j[kNeck], j[kHead], lodRadius(0.06f, sides), sides, lod == 0 ? 2 : 1, kNeck, kChest);
	MeshInput head = moved(sphereMesh(lodRadius(0.11f, 16 >> lod), 10 >> lod, 16 >> lod), j[kHead] + Vec3f {0, 0.1f, 0});
	skinnedMesh(m, head, kHead);
	skinnedMesh(m, moved(sphereMesh(lodRadius(0.13f, 16 >> lod), std::max(6 >> lod, 2), 16 >> lod), j[kHelmet]), kHelmet);
	// The limbs, each from its joint to the next.
	const int limbs[][3] = {{kLeftShoulder, kLeftElbow, kChest}, {kLeftElbow, kLeftHand, kLeftShoulder},
		{kRightShoulder, kRightElbow, kChest}, {kRightElbow, kRightHand, kRightShoulder},
		{kLeftHip, kLeftKnee, kPelvis}, {kLeftKnee, kLeftFoot, kLeftHip}, {kRightHip, kRightKnee, kPelvis},
		{kRightKnee, kRightFoot, kRightHip}};
	for (const auto& limb : limbs) {
		const bool leg = limb[0] >= kLeftHip;
		skinnedTube(m, j[limb[0]], j[limb[1]], lodRadius(leg ? 0.075f : 0.055f, sides), sides, rings, limb[0], limb[2]);
	}
	for (int hand : {kLeftHand, kRightHand}) {
		skinnedMesh(m, moved(boxMesh({-0.04f, -0.1f, -0.03f}, {0.04f, 0, 0.05f}, box), j[hand]), hand);
	}
	for (int foot : {kLeftFoot, kRightFoot}) {
		skinnedMesh(m, moved(boxMesh({-0.05f, -0.1f, -0.08f}, {0.05f, 0, 0.2f}, bigBox), j[foot]), foot);
	}
	skinnedMesh(m, moved(boxMesh({-0.16f, -0.25f, -0.12f}, {0.16f, 0.2f, 0.05f}, bigBox), j[kPack]), kPack);
	// The rifle: a barrel and a stock.
	skinnedTube(m, j[kRifle] + Vec3f {0, 0, -0.3f}, j[kRifle] + Vec3f {0, 0, 0.6f}, lodRadius(0.025f, std::max(8 >> lod, 3)), std::max(8 >> lod, 3), std::max(6 >> lod, 1), kRifle, -1);
	skinnedMesh(m, moved(boxMesh({-0.03f, -0.12f, -0.35f}, {0.03f, 0.02f, 0.1f}, box), j[kRifle]), kRifle);
	return s;
}

std::vector<Mat4> testSoldierPose(const TestSoldier& soldier, float seconds)
{
	const float phase = 2 * kPi * seconds;
	const float swing = std::sin(phase);
	std::vector<float> pitch(soldier.joints.size(), 0.0f);
	pitch[kLeftHip] = 0.5f * swing;
	pitch[kRightHip] = -0.5f * swing;
	pitch[kLeftKnee] = -0.6f * std::max(0.0f, std::sin(phase + 1.2f));
	pitch[kRightKnee] = -0.6f * std::max(0.0f, -std::sin(phase + 1.2f));
	pitch[kLeftFoot] = 0.2f * std::sin(phase + 0.6f);
	pitch[kRightFoot] = -0.2f * std::sin(phase + 0.6f);
	pitch[kLeftShoulder] = -0.4f * swing;
	pitch[kRightShoulder] = -0.9f; // the rifle held up
	pitch[kLeftElbow] = -0.3f - 0.2f * std::max(0.0f, swing);
	pitch[kRightElbow] = -0.8f;
	pitch[kSpine] = 0.08f;
	pitch[kHead] = 0.1f * std::sin(phase * 0.5f);
	std::vector<Mat4> palette(soldier.joints.size());
	for (size_t b = 0; b < soldier.joints.size(); ++b) {
		const Vec3f& joint = soldier.joints[b];
		Mat4 local = Mat4::translation(joint * -1.0f) * Mat4::rotationX(pitch[b]);
		if (b == kChest) {
			local = local * Mat4::rotationY(0.15f * swing); // the shoulders twist against the hips
		}
		local = local * Mat4::translation(joint);
		const int parent = soldier.parents[b];
		// Parents come first, so theirs is ready.
		palette[b] = parent >= 0 ? local * palette[static_cast<size_t>(parent)]
								 : local * Mat4::translation({0, 0.03f * std::fabs(std::cos(phase)), 0});
	}
	return palette;
}

} // namespace dice::hfe::render::rt
