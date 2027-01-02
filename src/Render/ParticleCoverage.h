#pragma once

// How much of the screen a particle covers, for BF2142_FRAME_STATS'
// particle-stats line (FrameStats::ParticleOverdraw): the sum over a frame is
// the overdraw in screens' worth of pixels the particle pass shades. An
// estimate: a sprite is its screen-aligned square (particle.vert: corners +-1
// plus the pivot, x size) clipped to the screen; a placed triangle (trails,
// non-screen-aligned quads) its projected area, not clipped, and none when a
// corner is behind the near plane.

#include "Render/RenderMath.h"

#include <algorithm>
#include <cmath>

namespace dice::hfe::render {

struct CoverageView {
	Vec3f eye, forward, right, up; // up as drawParticles builds it
	float tanHalfFovY = 1;
	float aspect = 1; // width / height
	float nearPlane = 0.5f;
};

inline CoverageView coverageView(const Vec3f& eye, const Vec3f& forward, const Vec3f& right, float fovY, float aspect,
	float nearPlane)
{
	return {eye, forward, right, cross(forward, right) * -1.0f, std::tan(fovY / 2), aspect, nearPlane};
}

// A screen-aligned square of half-size `size` about `center` moved by
// pivot x size: its share of the screen, 0..1.
inline float spriteScreenShare(const CoverageView& v, const Vec3f& center, float size, float pivotX = 0,
	float pivotY = 0)
{
	const Vec3f d = center - v.eye;
	const float depth = dot(d, v.forward);
	if (depth <= std::max(v.nearPlane, size)) {
		// Through or right in front of the camera: counted as the whole screen
		// when any of it can be in front, none when all of it is behind.
		return depth + size > v.nearPlane ? 1.0f : 0.0f;
	}
	const float halfHeight = depth * v.tanHalfFovY, halfWidth = halfHeight * v.aspect;
	const float x = (dot(d, v.right) + pivotX * size) / halfWidth, y = (dot(d, v.up) + pivotY * size) / halfHeight;
	const float hx = size / halfWidth, hy = size / halfHeight;
	const float w = std::clamp(std::min(x + hx, 1.0f) - std::max(x - hx, -1.0f), 0.0f, 2.0f);
	const float h = std::clamp(std::min(y + hy, 1.0f) - std::max(y - hy, -1.0f), 0.0f, 2.0f);
	return w * h / 4;
}

// A placed triangle's projected area as a share of the screen.
inline float triangleScreenShare(const CoverageView& v, const Vec3f& a, const Vec3f& b, const Vec3f& c)
{
	float ndc[3][2];
	const Vec3f* corners[3] = {&a, &b, &c};
	for (int i = 0; i < 3; ++i) {
		const Vec3f d = *corners[i] - v.eye;
		const float depth = dot(d, v.forward);
		if (depth <= v.nearPlane) {
			return 0;
		}
		ndc[i][0] = dot(d, v.right) / (depth * v.tanHalfFovY * v.aspect);
		ndc[i][1] = dot(d, v.up) / (depth * v.tanHalfFovY);
	}
	const float area = 0.5f * std::fabs((ndc[1][0] - ndc[0][0]) * (ndc[2][1] - ndc[0][1])
		- (ndc[2][0] - ndc[0][0]) * (ndc[1][1] - ndc[0][1]));
	return std::min(area / 4, 1.0f);
}

} // namespace dice::hfe::render
