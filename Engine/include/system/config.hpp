#pragma once

#include <string>
#include <system/defines.hpp>

#ifdef _DEBUG
#define CONFIG_CAPTURE_ENABLED 1
#define CONFIG_LOG_ENABLED 1
#endif

namespace config
{
	const std::string shaderBasePath = "data/shader/source";
}

#define BUFFER_MAX_SIZE		1073741824
constexpr uint BUFFER_ID_INVALID = 0xFFFFFFFFu;


#define UVB_MAX_SIZE		402653184
#define VERTEXID_MAX_SIZE	402653184

#define DRAW_PASS_NUM	2

constexpr uint THREADS_NUM_CLUSTERS = 64;
constexpr uint MAX_OBJECTS = 256;
constexpr uint MAX_CLUSTERS = MAX_OBJECTS * 1024;
constexpr uint MAX_VERTICES = 16777216;

static_assert(MAX_CLUSTERS <= (1u << 18), "visID encoding allots 18 bits to clusterSlot");
static_assert(THREADS_NUM_CLUSTERS <= (1u << 6), "visID encoding allots 6 bits to localTri");

#if ENGINE_USE_MS
constexpr uint MESH_MS_THREADS = 64;
constexpr uint MESH_MS_MAX_PRIMITIVES = 64;
constexpr uint MESH_MS_MAX_VERTICES = 3 * MESH_MS_MAX_PRIMITIVES;
constexpr uint MESH_MS_TASK_THREADS = 64;
constexpr uint MESH_DISPATCH_MAX_GROUPS_PER_DIMENSION = 65535; // D3D12 DispatchMesh limit per grid dimension
constexpr uint MESH_DISPATCH_MAX_GROUPS_TOTAL = 1u << 22; // D3D12 DispatchMesh limit on total thread groups

static_assert(MESH_MS_MAX_VERTICES == 192 && MESH_MS_MAX_PRIMITIVES == 64 && MESH_MS_THREADS == 64, "mesh shader output sizing must match the 64-triangle cluster layout");
static_assert(MESH_MS_MAX_VERTICES <= 256 && MESH_MS_MAX_PRIMITIVES <= 256 && MESH_MS_THREADS <= 128, "D3D12 mesh shader output and thread limits");
static_assert(MESH_MS_MAX_PRIMITIVES == THREADS_NUM_CLUSTERS, "one mesh shader primitive per cluster triangle slot");
static_assert(MESH_MS_THREADS >= MESH_MS_MAX_PRIMITIVES, "one mesh shader thread per primitive");
static_assert(MESH_MS_TASK_THREADS <= 128, "D3D12 amplification shader thread limit");
static_assert(MESH_MS_TASK_THREADS == MESH_MS_MAX_PRIMITIVES, "one amplification shader thread per cluster triangle");
static_assert(MESH_MS_MAX_PRIMITIVES <= 64, "the survivor triangle mask is 64 bits wide");
#endif // ENGINE_USE_MS

constexpr uint MAX_MESHES = 16;
constexpr uint MAX_MESHES_LOD = 128;
constexpr uint MAX_MESHES_CLUSTERS = 8096;

constexpr uint COPYING_GPU_BUFFER_SIZE = 262144 * 8;
constexpr uint MESHLET_HEADER_MAX_SIZE = MAX_OBJECTS * MAX_MESHES_CLUSTERS * 16;
constexpr uint MESHLET_VERTEX_TABLE_MAX_SIZE = 125829120;
constexpr uint MESHLET_TRIANGLE_MAX_SIZE = 62914560;

constexpr uint MAX_LODS = 8;

constexpr float DAG_DEFAULT_PIXEL_ERROR = 1.0f;
constexpr uint DAG_BVH_MAX_WIDTH = 8;
constexpr uint DAG_BVH_MAX_DEPTH = 8;
constexpr float DAG_BVH_PRUNE_SLACK = 0.99f;
constexpr uint MAX_DAG_BVH_NODES = MAX_MESHES * MAX_MESHES_CLUSTERS * 2;
constexpr uint DAG_BVH_HEADER_BYTES = MAX_MESHES * 2 * sizeof(uint);
static_assert(DAG_BVH_HEADER_BYTES == MAX_MESHES * 8, "dagBvh header holds one uint2 per mesh");
constexpr uint DAG_BVH_QUEUE_CAPACITY = 2048;
constexpr float DAG_NODE_HZB_MARGIN = 1.001f;
constexpr float DAG_SPHERE_RELATIVE_TOLERANCE = 1.0001f;
constexpr float DAG_SPHERE_ABSOLUTE_TOLERANCE = 1e-5f;

constexpr uint MAX_CULL_INSTANCES = 16384;
static_assert(MAX_OBJECTS <= MAX_CULL_INSTANCES, "instance-cull capacity must cover the world object cap");
