#include "property_harness.hpp"
#include "sgh_test_support.hpp"

#include <sgh_bake.hpp>
#include <world/spatial_hierarchy.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#define SGH_INSIGHT_FAIL(message) ::test::recordFailure(__FILE__, __LINE__, (message))

namespace
{
    using namespace sghtest;

    std::atomic<int> g_insightAssertCount{ 0 };
    std::mutex g_insightAssertMutex;
    std::string g_insightFirstAssert;
    int g_insightRecorderDepth = 0;

    void insightAssertHandler(const char* expr, const char* file, int line)
    {
        if (g_insightAssertCount.fetch_add(1) == 0)
        {
            const std::lock_guard<std::mutex> lock(g_insightAssertMutex);
            g_insightFirstAssert = std::string(expr) + " (" + file + ":" + std::to_string(line) + ")";
        }
    }

    class insightAssertRecorder
    {
    public:
        insightAssertRecorder()
        {
            if (g_insightRecorderDepth == 0)
            {
                g_insightAssertCount.store(0);
                {
                    const std::lock_guard<std::mutex> lock(g_insightAssertMutex);
                    g_insightFirstAssert.clear();
                }
                sgh::setAssertHandler(&insightAssertHandler);
            }
            ++g_insightRecorderDepth;
            baseline = g_insightAssertCount.load();
        }

        ~insightAssertRecorder()
        {
            --g_insightRecorderDepth;
            if (g_insightRecorderDepth == 0)
            {
                sgh::setAssertHandler(nullptr);
            }
        }

        insightAssertRecorder(const insightAssertRecorder&) = delete;
        insightAssertRecorder& operator=(const insightAssertRecorder&) = delete;

        int count() const
        {
            return g_insightAssertCount.load() - baseline;
        }

        std::string first() const
        {
            const std::lock_guard<std::mutex> lock(g_insightAssertMutex);
            return g_insightFirstAssert;
        }

    private:
        int baseline = 0;
    };

    struct insightScene
    {
        const char* name;
        std::vector<sgh::InstanceIn> instances;
        bool mustMergeInSweep;
    };

    std::vector<insightScene> insightScenes()
    {
        std::vector<insightScene> scenes;
        scenes.push_back({ "uniform", uniformScene(600, 600, 4, 4, 0x1a51ull), false });
        scenes.push_back({ "clustered", clusteredScene(600, 8, 2000, 60, 32, 0x1a52ull), false });
        scenes.push_back({ "grid", gridScene(8, 16, 9), false });
        scenes.push_back({ "stack", stackField(16, 20, 100, 10), true });
        scenes.push_back({ "paired-grid", pairedGridScene(), true });
        scenes.push_back({ "skewed-chain", skewedChainScene(), false });
        return scenes;
    }

    struct insightBuild
    {
        bool ok = false;
        std::string failure;
        sgh::BuildResult build;
        sgh::File file;
    };

    sgh::BuildParams insightParams(uint32_t threads, bool crossCheck, sgh::FoldMethod method, uint32_t bvhWidth, uint32_t nodeWindow)
    {
        sgh::BuildParams params = exactParams(threads, crossCheck);
        params.foldMethod = method;
        params.bvhWidth = bvhWidth;
        params.nodeWindow = nodeWindow;
        return params;
    }

    sgh::BuildParams defaultInsightParams(uint32_t threads)
    {
        return insightParams(threads, false, sgh::FoldMethod::LargestArea, sgh::NODE_WIDTH, 16);
    }

    insightBuild buildChecked(const std::vector<sgh::InstanceIn>& scene, const sgh::BuildParams& params)
    {
        insightBuild out;
        const insightAssertRecorder recorder;
        out.build = sgh::build(scene, 0, params);
        if (out.build.ok && recorder.count() != 0)
        {
            out.failure = std::format("build returned ok although {} SGH_VERIFY failure(s) fired, first: {}", recorder.count(), recorder.first());
            return out;
        }
        if (!out.build.ok)
        {
            out.failure = "build failed: " + out.build.error;
            if (recorder.count() != 0)
            {
                out.failure += std::format(" ({} SGH_VERIFY failure(s), first: {})", recorder.count(), recorder.first());
            }
            return out;
        }
        if (out.build.bytes.empty() || !out.build.error.empty())
        {
            out.failure = std::format("ok build has {} bytes and error '{}'", out.build.bytes.size(), out.build.error);
            return out;
        }
        sgh::ReadResult rd = sgh::readFile(out.build.bytes);
        if (!rd.ok)
        {
            out.failure = "readFile failed: " + rd.error;
            return out;
        }
        if (recorder.count() != 0)
        {
            out.failure = std::format("{} SGH_VERIFY failure(s) during readFile, first: {}", recorder.count(), recorder.first());
            return out;
        }
        out.file = std::move(rd.file);
        out.ok = true;
        return out;
    }

    uint64_t roundPoolTotal(const sgh::RoundStats& rs)
    {
        return static_cast<uint64_t>(rs.mergedPool) + rs.unmergedPool;
    }

    std::string sweepDisjointViolation(const sgh::BuildStats& stats, uint64_t& totalMerges)
    {
        for (size_t L = 0; L < stats.levels.size(); ++L)
        {
            const std::vector<sgh::RoundStats>& rounds = stats.levels[L].roundStats;
            for (size_t r = 0; r < rounds.size(); ++r)
            {
                const sgh::RoundStats& rs = rounds[r];
                const uint64_t total = roundPoolTotal(rs);
                const uint64_t removed = static_cast<uint64_t>(rs.merges) + rs.finalized;
                totalMerges += rs.merges;
                if (2ull * rs.merges > total)
                {
                    return std::format("level {} round {}: {} merges in a pool of {} items, so some item is in two pairs", L, r, rs.merges, total);
                }
                if (rs.finalized > rs.merges)
                {
                    return std::format("level {} round {}: {} finalized groups from only {} merges", L, r, rs.finalized, rs.merges);
                }
                if (removed > total)
                {
                    return std::format("level {} round {}: merges {} + finalized {} exceed the pool of {}", L, r, rs.merges, rs.finalized, total);
                }
                if (r + 1 < rounds.size())
                {
                    if (rs.merges == 0)
                    {
                        return std::format("level {} round {}: zero-merge round is not the last round", L, r);
                    }
                    const uint64_t next = roundPoolTotal(rounds[r + 1]);
                    if (total - removed != next)
                    {
                        return std::format("level {} round {}: pool {} - merges {} - finalized {} != next pool {}", L, r, total, rs.merges, rs.finalized, next);
                    }
                }
            }
        }
        return {};
    }

    uint32_t nodePoolItems(const sgh::File& f)
    {
        if (f.groupSlotBegin.empty())
        {
            return 0;
        }
        return f.groupCount + (f.instanceCount - f.groupSlotBegin.back());
    }

    uint32_t insightCeilLog2(uint32_t x)
    {
        uint32_t r = 0;
        while (r < 32 && (uint64_t{ 1 } << r) < x)
        {
            ++r;
        }
        return r;
    }

    std::string nodeRoundViolation(const insightBuild& b)
    {
        const uint32_t items = nodePoolItems(b.file);
        const uint32_t rounds = b.build.stats.nodeRounds;
        if (items <= 1)
        {
            if (rounds != 0 || b.file.nodeCount != 0)
            {
                return std::format("node pool of {} items ran {} rounds and made {} nodes", items, rounds, b.file.nodeCount);
            }
            return {};
        }
        if (b.file.nodeCount == 0)
        {
            return std::format("node pool of {} items made no node", items);
        }
        if (rounds > items - 1)
        {
            return std::format("{} node rounds for a pool of {} items, so some round merged no pair", rounds, items);
        }
        if (rounds < insightCeilLog2(items))
        {
            return std::format("{} node rounds for a pool of {} items is below ceil(log2) = {}, so some round merged overlapping pairs", rounds, items, insightCeilLog2(items));
        }
        return {};
    }

    std::string preorderViolation(const sgh::File& f)
    {
        if (f.instanceCount == 0)
        {
            return f.rootRef == sgh::CHILD_EMPTY ? std::string{} : std::format("empty file root ref {:08x}", f.rootRef);
        }
        if (f.groupSlotBegin.empty())
        {
            return "group slot table is empty";
        }
        uint32_t nextNode = 0;
        uint32_t nextGroup = 0;
        uint32_t nextSlot = f.groupSlotBegin.back();
        const uint64_t stepLimit = static_cast<uint64_t>(f.nodeCount) + f.groupCount + f.instanceCount + 1;
        uint64_t steps = 0;
        std::vector<uint32_t> stack;
        stack.push_back(f.rootRef);
        while (!stack.empty())
        {
            steps += 1;
            if (steps > stepLimit)
            {
                return "depth-first walk visits more refs than the file holds";
            }
            const uint32_t ref = stack.back();
            stack.pop_back();
            if ((ref & sgh::CHILD_LEAF_BIT) != 0)
            {
                const uint32_t g = ref & ~sgh::CHILD_LEAF_BIT;
                if (g != nextGroup)
                {
                    return std::format("group {} reached at depth-first group position {}", g, nextGroup);
                }
                nextGroup += 1;
            }
            else if ((ref & sgh::CHILD_INST_BIT) != 0)
            {
                const uint32_t slot = ref & ~sgh::CHILD_INST_BIT;
                if (slot != nextSlot)
                {
                    return std::format("instance slot {} reached at depth-first slot position {}", slot, nextSlot);
                }
                nextSlot += 1;
            }
            else
            {
                if (ref != nextNode)
                {
                    return std::format("node {} reached at depth-first preorder position {}", ref, nextNode);
                }
                if (ref >= f.nodes.size())
                {
                    return std::format("node ref {} is out of range", ref);
                }
                nextNode += 1;
                const sgh::Node& node = f.nodes[ref];
                for (uint32_t k = sgh::NODE_WIDTH; k > 0; --k)
                {
                    if (node.childRef[k - 1] != sgh::CHILD_EMPTY)
                    {
                        stack.push_back(node.childRef[k - 1]);
                    }
                }
            }
        }
        if (nextNode != f.nodeCount || nextGroup != f.groupCount || nextSlot != f.instanceCount)
        {
            return std::format("walk reached {} of {} nodes, {} of {} groups, slots up to {} of {}", nextNode, f.nodeCount, nextGroup, f.groupCount, nextSlot, f.instanceCount);
        }
        return {};
    }

    sgh::FloatBox insightEmptyBox()
    {
        constexpr float INF = std::numeric_limits<float>::infinity();
        return sgh::FloatBox{ { INF, INF, INF }, { -INF, -INF, -INF } };
    }

    sgh::FloatBox insightLaneBox(const sgh::Node& node, uint32_t lane)
    {
        return sgh::FloatBox{
            { node.minX[lane], node.minY[lane], node.minZ[lane] },
            { node.maxX[lane], node.maxY[lane], node.maxZ[lane] }
        };
    }

    sgh::FloatBox insightUnion(const sgh::FloatBox& a, const sgh::FloatBox& b)
    {
        sgh::FloatBox r;
        for (int i = 0; i < 3; ++i)
        {
            r.mn[i] = (std::min)(a.mn[i], b.mn[i]);
            r.mx[i] = (std::max)(a.mx[i], b.mx[i]);
        }
        return r;
    }

    bool sameFloatBox(const sgh::FloatBox& a, const sgh::FloatBox& b)
    {
        for (int i = 0; i < 3; ++i)
        {
            if (!(a.mn[i] == b.mn[i]) || !(a.mx[i] == b.mx[i]))
            {
                return false;
            }
        }
        return true;
    }

    std::string formatBox(const sgh::FloatBox& b)
    {
        return std::format("[{:.9g} {:.9g} {:.9g}]-[{:.9g} {:.9g} {:.9g}]", b.mn[0], b.mn[1], b.mn[2], b.mx[0], b.mx[1], b.mx[2]);
    }

    std::string unionViolation(const sgh::File& f)
    {
        for (uint32_t n = 0; n < f.nodes.size(); ++n)
        {
            const sgh::Node& node = f.nodes[n];
            for (uint32_t k = 0; k < sgh::NODE_WIDTH; ++k)
            {
                const uint32_t ref = node.childRef[k];
                if (ref == sgh::CHILD_EMPTY)
                {
                    continue;
                }
                sgh::FloatBox expected = insightEmptyBox();
                sgh::FloatBox expectedReversed = insightEmptyBox();
                if ((ref & sgh::CHILD_LEAF_BIT) != 0)
                {
                    const uint32_t g = ref & ~sgh::CHILD_LEAF_BIT;
                    if (g >= f.groupCount || static_cast<size_t>(g) + 1 >= f.groupSlotBegin.size())
                    {
                        return std::format("node {} lane {} group {} is out of range", n, k, g);
                    }
                    const uint32_t begin = f.groupSlotBegin[g];
                    const uint32_t end = f.groupSlotBegin[static_cast<size_t>(g) + 1];
                    if (begin >= end || end > f.instanceBoxes.size())
                    {
                        return std::format("node {} lane {} group {} has slot range [{}, {})", n, k, g, begin, end);
                    }
                    for (uint32_t s = begin; s < end; ++s)
                    {
                        expected = insightUnion(expected, f.instanceBoxes[s]);
                        expectedReversed = insightUnion(expectedReversed, f.instanceBoxes[end - 1 - (s - begin)]);
                    }
                }
                else if ((ref & sgh::CHILD_INST_BIT) != 0)
                {
                    const uint32_t slot = ref & ~sgh::CHILD_INST_BIT;
                    if (slot >= f.instanceBoxes.size())
                    {
                        return std::format("node {} lane {} slot {} is out of range", n, k, slot);
                    }
                    expected = f.instanceBoxes[slot];
                    expectedReversed = expected;
                }
                else
                {
                    if (ref >= f.nodes.size())
                    {
                        return std::format("node {} lane {} child node {} is out of range", n, k, ref);
                    }
                    const sgh::Node& child = f.nodes[ref];
                    for (uint32_t j = 0; j < sgh::NODE_WIDTH; ++j)
                    {
                        if (child.childRef[j] != sgh::CHILD_EMPTY)
                        {
                            expected = insightUnion(expected, insightLaneBox(child, j));
                        }
                        const uint32_t rj = sgh::NODE_WIDTH - 1 - j;
                        if (child.childRef[rj] != sgh::CHILD_EMPTY)
                        {
                            expectedReversed = insightUnion(expectedReversed, insightLaneBox(child, rj));
                        }
                    }
                }
                const sgh::FloatBox lane = insightLaneBox(node, k);
                if (!sameFloatBox(expected, expectedReversed))
                {
                    return std::format("node {} lane {}: union depends on child order: {} vs {}", n, k, formatBox(expected), formatBox(expectedReversed));
                }
                if (!sameFloatBox(lane, expected))
                {
                    return std::format("node {} lane {} ref {:08x}: lane box {} is not the exact union {} of its children", n, k, ref, formatBox(lane), formatBox(expected));
                }
            }
        }
        if (f.nodeCount > 0 && !f.nodes.empty())
        {
            sgh::FloatBox rootUnion = insightEmptyBox();
            for (uint32_t k = 0; k < sgh::NODE_WIDTH; ++k)
            {
                if (f.nodes[0].childRef[k] != sgh::CHILD_EMPTY)
                {
                    rootUnion = insightUnion(rootUnion, insightLaneBox(f.nodes[0], k));
                }
            }
            if (!sameFloatBox(rootUnion, f.rootBox))
            {
                return std::format("header rootBox {} is not the exact union {} of the root lanes", formatBox(f.rootBox), formatBox(rootUnion));
            }
        }
        return {};
    }

    std::vector<sgh::InstanceIn> shuffledScene(const std::vector<sgh::InstanceIn>& scene, uint64_t seed)
    {
        std::vector<sgh::InstanceIn> out(scene);
        splitMix64 rng{ seed };
        for (size_t i = out.size(); i > 1; --i)
        {
            const size_t j = static_cast<size_t>(rng.below(static_cast<int64_t>(i)));
            std::swap(out[i - 1], out[j]);
        }
        return out;
    }

    sgh::File outOfRangeInstanceRootFile()
    {
        sgh::File f;
        f.version = sgh::FILE_VERSION;
        f.instanceCount = 2;
        f.groupCount = 0;
        f.nodeCount = 0;
        f.maxDepth = 0;
        f.rootRef = sgh::CHILD_INST_BIT | 5u;
        f.rootBox = sgh::FloatBox{ { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f } };
        f.instanceBoxes.assign(2, f.rootBox);
        f.cullFlags.assign(2, sgh::CULL_FLAG_CAST_SHADOW);
        f.groupSlotBegin = { 0u };
        return f;
    }

    planeSet rootStraddlingPlanes()
    {
        planeSet ps = uniformPlanes(1.0f);
        ps.planes[0].nx = 1.0f;
        ps.planes[0].d = -0.5f;
        return ps;
    }

    void cullCraftedFileWithOutOfRangeRoot()
    {
        const sgh::File crafted = outOfRangeInstanceRootFile();
        const planeSet ps = rootStraddlingPlanes();
        const sgh::CullResult cull = sgh::cullFrustum(crafted, ps.planes, sgh::CullPath::Scalar);
        static_cast<void>(cull);
    }

    int runtimeVerifyFirings()
    {
        const insightAssertRecorder recorder;
        cullCraftedFileWithOutOfRangeRoot();
        return recorder.count();
    }

    std::string randomBuildViolation(const insightBuild& b)
    {
        if (!b.ok)
        {
            return b.failure;
        }
        return {};
    }
}

TEST(sghInsight_invariant_sweep_mutual_pairs_disjoint_tie_heavy_scenes)
{
    for (const insightScene& scene : insightScenes())
    {
        for (const uint32_t threads : { 1u, 2u, 4u })
        {
            const insightBuild b = buildChecked(scene.instances, insightParams(threads, true, sgh::FoldMethod::LargestArea, sgh::NODE_WIDTH, 16));
            if (!b.ok)
            {
                SGH_INSIGHT_FAIL(std::format("{} threads={}: {}", scene.name, threads, b.failure));
                continue;
            }
            uint64_t merges = 0;
            const std::string v = sweepDisjointViolation(b.build.stats, merges);
            if (!v.empty())
            {
                SGH_INSIGHT_FAIL(std::format("{} threads={}: {}", scene.name, threads, v));
            }
            if (scene.mustMergeInSweep && merges == 0)
            {
                SGH_INSIGHT_FAIL(std::format("{} threads={}: the sweep applied no merge, so the disjointness claim was never reached", scene.name, threads));
            }
        }
    }
}

TEST(sghInsight_invariant_sweep_mutual_pairs_disjoint_property)
{
    EXPECT_PROPERTY("sweep rounds apply disjoint mutual pairs: 2*merges <= pool, pool shrinks by exactly merges + finalized, brute cross-check and every SGH_VERIFY stay silent", [] {
        const std::vector<sgh::InstanceIn> scene = genSmallScene();
        const uint32_t threads = *rc::gen::element(1u, 2u, 4u);
        const insightBuild b = buildChecked(scene, insightParams(threads, true, sgh::FoldMethod::LargestArea, sgh::NODE_WIDTH, 16));
        std::string v = randomBuildViolation(b);
        uint64_t merges = 0;
        if (v.empty())
        {
            v = sweepDisjointViolation(b.build.stats, merges);
        }
        if (!v.empty())
        {
            RC_LOG() << "threads=" << threads << " n=" << scene.size() << ": " << v << "\n";
        }
        RC_ASSERT(v.empty());
    });
}

TEST(sghInsight_invariant_wide_nodes_in_dfs_preorder_fixed_scenes)
{
    for (const insightScene& scene : insightScenes())
    {
        for (const sgh::FoldMethod method : { sgh::FoldMethod::LargestArea, sgh::FoldMethod::CostDp })
        {
            for (const uint32_t w : { 2u, 4u, 8u })
            {
                for (const uint32_t threads : { 1u, 2u, 4u })
                {
                    const insightBuild b = buildChecked(scene.instances, insightParams(threads, false, method, w, 16));
                    const char* methodName = method == sgh::FoldMethod::CostDp ? "CostDp" : "LargestArea";
                    if (!b.ok)
                    {
                        SGH_INSIGHT_FAIL(std::format("{} {} bvhWidth={} threads={}: {}", scene.name, methodName, w, threads, b.failure));
                        continue;
                    }
                    if (b.file.nodeCount < 2)
                    {
                        SGH_INSIGHT_FAIL(std::format("{} {} bvhWidth={} threads={}: only {} nodes, the preorder claim is not reached", scene.name, methodName, w, threads, b.file.nodeCount));
                    }
                    const std::string v = preorderViolation(b.file);
                    if (!v.empty())
                    {
                        SGH_INSIGHT_FAIL(std::format("{} {} bvhWidth={} threads={}: {}", scene.name, methodName, w, threads, v));
                    }
                }
            }
        }
    }
}

TEST(sghInsight_invariant_wide_nodes_in_dfs_preorder_property)
{
    EXPECT_PROPERTY("nodes, groups and instance slots are numbered in depth-first preorder, first lane first, for both fold methods", [] {
        const std::vector<sgh::InstanceIn> scene = genSmallScene();
        const uint32_t threads = *rc::gen::element(1u, 2u, 4u);
        const uint32_t w = *rc::gen::inRange<uint32_t>(2, 9);
        const bool costDp = *rc::gen::arbitrary<bool>();
        const sgh::FoldMethod method = costDp ? sgh::FoldMethod::CostDp : sgh::FoldMethod::LargestArea;
        const insightBuild b = buildChecked(scene, insightParams(threads, false, method, w, 16));
        std::string v = randomBuildViolation(b);
        if (v.empty())
        {
            v = preorderViolation(b.file);
        }
        if (!v.empty())
        {
            RC_LOG() << (costDp ? "CostDp" : "LargestArea") << " bvhWidth=" << w << " threads=" << threads << " n=" << scene.size() << ": " << v << "\n";
        }
        RC_ASSERT(v.empty());
    });
}

TEST(sghInsight_invariant_node_rounds_bounded_every_window_fixed_scenes)
{
    for (const insightScene& scene : insightScenes())
    {
        for (uint32_t window = 1; window <= 8; ++window)
        {
            const insightBuild b = buildChecked(scene.instances, insightParams(1, false, sgh::FoldMethod::LargestArea, sgh::NODE_WIDTH, window));
            if (!b.ok)
            {
                SGH_INSIGHT_FAIL(std::format("{} nodeWindow={}: {}", scene.name, window, b.failure));
                continue;
            }
            if (nodePoolItems(b.file) < 2)
            {
                SGH_INSIGHT_FAIL(std::format("{} nodeWindow={}: node pool has {} items, the round claim is not reached", scene.name, window, nodePoolItems(b.file)));
            }
            const std::string v = nodeRoundViolation(b);
            if (!v.empty())
            {
                SGH_INSIGHT_FAIL(std::format("{} nodeWindow={}: {}", scene.name, window, v));
            }
        }
    }
}

TEST(sghInsight_invariant_node_rounds_bounded_every_window_property)
{
    EXPECT_PROPERTY("every node round merges at least one disjoint mutual pair: ceil(log2 items) <= nodeRounds <= items - 1 for nodeWindow 1..8", [] {
        const std::vector<sgh::InstanceIn> scene = genSmallScene();
        const uint32_t window = *rc::gen::inRange<uint32_t>(1, 9);
        const uint32_t threads = *rc::gen::element(1u, 2u, 4u);
        const insightBuild b = buildChecked(scene, insightParams(threads, false, sgh::FoldMethod::LargestArea, sgh::NODE_WIDTH, window));
        std::string v = randomBuildViolation(b);
        if (v.empty())
        {
            v = nodeRoundViolation(b);
        }
        if (!v.empty())
        {
            RC_LOG() << "nodeWindow=" << window << " threads=" << threads << " n=" << scene.size() << ": " << v << "\n";
        }
        RC_ASSERT(v.empty());
    });
}

TEST(sghInsight_commutativity_node_pass_independent_of_threads_property)
{
    EXPECT_PROPERTY("the node-pass best over the full symmetric window does not depend on the thread count or chunk split", [] {
        const std::vector<sgh::InstanceIn> scene = genSmallScene();
        const uint32_t window = *rc::gen::element(1u, 2u, 16u);
        const uint32_t threads = *rc::gen::element(2u, 3u, 4u, 7u);
        const bool costDp = *rc::gen::arbitrary<bool>();
        const sgh::FoldMethod method = costDp ? sgh::FoldMethod::CostDp : sgh::FoldMethod::LargestArea;
        const insightBuild single = buildChecked(scene, insightParams(1, false, method, sgh::NODE_WIDTH, window));
        const insightBuild multi = buildChecked(scene, insightParams(threads, false, method, sgh::NODE_WIDTH, window));
        std::string v;
        if (!single.ok)
        {
            v = "threads=1 " + single.failure;
        }
        else if (!multi.ok)
        {
            v = std::format("threads={} {}", threads, multi.failure);
        }
        else if (single.build.bytes != multi.build.bytes || single.build.contentHash != multi.build.contentHash)
        {
            v = std::format("bytes at threads={} differ from threads=1: {}", threads, fileDifferenceExceptHashes(single.file, multi.file));
        }
        else if (single.build.stats.nodeRounds != multi.build.stats.nodeRounds)
        {
            v = std::format("nodeRounds {} at threads=1 vs {} at threads={}", single.build.stats.nodeRounds, multi.build.stats.nodeRounds, threads);
        }
        if (!v.empty())
        {
            RC_LOG() << "nodeWindow=" << window << " n=" << scene.size() << ": " << v << "\n";
        }
        RC_ASSERT(v.empty());
    });
}

TEST(sghInsight_metamorphic_saturated_node_window_gives_identical_tree)
{
    std::vector<insightScene> scenes;
    scenes.push_back({ "uniform", uniformScene(300, 400, 4, 4, 0x1a53ull), false });
    scenes.push_back({ "clustered", clusteredScene(300, 6, 1500, 50, 24, 0x1a54ull), false });
    scenes.push_back({ "stack", stackField(8, 20, 100, 10), false });
    scenes.push_back({ "grid", gridScene(6, 16, 9), false });
    scenes.push_back({ "paired-grid", pairedGridScene(), false });
    for (const insightScene& scene : scenes)
    {
        const insightBuild probe = buildChecked(scene.instances, defaultInsightParams(1));
        if (!probe.ok)
        {
            SGH_INSIGHT_FAIL(std::format("{}: {}", scene.name, probe.failure));
            continue;
        }
        const uint32_t items = nodePoolItems(probe.file);
        if (items < 3)
        {
            SGH_INSIGHT_FAIL(std::format("{}: node pool has {} items, too few to compare windows", scene.name, items));
            continue;
        }
        const uint32_t maxWindow = (std::numeric_limits<uint32_t>::max)();
        const std::vector<uint32_t> windows = { items - 1, items, items + 7, maxWindow - 1, maxWindow };
        const insightBuild reference = buildChecked(scene.instances, insightParams(1, false, sgh::FoldMethod::LargestArea, sgh::NODE_WIDTH, windows.front()));
        if (!reference.ok)
        {
            SGH_INSIGHT_FAIL(std::format("{} nodeWindow={}: {}", scene.name, windows.front(), reference.failure));
            continue;
        }
        for (const uint32_t window : windows)
        {
            for (const uint32_t threads : { 1u, 4u })
            {
                const insightBuild other = buildChecked(scene.instances, insightParams(threads, false, sgh::FoldMethod::LargestArea, sgh::NODE_WIDTH, window));
                if (!other.ok)
                {
                    SGH_INSIGHT_FAIL(std::format("{} nodeWindow={} threads={}: {}", scene.name, window, threads, other.failure));
                    continue;
                }
                const std::string diff = fileDifferenceExceptHashes(reference.file, other.file);
                if (!diff.empty())
                {
                    SGH_INSIGHT_FAIL(std::format("{}: nodeWindow={} threads={} differs from nodeWindow={} although both cover the whole pool of {}: {}", scene.name, window, threads, windows.front(), items, diff));
                }
                if (other.build.stats.nodeRounds != reference.build.stats.nodeRounds)
                {
                    SGH_INSIGHT_FAIL(std::format("{}: nodeWindow={} threads={} ran {} node rounds, nodeWindow={} ran {}", scene.name, window, threads, other.build.stats.nodeRounds, windows.front(), reference.build.stats.nodeRounds));
                }
            }
        }
    }
}

TEST(sghInsight_invariant_clean_builds_ok_with_zero_asserts_and_rejected_builds_carry_no_bytes)
{
    for (const insightScene& scene : insightScenes())
    {
        for (const uint32_t threads : { 1u, 2u, 4u })
        {
            const insightBuild b = buildChecked(scene.instances, defaultInsightParams(threads));
            if (!b.ok)
            {
                SGH_INSIGHT_FAIL(std::format("{} threads={}: {}", scene.name, threads, b.failure));
                continue;
            }
            EXPECT_EQ(b.build.contentHash, sgh::hashBytes(b.build.bytes));
        }
    }

    const std::vector<sgh::InstanceIn> base = uniformScene(64, 200, 3, 4, 0x1a55ull);
    std::vector<std::pair<std::string, std::vector<sgh::InstanceIn>>> badScenes;
    {
        std::vector<sgh::InstanceIn> s = base;
        s[10].key = s[3].key;
        badScenes.push_back({ "duplicate key", s });
    }
    {
        std::vector<sgh::InstanceIn> s = base;
        s[5].worldMin[1] = std::nan("");
        badScenes.push_back({ "NaN min", s });
    }
    {
        std::vector<sgh::InstanceIn> s = base;
        s[7].worldMax[2] = std::numeric_limits<double>::infinity();
        badScenes.push_back({ "infinite max", s });
    }
    {
        std::vector<sgh::InstanceIn> s = base;
        s[9].worldMin[0] = s[9].worldMax[0] + 1.0;
        badScenes.push_back({ "min > max", s });
    }
    {
        std::vector<sgh::InstanceIn> s = base;
        s[11].worldMax[0] = 1.0e12;
        badScenes.push_back({ "out of int32 range", s });
    }
    {
        std::vector<sgh::InstanceIn> s = base;
        s.push_back(makeCube(100000, (int64_t{ 1 } << 30) + 1000, 0, 0, 4));
        badScenes.push_back({ "world extent too large", s });
    }
    for (const auto& [name, scene] : badScenes)
    {
        for (const uint32_t threads : { 1u, 4u })
        {
            const insightAssertRecorder recorder;
            const sgh::BuildResult r = sgh::build(scene, 0, defaultInsightParams(threads));
            if (r.ok || !r.bytes.empty() || r.error.empty() || r.contentHash != 0)
            {
                SGH_INSIGHT_FAIL(std::format("{} threads={}: ok={} bytes={} error='{}' contentHash={:016x}", name, threads, r.ok, r.bytes.size(), r.error, r.contentHash));
            }
            if (recorder.count() != 0)
            {
                SGH_INSIGHT_FAIL(std::format("{} threads={}: a rejected input fired {} SGH_VERIFY, first: {}", name, threads, recorder.count(), recorder.first()));
            }
        }
    }

    const insightBuild after = buildChecked(base, defaultInsightParams(4));
    if (!after.ok)
    {
        SGH_INSIGHT_FAIL("clean build after rejected builds: " + after.failure);
    }
}

TEST(sghInsight_fuzz_runtime_verify_outside_build_does_not_leak_into_next_build)
{
    const std::vector<sgh::InstanceIn> scene = uniformScene(400, 400, 4, 4, 0x1a56ull);
    for (const uint32_t threads : { 1u, 2u, 4u })
    {
        const insightBuild reference = buildChecked(scene, defaultInsightParams(threads));
        if (!reference.ok)
        {
            SGH_INSIGHT_FAIL(std::format("reference threads={}: {}", threads, reference.failure));
            continue;
        }
        for (int repeat = 0; repeat < 3; ++repeat)
        {
            const int fired = runtimeVerifyFirings();
            if (fired == 0)
            {
                SGH_INSIGHT_FAIL("culling the crafted file fired no SGH_VERIFY, so the leak claim is not reached");
            }
            const insightBuild after = buildChecked(scene, defaultInsightParams(threads));
            if (!after.ok)
            {
                SGH_INSIGHT_FAIL(std::format("threads={} repeat={}: build after {} runtime SGH_VERIFY firing(s): {}", threads, repeat, fired, after.failure));
                continue;
            }
            if (after.build.bytes != reference.build.bytes || after.build.contentHash != reference.build.contentHash)
            {
                SGH_INSIGHT_FAIL(std::format("threads={} repeat={}: build after a runtime SGH_VERIFY differs from the reference", threads, repeat));
            }
        }
    }

    const int firedNested = [] {
        const insightAssertRecorder outer;
        cullCraftedFileWithOutOfRangeRoot();
        cullCraftedFileWithOutOfRangeRoot();
        return outer.count();
    }();
    EXPECT_TRUE(firedNested >= 2);

    {
        const insightAssertRecorder outer;
        cullCraftedFileWithOutOfRangeRoot();
        const sgh::BuildResult r = sgh::build(scene, 0, defaultInsightParams(4));
        if (!r.ok || r.bytes.empty() || !r.error.empty())
        {
            SGH_INSIGHT_FAIL(std::format("build right after a runtime SGH_VERIFY on the same thread: ok={} bytes={} error='{}'", r.ok, r.bytes.size(), r.error));
        }
        EXPECT_TRUE(outer.count() >= 1);
    }
}

TEST(sghInsight_invariant_concurrent_runtime_verify_does_not_leak_into_parallel_build)
{
    const std::vector<sgh::InstanceIn> scene = clusteredScene(500, 6, 1500, 50, 24, 0x1a57ull);
    const insightBuild reference = buildChecked(scene, defaultInsightParams(1));
    if (!reference.ok)
    {
        SGH_INSIGHT_FAIL("reference: " + reference.failure);
        return;
    }

    const insightAssertRecorder outer;
    std::atomic<bool> stop{ false };
    std::atomic<uint32_t> noiseCulls{ 0 };
    std::thread noise([&] {
        while (!stop.load())
        {
            cullCraftedFileWithOutOfRangeRoot();
            noiseCulls.fetch_add(1);
        }
    });
    while (noiseCulls.load() == 0)
    {
        std::this_thread::yield();
    }

    uint32_t buildsDuringNoise = 0;
    for (int repeat = 0; repeat < 3; ++repeat)
    {
        for (const uint32_t threads : { 1u, 2u, 4u })
        {
            const sgh::BuildResult r = sgh::build(scene, 0, defaultInsightParams(threads));
            buildsDuringNoise += 1;
            if (!r.ok || r.bytes != reference.build.bytes || !r.error.empty())
            {
                SGH_INSIGHT_FAIL(std::format("threads={} repeat={}: build while another thread fires runtime SGH_VERIFY: ok={} error='{}' sameBytes={}", threads, repeat, r.ok, r.error, r.bytes == reference.build.bytes));
            }
        }
    }

    stop.store(true);
    noise.join();
    const uint32_t culls = noiseCulls.load();
    EXPECT_TRUE(culls >= 1);
    EXPECT_TRUE(outer.count() >= static_cast<int>(culls));
    EXPECT_EQ(buildsDuringNoise, 9u);
}

TEST(sghInsight_fuzz_corrupted_readfile_then_clean_build_ok)
{
    const std::vector<sgh::InstanceIn> scene = pairedGridScene();
    const insightBuild reference = buildChecked(scene, defaultInsightParams(2));
    if (!reference.ok)
    {
        SGH_INSIGHT_FAIL("reference: " + reference.failure);
        return;
    }
    const std::vector<uint8_t>& good = reference.build.bytes;

    std::vector<std::vector<uint8_t>> corrupted;
    corrupted.push_back({});
    corrupted.push_back(std::vector<uint8_t>(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(sgh::HEADER_SIZE - 1)));
    corrupted.push_back(std::vector<uint8_t>(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(good.size() / 2)));
    corrupted.push_back(std::vector<uint8_t>(good.begin(), good.end() - 1));
    for (size_t at = 0; at < good.size(); at += (at < 512 ? 1 : 97))
    {
        std::vector<uint8_t> flipped = good;
        flipped[at] ^= 0x5Au;
        corrupted.push_back(std::move(flipped));
    }

    int rejected = 0;
    {
        const insightAssertRecorder recorder;
        for (const std::vector<uint8_t>& bytes : corrupted)
        {
            const sgh::ReadResult rd = sgh::readFile(bytes);
            rejected += rd.ok ? 0 : 1;
        }
    }
    EXPECT_TRUE(rejected >= 3 + static_cast<int>(sgh::HEADER_SIZE));

    for (const uint32_t threads : { 1u, 2u, 4u })
    {
        const insightBuild after = buildChecked(scene, defaultInsightParams(threads));
        if (!after.ok)
        {
            SGH_INSIGHT_FAIL(std::format("threads={}: clean build after {} corrupted reads: {}", threads, corrupted.size(), after.failure));
            continue;
        }
        if (after.build.bytes != good)
        {
            SGH_INSIGHT_FAIL(std::format("threads={}: clean build after corrupted reads differs from the reference", threads));
        }
    }
}

TEST(sghInsight_invariant_float_boxes_exact_union_fixed_scenes)
{
    for (const insightScene& scene : insightScenes())
    {
        for (const sgh::FoldMethod method : { sgh::FoldMethod::LargestArea, sgh::FoldMethod::CostDp })
        {
            for (const uint32_t w : { 2u, 5u, 8u })
            {
                for (const uint32_t threads : { 1u, 2u, 4u })
                {
                    const insightBuild b = buildChecked(scene.instances, insightParams(threads, false, method, w, 16));
                    const char* methodName = method == sgh::FoldMethod::CostDp ? "CostDp" : "LargestArea";
                    if (!b.ok)
                    {
                        SGH_INSIGHT_FAIL(std::format("{} {} bvhWidth={} threads={}: {}", scene.name, methodName, w, threads, b.failure));
                        continue;
                    }
                    if (b.file.nodeCount < 2)
                    {
                        SGH_INSIGHT_FAIL(std::format("{} {} bvhWidth={} threads={}: only {} nodes, the node-union claim is not reached", scene.name, methodName, w, threads, b.file.nodeCount));
                    }
                    const std::string v = unionViolation(b.file);
                    if (!v.empty())
                    {
                        SGH_INSIGHT_FAIL(std::format("{} {} bvhWidth={} threads={}: {}", scene.name, methodName, w, threads, v));
                    }
                }
            }
        }
    }
}

TEST(sghInsight_invariant_float_boxes_exact_union_property)
{
    EXPECT_PROPERTY("every filled lane box equals the exact float union of its child's lanes, its group's instance boxes, or its instance box", [] {
        const std::vector<sgh::InstanceIn> scene = genSmallScene();
        const uint32_t threads = *rc::gen::element(1u, 2u, 4u);
        const uint32_t w = *rc::gen::inRange<uint32_t>(2, 9);
        const bool costDp = *rc::gen::arbitrary<bool>();
        const sgh::FoldMethod method = costDp ? sgh::FoldMethod::CostDp : sgh::FoldMethod::LargestArea;
        const insightBuild b = buildChecked(scene, insightParams(threads, false, method, w, 16));
        std::string v = randomBuildViolation(b);
        if (v.empty())
        {
            v = unionViolation(b.file);
        }
        if (!v.empty())
        {
            RC_LOG() << (costDp ? "CostDp" : "LargestArea") << " bvhWidth=" << w << " threads=" << threads << " n=" << scene.size() << ": " << v << "\n";
        }
        RC_ASSERT(v.empty());
    });
}

TEST(sghInsight_commutativity_permuted_input_identical_bytes_and_exact_unions)
{
    EXPECT_PROPERTY("permuting the input instances gives identical bytes, and the exact-union rule holds on the permuted build", [] {
        const std::vector<sgh::InstanceIn> scene = genSmallScene();
        const uint64_t seed = *rc::gen::arbitrary<uint64_t>();
        const uint32_t threads = *rc::gen::element(1u, 2u, 4u);
        const bool costDp = *rc::gen::arbitrary<bool>();
        const sgh::FoldMethod method = costDp ? sgh::FoldMethod::CostDp : sgh::FoldMethod::LargestArea;
        const insightBuild original = buildChecked(scene, insightParams(1, false, method, sgh::NODE_WIDTH, 16));
        const insightBuild permuted = buildChecked(shuffledScene(scene, seed), insightParams(threads, false, method, sgh::NODE_WIDTH, 16));
        std::string v;
        if (!original.ok)
        {
            v = "original " + original.failure;
        }
        else if (!permuted.ok)
        {
            v = "permuted " + permuted.failure;
        }
        else if (original.build.bytes != permuted.build.bytes)
        {
            v = "permuted input changed the bytes: " + fileDifferenceExceptHashes(original.file, permuted.file);
        }
        else
        {
            v = unionViolation(permuted.file);
        }
        if (!v.empty())
        {
            RC_LOG() << "seed=" << seed << " threads=" << threads << " n=" << scene.size() << ": " << v << "\n";
        }
        RC_ASSERT(v.empty());
    });
}
