#include <world/scene_bounds.hpp>
#include <render/buffer.hpp>
#include <render/transform.hpp>
#include <system/config.hpp>
#include <system/logger.hpp>

#include <cmath>
#include <format>
#include <fstream>
#include <iterator>
#include <utility>

namespace
{
	bool readWholeFile(const std::filesystem::path& path, std::string& text)
	{
		std::ifstream f(path, std::ios::binary);
		if (!f.is_open())
		{
			return false;
		}
		text.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
		return true;
	}

	bool halfExtentIsUsable(const scenebounds::HalfExtent& halfExtent)
	{
		for (const float component : halfExtent)
		{
			if (!std::isfinite(component) || component < 0.0f)
			{
				return false;
			}
		}
		return true;
	}

	bool loadModelHalfExtent(const std::filesystem::path& dataRoot, const msh::MESH_INDEX mesh, scenebounds::HalfExtent& out, std::string& error)
	{
		const char* const objPath = msh::MODEL_OBJ_PATH[mesh];
		if (objPath == nullptr)
		{
			error = std::format("mesh '{}' has no model file", msh::MESHNAME[mesh]);
			return false;
		}

		std::filesystem::path infoPath = dataRoot / objPath;
		infoPath.replace_extension(".info");

		std::string text;
		if (!readWholeFile(infoPath, text))
		{
			error = std::format("mesh '{}': cannot read '{}'", msh::MESHNAME[mesh], infoPath.string());
			return false;
		}

		buf::meshInfoRecord record;
		if (!buf::parseMeshInfoText(text, record))
		{
			error = std::format("mesh '{}': malformed '{}'", msh::MESHNAME[mesh], infoPath.string());
			return false;
		}

		for (size_t axis = 0; axis < msh::AXIS_MAX; ++axis)
		{
			out[axis] = record.halfExtent[axis];
		}

		if (!halfExtentIsUsable(out))
		{
			error = std::format("mesh '{}': '{}' has a negative or non-finite half extent", msh::MESHNAME[mesh], infoPath.string());
			return false;
		}
		return true;
	}
}

bool scenebounds::loadHalfExtentTable(const std::filesystem::path& dataRoot, HalfExtentTable& out, std::string& error)
{
	out = HalfExtentTable{};
	error.clear();

	for (size_t i = 0; i < msh::MESH_END; ++i)
	{
		const msh::MESH_INDEX mesh = static_cast<msh::MESH_INDEX>(i);
		if (mesh == msh::MESH_CUBE)
		{
			out[i] = msh::CUBE_HALF_EXTENT;
		}
		else if (mesh == msh::MESH_TERRAIN)
		{
			out[i] = msh::TERRAIN_HALF_EXTENT;
		}
		else if (!loadModelHalfExtent(dataRoot, mesh, out[i], error))
		{
			out = HalfExtentTable{};
			return false;
		}
	}
	return true;
}

sgh::WorldBounds scenebounds::worldBoundsOf(const DirectX::XMFLOAT4X4& worldMatrix, const HalfExtent& halfExtent)
{
	sgh::WorldBounds bounds;
	for (int c = 0; c < 3; ++c)
	{
		const double ext = std::fabs(static_cast<double>(worldMatrix.m[0][c])) * static_cast<double>(halfExtent[msh::AXIS_X])
			+ std::fabs(static_cast<double>(worldMatrix.m[1][c])) * static_cast<double>(halfExtent[msh::AXIS_Y])
			+ std::fabs(static_cast<double>(worldMatrix.m[2][c])) * static_cast<double>(halfExtent[msh::AXIS_Z]);
		bounds.mn[c] = static_cast<double>(worldMatrix.m[3][c]) - ext;
		bounds.mx[c] = static_cast<double>(worldMatrix.m[3][c]) + ext;
	}
	return bounds;
}

std::vector<sgh::WorldBounds> scenebounds::boundsFromMap(const worldMapJson& map, const HalfExtentTable& table)
{
	const std::vector<size_t> indices = worldload::loadableEntityIndices(map);
	std::vector<sgh::WorldBounds> scene;
	scene.reserve(indices.size());

	for (const size_t i : indices)
	{
		const mapEntityJson& entity = map.entities[i];
		TC_ASSERT(entity.mesh < msh::MESH_END);

		transform t;
		worldload::applyEntityTransform(entity.transform, t);

		DirectX::XMFLOAT4X4 m{};
		DirectX::XMStoreFloat4x4(&m, t.getMat());
		scene.push_back(worldBoundsOf(m, table[entity.mesh]));
	}

	TC_ASSERT(scene.size() == indices.size());
	return scene;
}

std::string scenebounds::acceptHierarchy(const std::vector<uint8_t>& bytes, const std::vector<sgh::WorldBounds>& scene, sgh::File& out)
{
	out = sgh::File{};

	sgh::ReadResult read = sgh::readFile(bytes);
	if (!read.ok)
	{
		return read.error;
	}
	if (read.file.instanceCount > MAX_CULL_INSTANCES || read.file.groupCount > MAX_CULL_INSTANCES)
	{
		return std::format("{} instances and {} groups exceed the cull capacity {}", read.file.instanceCount, read.file.groupCount, MAX_CULL_INSTANCES);
	}

	const std::string mismatch = sgh::checkSceneMatch(read.file, scene);
	if (!mismatch.empty())
	{
		return mismatch;
	}

	out = std::move(read.file);
	return {};
}
