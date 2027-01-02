// RTAO's per-pixel pieces shared by rtao.comp and bma_sample.comp, as
// Enhanced/RayTracing/RtAo.cpp (rt::aoSurface, aoBias, aoSample, aoFalloff,
// cosineDirection). The includer declares the RtAo uniform block, the
// normalDepth sampler and the blue-noise buffer (as RT_NOISE: 64 x 64 uints,
// two masks' ranks in the low two bytes).

// The world position (pushed off the surface) and normal of pixel `pixel`; false for the sky.
bool rtaoSurface(ivec2 pixel, out vec3 origin, out vec3 normal)
{
	vec4 c = texelFetch(normalDepth, pixel, 0);
	origin = vec3(0.0);
	normal = vec3(0.0, 1.0, 0.0);
	if (c.w >= up.w) {
		return false;
	}
	vec2 uv = (vec2(pixel) + 0.5) / vec2(size.xy);
	vec2 ndc = vec2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0) - projection.zw;
	vec3 p = vec3(ndc * projection.xy * c.w, c.w);
	vec3 viewNormal = normalize(c.xyz);
	normal = normalize(right.xyz * viewNormal.x + up.xyz * viewNormal.y + forward.xyz * viewNormal.z);
	// Off the surface by half a pixel's width there, more where it is seen
	// edge on, at most 0.15 m (rt::aoBias).
	float footprint = c.w * 2.0 * projection.y / float(size.y);
	float facing = max(abs(dot(viewNormal, normalize(p))), 0.25);
	float bias = min(0.005 + 0.5 * footprint / facing, 0.15);
	origin = eye.xyz + right.xyz * p.x + up.xyz * p.y + forward.xyz * p.z + normal * bias;
	return true;
}

// Pixel `pixel`'s ray `ray` of `rays` in frame `frame`: its blue-noise
// texel shifted by the R2 sequence (Roberts 2018), so neighbours and
// successive frames sample apart.
vec2 rtaoSample(ivec2 pixel, uint ray, uint rays, uint frame)
{
	uint noise = RT_NOISE[uint(pixel.y & 63) * 64u + uint(pixel.x & 63)];
	uint index = (frame % 1024u) * max(rays, 1u) + ray;
	float r1 = fract(float(index) * 0.7548776662), r2 = fract(float(index) * 0.5698402910);
	return vec2(fract((float(noise & 255u) + 0.5) / 256.0 + r1), fract((float((noise >> 8u) & 255u) + 0.5) / 256.0 + r2));
}

// How much a hit at `t` occludes along a ray `radius` long: fully at
// contact, not at all at the radius.
float rtaoFalloff(float t, float radius)
{
	float s = clamp(t / radius, 0.0, 1.0);
	return 1.0 - s * s;
}

// Cosine-weighted about n (Duff et al. 2017's basis).
vec3 rtaoDirection(vec3 n, vec2 u)
{
	float s = n.z < 0.0 ? -1.0 : 1.0;
	float a = -1.0 / (s + n.z);
	float b = n.x * n.y * a;
	vec3 t = vec3(1.0 + s * n.x * n.x * a, s * b, -s * n.x);
	vec3 bt = vec3(b, s + n.y * n.y * a, -n.y);
	float r = sqrt(u.x);
	float phi = 6.28318530717958 * u.y;
	return t * (r * cos(phi)) + bt * (r * sin(phi)) + n * sqrt(max(0.0, 1.0 - u.x));
}
