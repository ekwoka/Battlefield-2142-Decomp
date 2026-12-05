// The enhanced mode's ray-traced AO on the GPU (Render/Enhanced/RayTracing/
// RtGpu.h: rtao.comp, bma_sample.comp, bma_map.comp) against the CPU
// reference (RtAo.h) on the synthetic game-like scenes: the same AO, pixel
// for pixel but for rounding at a few ray-triangle edges. Skipped where no
// GPU device can be made (a headless machine without Vulkan or Metal).
#include "Render/Enhanced/RayTracing/RtGpu.h"
#include "Render/Enhanced/RayTracing/RtTestScenes.h"
#include "TestMain.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <utility>
#include <vector>

using namespace dice::hfe::render;
using namespace dice::hfe::render::rt;

TEST(RayTracing_GpuMatchesCpu)
{
	// SDL GPU wants the video subsystem; a machine with no display has the offscreen driver.
	if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
		SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
		if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
			std::fprintf(stderr, "  no video: %s\n", SDL_GetError());
			test::skipped() = true;
			return;
		}
	}
	SDL_GPUDevice* device = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_MSL, false, nullptr);
	if (!device) {
		std::fprintf(stderr, "  no GPU device: %s\n", SDL_GetError());
		test::skipped() = true;
		SDL_QuitSubSystem(SDL_INIT_VIDEO);
		return;
	}
	SDL_GPUSamplerCreateInfo samplerInfo {};
	samplerInfo.min_filter = samplerInfo.mag_filter = SDL_GPU_FILTER_NEAREST;
	samplerInfo.address_mode_u = samplerInfo.address_mode_v = samplerInfo.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
	SDL_GPUSampler* point = SDL_CreateGPUSampler(device, &samplerInfo);
	{
		RtGpu gpu(device);
		if (!gpu.ready()) {
			std::fprintf(stderr, "  %s\n", gpu.error().c_str());
		}
		CHECK(gpu.ready());
		for (TestScene (*make)() : {cityBlockScene, corridorScene}) {
			const TestScene t = make();
			CHECK(gpu.upload(t.scene));
			CHECK(gpu.bytes() >= t.scene.bytes()); // and BMA's buffers, once made
			const View view = withSize(t.views[0], 200, 112);
			const GBuffer g = renderGBuffer(t.scene, view);
			SDL_GPUTexture* normalDepth = uploadGBuffer(device, g);
			SDL_GPUTexture* out = gpu.createAoTarget(view.width, view.height);
			CHECK(normalDepth && out);
			BmaSettings exactAo, exactCamera, approxCamera;
			exactCamera.sample = BmaSettings::Sample::CameraRay;
			approxCamera.sample = BmaSettings::Sample::CameraRay;
			approxCamera.approximate = true;
			const BmaSettings* modes[] = {nullptr, &exactAo, &exactCamera, &approxCamera};
			for (const BmaSettings* bma : modes) {
				AoSettings settings;
				settings.rays = 2;
				settings.frame = 3;
				const AoResult cpu = rtao(t.scene, view, g, settings, bma);
				SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(device);
				gpu.dispatch(commands, normalDepth, point, out, rtaoUniforms(view, settings, bma, gpu.tlasNodes()));
				CHECK(submitAndWaitMs(device, commands) >= 0);
				const std::vector<float> got = downloadR32(device, out, view.width, view.height);
				size_t differ = 0;
				double sum = 0;
				for (size_t i = 0; i < got.size(); ++i) {
					differ += std::fabs(got[i] - cpu.ao[i]) > 1e-3f ? 1 : 0;
					sum += std::fabs(got[i] - cpu.ao[i]);
				}
				const double share = static_cast<double>(differ) / static_cast<double>(got.size());
				if (share > 0.002 || std::getenv("BF2142_RT_VERBOSE")) {
					std::fprintf(stderr, "  %s, bma %s: %zu of %zu pixels differ (mean %.4f)\n", t.name.c_str(),
						bma ? (bma->approximate ? "approximate" : "exact") : "off", differ, got.size(), sum / static_cast<double>(got.size()));
				}
				// A ray that grazes an edge may round the other way on the GPU
				// (and a hit's distance by an ulp or so: within 1e-3 is the same).
				CHECK(share <= 0.002);
				CHECK(sum / static_cast<double>(got.size()) < 1e-3);
			}
			SDL_ReleaseGPUTexture(device, normalDepth);
			SDL_ReleaseGPUTexture(device, out);
		}
	}
	SDL_ReleaseGPUSampler(device, point);
	SDL_DestroyGPUDevice(device);
	SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

namespace {

// A GPU device and a point sampler, or a skipped test.
struct GpuFixture {
	SDL_GPUDevice* device = nullptr;
	SDL_GPUSampler* point = nullptr;
	bool video = false;
	GpuFixture()
	{
		video = SDL_InitSubSystem(SDL_INIT_VIDEO);
		if (!video) {
			SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
			video = SDL_InitSubSystem(SDL_INIT_VIDEO);
		}
		if (!video) {
			std::fprintf(stderr, "  no video: %s\n", SDL_GetError());
			test::skipped() = true;
			return;
		}
		device = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_MSL, false, nullptr);
		if (!device) {
			std::fprintf(stderr, "  no GPU device: %s\n", SDL_GetError());
			test::skipped() = true;
			return;
		}
		SDL_GPUSamplerCreateInfo info {};
		info.min_filter = info.mag_filter = SDL_GPU_FILTER_NEAREST;
		info.address_mode_u = info.address_mode_v = info.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
		point = SDL_CreateGPUSampler(device, &info);
	}
	~GpuFixture()
	{
		if (point) SDL_ReleaseGPUSampler(device, point);
		if (device) SDL_DestroyGPUDevice(device);
		if (video) SDL_QuitSubSystem(SDL_INIT_VIDEO);
	}
	// One frame of RTAO into `out`, read back.
	// With `motion` (motionVectors' texels), the history by it.
	std::vector<float> run(RtGpu& gpu, const View& view, const GBuffer& g, const AoSettings& settings,
		const RtDenoiseUniforms* denoise, SDL_GPUTexture* out, const GBuffer* motion = nullptr)
	{
		SDL_GPUTexture* normalDepth = uploadGBuffer(device, g);
		SDL_GPUTexture* motionTexture = motion ? uploadGBuffer(device, *motion) : nullptr;
		SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(device);
		CHECK(gpu.dispatch(commands, normalDepth, point, out, rtaoUniforms(view, settings, nullptr, gpu.tlasNodes()), denoise,
			motionTexture));
		CHECK(submitAndWaitMs(device, commands) >= 0);
		std::vector<float> got = downloadR32(device, out, view.width, view.height);
		SDL_ReleaseGPUTexture(device, normalDepth);
		if (motionTexture) {
			SDL_ReleaseGPUTexture(device, motionTexture);
		}
		return got;
	}
};

double meanDifference(const std::vector<float>& a, const std::vector<float>& b)
{
	double sum = 0;
	for (size_t i = 0; i < a.size() && i < b.size(); ++i) sum += std::fabs(a[i] - b[i]);
	return a.empty() ? 1.0 : sum / static_cast<double>(a.size());
}

} // namespace

// The terrain on the GPU (rt_terrain.glsl) as on the CPU: a bumpy
// heightfield alone, then with a block on it.
TEST(RayTracing_GpuTerrainMatchesCpu)
{
	GpuFixture f;
	if (!f.device) return;
	RtGpu gpu(f.device);
	CHECK(gpu.ready());
	Heightfield field;
	field.originX = -16;
	field.originZ = -4;
	field.cellX = field.cellZ = 0.5f;
	field.width = 65;
	field.height = 65;
	for (int z = 0; z < 65; ++z)
		for (int x = 0; x < 65; ++x)
			field.heights.push_back(0.6f * std::sin(static_cast<float>(x) * 0.4f) * std::cos(static_cast<float>(z) * 0.3f));
	field.updateRange();
	for (bool block : {false, true}) {
		Scene::Builder b;
		b.setTerrain(field);
		if (block) b.addInstance(b.addMesh(boxMesh({-2, -1, 6}, {2, 2, 8})), Mat4 {});
		const Scene scene = b.build();
		CHECK(gpu.upload(scene) && gpu.hasScene());
		const View view = withSize(View::lookAt({0, 2.5f, -3}, {0, 0, 8}, 1.1f, 1, 1), 160, 96);
		const GBuffer g = renderGBuffer(scene, view);
		AoSettings settings;
		settings.rays = 2;
		settings.frame = 5;
		const AoResult cpu = rtao(scene, view, g, settings);
		SDL_GPUTexture* out = gpu.createAoTarget(view.width, view.height);
		const std::vector<float> got = f.run(gpu, view, g, settings, nullptr, out);
		size_t differ = 0, occluded = 0;
		for (size_t i = 0; i < got.size() && i < cpu.ao.size(); ++i) {
			differ += std::fabs(got[i] - cpu.ao[i]) > 1e-3f ? 1 : 0;
			occluded += cpu.ao[i] < 0.99f ? 1 : 0;
		}
		std::fprintf(stderr, "  terrain%s: %zu of %zu pixels differ, %zu occluded\n", block ? " and a block" : "", differ,
			got.size(), occluded);
		CHECK(got.size() == cpu.ao.size());
		CHECK(occluded > got.size() / 100); // the bumps occlude each other
		CHECK(differ <= got.size() / 500);
		SDL_ReleaseGPUTexture(f.device, out);
	}
}

// One ray a pixel, denoised: the temporal accumulation and a-trous bring it
// close to the many-ray AO, and it holds still from frame to frame, with the
// camera still and moving.
TEST(RayTracing_GpuDenoiserConverges)
{
	GpuFixture f;
	if (!f.device) return;
	RtGpu gpu(f.device);
	CHECK(gpu.ready());
	const TestScene t = cityBlockScene();
	CHECK(gpu.upload(t.scene));
	const uint64_t sceneBytes = gpu.bytes();
	const View still = withSize(t.views[0], 200, 112);
	SDL_GPUTexture* out = gpu.createAoTarget(still.width, still.height);
	const auto reference = [&](const View& view, const GBuffer& g) {
		AoSettings many;
		many.rays = 256;
		return rtao(t.scene, view, g, many).ao;
	};
	AoSettings one;
	const GBuffer g = renderGBuffer(t.scene, still);
	const std::vector<float> best = reference(still, g);
	const std::vector<float> raw = f.run(gpu, still, g, one, nullptr, out);
	std::vector<float> first, last, before;
	for (unsigned frame = 0; frame <= kRtaoHistoryFrames + 1; ++frame) {
		one.frame = frame;
		const RtDenoiseUniforms d = rtDenoiseUniforms(still, 0, 0, frame ? &still : nullptr, 0, 0);
		before = last;
		last = f.run(gpu, still, g, one, &d, out);
		if (frame == 0) first = last;
	}
	CHECK(gpu.executed().traced && gpu.executed().denoised && !gpu.executed().bma);
	CHECK(gpu.bytes() > sceneBytes); // the history and its scratch target
	const double ssimRaw = ssim(raw, best, still.width, still.height), ssimFirst = ssim(first, best, still.width, still.height);
	const double ssimLast = ssim(last, best, still.width, still.height);
	const double flicker = meanDifference(last, before), rawFlicker = meanDifference(raw, f.run(gpu, still, g, one, nullptr, out));
	// Moving: a pan of 3 cm a frame, against the reference at the end.
	View moving = still;
	std::vector<float> panned;
	for (unsigned frame = 0; frame <= kRtaoHistoryFrames; ++frame) {
		View previous = moving;
		moving.eye = still.eye + still.right * (0.03f * static_cast<float>(frame));
		one.frame = 100 + frame;
		const RtDenoiseUniforms d = rtDenoiseUniforms(moving, 0, 0, frame ? &previous : nullptr, 0, 0);
		panned = f.run(gpu, moving, renderGBuffer(t.scene, moving), one, &d, out);
	}
	const double ssimPanned = ssim(panned, reference(moving, renderGBuffer(t.scene, moving)), still.width, still.height);
	std::fprintf(stderr,
		"  SSIM against 256 rays: 1 ray %.3f, denoised first frame %.3f, after %u frames %.3f, panning %.3f; "
		"frame to frame %.4f (raw %.4f)\n",
		ssimRaw, ssimFirst, kRtaoHistoryFrames + 1, ssimLast, ssimPanned, flicker, rawFlicker);
	CHECK(ssimFirst > ssimRaw);
	CHECK(ssimLast > 0.9);
	CHECK(ssimPanned > 0.85);
	CHECK(flicker < 0.2 * rawFlicker);
	SDL_ReleaseGPUTexture(f.device, out);
}

// enhanced.rtaoHistory 1: the adaptive history converges as the old one
// does with the camera still and moving, and a camera cut starts it over:
// the first frame after the cut is the one a fresh history gives.
TEST(RayTracing_GpuAdaptiveHistory)
{
	GpuFixture f;
	if (!f.device) return;
	const TestScene t = cityBlockScene();
	const View a = withSize(t.views[0], 200, 112), b = withSize(t.views[1], 200, 112);
	View panned = a, turned = a;
	panned.eye = a.eye + a.right * 0.15f;
	turned.forward = normalize(a.forward + a.right * 0.05f);
	CHECK(rtaoCameraCut(a, b));
	CHECK(!rtaoCameraCut(a, panned));
	CHECK(!rtaoCameraCut(a, turned));
	AoSettings many;
	many.rays = 256;
	const GBuffer ga = renderGBuffer(t.scene, a), gb = renderGBuffer(t.scene, b);
	const std::vector<float> best = rtao(t.scene, a, ga, many).ao;
	double still[2] {}, moving[2] {}, flicker[2] {};
	std::vector<float> afterCut[2], fresh;
	for (int adaptive = 0; adaptive < 2; ++adaptive) {
		RtGpu gpu(f.device);
		CHECK(gpu.upload(t.scene));
		SDL_GPUTexture* out = gpu.createAoTarget(a.width, a.height);
		AoSettings one;
		std::vector<float> last, before;
		for (unsigned frame = 0; frame <= kRtaoHistoryFrames + 1; ++frame) {
			one.frame = frame;
			const RtDenoiseUniforms d = rtDenoiseUniforms(a, 0, 0, frame ? &a : nullptr, 0, 0, adaptive != 0);
			before = last;
			last = f.run(gpu, a, ga, one, &d, out);
		}
		still[adaptive] = ssim(last, best, a.width, a.height);
		flicker[adaptive] = meanDifference(last, before);
		one.frame = 50;
		const RtDenoiseUniforms cut = rtDenoiseUniforms(b, 0, 0, &a, 0, 0, adaptive != 0);
		afterCut[adaptive] = f.run(gpu, b, gb, one, &cut, out);
		View view = a;
		std::vector<float> pan;
		for (unsigned frame = 0; frame <= kRtaoHistoryFrames; ++frame) {
			const View previous = view;
			view.eye = a.eye + a.right * (0.03f * static_cast<float>(frame));
			one.frame = 100 + frame;
			const RtDenoiseUniforms d = rtDenoiseUniforms(view, 0, 0, frame ? &previous : nullptr, 0, 0, adaptive != 0);
			pan = f.run(gpu, view, renderGBuffer(t.scene, view), one, &d, out);
		}
		moving[adaptive] = ssim(pan, rtao(t.scene, view, renderGBuffer(t.scene, view), many).ao, a.width, a.height);
		SDL_ReleaseGPUTexture(f.device, out);
	}
	{
		RtGpu gpu(f.device);
		CHECK(gpu.upload(t.scene));
		SDL_GPUTexture* out = gpu.createAoTarget(b.width, b.height);
		AoSettings one;
		one.frame = 50;
		const RtDenoiseUniforms d = rtDenoiseUniforms(b, 0, 0, nullptr, 0, 0, true);
		fresh = f.run(gpu, b, gb, one, &d, out);
		SDL_ReleaseGPUTexture(f.device, out);
	}
	std::fprintf(stderr,
		"  SSIM against 256 rays, old / adaptive history: still %.4f / %.4f, panning %.4f / %.4f; frame to frame "
		"%.4f / %.4f; after a cut, off a fresh start by %.4f / %.4f\n",
		still[0], still[1], moving[0], moving[1], flicker[0], flicker[1], meanDifference(afterCut[0], fresh),
		meanDifference(afterCut[1], fresh));
	CHECK(still[1] > still[0] - 0.005);
	CHECK(moving[1] > moving[0] - 0.005);
	CHECK(flicker[1] < 1.5 * flicker[0] + 1e-4);
	CHECK(meanDifference(afterCut[1], fresh) < 1e-5);
}

// The motion vectors (enhanced.rtaoMotion 1): with the camera's motion
// alone they land where the camera-only reprojection does, at full and at
// half size (the half grid's texels from the full uv); with a ball rolling
// in front of a still camera (in the G-buffer, not in the BVH: a vehicle to
// RTAO) it keeps its own history, where the camera alone hands it another
// point's or starts over.
TEST(RayTracing_GpuMotionVectors)
{
	GpuFixture f;
	if (!f.device) return;
	const TestScene t = cityBlockScene();
	const View a = withSize(t.views[0], 200, 112);
	AoSettings one;
	// The camera panning 3 cm a frame, full size: camera-only, then by motion.
	std::vector<float> pan[2];
	for (int byMotion = 0; byMotion < 2; ++byMotion) {
		RtGpu gpu(f.device);
		CHECK(gpu.upload(t.scene));
		SDL_GPUTexture* out = gpu.createAoTarget(a.width, a.height);
		View view = a;
		for (unsigned frame = 0; frame <= 12; ++frame) {
			const View previous = view;
			view.eye = a.eye + a.right * (0.03f * static_cast<float>(frame));
			one.frame = frame;
			const GBuffer g = renderGBuffer(t.scene, view);
			const GBuffer m = motionVectors(view, g, previous);
			RtDenoiseUniforms d = rtDenoiseUniforms(view, 0, 0, frame ? &previous : nullptr, 0, 0);
			rtaoMotionVectors(d, a.width, a.height, 1, 0, 0, 0, 0);
			pan[byMotion] = f.run(gpu, view, g, one, &d, out, byMotion ? &m : nullptr);
			CHECK(gpu.executed().motion == (byMotion != 0));
		}
		SDL_ReleaseGPUTexture(f.device, out);
	}
	// The same at half size, through RtHalfRes.
	std::vector<float> halfPan[2];
	for (int byMotion = 0; byMotion < 2; ++byMotion) {
		RtGpu gpu(f.device);
		RtHalfRes half(f.device);
		CHECK(gpu.upload(t.scene) && half.ensure(a.width, a.height));
		SDL_GPUTexture* out = gpu.createAoTarget(a.width, a.height);
		View view = a;
		for (unsigned frame = 0; frame <= 12; ++frame) {
			const View previous = view;
			view.eye = a.eye + a.right * (0.03f * static_cast<float>(frame));
			one.frame = frame;
			const GBuffer g = renderGBuffer(t.scene, view);
			const GBuffer m = motionVectors(view, g, previous);
			const HalfGrid grid = halfGrid(view, 0, 0), previousGrid = halfGrid(previous, 0, 0);
			RtDenoiseUniforms d = rtDenoiseUniforms(grid.view, grid.jitterX, grid.jitterY, frame ? &previousGrid.view : nullptr,
				previousGrid.jitterX, previousGrid.jitterY);
			rtaoMotionVectors(d, a.width, a.height, 2, 0, 0, 0, 0);
			SDL_GPUTexture* normalDepth = uploadGBuffer(f.device, g);
			SDL_GPUTexture* motion = byMotion ? uploadGBuffer(f.device, m) : nullptr;
			SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(f.device);
			CHECK(half.downsample(commands, normalDepth, f.point));
			CHECK(gpu.dispatch(commands, half.normalDepth(), f.point, half.ao(),
				rtaoUniforms(grid.view, one, nullptr, gpu.tlasNodes(), grid.jitterX, grid.jitterY), &d, motion));
			CHECK(half.upsample(commands, normalDepth, f.point, half.ao(), out, view, 0, 0));
			CHECK(submitAndWaitMs(f.device, commands) >= 0);
			halfPan[byMotion] = downloadR32(f.device, out, a.width, a.height);
			SDL_ReleaseGPUTexture(f.device, normalDepth);
			if (motion) {
				SDL_ReleaseGPUTexture(f.device, motion);
			}
		}
		SDL_ReleaseGPUTexture(f.device, out);
	}
	// A ball 1 m across rolling over open ground 12 cm a frame, the camera
	// still: its AO (the ground's contact shadow) rides with it.
	Scene::Builder builder;
	builder.addInstance(builder.addMesh(boxMesh({-20, -1, -5}, {20, 0, 40})), Mat4 {});
	const Scene ground = builder.build();
	const View g0 = withSize(View::lookAt({0, 1.6f, -1}, {0, 0.4f, 5}, 1.0f, 1, 1), 200, 112);
	const auto sphereAt = [&](unsigned frame) {
		return Sphere {{-1.5f + 0.12f * static_cast<float>(frame), 0.5f, 5}, 0.5f};
	};
	constexpr unsigned kSphereFrames = 24;
	AoSettings many;
	many.rays = 256;
	double onSphere[2] {}, whole[2] {};
	size_t sphereTexels = 0;
	for (int byMotion = 0; byMotion < 2; ++byMotion) {
		RtGpu gpu(f.device);
		CHECK(gpu.upload(ground));
		SDL_GPUTexture* out = gpu.createAoTarget(g0.width, g0.height);
		double error = 0, ssims = 0;
		size_t n = 0, frames = 0;
		for (unsigned frame = 0; frame <= kSphereFrames; ++frame) {
			const Sphere now = sphereAt(frame), before = sphereAt(frame ? frame - 1 : 0);
			const GBuffer g = renderGBuffer(ground, g0, nullptr, &now);
			const GBuffer m = motionVectors(g0, g, g0, &now, &before);
			one.frame = 200 + frame;
			RtDenoiseUniforms d = rtDenoiseUniforms(g0, 0, 0, frame ? &g0 : nullptr, 0, 0);
			rtaoMotionVectors(d, g0.width, g0.height, 1, 0, 0, 0, 0);
			const std::vector<float> got = f.run(gpu, g0, g, one, &d, out, byMotion ? &m : nullptr);
			if (frame < 6) {
				continue; // a history first
			}
			const std::vector<float> best = rtao(ground, g0, g, many).ao;
			ssims += ssim(got, best, g0.width, g0.height);
			++frames;
			for (size_t i = 0; i < got.size(); ++i) {
				const uint32_t x = static_cast<uint32_t>(i % g0.width), y = static_cast<uint32_t>(i / g0.width);
				const Vec3f p = g0.toWorld(g0.viewPosition(x + 0.5f, y + 0.5f, g.texels[i][3]));
				const Vec3f off = p - now.centre;
				if (dot(off, off) < now.radius * now.radius * 1.01f) {
					error += std::fabs(got[i] - best[i]);
					++n;
				}
			}
		}
		onSphere[byMotion] = n ? error / static_cast<double>(n) : 1.0;
		whole[byMotion] = frames ? ssims / static_cast<double>(frames) : 0;
		sphereTexels = n / std::max<size_t>(frames, 1);
		SDL_ReleaseGPUTexture(f.device, out);
	}
	std::fprintf(stderr,
		"  by camera / by motion: panning, full size, off each other by %.5f, half size %.5f; sphere crossing, SSIM "
		"%.4f / %.4f, its %zu px a frame off 256 rays by %.4f / %.4f\n",
		meanDifference(pan[0], pan[1]), meanDifference(halfPan[0], halfPan[1]), whole[0], whole[1], sphereTexels,
		onSphere[0], onSphere[1]);
	CHECK(meanDifference(pan[0], pan[1]) < 2e-3);
	CHECK(meanDifference(halfPan[0], halfPan[1]) < 2e-3);
	CHECK(sphereTexels > 150);
	CHECK(onSphere[1] < onSphere[0]);
	CHECK(whole[1] >= whole[0] - 0.002);
}

// The game's GTAO pass on the GPU (rtbench's baseline) as the CPU port of
// gtao.frag computes it, and a dispatch reports what it ran: BMA when it
// was asked for, plain RTAO when not.
TEST(RayTracing_GpuGtaoAndExecutedModes)
{
	GpuFixture f;
	if (!f.device) return;
	const TestScene t = cityBlockScene();
	const View view = withSize(t.views[0], 160, 96);
	const GBuffer g = renderGBuffer(t.scene, view);
	GtaoGpu pass(f.device);
	CHECK(pass.ready());
	SDL_GPUTexture* normalDepth = uploadGBuffer(f.device, g);
	SDL_GPUTexture* target = pass.createTarget(view.width, view.height);
	SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(f.device);
	CHECK(pass.record(commands, normalDepth, f.point, target, view, 3));
	CHECK(submitAndWaitMs(f.device, commands) >= 0);
	const std::vector<float> got = downloadR8(f.device, target, view.width, view.height);
	const std::vector<float> cpu = gtao(view, g, 3);
	size_t differ = 0, occluded = 0;
	for (size_t i = 0; i < got.size() && i < cpu.size(); ++i) {
		differ += std::fabs(got[i] - cpu[i]) > 2.0f / 255.0f ? 1 : 0;
		occluded += cpu[i] < 0.9f ? 1 : 0;
	}
	std::fprintf(stderr, "  GTAO: %zu of %zu pixels differ from the CPU port by more than 2/255, %zu occluded\n", differ,
		got.size(), occluded);
	CHECK(got.size() == cpu.size());
	CHECK(occluded > got.size() / 50);
	CHECK(differ <= got.size() / 100);
	SDL_ReleaseGPUTexture(f.device, target);

	RtGpu gpu(f.device);
	CHECK(gpu.upload(t.scene));
	SDL_GPUTexture* out = gpu.createAoTarget(view.width, view.height);
	AoSettings settings;
	const BmaSettings bma {8, 0.85f, false, BmaSettings::Sample::AoRay};
	// The game's BMA samples with camera rays and runs denoised.
	BmaSettings camera = bma;
	camera.sample = BmaSettings::Sample::CameraRay;
	const RtDenoiseUniforms denoise = rtDenoiseUniforms(view, 0, 0, nullptr, 0, 0);
	const struct {
		const BmaSettings* bma;
		const RtDenoiseUniforms* denoise;
	} modes[] = {{nullptr, nullptr}, {&bma, nullptr}, {nullptr, &denoise}, {&camera, &denoise}};
	for (const auto& mode : modes) {
		commands = SDL_AcquireGPUCommandBuffer(f.device);
		CHECK(gpu.dispatch(commands, normalDepth, f.point, out, rtaoUniforms(view, settings, mode.bma, gpu.tlasNodes()),
			mode.denoise));
		CHECK(submitAndWaitMs(f.device, commands) >= 0);
		CHECK(gpu.executed().traced);
		CHECK(gpu.executed().bma == (mode.bma != nullptr));
		CHECK(gpu.executed().denoised == (mode.denoise != nullptr));
	}
	SDL_ReleaseGPUTexture(f.device, out);
	SDL_ReleaseGPUTexture(f.device, normalDepth);
}

// enhanced.rtaoResolutionScale 0.5's grid: each half texel's centre, through
// halfGrid's scales and jitter, lands where full pixel (2x, 2y)'s does (as
// rt_ao.glsl turns a texel into a view-space position), odd sizes too.
TEST(RayTracing_HalfGridMapsToFullPixels)
{
	const uint32_t sizes[][2] = {{1920, 1080}, {1919, 1081}, {7, 5}};
	for (const auto& size : sizes) {
		View full;
		full.width = size[0];
		full.height = size[1];
		full.xScale = 0.9f;
		full.yScale = 1.6f;
		const float jitterX = 0.37f / static_cast<float>(size[0]), jitterY = -0.21f / static_cast<float>(size[1]);
		const HalfGrid h = halfGrid(full, jitterX, jitterY);
		CHECK(h.view.width == (size[0] + 1) / 2 && h.view.height == (size[1] + 1) / 2);
		const auto at = [](const View& v, float jx, float jy, float x, float y) {
			const float ndcX = (x + 0.5f) * 2.0f / static_cast<float>(v.width) - 1.0f - jx;
			const float ndcY = 1.0f - (y + 0.5f) * 2.0f / static_cast<float>(v.height) - jy;
			return std::pair<float, float>(ndcX / v.xScale, ndcY / v.yScale);
		};
		float worst = 0;
		for (uint32_t y = 0; y < h.view.height; y += std::max<uint32_t>(h.view.height / 7, 1)) {
			for (uint32_t x = 0; x < h.view.width; x += std::max<uint32_t>(h.view.width / 7, 1)) {
				const auto a = at(h.view, h.jitterX, h.jitterY, static_cast<float>(x), static_cast<float>(y));
				const auto b = at(full, jitterX, jitterY, static_cast<float>(2 * x), static_cast<float>(2 * y));
				worst = std::max({worst, std::fabs(a.first - b.first), std::fabs(a.second - b.second)});
			}
		}
		CHECK(worst < 1e-5f);
	}
}

// Half-resolution RTAO (RtHalfRes): the G-buffer down, one ray a texel
// traced and denoised on the half grid, then upsampled by depth and normal
// to the full size; after the history fills, near the full-size result
// against 256 rays, and sky pixels left unoccluded.
TEST(RayTracing_GpuHalfResolution)
{
	GpuFixture f;
	if (!f.device) return;
	RtGpu gpu(f.device), fullGpu(f.device);
	RtHalfRes half(f.device);
	CHECK(gpu.ready() && fullGpu.ready() && half.ready());
	const TestScene t = cityBlockScene();
	CHECK(gpu.upload(t.scene) && fullGpu.upload(t.scene));
	const View view = withSize(t.views[0], 200, 112);
	CHECK(half.bytes() == 0); // nothing until ensure
	CHECK(half.ensure(view.width, view.height));
	CHECK(half.width() == 100 && half.height() == 56 && half.bytes() > 0);
	const GBuffer g = renderGBuffer(t.scene, view);
	AoSettings many;
	many.rays = 256;
	const std::vector<float> best = rtao(t.scene, view, g, many).ao;
	SDL_GPUTexture* out = gpu.createAoTarget(view.width, view.height);
	SDL_GPUTexture* fullOut = fullGpu.createAoTarget(view.width, view.height);
	SDL_GPUTexture* normalDepth = uploadGBuffer(f.device, g);
	const HalfGrid grid = halfGrid(view, 0, 0);
	AoSettings one;
	std::vector<float> halfAo, fullAo;
	for (unsigned frame = 0; frame <= kRtaoHistoryFrames; ++frame) {
		one.frame = frame;
		const RtDenoiseUniforms d = rtDenoiseUniforms(grid.view, grid.jitterX, grid.jitterY,
			frame ? &grid.view : nullptr, grid.jitterX, grid.jitterY);
		SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(f.device);
		CHECK(half.downsample(commands, normalDepth, f.point));
		CHECK(gpu.dispatch(commands, half.normalDepth(), f.point, half.ao(),
			rtaoUniforms(grid.view, one, nullptr, gpu.tlasNodes(), grid.jitterX, grid.jitterY), &d));
		CHECK(gpu.executed().traced && gpu.executed().denoised);
		CHECK(half.upsample(commands, normalDepth, f.point, half.ao(), out, view, 0, 0));
		CHECK(submitAndWaitMs(f.device, commands) >= 0);
		const RtDenoiseUniforms df = rtDenoiseUniforms(view, 0, 0, frame ? &view : nullptr, 0, 0);
		fullAo = f.run(fullGpu, view, g, one, &df, fullOut);
	}
	halfAo = downloadR32(f.device, out, view.width, view.height);
	const double ssimHalf = ssim(halfAo, best, view.width, view.height);
	const double ssimFull = ssim(fullAo, best, view.width, view.height);
	size_t sky = 0, skyOpen = 0;
	for (size_t i = 0; i < halfAo.size(); ++i) {
		if (g.texels[i][3] >= view.farPlane * 0.98f) {
			++sky;
			skyOpen += halfAo[i] > 0.999f ? 1 : 0;
		}
	}
	std::fprintf(stderr, "  SSIM against 256 rays after %u frames: half %.3f, full %.3f; %zu sky px\n",
		kRtaoHistoryFrames + 1, ssimHalf, ssimFull, sky);
	// At this size the half grid is 100 x 56: edges thinner than two pixels
	// go; rtbench measures it at the game's sizes.
	CHECK(ssimHalf > 0.85);
	CHECK(ssimHalf > ssimFull - 0.12);
	CHECK(skyOpen == sky);
	SDL_ReleaseGPUTexture(f.device, normalDepth);
	SDL_ReleaseGPUTexture(f.device, out);
	SDL_ReleaseGPUTexture(f.device, fullOut);
}

// Moving objects on the GPU (rt_trace.glsl's second root, RtGpu::updateDynamic):
// a room filled by DynamicTlas each frame gives the AO of the same objects
// placed static, and of the CPU reference, frame after frame as they move
// (refitted, then rebuilt), with BMA's exact mode too. The static upload
// isn't redone.
TEST(RayTracing_GpuDynamicTlas)
{
	GpuFixture f;
	if (!f.device) return;
	RtGpu gpu(f.device);
	CHECK(gpu.ready());
	const std::shared_ptr<const Blas> ground = buildBlas(boxMesh({-20, -1, -5}, {20, 0, 40}, 4));
	const std::shared_ptr<const Blas> block = buildBlas(boxMesh({-1, 0, -1}, {1, 2, 1}, 2));
	const std::shared_ptr<const Blas> ball = buildBlas(sphereMesh(1, 8, 12));
	const auto build = [&](const std::vector<DynamicInstance>& placed, bool room) {
		Scene::Builder b;
		const uint32_t g = b.addBlas(ground);
		const uint32_t k = b.addBlas(block, room);
		b.addBlas(ball, room);
		b.addInstance(g, Mat4 {});
		b.addInstance(k, Mat4::translation({-6, 0, 14}));
		b.addInstance(k, Mat4::translation({5, 0, 20}));
		for (const DynamicInstance& o : placed) {
			b.addInstance(o.mesh, o.world);
		}
		if (room) {
			b.reserveDynamic(32);
		}
		return b.build();
	};
	Scene scene = build({}, true);
	CHECK(gpu.upload(scene) && gpu.hasScene());
	DynamicTlas dynamic;
	const View view = withSize(View::lookAt({0, 6, -4}, {0, 0, 16}, 1.1f, 1, 1), 160, 96);
	SDL_GPUTexture* out = gpu.createAoTarget(view.width, view.height);
	RtGpu reference(f.device);
	BmaSettings exactAo;
	for (int frame = 0; frame < 4; ++frame) {
		// Eight objects: blocks and balls about the ground; frame 3 swaps one.
		std::vector<DynamicInstance> objects;
		for (int i = 0; i < 8; ++i) {
			const float x = -8 + 2.3f * static_cast<float>(i) + 0.4f * static_cast<float>(frame);
			const float z = 8 + 3.0f * static_cast<float>(i % 4) + 0.3f * static_cast<float>(frame);
			const uint32_t mesh = (frame == 3 && i == 0) || i % 2 == 1 ? 2u : 1u;
			objects.push_back({mesh, Mat4::yawPitchRoll(static_cast<float>(20 * i + 9 * frame), 0, 0) *
					Mat4::translation({x, mesh == 2 ? 1.0f : 0.0f, z})});
		}
		const DynamicStats stats = dynamic.update(scene, objects);
		CHECK(stats.placed == 8);
		if (frame == 1 || frame == 2) CHECK(!stats.rebuilt);
		if (frame == 3) CHECK(stats.rebuilt);
		const Scene placed = build(objects, false);
		CHECK(reference.upload(placed));
		const GBuffer g = renderGBuffer(placed, view);
		for (const BmaSettings* bma : {static_cast<const BmaSettings*>(nullptr), static_cast<const BmaSettings*>(&exactAo)}) {
			AoSettings settings;
			settings.rays = 2;
			settings.frame = 7 + frame;
			const AoResult cpu = rtao(scene, view, g, settings, bma);
			SDL_GPUTexture* normalDepth = uploadGBuffer(f.device, g);
			SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(f.device);
			uint32_t bytes = 0;
			CHECK(gpu.updateDynamic(commands, scene, &bytes));
			CHECK(bytes > 0 && bytes <= 32 * 128);
			CHECK(gpu.dispatch(commands, normalDepth, f.point, out, rtaoUniforms(view, settings, bma, gpu.tlasNodes())));
			CHECK(submitAndWaitMs(f.device, commands) >= 0);
			const std::vector<float> got = downloadR32(f.device, out, view.width, view.height);
			commands = SDL_AcquireGPUCommandBuffer(f.device);
			CHECK(reference.dispatch(commands, normalDepth, f.point, out, rtaoUniforms(view, settings, bma, reference.tlasNodes())));
			CHECK(submitAndWaitMs(f.device, commands) >= 0);
			const std::vector<float> want = downloadR32(f.device, out, view.width, view.height);
			SDL_ReleaseGPUTexture(f.device, normalDepth);
			size_t differCpu = 0, differStatic = 0, occluded = 0;
			for (size_t i = 0; i < got.size() && i < cpu.ao.size(); ++i) {
				differCpu += std::fabs(got[i] - cpu.ao[i]) > 1e-3f ? 1 : 0;
				differStatic += std::fabs(got[i] - want[i]) > 1e-3f ? 1 : 0;
				occluded += cpu.ao[i] < 0.95f ? 1 : 0;
			}
			if (std::getenv("BF2142_RT_VERBOSE") || differCpu > got.size() / 500 || differStatic > got.size() / 500) {
				std::fprintf(stderr, "  frame %d, bma %s: %zu (CPU), %zu (static) of %zu differ, %zu occluded, %u bytes\n", frame,
					bma ? "exact" : "off", differCpu, differStatic, got.size(), occluded, bytes);
			}
			CHECK(got.size() == cpu.ao.size());
			CHECK(occluded > got.size() / 50); // the moving objects shade the ground
			CHECK(differCpu <= got.size() / 500);
			CHECK(differStatic <= got.size() / 500);
		}
	}
	// None moving: the static AO alone.
	dynamic.update(scene, {});
	SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(f.device);
	CHECK(gpu.updateDynamic(commands, scene));
	CHECK(submitAndWaitMs(f.device, commands) >= 0);
	const Scene alone = build({}, false);
	const GBuffer g = renderGBuffer(alone, view);
	AoSettings settings;
	settings.rays = 2;
	const AoResult cpu = rtao(alone, view, g, settings);
	const std::vector<float> got = f.run(gpu, view, g, settings, nullptr, out);
	size_t differ = 0;
	for (size_t i = 0; i < got.size() && i < cpu.ao.size(); ++i) differ += std::fabs(got[i] - cpu.ao[i]) > 1e-3f ? 1 : 0;
	CHECK(differ <= got.size() / 500);
	SDL_ReleaseGPUTexture(f.device, out);
}

// Soldiers on the GPU (rt_skin.comp, RtGpu::deform): a workgroup per soldier
// skins its triangles into the deformable room and refits the model's tree
// level by level; the TLAS takes the bones' box from the CPU. The AO matches
// the CPU reference over the same BLASes (deformBlas's) placed static, frame
// after frame as they walk, beside a rigid moving ball, with BMA's exact
// mode too. The model's topology goes up once; each frame copies only the
// palettes and the jobs.
TEST(RayTracing_GpuSkinnedMatchesCpu)
{
	GpuFixture f;
	if (!f.device) return;
	RtGpu gpu(f.device);
	CHECK(gpu.ready());
	const TestSoldier soldier = testSoldier();
	const std::shared_ptr<const DeformTopology> topology = buildDeformTopology(soldier.mesh);
	const uint32_t triangles = static_cast<uint32_t>(topology->leafTriangles.size());
	const std::shared_ptr<const Blas> ground = buildBlas(boxMesh({-10, -1, -4}, {10, 0, 14}, 4));
	const std::shared_ptr<const Blas> wall = buildBlas(boxMesh({-6, 0, 8}, {6, 3, 9}, 2));
	const std::shared_ptr<const Blas> ball = buildBlas(sphereMesh(0.5f, 6, 10));
	Scene::Builder b;
	b.addInstance(b.addBlas(ground), Mat4 {});
	b.addInstance(b.addBlas(wall), Mat4 {});
	const uint32_t ballMesh = b.addBlas(ball, true);
	b.reserveDynamic(16);
	b.reserveDeformable(triangles * 6);
	Scene scene = b.build();
	CHECK(gpu.upload(scene) && gpu.hasScene());
	scene.dropStaticTriangles();
	DynamicTlas dynamic;
	const View view = withSize(View::lookAt({0, 2.2f, -3}, {0, 0.8f, 5}, 1.1f, 1, 1), 160, 96);
	SDL_GPUTexture* out = gpu.createAoTarget(view.width, view.height);
	RtGpu reference(f.device);
	BmaSettings exactAo;
	uint32_t topologyBytes = 0;
	for (int frame = 0; frame < 3; ++frame) {
		scene.clearDeformable();
		std::vector<DynamicInstance> objects;
		std::vector<DeformJob> jobs;
		std::vector<Mat4> palette;
		Scene::Builder rb;
		rb.addInstance(rb.addBlas(ground), Mat4 {});
		rb.addInstance(rb.addBlas(wall), Mat4 {});
		for (int i = 0; i < 6; ++i) {
			const std::vector<Mat4> pose =
				testSoldierPose(soldier, 0.15f * static_cast<float>(frame) + 0.27f * static_cast<float>(i));
			DeformJob job;
			job.topology = topology;
			job.paletteFirst = static_cast<uint32_t>(palette.size());
			CHECK(scene.allocateDeformable(static_cast<uint32_t>(topology->nodes.size()), triangles, job.nodeBase,
				job.triangleBase));
			palette.insert(palette.end(), pose.begin(), pose.end());
			jobs.push_back(job);
			DynamicInstance o;
			o.root = job.nodeBase;
			o.bounds = posedBounds(*topology, pose);
			o.world = Mat4::yawPitchRoll(25.0f * static_cast<float>(i) - 60.0f, 0, 0) *
				Mat4::translation({-5.0f + 2.0f * static_cast<float>(i), 0, 3.0f + 0.4f * static_cast<float>(i % 3) +
					0.2f * static_cast<float>(frame)});
			o.key = 1 + static_cast<uint64_t>(i);
			objects.push_back(o);
			Blas deformed;
			deformBlas(*topology, pose, deformed);
			rb.addInstance(rb.addBlas(std::make_shared<Blas>(std::move(deformed))), o.world);
		}
		// No more room: a seventh soldier is refused.
		uint32_t nodeBase = 0, triangleBase = 0;
		CHECK(!scene.allocateDeformable(static_cast<uint32_t>(topology->nodes.size()), triangles, nodeBase, triangleBase));
		const Mat4 ballAt = Mat4::translation({1.0f - 0.3f * static_cast<float>(frame), 0.5f, 1.5f});
		DynamicInstance moving;
		moving.mesh = ballMesh;
		moving.world = ballAt;
		moving.key = 100;
		objects.push_back(moving);
		rb.addInstance(rb.addBlas(ball), ballAt);
		CHECK(dynamic.update(scene, objects).placed == 7);
		CHECK(!scene.deformedOnCpu);
		const Scene placed = rb.build();
		CHECK(reference.upload(placed));
		const GBuffer g = renderGBuffer(placed, view);
		for (const BmaSettings* bma : {static_cast<const BmaSettings*>(nullptr), static_cast<const BmaSettings*>(&exactAo)}) {
			AoSettings settings;
			settings.rays = 2;
			settings.frame = 3 + frame;
			const AoResult cpu = rtao(placed, view, g, settings, bma);
			SDL_GPUTexture* normalDepth = uploadGBuffer(f.device, g);
			SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(f.device);
			uint32_t bytes = 0;
			DeformGpuStats stats;
			CHECK(gpu.updateDynamic(commands, scene, &bytes));
			CHECK(gpu.deform(commands, jobs, palette, &stats));
			CHECK(stats.jobs == 6);
			CHECK(stats.frameBytes == palette.size() * 48 + jobs.size() * 64);
			topologyBytes += stats.topologyBytes;
			CHECK(bytes <= 16 * 128); // the TLAS room alone: no triangles from the CPU
			CHECK(gpu.dispatch(commands, normalDepth, f.point, out, rtaoUniforms(view, settings, bma, gpu.tlasNodes())));
			CHECK(submitAndWaitMs(f.device, commands) >= 0);
			const std::vector<float> got = downloadR32(f.device, out, view.width, view.height);
			commands = SDL_AcquireGPUCommandBuffer(f.device);
			CHECK(reference.dispatch(commands, normalDepth, f.point, out,
				rtaoUniforms(view, settings, bma, reference.tlasNodes())));
			CHECK(submitAndWaitMs(f.device, commands) >= 0);
			const std::vector<float> want = downloadR32(f.device, out, view.width, view.height);
			SDL_ReleaseGPUTexture(f.device, normalDepth);
			size_t differCpu = 0, differStatic = 0, occluded = 0;
			for (size_t i = 0; i < got.size() && i < cpu.ao.size(); ++i) {
				differCpu += std::fabs(got[i] - cpu.ao[i]) > 1e-3f ? 1 : 0;
				differStatic += std::fabs(got[i] - want[i]) > 1e-3f ? 1 : 0;
				occluded += cpu.ao[i] < 0.95f ? 1 : 0;
			}
			if (std::getenv("BF2142_RT_VERBOSE") || differCpu > got.size() / 500 || differStatic > got.size() / 500) {
				std::fprintf(stderr, "  frame %d, bma %s: %zu (CPU), %zu (static) of %zu differ, %zu occluded, %u + %u bytes\n",
					frame, bma ? "exact" : "off", differCpu, differStatic, got.size(), occluded, bytes, stats.frameBytes);
			}
			CHECK(got.size() == cpu.ao.size());
			CHECK(occluded > got.size() / 50);
			CHECK(differCpu <= got.size() / 500);
			CHECK(differStatic <= got.size() / 500);
		}
	}
	CHECK(topologyBytes > 0); // once, the first frame
	gpu.releaseDeform();
	SDL_ReleaseGPUTexture(f.device, out);
}

// enhanced.rtaoCull: soldiers none of whose AO rays can reach a surface in
// view (behind the wall, off screen) are not skinned and every ray leaves
// them at the root, and the AO is still the CPU's with every soldier placed.
// A soldier in view whose reach is forced empty changes the AO: the cull
// does take effect on the GPU.
TEST(RayTracing_GpuSkinnedCullMatchesCpu)
{
	GpuFixture f;
	if (!f.device) return;
	RtGpu gpu(f.device);
	CHECK(gpu.ready());
	const TestSoldier soldier = testSoldier();
	const std::shared_ptr<const DeformTopology> topology = buildDeformTopology(soldier.mesh);
	const uint32_t triangles = static_cast<uint32_t>(topology->leafTriangles.size());
	const std::shared_ptr<const Blas> ground = buildBlas(boxMesh({-24, -1, -4}, {24, 0, 16}, 4));
	const std::shared_ptr<const Blas> wall = buildBlas(boxMesh({-8, 0, 8}, {8, 3, 9}, 2));
	Scene::Builder b;
	b.addInstance(b.addBlas(ground), Mat4 {});
	b.addInstance(b.addBlas(wall), Mat4 {});
	b.reserveDynamic(16);
	b.reserveDeformable(triangles * 6);
	Scene scene = b.build();
	CHECK(gpu.upload(scene) && gpu.hasScene());
	scene.dropStaticTriangles();
	DynamicTlas dynamic;
	const View view = withSize(View::lookAt({0, 2.2f, -3}, {0, 0.8f, 5}, 1.1f, 1, 1), 160, 96);
	SDL_GPUTexture* out = gpu.createAoTarget(view.width, view.height);
	// Three in view, two behind the wall, one beside the camera out of view.
	const Vec3f at[6] = {{-3, 0, 3}, {0, 0, 4}, {3, 0, 3.5f}, {-1.5f, 0, 12.5f}, {2, 0, 13}, {-14, 0, 2}};
	const bool kept[6] = {true, true, true, false, false, false};
	scene.clearDeformable();
	std::vector<DynamicInstance> objects;
	std::vector<DeformJob> jobs;
	std::vector<Mat4> palette;
	Scene::Builder rb;
	rb.addInstance(rb.addBlas(ground), Mat4 {});
	rb.addInstance(rb.addBlas(wall), Mat4 {});
	for (int i = 0; i < 6; ++i) {
		const std::vector<Mat4> pose = testSoldierPose(soldier, 0.31f * static_cast<float>(i));
		DeformJob job;
		job.topology = topology;
		job.paletteFirst = static_cast<uint32_t>(palette.size());
		CHECK(scene.allocateDeformable(static_cast<uint32_t>(topology->nodes.size()), triangles, job.nodeBase,
			job.triangleBase));
		palette.insert(palette.end(), pose.begin(), pose.end());
		DynamicInstance o;
		o.root = job.nodeBase;
		o.bounds = posedBounds(*topology, pose);
		o.world = Mat4::yawPitchRoll(30.0f * static_cast<float>(i), 0, 0) * Mat4::translation(at[i]);
		o.key = 1 + static_cast<uint64_t>(i);
		job.reach = surfaceReach(view, placedBox(o.bounds, o.world), 1.5f);
		jobs.push_back(job);
		objects.push_back(o);
		Blas deformed;
		deformBlas(*topology, pose, deformed);
		rb.addInstance(rb.addBlas(std::make_shared<Blas>(std::move(deformed))), o.world);
	}
	CHECK(dynamic.update(scene, objects).placed == 6);
	const Scene placed = rb.build();
	const GBuffer g = renderGBuffer(placed, view);
	for (int i = 0; i < 6; ++i) {
		for (uint32_t step : {1u, 2u}) {
			const bool reached = surfaceInReach(g, jobs[static_cast<size_t>(i)].reach, step);
			if (reached != kept[i]) {
				std::fprintf(stderr, "  soldier %d, step %u: %s\n", i, step, reached ? "kept" : "culled");
			}
			CHECK(reached == kept[i]);
		}
	}
	AoSettings settings;
	settings.rays = 2;
	settings.frame = 5;
	const AoResult cpu = rtao(placed, view, g, settings, nullptr);
	SDL_GPUTexture* normalDepth = uploadGBuffer(f.device, g);
	DeformCull cull;
	cull.normalDepth = normalDepth;
	cull.sampler = f.point;
	const auto traced = [&](const std::vector<DeformJob>& list) {
		SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(f.device);
		DeformGpuStats stats;
		CHECK(gpu.updateDynamic(commands, scene, nullptr));
		CHECK(gpu.deform(commands, list, palette, &stats, &cull));
		CHECK(stats.jobs == 6);
		CHECK(gpu.dispatch(commands, normalDepth, f.point, out, rtaoUniforms(view, settings, nullptr, gpu.tlasNodes())));
		CHECK(submitAndWaitMs(f.device, commands) >= 0);
		return downloadR32(f.device, out, view.width, view.height);
	};
	const std::vector<float> got = traced(jobs);
	size_t differ = 0, occluded = 0;
	for (size_t i = 0; i < got.size() && i < cpu.ao.size(); ++i) {
		differ += std::fabs(got[i] - cpu.ao[i]) > 1e-3f ? 1 : 0;
		occluded += cpu.ao[i] < 0.95f ? 1 : 0;
	}
	if (std::getenv("BF2142_RT_VERBOSE") || differ > got.size() / 500) {
		std::fprintf(stderr, "  culled: %zu of %zu differ from the CPU, %zu occluded\n", differ, got.size(), occluded);
	}
	CHECK(got.size() == cpu.ao.size());
	CHECK(occluded > got.size() / 50);
	CHECK(differ <= got.size() / 500);
	// The nearest one's reach forced empty: left out, its AO goes.
	std::vector<DeformJob> wrong = jobs;
	wrong[1].reach.nearDepth = wrong[1].reach.farDepth = -1.0f;
	wrong[1].reach.always = false;
	const std::vector<float> without = traced(wrong);
	size_t gone = 0;
	for (size_t i = 0; i < without.size() && i < got.size(); ++i) {
		gone += without[i] - got[i] > 0.05f ? 1 : 0;
	}
	if (std::getenv("BF2142_RT_VERBOSE") || gone <= got.size() / 1000) {
		size_t any = 0;
		for (size_t i = 0; i < without.size() && i < got.size(); ++i) {
			any += without[i] != got[i] ? 1 : 0;
		}
		std::fprintf(stderr, "  reach forced empty: %zu brighter, %zu changed\n", gone, any);
	}
	CHECK(gone > got.size() / 1000); // the soldier is small at 160 x 96
	SDL_ReleaseGPUTexture(f.device, normalDepth);
	gpu.releaseDeform();
	SDL_ReleaseGPUTexture(f.device, out);
}

// enhanced.rtaoSkinnedLod: soldiers drawn at LOD 0 and traced at the test
// soldier's LOD 2, skinned on the GPU, their hits nearer than its slack
// ignored there (GpuInstance::tMin): the AO is the CPU's to the pixel, and
// without the slack it is darker on the soldiers (the cut does take effect).
TEST(RayTracing_GpuSkinnedLodMatchesCpu)
{
	GpuFixture f;
	if (!f.device) return;
	RtGpu gpu(f.device);
	CHECK(gpu.ready());
	const TestSoldier drawnSoldier = testSoldier(0), soldier = testSoldier(2);
	const float slack = lodSlack(drawnSoldier.mesh, soldier.mesh);
	CHECK(slack > 0.0f && slack < 0.1f);
	const std::shared_ptr<const DeformTopology> drawnTopology = buildDeformTopology(drawnSoldier.mesh);
	const std::shared_ptr<const DeformTopology> topology = buildDeformTopology(soldier.mesh, slack);
	CHECK(topology->slack == slack);
	const uint32_t triangles = static_cast<uint32_t>(topology->leafTriangles.size());
	const std::shared_ptr<const Blas> ground = buildBlas(boxMesh({-6, -1, -2}, {6, 0, 8}, 4));
	Scene::Builder b;
	b.addInstance(b.addBlas(ground), Mat4 {});
	b.reserveDynamic(8);
	b.reserveDeformable(triangles * 3);
	Scene scene = b.build();
	CHECK(gpu.upload(scene) && gpu.hasScene());
	scene.dropStaticTriangles();
	DynamicTlas dynamic;
	const View view = withSize(View::lookAt({0.3f, 1.5f, -1.6f}, {0, 1.0f, 2.0f}, 1.0f, 1, 1), 160, 96);
	SDL_GPUTexture* out = gpu.createAoTarget(view.width, view.height);
	std::vector<DynamicInstance> objects;
	std::vector<DeformJob> jobs;
	std::vector<Mat4> palette;
	Scene::Builder drawnB, tracedB, uncutB;
	for (Scene::Builder* s : {&drawnB, &tracedB, &uncutB}) {
		s->addInstance(s->addBlas(ground), Mat4 {});
	}
	for (int i = 0; i < 3; ++i) {
		const std::vector<Mat4> pose = testSoldierPose(soldier, 0.29f * static_cast<float>(i));
		const Mat4 world = Mat4::yawPitchRoll(40.0f * static_cast<float>(i) - 50.0f, 0, 0) *
			Mat4::translation({-1.2f + 1.2f * static_cast<float>(i), 0, 1.6f + 0.5f * static_cast<float>(i % 2)});
		DeformJob job;
		job.topology = topology;
		job.paletteFirst = static_cast<uint32_t>(palette.size());
		CHECK(scene.allocateDeformable(static_cast<uint32_t>(topology->nodes.size()), triangles, job.nodeBase,
			job.triangleBase));
		palette.insert(palette.end(), pose.begin(), pose.end());
		jobs.push_back(job);
		DynamicInstance o;
		o.root = job.nodeBase;
		o.bounds = posedBounds(*topology, pose);
		o.world = world;
		o.key = 1 + static_cast<uint64_t>(i);
		o.tMin = topology->slack;
		objects.push_back(o);
		Blas drawn, traced;
		deformBlas(*drawnTopology, pose, drawn); // the same bones: the test soldier's LODs share them
		deformBlas(*topology, pose, traced);
		drawnB.addInstance(drawnB.addBlas(std::make_shared<Blas>(std::move(drawn))), world);
		const uint32_t mesh = tracedB.addBlas(std::make_shared<Blas>(traced));
		tracedB.addInstance(mesh, world, slack);
		uncutB.addInstance(uncutB.addBlas(std::make_shared<Blas>(std::move(traced))), world);
	}
	CHECK(dynamic.update(scene, objects).placed == 3);
	const Scene drawnScene = drawnB.build(), tracedScene = tracedB.build(), uncutScene = uncutB.build();
	const GBuffer g = renderGBuffer(drawnScene, view);
	AoSettings settings;
	settings.rays = 4;
	settings.frame = 2;
	const AoResult cpu = rtao(tracedScene, view, g, settings);
	const AoResult uncut = rtao(uncutScene, view, g, settings);
	SDL_GPUTexture* normalDepth = uploadGBuffer(f.device, g);
	SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(f.device);
	CHECK(gpu.updateDynamic(commands, scene, nullptr));
	CHECK(gpu.deform(commands, jobs, palette));
	CHECK(gpu.dispatch(commands, normalDepth, f.point, out, rtaoUniforms(view, settings, nullptr, gpu.tlasNodes())));
	CHECK(submitAndWaitMs(f.device, commands) >= 0);
	const std::vector<float> got = downloadR32(f.device, out, view.width, view.height);
	size_t differ = 0, darkerUncut = 0;
	for (size_t i = 0; i < got.size() && i < cpu.ao.size(); ++i) {
		differ += std::fabs(got[i] - cpu.ao[i]) > 1e-3f ? 1 : 0;
		darkerUncut += uncut.ao[i] < cpu.ao[i] - 0.1f ? 1 : 0;
	}
	if (std::getenv("BF2142_RT_VERBOSE") || differ > got.size() / 500) {
		std::fprintf(stderr, "  LOD 2 (%u triangles), slack %.3f m: %zu of %zu differ from the CPU; uncut darker in %zu\n",
			triangles, slack, differ, got.size(), darkerUncut);
	}
	CHECK(got.size() == cpu.ao.size());
	CHECK(differ <= got.size() / 500);
	CHECK(darkerUncut > got.size() / 500);
	SDL_ReleaseGPUTexture(f.device, normalDepth);
	gpu.releaseDeform();
	SDL_ReleaseGPUTexture(f.device, out);
}

// rtbench's profile: the update's stages run apart (RtGpu::deform's
// kDeformUpload, kDeformSkin, kDeformRefit, each in a submit of its own)
// leave the same BLASes as the whole update in one dispatch, the game's; the
// skinning alone leaves last pose's interior boxes, so the refit is a stage
// of its own (and a ray misses what moved out of them).
TEST(RayTracing_GpuSkinnedStagesMatchWhole)
{
	GpuFixture f;
	if (!f.device) return;
	RtGpu gpu(f.device);
	CHECK(gpu.ready());
	const TestSoldier soldier = testSoldier();
	const std::shared_ptr<const DeformTopology> topology = buildDeformTopology(soldier.mesh);
	const uint32_t triangles = static_cast<uint32_t>(topology->leafTriangles.size());
	const std::shared_ptr<const Blas> ground = buildBlas(boxMesh({-6, -1, -2}, {6, 0, 8}, 4));
	Scene::Builder b;
	b.addInstance(b.addBlas(ground), Mat4 {});
	b.reserveDynamic(8);
	b.reserveDeformable(triangles * 3);
	Scene scene = b.build();
	CHECK(gpu.upload(scene) && gpu.hasScene());
	scene.dropStaticTriangles();
	DynamicTlas dynamic;
	const View view = withSize(View::lookAt({0.3f, 1.5f, -1.6f}, {0, 1.0f, 2.0f}, 1.0f, 1, 1), 160, 96);
	SDL_GPUTexture* out = gpu.createAoTarget(view.width, view.height);
	std::vector<DynamicInstance> objects;
	std::vector<DeformJob> jobs;
	std::vector<Mat4> before, after;
	Scene::Builder cpuB;
	cpuB.addInstance(cpuB.addBlas(ground), Mat4 {});
	for (int i = 0; i < 3; ++i) {
		const float phase = 0.29f * static_cast<float>(i);
		const std::vector<Mat4> a = testSoldierPose(soldier, phase), z = testSoldierPose(soldier, phase + 0.5f);
		const Mat4 world = Mat4::yawPitchRoll(40.0f * static_cast<float>(i) - 50.0f, 0, 0) *
			Mat4::translation({-1.2f + 1.2f * static_cast<float>(i), 0, 1.6f + 0.5f * static_cast<float>(i % 2)});
		DeformJob job;
		job.topology = topology;
		job.paletteFirst = static_cast<uint32_t>(after.size());
		CHECK(scene.allocateDeformable(static_cast<uint32_t>(topology->nodes.size()), triangles, job.nodeBase,
			job.triangleBase));
		before.insert(before.end(), a.begin(), a.end());
		after.insert(after.end(), z.begin(), z.end());
		jobs.push_back(job);
		DynamicInstance o;
		o.root = job.nodeBase;
		Aabb box = posedBounds(*topology, a);
		box.grow(posedBounds(*topology, z)); // the TLAS holds both poses
		o.bounds = box;
		o.world = world;
		o.key = 1 + static_cast<uint64_t>(i);
		objects.push_back(o);
		Blas posed;
		deformBlas(*topology, z, posed);
		cpuB.addInstance(cpuB.addBlas(std::make_shared<Blas>(std::move(posed))), world);
	}
	CHECK(dynamic.update(scene, objects).placed == 3);
	const Scene cpuScene = cpuB.build();
	const GBuffer g = renderGBuffer(cpuScene, view);
	AoSettings settings;
	settings.rays = 4;
	settings.frame = 2;
	const AoResult cpu = rtao(cpuScene, view, g, settings);
	SDL_GPUTexture* normalDepth = uploadGBuffer(f.device, g);
	// One submit: the stages given, then the AO.
	const auto run = [&](const std::vector<Mat4>& palette, uint32_t stages) {
		SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(f.device);
		bool ok = !(stages & kDeformUpload) || gpu.updateDynamic(commands, scene, nullptr);
		ok = ok && gpu.deform(commands, jobs, palette, nullptr, nullptr, stages);
		CHECK(ok);
		CHECK(gpu.dispatch(commands, normalDepth, f.point, out, rtaoUniforms(view, settings, nullptr, gpu.tlasNodes())));
		CHECK(submitAndWaitMs(f.device, commands) >= 0);
		return downloadR32(f.device, out, view.width, view.height);
	};
	const auto differ = [](const std::vector<float>& x, const std::vector<float>& y) {
		size_t n = 0;
		for (size_t i = 0; i < x.size() && i < y.size(); ++i) {
			n += std::fabs(x[i] - y[i]) > 1e-3f ? 1 : 0;
		}
		return n;
	};
	run(before, kDeformAll);
	run(after, kDeformUpload);
	const std::vector<float> skinned = run(after, kDeformSkin);
	const std::vector<float> staged = run(after, kDeformRefit);
	run(before, kDeformAll);
	const std::vector<float> whole = run(after, kDeformAll);
	// A stage alone with the cull is refused: it would undo or skip the far box.
	DeformCull cull;
	cull.normalDepth = normalDepth;
	cull.sampler = f.point;
	SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(f.device);
	CHECK(!gpu.deform(commands, jobs, after, nullptr, &cull, kDeformSkin));
	SDL_CancelGPUCommandBuffer(commands);
	const size_t stagedVsWhole = differ(staged, whole), wholeVsCpu = differ(whole, cpu.ao),
				 skinnedVsWhole = differ(skinned, whole);
	if (std::getenv("BF2142_RT_VERBOSE") || stagedVsWhole > 0 || wholeVsCpu > whole.size() / 500) {
		std::fprintf(stderr, "  stages apart vs whole: %zu of %zu differ; whole vs CPU %zu; skinned, not refitted: %zu\n",
			stagedVsWhole, whole.size(), wholeVsCpu, skinnedVsWhole);
	}
	CHECK(whole.size() == cpu.ao.size());
	CHECK(stagedVsWhole == 0);
	CHECK(wholeVsCpu <= whole.size() / 500);
	CHECK(skinnedVsWhole > 0); // the refit is its own stage: without it, last pose's boxes
	// The same BLASes written by the CPU instead (Scene::placeDeformable):
	// the copy then carries the room's nodes and triangles, and the
	// transfer buffer, made for the TLAS room alone, grows for them.
	scene.clearDeformable();
	for (int i = 0; i < 3; ++i) {
		Blas posed;
		deformBlas(*topology, testSoldierPose(soldier, 0.29f * static_cast<float>(i) + 0.5f), posed);
		objects[static_cast<size_t>(i)].root = scene.placeDeformable(posed);
	}
	CHECK(dynamic.update(scene, objects).placed == 3);
	CHECK(scene.deformedOnCpu);
	commands = SDL_AcquireGPUCommandBuffer(f.device);
	uint32_t bytes = 0;
	CHECK(gpu.updateDynamic(commands, scene, &bytes));
	CHECK(bytes > 3 * triangles * sizeof(Triangle));
	CHECK(gpu.dispatch(commands, normalDepth, f.point, out, rtaoUniforms(view, settings, nullptr, gpu.tlasNodes())));
	CHECK(submitAndWaitMs(f.device, commands) >= 0);
	const size_t cpuRoomVsCpu = differ(downloadR32(f.device, out, view.width, view.height), cpu.ao);
	CHECK(cpuRoomVsCpu <= whole.size() / 500);
	SDL_ReleaseGPUTexture(f.device, normalDepth);
	gpu.releaseDeform();
	SDL_ReleaseGPUTexture(f.device, out);
}

namespace {

// A ghosting scenario: ground, a wall, two blocks, and what moves frame by frame.
struct GhostScenario {
	const char* name;
	View view;
	unsigned frames;                                           // all of it, the last ones still
	std::function<std::vector<DynamicInstance>(unsigned)> at; // what is placed at frame k
};

// How fast the AO comes back once a moving occluder has left: per 8 x 8 tile,
// over its pixels that hold still (their depth never changes) and whose AO
// the occluders changed (the reference, 64 rays, by 0.15 or more), the
// frames after the reference has settled until the denoised AO is within
// 10% and 5% of the change from its own settled value.
struct GhostRecovery {
	std::vector<unsigned> k90, k95;
	unsigned tiles = 0;
	double flicker = 0; // frame to frame, mean per pixel, in the tiles the occluders never reach
	double ms = 0;      // the dispatches' mean
};

unsigned percentile(std::vector<unsigned> v, double p)
{
	if (v.empty()) return 0;
	std::sort(v.begin(), v.end());
	return v[std::min(v.size() - 1, static_cast<size_t>(p * static_cast<double>(v.size() - 1) + 0.5))];
}

} // namespace

// Ghosting (enhanced.rtaoGhost 1, rtao_temporal.comp's local history): a
// vehicle drives off a shaded patch of ground, one is destroyed, a soldier
// runs along a wall, and several occluders cross. Without it the history
// holds their shade for its 32 frames; with it the history is held to this
// frame's rays where it strays from them, there alone: the AO is back
// within 8 frames to 90% and 16 to 95% of the change, with no more rays,
// and what holds still keeps its SSIM and its flicker.
TEST(RayTracing_GpuGhosting)
{
	GpuFixture f;
	if (!f.device) return;
	const std::shared_ptr<const Blas> ground = buildBlas(boxMesh({-14, -1, -2}, {14, 0, 30}, 4));
	const std::shared_ptr<const Blas> wall = buildBlas(boxMesh({-12, 0, 18}, {12, 4, 19}, 2));
	const std::shared_ptr<const Blas> block = buildBlas(boxMesh({-1, 0, -1}, {1, 1.5f, 1}, 2));
	const std::shared_ptr<const Blas> car = buildBlas(boxMesh({-2, 0.3f, -1}, {2, 1.6f, 1}, 2));
	const std::shared_ptr<const Blas> soldier = buildBlas(boxMesh({-0.25f, 0, -0.2f}, {0.25f, 1.8f, 0.2f}, 1));
	enum : uint32_t { kCar = 3, kSoldier = 4 }; // the BLASes in build's order
	const auto build = [&](const std::vector<DynamicInstance>& placed, bool room) {
		Scene::Builder b;
		b.addInstance(b.addBlas(ground), Mat4 {});
		b.addInstance(b.addBlas(wall), Mat4 {});
		const uint32_t k = b.addBlas(block);
		b.addInstance(k, Mat4::translation({-7, 0, 15}));
		b.addInstance(k, Mat4::translation({7, 0, 8}));
		b.addBlas(car, room);
		b.addBlas(soldier, room);
		for (const DynamicInstance& o : placed) {
			b.addInstance(o.mesh, o.world);
		}
		if (room) b.reserveDynamic(8);
		return b.build();
	};
	const auto carAt = [](float x, float z, float yaw = 0) {
		return DynamicInstance {kCar, Mat4::yawPitchRoll(yaw, 0, 0) * Mat4::translation({x, 0, z})};
	};
	const auto soldierAt = [](float x, float z) { return DynamicInstance {kSoldier, Mat4::translation({x, 0, z})}; };
	constexpr unsigned kSettle = 40, kTail = 48;
	const View overGround = withSize(View::lookAt({0, 5, 2}, {0, 0.5f, 14}, 1.1f, 1, 1), 160, 96);
	const View byWall = withSize(View::lookAt({0, 2.5f, 11}, {0, 0.8f, 18}, 1.1f, 1, 1), 160, 96);
	const std::vector<GhostScenario> scenarios = {
		{"drives off", overGround, kSettle + 64 + kTail,
			[&](unsigned k) {
				const float x = -3 + 0.3f * static_cast<float>(k > kSettle ? k - kSettle : 0);
				return x < 16 ? std::vector<DynamicInstance> {carAt(x, 11)} : std::vector<DynamicInstance> {};
			}},
		{"destroyed", overGround, kSettle + kTail,
			[&](unsigned k) { return k < kSettle ? std::vector<DynamicInstance> {carAt(-1, 12, 30)} : std::vector<DynamicInstance> {}; }},
		{"runs by a wall", byWall, kSettle + 150 + kTail,
			[&](unsigned k) {
				const float x = -9 + 0.12f * static_cast<float>(k > kSettle ? k - kSettle : 0);
				return x < 9 ? std::vector<DynamicInstance> {soldierAt(x, 17.55f)} : std::vector<DynamicInstance> {};
			}},
		{"cross", overGround, kSettle + 60 + kTail,
			[&](unsigned k) {
				const float t = static_cast<float>(k > kSettle ? k - kSettle : 0);
				std::vector<DynamicInstance> v;
				if (t < 60) {
					v.push_back(carAt(-9 + 0.3f * t, 10));
					v.push_back(carAt(1, 16 - 0.2f * t, 90));
					v.push_back(soldierAt(4 - 0.12f * t, 6 + 0.12f * t));
				}
				return v;
			}},
	};
	const uint32_t w = 160, h = 96, tile = 8, tilesX = w / tile, tilesY = h / tile;
	bool met = true;
	double flickerOff = 0, flickerOn = 0, msOff = 0, msOn = 0;
	for (const GhostScenario& s : scenarios) {
		const View& view = s.view;
		const GBuffer still = renderGBuffer(build({}, false), view);
		// The G-buffers, what holds still in all of them, and the reference.
		std::vector<GBuffer> gbuffers;
		std::vector<uint8_t> fixed(static_cast<size_t>(w) * h, 1);
		for (unsigned k = 0; k < s.frames; ++k) {
			gbuffers.push_back(renderGBuffer(build(s.at(k), false), view));
			for (size_t i = 0; i < fixed.size(); ++i) {
				fixed[i] &= std::fabs(gbuffers.back().texels[i][3] - still.texels[i][3]) <= 1e-4f * still.texels[i][3] ? 1 : 0;
			}
		}
		std::vector<uint8_t> changed(fixed.size(), 1);
		const auto tileMeans = [&](const std::vector<float>& image) {
			std::vector<double> means(static_cast<size_t>(tilesX) * tilesY, -1.0);
			for (uint32_t ty = 0; ty < tilesY; ++ty)
				for (uint32_t tx = 0; tx < tilesX; ++tx) {
					double sum = 0;
					unsigned n = 0;
					for (uint32_t y = ty * tile; y < (ty + 1) * tile; ++y)
						for (uint32_t x = tx * tile; x < (tx + 1) * tile; ++x)
							if (fixed[y * w + x] && changed[y * w + x] && still.texels[y * w + x][3] < view.farPlane * 0.9f) {
								sum += image[y * w + x];
								++n;
							}
					if (n >= 8) means[ty * tilesX + tx] = sum / n;
				}
			return means;
		};
		// Each run: a fresh GPU with the moving room; `denoise` off is the
		// reference, 64 rays with the same directions every frame.
		const auto run = [&](int mode, double* ms, bool settledOnly = false) {
			const auto at = [&](unsigned k) { return settledOnly ? std::vector<DynamicInstance> {} : s.at(k); };
			Scene scene = build({}, true);
			RtGpu gpu(f.device);
			CHECK(gpu.upload(scene));
			DynamicTlas dynamic;
			SDL_GPUTexture* out = gpu.createAoTarget(w, h);
			std::vector<std::vector<float>> frames;
			double total = 0;
			for (unsigned k = 0; k < s.frames; ++k) {
				dynamic.update(scene, at(k));
				AoSettings settings;
				settings.rays = mode < 0 ? 64 : 1;
				settings.frame = mode < 0 ? 0 : k;
				RtDenoiseUniforms d = rtDenoiseUniforms(view, 0, 0, k ? &view : nullptr, 0, 0, true);
				rtaoLocalHistory(d, mode == 1);
				SDL_GPUTexture* normalDepth = uploadGBuffer(f.device, settledOnly ? still : gbuffers[k]);
				SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(f.device);
				CHECK(gpu.updateDynamic(commands, scene));
				CHECK(gpu.dispatch(commands, normalDepth, f.point, out, rtaoUniforms(view, settings, nullptr, gpu.tlasNodes()),
					mode < 0 ? nullptr : &d));
				total += submitAndWaitMs(f.device, commands);
				frames.push_back(downloadR32(f.device, out, w, h));
				SDL_ReleaseGPUTexture(f.device, normalDepth);
			}
			SDL_ReleaseGPUTexture(f.device, out);
			if (ms) *ms = total / s.frames;
			return frames;
		};
		const std::vector<std::vector<float>> reference = run(-1, nullptr);
		// Each pixel's change; the tiles' flicker takes the ones it never reached.
		std::vector<uint8_t> untouched(fixed.size(), 1);
		for (size_t i = 0; i < changed.size(); ++i) {
			float most = 0;
			for (const auto& r : reference) most = std::max(most, std::fabs(r[i] - reference.back()[i]));
			changed[i] = most >= 0.15f ? 1 : 0;
			untouched[i] = most < 0.01f ? 1 : 0;
		}
		if (std::getenv("BF2142_RT_GHOST_TRACE")) {
			size_t nf = 0, nc = 0, both = 0, sky = 0;
			for (size_t i = 0; i < changed.size(); ++i) {
				nf += fixed[i];
				nc += changed[i];
				both += fixed[i] && changed[i];
				sky += still.texels[i][3] >= view.farPlane * 0.9f;
			}
			std::fprintf(stderr, "   %s: %zu still, %zu changed, %zu both, %zu sky\n", s.name, nf, nc, both, sky);
		}
		std::vector<std::vector<double>> ref;
		for (const auto& r : reference) ref.push_back(tileMeans(r));
		GhostRecovery result[2];
		for (int mode = 0; mode < 2; ++mode) {
			GhostRecovery& g = result[mode];
			const std::vector<std::vector<float>> out = run(mode, &g.ms);
			std::vector<std::vector<double>> means;
			for (const auto& o : out) means.push_back(tileMeans(o));
			// The settled value: the last 8 frames' mean of a run on the
			// final scene alone (the same frames' directions).
			std::vector<double> settledMean(means[0].size(), 0.0);
			{
				const std::vector<std::vector<float>> fresh = run(mode, nullptr, true);
				for (unsigned k = s.frames - 8; k < s.frames; ++k) {
					const std::vector<double> m = tileMeans(fresh[k]);
					for (size_t t = 0; t < m.size(); ++t) settledMean[t] += m[t] / 8;
				}
			}
			size_t stillPixels = 0;
			double flicker = 0;
			for (size_t i = 0; i < untouched.size(); ++i) {
				if (!untouched[i] || !fixed[i] || still.texels[i][3] >= view.farPlane * 0.9f) continue;
				for (unsigned k = kSettle; k < s.frames; ++k) flicker += std::fabs(out[k][i] - out[k - 1][i]);
				stillPixels += s.frames - kSettle;
			}
			for (size_t t = 0; t < means[0].size(); ++t) {
				if (means[0][t] < 0) continue;
				const double final = ref.back()[t];
				double change = 0;
				for (unsigned k = 0; k < s.frames; ++k) change = std::max(change, std::fabs(ref[k][t] - final));
				if (change < 0.05) {
					if (std::getenv("BF2142_RT_GHOST_TRACE") && change > 0.02) std::fprintf(stderr, "   tile %zu small %.3f\n", t, change);
					continue;
				}
				unsigned settled = 0;
				for (unsigned k = 0; k < s.frames; ++k)
					if (std::fabs(ref[k][t] - final) > 0.02 * change) settled = k + 1;
				const double mine = settledMean[t];
				unsigned k90 = s.frames - settled, k95 = s.frames - settled;
				for (unsigned k = settled; k < s.frames; ++k) {
					const double off = std::fabs(means[k][t] - mine) / change;
					if (off <= 0.10 && k90 == s.frames - settled) k90 = k - settled + 1;
					if (off <= 0.05 && k95 == s.frames - settled) k95 = k - settled + 1;
				}
				if (std::getenv("BF2142_RT_GHOST_TRACE") && mode == std::atoi(std::getenv("BF2142_RT_GHOST_TRACE"))) {
					std::fprintf(stderr, "   tile %zu change %.3f settled %u k90 %u:", t, change, settled, k90);
					for (unsigned k = kSettle - 2; k < s.frames; k += 2)
						std::fprintf(stderr, " %.2f/%.2f", ref[k][t], means[k][t]);
					std::fprintf(stderr, " (settled %.3f)\n", mine);
				}
				if (settled + 24 > s.frames) continue; // too late to tell
				g.k90.push_back(k90);
				g.k95.push_back(k95);
				++g.tiles;
			}
			g.flicker = stillPixels ? flicker / static_cast<double>(stillPixels) : 0;
		}
		std::fprintf(stderr,
			"  %-15s %3u tiles: frames to 90%% median/p90 %u/%u off, %u/%u on; to 95%% %u/%u off, %u/%u on; "
			"flicker %.4f / %.4f; %.2f / %.2f ms\n",
			s.name, result[1].tiles, percentile(result[0].k90, 0.5), percentile(result[0].k90, 0.9),
			percentile(result[1].k90, 0.5), percentile(result[1].k90, 0.9), percentile(result[0].k95, 0.5),
			percentile(result[0].k95, 0.9), percentile(result[1].k95, 0.5), percentile(result[1].k95, 0.9),
			result[0].flicker, result[1].flicker, result[0].ms, result[1].ms);
		CHECK(result[1].tiles > 0);
		met = met && percentile(result[1].k90, 0.5) <= 8 && percentile(result[1].k95, 0.5) <= 16;
		CHECK(percentile(result[1].k90, 0.5) <= 8);
		CHECK(percentile(result[1].k95, 0.5) <= 16);
		CHECK(percentile(result[1].k90, 0.5) < percentile(result[0].k90, 0.5));
		flickerOff += result[0].flicker;
		flickerOn += result[1].flicker;
		msOff += result[0].ms;
		msOn += result[1].ms;
	}
	// What holds still: the city block, converged, against 256 rays.
	const TestScene t = cityBlockScene();
	const View a = withSize(t.views[0], 200, 112);
	const GBuffer ga = renderGBuffer(t.scene, a);
	AoSettings many;
	many.rays = 256;
	const std::vector<float> best = rtao(t.scene, a, ga, many).ao;
	double stillSsim[2] {}, stillFlicker[2] {}, panSsim[2] {};
	for (int mode = 0; mode < 2; ++mode) {
		RtGpu gpu(f.device);
		CHECK(gpu.upload(t.scene));
		SDL_GPUTexture* out = gpu.createAoTarget(a.width, a.height);
		AoSettings one;
		std::vector<float> last, before;
		for (unsigned frame = 0; frame <= kRtaoHistoryFrames + 1; ++frame) {
			one.frame = frame;
			RtDenoiseUniforms d = rtDenoiseUniforms(a, 0, 0, frame ? &a : nullptr, 0, 0, true);
			rtaoLocalHistory(d, mode == 1);
			before = last;
			last = f.run(gpu, a, ga, one, &d, out);
		}
		stillSsim[mode] = ssim(last, best, a.width, a.height);
		stillFlicker[mode] = meanDifference(last, before);
		// Panning 3 cm a frame: no ghost, so no worse.
		View view = a;
		std::vector<float> pan;
		for (unsigned frame = 0; frame <= kRtaoHistoryFrames; ++frame) {
			const View previous = view;
			view.eye = a.eye + a.right * (0.03f * static_cast<float>(frame));
			one.frame = 100 + frame;
			RtDenoiseUniforms d = rtDenoiseUniforms(view, 0, 0, frame ? &previous : nullptr, 0, 0, true);
			rtaoLocalHistory(d, mode == 1);
			pan = f.run(gpu, view, renderGBuffer(t.scene, view), one, &d, out);
		}
		panSsim[mode] = ssim(pan, rtao(t.scene, view, renderGBuffer(t.scene, view), many).ao, a.width, a.height);
		SDL_ReleaseGPUTexture(f.device, out);
	}
	std::fprintf(stderr,
		"  still (city block) against 256 rays, SSIM off / on %.4f / %.4f, panning %.4f / %.4f, frame to frame "
		"%.4f / %.4f; the scenarios' still tiles %.4f / %.4f; %.2f / %.2f ms a frame (all passes, lavapipe)\n",
		stillSsim[0], stillSsim[1], panSsim[0], panSsim[1], stillFlicker[0], stillFlicker[1], flickerOff / scenarios.size(),
		flickerOn / scenarios.size(), msOff / scenarios.size(), msOn / scenarios.size());
	CHECK(met);
	CHECK(stillSsim[1] > stillSsim[0] - 0.002);
	CHECK(panSsim[1] > panSsim[0] - 0.005);
	CHECK(stillFlicker[1] < 1.5 * stillFlicker[0] + 1e-4);
	CHECK(flickerOn < 1.5 * flickerOff + 1e-4);
}
