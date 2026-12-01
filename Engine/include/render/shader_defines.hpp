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

//define PSO indcies
namespace render
{
	enum PSO_INDEX
	{
		PSO_PBR,               //PBR
		PSO_GBUFFER,           //Gbuffer
		PSO_WIREFRAME,         //WireframeDebug
		PSO_SSAO,              //SSAO
		PSO_SSAOBLURX,         //SSAO_BlurHorizontal
		PSO_SSAOBLURY,         //SSAO_BlurVertical
		PSO_GENTERRAIN,        //GenTerrain
		PSO_GENNOISE,          //GenNoise
		PSO_GENUNIFIED,        //GenUnified
		PSO_GENCMDBUF,         //GenCmdBuf
		PSO_GBUFFERINDIRECT,   //GbufferIndirect
		PSO_AABBDEBUGDRAW,     //WireframeAABB
		PSO_GENTERRAININDEX,   //GenTerrainIndex
		PSO_UPLOADLOCALOBJ,    //UploadLocalObj
		PSO_CULLCLUSTER,       //CullCluster
		PSO_INITCLUSTER,       //initCluster
		PSO_GENHZB,            //genHZB
		PSO_RASTERIZER,        //Rasterizer
		PSO_CULLCLUSTER_POST,  //CullClusterPost
		PSO_PREPPOSTARGS,      //PrepPostArgs
		PSO_UPLOADPOSTOBJ,     //UploadPostObj
		PSO_VISBUFFERINITMATERIALCOUNT,  //VisBufferInitMaterialCount
		PSO_VISBUFFERMATERIALCOUNT,      //VisBufferMaterialCount
		PSO_VISBUFFERMATERIALOFFSET,     //VisBufferMaterialOffset
		PSO_VISBUFFERPIXELINFO,          //VisBufferPixelInfo
		PSO_VISBUFFERGBUFFERARGS,        //VisBufferGbufferArgs
		PSO_VISBUFFERGBUFFER,            //VisBufferGbuffer
		PSO_VISBUFFER,                   //VisBuffer
		PSO_TEXPREVIEWFLOAT,             //TexPreviewFloat
		PSO_TEXPREVIEWUINT,              //TexPreviewUint
		PSO_INSTCULL,                    //InstCull
		PSO_PREPCULLARGS,                //PrepCullArgs
		PSO_GROUPCULL,                   //GroupCull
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