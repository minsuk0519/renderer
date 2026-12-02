#include "property_harness.hpp"
#include "sgh_test_support.hpp"

#include <sgh_bake.hpp>
#include <world/spatial_hierarchy.hpp>

#include <atomic>
#include <cstdint>
#include <format>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#define SGH_FOLD_FAIL(message) ::test::recordFailure(__FILE__, __LINE__, (message))

namespace
{
    using namespace sghtest;

    std::atomic<int> g_foldAssertCount{ 0 };
    std::mutex g_foldAssertMutex;
    std::string g_foldFirstAssert;
    int g_foldRecorderDepth = 0;

    void foldAssertHandler(const char* expr, const char* file, int line)
    {
        if (g_foldAssertCount.fetch_add(1) == 0)
        {
            const std::lock_guard<std::mutex> lock(g_foldAssertMutex);
            g_foldFirstAssert = std::string(expr) + " (" + file + ":" + std::to_string(line) + ")";
        }
    }

    class foldAssertRecorder
    {
    public:
        foldAssertRecorder()
        {
            if (g_foldRecorderDepth == 0)
            {
                g_foldAssertCount.store(0);
                {
                    const std::lock_guard<std::mutex> lock(g_foldAssertMutex);
                    g_foldFirstAssert.clear();
                }
                sgh::setAssertHandler(&foldAssertHandler);
            }
            ++g_foldRecorderDepth;
            baseline = g_foldAssertCount.load();
        }

        ~foldAssertRecorder()
        {
            --g_foldRecorderDepth;
            if (g_foldRecorderDepth == 0)
            {
                sgh::setAssertHandler(nullptr);
            }
        }

        foldAssertRecorder(const foldAssertRecorder&) = delete;
        foldAssertRecorder& operator=(const foldAssertRecorder&) = delete;

        int count() const
        {
            return g_foldAssertCount.load() - baseline;
        }

        std::string first() const
        {
            const std::lock_guard<std::mutex> lock(g_foldAssertMutex);
            return g_foldFirstAssert;
        }

    private:
        int baseline = 0;
    };

    constexpr double FOLD_COST_TOLERANCE = 1e-12;

    struct foldScene
    {
        const char* name;
        std::vector<sgh::InstanceIn> instances;
    };

    std::vector<foldScene> foldScenes()
    {
        std::vector<foldScene> scenes;
        scenes.push_back({ "uniform", uniformScene(800, 600, 4, 4, 0xc001ull) });
        scenes.push_back({ "clustered", clusteredScene(800, 8, 2000, 60, 32, 0xc002ull) });
        scenes.push_back({ "grid", gridScene(8, 16, 9) });
        scenes.push_back({ "stack", stackField(16, 20, 100, 10) });
        scenes.push_back({ "paired-grid", pairedGridScene() });
        scenes.push_back({ "skewed-chain", skewedChainScene() });
        return scenes;
    }

    struct foldBuild
    {
        bool ok = false;
        std::string failure;
        sgh::BuildResult build;
        sgh::File file;
    };

    foldBuild buildFold(const std::vector<sgh::InstanceIn>& scene, uint32_t bvhWidth, sgh::FoldMethod method, uint32_t threads)
    {
        foldBuild out;
        sgh::BuildParams params = exactParams(threads, false);
        params.bvhWidth = bvhWidth;
        params.foldMethod = method;
        const foldAssertRecorder recorder;
        out.build = sgh::build(scene, 0, params);
        if (!out.build.ok)
        {
            out.failure = "build failed: " + out.build.error;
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
            out.failure = std::format("{} SGH_VERIFY failure(s) during build/read, first: {}", recorder.count(), recorder.first());
            return out;
        }
        out.file = std::move(rd.file);
        out.ok = true;
        return out;
    }

    bool costNotHigher(double candidate, double reference)
    {
        return candidate <= reference * (1.0 + FOLD_COST_TOLERANCE);
    }

    std::string fanoutViolation(const sgh::File& f, uint32_t bvhWidth)
    {
        for (uint32_t n = 0; n < f.nodes.size(); ++n)
        {
            uint32_t children = 0;
            for (uint32_t k = 0; k < sgh::NODE_WIDTH; ++k)
            {
                children += f.nodes[n].childRef[k] != sgh::CHILD_EMPTY ? 1u : 0u;
            }
            if (children < 2 || children > bvhWidth)
            {
                return std::format("node {} has {} children, expected 2..{}", n, children, bvhWidth);
            }
        }
        return {};
    }

    std::string pairViolation(const foldBuild& greedy, const foldBuild& dp, uint32_t bvhWidth)
    {
        if (!greedy.ok)
        {
            return "LargestArea " + greedy.failure;
        }
        if (!dp.ok)
        {
            return "CostDp " + dp.failure;
        }
        const std::string tables = foldTableDifference(greedy.file, dp.file);
        if (!tables.empty())
        {
            return "terminal tables differ between methods: " + tables;
        }
        if (!costNotHigher(dp.build.stats.foldCost, greedy.build.stats.foldCost))
        {
            return std::format("CostDp foldCost {:.17g} exceeds LargestArea foldCost {:.17g}", dp.build.stats.foldCost, greedy.build.stats.foldCost);
        }
        if (dp.file.configHash == greedy.file.configHash)
        {
            return std::format("CostDp and LargestArea files share configHash {:016x}", dp.file.configHash);
        }
        std::string v = fanoutViolation(greedy.file, bvhWidth);
        if (!v.empty())
        {
            return "LargestArea " + v;
        }
        v = fanoutViolation(dp.file, bvhWidth);
        if (!v.empty())
        {
            return "CostDp " + v;
        }
        if (dp.file.nodeCount != dp.build.stats.nodeCount || greedy.file.nodeCount != greedy.build.stats.nodeCount)
        {
            return "decoded nodeCount differs from BuildStats::nodeCount";
        }
        if ((dp.file.nodeCount > 0) != (dp.build.stats.foldCost > 0.0) || (greedy.file.nodeCount > 0) != (greedy.build.stats.foldCost > 0.0))
        {
            return std::format("foldCost must be positive exactly when wide nodes exist: dp nodes {} cost {:.17g}, greedy nodes {} cost {:.17g}",
                dp.file.nodeCount, dp.build.stats.foldCost, greedy.file.nodeCount, greedy.build.stats.foldCost);
        }
        return {};
    }

    std::vector<sgh::InstanceIn> groupRootScene()
    {
        return { makeCube(1, 0, 0, 0, 10), makeCube(2, 2, 2, 2, 10) };
    }

    std::vector<sgh::InstanceIn> singleScene()
    {
        return { makeCube(1, 5, 5, 5, 10) };
    }

    std::vector<sgh::InstanceIn> twoTerminalScene()
    {
        return { makeCube(1, 0, 0, 0, 10), makeCube(2, 500, 0, 0, 10) };
    }
}

TEST(sghFold_invariant_width2_identical_except_config_hash)
{
    for (const foldScene& scene : foldScenes())
    {
        const foldBuild greedy = buildFold(scene.instances, 2, sgh::FoldMethod::LargestArea, 1);
        const foldBuild dp = buildFold(scene.instances, 2, sgh::FoldMethod::CostDp, 1);
        if (!greedy.ok || !dp.ok)
        {
            SGH_FOLD_FAIL(std::format("{}: LargestArea '{}' CostDp '{}'", scene.name, greedy.failure, dp.failure));
            continue;
        }
        const std::string diff = fileDifferenceExceptHashes(greedy.file, dp.file);
        if (!diff.empty())
        {
            SGH_FOLD_FAIL(std::format("{} bvhWidth=2: {}", scene.name, diff));
        }
        if (dp.build.stats.foldCost != greedy.build.stats.foldCost)
        {
            SGH_FOLD_FAIL(std::format("{} bvhWidth=2: foldCost {:.17g} vs {:.17g}", scene.name, dp.build.stats.foldCost, greedy.build.stats.foldCost));
        }
        if (dp.file.configHash == greedy.file.configHash)
        {
            SGH_FOLD_FAIL(std::format("{} bvhWidth=2: configHash {:016x} is the same for both methods", scene.name, dp.file.configHash));
        }
        EXPECT_EQ(dp.build.stats.treeDepth, greedy.build.stats.treeDepth);
        EXPECT_TRUE(greedy.file.nodeCount > 0);
        EXPECT_TRUE(greedy.build.stats.foldCost > 0.0);
    }
}

TEST(sghFold_invariant_same_terminal_order_and_cost_not_higher)
{
    for (const foldScene& scene : foldScenes())
    {
        for (uint32_t w = 3; w <= sgh::NODE_WIDTH; ++w)
        {
            const foldBuild greedy = buildFold(scene.instances, w, sgh::FoldMethod::LargestArea, 1);
            const foldBuild dp = buildFold(scene.instances, w, sgh::FoldMethod::CostDp, 1);
            const std::string v = pairViolation(greedy, dp, w);
            if (!v.empty())
            {
                SGH_FOLD_FAIL(std::format("{} bvhWidth={}: {}", scene.name, w, v));
            }
        }
    }
}

TEST(sghFold_metamorphic_dp_cost_non_increasing_in_width)
{
    for (const foldScene& scene : foldScenes())
    {
        std::vector<foldBuild> byWidth;
        for (uint32_t w = 2; w <= sgh::NODE_WIDTH; ++w)
        {
            byWidth.push_back(buildFold(scene.instances, w, sgh::FoldMethod::CostDp, 1));
        }
        bool allOk = true;
        for (size_t i = 0; i < byWidth.size(); ++i)
        {
            if (!byWidth[i].ok)
            {
                SGH_FOLD_FAIL(std::format("{} bvhWidth={}: {}", scene.name, i + 2, byWidth[i].failure));
                allOk = false;
            }
        }
        if (!allOk)
        {
            continue;
        }
        for (size_t i = 1; i < byWidth.size(); ++i)
        {
            const uint32_t w = static_cast<uint32_t>(i) + 2;
            const std::string tables = foldTableDifference(byWidth[0].file, byWidth[i].file);
            if (!tables.empty())
            {
                SGH_FOLD_FAIL(std::format("{}: terminal tables at bvhWidth={} differ from bvhWidth=2, so the binary tree depends on the width: {}", scene.name, w, tables));
            }
            const double wider = byWidth[i].build.stats.foldCost;
            const double narrower = byWidth[i - 1].build.stats.foldCost;
            if (!costNotHigher(wider, narrower))
            {
                SGH_FOLD_FAIL(std::format("{}: CostDp foldCost at bvhWidth={} is {:.17g}, above {:.17g} at bvhWidth={}", scene.name, w, wider, narrower, w - 1));
            }
        }
    }
}

TEST(sghFold_idempotent_deterministic_across_threads)
{
    for (const foldScene& scene : foldScenes())
    {
        for (const uint32_t w : { 8u, 4u })
        {
            const foldBuild reference = buildFold(scene.instances, w, sgh::FoldMethod::CostDp, 1);
            if (!reference.ok)
            {
                SGH_FOLD_FAIL(std::format("{} bvhWidth={} threads=1: {}", scene.name, w, reference.failure));
                continue;
            }
            for (const uint32_t threads : { 1u, 2u, 4u })
            {
                const foldBuild other = buildFold(scene.instances, w, sgh::FoldMethod::CostDp, threads);
                if (!other.ok)
                {
                    SGH_FOLD_FAIL(std::format("{} bvhWidth={} threads={}: {}", scene.name, w, threads, other.failure));
                    continue;
                }
                if (other.build.bytes != reference.build.bytes || other.build.contentHash != reference.build.contentHash)
                {
                    SGH_FOLD_FAIL(std::format("{} bvhWidth={}: CostDp bytes at threads={} differ from threads=1", scene.name, w, threads));
                }
                if (other.build.stats.foldCost != reference.build.stats.foldCost)
                {
                    SGH_FOLD_FAIL(std::format("{} bvhWidth={}: CostDp foldCost at threads={} is {:.17g}, threads=1 gave {:.17g}", scene.name, w, threads, other.build.stats.foldCost, reference.build.stats.foldCost));
                }
            }
        }
    }
}

TEST(sghFold_fuzz_degenerate_inputs)
{
    const std::vector<std::vector<sgh::InstanceIn>> garbageScenes = { uniformScene(200, 300, 3, 4, 0xf01dull), {} };
    for (const uint32_t garbage : { 2u, 7u, 0x80000000u, 0xFFFFFFFFu })
    {
        for (const std::vector<sgh::InstanceIn>& scene : garbageScenes)
        {
            for (const uint32_t w : { 2u, 8u })
            {
                sgh::BuildParams params = exactParams(1, false);
                params.bvhWidth = w;
                params.foldMethod = static_cast<sgh::FoldMethod>(garbage);
                const foldAssertRecorder recorder;
                const sgh::BuildResult r = sgh::build(scene, 0, params);
                if (r.ok || r.error != "foldMethod must be LargestArea or CostDp" || !r.bytes.empty())
                {
                    SGH_FOLD_FAIL(std::format("foldMethod={} n={} bvhWidth={}: ok={} error='{}' bytes={}", garbage, scene.size(), w, r.ok, r.error, r.bytes.size()));
                }
                EXPECT_EQ(recorder.count(), 0);
            }
        }
    }

    struct degenerateScene
    {
        const char* name;
        std::vector<sgh::InstanceIn> instances;
        uint32_t expectedNodes;
    };
    std::vector<degenerateScene> scenes;
    scenes.push_back({ "empty", {}, 0 });
    scenes.push_back({ "single", singleScene(), 0 });
    scenes.push_back({ "group-root", groupRootScene(), 0 });
    scenes.push_back({ "two-terminal", twoTerminalScene(), 1 });

    for (const degenerateScene& scene : scenes)
    {
        for (uint32_t w = 2; w <= sgh::NODE_WIDTH; ++w)
        {
            const foldBuild greedy = buildFold(scene.instances, w, sgh::FoldMethod::LargestArea, 1);
            const foldBuild dp = buildFold(scene.instances, w, sgh::FoldMethod::CostDp, 1);
            if (!greedy.ok || !dp.ok)
            {
                SGH_FOLD_FAIL(std::format("{} bvhWidth={}: LargestArea '{}' CostDp '{}'", scene.name, w, greedy.failure, dp.failure));
                continue;
            }
            const std::string diff = fileDifferenceExceptHashes(greedy.file, dp.file);
            if (!diff.empty())
            {
                SGH_FOLD_FAIL(std::format("{} bvhWidth={}: {}", scene.name, w, diff));
            }
            if (dp.file.nodeCount != scene.expectedNodes)
            {
                SGH_FOLD_FAIL(std::format("{} bvhWidth={}: {} nodes, expected {}", scene.name, w, dp.file.nodeCount, scene.expectedNodes));
            }
            if (dp.build.stats.foldCost != greedy.build.stats.foldCost)
            {
                SGH_FOLD_FAIL(std::format("{} bvhWidth={}: foldCost {:.17g} vs {:.17g}", scene.name, w, dp.build.stats.foldCost, greedy.build.stats.foldCost));
            }
            if ((scene.expectedNodes == 0) != (dp.build.stats.foldCost == 0.0))
            {
                SGH_FOLD_FAIL(std::format("{} bvhWidth={}: foldCost {:.17g} with {} wide nodes", scene.name, w, dp.build.stats.foldCost, scene.expectedNodes));
            }
            if (dp.file.configHash == greedy.file.configHash)
            {
                SGH_FOLD_FAIL(std::format("{} bvhWidth={}: configHash {:016x} is the same for both methods", scene.name, w, dp.file.configHash));
            }
        }
    }

    const foldBuild groupRoot = buildFold(groupRootScene(), 8, sgh::FoldMethod::CostDp, 1);
    EXPECT_TRUE(groupRoot.ok && groupRoot.file.rootRef == (sgh::CHILD_LEAF_BIT | 0u));
    const foldBuild single = buildFold(singleScene(), 8, sgh::FoldMethod::CostDp, 1);
    EXPECT_TRUE(single.ok && single.file.rootRef == (sgh::CHILD_INST_BIT | 0u));
}

TEST(sghFold_property_random_scenes_tables_cost_determinism)
{
    EXPECT_PROPERTY("CostDp keeps the terminal tables of LargestArea, never costs more, is deterministic across thread counts and reads back cleanly", [] {
        const std::vector<sgh::InstanceIn> scene = genSmallScene();
        const uint32_t w = *rc::gen::inRange<uint32_t>(2, 9);
        const uint32_t threads = *rc::gen::inRange<uint32_t>(1, 5);
        const foldBuild greedy = buildFold(scene, w, sgh::FoldMethod::LargestArea, 1);
        const foldBuild dp = buildFold(scene, w, sgh::FoldMethod::CostDp, 1);
        const foldBuild dpThreaded = buildFold(scene, w, sgh::FoldMethod::CostDp, threads);
        std::string v = pairViolation(greedy, dp, w);
        if (v.empty() && !dpThreaded.ok)
        {
            v = "CostDp threaded " + dpThreaded.failure;
        }
        if (v.empty() && dpThreaded.build.bytes != dp.build.bytes)
        {
            v = std::format("CostDp bytes at threads={} differ from threads=1", threads);
        }
        if (v.empty() && w == 2)
        {
            v = fileDifferenceExceptHashes(greedy.file, dp.file);
        }
        if (!v.empty())
        {
            RC_LOG() << "bvhWidth=" << w << " threads=" << threads << " n=" << scene.size() << ": " << v << "\n";
        }
        RC_ASSERT(v.empty());
    });
}
