// RTAO's denoiser (enhanced.rtao; not retail): the uniform block that
// rtao_temporal.comp and rtao_atrous.comp share (RtGpu.h RtDenoiseUniforms)
// and the view-space position of a pixel, as rt_ao.glsl's rtaoSurface.
layout(std140, set = 2, binding = 0) uniform RtDenoise {
	vec4 right;          // the view's axes and camera in the world
	vec4 up;             // w: the depth from which a pixel is sky
	vec4 forward;
	vec4 eye;
	vec4 projection;     // xy: 1 / the projection's scales, zw: the jitter
	vec4 prevRight;      // the previous frame's view
	vec4 prevUp;
	vec4 prevForward;
	vec4 prevEye;
	vec4 prevProjection; // xy: the projection's scales, zw: the jitter
	uvec4 size;          // xy: the target; z: the frames the history averages at most (0: start over); w: the a-trous step
	vec4 edges;          // x: history's depth tolerance (share of the depth); y: a-trous's (share of the depth); z: its normal power; w: flags, 1 the adaptive history, 2 the local one (enhanced.rtaoGhost)
	vec4 motion;         // the motion vectors' jitters, in the full grid's uv: xy this frame's, zw last frame's
	uvec4 motionGrid;    // xy: the full target; z: its pixels per texel of this grid (1, or 2 at half size); w: 1 with the motion vectors
};

vec3 rtViewPosition(ivec2 pixel, float depth)
{
	vec2 uv = (vec2(pixel) + 0.5) / vec2(size.xy);
	vec2 ndc = vec2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0) - projection.zw;
	return vec3(ndc * projection.xy * depth, depth);
}
