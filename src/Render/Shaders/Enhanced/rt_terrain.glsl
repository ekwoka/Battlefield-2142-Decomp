// The terrain as a heightfield (enhanced.rtao; not retail): rt::intersectHeightfield
// (Enhanced/RayTracing/RtScene.cpp), step for step. The includer declares
// the heights, row by row, as RT_HEIGHTS, and includes rt_trace.glsl first.

float rtHeight(int x, int z, int width)
{
	return RT_HEIGHTS[z * width + x];
}

// The nearest crossing in (tMin, tMax) of the field `field` (x, z of its
// first sample; its cells' x and z size) with `samples` (samples across and
// down, as floats; the lowest and highest height). False when none, or no
// field (fewer than 2 x 2 samples).
bool rtHeightfield(vec4 field, vec4 samples, vec3 o, vec3 d, float tMin, float tMax, out float t)
{
	t = tMax;
	int width = int(samples.x), height = int(samples.y);
	if (width < 2 || height < 2) {
		return false;
	}
	// The field's box clips the ray.
	vec3 lo = vec3(field.x, samples.z, field.y);
	vec3 hi = vec3(field.x + float(width - 1) * field.z, samples.w, field.y + float(height - 1) * field.w);
	vec3 inv = rtInverse(d);
	vec3 t0 = (lo - o) * inv, t1 = (hi - o) * inv;
	vec3 a = min(t0, t1), b = max(t0, t1);
	float enter = max(max(a.x, a.y), max(a.z, tMin));
	float leave = min(min(b.x, b.y), min(b.z, tMax));
	if (enter > leave) {
		return false;
	}
	// The cell the ray enters at, then cell by cell along x and z.
	int lastX = width - 2, lastZ = height - 2;
	int cx = clamp(int(floor((o.x + d.x * enter - field.x) / field.z)), 0, lastX);
	int cz = clamp(int(floor((o.z + d.z * enter - field.y) / field.w)), 0, lastZ);
	int stepX = d.x > 0.0 ? 1 : (d.x < 0.0 ? -1 : 0), stepZ = d.z > 0.0 ? 1 : (d.z < 0.0 ? -1 : 0);
	const float far = 3.40282347e38;
	float nextX = stepX == 0 ? far : (field.x + float(cx + (stepX > 0 ? 1 : 0)) * field.z - o.x) * inv.x;
	float nextZ = stepZ == 0 ? far : (field.y + float(cz + (stepZ > 0 ? 1 : 0)) * field.w - o.z) * inv.z;
	float deltaX = stepX == 0 ? 0.0 : field.z * abs(inv.x), deltaZ = stepZ == 0 ? 0.0 : field.w * abs(inv.z);
	bool found = false;
	for (int steps = 0; steps < width + height; ++steps) {
		float x0 = field.x + float(cx) * field.z, z0 = field.y + float(cz) * field.w;
		vec3 p00 = vec3(x0, rtHeight(cx, cz, width), z0), p10 = vec3(x0 + field.z, rtHeight(cx + 1, cz, width), z0);
		vec3 p01 = vec3(x0, rtHeight(cx, cz + 1, width), z0 + field.w);
		vec3 p11 = vec3(x0 + field.z, rtHeight(cx + 1, cz + 1, width), z0 + field.w);
		float th;
		// Split along (x + 1, z)-(x, z + 1), as Heightmap::heightAndNormal.
		if (rtTriangleV(p00, p10 - p00, p01 - p00, o, d, tMin, tMax, th)) {
			tMax = th;
			found = true;
		}
		if (rtTriangleV(p11, p01 - p11, p10 - p11, o, d, tMin, tMax, th)) {
			tMax = th;
			found = true;
		}
		// A cell's triangles lie over it: a hit here is nearer than any further on.
		if (found || min(nextX, nextZ) >= tMax) {
			break;
		}
		if (nextX <= nextZ) {
			cx += stepX;
			nextX += deltaX;
		} else {
			cz += stepZ;
			nextZ += deltaZ;
		}
		if (cx < 0 || cx > lastX || cz < 0 || cz > lastZ) {
			break;
		}
	}
	t = tMax;
	return found;
}
