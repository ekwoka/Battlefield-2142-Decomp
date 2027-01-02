#include "Render/Enhanced/RayTracing/RtLevel.h"

#include "Geometry/MeshFile.h"

#include <algorithm>
#include <cctype>
#include <unordered_map>
#include <utility>

namespace dice::hfe::render::rt {

namespace {

bool additive(const std::string& technique)
{
	std::string t = technique;
	std::transform(t.begin(), t.end(), t.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return t.find("alpha_one") != std::string::npos;
}

} // namespace

std::vector<MeshInput> partMeshInputs(const geom::MeshFile& file, size_t geometry, size_t lod, bool bundled)
{
	std::vector<MeshInput> parts;
	const geom::VertexElement* position = file.element(geom::VertexUsage::Position);
	if (!position || geometry >= file.geometries.size() || file.geometries[geometry].lods.empty()) {
		return parts;
	}
	const geom::VertexElement* blend = bundled ? file.element(geom::VertexUsage::BlendIndices) : nullptr;
	if (blend && static_cast<uint32_t>(blend->offset) >= file.vertexStride) {
		blend = nullptr;
	}
	const auto partOf = [&](uint32_t vertex) -> size_t {
		const size_t at = static_cast<size_t>(vertex) * file.vertexStride + (blend ? blend->offset : 0);
		return blend && at < file.vertices.size() ? std::min<size_t>(file.vertices[at], 63) : 0;
	};
	const auto& lods = file.geometries[geometry].lods;
	const geom::MeshLod& l = lods[std::min(lod, lods.size() - 1)];
	std::vector<std::unordered_map<uint32_t, uint32_t>> remaps; // by part: file vertex -> its positions
	for (const geom::MeshMaterial& material : l.materials) {
		if (material.alphaMode != 0 || additive(material.technique)) {
			continue; // blended, alpha tested (leaves, fences) or glows: let light through
		}
		const size_t end = static_cast<size_t>(material.indexStart) + material.indexCount - material.indexCount % 3;
		if (end > file.indices.size()) {
			continue;
		}
		for (size_t i = material.indexStart; i < end; i += 3) {
			const size_t part = partOf(material.vertexStart + file.indices[i]);
			if (part >= parts.size()) {
				parts.resize(part + 1);
				remaps.resize(part + 1);
			}
			MeshInput& mesh = parts[part];
			auto& remap = remaps[part];
			uint32_t corner[3];
			bool ok = true;
			for (int c = 0; c < 3 && ok; ++c) {
				const uint32_t vertex = material.vertexStart + file.indices[i + static_cast<size_t>(c)];
				auto [it, added] = remap.try_emplace(vertex, static_cast<uint32_t>(mesh.positions.size()));
				if (added) {
					float p[3];
					if (!file.readFloats(vertex, *position, p, 3)) {
						remap.erase(it);
						ok = false;
						break;
					}
					mesh.positions.push_back({p[0], p[1], p[2]});
				}
				corner[c] = it->second;
			}
			if (ok) {
				mesh.indices.insert(mesh.indices.end(), {corner[0], corner[1], corner[2]});
			}
		}
	}
	return parts;
}

SkinnedInput skinnedMeshInput(const geom::MeshFile& file, size_t geometry, size_t lod)
{
	SkinnedInput mesh;
	const geom::VertexElement* position = file.element(geom::VertexUsage::Position);
	const geom::VertexElement* blend = file.element(geom::VertexUsage::BlendIndices);
	const geom::VertexElement* weight = file.element(geom::VertexUsage::BlendWeight);
	if (!position || !blend || static_cast<uint32_t>(blend->offset) + 1 >= file.vertexStride ||
		geometry >= file.geometries.size() || file.geometries[geometry].lods.empty()) {
		return mesh;
	}
	const auto& lods = file.geometries[geometry].lods;
	const geom::MeshLod& l = lods[std::min(lod, lods.size() - 1)];
	uint32_t rigBase = 0;
	for (size_t m = 0; m < l.materials.size() && m < l.rigs.size(); rigBase += static_cast<uint32_t>(l.rigs[m].size()), ++m) {
		const geom::MeshMaterial& material = l.materials[m];
		const uint32_t rigSize = static_cast<uint32_t>(l.rigs[m].size());
		if (material.alphaMode != 0 || additive(material.technique) || rigSize == 0) {
			continue;
		}
		const size_t end = static_cast<size_t>(material.indexStart) + material.indexCount - material.indexCount % 3;
		if (end > file.indices.size()) {
			continue;
		}
		std::unordered_map<uint32_t, uint32_t> remap; // this material's file vertex -> its SkinVertex
		for (size_t i = material.indexStart; i < end; i += 3) {
			uint32_t corner[3];
			bool ok = true;
			for (int c = 0; c < 3 && ok; ++c) {
				const uint32_t vertex = material.vertexStart + file.indices[i + static_cast<size_t>(c)];
				auto [it, added] = remap.try_emplace(vertex, static_cast<uint32_t>(mesh.vertices.size()));
				if (added) {
					const size_t at = static_cast<size_t>(vertex) * file.vertexStride + blend->offset;
					float p[3];
					SkinVertex v;
					if (at + 1 >= file.vertices.size() || !file.readFloats(vertex, *position, p, 3) ||
						file.vertices[at] >= rigSize || file.vertices[at + 1] >= rigSize) {
						remap.erase(it);
						ok = false;
						break;
					}
					v.position = {p[0], p[1], p[2]};
					v.bones[0] = static_cast<uint16_t>(rigBase + file.vertices[at]);
					v.bones[1] = static_cast<uint16_t>(rigBase + file.vertices[at + 1]);
					if (weight) {
						file.readFloats(vertex, *weight, &v.weight, 1);
					}
					mesh.vertices.push_back(v);
				}
				corner[c] = it->second;
			}
			if (ok) {
				mesh.indices.insert(mesh.indices.end(), {corner[0], corner[1], corner[2]});
			}
		}
	}
	return mesh;
}

MeshInput staticMeshInput(const geom::MeshFile& file, size_t geometry, size_t lod)
{
	std::vector<MeshInput> parts = partMeshInputs(file, geometry, lod, false);
	return parts.empty() ? MeshInput {} : std::move(parts[0]);
}

int gridStep(int width, int height, int maxCells)
{
	const int cells = std::max(width, height) - 1;
	if (cells <= 0 || maxCells <= 0) {
		return 1;
	}
	return std::max(1, (cells + maxCells - 1) / maxCells);
}

std::vector<MeshInput> gridChunks(int width, int height, const std::function<Vec3f(int, int)>& position, int step,
	int chunk)
{
	std::vector<MeshInput> chunks;
	if (width < 2 || height < 2 || step < 1 || chunk < 1) {
		return chunks;
	}
	// The sampled columns and rows: every step-th, and the last.
	const auto axis = [step](int n) {
		std::vector<int> at;
		for (int i = 0; i < n - 1; i += step) {
			at.push_back(i);
		}
		at.push_back(n - 1);
		return at;
	};
	const std::vector<int> xs = axis(width), ys = axis(height);
	const int cellsX = static_cast<int>(xs.size()) - 1, cellsY = static_cast<int>(ys.size()) - 1;
	for (int cy = 0; cy < cellsY; cy += chunk) {
		for (int cx = 0; cx < cellsX; cx += chunk) {
			const int nx = std::min(chunk, cellsX - cx), ny = std::min(chunk, cellsY - cy);
			MeshInput m;
			for (int j = 0; j <= ny; ++j) {
				for (int i = 0; i <= nx; ++i) {
					m.positions.push_back(position(xs[static_cast<size_t>(cx + i)], ys[static_cast<size_t>(cy + j)]));
				}
			}
			const uint32_t row = static_cast<uint32_t>(nx + 1);
			for (uint32_t j = 0; j < static_cast<uint32_t>(ny); ++j) {
				for (uint32_t i = 0; i < static_cast<uint32_t>(nx); ++i) {
					const uint32_t a = j * row + i;
					// Split along (x + 1, y)-(x, y + 1), as Heightmap::heightAndNormal.
					m.indices.insert(m.indices.end(), {a, a + row, a + 1, a + 1, a + row, a + row + 1});
				}
			}
			chunks.push_back(std::move(m));
		}
	}
	return chunks;
}

Heightfield gridHeightfield(int width, int height, const std::function<Vec3f(int, int)>& position, int step)
{
	Heightfield f;
	if (width < 2 || height < 2 || step < 1) {
		return f;
	}
	f.width = (width - 1) / step + 1;
	f.height = (height - 1) / step + 1;
	if (f.width < 2 || f.height < 2) {
		return Heightfield {};
	}
	const Vec3f origin = position(0, 0), corner = position(step, step);
	f.originX = origin.x;
	f.originZ = origin.z;
	f.cellX = corner.x - origin.x;
	f.cellZ = corner.z - origin.z;
	f.heights.resize(static_cast<size_t>(f.width) * static_cast<size_t>(f.height));
	for (int z = 0; z < f.height; ++z) {
		for (int x = 0; x < f.width; ++x) {
			f.heights[static_cast<size_t>(z) * static_cast<size_t>(f.width) + static_cast<size_t>(x)] =
				position(x * step, z * step).y;
		}
	}
	f.updateRange();
	return f;
}

} // namespace dice::hfe::render::rt
