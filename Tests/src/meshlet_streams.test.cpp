#include "property_harness.hpp"

#include <render/buffer.hpp>
#include <render/mesh.hpp>
#include <render/meshlet.hpp>
#include <system/config.hpp>
#include <system/defines.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <numeric>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#define STREAMS_FAIL(message) ::test::recordFailure(__FILE__, __LINE__, (message))

namespace
{
    using meshlet::encodedMeshlet;
    using meshlet::encodeResult;
    using meshlet::meshletHeader;
    using meshlet::meshStreams;

    using triangle = std::array<uint, 3>;

    constexpr uint LOCKED_TRIANGLES = 64;
    constexpr uint TERRAIN_SQUARES = 512;
    constexpr uint TERRAIN_VERTICES = 513;
    constexpr uint TERRAIN_CLUSTER_INDICES = 192;
    constexpr uint TERRAIN_CLUSTERS = TERRAIN_SQUARES * TERRAIN_SQUARES * 6 / TERRAIN_CLUSTER_INDICES;

    const std::filesystem::path HELPER_SHADER = "data/shader/source/include/helper.hlsli";
    const std::filesystem::path TERRAIN_SHADER = "data/shader/source/terrain.hlsl";
    const std::filesystem::path SHADER_MANIFEST = "data/shader.json";

    uint wordsFor(const uint triangleCount)
    {
        return (triangleCount + 1u) / 2u;
    }

    struct meshCase
    {
        meshData mesh;
        std::vector<uint> indices;
        uint sourceVertexCount = 0;
    };

    std::vector<uint> validClusterIndices(const uint triangleCount, const uint sourceVertexCount)
    {
        std::vector<uint> indices;
        indices.reserve(static_cast<size_t>(triangleCount) * 3u);
        const uint windowBase = *rc::gen::inRange(0u, sourceVertexCount);
        const uint windowSize = *rc::gen::inRange(1u, 200u);
        for (uint i = 0; i < triangleCount * 3u; ++i)
        {
            const uint offset = *rc::gen::inRange(0u, windowSize);
            indices.push_back((windowBase + offset) % sourceVertexCount);
        }
        return indices;
    }

    std::vector<uint> anyClusterIndices(const uint sourceVertexCount)
    {
        const int kind = *rc::gen::inRange(0, 10);
        if (kind == 0)
        {
            return {};
        }
        if (kind == 1)
        {
            const uint count = *rc::gen::inRange(1u, 200u);
            std::vector<uint> ragged = validClusterIndices((count + 2u) / 3u, sourceVertexCount);
            ragged.resize(count % 3u == 0 ? count + 1u : count, 0u);
            return ragged;
        }
        if (kind == 2)
        {
            return validClusterIndices(*rc::gen::inRange(LOCKED_TRIANGLES + 1u, LOCKED_TRIANGLES + 4u), sourceVertexCount);
        }
        if (kind == 3)
        {
            std::vector<uint> outOfRange = validClusterIndices(*rc::gen::inRange(1u, LOCKED_TRIANGLES + 1u), sourceVertexCount);
            outOfRange[*rc::gen::inRange<size_t>(0, outOfRange.size())] = sourceVertexCount + *rc::gen::inRange(0u, 5u);
            return outOfRange;
        }
        return validClusterIndices(*rc::gen::inRange(1u, LOCKED_TRIANGLES + 1u), sourceVertexCount);
    }

    meshCase generateMeshCase()
    {
        meshCase result;
        result.sourceVertexCount = *rc::gen::inRange(1u, 4000u);
        const uint lodLevels = *rc::gen::inRange(0u, 4u);
        for (uint j = 0; j < lodLevels; ++j)
        {
            lodInfos lod;
            const uint clusters = *rc::gen::inRange(0u, 6u);
            lod.clusterNum = clusters;
            for (uint k = 0; k < clusters; ++k)
            {
                const std::vector<uint> slice = anyClusterIndices(result.sourceVertexCount);
                lod.indexSize.push_back(static_cast<uint>(slice.size()));
                result.indices.insert(result.indices.end(), slice.begin(), slice.end());
                lod.totalIndicesCount += static_cast<uint>(slice.size());
            }
            if (*rc::gen::inRange(0, 8) == 0)
            {
                lod.clusterNum += *rc::gen::inRange(1u, 3u);
            }
            result.mesh.lodData.push_back(lod);
        }
        const int lodNumKind = *rc::gen::inRange(0, 6);
        result.mesh.lodNum = lodNumKind == 0 ? 0u : (lodNumKind == 1 ? lodLevels + *rc::gen::inRange(1u, 3u) : lodLevels);
        if (*rc::gen::inRange(0, 6) == 0)
        {
            result.indices.resize(*rc::gen::inRange<size_t>(0, result.indices.size() + 1));
        }

        const uint lodZeroClusters = result.mesh.lodData.empty() ? 0u : result.mesh.lodData[0].clusterNum;
        const uint leafCount = *rc::gen::inRange(0u, 6u);
        for (uint i = 0; i < leafCount; ++i)
        {
            buf::meshDagLeaf leaf;
            leaf.group = i;
            leaf.lod0Cluster = *rc::gen::inRange(0, 6) == 0 ? *rc::gen::arbitrary<uint>() : *rc::gen::inRange(0u, lodZeroClusters + 2u);
            result.mesh.dag.leaves.push_back(leaf);
        }
        const uint dagClusters = *rc::gen::inRange(0u, 6u);
        for (uint i = 0; i < dagClusters; ++i)
        {
            const std::vector<uint> slice = anyClusterIndices(result.sourceVertexCount);
            buf::meshDagCluster cluster;
            cluster.group = i;
            cluster.indexOffset = static_cast<uint>(result.mesh.dag.indices.size());
            cluster.indexCount = static_cast<uint>(slice.size());
            result.mesh.dag.indices.insert(result.mesh.dag.indices.end(), slice.begin(), slice.end());
            const int hostile = *rc::gen::inRange(0, 10);
            if (hostile == 0)
            {
                cluster.indexOffset = *rc::gen::arbitrary<uint>();
            }
            else if (hostile == 1)
            {
                cluster.indexCount = *rc::gen::arbitrary<uint>();
            }
            result.mesh.dag.clusters.push_back(cluster);
        }
        return result;
    }

    meshStreams referenceStreams(const meshData& mesh, const std::span<const uint> indices, const uint sourceVertexCount)
    {
        meshStreams out;
        out.sourceIndexCount = static_cast<uint>(indices.size());
        const auto append = [&](const std::span<const uint> slice, const bool inRange)
        {
            meshletHeader header;
            encodedMeshlet encoded;
            if (inRange && meshlet::encodeMeshlet(slice, sourceVertexCount, encoded) == encodeResult::ok)
            {
                header.vertexOffset = static_cast<uint>(out.vertexTable.size());
                header.triangleOffset = static_cast<uint>(out.triangleWords.size());
                header.vertexCount = static_cast<uint>(encoded.vertexTable.size());
                header.triangleCount = encoded.triangleCount;
                out.vertexTable.insert(out.vertexTable.end(), encoded.vertexTable.begin(), encoded.vertexTable.end());
                out.triangleWords.insert(out.triangleWords.end(), encoded.triangleWords.begin(), encoded.triangleWords.end());
            }
            else
            {
                ++out.failedClusters;
            }
            out.headers.push_back(header);
        };

        const size_t lodCount = (std::min)(static_cast<size_t>(mesh.lodNum), mesh.lodData.size());
        uint64_t offset = 0;
        for (size_t j = 0; j < lodCount; ++j)
        {
            const lodInfos& lod = mesh.lodData[j];
            for (uint k = 0; k < lod.clusterNum; ++k)
            {
                const uint64_t count = k < lod.indexSize.size() ? lod.indexSize[k] : 0u;
                const bool inRange = offset + count <= indices.size();
                append(inRange ? indices.subspan(static_cast<size_t>(offset), static_cast<size_t>(count)) : std::span<const uint>(), inRange);
                offset += count;
            }
        }
        const uint64_t lodZeroClusters = lodCount > 0 ? mesh.lodData[0].clusterNum : 0u;
        for (const buf::meshDagLeaf& leaf : mesh.dag.leaves)
        {
            if (leaf.lod0Cluster < lodZeroClusters && leaf.lod0Cluster < out.headers.size())
            {
                out.headers.push_back(out.headers[leaf.lod0Cluster]);
            }
            else
            {
                ++out.failedClusters;
                out.headers.push_back(meshletHeader{});
            }
        }
        const std::span<const uint> dagIndices(mesh.dag.indices);
        for (const buf::meshDagCluster& cluster : mesh.dag.clusters)
        {
            const bool inRange = static_cast<uint64_t>(cluster.indexOffset) + cluster.indexCount <= dagIndices.size();
            append(inRange ? dagIndices.subspan(cluster.indexOffset, cluster.indexCount) : std::span<const uint>(), inRange);
        }
        return out;
    }

    std::string streamsDifference(const meshStreams& actual, const meshStreams& expected)
    {
        if (actual.headers.size() != expected.headers.size())
        {
            return std::format("header count {} != {}", actual.headers.size(), expected.headers.size());
        }
        for (size_t i = 0; i < actual.headers.size(); ++i)
        {
            const meshletHeader& a = actual.headers[i];
            const meshletHeader& e = expected.headers[i];
            if (!(a == e))
            {
                return std::format("header {} is ({}, {}, {}, {}) but expected ({}, {}, {}, {})", i, a.vertexOffset, a.triangleOffset, a.vertexCount, a.triangleCount, e.vertexOffset, e.triangleOffset, e.vertexCount, e.triangleCount);
            }
        }
        if (actual.vertexTable != expected.vertexTable)
        {
            return std::format("vertex table differs ({} vs {} entries)", actual.vertexTable.size(), expected.vertexTable.size());
        }
        if (actual.triangleWords != expected.triangleWords)
        {
            return std::format("triangle words differ ({} vs {} words)", actual.triangleWords.size(), expected.triangleWords.size());
        }
        if (actual.sourceIndexCount != expected.sourceIndexCount)
        {
            return std::format("sourceIndexCount {} != {}", actual.sourceIndexCount, expected.sourceIndexCount);
        }
        if (actual.failedClusters != expected.failedClusters)
        {
            return std::format("failedClusters {} != {}", actual.failedClusters, expected.failedClusters);
        }
        return std::string();
    }

    meshStreams encodeStreams(const meshCase& input)
    {
        meshStreams out;
        meshlet::encodeMeshStreams(input.mesh, input.indices, input.sourceVertexCount, out);
        return out;
    }

    bool isZero(const meshletHeader& header)
    {
        return header == meshletHeader{};
    }

    encodedMeshlet blockOf(const meshStreams& streams, const meshletHeader& header)
    {
        encodedMeshlet block;
        block.triangleCount = header.triangleCount;
        if (static_cast<uint64_t>(header.vertexOffset) + header.vertexCount <= streams.vertexTable.size())
        {
            block.vertexTable.assign(streams.vertexTable.begin() + header.vertexOffset, streams.vertexTable.begin() + header.vertexOffset + header.vertexCount);
        }
        const uint words = wordsFor(header.triangleCount);
        if (static_cast<uint64_t>(header.triangleOffset) + words <= streams.triangleWords.size())
        {
            block.triangleWords.assign(streams.triangleWords.begin() + header.triangleOffset, streams.triangleWords.begin() + header.triangleOffset + words);
        }
        return block;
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

    std::string sliceRoundTripViolation(const meshStreams& streams, const meshletHeader& header, const std::span<const uint> slice)
    {
        std::vector<uint> decoded;
        if (!meshlet::decodeMeshlet(blockOf(streams, header), decoded))
        {
            return "slot does not decode";
        }
        if (decoded.size() != slice.size())
        {
            return std::format("decoded {} indices from a {}-index slice", decoded.size(), slice.size());
        }
        for (size_t t = 0; t * 3 < slice.size(); ++t)
        {
            const triangle original = { slice[t * 3], slice[t * 3 + 1], slice[t * 3 + 2] };
            const triangle candidate = { decoded[t * 3], decoded[t * 3 + 1], decoded[t * 3 + 2] };
            if (!isCyclicRotation(original, candidate))
            {
                return std::format("triangle {} decodes to ({}, {}, {}) from ({}, {}, {})", t, candidate[0], candidate[1], candidate[2], original[0], original[1], original[2]);
            }
        }
        return std::string();
    }

    std::vector<std::span<const uint>> lodSlices(const meshCase& input)
    {
        std::vector<std::span<const uint>> slices;
        const std::span<const uint> all(input.indices);
        const size_t lodCount = (std::min)(static_cast<size_t>(input.mesh.lodNum), input.mesh.lodData.size());
        uint64_t offset = 0;
        for (size_t j = 0; j < lodCount; ++j)
        {
            const lodInfos& lod = input.mesh.lodData[j];
            for (uint k = 0; k < lod.clusterNum; ++k)
            {
                const uint64_t count = k < lod.indexSize.size() ? lod.indexSize[k] : 0u;
                slices.push_back(offset + count <= all.size() ? all.subspan(static_cast<size_t>(offset), static_cast<size_t>(count)) : std::span<const uint>());
                offset += count;
            }
        }
        return slices;
    }

    std::string readText(const std::filesystem::path& path)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file)
        {
            STREAMS_FAIL(std::format("cannot open {} (run Tests.exe from Game)", path.string()));
            return std::string();
        }
        return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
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

    std::vector<uint> legacyTerrainIndexShaderModel()
    {
        constexpr uint THREADS_X = 8;
        constexpr uint THREADS_Y = 8;
        constexpr uint NOISE_WIDTH = 513;
        std::vector<uint> indexOut(static_cast<size_t>(TERRAIN_SQUARES) * TERRAIN_SQUARES * 6, 0xFFFFFFFFu);
        for (uint groupY = 0; groupY < 64; ++groupY)
        {
            for (uint groupX = 0; groupX < 64; ++groupX)
            {
                for (uint gtidY = 0; gtidY < THREADS_Y; ++gtidY)
                {
                    for (uint gtidX = 0; gtidX < THREADS_X; ++gtidX)
                    {
                        const uint squareIndex = gtidX + gtidY * THREADS_X + THREADS_X * THREADS_Y * groupX + groupY * (NOISE_WIDTH - 1) * THREADS_Y;
                        const uint baseU = groupX * THREADS_X + gtidX;
                        const uint baseV = groupY * THREADS_Y + gtidY;
                        const uint index = baseU + baseV * NOISE_WIDTH;
                        const uint indexBottomRight = (baseU + 1) + (baseV + 1) * NOISE_WIDTH;
                        const uint indexBottomLeft = baseU + (baseV + 1) * NOISE_WIDTH;
                        const uint indexTopRight = (baseU + 1) + baseV * NOISE_WIDTH;
                        const size_t first = static_cast<size_t>(squareIndex) * 6;
                        indexOut[first + 0] = index;
                        indexOut[first + 1] = indexBottomLeft;
                        indexOut[first + 2] = indexTopRight;
                        indexOut[first + 3] = indexTopRight;
                        indexOut[first + 4] = indexBottomLeft;
                        indexOut[first + 5] = indexBottomRight;
                    }
                }
            }
        }
        return indexOut;
    }

    int64_t signedArea2(const std::vector<uint>& indices, const size_t t)
    {
        const auto uOf = [](const uint vertex) { return static_cast<int64_t>(vertex % TERRAIN_VERTICES); };
        const auto vOf = [](const uint vertex) { return static_cast<int64_t>(vertex / TERRAIN_VERTICES); };
        const uint a = indices[t * 3];
        const uint b = indices[t * 3 + 1];
        const uint c = indices[t * 3 + 2];
        return (uOf(b) - uOf(a)) * (vOf(c) - vOf(a)) - (vOf(b) - vOf(a)) * (uOf(c) - uOf(a));
    }
}

TEST(meshletStreams_p1_differential_matches_independent_model_with_64bit_offsets)
{
    const auto property = [] {
        const meshCase input = generateMeshCase();
        const meshStreams actual = encodeStreams(input);
        const std::string difference = streamsDifference(actual, referenceStreams(input.mesh, input.indices, input.sourceVertexCount));
        if (!difference.empty())
        {
            RC_FAIL(difference);
        }
    };
    EXPECT_PROPERTY("encodeMeshStreams equals the slot-order model (LOD clusters, then leaves copying LOD-0, then DAG clusters) byte for byte", property);
}

TEST(meshletStreams_p1_invariant_ranges_counts_extent_and_failure_tally)
{
    const auto property = [] {
        const meshCase input = generateMeshCase();
        const meshStreams streams = encodeStreams(input);
        const size_t lodCount = (std::min)(static_cast<size_t>(input.mesh.lodNum), input.mesh.lodData.size());
        size_t lodClusters = 0;
        for (size_t j = 0; j < lodCount; ++j)
        {
            lodClusters += input.mesh.lodData[j].clusterNum;
        }
        RC_ASSERT(streams.headers.size() == lodClusters + input.mesh.dag.leaves.size() + input.mesh.dag.clusters.size());
        RC_ASSERT(streams.sourceIndexCount == input.indices.size());

        uint expectedFailures = 0;
        uint64_t triangleSum = 0;
        uint nextVertex = 0;
        uint nextWord = 0;
        for (size_t i = 0; i < streams.headers.size(); ++i)
        {
            const meshletHeader& header = streams.headers[i];
            RC_ASSERT(static_cast<uint64_t>(header.vertexOffset) + header.vertexCount <= streams.vertexTable.size());
            RC_ASSERT(static_cast<uint64_t>(header.triangleOffset) + wordsFor(header.triangleCount) <= streams.triangleWords.size());
            const bool isLeaf = i >= lodClusters && i < lodClusters + input.mesh.dag.leaves.size();
            if (isLeaf)
            {
                const uint lod0Cluster = input.mesh.dag.leaves[i - lodClusters].lod0Cluster;
                const uint lodZeroClusters = lodCount > 0 ? input.mesh.lodData[0].clusterNum : 0u;
                if (lod0Cluster >= lodZeroClusters || lod0Cluster >= lodClusters)
                {
                    RC_ASSERT(isZero(header));
                    ++expectedFailures;
                }
                else
                {
                    RC_ASSERT(header == streams.headers[lod0Cluster]);
                }
                continue;
            }
            if (isZero(header))
            {
                ++expectedFailures;
                continue;
            }
            RC_ASSERT(header.triangleCount >= 1u && header.triangleCount <= LOCKED_TRIANGLES);
            RC_ASSERT(header.vertexCount >= 1u && header.vertexCount <= 3u * header.triangleCount);
            RC_ASSERT(header.vertexOffset == nextVertex);
            RC_ASSERT(header.triangleOffset == nextWord);
            nextVertex += header.vertexCount;
            nextWord += wordsFor(header.triangleCount);
            triangleSum += header.triangleCount;
            const std::string problem = meshlet::validateMeshlet(blockOf(streams, header));
            if (!problem.empty())
            {
                RC_FAIL(std::format("slot {}: {}", i, problem));
            }
            for (size_t v = header.vertexOffset; v < header.vertexOffset + header.vertexCount; ++v)
            {
                RC_ASSERT(streams.vertexTable[v] < input.sourceVertexCount);
            }
        }
        RC_ASSERT(nextVertex == streams.vertexTable.size());
        RC_ASSERT(nextWord == streams.triangleWords.size());
        RC_ASSERT(streams.failedClusters == expectedFailures);
        RC_ASSERT(streams.vertexTable.size() <= 3u * triangleSum);

        uint vertexWords = 0xDEADu;
        uint triangleWords = 0xBEEFu;
        meshlet::streamExtent(streams.headers, vertexWords, triangleWords);
        RC_ASSERT(vertexWords == streams.vertexTable.size());
        RC_ASSERT(triangleWords == streams.triangleWords.size());
    };
    EXPECT_PROPERTY("every header lies inside the streams, encoded blocks tile the streams in slot order, failedClusters counts exactly the zero slots plus bad leaves, and streamExtent of all headers equals the stream sizes", property);
}

TEST(meshletStreams_p4_roundtrip_every_slot_decodes_to_rotations_of_its_source_slice)
{
    const auto property = [] {
        const meshCase input = generateMeshCase();
        const meshStreams streams = encodeStreams(input);
        const std::vector<std::span<const uint>> slices = lodSlices(input);
        for (size_t i = 0; i < slices.size(); ++i)
        {
            if (isZero(streams.headers[i]))
            {
                continue;
            }
            const std::string violation = sliceRoundTripViolation(streams, streams.headers[i], slices[i]);
            if (!violation.empty())
            {
                RC_FAIL(std::format("LOD slot {}: {}", i, violation));
            }
        }
        const size_t dagBase = slices.size() + input.mesh.dag.leaves.size();
        for (size_t c = 0; c < input.mesh.dag.clusters.size(); ++c)
        {
            const meshletHeader& header = streams.headers[dagBase + c];
            if (isZero(header))
            {
                continue;
            }
            const buf::meshDagCluster& cluster = input.mesh.dag.clusters[c];
            const std::span<const uint> slice = std::span<const uint>(input.mesh.dag.indices).subspan(cluster.indexOffset, cluster.indexCount);
            const std::string violation = sliceRoundTripViolation(streams, header, slice);
            if (!violation.empty())
            {
                RC_FAIL(std::format("DAG cluster {}: {}", c, violation));
            }
        }
    };
    EXPECT_PROPERTY("every non-zero LOD and DAG slot decodes, through its header, to per-triangle cyclic rotations of exactly its source slice", property);
}

TEST(meshletStreams_p3_idempotent_and_clears_a_dirty_output)
{
    const auto property = [] {
        const meshCase input = generateMeshCase();
        const meshStreams first = encodeStreams(input);
        meshStreams dirty;
        dirty.headers.assign(7, meshletHeader{ 1, 2, 3, 4 });
        dirty.vertexTable.assign(33, 9u);
        dirty.triangleWords.assign(5, 0xFFFFFFFFu);
        dirty.sourceIndexCount = 1234;
        dirty.failedClusters = 99;
        meshlet::encodeMeshStreams(input.mesh, input.indices, input.sourceVertexCount, dirty);
        const std::string dirtyDifference = streamsDifference(dirty, first);
        if (!dirtyDifference.empty())
        {
            RC_FAIL(std::format("encoding into a dirty output: {}", dirtyDifference));
        }
        meshlet::encodeMeshStreams(input.mesh, input.indices, input.sourceVertexCount, dirty);
        const std::string againDifference = streamsDifference(dirty, first);
        if (!againDifference.empty())
        {
            RC_FAIL(std::format("encoding twice: {}", againDifference));
        }
    };
    EXPECT_PROPERTY("encodeMeshStreams replaces its output: re-encoding into a dirty or already-filled output gives the same streams", property);
}

TEST(meshletStreams_p2_metamorphic_injective_relabel_keeps_headers_and_words)
{
    const auto property = [] {
        const meshCase input = generateMeshCase();
        const uint shift = *rc::gen::inRange(1u, 1u << 20);
        meshCase shifted = input;
        shifted.sourceVertexCount = input.sourceVertexCount + shift;
        for (uint& index : shifted.indices)
        {
            index += shift;
        }
        for (uint& index : shifted.mesh.dag.indices)
        {
            index += shift;
        }
        const meshStreams base = encodeStreams(input);
        const meshStreams moved = encodeStreams(shifted);
        RC_ASSERT(moved.headers.size() == base.headers.size());
        RC_ASSERT(moved.triangleWords == base.triangleWords);
        RC_ASSERT(moved.failedClusters == base.failedClusters);
        for (size_t i = 0; i < base.headers.size(); ++i)
        {
            RC_ASSERT(moved.headers[i] == base.headers[i]);
        }
        RC_ASSERT(moved.vertexTable.size() == base.vertexTable.size());
        for (size_t v = 0; v < base.vertexTable.size(); ++v)
        {
            RC_ASSERT(moved.vertexTable[v] == base.vertexTable[v] + shift);
        }
    };
    EXPECT_PROPERTY("adding a constant to every source index and to the source vertex count shifts only the vertex table", property);
}

TEST(meshletStreams_p2_metamorphic_appending_a_cluster_extends_a_prefix)
{
    const auto property = [] {
        meshCase input = generateMeshCase();
        input.mesh.dag = buf::meshDag{};
        if (input.mesh.lodData.empty())
        {
            input.mesh.lodData.push_back(lodInfos{});
        }
        input.mesh.lodNum = static_cast<uint>(input.mesh.lodData.size());
        lodInfos& last = input.mesh.lodData.back();
        last.indexSize.resize(last.clusterNum, 0u);
        uint64_t consumed = 0;
        for (const lodInfos& lod : input.mesh.lodData)
        {
            for (const uint count : lod.indexSize)
            {
                consumed += count;
            }
        }
        RC_PRE(consumed <= input.indices.size());
        input.indices.resize(static_cast<size_t>(consumed));
        const meshStreams before = encodeStreams(input);

        const std::vector<uint> extra = anyClusterIndices(input.sourceVertexCount);
        meshCase grown = input;
        grown.mesh.lodData.back().clusterNum += 1;
        grown.mesh.lodData.back().indexSize.push_back(static_cast<uint>(extra.size()));
        grown.indices.insert(grown.indices.end(), extra.begin(), extra.end());
        const meshStreams after = encodeStreams(grown);

        RC_ASSERT(after.headers.size() == before.headers.size() + 1);
        for (size_t i = 0; i < before.headers.size(); ++i)
        {
            RC_ASSERT(after.headers[i] == before.headers[i]);
        }
        RC_ASSERT(after.vertexTable.size() >= before.vertexTable.size());
        RC_ASSERT(after.triangleWords.size() >= before.triangleWords.size());
        RC_ASSERT(std::equal(before.vertexTable.begin(), before.vertexTable.end(), after.vertexTable.begin()));
        RC_ASSERT(std::equal(before.triangleWords.begin(), before.triangleWords.end(), after.triangleWords.begin()));
        RC_ASSERT(after.failedClusters == before.failedClusters || after.failedClusters == before.failedClusters + 1);
        RC_ASSERT((after.failedClusters == before.failedClusters + 1) == isZero(after.headers.back()));
    };
    EXPECT_PROPERTY("appending one cluster to the last LOD of a DAG-less mesh leaves every earlier header and stream word unchanged", property);
}

TEST(meshletStreams_p2_metamorphic_a_failing_slice_still_consumes_its_index_count)
{
    const auto property = [] {
        const uint sourceVertexCount = *rc::gen::inRange(16u, 2000u);
        const uint clusterCount = *rc::gen::inRange(2u, 7u);
        meshCase input;
        input.sourceVertexCount = sourceVertexCount;
        lodInfos lod;
        lod.clusterNum = clusterCount;
        for (uint k = 0; k < clusterCount; ++k)
        {
            const std::vector<uint> slice = validClusterIndices(*rc::gen::inRange(1u, LOCKED_TRIANGLES + 1u), sourceVertexCount);
            lod.indexSize.push_back(static_cast<uint>(slice.size()));
            input.indices.insert(input.indices.end(), slice.begin(), slice.end());
        }
        input.mesh.lodData.push_back(lod);
        input.mesh.lodNum = 1;
        const meshStreams base = encodeStreams(input);
        RC_ASSERT(base.failedClusters == 0u);

        const uint broken = *rc::gen::inRange(0u, clusterCount);
        uint offset = 0;
        for (uint k = 0; k < broken; ++k)
        {
            offset += lod.indexSize[k];
        }
        meshCase poisoned = input;
        poisoned.indices[offset + *rc::gen::inRange(0u, lod.indexSize[broken])] = sourceVertexCount;
        const meshStreams after = encodeStreams(poisoned);
        RC_ASSERT(after.failedClusters == 1u);
        RC_ASSERT(isZero(after.headers[broken]));
        for (uint k = 0; k < clusterCount; ++k)
        {
            if (k == broken)
            {
                continue;
            }
            const encodedMeshlet expected = blockOf(base, base.headers[k]);
            const encodedMeshlet actual = blockOf(after, after.headers[k]);
            RC_ASSERT(actual.vertexTable == expected.vertexTable);
            RC_ASSERT(actual.triangleWords == expected.triangleWords);
            RC_ASSERT(actual.triangleCount == expected.triangleCount);
        }
    };
    EXPECT_PROPERTY("poisoning one cluster zeroes only that slot; every other slot encodes the same block, so the failed slot still advanced the running offset by its count", property);
}

TEST(meshletStreams_p6_degenerate_meshes_fail_cleanly)
{
    {
        meshCase empty;
        empty.sourceVertexCount = 0;
        const meshStreams streams = encodeStreams(empty);
        EXPECT_TRUE(streams.headers.empty());
        EXPECT_TRUE(streams.vertexTable.empty());
        EXPECT_TRUE(streams.triangleWords.empty());
        EXPECT_EQ(streams.failedClusters, 0u);
        EXPECT_EQ(streams.sourceIndexCount, 0u);
    }
    {
        meshCase noLods;
        noLods.mesh.lodNum = 0;
        noLods.mesh.lodData.push_back(lodInfos{ 2, 6, { 3, 3 } });
        noLods.indices = { 0, 1, 2, 2, 1, 3 };
        noLods.sourceVertexCount = 4;
        noLods.mesh.dag.leaves.push_back(buf::meshDagLeaf{ 0, 0 });
        const meshStreams streams = encodeStreams(noLods);
        EXPECT_EQ(streams.headers.size(), static_cast<size_t>(1));
        EXPECT_TRUE(streams.headers.size() == 1 && isZero(streams.headers[0]));
        EXPECT_EQ(streams.failedClusters, 1u);
        EXPECT_EQ(streams.sourceIndexCount, 6u);
    }
    {
        meshCase missingSizes;
        missingSizes.mesh.lodNum = 1;
        missingSizes.mesh.lodData.push_back(lodInfos{ 3, 3, { 3 } });
        missingSizes.indices = { 0, 1, 2 };
        missingSizes.sourceVertexCount = 3;
        const meshStreams streams = encodeStreams(missingSizes);
        EXPECT_EQ(streams.headers.size(), static_cast<size_t>(3));
        EXPECT_EQ(streams.failedClusters, 2u);
        EXPECT_TRUE(streams.headers.size() == 3 && !isZero(streams.headers[0]) && isZero(streams.headers[1]) && isZero(streams.headers[2]));
    }
    {
        meshCase lodNumPastData;
        lodNumPastData.mesh.lodNum = 5;
        lodNumPastData.mesh.lodData.push_back(lodInfos{ 1, 3, { 3 } });
        lodNumPastData.indices = { 0, 1, 2 };
        lodNumPastData.sourceVertexCount = 3;
        const meshStreams streams = encodeStreams(lodNumPastData);
        EXPECT_EQ(streams.headers.size(), static_cast<size_t>(1));
        EXPECT_EQ(streams.failedClusters, 0u);
    }
    {
        meshCase shortIndices;
        shortIndices.mesh.lodNum = 1;
        shortIndices.mesh.lodData.push_back(lodInfos{ 2, 6, { 3, 3 } });
        shortIndices.indices = { 0, 1, 2, 2, 1 };
        shortIndices.sourceVertexCount = 3;
        const meshStreams streams = encodeStreams(shortIndices);
        EXPECT_EQ(streams.failedClusters, 1u);
        EXPECT_TRUE(streams.headers.size() == 2 && !isZero(streams.headers[0]) && isZero(streams.headers[1]));
    }
    {
        meshCase badSlices;
        badSlices.mesh.lodNum = 1;
        std::vector<uint> tooMany;
        for (uint i = 0; i < (LOCKED_TRIANGLES + 1) * 3; ++i)
        {
            tooMany.push_back(i % 7);
        }
        badSlices.mesh.lodData.push_back(lodInfos{ 4, 0, { 0, 4, static_cast<uint>(tooMany.size()), 3 } });
        badSlices.indices = { 0, 1, 2, 3 };
        badSlices.indices.insert(badSlices.indices.end(), tooMany.begin(), tooMany.end());
        badSlices.indices.insert(badSlices.indices.end(), { 0, 1, 9 });
        badSlices.sourceVertexCount = 8;
        const meshStreams streams = encodeStreams(badSlices);
        EXPECT_EQ(streams.headers.size(), static_cast<size_t>(4));
        EXPECT_EQ(streams.failedClusters, 4u);
        EXPECT_TRUE(streams.vertexTable.empty());
        EXPECT_TRUE(streams.triangleWords.empty());
    }
    {
        meshCase hostileDag;
        hostileDag.mesh.lodNum = 1;
        hostileDag.mesh.lodData.push_back(lodInfos{ 1, 3, { 3 } });
        hostileDag.indices = { 0, 1, 2 };
        hostileDag.sourceVertexCount = 3;
        hostileDag.mesh.dag.indices = { 0, 1, 2, 2, 1, 0 };
        hostileDag.mesh.dag.leaves.push_back(buf::meshDagLeaf{ 0, 1 });
        hostileDag.mesh.dag.leaves.push_back(buf::meshDagLeaf{ 0, 0xFFFFFFFFu });
        hostileDag.mesh.dag.leaves.push_back(buf::meshDagLeaf{ 0, 0 });
        buf::meshDagCluster overflow;
        overflow.indexOffset = 0xFFFFFFF0u;
        overflow.indexCount = 0x20u;
        buf::meshDagCluster pastEnd;
        pastEnd.indexOffset = 3;
        pastEnd.indexCount = 6;
        buf::meshDagCluster hugeCount;
        hugeCount.indexOffset = 0;
        hugeCount.indexCount = 0xFFFFFFFFu;
        buf::meshDagCluster good;
        good.indexOffset = 3;
        good.indexCount = 3;
        hostileDag.mesh.dag.clusters = { overflow, pastEnd, hugeCount, good };
        const meshStreams streams = encodeStreams(hostileDag);
        EXPECT_EQ(streams.headers.size(), static_cast<size_t>(8));
        EXPECT_EQ(streams.failedClusters, 5u);
        if (streams.headers.size() == 8)
        {
            EXPECT_TRUE(isZero(streams.headers[1]));
            EXPECT_TRUE(isZero(streams.headers[2]));
            EXPECT_TRUE(streams.headers[3] == streams.headers[0]);
            EXPECT_TRUE(isZero(streams.headers[4]));
            EXPECT_TRUE(isZero(streams.headers[5]));
            EXPECT_TRUE(isZero(streams.headers[6]));
            EXPECT_FALSE(isZero(streams.headers[7]));
        }
    }
    {
        meshCase leafOfFailedSlot;
        leafOfFailedSlot.mesh.lodNum = 1;
        leafOfFailedSlot.mesh.lodData.push_back(lodInfos{ 1, 3, { 3 } });
        leafOfFailedSlot.indices = { 0, 1, 5 };
        leafOfFailedSlot.sourceVertexCount = 3;
        leafOfFailedSlot.mesh.dag.leaves.push_back(buf::meshDagLeaf{ 0, 0 });
        const meshStreams streams = encodeStreams(leafOfFailedSlot);
        EXPECT_EQ(streams.failedClusters, 1u);
        EXPECT_TRUE(streams.headers.size() == 2 && isZero(streams.headers[0]) && isZero(streams.headers[1]));
    }
}

TEST(meshletStreams_p6_fan_of_64_triangles_fills_one_slot_exactly)
{
    meshCase fan;
    fan.sourceVertexCount = 66;
    for (uint t = 0; t < LOCKED_TRIANGLES; ++t)
    {
        fan.indices.insert(fan.indices.end(), { 0u, t + 1u, t + 2u });
    }
    fan.mesh.lodNum = 1;
    fan.mesh.lodData.push_back(lodInfos{ 1, static_cast<uint>(fan.indices.size()), { static_cast<uint>(fan.indices.size()) } });
    fan.mesh.dag.leaves.push_back(buf::meshDagLeaf{ 0, 0 });
    const meshStreams streams = encodeStreams(fan);
    EXPECT_EQ(streams.failedClusters, 0u);
    EXPECT_EQ(streams.headers.size(), static_cast<size_t>(2));
    if (streams.headers.size() == 2)
    {
        EXPECT_EQ(streams.headers[0].triangleCount, LOCKED_TRIANGLES);
        EXPECT_EQ(streams.triangleWords.size(), static_cast<size_t>(LOCKED_TRIANGLES / 2));
        EXPECT_TRUE(streams.headers[1] == streams.headers[0]);
        EXPECT_TRUE(sliceRoundTripViolation(streams, streams.headers[0], fan.indices).empty());
    }
}

TEST(meshletStreams_p6_running_offset_never_wraps_past_four_billion_indices)
{
    meshCase wrap;
    wrap.mesh.lodNum = 1;
    wrap.mesh.lodData.push_back(lodInfos{ 3, 0, { 0xFFFFFFFEu, 3u, 3u } });
    wrap.indices = { 0, 1, 2, 3, 4, 5 };
    wrap.sourceVertexCount = 6;
    const meshStreams streams = encodeStreams(wrap);
    EXPECT_EQ(streams.headers.size(), static_cast<size_t>(3));
    EXPECT_EQ(streams.failedClusters, 3u);
    for (const meshletHeader& header : streams.headers)
    {
        EXPECT_TRUE(isZero(header));
    }
    EXPECT_TRUE(streams.vertexTable.empty());
    EXPECT_TRUE(streams.triangleWords.empty());
}

TEST(meshletStreams_p6_stream_extent_of_nothing_is_zero_and_resets_outputs)
{
    uint vertexWords = 77;
    uint triangleWords = 88;
    meshlet::streamExtent(std::span<const meshletHeader>(), vertexWords, triangleWords);
    EXPECT_EQ(vertexWords, 0u);
    EXPECT_EQ(triangleWords, 0u);

    const std::vector<meshletHeader> zeros(5, meshletHeader{});
    vertexWords = 77;
    triangleWords = 88;
    meshlet::streamExtent(zeros, vertexWords, triangleWords);
    EXPECT_EQ(vertexWords, 0u);
    EXPECT_EQ(triangleWords, 0u);

    const std::vector<meshletHeader> odd = { meshletHeader{ 10, 4, 5, 3 }, meshletHeader{ 0, 0, 1, 1 } };
    meshlet::streamExtent(odd, vertexWords, triangleWords);
    EXPECT_EQ(vertexWords, 15u);
    EXPECT_EQ(triangleWords, 6u);
}

TEST(meshletStreams_p1_stream_extent_is_the_brute_force_maximum_and_order_free)
{
    const auto property = [] {
        const size_t count = *rc::gen::inRange<size_t>(0, 40);
        std::vector<meshletHeader> headers;
        for (size_t i = 0; i < count; ++i)
        {
            meshletHeader header;
            if (*rc::gen::inRange(0, 4) != 0)
            {
                header.vertexOffset = *rc::gen::inRange(0u, 1u << 30);
                header.vertexCount = *rc::gen::inRange(0u, 193u);
                header.triangleOffset = *rc::gen::inRange(0u, 1u << 30);
                header.triangleCount = *rc::gen::inRange(0u, LOCKED_TRIANGLES + 1u);
            }
            headers.push_back(header);
        }
        uint64_t expectedVertex = 0;
        uint64_t expectedTriangle = 0;
        for (const meshletHeader& header : headers)
        {
            expectedVertex = (std::max)(expectedVertex, static_cast<uint64_t>(header.vertexOffset) + header.vertexCount);
            expectedTriangle = (std::max)(expectedTriangle, static_cast<uint64_t>(header.triangleOffset) + wordsFor(header.triangleCount));
        }
        uint vertexWords = 1;
        uint triangleWords = 1;
        meshlet::streamExtent(headers, vertexWords, triangleWords);
        RC_ASSERT(vertexWords == expectedVertex);
        RC_ASSERT(triangleWords == expectedTriangle);

        std::vector<meshletHeader> shuffled = headers;
        for (size_t i = shuffled.size(); i > 1; --i)
        {
            const size_t j = *rc::gen::inRange<size_t>(0, i);
            std::swap(shuffled[i - 1], shuffled[j]);
        }
        uint shuffledVertex = 0;
        uint shuffledTriangle = 0;
        meshlet::streamExtent(shuffled, shuffledVertex, shuffledTriangle);
        RC_ASSERT(shuffledVertex == vertexWords);
        RC_ASSERT(shuffledTriangle == triangleWords);

        shuffled.push_back(meshletHeader{});
        uint padded = 0;
        uint paddedTriangle = 0;
        meshlet::streamExtent(shuffled, padded, paddedTriangle);
        RC_ASSERT(padded == vertexWords);
        RC_ASSERT(paddedTriangle == triangleWords);

        const size_t prefix = *rc::gen::inRange<size_t>(0, headers.size() + 1);
        uint prefixVertex = 0;
        uint prefixTriangle = 0;
        meshlet::streamExtent(std::span<const meshletHeader>(headers).first(prefix), prefixVertex, prefixTriangle);
        RC_ASSERT(prefixVertex <= vertexWords);
        RC_ASSERT(prefixTriangle <= triangleWords);
    };
    EXPECT_PROPERTY("streamExtent is max(offset + size) over headers, independent of order, unchanged by zero headers and monotone in the prefix length", property);
}

TEST(meshletStreams_p1_lod_and_leaf_prefix_extent_ends_before_the_first_dag_block)
{
    const auto property = [] {
        const meshCase input = generateMeshCase();
        const meshStreams streams = encodeStreams(input);
        const size_t dagBase = streams.headers.size() - input.mesh.dag.clusters.size();
        uint prefixVertex = 0;
        uint prefixTriangle = 0;
        meshlet::streamExtent(std::span<const meshletHeader>(streams.headers).first(dagBase), prefixVertex, prefixTriangle);
        for (size_t i = dagBase; i < streams.headers.size(); ++i)
        {
            if (isZero(streams.headers[i]))
            {
                continue;
            }
            RC_ASSERT(streams.headers[i].vertexOffset >= prefixVertex);
            RC_ASSERT(streams.headers[i].triangleOffset >= prefixTriangle);
        }
    };
    EXPECT_PROPERTY("the extent of the LOD + leaf slots never overlaps a DAG cluster block", property);
}

TEST(terrainGrid_p1_invariant_size_range_coverage_and_winding)
{
    const std::vector<uint> indices = msh::terrainGridIndices();
    EXPECT_EQ(msh::TERRAIN_GRID_SQUARES, TERRAIN_SQUARES);
    EXPECT_EQ(msh::TERRAIN_GRID_VERTICES, TERRAIN_VERTICES);
    EXPECT_EQ(msh::TERRAIN_CLUSTER_INDEX_COUNT, TERRAIN_CLUSTER_INDICES);
    EXPECT_EQ(indices.size(), static_cast<size_t>(TERRAIN_SQUARES) * TERRAIN_SQUARES * 6);
    if (indices.size() != static_cast<size_t>(TERRAIN_SQUARES) * TERRAIN_SQUARES * 6)
    {
        return;
    }
    std::vector<uint8_t> used(static_cast<size_t>(TERRAIN_VERTICES) * TERRAIN_VERTICES, 0);
    size_t outOfRange = 0;
    for (const uint index : indices)
    {
        if (index >= used.size())
        {
            ++outOfRange;
            continue;
        }
        used[index] = 1;
    }
    EXPECT_EQ(outOfRange, static_cast<size_t>(0));
    EXPECT_EQ(static_cast<size_t>(std::count(used.begin(), used.end(), static_cast<uint8_t>(1))), used.size());

    size_t wrongWinding = 0;
    for (size_t t = 0; t < indices.size() / 3; ++t)
    {
        if (signedArea2(indices, t) != -1)
        {
            ++wrongWinding;
        }
    }
    EXPECT_EQ(wrongWinding, static_cast<size_t>(0));

    std::set<std::array<uint, 3>> uniqueTriangles;
    for (size_t t = 0; t < indices.size() / 3; ++t)
    {
        std::array<uint, 3> sorted = { indices[t * 3], indices[t * 3 + 1], indices[t * 3 + 2] };
        std::sort(sorted.begin(), sorted.end());
        uniqueTriangles.insert(sorted);
    }
    EXPECT_EQ(uniqueTriangles.size(), indices.size() / 3);
}

TEST(terrainGrid_p4_equals_the_deleted_gen_terrain_index_shader)
{
    const std::vector<uint> indices = msh::terrainGridIndices();
    const std::vector<uint> legacy = legacyTerrainIndexShaderModel();
    EXPECT_EQ(indices.size(), legacy.size());
    EXPECT_TRUE(std::find(legacy.begin(), legacy.end(), 0xFFFFFFFFu) == legacy.end());
    if (indices.size() != legacy.size())
    {
        return;
    }
    const auto mismatch = std::mismatch(indices.begin(), indices.end(), legacy.begin());
    if (mismatch.first != indices.end())
    {
        STREAMS_FAIL(std::format("terrain index {} is {} but genTerrainIndex_cs wrote {}", std::distance(indices.begin(), mismatch.first), *mismatch.first, *mismatch.second));
    }
}

TEST(terrainGrid_p3_deterministic_and_every_cluster_is_one_8x4_tile_of_64_triangles)
{
    const std::vector<uint> first = msh::terrainGridIndices();
    const std::vector<uint> second = msh::terrainGridIndices();
    EXPECT_TRUE(first == second);
    if (first.size() != static_cast<size_t>(TERRAIN_CLUSTERS) * TERRAIN_CLUSTER_INDICES)
    {
        STREAMS_FAIL("terrain index count is not 8192 clusters of 192");
        return;
    }
    size_t failed = 0;
    size_t notTiles = 0;
    for (uint c = 0; c < TERRAIN_CLUSTERS; ++c)
    {
        const std::span<const uint> slice = std::span<const uint>(first).subspan(static_cast<size_t>(c) * TERRAIN_CLUSTER_INDICES, TERRAIN_CLUSTER_INDICES);
        encodedMeshlet encoded;
        if (meshlet::encodeMeshlet(slice, TERRAIN_VERTICES * TERRAIN_VERTICES, encoded) != encodeResult::ok || encoded.triangleCount != LOCKED_TRIANGLES || !meshlet::validateMeshlet(encoded).empty())
        {
            ++failed;
        }
        uint minU = TERRAIN_VERTICES;
        uint maxU = 0;
        uint minV = TERRAIN_VERTICES;
        uint maxV = 0;
        for (const uint index : slice)
        {
            minU = (std::min)(minU, index % TERRAIN_VERTICES);
            maxU = (std::max)(maxU, index % TERRAIN_VERTICES);
            minV = (std::min)(minV, index / TERRAIN_VERTICES);
            maxV = (std::max)(maxV, index / TERRAIN_VERTICES);
        }
        if (maxU - minU != 8 || maxV - minV != 4)
        {
            ++notTiles;
        }
    }
    EXPECT_EQ(failed, static_cast<size_t>(0));
    EXPECT_EQ(notTiles, static_cast<size_t>(0));
}

TEST(terrainGrid_p1_set_up_terrain_encodes_8192_meshlets_without_failures)
{
    msh::cleanUp();
    const meshData* terrain = msh::setUpTerrain();
    EXPECT_TRUE(terrain != nullptr);
    if (terrain != nullptr)
    {
        EXPECT_EQ(terrain->lodNum, 1u);
        EXPECT_EQ(terrain->lodData.size(), static_cast<size_t>(1));
        EXPECT_EQ(terrain->meshlets.headers.size(), static_cast<size_t>(TERRAIN_CLUSTERS));
        EXPECT_EQ(terrain->meshlets.failedClusters, 0u);
        EXPECT_EQ(terrain->meshlets.sourceIndexCount, TERRAIN_CLUSTERS * TERRAIN_CLUSTER_INDICES);
        EXPECT_EQ(terrain->meshlets.triangleWords.size(), static_cast<size_t>(TERRAIN_CLUSTERS) * (LOCKED_TRIANGLES / 2));
        if (!terrain->lodData.empty())
        {
            EXPECT_EQ(terrain->lodData[0].clusterNum, TERRAIN_CLUSTERS);
            EXPECT_EQ(terrain->lodData[0].indexSize.size(), static_cast<size_t>(TERRAIN_CLUSTERS));
        }
        uint vertexWords = 0;
        uint triangleWords = 0;
        meshlet::streamExtent(terrain->meshlets.headers, vertexWords, triangleWords);
        EXPECT_EQ(vertexWords, static_cast<uint>(terrain->meshlets.vertexTable.size()));
        EXPECT_EQ(triangleWords, static_cast<uint>(terrain->meshlets.triangleWords.size()));

        const std::vector<uint> grid = msh::terrainGridIndices();
        meshStreams expected;
        meshlet::encodeMeshStreams(*terrain, grid, TERRAIN_VERTICES * TERRAIN_VERTICES, expected);
        EXPECT_TRUE(streamsDifference(terrain->meshlets, expected).empty());
        EXPECT_TRUE(msh::getMesh(msh::MESH_TERRAIN) != nullptr);
    }
    msh::cleanUp();
    EXPECT_TRUE(msh::getMesh(msh::MESH_TERRAIN) == nullptr);
}

TEST(terrainGrid_textpin_shader_constants_match_and_the_index_kernel_is_gone)
{
    const std::string helper = withoutWhitespace(readText(HELPER_SHADER));
    const std::string terrain = withoutWhitespace(readText(TERRAIN_SHADER));
    const std::string manifest = readText(SHADER_MANIFEST);
    if (helper.empty() || terrain.empty() || manifest.empty())
    {
        return;
    }
    EXPECT_TRUE(helper.find("staticconstintNOISE_WIDTH=513;") != std::string::npos);
    EXPECT_TRUE(helper.find("staticconstintNOISE_HEIGHT=513;") != std::string::npos);
    EXPECT_TRUE(terrain.find("uintgetIndex(uintu,uintv){returnu+v*NOISE_WIDTH;}") != std::string::npos);
    EXPECT_TRUE(terrain.find("genTerrainIndex_cs") == std::string::npos);
    EXPECT_TRUE(terrain.find("indexOut") == std::string::npos);
    EXPECT_TRUE(manifest.find("genTerrainIndex_cs") == std::string::npos);
}
