// BMA (Chen, Xie, Yuan 2026, "BMA: A Probabilistic Sampling Framework for
// Accelerated BVH Traversal in Real-Time Ray Tracing", Computers 15(6) 363):
// the image in small tiles; each tile's centre pixel traced from the root
// (its sampling path: the ancestors of the leaf it hit); the share of the
// 3 x 3 neighbouring tiles whose paths pass the same node at the same depth
// estimates how likely all of a tile's rays meet that node; the deepest node
// at or above the threshold becomes the tile's start node, else the root.
//
// The paper's version is approximate (a ray whose hit lies outside the
// subtree misses it). Here that is the `approximate` mode; the default adds
// the fallback: a ray that finds nothing in the subtree searches the rest
// of the tree with the subtree left out, so occlusion (any hit) and the
// nearest hit come out exactly as without BMA, and the subtree only orders
// the search. Graphics only: the simulation never calls these.
#pragma once

#include "Render/Enhanced/RayTracing/RtScene.h"

#include <vector>

namespace dice::hfe::render::rt {

struct BmaSettings {
	int tile = 8;            // pixels a small tile's side (the paper's 8)
	float threshold = 0.85f; // the share of the neighbourhood that must agree (the paper's example: 0.9)
	bool approximate = false; // the paper's: no fallback when the subtree holds no hit
	// Which ray samples a tile: its centre pixel's first AO ray (the paper's
	// way: the same kind of ray as those it maps), or the camera ray to that
	// pixel's surface (AO rays start there; most AO rays miss, and a miss
	// leaves no path).
	enum class Sample { AoRay, CameraRay } sample = Sample::AoRay;
};

// Each tile's start node from the tiles' sampling paths (row-major,
// tilesX x tilesY; an empty path is a sample that hit nothing).
std::vector<NodeRef> bmaMapping(const std::vector<Path>& paths, int tilesX, int tilesY, float threshold);

// A trace that starts at `start` (a tile's mapping): exact unless
// `approximate`. Physics and hit detection must not call it.
bool bmaIntersect(const Scene& scene, const Ray& ray, Hit& hit, bool anyHit, NodeRef start, bool approximate,
	TraceStats* stats = nullptr);

// How often the fallback ran and how deep the start nodes were (the report's).
struct BmaStats {
	uint64_t tiles = 0;
	uint64_t mapped = 0;     // tiles that start below the root
	uint64_t depthSum = 0;   // of their start nodes
	uint64_t blasStarts = 0; // of them, starting inside a BLAS
};
BmaStats bmaStats(const std::vector<NodeRef>& mapping, const std::vector<Path>& paths);

} // namespace dice::hfe::render::rt
