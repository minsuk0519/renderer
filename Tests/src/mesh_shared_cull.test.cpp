#include "property_harness.hpp"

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
    const std::filesystem::path VISBUFFER_SHADER = "data/shader/source/visBuffer.hlsl";
    const std::filesystem::path PACKING_SHADER = "data/shader/source/include/packing.hlsli";
    const std::filesystem::path SHADER_SOURCE = "../Engine/src/render/shader.cpp";

    constexpr uint CLUSTER_TRIANGLES = THREADS_NUM_CLUSTERS;
    constexpr uint CLUSTER_INDEX_CAPACITY = 3 * THREADS_NUM_CLUSTERS;
    constexpr uint VISID_TRI_BITS = 6;
    constexpr uint VISID_CLUSTER_BITS = 18;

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

    uint meshTriangleCount(uint indexCount)
    {
        return (std::min)((std::min)(indexCount, CLUSTER_INDEX_CAPACITY) / 3, CLUSTER_TRIANGLES);
    }

    uint rasterizerValidTriangles(uint indexCount)
    {
        const uint indexSize = (std::min)(indexCount, CLUSTER_INDEX_CAPACITY);
        uint valid = 0;
        for (uint t = 0; t < CLUSTER_TRIANGLES; ++t)
        {
            if (t * 3 + 2 < indexSize)
            {
                ++valid;
            }
        }
        return valid;
    }

    uint rasterizerCandidateStat(uint indexCount)
    {
        return (std::min)(indexCount, CLUSTER_INDEX_CAPACITY) / 3;
    }

    uint rasterizerSurvivorStat(uint indexCount, uint64_t surviveMask)
    {
        const uint indexSize = (std::min)(indexCount, CLUSTER_INDEX_CAPACITY);
        uint survivors = 0;
        for (uint t = 0; t < CLUSTER_TRIANGLES; ++t)
        {
            const bool valid = t * 3 + 2 < indexSize;
            if (valid && ((surviveMask >> t) & 1u) != 0)
            {
                ++survivors;
            }
        }
        return survivors;
    }

    struct waveStatSum
    {
        uint candidates = 0;
        uint survivors = 0;
    };

    waveStatSum meshShaderWaveStats(uint indexCount, uint64_t surviveMask, uint waveSize)
    {
        const uint triCount = meshTriangleCount(indexCount);
        waveStatSum sum;
        for (uint waveBase = 0; waveBase < CLUSTER_TRIANGLES; waveBase += waveSize)
        {
            uint waveCandidates = 0;
            uint waveSurvivors = 0;
            for (uint lane = waveBase; lane < (std::min)(waveBase + waveSize, CLUSTER_TRIANGLES); ++lane)
            {
                const bool candidate = lane < triCount;
                const bool survives = candidate && ((surviveMask >> lane) & 1u) != 0;
                waveCandidates += candidate ? 1u : 0u;
                waveSurvivors += survives ? 1u : 0u;
            }
            if (waveCandidates != 0)
            {
                sum.candidates += waveCandidates;
                sum.survivors += waveSurvivors;
            }
        }
        return sum;
    }

    uint encodeVisID(uint clusterSlot, uint localTri)
    {
        return ((clusterSlot & 0x3FFFFu) << 6) | (localTri & 0x3Fu);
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
    if (culling.empty() || visBuffer.empty())
    {
        return;
    }
    expectCount(culling, CULLING_SHADER, "#include\"include\\tricull.hlsli\"", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "#include\"include\\tricull.hlsli\"", 1);
    expectCount(culling, CULLING_SHADER, "visible=clusterTriangleSurvives(clip[0],clip[1],clip[2],triCullEnable);", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "survives=clusterTriangleSurvives(clip[0],clip[1],clip[2],triCullEnable);", 1);
    expectCount(culling, CULLING_SHADER, "clusterTriangleSurvives(", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "clusterTriangleSurvives(", 1);
    expectCount(culling, CULLING_SHADER, "area2", 0);
    expectCount(visBuffer, VISBUFFER_SHADER, "area2", 0);
    expectCount(culling, CULLING_SHADER, "nearPlaneInvalid", 0);
    expectCount(culling, CULLING_SHADER, "setSideFlag(", 9);
}

TEST(meshCull_invariant_both_paths_build_clip_positions_with_the_same_expression)
{
    const std::string culling = readNormalized(CULLING_SHADER);
    const std::string visBuffer = readNormalized(VISBUFFER_SHADER);
    if (culling.empty() || visBuffer.empty())
    {
        return;
    }
    expectCount(culling, CULLING_SHADER, "float3worldPos=transformToWorld(scale,rotation,translate,pos);clip[i]=mul(proj.viewProj,float4(worldPos,1.0f));", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "float3worldPos=transformToWorld(view.scale,view.rotation,view.translate,position);clip[i]=mul(proj.viewProj,float4(worldPos,1.0f));verts[threadID*3+i].position=clip[i];", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "float3worldPos=transformToWorld(view.scale,view.rotation,view.translate,position);result.position=mul(proj.viewProj,float4(worldPos,1.0f));", 1);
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
    for (const std::filesystem::path& path : { TRICULL_SHADER, VISBUFFER_SHADER })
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

TEST(meshCull_invariant_index_clamp_text_is_shared_by_both_paths)
{
    const std::string culling = readNormalized(CULLING_SHADER);
    const std::string visBuffer = readNormalized(VISBUFFER_SHADER);
    if (culling.empty() || visBuffer.empty())
    {
        return;
    }
    expectCount(culling, CULLING_SHADER, "#defineCLUSTER_THREAD_NUM64", 1);
    expectCount(culling, CULLING_SHADER, "uintindexSize=min(rec.y,CLUSTER_THREAD_NUM*3);", 1);
    expectCount(culling, CULLING_SHADER, "valid=valid&&(t*3+2<indexSize);", 1);
    expectCount(culling, CULLING_SHADER, "debugStats.InterlockedAdd(CULL_STAT_TRI_CANDIDATE_SLOT*4,indexSize/3,prevTriCandidates);", 1);
    expectCount(culling, CULLING_SHADER, "debugStats.InterlockedAdd(CULL_STAT_TRI_SURVIVOR_SLOT*4,indexTotal,prevTriSurvivors);", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "if(slot<MAX_CLUSTERS){uint3rec=clusterArgs.Load3(slot*12);", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "cluster.triangleCount=min(min(rec.y,MESH_MS_MAX_VERTICES)/3,MESH_MS_MAX_PRIMITIVES);", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "uinttriCount=cluster.valid?cluster.triangleCount:0;", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "boolsurvives=false;", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "uintwaveCandidates=WaveActiveCountBits(threadID<triCount);uintwaveSurvivors=WaveActiveCountBits(survives);if(WaveIsFirstLane()&&waveCandidates!=0){", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "meshDebugStats.InterlockedAdd(CULL_STAT_TRI_CANDIDATE_SLOT*4,waveCandidates,prevCandidates);", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "meshDebugStats.InterlockedAdd(CULL_STAT_TRI_SURVIVOR_SLOT*4,waveSurvivors,prevSurvivors);", 1);

#if ENGINE_USE_MS
    EXPECT_EQ(MESH_MS_MAX_VERTICES, CLUSTER_INDEX_CAPACITY);
    EXPECT_EQ(MESH_MS_MAX_PRIMITIVES, CLUSTER_TRIANGLES);
    EXPECT_TRUE(MESH_MS_THREADS >= MESH_MS_MAX_PRIMITIVES);
#endif // ENGINE_USE_MS
}

TEST(meshCull_boundary_index_count_clamp_at_192)
{
    struct clampCase
    {
        uint indexCount;
        uint triangles;
    };
    const clampCase cases[] = {
        { 0u, 0u }, { 1u, 0u }, { 2u, 0u }, { 3u, 1u }, { 4u, 1u }, { 5u, 1u }, { 6u, 2u },
        { 189u, 63u }, { 190u, 63u }, { 191u, 63u }, { 192u, 64u }, { 193u, 64u }, { 195u, 64u },
        { 65535u, 64u }, { 0x7FFFFFFFu, 64u }, { (std::numeric_limits<uint>::max)(), 64u },
    };
    for (const clampCase& c : cases)
    {
        EXPECT_EQ(meshTriangleCount(c.indexCount), c.triangles);
        EXPECT_EQ(rasterizerValidTriangles(c.indexCount), c.triangles);
        EXPECT_EQ(rasterizerCandidateStat(c.indexCount), c.triangles);
    }
}

TEST(meshCull_p1_mesh_and_rasterizer_agree_on_triangle_count_for_any_index_count)
{
    const auto property = [] {
        const uint indexCount = *rc::gen::arbitrary<uint>();
        const uint mesh = meshTriangleCount(indexCount);
        RC_ASSERT(mesh <= CLUSTER_TRIANGLES);
        RC_ASSERT(mesh == rasterizerValidTriangles(indexCount));
        RC_ASSERT(mesh == rasterizerCandidateStat(indexCount));
        if (mesh > 0)
        {
            RC_ASSERT((mesh - 1) * 3 + 2 < (std::min)(indexCount, CLUSTER_INDEX_CAPACITY));
        }
    };
    EXPECT_PROPERTY("MS triangle count == rasterizer valid triangles == rasterizer candidate stat, and the last triangle's indices lie inside the clamped range", property);
}

TEST(meshCull_p2_triangle_count_is_monotone_in_index_count)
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

TEST(meshCull_p5_per_wave_stats_sum_to_rasterizer_stats_for_every_wave_size)
{
    const auto property = [] {
        const uint indexCount = *rc::gen::oneOf(rc::gen::inRange(0u, 260u), rc::gen::arbitrary<uint>());
        const uint64_t surviveMask = *rc::gen::arbitrary<uint64_t>();
        const uint expectedCandidates = rasterizerCandidateStat(indexCount);
        const uint expectedSurvivors = rasterizerSurvivorStat(indexCount, surviveMask);
        for (const uint waveSize : { 4u, 8u, 16u, 32u, 64u, 128u })
        {
            const waveStatSum sum = meshShaderWaveStats(indexCount, surviveMask, waveSize);
            RC_ASSERT(sum.candidates == expectedCandidates);
            RC_ASSERT(sum.survivors == expectedSurvivors);
        }
    };
    EXPECT_PROPERTY("summing per-wave MS counters gives the rasterizer's per-cluster stats for any wave size", property);
}

TEST(meshCull_invariant_mesh_shader_sets_output_counts_once_and_uniformly_before_any_write)
{
    const std::string visBuffer = readNormalized(VISBUFFER_SHADER);
    if (visBuffer.empty())
    {
        return;
    }
    expectCount(visBuffer, VISBUFFER_SHADER, "SetMeshOutputCounts(", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "SetMeshOutputCounts(triCount*3,triCount);", 1);
    const size_t body = bodyStartOf(visBuffer, "voidvisBuffer_ms(");
    const size_t setCounts = visBuffer.find("SetMeshOutputCounts(");
    if (body == std::string::npos || setCounts == std::string::npos || setCounts < body)
    {
        MESH_CULL_FAIL("visBuffer_ms body or its SetMeshOutputCounts call was not found");
        return;
    }
    const std::string prefix = visBuffer.substr(body, setCounts - body);
    EXPECT_TRUE(prefix.find("if(") == std::string::npos);
    EXPECT_TRUE(prefix.find("verts[") == std::string::npos);
    EXPECT_TRUE(prefix.find("tris[") == std::string::npos);
    EXPECT_TRUE(prefix.find("prims[") == std::string::npos);
    expectCount(visBuffer, VISBUFFER_SHADER, "[branch]if(threadID<triCount){", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "tris[threadID]=uint3(threadID*3,threadID*3+1,threadID*3+2);", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "prims[threadID].cull=!survives;", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "[outputtopology(\"triangle\")][numthreads(MESH_MS_THREADS,1,1)]", 1);
}

TEST(meshCull_invariant_mesh_visid_keeps_the_original_triangle_and_the_resolve_reads_it_back)
{
    const std::string visBuffer = readNormalized(VISBUFFER_SHADER);
    const std::string packing = readNormalized(PACKING_SHADER);
    if (visBuffer.empty() || packing.empty())
    {
        return;
    }
    expectCount(packing, PACKING_SHADER, "return((clusterSlot&0x3FFFF)<<6)|(localTri&0x3F);", 1);
    expectCount(packing, PACKING_SHADER, "clusterSlot=(v>>6)&0x3FFFF;localTri=v&0x3F;", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "prims[threadID].visID=encodeVisID(cluster.clusterSlot,threadID);", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "getVertexIndex(cluster.indexOffset+threadID*3+i,vertexIndex);", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "if(visResolveMeshPath!=0){triStart=clusterArgs.Load(clusterSlot*12)+localTri*3;}else{triStart=visibleTris.Load((clusterSlot*64+localTri)*4);}", 1);
    expectCount(visBuffer, VISBUFFER_SHADER, "uinttriStart=visibleTris.Load((clusterSlot*64+localTri)*4);", 1);
}

TEST(meshCull_p4_visid_round_trip_and_resolve_reads_the_indices_the_mesh_shader_emitted)
{
    const auto property = [] {
        const uint clusterSlot = *rc::gen::inRange(0u, MAX_CLUSTERS);
        const uint indexCount = *rc::gen::arbitrary<uint>();
        const uint indexOffset = *rc::gen::inRange(0u, 1u << 28);
        const uint triCount = meshTriangleCount(indexCount);
        RC_PRE(triCount > 0u);
        const uint threadID = *rc::gen::inRange(0u, triCount);
        uint decodedSlot = 0;
        uint decodedTri = 0;
        decodeVisID(encodeVisID(clusterSlot, threadID), decodedSlot, decodedTri);
        RC_ASSERT(decodedSlot == clusterSlot);
        RC_ASSERT(decodedTri == threadID);
        for (uint corner = 0; corner < 3; ++corner)
        {
            const uint emitted = indexOffset + threadID * 3 + corner;
            const uint resolved = indexOffset + decodedTri * 3 + corner;
            RC_ASSERT(emitted == resolved);
            RC_ASSERT(resolved - indexOffset < (std::min)(indexCount, CLUSTER_INDEX_CAPACITY));
        }
    };
    EXPECT_PROPERTY("the MS visID decodes to (slot, original triangle) and the mesh resolve reads exactly the indices the MS emitted, inside the clamped range", property);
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
    if (visBuffer.empty() || shaderSource.empty())
    {
        MESH_CULL_FAIL("cannot read visBuffer.hlsl or shader.cpp (run Tests.exe from Game)");
        return;
    }
    const std::vector<std::string_view> shaderMarkers = { "MESH_MS_", "SetMeshOutputCounts", "visResolveMeshPath", "clusterTriangleSurvives", "meshDebugStats", "tricull", "visBuffer_ms", "SV_CullPrimitive" };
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
    EXPECT_TRUE(used.size() >= 3);
    for (const std::string& name : used)
    {
        const std::string emitted = std::format("makeShaderDefine(L\"{}\",{})", name, name);
        if (normalizedSource.find(emitted) == std::string::npos)
        {
            MESH_CULL_FAIL(std::format("visBuffer.hlsl uses {} but shader.cpp never emits '{}'", name, emitted));
        }
    }
}
