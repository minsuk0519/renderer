#define CLUSTER_THREAD_NUM 64

uint clusterTriangleCount(uint3 clusterRecord)
{
    return min(clusterRecord.y, CLUSTER_THREAD_NUM);
}

void getClusterTriangleClip(uint packedID, meshletHeader header, uint localTri, out float4 clip[3])
{
    uint objID, meshIndex, lod;
    decodePackedID(packedID, objID, meshIndex, lod);

    meshInfo mesh;
    getMeshInfo(meshIndex, mesh);

    viewInfo view;
    getViewInfo(objID, view);

    uint3 corners = loadMeshletTriangle(meshletTriangles, header, localTri);

    [unroll]
    for (uint i = 0; i < 3; ++i)
    {
        uint sourceVertex = loadMeshletSourceVertex(meshletVertices, header, corners[i]);

        float3 position;
        getVertex(mesh.vertexOffset + sourceVertex, position);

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
        meshletHeader header = loadMeshletHeader(meshletHeaders, clusterRecord.x);

        float4 clip[3];
        getClusterTriangleClip(clusterRecord.z, header, localTri, clip);

        visible = clusterTriangleSurvives(clip[0], clip[1], clip[2], cullEnable);
    }

    return visible;
}
