// The enhanced mode's ray-traced AO on the GPU (enhanced.rtao; not retail):
// the scene's BVH in storage buffers and the compute passes over it
// (Shaders/Enhanced/rtao.comp, and with BMA bma_sample.comp and
// bma_map.comp first). SDL GPU has no ray-tracing API, so this is software
// traversal in compute, on Vulkan, Metal and D3D12 alike. Nothing here is
// made until the enhanced mode asks for RTAO.
#pragma once

#include "Render/Enhanced/RayTracing/RtAo.h"
#include "Render/Enhanced/RayTracing/RtBma.h"
#include "Render/Enhanced/RayTracing/RtScene.h"

#include <SDL3/SDL_gpu.h>

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace dice::hfe::render::rt {

// rtao.comp's RtAo block (std140), shared by the three tracing shaders.
struct RtAoUniforms {
	float right[4];       // w: the radius
	float up[4];          // w: the depth from which a pixel is sky
	float forward[4];     // w: BMA's threshold
	float eye[4];         // w: the TLAS's node count, as a float's bits
	float projection[4];  // xy: 1 / the projection's scales, zw: the jitter (clip space)
	uint32_t size[4];     // xy: the target, z: rays per pixel, w: the frame
	uint32_t bma[4];      // x: 0 off, 1 exact, 2 approximate; y: the tile; z: tiles across; w: 1 to sample with camera rays
	float terrain[4];     // the heightfield (RtGpu::dispatch fills it): x, z of its first sample, its cells' size
	float terrainSize[4]; // its samples across and down (0: none), its lowest and highest height
	uint32_t moving[4];   // the moving objects (RtGpu::dispatch fills it): their count (0: none), TLAS root, first instance
};
static_assert(sizeof(RtAoUniforms) == 160, "rtao.comp's RtAo block");

RtAoUniforms rtaoUniforms(const View& view, const AoSettings& settings, const BmaSettings* bma, uint32_t tlasNodes,
	float jitterX = 0, float jitterY = 0);

// rt_denoise.glsl's RtDenoise block (std140): rtao_temporal.comp's and rtao_atrous.comp's.
struct RtDenoiseUniforms {
	float right[4], up[4], forward[4], eye[4]; // up.w: the depth from which a pixel is sky
	float projection[4];                       // xy: 1 / the projection's scales, zw: the jitter
	float prevRight[4], prevUp[4], prevForward[4], prevEye[4];
	float prevProjection[4];                   // xy: the projection's scales, zw: the jitter
	uint32_t size[4];                          // xy: the target; z: the history's frames at most (0: start over); w: the a-trous step
	float edges[4];                            // x: the history's depth tolerance; y: a-trous's (shares of the depth); z: its normal power; w: flags, 1 the adaptive history, 2 the local one
	float motion[4];                           // the motion vectors' jitters in the full grid's uv: xy this frame's, zw last frame's
	uint32_t motionGrid[4];                    // xy: the full target; z: its pixels per texel (1, 2 at half size); w: 1 with the motion vectors
};
static_assert(sizeof(RtDenoiseUniforms) == 224, "rt_denoise.glsl's RtDenoise block");

// The frames the temporal accumulation averages at most (then exponentially, 1/32 a frame).
constexpr uint32_t kRtaoHistoryFrames = 32;

// A camera that jumps this far in a frame, or turns this far (the cosine of
// the angle between its forward vectors), has cut: with the adaptive history
// the history starts over instead of reprojecting.
constexpr float kRtaoCutDistance = 10.0f; // metres
constexpr float kRtaoCutTurn = 0.5f;      // 60 degrees

// This frame's view and the previous one's (null: none, the history starts
// over). `adaptive` (enhanced.rtaoHistory 1): rtao_temporal.comp's adaptive
// history, and a cut (kRtaoCutDistance, kRtaoCutTurn) starts it over.
RtDenoiseUniforms rtDenoiseUniforms(const View& view, float jitterX, float jitterY, const View* previous,
	float previousJitterX, float previousJitterY, bool adaptive = false);
// The local history (enhanced.rtaoGhost 1): rtao_temporal.comp holds the
// history to this frame's rays around each pixel, and believes it for few
// frames where it lay outside them (a moving occluder's ghost), there alone.
void rtaoLocalHistory(RtDenoiseUniforms& u, bool on = true);
// Whether the camera cut between `previous` and `view`.
bool rtaoCameraCut(const View& previous, const View& view);
// The motion vectors (enhanced.rtaoMotion 1): the temporal pass finds last
// frame's texel by the prepass's motion (uv now less uv last frame, both
// unjittered: gbuffer.frag and motion.vert) instead of by the camera alone.
// The full target's size, `scale` its pixels per texel of the grid the
// denoiser runs on (1, or 2 at half size), and the full grid's jitters (NDC,
// not halfGrid's); dispatch's `motion` is the full-size motion target.
void rtaoMotionVectors(RtDenoiseUniforms& u, uint32_t fullWidth, uint32_t fullHeight, uint32_t scale, float jitterX,
	float jitterY, float previousJitterX, float previousJitterY);

// What a dispatch actually ran. BMA and the denoiser fall back to plain
// RTAO when their pipelines or buffers can't be made: right for the game,
// wrong for a benchmark, which checks this and drops a run that didn't do
// what it was named for.
struct RtExecuted {
	bool traced = false;   // rtao.comp ran
	bool bma = false;      // with BMA's map (its two passes ran)
	bool denoised = false; // the temporal and both a-trous passes ran
	bool motion = false;   // its history reprojected by the motion vectors
};

// One skinned instance's BLAS for RtGpu::deform to write (enhanced.rtaoSkinned):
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

// enhanced.rtaoCull: the G-buffer the trace will read, already drawn when
// deform's pass runs, and `step`, the texels it reads (2 at half size).
struct DeformCull {
	SDL_GPUTexture* normalDepth = nullptr;
	SDL_GPUSampler* sampler = nullptr;
	uint32_t step = 1;
};

// What RtGpu::deform did.
// What RtGpu::deform runs. The game runs all of it in one dispatch; rtbench
// times the stages apart (the skinning, then the refit, over what the last
// full run left), each in a submit of its own.
enum DeformStage : uint32_t {
	kDeformUpload = 1, // the palettes and the jobs copied
	kDeformSkin = 2,   // the leaves: corners skinned, triangles and leaf boxes written
	kDeformRefit = 4,  // the interior boxes, a level at a time
	kDeformAll = 7,
};

struct DeformGpuStats {
	uint32_t jobs = 0;           // BLASes written
	uint32_t frameBytes = 0;     // copied this frame: the palettes and the jobs
	uint32_t topologyBytes = 0;  // copied this frame for new topologies (once per model)
	uint64_t poolBytes = 0;      // what the topologies take on the GPU
};

class RtGpu {
public:
	explicit RtGpu(SDL_GPUDevice* device);
	~RtGpu();
	RtGpu(const RtGpu&) = delete;
	RtGpu& operator=(const RtGpu&) = delete;

	// rtao.comp's pipeline was made (false: the backend took none of the
	// formats, or failed). BMA's and the denoiser's are made when first
	// asked for; without them RTAO runs plain and undenoised.
	bool ready() const { return m_rtao != nullptr; }
	const std::string& error() const { return m_error; }

	// The scene's BVH and terrain into storage buffers (replacing any),
	// submitted at once. False when the GPU took none of it (no memory for a
	// buffer or the transfer, no command buffer): then there is no scene,
	// hasScene() is false and the renderer draws GTAO.
	// The denoiser's history is kept: a scene rebuilt (objects come, go or
	// move) changes some pixels' AO, which the history follows as it does
	// any change.
	bool upload(const Scene& scene);
	// The moving objects' room (DynamicTlas::update's) recorded into
	// `commands` as a copy, before this frame's dispatch: the room's nodes
	// and instances in use, and the deformable BLASes' nodes and triangles
	// written this frame (Scene::placeDeformable), nothing else. False when it couldn't be (the
	// moving objects are then left out of this dispatch). `bytes`: what it
	// copied.
	bool updateDynamic(SDL_GPUCommandBuffer* commands, const Scene& scene, uint32_t* bytes = nullptr);
	// The skinned instances' BLASes written into the deformable room
	// (rt_skin.comp, a workgroup each; the tree is the topology's, the boxes
	// and triangles this palette's), recorded into `commands` before this
	// frame's dispatch. A topology seen for the first time joins the pools
	// (submitted on its own, once). False when nothing was written: no
	// pipeline, no room, or a job out of it; those instances then hold last
	// frame's BLAS, so leave them out of the TLAS. With `cull`, a job none
	// of whose texels holds a reachable surface is not skinned (rt_skin.comp).
	// `stages` other than kDeformAll is rtbench's profile: without
	// kDeformUpload the palettes and jobs are the last call's (the same jobs),
	// and one compute stage alone takes the other's from the last full run;
	// no cull then.
	bool deform(SDL_GPUCommandBuffer* commands, const std::vector<DeformJob>& jobs, const std::vector<Mat4>& palette,
		DeformGpuStats* stats = nullptr, const DeformCull* cull = nullptr, uint32_t stages = kDeformAll);
	// The topologies' pools and the per-frame buffers released (enhanced.rtaoSkinned off).
	void releaseDeform();
	bool hasScene() const { return m_tlasNodes > 0 || m_terrain.width > 0 || m_dynamicCapacity > 0; }
	uint32_t tlasNodes() const { return m_tlasNodes; }
	// What the scene, BMA's buffers and the denoiser's targets take on the GPU.
	uint64_t bytes() const { return m_sceneBytes + m_bmaBytes + m_denoiseBytes + m_deformBytes; }
	uint64_t bmaBytes() const { return m_bmaBytes; }
	uint64_t sceneBytes() const { return m_sceneBytes; }

	// An AO target the compute passes write and aoblur.frag samples.
	SDL_GPUTexture* createAoTarget(uint32_t width, uint32_t height) const;

	// Records the passes into `commands`: BMA's two (when uniforms.bma[0];
	// its buffers are released while it is off), RTAO's, and with `denoise`
	// the temporal accumulation and two a-trous passes; reads `normalDepth`
	// (point sampled), writes `out`. False when nothing was recorded (no
	// scene, or no compute pass): `out` is not written, so draw GTAO. With
	// `motion` (and rtaoMotionVectors on `denoise`) the history is
	// reprojected by it; without, by the camera.
	bool dispatch(SDL_GPUCommandBuffer* commands, SDL_GPUTexture* normalDepth, SDL_GPUSampler* pointSampler,
		SDL_GPUTexture* out, const RtAoUniforms& uniforms, const RtDenoiseUniforms* denoise = nullptr,
		SDL_GPUTexture* motion = nullptr);
	// The history is dropped: the next denoised dispatch starts over.
	void resetHistory() { m_historyValid = false; }
	// What the last dispatch recorded.
	const RtExecuted& executed() const { return m_executed; }

private:
	struct Part {
		SDL_GPUBuffer** buffer;
		const void* data;
		uint32_t size;
		SDL_GPUBufferUsageFlags usage = SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_READ;
	};
	void release(SDL_GPUBuffer*& buffer);
	void release(SDL_GPUTexture*& texture);
	SDL_GPUBuffer* makeBuffer(SDL_GPUBufferUsageFlags usage, uint32_t size);
	bool uploadParts(const Part* parts, size_t count);
	bool ensureBma(uint32_t tiles);
	void releaseBma();
	bool ensureDenoise(uint32_t width, uint32_t height);
	void releaseDenoise();
	bool addTopologies(const std::vector<DeformJob>& jobs, uint32_t& bytes);
	bool ensureSkinFrame(uint32_t paletteBytes, uint32_t jobBytes);

	SDL_GPUDevice* m_device;
	std::string m_error;
	SDL_GPUComputePipeline* m_rtao = nullptr;
	SDL_GPUComputePipeline* m_sample = nullptr;
	SDL_GPUComputePipeline* m_map = nullptr;
	SDL_GPUComputePipeline* m_temporal = nullptr;
	SDL_GPUComputePipeline* m_atrous = nullptr;
	bool m_bmaTried = false, m_denoiseTried = false;
	SDL_GPUBuffer* m_nodes = nullptr;
	SDL_GPUBuffer* m_triangles = nullptr;
	SDL_GPUBuffer* m_instances = nullptr;
	SDL_GPUBuffer* m_heights = nullptr;
	SDL_GPUBuffer* m_noise = nullptr;
	SDL_GPUBuffer* m_empty = nullptr; // bound for whatever is missing (BMA's mapping off, no terrain)
	SDL_GPUBuffer* m_paths = nullptr;
	SDL_GPUBuffer* m_mapping = nullptr;
	SDL_GPUTexture* m_raw = nullptr;       // rtao.comp's, then the first a-trous pass's
	SDL_GPUTexture* m_history[2] {};       // the temporal accumulation's, ping-ponged
	uint32_t m_denoiseSize[2] {};
	unsigned m_historyIndex = 0;           // the one written next
	bool m_historyValid = false;
	Heightfield m_terrain;                 // its parameters only (the heights are on the GPU)
	uint32_t m_tiles = 0;
	uint32_t m_tlasNodes = 0;
	// The moving objects' room (Scene::dynamic*), its transfer buffer and what's placed now.
	uint32_t m_dynamicNodes = 0, m_dynamicInstances = 0, m_dynamicCapacity = 0, m_dynamicCount = 0;
	uint32_t m_deformNodes = 0, m_deformTriangles = 0, m_deformCapacity = 0; // the deformable room (Scene::deform*)
	SDL_GPUTransferBuffer* m_dynamicTransfer = nullptr;
	uint32_t m_dynamicTransferBytes = 0; // the TLAS room's; more only once the CPU writes the deformable room
	uint64_t m_sceneBytes = 0, m_bmaBytes = 0, m_denoiseBytes = 0, m_deformBytes = 0;
	RtExecuted m_executed;
	// The deformable BLASes (deform): rt_skin.comp, the topologies' pools (a
	// CPU copy each, uploaded whole when a model joins: rare, and never per
	// frame) and where each model is in them; the per-frame palette and jobs.
	struct TopologyPlace {
		std::shared_ptr<const DeformTopology> topology; // kept alive, so its address isn't reused
		uint32_t nodes, slots, vertices, levels;
	};
	SDL_GPUComputePipeline* m_skin = nullptr;
	bool m_skinTried = false;
	std::map<const DeformTopology*, TopologyPlace> m_topologies;
	std::vector<BvhNode> m_poolNodes;
	std::vector<uint32_t> m_poolCorners, m_poolVertices, m_poolLevels; // uvec4s, SkinVertex's 8 words, uints
	SDL_GPUBuffer* m_topologyNodes = nullptr;
	SDL_GPUBuffer* m_corners = nullptr;
	SDL_GPUBuffer* m_skinVertices = nullptr;
	SDL_GPUBuffer* m_levels = nullptr;
	SDL_GPUBuffer* m_skinPalette = nullptr;
	SDL_GPUBuffer* m_skinJobs = nullptr;
	SDL_GPUTransferBuffer* m_skinTransfer = nullptr;
	SDL_GPUTexture* m_skinNoDepth = nullptr;  // bound in normalDepth's place without enhanced.rtaoCull
	SDL_GPUSampler* m_skinSampler = nullptr;
	uint32_t m_skinPaletteBytes = 0, m_skinJobBytes = 0;
};

// Half resolution (enhanced.rtaoResolutionScale 0.5): (width + 1) / 2 by
// (height + 1) / 2 texels, texel (x, y) at full pixel (2x, 2y)'s centre.
// Its view and jitter, for rtaoUniforms and rtDenoiseUniforms: the scales
// and jitter shift so the half grid's texel centres land on those pixels.
// (Turning the texel through each 2 x 2 block frame by frame was tried:
// the half-resolution history smears it, and SSIM fell.)
struct HalfGrid {
	View view;
	float jitterX = 0, jitterY = 0;
};
HalfGrid halfGrid(const View& full, float jitterX, float jitterY);

// rt_upsample.glsl's RtHalfRes block (std140).
struct RtHalfResUniforms {
	uint32_t size[4];    // xy: the full target, zw: the half one
	float projection[4]; // the full grid's: 1 / the scales, the jitter
	float edges[4];      // x: the plane tolerance (share of the depth), y: the normal power, z: the sky's depth
};
static_assert(sizeof(RtHalfResUniforms) == 48, "rt_upsample.glsl's RtHalfRes block");

// The half-resolution path's two passes and its textures: the G-buffer
// down (rtao_downsample.comp: texel (2x, 2y), not an average), and an AO
// at that size back up to the full target (rtao_upsample.comp: bilinear,
// weighted by plane distance and normal). RTAO, its denoiser or GTAO run
// in between on normalDepth() as on any G-buffer; record all three in one
// command buffer. Nothing is made until ensure().
class RtHalfRes {
public:
	explicit RtHalfRes(SDL_GPUDevice* device);
	~RtHalfRes();
	RtHalfRes(const RtHalfRes&) = delete;
	RtHalfRes& operator=(const RtHalfRes&) = delete;

	bool ready() const { return m_down && m_up; }
	const std::string& error() const { return m_error; }
	// The half textures for a full target of width x height (remade when
	// it changes); false when the GPU took none.
	bool ensure(uint32_t width, uint32_t height);
	uint32_t width() const { return m_size[2]; }
	uint32_t height() const { return m_size[3]; }
	SDL_GPUTexture* normalDepth() const { return m_normalDepth; }
	SDL_GPUTexture* ao() const { return m_ao; } // an R32F AO target at the half size
	uint64_t bytes() const { return m_bytes; }

	// The full G-buffer into normalDepth(); false when nothing was recorded.
	bool downsample(SDL_GPUCommandBuffer* commands, SDL_GPUTexture* fullNormalDepth, SDL_GPUSampler* pointSampler);
	// GTAO's 4 x 4 blur on the half grid (rtao_halfblur.comp), `halfAo`
	// into ao(): rtbench's half-resolution GTAO, blurred before the upsample.
	bool blur(SDL_GPUCommandBuffer* commands, SDL_GPUSampler* pointSampler, SDL_GPUTexture* halfAo);
	// `halfAo` (half size, .x) up into `out` (full size), against the full
	// G-buffer as `full` (its view, unshifted jitter) sees it.
	bool upsample(SDL_GPUCommandBuffer* commands, SDL_GPUTexture* fullNormalDepth, SDL_GPUSampler* pointSampler,
		SDL_GPUTexture* halfAo, SDL_GPUTexture* out, const View& full, float jitterX, float jitterY);

private:
	void release();
	RtHalfResUniforms uniforms(float farPlane, float invX, float invY, float jitterX, float jitterY) const;

	SDL_GPUDevice* m_device;
	std::string m_error;
	SDL_GPUComputePipeline* m_down = nullptr;
	SDL_GPUComputePipeline* m_up = nullptr;
	SDL_GPUComputePipeline* m_blur = nullptr; // made on first use
	bool m_blurTried = false;
	SDL_GPUTexture* m_normalDepth = nullptr;
	SDL_GPUTexture* m_ao = nullptr;
	uint32_t m_size[4] {}; // the full size, then the half
	uint64_t m_bytes = 0;
};

// For rtbench and the tests: the game's GTAO pass as LevelRenderer draws it
// (fullscreen.vert and gtao.frag into an R8 target, kAORadius 1.5 m), to
// time against RTAO on the same G-buffer. The 4x4 blur after it is the
// same for both and left out.
class GtaoGpu {
public:
	explicit GtaoGpu(SDL_GPUDevice* device);
	~GtaoGpu();
	GtaoGpu(const GtaoGpu&) = delete;
	GtaoGpu& operator=(const GtaoGpu&) = delete;

	bool ready() const { return m_pipeline != nullptr; }
	const std::string& error() const { return m_error; }
	// An R8 colour target the pass draws into (null when the GPU took none).
	SDL_GPUTexture* createTarget(uint32_t width, uint32_t height) const;
	// Records the pass into `commands`; false when nothing was recorded.
	bool record(SDL_GPUCommandBuffer* commands, SDL_GPUTexture* normalDepth, SDL_GPUSampler* pointSampler,
		SDL_GPUTexture* target, const View& view, unsigned frame) const;

private:
	SDL_GPUDevice* m_device;
	SDL_GPUGraphicsPipeline* m_pipeline = nullptr;
	std::string m_error;
};

// For the tests and rtbench --gpu: a G-buffer as an RGBA32F texture (null
// when the GPU took none), an R32F texture read back (waits for the GPU;
// empty when it couldn't), and a submit timed by its fence (SDL GPU has no
// timestamp queries: wall time, so the whole submission; -1 on failure).
SDL_GPUTexture* uploadGBuffer(SDL_GPUDevice* device, const GBuffer& g);
std::vector<float> downloadR32(SDL_GPUDevice* device, SDL_GPUTexture* texture, uint32_t width, uint32_t height);
// The same for an R8 target, as 0..1.
std::vector<float> downloadR8(SDL_GPUDevice* device, SDL_GPUTexture* texture, uint32_t width, uint32_t height);
double submitAndWaitMs(SDL_GPUDevice* device, SDL_GPUCommandBuffer* commands);

} // namespace dice::hfe::render::rt
