// The enhanced mode's ray-traced ambient occlusion (enhanced.rtao), as the
// CPU reference the compute shader (Shaders/Enhanced/RayTracing/rtao.comp)
// must match, plus what the tests and tools/rtbench compare it with: a
// G-buffer like the prepass's (gbuffer.frag), the GTAO it replaces
// (gtao.frag and aoblur.frag ported line for line) and the image metrics
// (SSIM, PSNR).
//
// Per pixel: the view position from the linear depth, into the world, off
// the surface by about half a pixel's width (more at grazing angles); rays
// cosine-weighted about the normal, `radius` metres long (GTAO's search
// radius); the nearest hit, BVH or terrain, occludes by its distance
// (aoFalloff: fully at contact, not at all at the radius); AO = 1 - the
// rays' mean occlusion. The directions come from a blue-noise tile turned
// every frame (aoSample), so neighbouring pixels and successive frames
// sample apart and the AO's temporal and spatial filters (RtGpu's denoise)
// average different directions.
#pragma once

#include "Render/Enhanced/RayTracing/RtBma.h"
#include "Render/Enhanced/RayTracing/RtScene.h"

#include <array>
#include <functional>
#include <memory>
#include <cstdint>
#include <vector>

namespace dice::hfe::render::rt {

// A camera as the prepass sees it: Mat4::lookAt's axes and Mat4::perspective's scales.
struct View {
	Vec3f eye, right, up, forward;
	float xScale = 1, yScale = 1;
	float farPlane = 6000;
	uint32_t width = 0, height = 0;

	static View lookAt(const Vec3f& eye, const Vec3f& target, float fovYRadians, uint32_t width, uint32_t height);
	// From the renderer's matrices: a view (v_view = v_world * view, rigid) and a perspective projection.
	static View fromMatrices(const Mat4& view, const Mat4& projection, uint32_t width, uint32_t height);
	// The view-space position of pixel (x, y)'s centre at linear depth z (gtao.frag viewPosition).
	Vec3f viewPosition(float px, float py, float z) const;
	Vec3f toWorld(const Vec3f& viewSpace) const { return eye + right * viewSpace.x + up * viewSpace.y + forward * viewSpace.z; }
	Vec3f toWorldVector(const Vec3f& v) const { return right * v.x + up * v.y + forward * v.z; }
	Vec3f primaryDirection(float px, float py) const;
};

// normalDepth as the prepass writes it: view-space normal (towards the
// camera), linear view depth (farPlane where nothing was hit).
struct GBuffer {
	uint32_t width = 0, height = 0;
	std::vector<std::array<float, 4>> texels;
	const std::array<float, 4>& at(int x, int y) const; // clamped, as the point sampler
};

// A sphere drawn into the G-buffer but not in the scene's BVH: what the
// game's moving meshes are to RTAO (they take its AO and cast none).
struct Sphere {
	Vec3f centre;
	float radius = 0;
};

// The prepass's depth by casting a primary ray per pixel (and `sphere`,
// where it is nearer), then gbuffer.frag's normals from it.
GBuffer renderGBuffer(const Scene& scene, const View& view, TraceStats* stats = nullptr, const Sphere* sphere = nullptr);

// The prepass's motion vectors (gbuffer.frag, then motion.vert over it):
// each pixel's uv less the uv its point had in `previous`, both
// unjittered, in texels' xy. A pixel on `sphere` moved with it (from
// `sphereBefore`'s centre); the rest held still.
GBuffer motionVectors(const View& view, const GBuffer& g, const View& previous, const Sphere* sphere = nullptr,
	const Sphere* sphereBefore = nullptr);

struct AoSettings {
	float radius = 1.5f; // metres (LevelRendererEnhanced.cpp kAORadius)
	int rays = 1;        // per pixel
	unsigned frame = 0;
	int threads = 0; // 0: all cores
};

// The directions' noise: a 64 x 64 tile of two blue-noise masks
// (RtBlueNoise.cpp, from bluenoise.py), each texel's ranks in its two bytes.
constexpr int kBlueNoiseSize = 64;
extern const uint16_t kBlueNoise[kBlueNoiseSize * kBlueNoiseSize];

// Pixel (x, y)'s ray `ray` of `rays` in frame `frame`: its blue-noise texel
// shifted by the R2 sequence (Roberts 2018) per frame and ray, as rtao.comp.
std::array<float, 2> aoSample(int x, int y, uint32_t ray, uint32_t rays, unsigned frame);
// How far off the surface a ray starts, from a pixel's width there in metres
// and |cos| of the angle it is seen at (at least 0.25), as rt_ao.glsl.
float aoBias(float footprint, float facing);
// How much a hit `t` along a ray `radius` long occludes: 1 - (t / radius)^2.
float aoFalloff(float t, float radius);
Vec3f cosineDirection(const Vec3f& normal, float u1, float u2);
// Pixel (x, y)'s ray origin and normal in the world, false for the sky.
bool aoSurface(const View& view, const GBuffer& g, int x, int y, Vec3f& origin, Vec3f& normal);

// enhanced.rtaoCull: where AO rays `radius` long, from the visible
// surfaces, can touch an object whose world box is `box`. A ray starts at
// most 0.15 m off its surface (aoBias), so only a surface within radius +
// 0.15 m of the box can be shaded by it: one inside the box grown by that,
// so at a texel of the grown box's projection (2 texels wider, for the
// jitter and the half grid) with a depth between its nearest and farthest.
// rt_skin.comp tests the trace's G-buffer texels there and leaves the
// object out when none is (surfaceInReach on the CPU).
struct SurfaceReach {
	uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0; // texels [x0, x1) x [y0, y1) of `view`'s target
	float nearDepth = 0, farDepth = 0;       // view depths
	bool always = false;                     // the grown box reaches the camera's plane: kept untested
};
SurfaceReach surfaceReach(const View& view, const Aabb& box, float radius);
// Past this many texels tested an object is kept untested (rt_skin.comp's cap).
constexpr uint32_t kReachTexels = 16384;
// Whether a texel the trace reads lies in `reach` (every `step`th of the
// full grid's each way: 2 at half size, the texels rtao_downsample.comp
// takes), as rt_skin.comp decides it: true when it might, false when no
// AO ray can reach the object.
bool surfaceInReach(const GBuffer& g, const SurfaceReach& reach, uint32_t step);

// One skinned instance's BLAS for RtGpu::deform (RtGpu.h) to write (enhanced.rtaoSkinned):
// its model's topology, its place in the scene's deformable room
// (Scene::allocateDeformable's), and its palette, topology->paletteSize
// matrices from `paletteFirst` in deform's.
struct DeformJob {
	std::shared_ptr<const DeformTopology> topology;
	uint32_t nodeBase = 0, triangleBase = 0, paletteFirst = 0;
	// With DeformCull: where its AO rays can reach a visible surface
	// (surfaceReach of its placed box); none: not skinned, left out of every ray.
	SurfaceReach reach;
};

struct AoResult {
	std::vector<float> ao; // width x height, 0..1
	TraceStats stats;      // the AO rays (and with BMA, its sampling rays too)
	TraceStats sampling;   // BMA's sampling rays alone
	BmaStats bma;
	double milliseconds = 0;
};

// RTAO; with `bma`, the tiles' sampling and mapping first, every ray from its tile's start node.
AoResult rtao(const Scene& scene, const View& view, const GBuffer& g, const AoSettings& settings,
	const BmaSettings* bma = nullptr);

// gtao.frag on the CPU (frame: its params.z turn), and aoblur.frag.
std::vector<float> gtao(const View& view, const GBuffer& g, unsigned frame);
std::vector<float> aoBlur(const std::vector<float>& ao, const GBuffer& g);

// Structural similarity (Wang et al. 2004: an 11 x 11 Gaussian, sigma 1.5,
// values 0..1) and the peak signal-to-noise ratio in dB (inf when equal).
double ssim(const std::vector<float>& a, const std::vector<float>& b, uint32_t width, uint32_t height);
double psnr(const std::vector<float>& a, const std::vector<float>& b);

// Runs body(row) for rows 0..count-1 over `threads` threads (0: all cores).
void parallelRows(int count, int threads, const std::function<void(int)>& body);

} // namespace dice::hfe::render::rt
