// LevelRenderer's enhanced mode (Scene/EnhancedSettings.h, --enhanced): render
// passes the original doesn't have, each behind its enhanced.* switch, none
// run while enhanced.enabled is 0 (the frame is then drawn as before).
//
//   prepass  the world's depth (terrain, opaque meshes) with the frame's
//            projection, then from it the view-space normals, linear depth
//            and the camera's motion (gbuffer.frag); the moving meshes'
//            own motion over that from their last frame's transforms
//            (motion.vert; with TAA, or for RTAO's denoiser with
//            enhanced.rtaoMotion), the first person's as none (TAA's).
//   ssao     GTAO (gtao.frag, aoblur.frag) from the prepass, which the lit
//            shaders' enhanced variants (Shaders/Enhanced/*.patch) multiply
//            into their ambient term only, in the world's opaque draws.
//            With rtao, ray traced instead (LevelRendererRt.cpp).
//   taa      the projections jittered (Halton 2, 3 over 8 frames), the
//            scene resolved against its history (taa.frag) before the
//            bloom, the tinnitus's frames and post.frag read it; the HUD
//            and menus are drawn after, unjittered.
//   csm      four cascades in place of the single shadow region (and of
//            the SimpleShadowmap factor where they reach), the dynamic
//            objects' and the static meshes' plus the terrain's in two
//            atlases, filtered with PCF (enhanced_shadow.glsl).
#include "Render/Enhanced/EnhancedMath.h"
#include "Render/Enhanced/RayTracing/RtGpu.h"
#include "Render/LevelRenderer.h"
#include "Render/MeshQueues.h"
#include "Render/SceneMath.h"
#include "Render/TerrainLod.h"

#include "Scene/EffectSettings.h"
#include "Scene/EnhancedSettings.h"
#include "Scene/LightSettings.h"
#include "Scene/PostProductionSettings.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace dice::hfe::render {

namespace {

struct GBufferUniforms {
	Mat4 inverseProjection; // the jittered projection's
	Mat4 inverseView;
	Mat4 viewProjection;
	Mat4 previousViewProjection;
	float texel[4] {};
};

struct GtaoUniforms {
	float projection[4] {};
	float params[4] {};
	float texel[4] {};
};

struct TaaUniforms {
	float texel[4] {};
	float params[4] {};
};


constexpr float kAORadius = 1.5f;    // metres the GTAO searches
constexpr float kFarPlane = 6000.0f; // the world pass's (LevelRenderer::draw)
constexpr float kTaaHistory = 0.9f;  // the history's share of a resolve
constexpr float kCutDistance = 25.0f; // a camera moved farther in a frame starts afresh

void release(SDL_GPUDevice* device, SDL_GPUTexture*& texture)
{
	if (texture) {
		SDL_ReleaseGPUTexture(device, texture);
		texture = nullptr;
	}
}

} // namespace

void LevelRenderer::releaseEnhancedTargets()
{
	SDL_GPUDevice* device = m_gpu.device();
	release(device, m_enh.depth);
	release(device, m_enh.normalDepth);
	release(device, m_enh.motion);
	release(device, m_enh.aoRaw);
	release(device, m_enh.ao);
	release(device, m_enh.history[0]);
	release(device, m_enh.history[1]);
	release(device, m_enh.cascadeDynamic);
	release(device, m_enh.cascadeStatic);
	release(device, m_enh.cascadeStaticMeshes);
	releaseGtaoHalf();
	releaseRtao();
	m_enh.aoSampled = nullptr;
	m_enh.size[0] = m_enh.size[1] = 0;
	m_enh.cascadeSize = 0;
	m_enh.historyValid = false;
	m_enh.staticValid = false;
	m_enh.staticMeshesValid = false;
}

void LevelRenderer::ensureEnhancedTargets(uint32_t width, uint32_t height)
{
	if (m_enh.depth && m_enh.size[0] == width && m_enh.size[1] == height) {
		return;
	}
	SDL_GPUDevice* device = m_gpu.device();
	for (SDL_GPUTexture** texture : {&m_enh.depth, &m_enh.normalDepth, &m_enh.motion, &m_enh.aoRaw, &m_enh.ao,
			 &m_enh.history[0], &m_enh.history[1]}) {
		release(device, *texture);
	}
	m_enh.depth = m_gpu.createRenderTexture(width, height, m_gpu.shadowDepthFormat(), true);
	m_enh.normalDepth = m_gpu.createRenderTexture(width, height, GpuContext::kNormalDepthFormat);
	m_enh.motion = m_gpu.createRenderTexture(width, height, GpuContext::kMotionFormat);
	m_enh.aoRaw = m_gpu.createRenderTexture(width, height, GpuContext::kAOFormat);
	m_enh.ao = m_gpu.createRenderTexture(width, height, GpuContext::kAOFormat);
	m_enh.history[0] = m_gpu.createColorTexture(width, height);
	m_enh.history[1] = m_gpu.createColorTexture(width, height);
	m_enh.size[0] = width;
	m_enh.size[1] = height;
	m_enh.historyValid = false;
}

bool LevelRenderer::planEnhancedFrame(uint32_t width, uint32_t height, bool overhead, bool post)
{
	const scene::EnhancedSettings* settings = m_sources ? m_sources->enhanced : nullptr;
	const GpuContext::EnhancedPipelines& p = m_gpu.enhancedPipelines();
	const bool on = settings && settings->enabled;
	m_enh.on = on;
	// The prepass reconstructs positions with the perspective's scales: not
	// in the commander's overhead view (its own projection).
	const bool prepassable = on && !overhead && p.depth && p.terrainDepth && p.gbuffer;
	m_enh.ssao = prepassable && settings->ssao && p.gtao && p.aoBlur && m_gpu.enhancedLitAvailable();
	// TAA resolves the scene texture: none without the post-production.
	m_enh.taa = prepassable && settings->taa && post && p.taa && p.motion && p.motionOverlay;
	m_enh.prepass = prepassable && (settings->prepass || m_enh.ssao || m_enh.taa);
	m_enh.csm = on && settings->csm && m_gpu.enhancedLitAvailable() && p.terrainCaster;
	m_enh.titanShadows = m_enh.csm && settings->titanShadows;
	m_enh.particleShadows = m_enh.csm && settings->particleShadows && p.particle;
	m_enh.particleVertexShadows = m_enh.particleShadows && settings->particleVertexShadows && p.particleVertexShadows;
	m_enh.particleLights = on && settings->particleLights;
	m_enh.aoBound = false;
	m_enh.rtao = false;
	m_enh.jittered = false;
	m_enh.jitter = Mat4 {};
	m_enh.motionVectors = false;
	if (!on) {
		// Turned off: its targets go (made again when it comes back).
		releaseEnhancedTargets();
		m_enh.previousValid = false;
		return false;
	}
	if (m_enh.prepass) {
		ensureEnhancedTargets(width, height);
		if (!m_enh.depth || !m_enh.normalDepth || !m_enh.motion || !m_enh.ao || !m_enh.aoRaw || !m_enh.history[0] ||
			!m_enh.history[1]) {
			m_enh.prepass = m_enh.ssao = m_enh.taa = false;
		}
	}
	// enhanced.rtao in GTAO's place (LevelRendererRt.cpp). Its scene goes
	// only when the settings turn it off: a frame without the prepass (the
	// commander's overhead view) keeps it for when the view comes back.
	m_enh.rtao = m_enh.ssao && settings->rtao && planRtao(width, height);
	// RTAO's denoiser reads the moving meshes' motion too (enhanced.rtaoMotion).
	m_enh.motionVectors = m_enh.taa || (m_enh.rtao && settings->rtaoMotion > 0 && p.motion);
	if (!(settings->ssao && settings->rtao) && m_enh.rt) {
		releaseRtao();
	}
	// The lit variants (the AO, the cascades), single-sampled: the world
	// target's count follows (GpuContext::setWorldSamples).
	return m_enh.ssao || m_enh.csm;
}

void LevelRenderer::beginEnhancedFrame(const Camera& camera, uint32_t width, uint32_t height, bool overhead,
	const Mat4& projection)
{
	if (!m_enh.on) {
		return;
	}
	m_enh.view = camera.view();
	m_enh.projection = projection;
	m_enh.viewProjection = m_enh.view * projection;
	const Vec3f moved = camera.position - m_enh.previousEye;
	if (!m_enh.previousValid || overhead != m_enh.previousOverhead || dot(moved, moved) > kCutDistance * kCutDistance) {
		m_enh.previousViewProjection = m_enh.viewProjection; // a cut: nothing moved, no history
		m_enh.historyValid = false;
		m_enh.motionCut = true;
	} else {
		m_enh.motionCut = false;
	}
	if (!m_enh.taa) {
		m_enh.historyValid = false;
		return;
	}
	m_enh.jitter = enhanced::jitterMatrix(enhanced::jitterOffset(m_enh.frame, width, height));
	m_enh.jittered = true;
}

void LevelRenderer::endEnhancedFrame(const Camera& camera, bool overhead)
{
	if (!m_enh.on) {
		return;
	}
	m_enh.previousViewProjection = m_enh.viewProjection;
	m_enh.previousEye = camera.position;
	m_enh.previousOverhead = overhead;
	m_enh.previousValid = true;
	if (m_enh.motionVectors) {
		// The moving meshes' placement, for next frame's motion.
		for (const DrawItem& item : m_drawList) {
			if (!item.mesh->bundled && !item.mesh->skinned) {
				continue;
			}
			const Instance& instance = *item.instance;
			instance.previousWorld = instance.world;
			instance.previousParts = instance.parts;
			const auto pose = m_poses.find(&instance);
			if (pose != m_poses.end()) {
				instance.previousPose = pose->second;
			} else {
				instance.previousPose.clear();
			}
			instance.previousFrame = m_enh.frame;
		}
	}
	++m_enh.frame;
}

void LevelRenderer::useEnhancedShadows(SDL_GPUCommandBuffer* commands, SDL_GPURenderPass* pass, uint32_t slot,
	uint32_t firstSampler, bool hemi, bool undergrowth)
{
	EnhancedShadowUniforms uniforms;
	if (m_enh.csm) {
		uniforms = m_enh.shadows;
	} else {
		uniforms.base = m_shadowUniforms; // the single region (cascadeParams.x 0)
	}
	uniforms.base.extra[2] = undergrowth ? 1.0f : 0.0f;
	const bool ao = m_enh.ssao && m_enh.aoBound && m_enh.ao;
	uniforms.aoParams[0] = 1.0f / static_cast<float>(std::max<uint32_t>(m_enh.size[0], 1));
	uniforms.aoParams[1] = 1.0f / static_cast<float>(std::max<uint32_t>(m_enh.size[1], 1));
	uniforms.aoParams[2] = ao ? 1.0f : 0.0f;
	uniforms.aoParams[3] = 1.0f;
	SDL_PushGPUFragmentUniformData(commands, slot, &uniforms, sizeof(uniforms));
	SDL_GPUTexture* empty = m_gpu.emptyShadowMap();
	SDL_GPUTexture* dynamicMap;
	SDL_GPUTexture* staticMap;
	if (uniforms.cascadeParams[0] > 0.5f) {
		dynamicMap = m_enh.cascadeDynamic;
		staticMap = m_enh.staticValid ? m_enh.cascadeStatic : empty;
	} else {
		dynamicMap = m_shadow.enabled && m_shadowDynamic ? m_shadowDynamic : empty;
		staticMap = m_shadow.enabled && m_shadowStatic && m_shadowStaticValid ? m_shadowStatic : empty;
	}
	SDL_GPUTextureSamplerBinding samplers[3] = {
		{dynamicMap, m_gpu.shadowSampler()},
		{staticMap, m_gpu.shadowSampler()},
		{m_hemiMap ? m_hemiMap : m_gpu.whiteTexture(), m_gpu.clampSampler()},
	};
	SDL_BindGPUFragmentSamplers(pass, firstSampler, samplers, hemi ? 3 : 2);
	// The variants' AO sampler: after mesh.frag's 11, else after the maps; the
	// terrain's variant has none (its 16 slots are full: 13 is the envmap).
	if (firstSampler == 5 + kMaxDetailLayers) {
		return;
	}
	// Read at the pixel's centre: point sampled (gtaoUp's R32F needn't filter).
	SDL_GPUTexture* aoTexture = m_enh.aoSampled ? m_enh.aoSampled : m_enh.ao;
	SDL_GPUTextureSamplerBinding aoMap {ao ? aoTexture : m_gpu.whiteTexture(), m_gpu.pointSampler()};
	SDL_BindGPUFragmentSamplers(pass, hemi ? kMeshSamplers : firstSampler + 2, &aoMap, 1);
}

// ---- the prepass ------------------------------------------------------------------

void LevelRenderer::drawTerrainDepth(SDL_GPUCommandBuffer* commands, SDL_GPURenderPass* pass, const Camera& camera,
	const Mat4& viewProjection, bool shadowCaster)
{
	const scene::RendererSettings defaults;
	const scene::RendererSettings& renderer = m_sources && m_sources->renderer ? *m_sources->renderer : defaults;
	TransformUniforms transforms {viewProjection, Mat4 {}, {1, 1, 0, 0}, {}};
	transforms.sendParts = false;
	pushTransforms(commands, transforms);
	const auto morph = [&](int lod, bool on) {
		const TerrainMorph m = terrainMorph(lod, on, m_terrainLodSwitch, renderer, camera.position.x, camera.position.z,
			m_terrainHeightAboveGround);
		TerrainMorphUniforms u {};
		static_assert(sizeof(u) == sizeof(m));
		std::memcpy(&u, &m, sizeof(u));
		SDL_PushGPUVertexUniformData(commands, 1, &u, sizeof(u));
	};
	const Frustum frustum = Frustum::fromViewProjection(viewProjection);
	if (!m_terrainCells.empty()) {
		SDL_GPUBufferBinding indexBinding {m_terrainLodIndices, 0};
		SDL_BindGPUIndexBuffer(pass, &indexBinding, SDL_GPU_INDEXELEMENTSIZE_16BIT);
		const int perPatch = m_terrainCellsPerPatch;
		int pushed = -1;
		for (size_t p = 0; p < m_terrain.size(); ++p) {
			const int px = static_cast<int>(p) % m_patchesPerSide, pz = static_cast<int>(p) / m_patchesPerSide;
			bool bound = false;
			for (int j = 0; j < perPatch; ++j) {
				for (int i = 0; i < perPatch; ++i) {
					const size_t c = static_cast<size_t>(pz * perPatch + j) * m_terrainCellsPerSide +
						static_cast<size_t>(px * perPatch + i);
					const TerrainLodCell& cell = m_terrainCells[c];
					if (shadowCaster ? !frustum.containsBox(cell.boundsMin, cell.boundsMax) : !cell.visible) {
						continue;
					}
					const int lod = cell.lod;
					const auto& ranges = m_terrainNodeRanges[static_cast<size_t>(m_terrainCellNodes[c])];
					TerrainNodeRange range = ranges[static_cast<size_t>(lod * 11 + cell.mask)];
					if (range.count == 0) {
						range = ranges[static_cast<size_t>(lod * 11)];
					}
					if (range.count == 0) {
						continue;
					}
					if (!bound) {
						SDL_GPUBufferBinding vertexBinding {m_terrain[p].vertices, 0};
						SDL_BindGPUVertexBuffers(pass, 0, &vertexBinding, 1);
						bound = true;
					}
					if (pushed != lod) {
						morph(lod, true);
						pushed = lod;
					}
					SDL_DrawGPUIndexedPrimitives(pass, range.count, 1, range.start, 0, 0);
				}
			}
		}
	} else if (m_terrainIndices) {
		SDL_GPUBufferBinding indexBinding {m_terrainIndices, 0};
		SDL_BindGPUIndexBuffer(pass, &indexBinding, SDL_GPU_INDEXELEMENTSIZE_16BIT);
		morph(0, false);
		for (const TerrainPatch& patch : m_terrain) {
			if (!frustum.containsBox(patch.boundsMin, patch.boundsMax)) {
				continue;
			}
			SDL_GPUBufferBinding vertexBinding {patch.vertices, 0};
			SDL_BindGPUVertexBuffers(pass, 0, &vertexBinding, 1);
			SDL_DrawGPUIndexedPrimitives(pass, m_terrainIndexCount, 1, 0, 0, 0);
		}
	}
}

void LevelRenderer::renderEnhancedPrepass(SDL_GPUCommandBuffer* commands, const Camera& camera,
	const Mat4& viewProjection, float seconds, float aspect)
{
	const GpuContext::EnhancedPipelines& p = m_gpu.enhancedPipelines();
	const scene::RendererSettings switchDefaults;
	const scene::RendererSettings& switches = m_sources && m_sources->renderer ? *m_sources->renderer : switchDefaults;
	const float texel[4] = {1.0f / static_cast<float>(m_enh.size[0]), 1.0f / static_cast<float>(m_enh.size[1]),
		static_cast<float>(m_enh.size[0]), static_cast<float>(m_enh.size[1])};
	const auto fullscreen = [&](SDL_GPUTexture* target, SDL_GPUGraphicsPipeline* pipeline, const void* uniforms,
								uint32_t size, std::initializer_list<SDL_GPUTextureSamplerBinding> samplers) {
		SDL_GPUColorTargetInfo color {};
		color.texture = target;
		color.load_op = SDL_GPU_LOADOP_DONT_CARE;
		color.store_op = SDL_GPU_STOREOP_STORE;
		SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(commands, &color, 1, nullptr);
		SDL_BindGPUGraphicsPipeline(pass, pipeline);
		SDL_PushGPUFragmentUniformData(commands, 0, uniforms, size);
		SDL_BindGPUFragmentSamplers(pass, 0, samplers.begin(), static_cast<uint32_t>(samplers.size()));
		SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
		SDL_EndGPURenderPass(pass);
	};
	// An instance's transforms as the world pass sends them (parts, the leaves' sway).
	const float windSpeed = m_sources && m_sources->wind ? m_sources->wind->speedAt() : 0.0f;
	const auto placeInstance = [&](const Instance& instance, const GpuMesh& mesh, TransformUniforms& transforms) {
		transforms.worldViewProjection = instance.world * viewProjection;
		transforms.world = instance.world;
		if (instance.parts.empty() && !mesh.skinned) {
			transforms.sendParts = false;
		} else {
			for (int i = 0; i < kMaxMeshParts; ++i) {
				transforms.parts[i] = static_cast<size_t>(i) < instance.parts.size() ? instance.parts[static_cast<size_t>(i)]
																					: Mat4 {};
			}
			transforms.sendParts = true;
		}
		const scene::WindSettings* wind = m_sources ? m_sources->wind : nullptr;
		transforms.sway[0] = 0;
		transforms.sway[1] = mesh.bounds.radius;
		transforms.sway[2] = (wind && !wind->localWinds.empty()
				? wind->speedAt({instance.world.at(3, 0), instance.world.at(3, 1), instance.world.at(3, 2)})
				: windSpeed) + 5;
		transforms.sway[3] = seconds;
	};
	// Its opaque materials (the overgrowth's atlas ones left out: their
	// coordinates need the atlas's offset, which the caster shader hasn't).
	const auto drawn = [](const Submesh& submesh, float fade) {
		return meshQueue(submesh.blended, submesh.additive, fade) == MeshQueue::Opaque && submesh.uvAtlas[0] == 1 &&
			submesh.uvAtlas[1] == 1;
	};
	const auto bindMesh = [](SDL_GPURenderPass* pass, const GpuMesh*& bound, const GpuMesh* mesh) {
		if (mesh != bound) {
			bound = mesh;
			SDL_GPUBufferBinding vertexBinding {mesh->vertices, 0};
			SDL_BindGPUVertexBuffers(pass, 0, &vertexBinding, 1);
			SDL_GPUBufferBinding indexBinding {mesh->indices, 0};
			SDL_BindGPUIndexBuffer(pass, &indexBinding, SDL_GPU_INDEXELEMENTSIZE_16BIT);
		}
	};
	const auto alphaTest = [&](SDL_GPURenderPass* pass, const Submesh& submesh, float firstPerson = 0.0f) {
		const float caster[4] = {submesh.alphaReference, firstPerson, 0, 0}; // y: motion.frag's first-person flag
		SDL_PushGPUFragmentUniformData(commands, 0, caster, sizeof(caster));
		SDL_GPUTextureSamplerBinding sampler {submesh.texture, m_gpu.repeatSampler()};
		SDL_BindGPUFragmentSamplers(pass, 0, &sampler, 1);
	};
	static const std::vector<anim::Matrix> unposed;
	// A material's pipeline, back faces culled where the world pass culls them (meshCulled):
	// from inside a mesh its far side must not stand in front of what is seen through it.
	const auto cullAs = [](SDL_GPURenderPass* pass, SDL_GPUGraphicsPipeline*& bound, const GpuMesh& mesh,
							const Submesh& submesh, SDL_GPUGraphicsPipeline* twoSided, SDL_GPUGraphicsPipeline* culled) {
		SDL_GPUGraphicsPipeline* pipeline =
			culled && meshCulled(mesh.bundled || mesh.skinned, submesh.blended, submesh.leaf) ? culled : twoSided;
		if (pipeline != bound) {
			bound = pipeline;
			SDL_BindGPUGraphicsPipeline(pass, pipeline);
		}
	};

	// The depth: the terrain, then the opaque meshes.
	{
		SDL_GPUDepthStencilTargetInfo depth {};
		depth.texture = m_enh.depth;
		depth.clear_depth = 1.0f;
		depth.load_op = SDL_GPU_LOADOP_CLEAR;
		depth.store_op = SDL_GPU_STOREOP_STORE;
		depth.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
		depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
		SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(commands, nullptr, 0, &depth);
		if (switches.drawTerrain) {
			SDL_BindGPUGraphicsPipeline(pass, p.terrainDepth);
			drawTerrainDepth(commands, pass, camera, viewProjection, false);
		}
		SDL_GPUGraphicsPipeline* pipeline = p.depth;
		SDL_BindGPUGraphicsPipeline(pass, pipeline);
		const GpuMesh* bound = nullptr;
		TransformUniforms transforms {};
		for (const DrawItem& item : m_drawList) {
			const float fade = item.drawnFade();
			if (std::none_of(item.mesh->submeshes.begin(), item.mesh->submeshes.end(),
					[&](const Submesh& s) { return drawn(s, fade); })) {
				continue;
			}
			bindMesh(pass, bound, item.mesh);
			placeInstance(*item.instance, *item.mesh, transforms);
			pushTransforms(commands, transforms);
			const std::vector<anim::Matrix>& pose = item.mesh->skinned ? poseFor(*item.instance, seconds) : unposed;
			bool swaying = false;
			for (const Submesh& submesh : item.mesh->submeshes) {
				if (!drawn(submesh, fade)) {
					continue;
				}
				if (item.mesh->skinned) {
					if (submesh.rig < 0 || pose.empty()) {
						continue;
					}
					skinPalette(*item.mesh, submesh, pose, transforms);
					pushTransforms(commands, transforms);
				}
				const bool sway = submesh.leaf && !item.instance->overgrowth;
				if (sway != swaying) {
					swaying = sway;
					transforms.sway[0] = sway ? 1.0f : 0.0f;
					pushTransforms(commands, transforms);
				}
				cullAs(pass, pipeline, *item.mesh, submesh, p.depth, p.depthCulled);
				alphaTest(pass, submesh);
				SDL_DrawGPUIndexedPrimitives(pass, submesh.indexCount, 1, submesh.firstIndex, submesh.vertexOffset, 0);
			}
		}
		SDL_EndGPURenderPass(pass);
	}

	// The normals, the linear depth and the camera's motion.
	{
		GBufferUniforms g;
		// Not the view-projection's inverse: its translation (a world some
		// 400 m from the origin) magnifies the depth's rounding near 1 into
		// millimetres, more than a pixel's spacing at high resolutions.
		g.inverseProjection = enhanced::inverse(m_enh.jittered ? m_enh.projection * m_enh.jitter : m_enh.projection);
		g.inverseView = enhanced::inverse(m_enh.view);
		g.viewProjection = m_enh.viewProjection;
		g.previousViewProjection = m_enh.previousViewProjection;
		std::copy(texel, texel + 4, g.texel);
		SDL_GPUColorTargetInfo targets[2] {};
		targets[0].texture = m_enh.normalDepth;
		targets[1].texture = m_enh.motion;
		for (SDL_GPUColorTargetInfo& target : targets) {
			target.load_op = SDL_GPU_LOADOP_DONT_CARE;
			target.store_op = SDL_GPU_STOREOP_STORE;
		}
		SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(commands, targets, 2, nullptr);
		SDL_BindGPUGraphicsPipeline(pass, p.gbuffer);
		SDL_PushGPUFragmentUniformData(commands, 0, &g, sizeof(g));
		SDL_GPUTextureSamplerBinding sampler {m_enh.depth, m_gpu.pointSampler()};
		SDL_BindGPUFragmentSamplers(pass, 0, &sampler, 1);
		SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
		SDL_EndGPURenderPass(pass);
	}

	// The moving meshes' motion, then the first person's (none: it rides the
	// view; TAA's alone: RTAO keeps the world's motion behind it).
	if (m_enh.motionVectors) {
		SDL_GPUColorTargetInfo color {};
		color.texture = m_enh.motion;
		color.load_op = SDL_GPU_LOADOP_LOAD;
		color.store_op = SDL_GPU_STOREOP_STORE;
		SDL_GPUDepthStencilTargetInfo depth {};
		depth.texture = m_enh.depth;
		depth.load_op = SDL_GPU_LOADOP_LOAD;
		depth.store_op = SDL_GPU_STOREOP_DONT_CARE;
		depth.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
		depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
		SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(commands, &color, 1, &depth);
		SDL_GPUGraphicsPipeline* pipeline = p.motion;
		SDL_BindGPUGraphicsPipeline(pass, pipeline);
		const GpuMesh* bound = nullptr;
		TransformUniforms transforms {};
		MotionUniforms motion;
		TransformUniforms previousPalette {};
		for (const DrawItem& item : m_drawList) {
			const GpuMesh& mesh = *item.mesh;
			const Instance& instance = *item.instance;
			const float fade = item.drawnFade();
			if ((!mesh.bundled && !mesh.skinned) ||
				std::none_of(mesh.submeshes.begin(), mesh.submeshes.end(), [&](const Submesh& s) { return drawn(s, fade); })) {
				continue;
			}
			// Last frame's placement if it was drawn then, else this frame's.
			const bool known = instance.previousFrame + 1 == m_enh.frame;
			bindMesh(pass, bound, &mesh);
			placeInstance(instance, mesh, transforms);
			transforms.sendParts = true;
			pushTransforms(commands, transforms);
			motion.current = instance.world * m_enh.viewProjection;
			motion.previous = (known ? instance.previousWorld : instance.world) * m_enh.previousViewProjection;
			const std::vector<Mat4>& parts = known ? instance.previousParts : instance.parts;
			for (int i = 0; i < kMaxMeshParts; ++i) {
				motion.previousParts[i] = static_cast<size_t>(i) < parts.size() ? parts[static_cast<size_t>(i)] : Mat4 {};
			}
			const std::vector<anim::Matrix>& pose = mesh.skinned ? poseFor(instance, seconds) : unposed;
			const std::vector<anim::Matrix>& previousPose = known && !instance.previousPose.empty() ? instance.previousPose : pose;
			bool pushed = false;
			for (const Submesh& submesh : mesh.submeshes) {
				if (!drawn(submesh, fade)) {
					continue;
				}
				if (mesh.skinned) {
					if (submesh.rig < 0 || pose.empty()) {
						continue;
					}
					skinPalette(mesh, submesh, pose, transforms);
					pushTransforms(commands, transforms);
					skinPalette(mesh, submesh, previousPose, previousPalette);
					std::copy(std::begin(previousPalette.parts), std::end(previousPalette.parts), std::begin(motion.previousParts));
					pushed = false;
				}
				if (!pushed) {
					pushMotion(commands, motion);
					pushed = true;
				}
				cullAs(pass, pipeline, mesh, submesh, p.motion, p.motionCulled);
				alphaTest(pass, submesh);
				SDL_DrawGPUIndexedPrimitives(pass, submesh.indexCount, 1, submesh.firstIndex, submesh.vertexOffset, 0);
			}
		}
		SDL_EndGPURenderPass(pass);

		if (m_enh.taa && m_hasFirstPerson && !m_firstPerson.cloaked && m_sources) {
			const FirstPersonScene& scene = m_firstPerson;
			const Mat4 projection = camera.view() * Mat4::perspective(scene.fovY, aspect, scene.nearPlane, scene.farPlane);
			color.load_op = SDL_GPU_LOADOP_LOAD;
			pass = SDL_BeginGPURenderPass(commands, &color, 1, nullptr);
			SDL_BindGPUGraphicsPipeline(pass, p.motionOverlay);
			bound = nullptr;
			for (const FirstPersonModel& model : scene.models) {
				const GpuMesh* gpuMesh = mesh(*m_sources, model.geometry, model.geometryIndex, model.lod);
				if (!gpuMesh) {
					continue;
				}
				bindMesh(pass, bound, gpuMesh);
				TransformUniforms t {model.world * projection * m_enh.jitter, model.world, {1, 1, 0, 0}, {}};
				for (size_t i = 0; i < model.parts.size() && i < static_cast<size_t>(kMaxMeshParts); ++i) {
					t.parts[i] = model.parts[i];
				}
				motion.current = motion.previous = model.world * projection; // no motion
				for (const Submesh& submesh : gpuMesh->submeshes) {
					if (!drawn(submesh, 1.0f)) {
						continue;
					}
					if (gpuMesh->skinned) {
						if (submesh.rig < 0 || model.pose.empty()) {
							continue;
						}
						const auto& rig = gpuMesh->rigs[static_cast<size_t>(submesh.rig)];
						for (size_t b = 0; b < rig.size() && b < static_cast<size_t>(kMaxMeshParts); ++b) {
							const int node = rig[b].node;
							const anim::Matrix skin = node >= 0 && static_cast<size_t>(node) < model.pose.size()
								? anim::multiply(rig[b].meshToBone, model.pose[static_cast<size_t>(node)])
								: rig[b].meshToBone;
							std::copy(skin.begin(), skin.end(), t.parts[b].m.begin());
						}
					}
					pushTransforms(commands, t);
					std::copy(std::begin(t.parts), std::end(t.parts), std::begin(motion.previousParts));
					pushMotion(commands, motion);
					alphaTest(pass, submesh, 1.0f);
					SDL_DrawGPUIndexedPrimitives(pass, submesh.indexCount, 1, submesh.firstIndex, submesh.vertexOffset, 0);
				}
			}
			SDL_EndGPURenderPass(pass);
		}
	}

	// The ambient occlusion, then its pattern blurred away: ray traced
	// (enhanced.rtao) or GTAO's, never both.
	m_enh.aoSampled = m_enh.ao;
	if (m_enh.ssao && m_enh.rtao && dispatchRtao(commands)) {
		fullscreen(m_enh.ao, p.aoBlur, texel, sizeof(texel),
			{{m_enh.rtRaw, m_gpu.pointSampler()}, {m_enh.normalDepth, m_gpu.pointSampler()}});
	} else if (m_enh.ssao) {
		GtaoUniforms g;
		g.projection[0] = 1.0f / m_enh.projection.at(0, 0);
		g.projection[1] = 1.0f / m_enh.projection.at(1, 1);
		g.projection[2] = m_enh.jitter.at(3, 0);
		g.projection[3] = m_enh.jitter.at(3, 1);
		g.params[0] = kAORadius;
		g.params[1] = kFarPlane * 0.98f;
		g.params[2] = std::fmod(static_cast<float>(m_enh.frame) * 0.618034f, 1.0f);
		std::copy(texel, texel + 4, g.texel);
		const scene::EnhancedSettings* settings = m_sources ? m_sources->enhanced : nullptr;
		rt::RtHalfRes* half =
			settings && settings->gtaoResolutionScale < 0.75f ? ensureGtaoHalf(m_enh.size[0], m_enh.size[1]) : nullptr;
		if (!half) {
			releaseGtaoHalf();
		}
		// enhanced.gtaoResolutionScale 0.5: on the half grid (RtGpu.h's
		// halfGrid: its texel centres on full pixels (2x, 2y)), blurred there,
		// then up to the full size against the full G-buffer.
		const rt::View view = rt::View::fromMatrices(m_enh.view, m_enh.projection, m_enh.size[0], m_enh.size[1]);
		const float jitterX = m_enh.jitter.at(3, 0), jitterY = m_enh.jitter.at(3, 1);
		if (half && half->downsample(commands, m_enh.normalDepth, m_gpu.pointSampler())) {
			const rt::HalfGrid grid = rt::halfGrid(view, jitterX, jitterY);
			GtaoUniforms h = g;
			h.projection[0] = 1.0f / grid.view.xScale;
			h.projection[1] = 1.0f / grid.view.yScale;
			h.projection[2] = grid.jitterX;
			h.projection[3] = grid.jitterY;
			const float w = static_cast<float>(half->width()), hgt = static_cast<float>(half->height());
			const float halfTexel[4] = {1.0f / w, 1.0f / hgt, w, hgt};
			std::copy(halfTexel, halfTexel + 4, h.texel);
			fullscreen(m_enh.gtaoHalfRaw, p.gtao, &h, sizeof(h), {{half->normalDepth(), m_gpu.pointSampler()}});
			if (half->blur(commands, m_gpu.pointSampler(), m_enh.gtaoHalfRaw)
				&& half->upsample(commands, m_enh.normalDepth, m_gpu.pointSampler(), half->ao(), m_enh.gtaoUp, view,
					jitterX, jitterY)) {
				m_enh.aoSampled = m_enh.gtaoUp;
				return;
			}
		}
		fullscreen(m_enh.aoRaw, p.gtao, &g, sizeof(g), {{m_enh.normalDepth, m_gpu.pointSampler()}});
		fullscreen(m_enh.ao, p.aoBlur, texel, sizeof(texel),
			{{m_enh.aoRaw, m_gpu.pointSampler()}, {m_enh.normalDepth, m_gpu.pointSampler()}});
	}
}

// enhanced.gtaoResolutionScale's half grid and its two targets for a full
// target of width x height (remade when it changes); null when the GPU took
// none of the pipelines or the targets: the full size then, and from then on
// (not made again every frame).
rt::RtHalfRes* LevelRenderer::ensureGtaoHalf(uint32_t width, uint32_t height)
{
	if (m_enh.gtaoHalfFailed) {
		return nullptr;
	}
	if (!m_enh.gtaoHalf) {
		auto made = std::make_shared<rt::RtHalfRes>(m_gpu.device());
		if (!made->ready()) {
			std::fprintf(stderr, "enhanced.gtaoResolutionScale: no compute pipelines (%s); the full size instead\n",
				made->error().c_str());
			m_enh.gtaoHalfFailed = true;
			return nullptr;
		}
		m_enh.gtaoHalf = std::move(made);
	}
	rt::RtHalfRes& half = *m_enh.gtaoHalf;
	const auto fail = [this](const std::string& what) {
		std::fprintf(stderr, "enhanced.gtaoResolutionScale: no half-size targets (%s); the full size instead\n",
			what.c_str());
		m_enh.gtaoHalfFailed = true;
		return nullptr;
	};
	if (!half.ensure(width, height)) {
		return fail(half.error());
	}
	if (!m_enh.gtaoHalfRaw || !m_enh.gtaoUp || m_enh.gtaoSize[0] != width || m_enh.gtaoSize[1] != height) {
		SDL_GPUDevice* device = m_gpu.device();
		release(device, m_enh.gtaoHalfRaw);
		release(device, m_enh.gtaoUp);
		m_enh.gtaoHalfRaw = m_gpu.createRenderTexture(half.width(), half.height(), GpuContext::kAOFormat);
		SDL_GPUTextureCreateInfo info {};
		info.type = SDL_GPU_TEXTURETYPE_2D;
		info.format = SDL_GPU_TEXTUREFORMAT_R32_FLOAT;
		info.usage = SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE | SDL_GPU_TEXTUREUSAGE_SAMPLER;
		info.width = std::max<uint32_t>(width, 1);
		info.height = std::max<uint32_t>(height, 1);
		info.layer_count_or_depth = 1;
		info.num_levels = 1;
		m_enh.gtaoUp = SDL_CreateGPUTexture(device, &info);
		m_enh.gtaoSize[0] = width;
		m_enh.gtaoSize[1] = height;
	}
	if (!m_enh.gtaoHalfRaw || !m_enh.gtaoUp) {
		return fail(SDL_GetError());
	}
	return &half;
}

void LevelRenderer::releaseGtaoHalf()
{
	if (!m_enh.gtaoHalf && !m_enh.gtaoHalfRaw && !m_enh.gtaoUp) {
		return;
	}
	SDL_GPUDevice* device = m_gpu.device();
	release(device, m_enh.gtaoHalfRaw);
	release(device, m_enh.gtaoUp);
	m_enh.gtaoHalf.reset();
	m_enh.gtaoSize[0] = m_enh.gtaoSize[1] = 0;
	if (m_enh.aoSampled != m_enh.ao) {
		m_enh.aoSampled = nullptr;
	}
}

// ---- TAA ----------------------------------------------------------------------------

void LevelRenderer::resolveTaa(SDL_GPUCommandBuffer* commands)
{
	SDL_GPUTexture* resolved = m_enh.history[m_enh.historyNext];
	SDL_GPUTexture* previous = m_enh.history[1 - m_enh.historyNext];
	TaaUniforms u;
	u.texel[0] = 1.0f / static_cast<float>(m_enh.size[0]);
	u.texel[1] = 1.0f / static_cast<float>(m_enh.size[1]);
	u.params[0] = m_enh.historyValid ? 1.0f : 0.0f;
	u.params[1] = kTaaHistory;
	SDL_GPUColorTargetInfo color {};
	color.texture = resolved;
	color.load_op = SDL_GPU_LOADOP_DONT_CARE;
	color.store_op = SDL_GPU_STOREOP_STORE;
	SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(commands, &color, 1, nullptr);
	SDL_BindGPUGraphicsPipeline(pass, m_gpu.enhancedPipelines().taa);
	SDL_PushGPUFragmentUniformData(commands, 0, &u, sizeof(u));
	SDL_GPUTextureSamplerBinding samplers[4] = {
		{m_sceneColor, m_gpu.clampSampler()},
		{previous, m_gpu.clampSampler()},
		{m_enh.motion, m_gpu.pointSampler()},
		{m_enh.normalDepth, m_gpu.pointSampler()},
	};
	SDL_BindGPUFragmentSamplers(pass, 0, samplers, 4);
	SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
	SDL_EndGPURenderPass(pass);
	m_postSource = resolved;
	m_enh.historyNext = 1 - m_enh.historyNext;
	m_enh.historyValid = true;
}

// ---- the cascaded shadows ---------------------------------------------------------

void LevelRenderer::renderCascades(SDL_GPUCommandBuffer* commands, const Camera& camera,
	const scene::LightSettings& lights, float seconds, float aspect)
{
	const scene::ShadowSettings defaults;
	const scene::ShadowSettings& settings = m_sources && m_sources->shadows ? *m_sources->shadows : defaults;
	EnhancedShadowUniforms& u = m_enh.shadows;
	u = EnhancedShadowUniforms {};
	u.base = m_shadowUniforms; // the hemi map's constants (renderShadows)
	// The same switches as the single region's.
	if (!(settings.dynamicShadowsEnabled && settings.quality > 0 && m_gpu.emptyShadowMap())) {
		return;
	}
	const uint32_t size = std::min<uint32_t>(shadowMapTexels(settings.quality, settings.shadowMapSize), 2048);
	if (size != m_enh.cascadeSize) {
		release(m_gpu.device(), m_enh.cascadeDynamic);
		release(m_gpu.device(), m_enh.cascadeStatic);
		release(m_gpu.device(), m_enh.cascadeStaticMeshes);
		// The dynamic atlas has a third row of tiles: the Titans' hulls (below).
		m_enh.cascadeDynamic = m_gpu.createShadowMap(size * 2, size * 3);
		m_enh.cascadeStatic = m_gpu.createShadowMap(size * 2);
		m_enh.cascadeSize = size;
		m_enh.staticValid = false;
		m_enh.staticMeshesValid = false;
	}
	if (!m_enh.cascadeDynamic || !m_enh.cascadeStatic) {
		return;
	}
	// Four cascades to three times the single region's reach (120..400 m),
	// each a sphere about its slice of the view, its centre snapped to a
	// quarter of its radius.
	const float reach = std::clamp(shadowRegionRadius(settings.quality, settings.shadowMapDepthDistance) * 3.0f, 120.0f, 400.0f);
	// Nearer the log split than the default: the first cascade ends some 7 m out,
	// about 2 cm a texel at 1024, for the shadows at the player's feet.
	const auto far = enhanced::cascadeSplits(camera.nearPlane, reach, 0.9f);
	const float tanY = std::tan(camera.fovY * 0.5f);
	const Vec3f forward = camera.forward();
	const Vec3f towardsLight = normalize(Vec3f {-lights.sunDirection[0], -lights.sunDirection[1], -lights.sunDirection[2]});
	const Vec3f up = std::fabs(towardsLight.y) > 0.99f ? Vec3f {0, 0, 1} : Vec3f {0, 1, 0};
	// enhanced.titanShadows: a Titan 200 m up under a low sun is far along the light.
	const float headroom = m_enh.titanShadows
		? std::clamp(200.0f / std::max(towardsLight.y, 0.05f), kShadowHeadroom, 2000.0f)
		: kShadowHeadroom;
	const float depthRange = headroom * 2;
	const scene::RendererSettings switchDefaults;
	const scene::RendererSettings& switches = m_sources && m_sources->renderer ? *m_sources->renderer : switchDefaults;
	const bool drawTerrain = switches.drawTerrain && (!m_terrainCells.empty() || m_terrainIndices);
	// Terrain morphs with camera movement even while the cascade matrices are
	// snapped in place. Reuse the atlas only while both inputs are unchanged.
	std::array<float, 9> terrainLodInputs {};
	if (drawTerrain && !m_terrainCells.empty()) {
		terrainLodInputs = {camera.position.x, camera.position.z, m_terrainHeightAboveGround, m_terrainLodSwitch,
			switches.lod2Start, switches.lod0SwitchStart, switches.lod0SwitchStop,
			switches.lod1SwitchStart, switches.lod1SwitchStop};
	}
	bool redrawMeshes = !m_enh.staticValid || m_enh.staticInstances != m_instances.size();
	for (int i = 0; i < enhanced::kCascades; ++i) {
		const float nearSplit = i == 0 ? camera.nearPlane : far[static_cast<size_t>(i - 1)];
		const enhanced::SliceSphere sphere = enhanced::sliceSphere(nearSplit, far[static_cast<size_t>(i)], tanY * aspect, tanY);
		const float radius = std::ceil(sphere.radius * 1.25f);
		const float step = radius * 0.25f;
		const Vec3f wanted = camera.position + forward * sphere.distance;
		const Vec3f center {std::round(wanted.x / step) * step, std::round(wanted.y / step) * step,
			std::round(wanted.z / step) * step};
		const Mat4 vp = Mat4::lookAt(center + towardsLight * headroom, center, up) * orthographic(radius, depthRange);
		m_enh.cascadeViewProjection[i] = vp;
		m_enh.cascadeRadius[i] = radius;
		redrawMeshes = redrawMeshes || vp.m != m_enh.staticViewProjection[i].m;
		Mat4 quadrant;
		quadrant.at(0, 0) = 0.5f;
		quadrant.at(1, 1) = 0.5f;
		quadrant.at(3, 0) = static_cast<float>(i & 1) * 0.5f;
		quadrant.at(3, 1) = static_cast<float>(i >> 1) * 0.5f;
		u.cascadeMatrix[i] = vp * kClipToTexture * quadrant;
		u.cascadeFar[i] = far[static_cast<size_t>(i)];
		// 5 cm and a texel of the light's depth (the slope bias does the rest).
		u.cascadeBias[i] = (0.05f + settings.shadowMapDepthBias + 2 * radius / static_cast<float>(size)) / depthRange;
	}
	const GpuContext::EnhancedPipelines& p = m_gpu.enhancedPipelines();
	const auto drawAtlas = [&](SDL_GPUTexture* atlas, bool statics, bool terrain, SDL_GPUTexture* meshDepth = nullptr) {
		SDL_GPUDepthStencilTargetInfo depth {};
		depth.texture = atlas;
		depth.clear_depth = 1.0f;
		depth.load_op = meshDepth ? SDL_GPU_LOADOP_DONT_CARE : SDL_GPU_LOADOP_CLEAR;
		depth.store_op = SDL_GPU_STOREOP_STORE;
		depth.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
		depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
		SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(commands, nullptr, 0, &depth);
		if (meshDepth) {
			SDL_BindGPUGraphicsPipeline(pass, p.shadowDepthCopy);
			const SDL_GPUTextureSamplerBinding binding {meshDepth, m_gpu.pointSampler()};
			SDL_BindGPUFragmentSamplers(pass, 0, &binding, 1);
			SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
		}
		size_t casters = 0, draws = 0;
		for (int i = 0; i < enhanced::kCascades; ++i) {
			const SDL_GPUViewport viewport {static_cast<float>((i & 1) * size), static_cast<float>((i >> 1) * size),
				static_cast<float>(size), static_cast<float>(size), 0, 1};
			SDL_SetGPUViewport(pass, &viewport);
			if (!meshDepth) {
				SDL_BindGPUGraphicsPipeline(pass, m_gpu.shadowCasterPipeline());
				drawShadowCasterInstances(commands, pass, m_enh.cascadeViewProjection[i], m_enh.cascadeRadius[i], statics,
					seconds, casters, draws);
			}
			if (terrain) {
				SDL_BindGPUGraphicsPipeline(pass, p.terrainCaster);
				drawTerrainDepth(commands, pass, camera, m_enh.cascadeViewProjection[i], true);
			}
		}
		SDL_EndGPURenderPass(pass);
	};
	if (settings.dynamicStaticMeshShadowsEnabled && settings.shadowMapIncludeStaticMeshes) {
		const bool redrawStatic = redrawMeshes || drawTerrain != m_enh.staticTerrainDrawn ||
			terrainLodInputs != m_enh.staticTerrainLodInputs;
		if (redrawStatic) {
			if (redrawMeshes) {
				m_enh.staticMeshesValid = false;
			}
			// Camera motion changes terrain depth even while the snapped
			// mesh projection stays fixed. Cache those mesh draws separately.
			if (drawTerrain && !m_terrainCells.empty() && p.shadowDepthCopy) {
				if (!m_enh.cascadeStaticMeshes) {
					m_enh.cascadeStaticMeshes = m_gpu.createShadowMap(size * 2);
				}
				if (m_enh.cascadeStaticMeshes && !m_enh.staticMeshesValid) {
					drawAtlas(m_enh.cascadeStaticMeshes, true, false);
					m_enh.staticMeshesValid = true;
				}
			}
			drawAtlas(m_enh.cascadeStatic, true, drawTerrain,
				drawTerrain && m_enh.staticMeshesValid ? m_enh.cascadeStaticMeshes : nullptr);
			m_enh.staticValid = true;
			m_enh.staticInstances = m_instances.size();
			std::copy(std::begin(m_enh.cascadeViewProjection), std::end(m_enh.cascadeViewProjection),
				std::begin(m_enh.staticViewProjection));
			m_enh.staticTerrainDrawn = drawTerrain;
			m_enh.staticTerrainLodInputs = terrainLodInputs;
		}
	} else {
		m_enh.staticValid = false;
	}
	for (const Instance& instance : m_instances) {
		instance.shadowCaster = false;
	}
	drawAtlas(m_enh.cascadeDynamic, false, false);
	// enhanced.titanShadows past the cascades: each Titan's hull into a tile
	// fitted to it (the hulls gathered by nearness: at most two Titans) in the
	// dynamic atlas's third row, which the variants read where no cascade
	// reaches (enhanced_shadow.glsl farShadow).
	if (m_enh.titanShadows && !m_cameraInTitan) {
		struct Hull {
			Vec3f low, high;
			std::vector<const Instance*> pieces;
		};
		Hull hulls[2];
		int count = 0;
		for (const Instance& instance : m_instances) {
			const GpuMesh* mesh = instance.mesh;
			if (!mesh || !mesh->titanExterior || mesh->skinned || mesh->bundled || instance.hidden || instance.fade < 1.0f) {
				continue;
			}
			const BoundingSphere s = instanceBounds(instance, *mesh);
			if (s.radius < 0) {
				continue;
			}
			int at = 0;
			for (; at < count; ++at) {
				const Vec3f d = s.center - (hulls[at].low + hulls[at].high) * 0.5f;
				if (dot(d, d) < 700.0f * 700.0f) {
					break;
				}
			}
			const Vec3f r {s.radius, s.radius, s.radius};
			if (at == count) {
				if (count == 2) {
					continue;
				}
				hulls[count++] = {s.center - r, s.center + r, {}};
			} else {
				Hull& h = hulls[at];
				h.low = {std::min(h.low.x, s.center.x - r.x), std::min(h.low.y, s.center.y - r.y), std::min(h.low.z, s.center.z - r.z)};
				h.high = {std::max(h.high.x, s.center.x + r.x), std::max(h.high.y, s.center.y + r.y), std::max(h.high.z, s.center.z + r.z)};
			}
			hulls[at].pieces.push_back(&instance);
		}
		const uint32_t kTile = size;
		if (count > 0) {
			SDL_GPUDepthStencilTargetInfo depth {};
			depth.texture = m_enh.cascadeDynamic;
			depth.clear_depth = 1.0f;
			depth.load_op = SDL_GPU_LOADOP_LOAD; // the cascades' pass cleared it
			depth.store_op = SDL_GPU_STOREOP_STORE;
			depth.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
			depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
			SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(commands, nullptr, 0, &depth);
			SDL_BindGPUGraphicsPipeline(pass, m_gpu.shadowCasterPipeline());
			float bias = 0;
			for (int i = 0; i < count; ++i) {
				const Vec3f center = (hulls[i].low + hulls[i].high) * 0.5f;
				const Vec3f diagonal = hulls[i].high - hulls[i].low;
				const float radius = std::min(0.5f * std::sqrt(dot(diagonal, diagonal)), 600.0f);
				// The hull, then the ground a Titan's height below it along the light.
				const float depthRange = 2 * radius + std::min(250.0f / std::max(towardsLight.y, 0.05f), 2500.0f);
				const Mat4 vp = Mat4::lookAt(center + towardsLight * radius, center, up) * orthographic(radius, depthRange);
				Mat4 tile;
				tile.at(0, 0) = 0.5f;
				tile.at(1, 1) = 1.0f / 3.0f;
				tile.at(3, 0) = static_cast<float>(i) * 0.5f;
				tile.at(3, 1) = 2.0f / 3.0f;
				u.titanMatrix[i] = vp * kClipToTexture * tile;
				// Half a metre and two texels of the light's depth.
				bias = std::max(bias, (0.5f + 4 * radius / static_cast<float>(kTile)) / depthRange);
				const SDL_GPUViewport viewport {static_cast<float>(i * kTile), static_cast<float>(2 * kTile), static_cast<float>(kTile),
					static_cast<float>(kTile), 0, 1};
				SDL_SetGPUViewport(pass, &viewport);
				for (const Instance* piece : hulls[i].pieces) {
					const GpuMesh* mesh = piece->mesh;
					for (size_t lod = piece->lods.size(); lod-- > 1;) { // the coarsest loaded
						if (piece->lods[lod].resolved && piece->lods[lod].mesh) {
							mesh = piece->lods[lod].mesh;
							break;
						}
					}
					SDL_GPUBufferBinding vertexBinding {mesh->vertices, 0};
					SDL_BindGPUVertexBuffers(pass, 0, &vertexBinding, 1);
					SDL_GPUBufferBinding indexBinding {mesh->indices, 0};
					SDL_BindGPUIndexBuffer(pass, &indexBinding, SDL_GPU_INDEXELEMENTSIZE_16BIT);
					TransformUniforms transforms {};
					transforms.worldViewProjection = piece->world * vp;
					transforms.world = piece->world;
					pushTransforms(commands, transforms);
					for (const Submesh& submesh : mesh->submeshes) {
						if (submesh.blended || submesh.additive || submesh.alphaReference > 0) {
							continue; // glass and grilles cast nothing at this scale
						}
						const float caster[4] = {};
						SDL_PushGPUFragmentUniformData(commands, 0, caster, sizeof(caster));
						SDL_GPUTextureSamplerBinding sampler {submesh.texture, m_gpu.repeatSampler()};
						SDL_BindGPUFragmentSamplers(pass, 0, &sampler, 1);
						SDL_DrawGPUIndexedPrimitives(pass, submesh.indexCount, 1, submesh.firstIndex, submesh.vertexOffset, 0);
					}
				}
			}
			SDL_EndGPURenderPass(pass);
			u.titanParams[0] = static_cast<float>(count);
			u.titanParams[1] = 1.0f / static_cast<float>(kTile * 2);
			u.titanParams[2] = bias;
		}
	}
	u.base.params[0] = 0; // the single region's map is off
	u.base.extra[0] = settings.shadowIntensityBias;
	u.base.extra[1] = 0.8f;
	u.cascadeParams[0] = static_cast<float>(enhanced::kCascades);
	u.cascadeParams[1] = 1.0f / static_cast<float>(size * 2);
	u.cascadeParams[2] = m_enh.staticValid ? 1.0f : 0.0f;
	const scene::EnhancedSettings* enhancedSettings = m_sources ? m_sources->enhanced : nullptr;
	u.cascadeParams[3] = m_enh.staticValid && enhancedSettings && enhancedSettings->staticShadows ? 1.0f : 0.0f;
	// enhanced.softShadows (enhanced_shadow.glsl softShadow): the light's depth a
	// metre, the penumbra's radius a metre between caster and receiver, TAA's frame.
	u.softParams[0] = 1.0f / depthRange;
	u.softParams[1] = enhancedSettings && enhancedSettings->softShadows ? 0.025f : 0.0f;
	u.softParams[2] = m_enh.taa ? static_cast<float>(m_enh.frame % 64) : 0.0f;
	for (int i = 0; i < enhanced::kCascades; ++i) {
		u.cascadeTexel[i] = 2 * m_enh.cascadeRadius[i] / static_cast<float>(size);
	}
	u.viewEye[0] = camera.position.x;
	u.viewEye[1] = camera.position.y;
	u.viewEye[2] = camera.position.z;
	u.viewForward[0] = forward.x;
	u.viewForward[1] = forward.y;
	u.viewForward[2] = forward.z;
}

} // namespace dice::hfe::render
