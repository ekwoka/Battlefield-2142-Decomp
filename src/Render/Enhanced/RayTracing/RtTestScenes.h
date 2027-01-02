// Synthetic scenes shaped like the game's, for the ray-tracing tests and
// tools/rtbench (no game files are needed): a city block on terrain chunks
// with buildings, columns, instanced crates and a vehicle, and a Titan-like
// corridor with ribs, pipes and crates. Deterministic (a fixed seed).
#pragma once

#include "Render/Enhanced/RayTracing/RtAo.h"
#include "Render/Enhanced/RayTracing/RtScene.h"

#include <string>
#include <utility>
#include <vector>

namespace dice::hfe::render::rt {

MeshInput boxMesh(const Vec3f& min, const Vec3f& max, int subdivisions = 1);
MeshInput cylinderMesh(float radius, float height, int sides);
MeshInput sphereMesh(float radius, int rings, int segments);
// A terrain chunk as LevelRenderer builds a patch: a grid of quads, heights from f(x, z).
MeshInput heightfieldMesh(float originX, float originZ, float size, int quads, float (*height)(float, float));
void append(MeshInput& to, const MeshInput& from);

struct TestScene {
	std::string name;
	Scene scene;
	std::vector<View> views; // at 1 x 1: resize with withSize
	// The way views[0]'s camera can move 7 m without running into geometry
	// (rtbench --motion's pans): sideways in the city block, along the
	// corridor, whose walls are 2.5 m to the side.
	Vec3f walk {1, 0, 0};
	uint32_t meshTriangles = 0; // before instancing
	uint32_t worldTriangles = 0; // after
	uint32_t hullMesh = 0, turretMesh = 0; // cityBlockScene(CityVehicles) only
};

View withSize(View view, uint32_t width, uint32_t height);

TestScene cityBlockScene();
// The city block for rtbench --dynamic: its tank as two meshes, the hull
// (TestScene::hullMesh) and the turret (turretMesh, about its own centre:
// placed 1.9 m above the hull, turned), kept for a room of `room` moving
// instances (Scene::Builder::reserveDynamic), the three parked tanks left
// out; and `baked` placed as static instances, each a mesh (0 the hull, 1
// the turret) and where; and room for `deformable` triangles of skinned
// BLASes (Scene::Builder::reserveDeformable: rtbench --skinned's soldiers).
struct CityVehicles {
	uint32_t room = 0;
	std::vector<std::pair<uint32_t, Mat4>> baked;
	uint32_t deformable = 0;
};
TestScene cityBlockScene(const CityVehicles& vehicles);
TestScene corridorScene();

// A soldier-like skinned mesh for enhanced.rtaoSkinned's tests and rtbench
// --skinned: 20 bones (pelvis, spine, head, arms, legs, a rifle, a pack and
// a helmet), about 3,500 triangles, 1.8 m tall at the origin facing +z;
// the vertices near a joint blend with the parent bone, as the game's
// two-bone skinning does.
struct TestSoldier {
	SkinnedInput mesh;
	std::vector<Vec3f> joints; // per bone, in the bind pose
	std::vector<int> parents;  // -1: the root
};
// `lod` 0: 3,652 triangles; 1 and 2: the same bones and shapes with fewer
// sides and rings, standing in for a model's coarser LODs (an artist's
// LOD moves the surface about as much: a round limb becomes an octagon).
TestSoldier testSoldier(int lod = 0);
// Its palette `seconds` into a walk (a stride a second: hips, knees,
// shoulders and elbows swing, the body bobs and twists), one matrix per bone.
std::vector<Mat4> testSoldierPose(const TestSoldier& soldier, float seconds);

} // namespace dice::hfe::render::rt
