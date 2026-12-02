#pragma once

#include <mesh_recon.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace meshrecon
{
	constexpr uint32_t DEFAULT_LOD_MAX = 7;
	constexpr uint32_t MAX_LOD_COUNT = 8;
	constexpr uint32_t DEFAULT_CLUSTER_TRIANGLES = 64;
	constexpr uint32_t MIN_CLUSTER_TRIANGLES = 4;
	constexpr uint32_t MAX_CLUSTER_TRIANGLES = 64;
	constexpr uint32_t CLUSTER_TRIANGLE_MULTIPLE = 4;
	constexpr uint32_t MESHLET_VERTEX_LIMIT = 255;

	struct ClusterVertex
	{
		float px = 0.f;
		float py = 0.f;
		float pz = 0.f;
		float nx = 0.f;
		float ny = 0.f;
		float nz = 0.f;
	};

	struct SphereBounds
	{
		float center[3] = {};
		float radius = 0.f;
		float error = 0.f;
	};

	struct BoxBounds
	{
		float center[3] = {};
		float halfExtent[3] = {};
	};

	struct Cluster
	{
		std::vector<uint32_t> indices;
		SphereBounds self;
		SphereBounds parent;
		BoxBounds box;
	};

	struct LodLevel
	{
		uint32_t clusterCount = 0;
		uint32_t indexCount = 0;
		uint32_t clusterOffset = 0;
	};

	struct LodChain
	{
		std::vector<Cluster> clusters;
		std::vector<LodLevel> levels;
	};

	struct LodBuildParams
	{
		uint32_t clusterTriangles = DEFAULT_CLUSTER_TRIANGLES;
		uint32_t maxLods = DEFAULT_LOD_MAX;
	};

	bool validateLodBuildParams(const LodBuildParams& params, std::string& error);
	uint32_t meshletVertexLimit(uint32_t clusterTriangles);
	std::vector<ClusterVertex> toClusterVertices(const PreparedMesh& mesh);
	std::vector<uint32_t> flattenTriangles(const std::vector<Triangle>& triangles);
	bool buildLodChain(const std::vector<ClusterVertex>& vertices, const std::vector<uint32_t>& indices, const LodBuildParams& params, LodChain& out, std::string& error);
	void computeClusterBoxes(const std::vector<ClusterVertex>& vertices, LodChain& chain);
	std::string validateLodChain(const std::vector<ClusterVertex>& vertices, size_t triangleCount, const LodBuildParams& params, const LodChain& chain);
	std::vector<Triangle> collectLodTriangles(const LodChain& chain);
	std::string formatObj(const PreparedMesh& mesh, const std::vector<Triangle>& lodTriangles);
	std::string formatInfo(const LodChain& chain, const Vec3d& extentLength);
}
