#define CLUSTER_THREAD_NUM 64

uint clusterTriangleCount(uint3 clusterRecord)
{
    return min(clusterRecord.y / 3, CLUSTER_THREAD_NUM);
}

void getClusterTriangleClip(uint packedID, uint firstIndex, out float4 clip[3])
{
    uint objID, meshIndex, lod;
    decodePackedID(packedID, objID, meshIndex, lod);

    meshInfo mesh;
    getMeshInfo(meshIndex, mesh);

    viewInfo view;
    getViewInfo(objID, view);

    [unroll]
    for (uint i = 0; i < 3; ++i)
    {
        uint vertexIndex;
        getVertexIndex(firstIndex + i, vertexIndex);

        float3 position;
        getVertex(mesh.vertexOffset + vertexIndex, position);

        float3 worldPos = transformToWorld(view.scale, view.rotation, view.translate, position);

        clip[i] = mul(proj.viewProj, float4(worldPos, 1.0f));
    }
}

bool clusterTriangleVisible(uint3 clusterRecord, uint localTri, uint cullEnable)
{
    bool visible = false;

    [branch]
    if (localTri < clusterTriangleCount(clusterRecord))
    {
        float4 clip[3];
        getClusterTriangleClip(clusterRecord.z, clusterRecord.x + localTri * 3, clip);

        visible = clusterTriangleSurvives(clip[0], clip[1], clip[2], cullEnable);
    }

    return visible;
}
