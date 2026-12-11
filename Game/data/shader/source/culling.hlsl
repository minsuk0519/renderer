#include "include\common.hlsli"
#include "include\math.hlsli"

RWByteAddressBuffer commandBuffer : register(u0);
RWByteAddressBuffer outClusterArgs : register(u1);
RWByteAddressBuffer localClusterSize : register(u3);
RWByteAddressBuffer clsuterCmdBuffer : register(u4);
RWByteAddressBuffer outVisibleTris : register(u5);
RWByteAddressBuffer debugStats : register(u7);
RWByteAddressBuffer clusterIndirection : register(u8);
RWByteAddressBuffer outInstanceList : register(u9);
RWByteAddressBuffer sghState : register(u10);
globallycoherent RWByteAddressBuffer traversal : register(u11);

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

cbuffer cb_traverse : register(b5)
{
    uint seedDepth;
    uint nodeBatch;
    uint clusterBatch;
    uint nodeHzbEnable;
    uint nodeCapacity;
    uint clusterCapacity;
    uint deferredCapacity;
    uint visibleCapacity;
};

cbuffer cb_queueFill : register(b7)
{
    uint fillByteOffset;
    uint fillDwordCount;
    uint zeroByteOffset;
    uint zeroDwordCount;
};

#if CULL_TEST
cbuffer cb_cullTest : register(b6)
{
    uint cullTestFlags;
};
#endif

#define HZB_SAMPLING_PIXEL_SIZE 4

#define CLUSTER_THREAD_NUM 64

uint nodeQueueLimit()
{
    return min(nodeCapacity, TRAV_NODE_QUEUE_CAPACITY);
}

uint clusterQueueLimit()
{
    return min(clusterCapacity, TRAV_CLUSTER_QUEUE_CAPACITY);
}

uint deferredLimit()
{
    return min(deferredCapacity, TRAV_DEFERRED_CAPACITY);
}

uint visibleLimit()
{
    return min(visibleCapacity, TRAV_RASTER_MAX_GROUPS);
}

uint nodeBatchSize()
{
    return clamp(nodeBatch, 1u, TRAV_MAX_BATCH);
}

uint clusterBatchSize()
{
    return clamp(clusterBatch, 1u, TRAV_MAX_BATCH);
}

uint seedDepthLimit()
{
    return min(seedDepth, TRAV_MAX_SEED_DEPTH);
}

int calculateMip(int4 pixelRect)
{
    const int maxTexelOffset = HZB_SAMPLING_PIXEL_SIZE - 1;
    const int mipBias = (int)log2((float)HZB_SAMPLING_PIXEL_SIZE) - 1;
    int2 axisMips = firstbithigh(pixelRect.zw - pixelRect.xy);
    int mip = max(max(axisMips.x, axisMips.y) - mipBias, 0);
    mip += any((pixelRect.zw >> mip) - (pixelRect.xy >> mip) > maxTexelOffset) ? 1 : 0;
    return mip;
}

bool hzbOccludedCore(float4 corners[8], bool nodeRules)
{
    bool occluded = false;

    bool nearPlaneCross = false;
    bool allFinite = true;
    for(uint c = 0; c < 8; ++c)
    {
        if(corners[c].w <= 0.0f)
        {
            nearPlaneCross = true;
        }
        if(!all(isfinite(corners[c])))
        {
            allFinite = false;
        }
    }

    if(!nearPlaneCross && (!nodeRules || allFinite))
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

        bool onScreen = maxX >= 0.0f && maxY >= 0.0f && minX < (float)hzbWidth && minY < (float)hzbHeight;
        if(nodeRules)
        {
            onScreen = minX >= 0.0f && minY >= 0.0f && maxX < (float)hzbWidth && maxY < (float)hzbHeight;
        }

        if(onScreen)
        {
            int4 rect = int4(floor(minX), floor(minY), ceil(maxX), ceil(maxY));

            rect.x = clamp(rect.x, 0, (int)hzbWidth - 1);
            rect.y = clamp(rect.y, 0, (int)hzbHeight - 1);
            rect.z = clamp(rect.z, 0, (int)hzbWidth - 1);
            rect.w = clamp(rect.w, 0, (int)hzbHeight - 1);

            rect.z = max(rect.z, rect.x);
            rect.w = max(rect.w, rect.y);

            int mip = calculateMip(rect);
            if(nodeRules)
            {
                mip += 1;
            }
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

bool hzbOccluded(float4 corners[8])
{
    return hzbOccludedCore(corners, false);
}

void instanceBoxFrame(viewInfo view, float3 localMin, float3 localHalfExtent, out float3 LB, out float3 right, out float3 up, out float3 forward)
{
    LB = transformToWorld(view.scale, view.rotation, view.translate, localMin);

    getAxisVecFromQuat(view.rotation, right, up, forward);
    right *= localHalfExtent.x * view.scale.x * 2.0f;
    up *= localHalfExtent.y * view.scale.y * 2.0f;
    forward *= localHalfExtent.z * view.scale.z * 2.0f;
}

void boxCornersFromFrame(float3 LB, float3 right, float3 up, float3 forward, float4x4 reprojMat, out float4 corners[8])
{
    corners[0] = mul(reprojMat, float4(LB, 1.0f));
    corners[1] = mul(reprojMat, float4(LB + right, 1.0f));
    corners[2] = mul(reprojMat, float4(LB + up, 1.0f));
    corners[3] = mul(reprojMat, float4(LB + right + up, 1.0f));
    corners[4] = mul(reprojMat, float4(LB + forward, 1.0f));
    corners[5] = mul(reprojMat, float4(LB + forward + right, 1.0f));
    corners[6] = mul(reprojMat, float4(LB + forward + up, 1.0f));
    corners[7] = mul(reprojMat, float4(LB + forward + right + up, 1.0f));
}

void instanceBoxCorners(viewInfo view, float3 localMin, float3 localHalfExtent, float4x4 reprojMat, out float4 corners[8])
{
    float3 LB, right, up, forward;
    instanceBoxFrame(view, localMin, localHalfExtent, LB, right, up, forward);
    boxCornersFromFrame(LB, right, up, forward, reprojMat, corners);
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
    bool inFrustum = sphereInFrustum(worldCenter, frustumRadius);
#if CULL_TEST
    inFrustum = inFrustum || (cullTestFlags & CULL_TEST_NO_DAG_FRUSTUM) != 0;
#endif
    return refines && inFrustum && !ownTooCoarse;
}

bool dagNodeHzbOccluded(dagBvhNode node, viewInfo view, bool isPost)
{
    float halfSize = (node.radius * DAG_SPHERE_RELATIVE_TOLERANCE + DAG_SPHERE_ABSOLUTE_TOLERANCE) * DAG_NODE_HZB_MARGIN;
    float3 halfExtent = float3(halfSize, halfSize, halfSize);

    float4 corners[8];
    instanceBoxCorners(view, node.center - halfExtent, halfExtent, isPost ? proj.viewProj : proj.prevViewProj, corners);
    return hzbOccludedCore(corners, true);
}

bool dagNodeHzbActive()
{
    return nodeHzbEnable != 0 && clusterCullEnable != 0;
}

static const uint VISIT_DONE = 0;
static const uint VISIT_EXPAND = 1;

uint packNodeEntry(uint instanceID, uint nodeIndex, bool retest)
{
    return nodeIndex | (instanceID << TRAV_NODE_INSTANCE_SHIFT) | (retest ? TRAV_NODE_RETEST_BIT : 0u);
}

void unpackNodeEntry(uint entry, out uint instanceID, out uint nodeIndex, out bool retest)
{
    nodeIndex = entry & ((1u << TRAV_NODE_INDEX_BITS) - 1u);
    instanceID = (entry >> TRAV_NODE_INSTANCE_SHIFT) & ((1u << TRAV_INSTANCE_BITS) - 1u);
    retest = (entry & TRAV_NODE_RETEST_BIT) != 0;
}

uint packClusterEntry(uint instanceID, uint clusterIndex)
{
    return clusterIndex | (instanceID << TRAV_CLUSTER_INSTANCE_SHIFT);
}

void unpackClusterEntry(uint entry, out uint instanceID, out uint clusterIndex)
{
    clusterIndex = entry & ((1u << TRAV_CLUSTER_INDEX_BITS) - 1u);
    instanceID = (entry >> TRAV_CLUSTER_INSTANCE_SHIFT) & ((1u << TRAV_INSTANCE_BITS) - 1u);
}

void countDagStat(uint statSlot, uint amount)
{
#if CULL_STATS
    uint prevStat;
    debugStats.InterlockedAdd(statSlot * 4, amount, prevStat);
#endif
}

bool dagBvhEnabled(uint packedID, uint meshIndex, uint objID, meshInfo mesh, out uint2 bvhHeader)
{
    bvhHeader = uint2(0, 0);
    if(meshIndex < MAX_MESHES)
    {
        bvhHeader = dagBvh.Load2(meshIndex * 8);
    }

    bool useBvh = (packedID & 0x7) == mesh.lodNum && bvhHeader.y > 0 && objID < MAX_OBJECTS;
#if CULL_TEST
    useBvh = useBvh && (cullTestFlags & CULL_TEST_FORCE_FLAT_DAG) == 0;
#endif
    return useBvh;
}

uint enqueueNodeRange(uint instanceID, uint firstNode, uint count, bool retest, bool isPost)
{
    if(count == 0)
    {
        return 0;
    }
    if(firstNode >= MAX_DAG_BVH_NODES || count > MAX_DAG_BVH_NODES - firstNode)
    {
        countDagStat(DAGSTAT_GUARD_REJECTED, 1);
        return 0;
    }

    uint capacity = nodeQueueLimit();
    uint base;
    traversal.InterlockedAdd(TRAV_HDR_NODE_WRITE, count, base);
    uint fit = base < capacity ? min(count, capacity - base) : 0;

    uint previousPending;
    traversal.InterlockedAdd(TRAV_HDR_NODE_PENDING, fit, previousPending);
    DeviceMemoryBarrier();

    for(uint i = 0; i < fit; ++i)
    {
        traversal.Store(TRAV_NODE_QUEUE_OFFSET + (base + i) * 4, packNodeEntry(instanceID, firstNode + i, retest));
    }
    if(fit < count)
    {
        countDagStat(isPost ? DAGSTAT_P2_NODE_QUEUE_DROPPED : DAGSTAT_P1_NODE_QUEUE_DROPPED, count - fit);
    }
    return fit;
}

void appendClusterRun(uint instanceID, uint firstCluster, uint count, bool toPass2Queue)
{
    if(count == 0)
    {
        return;
    }
    uint indexLimit = 1u << TRAV_CLUSTER_INDEX_BITS;
    if(firstCluster >= indexLimit || count > indexLimit - firstCluster)
    {
        countDagStat(DAGSTAT_GUARD_REJECTED, 1);
        return;
    }

    uint queueOffset = toPass2Queue ? TRAV_P2_CLUSTER_QUEUE_OFFSET : TRAV_P1_CLUSTER_QUEUE_OFFSET;
    uint writeCursor = toPass2Queue ? TRAV_HDR_P2_CLUSTER_WRITE : TRAV_HDR_P1_CLUSTER_WRITE;
    uint capacity = clusterQueueLimit();
    uint base;
    traversal.InterlockedAdd(writeCursor, count, base);
    uint fit = base < capacity ? min(count, capacity - base) : 0;

    for(uint i = 0; i < fit; ++i)
    {
        traversal.Store(queueOffset + (base + i) * 4, packClusterEntry(instanceID, firstCluster + i));
    }
    countDagStat(toPass2Queue ? DAGSTAT_P2_CLUSTERS_EMITTED : DAGSTAT_P1_CLUSTERS_EMITTED, fit);
    if(fit < count)
    {
        countDagStat(toPass2Queue ? DAGSTAT_P2_CLUSTER_QUEUE_DROPPED : DAGSTAT_P1_CLUSTER_QUEUE_DROPPED, count - fit);
    }
}

bool deferNode(uint instanceID, uint nodeIndex)
{
    uint listIndex;
    traversal.InterlockedAdd(TRAV_HDR_DEFERRED_COUNT, 1, listIndex);
    if(listIndex >= deferredLimit())
    {
        countDagStat(DAGSTAT_P1_DEFER_LIST_FULL, 1);
        return false;
    }

    traversal.Store(TRAV_DEFERRED_OFFSET + listIndex * 4, packNodeEntry(instanceID, nodeIndex, true));
    countDagStat(DAGSTAT_P1_NODES_HZB_DEFERRED, 1);
    return true;
}

uint visitNode(uint instanceID, uint nodeIndex, bool retest, viewInfo view, bool isPost, out dagBvhNode node)
{
    node = loadDagBvhNode(nodeIndex);
    countDagStat(isPost ? DAGSTAT_P2_NODES_TESTED : DAGSTAT_P1_NODES_TESTED, 1);
    if(!dagBvhNodeVisible(node, view))
    {
        return VISIT_DONE;
    }

    bool forceDefer = false;
#if CULL_TEST
    forceDefer = !isPost && ((cullTestFlags & CULL_TEST_FORCE_NODE_DEFER) != 0 || ((cullTestFlags & CULL_TEST_FORCE_NODE_DEFER_ODD) != 0 && (nodeIndex & 1) != 0));
#endif
    if(dagNodeHzbActive() && (forceDefer || dagNodeHzbOccluded(node, view, isPost)))
    {
        if(isPost)
        {
            countDagStat(DAGSTAT_P2_NODES_HZB_CULLED, 1);
            return VISIT_DONE;
        }
        if(deferNode(instanceID, nodeIndex))
        {
            return VISIT_DONE;
        }
    }

    if(retest && isPost)
    {
        countDagStat(DAGSTAT_P2_NODES_REVIVED, 1);
    }

    if(node.leaf)
    {
        appendClusterRun(instanceID, node.a, node.count, isPost);
        return VISIT_DONE;
    }
    return VISIT_EXPAND;
}

[numthreads(TRAV_FILL_THREADS, 1, 1)]
void fillCullQueues_cs(uint3 dtid : SV_DispatchThreadID)
{
    uint i = dtid.x;
    if(i < fillDwordCount)
    {
        traversal.Store(fillByteOffset + i * 4, TRAV_NOT_READY);
    }
    if(i < zeroDwordCount)
    {
        traversal.Store(zeroByteOffset + i * 4, 0);
    }
}

void enqueueSeedNodes(uint instanceID, uint firstNode, uint count, bool retest, bool isPost)
{
    uint fit = enqueueNodeRange(instanceID, firstNode, count, retest, isPost);
    countDagStat(isPost ? DAGSTAT_P2_SEED_NODES : DAGSTAT_P1_SEED_NODES, fit);
}

void seedSubtree(uint instanceID, uint nodeIndex, bool retest, viewInfo view, bool isPost)
{
    uint depth = seedDepthLimit();
    if(depth == 0)
    {
        enqueueSeedNodes(instanceID, nodeIndex, 1, retest, isPost);
        return;
    }
    if(nodeIndex >= MAX_DAG_BVH_NODES)
    {
        countDagStat(DAGSTAT_GUARD_REJECTED, 1);
        return;
    }

    dagBvhNode node;
    if(visitNode(instanceID, nodeIndex, retest, view, isPost, node) != VISIT_EXPAND)
    {
        return;
    }
    if(depth == 1)
    {
        enqueueSeedNodes(instanceID, node.a, node.count, false, isPost);
        return;
    }
    if(node.a >= MAX_DAG_BVH_NODES || node.count > MAX_DAG_BVH_NODES - node.a)
    {
        countDagStat(DAGSTAT_GUARD_REJECTED, 1);
        return;
    }

    for(uint c = 0; c < node.count; ++c)
    {
        dagBvhNode child;
        if(visitNode(instanceID, node.a + c, false, view, isPost, child) == VISIT_EXPAND)
        {
            enqueueSeedNodes(instanceID, child.a, child.count, false, isPost);
        }
    }
}

void seedInstance(uint listIndex, bool isPost)
{
    uint entryByte = (isPost ? INSTLIST_PASS2_BASE_BYTES : INSTLIST_HEADER_BYTES) + listIndex * 4;
    uint packedEntry = instanceList.Load(entryByte);

    uint packedID = packedEntry & ((1 << 16) - 1);
    uint meshIndex = packedID >> 3;
    uint objID = packedEntry >> 16;
    if(objID >= MAX_OBJECTS || meshIndex >= MAX_MESHES)
    {
        countDagStat(DAGSTAT_GUARD_REJECTED, 1);
        return;
    }
    traversal.Store(TRAV_INSTANCE_TABLE_OFFSET + objID * 4, packedEntry);

    meshInfo mesh;
    getMeshInfo(meshIndex, mesh);

    uint2 bvhHeader;
    if(!dagBvhEnabled(packedID, meshIndex, objID, mesh, bvhHeader))
    {
        uint lodIndex = mesh.lodOffset + (packedID & 0x7);
        if(lodIndex >= MAX_MESHES_LOD)
        {
            countDagStat(DAGSTAT_GUARD_REJECTED, 1);
            return;
        }
        lodInfo lod;
        getLODInfo(lodIndex, lod);
        appendClusterRun(objID, 0, lod.clusterCount, isPost);
        return;
    }
    countDagStat(isPost ? DAGSTAT_P2_BVH_INSTANCES : DAGSTAT_P1_BVH_INSTANCES, 1);

    uint rootCount = min(bvhHeader.y, DAG_BVH_QUEUE_CAPACITY);
    if(seedDepthLimit() == 0)
    {
        enqueueSeedNodes(objID, bvhHeader.x, rootCount, false, isPost);
        return;
    }

    viewInfo view;
    getViewInfo(objID, view);
    for(uint r = 0; r < rootCount; ++r)
    {
        seedSubtree(objID, bvhHeader.x + r, false, view, isPost);
    }
}

void seedDeferredNode(uint listIndex, bool isPost)
{
    uint instanceID;
    uint nodeIndex;
    bool retest;
    unpackNodeEntry(traversal.Load(TRAV_DEFERRED_OFFSET + listIndex * 4), instanceID, nodeIndex, retest);
    if(instanceID >= MAX_OBJECTS)
    {
        countDagStat(DAGSTAT_GUARD_REJECTED, 1);
        return;
    }

    viewInfo view;
    getViewInfo(instanceID, view);
    seedSubtree(instanceID, nodeIndex, retest, view, isPost);
}

void traverseSeed_internal(uint3 dtid, bool isPost)
{
    uint instanceCount = min(instanceList.Load(isPost ? 4 : 0), MAX_CULL_INSTANCES);
    uint deferredCount = 0;
    if(isPost)
    {
        deferredCount = min(traversal.Load(TRAV_HDR_DEFERRED_COUNT), deferredLimit());
    }

    uint itemCount = instanceCount + deferredCount;
    for(uint item = dtid.x; item < itemCount; item += TRAV_SEED_GROUPS * TRAV_THREADS)
    {
        if(item < instanceCount)
        {
            seedInstance(item, isPost);
        }
        else
        {
            seedDeferredNode(item - instanceCount, isPost);
        }
    }
}

[numthreads(TRAV_THREADS, 1, 1)]
void traverseSeed_cs(uint3 dtid : SV_DispatchThreadID)
{
    traverseSeed_internal(dtid, false);
}

[numthreads(TRAV_THREADS, 1, 1)]
void traverseSeedPost_cs(uint3 dtid : SV_DispatchThreadID)
{
    traverseSeed_internal(dtid, true);
}

[numthreads(1, 1, 1)]
void initCluster_cs( uint3 groupID : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint threadID : SV_GroupIndex )
{
    for(uint i = 0; i < CULL_CLUSTER_SIZE_SLOT_COUNT; ++i)
    {
        localClusterSize.Store(i * 4, 0);
    }

    localClusterSize.Store2(CULL_CLUSTER_SIZE_RASTER_ARGS_YZ_SLOT * 4, uint2(1, 1));

    for(uint j = 0; j < CULL_DEBUG_STATS_SLOT_COUNT; ++j)
    {
        debugStats.Store(j * 4, 0);
    }

    sghState.Store4(0, uint4(0, 0, 0, 0));
    outInstanceList.Store2(0, uint2(0, 0));

    for(uint h = 0; h < TRAV_HEADER_DWORDS; ++h)
    {
        traversal.Store(h * 4, 0);
    }

#if CULL_TEST
    outDebugData.Store2(CULL_TEST_MAIN_COUNT_OFFSET, uint2(0, 0));
#endif
}


void setSideFlag(float4 pos, inout uint flag)
{
    float zValue = pos.z / pos.w;

    float2 clipCoord = pos.xy / pos.w;

    flag |= (clipCoord.x < -1.0f) ? (1 << 0) : ((clipCoord.x > 1.0f) ? (1 << 2) : (1 << 1));
    flag |= (clipCoord.y < -1.0f) ? (1 << 3) : ((clipCoord.y > 1.0f) ? (1 << 5) : (1 << 4));
    flag |= (zValue > 1.0f) ? (1 << 6) : (1 << 7);
}

bool resolveClusterEntry(uint entry, out uint instanceID, out uint clusterIndex, out uint packedID, out lodInfo lod)
{
    unpackClusterEntry(entry, instanceID, clusterIndex);
    packedID = 0;
    lod = (lodInfo)0;

    bool resolved = instanceID < MAX_OBJECTS;
    if(resolved)
    {
        packedID = traversal.Load(TRAV_INSTANCE_TABLE_OFFSET + instanceID * 4);
        uint meshIndex = (packedID & 0xFFFF) >> 3;
        resolved = meshIndex < MAX_MESHES;
        if(resolved)
        {
            meshInfo mesh;
            getMeshInfo(meshIndex, mesh);
            uint lodIndex = mesh.lodOffset + (packedID & 0x7);
            resolved = lodIndex < MAX_MESHES_LOD;
            if(resolved)
            {
                getLODInfo(lodIndex, lod);
                resolved = clusterIndex < lod.clusterCount;
            }
        }
    }

    if(!resolved)
    {
        countDagStat(DAGSTAT_GUARD_REJECTED, 1);
        clusterIndex = 0;
        lod = (lodInfo)0;
    }
    return resolved;
}

void cullClusterLane(bool valid, uint entry, bool isPost)
{
    uint instanceID = 0;
    uint clusterIndex = 0;
    uint packedID = 0;
    lodInfo lod = (lodInfo)0;
    if(valid)
    {
        valid = resolveClusterEntry(entry, instanceID, clusterIndex, packedID, lod);
    }

    {
        uint candidateCount = WaveActiveCountBits(valid);
        if (WaveIsFirstLane() && candidateCount > 0)
        {
            uint prevCandidates;
            debugStats.InterlockedAdd(CULL_STAT_CLUSTER_CANDIDATE_SLOT * 4, candidateCount, prevCandidates);
        }
    }

    uint clusterOffset = lod.clusterOffset;
    uint objID = instanceID;

    uint indexSize = 0;
    uint indexOffset = 0;

    clusterBound clusterbound;
    getClusterBound(clusterOffset + clusterIndex, clusterbound);
    float3 sphereCenter = clusterbound.sphereCenter;
    float sphereRadius = clusterbound.sphereRadius;
    float3 aabbCenter = clusterbound.aabbCenter;
    float3 aabbhExtent = clusterbound.aabbhExtent;

    bool vis = true;
    bool occludedByHZB = false;
    bool dagRejected = false;
#if CULL_TEST
    bool inRange = valid;
#endif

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

        float3 LB, right, up, forward;
        instanceBoxFrame(view, aabbLeftBottom, aabbhExtent, LB, right, up, forward);

        bool frustumTestEnabled = clusterCullEnable != 0;
#if CULL_TEST
        frustumTestEnabled = frustumTestEnabled && (cullTestFlags & CULL_TEST_NO_DAG_FRUSTUM) == 0;
#endif
        if(vis && frustumTestEnabled)
        {
            float4 startPos = mul(proj.viewProj, float4(LB, 1.0f));
            float4 debug = startPos;

            float4 deltaX = mul(proj.viewProj, float4(right, 0.0f));
            float4 deltaY = mul(proj.viewProj, float4(up, 0.0f));
            float4 deltaZ = mul(proj.viewProj, float4(forward, 0.0f));

            float2 clipCoord = startPos.xy / startPos.w;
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
            setSideFlag(startPos, sideFlag);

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

        bool frustumCulled = valid && !vis && !occludedByHZB && !dagRejected;
        uint frustumCulledCount = WaveActiveCountBits(frustumCulled);
        if (WaveIsFirstLane() && frustumCulledCount > 0)
        {
            uint prevFrustum;
            debugStats.InterlockedAdd(CULL_STAT_FRUSTUM_CULLED_SLOT * 4, frustumCulledCount, prevFrustum);
        }

        if(vis && clusterCullEnable != 0 && hzbCullEnable != 0)
        {
            float4x4 reprojMat = isPost ? proj.viewProj : proj.prevViewProj;

            float4 corners[8];
            boxCornersFromFrame(LB, right, up, forward, reprojMat, corners);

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
            debugStats.InterlockedAdd(CULL_STAT_HZB_OCCLUDED_SLOT * 4, debugOccludedCount, prevDebugOccluded);
        }
    }

    valid = valid && vis;

    if (!isPost)
    {
        uint occludedValue = occludedByHZB ? 1 : 0;
        uint occludedBeforeLane = WavePrefixSum(occludedValue);
        uint occludedTotal = WaveActiveSum(occludedValue);
        uint occludedBase = 0;
        if(WaveIsFirstLane() && occludedTotal > 0)
        {
            traversal.InterlockedAdd(TRAV_HDR_P2_CLUSTER_WRITE, occludedTotal, occludedBase);
        }
        occludedBase = WaveReadLaneFirst(occludedBase);

        uint capacity = clusterQueueLimit();
        uint slot = occludedBase + occludedBeforeLane;
        if(occludedByHZB && slot < capacity)
        {
            traversal.Store(TRAV_P2_CLUSTER_QUEUE_OFFSET + slot * 4, packClusterEntry(instanceID, clusterIndex));
        }

        if(WaveIsFirstLane() && occludedTotal > 0)
        {
            uint fit = occludedBase < capacity ? min(occludedTotal, capacity - occludedBase) : 0;
            countDagStat(DAGSTAT_P2_CLUSTERS_EMITTED, fit);
            countDagStat(DAGSTAT_P2_CLUSTER_QUEUE_DROPPED, occludedTotal - fit);
        }
    }

    uint visibleWaveCount;
    uint localIndex = waveCompactToBuffer(localClusterSize, CULL_CLUSTER_SIZE_VISIBLE_RESERVED_SLOT * 4, valid ? 1 : 0, visibleWaveCount);
    bool stored = valid && localIndex < visibleLimit();

    uint waveClusterCount;
    uint offset = waveCompactToBuffer(localClusterSize, CULL_CLUSTER_SIZE_SURVIVOR_SLOT * 4, stored ? 1 : 0, waveClusterCount);

#if CULL_TEST
    if((cullTestFlags & CULL_TEST_CAPTURE) != 0 && inRange && !dagRejected)
    {
        uint captureFlags = (stored ? CULL_TEST_FLAG_SURVIVED : 0u) | (occludedByHZB ? CULL_TEST_FLAG_HZB_OCCLUDED : 0u) | ((!vis && !occludedByHZB) ? CULL_TEST_FLAG_FRUSTUM_CULLED : 0u);
        uint captureIndex;
        outDebugData.InterlockedAdd(isPost ? CULL_TEST_POST_COUNT_OFFSET : CULL_TEST_MAIN_COUNT_OFFSET, 1, captureIndex);
        if(captureIndex < MAX_CLUSTERS)
        {
            uint captureBase = isPost ? CULL_TEST_POST_ENTRIES_OFFSET : CULL_TEST_MAIN_ENTRIES_OFFSET;
            outDebugData.Store3(captureBase + captureIndex * CULL_TEST_ENTRY_BYTES, uint3(objID, clusterOffset + clusterIndex, captureFlags));
        }
    }
#endif

    {
        uint debugSurvivorCount = WaveActiveCountBits(stored);
        if (WaveIsFirstLane() && debugSurvivorCount > 0)
        {
            uint prevDebugSurvivors;
            debugStats.InterlockedAdd(CULL_STAT_SURVIVOR_SLOT * 4, debugSurvivorCount, prevDebugSurvivors);
        }
    }

    if(stored)
    {
        clusterInfo clusters;
        getClusterInfo(clusterOffset + clusterIndex, clusters);
        indexSize = clusters.indexSize;
        indexOffset = clusters.indexOffset;

        if(offset < MAX_CLUSTERS)
        {
            outClusterArgs.Store3(offset * 4 * 3, uint3(indexOffset, indexSize, packedID));
            clusterIndirection.Store(localIndex * 4, offset);
        }
        else
        {
            countDagStat(DAGSTAT_GUARD_REJECTED, 1);
        }
    }
}

uint readyPrefix(bool ready)
{
    uint4 ballot = WaveActiveBallot(ready);
    uint prefix = 0;
    for(uint word = 0; word < 4; ++word)
    {
        uint unready = ~ballot[word];
        if(unready != 0)
        {
            prefix += firstbitlow(unready);
            break;
        }
        prefix += 32;
    }
    return min(prefix, WaveGetLaneCount());
}

void processNodeEntry(uint entry, bool isPost)
{
    uint instanceID;
    uint nodeIndex;
    bool retest;
    unpackNodeEntry(entry, instanceID, nodeIndex, retest);
    if(instanceID >= MAX_OBJECTS || nodeIndex >= MAX_DAG_BVH_NODES)
    {
        countDagStat(DAGSTAT_GUARD_REJECTED, 1);
        return;
    }

    viewInfo view;
    getViewInfo(instanceID, view);
    dagBvhNode node;
    if(visitNode(instanceID, nodeIndex, retest, view, isPost, node) == VISIT_EXPAND)
    {
        enqueueNodeRange(instanceID, node.a, node.count, false, isPost);
    }
}

void traverse_internal(uint3 groupID, bool isPost)
{
    uint nodeCap = nodeQueueLimit();
    uint clusterCap = clusterQueueLimit();
    uint nodeRangeSize = nodeBatchSize();
    uint clusterRangeSize = clusterBatchSize();
    uint clusterQueueOffset = isPost ? TRAV_P2_CLUSTER_QUEUE_OFFSET : TRAV_P1_CLUSTER_QUEUE_OFFSET;
    uint clusterWriteCursor = isPost ? TRAV_HDR_P2_CLUSTER_WRITE : TRAV_HDR_P1_CLUSTER_WRITE;
    uint clusterReadCursor = isPost ? TRAV_HDR_P2_CLUSTER_READ : TRAV_HDR_P1_CLUSTER_READ;

    bool holdsNodes = false;
    uint nodeBase = 0;
    uint nodeEnd = 0;
    bool holdsClusters = false;
    uint clusterBase = 0;
    uint clusterEnd = 0;

    uint iterations = 0;
    uint processedItems = 0;
    uint emptyPolls = 0;

    while(true)
    {
#if CULL_STATS
        ++iterations;
        if(iterations > TRAV_DEBUG_ITERATION_CAP)
        {
            if(WaveIsFirstLane())
            {
                countDagStat(isPost ? DAGSTAT_P2_ITERATION_CAP_HIT : DAGSTAT_P1_ITERATION_CAP_HIT, 1);
            }
            break;
        }
#endif
        uint lane = WaveGetLaneIndex();

        if(!holdsNodes)
        {
            uint reserved = 0;
            if(WaveIsFirstLane())
            {
                traversal.InterlockedAdd(TRAV_HDR_NODE_READ, nodeRangeSize, reserved);
            }
            nodeBase = WaveReadLaneFirst(reserved);
            nodeEnd = nodeBase + nodeRangeSize;
            holdsNodes = true;
        }

        uint nodeSlot = nodeBase + lane;
        uint nodeEntry = TRAV_NOT_READY;
        if(nodeSlot < min(nodeEnd, nodeCap))
        {
            nodeEntry = traversal.Load(TRAV_NODE_QUEUE_OFFSET + nodeSlot * 4);
        }
        uint nodePrefix = readyPrefix(nodeEntry != TRAV_NOT_READY);
        if(nodePrefix > 0)
        {
            if(lane < nodePrefix)
            {
                processNodeEntry(nodeEntry, isPost);
            }
            DeviceMemoryBarrier();
            if(WaveIsFirstLane())
            {
                uint previousPending;
                traversal.InterlockedAdd(TRAV_HDR_NODE_PENDING, 0u - nodePrefix, previousPending);
            }
            nodeBase += nodePrefix;
            holdsNodes = nodeBase < nodeEnd;
            processedItems += nodePrefix;
            continue;
        }

        if(!holdsClusters)
        {
            uint reserved = 0;
            if(WaveIsFirstLane())
            {
                traversal.InterlockedAdd(clusterReadCursor, clusterRangeSize, reserved);
            }
            clusterBase = WaveReadLaneFirst(reserved);
            clusterEnd = clusterBase + clusterRangeSize;
            holdsClusters = true;
        }

        uint clusterSlot = clusterBase + lane;
        uint clusterEntry = TRAV_NOT_READY;
        if(clusterSlot < min(clusterEnd, clusterCap))
        {
            clusterEntry = traversal.Load(clusterQueueOffset + clusterSlot * 4);
        }
        uint clusterPrefix = readyPrefix(clusterEntry != TRAV_NOT_READY);
        if(clusterPrefix > 0)
        {
            cullClusterLane(lane < clusterPrefix, clusterEntry, isPost);
            clusterBase += clusterPrefix;
            holdsClusters = clusterBase < clusterEnd;
            processedItems += clusterPrefix;
            continue;
        }

        uint pending = 0;
        if(WaveIsFirstLane())
        {
            traversal.InterlockedAdd(TRAV_HDR_NODE_PENDING, 0, pending);
        }
        pending = WaveReadLaneFirst(pending);
        DeviceMemoryBarrier();

        uint written = 0;
        uint readCursor = 0;
        if(WaveIsFirstLane())
        {
            traversal.InterlockedAdd(clusterWriteCursor, 0, written);
            traversal.InterlockedAdd(clusterReadCursor, 0, readCursor);
        }
        written = min(WaveReadLaneFirst(written), clusterCap);
        readCursor = WaveReadLaneFirst(readCursor);

        bool rangeDrained = !holdsClusters || clusterBase >= written;
        if(pending == 0 && readCursor >= written && rangeDrained)
        {
            break;
        }
        ++emptyPolls;
    }

#if CULL_STATS
    if(WaveIsFirstLane())
    {
        countDagStat(isPost ? DAGSTAT_P2_ITERATIONS : DAGSTAT_P1_ITERATIONS, iterations);
        countDagStat(isPost ? DAGSTAT_P2_ITEMS : DAGSTAT_P1_ITEMS, processedItems);
        countDagStat(isPost ? DAGSTAT_P2_EMPTY_POLLS : DAGSTAT_P1_EMPTY_POLLS, emptyPolls);
        if(processedItems > 0 && groupID.x < TRAV_MAX_GROUPS)
        {
            uint previousWork;
            traversal.InterlockedOr(TRAV_GROUP_WORK_OFFSET + groupID.x * 4, 1, previousWork);
            if(previousWork == 0)
            {
                countDagStat(isPost ? DAGSTAT_P2_GROUPS_WITH_WORK : DAGSTAT_P1_GROUPS_WITH_WORK, 1);
            }
        }
    }
#endif
}

[numthreads(TRAV_THREADS, 1, 1)]
void traverse_cs(uint3 groupID : SV_GroupID)
{
    traverse_internal(groupID, false);
}

[numthreads(TRAV_THREADS, 1, 1)]
void traversePost_cs(uint3 groupID : SV_GroupID)
{
    traverse_internal(groupID, true);
}

[numthreads(1, 1, 1)]
void writeRasterArgs_cs(uint3 groupID : SV_GroupID)
{
    uint reserved = localClusterSize.Load(CULL_CLUSTER_SIZE_VISIBLE_RESERVED_SLOT * 4);
    uint storedCount = min(reserved, visibleLimit());
    localClusterSize.Store(CULL_CLUSTER_SIZE_DRAW_COUNT_SLOT * 4, storedCount);
#if CULL_STATS
    uint previousDropped;
    debugStats.InterlockedAdd(CULL_STAT_VISIBLE_DROPPED_SLOT * 4, reserved - storedCount, previousDropped);
#endif
}

[numthreads(1, 1, 1)]
void prepPostArgs_cs(uint3 groupID : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint threadID : SV_GroupIndex)
{
    for(uint i = 0; i < CULL_STAT_PASS_SLOT_COUNT; ++i)
    {
        debugStats.Store((CULL_STAT_PASS1_SNAPSHOT_BASE_SLOT + i) * 4, debugStats.Load(i * 4));
    }
    for(uint k = 0; k < CULL_STAT_PASS_SLOT_COUNT; ++k)
    {
        debugStats.Store(k * 4, 0);
    }

    localClusterSize.Store(CULL_CLUSTER_SIZE_DRAW_COUNT_SLOT * 4, 0);
    localClusterSize.Store(CULL_CLUSTER_SIZE_VISIBLE_RESERVED_SLOT * 4, 0);
    localClusterSize.Store4(CULL_CLUSTER_SIZE_DRAW_ARGS_SLOT * 4, uint4(0, 0, 0, 0));

    traversal.Store(TRAV_HDR_NODE_WRITE, 0);
    traversal.Store(TRAV_HDR_NODE_READ, 0);
    traversal.Store(TRAV_HDR_NODE_PENDING, 0);
}

groupshared uint gsWaveCounts[2];

[numthreads(CLUSTER_THREAD_NUM, 1, 1)]
void rasterizer_cs( uint3 groupID : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint threadID : SV_GroupIndex )
{
    bool valid = true;

    uint drawCount = localClusterSize.Load(CULL_CLUSTER_SIZE_DRAW_COUNT_SLOT * 4);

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
        debugStats.InterlockedAdd(CULL_STAT_TRI_CANDIDATE_SLOT * 4, indexSize / 3, prevTriCandidates);
        uint prevTriSurvivors;
        debugStats.InterlockedAdd(CULL_STAT_TRI_SURVIVOR_SLOT * 4, indexTotal, prevTriSurvivors);
    }

    if(threadID.x == 0 && groupID.x == 0)
    {
        localClusterSize.Store4(CULL_CLUSTER_SIZE_DRAW_ARGS_SLOT * 4, uint4(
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