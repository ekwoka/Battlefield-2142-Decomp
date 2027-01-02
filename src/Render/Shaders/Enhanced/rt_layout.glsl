// The enhanced mode's software ray tracing (not retail): the two-level BVH
// that Enhanced/RayTracing/RtScene.cpp builds, traversed as its
// Scene::intersect does, step for step (the CPU code is the reference the
// tests hold this to). SDL GPU has no hardware ray tracing, so this is
// plain compute: a stack per thread, nearer child first, any or closest
// hit, an optional start node and a node to skip (BMA's two searches).
//
// This part: the resource macros and the buffers' structs; rt_trace.glsl,
// included after the includer declares its buffers (as RT_NODES,
// RT_TRIANGLES and RT_INSTANCES), the traversal. RT_RECORD_PATH, defined
// before this, keeps the hit leaf's ancestors in rt_path (bma_sample.comp).

// The compute resource layout SDL GPU wants differs by backend: Vulkan
// takes sets (0: sampled textures, read-only storage; 1: written storage;
// 2: uniforms) and Metal one index space per kind (buffers: uniforms, then
// read-only, then written), so the MSL build (-DBF2142_MSL) numbers them
// its way.
#ifdef BF2142_MSL
#define RT_BIND(set_, spirvBinding, mslBinding) layout(set = set_, binding = mslBinding)
#define RT_BUFFER(set_, spirvBinding, mslBinding) layout(std430, set = set_, binding = mslBinding)
#else
#define RT_BIND(set_, spirvBinding, mslBinding) layout(set = set_, binding = spirvBinding)
#define RT_BUFFER(set_, spirvBinding, mslBinding) layout(std430, set = set_, binding = spirvBinding)
#endif

struct RtNode {
	vec3 lo;
	uint first;
	vec3 hi;
	uint count;
};

struct RtTriangle {
	vec4 v0;
	vec4 e1;
	vec4 e2;
};

struct RtInstance {
	vec4 rows[3]; // world to mesh
	uint blasRoot;
	uint mesh;
	float tMin; // the nearest hit it takes (rt::GpuInstance::tMin)
	uint pad1;
};

const uint RT_TLAS = 0xffffffffu;
const uint RT_NONE = 0xffffffffu;
const int RT_STACK = 64;
const int RT_MAX_PATH = 24;

struct RtHit {
	bool hit;
	float t;
	uint instance;
	uint triangle;
};

#ifdef RT_RECORD_PATH
uvec2 rt_current[RT_MAX_PATH];
uvec2 rt_path[RT_MAX_PATH];
int rt_pathLength;
#endif

