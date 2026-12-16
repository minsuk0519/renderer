#include "property_harness.hpp"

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
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace
{
    using meshlet::encodedMeshlet;
    using meshlet::encodeResult;
    using meshlet::meshletHeader;

    const std::filesystem::path MESHLET_SHADER = "data/shader/source/include/meshlet.hlsli";
    const std::filesystem::path COMMON_SHADER = "data/shader/source/include/common.hlsli";
    const std::filesystem::path SHADER_SOURCE_DIR = "data/shader/source";
    const std::filesystem::path MESHLET_SOURCE = "../Engine/src/render/meshlet.cpp";
    const std::filesystem::path SHADER_SOURCE = "../Engine/src/render/shader.cpp";

    constexpr uint INVALID = 0xFFFFFFFFu;
    constexpr uint LOCKED_RECORD_BITS = 16;
    constexpr uint LOCKED_RECORDS_PER_DWORD = 2;
    constexpr uint LOCKED_WINDOW = 15;
    constexpr uint LOCKED_TRIANGLES = 64;

    constexpr uint MESHLET_DELTA_BITS = meshlet::DELTA_BITS;
    constexpr uint MESHLET_BASE_BITS = meshlet::BASE_BITS;
    constexpr uint MESHLET_TRIANGLE_BITS = meshlet::TRIANGLE_BITS;
    constexpr uint MESHLET_TRIANGLES_PER_DWORD = meshlet::TRIANGLES_PER_DWORD;

    using triangle = std::array<uint, 3>;

    struct clusterCase
    {
        std::vector<uint> indices;
        uint sourceCount = 0;
    };

    struct referenceMeshlet
    {
        std::vector<uint> table;
        std::vector<uint> words;
        uint duplicates = 0;
    };

    referenceMeshlet referenceEncode(const std::vector<uint>& indices)
    {
        referenceMeshlet out;
        const size_t triangleCount = indices.size() / 3;
        out.words.assign((triangleCount + 1) / 2, 0u);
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
            const uint record = base | (delta1 << 8u) | (delta2 << 12u);
            out.words[t / 2] |= record << ((t % 2) * LOCKED_RECORD_BITS);
        }
        return out;
    }

    triangle independentLocals(const std::vector<uint>& words, const uint t)
    {
        const uint record = (words[t / LOCKED_RECORDS_PER_DWORD] >> ((t % LOCKED_RECORDS_PER_DWORD) * LOCKED_RECORD_BITS)) & 0xFFFFu;
        const uint base = record & 0xFFu;
        return { base, base + ((record >> 8u) & 0xFu), base + ((record >> 12u) & 0xFu) };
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
        if (encoded.triangleWords.size() != (triangleCount + 1) / 2)
        {
            return "word count is not ceil(T / 2)";
        }
        if (encoded.vertexTable.size() > 3u * triangleCount || encoded.vertexTable.size() > 192u)
        {
            return "vertex table exceeds 3T or 192";
        }
        if ((triangleCount % 2) == 1 && (encoded.triangleWords.back() >> 16u) != 0u)
        {
            return "unused upper half of the last dword is not zero";
        }
        if (encoded.duplicateCount != encoded.vertexTable.size() - distinctCount(input))
        {
            return std::format("duplicateCount {} != V {} - distinct {}", encoded.duplicateCount, encoded.vertexTable.size(), distinctCount(input));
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
                return std::format("triangle {} span exceeds 15", t);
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
            const uint alphabet = *rc::gen::inRange<uint>(17, 60);
            out.indices = *rc::gen::container<std::vector<uint>>(triangleCount * 3u, rc::gen::inRange<uint>(0, alphabet));
        }
        else
        {
            const uint window = *rc::gen::inRange<uint>(1, mode == 2 ? 8u : 40u);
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
        return a.vertexTable == b.vertexTable && a.triangleWords == b.triangleWords && a.triangleCount == b.triangleCount && a.duplicateCount == b.duplicateCount;
    }

    bool isCleared(const encodedMeshlet& encoded)
    {
        return encoded.vertexTable.empty() && encoded.triangleWords.empty() && encoded.triangleCount == 0 && encoded.duplicateCount == 0;
    }

    encodedMeshlet dirtyMeshlet()
    {
        encodedMeshlet dirty;
        dirty.vertexTable = { 9u, 8u, 7u, 6u };
        dirty.triangleWords = { 0xDEADBEEFu, 0x12345678u };
        dirty.triangleCount = 3;
        dirty.duplicateCount = 5;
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
        return encodeResult::ok;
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
        const uint word = triangles.Load((header.triangleOffset + localTri / MESHLET_TRIANGLES_PER_DWORD) * 4);
        const uint record = (word >> ((localTri % MESHLET_TRIANGLES_PER_DWORD) * MESHLET_TRIANGLE_BITS)) & ((1u << MESHLET_TRIANGLE_BITS) - 1u);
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
        "uintword=triangles.Load((header.triangleOffset+localTri/MESHLET_TRIANGLES_PER_DWORD)*4);"
        "uintrecord=(word>>((localTri%MESHLET_TRIANGLES_PER_DWORD)*MESHLET_TRIANGLE_BITS))&((1u<<MESHLET_TRIANGLE_BITS)-1u);"
        "uintbase=record&((1u<<MESHLET_BASE_BITS)-1u);"
        "uintdelta1=(record>>MESHLET_BASE_BITS)&((1u<<MESHLET_DELTA_BITS)-1u);"
        "uintdelta2=(record>>(MESHLET_BASE_BITS+MESHLET_DELTA_BITS))&((1u<<MESHLET_DELTA_BITS)-1u);"
        "returnuint3(base,base+delta1,base+delta2);}";

    constexpr std::string_view HLSL_STRUCT =
        "structmeshletHeader{uintvertexOffset;uinttriangleOffset;uintvertexCount;uinttriangleCount;};";
}

TEST(meshlet_p1_invariant_locked_format_constants)
{
    EXPECT_EQ(meshlet::DELTA_BITS, 4u);
    EXPECT_EQ(meshlet::BASE_BITS, 8u);
    EXPECT_EQ(meshlet::TRIANGLE_BITS, LOCKED_RECORD_BITS);
    EXPECT_EQ(meshlet::TRIANGLES_PER_DWORD, LOCKED_RECORDS_PER_DWORD);
    EXPECT_EQ(meshlet::MAX_SPAN, LOCKED_WINDOW);
    EXPECT_EQ(meshlet::MAX_TRIANGLES, LOCKED_TRIANGLES);
    EXPECT_EQ(meshlet::MAX_TRIANGLES, THREADS_NUM_CLUSTERS);
    EXPECT_EQ(meshlet::MAX_VERTICES, 192u);
    EXPECT_EQ(meshlet::HEADER_DWORDS * 4u, 16u);
    EXPECT_TRUE(meshlet::MAX_VERTICES <= (1u << meshlet::BASE_BITS));
}

TEST(meshlet_p4_roundtrip_every_in_range_record_exhaustively)
{
    uint failures = 0;
    for (uint base = 0; base < 256; ++base)
    {
        for (uint delta1 = 0; delta1 <= 15; ++delta1)
        {
            for (uint delta2 = 0; delta2 <= 15; ++delta2)
            {
                const uint record = meshlet::packTriangleRecord(base, delta1, delta2);
                uint b = 99;
                uint d1 = 99;
                uint d2 = 99;
                meshlet::unpackTriangleRecord(record, b, d1, d2);
                const bool fits = record <= 0xFFFFu;
                const bool layout = record == (base | (delta1 << 8u) | (delta2 << 12u));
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
    EXPECT_EQ(meshlet::packTriangleRecord(0, 16, 0), INVALID);
    EXPECT_EQ(meshlet::packTriangleRecord(0, 0, 16), INVALID);
    EXPECT_EQ(meshlet::packTriangleRecord(256, 0, 0), INVALID);
    EXPECT_EQ(meshlet::packTriangleRecord(INVALID, INVALID, INVALID), INVALID);
    EXPECT_EQ(meshlet::packTriangleRecord(255, 15, 15), 0xFFFFu);
    EXPECT_EQ(meshlet::packTriangleRecord(0, 0, 0), 0u);
}

TEST(meshlet_p6_pack_arbitrary_triples_reject_exactly_out_of_range)
{
    const auto property = [] {
        const uint base = *rc::gen::oneOf(rc::gen::inRange<uint>(0, 300), rc::gen::arbitrary<uint>());
        const uint delta1 = *rc::gen::oneOf(rc::gen::inRange<uint>(0, 20), rc::gen::arbitrary<uint>());
        const uint delta2 = *rc::gen::oneOf(rc::gen::inRange<uint>(0, 20), rc::gen::arbitrary<uint>());
        const uint record = meshlet::packTriangleRecord(base, delta1, delta2);
        const bool inRange = base < 256u && delta1 <= 15u && delta2 <= 15u;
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
    const std::vector<uint> words = { 0x23012100u };
    EXPECT_EQ(meshlet::readTriangleRecord(words, 0), 0x2100u);
    EXPECT_EQ(meshlet::readTriangleRecord(words, 1), 0x2301u);
    EXPECT_EQ(meshlet::readTriangleRecord(words, 2), INVALID);
    EXPECT_EQ(meshlet::readTriangleRecord(words, INVALID), INVALID);
    EXPECT_EQ(meshlet::readTriangleRecord(std::span<const uint>(), 0), INVALID);
    const triangle beyond = meshlet::decodeLocalTriangle(words, 2);
    EXPECT_TRUE(beyond == triangle({ INVALID, INVALID, INVALID }));
    const triangle second = meshlet::decodeLocalTriangle(words, 1);
    EXPECT_TRUE(second == triangle({ 1u, 4u, 3u }));
}

TEST(meshlet_p4_golden_two_triangles_exact_bytes)
{
    const std::vector<uint> indices = { 0, 1, 2, 3, 1, 4 };
    const encodedMeshlet encoded = encodeOk(indices, 5);
    EXPECT_TRUE(encoded.vertexTable == std::vector<uint>({ 0u, 1u, 2u, 3u, 4u }));
    EXPECT_TRUE(encoded.triangleWords == std::vector<uint>({ 0x23012100u }));
    EXPECT_EQ(encoded.triangleCount, 2u);
    EXPECT_EQ(encoded.duplicateCount, 0u);
    std::vector<uint> decoded;
    EXPECT_TRUE(meshlet::decodeMeshlet(encoded, decoded));
    EXPECT_TRUE(decoded == std::vector<uint>({ 0u, 1u, 2u, 1u, 4u, 3u }));
}

TEST(meshlet_p4_golden_rotation_picks_first_occurrence_of_minimum)
{
    const std::vector<uint> indices = { 7, 7, 7, 9, 7, 7 };
    const encodedMeshlet encoded = encodeOk(indices, 10);
    EXPECT_TRUE(encoded.vertexTable == std::vector<uint>({ 7u, 9u }));
    EXPECT_TRUE(encoded.triangleWords == std::vector<uint>({ 0x10000000u }));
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
    EXPECT_EQ(encoded.duplicateCount, 0u);
    EXPECT_TRUE(meshlet::validateMeshlet(encoded).empty());
    std::vector<uint> decoded;
    EXPECT_TRUE(meshlet::decodeMeshlet(encoded, decoded));
    EXPECT_TRUE(decoded == indices);
}

TEST(meshlet_p1_window_span_15_fits_and_span_16_duplicates_the_oldest)
{
    const std::vector<uint> fits = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 0, 15, 14 };
    const encodedMeshlet fitMeshlet = encodeOk(fits, 16);
    EXPECT_EQ(fitMeshlet.duplicateCount, 0u);
    EXPECT_EQ(fitMeshlet.vertexTable.size(), size_t{ 16 });
    EXPECT_EQ(meshlet::readTriangleRecord(fitMeshlet.triangleWords, 5), 0xEF00u);

    std::vector<uint> overflows = fits;
    overflows.insert(overflows.end(), { 0u, 16u, 15u });
    const encodedMeshlet overMeshlet = encodeOk(overflows, 17);
    EXPECT_EQ(overMeshlet.duplicateCount, 1u);
    EXPECT_TRUE(overMeshlet.vertexTable.size() == size_t{ 18 });
    EXPECT_EQ(overMeshlet.vertexTable[16], 0u);
    EXPECT_EQ(overMeshlet.vertexTable[17], 16u);
    EXPECT_EQ(meshlet::readTriangleRecord(overMeshlet.triangleWords, 6), 15u | (1u << 8u) | (2u << 12u));
    EXPECT_TRUE(roundTripViolation(overflows, overMeshlet).empty());
    EXPECT_TRUE(invariantViolation(overflows, overMeshlet).empty());
}

TEST(meshlet_p6_fan_of_64_triangles_around_one_centre_shared_rim)
{
    const std::vector<uint> fan = fanAroundCentre(true, 64);
    const encodedMeshlet encoded = encodeOk(fan, highestIndex(fan) + 1u);
    EXPECT_EQ(encoded.triangleCount, 64u);
    EXPECT_TRUE(encoded.vertexTable.size() <= size_t{ 192 });
    EXPECT_TRUE(encoded.duplicateCount > 0u);
    const std::string roundTrip = roundTripViolation(fan, encoded);
    const std::string invariants = invariantViolation(fan, encoded);
    EXPECT_TRUE(roundTrip.empty());
    EXPECT_TRUE(invariants.empty());
    const referenceMeshlet reference = referenceEncode(fan);
    EXPECT_TRUE(encoded.vertexTable == reference.table);
    EXPECT_TRUE(encoded.triangleWords == reference.words);
    EXPECT_EQ(encoded.duplicateCount, reference.duplicates);
}

TEST(meshlet_p6_fan_of_64_triangles_around_one_centre_distinct_rim)
{
    const std::vector<uint> fan = fanAroundCentre(false, 64);
    const encodedMeshlet encoded = encodeOk(fan, highestIndex(fan) + 1u);
    EXPECT_EQ(encoded.triangleCount, 64u);
    EXPECT_TRUE(encoded.vertexTable.size() <= size_t{ 192 });
    EXPECT_TRUE(encoded.duplicateCount > 0u);
    EXPECT_EQ(encoded.vertexTable[15], 0u);
    EXPECT_EQ(encoded.vertexTable[16], 15u);
    EXPECT_EQ(encoded.vertexTable[17], 16u);
    EXPECT_EQ(meshlet::readTriangleRecord(encoded.triangleWords, 7), 15u | (1u << 8u) | (2u << 12u));
    EXPECT_TRUE(roundTripViolation(fan, encoded).empty());
    EXPECT_TRUE(invariantViolation(fan, encoded).empty());
    const referenceMeshlet reference = referenceEncode(fan);
    EXPECT_TRUE(encoded.vertexTable == reference.table);
    EXPECT_TRUE(encoded.triangleWords == reference.words);
    EXPECT_EQ(encoded.duplicateCount, reference.duplicates);
}

TEST(meshlet_p6_fan_of_64_reversed_winding_and_two_pivot_fan)
{
    std::vector<uint> reversed;
    std::vector<uint> twoPivots;
    for (uint i = 0; i < 64; ++i)
    {
        reversed.insert(reversed.end(), { 2u * i + 2u, 2u * i + 1u, 0u });
        twoPivots.insert(twoPivots.end(), { 0u, 1u, i + 2u });
    }
    for (const std::vector<uint>* input : { &reversed, &twoPivots })
    {
        const encodedMeshlet encoded = encodeOk(*input, highestIndex(*input) + 1u);
        EXPECT_TRUE(encoded.vertexTable.size() <= size_t{ 192 });
        EXPECT_TRUE(roundTripViolation(*input, encoded).empty());
        EXPECT_TRUE(invariantViolation(*input, encoded).empty());
    }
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

    encodedMeshlet badBase = good;
    badBase.triangleWords[0] = (badBase.triangleWords[0] & 0xFFFF0000u) | 0x00FFu;
    std::vector<uint> decoded = { 1u };
    EXPECT_FALSE(meshlet::validateMeshlet(badBase).empty());
    EXPECT_FALSE(meshlet::decodeMeshlet(badBase, decoded));
    EXPECT_TRUE(decoded.empty());

    encodedMeshlet badDelta = good;
    badDelta.triangleWords[0] = (badDelta.triangleWords[0] & 0xFFFF0000u) | 0xF000u | 0x0002u;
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
    trailingBits.triangleWords.back() |= 0x00010000u;
    EXPECT_FALSE(meshlet::validateMeshlet(trailingBits).empty());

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
    tooManyTriangles.triangleWords.assign(33, 0u);
    tooManyTriangles.vertexTable.assign(1, 0u);
    decoded = { 1u };
    EXPECT_FALSE(meshlet::validateMeshlet(tooManyTriangles).empty());
    meshlet::decodeMeshlet(tooManyTriangles, decoded);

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

TEST(meshlet_p4_roundtrip_decode_of_encode_is_per_triangle_cyclic_rotation)
{
    const auto property = [] {
        const clusterCase cluster = randomCluster();
        encodedMeshlet encoded;
        RC_ASSERT(meshlet::encodeMeshlet(cluster.indices, cluster.sourceCount, encoded) == encodeResult::ok);
        const std::string reason = roundTripViolation(cluster.indices, encoded);
        RC_ASSERT(reason.empty());
    };
    EXPECT_PROPERTY("decodeMeshlet(encodeMeshlet(x)) equals x up to per-triangle cyclic rotation", property);
}

TEST(meshlet_p1_invariant_encoder_output_satisfies_every_format_rule)
{
    const auto property = [] {
        const clusterCase cluster = randomCluster();
        encodedMeshlet encoded;
        RC_ASSERT(meshlet::encodeMeshlet(cluster.indices, cluster.sourceCount, encoded) == encodeResult::ok);
        const std::string reason = invariantViolation(cluster.indices, encoded);
        RC_ASSERT(reason.empty());
    };
    EXPECT_PROPERTY("span <= 15, min-first, V <= 3T, newest copy used, every entry referenced, duplicateCount = V - distinct, validate empty", property);
}

TEST(meshlet_p1_differential_encoder_matches_spec_reference_byte_for_byte)
{
    const auto property = [] {
        const clusterCase cluster = randomCluster();
        encodedMeshlet encoded;
        RC_ASSERT(meshlet::encodeMeshlet(cluster.indices, cluster.sourceCount, encoded) == encodeResult::ok);
        const referenceMeshlet reference = referenceEncode(cluster.indices);
        RC_ASSERT(encoded.vertexTable == reference.table);
        RC_ASSERT(encoded.triangleWords == reference.words);
        RC_ASSERT(encoded.duplicateCount == reference.duplicates);
        RC_ASSERT(encoded.triangleCount == static_cast<uint>(cluster.indices.size() / 3));
    };
    EXPECT_PROPERTY("encodeMeshlet equals a literal port of the plan's sliding-window algorithm", property);
}

TEST(meshlet_p3_idempotence_encoding_twice_and_into_dirty_output_is_identical)
{
    const auto property = [] {
        const clusterCase cluster = randomCluster();
        encodedMeshlet first;
        encodedMeshlet second = dirtyMeshlet();
        RC_ASSERT(meshlet::encodeMeshlet(cluster.indices, cluster.sourceCount, first) == encodeResult::ok);
        RC_ASSERT(meshlet::encodeMeshlet(cluster.indices, cluster.sourceCount, second) == encodeResult::ok);
        RC_ASSERT(sameMeshlet(first, second));
        encodedMeshlet third = first;
        RC_ASSERT(meshlet::encodeMeshlet(cluster.indices, cluster.sourceCount, third) == encodeResult::ok);
        RC_ASSERT(sameMeshlet(first, third));
    };
    EXPECT_PROPERTY("encodeMeshlet is deterministic and ignores prior contents of out", property);
}

TEST(meshlet_p3_reencoding_decoded_output_still_round_trips_to_the_input)
{
    const auto property = [] {
        const clusterCase cluster = randomCluster();
        encodedMeshlet once;
        RC_ASSERT(meshlet::encodeMeshlet(cluster.indices, cluster.sourceCount, once) == encodeResult::ok);
        std::vector<uint> decoded;
        RC_ASSERT(meshlet::decodeMeshlet(once, decoded));
        encodedMeshlet twice;
        RC_ASSERT(meshlet::encodeMeshlet(decoded, cluster.sourceCount, twice) == encodeResult::ok);
        RC_ASSERT(roundTripViolation(cluster.indices, twice).empty());
        RC_ASSERT(invariantViolation(decoded, twice).empty());
        RC_ASSERT(twice.triangleCount == once.triangleCount);
    };
    EXPECT_PROPERTY("encode(decode(encode(x))) decodes to rotations of x and keeps every invariant", property);
}

TEST(meshlet_p2_metamorphic_constant_offset_shifts_table_and_keeps_words)
{
    const auto property = [] {
        const clusterCase cluster = randomCluster();
        const uint offset = *rc::gen::oneOf(rc::gen::inRange<uint>(1, 5000), rc::gen::inRange<uint>(0x7FFFFFFFu, 0xF0000000u));
        std::vector<uint> shifted = cluster.indices;
        for (uint& index : shifted)
        {
            index += offset;
        }
        encodedMeshlet base;
        encodedMeshlet moved;
        RC_ASSERT(meshlet::encodeMeshlet(cluster.indices, cluster.sourceCount, base) == encodeResult::ok);
        RC_ASSERT(meshlet::encodeMeshlet(shifted, cluster.sourceCount + offset, moved) == encodeResult::ok);
        RC_ASSERT(moved.triangleWords == base.triangleWords);
        RC_ASSERT(moved.duplicateCount == base.duplicateCount);
        RC_ASSERT(moved.vertexTable.size() == base.vertexTable.size());
        for (size_t i = 0; i < base.vertexTable.size(); ++i)
        {
            RC_ASSERT(moved.vertexTable[i] == base.vertexTable[i] + offset);
        }
    };
    EXPECT_PROPERTY("shifting every source by a constant only shifts the vertex table", property);
}

TEST(meshlet_p2_metamorphic_injective_relabel_maps_table_and_keeps_words)
{
    const auto property = [] {
        const clusterCase cluster = randomCluster();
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
        RC_ASSERT(meshlet::encodeMeshlet(cluster.indices, cluster.sourceCount, base) == encodeResult::ok);
        RC_ASSERT(meshlet::encodeMeshlet(relabeled, cluster.sourceCount, mapped) == encodeResult::ok);
        RC_ASSERT(mapped.triangleWords == base.triangleWords);
        RC_ASSERT(mapped.duplicateCount == base.duplicateCount);
        RC_ASSERT(mapped.vertexTable.size() == base.vertexTable.size());
        for (size_t i = 0; i < base.vertexTable.size(); ++i)
        {
            RC_ASSERT(mapped.vertexTable[i] == label[base.vertexTable[i]]);
        }
    };
    EXPECT_PROPERTY("a permutation of source ids permutes the table entries and leaves the triangle stream alone", property);
}

TEST(meshlet_p2_metamorphic_larger_source_count_changes_nothing)
{
    const auto property = [] {
        const clusterCase cluster = randomCluster();
        const uint larger = *rc::gen::inRange<uint>(cluster.sourceCount, 0xFFFFFFFFu);
        encodedMeshlet tight;
        encodedMeshlet loose;
        RC_ASSERT(meshlet::encodeMeshlet(cluster.indices, cluster.sourceCount, tight) == encodeResult::ok);
        RC_ASSERT(meshlet::encodeMeshlet(cluster.indices, larger, loose) == encodeResult::ok);
        RC_ASSERT(sameMeshlet(tight, loose));
    };
    EXPECT_PROPERTY("sourceVertexCount only gates the range check", property);
}

TEST(meshlet_p2_metamorphic_triangle_prefix_encodes_to_a_prefix)
{
    const auto property = [] {
        const clusterCase cluster = randomCluster();
        const uint triangleCount = static_cast<uint>(cluster.indices.size() / 3);
        const uint prefixTriangles = *rc::gen::inRange<uint>(1, triangleCount + 1);
        const std::vector<uint> prefix(cluster.indices.begin(), cluster.indices.begin() + static_cast<std::ptrdiff_t>(prefixTriangles) * 3);
        encodedMeshlet full;
        encodedMeshlet head;
        RC_ASSERT(meshlet::encodeMeshlet(cluster.indices, cluster.sourceCount, full) == encodeResult::ok);
        RC_ASSERT(meshlet::encodeMeshlet(prefix, cluster.sourceCount, head) == encodeResult::ok);
        RC_ASSERT(head.vertexTable.size() <= full.vertexTable.size());
        RC_ASSERT(std::equal(head.vertexTable.begin(), head.vertexTable.end(), full.vertexTable.begin()));
        RC_ASSERT(head.duplicateCount <= full.duplicateCount);
        for (uint t = 0; t < prefixTriangles; ++t)
        {
            RC_ASSERT(meshlet::readTriangleRecord(head.triangleWords, t) == meshlet::readTriangleRecord(full.triangleWords, t));
        }
    };
    EXPECT_PROPERTY("encoding the first k triangles yields a prefix of the full table and the same first k records", property);
}

TEST(meshlet_p2_metamorphic_at_most_16_distinct_sources_never_duplicate)
{
    const auto property = [] {
        const uint triangleCount = *rc::gen::inRange<uint>(1, LOCKED_TRIANGLES + 1);
        const uint alphabet = *rc::gen::inRange<uint>(1, LOCKED_WINDOW + 2);
        const std::vector<uint> indices = *rc::gen::container<std::vector<uint>>(triangleCount * 3u, rc::gen::inRange<uint>(0, alphabet));
        encodedMeshlet encoded;
        RC_ASSERT(meshlet::encodeMeshlet(indices, alphabet, encoded) == encodeResult::ok);
        RC_ASSERT(encoded.duplicateCount == 0u);
        RC_ASSERT(encoded.vertexTable.size() == distinctCount(indices));
        RC_ASSERT(roundTripViolation(indices, encoded).empty());
    };
    EXPECT_PROPERTY("a cluster with <= MAX_SPAN + 1 distinct vertices never duplicates", property);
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
    EXPECT_PROPERTY("encodeMeshlet classifies arbitrary input per the plan and never leaves stale output", property);
}

TEST(meshlet_p6_fuzz_hostile_meshlets_never_crash_and_decode_only_table_entries)
{
    const auto property = [] {
        encodedMeshlet hostile;
        hostile.triangleCount = *rc::gen::oneOf(rc::gen::inRange<uint>(0, 70), rc::gen::arbitrary<uint>());
        hostile.vertexTable = *rc::gen::container<std::vector<uint>>(*rc::gen::inRange<size_t>(0, 200), rc::gen::arbitrary<uint>());
        hostile.triangleWords = *rc::gen::container<std::vector<uint>>(*rc::gen::inRange<size_t>(0, 40), rc::gen::arbitrary<uint>());
        hostile.duplicateCount = *rc::gen::arbitrary<uint>();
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
        const clusterCase cluster = randomCluster();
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
            const bool trailingHalf = (encoded.triangleCount % 2u) == 1u && word + 1u == encoded.triangleWords.size() && bit >= 16u;
            if (trailingHalf)
            {
                RC_ASSERT(!reason.empty());
            }
        }
        else
        {
            const uint extra = *rc::gen::inRange<uint>(1, 4);
            encoded.triangleCount = static_cast<uint>(encoded.triangleWords.size()) * LOCKED_RECORDS_PER_DWORD + extra;
            RC_ASSERT(!meshlet::validateMeshlet(encoded).empty());
            RC_ASSERT(!meshlet::decodeMeshlet(encoded, decoded));
            RC_ASSERT(decoded.empty());
        }
    };
    EXPECT_PROPERTY("truncated tables, flipped trailing bits and inflated triangle counts are rejected", property);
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
        const uint localTri = *rc::gen::inRange<uint>(0, static_cast<uint>(words.size()) * 2u);
        RC_ASSERT(loadMeshletTriangleModel(triangles, header, localTri) == meshlet::decodeLocalTriangle(words, localTri));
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
            inputs[c] = randomCluster();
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
        { "localTri/MESHLET_TRIANGLES_PER_DWORD", &readBody },
        { "(word>>((localTri%MESHLET_TRIANGLES_PER_DWORD)*MESHLET_TRIANGLE_BITS))&((1u<<MESHLET_TRIANGLE_BITS)-1u)", &readBody },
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
}

TEST(meshlet_textpin_shader_cpp_emits_every_meshlet_define_from_codec_constants_in_every_build)
{
    const std::string hlslRaw = readText(MESHLET_SHADER);
    const std::set<std::string> tokens = meshletTokens(hlslRaw);
    const std::set<std::string> expected = { "MESHLET_BASE_BITS", "MESHLET_DELTA_BITS", "MESHLET_TRIANGLES_PER_DWORD", "MESHLET_TRIANGLE_BITS" };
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
