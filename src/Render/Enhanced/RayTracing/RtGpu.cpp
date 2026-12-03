#include "Render/Enhanced/RayTracing/RtGpu.h"

#include "EmbeddedShaders.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <vector>

#include <SDL3/SDL_timer.h>

namespace dice::hfe::render::rt {

namespace {

constexpr uint32_t kPathStride = 25; // RT_MAX_PATH + 1 uvec2 per tile (bma_sample.comp)

struct Counts {
	uint32_t samplers, readonlyBuffers, readwriteTextures, readwriteBuffers;
};

SDL_GPUComputePipeline* computePipeline(SDL_GPUDevice* device, const unsigned char* spirv, size_t spirvSize,
	const unsigned char* msl, size_t mslSize, const Counts& counts, uint32_t threadsX = 8, uint32_t threadsY = 8)
{
	SDL_GPUComputePipelineCreateInfo info {};
	const SDL_GPUShaderFormat formats = SDL_GetGPUShaderFormats(device);
	if (formats & SDL_GPU_SHADERFORMAT_SPIRV) {
		info.format = SDL_GPU_SHADERFORMAT_SPIRV;
		info.code = spirv;
		info.code_size = spirvSize;
		info.entrypoint = "main";
	} else if (formats & SDL_GPU_SHADERFORMAT_MSL) {
		info.format = SDL_GPU_SHADERFORMAT_MSL;
		info.code = msl;
		info.code_size = mslSize;
		info.entrypoint = "main0";
	} else {
		return nullptr;
	}
	info.num_samplers = counts.samplers;
	info.num_readonly_storage_buffers = counts.readonlyBuffers;
	info.num_readwrite_storage_textures = counts.readwriteTextures;
	info.num_readwrite_storage_buffers = counts.readwriteBuffers;
	info.num_uniform_buffers = 1;
	info.threadcount_x = threadsX;
	info.threadcount_y = threadsY;
	info.threadcount_z = 1;
	return SDL_CreateGPUComputePipeline(device, &info);
}

void copy4(float out[4], const Vec3f& v, float w)
{
	out[0] = v.x;
	out[1] = v.y;
	out[2] = v.z;
	out[3] = w;
}

} // namespace

RtAoUniforms rtaoUniforms(const View& view, const AoSettings& settings, const BmaSettings* bma, uint32_t tlasNodes,
	float jitterX, float jitterY)
{
	RtAoUniforms u {};
	copy4(u.right, view.right, settings.radius);
	copy4(u.up, view.up, view.farPlane * 0.98f);
	copy4(u.forward, view.forward, bma ? bma->threshold : 1.0f);
	float bits;
	std::memcpy(&bits, &tlasNodes, sizeof bits);
	copy4(u.eye, view.eye, bits);
	u.projection[0] = 1.0f / view.xScale;
	u.projection[1] = 1.0f / view.yScale;
	u.projection[2] = jitterX;
	u.projection[3] = jitterY;
	u.size[0] = view.width;
	u.size[1] = view.height;
	u.size[2] = static_cast<uint32_t>(std::max(settings.rays, 1));
	u.size[3] = settings.frame;
	if (bma) {
		const uint32_t tile = static_cast<uint32_t>(std::max(bma->tile, 1));
		u.bma[0] = bma->approximate ? 2 : 1;
		u.bma[1] = tile;
		u.bma[2] = (view.width + tile - 1) / tile;
		u.bma[3] = bma->sample == BmaSettings::Sample::CameraRay ? 1 : 0;
	}
	return u;
}

bool rtaoCameraCut(const View& previous, const View& view)
{
	const Vec3f moved = view.eye - previous.eye;
	return dot(moved, moved) > kRtaoCutDistance * kRtaoCutDistance || dot(view.forward, previous.forward) < kRtaoCutTurn;
}

RtDenoiseUniforms rtDenoiseUniforms(const View& view, float jitterX, float jitterY, const View* previous,
	float previousJitterX, float previousJitterY, bool adaptive)
{
	RtDenoiseUniforms u {};
	copy4(u.right, view.right, 0);
	copy4(u.up, view.up, view.farPlane * 0.98f);
	copy4(u.forward, view.forward, 0);
	copy4(u.eye, view.eye, 0);
	u.projection[0] = 1.0f / view.xScale;
	u.projection[1] = 1.0f / view.yScale;
	u.projection[2] = jitterX;
	u.projection[3] = jitterY;
	u.size[0] = view.width;
	u.size[1] = view.height;
	u.size[3] = 1;
	if (previous && !(adaptive && rtaoCameraCut(*previous, view))) {
		copy4(u.prevRight, previous->right, 0);
		copy4(u.prevUp, previous->up, 0);
		copy4(u.prevForward, previous->forward, 0);
		copy4(u.prevEye, previous->eye, 0);
		u.prevProjection[0] = previous->xScale;
		u.prevProjection[1] = previous->yScale;
		u.prevProjection[2] = previousJitterX;
		u.prevProjection[3] = previousJitterY;
		u.size[2] = kRtaoHistoryFrames;
	}
	// The history's texels count within 5% of the depth; a-trous's taps
	// within about 1% of it off this pixel's plane, and normals within
	// about 15 degrees (cos^32).
	u.edges[0] = 0.05f;
	u.edges[1] = 0.01f;
	u.edges[2] = 32.0f;
	u.edges[3] = adaptive ? 1.0f : 0.0f;
	return u;
}

void rtaoLocalHistory(RtDenoiseUniforms& u, bool on)
{
	const uint32_t flags = (u.edges[3] > 0.5f ? 1u : 0u) | (on ? 2u : 0u);
	u.edges[3] = static_cast<float>(flags);
}

void rtaoMotionVectors(RtDenoiseUniforms& u, uint32_t fullWidth, uint32_t fullHeight, uint32_t scale, float jitterX,
	float jitterY, float previousJitterX, float previousJitterY)
{
	// NDC to uv: x halved, y halved and flipped.
	u.motion[0] = jitterX * 0.5f;
	u.motion[1] = -jitterY * 0.5f;
	u.motion[2] = previousJitterX * 0.5f;
	u.motion[3] = -previousJitterY * 0.5f;
	u.motionGrid[0] = fullWidth;
	u.motionGrid[1] = fullHeight;
	u.motionGrid[2] = std::max<uint32_t>(scale, 1);
	u.motionGrid[3] = 1;
}

RtGpu::RtGpu(SDL_GPUDevice* device)
	: m_device(device)
{
	m_rtao = computePipeline(device, k_rtao_comp_spv, k_rtao_comp_spv_size, k_rtao_comp_msl, k_rtao_comp_msl_size, {1, 6, 1, 0});
	if (!m_rtao) {
		m_error = std::string("SDL_CreateGPUComputePipeline (rtao.comp): ") + SDL_GetError();
		return;
	}
	m_empty = makeBuffer(SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_READ, 16);
	// The blue noise, one uint per texel (rt_ao.glsl rtaoSample).
	std::vector<uint32_t> noise(kBlueNoise, kBlueNoise + kBlueNoiseSize * kBlueNoiseSize);
	const Part part {&m_noise, noise.data(), static_cast<uint32_t>(noise.size() * sizeof(uint32_t))};
	if (!m_empty || !uploadParts(&part, 1)) {
		m_error = "the blue noise: " + m_error;
		SDL_ReleaseGPUComputePipeline(m_device, m_rtao);
		m_rtao = nullptr;
	}
}

RtGpu::~RtGpu()
{
	for (SDL_GPUBuffer** b : {&m_nodes, &m_triangles, &m_instances, &m_heights, &m_noise, &m_empty}) {
		release(*b);
	}
	releaseBma();
	releaseDenoise();
	releaseDeform();
	if (m_dynamicTransfer) {
		SDL_ReleaseGPUTransferBuffer(m_device, m_dynamicTransfer);
	}
	for (SDL_GPUComputePipeline* p : {m_rtao, m_sample, m_map, m_temporal, m_atrous, m_skin}) {
		if (p) {
			SDL_ReleaseGPUComputePipeline(m_device, p);
		}
	}
}

void RtGpu::release(SDL_GPUBuffer*& buffer)
{
	if (buffer) {
		SDL_ReleaseGPUBuffer(m_device, buffer);
		buffer = nullptr;
	}
}

void RtGpu::release(SDL_GPUTexture*& texture)
{
	if (texture) {
		SDL_ReleaseGPUTexture(m_device, texture);
		texture = nullptr;
	}
}

SDL_GPUBuffer* RtGpu::makeBuffer(SDL_GPUBufferUsageFlags usage, uint32_t size)
{
	SDL_GPUBufferCreateInfo info {};
	info.usage = usage;
	info.size = std::max<uint32_t>(size, 16);
	return SDL_CreateGPUBuffer(m_device, &info);
}

bool RtGpu::uploadParts(const Part* parts, size_t count)
{
	uint64_t total = 0;
	for (size_t i = 0; i < count; ++i) {
		total += parts[i].size;
	}
	if (total == 0 || total > 0xffffffffu) {
		m_error = total ? "over 4 GB" : "nothing to upload";
		return false;
	}
	// Every buffer first: a failure leaves none of them.
	bool ok = true;
	for (size_t i = 0; i < count && ok; ++i) {
		*parts[i].buffer = makeBuffer(parts[i].usage, parts[i].size);
		ok = *parts[i].buffer != nullptr;
	}
	SDL_GPUTransferBufferCreateInfo transferInfo {};
	transferInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
	transferInfo.size = static_cast<uint32_t>(total);
	SDL_GPUTransferBuffer* transfer = ok ? SDL_CreateGPUTransferBuffer(m_device, &transferInfo) : nullptr;
	auto* mapped = transfer ? static_cast<uint8_t*>(SDL_MapGPUTransferBuffer(m_device, transfer, false)) : nullptr;
	SDL_GPUCommandBuffer* commands = nullptr;
	if (mapped) {
		uint32_t offset = 0;
		for (size_t i = 0; i < count; ++i) {
			std::memcpy(mapped + offset, parts[i].data, parts[i].size);
			offset += parts[i].size;
		}
		SDL_UnmapGPUTransferBuffer(m_device, transfer);
		commands = SDL_AcquireGPUCommandBuffer(m_device);
	}
	SDL_GPUCopyPass* pass = commands ? SDL_BeginGPUCopyPass(commands) : nullptr;
	if (pass) {
		uint32_t offset = 0;
		for (size_t i = 0; i < count; ++i) {
			SDL_GPUTransferBufferLocation source {transfer, offset};
			SDL_GPUBufferRegion destination {*parts[i].buffer, 0, parts[i].size};
			SDL_UploadToGPUBuffer(pass, &source, &destination, false);
			offset += parts[i].size;
		}
		SDL_EndGPUCopyPass(pass);
	}
	const bool submitted = pass && SDL_SubmitGPUCommandBuffer(commands);
	if (commands && !pass) {
		SDL_CancelGPUCommandBuffer(commands);
	}
	if (!submitted) {
		m_error = std::string(!ok ? "SDL_CreateGPUBuffer: " : !transfer ? "SDL_CreateGPUTransferBuffer: " :
				!mapped ? "SDL_MapGPUTransferBuffer: " : !commands ? "SDL_AcquireGPUCommandBuffer: " : "the copy: ") +
			SDL_GetError();
		for (size_t i = 0; i < count; ++i) {
			release(*parts[i].buffer);
		}
	}
	if (transfer) {
		SDL_ReleaseGPUTransferBuffer(m_device, transfer);
	}
	return submitted;
}

bool RtGpu::upload(const Scene& scene)
{
	release(m_nodes);
	release(m_triangles);
	release(m_instances);
	release(m_heights);
	m_tlasNodes = 0;
	m_terrain = Heightfield {};
	m_sceneBytes = 0;
	m_dynamicNodes = m_dynamicInstances = m_dynamicCapacity = m_dynamicCount = 0;
	m_deformNodes = m_deformTriangles = m_deformCapacity = 0;
	if (m_dynamicTransfer) {
		SDL_ReleaseGPUTransferBuffer(m_device, m_dynamicTransfer);
		m_dynamicTransfer = nullptr;
		m_dynamicTransferBytes = 0;
	}
	if (scene.empty() || !m_rtao) {
		return !!m_rtao;
	}
	std::vector<Part> parts;
	// The BVH (with the moving objects' room, if any; a scene of moving
	// objects alone has no static TLAS, but their BLASes and room).
	if (scene.trianglesBase != 0) {
		m_error = "the scene's triangles were dropped before the upload";
		return false;
	}
	if (!scene.nodes.empty() && !scene.triangles.empty()) {
		// rt_skin.comp writes the deformable room's nodes and triangles.
		const SDL_GPUBufferUsageFlags usage = SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_READ |
			(scene.deformCapacity > 0 ? SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE : 0);
		parts.push_back({&m_nodes, scene.nodes.data(), static_cast<uint32_t>(scene.nodes.size() * sizeof(BvhNode)), usage});
		parts.push_back(
			{&m_triangles, scene.triangles.data(), static_cast<uint32_t>(scene.triangles.size() * sizeof(Triangle)), usage});
		parts.push_back(
			{&m_instances, scene.instances.data(), static_cast<uint32_t>(scene.instances.size() * sizeof(GpuInstance))});
	}
	if (!scene.terrain.empty()) {
		parts.push_back({&m_heights, scene.terrain.heights.data(), static_cast<uint32_t>(scene.terrain.bytes())});
	}
	if (parts.empty()) {
		return true; // room for moving objects whose meshes had no triangles: nothing to trace
	}
	if (!uploadParts(parts.data(), parts.size())) {
		return false;
	}
	m_tlasNodes = scene.tlasNodes;
	if (scene.dynamicCapacity > 0 && m_nodes) {
		SDL_GPUTransferBufferCreateInfo info {};
		info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
		// The TLAS room alone: the deformable room is the GPU's to write
		// (RtGpu::deform). Sized for that too (tens of MB with many soldiers),
		// the transfer buffer made every frame's copy cost as much on Metal;
		// updateDynamic grows it when the CPU writes the room instead.
		info.size = scene.dynamicCapacity * static_cast<uint32_t>(2 * sizeof(BvhNode) + sizeof(GpuInstance));
		m_dynamicTransfer = SDL_CreateGPUTransferBuffer(m_device, &info);
		m_dynamicTransferBytes = m_dynamicTransfer ? info.size : 0;
		if (m_dynamicTransfer) {
			m_dynamicNodes = scene.dynamicNodes;
			m_dynamicInstances = scene.dynamicInstances;
			m_dynamicCapacity = scene.dynamicCapacity;
			m_deformNodes = scene.deformNodes;
			m_deformTriangles = scene.deformTriangles;
			m_deformCapacity = scene.deformCapacity;
		}
	}
	if (!scene.terrain.empty()) {
		m_terrain = scene.terrain;
		m_terrain.heights.clear();
		m_terrain.heights.shrink_to_fit();
	}
	for (const Part& part : parts) {
		m_sceneBytes += part.size;
	}
	return true;
}

bool RtGpu::updateDynamic(SDL_GPUCommandBuffer* commands, const Scene& scene, uint32_t* bytes)
{
	m_dynamicCount = 0;
	if (bytes) {
		*bytes = 0;
	}
	if (!m_dynamicTransfer || !commands || scene.dynamicCapacity != m_dynamicCapacity ||
		scene.dynamicNodes != m_dynamicNodes || scene.dynamicInstances != m_dynamicInstances ||
		scene.deformCapacity != m_deformCapacity || scene.deformNodes != m_deformNodes ||
		scene.deformTriangles != m_deformTriangles ||
		(scene.deformCapacity > 0 && scene.deformTriangles < scene.trianglesBase)) {
		return false;
	}
	if (scene.dynamicCount == 0) {
		return true;
	}
	// The pieces in use, one after another in the transfer buffer.
	struct Piece {
		const void* data;
		SDL_GPUBuffer* buffer;
		uint32_t offset, size;
	};
	const Piece pieces[] = {
		{scene.nodes.data() + scene.dynamicNodes, m_nodes, scene.dynamicNodes * static_cast<uint32_t>(sizeof(BvhNode)),
			scene.dynamicUsedNodes * static_cast<uint32_t>(sizeof(BvhNode))},
		{scene.instances.data() + scene.dynamicInstances, m_instances,
			scene.dynamicInstances * static_cast<uint32_t>(sizeof(GpuInstance)),
			scene.dynamicCount * static_cast<uint32_t>(sizeof(GpuInstance))},
		// The deformable room when the CPU wrote it (else RtGpu::deform does, after this copy).
		{scene.nodes.data() + scene.deformNodes, m_nodes, scene.deformNodes * static_cast<uint32_t>(sizeof(BvhNode)),
			scene.deformedOnCpu ? scene.deformUsedNodes * static_cast<uint32_t>(sizeof(BvhNode)) : 0u},
		{scene.deformCapacity > 0 ? scene.triangles.data() + (scene.deformTriangles - scene.trianglesBase) : nullptr,
			m_triangles, scene.deformTriangles * static_cast<uint32_t>(sizeof(Triangle)),
			scene.deformedOnCpu && scene.deformCapacity > 0
				? scene.deformUsedTriangles * static_cast<uint32_t>(sizeof(Triangle))
				: 0u},
	};
	uint32_t needed = 0;
	for (const Piece& piece : pieces) {
		needed += piece.size;
	}
	if (needed > m_dynamicTransferBytes) {
		// The CPU wrote the deformable room (Scene::placeDeformable): room for it.
		SDL_GPUTransferBufferCreateInfo info {};
		info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
		info.size = needed;
		SDL_GPUTransferBuffer* grown = SDL_CreateGPUTransferBuffer(m_device, &info);
		if (!grown) {
			return false;
		}
		SDL_ReleaseGPUTransferBuffer(m_device, m_dynamicTransfer);
		m_dynamicTransfer = grown;
		m_dynamicTransferBytes = needed;
	}
	// Cycled: last frame's copy may still be reading it.
	auto* mapped = static_cast<uint8_t*>(SDL_MapGPUTransferBuffer(m_device, m_dynamicTransfer, true));
	if (!mapped) {
		return false;
	}
	uint32_t total = 0;
	for (const Piece& piece : pieces) {
		if (piece.size > 0) {
			std::memcpy(mapped + total, piece.data, piece.size);
			total += piece.size;
		}
	}
	SDL_UnmapGPUTransferBuffer(m_device, m_dynamicTransfer);
	SDL_GPUCopyPass* pass = SDL_BeginGPUCopyPass(commands);
	if (!pass) {
		return false;
	}
	uint32_t offset = 0;
	for (const Piece& piece : pieces) {
		if (piece.size > 0) {
			SDL_GPUTransferBufferLocation source {m_dynamicTransfer, offset};
			SDL_GPUBufferRegion destination {piece.buffer, piece.offset, piece.size};
			SDL_UploadToGPUBuffer(pass, &source, &destination, false);
			offset += piece.size;
		}
	}
	SDL_EndGPUCopyPass(pass);
	m_dynamicCount = scene.dynamicCount;
	if (bytes) {
		*bytes = total;
	}
	return true;
}

bool RtGpu::addTopologies(const std::vector<DeformJob>& jobs, uint32_t& bytes)
{
	bytes = 0;
	bool added = false;
	for (const DeformJob& job : jobs) {
		const DeformTopology* t = job.topology.get();
		if (!t || t->empty() || m_topologies.count(t)) {
			continue;
		}
		TopologyPlace place {job.topology, static_cast<uint32_t>(m_poolNodes.size()),
			static_cast<uint32_t>(m_poolCorners.size() / 4), static_cast<uint32_t>(m_poolVertices.size() / 8),
			static_cast<uint32_t>(m_poolLevels.size())};
		m_poolNodes.insert(m_poolNodes.end(), t->nodes.begin(), t->nodes.end());
		const std::vector<uint32_t>& indices = t->mesh.indices;
		for (uint32_t triangle : t->leafTriangles) {
			m_poolCorners.insert(m_poolCorners.end(),
				{indices[triangle * 3], indices[triangle * 3 + 1], indices[triangle * 3 + 2], 0u});
		}
		for (const SkinVertex& v : t->mesh.vertices) {
			uint32_t words[8] {};
			std::memcpy(words, &v.position, sizeof(Vec3f));
			std::memcpy(words + 3, &v.weight, sizeof(float));
			words[4] = v.bones[0];
			words[5] = v.bones[1];
			m_poolVertices.insert(m_poolVertices.end(), std::begin(words), std::end(words));
		}
		m_poolLevels.insert(m_poolLevels.end(), t->levelStarts.begin(), t->levelStarts.end());
		m_poolLevels.insert(m_poolLevels.end(), t->levels.begin(), t->levels.end());
		m_topologies.emplace(t, std::move(place));
		added = true;
	}
	// Nothing new and the pools on the GPU (or none yet): as they are. After a
	// failed upload the pools are tried again 120 frames later (below), so
	// the soldiers come back without an upload a frame while memory is short.
	if (!added) {
		if (m_topologyNodes || m_poolNodes.empty()) {
			return m_topologyNodes != nullptr;
		}
		if (m_topologyRetryIn > 0) {
			--m_topologyRetryIn;
			return false;
		}
	}
	// The pools again, whole (a new model joins rarely: once per model and LOD).
	for (SDL_GPUBuffer** b : {&m_topologyNodes, &m_corners, &m_skinVertices, &m_levels}) {
		release(*b);
	}
	const uint32_t levelWord = 0;
	const Part parts[] = {
		{&m_topologyNodes, m_poolNodes.data(), static_cast<uint32_t>(m_poolNodes.size() * sizeof(BvhNode))},
		{&m_corners, m_poolCorners.data(), static_cast<uint32_t>(m_poolCorners.size() * sizeof(uint32_t))},
		{&m_skinVertices, m_poolVertices.data(), static_cast<uint32_t>(m_poolVertices.size() * sizeof(uint32_t))},
		{&m_levels, m_poolLevels.empty() ? &levelWord : m_poolLevels.data(),
			static_cast<uint32_t>(std::max<size_t>(m_poolLevels.size(), 1) * sizeof(uint32_t))},
	};
	if (!uploadParts(parts, std::size(parts))) {
		if (added) { // a retry's failure stays quiet: it was said
			std::fprintf(stderr, "enhanced.rtaoSkinned: the topologies (%s); tried again later\n", m_error.c_str());
		}
		constexpr uint32_t kTopologyRetryFrames = 120;
		m_topologyRetryIn = kTopologyRetryFrames;
		return false;
	}
	for (const Part& part : parts) {
		bytes += part.size;
	}
	return true;
}

bool RtGpu::ensureSkinFrame(uint32_t paletteBytes, uint32_t jobBytes)
{
	if (m_skinPalette && m_skinJobs && m_skinTransfer && paletteBytes <= m_skinPaletteBytes && jobBytes <= m_skinJobBytes) {
		return true;
	}
	release(m_skinPalette);
	release(m_skinJobs);
	if (m_skinTransfer) {
		SDL_ReleaseGPUTransferBuffer(m_device, m_skinTransfer);
		m_skinTransfer = nullptr;
	}
	// Room to grow, so a few more soldiers don't remake them every frame.
	m_skinPaletteBytes = std::max<uint32_t>(paletteBytes + paletteBytes / 2, 4096);
	m_skinJobBytes = std::max<uint32_t>(jobBytes + jobBytes / 2, 1024);
	m_skinPalette = makeBuffer(SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_READ, m_skinPaletteBytes);
	m_skinJobs = makeBuffer(SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_READ, m_skinJobBytes);
	SDL_GPUTransferBufferCreateInfo info {};
	info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
	info.size = m_skinPaletteBytes + m_skinJobBytes;
	m_skinTransfer = SDL_CreateGPUTransferBuffer(m_device, &info);
	if (!m_skinPalette || !m_skinJobs || !m_skinTransfer) {
		release(m_skinPalette);
		release(m_skinJobs);
		if (m_skinTransfer) {
			SDL_ReleaseGPUTransferBuffer(m_device, m_skinTransfer);
			m_skinTransfer = nullptr;
		}
		m_skinPaletteBytes = m_skinJobBytes = 0;
		return false;
	}
	return true;
}

bool RtGpu::deform(SDL_GPUCommandBuffer* commands, const std::vector<DeformJob>& jobs, const std::vector<Mat4>& palette,
	DeformGpuStats* stats, const DeformCull* cull, uint32_t stages)
{
	DeformGpuStats local;
	DeformGpuStats& s = stats ? *stats : local;
	s = DeformGpuStats {};
	if (!commands || jobs.empty() || m_deformCapacity == 0 || !m_nodes || !m_triangles) {
		return false;
	}
	if (!m_skinTried) {
		m_skinTried = true;
		m_skin = computePipeline(m_device, k_rt_skin_comp_spv, k_rt_skin_comp_spv_size, k_rt_skin_comp_msl,
			k_rt_skin_comp_msl_size, {1, 6, 0, 2}, 64, 1);
		if (!m_skin) {
			std::fprintf(stderr, "enhanced.rtaoSkinned: no compute pipeline (%s); soldiers left out\n", SDL_GetError());
		}
	}
	if (!m_skin || !addTopologies(jobs, s.topologyBytes)) {
		return false;
	}
	const bool culled = cull && cull->normalDepth && cull->sampler;
	if (culled && stages != kDeformAll) {
		return false; // a stage alone would undo or skip the cull's far box
	}
	if (!culled && !m_skinNoDepth) {
		// The pipeline samples a G-buffer whether it tests or not: a texel's
		// stand-in, never read (counts.y 0).
		SDL_GPUTextureCreateInfo info {};
		info.type = SDL_GPU_TEXTURETYPE_2D;
		info.format = SDL_GPU_TEXTUREFORMAT_R32G32B32A32_FLOAT;
		info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
		info.width = info.height = 1;
		info.layer_count_or_depth = info.num_levels = 1;
		m_skinNoDepth = SDL_CreateGPUTexture(m_device, &info);
		SDL_GPUSamplerCreateInfo point {};
		point.min_filter = point.mag_filter = SDL_GPU_FILTER_NEAREST;
		point.address_mode_u = point.address_mode_v = point.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
		m_skinSampler = m_skinSampler ? m_skinSampler : SDL_CreateGPUSampler(m_device, &point);
	}
	if (!culled && (!m_skinNoDepth || !m_skinSampler)) {
		return false;
	}
	// The jobs (four uvec4 each, rt_skin.comp's) and the palettes as columns.
	std::vector<uint32_t> packed;
	packed.reserve(jobs.size() * 16);
	const uint32_t nodeEnd = m_deformNodes + 2 * m_deformCapacity, triangleEnd = m_deformTriangles + m_deformCapacity;
	for (const DeformJob& job : jobs) {
		const auto found = job.topology ? m_topologies.find(job.topology.get()) : m_topologies.end();
		if (found == m_topologies.end()) {
			return false;
		}
		const DeformTopology& t = *job.topology;
		const TopologyPlace& place = found->second;
		const uint32_t nodeCount = static_cast<uint32_t>(t.nodes.size());
		const uint32_t triangleCount = static_cast<uint32_t>(t.leafTriangles.size());
		// Inside the room, or the shader would write over the static scene.
		if (job.nodeBase < m_deformNodes || job.nodeBase + nodeCount > nodeEnd || job.triangleBase < m_deformTriangles ||
			job.triangleBase + triangleCount > triangleEnd || job.paletteFirst + t.paletteSize > palette.size()) {
			return false;
		}
		const uint32_t levelCount = t.levelStarts.empty() ? 0 : static_cast<uint32_t>(t.levelStarts.size() - 1);
		const SurfaceReach& r = job.reach;
		uint32_t nearBits = 0, farBits = 0;
		std::memcpy(&nearBits, &r.nearDepth, 4);
		std::memcpy(&farBits, &r.farDepth, 4);
		const uint32_t first = r.always ? ~0u : std::min(r.x0, 0xffffu) | std::min(r.y0, 0xffffu) << 16;
		const uint32_t end = std::min(r.x1, 0xffffu) | std::min(r.y1, 0xffffu) << 16;
		packed.insert(packed.end(), {job.nodeBase, job.triangleBase, nodeCount, place.nodes, place.slots, place.vertices,
										job.paletteFirst * 3, t.paletteSize, place.levels, levelCount, 0u, 0u, first, end,
										nearBits, farBits});
	}
	std::vector<float> columns(palette.size() * 12);
	for (size_t b = 0; b < palette.size(); ++b) {
		for (int j = 0; j < 3; ++j) {
			float* c = &columns[b * 12 + static_cast<size_t>(j) * 4];
			c[0] = palette[b].at(0, j);
			c[1] = palette[b].at(1, j);
			c[2] = palette[b].at(2, j);
			c[3] = palette[b].at(3, j);
		}
	}
	const uint32_t paletteBytes = static_cast<uint32_t>(std::max<size_t>(columns.size(), 4) * sizeof(float));
	const uint32_t jobBytes = static_cast<uint32_t>(packed.size() * sizeof(uint32_t));
	if (!(stages & kDeformUpload)) {
		if (!m_skinPalette || !m_skinJobs || jobBytes > m_skinJobBytes || paletteBytes > m_skinPaletteBytes) {
			return false; // nothing uploaded for these jobs yet
		}
	} else if (!ensureSkinFrame(paletteBytes, jobBytes)) {
		return false;
	}
	if (stages & kDeformUpload) {
		auto* mapped = static_cast<uint8_t*>(SDL_MapGPUTransferBuffer(m_device, m_skinTransfer, true));
		if (!mapped) {
			return false;
		}
		if (!columns.empty()) {
			std::memcpy(mapped, columns.data(), columns.size() * sizeof(float));
		}
		std::memcpy(mapped + m_skinPaletteBytes, packed.data(), jobBytes);
		SDL_UnmapGPUTransferBuffer(m_device, m_skinTransfer);
		SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(commands);
		if (!copy) {
			return false;
		}
		if (!columns.empty()) {
			SDL_GPUTransferBufferLocation source {m_skinTransfer, 0};
			SDL_GPUBufferRegion destination {m_skinPalette, 0, static_cast<uint32_t>(columns.size() * sizeof(float))};
			SDL_UploadToGPUBuffer(copy, &source, &destination, true);
		}
		SDL_GPUTransferBufferLocation source {m_skinTransfer, m_skinPaletteBytes};
		SDL_GPUBufferRegion destination {m_skinJobs, 0, jobBytes};
		SDL_UploadToGPUBuffer(copy, &source, &destination, true);
		SDL_EndGPUCopyPass(copy);
	}
	const uint32_t computed = (stages & kDeformSkin ? 1u : 0u) | (stages & kDeformRefit ? 2u : 0u);
	if (computed != 0) {
		SDL_GPUStorageBufferReadWriteBinding written[2] {};
		written[0].buffer = m_nodes;
		written[1].buffer = m_triangles;
		SDL_GPUComputePass* pass = SDL_BeginGPUComputePass(commands, nullptr, 0, written, 2);
		if (!pass) {
			return false;
		}
		SDL_BindGPUComputePipeline(pass, m_skin);
		const SDL_GPUTextureSamplerBinding depth {
			culled ? cull->normalDepth : m_skinNoDepth, culled ? cull->sampler : m_skinSampler};
		SDL_BindGPUComputeSamplers(pass, 0, &depth, 1);
		SDL_GPUBuffer* read[6] = {m_topologyNodes, m_corners, m_skinVertices, m_levels, m_skinPalette, m_skinJobs};
		SDL_BindGPUComputeStorageBuffers(pass, 0, read, 6);
		const uint32_t counts[4] = {
			static_cast<uint32_t>(jobs.size()), culled ? std::max<uint32_t>(cull->step, 1) : 0u, computed, 0};
		SDL_PushGPUComputeUniformData(commands, 0, counts, sizeof counts);
		SDL_DispatchGPUCompute(pass, static_cast<uint32_t>(jobs.size()), 1, 1);
		SDL_EndGPUComputePass(pass);
	}
	s.jobs = static_cast<uint32_t>(jobs.size());
	s.frameBytes = static_cast<uint32_t>(columns.size() * sizeof(float)) + jobBytes;
	s.poolBytes = m_deformBytes = (m_poolNodes.size() * sizeof(BvhNode)) +
		(m_poolCorners.size() + m_poolVertices.size() + m_poolLevels.size()) * sizeof(uint32_t) + m_skinPaletteBytes +
		m_skinJobBytes;
	return true;
}

void RtGpu::releaseDeform()
{
	for (SDL_GPUBuffer** b : {&m_topologyNodes, &m_corners, &m_skinVertices, &m_levels, &m_skinPalette, &m_skinJobs}) {
		release(*b);
	}
	if (m_skinTransfer) {
		SDL_ReleaseGPUTransferBuffer(m_device, m_skinTransfer);
		m_skinTransfer = nullptr;
	}
	release(m_skinNoDepth);
	if (m_skinSampler) {
		SDL_ReleaseGPUSampler(m_device, m_skinSampler);
		m_skinSampler = nullptr;
	}
	m_topologies.clear();
	m_topologyRetryIn = 0;
	m_poolNodes = {};
	m_poolCorners = {};
	m_poolVertices = {};
	m_poolLevels = {};
	m_skinPaletteBytes = m_skinJobBytes = 0;
	m_deformBytes = 0;
}

bool RtGpu::ensureBma(uint32_t tiles)
{
	if (!m_bmaTried) {
		m_bmaTried = true;
		m_sample = computePipeline(m_device, k_bma_sample_comp_spv, k_bma_sample_comp_spv_size, k_bma_sample_comp_msl,
			k_bma_sample_comp_msl_size, {1, 4, 0, 1});
		m_map = computePipeline(m_device, k_bma_map_comp_spv, k_bma_map_comp_spv_size, k_bma_map_comp_msl,
			k_bma_map_comp_msl_size, {0, 1, 0, 1});
		if (!m_sample || !m_map) {
			std::fprintf(stderr, "enhanced.rtaoBma: no compute pipelines (%s); plain traversal instead\n", SDL_GetError());
		}
	}
	if (!m_sample || !m_map) {
		return false;
	}
	if (tiles <= m_tiles && m_paths && m_mapping) {
		return true;
	}
	releaseBma();
	const uint32_t pathBytes = tiles * kPathStride * 8, mappingBytes = tiles * 8;
	m_paths = makeBuffer(SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_READ | SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE, pathBytes);
	m_mapping = makeBuffer(SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_READ | SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE, mappingBytes);
	if (!m_paths || !m_mapping) {
		releaseBma();
		return false;
	}
	m_tiles = tiles;
	m_bmaBytes = static_cast<uint64_t>(pathBytes) + mappingBytes;
	return true;
}

void RtGpu::releaseBma()
{
	release(m_paths);
	release(m_mapping);
	m_tiles = 0;
	m_bmaBytes = 0;
}

bool RtGpu::ensureDenoise(uint32_t width, uint32_t height)
{
	if (!m_denoiseTried) {
		m_denoiseTried = true;
		m_temporal = computePipeline(m_device, k_rtao_temporal_comp_spv, k_rtao_temporal_comp_spv_size,
			k_rtao_temporal_comp_msl, k_rtao_temporal_comp_msl_size, {4, 0, 1, 0});
		m_atrous = computePipeline(m_device, k_rtao_atrous_comp_spv, k_rtao_atrous_comp_spv_size, k_rtao_atrous_comp_msl,
			k_rtao_atrous_comp_msl_size, {2, 0, 1, 0});
		if (!m_temporal || !m_atrous) {
			std::fprintf(stderr, "enhanced.rtao: no denoiser pipelines (%s); the AO undenoised\n", SDL_GetError());
		}
	}
	if (!m_temporal || !m_atrous) {
		return false;
	}
	if (m_raw && m_history[0] && m_history[1] && m_denoiseSize[0] == width && m_denoiseSize[1] == height) {
		return true;
	}
	releaseDenoise();
	// The history: the AO, the depth it was for, the frames (half floats
	// where the backend writes them from compute).
	const SDL_GPUTextureUsageFlags usage = SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE | SDL_GPU_TEXTUREUSAGE_SAMPLER;
	const bool half = SDL_GPUTextureSupportsFormat(m_device, SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT,
		SDL_GPU_TEXTURETYPE_2D, usage);
	SDL_GPUTextureCreateInfo info {};
	info.type = SDL_GPU_TEXTURETYPE_2D;
	info.format = half ? SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT : SDL_GPU_TEXTUREFORMAT_R32G32B32A32_FLOAT;
	info.usage = usage;
	info.width = std::max<uint32_t>(width, 1);
	info.height = std::max<uint32_t>(height, 1);
	info.layer_count_or_depth = 1;
	info.num_levels = 1;
	m_history[0] = SDL_CreateGPUTexture(m_device, &info);
	m_history[1] = SDL_CreateGPUTexture(m_device, &info);
	m_raw = createAoTarget(width, height);
	if (!m_raw || !m_history[0] || !m_history[1]) {
		releaseDenoise();
		return false;
	}
	m_denoiseSize[0] = width;
	m_denoiseSize[1] = height;
	m_denoiseBytes = static_cast<uint64_t>(info.width) * info.height * (4 + 2 * (half ? 8 : 16));
	return true;
}

void RtGpu::releaseDenoise()
{
	release(m_raw);
	release(m_history[0]);
	release(m_history[1]);
	m_denoiseSize[0] = m_denoiseSize[1] = 0;
	m_denoiseBytes = 0;
	m_historyValid = false;
}

SDL_GPUTexture* RtGpu::createAoTarget(uint32_t width, uint32_t height) const
{
	SDL_GPUTextureCreateInfo info {};
	info.type = SDL_GPU_TEXTURETYPE_2D;
	info.format = SDL_GPU_TEXTUREFORMAT_R32_FLOAT;
	info.usage = SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE | SDL_GPU_TEXTUREUSAGE_SAMPLER;
	info.width = std::max<uint32_t>(width, 1);
	info.height = std::max<uint32_t>(height, 1);
	info.layer_count_or_depth = 1;
	info.num_levels = 1;
	return SDL_CreateGPUTexture(m_device, &info);
}

bool RtGpu::dispatch(SDL_GPUCommandBuffer* commands, SDL_GPUTexture* normalDepth, SDL_GPUSampler* pointSampler,
	SDL_GPUTexture* out, const RtAoUniforms& uniforms, const RtDenoiseUniforms* denoise, SDL_GPUTexture* motion)
{
	m_executed = {};
	if (!ready() || !hasScene() || !commands || !out) {
		return false;
	}
	RtAoUniforms u = uniforms;
	if (m_terrain.width > 0) {
		u.terrain[0] = m_terrain.originX;
		u.terrain[1] = m_terrain.originZ;
		u.terrain[2] = m_terrain.cellX;
		u.terrain[3] = m_terrain.cellZ;
		u.terrainSize[0] = static_cast<float>(m_terrain.width);
		u.terrainSize[1] = static_cast<float>(m_terrain.height);
		u.terrainSize[2] = m_terrain.minHeight;
		u.terrainSize[3] = m_terrain.maxHeight;
	} else {
		std::fill(std::begin(u.terrainSize), std::end(u.terrainSize), 0.0f);
	}
	u.moving[0] = m_dynamicCount;
	u.moving[1] = m_dynamicNodes;
	u.moving[2] = m_dynamicInstances;
	u.moving[3] = 0;
	const uint32_t width = u.size[0], height = u.size[1];
	SDL_GPUBuffer* nodes = m_nodes ? m_nodes : m_empty;
	SDL_GPUBuffer* triangles = m_triangles ? m_triangles : m_empty;
	SDL_GPUBuffer* instances = m_instances ? m_instances : m_empty;
	SDL_GPUTextureSamplerBinding sampled {normalDepth, pointSampler};
	SDL_GPUBuffer* mapping = m_empty;
	if (u.bma[0] != 0 && m_tlasNodes > 0) {
		const uint32_t tile = std::max<uint32_t>(u.bma[1], 1);
		const uint32_t tilesX = (width + tile - 1) / tile, tilesY = (height + tile - 1) / tile;
		SDL_GPUComputePass* pass = nullptr;
		if (ensureBma(tilesX * tilesY)) {
			SDL_GPUStorageBufferReadWriteBinding paths {};
			paths.buffer = m_paths;
			pass = SDL_BeginGPUComputePass(commands, nullptr, 0, &paths, 1);
		}
		if (pass) {
			SDL_BindGPUComputePipeline(pass, m_sample);
			SDL_BindGPUComputeSamplers(pass, 0, &sampled, 1);
			SDL_GPUBuffer* read[4] = {nodes, triangles, instances, m_noise};
			SDL_BindGPUComputeStorageBuffers(pass, 0, read, 4);
			SDL_PushGPUComputeUniformData(commands, 0, &u, sizeof u);
			SDL_DispatchGPUCompute(pass, (tilesX + 7) / 8, (tilesY + 7) / 8, 1);
			SDL_EndGPUComputePass(pass);
			SDL_GPUStorageBufferReadWriteBinding written {};
			written.buffer = m_mapping;
			pass = SDL_BeginGPUComputePass(commands, nullptr, 0, &written, 1);
		}
		if (pass) {
			SDL_BindGPUComputePipeline(pass, m_map);
			SDL_BindGPUComputeStorageBuffers(pass, 0, &m_paths, 1);
			SDL_PushGPUComputeUniformData(commands, 0, &u, sizeof u);
			SDL_DispatchGPUCompute(pass, (tilesX + 7) / 8, (tilesY + 7) / 8, 1);
			SDL_EndGPUComputePass(pass);
			mapping = m_mapping;
			m_executed.bma = true;
		} else {
			u.bma[0] = 0; // no pipelines or room for BMA: plain traversal
		}
	} else {
		u.bma[0] = 0;
		releaseBma(); // BMA off: its buffers go
	}
	const bool denoised = denoise && ensureDenoise(width, height);
	if (!denoise) {
		m_historyValid = false;
	}
	SDL_GPUStorageTextureReadWriteBinding target {};
	target.texture = denoised ? m_raw : out;
	SDL_GPUComputePass* pass = SDL_BeginGPUComputePass(commands, &target, 1, nullptr, 0);
	if (!pass) {
		return false;
	}
	SDL_BindGPUComputePipeline(pass, m_rtao);
	SDL_BindGPUComputeSamplers(pass, 0, &sampled, 1);
	SDL_GPUBuffer* buffers[6] = {nodes, triangles, instances, mapping, m_heights ? m_heights : m_empty, m_noise};
	SDL_BindGPUComputeStorageBuffers(pass, 0, buffers, 6);
	SDL_PushGPUComputeUniformData(commands, 0, &u, sizeof u);
	SDL_DispatchGPUCompute(pass, (width + 7) / 8, (height + 7) / 8, 1);
	SDL_EndGPUComputePass(pass);
	m_executed.traced = true;
	if (!denoised) {
		return true;
	}
	// The temporal accumulation into this frame's history, then a-trous
	// twice: history to m_raw (step 1), m_raw to `out` (step 2).
	RtDenoiseUniforms d = *denoise;
	d.size[0] = width;
	d.size[1] = height;
	if (!m_historyValid) {
		d.size[2] = 0;
	}
	if (!motion) {
		d.motionGrid[3] = 0; // by the camera; the G-buffer stands in for the unread motion
	}
	SDL_GPUTexture* previous = m_history[m_historyIndex ^ 1u];
	SDL_GPUTexture* current = m_history[m_historyIndex];
	const auto run = [&](SDL_GPUComputePipeline* pipeline, SDL_GPUTexture* written,
						 std::initializer_list<SDL_GPUTexture*> read, uint32_t step) {
		SDL_GPUStorageTextureReadWriteBinding w {};
		w.texture = written;
		SDL_GPUComputePass* p = SDL_BeginGPUComputePass(commands, &w, 1, nullptr, 0);
		if (!p) {
			return false;
		}
		SDL_GPUTextureSamplerBinding bindings[4] {};
		uint32_t n = 0;
		for (SDL_GPUTexture* t : read) {
			bindings[n++] = {t, pointSampler};
		}
		d.size[3] = step;
		SDL_BindGPUComputePipeline(p, pipeline);
		SDL_BindGPUComputeSamplers(p, 0, bindings, n);
		SDL_PushGPUComputeUniformData(commands, 0, &d, sizeof d);
		SDL_DispatchGPUCompute(p, (width + 7) / 8, (height + 7) / 8, 1);
		SDL_EndGPUComputePass(p);
		return true;
	};
	const bool ok = run(m_temporal, current, {normalDepth, m_raw, previous, motion ? motion : normalDepth}, 1) &&
		run(m_atrous, m_raw, {normalDepth, current}, 1) && run(m_atrous, out, {normalDepth, m_raw}, 2);
	m_historyValid = ok;
	m_historyIndex ^= 1u;
	m_executed.denoised = ok;
	m_executed.motion = ok && d.motionGrid[3] != 0;
	return ok;
}

HalfGrid halfGrid(const View& full, float jitterX, float jitterY)
{
	// Half texel x's NDC is 2 (x + 0.5) / wh - 1; full pixel 2x's centre is
	// at 2 (2x + 0.5) / w - 1 = a ndc + b. rtaoSurface's position is
	// (ndc - jitter) / scale, so the half grid takes scale / a and
	// (jitter - b) / a (y the same way, flipped).
	HalfGrid h;
	h.view = full;
	h.view.width = (full.width + 1) / 2;
	h.view.height = (full.height + 1) / 2;
	const float w = static_cast<float>(std::max<uint32_t>(full.width, 1));
	const float hh = static_cast<float>(std::max<uint32_t>(full.height, 1));
	const float wh = static_cast<float>(h.view.width), hgt = static_cast<float>(h.view.height);
	const float ax = 2.0f * wh / w, bx = (2.0f * wh - 1.0f - w) / w;
	const float ay = 2.0f * hgt / hh, by = 1.0f - (2.0f * hgt - 1.0f) / hh;
	h.view.xScale = full.xScale / ax;
	h.view.yScale = full.yScale / ay;
	h.jitterX = (jitterX - bx) / ax;
	h.jitterY = (jitterY - by) / ay;
	return h;
}

RtHalfRes::RtHalfRes(SDL_GPUDevice* device)
	: m_device(device)
{
	m_down = computePipeline(device, k_rtao_downsample_comp_spv, k_rtao_downsample_comp_spv_size,
		k_rtao_downsample_comp_msl, k_rtao_downsample_comp_msl_size, {1, 0, 1, 0});
	m_up = computePipeline(device, k_rtao_upsample_comp_spv, k_rtao_upsample_comp_spv_size, k_rtao_upsample_comp_msl,
		k_rtao_upsample_comp_msl_size, {3, 0, 1, 0});
	if (!m_down || !m_up) {
		m_error = std::string("SDL_CreateGPUComputePipeline (rtao_downsample/upsample.comp): ") + SDL_GetError();
	}
}

RtHalfRes::~RtHalfRes()
{
	release();
	for (SDL_GPUComputePipeline* p : {m_down, m_up, m_blur}) {
		if (p) {
			SDL_ReleaseGPUComputePipeline(m_device, p);
		}
	}
}

void RtHalfRes::release()
{
	for (SDL_GPUTexture** t : {&m_normalDepth, &m_ao}) {
		if (*t) {
			SDL_ReleaseGPUTexture(m_device, *t);
			*t = nullptr;
		}
	}
	std::fill(std::begin(m_size), std::end(m_size), 0u);
	m_bytes = 0;
}

bool RtHalfRes::ensure(uint32_t width, uint32_t height)
{
	if (!ready()) {
		return false;
	}
	if (m_normalDepth && m_ao && m_size[0] == width && m_size[1] == height) {
		return true;
	}
	release();
	const uint32_t hw = std::max<uint32_t>((width + 1) / 2, 1), hh = std::max<uint32_t>((height + 1) / 2, 1);
	SDL_GPUTextureCreateInfo info {};
	info.type = SDL_GPU_TEXTURETYPE_2D;
	info.format = SDL_GPU_TEXTUREFORMAT_R32G32B32A32_FLOAT;
	info.usage = SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE | SDL_GPU_TEXTUREUSAGE_SAMPLER;
	info.width = hw;
	info.height = hh;
	info.layer_count_or_depth = 1;
	info.num_levels = 1;
	m_normalDepth = SDL_CreateGPUTexture(m_device, &info);
	info.format = SDL_GPU_TEXTUREFORMAT_R32_FLOAT;
	m_ao = SDL_CreateGPUTexture(m_device, &info);
	if (!m_normalDepth || !m_ao) {
		m_error = std::string("SDL_CreateGPUTexture: ") + SDL_GetError();
		release();
		return false;
	}
	m_size[0] = width;
	m_size[1] = height;
	m_size[2] = hw;
	m_size[3] = hh;
	m_bytes = static_cast<uint64_t>(hw) * hh * (16 + 4);
	return true;
}

RtHalfResUniforms RtHalfRes::uniforms(float farPlane, float invX, float invY, float jitterX, float jitterY) const
{
	RtHalfResUniforms u {};
	std::copy(std::begin(m_size), std::end(m_size), u.size);
	u.projection[0] = invX;
	u.projection[1] = invY;
	u.projection[2] = jitterX;
	u.projection[3] = jitterY;
	// Off the plane by 2% of the depth (two pixels' span of a-trous's 1%),
	// normals within about 15 degrees (cos^32), as the a-trous passes.
	u.edges[0] = 0.02f;
	u.edges[1] = 32.0f;
	u.edges[2] = farPlane * 0.98f;
	return u;
}

bool RtHalfRes::downsample(SDL_GPUCommandBuffer* commands, SDL_GPUTexture* fullNormalDepth, SDL_GPUSampler* pointSampler)
{
	if (!ready() || !m_normalDepth || !commands || !fullNormalDepth) {
		return false;
	}
	SDL_GPUStorageTextureReadWriteBinding w {};
	w.texture = m_normalDepth;
	SDL_GPUComputePass* pass = SDL_BeginGPUComputePass(commands, &w, 1, nullptr, 0);
	if (!pass) {
		return false;
	}
	const RtHalfResUniforms u = uniforms(0, 0, 0, 0, 0);
	const SDL_GPUTextureSamplerBinding sampled {fullNormalDepth, pointSampler};
	SDL_BindGPUComputePipeline(pass, m_down);
	SDL_BindGPUComputeSamplers(pass, 0, &sampled, 1);
	SDL_PushGPUComputeUniformData(commands, 0, &u, sizeof u);
	SDL_DispatchGPUCompute(pass, (m_size[2] + 7) / 8, (m_size[3] + 7) / 8, 1);
	SDL_EndGPUComputePass(pass);
	return true;
}

bool RtHalfRes::blur(SDL_GPUCommandBuffer* commands, SDL_GPUSampler* pointSampler, SDL_GPUTexture* halfAo)
{
	if (!m_blurTried) {
		m_blurTried = true;
		m_blur = computePipeline(m_device, k_rtao_halfblur_comp_spv, k_rtao_halfblur_comp_spv_size,
			k_rtao_halfblur_comp_msl, k_rtao_halfblur_comp_msl_size, {2, 0, 1, 0});
	}
	if (!m_blur || !m_ao || !commands || !halfAo) {
		return false;
	}
	SDL_GPUStorageTextureReadWriteBinding w {};
	w.texture = m_ao;
	SDL_GPUComputePass* pass = SDL_BeginGPUComputePass(commands, &w, 1, nullptr, 0);
	if (!pass) {
		return false;
	}
	const RtHalfResUniforms u = uniforms(0, 0, 0, 0, 0);
	const SDL_GPUTextureSamplerBinding sampled[2] = {{m_normalDepth, pointSampler}, {halfAo, pointSampler}};
	SDL_BindGPUComputePipeline(pass, m_blur);
	SDL_BindGPUComputeSamplers(pass, 0, sampled, 2);
	SDL_PushGPUComputeUniformData(commands, 0, &u, sizeof u);
	SDL_DispatchGPUCompute(pass, (m_size[2] + 7) / 8, (m_size[3] + 7) / 8, 1);
	SDL_EndGPUComputePass(pass);
	return true;
}

bool RtHalfRes::upsample(SDL_GPUCommandBuffer* commands, SDL_GPUTexture* fullNormalDepth, SDL_GPUSampler* pointSampler,
	SDL_GPUTexture* halfAo, SDL_GPUTexture* out, const View& full, float jitterX, float jitterY)
{
	if (!ready() || !m_normalDepth || !commands || !fullNormalDepth || !halfAo || !out) {
		return false;
	}
	SDL_GPUStorageTextureReadWriteBinding w {};
	w.texture = out;
	SDL_GPUComputePass* pass = SDL_BeginGPUComputePass(commands, &w, 1, nullptr, 0);
	if (!pass) {
		return false;
	}
	const RtHalfResUniforms u = uniforms(full.farPlane, 1.0f / full.xScale, 1.0f / full.yScale, jitterX, jitterY);
	const SDL_GPUTextureSamplerBinding sampled[3] = {
		{fullNormalDepth, pointSampler}, {m_normalDepth, pointSampler}, {halfAo, pointSampler}};
	SDL_BindGPUComputePipeline(pass, m_up);
	SDL_BindGPUComputeSamplers(pass, 0, sampled, 3);
	SDL_PushGPUComputeUniformData(commands, 0, &u, sizeof u);
	SDL_DispatchGPUCompute(pass, (m_size[0] + 7) / 8, (m_size[1] + 7) / 8, 1);
	SDL_EndGPUComputePass(pass);
	return true;
}

SDL_GPUTexture* uploadGBuffer(SDL_GPUDevice* device, const GBuffer& g)
{
	SDL_GPUTextureCreateInfo info {};
	info.type = SDL_GPU_TEXTURETYPE_2D;
	info.format = SDL_GPU_TEXTUREFORMAT_R32G32B32A32_FLOAT;
	info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
	info.width = g.width;
	info.height = g.height;
	info.layer_count_or_depth = 1;
	info.num_levels = 1;
	SDL_GPUTexture* texture = SDL_CreateGPUTexture(device, &info);
	const uint32_t bytes = g.width * g.height * 16;
	SDL_GPUTransferBufferCreateInfo transferInfo {};
	transferInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
	transferInfo.size = bytes;
	SDL_GPUTransferBuffer* transfer = SDL_CreateGPUTransferBuffer(device, &transferInfo);
	void* mapped = texture && transfer ? SDL_MapGPUTransferBuffer(device, transfer, false) : nullptr;
	SDL_GPUCommandBuffer* commands = nullptr;
	if (mapped) {
		std::memcpy(mapped, g.texels.data(), bytes);
		SDL_UnmapGPUTransferBuffer(device, transfer);
		commands = SDL_AcquireGPUCommandBuffer(device);
	}
	SDL_GPUCopyPass* pass = commands ? SDL_BeginGPUCopyPass(commands) : nullptr;
	if (!pass) {
		if (commands) {
			SDL_CancelGPUCommandBuffer(commands);
		}
		if (transfer) {
			SDL_ReleaseGPUTransferBuffer(device, transfer);
		}
		if (texture) {
			SDL_ReleaseGPUTexture(device, texture);
		}
		return nullptr;
	}
	SDL_GPUTextureTransferInfo source {};
	source.transfer_buffer = transfer;
	SDL_GPUTextureRegion destination {};
	destination.texture = texture;
	destination.w = g.width;
	destination.h = g.height;
	destination.d = 1;
	SDL_UploadToGPUTexture(pass, &source, &destination, false);
	SDL_EndGPUCopyPass(pass);
	submitAndWaitMs(device, commands);
	SDL_ReleaseGPUTransferBuffer(device, transfer);
	return texture;
}

namespace {

// A texture read back, `texelBytes` a texel (waits for the GPU; empty when it couldn't).
std::vector<unsigned char> download(SDL_GPUDevice* device, SDL_GPUTexture* texture, uint32_t width, uint32_t height,
	uint32_t texelBytes)
{
	std::vector<unsigned char> out;
	SDL_GPUTransferBufferCreateInfo transferInfo {};
	transferInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
	transferInfo.size = width * height * texelBytes;
	SDL_GPUTransferBuffer* transfer = texture ? SDL_CreateGPUTransferBuffer(device, &transferInfo) : nullptr;
	SDL_GPUCommandBuffer* commands = transfer ? SDL_AcquireGPUCommandBuffer(device) : nullptr;
	SDL_GPUCopyPass* pass = commands ? SDL_BeginGPUCopyPass(commands) : nullptr;
	if (!pass) {
		if (commands) {
			SDL_CancelGPUCommandBuffer(commands);
		}
		if (transfer) {
			SDL_ReleaseGPUTransferBuffer(device, transfer);
		}
		return out;
	}
	SDL_GPUTextureRegion source {};
	source.texture = texture;
	source.w = width;
	source.h = height;
	source.d = 1;
	SDL_GPUTextureTransferInfo destination {};
	destination.transfer_buffer = transfer;
	SDL_DownloadFromGPUTexture(pass, &source, &destination);
	SDL_EndGPUCopyPass(pass);
	const void* mapped = submitAndWaitMs(device, commands) >= 0 ? SDL_MapGPUTransferBuffer(device, transfer, false) : nullptr;
	if (mapped) {
		out.resize(static_cast<size_t>(width) * height * texelBytes);
		std::memcpy(out.data(), mapped, out.size());
		SDL_UnmapGPUTransferBuffer(device, transfer);
	}
	SDL_ReleaseGPUTransferBuffer(device, transfer);
	return out;
}

} // namespace

std::vector<float> downloadR32(SDL_GPUDevice* device, SDL_GPUTexture* texture, uint32_t width, uint32_t height)
{
	const std::vector<unsigned char> bytes = download(device, texture, width, height, 4);
	std::vector<float> out(bytes.size() / 4);
	if (!out.empty()) {
		std::memcpy(out.data(), bytes.data(), out.size() * 4);
	}
	return out;
}

std::vector<float> downloadR8(SDL_GPUDevice* device, SDL_GPUTexture* texture, uint32_t width, uint32_t height)
{
	const std::vector<unsigned char> bytes = download(device, texture, width, height, 1);
	std::vector<float> out(bytes.size());
	for (size_t i = 0; i < bytes.size(); ++i) {
		out[i] = static_cast<float>(bytes[i]) / 255.0f;
	}
	return out;
}

GtaoGpu::GtaoGpu(SDL_GPUDevice* device) : m_device(device)
{
	const auto shader = [&](SDL_GPUShaderStage stage, const unsigned char* spirv, size_t spirvSize,
							 const unsigned char* msl, size_t mslSize, uint32_t samplers, uint32_t uniforms) {
		SDL_GPUShaderCreateInfo info {};
		info.stage = stage;
		info.num_samplers = samplers;
		info.num_uniform_buffers = uniforms;
		const SDL_GPUShaderFormat formats = SDL_GetGPUShaderFormats(m_device);
		if (formats & SDL_GPU_SHADERFORMAT_SPIRV) {
			info.format = SDL_GPU_SHADERFORMAT_SPIRV;
			info.code = spirv;
			info.code_size = spirvSize;
			info.entrypoint = "main";
		} else if (formats & SDL_GPU_SHADERFORMAT_MSL) {
			info.format = SDL_GPU_SHADERFORMAT_MSL;
			info.code = msl;
			info.code_size = mslSize;
			info.entrypoint = "main0";
		} else {
			return static_cast<SDL_GPUShader*>(nullptr);
		}
		return SDL_CreateGPUShader(m_device, &info);
	};
	// As GpuContext makes "enhanced gtao": one sampler and one uniform block in
	// the fragment stage, none in the vertex stage, no vertex input.
	SDL_GPUShader* vertex = shader(SDL_GPU_SHADERSTAGE_VERTEX, k_fullscreen_vert_spv, k_fullscreen_vert_spv_size,
		k_fullscreen_vert_msl, k_fullscreen_vert_msl_size, 0, 0);
	SDL_GPUShader* fragment = shader(SDL_GPU_SHADERSTAGE_FRAGMENT, k_gtao_frag_spv, k_gtao_frag_spv_size, k_gtao_frag_msl,
		k_gtao_frag_msl_size, 1, 1);
	if (vertex && fragment) {
		SDL_GPUColorTargetDescription target {};
		target.format = SDL_GPU_TEXTUREFORMAT_R8_UNORM;
		SDL_GPUGraphicsPipelineCreateInfo info {};
		info.vertex_shader = vertex;
		info.fragment_shader = fragment;
		info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
		info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
		info.target_info.color_target_descriptions = &target;
		info.target_info.num_color_targets = 1;
		m_pipeline = SDL_CreateGPUGraphicsPipeline(m_device, &info);
	}
	if (!m_pipeline) {
		m_error = std::string("gtao pipeline: ") + SDL_GetError();
	}
	if (vertex) {
		SDL_ReleaseGPUShader(m_device, vertex);
	}
	if (fragment) {
		SDL_ReleaseGPUShader(m_device, fragment);
	}
}

GtaoGpu::~GtaoGpu()
{
	if (m_pipeline) {
		SDL_ReleaseGPUGraphicsPipeline(m_device, m_pipeline);
	}
}

SDL_GPUTexture* GtaoGpu::createTarget(uint32_t width, uint32_t height) const
{
	SDL_GPUTextureCreateInfo info {};
	info.type = SDL_GPU_TEXTURETYPE_2D;
	info.format = SDL_GPU_TEXTUREFORMAT_R8_UNORM;
	info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
	info.width = std::max<uint32_t>(width, 1);
	info.height = std::max<uint32_t>(height, 1);
	info.layer_count_or_depth = 1;
	info.num_levels = 1;
	return SDL_CreateGPUTexture(m_device, &info);
}

bool GtaoGpu::record(SDL_GPUCommandBuffer* commands, SDL_GPUTexture* normalDepth, SDL_GPUSampler* pointSampler,
	SDL_GPUTexture* target, const View& view, unsigned frame) const
{
	if (!ready() || !commands || !target) {
		return false;
	}
	// LevelRendererEnhanced.cpp's GtaoUniforms, without TAA's jitter.
	struct {
		float projection[4];
		float params[4];
		float texel[4];
	} g {};
	g.projection[0] = 1.0f / view.xScale;
	g.projection[1] = 1.0f / view.yScale;
	g.params[0] = 1.5f;
	g.params[1] = view.farPlane * 0.98f;
	g.params[2] = std::fmod(static_cast<float>(frame) * 0.618034f, 1.0f);
	g.texel[0] = 1.0f / static_cast<float>(view.width);
	g.texel[1] = 1.0f / static_cast<float>(view.height);
	g.texel[2] = static_cast<float>(view.width);
	g.texel[3] = static_cast<float>(view.height);
	SDL_GPUColorTargetInfo colour {};
	colour.texture = target;
	colour.load_op = SDL_GPU_LOADOP_DONT_CARE;
	colour.store_op = SDL_GPU_STOREOP_STORE;
	SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(commands, &colour, 1, nullptr);
	if (!pass) {
		return false;
	}
	SDL_BindGPUGraphicsPipeline(pass, m_pipeline);
	SDL_PushGPUFragmentUniformData(commands, 0, &g, sizeof g);
	SDL_GPUTextureSamplerBinding sampler {normalDepth, pointSampler};
	SDL_BindGPUFragmentSamplers(pass, 0, &sampler, 1);
	SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
	SDL_EndGPURenderPass(pass);
	return true;
}

double submitAndWaitMs(SDL_GPUDevice* device, SDL_GPUCommandBuffer* commands)
{
	const uint64_t start = SDL_GetTicksNS();
	SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(commands);
	if (!fence) {
		return -1;
	}
	SDL_WaitForGPUFences(device, true, &fence, 1);
	const uint64_t end = SDL_GetTicksNS();
	SDL_ReleaseGPUFence(device, fence);
	return static_cast<double>(end - start) / 1e6;
}

} // namespace dice::hfe::render::rt
