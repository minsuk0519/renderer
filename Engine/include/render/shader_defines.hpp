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
//u2 cluster offset buffer output
#define UAV_CLUSTEROFFSET_BUFFER			GET_HLSL_LOC_UAV(2)
//u3 cluster size buffer output
#define UAV_CLUSTERSIZE_BUFFER				GET_HLSL_LOC_UAV(3)
//t0 cluster args buffer input
#define SRV_CLUSTER_ARGS_BUFFER				GET_HLSL_LOC_SRV(0)
//u5 visible triangle buffer output
#define UAV_VISIBLE_TRI_BUFFER				GET_HLSL_LOC_UAV(5)
//u8 cluster indirection buffer output
#define UAV_CLUSTER_INDIRECTION				GET_HLSL_LOC_UAV(8)
//t1 hzb (previous frame depth pyramid)
#define SRV_CULLING_HZB						GET_HLSL_LOC_SRV(1)
//b0 hzb cull constants
#define CBV_CULLING_HZBCONST				GET_HLSL_LOC_CBV(0)
//u6 occluded cluster list output
#define UAV_OCCLUDED_CLUSTERS				GET_HLSL_LOC_UAV(6)
//u7 debug stats buffer output
#define UAV_CULLING_DEBUG_STATS				GET_HLSL_LOC_UAV(7)
//b1 cluster-cull debug toggle
#define CBV_CULLING_DEBUG					GET_HLSL_LOC_CBV(1)
#define CBV_CULLING_DAGLOD					GET_HLSL_LOC_CBV(4)
#define CBV_CULLING_BUDGET					GET_HLSL_LOC_CBV(5)
//u11 DAG walk state: work lists, per-object walk state and leaf slab
#define UAV_DAGWALK_BUFFER					GET_HLSL_LOC_UAV(11)
#if ENGINE_DEBUG_CULLTEST
#define CBV_CULLING_TEST					GET_HLSL_LOC_CBV(6)
#endif // #if ENGINE_DEBUG_CULLTEST
//b2 triangle-cull debug toggle
#define CBV_RASTER_DEBUG					GET_HLSL_LOC_CBV(2)
//t2 GPU instance list (uploadLocalObj / uploadPostObj)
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
	constexpr uint CLUSTER_SIZE_MAIN_CANDIDATE_SLOT = 0;
	constexpr uint CLUSTER_SIZE_MAIN_DISPATCH_ARGS_SLOT = 1;
	constexpr uint CLUSTER_SIZE_HZB_OCCLUDED_SLOT = 4;
	constexpr uint CLUSTER_SIZE_DRAW_ARGS_SLOT = 5;
	constexpr uint CLUSTER_SIZE_SURVIVOR_SLOT = 9;
	constexpr uint CLUSTER_SIZE_POST_CANDIDATE_SLOT = 12;
	constexpr uint CLUSTER_SIZE_POST_DISPATCH_ARGS_SLOT = 13;
	constexpr uint CLUSTER_SIZE_DRAW_COUNT_SLOT = 16;
	constexpr uint CLUSTER_SIZE_RASTER_ARGS_YZ_SLOT = 17;

	constexpr uint STAT_CLUSTER_CANDIDATE_SLOT = 0;
	constexpr uint STAT_FRUSTUM_CULLED_SLOT = 1;
	constexpr uint STAT_HZB_OCCLUDED_SLOT = 2;
	constexpr uint STAT_SURVIVOR_SLOT = 3;
	constexpr uint STAT_TRI_CANDIDATE_SLOT = 4;
	constexpr uint STAT_TRI_SURVIVOR_SLOT = 5;
	constexpr uint STAT_WALK_SKIPPED_SLOT = 6;
	constexpr uint STAT_FALLBACK_SLOT = 7;
	constexpr uint STAT_PASS_SLOT_COUNT = 8;
	constexpr uint STAT_PASS1_SNAPSHOT_BASE_SLOT = 8;
	constexpr uint STAT_OVERFLOW_SLOT = 16;
	constexpr uint STAT_DROPPED_SLOT = 17;
	constexpr uint STAT_RESERVE_NO_CAPACITY_SLOT = 18;
	constexpr uint STAT_RESERVE_RETRY_EXHAUSTED_SLOT = 19;
	constexpr uint STAT_DROPPED_AFTER_RETRY_SLOT = 20;
}

namespace candidatebudget
{
	constexpr uint USED_SLOT = 20;
	constexpr uint LIMIT_SLOT = 21;
	constexpr uint OVER_BUDGET_SLOT = 22;
	constexpr uint DROPPED_SLOT = 23;
	constexpr uint PASS1_LIMIT_SLOT = 24;
	constexpr uint FALLBACK_STAT_SLOT = cullslots::STAT_FALLBACK_SLOT;
	constexpr uint OVERFLOW_STAT_SLOT = cullslots::STAT_OVERFLOW_SLOT;
	constexpr uint DROPPED_STAT_SLOT = cullslots::STAT_DROPPED_SLOT;
	constexpr uint RESERVE_NO_CAPACITY_STAT_SLOT = cullslots::STAT_RESERVE_NO_CAPACITY_SLOT;
	constexpr uint RESERVE_RETRY_EXHAUSTED_STAT_SLOT = cullslots::STAT_RESERVE_RETRY_EXHAUSTED_SLOT;
	constexpr uint DROPPED_AFTER_RETRY_STAT_SLOT = cullslots::STAT_DROPPED_AFTER_RETRY_SLOT;
	constexpr uint RESERVE_MAX_ATTEMPTS = 1024;
	constexpr uint CONSTS_DWORDS = 4;
	constexpr uint CLUSTER_SIZE_SLOTS = 28;
	constexpr uint DEBUG_STATS_SLOTS = 64;
}
static_assert(candidatebudget::DROPPED_AFTER_RETRY_STAT_SLOT < candidatebudget::DEBUG_STATS_SLOTS, "stat slots must fit debugStatsBuffer");

namespace dagstats
{
	constexpr uint QUEUE_OVERFLOW = 21;
	constexpr uint LEAF_SLAB_OVERFLOW = 22;
	constexpr uint P1_NODES_TESTED = 23;
	constexpr uint P1_CLUSTERS_EMITTED = 24;
	constexpr uint P1_BVH_INSTANCES = 25;
	constexpr uint P1_WALK_MAX_NODES = 26;
	constexpr uint P2_NODES_TESTED = 27;
	constexpr uint P2_CLUSTERS_EMITTED = 28;
	constexpr uint P2_BVH_INSTANCES = 29;
	constexpr uint P2_WALK_MAX_NODES = 30;
	constexpr uint P1_SPILL_INSTANCES = 31;
	constexpr uint P1_SPILL_ITEMS = 32;
	constexpr uint P1_DRAIN_MAX_NODES = 33;
	constexpr uint P1_DRAIN_NODES = 34;
	constexpr uint P2_SPILL_INSTANCES = 35;
	constexpr uint P2_SPILL_ITEMS = 36;
	constexpr uint P2_DRAIN_MAX_NODES = 37;
	constexpr uint P2_DRAIN_NODES = 38;
	constexpr uint P1_NODES_HZB_DEFERRED = 39;
	constexpr uint P1_DEFER_LIST_FULL = 40;
	constexpr uint P2_NODES_HZB_CULLED = 41;
	constexpr uint P2_NODES_REVIVED = 42;
	constexpr uint P2_DEFERRED_DISCARDED = 43;
	constexpr uint CONTINUATION_INSTANCES = 44;
	constexpr uint FALLBACK_ON_TOP = 45;
	constexpr uint PASS1_RESERVE_LIMITED = 46;
	constexpr uint PASS2_RESERVED_CLUSTERS = 47;
	constexpr uint GUARD_REJECTED = 48;
	constexpr uint LAST_SLOT = GUARD_REJECTED;
}
static_assert(dagstats::LAST_SLOT < candidatebudget::DEBUG_STATS_SLOTS, "dag stat slots must fit debugStatsBuffer");
static_assert(dagstats::QUEUE_OVERFLOW > cullslots::STAT_DROPPED_AFTER_RETRY_SLOT, "dag stat slots must not overlap the budget stat slots");

namespace dagwalk
{
	constexpr uint HEADER_BYTES = 64;
	constexpr uint HEADER_LIST1_COUNT = 0;
	constexpr uint HEADER_LIST1_CURSOR = 4;
	constexpr uint HEADER_LIST2_COUNT = 8;
	constexpr uint HEADER_LIST2_CURSOR = 12;
	constexpr uint HEADER_CONTINUATION_COUNT = 16;
	constexpr uint HEADER_DWORDS = HEADER_BYTES / sizeof(uint);

	constexpr uint STATE_OFFSET = HEADER_BYTES;
	constexpr uint STATE_STRIDE = 16;
	constexpr uint STATE_PACKED_ENTRY = 0;
	constexpr uint STATE_FLAGS = 4;
	constexpr uint STATE_LEAF_COUNT = 8;
	constexpr uint STATE_REQUESTED = 12;

	constexpr uint LEAF_SLAB_OFFSET = STATE_OFFSET + MAX_OBJECTS * STATE_STRIDE;
	constexpr uint LEAF_SLAB_BYTES = MAX_OBJECTS * DAG_BVH_QUEUE_CAPACITY * sizeof(uint);

	constexpr uint WORK_ENTRY_BYTES = 8;
	constexpr uint WORK_LIST_BYTES = DAG_WORK_LIST_CAPACITY * WORK_ENTRY_BYTES;
	constexpr uint LIST1_OFFSET = LEAF_SLAB_OFFSET + LEAF_SLAB_BYTES;
	constexpr uint LIST2_OFFSET = LIST1_OFFSET + WORK_LIST_BYTES;
	constexpr uint CONTINUATION_OFFSET = LIST2_OFFSET + WORK_LIST_BYTES;
	constexpr uint BYTES = CONTINUATION_OFFSET + MAX_OBJECTS * sizeof(uint);

	constexpr uint FLAG_DEFERRED = 1u;
	constexpr uint FLAG_SETTLED = 2u;
	constexpr uint RETEST_BIT = 0x80000000u;
}
static_assert(static_cast<unsigned long long>(dagwalk::BYTES) <= static_cast<unsigned long long>(BUFFER_MAX_SIZE), "dagWalkBuffer must fit a single buffer");
static_assert(dagwalk::HEADER_CONTINUATION_COUNT < dagwalk::HEADER_BYTES, "dagwalk header slots must fit the header");
static_assert(candidatebudget::PASS1_LIMIT_SLOT < candidatebudget::CLUSTER_SIZE_SLOTS, "budget slots must fit localClusterSizeBuffer");
static_assert(candidatebudget::DROPPED_SLOT < candidatebudget::PASS1_LIMIT_SLOT, "pass-1 limit slot follows the budget slots");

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
	constexpr uint SHADER_FLAG_SPILL_ALL = 8u;
	constexpr uint SHADER_FLAG_SPILL_NONE = 16u;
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
		PSO_UPLOADLOCALOBJ,
		PSO_CULLCLUSTER,
		PSO_INITCLUSTER,
		PSO_GENHZB,
		PSO_RASTERIZER,
		PSO_CULLCLUSTER_POST,
		PSO_PREPPOSTARGS,
		PSO_UPLOADPOSTOBJ,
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
		PSO_PREPCULLARGS,
		PSO_GROUPCULL,
		PSO_WALKDAG,
		PSO_WALKDAGPOST,
		PSO_DRAINDAG,
		PSO_DRAINDAGPOST,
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