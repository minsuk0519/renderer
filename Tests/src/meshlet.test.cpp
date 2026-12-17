#include "property_harness.hpp"

#include <lod_builder.hpp>
#include <render/meshlet.hpp>
#include <system/config.hpp>
#include <system/defines.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <numeric>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace
{
    namespace mr = meshrecon;

    using meshlet::encodedMeshlet;
    using meshlet::encodeResult;
    using meshlet::meshletHeader;

    const std::filesystem::path MESHLET_SHADER = "data/shader/source/include/meshlet.hlsli";
    const std::filesystem::path COMMON_SHADER = "data/shader/source/include/common.hlsli";
    const std::filesystem::path SHADER_SOURCE_DIR = "data/shader/source";
    const std::filesystem::path MESHLET_SOURCE = "../Engine/src/render/meshlet.cpp";
    const std::filesystem::path SHADER_SOURCE = "../Engine/src/render/shader.cpp";

    constexpr uint INVALID = 0xFFFFFFFFu;
    constexpr uint LOCKED_RECORD_BITS = 18;
    constexpr uint LOCKED_BASE_BITS = 7;
    constexpr uint LOCKED_DELTA_BITS = 5;
    constexpr uint LOCKED_RESERVED_BIT = 17;
    constexpr uint LOCKED_WINDOW = 31;
    constexpr uint LOCKED_TRIANGLES = 64;
    constexpr uint LOCKED_VERTICES = 128;

    constexpr uint MESHLET_DELTA_BITS = meshlet::DELTA_BITS;
    constexpr uint MESHLET_BASE_BITS = meshlet::BASE_BITS;
    constexpr uint MESHLET_TRIANGLE_BITS = meshlet::TRIANGLE_BITS;

    using triangle = std::array<uint, 3>;

    uint lockedRecord(const uint base, const uint delta1, const uint delta2)
    {
        return base | (delta1 << LOCKED_BASE_BITS) | (delta2 << (LOCKED_BASE_BITS + LOCKED_DELTA_BITS));
    }

    size_t lockedWordCount(const size_t triangleCount)
    {
        return (triangleCount * LOCKED_RECORD_BITS + 31) / 32;
    }

    void putRecordBits(std::vector<uint>& words, const size_t t, const uint record)
    {
        for (size_t b = 0; b < LOCKED_RECORD_BITS; ++b)
        {
            if (((record >> b) & 1u) != 0)
            {
                const size_t bit = t * LOCKED_RECORD_BITS + b;
                words[bit / 32] |= 1u << (bit % 32);
            }
        }
    }

    uint getRecordBits(const std::vector<uint>& words, const size_t t)
    {
        const size_t lastBit = t * LOCKED_RECORD_BITS + LOCKED_RECORD_BITS - 1;
        if (lastBit / 32 >= words.size())
        {
            return INVALID;
        }
        uint record = 0;
        for (size_t b = 0; b < LOCKED_RECORD_BITS; ++b)
        {
            const size_t bit = t * LOCKED_RECORD_BITS + b;
            record |= ((words[bit / 32] >> (bit % 32)) & 1u) << b;
        }
        return record;
    }

    bool streamBitSet(const std::vector<uint>& words, const size_t bit)
    {
        return ((words[bit / 32] >> (bit % 32)) & 1u) != 0;
    }

    struct clusterCase
    {
        std::vector<uint> indices;
        uint sourceCount = 0;
    };

    struct referenceMeshlet
    {
        std::vector<uint> table;
        std::vector<uint> words;
        std::vector<uint> locals;
        uint duplicates = 0;
    };

    referenceMeshlet referenceEncode(const std::vector<uint>& indices)
    {
        referenceMeshlet out;
        const size_t triangleCount = indices.size() / 3;
        out.words.assign(lockedWordCount(triangleCount), 0u);
        constexpr long long NONE = -1;
        for (size_t t = 0; t < triangleCount; ++t)
        {
            const std::array<uint, 3> source = { indices[t * 3], indices[t * 3 + 1], indices[t * 3 + 2] };
            std::array<long long, 3> copy = { NONE, NONE, NONE };
            for (size_t k = 0; k < 3; ++k)
            {
                for (long long i = static_cast<long long>(out.table.size()) - 1; i >= 0; --i)
                {
                    if (out.table[static_cast<size_t>(i)] == source[k])
                    {
                        copy[k] = i;
                        break;
                    }
                }
            }
            for (;;)
            {
                const long long tableSize = static_cast<long long>(out.table.size());
                std::vector<uint> newSources;
                bool anyExisting = false;
                long long lo = tableSize;
                for (size_t k = 0; k < 3; ++k)
                {
                    if (copy[k] == NONE)
                    {
                        if (std::find(newSources.begin(), newSources.end(), source[k]) == newSources.end())
                        {
                            newSources.push_back(source[k]);
                        }
                    }
                    else
                    {
                        lo = anyExisting ? (std::min)(lo, copy[k]) : copy[k];
                        anyExisting = true;
                    }
                }
                long long hi = lo;
                for (size_t k = 0; k < 3; ++k)
                {
                    if (copy[k] != NONE)
                    {
                        hi = (std::max)(hi, copy[k]);
                    }
                }
                if (!newSources.empty())
                {
                    hi = (std::max)(hi, tableSize + static_cast<long long>(newSources.size()) - 1);
                }
                if (hi - lo <= static_cast<long long>(LOCKED_WINDOW))
                {
                    break;
                }
                uint owner = 0;
                for (size_t k = 0; k < 3; ++k)
                {
                    if (copy[k] == lo)
                    {
                        owner = source[k];
                    }
                }
                for (size_t k = 0; k < 3; ++k)
                {
                    if (source[k] == owner)
                    {
                        copy[k] = NONE;
                    }
                }
            }
            for (size_t k = 0; k < 3; ++k)
            {
                if (copy[k] != NONE)
                {
                    continue;
                }
                const long long appended = static_cast<long long>(out.table.size());
                if (std::find(out.table.begin(), out.table.end(), source[k]) != out.table.end())
                {
                    ++out.duplicates;
                }
                out.table.push_back(source[k]);
                for (size_t j = k; j < 3; ++j)
                {
                    if (source[j] == source[k] && copy[j] == NONE)
                    {
                        copy[j] = appended;
                    }
                }
            }
            for (size_t k = 0; k < 3; ++k)
            {
                out.locals.push_back(static_cast<uint>(copy[k]));
            }
            size_t rotation = 0;
            for (size_t k = 1; k < 3; ++k)
            {
                if (copy[k] < copy[rotation])
                {
                    rotation = k;
                }
            }
            const uint base = static_cast<uint>(copy[rotation]);
            const uint delta1 = static_cast<uint>(copy[(rotation + 1) % 3]) - base;
            const uint delta2 = static_cast<uint>(copy[(rotation + 2) % 3]) - base;
            putRecordBits(out.words, t, lockedRecord(base, delta1, delta2));
        }
        return out;
    }

    std::vector<uint> firstUseOrder(const std::vector<uint>& indices)
    {
        std::vector<uint> order;
        for (const uint index : indices)
        {
            if (std::find(order.begin(), order.end(), index) == order.end())
            {
                order.push_back(index);
            }
        }
        return order;
    }

    struct strictMeshlet
    {
        encodeResult status = encodeResult::ok;
        std::vector<uint> table;
        std::vector<uint> words;
    };

    strictMeshlet strictReferenceEncode(const std::vector<uint>& indices, const bool enforceVertexCap = true)
    {
        strictMeshlet out;
        out.table = firstUseOrder(indices);
        const size_t triangleCount = indices.size() / 3;
        out.words.assign(lockedWordCount(triangleCount), 0u);
        for (size_t t = 0; t < triangleCount; ++t)
        {
            std::array<uint, 3> local = {};
            for (size_t k = 0; k < 3; ++k)
            {
                local[k] = static_cast<uint>(std::find(out.table.begin(), out.table.end(), indices[t * 3 + k]) - out.table.begin());
            }
            const uint tableAfter = (std::max)({ local[0], local[1], local[2] }) + 1u;
            if (enforceVertexCap && tableAfter > LOCKED_VERTICES)
            {
                return strictMeshlet{ encodeResult::tooManyVertices, {}, {} };
            }
            size_t rotation = 0;
            for (size_t k = 1; k < 3; ++k)
            {
                if (local[k] < local[rotation])
                {
                    rotation = k;
                }
            }
            const uint base = local[rotation];
            const uint delta1 = local[(rotation + 1) % 3] - base;
            const uint delta2 = local[(rotation + 2) % 3] - base;
            if (delta1 > LOCKED_WINDOW || delta2 > LOCKED_WINDOW)
            {
                return strictMeshlet{ encodeResult::spanExceeded, {}, {} };
            }
            putRecordBits(out.words, t, lockedRecord(base, delta1, delta2));
        }
        return out;
    }

    triangle independentLocals(const std::vector<uint>& words, const uint t)
    {
        const uint record = getRecordBits(words, t);
        const uint base = record & 0x7Fu;
        return { base, base + ((record >> 7u) & 0x1Fu), base + ((record >> 12u) & 0x1Fu) };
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

    triangle inputTriangle(const std::vector<uint>& indices, const uint t)
    {
        return { indices[t * 3], indices[t * 3 + 1], indices[t * 3 + 2] };
    }

    size_t distinctCount(const std::vector<uint>& values)
    {
        return std::set<uint>(values.begin(), values.end()).size();
    }

    std::string roundTripViolation(const std::vector<uint>& input, const encodedMeshlet& encoded)
    {
        std::vector<uint> decoded = { 7u, 7u };
        if (!meshlet::decodeMeshlet(encoded, decoded))
        {
            return "decodeMeshlet rejected encoder output";
        }
        if (decoded.size() != input.size())
        {
            return std::format("decoded {} indices, expected {}", decoded.size(), input.size());
        }
        for (uint t = 0; t < input.size() / 3; ++t)
        {
            const triangle got = inputTriangle(decoded, t);
            if (!isCyclicRotation(inputTriangle(input, t), got))
            {
                return std::format("triangle {} decoded to ({}, {}, {}), not a cyclic rotation of the input", t, got[0], got[1], got[2]);
            }
        }
        return std::string();
    }

    std::string invariantViolation(const std::vector<uint>& input, const encodedMeshlet& encoded)
    {
        const uint triangleCount = static_cast<uint>(input.size() / 3);
        const std::string reason = meshlet::validateMeshlet(encoded);
        if (!reason.empty())
        {
            return "validateMeshlet: " + reason;
        }
        if (encoded.triangleCount != triangleCount)
        {
            return "triangleCount differs from input";
        }
        if (encoded.triangleWords.size() != lockedWordCount(triangleCount))
        {
            return "word count is not ceil(18 T / 32)";
        }
        if (encoded.vertexTable.size() > 3u * triangleCount || encoded.vertexTable.size() > LOCKED_VERTICES)
        {
            return "vertex table exceeds 3T or 128";
        }
        for (size_t bit = static_cast<size_t>(triangleCount) * LOCKED_RECORD_BITS; bit < encoded.triangleWords.size() * 32; ++bit)
        {
            if (streamBitSet(encoded.triangleWords, bit))
            {
                return std::format("padding bit {} after the last record is not zero", bit);
            }
        }
        for (uint t = 0; t < triangleCount; ++t)
        {
            if (streamBitSet(encoded.triangleWords, static_cast<size_t>(t) * LOCKED_RECORD_BITS + LOCKED_RESERVED_BIT))
            {
                return std::format("triangle {} has its reserved bit set", t);
            }
        }
        if (encoded.vertexTable != firstUseOrder(input))
        {
            return "vertex table is not the distinct sources in first-use order";
        }
        if (distinctCount(encoded.vertexTable) != distinctCount(input))
        {
            return "table sources differ from input sources";
        }
        std::vector<bool> referenced(encoded.vertexTable.size(), false);
        uint tableSizeAfter = 0;
        for (uint t = 0; t < triangleCount; ++t)
        {
            const triangle locals = independentLocals(encoded.triangleWords, t);
            if (locals[0] > locals[1] || locals[0] > locals[2])
            {
                return std::format("triangle {} base is not the minimum", t);
            }
            if (locals[1] - locals[0] > LOCKED_WINDOW || locals[2] - locals[0] > LOCKED_WINDOW)
            {
                return std::format("triangle {} span exceeds 31", t);
            }
            for (const uint local : locals)
            {
                if (local >= encoded.vertexTable.size())
                {
                    return std::format("triangle {} local {} out of table", t, local);
                }
                referenced[local] = true;
                tableSizeAfter = (std::max)(tableSizeAfter, local + 1u);
            }
            for (const uint local : locals)
            {
                const uint source = encoded.vertexTable[local];
                for (uint newer = local + 1; newer < tableSizeAfter; ++newer)
                {
                    if (encoded.vertexTable[newer] == source)
                    {
                        return std::format("triangle {} uses local {} but a newer copy {} of source {} existed", t, local, newer, source);
                    }
                }
            }
        }
        for (size_t i = 0; i < referenced.size(); ++i)
        {
            if (!referenced[i])
            {
                return std::format("table entry {} is never referenced", i);
            }
        }
        return std::string();
    }

    clusterCase randomCluster()
    {
        const uint triangleCount = *rc::gen::inRange<uint>(1, LOCKED_TRIANGLES + 1);
        const uint mode = *rc::gen::inRange<uint>(0, 4);
        clusterCase out;
        if (mode == 0)
        {
            const uint alphabet = *rc::gen::inRange<uint>(1, 400);
            out.indices = *rc::gen::container<std::vector<uint>>(triangleCount * 3u, rc::gen::inRange<uint>(0, alphabet));
        }
        else if (mode == 1)
        {
            const uint alphabet = *rc::gen::inRange<uint>(LOCKED_WINDOW + 2u, 120u);
            out.indices = *rc::gen::container<std::vector<uint>>(triangleCount * 3u, rc::gen::inRange<uint>(0, alphabet));
        }
        else
        {
            const uint window = *rc::gen::inRange<uint>(1, mode == 2 ? 16u : 80u);
            uint cursor = *rc::gen::inRange<uint>(0, 1000);
            for (uint t = 0; t < triangleCount; ++t)
            {
                cursor += *rc::gen::inRange<uint>(0, 4);
                for (uint k = 0; k < 3; ++k)
                {
                    out.indices.push_back(cursor + *rc::gen::inRange<uint>(0, window));
                }
            }
        }
        uint highest = 0;
        for (const uint index : out.indices)
        {
            highest = (std::max)(highest, index);
        }
        out.sourceCount = highest + 1u + *rc::gen::inRange<uint>(0, 3);
        return out;
    }

    struct windowedCase
    {
        clusterCase original;
        clusterCase windowed;
        std::vector<uint> windowTable;
        std::vector<uint> windowLocals;
        std::vector<uint> globalTable;
        std::vector<uint> sourceOf;
    };

    windowedCase windowCluster(const clusterCase& original)
    {
        windowedCase out;
        out.original = original;
        mr::buildMeshletWindowTable(original.indices, out.windowTable, out.windowLocals);
        out.windowed.sourceCount = original.sourceCount;
        out.sourceOf.resize(original.sourceCount);
        std::iota(out.sourceOf.begin(), out.sourceOf.end(), 0u);
        for (size_t e = 0; e < out.windowTable.size(); ++e)
        {
            const auto earlierEnd = out.windowTable.begin() + static_cast<std::ptrdiff_t>(e);
            const bool repeated = std::find(out.windowTable.begin(), earlierEnd, out.windowTable[e]) != earlierEnd;
            if (repeated)
            {
                out.globalTable.push_back(out.windowed.sourceCount);
                out.sourceOf.push_back(out.windowTable[e]);
                ++out.windowed.sourceCount;
            }
            else
            {
                out.globalTable.push_back(out.windowTable[e]);
            }
        }
        for (const uint local : out.windowLocals)
        {
            out.windowed.indices.push_back(local < out.globalTable.size() ? out.globalTable[local] : INVALID);
        }
        return out;
    }

    clusterCase windowFittingOriginal()
    {
        clusterCase cluster = randomCluster();
        for (;;)
        {
            std::vector<uint> table;
            std::vector<uint> locals;
            mr::buildMeshletWindowTable(cluster.indices, table, locals);
            if (table.size() <= LOCKED_VERTICES || cluster.indices.size() <= 3)
            {
                return cluster;
            }
            cluster.indices.resize(cluster.indices.size() - 3);
        }
    }

    clusterCase fittingCluster()
    {
        return windowCluster(windowFittingOriginal()).windowed;
    }

    std::string windowViolation(const std::vector<uint>& input, const std::vector<uint>& table, const std::vector<uint>& locals)
    {
        if (locals.size() != input.size())
        {
            return std::format("{} local indices for {} input indices", locals.size(), input.size());
        }
        if (table.size() > input.size())
        {
            return std::format("table holds {} entries for {} input indices", table.size(), input.size());
        }
        std::vector<bool> referenced(table.size(), false);
        uint tableSizeAfter = 0;
        for (size_t t = 0; t < input.size() / 3; ++t)
        {
            std::array<uint, 3> local = {};
            for (size_t k = 0; k < 3; ++k)
            {
                local[k] = locals[t * 3 + k];
                if (local[k] >= table.size())
                {
                    return std::format("triangle {} corner {} local {} is outside the table", t, k, local[k]);
                }
                if (table[local[k]] != input[t * 3 + k])
                {
                    return std::format("triangle {} corner {} maps to source {} instead of {}", t, k, table[local[k]], input[t * 3 + k]);
                }
                referenced[local[k]] = true;
                tableSizeAfter = (std::max)(tableSizeAfter, local[k] + 1u);
            }
            const uint lowest = (std::min)({ local[0], local[1], local[2] });
            const uint highest = (std::max)({ local[0], local[1], local[2] });
            if (highest - lowest > LOCKED_WINDOW)
            {
                return std::format("triangle {} spans {} local slots", t, highest - lowest);
            }
            for (const uint used : local)
            {
                for (uint newer = used + 1; newer < tableSizeAfter; ++newer)
                {
                    if (table[newer] == table[used])
                    {
                        return std::format("triangle {} uses local {} but a newer copy {} of source {} existed", t, used, newer, table[used]);
                    }
                }
            }
        }
        for (size_t i = 0; i < referenced.size(); ++i)
        {
            if (!referenced[i])
            {
                return std::format("table entry {} is never referenced", i);
            }
        }
        std::vector<uint> expectedFirstUse(table.size());
        std::iota(expectedFirstUse.begin(), expectedFirstUse.end(), 0u);
        if (firstUseOrder(locals) != expectedFirstUse)
        {
            return "table entries are not first referenced in append order";
        }
        return std::string();
    }

    encodedMeshlet encodeOk(const std::vector<uint>& indices, const uint sourceCount)
    {
        encodedMeshlet encoded;
        const encodeResult result = meshlet::encodeMeshlet(indices, sourceCount, encoded);
        if (result != encodeResult::ok)
        {
            ::test::recordFailure(__FILE__, __LINE__, std::format("encodeMeshlet returned {} for a valid cluster", static_cast<int>(result)));
        }
        return encoded;
    }

    bool sameMeshlet(const encodedMeshlet& a, const encodedMeshlet& b)
    {
        return a.vertexTable == b.vertexTable && a.triangleWords == b.triangleWords && a.triangleCount == b.triangleCount;
    }

    bool isCleared(const encodedMeshlet& encoded)
    {
        return encoded.vertexTable.empty() && encoded.triangleWords.empty() && encoded.triangleCount == 0;
    }

    encodedMeshlet dirtyMeshlet()
    {
        encodedMeshlet dirty;
        dirty.vertexTable = { 9u, 8u, 7u, 6u };
        dirty.triangleWords = { 0xDEADBEEFu, 0x12345678u };
        dirty.triangleCount = 3;
        return dirty;
    }

    encodeResult expectedStatus(const std::vector<uint>& indices, const uint sourceCount)
    {
        if (indices.empty())
        {
            return encodeResult::emptyCluster;
        }
        if (indices.size() % 3 != 0)
        {
            return encodeResult::notTriangleList;
        }
        if (indices.size() / 3 > LOCKED_TRIANGLES)
        {
            return encodeResult::tooManyTriangles;
        }
        for (const uint index : indices)
        {
            if (index >= sourceCount)
            {
                return encodeResult::sourceOutOfRange;
            }
        }
        return strictReferenceEncode(indices).status;
    }

    std::vector<uint> spanWindowPrefix()
    {
        std::vector<uint> prefix(30);
        std::iota(prefix.begin(), prefix.end(), 0u);
        prefix.insert(prefix.end(), { 30u, 31u, 31u });
        return prefix;
    }

    std::vector<uint> sequentialTriangles(const uint firstVertex, const uint vertexCount)
    {
        std::vector<uint> indices(vertexCount);
        std::iota(indices.begin(), indices.end(), firstVertex);
        return indices;
    }

    std::vector<uint> withTriangles(std::vector<uint> indices, const std::vector<uint>& extra)
    {
        indices.insert(indices.end(), extra.begin(), extra.end());
        return indices;
    }

    std::vector<uint> fanAroundCentre(const bool sharedRim, const uint triangleCount)
    {
        std::vector<uint> indices;
        for (uint i = 0; i < triangleCount; ++i)
        {
            indices.push_back(0u);
            if (sharedRim)
            {
                indices.push_back(i + 1u);
                indices.push_back(i + 2u);
            }
            else
            {
                indices.push_back(2u * i + 1u);
                indices.push_back(2u * i + 2u);
            }
        }
        return indices;
    }

    uint highestIndex(const std::vector<uint>& indices)
    {
        uint highest = 0;
        for (const uint index : indices)
        {
            highest = (std::max)(highest, index);
        }
        return highest;
    }

    struct byteAddressBufferModel
    {
        const std::vector<uint>* dwords = nullptr;

        uint Load(const uint byteAddress) const
        {
            const size_t index = byteAddress / 4u;
            if (byteAddress % 4u != 0u || index >= dwords->size())
            {
                return 0u;
            }
            return (*dwords)[index];
        }

        std::array<uint, 4> Load4(const uint byteAddress) const
        {
            return { Load(byteAddress), Load(byteAddress + 4u), Load(byteAddress + 8u), Load(byteAddress + 12u) };
        }
    };

    meshletHeader loadMeshletHeaderModel(const byteAddressBufferModel& headers, const uint globalClusterIndex)
    {
        const std::array<uint, 4> data = headers.Load4(globalClusterIndex * 16);
        meshletHeader header;
        header.vertexOffset = data[0];
        header.triangleOffset = data[1];
        header.vertexCount = data[2];
        header.triangleCount = data[3];
        return header;
    }

    uint loadMeshletSourceVertexModel(const byteAddressBufferModel& vertexTable, const meshletHeader& header, const uint localVertex)
    {
        return vertexTable.Load((header.vertexOffset + localVertex) * 4);
    }

    triangle loadMeshletTriangleModel(const byteAddressBufferModel& triangles, const meshletHeader& header, const uint localTri)
    {
        const uint bitOffset = localTri * MESHLET_TRIANGLE_BITS;
        const uint wordAddress = (header.triangleOffset + (bitOffset >> 5)) * 4;
        const uint shift = bitOffset & 31u;
        uint record = triangles.Load(wordAddress) >> shift;
        if (shift + MESHLET_TRIANGLE_BITS > 32u)
        {
            record |= triangles.Load(wordAddress + 4) << (32u - shift);
        }
        record &= (1u << MESHLET_TRIANGLE_BITS) - 1u;
        const uint base = record & ((1u << MESHLET_BASE_BITS) - 1u);
        const uint delta1 = (record >> MESHLET_BASE_BITS) & ((1u << MESHLET_DELTA_BITS) - 1u);
        const uint delta2 = (record >> (MESHLET_BASE_BITS + MESHLET_DELTA_BITS)) & ((1u << MESHLET_DELTA_BITS) - 1u);
        return { base, base + delta1, base + delta2 };
    }

    std::string readText(const std::filesystem::path& path)
    {
        std::ifstream stream(path, std::ios::binary);
        std::string out;
        char c = 0;
        while (stream.get(c))
        {
            out.push_back(c);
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
        const std::string text = readText(path);
        if (text.empty())
        {
            ::test::recordFailure(__FILE__, __LINE__, std::format("cannot read {} (run Tests.exe from Game)", path.generic_string()));
        }
        return withoutWhitespace(text);
    }

    std::string bodyFrom(const std::string& normalized, std::string_view signature)
    {
        const size_t start = normalized.find(signature);
        if (start == std::string::npos)
        {
            return std::string();
        }
        const size_t open = normalized.find('{', start);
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
                    return normalized.substr(start, i + 1 - start);
                }
            }
        }
        return std::string();
    }

    std::string withoutMeshletPrefix(std::string text)
    {
        const std::string prefix = "MESHLET_";
        size_t at = text.find(prefix);
        while (at != std::string::npos)
        {
            text.erase(at, prefix.size());
            at = text.find(prefix, at);
        }
        return text;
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

    std::vector<std::string> splitLines(const std::string& text)
    {
        std::vector<std::string> lines;
        std::string current;
        for (const char c : text)
        {
            if (c == '\n')
            {
                lines.push_back(current);
                current.clear();
            }
            else if (c != '\r')
            {
                current.push_back(c);
            }
        }
        lines.push_back(current);
        return lines;
    }

    std::string trimmed(const std::string& line)
    {
        const size_t first = line.find_first_not_of(" \t");
        if (first == std::string::npos)
        {
            return std::string();
        }
        return line.substr(first);
    }

    std::vector<std::string> enclosingConditions(const std::vector<std::string>& lines, const size_t lineIndex)
    {
        std::vector<std::string> stack;
        for (size_t i = 0; i < lineIndex && i < lines.size(); ++i)
        {
            const std::string line = trimmed(lines[i]);
            if (line.rfind("#endif", 0) == 0)
            {
                if (!stack.empty())
                {
                    stack.pop_back();
                }
            }
            else if (line.rfind("#if", 0) == 0)
            {
                stack.push_back(line);
            }
        }
        return stack;
    }

    std::vector<size_t> linesContaining(const std::vector<std::string>& lines, std::string_view needle)
    {
        std::vector<size_t> found;
        for (size_t i = 0; i < lines.size(); ++i)
        {
            if (lines[i].find(needle) != std::string::npos)
            {
                found.push_back(i);
            }
        }
        return found;
    }

    std::set<std::string> meshletTokens(const std::string& text)
    {
        std::set<std::string> tokens;
        size_t at = text.find("MESHLET_");
        while (at != std::string::npos)
        {
            size_t end = at;
            while (end < text.size() && ((text[end] >= 'A' && text[end] <= 'Z') || text[end] == '_'))
            {
                ++end;
            }
            tokens.insert(text.substr(at, end - at));
            at = text.find("MESHLET_", end);
        }
        return tokens;
    }

    constexpr std::string_view HLSL_HEADER_BODY =
        "meshletHeaderloadMeshletHeader(ByteAddressBufferheaders,uintglobalClusterIndex){"
        "uint4data=headers.Load4(globalClusterIndex*16);"
        "meshletHeaderheader;"
        "header.vertexOffset=data.x;"
        "header.triangleOffset=data.y;"
        "header.vertexCount=data.z;"
        "header.triangleCount=data.w;"
        "returnheader;}";

    constexpr std::string_view HLSL_SOURCE_VERTEX_BODY =
        "uintloadMeshletSourceVertex(ByteAddressBuffervertexTable,meshletHeaderheader,uintlocalVertex){"
        "returnvertexTable.Load((header.vertexOffset+localVertex)*4);}";

    constexpr std::string_view HLSL_TRIANGLE_BODY =
        "uint3loadMeshletTriangle(ByteAddressBuffertriangles,meshletHeaderheader,uintlocalTri){"
        "uintbitOffset=localTri*MESHLET_TRIANGLE_BITS;"
        "uintwordAddress=(header.triangleOffset+(bitOffset>>5))*4;"
        "uintshift=bitOffset&31u;"
        "uintrecord=triangles.Load(wordAddress)>>shift;"
        "if(shift+MESHLET_TRIANGLE_BITS>32u){record|=triangles.Load(wordAddress+4)<<(32u-shift);}"
        "record&=(1u<<MESHLET_TRIANGLE_BITS)-1u;"
        "uintbase=record&((1u<<MESHLET_BASE_BITS)-1u);"
        "uintdelta1=(record>>MESHLET_BASE_BITS)&((1u<<MESHLET_DELTA_BITS)-1u);"
        "uintdelta2=(record>>(MESHLET_BASE_BITS+MESHLET_DELTA_BITS))&((1u<<MESHLET_DELTA_BITS)-1u);"
        "returnuint3(base,base+delta1,base+delta2);}";

    constexpr std::string_view HLSL_STRUCT =
        "structmeshletHeader{uintvertexOffset;uinttriangleOffset;uintvertexCount;uinttriangleCount;};";
}

TEST(meshlet_p1_invariant_locked_format_constants)
{
    EXPECT_EQ(meshlet::DELTA_BITS, LOCKED_DELTA_BITS);
    EXPECT_EQ(meshlet::BASE_BITS, LOCKED_BASE_BITS);
    EXPECT_EQ(meshlet::TRIANGLE_BITS, LOCKED_RECORD_BITS);
    EXPECT_EQ(meshlet::RESERVED_BITS, 1u);
    EXPECT_EQ(meshlet::RESERVED_SHIFT, LOCKED_RESERVED_BIT);
    EXPECT_EQ(meshlet::RESERVED_SHIFT + meshlet::RESERVED_BITS, meshlet::TRIANGLE_BITS);
    EXPECT_EQ(meshlet::MAX_SPAN, LOCKED_WINDOW);
    EXPECT_EQ(meshlet::MAX_TRIANGLES, LOCKED_TRIANGLES);
    EXPECT_EQ(meshlet::MAX_TRIANGLES, THREADS_NUM_CLUSTERS);
    EXPECT_EQ(meshlet::MAX_VERTICES, LOCKED_VERTICES);
    EXPECT_EQ(meshlet::MAX_VERTICES, 1u << meshlet::BASE_BITS);
    EXPECT_EQ(meshlet::HEADER_DWORDS * 4u, 16u);
#if ENGINE_USE_MS
    EXPECT_EQ(meshlet::MAX_VERTICES, MESH_MS_MAX_VERTICES);
#endif // ENGINE_USE_MS
}

TEST(meshlet_p1_invariant_triangle_word_count_is_ceil_of_18_bits_per_triangle)
{
    EXPECT_EQ(meshlet::triangleWordCount(0), 0u);
    EXPECT_EQ(meshlet::triangleWordCount(1), 1u);
    EXPECT_EQ(meshlet::triangleWordCount(2), 2u);
    EXPECT_EQ(meshlet::triangleWordCount(16), 9u);
    EXPECT_EQ(meshlet::triangleWordCount(17), 10u);
    EXPECT_EQ(meshlet::triangleWordCount(64), 36u);
    EXPECT_EQ(meshlet::triangleWordCount(65), 37u);
    uint failures = 0;
    for (uint t = 0; t <= 4096; ++t)
    {
        const uint words = meshlet::triangleWordCount(t);
        const bool covers = static_cast<uint64_t>(words) * 32u >= static_cast<uint64_t>(t) * LOCKED_RECORD_BITS;
        const bool tight = words == 0u || static_cast<uint64_t>(words - 1u) * 32u < static_cast<uint64_t>(t) * LOCKED_RECORD_BITS;
        if (!covers || !tight || words != lockedWordCount(t))
        {
            ++failures;
        }
    }
    EXPECT_EQ(failures, 0u);
    const uint huge = (std::numeric_limits<uint>::max)();
    EXPECT_EQ(meshlet::triangleWordCount(huge), static_cast<uint>((static_cast<uint64_t>(huge) * LOCKED_RECORD_BITS + 31u) / 32u));
}

TEST(meshlet_p4_roundtrip_every_in_range_record_exhaustively)
{
    uint failures = 0;
    for (uint base = 0; base < (1u << LOCKED_BASE_BITS); ++base)
    {
        for (uint delta1 = 0; delta1 <= LOCKED_WINDOW; ++delta1)
        {
            for (uint delta2 = 0; delta2 <= LOCKED_WINDOW; ++delta2)
            {
                const uint record = meshlet::packTriangleRecord(base, delta1, delta2);
                uint b = 999;
                uint d1 = 999;
                uint d2 = 999;
                meshlet::unpackTriangleRecord(record, b, d1, d2);
                const bool fits = record < (1u << LOCKED_RESERVED_BIT);
                const bool layout = record == lockedRecord(base, delta1, delta2);
                if (!fits || !layout || b != base || d1 != delta1 || d2 != delta2)
                {
                    ++failures;
                }
            }
        }
    }
    EXPECT_EQ(failures, 0u);
}

TEST(meshlet_p6_pack_rejects_out_of_range_fields)
{
    EXPECT_EQ(meshlet::packTriangleRecord(0, 32, 0), INVALID);
    EXPECT_EQ(meshlet::packTriangleRecord(0, 0, 32), INVALID);
    EXPECT_EQ(meshlet::packTriangleRecord(128, 0, 0), INVALID);
    EXPECT_EQ(meshlet::packTriangleRecord(128, 31, 31), INVALID);
    EXPECT_EQ(meshlet::packTriangleRecord(INVALID, INVALID, INVALID), INVALID);
    EXPECT_EQ(meshlet::packTriangleRecord(127, 31, 31), 0x1FFFFu);
    EXPECT_EQ(meshlet::packTriangleRecord(127, 0, 0), 0x7Fu);
    EXPECT_EQ(meshlet::packTriangleRecord(0, 31, 0), 0xF80u);
    EXPECT_EQ(meshlet::packTriangleRecord(0, 0, 31), 0x1F000u);
    EXPECT_EQ(meshlet::packTriangleRecord(0, 0, 0), 0u);
}

TEST(meshlet_p6_pack_arbitrary_triples_reject_exactly_out_of_range)
{
    const auto property = [] {
        const uint base = *rc::gen::oneOf(rc::gen::inRange<uint>(0, 300), rc::gen::arbitrary<uint>());
        const uint delta1 = *rc::gen::oneOf(rc::gen::inRange<uint>(0, 40), rc::gen::arbitrary<uint>());
        const uint delta2 = *rc::gen::oneOf(rc::gen::inRange<uint>(0, 40), rc::gen::arbitrary<uint>());
        const uint record = meshlet::packTriangleRecord(base, delta1, delta2);
        const bool inRange = base < 128u && delta1 <= 31u && delta2 <= 31u;
        RC_ASSERT((record == INVALID) == !inRange);
        if (inRange)
        {
            uint b = 0;
            uint d1 = 0;
            uint d2 = 0;
            meshlet::unpackTriangleRecord(record, b, d1, d2);
            RC_ASSERT(b == base);
            RC_ASSERT(d1 == delta1);
            RC_ASSERT(d2 == delta2);
            RC_ASSERT((record >> LOCKED_RESERVED_BIT) == 0u);
        }
    };
    EXPECT_PROPERTY("packTriangleRecord rejects exactly the out-of-range triples and round-trips the rest", property);
}

TEST(meshlet_p4_roundtrip_header_pack_unpack_and_dword_order)
{
    const auto property = [] {
        meshletHeader header;
        header.vertexOffset = *rc::gen::arbitrary<uint>();
        header.triangleOffset = *rc::gen::arbitrary<uint>();
        header.vertexCount = *rc::gen::arbitrary<uint>();
        header.triangleCount = *rc::gen::arbitrary<uint>();
        std::array<uint, meshlet::HEADER_DWORDS> packed = { 1u, 2u, 3u, 4u };
        meshlet::packHeader(header, packed);
        RC_ASSERT(packed[0] == header.vertexOffset);
        RC_ASSERT(packed[1] == header.triangleOffset);
        RC_ASSERT(packed[2] == header.vertexCount);
        RC_ASSERT(packed[3] == header.triangleCount);
        RC_ASSERT(meshlet::unpackHeader(packed) == header);
    };
    EXPECT_PROPERTY("unpackHeader(packHeader(h)) == h with dwords in HLSL x,y,z,w order", property);
}

TEST(meshlet_p6_read_record_beyond_words_is_invalid)
{
    const std::vector<uint> words = { 0x86042080u, 0x00000000u };
    EXPECT_EQ(meshlet::readTriangleRecord(words, 0), 0x2080u);
    EXPECT_EQ(meshlet::readTriangleRecord(words, 1), 0x2181u);
    EXPECT_EQ(meshlet::readTriangleRecord(words, 2), 0u);
    EXPECT_EQ(meshlet::readTriangleRecord(words, 3), INVALID);
    EXPECT_EQ(meshlet::readTriangleRecord(words, INVALID), INVALID);
    EXPECT_EQ(meshlet::readTriangleRecord(std::span<const uint>(), 0), INVALID);
    const std::vector<uint> oneWord = { 0xFFFFFFFFu };
    EXPECT_EQ(meshlet::readTriangleRecord(oneWord, 0), 0x3FFFFu);
    EXPECT_EQ(meshlet::readTriangleRecord(oneWord, 1), INVALID);
    const triangle beyond = meshlet::decodeLocalTriangle(words, 3);
    EXPECT_TRUE(beyond == triangle({ INVALID, INVALID, INVALID }));
    const triangle second = meshlet::decodeLocalTriangle(words, 1);
    EXPECT_TRUE(second == triangle({ 1u, 4u, 3u }));
}

TEST(meshlet_p4_golden_straddling_record_joins_both_words)
{
    std::vector<uint> words = { 0u, 0u };
    words[0] = 0x1FFFu << 18;
    words[1] = 0x1Fu;
    EXPECT_EQ(meshlet::readTriangleRecord(words, 0), 0u);
    EXPECT_EQ(meshlet::readTriangleRecord(words, 1), 0x3DFFFu);
    EXPECT_EQ(meshlet::readTriangleRecord(words, 2), 1u);
    const triangle straddled = meshlet::decodeLocalTriangle(words, 1);
    const uint record = 0x3DFFFu;
    EXPECT_TRUE(straddled == triangle({ record & 0x7Fu, (record & 0x7Fu) + ((record >> 7) & 0x1Fu), (record & 0x7Fu) + ((record >> 12) & 0x1Fu) }));
    for (uint t = 0; t < 7; ++t)
    {
        std::vector<uint> stream(lockedWordCount(7), 0u);
        const uint planted = lockedRecord(100u + t, 31u - t, t);
        putRecordBits(stream, t, planted);
        for (uint other = 0; other < 7; ++other)
        {
            EXPECT_EQ(meshlet::readTriangleRecord(stream, other), other == t ? planted : 0u);
        }
    }
}

TEST(meshlet_p4_differential_read_record_matches_a_bit_by_bit_stream_reader)
{
    const auto property = [] {
        const std::vector<uint> words = *rc::gen::container<std::vector<uint>>(*rc::gen::inRange<size_t>(0, 40), rc::gen::arbitrary<uint>());
        const uint localTri = *rc::gen::oneOf(rc::gen::inRange<uint>(0, 80), rc::gen::arbitrary<uint>());
        const uint expected = getRecordBits(words, localTri);
        RC_ASSERT(meshlet::readTriangleRecord(words, localTri) == expected);
        const triangle decoded = meshlet::decodeLocalTriangle(words, localTri);
        if (expected == INVALID)
        {
            RC_ASSERT(decoded == triangle({ INVALID, INVALID, INVALID }));
        }
        else
        {
            RC_ASSERT(decoded == independentLocals(words, localTri));
        }
    };
    EXPECT_PROPERTY("readTriangleRecord returns the 18 stream bits at localTri * 18 and INVALID exactly when the record is not wholly inside the words", property);
}

TEST(meshlet_p4_golden_two_triangles_exact_bytes)
{
    const std::vector<uint> indices = { 0, 1, 2, 3, 1, 4 };
    const encodedMeshlet encoded = encodeOk(indices, 5);
    EXPECT_TRUE(encoded.vertexTable == std::vector<uint>({ 0u, 1u, 2u, 3u, 4u }));
    EXPECT_TRUE(encoded.triangleWords == std::vector<uint>({ 0x86042080u, 0x00000000u }));
    EXPECT_EQ(encoded.triangleCount, 2u);
    std::vector<uint> decoded;
    EXPECT_TRUE(meshlet::decodeMeshlet(encoded, decoded));
    EXPECT_TRUE(decoded == std::vector<uint>({ 0u, 1u, 2u, 1u, 4u, 3u }));
}

TEST(meshlet_p4_golden_rotation_picks_first_occurrence_of_minimum)
{
    const std::vector<uint> indices = { 7, 7, 7, 9, 7, 7 };
    const encodedMeshlet encoded = encodeOk(indices, 10);
    EXPECT_TRUE(encoded.vertexTable == std::vector<uint>({ 7u, 9u }));
    EXPECT_TRUE(encoded.triangleWords == std::vector<uint>({ 0x40000000u, 0x00000000u }));
    EXPECT_EQ(meshlet::readTriangleRecord(encoded.triangleWords, 1), 0x1000u);
    std::vector<uint> decoded;
    EXPECT_TRUE(meshlet::decodeMeshlet(encoded, decoded));
    EXPECT_TRUE(decoded == std::vector<uint>({ 7u, 7u, 7u, 7u, 7u, 9u }));
}

TEST(meshlet_p6_degenerate_all_corners_equal)
{
    const std::vector<uint> indices = { 5, 5, 5 };
    const encodedMeshlet encoded = encodeOk(indices, 6);
    EXPECT_TRUE(encoded.vertexTable == std::vector<uint>({ 5u }));
    EXPECT_TRUE(encoded.triangleWords == std::vector<uint>({ 0u }));
    EXPECT_TRUE(meshlet::validateMeshlet(encoded).empty());
    std::vector<uint> decoded;
    EXPECT_TRUE(meshlet::decodeMeshlet(encoded, decoded));
    EXPECT_TRUE(decoded == indices);
}

TEST(meshlet_p1_window_span_31_fits_and_span_32_is_rejected_until_the_baker_windows_it)
{
    const std::vector<uint> fits = withTriangles(sequentialTriangles(0u, 30u), { 30u, 30u, 30u, 0u, 31u, 30u });
    const encodedMeshlet fitMeshlet = encodeOk(fits, 32);
    EXPECT_EQ(fitMeshlet.vertexTable.size(), size_t{ 32 });
    EXPECT_TRUE(fitMeshlet.vertexTable == firstUseOrder(fits));
    EXPECT_EQ(meshlet::readTriangleRecord(fitMeshlet.triangleWords, 11), 0x1EF80u);
    EXPECT_EQ(meshlet::readTriangleRecord(fitMeshlet.triangleWords, 11), lockedRecord(0u, 31u, 30u));

    std::vector<uint> overflows = fits;
    overflows.insert(overflows.end(), { 0u, 32u, 31u });
    encodedMeshlet rejected = dirtyMeshlet();
    EXPECT_TRUE(meshlet::encodeMeshlet(overflows, 33, rejected) == encodeResult::spanExceeded);
    EXPECT_TRUE(isCleared(rejected));

    const windowedCase windowed = windowCluster(clusterCase{ overflows, 33u });
    EXPECT_EQ(windowed.windowTable.size(), size_t{ 34 });
    if (windowed.windowTable.size() == 34 && windowed.windowLocals.size() == overflows.size())
    {
        EXPECT_EQ(windowed.windowTable[32], 0u);
        EXPECT_EQ(windowed.windowTable[33], 32u);
        EXPECT_TRUE(std::vector<uint>(windowed.windowLocals.begin() + 36, windowed.windowLocals.end()) == std::vector<uint>({ 32u, 33u, 31u }));
    }
    EXPECT_EQ(windowed.windowed.sourceCount, 34u);
    const encodedMeshlet overMeshlet = encodeOk(windowed.windowed.indices, windowed.windowed.sourceCount);
    EXPECT_TRUE(overMeshlet.vertexTable.size() == size_t{ 34 });
    if (overMeshlet.vertexTable.size() == 34)
    {
        EXPECT_EQ(overMeshlet.vertexTable[32], 33u);
        EXPECT_EQ(overMeshlet.vertexTable[33], 32u);
    }
    EXPECT_EQ(meshlet::readTriangleRecord(overMeshlet.triangleWords, 12), lockedRecord(31u, 1u, 2u));
    EXPECT_TRUE(roundTripViolation(windowed.windowed.indices, overMeshlet).empty());
    EXPECT_TRUE(invariantViolation(windowed.windowed.indices, overMeshlet).empty());
}

TEST(meshlet_p6_fan_of_64_triangles_around_one_centre_shared_rim)
{
    const std::vector<uint> fan = fanAroundCentre(true, 64);
    encodedMeshlet rejected = dirtyMeshlet();
    EXPECT_TRUE(meshlet::encodeMeshlet(fan, highestIndex(fan) + 1u, rejected) == encodeResult::spanExceeded);
    EXPECT_TRUE(isCleared(rejected));

    const windowedCase windowed = windowCluster(clusterCase{ fan, highestIndex(fan) + 1u });
    const encodedMeshlet encoded = encodeOk(windowed.windowed.indices, windowed.windowed.sourceCount);
    EXPECT_EQ(encoded.triangleCount, 64u);
    EXPECT_TRUE(encoded.vertexTable.size() <= size_t{ LOCKED_VERTICES });
    EXPECT_TRUE(encoded.vertexTable.size() > distinctCount(fan));
    EXPECT_EQ(encoded.vertexTable.size(), distinctCount(windowed.windowed.indices));
    EXPECT_EQ(encoded.vertexTable.size(), windowed.windowTable.size());
    EXPECT_TRUE(roundTripViolation(windowed.windowed.indices, encoded).empty());
    EXPECT_TRUE(invariantViolation(windowed.windowed.indices, encoded).empty());
    const referenceMeshlet reference = referenceEncode(fan);
    EXPECT_TRUE(windowed.windowTable == reference.table);
    EXPECT_TRUE(windowed.windowLocals == reference.locals);
    EXPECT_TRUE(encoded.vertexTable == windowed.globalTable);
    EXPECT_TRUE(encoded.triangleWords == reference.words);
    EXPECT_EQ(windowed.windowed.sourceCount - (highestIndex(fan) + 1u), reference.duplicates);
}

TEST(meshlet_p6_fan_of_42_triangles_around_one_centre_distinct_rim_fits_after_windowing)
{
    const std::vector<uint> fan = fanAroundCentre(false, 42);
    encodedMeshlet rejected = dirtyMeshlet();
    EXPECT_TRUE(meshlet::encodeMeshlet(fan, highestIndex(fan) + 1u, rejected) == encodeResult::spanExceeded);
    EXPECT_TRUE(isCleared(rejected));

    const windowedCase windowed = windowCluster(clusterCase{ fan, highestIndex(fan) + 1u });
    EXPECT_TRUE(windowed.windowTable.size() >= size_t{ 34 });
    if (windowed.windowTable.size() >= 34)
    {
        EXPECT_EQ(windowed.windowTable[31], 0u);
        EXPECT_EQ(windowed.windowTable[32], 31u);
        EXPECT_EQ(windowed.windowTable[33], 32u);
    }
    const encodedMeshlet encoded = encodeOk(windowed.windowed.indices, windowed.windowed.sourceCount);
    EXPECT_EQ(encoded.triangleCount, 42u);
    EXPECT_TRUE(encoded.vertexTable.size() <= size_t{ LOCKED_VERTICES });
    EXPECT_TRUE(encoded.vertexTable.size() > distinctCount(fan));
    EXPECT_EQ(encoded.vertexTable.size(), distinctCount(windowed.windowed.indices));
    EXPECT_EQ(encoded.vertexTable.size(), windowed.windowTable.size());
    if (encoded.vertexTable.size() >= 34)
    {
        EXPECT_EQ(encoded.vertexTable[31], highestIndex(fan) + 1u);
        EXPECT_EQ(encoded.vertexTable[32], 31u);
        EXPECT_EQ(encoded.vertexTable[33], 32u);
    }
    EXPECT_EQ(meshlet::readTriangleRecord(encoded.triangleWords, 15), lockedRecord(31u, 1u, 2u));
    EXPECT_TRUE(roundTripViolation(windowed.windowed.indices, encoded).empty());
    EXPECT_TRUE(invariantViolation(windowed.windowed.indices, encoded).empty());
    const referenceMeshlet reference = referenceEncode(fan);
    EXPECT_TRUE(windowed.windowTable == reference.table);
    EXPECT_TRUE(encoded.triangleWords == reference.words);
}

TEST(meshlet_p6_fan_of_64_triangles_with_129_distinct_vertices_exceeds_the_vertex_table_even_after_windowing)
{
    std::vector<uint> reversed;
    for (uint i = 0; i < 64; ++i)
    {
        reversed.insert(reversed.end(), { 2u * i + 2u, 2u * i + 1u, 0u });
    }
    for (const std::vector<uint>& fan : { fanAroundCentre(false, 64), reversed })
    {
        EXPECT_EQ(distinctCount(fan), size_t{ 129 });
        encodedMeshlet raw = dirtyMeshlet();
        EXPECT_TRUE(meshlet::encodeMeshlet(fan, highestIndex(fan) + 1u, raw) == encodeResult::spanExceeded);
        EXPECT_TRUE(isCleared(raw));

        const windowedCase windowed = windowCluster(clusterCase{ fan, highestIndex(fan) + 1u });
        EXPECT_TRUE(windowViolation(fan, windowed.windowTable, windowed.windowLocals).empty());
        EXPECT_TRUE(windowed.windowTable.size() > size_t{ LOCKED_VERTICES });
        encodedMeshlet baked = dirtyMeshlet();
        EXPECT_TRUE(meshlet::encodeMeshlet(windowed.windowed.indices, windowed.windowed.sourceCount, baked) == encodeResult::tooManyVertices);
        EXPECT_TRUE(isCleared(baked));
        EXPECT_TRUE(strictReferenceEncode(windowed.windowed.indices).status == encodeResult::tooManyVertices);
    }
}

TEST(meshlet_p6_two_pivot_fan_of_64_triangles_fits_after_windowing)
{
    std::vector<uint> twoPivots;
    for (uint i = 0; i < 64; ++i)
    {
        twoPivots.insert(twoPivots.end(), { 0u, 1u, i + 2u });
    }
    encodedMeshlet rejected = dirtyMeshlet();
    EXPECT_TRUE(meshlet::encodeMeshlet(twoPivots, highestIndex(twoPivots) + 1u, rejected) == encodeResult::spanExceeded);
    EXPECT_TRUE(isCleared(rejected));

    const windowedCase windowed = windowCluster(clusterCase{ twoPivots, highestIndex(twoPivots) + 1u });
    EXPECT_TRUE(windowViolation(twoPivots, windowed.windowTable, windowed.windowLocals).empty());
    const encodedMeshlet encoded = encodeOk(windowed.windowed.indices, windowed.windowed.sourceCount);
    EXPECT_TRUE(encoded.vertexTable.size() <= size_t{ LOCKED_VERTICES });
    EXPECT_TRUE(roundTripViolation(windowed.windowed.indices, encoded).empty());
    EXPECT_TRUE(invariantViolation(windowed.windowed.indices, encoded).empty());
    EXPECT_TRUE(encoded.triangleWords == referenceEncode(twoPivots).words);
}

TEST(meshlet_p6_degenerate_inputs_return_the_named_status_and_clear_output)
{
    struct caseRow
    {
        std::vector<uint> indices;
        uint sourceCount;
        encodeResult expected;
    };
    std::vector<uint> sixtyFive;
    std::vector<uint> sixtyFour;
    for (uint i = 0; i < 65 * 3; ++i)
    {
        sixtyFive.push_back(i % 7u);
        if (i < 64 * 3)
        {
            sixtyFour.push_back(i % 7u);
        }
    }
    const std::vector<caseRow> rows = {
        { {}, 10u, encodeResult::emptyCluster },
        { {}, 0u, encodeResult::emptyCluster },
        { { 1u }, 10u, encodeResult::notTriangleList },
        { { 1u, 2u }, 10u, encodeResult::notTriangleList },
        { { 1u, 2u, 3u, 4u }, 10u, encodeResult::notTriangleList },
        { { 1u, 2u, 3u, 4u, 5u }, 10u, encodeResult::notTriangleList },
        { sixtyFive, 10u, encodeResult::tooManyTriangles },
        { { 0u, 1u, 10u }, 10u, encodeResult::sourceOutOfRange },
        { { 0u, 0u, 0u }, 0u, encodeResult::sourceOutOfRange },
        { { INVALID, 0u, 1u }, INVALID, encodeResult::sourceOutOfRange },
        { { INVALID - 1u, 0u, 1u }, INVALID, encodeResult::ok },
        { sixtyFour, 7u, encodeResult::ok },
        { withTriangles(spanWindowPrefix(), { 0u, 1u, 32u }), 33u, encodeResult::spanExceeded },
        { withTriangles(spanWindowPrefix(), { 0u, 32u, 1u }), 33u, encodeResult::spanExceeded },
        { withTriangles(spanWindowPrefix(), { 32u, 0u, 1u }), 33u, encodeResult::spanExceeded },
        { withTriangles(spanWindowPrefix(), { 0u, 32u, 1u, 2u, 3u, 4u }), 33u, encodeResult::spanExceeded },
        { withTriangles(spanWindowPrefix(), { 1u, 0u, 31u }), 33u, encodeResult::ok },
        { withTriangles(spanWindowPrefix(), { 1u, 32u, 2u }), 33u, encodeResult::ok },
        { withTriangles(spanWindowPrefix(), { 0u, 1u, 32u }), 32u, encodeResult::sourceOutOfRange },
        { fanAroundCentre(true, 64), 66u, encodeResult::spanExceeded },
        { fanAroundCentre(true, 65), 67u, encodeResult::tooManyTriangles },
        { withTriangles(spanWindowPrefix(), { 0u, 1u, 32u, 0u }), 33u, encodeResult::notTriangleList },
        { sequentialTriangles(0u, 129u), 129u, encodeResult::tooManyVertices },
        { sequentialTriangles(0u, 129u), 128u, encodeResult::sourceOutOfRange },
        { withTriangles(sequentialTriangles(0u, 126u), { 126u, 127u, 127u }), 128u, encodeResult::ok },
        { withTriangles(sequentialTriangles(0u, 126u), { 126u, 127u, 127u, 0u, 1u, 2u, 127u, 126u, 125u }), 128u, encodeResult::ok },
        { withTriangles(sequentialTriangles(0u, 126u), { 126u, 127u, 127u, 127u, 127u, 128u }), 129u, encodeResult::tooManyVertices },
        { withTriangles(sequentialTriangles(0u, 126u), { 126u, 127u, 127u, 0u, 128u, 129u }), 130u, encodeResult::tooManyVertices },
        { withTriangles(sequentialTriangles(0u, 126u), { 126u, 127u, 127u, 0u, 128u, 129u }), 129u, encodeResult::sourceOutOfRange },
        { fanAroundCentre(false, 64), 129u, encodeResult::spanExceeded },
    };
    for (size_t i = 0; i < rows.size(); ++i)
    {
        encodedMeshlet out = dirtyMeshlet();
        const encodeResult result = meshlet::encodeMeshlet(rows[i].indices, rows[i].sourceCount, out);
        if (result != rows[i].expected)
        {
            ::test::recordFailure(__FILE__, __LINE__, std::format("row {}: encodeMeshlet returned {}, expected {}", i, static_cast<int>(result), static_cast<int>(rows[i].expected)));
            continue;
        }
        if (result == encodeResult::ok)
        {
            EXPECT_TRUE(roundTripViolation(rows[i].indices, out).empty());
            EXPECT_TRUE(invariantViolation(rows[i].indices, out).empty());
        }
        else
        {
            EXPECT_TRUE(isCleared(out));
        }
    }
}

TEST(meshlet_p6_hostile_meshlets_are_rejected_by_validate_and_decode)
{
    const std::vector<uint> indices = { 0, 1, 2, 3, 1, 4, 4, 5, 3 };
    const encodedMeshlet good = encodeOk(indices, 6);
    EXPECT_TRUE(meshlet::validateMeshlet(good).empty());

    EXPECT_EQ(good.triangleWords.size(), size_t{ 2 });

    encodedMeshlet badBase = good;
    badBase.triangleWords[0] = (badBase.triangleWords[0] & ~0x7Fu) | 0x7Fu;
    std::vector<uint> decoded = { 1u };
    EXPECT_FALSE(meshlet::validateMeshlet(badBase).empty());
    EXPECT_FALSE(meshlet::decodeMeshlet(badBase, decoded));
    EXPECT_TRUE(decoded.empty());

    encodedMeshlet badDelta = good;
    badDelta.triangleWords[0] = (badDelta.triangleWords[0] & ~0x3FFFFu) | lockedRecord(2u, 0u, 31u);
    decoded = { 1u };
    EXPECT_FALSE(meshlet::validateMeshlet(badDelta).empty());
    EXPECT_FALSE(meshlet::decodeMeshlet(badDelta, decoded));
    EXPECT_TRUE(decoded.empty());

    encodedMeshlet shortWords = good;
    shortWords.triangleWords.pop_back();
    decoded = { 1u };
    EXPECT_FALSE(meshlet::validateMeshlet(shortWords).empty());
    EXPECT_FALSE(meshlet::decodeMeshlet(shortWords, decoded));
    EXPECT_TRUE(decoded.empty());

    encodedMeshlet extraWord = good;
    extraWord.triangleWords.push_back(0u);
    EXPECT_FALSE(meshlet::validateMeshlet(extraWord).empty());

    encodedMeshlet trailingBits = good;
    trailingBits.triangleWords.back() |= 1u << 22;
    EXPECT_FALSE(meshlet::validateMeshlet(trailingBits).empty());

    encodedMeshlet highestTrailingBit = good;
    highestTrailingBit.triangleWords.back() |= 1u << 31;
    EXPECT_FALSE(meshlet::validateMeshlet(highestTrailingBit).empty());

    for (const size_t reservedBit : { size_t{ 17 }, size_t{ 35 }, size_t{ 53 } })
    {
        encodedMeshlet reserved = good;
        reserved.triangleWords[reservedBit / 32] |= 1u << (reservedBit % 32);
        decoded = { 1u };
        EXPECT_FALSE(meshlet::validateMeshlet(reserved).empty());
        EXPECT_FALSE(meshlet::decodeMeshlet(reserved, decoded));
        EXPECT_TRUE(decoded.empty());
    }

    encodedMeshlet lastRecordTop = good;
    lastRecordTop.triangleWords.back() |= 1u << 20;
    decoded = { 1u };
    EXPECT_FALSE(meshlet::validateMeshlet(lastRecordTop).empty());
    EXPECT_FALSE(meshlet::decodeMeshlet(lastRecordTop, decoded));

    encodedMeshlet truncatedTable = good;
    truncatedTable.vertexTable.pop_back();
    decoded = { 1u };
    EXPECT_FALSE(meshlet::validateMeshlet(truncatedTable).empty());
    EXPECT_FALSE(meshlet::decodeMeshlet(truncatedTable, decoded));
    EXPECT_TRUE(decoded.empty());

    encodedMeshlet oversizedTable = good;
    oversizedTable.vertexTable.resize(3u * good.triangleCount + 1u, 0u);
    EXPECT_FALSE(meshlet::validateMeshlet(oversizedTable).empty());

    encodedMeshlet tooManyTriangles = good;
    tooManyTriangles.triangleCount = 65;
    tooManyTriangles.triangleWords.assign(lockedWordCount(65), 0u);
    tooManyTriangles.vertexTable.assign(1, 0u);
    decoded = { 1u };
    EXPECT_FALSE(meshlet::validateMeshlet(tooManyTriangles).empty());
    EXPECT_FALSE(meshlet::decodeMeshlet(tooManyTriangles, decoded));
    EXPECT_TRUE(decoded.empty());

    encodedMeshlet fullTable;
    fullTable.triangleCount = 64;
    fullTable.triangleWords.assign(lockedWordCount(64), 0u);
    fullTable.vertexTable.assign(LOCKED_VERTICES, 7u);
    EXPECT_TRUE(meshlet::validateMeshlet(fullTable).empty());
    decoded = { 1u };
    EXPECT_TRUE(meshlet::decodeMeshlet(fullTable, decoded));
    EXPECT_EQ(decoded.size(), size_t{ 192 });

    encodedMeshlet overfullTable = fullTable;
    overfullTable.vertexTable.push_back(7u);
    EXPECT_TRUE(overfullTable.vertexTable.size() <= 3u * static_cast<size_t>(overfullTable.triangleCount));
    decoded = { 1u };
    EXPECT_FALSE(meshlet::validateMeshlet(overfullTable).empty());
    EXPECT_FALSE(meshlet::decodeMeshlet(overfullTable, decoded));
    EXPECT_TRUE(decoded.empty());

    encodedMeshlet emptyTable = good;
    emptyTable.vertexTable.clear();
    decoded = { 1u };
    EXPECT_FALSE(meshlet::validateMeshlet(emptyTable).empty());
    EXPECT_FALSE(meshlet::decodeMeshlet(emptyTable, decoded));
    EXPECT_TRUE(decoded.empty());

    const encodedMeshlet empty;
    EXPECT_TRUE(meshlet::validateMeshlet(empty).empty());
    decoded = { 1u };
    EXPECT_TRUE(meshlet::decodeMeshlet(empty, decoded));
    EXPECT_TRUE(decoded.empty());
}

TEST(meshlet_p1_golden_vertex_table_is_distinct_sources_in_first_use_order)
{
    const std::vector<uint> indices = { 5, 3, 5, 3, 9, 1, 1, 5, 7 };
    encodedMeshlet encoded = dirtyMeshlet();
    EXPECT_TRUE(meshlet::encodeMeshlet(indices, 10, encoded) == encodeResult::ok);
    EXPECT_TRUE(encoded.vertexTable == std::vector<uint>({ 5u, 3u, 9u, 1u, 7u }));
    EXPECT_TRUE(encoded.triangleWords == std::vector<uint>({ 0x82040080u, 0x00032000u }));
    EXPECT_EQ(meshlet::readTriangleRecord(encoded.triangleWords, 0), lockedRecord(0u, 1u, 0u));
    EXPECT_EQ(meshlet::readTriangleRecord(encoded.triangleWords, 1), lockedRecord(1u, 1u, 2u));
    EXPECT_EQ(meshlet::readTriangleRecord(encoded.triangleWords, 2), lockedRecord(0u, 4u, 3u));
    EXPECT_EQ(encoded.triangleCount, 3u);
    EXPECT_TRUE(roundTripViolation(indices, encoded).empty());
    EXPECT_TRUE(invariantViolation(indices, encoded).empty());
}

TEST(meshlet_p6_span_32_on_either_delta_or_mid_stream_returns_spanExceeded_and_clears_dirty_output)
{
    const std::vector<std::vector<uint>> rejected = {
        withTriangles(spanWindowPrefix(), { 0u, 1u, 32u }),
        withTriangles(spanWindowPrefix(), { 0u, 32u, 1u }),
        withTriangles(spanWindowPrefix(), { 32u, 0u, 1u }),
        withTriangles(spanWindowPrefix(), { 0u, 32u, 1u, 2u, 3u, 4u, 5u, 5u, 5u }),
    };
    for (const std::vector<uint>& indices : rejected)
    {
        encodedMeshlet out = dirtyMeshlet();
        EXPECT_TRUE(meshlet::encodeMeshlet(indices, 33, out) == encodeResult::spanExceeded);
        EXPECT_TRUE(isCleared(out));
        encodedMeshlet filled = encodeOk(spanWindowPrefix(), 32);
        EXPECT_TRUE(meshlet::encodeMeshlet(indices, 33, filled) == encodeResult::spanExceeded);
        EXPECT_TRUE(isCleared(filled));
        EXPECT_TRUE(strictReferenceEncode(indices).status == encodeResult::spanExceeded);
    }

    const std::vector<uint> boundary = withTriangles(spanWindowPrefix(), { 1u, 0u, 31u, 1u, 32u, 2u });
    const encodedMeshlet fits = encodeOk(boundary, 33);
    EXPECT_EQ(fits.vertexTable.size(), size_t{ 33 });
    EXPECT_EQ(meshlet::readTriangleRecord(fits.triangleWords, 11), lockedRecord(0u, 31u, 1u));
    EXPECT_EQ(meshlet::readTriangleRecord(fits.triangleWords, 12), lockedRecord(1u, 31u, 1u));
    EXPECT_EQ(meshlet::readTriangleRecord(fits.triangleWords, 11), 0x1F80u);
    EXPECT_EQ(meshlet::readTriangleRecord(fits.triangleWords, 12), 0x1F81u);
    EXPECT_TRUE(invariantViolation(boundary, fits).empty());
}

TEST(meshlet_p1_differential_strict_encoder_matches_first_use_reference_on_arbitrary_clusters)
{
    const auto property = [] {
        const clusterCase cluster = randomCluster();
        encodedMeshlet encoded = dirtyMeshlet();
        const encodeResult result = meshlet::encodeMeshlet(cluster.indices, cluster.sourceCount, encoded);
        const strictMeshlet reference = strictReferenceEncode(cluster.indices);
        RC_ASSERT(result == reference.status);
        if (result == encodeResult::ok)
        {
            RC_ASSERT(encoded.vertexTable == reference.table);
            RC_ASSERT(encoded.triangleWords == reference.words);
            RC_ASSERT(invariantViolation(cluster.indices, encoded).empty());
            RC_ASSERT(roundTripViolation(cluster.indices, encoded).empty());
        }
        else
        {
            RC_ASSERT(isCleared(encoded));
        }
    };
    EXPECT_PROPERTY("encodeMeshlet lists distinct sources in first-use order, returns tooManyVertices once the table passes 128 and spanExceeded when a rotated delta exceeds 31, with a cleared output on either failure", property);
}

TEST(meshlet_p4_roundtrip_decode_of_encode_is_per_triangle_cyclic_rotation)
{
    const auto property = [] {
        const clusterCase cluster = fittingCluster();
        encodedMeshlet encoded;
        RC_ASSERT(meshlet::encodeMeshlet(cluster.indices, cluster.sourceCount, encoded) == encodeResult::ok);
        const std::string reason = roundTripViolation(cluster.indices, encoded);
        RC_ASSERT(reason.empty());
    };
    EXPECT_PROPERTY("decodeMeshlet(encodeMeshlet(x)) equals x up to per-triangle cyclic rotation for baker-windowed clusters", property);
}

TEST(meshlet_p1_invariant_encoder_output_satisfies_every_format_rule)
{
    const auto property = [] {
        const clusterCase cluster = fittingCluster();
        encodedMeshlet encoded;
        RC_ASSERT(meshlet::encodeMeshlet(cluster.indices, cluster.sourceCount, encoded) == encodeResult::ok);
        const std::string reason = invariantViolation(cluster.indices, encoded);
        RC_ASSERT(reason.empty());
    };
    EXPECT_PROPERTY("span <= 31, min-first, V <= min(3T, 128), reserved and padding bits zero, table = distinct sources in first-use order, every entry referenced, validate empty", property);
}

TEST(meshlet_p1_differential_windowed_cluster_encodes_to_the_sliding_window_reference_words)
{
    const auto property = [] {
        const clusterCase cluster = randomCluster();
        const windowedCase windowed = windowCluster(cluster);
        encodedMeshlet encoded;
        const encodeResult result = meshlet::encodeMeshlet(windowed.windowed.indices, windowed.windowed.sourceCount, encoded);
        if (windowed.windowTable.size() > LOCKED_VERTICES)
        {
            RC_ASSERT(result == encodeResult::tooManyVertices);
            RC_ASSERT(isCleared(encoded));
            return;
        }
        RC_ASSERT(result == encodeResult::ok);
        const referenceMeshlet reference = referenceEncode(cluster.indices);
        RC_ASSERT(encoded.vertexTable == windowed.globalTable);
        RC_ASSERT(encoded.triangleWords == reference.words);
        RC_ASSERT(encoded.triangleCount == static_cast<uint>(cluster.indices.size() / 3));
        std::vector<uint> sources;
        for (const uint entry : encoded.vertexTable)
        {
            RC_ASSERT(entry < windowed.sourceOf.size());
            sources.push_back(windowed.sourceOf[entry]);
        }
        RC_ASSERT(sources == reference.table);
    };
    EXPECT_PROPERTY("buildMeshletWindowTable + fresh-id relabel + strict encodeMeshlet reproduces the former sliding-window encoder byte for byte", property);
}

TEST(meshlet_p3_idempotence_encoding_twice_and_into_dirty_output_is_identical)
{
    const auto property = [] {
        const clusterCase cluster = *rc::gen::inRange(0, 2) == 0 ? fittingCluster() : randomCluster();
        encodedMeshlet first;
        encodedMeshlet second = dirtyMeshlet();
        const encodeResult firstResult = meshlet::encodeMeshlet(cluster.indices, cluster.sourceCount, first);
        RC_ASSERT(meshlet::encodeMeshlet(cluster.indices, cluster.sourceCount, second) == firstResult);
        RC_ASSERT(sameMeshlet(first, second));
        encodedMeshlet third = first;
        RC_ASSERT(meshlet::encodeMeshlet(cluster.indices, cluster.sourceCount, third) == firstResult);
        RC_ASSERT(sameMeshlet(first, third));
    };
    EXPECT_PROPERTY("encodeMeshlet is deterministic and ignores prior contents of out, on fitting and rejected clusters", property);
}

TEST(meshlet_p3_reencoding_decoded_output_matches_the_strict_reference_and_round_trips_when_it_fits)
{
    const auto property = [] {
        const clusterCase cluster = fittingCluster();
        encodedMeshlet once;
        RC_ASSERT(meshlet::encodeMeshlet(cluster.indices, cluster.sourceCount, once) == encodeResult::ok);
        std::vector<uint> decoded;
        RC_ASSERT(meshlet::decodeMeshlet(once, decoded));
        RC_ASSERT(distinctCount(decoded) == distinctCount(cluster.indices));
        RC_ASSERT(std::set<uint>(decoded.begin(), decoded.end()) == std::set<uint>(cluster.indices.begin(), cluster.indices.end()));
        encodedMeshlet twice = dirtyMeshlet();
        const encodeResult result = meshlet::encodeMeshlet(decoded, cluster.sourceCount, twice);
        RC_ASSERT(result == strictReferenceEncode(decoded).status);
        if (result == encodeResult::ok)
        {
            RC_ASSERT(roundTripViolation(cluster.indices, twice).empty());
            RC_ASSERT(invariantViolation(decoded, twice).empty());
            RC_ASSERT(twice.triangleCount == once.triangleCount);
            RC_ASSERT(distinctCount(twice.vertexTable) == distinctCount(once.vertexTable));
        }
        else
        {
            RC_ASSERT(isCleared(twice));
        }
    };
    EXPECT_PROPERTY("encode(decode(encode(x))) follows the strict reference; when it fits it decodes to rotations of x and keeps every invariant", property);
}

TEST(meshlet_p4_decode_of_a_baked_fan_returns_the_baked_ids_not_the_pre_window_sources)
{
    const std::vector<uint> fan = fanAroundCentre(true, 64);
    const uint originalCount = highestIndex(fan) + 1u;
    const windowedCase windowed = windowCluster(clusterCase{ fan, originalCount });
    const encodedMeshlet encoded = encodeOk(windowed.windowed.indices, windowed.windowed.sourceCount);
    std::vector<uint> decoded;
    EXPECT_TRUE(meshlet::decodeMeshlet(encoded, decoded));
    EXPECT_TRUE(roundTripViolation(windowed.windowed.indices, encoded).empty());
    EXPECT_EQ(distinctCount(decoded), distinctCount(windowed.windowed.indices));
    EXPECT_TRUE(distinctCount(decoded) > distinctCount(fan));
    EXPECT_TRUE(std::set<uint>(decoded.begin(), decoded.end()) == std::set<uint>(windowed.windowed.indices.begin(), windowed.windowed.indices.end()));
    size_t copiesSeen = 0;
    for (const uint id : std::set<uint>(decoded.begin(), decoded.end()))
    {
        if (id >= originalCount)
        {
            ++copiesSeen;
            EXPECT_TRUE(id < windowed.sourceOf.size() && windowed.sourceOf[id] < originalCount);
        }
    }
    EXPECT_EQ(copiesSeen, static_cast<size_t>(windowed.windowed.sourceCount - originalCount));
    EXPECT_TRUE(copiesSeen > 0);
    std::vector<uint> resolved;
    for (const uint id : decoded)
    {
        resolved.push_back(id < windowed.sourceOf.size() ? windowed.sourceOf[id] : INVALID);
    }
    for (uint t = 0; t < 64; ++t)
    {
        EXPECT_TRUE(isCyclicRotation(inputTriangle(fan, t), inputTriangle(resolved, t)));
    }
}

TEST(meshlet_p3_golden_reencoding_a_rotated_decode_can_exceed_the_window)
{
    std::vector<uint> indices = { 0, 1, 2, 3, 2, 4 };
    for (uint v = 5; v < 35; v += 3)
    {
        indices.insert(indices.end(), { v, v + 1u, v + 2u });
    }
    indices.insert(indices.end(), { 4u, 35u, 35u });
    const encodedMeshlet once = encodeOk(indices, 36);
    EXPECT_EQ(once.triangleCount, 13u);
    EXPECT_EQ(meshlet::readTriangleRecord(once.triangleWords, 12), lockedRecord(4u, 31u, 31u));
    std::vector<uint> decoded;
    EXPECT_TRUE(meshlet::decodeMeshlet(once, decoded));
    std::vector<uint> expectedDecode = { 0, 1, 2, 2, 4, 3 };
    for (uint v = 5; v < 35; v += 3)
    {
        expectedDecode.insert(expectedDecode.end(), { v, v + 1u, v + 2u });
    }
    expectedDecode.insert(expectedDecode.end(), { 4u, 35u, 35u });
    EXPECT_TRUE(decoded == expectedDecode);
    EXPECT_TRUE(roundTripViolation(indices, once).empty());

    encodedMeshlet twice = dirtyMeshlet();
    EXPECT_TRUE(meshlet::encodeMeshlet(decoded, 36, twice) == encodeResult::spanExceeded);
    EXPECT_TRUE(isCleared(twice));
    EXPECT_TRUE(strictReferenceEncode(decoded).status == encodeResult::spanExceeded);
}

TEST(meshlet_p2_metamorphic_constant_offset_shifts_table_and_keeps_words)
{
    const auto property = [] {
        const clusterCase cluster = *rc::gen::inRange(0, 2) == 0 ? fittingCluster() : randomCluster();
        const uint offset = *rc::gen::oneOf(rc::gen::inRange<uint>(1, 5000), rc::gen::inRange<uint>(0x7FFFFFFFu, 0xF0000000u));
        std::vector<uint> shifted = cluster.indices;
        for (uint& index : shifted)
        {
            index += offset;
        }
        encodedMeshlet base;
        encodedMeshlet moved;
        const encodeResult baseResult = meshlet::encodeMeshlet(cluster.indices, cluster.sourceCount, base);
        RC_ASSERT(meshlet::encodeMeshlet(shifted, cluster.sourceCount + offset, moved) == baseResult);
        RC_ASSERT(moved.triangleWords == base.triangleWords);
        RC_ASSERT(moved.triangleCount == base.triangleCount);
        RC_ASSERT(moved.vertexTable.size() == base.vertexTable.size());
        for (size_t i = 0; i < base.vertexTable.size(); ++i)
        {
            RC_ASSERT(moved.vertexTable[i] == base.vertexTable[i] + offset);
        }
    };
    EXPECT_PROPERTY("shifting every source by a constant only shifts the vertex table and never changes the status", property);
}

TEST(meshlet_p2_metamorphic_injective_relabel_maps_table_and_keeps_words)
{
    const auto property = [] {
        const clusterCase cluster = *rc::gen::inRange(0, 2) == 0 ? fittingCluster() : randomCluster();
        const std::vector<uint> keys = *rc::gen::container<std::vector<uint>>(cluster.sourceCount, rc::gen::arbitrary<uint>());
        std::vector<uint> label(cluster.sourceCount);
        for (uint i = 0; i < cluster.sourceCount; ++i)
        {
            label[i] = i;
        }
        std::stable_sort(label.begin(), label.end(), [&keys](const uint a, const uint b) { return keys[a] < keys[b]; });
        std::vector<uint> relabeled = cluster.indices;
        for (uint& index : relabeled)
        {
            index = label[index];
        }
        encodedMeshlet base;
        encodedMeshlet mapped;
        const encodeResult baseResult = meshlet::encodeMeshlet(cluster.indices, cluster.sourceCount, base);
        RC_ASSERT(meshlet::encodeMeshlet(relabeled, cluster.sourceCount, mapped) == baseResult);
        RC_ASSERT(mapped.triangleWords == base.triangleWords);
        RC_ASSERT(mapped.vertexTable.size() == base.vertexTable.size());
        for (size_t i = 0; i < base.vertexTable.size(); ++i)
        {
            RC_ASSERT(mapped.vertexTable[i] == label[base.vertexTable[i]]);
        }
    };
    EXPECT_PROPERTY("a permutation of source ids permutes the table entries and leaves the status and triangle stream alone", property);
}

TEST(meshlet_p2_metamorphic_larger_source_count_changes_nothing)
{
    const auto property = [] {
        const clusterCase cluster = *rc::gen::inRange(0, 2) == 0 ? fittingCluster() : randomCluster();
        const uint larger = *rc::gen::inRange<uint>(cluster.sourceCount, 0xFFFFFFFFu);
        encodedMeshlet tight;
        encodedMeshlet loose;
        const encodeResult tightResult = meshlet::encodeMeshlet(cluster.indices, cluster.sourceCount, tight);
        RC_ASSERT(meshlet::encodeMeshlet(cluster.indices, larger, loose) == tightResult);
        RC_ASSERT(sameMeshlet(tight, loose));
    };
    EXPECT_PROPERTY("sourceVertexCount only gates the range check", property);
}

TEST(meshlet_p2_metamorphic_triangle_prefix_encodes_to_a_prefix)
{
    const auto property = [] {
        const clusterCase cluster = fittingCluster();
        const uint triangleCount = static_cast<uint>(cluster.indices.size() / 3);
        const uint prefixTriangles = *rc::gen::inRange<uint>(1, triangleCount + 1);
        const std::vector<uint> prefix(cluster.indices.begin(), cluster.indices.begin() + static_cast<std::ptrdiff_t>(prefixTriangles) * 3);
        encodedMeshlet full;
        encodedMeshlet head;
        RC_ASSERT(meshlet::encodeMeshlet(cluster.indices, cluster.sourceCount, full) == encodeResult::ok);
        RC_ASSERT(meshlet::encodeMeshlet(prefix, cluster.sourceCount, head) == encodeResult::ok);
        RC_ASSERT(head.vertexTable.size() <= full.vertexTable.size());
        RC_ASSERT(std::equal(head.vertexTable.begin(), head.vertexTable.end(), full.vertexTable.begin()));
        for (uint t = 0; t < prefixTriangles; ++t)
        {
            RC_ASSERT(meshlet::readTriangleRecord(head.triangleWords, t) == meshlet::readTriangleRecord(full.triangleWords, t));
        }
    };
    EXPECT_PROPERTY("encoding the first k triangles of a fitting cluster fits and yields a prefix of the full table and the same first k records", property);
}

TEST(meshlet_p2_metamorphic_spanExceeded_is_monotone_in_appended_triangles)
{
    const auto property = [] {
        const clusterCase cluster = randomCluster();
        const uint triangleCount = static_cast<uint>(cluster.indices.size() / 3);
        const uint prefixTriangles = *rc::gen::inRange<uint>(1, triangleCount + 1);
        const std::vector<uint> prefix(cluster.indices.begin(), cluster.indices.begin() + static_cast<std::ptrdiff_t>(prefixTriangles) * 3);
        encodedMeshlet full;
        encodedMeshlet head;
        const encodeResult fullResult = meshlet::encodeMeshlet(cluster.indices, cluster.sourceCount, full);
        const encodeResult headResult = meshlet::encodeMeshlet(prefix, cluster.sourceCount, head);
        if (headResult == encodeResult::spanExceeded || headResult == encodeResult::tooManyVertices)
        {
            RC_ASSERT(fullResult == headResult);
        }
        if (fullResult == encodeResult::ok)
        {
            RC_ASSERT(headResult == encodeResult::ok);
        }
    };
    EXPECT_PROPERTY("a prefix that exceeds the window or the 128-entry table makes every extension fail with the same status; a fitting cluster has only fitting prefixes", property);
}

TEST(meshlet_p2_metamorphic_at_most_32_distinct_sources_always_fit)
{
    const auto property = [] {
        const uint triangleCount = *rc::gen::inRange<uint>(1, LOCKED_TRIANGLES + 1);
        const uint alphabet = *rc::gen::inRange<uint>(1, LOCKED_WINDOW + 2);
        const std::vector<uint> indices = *rc::gen::container<std::vector<uint>>(triangleCount * 3u, rc::gen::inRange<uint>(0, alphabet));
        encodedMeshlet encoded;
        RC_ASSERT(meshlet::encodeMeshlet(indices, alphabet, encoded) == encodeResult::ok);
        RC_ASSERT(encoded.vertexTable == firstUseOrder(indices));
        RC_ASSERT(encoded.vertexTable.size() == distinctCount(indices));
        RC_ASSERT(roundTripViolation(indices, encoded).empty());
        std::vector<uint> table;
        std::vector<uint> locals;
        mr::buildMeshletWindowTable(indices, table, locals);
        RC_ASSERT(table == encoded.vertexTable);
    };
    EXPECT_PROPERTY("a cluster with <= MAX_SPAN + 1 distinct vertices always encodes and the baker window adds no copy", property);
}

TEST(meshlet_p6_fuzz_arbitrary_index_lists_return_spec_status)
{
    const auto property = [] {
        const size_t length = *rc::gen::oneOf(rc::gen::inRange<size_t>(0, 12), rc::gen::inRange<size_t>(180, 200));
        const std::vector<uint> indices = *rc::gen::container<std::vector<uint>>(length, rc::gen::oneOf(rc::gen::inRange<uint>(0, 50), rc::gen::arbitrary<uint>()));
        const uint sourceCount = *rc::gen::oneOf(rc::gen::inRange<uint>(0, 60), rc::gen::arbitrary<uint>());
        encodedMeshlet out = dirtyMeshlet();
        const encodeResult result = meshlet::encodeMeshlet(indices, sourceCount, out);
        RC_ASSERT(result == expectedStatus(indices, sourceCount));
        if (result == encodeResult::ok)
        {
            RC_ASSERT(roundTripViolation(indices, out).empty());
            RC_ASSERT(invariantViolation(indices, out).empty());
        }
        else
        {
            RC_ASSERT(isCleared(out));
        }
    };
    EXPECT_PROPERTY("encodeMeshlet classifies arbitrary input per the plan (guards first, then per triangle tooManyVertices before spanExceeded) and never leaves stale output", property);
}

TEST(meshletWindow_p1_invariant_table_spans_newest_copy_and_round_trip_to_the_input)
{
    const auto property = [] {
        const clusterCase cluster = randomCluster();
        std::vector<uint> table = { 7u, 7u };
        std::vector<uint> locals = { 1u };
        mr::buildMeshletWindowTable(cluster.indices, table, locals);
        const std::string reason = windowViolation(cluster.indices, table, locals);
        if (!reason.empty())
        {
            RC_FAIL(reason);
        }
        RC_ASSERT(table.size() <= 3u * (cluster.indices.size() / 3));
        RC_ASSERT(distinctCount(table) == distinctCount(cluster.indices));
    };
    EXPECT_PROPERTY("buildMeshletWindowTable: every triangle spans <= 31 slots, V <= 3T, every entry referenced, newest copy used, entries first used in append order, table[local[i]] == input[i]", property);
}

TEST(meshletWindow_p1_differential_matches_the_sliding_window_reference_port)
{
    const auto property = [] {
        const clusterCase cluster = randomCluster();
        std::vector<uint> table;
        std::vector<uint> locals;
        mr::buildMeshletWindowTable(cluster.indices, table, locals);
        const referenceMeshlet reference = referenceEncode(cluster.indices);
        RC_ASSERT(table == reference.table);
        RC_ASSERT(locals == reference.locals);
        RC_ASSERT(table.size() - distinctCount(cluster.indices) == reference.duplicates);
    };
    EXPECT_PROPERTY("buildMeshletWindowTable equals a literal port of the plan's sliding-window algorithm (table, per-corner locals, copy count)", property);
}

TEST(meshletWindow_p3_no_copy_exactly_when_the_engine_accepts_and_windowing_twice_adds_nothing)
{
    const auto property = [] {
        const clusterCase cluster = randomCluster();
        const windowedCase windowed = windowCluster(cluster);
        encodedMeshlet encoded;
        const encodeResult strict = meshlet::encodeMeshlet(cluster.indices, cluster.sourceCount, encoded);
        const bool copied = windowed.windowTable.size() != distinctCount(cluster.indices);
        const encodeResult uncapped = strictReferenceEncode(cluster.indices, false).status;
        RC_ASSERT(copied == (uncapped == encodeResult::spanExceeded));
        if (strict == encodeResult::ok)
        {
            RC_ASSERT(!copied);
            RC_ASSERT(windowed.windowTable == encoded.vertexTable);
            RC_ASSERT(windowed.windowed.indices == cluster.indices);
        }
        if (strict == encodeResult::spanExceeded)
        {
            RC_ASSERT(copied);
        }
        if (!copied)
        {
            RC_ASSERT(windowed.windowed.indices == cluster.indices);
            RC_ASSERT((strict == encodeResult::ok) == (distinctCount(cluster.indices) <= LOCKED_VERTICES));
        }

        std::vector<uint> table;
        std::vector<uint> locals;
        mr::buildMeshletWindowTable(windowed.windowed.indices, table, locals);
        RC_ASSERT(table == windowed.globalTable);
        RC_ASSERT(locals == windowed.windowLocals);
        RC_ASSERT(distinctCount(table) == table.size());
    };
    EXPECT_PROPERTY("the baker copies a vertex iff some first-use triangle spans more than 31 slots (strict ok implies no copy, spanExceeded implies a copy, an uncopied cluster fails only on the 128 cap), and re-windowing a windowed cluster is the identity", property);
}

TEST(meshletWindow_p2_metamorphic_injective_relabel_keeps_locals_and_maps_the_table)
{
    const auto property = [] {
        const clusterCase cluster = randomCluster();
        const uint offset = *rc::gen::inRange<uint>(0, 0x80000000u);
        const uint stride = *rc::gen::element(1u, 3u, 7u);
        std::vector<uint> mapped = cluster.indices;
        for (uint& index : mapped)
        {
            index = index * stride + offset;
        }
        std::vector<uint> baseTable;
        std::vector<uint> baseLocals;
        std::vector<uint> mappedTable;
        std::vector<uint> mappedLocals;
        mr::buildMeshletWindowTable(cluster.indices, baseTable, baseLocals);
        mr::buildMeshletWindowTable(mapped, mappedTable, mappedLocals);
        RC_ASSERT(mappedLocals == baseLocals);
        RC_ASSERT(mappedTable.size() == baseTable.size());
        for (size_t i = 0; i < baseTable.size(); ++i)
        {
            RC_ASSERT(mappedTable[i] == baseTable[i] * stride + offset);
        }
    };
    EXPECT_PROPERTY("windowing depends only on source equality: an injective affine relabel keeps every local index and maps the table", property);
}

TEST(meshletWindow_p6_degenerate_inputs_clear_both_outputs)
{
    std::vector<uint> sixtyFive;
    std::vector<uint> sixtyFour;
    for (uint i = 0; i < 65 * 3; ++i)
    {
        sixtyFive.push_back(i);
        if (i < 64 * 3)
        {
            sixtyFour.push_back(i);
        }
    }
    const std::vector<std::vector<uint>> rejected = { {}, { 1u }, { 1u, 2u }, { 1u, 2u, 3u, 4u }, sixtyFive };
    for (const std::vector<uint>& input : rejected)
    {
        std::vector<uint> table = { 9u, 9u, 9u };
        std::vector<uint> locals = { 1u, 2u };
        mr::buildMeshletWindowTable(input, table, locals);
        EXPECT_TRUE(table.empty());
        EXPECT_TRUE(locals.empty());
    }

    std::vector<uint> table = { 9u };
    std::vector<uint> locals = { 9u };
    mr::buildMeshletWindowTable(sixtyFour, table, locals);
    EXPECT_EQ(table.size(), size_t{ 192 });
    EXPECT_TRUE(windowViolation(sixtyFour, table, locals).empty());

    const std::vector<uint> extremes = { INVALID, INVALID - 1u, 0u, INVALID, INVALID, INVALID };
    mr::buildMeshletWindowTable(extremes, table, locals);
    EXPECT_TRUE(table == std::vector<uint>({ INVALID, INVALID - 1u, 0u }));
    EXPECT_TRUE(locals == std::vector<uint>({ 0u, 1u, 2u, 0u, 0u, 0u }));

    const std::vector<uint> allSame(LOCKED_TRIANGLES * 3u, 42u);
    mr::buildMeshletWindowTable(allSame, table, locals);
    EXPECT_TRUE(table == std::vector<uint>({ 42u }));
    EXPECT_TRUE(locals == std::vector<uint>(LOCKED_TRIANGLES * 3u, 0u));
}

TEST(meshletWindow_p6_fuzz_arbitrary_index_lists_never_crash_and_fill_only_valid_lists)
{
    const auto property = [] {
        const size_t length = *rc::gen::oneOf(rc::gen::inRange<size_t>(0, 12), rc::gen::inRange<size_t>(180, 200));
        const std::vector<uint> indices = *rc::gen::container<std::vector<uint>>(length, rc::gen::oneOf(rc::gen::inRange<uint>(0, 50), rc::gen::arbitrary<uint>()));
        std::vector<uint> table = { 1u };
        std::vector<uint> locals = { 1u, 2u };
        mr::buildMeshletWindowTable(indices, table, locals);
        const bool valid = !indices.empty() && indices.size() % 3 == 0 && indices.size() / 3 <= LOCKED_TRIANGLES;
        if (!valid)
        {
            RC_ASSERT(table.empty());
            RC_ASSERT(locals.empty());
            return;
        }
        const std::string reason = windowViolation(indices, table, locals);
        if (!reason.empty())
        {
            RC_FAIL(reason);
        }
    };
    EXPECT_PROPERTY("buildMeshletWindowTable never crashes; invalid lists give empty outputs and valid lists satisfy every window rule", property);
}

TEST(meshlet_p6_fuzz_hostile_meshlets_never_crash_and_decode_only_table_entries)
{
    const auto property = [] {
        encodedMeshlet hostile;
        hostile.triangleCount = *rc::gen::oneOf(rc::gen::inRange<uint>(0, 70), rc::gen::arbitrary<uint>());
        hostile.vertexTable = *rc::gen::container<std::vector<uint>>(*rc::gen::inRange<size_t>(0, 200), rc::gen::arbitrary<uint>());
        hostile.triangleWords = *rc::gen::container<std::vector<uint>>(*rc::gen::inRange<size_t>(0, 40), rc::gen::arbitrary<uint>());
        const std::string reason = meshlet::validateMeshlet(hostile);
        std::vector<uint> decoded = { 1u, 2u, 3u };
        const bool ok = meshlet::decodeMeshlet(hostile, decoded);
        if (reason.empty())
        {
            RC_ASSERT(ok);
        }
        if (ok)
        {
            RC_ASSERT(decoded.size() == static_cast<size_t>(hostile.triangleCount) * 3u);
            for (const uint value : decoded)
            {
                RC_ASSERT(std::find(hostile.vertexTable.begin(), hostile.vertexTable.end(), value) != hostile.vertexTable.end());
            }
        }
        else
        {
            RC_ASSERT(decoded.empty());
        }
    };
    EXPECT_PROPERTY("validate/decode never crash on arbitrary meshlets; validate-clean implies decodable", property);
}

TEST(meshlet_p6_fuzz_mutated_encoder_output_is_caught)
{
    const auto property = [] {
        const clusterCase cluster = fittingCluster();
        encodedMeshlet encoded;
        RC_ASSERT(meshlet::encodeMeshlet(cluster.indices, cluster.sourceCount, encoded) == encodeResult::ok);
        const uint mode = *rc::gen::inRange<uint>(0, 3);
        std::vector<uint> decoded = { 1u };
        if (mode == 0)
        {
            const uint drop = *rc::gen::inRange<uint>(1, static_cast<uint>(encoded.vertexTable.size()) + 1u);
            encoded.vertexTable.resize(encoded.vertexTable.size() - drop);
            RC_ASSERT(!meshlet::validateMeshlet(encoded).empty());
            RC_ASSERT(!meshlet::decodeMeshlet(encoded, decoded));
            RC_ASSERT(decoded.empty());
        }
        else if (mode == 1)
        {
            const uint word = *rc::gen::inRange<uint>(0, static_cast<uint>(encoded.triangleWords.size()));
            const uint bit = *rc::gen::inRange<uint>(0, 32);
            encoded.triangleWords[word] ^= (1u << bit);
            const std::string reason = meshlet::validateMeshlet(encoded);
            const bool ok = meshlet::decodeMeshlet(encoded, decoded);
            if (reason.empty())
            {
                RC_ASSERT(ok);
            }
            const size_t streamBit = static_cast<size_t>(word) * 32u + bit;
            const size_t recordBits = static_cast<size_t>(encoded.triangleCount) * LOCKED_RECORD_BITS;
            const bool padding = streamBit >= recordBits;
            const bool reservedBit = !padding && (streamBit % LOCKED_RECORD_BITS) == LOCKED_RESERVED_BIT;
            if (padding || reservedBit)
            {
                RC_ASSERT(!reason.empty());
            }
            if (reservedBit)
            {
                RC_ASSERT(!ok);
                RC_ASSERT(decoded.empty());
            }
        }
        else
        {
            const uint extra = *rc::gen::inRange<uint>(1, 4);
            encoded.triangleCount = static_cast<uint>(encoded.triangleWords.size() * 32u / LOCKED_RECORD_BITS) + extra;
            RC_ASSERT(!meshlet::validateMeshlet(encoded).empty());
            RC_ASSERT(!meshlet::decodeMeshlet(encoded, decoded));
            RC_ASSERT(decoded.empty());
        }
    };
    EXPECT_PROPERTY("truncated tables, flipped padding or reserved bits and inflated triangle counts are rejected", property);
}

TEST(meshlet_p4_hlsl_model_matches_cpu_decode_on_arbitrary_words)
{
    const auto property = [] {
        const std::vector<uint> words = *rc::gen::container<std::vector<uint>>(*rc::gen::inRange<size_t>(1, 40), rc::gen::arbitrary<uint>());
        const uint offset = *rc::gen::inRange<uint>(0, 8);
        std::vector<uint> stream(offset, 0xCAFEF00Du);
        stream.insert(stream.end(), words.begin(), words.end());
        const byteAddressBufferModel triangles{ &stream };
        meshletHeader header;
        header.triangleOffset = offset;
        const uint recordsInWords = static_cast<uint>(words.size() * 32u / LOCKED_RECORD_BITS);
        RC_PRE(recordsInWords > 0u);
        const uint localTri = *rc::gen::inRange<uint>(0, recordsInWords);
        RC_ASSERT(loadMeshletTriangleModel(triangles, header, localTri) == meshlet::decodeLocalTriangle(words, localTri));
        RC_ASSERT(loadMeshletTriangleModel(triangles, header, localTri) == independentLocals(words, localTri));
    };
    EXPECT_PROPERTY("the HLSL loadMeshletTriangle model decodes the same local triangle as decodeLocalTriangle", property);
}

TEST(meshlet_p4_roundtrip_concatenated_global_streams_through_hlsl_model)
{
    const auto property = [] {
        const uint clusterBase = *rc::gen::inRange<uint>(0, 4);
        const uint clusterCount = *rc::gen::inRange<uint>(1, 6);
        std::vector<uint> headerStream((clusterBase + clusterCount) * meshlet::HEADER_DWORDS, 0u);
        std::vector<uint> vertexStream(*rc::gen::inRange<size_t>(0, 6), 0xBADu);
        std::vector<uint> triangleStream(*rc::gen::inRange<size_t>(0, 6), 0xFFFFFFFFu);
        std::vector<clusterCase> inputs(clusterCount);
        std::vector<encodedMeshlet> meshlets(clusterCount);
        std::vector<meshletHeader> expectedHeaders(clusterCount);
        for (uint c = 0; c < clusterCount; ++c)
        {
            const bool failed = *rc::gen::inRange<uint>(0, 5) == 0u;
            if (failed)
            {
                continue;
            }
            inputs[c] = fittingCluster();
            RC_ASSERT(meshlet::encodeMeshlet(inputs[c].indices, inputs[c].sourceCount, meshlets[c]) == encodeResult::ok);
            meshletHeader header;
            header.vertexOffset = static_cast<uint>(vertexStream.size());
            header.triangleOffset = static_cast<uint>(triangleStream.size());
            header.vertexCount = static_cast<uint>(meshlets[c].vertexTable.size());
            header.triangleCount = meshlets[c].triangleCount;
            expectedHeaders[c] = header;
            std::array<uint, meshlet::HEADER_DWORDS> packed = {};
            meshlet::packHeader(header, packed);
            std::copy(packed.begin(), packed.end(), headerStream.begin() + static_cast<std::ptrdiff_t>((clusterBase + c) * meshlet::HEADER_DWORDS));
            vertexStream.insert(vertexStream.end(), meshlets[c].vertexTable.begin(), meshlets[c].vertexTable.end());
            triangleStream.insert(triangleStream.end(), meshlets[c].triangleWords.begin(), meshlets[c].triangleWords.end());
        }
        const byteAddressBufferModel headers{ &headerStream };
        const byteAddressBufferModel vertices{ &vertexStream };
        const byteAddressBufferModel triangles{ &triangleStream };
        for (uint c = 0; c < clusterCount; ++c)
        {
            const meshletHeader header = loadMeshletHeaderModel(headers, clusterBase + c);
            RC_ASSERT(header == expectedHeaders[c]);
            std::vector<uint> decoded;
            RC_ASSERT(meshlet::decodeMeshlet(meshlets[c], decoded));
            RC_ASSERT(decoded.size() == static_cast<size_t>(header.triangleCount) * 3u);
            for (uint t = 0; t < header.triangleCount; ++t)
            {
                const triangle locals = loadMeshletTriangleModel(triangles, header, t);
                triangle sources = {};
                for (uint k = 0; k < 3; ++k)
                {
                    RC_ASSERT(locals[k] < header.vertexCount);
                    sources[k] = loadMeshletSourceVertexModel(vertices, header, locals[k]);
                    RC_ASSERT(sources[k] == decoded[t * 3u + k]);
                }
                RC_ASSERT(isCyclicRotation(inputTriangle(inputs[c].indices, t), sources));
            }
        }
    };
    EXPECT_PROPERTY("meshlets concatenated behind headers decode through the HLSL load model to rotations of each input", property);
}

TEST(meshlet_textpin_hlsl_load_functions_exact)
{
    const std::string hlsl = readNormalized(MESHLET_SHADER);
    EXPECT_EQ(bodyFrom(hlsl, "uint3loadMeshletTriangle("), std::string(HLSL_TRIANGLE_BODY));
    EXPECT_EQ(bodyFrom(hlsl, "meshletHeaderloadMeshletHeader("), std::string(HLSL_HEADER_BODY));
    EXPECT_EQ(bodyFrom(hlsl, "uintloadMeshletSourceVertex("), std::string(HLSL_SOURCE_VERTEX_BODY));
    EXPECT_EQ(countOccurrences(hlsl, HLSL_STRUCT), size_t{ 1 });
    EXPECT_EQ(countOccurrences(hlsl, "loadMeshletTriangle("), size_t{ 1 });
    EXPECT_EQ(countOccurrences(hlsl, "#include"), size_t{ 0 });
    EXPECT_EQ(countOccurrences(hlsl, "register("), size_t{ 0 });
}

TEST(meshlet_textpin_cpu_unpack_uses_the_hlsl_shift_and_mask_expressions)
{
    const std::string cpu = readNormalized(MESHLET_SOURCE);
    const std::string hlslTriangle(HLSL_TRIANGLE_BODY);
    const std::string readBody = bodyFrom(cpu, "uintreadTriangleRecord(");
    const std::string unpackBody = bodyFrom(cpu, "voidunpackTriangleRecord(");
    const std::string decodeBody = bodyFrom(cpu, "std::array<uint,3>decodeLocalTriangle(");
    EXPECT_FALSE(readBody.empty());
    EXPECT_FALSE(unpackBody.empty());
    EXPECT_FALSE(decodeBody.empty());

    struct pin
    {
        std::string hlslFragment;
        const std::string* cpuBody;
    };
    const std::vector<pin> pins = {
        { "bitOffset>>5", &readBody },
        { "bitOffset&31u", &readBody },
        { "shift+MESHLET_TRIANGLE_BITS>32u", &readBody },
        { "<<(32u-shift)", &readBody },
        { "(1u<<MESHLET_TRIANGLE_BITS)-1u", &readBody },
        { "base=record&((1u<<MESHLET_BASE_BITS)-1u);", &unpackBody },
        { "delta1=(record>>MESHLET_BASE_BITS)&((1u<<MESHLET_DELTA_BITS)-1u);", &unpackBody },
        { "delta2=(record>>(MESHLET_BASE_BITS+MESHLET_DELTA_BITS))&((1u<<MESHLET_DELTA_BITS)-1u);", &unpackBody },
        { "base,base+delta1,base+delta2", &decodeBody },
    };
    for (const pin& p : pins)
    {
        if (hlslTriangle.find(p.hlslFragment) == std::string::npos)
        {
            ::test::recordFailure(__FILE__, __LINE__, "pinned HLSL fragment missing: " + p.hlslFragment);
        }
        const std::string cpuFragment = withoutMeshletPrefix(p.hlslFragment);
        if (p.cpuBody->find(cpuFragment) == std::string::npos)
        {
            ::test::recordFailure(__FILE__, __LINE__, "CPU mirror lacks HLSL expression: " + cpuFragment);
        }
    }

    const std::string encodeBody = bodyFrom(cpu, "encodeResultencodeMeshlet(");
    EXPECT_FALSE(encodeBody.empty());
    for (const std::string_view writeStep : { std::string_view("bitOffset>>5"), std::string_view("bitOffset&31u"), std::string_view("record<<shift"), std::string_view("shift+TRIANGLE_BITS>32u"), std::string_view("record>>(32u-shift)") })
    {
        if (encodeBody.find(writeStep) == std::string::npos)
        {
            ::test::recordFailure(__FILE__, __LINE__, "encodeMeshlet does not write records with the HLSL bit layout: " + std::string(writeStep));
        }
    }
}

TEST(meshlet_textpin_shader_cpp_emits_every_meshlet_define_from_codec_constants_in_every_build)
{
    const std::string hlslRaw = readText(MESHLET_SHADER);
    const std::set<std::string> tokens = meshletTokens(hlslRaw);
    const std::set<std::string> expected = { "MESHLET_BASE_BITS", "MESHLET_DELTA_BITS", "MESHLET_TRIANGLE_BITS" };
    EXPECT_TRUE(tokens == expected);

    const std::string shaderRaw = readText(SHADER_SOURCE);
    EXPECT_FALSE(shaderRaw.empty());
    const std::string shader = withoutWhitespace(shaderRaw);
    const std::vector<std::string> lines = splitLines(shaderRaw);
    for (const std::string& token : expected)
    {
        const std::string statement = "defines.push_back(makeShaderDefine(L\"" + token + "\",meshlet::" + withoutMeshletPrefix(token) + "));";
        if (countOccurrences(shader, statement) != 1)
        {
            ::test::recordFailure(__FILE__, __LINE__, "expected exactly one " + statement);
        }
        const std::vector<size_t> at = linesContaining(lines, "L\"" + token + "\"");
        if (at.size() != 1 || !enclosingConditions(lines, at[0]).empty())
        {
            ::test::recordFailure(__FILE__, __LINE__, token + " define must appear once, outside every #if (both the VS and the mesh path decode meshlets)");
        }
    }
}

TEST(meshlet_textpin_common_hlsli_includes_meshlet_helper_once_ungated_and_no_other_shader_does)
{
    const std::string commonRaw = readText(COMMON_SHADER);
    EXPECT_FALSE(commonRaw.empty());
    const std::vector<std::string> lines = splitLines(commonRaw);
    const std::vector<size_t> at = linesContaining(lines, "meshlet.hlsli");
    EXPECT_EQ(at.size(), size_t{ 1 });
    if (at.size() == 1)
    {
        EXPECT_TRUE(enclosingConditions(lines, at[0]).empty());
        EXPECT_EQ(withoutWhitespace(lines[at[0]]), std::string("#include\"include\\meshlet.hlsli\""));
        EXPECT_TRUE(at[0] > 0 && withoutWhitespace(lines[at[0] - 1]) == std::string("#include\"globalbuffers.hlsli\""));
    }
    size_t includingFiles = 0;
    std::error_code error;
    for (const std::filesystem::directory_entry& entry : std::filesystem::recursive_directory_iterator(SHADER_SOURCE_DIR, error))
    {
        const std::string extension = entry.path().extension().string();
        if (!entry.is_regular_file() || (extension != ".hlsl" && extension != ".hlsli"))
        {
            continue;
        }
        if (readText(entry.path()).find("meshlet.hlsli") != std::string::npos)
        {
            ++includingFiles;
            EXPECT_TRUE(entry.path().filename() == std::filesystem::path("common.hlsli"));
        }
    }
    EXPECT_EQ(includingFiles, size_t{ 1 });
}
