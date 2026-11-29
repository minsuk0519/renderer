#include "property_harness.hpp"

#include <world/spatial_hierarchy.hpp>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <iterator>
#include <limits>
#include <mutex>
#include <numeric>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#define SGH_TEST_FAIL(message) ::test::recordFailure(__FILE__, __LINE__, (message))

namespace
{
    std::atomic<int> g_sghAssertCount{ 0 };
    std::mutex g_sghAssertMutex;
    std::string g_sghFirstAssert;
    int g_sghRecorderDepth = 0;

    void recordingAssertHandler(const char* expr, const char* file, int line)
    {
        if (g_sghAssertCount.fetch_add(1) == 0)
        {
            const std::lock_guard<std::mutex> lock(g_sghAssertMutex);
            g_sghFirstAssert = std::string(expr) + " (" + file + ":" + std::to_string(line) + ")";
        }
    }

    class assertRecorder
    {
    public:
        assertRecorder()
        {
            if (g_sghRecorderDepth == 0)
            {
                g_sghAssertCount.store(0);
                {
                    const std::lock_guard<std::mutex> lock(g_sghAssertMutex);
                    g_sghFirstAssert.clear();
                }
                sgh::setAssertHandler(&recordingAssertHandler);
            }
            ++g_sghRecorderDepth;
            baseline = g_sghAssertCount.load();
        }

        ~assertRecorder()
        {
            --g_sghRecorderDepth;
            if (g_sghRecorderDepth == 0)
            {
                sgh::setAssertHandler(nullptr);
            }
        }

        assertRecorder(const assertRecorder&) = delete;
        assertRecorder& operator=(const assertRecorder&) = delete;

        int count() const
        {
            return g_sghAssertCount.load() - baseline;
        }

        std::string first() const
        {
            const std::lock_guard<std::mutex> lock(g_sghAssertMutex);
            return g_sghFirstAssert;
        }

    private:
        int baseline = 0;
    };

    struct recordedBuild
    {
        sgh::BuildResult result;
        int assertCount = 0;
        std::string firstAssert;
    };

    recordedBuild buildRecorded(const std::vector<sgh::InstanceIn>& scene, const sgh::BuildParams& params)
    {
        recordedBuild out;
        const assertRecorder recorder;
        out.result = sgh::build(scene, 0, params);
        out.assertCount = recorder.count();
        out.firstAssert = recorder.first();
        return out;
    }

    struct recordedRead
    {
        sgh::ReadResult result;
        int assertCount = 0;
        std::string firstAssert;
    };

    recordedRead readRecorded(const std::vector<uint8_t>& bytes)
    {
        recordedRead out;
        const assertRecorder recorder;
        out.result = sgh::readFile(bytes);
        out.assertCount = recorder.count();
        out.firstAssert = recorder.first();
        return out;
    }

    struct splitMix64
    {
        uint64_t state = 0;

        uint64_t next()
        {
            state += 0x9e3779b97f4a7c15ull;
            uint64_t z = state;
            z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
            z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
            return z ^ (z >> 31);
        }

        int64_t below(int64_t bound)
        {
            return static_cast<int64_t>(next() % static_cast<uint64_t>(bound));
        }

        double unit()
        {
            return static_cast<double>(next() >> 11) * (1.0 / 9007199254740992.0);
        }
    };

    sgh::InstanceIn makeBox(uint64_t key, int64_t x, int64_t y, int64_t z, int64_t ex, int64_t ey, int64_t ez)
    {
        sgh::InstanceIn in;
        in.key = key;
        in.worldMin[0] = static_cast<double>(x);
        in.worldMin[1] = static_cast<double>(y);
        in.worldMin[2] = static_cast<double>(z);
        in.worldMax[0] = static_cast<double>(x + ex);
        in.worldMax[1] = static_cast<double>(y + ey);
        in.worldMax[2] = static_cast<double>(z + ez);
        return in;
    }

    sgh::InstanceIn makeCube(uint64_t key, int64_t x, int64_t y, int64_t z, int64_t ext)
    {
        return makeBox(key, x, y, z, ext, ext, ext);
    }

    sgh::BuildParams exactParams(uint32_t threads, bool crossCheck)
    {
        sgh::BuildParams p;
        p.quantShift = 0;
        p.threadCount = threads;
        p.crossCheckBrute = crossCheck;
        return p;
    }

    struct exactConfig
    {
        uint32_t threads;
    };

    constexpr exactConfig EXACT_CONFIGS[] = { { 1 }, { 8 } };

    std::string describe(const sgh::BuildParams& p)
    {
        return std::format("threads={} crossCheck={} quantShift={} bvhWidth={} k={}/{}",
            p.threadCount, p.crossCheckBrute ? 1 : 0, p.quantShift, p.bvhWidth, p.mergeKNum, p.mergeKDen);
    }

    std::vector<sgh::InstanceIn> zQuadScene(int plane, bool withIsolated)
    {
        constexpr int AXES[3][2] = { { 0, 1 }, { 0, 2 }, { 1, 2 } };
        std::vector<sgh::InstanceIn> scene;
        if (withIsolated)
        {
            scene.push_back(makeCube(100, 0, 0, 0, 10));
        }
        uint64_t key = 1;
        for (int dv = 0; dv <= 4; dv += 4)
        {
            for (int du = 0; du <= 4; du += 4)
            {
                int64_t pos[3] = { 64, 64, 64 };
                pos[AXES[plane][0]] += du;
                pos[AXES[plane][1]] += dv;
                scene.push_back(makeCube(key, pos[0], pos[1], pos[2], 10));
                key += 1;
            }
        }
        return scene;
    }

    std::vector<sgh::InstanceIn> equalKeyStack(uint32_t m, int64_t ext)
    {
        std::vector<sgh::InstanceIn> scene;
        scene.reserve(m);
        for (uint32_t i = 0; i < m; ++i)
        {
            scene.push_back(makeCube(static_cast<uint64_t>(i) + 1, 0, 0, 0, ext));
        }
        return scene;
    }

    std::vector<sgh::InstanceIn> gridScene(uint32_t side, int64_t spacing, int64_t ext)
    {
        std::vector<sgh::InstanceIn> scene;
        scene.reserve(static_cast<size_t>(side) * side * side);
        uint64_t key = 1;
        for (uint32_t z = 0; z < side; ++z)
        {
            for (uint32_t y = 0; y < side; ++y)
            {
                for (uint32_t x = 0; x < side; ++x)
                {
                    scene.push_back(makeCube(key, x * spacing, y * spacing, z * spacing, ext));
                    key += 1;
                }
            }
        }
        return scene;
    }

    std::vector<sgh::InstanceIn> uniformScene(uint32_t n, int64_t span, uint32_t octaves, int64_t baseExt, uint64_t seed)
    {
        splitMix64 rng{ seed };
        std::vector<sgh::InstanceIn> scene;
        scene.reserve(n);
        for (uint32_t i = 0; i < n; ++i)
        {
            const int64_t maxExt = baseExt << rng.below(octaves);
            const int64_t x = rng.below(span);
            const int64_t y = rng.below(span);
            const int64_t z = rng.below(span);
            scene.push_back(makeBox(static_cast<uint64_t>(i) + 1, x, y, z, 1 + rng.below(maxExt), 1 + rng.below(maxExt), 1 + rng.below(maxExt)));
        }
        return scene;
    }

    std::vector<sgh::InstanceIn> clusteredScene(uint32_t n, uint32_t clusters, int64_t worldSpan, int64_t radius, int64_t maxExt, uint64_t seed)
    {
        splitMix64 rng{ seed };
        std::vector<int64_t> centers(static_cast<size_t>(clusters) * 3);
        for (int64_t& c : centers)
        {
            c = rng.below(worldSpan);
        }
        std::vector<sgh::InstanceIn> scene;
        scene.reserve(n);
        for (uint32_t i = 0; i < n; ++i)
        {
            const size_t c = static_cast<size_t>(rng.below(clusters)) * 3;
            const int64_t x = centers[c] + rng.below(2 * radius);
            const int64_t y = centers[c + 1] + rng.below(2 * radius);
            const int64_t z = centers[c + 2] + rng.below(2 * radius);
            scene.push_back(makeBox(static_cast<uint64_t>(i) + 1, x, y, z, 1 + rng.below(maxExt), 1 + rng.below(maxExt), 1 + rng.below(maxExt)));
        }
        return scene;
    }

    std::vector<sgh::InstanceIn> stackField(uint32_t stacks, uint32_t perStack, int64_t spacing, int64_t ext)
    {
        std::vector<sgh::InstanceIn> scene;
        scene.reserve(static_cast<size_t>(stacks) * perStack);
        uint64_t key = 1;
        for (uint32_t s = 0; s < stacks; ++s)
        {
            const int64_t x = static_cast<int64_t>(s % 16) * spacing;
            const int64_t y = static_cast<int64_t>((s / 16) % 16) * spacing;
            const int64_t z = static_cast<int64_t>(s / 256) * spacing;
            for (uint32_t i = 0; i < perStack; ++i)
            {
                scene.push_back(makeCube(key, x, y, z, ext));
                key += 1;
            }
        }
        return scene;
    }

    std::vector<sgh::InstanceIn> pairedGridScene()
    {
        std::vector<sgh::InstanceIn> scene;
        uint64_t key = 1;
        for (int64_t z = 0; z < 4; ++z)
        {
            for (int64_t y = 0; y < 4; ++y)
            {
                for (int64_t x = 0; x < 4; ++x)
                {
                    scene.push_back(makeCube(key, x * 100, y * 100, z * 100, 10));
                    key += 1;
                    if ((x + y + z) % 2 == 0)
                    {
                        scene.push_back(makeCube(key, x * 100 + 2, y * 100 + 2, z * 100 + 2, 10));
                        key += 1;
                    }
                }
            }
        }
        return scene;
    }

    constexpr int64_t WORLD_EXTENT_QUANTA = int64_t{ 1 } << 30;

    std::vector<sgh::InstanceIn> skewedChainScene()
    {
        std::vector<sgh::InstanceIn> scene;
        int64_t x = 0;
        int64_t gap = 5;
        uint64_t key = 1;
        scene.push_back(makeBox(key, x, 0, 0, 0, 0, 0));
        while (x + gap <= WORLD_EXTENT_QUANTA)
        {
            x += gap;
            key += 1;
            scene.push_back(makeBox(key, x, 0, 0, 0, 0, 0));
            gap *= 3;
        }
        return scene;
    }

    std::vector<sgh::InstanceIn> shuffled(std::vector<sgh::InstanceIn> scene, uint64_t seed)
    {
        splitMix64 rng{ seed };
        for (size_t i = scene.size(); i > 1; --i)
        {
            const size_t j = static_cast<size_t>(rng.below(static_cast<int64_t>(i)));
            std::swap(scene[i - 1], scene[j]);
        }
        return scene;
    }

    std::vector<sgh::InstanceIn> translated(std::vector<sgh::InstanceIn> scene, int64_t dx, int64_t dy, int64_t dz)
    {
        const int64_t d[3] = { dx, dy, dz };
        for (sgh::InstanceIn& in : scene)
        {
            for (int a = 0; a < 3; ++a)
            {
                in.worldMin[a] += static_cast<double>(d[a]);
                in.worldMax[a] += static_cast<double>(d[a]);
            }
        }
        return scene;
    }

    std::vector<sgh::InstanceIn> genSmallScene()
    {
        const int n = *rc::gen::inRange(1, 301);
        const int64_t span = *rc::gen::inRange<int64_t>(8, 513);
        const int octaves = *rc::gen::inRange(1, 6);
        std::vector<sgh::InstanceIn> scene;
        scene.reserve(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i)
        {
            const uint64_t key = static_cast<uint64_t>(i) + 1;
            const bool duplicate = !scene.empty() && *rc::gen::inRange(0, 5) == 0;
            if (duplicate)
            {
                sgh::InstanceIn copy = scene.back();
                copy.key = key;
                scene.push_back(copy);
                continue;
            }
            const int octave = *rc::gen::inRange(0, octaves);
            const int64_t maxExt = int64_t{ 4 } << octave;
            const int64_t x = *rc::gen::inRange<int64_t>(0, span);
            const int64_t y = *rc::gen::inRange<int64_t>(0, span);
            const int64_t z = *rc::gen::inRange<int64_t>(0, span);
            const int64_t ex = *rc::gen::inRange<int64_t>(0, maxExt + 1);
            const int64_t ey = *rc::gen::inRange<int64_t>(0, maxExt + 1);
            const int64_t ez = *rc::gen::inRange<int64_t>(0, maxExt + 1);
            scene.push_back(makeBox(key, x, y, z, ex, ey, ez));
        }
        return scene;
    }

    std::vector<sgh::InstanceIn> genFractionalScene()
    {
        const int n = *rc::gen::inRange(1, 201);
        const int64_t span = *rc::gen::inRange<int64_t>(4, 400);
        const int64_t denominator = *rc::gen::element(int64_t{ 1 }, int64_t{ 3 }, int64_t{ 7 }, int64_t{ 64 }, int64_t{ 1000 });
        const int64_t shift = *rc::gen::inRange<int64_t>(-5000, 5001);
        std::vector<sgh::InstanceIn> scene;
        scene.reserve(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i)
        {
            const uint64_t key = (static_cast<uint64_t>(i) + 1) * 0x9e3779b97f4a7c15ull;
            const bool duplicate = !scene.empty() && *rc::gen::inRange(0, 6) == 0;
            if (duplicate)
            {
                sgh::InstanceIn copy = scene.back();
                copy.key = key;
                copy.cullFlags = *rc::gen::inRange<uint32_t>(0, 8);
                scene.push_back(copy);
                continue;
            }
            sgh::InstanceIn in;
            in.key = key;
            in.cullFlags = *rc::gen::inRange<uint32_t>(0, 8);
            for (int a = 0; a < 3; ++a)
            {
                const int64_t lo = *rc::gen::inRange<int64_t>(0, span * denominator);
                const int64_t ext = *rc::gen::inRange<int64_t>(0, 8 * denominator + 1);
                in.worldMin[a] = static_cast<double>(shift) + static_cast<double>(lo) / static_cast<double>(denominator);
                in.worldMax[a] = static_cast<double>(shift) + static_cast<double>(lo + ext) / static_cast<double>(denominator);
            }
            scene.push_back(in);
        }
        return scene;
    }

    uint64_t poolTotal(const sgh::RoundStats& rs)
    {
        return static_cast<uint64_t>(rs.mergedPool) + rs.unmergedPool;
    }

    std::string checkRoundRange(const sgh::LevelStats& lv, size_t begin, size_t end, const std::string& at)
    {
        for (size_t r = begin; r < end; ++r)
        {
            const sgh::RoundStats& rs = lv.roundStats[r];
            const uint64_t total = poolTotal(rs);
            const bool last = (r + 1 == end);
            if (!last)
            {
                if (rs.merges < 1)
                {
                    return std::format("zero-merge round {} is not the last round of its range{}", r, at);
                }
                const uint64_t removed = static_cast<uint64_t>(rs.merges) + rs.finalized;
                const uint64_t nextTotal = poolTotal(lv.roundStats[r + 1]);
                if (total != nextTotal + removed)
                {
                    return std::format("pool[{}]={} ({}g+{}s) - pool[{}]={} != merges {} + finalized {}{}",
                        r, total, rs.mergedPool, rs.unmergedPool, r + 1, nextTotal, rs.merges, rs.finalized, at);
                }
            }
            else
            {
                const uint64_t removed = static_cast<uint64_t>(rs.merges) + rs.finalized;
                if (rs.merges != 0 && total - removed > 1)
                {
                    return std::format("last exact round {} merged {} but left {} items{}", r, rs.merges, total - removed, at);
                }
            }
        }
        return {};
    }

    std::string statsViolation(const sgh::BuildResult& r)
    {
        if (!r.ok)
        {
            return "build failed: " + r.error;
        }
        if (r.contentHash != sgh::hashBytes(r.bytes))
        {
            return "contentHash != hashBytes(bytes)";
        }
        const sgh::BuildStats& s = r.stats;
        if (s.levels.size() != s.levelCount)
        {
            return "levels.size() != levelCount";
        }

        uint64_t members = 0;
        uint64_t groups = 0;
        for (size_t L = 0; L < s.levels.size(); ++L)
        {
            const sgh::LevelStats& lv = s.levels[L];
            const std::string at = std::format(" at level {} (exp {})", L, lv.exp);
            uint64_t levelGroups = 0;
            for (uint32_t k = 0; k <= sgh::GROUP_MAX; ++k)
            {
                members += static_cast<uint64_t>(k) * lv.fill[k];
                levelGroups += lv.fill[k];
            }
            if (lv.fill[0] != 0 || lv.fill[1] != 0)
            {
                return "group with fewer than 2 members" + at;
            }
            if (levelGroups != lv.groupCount)
            {
                return "sum of fill != groupCount" + at;
            }
            members += lv.leafCount;
            groups += lv.groupCount;

            if (!lv.roundStats.empty() && lv.roundStats.size() > poolTotal(lv.roundStats[0]))
            {
                return std::format("{} rounds exceed the initial pool size {}{}", lv.roundStats.size(), poolTotal(lv.roundStats[0]), at);
            }
            if (L == 0 && !lv.roundStats.empty() && lv.roundStats[0].mergedPool != 0)
            {
                return std::format("lowest level starts with {} merged items{}", lv.roundStats[0].mergedPool, at);
            }
            if (lv.groupAreaSum > lv.areaSum)
            {
                return std::format("groupAreaSum {} > areaSum {}{}", lv.groupAreaSum, lv.areaSum, at);
            }
            if ((lv.groupCount == 0) != (lv.groupAreaSum == 0.0))
            {
                return std::format("groupCount {} vs groupAreaSum {}: groups without area or area without groups{}", lv.groupCount, lv.groupAreaSum, at);
            }
            if (lv.mergeMs < 0.0)
            {
                return "negative mergeMs" + at;
            }

            for (size_t ri = 0; ri < lv.roundStats.size(); ++ri)
            {
                const sgh::RoundStats& rs = lv.roundStats[ri];
                const uint64_t total = poolTotal(rs);
                const std::string rat = std::format(" in round {}{}", ri, at);
                if (rs.maxBlockPop > total)
                {
                    return "maxBlockPop > pool size" + rat;
                }
                if (rs.aabbPasses > rs.aabbTests)
                {
                    return "aabbPasses > aabbTests" + rat;
                }
                if (rs.pairEvals > rs.aabbPasses)
                {
                    return "pairEvals > aabbPasses" + rat;
                }
                if (rs.finalized > rs.merges)
                {
                    return "finalized > merges" + rat;
                }
                if (2ull * rs.merges > total)
                {
                    return "more merges than disjoint pairs" + rat;
                }
                if (total < 2)
                {
                    return "exact round recorded with pool size < 2" + rat;
                }
                if (rs.blockCount < 1 || rs.blockCount > total)
                {
                    return "blockCount outside [1, pool size]" + rat;
                }
                if (rs.maxBlockPop < 1)
                {
                    return "maxBlockPop < 1" + rat;
                }
                if ((rs.merges == 0) != (rs.pairEvals == 0))
                {
                    return std::format("merges {} vs pairEvals {}: zero-merge round with allowed pairs or merge without allowed pair{}", rs.merges, rs.pairEvals, rat);
                }
            }

            const std::string v = checkRoundRange(lv, 0, lv.roundStats.size(), at);
            if (!v.empty())
            {
                return v;
            }
        }
        if (members != s.instanceCount)
        {
            return std::format("leaves + group members {} != instanceCount {}", members, s.instanceCount);
        }
        if (groups != s.groupCount)
        {
            return std::format("sum of level groupCount {} != groupCount {}", groups, s.groupCount);
        }
        return {};
    }

    std::string mergeStatsDifference(const sgh::BuildStats& a, const sgh::BuildStats& b)
    {
        if (a.levelCount != b.levelCount || a.instanceCount != b.instanceCount || a.groupCount != b.groupCount || a.levels.size() != b.levels.size())
        {
            return "build-level counts differ";
        }
        for (size_t L = 0; L < a.levels.size(); ++L)
        {
            const sgh::LevelStats& x = a.levels[L];
            const sgh::LevelStats& y = b.levels[L];
            const std::string at = std::format(" at level {}", L);
            if (x.exp != y.exp || x.groupCount != y.groupCount || x.leafCount != y.leafCount || x.roundStats.size() != y.roundStats.size()
                || x.areaSum != y.areaSum || x.groupAreaSum != y.groupAreaSum)
            {
                return "level counters differ" + at;
            }
            for (uint32_t k = 0; k <= sgh::GROUP_MAX; ++k)
            {
                if (x.fill[k] != y.fill[k])
                {
                    return std::format("fill[{}] differs{}", k, at);
                }
            }
            for (size_t r = 0; r < x.roundStats.size(); ++r)
            {
                const sgh::RoundStats& p = x.roundStats[r];
                const sgh::RoundStats& q = y.roundStats[r];
                if (p.mergedPool != q.mergedPool || p.unmergedPool != q.unmergedPool || p.blockCount != q.blockCount || p.maxBlockPop != q.maxBlockPop
                    || p.merges != q.merges || p.finalized != q.finalized || p.aabbTests != q.aabbTests || p.aabbPasses != q.aabbPasses || p.pairEvals != q.pairEvals)
                {
                    return std::format("roundStats[{}] differs{}", r, at);
                }
                if (p.rejectCount != q.rejectCount || p.rejectRatio != q.rejectRatio || p.rejectGrowth != q.rejectGrowth)
                {
                    return std::format("roundStats[{}] rejection counters differ (count {} vs {}, ratio {} vs {}, growth {} vs {}){}",
                        r, p.rejectCount, q.rejectCount, p.rejectRatio, q.rejectRatio, p.rejectGrowth, q.rejectGrowth, at);
                }
                for (uint32_t bin = 0; bin < sgh::GROWTH_BUCKETS; ++bin)
                {
                    if (p.growthHist[bin] != q.growthHist[bin] || p.growthHistKTested[bin] != q.growthHistKTested[bin])
                    {
                        return std::format("roundStats[{}] growth bin {} differs (all {} vs {}, k-tested {} vs {}){}",
                            r, bin, p.growthHist[bin], q.growthHist[bin], p.growthHistKTested[bin], q.growthHistKTested[bin], at);
                    }
                }
            }
        }
        return {};
    }

    recordedBuild expectCleanBuild(const std::string& sceneName, const std::vector<sgh::InstanceIn>& scene, const sgh::BuildParams& params)
    {
        recordedBuild b = buildRecorded(scene, params);
        const std::string where = sceneName + " [" + describe(params) + "]";
        if (b.assertCount != 0)
        {
            SGH_TEST_FAIL(std::format("{}: {} SGH_VERIFY failure(s), first: {}", where, b.assertCount, b.firstAssert));
        }
        const std::string violation = statsViolation(b.result);
        if (!violation.empty())
        {
            SGH_TEST_FAIL(where + ": " + violation);
        }
        return b;
    }

    sgh::BuildResult rcCleanBuild(const std::vector<sgh::InstanceIn>& scene, const sgh::BuildParams& params)
    {
        recordedBuild b = buildRecorded(scene, params);
        if (b.assertCount != 0)
        {
            RC_LOG() << describe(params) << " n=" << scene.size() << " SGH_VERIFY failures=" << b.assertCount << " first: " << b.firstAssert << "\n";
        }
        RC_ASSERT(b.assertCount == 0);
        const std::string violation = statsViolation(b.result);
        if (!violation.empty())
        {
            RC_LOG() << describe(params) << " n=" << scene.size() << " " << violation << "\n";
        }
        RC_ASSERT(violation.empty());
        return std::move(b.result);
    }

    void expectOneQuadGroup(const std::string& where, const sgh::BuildResult& r, bool withIsolated)
    {
        if (!r.ok || r.stats.levels.size() != 1)
        {
            SGH_TEST_FAIL(where + ": expected one level");
            return;
        }
        const sgh::LevelStats& lv = r.stats.levels[0];
        if (lv.exp != 4 || lv.groupCount != 1 || lv.fill[4] != 1 || lv.leafCount != (withIsolated ? 1u : 0u))
        {
            SGH_TEST_FAIL(std::format("{}: quad did not end as one group of 4 (exp {} groups {} fill4 {} leaves {})",
                where, lv.exp, lv.groupCount, lv.fill[4], lv.leafCount));
        }
        EXPECT_TRUE(lv.groupAreaSum > 0 && lv.groupAreaSum <= lv.areaSum);
        if (withIsolated)
        {
            EXPECT_TRUE(lv.groupAreaSum < lv.areaSum);
        }
    }

    bool benchEnabled()
    {
        char* value = nullptr;
        size_t length = 0;
        if (_dupenv_s(&value, &length, "SGH_BENCH") != 0 || value == nullptr)
        {
            return false;
        }
        const bool enabled = std::strcmp(value, "1") == 0;
        std::free(value);
        return enabled;
    }

    struct rejectionTotals
    {
        uint64_t aabbTests = 0;
        uint64_t aabbPasses = 0;
        uint64_t rejectCount = 0;
        uint64_t rejectRatio = 0;
        uint64_t rejectGrowth = 0;
        uint64_t pairEvals = 0;
        uint64_t growth[sgh::GROWTH_BUCKETS] = {};
        uint64_t growthK[sgh::GROWTH_BUCKETS] = {};

        void add(const sgh::RoundStats& rs)
        {
            aabbTests += rs.aabbTests;
            aabbPasses += rs.aabbPasses;
            rejectCount += rs.rejectCount;
            rejectRatio += rs.rejectRatio;
            rejectGrowth += rs.rejectGrowth;
            pairEvals += rs.pairEvals;
            for (uint32_t bin = 0; bin < sgh::GROWTH_BUCKETS; ++bin)
            {
                growth[bin] += rs.growthHist[bin];
                growthK[bin] += rs.growthHistKTested[bin];
            }
        }

        void add(const rejectionTotals& other)
        {
            aabbTests += other.aabbTests;
            aabbPasses += other.aabbPasses;
            rejectCount += other.rejectCount;
            rejectRatio += other.rejectRatio;
            rejectGrowth += other.rejectGrowth;
            pairEvals += other.pairEvals;
            for (uint32_t bin = 0; bin < sgh::GROWTH_BUCKETS; ++bin)
            {
                growth[bin] += other.growth[bin];
                growthK[bin] += other.growthK[bin];
            }
        }
    };

    std::string formatGrowthBins(const uint64_t (&bins)[sgh::GROWTH_BUCKETS])
    {
        std::string out;
        for (uint32_t bin = 0; bin < sgh::GROWTH_BUCKETS; ++bin)
        {
            out += std::format("{}{}", bin == 0 ? "" : " ", bins[bin]);
        }
        return out;
    }

    std::string formatRejections(const rejectionTotals& t)
    {
        return std::format("aabbPasses={} extentRejects={} rejectCount={} rejectRatio={} rejectGrowth={} growth=[{}] growthK=[{}]",
            t.aabbPasses, t.aabbTests - t.aabbPasses, t.rejectCount, t.rejectRatio, t.rejectGrowth, formatGrowthBins(t.growth), formatGrowthBins(t.growthK));
    }

    void printBench(const char* scene, size_t n, const sgh::BuildParams& params, const recordedBuild& b)
    {
        const std::string tag = std::format("[sgh-bench] scene={} n={} threads={} bvhWidth={}", scene, n, params.threadCount, params.bvhWidth);
        if (!b.result.ok)
        {
            std::printf("%s FAILED: %s\n", tag.c_str(), b.result.error.c_str());
            return;
        }
        rejectionTotals sceneTotals;
        uint64_t sceneLeaves = 0;
        for (size_t L = 0; L < b.result.stats.levels.size(); ++L)
        {
            const sgh::LevelStats& lv = b.result.stats.levels[L];
            uint32_t occMax = 0;
            uint64_t poolSum = 0;
            uint64_t blockSum = 0;
            rejectionTotals levelTotals;
            for (const sgh::RoundStats& rs : lv.roundStats)
            {
                occMax = (std::max)(occMax, rs.maxBlockPop);
                poolSum += poolTotal(rs);
                blockSum += rs.blockCount;
                levelTotals.add(rs);
            }
            sceneTotals.add(levelTotals);
            sceneLeaves += lv.leafCount;
            const uint64_t aabbTests = levelTotals.aabbTests;
            const uint64_t pairEvals = levelTotals.pairEvals;
            std::string fill;
            for (uint32_t k = 0; k <= sgh::GROUP_MAX; ++k)
            {
                if (lv.fill[k] != 0)
                {
                    fill += std::format("{}{}:{}", fill.empty() ? "" : " ", k, lv.fill[k]);
                }
            }
            const std::string occMean = blockSum > 0 ? std::format("{:.2f}", static_cast<double>(poolSum) / static_cast<double>(blockSum)) : std::string("-");
            const uint32_t poolGroups = lv.roundStats.empty() ? 0u : lv.roundStats[0].mergedPool;
            const uint32_t poolSingles = lv.roundStats.empty() ? 0u : lv.roundStats[0].unmergedPool;
            const std::string line = std::format("{} L={} exp={} pool={} groups + {} singles rounds={} occMax={} occMean={} aabbTests={} pairEvals={} groups={} leaves={} areaSum={:.0f} groupAreaSum={:.0f} mergeMs={:.3f} fill=[{}] {}",
                tag, L, lv.exp, poolGroups, poolSingles, lv.roundStats.size(), occMax, occMean, aabbTests, pairEvals, lv.groupCount, lv.leafCount, lv.areaSum, lv.groupAreaSum, lv.mergeMs, fill,
                formatRejections(levelTotals));
            std::printf("%s\n", line.c_str());
        }
        const sgh::BuildStats& st = b.result.stats;
        std::string nodeFill;
        for (uint32_t k = 0; k <= sgh::NODE_WIDTH; ++k)
        {
            if (st.nodeFill[k] != 0)
            {
                nodeFill += std::format("{}{}:{}", nodeFill.empty() ? "" : " ", k, st.nodeFill[k]);
            }
        }
        const std::string summary = std::format("{} build sweepMs={:.3f} bvhMs={:.3f} totalMs={:.3f} groups={} nodes={} hash={:016x} asserts={} leaves={} aabbTests={} pairEvals={} {} items={} nodeRounds={} treeDepth={} nodeFill=[{}] nodePassMs={:.3f}",
            tag, st.sweepMs, st.bvhMs, st.totalMs, st.groupCount, st.nodeCount, b.result.contentHash, b.assertCount,
            sceneLeaves, sceneTotals.aabbTests, sceneTotals.pairEvals, formatRejections(sceneTotals),
            static_cast<uint64_t>(st.groupCount) + sceneLeaves, st.nodeRounds, st.treeDepth, nodeFill, st.nodePassMs);
        std::printf("%s\n", summary.c_str());
    }

    struct kAlignment
    {
        uint32_t kNum;
        uint32_t kDen;
        uint32_t allowedBins;
    };

    constexpr kAlignment K_ALIGNMENTS[] = { { 2, 1, 2 }, { 3, 2, 1 }, { 3, 1, 4 } };

    sgh::BuildParams exactParamsK(uint32_t threads, const kAlignment& k)
    {
        sgh::BuildParams p = exactParams(threads, false);
        p.mergeKNum = k.kNum;
        p.mergeKDen = k.kDen;
        return p;
    }

    std::string rejectionViolation(const sgh::BuildStats& s, const kAlignment& k)
    {
        for (size_t L = 0; L < s.levels.size(); ++L)
        {
            const sgh::LevelStats& lv = s.levels[L];
            for (size_t r = 0; r < lv.roundStats.size(); ++r)
            {
                const sgh::RoundStats& rs = lv.roundStats[r];
                const std::string at = std::format(" in round {} at level {} (exp {}) k={}/{}", r, L, lv.exp, k.kNum, k.kDen);
                if (rs.aabbPasses != rs.rejectCount + rs.rejectRatio + rs.rejectGrowth + rs.pairEvals)
                {
                    return std::format("aabbPasses {} != rejectCount {} + rejectRatio {} + rejectGrowth {} + pairEvals {}{}",
                        rs.aabbPasses, rs.rejectCount, rs.rejectRatio, rs.rejectGrowth, rs.pairEvals, at);
                }
                uint64_t allSum = 0;
                uint64_t kTestedSum = 0;
                uint64_t kTestedBelowCutoff = 0;
                for (uint32_t bin = 0; bin < sgh::GROWTH_BUCKETS; ++bin)
                {
                    allSum += rs.growthHist[bin];
                    kTestedSum += rs.growthHistKTested[bin];
                    if (bin < k.allowedBins)
                    {
                        kTestedBelowCutoff += rs.growthHistKTested[bin];
                    }
                    if (rs.growthHistKTested[bin] > rs.growthHist[bin])
                    {
                        return std::format("growthHistKTested[{}] {} > growthHist[{}] {}{}", bin, rs.growthHistKTested[bin], bin, rs.growthHist[bin], at);
                    }
                    if (rs.growthHist[bin] % 2 != 0 || rs.growthHistKTested[bin] % 2 != 0)
                    {
                        return std::format("odd growth bin {} (all {}, k-tested {}){}", bin, rs.growthHist[bin], rs.growthHistKTested[bin], at);
                    }
                }
                if (allSum != rs.aabbPasses)
                {
                    return std::format("sum(growthHist) {} != aabbPasses {}{}", allSum, rs.aabbPasses, at);
                }
                if (kTestedSum != rs.rejectGrowth + rs.pairEvals)
                {
                    return std::format("sum(growthHistKTested) {} != rejectGrowth {} + pairEvals {}{}", kTestedSum, rs.rejectGrowth, rs.pairEvals, at);
                }
                if (kTestedBelowCutoff != rs.pairEvals)
                {
                    return std::format("growthHistKTested bins 0..{} sum {} != pairEvals {}{}", k.allowedBins - 1, kTestedBelowCutoff, rs.pairEvals, at);
                }
                if (rs.aabbPasses % 2 != 0 || rs.rejectCount % 2 != 0 || rs.rejectRatio % 2 != 0 || rs.rejectGrowth % 2 != 0 || rs.pairEvals % 2 != 0)
                {
                    return std::format("odd extent-passing counter (passes {} count {} ratio {} growth {} allowed {}){}",
                        rs.aabbPasses, rs.rejectCount, rs.rejectRatio, rs.rejectGrowth, rs.pairEvals, at);
                }
            }
        }
        return {};
    }

    constexpr float FLOAT_INF = std::numeric_limits<float>::infinity();
    constexpr uint32_t TABLE_END = sgh::HEADER_SIZE + sgh::SECTION_COUNT * sgh::SECTION_ENTRY_SIZE;

    float floatAtOrBelow(double v)
    {
        float f = static_cast<float>(v);
        if (static_cast<double>(f) > v)
        {
            f = std::nextafter(f, -FLOAT_INF);
        }
        return f;
    }

    float floatAtOrAbove(double v)
    {
        float f = static_cast<float>(v);
        if (static_cast<double>(f) < v)
        {
            f = std::nextafter(f, FLOAT_INF);
        }
        return f;
    }

    sgh::FloatBox emptyBox()
    {
        return sgh::FloatBox{ { FLOAT_INF, FLOAT_INF, FLOAT_INF }, { -FLOAT_INF, -FLOAT_INF, -FLOAT_INF } };
    }

    bool isEmptyBox(const sgh::FloatBox& b)
    {
        for (int a = 0; a < 3; ++a)
        {
            if (b.mn[a] != FLOAT_INF || b.mx[a] != -FLOAT_INF)
            {
                return false;
            }
        }
        return true;
    }

    bool sameBox(const sgh::FloatBox& x, const sgh::FloatBox& y)
    {
        for (int a = 0; a < 3; ++a)
        {
            if (!(x.mn[a] == y.mn[a]) || !(x.mx[a] == y.mx[a]))
            {
                return false;
            }
        }
        return true;
    }

    bool boxContains(const sgh::FloatBox& outer, const sgh::FloatBox& inner)
    {
        for (int a = 0; a < 3; ++a)
        {
            if (!(outer.mn[a] <= inner.mn[a]) || !(outer.mx[a] >= inner.mx[a]))
            {
                return false;
            }
        }
        return true;
    }

    sgh::FloatBox boxUnion(const sgh::FloatBox& x, const sgh::FloatBox& y)
    {
        sgh::FloatBox r;
        for (int a = 0; a < 3; ++a)
        {
            r.mn[a] = (std::min)(x.mn[a], y.mn[a]);
            r.mx[a] = (std::max)(x.mx[a], y.mx[a]);
        }
        return r;
    }

    sgh::FloatBox laneOf(const sgh::Node& node, uint32_t k)
    {
        return sgh::FloatBox{ { node.minX[k], node.minY[k], node.minZ[k] }, { node.maxX[k], node.maxY[k], node.maxZ[k] } };
    }

    void setLane(sgh::Node& node, uint32_t k, const sgh::FloatBox& b)
    {
        node.minX[k] = b.mn[0];
        node.minY[k] = b.mn[1];
        node.minZ[k] = b.mn[2];
        node.maxX[k] = b.mx[0];
        node.maxY[k] = b.mx[1];
        node.maxZ[k] = b.mx[2];
    }

    std::string boxText(const sgh::FloatBox& b)
    {
        return std::format("[{} {} {} .. {} {} {}]", b.mn[0], b.mn[1], b.mn[2], b.mx[0], b.mx[1], b.mx[2]);
    }

    bool isNodeChild(uint32_t ref)
    {
        return ref != sgh::CHILD_EMPTY && (ref & (sgh::CHILD_LEAF_BIT | sgh::CHILD_INST_BIT)) == 0;
    }

    bool childBoxOf(const sgh::File& f, uint32_t ref, uint32_t parent, sgh::FloatBox& out)
    {
        if (ref == sgh::CHILD_EMPTY)
        {
            return false;
        }
        if ((ref & sgh::CHILD_LEAF_BIT) != 0)
        {
            const uint32_t g = ref & ~sgh::CHILD_LEAF_BIT;
            if (g >= f.groupCount)
            {
                return false;
            }
            out = emptyBox();
            for (uint32_t s = f.groupSlotBegin[g]; s < f.groupSlotBegin[g + 1] && s < f.instanceCount; ++s)
            {
                out = boxUnion(out, f.instanceBoxes[s]);
            }
            return true;
        }
        if ((ref & sgh::CHILD_INST_BIT) != 0)
        {
            const uint32_t slot = ref & ~sgh::CHILD_INST_BIT;
            if (slot >= f.instanceCount || slot < f.groupSlotBegin.back())
            {
                return false;
            }
            out = f.instanceBoxes[slot];
            return true;
        }
        if (ref <= parent && parent != sgh::CHILD_EMPTY)
        {
            return false;
        }
        if (ref >= f.nodeCount)
        {
            return false;
        }
        out = emptyBox();
        const sgh::Node& child = f.nodes[ref];
        for (uint32_t k = 0; k < sgh::NODE_WIDTH; ++k)
        {
            if (child.childRef[k] != sgh::CHILD_EMPTY)
            {
                out = boxUnion(out, laneOf(child, k));
            }
        }
        return true;
    }

    std::string fileViolation(const sgh::File& f, const sgh::BuildResult& r, const std::vector<sgh::InstanceIn>& input, const sgh::BuildParams& p)
    {
        const sgh::BuildStats& s = r.stats;
        const uint32_t N = f.instanceCount;
        const uint32_t qs = p.quantShift;
        if (f.version != sgh::FILE_VERSION)
        {
            return std::format("version {} != {}", f.version, sgh::FILE_VERSION);
        }
        if (f.quantShift != qs)
        {
            return std::format("header quantShift {} != params {}", f.quantShift, qs);
        }
        if (f.instanceCount != s.instanceCount || f.groupCount != s.groupCount || f.nodeCount != s.nodeCount || f.levelCount != s.levelCount)
        {
            return std::format("header counts (inst {} groups {} nodes {} levels {}) differ from BuildStats ({} {} {} {})",
                f.instanceCount, f.groupCount, f.nodeCount, f.levelCount, s.instanceCount, s.groupCount, s.nodeCount, s.levelCount);
        }
        if (N != input.size())
        {
            return std::format("instanceCount {} != input size {}", N, input.size());
        }
        if (f.levelExp.size() != s.levels.size())
        {
            return "levelExp size differs from stats levels";
        }
        for (size_t L = 0; L < s.levels.size(); ++L)
        {
            if (f.levelExp[L] != s.levels[L].exp)
            {
                return std::format("levelExp[{}] {} != stats exp {}", L, f.levelExp[L], s.levels[L].exp);
            }
        }
        if (f.groupSlotBegin.size() != static_cast<size_t>(f.groupCount) + 1 || f.groupSlotBegin[0] != 0 || f.groupSlotBegin.back() > N)
        {
            return "group slot table malformed";
        }
        std::vector<uint32_t> fill(static_cast<size_t>(f.levelCount) * (sgh::GROUP_MAX + 1), 0);
        for (uint32_t g = 0; g < f.groupCount; ++g)
        {
            if (f.groupSlotBegin[g] >= f.groupSlotBegin[g + 1])
            {
                return std::format("group {} is empty", g);
            }
            const uint32_t size = f.groupSlotBegin[g + 1] - f.groupSlotBegin[g];
            if (size < 2 || size > sgh::GROUP_MAX)
            {
                return std::format("group {} has size {}", g, size);
            }
            if (f.groupLevel[g] >= f.levelCount)
            {
                return std::format("group {} level {} out of range", g, f.groupLevel[g]);
            }
            fill[static_cast<size_t>(f.groupLevel[g]) * (sgh::GROUP_MAX + 1) + size] += 1;
        }
        uint64_t leafTotal = 0;
        for (uint32_t L = 0; L < f.levelCount; ++L)
        {
            leafTotal += s.levels[L].leafCount;
            for (uint32_t k = 0; k <= sgh::GROUP_MAX; ++k)
            {
                if (fill[static_cast<size_t>(L) * (sgh::GROUP_MAX + 1) + k] != s.levels[L].fill[k])
                {
                    return std::format("decoded group sizes at level {} size {} differ from stats fill", L, k);
                }
            }
        }
        if (leafTotal != N - f.groupSlotBegin.back())
        {
            return std::format("leaf slots {} != stats leafCount sum {}", N - f.groupSlotBegin.back(), leafTotal);
        }

        std::unordered_map<uint64_t, size_t> inputOfKey;
        std::vector<uint64_t> sortedKeys;
        sortedKeys.reserve(input.size());
        for (size_t i = 0; i < input.size(); ++i)
        {
            inputOfKey[input[i].key] = i;
            sortedKeys.push_back(input[i].key);
        }
        std::sort(sortedKeys.begin(), sortedKeys.end());
        std::vector<uint8_t> inputSeen(input.size(), 0);
        for (uint32_t slot = 0; slot < N; ++slot)
        {
            const auto found = inputOfKey.find(f.slotKey[slot]);
            if (found == inputOfKey.end())
            {
                return std::format("slot {} key {} is not an input key", slot, f.slotKey[slot]);
            }
            if (inputSeen[found->second] != 0)
            {
                return std::format("input key {} appears in two slots", f.slotKey[slot]);
            }
            inputSeen[found->second] = 1;
            const sgh::InstanceIn& in = input[found->second];
            if (f.cullFlags[slot] != in.cullFlags)
            {
                return std::format("slot {} cull flags {} != input {}", slot, f.cullFlags[slot], in.cullFlags);
            }
            if (f.slotInstance[slot] >= N || sortedKeys[f.slotInstance[slot]] != f.slotKey[slot])
            {
                return std::format("slot {} SlotInstance {} does not map to its key", slot, f.slotInstance[slot]);
            }
            const sgh::FloatBox& box = f.instanceBoxes[slot];
            for (int a = 0; a < 3; ++a)
            {
                if (!(static_cast<double>(box.mn[a]) <= in.worldMin[a]) || !(static_cast<double>(box.mx[a]) >= in.worldMax[a]))
                {
                    return std::format("slot {} box {} does not contain the input doubles on axis {}", slot, boxText(box), a);
                }
                if (box.mn[a] != floatAtOrBelow(in.worldMin[a]) || box.mx[a] != floatAtOrAbove(in.worldMax[a]))
                {
                    return std::format("slot {} box {} is not the tightest outward rounding of the input on axis {}", slot, boxText(box), a);
                }
                const double qMin = std::ldexp(std::floor(std::ldexp(in.worldMin[a], static_cast<int>(qs))), -static_cast<int>(qs));
                const double qMax = std::ldexp(std::ceil(std::ldexp(in.worldMax[a], static_cast<int>(qs))), -static_cast<int>(qs));
                if (box.mn[a] < floatAtOrBelow(qMin) || box.mx[a] > floatAtOrAbove(qMax))
                {
                    return std::format("slot {} box {} exceeds its quantized-derived box on axis {}", slot, boxText(box), a);
                }
            }
        }
        if (f.keyToSlot.size() != N)
        {
            return "key table size != instanceCount";
        }
        for (uint32_t i = 0; i < N; ++i)
        {
            const sgh::KeySlot& ks = f.keyToSlot[i];
            if (ks.key != sortedKeys[i] || ks.slot >= N || f.slotKey[ks.slot] != ks.key || ks.zero != 0)
            {
                return std::format("key table entry {} is inconsistent", i);
            }
        }

        if (f.nodeCount > 0)
        {
            const sgh::Node& root = f.nodes[0];
            if (f.rootRef != 0)
            {
                return "rootRef is not node 0";
            }
            if (root.groupBegin[0] != 0 || root.groupBegin[sgh::NODE_WIDTH] != f.groupCount
                || root.leafBegin[0] != f.groupSlotBegin.back() || root.leafBegin[sgh::NODE_WIDTH] != N)
            {
                return "root node boundaries do not span [0, groupCount) and [chunkSlotCount, N)";
            }
        }
        for (uint32_t n = 0; n < f.nodeCount; ++n)
        {
            const sgh::Node& node = f.nodes[n];
            uint32_t filled = 0;
            for (uint32_t k = 0; k < sgh::NODE_WIDTH; ++k)
            {
                const uint32_t ref = node.childRef[k];
                const sgh::FloatBox lane = laneOf(node, k);
                if (ref == sgh::CHILD_EMPTY)
                {
                    if (!isEmptyBox(lane))
                    {
                        return std::format("node {} empty lane {} has box {}", n, k, boxText(lane));
                    }
                    continue;
                }
                filled += 1;
                sgh::FloatBox child;
                if (!childBoxOf(f, ref, n, child))
                {
                    return std::format("node {} lane {} child ref {} is invalid", n, k, ref);
                }
                if (!boxContains(lane, child))
                {
                    return std::format("node {} lane {} box {} does not contain its child {}", n, k, boxText(lane), boxText(child));
                }
                if (!sameBox(lane, child))
                {
                    return std::format("node {} lane {} box {} is not the tight union of its child {}", n, k, boxText(lane), boxText(child));
                }
            }
            if (filled < 2 || filled > p.bvhWidth)
            {
                return std::format("node {} has {} filled lanes, bvhWidth {}", n, filled, p.bvhWidth);
            }
        }

        if (N > 0)
        {
            sgh::FloatBox expectedRoot;
            if (!childBoxOf(f, f.rootRef, sgh::CHILD_EMPTY, expectedRoot))
            {
                return std::format("rootRef {} is invalid", f.rootRef);
            }
            for (uint32_t slot = 0; slot < N; ++slot)
            {
                if (!boxContains(f.rootBox, f.instanceBoxes[slot]))
                {
                    return std::format("root box {} does not contain slot {} box {}", boxText(f.rootBox), slot, boxText(f.instanceBoxes[slot]));
                }
            }
            if (!sameBox(f.rootBox, expectedRoot))
            {
                return std::format("root box {} is not the tight union {}", boxText(f.rootBox), boxText(expectedRoot));
            }
        }
        return {};
    }

    struct planeSet
    {
        sgh::Plane planes[6] = {};
    };

    struct sceneBounds
    {
        double lo[3] = { 0.0, 0.0, 0.0 };
        double hi[3] = { 1.0, 1.0, 1.0 };
    };

    sceneBounds boundsOf(const std::vector<sgh::InstanceIn>& scene)
    {
        sceneBounds b;
        if (scene.empty())
        {
            return b;
        }
        for (int a = 0; a < 3; ++a)
        {
            b.lo[a] = scene[0].worldMin[a];
            b.hi[a] = scene[0].worldMax[a];
        }
        for (const sgh::InstanceIn& in : scene)
        {
            for (int a = 0; a < 3; ++a)
            {
                b.lo[a] = (std::min)(b.lo[a], in.worldMin[a]);
                b.hi[a] = (std::max)(b.hi[a], in.worldMax[a]);
            }
        }
        return b;
    }

    double dot3(const double x[3], const double y[3])
    {
        return x[0] * y[0] + x[1] * y[1] + x[2] * y[2];
    }

    void normalize3(double v[3])
    {
        const double len = std::sqrt(dot3(v, v));
        if (len > 0.0)
        {
            for (int a = 0; a < 3; ++a)
            {
                v[a] /= len;
            }
        }
    }

    void cross3(const double x[3], const double y[3], double out[3])
    {
        out[0] = x[1] * y[2] - x[2] * y[1];
        out[1] = x[2] * y[0] - x[0] * y[2];
        out[2] = x[0] * y[1] - x[1] * y[0];
    }

    sgh::Plane planeFrom(const double n[3], double d)
    {
        sgh::Plane p;
        p.nx = static_cast<float>(n[0]);
        p.ny = static_cast<float>(n[1]);
        p.nz = static_cast<float>(n[2]);
        p.d = static_cast<float>(d);
        return p;
    }

    planeSet cameraFrustum(const double eye[3], const double dir[3], double fovY, double aspect, double nearDist, double farDist)
    {
        double f[3] = { dir[0], dir[1], dir[2] };
        normalize3(f);
        double upRef[3] = { 0.0, 1.0, 0.0 };
        if (std::abs(f[1]) > 0.99)
        {
            upRef[0] = 1.0;
            upRef[1] = 0.0;
        }
        double r[3] = {};
        cross3(f, upRef, r);
        normalize3(r);
        double u[3] = {};
        cross3(r, f, u);
        const double ty = std::tan(fovY * 0.5);
        const double tx = ty * aspect;
        const double fe = dot3(f, eye);

        planeSet ps;
        const double negF[3] = { -f[0], -f[1], -f[2] };
        ps.planes[0] = planeFrom(f, -(fe + nearDist));
        ps.planes[1] = planeFrom(negF, fe + farDist);
        const double sides[4][3] = {
            { r[0] + f[0] * tx, r[1] + f[1] * tx, r[2] + f[2] * tx },
            { -r[0] + f[0] * tx, -r[1] + f[1] * tx, -r[2] + f[2] * tx },
            { u[0] + f[0] * ty, u[1] + f[1] * ty, u[2] + f[2] * ty },
            { -u[0] + f[0] * ty, -u[1] + f[1] * ty, -u[2] + f[2] * ty },
        };
        for (int i = 0; i < 4; ++i)
        {
            ps.planes[2 + i] = planeFrom(sides[i], -dot3(sides[i], eye));
        }
        return ps;
    }

    double spanOf(const sceneBounds& b)
    {
        double span = 1.0;
        for (int a = 0; a < 3; ++a)
        {
            span = (std::max)(span, b.hi[a] - b.lo[a]);
        }
        return span;
    }

    planeSet randomCameraFrustum(splitMix64& rng, const sceneBounds& b)
    {
        const double span = spanOf(b);
        double eye[3] = {};
        for (int a = 0; a < 3; ++a)
        {
            eye[a] = b.lo[a] - 0.25 * span + rng.unit() * (b.hi[a] - b.lo[a] + 0.5 * span);
        }
        double dir[3] = { 0.0, 0.0, 1.0 };
        if (rng.below(4) == 0)
        {
            for (int a = 0; a < 3; ++a)
            {
                dir[a] = 0.5 * (b.lo[a] + b.hi[a]) - eye[a];
            }
        }
        else
        {
            for (int a = 0; a < 3; ++a)
            {
                dir[a] = 2.0 * rng.unit() - 1.0;
            }
        }
        if (dot3(dir, dir) < 1e-6)
        {
            dir[0] = 0.0;
            dir[1] = 0.0;
            dir[2] = 1.0;
        }
        const double fovY = 0.35 + rng.unit() * 1.75;
        const double aspect = 0.5 + rng.unit() * 2.0;
        const double nearDist = 0.05 + rng.unit() * span * 0.1;
        const double farDist = nearDist + 1.0 + rng.unit() * span * 2.0;
        return cameraFrustum(eye, dir, fovY, aspect, nearDist, farDist);
    }

    planeSet randomHalfSpaces(splitMix64& rng, const sceneBounds& b)
    {
        const double span = spanOf(b);
        planeSet ps;
        for (int i = 0; i < 6; ++i)
        {
            double n[3] = {};
            double p[3] = {};
            for (int a = 0; a < 3; ++a)
            {
                n[a] = rng.below(3) == 0 ? 0.0 : 2.0 * rng.unit() - 1.0;
                p[a] = b.lo[a] + rng.unit() * (b.hi[a] - b.lo[a]);
            }
            const double d = -dot3(n, p) + (rng.unit() - 0.3) * span * 0.5;
            ps.planes[i] = planeFrom(n, d);
        }
        return ps;
    }

    planeSet uniformPlanes(float d)
    {
        planeSet ps;
        for (sgh::Plane& p : ps.planes)
        {
            p.nx = 0.0f;
            p.ny = 0.0f;
            p.nz = 0.0f;
            p.d = d;
        }
        return ps;
    }

    planeSet boxPlanes(const double lo[3], const double hi[3])
    {
        planeSet ps;
        for (int a = 0; a < 3; ++a)
        {
            double n[3] = { 0.0, 0.0, 0.0 };
            n[a] = 1.0;
            ps.planes[2 * a] = planeFrom(n, -lo[a]);
            n[a] = -1.0;
            ps.planes[2 * a + 1] = planeFrom(n, hi[a]);
        }
        return ps;
    }

    std::vector<planeSet> planeSetsFor(const std::vector<sgh::InstanceIn>& scene, uint32_t cameras, uint32_t halfSpaces, uint64_t seed)
    {
        const sceneBounds b = boundsOf(scene);
        splitMix64 rng{ seed };
        std::vector<planeSet> sets;
        sets.push_back(uniformPlanes(1.0f));
        sets.push_back(uniformPlanes(-1.0f));
        sets.push_back(boxPlanes(b.lo, b.hi));
        double mid[3] = {};
        for (int a = 0; a < 3; ++a)
        {
            mid[a] = 0.5 * (b.lo[a] + b.hi[a]);
        }
        sets.push_back(boxPlanes(b.lo, mid));
        sets.push_back(boxPlanes(mid, b.hi));
        for (uint32_t i = 0; i < cameras; ++i)
        {
            sets.push_back(randomCameraFrustum(rng, b));
        }
        for (uint32_t i = 0; i < halfSpaces; ++i)
        {
            sets.push_back(randomHalfSpaces(rng, b));
        }
        return sets;
    }

    bool slotOutside(const sgh::FloatBox& box, const sgh::Plane (&planes)[6])
    {
        for (const sgh::Plane& plane : planes)
        {
            const float px = plane.nx >= 0.0f ? box.mx[0] : box.mn[0];
            const float py = plane.ny >= 0.0f ? box.mx[1] : box.mn[1];
            const float pz = plane.nz >= 0.0f ? box.mx[2] : box.mn[2];
            float t = plane.nx * px;
            t = t + plane.ny * py;
            t = t + plane.nz * pz;
            t = t + plane.d;
            if (!(t >= 0.0f))
            {
                return true;
            }
        }
        return false;
    }

    std::string rangeViolation(const std::vector<sgh::IndexRange>& ranges, uint32_t lo, uint32_t hi)
    {
        for (size_t i = 0; i < ranges.size(); ++i)
        {
            if (ranges[i].begin >= ranges[i].end)
            {
                return std::format("range {} [{}, {}) is empty or inverted", i, ranges[i].begin, ranges[i].end);
            }
            if (ranges[i].begin < lo || ranges[i].end > hi)
            {
                return std::format("range {} [{}, {}) lies outside [{}, {}]", i, ranges[i].begin, ranges[i].end, lo, hi);
            }
            if (i > 0 && ranges[i - 1].end >= ranges[i].begin)
            {
                return std::format("ranges {} and {} are not strictly ascending and coalesced", i - 1, i);
            }
        }
        return {};
    }

    std::string emittedSlots(const sgh::File& f, const sgh::CullResult& c, std::vector<uint8_t>& emitted)
    {
        emitted.assign(f.instanceCount, 0);
        if (f.groupSlotBegin.size() != static_cast<size_t>(f.groupCount) + 1)
        {
            return "group slot table size mismatch";
        }
        for (const sgh::IndexRange& r : c.groupRanges)
        {
            if (r.begin >= r.end || r.end > f.groupCount)
            {
                return "group range out of bounds";
            }
            for (uint32_t s = f.groupSlotBegin[r.begin]; s < f.groupSlotBegin[r.end]; ++s)
            {
                if (s >= f.instanceCount || emitted[s] != 0)
                {
                    return std::format("group slot {} out of range or emitted twice", s);
                }
                emitted[s] = 1;
            }
        }
        for (const sgh::IndexRange& r : c.leafRanges)
        {
            if (r.begin >= r.end || r.begin < f.groupSlotBegin.back() || r.end > f.instanceCount)
            {
                return "leaf range out of bounds";
            }
            for (uint32_t s = r.begin; s < r.end; ++s)
            {
                if (emitted[s] != 0)
                {
                    return std::format("leaf slot {} emitted twice", s);
                }
                emitted[s] = 1;
            }
        }
        return {};
    }

    struct cullTally
    {
        uint64_t frustums = 0;
        uint64_t survivors = 0;
        uint64_t emitted = 0;
        uint64_t falsePositives = 0;
        uint64_t falseNegatives = 0;
        uint32_t maxStackDepth = 0;
    };

    uint64_t stackBoundOf(const sgh::File& f)
    {
        return static_cast<uint64_t>(sgh::NODE_WIDTH - 1) * f.maxDepth + 1;
    }

    std::string stackBoundViolation(const sgh::File& f, const sgh::CullResult& c)
    {
        if (c.maxStackDepth > stackBoundOf(f))
        {
            return std::format("maxStackDepth {} exceeds 7 * maxDepth {} + 1", c.maxStackDepth, f.maxDepth);
        }
        return {};
    }

    std::string tallyCull(const sgh::File& f, const sgh::Plane (&planes)[6], const sgh::CullResult& c, cullTally& t)
    {
        if (!c.ok)
        {
            return "cull failed: " + c.error;
        }
        std::string v = rangeViolation(c.groupRanges, 0, f.groupCount);
        if (!v.empty())
        {
            return "group ranges: " + v;
        }
        v = rangeViolation(c.leafRanges, f.groupSlotBegin.back(), f.instanceCount);
        if (!v.empty())
        {
            return "leaf ranges: " + v;
        }
        std::vector<uint8_t> emitted;
        v = emittedSlots(f, c, emitted);
        if (!v.empty())
        {
            return v;
        }
        t.frustums += 1;
        t.maxStackDepth = (std::max)(t.maxStackDepth, c.maxStackDepth);
        std::string firstMiss;
        for (uint32_t s = 0; s < f.instanceCount; ++s)
        {
            const bool inside = !slotOutside(f.instanceBoxes[s], planes);
            const bool out = emitted[s] != 0;
            if (inside)
            {
                t.survivors += 1;
            }
            if (out)
            {
                t.emitted += 1;
            }
            if (inside && !out)
            {
                t.falseNegatives += 1;
                if (firstMiss.empty())
                {
                    firstMiss = std::format("slot {} box {} survives brute force but was not emitted", s, boxText(f.instanceBoxes[s]));
                }
            }
            if (!inside && out)
            {
                t.falsePositives += 1;
            }
        }
        return firstMiss;
    }

    bool sameRanges(const std::vector<sgh::IndexRange>& x, const std::vector<sgh::IndexRange>& y)
    {
        if (x.size() != y.size())
        {
            return false;
        }
        for (size_t i = 0; i < x.size(); ++i)
        {
            if (x[i].begin != y[i].begin || x[i].end != y[i].end)
            {
                return false;
            }
        }
        return true;
    }

    bool sameCull(const sgh::CullResult& x, const sgh::CullResult& y)
    {
        return x.ok == y.ok && x.nodesTested == y.nodesTested && sameRanges(x.groupRanges, y.groupRanges) && sameRanges(x.leafRanges, y.leafRanges);
    }

    std::string raisedPlaneViolation(const sgh::File& f, const planeSet& base, uint32_t planeIndex, float delta, sgh::CullPath path)
    {
        planeSet raised = base;
        for (uint32_t i = 0; i < 6; ++i)
        {
            if (planeIndex >= 6 || planeIndex == i)
            {
                raised.planes[i].d = raised.planes[i].d + delta;
            }
        }
        const sgh::CullResult a = sgh::cullFrustum(f, base.planes, path);
        const sgh::CullResult b = sgh::cullFrustum(f, raised.planes, path);
        if (!a.ok || !b.ok)
        {
            return "cull failed: " + a.error + b.error;
        }
        std::vector<uint8_t> ea;
        std::vector<uint8_t> eb;
        std::string v = emittedSlots(f, a, ea);
        if (v.empty())
        {
            v = emittedSlots(f, b, eb);
        }
        if (!v.empty())
        {
            return v;
        }
        for (uint32_t s = 0; s < f.instanceCount; ++s)
        {
            if (ea[s] != 0 && eb[s] == 0)
            {
                return std::format("raising plane {} by {} removed slot {}", planeIndex, delta, s);
            }
        }
        return {};
    }

    void printTally(const std::string& scene, const sgh::File& f, const sgh::BuildParams& p, const char* path, const cullTally& t)
    {
        const double rate = t.emitted > 0 ? static_cast<double>(t.falsePositives) / static_cast<double>(t.emitted) : 0.0;
        const double perFrustum = t.frustums > 0 ? static_cast<double>(t.falsePositives) / static_cast<double>(t.frustums) : 0.0;
        const std::string line = std::format("[sgh-cull] scene={} n={} bvhWidth={} path={} frustums={} survivors={} emitted={} falsePositives={} fpRate={:.4f} fpPerFrustum={:.2f} falseNegatives={} maxDepth={} maxStackDepth={} stackBound={}",
            scene, f.instanceCount, p.bvhWidth, path, t.frustums, t.survivors, t.emitted, t.falsePositives, rate, perFrustum, t.falseNegatives, f.maxDepth, t.maxStackDepth, stackBoundOf(f));
        std::printf("%s\n", line.c_str());
    }

    void runCullSuite(const std::string& sceneName, const std::vector<sgh::InstanceIn>& scene, const sgh::BuildParams& params, uint32_t cameras, uint32_t halfSpaces, uint64_t seed)
    {
        const recordedBuild b = expectCleanBuild(sceneName, scene, params);
        if (!b.result.ok)
        {
            return;
        }
        const recordedRead rd = readRecorded(b.result.bytes);
        if (!rd.result.ok || rd.assertCount != 0)
        {
            SGH_TEST_FAIL(std::format("{}: readFile ok={} error='{}' asserts={}", sceneName, rd.result.ok, rd.result.error, rd.assertCount));
            return;
        }
        const sgh::File& file = rd.result.file;
        const std::string fv = fileViolation(file, b.result, scene, params);
        if (!fv.empty())
        {
            SGH_TEST_FAIL(sceneName + ": " + fv);
        }

        const std::vector<planeSet> sets = planeSetsFor(scene, cameras, halfSpaces, seed);
        const bool avx2 = sgh::cpuHasAvx2();
        cullTally scalarTally;
        cullTally avxTally;
        const assertRecorder recorder;
        for (size_t i = 0; i < sets.size(); ++i)
        {
            const planeSet& ps = sets[i];
            const sgh::CullResult cs = sgh::cullFrustum(file, ps.planes, sgh::CullPath::Scalar);
            const std::string scalarError = tallyCull(file, ps.planes, cs, scalarTally);
            if (!scalarError.empty())
            {
                SGH_TEST_FAIL(std::format("{} [{}] frustum {} scalar: {}", sceneName, describe(params), i, scalarError));
            }
            const std::string scalarStack = stackBoundViolation(file, cs);
            if (!scalarStack.empty())
            {
                SGH_TEST_FAIL(std::format("{} [{}] frustum {} scalar: {}", sceneName, describe(params), i, scalarStack));
            }
            const sgh::CullResult cauto = sgh::cullFrustum(file, ps.planes, sgh::CullPath::Auto);
            if (avx2)
            {
                const sgh::CullResult ca = sgh::cullFrustum(file, ps.planes, sgh::CullPath::Avx2);
                const std::string avxError = tallyCull(file, ps.planes, ca, avxTally);
                if (!avxError.empty())
                {
                    SGH_TEST_FAIL(std::format("{} [{}] frustum {} avx2: {}", sceneName, describe(params), i, avxError));
                }
                const std::string avxStack = stackBoundViolation(file, ca);
                if (!avxStack.empty())
                {
                    SGH_TEST_FAIL(std::format("{} [{}] frustum {} avx2: {}", sceneName, describe(params), i, avxStack));
                }
                if (!sameCull(cs, ca))
                {
                    SGH_TEST_FAIL(std::format("{} [{}] frustum {}: Scalar and Avx2 cull results differ", sceneName, describe(params), i));
                }
                if (!sameCull(cauto, ca))
                {
                    SGH_TEST_FAIL(std::format("{} frustum {}: Auto differs from Avx2 on an AVX2 CPU", sceneName, i));
                }
            }
            else if (!sameCull(cauto, cs))
            {
                SGH_TEST_FAIL(std::format("{} frustum {}: Auto differs from Scalar on a CPU without AVX2", sceneName, i));
            }
            for (uint32_t planeIndex = 0; planeIndex <= 6; ++planeIndex)
            {
                const float delta = (planeIndex % 2 == 0) ? 0.5f : 37.0f;
                const std::string raised = raisedPlaneViolation(file, ps, planeIndex, delta, sgh::CullPath::Scalar);
                if (!raised.empty())
                {
                    SGH_TEST_FAIL(std::format("{} frustum {}: {}", sceneName, i, raised));
                }
            }
        }
        if (recorder.count() != 0)
        {
            SGH_TEST_FAIL(std::format("{}: {} SGH_VERIFY failure(s) while culling, first: {}", sceneName, recorder.count(), recorder.first()));
        }
        EXPECT_EQ(scalarTally.falseNegatives, uint64_t{ 0 });
        EXPECT_EQ(avxTally.falseNegatives, uint64_t{ 0 });
        EXPECT_TRUE(scalarTally.maxStackDepth <= stackBoundOf(file));
        EXPECT_TRUE(avxTally.maxStackDepth <= stackBoundOf(file));
        printTally(sceneName, file, params, "scalar", scalarTally);
        if (avx2)
        {
            printTally(sceneName, file, params, "avx2", avxTally);
        }
    }

    template <typename T>
    void appendValue(std::vector<uint8_t>& out, const T& v)
    {
        const size_t o = out.size();
        out.resize(o + sizeof(T));
        std::memcpy(out.data() + o, &v, sizeof(T));
    }

    template <typename T>
    std::vector<uint8_t> rawBytes(const std::vector<T>& values)
    {
        std::vector<uint8_t> out(values.size() * sizeof(T));
        if (!out.empty())
        {
            std::memcpy(out.data(), values.data(), out.size());
        }
        return out;
    }

    uint32_t referenceCrc32(const uint8_t* data, size_t size)
    {
        uint32_t crc = 0xFFFFFFFFu;
        for (size_t i = 0; i < size; ++i)
        {
            crc ^= static_cast<uint32_t>(data[i]);
            for (int b = 0; b < 8; ++b)
            {
                const uint32_t mask = 0u - (crc & 1u);
                crc = (crc >> 1) ^ (0xEDB88320u & mask);
            }
        }
        return crc ^ 0xFFFFFFFFu;
    }

    uint32_t expectedAlignment(uint32_t section)
    {
        return section == static_cast<uint32_t>(sgh::SectionId::Nodes) ? 64u : 16u;
    }

    constexpr size_t SECTION_ELEMENT_SIZE[sgh::SECTION_COUNT] = {
        sizeof(sgh::Node), sizeof(sgh::FloatBox), sizeof(uint32_t), sizeof(uint32_t), sizeof(uint32_t),
        sizeof(uint32_t), sizeof(uint32_t), sizeof(uint64_t), sizeof(sgh::KeySlot)
    };

    constexpr size_t HEADER_VERSION_AT = 4;
    constexpr size_t HEADER_QUANT_SHIFT_AT = 20;
    constexpr size_t HEADER_LEVEL_COUNT_AT = 48;
    constexpr size_t HEADER_INSTANCE_COUNT_AT = 52;
    constexpr size_t HEADER_GROUP_COUNT_AT = 56;
    constexpr size_t HEADER_NODE_COUNT_AT = 60;
    constexpr size_t HEADER_MAX_DEPTH_AT = 68;
    constexpr size_t HEADER_SECTION_COUNT_AT = 96;
    constexpr size_t HEADER_CRC_AT = 100;
    static_assert(HEADER_CRC_AT + sizeof(uint32_t) == sgh::HEADER_SIZE);
    static_assert(HEADER_SECTION_COUNT_AT + sizeof(uint32_t) == HEADER_CRC_AT);
    static_assert(HEADER_MAX_DEPTH_AT + sizeof(uint32_t) + sizeof(sgh::FloatBox) == HEADER_SECTION_COUNT_AT);

    void rewriteHeaderCrc(std::vector<uint8_t>& bytes)
    {
        if (bytes.size() < TABLE_END)
        {
            SGH_TEST_FAIL(std::format("rewriteHeaderCrc on a {}-byte buffer, shorter than the header and table", bytes.size()));
            return;
        }
        std::vector<uint8_t> covered(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(HEADER_CRC_AT));
        covered.insert(covered.end(), bytes.begin() + static_cast<std::ptrdiff_t>(sgh::HEADER_SIZE), bytes.begin() + static_cast<std::ptrdiff_t>(TABLE_END));
        const uint32_t crc = referenceCrc32(covered.data(), covered.size());
        std::memcpy(bytes.data() + HEADER_CRC_AT, &crc, sizeof(crc));
    }

    uint32_t u32At(const std::vector<uint8_t>& bytes, size_t offset)
    {
        uint32_t v = 0;
        std::memcpy(&v, bytes.data() + offset, sizeof(v));
        return v;
    }

    std::vector<uint8_t> encodeFile(const sgh::File& f)
    {
        std::vector<uint8_t> out;
        appendValue<uint8_t>(out, 'S');
        appendValue<uint8_t>(out, 'G');
        appendValue<uint8_t>(out, 'H');
        appendValue<uint8_t>(out, 0);
        appendValue<uint32_t>(out, f.version);
        appendValue<uint64_t>(out, f.configHash);
        appendValue<uint32_t>(out, f.levelId);
        appendValue<uint32_t>(out, f.quantShift);
        for (int a = 0; a < 3; ++a)
        {
            appendValue<int64_t>(out, f.origin[a]);
        }
        appendValue<uint32_t>(out, f.levelCount);
        appendValue<uint32_t>(out, f.instanceCount);
        appendValue<uint32_t>(out, f.groupCount);
        appendValue<uint32_t>(out, f.nodeCount);
        appendValue<uint32_t>(out, f.rootRef);
        appendValue<uint32_t>(out, f.maxDepth);
        appendValue<sgh::FloatBox>(out, f.rootBox);
        appendValue<uint32_t>(out, sgh::SECTION_COUNT);
        appendValue<uint32_t>(out, 0u);
        const size_t tableAt = out.size();
        out.resize(tableAt + static_cast<size_t>(sgh::SECTION_COUNT) * sgh::SECTION_ENTRY_SIZE, 0);

        const std::vector<uint8_t> payload[sgh::SECTION_COUNT] = {
            rawBytes(f.nodes), rawBytes(f.instanceBoxes), rawBytes(f.cullFlags), rawBytes(f.groupSlotBegin), rawBytes(f.levelExp),
            rawBytes(f.groupLevel), rawBytes(f.slotInstance), rawBytes(f.slotKey), rawBytes(f.keyToSlot)
        };
        for (uint32_t i = 0; i < sgh::SECTION_COUNT; ++i)
        {
            sgh::SectionEntry entry;
            entry.alignment = expectedAlignment(i);
            while (out.size() % entry.alignment != 0)
            {
                out.push_back(0);
            }
            entry.offset = static_cast<uint64_t>(out.size());
            entry.size = static_cast<uint64_t>(payload[i].size());
            entry.crc = referenceCrc32(payload[i].data(), payload[i].size());
            out.insert(out.end(), payload[i].begin(), payload[i].end());
            std::memcpy(out.data() + tableAt + static_cast<size_t>(i) * sgh::SECTION_ENTRY_SIZE, &entry, sizeof(entry));
        }
        rewriteHeaderCrc(out);
        return out;
    }

    sgh::SectionEntry entryAt(const std::vector<uint8_t>& bytes, uint32_t i)
    {
        sgh::SectionEntry e;
        std::memcpy(&e, bytes.data() + sgh::HEADER_SIZE + static_cast<size_t>(i) * sgh::SECTION_ENTRY_SIZE, sizeof(e));
        return e;
    }

    void putEntry(std::vector<uint8_t>& bytes, uint32_t i, const sgh::SectionEntry& e)
    {
        std::memcpy(bytes.data() + sgh::HEADER_SIZE + static_cast<size_t>(i) * sgh::SECTION_ENTRY_SIZE, &e, sizeof(e));
    }

    void putU32(std::vector<uint8_t>& bytes, size_t offset, uint32_t v)
    {
        std::memcpy(bytes.data() + offset, &v, sizeof(v));
    }

    void expectRejected(const std::string& name, const std::vector<uint8_t>& bytes)
    {
        const recordedRead r = readRecorded(bytes);
        if (r.result.ok)
        {
            SGH_TEST_FAIL(name + ": readFile accepted the file");
        }
        if (!r.result.ok && r.result.error.empty())
        {
            SGH_TEST_FAIL(name + ": rejected without an error message");
        }
        if (r.assertCount != 0)
        {
            SGH_TEST_FAIL(std::format("{}: {} SGH_VERIFY failure(s), first: {}", name, r.assertCount, r.firstAssert));
        }
    }

    void expectRejectedWith(const std::string& name, const std::vector<uint8_t>& bytes, const std::string& expectedError)
    {
        const recordedRead r = readRecorded(bytes);
        if (r.result.ok)
        {
            SGH_TEST_FAIL(std::format("{}: readFile accepted the file, expected '{}'", name, expectedError));
        }
        else if (r.result.error != expectedError)
        {
            SGH_TEST_FAIL(std::format("{}: rejected with '{}', expected '{}'", name, r.result.error, expectedError));
        }
        if (r.assertCount != 0)
        {
            SGH_TEST_FAIL(std::format("{}: {} SGH_VERIFY failure(s), first: {}", name, r.assertCount, r.firstAssert));
        }
    }

    std::vector<uint8_t> withU32(const std::vector<uint8_t>& bytes, size_t offset, uint32_t v)
    {
        std::vector<uint8_t> m = bytes;
        putU32(m, offset, v);
        rewriteHeaderCrc(m);
        return m;
    }

    std::vector<uint8_t> withEntry(const std::vector<uint8_t>& bytes, uint32_t i, const sgh::SectionEntry& e)
    {
        std::vector<uint8_t> m = bytes;
        putEntry(m, i, e);
        rewriteHeaderCrc(m);
        return m;
    }

    std::string sectionSizeError(uint32_t i, uint64_t size)
    {
        return std::format("section {} has unexpected size {}", i, size);
    }

    std::string laneError(uint32_t n, uint32_t k, const char* what)
    {
        return std::format("node {} lane {} {}", n, k, what);
    }

    std::string instanceBoxError(uint32_t slot)
    {
        return std::format("instance box {} is non-finite or inverted", slot);
    }

    constexpr const char* RANGES_MISMATCH = "ranges do not match its child";
    constexpr const char* NOT_MONOTONIC = "boundaries are not monotonic";
    constexpr const char* LANE_BOX_BAD = "has a non-finite or inverted box";
    constexpr const char* EMPTY_LANE_BOX = "is empty without an inverted box";
    constexpr const char* ROOT_BOX_BAD = "root box is non-finite or inverted";
    constexpr const char* ROOT_BOX_NOT_UNION = "header rootBox is not the union of the root's content";
    constexpr const char* ROOT_REF_NOT_NODE0 = "root ref must be node 0 when nodes exist";
    constexpr const char* ROOT_REF_INVALID = "root ref is not a valid group or instance";
    constexpr const char* ROOT_SPAN_BAD = "root node boundaries do not span every group and leaf slot";
    constexpr const char* DEPTH_EXCEEDS_NODES = "header maxDepth exceeds node count";
    constexpr const char* DEPTH_MISMATCH = "header maxDepth does not match the tree";
    constexpr const char* HEADER_CRC_BAD = "header crc mismatch";
    constexpr const char* QUANT_SHIFT_BAD = "header quantShift exceeds 16";
    constexpr const char* STACK_BOUND_EXCEEDED = "traversal stack exceeds the header depth bound";

    std::string invalidRefError(uint32_t n, uint32_t k, uint32_t ref)
    {
        return std::format("node {} lane {} has an invalid child ref {}", n, k, ref);
    }

    sgh::Node emptyNodeAt(uint32_t groupAt, uint32_t leafAt)
    {
        sgh::Node node;
        for (uint32_t k = 0; k < sgh::NODE_WIDTH; ++k)
        {
            node.childRef[k] = sgh::CHILD_EMPTY;
            setLane(node, k, emptyBox());
        }
        for (uint32_t k = 0; k <= sgh::NODE_WIDTH; ++k)
        {
            node.groupBegin[k] = groupAt;
            node.leafBegin[k] = leafAt;
        }
        return node;
    }

    uint32_t decodedTreeDepth(const sgh::File& f)
    {
        const size_t count = f.nodes.size();
        std::vector<uint32_t> depth(count, 0);
        if (count > 0)
        {
            depth[0] = 1;
        }
        uint32_t deepest = 0;
        for (size_t n = 0; n < count; ++n)
        {
            deepest = (std::max)(deepest, depth[n]);
            for (const uint32_t ref : f.nodes[n].childRef)
            {
                if (isNodeChild(ref) && ref > n && ref < count)
                {
                    depth[ref] = depth[n] + 1;
                }
            }
        }
        return deepest;
    }

    sgh::FloatBox chainSlotBox(uint32_t slot)
    {
        return sgh::FloatBox{ { -1.0f, static_cast<float>(slot), 0.0f }, { 1.0f, static_cast<float>(slot + 1), 1.0f } };
    }

    sgh::FloatBox chainSpanBox(uint32_t slotEnd)
    {
        return sgh::FloatBox{ { -1.0f, 0.0f, 0.0f }, { 1.0f, static_cast<float>(slotEnd), 1.0f } };
    }

    uint32_t chainSlotsCovered(uint32_t node, uint32_t depth)
    {
        return (sgh::NODE_WIDTH - 1) * (depth - node) + 1;
    }

    sgh::File deepChainFile(const sgh::File& header, uint32_t depth)
    {
        const uint32_t instanceCount = chainSlotsCovered(0, depth);
        sgh::File f = header;
        f.instanceCount = instanceCount;
        f.groupCount = 0;
        f.nodeCount = depth;
        f.rootRef = 0;
        f.maxDepth = depth;
        f.rootBox = chainSpanBox(instanceCount);
        f.instanceBoxes.resize(instanceCount);
        f.cullFlags.assign(instanceCount, sgh::CULL_FLAG_CAST_SHADOW);
        f.slotInstance.resize(instanceCount);
        f.slotKey.resize(instanceCount);
        f.keyToSlot.resize(instanceCount);
        for (uint32_t slot = 0; slot < instanceCount; ++slot)
        {
            f.instanceBoxes[slot] = chainSlotBox(slot);
            f.slotInstance[slot] = slot;
            f.slotKey[slot] = static_cast<uint64_t>(slot) + 1;
            f.keyToSlot[slot] = sgh::KeySlot{ static_cast<uint64_t>(slot) + 1, slot, 0 };
        }
        f.groupSlotBegin = { 0 };
        f.groupLevel.clear();
        f.nodes.assign(depth, sgh::Node{});
        for (uint32_t i = 0; i < depth; ++i)
        {
            sgh::Node& node = f.nodes[i];
            const bool last = i + 1 == depth;
            const uint32_t firstSlot = last ? 0u : chainSlotsCovered(i + 1, depth);
            for (uint32_t k = 0; k <= sgh::NODE_WIDTH; ++k)
            {
                node.groupBegin[k] = 0;
                node.leafBegin[k] = (k == 0) ? 0u : (last ? k : firstSlot + k - 1);
            }
            for (uint32_t k = 0; k < sgh::NODE_WIDTH; ++k)
            {
                if (k == 0 && !last)
                {
                    node.childRef[k] = i + 1;
                    setLane(node, k, chainSpanBox(firstSlot));
                }
                else
                {
                    const uint32_t slot = last ? k : firstSlot + k - 1;
                    node.childRef[k] = sgh::CHILD_INST_BIT | slot;
                    setLane(node, k, chainSlotBox(slot));
                }
            }
        }
        return f;
    }

    planeSet straddleXPlanes()
    {
        planeSet ps = uniformPlanes(1.0f);
        ps.planes[0].nx = 1.0f;
        ps.planes[0].ny = 0.0f;
        ps.planes[0].nz = 0.0f;
        ps.planes[0].d = 0.0f;
        return ps;
    }

    sgh::FloatBox movedFace(const sgh::FloatBox& b, int axis, bool maxFace, bool outward)
    {
        sgh::FloatBox m = b;
        if (maxFace)
        {
            m.mx[axis] = std::nextafter(b.mx[axis], outward ? FLOAT_INF : -FLOAT_INF);
        }
        else
        {
            m.mn[axis] = std::nextafter(b.mn[axis], outward ? -FLOAT_INF : FLOAT_INF);
        }
        return m;
    }

    struct boxCorruption
    {
        const char* name;
        int axis;
        bool maxFace;
        float value;
        bool inverted;
    };

    const boxCorruption BOX_CORRUPTIONS[] = {
        { "NaN in mn", 0, false, std::numeric_limits<float>::quiet_NaN(), false },
        { "NaN in mx", 1, true, std::numeric_limits<float>::quiet_NaN(), false },
        { "+inf in mx", 2, true, std::numeric_limits<float>::infinity(), false },
        { "+inf in mn", 0, false, std::numeric_limits<float>::infinity(), false },
        { "-inf in mn", 1, false, -std::numeric_limits<float>::infinity(), false },
        { "-inf in mx", 2, true, -std::numeric_limits<float>::infinity(), false },
        { "mn > mx", 0, false, 0.0f, true },
    };

    sgh::FloatBox corruptedBox(const sgh::FloatBox& b, const boxCorruption& c)
    {
        sgh::FloatBox m = b;
        if (c.inverted)
        {
            m.mn[c.axis] = b.mx[c.axis] + 1.0f;
        }
        else if (c.maxFace)
        {
            m.mx[c.axis] = c.value;
        }
        else
        {
            m.mn[c.axis] = c.value;
        }
        return m;
    }

    void expectRootBoxFaceMovesRejected(const std::string& fileName, const sgh::File& base)
    {
        for (int axis = 0; axis < 3; ++axis)
        {
            for (const bool maxFace : { false, true })
            {
                for (const bool outward : { false, true })
                {
                    sgh::File m = base;
                    m.rootBox = movedFace(base.rootBox, axis, maxFace, outward);
                    expectRejectedWith(std::format("{}: root box {} face on axis {} moved one ulp {}", fileName, maxFace ? "max" : "min", axis, outward ? "outward" : "inward"),
                        encodeFile(m), ROOT_BOX_NOT_UNION);
                }
            }
        }
    }

    void expectInstanceBoxCorruptionsRejected(const std::string& fileName, const sgh::File& base, uint32_t slot)
    {
        for (const boxCorruption& c : BOX_CORRUPTIONS)
        {
            sgh::File m = base;
            m.instanceBoxes[slot] = corruptedBox(base.instanceBoxes[slot], c);
            expectRejectedWith(std::format("{}: instance box {} {}", fileName, slot, c.name), encodeFile(m), instanceBoxError(slot));
        }
    }

    struct builtFile
    {
        recordedBuild build;
        sgh::File file;
        bool ok = false;
    };

    builtFile buildAndRead(const std::string& name, const std::vector<sgh::InstanceIn>& scene, const sgh::BuildParams& params)
    {
        builtFile out;
        out.build = expectCleanBuild(name, scene, params);
        if (!out.build.result.ok)
        {
            return out;
        }
        const recordedRead rd = readRecorded(out.build.result.bytes);
        if (!rd.result.ok || rd.assertCount != 0)
        {
            SGH_TEST_FAIL(std::format("{}: readFile of build output ok={} error='{}' asserts={}", name, rd.result.ok, rd.result.error, rd.assertCount));
            return out;
        }
        out.file = rd.result.file;
        out.ok = true;
        return out;
    }

    enum class laneKind
    {
        nodeChild,
        group,
        instance,
        empty
    };

    bool laneMatches(uint32_t ref, laneKind kind)
    {
        if (kind == laneKind::empty)
        {
            return ref == sgh::CHILD_EMPTY;
        }
        if (ref == sgh::CHILD_EMPTY)
        {
            return false;
        }
        if (kind == laneKind::group)
        {
            return (ref & sgh::CHILD_LEAF_BIT) != 0;
        }
        if (kind == laneKind::instance)
        {
            return (ref & sgh::CHILD_LEAF_BIT) == 0 && (ref & sgh::CHILD_INST_BIT) != 0;
        }
        return isNodeChild(ref);
    }

    struct laneRef
    {
        bool found = false;
        uint32_t node = 0;
        uint32_t lane = 0;
    };

    laneRef findLane(const sgh::File& f, laneKind kind)
    {
        for (uint32_t n = 0; n < f.nodeCount; ++n)
        {
            for (uint32_t k = 0; k < sgh::NODE_WIDTH; ++k)
            {
                if (laneMatches(f.nodes[n].childRef[k], kind))
                {
                    return laneRef{ true, n, k };
                }
            }
        }
        return {};
    }

    struct namedFile
    {
        std::string name;
        sgh::File file;
        std::string expected;
    };

    sgh::Node genLaneNode()
    {
        sgh::Node node;
        const uint32_t fillMask = *rc::gen::inRange<uint32_t>(0, 256);
        const bool extreme = *rc::gen::inRange(0, 8) == 0;
        const float scale = extreme ? 1.0e37f : 0.25f;
        for (uint32_t k = 0; k < sgh::NODE_WIDTH; ++k)
        {
            if (((fillMask >> k) & 1u) != 0)
            {
                sgh::FloatBox b;
                for (int a = 0; a < 3; ++a)
                {
                    b.mn[a] = static_cast<float>(*rc::gen::inRange(-64, 65)) * scale;
                    b.mx[a] = b.mn[a] + static_cast<float>(*rc::gen::inRange(0, 65)) * scale;
                }
                setLane(node, k, b);
                node.childRef[k] = sgh::CHILD_INST_BIT | k;
            }
            else
            {
                setLane(node, k, emptyBox());
                node.childRef[k] = sgh::CHILD_EMPTY;
            }
        }
        return node;
    }

    planeSet genPlaneSet()
    {
        planeSet ps;
        for (sgh::Plane& p : ps.planes)
        {
            p.nx = static_cast<float>(*rc::gen::inRange(-8, 9)) * 0.25f;
            p.ny = static_cast<float>(*rc::gen::inRange(-8, 9)) * 0.25f;
            p.nz = static_cast<float>(*rc::gen::inRange(-8, 9)) * 0.25f;
            p.d = static_cast<float>(*rc::gen::inRange(-256, 257)) * 0.25f;
        }
        return ps;
    }

    bool sameLaneClass(const sgh::LaneClass& x, const sgh::LaneClass& y)
    {
        if (x.outsideBits != y.outsideBits)
        {
            return false;
        }
        for (uint32_t k = 0; k < sgh::NODE_WIDTH; ++k)
        {
            if (x.childPlaneMask[k] != y.childPlaneMask[k])
            {
                return false;
            }
        }
        return true;
    }

    std::string laneClassViolation(const sgh::Node& node, const sgh::LaneClass& c, uint32_t activeMask)
    {
        const uint32_t active = activeMask & 0x3Fu;
        if ((c.outsideBits & ~0xFFu) != 0)
        {
            return "outsideBits has bits above lane 7";
        }
        for (uint32_t k = 0; k < sgh::NODE_WIDTH; ++k)
        {
            if ((c.childPlaneMask[k] & ~active) != 0)
            {
                return std::format("lane {} child plane mask {} is not a subset of the active mask {}", k, c.childPlaneMask[k], active);
            }
            const bool outside = ((c.outsideBits >> k) & 1u) != 0;
            if (node.childRef[k] == sgh::CHILD_EMPTY && active != 0 && !outside)
            {
                return std::format("empty lane {} is not outside with active mask {}", k, active);
            }
            if (active == 0 && (outside || c.childPlaneMask[k] != 0))
            {
                return std::format("lane {} classified with no active planes", k);
            }
        }
        return {};
    }

    std::vector<sgh::InstanceIn> kBoundaryPair(int64_t a, int64_t b, int64_t c, int64_t t, int axis)
    {
        int64_t ext[3] = {};
        ext[axis] = a;
        ext[(axis + 1) % 3] = b;
        ext[(axis + 2) % 3] = c;
        const int64_t base[3] = { -37, 5, 11 };
        int64_t other[3] = { base[0], base[1], base[2] };
        other[axis] += t;
        return {
            makeBox(1, base[0], base[1], base[2], ext[0], ext[1], ext[2]),
            makeBox(2, other[0], other[1], other[2], ext[0], ext[1], ext[2])
        };
    }

    std::string originViolation(const sgh::File& f, const std::vector<sgh::InstanceIn>& scene)
    {
        if (f.levelExp.empty() || scene.empty())
        {
            return "no levels to derive the origin from";
        }
        const uint32_t eTop = f.levelExp.back() + 1;
        const int64_t step = int64_t{ 1 } << eTop;
        for (int a = 0; a < 3; ++a)
        {
            double wm = std::numeric_limits<double>::infinity();
            for (const sgh::InstanceIn& in : scene)
            {
                wm = (std::min)(wm, std::floor(std::ldexp(in.worldMin[a], static_cast<int>(f.quantShift))));
            }
            const int64_t worldMinQ = static_cast<int64_t>(wm);
            const int64_t o = f.origin[a];
            const int64_t remainder = ((o % step) + step) % step;
            if (remainder != 0 || o > worldMinQ || worldMinQ - o >= step)
            {
                return std::format("axis {} origin {} is not the largest multiple of 2^{} <= worldMin {}", a, o, eTop, worldMinQ);
            }
        }
        return {};
    }

    std::vector<sgh::InstanceIn> blockMultipleScene()
    {
        std::vector<sgh::InstanceIn> scene;
        uint64_t key = 1;
        for (int64_t j = 0; j < 6; ++j)
        {
            for (int64_t k = 0; k < 6; ++k)
            {
                scene.push_back(makeBox(key, 2 * j, 2 * k, 0, 0, 0, 0));
                key += 1;
            }
        }
        for (int64_t j = 0; j < 4; ++j)
        {
            for (int64_t k = 0; k < 4; ++k)
            {
                scene.push_back(makeCube(key, 8 * j, 8 * k, 40, 4));
                key += 1;
            }
        }
        for (int64_t j = 0; j < 4; ++j)
        {
            scene.push_back(makeCube(key, 32 * j, 0, 96, 16));
            key += 1;
        }
        scene.push_back(makeBox(key, 256, 256, 256, 0, 0, 0));
        key += 1;
        scene.push_back(makeBox(key, 256, 256, 254, 0, 0, 0));
        key += 1;
        scene.push_back(makeBox(key, 254, 256, 256, 0, 0, 0));
        return scene;
    }
}

TEST(spatialHierarchy_invariant_exact_candidates_match_bruteforce_small_scenes)
{
    EXPECT_PROPERTY("exact search candidate sets equal brute force on small scenes", [] {
        const std::vector<sgh::InstanceIn> scene = genSmallScene();
        std::vector<uint8_t> reference;
        bool haveReference = false;
        for (const exactConfig& cfg : EXACT_CONFIGS)
        {
            const sgh::BuildResult r = rcCleanBuild(scene, exactParams(cfg.threads, true));
            if (!haveReference)
            {
                reference = r.bytes;
                haveReference = true;
            }
            RC_ASSERT(r.bytes == reference);
        }
    });
}

TEST(spatialHierarchy_invariant_exact_candidates_match_bruteforce_zquad_variants)
{
    for (int plane = 0; plane < 3; ++plane)
    {
        for (int iso = 0; iso < 2; ++iso)
        {
            const std::vector<sgh::InstanceIn> scene = zQuadScene(plane, iso == 1);
            for (const exactConfig& cfg : EXACT_CONFIGS)
            {
                expectCleanBuild(std::format("zquad plane={} isolated={}", plane, iso), scene, exactParams(cfg.threads, true));
            }
        }
    }
}

TEST(spatialHierarchy_invariant_exact_candidates_match_bruteforce_equal_key_stack)
{
    for (const uint32_t m : { 2u, 3u, 64u, sgh::GROUP_MAX + 1, 2 * sgh::GROUP_MAX + 3 })
    {
        const std::vector<sgh::InstanceIn> scene = equalKeyStack(m, 10);
        for (const exactConfig& cfg : EXACT_CONFIGS)
        {
            expectCleanBuild(std::format("equal-key stack m={}", m), scene, exactParams(cfg.threads, true));
        }
    }
}

TEST(spatialHierarchy_invariant_exact_candidates_match_bruteforce_aligned_grids)
{
    struct gridCase
    {
        int64_t spacing;
        int64_t ext;
    };
    const gridCase cases[] = { { 16, 9 }, { 16, 10 }, { 7, 9 }, { 8, 8 }, { 4, 12 }, { 1, 1 } };
    for (const gridCase& gc : cases)
    {
        const std::vector<sgh::InstanceIn> scene = gridScene(8, gc.spacing, gc.ext);
        for (const exactConfig& cfg : EXACT_CONFIGS)
        {
            expectCleanBuild(std::format("grid spacing={} ext={}", gc.spacing, gc.ext), scene, exactParams(cfg.threads, true));
        }
    }
}

TEST(spatialHierarchy_invariant_exact_candidates_match_bruteforce_clustered_multi_octave)
{
    const std::vector<sgh::InstanceIn> clustered = clusteredScene(600, 6, 2000, 40, 48, 0x5eedull);
    const std::vector<sgh::InstanceIn> uniform = uniformScene(600, 256, 5, 4, 0xabcdull);
    for (const exactConfig& cfg : EXACT_CONFIGS)
    {
        expectCleanBuild("clustered 600", clustered, exactParams(cfg.threads, true));
        expectCleanBuild("uniform 600 five octaves", uniform, exactParams(cfg.threads, true));
    }
}

TEST(spatialHierarchy_invariant_zero_merge_round_only_without_allowed_pairs)
{
    EXPECT_PROPERTY("every exact round before the last merges, and the last merges nothing or leaves at most one item", [] {
        const std::vector<sgh::InstanceIn> scene = genSmallScene();
        const exactConfig cfg = *rc::gen::elementOf(std::vector<exactConfig>(std::begin(EXACT_CONFIGS), std::end(EXACT_CONFIGS)));
        rcCleanBuild(scene, exactParams(cfg.threads, true));
    });
}

TEST(spatialHierarchy_invariant_zquad_merges_into_one_group_exact)
{
    for (int plane = 0; plane < 3; ++plane)
    {
        for (int iso = 0; iso < 2; ++iso)
        {
            const std::vector<sgh::InstanceIn> scene = zQuadScene(plane, iso == 1);
            for (const exactConfig& cfg : EXACT_CONFIGS)
            {
                const std::string where = std::format("exact zquad plane={} isolated={} threads={}", plane, iso, cfg.threads);
                const recordedBuild b = expectCleanBuild(where, scene, exactParams(cfg.threads, true));
                expectOneQuadGroup(where, b.result, iso == 1);
            }
        }
    }
}

TEST(spatialHierarchy_invariant_equal_key_stack_pairs_partners_every_round)
{
    constexpr uint32_t m = 64;
    const uint32_t expectedRounds = static_cast<uint32_t>(std::bit_width(sgh::GROUP_MAX)) - 1;
    const std::vector<sgh::InstanceIn> scene = equalKeyStack(m, 10);
    for (const exactConfig& cfg : EXACT_CONFIGS)
    {
        const std::string where = std::format("equal-key stack m=64 threads={}", cfg.threads);
        const recordedBuild b = expectCleanBuild(where, scene, exactParams(cfg.threads, true));
        EXPECT_TRUE(b.result.ok);
        EXPECT_EQ(b.result.stats.levels.size(), size_t{ 1 });
        if (b.result.stats.levels.size() != 1)
        {
            continue;
        }
        const sgh::LevelStats& lv = b.result.stats.levels[0];
        EXPECT_TRUE(lv.roundStats.size() <= size_t{ 8 });
        EXPECT_EQ(lv.roundStats.size(), static_cast<size_t>(expectedRounds));
        if (!lv.roundStats.empty())
        {
            EXPECT_EQ(lv.roundStats[0].unmergedPool, m);
            EXPECT_EQ(lv.roundStats[0].mergedPool, 0u);
        }
        for (const sgh::RoundStats& rs : lv.roundStats)
        {
            EXPECT_EQ(static_cast<uint64_t>(rs.merges) * 2, poolTotal(rs));
        }
        EXPECT_EQ(lv.groupCount, m / sgh::GROUP_MAX);
        EXPECT_EQ(lv.fill[sgh::GROUP_MAX], m / sgh::GROUP_MAX);
        EXPECT_EQ(lv.leafCount, 0u);
    }
}

TEST(spatialHierarchy_commutativity_bytes_invariant_across_threads)
{
    const std::vector<sgh::InstanceIn> scene = clusteredScene(4000, 12, 6000, 120, 40, 0x1234ull);
    const uint32_t threadCounts[] = { 1, 2, 3, 7, 16 };

    const recordedBuild exactRef = expectCleanBuild("clustered 4000", scene, exactParams(1, false));
    for (const uint32_t t : threadCounts)
    {
        const recordedBuild b = expectCleanBuild("clustered 4000", scene, exactParams(t, false));
        EXPECT_TRUE(b.result.bytes == exactRef.result.bytes);
        EXPECT_EQ(b.result.contentHash, exactRef.result.contentHash);
        EXPECT_EQ(b.result.stats.threadCount, t);
    }
}

TEST(spatialHierarchy_commutativity_permuted_input_gives_identical_bytes)
{
    const std::vector<sgh::InstanceIn> scene = clusteredScene(3000, 10, 4000, 100, 40, 0x777ull);
    std::vector<sgh::InstanceIn> reversed = scene;
    std::reverse(reversed.begin(), reversed.end());
    const std::vector<sgh::InstanceIn> mixed = shuffled(scene, 0x99ull);

    for (const sgh::BuildParams& params : { exactParams(4, false), exactParams(1, false) })
    {
        const recordedBuild a = expectCleanBuild("permutation original", scene, params);
        const recordedBuild b = expectCleanBuild("permutation reversed", reversed, params);
        const recordedBuild c = expectCleanBuild("permutation shuffled", mixed, params);
        EXPECT_TRUE(a.result.bytes == b.result.bytes);
        EXPECT_TRUE(a.result.bytes == c.result.bytes);
    }

    EXPECT_PROPERTY("any input permutation gives identical bytes", [] {
        const std::vector<sgh::InstanceIn> subject = genSmallScene();
        const uint64_t seed = *rc::gen::arbitrary<uint64_t>();
        const std::vector<sgh::InstanceIn> perm = shuffled(subject, seed);
        const exactConfig cfg = *rc::gen::elementOf(std::vector<exactConfig>(std::begin(EXACT_CONFIGS), std::end(EXACT_CONFIGS)));
        const sgh::BuildResult a = rcCleanBuild(subject, exactParams(cfg.threads, false));
        const sgh::BuildResult b = rcCleanBuild(perm, exactParams(cfg.threads, false));
        RC_ASSERT(a.bytes == b.bytes);
    });
}

TEST(spatialHierarchy_commutativity_thread_invariance_small_scenes)
{
    EXPECT_PROPERTY("bytes identical across threadCount", [] {
        const std::vector<sgh::InstanceIn> scene = genSmallScene();
        const uint32_t t = *rc::gen::element(2u, 3u, 7u, 16u);
        const sgh::BuildResult ref = rcCleanBuild(scene, exactParams(1, false));
        const sgh::BuildResult a = rcCleanBuild(scene, exactParams(t, false));
        RC_ASSERT(a.bytes == ref.bytes);
        RC_ASSERT(a.contentHash == ref.contentHash);
    });
}

TEST(spatialHierarchy_idempotence_repeated_build_identical)
{
    const std::vector<sgh::InstanceIn> scene = uniformScene(2000, 600, 4, 4, 0x42ull);
    for (const sgh::BuildParams& params : { exactParams(1, false), exactParams(8, false) })
    {
        const recordedBuild a = expectCleanBuild("repeat first", scene, params);
        const recordedBuild b = expectCleanBuild("repeat second", scene, params);
        EXPECT_TRUE(a.result.bytes == b.result.bytes);
        EXPECT_EQ(a.result.contentHash, b.result.contentHash);
        EXPECT_EQ(a.result.stats.nodeCount, b.result.stats.nodeCount);
        const std::string diff = mergeStatsDifference(a.result.stats, b.result.stats);
        if (!diff.empty())
        {
            SGH_TEST_FAIL("repeated build stats differ: " + diff);
        }
    }
}

TEST(spatialHierarchy_idempotence_crosscheck_does_not_change_output)
{
    EXPECT_PROPERTY("crossCheckBrute is observational only", [] {
        const std::vector<sgh::InstanceIn> scene = genSmallScene();
        const exactConfig cfg = *rc::gen::elementOf(std::vector<exactConfig>(std::begin(EXACT_CONFIGS), std::end(EXACT_CONFIGS)));
        const sgh::BuildResult off = rcCleanBuild(scene, exactParams(cfg.threads, false));
        const sgh::BuildResult on = rcCleanBuild(scene, exactParams(cfg.threads, true));
        RC_ASSERT(off.bytes == on.bytes);
        RC_ASSERT(off.contentHash == on.contentHash);
        const std::string diff = mergeStatsDifference(off.stats, on.stats);
        if (!diff.empty())
        {
            RC_LOG() << diff << "\n";
        }
        RC_ASSERT(diff.empty());
    });
}

TEST(spatialHierarchy_metamorphic_translation_preserves_merge_stats)
{
    const std::vector<sgh::InstanceIn> scene = clusteredScene(2000, 8, 3000, 90, 40, 0x31337ull);
    const int64_t shifts[][3] = { { 1, 0, 0 }, { -1, -1, -1 }, { 13, -7, 1024 }, { -1000003, 999983, 77 }, { 65536, 65536, 65536 } };
    for (const sgh::BuildParams& params : { exactParams(1, false), exactParams(4, false) })
    {
        const recordedBuild base = expectCleanBuild("translation base", scene, params);
        for (const auto& d : shifts)
        {
            const recordedBuild moved = expectCleanBuild(std::format("translation by ({}, {}, {})", d[0], d[1], d[2]), translated(scene, d[0], d[1], d[2]), params);
            const std::string diff = mergeStatsDifference(base.result.stats, moved.result.stats);
            if (!diff.empty())
            {
                SGH_TEST_FAIL(std::format("[{}] translation by ({}, {}, {}) changed merge stats: {}", describe(params), d[0], d[1], d[2], diff));
            }
        }
    }

    EXPECT_PROPERTY("integer translation preserves merge-phase stats", [] {
        const std::vector<sgh::InstanceIn> subject = genSmallScene();
        const int64_t dx = *rc::gen::inRange<int64_t>(-1000000, 1000001);
        const int64_t dy = *rc::gen::inRange<int64_t>(-1000000, 1000001);
        const int64_t dz = *rc::gen::inRange<int64_t>(-1000000, 1000001);
        const std::vector<sgh::InstanceIn> moved = translated(subject, dx, dy, dz);
        const exactConfig cfg = *rc::gen::elementOf(std::vector<exactConfig>(std::begin(EXACT_CONFIGS), std::end(EXACT_CONFIGS)));
        const sgh::BuildParams params = exactParams(cfg.threads, false);
        const sgh::BuildResult a = rcCleanBuild(subject, params);
        const sgh::BuildResult b = rcCleanBuild(moved, params);
        const std::string diff = mergeStatsDifference(a.stats, b.stats);
        if (!diff.empty())
        {
            RC_LOG() << describe(params) << " " << diff << "\n";
        }
        RC_ASSERT(diff.empty());
    });
}

TEST(spatialHierarchy_fuzz_degenerate_counts_zero_one_two)
{
    {
        const recordedBuild b = buildRecorded({}, exactParams(1, true));
        EXPECT_TRUE(b.result.ok);
        EXPECT_TRUE(b.result.error.empty());
        EXPECT_FALSE(b.result.bytes.empty());
        EXPECT_EQ(b.assertCount, 0);
        EXPECT_EQ(b.result.contentHash, sgh::hashBytes(b.result.bytes));
        EXPECT_EQ(b.result.stats.instanceCount, 0u);
        EXPECT_EQ(b.result.stats.groupCount, 0u);
        EXPECT_EQ(b.result.stats.nodeCount, 0u);
        EXPECT_EQ(b.result.stats.levelCount, 0u);
        EXPECT_TRUE(b.result.stats.levels.empty());
        const recordedRead rd = readRecorded(b.result.bytes);
        EXPECT_TRUE(rd.result.ok);
        EXPECT_EQ(rd.assertCount, 0);
        EXPECT_EQ(rd.result.file.instanceCount, 0u);
    }
    for (const exactConfig& cfg : EXACT_CONFIGS)
    {
        const sgh::BuildParams params = exactParams(cfg.threads, true);
        {
            const recordedBuild b = expectCleanBuild("n=1", { makeCube(1, 5, 5, 5, 10) }, params);
            EXPECT_EQ(b.result.stats.instanceCount, 1u);
            EXPECT_EQ(b.result.stats.groupCount, 0u);
            if (b.result.stats.levels.size() == 1)
            {
                EXPECT_EQ(b.result.stats.levels[0].leafCount, 1u);
                EXPECT_TRUE(b.result.stats.levels[0].roundStats.empty());
            }
        }
        {
            const recordedBuild b = expectCleanBuild("n=2 allowed", { makeCube(1, 0, 0, 0, 10), makeCube(2, 2, 2, 2, 10) }, params);
            EXPECT_EQ(b.result.stats.groupCount, 1u);
            if (b.result.stats.levels.size() == 1)
            {
                EXPECT_EQ(b.result.stats.levels[0].fill[2], 1u);
                EXPECT_EQ(b.result.stats.levels[0].leafCount, 0u);
            }
        }
        {
            const recordedBuild b = expectCleanBuild("n=2 disallowed", { makeCube(1, 0, 0, 0, 10), makeCube(2, 500, 0, 0, 10) }, params);
            EXPECT_EQ(b.result.stats.groupCount, 0u);
            if (b.result.stats.levels.size() == 1)
            {
                EXPECT_EQ(b.result.stats.levels[0].leafCount, 2u);
            }
        }
        {
            const std::vector<sgh::InstanceIn> isolated = gridScene(6, 100, 10);
            const recordedBuild b = expectCleanBuild("all isolated", isolated, params);
            EXPECT_EQ(b.result.stats.groupCount, 0u);
            if (b.result.stats.levels.size() == 1)
            {
                EXPECT_EQ(b.result.stats.levels[0].leafCount, static_cast<uint32_t>(isolated.size()));
            }
        }
    }
}

TEST(spatialHierarchy_fuzz_zero_extent_points_and_tiny_levels)
{
    splitMix64 rng{ 0xfeedull };
    std::vector<sgh::InstanceIn> points;
    for (uint64_t i = 0; i < 250; ++i)
    {
        points.push_back(makeBox(i + 1, rng.below(8), rng.below(8), rng.below(8), 0, 0, 0));
    }
    std::vector<sgh::InstanceIn> twos;
    for (uint64_t i = 0; i < 250; ++i)
    {
        twos.push_back(makeBox(i + 1, rng.below(12), rng.below(12), rng.below(12), rng.below(3), rng.below(3), 2));
    }
    std::vector<sgh::InstanceIn> coincidentPoints;
    for (uint64_t i = 0; i < 2 * sgh::GROUP_MAX + 5; ++i)
    {
        coincidentPoints.push_back(makeBox(i + 1, 3, 3, 3, 0, 0, 0));
    }
    for (const exactConfig& cfg : EXACT_CONFIGS)
    {
        const sgh::BuildParams params = exactParams(cfg.threads, true);
        const recordedBuild p = expectCleanBuild("zero-extent points", points, params);
        if (!p.result.stats.levels.empty())
        {
            EXPECT_EQ(p.result.stats.levels[0].exp, 0u);
        }
        const recordedBuild t = expectCleanBuild("extent <= 2 boxes", twos, params);
        if (!t.result.stats.levels.empty())
        {
            EXPECT_TRUE(t.result.stats.levels.back().exp <= 1u);
        }
        expectCleanBuild("coincident points", coincidentPoints, params);
    }
}

TEST(spatialHierarchy_fuzz_extent_power_of_two_boundary)
{
    for (const int64_t e : { int64_t{ 1 }, int64_t{ 2 }, int64_t{ 8 }, int64_t{ 16 }, int64_t{ 64 } })
    {
        std::vector<sgh::InstanceIn> scene;
        uint64_t key = 1;
        for (int64_t i = 0; i < 6; ++i)
        {
            scene.push_back(makeCube(key, i * (e / 2 + 1), 0, 0, e));
            key += 1;
            scene.push_back(makeCube(key, i * (e / 2 + 1), e / 2 + 1, 0, e + 1));
            key += 1;
        }
        for (const exactConfig& cfg : EXACT_CONFIGS)
        {
            const recordedBuild b = expectCleanBuild(std::format("extents {} and {}", e, e + 1), scene, exactParams(cfg.threads, true));
            const uint32_t eLog = static_cast<uint32_t>(std::bit_width(static_cast<uint64_t>(e - 1)));
            EXPECT_EQ(b.result.stats.levels.size(), size_t{ 2 });
            if (b.result.stats.levels.size() == 2)
            {
                EXPECT_EQ(b.result.stats.levels[0].exp, eLog);
                EXPECT_EQ(b.result.stats.levels[1].exp, eLog + 1);
            }
        }
    }
}

TEST(spatialHierarchy_fuzz_promotion_threshold_boundary)
{
    struct promoCase
    {
        int64_t ext;
        int64_t bigExt;
        bool promoted;
    };
    const promoCase cases[] = {
        { 13, 20, false }, { 14, 20, true }, { 15, 20, true },
        { 6, 12, false }, { 7, 12, true }, { 8, 12, true },
    };
    for (const promoCase& pc : cases)
    {
        const std::vector<sgh::InstanceIn> scene = { makeCube(1, 0, 0, 0, pc.ext), makeCube(2, 1000, 0, 0, pc.bigExt) };
        for (const sgh::BuildParams& params : { exactParams(1, true), exactParams(8, true) })
        {
            const std::string where = std::format("promotion ext={} big={} [{}]", pc.ext, pc.bigExt, describe(params));
            const recordedBuild b = expectCleanBuild(where, scene, params);
            EXPECT_EQ(b.result.stats.levels.size(), size_t{ 2 });
            if (b.result.stats.levels.size() != 2)
            {
                continue;
            }
            const uint32_t lowLeaves = b.result.stats.levels[0].leafCount;
            const uint32_t highLeaves = b.result.stats.levels[1].leafCount;
            if (lowLeaves != (pc.promoted ? 0u : 1u) || highLeaves != (pc.promoted ? 2u : 1u))
            {
                SGH_TEST_FAIL(std::format("{}: leaves low={} high={}, expected promoted={}", where, lowLeaves, highLeaves, pc.promoted));
            }
        }
    }
}

TEST(spatialHierarchy_fuzz_group_max_plus_one_identical_boxes)
{
    const std::vector<sgh::InstanceIn> scene = equalKeyStack(sgh::GROUP_MAX + 1, 10);
    for (const exactConfig& cfg : EXACT_CONFIGS)
    {
        const recordedBuild b = expectCleanBuild("GROUP_MAX+1 identical", scene, exactParams(cfg.threads, true));
        EXPECT_EQ(b.result.stats.groupCount, 1u);
        if (b.result.stats.levels.size() == 1)
        {
            EXPECT_EQ(b.result.stats.levels[0].fill[sgh::GROUP_MAX], 1u);
            EXPECT_EQ(b.result.stats.levels[0].leafCount, 1u);
        }
    }
}

TEST(spatialHierarchy_fuzz_world_extent_near_two_pow_30)
{
    constexpr int64_t LIMIT = int64_t{ 1 } << 30;
    splitMix64 rng{ 0x30ull };
    std::vector<sgh::InstanceIn> scene = { makeCube(1, 0, 0, 0, 10) };
    for (uint64_t i = 0; i < 60; ++i)
    {
        scene.push_back(makeCube(i + 2, LIMIT - 10 - rng.below(40), LIMIT - 10 - rng.below(40), LIMIT - 10 - rng.below(40), 10));
    }
    for (uint64_t i = 0; i < 20; ++i)
    {
        scene.push_back(makeCube(i + 100, rng.below(30), rng.below(30), rng.below(30), 10));
    }
    for (const exactConfig& cfg : EXACT_CONFIGS)
    {
        expectCleanBuild("world extent 2^30", scene, exactParams(cfg.threads, true));
    }

    const std::vector<sgh::InstanceIn> tooWide = { makeCube(1, 0, 0, 0, 10), makeCube(2, LIMIT, 0, 0, 10) };
    const recordedBuild b = buildRecorded(tooWide, exactParams(1, true));
    EXPECT_FALSE(b.result.ok);
    EXPECT_TRUE(b.result.bytes.empty());
    EXPECT_EQ(b.assertCount, 0);
}

TEST(spatialHierarchy_fuzz_invalid_inputs_and_params_fail_cleanly)
{
    const std::vector<sgh::InstanceIn> good = { makeCube(1, 0, 0, 0, 10), makeCube(2, 2, 2, 2, 10) };

    std::vector<sgh::InstanceIn> nanScene = good;
    nanScene[1].worldMin[1] = std::numeric_limits<double>::quiet_NaN();
    std::vector<sgh::InstanceIn> infScene = good;
    infScene[0].worldMax[2] = std::numeric_limits<double>::infinity();
    std::vector<sgh::InstanceIn> invertedScene = good;
    invertedScene[0].worldMin[0] = 20.0;
    std::vector<sgh::InstanceIn> duplicateKeys = good;
    duplicateKeys[1].key = duplicateKeys[0].key;
    std::vector<sgh::InstanceIn> outOfRange = good;
    outOfRange[1].worldMax[0] = 1.0e12;

    for (const std::vector<sgh::InstanceIn>* bad : { &nanScene, &infScene, &invertedScene, &duplicateKeys, &outOfRange })
    {
        const recordedBuild b = buildRecorded(*bad, exactParams(1, true));
        EXPECT_FALSE(b.result.ok);
        EXPECT_FALSE(b.result.error.empty());
        EXPECT_TRUE(b.result.bytes.empty());
        EXPECT_EQ(b.assertCount, 0);
    }

    constexpr uint32_t U32_MAX = (std::numeric_limits<uint32_t>::max)();
    std::vector<sgh::BuildParams> badParams;
    for (const uint32_t w : { 0u, 1u, 9u, 16u, U32_MAX })
    {
        sgh::BuildParams p = exactParams(1, true);
        p.bvhWidth = w;
        badParams.push_back(p);
    }
    for (const uint32_t qs : { 17u, 64u, U32_MAX })
    {
        sgh::BuildParams p = exactParams(1, true);
        p.quantShift = qs;
        badParams.push_back(p);
    }
    const uint32_t badK[][2] = { { 2, 0 }, { 1, 1 }, { 2, 2 }, { 3, 3 }, { 1, 2 }, { 4, 1 }, { 4, 3 }, { U32_MAX, 1 }, { 0, 0 } };
    for (const auto& k : badK)
    {
        sgh::BuildParams p = exactParams(1, true);
        p.mergeKNum = k[0];
        p.mergeKDen = k[1];
        badParams.push_back(p);
    }
    const std::vector<sgh::InstanceIn>* const paramScenes[] = { &good, &nanScene };
    for (const sgh::BuildParams& params : badParams)
    {
        for (const std::vector<sgh::InstanceIn>* scene : paramScenes)
        {
            const recordedBuild b = buildRecorded(*scene, params);
            if (b.result.ok)
            {
                SGH_TEST_FAIL("out-of-range params accepted: " + describe(params));
            }
            EXPECT_FALSE(b.result.error.empty());
            EXPECT_TRUE(b.result.bytes.empty());
            EXPECT_EQ(b.assertCount, 0);
        }
        const recordedBuild empty = buildRecorded({}, params);
        if (empty.result.ok)
        {
            SGH_TEST_FAIL("out-of-range params accepted for empty input: " + describe(params));
        }
        EXPECT_EQ(empty.assertCount, 0);
    }

    std::vector<sgh::BuildParams> edgeParams;
    for (const uint32_t w : { 2u, 8u })
    {
        sgh::BuildParams p = exactParams(1, true);
        p.bvhWidth = w;
        edgeParams.push_back(p);
    }
    {
        sgh::BuildParams p = exactParams(1, true);
        p.quantShift = 16;
        edgeParams.push_back(p);
    }
    const uint32_t goodK[][2] = { { 2, 1 }, { 3, 1 }, { 3, 2 } };
    for (const auto& k : goodK)
    {
        sgh::BuildParams p = exactParams(1, true);
        p.mergeKNum = k[0];
        p.mergeKDen = k[1];
        edgeParams.push_back(p);
    }
    for (const sgh::BuildParams& params : edgeParams)
    {
        expectCleanBuild("boundary params accepted", good, params);
    }

    const recordedBuild zeroThreads = buildRecorded(good, exactParams(0, true));
    EXPECT_EQ(zeroThreads.assertCount, 0);
    if (zeroThreads.result.ok)
    {
        EXPECT_TRUE(statsViolation(zeroThreads.result).empty());
    }
    else
    {
        EXPECT_FALSE(zeroThreads.result.error.empty());
    }
}

TEST(spatialHierarchy_fuzz_default_params_fractional_coordinates)
{
    splitMix64 rng{ 0xf00dull };
    std::vector<sgh::InstanceIn> scene;
    for (uint64_t i = 0; i < 400; ++i)
    {
        sgh::InstanceIn in;
        in.key = i * 7919 + 3;
        for (int a = 0; a < 3; ++a)
        {
            const double lo = static_cast<double>(rng.below(4000)) / 37.0 - 50.0;
            in.worldMin[a] = lo;
            in.worldMax[a] = lo + static_cast<double>(rng.below(600)) / 113.0;
        }
        scene.push_back(in);
    }
    for (const uint32_t t : { 1u, 8u })
    {
        sgh::BuildParams params;
        params.threadCount = t;
        params.crossCheckBrute = true;
        expectCleanBuild("default params fractional", scene, params);
    }
}

TEST(spatialHierarchy_invariant_stats_consistency)
{
    EXPECT_PROPERTY("round stats chain and accounting hold", [] {
        const std::vector<sgh::InstanceIn> scene = genSmallScene();
        const uint32_t t = *rc::gen::element(1u, 8u);
        rcCleanBuild(scene, exactParams(t, false));
    });
}

TEST(spatialHierarchy_invariant_rejection_counters_reconcile)
{
    struct namedScene
    {
        std::string name;
        std::vector<sgh::InstanceIn> instances;
    };
    std::vector<namedScene> scenes;
    scenes.push_back({ "uniform 2000", uniformScene(2000, 600, 4, 4, 0xc001ull) });
    scenes.push_back({ "clustered 2000", clusteredScene(2000, 8, 3000, 90, 40, 0xc002ull) });
    scenes.push_back({ "grid 10 spacing 7 ext 9", gridScene(10, 7, 9) });
    scenes.push_back({ "paired grid", pairedGridScene() });
    for (int plane = 0; plane < 3; ++plane)
    {
        for (int iso = 0; iso < 2; ++iso)
        {
            scenes.push_back({ std::format("zquad plane={} isolated={}", plane, iso), zQuadScene(plane, iso == 1) });
        }
    }
    scenes.push_back({ "equal-key stack m=64", equalKeyStack(64, 10) });
    scenes.push_back({ std::format("equal-key stack m={}", sgh::GROUP_MAX + 1), equalKeyStack(sgh::GROUP_MAX + 1, 10) });

    const uint32_t otherThreadCounts[] = { 2, 7, 16 };
    rejectionTotals defaultKTotals;
    for (const namedScene& scene : scenes)
    {
        for (const kAlignment& k : K_ALIGNMENTS)
        {
            const sgh::BuildParams refParams = exactParamsK(1, k);
            const recordedBuild ref = expectCleanBuild(scene.name, scene.instances, refParams);
            const std::string refViolation = rejectionViolation(ref.result.stats, k);
            if (!refViolation.empty())
            {
                SGH_TEST_FAIL(std::format("{} [{}]: {}", scene.name, describe(refParams), refViolation));
            }
            if (k.kNum == 2 && k.kDen == 1)
            {
                for (const sgh::LevelStats& lv : ref.result.stats.levels)
                {
                    for (const sgh::RoundStats& rs : lv.roundStats)
                    {
                        defaultKTotals.add(rs);
                    }
                }
            }
            for (const uint32_t t : otherThreadCounts)
            {
                const sgh::BuildParams params = exactParamsK(t, k);
                const recordedBuild b = expectCleanBuild(scene.name, scene.instances, params);
                const std::string violation = rejectionViolation(b.result.stats, k);
                if (!violation.empty())
                {
                    SGH_TEST_FAIL(std::format("{} [{}]: {}", scene.name, describe(params), violation));
                }
                const std::string diff = mergeStatsDifference(ref.result.stats, b.result.stats);
                if (!diff.empty())
                {
                    SGH_TEST_FAIL(std::format("{} [{}] vs threads=1: counters differ: {}", scene.name, describe(params), diff));
                }
            }
        }
    }
    EXPECT_TRUE(defaultKTotals.aabbPasses > 0);
    EXPECT_TRUE(defaultKTotals.pairEvals > 0);
    EXPECT_TRUE(defaultKTotals.aabbPasses > defaultKTotals.pairEvals);

    EXPECT_PROPERTY("rejection counters reconcile per round and are identical across threadCount", [] {
        const std::vector<sgh::InstanceIn> scene = genSmallScene();
        const kAlignment k = *rc::gen::elementOf(std::vector<kAlignment>(std::begin(K_ALIGNMENTS), std::end(K_ALIGNMENTS)));
        const uint32_t t = *rc::gen::element(2u, 7u, 16u);
        const sgh::BuildResult ref = rcCleanBuild(scene, exactParamsK(1, k));
        const sgh::BuildResult other = rcCleanBuild(scene, exactParamsK(t, k));
        const std::string refViolation = rejectionViolation(ref.stats, k);
        const std::string otherViolation = rejectionViolation(other.stats, k);
        const std::string diff = mergeStatsDifference(ref.stats, other.stats);
        if (!refViolation.empty() || !otherViolation.empty() || !diff.empty())
        {
            RC_LOG() << describe(exactParamsK(t, k)) << " n=" << scene.size() << " ref: " << refViolation << " other: " << otherViolation << " diff: " << diff << "\n";
        }
        RC_ASSERT(refViolation.empty());
        RC_ASSERT(otherViolation.empty());
        RC_ASSERT(diff.empty());
    });
}

TEST(spatialHierarchy_invariant_build_timing_and_thread_count_recorded)
{
    const std::vector<sgh::InstanceIn> scene = uniformScene(1500, 400, 3, 4, 0x7ull);
    for (const sgh::BuildParams& params : { exactParams(3, false), exactParams(5, false) })
    {
        const recordedBuild b = expectCleanBuild("timing", scene, params);
        const sgh::BuildStats& s = b.result.stats;
        EXPECT_EQ(s.threadCount, params.threadCount);
        EXPECT_TRUE(s.sweepMs >= 0.0);
        EXPECT_TRUE(s.bvhMs >= 0.0);
        EXPECT_TRUE(s.totalMs + 1e-6 >= s.sweepMs + s.bvhMs);
        double mergeSum = 0.0;
        for (const sgh::LevelStats& lv : s.levels)
        {
            mergeSum += lv.mergeMs;
        }
        EXPECT_TRUE(mergeSum <= s.sweepMs + 1e-6);
    }
}

TEST(spatialHierarchy_bench_exact)
{
    if (!benchEnabled())
    {
        return;
    }

    struct benchScene
    {
        const char* name;
        std::vector<sgh::InstanceIn> instances;
        uint32_t bvhWidth;
    };
    std::vector<benchScene> scenes;
    scenes.push_back({ "uniform", uniformScene(200000, 1200, 4, 4, 0xb001ull), 8 });
    scenes.push_back({ "clustered", clusteredScene(100000, 200, 20000, 200, 32, 0xb002ull), 8 });
    scenes.push_back({ "grid", gridScene(50, 7, 9), 8 });
    scenes.push_back({ "dense-stack", stackField(256, 64, 100, 10), 8 });
    scenes.push_back({ "skewed-chain", skewedChainScene(), 8 });
    scenes.push_back({ "skewed-chain", skewedChainScene(), 2 });

    std::vector<uint32_t> threadCounts = { 1, 2, 4, 8 };
    const uint32_t hw = std::thread::hardware_concurrency();
    if (hw > 0 && std::find(threadCounts.begin(), threadCounts.end(), hw) == threadCounts.end())
    {
        threadCounts.push_back(hw);
    }

    for (const benchScene& scene : scenes)
    {
        for (const uint32_t t : threadCounts)
        {
            sgh::BuildParams exact = exactParams(t, false);
            exact.bvhWidth = scene.bvhWidth;
            printBench(scene.name, scene.instances.size(), exact, buildRecorded(scene.instances, exact));
        }
    }
    std::fflush(stdout);
}

TEST(spatialHierarchy_invariant_point_line_quad_levels_and_surface_area)
{
    struct shapeCase
    {
        const char* name;
        int64_t ex;
        int64_t ey;
        int64_t ez;
        uint32_t exp;
        double area;
    };
    const shapeCase cases[] = {
        { "point", 0, 0, 0, 0, 3.0 },
        { "unit segment x", 1, 0, 0, 0, 3.0 },
        { "line 5 x", 5, 0, 0, 3, 11.0 },
        { "line 8 y", 0, 8, 0, 3, 17.0 },
        { "line 9 z", 0, 0, 9, 4, 19.0 },
        { "flat quad 4x6 z", 4, 6, 0, 3, 34.0 },
        { "flat quad 16x16 x", 0, 16, 16, 4, 288.0 },
        { "cube 7", 7, 7, 7, 3, 147.0 },
    };
    for (const shapeCase& sc : cases)
    {
        for (const exactConfig& cfg : EXACT_CONFIGS)
        {
            const std::vector<sgh::InstanceIn> scene = { makeBox(1, 3, -5, 7, sc.ex, sc.ey, sc.ez) };
            const sgh::BuildParams params = exactParams(cfg.threads, true);
            const builtFile bf = buildAndRead(sc.name, scene, params);
            if (!bf.ok)
            {
                continue;
            }
            const sgh::BuildStats& s = bf.build.result.stats;
            if (s.levels.size() != 1 || s.levels[0].exp != sc.exp || s.levels[0].leafCount != 1 || s.levels[0].areaSum != sc.area || s.levels[0].groupAreaSum != 0.0)
            {
                SGH_TEST_FAIL(std::format("{}: levels={} exp={} leaves={} areaSum={} groupAreaSum={}, expected exp {} area {}",
                    sc.name, s.levels.size(), s.levels.empty() ? 0u : s.levels[0].exp, s.levels.empty() ? 0u : s.levels[0].leafCount,
                    s.levels.empty() ? 0.0 : s.levels[0].areaSum, s.levels.empty() ? 0.0 : s.levels[0].groupAreaSum, sc.exp, sc.area));
            }
            const sgh::FloatBox& box = bf.file.instanceBoxes[0];
            const int64_t ext[3] = { sc.ex, sc.ey, sc.ez };
            for (int a = 0; a < 3; ++a)
            {
                if (ext[a] == 0 && box.mn[a] != box.mx[a])
                {
                    SGH_TEST_FAIL(std::format("{}: zero-thickness axis {} gained thickness in the file box {}", sc.name, a, boxText(box)));
                }
            }
            const std::string fv = fileViolation(bf.file, bf.build.result, scene, params);
            if (!fv.empty())
            {
                SGH_TEST_FAIL(std::string(sc.name) + ": " + fv);
            }
        }
    }

    for (const exactConfig& cfg : EXACT_CONFIGS)
    {
        const recordedBuild b = expectCleanBuild("two coincident points", { makeBox(1, 4, 4, 4, 0, 0, 0), makeBox(2, 4, 4, 4, 0, 0, 0) }, exactParams(cfg.threads, true));
        if (b.result.stats.levels.size() == 1)
        {
            EXPECT_EQ(b.result.stats.levels[0].groupCount, 1u);
            EXPECT_EQ(b.result.stats.levels[0].fill[2], 1u);
            EXPECT_TRUE(b.result.stats.levels[0].areaSum == 3.0);
            EXPECT_TRUE(b.result.stats.levels[0].groupAreaSum == 3.0);
        }
        else
        {
            SGH_TEST_FAIL("two coincident points: expected one level");
        }
    }
}

TEST(spatialHierarchy_invariant_point_below_top_level_is_promoted_once)
{
    for (const int64_t ex : { int64_t{ 0 }, int64_t{ 1 } })
    {
        for (const exactConfig& cfg : EXACT_CONFIGS)
        {
            const std::string where = std::format("point-like ex={} below cube 8 threads={}", ex, cfg.threads);
            const recordedBuild b = expectCleanBuild(where, { makeBox(1, 0, 0, 0, ex, 0, 0), makeCube(2, 1000, 0, 0, 8) }, exactParams(cfg.threads, true));
            const sgh::BuildStats& s = b.result.stats;
            if (s.levels.size() != 4)
            {
                SGH_TEST_FAIL(std::format("{}: expected 4 levels (exp 0..3), got {}", where, s.levels.size()));
                continue;
            }
            EXPECT_EQ(s.levels[0].exp, 0u);
            EXPECT_EQ(s.levels[3].exp, 3u);
            if (s.levels[0].leafCount != 0 || s.levels[1].leafCount != 1 || s.levels[2].leafCount != 0 || s.levels[3].leafCount != 1)
            {
                SGH_TEST_FAIL(std::format("{}: leaves per level {} {} {} {}, expected 0 1 0 1", where,
                    s.levels[0].leafCount, s.levels[1].leafCount, s.levels[2].leafCount, s.levels[3].leafCount));
            }
        }
    }
}

TEST(spatialHierarchy_fuzz_world_extent_exactly_two_pow_30_boundary)
{
    constexpr int64_t LIMIT = int64_t{ 1 } << 30;
    struct extentCase
    {
        int64_t lo;
        int64_t hi;
        bool ok;
    };
    const extentCase cases[] = {
        { 0, LIMIT, true }, { 0, LIMIT + 1, false }, { -LIMIT, 0, true }, { -LIMIT - 1, 0, false },
        { -(LIMIT / 2), LIMIT / 2, true }, { -(LIMIT / 2) - 1, LIMIT / 2, false },
    };
    for (const extentCase& ec : cases)
    {
        const std::vector<sgh::InstanceIn> scene = { makeBox(1, ec.lo, 0, 0, 0, 0, 0), makeBox(2, ec.hi, 0, 0, 0, 0, 0), makeCube(3, ec.lo, 0, 0, 16) };
        const std::string where = std::format("points at {} and {}", ec.lo, ec.hi);
        if (!ec.ok)
        {
            const recordedBuild b = buildRecorded(scene, exactParams(1, true));
            if (b.result.ok)
            {
                SGH_TEST_FAIL(where + ": world extent above 2^30 accepted");
            }
            EXPECT_FALSE(b.result.error.empty());
            EXPECT_TRUE(b.result.bytes.empty());
            EXPECT_EQ(b.assertCount, 0);
            continue;
        }
        for (const exactConfig& cfg : EXACT_CONFIGS)
        {
            const sgh::BuildParams params = exactParams(cfg.threads, true);
            const builtFile bf = buildAndRead(where, scene, params);
            if (!bf.ok)
            {
                continue;
            }
            const std::string fv = fileViolation(bf.file, bf.build.result, scene, params);
            if (!fv.empty())
            {
                SGH_TEST_FAIL(where + ": " + fv);
            }
            const planeSet keepAll = uniformPlanes(1.0f);
            const assertRecorder recorder;
            const sgh::CullResult c = sgh::cullFrustum(bf.file, keepAll.planes, sgh::CullPath::Scalar);
            cullTally tally;
            const std::string e = tallyCull(bf.file, keepAll.planes, c, tally);
            if (!e.empty() || tally.emitted != bf.file.instanceCount)
            {
                SGH_TEST_FAIL(std::format("{}: keep-all cull emitted {} of {} ({})", where, tally.emitted, bf.file.instanceCount, e));
            }
            EXPECT_EQ(recorder.count(), 0);
        }
    }

    for (const bool over : { false, true })
    {
        sgh::BuildParams params;
        params.crossCheckBrute = true;
        const double farCoord = 4194304.0 + (over ? 1.0 / 256.0 : 0.0);
        sgh::InstanceIn a;
        a.key = 1;
        sgh::InstanceIn b;
        b.key = 2;
        for (int axis = 0; axis < 3; ++axis)
        {
            b.worldMin[axis] = axis == 0 ? farCoord : 0.0;
            b.worldMax[axis] = axis == 0 ? farCoord : 0.0;
        }
        const recordedBuild r = buildRecorded({ a, b }, params);
        EXPECT_EQ(r.assertCount, 0);
        if (r.result.ok == over)
        {
            SGH_TEST_FAIL(std::format("default quantShift: far point {} gave ok={}, expected {}", farCoord, r.result.ok, !over));
        }
    }
}

TEST(spatialHierarchy_invariant_growth_k_boundary_equality_never_merges)
{
    struct kCase
    {
        uint32_t kNum;
        uint32_t kDen;
        int64_t a;
        int64_t b;
        int64_t c;
        int64_t tEqual;
    };
    const kCase cases[] = {
        { 2, 1, 1, 8, 8, 5 },
        { 3, 1, 2, 12, 4, 10 },
        { 3, 2, 2, 8, 8, 3 },
    };
    for (const kCase& kc : cases)
    {
        for (int axis = 0; axis < 3; ++axis)
        {
            for (const int64_t sign : { int64_t{ 1 }, int64_t{ -1 } })
            {
                for (const int64_t t : { kc.tEqual - 1, kc.tEqual, kc.tEqual + 1 })
                {
                    sgh::BuildParams params = exactParams(1, true);
                    params.mergeKNum = kc.kNum;
                    params.mergeKDen = kc.kDen;
                    const std::vector<sgh::InstanceIn> scene = kBoundaryPair(kc.a, kc.b, kc.c, sign * t, axis);
                    const std::string where = std::format("k={}/{} box ({},{},{}) offset {} axis {}", kc.kNum, kc.kDen, kc.a, kc.b, kc.c, sign * t, axis);
                    const recordedBuild r = expectCleanBuild(where, scene, params);
                    if (r.result.stats.levels.size() != 1)
                    {
                        SGH_TEST_FAIL(where + ": expected one level");
                        continue;
                    }
                    const sgh::LevelStats& lv = r.result.stats.levels[0];
                    const bool shouldMerge = t < kc.tEqual;
                    if (shouldMerge && (lv.groupCount != 1 || lv.fill[2] != 1 || lv.leafCount != 0))
                    {
                        SGH_TEST_FAIL(std::format("{}: strictly below the growth bound but groups={} leaves={}", where, lv.groupCount, lv.leafCount));
                    }
                    if (!shouldMerge && (lv.groupCount != 0 || lv.leafCount != 2))
                    {
                        SGH_TEST_FAIL(std::format("{}: SA(u)*kDen >= kNum*SA(self) but groups={} leaves={}", where, lv.groupCount, lv.leafCount));
                    }
                }
            }
        }
    }
}

TEST(spatialHierarchy_invariant_area_sums_exceeding_uint64_are_exact_in_double)
{
    constexpr int64_t LIMIT = int64_t{ 1 } << 30;
    const double groupArea = std::ldexp(3.0, 60);
    for (const uint32_t extra : { 0u, 1u })
    {
        for (const uint32_t kNum : { 2u, 3u })
        {
            std::vector<sgh::InstanceIn> scene;
            for (uint32_t i = 0; i < 8 * sgh::GROUP_MAX + extra; ++i)
            {
                scene.push_back(makeCube(static_cast<uint64_t>(i) + 1, 0, 0, 0, LIMIT));
            }
            sgh::BuildParams params = exactParams(1, true);
            params.mergeKNum = kNum;
            const std::string where = std::format("{} cubes of extent 2^30 k={}/1", scene.size(), kNum);
            const builtFile bf = buildAndRead(where, scene, params);
            if (!bf.ok)
            {
                continue;
            }
            const sgh::BuildStats& s = bf.build.result.stats;
            if (s.levels.size() != 1)
            {
                SGH_TEST_FAIL(where + ": expected one level");
                continue;
            }
            const sgh::LevelStats& lv = s.levels[0];
            EXPECT_EQ(lv.exp, 30u);
            EXPECT_EQ(lv.groupCount, 8u);
            EXPECT_EQ(lv.leafCount, extra);
            const double expectedGroups = 8.0 * groupArea;
            const double expectedAll = expectedGroups + static_cast<double>(extra) * groupArea;
            if (lv.groupAreaSum != expectedGroups || lv.areaSum != expectedAll)
            {
                SGH_TEST_FAIL(std::format("{}: groupAreaSum {} areaSum {}, expected {} and {}", where, lv.groupAreaSum, lv.areaSum, expectedGroups, expectedAll));
            }
            const std::string fv = fileViolation(bf.file, bf.build.result, scene, params);
            if (!fv.empty())
            {
                SGH_TEST_FAIL(where + ": " + fv);
            }
        }
    }
}

TEST(spatialHierarchy_invariant_points_on_block_multiples_match_bruteforce)
{
    const std::vector<sgh::InstanceIn> scene = blockMultipleScene();
    const int64_t shifts[][3] = { { 0, 0, 0 }, { -1, -1, -1 }, { -2, -8, -32 }, { -1000000, -3, -(int64_t{ 1 } << 29) }, { 7, 1 << 20, -5 } };
    for (const exactConfig& cfg : EXACT_CONFIGS)
    {
        const sgh::BuildParams params = exactParams(cfg.threads, true);
        const recordedBuild base = expectCleanBuild("block multiples", scene, params);
        for (const auto& d : shifts)
        {
            const std::vector<sgh::InstanceIn> moved = translated(scene, d[0], d[1], d[2]);
            const std::string where = std::format("block multiples moved by ({}, {}, {})", d[0], d[1], d[2]);
            const builtFile bf = buildAndRead(where, moved, params);
            if (!bf.ok)
            {
                continue;
            }
            const std::string diff = mergeStatsDifference(base.result.stats, bf.build.result.stats);
            if (!diff.empty())
            {
                SGH_TEST_FAIL(where + ": merge stats changed: " + diff);
            }
            const std::string fv = fileViolation(bf.file, bf.build.result, moved, params);
            if (!fv.empty())
            {
                SGH_TEST_FAIL(where + ": " + fv);
            }
            const std::string ov = originViolation(bf.file, moved);
            if (!ov.empty())
            {
                SGH_TEST_FAIL(where + ": " + ov);
            }
        }
    }
}

TEST(spatialHierarchy_metamorphic_negative_translation_preserves_level_stats)
{
    const std::vector<sgh::InstanceIn> scene = uniformScene(700, 300, 4, 3, 0x4e67ull);
    const int64_t shifts[][3] = {
        { -150, -150, -150 }, { -301, -1, -77 }, { -(int64_t{ 1 } << 29), -(int64_t{ 1 } << 29), -(int64_t{ 1 } << 29) },
        { -(int64_t{ 1 } << 30) + 1000, 0, -12345 }, { -999999937, 3, -2 }
    };
    for (const exactConfig& cfg : EXACT_CONFIGS)
    {
        const sgh::BuildParams params = exactParams(cfg.threads, true);
        const recordedBuild base = expectCleanBuild("negative translation base", scene, params);
        for (const auto& d : shifts)
        {
            const std::string where = std::format("translated by ({}, {}, {})", d[0], d[1], d[2]);
            const std::vector<sgh::InstanceIn> moved = translated(scene, d[0], d[1], d[2]);
            const builtFile bf = buildAndRead(where, moved, params);
            if (!bf.ok)
            {
                continue;
            }
            const std::string diff = mergeStatsDifference(base.result.stats, bf.build.result.stats);
            if (!diff.empty())
            {
                SGH_TEST_FAIL(where + ": level stats changed: " + diff);
            }
            const std::string ov = originViolation(bf.file, moved);
            if (!ov.empty())
            {
                SGH_TEST_FAIL(where + ": " + ov);
            }
        }
    }
}

TEST(spatialHierarchy_invariant_origin_is_floor_pow2_multiple_of_world_min)
{
    const std::vector<sgh::InstanceIn> scene = uniformScene(300, 200, 3, 4, 0x0716ull);
    for (const int64_t shift : { int64_t{ 5 }, int64_t{ 0 }, int64_t{ -1 }, int64_t{ -7 }, int64_t{ -1000003 }, -(int64_t{ 1 } << 29), -(int64_t{ 1 } << 30) + 300 })
    {
        const std::vector<sgh::InstanceIn> moved = translated(scene, shift, -shift / 2, shift);
        const builtFile bf = buildAndRead(std::format("origin shift {}", shift), moved, exactParams(1, false));
        if (!bf.ok)
        {
            continue;
        }
        const std::string ov = originViolation(bf.file, moved);
        if (!ov.empty())
        {
            SGH_TEST_FAIL(std::format("shift {}: {}", shift, ov));
        }
    }

    EXPECT_PROPERTY("header origin is the largest multiple of 2^(eTop) not above worldMin, for any sign", [] {
        const std::vector<sgh::InstanceIn> subject = genSmallScene();
        const int64_t dx = *rc::gen::inRange<int64_t>(-(int64_t{ 1 } << 29), int64_t{ 1 } << 29);
        const int64_t dy = *rc::gen::inRange<int64_t>(-(int64_t{ 1 } << 29), int64_t{ 1 } << 29);
        const int64_t dz = *rc::gen::inRange<int64_t>(-(int64_t{ 1 } << 29), int64_t{ 1 } << 29);
        const std::vector<sgh::InstanceIn> moved = translated(subject, dx, dy, dz);
        const sgh::BuildResult built = rcCleanBuild(moved, exactParams(1, false));
        const recordedRead rd = readRecorded(built.bytes);
        RC_ASSERT(rd.result.ok);
        RC_ASSERT(rd.assertCount == 0);
        const std::string ov = originViolation(rd.result.file, moved);
        if (!ov.empty())
        {
            RC_LOG() << ov << "\n";
        }
        RC_ASSERT(ov.empty());
    });
}

TEST(spatialHierarchy_roundtrip_degenerate_counts_read_and_cull)
{
    const bool avx2 = sgh::cpuHasAvx2();
    {
        const builtFile bf = buildAndRead("n=0", {}, exactParams(1, true));
        if (bf.ok)
        {
            const sgh::File& f = bf.file;
            EXPECT_EQ(f.version, sgh::FILE_VERSION);
            EXPECT_EQ(f.instanceCount, 0u);
            EXPECT_EQ(f.groupCount, 0u);
            EXPECT_EQ(f.nodeCount, 0u);
            EXPECT_EQ(f.levelCount, 0u);
            EXPECT_EQ(f.rootRef, sgh::CHILD_EMPTY);
            EXPECT_TRUE(isEmptyBox(f.rootBox));
            EXPECT_EQ(f.groupSlotBegin.size(), size_t{ 1 });
            if (!f.groupSlotBegin.empty())
            {
                EXPECT_EQ(f.groupSlotBegin[0], 0u);
            }
            EXPECT_TRUE(f.nodes.empty() && f.instanceBoxes.empty() && f.cullFlags.empty() && f.levelExp.empty());
            EXPECT_TRUE(f.groupLevel.empty() && f.slotInstance.empty() && f.slotKey.empty() && f.keyToSlot.empty());
            const sgh::BuildStats& s = bf.build.result.stats;
            EXPECT_TRUE(s.laneAreaQuantized == 0.0 && s.laneAreaFinal == 0.0 && s.instanceAreaQuantized == 0.0 && s.instanceAreaFinal == 0.0);
            EXPECT_TRUE(encodeFile(f) == bf.build.result.bytes);

            const assertRecorder recorder;
            splitMix64 rng{ 0xe0ull };
            sceneBounds b;
            std::vector<planeSet> sets = { uniformPlanes(1.0f), uniformPlanes(-1.0f), randomCameraFrustum(rng, b), randomHalfSpaces(rng, b) };
            for (const planeSet& ps : sets)
            {
                for (const sgh::CullPath path : { sgh::CullPath::Scalar, sgh::CullPath::Auto, sgh::CullPath::Avx2 })
                {
                    if (path == sgh::CullPath::Avx2 && !avx2)
                    {
                        continue;
                    }
                    const sgh::CullResult c = sgh::cullFrustum(f, ps.planes, path);
                    EXPECT_TRUE(c.ok);
                    EXPECT_TRUE(c.groupRanges.empty());
                    EXPECT_TRUE(c.leafRanges.empty());
                    EXPECT_EQ(c.nodesTested, 0u);
                }
            }
            EXPECT_EQ(recorder.count(), 0);
        }
        const recordedBuild again = buildRecorded({}, exactParams(16, false));
        EXPECT_TRUE(again.result.ok);
        EXPECT_TRUE(again.result.bytes == bf.build.result.bytes);
    }

    {
        const std::vector<sgh::InstanceIn> scene = { makeCube(1, 5, 5, 5, 10) };
        const builtFile bf = buildAndRead("n=1", scene, exactParams(1, true));
        if (bf.ok)
        {
            const sgh::File& f = bf.file;
            EXPECT_EQ(f.nodeCount, 0u);
            EXPECT_EQ(f.groupCount, 0u);
            EXPECT_EQ(f.rootRef, sgh::CHILD_INST_BIT | 0u);
            const assertRecorder recorder;
            const double lo[3] = { 5.0, 5.0, 5.0 };
            const double hi[3] = { 15.0, 15.0, 15.0 };
            const double outsideLo[3] = { 16.0, 5.0, 5.0 };
            const double outsideHi[3] = { 30.0, 15.0, 15.0 };
            const sgh::CullResult all = sgh::cullFrustum(f, uniformPlanes(1.0f).planes, sgh::CullPath::Scalar);
            const sgh::CullResult exact = sgh::cullFrustum(f, boxPlanes(lo, hi).planes, sgh::CullPath::Scalar);
            const sgh::CullResult none = sgh::cullFrustum(f, boxPlanes(outsideLo, outsideHi).planes, sgh::CullPath::Scalar);
            EXPECT_TRUE(all.ok && exact.ok && none.ok);
            EXPECT_TRUE(all.groupRanges.empty() && all.leafRanges.size() == 1);
            if (all.leafRanges.size() == 1)
            {
                EXPECT_TRUE(all.leafRanges[0].begin == 0 && all.leafRanges[0].end == 1);
            }
            EXPECT_EQ(exact.leafRanges.size(), size_t{ 1 });
            EXPECT_TRUE(none.leafRanges.empty() && none.groupRanges.empty());
            EXPECT_EQ(recorder.count(), 0);
        }
    }

    {
        const std::vector<sgh::InstanceIn> scene = { makeCube(1, 0, 0, 0, 10), makeCube(2, 2, 2, 2, 10) };
        const builtFile bf = buildAndRead("single chunk root", scene, exactParams(1, true));
        if (bf.ok)
        {
            const sgh::File& f = bf.file;
            EXPECT_EQ(f.nodeCount, 0u);
            EXPECT_EQ(f.groupCount, 1u);
            EXPECT_EQ(f.rootRef, sgh::CHILD_LEAF_BIT | 0u);
            const std::string fv = fileViolation(f, bf.build.result, scene, exactParams(1, true));
            if (!fv.empty())
            {
                SGH_TEST_FAIL("single chunk root: " + fv);
            }
            const assertRecorder recorder;
            const sgh::CullResult all = sgh::cullFrustum(f, uniformPlanes(1.0f).planes, sgh::CullPath::Scalar);
            EXPECT_TRUE(all.ok);
            EXPECT_TRUE(all.leafRanges.empty() && all.groupRanges.size() == 1);
            if (all.groupRanges.size() == 1)
            {
                EXPECT_TRUE(all.groupRanges[0].begin == 0 && all.groupRanges[0].end == 1);
            }
            const sgh::CullResult none = sgh::cullFrustum(f, uniformPlanes(-1.0f).planes, sgh::CullPath::Scalar);
            EXPECT_TRUE(none.ok && none.groupRanges.empty() && none.leafRanges.empty());
            EXPECT_EQ(recorder.count(), 0);
        }
    }

    {
        const std::vector<sgh::InstanceIn> scene = { makeCube(1, 0, 0, 0, 10), makeCube(2, 500, 0, 0, 10) };
        const builtFile bf = buildAndRead("two leaves", scene, exactParams(1, true));
        if (bf.ok)
        {
            const sgh::File& f = bf.file;
            EXPECT_EQ(f.nodeCount, 1u);
            EXPECT_EQ(f.rootRef, 0u);
            const double lo[3] = { 250.0, -100.0, -100.0 };
            const double hi[3] = { 1000.0, 100.0, 100.0 };
            const planeSet farHalf = boxPlanes(lo, hi);
            const assertRecorder recorder;
            for (const sgh::CullPath path : { sgh::CullPath::Scalar, sgh::CullPath::Avx2 })
            {
                if (path == sgh::CullPath::Avx2 && !avx2)
                {
                    continue;
                }
                const sgh::CullResult c = sgh::cullFrustum(f, farHalf.planes, path);
                cullTally tally;
                const std::string e = tallyCull(f, farHalf.planes, c, tally);
                if (!e.empty() || tally.falsePositives != 0 || tally.survivors != 1 || tally.emitted != 1)
                {
                    SGH_TEST_FAIL(std::format("two leaves far half: survivors {} emitted {} falsePositives {} ({})", tally.survivors, tally.emitted, tally.falsePositives, e));
                }
                EXPECT_EQ(c.nodesTested, 1u);
            }
            EXPECT_EQ(recorder.count(), 0);
        }
    }
}

TEST(spatialHierarchy_commutativity_empty_and_tiny_builds_identical_across_threads_and_order)
{
    const std::vector<std::vector<sgh::InstanceIn>> scenes = {
        {},
        { makeCube(1, 5, 5, 5, 10) },
        { makeCube(1, 0, 0, 0, 10), makeCube(2, 2, 2, 2, 10) },
        { makeCube(1, 0, 0, 0, 10), makeCube(2, 500, 0, 0, 10), makeCube(3, -500, 0, 0, 10) },
    };
    for (const std::vector<sgh::InstanceIn>& scene : scenes)
    {
        const recordedBuild ref = expectCleanBuild("tiny reference", scene, exactParams(1, false));
        std::vector<sgh::InstanceIn> reversed = scene;
        std::reverse(reversed.begin(), reversed.end());
        for (const uint32_t t : { 2u, 7u, 16u })
        {
            const recordedBuild b = expectCleanBuild("tiny threads", scene, exactParams(t, false));
            const recordedBuild r = expectCleanBuild("tiny reversed", reversed, exactParams(t, true));
            EXPECT_TRUE(b.result.bytes == ref.result.bytes);
            EXPECT_TRUE(r.result.bytes == ref.result.bytes);
            EXPECT_EQ(b.result.contentHash, ref.result.contentHash);
        }
    }
}

TEST(spatialHierarchy_invariant_slot_boxes_are_outward_rounded_sources)
{
    EXPECT_PROPERTY("file boxes contain the input doubles tightly, lie inside the quantized box, and every lane is the tight union of its child", [] {
        const std::vector<sgh::InstanceIn> scene = genFractionalScene();
        sgh::BuildParams params;
        params.quantShift = *rc::gen::element(0u, 3u, 8u, 16u);
        params.bvhWidth = *rc::gen::inRange<uint32_t>(2, 9);
        params.threadCount = *rc::gen::element(1u, 4u);
        const sgh::BuildResult built = rcCleanBuild(scene, params);
        const recordedRead rd = readRecorded(built.bytes);
        RC_ASSERT(rd.result.ok);
        RC_ASSERT(rd.assertCount == 0);
        const std::string fv = fileViolation(rd.result.file, built, scene, params);
        if (!fv.empty())
        {
            RC_LOG() << describe(params) << " " << fv << "\n";
        }
        RC_ASSERT(fv.empty());
    });
}

TEST(spatialHierarchy_invariant_shrink_stats_never_negative)
{
    EXPECT_PROPERTY("laneAreaFinal <= laneAreaQuantized and instanceAreaFinal <= instanceAreaQuantized", [] {
        const std::vector<sgh::InstanceIn> scene = genFractionalScene();
        sgh::BuildParams params;
        params.quantShift = *rc::gen::element(0u, 3u, 8u, 16u);
        params.bvhWidth = *rc::gen::inRange<uint32_t>(2, 9);
        const sgh::BuildResult built = rcCleanBuild(scene, params);
        const sgh::BuildStats& s = built.stats;
        RC_LOG() << "lane " << s.laneAreaFinal << " of " << s.laneAreaQuantized << ", instance " << s.instanceAreaFinal << " of " << s.instanceAreaQuantized << "\n";
        RC_ASSERT(s.laneAreaFinal >= 0.0);
        RC_ASSERT(s.instanceAreaFinal >= 0.0);
        RC_ASSERT(s.laneAreaFinal <= s.laneAreaQuantized);
        RC_ASSERT(s.instanceAreaFinal <= s.instanceAreaQuantized);
    });
}

TEST(spatialHierarchy_metamorphic_aligned_inputs_have_zero_shrink_fractional_strict)
{
    const std::vector<sgh::InstanceIn> aligned = uniformScene(500, 300, 3, 4, 0xa11ull);
    std::vector<sgh::InstanceIn> fractional = aligned;
    for (sgh::InstanceIn& in : fractional)
    {
        for (int a = 0; a < 3; ++a)
        {
            in.worldMin[a] += 0.25;
            in.worldMax[a] -= 0.25;
        }
    }
    for (const uint32_t qs : { 0u, 8u })
    {
        for (const uint32_t w : { 2u, 8u })
        {
            sgh::BuildParams params = exactParams(1, false);
            params.quantShift = qs;
            params.bvhWidth = w;
            const recordedBuild a = expectCleanBuild("aligned shrink", aligned, params);
            const sgh::BuildStats& sa = a.result.stats;
            if (sa.instanceAreaFinal != sa.instanceAreaQuantized || sa.laneAreaFinal != sa.laneAreaQuantized)
            {
                SGH_TEST_FAIL(std::format("aligned inputs [{}]: lane {} of {}, instance {} of {}; expected zero shrink",
                    describe(params), sa.laneAreaFinal, sa.laneAreaQuantized, sa.instanceAreaFinal, sa.instanceAreaQuantized));
            }
            EXPECT_TRUE(sa.instanceAreaQuantized > 0.0);
            if (qs == 0)
            {
                const recordedBuild f = expectCleanBuild("fractional shrink", fractional, params);
                const sgh::BuildStats& sf = f.result.stats;
                if (!(sf.instanceAreaFinal < sf.instanceAreaQuantized) || !(sf.laneAreaFinal < sf.laneAreaQuantized))
                {
                    SGH_TEST_FAIL(std::format("fractional inputs [{}]: lane {} of {}, instance {} of {}; expected a strict shrink",
                        describe(params), sf.laneAreaFinal, sf.laneAreaQuantized, sf.instanceAreaFinal, sf.instanceAreaQuantized));
                }
            }
        }
    }
}

TEST(spatialHierarchy_invariant_cull_superset_bench_scenes)
{
    struct cullScene
    {
        const char* name;
        std::vector<sgh::InstanceIn> instances;
    };
    std::vector<cullScene> scenes;
    scenes.push_back({ "uniform", uniformScene(800, 600, 4, 4, 0xc001ull) });
    scenes.push_back({ "clustered", clusteredScene(800, 8, 2000, 60, 32, 0xc002ull) });
    scenes.push_back({ "grid", gridScene(8, 16, 9) });
    scenes.push_back({ "stack", stackField(16, 20, 100, 10) });
    scenes.push_back({ "paired-grid", pairedGridScene() });
    for (const cullScene& scene : scenes)
    {
        for (const uint32_t w : { 8u, 4u, 2u })
        {
            sgh::BuildParams params = exactParams(1, false);
            params.bvhWidth = w;
            runCullSuite(scene.name, scene.instances, params, 24, 8, 0xf00ull + w);
        }
    }
    std::fflush(stdout);
}

TEST(spatialHierarchy_invariant_cull_superset_random_scenes)
{
    EXPECT_PROPERTY("cull emits every brute-force survivor, ranges are valid, Scalar == Avx2, raising d only adds slots", [] {
        const std::vector<sgh::InstanceIn> scene = genSmallScene();
        sgh::BuildParams params = exactParams(1, false);
        params.bvhWidth = *rc::gen::inRange<uint32_t>(2, 9);
        const sgh::BuildResult built = rcCleanBuild(scene, params);
        const recordedRead rd = readRecorded(built.bytes);
        RC_ASSERT(rd.result.ok);
        RC_ASSERT(rd.assertCount == 0);
        const sgh::File& file = rd.result.file;
        const std::string fv = fileViolation(file, built, scene, params);
        if (!fv.empty())
        {
            RC_LOG() << fv << "\n";
        }
        RC_ASSERT(fv.empty());

        const uint64_t seed = *rc::gen::arbitrary<uint64_t>();
        const std::vector<planeSet> sets = planeSetsFor(scene, 3, 2, seed);
        splitMix64 rng{ seed ^ 0x5bd1e995ull };
        const bool avx2 = sgh::cpuHasAvx2();
        const assertRecorder recorder;
        for (const planeSet& ps : sets)
        {
            cullTally tally;
            const sgh::CullResult cs = sgh::cullFrustum(file, ps.planes, sgh::CullPath::Scalar);
            const std::string miss = tallyCull(file, ps.planes, cs, tally);
            if (!miss.empty())
            {
                RC_LOG() << miss << "\n";
            }
            RC_ASSERT(miss.empty());
            RC_ASSERT(tally.falseNegatives == 0u);
            if (avx2)
            {
                const sgh::CullResult ca = sgh::cullFrustum(file, ps.planes, sgh::CullPath::Avx2);
                RC_ASSERT(sameCull(cs, ca));
            }
            const uint32_t planeIndex = static_cast<uint32_t>(rng.below(7));
            const float delta = static_cast<float>(rng.below(64) + 1) * 0.125f;
            const std::string raised = raisedPlaneViolation(file, ps, planeIndex, delta, sgh::CullPath::Scalar);
            if (!raised.empty())
            {
                RC_LOG() << raised << "\n";
            }
            RC_ASSERT(raised.empty());
        }
        RC_ASSERT(recorder.count() == 0);
    });
}

TEST(spatialHierarchy_bench_cull_false_positives)
{
    if (!benchEnabled())
    {
        return;
    }
    struct cullScene
    {
        const char* name;
        std::vector<sgh::InstanceIn> instances;
    };
    std::vector<cullScene> scenes;
    scenes.push_back({ "uniform", uniformScene(200000, 1200, 4, 4, 0xb001ull) });
    scenes.push_back({ "clustered", clusteredScene(100000, 200, 20000, 200, 32, 0xb002ull) });
    scenes.push_back({ "grid", gridScene(50, 7, 9) });
    scenes.push_back({ "dense-stack", stackField(256, 64, 100, 10) });
    for (const cullScene& scene : scenes)
    {
        sgh::BuildParams params = exactParams(8, false);
        runCullSuite(scene.name, scene.instances, params, 64, 16, 0xbe0ull);
    }
    for (const uint32_t w : { 8u, 2u })
    {
        sgh::BuildParams params = exactParams(8, false);
        params.bvhWidth = w;
        runCullSuite("skewed-chain", skewedChainScene(), params, 64, 16, 0xbe0ull);
    }
    std::fflush(stdout);
}

TEST(spatialHierarchy_commutativity_classify_scalar_matches_avx2)
{
    const bool avx2 = sgh::cpuHasAvx2();
    if (!avx2)
    {
        std::printf("    [sgh] CPU without AVX2: comparing scalar invariants only\n");
    }

    EXPECT_PROPERTY("classifyNodeScalar == classifyNodeAvx2 bit for bit, and the scalar result is well formed", [avx2] {
        const sgh::Node node = genLaneNode();
        const planeSet ps = genPlaneSet();
        const uint32_t activeMask = *rc::gen::inRange<uint32_t>(0, 256);
        const sgh::LaneClass scalar = sgh::classifyNodeScalar(node, ps.planes, activeMask);
        const std::string v = laneClassViolation(node, scalar, activeMask);
        if (!v.empty())
        {
            RC_LOG() << v << "\n";
        }
        RC_ASSERT(v.empty());
        if (avx2)
        {
            const sgh::LaneClass simd = sgh::classifyNodeAvx2(node, ps.planes, activeMask);
            RC_ASSERT(sameLaneClass(scalar, simd));
        }
    });

    splitMix64 rng{ 0xc1a55ull };
    const float components[] = { 0.0f, -0.0f, 1.0f, -1.0f, 0.5f, -2.0f };
    for (uint32_t filled = 2; filled <= sgh::NODE_WIDTH; ++filled)
    {
        sgh::Node node;
        for (uint32_t k = 0; k < sgh::NODE_WIDTH; ++k)
        {
            if (k < filled)
            {
                sgh::FloatBox b;
                for (int a = 0; a < 3; ++a)
                {
                    b.mn[a] = static_cast<float>(rng.below(200) - 100);
                    b.mx[a] = b.mn[a] + static_cast<float>(rng.below(50));
                }
                setLane(node, k, b);
                node.childRef[k] = sgh::CHILD_INST_BIT | k;
            }
            else
            {
                setLane(node, k, emptyBox());
                node.childRef[k] = sgh::CHILD_EMPTY;
            }
        }
        for (uint32_t trial = 0; trial < 64; ++trial)
        {
            planeSet ps;
            for (sgh::Plane& p : ps.planes)
            {
                p.nx = components[rng.below(6)];
                p.ny = components[rng.below(6)];
                p.nz = components[rng.below(6)];
                p.d = static_cast<float>(rng.below(400) - 200);
            }
            const uint32_t activeMask = static_cast<uint32_t>(rng.below(64));
            const sgh::LaneClass scalar = sgh::classifyNodeScalar(node, ps.planes, activeMask);
            const std::string v = laneClassViolation(node, scalar, activeMask);
            if (!v.empty())
            {
                SGH_TEST_FAIL(std::format("{} filled lanes trial {}: {}", filled, trial, v));
            }
            if (avx2 && !sameLaneClass(scalar, sgh::classifyNodeAvx2(node, ps.planes, activeMask)))
            {
                SGH_TEST_FAIL(std::format("{} filled lanes trial {}: Scalar and Avx2 lane classes differ", filled, trial));
            }
        }
    }
}

TEST(spatialHierarchy_invariant_classify_empty_lanes_outside_and_masks_subset)
{
    sgh::Node empty;
    for (uint32_t k = 0; k < sgh::NODE_WIDTH; ++k)
    {
        setLane(empty, k, emptyBox());
        empty.childRef[k] = sgh::CHILD_EMPTY;
    }
    const double unitLo[3] = { -1.0, -1.0, -1.0 };
    const double unitHi[3] = { 1.0, 1.0, 1.0 };
    const planeSet sets[] = { uniformPlanes(1.0f), uniformPlanes(0.0f), uniformPlanes(-1.0f), boxPlanes(unitLo, unitHi) };
    for (const planeSet& ps : sets)
    {
        for (uint32_t mask = 0; mask < 64; ++mask)
        {
            const sgh::LaneClass scalar = sgh::classifyNodeScalar(empty, ps.planes, mask);
            const uint32_t expectedOutside = mask != 0 ? 0xFFu : 0u;
            if (scalar.outsideBits != expectedOutside)
            {
                SGH_TEST_FAIL(std::format("empty node mask {}: outsideBits {:#x}, expected {:#x}", mask, scalar.outsideBits, expectedOutside));
            }
            const std::string v = laneClassViolation(empty, scalar, mask);
            if (!v.empty())
            {
                SGH_TEST_FAIL(std::format("empty node mask {}: {}", mask, v));
            }
            if (sgh::cpuHasAvx2() && !sameLaneClass(scalar, sgh::classifyNodeAvx2(empty, ps.planes, mask)))
            {
                SGH_TEST_FAIL(std::format("empty node mask {}: Scalar and Avx2 differ", mask));
            }
        }
    }
}

TEST(spatialHierarchy_invariant_zero_normal_plane_keeps_everything)
{
    const std::vector<sgh::InstanceIn> scene = pairedGridScene();
    sgh::BuildParams params = exactParams(1, false);
    params.bvhWidth = 2;
    const builtFile bf = buildAndRead("paired grid", scene, params);
    if (!bf.ok)
    {
        return;
    }
    const sgh::File& f = bf.file;
    const assertRecorder recorder;
    for (const float d : { 1.0f, 0.0f, -0.0f, 1.0e30f })
    {
        planeSet ps = uniformPlanes(1.0f);
        ps.planes[3].d = d;
        for (const sgh::CullPath path : { sgh::CullPath::Scalar, sgh::CullPath::Auto })
        {
            const sgh::CullResult c = sgh::cullFrustum(f, ps.planes, path);
            EXPECT_TRUE(c.ok);
            const bool fullGroups = f.groupCount == 0 ? c.groupRanges.empty()
                : (c.groupRanges.size() == 1 && c.groupRanges[0].begin == 0 && c.groupRanges[0].end == f.groupCount);
            const bool fullLeaves = f.groupSlotBegin.back() == f.instanceCount ? c.leafRanges.empty()
                : (c.leafRanges.size() == 1 && c.leafRanges[0].begin == f.groupSlotBegin.back() && c.leafRanges[0].end == f.instanceCount);
            if (!fullGroups || !fullLeaves || c.nodesTested != 0)
            {
                SGH_TEST_FAIL(std::format("zero-normal plane with d={}: not a single full range (nodesTested {})", d, c.nodesTested));
            }
        }
    }
    for (const float d : { -1.0f, -1.0e-30f })
    {
        planeSet ps = uniformPlanes(1.0f);
        ps.planes[5].d = d;
        const sgh::CullResult c = sgh::cullFrustum(f, ps.planes, sgh::CullPath::Scalar);
        EXPECT_TRUE(c.ok);
        EXPECT_TRUE(c.groupRanges.empty() && c.leafRanges.empty());
    }
    EXPECT_EQ(recorder.count(), 0);
}

TEST(spatialHierarchy_roundtrip_readfile_matches_build_stats_and_inputs)
{
    EXPECT_PROPERTY("readFile(build) decodes the stats, the cull flags, the key mapping and re-encodes to the same bytes", [] {
        const std::vector<sgh::InstanceIn> scene = genFractionalScene();
        sgh::BuildParams params;
        params.quantShift = *rc::gen::element(0u, 8u);
        params.bvhWidth = *rc::gen::inRange<uint32_t>(2, 9);
        const sgh::BuildResult built = rcCleanBuild(scene, params);
        const recordedRead first = readRecorded(built.bytes);
        const recordedRead second = readRecorded(built.bytes);
        RC_ASSERT(first.result.ok);
        RC_ASSERT(second.result.ok);
        RC_ASSERT(first.assertCount == 0 && second.assertCount == 0);
        const std::string fv = fileViolation(first.result.file, built, scene, params);
        if (!fv.empty())
        {
            RC_LOG() << fv << "\n";
        }
        RC_ASSERT(fv.empty());
        RC_ASSERT(encodeFile(first.result.file) == built.bytes);
        RC_ASSERT(encodeFile(second.result.file) == built.bytes);
    });
}

TEST(spatialHierarchy_roundtrip_level_id_and_header_fields_survive)
{
    const std::vector<sgh::InstanceIn> scene = clusteredScene(300, 4, 500, 30, 16, 0x1d1dull);
    for (const uint32_t levelId : { 0u, 7u, 0xFFFFFFFEu })
    {
        sgh::BuildParams params;
        params.quantShift = 5;
        params.bvhWidth = 6;
        sgh::BuildResult built;
        int asserts = 0;
        {
            const assertRecorder recorder;
            built = sgh::build(scene, levelId, params);
            asserts = recorder.count();
        }
        EXPECT_EQ(asserts, 0);
        EXPECT_TRUE(built.ok);
        const recordedRead rd = readRecorded(built.bytes);
        EXPECT_TRUE(rd.result.ok);
        EXPECT_EQ(rd.result.file.levelId, levelId);
        EXPECT_EQ(rd.result.file.quantShift, 5u);
        EXPECT_TRUE(encodeFile(rd.result.file) == built.bytes);
        const std::string fv = fileViolation(rd.result.file, built, scene, params);
        if (!fv.empty())
        {
            SGH_TEST_FAIL(std::format("levelId {}: {}", levelId, fv));
        }
    }
}

TEST(spatialHierarchy_idempotence_read_and_cull_twice_identical)
{
    const std::vector<sgh::InstanceIn> scene = uniformScene(600, 400, 4, 4, 0x2e2eull);
    sgh::BuildParams params = exactParams(1, false);
    params.bvhWidth = 4;
    const builtFile bf = buildAndRead("read twice", scene, params);
    if (!bf.ok)
    {
        return;
    }
    const recordedRead again = readRecorded(bf.build.result.bytes);
    EXPECT_TRUE(again.result.ok);
    EXPECT_TRUE(encodeFile(again.result.file) == encodeFile(bf.file));
    const std::vector<planeSet> sets = planeSetsFor(scene, 16, 4, 0x77ull);
    const assertRecorder recorder;
    for (size_t i = 0; i < sets.size(); ++i)
    {
        for (const sgh::CullPath path : { sgh::CullPath::Scalar, sgh::CullPath::Auto })
        {
            const sgh::CullResult a = sgh::cullFrustum(bf.file, sets[i].planes, path);
            const sgh::CullResult b = sgh::cullFrustum(bf.file, sets[i].planes, path);
            const sgh::CullResult c = sgh::cullFrustum(again.result.file, sets[i].planes, path);
            if (!sameCull(a, b) || !sameCull(a, c))
            {
                SGH_TEST_FAIL(std::format("frustum {}: repeated cull results differ", i));
            }
        }
    }
    EXPECT_EQ(recorder.count(), 0);
}

TEST(spatialHierarchy_fuzz_truncated_files_rejected)
{
    const std::vector<std::vector<sgh::InstanceIn>> smallScenes = {
        { makeCube(1, 5, 5, 5, 10) },
        { makeCube(1, 0, 0, 0, 10), makeCube(2, 500, 0, 0, 10) },
        { makeCube(1, 0, 0, 0, 10), makeCube(2, 2, 2, 2, 10) },
    };
    for (const std::vector<sgh::InstanceIn>& scene : smallScenes)
    {
        const recordedBuild b = expectCleanBuild("truncation base", scene, exactParams(1, false));
        if (!b.result.ok)
        {
            continue;
        }
        for (size_t length = 0; length < b.result.bytes.size(); ++length)
        {
            const std::vector<uint8_t> cut(b.result.bytes.begin(), b.result.bytes.begin() + static_cast<std::ptrdiff_t>(length));
            expectRejected(std::format("n={} truncated to {} of {} bytes", scene.size(), length, b.result.bytes.size()), cut);
        }
    }

    const recordedBuild empty = expectCleanBuild("empty truncation base", {}, exactParams(1, false));
    for (size_t length = 0; length < empty.result.bytes.size(); ++length)
    {
        const std::vector<uint8_t> cut(empty.result.bytes.begin(), empty.result.bytes.begin() + static_cast<std::ptrdiff_t>(length));
        expectRejected(std::format("empty file truncated to {} bytes", length), cut);
    }

    sgh::BuildParams params = exactParams(1, false);
    params.bvhWidth = 2;
    const recordedBuild big = expectCleanBuild("paired grid truncation base", pairedGridScene(), params);
    if (big.result.ok)
    {
        const std::vector<uint8_t>& bytes = big.result.bytes;
        std::vector<size_t> lengths = { 0, 1, 3, 4, 95, 96, TABLE_END - 1, TABLE_END, bytes.size() - 1 };
        for (uint32_t i = 0; i < sgh::SECTION_COUNT; ++i)
        {
            const sgh::SectionEntry e = entryAt(bytes, i);
            lengths.push_back(static_cast<size_t>(e.offset));
            lengths.push_back(static_cast<size_t>(e.offset + e.size / 2));
            if (e.offset + e.size >= 1)
            {
                lengths.push_back(static_cast<size_t>(e.offset + e.size - 1));
            }
        }
        for (const size_t length : lengths)
        {
            if (length >= bytes.size())
            {
                continue;
            }
            const std::vector<uint8_t> cut(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(length));
            expectRejected(std::format("paired grid truncated to {} of {} bytes", length, bytes.size()), cut);
        }
    }
}

TEST(spatialHierarchy_fuzz_section_corruption_rejected)
{
    sgh::BuildParams params = exactParams(1, false);
    params.bvhWidth = 2;
    const recordedBuild b = expectCleanBuild("corruption base", pairedGridScene(), params);
    if (!b.result.ok)
    {
        return;
    }
    const std::vector<uint8_t>& bytes = b.result.bytes;
    const recordedRead control = readRecorded(bytes);
    EXPECT_TRUE(control.result.ok);
    if (!control.result.ok)
    {
        return;
    }
    const sgh::File& file = control.result.file;
    {
        std::vector<uint8_t> recrc = bytes;
        rewriteHeaderCrc(recrc);
        EXPECT_TRUE(recrc == bytes);
    }
    for (uint32_t i = 0; i < sgh::SECTION_COUNT; ++i)
    {
        const sgh::SectionEntry e = entryAt(bytes, i);
        const bool lastSection = e.offset + e.size == bytes.size();
        EXPECT_TRUE(e.size > 0);
        if (e.size > 0)
        {
            for (const uint64_t at : { uint64_t{ 0 }, e.size / 2, e.size - 1 })
            {
                std::vector<uint8_t> m = bytes;
                m[static_cast<size_t>(e.offset + at)] ^= 0x5Au;
                expectRejectedWith(std::format("section {} byte {} flipped", i, at), m, std::format("section {} CRC mismatch", i));
            }
        }
        {
            sgh::SectionEntry x = e;
            x.offset -= 1;
            expectRejectedWith(std::format("section {} offset - 1 misaligned", i), withEntry(bytes, i, x), std::format("section {} offset is misaligned", i));
        }
        if (!lastSection)
        {
            sgh::SectionEntry x = e;
            x.offset += 1;
            expectRejectedWith(std::format("section {} offset + 1 misaligned", i), withEntry(bytes, i, x), std::format("section {} offset is misaligned", i));
        }
        {
            sgh::SectionEntry x = e;
            x.size += SECTION_ELEMENT_SIZE[i];
            if (lastSection)
            {
                expectRejectedWith(std::format("section {} size one element too large runs past the file end", i), withEntry(bytes, i, x), std::format("section {} exceeds the file size", i));
            }
            else
            {
                expectRejectedWith(std::format("section {} size one element too large", i), withEntry(bytes, i, x), sectionSizeError(i, x.size));
            }
        }
        if (e.size >= SECTION_ELEMENT_SIZE[i])
        {
            sgh::SectionEntry x = e;
            x.size -= SECTION_ELEMENT_SIZE[i];
            expectRejectedWith(std::format("section {} size one element too small", i), withEntry(bytes, i, x), sectionSizeError(i, x.size));
        }
        {
            sgh::SectionEntry x = e;
            x.alignment = e.alignment == 64 ? 16u : 64u;
            expectRejectedWith(std::format("section {} alignment changed", i), withEntry(bytes, i, x), std::format("section {} has unexpected alignment {}", i, x.alignment));
        }
        {
            sgh::SectionEntry x = e;
            x.crc ^= 1u;
            expectRejectedWith(std::format("section {} crc changed", i), withEntry(bytes, i, x), std::format("section {} CRC mismatch", i));
        }
        {
            sgh::SectionEntry x = e;
            x.offset = (std::numeric_limits<uint64_t>::max)() - 63;
            expectRejectedWith(std::format("section {} offset near 2^64", i), withEntry(bytes, i, x), std::format("section {} exceeds the file size", i));
        }
        {
            sgh::SectionEntry x = e;
            x.size = (std::numeric_limits<uint64_t>::max)();
            expectRejectedWith(std::format("section {} size 2^64-1", i), withEntry(bytes, i, x), std::format("section {} exceeds the file size", i));
        }
    }
    EXPECT_TRUE(entryAt(bytes, sgh::SECTION_COUNT - 1).offset + entryAt(bytes, sgh::SECTION_COUNT - 1).size == bytes.size());

    for (const uint32_t version : { 0u, sgh::FILE_VERSION - 1, sgh::FILE_VERSION + 1, 0xFFFFFFFFu })
    {
        expectRejectedWith(std::format("version {}", version), withU32(bytes, HEADER_VERSION_AT, version), std::format("unsupported version {}", version));
    }
    for (const uint32_t count : { 0u, 8u, 10u, 0xFFFFFFFFu })
    {
        expectRejectedWith(std::format("section count {}", count), withU32(bytes, HEADER_SECTION_COUNT_AT, count), std::format("unexpected section count {}", count));
    }
    for (size_t at = 0; at < 4; ++at)
    {
        std::vector<uint8_t> m = bytes;
        m[at] ^= 0x20u;
        expectRejectedWith(std::format("magic byte {} changed", at), m, "bad magic");
    }

    for (const uint32_t shift : { 17u, 0xFFFFFFFFu })
    {
        expectRejectedWith(std::format("quantShift {}", shift), withU32(bytes, HEADER_QUANT_SHIFT_AT, shift), QUANT_SHIFT_BAD);
        std::vector<uint8_t> stale = bytes;
        putU32(stale, HEADER_QUANT_SHIFT_AT, shift);
        expectRejectedWith(std::format("quantShift {} without a CRC rewrite", shift), stale, QUANT_SHIFT_BAD);
    }
    {
        const recordedRead edge = readRecorded(withU32(bytes, HEADER_QUANT_SHIFT_AT, 16u));
        if (!edge.result.ok)
        {
            SGH_TEST_FAIL("quantShift 16 with a rewritten CRC was rejected: " + edge.result.error);
        }
        EXPECT_EQ(edge.assertCount, 0);
    }

    struct countField
    {
        size_t at;
        uint32_t section;
        size_t elementSize;
    };
    const countField counts[] = {
        { HEADER_LEVEL_COUNT_AT, static_cast<uint32_t>(sgh::SectionId::LevelExp), sizeof(uint32_t) },
        { HEADER_INSTANCE_COUNT_AT, static_cast<uint32_t>(sgh::SectionId::InstanceBoxes), sizeof(sgh::FloatBox) },
        { HEADER_GROUP_COUNT_AT, static_cast<uint32_t>(sgh::SectionId::GroupSlotBegin), sizeof(uint32_t) },
        { HEADER_NODE_COUNT_AT, static_cast<uint32_t>(sgh::SectionId::Nodes), sizeof(sgh::Node) },
    };
    for (const countField& c : counts)
    {
        const uint32_t v = u32At(bytes, c.at);
        const std::string expected = sectionSizeError(c.section, entryAt(bytes, c.section).size);
        expectRejectedWith(std::format("header count at {} incremented", c.at), withU32(bytes, c.at, v + 1), expected);
        expectRejectedWith(std::format("header count at {} set to 2^32-1", c.at), withU32(bytes, c.at, 0xFFFFFFFFu), expected);
    }

    const uint32_t depth = file.maxDepth;
    const uint32_t nodeCount = file.nodeCount;
    EXPECT_EQ(depth, decodedTreeDepth(file));
    EXPECT_TRUE(depth >= 2 && depth < nodeCount);
    expectRejectedWith("maxDepth = nodeCount + 1", withU32(bytes, HEADER_MAX_DEPTH_AT, nodeCount + 1), DEPTH_EXCEEDS_NODES);
    expectRejectedWith("maxDepth = 2^32-1", withU32(bytes, HEADER_MAX_DEPTH_AT, 0xFFFFFFFFu), DEPTH_EXCEEDS_NODES);
    expectRejectedWith("nodeCount lowered below maxDepth", withU32(bytes, HEADER_NODE_COUNT_AT, depth - 1), DEPTH_EXCEEDS_NODES);
    if (depth + 1 <= nodeCount)
    {
        expectRejectedWith("maxDepth = treeDepth + 1", withU32(bytes, HEADER_MAX_DEPTH_AT, depth + 1), DEPTH_MISMATCH);
    }
    if (depth >= 1)
    {
        expectRejectedWith("maxDepth = treeDepth - 1", withU32(bytes, HEADER_MAX_DEPTH_AT, depth - 1), DEPTH_MISMATCH);
    }
    expectRejectedWith("maxDepth = 0 with nodes", withU32(bytes, HEADER_MAX_DEPTH_AT, 0u), DEPTH_MISMATCH);
    expectRejectedWith("maxDepth = nodeCount", withU32(bytes, HEADER_MAX_DEPTH_AT, nodeCount), DEPTH_MISMATCH);

    for (size_t at = 8; at < TABLE_END; ++at)
    {
        std::vector<uint8_t> m = bytes;
        m[at] ^= 0x01u;
        std::string expected = HEADER_CRC_BAD;
        if (at >= HEADER_QUANT_SHIFT_AT && at < HEADER_QUANT_SHIFT_AT + 4 && u32At(m, HEADER_QUANT_SHIFT_AT) > 16)
        {
            expected = QUANT_SHIFT_BAD;
        }
        else if (at >= HEADER_SECTION_COUNT_AT && at < HEADER_SECTION_COUNT_AT + 4)
        {
            expected = std::format("unexpected section count {}", u32At(m, HEADER_SECTION_COUNT_AT));
        }
        expectRejectedWith(std::format("header byte {} flipped without a CRC rewrite", at), m, expected);
    }
}

TEST(spatialHierarchy_fuzz_structural_mutations_rejected)
{
    sgh::BuildParams params = exactParams(1, false);
    params.bvhWidth = 2;
    const builtFile bf = buildAndRead("structural base", pairedGridScene(), params);
    if (!bf.ok)
    {
        return;
    }
    const sgh::File& base = bf.file;
    if (encodeFile(base) != bf.build.result.bytes)
    {
        SGH_TEST_FAIL("test encoder does not reproduce the builder's bytes; structural mutations would be meaningless");
        return;
    }
    if (base.nodes.empty())
    {
        SGH_TEST_FAIL("structural base has no nodes");
        return;
    }
    const laneRef nodeLane = findLane(base, laneKind::nodeChild);
    const laneRef groupLane = findLane(base, laneKind::group);
    const laneRef instLane = findLane(base, laneKind::instance);
    const laneRef emptyLane = findLane(base, laneKind::empty);
    EXPECT_TRUE(nodeLane.found);
    EXPECT_TRUE(groupLane.found);
    EXPECT_TRUE(instLane.found);
    EXPECT_TRUE(emptyLane.found);
    EXPECT_TRUE(base.groupCount >= 2);
    EXPECT_TRUE(base.instanceCount - base.groupSlotBegin.back() >= 2);
    EXPECT_TRUE(base.groupSlotBegin.back() > 0);

    const uint32_t N = base.instanceCount;
    const uint32_t G = base.groupCount;
    const sgh::Node& root = base.nodes[0];
    bool rootLayout = base.nodeCount >= 3 && isNodeChild(root.childRef[0]) && root.childRef[1] != sgh::CHILD_EMPTY;
    for (uint32_t k = 2; k < sgh::NODE_WIDTH; ++k)
    {
        rootLayout = rootLayout && root.childRef[k] == sgh::CHILD_EMPTY && root.groupBegin[k] == G && root.leafBegin[k] == N;
    }
    rootLayout = rootLayout && root.groupBegin[sgh::NODE_WIDTH] == G && root.leafBegin[sgh::NODE_WIDTH] == N;
    EXPECT_TRUE(rootLayout);

    std::vector<namedFile> mutations;
    if (nodeLane.found)
    {
        const uint32_t n = nodeLane.node;
        const uint32_t k = nodeLane.lane;
        const uint32_t child = base.nodes[n].childRef[k];
        {
            sgh::File m = base;
            m.nodes[n].childRef[k] = n;
            mutations.push_back({ "node child ref points at its own node", m, invalidRefError(n, k, n) });
        }
        if (n > 0)
        {
            sgh::File m = base;
            m.nodes[n].childRef[k] = n - 1;
            mutations.push_back({ "node child ref points backwards", m, invalidRefError(n, k, n - 1) });
        }
        {
            sgh::File m = base;
            m.nodes[n].childRef[k] = base.nodeCount;
            mutations.push_back({ "node child ref equals nodeCount", m, invalidRefError(n, k, base.nodeCount) });
        }
        {
            sgh::File m = base;
            m.nodes[n].childRef[k] = sgh::CHILD_INST_BIT - 1;
            mutations.push_back({ "node child ref far out of range", m, invalidRefError(n, k, sgh::CHILD_INST_BIT - 1) });
        }
        {
            sgh::File m = base;
            const uint32_t other = (k + 1) % sgh::NODE_WIDTH;
            m.nodes[n].childRef[other] = child;
            setLane(m.nodes[n], other, laneOf(base.nodes[n], k));
            mutations.push_back({ "two lanes of one node share a child (the second lane's ranges cannot match it)", m, laneError(n, other, RANGES_MISMATCH) });
        }
        {
            sgh::File m = base;
            m.nodes[n].childRef[k] = sgh::CHILD_EMPTY;
            setLane(m.nodes[n], k, emptyBox());
            mutations.push_back({ "a node child lane is emptied but keeps its ranges", m, laneError(n, k, RANGES_MISMATCH) });
        }
        {
            sgh::File m = base;
            m.nodes[n].minX[k] = std::numeric_limits<float>::quiet_NaN();
            mutations.push_back({ "a filled lane has a NaN box", m, laneError(n, k, LANE_BOX_BAD) });
        }
        {
            sgh::File m = base;
            m.nodes[n].minY[k] = m.nodes[n].maxY[k] + 1.0f;
            mutations.push_back({ "a filled lane has an inverted box", m, laneError(n, k, LANE_BOX_BAD) });
        }
        {
            sgh::File m = base;
            m.nodes[n].maxZ[k] = FLOAT_INF;
            mutations.push_back({ "a filled lane has an infinite box", m, laneError(n, k, LANE_BOX_BAD) });
        }
    }
    if (rootLayout)
    {
        const uint32_t extra = base.nodeCount;
        {
            sgh::File m = base;
            m.nodes.push_back(emptyNodeAt(G, N));
            m.nodeCount += 1;
            mutations.push_back({ "an extra node no lane references (unreachable node)", m, std::format("node {} is unreachable", extra) });
        }
        {
            sgh::File m = base;
            m.nodes.push_back(emptyNodeAt(G, N));
            m.nodeCount += 1;
            for (const uint32_t lane : { 2u, 3u })
            {
                m.nodes[0].childRef[lane] = extra;
                setLane(m.nodes[0], lane, laneOf(base.nodes[0], 0));
            }
            mutations.push_back({ "two root lanes reference one node (more than one parent)", m, std::format("node {} has more than one parent", extra) });
        }
    }
    if (groupLane.found)
    {
        const uint32_t n = groupLane.node;
        const uint32_t k = groupLane.lane;
        const uint32_t g = base.nodes[n].childRef[k] & ~sgh::CHILD_LEAF_BIT;
        if (G >= 2)
        {
            sgh::File m = base;
            m.nodes[n].childRef[k] = sgh::CHILD_LEAF_BIT | ((g + 1) % G);
            mutations.push_back({ "group lane points at another group", m, laneError(n, k, RANGES_MISMATCH) });
        }
        {
            sgh::File m = base;
            m.nodes[n].childRef[k] = sgh::CHILD_LEAF_BIT | G;
            mutations.push_back({ "group lane ref out of range", m, invalidRefError(n, k, sgh::CHILD_LEAF_BIT | G) });
        }
    }
    if (instLane.found)
    {
        const uint32_t n = instLane.node;
        const uint32_t k = instLane.lane;
        const uint32_t slot = base.nodes[n].childRef[k] & ~sgh::CHILD_INST_BIT;
        {
            sgh::File m = base;
            m.nodes[n].childRef[k] = sgh::CHILD_INST_BIT | N;
            mutations.push_back({ "instance lane slot out of range", m, invalidRefError(n, k, sgh::CHILD_INST_BIT | N) });
        }
        {
            sgh::File m = base;
            const uint32_t leafBegin = base.groupSlotBegin.back();
            const uint32_t leafCount = N - leafBegin;
            if (leafCount >= 2)
            {
                m.nodes[n].childRef[k] = sgh::CHILD_INST_BIT | (leafBegin + (slot - leafBegin + 1) % leafCount);
                mutations.push_back({ "instance lane points at another slot", m, laneError(n, k, RANGES_MISMATCH) });
            }
        }
        if (base.groupSlotBegin.back() > 0)
        {
            sgh::File m = base;
            m.nodes[n].childRef[k] = sgh::CHILD_INST_BIT | 0u;
            mutations.push_back({ "instance lane points at a group slot", m, laneError(n, k, RANGES_MISMATCH) });
        }
    }
    if (emptyLane.found)
    {
        const uint32_t n = emptyLane.node;
        const uint32_t k = emptyLane.lane;
        {
            sgh::File m = base;
            setLane(m.nodes[n], k, laneOf(base.nodes[0], 0));
            mutations.push_back({ "empty lane carries a finite box", m, laneError(n, k, EMPTY_LANE_BOX) });
        }
        {
            sgh::File m = base;
            for (uint32_t j = k + 1; j <= sgh::NODE_WIDTH; ++j)
            {
                m.nodes[n].leafBegin[j] += 1;
            }
            mutations.push_back({ "empty lane carries a non-empty leaf range", m, laneError(n, k, RANGES_MISMATCH) });
        }
        {
            sgh::File m = base;
            for (uint32_t j = k + 1; j <= sgh::NODE_WIDTH; ++j)
            {
                m.nodes[n].groupBegin[j] += 1;
            }
            mutations.push_back({ "empty lane carries a non-empty group range", m, laneError(n, k, RANGES_MISMATCH) });
        }
    }
    bool leafDecrease = false;
    bool groupDecrease = false;
    for (uint32_t n = 0; n < base.nodeCount; ++n)
    {
        for (uint32_t k = 0; k + 1 < sgh::NODE_WIDTH; ++k)
        {
            const sgh::Node& node = base.nodes[n];
            if (!leafDecrease && node.leafBegin[k] >= 1 && node.leafBegin[k] < node.leafBegin[k + 1])
            {
                sgh::File m = base;
                m.nodes[n].leafBegin[k + 1] = node.leafBegin[k] - 1;
                mutations.push_back({ "a lane's leaf end drops below its begin", m, laneError(n, k, NOT_MONOTONIC) });
                leafDecrease = true;
            }
            if (!groupDecrease && node.groupBegin[k] >= 1 && node.groupBegin[k] < node.groupBegin[k + 1])
            {
                sgh::File m = base;
                m.nodes[n].groupBegin[k + 1] = node.groupBegin[k] - 1;
                mutations.push_back({ "a lane's group end drops below its begin", m, laneError(n, k, NOT_MONOTONIC) });
                groupDecrease = true;
            }
        }
    }
    EXPECT_TRUE(leafDecrease);
    EXPECT_TRUE(groupDecrease);
    if (rootLayout)
    {
        {
            sgh::File m = base;
            m.nodes[0].groupBegin[0] = 1;
            const std::string expected = root.groupBegin[1] >= 1 ? laneError(0, 0, RANGES_MISMATCH) : laneError(0, 0, NOT_MONOTONIC);
            mutations.push_back({ "root group begin set to 1 (root lane 0 trips first)", m, expected });
        }
        {
            sgh::File m = base;
            m.nodes[0].leafBegin[sgh::NODE_WIDTH] = N - 1;
            mutations.push_back({ "root leaf end set to N - 1 (root lane 7 trips first)", m, laneError(0, sgh::NODE_WIDTH - 1, NOT_MONOTONIC) });
        }
        {
            sgh::File m = base;
            m.nodes[0].childRef[0] = sgh::CHILD_EMPTY;
            setLane(m.nodes[0], 0, emptyBox());
            m.nodes[0].groupBegin[0] = root.groupBegin[1];
            m.nodes[0].leafBegin[0] = root.leafBegin[1];
            mutations.push_back({ "root's first lane dropped, span does not start at 0", m, ROOT_SPAN_BAD });
        }
        {
            sgh::File m = base;
            m.nodes[0].childRef[1] = sgh::CHILD_EMPTY;
            setLane(m.nodes[0], 1, emptyBox());
            for (uint32_t j = 2; j <= sgh::NODE_WIDTH; ++j)
            {
                m.nodes[0].groupBegin[j] = root.groupBegin[1];
                m.nodes[0].leafBegin[j] = root.leafBegin[1];
            }
            mutations.push_back({ "root's last lane dropped, span stops short", m, ROOT_SPAN_BAD });
        }
    }
    {
        sgh::File m = base;
        m.rootRef = 1;
        mutations.push_back({ "rootRef is node 1", m, ROOT_REF_NOT_NODE0 });
    }
    {
        sgh::File m = base;
        m.rootRef = sgh::CHILD_LEAF_BIT | 0u;
        mutations.push_back({ "rootRef is a group although nodes exist", m, ROOT_REF_NOT_NODE0 });
    }
    {
        sgh::File m = base;
        m.rootBox.mn[1] = std::numeric_limits<float>::quiet_NaN();
        mutations.push_back({ "root box NaN", m, ROOT_BOX_BAD });
    }
    {
        sgh::File m = base;
        m.rootBox.mn[0] = m.rootBox.mx[0] + 1.0f;
        mutations.push_back({ "root box inverted", m, ROOT_BOX_BAD });
    }
    {
        sgh::File m = base;
        m.rootBox.mx[2] = FLOAT_INF;
        mutations.push_back({ "root box infinite", m, ROOT_BOX_BAD });
    }
    {
        sgh::File m = base;
        m.rootBox = emptyBox();
        mutations.push_back({ "root box empty with instances", m, ROOT_BOX_BAD });
    }
    if (N >= 2)
    {
        sgh::File m = base;
        std::swap(m.keyToSlot[0], m.keyToSlot[1]);
        mutations.push_back({ "key table out of order", m, "key table is not strictly increasing" });
    }
    {
        sgh::File m = base;
        m.keyToSlot[0].slot = N;
        mutations.push_back({ "key table slot out of range", m, "key table slot is out of range" });
    }
    if (N >= 2)
    {
        sgh::File m = base;
        m.keyToSlot[1].key = m.keyToSlot[0].key;
        mutations.push_back({ "key table has a duplicate key", m, "key table is not strictly increasing" });
    }
    {
        sgh::File m = base;
        m.groupSlotBegin[0] = 1;
        mutations.push_back({ "group slot table does not start at 0", m, "group slot table does not start at 0" });
    }
    {
        sgh::File m = base;
        m.groupSlotBegin.back() = N + 1;
        mutations.push_back({ "group slot table exceeds N", m, "group slot table exceeds the instance count" });
    }
    if (G >= 2)
    {
        sgh::File m = base;
        m.groupSlotBegin[1] = m.groupSlotBegin[2] + 1;
        mutations.push_back({ "group slot table decreases", m, "group slot table is decreasing" });
    }
    {
        sgh::File m = base;
        m.version = sgh::FILE_VERSION + 1;
        mutations.push_back({ "re-encoded with the next version", m, std::format("unsupported version {}", sgh::FILE_VERSION + 1) });
    }

    for (const namedFile& nf : mutations)
    {
        expectRejectedWith(nf.name, encodeFile(nf.file), nf.expected);
    }
    EXPECT_TRUE(mutations.size() >= 25);

    expectRootBoxFaceMovesRejected("node root", base);
    expectInstanceBoxCorruptionsRejected("node root", base, 0);
    expectInstanceBoxCorruptionsRejected("node root", base, N - 1);

    const builtFile chunk = buildAndRead("single chunk", { makeCube(1, 0, 0, 0, 10), makeCube(2, 2, 2, 2, 10) }, exactParams(1, false));
    if (chunk.ok)
    {
        EXPECT_TRUE(chunk.file.nodeCount == 0 && chunk.file.groupCount == 1 && chunk.file.rootRef == (sgh::CHILD_LEAF_BIT | 0u));
        sgh::File m = chunk.file;
        m.rootRef = sgh::CHILD_INST_BIT | 0u;
        expectRejectedWith("node-less instance root below groupSlotBegin.back()", encodeFile(m), "instance root slot lies inside the group slot range");
        m.rootRef = sgh::CHILD_LEAF_BIT | 1u;
        expectRejectedWith("node-less group root out of range", encodeFile(m), ROOT_REF_INVALID);
        m.rootRef = sgh::CHILD_INST_BIT | 2u;
        expectRejectedWith("node-less instance root at N", encodeFile(m), ROOT_REF_INVALID);
        m.rootRef = 0;
        expectRejectedWith("node root without nodes", encodeFile(m), ROOT_REF_INVALID);
        m.rootRef = sgh::CHILD_EMPTY;
        expectRejectedWith("empty root with instances", encodeFile(m), ROOT_REF_INVALID);
        expectRootBoxFaceMovesRejected("group root", chunk.file);
        expectInstanceBoxCorruptionsRejected("group root", chunk.file, 0);
        expectInstanceBoxCorruptionsRejected("group root", chunk.file, 1);
    }
    const builtFile single = buildAndRead("single instance", { makeCube(1, 0, 0, 0, 10) }, exactParams(1, false));
    if (single.ok)
    {
        EXPECT_TRUE(single.file.nodeCount == 0 && single.file.rootRef == (sgh::CHILD_INST_BIT | 0u));
        sgh::File m = single.file;
        m.rootRef = sgh::CHILD_INST_BIT | 1u;
        expectRejectedWith("single instance root slot 1", encodeFile(m), ROOT_REF_INVALID);
        m = single.file;
        m.rootBox.mn[2] = m.rootBox.mx[2] + 0.5f;
        expectRejectedWith("single instance root box inverted", encodeFile(m), ROOT_BOX_BAD);
        expectRootBoxFaceMovesRejected("instance root", single.file);
        expectInstanceBoxCorruptionsRejected("instance root", single.file, 0);
    }
}

TEST(spatialHierarchy_fuzz_crafted_chain_and_span_mismatch_rejected)
{
    const builtFile single = buildAndRead("chain base", { makeCube(1, 0, 0, 0, 1) }, exactParams(1, false));
    if (single.ok)
    {
        for (const uint32_t chainLength : { 2u, 8u, 64u })
        {
            sgh::File m = single.file;
            m.nodeCount = chainLength;
            m.rootRef = 0;
            m.nodes.assign(chainLength, sgh::Node{});
            const sgh::FloatBox unitBox{ { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f } };
            for (uint32_t i = 0; i < chainLength; ++i)
            {
                sgh::Node& node = m.nodes[i];
                for (uint32_t k = 0; k < sgh::NODE_WIDTH; ++k)
                {
                    const bool last = i + 1 == chainLength;
                    node.childRef[k] = last ? (k == 0 ? (sgh::CHILD_INST_BIT | 0u) : sgh::CHILD_EMPTY) : i + 1;
                    setLane(node, k, node.childRef[k] == sgh::CHILD_EMPTY ? emptyBox() : unitBox);
                }
                for (uint32_t k = 0; k <= sgh::NODE_WIDTH; ++k)
                {
                    node.groupBegin[k] = 0;
                    node.leafBegin[k] = k == 0 ? 0u : 1u;
                }
            }
            expectRejectedWith(std::format("8-way shared chain of {} nodes (lane 1 of the root cannot match the shared child's ranges)", chainLength), encodeFile(m),
                laneError(0, 1, RANGES_MISMATCH));
        }
    }

    const builtFile two = buildAndRead("span base", { makeCube(1, 0, 0, 0, 10), makeCube(2, 500, 0, 0, 10) }, exactParams(1, false));
    if (two.ok && two.file.nodeCount == 1)
    {
        sgh::File m = two.file;
        m.nodeCount = 2;
        m.nodes.assign(2, sgh::Node{});
        const sgh::FloatBox all = m.rootBox;
        for (uint32_t n = 0; n < 2; ++n)
        {
            for (uint32_t k = 0; k < sgh::NODE_WIDTH; ++k)
            {
                setLane(m.nodes[n], k, emptyBox());
                m.nodes[n].childRef[k] = sgh::CHILD_EMPTY;
            }
        }
        m.nodes[0].childRef[0] = 1;
        setLane(m.nodes[0], 0, all);
        m.nodes[0].childRef[1] = sgh::CHILD_INST_BIT | 1u;
        setLane(m.nodes[0], 1, two.file.instanceBoxes[1]);
        const uint32_t rootLeaf[9] = { 0, 1, 2, 2, 2, 2, 2, 2, 2 };
        const uint32_t childLeaf[9] = { 1, 2, 2, 2, 2, 2, 2, 2, 2 };
        for (uint32_t k = 0; k <= sgh::NODE_WIDTH; ++k)
        {
            m.nodes[0].leafBegin[k] = rootLeaf[k];
            m.nodes[1].leafBegin[k] = childLeaf[k];
        }
        m.nodes[1].childRef[0] = sgh::CHILD_INST_BIT | 1u;
        setLane(m.nodes[1], 0, two.file.instanceBoxes[1]);
        expectRejectedWith("root lane [0,1) points at a node spanning [1,2)", encodeFile(m), laneError(0, 0, RANGES_MISMATCH));
    }
    else
    {
        SGH_TEST_FAIL("two isolated cubes did not build a single-node file");
    }
}

TEST(spatialHierarchy_fuzz_empty_file_mutations_rejected)
{
    const builtFile bf = buildAndRead("empty base", {}, exactParams(1, false));
    if (!bf.ok)
    {
        return;
    }
    const sgh::File& base = bf.file;
    {
        sgh::File m = base;
        m.groupCount = 1;
        m.groupSlotBegin = { 0, 0 };
        m.groupLevel = { 0 };
        expectRejectedWith("empty file declares a group", encodeFile(m), "empty file declares groups");
    }
    {
        sgh::File m = base;
        m.levelCount = 1;
        m.levelExp = { 0 };
        expectRejectedWith("empty file declares a level", encodeFile(m), "empty file declares levels");
    }
    {
        sgh::File m = base;
        m.nodeCount = 1;
        m.nodes.assign(1, sgh::Node{});
        expectRejectedWith("empty file declares a node", encodeFile(m), "empty file declares nodes");
    }
    for (const uint32_t root : { 0u, sgh::CHILD_LEAF_BIT, sgh::CHILD_INST_BIT })
    {
        sgh::File m = base;
        m.rootRef = root;
        expectRejectedWith(std::format("empty file root ref {:#x}", root), encodeFile(m), "empty file root ref is not the empty ref");
    }
    {
        sgh::File m = base;
        m.rootBox = sgh::FloatBox{ { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f } };
        expectRejectedWith("empty file with a finite root box", encodeFile(m), "empty file root box is not the empty box");
    }
    {
        sgh::File m = base;
        m.rootBox.mn[1] = std::numeric_limits<float>::quiet_NaN();
        expectRejectedWith("empty file with a NaN root box", encodeFile(m), "empty file root box is not the empty box");
    }
    {
        sgh::File m = base;
        m.groupSlotBegin = { 1 };
        expectRejectedWith("empty file group slot table {1}", encodeFile(m), "empty file group slot table must hold the single entry 0");
    }
    {
        std::vector<uint8_t> m = bf.build.result.bytes;
        putU32(m, HEADER_VERSION_AT, sgh::FILE_VERSION - 1);
        rewriteHeaderCrc(m);
        expectRejectedWith("empty file previous version", m, std::format("unsupported version {}", sgh::FILE_VERSION - 1));
    }
    {
        sgh::File m = base;
        m.maxDepth = 1;
        expectRejectedWith("empty file declares maxDepth 1", encodeFile(m), DEPTH_EXCEEDS_NODES);
    }
    {
        std::vector<uint8_t> m = bf.build.result.bytes;
        m[HEADER_CRC_AT] ^= 0x01u;
        expectRejectedWith("empty file header crc flipped", m, HEADER_CRC_BAD);
    }
}

TEST(spatialHierarchy_fuzz_header_byte_flips_crash_free)
{
    const std::vector<std::vector<sgh::InstanceIn>> scenes = {
        {},
        { makeCube(1, 5, 5, 5, 10) },
        { makeCube(1, 0, 0, 0, 10), makeCube(2, 2, 2, 2, 10) },
        { makeCube(1, 0, 0, 0, 10), makeCube(2, 500, 0, 0, 10), makeCube(3, 250, 300, 0, 10) },
    };
    splitMix64 rng{ 0xf11bull };
    int accepted = 0;
    for (const std::vector<sgh::InstanceIn>& scene : scenes)
    {
        const recordedBuild b = expectCleanBuild("flip base", scene, exactParams(1, false));
        if (!b.result.ok)
        {
            continue;
        }
        const sceneBounds bounds = boundsOf(scene);
        const assertRecorder recorder;
        for (size_t at = 0; at < TABLE_END && at < b.result.bytes.size(); ++at)
        {
            for (const uint8_t flip : { uint8_t{ 0x01 }, uint8_t{ 0x80 }, uint8_t{ 0xFF } })
            {
                std::vector<uint8_t> m = b.result.bytes;
                m[at] ^= flip;
                const sgh::ReadResult r = sgh::readFile(m);
                if (!r.ok)
                {
                    if (r.error.empty())
                    {
                        SGH_TEST_FAIL(std::format("n={} flip {:#x} at {}: rejected without an error", scene.size(), flip, at));
                    }
                    continue;
                }
                accepted += 1;
                const planeSet sets[] = { uniformPlanes(1.0f), randomCameraFrustum(rng, bounds), randomHalfSpaces(rng, bounds) };
                for (const planeSet& ps : sets)
                {
                    const sgh::CullResult c = sgh::cullFrustum(r.file, ps.planes, sgh::CullPath::Scalar);
                    if (!c.ok)
                    {
                        SGH_TEST_FAIL(std::format("n={} flip {:#x} at {}: accepted file failed to cull: {}", scene.size(), flip, at, c.error));
                    }
                }
            }
        }
        if (recorder.count() != 0)
        {
            SGH_TEST_FAIL(std::format("n={}: {} SGH_VERIFY failure(s) on header flips, first: {}", scene.size(), recorder.count(), recorder.first()));
        }
    }
    std::printf("    [sgh] header flips accepted by readFile (non-structural fields): %d\n", accepted);
    EXPECT_EQ(accepted, 0);
}

TEST(spatialHierarchy_fuzz_random_corruption_crash_free)
{
    sgh::BuildParams params = exactParams(1, false);
    params.bvhWidth = 3;
    const recordedBuild b = expectCleanBuild("random corruption base", pairedGridScene(), params);
    if (!b.result.ok)
    {
        return;
    }
    const std::vector<uint8_t> bytes = b.result.bytes;
    const sceneBounds bounds = boundsOf(pairedGridScene());
    EXPECT_PROPERTY("arbitrary byte corruption and truncation never crash or trip SGH_VERIFY", [&] {
        std::vector<uint8_t> m = bytes;
        const int edits = *rc::gen::inRange(1, 9);
        for (int i = 0; i < edits; ++i)
        {
            const size_t at = *rc::gen::inRange<size_t>(0, m.size());
            m[at] = static_cast<uint8_t>(*rc::gen::inRange(0, 256));
        }
        if (*rc::gen::inRange(0, 4) == 0)
        {
            m.resize(*rc::gen::inRange<size_t>(0, m.size() + 1));
        }
        const assertRecorder recorder;
        const sgh::ReadResult r = sgh::readFile(m);
        if (r.ok)
        {
            splitMix64 rng{ *rc::gen::arbitrary<uint64_t>() };
            const planeSet ps = randomCameraFrustum(rng, bounds);
            const sgh::CullResult c = sgh::cullFrustum(r.file, ps.planes, sgh::CullPath::Scalar);
            RC_ASSERT(c.ok);
        }
        else
        {
            RC_ASSERT(!r.error.empty());
        }
        RC_ASSERT(recorder.count() == 0);
    });
}

TEST(spatialHierarchy_fuzz_cull_rejects_non_finite_planes_and_missing_avx2)
{
    sgh::BuildParams params = exactParams(1, false);
    params.bvhWidth = 2;
    const builtFile empty = buildAndRead("empty", {}, params);
    const builtFile single = buildAndRead("single", { makeCube(1, 5, 5, 5, 10) }, params);
    const builtFile grid = buildAndRead("paired grid", pairedGridScene(), params);
    const float bad[] = { std::numeric_limits<float>::quiet_NaN(), FLOAT_INF, -FLOAT_INF };
    const bool avx2 = sgh::cpuHasAvx2();
    const assertRecorder recorder;
    for (const builtFile* bf : { &empty, &single, &grid })
    {
        if (!bf->ok)
        {
            continue;
        }
        for (uint32_t plane = 0; plane < 6; ++plane)
        {
            for (int field = 0; field < 4; ++field)
            {
                for (const float value : bad)
                {
                    planeSet ps = uniformPlanes(1.0f);
                    float* target[4] = { &ps.planes[plane].nx, &ps.planes[plane].ny, &ps.planes[plane].nz, &ps.planes[plane].d };
                    *target[field] = value;
                    for (const sgh::CullPath path : { sgh::CullPath::Scalar, sgh::CullPath::Auto })
                    {
                        const sgh::CullResult c = sgh::cullFrustum(bf->file, ps.planes, path);
                        if (c.ok || c.error.empty())
                        {
                            SGH_TEST_FAIL(std::format("n={} plane {} field {} value {}: non-finite plane accepted", bf->file.instanceCount, plane, field, value));
                        }
                    }
                }
            }
        }
        const sgh::CullResult forced = sgh::cullFrustum(bf->file, uniformPlanes(1.0f).planes, sgh::CullPath::Avx2);
        if (forced.ok != avx2)
        {
            SGH_TEST_FAIL(std::format("n={}: CullPath::Avx2 ok={} on a CPU with avx2={}", bf->file.instanceCount, forced.ok, avx2));
        }
        if (!avx2 && forced.error.empty())
        {
            SGH_TEST_FAIL("CullPath::Avx2 without AVX2 failed without an error");
        }
    }

    const builtFile two = buildAndRead("two leaves", { makeCube(1, 0, 0, 0, 10), makeCube(2, 500, 0, 0, 10) }, params);
    if (two.ok)
    {
        sgh::File stripped = two.file;
        stripped.nodes.clear();
        const double lo[3] = { 250.0, -100.0, -100.0 };
        const double hi[3] = { 1000.0, 100.0, 100.0 };
        const sgh::CullResult c = sgh::cullFrustum(stripped, boxPlanes(lo, hi).planes, sgh::CullPath::Scalar);
        if (c.ok)
        {
            SGH_TEST_FAIL("hand-built File whose node root is missing from nodes culled ok");
        }
        const sgh::File defaulted{};
        const sgh::CullResult d = sgh::cullFrustum(defaulted, uniformPlanes(1.0f).planes, sgh::CullPath::Scalar);
        EXPECT_TRUE(d.groupRanges.empty() && d.leafRanges.empty());
    }
    EXPECT_EQ(recorder.count(), 0);
}

TEST(spatialHierarchy_invariant_bvh_width_bounds)
{
    const std::vector<sgh::InstanceIn> scene = uniformScene(600, 500, 3, 4, 0x7e7eull);
    for (const uint32_t w : { 0u, 1u, 9u, 64u })
    {
        sgh::BuildParams params = exactParams(1, false);
        params.bvhWidth = w;
        const recordedBuild b = buildRecorded(scene, params);
        if (b.result.ok)
        {
            SGH_TEST_FAIL(std::format("bvhWidth {} accepted", w));
        }
        EXPECT_FALSE(b.result.error.empty());
        EXPECT_TRUE(b.result.bytes.empty());
        EXPECT_EQ(b.assertCount, 0);
    }
    for (uint32_t w = 2; w <= sgh::NODE_WIDTH; ++w)
    {
        sgh::BuildParams params = exactParams(1, false);
        params.bvhWidth = w;
        const builtFile bf = buildAndRead(std::format("bvhWidth {}", w), scene, params);
        if (!bf.ok)
        {
            continue;
        }
        EXPECT_TRUE(bf.file.nodeCount >= 1);
        const std::string fv = fileViolation(bf.file, bf.build.result, scene, params);
        if (!fv.empty())
        {
            SGH_TEST_FAIL(std::format("bvhWidth {}: {}", w, fv));
        }
        for (uint32_t n = 0; n < bf.file.nodeCount; ++n)
        {
            uint32_t filled = 0;
            for (uint32_t k = 0; k < sgh::NODE_WIDTH; ++k)
            {
                if (bf.file.nodes[n].childRef[k] != sgh::CHILD_EMPTY)
                {
                    filled += 1;
                }
            }
            if (filled < 2 || filled > w)
            {
                SGH_TEST_FAIL(std::format("bvhWidth {}: node {} has {} children", w, n, filled));
                break;
            }
        }
    }
}

TEST(spatialHierarchy_invariant_skewed_chain_depth_and_stack_bound)
{
    const std::vector<sgh::InstanceIn> chain = skewedChainScene();
    const uint32_t items = static_cast<uint32_t>(chain.size());
    EXPECT_EQ(items, 19u);
    const sceneBounds chainBounds = boundsOf(chain);
    EXPECT_TRUE(chainBounds.hi[0] - chainBounds.lo[0] <= static_cast<double>(WORLD_EXTENT_QUANTA));

    struct widthCase
    {
        uint32_t bvhWidth;
        uint32_t expectedDepth;
    };
    const widthCase widths[] = { { 2, items - 1 }, { 8, (items - 1 + sgh::NODE_WIDTH - 2) / (sgh::NODE_WIDTH - 1) } };
    for (const widthCase& wc : widths)
    {
        sgh::BuildParams params = exactParams(1, true);
        params.bvhWidth = wc.bvhWidth;
        const std::string name = std::format("skewed chain bvhWidth {}", wc.bvhWidth);
        const builtFile bf = buildAndRead(name, chain, params);
        if (!bf.ok)
        {
            continue;
        }
        const sgh::BuildStats& s = bf.build.result.stats;
        uint32_t leaves = 0;
        for (const sgh::LevelStats& lv : s.levels)
        {
            leaves += lv.leafCount;
        }
        EXPECT_EQ(s.groupCount, 0u);
        EXPECT_EQ(s.groupCount + leaves, items);
        if (s.nodeRounds != items - 1)
        {
            SGH_TEST_FAIL(std::format("{}: nodeRounds {} != items - 1 = {}", name, s.nodeRounds, items - 1));
        }
        if (s.treeDepth != wc.expectedDepth)
        {
            SGH_TEST_FAIL(std::format("{}: treeDepth {} != expected {}", name, s.treeDepth, wc.expectedDepth));
        }
        EXPECT_EQ(bf.file.maxDepth, s.treeDepth);
        EXPECT_EQ(decodedTreeDepth(bf.file), s.treeDepth);
        const std::string fv = fileViolation(bf.file, bf.build.result, chain, params);
        if (!fv.empty())
        {
            SGH_TEST_FAIL(name + ": " + fv);
        }
        runCullSuite("skewed-chain", chain, params, 8, 4, 0x5c3ull + wc.bvhWidth);
    }

    const builtFile header = buildAndRead("deep chain header base", { makeCube(1, 0, 0, 0, 1) }, exactParams(1, false));
    if (!header.ok)
    {
        return;
    }
    constexpr uint32_t DEEP = 1000;
    const recordedRead rd = readRecorded(encodeFile(deepChainFile(header.file, DEEP)));
    if (!rd.result.ok || rd.assertCount != 0)
    {
        SGH_TEST_FAIL(std::format("crafted {}-node chain: readFile ok={} error='{}' asserts={}", DEEP, rd.result.ok, rd.result.error, rd.assertCount));
        return;
    }
    const sgh::File& deep = rd.result.file;
    EXPECT_EQ(deep.maxDepth, DEEP);
    EXPECT_EQ(decodedTreeDepth(deep), DEEP);
    EXPECT_EQ(deep.instanceCount, (sgh::NODE_WIDTH - 1) * DEEP + 1);

    const planeSet straddle = straddleXPlanes();
    sceneBounds deepBounds;
    deepBounds.lo[0] = -1.0;
    deepBounds.lo[1] = 0.0;
    deepBounds.lo[2] = 0.0;
    deepBounds.hi[0] = 1.0;
    deepBounds.hi[1] = static_cast<double>(deep.instanceCount);
    deepBounds.hi[2] = 1.0;
    splitMix64 rng{ 0xdee9ull };
    std::vector<planeSet> sets = { straddle, uniformPlanes(1.0f), uniformPlanes(-1.0f) };
    for (int i = 0; i < 12; ++i)
    {
        sets.push_back(randomCameraFrustum(rng, deepBounds));
    }
    for (int i = 0; i < 6; ++i)
    {
        sets.push_back(randomHalfSpaces(rng, deepBounds));
    }
    const bool avx2 = sgh::cpuHasAvx2();
    {
        const assertRecorder recorder;
        for (size_t i = 0; i < sets.size(); ++i)
        {
            for (const sgh::CullPath path : { sgh::CullPath::Scalar, sgh::CullPath::Avx2 })
            {
                if (path == sgh::CullPath::Avx2 && !avx2)
                {
                    continue;
                }
                const char* pathName = path == sgh::CullPath::Scalar ? "scalar" : "avx2";
                const sgh::CullResult c = sgh::cullFrustum(deep, sets[i].planes, path);
                cullTally tally;
                const std::string miss = tallyCull(deep, sets[i].planes, c, tally);
                if (!miss.empty())
                {
                    SGH_TEST_FAIL(std::format("crafted chain frustum {} {}: {}", i, pathName, miss));
                }
                const std::string stack = stackBoundViolation(deep, c);
                if (!stack.empty())
                {
                    SGH_TEST_FAIL(std::format("crafted chain frustum {} {}: {}", i, pathName, stack));
                }
                if (i == 0)
                {
                    EXPECT_TRUE(c.ok);
                    EXPECT_TRUE(c.maxStackDepth >= 1);
                    EXPECT_EQ(tally.survivors, uint64_t{ deep.instanceCount });
                    std::printf("    [sgh] crafted %u-node chain %s straddling cull: maxStackDepth=%u bound=%llu\n", DEEP, pathName, c.maxStackDepth,
                        static_cast<unsigned long long>(stackBoundOf(deep)));
                }
            }
        }
        if (recorder.count() != 0)
        {
            SGH_TEST_FAIL(std::format("crafted chain: {} SGH_VERIFY failure(s) while culling, first: {}", recorder.count(), recorder.first()));
        }
    }

    for (const uint32_t shallowDepth : { DEEP / 2, 1u, 0u })
    {
        sgh::File m = deep;
        m.maxDepth = shallowDepth;
        for (const sgh::CullPath path : { sgh::CullPath::Scalar, sgh::CullPath::Avx2 })
        {
            if (path == sgh::CullPath::Avx2 && !avx2)
            {
                continue;
            }
            const assertRecorder recorder;
            const sgh::CullResult c = sgh::cullFrustum(m, straddle.planes, path);
            if (c.ok || c.error != STACK_BOUND_EXCEEDED)
            {
                SGH_TEST_FAIL(std::format("crafted chain with maxDepth {}: ok={} error='{}', expected '{}'", shallowDepth, c.ok, c.error, STACK_BOUND_EXCEEDED));
            }
            if (recorder.count() < 1)
            {
                SGH_TEST_FAIL(std::format("crafted chain with maxDepth {}: the stack bound failure did not report through SGH_VERIFY", shallowDepth));
            }
        }
    }
    {
        sgh::File m = deep;
        m.maxDepth = static_cast<uint32_t>(deep.nodes.size()) + 1;
        const assertRecorder recorder;
        const sgh::CullResult c = sgh::cullFrustum(m, straddle.planes, sgh::CullPath::Scalar);
        if (c.ok || c.error != DEPTH_EXCEEDS_NODES)
        {
            SGH_TEST_FAIL(std::format("crafted chain with maxDepth nodes + 1: ok={} error='{}', expected '{}'", c.ok, c.error, DEPTH_EXCEEDS_NODES));
        }
        EXPECT_EQ(recorder.count(), 0);
    }
}
