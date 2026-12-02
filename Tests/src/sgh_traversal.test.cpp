#include "property_harness.hpp"
#include "sgh_test_support.hpp"

#include <sgh_bake.hpp>
#include <world/spatial_hierarchy.hpp>

#include <DirectXMath.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <limits>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#define SGH_TRAVERSAL_FAIL(message) ::test::recordFailure(__FILE__, __LINE__, (message))

namespace
{
    using namespace sghtest;

    std::atomic<int> g_traversalAssertCount{ 0 };
    std::mutex g_traversalAssertMutex;
    std::string g_traversalFirstAssert;
    int g_traversalRecorderDepth = 0;

    void traversalAssertHandler(const char* expr, const char* file, int line)
    {
        if (g_traversalAssertCount.fetch_add(1) == 0)
        {
            const std::lock_guard<std::mutex> lock(g_traversalAssertMutex);
            g_traversalFirstAssert = std::string(expr) + " (" + file + ":" + std::to_string(line) + ")";
        }
    }

    class traversalAssertRecorder
    {
    public:
        traversalAssertRecorder()
        {
            if (g_traversalRecorderDepth == 0)
            {
                g_traversalAssertCount.store(0);
                {
                    const std::lock_guard<std::mutex> lock(g_traversalAssertMutex);
                    g_traversalFirstAssert.clear();
                }
                sgh::setAssertHandler(&traversalAssertHandler);
            }
            ++g_traversalRecorderDepth;
            baseline = g_traversalAssertCount.load();
        }

        ~traversalAssertRecorder()
        {
            --g_traversalRecorderDepth;
            if (g_traversalRecorderDepth == 0)
            {
                sgh::setAssertHandler(nullptr);
            }
        }

        traversalAssertRecorder(const traversalAssertRecorder&) = delete;
        traversalAssertRecorder& operator=(const traversalAssertRecorder&) = delete;

        int count() const
        {
            return g_traversalAssertCount.load() - baseline;
        }

        std::string first() const
        {
            const std::lock_guard<std::mutex> lock(g_traversalAssertMutex);
            return g_traversalFirstAssert;
        }

    private:
        int baseline = 0;
    };

    constexpr float TRAVERSAL_INF = std::numeric_limits<float>::infinity();
    constexpr float TRAVERSAL_NAN = std::numeric_limits<float>::quiet_NaN();
    constexpr double TRAVERSAL_PI = 3.14159265358979323846;

    struct cameraSpec
    {
        float eye[3] = { 0.0f, 0.0f, 0.0f };
        float dir[3] = { 0.0f, 0.0f, -1.0f };
        float fovY = 1.0f;
        float aspect = 1.0f;
        float nearDist = 0.1f;
        float farDist = 100.0f;
        bool reverseZ = false;
    };

    struct matrix16
    {
        float m[16] = {};
    };

    matrix16 viewProjOf(const cameraSpec& cam)
    {
        const DirectX::XMVECTOR eye = DirectX::XMVectorSet(cam.eye[0], cam.eye[1], cam.eye[2], 1.0f);
        const DirectX::XMVECTOR dir = DirectX::XMVectorSet(cam.dir[0], cam.dir[1], cam.dir[2], 0.0f);
        const float dirLength = std::sqrt(cam.dir[0] * cam.dir[0] + cam.dir[1] * cam.dir[1] + cam.dir[2] * cam.dir[2]);
        const bool steep = std::abs(cam.dir[1]) > 0.9f * dirLength;
        const DirectX::XMVECTOR up = steep ? DirectX::XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f) : DirectX::XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
        const DirectX::XMMATRIX view = DirectX::XMMatrixLookToRH(eye, dir, up);
        const DirectX::XMMATRIX proj = cam.reverseZ
            ? DirectX::XMMatrixPerspectiveFovRH(cam.fovY, cam.aspect, cam.farDist, cam.nearDist)
            : DirectX::XMMatrixPerspectiveFovRH(cam.fovY, cam.aspect, cam.nearDist, cam.farDist);
        DirectX::XMFLOAT4X4 stored;
        DirectX::XMStoreFloat4x4(&stored, DirectX::XMMatrixMultiply(view, proj));
        matrix16 out;
        for (int r = 0; r < 4; ++r)
        {
            for (int c = 0; c < 4; ++c)
            {
                out.m[r * 4 + c] = stored.m[r][c];
            }
        }
        return out;
    }

    void unprojectNdc(const matrix16& vp, double x, double y, double z, double (&out)[3])
    {
        DirectX::XMFLOAT4X4 stored;
        for (int r = 0; r < 4; ++r)
        {
            for (int c = 0; c < 4; ++c)
            {
                stored.m[r][c] = vp.m[r * 4 + c];
            }
        }
        const DirectX::XMMATRIX inverse = DirectX::XMMatrixInverse(nullptr, DirectX::XMLoadFloat4x4(&stored));
        const DirectX::XMVECTOR ndc = DirectX::XMVectorSet(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z), 1.0f);
        DirectX::XMFLOAT3 world;
        DirectX::XMStoreFloat3(&world, DirectX::XMVector3TransformCoord(ndc, inverse));
        out[0] = world.x;
        out[1] = world.y;
        out[2] = world.z;
    }

    struct clipBounds
    {
        double value[6] = {};
        double tolerance[6] = {};
    };

    clipBounds clipBoundsOf(const matrix16& vp, const double (&p)[3])
    {
        const double hom[4] = { p[0], p[1], p[2], 1.0 };
        double clip[4] = {};
        double magnitude[4] = {};
        for (int c = 0; c < 4; ++c)
        {
            for (int r = 0; r < 4; ++r)
            {
                clip[c] += hom[r] * static_cast<double>(vp.m[r * 4 + c]);
                magnitude[c] += std::abs(hom[r] * static_cast<double>(vp.m[r * 4 + c]));
            }
        }
        clipBounds b;
        b.value[0] = clip[3] + clip[0];
        b.value[1] = clip[3] - clip[0];
        b.value[2] = clip[3] + clip[1];
        b.value[3] = clip[3] - clip[1];
        b.value[4] = clip[2];
        b.value[5] = clip[3] - clip[2];
        const double scale[6] = {
            magnitude[3] + magnitude[0], magnitude[3] + magnitude[0],
            magnitude[3] + magnitude[1], magnitude[3] + magnitude[1],
            magnitude[2], magnitude[3] + magnitude[2]
        };
        for (int i = 0; i < 6; ++i)
        {
            b.tolerance[i] = 1.0e-5 * scale[i] + 1.0e-12;
        }
        return b;
    }

    double planeAt(const sgh::Plane& plane, const double (&p)[3])
    {
        return static_cast<double>(plane.nx) * p[0] + static_cast<double>(plane.ny) * p[1] + static_cast<double>(plane.nz) * p[2] + static_cast<double>(plane.d);
    }

    bool isFinitePlane(const sgh::Plane& plane)
    {
        return std::isfinite(plane.nx) && std::isfinite(plane.ny) && std::isfinite(plane.nz) && std::isfinite(plane.d);
    }

    planeSet planesOf(const matrix16& vp)
    {
        planeSet ps;
        sgh::extractFrustumPlanes(vp.m, ps.planes);
        return ps;
    }

    double genUnit()
    {
        return static_cast<double>(*rc::gen::inRange(0, 1001)) / 1000.0;
    }

    void normalizedDirection(double (&dir)[3])
    {
        if (dot3(dir, dir) < 1.0e-6)
        {
            dir[0] = 0.0;
            dir[1] = 0.0;
            dir[2] = -1.0;
        }
        normalize3(dir);
    }

    cameraSpec genCamera()
    {
        cameraSpec cam;
        for (float& e : cam.eye)
        {
            e = static_cast<float>(*rc::gen::inRange(-500, 501));
        }
        double dir[3] = {};
        for (double& d : dir)
        {
            d = static_cast<double>(*rc::gen::inRange(-100, 101));
        }
        normalizedDirection(dir);
        for (int a = 0; a < 3; ++a)
        {
            cam.dir[a] = static_cast<float>(dir[a]);
        }
        cam.fovY = static_cast<float>(static_cast<double>(*rc::gen::inRange(20, 121)) * TRAVERSAL_PI / 180.0);
        cam.aspect = static_cast<float>(*rc::gen::inRange(50, 251)) / 100.0f;
        cam.nearDist = static_cast<float>(*rc::gen::inRange(1, 101)) / 100.0f;
        cam.farDist = cam.nearDist + static_cast<float>(*rc::gen::inRange(10, 2001));
        cam.reverseZ = *rc::gen::arbitrary<bool>();
        return cam;
    }

    cameraSpec genCameraFor(const sceneBounds& b)
    {
        const double span = spanOf(b);
        cameraSpec cam;
        for (int a = 0; a < 3; ++a)
        {
            cam.eye[a] = static_cast<float>(b.lo[a] - 0.25 * span + genUnit() * (b.hi[a] - b.lo[a] + 0.5 * span));
        }
        double dir[3] = {};
        for (double& d : dir)
        {
            d = 2.0 * genUnit() - 1.0;
        }
        normalizedDirection(dir);
        for (int a = 0; a < 3; ++a)
        {
            cam.dir[a] = static_cast<float>(dir[a]);
        }
        cam.fovY = static_cast<float>(0.35 + genUnit() * 1.6);
        cam.aspect = static_cast<float>(0.5 + genUnit() * 2.0);
        cam.nearDist = static_cast<float>(span * (0.001 + 0.02 * genUnit()));
        cam.farDist = cam.nearDist + static_cast<float>(span * (0.5 + 2.0 * genUnit()));
        cam.reverseZ = *rc::gen::arbitrary<bool>();
        return cam;
    }

    cameraSpec cameraFor(splitMix64& rng, const sceneBounds& b)
    {
        const double span = spanOf(b);
        cameraSpec cam;
        for (int a = 0; a < 3; ++a)
        {
            cam.eye[a] = static_cast<float>(b.lo[a] - 0.25 * span + rng.unit() * (b.hi[a] - b.lo[a] + 0.5 * span));
        }
        double dir[3] = {};
        if (rng.below(3) == 0)
        {
            for (int a = 0; a < 3; ++a)
            {
                dir[a] = 0.5 * (b.lo[a] + b.hi[a]) - static_cast<double>(cam.eye[a]);
            }
        }
        else
        {
            for (double& d : dir)
            {
                d = 2.0 * rng.unit() - 1.0;
            }
        }
        normalizedDirection(dir);
        for (int a = 0; a < 3; ++a)
        {
            cam.dir[a] = static_cast<float>(dir[a]);
        }
        cam.fovY = static_cast<float>(0.35 + rng.unit() * 1.6);
        cam.aspect = static_cast<float>(0.5 + rng.unit() * 2.0);
        cam.nearDist = static_cast<float>(span * (0.001 + 0.02 * rng.unit()));
        cam.farDist = cam.nearDist + static_cast<float>(span * (0.5 + 2.0 * rng.unit()));
        cam.reverseZ = rng.below(2) == 1;
        return cam;
    }

    struct bakedFile
    {
        bool ok = false;
        std::string failure;
        std::vector<uint8_t> bytes;
        sgh::File file;
    };

    bakedFile bakeAndRead(const std::vector<sgh::InstanceIn>& scene)
    {
        bakedFile out;
        const traversalAssertRecorder recorder;
        const sgh::BuildResult built = sgh::build(scene, 0, exactParams(1, false));
        if (!built.ok)
        {
            out.failure = "build failed: " + built.error;
            return out;
        }
        const sgh::ReadResult rd = sgh::readFile(built.bytes);
        if (!rd.ok)
        {
            out.failure = "readFile rejected the bake: " + rd.error;
            return out;
        }
        if (recorder.count() != 0)
        {
            out.failure = std::format("{} SGH_VERIFY failure(s) during bake/read, first: {}", recorder.count(), recorder.first());
            return out;
        }
        out.bytes = built.bytes;
        out.file = rd.file;
        out.ok = true;
        return out;
    }

    struct namedScene
    {
        const char* name;
        std::vector<sgh::InstanceIn> instances;
    };

    std::vector<sgh::InstanceIn> indexKeyed(std::vector<sgh::InstanceIn> scene)
    {
        for (size_t i = 0; i < scene.size(); ++i)
        {
            scene[i].key = static_cast<uint64_t>(i);
        }
        return scene;
    }

    std::vector<namedScene> traversalScenes()
    {
        std::vector<namedScene> scenes;
        scenes.push_back({ "uniform", indexKeyed(uniformScene(600, 600, 4, 4, 0x7a01ull)) });
        scenes.push_back({ "clustered", indexKeyed(clusteredScene(600, 8, 2000, 60, 32, 0x7a02ull)) });
        scenes.push_back({ "grid", indexKeyed(gridScene(8, 16, 9)) });
        scenes.push_back({ "stack", indexKeyed(stackField(16, 20, 100, 10)) });
        scenes.push_back({ "paired-grid", indexKeyed(pairedGridScene()) });
        return scenes;
    }

    std::vector<sgh::WorldBounds> worldBoundsOf(const std::vector<sgh::InstanceIn>& scene)
    {
        std::vector<sgh::WorldBounds> bounds(scene.size());
        for (size_t i = 0; i < scene.size(); ++i)
        {
            for (int a = 0; a < 3; ++a)
            {
                bounds[i].mn[a] = scene[i].worldMin[a];
                bounds[i].mx[a] = scene[i].worldMax[a];
            }
        }
        return bounds;
    }

    std::vector<uint32_t> expandRanges(const std::vector<sgh::IndexRange>& ranges)
    {
        std::vector<uint32_t> out;
        for (const sgh::IndexRange& r : ranges)
        {
            for (uint32_t v = r.begin; v < r.end; ++v)
            {
                out.push_back(v);
            }
        }
        return out;
    }

    std::vector<uint32_t> sortedCopy(std::vector<uint32_t> values)
    {
        std::sort(values.begin(), values.end());
        return values;
    }

    std::string frontToBackViolation(const char* what, const std::vector<uint32_t>& list, const std::vector<sgh::FloatBox>& boxes, const float (&eye)[3])
    {
        for (size_t i = 0; i < list.size(); ++i)
        {
            if (list[i] >= boxes.size())
            {
                return std::format("{} entry {} index {} has no box", what, i, list[i]);
            }
        }
        for (size_t i = 1; i < list.size(); ++i)
        {
            const float previous = sgh::boxDistanceSq(boxes[list[i - 1]], eye);
            const float current = sgh::boxDistanceSq(boxes[list[i]], eye);
            const bool ordered = previous < current || (previous == current && list[i - 1] < list[i]);
            if (!ordered)
            {
                return std::format("{} entries {} and {} are out of front-to-back order: ({}, {}) then ({}, {})", what, i - 1, i, previous, list[i - 1], current, list[i]);
            }
        }
        return {};
    }

    uint32_t memberSum(const sgh::File& f, const std::vector<uint32_t>& groups)
    {
        uint32_t total = 0;
        for (const uint32_t g : groups)
        {
            total += f.groupSlotBegin[g + 1] - f.groupSlotBegin[g];
        }
        return total;
    }

    std::string cullListViolation(const sgh::File& f, const sgh::CullResult& cull, const sgh::CullLists& lists, const float (&eye)[3])
    {
        if (sortedCopy(lists.groups) != expandRanges(cull.groupRanges))
        {
            return std::format("group list ({} entries) is not the expanded group ranges ({} entries) exactly once", lists.groups.size(), expandRanges(cull.groupRanges).size());
        }
        if (sortedCopy(lists.leaves) != expandRanges(cull.leafRanges))
        {
            return std::format("leaf list ({} entries) is not the expanded leaf ranges ({} entries) exactly once", lists.leaves.size(), expandRanges(cull.leafRanges).size());
        }
        if (lists.memberCount != memberSum(f, lists.groups))
        {
            return std::format("memberCount {} != sum of group sizes {}", lists.memberCount, memberSum(f, lists.groups));
        }
        if (static_cast<uint64_t>(lists.leaves.size()) + lists.memberCount > f.instanceCount)
        {
            return std::format("candidate bound {} exceeds instanceCount {}", lists.leaves.size() + lists.memberCount, f.instanceCount);
        }
        const std::string groupOrder = frontToBackViolation("group list", lists.groups, f.groupBoxes, eye);
        if (!groupOrder.empty())
        {
            return groupOrder;
        }
        return frontToBackViolation("leaf list", lists.leaves, f.instanceBoxes, eye);
    }

    std::vector<uint8_t> candidateCoverage(const sgh::File& f, const sgh::CullLists& lists)
    {
        std::vector<uint8_t> seen(f.instanceCount, 0);
        for (const uint32_t g : lists.groups)
        {
            for (uint32_t s = f.groupSlotBegin[g]; s < f.groupSlotBegin[g + 1]; ++s)
            {
                seen[s] += 1;
            }
        }
        for (const uint32_t slot : lists.leaves)
        {
            seen[slot] += 1;
        }
        return seen;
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
        return x.ok == y.ok && sameRanges(x.groupRanges, y.groupRanges) && sameRanges(x.leafRanges, y.leafRanges);
    }

    bool sameLists(const sgh::CullLists& x, const sgh::CullLists& y)
    {
        return x.groups == y.groups && x.leaves == y.leaves && x.memberCount == y.memberCount;
    }

    void boxCorner(const sgh::FloatBox& box, uint32_t corner, double (&out)[3])
    {
        for (int a = 0; a < 3; ++a)
        {
            out[a] = ((corner >> a) & 1u) != 0 ? static_cast<double>(box.mx[a]) : static_cast<double>(box.mn[a]);
        }
    }

    bool strictlyInsideFrustum(const matrix16& vp, const double (&p)[3])
    {
        const clipBounds cb = clipBoundsOf(vp, p);
        for (int i = 0; i < 6; ++i)
        {
            if (!(cb.value[i] > cb.tolerance[i]))
            {
                return false;
            }
        }
        return true;
    }

    bool boxSampleStrictlyInside(const matrix16& vp, const sgh::FloatBox& box)
    {
        double center[3] = {};
        for (int a = 0; a < 3; ++a)
        {
            center[a] = 0.5 * (static_cast<double>(box.mn[a]) + static_cast<double>(box.mx[a]));
        }
        if (strictlyInsideFrustum(vp, center))
        {
            return true;
        }
        for (uint32_t corner = 0; corner < 8; ++corner)
        {
            double p[3] = {};
            boxCorner(box, corner, p);
            if (strictlyInsideFrustum(vp, p))
            {
                return true;
            }
        }
        return false;
    }

    bool sameBoxBits(const sgh::FloatBox& x, const sgh::FloatBox& y)
    {
        return std::memcmp(&x, &y, sizeof(sgh::FloatBox)) == 0;
    }

    sgh::FloatBox laneBoxOf(const sgh::Node& node, uint32_t k)
    {
        return sgh::FloatBox{ { node.minX[k], node.minY[k], node.minZ[k] }, { node.maxX[k], node.maxY[k], node.maxZ[k] } };
    }

    bool boxInside(const sgh::FloatBox& outer, const sgh::FloatBox& inner)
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

    uint32_t traversalCrc32(const uint8_t* data, size_t size)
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

    constexpr size_t TRAVERSAL_HEADER_CRC_AT = sgh::HEADER_SIZE - sizeof(uint32_t);
    constexpr size_t TRAVERSAL_TABLE_END = sgh::HEADER_SIZE + static_cast<size_t>(sgh::SECTION_COUNT) * sgh::SECTION_ENTRY_SIZE;

    void rewriteTraversalHeaderCrc(std::vector<uint8_t>& bytes)
    {
        std::vector<uint8_t> covered(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(TRAVERSAL_HEADER_CRC_AT));
        covered.insert(covered.end(), bytes.begin() + static_cast<std::ptrdiff_t>(sgh::HEADER_SIZE), bytes.begin() + static_cast<std::ptrdiff_t>(TRAVERSAL_TABLE_END));
        const uint32_t crc = traversalCrc32(covered.data(), covered.size());
        std::memcpy(bytes.data() + TRAVERSAL_HEADER_CRC_AT, &crc, sizeof(crc));
    }

    sgh::SectionEntry sectionEntryOf(const std::vector<uint8_t>& bytes, sgh::SectionId id)
    {
        sgh::SectionEntry e;
        std::memcpy(&e, bytes.data() + sgh::HEADER_SIZE + static_cast<size_t>(id) * sgh::SECTION_ENTRY_SIZE, sizeof(e));
        return e;
    }

    void patchSlotKey(std::vector<uint8_t>& bytes, uint32_t slot, uint64_t key)
    {
        const size_t entryAt = sgh::HEADER_SIZE + static_cast<size_t>(sgh::SectionId::SlotKey) * sgh::SECTION_ENTRY_SIZE;
        sgh::SectionEntry e = sectionEntryOf(bytes, sgh::SectionId::SlotKey);
        std::memcpy(bytes.data() + static_cast<size_t>(e.offset) + static_cast<size_t>(slot) * sizeof(uint64_t), &key, sizeof(key));
        e.crc = traversalCrc32(bytes.data() + static_cast<size_t>(e.offset), static_cast<size_t>(e.size));
        std::memcpy(bytes.data() + entryAt, &e, sizeof(e));
        rewriteTraversalHeaderCrc(bytes);
    }

    uint32_t slotOfKey(const sgh::File& f, uint64_t key)
    {
        for (uint32_t slot = 0; slot < f.instanceCount; ++slot)
        {
            if (f.slotKey[slot] == key)
            {
                return slot;
            }
        }
        return f.instanceCount;
    }
}

TEST(sghTraversal_roundtrip_property_extracted_planes_equal_clip_space_bounds)
{
    const auto property = [] {
        const cameraSpec cam = genCamera();
        const matrix16 vp = viewProjOf(cam);
        const planeSet ps = planesOf(vp);
        for (const sgh::Plane& plane : ps.planes)
        {
            RC_ASSERT(isFinitePlane(plane));
        }
        for (int sample = 0; sample < 24; ++sample)
        {
            double p[3] = {};
            const int mode = *rc::gen::inRange(0, 3);
            if (mode == 0)
            {
                for (int a = 0; a < 3; ++a)
                {
                    const double reach = 1.5 * static_cast<double>(cam.farDist);
                    p[a] = static_cast<double>(cam.eye[a]) + (2.0 * genUnit() - 1.0) * reach;
                }
            }
            else
            {
                const double spread = mode == 1 ? 0.95 : 1.4;
                const double x = (2.0 * genUnit() - 1.0) * spread;
                const double y = (2.0 * genUnit() - 1.0) * spread;
                const double z = mode == 1 ? 0.02 + 0.96 * genUnit() : -0.2 + 1.4 * genUnit();
                unprojectNdc(vp, x, y, z, p);
            }
            const bool usable = std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2])
                && std::abs(p[0]) < 1.0e6 && std::abs(p[1]) < 1.0e6 && std::abs(p[2]) < 1.0e6;
            if (!usable)
            {
                continue;
            }
            const clipBounds cb = clipBoundsOf(vp, p);
            bool inside = true;
            for (int i = 0; i < 6; ++i)
            {
                inside = inside && cb.value[i] >= 0.0;
            }
            for (int i = 0; i < 6; ++i)
            {
                const double distance = planeAt(ps.planes[i], p);
                RC_ASSERT(std::abs(distance - cb.value[i]) <= cb.tolerance[i]);
                if (inside)
                {
                    RC_ASSERT(distance >= -cb.tolerance[i]);
                }
                if (cb.value[i] < -cb.tolerance[i])
                {
                    RC_ASSERT(distance < 0.0);
                }
            }
        }
    };
    EXPECT_PROPERTY("each extracted plane evaluates to its clip-space bound (w+x, w-x, w+y, w-y, z, w-z); inside points are >= -eps, points past a bound are negative on that plane", property);
}

TEST(sghTraversal_roundtrip_planes_on_axis_points_classify_near_far_and_sides)
{
    for (const bool reverseZ : { false, true })
    {
        cameraSpec cam;
        cam.eye[0] = 10.0f;
        cam.eye[1] = -4.0f;
        cam.eye[2] = 3.0f;
        cam.dir[0] = 0.0f;
        cam.dir[1] = 0.0f;
        cam.dir[2] = -1.0f;
        cam.fovY = static_cast<float>(TRAVERSAL_PI / 2.0);
        cam.aspect = 1.0f;
        cam.nearDist = 1.0f;
        cam.farDist = 100.0f;
        cam.reverseZ = reverseZ;
        const planeSet ps = planesOf(viewProjOf(cam));
        const auto at = [&](double forward, double right, double upward, double (&out)[3])
        {
            out[0] = 10.0 + right;
            out[1] = -4.0 + upward;
            out[2] = 3.0 - forward;
        };
        double p[3] = {};
        at(50.0, 0.0, 0.0, p);
        for (int i = 0; i < 6; ++i)
        {
            EXPECT_TRUE(planeAt(ps.planes[i], p) > 0.0);
        }
        at(0.5, 0.0, 0.0, p);
        int negative = 0;
        for (int i = 0; i < 6; ++i)
        {
            negative += planeAt(ps.planes[i], p) < 0.0 ? 1 : 0;
        }
        EXPECT_EQ(negative, 1);
        EXPECT_TRUE(planeAt(ps.planes[reverseZ ? 5 : 4], p) < 0.0);
        at(150.0, 0.0, 0.0, p);
        negative = 0;
        for (int i = 0; i < 6; ++i)
        {
            negative += planeAt(ps.planes[i], p) < 0.0 ? 1 : 0;
        }
        EXPECT_EQ(negative, 1);
        EXPECT_TRUE(planeAt(ps.planes[reverseZ ? 4 : 5], p) < 0.0);
        at(50.0, -60.0, 0.0, p);
        EXPECT_TRUE(planeAt(ps.planes[0], p) < 0.0);
        EXPECT_TRUE(planeAt(ps.planes[1], p) > 0.0);
        at(50.0, 60.0, 0.0, p);
        EXPECT_TRUE(planeAt(ps.planes[1], p) < 0.0);
        EXPECT_TRUE(planeAt(ps.planes[0], p) > 0.0);
        at(50.0, 0.0, -60.0, p);
        EXPECT_TRUE(planeAt(ps.planes[2], p) < 0.0);
        EXPECT_TRUE(planeAt(ps.planes[3], p) > 0.0);
        at(50.0, 0.0, 60.0, p);
        EXPECT_TRUE(planeAt(ps.planes[3], p) < 0.0);
        EXPECT_TRUE(planeAt(ps.planes[2], p) > 0.0);
        at(-50.0, 0.0, 0.0, p);
        bool behindRejected = false;
        for (int i = 0; i < 6; ++i)
        {
            behindRejected = behindRejected || planeAt(ps.planes[i], p) < 0.0;
        }
        EXPECT_TRUE(behindRejected);
    }
}

TEST(sghTraversal_metamorphic_scaling_view_proj_keeps_plane_signs_and_cull)
{
    const std::vector<sgh::InstanceIn> scene = indexKeyed(uniformScene(400, 600, 4, 4, 0x7a10ull));
    const bakedFile baked = bakeAndRead(scene);
    if (!baked.ok)
    {
        SGH_TRAVERSAL_FAIL("scaling base: " + baked.failure);
        return;
    }
    const sgh::File& f = baked.file;
    const sceneBounds b = boundsOf(scene);
    splitMix64 rng{ 0x7a11ull };
    const traversalAssertRecorder recorder;
    for (int trial = 0; trial < 16; ++trial)
    {
        const cameraSpec cam = cameraFor(rng, b);
        const matrix16 vp = viewProjOf(cam);
        const planeSet base = planesOf(vp);
        const sgh::CullResult baseCull = sgh::cullFrustum(f, base.planes);
        EXPECT_TRUE(baseCull.ok);
        for (const float k : { 0.25f, 2.0f, 1024.0f, 1.0f / 1024.0f })
        {
            matrix16 scaled = vp;
            for (float& v : scaled.m)
            {
                v *= k;
            }
            const planeSet ps = planesOf(scaled);
            for (int i = 0; i < 6; ++i)
            {
                const bool exact = ps.planes[i].nx == k * base.planes[i].nx && ps.planes[i].ny == k * base.planes[i].ny
                    && ps.planes[i].nz == k * base.planes[i].nz && ps.planes[i].d == k * base.planes[i].d;
                if (!exact)
                {
                    SGH_TRAVERSAL_FAIL(std::format("trial {} k={} plane {} is not exactly k times the unscaled plane", trial, k, i));
                }
            }
            if (!sameCull(baseCull, sgh::cullFrustum(f, ps.planes)))
            {
                SGH_TRAVERSAL_FAIL(std::format("trial {}: scaling viewProj by the power of two {} changed the cull result", trial, k));
            }
        }
        for (const float k : { 3.0f, 0.1f, 1000.0f })
        {
            matrix16 scaled = vp;
            for (float& v : scaled.m)
            {
                v *= k;
            }
            const planeSet ps = planesOf(scaled);
            for (uint32_t slot = 0; slot < f.instanceCount; slot += 7)
            {
                for (uint32_t corner = 0; corner < 8; ++corner)
                {
                    double p[3] = {};
                    boxCorner(f.instanceBoxes[slot], corner, p);
                    const clipBounds cb = clipBoundsOf(vp, p);
                    for (int i = 0; i < 6; ++i)
                    {
                        const double before = planeAt(base.planes[i], p);
                        const double after = planeAt(ps.planes[i], p);
                        if (std::abs(before) > cb.tolerance[i] && (before > 0.0) != (after > 0.0))
                        {
                            SGH_TRAVERSAL_FAIL(std::format("trial {} k={} slot {} corner {} plane {}: sign flipped {} -> {}", trial, k, slot, corner, i, before, after));
                        }
                    }
                }
            }
        }
    }
    EXPECT_EQ(recorder.count(), 0);
}

TEST(sghTraversal_fuzz_non_finite_view_proj_gives_non_finite_planes_and_cull_fails_cleanly)
{
    const bakedFile baked = bakeAndRead(indexKeyed(pairedGridScene()));
    if (!baked.ok)
    {
        SGH_TRAVERSAL_FAIL("non-finite base: " + baked.failure);
        return;
    }
    cameraSpec cam;
    cam.eye[0] = 1.0f;
    cam.eye[1] = 1.0f;
    cam.eye[2] = 5.0f;
    const matrix16 vp = viewProjOf(cam);
    const float eye[3] = { 1.0f, 1.0f, 5.0f };
    const traversalAssertRecorder recorder;
    for (const float bad : { TRAVERSAL_NAN, TRAVERSAL_INF, -TRAVERSAL_INF })
    {
        for (int index = 0; index < 16; ++index)
        {
            matrix16 m = vp;
            m.m[index] = bad;
            const planeSet ps = planesOf(m);
            int nonFinite = 0;
            for (const sgh::Plane& plane : ps.planes)
            {
                nonFinite += isFinitePlane(plane) ? 0 : 1;
            }
            if (nonFinite == 0)
            {
                SGH_TRAVERSAL_FAIL(std::format("matrix entry {} = {} produced six finite planes", index, bad));
            }
            for (const sgh::CullPath path : { sgh::CullPath::Scalar, sgh::CullPath::Auto })
            {
                const sgh::CullResult cull = sgh::cullFrustum(baked.file, ps.planes, path);
                if (cull.ok || cull.error.empty())
                {
                    SGH_TRAVERSAL_FAIL(std::format("matrix entry {} = {}: cullFrustum ok={} error='{}'", index, bad, cull.ok, cull.error));
                }
                const sgh::CullLists lists = sgh::buildCullLists(baked.file, cull, eye);
                EXPECT_TRUE(lists.groups.empty() && lists.leaves.empty() && lists.memberCount == 0u);
            }
        }
    }
    {
        matrix16 m;
        for (float& v : m.m)
        {
            v = TRAVERSAL_NAN;
        }
        const planeSet ps = planesOf(m);
        for (const sgh::Plane& plane : ps.planes)
        {
            EXPECT_FALSE(isFinitePlane(plane));
        }
        EXPECT_FALSE(sgh::cullFrustum(baked.file, ps.planes).ok);
    }
    {
        const matrix16 zero;
        const planeSet ps = planesOf(zero);
        const sgh::CullResult cull = sgh::cullFrustum(baked.file, ps.planes);
        EXPECT_TRUE(cull.ok);
        const sgh::CullLists lists = sgh::buildCullLists(baked.file, cull, eye);
        EXPECT_EQ(static_cast<uint64_t>(lists.leaves.size()) + lists.memberCount, uint64_t{ baked.file.instanceCount });
    }
    EXPECT_EQ(recorder.count(), 0);
}

TEST(sghTraversal_metamorphic_property_box_distance_zero_inside_growing_outside_translation_invariant)
{
    const auto property = [] {
        sgh::FloatBox box;
        for (int a = 0; a < 3; ++a)
        {
            box.mn[a] = static_cast<float>(*rc::gen::inRange(-100, 101));
            box.mx[a] = box.mn[a] + static_cast<float>(*rc::gen::inRange(0, 51));
        }
        float inside[3] = {};
        for (int a = 0; a < 3; ++a)
        {
            inside[a] = static_cast<float>(*rc::gen::inRange(static_cast<int>(box.mn[a]), static_cast<int>(box.mx[a]) + 1));
        }
        RC_ASSERT(sgh::boxDistanceSq(box, inside) == 0.0f);

        const int axis = *rc::gen::inRange(0, 3);
        const bool above = *rc::gen::arbitrary<bool>();
        const int t1 = *rc::gen::inRange(1, 1000);
        const int t2 = t1 + *rc::gen::inRange(1, 1000);
        float e1[3] = { inside[0], inside[1], inside[2] };
        float e2[3] = { inside[0], inside[1], inside[2] };
        e1[axis] = above ? box.mx[axis] + static_cast<float>(t1) : box.mn[axis] - static_cast<float>(t1);
        e2[axis] = above ? box.mx[axis] + static_cast<float>(t2) : box.mn[axis] - static_cast<float>(t2);
        const float d1 = sgh::boxDistanceSq(box, e1);
        const float d2 = sgh::boxDistanceSq(box, e2);
        RC_ASSERT(d1 == static_cast<float>(t1) * static_cast<float>(t1));
        RC_ASSERT(d2 == static_cast<float>(t2) * static_cast<float>(t2));
        RC_ASSERT(d1 < d2);

        float g[3] = {};
        double reference = 0.0;
        for (int a = 0; a < 3; ++a)
        {
            g[a] = static_cast<float>(*rc::gen::inRange(-2000, 2001));
            const double gap = (std::max)({ static_cast<double>(box.mn[a]) - g[a], static_cast<double>(g[a]) - box.mx[a], 0.0 });
            reference += gap * gap;
        }
        const float dg = sgh::boxDistanceSq(box, g);
        RC_ASSERT(static_cast<double>(dg) == reference);

        float offset[3] = {};
        sgh::FloatBox moved = box;
        float movedEye[3] = {};
        for (int a = 0; a < 3; ++a)
        {
            offset[a] = static_cast<float>(*rc::gen::inRange(-1000, 1001));
            moved.mn[a] = box.mn[a] + offset[a];
            moved.mx[a] = box.mx[a] + offset[a];
            movedEye[a] = g[a] + offset[a];
        }
        RC_ASSERT(sgh::boxDistanceSq(moved, movedEye) == dg);

        for (int a = 0; a < 3; ++a)
        {
            float further[3] = { g[0], g[1], g[2] };
            if (g[a] > box.mx[a])
            {
                further[a] = g[a] + 1.0f;
                RC_ASSERT(sgh::boxDistanceSq(box, further) > dg);
            }
            else if (g[a] < box.mn[a])
            {
                further[a] = g[a] - 1.0f;
                RC_ASSERT(sgh::boxDistanceSq(box, further) > dg);
            }
        }
    };
    EXPECT_PROPERTY("boxDistanceSq is 0 inside, t^2 straight off a face, strictly growing with t, exact on integer grids, and translation invariant", property);
}

TEST(sghTraversal_metamorphic_box_distance_boundaries)
{
    const sgh::FloatBox box{ { -1.0f, 2.0f, 5.0f }, { 3.0f, 2.0f, 9.0f } };
    for (uint32_t corner = 0; corner < 8; ++corner)
    {
        const float eye[3] = {
            (corner & 1u) != 0 ? box.mx[0] : box.mn[0],
            (corner & 2u) != 0 ? box.mx[1] : box.mn[1],
            (corner & 4u) != 0 ? box.mx[2] : box.mn[2]
        };
        EXPECT_TRUE(sgh::boxDistanceSq(box, eye) == 0.0f);
    }
    const float justOutside[3] = { std::nextafter(3.0f, TRAVERSAL_INF), 2.0f, 5.0f };
    EXPECT_TRUE(sgh::boxDistanceSq(box, justOutside) >= 0.0f);
    const float flatSide[3] = { 0.0f, 5.0f, 6.0f };
    EXPECT_TRUE(sgh::boxDistanceSq(box, flatSide) == 9.0f);
    const float cornerFar[3] = { 6.0f, 6.0f, 21.0f };
    EXPECT_TRUE(sgh::boxDistanceSq(box, cornerFar) == 9.0f + 16.0f + 144.0f);
    const sgh::FloatBox point{ { 1.0f, 1.0f, 1.0f }, { 1.0f, 1.0f, 1.0f } };
    const float offPoint[3] = { 4.0f, 5.0f, 1.0f };
    EXPECT_TRUE(sgh::boxDistanceSq(point, offPoint) == 25.0f);
}

TEST(sghTraversal_invariant_property_cull_lists_expand_each_range_once_sorted_front_to_back)
{
    const auto property = [] {
        const std::vector<sgh::InstanceIn> scene = genSmallScene();
        const traversalAssertRecorder recorder;
        const sgh::BuildResult built = sgh::build(scene, 0, exactParams(1, false));
        RC_ASSERT(built.ok);
        const sgh::ReadResult rd = sgh::readFile(built.bytes);
        RC_ASSERT(rd.ok);
        const sgh::File& f = rd.file;
        const sceneBounds b = boundsOf(scene);
        const cameraSpec cam = genCameraFor(b);
        const planeSet ps = planesOf(viewProjOf(cam));
        const sgh::CullResult cull = sgh::cullFrustum(f, ps.planes);
        RC_ASSERT(cull.ok);
        const double span = spanOf(b);
        float eye[3] = {};
        for (int a = 0; a < 3; ++a)
        {
            eye[a] = static_cast<float>(b.lo[a] - span + genUnit() * (b.hi[a] - b.lo[a] + 2.0 * span));
        }
        const sgh::CullLists lists = sgh::buildCullLists(f, cull, eye);
        const std::string violation = cullListViolation(f, cull, lists, eye);
        if (!violation.empty())
        {
            RC_LOG() << violation << "\n";
        }
        RC_ASSERT(violation.empty());
        const sgh::CullLists again = sgh::buildCullLists(f, cull, eye);
        RC_ASSERT(sameLists(lists, again));
        RC_ASSERT(recorder.count() == 0);
    };
    EXPECT_PROPERTY("buildCullLists emits each culled group and leaf exactly once, memberCount is the group size sum, and both lists are sorted by (boxDistanceSq, index)", property);
}

TEST(sghTraversal_invariant_cull_lists_cover_every_brute_force_survivor_and_fov_widening_keeps_visible_instances)
{
    const traversalAssertRecorder recorder;
    for (const namedScene& scene : traversalScenes())
    {
        const bakedFile baked = bakeAndRead(scene.instances);
        if (!baked.ok)
        {
            SGH_TRAVERSAL_FAIL(std::format("{}: {}", scene.name, baked.failure));
            continue;
        }
        const sgh::File& f = baked.file;
        const sceneBounds b = boundsOf(scene.instances);
        splitMix64 rng{ 0x7a20ull + f.instanceCount };
        uint64_t checkedVisible = 0;
        for (int trial = 0; trial < 24; ++trial)
        {
            const cameraSpec narrow = cameraFor(rng, b);
            cameraSpec wide = narrow;
            wide.fovY = narrow.fovY * 1.5f;
            const matrix16 narrowVp = viewProjOf(narrow);
            const planeSet narrowPlanes = planesOf(narrowVp);
            const planeSet widePlanes = planesOf(viewProjOf(wide));
            const sgh::CullResult narrowCull = sgh::cullFrustum(f, narrowPlanes.planes);
            const sgh::CullResult wideCull = sgh::cullFrustum(f, widePlanes.planes);
            if (!narrowCull.ok || !wideCull.ok)
            {
                SGH_TRAVERSAL_FAIL(std::format("{} trial {}: cull failed: '{}' / '{}'", scene.name, trial, narrowCull.error, wideCull.error));
                continue;
            }
            const sgh::CullLists narrowLists = sgh::buildCullLists(f, narrowCull, narrow.eye);
            const sgh::CullLists wideLists = sgh::buildCullLists(f, wideCull, wide.eye);
            const std::string narrowViolation = cullListViolation(f, narrowCull, narrowLists, narrow.eye);
            if (!narrowViolation.empty())
            {
                SGH_TRAVERSAL_FAIL(std::format("{} trial {} narrow: {}", scene.name, trial, narrowViolation));
            }
            const std::string wideViolation = cullListViolation(f, wideCull, wideLists, wide.eye);
            if (!wideViolation.empty())
            {
                SGH_TRAVERSAL_FAIL(std::format("{} trial {} wide: {}", scene.name, trial, wideViolation));
            }
            const std::vector<uint8_t> narrowSeen = candidateCoverage(f, narrowLists);
            const std::vector<uint8_t> wideSeen = candidateCoverage(f, wideLists);
            for (uint32_t slot = 0; slot < f.instanceCount; ++slot)
            {
                if (narrowSeen[slot] > 1 || wideSeen[slot] > 1)
                {
                    SGH_TRAVERSAL_FAIL(std::format("{} trial {}: slot {} is a candidate more than once", scene.name, trial, slot));
                    break;
                }
                if (!slotOutside(f.instanceBoxes[slot], narrowPlanes.planes) && narrowSeen[slot] == 0)
                {
                    SGH_TRAVERSAL_FAIL(std::format("{} trial {}: slot {} survives the brute-force frustum test but is neither a leaf nor a member of an emitted group", scene.name, trial, slot));
                    break;
                }
                if (boxSampleStrictlyInside(narrowVp, f.instanceBoxes[slot]))
                {
                    checkedVisible += 1;
                    if (narrowSeen[slot] == 0 || wideSeen[slot] == 0)
                    {
                        SGH_TRAVERSAL_FAIL(std::format("{} trial {}: slot {} has a point strictly inside the narrow frustum but narrow={} wide={}", scene.name, trial, slot, narrowSeen[slot], wideSeen[slot]));
                        break;
                    }
                }
            }
        }
        if (checkedVisible == 0)
        {
            SGH_TRAVERSAL_FAIL(std::format("{}: no camera saw any instance strictly inside; the FOV check is vacuous", scene.name));
        }
    }
    EXPECT_EQ(recorder.count(), 0);
}

TEST(sghTraversal_metamorphic_moving_eye_changes_only_order_and_idempotence)
{
    const traversalAssertRecorder recorder;
    for (const namedScene& scene : traversalScenes())
    {
        const bakedFile baked = bakeAndRead(scene.instances);
        if (!baked.ok)
        {
            SGH_TRAVERSAL_FAIL(std::format("{}: {}", scene.name, baked.failure));
            continue;
        }
        const sgh::File& f = baked.file;
        const sceneBounds b = boundsOf(scene.instances);
        const double span = spanOf(b);
        splitMix64 rng{ 0x7a30ull + f.instanceCount };
        for (int trial = 0; trial < 6; ++trial)
        {
            const cameraSpec cam = cameraFor(rng, b);
            const sgh::CullResult cull = sgh::cullFrustum(f, planesOf(viewProjOf(cam)).planes);
            if (!cull.ok)
            {
                SGH_TRAVERSAL_FAIL(std::format("{} trial {}: {}", scene.name, trial, cull.error));
                continue;
            }
            const sgh::CullLists reference = sgh::buildCullLists(f, cull, cam.eye);
            if (!sameLists(reference, sgh::buildCullLists(f, cull, cam.eye)))
            {
                SGH_TRAVERSAL_FAIL(std::format("{} trial {}: two calls with the same inputs differ", scene.name, trial));
            }
            const std::vector<uint32_t> groupSet = sortedCopy(reference.groups);
            const std::vector<uint32_t> leafSet = sortedCopy(reference.leaves);
            for (int move = 0; move < 8; ++move)
            {
                float eye[3] = {};
                for (int a = 0; a < 3; ++a)
                {
                    eye[a] = static_cast<float>(b.lo[a] - 3.0 * span + rng.unit() * (b.hi[a] - b.lo[a] + 6.0 * span));
                }
                const sgh::CullLists moved = sgh::buildCullLists(f, cull, eye);
                if (sortedCopy(moved.groups) != groupSet || sortedCopy(moved.leaves) != leafSet || moved.memberCount != reference.memberCount)
                {
                    SGH_TRAVERSAL_FAIL(std::format("{} trial {} move {}: moving the eye changed the emitted sets", scene.name, trial, move));
                }
                const std::string violation = cullListViolation(f, cull, moved, eye);
                if (!violation.empty())
                {
                    SGH_TRAVERSAL_FAIL(std::format("{} trial {} move {}: {}", scene.name, trial, move, violation));
                }
            }
        }
    }
    EXPECT_EQ(recorder.count(), 0);
}

TEST(sghTraversal_fuzz_cull_lists_non_finite_eye_keeps_ascending_order)
{
    const bakedFile baked = bakeAndRead(indexKeyed(uniformScene(500, 600, 4, 4, 0x7a40ull)));
    if (!baked.ok)
    {
        SGH_TRAVERSAL_FAIL("non-finite eye base: " + baked.failure);
        return;
    }
    const sgh::File& f = baked.file;
    planeSet everything = uniformPlanes(1.0f);
    const sgh::CullResult all = sgh::cullFrustum(f, everything.planes);
    const double mid[3] = { 1.0, 1.0, 1.0 };
    const double hi[3] = { 2.0, 1.5, 2.5 };
    const planeSet partial = boxPlanes(mid, hi);
    const sgh::CullResult some = sgh::cullFrustum(f, partial.planes);
    EXPECT_TRUE(all.ok && some.ok);
    const traversalAssertRecorder recorder;
    for (const sgh::CullResult* cull : { &all, &some })
    {
        for (const float bad : { TRAVERSAL_NAN, TRAVERSAL_INF, -TRAVERSAL_INF })
        {
            for (int axis = 0; axis < 3; ++axis)
            {
                float eye[3] = { 0.5f, 0.5f, 0.5f };
                eye[axis] = bad;
                const sgh::CullLists lists = sgh::buildCullLists(f, *cull, eye);
                if (lists.groups != expandRanges(cull->groupRanges) || lists.leaves != expandRanges(cull->leafRanges))
                {
                    SGH_TRAVERSAL_FAIL(std::format("eye[{}] = {}: lists are not the ascending expansion of the cull ranges", axis, bad));
                }
                EXPECT_EQ(lists.memberCount, memberSum(f, lists.groups));
            }
        }
        const float allNan[3] = { TRAVERSAL_NAN, TRAVERSAL_NAN, TRAVERSAL_NAN };
        const sgh::CullLists lists = sgh::buildCullLists(f, *cull, allNan);
        EXPECT_TRUE(lists.groups == expandRanges(cull->groupRanges) && lists.leaves == expandRanges(cull->leafRanges));
    }
    EXPECT_EQ(recorder.count(), 0);
}

TEST(sghTraversal_fuzz_cull_lists_failed_cull_is_empty_and_bad_ranges_are_skipped)
{
    const bakedFile baked = bakeAndRead(indexKeyed(pairedGridScene()));
    if (!baked.ok)
    {
        SGH_TRAVERSAL_FAIL("bad range base: " + baked.failure);
        return;
    }
    const sgh::File& base = baked.file;
    const uint32_t G = base.groupCount;
    const uint32_t N = base.instanceCount;
    const uint32_t chunk = base.groupSlotBegin.back();
    if (G < 2 || N - chunk < 2)
    {
        SGH_TRAVERSAL_FAIL(std::format("paired grid needs >= 2 groups and >= 2 leaves, has {} and {}", G, N - chunk));
        return;
    }
    const float eye[3] = { 0.0f, 0.0f, 0.0f };
    const planeSet everything = uniformPlanes(1.0f);
    const sgh::CullResult all = sgh::cullFrustum(base, everything.planes);
    EXPECT_TRUE(all.ok);

    {
        const traversalAssertRecorder recorder;
        sgh::CullResult failed = all;
        failed.ok = false;
        const sgh::CullLists lists = sgh::buildCullLists(base, failed, eye);
        EXPECT_TRUE(lists.groups.empty() && lists.leaves.empty() && lists.memberCount == 0u);
        const sgh::CullLists fresh = sgh::buildCullLists(base, sgh::CullResult{}, eye);
        EXPECT_TRUE(fresh.groups.empty() && fresh.leaves.empty() && fresh.memberCount == 0u);
        EXPECT_EQ(recorder.count(), 0);
    }
    {
        const traversalAssertRecorder recorder;
        sgh::CullResult crafted;
        crafted.ok = true;
        crafted.groupRanges = { { 0, 1 }, { G - 1, G + 1 }, { 1, 0 }, { G, G } };
        crafted.leafRanges = { { chunk, chunk + 1 }, { N, N + 1 }, { chunk + 1, chunk } };
        const sgh::CullLists lists = sgh::buildCullLists(base, crafted, eye);
        EXPECT_TRUE(lists.groups == std::vector<uint32_t>{ 0u });
        EXPECT_TRUE(lists.leaves == std::vector<uint32_t>{ chunk });
        EXPECT_EQ(lists.memberCount, base.groupSlotBegin[1] - base.groupSlotBegin[0]);
        EXPECT_EQ(recorder.count(), 4);
    }
    {
        const traversalAssertRecorder recorder;
        sgh::CullResult crafted;
        crafted.ok = true;
        crafted.groupRanges = { { 0xFFFFFFF0u, 0xFFFFFFFFu } };
        crafted.leafRanges = { { 0xFFFFFFF0u, 0xFFFFFFFFu } };
        const sgh::CullLists lists = sgh::buildCullLists(base, crafted, eye);
        EXPECT_TRUE(lists.groups.empty() && lists.leaves.empty() && lists.memberCount == 0u);
        EXPECT_EQ(recorder.count(), 2);
    }
    {
        const traversalAssertRecorder recorder;
        sgh::File m = base;
        m.groupBoxes.pop_back();
        const sgh::CullLists lists = sgh::buildCullLists(m, all, eye);
        EXPECT_TRUE(lists.groups.empty() && lists.memberCount == 0u);
        EXPECT_TRUE(sortedCopy(lists.leaves) == expandRanges(all.leafRanges));
        EXPECT_EQ(recorder.count(), static_cast<int>(all.groupRanges.size()));
    }
    {
        const traversalAssertRecorder recorder;
        sgh::File m = base;
        m.groupSlotBegin.pop_back();
        const sgh::CullLists lists = sgh::buildCullLists(m, all, eye);
        EXPECT_TRUE(lists.groups.empty() && lists.memberCount == 0u);
        EXPECT_EQ(recorder.count(), static_cast<int>(all.groupRanges.size()));
    }
    {
        const traversalAssertRecorder recorder;
        sgh::File m = base;
        m.instanceBoxes.pop_back();
        const sgh::CullLists lists = sgh::buildCullLists(m, all, eye);
        EXPECT_TRUE(lists.leaves.empty());
        EXPECT_TRUE(sortedCopy(lists.groups) == expandRanges(all.groupRanges));
        EXPECT_EQ(recorder.count(), static_cast<int>(all.leafRanges.size()));
    }
    {
        const traversalAssertRecorder recorder;
        sgh::File m = base;
        m.groupSlotBegin[1] = m.groupSlotBegin[2] + 1;
        const sgh::CullLists lists = sgh::buildCullLists(m, all, eye);
        std::vector<uint32_t> expected;
        for (uint32_t g = 0; g < G; ++g)
        {
            if (g != 1)
            {
                expected.push_back(g);
            }
        }
        EXPECT_TRUE(sortedCopy(lists.groups) == expected);
        EXPECT_EQ(lists.memberCount, memberSum(m, lists.groups));
        EXPECT_EQ(recorder.count(), 1);
    }
}

TEST(sghTraversal_roundtrip_bake_read_matches_its_own_scene)
{
    std::vector<namedScene> scenes = traversalScenes();
    scenes.push_back({ "empty", {} });
    scenes.push_back({ "single", indexKeyed({ makeCube(9, 0, 0, 0, 10) }) });
    scenes.push_back({ "two-overlapping", indexKeyed({ makeCube(9, 0, 0, 0, 10), makeCube(4, 2, 2, 2, 10) }) });
    scenes.push_back({ "skewed-chain", indexKeyed(skewedChainScene()) });
    const traversalAssertRecorder recorder;
    for (const namedScene& scene : scenes)
    {
        const bakedFile baked = bakeAndRead(scene.instances);
        if (!baked.ok)
        {
            SGH_TRAVERSAL_FAIL(std::format("{}: {}", scene.name, baked.failure));
            continue;
        }
        const std::vector<sgh::WorldBounds> bounds = worldBoundsOf(scene.instances);
        const std::string match = sgh::checkSceneMatch(baked.file, bounds);
        if (!match.empty())
        {
            SGH_TRAVERSAL_FAIL(std::format("{}: a bake does not match its own scene: {}", scene.name, match));
        }
        EXPECT_TRUE(sgh::checkSceneMatch(baked.file, bounds) == match);
        std::vector<sgh::WorldBounds> extra = bounds;
        extra.push_back(sgh::WorldBounds{});
        EXPECT_EQ(sgh::checkSceneMatch(baked.file, extra), std::format("instance count {} != scene object count {}", baked.file.instanceCount, extra.size()));
        if (!bounds.empty())
        {
            std::vector<sgh::WorldBounds> fewer = bounds;
            fewer.pop_back();
            EXPECT_EQ(sgh::checkSceneMatch(baked.file, fewer), std::format("instance count {} != scene object count {}", baked.file.instanceCount, fewer.size()));
            EXPECT_EQ(sgh::checkSceneMatch(baked.file, {}), std::format("instance count {} != scene object count 0", baked.file.instanceCount));
        }
    }
    EXPECT_EQ(recorder.count(), 0);
}

TEST(sghTraversal_roundtrip_property_scene_match_with_off_grid_bounds_shrink_and_grow)
{
    const auto property = [] {
        const int n = *rc::gen::inRange(1, 121);
        std::vector<sgh::InstanceIn> scene(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i)
        {
            sgh::InstanceIn& in = scene[static_cast<size_t>(i)];
            in.key = static_cast<uint64_t>(i);
            for (int a = 0; a < 3; ++a)
            {
                in.worldMin[a] = static_cast<double>(*rc::gen::inRange(-7000, 7001)) / 7.0;
                in.worldMax[a] = in.worldMin[a] + static_cast<double>(*rc::gen::inRange(0, 3001)) / 3.0;
            }
        }
        const traversalAssertRecorder recorder;
        const sgh::BuildResult built = sgh::build(scene, 0, exactParams(1, false));
        RC_ASSERT(built.ok);
        const sgh::ReadResult rd = sgh::readFile(built.bytes);
        RC_ASSERT(rd.ok);
        const sgh::File& f = rd.file;
        const std::vector<sgh::WorldBounds> bounds = worldBoundsOf(scene);
        RC_ASSERT(sgh::checkSceneMatch(f, bounds).empty());

        std::vector<sgh::WorldBounds> shrunk = bounds;
        for (sgh::WorldBounds& wb : shrunk)
        {
            const int a = *rc::gen::inRange(0, 3);
            const double quarter = 0.25 * (wb.mx[a] - wb.mn[a]);
            wb.mn[a] += quarter;
            wb.mx[a] -= quarter;
        }
        RC_ASSERT(sgh::checkSceneMatch(f, shrunk).empty());

        const uint32_t object = static_cast<uint32_t>(*rc::gen::inRange(0, n));
        const uint32_t slot = slotOfKey(f, object);
        RC_ASSERT(slot < f.instanceCount);
        const sgh::FloatBox& baked = f.instanceBoxes[slot];
        const int axis = *rc::gen::inRange(0, 3);
        const bool maxFace = *rc::gen::arbitrary<bool>();
        std::vector<sgh::WorldBounds> touching = bounds;
        std::vector<sgh::WorldBounds> grown = bounds;
        if (maxFace)
        {
            touching[object].mx[axis] = static_cast<double>(baked.mx[axis]);
            grown[object].mx[axis] = std::nextafter(static_cast<double>(baked.mx[axis]), std::numeric_limits<double>::infinity());
        }
        else
        {
            touching[object].mn[axis] = static_cast<double>(baked.mn[axis]);
            grown[object].mn[axis] = std::nextafter(static_cast<double>(baked.mn[axis]), -std::numeric_limits<double>::infinity());
        }
        RC_ASSERT(sgh::checkSceneMatch(f, touching).empty());
        RC_ASSERT(!sgh::checkSceneMatch(f, grown).empty());
        RC_ASSERT(recorder.count() == 0);
    };
    EXPECT_PROPERTY("bake -> readFile -> checkSceneMatch is empty for off-grid doubles; shrinking a box still matches; growing one face past its baked float face mismatches", property);
}

TEST(sghTraversal_metamorphic_moving_one_scene_box_out_of_its_baked_box_mismatches)
{
    const std::vector<sgh::InstanceIn> scene = indexKeyed(pairedGridScene());
    const bakedFile baked = bakeAndRead(scene);
    if (!baked.ok)
    {
        SGH_TRAVERSAL_FAIL("move base: " + baked.failure);
        return;
    }
    const std::vector<sgh::WorldBounds> bounds = worldBoundsOf(scene);
    const traversalAssertRecorder recorder;
    for (size_t object = 0; object < bounds.size(); ++object)
    {
        for (int axis = 0; axis < 3; ++axis)
        {
            for (const double direction : { 1.0, -1.0 })
            {
                std::vector<sgh::WorldBounds> moved = bounds;
                const double shift = direction * (bounds[object].mx[axis] - bounds[object].mn[axis] + 1.0);
                moved[object].mn[axis] += shift;
                moved[object].mx[axis] += shift;
                if (sgh::checkSceneMatch(baked.file, moved).empty())
                {
                    SGH_TRAVERSAL_FAIL(std::format("object {} moved by {} on axis {} still matches", object, shift, axis));
                }
            }
        }
    }
    EXPECT_EQ(recorder.count(), 0);
}

TEST(sghTraversal_fuzz_scene_match_rejects_degenerate_inputs)
{
    const std::vector<sgh::InstanceIn> scene = indexKeyed(pairedGridScene());
    const bakedFile baked = bakeAndRead(scene);
    const bakedFile empty = bakeAndRead({});
    if (!baked.ok || !empty.ok)
    {
        SGH_TRAVERSAL_FAIL("degenerate base: " + baked.failure + empty.failure);
        return;
    }
    const std::vector<sgh::WorldBounds> bounds = worldBoundsOf(scene);
    const uint32_t N = baked.file.instanceCount;
    const double badValues[] = { std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity() };
    const traversalAssertRecorder recorder;
    for (const size_t object : { size_t{ 0 }, bounds.size() / 2, bounds.size() - 1 })
    {
        for (int axis = 0; axis < 3; ++axis)
        {
            for (const double bad : badValues)
            {
                for (const bool maxFace : { false, true })
                {
                    std::vector<sgh::WorldBounds> m = bounds;
                    (maxFace ? m[object].mx[axis] : m[object].mn[axis]) = bad;
                    if (sgh::checkSceneMatch(baked.file, m).empty())
                    {
                        SGH_TRAVERSAL_FAIL(std::format("object {} axis {} {} = {} accepted", object, axis, maxFace ? "mx" : "mn", bad));
                    }
                }
            }
            std::vector<sgh::WorldBounds> inverted = bounds;
            inverted[object].mn[axis] = bounds[object].mx[axis];
            inverted[object].mx[axis] = bounds[object].mn[axis];
            if (bounds[object].mn[axis] < bounds[object].mx[axis] && sgh::checkSceneMatch(baked.file, inverted).empty())
            {
                SGH_TRAVERSAL_FAIL(std::format("object {} axis {} inverted bounds accepted", object, axis));
            }
        }
    }
    EXPECT_EQ(sgh::checkSceneMatch(empty.file, bounds), std::format("instance count 0 != scene object count {}", bounds.size()));
    EXPECT_TRUE(sgh::checkSceneMatch(empty.file, {}).empty());
    EXPECT_EQ(sgh::checkSceneMatch(baked.file, {}), std::format("instance count {} != scene object count 0", N));
    for (const uint64_t badKey : { uint64_t{ N }, uint64_t{ N } + 1, std::numeric_limits<uint64_t>::max() })
    {
        for (const uint32_t slot : { 0u, N - 1 })
        {
            sgh::File m = baked.file;
            m.slotKey[slot] = badKey;
            if (sgh::checkSceneMatch(m, bounds).empty())
            {
                SGH_TRAVERSAL_FAIL(std::format("slot {} key {} out of range accepted", slot, badKey));
            }
        }
    }
    {
        sgh::File m = baked.file;
        m.slotKey.pop_back();
        EXPECT_FALSE(sgh::checkSceneMatch(m, bounds).empty());
    }
    {
        sgh::File m = baked.file;
        m.instanceBoxes.pop_back();
        EXPECT_FALSE(sgh::checkSceneMatch(m, bounds).empty());
    }
    {
        sgh::File m = baked.file;
        m.slotKey.clear();
        m.instanceBoxes.clear();
        EXPECT_FALSE(sgh::checkSceneMatch(m, bounds).empty());
    }
    {
        sgh::File m;
        m.instanceCount = 3;
        EXPECT_FALSE(sgh::checkSceneMatch(m, std::vector<sgh::WorldBounds>(3)).empty());
    }
    EXPECT_EQ(recorder.count(), 0);
}

TEST(sghTraversal_invariant_duplicate_slot_key_is_rejected_even_when_every_box_fits)
{
    const std::vector<sgh::InstanceIn> scene = indexKeyed(stackField(2, 20, 100, 10));
    const bakedFile baked = bakeAndRead(scene);
    if (!baked.ok)
    {
        SGH_TRAVERSAL_FAIL("duplicate key base: " + baked.failure);
        return;
    }
    const sgh::File& f = baked.file;
    const std::vector<sgh::WorldBounds> bounds = worldBoundsOf(scene);
    EXPECT_TRUE(sgh::checkSceneMatch(f, bounds).empty());
    const traversalAssertRecorder recorder;
    uint32_t twinPairs = 0;
    for (uint32_t s = 1; s < f.instanceCount; ++s)
    {
        if (!sameBoxBits(f.instanceBoxes[s], f.instanceBoxes[0]))
        {
            continue;
        }
        twinPairs += 1;
        sgh::File duplicated = f;
        duplicated.slotKey[s] = f.slotKey[0];
        if (sgh::checkSceneMatch(duplicated, bounds).empty())
        {
            SGH_TRAVERSAL_FAIL(std::format("slot {} duplicates the key {} of slot 0 (identical boxes) and was accepted", s, f.slotKey[0]));
        }
        sgh::File swapped = f;
        std::swap(swapped.slotKey[0], swapped.slotKey[s]);
        const std::string swapMatch = sgh::checkSceneMatch(swapped, bounds);
        if (!swapMatch.empty())
        {
            SGH_TRAVERSAL_FAIL(std::format("swapping the keys of slots 0 and {} (identical boxes, still a bijection) was rejected: {}", s, swapMatch));
        }
    }
    EXPECT_TRUE(twinPairs >= 19u);
    {
        sgh::File allSame = f;
        for (uint64_t& key : allSame.slotKey)
        {
            key = f.slotKey[0];
        }
        EXPECT_FALSE(sgh::checkSceneMatch(allSame, bounds).empty());
    }
    EXPECT_EQ(recorder.count(), 0);
}

TEST(sghTraversal_invariant_read_then_scene_match_never_adopts_a_duplicate_slot_key_file)
{
    const std::vector<sgh::InstanceIn> scene = indexKeyed(stackField(2, 20, 100, 10));
    const bakedFile baked = bakeAndRead(scene);
    if (!baked.ok)
    {
        SGH_TRAVERSAL_FAIL("byte duplicate base: " + baked.failure);
        return;
    }
    const std::vector<sgh::WorldBounds> bounds = worldBoundsOf(scene);
    const traversalAssertRecorder recorder;
    {
        std::vector<uint8_t> same = baked.bytes;
        patchSlotKey(same, 1, baked.file.slotKey[1]);
        EXPECT_TRUE(same == baked.bytes);
    }
    uint32_t checkedSlots = 0;
    for (uint32_t s = 1; s < baked.file.instanceCount; ++s)
    {
        if (!sameBoxBits(baked.file.instanceBoxes[s], baked.file.instanceBoxes[0]))
        {
            continue;
        }
        checkedSlots += 1;
        std::vector<uint8_t> patched = baked.bytes;
        patchSlotKey(patched, s, baked.file.slotKey[0]);
        const sgh::ReadResult rd = sgh::readFile(patched);
        const bool adopted = rd.ok && sgh::checkSceneMatch(rd.file, bounds).empty();
        if (adopted)
        {
            SGH_TRAVERSAL_FAIL(std::format("bytes with slot {} duplicating slot 0's key pass readFile and checkSceneMatch", s));
        }
    }
    EXPECT_TRUE(checkedSlots >= 19u);
    EXPECT_EQ(recorder.count(), 0);
}

TEST(sghTraversal_roundtrip_group_boxes_section_is_bitwise_member_union_and_matches_leaf_lanes)
{
    std::vector<namedScene> scenes = traversalScenes();
    scenes.push_back({ "single-chunk", indexKeyed({ makeCube(1, 0, 0, 0, 10), makeCube(2, 2, 2, 2, 10) }) });
    const traversalAssertRecorder recorder;
    uint32_t groupRoots = 0;
    for (const namedScene& scene : scenes)
    {
        const bakedFile baked = bakeAndRead(scene.instances);
        if (!baked.ok)
        {
            SGH_TRAVERSAL_FAIL(std::format("{}: {}", scene.name, baked.failure));
            continue;
        }
        const sgh::File& f = baked.file;
        EXPECT_EQ(f.version, 7u);
        if (f.groupBoxes.size() != f.groupCount)
        {
            SGH_TRAVERSAL_FAIL(std::format("{}: {} group boxes for {} groups", scene.name, f.groupBoxes.size(), f.groupCount));
            continue;
        }
        const sgh::SectionEntry entry = sectionEntryOf(baked.bytes, sgh::SectionId::GroupBoxes);
        EXPECT_EQ(entry.size, uint64_t{ f.groupCount } * sizeof(sgh::FloatBox));
        EXPECT_EQ(entry.offset + entry.size, uint64_t{ baked.bytes.size() });
        EXPECT_EQ(entry.alignment, 16u);
        if (f.groupCount > 0)
        {
            EXPECT_TRUE(std::memcmp(baked.bytes.data() + static_cast<size_t>(entry.offset), f.groupBoxes.data(), static_cast<size_t>(entry.size)) == 0);
        }
        for (uint32_t g = 0; g < f.groupCount; ++g)
        {
            const uint32_t begin = f.groupSlotBegin[g];
            const uint32_t end = f.groupSlotBegin[g + 1];
            if (begin >= end)
            {
                SGH_TRAVERSAL_FAIL(std::format("{}: group {} is empty", scene.name, g));
                continue;
            }
            sgh::FloatBox members = f.instanceBoxes[begin];
            for (uint32_t s = begin + 1; s < end; ++s)
            {
                for (int a = 0; a < 3; ++a)
                {
                    members.mn[a] = (std::min)(members.mn[a], f.instanceBoxes[s].mn[a]);
                    members.mx[a] = (std::max)(members.mx[a], f.instanceBoxes[s].mx[a]);
                }
            }
            if (!sameBoxBits(f.groupBoxes[g], members))
            {
                SGH_TRAVERSAL_FAIL(std::format("{}: group box {} is not bitwise the union of its {} members", scene.name, g, end - begin));
            }
            if (!boxInside(f.rootBox, f.groupBoxes[g]))
            {
                SGH_TRAVERSAL_FAIL(std::format("{}: group box {} leaves the root box", scene.name, g));
            }
        }
        for (uint32_t n = 0; n < f.nodeCount; ++n)
        {
            for (uint32_t k = 0; k < sgh::NODE_WIDTH; ++k)
            {
                const uint32_t ref = f.nodes[n].childRef[k];
                if (ref == sgh::CHILD_EMPTY || (ref & sgh::CHILD_LEAF_BIT) == 0)
                {
                    continue;
                }
                const uint32_t g = ref & ~sgh::CHILD_LEAF_BIT;
                if (g >= f.groupCount || !sameBoxBits(laneBoxOf(f.nodes[n], k), f.groupBoxes[g]))
                {
                    SGH_TRAVERSAL_FAIL(std::format("{}: node {} lane {} box differs from group box {}", scene.name, n, k, g));
                }
            }
        }
        if (f.nodeCount == 0 && f.instanceCount > 0 && (f.rootRef & sgh::CHILD_LEAF_BIT) != 0)
        {
            groupRoots += 1;
            EXPECT_TRUE(sameBoxBits(f.rootBox, f.groupBoxes[f.rootRef & ~sgh::CHILD_LEAF_BIT]));
        }
    }
    EXPECT_TRUE(groupRoots >= 1u);
    EXPECT_EQ(recorder.count(), 0);
}
