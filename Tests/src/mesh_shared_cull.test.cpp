#include "property_harness.hpp"

#include <render/meshlet.hpp>
#include <system/config.hpp>
#include <system/defines.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    void meshCullFail(const char* file, int line, const std::string& message)
    {
        ::test::recordFailure(file, line, message);
    }

#define MESH_CULL_FAIL(message) meshCullFail(__FILE__, __LINE__, (message))

    const std::filesystem::path TRICULL_SHADER = "data/shader/source/include/tricull.hlsli";
    const std::filesystem::path CULLING_SHADER = "data/shader/source/culling.hlsl";
    const std::filesystem::path CULLING_INCLUDE = "data/shader/source/include/culling.hlsli";
    const std::filesystem::path MESHLET_INCLUDE = "data/shader/source/include/meshlet.hlsli";
    const std::filesystem::path COMMON_INCLUDE = "data/shader/source/include/common.hlsli";
    const std::filesystem::path GBUFFER_SHADER = "data/shader/source/gbuffer.hlsl";
    const std::filesystem::path WIREFRAME_SHADER = "data/shader/source/wireframe.hlsl";
    const std::filesystem::path VISBUFFER_SHADER = "data/shader/source/visBuffer.hlsl";
    const std::filesystem::path PACKING_SHADER = "data/shader/source/include/packing.hlsli";
    const std::filesystem::path SHADER_SOURCE = "../Engine/src/render/shader.cpp";

    constexpr uint CLUSTER_TRIANGLES = THREADS_NUM_CLUSTERS;
    constexpr uint MESH_VERTEX_CAPACITY = 128;
    constexpr uint VISID_TRI_BITS = 6;
    constexpr uint VISID_CLUSTER_BITS = 18;
    constexpr uint TRI_MASK_BITS = 64;
    constexpr uint TRI_MASK_WORD_BITS = 32;
    constexpr uint MESH_GROUP_THREADS = THREADS_NUM_CLUSTERS;
    static_assert(MESH_GROUP_THREADS <= TRI_MASK_BITS, "the survivor mask holds one bit per task thread");

    constexpr std::string_view TRICULL_BODY =
        "boolclusterTriangleSurvives(float4clip0,float4clip1,float4clip2,uintcullEnable){"
        "if(clip0.w<=0.0f||clip1.w<=0.0f||clip2.w<=0.0f){returntrue;}"
        "float4clip[3]={clip0,clip1,clip2};"
        "float2s[3];"
        "for(uintj=0;j<3;++j){float2ndc=clip[j].xy/clip[j].w;s[j]=float2((ndc.x*0.5f+0.5f)*screenWidth,(0.5f-ndc.y*0.5f)*screenHeight);}"
        "floatarea2=(s[1].x-s[0].x)*(s[2].y-s[0].y)-(s[2].x-s[0].x)*(s[1].y-s[0].y);"
        "boolbackFacing=area2>=0.0f;"
        "floatminX=min(s[0].x,min(s[1].x,s[2].x));"
        "floatmaxX=max(s[0].x,max(s[1].x,s[2].x));"
        "floatminY=min(s[0].y,min(s[1].y,s[2].y));"
        "floatmaxY=max(s[0].y,max(s[1].y,s[2].y));"
        "boolsubPixel=(ceil(minX-0.5f)>floor(maxX-0.5f))||(ceil(minY-0.5f)>floor(maxY-0.5f));"
        "return(cullEnable==0)?true:(!backFacing&&!subPixel);}";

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

    std::string readNormalized(const std::filesystem::path& path)
    {
        const std::string text = readText(path);
        if (text.empty())
        {
            MESH_CULL_FAIL(std::format("cannot read {} (run Tests.exe from Game)", path.generic_string()));
        }
        return withoutWhitespace(text);
    }

    void expectCount(const std::string& normalized, const std::filesystem::path& path, std::string_view statement, size_t expected)
    {
        const size_t found = countOccurrences(normalized, statement);
        if (found != expected)
        {
            MESH_CULL_FAIL(std::format("{}: expected {} occurrence(s) of '{}', found {}", path.generic_string(), expected, statement, found));
        }
    }

    std::string withoutComments(const std::string& text)
    {
        std::string out;
        out.reserve(text.size());
        size_t i = 0;
        while (i < text.size())
        {
            if (text.compare(i, 2, "//") == 0)
            {
                while (i < text.size() && text[i] != '\n')
                {
                    ++i;
                }
                continue;
            }
            if (text.compare(i, 2, "/*") == 0)
            {
                const size_t close = text.find("*/", i + 2);
                i = close == std::string::npos ? text.size() : close + 2;
                out.push_back(' ');
                continue;
            }
            out.push_back(text[i]);
            ++i;
        }
        return out;
    }

    bool isIdentifierStart(char c)
    {
        return std::isalpha(static_cast<unsigned char>(c)) != 0 || c == '_';
    }

    bool isIdentifierBody(char c)
    {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
    }

    std::vector<std::string> identifiersOf(const std::string& code)
    {
        std::vector<std::string> identifiers;
        size_t i = 0;
        while (i < code.size())
        {
            const char c = code[i];
            if (std::isdigit(static_cast<unsigned char>(c)) != 0)
            {
                while (i < code.size() && (isIdentifierBody(code[i]) || code[i] == '.'))
                {
                    ++i;
                }
                continue;
            }
            if (isIdentifierStart(c))
            {
                const size_t begin = i;
                while (i < code.size() && isIdentifierBody(code[i]))
                {
                    ++i;
                }
                identifiers.push_back(code.substr(begin, i - begin));
                continue;
            }
            ++i;
        }
        return identifiers;
    }

    std::set<std::string> identifiersWithPrefix(const std::string& code, std::string_view prefix)
    {
        std::set<std::string> names;
        for (const std::string& identifier : identifiersOf(code))
        {
            if (identifier.starts_with(prefix))
            {
                names.insert(identifier);
            }
        }
        return names;
    }

    struct conditionalFrame
    {
        std::string condition;
        bool inElse = false;
    };

    std::string trimmed(const std::string& line)
    {
        const size_t first = line.find_first_not_of(" \t\r");
        if (first == std::string::npos)
        {
            return {};
        }
        const size_t last = line.find_last_not_of(" \t\r");
        return line.substr(first, last - first + 1);
    }

    std::string directiveCondition(const std::string& directive, size_t keywordLength)
    {
        std::string rest = trimmed(directive.substr(keywordLength));
        const size_t comment = rest.find("//");
        if (comment != std::string::npos)
        {
            rest = trimmed(rest.substr(0, comment));
        }
        return rest;
    }

    std::vector<std::string> linesOutsideMeshGuard(const std::string& text, const std::vector<std::string_view>& markers)
    {
        std::vector<std::string> offending;
        std::vector<conditionalFrame> stack;
        size_t begin = 0;
        size_t lineNumber = 0;
        while (begin <= text.size())
        {
            const size_t end = text.find('\n', begin);
            const std::string line = text.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
            ++lineNumber;
            const std::string directive = trimmed(line);
            if (directive.starts_with("#ifndef"))
            {
                stack.push_back({ "!" + directiveCondition(directive, 7), false });
            }
            else if (directive.starts_with("#ifdef"))
            {
                stack.push_back({ directiveCondition(directive, 6), false });
            }
            else if (directive.starts_with("#if"))
            {
                stack.push_back({ directiveCondition(directive, 3), false });
            }
            else if (directive.starts_with("#el"))
            {
                if (!stack.empty())
                {
                    stack.back().inElse = true;
                }
            }
            else if (directive.starts_with("#endif"))
            {
                if (!stack.empty())
                {
                    stack.pop_back();
                }
            }
            else
            {
                const bool mentionsMeshCode = std::any_of(markers.begin(), markers.end(), [&](std::string_view marker) { return line.find(marker) != std::string::npos; });
                const bool guarded = std::any_of(stack.begin(), stack.end(), [](const conditionalFrame& frame) { return frame.condition == "ENGINE_USE_MS" && !frame.inElse; });
                if (mentionsMeshCode && !guarded)
                {
                    offending.push_back(std::format("line {}: {}", lineNumber, trimmed(line)));
                }
            }
            if (end == std::string::npos)
            {
                break;
            }
            begin = end + 1;
        }
        return offending;
    }

    struct clipVertex
    {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        float w = 1.0f;
    };

    using clipTriangle = std::array<clipVertex, 3>;

    struct screenTriangle
    {
        std::array<float, 3> x{};
        std::array<float, 3> y{};
    };

    screenTriangle toScreen(const clipTriangle& clip, uint screenWidth, uint screenHeight)
    {
        screenTriangle screen;
        const float width = static_cast<float>(screenWidth);
        const float height = static_cast<float>(screenHeight);
        for (size_t j = 0; j < 3; ++j)
        {
            const float ndcX = clip[j].x / clip[j].w;
            const float ndcY = clip[j].y / clip[j].w;
            screen.x[j] = (ndcX * 0.5f + 0.5f) * width;
            screen.y[j] = (0.5f - ndcY * 0.5f) * height;
        }
        return screen;
    }

    float area2Of(const screenTriangle& s)
    {
        return (s.x[1] - s.x[0]) * (s.y[2] - s.y[0]) - (s.x[2] - s.x[0]) * (s.y[1] - s.y[0]);
    }

    bool subPixelOf(const screenTriangle& s)
    {
        const float minX = (std::min)(s.x[0], (std::min)(s.x[1], s.x[2]));
        const float maxX = (std::max)(s.x[0], (std::max)(s.x[1], s.x[2]));
        const float minY = (std::min)(s.y[0], (std::min)(s.y[1], s.y[2]));
        const float maxY = (std::max)(s.y[0], (std::max)(s.y[1], s.y[2]));
        return (std::ceil(minX - 0.5f) > std::floor(maxX - 0.5f)) || (std::ceil(minY - 0.5f) > std::floor(maxY - 0.5f));
    }

    bool clusterTriangleSurvives(const clipTriangle& clip, uint cullEnable, uint screenWidth, uint screenHeight)
    {
        if (clip[0].w <= 0.0f || clip[1].w <= 0.0f || clip[2].w <= 0.0f)
        {
            return true;
        }
        const screenTriangle screen = toScreen(clip, screenWidth, screenHeight);
        const bool backFacing = area2Of(screen) >= 0.0f;
        const bool subPixel = subPixelOf(screen);
        return (cullEnable == 0) ? true : (!backFacing && !subPixel);
    }

    clipVertex latticeVertex(int quarterX, int quarterY, int wExponent, uint screenWidth, uint screenHeight)
    {
        const float w = std::ldexp(1.0f, wExponent);
        const float ndcX = static_cast<float>(quarterX) / (2.0f * static_cast<float>(screenWidth)) - 1.0f;
        const float ndcY = 1.0f - static_cast<float>(quarterY) / (2.0f * static_cast<float>(screenHeight));
        return { ndcX * w, ndcY * w, 0.5f * w, w };
    }

    struct latticeTriangle
    {
        uint width = 256;
        uint height = 256;
        std::array<int, 3> quarterX{};
        std::array<int, 3> quarterY{};
        std::array<int, 3> wExponent{};

        clipTriangle clip() const
        {
            clipTriangle out;
            for (size_t i = 0; i < 3; ++i)
            {
                out[i] = latticeVertex(quarterX[i], quarterY[i], wExponent[i], width, height);
            }
            return out;
        }

        latticeTriangle permuted(size_t a, size_t b, size_t c) const
        {
            latticeTriangle out = *this;
            const size_t order[3] = { a, b, c };
            for (size_t i = 0; i < 3; ++i)
            {
                out.quarterX[i] = quarterX[order[i]];
                out.quarterY[i] = quarterY[order[i]];
                out.wExponent[i] = wExponent[order[i]];
            }
            return out;
        }
    };

    latticeTriangle generateLatticeTriangle()
    {
        latticeTriangle triangle;
        triangle.width = *rc::gen::element(64u, 128u, 256u);
        triangle.height = *rc::gen::element(64u, 128u, 256u);
        const int lowX = -2 * static_cast<int>(triangle.width);
        const int highX = 6 * static_cast<int>(triangle.width);
        const int lowY = -2 * static_cast<int>(triangle.height);
        const int highY = 6 * static_cast<int>(triangle.height);
        for (size_t i = 0; i < 3; ++i)
        {
            triangle.quarterX[i] = *rc::gen::inRange(lowX, highX);
            triangle.quarterY[i] = *rc::gen::inRange(lowY, highY);
            triangle.wExponent[i] = *rc::gen::inRange(0, 7);
        }
        return triangle;
    }

    bool survivesLattice(const latticeTriangle& triangle, uint cullEnable)
    {
        return clusterTriangleSurvives(triangle.clip(), cullEnable, triangle.width, triangle.height);
    }

    uint clusterTriangleCount(uint recordTriangles)
    {
        return (std::min)(recordTriangles, CLUSTER_TRIANGLES);
    }

    uint meshTriangleCount(uint recordTriangles)
    {
        return clusterTriangleCount(recordTriangles);
    }

    bool laneInCluster(uint recordTriangles, uint localTri)
    {
        return localTri < clusterTriangleCount(recordTriangles);
    }

    uint rasterizerValidTriangles(uint recordTriangles)
    {
        uint valid = 0;
        for (uint t = 0; t < CLUSTER_TRIANGLES; ++t)
        {
            if (laneInCluster(recordTriangles, t))
            {
                ++valid;
            }
        }
        return valid;
    }

    uint rasterizerCandidateStat(uint recordTriangles)
    {
        return clusterTriangleCount(recordTriangles);
    }

    uint rasterizerSurvivorStat(uint recordTriangles, uint64_t surviveMask)
    {
        uint survivors = 0;
        for (uint t = 0; t < CLUSTER_TRIANGLES; ++t)
        {
            if (laneInCluster(recordTriangles, t) && ((surviveMask >> t) & 1u) != 0)
            {
                ++survivors;
            }
        }
        return survivors;
    }

    std::vector<uint> rasterizerCompactedOrder(uint recordTriangles, uint64_t surviveMask)
    {
        std::vector<uint> visibleTris;
        for (uint t = 0; t < CLUSTER_TRIANGLES; ++t)
        {
            if (laneInCluster(recordTriangles, t) && ((surviveMask >> t) & 1u) != 0)
            {
                visibleTris.push_back(t);
            }
        }
        return visibleTris;
    }

    uint encodeVisID(uint clusterSlot, uint localTri)
    {
        return ((clusterSlot & 0x3FFFFu) << 6) | (localTri & 0x3Fu);
    }

    uint countBits(uint value)
    {
        return static_cast<uint>(std::popcount(static_cast<uint32_t>(value)));
    }

    struct meshPayloadModel
    {
        uint clusterSlot = 0;
        uint globalClusterIndex = 0;
        uint packedID = 0;
        uint maskLow = 0;
        uint maskHigh = 0;

        bool operator==(const meshPayloadModel&) const = default;
    };

    struct taskGroupModel
    {
        meshPayloadModel payload;
        uint candidateStat = 0;
        uint survivorStat = 0;
        uint meshGroups = 0;

        bool operator==(const taskGroupModel&) const = default;
    };

    struct taskClusterInput
    {
        uint clusterSlot = 0;
        uint globalClusterIndex = 0;
        uint triangleCount = 0;
        uint packedID = 0;
    };

    std::vector<uint> ascendingThreadOrder()
    {
        std::vector<uint> order(MESH_GROUP_THREADS);
        for (uint i = 0; i < MESH_GROUP_THREADS; ++i)
        {
            order[i] = i;
        }
        return order;
    }

    taskGroupModel runTaskGroup(const taskClusterInput& input, uint64_t surviveMask, const std::vector<uint>& threadCompletionOrder)
    {
        const bool valid = input.clusterSlot < MAX_CLUSTERS;
        const uint recX = valid ? input.globalClusterIndex : 0;
        const uint recY = valid ? input.triangleCount : 0;
        const uint recZ = valid ? input.packedID : 0;
        const uint triCount = clusterTriangleCount(recY);
        uint gsTriMaskLow = 0;
        uint gsTriMaskHigh = 0;
        for (const uint threadID : threadCompletionOrder)
        {
            const bool survives = laneInCluster(recY, threadID) && ((surviveMask >> threadID) & 1u) != 0;
            if (!survives)
            {
                continue;
            }
            if (threadID < TRI_MASK_WORD_BITS)
            {
                gsTriMaskLow |= 1u << threadID;
            }
            else
            {
                gsTriMaskHigh |= 1u << (threadID - TRI_MASK_WORD_BITS);
            }
        }
        taskGroupModel group;
        group.payload.clusterSlot = input.clusterSlot;
        group.payload.globalClusterIndex = recX;
        group.payload.packedID = recZ;
        group.payload.maskLow = gsTriMaskLow;
        group.payload.maskHigh = gsTriMaskHigh;
        if (triCount != 0)
        {
            group.candidateStat = triCount;
            group.survivorStat = countBits(gsTriMaskLow) + countBits(gsTriMaskHigh);
        }
        const uint survivorCount = countBits(gsTriMaskLow) + countBits(gsTriMaskHigh);
        group.meshGroups = survivorCount > 0 ? 1u : 0u;
        return group;
    }

    using localTriangle = std::array<uint, 3>;

    struct meshletModel
    {
        uint vertexCount = 0;
        std::vector<localTriangle> corners;

        localTriangle cornersOf(uint localTri) const
        {
            return localTri < corners.size() ? corners[localTri] : localTriangle{ 0u, 0u, 0u };
        }
    };

    meshletModel stripMeshlet(uint triangles)
    {
        meshletModel strip;
        for (uint t = 0; t < triangles; ++t)
        {
            strip.corners.push_back({ t, t + 1u, t + 2u });
        }
        strip.vertexCount = triangles == 0 ? 0u : triangles + 2u;
        return strip;
    }

    struct meshPrimitiveModel
    {
        uint outTri = 0;
        uint sourceTri = 0;
        uint visID = 0;
        uint headerCluster = 0;
        uint headerTri = 0;
        localTriangle indices{};
    };

    struct meshVertexWrite
    {
        uint slot = 0;
        uint threadID = 0;
    };

    struct meshGroupModel
    {
        uint vertexCount = 0;
        uint primitiveCount = 0;
        bool headerLoaded = false;
        std::vector<meshPrimitiveModel> written;
        std::vector<meshVertexWrite> vertexWrites;
    };

    meshGroupModel runMeshGroup(const meshPayloadModel& payload, const meshletModel& source)
    {
        const uint survivorCount = payload.clusterSlot < MAX_CLUSTERS ? countBits(payload.maskLow) + countBits(payload.maskHigh) : 0;
        meshGroupModel group;
        group.headerLoaded = survivorCount > 0;
        const uint vertexCount = group.headerLoaded ? source.vertexCount : 0u;
        const bool meshletValid = survivorCount > 0 && vertexCount >= 1 && vertexCount <= MESH_VERTEX_CAPACITY;
        group.vertexCount = meshletValid ? vertexCount : 0u;
        group.primitiveCount = meshletValid ? survivorCount : 0u;
        if (!meshletValid)
        {
            return group;
        }
        for (uint threadID = 0; threadID < MESH_GROUP_THREADS; ++threadID)
        {
            for (uint v = threadID; v < vertexCount; v += MESH_GROUP_THREADS)
            {
                group.vertexWrites.push_back({ v, threadID });
            }
        }
        for (uint threadID = 0; threadID < MESH_GROUP_THREADS; ++threadID)
        {
            const uint word = threadID >> 5;
            const uint bit = threadID & 31;
            const uint maskWord = word == 0 ? payload.maskLow : payload.maskHigh;
            const bool emit = ((maskWord >> bit) & 1u) != 0;
            if (!emit)
            {
                continue;
            }
            const uint outTri = (word == 0 ? 0 : countBits(payload.maskLow)) + countBits(maskWord & ((1u << bit) - 1u));
            const localTriangle corners = source.cornersOf(threadID);
            const bool cornersValid = corners[0] < vertexCount && corners[1] < vertexCount && corners[2] < vertexCount;
            group.written.push_back({ outTri, threadID, encodeVisID(payload.clusterSlot, threadID), payload.globalClusterIndex, threadID, cornersValid ? corners : localTriangle{ 0u, 0u, 0u } });
        }
        return group;
    }

    meshGroupModel runMeshGroup(const meshPayloadModel& payload)
    {
        return runMeshGroup(payload, stripMeshlet(CLUSTER_TRIANGLES));
    }

    std::string indexedOutputViolation(const meshGroupModel& group, const meshletModel& source)
    {
        if (group.primitiveCount == 0)
        {
            if (group.vertexCount != 0 || !group.written.empty() || !group.vertexWrites.empty())
            {
                return std::format("an empty group declares {} vertices and writes {} primitives / {} vertices", group.vertexCount, group.written.size(), group.vertexWrites.size());
            }
            return {};
        }
        if (group.vertexCount != source.vertexCount || group.vertexCount < 1 || group.vertexCount > MESH_VERTEX_CAPACITY)
        {
            return std::format("declared {} vertices for a meshlet of {} (cap {})", group.vertexCount, source.vertexCount, MESH_VERTEX_CAPACITY);
        }
        std::vector<uint> writes(group.vertexCount, 0);
        for (const meshVertexWrite& write : group.vertexWrites)
        {
            if (write.slot >= group.vertexCount)
            {
                return std::format("thread {} writes vertex {} past count {}", write.threadID, write.slot, group.vertexCount);
            }
            if (write.threadID != write.slot % MESH_GROUP_THREADS)
            {
                return std::format("vertex {} written by thread {} instead of lane {}", write.slot, write.threadID, write.slot % MESH_GROUP_THREADS);
            }
            ++writes[write.slot];
        }
        for (uint v = 0; v < group.vertexCount; ++v)
        {
            if (writes[v] != 1)
            {
                return std::format("vertex slot {} written {} times", v, writes[v]);
            }
        }
        for (const meshPrimitiveModel& primitive : group.written)
        {
            const localTriangle corners = source.cornersOf(primitive.sourceTri);
            const bool cornersValid = corners[0] < group.vertexCount && corners[1] < group.vertexCount && corners[2] < group.vertexCount;
            const localTriangle expected = cornersValid ? corners : localTriangle{ 0u, 0u, 0u };
            if (primitive.indices != expected)
            {
                return std::format("primitive {} (triangle {}) indexes ({}, {}, {}) instead of ({}, {}, {})", primitive.outTri, primitive.sourceTri, primitive.indices[0], primitive.indices[1], primitive.indices[2], expected[0], expected[1], expected[2]);
            }
            for (const uint index : primitive.indices)
            {
                if (index >= group.vertexCount)
                {
                    return std::format("primitive {} indexes vertex {} past count {}", primitive.outTri, index, group.vertexCount);
                }
            }
        }
        return {};
    }

    uint64_t fullMask(const meshPayloadModel& payload)
    {
        return (static_cast<uint64_t>(payload.maskHigh) << TRI_MASK_WORD_BITS) | payload.maskLow;
    }

    std::string compactionViolation(const meshGroupModel& group, const std::vector<uint>& rasterizerOrder, uint clusterSlot, uint globalClusterIndex)
    {
        if (group.written.size() != group.primitiveCount)
        {
            return std::format("written {} != primitive count {}", group.written.size(), group.primitiveCount);
        }
        if (group.primitiveCount > CLUSTER_TRIANGLES || group.vertexCount > MESH_VERTEX_CAPACITY || (group.primitiveCount == 0) != (group.vertexCount == 0))
        {
            return std::format("output counts {} vertices / {} primitives out of range", group.vertexCount, group.primitiveCount);
        }
        if (rasterizerOrder.size() != group.primitiveCount)
        {
            return std::format("mesh emits {} primitives but the rasterizer keeps {}", group.primitiveCount, rasterizerOrder.size());
        }
        std::vector<uint> seen(group.primitiveCount, 0);
        for (size_t i = 0; i < group.written.size(); ++i)
        {
            const meshPrimitiveModel& primitive = group.written[i];
            if (primitive.outTri >= group.primitiveCount)
            {
                return std::format("thread {} writes primitive {} past count {}", primitive.sourceTri, primitive.outTri, group.primitiveCount);
            }
            for (const uint index : primitive.indices)
            {
                if (index >= group.vertexCount)
                {
                    return std::format("thread {} indexes vertex {} past count {}", primitive.sourceTri, index, group.vertexCount);
                }
            }
            seen[primitive.outTri] += 1;
            if (i > 0 && group.written[i - 1].outTri >= primitive.outTri)
            {
                return std::format("ascending threads {} and {} map to non-ascending primitives {} and {}", group.written[i - 1].sourceTri, primitive.sourceTri, group.written[i - 1].outTri, primitive.outTri);
            }
            if (rasterizerOrder[primitive.outTri] != primitive.sourceTri)
            {
                return std::format("primitive {} holds triangle {} but the rasterizer stores triangle {} there", primitive.outTri, primitive.sourceTri, rasterizerOrder[primitive.outTri]);
            }
            const uint decodedSlot = (primitive.visID >> VISID_TRI_BITS) & 0x3FFFFu;
            const uint decodedTri = primitive.visID & 0x3Fu;
            if (decodedSlot != clusterSlot || decodedTri != primitive.sourceTri)
            {
                return std::format("primitive {} visID decodes to ({}, {}) instead of ({}, {})", primitive.outTri, decodedSlot, decodedTri, clusterSlot, primitive.sourceTri);
            }
            if (primitive.headerCluster != globalClusterIndex || primitive.headerTri != decodedTri)
            {
                return std::format("primitive {} rasterizes meshlet ({}, {}) but the resolve decodes meshlet ({}, {})", primitive.outTri, primitive.headerCluster, primitive.headerTri, globalClusterIndex, decodedTri);
            }
        }
        for (uint k = 0; k < group.primitiveCount; ++k)
        {
            if (seen[k] != 1)
            {
                return std::format("primitive {} written {} times", k, seen[k]);
            }
        }
        return {};
    }

    taskClusterInput generateTaskCluster()
    {
        taskClusterInput input;
        input.clusterSlot = *rc::gen::inRange(0u, MAX_CLUSTERS);
        input.globalClusterIndex = *rc::gen::oneOf(rc::gen::inRange(0u, 1u << 22), rc::gen::arbitrary<uint>());
        input.triangleCount = *rc::gen::oneOf(rc::gen::inRange(0u, 70u), rc::gen::arbitrary<uint>());
        input.packedID = *rc::gen::arbitrary<uint>();
        return input;
    }

    std::vector<uint> generateThreadOrder()
    {
        std::vector<uint> order = ascendingThreadOrder();
        for (size_t i = order.size(); i > 1; --i)
        {
            const size_t j = *rc::gen::inRange<size_t>(0, i);
            std::swap(order[i - 1], order[j]);
        }
        return order;
    }

    size_t positionAfter(const std::string& text, std::string_view needle, size_t from)
    {
        if (from == std::string::npos)
        {
            return std::string::npos;
        }
        const size_t at = text.find(needle, from);
        return at == std::string::npos ? std::string::npos : at + needle.size();
    }

    std::string firstStepOutOfOrder(const std::string& text, const std::vector<std::string_view>& steps)
    {
        size_t cursor = 0;
        for (const std::string_view step : steps)
        {
            cursor = positionAfter(text, step, cursor);
            if (cursor == std::string::npos)
            {
                return std::string(step);
            }
        }
        return {};
    }

    int braceDepthAt(const std::string& body, size_t position)
    {
        int depth = 0;
        for (size_t i = 0; i < position && i < body.size(); ++i)
        {
            if (body[i] == '{')
            {
                ++depth;
            }
            else if (body[i] == '}')
            {
                --depth;
            }
        }
        return depth;
    }

    bool everyOccurrenceAtTopLevel(const std::string& body, std::string_view needle)
    {
        size_t at = body.find(needle);
        while (at != std::string::npos)
        {
            if (braceDepthAt(body, at) != 0)
            {
                return false;
            }
            at = body.find(needle, at + needle.size());
        }
        return true;
    }

    void decodeVisID(uint v, uint& clusterSlot, uint& localTri)
    {
        clusterSlot = (v >> 6) & 0x3FFFFu;
        localTri = v & 0x3Fu;
    }

    size_t bodyStartOf(const std::string& normalized, std::string_view signature)
    {
        const size_t at = normalized.find(signature);
        if (at == std::string::npos)
        {
            return std::string::npos;
        }
        const size_t open = normalized.find("){", at);
        return open == std::string::npos ? std::string::npos : open + 2;
    }

    std::string functionBody(const std::string& normalized, std::string_view signature)
    {
        const size_t begin = bodyStartOf(normalized, signature);
        if (begin == std::string::npos)
        {
            return {};
        }
        int depth = 1;
        for (size_t i = begin; i < normalized.size(); ++i)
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
                    return normalized.substr(begin, i - begin);
                }
            }
        }
        return {};
    }
}

TEST(meshCull_invariant_tricull_helper_text_equals_the_ported_decision)
{
    const std::string tricull = readNormalized(TRICULL_SHADER);
    if (tricull.empty())
    {
        return;
    }
    if (tricull != TRICULL_BODY)
    {
        MESH_CULL_FAIL(std::format("tricull.hlsli no longer matches the CPU port; found: {}", tricull));
    }
}

TEST(meshCull_invariant_both_paths_call_the_one_shared_triangle_cull)
{
    const std::string culling = readNormalized(CULLING_SHADER);
    const std::string visBuffer = readNormalized(VISBUFFER_SHADER);
    const std::string shared = readNormalized(CULLING_INCLUDE);
    if (culling.empty() || visBuffer.empty() || shared.empty())
    {
        return;
    }
    expectCount(culling, CULLING_SHADER, "#include\"include\\tricull.hlsli\"", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "#include\"include\\tricull.hlsli\"", 1);
    expectCount(culling, CULLING_SHADER, "#include\"include\\culling.hlsli\"", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "#include\"include\\culling.hlsli\"", 1);
    expectCount(shared, CULLING_INCLUDE, "visible=clusterTriangleSurvives(clip[0],clip[1],clip[2],cullEnable);", 1);
    expectCount(shared, CULLING_INCLUDE, "clusterTriangleSurvives(", 1);
    expectCount(culling, CULLING_SHADER, "clusterTriangleSurvives(", 0);
    expectCount(visBuffer, VISBUFFER_SHADER, "clusterTriangleSurvives(", 0);
    expectCount(culling, CULLING_SHADER, "boolvisible=clusterTriangleVisible(rec,threadID,triCullEnable);", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "boolsurvives=clusterTriangleVisible(rec,threadID,triCullEnable);", 1);
    expectCount(culling, CULLING_SHADER, "clusterTriangleVisible(", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "clusterTriangleVisible(", 1);
    expectCount(shared, CULLING_INCLUDE, "boolclusterTriangleVisible(uint3clusterRecord,uintlocalTri,uintcullEnable){", 1);
    expectCount(culling, CULLING_SHADER, "area2", 0);
    expectCount(visBuffer, VISBUFFER_SHADER, "area2", 0);
    expectCount(shared, CULLING_INCLUDE, "area2", 0);
    expectCount(culling, CULLING_SHADER, "nearPlaneInvalid", 0);
    expectCount(culling, CULLING_SHADER, "setSideFlag(", 9);
}

TEST(meshCull_invariant_both_paths_build_clip_positions_with_the_same_expression)
{
    const std::string visBuffer = readNormalized(VISBUFFER_SHADER);
    const std::string shared = readNormalized(CULLING_INCLUDE);
    if (visBuffer.empty() || shared.empty())
    {
        return;
    }
    const std::string clipBody = functionBody(shared, "voidgetClusterTriangleClip(");
    const std::vector<std::string_view> clipSteps = {
        "decodePackedID(packedID,objID,meshIndex,lod);",
        "uint3corners=loadMeshletTriangle(meshletTriangles,header,localTri);",
        "uintsourceVertex=loadMeshletSourceVertex(meshletVertices,header,corners[i]);",
        "getVertex(mesh.vertexOffset+sourceVertex,position);",
        "float3worldPos=transformToWorld(view.scale,view.rotation,view.translate,position);clip[i]=mul(proj.viewProj,float4(worldPos,1.0f));",
    };
    const std::string clipOutOfOrder = firstStepOutOfOrder(clipBody, clipSteps);
    if (!clipOutOfOrder.empty())
    {
        MESH_CULL_FAIL(std::format("getClusterTriangleClip: step '{}' is missing or out of order", clipOutOfOrder));
    }
    expectCount(shared, CULLING_INCLUDE, "voidgetClusterTriangleClip(uintpackedID,meshletHeaderheader,uintlocalTri,outfloat4clip[3]){", 1);
    expectCount(shared, CULLING_INCLUDE, "meshletHeaderheader=loadMeshletHeader(meshletHeaders,clusterRecord.x);float4clip[3];getClusterTriangleClip(clusterRecord.z,header,localTri,clip);", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "getClusterTriangleClip(", 0);
    expectCount(visBuffer, VISBUFFER_SHADER, "meshletHeaderheader=(meshletHeader)0;if(survivorCount>0){header=loadMeshletHeader(meshletHeaders,payload.globalClusterIndex);}", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "for(uintv=threadID;v<vertexCount;v+=MESH_MS_THREADS){uintsourceVertex=loadMeshletSourceVertex(meshletVertices,header,v);float3position;getVertex(mesh.vertexOffset+sourceVertex,position);float3worldPos=transformToWorld(view.scale,view.rotation,view.translate,position);verts[v].position=mul(proj.viewProj,float4(worldPos,1.0f));}", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "float3worldPos=transformToWorld(view.scale,view.rotation,view.translate,position);result.vert.position=mul(proj.viewProj,float4(worldPos,1.0f));", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "getVertex(mesh.vertexOffset+sourceVertex,position);", 2);
    expectCount(visBuffer, VISBUFFER_SHADER, "getVertexIndex", 0);
    expectCount(visBuffer, VISBUFFER_SHADER, "indexOffset", 0);
    expectCount(shared, CULLING_INCLUDE, "getVertexIndex", 0);
    expectCount(shared, CULLING_INCLUDE, "indexOffset", 0);
}

TEST(meshCull_invariant_tricull_header_is_self_contained_and_avoids_reserved_names)
{
    const std::string raw = readText(TRICULL_SHADER);
    if (raw.empty())
    {
        MESH_CULL_FAIL("cannot read tricull.hlsli (run Tests.exe from Game)");
        return;
    }
    const std::string code = withoutComments(raw);
    EXPECT_TRUE(code.find("#include") == std::string::npos);
    EXPECT_TRUE(code.find("setSideFlag") == std::string::npos);
    for (const std::filesystem::path& path : { TRICULL_SHADER, VISBUFFER_SHADER, CULLING_INCLUDE, CULLING_SHADER, MESHLET_INCLUDE, COMMON_INCLUDE, GBUFFER_SHADER, WIREFRAME_SHADER })
    {
        for (const std::string& identifier : identifiersOf(withoutComments(readText(path))))
        {
            if (identifier == "e")
            {
                MESH_CULL_FAIL(std::format("{} uses the identifier 'e', which helper.hlsli #defines as a float literal", path.generic_string()));
            }
        }
    }
}

TEST(meshCull_p6_degenerate_inputs_behind_the_camera_always_survive)
{
    const float nonPositive[] = { 0.0f, -0.0f, -1.0f, -1.0e30f, -(std::numeric_limits<float>::infinity)() };
    const float hostile[] = { (std::numeric_limits<float>::quiet_NaN)(), (std::numeric_limits<float>::infinity)(), 0.0f, 1.0e30f };
    for (const float w : nonPositive)
    {
        for (const float junk : hostile)
        {
            for (size_t behind = 0; behind < 3; ++behind)
            {
                clipTriangle clip = { clipVertex{ junk, junk, junk, 1.0f }, clipVertex{ junk, 0.0f, 0.0f, 1.0f }, clipVertex{ 0.0f, junk, 0.0f, 1.0f } };
                clip[behind].w = w;
                EXPECT_TRUE(clusterTriangleSurvives(clip, 1, 1600, 900));
                EXPECT_TRUE(clusterTriangleSurvives(clip, 0, 1600, 900));
            }
        }
    }
}

TEST(meshCull_p6_collinear_and_coincident_triangles_are_culled_when_enabled)
{
    latticeTriangle coincident;
    coincident.quarterX = { 400, 400, 400 };
    coincident.quarterY = { 400, 400, 400 };
    EXPECT_FALSE(survivesLattice(coincident, 1));
    EXPECT_TRUE(survivesLattice(coincident, 0));

    latticeTriangle collinear;
    collinear.quarterX = { 0, 200, 400 };
    collinear.quarterY = { 0, 200, 400 };
    EXPECT_FALSE(survivesLattice(collinear, 1));
    EXPECT_TRUE(survivesLattice(collinear, 0));
}

TEST(meshCull_boundary_front_facing_pixel_covering_triangle_survives_and_its_mirror_is_culled)
{
    latticeTriangle front;
    front.quarterX = { 0, 0, 40 };
    front.quarterY = { 0, 40, 0 };
    EXPECT_TRUE(survivesLattice(front, 1));
    EXPECT_FALSE(survivesLattice(front.permuted(0, 2, 1), 1));

    latticeTriangle coversOneCentre;
    coversOneCentre.quarterX = { 1, 1, 3 };
    coversOneCentre.quarterY = { 1, 3, 1 };
    EXPECT_TRUE(survivesLattice(coversOneCentre, 1));

    latticeTriangle missesEveryCentre;
    missesEveryCentre.quarterX = { 3, 3, 4 };
    missesEveryCentre.quarterY = { 5, 7, 5 };
    EXPECT_FALSE(survivesLattice(missesEveryCentre, 1));
    EXPECT_TRUE(survivesLattice(missesEveryCentre, 0));
}

TEST(meshCull_p1_cull_disabled_keeps_every_triangle_and_any_nonzero_flag_acts_as_enabled)
{
    const auto property = [] {
        const latticeTriangle triangle = generateLatticeTriangle();
        const uint flag = *rc::gen::suchThat(rc::gen::arbitrary<uint>(), [](uint value) { return value != 0; });
        RC_ASSERT(survivesLattice(triangle, 0));
        RC_ASSERT(survivesLattice(triangle, flag) == survivesLattice(triangle, 1));
    };
    EXPECT_PROPERTY("cullEnable 0 keeps every triangle and any nonzero cullEnable behaves like 1", property);
}

TEST(meshCull_p2_winding_flip_never_lets_both_orientations_survive)
{
    const auto property = [] {
        const latticeTriangle triangle = generateLatticeTriangle();
        const latticeTriangle flipped = triangle.permuted(0, 2, 1);
        const bool original = survivesLattice(triangle, 1);
        const bool mirrored = survivesLattice(flipped, 1);
        RC_ASSERT(!(original && mirrored));
        const screenTriangle screen = toScreen(triangle.clip(), triangle.width, triangle.height);
        if (area2Of(screen) != 0.0f && !subPixelOf(screen))
        {
            RC_ASSERT(original != mirrored);
        }
    };
    EXPECT_PROPERTY("reversing the winding of a non-degenerate, pixel-covering triangle flips the survive decision", property);
}

TEST(meshCull_p5_cyclic_vertex_rotation_preserves_the_decision)
{
    const auto property = [] {
        const latticeTriangle triangle = generateLatticeTriangle();
        const uint flag = *rc::gen::element(0u, 1u);
        const bool reference = survivesLattice(triangle, flag);
        RC_ASSERT(survivesLattice(triangle.permuted(1, 2, 0), flag) == reference);
        RC_ASSERT(survivesLattice(triangle.permuted(2, 0, 1), flag) == reference);
    };
    EXPECT_PROPERTY("rotating the vertex order (same winding) never changes the survive decision", property);
}

TEST(meshCull_p2_whole_pixel_translation_preserves_the_decision)
{
    const auto property = [] {
        const latticeTriangle triangle = generateLatticeTriangle();
        const int shiftX = *rc::gen::inRange(-32, 33);
        const int shiftY = *rc::gen::inRange(-32, 33);
        latticeTriangle shifted = triangle;
        for (size_t i = 0; i < 3; ++i)
        {
            shifted.quarterX[i] += 4 * shiftX;
            shifted.quarterY[i] += 4 * shiftY;
        }
        RC_ASSERT(survivesLattice(shifted, 1) == survivesLattice(triangle, 1));
    };
    EXPECT_PROPERTY("translating a triangle by whole pixels keeps the survive decision", property);
}

TEST(meshCull_p2_homogeneous_rescaling_of_each_vertex_preserves_the_decision)
{
    const auto property = [] {
        const latticeTriangle triangle = generateLatticeTriangle();
        latticeTriangle rescaled = triangle;
        for (size_t i = 0; i < 3; ++i)
        {
            rescaled.wExponent[i] = *rc::gen::inRange(-6, 13);
        }
        RC_ASSERT(survivesLattice(rescaled, 1) == survivesLattice(triangle, 1));
    };
    EXPECT_PROPERTY("scaling a clip vertex by a positive power of two (same projected point) keeps the survive decision", property);
}

TEST(meshCull_p6_degenerate_lattice_triangles_never_survive_with_cull_enabled)
{
    const auto property = [] {
        latticeTriangle triangle = generateLatticeTriangle();
        const int step = *rc::gen::inRange(-3, 4);
        triangle.quarterX[2] = triangle.quarterX[0] + step * (triangle.quarterX[1] - triangle.quarterX[0]);
        triangle.quarterY[2] = triangle.quarterY[0] + step * (triangle.quarterY[1] - triangle.quarterY[0]);
        RC_ASSERT(!survivesLattice(triangle, 1));
    };
    EXPECT_PROPERTY("a zero-area triangle is never kept when triangle culling is on", property);
}

TEST(meshCull_invariant_triangle_count_clamp_text_is_shared_by_both_paths)
{
    const std::string culling = readNormalized(CULLING_SHADER);
    const std::string visBuffer = readNormalized(VISBUFFER_SHADER);
    const std::string shared = readNormalized(CULLING_INCLUDE);
    if (culling.empty() || visBuffer.empty() || shared.empty())
    {
        return;
    }
    expectCount(shared, CULLING_INCLUDE, "#defineCLUSTER_THREAD_NUM64", 1);
    expectCount(culling, CULLING_SHADER, "#defineCLUSTER_THREAD_NUM", 0);
    expectCount(shared, CULLING_INCLUDE, "uintclusterTriangleCount(uint3clusterRecord){returnmin(clusterRecord.y,CLUSTER_THREAD_NUM);}", 1);
    expectCount(shared, CULLING_INCLUDE, "[branch]if(localTri<clusterTriangleCount(clusterRecord)){", 1);
    expectCount(culling, CULLING_SHADER, "uint3rec=uint3(0,0,0);if(inDraw){clusterSlot=clusterIndirection.Load(groupID.x*4);rec=outClusterArgs.Load3(clusterSlot*4*3);}", 1);
    expectCount(culling, CULLING_SHADER, "debugStats.InterlockedAdd(CULL_STAT_TRI_CANDIDATE_SLOT*4,clusterTriangleCount(rec),prevTriCandidates);", 1);
    expectCount(culling, CULLING_SHADER, "debugStats.InterlockedAdd(CULL_STAT_TRI_SURVIVOR_SLOT*4,visibleTotal,prevTriSurvivors);", 1);
    expectCount(culling, CULLING_SHADER, "indexSize", 0);
    expectCount(culling, CULLING_SHADER, "indexTotal", 0);
    expectCount(visBuffer, VISBUFFER_SHADER, "uint3rec=uint3(0,0,0);if(clusterSlot<MAX_CLUSTERS){rec=clusterArgs.Load3(clusterSlot*12);}", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "uinttriCount=clusterTriangleCount(rec);", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "uintsurvivorTotal=countbits(gsTriMaskLow)+countbits(gsTriMaskHigh);if(triCount!=0){", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "meshDebugStats.InterlockedAdd(CULL_STAT_TRI_CANDIDATE_SLOT*4,triCount,prevCandidates);", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "meshDebugStats.InterlockedAdd(CULL_STAT_TRI_SURVIVOR_SLOT*4,survivorTotal,prevSurvivors);", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "meshDebugStats.InterlockedAdd(", 2);

#if ENGINE_USE_MS
    EXPECT_EQ(MESH_MS_MAX_VERTICES, MESH_VERTEX_CAPACITY);
    EXPECT_EQ(MESH_MS_MAX_VERTICES, meshlet::MAX_VERTICES);
    EXPECT_EQ(MESH_MS_MAX_PRIMITIVES, CLUSTER_TRIANGLES);
    EXPECT_TRUE(MESH_MS_THREADS >= MESH_MS_MAX_PRIMITIVES);
    EXPECT_EQ(MESH_MS_TASK_THREADS, CLUSTER_TRIANGLES);
    EXPECT_TRUE(MESH_MS_TASK_THREADS <= 128u);
    EXPECT_TRUE(MESH_MS_THREADS <= TRI_MASK_BITS);
    EXPECT_TRUE(MESH_MS_TASK_THREADS <= TRI_MASK_BITS);
#endif // ENGINE_USE_MS
}

TEST(meshCull_boundary_triangle_count_clamp_at_64)
{
    struct clampCase
    {
        uint recordTriangles;
        uint triangles;
    };
    const clampCase cases[] = {
        { 0u, 0u }, { 1u, 1u }, { 2u, 2u }, { 63u, 63u }, { 64u, 64u }, { 65u, 64u }, { 192u, 64u },
        { 65535u, 64u }, { 0x7FFFFFFFu, 64u }, { (std::numeric_limits<uint>::max)(), 64u },
    };
    for (const clampCase& c : cases)
    {
        EXPECT_EQ(meshTriangleCount(c.recordTriangles), c.triangles);
        EXPECT_EQ(rasterizerValidTriangles(c.recordTriangles), c.triangles);
        EXPECT_EQ(rasterizerCandidateStat(c.recordTriangles), c.triangles);
    }
}

TEST(meshCull_p1_mesh_and_rasterizer_agree_on_triangle_count_for_any_record_count)
{
    const auto property = [] {
        const uint recordTriangles = *rc::gen::arbitrary<uint>();
        const uint mesh = meshTriangleCount(recordTriangles);
        RC_ASSERT(mesh <= CLUSTER_TRIANGLES);
        RC_ASSERT(mesh <= recordTriangles);
        RC_ASSERT(mesh == rasterizerValidTriangles(recordTriangles));
        RC_ASSERT(mesh == rasterizerCandidateStat(recordTriangles));
        if (mesh > 0)
        {
            RC_ASSERT(mesh - 1 < (std::min)(recordTriangles, CLUSTER_TRIANGLES));
        }
    };
    EXPECT_PROPERTY("MS triangle count == rasterizer valid lanes == rasterizer candidate stat, and the last lane stays inside the meshlet triangle count", property);
}

TEST(meshCull_p2_triangle_count_is_monotone_in_record_count)
{
    const auto property = [] {
        const uint a = *rc::gen::arbitrary<uint>();
        const uint b = *rc::gen::arbitrary<uint>();
        const uint low = (std::min)(a, b);
        const uint high = (std::max)(a, b);
        RC_ASSERT(meshTriangleCount(low) <= meshTriangleCount(high));
    };
    EXPECT_PROPERTY("growing the cluster index count never lowers the MS triangle count", property);
}

TEST(meshCull_p1_task_group_stats_equal_mask_popcount_and_rasterizer_stats)
{
    const auto property = [] {
        const taskClusterInput input = generateTaskCluster();
        const uint64_t surviveMask = *rc::gen::arbitrary<uint64_t>();
        const taskGroupModel group = runTaskGroup(input, surviveMask, ascendingThreadOrder());
        const uint triCount = meshTriangleCount(input.triangleCount);
        const uint64_t mask = fullMask(group.payload);
        const uint popcount = static_cast<uint>(std::popcount(mask));
        RC_ASSERT(group.candidateStat == rasterizerCandidateStat(input.triangleCount));
        RC_ASSERT(group.survivorStat == popcount);
        RC_ASSERT(group.survivorStat == rasterizerSurvivorStat(input.triangleCount, surviveMask));
        RC_ASSERT(group.survivorStat <= group.candidateStat);
        RC_ASSERT(triCount == CLUSTER_TRIANGLES || (mask >> triCount) == 0);
        RC_ASSERT((mask & ~surviveMask) == 0);
        RC_ASSERT(group.meshGroups == (popcount > 0 ? 1u : 0u));
        RC_ASSERT(group.payload.clusterSlot == input.clusterSlot);
        RC_ASSERT(group.payload.globalClusterIndex == input.globalClusterIndex);
        RC_ASSERT(group.payload.packedID == input.packedID);
    };
    EXPECT_PROPERTY("per task group: candidates == rasterizer candidates, survivors == popcount(triMask) == rasterizer survivors, mask only holds valid surviving triangles, and 0 or 1 mesh group is launched", property);
}

TEST(meshCull_p4_mesh_compaction_is_an_order_preserving_bijection_onto_the_rasterizer_survivor_list)
{
    const auto property = [] {
        const taskClusterInput input = generateTaskCluster();
        const uint64_t surviveMask = *rc::gen::arbitrary<uint64_t>();
        const taskGroupModel task = runTaskGroup(input, surviveMask, ascendingThreadOrder());
        const meshletModel source = stripMeshlet(input.triangleCount);
        const meshGroupModel mesh = runMeshGroup(task.payload, source);
        const std::vector<uint> rasterizerOrder = rasterizerCompactedOrder(input.triangleCount, surviveMask);
        RC_ASSERT(mesh.primitiveCount == task.survivorStat);
        const std::string violation = compactionViolation(mesh, rasterizerOrder, input.clusterSlot, input.globalClusterIndex);
        if (!violation.empty())
        {
            RC_FAIL(violation);
        }
        const std::string indexed = indexedOutputViolation(mesh, source);
        if (!indexed.empty())
        {
            RC_FAIL(indexed);
        }
        for (const meshPrimitiveModel& primitive : mesh.written)
        {
            uint decodedSlot = 0;
            uint decodedTri = 0;
            decodeVisID(primitive.visID, decodedSlot, decodedTri);
            RC_ASSERT(decodedTri == primitive.sourceTri);
            RC_ASSERT(rasterizerOrder[primitive.outTri] == decodedTri);
            RC_ASSERT(primitive.indices == source.cornersOf(decodedTri));
        }
    };
    EXPECT_PROPERTY("MS outTri maps the set mask bits one-to-one and in ascending order onto 0..survivorCount-1, the same order rasterizer_cs stores, visID keeps the original triangle, and tris[outTri] holds that triangle's meshlet-local corners", property);
}

TEST(meshCull_p5_task_mask_and_payload_do_not_depend_on_thread_completion_order)
{
    const auto property = [] {
        const taskClusterInput input = generateTaskCluster();
        const uint64_t surviveMask = *rc::gen::arbitrary<uint64_t>();
        const taskGroupModel reference = runTaskGroup(input, surviveMask, ascendingThreadOrder());
        const taskGroupModel shuffled = runTaskGroup(input, surviveMask, generateThreadOrder());
        RC_ASSERT(shuffled == reference);
        std::vector<uint> reversed = ascendingThreadOrder();
        std::reverse(reversed.begin(), reversed.end());
        RC_ASSERT(runTaskGroup(input, surviveMask, reversed) == reference);
    };
    EXPECT_PROPERTY("any order of the groupshared InterlockedOr calls yields the same payload, stats and mesh group count", property);
}

TEST(meshCull_p6_empty_full_partial_and_single_bit_masks_compact_correctly)
{
    taskClusterInput input;
    input.clusterSlot = 7;
    input.globalClusterIndex = 3000;
    input.triangleCount = CLUSTER_TRIANGLES;
    input.packedID = 0x12345u;
    const std::vector<uint> order = ascendingThreadOrder();

    const taskGroupModel emptyTask = runTaskGroup(input, 0, order);
    const meshGroupModel emptyMesh = runMeshGroup(emptyTask.payload);
    EXPECT_EQ(emptyTask.meshGroups, 0u);
    EXPECT_EQ(emptyTask.candidateStat, CLUSTER_TRIANGLES);
    EXPECT_EQ(emptyTask.survivorStat, 0u);
    EXPECT_EQ(emptyMesh.vertexCount, 0u);
    EXPECT_EQ(emptyMesh.primitiveCount, 0u);
    EXPECT_TRUE(emptyMesh.written.empty());
    EXPECT_TRUE(emptyMesh.vertexWrites.empty());
    EXPECT_FALSE(emptyMesh.headerLoaded);

    const uint64_t allSurvive = (std::numeric_limits<uint64_t>::max)();
    const taskGroupModel fullTask = runTaskGroup(input, allSurvive, order);
    const meshGroupModel fullMeshGroup = runMeshGroup(fullTask.payload);
    EXPECT_EQ(fullTask.meshGroups, 1u);
    EXPECT_EQ(fullTask.survivorStat, CLUSTER_TRIANGLES);
    EXPECT_EQ(fullMeshGroup.primitiveCount, CLUSTER_TRIANGLES);
    EXPECT_EQ(fullMeshGroup.vertexCount, CLUSTER_TRIANGLES + 2u);
    EXPECT_EQ(fullMeshGroup.vertexWrites.size(), static_cast<size_t>(CLUSTER_TRIANGLES + 2u));
    EXPECT_EQ(fullMeshGroup.written.size(), static_cast<size_t>(CLUSTER_TRIANGLES));
    for (const meshPrimitiveModel& primitive : fullMeshGroup.written)
    {
        EXPECT_EQ(primitive.outTri, primitive.sourceTri);
        EXPECT_TRUE(primitive.indices == (localTriangle{ primitive.sourceTri, primitive.sourceTri + 1u, primitive.sourceTri + 2u }));
    }
    EXPECT_TRUE(indexedOutputViolation(fullMeshGroup, stripMeshlet(CLUSTER_TRIANGLES)).empty());
    EXPECT_TRUE(compactionViolation(fullMeshGroup, rasterizerCompactedOrder(input.triangleCount, allSurvive), input.clusterSlot, input.globalClusterIndex).empty());

    for (uint position = 0; position < CLUSTER_TRIANGLES; ++position)
    {
        const uint64_t single = uint64_t{ 1 } << position;
        const taskGroupModel task = runTaskGroup(input, single, order);
        const meshGroupModel mesh = runMeshGroup(task.payload);
        EXPECT_EQ(task.meshGroups, 1u);
        EXPECT_EQ(mesh.primitiveCount, 1u);
        EXPECT_EQ(mesh.written.size(), static_cast<size_t>(1));
        if (mesh.written.size() == 1)
        {
            EXPECT_EQ(mesh.written[0].outTri, 0u);
            EXPECT_EQ(mesh.written[0].sourceTri, position);
        }
    }

    const uint64_t straddlesWords = (uint64_t{ 1 } << 31) | (uint64_t{ 1 } << 32) | (uint64_t{ 1 } << 63) | 1u;
    const meshGroupModel straddle = runMeshGroup(runTaskGroup(input, straddlesWords, order).payload);
    EXPECT_EQ(straddle.written.size(), static_cast<size_t>(4));
    if (straddle.written.size() == 4)
    {
        const uint expectedSource[4] = { 0u, 31u, 32u, 63u };
        for (uint k = 0; k < 4; ++k)
        {
            EXPECT_EQ(straddle.written[k].outTri, k);
            EXPECT_EQ(straddle.written[k].sourceTri, expectedSource[k]);
        }
    }

    taskClusterInput partial = input;
    partial.triangleCount = 33;
    const taskGroupModel partialTask = runTaskGroup(partial, allSurvive, order);
    const meshGroupModel partialMesh = runMeshGroup(partialTask.payload);
    EXPECT_EQ(partialTask.candidateStat, 33u);
    EXPECT_EQ(partialTask.survivorStat, 33u);
    EXPECT_EQ(partialMesh.primitiveCount, 33u);
    EXPECT_EQ(partialTask.payload.maskHigh, 1u);
    EXPECT_TRUE(compactionViolation(partialMesh, rasterizerCompactedOrder(partial.triangleCount, allSurvive), partial.clusterSlot, partial.globalClusterIndex).empty());
}

TEST(meshCull_p6_invalid_cluster_slot_launches_nothing_and_a_hostile_payload_emits_nothing)
{
    const std::vector<uint> order = ascendingThreadOrder();
    const uint64_t allSurvive = (std::numeric_limits<uint64_t>::max)();
    for (const uint badSlot : { MAX_CLUSTERS, MAX_CLUSTERS + 1u, (std::numeric_limits<uint>::max)() })
    {
        taskClusterInput input;
        input.clusterSlot = badSlot;
        input.globalClusterIndex = 99;
        input.triangleCount = CLUSTER_TRIANGLES;
        input.packedID = 5;
        const taskGroupModel task = runTaskGroup(input, allSurvive, order);
        EXPECT_EQ(task.meshGroups, 0u);
        EXPECT_EQ(task.candidateStat, 0u);
        EXPECT_EQ(task.survivorStat, 0u);
        EXPECT_EQ(fullMask(task.payload), uint64_t{ 0 });

        meshPayloadModel hostile;
        hostile.clusterSlot = badSlot;
        hostile.maskLow = 0xFFFFFFFFu;
        hostile.maskHigh = 0xFFFFFFFFu;
        const meshGroupModel mesh = runMeshGroup(hostile);
        EXPECT_EQ(mesh.vertexCount, 0u);
        EXPECT_EQ(mesh.primitiveCount, 0u);
        EXPECT_TRUE(mesh.written.empty());
    }
}

TEST(meshCull_p6_any_payload_keeps_mesh_writes_inside_the_declared_output_counts)
{
    const auto property = [] {
        meshPayloadModel payload;
        payload.clusterSlot = *rc::gen::oneOf(rc::gen::inRange(0u, MAX_CLUSTERS), rc::gen::arbitrary<uint>());
        payload.globalClusterIndex = *rc::gen::arbitrary<uint>();
        payload.packedID = *rc::gen::arbitrary<uint>();
        payload.maskLow = *rc::gen::arbitrary<uint>();
        payload.maskHigh = *rc::gen::arbitrary<uint>();
        meshletModel source;
        source.vertexCount = *rc::gen::oneOf(rc::gen::inRange(0u, MESH_VERTEX_CAPACITY + 3u), rc::gen::arbitrary<uint>());
        const uint cornerLimit = *rc::gen::oneOf(rc::gen::just(source.vertexCount), rc::gen::arbitrary<uint>());
        for (uint t = 0; t < CLUSTER_TRIANGLES; ++t)
        {
            const uint limit = (std::max)(cornerLimit, 1u);
            source.corners.push_back({ *rc::gen::inRange(0u, limit), *rc::gen::inRange(0u, limit), *rc::gen::inRange(0u, limit) });
        }
        const meshGroupModel mesh = runMeshGroup(payload, source);
        RC_ASSERT(mesh.primitiveCount <= CLUSTER_TRIANGLES);
        RC_ASSERT(mesh.vertexCount <= MESH_VERTEX_CAPACITY);
        RC_ASSERT(mesh.written.size() == mesh.primitiveCount);
        std::set<uint> used;
        for (const meshPrimitiveModel& primitive : mesh.written)
        {
            RC_ASSERT(primitive.outTri < mesh.primitiveCount);
            for (const uint index : primitive.indices)
            {
                RC_ASSERT(index < mesh.vertexCount);
            }
            RC_ASSERT(used.insert(primitive.outTri).second);
            RC_ASSERT(((fullMask(payload) >> primitive.sourceTri) & 1u) != 0);
        }
        const std::string indexed = indexedOutputViolation(mesh, source);
        if (!indexed.empty())
        {
            RC_FAIL(indexed);
        }
        const bool validMeshlet = source.vertexCount >= 1 && source.vertexCount <= MESH_VERTEX_CAPACITY;
        if (payload.clusterSlot >= MAX_CLUSTERS || fullMask(payload) == 0 || !validMeshlet)
        {
            RC_ASSERT(mesh.written.empty());
            RC_ASSERT(mesh.vertexWrites.empty());
            RC_ASSERT(mesh.vertexCount == 0u && mesh.primitiveCount == 0u);
        }
    };
    EXPECT_PROPERTY("for any payload and any (even corrupt) meshlet vertex count and corners, every MS vertex and index write lands inside SetMeshOutputCounts, every index is < vertexCount, and no two threads share an output primitive", property);
}

TEST(meshCull_p6_corrupt_meshlet_vertex_counts_and_out_of_range_corners_never_escape_the_declared_outputs)
{
    meshPayloadModel payload;
    payload.clusterSlot = 4;
    payload.globalClusterIndex = 11;
    payload.maskLow = 0x80000001u;
    payload.maskHigh = 0x1u;

    for (const uint badCount : { 0u, MESH_VERTEX_CAPACITY + 1u, 0xFFFFFFFFu })
    {
        meshletModel source = stripMeshlet(CLUSTER_TRIANGLES);
        source.vertexCount = badCount;
        const meshGroupModel mesh = runMeshGroup(payload, source);
        EXPECT_TRUE(mesh.headerLoaded);
        EXPECT_EQ(mesh.vertexCount, 0u);
        EXPECT_EQ(mesh.primitiveCount, 0u);
        EXPECT_TRUE(mesh.written.empty());
        EXPECT_TRUE(mesh.vertexWrites.empty());
    }

    meshletModel capped;
    capped.vertexCount = MESH_VERTEX_CAPACITY;
    for (uint t = 0; t < CLUSTER_TRIANGLES; ++t)
    {
        capped.corners.push_back({ 2u * t, 2u * t + 1u, MESH_VERTEX_CAPACITY - 1u });
    }
    const meshGroupModel atCap = runMeshGroup(payload, capped);
    EXPECT_EQ(atCap.vertexCount, MESH_VERTEX_CAPACITY);
    EXPECT_EQ(atCap.primitiveCount, 3u);
    EXPECT_EQ(atCap.vertexWrites.size(), static_cast<size_t>(MESH_VERTEX_CAPACITY));
    EXPECT_TRUE(indexedOutputViolation(atCap, capped).empty());

    meshletModel hostile = stripMeshlet(CLUSTER_TRIANGLES);
    hostile.vertexCount = 10;
    hostile.corners[0] = { 0u, 1u, 10u };
    hostile.corners[31] = { 9u, 9u, 9u };
    hostile.corners[32] = { 0xFFFFFFFFu, 2u, 3u };
    const meshGroupModel guarded = runMeshGroup(payload, hostile);
    EXPECT_EQ(guarded.vertexCount, 10u);
    EXPECT_EQ(guarded.primitiveCount, 3u);
    EXPECT_EQ(guarded.written.size(), static_cast<size_t>(3));
    if (guarded.written.size() == 3)
    {
        EXPECT_TRUE(guarded.written[0].indices == (localTriangle{ 0u, 0u, 0u }));
        EXPECT_TRUE(guarded.written[1].indices == (localTriangle{ 9u, 9u, 9u }));
        EXPECT_TRUE(guarded.written[2].indices == (localTriangle{ 0u, 0u, 0u }));
        EXPECT_EQ(guarded.written[2].sourceTri, 32u);
    }
    EXPECT_TRUE(indexedOutputViolation(guarded, hostile).empty());

    meshletModel single = stripMeshlet(1);
    EXPECT_EQ(single.vertexCount, 3u);
    meshPayloadModel one = payload;
    one.maskLow = 1u;
    one.maskHigh = 0u;
    const meshGroupModel tiny = runMeshGroup(one, single);
    EXPECT_EQ(tiny.vertexCount, 3u);
    EXPECT_EQ(tiny.vertexWrites.size(), static_cast<size_t>(3));
    EXPECT_TRUE(indexedOutputViolation(tiny, single).empty());
}

TEST(meshCull_p2_metamorphic_vertex_work_depends_on_the_meshlet_not_on_the_survivor_count)
{
    const auto property = [] {
        meshPayloadModel payload;
        payload.clusterSlot = *rc::gen::inRange(0u, MAX_CLUSTERS);
        const uint64_t mask = *rc::gen::arbitrary<uint64_t>();
        RC_PRE(mask != 0);
        const uint64_t subset = mask & *rc::gen::arbitrary<uint64_t>();
        RC_PRE(subset != 0);
        payload.maskLow = static_cast<uint>(mask);
        payload.maskHigh = static_cast<uint>(mask >> 32);
        meshPayloadModel fewer = payload;
        fewer.maskLow = static_cast<uint>(subset);
        fewer.maskHigh = static_cast<uint>(subset >> 32);
        const meshletModel source = stripMeshlet(CLUSTER_TRIANGLES);
        const meshGroupModel all = runMeshGroup(payload, source);
        const meshGroupModel some = runMeshGroup(fewer, source);
        RC_ASSERT(all.vertexCount == source.vertexCount);
        RC_ASSERT(some.vertexCount == source.vertexCount);
        RC_ASSERT(all.vertexWrites.size() == some.vertexWrites.size());
        RC_ASSERT(some.primitiveCount <= all.primitiveCount);
        RC_ASSERT(some.primitiveCount == static_cast<uint>(std::popcount(subset)));
    };
    EXPECT_PROPERTY("dropping survivors never changes the declared vertex count (each meshlet vertex is transformed once) and never increases the primitive count", property);
}

TEST(meshCull_invariant_mesh_shader_sets_output_counts_once_and_uniformly_before_any_write)
{
    const std::string visBuffer = readNormalized(VISBUFFER_SHADER);
    if (visBuffer.empty())
    {
        return;
    }
    expectCount(visBuffer, VISBUFFER_SHADER, "SetMeshOutputCounts(", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "SetMeshOutputCounts(outVertexCount,outPrimitiveCount);", 1);
    const size_t body = bodyStartOf(visBuffer, "voidvisBuffer_ms(");
    const size_t setCounts = visBuffer.find("SetMeshOutputCounts(");
    if (body == std::string::npos || setCounts == std::string::npos || setCounts < body)
    {
        MESH_CULL_FAIL("visBuffer_ms body or its SetMeshOutputCounts call was not found");
        return;
    }
    const std::string prefix = visBuffer.substr(body, setCounts - body);
    EXPECT_TRUE(prefix.find("verts[") == std::string::npos);
    EXPECT_TRUE(prefix.find("tris[") == std::string::npos);
    EXPECT_TRUE(prefix.find("prims[") == std::string::npos);
    EXPECT_TRUE(prefix.find("return") == std::string::npos);
    EXPECT_EQ(prefix, std::string("uintsurvivorCount=payload.clusterSlot<MAX_CLUSTERS?countbits(payload.triMask.x)+countbits(payload.triMask.y):0;"
                                  "meshletHeaderheader=(meshletHeader)0;if(survivorCount>0){header=loadMeshletHeader(meshletHeaders,payload.globalClusterIndex);}"
                                  "uintvertexCount=header.vertexCount;boolmeshletValid=survivorCount>0&&vertexCount>=1&&vertexCount<=MESH_MS_MAX_VERTICES;"
                                  "uintoutVertexCount=meshletValid?vertexCount:0;uintoutPrimitiveCount=meshletValid?survivorCount:0;"));
    const std::string meshBody = functionBody(visBuffer, "voidvisBuffer_ms(");
    EXPECT_TRUE(everyOccurrenceAtTopLevel(meshBody, "SetMeshOutputCounts("));
    expectCount(readNormalized(CULLING_INCLUDE), CULLING_INCLUDE, "[branch]if(localTri<clusterTriangleCount(clusterRecord)){", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "boolcornersValid=all(corners<vertexCount);", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "tris[outTri]=cornersValid?corners:uint3(0,0,0);", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "tris[outTri]=uint3(outTri*3,outTri*3+1,outTri*3+2);", 0);
    EXPECT_TRUE(meshBody.find("min(") == std::string::npos);
    EXPECT_TRUE(meshBody.find("clamp(") == std::string::npos);
    expectCount(visBuffer, VISBUFFER_SHADER, "outverticesvisBufferVertexverts[MESH_MS_MAX_VERTICES],", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, ".cull", 0);
    expectCount(visBuffer, VISBUFFER_SHADER, "SV_CullPrimitive", 0);
    expectCount(visBuffer, VISBUFFER_SHADER, "[outputtopology(\"triangle\")][numthreads(MESH_MS_THREADS,1,1)]", 1);
}


TEST(meshCull_invariant_task_shader_builds_the_mask_between_barriers_and_dispatches_once_uniformly)
{
    const std::string visBuffer = readNormalized(VISBUFFER_SHADER);
    if (visBuffer.empty())
    {
        return;
    }
    expectCount(visBuffer, VISBUFFER_SHADER, "structvisMeshPayload{uintclusterSlot;uintglobalClusterIndex;uintpackedID;uint2triMask;};", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "groupsharedvisMeshPayloadmeshPayload;", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "groupshareduintgsTriMaskLow;", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "groupshareduintgsTriMaskHigh;", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "[numthreads(MESH_MS_TASK_THREADS,1,1)]voidrasterizer_ts(uint3groupID:SV_GroupID,uintthreadID:SV_GroupIndex){", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "DispatchMesh(", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "loadVisMeshCluster(", 0);

    const std::string taskBody = functionBody(visBuffer, "voidrasterizer_ts(");
    if (taskBody.empty())
    {
        MESH_CULL_FAIL("rasterizer_ts body was not found in visBuffer.hlsl");
        return;
    }
    const std::vector<std::string_view> steps = {
        "uintclusterSlot=clusterIndirection.Load(groupID.x*4);",
        "uint3rec=uint3(0,0,0);if(clusterSlot<MAX_CLUSTERS){rec=clusterArgs.Load3(clusterSlot*12);}",
        "uinttriCount=clusterTriangleCount(rec);",
        "if(threadID==0){gsTriMaskLow=0;gsTriMaskHigh=0;}",
        "GroupMemoryBarrierWithGroupSync();",
        "boolsurvives=clusterTriangleVisible(rec,threadID,triCullEnable);",
        "if(survives){uintpreviousMask;if(threadID<32){InterlockedOr(gsTriMaskLow,1u<<threadID,previousMask);}else{InterlockedOr(gsTriMaskHigh,1u<<(threadID-32),previousMask);}}",
        "GroupMemoryBarrierWithGroupSync();",
        "if(threadID==0){meshPayload.clusterSlot=clusterSlot;meshPayload.globalClusterIndex=rec.x;meshPayload.packedID=rec.z;meshPayload.triMask=uint2(gsTriMaskLow,gsTriMaskHigh);",
        "uintsurvivorTotal=countbits(gsTriMaskLow)+countbits(gsTriMaskHigh);if(triCount!=0){",
        "meshDebugStats.InterlockedAdd(CULL_STAT_TRI_CANDIDATE_SLOT*4,triCount,prevCandidates);",
        "meshDebugStats.InterlockedAdd(CULL_STAT_TRI_SURVIVOR_SLOT*4,survivorTotal,prevSurvivors);",
        "GroupMemoryBarrierWithGroupSync();",
        "uintsurvivorCount=countbits(gsTriMaskLow)+countbits(gsTriMaskHigh);",
        "DispatchMesh(survivorCount>0?1:0,1,1,meshPayload);",
    };
    const std::string outOfOrder = firstStepOutOfOrder(taskBody, steps);
    if (!outOfOrder.empty())
    {
        MESH_CULL_FAIL(std::format("rasterizer_ts: step '{}' is missing or out of order", outOfOrder));
    }
    EXPECT_TRUE(taskBody.ends_with("DispatchMesh(survivorCount>0?1:0,1,1,meshPayload);"));
    EXPECT_EQ(countOccurrences(taskBody, "GroupMemoryBarrierWithGroupSync();"), static_cast<size_t>(3));
    EXPECT_TRUE(everyOccurrenceAtTopLevel(taskBody, "GroupMemoryBarrierWithGroupSync();"));
    EXPECT_TRUE(everyOccurrenceAtTopLevel(taskBody, "DispatchMesh("));
    EXPECT_TRUE(everyOccurrenceAtTopLevel(taskBody, "uintsurvivorCount="));
    EXPECT_TRUE(everyOccurrenceAtTopLevel(taskBody, "boolsurvives=clusterTriangleVisible("));
    EXPECT_TRUE(taskBody.find("return") == std::string::npos);
    EXPECT_TRUE(taskBody.find("Wave") == std::string::npos);
    EXPECT_EQ(countOccurrences(taskBody, "InterlockedOr("), static_cast<size_t>(2));

    const std::string visibleBody = functionBody(readNormalized(CULLING_INCLUDE), "boolclusterTriangleVisible(");
    EXPECT_TRUE(visibleBody.find("GroupMemoryBarrier") == std::string::npos);
    EXPECT_TRUE(visibleBody.find("Wave") == std::string::npos);
    EXPECT_TRUE(visibleBody.find("return") == visibleBody.rfind("return"));
}

TEST(meshCull_invariant_mesh_shader_emits_only_payload_survivors_and_never_culls_itself)
{
    const std::string visBuffer = readNormalized(VISBUFFER_SHADER);
    if (visBuffer.empty())
    {
        return;
    }
    expectCount(visBuffer, VISBUFFER_SHADER, "voidvisBuffer_ms(uintthreadID:SV_GroupIndex,inpayloadvisMeshPayloadpayload,", 1);
    const std::string meshBody = functionBody(visBuffer, "voidvisBuffer_ms(");
    if (meshBody.empty())
    {
        MESH_CULL_FAIL("visBuffer_ms body was not found in visBuffer.hlsl");
        return;
    }
    const std::vector<std::string_view> steps = {
        "uintsurvivorCount=payload.clusterSlot<MAX_CLUSTERS?countbits(payload.triMask.x)+countbits(payload.triMask.y):0;",
        "SetMeshOutputCounts(outVertexCount,outPrimitiveCount);",
        "if(!meshletValid){return;}",
        "decodePackedID(payload.packedID,objID,meshIndex,lod);",
        "for(uintv=threadID;v<vertexCount;v+=MESH_MS_THREADS){",
        "verts[v].position=mul(proj.viewProj,float4(worldPos,1.0f));}",
        "uintword=threadID>>5;uintbit=threadID&31;uintmaskWord=word==0?payload.triMask.x:payload.triMask.y;boolemit=((maskWord>>bit)&1u)!=0;",
        "[branch]if(emit){uintoutTri=(word==0?0:countbits(payload.triMask.x))+countbits(maskWord&((1u<<bit)-1u));",
        "uint3corners=loadMeshletTriangle(meshletTriangles,header,threadID);",
        "tris[outTri]=cornersValid?corners:uint3(0,0,0);",
        "prims[outTri].visID=encodeVisID(payload.clusterSlot,threadID);",
    };
    const std::string outOfOrder = firstStepOutOfOrder(meshBody, steps);
    if (!outOfOrder.empty())
    {
        MESH_CULL_FAIL(std::format("visBuffer_ms: step '{}' is missing or out of order", outOfOrder));
    }
    const size_t vertexLoop = meshBody.find("for(uintv=threadID;v<vertexCount;v+=MESH_MS_THREADS){");
    const size_t emitBlock = meshBody.find("[branch]if(emit){");
    size_t vertexWrite = meshBody.find("verts[");
    while (vertexWrite != std::string::npos)
    {
        if (vertexLoop == std::string::npos || vertexWrite < vertexLoop || (emitBlock != std::string::npos && vertexWrite > emitBlock) || braceDepthAt(meshBody, vertexWrite) < 1)
        {
            MESH_CULL_FAIL("visBuffer_ms writes verts[ outside the per-vertex loop");
        }
        vertexWrite = meshBody.find("verts[", vertexWrite + 6);
    }
    EXPECT_EQ(countOccurrences(meshBody, "verts["), static_cast<size_t>(1));
    for (const std::string_view output : { std::string_view("tris["), std::string_view("prims[") })
    {
        size_t at = meshBody.find(output);
        while (at != std::string::npos)
        {
            if (emitBlock == std::string::npos || at < emitBlock || braceDepthAt(meshBody, at) < 1)
            {
                MESH_CULL_FAIL(std::format("visBuffer_ms writes {} outside the emit block", output));
            }
            at = meshBody.find(output, at + output.size());
        }
    }
    EXPECT_EQ(countOccurrences(meshBody, "return"), static_cast<size_t>(1));
    const size_t setCounts = meshBody.find("SetMeshOutputCounts(");
    const size_t earlyReturn = meshBody.find("if(!meshletValid){return;}");
    EXPECT_TRUE(setCounts != std::string::npos && earlyReturn != std::string::npos && setCounts < earlyReturn);
    for (const std::string_view forbidden : { std::string_view("clusterTriangleSurvives"), std::string_view("clusterTriangleVisible"), std::string_view("survives"), std::string_view("loadVisMeshCluster"), std::string_view("InterlockedAdd"), std::string_view("Wave"), std::string_view(".cull"), std::string_view("visibleTris"), std::string_view("groupshared"), std::string_view("GroupMemoryBarrier") })
    {
        if (meshBody.find(forbidden) != std::string::npos)
        {
            MESH_CULL_FAIL(std::format("visBuffer_ms still contains '{}'", forbidden));
        }
    }
}

TEST(meshCull_invariant_mesh_visid_keeps_the_original_triangle_and_the_resolve_reads_it_back)
{
    const std::string visBuffer = readNormalized(VISBUFFER_SHADER);
    const std::string packing = readNormalized(PACKING_SHADER);
    const std::string culling = readNormalized(CULLING_SHADER);
    if (visBuffer.empty() || packing.empty() || culling.empty())
    {
        return;
    }
    expectCount(packing, PACKING_SHADER, "return((clusterSlot&0x3FFFF)<<6)|(localTri&0x3F);", 1);
    expectCount(packing, PACKING_SHADER, "clusterSlot=(v>>6)&0x3FFFF;localTri=v&0x3F;", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "prims[outTri].visID=encodeVisID(payload.clusterSlot,threadID);", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "meshPayload.clusterSlot=clusterSlot;", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "meshPayload.globalClusterIndex=rec.x;", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "meshPayload.packedID=rec.z;", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "uintlocalTri=visibleTris.Load((clusterSlot*64+(vertexID/3))*4);meshletHeaderheader=loadMeshletHeader(meshletHeaders,rec.x);uint3corners=loadMeshletTriangle(meshletTriangles,header,localTri);uintsourceVertex=loadMeshletSourceVertex(meshletVertices,header,corners[vertexID%3]);", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "result.prim.visID=encodeVisID(clusterSlot,localTri);", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "uint3rec=clusterArgs.Load3(clusterSlot*12);", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "if(vertexID<rec.y*3){", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "meshletHeaderheader=loadMeshletHeader(meshletHeaders,clusterArgs.Load(clusterSlot*12));uint3corners=loadMeshletTriangle(meshletTriangles,header,localTri);", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "decodeVisID(visID,clusterSlot,localTri);result.packedID=clusterArgs.Load((clusterSlot*3+2)*4);", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "fetchGbufferTriangle(s.clusterSlot,s.localTri,s.meshIndex,s.objID,tri);", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "visResolveMeshPath", 0);
    expectCount(visBuffer, VISBUFFER_SHADER, "triStart", 0);
    expectCount(visBuffer, VISBUFFER_SHADER, "cb_visResolve", 0);
    expectCount(culling, CULLING_SHADER, "uintglobalClusterIndex=clusterOffset+clusterIndex;meshletHeaderheader=loadMeshletHeader(meshletHeaders,globalClusterIndex);if(offset<MAX_CLUSTERS){outClusterArgs.Store3(offset*4*3,uint3(globalClusterIndex,header.triangleCount,packedID));", 1);
    expectCount(culling, CULLING_SHADER, "outVisibleTris.Store((clusterSlot*CLUSTER_THREAD_NUM+slot)*4,threadID);", 1);
    expectCount(culling, CULLING_SHADER, "outVisibleTris.Store(", 1);
    expectCount(culling, CULLING_SHADER, "outClusterArgs.Store((clusterSlot*3+1)*4,visibleTotal);", 1);
    expectCount(culling, CULLING_SHADER, "firstIndex", 0);
}

TEST(meshCull_p4_visid_round_trip_and_resolve_decodes_the_triangle_each_path_rasterized)
{
    const auto property = [] {
        taskClusterInput input;
        input.clusterSlot = *rc::gen::inRange(0u, MAX_CLUSTERS);
        input.globalClusterIndex = *rc::gen::arbitrary<uint>();
        input.triangleCount = *rc::gen::oneOf(rc::gen::inRange(0u, 70u), rc::gen::arbitrary<uint>());
        input.packedID = *rc::gen::arbitrary<uint>();
        const uint64_t surviveMask = *rc::gen::arbitrary<uint64_t>();
        const std::array<uint, 3> clusterArgsAfterCull = { input.globalClusterIndex, input.triangleCount, input.packedID };

        const meshGroupModel mesh = runMeshGroup(runTaskGroup(input, surviveMask, ascendingThreadOrder()).payload);
        std::set<uint> meshTriangles;
        for (const meshPrimitiveModel& primitive : mesh.written)
        {
            uint decodedSlot = 0;
            uint decodedTri = 0;
            decodeVisID(primitive.visID, decodedSlot, decodedTri);
            RC_ASSERT(decodedSlot == input.clusterSlot);
            RC_ASSERT(primitive.headerCluster == clusterArgsAfterCull[0]);
            RC_ASSERT(decodedTri == primitive.headerTri);
            RC_ASSERT(laneInCluster(input.triangleCount, decodedTri));
            meshTriangles.insert(decodedTri);
        }

        const std::vector<uint> visibleTris = rasterizerCompactedOrder(input.triangleCount, surviveMask);
        const std::array<uint, 3> clusterArgsAfterRasterizer = { clusterArgsAfterCull[0], static_cast<uint>(visibleTris.size()), clusterArgsAfterCull[2] };
        std::set<uint> vertexTriangles;
        for (uint vertexID = 0; vertexID < 3 * CLUSTER_TRIANGLES; ++vertexID)
        {
            if (vertexID >= clusterArgsAfterRasterizer[1] * 3)
            {
                continue;
            }
            const uint localTri = visibleTris[vertexID / 3];
            uint decodedSlot = 0;
            uint decodedTri = 0;
            decodeVisID(encodeVisID(input.clusterSlot, localTri), decodedSlot, decodedTri);
            RC_ASSERT(decodedSlot == input.clusterSlot);
            RC_ASSERT(decodedTri == localTri);
            RC_ASSERT(clusterArgsAfterRasterizer[0] == clusterArgsAfterCull[0]);
            RC_ASSERT(laneInCluster(input.triangleCount, decodedTri));
            vertexTriangles.insert(decodedTri);
        }
        RC_ASSERT(vertexTriangles == meshTriangles);
        RC_ASSERT(vertexTriangles.size() == visibleTris.size());
    };
    EXPECT_PROPERTY("both paths' visIDs decode to (slot, original meshlet triangle), the resolve reads header clusterArgs.x on both paths, and both paths rasterize the same triangle set", property);
}

TEST(meshCull_boundary_visid_field_widths_cover_both_passes)
{
    EXPECT_TRUE(MAX_CLUSTERS <= (1u << VISID_CLUSTER_BITS));
    EXPECT_TRUE(CLUSTER_TRIANGLES <= (1u << VISID_TRI_BITS));
    uint slot = 0;
    uint tri = 0;
    decodeVisID(encodeVisID(MAX_CLUSTERS - 1u, CLUSTER_TRIANGLES - 1u), slot, tri);
    EXPECT_EQ(slot, MAX_CLUSTERS - 1u);
    EXPECT_EQ(tri, CLUSTER_TRIANGLES - 1u);
}


TEST(meshCull_invariant_mesh_only_code_is_guarded_by_engine_use_ms)
{
    const std::string visBuffer = readText(VISBUFFER_SHADER);
    const std::string shaderSource = readText(SHADER_SOURCE);
    const std::string common = readText(COMMON_INCLUDE);
    if (visBuffer.empty() || shaderSource.empty() || common.empty())
    {
        MESH_CULL_FAIL("cannot read visBuffer.hlsl, common.hlsli or shader.cpp (run Tests.exe from Game)");
        return;
    }
    const std::vector<std::string_view> shaderMarkers = { "MESH_MS_", "SetMeshOutputCounts", "clusterTriangleVisible", "clusterTriangleCount", "getClusterTriangleClip", "clusterTriangleSurvives", "meshDebugStats", "tricull", "culling.hlsli", "triCullEnable", "visBuffer_ms", "SV_CullPrimitive", "rasterizer_ts", "DispatchMesh", "visMeshPayload", "gsTriMask", "payload" };
    for (const std::string& line : linesOutsideMeshGuard(visBuffer, shaderMarkers))
    {
        MESH_CULL_FAIL(std::format("visBuffer.hlsl mesh-only code outside #if ENGINE_USE_MS: {}", line));
    }
    const std::vector<std::string_view> sourceMarkers = { "L\"MESH_MS_" };
    for (const std::string& line : linesOutsideMeshGuard(shaderSource, sourceMarkers))
    {
        MESH_CULL_FAIL(std::format("shader.cpp emits a MESH_MS_ define outside #if ENGINE_USE_MS: {}", line));
    }
    EXPECT_TRUE(withoutWhitespace(shaderSource).find("std::format(L\"ENGINE_USE_MS={}\",ENGINE_USE_MS)") != std::string::npos);

    const std::vector<std::string_view> sharedDecode = { "loadMeshletTriangle(" };
    EXPECT_EQ(linesOutsideMeshGuard(visBuffer, sharedDecode).size(), static_cast<size_t>(2));
    const std::vector<std::string_view> meshletInclude = { "meshlet.hlsli" };
    EXPECT_EQ(linesOutsideMeshGuard(common, meshletInclude).size(), static_cast<size_t>(1));
    const std::vector<std::string_view> meshletDefines = { "L\"MESHLET_" };
    EXPECT_EQ(linesOutsideMeshGuard(shaderSource, meshletDefines).size(), static_cast<size_t>(3));
}

TEST(meshCull_invariant_shader_loader_accepts_the_task_stage_and_the_off_build_skips_both_mesh_stages)
{
    const std::string shaderSource = readNormalized(SHADER_SOURCE);
    if (shaderSource.empty())
    {
        return;
    }
    expectCount(shaderSource, SHADER_SOURCE, "if(shaderData.shaderType>shaders::SHADER_AS){", 1);
    expectCount(shaderSource, SHADER_SOURCE, "#if!ENGINE_USE_MSif(shaderData.shaderType==shaders::SHADER_MS||shaderData.shaderType==shaders::SHADER_AS){continue;}#endif", 1);
    expectCount(shaderSource, SHADER_SOURCE, "makeShaderDefine(L\"MESH_MS_TASK_THREADS\",MESH_MS_TASK_THREADS)", 1);
}

TEST(meshCull_invariant_every_mesh_define_the_shader_uses_is_emitted_by_shader_cpp)
{
    const std::string visBuffer = withoutComments(readText(VISBUFFER_SHADER));
    const std::string shaderSource = readText(SHADER_SOURCE);
    if (visBuffer.empty() || shaderSource.empty())
    {
        MESH_CULL_FAIL("cannot read visBuffer.hlsl or shader.cpp (run Tests.exe from Game)");
        return;
    }
    const std::string normalizedSource = withoutWhitespace(shaderSource);
    const std::set<std::string> used = identifiersWithPrefix(visBuffer, "MESH_MS_");
    EXPECT_TRUE(used.size() >= 4);
    EXPECT_TRUE(used.contains("MESH_MS_TASK_THREADS"));
    for (const std::string& name : used)
    {
        const std::string emitted = std::format("makeShaderDefine(L\"{}\",{})", name, name);
        if (normalizedSource.find(emitted) == std::string::npos)
        {
            MESH_CULL_FAIL(std::format("visBuffer.hlsl uses {} but shader.cpp never emits '{}'", name, emitted));
        }
    }
}
