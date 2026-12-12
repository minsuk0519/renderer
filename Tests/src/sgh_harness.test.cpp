#include "property_harness.hpp"
#include "sgh_test_support.hpp"

#include <sgh_bake.hpp>
#include <world/spatial_hierarchy.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <mutex>
#include <numbers>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#define SGH_HARNESS_FAIL(message) ::test::recordFailure(__FILE__, __LINE__, (message))

namespace
{
    using namespace sghtest;

    std::atomic<int> g_harnessAssertCount{ 0 };
    std::mutex g_harnessAssertMutex;
    std::string g_harnessFirstAssert;
    int g_harnessRecorderDepth = 0;
    volatile uint64_t g_harnessSink = 0;

    void harnessAssertHandler(const char* expr, const char* file, int line)
    {
        if (g_harnessAssertCount.fetch_add(1) == 0)
        {
            const std::lock_guard<std::mutex> lock(g_harnessAssertMutex);
            g_harnessFirstAssert = std::string(expr) + " (" + file + ":" + std::to_string(line) + ")";
        }
    }

    class harnessAssertRecorder
    {
    public:
        harnessAssertRecorder()
        {
            if (g_harnessRecorderDepth == 0)
            {
                g_harnessAssertCount.store(0);
                {
                    const std::lock_guard<std::mutex> lock(g_harnessAssertMutex);
                    g_harnessFirstAssert.clear();
                }
                sgh::setAssertHandler(&harnessAssertHandler);
            }
            ++g_harnessRecorderDepth;
            baseline = g_harnessAssertCount.load();
        }

        ~harnessAssertRecorder()
        {
            --g_harnessRecorderDepth;
            if (g_harnessRecorderDepth == 0)
            {
                sgh::setAssertHandler(nullptr);
            }
        }

        harnessAssertRecorder(const harnessAssertRecorder&) = delete;
        harnessAssertRecorder& operator=(const harnessAssertRecorder&) = delete;

        int count() const
        {
            return g_harnessAssertCount.load() - baseline;
        }

        std::string first() const
        {
            const std::lock_guard<std::mutex> lock(g_harnessAssertMutex);
            return g_harnessFirstAssert;
        }

    private:
        int baseline = 0;
    };

    void sinkValue(uint64_t value)
    {
        g_harnessSink = g_harnessSink + value;
    }

    std::string envValue(const char* name)
    {
        char* value = nullptr;
        size_t length = 0;
        if (_dupenv_s(&value, &length, name) != 0 || value == nullptr)
        {
            return {};
        }
        std::string text(value);
        std::free(value);
        return text;
    }

    bool harnessEnabled()
    {
        return envValue("SGH_HARNESS") == "1";
    }

    struct bakedFile
    {
        bool ok = false;
        std::string failure;
        sgh::BuildResult build;
        sgh::File file;
    };

    bakedFile bakeAndRead(const std::vector<sgh::InstanceIn>& scene, const sgh::BuildParams& params)
    {
        bakedFile out;
        const harnessAssertRecorder recorder;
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

    constexpr double DEGREES = std::numbers::pi / 180.0;
    constexpr double HARNESS_FOV_Y = 60.0 * DEGREES;
    constexpr double HARNESS_ASPECT = 16.0 / 9.0;
    constexpr uint32_t HARNESS_FRUSTUMS = 256;
    constexpr uint32_t HARNESS_TIMED_PASSES = 21;
    constexpr uint32_t HARNESS_BAKE_REPEATS = 3;

    enum class cameraDistribution : uint32_t
    {
        walk,
        walkFar,
        overview,
        closeup,
        legacy
    };

    constexpr cameraDistribution CAMERA_DISTRIBUTIONS[] = {
        cameraDistribution::walk,
        cameraDistribution::walkFar,
        cameraDistribution::overview,
        cameraDistribution::closeup,
        cameraDistribution::legacy,
    };

    const char* distributionName(cameraDistribution d)
    {
        switch (d)
        {
        case cameraDistribution::walk:
            return "walk";
        case cameraDistribution::walkFar:
            return "walk-far";
        case cameraDistribution::overview:
            return "overview";
        case cameraDistribution::closeup:
            return "closeup";
        case cameraDistribution::legacy:
            return "legacy";
        }
        return "unknown";
    }

    uint64_t distributionSeed(const std::string& sceneName, cameraDistribution d)
    {
        uint64_t h = 0xcbf29ce484222325ull;
        for (const char ch : sceneName)
        {
            h ^= static_cast<uint8_t>(ch);
            h *= 0x100000001b3ull;
        }
        return h ^ ((static_cast<uint64_t>(d) + 1) * 0x9e3779b97f4a7c15ull);
    }

    double lerp01(double lo, double hi, double u)
    {
        return lo + (hi - lo) * u;
    }

    sceneBounds boundsOfBoxes(const std::vector<sgh::FloatBox>& boxes)
    {
        sceneBounds b;
        if (boxes.empty())
        {
            return b;
        }
        for (int a = 0; a < 3; ++a)
        {
            b.lo[a] = boxes[0].mn[a];
            b.hi[a] = boxes[0].mx[a];
        }
        for (const sgh::FloatBox& box : boxes)
        {
            for (int a = 0; a < 3; ++a)
            {
                b.lo[a] = (std::min)(b.lo[a], static_cast<double>(box.mn[a]));
                b.hi[a] = (std::max)(b.hi[a], static_cast<double>(box.mx[a]));
            }
        }
        return b;
    }

    planeSet harnessFrustum(const double eye[3], const double dir[3], double nearDist, double farDist)
    {
        double d[3] = { dir[0], dir[1], dir[2] };
        if (dot3(d, d) < 1e-24)
        {
            d[0] = 0.0;
            d[1] = 0.0;
            d[2] = 1.0;
        }
        return cameraFrustum(eye, d, HARNESS_FOV_Y, HARNESS_ASPECT, nearDist, farDist);
    }

    planeSet walkFrustum(splitMix64& rng, const sceneBounds& b, double farScale)
    {
        const double span = spanOf(b);
        double eye[3] = {};
        eye[0] = lerp01(b.lo[0], b.hi[0], rng.unit());
        eye[2] = lerp01(b.lo[2], b.hi[2], rng.unit());
        eye[1] = b.lo[1] + (0.05 + 0.2 * rng.unit()) * (b.hi[1] - b.lo[1]);
        const double yaw = 2.0 * std::numbers::pi * rng.unit();
        const double pitch = lerp01(-15.0, 15.0, rng.unit()) * DEGREES;
        const double dir[3] = { std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw) };
        return harnessFrustum(eye, dir, 0.001 * span, farScale * span);
    }

    planeSet overviewFrustum(splitMix64& rng, const sceneBounds& b)
    {
        const double span = spanOf(b);
        double c[3] = {};
        for (int a = 0; a < 3; ++a)
        {
            c[a] = 0.5 * (b.lo[a] + b.hi[a]);
        }
        const double elevation = lerp01(20.0, 70.0, rng.unit()) * DEGREES;
        const double azimuth = 2.0 * std::numbers::pi * rng.unit();
        const double dist = lerp01(0.75, 1.5, rng.unit()) * span;
        const double outward[3] = { std::cos(elevation) * std::cos(azimuth), std::sin(elevation), std::cos(elevation) * std::sin(azimuth) };
        double eye[3] = {};
        double dir[3] = {};
        for (int a = 0; a < 3; ++a)
        {
            eye[a] = c[a] + dist * outward[a];
        }
        for (int a = 0; a < 3; ++a)
        {
            const double target = c[a] + (2.0 * rng.unit() - 1.0) * 0.1 * span;
            dir[a] = target - eye[a];
        }
        return harnessFrustum(eye, dir, 0.01 * span, 3.0 * span);
    }

    planeSet closeupFrustum(splitMix64& rng, const sceneBounds& b, const std::vector<sgh::FloatBox>& boxes)
    {
        const double span = spanOf(b);
        double p[3] = {};
        double s = 1.0;
        if (boxes.empty())
        {
            for (int a = 0; a < 3; ++a)
            {
                p[a] = 0.5 * (b.lo[a] + b.hi[a]);
            }
        }
        else
        {
            const sgh::FloatBox& box = boxes[static_cast<size_t>(rng.below(static_cast<int64_t>(boxes.size())))];
            for (int a = 0; a < 3; ++a)
            {
                p[a] = 0.5 * (static_cast<double>(box.mn[a]) + static_cast<double>(box.mx[a]));
                s = (std::max)(s, static_cast<double>(box.mx[a]) - static_cast<double>(box.mn[a]));
            }
        }
        const double z = 2.0 * rng.unit() - 1.0;
        const double phi = 2.0 * std::numbers::pi * rng.unit();
        const double r = std::sqrt((std::max)(0.0, 1.0 - z * z));
        const double offset[3] = { r * std::cos(phi), z, r * std::sin(phi) };
        const double dist = (2.0 + 3.0 * rng.unit()) * s;
        double eye[3] = {};
        double toward[3] = {};
        for (int a = 0; a < 3; ++a)
        {
            eye[a] = p[a] + offset[a] * dist;
            toward[a] = -offset[a];
        }
        normalize3(toward);
        double ref[3] = { 0.0, 1.0, 0.0 };
        if (std::abs(toward[1]) > 0.9)
        {
            ref[0] = 1.0;
            ref[1] = 0.0;
        }
        double e1[3] = {};
        cross3(toward, ref, e1);
        normalize3(e1);
        double e2[3] = {};
        cross3(toward, e1, e2);
        const double jitter = 30.0 * DEGREES * rng.unit();
        const double around = 2.0 * std::numbers::pi * rng.unit();
        double dir[3] = {};
        for (int a = 0; a < 3; ++a)
        {
            dir[a] = std::cos(jitter) * toward[a] + std::sin(jitter) * (std::cos(around) * e1[a] + std::sin(around) * e2[a]);
        }
        const double farDist = (0.02 + 0.03 * rng.unit()) * span;
        return harnessFrustum(eye, dir, 0.001 * span, farDist);
    }

    planeSet distributionFrustum(cameraDistribution d, splitMix64& rng, const sceneBounds& b, const std::vector<sgh::FloatBox>& boxes)
    {
        switch (d)
        {
        case cameraDistribution::walk:
            return walkFrustum(rng, b, 0.5);
        case cameraDistribution::walkFar:
            return walkFrustum(rng, b, 2.0);
        case cameraDistribution::overview:
            return overviewFrustum(rng, b);
        case cameraDistribution::closeup:
            return closeupFrustum(rng, b, boxes);
        case cameraDistribution::legacy:
            return randomCameraFrustum(rng, b);
        }
        return uniformPlanes(1.0f);
    }

    std::vector<planeSet> distributionFrustums(cameraDistribution d, const std::string& sceneName, const sceneBounds& b, const std::vector<sgh::FloatBox>& boxes, uint32_t count)
    {
        splitMix64 rng{ distributionSeed(sceneName, d) };
        std::vector<planeSet> sets;
        sets.reserve(count);
        for (uint32_t i = 0; i < count; ++i)
        {
            sets.push_back(distributionFrustum(d, rng, b, boxes));
        }
        return sets;
    }

    struct statField
    {
        std::string name;
        uint64_t value = 0;
    };

    static_assert(sizeof(sgh::CullStats) == (13 + 2 * sgh::CULL_PLANE_COUNT + 1) * sizeof(uint64_t));

    std::vector<statField> statFields(const sgh::CullStats& s)
    {
        std::vector<statField> out;
        out.push_back({ "nodePlaneTests", s.nodePlaneTests });
        out.push_back({ "lanePlaneTests", s.lanePlaneTests });
        for (uint32_t k = 0; k <= sgh::CULL_PLANE_COUNT; ++k)
        {
            out.push_back({ std::format("activePlaneHist[{}]", k), s.activePlaneHist[k] });
        }
        for (uint32_t i = 0; i < sgh::CULL_PLANE_COUNT; ++i)
        {
            out.push_back({ std::format("planeActiveNodes[{}]", i), s.planeActiveNodes[i] });
        }
        out.push_back({ "filledLanes", s.filledLanes });
        out.push_back({ "lanesCulled", s.lanesCulled });
        out.push_back({ "insideShortcuts", s.insideShortcuts });
        out.push_back({ "rootInside", s.rootInside });
        out.push_back({ "chunksInside", s.chunksInside });
        out.push_back({ "chunksStraddling", s.chunksStraddling });
        out.push_back({ "singletonsInside", s.singletonsInside });
        out.push_back({ "singletonsStraddling", s.singletonsStraddling });
        out.push_back({ "rangesAppended", s.rangesAppended });
        out.push_back({ "insideSlots", s.insideSlots });
        out.push_back({ "straddlingSlots", s.straddlingSlots });
        return out;
    }

    std::string statsDifference(const sgh::CullStats& x, const sgh::CullStats& y)
    {
        const std::vector<statField> fx = statFields(x);
        const std::vector<statField> fy = statFields(y);
        for (size_t i = 0; i < fx.size(); ++i)
        {
            if (fx[i].value != fy[i].value)
            {
                return std::format("{} {} vs {}", fx[i].name, fx[i].value, fy[i].value);
            }
        }
        return {};
    }

    std::string nonZeroStat(const sgh::CullStats& s)
    {
        for (const statField& f : statFields(s))
        {
            if (f.value != 0)
            {
                return std::format("{} = {}", f.name, f.value);
            }
        }
        return {};
    }

    sgh::CullStats poisonedStats()
    {
        sgh::CullStats s;
        std::memset(&s, 0xA5, sizeof(s));
        return s;
    }

    void addStats(sgh::CullStats& into, const sgh::CullStats& s)
    {
        into.nodePlaneTests += s.nodePlaneTests;
        into.lanePlaneTests += s.lanePlaneTests;
        for (uint32_t k = 0; k <= sgh::CULL_PLANE_COUNT; ++k)
        {
            into.activePlaneHist[k] += s.activePlaneHist[k];
        }
        for (uint32_t i = 0; i < sgh::CULL_PLANE_COUNT; ++i)
        {
            into.planeActiveNodes[i] += s.planeActiveNodes[i];
        }
        into.filledLanes += s.filledLanes;
        into.lanesCulled += s.lanesCulled;
        into.insideShortcuts += s.insideShortcuts;
        into.rootInside += s.rootInside;
        into.chunksInside += s.chunksInside;
        into.chunksStraddling += s.chunksStraddling;
        into.singletonsInside += s.singletonsInside;
        into.singletonsStraddling += s.singletonsStraddling;
        into.rangesAppended += s.rangesAppended;
        into.insideSlots += s.insideSlots;
        into.straddlingSlots += s.straddlingSlots;
    }

    bool sameRangeList(const std::vector<sgh::IndexRange>& x, const std::vector<sgh::IndexRange>& y)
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

    std::string cullDifference(const sgh::CullResult& x, const sgh::CullResult& y)
    {
        if (x.ok != y.ok)
        {
            return std::format("ok {} vs {}", x.ok, y.ok);
        }
        if (x.error != y.error)
        {
            return "error '" + x.error + "' vs '" + y.error + "'";
        }
        if (!sameRangeList(x.groupRanges, y.groupRanges))
        {
            return std::format("groupRanges differ ({} vs {} ranges)", x.groupRanges.size(), y.groupRanges.size());
        }
        if (!sameRangeList(x.leafRanges, y.leafRanges))
        {
            return std::format("leafRanges differ ({} vs {} ranges)", x.leafRanges.size(), y.leafRanges.size());
        }
        if (x.nodesTested != y.nodesTested)
        {
            return std::format("nodesTested {} vs {}", x.nodesTested, y.nodesTested);
        }
        if (x.maxStackDepth != y.maxStackDepth)
        {
            return std::format("maxStackDepth {} vs {}", x.maxStackDepth, y.maxStackDepth);
        }
        return {};
    }

    uint64_t terminalLanes(const sgh::CullStats& s)
    {
        return s.chunksInside + s.chunksStraddling + s.singletonsInside + s.singletonsStraddling;
    }

    std::string identityViolation(const sgh::File& f, const sgh::CullResult& c, const sgh::CullStats& s, uint64_t emittedCount, uint64_t survivors)
    {
        uint64_t histNodes = 0;
        uint64_t histPlaneTests = 0;
        for (uint32_t k = 0; k <= sgh::CULL_PLANE_COUNT; ++k)
        {
            histNodes += s.activePlaneHist[k];
            histPlaneTests += k * s.activePlaneHist[k];
        }
        uint64_t perPlaneTests = 0;
        for (const uint64_t planeNodes : s.planeActiveNodes)
        {
            perPlaneTests += planeNodes;
        }
        const uint64_t nodesTested = c.nodesTested;
        if (histNodes != nodesTested)
        {
            return std::format("I1: activePlaneHist sums to {} but nodesTested is {}", histNodes, nodesTested);
        }
        if (s.activePlaneHist[0] != 0)
        {
            return std::format("I1: {} node(s) visited with no active plane", s.activePlaneHist[0]);
        }
        if (histPlaneTests != s.nodePlaneTests)
        {
            return std::format("I1: sum k*activePlaneHist[k] {} != nodePlaneTests {}", histPlaneTests, s.nodePlaneTests);
        }
        if (perPlaneTests != s.nodePlaneTests)
        {
            return std::format("I1: sum planeActiveNodes {} != nodePlaneTests {}", perPlaneTests, s.nodePlaneTests);
        }
        if (s.filledLanes > uint64_t{ sgh::NODE_WIDTH } * nodesTested)
        {
            return std::format("filledLanes {} exceeds {} lanes per visited node", s.filledLanes, sgh::NODE_WIDTH);
        }
        if (s.lanePlaneTests > uint64_t{ sgh::NODE_WIDTH } * s.nodePlaneTests)
        {
            return std::format("lanePlaneTests {} exceeds NODE_WIDTH * nodePlaneTests {}", s.lanePlaneTests, s.nodePlaneTests);
        }
        if (nodesTested > 0)
        {
            const uint64_t accounted = s.lanesCulled + (nodesTested - 1) + s.insideShortcuts + terminalLanes(s);
            if (s.filledLanes != accounted)
            {
                return std::format("I2: filledLanes {} != culled {} + child visits {} + inside shortcuts {} + terminals {}",
                    s.filledLanes, s.lanesCulled, nodesTested - 1, s.insideShortcuts, terminalLanes(s));
            }
        }
        else if (s.filledLanes != 0 || s.lanesCulled != 0 || s.insideShortcuts != 0)
        {
            return std::format("I2: no node visited but filledLanes {} lanesCulled {} insideShortcuts {}", s.filledLanes, s.lanesCulled, s.insideShortcuts);
        }
        if (s.insideSlots + s.straddlingSlots != emittedCount)
        {
            return std::format("I3: insideSlots {} + straddlingSlots {} != emitted slots {}", s.insideSlots, s.straddlingSlots, emittedCount);
        }
        if (s.rangesAppended < c.groupRanges.size() + c.leafRanges.size())
        {
            return std::format("I4: rangesAppended {} < final ranges {}", s.rangesAppended, c.groupRanges.size() + c.leafRanges.size());
        }
        if (s.rootInside > 1)
        {
            return std::format("I4: rootInside {} > 1", s.rootInside);
        }
        if (s.insideSlots > survivors)
        {
            return std::format("insideSlots {} exceed brute-force survivors {}: a fully-inside emission holds a slot outside the frustum", s.insideSlots, survivors);
        }
        if (s.rootInside == 1 && (nodesTested != 0 || s.straddlingSlots != 0 || terminalLanes(s) != 0 || s.insideSlots != f.instanceCount))
        {
            return std::format("root shortcut: nodesTested {} straddlingSlots {} terminals {} insideSlots {} instanceCount {}",
                nodesTested, s.straddlingSlots, terminalLanes(s), s.insideSlots, f.instanceCount);
        }
        return {};
    }

    struct countedCull
    {
        sgh::CullResult result;
        sgh::CullStats stats;
    };

    std::string countedCullViolation(const sgh::File& f, const planeSet& ps, sgh::CullPath path, countedCull& out)
    {
        const sgh::CullResult plain = sgh::cullFrustum(f, ps.planes, path);
        sgh::CullStats stats;
        sgh::CullResult counted = sgh::cullFrustumCounted(f, ps.planes, stats, path);
        std::string v = cullDifference(plain, counted);
        if (!v.empty())
        {
            return "counted vs uncounted: " + v;
        }
        if (!counted.ok)
        {
            return "cull failed: " + counted.error;
        }
        sgh::CullStats repeat = poisonedStats();
        const sgh::CullResult again = sgh::cullFrustumCounted(f, ps.planes, repeat, path);
        v = cullDifference(counted, again);
        if (!v.empty())
        {
            return "second counted call: " + v;
        }
        v = statsDifference(stats, repeat);
        if (!v.empty())
        {
            return "second counted call into pre-filled stats: " + v;
        }
        std::vector<uint8_t> emitted;
        v = emittedSlots(f, counted, emitted);
        if (!v.empty())
        {
            return v;
        }
        uint64_t emittedCount = 0;
        uint64_t survivors = 0;
        for (uint32_t s = 0; s < f.instanceCount; ++s)
        {
            if (emitted[s] != 0)
            {
                emittedCount += 1;
            }
            if (!slotOutside(f.instanceBoxes[s], ps.planes))
            {
                survivors += 1;
            }
        }
        v = identityViolation(f, counted, stats, emittedCount, survivors);
        if (!v.empty())
        {
            return v;
        }
        out.result = std::move(counted);
        out.stats = stats;
        return {};
    }

    const char* pathName(sgh::CullPath path)
    {
        switch (path)
        {
        case sgh::CullPath::Auto:
            return "auto";
        case sgh::CullPath::Scalar:
            return "scalar";
        case sgh::CullPath::Simd:
            return "simd";
        }
        return "unknown";
    }

    std::vector<sgh::CullPath> availablePaths()
    {
        std::vector<sgh::CullPath> paths = { sgh::CullPath::Scalar, sgh::CullPath::Auto };
        if (sgh::cpuHasSimd())
        {
            paths.push_back(sgh::CullPath::Simd);
        }
        return paths;
    }

    std::string frustumHookViolation(const sgh::File& f, const planeSet& ps, countedCull& scalar)
    {
        for (const sgh::CullPath path : availablePaths())
        {
            countedCull cc;
            const std::string v = countedCullViolation(f, ps, path, cc);
            if (!v.empty())
            {
                return std::format("path {}: {}", pathName(path), v);
            }
            if (path == sgh::CullPath::Scalar)
            {
                scalar = std::move(cc);
                continue;
            }
            const std::string cv = cullDifference(scalar.result, cc.result);
            if (!cv.empty())
            {
                return std::format("scalar vs {} cull: {}", pathName(path), cv);
            }
            const std::string sv = statsDifference(scalar.stats, cc.stats);
            if (!sv.empty())
            {
                return std::format("scalar vs {} stats: {}", pathName(path), sv);
            }
        }
        return {};
    }

    std::string nonFiniteHookViolation(const sgh::File& f, const planeSet& base)
    {
        planeSet nanPlanes = base;
        nanPlanes.planes[3].d = std::numeric_limits<float>::quiet_NaN();
        planeSet infPlanes = base;
        infPlanes.planes[0].nx = std::numeric_limits<float>::infinity();
        for (const planeSet* ps : { &nanPlanes, &infPlanes })
        {
            for (const sgh::CullPath path : availablePaths())
            {
                const sgh::CullResult plain = sgh::cullFrustum(f, ps->planes, path);
                sgh::CullStats stats = poisonedStats();
                const sgh::CullResult counted = sgh::cullFrustumCounted(f, ps->planes, stats, path);
                const std::string v = cullDifference(plain, counted);
                if (!v.empty())
                {
                    return std::format("non-finite planes, path {}: counted vs uncounted: {}", pathName(path), v);
                }
                if (counted.ok)
                {
                    return std::format("non-finite planes, path {}: cull reported ok", pathName(path));
                }
                const std::string z = nonZeroStat(stats);
                if (!z.empty())
                {
                    return std::format("non-finite planes, path {}: stats not reset on the error path: {}", pathName(path), z);
                }
            }
        }
        return {};
    }

    std::vector<planeSet> hookFrustums(const std::string& name, const std::vector<sgh::InstanceIn>& scene, const sgh::File& f, uint32_t perDistribution, uint32_t cameras, uint32_t halfSpaces, uint64_t seed)
    {
        std::vector<planeSet> sets = planeSetsFor(scene, cameras, halfSpaces, seed);
        const sceneBounds b = boundsOf(scene);
        for (const cameraDistribution d : CAMERA_DISTRIBUTIONS)
        {
            const std::vector<planeSet> extra = distributionFrustums(d, name, b, f.instanceBoxes, perDistribution);
            sets.insert(sets.end(), extra.begin(), extra.end());
        }
        return sets;
    }

    struct hookCoverage
    {
        uint64_t nodesTested = 0;
        uint64_t lanesCulled = 0;
        uint64_t insideShortcuts = 0;
        uint64_t rootInside = 0;
        uint64_t straddlingTerminals = 0;
        uint64_t chunksStraddling = 0;
        uint64_t singletonsStraddling = 0;
    };

    void checkHookFile(const std::string& name, const std::vector<sgh::InstanceIn>& scene, const sgh::BuildParams& params, hookCoverage& coverage)
    {
        const bakedFile bf = bakeAndRead(scene, params);
        const std::string where = std::format("{} bvhWidth={}", name, params.bvhWidth);
        if (!bf.ok)
        {
            SGH_HARNESS_FAIL(where + ": " + bf.failure);
            return;
        }
        const sgh::File& f = bf.file;
        const std::vector<planeSet> sets = hookFrustums(name, scene, f, 4, 24, 8, 0xa11ull + params.bvhWidth);
        const harnessAssertRecorder recorder;
        for (size_t i = 0; i < sets.size(); ++i)
        {
            countedCull scalar;
            const std::string v = frustumHookViolation(f, sets[i], scalar);
            if (!v.empty())
            {
                SGH_HARNESS_FAIL(std::format("{} frustum {}: {}", where, i, v));
                continue;
            }
            const sgh::CullStats& s = scalar.stats;
            if (f.instanceCount == 0)
            {
                const std::string z = nonZeroStat(s);
                if (!z.empty() || scalar.result.nodesTested != 0)
                {
                    SGH_HARNESS_FAIL(std::format("{} frustum {}: empty file produced counts: {} nodesTested {}", where, i, z, scalar.result.nodesTested));
                }
            }
            else if (i == 0 && (s.rootInside != 1 || scalar.result.nodesTested != 0))
            {
                SGH_HARNESS_FAIL(std::format("{}: all-inside planes gave rootInside {} nodesTested {}", where, s.rootInside, scalar.result.nodesTested));
            }
            if (i == 1)
            {
                const std::string z = nonZeroStat(s);
                if (!z.empty() || scalar.result.nodesTested != 0 || !scalar.result.groupRanges.empty() || !scalar.result.leafRanges.empty())
                {
                    SGH_HARNESS_FAIL(std::format("{}: all-outside planes left counts or output: {} nodesTested {}", where, z, scalar.result.nodesTested));
                }
            }
            coverage.nodesTested += scalar.result.nodesTested;
            coverage.lanesCulled += s.lanesCulled;
            coverage.insideShortcuts += s.insideShortcuts;
            coverage.rootInside += s.rootInside;
            coverage.straddlingTerminals += s.chunksStraddling + s.singletonsStraddling;
            coverage.chunksStraddling += s.chunksStraddling;
            coverage.singletonsStraddling += s.singletonsStraddling;
        }
        const std::string nf = nonFiniteHookViolation(f, sets[0]);
        if (!nf.empty())
        {
            SGH_HARNESS_FAIL(where + ": " + nf);
        }
        if (recorder.count() != 0)
        {
            SGH_HARNESS_FAIL(std::format("{}: {} SGH_VERIFY failure(s) while culling, first: {}", where, recorder.count(), recorder.first()));
        }
    }

    const char* foldMethodName(sgh::FoldMethod method)
    {
        switch (method)
        {
        case sgh::FoldMethod::LargestArea:
            return "LargestArea";
        case sgh::FoldMethod::CostDp:
            return "CostDp";
        }
        return "unknown";
    }

    sgh::StraddlingRanges poisonedRanges()
    {
        sgh::StraddlingRanges r;
        r.groupRanges.push_back(sgh::IndexRange{ 7, 3 });
        r.leafRanges.push_back(sgh::IndexRange{ 0xFFFFFFF0u, 0xFFFFFFFFu });
        return r;
    }

    uint64_t straddlingRangeCount(const sgh::StraddlingRanges& r)
    {
        return r.groupRanges.size() + r.leafRanges.size();
    }

    bool sameStraddling(const sgh::StraddlingRanges& x, const sgh::StraddlingRanges& y)
    {
        return sameRangeList(x.groupRanges, y.groupRanges) && sameRangeList(x.leafRanges, y.leafRanges);
    }

    std::string markStraddlingSlots(uint32_t begin, uint32_t end, const std::vector<uint8_t>& emitted, std::vector<uint8_t>& marked, uint64_t& markedCount)
    {
        for (uint32_t slot = begin; slot < end; ++slot)
        {
            if (slot >= marked.size())
            {
                return std::format("straddling slot {} is outside the instance table", slot);
            }
            if (marked[slot] != 0)
            {
                return std::format("straddling slot {} is recorded by two straddling ranges", slot);
            }
            if (emitted[slot] == 0)
            {
                return std::format("straddling slot {} is not in the emitted set", slot);
            }
            marked[slot] = 1;
            markedCount += 1;
        }
        return {};
    }

    std::string straddlingViolation(const sgh::File& f, const sgh::CullStats& s, const sgh::StraddlingRanges& straddling, const std::vector<uint8_t>& emitted)
    {
        if (f.groupSlotBegin.size() != static_cast<size_t>(f.groupCount) + 1 || emitted.size() != f.instanceCount)
        {
            return "straddling check: group slot table or emitted set does not match the file";
        }
        std::vector<uint8_t> marked(f.instanceCount, 0);
        uint64_t straddleCount = 0;
        for (const sgh::IndexRange& r : straddling.groupRanges)
        {
            if (r.begin >= r.end || r.end > f.groupCount)
            {
                return std::format("straddling group range [{}, {}) is empty or out of bounds (groupCount {})", r.begin, r.end, f.groupCount);
            }
            const std::string v = markStraddlingSlots(f.groupSlotBegin[r.begin], f.groupSlotBegin[r.end], emitted, marked, straddleCount);
            if (!v.empty())
            {
                return v;
            }
        }
        for (const sgh::IndexRange& r : straddling.leafRanges)
        {
            if (r.begin >= r.end || r.begin < f.groupSlotBegin.back() || r.end > f.instanceCount)
            {
                return std::format("straddling leaf range [{}, {}) is empty or out of bounds", r.begin, r.end);
            }
            const std::string v = markStraddlingSlots(r.begin, r.end, emitted, marked, straddleCount);
            if (!v.empty())
            {
                return v;
            }
        }
        if (straddleCount != s.straddlingSlots)
        {
            return std::format("straddling ranges hold {} slots but straddlingSlots is {}", straddleCount, s.straddlingSlots);
        }
        uint64_t emittedCount = 0;
        for (const uint8_t e : emitted)
        {
            emittedCount += e != 0 ? 1u : 0u;
        }
        if (emittedCount - straddleCount != s.insideSlots)
        {
            return std::format("emitted {} minus straddling {} != insideSlots {}: inside and straddling slots do not partition the emitted set", emittedCount, straddleCount, s.insideSlots);
        }
        if (straddling.groupRanges.size() != s.chunksStraddling)
        {
            return std::format("{} straddling group ranges but chunksStraddling is {}", straddling.groupRanges.size(), s.chunksStraddling);
        }
        if (straddling.leafRanges.size() != s.singletonsStraddling)
        {
            return std::format("{} straddling leaf ranges but singletonsStraddling is {}", straddling.leafRanges.size(), s.singletonsStraddling);
        }
        if (s.rootInside != 0 && straddlingRangeCount(straddling) != 0)
        {
            return std::format("root shortcut taken but {} straddling ranges recorded", straddlingRangeCount(straddling));
        }
        return {};
    }

    struct straddledCull
    {
        sgh::CullResult result;
        sgh::CullStats stats;
        sgh::StraddlingRanges straddling;
        uint64_t emittedCount = 0;
    };

    std::string straddlingPathViolation(const sgh::File& f, const planeSet& ps, sgh::CullPath path, straddledCull& out)
    {
        const sgh::CullResult plain = sgh::cullFrustum(f, ps.planes, path);
        sgh::CullStats stats4 = poisonedStats();
        const sgh::CullResult counted4 = sgh::cullFrustumCounted(f, ps.planes, stats4, path);
        sgh::CullStats stats5 = poisonedStats();
        sgh::StraddlingRanges straddling = poisonedRanges();
        sgh::CullResult counted5 = sgh::cullFrustumCounted(f, ps.planes, stats5, straddling, path);
        std::string v = cullDifference(plain, counted5);
        if (!v.empty())
        {
            return "5-argument counted vs cullFrustum: " + v;
        }
        v = cullDifference(counted4, counted5);
        if (!v.empty())
        {
            return "5-argument vs 4-argument counted: " + v;
        }
        v = statsDifference(stats4, stats5);
        if (!v.empty())
        {
            return "5-argument vs 4-argument stats: " + v;
        }
        if (!counted5.ok)
        {
            return "cull failed: " + counted5.error;
        }
        sgh::CullStats repeatStats = poisonedStats();
        sgh::StraddlingRanges repeat = poisonedRanges();
        const sgh::CullResult again = sgh::cullFrustumCounted(f, ps.planes, repeatStats, repeat, path);
        v = cullDifference(counted5, again);
        if (!v.empty())
        {
            return "second 5-argument call: " + v;
        }
        v = statsDifference(stats5, repeatStats);
        if (!v.empty())
        {
            return "second 5-argument call stats: " + v;
        }
        if (!sameStraddling(straddling, repeat))
        {
            return "second 5-argument call recorded different straddling ranges";
        }
        std::vector<uint8_t> emitted;
        v = emittedSlots(f, counted5, emitted);
        if (!v.empty())
        {
            return v;
        }
        v = straddlingViolation(f, stats5, straddling, emitted);
        if (!v.empty())
        {
            return v;
        }
        out.emittedCount = 0;
        for (const uint8_t e : emitted)
        {
            out.emittedCount += e != 0 ? 1u : 0u;
        }
        out.result = std::move(counted5);
        out.stats = stats5;
        out.straddling = std::move(straddling);
        return {};
    }

    std::string straddlingFrustumViolation(const sgh::File& f, const planeSet& ps, straddledCull& scalar)
    {
        for (const sgh::CullPath path : availablePaths())
        {
            straddledCull sc;
            const std::string v = straddlingPathViolation(f, ps, path, sc);
            if (!v.empty())
            {
                return std::format("path {}: {}", pathName(path), v);
            }
            if (path == sgh::CullPath::Scalar)
            {
                scalar = std::move(sc);
                continue;
            }
            if (!sameStraddling(scalar.straddling, sc.straddling))
            {
                return std::format("scalar vs {}: straddling ranges differ ({} vs {} ranges)", pathName(path), straddlingRangeCount(scalar.straddling), straddlingRangeCount(sc.straddling));
            }
        }
        return {};
    }

    std::string nonFiniteStraddlingViolation(const sgh::File& f, const planeSet& base)
    {
        planeSet nanPlanes = base;
        nanPlanes.planes[2].d = std::numeric_limits<float>::quiet_NaN();
        for (const sgh::CullPath path : availablePaths())
        {
            const sgh::CullResult plain = sgh::cullFrustum(f, nanPlanes.planes, path);
            sgh::CullStats stats = poisonedStats();
            sgh::StraddlingRanges straddling = poisonedRanges();
            const sgh::CullResult counted = sgh::cullFrustumCounted(f, nanPlanes.planes, stats, straddling, path);
            const std::string v = cullDifference(plain, counted);
            if (!v.empty())
            {
                return std::format("non-finite planes, path {}: 5-argument counted vs uncounted: {}", pathName(path), v);
            }
            if (counted.ok)
            {
                return std::format("non-finite planes, path {}: cull reported ok", pathName(path));
            }
        }
        return {};
    }

    struct straddleCoverage
    {
        uint64_t straddlingRanges = 0;
        uint64_t terminalRootStraddles = 0;
    };

    void checkStraddlingFile(const std::string& name, const std::vector<sgh::InstanceIn>& scene, const sgh::BuildParams& params, straddleCoverage& coverage)
    {
        const bakedFile bf = bakeAndRead(scene, params);
        const std::string where = std::format("{} bvhWidth={} foldMethod={}", name, params.bvhWidth, foldMethodName(params.foldMethod));
        if (!bf.ok)
        {
            SGH_HARNESS_FAIL(where + ": " + bf.failure);
            return;
        }
        const sgh::File& f = bf.file;
        const bool terminalRoot = f.nodeCount == 0 && f.instanceCount > 0;
        const std::vector<planeSet> sets = hookFrustums(name, scene, f, 4, 24, 8, 0x57dull + params.bvhWidth);
        const harnessAssertRecorder recorder;
        for (size_t i = 0; i < sets.size(); ++i)
        {
            straddledCull scalar;
            const std::string v = straddlingFrustumViolation(f, sets[i], scalar);
            if (!v.empty())
            {
                SGH_HARNESS_FAIL(std::format("{} frustum {}: {}", where, i, v));
                continue;
            }
            const uint64_t ranges = straddlingRangeCount(scalar.straddling);
            if ((i == 0 || i == 1 || f.instanceCount == 0) && ranges != 0)
            {
                SGH_HARNESS_FAIL(std::format("{} frustum {}: all-inside, all-outside or empty case recorded {} straddling ranges", where, i, ranges));
            }
            if (terminalRoot)
            {
                const bool rootStraddles = scalar.stats.rootInside == 0 && scalar.emittedCount > 0;
                const uint64_t expected = rootStraddles ? 1u : 0u;
                if (ranges != expected)
                {
                    SGH_HARNESS_FAIL(std::format("{} frustum {}: terminal root (straddles={}) recorded {} straddling ranges, expected {}", where, i, rootStraddles, ranges, expected));
                }
                coverage.terminalRootStraddles += rootStraddles ? 1u : 0u;
            }
            coverage.straddlingRanges += ranges;
        }
        const std::string nf = nonFiniteStraddlingViolation(f, sets[0]);
        if (!nf.empty())
        {
            SGH_HARNESS_FAIL(where + ": " + nf);
        }
        if (recorder.count() != 0)
        {
            SGH_HARNESS_FAIL(std::format("{}: {} SGH_VERIFY failure(s) while culling, first: {}", where, recorder.count(), recorder.first()));
        }
    }

    struct harnessConfig
    {
        const char* label;
        sgh::BuildParams params;
    };

    struct harnessScene
    {
        const char* name;
        std::vector<sgh::InstanceIn> instances;
        uint32_t bvhWidthOverride;
    };

    double medianOf(std::vector<double> values)
    {
        if (values.empty())
        {
            return 0.0;
        }
        std::sort(values.begin(), values.end());
        return values[values.size() / 2];
    }

    double minOf(const std::vector<double>& values)
    {
        if (values.empty())
        {
            return 0.0;
        }
        return *std::min_element(values.begin(), values.end());
    }

    std::string joinCounts(const uint64_t* values, uint32_t count)
    {
        std::string out;
        for (uint32_t i = 0; i < count; ++i)
        {
            out += std::format("{}{}", i == 0 ? "" : ",", values[i]);
        }
        return out;
    }

    void printLine(const std::string& line)
    {
        std::printf("%s\n", line.c_str());
        std::fflush(stdout);
    }

    std::vector<uint32_t> bakeThreadCounts()
    {
        std::vector<uint32_t> counts = { 1 };
        const uint32_t hw = std::thread::hardware_concurrency();
        if (hw > 1)
        {
            counts.push_back(hw);
        }
        return counts;
    }

    struct bakedConfig
    {
        sgh::File file;
        double foldCost = 0.0;
    };

    bool bakeAndReport(const char* config, const harnessScene& scene, const sgh::BuildParams& params, bakedConfig& out)
    {
        sgh::File& fileOut = out.file;
        bool haveFile = false;
        bool haveHash = false;
        uint64_t firstHash = 0;
        double firstFoldCost = 0.0;
        for (const uint32_t threads : bakeThreadCounts())
        {
            sgh::BuildParams p = params;
            p.threadCount = threads;
            std::vector<double> totalMs;
            std::vector<double> sweepMs;
            std::vector<double> bvhMs;
            std::vector<double> nodePassMs;
            std::vector<double> foldMs;
            sgh::BuildResult last;
            for (uint32_t r = 0; r < HARNESS_BAKE_REPEATS; ++r)
            {
                const harnessAssertRecorder recorder;
                sgh::BuildResult built = sgh::build(scene.instances, 0, p);
                if (!built.ok || recorder.count() != 0)
                {
                    SGH_HARNESS_FAIL(std::format("bake config={} scene={} threads={}: ok={} error='{}' asserts={} first: {}", config, scene.name, threads, built.ok, built.error, recorder.count(), recorder.first()));
                    return false;
                }
                if (!haveHash)
                {
                    firstHash = built.contentHash;
                    firstFoldCost = built.stats.foldCost;
                    haveHash = true;
                }
                else if (built.contentHash != firstHash || built.stats.foldCost != firstFoldCost)
                {
                    SGH_HARNESS_FAIL(std::format("bake config={} scene={} threads={}: contentHash {:016x} foldCost {} differ from the first bake {:016x} {}", config, scene.name, threads, built.contentHash, built.stats.foldCost, firstHash, firstFoldCost));
                    return false;
                }
                totalMs.push_back(built.stats.totalMs);
                sweepMs.push_back(built.stats.sweepMs);
                bvhMs.push_back(built.stats.bvhMs);
                nodePassMs.push_back(built.stats.nodePassMs);
                foldMs.push_back(built.stats.foldMs);
                if (!haveFile)
                {
                    const harnessAssertRecorder readRecorder;
                    sgh::ReadResult rd = sgh::readFile(built.bytes);
                    if (!rd.ok || readRecorder.count() != 0)
                    {
                        SGH_HARNESS_FAIL(std::format("bake config={} scene={}: readFile ok={} error='{}' asserts={}", config, scene.name, rd.ok, rd.error, readRecorder.count()));
                        return false;
                    }
                    fileOut = std::move(rd.file);
                    haveFile = true;
                }
                last = std::move(built);
            }
            printLine(std::format("[sgh-harness-bake] config={} scene={} n={} bvhWidth={} threads={} totalMs={:.3f} sweepMs={:.3f} bvhMs={:.3f} nodePassMs={:.3f} nodes={} treeDepth={} contentHash={:016x} foldMethod={} foldCost={:.17g} foldMs={:.3f}",
                config, scene.name, scene.instances.size(), p.bvhWidth, threads, medianOf(totalMs), medianOf(sweepMs), medianOf(bvhMs), medianOf(nodePassMs),
                last.stats.nodeCount, last.stats.treeDepth, last.contentHash, foldMethodName(p.foldMethod), last.stats.foldCost, medianOf(foldMs)));
        }
        out.foldCost = firstFoldCost;
        return haveFile;
    }

    struct harnessTarget
    {
        std::string config;
        std::string scene;
        std::string bvhWidth;
        const sgh::File* file = nullptr;
        sceneBounds bounds;
    };

    bool countDistribution(const harnessTarget& t, cameraDistribution dist, const std::vector<planeSet>& frustums, std::vector<sgh::StraddlingRanges>& straddles)
    {
        const sgh::File& f = *t.file;
        const bool hasSimd = sgh::cpuHasSimd();
        straddles.assign(frustums.size(), sgh::StraddlingRanges{});
        sgh::CullStats total;
        uint64_t nodesTested = 0;
        uint64_t groupRanges = 0;
        uint64_t leafRanges = 0;
        uint64_t straddleGroupRanges = 0;
        uint64_t straddleLeafRanges = 0;
        uint64_t candidates = 0;
        uint64_t survivors = 0;
        uint64_t falsePositives = 0;
        uint64_t falseNegatives = 0;
        uint32_t maxStackDepth = 0;
        const std::string where = std::format("config={} scene={} bvhWidth={} dist={}", t.config, t.scene, t.bvhWidth, distributionName(dist));
        const harnessAssertRecorder recorder;
        std::vector<uint8_t> emitted;
        for (size_t i = 0; i < frustums.size(); ++i)
        {
            const planeSet& ps = frustums[i];
            sgh::CullStats scalarStats;
            sgh::StraddlingRanges& scalarStraddling = straddles[i];
            const sgh::CullResult scalar = sgh::cullFrustumCounted(f, ps.planes, scalarStats, scalarStraddling, sgh::CullPath::Scalar);
            if (!scalar.ok)
            {
                SGH_HARNESS_FAIL(std::format("{} frustum {}: scalar cull failed: {}", where, i, scalar.error));
                return false;
            }
            if (hasSimd)
            {
                sgh::CullStats simdStats;
                sgh::StraddlingRanges simdStraddling;
                const sgh::CullResult simdResult = sgh::cullFrustumCounted(f, ps.planes, simdStats, simdStraddling, sgh::CullPath::Simd);
                const std::string cv = cullDifference(scalar, simdResult);
                const std::string sv = statsDifference(scalarStats, simdStats);
                const bool sameStraddle = sameStraddling(scalarStraddling, simdStraddling);
                if (!cv.empty() || !sv.empty() || !sameStraddle)
                {
                    SGH_HARNESS_FAIL(std::format("{} frustum {}: scalar vs simd differ: {}{}{}", where, i, cv, sv, sameStraddle ? "" : "straddling ranges differ"));
                    return false;
                }
            }
            const std::string ev = emittedSlots(f, scalar, emitted);
            if (!ev.empty())
            {
                SGH_HARNESS_FAIL(std::format("{} frustum {}: {}", where, i, ev));
                return false;
            }
            const std::string sv = straddlingViolation(f, scalarStats, scalarStraddling, emitted);
            if (!sv.empty())
            {
                SGH_HARNESS_FAIL(std::format("{} frustum {}: {}", where, i, sv));
                return false;
            }
            straddleGroupRanges += scalarStraddling.groupRanges.size();
            straddleLeafRanges += scalarStraddling.leafRanges.size();
            addStats(total, scalarStats);
            nodesTested += scalar.nodesTested;
            groupRanges += scalar.groupRanges.size();
            leafRanges += scalar.leafRanges.size();
            maxStackDepth = (std::max)(maxStackDepth, scalar.maxStackDepth);
            for (uint32_t s = 0; s < f.instanceCount; ++s)
            {
                const bool inside = !slotOutside(f.instanceBoxes[s], ps.planes);
                const bool out = emitted[s] != 0;
                candidates += out ? 1u : 0u;
                survivors += inside ? 1u : 0u;
                falsePositives += (out && !inside) ? 1u : 0u;
                falseNegatives += (inside && !out) ? 1u : 0u;
            }
        }
        if (recorder.count() != 0)
        {
            SGH_HARNESS_FAIL(std::format("{}: {} SGH_VERIFY failure(s), first: {}", where, recorder.count(), recorder.first()));
        }
        if (falseNegatives != 0)
        {
            SGH_HARNESS_FAIL(std::format("{}: {} brute-force survivor(s) not emitted", where, falseNegatives));
        }
        printLine(std::format("[sgh-harness] config={} scene={} n={} bvhWidth={} dist={} frustums={} nodesTested={} nodePlaneTests={} lanePlaneTests={} activePlanes=[{}] planeActive=[{}] filledLanes={} lanesCulled={} insideShortcuts={} rootInside={} chunksInside={} chunksStraddling={} singletonsInside={} singletonsStraddling={} rangesAppended={} groupRanges={} leafRanges={} candidates={} insideSlots={} straddlingSlots={} survivors={} falsePositives={} maxStackDepth={} straddleGroupRanges={} straddleLeafRanges={}",
            t.config, t.scene, f.instanceCount, t.bvhWidth, distributionName(dist), frustums.size(), nodesTested, total.nodePlaneTests, total.lanePlaneTests,
            joinCounts(total.activePlaneHist, sgh::CULL_PLANE_COUNT + 1), joinCounts(total.planeActiveNodes, sgh::CULL_PLANE_COUNT),
            total.filledLanes, total.lanesCulled, total.insideShortcuts, total.rootInside, total.chunksInside, total.chunksStraddling, total.singletonsInside, total.singletonsStraddling,
            total.rangesAppended, groupRanges, leafRanges, candidates, total.insideSlots, total.straddlingSlots, survivors, falsePositives, maxStackDepth, straddleGroupRanges, straddleLeafRanges));
        return recorder.count() == 0 && falseNegatives == 0;
    }

    uint64_t downstreamSurvivors(const sgh::File& f, const planeSet& ps, const sgh::CullResult& c)
    {
        uint64_t kept = 0;
        for (const sgh::IndexRange& r : c.groupRanges)
        {
            for (uint32_t s = f.groupSlotBegin[r.begin]; s < f.groupSlotBegin[r.end]; ++s)
            {
                kept += slotOutside(f.instanceBoxes[s], ps.planes) ? 0u : 1u;
            }
        }
        for (const sgh::IndexRange& r : c.leafRanges)
        {
            for (uint32_t s = r.begin; s < r.end; ++s)
            {
                kept += slotOutside(f.instanceBoxes[s], ps.planes) ? 0u : 1u;
            }
        }
        return kept;
    }

    double elapsedNs(std::chrono::steady_clock::time_point from, std::chrono::steady_clock::time_point to)
    {
        return static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(to - from).count());
    }

    double bruteForcePerFrustumNs(const sgh::File& f, const std::vector<planeSet>& frustums)
    {
        std::vector<double> perFrustum;
        const double count = static_cast<double>((std::max)(frustums.size(), size_t{ 1 }));
        for (uint32_t pass = 0; pass <= HARNESS_TIMED_PASSES; ++pass)
        {
            uint64_t kept = 0;
            const auto t0 = std::chrono::steady_clock::now();
            for (const planeSet& ps : frustums)
            {
                for (uint32_t s = 0; s < f.instanceCount; ++s)
                {
                    kept += slotOutside(f.instanceBoxes[s], ps.planes) ? 0u : 1u;
                }
            }
            const auto t1 = std::chrono::steady_clock::now();
            sinkValue(kept);
            if (pass > 0)
            {
                perFrustum.push_back(elapsedNs(t0, t1) / count);
            }
        }
        return medianOf(perFrustum);
    }

    uint64_t straddleSurvivors(const sgh::File& f, const planeSet& ps, const sgh::StraddlingRanges& r)
    {
        uint64_t kept = 0;
        for (const sgh::IndexRange& g : r.groupRanges)
        {
            for (uint32_t s = f.groupSlotBegin[g.begin]; s < f.groupSlotBegin[g.end]; ++s)
            {
                kept += slotOutside(f.instanceBoxes[s], ps.planes) ? 0u : 1u;
            }
        }
        for (const sgh::IndexRange& l : r.leafRanges)
        {
            for (uint32_t s = l.begin; s < l.end; ++s)
            {
                kept += slotOutside(f.instanceBoxes[s], ps.planes) ? 0u : 1u;
            }
        }
        return kept;
    }

    struct passTimes
    {
        std::vector<double> traversal;
        std::vector<double> downstream;
        std::vector<double> straddle;
        std::vector<double> total;
        std::vector<double> straddleTotal;
    };

    void timeOnePass(const sgh::File& f, const std::vector<planeSet>& frustums, const std::vector<sgh::StraddlingRanges>& straddles, sgh::CullPath path, bool record, passTimes& out)
    {
        const double count = static_cast<double>((std::max)(frustums.size(), size_t{ 1 }));
        std::vector<sgh::CullResult> results;
        results.reserve(frustums.size());
        const auto t0 = std::chrono::steady_clock::now();
        for (const planeSet& ps : frustums)
        {
            results.push_back(sgh::cullFrustum(f, ps.planes, path));
        }
        const auto t1 = std::chrono::steady_clock::now();
        uint64_t kept = 0;
        for (size_t i = 0; i < frustums.size(); ++i)
        {
            kept += downstreamSurvivors(f, frustums[i], results[i]);
        }
        const auto t2 = std::chrono::steady_clock::now();
        uint64_t keptStraddle = 0;
        for (size_t i = 0; i < frustums.size() && i < straddles.size(); ++i)
        {
            keptStraddle += straddleSurvivors(f, frustums[i], straddles[i]);
        }
        const auto t3 = std::chrono::steady_clock::now();
        uint64_t sizes = 0;
        for (const sgh::CullResult& r : results)
        {
            sizes += r.groupRanges.size() + r.leafRanges.size() + r.nodesTested;
        }
        sinkValue(kept + keptStraddle + sizes);
        if (!record)
        {
            return;
        }
        out.traversal.push_back(elapsedNs(t0, t1) / count);
        out.downstream.push_back(elapsedNs(t1, t2) / count);
        out.straddle.push_back(elapsedNs(t2, t3) / count);
        out.total.push_back(elapsedNs(t0, t2) / count);
        out.straddleTotal.push_back((elapsedNs(t0, t1) + elapsedNs(t2, t3)) / count);
    }

    std::vector<double> perPassRatios(const std::vector<double>& numerator, const std::vector<double>& denominator)
    {
        std::vector<double> ratios;
        const size_t n = (std::min)(numerator.size(), denominator.size());
        for (size_t i = 0; i < n; ++i)
        {
            if (denominator[i] > 0.0)
            {
                ratios.push_back(numerator[i] / denominator[i]);
            }
        }
        return ratios;
    }

    void timeDistribution(const std::vector<harnessTarget>& targets, cameraDistribution dist, const std::vector<planeSet>& frustums, const std::vector<std::vector<sgh::StraddlingRanges>>& straddles, sgh::CullPath path, double bruteNs)
    {
        const size_t configCount = targets.size();
        std::vector<passTimes> times(configCount);
        for (uint32_t pass = 0; pass <= HARNESS_TIMED_PASSES; ++pass)
        {
            for (size_t j = 0; j < configCount; ++j)
            {
                const size_t c = (pass + j) % configCount;
                timeOnePass(*targets[c].file, frustums, straddles[c], path, pass > 0, times[c]);
            }
        }
        for (size_t c = 0; c < configCount; ++c)
        {
            const harnessTarget& t = targets[c];
            const passTimes& pt = times[c];
            printLine(std::format("[sgh-harness-time] config={} scene={} bvhWidth={} dist={} path={} traversalNs={:.1f} traversalNsMin={:.1f} downstreamNs={:.1f} downstreamNsMin={:.1f} totalNs={:.1f} bruteNs={:.1f} straddleNs={:.1f} straddleNsMin={:.1f} straddleTotalNs={:.1f}",
                t.config, t.scene, t.bvhWidth, distributionName(dist), pathName(path), medianOf(pt.traversal), minOf(pt.traversal), medianOf(pt.downstream), minOf(pt.downstream), medianOf(pt.total), bruteNs,
                medianOf(pt.straddle), minOf(pt.straddle), medianOf(pt.straddleTotal)));
        }
        for (size_t c = 1; c < configCount; ++c)
        {
            const passTimes& base = times[0];
            const passTimes& pt = times[c];
            const std::vector<double> traversalRatios = perPassRatios(pt.traversal, base.traversal);
            printLine(std::format("[sgh-harness-pair] scene={} bvhWidth={} dist={} path={} config={} vs={} traversalRatio={:.4f} traversalRatioMin={:.4f} downstreamRatio={:.4f} straddleRatio={:.4f} totalRatio={:.4f} straddleTotalRatio={:.4f}",
                targets[c].scene, targets[c].bvhWidth, distributionName(dist), pathName(path), targets[c].config, targets[0].config,
                medianOf(traversalRatios), minOf(traversalRatios), medianOf(perPassRatios(pt.downstream, base.downstream)), medianOf(perPassRatios(pt.straddle, base.straddle)),
                medianOf(perPassRatios(pt.total, base.total)), medianOf(perPassRatios(pt.straddleTotal, base.straddleTotal))));
        }
    }

    void runHarnessTargets(const std::vector<harnessTarget>& targets)
    {
        if (targets.empty())
        {
            return;
        }
        const bool hasSimd = sgh::cpuHasSimd();
        const harnessTarget& first = targets[0];
        for (const cameraDistribution dist : CAMERA_DISTRIBUTIONS)
        {
            const std::vector<planeSet> frustums = distributionFrustums(dist, first.scene, first.bounds, first.file->instanceBoxes, HARNESS_FRUSTUMS);
            std::vector<std::vector<sgh::StraddlingRanges>> straddles(targets.size());
            bool counted = true;
            for (size_t c = 0; c < targets.size(); ++c)
            {
                counted = countDistribution(targets[c], dist, frustums, straddles[c]) && counted;
            }
            if (!counted)
            {
                continue;
            }
            const double bruteNs = bruteForcePerFrustumNs(*first.file, frustums);
            timeDistribution(targets, dist, frustums, straddles, sgh::CullPath::Scalar, bruteNs);
            if (hasSimd)
            {
                timeDistribution(targets, dist, frustums, straddles, sgh::CullPath::Simd, bruteNs);
            }
        }
    }

    void runHarnessFile(const std::string& path)
    {
        std::ifstream in(path, std::ios::binary | std::ios::ate);
        if (!in)
        {
            SGH_HARNESS_FAIL("SGH_HARNESS_FILE cannot be opened: " + path);
            return;
        }
        const std::streamoff size = in.tellg();
        if (size < 0)
        {
            SGH_HARNESS_FAIL("SGH_HARNESS_FILE size cannot be determined: " + path);
            return;
        }
        std::vector<uint8_t> bytes(static_cast<size_t>(size));
        in.seekg(0, std::ios::beg);
        if (!bytes.empty() && !in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
        {
            SGH_HARNESS_FAIL("SGH_HARNESS_FILE could not be read completely: " + path);
            return;
        }
        const harnessAssertRecorder recorder;
        sgh::ReadResult rd = sgh::readFile(bytes);
        if (!rd.ok)
        {
            SGH_HARNESS_FAIL("SGH_HARNESS_FILE rejected by readFile: " + rd.error);
            return;
        }
        if (recorder.count() != 0)
        {
            SGH_HARNESS_FAIL(std::format("SGH_HARNESS_FILE: {} SGH_VERIFY failure(s) while reading, first: {}", recorder.count(), recorder.first()));
            return;
        }
        printLine(std::format("[sgh-harness-bake] config=file scene=file n={} bvhWidth=n/a threads=n/a totalMs=n/a sweepMs=n/a bvhMs=n/a nodePassMs=n/a nodes={} treeDepth={} contentHash=n/a",
            rd.file.instanceCount, rd.file.nodeCount, rd.file.maxDepth));
        harnessTarget t;
        t.config = "file";
        t.scene = "file";
        t.bvhWidth = "n/a";
        t.file = &rd.file;
        t.bounds = boundsOfBoxes(rd.file.instanceBoxes);
        runHarnessTargets({ t });
    }
}

TEST(sghHarness_invariant_counted_cull_matches_and_reconciles)
{
    struct hookScene
    {
        const char* name;
        std::vector<sgh::InstanceIn> instances;
    };
    std::vector<hookScene> scenes;
    scenes.push_back({ "uniform", uniformScene(800, 600, 4, 4, 0xc001ull) });
    scenes.push_back({ "clustered", clusteredScene(800, 8, 2000, 60, 32, 0xc002ull) });
    scenes.push_back({ "grid", gridScene(8, 16, 9) });
    scenes.push_back({ "stack", stackField(16, 20, 100, 10) });
    scenes.push_back({ "paired-grid", pairedGridScene() });

    hookCoverage sceneCoverage;
    for (const hookScene& scene : scenes)
    {
        for (const uint32_t w : { 8u, 4u, 2u })
        {
            sgh::BuildParams params = exactParams(1, false);
            params.bvhWidth = w;
            hookCoverage local;
            checkHookFile(scene.name, scene.instances, params, local);
            EXPECT_TRUE(local.nodesTested > 0);
            EXPECT_TRUE(local.lanesCulled > 0);
            EXPECT_TRUE(local.straddlingTerminals > 0);
            sceneCoverage.insideShortcuts += local.insideShortcuts;
        }
    }
    EXPECT_TRUE(sceneCoverage.insideShortcuts > 0);

    const std::vector<sgh::InstanceIn> groupRoot = { makeCube(1, 0, 0, 0, 10), makeCube(2, 2, 2, 2, 10) };
    const bakedFile groupRootFile = bakeAndRead(groupRoot, exactParams(1, true));
    EXPECT_TRUE(groupRootFile.ok && groupRootFile.file.nodeCount == 0 && groupRootFile.file.rootRef == (sgh::CHILD_LEAF_BIT | 0u));
    hookCoverage groupRootCoverage;
    checkHookFile("group-root", groupRoot, exactParams(1, true), groupRootCoverage);
    EXPECT_EQ(groupRootCoverage.nodesTested, uint64_t{ 0 });
    EXPECT_TRUE(groupRootCoverage.chunksStraddling > 0);
    EXPECT_TRUE(groupRootCoverage.rootInside > 0);

    const std::vector<sgh::InstanceIn> single = { makeCube(1, 5, 5, 5, 10) };
    const bakedFile singleFile = bakeAndRead(single, exactParams(1, true));
    EXPECT_TRUE(singleFile.ok && singleFile.file.nodeCount == 0 && singleFile.file.rootRef == (sgh::CHILD_INST_BIT | 0u));
    hookCoverage singleCoverage;
    checkHookFile("single", single, exactParams(1, true), singleCoverage);
    EXPECT_EQ(singleCoverage.nodesTested, uint64_t{ 0 });
    EXPECT_TRUE(singleCoverage.singletonsStraddling > 0);
    EXPECT_TRUE(singleCoverage.rootInside > 0);

    hookCoverage emptyCoverage;
    checkHookFile("empty", {}, exactParams(1, true), emptyCoverage);
    EXPECT_EQ(emptyCoverage.nodesTested, uint64_t{ 0 });
    EXPECT_EQ(emptyCoverage.rootInside, uint64_t{ 0 });
}

TEST(sghHarness_invariant_counted_cull_matches_and_reconciles_random_scenes)
{
    EXPECT_PROPERTY("counted cull equals uncounted on every path, stats repeat exactly, I1-I4 hold, inside slots survive brute force", [] {
        const std::vector<sgh::InstanceIn> scene = genSmallScene();
        sgh::BuildParams params = exactParams(1, false);
        params.bvhWidth = *rc::gen::inRange<uint32_t>(2, 9);
        const bakedFile bf = bakeAndRead(scene, params);
        if (!bf.ok)
        {
            RC_LOG() << "bvhWidth=" << params.bvhWidth << " n=" << scene.size() << " " << bf.failure << "\n";
        }
        RC_ASSERT(bf.ok);
        const uint64_t seed = *rc::gen::arbitrary<uint64_t>();
        const std::vector<planeSet> sets = hookFrustums(std::format("rc-{:016x}", seed), scene, bf.file, 1, 3, 2, seed);
        const harnessAssertRecorder recorder;
        for (size_t i = 0; i < sets.size(); ++i)
        {
            countedCull scalar;
            const std::string v = frustumHookViolation(bf.file, sets[i], scalar);
            if (!v.empty())
            {
                RC_LOG() << "bvhWidth=" << params.bvhWidth << " n=" << scene.size() << " frustum " << i << ": " << v << "\n";
            }
            RC_ASSERT(v.empty());
        }
        const std::string nf = nonFiniteHookViolation(bf.file, sets[0]);
        if (!nf.empty())
        {
            RC_LOG() << nf << "\n";
        }
        RC_ASSERT(nf.empty());
        RC_ASSERT(recorder.count() == 0);
    });
}

TEST(sghHarness_invariant_straddling_ranges_reconcile)
{
    struct hookScene
    {
        const char* name;
        std::vector<sgh::InstanceIn> instances;
    };
    std::vector<hookScene> scenes;
    scenes.push_back({ "uniform", uniformScene(800, 600, 4, 4, 0xc001ull) });
    scenes.push_back({ "clustered", clusteredScene(800, 8, 2000, 60, 32, 0xc002ull) });
    scenes.push_back({ "grid", gridScene(8, 16, 9) });
    scenes.push_back({ "stack", stackField(16, 20, 100, 10) });
    scenes.push_back({ "paired-grid", pairedGridScene() });
    const sgh::FoldMethod methods[] = { sgh::FoldMethod::LargestArea, sgh::FoldMethod::CostDp };

    for (const hookScene& scene : scenes)
    {
        for (const uint32_t w : { 8u, 4u, 2u })
        {
            for (const sgh::FoldMethod method : methods)
            {
                sgh::BuildParams params = exactParams(1, false);
                params.bvhWidth = w;
                params.foldMethod = method;
                straddleCoverage local;
                checkStraddlingFile(scene.name, scene.instances, params, local);
                EXPECT_TRUE(local.straddlingRanges > 0);
            }
        }
    }

    const std::vector<sgh::InstanceIn> groupRoot = { makeCube(1, 0, 0, 0, 10), makeCube(2, 2, 2, 2, 10) };
    const std::vector<sgh::InstanceIn> single = { makeCube(1, 5, 5, 5, 10) };
    for (const sgh::FoldMethod method : methods)
    {
        sgh::BuildParams params = exactParams(1, true);
        params.foldMethod = method;

        const bakedFile groupRootFile = bakeAndRead(groupRoot, params);
        EXPECT_TRUE(groupRootFile.ok && groupRootFile.file.nodeCount == 0 && groupRootFile.file.rootRef == (sgh::CHILD_LEAF_BIT | 0u));
        straddleCoverage groupRootCoverage;
        checkStraddlingFile("group-root", groupRoot, params, groupRootCoverage);
        EXPECT_TRUE(groupRootCoverage.terminalRootStraddles > 0);

        const bakedFile singleFile = bakeAndRead(single, params);
        EXPECT_TRUE(singleFile.ok && singleFile.file.nodeCount == 0 && singleFile.file.rootRef == (sgh::CHILD_INST_BIT | 0u));
        straddleCoverage singleCoverage;
        checkStraddlingFile("single", single, params, singleCoverage);
        EXPECT_TRUE(singleCoverage.terminalRootStraddles > 0);

        straddleCoverage emptyCoverage;
        checkStraddlingFile("empty", {}, params, emptyCoverage);
        EXPECT_EQ(emptyCoverage.straddlingRanges, uint64_t{ 0 });
    }
}

TEST(sghHarness_bench_baseline)
{
    if (!harnessEnabled())
    {
        return;
    }

    const uint32_t hw = (std::max)(std::thread::hardware_concurrency(), 1u);
    std::vector<harnessConfig> configs;
    {
        sgh::BuildParams baseline = exactParams(hw, false);
        baseline.bvhWidth = 8;
        configs.push_back({ "baseline", baseline });
        sgh::BuildParams dpFold = baseline;
        dpFold.foldMethod = sgh::FoldMethod::CostDp;
        configs.push_back({ "dp-fold", dpFold });
    }

    std::vector<harnessScene> scenes;
    scenes.push_back({ "uniform", uniformScene(200000, 1200, 4, 4, 0xb001ull), 0 });
    scenes.push_back({ "clustered", clusteredScene(100000, 200, 20000, 200, 32, 0xb002ull), 0 });
    scenes.push_back({ "grid", gridScene(50, 7, 9), 0 });
    scenes.push_back({ "dense-stack", stackField(256, 64, 100, 10), 0 });
    scenes.push_back({ "skewed-chain", skewedChainScene(), 0 });
    scenes.push_back({ "skewed-chain", skewedChainScene(), 2 });

    for (const harnessScene& scene : scenes)
    {
        std::vector<bakedConfig> baked(configs.size());
        std::vector<harnessTarget> targets;
        bool allBaked = true;
        for (size_t c = 0; c < configs.size(); ++c)
        {
            sgh::BuildParams params = configs[c].params;
            if (scene.bvhWidthOverride != 0)
            {
                params.bvhWidth = scene.bvhWidthOverride;
            }
            if (!bakeAndReport(configs[c].label, scene, params, baked[c]))
            {
                allBaked = false;
                continue;
            }
            harnessTarget t;
            t.config = configs[c].label;
            t.scene = scene.name;
            t.bvhWidth = std::to_string(params.bvhWidth);
            t.file = &baked[c].file;
            t.bounds = boundsOf(scene.instances);
            targets.push_back(std::move(t));
        }
        if (!allBaked)
        {
            continue;
        }
        bool sameTree = true;
        for (size_t c = 1; c < configs.size(); ++c)
        {
            const std::string where = std::format("fold comparison scene={} bvhWidth={} config={} vs={}", scene.name, targets[c].bvhWidth, configs[c].label, configs[0].label);
            const std::string diff = foldTableDifference(baked[0].file, baked[c].file);
            if (!diff.empty())
            {
                SGH_HARNESS_FAIL(where + ": " + diff);
                sameTree = false;
            }
            if (!(baked[c].foldCost <= baked[0].foldCost * (1.0 + 1e-12)))
            {
                SGH_HARNESS_FAIL(std::format("{}: foldCost {:.17g} exceeds baseline foldCost {:.17g}", where, baked[c].foldCost, baked[0].foldCost));
            }
        }
        if (!sameTree)
        {
            continue;
        }
        runHarnessTargets(targets);
    }

    const std::string realMap = envValue("SGH_HARNESS_FILE");
    if (realMap.empty())
    {
        printLine("[sgh-harness] file=none");
    }
    else
    {
        runHarnessFile(realMap);
    }
    std::fflush(stdout);
}
