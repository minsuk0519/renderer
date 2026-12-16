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
	constexpr uint32_t DAG_FORMAT_VERSION = 1;
	constexpr uint32_t DAG_BVH_FORMAT_VERSION = 1;
	constexpr uint32_t DAG_BVH_NODE_WIDTH = 8;
	constexpr uint32_t DAG_BVH_MAX_DEPTH = 8;
	constexpr uint32_t DAG_BVH_NO_GROUP = UINT32_MAX;
	constexpr uint32_t DAG_PARTITION_SIZE = 16;
	constexpr float DAG_SIMPLIFY_RATIO = 0.5f;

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

	struct DagSphere
	{
		float center[3] = {};
		float radius = 0.f;
	};

	struct DagGroup
	{
		uint32_t level = 0;
		uint32_t clusterOffset = 0;
		uint32_t clusterCount = 0;
		DagSphere bounds;
		float error = 0.f;
	};

	struct DagLeaf
	{
		uint32_t group = 0;
		uint32_t lod0Cluster = 0;
	};

	struct DagCluster
	{
		std::vector<uint32_t> indices;
		uint32_t group = 0;
		uint32_t childGroup = 0;
		DagSphere bounds;
		BoxBounds box;
	};

	struct DagBvhNode
	{
		DagSphere bounds;
		float error = 0.f;
		uint32_t group = DAG_BVH_NO_GROUP;
		uint32_t childOffset = 0;
		uint32_t childCount = 0;
	};

	struct ClusterDag
	{
		std::vector<DagGroup> groups;
		std::vector<DagLeaf> leaves;
		std::vector<DagCluster> clusters;
		std::vector<DagBvhNode> bvh;
	};

	struct LodChain
	{
		std::vector<Cluster> clusters;
		std::vector<LodLevel> levels;
		ClusterDag dag;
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
	bool buildClusterDag(const std::vector<ClusterVertex>& vertices, const LodChain& chain, const LodBuildParams& params, ClusterDag& out, std::string& error);
	std::string validateClusterDag(const std::vector<ClusterVertex>& vertices, const LodChain& chain, const LodBuildParams& params);
	uint32_t dagLevelCount(const ClusterDag& dag);
	bool buildDagBvh(const ClusterDag& dag, std::vector<DagBvhNode>& out, std::string& error);
	void computeClusterBoxes(const std::vector<ClusterVertex>& vertices, LodChain& chain);
	std::string validateLodChain(const std::vector<ClusterVertex>& vertices, size_t triangleCount, const LodBuildParams& params, const LodChain& chain);
	std::vector<Triangle> collectLodTriangles(const LodChain& chain);
	void buildMeshletWindowTable(const std::vector<uint32_t>& clusterIndices, std::vector<uint32_t>& vertexTable, std::vector<uint32_t>& localIndices);
	bool applyMeshletWindow(PreparedMesh& mesh, LodChain& chain, std::string& error);
	std::string formatObj(const PreparedMesh& mesh, const std::vector<Triangle>& lodTriangles);
	std::string formatInfo(const LodChain& chain, const Vec3d& extentLength);
}
