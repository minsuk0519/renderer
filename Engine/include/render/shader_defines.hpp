#pragma once

#include "system/defines.hpp"
#include "system/config.hpp"

#define GET_HLSL_LOC_SRV( x ) ( (x << 2) | 0)
#define GET_HLSL_LOC_SAMP( x ) ( (x << 2) | 1)
#define GET_HLSL_LOC_UAV( x ) ( (x << 2) | 2)
#define GET_HLSL_LOC_CBV( x ) ( (x << 2) | 3)



////////////////////global Buffer Begin
//u63 debug buffer
#if ENGINE_DEBUG_BUFFER
#define UAV_GLOBAL_DEBUG_BUFFER		GET_HLSL_LOC_UAV(63)
#endif // #if ENGINE_DEBUG_BUFFER

//t63 position
#define SRV_VERTEX_BUFFER			GET_HLSL_LOC_SRV(63)
//t62 index
#define SRV_INDEX_BUFFER			GET_HLSL_LOC_SRV(62)
//t61 mesh info
#define SRV_MESHINFO_BUFFER			GET_HLSL_LOC_SRV(61)
//t60 lod info
#define SRV_LOD_INFO_BUFFER			GET_HLSL_LOC_SRV(60)
//t59 cluster info
#define SRV_CLUSTER_INFO_BUFFER		GET_HLSL_LOC_SRV(59)
//t58 cluster bounds
#define SRV_CLUSTER_BOUNDS_BUFFER	GET_HLSL_LOC_SRV(58)
//t57 view info
#define SRV_VIEWINFO_BUFFER			GET_HLSL_LOC_SRV(57)
//t56 material
#define SRV_MATERIAL_BUFFER			GET_HLSL_LOC_SRV(56)
#define SRV_CLUSTER_LODSELECT_BUFFER	GET_HLSL_LOC_SRV(55)
#define SRV_DAG_BVH_BUFFER			GET_HLSL_LOC_SRV(54)

//b63 cmdBuf constants
#define CBV_CMDBUFCONSTS			GET_HLSL_LOC_CBV(63)
//b62 projection
#define CBV_PROJECTION				GET_HLSL_LOC_CBV(62)
//b61 object
#define CBV_OBJECT					GET_HLSL_LOC_CBV(61)
//b59 screen
#define CBV_SCREEN					GET_HLSL_LOC_CBV(59)
////////////////////global Buffer End

////////////////////gbuffer Buffer Begin
//t0 cluster args
#define SRV_GBUFFER_CLUSTERARGS		GET_HLSL_LOC_SRV(0)
//t1 visible triangles
#define SRV_GBUFFER_VISIBLE_TRIS		GET_HLSL_LOC_SRV(1)
//t2 cluster indirection
#define SRV_GBUFFER_INDIRECTION			GET_HLSL_LOC_SRV(2)

//b3 guiDebug
#define CBV_GUIDEBUG				GET_HLSL_LOC_CBV(3)
////////////////////gbuffer Buffer Begin

////////////////////light Buffer Begin
//t0 position
#define SRV_LIGHT_POSITION		GET_HLSL_LOC_SRV(0)
//t1 normal gbuffer
#define SRV_LIGHT_NORM			GET_HLSL_LOC_SRV(1)
//t2 visID buffer
#define SRV_LIGHT_VISID			GET_HLSL_LOC_SRV(2)
//t3 debug gbuffer
#define SRV_LIGHT_DEBUG			GET_HLSL_LOC_SRV(3)
//t4 view info
#define SRV_LIGHT_AO			GET_HLSL_LOC_SRV(4)
//t5 cluster args
#define SRV_LIGHT_CLUSTERARGS		GET_HLSL_LOC_SRV(5)
////////////////////light Buffer Begin

////////////////////SSAO Buffer Begin
//t2 scene depth (HZB mip 0)
#define SRV_SSAO_DEPTH			GET_HLSL_LOC_SRV(2)
//u0 ssao output
#define UAV_SSAO			GET_HLSL_LOC_UAV(0)
//u1 ssao blur output
#define UAV_SSAOBLUR		GET_HLSL_LOC_UAV(1)
//b1 ssao constants
#define CBV_AOCONST			GET_HLSL_LOC_CBV(1)
////////////////////SSAO Buffer Ends

////////////////////Terrain Buffer Begin
//u0 vertex output
#define UAV_TERRAIN_VERT	GET_HLSL_LOC_UAV(0)
//u1 normal output
#define UAV_TERRAIN_NORM	GET_HLSL_LOC_UAV(1)
//u2 normal output
#define UAV_TERRAIN_INDEX	GET_HLSL_LOC_UAV(2)
//t0 position
#define SRV_TERRAIN_NOISE	GET_HLSL_LOC_SRV(0)
//b0 terrain constants
#define CBV_TERRAINCONST	GET_HLSL_LOC_CBV(0)
////////////////////Terrain Buffer Ends


////////////////////Noise Buffer Begin
//u0 noise output
#define UAV_NOISE			GET_HLSL_LOC_UAV(0)
//b0 noise constants
#define CBV_NOISECONST		GET_HLSL_LOC_CBV(0)
////////////////////Noise Buffer Ends

////////////////////Unified Buffer Begin
//u0 uvb buffer output
#define UAV_UNIFIED_VERTEX_BUFFER	GET_HLSL_LOC_UAV(0)
//u1 uib buffer output
#define UAV_UNIFIED_INDEX_BUFFER	GET_HLSL_LOC_UAV(1)
//b0 noise constants
#define CBV_UNIFIEDCONSTS			GET_HLSL_LOC_CBV(0)
////////////////////Unified Buffer Ends

////////////////////cmdBuf Buffer Begin
//u0 uvb buffer output
#define UAV_CMD_BUFFER				GET_HLSL_LOC_UAV(0)
//u1 vertexID buffer output
#define UAV_CMD_VERTEXID_BUFFER		GET_HLSL_LOC_UAV(1)
//t3 vertex ID Offsets buffer input
#define SRV_VERTEX_ID_OFFSET		GET_HLSL_LOC_SRV(3)
//b0 cmdBuf constants
//#define CBV_CMDBUFCONSTS			GET_HLSL_LOC_CBV(0)
////////////////////cmdBuf Buffer Ends

////////////////////culling Buffer Begin
//u0 cmd buffer buffer output
#define UAV_CULLING_CMD_BUFFER				GET_HLSL_LOC_UAV(0)
//u1 cluster args buffer output
#define UAV_CLUSTERARGS_BUFFER				GET_HLSL_LOC_UAV(1)
//u3 cluster size buffer output
#define UAV_CLUSTERSIZE_BUFFER				GET_HLSL_LOC_UAV(3)
//u5 visible triangle buffer output
#define UAV_VISIBLE_TRI_BUFFER				GET_HLSL_LOC_UAV(5)
//u8 cluster indirection buffer output
#define UAV_CLUSTER_INDIRECTION				GET_HLSL_LOC_UAV(8)
//t1 hzb (previous frame depth pyramid)
#define SRV_CULLING_HZB						GET_HLSL_LOC_SRV(1)
//b0 hzb cull constants
#define CBV_CULLING_HZBCONST				GET_HLSL_LOC_CBV(0)
//u7 debug stats buffer output
#define UAV_CULLING_DEBUG_STATS				GET_HLSL_LOC_UAV(7)
//b1 cluster-cull debug toggle
#define CBV_CULLING_DEBUG					GET_HLSL_LOC_CBV(1)
#define CBV_CULLING_DAGLOD					GET_HLSL_LOC_CBV(4)
#define CBV_CULLING_TRAVERSE				GET_HLSL_LOC_CBV(5)
#define CBV_CULLING_QUEUEFILL				GET_HLSL_LOC_CBV(7)
//u11 traversal header, instance table, node/cluster queues and deferred node list
#define UAV_TRAVERSAL_BUFFER				GET_HLSL_LOC_UAV(11)
#if ENGINE_DEBUG_CULLTEST
#define CBV_CULLING_TEST					GET_HLSL_LOC_CBV(6)
#endif // #if ENGINE_DEBUG_CULLTEST
//b2 triangle-cull debug toggle
#define CBV_RASTER_DEBUG					GET_HLSL_LOC_CBV(2)
//t2 GPU instance list (traverseSeed)
#define SRV_INSTANCE_LIST_BUFFER			GET_HLSL_LOC_SRV(2)
////////////////////culling Buffer Ends

////////////////////instance culling Buffer Begin
//u9 instance list output
#define UAV_INSTCULL_LIST					GET_HLSL_LOC_UAV(9)
//u10 SGH cull state: candidate counts, pass-1 and pass-2 candidate slots, pass-2 groups
#define UAV_SGHCULL_STATE					GET_HLSL_LOC_UAV(10)
//t3 CPU-written SGH frame lists: visible groups, visible leaf slots, packedID per slot
#define SRV_SGHCULL_FRAME					GET_HLSL_LOC_SRV(3)
//t4 SGH static data: instance boxes, group boxes, group slot table
#define SRV_SGHCULL_STATIC					GET_HLSL_LOC_SRV(4)
//b3 SGH cull constants (isPost, leafCount, visibleGroupCount, groupTotal, slotTotal)
#define CBV_SGHCULL_CONSTS					GET_HLSL_LOC_CBV(3)
////////////////////instance culling Buffer Ends

namespace instlist
{
	constexpr uint HEADER_BYTES = 64;
	constexpr uint OFF_PASS1_COUNT = 0;
	constexpr uint OFF_PASS2_COUNT = 4;
	constexpr uint ENTRY_BYTES = 4;
	constexpr uint INSTLIST_BYTES = HEADER_BYTES + 2 * MAX_CULL_INSTANCES * ENTRY_BYTES;

	constexpr uint LIST_BYTES = MAX_CULL_INSTANCES * ENTRY_BYTES;

	constexpr uint FRAME_GROUPS_OFFSET = 0;
	constexpr uint FRAME_LEAVES_OFFSET = LIST_BYTES;
	constexpr uint FRAME_PACKED_OFFSET = 2 * LIST_BYTES;
	constexpr uint FRAME_BYTES = 3 * LIST_BYTES;

	constexpr uint BOX_BYTES = 24;
	constexpr uint STATIC_INSTANCE_BOXES_OFFSET = 0;
	constexpr uint STATIC_GROUP_BOXES_OFFSET = MAX_CULL_INSTANCES * BOX_BYTES;
	constexpr uint STATIC_GROUP_SLOT_OFFSET = 2 * MAX_CULL_INSTANCES * BOX_BYTES;
	constexpr uint STATIC_BYTES = STATIC_GROUP_SLOT_OFFSET + (MAX_CULL_INSTANCES + 1) * ENTRY_BYTES;

	constexpr uint STATE_HEADER_BYTES = 64;
	constexpr uint STATE_PASS1_CANDIDATE_COUNT = 0;
	constexpr uint STATE_PASS2_CANDIDATE_COUNT = 4;
	constexpr uint STATE_PASS2_GROUP_COUNT = 8;
	constexpr uint STATE_PASS1_CANDIDATES = STATE_HEADER_BYTES;
	constexpr uint STATE_PASS2_CANDIDATES = STATE_HEADER_BYTES + LIST_BYTES;
	constexpr uint STATE_PASS2_GROUPS = STATE_HEADER_BYTES + 2 * LIST_BYTES;
	constexpr uint STATE_BYTES = STATE_HEADER_BYTES + 3 * LIST_BYTES;

	constexpr uint GROUP_CULL_THREADS = 32;
	constexpr uint INST_CULL_THREADS = 64;
	constexpr uint CULL_CONSTS_DWORDS = 5;
}

namespace cullslots
{
	constexpr uint CLUSTER_SIZE_DRAW_ARGS_SLOT = 5;
	constexpr uint CLUSTER_SIZE_SURVIVOR_SLOT = 9;
	constexpr uint CLUSTER_SIZE_VISIBLE_RESERVED_SLOT = 10;
	constexpr uint CLUSTER_SIZE_DRAW_COUNT_SLOT = 16;
	constexpr uint CLUSTER_SIZE_RASTER_ARGS_YZ_SLOT = 17;
	constexpr uint CLUSTER_SIZE_SLOT_COUNT = 28;

	constexpr uint STAT_CLUSTER_CANDIDATE_SLOT = 0;
	constexpr uint STAT_FRUSTUM_CULLED_SLOT = 1;
	constexpr uint STAT_HZB_OCCLUDED_SLOT = 2;
	constexpr uint STAT_SURVIVOR_SLOT = 3;
	constexpr uint STAT_TRI_CANDIDATE_SLOT = 4;
	constexpr uint STAT_TRI_SURVIVOR_SLOT = 5;
	constexpr uint STAT_VISIBLE_DROPPED_SLOT = 6;
	constexpr uint STAT_PASS_SLOT_COUNT = 8;
	constexpr uint STAT_PASS1_SNAPSHOT_BASE_SLOT = 8;
	constexpr uint DEBUG_STATS_SLOT_COUNT = 64;
}
static_assert(cullslots::CLUSTER_SIZE_DRAW_ARGS_SLOT + 3 < cullslots::CLUSTER_SIZE_SLOT_COUNT, "draw args must fit localClusterSizeBuffer");
static_assert(cullslots::CLUSTER_SIZE_SURVIVOR_SLOT < cullslots::CLUSTER_SIZE_SLOT_COUNT, "survivor slot must fit localClusterSizeBuffer");
static_assert(cullslots::CLUSTER_SIZE_VISIBLE_RESERVED_SLOT < cullslots::CLUSTER_SIZE_SLOT_COUNT, "visible-reserved slot must fit localClusterSizeBuffer");
static_assert(cullslots::CLUSTER_SIZE_DRAW_COUNT_SLOT < cullslots::CLUSTER_SIZE_SLOT_COUNT, "draw count slot must fit localClusterSizeBuffer");
static_assert(cullslots::CLUSTER_SIZE_RASTER_ARGS_YZ_SLOT + 1 < cullslots::CLUSTER_SIZE_SLOT_COUNT, "raster args must fit localClusterSizeBuffer");
static_assert(cullslots::STAT_VISIBLE_DROPPED_SLOT < cullslots::STAT_PASS_SLOT_COUNT, "per-pass stats are snapshotted");
static_assert(cullslots::STAT_PASS1_SNAPSHOT_BASE_SLOT + cullslots::STAT_PASS_SLOT_COUNT <= cullslots::DEBUG_STATS_SLOT_COUNT, "stat snapshot must fit debugStatsBuffer");

namespace dagstats
{
	constexpr uint P1_NODES_TESTED = 16;
	constexpr uint P1_CLUSTERS_EMITTED = 17;
	constexpr uint P1_BVH_INSTANCES = 18;
	constexpr uint P2_NODES_TESTED = 19;
	constexpr uint P2_CLUSTERS_EMITTED = 20;
	constexpr uint P2_BVH_INSTANCES = 21;
	constexpr uint P1_NODES_HZB_DEFERRED = 22;
	constexpr uint P1_DEFER_LIST_FULL = 23;
	constexpr uint P2_NODES_HZB_CULLED = 24;
	constexpr uint P2_NODES_REVIVED = 25;
	constexpr uint GUARD_REJECTED = 26;
	constexpr uint P1_SEED_NODES = 27;
	constexpr uint P2_SEED_NODES = 28;
	constexpr uint P1_NODE_QUEUE_DROPPED = 29;
	constexpr uint P2_NODE_QUEUE_DROPPED = 30;
	constexpr uint P1_CLUSTER_QUEUE_DROPPED = 31;
	constexpr uint P2_CLUSTER_QUEUE_DROPPED = 32;
	constexpr uint P1_ITERATIONS = 33;
	constexpr uint P2_ITERATIONS = 34;
	constexpr uint P1_ITEMS = 35;
	constexpr uint P2_ITEMS = 36;
	constexpr uint P1_EMPTY_POLLS = 37;
	constexpr uint P2_EMPTY_POLLS = 38;
	constexpr uint P1_GROUPS_WITH_WORK = 39;
	constexpr uint P2_GROUPS_WITH_WORK = 40;
	constexpr uint P1_ITERATION_CAP_HIT = 41;
	constexpr uint P2_ITERATION_CAP_HIT = 42;
	constexpr uint LAST_SLOT = P2_ITERATION_CAP_HIT;
}
static_assert(dagstats::LAST_SLOT < cullslots::DEBUG_STATS_SLOT_COUNT, "dag stat slots must fit debugStatsBuffer");
static_assert(dagstats::P1_NODES_TESTED > cullslots::STAT_PASS1_SNAPSHOT_BASE_SLOT + cullslots::STAT_PASS_SLOT_COUNT - 1, "dag stat slots must not overlap the per-pass stat slots");

namespace traversal
{
	constexpr uint NOT_READY = 0xFFFFFFFFu;
	constexpr uint INSTANCE_BITS = 8;
	constexpr uint NODE_INDEX_BITS = 18;
	constexpr uint NODE_INSTANCE_SHIFT = NODE_INDEX_BITS;
	constexpr uint NODE_RETEST_BIT = 1u << (NODE_INSTANCE_SHIFT + INSTANCE_BITS);
	constexpr uint CLUSTER_INDEX_BITS = 21;
	constexpr uint CLUSTER_INSTANCE_SHIFT = CLUSTER_INDEX_BITS;

	constexpr uint NODE_QUEUE_CAPACITY = MAX_OBJECTS * DAG_BVH_QUEUE_CAPACITY;
	constexpr uint DEFERRED_CAPACITY = NODE_QUEUE_CAPACITY;
	constexpr uint CLUSTER_QUEUE_CAPACITY = MAX_CLUSTERS;
	constexpr uint RASTER_MAX_GROUPS = 65535;

	constexpr uint MAX_SEED_DEPTH = 2;
	constexpr uint SEED_GROUPS = 8;
	constexpr uint MAX_GROUPS = 8192;
	constexpr uint MAX_BATCH = 1024;
	constexpr uint DEBUG_ITERATION_CAP = 1u << 20;
	constexpr uint DEFAULT_SEED_DEPTH = 1;
	constexpr uint DEFAULT_GROUPS = 512;
	constexpr uint DEFAULT_NODE_BATCH = 32;
	constexpr uint DEFAULT_CLUSTER_BATCH = 32;
	constexpr uint THREADS = 64;
	constexpr uint FILL_THREADS = 64;
	constexpr uint TRAVERSE_CONSTS_DWORDS = 8;
	constexpr uint QUEUE_FILL_CONSTS_DWORDS = 4;

	constexpr uint HDR_NODE_WRITE = 0;
	constexpr uint HDR_NODE_READ = 4;
	constexpr uint HDR_NODE_PENDING = 8;
	constexpr uint HDR_DEFERRED_COUNT = 12;
	constexpr uint HDR_P1_CLUSTER_WRITE = 16;
	constexpr uint HDR_P1_CLUSTER_READ = 20;
	constexpr uint HDR_P2_CLUSTER_WRITE = 24;
	constexpr uint HDR_P2_CLUSTER_READ = 28;
	constexpr uint HEADER_BYTES = 64;
	constexpr uint HEADER_DWORDS = HEADER_BYTES / sizeof(uint);

	constexpr uint INSTANCE_TABLE_OFFSET = HEADER_BYTES;
	constexpr uint GROUP_WORK_OFFSET = INSTANCE_TABLE_OFFSET + MAX_OBJECTS * sizeof(uint);
	constexpr uint NODE_QUEUE_OFFSET = GROUP_WORK_OFFSET + MAX_GROUPS * sizeof(uint);
	constexpr uint P1_CLUSTER_QUEUE_OFFSET = NODE_QUEUE_OFFSET + NODE_QUEUE_CAPACITY * sizeof(uint);
	constexpr uint P2_CLUSTER_QUEUE_OFFSET = P1_CLUSTER_QUEUE_OFFSET + CLUSTER_QUEUE_CAPACITY * sizeof(uint);
	constexpr uint DEFERRED_OFFSET = P2_CLUSTER_QUEUE_OFFSET + CLUSTER_QUEUE_CAPACITY * sizeof(uint);
	constexpr uint BYTES = DEFERRED_OFFSET + DEFERRED_CAPACITY * sizeof(uint);

	constexpr uint FRAME_FILL_DWORDS = NODE_QUEUE_CAPACITY + 2 * CLUSTER_QUEUE_CAPACITY;
	constexpr uint PASS2_FILL_DWORDS = NODE_QUEUE_CAPACITY;
	constexpr uint FILL_GROUPS = (FRAME_FILL_DWORDS + FILL_THREADS - 1) / FILL_THREADS;
}
static_assert(MAX_DAG_BVH_NODES <= (1u << traversal::NODE_INDEX_BITS), "node index must fit its queue entry field");
static_assert(MAX_OBJECTS <= (1u << traversal::INSTANCE_BITS), "instance id must fit its queue entry field");
static_assert(static_cast<unsigned long long>(MAX_OBJECTS) * MAX_MESHES_CLUSTERS <= (1ull << traversal::CLUSTER_INDEX_BITS), "cluster index must fit its queue entry field");
static_assert(traversal::NODE_INSTANCE_SHIFT + traversal::INSTANCE_BITS + 1 <= 31, "no node entry may equal NOT_READY");
static_assert(traversal::CLUSTER_INSTANCE_SHIFT + traversal::INSTANCE_BITS <= 31, "no cluster entry may equal NOT_READY");
static_assert(2 * traversal::RASTER_MAX_GROUPS <= MAX_CLUSTERS, "both passes must fit the visible cluster output");
static_assert(traversal::MAX_GROUPS <= 65535, "traversal groups must fit one dispatch dimension");
static_assert(traversal::FILL_GROUPS <= 65535, "queue fill groups must fit one dispatch dimension");
static_assert(traversal::MAX_GROUPS <= traversal::FRAME_FILL_DWORDS && traversal::MAX_GROUPS <= traversal::PASS2_FILL_DWORDS, "one fill dispatch also zeroes the group flags");
static_assert(traversal::MAX_SEED_DEPTH == 2, "seed expansion is written for depth <= 2");
static_assert(traversal::DEFAULT_SEED_DEPTH <= traversal::MAX_SEED_DEPTH, "default seed depth must be in range");
static_assert(traversal::DEFAULT_GROUPS >= 1 && traversal::DEFAULT_GROUPS <= traversal::MAX_GROUPS, "default group count must be in range");
static_assert(traversal::DEFAULT_NODE_BATCH >= 1 && traversal::DEFAULT_NODE_BATCH <= traversal::MAX_BATCH, "default node batch must be in range");
static_assert(traversal::DEFAULT_CLUSTER_BATCH >= 1 && traversal::DEFAULT_CLUSTER_BATCH <= traversal::MAX_BATCH, "default cluster batch must be in range");
static_assert(traversal::HDR_P2_CLUSTER_READ < traversal::HEADER_BYTES, "traversal header slots must fit the header");
static_assert(static_cast<unsigned long long>(traversal::BYTES) <= static_cast<unsigned long long>(BUFFER_MAX_SIZE), "traversalBuffer must fit a single buffer");

#if ENGINE_DEBUG_CULLTEST
namespace culltestcapture
{
	constexpr uint MAIN_COUNT_OFFSET = 0;
	constexpr uint POST_COUNT_OFFSET = 4;
	constexpr uint ENTRY_BYTES = 12;
	constexpr uint MAIN_ENTRIES_OFFSET = 64;
	constexpr uint POST_ENTRIES_OFFSET = 64 + MAX_CLUSTERS * ENTRY_BYTES;
	constexpr uint BYTES = POST_ENTRIES_OFFSET + MAX_CLUSTERS * ENTRY_BYTES;
	constexpr uint FLAG_SURVIVED = 1u;
	constexpr uint FLAG_HZB_OCCLUDED = 2u;
	constexpr uint FLAG_FRUSTUM_CULLED = 4u;
	constexpr uint SHADER_FLAG_FORCE_FLAT_DAG = 1u;
	constexpr uint SHADER_FLAG_NO_DAG_FRUSTUM = 2u;
	constexpr uint SHADER_FLAG_CAPTURE = 4u;
	constexpr uint SHADER_FLAG_FORCE_NODE_DEFER = 32u;
	constexpr uint SHADER_FLAG_FORCE_NODE_DEFER_ODD = 64u;
}
static_assert(static_cast<size_t>(culltestcapture::BYTES) <= static_cast<size_t>(65536u) * 1024u * sizeof(uint), "cull-test capture must fit outDebugBuffer");
#endif // #if ENGINE_DEBUG_CULLTEST

////////////////////visBuffer Buffer Begin
//t0 visID gbuffer
#define SRV_VISBUFFER_VISID         GET_HLSL_LOC_SRV(0)
//t1 scene depth (HZB mip 0)
#define SRV_VISBUFFER_DEPTH         GET_HLSL_LOC_SRV(1)
//t2 cluster args (vertexIDBuffer)
#define SRV_VISBUFFER_CLUSTERARGS   GET_HLSL_LOC_SRV(2)
//t3 per-cluster visible triangle table
#define SRV_VISBUFFER_VISIBLE_TRIS  GET_HLSL_LOC_SRV(3)
//t4 cluster indirection
#define SRV_VISBUFFER_INDIRECTION   GET_HLSL_LOC_SRV(4)
//u0 material visbuffer counts
#define UAV_VISBUFFER_MATCOUNTS		GET_HLSL_LOC_UAV(0)
//u1 per-material memory offset
#define UAV_VISBUFFER_MEMOFFSET     GET_HLSL_LOC_UAV(1)
//u2 material pixel allocation args/cursor
#define UAV_VISBUFFER_ARGS          GET_HLSL_LOC_UAV(2)
//u3 per-material full-block / straggler write cursors
#define UAV_VISBUFFER_BLOCKCURSOR   GET_HLSL_LOC_UAV(3)
//u4 per-pixel material info records
#define UAV_VISBUFFER_PIXELINFO     GET_HLSL_LOC_UAV(4)
//u5 per-material gbuffer indirect-dispatch args
#define UAV_VISBUFFER_GBUFFERARGS   GET_HLSL_LOC_UAV(5)
//u6 deferred gbuffer world position output
#define UAV_VISBUFFER_POSITION      GET_HLSL_LOC_UAV(6)
//u7 deferred gbuffer oct-encoded normal output
#define UAV_VISBUFFER_NORMAL        GET_HLSL_LOC_UAV(7)
//b0 per-command material id root constant (set by ExecuteIndirect, never by sendData)
#define CBV_VISBUFFER_MATERIALID    GET_HLSL_LOC_CBV(0)
#if ENGINE_USE_MS
#define UAV_VISBUFFER_MESH_STATS    GET_HLSL_LOC_UAV(8)
#define CBV_VISBUFFER_RESOLVE       GET_HLSL_LOC_CBV(1)
#endif // ENGINE_USE_MS
////////////////////visBuffer Buffer Ends

////////////////////utils Buffer Begin
//u0 util src buffer output
#define UAV_UTILS_DST_BUFFER			GET_HLSL_LOC_UAV(0)
//t0 util dst buffer input
#define SRV_UTILS_SRC_BUFFER			GET_HLSL_LOC_SRV(0)
//b0 cmdBuf constants
#define CBV_UTILSCONSTS					GET_HLSL_LOC_CBV(0)
////////////////////utils Buffer Ends

////////////////////HZB Buffer Begin
//t0 src mip
#define SRV_HZB_SRC			GET_HLSL_LOC_SRV(0)
//u0 dst mip
#define UAV_HZB_DST			GET_HLSL_LOC_UAV(0)
//b0 hzb constants
#define CBV_HZBCONST		GET_HLSL_LOC_CBV(0)
////////////////////HZB Buffer Ends

#if ENGINE_DEBUG_MESH
////////////////////meshviewer Buffer Begin
//b0 meshviewer constants
#define CBV_DEBUG_MESHVIEW_ID			GET_HLSL_LOC_CBV(0)
////////////////////meshviewer Buffer Ends
#endif // #if ENGINE_DEBUG_MESH

////////////////////TexPreview Begin
//u0 preview output
#define UAV_TEXPREVIEW          GET_HLSL_LOC_UAV(0)
//t0 source texture
#define SRV_TEXPREVIEW_SRC      GET_HLSL_LOC_SRV(0)
//b0 preview constants
#define CBV_TEXPREVIEW          GET_HLSL_LOC_CBV(0)
////////////////////TexPreview Ends

#define FEATURE_AO (1 << 0)

namespace render
{
	enum PSO_INDEX
	{
		PSO_PBR,
		PSO_GBUFFER,
		PSO_WIREFRAME,
		PSO_SSAO,
		PSO_SSAOBLURX,
		PSO_SSAOBLURY,
		PSO_GENTERRAIN,
		PSO_GENNOISE,
		PSO_GENUNIFIED,
		PSO_GENCMDBUF,
		PSO_GBUFFERINDIRECT,
		PSO_AABBDEBUGDRAW,
		PSO_GENTERRAININDEX,
		PSO_FILLCULLQUEUES,
		PSO_TRAVERSE,
		PSO_INITCLUSTER,
		PSO_GENHZB,
		PSO_RASTERIZER,
		PSO_TRAVERSEPOST,
		PSO_PREPPOSTARGS,
		PSO_TRAVERSESEEDPOST,
		PSO_VISBUFFERINITMATERIALCOUNT,
		PSO_VISBUFFERMATERIALCOUNT,
		PSO_VISBUFFERMATERIALOFFSET,
		PSO_VISBUFFERPIXELINFO,
		PSO_VISBUFFERGBUFFERARGS,
		PSO_VISBUFFERGBUFFER,
		PSO_VISBUFFER,
		PSO_TEXPREVIEWFLOAT,
		PSO_TEXPREVIEWUINT,
		PSO_INSTCULL,
		PSO_WRITERASTERARGS,
		PSO_GROUPCULL,
		PSO_TRAVERSESEED,
		PSO_VISBUFFERMESH,
		PSO_END,
	};
}

namespace consts
{
	constexpr uint CONST_OBJ_SIZE = sizeof(float) * (4 * 4 + 3 + 1 + 1);
	constexpr uint CONST_OBJ_SIZE_ALLIGNMENT = 96;
	constexpr uint CONST_PROJ_SIZE = sizeof(float) * (4 * 4 + 4 + 4 * 4);
}

//define flags
#define MESH_INFO_FLAGS_TERRAIN		(1U << 0)
#define MESH_INFO_FLAGS_NONORM		(1U << 1)