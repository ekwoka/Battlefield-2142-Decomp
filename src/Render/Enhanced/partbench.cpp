// partbench: what enhanced.particleShadows' cascade sampling costs in the
// particle pass, and what enhanced.particleVertexShadows changes, on this
// machine's GPU, with the game's own pipelines and shaders (GpuContext) and
// no level.
//
// A synthetic scene: the cascades set up as renderCascades does them (2048
// texels, four cascades to 240 m: the high shadow quality), their atlases
// filled from analytic casters (a roof over x < 0 in the static atlas, a
// hovering disc in the dynamic one), and a smoke column of normal-blend
// sprites straddling the roof's shadow edge, sized to a given overdraw (in
// screens' worth of pixels, ParticleCoverage.h), plus a trail ribbon across
// the edge. Each variant draws the same vertices:
//   retail      particle.vert/.frag, no shadow (enhanced.particleShadows off)
//   frag-soft   enh_particle: the cascades per pixel, softShadow (the default)
//   vert-soft   enh_particle_vs: the cascades per vertex, softShadow
//   frag-pcf    as frag-soft with enhanced.softShadows off (3 x 3 PCF)
//   vert-pcf    as vert-soft with it off
// The GPU time of a pass is the time from submit to its fence, less an empty
// pass's, the median and 95th percentile of the runs. The pictures: each
// variant's frame as a PNG, and each vertex variant against its fragment
// variant (mean and largest difference, share of pixels off by more than 2).
//
//   partbench [--width W] [--height H] [--distance M] [--overdraw 1,4,16,64]
//             [--small N] [--runs N] [--out DIR]
//
// --small N adds a case of N small sprites (dust, sparks) far off: little
// overdraw, many vertices, where per-vertex work costs the most.

#include "Render/Enhanced/EnhancedMath.h"
#include "Render/GpuContext.h"
#include "Render/LevelRenderer.h"
#include "Render/ParticleCoverage.h"
#include "Render/ParticleFog.h"
#include "Render/PngWriter.h"
#include "Render/SceneMath.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

using namespace dice::hfe::render;

namespace {

constexpr uint32_t kCascadeSize = 2048; // shadowMapTexels(3, 1024), capped at 2048
constexpr float kReach = 240;           // shadowRegionRadius(3, 40) x 3
const Vec3f kTowardsLight = normalize(Vec3f {0.1f, 0.9f, -0.4f});
// The roof: over x < 0, z 0..60, 12 m up (the static atlas, with the
// ground): its shadow's edge runs up the column's middle.
constexpr float kRoofHeight = 12;
// A hovering disc (a vehicle in the dynamic atlas) 20 m up, its shadow on
// the column's upper part (its z set from the column's distance).
Vec3f g_discCenter {2, 20, 9};
constexpr float kDiscRadius = 3;

struct Options {
	uint32_t width = 1920, height = 1080;
	float distance = 15; // the column's distance: the second cascade, softShadow's
	std::vector<float> overdraw {1, 4, 16, 64};
	int small = 0;
	int runs = 9;
	std::string out = "partbench-out";
};

struct Cascades {
	EnhancedShadowUniforms uniforms {};
	std::array<Mat4, enhanced::kCascades> textureMatrix; // world -> atlas uv (2 x 2) and depth
};

// renderCascades' set-up for a camera, the casters aside.
Cascades setUpCascades(const Camera& camera, float aspect, bool soft)
{
	Cascades c;
	EnhancedShadowUniforms& u = c.uniforms;
	const float size = static_cast<float>(kCascadeSize);
	const auto far = enhanced::cascadeSplits(camera.nearPlane, kReach, 0.9f);
	const float tanY = std::tan(camera.fovY * 0.5f);
	const Vec3f forward = camera.forward();
	const Vec3f up {0, 1, 0};
	const float depthRange = kShadowHeadroom * 2;
	float radii[enhanced::kCascades];
	for (int i = 0; i < enhanced::kCascades; ++i) {
		const float nearSplit = i == 0 ? camera.nearPlane : far[static_cast<size_t>(i - 1)];
		const enhanced::SliceSphere sphere = enhanced::sliceSphere(nearSplit, far[static_cast<size_t>(i)], tanY * aspect, tanY);
		const float radius = std::ceil(sphere.radius * 1.25f);
		const float step = radius * 0.25f;
		const Vec3f wanted = camera.position + forward * sphere.distance;
		const Vec3f center {std::round(wanted.x / step) * step, std::round(wanted.y / step) * step,
			std::round(wanted.z / step) * step};
		const Mat4 vp = Mat4::lookAt(center + kTowardsLight * kShadowHeadroom, center, up) * orthographic(radius, depthRange);
		Mat4 quadrant;
		quadrant.at(0, 0) = 0.5f;
		quadrant.at(1, 1) = 0.5f;
		quadrant.at(3, 0) = static_cast<float>(i & 1) * 0.5f;
		quadrant.at(3, 1) = static_cast<float>(i >> 1) * 0.5f;
		c.textureMatrix[static_cast<size_t>(i)] = vp * kClipToTexture * quadrant;
		u.cascadeMatrix[i] = c.textureMatrix[static_cast<size_t>(i)];
		u.cascadeFar[i] = far[static_cast<size_t>(i)];
		u.cascadeBias[i] = (0.05f + 0.0f + 2 * radius / size) / depthRange; // shadowMapDepthBias 0
		radii[i] = radius;
	}
	u.base.params[0] = 0;
	u.base.extra[0] = 0; // shadowIntensityBias
	u.base.extra[1] = 0.8f;
	u.cascadeParams[0] = static_cast<float>(enhanced::kCascades);
	u.cascadeParams[1] = 1.0f / (size * 2);
	u.cascadeParams[2] = 1; // the static atlas is valid
	u.cascadeParams[3] = 1; // enhanced.staticShadows
	u.softParams[0] = 1.0f / depthRange;
	u.softParams[1] = soft ? 0.025f : 0.0f;
	u.softParams[2] = 0;
	for (int i = 0; i < enhanced::kCascades; ++i) {
		u.cascadeTexel[i] = 2 * radii[i] / size;
	}
	u.viewEye[0] = camera.position.x;
	u.viewEye[1] = camera.position.y;
	u.viewEye[2] = camera.position.z;
	u.viewForward[0] = forward.x;
	u.viewForward[1] = forward.y;
	u.viewForward[2] = forward.z;
	return c;
}

// The affine world -> (u, v, depth) map of a cascade, inverted: the world
// point at an atlas uv and a light depth.
struct InverseCascade {
	float a[3][3]; // inverse of the 3 x 3 part
	Vec3f offset;  // the translation row

	explicit InverseCascade(const Mat4& m)
	{
		float b[3][3];
		for (int r = 0; r < 3; ++r) {
			for (int k = 0; k < 3; ++k) {
				b[r][k] = m.at(r, k);
			}
		}
		offset = {m.at(3, 0), m.at(3, 1), m.at(3, 2)};
		const float det = b[0][0] * (b[1][1] * b[2][2] - b[1][2] * b[2][1]) - b[0][1] * (b[1][0] * b[2][2] - b[1][2] * b[2][0])
			+ b[0][2] * (b[1][0] * b[2][1] - b[1][1] * b[2][0]);
		const float k = 1 / det;
		a[0][0] = (b[1][1] * b[2][2] - b[1][2] * b[2][1]) * k;
		a[0][1] = (b[0][2] * b[2][1] - b[0][1] * b[2][2]) * k;
		a[0][2] = (b[0][1] * b[1][2] - b[0][2] * b[1][1]) * k;
		a[1][0] = (b[1][2] * b[2][0] - b[1][0] * b[2][2]) * k;
		a[1][1] = (b[0][0] * b[2][2] - b[0][2] * b[2][0]) * k;
		a[1][2] = (b[0][2] * b[1][0] - b[0][0] * b[1][2]) * k;
		a[2][0] = (b[1][0] * b[2][1] - b[1][1] * b[2][0]) * k;
		a[2][1] = (b[0][1] * b[2][0] - b[0][0] * b[2][1]) * k;
		a[2][2] = (b[0][0] * b[1][1] - b[0][1] * b[1][0]) * k;
	}
	// Row vectors (v * M): world = (uvz - offset) * inverse.
	Vec3f world(float u, float v, float z) const
	{
		const float d[3] = {u - offset.x, v - offset.y, z - offset.z};
		return {d[0] * a[0][0] + d[1] * a[1][0] + d[2] * a[2][0], d[0] * a[0][1] + d[1] * a[1][1] + d[2] * a[2][1],
			d[0] * a[0][2] + d[1] * a[1][2] + d[2] * a[2][2]};
	}
};

// The light depth (0..1) where the ray through an atlas uv first meets a
// horizontal caster at `height` whose footprint `inside` holds; 1 for none.
template <typename Inside>
float casterDepth(const InverseCascade& inv, float u, float v, float height, Inside inside)
{
	const Vec3f p0 = inv.world(u, v, 0), p1 = inv.world(u, v, 1);
	const float dy = p1.y - p0.y;
	if (std::fabs(dy) < 1e-6f) {
		return 1;
	}
	const float z = (height - p0.y) / dy;
	if (z <= 0 || z >= 1) {
		return 1;
	}
	const Vec3f at = p0 + (p1 - p0) * z;
	return inside(at) ? z : 1.0f;
}

// The atlases' depths: the static 2 x 2 (the roof and the ground) and the
// dynamic 2 x 3 (the disc; its Titan row empty).
void fillAtlases(const Cascades& c, std::vector<float>& statics, std::vector<float>& dynamics)
{
	const uint32_t s = kCascadeSize;
	statics.assign(static_cast<size_t>(s) * 2 * s * 2, 1.0f);
	dynamics.assign(static_cast<size_t>(s) * 2 * s * 3, 1.0f);
	for (int i = 0; i < enhanced::kCascades; ++i) {
		const InverseCascade inv(c.textureMatrix[static_cast<size_t>(i)]);
		const uint32_t x0 = (i & 1) * s, y0 = (i >> 1) * s;
		for (uint32_t y = 0; y < s; ++y) {
			for (uint32_t x = 0; x < s; ++x) {
				const float u = (static_cast<float>(x0 + x) + 0.5f) / static_cast<float>(2 * s);
				const float v = (static_cast<float>(y0 + y) + 0.5f) / static_cast<float>(2 * s);
				const float roof = casterDepth(inv, u, v, kRoofHeight, [](const Vec3f& p) {
					return p.x < 0 && p.x > -60 && p.z > 0 && p.z < 60;
				});
				const float ground = casterDepth(inv, u, v, 0, [](const Vec3f&) { return true; });
				statics[static_cast<size_t>(y0 + y) * 2 * s + x0 + x] = std::min(roof, ground);
				// The dynamic atlas: the same quadrant in its upper two thirds.
				const float disc = casterDepth(inv, u, v, g_discCenter.y, [](const Vec3f& p) {
					const float dx = p.x - g_discCenter.x, dz = p.z - g_discCenter.z;
					return dx * dx + dz * dz < kDiscRadius * kDiscRadius;
				});
				dynamics[static_cast<size_t>(y0 + y) * 2 * s + x0 + x] = disc;
			}
		}
	}
}

SDL_GPUTexture* uploadFloatTexture(SDL_GPUDevice* device, uint32_t width, uint32_t height, const std::vector<float>& data)
{
	SDL_GPUTextureCreateInfo info {};
	info.type = SDL_GPU_TEXTURETYPE_2D;
	info.format = SDL_GPU_TEXTUREFORMAT_R32_FLOAT;
	info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
	info.width = width;
	info.height = height;
	info.layer_count_or_depth = 1;
	info.num_levels = 1;
	SDL_GPUTexture* texture = SDL_CreateGPUTexture(device, &info);
	const uint32_t bytes = width * height * 4;
	SDL_GPUTransferBufferCreateInfo transferInfo {SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, bytes, 0};
	SDL_GPUTransferBuffer* transfer = SDL_CreateGPUTransferBuffer(device, &transferInfo);
	std::memcpy(SDL_MapGPUTransferBuffer(device, transfer, false), data.data(), bytes);
	SDL_UnmapGPUTransferBuffer(device, transfer);
	SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(device);
	SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(commands);
	SDL_GPUTextureTransferInfo source {transfer, 0, width, height};
	SDL_GPUTextureRegion region {};
	region.texture = texture;
	region.w = width;
	region.h = height;
	region.d = 1;
	SDL_UploadToGPUTexture(copy, &source, &region, false);
	SDL_EndGPUCopyPass(copy);
	SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(commands);
	SDL_WaitForGPUFences(device, true, &fence, 1);
	SDL_ReleaseGPUFence(device, fence);
	SDL_ReleaseGPUTransferBuffer(device, transfer);
	return texture;
}

// A depth atlas seeded from floats (LevelRendererEnhanced's shadowDepthCopy).
SDL_GPUTexture* depthAtlas(GpuContext& gpu, uint32_t width, uint32_t height, const std::vector<float>& depths)
{
	SDL_GPUDevice* device = gpu.device();
	SDL_GPUTexture* source = uploadFloatTexture(device, width, height, depths);
	SDL_GPUTexture* atlas = gpu.createShadowMap(width, height);
	SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(device);
	SDL_GPUDepthStencilTargetInfo depth {};
	depth.texture = atlas;
	depth.clear_depth = 1.0f;
	depth.load_op = SDL_GPU_LOADOP_CLEAR;
	depth.store_op = SDL_GPU_STOREOP_STORE;
	depth.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
	depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
	SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(commands, nullptr, 0, &depth);
	SDL_BindGPUGraphicsPipeline(pass, gpu.enhancedPipelines().shadowDepthCopy);
	const SDL_GPUTextureSamplerBinding binding {source, gpu.pointSampler()};
	SDL_BindGPUFragmentSamplers(pass, 0, &binding, 1);
	SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
	SDL_EndGPURenderPass(pass);
	SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(commands);
	SDL_WaitForGPUFences(device, true, &fence, 1);
	SDL_ReleaseGPUFence(device, fence);
	SDL_ReleaseGPUTexture(device, source);
	return atlas;
}

// A soft round puff: white, alpha falling off from the middle.
SDL_GPUTexture* puffTexture(GpuContext& gpu)
{
	const uint32_t n = 64;
	std::vector<uint8_t> rgba(n * n * 4);
	for (uint32_t y = 0; y < n; ++y) {
		for (uint32_t x = 0; x < n; ++x) {
			const float dx = (static_cast<float>(x) + 0.5f) / n * 2 - 1, dy = (static_cast<float>(y) + 0.5f) / n * 2 - 1;
			const float r = std::sqrt(dx * dx + dy * dy);
			const float a = std::clamp(1 - r, 0.0f, 1.0f);
			uint8_t* p = &rgba[(y * n + x) * 4];
			p[0] = p[1] = p[2] = 255;
			p[3] = static_cast<uint8_t>(std::lround(a * a * 0.7f * 255));
		}
	}
	gpu.flushUploads();
	SDL_GPUTexture* texture = gpu.createRgbaTexture(n, n, rgba.data());
	gpu.flushUploads();
	return texture;
}

// The sun- and shadow-lit colours (LightSettings' effectSunColor and effectShadowColor).
const float kSun[3] = {1.0f, 0.95f, 0.85f};
const float kShadow[3] = {0.35f, 0.4f, 0.5f};
const float kSmoke[3] = {0.75f, 0.75f, 0.75f};

void pushSprite(std::vector<Vertex>& out, const Vec3f& at, float size, float rotation)
{
	// Four corners, drawn indexed as buildParticleBuffer's sprites are (GpuContext::quadIndices).
	static const float corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
	for (const auto& corner : corners) {
		Vertex v {};
		v.lightmapCoord[0] = 1; // takes all of the shadow (lightMapOffset 0)
		v.position[0] = at.x;
		v.position[1] = at.y;
		v.position[2] = at.z;
		for (int k = 0; k < 3; ++k) {
			v.normal[k] = kSmoke[k] * kSun[k]; // particleLight's sunlit colour, baked
			v.tangent[k] = kSmoke[k];
		}
		v.weight = 1;
		v.texCoord[0] = corner[0];
		v.texCoord[1] = corner[1];
		v.crackCoord[0] = 1; // one frame, the whole texture
		v.crackCoord[1] = 1;
		v.part = size;
		v.part2 = rotation;
		out.push_back(v);
	}
}

void pushPlaced(std::vector<Vertex>& out, const Vec3f& at, float u, float v)
{
	Vertex w {};
	w.position[0] = at.x;
	w.position[1] = at.y;
	w.position[2] = at.z;
	for (int k = 0; k < 3; ++k) {
		w.normal[k] = kSmoke[k] * kSun[k];
		w.tangent[k] = kSmoke[k];
	}
	w.weight = 1;
	w.lightmapCoord[0] = u;
	w.lightmapCoord[1] = v;
	w.part = -1;
	out.push_back(w);
}

struct Scene {
	std::vector<Vertex> vertices; // the sprites (four vertices each), then the placed triangles
	uint32_t quadVertices = 0; // the sprites' share of `vertices`
	int sprites = 0;
	float overdraw = 0; // screens' worth (ParticleCoverage.h)
};

// The smoke column at `distance`, as many 1.5..3 m sprites as give `overdraw`
// screens, and a 30 m trail ribbon 3 m up across the roof's shadow edge.
Scene smokeColumn(const CoverageView& view, float distance, float overdraw)
{
	Scene scene;
	std::mt19937 random(2142);
	std::uniform_real_distribution<float> unit(0, 1);
	while (scene.overdraw < overdraw) {
		const float angle = unit(random) * 6.2831853f, radius = std::sqrt(unit(random)) * 3;
		const Vec3f at {std::cos(angle) * radius, 1 + unit(random) * 9, distance + std::sin(angle) * radius};
		const float size = 1.5f + unit(random) * 1.5f;
		pushSprite(scene.vertices, at, size, unit(random) * 6.2831853f);
		scene.overdraw += spriteScreenShare(view, at, size);
		++scene.sprites;
	}
	scene.quadVertices = static_cast<uint32_t>(scene.vertices.size());
	// The ribbon: 20 segments of 1.5 m, 0.8 m wide, two triangles each.
	for (int i = 0; i < 20; ++i) {
		const float x0 = -15 + 1.5f * static_cast<float>(i), x1 = x0 + 1.5f;
		const Vec3f a {x0, 2.6f, distance - 2}, b {x1, 2.6f, distance - 2}, c {x1, 3.4f, distance - 2}, d {x0, 3.4f, distance - 2};
		const float u0 = static_cast<float>(i) / 20, u1 = static_cast<float>(i + 1) / 20;
		pushPlaced(scene.vertices, a, u0, 1);
		pushPlaced(scene.vertices, b, u1, 1);
		pushPlaced(scene.vertices, c, u1, 0);
		pushPlaced(scene.vertices, a, u0, 1);
		pushPlaced(scene.vertices, c, u1, 0);
		pushPlaced(scene.vertices, d, u0, 0);
		scene.overdraw += triangleScreenShare(view, a, b, c) + triangleScreenShare(view, a, c, d);
	}
	return scene;
}

// `count` small sprites (0.1..0.3 m) spread 25..45 m out across the roof's edge.
Scene dust(const CoverageView& view, int count)
{
	Scene scene;
	std::mt19937 random(42);
	std::uniform_real_distribution<float> unit(0, 1);
	for (int i = 0; i < count; ++i) {
		const Vec3f at {-15 + unit(random) * 30, 0.5f + unit(random) * 8, 25 + unit(random) * 20};
		const float size = 0.1f + unit(random) * 0.2f;
		pushSprite(scene.vertices, at, size, unit(random) * 6.2831853f);
		scene.overdraw += spriteScreenShare(view, at, size);
		++scene.sprites;
	}
	scene.quadVertices = static_cast<uint32_t>(scene.vertices.size());
	return scene;
}

enum Variant { Retail, FragSoft, VertSoft, FragPcf, VertPcf, VariantCount };
const char* const kVariantNames[VariantCount] = {"retail", "frag-soft", "vert-soft", "frag-pcf", "vert-pcf"};

struct Bench {
	GpuContext& gpu;
	GpuContext::Target target;
	SDL_GPUTexture* puff = nullptr;
	SDL_GPUTexture* staticAtlas = nullptr;
	SDL_GPUTexture* dynamicAtlas = nullptr;
	ParticleUniforms particles {};
	LightingUniforms lighting {};
	Cascades soft, pcf;
	uint32_t quadVertices = 0; // the case's sprites: the first vertices, drawn indexed

	// One pass: clear, then the vertices with the variant's pipeline
	// (drawParticles' bindings); `draw` false: the clear alone.
	void pass(SDL_GPUCommandBuffer* commands, SDL_GPUBuffer* buffer, uint32_t count, Variant variant, bool draw)
	{
		SDL_GPUColorTargetInfo color {};
		color.texture = target.color;
		color.clear_color = {0.55f, 0.62f, 0.7f, 1};
		color.load_op = SDL_GPU_LOADOP_CLEAR;
		color.store_op = SDL_GPU_STOREOP_STORE;
		SDL_GPUDepthStencilTargetInfo depth {};
		depth.texture = target.depth;
		depth.clear_depth = 1;
		depth.load_op = SDL_GPU_LOADOP_CLEAR;
		depth.store_op = SDL_GPU_STOREOP_DONT_CARE;
		depth.stencil_load_op = SDL_GPU_LOADOP_CLEAR;
		depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
		SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(commands, &color, 1, &depth);
		if (draw) {
			const GpuContext::EnhancedPipelines& p = gpu.enhancedPipelines();
			const bool shade = variant != Retail;
			const bool perVertex = variant == VertSoft || variant == VertPcf;
			const Cascades& c = variant == FragPcf || variant == VertPcf ? pcf : soft;
			SDL_BindGPUGraphicsPipeline(pass, perVertex ? p.particleVertexShadows : shade ? p.particle : gpu.particlePipeline(false));
			SDL_PushGPUVertexUniformData(commands, 0, &particles, sizeof(particles));
			LightingUniforms fog = lighting;
			if (!shade) {
				fog.material[0] = fog.material[1] = fog.material[2] = 0;
			}
			SDL_PushGPUFragmentUniformData(commands, 0, &fog, sizeof(fog));
			if (shade) {
				SDL_GPUTextureSamplerBinding maps[2] = {{dynamicAtlas, gpu.shadowSampler()}, {staticAtlas, gpu.shadowSampler()}};
				if (perVertex) {
					SDL_PushGPUVertexUniformData(commands, 1, &c.uniforms, sizeof(c.uniforms));
					SDL_BindGPUVertexSamplers(pass, 0, maps, 2);
				} else {
					SDL_PushGPUFragmentUniformData(commands, 1, &c.uniforms, sizeof(c.uniforms));
					SDL_BindGPUFragmentSamplers(pass, 1, maps, 2);
				}
			}
			SDL_GPUBufferBinding binding {buffer, 0};
			SDL_BindGPUVertexBuffers(pass, 0, &binding, 1);
			SDL_GPUTextureSamplerBinding sampler {puff, gpu.clampSampler()};
			SDL_BindGPUFragmentSamplers(pass, 0, &sampler, 1);
			SDL_GPUBufferBinding indices {gpu.quadIndices(0), 0};
			if (quadVertices > 0 && indices.buffer) {
				SDL_BindGPUIndexBuffer(pass, &indices, SDL_GPU_INDEXELEMENTSIZE_32BIT);
				SDL_DrawGPUIndexedPrimitives(pass, quadVertices / 4 * 6, 1, 0, 0, 0);
			}
			if (count > quadVertices) {
				SDL_DrawGPUPrimitives(pass, count - quadVertices, 1, quadVertices, 0);
			}
		}
		SDL_EndGPURenderPass(pass);
	}

	// Seconds from submit to the fence for `repeat` passes.
	double timed(SDL_GPUBuffer* buffer, uint32_t count, Variant variant, bool draw, int repeat)
	{
		SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(gpu.device());
		for (int i = 0; i < repeat; ++i) {
			pass(commands, buffer, count, variant, draw);
		}
		const auto start = std::chrono::steady_clock::now();
		SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(commands);
		SDL_WaitForGPUFences(gpu.device(), true, &fence, 1);
		const auto end = std::chrono::steady_clock::now();
		SDL_ReleaseGPUFence(gpu.device(), fence);
		return std::chrono::duration<double>(end - start).count();
	}
};

struct Timing {
	double median = 0, p95 = 0;
};

Timing measure(Bench& bench, SDL_GPUBuffer* buffer, uint32_t count, Variant variant, int runs)
{
	// Enough passes a submit for about 100 ms, at least one.
	bench.timed(buffer, count, variant, true, 1); // warm-up (pipeline, caches)
	const double one = bench.timed(buffer, count, variant, true, 1);
	const int repeat = std::clamp(static_cast<int>(0.1 / std::max(one, 1e-6)), 1, 200);
	std::vector<double> drawn, empty;
	for (int r = 0; r < runs; ++r) {
		drawn.push_back(bench.timed(buffer, count, variant, true, repeat) / repeat);
		empty.push_back(bench.timed(buffer, count, variant, false, repeat) / repeat);
	}
	std::sort(drawn.begin(), drawn.end());
	std::sort(empty.begin(), empty.end());
	const double base = empty[empty.size() / 2];
	Timing t;
	t.median = std::max(drawn[drawn.size() / 2] - base, 0.0) * 1e3;
	t.p95 = std::max(drawn[std::min(drawn.size() - 1, drawn.size() * 95 / 100)] - base, 0.0) * 1e3;
	return t;
}

struct Difference {
	double mean = 0;
	int most = 0;
	double over2 = 0; // share of pixels
};

Difference compare(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b)
{
	Difference d;
	const size_t pixels = a.size() / 4;
	size_t over = 0;
	double sum = 0;
	for (size_t i = 0; i < pixels; ++i) {
		int worst = 0;
		for (int k = 0; k < 3; ++k) {
			worst = std::max(worst, std::abs(static_cast<int>(a[i * 4 + k]) - static_cast<int>(b[i * 4 + k])));
		}
		sum += worst;
		d.most = std::max(d.most, worst);
		over += worst > 2 ? 1 : 0;
	}
	d.mean = sum / static_cast<double>(pixels);
	d.over2 = static_cast<double>(over) / static_cast<double>(pixels);
	return d;
}

std::vector<float> parseList(const char* text)
{
	std::vector<float> values;
	for (const char* p = text; *p;) {
		char* end = nullptr;
		values.push_back(std::strtof(p, &end));
		p = *end == ',' ? end + 1 : end;
		if (end == p && *p) {
			break;
		}
	}
	return values;
}

} // namespace

int main(int argc, char** argv)
{
	Options options;
	for (int i = 1; i + 1 < argc; i += 2) {
		const std::string key = argv[i];
		const char* value = argv[i + 1];
		if (key == "--width") {
			options.width = static_cast<uint32_t>(std::atoi(value));
		} else if (key == "--height") {
			options.height = static_cast<uint32_t>(std::atoi(value));
		} else if (key == "--distance") {
			options.distance = std::strtof(value, nullptr);
		} else if (key == "--overdraw") {
			options.overdraw = parseList(value);
		} else if (key == "--small") {
			options.small = std::atoi(value);
		} else if (key == "--runs") {
			options.runs = std::max(1, std::atoi(value));
		} else if (key == "--out") {
			options.out = value;
		} else {
			std::fprintf(stderr, "partbench: unknown option %s\n", key.c_str());
			return 2;
		}
	}
	// The GPU device wants the video subsystem; with no display, SDL's offscreen driver.
	if (!SDL_Init(SDL_INIT_VIDEO)) {
		SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
		if (!SDL_Init(SDL_INIT_VIDEO)) {
			std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
			return 1;
		}
	}
	std::string error;
	std::unique_ptr<GpuContext> gpu = GpuContext::create(nullptr, error);
	if (!gpu) {
		std::fprintf(stderr, "partbench: %s\n", error.c_str());
		return 1;
	}
	const GpuContext::EnhancedPipelines& p = gpu->enhancedPipelines();
	if (!p.particle || !p.particleVertexShadows || !p.shadowDepthCopy) {
		std::fprintf(stderr, "partbench: the enhanced particle pipelines didn't build on this device\n");
		return 1;
	}
	std::filesystem::create_directories(options.out);
	g_discCenter.z = options.distance - 6;
	const float aspect = static_cast<float>(options.width) / static_cast<float>(options.height);
	Camera camera;
	camera.position = {0, 1.8f, 0};
	camera.pitch = 0.12f;
	camera.fovY = 1.0f;
	camera.nearPlane = 0.5f;

	Bench bench {*gpu, {}, nullptr, nullptr, nullptr, {}, {}, {}, {}};
	bench.target = gpu->createOffscreenTarget(options.width, options.height);
	bench.puff = puffTexture(*gpu);
	bench.soft = setUpCascades(camera, aspect, true);
	bench.pcf = setUpCascades(camera, aspect, false);
	std::vector<float> statics, dynamics;
	fillAtlases(bench.soft, statics, dynamics);
	bench.staticAtlas = depthAtlas(*gpu, kCascadeSize * 2, kCascadeSize * 2, statics);
	bench.dynamicAtlas = depthAtlas(*gpu, kCascadeSize * 2, kCascadeSize * 3, dynamics);
	bench.particles.viewProjection = camera.view() * Mat4::perspective(camera.fovY, aspect, camera.nearPlane, 6000.0f);
	const Vec3f right = camera.right();
	const Vec3f up = cross(camera.forward(), right) * -1.0f;
	bench.particles.cameraRight[0] = right.x;
	bench.particles.cameraRight[1] = right.y;
	bench.particles.cameraRight[2] = right.z;
	bench.particles.cameraUp[0] = up.x;
	bench.particles.cameraUp[1] = up.y;
	bench.particles.cameraUp[2] = up.z;
	for (int k = 0; k < 3; ++k) {
		bench.lighting.material[k] = kShadow[k] - kSun[k]; // defaultEffectLightAffectionFactor 1
	}
	bench.lighting.material[3] = particleMaterialFlags(false, false);

	const CoverageView view = coverageView(camera.position, camera.forward(), right, camera.fovY, aspect, camera.nearPlane);
	std::printf("partbench: %s, %ux%u, column at %.0f m, cascades %u texels to %.0f m\n",
		SDL_GetGPUDeviceDriver(gpu->device()), options.width, options.height, options.distance, kCascadeSize, kReach);
	std::printf("%-10s %8s %8s %8s | %s\n", "case", "sprites", "screens", "vertices", "ms median/p95 per pass");

	struct Case {
		std::string name;
		Scene scene;
	};
	std::vector<Case> cases;
	for (const float overdraw : options.overdraw) {
		char name[32];
		std::snprintf(name, sizeof name, "smoke-x%g", overdraw);
		cases.push_back({name, smokeColumn(view, options.distance, overdraw)});
	}
	if (options.small > 0) {
		cases.push_back({"dust-" + std::to_string(options.small), dust(view, options.small)});
	}
	for (Case& c : cases) {
		SDL_GPUBuffer* buffer = gpu->createBuffer(SDL_GPU_BUFFERUSAGE_VERTEX, c.scene.vertices.data(),
			static_cast<uint32_t>(c.scene.vertices.size() * sizeof(Vertex)));
		gpu->quadIndices(c.scene.quadVertices / 4);
		gpu->flushUploads();
		bench.quadVertices = c.scene.quadVertices;
		const uint32_t count = static_cast<uint32_t>(c.scene.vertices.size());
		std::printf("%-10s %8d %8.1f %8u |", c.name.c_str(), c.scene.sprites, c.scene.overdraw, count);
		for (int v = 0; v < VariantCount; ++v) {
			const Timing t = measure(bench, buffer, count, static_cast<Variant>(v), options.runs);
			std::printf(" %s %.3f/%.3f", kVariantNames[v], t.median, t.p95);
			std::fflush(stdout);
		}
		std::printf("\n");
		// The pictures: one frame of each variant.
		std::vector<uint8_t> frames[VariantCount];
		for (int v = 0; v < VariantCount; ++v) {
			SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(gpu->device());
			bench.pass(commands, buffer, count, static_cast<Variant>(v), true);
			SDL_SubmitGPUCommandBuffer(commands);
			gpu->readPixels(bench.target, frames[v]);
			writePng(options.out + "/" + c.name + "-" + kVariantNames[v] + ".png", options.width, options.height, frames[v]);
		}
		const auto line = [&](const char* label, Variant a, Variant b) {
			const Difference d = compare(frames[a], frames[b]);
			std::printf("  image %-22s mean %.3f max %3d over-2 %.2f%%\n", label, d.mean, d.most, d.over2 * 100);
		};
		line("vert-soft vs frag-soft", VertSoft, FragSoft);
		line("vert-pcf vs frag-pcf", VertPcf, FragPcf);
		line("frag-soft vs retail", FragSoft, Retail); // how much the shadow shows at all
		SDL_ReleaseGPUBuffer(gpu->device(), buffer);
	}
	SDL_ReleaseGPUTexture(gpu->device(), bench.puff);
	SDL_ReleaseGPUTexture(gpu->device(), bench.staticAtlas);
	SDL_ReleaseGPUTexture(gpu->device(), bench.dynamicAtlas);
	gpu->releaseTarget(bench.target);
	gpu.reset();
	SDL_Quit();
	return 0;
}
