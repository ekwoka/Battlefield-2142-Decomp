// LevelRenderer's dynamic shadows, hemi map, sky layers and
// post-production (see LevelRenderer.h and PostProduction.h).
#include "LevelRenderer.h"
#include "BundledShadow.h"
#include "MeshQueues.h"
#include "OvergrowthLod.h"
#include "SceneMath.h"

#include "IO/File/FileManager.h"
#include "Scene/EffectSettings.h"
#include "Scene/LightSettings.h"
#include "Texture/DdsFile.h"
#include "Scene/PostProductionSettings.h"
#include "Terrain/Heightmap.h"
#include "World/Object.h"
#include "World/ObjectTemplateManager.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace dice::hfe::render {

namespace {

// The region's half side by quality (VideoSettings 1 low, 2 medium, 3
// high) over shadowMapDepthDistance (40 m), and the map's size.
float shadowRadius(const scene::ShadowSettings& s)
{
	return shadowRegionRadius(s.quality, s.shadowMapDepthDistance);
}

uint32_t shadowMapSize(const scene::ShadowSettings& s)
{
	return shadowMapTexels(s.quality, s.shadowMapSize);
}

} // namespace

// ---- poses -----------------------------------------------------------------

const std::vector<anim::Matrix>& LevelRenderer::poseFor(const Instance& instance, float seconds)
{
	const auto found = m_poses.find(&instance);
	if (found != m_poses.end()) {
		return found->second;
	}
	std::vector<anim::Matrix>& pose = m_poses[&instance];
	if (instance.skeleton
		&& !(m_sources && m_sources->skeletonPose && instance.object != 0
			&& m_sources->skeletonPose(instance.object, *instance.skeleton, pose))) {
		if (instance.wornKit) {
			pose.clear(); // not worn (dropped): unskinned, as before
			return pose;
		}
		float frame = seconds * anim::kFramesPerSecond;
		if (instance.animation && instance.animationDuration > 0.0f) {
			frame = seconds * static_cast<float>(instance.animation->frameCount) / instance.animationDuration;
		}
		pose = anim::evaluatePose(*instance.skeleton, instance.animation.get(), frame);
	}
	return pose;
}

void LevelRenderer::skinPalette(const GpuMesh& mesh, const Submesh& submesh, const std::vector<anim::Matrix>& pose,
	TransformUniforms& transforms)
{
	// Bone palette of this material's rig: mesh -> bone -> world.
	const auto& rig = mesh.rigs[static_cast<size_t>(submesh.rig)];
	for (size_t b = 0; b < rig.size() && b < static_cast<size_t>(kMaxMeshParts); ++b) {
		const int node = rig[b].node;
		const anim::Matrix skin = node >= 0 && static_cast<size_t>(node) < pose.size()
			? anim::multiply(rig[b].meshToBone, pose[static_cast<size_t>(node)])
			: rig[b].meshToBone;
		std::copy(skin.begin(), skin.end(), transforms.parts[b].m.begin());
	}
}

// ---- the hemi map ------------------------------------------------------------

void LevelRenderer::loadHemiMap(const LevelSources& sources)
{
	m_hemiMap = nullptr;
	if (!sources.hemi || sources.hemi->baseHemiMap.empty() || sources.hemi->size <= 0) {
		return;
	}
	m_hemiMap = texture(sources.files, sources.hemi->baseHemiMap + ".dds");
	m_stats.hemiMap = m_hemiMap != nullptr;
	// Its alpha (the sun's occlusion) on the CPU for the particles' lighting
	// (Particles.fx psParticleHigh samples it per particle: texCoords2): a
	// level of at most 512 texels across, BC3's alpha blocks decoded.
	m_hemiAlpha.clear();
	m_hemiAlphaSize = 0;
	std::vector<uint8_t> data;
	const auto image = sources.files.readFile(sources.hemi->baseHemiMap + ".dds", data) ? texture::parseDds(data) : std::nullopt;
	if (!image || image->faces.empty() || image->faces[0].empty()) {
		return;
	}
	const auto& levels = image->faces[0];
	size_t level = 0;
	while (level + 1 < levels.size() && levels[level].width > 512) {
		++level;
	}
	const texture::TextureLevel& l = levels[level];
	if (l.width != l.height || l.width < 4) {
		return;
	}
	const uint32_t n = l.width;
	m_hemiAlpha.assign(static_cast<size_t>(n) * n, 255);
	m_hemiAlphaSize = n;
	if (image->format == texture::TextureFormat::RGBA8) {
		for (size_t i = 0; i < m_hemiAlpha.size() && i * 4 + 3 < l.data.size(); ++i) {
			m_hemiAlpha[i] = l.data[i * 4 + 3];
		}
		return;
	}
	if (image->format != texture::TextureFormat::BC3) {
		return; // DXT1/3: none (or 4-bit) alpha; taken as unoccluded
	}
	const uint32_t blocks = n / 4;
	for (uint32_t by = 0; by < blocks; ++by) {
		for (uint32_t bx = 0; bx < blocks; ++bx) {
			const size_t at = (static_cast<size_t>(by) * blocks + bx) * 16;
			if (at + 8 > l.data.size()) {
				return;
			}
			uint8_t alpha[16];
			decodeBc3Alpha(&l.data[at], alpha);
			for (int p = 0; p < 16; ++p) {
				m_hemiAlpha[static_cast<size_t>(by * 4 + p / 4) * n + bx * 4 + p % 4] = alpha[p];
			}
		}
	}
}

float LevelRenderer::hemiShadowAt(float x, float z) const
{
	// HemiMapInfo: uv = ((p + size / 2).xz - corner.xz) / size, v flipped (vsParticle).
	if (m_hemiAlpha.empty() || !m_sources || !m_sources->hemi || m_sources->hemi->size <= 0) {
		return 1;
	}
	const scene::HemiMapSettings& h = *m_sources->hemi;
	const int n = static_cast<int>(m_hemiAlphaSize);
	int px = 0, py = 0;
	hemiMapTexel(x, z, h.offset[0], h.offset[2], h.size, n, px, py);
	return static_cast<float>(m_hemiAlpha[static_cast<size_t>(py) * static_cast<size_t>(n) + static_cast<size_t>(px)]) / 255.0f;
}

// ---- the SimpleShadowmap -----------------------------------------------------

void LevelRenderer::loadSimpleShadowmap(const LevelSources& sources)
{
	// 0x100aa290: GSLevelDirectory + GSLoadLevel + "/SimpleShadowmap.raw"
	// and "/SimpleShadowmapIO.raw" (server.zip; the archive's name is
	// lower case, the file system's lookups aren't case-sensitive), N half
	// the cluster's heightmapSize (its slot 0x2c).
	std::vector<uint8_t> occlusion, io;
	if (!sources.files.readFile(sources.levelPath + "SimpleShadowmap.raw", occlusion)) {
		occlusion.clear();
	}
	if (!sources.files.readFile(sources.levelPath + "SimpleShadowmapIO.raw", io)) {
		io.clear();
	}
	int n = sources.heightmaps.heightmapSize() / 2;
	if (n <= 0 && !occlusion.empty()) {
		n = static_cast<int>(std::lround(std::sqrt(static_cast<double>(occlusion.size()))));
	}
	m_simpleShadowmap.load(n, occlusion, io);
}

// The factor on a bundled or skinned mesh's sun and specular colours
// (0x100c3880 / 0x100c5030 / 0x10162070, SimpleShadowmap.h), encoded for
// LightingUniforms::layers[3]: 0 for none, else 1 + the factor.
//   - A bundled mesh takes it unless it is drawn with the shadowed
//     technique (flag 0x1000: the shadow quality (video setting 4) over 2
//     and the mesh in the dynamic map this frame, 0x80); a skinned mesh
//     always.
//   - The original casts three rays a mesh every other frame (0x100c2b70 /
//     0x10160e90): the height over the ground 6 m down (the rewrite's
//     meets only the terrain, as HeightOverTerrain's) and the one 150 m up
//     (+600 / +0x54), for which the rewrite takes the IO map's indoors: a
//     roof over what the lightmapper called indoors and none outdoors.
float LevelRenderer::simpleShadowFor(const Mat4& world, bool skinned, bool shadowCaster) const
{
	if (!m_simpleShadowmap.loaded()) {
		return 0;
	}
	const scene::ShadowSettings* settings = m_sources ? m_sources->shadows : nullptr;
	if (!skinned && shadowCaster && m_shadow.enabled && settings && settings->quality > 2) {
		return 0;
	}
	const float x = world.at(3, 0), y = world.at(3, 1), z = world.at(3, 2);
	const terrain::Heightmap* heightmap = m_sources ? m_sources->heightmaps.primary() : nullptr;
	const float height = simpleShadowHeight(heightmap ? y - heightmap->heightAt(x, z) : -1.0f);
	const float occlusion = m_simpleShadowmap.occlusionAt(x, z);
	const float outdoors = m_simpleShadowmap.outdoorsAt(x, z);
	const bool useSunScaling = skinned && m_sources && m_sources->renderer && m_sources->renderer->useSunScaling;
	return 1 + simpleShadowSunScale(occlusion, outdoors, outdoors < 0.5f, height, useSunScaling);
}

// ---- the dynamic shadows -------------------------------------------------------

void LevelRenderer::useShadows(SDL_GPUCommandBuffer* commands, SDL_GPURenderPass* pass, uint32_t slot,
	uint32_t firstSampler, bool hemi, bool undergrowth)
{
	if (m_gpu.enhancedLit()) { // the lit pipelines' enhanced variants (Enhanced/LevelRendererEnhanced.cpp)
		useEnhancedShadows(commands, pass, slot, firstSampler, hemi, undergrowth);
		return;
	}
	ShadowUniforms uniforms = m_shadowUniforms;
	uniforms.extra[2] = undergrowth ? 1.0f : 0.0f;
	SDL_PushGPUFragmentUniformData(commands, slot, &uniforms, sizeof(uniforms));
	SDL_GPUTexture* empty = m_gpu.emptyShadowMap();
	SDL_GPUTextureSamplerBinding samplers[3] = {
		{m_shadow.enabled && m_shadowDynamic ? m_shadowDynamic : empty, m_gpu.shadowSampler()},
		{m_shadow.enabled && m_shadowStatic && m_shadowStaticValid ? m_shadowStatic : empty, m_gpu.shadowSampler()},
		{m_hemiMap ? m_hemiMap : m_gpu.whiteTexture(), m_gpu.clampSampler()},
	};
	SDL_BindGPUFragmentSamplers(pass, firstSampler, samplers, hemi ? 3 : 2);
}

// RendDX9 fits a perspective (LSPSM/TSM) shadow map to the view each frame
// (the light manager's shadow frustums, 0x1012b190..); this keeps an
// orthographic one over a square region along the sun, centred ahead of the
// camera and snapped to a quarter of its side so the static map is redrawn
// only when the camera has moved that far.
void LevelRenderer::renderShadows(SDL_GPUCommandBuffer* commands, const Camera& camera,
	const scene::LightSettings& lights, float seconds)
{
	const scene::ShadowSettings defaults;
	const scene::ShadowSettings& settings = m_sources && m_sources->shadows ? *m_sources->shadows : defaults;
	const ShadowUniforms previous = m_shadowUniforms;
	m_shadowUniforms = ShadowUniforms {};
	// The hemi map's constants go with the shadows' (one block).
	if (m_hemiMap && m_sources && m_sources->hemi) {
		const scene::HemiMapSettings& hemi = *m_sources->hemi;
		m_shadowUniforms.hemiConstants[0] = hemi.offset[0];
		m_shadowUniforms.hemiConstants[1] = hemi.offset[2];
		m_shadowUniforms.hemiConstants[2] = hemi.size;
		m_shadowUniforms.hemiConstants[3] = lights.hemiLerpBias;
		// Inside a Titan HemiMapSkyColor is 1.3 grey, not the level's sky (0x1002dc48).
		m_shadowUniforms.hemiSky[0] = m_cameraInTitan ? 1.3f : lights.skyColor[0];
		m_shadowUniforms.hemiSky[1] = m_cameraInTitan ? 1.3f : lights.skyColor[1];
		m_shadowUniforms.hemiSky[2] = m_cameraInTitan ? 1.3f : lights.skyColor[2];
		m_shadowUniforms.hemiSky[3] = m_cameraInTitan ? 2 : 1;
	}
	if (m_enh.csm) { // the cascades take over (renderCascades)
		m_shadow.enabled = false;
		return;
	}
	// No enableSun gate: retail's shadow draw (LightManager slot 0x1a4, 0x10127420) checks the
	// sun object, dynamicShadowsEnabled and +0x755, never the flag enableSun sets (0x1014a540).
	m_shadow.enabled = settings.dynamicShadowsEnabled && settings.quality > 0 &&
		m_gpu.emptyShadowMap() != nullptr;
	if (!m_shadow.enabled) {
		return;
	}
	const uint32_t size = shadowMapSize(settings);
	if (size != m_shadowMapSize) {
		SDL_GPUDevice* device = m_gpu.device();
		if (m_shadowDynamic) {
			SDL_ReleaseGPUTexture(device, m_shadowDynamic);
		}
		if (m_shadowStatic) {
			SDL_ReleaseGPUTexture(device, m_shadowStatic);
		}
		m_shadowDynamic = m_gpu.createShadowMap(size);
		m_shadowStatic = m_gpu.createShadowMap(size);
		m_shadowMapSize = size;
		m_shadowStaticValid = false;
		m_shadowDrawn = false;
	}
	if (!m_shadowDynamic || !m_shadowStatic) {
		m_shadow.enabled = false;
		return;
	}
	// shadowManager.shadowUpdatesEnabled 0 (LM +0x755, read by the shadow
	// pass 0x10127420): the maps aren't redrawn and keep what they hold,
	// with their projection. (shadowUpdateFactor, +0x750, has no reader.)
	if (!settings.shadowUpdatesEnabled && m_shadowDrawn) {
		m_shadowUniforms.shadowMatrix = previous.shadowMatrix;
		std::copy(std::begin(previous.params), std::end(previous.params), m_shadowUniforms.params);
		std::copy(std::begin(previous.extra), std::end(previous.extra), m_shadowUniforms.extra);
		return;
	}
	const float radius = shadowRadius(settings);
	// Ahead of the camera by half the region, snapped to a quarter of it.
	const Vec3f center = shadowRegionCenter(camera.position, camera.forward(), radius);
	const Vec3f towardsLight = normalize(Vec3f {-lights.sunDirection[0], -lights.sunDirection[1], -lights.sunDirection[2]});
	const Vec3f up = std::fabs(towardsLight.y) > 0.99f ? Vec3f {0, 0, 1} : Vec3f {0, 1, 0};
	const Vec3f eye = center + towardsLight * kShadowHeadroom;
	m_shadow.center = center;
	m_shadow.radius = radius;
	m_shadow.depth = kShadowHeadroom * 2;
	m_shadow.size = size;
	m_shadow.viewProjection = Mat4::lookAt(eye, center, up) * orthographic(radius, m_shadow.depth);
	static const bool redraw = std::getenv("BF2142_SHADOW_REDRAW") != nullptr; // the static map every frame (its cost)
	const bool moved = redraw || !m_shadowStaticValid || std::fabs(center.x - m_shadowStaticCenter.x) > 0.01f ||
		std::fabs(center.y - m_shadowStaticCenter.y) > 0.01f || std::fabs(center.z - m_shadowStaticCenter.z) > 0.01f ||
		m_shadowStaticInstances != m_instances.size();
	if (settings.dynamicStaticMeshShadowsEnabled && settings.shadowMapIncludeStaticMeshes && moved) {
		drawShadowCasters(commands, m_shadowStatic, true, seconds);
		m_shadowStaticValid = true;
		m_shadowStaticCenter = center;
		m_shadowStaticInstances = m_instances.size();
	} else if (!(settings.dynamicStaticMeshShadowsEnabled && settings.shadowMapIncludeStaticMeshes)) {
		m_shadowStaticValid = false;
	}
	drawShadowCasters(commands, m_shadowDynamic, false, seconds);
	m_shadowDrawn = true;
	m_shadowUniforms.shadowMatrix = m_shadow.viewProjection * kClipToTexture;
	m_shadowUniforms.params[0] = 1;
	m_shadowUniforms.params[1] = 1.0f / static_cast<float>(size);
	// 5 cm of the light's depth (the casters' slope bias does the rest).
	m_shadowUniforms.params[2] = (0.05f + settings.shadowMapDepthBias) / m_shadow.depth;
	m_shadowUniforms.params[3] = m_shadowStaticValid ? 1.0f : 0.0f;
	m_shadowUniforms.extra[0] = settings.shadowIntensityBias;
	m_shadowUniforms.extra[1] = 0.8f;
	static const bool debug = std::getenv("BF2142_SHADOW_DEBUG") != nullptr;
	m_shadowUniforms.extra[3] = debug ? 1.0f : 0.0f;
}

void LevelRenderer::drawShadowCasters(SDL_GPUCommandBuffer* commands, SDL_GPUTexture* map, bool statics, float seconds)
{
	SDL_GPUDepthStencilTargetInfo depth {};
	depth.texture = map;
	depth.clear_depth = 1.0f;
	depth.load_op = SDL_GPU_LOADOP_CLEAR;
	depth.store_op = SDL_GPU_STOREOP_STORE;
	depth.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
	depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
	SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(commands, nullptr, 0, &depth);
	SDL_BindGPUGraphicsPipeline(pass, m_gpu.shadowCasterPipeline());
	size_t casters = 0, draws = 0;
	if (!statics) {
		for (const Instance& instance : m_instances) {
			instance.shadowCaster = false;
		}
	}
	drawShadowCasterInstances(commands, pass, m_shadow.viewProjection, m_shadow.radius, statics, seconds, casters, draws);
	SDL_EndGPURenderPass(pass);
	if (static const bool stats = std::getenv("BF2142_SHADOW_STATS") != nullptr; stats) {
		std::printf("shadow map (%s): %zu casters, %zu draws, region %.0f/%.0f/%.0f r %.0f\n", statics ? "static" : "dynamic",
			casters, draws, m_shadow.center.x, m_shadow.center.y, m_shadow.center.z, m_shadow.radius);
	}
}

void LevelRenderer::drawShadowCasterInstances(SDL_GPUCommandBuffer* commands, SDL_GPURenderPass* pass, const Mat4& vp,
	float regionRadius, bool statics, float seconds, size_t& casters, size_t& draws)
{
	const scene::ShadowSettings defaults;
	const scene::ShadowSettings& settings = m_sources && m_sources->shadows ? *m_sources->shadows : defaults;
	const GpuMesh* bound = nullptr;
	TransformUniforms transforms {};
	for (const Instance& instance : m_instances) {
		const GpuMesh* gpuMesh = instance.shadowMesh ? instance.shadowMesh : instance.mesh;
		if (!gpuMesh || instance.fade < 1.0f) {
			continue;
		}
		// The dynamic map takes the bundled and skinned meshes (RendDX9's
		// SkinnedMeshDrawShadowMap 0x10162c70 for the skinned ones, at the LOD
		// the light manager's slot 0x230 allows).
		// enhanced.titanShadows: a Titan's hull (static meshes that move) too, so its
		// shadow follows it and reaches the terrain, which reads only this map.
		// Not from inside: the rooms would lose their sun.
		const bool dynamic = gpuMesh->skinned || gpuMesh->bundled ||
			(m_enh.titanShadows && !m_cameraInTitan && gpuMesh->titanExterior);
		if (dynamic == statics) {
			continue;
		}
		// Hidden, except the first person's own soldier, which still casts
		// (shadowManager.dynamic1pShadowsEnabled).
		if (instance.hidden) {
			const world::Object* object =
				m_playerObjectView && !statics && settings.dynamic1pShadowsEnabled && m_sources &&
				m_sources->hiddenInView && instance.object != 0
				? m_sources->objects.find(instance.object)
				: nullptr;
			if (!object || object->hidden() || !m_sources->hiddenInView(instance.object)) {
				continue;
			}
		}
		BoundingSphere sphere = instanceBounds(instance, *gpuMesh);
		if (sphere.radius < 0) {
			sphere.center = {instance.world.at(3, 0), instance.world.at(3, 1) + 1.0f, instance.world.at(3, 2)};
			sphere.radius = 2.5f;
		}
		if (gpuMesh->radiusShadowBounds) {
			// useRadiusForShadowDepth / Spatial: the caster's box is
			// pos +- radius * sqrt 2 (0x1012b190, 0x10123e70).
			sphere.radius *= 1.4142135f;
		}
		// The sphere's centre in the light's clip space (x, y in -1..1).
		const float cx = sphere.center.x * vp.at(0, 0) + sphere.center.y * vp.at(1, 0) + sphere.center.z * vp.at(2, 0) + vp.at(3, 0);
		const float cy = sphere.center.x * vp.at(0, 1) + sphere.center.y * vp.at(1, 1) + sphere.center.z * vp.at(2, 1) + vp.at(3, 1);
		const float r = sphere.radius / regionRadius;
		if (std::fabs(cx) > 1 + r || std::fabs(cy) > 1 + r) {
			continue;
		}
		// The LOD the world pass picked for it if any, else its own.
		if (instance.lods.size() > 1 && !instance.shadowMesh) {
			for (size_t lod = instance.lods.size(); lod-- > 1;) {
				if (instance.lods[lod].resolved && instance.lods[lod].mesh) {
					gpuMesh = instance.lods[lod].mesh;
					break;
				}
			}
		}
		++casters;
		instance.shadowCaster = instance.shadowCaster || !statics;
		if (gpuMesh != bound) {
			bound = gpuMesh;
			SDL_GPUBufferBinding vertexBinding {bound->vertices, 0};
			SDL_BindGPUVertexBuffers(pass, 0, &vertexBinding, 1);
			SDL_GPUBufferBinding indexBinding {bound->indices, 0};
			SDL_BindGPUIndexBuffer(pass, &indexBinding, SDL_GPU_INDEXELEMENTSIZE_16BIT);
		}
		transforms.worldViewProjection = instance.world * vp;
		transforms.world = instance.world;
		for (int i = 0; i < kMaxMeshParts; ++i) {
			transforms.parts[i] = instance.parts.empty() || static_cast<size_t>(i) >= instance.parts.size()
				? Mat4 {}
				: instance.parts[static_cast<size_t>(i)];
		}
		pushTransforms(commands, transforms);
		const std::vector<anim::Matrix>* pose = bound->skinned ? &poseFor(instance, seconds) : nullptr;
		for (const Submesh& submesh : bound->submeshes) {
			if (submesh.blended || submesh.additive) {
				continue; // glass, decals and glows cast nothing
			}
			if (bound->bundled && !bundledMaterialCastsShadow(submesh.alphaMode)) {
				continue; // a bundled mesh's alpha-tested ones neither (0x100c67e0)
			}
			if (submesh.alphaReference > 0 && !settings.allowAlphaShadows) {
				continue; // leaves and fences: shadowManager.allowAlphaShadows
			}
			if (bound->skinned) {
				if (submesh.rig < 0 || !pose || pose->empty()) {
					continue;
				}
				skinPalette(*bound, submesh, *pose, transforms);
				pushTransforms(commands, transforms);
			}
			// A leaf's plain texture (antialiased, Submesh::coverageTexture)
			// is tested as RaShaderLeaf tests it, its alpha doubled.
			const float reference = submesh.alphaReference > 0 ? std::max(submesh.alphaReference, settings.alphaShadowThreshold) : 0.0f;
			const float caster[4] = {submesh.coverageTexture ? reference / AlphaToCoverage::kPlainLeafAlphaScale : reference, 0, 0, 0};
			SDL_PushGPUFragmentUniformData(commands, 0, caster, sizeof(caster));
			SDL_GPUTextureSamplerBinding sampler {submesh.texture, m_gpu.repeatSampler()};
			SDL_BindGPUFragmentSamplers(pass, 0, &sampler, 1);
			SDL_DrawGPUIndexedPrimitives(pass, submesh.indexCount, 1, submesh.firstIndex, submesh.vertexOffset, 0);
			++draws;
		}
	}
}

// ---- the sky's clouds and sun flare ----------------------------------------------

// The SkyDome's technique (0x100fc410 when its cloud count +0x7c is set,
// again per frame in 0x100fd2f0; the effect "Shaders/SkyDome" and its
// handles from 0x100fcd80): SkyDomeNV3xDualClouds with hasCloudLayer
// (slot 0x40) and hasCloudLayer2 (slot 0x48) and two clouds, SkyDomeNV3x
// with the first and any, else SkyDomeNV3xNoClouds (SkyDomeUnderWater
// below the sea, 0x100fd2f0): sky.frag by m_cloudLayers 2 / 1 / 0. The
// flare's texture (Skydome.flareTexture, 0x100fc9f0): the old one let go,
// none (+0x1ad clear) for an empty name; the "flaresprite" quad made once
// (its +0xe8, the dome's slot 0x84), then the texture loaded, the flare on
// (+0x1ad) when it is there.
void LevelRenderer::buildSkyLayers(const LevelSources& sources)
{
	const scene::SkySettings& sky = sources.sky;
	m_cloudLayers = 0;
	if (sky.hasCloudLayer && !sky.cloudTexture.empty()) {
		m_cloudTextures[0] = texture(sources.files, sky.cloudTexture + ".dds");
		m_cloudLayers = m_cloudTextures[0] ? 1 : 0;
		if (m_cloudLayers && sky.hasCloudLayer2 && !sky.cloudTexture2.empty()) {
			m_cloudTextures[1] = texture(sources.files, sky.cloudTexture2 + ".dds");
			m_cloudLayers = m_cloudTextures[1] ? 2 : 1;
		}
	}
	m_stats.cloudLayers = static_cast<size_t>(m_cloudLayers);
	m_flareTexture = sky.flareTexture.empty() ? nullptr : texture(sources.files, sky.flareTexture + ".dds");
	if (m_flareTexture && !m_flareVertices) {
		// A quad facing -z, -1..1 (the flare sprite's; turned to the camera).
		Vertex quad[6] {};
		const float corners[6][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, -1}, {1, 1}, {-1, 1}};
		for (int i = 0; i < 6; ++i) {
			quad[i].position[0] = corners[i][0];
			quad[i].position[1] = corners[i][1];
			quad[i].normal[2] = -1;
			quad[i].texCoord[0] = corners[i][0] * 0.5f + 0.5f;
			quad[i].texCoord[1] = 0.5f - corners[i][1] * 0.5f;
			quad[i].weight = 1;
		}
		m_flareVertices = m_gpu.createBuffer(SDL_GPU_BUFFERUSAGE_VERTEX, quad, sizeof(quad));
	}
	m_stats.sunFlare = m_flareTexture != nullptr;
}

void LevelRenderer::drawSky(SDL_GPUCommandBuffer* commands, SDL_GPURenderPass* pass, const Mat4& viewProjection,
	const Camera& camera)
{
	if (!m_skyMesh) {
		return;
	}
	// The clouds scroll by scrollDirection a second (TEXOFFSET, 0x100fd2f0's
	// +0x130 / +0x138).
	const uint64_t now = SDL_GetTicks();
	const float dt = m_lastSkyTicks ? static_cast<float>(now - m_lastSkyTicks) / 1000.0f : 0.0f;
	m_lastSkyTicks = now;
	SkyUniforms sky {};
	if (m_sources) {
		const scene::SkySettings& s = m_sources->sky;
		m_cloudOffsets[0] = cloudOffset(m_cloudOffsets[0], s.scrollDirection[0], dt);
		m_cloudOffsets[1] = cloudOffset(m_cloudOffsets[1], s.scrollDirection[1], dt);
		m_cloudOffsets[2] = cloudOffset(m_cloudOffsets[2], s.scrollDirection2[0], dt);
		m_cloudOffsets[3] = cloudOffset(m_cloudOffsets[3], s.scrollDirection2[1], dt);
		std::copy(std::begin(m_cloudOffsets), std::end(m_cloudOffsets), sky.cloudOffsets);
		// CLOUDSFADEOUTDIST: the start and the length (y - x).
		sky.cloudFade[0] = s.fadeCloudsDistances[0];
		sky.cloudFade[1] = s.fadeCloudsDistances[1] - s.fadeCloudsDistances[0];
		// SkyDome.fx is ps_1_1, whose constants clamp to -1..1 (Port_Bavaria_Night
		// authors 20/5, which would wash the sky out white).
		sky.cloudFade[2] = std::clamp(s.cloudLerpFactors[0], -1.0f, 1.0f);
		sky.cloudFade[3] = std::clamp(s.cloudLerpFactors[1], -1.0f, 1.0f);
	}
	sky.domeCenter[0] = camera.position.x;
	sky.domeCenter[1] = camera.position.y;
	sky.domeCenter[2] = camera.position.z;
	sky.domeCenter[3] = static_cast<float>(m_cloudLayers);
	SDL_BindGPUGraphicsPipeline(pass, m_gpu.skyPipeline());
	SDL_PushGPUFragmentUniformData(commands, 0, &sky, sizeof(sky));
	const Mat4 world = Mat4::rotationY(m_skyRotation * 3.14159265f / 180.0f) * Mat4::translation(camera.position);
	TransformUniforms skyTransforms {world * viewProjection, world, {1, 1, 0, 0}, {}};
	skyTransforms.sendParts = false; // no parts: the identity
	pushTransforms(commands, skyTransforms);
	SDL_GPUBufferBinding vertexBinding {m_skyMesh->vertices, 0};
	SDL_BindGPUVertexBuffers(pass, 0, &vertexBinding, 1);
	SDL_GPUBufferBinding indexBinding {m_skyMesh->indices, 0};
	SDL_BindGPUIndexBuffer(pass, &indexBinding, SDL_GPU_INDEXELEMENTSIZE_16BIT);
	for (const Submesh& submesh : m_skyMesh->submeshes) {
		SDL_GPUTextureSamplerBinding samplers[3] = {
			{m_skyTexture ? m_skyTexture : submesh.texture, m_gpu.clampSampler()},
			{m_cloudTextures[0] ? m_cloudTextures[0] : m_gpu.whiteTexture(), m_gpu.repeatSampler()},
			{m_cloudTextures[1] ? m_cloudTextures[1] : m_gpu.whiteTexture(), m_gpu.repeatSampler()},
		};
		SDL_BindGPUFragmentSamplers(pass, 0, samplers, 3);
		SDL_DrawGPUIndexedPrimitives(pass, submesh.indexCount, 1, submesh.firstIndex, submesh.vertexOffset, 0);
	}
}

// The flare (0x100fd900): a sprite towards the sun far off, added; the
// original fades it by an occlusion query's visible share, here the depth
// test hides what is in front of it.
void LevelRenderer::drawSunFlare(SDL_GPUCommandBuffer* commands, SDL_GPURenderPass* pass, const Mat4& viewProjection,
	const Camera& camera)
{
	if (!m_flareTexture || !m_flareVertices || !m_sources) {
		return;
	}
	const scene::SkySettings& sky = m_sources->sky;
	const Vec3f towardsSun = normalize(Vec3f {-sky.flareDirection[0], -sky.flareDirection[1], -sky.flareDirection[2]});
	const Vec3f forward = camera.forward();
	const float facing = dot(towardsSun, forward);
	if (facing <= 0 || towardsSun.y < -0.05f) {
		return;
	}
	constexpr float kDistance = 4000; // inside the 6 km far plane
	constexpr float kHalfSize = 0.12f; // of its distance (the sprite's angular size)
	const Vec3f center = camera.position + towardsSun * kDistance;
	// Turned to the camera: x right, y up, z towards it.
	const Vec3f zAxis = towardsSun * -1.0f;
	const Vec3f helper = std::fabs(zAxis.y) > 0.99f ? Vec3f {1, 0, 0} : Vec3f {0, 1, 0};
	const Vec3f xAxis = normalize(cross(helper, zAxis));
	const Vec3f yAxis = cross(zAxis, xAxis);
	const float s = kDistance * kHalfSize;
	Mat4 world;
	world.m = {xAxis.x * s, xAxis.y * s, xAxis.z * s, 0, yAxis.x * s, yAxis.y * s, yAxis.z * s, 0, zAxis.x, zAxis.y,
		zAxis.z, 0, center.x, center.y, center.z, 1};
	SDL_BindGPUGraphicsPipeline(pass, m_gpu.additiveMeshPipeline());
	useShadows(commands, pass, 1, 5, true);
	TransformUniforms transforms {world * viewProjection, world, {1, 1, 0, 0}, {}};
	transforms.sendParts = false; // no parts: the identity
	pushTransforms(commands, transforms);
	LightingUniforms uniforms {};
	// Unfogged: FogRange (0, 0, 0, 1) keeps calcFog at 1.
	uniforms.material[2] = kMaterialAdditive;
	// flareParams[0]: the visible share (1 where the depth test lets it
	// through) plus flareFadeAdd, times flareFadeMul, at most 1; brighter
	// looking into it.
	const float strength = std::clamp((1 + sky.flareFadeAdd) * sky.flareFadeMul, 0.0f, 1.0f) *
		std::clamp(facing * 1.5f - 0.2f, 0.0f, 1.0f);
	uniforms.tint[0] = uniforms.tint[1] = uniforms.tint[2] = strength;
	SDL_PushGPUFragmentUniformData(commands, 0, &uniforms, sizeof(uniforms));
	SDL_GPUTextureSamplerBinding samplers[5] = {
		{m_flareTexture, m_gpu.clampSampler()},
		{m_gpu.whiteTexture(), m_gpu.clampSampler()},
		{m_gpu.whiteTexture(), m_gpu.repeatSampler()},
		{m_gpu.whiteTexture(), m_gpu.repeatSampler()},
		{m_gpu.whiteTexture(), m_gpu.repeatSampler()},
	};
	SDL_BindGPUFragmentSamplers(pass, 0, samplers, 5);
	bindMeshLayers(pass, nullptr);
	SDL_GPUBufferBinding vertexBinding {m_flareVertices, 0};
	SDL_BindGPUVertexBuffers(pass, 0, &vertexBinding, 1);
	SDL_DrawGPUPrimitives(pass, 6, 1, 0, 0);
}

// ---- the heat shimmer --------------------------------------------------------------

// ParticleHeatShimmer (Particles.fx): the sprites show the scene behind
// them displaced (shimmer.frag), from a copy of the scene made before they
// are drawn (the original reads the back buffer, BackBufferTexture).
void LevelRenderer::drawShimmer(SDL_GPUCommandBuffer* commands, SDL_GPURenderPass* pass, const Mat4& viewProjection,
	const Camera& camera, uint32_t width, uint32_t height)
{
	if (m_shimmerGroups.empty() || !m_shimmerVertices || !m_shimmerSource || !m_gpu.shimmerPipeline()) {
		return;
	}
	ParticleUniforms uniforms {};
	uniforms.viewProjection = viewProjection;
	const Vec3f right = camera.right();
	const Vec3f up = cross(camera.forward(), right) * -1.0f;
	uniforms.cameraRight[0] = right.x;
	uniforms.cameraRight[1] = right.y;
	uniforms.cameraRight[2] = right.z;
	uniforms.cameraUp[0] = up.x;
	uniforms.cameraUp[1] = up.y;
	uniforms.cameraUp[2] = up.z;
	const scene::ParticleSystemSettings& s = m_particleSettings;
	const double t = static_cast<double>(SDL_GetTicks() - m_startTicks) / 1000.0;
	struct {
		float screen[4];
		float waves[4];
	} shimmer {{1.0f / static_cast<float>(width), 1.0f / static_cast<float>(height),
				   static_cast<float>(std::fmod(t * s.shimmerSpeed, 1.0)), s.shimmerIntensity},
		{s.shimmerPhases, 0, 0, 0}};
	SDL_BindGPUGraphicsPipeline(pass, m_gpu.shimmerPipeline());
	SDL_PushGPUVertexUniformData(commands, 0, &uniforms, sizeof(uniforms));
	SDL_PushGPUFragmentUniformData(commands, 0, &shimmer, sizeof(shimmer));
	SDL_GPUBufferBinding vertexBinding {m_shimmerVertices, 0};
	SDL_BindGPUVertexBuffers(pass, 0, &vertexBinding, 1);
	for (const ParticleGroup& group : m_shimmerGroups) {
		SDL_GPUTextureSamplerBinding samplers[2] = {{group.texture, m_gpu.clampSampler()},
			{m_shimmerSource, m_gpu.clampSampler()}};
		SDL_BindGPUFragmentSamplers(pass, 0, samplers, 2);
		SDL_DrawGPUPrimitives(pass, group.vertexCount, 1, group.firstVertex, 0);
	}
}

// ---- the post-production ----------------------------------------------------------

bool LevelRenderer::postEnabled() const
{
	return !(m_sources && m_sources->post && !m_sources->post->drawPostProduction);
}

void LevelRenderer::releasePostTargets()
{
	SDL_GPUDevice* device = m_gpu.device();
	const auto release = [device](SDL_GPUTexture*& texture) {
		if (texture) {
			SDL_ReleaseGPUTexture(device, texture);
			texture = nullptr;
		}
	};
	release(m_sceneColor);
	release(m_shimmerSource);
	release(m_bloomTargets[0]);
	release(m_bloomTargets[1]);
	for (SDL_GPUTexture*& history : m_history) {
		release(history);
	}
	release(m_camoMask);
	m_sceneSize[0] = m_sceneSize[1] = 0;
}

void LevelRenderer::releaseMultisampleTargets()
{
	SDL_GPUDevice* device = m_gpu.device();
	for (SDL_GPUTexture** texture : {&m_multisampleColor, &m_multisampleDepth, &m_multisampleCamo}) {
		if (*texture) {
			SDL_ReleaseGPUTexture(device, *texture);
			*texture = nullptr;
		}
	}
	m_multisampleSize[0] = m_multisampleSize[1] = m_multisampleSize[2] = 0;
}

void LevelRenderer::ensureMultisampleTargets(uint32_t width, uint32_t height, uint32_t samples)
{
	if (m_multisampleColor && m_multisampleSize[0] == width && m_multisampleSize[1] == height &&
		m_multisampleSize[2] == samples) {
		return;
	}
	releaseMultisampleTargets();
	m_multisampleColor = m_gpu.createMultisampleTarget(width, height, false);
	m_multisampleDepth = m_gpu.createMultisampleTarget(width, height, true);
	m_multisampleSize[0] = width;
	m_multisampleSize[1] = height;
	m_multisampleSize[2] = samples;
}

void LevelRenderer::ensurePostTargets(uint32_t width, uint32_t height)
{
	if (m_sceneColor && m_sceneSize[0] == width && m_sceneSize[1] == height) {
		return;
	}
	releasePostTargets();
	m_sceneColor = m_gpu.createColorTexture(width, height);
	m_sceneSize[0] = width;
	m_sceneSize[1] = height;
	// The bloom's small targets (DAT_101fa570 +0x8d0 / +0x8d4): a quarter.
	m_bloomSize[0] = std::max<uint32_t>(width / 4, 1);
	m_bloomSize[1] = std::max<uint32_t>(height / 4, 1);
	m_bloomTargets[0] = m_gpu.createColorTexture(m_bloomSize[0], m_bloomSize[1]);
	m_bloomTargets[1] = m_gpu.createColorTexture(m_bloomSize[0], m_bloomSize[1]);
}

void LevelRenderer::loadPostTextures(const LevelSources& sources)
{
	const char* names[4] = {"common/textures/noise.dds", "common/textures/random.dds", "common/textures/frame.dds",
		"common/textures/scanline.dds"};
	for (int i = 0; i < 4; ++i) {
		m_postTextures[i] = sources.files.exists(names[i]) ? texture(sources.files, names[i]) : nullptr;
	}
}

void LevelRenderer::fullscreenPass(SDL_GPUCommandBuffer* commands, SDL_GPUTexture* target, SDL_GPUTexture* source,
	const BloomUniforms& uniforms)
{
	SDL_GPUColorTargetInfo colorTarget {};
	colorTarget.texture = target;
	colorTarget.load_op = SDL_GPU_LOADOP_DONT_CARE;
	colorTarget.store_op = SDL_GPU_STOREOP_STORE;
	SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(commands, &colorTarget, 1, nullptr);
	SDL_BindGPUGraphicsPipeline(pass, m_gpu.bloomPipeline());
	SDL_PushGPUFragmentUniformData(commands, 0, &uniforms, sizeof(uniforms));
	SDL_GPUTextureSamplerBinding sampler {source, m_gpu.clampSampler()};
	SDL_BindGPUFragmentSamplers(pass, 0, &sampler, 1);
	SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
	SDL_EndGPURenderPass(pass);
}

void LevelRenderer::drawCamouflage(SDL_GPUCommandBuffer* commands, SDL_GPUTexture* depthTexture,
	const Mat4& viewProjection, float seconds, bool firstPerson, const Camera& camera, float aspect)
{
	if (!m_camoMask) {
		m_camoMask = m_gpu.createColorTexture(m_sceneSize[0], m_sceneSize[1]);
	}
	const bool msaa = m_gpu.worldSamples() > 1;
	if (msaa && !m_multisampleCamo) {
		m_multisampleCamo = m_gpu.createMultisampleTarget(m_multisampleSize[0], m_multisampleSize[1], false);
	}
	if (msaa && !m_multisampleCamo) {
		return;
	}
	const bool worldCloaked = !m_cloakedList.empty();
	if (worldCloaked) {
		SDL_GPUColorTargetInfo colorTarget {};
		colorTarget.texture = msaa ? m_multisampleCamo : m_camoMask;
		colorTarget.clear_color = {0, 0, 0, 0};
		colorTarget.load_op = SDL_GPU_LOADOP_CLEAR;
		if (msaa && !firstPerson) {
			// Antialiased: tested against the multisampled depth (SDL GPU
			// resolves no depth), drawn at its sample count and resolved.
			colorTarget.resolve_texture = m_camoMask;
			colorTarget.store_op = SDL_GPU_STOREOP_RESOLVE;
		} else {
			colorTarget.store_op = SDL_GPU_STOREOP_STORE;
		}
		SDL_GPUDepthStencilTargetInfo depth {};
		depth.texture = depthTexture;
		depth.load_op = SDL_GPU_LOADOP_LOAD;
		depth.store_op = SDL_GPU_STOREOP_STORE;
		depth.stencil_load_op = SDL_GPU_LOADOP_LOAD;
		depth.stencil_store_op = SDL_GPU_STOREOP_STORE;
		SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(commands, &colorTarget, 1, &depth);
		SDL_BindGPUGraphicsPipeline(pass, m_gpu.camoPipeline());
		for (const DrawItem& item : m_cloakedList) {
			const Instance& instance = *item.instance;
			const GpuMesh& gpuMesh = *item.mesh;
			SDL_GPUBufferBinding vertexBinding {gpuMesh.vertices, 0};
			SDL_BindGPUVertexBuffers(pass, 0, &vertexBinding, 1);
			SDL_GPUBufferBinding indexBinding {gpuMesh.indices, 0};
			SDL_BindGPUIndexBuffer(pass, &indexBinding, SDL_GPU_INDEXELEMENTSIZE_16BIT);
			TransformUniforms transforms {instance.world * viewProjection, instance.world, {1, 1, 0, 0}, {}};
			for (size_t i = 0; i < instance.parts.size() && i < static_cast<size_t>(kMaxMeshParts); ++i) {
				transforms.parts[i] = instance.parts[i];
			}
			pushTransforms(commands, transforms);
			const std::vector<anim::Matrix>* pose = gpuMesh.skinned ? &poseFor(instance, seconds) : nullptr;
			for (const Submesh& submesh : gpuMesh.submeshes) {
				if (gpuMesh.skinned) {
					if (submesh.rig < 0 || pose->empty()) {
						continue;
					}
					skinPalette(gpuMesh, submesh, *pose, transforms);
					pushTransforms(commands, transforms);
				}
				SDL_DrawGPUIndexedPrimitives(pass, submesh.indexCount, 1, submesh.firstIndex, submesh.vertexOffset, 0);
			}
		}
		SDL_EndGPURenderPass(pass);
	}
	// First-person arms and held device under active camouflage: drawn into the
	// same camouflage mask with the first-person projection and a cleared depth
	// buffer (retail RaShaderSMActiveCamo / RaShaderBMActiveCammo write only to
	// the alpha mask so post-production refracts the scene behind them).
	if (firstPerson && m_sources) {
		SDL_GPUColorTargetInfo colorTarget {};
		colorTarget.texture = msaa ? m_multisampleCamo : m_camoMask;
		colorTarget.clear_color = {0, 0, 0, 0};
		colorTarget.load_op = worldCloaked ? SDL_GPU_LOADOP_LOAD : SDL_GPU_LOADOP_CLEAR;
		if (msaa) {
			colorTarget.resolve_texture = m_camoMask;
			colorTarget.store_op = SDL_GPU_STOREOP_RESOLVE;
		} else {
			colorTarget.store_op = SDL_GPU_STOREOP_STORE;
		}
		SDL_GPUDepthStencilTargetInfo depth {};
		depth.texture = depthTexture;
		depth.clear_depth = 1.0f;
		depth.load_op = SDL_GPU_LOADOP_CLEAR;
		depth.store_op = SDL_GPU_STOREOP_DONT_CARE;
		depth.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
		depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
		SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(commands, &colorTarget, 1, &depth);
		SDL_BindGPUGraphicsPipeline(pass, m_gpu.camoPipeline());
		const FirstPersonScene& scene = m_firstPerson;
		const Mat4 baseVp = camera.view() * Mat4::perspective(scene.fovY, aspect, scene.nearPlane, scene.farPlane);
		const Mat4 fpViewProjection = m_enh.jittered ? baseVp * m_enh.jitter : baseVp;
		for (const FirstPersonModel& model : scene.models) {
			const GpuMesh* gpuMesh = mesh(*m_sources, model.geometry, model.geometryIndex, model.lod);
			if (!gpuMesh) {
				continue;
			}
			SDL_GPUBufferBinding vertexBinding {gpuMesh->vertices, 0};
			SDL_BindGPUVertexBuffers(pass, 0, &vertexBinding, 1);
			SDL_GPUBufferBinding indexBinding {gpuMesh->indices, 0};
			SDL_BindGPUIndexBuffer(pass, &indexBinding, SDL_GPU_INDEXELEMENTSIZE_16BIT);
			TransformUniforms transforms {model.world * fpViewProjection, model.world, {1, 1, 0, 0}, {}};
			for (size_t i = 0; i < model.parts.size() && i < static_cast<size_t>(kMaxMeshParts); ++i) {
				transforms.parts[i] = model.parts[i];
			}
			pushTransforms(commands, transforms);
			for (const Submesh& submesh : gpuMesh->submeshes) {
				if (scene.weaponZoomed && submesh.skadiReticle) {
					continue;
				}
				if (gpuMesh->skinned) {
					if (submesh.rig < 0 || model.pose.empty()) {
						continue;
					}
					skinPalette(*gpuMesh, submesh, model.pose, transforms);
					pushTransforms(commands, transforms);
				}
				SDL_DrawGPUIndexedPrimitives(pass, submesh.indexCount, 1, submesh.firstIndex, submesh.vertexOffset, 0);
			}
		}
		SDL_EndGPURenderPass(pass);
	}
}

void LevelRenderer::stepPost()
{
	const scene::PostProductionSettings defaults;
	const scene::PostProductionSettings& settings = m_sources && m_sources->post ? *m_sources->post : defaults;
	PostEffects effects;
	if (m_sources && m_sources->postEffects) {
		m_sources->postEffects(effects);
	}
	// BF2142_POST_EFFECT=emp:N | soldieremp:N | tinnitus | tv | camera | flash:S
	// forces one (for screenshots; the flash seconds in).
	if (const char* forced = std::getenv("BF2142_POST_EFFECT")) {
		const std::string what = forced;
		const int value = what.find(':') != std::string::npos ? std::atoi(what.c_str() + what.find(':') + 1) : 1;
		if (what.rfind("emp", 0) == 0) {
			effects.vehicleEmpLevel = value;
		} else if (what.rfind("soldieremp", 0) == 0) {
			effects.soldierEmpLevel = value;
		} else if (what == "tinnitus" && !m_postState.tinnitusActive()) {
			effects.tinnitusSeconds = 7;
		} else if (what == "tv") {
			effects.tv = true;
		} else if (what == "camera") {
			effects.cameraEffect = true;
		} else if (what.rfind("flash", 0) == 0 && !m_postState.flashActive()) {
			effects.titanExplosion = true;
			effects.frameSeconds = static_cast<float>(value);
		}
	}
	effects.inTitan = m_cameraInTitan;
	const uint64_t now = SDL_GetTicks();
	if (effects.frameSeconds <= 0) {
		effects.frameSeconds = m_lastPostTicks ? static_cast<float>(now - m_lastPostTicks) / 1000.0f : 1.0f / 30.0f;
	}
	m_lastPostTicks = now;
	m_postFrame = m_postState.update(effects, settings, false);
}

PostUniforms LevelRenderer::preparePost(SDL_GPUCommandBuffer* commands, bool cloaked)
{
	const scene::PostProductionSettings defaults;
	const scene::PostProductionSettings& settings = m_sources && m_sources->post ? *m_sources->post : defaults;
	PostUniforms uniforms = m_postFrame; // stepPost's, once a frame (the tags took its EMP)
	if (cloaked) {
		PostProductionState::cloak(uniforms, settings);
	}
	const int mode = static_cast<int>(uniforms.contrast[3]);
	if (mode & kPostBloom) {
		// 0x10049140: contrast into A, across into B, the 5x5 blur into A,
		// down into B (B is the bloom).
		BloomUniforms bloom;
		bloom.params[1] = settings.bloomFilterContrast;
		bloom.params[2] = settings.bloomSize;
		bloom.params[3] = settings.bloomWeightScale;
		bloom.texel[0] = 1.0f / static_cast<float>(m_bloomSize[0]);
		bloom.texel[1] = 1.0f / static_cast<float>(m_bloomSize[1]);
		bloom.params[0] = 0;
		fullscreenPass(commands, m_bloomTargets[0], m_postSource, bloom);
		bloom.params[0] = 1;
		fullscreenPass(commands, m_bloomTargets[1], m_bloomTargets[0], bloom);
		bloom.params[0] = 3;
		fullscreenPass(commands, m_bloomTargets[0], m_bloomTargets[1], bloom);
		bloom.params[0] = 2;
		fullscreenPass(commands, m_bloomTargets[1], m_bloomTargets[0], bloom);
	}
	if (mode & kPostTinnitus) {
		// The last four frames at a quarter size, newest first.
		for (SDL_GPUTexture*& history : m_history) {
			if (!history) {
				history = m_gpu.createColorTexture(m_bloomSize[0], m_bloomSize[1]);
			}
		}
		BloomUniforms copy;
		copy.params[0] = 4;
		m_historyNext = (m_historyNext + 3) % 4;
		// A new tinnitus starts from four copies of this frame.
		for (int i = 0; i < (m_historyValid ? 1 : 4); ++i) {
			fullscreenPass(commands, m_history[(m_historyNext + i) % 4], m_postSource, copy);
		}
		m_historyValid = true;
	} else {
		m_historyValid = false;
	}
	return uniforms;
}

void LevelRenderer::drawPost(SDL_GPUCommandBuffer* commands, SDL_GPURenderPass* pass, const PostUniforms& uniforms)
{
	SDL_BindGPUGraphicsPipeline(pass, m_gpu.postPipeline());
	SDL_PushGPUFragmentUniformData(commands, 0, &uniforms, sizeof(uniforms));
	const auto orWhite = [this](SDL_GPUTexture* t) { return t ? t : m_gpu.whiteTexture(); };
	const auto orBlack = [this](SDL_GPUTexture* t) { return t ? t : m_gpu.blackTexture(); };
	SDL_GPUTexture* scene = m_postSource; // the scene, or TAA's resolve of it
	const auto history = [&](int age) { return orBlack(m_history[(m_historyNext + age) % 4] ? m_history[(m_historyNext + age) % 4] : nullptr); };
	SDL_GPUTextureSamplerBinding samplers[11] = {
		{scene, m_gpu.clampSampler()},
		{orBlack(m_bloomTargets[1]), m_gpu.clampSampler()},
		{orWhite(m_postTextures[0]), m_gpu.repeatSampler()},
		{orWhite(m_postTextures[1]), m_gpu.repeatSampler()},
		{orBlack(m_postTextures[2]), m_gpu.clampSampler()},
		{orBlack(m_postTextures[3]), m_gpu.repeatSampler()},
		{orBlack(m_camoMask), m_gpu.clampSampler()},
		{history(0), m_gpu.clampSampler()},
		{history(1), m_gpu.clampSampler()},
		{history(2), m_gpu.clampSampler()},
		{history(3), m_gpu.clampSampler()},
	};
	SDL_BindGPUFragmentSamplers(pass, 0, samplers, 11);
	SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
}

} // namespace dice::hfe::render
