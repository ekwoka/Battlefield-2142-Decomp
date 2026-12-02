// BF2142_FRAME_STATS (src/Render/FrameStats.h): the frame is the time between
// endFrame calls, each stage's mean, 95th percentile and max over the window,
// and the frames over 50 ms, each named with its loads.
#include "Render/FrameStats.h"
#include "TestMain.h"

#include <string>

using dice::hfe::render::FrameStats;

TEST(FrameStats_ReportsMeanAndP95PerWindow)
{
	FrameStats off(0);
	CHECK(!off.enabled());
	CHECK(off.endFrame(1000).empty());

	FrameStats stats(1.09); // the 100 frames below take 1.09 s
	CHECK(stats.enabled());
	const uint64_t ms = 1000000;
	uint64_t t = 1000 * ms;
	CHECK(stats.endFrame(t).empty()); // opens the window, no frame yet
	// 100 frames: 95 with a 2 ms tick stage, 5 with 40 ms; frame 10 ms except one of 60 and one of 50.
	for (int i = 0; i < 100; ++i) {
		stats.add(FrameStats::Ticks, i < 95 ? 2 * ms : 40 * ms);
		t += i == 10 ? 60 * ms : i == 11 ? 50 * ms : 10 * ms;
		const std::string report = stats.endFrame(t);
		CHECK(report.empty() == (i < 99 && i != 10));
		if (i == 10) {
			CHECK(report == "frame-hitch: 60.0 ms; ticks 2.0; 0 loads over 1 ms:"); // over 50 ms: logged at once
		} else if (!report.empty()) {
			CHECK(report.find("100 frames") != std::string::npos);
			CHECK(report.find("1 over 50 ms") != std::string::npos); // 50 ms itself is not over
			CHECK(report.find(" frame 10.90/10.00/60.0") != std::string::npos); // (98*10 + 60 + 50)/100
			// Mean (95*2 + 5*40)/100 = 3.9; the 95th of 100 is the first 40 ms one.
			CHECK(report.find(" ticks 3.90/40.00/40.0") != std::string::npos);
			CHECK(report.find(" sync 0.00/0.00/0.0") != std::string::npos);
		}
	}
	// The next window starts empty.
	t += 10 * ms;
	CHECK(stats.endFrame(t).empty());
}

TEST(FrameStats_NamesTheLoadsOfASlowFrame)
{
	FrameStats stats(100); // no window report in this test
	const uint64_t ms = 1000000;
	uint64_t t = 1000 * ms;
	stats.endFrame(t);
	stats.load("small.dds", ms / 2); // under 1 ms: timed, not named
	stats.load("tank.bundledmesh", 30 * ms);
	stats.load("tank.dds", 12 * ms);
	stats.add(FrameStats::Sync, 45 * ms);
	t += 20 * ms;
	// Over 15 ms with a load over 1 ms in it: named.
	CHECK(stats.endFrame(t) == "frame-hitch: 20.0 ms; sync 45.0 loads 42.5; 2 loads over 1 ms: tank.bundledmesh 30.0, tank.dds 12.0");
	stats.add(FrameStats::Sync, 15 * ms);
	t += 20 * ms;
	CHECK(stats.endFrame(t).empty()); // 20 ms, no load: a missed refresh, not named
	stats.load("pebble.dds", 5 * ms);
	t += 10 * ms;
	CHECK(stats.endFrame(t).empty()); // a load, but a frame under 15 ms
	stats.load("rock.staticmesh", 40 * ms);
	stats.load("rock.dds", 30 * ms, true); // inside the mesh's load: named, not added
	stats.add(FrameStats::Sync, 41 * ms);
	t += 60 * ms;
	const std::string hitch = stats.endFrame(t);
	// Only this frame's loads; the earlier frame's were dropped.
	CHECK(hitch == "frame-hitch: 60.0 ms; sync 41.0 loads 40.0; 2 loads over 1 ms: rock.staticmesh 40.0, rock.dds 30.0");
}
// The variable: unset, empty, 0 or negative is off; a positive number is the
// interval; set to anything else, every 5 s.
TEST(FrameStats_IntervalFromTheVariable)
{
	CHECK(FrameStats::intervalFrom(nullptr) == 0.0);
	CHECK(FrameStats::intervalFrom("") == 0.0);
	CHECK(FrameStats::intervalFrom("0") == 0.0);
	CHECK(FrameStats::intervalFrom("0.0") == 0.0);
	CHECK(FrameStats::intervalFrom("-3") == 0.0);
	CHECK(FrameStats::intervalFrom("2.5") == 2.5);
	CHECK(FrameStats::intervalFrom("1") == 1.0);
	CHECK(FrameStats::intervalFrom("yes") == 5.0);
	CHECK(!FrameStats(FrameStats::intervalFrom("0")).enabled());
}

// A frame with no swapchain image is dropped: its stage times don't reach the
// next frame, and the next frame is timed from the drop.
TEST(FrameStats_DroppedFrameAddsNothing)
{
	const uint64_t ms = 1000000;
	FrameStats stats(0.1);
	uint64_t t = 1000 * ms;
	CHECK(stats.endFrame(t).empty());
	stats.add(FrameStats::Ticks, 30 * ms);
	t += 40 * ms;
	stats.dropFrame(t);
	bool reported = false;
	for (int i = 0; i < 10 && !reported; ++i) {
		stats.add(FrameStats::Ticks, 2 * ms);
		t += 10 * ms;
		const std::string report = stats.endFrame(t);
		CHECK(report.empty() == (i < 5)); // the window closes 100 ms after it opened
		if (!report.empty()) {
			reported = true;
			CHECK(report.find("6 frames") != std::string::npos);
			CHECK(report.find(" frame 10.00/10.00/10.0") != std::string::npos);
			CHECK(report.find(" ticks 2.00/2.00/2.0") != std::string::npos);
		}
	}
	CHECK(reported);
}

// The particle-stats line: per-frame amounts (FrameStats::count), each
// counter's mean, 95th percentile and max over the window, only when some were
// counted.
TEST(FrameStats_ReportsParticleCountersWhenCounted)
{
	FrameStats stats(0.99); // reports at the 99th frame below: 5 of 10 screens, 94 of 2
	const uint64_t ms = 1000000;
	uint64_t t = 1000 * ms;
	stats.endFrame(t);
	std::string report;
	for (int i = 0; i < 100; ++i) {
		stats.count(FrameStats::ParticleOverdraw, i < 5 ? 10.0 : 2.0);
		stats.count(FrameStats::ShadedParticleOverdraw, 1.0);
		stats.count(FrameStats::ShadedParticles, 200.0);
		t += 10 * ms;
		const std::string line = stats.endFrame(t);
		if (!line.empty()) {
			report = line;
		}
	}
	CHECK(report.find("\nparticle-stats: overdraw (screens) mean/p95/max: all 2.40/10.00/10.0 shaded 1.00/1.00/1.0"
		" shaded-count 200.00/200.00/200.0") != std::string::npos);

	FrameStats quiet(1.0);
	t = 1000 * ms;
	quiet.endFrame(t);
	for (int i = 0; i < 100; ++i) {
		t += 11 * ms;
		const std::string line = quiet.endFrame(t);
		CHECK(line.find("particle-stats") == std::string::npos);
	}
}

#include "Render/ParticleCoverage.h"

#include <cmath>

// ParticleCoverage.h: a sprite's screen share from its distance and size, cut
// at the screen's edges; a triangle's projected area.
TEST(ParticleCoverage_SpritesAndTriangles)
{
	using namespace dice::hfe::render;
	// Looking down +z, 90 degrees high, square screen: at 10 m the screen is 20 m across.
	const CoverageView view = coverageView({0, 0, 0}, {0, 0, 1}, {1, 0, 0}, 2 * std::atan(1.0f), 1.0f, 0.5f);
	const auto near = [](float a, float b) { return std::fabs(a - b) < 1e-4f; };
	CHECK(near(spriteScreenShare(view, {0, 0, 10}, 5), 0.25f));   // 10 m of 20 across, both ways
	CHECK(near(spriteScreenShare(view, {0, 0, 10}, 20), 1.0f));   // bigger than the screen
	CHECK(near(spriteScreenShare(view, {10, 0, 10}, 5), 0.125f)); // half off the right edge
	CHECK(near(spriteScreenShare(view, {0, 0, 10}, 5, 2, 0), 0.125f)); // pivot: moved half off
	CHECK(near(spriteScreenShare(view, {40, 0, 10}, 5), 0.0f));   // off screen
	CHECK(near(spriteScreenShare(view, {0, 0, 1}, 2), 1.0f));     // round the camera
	CHECK(near(spriteScreenShare(view, {0, 0, -10}, 2), 0.0f));   // behind
	// A right triangle with 10 m legs at 10 m: half of a quarter of the screen.
	CHECK(near(triangleScreenShare(view, {0, 0, 10}, {10, 0, 10}, {0, 10, 10}), 0.125f));
	CHECK(near(triangleScreenShare(view, {0, 0, 10}, {10, 0, 10}, {0, 10, -1}), 0.0f)); // a corner behind
}
