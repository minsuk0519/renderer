#pragma once

#include <render\buffer.hpp>
#include <render/meshlet.hpp>

#include <wrl.h>
#include <d3d12.h>
#include <array>
#include <vector>

class mesh;

namespace msh
{
	enum MESH_INDEX
	{
		MESH_CUBE = 0,
		MESH_SPHERE,
		MESH_BUNNY,
		MESH_TERRAIN,
		MESH_END,
		MESH_SIZE,
	};

	static constexpr const char* MESHNAME[] = {
		"Cube",
		"Sphere",
		"Bunny",
		"Terrain",
	};

	bool loadResources();
	void cleanUp();

	constexpr uint TERRAIN_GRID_SQUARES = 512;
	constexpr uint TERRAIN_GRID_VERTICES = TERRAIN_GRID_SQUARES + 1;
	constexpr uint TERRAIN_CLUSTER_INDEX_COUNT = 3 * THREADS_NUM_CLUSTERS;

	std::vector<uint> terrainGridIndices();
	meshData* setUpTerrain();

	mesh* getMesh(const uint& idx);
	mesh* getMesh(const MESH_INDEX idx);

	enum AXIS_ENUM
	{
		AXIS_X = 0,
		AXIS_Y,
		AXIS_Z,
		AXIS_MAX,
	};

	constexpr std::array<float, AXIS_MAX> CUBE_HALF_EXTENT = { 1.0f, 1.0f, 1.0f };
	constexpr std::array<float, AXIS_MAX> TERRAIN_HALF_EXTENT = { 256.0f, 128.0f, 256.0f };
	constexpr const char* DATA_ROOT = "data/";
	constexpr const char* MODEL_OBJ_PATH[MESH_END] = { nullptr, "asset/model/sphere.obj", "asset/model/bunny.obj", nullptr };

	void guiMeshSetting(bool& meshWindow, uint& meshID);

#if ENGINE_DEBUG_MESH
	void guiMeshViewSetting(bool openMeshClick, uint meshID);
	void closeMeshView();
#endif // #if ENGINE_DEBUG_MESH
}

struct lodInfos
{
	//how many clusters in lod
	uint clusterNum = 0;
	//number of indices in lods
	uint totalIndicesCount = 0;
	std::vector<uint> indexSize;
};

struct aabbbound
{
	float center[3];
	float hExtent[3];
};

struct spherebound
{
	float radius;
	float center[3];
};

struct clusterbounddata
{
	spherebound sphere;
	aabbbound aabb;
};

struct bound
{
	float radius;
	//half extent
	float halfExtent[msh::AXIS_MAX];
};

struct meshData
{
	uint lodNum = 1;
	std::vector<lodInfos> lodData;

	bound boundData{};

	std::vector<clusterbounddata> clusterBounds;

	buf::meshDag dag;

	meshlet::meshStreams meshlets;
};

class mesh
{
private:
	meshData* data = nullptr;

	int ID = 0;

public:
	mesh(int index);

	bool init(meshData* meshdata);
	void close();

	int getId() const;

	meshData* getData() const;

	void draw(const Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList>& cmdList);
};