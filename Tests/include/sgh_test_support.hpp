#pragma once

#include <sgh_bake.hpp>
#include <world/spatial_hierarchy.hpp>

#include <rapidcheck.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <string>
#include <vector>

namespace sghtest
{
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

    inline double exactWorld(int64_t quanta)
    {
        return std::ldexp(static_cast<double>(quanta), -static_cast<int>(sgh::QUANT_SHIFT));
    }

    inline sgh::InstanceIn makeBox(uint64_t key, int64_t x, int64_t y, int64_t z, int64_t ex, int64_t ey, int64_t ez)
    {
        sgh::InstanceIn in;
        in.key = key;
        in.worldMin[0] = exactWorld(x);
        in.worldMin[1] = exactWorld(y);
        in.worldMin[2] = exactWorld(z);
        in.worldMax[0] = exactWorld(x + ex);
        in.worldMax[1] = exactWorld(y + ey);
        in.worldMax[2] = exactWorld(z + ez);
        return in;
    }

    inline sgh::InstanceIn makeCube(uint64_t key, int64_t x, int64_t y, int64_t z, int64_t ext)
    {
        return makeBox(key, x, y, z, ext, ext, ext);
    }

    inline sgh::BuildParams exactParams(uint32_t threads, bool crossCheck)
    {
        sgh::BuildParams p;
        p.verbose = true;
        p.threadCount = threads;
        p.crossCheckBrute = crossCheck;
        return p;
    }

    inline std::vector<sgh::InstanceIn> gridScene(uint32_t side, int64_t spacing, int64_t ext)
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

    inline std::vector<sgh::InstanceIn> uniformScene(uint32_t n, int64_t span, uint32_t octaves, int64_t baseExt, uint64_t seed)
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

    inline std::vector<sgh::InstanceIn> clusteredScene(uint32_t n, uint32_t clusters, int64_t worldSpan, int64_t radius, int64_t maxExt, uint64_t seed)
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

    inline std::vector<sgh::InstanceIn> stackField(uint32_t stacks, uint32_t perStack, int64_t spacing, int64_t ext)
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

    inline std::vector<sgh::InstanceIn> pairedGridScene()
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

    inline constexpr int64_t WORLD_EXTENT_QUANTA = int64_t{ 1 } << 30;

    inline std::vector<sgh::InstanceIn> skewedChainScene()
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

    inline std::vector<sgh::InstanceIn> genSmallScene()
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

    struct planeSet
    {
        sgh::Plane planes[6] = {};
    };

    struct sceneBounds
    {
        double lo[3] = { 0.0, 0.0, 0.0 };
        double hi[3] = { 1.0, 1.0, 1.0 };
    };

    inline sceneBounds boundsOf(const std::vector<sgh::InstanceIn>& scene)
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

    inline double dot3(const double x[3], const double y[3])
    {
        return x[0] * y[0] + x[1] * y[1] + x[2] * y[2];
    }

    inline void normalize3(double v[3])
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

    inline void cross3(const double x[3], const double y[3], double out[3])
    {
        out[0] = x[1] * y[2] - x[2] * y[1];
        out[1] = x[2] * y[0] - x[0] * y[2];
        out[2] = x[0] * y[1] - x[1] * y[0];
    }

    inline sgh::Plane planeFrom(const double n[3], double d)
    {
        sgh::Plane p;
        p.nx = static_cast<float>(n[0]);
        p.ny = static_cast<float>(n[1]);
        p.nz = static_cast<float>(n[2]);
        p.d = static_cast<float>(d);
        return p;
    }

    inline planeSet cameraFrustum(const double eye[3], const double dir[3], double fovY, double aspect, double nearDist, double farDist)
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

    inline double spanOf(const sceneBounds& b)
    {
        double span = 1.0;
        for (int a = 0; a < 3; ++a)
        {
            span = (std::max)(span, b.hi[a] - b.lo[a]);
        }
        return span;
    }

    inline planeSet randomCameraFrustum(splitMix64& rng, const sceneBounds& b)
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

    inline planeSet randomHalfSpaces(splitMix64& rng, const sceneBounds& b)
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

    inline planeSet uniformPlanes(float d)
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

    inline planeSet boxPlanes(const double lo[3], const double hi[3])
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

    inline std::vector<planeSet> planeSetsFor(const std::vector<sgh::InstanceIn>& scene, uint32_t cameras, uint32_t halfSpaces, uint64_t seed)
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

    inline bool slotOutside(const sgh::FloatBox& box, const sgh::Plane (&planes)[6])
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

    inline std::string emittedSlots(const sgh::File& f, const sgh::CullResult& c, std::vector<uint8_t>& emitted)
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

    template <typename T>
    inline bool sameElementBytes(const std::vector<T>& x, const std::vector<T>& y)
    {
        if (x.size() != y.size())
        {
            return false;
        }
        return x.empty() || std::memcmp(x.data(), y.data(), x.size() * sizeof(T)) == 0;
    }

    inline std::string foldTableDifference(const sgh::File& x, const sgh::File& y)
    {
        if (!sameElementBytes(x.instanceBoxes, y.instanceBoxes))
        {
            return std::format("instanceBoxes differ ({} vs {} entries)", x.instanceBoxes.size(), y.instanceBoxes.size());
        }
        if (!sameElementBytes(x.cullFlags, y.cullFlags))
        {
            return std::format("cullFlags differ ({} vs {} entries)", x.cullFlags.size(), y.cullFlags.size());
        }
        if (!sameElementBytes(x.groupSlotBegin, y.groupSlotBegin))
        {
            return std::format("groupSlotBegin differs ({} vs {} entries)", x.groupSlotBegin.size(), y.groupSlotBegin.size());
        }
        if (!sameElementBytes(x.groupLevel, y.groupLevel))
        {
            return std::format("groupLevel differs ({} vs {} entries)", x.groupLevel.size(), y.groupLevel.size());
        }
        if (!sameElementBytes(x.slotInstance, y.slotInstance))
        {
            return std::format("slotInstance differs ({} vs {} entries)", x.slotInstance.size(), y.slotInstance.size());
        }
        if (!sameElementBytes(x.slotKey, y.slotKey))
        {
            return std::format("slotKey differs ({} vs {} entries)", x.slotKey.size(), y.slotKey.size());
        }
        if (!sameElementBytes(x.keyToSlot, y.keyToSlot))
        {
            return std::format("keyToSlot differs ({} vs {} entries)", x.keyToSlot.size(), y.keyToSlot.size());
        }
        if (!sameElementBytes(x.groupBoxes, y.groupBoxes))
        {
            return std::format("groupBoxes differ ({} vs {} entries)", x.groupBoxes.size(), y.groupBoxes.size());
        }
        if (x.instanceCount != y.instanceCount || x.groupCount != y.groupCount)
        {
            return std::format("counts differ: instances {} vs {}, groups {} vs {}",
                x.instanceCount, y.instanceCount, x.groupCount, y.groupCount);
        }
        return {};
    }

    inline std::string fileDifferenceExceptHashes(const sgh::File& x, const sgh::File& y)
    {
        const std::string tables = foldTableDifference(x, y);
        if (!tables.empty())
        {
            return tables;
        }
        if (x.version != y.version || x.levelId != y.levelId || x.quantShift != y.quantShift)
        {
            return std::format("version {} vs {}, levelId {} vs {}, quantShift {} vs {}", x.version, y.version, x.levelId, y.levelId, x.quantShift, y.quantShift);
        }
        for (int a = 0; a < 3; ++a)
        {
            if (x.origin[a] != y.origin[a])
            {
                return std::format("origin[{}] {} vs {}", a, x.origin[a], y.origin[a]);
            }
        }
        if (x.nodeCount != y.nodeCount || x.rootRef != y.rootRef || x.maxDepth != y.maxDepth)
        {
            return std::format("nodeCount {} vs {}, rootRef {:08x} vs {:08x}, maxDepth {} vs {}", x.nodeCount, y.nodeCount, x.rootRef, y.rootRef, x.maxDepth, y.maxDepth);
        }
        if (std::memcmp(&x.rootBox, &y.rootBox, sizeof(sgh::FloatBox)) != 0)
        {
            return "rootBox differs";
        }
        for (uint32_t s = 0; s < sgh::SECTION_COUNT; ++s)
        {
            const sgh::SectionEntry& sx = x.sections[s];
            const sgh::SectionEntry& sy = y.sections[s];
            if (sx.offset != sy.offset || sx.size != sy.size || sx.alignment != sy.alignment)
            {
                return std::format("section {} layout differs: offset {} vs {}, size {} vs {}, alignment {} vs {}", s, sx.offset, sy.offset, sx.size, sy.size, sx.alignment, sy.alignment);
            }
        }
        if (!sameElementBytes(x.nodes, y.nodes))
        {
            return std::format("nodes differ ({} vs {} nodes)", x.nodes.size(), y.nodes.size());
        }
        return {};
    }
}
