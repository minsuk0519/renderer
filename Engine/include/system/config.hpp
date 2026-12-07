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
#define UIB_MAX_SIZE		251658240
#define VERTEXID_MAX_SIZE	402653184

#define DRAW_PASS_NUM	2

constexpr uint THREADS_NUM_CLUSTERS = 64;
constexpr uint MAX_OBJECTS = 256;
constexpr uint MAX_CLUSTERS = MAX_OBJECTS * 1024;
constexpr uint MAX_VERTICES = 16777216;

static_assert(MAX_CLUSTERS <= (1u << 18), "visID encoding allots 18 bits to clusterSlot");
static_assert(THREADS_NUM_CLUSTERS <= (1u << 6), "visID encoding allots 6 bits to localTri");

constexpr uint MAX_MESHES = 16;
constexpr uint MAX_MESHES_LOD = 128;
constexpr uint MAX_MESHES_CLUSTERS = 8096;

constexpr uint MAX_LODS = 8;

constexpr float DAG_DEFAULT_PIXEL_ERROR = 1.0f;
constexpr uint DAG_BVH_MAX_WIDTH = 8;
constexpr uint DAG_BVH_MAX_DEPTH = 8;
constexpr float DAG_BVH_PRUNE_SLACK = 0.99f;
constexpr uint MAX_DAG_BVH_NODES = MAX_MESHES * MAX_MESHES_CLUSTERS * 2;
static_assert(MAX_DAG_BVH_NODES <= 0x7FFFFFFFu, "work items reserve bit 31 as the retest flag");
constexpr uint DAG_BVH_HEADER_BYTES = MAX_MESHES * 2 * sizeof(uint);
static_assert(DAG_BVH_HEADER_BYTES == MAX_MESHES * 8, "dagBvh header holds one uint2 per mesh");
constexpr uint DAG_BVH_QUEUE_CAPACITY = 2048;
static_assert(DAG_BVH_QUEUE_CAPACITY * sizeof(uint) <= 16384, "DAG BVH queue must fit the groupshared budget");
constexpr uint DAG_WALK_SPILL_FRONTIER = 64;
constexpr uint DAG_DRAIN_GROUPS = 256;
constexpr uint DAG_WORK_LIST_CAPACITY = MAX_OBJECTS * DAG_BVH_QUEUE_CAPACITY;
static_assert(static_cast<unsigned long long>(MAX_OBJECTS) * DAG_BVH_QUEUE_CAPACITY <= 0xFFFFFFFFull, "work list capacity must fit uint");
constexpr float DAG_NODE_HZB_MARGIN = 1.001f;
constexpr float DAG_SPHERE_RELATIVE_TOLERANCE = 1.0001f;
constexpr float DAG_SPHERE_ABSOLUTE_TOLERANCE = 1e-5f;

constexpr uint MAX_CULL_INSTANCES = 16384;
static_assert(MAX_OBJECTS <= MAX_CULL_INSTANCES, "instance-cull capacity must cover the world object cap");
