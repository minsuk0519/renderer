#include "include\common.hlsli"

struct PSInput
{
	float4 position : SV_POSITION;
};

PSInput wireframeAABB_vs(float3 position : VPOSITION, float3 size : IAABB_SIZE, float3 offset : IAABB_OFFSET)
{
    PSInput result;

    float x = position.x * size.x + offset.x;
    float y = position.y * size.y + offset.y;
    float z = position.z * size.z + offset.z;
    float4 worldPos = float4(x, y, z, 1.0);
    //float4 worldPos = mul(objs[objID].objectMat, float4(position, 1.0));
    result.position = mul(proj.viewProj, worldPos);

    return result;
}

float4 wireframeAABB_ps(PSInput input) : SV_TARGET
{	
    return float4(1.0f, 0.0f, 0.0f, 1.0f);
}

cbuffer cb_wireframeMeshID : register(b0)
{
    uint meshIndex;
};

PSInput wireframeMeshView_vs(uint vertexID : SV_VertexID, uint clusterID : SV_InstanceID)
{
    PSInput result;

    meshInfo mesh;
    getMeshInfo(meshIndex, mesh);

    lodInfo lod;
    getLODInfo(mesh.lodOffset, lod);

    meshletHeader header = loadMeshletHeader(meshletHeaders, lod.clusterOffset + clusterID);
    uint triangleVertexCount = header.triangleCount * 3;
    if (triangleVertexCount == 0)
    {
        result.position = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return result;
    }

    uint vertexOffset = mesh.vertexOffset;

    uint v = min(vertexID, triangleVertexCount - 1);
    uint3 corners = loadMeshletTriangle(meshletTriangles, header, v / 3);
    uint sourceVertex = loadMeshletSourceVertex(meshletVertices, header, corners[v % 3]);

    float3 position;
    getVertex(vertexOffset + sourceVertex, position);

    //this is tricks, we will use camPos as aabb size
    float3 pos = float3(position.x / proj.camPos.x, position.y / proj.camPos.y, position.z / proj.camPos.z);
    float4 worldPos = float4(pos, 1.0);
    result.position = mul(proj.viewProj, worldPos);
    return result;
}

float wireframeSingleChannel_ps(PSInput input) : SV_TARGET
{	
    return 1.0f;
}