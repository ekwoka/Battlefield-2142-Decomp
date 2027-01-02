// The GPU device and the pipelines the level renderer uses (SDL3 GPU API:
// Metal on macOS, Vulkan or Direct3D 12 elsewhere).
//
// This replaces RendDX9.dll's Direct3D 9 device: the pipelines of the
// level's passes (meshes, terrain, water, roads, decals, undergrowth,
// particles, the UI), the shadow maps' and the post-production's.
#pragma once

#include "AnimatedUV.h"
#include "MeshQueues.h"
#include "RenderMath.h"
#include "WorldSamples.h"
#include "Texture/DdsFile.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace dice::hfe::render {

// The vertex format of both pipelines.
struct Vertex {
	float position[3];
	float normal[3];
	float texCoord[2];
	float lightmapCoord[2];
	float part;   // bundled-mesh part or skinned-mesh bone index, 0 otherwise
	float part2;  // second bone of skinned meshes (= part otherwise)
	float weight; // weight of `part`; 1 - weight goes to `part2`
	// Static meshes' detail, dirt and crack layer coordinates (texture
	// coordinate sets 1-3).
	float detailCoord[2];
	float dirtCoord[2];
	float crackCoord[2];
	// The mesh's TANGENT (xyz) and the binormal's sign (w): binormal =
	// cross(tangent, normal) x w. Bundled and skinned meshes: 1 - 2 x the
	// third blend-index byte (RaShaderBM createWorld2TanMat, RaShaderSM
	// getTangentBasis); static meshes: RaShaderSTM getBinormalFlipping's
	// 1 - 2 x Pos.w, the FLOAT3 position's w being Direct3D's default 1
	// (every shipped static mesh declares FLOAT3 positions and a FLOAT3
	// tangent).
	float tangent[4];
};

// Uniform blocks (std140-compatible: only vec4 and mat4 members).
constexpr int kMaxMeshParts = 64;
constexpr int kMaxPointLights = 8;

// Every uniform block is pushed whole, and none is over 4 KiB: SDL's
// Vulkan backend binds each slot with a 4096-byte range
// (MAX_UBO_SECTION_SIZE), and its Metal backend binds a push where it
// lands in a 32 KiB buffer, so a block longer than its push runs past the
// buffer's end (tests/ShaderUniformsTest.cpp checks the shaders' blocks).
// The mesh shaders' Transforms block (slot 0) is TransformUniforms up to
// `parts`; the parts are a block of their own (kPartsSlot), sent only for
// meshes that have parts.
constexpr uint32_t kPartsSlot = 2;         // mesh.vert, roadmesh.vert, motion.vert: Parts
constexpr uint32_t kPreviousPartsSlot = 3; // motion.vert: PreviousParts
constexpr uint32_t kMaxUniformBlockSize = 4096;

struct TransformUniforms {
	Mat4 worldViewProjection;
	Mat4 world;
	float lightmapTransform[4] {1, 1, 0, 0}; // scale xy, offset zw into the atlas
	// mesh.vert's leaf sway (RaShaderLeaf.fx without OVERGROWTH): x 1 for a
	// tree's leaves, y the object's radius, z the wind's speed there plus
	// WIND_ADD (5), w GlobalTime.
	float sway[4] {};
	// mesh.vert's normal map frame: x 0 none, 1 the tangent's (bundled,
	// static and skinned meshes' tangents), 2 the object's (RaShaderSM
	// _OBJSPACENORMALMAP_). y: an AnimatedUV technique (uvMatrices). z:
	// set by pushTransforms, 1 when the parts block went (sendParts), else
	// mesh.vert places the vertices by the identity.
	float normalSpace[4] {};
	float trunkSunDirection[4] {}; // world-space direction for per-vertex trunk lighting
	// normalSpace.y 1: an "AnimatedUV" bundled technique (RaShaderBM
	// _HASUVANIMATION_): the texture coordinates are (TexUVRotCenter, 1) x
	// uvMatrix[blend index 3] + TexDiffuse. Each matrix as two vec4s: rows
	// 0 and 1 (xy, xy), then row 2 (xy) (AnimatedUV.h).
	float uvMatrices[kAnimatedUVMatrices * 2][4] {};
	// The Parts block (kPartsSlot): bundled-mesh part transforms, skinned
	// meshes' bones; roadmesh.vert's view-projection is the first.
	Mat4 parts[kMaxMeshParts];
	// Not in the shaders' blocks: whether pushTransforms sends `parts`. A
	// static mesh's vertices all have part 0 and are placed by the identity.
	bool sendParts = true;
};

// The Transforms block's size: everything before `parts`.
constexpr uint32_t kTransformsBlockSize = static_cast<uint32_t>(offsetof(TransformUniforms, parts));
static_assert(kTransformsBlockSize == 448 && sizeof(TransformUniforms::parts) == kMaxUniformBlockSize);

// `t`'s vertex uniforms: the Transforms block whole (slot 0) and, with
// sendParts, the Parts block whole (kPartsSlot). Without it the slot keeps
// its last push, which was whole too (only this pushes there), and mesh.vert
// doesn't read it.
inline void pushTransforms(SDL_GPUCommandBuffer* commands, const TransformUniforms& t)
{
	unsigned char block[kTransformsBlockSize];
	std::memcpy(block, &t, sizeof(block));
	const float hasParts = t.sendParts ? 1.0f : 0.0f;
	std::memcpy(block + offsetof(TransformUniforms, normalSpace) + 2 * sizeof(float), &hasParts, sizeof(hasParts));
	SDL_PushGPUVertexUniformData(commands, 0, block, sizeof(block));
	if (t.sendParts) {
		SDL_PushGPUVertexUniformData(commands, kPartsSlot, t.parts, sizeof(t.parts));
	}
}

// The enhanced prepass's motion.vert (not retail): its Motion block (slot
// 1) and, after it, its PreviousParts block (kPreviousPartsSlot), each
// pushed whole (pushMotion).
struct MotionUniforms {
	Mat4 current;  // world x this frame's view-projection, unjittered
	Mat4 previous; // last frame's world x its view-projection
	Mat4 previousParts[kMaxMeshParts];
};
constexpr uint32_t kMotionBlockSize = static_cast<uint32_t>(offsetof(MotionUniforms, previousParts));
static_assert(kMotionBlockSize == 128 && sizeof(MotionUniforms::previousParts) == kMaxUniformBlockSize);

inline void pushMotion(SDL_GPUCommandBuffer* commands, const MotionUniforms& motion)
{
	SDL_PushGPUVertexUniformData(commands, 1, &motion, kMotionBlockSize);
	SDL_PushGPUVertexUniformData(commands, kPreviousPartsSlot, motion.previousParts, sizeof(motion.previousParts));
}

// Water fragment shader, second uniform block.
struct WaterUniforms {
	float cameraPosition[4]; // w: time in seconds
	float color[4];
	float specularColor[4];  // w: intensity
	float parameters[4];     // alpha add, alpha height multiplier, specular power, has an env map
	float animation[4];      // waterScroll xy, WaterCycleTime, 1 with the volume (the 3D variants)
	float options[4];        // x: 1 with enhanced.clearWater
};

// Particle vertex shader uniforms.
struct ParticleUniforms {
	Mat4 viewProjection;
	float cameraRight[4];
	float cameraUp[4];
};

// Undergrowth vertex shader uniforms.
struct UndergrowthUniforms {
	Mat4 viewProjection;
	float cameraPosition[4];
	float fade[4];            // view distance, fade factor
	float terrainTexCoord[4]; // world xz -> terrain patch texture: scale xy, offset zw
	float swayOffsets[16][4];
};

// Road fragment shader, second uniform block.
struct RoadUniforms {
	// The blend factor, then RoadCompiled.fx's FadeOut (vFadeoutValues: the
	// camera distance's scale and offset, 0x100baa70), then the technique
	// (RoadStatics.h's RoadTechnique: 0 a compiled road).
	float road[4];
	float eye[4]; // the camera, world space
};

// Terrain fragment shader, second uniform block.
struct TerrainDetailUniforms {
	float tiling[8];     // repeats across a patch, per detail layer
	float detailFade[4]; // unused, unused, has detail, unused
	float farTiling[4];  // the low-detail texture: side x, side y, top, y offset
	float farScale[4];   // its coordinates a metre across, has a low-detail texture, unused, a metre up
	float water[4];      // TerrainWaterColor, WaterHeight (below -1e8: no sea)
	// Per detail layer (terrain.frag only; surrounding.frag's block stops
	// above): NEARTEXTILING's side tiling (x, y) and y offset (z), and the
	// layer's pass in w (TerrainLayerKind).
	float layers[6][4];
	float eye[4]; // the camera (vCamerapos), for the envmap layers' reflection
};

// A terrain detail layer's pass (RendDX9 0x1014e570), terrain.frag's
// TerrainDetailUniforms::layers w.
enum class TerrainLayerKind {
	Plain = 0,     // pass 4, Hi_PS_FullDetail
	Mountain = 1,  // pass 5, Hi_PS_FullDetailMounten: its x and z planes from the layer's own texture
	MountainSideA = 2, // ... from the first side texture (sampler 14)
	MountainSideB = 3, // ... from the second (sampler 15)
	EnvMap = 4,    // pass 11, Hi_PS_FullDetailWithEnvMap (the current cube, sampler 13)
};

// terrain.vert's geomorph (TerrainShader_Shared.fx geoMorphPosition); the
// vertices carry their three deltas in metres and the LOD step their edge
// drops at.
struct TerrainMorphUniforms {
	float camera[4];   // x, unused, z, the height above the ground (CAMERAPOS.w - 1)
	float limits[4];   // NEARFARMORPHLIMITS (squared), 1 to morph, 1 to fade the detail by it
	float selector[4]; // MORPHDELTASELECTOR over the scale
	float adder[3][4]; // MORPHDELTAADDER by edge step
	float next[4];     // a LOD 0 cell's morph on towards LOD 2 (TerrainLod.h): LOD 1's limits, its weight
};

struct LightingUniforms {
	float sunDirection[4];
	float sunColor[4];
	float skyColor[4];
	// RaCommon.fx's FogColor (rgb; w the fog's fourth value, the least
	// visibility the near term keeps) and FogRange (0x100355c0: 1 / (e - s),
	// -base / (e - s), -s / (e - s), e / (e - s)); fog.glsl's calcFog.
	float fogColor[4];
	float fogRange[4] {0, 0, 0, 1};
	float material[4]; // x: alpha reference, 0 for opaque; y: 1 with a lightmap;
					   // z: mesh layers (1 detail, 2 dirt, 4 crack) plus the
					   // material's kind (kMaterialBlended, kMaterialAdditive);
					   // w: the object's fade, 0 for none (fadedMeshPipeline)
	float uvOffset[4] {}; // xy: added to the diffuse texture coordinates (mesh.frag)
	float tint[4] {1, 1, 1, 1}; // times the texture (mesh.frag: mesh particles' colour)
	// Point lights (mesh.frag, terrain.frag): count in x; each its position
	// and the range it is gone at (w), its colour and the range it is full
	// up to (w).
	float lightCount[4] {};
	float lightPosition[kMaxPointLights][4] {};
	float lightColor[kMaxPointLights][4] {};
	// Spot lights: the cone's axis (xyz, world space) and its ConeAngle c
	// (w: coneAngle2 in radians; below -1 for a point light).
	float lightSpot[kMaxPointLights][4] {};
	// y: 1 when it lights lightmapped surfaces too
	// (affectLightmappedObjects).
	float lightExtra[kMaxPointLights][4] {};
	// mesh.frag's hemi map (RaShaderBM/SM): HemiMapConstantColor (rgb; a
	// Titan interior map's colour under the object, else 1) and the
	// object's HeightOverTerrain (w), per object (0x10041100's block
	// +0x1ec / +0x1e4).
	float hemiObject[4] {1, 1, 1, 0};
	// mesh.frag's specular (RaShaderSTM getSpecularPixelLighting, RaShaderBM
	// SpecLUT64): xyz the eye, w the kind (0 none, 1 a static mesh's
	// StaticGloss, 2 its detail map's alpha, 3 a bundled mesh's StaticGloss,
	// 4 its colour map's alpha); the colour (staticSpecularColor for statics,
	// sunSpecColor for bundled meshes) and the gloss (w).
	float eye[4] {};
	float specular[4] {};
	// mesh.frag's static per-pixel path and the envmaps: xy RaShaderSTM's
	// ParallaxScaleBias scale (the height scale over the detail map's
	// size, 0x100d9c00; the bias is -0.5 x it), z the kMaterialExtra*
	// bits, w a bundled or skinned mesh's SimpleShadowmap factor on the
	// sun and its specular (0 none, else 1 + it; LevelRenderer::simpleShadowFor).
	float layers[4] {};
};

// The dynamic shadows and the hemi map (shadow.glsl's Shadows block).
struct ShadowUniforms {
	Mat4 shadowMatrix;           // world -> the maps' uv and depth
	float params[4] {};          // x: 1 on, y: a texel in uv, z: depth bias, w: 1 with the static map
	float hemiConstants[4] {};   // xy: corner (x, z), z: size (0 none), w: lerp bias
	float hemiSky[4] {};         // rgb: the sky colour, w: 1 for the sun's occlusion, 2 with the camera in a Titan
	float extra[4] {0, 0.8f, 0, 0}; // x: shadowIntensityBias, y: the fade's start, z: 1 for the undergrowth
};

// The enhanced mode's (Enhanced/enhanced_shadow.glsl's Shadows block): the
// fragment stage's slot 1 for the lit variants, the vertex stage's for
// enh_particle_vs.vert (enhanced.particleVertexShadows).
struct EnhancedShadowUniforms {
	ShadowUniforms base;
	Mat4 cascadeMatrix[4];
	float cascadeFar[4] {};
	float cascadeBias[4] {};
	float cascadeParams[4] {}; // cascades, an atlas texel in uv, 1 with the static atlas
	float viewEye[4] {};
	float viewForward[4] {};
	float aoParams[4] {}; // 1 / width, 1 / height, 1 to apply, strength
	Mat4 titanMatrix[2];
	float titanParams[4] {}; // Titans mapped, a texel in uv, depth bias
	float cascadeTexel[4] {}; // metres a texel, each cascade
	float softParams[4] {};   // the light's depth a metre, penumbra a metre (0: plain PCF), TAA's frame
};

// The sky dome (sky.frag).
struct SkyUniforms {
	float domeCenter[4] {};   // xyz, w: the cloud layers
	float cloudOffsets[4] {}; // TEXOFFSET, TEXOFFSET2
	float cloudFade[4] {};    // start, length, CLOUDLERPFACTORS
	float domeScale[4] {1, 0, 0, 0};
};

// LightingUniforms::material[2] bits beside the layers.
constexpr float kMaterialBlended = 8;   // alpha from the texture (times the fade)
constexpr float kMaterialAdditive = 16; // unlit, added (additiveMeshPipeline)
constexpr float kMaterialHemi = 32;     // a bundled or skinned mesh: the hemi map's ambient
constexpr float kMaterialNormalMap = 64;  // a normal map (the dirt map's binding; RaShaderBM/SM _HASNORMALMAP_)
constexpr float kMaterialNoShadows = 128; // receives no dynamic shadows (the low lighting level's BM/SM)
constexpr float kMaterialTrunk = 256; // RaShaderTrunkSTMBase/Detail
constexpr float kMaterialTitanInterior = 512; // RaShaderSTM _TITANINTERIOR_ with the camera in a Titan
constexpr float kMaterialGIMap = 1024; // RaShaderBM _HASGIMAP_: binding 4, unused by bundled cracks
constexpr float kMaterialGlow = 2048;  // with kMaterialAdditive: BMadditive's defaultTechnique, unfogged (glowMeshPipeline)
// mesh.frag's samplers: 0-4 the material's maps, 5-7 the shadows and the
// hemi map (shadow.glsl), 8 a static mesh's detail normal map, 9 its crack
// normal map, 10 the envmap (a cube).
constexpr uint32_t kMeshSamplers = 11;
constexpr uint32_t kMeshLayerSamplers = 8;
// terrain.frag's samplers: 0-10 the maps and layers, 11-12 the shadows, 13 the
// envmap cube, 14-15 the side-projected layers: Metal's whole 16 (an enhanced
// variant has no slot left for an AO map).
constexpr uint32_t kTerrainSamplers = 16;
// LightingUniforms::layers[2] bits.
constexpr float kLayerDetailNormal = 1; // a static mesh's detail normal map (RaShaderSTM _NDETAIL_)
constexpr float kLayerCrackNormal = 2;  // its crack normal map (_NCRACK_)
constexpr float kLayerParallax = 4;     // parallax on the detail coordinates (_PARALLAXDETAIL_)
constexpr float kLayerEnvMap = 8;       // the level's nearest envmap (EnvMapManager +100)

// The pipelines drawn into the world's target (the world, shimmer,
// camouflage and first-person passes): one set single-sampled, one at the
// antialiasing's sample count (GpuContext::setWorldSamples).
struct WorldPipelines {
	SDL_GPUGraphicsPipeline* mesh = nullptr;
	SDL_GPUGraphicsPipeline* culledMesh = nullptr;
	SDL_GPUGraphicsPipeline* culledFadedMesh = nullptr;
	SDL_GPUGraphicsPipeline* terrain = nullptr;
	SDL_GPUGraphicsPipeline* surrounding = nullptr;
	SDL_GPUGraphicsPipeline* sky = nullptr;
	SDL_GPUGraphicsPipeline* fadedMesh = nullptr;
	SDL_GPUGraphicsPipeline* additiveMesh = nullptr;
	SDL_GPUGraphicsPipeline* glowMesh = nullptr;
	SDL_GPUGraphicsPipeline* water = nullptr;
	SDL_GPUGraphicsPipeline* road = nullptr;
	SDL_GPUGraphicsPipeline* roadMesh = nullptr;
	SDL_GPUGraphicsPipeline* decal = nullptr;
	SDL_GPUGraphicsPipeline* undergrowth = nullptr;
	SDL_GPUGraphicsPipeline* particle = nullptr;
	SDL_GPUGraphicsPipeline* shimmer = nullptr;
	SDL_GPUGraphicsPipeline* additiveParticle = nullptr;
	SDL_GPUGraphicsPipeline* camo = nullptr;
	// Multisampled sets only: meshPipeline's and undergrowthPipeline's state
	// with alpha to coverage.
	SDL_GPUGraphicsPipeline* coverageMesh = nullptr;
	SDL_GPUGraphicsPipeline* coverageUndergrowth = nullptr;
};

class GpuContext {
public:
	// `window` may be null to render offscreen only.
	static std::unique_ptr<GpuContext> create(SDL_Window* window, std::string& error);
	~GpuContext();

	SDL_GPUDevice* device() const { return m_device; }
	// The antialiasing (VideoSettings.setAntialiasing): the world pipelines'
	// sample count, the most at or below `requested` that the colour and
	// depth formats support (1: single-sampled, the multisampled set made
	// the first time a count is asked for). Returns the count in effect.
	// `enhancedLit` (not retail): this frame draws the enhanced lit
	// variants, which are single-sampled, so the world is too
	// (WorldSamples.h); decided here, before the frame's targets are made.
	uint32_t setWorldSamples(uint32_t requested, bool enhancedLit = false);
	// The count the world's targets and pipelines take.
	uint32_t worldSamples() const { return m_samples.samples(); }
	// The sample counts above one that both formats take (SDL GPU's 2, 4
	// and 8), ascending: what the video options offer, as RendDX9 lists
	// the multisample types the device accepts (0x10007e30, 0x1000fb60).
	std::vector<uint32_t> sampleCounts() const;
	// A colour (or with `depth` a depth-stencil) target of the world's
	// sample count, for the multisampled world pass.
	SDL_GPUTexture* createMultisampleTarget(uint32_t width, uint32_t height, bool depth);
	// Alpha to coverage (the overgrowth's leaves, the undergrowth): null
	// while the world is single-sampled.
	SDL_GPUGraphicsPipeline* coverageMeshPipeline() const { return world().coverageMesh; }
	SDL_GPUGraphicsPipeline* coverageUndergrowthPipeline() const { return world().coverageUndergrowth; }
	SDL_Window* window() const { return m_window; }
	// The swapchain's present mode: vsync, or with BF2142_NO_VSYNC immediate or mailbox.
	const char* presentMode() const { return m_presentMode; }
	SDL_GPUGraphicsPipeline* meshPipeline() const { return m_samples.enhancedLit() ? m_enhanced.mesh : world().mesh; }
	SDL_GPUGraphicsPipeline* terrainPipeline() const { return m_samples.enhancedLit() ? m_enhanced.terrain : world().terrain; }
	// The surrounding terrain (secondary heightmaps): terrain.vert with
	// surrounding.frag.
	SDL_GPUGraphicsPipeline* surroundingPipeline() const { return world().surrounding; }
	// Mesh shaders without depth test or write, for the sky dome.
	SDL_GPUGraphicsPipeline* skyPipeline() const { return world().sky; }
	// Meshes fading out (LightingUniforms material.w their alpha): blended,
	// no depth writes.
	// Also blended materials (RendDX9's transparency queues): SRCALPHA /
	// INVSRCALPHA, no culling (CullMode 1, 0x100c3880).
	SDL_GPUGraphicsPipeline* fadedMeshPipeline() const { return m_samples.enhancedLit() ? m_enhanced.fadedMesh : world().fadedMesh; }
	// Additive materials (hasAdditiveAlpha, BMadditive): SRCALPHA / ONE,
	// depth-tested, not written.
	SDL_GPUGraphicsPipeline* additiveMeshPipeline() const { return m_samples.enhancedLit() ? m_enhanced.additiveMesh : world().additiveMesh; }
	// The alpha_one glows (BMadditive's defaultTechnique, ZEnable false): added, not depth-tested.
	SDL_GPUGraphicsPipeline* glowMeshPipeline() const { return m_samples.enhancedLit() ? m_enhanced.glowMesh : world().glowMesh; }
	// A mesh queue's pipeline, with back faces culled or not (meshCulled:
	// the opaque and alpha-tested materials of the bundled and skinned
	// meshes keep the material settings' CullMode 3, D3DCULL_CCW).
	SDL_GPUGraphicsPipeline* meshPipeline(MeshQueue queue, bool culled) const
	{
		switch (queue) {
		case MeshQueue::Opaque:
			if (m_samples.enhancedLit()) {
				return culled ? m_enhanced.meshCulled : m_enhanced.mesh; // the enhanced set has no culled blended one
			}
			return culled ? world().culledMesh : world().mesh;
		case MeshQueue::Transparent:
			if (m_samples.enhancedLit()) {
				return m_enhanced.fadedMesh;
			}
			return culled ? world().culledFadedMesh : world().fadedMesh;
		case MeshQueue::Additive: break;
		}
		return world().additiveMesh;
	}
	// Alpha-blended, depth-tested but not written.
	SDL_GPUGraphicsPipeline* waterPipeline() const { return world().water; }
	// Water's blending plus a depth bias, for road decals.
	SDL_GPUGraphicsPipeline* roadPipeline() const { return m_samples.enhancedLit() ? m_enhanced.road : world().road; }
	SDL_GPUGraphicsPipeline* roadMeshPipeline() const { return m_samples.enhancedLit() ? m_enhanced.roadMesh : world().roadMesh; }
	// The same state for decals (decal.vert / decal.frag).
	SDL_GPUGraphicsPipeline* decalPipeline() const { return world().decal; }
	// Opaque, alpha-tested, Direct3D's front faces culled (Undergrowth.fx's
	// CullMode CW); undergrowth uniforms in the vertex stage.
	SDL_GPUGraphicsPipeline* undergrowthPipeline() const { return m_samples.enhancedLit() ? m_enhanced.undergrowth : world().undergrowth; }
	// Particles: depth-tested, not written; blended or added.
	SDL_GPUGraphicsPipeline* uiPipeline() const { return m_uiPipeline; }
	// The UI with gameswf's mask states (RendDX9.dll 0x10118920 /
	// 0x10118a10 / 0x10118aa0), the reference being the mask level:
	// submitting a mask (no colour; where the reference is GREATER than
	// the stencil it INCRements, elsewhere REPLACEs it), drawing inside one
	// (only where the stencil EQUALs the reference), and clearing the
	// stencil to the reference (no colour).
	enum class UiStencil { Off, Submit, Test, Clear };
	SDL_GPUGraphicsPipeline* uiPipeline(UiStencil mode) const
	{
		return mode == UiStencil::Submit ? m_uiSubmitPipeline
			: mode == UiStencil::Test    ? m_uiTestPipeline
			: mode == UiStencil::Clear   ? m_uiClearPipeline
										 : m_uiPipeline;
	}
	// The HUD with the blend factors of a HudBuilder.addNodeBlendEffect
	// (Meme values, translated to Direct3D/SDL by HudBlend.h, for colour and
	// alpha alike; 0 0 is uiPipeline()'s SRCALPHA / INVSRCALPHA), made the
	// first time a pair is asked for. Null when the pair can't be built.
	SDL_GPUGraphicsPipeline* uiBlendPipeline(int source, int destination);
	SDL_GPUGraphicsPipeline* particlePipeline(bool additive) const
	{
		return additive ? world().additiveParticle : world().particle;
	}
	// The shadow maps' casters (mesh.vert, shadowcaster.frag): depth only,
	// into shadowDepthFormat(), biased by the slope, two-sided.
	SDL_GPUGraphicsPipeline* shadowCasterPipeline() const { return m_shadowCasterPipeline; }
	// Cloaked meshes into the camouflage mask (camo.frag): depth-tested
	// against the world's depth, not written.
	SDL_GPUGraphicsPipeline* camoPipeline() const { return world().camo; }
	// The heat shimmer's particles (shimmer.frag: the scene copy displaced).
	SDL_GPUGraphicsPipeline* shimmerPipeline() const { return world().shimmer; }
	// The post-production (fullscreen.vert, post.frag) into a target with
	// the HUD's depth-stencil; the bloom's filters (bloom.frag) into colour
	// only.
	SDL_GPUGraphicsPipeline* postPipeline() const { return m_postPipeline; }
	SDL_GPUGraphicsPipeline* bloomPipeline() const { return m_bloomPipeline; }
	SDL_GPUTextureFormat shadowDepthFormat() const { return m_shadowDepthFormat; }
	// A comparison sampler for the shadow maps (lit where the reference is
	// at most the stored depth), filtered.
	SDL_GPUSampler* shadowSampler() const { return m_shadowSampler; }
	// A 1 x 1 shadow map cleared to the far plane (bound when there are no shadows).
	SDL_GPUTexture* emptyShadowMap() const { return m_emptyShadowMap; }
	// A sampled colour texture of the swapchain's format (post-production targets).
	SDL_GPUTexture* createColorTexture(uint32_t width, uint32_t height);
	// A sampled depth texture of shadowDepthFormat().
	SDL_GPUTexture* createShadowMap(uint32_t size, uint32_t height = 0); // square unless a height is given
	SDL_GPUSampler* repeatSampler() const { return m_repeatSampler; }
	SDL_GPUSampler* clampSampler() const { return m_clampSampler; }
	// The Flash menu's: base level only, bilinear (RendDX9.dll's SwiffMenu.fx/Font.fx states).
	SDL_GPUSampler* menuSampler(bool repeat) const { return repeat ? m_menuRepeatSampler : m_menuClampSampler; }
	SDL_GPUTexture* whiteTexture() const { return m_white; }
	SDL_GPUTexture* blackTexture() const { return m_black; }
	SDL_GPUTexture* whiteCubeTexture() const { return m_whiteCube; }
	SDL_GPUTexture* flatNormalTexture() const { return m_flatNormal; }
	SDL_GPUTexture* whiteVolumeTexture() const { return m_whiteVolume; }
	SDL_GPUTextureFormat colorFormat() const { return m_colorFormat; }
	// Depth with a stencil (the menus' masks): D32_FLOAT_S8_UINT, else
	// D24_UNORM_S8_UINT (SDL guarantees one of them).
	SDL_GPUTextureFormat depthFormat() const { return m_depthFormat; }

	// ---- the enhanced mode (Enhanced/LevelRendererEnhanced.cpp) ----------
	// Not retail. Each is null when it couldn't be made; its pass is off then.
	struct EnhancedPipelines {
		// The lit pipelines' variants (Shaders/Enhanced/*.patch: the GTAO on
		// the ambient, the cascaded shadows), as the retail ones' states.
		SDL_GPUGraphicsPipeline* mesh = nullptr;
		SDL_GPUGraphicsPipeline* meshCulled = nullptr;
		SDL_GPUGraphicsPipeline* fadedMesh = nullptr;
		SDL_GPUGraphicsPipeline* additiveMesh = nullptr;
		SDL_GPUGraphicsPipeline* glowMesh = nullptr;
		SDL_GPUGraphicsPipeline* terrain = nullptr;
		SDL_GPUGraphicsPipeline* undergrowth = nullptr;
		SDL_GPUGraphicsPipeline* road = nullptr;
		SDL_GPUGraphicsPipeline* roadMesh = nullptr;
		// The blended particles' (Enhanced/particle.*.patch): the cascades' shadow at the particle.
		SDL_GPUGraphicsPipeline* particle = nullptr;
		// enhanced.particleVertexShadows (Enhanced/particle_vs.*.patch): the same
		// with the shadow taken once a vertex and interpolated.
		SDL_GPUGraphicsPipeline* particleVertexShadows = nullptr;
		// The prepass's depth (mesh.vert / shadowcaster.frag, terrain.vert /
		// depth.frag) into shadowDepthFormat(); the cascades' terrain casters.
		SDL_GPUGraphicsPipeline* depth = nullptr;
		SDL_GPUGraphicsPipeline* depthCulled = nullptr; // back faces culled, as the world's (meshCulled)
		SDL_GPUGraphicsPipeline* terrainDepth = nullptr;
		SDL_GPUGraphicsPipeline* terrainCaster = nullptr;
		SDL_GPUGraphicsPipeline* shadowDepthCopy = nullptr;
		// The G-buffer (normalDepth + motion targets), the moving meshes'
		// motion (depth-tested against the prepass) and the first person's
		// (untested), the GTAO and its blur, TAA's resolve.
		SDL_GPUGraphicsPipeline* gbuffer = nullptr;
		SDL_GPUGraphicsPipeline* motion = nullptr;
		SDL_GPUGraphicsPipeline* motionCulled = nullptr;
		SDL_GPUGraphicsPipeline* motionOverlay = nullptr;
		SDL_GPUGraphicsPipeline* gtao = nullptr;
		SDL_GPUGraphicsPipeline* aoBlur = nullptr;
		SDL_GPUGraphicsPipeline* taa = nullptr;
	};
	static constexpr SDL_GPUTextureFormat kNormalDepthFormat = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
	static constexpr SDL_GPUTextureFormat kMotionFormat = SDL_GPU_TEXTUREFORMAT_R16G16_FLOAT;
	static constexpr SDL_GPUTextureFormat kAOFormat = SDL_GPU_TEXTUREFORMAT_R8_UNORM;
	const EnhancedPipelines& enhancedPipelines() const { return m_enhanced; }
	// The lit pipelines' accessors give the variants (when all were made).
	// Turning them on takes setWorldSamples (the frame's count); this only
	// turns them off, or keeps them on while the world is single-sampled.
	void setEnhancedLit(bool on) { m_samples.setEnhancedLit(on && enhancedLitAvailable()); }
	bool enhancedLit() const { return m_samples.enhancedLit(); }
	bool enhancedLitAvailable() const
	{
		const EnhancedPipelines& e = m_enhanced;
		return e.mesh && e.meshCulled && e.fadedMesh && e.additiveMesh && e.glowMesh && e.terrain && e.undergrowth && e.road && e.roadMesh;
	}
	// Nearest, clamped (the G-buffer's reads).
	SDL_GPUSampler* pointSampler() const { return m_pointSampler; }
	// A sampled render target of `format` (a colour or a depth format).
	SDL_GPUTexture* createRenderTexture(uint32_t width, uint32_t height, SDL_GPUTextureFormat format, bool depth = false);

	// Uploads are recorded into one copy pass and submitted by flushUploads().
	SDL_GPUBuffer* createBuffer(SDL_GPUBufferUsageFlags usage, const void* data, uint32_t size);
	// A buffer rewritten every frame (particles, decals, the HUD): kept with
	// its upload buffer and grown by half again when too small, the data
	// written through cycled maps and uploads (SDL keeps the copies the GPU
	// still reads). `buffer` is null at first; release it with
	// releaseDynamicBuffer.
	void uploadDynamic(SDL_GPUBuffer*& buffer, SDL_GPUBufferUsageFlags usage, const void* data, uint32_t size);
	void releaseDynamicBuffer(SDL_GPUBuffer*& buffer);
	// 32-bit indices drawing quads of four vertices (corners 0, 1, 2, 3
	// counter-clockwise) as the triangles 0 1 2 and 0 2 3, for at least
	// `quads` quads: the particle sprites, drawn indexed so each corner is
	// shaded once, not six vertices a sprite. Grown by doubling, never shrunk;
	// a new buffer's upload goes with the others (flushUploads). quadIndices(0)
	// is the buffer as it stands (null before the first call with quads).
	SDL_GPUBuffer* quadIndices(uint32_t quads);
	// A 2D texture, or with `cube` a cube map (null if the file is the other kind).
	SDL_GPUTexture* createTexture(const texture::DdsTexture& texture, bool cube = false);
	SDL_GPUTexture* createRgbaTexture(uint32_t width, uint32_t height, const void* pixels);
	void flushUploads();

	// A render target (color + depth) of the given size, recreated on resize.
	struct Target {
		SDL_GPUTexture* color = nullptr; // null when drawing to the swapchain
		SDL_GPUTexture* depth = nullptr;
		uint32_t width = 0;
		uint32_t height = 0;
	};
	void ensureDepth(Target& target, uint32_t width, uint32_t height);
	Target createOffscreenTarget(uint32_t width, uint32_t height);
	void releaseTarget(Target& target);

	// Copies an offscreen target's color to RGBA8 pixels (waits for the GPU).
	bool readPixels(const Target& target, std::vector<uint8_t>& rgba);

private:
	GpuContext() = default;
	// The pipelines at `samples`: all of them single-sampled, only the
	// world's otherwise.
	bool createPipelines(std::string& error, uint32_t samples, WorldPipelines& world);
	void releaseWorldPipelines(WorldPipelines& world);
	const WorldPipelines& world() const { return m_samples.multisampled() ? m_multisampled : m_singleSampled; }
	SDL_GPUCopyPass* copyPass();
	EnhancedPipelines m_enhanced;
	SDL_GPUSampler* m_pointSampler = nullptr;

	SDL_GPUDevice* m_device = nullptr;
	SDL_Window* m_window = nullptr;
	SDL_GPUTextureFormat m_colorFormat = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
	WorldPipelines m_singleSampled;
	WorldPipelines m_multisampled; // at m_multisampledCount
	uint32_t m_multisampledCount = 1;
	const char* m_presentMode = "vsync";
	WorldSamples m_samples; // the world's count, and whether the enhanced variants draw
	SDL_GPUGraphicsPipeline* m_uiPipeline = nullptr;
	SDL_GPUGraphicsPipeline* m_uiSubmitPipeline = nullptr;
	SDL_GPUGraphicsPipeline* m_uiTestPipeline = nullptr;
	SDL_GPUGraphicsPipeline* m_uiClearPipeline = nullptr;
	std::map<int, SDL_GPUGraphicsPipeline*> m_uiBlendPipelines; // by source * 16 + destination
	SDL_GPUGraphicsPipeline* m_shadowCasterPipeline = nullptr;
	SDL_GPUGraphicsPipeline* m_postPipeline = nullptr;
	SDL_GPUGraphicsPipeline* m_bloomPipeline = nullptr;
	SDL_GPUTextureFormat m_shadowDepthFormat = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
	SDL_GPUSampler* m_shadowSampler = nullptr;
	SDL_GPUTexture* m_emptyShadowMap = nullptr;
	SDL_GPUBuffer* m_quadIndices = nullptr;
	uint32_t m_quadIndexQuads = 0;
	SDL_GPUTextureFormat m_depthFormat = SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT;
	SDL_GPUSampler* m_repeatSampler = nullptr;
	SDL_GPUSampler* m_clampSampler = nullptr;
	SDL_GPUSampler* m_menuClampSampler = nullptr;
	SDL_GPUSampler* m_menuRepeatSampler = nullptr;
	SDL_GPUTexture* m_white = nullptr;
	SDL_GPUTexture* m_black = nullptr;
	SDL_GPUTexture* m_whiteCube = nullptr;
	SDL_GPUTexture* m_flatNormal = nullptr;
	SDL_GPUTexture* m_whiteVolume = nullptr;
	SDL_GPUCommandBuffer* m_uploadCommands = nullptr;
	SDL_GPUCopyPass* m_uploadPass = nullptr;
	std::vector<SDL_GPUTransferBuffer*> m_pendingTransfers;
	struct DynamicBuffer {
		uint32_t capacity = 0;
		SDL_GPUTransferBuffer* transfer = nullptr;
	};
	std::map<SDL_GPUBuffer*, DynamicBuffer> m_dynamicBuffers;
};

} // namespace dice::hfe::render
