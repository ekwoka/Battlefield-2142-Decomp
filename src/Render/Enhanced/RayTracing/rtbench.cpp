// rtbench: the enhanced mode's ray-traced AO measured on the CPU, on the
// synthetic scenes (RtTestScenes.h). For each view: the BVH's build, GTAO
// (gtao.frag ported), exact RTAO, RTAO with BMA (exact and the paper's
// approximate mode), the traversal work per ray, CPU time, SSIM and PSNR
// against exact RTAO, and PNGs: each AO, the approximate mode's error, and
// a clay render lit with each AO side by side (before: GTAO, after: RTAO).
//
//   rtbench [--width 1920] [--height 1080] [--rays 1] [--frames 4]
//           [--threads 0] [--threshold 0.85] [--tile 8] [--out rtbench-out]
//           [--scene all|cityblock|corridor] [--gpu 0|1] [--samples 40]
//           [--motion 0|1] [--dynamic 0|1] [--skinned 0|1]
//
// --gpu 1 (built with the renderer, SDL3): the same views on the GPU instead,
// through the game's shaders (RtGpu.h): GTAO's pass, then each RTAO mode,
// each submit timed by its fence over --samples submits (SDL GPU has no
// timestamp queries, so a submit's whole wall time: an upper bound), mean,
// median and p95, the time over GTAO's, and SSIM against 64 rays a pixel.
// Exact BMA and exact RTAO also run denoised, as the game does. A mode
// that didn't run as named, or whose submit failed (no fence, so no time),
// is INVALID and left out of the figures, and the exit status is 1. Rows
// ending /2 run at half size (enhanced.rtaoResolutionScale 0.5): the
// G-buffer's downsample, the trace (and denoiser) on the half grid and the
// bilateral upsample are all in their time, and SSIM is the full-size
// image's. --motion 1 then moves the camera 48 frames per scenario (still,
// panning, turning, a cut) and gives SSIM against a 64-ray reference of
// each sampled frame's own view, and the flicker: a surface's mean AO change
// from one frame to the next. Rows adapt and adapt/2 are denoise and
// denoise/2 with the adaptive history (enhanced.rtaoHistory 1); mv and mv/2
// are adapt and adapt/2 with the history by the motion vectors
// (enhanced.rtaoMotion 1, from the G-buffer like the game's: here the
// camera's alone, so the same figures as adapt's, at the cost of the fetch);
// ghost and ghost/2 are mv and mv/2 with the local history
// (enhanced.rtaoGhost 1): its cost over mv's, and that SSIM and flicker
// hold with the camera moving.
//
// --dynamic 1 (CPU) measures enhanced.rtaoDynamic's moving objects instead:
// the city block with N tanks (a hull and a turret each: 2N instances in
// the moving objects' room) driving round the square for 60 frames, their
// turrets turning. Per N: DynamicTlas::update's time when built (frame 0)
// and when refitted (the mean and the worst), how many frames were rebuilt
// after the first (the SAH cost past kDynamicRebuild), the bytes a frame
// RtGpu::updateDynamic uploads, and the AO rays' time and nodes per ray in
// the last frame's view three ways: the tanks in the room (two TLASes
// walked), the same tanks baked into the static TLAS (one), and no tanks;
// and how many pixels' AO differ between the first two (0: the same hits).
// With --gpu 1 as well, the same frames on the GPU: each frame's TLAS room
// upload (RtGpu::updateDynamic) in a submit of its own, its median time, and
// exact RTAO's in the last frame's view with the tanks and without them
// (both over the G-buffer with the tanks: the second TLAS's cost alone).
//
// --skinned 1 measures enhanced.rtaoSkinned's soldiers: the city block with
// N of rtTestSoldier (16, 32, 64, 128) walking round the square for 60
// frames, each its own phase of the stride. The tree is the soldier's,
// built once (rt::buildDeformTopology); per frame the CPU poses nothing but
// the TLAS: each soldier's room (Scene::allocateDeformable), its box from
// the bones (rt::posedBounds) and DynamicTlas::update. Per N: that time,
// mean and worst; what skinning on the CPU would cost besides
// (rt::deformBlas, every soldier); the bytes a frame the GPU path uploads
// (the palette, the jobs, the TLAS room) and what the CPU path would (its
// BLASes as well); the AO rays' time and nodes per ray in the last frame's
// view with the soldiers and without. Its header gives the refitted tree's
// SAH cost over a tree rebuilt for the pose (mean, worst over a stride).
// With --gpu 1 as well: each frame's update and skinning (updateDynamic,
// RtGpu::deform) in one submit, its median time, exact RTAO's with the
// soldiers and without (both over the G-buffer with them), and how many
// pixels' AO differ from the CPU's with the BLASes skinned there (0: the
// same hits) and the largest difference. Both --dynamic and --skinned first
// give an empty submit's time: each GPU time is a submit's wall time, its
// fence's wait included.
#include "Render/Enhanced/RayTracing/RtAo.h"
#include "Render/Enhanced/RayTracing/RtTestScenes.h"
#include "Render/PngWriter.h"
#ifdef RTBENCH_GPU
#include "Render/Enhanced/RayTracing/RtGpu.h"

#include <SDL3/SDL.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <memory>
#include <string>

using namespace dice::hfe::render;
using namespace dice::hfe::render::rt;

namespace {

double now()
{
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

uint8_t byte(float v) { return static_cast<uint8_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); }

void writeGrey(const std::string& path, const std::vector<float>& v, uint32_t w, uint32_t h, float scale = 1)
{
	std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4);
	for (size_t i = 0; i < v.size(); ++i) {
		const uint8_t b = byte(v[i] * scale);
		rgba[i * 4 + 0] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = b;
		rgba[i * 4 + 3] = 255;
	}
	writePng(path, w, h, rgba);
}

// A clay render: sky and sun light on grey, the sun's share unshadowed, the
// ambient share times the AO; `aos` side by side with a 4 px gap.
void writeClay(const std::string& path, const View& view, const GBuffer& g, const std::vector<const std::vector<float>*>& aos)
{
	const uint32_t w = g.width, h = g.height, gap = 4;
	const uint32_t total = w * static_cast<uint32_t>(aos.size()) + gap * static_cast<uint32_t>(aos.size() - 1);
	std::vector<uint8_t> rgba(static_cast<size_t>(total) * h * 4, 255);
	const Vec3f sun = normalize({0.4f, 0.8f, 0.3f});
	for (size_t k = 0; k < aos.size(); ++k) {
		for (uint32_t y = 0; y < h; ++y) {
			for (uint32_t x = 0; x < w; ++x) {
				const std::array<float, 4>& t = g.at(static_cast<int>(x), static_cast<int>(y));
				float r, gr, b;
				if (t[3] >= view.farPlane * 0.98f) {
					r = 0.55f, gr = 0.68f, b = 0.85f;
				} else {
					const Vec3f n = normalize(view.toWorldVector({t[0], t[1], t[2]}));
					const float ao = (*aos[k])[static_cast<size_t>(y) * w + x];
					const float sky = 0.55f + 0.25f * n.y;
					const float direct = 0.55f * std::max(0.0f, dot(n, sun));
					const float light = sky * ao + direct * (0.35f + 0.65f * ao);
					r = 0.72f * light, gr = 0.70f * light, b = 0.66f * light;
				}
				const size_t i = (static_cast<size_t>(y) * total + k * (w + gap) + x) * 4;
				rgba[i] = byte(std::pow(r, 1 / 2.2f));
				rgba[i + 1] = byte(std::pow(gr, 1 / 2.2f));
				rgba[i + 2] = byte(std::pow(b, 1 / 2.2f));
			}
		}
	}
	writePng(path, total, h, rgba);
}

struct Options {
	uint32_t width = 1920, height = 1080;
	int rays = 1, frames = 4, threads = 0, tile = 8;
	float threshold = 0.85f;
	std::string out = "rtbench-out", scene = "all";
	bool gpu = false;
	bool motion = false;
	int samples = 40;
	bool dynamic = false;
	bool skinned = false;
	int lod = 0; // --skinned: the test soldier's LOD traced (enhanced.rtaoSkinnedLod), with its slack
};

double perRay(uint64_t n, uint64_t rays) { return rays ? static_cast<double>(n) / static_cast<double>(rays) : 0.0; }

#ifdef RTBENCH_GPU
struct Timing {
	double mean = 0, median = 0, p95 = 0;
};

Timing timing(std::vector<double> ms)
{
	Timing t;
	if (ms.empty()) return t;
	std::sort(ms.begin(), ms.end());
	for (double m : ms) t.mean += m;
	t.mean /= static_cast<double>(ms.size());
	t.median = ms[ms.size() / 2];
	t.p95 = ms[std::min(ms.size() - 1, static_cast<size_t>(std::ceil(0.95 * static_cast<double>(ms.size()))) - 1)];
	return t;
}

// A GPU mode: what one frame of it records.
struct GpuMode {
	const char* name;
	const char* file;         // its AO's PNG (<view>-gpu-ao-<file>.png), or null
	bool gtao = false;        // the game's GTAO pass, not RTAO
	bool half = false;        // at half resolution, then upsampled (its cost in the time)
	bool denoise = false;     // the temporal accumulation and a-trous after the trace
	const BmaSettings* bma = nullptr;
	bool adaptive = false;    // the denoiser's adaptive history (enhanced.rtaoHistory 1)
	bool motion = false;      // its history by the motion vectors (enhanced.rtaoMotion 1)
	bool ghost = false;       // the local history (enhanced.rtaoGhost 1)
};

// What a frame records into and reads: the full G-buffer, the full AO
// target, GTAO's R8 targets (full and half) and the half path's textures.
struct GpuFrame {
	SDL_GPUTexture* normalDepth = nullptr;
	SDL_GPUTexture* out = nullptr;      // RTAO's, and the half path's upsampled AO
	SDL_GPUTexture* gtaoFull = nullptr; // GTAO's at full size
	SDL_GPUTexture* gtaoHalf = nullptr;
	SDL_GPUTexture* motion = nullptr;   // the motion vectors, full size (the modes with motion)
	SDL_GPUSampler* point = nullptr;
};

// Records one frame of `mode` at `view` (the previous frame's for the
// denoiser, or null to start over); false, with `why`, when it didn't
// record what the mode is named for.
bool recordMode(const GpuMode& mode, RtGpu& gpu, RtHalfRes& half, const GtaoGpu& gtao, const GpuFrame& f,
	SDL_GPUCommandBuffer* commands, const View& view, const View* previous, unsigned frame, int rays, std::string& why)
{
	SDL_GPUTexture* normalDepth = f.normalDepth;
	const HalfGrid grid = halfGrid(view, 0, 0);
	const HalfGrid previousGrid = previous ? halfGrid(*previous, 0, 0) : HalfGrid {};
	const View& v = mode.half ? grid.view : view;
	const float jx = mode.half ? grid.jitterX : 0, jy = mode.half ? grid.jitterY : 0;
	const float pjx = mode.half ? previousGrid.jitterX : 0, pjy = mode.half ? previousGrid.jitterY : 0;
	if (mode.half) {
		if (!half.downsample(commands, f.normalDepth, f.point)) {
			why = "the half-resolution G-buffer was not recorded";
			return false;
		}
		normalDepth = half.normalDepth();
	}
	if (mode.gtao) {
		SDL_GPUTexture* target = mode.half ? f.gtaoHalf : f.gtaoFull;
		if (!gtao.record(commands, normalDepth, f.point, target, v, frame)) {
			why = "the GTAO pass was not recorded";
			return false;
		}
		// At half size its 4 x 4 blur runs there, before the upsample.
		if (mode.half && !half.blur(commands, f.point, f.gtaoHalf)) {
			why = "the half-resolution blur was not recorded";
			return false;
		}
	} else {
		AoSettings s;
		s.rays = rays;
		s.frame = frame;
		const View* prev = previous ? (mode.half ? &previousGrid.view : previous) : nullptr;
		RtDenoiseUniforms d = rtDenoiseUniforms(v, jx, jy, prev, pjx, pjy, mode.adaptive);
		rtaoLocalHistory(d, mode.ghost);
		if (mode.motion) {
			rtaoMotionVectors(d, view.width, view.height, mode.half ? 2 : 1, 0, 0, 0, 0);
		}
		gpu.dispatch(commands, normalDepth, f.point, mode.half ? half.ao() : f.out,
			rtaoUniforms(v, s, mode.bma, gpu.tlasNodes(), jx, jy), mode.denoise ? &d : nullptr,
			mode.motion ? f.motion : nullptr);
		const RtExecuted& e = gpu.executed();
		why = !e.traced                        ? "RTAO was not recorded"
			: e.bma != (mode.bma != nullptr)   ? "BMA did not run (plain RTAO fell in for it)"
			: mode.denoise && !e.denoised      ? "the denoiser did not run (plain RTAO fell in for it)"
			: mode.motion && !e.motion         ? "the history did not follow the motion vectors"
											   : "";
		if (!why.empty()) {
			return false;
		}
	}
	if (mode.half && !half.upsample(commands, f.normalDepth, f.point, half.ao(), f.out, view, 0, 0)) {
		why = "the upsample was not recorded";
		return false;
	}
	return true;
}

// The AO a mode's last frame left, at full size, after the game's 4x4 blur.
std::vector<float> readMode(SDL_GPUDevice* device, const GpuMode& mode, const GpuFrame& f, const GBuffer& g)
{
	return aoBlur(mode.gtao && !mode.half ? downloadR8(device, f.gtaoFull, g.width, g.height)
										  : downloadR32(device, f.out, g.width, g.height),
		g);
}

// One frame through `record`, submitted and timed: -1 when it didn't record
// or the submit failed (no fence), with `why`.
template <class Record>
double submitFrame(SDL_GPUDevice* device, Record&& record, std::string& why)
{
	SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(device);
	if (!commands) {
		why = "no command buffer";
		return -1;
	}
	if (!record(commands)) {
		SDL_CancelGPUCommandBuffer(commands);
		return -1;
	}
	const double ms = submitAndWaitMs(device, commands);
	if (ms < 0) {
		why = "a submit failed (no fence)";
	}
	return ms;
}

// The converged AO at `view`: 4 frames of 16 rays, averaged, blurred as the
// game does (empty when the GPU didn't render it).
std::vector<float> referenceAo(SDL_GPUDevice* device, RtGpu& gpu, const GpuFrame& f, const View& view, const GBuffer& g)
{
	std::vector<float> reference(static_cast<size_t>(view.width) * view.height, 0.0f);
	for (unsigned frame = 0; frame < 4; ++frame) {
		AoSettings s;
		s.rays = 16;
		s.frame = frame;
		std::string why;
		const double ms = submitFrame(device, [&](SDL_GPUCommandBuffer* c) {
			return gpu.dispatch(c, f.normalDepth, f.point, f.out, rtaoUniforms(view, s, nullptr, gpu.tlasNodes()));
		}, why);
		const std::vector<float> a = ms >= 0 ? downloadR32(device, f.out, view.width, view.height) : std::vector<float> {};
		if (a.size() != reference.size()) {
			return {};
		}
		for (size_t p = 0; p < a.size(); ++p) {
			reference[p] += 0.25f * a[p];
		}
	}
	return aoBlur(reference, g);
}

// The motion scenarios: the view at frame `frame` of `frames`.
struct Motion {
	const char* name;
	View (*at)(const View& a, const View& b, const Vec3f& walk, int frame);
	bool needsSecondView = false;
};

View panned(const View& a, const Vec3f& walk, float metres)
{
	View v = a;
	v.eye = a.eye + walk * metres;
	return v;
}

View turned(const View& a, float radians)
{
	View v = a;
	const float c = std::cos(radians), s = std::sin(radians);
	v.forward = normalize(a.forward * c + a.right * s);
	v.right = normalize(a.right * c - a.forward * s);
	return v;
}

constexpr int kMotionFrames = 48;
constexpr int kMotionCut = 24;

const Motion kMotions[] = {
	{"still", [](const View& a, const View&, const Vec3f&, int) { return a; }},
	{"pan 3cm", [](const View& a, const View&, const Vec3f& w, int f) { return panned(a, w, 0.03f * static_cast<float>(f)); }},
	{"pan 15cm", [](const View& a, const View&, const Vec3f& w, int f) { return panned(a, w, 0.15f * static_cast<float>(f)); }},
	{"turn 3deg", [](const View& a, const View&, const Vec3f&, int f) { return turned(a, 0.0523599f * static_cast<float>(f)); }},
	{"cut", [](const View& a, const View& b, const Vec3f&, int f) { return f < kMotionCut ? a : b; }, true},
};

// How much a world point's AO changes from one frame to the next: frame
// `now`'s pixels reprojected into the frame `before` (bilinear, kept where
// all four texels' depth agrees within 1%), the mean |difference| in 1/255.
// The scenes are static, so a surface's AO only changes by noise: this is
// the flicker, a moving camera's included.
double flicker(const std::vector<float>& now, const GBuffer& g, const View& view, const std::vector<float>& before,
	const GBuffer& pg, const View& pv)
{
	double sum = 0;
	size_t n = 0;
	for (uint32_t y = 0; y < g.height; ++y) {
		for (uint32_t x = 0; x < g.width; ++x) {
			const float depth = g.texels[static_cast<size_t>(y) * g.width + x][3];
			if (depth >= view.farPlane) {
				continue;
			}
			const Vec3f q = view.toWorld(view.viewPosition(x + 0.5f, y + 0.5f, depth)) - pv.eye;
			const float z = dot(q, pv.forward);
			if (z <= 0) {
				continue;
			}
			const float px = (dot(q, pv.right) / z * pv.xScale + 1) * 0.5f * static_cast<float>(pg.width) - 0.5f;
			const float py = (1 - dot(q, pv.up) / z * pv.yScale) * 0.5f * static_cast<float>(pg.height) - 0.5f;
			if (px < 0 || py < 0 || px >= static_cast<float>(pg.width - 1) || py >= static_cast<float>(pg.height - 1)) {
				continue;
			}
			const size_t x0 = static_cast<size_t>(px), y0 = static_cast<size_t>(py);
			const float fx = px - static_cast<float>(x0), fy = py - static_cast<float>(y0);
			float was = 0;
			bool agree = true;
			for (size_t k = 0; k < 4 && agree; ++k) {
				const size_t j = (y0 + k / 2) * pg.width + x0 + k % 2;
				agree = std::fabs(pg.texels[j][3] - z) <= 0.01f * z;
				was += before[j] * (k % 2 ? fx : 1 - fx) * (k / 2 ? fy : 1 - fy);
			}
			if (!agree) {
				continue;
			}
			sum += std::fabs(now[static_cast<size_t>(y) * g.width + x] - was);
			++n;
		}
	}
	return n ? 255 * sum / static_cast<double>(n) : 0;
}

// Each scenario, kMotionFrames frames of the camera moving, against a
// 64-ray reference of each sampled frame's own view: SSIM's mean over the
// sampled frames and its lowest (after a cut: the first frame after it).
int motionBench(SDL_GPUDevice* device, SDL_GPUSampler* point, const Options& o, const TestScene& t)
{
	int status = 0;
	const GpuMode modes[] = {{"gtao", nullptr, true}, {"gtao/2", nullptr, true, true}, {"exact", nullptr},
		{"denoise", nullptr, false, false, true}, {"denoise/2", nullptr, false, true, true},
		{"adapt", nullptr, false, false, true, nullptr, true}, {"adapt/2", nullptr, false, true, true, nullptr, true},
		{"mv", nullptr, false, false, true, nullptr, true, true}, {"mv/2", nullptr, false, true, true, nullptr, true, true},
		{"ghost", nullptr, false, false, true, nullptr, true, true, true},
		{"ghost/2", nullptr, false, true, true, nullptr, true, true, true}};
	constexpr size_t kModes = std::size(modes);
	RtGpu reference(device);
	std::vector<std::unique_ptr<RtGpu>> gpus;
	std::vector<std::unique_ptr<RtHalfRes>> halves;
	GtaoGpu gtao(device);
	for (size_t m = 0; m < kModes; ++m) {
		gpus.push_back(std::make_unique<RtGpu>(device));
		halves.push_back(std::make_unique<RtHalfRes>(device));
	}
	bool ok = reference.upload(t.scene) && gtao.ready();
	for (size_t m = 0; m < kModes; ++m) {
		ok = ok && gpus[m]->upload(t.scene) && (!modes[m].half || halves[m]->ensure(o.width, o.height));
	}
	if (!ok) {
		std::printf("%-12s INVALID: the motion run's scene or targets could not be made\n", t.name.c_str());
		return 1;
	}
	const View a = withSize(t.views[0], o.width, o.height);
	const View b = withSize(t.views.size() > 1 ? t.views[1] : t.views[0], o.width, o.height);
	GpuFrame f;
	f.point = point;
	f.out = reference.createAoTarget(o.width, o.height);
	f.gtaoFull = gtao.createTarget(o.width, o.height);
	f.gtaoHalf = gtao.createTarget((o.width + 1) / 2, (o.height + 1) / 2);
	if (!f.out || !f.gtaoFull || !f.gtaoHalf) {
		std::printf("%-12s INVALID: the motion run's targets could not be made\n", t.name.c_str());
		SDL_ReleaseGPUTexture(device, f.out);
		SDL_ReleaseGPUTexture(device, f.gtaoFull);
		SDL_ReleaseGPUTexture(device, f.gtaoHalf);
		return 1;
	}
	for (const Motion& motion : kMotions) {
		if (motion.needsSecondView && t.views.size() < 2) {
			continue;
		}
		double sum[kModes] {}, lowest[kModes];
		int samples = 0, lowestAt[kModes] {};
		bool valid[kModes];
		std::string why[kModes];
		double flickerSum[kModes] {};
		int flickerFrames = 0;
		std::vector<float> last[kModes];
		GBuffer lastG;
		std::fill(std::begin(lowest), std::end(lowest), 2.0);
		std::fill(std::begin(valid), std::end(valid), true);
		for (size_t m = 0; m < kModes; ++m) {
			gpus[m]->resetHistory();
		}
		View previous;
		for (int frame = 0; frame < kMotionFrames; ++frame) {
			const View view = motion.at(a, b, t.walk, frame);
			const GBuffer g = renderGBuffer(t.scene, view);
			// A camera that walked through geometry (or up to within 0.2 m of
			// it) says nothing about the denoiser: the scenario is void.
			const Vec3f step = view.eye - previous.eye;
			const float stepLength = std::sqrt(dot(step, step));
			Hit wall;
			if (frame > 0 && !motion.needsSecondView && why[0].empty() && stepLength > 0 &&
				t.scene.intersect(Ray {previous.eye, step * (1 / stepLength), 0, stepLength + 0.2f}, wall, true)) {
				std::fill(std::begin(valid), std::end(valid), false);
				std::fill(std::begin(why), std::end(why),
					"the camera ran into geometry at frame " + std::to_string(frame));
			}
			f.normalDepth = uploadGBuffer(device, g);
			f.motion = uploadGBuffer(device, motionVectors(view, g, frame ? previous : view));
			const bool sampled = frame >= 6 && (frame % 6 == 0 || frame == kMotionCut || frame == kMotionFrames - 1);
			const std::vector<float> ref = sampled && f.normalDepth ? referenceAo(device, reference, f, view, g)
																	: std::vector<float> {};
			if (sampled && ref.empty()) {
				std::fill(std::begin(valid), std::end(valid), false);
				std::fill(std::begin(why), std::end(why), std::string("the reference could not be rendered"));
			}
			for (size_t m = 0; m < kModes && f.normalDepth; ++m) {
				if (!valid[m]) {
					continue;
				}
				const double ms = submitFrame(device, [&](SDL_GPUCommandBuffer* c) {
					return recordMode(modes[m], *gpus[m], *halves[m], gtao, f, c, view, frame ? &previous : nullptr,
						static_cast<unsigned>(frame), o.rays, why[m]);
				}, why[m]);
				valid[m] = ms >= 0;
				if (!valid[m]) {
					continue;
				}
				std::vector<float> ao = readMode(device, modes[m], f, g);
				if (sampled) {
					const double q = ssim(ao, ref, g.width, g.height);
					sum[m] += q;
					if (q < lowest[m]) {
						lowest[m] = q;
						lowestAt[m] = frame;
					}
				}
				// From frame 7, once the history has had 6 frames; not across a cut.
				if (frame > 6 && !(motion.needsSecondView && frame == kMotionCut)) {
					flickerSum[m] += flicker(ao, g, view, last[m], lastG, previous);
				}
				last[m] = std::move(ao);
			}
			flickerFrames += frame > 6 && !(motion.needsSecondView && frame == kMotionCut) ? 1 : 0;
			samples += sampled ? 1 : 0;
			if (f.motion) {
				SDL_ReleaseGPUTexture(device, f.motion);
			}
			if (f.normalDepth) {
				SDL_ReleaseGPUTexture(device, f.normalDepth);
			} else {
				std::fill(std::begin(valid), std::end(valid), false);
				std::fill(std::begin(why), std::end(why), std::string("the G-buffer could not be uploaded"));
			}
			previous = view;
			lastG = g;
		}
		for (size_t m = 0; m < kModes; ++m) {
			if (!valid[m]) {
				std::printf("%-12s %-10s %-9s INVALID: %s\n", t.name.c_str(), motion.name, modes[m].name, why[m].c_str());
				status = 1;
				continue;
			}
			std::printf("%-12s %-10s %-9s %9.4f %9.4f %9d %8.2f\n", t.name.c_str(), motion.name, modes[m].name,
				sum[m] / std::max(samples, 1), lowest[m], lowestAt[m], flickerSum[m] / std::max(flickerFrames, 1));
		}
	}
	SDL_ReleaseGPUTexture(device, f.out);
	SDL_ReleaseGPUTexture(device, f.gtaoFull);
	SDL_ReleaseGPUTexture(device, f.gtaoHalf);
	return status;
}

int gpuBench(const Options& o)
{
	if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
		SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
		if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
			std::fprintf(stderr, "no video: %s\n", SDL_GetError());
			return 1;
		}
	}
	SDL_GPUDevice* device = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_MSL, false, nullptr);
	if (!device) {
		std::fprintf(stderr, "no GPU device: %s\n", SDL_GetError());
		return 1;
	}
	std::printf("rtbench --gpu: %s (%s), %ux%u, %d ray(s)/pixel, %d samples, BMA tile %d threshold %.2f\n",
		SDL_GetGPUDeviceDriver(device), SDL_GetCurrentVideoDriver(), o.width, o.height, o.rays, o.samples, o.tile,
		o.threshold);
	// vs gtao: the mean time over full-resolution GTAO's on the same view.
	// "/2": at half resolution, the downsample and the upsample to full size
	// in its time (and for GTAO its 4 x 4 blur, there before the upsample). ssim64 and psnr64: at full size, after the 4x4 blur,
	// against 64 rays a pixel (the denoiser's after the history fills). A
	// mode that didn't run as named (BMA or the denoiser fell back to plain
	// RTAO) or whose submit failed prints INVALID, its times left out, and
	// rtbench exits with 1.
	std::printf("%-12s %-9s %9s %9s %9s %9s %8s %7s\n", "scene", "mode", "mean ms", "median", "p95", "vs gtao", "ssim64",
		"psnr64");
	SDL_GPUSamplerCreateInfo samplerInfo {};
	samplerInfo.min_filter = samplerInfo.mag_filter = SDL_GPU_FILTER_NEAREST;
	samplerInfo.address_mode_u = samplerInfo.address_mode_v = samplerInfo.address_mode_w =
		SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
	SDL_GPUSampler* point = SDL_CreateGPUSampler(device, &samplerInfo);
	int status = 0;
	std::vector<TestScene (*)()> scenes;
	if (o.scene == "all" || o.scene == "cityblock") scenes.push_back(cityBlockScene);
	if (o.scene == "all" || o.scene == "corridor") scenes.push_back(corridorScene);
	{
		RtGpu gpu(device);
		RtHalfRes half(device);
		GtaoGpu gtao(device);
		if (!gtao.ready()) {
			std::fprintf(stderr, "no GTAO pipeline: %s\n", gtao.error().c_str());
			status = 1;
		}
		if (!half.ready()) {
			std::fprintf(stderr, "no half-resolution pipelines: %s\n", half.error().c_str());
			status = 1;
		}
		if (!gpu.ready()) {
			std::fprintf(stderr, "no compute pipelines: %s\n", gpu.error().c_str());
			status = 1;
		}
		const BmaSettings ao {o.tile, o.threshold, false, BmaSettings::Sample::AoRay};
		const BmaSettings cam {o.tile, o.threshold, false, BmaSettings::Sample::CameraRay};
		const BmaSettings camApprox {o.tile, o.threshold, true, BmaSettings::Sample::CameraRay};
		// bmaC+dn: what enhanced.rtaoBma 1 runs (exact BMA, camera rays sample the tiles, then the denoiser).
		const GpuMode modes[] = {
			{"gtao", "gtao", true},
			{"exact", "rtao"},
			{"bma", nullptr, false, false, false, &ao},
			{"bmaC", nullptr, false, false, false, &cam},
			{"bmaC~", nullptr, false, false, false, &camApprox},
			{"denoise", "rtao-denoised", false, false, true},
			{"bmaC+dn", "rtao-bma-denoised", false, false, true, &cam},
			{"gtao/2", "gtao-half", true, true},
			{"exact/2", "rtao-half", false, true},
			{"denoise/2", "rtao-denoised-half", false, true, true},
			{"bmaC+dn/2", "rtao-bma-denoised-half", false, true, true, &cam},
			{"adapt", "rtao-adaptive", false, false, true, nullptr, true},
			{"adapt/2", "rtao-adaptive-half", false, true, true, nullptr, true},
			{"mv", "rtao-motion", false, false, true, nullptr, true, true},
			{"mv/2", "rtao-motion-half", false, true, true, nullptr, true, true},
			{"ghost", "rtao-ghost", false, false, true, nullptr, true, true, true},
			{"ghost/2", "rtao-ghost-half", false, true, true, nullptr, true, true, true},
		};
		for (TestScene (*make)() : gpu.ready() ? scenes : std::vector<TestScene (*)()> {}) {
			const TestScene t = make();
			const double uploadStart = now();
			if (!gpu.upload(t.scene)) {
				std::fprintf(stderr, "upload failed\n");
				status = 1;
				break;
			}
			std::printf("# %s: %u placed triangles, %.1f MB of scene on the GPU, uploaded in %.0f ms\n", t.name.c_str(),
				t.worldTriangles, static_cast<double>(gpu.sceneBytes()) / (1024.0 * 1024.0),
				now() - uploadStart);
			for (size_t vi = 0; vi < t.views.size(); ++vi) {
				const View view = withSize(t.views[vi], o.width, o.height);
				const GBuffer g = renderGBuffer(t.scene, view);
				const HalfGrid grid = halfGrid(view, 0, 0);
				GpuFrame f;
				f.point = point;
				f.normalDepth = uploadGBuffer(device, g);
				f.motion = uploadGBuffer(device, motionVectors(view, g, view)); // a still view: none
				f.out = gpu.createAoTarget(view.width, view.height);
				f.gtaoFull = gtao.ready() ? gtao.createTarget(view.width, view.height) : nullptr;
				f.gtaoHalf = gtao.ready() ? gtao.createTarget(grid.view.width, grid.view.height) : nullptr;
				const bool halfReady = half.ensure(view.width, view.height);
				const std::string tag = t.name + "-" + std::to_string(vi);
				const std::vector<float> reference =
					f.normalDepth && f.out ? referenceAo(device, gpu, f, view, g) : std::vector<float> {};
				double gtaoMean = 0;
				for (const GpuMode& mode : reference.empty() ? std::vector<GpuMode> {} : std::vector<GpuMode>(std::begin(modes), std::end(modes))) {
					const char* unready = mode.gtao && (!f.gtaoFull || !f.gtaoHalf) ? "no GTAO pass"
						: mode.half && !halfReady                                   ? "no half-resolution targets"
																					: nullptr;
					if (unready) {
						std::printf("%-12s %-9s INVALID: %s\n", tag.c_str(), mode.name, unready);
						status = 1;
						continue;
					}
					// The denoiser's history fills over the warm-up and the
					// timed frames; the others time frames 0.. after 3 to warm up.
					const int warm = 3;
					const int count = mode.denoise ? std::max(o.samples, static_cast<int>(kRtaoHistoryFrames) + 1) - warm
												   : o.samples;
					gpu.resetHistory();
					std::vector<double> ms;
					std::string why;
					bool ok = true;
					for (int i = 0; i < warm + count && ok; ++i) {
						const unsigned frame = static_cast<unsigned>(mode.denoise ? i : std::max(i - warm, 0));
						const double m = submitFrame(device, [&](SDL_GPUCommandBuffer* c) {
							return recordMode(mode, gpu, half, gtao, f, c, view, mode.denoise && i ? &view : nullptr, frame,
								o.rays, why);
						}, why);
						ok = m >= 0;
						if (ok && i >= warm) {
							ms.push_back(m);
						}
					}
					// The undenoised modes' image: frame 0's, as the reference sees it.
					if (ok && !mode.denoise) {
						ok = submitFrame(device, [&](SDL_GPUCommandBuffer* c) {
							return recordMode(mode, gpu, half, gtao, f, c, view, nullptr, 0, o.rays, why);
						}, why) >= 0;
					}
					if (!ok) {
						std::printf("%-12s %-9s INVALID: %s\n", tag.c_str(), mode.name, why.c_str());
						status = 1;
						continue;
					}
					const std::vector<float> blurred = readMode(device, mode, f, g);
					if (mode.file) {
						writeGrey(o.out + "/" + tag + "-gpu-ao-" + mode.file + ".png", blurred, g.width, g.height);
					}
					const Timing tm = timing(ms);
					if (mode.gtao && !mode.half) {
						gtaoMean = tm.mean;
						std::printf("%-12s %-9s %9.2f %9.2f %9.2f %9s %8.4f %7.1f\n", tag.c_str(), mode.name, tm.mean,
							tm.median, tm.p95, "-", ssim(blurred, reference, g.width, g.height), psnr(blurred, reference));
					} else {
						std::printf("%-12s %-9s %9.2f %9.2f %9.2f %8.2fx %8.4f %7.1f\n", tag.c_str(), mode.name, tm.mean,
							tm.median, tm.p95, gtaoMean > 0 ? tm.mean / gtaoMean : 0.0,
							ssim(blurred, reference, g.width, g.height), psnr(blurred, reference));
					}
				}
				if (reference.empty()) {
					std::printf("%-12s INVALID: the 64-ray reference could not be rendered\n", tag.c_str());
					status = 1;
				}
				for (SDL_GPUTexture* texture : {f.normalDepth, f.motion, f.out, f.gtaoFull, f.gtaoHalf}) {
					if (texture) {
						SDL_ReleaseGPUTexture(device, texture);
					}
				}
			}
		}
	}
	if (o.motion && status == 0) {
		// Motion: each scenario's SSIM against its own frames' 64-ray references.
		std::printf("\n# motion: %d frames each, SSIM against 64 rays of the same frame, sampled every 6th frame "
					"(and the first after the cut) from frame 6; flicker: a surface's mean AO change between frames, in 1/255, "
					"from frame 7\n",
			kMotionFrames);
		std::printf("%-12s %-10s %-9s %9s %9s %9s %8s\n", "scene", "motion", "mode", "ssim mean", "ssim min", "at frame",
			"flicker");
		for (TestScene (*make)() : scenes) {
			status = std::max(status, motionBench(device, point, o, make()));
		}
	}
	SDL_ReleaseGPUSampler(device, point);
	SDL_DestroyGPUDevice(device);
	SDL_QuitSubSystem(SDL_INIT_VIDEO);
	return status;
}

// The GPU for --dynamic 1 --gpu 1 and --skinned 1 --gpu 1: a device, its
// point sampler, and one view's G-buffer and AO target.
struct GpuDynamic {
	SDL_GPUDevice* device = nullptr;
	SDL_GPUSampler* point = nullptr;
	SDL_GPUTexture* normalDepth = nullptr;
	SDL_GPUTexture* out = nullptr;
	std::unique_ptr<RtGpu> gpu;
	View view;

	GpuDynamic(const View& v, const GBuffer& g) : view(v)
	{
		if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
			SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
			if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
				std::fprintf(stderr, "no video: %s\n", SDL_GetError());
				return;
			}
		}
		device = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_MSL, false, nullptr);
		if (!device) {
			std::fprintf(stderr, "no GPU device: %s\n", SDL_GetError());
			return;
		}
		SDL_GPUSamplerCreateInfo info {};
		info.min_filter = info.mag_filter = SDL_GPU_FILTER_NEAREST;
		info.address_mode_u = info.address_mode_v = info.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
		point = SDL_CreateGPUSampler(device, &info);
		gpu = std::make_unique<RtGpu>(device);
		normalDepth = uploadGBuffer(device, g);
		out = gpu->createAoTarget(view.width, view.height);
	}
	~GpuDynamic()
	{
		gpu.reset();
		for (SDL_GPUTexture* texture : {normalDepth, out}) {
			if (texture) SDL_ReleaseGPUTexture(device, texture);
		}
		if (point) SDL_ReleaseGPUSampler(device, point);
		if (device) {
			SDL_DestroyGPUDevice(device);
			SDL_QuitSubSystem(SDL_INIT_VIDEO);
		}
	}
	bool ready() const { return device && point && gpu && gpu->ready() && normalDepth && out; }
	// The view's G-buffer with the moving objects in it.
	bool setGBuffer(const GBuffer& g)
	{
		if (normalDepth) SDL_ReleaseGPUTexture(device, normalDepth);
		normalDepth = uploadGBuffer(device, g);
		return normalDepth != nullptr;
	}
	const char* driver() const { return device ? SDL_GetGPUDeviceDriver(device) : "none"; }

	// One frame's moving objects: the TLAS room and the skinned BLASes in
	// one submit, timed by its fence (-1 when it failed).
	// With `cull` (enhanced.rtaoCull) each job is tested against the G-buffer.
	// `stages` other than kDeformAll: the profile's one stage (RtGpu::deform),
	// with the TLAS room copied only with kDeformUpload.
	double update(const Scene& scene, const std::vector<DeformJob>& jobs, const std::vector<Mat4>& palette,
		uint32_t* bytes = nullptr, DeformGpuStats* stats = nullptr, bool cull = false, uint32_t stages = kDeformAll)
	{
		SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(device);
		if (!commands) return -1;
		DeformCull test;
		test.normalDepth = normalDepth;
		test.sampler = point;
		if (((stages & kDeformUpload) && !gpu->updateDynamic(commands, scene, bytes)) ||
			(!jobs.empty() && !gpu->deform(commands, jobs, palette, stats, cull ? &test : nullptr, stages))) {
			SDL_CancelGPUCommandBuffer(commands);
			return -1;
		}
		return submitAndWaitMs(device, commands);
	}
	// An empty submit's median time over `samples`: the fence's own wait,
	// part of every time above (SDL GPU has no timestamp queries).
	double fence(int samples)
	{
		std::vector<double> ms;
		for (int i = 0; i < samples; ++i) {
			SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(device);
			if (!commands) return -1;
			const double m = submitAndWaitMs(device, commands);
			if (m < 0) return -1;
			ms.push_back(m);
		}
		return timing(ms).median;
	}
	// Exact RTAO's median time over `samples` submits (frames 0..), and frame
	// 0's AO in `ao` (-1 when a submit failed).
	double ao(int rays, int samples, std::vector<float>* ao)
	{
		std::vector<double> ms;
		for (int i = 0; i <= samples; ++i) {
			AoSettings s;
			s.rays = rays;
			s.frame = static_cast<unsigned>(i == samples ? 0 : i);
			SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(device);
			if (!commands) return -1;
			if (!gpu->dispatch(commands, normalDepth, point, out, rtaoUniforms(view, s, nullptr, gpu->tlasNodes()))) {
				SDL_CancelGPUCommandBuffer(commands);
				return -1;
			}
			const double m = submitAndWaitMs(device, commands);
			if (m < 0) return -1;
			if (i < samples) ms.push_back(m);
		}
		if (ao) *ao = downloadR32(device, out, view.width, view.height);
		return timing(ms).median;
	}
};

double median(std::vector<double> ms)
{
	if (ms.empty()) return -1;
	std::sort(ms.begin(), ms.end());
	return ms[ms.size() / 2];
}
#endif

// The ground under (x, z) in `scene`: a ray down onto its static instances.
float groundAt(const Scene& scene, float x, float z)
{
	Hit hit;
	const Ray down {{x, 60, z}, {0, -1, 0}, 0, 200};
	return scene.intersect(down, hit, false, nullptr, kRoot, kNoNode, nullptr, false) ? 60 - hit.t : 0.0f;
}

// CPU RTAO at `view`: its mean time over --frames, nodes per ray, frame 0's AO.
std::pair<double, double> cpuAo(const Options& o, const Scene& scene, const View& view, std::vector<float>* ao)
{
	const GBuffer g = renderGBuffer(scene, view);
	double ms = 0;
	TraceStats stats;
	for (int f = 0; f < o.frames; ++f) {
		AoSettings settings;
		settings.rays = o.rays;
		settings.frame = static_cast<unsigned>(f);
		settings.threads = o.threads;
		const AoResult r = rtao(scene, view, g, settings);
		ms += r.milliseconds;
		stats.add(r.stats);
		if (ao && f == 0) *ao = r.ao;
	}
	return {ms / o.frames, perRay(stats.nodes, stats.rays)};
}

} // namespace

// --dynamic: see the top.
int dynamicBench(const Options& o)
{
	constexpr int kFrames = 60;
	constexpr float kPi = 3.14159265f;
	constexpr uint32_t kRoom = 512;
	const TestScene none = cityBlockScene(CityVehicles {});
	const View view = withSize(none.views[0], o.width, o.height);
#ifdef RTBENCH_GPU
	std::unique_ptr<GpuDynamic> gpu;
	if (o.gpu) {
		gpu = std::make_unique<GpuDynamic>(view, renderGBuffer(none.scene, view));
		if (!gpu->ready()) {
			std::fprintf(stderr, "no GPU for --dynamic: %s\n", gpu->gpu ? gpu->gpu->error().c_str() : "no device");
			return 1;
		}
	}
#else
	if (o.gpu) {
		std::fprintf(stderr, "rtbench was built without the renderer (SDL3): no --gpu\n");
		return 2;
	}
#endif
	std::printf("rtbench --dynamic: city block, %ux%u, %d ray(s)/pixel, %d frames driving, room for %u%s%s\n", o.width,
		o.height, o.rays, kFrames, kRoom, o.gpu ? ", GPU: " : "",
#ifdef RTBENCH_GPU
		gpu ? gpu->driver() : ""
#else
		""
#endif
	);
	std::printf("%5s %6s %9s %9s %9s %8s %8s | %9s %9s %9s | %9s %9s %9s | %7s", "tanks", "placed", "build ms",
		"refit ms", "worst ms", "rebuilt", "B/frame", "ms room", "ms baked", "ms none", "n/r room", "n/r baked",
		"n/r none", "differ");
	std::printf(o.gpu ? " | %9s %9s %9s\n" : "\n", "gpu upd", "gpu room", "gpu none");
#ifdef RTBENCH_GPU
	if (gpu) {
		std::printf("# an empty submit waits %.3f ms for its fence: part of each gpu column (no timestamp queries)\n",
			gpu->fence(o.samples));
	}
#endif
	const auto [noneMs, noneNodes] = cpuAo(o, none.scene, view, nullptr);
	for (const int tanks : {10, 25, 50, 100, 200}) {
		TestScene moving = cityBlockScene(CityVehicles {kRoom, {}});
#ifdef RTBENCH_GPU
		std::vector<double> updateMs;
		if (gpu && !gpu->gpu->upload(moving.scene)) {
			std::fprintf(stderr, "upload failed\n");
			return 1;
		}
#endif
		DynamicTlas tlas;
		std::vector<DynamicInstance> objects;
		std::vector<std::pair<uint32_t, Mat4>> baked;
		double buildMs = 0, refitMs = 0, worstMs = 0;
		int refits = 0, rebuilt = 0;
		DynamicStats stats;
		for (int frame = 0; frame < kFrames; ++frame) {
			objects.clear();
			baked.clear();
			for (int i = 0; i < tanks; ++i) {
				// Rings 8 to 28 m round the square, 8 m/s at 60 frames a second.
				const float radius = 8 + 20 * static_cast<float>(i % 11) / 10;
				const float angle = 2 * kPi * static_cast<float>(i) / static_cast<float>(tanks) +
					static_cast<float>(frame) * (8.0f / 60) / radius;
				const float x = radius * std::cos(angle), z = radius * std::sin(angle);
				const Mat4 hull = Mat4::yawPitchRoll(-angle * 180 / kPi, 0, 0) *
					Mat4::translation({x, groundAt(none.scene, x, z) - 0.1f, z});
				const Mat4 turret = Mat4::yawPitchRoll(static_cast<float>(frame * 2 + i * 37), 0, 0) *
					Mat4::translation({0, 1.9f, 0}) * hull;
				objects.push_back({moving.hullMesh, hull});
				objects.push_back({moving.turretMesh, turret});
				baked.push_back({0, hull});
				baked.push_back({1, turret});
			}
			const double start = now();
			stats = tlas.update(moving.scene, objects);
			const double ms = now() - start;
			if (frame == 0) {
				buildMs = ms;
			} else if (stats.rebuilt) {
				++rebuilt;
			} else {
				refitMs += ms;
				worstMs = std::max(worstMs, ms);
				++refits;
			}
#ifdef RTBENCH_GPU
			if (gpu) {
				const double m = gpu->update(moving.scene, {}, {});
				if (m < 0) {
					std::fprintf(stderr, "the TLAS room's upload failed\n");
					return 1;
				}
				if (frame > 0) updateMs.push_back(m);
			}
#endif
		}
		const uint32_t bytes = moving.scene.dynamicUsedNodes * static_cast<uint32_t>(sizeof(BvhNode)) +
			moving.scene.dynamicCount * 64u; // RtGpu.h GpuInstance
		const TestScene bakedScene = cityBlockScene(CityVehicles {0, baked});
		std::vector<float> roomAo, bakedAo;
		const auto [roomMs, roomNodes] = cpuAo(o, moving.scene, view, &roomAo);
		const auto [bakedMs, bakedNodes] = cpuAo(o, bakedScene.scene, view, &bakedAo);
		size_t differ = 0;
		for (size_t i = 0; i < roomAo.size() && i < bakedAo.size(); ++i) {
			differ += std::fabs(roomAo[i] - bakedAo[i]) > 1e-4f ? 1 : 0;
		}
		std::printf("%5d %6u %9.3f %9.3f %9.3f %8d %8u | %9.1f %9.1f %9.1f | %9.1f %9.1f %9.1f | %7zu", tanks,
			stats.placed, buildMs, refits ? refitMs / refits : 0.0, worstMs, rebuilt, bytes, roomMs, bakedMs, noneMs,
			roomNodes, bakedNodes, noneNodes, differ);
#ifdef RTBENCH_GPU
		if (gpu) {
			// Both with the tanks' G-buffer: the second TLAS's cost alone.
			gpu->setGBuffer(renderGBuffer(moving.scene, view));
			const double room = gpu->ao(o.rays, o.samples, nullptr);
			tlas.update(moving.scene, {});
			const double emptied = gpu->update(moving.scene, {}, {});
			const double without = emptied < 0 ? -1 : gpu->ao(o.rays, o.samples, nullptr);
			std::printf(" | %9.3f %9.2f %9.2f", median(updateMs), room, without);
		}
#endif
		std::printf("\n");
	}
	return 0;
}

// --skinned: see the top.
int skinnedBench(const Options& o)
{
	constexpr int kFrames = 60;
	constexpr float kPi = 3.14159265f;
	const TestSoldier soldier = testSoldier(o.lod);
	// A coarser LOD: its hits nearer than its slack off LOD 0 ignored, as
	// the game's (the G-buffer here is the traced LOD's own, so this costs
	// only the shade within it; the false self-shade is the tests').
	const float slack = o.lod > 0 ? lodSlack(testSoldier(0).mesh, soldier.mesh) : 0.0f;
	const double topologyStart = now();
	const std::shared_ptr<const DeformTopology> topology = buildDeformTopology(soldier.mesh, slack);
	const double topologyMs = now() - topologyStart;
	const uint32_t triangles = static_cast<uint32_t>(topology->leafTriangles.size());
	const uint32_t nodeCount = static_cast<uint32_t>(topology->nodes.size());
	// The refitted tree against one built for the pose, over a stride.
	double sahSum = 0, sahWorst = 0;
	int poses = 0;
	for (int i = 0; i < 20; ++i) {
		const std::vector<Mat4> palette = testSoldierPose(soldier, 0.05f * static_cast<float>(i));
		Blas deformed;
		deformBlas(*topology, palette, deformed);
		MeshInput posed;
		skinPositions(topology->mesh, palette, posed.positions);
		posed.indices = topology->mesh.indices;
		const double ratio = bvhCost(deformed.nodes) / bvhCost(buildBlas(posed)->nodes);
		sahSum += ratio;
		sahWorst = std::max(sahWorst, ratio);
		++poses;
	}
	const TestScene none = cityBlockScene(CityVehicles {});
	const View view = withSize(none.views[0], o.width, o.height);
#ifdef RTBENCH_GPU
	std::unique_ptr<GpuDynamic> gpu;
	if (o.gpu) {
		gpu = std::make_unique<GpuDynamic>(view, renderGBuffer(none.scene, view));
		if (!gpu->ready()) {
			std::fprintf(stderr, "no GPU for --skinned: %s\n", gpu->gpu ? gpu->gpu->error().c_str() : "no device");
			return 1;
		}
	}
#else
	if (o.gpu) {
		std::fprintf(stderr, "rtbench was built without the renderer (SDL3): no --gpu\n");
		return 2;
	}
#endif
	std::printf("rtbench --skinned: city block, %ux%u, %d ray(s)/pixel, %d frames walking%s%s\n", o.width, o.height,
		o.rays, kFrames, o.gpu ? ", GPU: " : "",
#ifdef RTBENCH_GPU
		gpu ? gpu->driver() : ""
#else
		""
#endif
	);
	std::printf("# soldier: LOD %d, %u triangles, %u nodes, %zu bones, slack %.3f m, tree built once in %.2f ms; "
				"refitted SAH over rebuilt: %.3f mean, %.3f worst over %d poses\n",
		o.lod, triangles, nodeCount, soldier.parents.size(), slack, topologyMs, sahSum / poses, sahWorst, poses);
	std::printf("%5s %6s %9s %9s %9s %8s %8s | %9s %9s | %9s %9s", "solds", "placed", "place ms", "worst ms",
		"cpu skin", "B/frame", "B cpu", "ms room", "ms none", "n/r room", "n/r none");
	std::printf(o.gpu ? " | %9s %9s %9s %7s %8s | %6s %9s %7s | %7s %7s %7s %7s %7s\n" : "\n", "gpu upd", "gpu room",
		"gpu none", "differ", "max err", "culled", "upd cull", "differ", "upload", "skin", "refit", "sk+rf", "trace+");
	double fenceMs = 0;
#ifdef RTBENCH_GPU
	if (gpu) {
		fenceMs = std::max(0.0, gpu->fence(o.samples));
		std::printf("# an empty submit waits %.3f ms for its fence: part of each gpu column (no timestamp queries); "
					"upload, skin, refit and sk+rf are each alone in a submit, less that wait\n",
			fenceMs);
	}
#endif
	const auto [noneMs, noneNodes] = cpuAo(o, none.scene, view, nullptr);
	for (const int count : {16, 32, 64, 128}) {
		const uint32_t n = static_cast<uint32_t>(count);
		TestScene moving = cityBlockScene(CityVehicles {n, {}, n * triangles});
#ifdef RTBENCH_GPU
		std::vector<double> updateMs;
		if (gpu && !gpu->gpu->upload(moving.scene)) {
			std::fprintf(stderr, "upload failed\n");
			return 1;
		}
#endif
		DynamicTlas tlas;
		std::vector<DynamicInstance> objects;
		std::vector<DeformJob> jobs;
		std::vector<std::vector<Mat4>> poses(n);
		std::vector<Mat4> palette;
		double placeMs = 0, worstMs = 0, skinMs = 0;
		DynamicStats stats;
		uint32_t gpuBytes = 0;
		for (int frame = 0; frame < kFrames; ++frame) {
			// The animation's poses (the game's, there already): not timed.
			for (uint32_t i = 0; i < n; ++i) {
				poses[i] = testSoldierPose(soldier, static_cast<float>(frame) / 60 + 0.37f * static_cast<float>(i));
			}
			const double start = now();
			moving.scene.clearDeformable();
			objects.clear();
			jobs.clear();
			palette.clear();
			for (uint32_t i = 0; i < n; ++i) {
				// Rings 6 to 26 m round the square, 1.5 m/s at 60 frames a second.
				const float radius = 6 + 20 * static_cast<float>(i % 9) / 8;
				const float angle = 2 * kPi * static_cast<float>(i) / static_cast<float>(n) +
					static_cast<float>(frame) * (1.5f / 60) / radius;
				const float x = radius * std::cos(angle), z = radius * std::sin(angle);
				DeformJob job;
				job.topology = topology;
				job.paletteFirst = static_cast<uint32_t>(palette.size());
				if (!moving.scene.allocateDeformable(nodeCount, triangles, job.nodeBase, job.triangleBase)) {
					continue;
				}
				palette.insert(palette.end(), poses[i].begin(), poses[i].end());
				jobs.push_back(job);
				DynamicInstance object;
				object.root = job.nodeBase;
				object.bounds = posedBounds(*topology, poses[i]);
				object.world = Mat4::yawPitchRoll(-angle * 180 / kPi, 0, 0) *
					Mat4::translation({x, groundAt(none.scene, x, z), z});
				object.key = 1 + i;
				object.tMin = slack;
				objects.push_back(object);
			}
			stats = tlas.update(moving.scene, objects);
			const double ms = now() - start;
			if (frame > 0) {
				placeMs += ms;
				worstMs = std::max(worstMs, ms);
			}
			// What skinning them on the CPU would add.
			const double skinStart = now();
			Blas deformed;
			for (uint32_t i = 0; i < n; ++i) {
				deformBlas(*topology, poses[i], deformed);
			}
			skinMs += now() - skinStart;
#ifdef RTBENCH_GPU
			if (gpu) {
				uint32_t bytes = 0;
				DeformGpuStats deformStats;
				const double m = gpu->update(moving.scene, jobs, palette, &bytes, &deformStats);
				if (m < 0) {
					std::fprintf(stderr, "the soldiers' update failed\n");
					return 1;
				}
				if (frame > 0) updateMs.push_back(m);
				gpuBytes = bytes + deformStats.frameBytes;
				if (frame == 0 && count == 16) {
					std::printf("# the soldier's tree on the GPU once: %u bytes\n", deformStats.topologyBytes);
				}
			}
#endif
		}
		// The GPU path's bytes a frame: the palette (three columns a bone),
		// the jobs and the TLAS room; the CPU path's: its BLASes as well.
		const uint32_t room = moving.scene.dynamicUsedNodes * static_cast<uint32_t>(sizeof(BvhNode)) +
			moving.scene.dynamicCount * 64u; // RtGpu.h GpuInstance
		const uint32_t bytes = gpuBytes ? gpuBytes : static_cast<uint32_t>(palette.size()) * 48 +
			static_cast<uint32_t>(jobs.size()) * 64 + room;
		const uint32_t cpuBytes = room + moving.scene.deformUsedNodes * static_cast<uint32_t>(sizeof(BvhNode)) +
			moving.scene.deformUsedTriangles * static_cast<uint32_t>(sizeof(Triangle));
		// The last frame with its BLASes skinned on the CPU (the same room,
		// the same TLAS): the AO's reference.
		Scene cpuScene = moving.scene;
		cpuScene.clearDeformable();
		for (uint32_t i = 0; i < jobs.size(); ++i) {
			Blas deformed;
			deformBlas(*topology, poses[i], deformed);
			cpuScene.placeDeformable(deformed);
		}
		std::vector<float> cpuAoImage;
		const auto [roomMs, roomNodes] = cpuAo(o, cpuScene, view, &cpuAoImage);
		std::printf("%5d %6u %9.3f %9.3f %9.3f %8u %8u | %9.1f %9.1f | %9.1f %9.1f", count, stats.placed,
			placeMs / (kFrames - 1), worstMs, skinMs / kFrames, bytes, cpuBytes, roomMs, noneMs, roomNodes, noneNodes);
#ifdef RTBENCH_GPU
		if (gpu) {
			// The update's stages apart, each alone in a submit over the last
			// frame (SDL GPU has no timestamp queries): the copies (the
			// palettes, the jobs, the TLAS room), the skinning, the refit,
			// and the two in one dispatch as the game runs them.
			double stageMs[4] {};
			const uint32_t stageSets[4] = {kDeformUpload, kDeformSkin, kDeformRefit, kDeformSkin | kDeformRefit};
			for (int k = 0; k < 4; ++k) {
				std::vector<double> ms;
				for (int i = 0; i < o.samples; ++i) {
					const double m = gpu->update(moving.scene, jobs, palette, nullptr, nullptr, false, stageSets[k]);
					if (m < 0) {
						std::fprintf(stderr, "the soldiers' update failed (stage %u)\n", stageSets[k]);
						return 1;
					}
					ms.push_back(m);
				}
				stageMs[k] = std::max(0.0, median(ms) - fenceMs);
			}
			// Both with the soldiers' G-buffer, the CPU's: the same pixels traced.
			gpu->setGBuffer(renderGBuffer(cpuScene, view));
			std::vector<float> gpuAoImage;
			const double withSoldiers = gpu->ao(o.rays, o.samples, &gpuAoImage);
			size_t differ = 0;
			float worstError = 0;
			for (size_t i = 0; i < gpuAoImage.size() && i < cpuAoImage.size(); ++i) {
				const float e = std::fabs(gpuAoImage[i] - cpuAoImage[i]);
				differ += e > 1e-3f ? 1 : 0;
				worstError = std::max(worstError, e);
			}
			// enhanced.rtaoCull on the last frame: the soldiers none of whose
			// AO rays reach a surface in view, their update, and the AO
			// with them left out (the CPU's, every one skinned, again).
			const GBuffer g = renderGBuffer(cpuScene, view);
			uint32_t culled = 0;
			for (size_t i = 0; i < jobs.size(); ++i) {
				jobs[i].reach = surfaceReach(view, placedBox(objects[i].bounds, objects[i].world), 1.5f);
				culled += surfaceInReach(g, jobs[i].reach, 1) ? 0 : 1;
			}
			std::vector<double> cullMs;
			for (int i = 0; i < o.samples; ++i) {
				const double m = gpu->update(moving.scene, jobs, palette, nullptr, nullptr, true);
				if (m < 0) {
					std::fprintf(stderr, "the soldiers' update failed\n");
					return 1;
				}
				cullMs.push_back(m);
			}
			std::vector<float> culledAo;
			gpu->ao(o.rays, 1, &culledAo);
			size_t culledDiffer = 0;
			for (size_t i = 0; i < culledAo.size() && i < cpuAoImage.size(); ++i) {
				culledDiffer += std::fabs(culledAo[i] - cpuAoImage[i]) > 1e-3f ? 1 : 0;
			}
			moving.scene.clearDeformable();
			tlas.update(moving.scene, {});
			const double emptied = gpu->update(moving.scene, {}, {});
			const double without = emptied < 0 ? -1 : gpu->ao(o.rays, o.samples, nullptr);
			std::printf(" | %9.3f %9.2f %9.2f %7zu %8.4f | %6u %9.3f %7zu | %7.3f %7.3f %7.3f %7.3f %7.3f", median(updateMs),
				withSoldiers, without, differ, worstError, culled, median(cullMs), culledDiffer, stageMs[0], stageMs[1],
				stageMs[2], stageMs[3], without < 0 ? -1.0 : withSoldiers - without);
		}
#endif
		std::printf("\n");
	}
	return 0;
}

int main(int argc, char** argv)
{
	Options o;
	for (int i = 1; i + 1 < argc; i += 2) {
		const std::string k = argv[i], v = argv[i + 1];
		if (k == "--width") o.width = static_cast<uint32_t>(std::atoi(v.c_str()));
		else if (k == "--height") o.height = static_cast<uint32_t>(std::atoi(v.c_str()));
		else if (k == "--rays") o.rays = std::atoi(v.c_str());
		else if (k == "--frames") o.frames = std::max(1, std::atoi(v.c_str()));
		else if (k == "--threads") o.threads = std::atoi(v.c_str());
		else if (k == "--tile") o.tile = std::atoi(v.c_str());
		else if (k == "--threshold") o.threshold = static_cast<float>(std::atof(v.c_str()));
		else if (k == "--out") o.out = v;
		else if (k == "--scene") o.scene = v;
		else if (k == "--gpu") o.gpu = std::atoi(v.c_str()) != 0;
		else if (k == "--motion") o.motion = std::atoi(v.c_str()) != 0;
		else if (k == "--samples") o.samples = std::max(1, std::atoi(v.c_str()));
		else if (k == "--dynamic") o.dynamic = std::atoi(v.c_str()) != 0;
		else if (k == "--skinned") o.skinned = std::atoi(v.c_str()) != 0;
		else if (k == "--lod") o.lod = std::clamp(std::atoi(v.c_str()), 0, 2);
		else {
			std::fprintf(stderr, "unknown option %s\n", k.c_str());
			return 2;
		}
	}
	std::filesystem::create_directories(o.out);
	if (o.dynamic) {
		return dynamicBench(o);
	}
	if (o.skinned) {
		return skinnedBench(o);
	}
	if (o.gpu) {
#ifdef RTBENCH_GPU
		return gpuBench(o);
#else
		std::fprintf(stderr, "rtbench was built without the renderer (SDL3): no --gpu\n");
		return 2;
#endif
	}
	std::printf("rtbench %ux%u, %d ray(s)/pixel, %d frame(s), BMA tile %d threshold %.2f\n", o.width, o.height, o.rays,
		o.frames, o.tile, o.threshold);
	std::printf("%-12s %-6s %9s %9s %9s %9s %9s %8s %8s %8s %7s %7s %7s\n", "scene", "mode", "ms", "nodes/ray", "tris/ray",
		"work/ray", "vs exact", "mapped", "same", "ssim", "psnr", "ssimB", "psnrB");
	const auto scenes = [&] {
		std::vector<TestScene (*)()> s;
		if (o.scene == "all" || o.scene == "cityblock") s.push_back(cityBlockScene);
		if (o.scene == "all" || o.scene == "corridor") s.push_back(corridorScene);
		return s;
	}();
	for (TestScene (*make)() : scenes) {
		const double buildStart = now();
		const TestScene t = make();
		const double buildMs = now() - buildStart;
		std::printf("# %s: %u mesh triangles, %u placed, %zu instances, %zu nodes, %.1f MB, built in %.0f ms\n", t.name.c_str(),
			t.meshTriangles, t.worldTriangles, t.scene.instances.size(), t.scene.nodes.size(),
			static_cast<double>(t.scene.bytes()) / (1024.0 * 1024.0), buildMs);
		for (size_t vi = 0; vi < t.views.size(); ++vi) {
			const View view = withSize(t.views[vi], o.width, o.height);
			const GBuffer g = renderGBuffer(t.scene, view);
			const std::string tag = t.name + "-" + std::to_string(vi);
			struct Run {
				const char* name = "";
				const BmaSettings* bma = nullptr;
				double ms = 0;
				TraceStats stats;
				BmaStats bmaStats;
				std::vector<float> ao, blurred;
				double ssim = 0, psnr = 0, ssimB = 0, psnrB = 0;
				uint64_t same = 0;
			};
			BmaSettings exactBma {o.tile, o.threshold, false, BmaSettings::Sample::AoRay};
			BmaSettings approxBma {o.tile, o.threshold, true, BmaSettings::Sample::AoRay};
			BmaSettings camBma {o.tile, o.threshold, false, BmaSettings::Sample::CameraRay};
			BmaSettings camApproxBma {o.tile, o.threshold, true, BmaSettings::Sample::CameraRay};
			Run runs[5];
			runs[0].name = "exact", runs[0].bma = nullptr;
			runs[1].name = "bma", runs[1].bma = &exactBma;
			runs[2].name = "bma~", runs[2].bma = &approxBma;
			runs[3].name = "bmaC", runs[3].bma = &camBma;
			runs[4].name = "bmaC~", runs[4].bma = &camApproxBma;
			double gtaoMs = 0;
			std::vector<float> gtaoBlurred;
			for (int f = 0; f < o.frames; ++f) {
				const double gs = now();
				const std::vector<float> raw = gtao(view, g, static_cast<unsigned>(f));
				gtaoMs += now() - gs;
				if (f == 0) gtaoBlurred = aoBlur(raw, g);
				for (Run& r : runs) {
					AoSettings s;
					s.rays = o.rays;
					s.frame = static_cast<unsigned>(f);
					s.threads = o.threads;
					AoResult a = rtao(t.scene, view, g, s, r.bma);
					r.ms += a.milliseconds;
					r.stats.add(a.stats);
					r.bmaStats = a.bma;
					if (f == 0) {
						r.ao = std::move(a.ao);
						r.blurred = aoBlur(r.ao, g);
					}
				}
			}
			const Run& exact = runs[0];
			for (Run& r : runs) {
				r.ssim = ssim(r.ao, exact.ao, g.width, g.height);
				r.psnr = psnr(r.ao, exact.ao);
				r.ssimB = ssim(r.blurred, exact.blurred, g.width, g.height);
				r.psnrB = psnr(r.blurred, exact.blurred);
				for (size_t i = 0; i < r.ao.size(); ++i) r.same += r.ao[i] == exact.ao[i] ? 1 : 0;
			}
			std::printf("%-12s %-6s %9.1f %9s %9s %9s %9s %8s %8s %8.4f %7.1f %7s %7s\n", tag.c_str(), "gtao", gtaoMs / o.frames,
				"-", "-", "-", "-", "-", "-", ssim(gtaoBlurred, exact.blurred, g.width, g.height),
				psnr(gtaoBlurred, exact.blurred), "-", "-");
			const double exactWork = perRay(exact.stats.nodes + exact.stats.triangles, exact.stats.rays);
			for (const Run& r : runs) {
				const double work = perRay(r.stats.nodes + r.stats.triangles, r.stats.rays);
				char mapped[32] = "-";
				if (r.bma && r.bmaStats.tiles) {
					std::snprintf(mapped, sizeof mapped, "%.0f%%", 100.0 * static_cast<double>(r.bmaStats.mapped) / static_cast<double>(r.bmaStats.tiles));
				}
				std::printf("%-12s %-6s %9.1f %9.2f %9.2f %9.2f %8.3fx %8s %7.3f%% %8.4f %7.1f %7.4f %7.1f\n", tag.c_str(), r.name,
					r.ms / o.frames, perRay(r.stats.nodes, r.stats.rays), perRay(r.stats.triangles, r.stats.rays), work,
					work > 0 ? exactWork / work : 0.0, mapped, 100.0 * static_cast<double>(r.same) / static_cast<double>(r.ao.size()),
					r.ssim, r.psnr, r.ssimB, r.psnrB);
			}
			const std::string base = o.out + "/" + tag;
			writeGrey(base + "-ao-gtao.png", gtaoBlurred, g.width, g.height);
			writeGrey(base + "-ao-rtao.png", exact.blurred, g.width, g.height);
			writeGrey(base + "-ao-rtao-bma.png", runs[1].blurred, g.width, g.height);
			// The approximate mode that changed more of the image.
			const Run& approx = runs[4].same < runs[2].same ? runs[4] : runs[2];
			writeGrey(base + "-ao-rtao-bma-approx.png", approx.blurred, g.width, g.height);
			std::vector<float> diff(exact.blurred.size());
			for (size_t i = 0; i < diff.size(); ++i) diff[i] = std::fabs(approx.blurred[i] - exact.blurred[i]);
			writeGrey(base + "-diff-bma-approx-x4.png", diff, g.width, g.height, 4);
			const std::vector<float> none(exact.blurred.size(), 1.0f);
			writeClay(base + "-before-after.png", view, g, {&gtaoBlurred, &exact.blurred});
			writeClay(base + "-noao-gtao-rtao.png", view, g, {&none, &gtaoBlurred, &exact.blurred});
		}
	}
	return 0;
}
