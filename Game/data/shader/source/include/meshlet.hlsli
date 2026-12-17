struct meshletHeader
{
    uint vertexOffset;
    uint triangleOffset;
    uint vertexCount;
    uint triangleCount;
};

meshletHeader loadMeshletHeader(ByteAddressBuffer headers, uint globalClusterIndex)
{
    uint4 data = headers.Load4(globalClusterIndex * 16);

    meshletHeader header;
    header.vertexOffset = data.x;
    header.triangleOffset = data.y;
    header.vertexCount = data.z;
    header.triangleCount = data.w;
    return header;
}

uint loadMeshletSourceVertex(ByteAddressBuffer vertexTable, meshletHeader header, uint localVertex)
{
    return vertexTable.Load((header.vertexOffset + localVertex) * 4);
}

uint3 loadMeshletTriangle(ByteAddressBuffer triangles, meshletHeader header, uint localTri)
{
    uint bitOffset = localTri * MESHLET_TRIANGLE_BITS;
    uint wordAddress = (header.triangleOffset + (bitOffset >> 5)) * 4;
    uint shift = bitOffset & 31u;
    uint record = triangles.Load(wordAddress) >> shift;
    if (shift + MESHLET_TRIANGLE_BITS > 32u)
    {
        record |= triangles.Load(wordAddress + 4) << (32u - shift);
    }
    record &= (1u << MESHLET_TRIANGLE_BITS) - 1u;
    uint base = record & ((1u << MESHLET_BASE_BITS) - 1u);
    uint delta1 = (record >> MESHLET_BASE_BITS) & ((1u << MESHLET_DELTA_BITS) - 1u);
    uint delta2 = (record >> (MESHLET_BASE_BITS + MESHLET_DELTA_BITS)) & ((1u << MESHLET_DELTA_BITS) - 1u);
    return uint3(base, base + delta1, base + delta2);
}
