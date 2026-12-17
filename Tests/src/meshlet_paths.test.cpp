#include "property_harness.hpp"

#include <render/buffer.hpp>
#include <render/mesh.hpp>
#include <render/meshlet.hpp>
#include <system/config.hpp>
#include <system/defines.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <compare>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <vector>

#define PATHS_FAIL(message) ::test::recordFailure(__FILE__, __LINE__, (message))

namespace
{
    using meshlet::encodeResult;
    using meshlet::meshletHeader;
    using meshlet::meshStreams;

    using triangle = std::array<uint, 3>;

    constexpr uint CLUSTER_LANES = 64;
    constexpr uint MAX_SLOTS = 32;
    constexpr uint VERTICES_PER_CLUSTER_DRAW = 3 * CLUSTER_LANES;
    constexpr uint VISID_TRI_BITS = 6;

    const std::filesystem::path SHADER_DIR = "data/shader/source";
    const std::filesystem::path VISBUFFER_SHADER = "data/shader/source/visBuffer.hlsl";
    const std::filesystem::path GBUFFER_SHADER = "data/shader/source/gbuffer.hlsl";
    const std::filesystem::path WIREFRAME_SHADER = "data/shader/source/wireframe.hlsl";
    const std::filesystem::path CULLING_INCLUDE = "data/shader/source/include/culling.hlsli";
    const std::filesystem::path MESH_SOURCE = "../Engine/src/render/mesh.cpp";

    struct byteAddressBuffer
    {
        std::vector<uint> words;

        uint load(const uint64_t byteAddress) const
        {
            const uint64_t word = byteAddress / 4;
            return word < words.size() ? words[static_cast<size_t>(word)] : 0u;
        }

        std::array<uint, 3> load3(const uint64_t byteAddress) const
        {
            return { load(byteAddress), load(byteAddress + 4), load(byteAddress + 8) };
        }
    };

    struct gpuMeshlets
    {
        byteAddressBuffer headers;
        byteAddressBuffer vertexTable;
        byteAddressBuffer triangles;
        std::vector<std::optional<std::vector<uint>>> sourceSlices;
        std::vector<std::pair<uint, uint>> lodZeroRanges;
    };

    meshletHeader loadMeshletHeaderModel(const byteAddressBuffer& headers, const uint globalClusterIndex)
    {
        meshletHeader header;
        const uint64_t base = static_cast<uint64_t>(globalClusterIndex) * 16;
        header.vertexOffset = headers.load(base);
        header.triangleOffset = headers.load(base + 4);
        header.vertexCount = headers.load(base + 8);
        header.triangleCount = headers.load(base + 12);
        return header;
    }

    uint loadMeshletSourceVertexModel(const byteAddressBuffer& vertexTable, const meshletHeader& header, const uint localVertex)
    {
        return vertexTable.load((static_cast<uint64_t>(header.vertexOffset) + localVertex) * 4);
    }

    triangle loadMeshletTriangleModel(const byteAddressBuffer& triangles, const meshletHeader& header, const uint localTri)
    {
        const uint bitOffset = localTri * meshlet::TRIANGLE_BITS;
        const uint64_t wordAddress = (static_cast<uint64_t>(header.triangleOffset) + (bitOffset >> 5)) * 4;
        const uint shift = bitOffset & 31u;
        uint record = triangles.load(wordAddress) >> shift;
        if (shift + meshlet::TRIANGLE_BITS > 32u)
        {
            record |= triangles.load(wordAddress + 4) << (32u - shift);
        }
        record &= (1u << meshlet::TRIANGLE_BITS) - 1u;
        const uint base = record & ((1u << meshlet::BASE_BITS) - 1u);
        const uint delta1 = (record >> meshlet::BASE_BITS) & ((1u << meshlet::DELTA_BITS) - 1u);
        const uint delta2 = (record >> (meshlet::BASE_BITS + meshlet::DELTA_BITS)) & ((1u << meshlet::DELTA_BITS) - 1u);
        return { base, base + delta1, base + delta2 };
    }

    triangle sourceTriangleModel(const gpuMeshlets& gpu, const meshletHeader& header, const uint localTri)
    {
        const triangle corners = loadMeshletTriangleModel(gpu.triangles, header, localTri);
        return { loadMeshletSourceVertexModel(gpu.vertexTable, header, corners[0]), loadMeshletSourceVertexModel(gpu.vertexTable, header, corners[1]), loadMeshletSourceVertexModel(gpu.vertexTable, header, corners[2]) };
    }

    uint encodeVisID(const uint clusterSlot, const uint localTri)
    {
        return ((clusterSlot & 0x3FFFFu) << VISID_TRI_BITS) | (localTri & 0x3Fu);
    }

    void decodeVisID(const uint visID, uint& clusterSlot, uint& localTri)
    {
        clusterSlot = (visID >> VISID_TRI_BITS) & 0x3FFFFu;
        localTri = visID & 0x3Fu;
    }

    bool isCyclicRotation(const triangle& original, const triangle& candidate)
    {
        for (uint r = 0; r < 3; ++r)
        {
            if (candidate[0] == original[r] && candidate[1] == original[(r + 1) % 3] && candidate[2] == original[(r + 2) % 3])
            {
                return true;
            }
        }
        return false;
    }

    std::vector<uint> generateSlice(const uint sourceVertexCount)
    {
        const int kind = *rc::gen::inRange(0, 8);
        if (kind == 0)
        {
            return { 0u, 1u, sourceVertexCount };
        }
        if (kind == 1)
        {
            return {};
        }
        const uint triangleCount = *rc::gen::inRange(1u, CLUSTER_LANES + 1u);
        const uint windowBase = *rc::gen::inRange(0u, sourceVertexCount);
        const uint windowSize = *rc::gen::oneOf(rc::gen::inRange(1u, meshlet::MAX_SPAN + 2u), rc::gen::inRange(1u, 200u));
        std::vector<uint> slice;
        for (uint i = 0; i < triangleCount * 3; ++i)
        {
            slice.push_back((windowBase + *rc::gen::inRange(0u, windowSize)) % sourceVertexCount);
        }
        return slice;
    }

    gpuMeshlets uploadMeshesModel()
    {
        gpuMeshlets gpu;
        const uint meshCount = *rc::gen::inRange(1u, 4u);
        for (uint m = 0; m < meshCount; ++m)
        {
            const uint sourceVertexCount = *rc::gen::inRange(3u, 3000u);
            meshData mesh;
            mesh.lodNum = 1;
            lodInfos lod;
            std::vector<uint> indices;
            std::vector<std::vector<uint>> lodSlices;
            const uint clusters = *rc::gen::inRange(1u, 6u);
            lod.clusterNum = clusters;
            for (uint k = 0; k < clusters; ++k)
            {
                const std::vector<uint> slice = generateSlice(sourceVertexCount);
                lod.indexSize.push_back(static_cast<uint>(slice.size()));
                indices.insert(indices.end(), slice.begin(), slice.end());
                lodSlices.push_back(slice);
            }
            mesh.lodData.push_back(lod);
            std::vector<std::vector<uint>> dagSlices;
            const uint leaves = *rc::gen::inRange(0u, 3u);
            for (uint i = 0; i < leaves; ++i)
            {
                mesh.dag.leaves.push_back(buf::meshDagLeaf{ i, *rc::gen::inRange(0u, clusters) });
            }
            const uint dagClusters = *rc::gen::inRange(0u, 3u);
            for (uint i = 0; i < dagClusters; ++i)
            {
                const std::vector<uint> slice = generateSlice(sourceVertexCount);
                buf::meshDagCluster cluster;
                cluster.indexOffset = static_cast<uint>(mesh.dag.indices.size());
                cluster.indexCount = static_cast<uint>(slice.size());
                mesh.dag.indices.insert(mesh.dag.indices.end(), slice.begin(), slice.end());
                mesh.dag.clusters.push_back(cluster);
                dagSlices.push_back(slice);
            }

            meshStreams streams;
            meshlet::encodeMeshStreams(mesh, indices, sourceVertexCount, streams);
            const uint globalClusterBase = static_cast<uint>(gpu.headers.words.size() / meshlet::HEADER_DWORDS);
            const uint vertexBase = static_cast<uint>(gpu.vertexTable.words.size());
            const uint triangleBase = static_cast<uint>(gpu.triangles.words.size());
            gpu.lodZeroRanges.push_back({ globalClusterBase, clusters });
            for (size_t i = 0; i < streams.headers.size(); ++i)
            {
                meshletHeader header = streams.headers[i];
                if (header.triangleCount != 0)
                {
                    header.vertexOffset += vertexBase;
                    header.triangleOffset += triangleBase;
                }
                else
                {
                    header = meshletHeader{};
                }
                std::array<uint, meshlet::HEADER_DWORDS> packed{};
                meshlet::packHeader(header, packed);
                gpu.headers.words.insert(gpu.headers.words.end(), packed.begin(), packed.end());

                std::optional<std::vector<uint>> source;
                if (streams.headers[i].triangleCount != 0)
                {
                    if (i < clusters)
                    {
                        source = lodSlices[i];
                    }
                    else if (i < clusters + leaves)
                    {
                        source = lodSlices[mesh.dag.leaves[i - clusters].lod0Cluster];
                    }
                    else
                    {
                        source = dagSlices[i - clusters - leaves];
                    }
                }
                gpu.sourceSlices.push_back(source);
            }
            uint vertexWords = 0;
            uint triangleWords = 0;
            meshlet::streamExtent(streams.headers, vertexWords, triangleWords);
            gpu.vertexTable.words.insert(gpu.vertexTable.words.end(), streams.vertexTable.begin(), streams.vertexTable.begin() + vertexWords);
            gpu.triangles.words.insert(gpu.triangles.words.end(), streams.triangleWords.begin(), streams.triangleWords.begin() + triangleWords);
        }
        return gpu;
    }

    struct cullOutput
    {
        byteAddressBuffer clusterArgs;
        byteAddressBuffer visibleTris;
        std::vector<uint> slotCluster;
        std::vector<uint64_t> surviveMasks;
    };

    cullOutput cullAndRasterizeModel(const gpuMeshlets& gpu)
    {
        cullOutput out;
        const uint totalClusters = static_cast<uint>(gpu.headers.words.size() / meshlet::HEADER_DWORDS);
        const uint slots = *rc::gen::inRange(1u, MAX_SLOTS);
        out.clusterArgs.words.assign(static_cast<size_t>(slots) * 3, 0u);
        out.visibleTris.words.assign(static_cast<size_t>(slots) * CLUSTER_LANES, 0xCDCDCDCDu);
        for (uint offset = 0; offset < slots; ++offset)
        {
            const uint globalClusterIndex = *rc::gen::inRange(0u, totalClusters);
            const uint packedID = *rc::gen::arbitrary<uint>();
            const meshletHeader header = loadMeshletHeaderModel(gpu.headers, globalClusterIndex);
            out.clusterArgs.words[offset * 3 + 0] = globalClusterIndex;
            out.clusterArgs.words[offset * 3 + 1] = header.triangleCount;
            out.clusterArgs.words[offset * 3 + 2] = packedID;
            out.slotCluster.push_back(globalClusterIndex);
        }
        for (uint clusterSlot = 0; clusterSlot < slots; ++clusterSlot)
        {
            const std::array<uint, 3> rec = out.clusterArgs.load3(static_cast<uint64_t>(clusterSlot) * 4 * 3);
            const uint64_t surviveMask = *rc::gen::arbitrary<uint64_t>();
            uint64_t visibleMask = 0;
            uint visibleTotal = 0;
            for (uint threadID = 0; threadID < CLUSTER_LANES; ++threadID)
            {
                const bool visible = threadID < (std::min)(rec[1], CLUSTER_LANES) && ((surviveMask >> threadID) & 1u) != 0;
                if (visible)
                {
                    out.visibleTris.words[static_cast<size_t>(clusterSlot) * CLUSTER_LANES + visibleTotal] = threadID;
                    visibleMask |= uint64_t(1) << threadID;
                    ++visibleTotal;
                }
            }
            out.clusterArgs.words[static_cast<size_t>(clusterSlot) * 3 + 1] = visibleTotal;
            out.surviveMasks.push_back(visibleMask);
        }
        return out;
    }

    struct rasterizedTriangle
    {
        uint visID = 0;
        triangle sourceVertices{};

        auto operator<=>(const rasterizedTriangle&) const = default;
    };

    std::vector<rasterizedTriangle> vertexPathModel(const gpuMeshlets& gpu, const cullOutput& cull)
    {
        std::vector<rasterizedTriangle> out;
        const uint slots = static_cast<uint>(cull.clusterArgs.words.size() / 3);
        for (uint clusterSlot = 0; clusterSlot < slots; ++clusterSlot)
        {
            const std::array<uint, 3> rec = cull.clusterArgs.load3(static_cast<uint64_t>(clusterSlot) * 12);
            for (uint vertexID = 0; vertexID < VERTICES_PER_CLUSTER_DRAW; vertexID += 3)
            {
                if (vertexID >= rec[1] * 3)
                {
                    continue;
                }
                rasterizedTriangle rasterized;
                for (uint corner = 0; corner < 3; ++corner)
                {
                    const uint id = vertexID + corner;
                    const uint localTri = cull.visibleTris.load((static_cast<uint64_t>(clusterSlot) * 64 + (id / 3)) * 4);
                    const meshletHeader header = loadMeshletHeaderModel(gpu.headers, rec[0]);
                    const triangle corners = loadMeshletTriangleModel(gpu.triangles, header, localTri);
                    rasterized.sourceVertices[corner] = loadMeshletSourceVertexModel(gpu.vertexTable, header, corners[id % 3]);
                    rasterized.visID = encodeVisID(clusterSlot, localTri);
                }
                out.push_back(rasterized);
            }
        }
        return out;
    }

    std::vector<rasterizedTriangle> meshPathModel(const gpuMeshlets& gpu, const cullOutput& cull)
    {
        std::vector<rasterizedTriangle> out;
        const uint slots = static_cast<uint>(cull.clusterArgs.words.size() / 3);
        for (uint groupID = 0; groupID < slots; ++groupID)
        {
            const uint clusterSlot = groupID;
            const std::array<uint, 3> rec = cull.clusterArgs.load3(static_cast<uint64_t>(clusterSlot) * 12);
            const uint64_t triMask = cull.surviveMasks[clusterSlot];
            const uint payloadGlobalClusterIndex = rec[0];
            const uint payloadPackedID = rec[2];
            static_cast<void>(payloadPackedID);
            const uint survivorCount = static_cast<uint>(std::popcount(triMask));
            meshletHeader header{};
            if (survivorCount > 0)
            {
                header = loadMeshletHeaderModel(gpu.headers, payloadGlobalClusterIndex);
            }
            const uint vertexCount = header.vertexCount;
            const bool meshletValid = survivorCount > 0 && vertexCount >= 1 && vertexCount <= meshlet::MAX_VERTICES;
            if (!meshletValid)
            {
                continue;
            }
            std::vector<uint> verts(vertexCount, 0xEEEEEEEEu);
            std::vector<uint> vertexWrites(vertexCount, 0u);
            for (uint threadID = 0; threadID < CLUSTER_LANES; ++threadID)
            {
                for (uint v = threadID; v < vertexCount; v += CLUSTER_LANES)
                {
                    verts[v] = loadMeshletSourceVertexModel(gpu.vertexTable, header, v);
                    ++vertexWrites[v];
                }
            }
            RC_ASSERT(std::all_of(vertexWrites.begin(), vertexWrites.end(), [](const uint writes) { return writes == 1u; }));
            std::vector<triangle> tris(survivorCount, triangle{ 0xEEEEEEEEu, 0xEEEEEEEEu, 0xEEEEEEEEu });
            std::vector<uint> visIDs(survivorCount, 0u);
            for (uint threadID = 0; threadID < CLUSTER_LANES; ++threadID)
            {
                if (((triMask >> threadID) & 1u) == 0)
                {
                    continue;
                }
                const uint outTri = static_cast<uint>(std::popcount(triMask & ((uint64_t{ 1 } << threadID) - 1u)));
                RC_ASSERT(outTri < survivorCount);
                const triangle corners = loadMeshletTriangleModel(gpu.triangles, header, threadID);
                const bool cornersValid = corners[0] < vertexCount && corners[1] < vertexCount && corners[2] < vertexCount;
                tris[outTri] = cornersValid ? corners : triangle{ 0u, 0u, 0u };
                visIDs[outTri] = encodeVisID(clusterSlot, threadID);
            }
            for (uint outTri = 0; outTri < survivorCount; ++outTri)
            {
                rasterizedTriangle rasterized;
                for (uint corner = 0; corner < 3; ++corner)
                {
                    RC_ASSERT(tris[outTri][corner] < vertexCount);
                    rasterized.sourceVertices[corner] = verts[tris[outTri][corner]];
                }
                rasterized.visID = visIDs[outTri];
                out.push_back(rasterized);
            }
        }
        return out;
    }

    triangle resolveModel(const gpuMeshlets& gpu, const cullOutput& cull, const uint visID, uint& packedID)
    {
        uint clusterSlot = 0;
        uint localTri = 0;
        decodeVisID(visID, clusterSlot, localTri);
        packedID = cull.clusterArgs.load((static_cast<uint64_t>(clusterSlot) * 3 + 2) * 4);
        const meshletHeader header = loadMeshletHeaderModel(gpu.headers, cull.clusterArgs.load(static_cast<uint64_t>(clusterSlot) * 12));
        return sourceTriangleModel(gpu, header, localTri);
    }

    std::string readText(const std::filesystem::path& path)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file)
        {
            PATHS_FAIL(std::format("cannot open {} (run Tests.exe from Game)", path.string()));
            return std::string();
        }
        return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    }

    std::string withoutComments(const std::string& text)
    {
        std::string out;
        out.reserve(text.size());
        for (size_t i = 0; i < text.size(); ++i)
        {
            if (text.compare(i, 2, "//") == 0)
            {
                while (i < text.size() && text[i] != '\n')
                {
                    ++i;
                }
                out.push_back('\n');
                continue;
            }
            if (text.compare(i, 2, "/*") == 0)
            {
                const size_t end = text.find("*/", i + 2);
                i = end == std::string::npos ? text.size() : end + 1;
                continue;
            }
            out.push_back(text[i]);
        }
        return out;
    }

    std::string withoutWhitespace(const std::string& text)
    {
        std::string out;
        out.reserve(text.size());
        for (const char c : text)
        {
            if (c != ' ' && c != '\t' && c != '\r' && c != '\n')
            {
                out.push_back(c);
            }
        }
        return out;
    }

    std::string readNormalized(const std::filesystem::path& path)
    {
        return withoutWhitespace(withoutComments(readText(path)));
    }

    std::string functionBody(const std::string& normalized, std::string_view signature)
    {
        const size_t at = normalized.find(signature);
        if (at == std::string::npos)
        {
            return std::string();
        }
        const size_t open = normalized.find('{', at);
        if (open == std::string::npos)
        {
            return std::string();
        }
        int depth = 0;
        for (size_t i = open; i < normalized.size(); ++i)
        {
            if (normalized[i] == '{')
            {
                ++depth;
            }
            else if (normalized[i] == '}')
            {
                --depth;
                if (depth == 0)
                {
                    return normalized.substr(open + 1, i - open - 1);
                }
            }
        }
        return std::string();
    }

    size_t countOccurrences(const std::string& text, std::string_view needle)
    {
        size_t count = 0;
        size_t at = text.find(needle);
        while (at != std::string::npos)
        {
            ++count;
            at = text.find(needle, at + needle.size());
        }
        return count;
    }

    std::string firstStepOutOfOrder(const std::string& body, const std::vector<std::string_view>& steps)
    {
        size_t cursor = 0;
        for (const std::string_view step : steps)
        {
            const size_t at = body.find(step, cursor);
            if (at == std::string::npos)
            {
                return std::string(step);
            }
            cursor = at + step.size();
        }
        return std::string();
    }
}

TEST(meshletPaths_p4_vertex_path_and_resolve_reproduce_the_source_triangle_of_every_visid)
{
    const auto property = [] {
        const gpuMeshlets gpu = uploadMeshesModel();
        const cullOutput cull = cullAndRasterizeModel(gpu);
        const std::vector<rasterizedTriangle> vertexPath = vertexPathModel(gpu, cull);
        for (const rasterizedTriangle& rasterized : vertexPath)
        {
            uint clusterSlot = 0;
            uint localTri = 0;
            decodeVisID(rasterized.visID, clusterSlot, localTri);
            RC_ASSERT(clusterSlot < cull.slotCluster.size());
            const uint globalClusterIndex = cull.slotCluster[clusterSlot];
            const std::optional<std::vector<uint>>& slice = gpu.sourceSlices[globalClusterIndex];
            RC_ASSERT(slice.has_value());
            RC_ASSERT(static_cast<size_t>(localTri) * 3 + 2 < slice->size());
            const triangle original = { (*slice)[localTri * 3], (*slice)[localTri * 3 + 1], (*slice)[localTri * 3 + 2] };
            RC_ASSERT(isCyclicRotation(original, rasterized.sourceVertices));
            uint packedID = 0;
            const triangle resolved = resolveModel(gpu, cull, rasterized.visID, packedID);
            RC_ASSERT(resolved == rasterized.sourceVertices);
            RC_ASSERT(packedID == cull.clusterArgs.words[static_cast<size_t>(clusterSlot) * 3 + 2]);
        }
    };
    EXPECT_PROPERTY("on real codec output rebased into global streams, every VS triangle is a rotation of its source triangle and the resolve decodes the identical corners from (slot, original localTri)", property);
}

TEST(meshletPaths_p1_vertex_and_mesh_paths_rasterize_the_same_visids_and_corners)
{
    const auto property = [] {
        const gpuMeshlets gpu = uploadMeshesModel();
        const cullOutput cull = cullAndRasterizeModel(gpu);
        std::vector<rasterizedTriangle> vertexPath = vertexPathModel(gpu, cull);
        std::vector<rasterizedTriangle> meshPath = meshPathModel(gpu, cull);
        std::sort(vertexPath.begin(), vertexPath.end());
        std::sort(meshPath.begin(), meshPath.end());
        RC_ASSERT(vertexPath == meshPath);
        RC_ASSERT(std::adjacent_find(vertexPath.begin(), vertexPath.end(), [](const rasterizedTriangle& a, const rasterizedTriangle& b) { return a.visID == b.visID; }) == vertexPath.end());
        uint64_t expectedTotal = 0;
        for (const uint64_t mask : cull.surviveMasks)
        {
            expectedTotal += static_cast<uint64_t>(std::popcount(mask));
        }
        RC_ASSERT(vertexPath.size() == expectedTotal);
    };
    EXPECT_PROPERTY("the VS path (visibleTris compaction) and the indexed MS path (each meshlet vertex slot written once, tris[outTri] = decoded local corners) emit the same multiset of (visID, source corners) and never reuse a visID", property);
}

TEST(meshletPaths_p6_zero_header_slots_rasterize_nothing_on_either_path)
{
    const auto property = [] {
        const gpuMeshlets gpu = uploadMeshesModel();
        const cullOutput cull = cullAndRasterizeModel(gpu);
        const std::vector<rasterizedTriangle> vertexPath = vertexPathModel(gpu, cull);
        const std::vector<rasterizedTriangle> meshPath = meshPathModel(gpu, cull);
        std::set<uint> emptySlots;
        for (uint slot = 0; slot < cull.slotCluster.size(); ++slot)
        {
            if (!gpu.sourceSlices[cull.slotCluster[slot]].has_value())
            {
                emptySlots.insert(slot);
                RC_ASSERT(cull.clusterArgs.words[static_cast<size_t>(slot) * 3 + 1] == 0u);
                RC_ASSERT(cull.surviveMasks[slot] == 0u);
            }
        }
        for (const std::vector<rasterizedTriangle>* path : { &vertexPath, &meshPath })
        {
            for (const rasterizedTriangle& rasterized : *path)
            {
                uint clusterSlot = 0;
                uint localTri = 0;
                decodeVisID(rasterized.visID, clusterSlot, localTri);
                RC_ASSERT(emptySlots.count(clusterSlot) == 0u);
            }
        }
    };
    EXPECT_PROPERTY("a slot whose meshlet failed to encode (zero header) has triangleCount 0 in clusterArgs and draws no triangle on the VS or MS path", property);
}

TEST(meshletPaths_p1_wireframe_draws_exactly_the_source_triangles_and_collapses_the_rest)
{
    const auto property = [] {
        const gpuMeshlets gpu = uploadMeshesModel();
        for (const auto& [clusterOffset, clusterCount] : gpu.lodZeroRanges)
        {
            for (uint clusterID = 0; clusterID < clusterCount; ++clusterID)
            {
                const meshletHeader header = loadMeshletHeaderModel(gpu.headers, clusterOffset + clusterID);
                const uint triangleVertexCount = header.triangleCount * 3;
                const std::optional<std::vector<uint>>& slice = gpu.sourceSlices[clusterOffset + clusterID];
                RC_ASSERT(slice.has_value() == (triangleVertexCount != 0));
                if (triangleVertexCount == 0)
                {
                    continue;
                }
                for (uint vertexID = 0; vertexID < VERTICES_PER_CLUSTER_DRAW; vertexID += 3)
                {
                    triangle drawn{};
                    for (uint corner = 0; corner < 3; ++corner)
                    {
                        const uint v = (std::min)(vertexID + corner, triangleVertexCount - 1);
                        const triangle corners = loadMeshletTriangleModel(gpu.triangles, header, v / 3);
                        RC_ASSERT(corners[v % 3] < header.vertexCount);
                        drawn[corner] = loadMeshletSourceVertexModel(gpu.vertexTable, header, corners[v % 3]);
                    }
                    const uint t = vertexID / 3;
                    if (t < header.triangleCount)
                    {
                        const triangle original = { (*slice)[t * 3], (*slice)[t * 3 + 1], (*slice)[t * 3 + 2] };
                        RC_ASSERT(isCyclicRotation(original, drawn));
                    }
                    else
                    {
                        RC_ASSERT(drawn[0] == drawn[1] && drawn[1] == drawn[2]);
                    }
                }
            }
        }
    };
    EXPECT_PROPERTY("wireframeMeshView_vs draws every LOD-0 meshlet triangle as a rotation of its source and collapses the instance's unused vertices to one point", property);
}

TEST(meshletPaths_textpin_vertex_resolve_gbuffer_and_wireframe_decode_through_the_meshlet_helpers)
{
    const std::string visBuffer = readNormalized(VISBUFFER_SHADER);
    const std::string gbuffer = readNormalized(GBUFFER_SHADER);
    const std::string wireframe = readNormalized(WIREFRAME_SHADER);
    if (visBuffer.empty() || gbuffer.empty() || wireframe.empty())
    {
        return;
    }

    const std::string_view vertexDecode = "uintlocalTri=visibleTris.Load((clusterSlot*64+(vertexID/3))*4);meshletHeaderheader=loadMeshletHeader(meshletHeaders,rec.x);uint3corners=loadMeshletTriangle(meshletTriangles,header,localTri);uintsourceVertex=loadMeshletSourceVertex(meshletVertices,header,corners[vertexID%3]);";
    const std::string vertexBody = functionBody(visBuffer, "visBuffer_vs(");
    const std::string gbufferBody = functionBody(gbuffer, "PSInputgbufferIndirect_vs(");
    EXPECT_EQ(countOccurrences(vertexBody, vertexDecode), static_cast<size_t>(1));
    EXPECT_EQ(countOccurrences(gbufferBody, vertexDecode), static_cast<size_t>(1));
    const std::string vertexOutOfOrder = firstStepOutOfOrder(vertexBody, {
        "uint3rec=clusterArgs.Load3(clusterSlot*12);",
        "if(vertexID<rec.y*3){",
        vertexDecode,
        "getVertex(mesh.vertexOffset+sourceVertex,position);",
        "result.prim.visID=encodeVisID(clusterSlot,localTri);",
    });
    if (!vertexOutOfOrder.empty())
    {
        PATHS_FAIL(std::format("visBuffer_vs: step '{}' is missing or out of order", vertexOutOfOrder));
    }
    const std::string gbufferOutOfOrder = firstStepOutOfOrder(gbufferBody, {
        "uintclusterSlot=clusterIndirection.Load(clusterID*4);",
        "uint3rec=clusterArgs.Load3(clusterSlot*12);",
        "if(vertexID<rec.y*3){",
        vertexDecode,
        "getVertex(vertexOffset+sourceVertex,position);",
        "getNormal(vertexOffset+sourceVertex,normal);",
        "result.visID=encodeVisID(clusterSlot,localTri);",
        "result.output=float4(clusterSlot,meshIndex,objID,sourceVertex);",
    });
    if (!gbufferOutOfOrder.empty())
    {
        PATHS_FAIL(std::format("gbufferIndirect_vs: step '{}' is missing or out of order", gbufferOutOfOrder));
    }

    const std::string resolveBody = functionBody(visBuffer, "fetchGbufferTriangle(");
    const std::string resolveOutOfOrder = firstStepOutOfOrder(resolveBody, {
        "meshletHeaderheader=loadMeshletHeader(meshletHeaders,clusterArgs.Load(clusterSlot*12));",
        "uint3corners=loadMeshletTriangle(meshletTriangles,header,localTri);",
        "uintsourceVertex=loadMeshletSourceVertex(meshletVertices,header,corners[c]);",
        "mesh.vertexOffset+sourceVertex",
        "float3worldPos=transformToWorld(view.scale,view.rotation,view.translate,localPos);",
        "tri.clipPos[c]=mul(proj.viewProj,float4(worldPos,1.0f));",
    });
    if (!resolveOutOfOrder.empty())
    {
        PATHS_FAIL(std::format("fetchGbufferTriangle: step '{}' is missing or out of order", resolveOutOfOrder));
    }

    const std::string wireframeBody = functionBody(wireframe, "PSInputwireframeMeshView_vs(");
    const std::string wireframeOutOfOrder = firstStepOutOfOrder(wireframeBody, {
        "meshletHeaderheader=loadMeshletHeader(meshletHeaders,lod.clusterOffset+clusterID);",
        "uinttriangleVertexCount=header.triangleCount*3;",
        "if(triangleVertexCount==0){result.position=float4(0.0f,0.0f,0.0f,0.0f);returnresult;}",
        "uintv=min(vertexID,triangleVertexCount-1);",
        "uint3corners=loadMeshletTriangle(meshletTriangles,header,v/3);",
        "uintsourceVertex=loadMeshletSourceVertex(meshletVertices,header,corners[v%3]);",
        "getVertex(vertexOffset+sourceVertex,position);",
    });
    if (!wireframeOutOfOrder.empty())
    {
        PATHS_FAIL(std::format("wireframeMeshView_vs: step '{}' is missing or out of order", wireframeOutOfOrder));
    }
}

TEST(meshletPaths_textpin_meshlet_buffers_bind_to_their_registers_once)
{
    const std::string globals = readNormalized("data/shader/source/include/globalbuffers.hlsli");
    if (globals.empty())
    {
        return;
    }
    EXPECT_EQ(countOccurrences(globals, "ByteAddressBuffermeshletTriangles:register(t62);"), static_cast<size_t>(1));
    EXPECT_EQ(countOccurrences(globals, "ByteAddressBuffermeshletHeaders:register(t59);"), static_cast<size_t>(1));
    EXPECT_EQ(countOccurrences(globals, "ByteAddressBuffermeshletVertices:register(t53);"), static_cast<size_t>(1));
    EXPECT_EQ(countOccurrences(globals, "register(t62)"), static_cast<size_t>(1));
    EXPECT_EQ(countOccurrences(globals, "register(t59)"), static_cast<size_t>(1));
    EXPECT_EQ(countOccurrences(globals, "register(t53)"), static_cast<size_t>(1));
}

TEST(meshletPaths_invariant_no_shader_reads_the_removed_index_path)
{
    std::error_code error;
    size_t scanned = 0;
    const std::vector<std::string_view> removed = { "getVertexIndex", "indexOffset", "triStart", "visResolveMeshPath", "UIB", "getClusterInfo", "cmdBuffer", "genTerrainIndex", "unified_cs", "genCmdBuf" };
    for (const std::filesystem::directory_entry& entry : std::filesystem::recursive_directory_iterator(SHADER_DIR, error))
    {
        const std::filesystem::path extension = entry.path().extension();
        if (!entry.is_regular_file() || (extension != ".hlsl" && extension != ".hlsli"))
        {
            continue;
        }
        ++scanned;
        const std::string code = withoutComments(readText(entry.path()));
        for (const std::string_view identifier : removed)
        {
            if (code.find(identifier) != std::string::npos)
            {
                PATHS_FAIL(std::format("{} still references the removed '{}'", entry.path().string(), identifier));
            }
        }
    }
    EXPECT_FALSE(static_cast<bool>(error));
    EXPECT_TRUE(scanned >= 10);
    EXPECT_FALSE(std::filesystem::exists(std::filesystem::path(SHADER_DIR) / "cmdBuffer.hlsl"));
    EXPECT_FALSE(std::filesystem::exists(std::filesystem::path(SHADER_DIR) / "unified.hlsl"));
}

TEST(meshletPaths_textpin_terrain_is_encoded_on_the_cpu_from_the_grid)
{
    const std::string meshSource = readNormalized(MESH_SOURCE);
    if (meshSource.empty())
    {
        return;
    }
    const std::string body = functionBody(meshSource, "meshData*setUpTerrain()");
    const std::string outOfOrder = firstStepOutOfOrder(body, {
        "conststd::vector<uint>indices=terrainGridIndices();",
        "meshlet::encodeMeshStreams(*newMeshData,indices,TERRAIN_GRID_VERTICES*TERRAIN_GRID_VERTICES,newMeshData->meshlets);",
        "meshes[MESH_TERRAIN]=newData;",
    });
    if (!outOfOrder.empty())
    {
        PATHS_FAIL(std::format("setUpTerrain: step '{}' is missing or out of order", outOfOrder));
    }
}
