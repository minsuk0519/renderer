#include "property_harness.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    const std::filesystem::path VISBUFFER_SHADER = "data/shader/source/visBuffer.hlsl";
    const std::filesystem::path MATH_INCLUDE = "data/shader/source/include/math.hlsli";

    constexpr float SCREEN_WIDTH = 1920.0f;
    constexpr float SCREEN_HEIGHT = 1080.0f;

    struct vec2f
    {
        float x = 0.0f;
        float y = 0.0f;
    };

    struct vec3f
    {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
    };

    struct vec4f
    {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        float w = 0.0f;
    };

    vec3f operator+(const vec3f& a, const vec3f& b)
    {
        return { a.x + b.x, a.y + b.y, a.z + b.z };
    }

    vec3f operator*(const float s, const vec3f& v)
    {
        return { s * v.x, s * v.y, s * v.z };
    }

    vec3f componentMul(const vec3f& a, const vec3f& b)
    {
        return { a.x * b.x, a.y * b.y, a.z * b.z };
    }

    vec3f componentDiv(const vec3f& a, const vec3f& b)
    {
        return { a.x / b.x, a.y / b.y, a.z / b.z };
    }

    float dot3(const vec3f& a, const vec3f& b)
    {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    }

    vec3f cross3(const vec3f& a, const vec3f& b)
    {
        return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    }

    float length3(const vec3f& v)
    {
        return std::sqrt(dot3(v, v));
    }

    vec3f normalize3(const vec3f& v)
    {
        return (1.0f / length3(v)) * v;
    }

    vec3f quatRotateModel(const vec4f& q, const vec3f& v)
    {
        const vec3f axis = { q.x, q.y, q.z };
        return (2.0f * dot3(axis, v)) * axis + (q.w * q.w - dot3(axis, axis)) * v + (2.0f * q.w) * cross3(axis, v);
    }

    vec3f resolveNormalModel(const vec3f& scale, const vec4f& rotation, const vec3f& localNormal)
    {
        return normalize3(quatRotateModel(rotation, componentDiv(localNormal, scale)));
    }

    vec3f legacyNormalModel(const vec3f& scale, const vec4f& rotation, const vec3f& localNormal)
    {
        return normalize3(quatRotateModel(rotation, componentMul(localNormal, scale)));
    }

    vec3f worldTangentModel(const vec3f& scale, const vec4f& rotation, const vec3f& localTangent)
    {
        return quatRotateModel(rotation, componentMul(localTangent, scale));
    }

    float cosineBetween(const vec3f& a, const vec3f& b)
    {
        return dot3(a, b) / (length3(a) * length3(b));
    }

    struct baryModel
    {
        vec3f perspBary;
        bool valid = false;
    };

    baryModel computeGbufferBaryModel(const std::array<vec4f, 3>& clipPos, const vec2f pixelCentre)
    {
        const vec2f ndc = { pixelCentre.x / SCREEN_WIDTH * 2.0f - 1.0f, 1.0f - pixelCentre.y / SCREEN_HEIGHT * 2.0f };
        const vec2f d0 = { clipPos[0].x - ndc.x * clipPos[0].w, clipPos[0].y - ndc.y * clipPos[0].w };
        const vec2f d1 = { clipPos[1].x - ndc.x * clipPos[1].w, clipPos[1].y - ndc.y * clipPos[1].w };
        const vec2f d2 = { clipPos[2].x - ndc.x * clipPos[2].w, clipPos[2].y - ndc.y * clipPos[2].w };
        const vec3f edges = { d1.x * d2.y - d2.x * d1.y, d2.x * d0.y - d0.x * d2.y, d0.x * d1.y - d1.x * d0.y };
        const float edgeSum = edges.x + edges.y + edges.z;
        baryModel bary;
        bary.valid = std::fabs(edgeSum) > 0.0f;
        bary.perspBary = bary.valid ? componentDiv(edges, { edgeSum, edgeSum, edgeSum }) : vec3f{ 1.0f, 0.0f, 0.0f };
        return bary;
    }

    float baryAt(const baryModel& bary, const size_t i)
    {
        return i == 0 ? bary.perspBary.x : (i == 1 ? bary.perspBary.y : bary.perspBary.z);
    }

    struct clipPointD
    {
        double x = 0.0;
        double y = 0.0;
        double w = 0.0;
    };

    struct visibleTriangleCase
    {
        std::array<vec4f, 3> clipPos;
        vec2f pixelCentre;
        std::array<double, 3> bary{};
        double tolerance = 0.0;
    };

    clipPointD toDouble(const vec4f& v)
    {
        return { static_cast<double>(v.x), static_cast<double>(v.y), static_cast<double>(v.w) };
    }

    double conditioning(const std::array<vec4f, 3>& clipPos, const vec2f pixelCentre, double& maxD)
    {
        const double ndcX = static_cast<double>(pixelCentre.x) / SCREEN_WIDTH * 2.0 - 1.0;
        const double ndcY = 1.0 - static_cast<double>(pixelCentre.y) / SCREEN_HEIGHT * 2.0;
        std::array<std::array<double, 2>, 3> d{};
        maxD = 0.0;
        for (size_t i = 0; i < 3; ++i)
        {
            const clipPointD c = toDouble(clipPos[i]);
            d[i] = { c.x - ndcX * c.w, c.y - ndcY * c.w };
            maxD = (std::max)(maxD, (std::max)(std::fabs(d[i][0]), std::fabs(d[i][1])));
        }
        const double e0 = d[1][0] * d[2][1] - d[2][0] * d[1][1];
        const double e1 = d[2][0] * d[0][1] - d[0][0] * d[2][1];
        const double e2 = d[0][0] * d[1][1] - d[1][0] * d[0][1];
        return e0 + e1 + e2;
    }

    float quarterSteps(const int lo, const int hi)
    {
        return static_cast<float>(*rc::gen::inRange(lo, hi + 1)) / 4.0f;
    }

    visibleTriangleCase genVisibleTriangle(const bool forceBehindCamera)
    {
        const std::array<int, 3> weights = { *rc::gen::inRange(1, 31), *rc::gen::inRange(1, 31), *rc::gen::inRange(1, 31) };
        const double weightSum = static_cast<double>(weights[0] + weights[1] + weights[2]);
        std::array<double, 3> b{};
        for (size_t i = 0; i < 3; ++i)
        {
            b[i] = static_cast<double>(weights[i]) / weightSum;
        }
        const double ndcX = static_cast<double>(*rc::gen::inRange(-1000, 1001)) / 1000.0;
        const double ndcY = static_cast<double>(*rc::gen::inRange(-1000, 1001)) / 1000.0;
        const double pointW = static_cast<double>(*rc::gen::inRange(1, 33)) / 8.0;
        const clipPointD target = { ndcX * pointW, ndcY * pointW, pointW };

        visibleTriangleCase out;
        out.clipPos[0] = { quarterSteps(-32, 32), quarterSteps(-32, 32), 0.5f, forceBehindCamera ? -quarterSteps(1, 16) : quarterSteps(-16, 16) };
        out.clipPos[1] = { quarterSteps(-32, 32), quarterSteps(-32, 32), 0.5f, quarterSteps(-16, 16) };
        const clipPointD c0 = toDouble(out.clipPos[0]);
        const clipPointD c1 = toDouble(out.clipPos[1]);
        out.clipPos[2] = { static_cast<float>((target.x - b[0] * c0.x - b[1] * c1.x) / b[2]), static_cast<float>((target.y - b[0] * c0.y - b[1] * c1.y) / b[2]), 0.5f,
                           static_cast<float>((target.w - b[0] * c0.w - b[1] * c1.w) / b[2]) };

        clipPointD point{};
        for (size_t i = 0; i < 3; ++i)
        {
            const clipPointD c = toDouble(out.clipPos[i]);
            point.x += b[i] * c.x;
            point.y += b[i] * c.y;
            point.w += b[i] * c.w;
        }
        RC_PRE(point.w > 0.05);
        const double projectedX = point.x / point.w;
        const double projectedY = point.y / point.w;
        RC_PRE(std::fabs(projectedX) <= 1.05 && std::fabs(projectedY) <= 1.05);
        out.pixelCentre = { static_cast<float>((projectedX + 1.0) * 0.5 * SCREEN_WIDTH), static_cast<float>((1.0 - projectedY) * 0.5 * SCREEN_HEIGHT) };
        out.bary = b;

        double maxD = 0.0;
        const double edgeSum = conditioning(out.clipPos, out.pixelCentre, maxD);
        RC_PRE(std::fabs(edgeSum) > 0.0);
        const double amplification = maxD * maxD / std::fabs(edgeSum);
        RC_PRE(amplification <= 1000.0);
        out.tolerance = 1e-4 + 4e-6 * amplification;
        return out;
    }

    vec4f genUnitQuaternion()
    {
        const vec4f raw = { static_cast<float>(*rc::gen::inRange(-8, 9)), static_cast<float>(*rc::gen::inRange(-8, 9)), static_cast<float>(*rc::gen::inRange(-8, 9)), static_cast<float>(*rc::gen::inRange(-8, 9)) };
        const float norm = std::sqrt(raw.x * raw.x + raw.y * raw.y + raw.z * raw.z + raw.w * raw.w);
        RC_PRE(norm >= 1.0f);
        return { raw.x / norm, raw.y / norm, raw.z / norm, raw.w / norm };
    }

    vec3f genScale()
    {
        return { static_cast<float>(*rc::gen::inRange(1, 33)) / 8.0f, static_cast<float>(*rc::gen::inRange(1, 33)) / 8.0f, static_cast<float>(*rc::gen::inRange(1, 33)) / 8.0f };
    }

    vec3f genLocalVector()
    {
        return { static_cast<float>(*rc::gen::inRange(-8, 9)), static_cast<float>(*rc::gen::inRange(-8, 9)), static_cast<float>(*rc::gen::inRange(-8, 9)) };
    }

    vec4f quaternionAroundZ(const float radians)
    {
        return { 0.0f, 0.0f, std::sin(radians * 0.5f), std::cos(radians * 0.5f) };
    }

    std::string readNormalized(const std::filesystem::path& path)
    {
        std::ifstream stream(path, std::ios::binary);
        std::string raw;
        char c = 0;
        while (stream.get(c))
        {
            raw.push_back(c);
        }
        std::string out;
        bool lineComment = false;
        for (size_t i = 0; i < raw.size(); ++i)
        {
            if (lineComment)
            {
                if (raw[i] == '\n')
                {
                    lineComment = false;
                }
                continue;
            }
            if (raw[i] == '/' && i + 1 < raw.size() && raw[i + 1] == '/')
            {
                lineComment = true;
                continue;
            }
            if (raw[i] == ' ' || raw[i] == '\t' || raw[i] == '\r' || raw[i] == '\n')
            {
                continue;
            }
            out.push_back(raw[i]);
        }
        return out;
    }

    std::string functionBody(const std::string& text, const std::string_view signature)
    {
        const size_t at = text.find(signature);
        if (at == std::string::npos)
        {
            return {};
        }
        const size_t open = text.find('{', at);
        if (open == std::string::npos)
        {
            return {};
        }
        int depth = 0;
        for (size_t i = open; i < text.size(); ++i)
        {
            if (text[i] == '{')
            {
                ++depth;
            }
            if (text[i] == '}')
            {
                --depth;
                if (depth == 0)
                {
                    return text.substr(open + 1, i - open - 1);
                }
            }
        }
        return {};
    }

    size_t countOccurrences(const std::string& text, const std::string_view needle)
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

    void expectPinned(const std::string& body, const std::string_view what, const std::string_view fragment, const size_t expected, const char* file, const int line)
    {
        const size_t found = countOccurrences(body, fragment);
        if (found != expected)
        {
            ::test::recordFailure(file, line, std::format("{}: expected '{}' {} time(s), found {}", what, fragment, expected, found));
        }
    }
}

TEST(visResolve_p1_world_normal_stays_perpendicular_to_transformed_tangents_under_non_uniform_scale)
{
    const auto property = [] {
        const vec4f rotation = genUnitQuaternion();
        const vec3f scale = genScale();
        const vec3f tangentA = genLocalVector();
        const vec3f tangentB = genLocalVector();
        const vec3f localNormal = cross3(tangentA, tangentB);
        RC_PRE(length3(localNormal) >= 1.0f);
        const vec3f worldA = worldTangentModel(scale, rotation, tangentA);
        const vec3f worldB = worldTangentModel(scale, rotation, tangentB);
        const vec3f worldNormal = resolveNormalModel(scale, rotation, localNormal);
        RC_ASSERT(std::fabs(length3(worldNormal) - 1.0f) <= 1e-5f);
        RC_ASSERT(std::fabs(cosineBetween(worldNormal, worldA)) <= 2e-4f);
        RC_ASSERT(std::fabs(cosineBetween(worldNormal, worldB)) <= 2e-4f);
        RC_ASSERT(dot3(worldNormal, cross3(worldA, worldB)) > 0.0f);
    };
    EXPECT_PROPERTY("normalize(quatRotate(rotation, localNormal / scale)) is a unit vector perpendicular to both world tangents and on the same side as their cross product", property);
}

TEST(visResolve_p2_metamorphic_uniformly_rescaling_the_instance_does_not_change_the_normal)
{
    const auto property = [] {
        const vec4f rotation = genUnitQuaternion();
        const vec3f scale = genScale();
        const vec3f localNormal = genLocalVector();
        RC_PRE(length3(localNormal) >= 1.0f);
        const float factor = static_cast<float>(*rc::gen::inRange(1, 17)) / 4.0f;
        const vec3f base = resolveNormalModel(scale, rotation, localNormal);
        const vec3f rescaled = resolveNormalModel(factor * scale, rotation, localNormal);
        RC_ASSERT(std::fabs(base.x - rescaled.x) <= 1e-5f);
        RC_ASSERT(std::fabs(base.y - rescaled.y) <= 1e-5f);
        RC_ASSERT(std::fabs(base.z - rescaled.z) <= 1e-5f);

        const float uniform = static_cast<float>(*rc::gen::inRange(1, 33)) / 8.0f;
        const vec3f uniformNormal = resolveNormalModel({ uniform, uniform, uniform }, rotation, localNormal);
        const vec3f rotatedOnly = normalize3(quatRotateModel(rotation, localNormal));
        RC_ASSERT(std::fabs(uniformNormal.x - rotatedOnly.x) <= 1e-5f);
        RC_ASSERT(std::fabs(uniformNormal.y - rotatedOnly.y) <= 1e-5f);
        RC_ASSERT(std::fabs(uniformNormal.z - rotatedOnly.z) <= 1e-5f);
    };
    EXPECT_PROPERTY("multiplying all three scales by the same positive factor leaves the resolved normal unchanged, and a uniform scale reduces to a pure rotation", property);
}

TEST(visResolve_p1_golden_slanted_normal_under_non_uniform_scale_separates_reciprocal_from_legacy_scaling)
{
    const vec3f scale = { 1.0f, 4.0f, 1.0f };
    const vec3f localNormal = { 1.0f, 1.0f, 0.0f };
    const vec3f localTangent = { 1.0f, -1.0f, 0.0f };
    for (const float angle : { 0.0f, 0.5235988f, 2.0f })
    {
        const vec4f rotation = quaternionAroundZ(angle);
        const vec3f worldTangent = worldTangentModel(scale, rotation, localTangent);
        const vec3f reciprocal = resolveNormalModel(scale, rotation, localNormal);
        const vec3f legacy = legacyNormalModel(scale, rotation, localNormal);
        EXPECT_TRUE(std::fabs(cosineBetween(reciprocal, worldTangent)) <= 1e-5f);
        EXPECT_TRUE(std::fabs(cosineBetween(legacy, worldTangent)) >= 0.5f);
    }

    const vec4f identity = { 0.0f, 0.0f, 0.0f, 1.0f };
    const vec3f expected = normalize3({ 1.0f, 0.25f, 0.0f });
    const vec3f reciprocal = resolveNormalModel(scale, identity, localNormal);
    EXPECT_TRUE(std::fabs(reciprocal.x - expected.x) <= 1e-6f);
    EXPECT_TRUE(std::fabs(reciprocal.y - expected.y) <= 1e-6f);
    EXPECT_TRUE(std::fabs(reciprocal.z) <= 1e-6f);

    const vec3f axisNormal = { 0.0f, 0.0f, 1.0f };
    const vec3f axisReciprocal = resolveNormalModel(scale, identity, axisNormal);
    const vec3f axisLegacy = legacyNormalModel(scale, identity, axisNormal);
    EXPECT_TRUE(std::fabs(axisReciprocal.z - 1.0f) <= 1e-6f);
    EXPECT_TRUE(std::fabs(axisLegacy.z - 1.0f) <= 1e-6f);
}

TEST(visResolve_textpin_fetch_gbuffer_triangle_scales_the_normal_by_the_reciprocal_before_rotating)
{
    const std::string visBuffer = readNormalized(VISBUFFER_SHADER);
    const std::string math = readNormalized(MATH_INCLUDE);
    if (visBuffer.empty() || math.empty())
    {
        ::test::recordFailure(__FILE__, __LINE__, "cannot read visBuffer.hlsl or math.hlsli (run Tests.exe from Game)");
        return;
    }
    const std::string fetchBody = functionBody(visBuffer, "voidfetchGbufferTriangle(");
    EXPECT_FALSE(fetchBody.empty());
    expectPinned(fetchBody, "fetchGbufferTriangle", "getNormal(mesh.vertexOffset+sourceVertex,localNorm);", 1, __FILE__, __LINE__);
    expectPinned(fetchBody, "fetchGbufferTriangle", "tri.worldNormal[c]=normalize(quatRotate(view.rotation,localNorm/view.scale));", 1, __FILE__, __LINE__);
    expectPinned(fetchBody, "fetchGbufferTriangle", "localNorm*view.scale", 0, __FILE__, __LINE__);
    expectPinned(fetchBody, "fetchGbufferTriangle", "tri.worldNormal[", 1, __FILE__, __LINE__);
    expectPinned(fetchBody, "fetchGbufferTriangle", "float3worldPos=transformToWorld(view.scale,view.rotation,view.translate,localPos);", 1, __FILE__, __LINE__);
    expectPinned(fetchBody, "fetchGbufferTriangle", "tri.clipPos[c]=mul(proj.viewProj,float4(worldPos,1.0f));", 1, __FILE__, __LINE__);
    const std::string quatBody = functionBody(math, "float3quatRotate(float4q,float3v)");
    expectPinned(quatBody, "quatRotate", "result=2.0f*dot(q.xyz,v)*q.xyz+(q.w*q.w-dot(q.xyz,q.xyz))*v+2.0f*q.w*cross(q.xyz,v);", 1, __FILE__, __LINE__);
}

TEST(visResolve_p4_round_trip_projecting_a_point_of_a_triangle_recovers_its_barycentrics_even_behind_the_camera)
{
    const auto property = [] {
        const bool behind = *rc::gen::arbitrary<bool>();
        const visibleTriangleCase sample = genVisibleTriangle(behind);
        const baryModel bary = computeGbufferBaryModel(sample.clipPos, sample.pixelCentre);
        RC_ASSERT(bary.valid);
        for (size_t i = 0; i < 3; ++i)
        {
            const double recovered = static_cast<double>(baryAt(bary, i));
            if (std::fabs(recovered - sample.bary[i]) > sample.tolerance)
            {
                RC_FAIL(std::format("weight {} recovered {} expected {} (tolerance {})", i, recovered, sample.bary[i], sample.tolerance));
            }
            RC_ASSERT(recovered > 0.0);
        }
    };
    EXPECT_PROPERTY("for a visible point of a triangle with any vertex W (negative, zero or positive), computeGbufferBary returns that point's perspective-correct barycentrics", property);
}

TEST(visResolve_p5_permuting_the_vertices_permutes_the_weights)
{
    const auto property = [] {
        const visibleTriangleCase sample = genVisibleTriangle(*rc::gen::arbitrary<bool>());
        const baryModel reference = computeGbufferBaryModel(sample.clipPos, sample.pixelCentre);
        std::array<size_t, 3> order = { 0, 1, 2 };
        do
        {
            const std::array<vec4f, 3> permuted = { sample.clipPos[order[0]], sample.clipPos[order[1]], sample.clipPos[order[2]] };
            const baryModel bary = computeGbufferBaryModel(permuted, sample.pixelCentre);
            RC_ASSERT(bary.valid == reference.valid);
            for (size_t i = 0; i < 3; ++i)
            {
                RC_ASSERT(std::fabs(static_cast<double>(baryAt(bary, i)) - static_cast<double>(baryAt(reference, order[i]))) <= sample.tolerance);
            }
        } while (std::next_permutation(order.begin(), order.end()));
    };
    EXPECT_PROPERTY("any of the six vertex orders yields the same weights, permuted the same way", property);
}

TEST(visResolve_p2_metamorphic_scaling_every_clip_vertex_by_a_power_of_two_even_negative_keeps_the_weights)
{
    const auto property = [] {
        const visibleTriangleCase sample = genVisibleTriangle(*rc::gen::arbitrary<bool>());
        const float factor = *rc::gen::element(-4.0f, -2.0f, -1.0f, -0.5f, 0.5f, 2.0f, 4.0f);
        std::array<vec4f, 3> scaled = sample.clipPos;
        for (vec4f& v : scaled)
        {
            v = { v.x * factor, v.y * factor, v.z * factor, v.w * factor };
        }
        const baryModel reference = computeGbufferBaryModel(sample.clipPos, sample.pixelCentre);
        const baryModel bary = computeGbufferBaryModel(scaled, sample.pixelCentre);
        RC_ASSERT(bary.valid == reference.valid);
        RC_ASSERT(bary.perspBary.x == reference.perspBary.x);
        RC_ASSERT(bary.perspBary.y == reference.perspBary.y);
        RC_ASSERT(bary.perspBary.z == reference.perspBary.z);
    };
    EXPECT_PROPERTY("homogeneous scaling of the whole triangle by any nonzero power of two, including a sign flip of every W, leaves the weights bit-identical", property);
}

TEST(visResolve_p6_crossing_triangles_with_one_or_two_negative_or_zero_w_resolve_their_visible_pixels)
{
    struct crossingCase
    {
        const char* name;
        std::array<vec4f, 3> clipPos;
        std::array<double, 3> bary;
    };
    const std::vector<crossingCase> cases = {
        { "one vertex behind the camera", { vec4f{ -1.0f, -1.0f, 0.5f, 1.0f }, vec4f{ 1.0f, -1.0f, 0.5f, 1.0f }, vec4f{ 0.0f, 2.0f, 0.5f, -1.0f } }, { 0.45, 0.45, 0.1 } },
        { "two vertices behind the camera", { vec4f{ 0.5f, 0.25f, 0.5f, 3.0f }, vec4f{ 2.0f, -1.0f, 0.5f, -1.0f }, vec4f{ -3.0f, 1.0f, 0.5f, -1.0f } }, { 0.6, 0.2, 0.2 } },
        { "one vertex exactly on the camera plane", { vec4f{ -1.0f, -1.0f, 0.5f, 1.0f }, vec4f{ 1.0f, -1.0f, 0.5f, 1.0f }, vec4f{ 1.0f, 1.0f, 0.5f, 0.0f } }, { 0.3, 0.3, 0.4 } },
        { "one vertex a hair in front of the camera plane", { vec4f{ -1.0f, -1.0f, 0.5f, 1.0f }, vec4f{ 1.0f, -1.0f, 0.5f, 1.0f }, vec4f{ 0.5f, 1.0f, 0.5f, 1e-7f } }, { 0.25, 0.25, 0.5 } },
        { "one vertex a hair behind the camera plane", { vec4f{ -1.0f, -1.0f, 0.5f, 1.0f }, vec4f{ 1.0f, -1.0f, 0.5f, 1.0f }, vec4f{ 0.5f, 1.0f, 0.5f, -1e-7f } }, { 0.25, 0.25, 0.5 } },
    };
    for (const crossingCase& c : cases)
    {
        double x = 0.0;
        double y = 0.0;
        double w = 0.0;
        for (size_t i = 0; i < 3; ++i)
        {
            x += c.bary[i] * c.clipPos[i].x;
            y += c.bary[i] * c.clipPos[i].y;
            w += c.bary[i] * c.clipPos[i].w;
        }
        EXPECT_TRUE(w > 0.0);
        const vec2f pixel = { static_cast<float>((x / w + 1.0) * 0.5 * SCREEN_WIDTH), static_cast<float>((1.0 - y / w) * 0.5 * SCREEN_HEIGHT) };
        const baryModel bary = computeGbufferBaryModel(c.clipPos, pixel);
        if (!bary.valid)
        {
            ::test::recordFailure(__FILE__, __LINE__, std::format("{}: resolve rejected a visible pixel", c.name));
            continue;
        }
        for (size_t i = 0; i < 3; ++i)
        {
            const double recovered = static_cast<double>(baryAt(bary, i));
            if (std::fabs(recovered - c.bary[i]) > 1e-4)
            {
                ::test::recordFailure(__FILE__, __LINE__, std::format("{}: weight {} recovered {} expected {}", c.name, i, recovered, c.bary[i]));
            }
        }
    }
}

TEST(visResolve_p6_zero_area_coincident_and_nan_triangles_are_rejected_with_the_fallback_weights)
{
    const vec2f centre = { SCREEN_WIDTH * 0.5f, SCREEN_HEIGHT * 0.5f };
    const std::array<vec4f, 3> collinear = { vec4f{ 0.0f, 0.0f, 0.5f, 1.0f }, vec4f{ 2.0f, 2.0f, 0.5f, 1.0f }, vec4f{ 1.0f, 1.0f, 0.5f, 1.0f } };
    const std::array<vec4f, 3> coincident = { vec4f{ 0.25f, 0.5f, 0.5f, 2.0f }, vec4f{ 0.25f, 0.5f, 0.5f, 2.0f }, vec4f{ 0.25f, 0.5f, 0.5f, 2.0f } };
    const std::array<vec4f, 3> allZero = {};
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const std::array<vec4f, 3> nanVertex = { vec4f{ -1.0f, -1.0f, 0.5f, 1.0f }, vec4f{ 1.0f, -1.0f, 0.5f, 1.0f }, vec4f{ nan, 1.0f, 0.5f, 1.0f } };
    const std::array<vec4f, 3> nanW = { vec4f{ -1.0f, -1.0f, 0.5f, 1.0f }, vec4f{ 1.0f, -1.0f, 0.5f, nan }, vec4f{ 0.0f, 1.0f, 0.5f, 1.0f } };
    for (const std::array<vec4f, 3>* degenerate : { &collinear, &coincident, &allZero, &nanVertex, &nanW })
    {
        for (const vec2f pixel : { centre, vec2f{ 0.5f, 0.5f }, vec2f{ SCREEN_WIDTH - 0.5f, SCREEN_HEIGHT - 0.5f } })
        {
            const baryModel bary = computeGbufferBaryModel(*degenerate, pixel);
            if (degenerate == &collinear && (pixel.x != centre.x || pixel.y != centre.y))
            {
                EXPECT_FALSE(std::isnan(bary.perspBary.x) || std::isnan(bary.perspBary.y) || std::isnan(bary.perspBary.z));
                continue;
            }
            EXPECT_FALSE(bary.valid);
            EXPECT_TRUE(bary.perspBary.x == 1.0f && bary.perspBary.y == 0.0f && bary.perspBary.z == 0.0f);
        }
    }
}

TEST(visResolve_p6_fuzz_bounded_finite_clip_positions_never_produce_nan_weights)
{
    const auto property = [] {
        std::array<vec4f, 3> clipPos{};
        for (vec4f& v : clipPos)
        {
            const float denom = static_cast<float>(*rc::gen::inRange(1, 1001));
            v = { static_cast<float>(*rc::gen::inRange(-1000000, 1000001)) / denom, static_cast<float>(*rc::gen::inRange(-1000000, 1000001)) / denom, 0.5f,
                  static_cast<float>(*rc::gen::inRange(-1000000, 1000001)) / denom };
        }
        const vec2f pixel = { static_cast<float>(*rc::gen::inRange(0, 1920)) + 0.5f, static_cast<float>(*rc::gen::inRange(0, 1080)) + 0.5f };
        const baryModel bary = computeGbufferBaryModel(clipPos, pixel);
        RC_ASSERT(!std::isnan(bary.perspBary.x) && !std::isnan(bary.perspBary.y) && !std::isnan(bary.perspBary.z));
        if (!bary.valid)
        {
            RC_ASSERT(bary.perspBary.x == 1.0f && bary.perspBary.y == 0.0f && bary.perspBary.z == 0.0f);
        }
    };
    EXPECT_PROPERTY("bounded finite clip positions give non-NaN weights, and a rejected triangle always gets (1, 0, 0)", property);
}

TEST(visResolve_textpin_compute_gbuffer_bary_uses_homogeneous_edge_functions_without_a_perspective_divide)
{
    const std::string visBuffer = readNormalized(VISBUFFER_SHADER);
    if (visBuffer.empty())
    {
        ::test::recordFailure(__FILE__, __LINE__, "cannot read visBuffer.hlsl (run Tests.exe from Game)");
        return;
    }
    const std::string baryBody = functionBody(visBuffer, "voidcomputeGbufferBary(gbufferTriangletri,float2pixelCentre,outgbufferBarybary)");
    EXPECT_FALSE(baryBody.empty());
    const std::vector<std::string_view> pins = {
        "float2ndc=float2(pixelCentre.x/(float)screenWidth*2.0f-1.0f,1.0f-pixelCentre.y/(float)screenHeight*2.0f);",
        "float2d0=tri.clipPos[0].xy-ndc*tri.clipPos[0].w;",
        "float2d1=tri.clipPos[1].xy-ndc*tri.clipPos[1].w;",
        "float2d2=tri.clipPos[2].xy-ndc*tri.clipPos[2].w;",
        "float3edges=float3(d1.x*d2.y-d2.x*d1.y,d2.x*d0.y-d0.x*d2.y,d0.x*d1.y-d1.x*d0.y);",
        "floatedgeSum=edges.x+edges.y+edges.z;",
        "bary.valid=abs(edgeSum)>0.0f;",
        "bary.perspBary=bary.valid?edges/edgeSum:float3(1.0f,0.0f,0.0f);",
    };
    for (const std::string_view pin : pins)
    {
        expectPinned(baryBody, "computeGbufferBary", pin, 1, __FILE__, __LINE__);
    }
    expectPinned(baryBody, "computeGbufferBary", "/tri.clipPos", 0, __FILE__, __LINE__);
    expectPinned(baryBody, "computeGbufferBary", ".w)", 0, __FILE__, __LINE__);
    expectPinned(baryBody, "computeGbufferBary", "rcp(", 0, __FILE__, __LINE__);
    expectPinned(visBuffer, "visBuffer_gbuffer_cs", "computeGbufferBary(tri,float2(pixel)+0.5f,bary);if(!bary.valid){continue;}", 1, __FILE__, __LINE__);
    expectPinned(visBuffer, "visBuffer_gbuffer_cs", "float3worldPos=bary.perspBary.x*tri.worldPos[0]+bary.perspBary.y*tri.worldPos[1]+bary.perspBary.z*tri.worldPos[2];", 1, __FILE__, __LINE__);
    expectPinned(visBuffer, "visBuffer_gbuffer_cs", "float3worldNormal=bary.perspBary.x*tri.worldNormal[0]+bary.perspBary.y*tri.worldNormal[1]+bary.perspBary.z*tri.worldNormal[2];", 1, __FILE__, __LINE__);
}
