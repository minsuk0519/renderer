#pragma once

#include <render/mesh.hpp>
#include <world/sgh_format.hpp>
#include <world/sgh_runtime.hpp>
#include <world/world_load.hpp>

#include <DirectXMath.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace scenebounds
{
	using HalfExtent = std::array<float, msh::AXIS_MAX>;
	using HalfExtentTable = std::array<HalfExtent, msh::MESH_END>;

	bool loadHalfExtentTable(const std::filesystem::path& dataRoot, HalfExtentTable& out, std::string& error);
	sgh::WorldBounds worldBoundsOf(const DirectX::XMFLOAT4X4& worldMatrix, const HalfExtent& halfExtent);
	std::vector<sgh::WorldBounds> boundsFromMap(const worldMapJson& map, const HalfExtentTable& table);
	std::string acceptHierarchy(const std::vector<uint8_t>& bytes, const std::vector<sgh::WorldBounds>& scene, sgh::File& out);
}
