#include "property_harness.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace
{
    void cornerFail(const char* file, int line, const std::string& message)
    {
        ::test::recordFailure(file, line, message);
    }

#define CORNER_FAIL(message) cornerFail(__FILE__, __LINE__, (message))

    const std::filesystem::path CULLING_SHADER_PATH = "data/shader/source/culling.hlsl";

    constexpr std::uint32_t BIT_X_LEFT = 1u << 0;
    constexpr std::uint32_t BIT_X_MIDDLE = 1u << 1;
    constexpr std::uint32_t BIT_X_RIGHT = 1u << 2;
    constexpr std::uint32_t BIT_Y_BELOW = 1u << 3;
    constexpr std::uint32_t BIT_Y_MIDDLE = 1u << 4;
    constexpr std::uint32_t BIT_Y_ABOVE = 1u << 5;
    constexpr std::uint32_t BIT_BEYOND_FAR = 1u << 6;
    constexpr std::uint32_t BIT_NOT_BEYOND_FAR = 1u << 7;

    struct clip4
    {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        float w = 1.0f;
    };

    clip4 operator+(const clip4& a, const clip4& b)
    {
        return { a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w };
    }

    clip4 operator-(const clip4& a, const clip4& b)
    {
        return { a.x - b.x, a.y - b.y, a.z - b.z, a.w - b.w };
    }

    clip4 scaled(const clip4& v, float s)
    {
        return { v.x * s, v.y * s, v.z * s, v.w * s };
    }

    struct clipBox
    {
        clip4 start;
        clip4 deltaX;
        clip4 deltaY;
        clip4 deltaZ;
    };

    void setSideFlagModel(const clip4& pos, std::uint32_t& flag)
    {
        const float zValue = pos.z / pos.w;
        const float clipX = pos.x / pos.w;
        const float clipY = pos.y / pos.w;
        flag |= (clipX < -1.0f) ? BIT_X_LEFT : ((clipX > 1.0f) ? BIT_X_RIGHT : BIT_X_MIDDLE);
        flag |= (clipY < -1.0f) ? BIT_Y_BELOW : ((clipY > 1.0f) ? BIT_Y_ABOVE : BIT_Y_MIDDLE);
        flag |= (zValue > 1.0f) ? BIT_BEYOND_FAR : BIT_NOT_BEYOND_FAR;
    }

    bool frustumRejectsModel(std::uint32_t sideFlag)
    {
        if ((sideFlag & BIT_NOT_BEYOND_FAR) == 0)
        {
            return true;
        }
        if ((sideFlag & BIT_X_MIDDLE) == 0)
        {
            return (sideFlag & BIT_X_LEFT) == 0 || (sideFlag & BIT_X_RIGHT) == 0;
        }
        if ((sideFlag & BIT_Y_MIDDLE) == 0)
        {
            return (sideFlag & BIT_Y_BELOW) == 0 || (sideFlag & BIT_Y_ABOVE) == 0;
        }
        return false;
    }

    enum class walkStep
    {
        PLUS_X,
        PLUS_Y,
        MINUS_X,
        PLUS_Z,
        MINUS_Y,
    };

    constexpr std::array<walkStep, 7> SHADER_WALK = {
        walkStep::PLUS_X, walkStep::PLUS_Y, walkStep::MINUS_X, walkStep::PLUS_Z,
        walkStep::PLUS_X, walkStep::MINUS_Y, walkStep::MINUS_X,
    };

    clip4 applyStep(const clip4& pos, walkStep step, const clipBox& box)
    {
        switch (step)
        {
        case walkStep::PLUS_X:
            return pos + box.deltaX;
        case walkStep::PLUS_Y:
            return pos + box.deltaY;
        case walkStep::MINUS_X:
            return pos - box.deltaX;
        case walkStep::PLUS_Z:
            return pos + box.deltaZ;
        case walkStep::MINUS_Y:
            return pos - box.deltaY;
        }
        return pos;
    }

    std::uint32_t walkSideFlag(const clipBox& box, size_t stepsTaken)
    {
        std::uint32_t sideFlag = 0;
        clip4 pos = box.start;
        setSideFlagModel(pos, sideFlag);
        for (size_t i = 0; i < stepsTaken && i < SHADER_WALK.size(); ++i)
        {
            pos = applyStep(pos, SHADER_WALK[i], box);
            setSideFlagModel(pos, sideFlag);
        }
        return sideFlag;
    }

    std::uint32_t shaderWalkSideFlag(const clipBox& box)
    {
        return walkSideFlag(box, SHADER_WALK.size());
    }

    using cornerIndex = std::tuple<int, int, int>;

    clip4 cornerAt(const clipBox& box, int a, int b, int c)
    {
        clip4 pos = box.start;
        if (a != 0)
        {
            pos = pos + box.deltaX;
        }
        if (b != 0)
        {
            pos = pos + box.deltaY;
        }
        if (c != 0)
        {
            pos = pos + box.deltaZ;
        }
        return pos;
    }

    std::vector<cornerIndex> allCornerIndices()
    {
        std::vector<cornerIndex> out;
        for (int a = 0; a < 2; ++a)
        {
            for (int b = 0; b < 2; ++b)
            {
                for (int c = 0; c < 2; ++c)
                {
                    out.emplace_back(a, b, c);
                }
            }
        }
        return out;
    }

    std::uint32_t bruteSideFlag(const clipBox& box, const std::vector<cornerIndex>& order)
    {
        std::uint32_t sideFlag = 0;
        for (const auto& [a, b, c] : order)
        {
            setSideFlagModel(cornerAt(box, a, b, c), sideFlag);
        }
        return sideFlag;
    }

    bool cornerInsideFrustum(const clip4& pos)
    {
        const float clipX = pos.x / pos.w;
        const float clipY = pos.y / pos.w;
        const float zValue = pos.z / pos.w;
        return clipX >= -1.0f && clipX <= 1.0f && clipY >= -1.0f && clipY <= 1.0f && zValue <= 1.0f;
    }

    bool anyCornerInside(const clipBox& box)
    {
        for (const auto& [a, b, c] : allCornerIndices())
        {
            if (cornerInsideFrustum(cornerAt(box, a, b, c)))
            {
                return true;
            }
        }
        return false;
    }

    bool everyCornerInFrontOfCamera(const clipBox& box)
    {
        for (const auto& [a, b, c] : allCornerIndices())
        {
            if (!(cornerAt(box, a, b, c).w > 0.0f))
            {
                return false;
            }
        }
        return true;
    }

    clip4 genLatticeVector(int range, float w)
    {
        const int x = *rc::gen::inRange(-range, range + 1);
        const int y = *rc::gen::inRange(-range, range + 1);
        const int z = *rc::gen::inRange(-range, range + 1);
        return { static_cast<float>(x), static_cast<float>(y), static_cast<float>(z), w };
    }

    clipBox genAffineLatticeBox()
    {
        const int wExponent = *rc::gen::inRange(0, 3);
        const float w = static_cast<float>(1 << wExponent);
        clipBox box;
        box.start = genLatticeVector(6 * (1 << wExponent), w);
        box.deltaX = genLatticeVector(8, 0.0f);
        box.deltaY = genLatticeVector(8, 0.0f);
        box.deltaZ = genLatticeVector(8, 0.0f);
        return box;
    }

    clipBox genProjectiveLatticeBox()
    {
        clipBox box;
        box.start = genLatticeVector(12, static_cast<float>(*rc::gen::inRange(1, 20)));
        box.deltaX = genLatticeVector(8, static_cast<float>(*rc::gen::inRange(-3, 4)));
        box.deltaY = genLatticeVector(8, static_cast<float>(*rc::gen::inRange(-3, 4)));
        box.deltaZ = genLatticeVector(8, static_cast<float>(*rc::gen::inRange(-3, 4)));
        return box;
    }

    clipBox genAnyLatticeBox()
    {
        const bool projective = *rc::gen::arbitrary<bool>();
        return projective ? genProjectiveLatticeBox() : genAffineLatticeBox();
    }

    struct boxWithInsideCorner
    {
        clipBox box;
        cornerIndex insideCorner;
    };

    boxWithInsideCorner genBoxAroundInsideCorner(bool projective)
    {
        const int wValue = projective ? *rc::gen::inRange(10, 31) : (1 << *rc::gen::inRange(0, 3));
        const int deltaWRange = projective ? 3 : 0;
        const clip4 insidePoint = {
            static_cast<float>(*rc::gen::inRange(-wValue, wValue + 1)),
            static_cast<float>(*rc::gen::inRange(-wValue, wValue + 1)),
            static_cast<float>(*rc::gen::inRange(-6 * wValue, wValue + 1)),
            static_cast<float>(wValue),
        };
        boxWithInsideCorner out;
        out.box.deltaX = genLatticeVector(8, static_cast<float>(*rc::gen::inRange(-deltaWRange, deltaWRange + 1)));
        out.box.deltaY = genLatticeVector(8, static_cast<float>(*rc::gen::inRange(-deltaWRange, deltaWRange + 1)));
        out.box.deltaZ = genLatticeVector(8, static_cast<float>(*rc::gen::inRange(-deltaWRange, deltaWRange + 1)));
        const int a = *rc::gen::inRange(0, 2);
        const int b = *rc::gen::inRange(0, 2);
        const int c = *rc::gen::inRange(0, 2);
        clip4 start = insidePoint;
        if (a != 0)
        {
            start = start - out.box.deltaX;
        }
        if (b != 0)
        {
            start = start - out.box.deltaY;
        }
        if (c != 0)
        {
            start = start - out.box.deltaZ;
        }
        out.box.start = start;
        out.insideCorner = cornerIndex(a, b, c);
        return out;
    }

    std::string describe(const clipBox& box)
    {
        const auto v = [](const clip4& c) { return std::format("({},{},{},{})", c.x, c.y, c.z, c.w); };
        return std::format("start={} dX={} dY={} dZ={}", v(box.start), v(box.deltaX), v(box.deltaY), v(box.deltaZ));
    }

    clipBox onlyLbForwardInsideBox()
    {
        clipBox box;
        box.start = { 3.0f, 0.0f, 0.5f, 1.0f };
        box.deltaX = { 2.0f, 0.0f, 0.0f, 0.0f };
        box.deltaY = { 2.0f, 0.5f, 0.0f, 0.0f };
        box.deltaZ = { -3.0f, 0.0f, 0.0f, 0.0f };
        return box;
    }

    std::string readShaderText(const std::filesystem::path& path)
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

    std::string stripWhitespace(const std::string& text)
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

    void expectShaderPinnedOnce(const std::string& normalized, std::string_view statement)
    {
        const size_t found = countOccurrences(normalized, statement);
        if (found != 1)
        {
            CORNER_FAIL(std::format("{} contains '{}' {} time(s), expected exactly once; update the side-flag model in cluster_frustum_corners.test.cpp",
                CULLING_SHADER_PATH.generic_string(), statement, found));
        }
    }
}

TEST(clusterFrustum_invariant_shader_corner_walk_and_side_flag_match_the_model)
{
    const std::string shader = stripWhitespace(readShaderText(CULLING_SHADER_PATH));
    if (shader.empty())
    {
        CORNER_FAIL(std::format("cannot read {} (run Tests.exe from Game)", CULLING_SHADER_PATH.generic_string()));
        return;
    }
    expectShaderPinnedOnce(shader,
        "voidsetSideFlag(float4pos,inoutuintflag){floatzValue=pos.z/pos.w;float2clipCoord=pos.xy/pos.w;"
        "flag|=(clipCoord.x<-1.0f)?(1<<0):((clipCoord.x>1.0f)?(1<<2):(1<<1));"
        "flag|=(clipCoord.y<-1.0f)?(1<<3):((clipCoord.y>1.0f)?(1<<5):(1<<4));"
        "flag|=(zValue>1.0f)?(1<<6):(1<<7);}");
    expectShaderPinnedOnce(shader,
        "float4startPos=mul(proj.viewProj,float4(LB,1.0f));");
    expectShaderPinnedOnce(shader,
        "float4deltaX=mul(proj.viewProj,float4(right,0.0f));"
        "float4deltaY=mul(proj.viewProj,float4(up,0.0f));"
        "float4deltaZ=mul(proj.viewProj,float4(forward,0.0f));");
    expectShaderPinnedOnce(shader,
        "uintsideFlag=0;"
        "setSideFlag(startPos,sideFlag);"
        "startPos+=deltaX;setSideFlag(startPos,sideFlag);"
        "startPos+=deltaY;setSideFlag(startPos,sideFlag);"
        "startPos-=deltaX;setSideFlag(startPos,sideFlag);"
        "startPos+=deltaZ;setSideFlag(startPos,sideFlag);"
        "startPos+=deltaX;setSideFlag(startPos,sideFlag);"
        "startPos-=deltaY;setSideFlag(startPos,sideFlag);"
        "startPos-=deltaX;setSideFlag(startPos,sideFlag);"
        "if(!(sideFlag&(1<<7)))vis=false;"
        "else{if(!(sideFlag&(1<<1))){if(!(sideFlag&(1<<0))||!(sideFlag&(1<<2)))vis=false;}"
        "elseif(!(sideFlag&(1<<4))){if(!(sideFlag&(1<<3))||!(sideFlag&(1<<5)))vis=false;}}");
    EXPECT_EQ(countOccurrences(shader, "setSideFlag("), static_cast<size_t>(9));
}

TEST(clusterFrustum_invariant_shader_walk_visits_each_of_the_eight_corners_exactly_once)
{
    std::array<int, 3> offset{};
    std::multiset<cornerIndex> visited;
    visited.emplace(offset[0], offset[1], offset[2]);
    for (const walkStep step : SHADER_WALK)
    {
        switch (step)
        {
        case walkStep::PLUS_X:
            ++offset[0];
            break;
        case walkStep::PLUS_Y:
            ++offset[1];
            break;
        case walkStep::MINUS_X:
            --offset[0];
            break;
        case walkStep::PLUS_Z:
            ++offset[2];
            break;
        case walkStep::MINUS_Y:
            --offset[1];
            break;
        }
        visited.emplace(offset[0], offset[1], offset[2]);
    }
    EXPECT_EQ(visited.size(), static_cast<size_t>(8));
    for (const cornerIndex& corner : allCornerIndices())
    {
        EXPECT_EQ(visited.count(corner), static_cast<size_t>(1));
    }
    EXPECT_TRUE(visited.count(cornerIndex(0, 0, 1)) == 1);
}

TEST(clusterFrustum_invariant_box_with_only_the_lb_forward_corner_inside_is_never_frustum_culled)
{
    const clipBox box = onlyLbForwardInsideBox();
    size_t insideCorners = 0;
    for (const auto& [a, b, c] : allCornerIndices())
    {
        if (cornerInsideFrustum(cornerAt(box, a, b, c)))
        {
            ++insideCorners;
            EXPECT_TRUE(a == 0 && b == 0 && c == 1);
        }
    }
    EXPECT_EQ(insideCorners, static_cast<size_t>(1));
    EXPECT_FALSE(frustumRejectsModel(shaderWalkSideFlag(box)));
    EXPECT_TRUE(frustumRejectsModel(walkSideFlag(box, SHADER_WALK.size() - 1)));
}

TEST(clusterFrustum_invariant_degenerate_point_box_matches_single_corner_flags)
{
    clipBox inside;
    inside.start = { 0.25f, -0.5f, 0.5f, 1.0f };
    inside.deltaX = { 0.0f, 0.0f, 0.0f, 0.0f };
    inside.deltaY = inside.deltaX;
    inside.deltaZ = inside.deltaX;
    EXPECT_EQ(shaderWalkSideFlag(inside), BIT_X_MIDDLE | BIT_Y_MIDDLE | BIT_NOT_BEYOND_FAR);
    EXPECT_FALSE(frustumRejectsModel(shaderWalkSideFlag(inside)));

    clipBox beyondFar = inside;
    beyondFar.start.z = 2.0f;
    EXPECT_TRUE(frustumRejectsModel(shaderWalkSideFlag(beyondFar)));

    clipBox onBoundary = inside;
    onBoundary.start = { 1.0f, -1.0f, 1.0f, 1.0f };
    EXPECT_FALSE(frustumRejectsModel(shaderWalkSideFlag(onBoundary)));
}

TEST(clusterFrustum_invariant_property_shader_walk_equals_brute_eight_corner_side_flags)
{
    const auto property = [] {
        const clipBox box = genAnyLatticeBox();
        const std::uint32_t walked = shaderWalkSideFlag(box);
        const std::uint32_t brute = bruteSideFlag(box, allCornerIndices());
        RC_ASSERT(walked == brute);
        RC_ASSERT(frustumRejectsModel(walked) == frustumRejectsModel(brute));
    };
    EXPECT_PROPERTY("shader corner walk side flags equal a brute 8-corner union", property);
}

TEST(clusterFrustum_invariant_property_box_with_any_corner_inside_is_never_frustum_culled)
{
    const auto property = [] {
        const bool projective = *rc::gen::arbitrary<bool>();
        const boxWithInsideCorner generated = genBoxAroundInsideCorner(projective);
        const auto& [a, b, c] = generated.insideCorner;
        RC_ASSERT(everyCornerInFrontOfCamera(generated.box));
        RC_ASSERT(cornerInsideFrustum(cornerAt(generated.box, a, b, c)));
        RC_ASSERT(!frustumRejectsModel(shaderWalkSideFlag(generated.box)));
    };
    EXPECT_PROPERTY("a box with a corner inside the frustum is never frustum culled", property);
}

TEST(clusterFrustum_fuzz_exhaustive_each_corner_alone_inside_is_never_frustum_culled)
{
    size_t checked = 0;
    for (const auto& [ia, ib, ic] : allCornerIndices())
    {
        for (const float sideSign : { -1.0f, 1.0f })
        {
            for (int axis = 0; axis < 2; ++axis)
            {
                const auto alongAxis = [&](float magnitude, float perpendicularX, float perpendicularZ) {
                    const float offAxis = magnitude * sideSign;
                    return clip4{ axis == 0 ? offAxis : perpendicularX, axis == 1 ? offAxis : 0.0f, perpendicularZ, 0.0f };
                };
                clipBox box;
                box.deltaX = alongAxis(3.0f, 0.0f, 0.0f);
                box.deltaY = alongAxis(7.0f, 0.25f, 0.0f);
                box.deltaZ = alongAxis(15.0f, 0.0f, 0.25f);
                if (axis == 0)
                {
                    box.deltaY.y = 0.25f;
                }
                const clip4 insidePoint = { 0.0f, 0.0f, 0.5f, 1.0f };
                clip4 start = insidePoint;
                if (ia != 0)
                {
                    start = start - box.deltaX;
                }
                if (ib != 0)
                {
                    start = start - box.deltaY;
                }
                if (ic != 0)
                {
                    start = start - box.deltaZ;
                }
                box.start = start;
                size_t insideCorners = 0;
                for (const auto& [a, b, c] : allCornerIndices())
                {
                    if (cornerInsideFrustum(cornerAt(box, a, b, c)))
                    {
                        ++insideCorners;
                    }
                }
                if (!cornerInsideFrustum(cornerAt(box, ia, ib, ic)) || insideCorners != 1)
                {
                    CORNER_FAIL(std::format("construction error, target corner ({},{},{}) is not the only inside corner: {}", ia, ib, ic, describe(box)));
                    continue;
                }
                ++checked;
                if (frustumRejectsModel(shaderWalkSideFlag(box)))
                {
                    CORNER_FAIL(std::format("corner ({},{},{}) inside but box frustum culled: {}", ia, ib, ic, describe(box)));
                }
            }
        }
    }
    EXPECT_EQ(checked, static_cast<size_t>(32));
}

TEST(clusterFrustum_commutativity_property_corner_visit_order_does_not_change_side_flag)
{
    const auto property = [] {
        const clipBox box = genAnyLatticeBox();
        std::vector<cornerIndex> order = allCornerIndices();
        const std::vector<size_t> keys = *rc::gen::container<std::vector<size_t>>(order.size(), rc::gen::arbitrary<size_t>());
        std::vector<size_t> permutation(order.size());
        for (size_t i = 0; i < permutation.size(); ++i)
        {
            permutation[i] = i;
        }
        std::stable_sort(permutation.begin(), permutation.end(), [&](size_t lhs, size_t rhs) { return keys[lhs] < keys[rhs]; });
        std::vector<cornerIndex> shuffled;
        shuffled.reserve(order.size());
        for (const size_t index : permutation)
        {
            shuffled.push_back(order[index]);
        }
        RC_ASSERT(bruteSideFlag(box, shuffled) == shaderWalkSideFlag(box));
    };
    EXPECT_PROPERTY("corner visit order does not change the side-flag union", property);
}

TEST(clusterFrustum_metamorphic_property_culling_a_grown_box_implies_every_inner_corner_is_outside)
{
    const auto property = [] {
        const boxWithInsideCorner generated = genBoxAroundInsideCorner(false);
        const clipBox& inner = generated.box;
        const int growX = *rc::gen::inRange(1, 4);
        const int growY = *rc::gen::inRange(1, 4);
        const int growZ = *rc::gen::inRange(1, 4);
        const int shiftX = *rc::gen::inRange(0, growX);
        const int shiftY = *rc::gen::inRange(0, growY);
        const int shiftZ = *rc::gen::inRange(0, growZ);
        clipBox outer;
        outer.deltaX = scaled(inner.deltaX, static_cast<float>(growX));
        outer.deltaY = scaled(inner.deltaY, static_cast<float>(growY));
        outer.deltaZ = scaled(inner.deltaZ, static_cast<float>(growZ));
        outer.start = inner.start - scaled(inner.deltaX, static_cast<float>(shiftX)) - scaled(inner.deltaY, static_cast<float>(shiftY)) - scaled(inner.deltaZ, static_cast<float>(shiftZ));
        RC_ASSERT(anyCornerInside(inner));
        RC_ASSERT(!frustumRejectsModel(shaderWalkSideFlag(outer)));
    };
    EXPECT_PROPERTY("a box containing a visible box is never frustum culled", property);
}
