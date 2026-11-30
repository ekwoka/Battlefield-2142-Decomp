#include "Render/Enhanced/RayTracing/RtBma.h"

#include <algorithm>

namespace dice::hfe::render::rt {

std::vector<NodeRef> bmaMapping(const std::vector<Path>& paths, int tilesX, int tilesY, float threshold)
{
	std::vector<NodeRef> mapping(static_cast<size_t>(std::max(tilesX, 0) * std::max(tilesY, 0)), kRoot);
	for (int ty = 0; ty < tilesY; ++ty) {
		for (int tx = 0; tx < tilesX; ++tx) {
			const Path& own = paths[static_cast<size_t>(ty * tilesX + tx)];
			// The deepest node of its own path that enough of the neighbourhood shares.
			for (int d = own.length - 1; d >= 1; --d) {
				int agree = 0, total = 0;
				for (int y = ty - 1; y <= ty + 1; ++y) {
					for (int x = tx - 1; x <= tx + 1; ++x) {
						if (x < 0 || y < 0 || x >= tilesX || y >= tilesY) {
							continue;
						}
						++total;
						const Path& other = paths[static_cast<size_t>(y * tilesX + x)];
						agree += other.length > d && other.nodes[d] == own.nodes[d] ? 1 : 0;
					}
				}
				if (total > 0 && static_cast<float>(agree) >= threshold * static_cast<float>(total)) {
					mapping[static_cast<size_t>(ty * tilesX + tx)] = own.nodes[d];
					break;
				}
			}
		}
	}
	return mapping;
}

bool bmaIntersect(const Scene& scene, const Ray& ray, Hit& hit, bool anyHit, NodeRef start, bool approximate,
	TraceStats* stats)
{
	if (start == kRoot) {
		return scene.intersect(ray, hit, anyHit, stats);
	}
	const bool found = scene.intersect(ray, hit, anyHit, stats, start);
	if (approximate || (found && anyHit)) {
		return found;
	}
	// The rest of the tree, nearer than what the subtree found (if anything);
	// the moving objects were searched whole with the subtree.
	Ray rest = ray;
	if (found) {
		rest.tMax = hit.t;
	}
	Hit other;
	TraceStats more;
	const bool foundRest = scene.intersect(rest, other, anyHit, &more, kRoot, start, nullptr, false);
	if (stats) {
		more.rays = 0; // the same ray
		stats->add(more);
	}
	if (foundRest) {
		hit = other;
	}
	return found || foundRest;
}

BmaStats bmaStats(const std::vector<NodeRef>& mapping, const std::vector<Path>& paths)
{
	BmaStats s;
	for (size_t i = 0; i < mapping.size(); ++i) {
		++s.tiles;
		if (mapping[i] == kRoot) {
			continue;
		}
		++s.mapped;
		s.blasStarts += mapping[i].instance != kTlas ? 1 : 0;
		const Path& p = paths[i];
		for (int d = 0; d < p.length; ++d) {
			if (p.nodes[d] == mapping[i]) {
				s.depthSum += static_cast<uint64_t>(d);
				break;
			}
		}
	}
	return s;
}

} // namespace dice::hfe::render::rt
