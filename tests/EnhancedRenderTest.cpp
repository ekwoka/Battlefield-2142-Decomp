// The enhanced mode's render maths (Render/Enhanced/EnhancedMath.h): TAA's
// jitter, the inverse the prepass reconstructs positions with, and the
// cascades' splits and spheres; the world's sample count with the lit
// variants (Render/WorldSamples.h).
#include "Render/Enhanced/EnhancedMath.h"
#include "Render/WorldSamples.h"
#include "TestMain.h"

#include <cmath>
#include <vector>

#ifdef BF2142_RENDER_TESTS
#include "Geometry/GeometryTemplateManager.h"
#include "Hud/Hud.h"
#include "IO/File/FileManager.h"
#include "Effects/Effects.h"
#include "Render/LevelRenderer.h"
#include "Scene/EffectSettings.h"
#include "Scene/EnhancedSettings.h"
#include "Scene/PostProductionSettings.h"
#include "Terrain/Heightmap.h"
#include "Terrain/TerrainData.h"
#include "World/Object.h"
#include "World/ObjectTemplateManager.h"

#include <array>
#include <cstdlib>
#endif

using namespace dice::hfe::render;

#ifdef BF2142_RENDER_TESTS
// RendDX9's EMP flicker (0x10025be0) in the normal mode: while a vehicle is
// EMPed each frame is either the plain frame or the one fixed EMP image
// (the row shift does not move), and a 3D name tag takes the EMP's
// contrast only on the EMP frames.
TEST(EnhancedRender_EmpFlickerOptIn)
{
	using namespace dice::hfe;
	const char* dir = std::getenv("BF2142_GAME_DIR");
	if (!dir || !std::getenv("BF2142_RENDER_TEST_DIR")) return;
	CHECK(SDL_Init(SDL_INIT_VIDEO));
	{
		std::string error;
		auto gpu = GpuContext::create(nullptr, error);
		CHECK(gpu);
		if (!gpu) return;
		for (const char* mod : {"mods/bf2142", "mods/Project_Remaster_v17_Final"}) {
			if (!test::runs(mod)) continue;
			const std::string path = "Levels/Cerbere_Landing/";
			io::FileManager files;
			files.setRootPath(dir);
			files.addSearchPath(mod);
			if (std::string(mod) != "mods/bf2142") files.addSearchPath("mods/bf2142");
			files.setMountingAllowed(true);
			CHECK(files.mountArchive("mods/bf2142/Common_client.zip", "Common"));
			CHECK(files.mountArchive(path + "client.zip", path));
			CHECK(files.mountArchive(path + "server.zip", path));
			if (std::string(mod) != "mods/bf2142") {
				CHECK(files.mountArchive("mods/bf2142/" + path + "client.zip", path));
				CHECK(files.mountArchive("mods/bf2142/" + path + "server.zip", path));
			}
			std::vector<uint8_t> bytes;
			CHECK(files.readFile(path + "terraindata.raw", bytes));
			const auto data = terrain::parseTerrainData(bytes);
			CHECK(data && data->meshes);
			if (!data || !data->meshes) continue;
			terrain::HeightmapCluster heightmaps;
			terrain::Heightmap& ground = *heightmaps.addHeightmap(0, 0);
			ground.setSize(513, 513);
			ground.setScale({2, 0.0025f, 2});
			CHECK(ground.load(files, path + "HeightmapPrimary.raw"));
			scene::LightSettings lights;
			lights.sunDirection = {0.30983f, -0.529709f, -0.789566f};
			lights.terrainSunColor = data->sunColor;
			lights.terrainGIColor = data->giColor;
			scene::SkySettings sky;
			scene::WaterSettings water;
			scene::RendererSettings settings;
			settings.drawUndergrowth = false;
			scene::PostProductionSettings post;
			post.useBloom = false;
			post.defaultContrast = {2.1f, -1, -0.04f}; // so the tag's colour shows the EMP's contrast
			scene::EnhancedSettings enhanced; // the normal mode
			world::ObjectTemplateManager templates;
			world::ObjectManager objects;
			geom::GeometryTemplateManager geometries;
			LevelSources sources {files, templates, objects, geometries, heightmaps, &*data, lights, sky, water, path, ""};
			sources.renderer = &settings;
			sources.post = &post;
			sources.enhanced = &enhanced;
			int emp = 0;
			sources.postEffects = [&](PostEffects& effects) {
				effects.vehicleEmpLevel = emp;
				effects.frameSeconds = 1.0f / 30.0f;
			};
			// A tag: the frame texture's white middle, tinted grey.
			sources.overlay = [](float) {
				hud::HudQuad tag {};
				tag.texture = "common/textures/frame.dds";
				tag.x0 = 380, tag.y0 = 280, tag.x1 = 420, tag.y1 = 320;
				tag.u0 = 0.45f, tag.v0 = 0.45f, tag.u1 = 0.55f, tag.v1 = 0.55f;
				tag.color[0] = 0.5f, tag.color[1] = 0.4f, tag.color[2] = 0.3f, tag.color[3] = 1;
				tag.underPost = true;
				return std::vector<hud::HudQuad> {tag};
			};
			LevelRenderer renderer(*gpu);
			renderer.build(sources);
			CHECK(renderer.stats().terrainLods);
			auto target = gpu->createOffscreenTarget(640, 360);
			Camera camera;
			camera.position = {-1.73f, 76, 59.08f};
			camera.yaw = 236.13f * 0.0174532925f;
			camera.pitch = -10 * 0.0174532925f;
			const auto frame = [&] {
				auto* commands = SDL_AcquireGPUCommandBuffer(gpu->device());
				renderer.draw(commands, target.color, target, camera, lights);
				CHECK(SDL_SubmitGPUCommandBuffer(commands));
				std::vector<uint8_t> pixels;
				CHECK(gpu->readPixels(target, pixels));
				return pixels;
			};
			const auto difference = [](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
				size_t changed = 0;
				if (a.size() != b.size()) return size_t(-1);
				for (size_t i = 0; i + 3 < a.size(); i += 4) {
					changed += std::abs(int(a[i]) - int(b[i])) > 2
						|| std::abs(int(a[i + 1]) - int(b[i + 1])) > 2
						|| std::abs(int(a[i + 2]) - int(b[i + 2])) > 2;
				}
				return changed;
			};
			const auto tagPixel = [](const std::vector<uint8_t>& p) {
				const size_t at = (size_t(180) * 640 + 320) * 4; // the tag's middle
				return std::array<int, 3> {p[at], p[at + 1], p[at + 2]};
			};
			const auto plain = frame();
			CHECK(difference(plain, frame()) == 0);
			emp = 2;
			std::vector<uint8_t> onImage;
			int on = 0, off = 0, other = 0;
			for (int i = 0; i < 90; ++i) {
				const auto pixels = frame();
				if (difference(pixels, plain) == 0) {
					++off;
				} else if (onImage.empty()) {
					onImage = pixels;
					++on;
				} else if (difference(pixels, onImage) == 0) {
					++on;
				} else {
					++other;
				}
			}
			std::fprintf(stderr, "  %s: %d EMP frames, %d plain, %d other; %zu pixels differ\n", mod, on, off, other,
				onImage.empty() ? size_t(0) : difference(onImage, plain));
			CHECK(on > 10 && off > 10 && other == 0);
			if (!onImage.empty()) {
				CHECK(difference(onImage, plain) > 1000);
				const auto a = tagPixel(plain), b = tagPixel(onImage);
				CHECK(std::abs(a[0] - b[0]) + std::abs(a[1] - b[1]) + std::abs(a[2] - b[2]) > 20);
			}
			// Recovered: the plain frame again.
			emp = 0;
			CHECK(difference(plain, frame()) == 0);
			gpu->releaseTarget(target);
		}
	}
	SDL_Quit();
}

TEST(EnhancedRender_CerbereTerrainDoesNotShadowItselfOptIn)
{
	using namespace dice::hfe;
	const char* dir = std::getenv("BF2142_GAME_DIR");
	if (!dir || !std::getenv("BF2142_RENDER_TEST_DIR")) {
		return;
	}
	const std::string path = "Levels/Cerbere_Landing/";
	io::FileManager files;
	files.setRootPath(dir);
	files.addSearchPath("mods/bf2142");
	files.setMountingAllowed(true);
	files.mountArchive(path + "client.zip", path);
	files.mountArchive(path + "server.zip", path);
	std::vector<uint8_t> bytes;
	CHECK(files.readFile(path + "terraindata.raw", bytes));
	const auto data = terrain::parseTerrainData(bytes);
	CHECK(data && data->meshes);
	if (!data || !data->meshes) {
		return;
	}
	terrain::HeightmapCluster heightmaps;
	terrain::Heightmap& ground = *heightmaps.addHeightmap(0, 0);
	ground.setSize(513, 513);
	ground.setScale({2, 0.0025f, 2});
	CHECK(ground.load(files, path + "HeightmapPrimary.raw"));

	scene::LightSettings lights;
	lights.sunDirection = {0.30983f, -0.529709f, -0.789566f}; // Cerbere's sky.con
	lights.terrainSunColor = data->sunColor;
	lights.terrainGIColor = data->giColor;
	scene::SkySettings sky;
	scene::WaterSettings water;
	scene::RendererSettings settings;
	settings.drawUndergrowth = false;
	scene::EnhancedSettings enhanced;
	enhanced.enabled = true;
	enhanced.taa = enhanced.ssao = enhanced.softShadows = false;
	world::ObjectTemplateManager templates;
	world::ObjectManager objects;
	geom::GeometryTemplateManager geometries;
	LevelSources sources {files, templates, objects, geometries, heightmaps, &*data, lights, sky, water, path, ""};
	sources.renderer = &settings;
	sources.enhanced = &enhanced;

	CHECK(SDL_Init(SDL_INIT_VIDEO));
	{
		std::string error;
		auto gpu = GpuContext::create(nullptr, error);
		CHECK(gpu && gpu->enhancedLitAvailable() && gpu->enhancedPipelines().terrainCaster);
		if (gpu && gpu->enhancedLitAvailable() && gpu->enhancedPipelines().terrainCaster) {
			LevelRenderer renderer(*gpu);
			renderer.build(sources);
			CHECK(renderer.stats().terrainLods);
			auto target = gpu->createOffscreenTarget(1280, 720);
			Camera camera;
			camera.position = {-1.73f, 76, 59.08f};
			camera.yaw = 236.13f * 0.0174532925f;
			camera.pitch = -10 * 0.0174532925f;
			const auto frame = [&](bool terrainShadows) {
				enhanced.staticShadows = terrainShadows;
				auto* commands = SDL_AcquireGPUCommandBuffer(gpu->device());
				renderer.draw(commands, target.color, target, camera, lights);
				CHECK(SDL_SubmitGPUCommandBuffer(commands));
				std::vector<uint8_t> pixels;
				CHECK(gpu->readPixels(target, pixels));
				return pixels;
			};
			for (float x : {-1.73f, -1.63f}) {
				camera.position.x = x;
				const auto shadowed = frame(true);
				const auto unshadowed = frame(false);
				CHECK(shadowed.size() == 1280 * 720 * 4 && unshadowed.size() == shadowed.size());
				if (shadowed.size() != 1280 * 720 * 4 || unshadowed.size() != shadowed.size()) {
					break;
				}
				int darkened = 0;
				for (int y = 405; y < 470; ++y) {
					for (int xPixel = 320; xPixel < 760; ++xPixel) {
						const size_t i = (y * 1280 + xPixel) * 4;
						darkened += int(unshadowed[i]) - int(shadowed[i]) > 20;
					}
				}
				CHECK(darkened < 100);
			}
			// The light manager's sun switch does not gate the sun baked into
			// the terrain lightmap. The scene has no shadow casters in this view.
			for (bool useEnhanced : {false, true}) {
				enhanced.enabled = useEnhanced;
				lights.enableSun = true;
				const auto sunOn = frame(false);
				lights.enableSun = false;
				const auto sunOff = frame(false);
				CHECK(sunOn.size() == 1280 * 720 * 4 && sunOff.size() == sunOn.size());
				if (sunOn.size() != 1280 * 720 * 4 || sunOff.size() != sunOn.size()) {
					break;
				}
				int changed = 0;
				for (int y = 405; y < 470; ++y) {
					for (int x = 320; x < 760; ++x) {
						const size_t pixel = (y * 1280 + x) * 4;
						changed += std::abs(int(sunOn[pixel]) - int(sunOff[pixel])) > 1;
					}
				}
				CHECK(changed == 0);
			}
			gpu->releaseTarget(target);
		}
	}
	SDL_Quit();
}
#endif

TEST(EnhancedRender_JitterStaysWithinHalfAPixelAndCycles)
{
	CHECK(std::fabs(enhanced::halton(1, 2) - 0.5f) < 1e-6f);
	CHECK(std::fabs(enhanced::halton(2, 3) - 2.0f / 3.0f) < 1e-6f);
	float sumX = 0, sumY = 0;
	for (unsigned frame = 0; frame < 8; ++frame) {
		const auto o = enhanced::jitterOffset(frame, 1280, 720);
		// Clip space is 2 / size a pixel: within half a pixel is within 1 / size.
		CHECK(std::fabs(o[0]) <= 1.0f / 1280 + 1e-7f);
		CHECK(std::fabs(o[1]) <= 1.0f / 720 + 1e-7f);
		sumX += o[0] * 1280;
		sumY += o[1] * 720;
		const auto again = enhanced::jitterOffset(frame + 8, 1280, 720);
		CHECK(again[0] == o[0] && again[1] == o[1]);
	}
	// Spread about the pixel's centre.
	CHECK(std::fabs(sumX / 8) < 0.25f);
	CHECK(std::fabs(sumY / 8) < 0.25f);
}

TEST(EnhancedRender_JitterMatrixShiftsClipSpaceByW)
{
	const Mat4 j = enhanced::jitterMatrix({0.01f, -0.02f});
	const Mat4 p = Mat4::perspective(1.0f, 16.0f / 9.0f, 0.5f, 6000.0f);
	const Mat4 pj = p * j;
	// A view-space point (row vector) through both: x and y move by offset x w.
	const float v[4] = {3, -2, 40, 1};
	float a[4] = {}, b[4] = {};
	for (int c = 0; c < 4; ++c) {
		for (int r = 0; r < 4; ++r) {
			a[c] += v[r] * p.at(r, c);
			b[c] += v[r] * pj.at(r, c);
		}
	}
	CHECK(std::fabs(b[0] - (a[0] + 0.01f * a[3])) < 1e-4f);
	CHECK(std::fabs(b[1] - (a[1] - 0.02f * a[3])) < 1e-4f);
	CHECK(b[2] == a[2] && b[3] == a[3]);
}

TEST(EnhancedRender_InverseUndoesAViewProjection)
{
	const Mat4 vp = Mat4::lookAt({10, 20, -30}, {0, 5, 40}, {0, 1, 0}) * Mat4::perspective(0.9f, 1.5f, 0.5f, 6000.0f);
	const Mat4 i = vp * enhanced::inverse(vp);
	for (int r = 0; r < 4; ++r) {
		for (int c = 0; c < 4; ++c) {
			CHECK(std::fabs(i.at(r, c) - (r == c ? 1.0f : 0.0f)) < 1e-3f);
		}
	}
	Mat4 singular;
	singular.m.fill(0);
	CHECK(enhanced::inverse(singular).at(0, 0) == 1); // identity back
}

// gbuffer.frag's normals from the depth buffer, in float as the GPU works:
// a Titan deck 12 m ahead at a grazing angle, seen from the Suez Titan
// (some 400 m from the origin) at 3456 x 2160. Unprojected through the
// view-projection's inverse the depth's rounding near 1 came out as
// millimetres, more than a pixel's spacing, and the normals as noise (the
// GTAO's streaks on the decks, worse the finer the screen); unprojected
// about the camera (the projection's inverse) it stays well under a degree.
TEST(EnhancedRender_ViewSpaceUnprojectionKeepsGrazingNormals)
{
	const Vec3f eye {-380, 171, -11};
	const Mat4 view = Mat4::lookAt(eye, eye + Vec3f {1, -0.8f, 0.1f}, {0, 1, 0});
	const Mat4 projection = Mat4::perspective(1.22f, 1.6f, 0.1f, 6000.0f);
	const Mat4 viewProjection = view * projection;
	const auto rowTimes = [](const float v[4], const Mat4& m, float out[4]) {
		for (int c = 0; c < 4; ++c) {
			out[c] = v[0] * m.at(0, c) + v[1] * m.at(1, c) + v[2] * m.at(2, c) + v[3] * m.at(3, c);
		}
	};
	// The deck (y = 169.5) where the ray through a pixel meets it: its depth
	// as the depth buffer holds it (float), and its ndc.
	const float pixel[2] = {2.0f / 3456, 2.0f / 2160};
	const Mat4 inverseViewProjection = enhanced::inverse(viewProjection);
	const auto depthAt = [&](float x, float y, float ndcOut[3]) {
		const double start[4] = {x, y, 0, 1}, end[4] = {x, y, 1, 1};
		double a[4] = {}, b[4] = {};
		for (int c = 0; c < 4; ++c) {
			for (int r = 0; r < 4; ++r) {
				a[c] += start[r] * inverseViewProjection.at(r, c);
				b[c] += end[r] * inverseViewProjection.at(r, c);
			}
		}
		double p0[3], p1[3];
		for (int k = 0; k < 3; ++k) {
			p0[k] = a[k] / a[3];
			p1[k] = b[k] / b[3];
		}
		const double t = (169.5 - p0[1]) / (p1[1] - p0[1]);
		const double world[4] = {p0[0] + (p1[0] - p0[0]) * t, 169.5, p0[2] + (p1[2] - p0[2]) * t, 1};
		double clip[4] = {};
		for (int c = 0; c < 4; ++c) {
			for (int r = 0; r < 4; ++r) {
				clip[c] += world[r] * viewProjection.at(r, c);
			}
		}
		ndcOut[0] = x;
		ndcOut[1] = y;
		ndcOut[2] = static_cast<float>(clip[2] / clip[3]); // the depth buffer's rounding only
	};
	const Mat4 inverseProjection = enhanced::inverse(projection);
	const Mat4 inverseView = enhanced::inverse(view);
	const auto unproject = [&](const Mat4& m, const float ndc[3], Vec3f& out) {
		const float v[4] = {ndc[0], ndc[1], ndc[2], 1};
		float p[4];
		rowTimes(v, m, p);
		out = {p[0] / p[3], p[1] / p[3], p[2] / p[3]};
	};
	const auto worstAngle = [&](bool viaView) {
		float worst = 0;
		for (int i = 0; i < 64; ++i) {
			const float x = -0.3f + 0.0093f * static_cast<float>(i), y = -0.35f + 0.0041f * static_cast<float>(i);
			float c[3], r[3], d[3];
			depthAt(x, y, c);
			depthAt(x + pixel[0], y, r);
			depthAt(x, y - pixel[1], d);
			Vec3f pc, pr, pd;
			unproject(viaView ? inverseProjection : inverseViewProjection, c, pc);
			unproject(viaView ? inverseProjection : inverseViewProjection, r, pr);
			unproject(viaView ? inverseProjection : inverseViewProjection, d, pd);
			Vec3f n = normalize(cross(pr - pc, pd - pc));
			if (viaView) { // back to the world for the comparison
				const float v[4] = {n.x, n.y, n.z, 0};
				float w[4];
				rowTimes(v, inverseView, w);
				n = normalize(Vec3f {w[0], w[1], w[2]});
			}
			worst = std::max(worst, std::acos(std::min(std::fabs(n.y), 1.0f)) * 57.29578f);
		}
		return worst;
	};
	const float throughWorld = worstAngle(false), aboutCamera = worstAngle(true);
	std::fprintf(stderr, "  deck normal error: %.2f deg through the world, %.3f deg about the camera\n", throughWorld,
		aboutCamera);
	CHECK(throughWorld > 10.0f);
	CHECK(aboutCamera < 1.0f);
}

TEST(EnhancedRender_CascadesSplitTheViewAndHoldTheirSlices)
{
	const auto far = enhanced::cascadeSplits(0.5f, 180.0f);
	CHECK(far[3] == 180.0f);
	for (int i = 1; i < enhanced::kCascades; ++i) {
		CHECK(far[static_cast<size_t>(i)] > far[static_cast<size_t>(i - 1)]);
	}
	CHECK(far[0] > 0.5f && far[0] < 30.0f); // the first cascade is short: the sharpest shadows near
	const float tanY = std::tan(0.5f), tanX = tanY * 16.0f / 9.0f;
	float n = 0.5f;
	for (int i = 0; i < enhanced::kCascades; ++i) {
		const float f = far[static_cast<size_t>(i)];
		const enhanced::SliceSphere s = enhanced::sliceSphere(n, f, tanX, tanY);
		CHECK(s.distance >= n && s.distance <= f);
		// Every corner of the slice lies inside.
		for (const float z : {n, f}) {
			const float dx = z * tanX, dy = z * tanY, dz = z - s.distance;
			CHECK(dx * dx + dy * dy + dz * dz <= s.radius * s.radius * 1.0001f);
		}
		n = f;
	}
}

// The world target's count, and the pipelines drawn into it, agree for the
// enhanced mode on and off, and antialiasing off, 2, 4 and 8.
TEST(EnhancedRender_WorldSamplesAgreeWithTheLitVariants)
{
	const std::vector<std::vector<uint32_t>> devices = {{}, {2, 4}, {2, 4, 8}};
	for (const std::vector<uint32_t>& supported : devices) {
		for (const uint32_t requested : {1u, 2u, 4u, 8u}) {
			for (const bool lit : {false, true}) {
				WorldSamples world;
				const uint32_t samples = world.set(requested, lit, supported);
				CHECK(samples == world.samples());
				CHECK(world.enhancedLit() == lit);
				// The lit variants exist single-sampled only.
				CHECK(!world.enhancedLit() || samples == 1);
				CHECK(world.multisampled() == (samples > 1));
				CHECK(world.alphaToCoverage() == (samples > 1));
				// Enhanced off: the most supported at or below the request, as before.
				uint32_t expected = 1;
				for (const uint32_t count : supported) {
					if (!lit && count <= requested) {
						expected = count;
					}
				}
				CHECK(samples == expected);
				CHECK(worldSampleCount(requested, lit, supported) == expected);
			}
		}
	}
	CHECK(worldSampleCount(8, false, {2, 4}) == 4);
	CHECK(worldSampleCount(3, false, {2, 4, 8}) == 2);
	CHECK(worldSampleCount(8, true, {2, 4, 8}) == 1);
}

// Toggled at runtime: each frame sets its count before its targets; inside a
// frame the variants only go off, never on over a multisampled world.
TEST(EnhancedRender_WorldSamplesFollowRuntimeToggles)
{
	const std::vector<uint32_t> supported = {2, 4, 8};
	WorldSamples world;
	// Antialiased, enhanced off: multisampled, alpha to coverage.
	CHECK(world.set(4, false, supported) == 4);
	CHECK(world.alphaToCoverage() && !world.enhancedLit());
	// Turning the variants on inside that frame is refused.
	world.setEnhancedLit(true);
	CHECK(!world.enhancedLit() && world.samples() == 4);
	// The enhanced mode turned on: the next frame is single-sampled and lit.
	CHECK(world.set(4, true, supported) == 1);
	CHECK(world.enhancedLit() && !world.multisampled() && !world.alphaToCoverage());
	// The frame's end turns the variants off: still single-sampled, so the
	// single-sampled set draws whatever comes after.
	world.setEnhancedLit(false);
	CHECK(!world.enhancedLit() && world.samples() == 1);
	// On again while single-sampled is allowed.
	world.setEnhancedLit(true);
	CHECK(world.enhancedLit());
	// The antialiasing changed at runtime while lit: still one.
	CHECK(world.set(8, true, supported) == 1);
	// The enhanced mode turned off: the antialiasing's count comes back.
	CHECK(world.set(8, false, supported) == 8);
	CHECK(world.alphaToCoverage() && !world.enhancedLit());
	CHECK(world.set(2, false, supported) == 2);
	// The antialiasing off.
	CHECK(world.set(1, false, supported) == 1);
	CHECK(!world.multisampled());
	// The multisampled pipelines or targets failing: single-sampled.
	CHECK(world.set(4, false, supported) == 4);
	world.fallBackToSingle();
	CHECK(world.samples() == 1 && !world.alphaToCoverage() && !world.enhancedLit());
}

TEST(EnhancedRender_ParticleLightFallsOffToItsRange)
{
	CHECK(enhanced::particleLightFalloff(0, 10) == 1.0f);
	CHECK(std::fabs(enhanced::particleLightFalloff(25, 10) - 0.75f) < 1e-6f);
	CHECK(enhanced::particleLightFalloff(100, 10) == 0.0f);
	CHECK(enhanced::particleLightFalloff(400, 10) == 0.0f);
	CHECK(enhanced::particleLightFalloff(0, 0) == 0.0f); // a light without reach
}

// Decals.fx draws every pass with CullMode CW (Direct3D's clockwise front
// faces culled), so a decal shows only on the side it faces: the scorch on
// a vehicle's hull isn't seen from the seat inside it. Native drew both
// sides. A decal clipped to a surface (the hull path) in front of the camera:
// facing it, drawn; facing away, nothing.
TEST(EnhancedRender_DecalsShowOnlyTheSideTheyFaceOptIn)
{
	using namespace dice::hfe;
	const char* dir = std::getenv("BF2142_GAME_DIR");
	if (!dir || !std::getenv("BF2142_RENDER_TEST_DIR")) return;
	CHECK(SDL_Init(SDL_INIT_VIDEO));
	{
		std::string error;
		auto gpu = GpuContext::create(nullptr, error);
		CHECK(gpu);
		if (!gpu) return;
		const std::string path = "Levels/Cerbere_Landing/";
		io::FileManager files;
		files.setRootPath(dir);
		files.addSearchPath("mods/bf2142");
		files.setMountingAllowed(true);
		CHECK(files.mountArchive("mods/bf2142/Common_client.zip", "Common"));
		CHECK(files.mountArchive("mods/bf2142/Objects/Effects_client.zip", "Objects/Effects"));
		CHECK(files.mountArchive(path + "client.zip", path));
		CHECK(files.mountArchive(path + "server.zip", path));
		std::vector<uint8_t> bytes;
		CHECK(files.readFile(path + "terraindata.raw", bytes));
		const auto data = terrain::parseTerrainData(bytes);
		CHECK(data && data->meshes);
		if (!data || !data->meshes) return;
		terrain::HeightmapCluster heightmaps;
		terrain::Heightmap& ground = *heightmaps.addHeightmap(0, 0);
		ground.setSize(513, 513);
		ground.setScale({2, 0.0025f, 2});
		CHECK(ground.load(files, path + "HeightmapPrimary.raw"));
		scene::LightSettings lights;
		lights.sunDirection = {0.30983f, -0.529709f, -0.789566f};
		lights.terrainSunColor = data->sunColor;
		lights.terrainGIColor = data->giColor;
		scene::SkySettings sky;
		scene::WaterSettings water;
		scene::RendererSettings settings;
		settings.drawUndergrowth = false;
		scene::PostProductionSettings post;
		post.useBloom = false;
		scene::EnhancedSettings enhanced;
		scene::ParticleSystemSettings particles; // decalGeomClipAngle 60: the clipped path
		world::ObjectTemplateManager templates;
		templates.registerType(5, "Decal");
		world::ObjectTemplate* scorch = templates.create("Decal", "scorch");
		scorch->settings()["decalTextureName"] = "objects/effects/decals/textures/Decal_scorch01_c";
		scorch->settings()["size"] = "6";
		effects::EffectManager none(templates), front(templates), back(templates);
		world::ObjectManager objects;
		geom::GeometryTemplateManager geometries;
		LevelSources sources {files, templates, objects, geometries, heightmaps, &*data, lights, sky, water, path, ""};
		sources.renderer = &settings;
		sources.post = &post;
		sources.enhanced = &enhanced;
		sources.particles = &particles;
		sources.effects = &none;
		Camera camera;
		camera.position = {-1.73f, 76, 59.08f};
		camera.yaw = 236.13f * 0.0174532925f;
		camera.pitch = -10 * 0.0174532925f;
		const Vec3f f = camera.forward();
		const effects::Vec3 at {camera.position.x + f.x * 8, camera.position.y + f.y * 8, camera.position.z + f.z * 8};
		const effects::Vec3 toCamera {-f.x, -f.y, -f.z};
		// The surface the decal was hit on: a square across the view (surface 1).
		sources.collisionFaces = [&](uint32_t, uint32_t, int, const effects::Vec3&, float,
									 std::vector<std::array<effects::Vec3, 3>>& faces) {
			const Vec3f right = camera.right();
			const effects::Vec3 r {right.x * 10, right.y * 10, right.z * 10};
			const effects::Vec3 up {0, 10, 0};
			faces.push_back({at - r - up, at + r - up, at + r + up});
			faces.push_back({at - r - up, at + r + up, at - r + up});
		};
		LevelRenderer renderer(*gpu);
		renderer.build(sources);
		auto target = gpu->createOffscreenTarget(640, 360);
		const auto frame = [&] {
			auto* commands = SDL_AcquireGPUCommandBuffer(gpu->device());
			renderer.draw(commands, target.color, target, camera, lights);
			CHECK(SDL_SubmitGPUCommandBuffer(commands));
			std::vector<uint8_t> pixels;
			CHECK(gpu->readPixels(target, pixels));
			return pixels;
		};
		const auto difference = [](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
			size_t changed = 0;
			if (a.size() != b.size()) return size_t(-1);
			for (size_t i = 0; i + 3 < a.size(); i += 4) {
				changed += std::abs(int(a[i]) - int(b[i])) > 2 || std::abs(int(a[i + 1]) - int(b[i + 1])) > 2
					|| std::abs(int(a[i + 2]) - int(b[i + 2])) > 2;
			}
			return changed;
		};
		const auto plain = frame();
		CHECK(front.spawnDecal("scorch", at, toCamera, 1));
		CHECK(back.spawnDecal("scorch", at, effects::Vec3 {f.x, f.y, f.z}, 1));
		sources.effects = &front;
		const auto facing = frame();
		sources.effects = &back;
		const auto away = frame();
		std::fprintf(stderr, "  decal facing the camera: %zu pixels, facing away: %zu\n", difference(plain, facing),
			difference(plain, away));
		CHECK(difference(plain, facing) > 1000);
		CHECK(difference(plain, away) == 0);
		gpu->releaseTarget(target);
	}
	SDL_Quit();
}
