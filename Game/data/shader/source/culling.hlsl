#include "include\common.hlsli"
#include "include\math.hlsli"

RWByteAddressBuffer commandBuffer : register(u0);
RWByteAddressBuffer outClusterArgs : register(u1);
RWByteAddressBuffer localClusterOffsets : register(u2);
RWByteAddressBuffer localClusterSize : register(u3);
RWByteAddressBuffer clsuterCmdBuffer : register(u4);
RWByteAddressBuffer outVisibleTris : register(u5);
RWByteAddressBuffer outOccludedClusters : register(u6);
RWByteAddressBuffer debugStats : register(u7);
RWByteAddressBuffer clusterIndirection : register(u8);
RWByteAddressBuffer outInstanceList : register(u9);
RWByteAddressBuffer sghState : register(u10);

ByteAddressBuffer clusterArgs : register(t0);

Texture2D<float> hzb : register(t1);

ByteAddressBuffer instanceList : register(t2);
static const uint INSTLIST_HEADER_BYTES = 64;
static const uint INSTLIST_PASS2_BASE_BYTES = INSTLIST_HEADER_BYTES + MAX_CULL_INSTANCES * 4;
ByteAddressBuffer sghFrame : register(t3);
ByteAddressBuffer sghStatic : register(t4);

static const uint SGH_LIST_BYTES = MAX_CULL_INSTANCES * 4;
static const uint SGH_FRAME_GROUPS_OFFSET = 0;
static const uint SGH_FRAME_LEAVES_OFFSET = SGH_LIST_BYTES;
static const uint SGH_FRAME_PACKED_OFFSET = 2 * SGH_LIST_BYTES;
static const uint SGH_BOX_BYTES = 24;
static const uint SGH_STATIC_INSTANCE_BOXES_OFFSET = 0;
static const uint SGH_STATIC_GROUP_BOXES_OFFSET = MAX_CULL_INSTANCES * SGH_BOX_BYTES;
static const uint SGH_STATIC_GROUP_SLOT_OFFSET = 2 * MAX_CULL_INSTANCES * SGH_BOX_BYTES;
static const uint SGH_STATE_PASS1_CANDIDATE_COUNT = 0;
static const uint SGH_STATE_PASS2_CANDIDATE_COUNT = 4;
static const uint SGH_STATE_PASS2_GROUP_COUNT = 8;
static const uint SGH_STATE_PASS1_CANDIDATES = 64;
static const uint SGH_STATE_PASS2_CANDIDATES = 64 + SGH_LIST_BYTES;
static const uint SGH_STATE_PASS2_GROUPS = 64 + 2 * SGH_LIST_BYTES;
static const uint SGH_GROUP_THREADS = 32;
static const uint SGH_INST_THREADS = 64;

cbuffer cb_hzbCull : register(b0)
{
    uint hzbWidth;
    uint hzbHeight;
    uint hzbMipCount;
    uint hzbCullEnable;
};

cbuffer cb_cullDebug : register(b1)
{
    uint clusterCullEnable;
};

cbuffer cb_rasterDebug : register(b2)
{
    uint triCullEnable;
};

cbuffer cb_dagLod : register(b4)
{
    float dagErrorThreshold;
};

cbuffer cb_sghCull : register(b3)
{
    uint sghIsPost;
    uint sghLeafCount;
    uint sghVisibleGroupCount;
    uint sghGroupTotal;
    uint sghSlotTotal;
};

#define HZB_SAMPLING_PIXEL_SIZE 4

#define CLUSTER_THREAD_NUM 64

int calculateMip(int4 pixelRect)
{
    const int maxTexelOffset = HZB_SAMPLING_PIXEL_SIZE - 1;
    const int mipBias = (int)log2((float)HZB_SAMPLING_PIXEL_SIZE) - 1;
    int2 axisMips = firstbithigh(pixelRect.zw - pixelRect.xy);
    int mip = max(max(axisMips.x, axisMips.y) - mipBias, 0);
    mip += any((pixelRect.zw >> mip) - (pixelRect.xy >> mip) > maxTexelOffset) ? 1 : 0;
    return mip;
}

bool hzbOccluded(float4 corners[8])
{
    bool occluded = false;

    bool nearPlaneCross = false;
    for(uint c = 0; c < 8; ++c)
    {
        if(corners[c].w <= 0.0f)
        {
            nearPlaneCross = true;
        }
    }

    if(!nearPlaneCross)
    {
        float minX = 1e30f, minY = 1e30f;
        float maxX = -1e30f, maxY = -1e30f;
        float nearestZ = -1e30f;

        for(uint c2 = 0; c2 < 8; ++c2)
        {
            float2 ndc = corners[c2].xy / corners[c2].w;
            float z = corners[c2].z / corners[c2].w;

            float px = (ndc.x * 0.5f + 0.5f) * hzbWidth;
            float py = (0.5f - ndc.y * 0.5f) * hzbHeight;

            minX = min(minX, px);
            minY = min(minY, py);
            maxX = max(maxX, px);
            maxY = max(maxY, py);

            nearestZ = max(nearestZ, z);
        }

        if(maxX >= 0.0f && maxY >= 0.0f && minX < (float)hzbWidth && minY < (float)hzbHeight)
        {
            int4 rect = int4(floor(minX), floor(minY), ceil(maxX), ceil(maxY));

            rect.x = clamp(rect.x, 0, (int)hzbWidth - 1);
            rect.y = clamp(rect.y, 0, (int)hzbHeight - 1);
            rect.z = clamp(rect.z, 0, (int)hzbWidth - 1);
            rect.w = clamp(rect.w, 0, (int)hzbHeight - 1);

            rect.z = max(rect.z, rect.x);
            rect.w = max(rect.w, rect.y);

            int mip = calculateMip(rect);
            mip = min(mip, (int)hzbMipCount - 1);

            uint mipW = max(1u, hzbWidth >> mip);
            uint mipH = max(1u, hzbHeight >> mip);

            int2 texelMin = rect.xy >> mip;
            int2 texelMax = rect.zw >> mip;

            texelMin.x = clamp(texelMin.x, 0, (int)mipW - 1);
            texelMin.y = clamp(texelMin.y, 0, (int)mipH - 1);
            texelMax.x = clamp(texelMax.x, 0, (int)mipW - 1);
            texelMax.y = clamp(texelMax.y, 0, (int)mipH - 1);

            float hzbFarthestZ = 1e30f;
            for(int ty = texelMin.y; ty <= texelMax.y; ++ty)
            {
                for(int tx = texelMin.x; tx <= texelMax.x; ++tx)
                {
                    hzbFarthestZ = min(hzbFarthestZ, hzb.Load(int3(tx, ty, mip)));
                }
            }

            occluded = nearestZ < hzbFarthestZ;
        }
    }

    return occluded;
}

void aabbCorners(float3 mn, float3 mx, float4x4 m, out float4 corners[8])
{
    [unroll]
    for(uint c = 0; c < 8; ++c)
    {
        float3 corner;
        corner.x = (c & 1) != 0 ? mx.x : mn.x;
        corner.y = (c & 2) != 0 ? mx.y : mn.y;
        corner.z = (c & 4) != 0 ? mx.z : mn.z;
        corners[c] = mul(m, float4(corner, 1.0f));
    }
}

bool aabbInFrustum(float3 mn, float3 mx)
{
    float4x4 vp = proj.viewProj;
    float4 planes[6] = { vp[3] + vp[0], vp[3] - vp[0], vp[3] + vp[1], vp[3] - vp[1], vp[2], vp[3] - vp[2] };

    bool inside = true;
    [unroll]
    for(uint planeIdx = 0; planeIdx < 6; ++planeIdx)
    {
        float3 n = planes[planeIdx].xyz;
        float3 farCorner;
        farCorner.x = n.x >= 0.0f ? mx.x : mn.x;
        farCorner.y = n.y >= 0.0f ? mx.y : mn.y;
        farCorner.z = n.z >= 0.0f ? mx.z : mn.z;
        if(dot(n, farCorner) + planes[planeIdx].w < 0.0f)
        {
            inside = false;
        }
    }

    return inside;
}

void loadBox(uint byteOffset, out float3 mn, out float3 mx)
{
    mn = asfloat(sghStatic.Load3(byteOffset));
    mx = asfloat(sghStatic.Load3(byteOffset + 12));
}

float dagProjectedError(float3 center, float radius, float error, viewInfo view)
{
    float s = max(view.scale.x, max(view.scale.y, view.scale.z));
    float3 worldCenter = transformToWorld(view.scale, view.rotation, view.translate, center);
    float distanceToSurface = max(length(worldCenter - proj.camPos) - radius * s, 1e-4f);
    return error * s / distanceToSurface;
}

bool dagSelected(clusterLodSelect sel, viewInfo view)
{
    bool parentRefines = sel.parentError >= 3.0e38f || dagProjectedError(sel.parentCenter, sel.parentRadius, sel.parentError, view) > dagErrorThreshold;
    bool selfAcceptable = dagProjectedError(sel.selfCenter, sel.selfRadius, sel.selfError, view) <= dagErrorThreshold;
    return parentRefines && selfAcceptable;
}

struct dagBvhNode
{
    float3 center;
    float radius;
    float error;
    uint a;
    uint b;
    float minOwnError;
    bool leaf;
    uint count;
};

dagBvhNode loadDagBvhNode(uint nodeIndex)
{
    uint byteOffset = DAG_BVH_HEADER_BYTES + nodeIndex * DAG_BVH_NODE_BYTES;
    float4 data1 = asfloat(dagBvh.Load4(byteOffset));
    uint4 data2 = dagBvh.Load4(byteOffset + 16);

    dagBvhNode node;
    node.center = data1.xyz;
    node.radius = data1.w;
    node.error = asfloat(data2.x);
    node.a = data2.y;
    node.b = data2.z;
    node.minOwnError = asfloat(data2.w);
    node.leaf = (data2.z & DAG_BVH_LEAF_BIT) != 0;
    node.count = data2.z & ~DAG_BVH_LEAF_BIT;
    return node;
}

bool sphereInFrustum(float3 center, float radius)
{
    float4x4 vp = proj.viewProj;
    float4 planes[6] = { vp[3] + vp[0], vp[3] - vp[0], vp[3] + vp[1], vp[3] - vp[1], vp[2], vp[3] - vp[2] };

    bool inside = true;
    [unroll]
    for(uint planeIdx = 0; planeIdx < 6; ++planeIdx)
    {
        float3 n = planes[planeIdx].xyz;
        if(dot(n, center) + planes[planeIdx].w < -radius * length(n))
        {
            inside = false;
        }
    }

    return inside;
}

bool dagBvhNodeVisible(dagBvhNode node, viewInfo view)
{
    float maxScale = max(view.scale.x, max(view.scale.y, view.scale.z));
    float3 worldCenter = transformToWorld(view.scale, view.rotation, view.translate, node.center);
    bool refines = node.error >= 3.0e38f || dagProjectedError(node.center, node.radius, node.error, view) > dagErrorThreshold * DAG_BVH_PRUNE_SLACK;
    float frustumRadius = (node.radius * DAG_SPHERE_RELATIVE_TOLERANCE + DAG_SPHERE_ABSOLUTE_TOLERANCE) * maxScale;
    float farDistance = max(length(worldCenter - proj.camPos) + frustumRadius, 1e-4f);
    bool ownTooCoarse = node.minOwnError * maxScale / farDistance > dagErrorThreshold * DAG_BVH_OWN_SKIP_SLACK;
    return refines && sphereInFrustum(worldCenter, frustumRadius) && !ownTooCoarse;
}

groupshared uint gsDagQueue[DAG_BVH_QUEUE_CAPACITY];
groupshared uint gsDagQueueTail;
groupshared uint gsUploadBase;
groupshared uint gsDagEmitted;

void storeClusterCandidate(uint slot, uint lodIndex, uint packedEntry, uint clusterIndex, bool isPost)
{
    if(isPost)
    {
        outOccludedClusters.Store3(slot * 4 * 3, uint3(lodIndex, packedEntry, clusterIndex));
    }
    else
    {
        localClusterOffsets.Store3(slot * 4 * 3, uint3(lodIndex, packedEntry, clusterIndex));
    }
}

void emitDagLeafClusters(dagBvhNode node, uint lodIndex, uint packedEntry, bool isPost)
{
    uint base;
    localClusterSize.InterlockedAdd(isPost ? (12 * 4) : 0, node.count, base);
    for(uint k = 0; k < node.count; ++k)
    {
        if(base + k >= clusterMax)
        {
            break;
        }

        storeClusterCandidate(base + k, lodIndex, packedEntry, node.a + k, isPost);
    }

    uint prevEmitted;
    InterlockedAdd(gsDagEmitted, node.count, prevEmitted);
}

void enqueueDagChildren(dagBvhNode node)
{
    uint slot;
    InterlockedAdd(gsDagQueueTail, node.count, slot);
    for(uint c = 0; c < node.count; ++c)
    {
        if(slot + c < DAG_BVH_QUEUE_CAPACITY)
        {
            gsDagQueue[slot + c] = node.a + c;
        }
    }
}

void walkDagBvh(uint lane, uint nodeOffset, uint rootCount, uint lodIndex, uint packedEntry, uint objID, bool isPost)
{
    viewInfo view;
    getViewInfo(objID, view);

    uint queuedRootCount = min(rootCount, DAG_BVH_QUEUE_CAPACITY);
    if(lane == 0)
    {
        gsDagQueueTail = queuedRootCount;
        gsDagEmitted = 0;
    }
    for(uint r = lane; r < queuedRootCount; r += CLUSTER_THREAD_NUM)
    {
        gsDagQueue[r] = nodeOffset + r;
    }
    GroupMemoryBarrierWithGroupSync();

    uint begin = 0;
    while(true)
    {
        uint end = min(gsDagQueueTail, DAG_BVH_QUEUE_CAPACITY);
        GroupMemoryBarrierWithGroupSync();
        if(begin >= end)
        {
            break;
        }

        for(uint i = begin + lane; i < end; i += CLUSTER_THREAD_NUM)
        {
            dagBvhNode node = loadDagBvhNode(gsDagQueue[i]);
            if(!dagBvhNodeVisible(node, view))
            {
                continue;
            }

            if(node.leaf)
            {
                emitDagLeafClusters(node, lodIndex, packedEntry, isPost);
            }
            else
            {
                enqueueDagChildren(node);
            }
        }

        begin = end;
        GroupMemoryBarrierWithGroupSync();
    }
}

[numthreads(1, 1, 1)]
void initCluster_cs( uint3 groupID : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint threadID : SV_GroupIndex )
{
    for(uint i = 0; i < 24; ++i)
    {
        localClusterSize.Store(i * 4, 0);
    }

    localClusterSize.Store2(17 * 4, uint2(1, 1));

    for(uint j = 0; j < 32; ++j)
    {
        debugStats.Store(j * 4, 0);
    }

    sghState.Store4(0, uint4(0, 0, 0, 0));
    outInstanceList.Store2(0, uint2(0, 0));
}


void uploadLocalObj_internal(uint3 groupID, uint3 gtid, uint threadID, bool isPost)
{
    uint localObjectIndex = groupID.x;
    uint lane = gtid.x;

    uint count = instanceList.Load(isPost ? 4 : 0);

    if(localObjectIndex >= count)
    {
        return;
    }

    uint entryByte = (isPost ? INSTLIST_PASS2_BASE_BYTES : INSTLIST_HEADER_BYTES) + localObjectIndex * 4;
    uint packedEntry = instanceList.Load(entryByte);

    uint packedID = packedEntry & ((1 << 16) - 1);
    uint meshIndex = packedID >> 3;
    uint objID = packedEntry >> 16;

    meshInfo mesh;
    getMeshInfo(meshIndex, mesh);
    uint lodIndex = mesh.lodOffset + (packedID & 0x7);

    lodInfo lod;
    getLODInfo(lodIndex, lod);
    uint clusterCount = lod.clusterCount;
    uint clusterOffset = lod.clusterOffset;
    uint totalIndexSize = lod.indexSize;

    uint2 bvhHeader = uint2(0, 0);
    if(meshIndex < MAX_MESHES)
    {
        bvhHeader = dagBvh.Load2(meshIndex * 8);
    }
    bool useBvh = (packedID & 0x7) == mesh.lodNum && bvhHeader.y > 0;

    uint emitted = 0;
    if(useBvh)
    {
        walkDagBvh(lane, bvhHeader.x, bvhHeader.y, lodIndex, packedEntry, objID, isPost);
        GroupMemoryBarrierWithGroupSync();
        emitted = gsDagEmitted;
    }
    else
    {
        if(lane == 0)
        {
            uint base;
            localClusterSize.InterlockedAdd(isPost ? (12 * 4) : 0, clusterCount, base);
            gsUploadBase = base;
        }
        GroupMemoryBarrierWithGroupSync();

        uint uploadBase = gsUploadBase;
        for(uint i = lane; i < clusterCount; i += CLUSTER_THREAD_NUM)
        {
            if(uploadBase + i >= clusterMax)
            {
                break;
            }

            storeClusterCandidate(uploadBase + i, lodIndex, packedEntry, i, isPost);
        }
    }

#if CULL_STATS
    if(useBvh && lane == 0 && clusterCount > emitted)
    {
        uint prevSkipped;
        debugStats.InterlockedAdd(6 * 4, clusterCount - emitted, prevSkipped);
    }
#endif
}

[numthreads(CLUSTER_THREAD_NUM, 1, 1)]
void uploadLocalObj_cs( uint3 groupID : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint threadID : SV_GroupIndex )
{
    uploadLocalObj_internal(groupID, gtid, threadID, false);
}

[numthreads(CLUSTER_THREAD_NUM, 1, 1)]
void uploadPostObj_cs( uint3 groupID : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint threadID : SV_GroupIndex )
{
    uploadLocalObj_internal(groupID, gtid, threadID, true);
}

void setSideFlag(float4 pos, inout uint flag)
{
    float zValue = pos.z / pos.w;

    float2 clipCoord = pos.xy / pos.w;

    flag |= (clipCoord.x < -1.0f) ? (1 << 0) : ((clipCoord.x > 1.0f) ? (1 << 2) : (1 << 1));
    flag |= (clipCoord.y < -1.0f) ? (1 << 3) : ((clipCoord.y > 1.0f) ? (1 << 5) : (1 << 4));
    flag |= (zValue > 1.0f) ? (1 << 6) : (1 << 7);
}

void cullCluster_internal(uint3 groupID, uint3 gtid, uint threadID, bool isPost)
{
    bool valid = true;

    uint clusterArgsIndex = (groupID.x * CLUSTER_THREAD_NUM + gtid.x);

    uint localClusterSizeValue = min(isPost ? localClusterSize.Load(12 * 4) : localClusterSize.Load(0), clusterMax);

    if(localClusterSizeValue <= clusterArgsIndex)
    {
        valid = false;
    }

    {
        uint candidateCount = WaveActiveCountBits(valid);
        if (WaveIsFirstLane() && candidateCount > 0)
        {
            uint prevCandidates;
            debugStats.InterlockedAdd(0 * 4, candidateCount, prevCandidates);
        }
    }

    uint3 clusterArg = clusterArgs.Load3(clusterArgsIndex * 4 * 3);

    uint lodIndex = clusterArg.x;
    uint packedID = clusterArg.y;
    uint clusterIndex = clusterArg.z;

    lodInfo lod;
    getLODInfo(lodIndex, lod);
    uint clusterCount = lod.clusterCount;
    uint clusterOffset = lod.clusterOffset;
    uint totalIndexSize = lod.indexSize;

    uint indexSize = 0;
    uint indexOffset = 0;

    uint objectInfo = packedID & ((1 << 16) - 1);
    uint meshIndex = objectInfo >> 3;
    uint objID = packedID >> 16;

    clusterBound clusterbound;
    getClusterBound(clusterOffset + clusterIndex, clusterbound);
    float3 sphereCenter = clusterbound.sphereCenter;
    float sphereRadius = clusterbound.sphereRadius;
    float3 aabbCenter = clusterbound.aabbCenter;
    float3 aabbhExtent = clusterbound.aabbhExtent;

//aabb culling
    bool vis = true;
    bool occludedByHZB = false;
    bool dagRejected = false;

    if(valid)
    {
        float3 aabbLeftBottom = aabbCenter - aabbhExtent;
        viewInfo view;
        getViewInfo(objID, view);

        clusterLodSelect lodSelect;
        getClusterLodSelect(clusterOffset + clusterIndex, lodSelect);
        if(!dagSelected(lodSelect, view))
        {
            vis = false;
            dagRejected = true;
        }

        float3 translate = view.translate;
        float3 scale = view.scale;
        float4 rotation = view.rotation;

        float3 LB = transformToWorld(scale, rotation, translate, aabbLeftBottom);

        //get up right front vector from quat
        float3 right, up, forward;
        getAxisVecFromQuat(rotation, right, up, forward);
        right *= aabbhExtent.x * scale.x * 2.0f;
        up *= aabbhExtent.y * scale.y * 2.0f;
        forward *= aabbhExtent.z * scale.z * 2.0f;

        if(vis && !isPost && clusterCullEnable != 0)
        {
            float4 startPos = mul(proj.viewProj, float4(LB, 1.0f));
            float4 debug = startPos;

            float4 deltaX = mul(proj.viewProj, float4(right, 0.0f));
            float4 deltaY = mul(proj.viewProj, float4(up, 0.0f));
            float4 deltaZ = mul(proj.viewProj, float4(forward, 0.0f));

            float2 clipCoord = startPos.xy / startPos.w;
            //0-2 left mid right
            //3-5 up mid down
            //6-7 back front
            uint sideFlag = 0;
            setSideFlag(startPos, sideFlag);
            startPos += deltaX;
            setSideFlag(startPos, sideFlag);
            startPos += deltaY;
            setSideFlag(startPos, sideFlag);
            startPos -= deltaX;
            setSideFlag(startPos, sideFlag);
            startPos += deltaZ;
            setSideFlag(startPos, sideFlag);
            startPos += deltaX;
            setSideFlag(startPos, sideFlag);
            startPos -= deltaY;
            setSideFlag(startPos, sideFlag);
            startPos -= deltaX;

            //fully behind
            if(!(sideFlag & (1 << 7))) vis = false;
            else
            {
                if(!(sideFlag & (1 << 1)))
                {
                    if(!(sideFlag & (1 << 0)) || !(sideFlag & (1 << 2))) vis = false;
                }
                else if(!(sideFlag & (1 << 4)))
                {
                    if(!(sideFlag & (1 << 3)) || !(sideFlag & (1 << 5))) vis = false;
                }
            }
        }

        if (!isPost)
        {
            bool frustumCulled = valid && !vis && !occludedByHZB && !dagRejected;
            uint frustumCulledCount = WaveActiveCountBits(frustumCulled);
            if (WaveIsFirstLane() && frustumCulledCount > 0)
            {
                uint prevFrustum;
                debugStats.InterlockedAdd(1 * 4, frustumCulledCount, prevFrustum);
            }
        }

        if(vis && clusterCullEnable != 0 && hzbCullEnable != 0)
        {
            float4x4 reprojMat = isPost ? proj.viewProj : proj.prevViewProj;

            float4 corners[8];
            corners[0] = mul(reprojMat, float4(LB, 1.0f));
            corners[1] = mul(reprojMat, float4(LB + right, 1.0f));
            corners[2] = mul(reprojMat, float4(LB + up, 1.0f));
            corners[3] = mul(reprojMat, float4(LB + right + up, 1.0f));
            corners[4] = mul(reprojMat, float4(LB + forward, 1.0f));
            corners[5] = mul(reprojMat, float4(LB + forward + right, 1.0f));
            corners[6] = mul(reprojMat, float4(LB + forward + up, 1.0f));
            corners[7] = mul(reprojMat, float4(LB + forward + right + up, 1.0f));

            if(hzbOccluded(corners))
            {
                vis = false;
                occludedByHZB = true;
            }
        }
    }

    {
        uint debugOccludedCount = WaveActiveCountBits(occludedByHZB);
        if (WaveIsFirstLane() && debugOccludedCount > 0)
        {
            uint prevDebugOccluded;
            debugStats.InterlockedAdd(2 * 4, debugOccludedCount, prevDebugOccluded);
        }
    }

    valid = valid && vis;

    {
        uint debugSurvivorCount = WaveActiveCountBits(valid);
        if (WaveIsFirstLane() && debugSurvivorCount > 0)
        {
            uint prevDebugSurvivors;
            debugStats.InterlockedAdd(3 * 4, debugSurvivorCount, prevDebugSurvivors);
        }
    }

    if (!isPost)
    {
        uint hzbOccludedCount = WaveActiveCountBits(occludedByHZB);
        if (WaveIsFirstLane() && hzbOccludedCount > 0)
        {
            uint prevValue;
            localClusterSize.InterlockedAdd(4 * 4, hzbOccludedCount, prevValue);
        }

        uint occludedWaveCount;
        uint occludedOffset = waveCompactToBuffer(localClusterSize, 12 * 4, occludedByHZB ? 1 : 0, occludedWaveCount);
        if (occludedByHZB)
        {
            outOccludedClusters.Store3(occludedOffset * 4 * 3, uint3(lodIndex, packedID, clusterIndex));
        }
    }

    uint offset = 0;
    if(valid)
    {
        clusterInfo clusters;
        getClusterInfo(clusterOffset + clusterIndex, clusters);
        indexSize = clusters.indexSize;
        indexOffset = clusters.indexOffset;
    }

    uint waveClusterCount;
    offset = waveCompactToBuffer(localClusterSize, 9 * 4, valid ? 1 : 0, waveClusterCount);
    uint waveLocalCount;
    uint localIndex = waveCompactToBuffer(localClusterSize, 16 * 4, valid ? 1 : 0, waveLocalCount);

    if(valid)
    {
        outClusterArgs.Store3(offset * 4 * 3, uint3(indexOffset, indexSize, packedID));
        clusterIndirection.Store(localIndex * 4, offset);
    }
}

[numthreads(CLUSTER_THREAD_NUM, 1, 1)]
void cullCluster_cs(uint3 groupID : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint threadID : SV_GroupIndex)
{
    cullCluster_internal(groupID, gtid, threadID, false);
}

[numthreads(CLUSTER_THREAD_NUM, 1, 1)]
void cullCluster_post_cs(uint3 groupID : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint threadID : SV_GroupIndex)
{
    cullCluster_internal(groupID, gtid, threadID, true);
}

[numthreads(1, 1, 1)]
void prepPostArgs_cs(uint3 groupID : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint threadID : SV_GroupIndex)
{
    uint occludedCount = localClusterSize.Load(12 * 4);
    localClusterSize.Store3(13 * 4, uint3((occludedCount + CLUSTER_THREAD_NUM - 1) / CLUSTER_THREAD_NUM, 1, 1));

    // Snapshot pass-1's live debug counters [0..7] into [8..15], then zero
    // [0..7] so pass 2 accumulates its own counters from scratch.
    for(uint i = 0; i < 8; ++i)
    {
        debugStats.Store((8 + i) * 4, debugStats.Load(i * 4));
    }
    for(uint k = 0; k < 8; ++k)
    {
        debugStats.Store(k * 4, 0);
    }

    // Pass 2 reuses the survivor/draw slots; pass 1's draw has already consumed them.
    localClusterSize.Store(16 * 4, 0);
    localClusterSize.Store4(5 * 4, uint4(0, 0, 0, 0));
}

[numthreads(1, 1, 1)]
void prepCullArgs_cs(uint3 groupID : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint threadID : SV_GroupIndex)
{
    uint total = localClusterSize.Load(0);
    localClusterSize.Store3(4, uint3((total + CLUSTER_THREAD_NUM - 1) / CLUSTER_THREAD_NUM, 1, 1));
}

groupshared uint gsWaveCounts[2];

[numthreads(CLUSTER_THREAD_NUM, 1, 1)]
void rasterizer_cs( uint3 groupID : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint threadID : SV_GroupIndex )
{
    bool valid = true;

    uint drawCount = localClusterSize.Load(16 * 4);

    if(groupID.x >= drawCount)
    {
        valid = false;
    }

    uint clusterSlot = valid ? clusterIndirection.Load(groupID.x * 4) : 0;

    uint3 rec = uint3(0, 0, 0);
    if(valid)
    {
        rec = outClusterArgs.Load3(clusterSlot * 4 * 3);
    }

    uint indexOffset = rec.x;
    uint indexSize = min(rec.y, CLUSTER_THREAD_NUM * 3);
    uint packedID = rec.z;

    uint t = gtid.x;

    valid = valid && (t * 3 + 2 < indexSize);

    bool visible = false;
    uint firstIndex = 0;

    if(valid)
    {
        uint meshIndex = (packedID & 0xFFFF) >> 3;
        uint objID = packedID >> 16;

        meshInfo mesh;
        getMeshInfo(meshIndex, mesh);

        viewInfo view;
        getViewInfo(objID, view);
        float3 translate = view.translate;
        float3 scale = view.scale;
        float4 rotation = view.rotation;

        firstIndex = indexOffset + t * 3;

        float4 clip[3];
        bool nearPlaneInvalid = false;

        for(uint i = 0; i < 3; ++i)
        {
            uint vi;
            getVertexIndex(firstIndex + i, vi);

            float3 pos;
            getVertex(mesh.vertexOffset + vi, pos);

            float3 worldPos = transformToWorld(scale, rotation, translate, pos);

            clip[i] = mul(proj.viewProj, float4(worldPos, 1.0f));

            if(clip[i].w <= 0.0f)
            {
                nearPlaneInvalid = true;
            }
        }

        if(nearPlaneInvalid)
        {
            visible = true;
        }
        else
        {
            float2 s[3];
            for(uint j = 0; j < 3; ++j)
            {
                float2 ndc = clip[j].xy / clip[j].w;
                s[j] = float2((ndc.x * 0.5f + 0.5f) * screenWidth, (0.5f - ndc.y * 0.5f) * screenHeight);
            }

            float area2 = (s[1].x - s[0].x) * (s[2].y - s[0].y) - (s[2].x - s[0].x) * (s[1].y - s[0].y);

            bool backFacing = area2 >= 0.0f;

            float minX = min(s[0].x, min(s[1].x, s[2].x));
            float maxX = max(s[0].x, max(s[1].x, s[2].x));
            float minY = min(s[0].y, min(s[1].y, s[2].y));
            float maxY = max(s[0].y, max(s[1].y, s[2].y));

            bool subPixel = (ceil(minX - 0.5f) > floor(maxX - 0.5f)) || (ceil(minY - 0.5f) > floor(maxY - 0.5f));

            visible = (triCullEnable == 0) ? true : (!backFacing && !subPixel);
        }
    }

    //hardcoded 32: target hardware is wave32 (see gsWaveCounts comment)
    uint waveIndex = threadID.x / 32;

    uint visibleToInt = visible ? 1 : 0;
    uint waveLocalOffset = WavePrefixSum(visibleToInt);
    uint waveTotal = WaveActiveSum(visibleToInt);

    if (WaveIsFirstLane())
    {
        gsWaveCounts[waveIndex] = waveTotal;
    }

    GroupMemoryBarrierWithGroupSync();

    uint indexTotal = gsWaveCounts[0] + gsWaveCounts[1];
    uint slot = (waveIndex == 0 ? 0 : gsWaveCounts[0]) + waveLocalOffset;

    if (visible)
    {
        outVisibleTris.Store((clusterSlot * CLUSTER_THREAD_NUM + slot) * 4, firstIndex);
    }

    if (threadID.x == 0 && groupID.x < drawCount)
    {
        outClusterArgs.Store((clusterSlot * 3 + 1) * 4, indexTotal * 3);

        uint prevTriCandidates;
        debugStats.InterlockedAdd(4 * 4, indexSize / 3, prevTriCandidates);
        uint prevTriSurvivors;
        debugStats.InterlockedAdd(5 * 4, indexTotal, prevTriSurvivors);
    }

    if(threadID.x == 0 && groupID.x == 0)
    {
        localClusterSize.Store4(5 * 4, uint4(
                3 * CLUSTER_THREAD_NUM,   //VertexCountPerInstance
                drawCount,                //InstanceCount
                0,                        //StartVertexLocation
                0                         //StartInstanceLocation
        ));
    }
}

[numthreads(SGH_GROUP_THREADS, 1, 1)]
void groupCull_cs(uint3 groupID : SV_GroupID, uint lane : SV_GroupIndex)
{
    bool isPost = sghIsPost != 0;
    uint listIndex = groupID.x;
    uint listCount = isPost ? sghState.Load(SGH_STATE_PASS2_GROUP_COUNT) : sghVisibleGroupCount;

    if(listIndex >= min(listCount, MAX_CULL_INSTANCES))
    {
        return;
    }

    uint groupIndex = 0;
    if(isPost)
    {
        groupIndex = sghState.Load(SGH_STATE_PASS2_GROUPS + listIndex * 4);
    }
    else
    {
        groupIndex = sghFrame.Load(SGH_FRAME_GROUPS_OFFSET + listIndex * 4);
    }

    if(groupIndex >= sghGroupTotal)
    {
        return;
    }

    float3 mn, mx;
    loadBox(SGH_STATIC_GROUP_BOXES_OFFSET + groupIndex * SGH_BOX_BYTES, mn, mx);

    bool occluded = false;
    if(hzbCullEnable != 0)
    {
        float4 corners[8];
        aabbCorners(mn, mx, isPost ? proj.viewProj : proj.prevViewProj, corners);
        occluded = hzbOccluded(corners);
    }

    if(occluded)
    {
        if(!isPost && lane == 0)
        {
            uint deferredIndex;
            sghState.InterlockedAdd(SGH_STATE_PASS2_GROUP_COUNT, 1, deferredIndex);
            if(deferredIndex < MAX_CULL_INSTANCES)
            {
                sghState.Store(SGH_STATE_PASS2_GROUPS + deferredIndex * 4, groupIndex);
            }
        }
        return;
    }

    uint slotBegin = sghStatic.Load(SGH_STATIC_GROUP_SLOT_OFFSET + groupIndex * 4);
    uint slotEnd = sghStatic.Load(SGH_STATIC_GROUP_SLOT_OFFSET + (groupIndex + 1) * 4);
    bool valid = lane < slotEnd - slotBegin && slotBegin + lane < sghSlotTotal;

    uint candidateTotal;
    uint candidateIndex = waveCompactToBuffer(sghState, isPost ? SGH_STATE_PASS2_CANDIDATE_COUNT : SGH_STATE_PASS1_CANDIDATE_COUNT, valid ? 1 : 0, candidateTotal);
    if(valid && candidateIndex < MAX_CULL_INSTANCES)
    {
        uint candidateBase = isPost ? SGH_STATE_PASS2_CANDIDATES : SGH_STATE_PASS1_CANDIDATES;
        sghState.Store(candidateBase + candidateIndex * 4, slotBegin + lane);
    }
}

[numthreads(SGH_INST_THREADS, 1, 1)]
void instCull_cs(uint3 dtid : SV_DispatchThreadID)
{
    bool isPost = sghIsPost != 0;
    uint t = dtid.x;

    uint leafCount = isPost ? 0 : min(sghLeafCount, MAX_CULL_INSTANCES);
    uint candidateCount = min(sghState.Load(isPost ? SGH_STATE_PASS2_CANDIDATE_COUNT : SGH_STATE_PASS1_CANDIDATE_COUNT), MAX_CULL_INSTANCES);

    bool valid = t < leafCount + candidateCount;

    uint slot = 0;
    if(valid)
    {
        if(t < leafCount)
        {
            slot = sghFrame.Load(SGH_FRAME_LEAVES_OFFSET + t * 4);
        }
        else
        {
            uint candidateBase = isPost ? SGH_STATE_PASS2_CANDIDATES : SGH_STATE_PASS1_CANDIDATES;
            slot = sghState.Load(candidateBase + (t - leafCount) * 4);
        }
        valid = slot < sghSlotTotal;
    }

    bool inFrustum = false;
    bool occluded = false;
    if(valid)
    {
        float3 mn, mx;
        loadBox(SGH_STATIC_INSTANCE_BOXES_OFFSET + slot * SGH_BOX_BYTES, mn, mx);
        inFrustum = aabbInFrustum(mn, mx);
        if(inFrustum && hzbCullEnable != 0)
        {
            float4 corners[8];
            aabbCorners(mn, mx, isPost ? proj.viewProj : proj.prevViewProj, corners);
            occluded = hzbOccluded(corners);
        }
    }

    bool visible = inFrustum && !occluded;
    uint visibleTotal;
    uint visibleIndex = waveCompactToBuffer(outInstanceList, isPost ? 4 : 0, visible ? 1 : 0, visibleTotal);
    if(visible && visibleIndex < MAX_CULL_INSTANCES)
    {
        uint listBase = isPost ? INSTLIST_PASS2_BASE_BYTES : INSTLIST_HEADER_BYTES;
        outInstanceList.Store(listBase + visibleIndex * 4, sghFrame.Load(SGH_FRAME_PACKED_OFFSET + slot * 4));
    }

    bool deferred = !isPost && occluded;
    uint deferredTotal;
    uint deferredIndex = waveCompactToBuffer(sghState, SGH_STATE_PASS2_CANDIDATE_COUNT, deferred ? 1 : 0, deferredTotal);
    if(deferred && deferredIndex < MAX_CULL_INSTANCES)
    {
        sghState.Store(SGH_STATE_PASS2_CANDIDATES + deferredIndex * 4, slot);
    }
}