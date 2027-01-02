// RTAO at half resolution (enhanced.rtaoResolutionScale 0.5; not retail):
// the uniform block that rtao_downsample.comp and rtao_upsample.comp share
// (RtGpu.h RtHalfResUniforms). Half texel (x, y) stands for full texel
// (2x, 2y): RtGpu.cpp's halfGrid shifts the half grid's projection to put
// its centre there, so a half texel's position is that full texel's.
layout(std140, set = 2, binding = 0) uniform RtHalfRes {
	uvec4 size;      // xy: the full target, zw: the half one
	vec4 projection; // the full grid's: xy, 1 / the projection's scales; zw, the jitter
	vec4 edges;      // x: a tap's distance off this pixel's plane (share of the depth); y: its normal power; z: the depth from which a pixel is sky
};

ivec2 rtFullPixel(ivec2 halfTexel)
{
	return min(halfTexel * 2, ivec2(size.xy) - 1);
}

vec3 rtFullViewPosition(ivec2 pixel, float depth)
{
	vec2 uv = (vec2(pixel) + 0.5) / vec2(size.xy);
	vec2 ndc = vec2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0) - projection.zw;
	return vec3(ndc * projection.xy * depth, depth);
}
