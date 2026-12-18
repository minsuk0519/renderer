#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace meshrecon
{
	constexpr uint32_t MAX_PLY_ELEMENT_COUNT = 1u << 26;

	struct Vec3d
	{
		double x = 0.0;
		double y = 0.0;
		double z = 0.0;
	};

	struct Vec2d
	{
		double u = 0.0;
		double v = 0.0;
	};

	struct Triangle
	{
		uint32_t i0 = 0;
		uint32_t i1 = 0;
		uint32_t i2 = 0;
	};

	struct PlyMesh
	{
		std::vector<Vec3d> positions;
		std::vector<Triangle> triangles;
		std::vector<Vec3d> normals;
		std::vector<Vec2d> texcoords;
	};

	struct PreparedMesh
	{
		std::vector<Vec3d> positions;
		std::vector<Vec3d> normals;
		std::vector<Triangle> triangles;
		Vec3d extentLength;
		std::vector<Vec2d> texcoords;
	};

	bool parsePly(std::string_view text, PlyMesh& out, std::string& error);
	bool parseGlb(std::string_view bytes, PlyMesh& out, std::string& error);
	bool readTextFile(const std::filesystem::path& path, std::string& out, std::string& error);
	bool compactUnusedVertices(PlyMesh& mesh, std::string& error);
	Vec3d centerOnBoundsMidpoint(std::vector<Vec3d>& positions);
	std::vector<Vec3d> computeVertexNormals(const std::vector<Vec3d>& positions, const std::vector<Triangle>& triangles);
	bool prepareMesh(PlyMesh mesh, PreparedMesh& out, std::string& error);
	bool writeTextFileAtomically(const std::filesystem::path& path, std::string_view text, std::string& error);
}
