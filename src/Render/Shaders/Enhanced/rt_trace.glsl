// The traversal (rt_layout.glsl has the rest): the includer declares its
// buffers first, as RT_NODES, RT_TRIANGLES and RT_INSTANCES.

vec3 rtInverse(vec3 d)
{
	return vec3(abs(d.x) > 1e-30 ? 1.0 / d.x : (d.x < 0.0 ? -1e30 : 1e30),
		abs(d.y) > 1e-30 ? 1.0 / d.y : (d.y < 0.0 ? -1e30 : 1e30),
		abs(d.z) > 1e-30 ? 1.0 / d.z : (d.z < 0.0 ? -1e30 : 1e30));
}

// The slab test: the entry distance, or -1 for a miss.
float rtBox(uint node, vec3 o, vec3 inv, float tMin, float tMax)
{
	vec3 t0 = (RT_NODES[node].lo - o) * inv;
	vec3 t1 = (RT_NODES[node].hi - o) * inv;
	vec3 lo = min(t0, t1), hi = max(t0, t1);
	float enter = max(max(lo.x, lo.y), max(lo.z, tMin));
	float leave = min(min(hi.x, hi.y), min(hi.z, tMax));
	return enter <= leave ? enter : -1.0;
}

// Moller-Trumbore, both faces: rt::intersectTriangle.
bool rtTriangleV(vec3 v0, vec3 e1, vec3 e2, vec3 o, vec3 d, float tMin, float tMax, out float t)
{
	t = 0.0;
	vec3 p = cross(d, e2);
	float det = dot(e1, p);
	if (abs(det) < 1e-12) {
		return false;
	}
	float inv = 1.0 / det;
	vec3 s = o - v0;
	float u = dot(s, p) * inv;
	if (u < 0.0 || u > 1.0) {
		return false;
	}
	vec3 q = cross(s, e1);
	float v = dot(d, q) * inv;
	if (v < 0.0 || u + v > 1.0) {
		return false;
	}
	t = dot(e2, q) * inv;
	return t > tMin && t < tMax;
}

bool rtTriangle(uint index, vec3 o, vec3 d, float tMin, float tMax, out float t)
{
	return rtTriangleV(RT_TRIANGLES[index].v0.xyz, RT_TRIANGLES[index].e1.xyz, RT_TRIANGLES[index].e2.xyz, o, d, tMin,
		tMax, t);
}

// One instance's BLAS from `root`, the ray in its space. Returns true to stop (an any hit).
bool rtTraceBlas(uint instance, uint root, int depth, vec3 wo, vec3 wd, float tMin, inout float tMax, bool anyHit,
	uvec2 skip, inout RtHit hit)
{
	vec4 r0 = RT_INSTANCES[instance].rows[0], r1 = RT_INSTANCES[instance].rows[1], r2 = RT_INSTANCES[instance].rows[2];
	vec3 o = vec3(dot(r0.xyz, wo) + r0.w, dot(r1.xyz, wo) + r1.w, dot(r2.xyz, wo) + r2.w);
	vec3 d = vec3(dot(r0.xyz, wd), dot(r1.xyz, wd), dot(r2.xyz, wd));
	vec3 inv = rtInverse(d);
	uint skipNode = skip.x == instance ? skip.y : RT_NONE;
	if (root == skipNode) {
		return false;
	}
	tMin = max(tMin, RT_INSTANCES[instance].tMin); // t: the same parameter in mesh space
	float rootEntry = rtBox(root, o, inv, tMin, tMax);
	if (rootEntry < 0.0) {
		return false;
	}
	uint stackNode[RT_STACK];
	float stackEntry[RT_STACK];
#ifdef RT_RECORD_PATH
	int stackDepth[RT_STACK];
	stackDepth[0] = depth;
#endif
	int top = 0;
	stackNode[0] = root;
	stackEntry[0] = rootEntry;
	top = 1;
	while (top > 0) {
		--top;
		uint n = stackNode[top];
		if (stackEntry[top] > tMax) {
			continue;
		}
#ifdef RT_RECORD_PATH
		int nodeDepth = stackDepth[top];
		if (nodeDepth < RT_MAX_PATH) {
			rt_current[nodeDepth] = uvec2(instance, n);
		}
#endif
		uint first = RT_NODES[n].first, count = RT_NODES[n].count;
		if (count == 0u) {
			uint a = first, b = first + 1u;
			float t0 = a == skipNode ? -1.0 : rtBox(a, o, inv, tMin, tMax);
			float t1 = b == skipNode ? -1.0 : rtBox(b, o, inv, tMin, tMax);
			// Never taken: the builder keeps every tree within kMaxDepth
			// (48) levels, and a depth-first walk that pushes both children
			// holds at most one more node than the depth (RtScene.h kStackSize).
			if (top + 2 > RT_STACK) {
				continue;
			}
			if (t0 >= 0.0 && t1 >= 0.0) {
				bool firstNear = t0 <= t1;
				stackNode[top] = firstNear ? b : a;
				stackEntry[top] = firstNear ? t1 : t0;
#ifdef RT_RECORD_PATH
				stackDepth[top] = nodeDepth + 1;
#endif
				++top;
				stackNode[top] = firstNear ? a : b;
				stackEntry[top] = firstNear ? t0 : t1;
#ifdef RT_RECORD_PATH
				stackDepth[top] = nodeDepth + 1;
#endif
				++top;
			} else if (t0 >= 0.0 || t1 >= 0.0) {
				stackNode[top] = t0 >= 0.0 ? a : b;
				stackEntry[top] = t0 >= 0.0 ? t0 : t1;
#ifdef RT_RECORD_PATH
				stackDepth[top] = nodeDepth + 1;
#endif
				++top;
			}
			continue;
		}
		for (uint i = first; i < first + count; ++i) {
			float t;
			if (rtTriangle(i, o, d, tMin, tMax, t)) {
				tMax = t;
				hit.hit = true;
				hit.t = t;
				hit.instance = instance;
				hit.triangle = i;
#ifdef RT_RECORD_PATH
				rt_pathLength = min(nodeDepth + 1, RT_MAX_PATH);
				for (int k = 0; k < rt_pathLength; ++k) {
					rt_path[k] = rt_current[k];
				}
#endif
				if (anyHit) {
					return true;
				}
			}
		}
	}
	return false;
}

// A TLAS from `root` (static or the moving objects'), leaving out
// `skipNode`'s subtree; true to stop (an any hit).
bool rtTraceTlas(uint root, vec3 o, vec3 d, float tMin, inout float tMax, bool anyHit, uint skipNode, uvec2 skip,
	inout RtHit hit)
{
	vec3 inv = rtInverse(d);
	float rootEntry = rtBox(root, o, inv, tMin, tMax);
	if (rootEntry < 0.0) {
		return false;
	}
	uint stackNode[RT_STACK];
	float stackEntry[RT_STACK];
	int stackDepth[RT_STACK];
	stackNode[0] = root;
	stackEntry[0] = rootEntry;
	stackDepth[0] = 0;
	int top = 1;
	while (top > 0) {
		--top;
		uint n = stackNode[top];
		int nodeDepth = stackDepth[top];
		if (stackEntry[top] > tMax) {
			continue;
		}
#ifdef RT_RECORD_PATH
		if (nodeDepth < RT_MAX_PATH) {
			rt_current[nodeDepth] = uvec2(RT_TLAS, n);
		}
#endif
		uint first = RT_NODES[n].first, count = RT_NODES[n].count;
		if (count == 0u) {
			uint a = first, b = first + 1u;
			float t0 = a == skipNode ? -1.0 : rtBox(a, o, inv, tMin, tMax);
			float t1 = b == skipNode ? -1.0 : rtBox(b, o, inv, tMin, tMax);
			// Never taken: the builder keeps every tree within kMaxDepth
			// (48) levels, and a depth-first walk that pushes both children
			// holds at most one more node than the depth (RtScene.h kStackSize).
			if (top + 2 > RT_STACK) {
				continue;
			}
			if (t0 >= 0.0 && t1 >= 0.0) {
				bool firstNear = t0 <= t1;
				stackNode[top] = firstNear ? b : a;
				stackEntry[top] = firstNear ? t1 : t0;
				stackDepth[top] = nodeDepth + 1;
				++top;
				stackNode[top] = firstNear ? a : b;
				stackEntry[top] = firstNear ? t0 : t1;
				stackDepth[top] = nodeDepth + 1;
				++top;
			} else if (t0 >= 0.0 || t1 >= 0.0) {
				stackNode[top] = t0 >= 0.0 ? a : b;
				stackEntry[top] = t0 >= 0.0 ? t0 : t1;
				stackDepth[top] = nodeDepth + 1;
				++top;
			}
			continue;
		}
		for (uint i = first; i < first + count; ++i) {
			if (rtTraceBlas(i, RT_INSTANCES[i].blasRoot, nodeDepth + 1, o, d, tMin, tMax, anyHit, skip, hit)) {
				return true;
			}
		}
	}
	return false;
}

// Scene::intersect: closest (anyHit false) or any hit in (tMin, tMax),
// searching only `start`'s subtree (uvec2(RT_TLAS, 0): the root) and
// leaving out `skip`'s (uvec2(RT_TLAS, RT_NONE): nothing), then, with
// `dynamic`, the moving objects' TLAS whole (`moving`: their count, the
// root node, the first instance; x 0: none). A hit on a moving object
// records no path.
RtHit rtTrace(vec3 o, vec3 d, float tMin, float tMax, bool anyHit, uvec2 start, uvec2 skip, uint tlasNodes,
	bool dynamic, uvec4 moving)
{
	RtHit hit;
	hit.hit = false;
	hit.t = 0.0;
	hit.instance = 0u;
	hit.triangle = 0u;
#ifdef RT_RECORD_PATH
	rt_pathLength = 0;
#endif
	bool done = false;
	if (start.x != RT_TLAS) {
		done = rtTraceBlas(start.x, start.y, 0, o, d, tMin, tMax, anyHit, skip, hit);
	} else if (start.y < tlasNodes && start != skip) {
		done = rtTraceTlas(start.y, o, d, tMin, tMax, anyHit, skip.x == RT_TLAS ? skip.y : RT_NONE, skip, hit);
	}
	if (!done && dynamic && moving.x > 0u) {
		rtTraceTlas(moving.y, o, d, tMin, tMax, anyHit, RT_NONE, uvec2(RT_TLAS, RT_NONE), hit);
#ifdef RT_RECORD_PATH
		if (hit.hit && hit.instance >= moving.z) {
			rt_pathLength = 0;
		}
#endif
	}
	return hit;
}
