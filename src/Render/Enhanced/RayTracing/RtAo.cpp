#include "Render/Enhanced/RayTracing/RtAo.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <limits>
#include <thread>

namespace dice::hfe::render::rt {

namespace {

constexpr float kPi = 3.14159265358979f;

float fract(float x) { return x - std::floor(x); }

double now()
{
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

} // namespace

void parallelRows(int count, int threads, const std::function<void(int)>& body)
{
	int n = threads > 0 ? threads : static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
	n = std::min(n, std::max(count, 1));
	std::atomic<int> next {0};
	const auto work = [&] {
		for (int row = next++; row < count; row = next++) {
			body(row);
		}
	};
	std::vector<std::thread> pool;
	for (int i = 1; i < n; ++i) {
		pool.emplace_back(work);
	}
	work();
	for (std::thread& t : pool) {
		t.join();
	}
}

View View::lookAt(const Vec3f& eye, const Vec3f& target, float fovYRadians, uint32_t width, uint32_t height)
{
	const Mat4 m = Mat4::lookAt(eye, target, {0, 1, 0});
	const Mat4 p = Mat4::perspective(fovYRadians, static_cast<float>(width) / static_cast<float>(height), 0.1f, 6000.0f);
	View v;
	v.eye = eye;
	v.right = {m.at(0, 0), m.at(1, 0), m.at(2, 0)};
	v.up = {m.at(0, 1), m.at(1, 1), m.at(2, 1)};
	v.forward = {m.at(0, 2), m.at(1, 2), m.at(2, 2)};
	v.xScale = p.at(0, 0);
	v.yScale = p.at(1, 1);
	v.width = width;
	v.height = height;
	return v;
}

View View::fromMatrices(const Mat4& m, const Mat4& p, uint32_t width, uint32_t height)
{
	View v;
	v.right = {m.at(0, 0), m.at(1, 0), m.at(2, 0)};
	v.up = {m.at(0, 1), m.at(1, 1), m.at(2, 1)};
	v.forward = {m.at(0, 2), m.at(1, 2), m.at(2, 2)};
	// Row 3 is (-x.eye, -y.eye, -z.eye); the axes are orthonormal.
	v.eye = (v.right * m.at(3, 0) + v.up * m.at(3, 1) + v.forward * m.at(3, 2)) * -1.0f;
	v.xScale = p.at(0, 0);
	v.yScale = p.at(1, 1);
	v.width = width;
	v.height = height;
	return v;
}

Vec3f View::viewPosition(float px, float py, float z) const
{
	const float u = px / static_cast<float>(width), w = py / static_cast<float>(height);
	const float nx = u * 2 - 1, ny = 1 - w * 2;
	return {nx / xScale * z, ny / yScale * z, z};
}

SurfaceReach surfaceReach(const View& view, const Aabb& box, float radius)
{
	SurfaceReach r;
	if (!box.valid()) {
		return r; // nothing to reach: no texels
	}
	if (view.width == 0 || view.height == 0) {
		r.always = true;
		return r;
	}
	const float grow = radius + 0.15f + 0.01f;
	const Vec3f lo = box.min - Vec3f {grow, grow, grow}, hi = box.max + Vec3f {grow, grow, grow};
	float minX = std::numeric_limits<float>::max(), maxX = -minX, minY = minX, maxY = -minX;
	r.nearDepth = std::numeric_limits<float>::max();
	r.farDepth = -r.nearDepth;
	for (int corner = 0; corner < 8; ++corner) {
		const Vec3f c = Vec3f {corner & 1 ? hi.x : lo.x, corner & 2 ? hi.y : lo.y, corner & 4 ? hi.z : lo.z} - view.eye;
		const float z = dot(c, view.forward);
		if (z < 0.01f) {
			r.always = true; // across the camera's plane: its projection is unbounded
			return r;
		}
		// viewPosition inverted: the texel coordinates (x right, y down).
		const float px = (dot(c, view.right) * view.xScale / z + 1) * 0.5f * static_cast<float>(view.width);
		const float py = (1 - dot(c, view.up) * view.yScale / z) * 0.5f * static_cast<float>(view.height);
		minX = std::min(minX, px);
		maxX = std::max(maxX, px);
		minY = std::min(minY, py);
		maxY = std::max(maxY, py);
		r.nearDepth = std::min(r.nearDepth, z);
		r.farDepth = std::max(r.farDepth, z);
	}
	const auto clampTo = [](float v, uint32_t size) {
		return static_cast<uint32_t>(std::clamp(v, 0.0f, static_cast<float>(size)));
	};
	r.x0 = clampTo(std::floor(minX) - 2, view.width);
	r.x1 = clampTo(std::floor(maxX) + 3, view.width);
	r.y0 = clampTo(std::floor(minY) - 2, view.height);
	r.y1 = clampTo(std::floor(maxY) + 3, view.height);
	return r;
}

bool surfaceInReach(const GBuffer& g, const SurfaceReach& reach, uint32_t step)
{
	if (reach.always) {
		return true;
	}
	step = std::max<uint32_t>(step, 1);
	const uint32_t x0 = (reach.x0 + step - 1) / step, x1 = (reach.x1 + step - 1) / step;
	const uint32_t y0 = (reach.y0 + step - 1) / step, y1 = (reach.y1 + step - 1) / step;
	if (x0 >= x1 || y0 >= y1) {
		return false; // off the screen
	}
	if (static_cast<uint64_t>(x1 - x0) * (y1 - y0) > kReachTexels) {
		return true;
	}
	for (uint32_t y = y0; y < y1; ++y) {
		for (uint32_t x = x0; x < x1; ++x) {
			const float depth = g.at(static_cast<int>(x * step), static_cast<int>(y * step))[3];
			if (depth >= reach.nearDepth && depth <= reach.farDepth) {
				return true;
			}
		}
	}
	return false;
}

Vec3f View::primaryDirection(float px, float py) const
{
	const Vec3f v = viewPosition(px, py, 1.0f);
	return toWorldVector(v);
}

const std::array<float, 4>& GBuffer::at(int x, int y) const
{
	x = std::clamp(x, 0, static_cast<int>(width) - 1);
	y = std::clamp(y, 0, static_cast<int>(height) - 1);
	return texels[static_cast<size_t>(y) * width + static_cast<size_t>(x)];
}

GBuffer renderGBuffer(const Scene& scene, const View& view, TraceStats* stats, const Sphere* sphere)
{
	GBuffer g;
	g.width = view.width;
	g.height = view.height;
	g.texels.assign(static_cast<size_t>(view.width) * view.height, {0, 0, -1, view.farPlane});
	std::vector<float> depth(g.texels.size(), view.farPlane);
	std::vector<TraceStats> rowStats(view.height);
	parallelRows(static_cast<int>(view.height), 0, [&](int y) {
		for (uint32_t x = 0; x < view.width; ++x) {
			Ray ray;
			ray.origin = view.eye;
			ray.direction = view.primaryDirection(static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f);
			ray.tMin = 0.1f; // the near plane (direction is z = 1 in view space: t is the depth)
			ray.tMax = view.farPlane;
			// The terrain, then the BVH nearer than it.
			float t = 0;
			TraceStats& rs = rowStats[static_cast<size_t>(y)];
			if (intersectHeightfield(scene.terrain, ray.origin, ray.direction, ray.tMin, ray.tMax, t, &rs)) {
				ray.tMax = t;
				depth[static_cast<size_t>(y) * view.width + x] = t;
			}
			Hit hit;
			if (scene.intersect(ray, hit, false, &rs)) {
				ray.tMax = hit.t;
				depth[static_cast<size_t>(y) * view.width + x] = hit.t;
			}
			if (sphere) {
				// |o + t d - c| = r, the nearer root (d is not unit: t stays the depth).
				const Vec3f oc = ray.origin - sphere->centre;
				const float a2 = dot(ray.direction, ray.direction), b = dot(ray.direction, oc);
				const float disc = b * b - a2 * (dot(oc, oc) - sphere->radius * sphere->radius);
				if (disc > 0) {
					const float ts = (-b - std::sqrt(disc)) / a2;
					if (ts > ray.tMin && ts < ray.tMax) {
						depth[static_cast<size_t>(y) * view.width + x] = ts;
					}
				}
			}
		}
	});
	if (stats) {
		for (const TraceStats& s : rowStats) {
			stats->add(s);
		}
	}
	// gbuffer.frag: the nearer of each pair of neighbours' differences.
	const auto viewAt = [&](int x, int y) {
		x = std::clamp(x, 0, static_cast<int>(view.width) - 1);
		y = std::clamp(y, 0, static_cast<int>(view.height) - 1);
		return view.viewPosition(static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f,
			depth[static_cast<size_t>(y) * view.width + static_cast<size_t>(x)]);
	};
	for (int y = 0; y < static_cast<int>(view.height); ++y) {
		for (int x = 0; x < static_cast<int>(view.width); ++x) {
			const Vec3f v = viewAt(x, y);
			const Vec3f right = viewAt(x + 1, y) - v, left = v - viewAt(x - 1, y);
			const Vec3f down = viewAt(x, y + 1) - v, upward = v - viewAt(x, y - 1);
			const Vec3f dx = dot(right, right) < dot(left, left) ? right : left;
			const Vec3f dy = dot(down, down) < dot(upward, upward) ? down : upward;
			const float dx2 = dot(dx, dx), dy2 = dot(dy, dy);
			Vec3f n = dx2 > 1e-18f && dy2 > 1e-18f ? cross(dx * (1 / std::sqrt(dx2)), dy * (1 / std::sqrt(dy2))) : Vec3f {};
			n = dot(n, n) > 1e-12f ? normalize(n) : Vec3f {0, 0, -1};
			if (dot(n, v) > 0) {
				n = n * -1.0f;
			}
			g.texels[static_cast<size_t>(y) * view.width + static_cast<size_t>(x)] = {n.x, n.y, n.z, v.z};
		}
	}
	return g;
}

GBuffer motionVectors(const View& view, const GBuffer& g, const View& previous, const Sphere* sphere,
	const Sphere* sphereBefore)
{
	GBuffer m;
	m.width = g.width;
	m.height = g.height;
	m.texels.assign(g.texels.size(), {0, 0, 0, 0});
	const auto uvOf = [](const View& v, const Vec3f& world, float& u, float& w) {
		const Vec3f q = world - v.eye;
		const float z = dot(q, v.forward);
		if (z <= 0) {
			return false;
		}
		u = (dot(q, v.right) / z * v.xScale + 1) * 0.5f;
		w = (1 - dot(q, v.up) / z * v.yScale) * 0.5f;
		return true;
	};
	for (uint32_t y = 0; y < g.height; ++y) {
		for (uint32_t x = 0; x < g.width; ++x) {
			const size_t i = static_cast<size_t>(y) * g.width + x;
			const float depth = g.texels[i][3];
			if (depth >= view.farPlane) {
				continue; // the sky: gbuffer.frag's motion of the far plane, nothing a history reads
			}
			const Vec3f p = view.toWorld(view.viewPosition(static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f, depth));
			Vec3f was = p;
			if (sphere && sphereBefore) {
				const Vec3f d = p - sphere->centre;
				if (std::sqrt(dot(d, d)) < sphere->radius * 1.001f + 0.001f * depth) {
					was = p + (sphereBefore->centre - sphere->centre);
				}
			}
			float u0 = 0, v0 = 0, u1 = 0, v1 = 0;
			if (uvOf(view, p, u0, v0) && uvOf(previous, was, u1, v1)) {
				m.texels[i] = {u0 - u1, v0 - v1, 0, 0};
			}
		}
	}
	return m;
}

std::array<float, 2> aoSample(int x, int y, uint32_t ray, uint32_t rays, unsigned frame)
{
	const uint16_t noise = kBlueNoise[(y & (kBlueNoiseSize - 1)) * kBlueNoiseSize + (x & (kBlueNoiseSize - 1))];
	// The sequence's index; its fractions in [0, 1) step by step (the
	// shaders' float sums, fract(index * a), lose precision far out).
	const uint32_t index = (frame % 1024u) * std::max(rays, 1u) + ray;
	const float r1 = fract(static_cast<float>(index) * 0.7548776662f), r2 = fract(static_cast<float>(index) * 0.5698402910f);
	return {fract((static_cast<float>(noise & 0xffu) + 0.5f) / 256.0f + r1),
		fract((static_cast<float>(noise >> 8) + 0.5f) / 256.0f + r2)};
}

float aoBias(float footprint, float facing)
{
	return std::min(0.005f + 0.5f * footprint / facing, 0.15f);
}

float aoFalloff(float t, float radius)
{
	const float s = std::clamp(t / radius, 0.0f, 1.0f);
	return 1.0f - s * s;
}

Vec3f cosineDirection(const Vec3f& n, float u1, float u2)
{
	// Duff et al. 2017's orthonormal basis.
	const float sign = std::copysign(1.0f, n.z);
	const float a = -1.0f / (sign + n.z);
	const float b = n.x * n.y * a;
	const Vec3f t {1.0f + sign * n.x * n.x * a, sign * b, -sign * n.x};
	const Vec3f bt {b, sign + n.y * n.y * a, -n.y};
	const float r = std::sqrt(u1);
	const float phi = 2 * kPi * u2;
	return t * (r * std::cos(phi)) + bt * (r * std::sin(phi)) + n * std::sqrt(std::max(0.0f, 1 - u1));
}

bool aoSurface(const View& view, const GBuffer& g, int x, int y, Vec3f& origin, Vec3f& normal)
{
	const std::array<float, 4>& t = g.at(x, y);
	if (t[3] >= view.farPlane * 0.98f) {
		return false;
	}
	const Vec3f p = view.viewPosition(static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f, t[3]);
	const Vec3f viewNormal = normalize(Vec3f {t[0], t[1], t[2]});
	normal = normalize(view.toWorldVector(viewNormal));
	// Off the surface by half a pixel's width there, more where the
	// surface is seen edge on (a pixel spans more of it), at most 0.15 m.
	const float footprint = t[3] * 2.0f / (view.yScale * static_cast<float>(view.height));
	const float facing = std::max(std::fabs(dot(viewNormal, normalize(p))), 0.25f);
	origin = view.toWorld(p) + normal * aoBias(footprint, facing);
	return true;
}

AoResult rtao(const Scene& scene, const View& view, const GBuffer& g, const AoSettings& settings, const BmaSettings* bma)
{
	AoResult result;
	const int w = static_cast<int>(g.width), h = static_cast<int>(g.height);
	result.ao.assign(static_cast<size_t>(w) * static_cast<size_t>(h), 1.0f);
	const int rays = std::max(settings.rays, 1);
	const auto rayFor = [&](int x, int y, int i, Ray& ray) {
		Vec3f origin, normal;
		if (!aoSurface(view, g, x, y, origin, normal)) {
			return false;
		}
		const std::array<float, 2> u =
			aoSample(x, y, static_cast<uint32_t>(i), static_cast<uint32_t>(rays), settings.frame);
		ray.origin = origin;
		ray.direction = cosineDirection(normal, u[0], u[1]);
		ray.tMin = 0;
		ray.tMax = settings.radius;
		return true;
	};
	const double start = now();
	int tilesX = 0, tilesY = 0;
	std::vector<NodeRef> mapping;
	if (bma) {
		// Sampling: each tile's centre pixel's first ray, traced from the root.
		const int tile = std::max(bma->tile, 1);
		tilesX = (w + tile - 1) / tile;
		tilesY = (h + tile - 1) / tile;
		std::vector<Path> paths(static_cast<size_t>(tilesX * tilesY));
		std::vector<TraceStats> rowStats(static_cast<size_t>(tilesY));
		parallelRows(tilesY, settings.threads, [&](int ty) {
			for (int tx = 0; tx < tilesX; ++tx) {
				const int x = std::min(tx * tile + tile / 2, w - 1), y = std::min(ty * tile + tile / 2, h - 1);
				Ray ray;
				if (!rayFor(x, y, 0, ray)) {
					continue;
				}
				bool anyHit = true;
				if (bma->sample == BmaSettings::Sample::CameraRay) {
					ray.origin = view.eye;
					ray.direction = view.primaryDirection(static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f);
					ray.tMin = 0.1f;
					ray.tMax = view.farPlane;
					anyHit = false;
				}
				Hit hit;
				Path& path = paths[static_cast<size_t>(ty * tilesX + tx)];
				if (!scene.intersect(ray, hit, anyHit, &rowStats[static_cast<size_t>(ty)], kRoot, kNoNode, &path)) {
					path.length = 0;
				}
			}
		});
		for (const TraceStats& s : rowStats) {
			result.sampling.add(s);
		}
		mapping = bmaMapping(paths, tilesX, tilesY, bma->threshold);
		result.bma = bmaStats(mapping, paths);
	}
	std::vector<TraceStats> rowStats(static_cast<size_t>(h));
	parallelRows(h, settings.threads, [&](int y) {
		TraceStats& stats = rowStats[static_cast<size_t>(y)];
		for (int x = 0; x < w; ++x) {
			float occluded = 0;
			bool surface = false;
			const NodeRef startNode = bma ? mapping[static_cast<size_t>((y / bma->tile) * tilesX + x / bma->tile)] : kRoot;
			for (int i = 0; i < rays; ++i) {
				Ray ray;
				if (!rayFor(x, y, i, ray)) {
					break;
				}
				surface = true;
				// The nearest hit: the terrain's, then the BVH's within it.
				float t = 0;
				bool blocked = intersectHeightfield(scene.terrain, ray.origin, ray.direction, ray.tMin, ray.tMax, t, &stats);
				if (blocked) {
					ray.tMax = t;
				}
				Hit hit;
				if (bma ? bmaIntersect(scene, ray, hit, false, startNode, bma->approximate, &stats)
						: scene.intersect(ray, hit, false, &stats)) {
					blocked = true;
					t = hit.t;
				}
				occluded += blocked ? aoFalloff(t, settings.radius) : 0.0f;
			}
			if (surface) {
				result.ao[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)] =
					1.0f - occluded / static_cast<float>(rays);
			}
		}
	});
	for (const TraceStats& s : rowStats) {
		result.stats.add(s);
	}
	result.stats.add(result.sampling);
	result.milliseconds = now() - start;
	return result;
}

std::vector<float> gtao(const View& view, const GBuffer& g, unsigned frame)
{
	constexpr int kSlices = 2, kSteps = 4;
	const float radius = 1.5f;
	const float farLimit = 6000.0f * 0.98f;
	const float texelX = 1.0f / static_cast<float>(g.width), texelY = 1.0f / static_cast<float>(g.height);
	const float sizeY = static_cast<float>(g.height);
	const float turn = std::fmod(static_cast<float>(frame) * 0.618034f, 1.0f);
	const float projX = 1.0f / view.xScale, projY = 1.0f / view.yScale;
	const auto sample = [&](float u, float v) -> const std::array<float, 4>& {
		return g.at(static_cast<int>(std::floor(u * static_cast<float>(g.width))), static_cast<int>(std::floor(v * sizeY)));
	};
	const auto viewPosition = [&](float u, float v, float z) {
		return Vec3f {(u * 2 - 1) * projX * z, (1 - v * 2) * projY * z, z};
	};
	static const float bayer[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};
	std::vector<float> out(g.texels.size(), 1.0f);
	parallelRows(static_cast<int>(g.height), 0, [&](int y) {
		for (int x = 0; x < static_cast<int>(g.width); ++x) {
			const float u = (static_cast<float>(x) + 0.5f) * texelX, v = (static_cast<float>(y) + 0.5f) * texelY;
			const std::array<float, 4>& c = sample(u, v);
			float& result = out[static_cast<size_t>(y) * g.width + static_cast<size_t>(x)];
			if (c[3] >= farLimit) {
				continue;
			}
			const Vec3f p = viewPosition(u, v, c[3]);
			const Vec3f n = normalize({c[0], c[1], c[2]});
			const Vec3f vv = normalize(p * -1.0f);
			const float pixels = std::min(radius / (p.z * projY) * 0.5f * sizeY, 96.0f);
			if (pixels < 1.0f) {
				continue;
			}
			const float noise = fract((bayer[(y & 3) * 4 + (x & 3)] + 0.5f) / 16.0f + turn);
			const float stepNoise = fract(noise * 3.7f + 0.25f);
			float visibility = 0;
			for (int s = 0; s < kSlices; ++s) {
				const float phi = (static_cast<float>(s) + noise) / static_cast<float>(kSlices) * kPi;
				const float dirX = std::cos(phi), dirY = std::sin(phi);
				const Vec3f sliceDirection {dirX, -dirY, 0};
				Vec3f axis = cross(sliceDirection, vv);
				const float axisLength = std::sqrt(dot(axis, axis));
				if (axisLength < 1e-4f) {
					visibility += 1;
					continue;
				}
				axis = axis * (1 / axisLength);
				const Vec3f ortho = sliceDirection - vv * dot(sliceDirection, vv);
				const Vec3f projected = n - axis * dot(n, axis);
				const float projectedLength = std::sqrt(dot(projected, projected));
				const float cosN = std::clamp(dot(projected, vv) / std::max(projectedLength, 1e-4f), 0.0f, 1.0f);
				const float sgn = dot(ortho, projected) > 0 ? 1.0f : dot(ortho, projected) < 0 ? -1.0f : 0.0f;
				const float angleN = sgn * std::acos(cosN);
				float horizon0 = -1, horizon1 = -1;
				for (int k = 0; k < kSteps; ++k) {
					const float t = (static_cast<float>(k) + stepNoise) / static_cast<float>(kSteps);
					const float step = std::max(t * pixels, 1.0f);
					const float ox = dirX * step * texelX, oy = dirY * step * texelY;
					for (int side = 0; side < 2; ++side) {
						const float su = side == 0 ? u - ox : u + ox, sv = side == 0 ? v - oy : v + oy;
						const Vec3f tap = viewPosition(su, sv, sample(su, sv)[3]);
						const Vec3f d = tap - p;
						const float length2 = dot(d, d);
						float cosH = dot(d, vv) / std::sqrt(std::max(length2, 1e-6f));
						const float fade = std::clamp(1 - length2 / (radius * radius), 0.0f, 1.0f);
						cosH = -1 + (cosH + 1) * fade;
						(side == 0 ? horizon0 : horizon1) = std::max(side == 0 ? horizon0 : horizon1, cosH);
					}
				}
				const float h0 = angleN + std::max(-std::acos(horizon0) - angleN, -kPi * 0.5f);
				const float h1 = angleN + std::min(std::acos(horizon1) - angleN, kPi * 0.5f);
				const float sinN = std::sin(angleN);
				visibility += projectedLength * 0.25f *
					((-std::cos(2 * h0 - angleN) + cosN + 2 * h0 * sinN) + (-std::cos(2 * h1 - angleN) + cosN + 2 * h1 * sinN));
			}
			result = std::clamp(visibility / kSlices, 0.0f, 1.0f);
		}
	});
	return out;
}

std::vector<float> aoBlur(const std::vector<float>& ao, const GBuffer& g)
{
	std::vector<float> out(ao.size(), 1.0f);
	const int w = static_cast<int>(g.width), h = static_cast<int>(g.height);
	for (int y = 0; y < h; ++y) {
		for (int x = 0; x < w; ++x) {
			const float z = g.at(x, y)[3];
			float sum = 0, weights = 0;
			for (int dy = -2; dy < 2; ++dy) {
				for (int dx = -2; dx < 2; ++dx) {
					const int sx = std::clamp(x + dx, 0, w - 1), sy = std::clamp(y + dy, 0, h - 1);
					const float d = g.at(sx, sy)[3];
					float wgt = 1.0f / (1e-3f + std::fabs(d - z) / std::max(z * 0.02f, 1e-3f));
					wgt = std::min(wgt, 1.0f);
					sum += ao[static_cast<size_t>(sy) * static_cast<size_t>(w) + static_cast<size_t>(sx)] * wgt;
					weights += wgt;
				}
			}
			out[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)] = sum / std::max(weights, 1e-4f);
		}
	}
	return out;
}

double ssim(const std::vector<float>& a, const std::vector<float>& b, uint32_t width, uint32_t height)
{
	constexpr int kRadius = 5;
	constexpr double kC1 = 0.01 * 0.01, kC2 = 0.03 * 0.03;
	double weights[2 * kRadius + 1];
	double total = 0;
	for (int i = -kRadius; i <= kRadius; ++i) {
		weights[i + kRadius] = std::exp(-(i * i) / (2 * 1.5 * 1.5));
		total += weights[i + kRadius];
	}
	for (double& w : weights) {
		w /= total;
	}
	const int w = static_cast<int>(width), h = static_cast<int>(height);
	// Separable blur of a, b, a^2, b^2, ab (valid region only).
	const auto blur = [&](const std::function<double(int, int)>& f) {
		std::vector<double> rows(static_cast<size_t>(w * h)), out(static_cast<size_t>(w * h));
		for (int y = 0; y < h; ++y) {
			for (int x = kRadius; x < w - kRadius; ++x) {
				double s = 0;
				for (int i = -kRadius; i <= kRadius; ++i) {
					s += weights[i + kRadius] * f(x + i, y);
				}
				rows[static_cast<size_t>(y * w + x)] = s;
			}
		}
		for (int y = kRadius; y < h - kRadius; ++y) {
			for (int x = kRadius; x < w - kRadius; ++x) {
				double s = 0;
				for (int i = -kRadius; i <= kRadius; ++i) {
					s += weights[i + kRadius] * rows[static_cast<size_t>((y + i) * w + x)];
				}
				out[static_cast<size_t>(y * w + x)] = s;
			}
		}
		return out;
	};
	const auto A = [&](int x, int y) { return static_cast<double>(a[static_cast<size_t>(y * w + x)]); };
	const auto B = [&](int x, int y) { return static_cast<double>(b[static_cast<size_t>(y * w + x)]); };
	const std::vector<double> ma = blur(A), mb = blur(B);
	const std::vector<double> aa = blur([&](int x, int y) { return A(x, y) * A(x, y); });
	const std::vector<double> bb = blur([&](int x, int y) { return B(x, y) * B(x, y); });
	const std::vector<double> ab = blur([&](int x, int y) { return A(x, y) * B(x, y); });
	double sum = 0;
	long count = 0;
	for (int y = kRadius; y < h - kRadius; ++y) {
		for (int x = kRadius; x < w - kRadius; ++x) {
			const size_t i = static_cast<size_t>(y * w + x);
			const double va = aa[i] - ma[i] * ma[i], vb = bb[i] - mb[i] * mb[i], cov = ab[i] - ma[i] * mb[i];
			sum += ((2 * ma[i] * mb[i] + kC1) * (2 * cov + kC2)) / ((ma[i] * ma[i] + mb[i] * mb[i] + kC1) * (va + vb + kC2));
			++count;
		}
	}
	return count ? sum / static_cast<double>(count) : 1.0;
}

double psnr(const std::vector<float>& a, const std::vector<float>& b)
{
	double mse = 0;
	const size_t n = std::min(a.size(), b.size());
	for (size_t i = 0; i < n; ++i) {
		const double d = static_cast<double>(a[i]) - static_cast<double>(b[i]);
		mse += d * d;
	}
	mse /= static_cast<double>(std::max<size_t>(n, 1));
	return mse <= 0 ? std::numeric_limits<double>::infinity() : 10.0 * std::log10(1.0 / mse);
}

} // namespace dice::hfe::render::rt
