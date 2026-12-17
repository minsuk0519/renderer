#include "property_harness.hpp"

#include <baker_cli.hpp>
#include <sgh_bake.hpp>
#include <render/buffer.hpp>
#include <render/mesh.hpp>
#include <render/shader_defines.hpp>
#include <render/transform.hpp>
#include <system/config.hpp>
#include <world/scene_bounds.hpp>
#include <world/sgh_format.hpp>
#include <world/sgh_runtime.hpp>
#include <world/world_load.hpp>

#include <DirectXMath.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#define BAKER_FAIL(message) ::test::recordFailure(__FILE__, __LINE__, (message))

namespace
{
    std::atomic<int> g_bakerAssertCount{ 0 };
    std::mutex g_bakerAssertMutex;
    std::string g_bakerFirstAssert;
    int g_bakerRecorderDepth = 0;

    void bakerAssertHandler(const char* expr, const char* file, int line)
    {
        if (g_bakerAssertCount.fetch_add(1) == 0)
        {
            const std::lock_guard<std::mutex> lock(g_bakerAssertMutex);
            g_bakerFirstAssert = std::string(expr) + " (" + file + ":" + std::to_string(line) + ")";
        }
    }

    class bakerAssertRecorder
    {
    public:
        bakerAssertRecorder()
        {
            if (g_bakerRecorderDepth == 0)
            {
                g_bakerAssertCount.store(0);
                {
                    const std::lock_guard<std::mutex> lock(g_bakerAssertMutex);
                    g_bakerFirstAssert.clear();
                }
                sgh::setAssertHandler(&bakerAssertHandler);
            }
            ++g_bakerRecorderDepth;
            baseline = g_bakerAssertCount.load();
        }

        ~bakerAssertRecorder()
        {
            --g_bakerRecorderDepth;
            if (g_bakerRecorderDepth == 0)
            {
                sgh::setAssertHandler(nullptr);
            }
        }

        bakerAssertRecorder(const bakerAssertRecorder&) = delete;
        bakerAssertRecorder& operator=(const bakerAssertRecorder&) = delete;

        int count() const
        {
            return g_bakerAssertCount.load() - baseline;
        }

        std::string first() const
        {
            const std::lock_guard<std::mutex> lock(g_bakerAssertMutex);
            return g_bakerFirstAssert;
        }

    private:
        int baseline = 0;
    };

    std::atomic<uint64_t> g_tempSerial{ 0 };

    class bakerTempDir
    {
    public:
        explicit bakerTempDir(const std::string& tag)
        {
            std::error_code ec;
            const uint64_t stamp = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
            root = std::filesystem::temp_directory_path(ec) / std::format("renderer_baker_test_{}_{}_{}", tag, stamp, g_tempSerial.fetch_add(1));
            std::filesystem::remove_all(root, ec);
            ready = std::filesystem::create_directories(root, ec) && !ec;
        }

        ~bakerTempDir()
        {
            std::error_code ec;
            std::filesystem::remove_all(root, ec);
        }

        bakerTempDir(const bakerTempDir&) = delete;
        bakerTempDir& operator=(const bakerTempDir&) = delete;

        std::filesystem::path root;
        bool ready = false;
    };

    const std::filesystem::path REAL_DATA_ROOT = "data";
    const std::filesystem::path REAL_LEVEL = "data/level.json";

    bool readBytes(const std::filesystem::path& path, std::vector<uint8_t>& out)
    {
        out.clear();
        std::ifstream in(path, std::ios::binary);
        if (!in.is_open())
        {
            return false;
        }
        out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        return true;
    }

    bool readText(const std::filesystem::path& path, std::string& out)
    {
        out.clear();
        std::ifstream in(path, std::ios::binary);
        if (!in.is_open())
        {
            return false;
        }
        out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        return true;
    }

    bool writeText(const std::filesystem::path& path, const std::string& text)
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out.is_open())
        {
            return false;
        }
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.close();
        return !out.fail();
    }

    bool copyModelInfos(const std::filesystem::path& root)
    {
        std::error_code ec;
        std::filesystem::create_directories(root / "asset" / "model", ec);
        for (const char* name : { "sphere.info", "bunny.info" })
        {
            std::filesystem::copy_file(REAL_DATA_ROOT / "asset" / "model" / name, root / "asset" / "model" / name, std::filesystem::copy_options::overwrite_existing, ec);
            if (ec)
            {
                return false;
            }
        }
        return true;
    }

    bool copyRealLevel(const std::filesystem::path& root)
    {
        std::error_code ec;
        std::filesystem::copy_file(REAL_LEVEL, root / "level.json", std::filesystem::copy_options::overwrite_existing, ec);
        return !ec && copyModelInfos(root);
    }

    bool sameOptions(const baker::Options& x, const baker::Options& y)
    {
        return x.input == y.input && x.output == y.output && x.threadCount == y.threadCount && x.foldMethod == y.foldMethod;
    }

    bool isDefaultOptions(const baker::Options& o)
    {
        return sameOptions(o, baker::Options{});
    }

    baker::Options dirtyOptions()
    {
        baker::Options o;
        o.input = "dirty_in.json";
        o.output = "dirty_out.sgh";
        o.threadCount = 77;
        o.foldMethod = sgh::FoldMethod::CostDp;
        return o;
    }

    std::string lowerExtensionOf(const std::filesystem::path& path)
    {
        std::string extension = path.extension().string();
        for (char& c : extension)
        {
            if (c >= 'A' && c <= 'Z')
            {
                c = static_cast<char>(c - 'A' + 'a');
            }
        }
        return extension;
    }

    mapEntityJson makeEntity(const std::string& name, uint mesh, uint pso, float x, float y, float z)
    {
        mapEntityJson entity;
        entity.name = name;
        entity.mesh = mesh;
        entity.pso = pso;
        entity.transform.position = { x, y, z };
        return entity;
    }

    DirectX::XMFLOAT4X4 matrixOf(const mapTransformJson& source)
    {
        transform t;
        worldload::applyEntityTransform(source, t);
        DirectX::XMFLOAT4X4 m{};
        DirectX::XMStoreFloat4x4(&m, t.getMat());
        return m;
    }

    bool sameBounds(const sgh::WorldBounds& x, const sgh::WorldBounds& y)
    {
        return std::memcmp(&x, &y, sizeof(sgh::WorldBounds)) == 0;
    }

    bool boundsContain(const sgh::WorldBounds& outer, const sgh::WorldBounds& inner)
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

    std::vector<sgh::WorldBounds> gridBounds(uint32_t count)
    {
        std::vector<sgh::WorldBounds> scene(count);
        for (uint32_t i = 0; i < count; ++i)
        {
            for (int a = 0; a < 3; ++a)
            {
                scene[i].mn[a] = static_cast<double>((i >> (2 * a)) & 3u) * 10.0 + 0.125 * a;
                scene[i].mx[a] = scene[i].mn[a] + 1.5 + 0.25 * a;
            }
        }
        return scene;
    }

    std::vector<uint8_t> bakeBounds(const std::vector<sgh::WorldBounds>& scene)
    {
        sgh::BuildParams params;
        params.threadCount = 1;
        const sgh::BuildResult built = sgh::build(baker::instancesFromBounds(scene), 0, params);
        if (!built.ok)
        {
            return {};
        }
        return built.bytes;
    }

    bool isResetFile(const sgh::File& f)
    {
        return f.instanceCount == 0 && f.groupCount == 0 && f.nodeCount == 0 && f.version == 0
            && f.nodes.empty() && f.instanceBoxes.empty() && f.slotKey.empty() && f.groupSlotBegin.empty() && f.groupBoxes.empty();
    }

    std::string withFirstHalfExtent(const std::string& text, const std::string& replacement)
    {
        if (!text.starts_with("("))
        {
            return {};
        }
        const size_t numberStart = 1;
        const size_t numberEnd = text.find(',', numberStart);
        if (numberEnd == std::string::npos)
        {
            return {};
        }
        std::string out = text;
        out.replace(numberStart, numberEnd - numberStart, replacement);
        return out;
    }

    int exitCode(baker::ExitCode code)
    {
        return static_cast<int>(code);
    }

    int runBaker(const std::vector<std::string>& args)
    {
        std::istringstream emptyIn;
        std::ostringstream out;
        std::ostringstream err;
        return baker::run(args, emptyIn, out, err);
    }
}

TEST(baker_fuzz_entity_reject_reason_at_and_past_the_mesh_and_pso_ends)
{
    for (uint mesh = 0; mesh < msh::MESH_END; ++mesh)
    {
        for (const uint pso : { 0u, static_cast<uint>(render::PSO_END) - 1 })
        {
            EXPECT_TRUE(worldload::entityRejectReason(makeEntity("ok", mesh, pso, 0.0f, 0.0f, 0.0f)).empty());
        }
    }
    const uint badMeshes[] = { static_cast<uint>(msh::MESH_END), static_cast<uint>(msh::MESH_END) + 1, (std::numeric_limits<uint>::max)() };
    const uint badPsos[] = { static_cast<uint>(render::PSO_END), static_cast<uint>(render::PSO_END) + 1, (std::numeric_limits<uint>::max)() };
    for (const uint mesh : badMeshes)
    {
        EXPECT_EQ(worldload::entityRejectReason(makeEntity("Rock", mesh, 0, 0.0f, 0.0f, 0.0f)), std::format("Entity 'Rock': mesh index {} out of range", mesh));
        EXPECT_EQ(worldload::entityRejectReason(makeEntity("Rock", mesh, badPsos[0], 0.0f, 0.0f, 0.0f)), std::format("Entity 'Rock': mesh index {} out of range", mesh));
    }
    for (const uint pso : badPsos)
    {
        EXPECT_EQ(worldload::entityRejectReason(makeEntity("Tree", 0, pso, 0.0f, 0.0f, 0.0f)), std::format("Entity 'Tree': PSO index {} out of range", pso));
    }
    EXPECT_EQ(worldload::entityRejectReason(makeEntity("", static_cast<uint>(msh::MESH_END), 0, 0.0f, 0.0f, 0.0f)), std::format("Entity '': mesh index {} out of range", static_cast<uint>(msh::MESH_END)));
}

TEST(baker_invariant_property_loadable_entity_indices)
{
    const auto property = [] {
        const int count = *rc::gen::inRange(0, 321);
        worldMapJson map;
        for (int i = 0; i < count; ++i)
        {
            const bool badMesh = *rc::gen::inRange(0, 6) == 0;
            const bool badPso = *rc::gen::inRange(0, 6) == 0;
            const uint mesh = badMesh ? static_cast<uint>(msh::MESH_END) + static_cast<uint>(*rc::gen::inRange(0, 4)) : static_cast<uint>(*rc::gen::inRange(0, static_cast<int>(msh::MESH_END)));
            const uint pso = badPso ? static_cast<uint>(render::PSO_END) + static_cast<uint>(*rc::gen::inRange(0, 4)) : static_cast<uint>(*rc::gen::inRange(0, static_cast<int>(render::PSO_END)));
            map.entities.push_back(makeEntity(std::to_string(i), mesh, pso, 0.0f, 0.0f, 0.0f));
        }
        const std::vector<size_t> indices = worldload::loadableEntityIndices(map);
        const size_t limit = (std::min)(map.entities.size(), static_cast<size_t>(MAX_OBJECTS));
        RC_ASSERT(indices.size() <= limit);
        for (size_t k = 0; k < indices.size(); ++k)
        {
            RC_ASSERT(indices[k] < limit);
            if (k > 0)
            {
                RC_ASSERT(indices[k - 1] < indices[k]);
            }
            RC_ASSERT(worldload::entityRejectReason(map.entities[indices[k]]).empty());
        }
        size_t listed = 0;
        for (size_t i = 0; i < limit; ++i)
        {
            const bool inList = listed < indices.size() && indices[listed] == i;
            if (inList)
            {
                listed += 1;
            }
            else
            {
                RC_ASSERT(!worldload::entityRejectReason(map.entities[i]).empty());
            }
        }
        RC_ASSERT(listed == indices.size());
        RC_ASSERT(worldload::loadableEntityIndices(map) == indices);
    };
    EXPECT_PROPERTY("loadableEntityIndices is strictly increasing, below min(size, MAX_OBJECTS), lists exactly the entities with an empty reject reason, and is repeatable", property);
}

TEST(baker_fuzz_loadable_entity_indices_empty_capped_and_all_rejected)
{
    worldMapJson empty;
    EXPECT_TRUE(worldload::loadableEntityIndices(empty).empty());

    worldMapJson many;
    for (int i = 0; i < 300; ++i)
    {
        many.entities.push_back(makeEntity("e", 0, 0, static_cast<float>(i), 0.0f, 0.0f));
    }
    const std::vector<size_t> capped = worldload::loadableEntityIndices(many);
    EXPECT_EQ(capped.size(), static_cast<size_t>(MAX_OBJECTS));
    for (size_t k = 0; k < capped.size(); ++k)
    {
        EXPECT_EQ(capped[k], k);
    }

    worldMapJson rejected;
    for (int i = 0; i < 40; ++i)
    {
        rejected.entities.push_back(makeEntity("bad", static_cast<uint>(msh::MESH_END), 0, 0.0f, 0.0f, 0.0f));
    }
    EXPECT_TRUE(worldload::loadableEntityIndices(rejected).empty());

    worldMapJson tailBeyondCap = many;
    tailBeyondCap.entities[0].mesh = static_cast<uint>(msh::MESH_END);
    const std::vector<size_t> shifted = worldload::loadableEntityIndices(tailBeyondCap);
    EXPECT_EQ(shifted.size(), static_cast<size_t>(MAX_OBJECTS) - 1);
    EXPECT_TRUE(!shifted.empty() && shifted.front() == 1u && shifted.back() == static_cast<size_t>(MAX_OBJECTS) - 1);
}

TEST(baker_idempotence_apply_entity_transform_twice_gives_identical_matrix)
{
    const mapTransformJson samples[] = {
        mapTransformJson{},
        mapTransformJson{ { 1.0f, -2.5f, 3.25f }, { 0.3f, -1.2f, 2.0f }, { 0.2f, 4.0f, 1.5f } },
        mapTransformJson{ { -100.0f, 0.0f, 55.0f }, { 3.14159f, 0.0f, -0.7f }, { 2.0f, 2.0f, 2.0f } },
    };
    for (const mapTransformJson& sample : samples)
    {
        transform t;
        worldload::applyEntityTransform(sample, t);
        DirectX::XMFLOAT4X4 once{};
        DirectX::XMStoreFloat4x4(&once, t.getMat());
        worldload::applyEntityTransform(sample, t);
        DirectX::XMFLOAT4X4 twice{};
        DirectX::XMStoreFloat4x4(&twice, t.getMat());
        EXPECT_TRUE(std::memcmp(&once, &twice, sizeof(once)) == 0);

        const DirectX::XMFLOAT4X4 fresh = matrixOf(sample);
        EXPECT_TRUE(std::memcmp(&once, &fresh, sizeof(once)) == 0);
        EXPECT_TRUE(once.m[3][0] == sample.position[0] && once.m[3][1] == sample.position[1] && once.m[3][2] == sample.position[2]);
    }
}

TEST(baker_invariant_property_world_bounds_ordered_centered_and_monotone)
{
    const auto property = [] {
        DirectX::XMFLOAT4X4 m{};
        for (int r = 0; r < 3; ++r)
        {
            for (int c = 0; c < 3; ++c)
            {
                m.m[r][c] = static_cast<float>(*rc::gen::inRange(-400, 401)) / 100.0f;
            }
        }
        for (int c = 0; c < 3; ++c)
        {
            m.m[3][c] = static_cast<float>(*rc::gen::inRange(-10000, 10001)) / 8.0f;
        }
        m.m[3][3] = 1.0f;
        scenebounds::HalfExtent half{};
        for (float& h : half)
        {
            h = static_cast<float>(*rc::gen::inRange(0, 2001)) / 16.0f;
        }
        const sgh::WorldBounds b = scenebounds::worldBoundsOf(m, half);
        for (int c = 0; c < 3; ++c)
        {
            RC_ASSERT(b.mn[c] <= b.mx[c]);
            const double center = 0.5 * (b.mn[c] + b.mx[c]);
            RC_ASSERT(std::abs(center - static_cast<double>(m.m[3][c])) <= 1.0e-9 * (1.0 + std::abs(b.mx[c] - b.mn[c]) + std::abs(static_cast<double>(m.m[3][c]))));
        }
        RC_ASSERT(sameBounds(b, scenebounds::worldBoundsOf(m, half)));

        scenebounds::HalfExtent bigger = half;
        bigger[static_cast<size_t>(*rc::gen::inRange(0, 3))] += static_cast<float>(*rc::gen::inRange(1, 100)) / 4.0f;
        RC_ASSERT(boundsContain(scenebounds::worldBoundsOf(m, bigger), b));

        DirectX::XMFLOAT4X4 scaled = m;
        const float k = static_cast<float>(*rc::gen::inRange(1, 9));
        for (int r = 0; r < 3; ++r)
        {
            for (int c = 0; c < 3; ++c)
            {
                scaled.m[r][c] = m.m[r][c] * k;
            }
        }
        RC_ASSERT(boundsContain(scenebounds::worldBoundsOf(scaled, half), b));

        DirectX::XMFLOAT4X4 moved = m;
        double offset[3] = {};
        for (int c = 0; c < 3; ++c)
        {
            offset[c] = static_cast<double>(*rc::gen::inRange(-512, 513));
            moved.m[3][c] = m.m[3][c] + static_cast<float>(offset[c]);
        }
        const sgh::WorldBounds shifted = scenebounds::worldBoundsOf(moved, half);
        for (int c = 0; c < 3; ++c)
        {
            const double tolerance = 1.0e-9 * (1.0 + std::abs(b.mn[c]) + std::abs(b.mx[c]) + std::abs(offset[c]));
            RC_ASSERT(std::abs(shifted.mn[c] - (b.mn[c] + offset[c])) <= tolerance);
            RC_ASSERT(std::abs(shifted.mx[c] - (b.mx[c] + offset[c])) <= tolerance);
        }
    };
    EXPECT_PROPERTY("worldBoundsOf is ordered and centered on the translation; a larger half extent or scale contains the old box; translating shifts it by the offset", property);
}

TEST(baker_fuzz_world_bounds_non_finite_input_does_not_crash)
{
    const float bad[] = { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity() };
    for (const float value : bad)
    {
        for (int r = 0; r < 4; ++r)
        {
            for (int c = 0; c < 3; ++c)
            {
                DirectX::XMFLOAT4X4 m{};
                m.m[0][0] = 1.0f;
                m.m[1][1] = 1.0f;
                m.m[2][2] = 1.0f;
                m.m[3][3] = 1.0f;
                m.m[r][c] = value;
                const scenebounds::HalfExtent half = { 1.0f, 2.0f, 3.0f };
                const sgh::WorldBounds b = scenebounds::worldBoundsOf(m, half);
                EXPECT_FALSE(std::isfinite(b.mn[c]) && std::isfinite(b.mx[c]));
            }
        }
        DirectX::XMFLOAT4X4 identity{};
        identity.m[0][0] = 1.0f;
        identity.m[1][1] = 1.0f;
        identity.m[2][2] = 1.0f;
        identity.m[3][3] = 1.0f;
        const scenebounds::HalfExtent badHalf = { value, 1.0f, 1.0f };
        const sgh::WorldBounds b = scenebounds::worldBoundsOf(identity, badHalf);
        EXPECT_FALSE(std::isfinite(b.mn[0]) && std::isfinite(b.mx[0]));
    }
}

TEST(baker_invariant_half_extent_table_from_real_data_matches_constants_and_info_files)
{
    scenebounds::HalfExtentTable table{};
    std::string error = "stale";
    if (!scenebounds::loadHalfExtentTable(REAL_DATA_ROOT, table, error))
    {
        BAKER_FAIL("loadHalfExtentTable(data) failed (run Tests.exe from Game): " + error);
        return;
    }
    EXPECT_TRUE(error.empty());
    EXPECT_TRUE(table[msh::MESH_CUBE] == msh::CUBE_HALF_EXTENT);
    EXPECT_TRUE(table[msh::MESH_TERRAIN] == msh::TERRAIN_HALF_EXTENT);
    for (const msh::MESH_INDEX mesh : { msh::MESH_SPHERE, msh::MESH_BUNNY })
    {
        std::filesystem::path infoPath = REAL_DATA_ROOT / msh::MODEL_OBJ_PATH[mesh];
        infoPath.replace_extension(".info");
        std::string text;
        buf::meshInfoRecord record;
        if (!readText(infoPath, text) || !buf::parseMeshInfoText(text, record))
        {
            BAKER_FAIL("cannot parse " + infoPath.string());
            continue;
        }
        for (size_t axis = 0; axis < msh::AXIS_MAX; ++axis)
        {
            EXPECT_TRUE(table[mesh][axis] == record.halfExtent[axis]);
            EXPECT_TRUE(table[mesh][axis] >= 0.0f);
        }
    }
    scenebounds::HalfExtentTable again{};
    std::string againError;
    EXPECT_TRUE(scenebounds::loadHalfExtentTable(REAL_DATA_ROOT, again, againError));
    EXPECT_TRUE(again == table);
}

TEST(baker_fuzz_half_extent_table_rejects_missing_or_bad_info_files)
{
    const auto expectFailure = [](const std::string& label, const std::filesystem::path& root)
    {
        scenebounds::HalfExtentTable table{};
        table[0][0] = 99.0f;
        std::string error;
        const bool ok = scenebounds::loadHalfExtentTable(root, table, error);
        if (ok)
        {
            BAKER_FAIL(label + ": loadHalfExtentTable accepted the data root");
        }
        if (error.empty())
        {
            BAKER_FAIL(label + ": failure without an error message");
        }
        if (!(table == scenebounds::HalfExtentTable{}))
        {
            BAKER_FAIL(label + ": the table was not reset to zeros on failure");
        }
    };

    bakerTempDir missingDir("halfext_missing");
    expectFailure("nonexistent root", missingDir.root / "does_not_exist");
    expectFailure("empty root", missingDir.root);

    std::string sphereText;
    if (!readText(REAL_DATA_ROOT / "asset" / "model" / "sphere.info", sphereText))
    {
        BAKER_FAIL("cannot read data/asset/model/sphere.info (run Tests.exe from Game)");
        return;
    }
    {
        bakerTempDir dir("halfext_no_bunny");
        std::error_code ec;
        std::filesystem::create_directories(dir.root / "asset" / "model", ec);
        EXPECT_TRUE(writeText(dir.root / "asset" / "model" / "sphere.info", sphereText));
        expectFailure("bunny.info missing", dir.root);
    }
    const std::string negative = withFirstHalfExtent(sphereText, "-251.000000");
    const std::string notANumber = withFirstHalfExtent(sphereText, "nan");
    const std::string infinite = withFirstHalfExtent(sphereText, "inf");
    {
        buf::meshInfoRecord record;
        EXPECT_TRUE(!negative.empty() && buf::parseMeshInfoText(negative, record) && record.halfExtent[0] < 0.0f);
    }
    const size_t dagPos = sphereText.find("\nCluster DAG version : ");
    if (dagPos == std::string::npos)
    {
        BAKER_FAIL("data/asset/model/sphere.info has no Cluster DAG section, the truncation cuts are meaningless");
        return;
    }
    const size_t middleLineStart = sphereText.rfind('\n', dagPos / 2) + 1;
    const size_t middleLineFirstComma = sphereText.find(',', middleLineStart);
    const std::string truncatedInsideBase = sphereText.substr(0, middleLineFirstComma + 1);
    {
        buf::meshInfoRecord record;
        EXPECT_FALSE(buf::parseMeshInfoText(truncatedInsideBase, record));
    }
    const std::pair<const char*, std::string> badSpheres[] = {
        { "garbage sphere.info", std::string("this is not a mesh info file") },
        { "empty sphere.info", std::string() },
        { "truncated sphere.info (inside the base mesh)", truncatedInsideBase },
        { "negative half extent", negative },
        { "NaN half extent", notANumber },
        { "infinite half extent", infinite },
    };
    for (const auto& [label, text] : badSpheres)
    {
        bakerTempDir dir("halfext_bad");
        if (!copyModelInfos(dir.root))
        {
            BAKER_FAIL("cannot copy the model info files (run Tests.exe from Game)");
            return;
        }
        EXPECT_TRUE(writeText(dir.root / "asset" / "model" / "sphere.info", text));
        expectFailure(label, dir.root);
    }

    scenebounds::HalfExtentTable realTable{};
    std::string realError;
    if (!scenebounds::loadHalfExtentTable(REAL_DATA_ROOT, realTable, realError))
    {
        BAKER_FAIL("loadHalfExtentTable(data) failed (run Tests.exe from Game): " + realError);
        return;
    }
    constexpr std::string_view dagLabel = "\nCluster DAG version : ";
    const size_t dagLabelEnd = dagPos + dagLabel.size();
    const size_t dagCuts[] = {
        dagPos,
        dagLabelEnd,
        sphereText.size() / 3,
        dagLabelEnd + (sphereText.size() - dagLabelEnd) / 2,
        sphereText.size() - 1,
    };
    for (const size_t cut : dagCuts)
    {
        const std::string label = std::format("truncated at byte {} of {} (DAG section starts at {}) still loads", cut, sphereText.size(), dagPos);
        EXPECT_TRUE(cut >= dagPos && cut < sphereText.size());
        const std::string truncatedInsideDag = sphereText.substr(0, cut);
        {
            buf::meshInfoRecord record;
            if (!buf::parseMeshInfoText(truncatedInsideDag, record))
            {
                BAKER_FAIL(label + ": parseMeshInfoText rejected a file whose base mesh is complete");
            }
        }
        bakerTempDir dir("halfext_dag_cut");
        if (!copyModelInfos(dir.root))
        {
            BAKER_FAIL("cannot copy the model info files (run Tests.exe from Game)");
            return;
        }
        EXPECT_TRUE(writeText(dir.root / "asset" / "model" / "sphere.info", truncatedInsideDag));
        scenebounds::HalfExtentTable table{};
        table[0][0] = 99.0f;
        std::string error = "stale";
        if (!scenebounds::loadHalfExtentTable(dir.root, table, error))
        {
            BAKER_FAIL(label + ": loadHalfExtentTable rejected it: " + error);
            continue;
        }
        if (!error.empty())
        {
            BAKER_FAIL(label + ": success left an error message: " + error);
        }
        if (!(table == realTable))
        {
            BAKER_FAIL(label + ": the table differs from the one loaded from the real data root");
        }
    }

    {
        bakerTempDir dir("halfext_copy");
        if (copyModelInfos(dir.root))
        {
            scenebounds::HalfExtentTable copied{};
            scenebounds::HalfExtentTable real{};
            std::string e1;
            std::string e2;
            EXPECT_TRUE(scenebounds::loadHalfExtentTable(dir.root, copied, e1));
            EXPECT_TRUE(scenebounds::loadHalfExtentTable(REAL_DATA_ROOT, real, e2));
            EXPECT_TRUE(copied == real);
        }
    }
}

TEST(baker_invariant_bounds_from_map_follows_loadable_entities_in_order)
{
    scenebounds::HalfExtentTable table{};
    std::string error;
    if (!scenebounds::loadHalfExtentTable(REAL_DATA_ROOT, table, error))
    {
        BAKER_FAIL("loadHalfExtentTable(data) failed (run Tests.exe from Game): " + error);
        return;
    }
    worldMapJson empty;
    EXPECT_TRUE(scenebounds::boundsFromMap(empty, table).empty());

    worldMapJson map;
    for (uint i = 0; i < 12; ++i)
    {
        const uint mesh = (i % 5 == 4) ? static_cast<uint>(msh::MESH_END) : i % static_cast<uint>(msh::MESH_END);
        const uint pso = (i == 7) ? static_cast<uint>(render::PSO_END) : 0u;
        mapEntityJson entity = makeEntity(std::format("e{}", i), mesh, pso, static_cast<float>(i) * 3.0f, -1.0f * static_cast<float>(i), 0.5f);
        entity.transform.rotation = { 0.1f * static_cast<float>(i), 0.2f, -0.3f };
        entity.transform.scale = { 1.0f + 0.25f * static_cast<float>(i), 0.5f, 2.0f };
        map.entities.push_back(entity);
    }
    const std::vector<size_t> indices = worldload::loadableEntityIndices(map);
    const std::vector<sgh::WorldBounds> scene = scenebounds::boundsFromMap(map, table);
    EXPECT_EQ(scene.size(), indices.size());
    EXPECT_TRUE(indices.size() < map.entities.size());
    for (size_t k = 0; k < scene.size() && k < indices.size(); ++k)
    {
        const mapEntityJson& entity = map.entities[indices[k]];
        const sgh::WorldBounds expected = scenebounds::worldBoundsOf(matrixOf(entity.transform), table[entity.mesh]);
        if (!sameBounds(scene[k], expected))
        {
            BAKER_FAIL(std::format("scene box {} is not worldBoundsOf entity {}", k, indices[k]));
        }
    }
    EXPECT_TRUE(scenebounds::boundsFromMap(map, table).size() == scene.size());
}

TEST(baker_roundtrip_accept_hierarchy_accepts_its_own_bake_and_resets_on_failure)
{
    const bakerAssertRecorder recorder;
    for (const uint32_t count : { 0u, 1u, 2u, 7u, 64u })
    {
        const std::vector<sgh::WorldBounds> scene = gridBounds(count);
        const std::vector<uint8_t> bytes = bakeBounds(scene);
        if (bytes.empty())
        {
            BAKER_FAIL(std::format("bake of {} grid boxes failed", count));
            continue;
        }
        sgh::File out;
        out.instanceCount = 123;
        const std::string accepted = scenebounds::acceptHierarchy(bytes, scene, out);
        if (!accepted.empty())
        {
            BAKER_FAIL(std::format("n={}: acceptHierarchy rejected its own bake: {}", count, accepted));
            continue;
        }
        EXPECT_EQ(out.instanceCount, count);
        EXPECT_EQ(out.version, sgh::FILE_VERSION);
    }

    const std::vector<sgh::WorldBounds> scene = gridBounds(40);
    const std::vector<uint8_t> bytes = bakeBounds(scene);
    if (bytes.empty())
    {
        BAKER_FAIL("bake of 40 grid boxes failed");
        return;
    }
    const auto expectRejectedAndReset = [&](const std::string& label, const std::vector<uint8_t>& candidate, const std::vector<sgh::WorldBounds>& candidateScene)
    {
        sgh::File out;
        if (!scenebounds::acceptHierarchy(bytes, scene, out).empty())
        {
            BAKER_FAIL(label + ": the control file was rejected");
            return;
        }
        const std::string rejection = scenebounds::acceptHierarchy(candidate, candidateScene, out);
        if (rejection.empty())
        {
            BAKER_FAIL(label + ": accepted");
        }
        if (!isResetFile(out))
        {
            BAKER_FAIL(label + ": the output file was not reset");
        }
    };
    expectRejectedAndReset("empty bytes", {}, scene);
    expectRejectedAndReset("truncated to the header", std::vector<uint8_t>(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(sgh::HEADER_SIZE)), scene);
    expectRejectedAndReset("last byte dropped", std::vector<uint8_t>(bytes.begin(), bytes.end() - 1), scene);
    for (const size_t at : { size_t{ 0 }, size_t{ 4 }, size_t{ 60 }, bytes.size() / 2, bytes.size() - 1 })
    {
        std::vector<uint8_t> flipped = bytes;
        flipped[at] ^= 0x10u;
        expectRejectedAndReset(std::format("byte {} flipped", at), flipped, scene);
    }
    for (const size_t object : { size_t{ 0 }, size_t{ 20 }, size_t{ 39 } })
    {
        std::vector<sgh::WorldBounds> grown = scene;
        grown[object].mx[1] += 1.0;
        expectRejectedAndReset(std::format("scene box {} grown", object), bytes, grown);
    }
    {
        std::vector<sgh::WorldBounds> fewer = scene;
        fewer.pop_back();
        expectRejectedAndReset("scene one object short", bytes, fewer);
    }
    EXPECT_EQ(recorder.count(), 0);
}

TEST(baker_roundtrip_property_instances_from_bounds_copy_exactly)
{
    const auto property = [] {
        const int count = *rc::gen::inRange(0, 64);
        std::vector<sgh::WorldBounds> scene(static_cast<size_t>(count));
        for (sgh::WorldBounds& wb : scene)
        {
            for (int a = 0; a < 3; ++a)
            {
                wb.mn[a] = static_cast<double>(*rc::gen::inRange(-100000, 100001)) / 7.0;
                wb.mx[a] = wb.mn[a] + static_cast<double>(*rc::gen::inRange(0, 10001)) / 3.0;
            }
        }
        const std::vector<sgh::InstanceIn> instances = baker::instancesFromBounds(scene);
        RC_ASSERT(instances.size() == scene.size());
        for (size_t i = 0; i < instances.size(); ++i)
        {
            RC_ASSERT(instances[i].key == static_cast<uint64_t>(i));
            RC_ASSERT(instances[i].cullFlags == sgh::InstanceIn{}.cullFlags);
            for (int a = 0; a < 3; ++a)
            {
                RC_ASSERT(instances[i].worldMin[a] == scene[i].mn[a]);
                RC_ASSERT(instances[i].worldMax[a] == scene[i].mx[a]);
            }
        }
    };
    EXPECT_PROPERTY("instancesFromBounds keeps the size, uses key == index, copies boxes exactly and leaves cullFlags at its default", property);
}

TEST(baker_fuzz_parse_args_rejects_bad_inputs_and_resets_out)
{
    const std::vector<std::vector<std::string>> bad = {
        {},
        { "--threads", "4" },
        { "--fold", "dp" },
        { "level.json", "--threads" },
        { "level.json", "--fold" },
        { "level.json", "--threads", "0" },
        { "level.json", "--threads", "257" },
        { "level.json", "--threads", "abc" },
        { "level.json", "--threads", "-1" },
        { "level.json", "--threads", "" },
        { "level.json", "--threads", "+4" },
        { "level.json", "--threads", " 4" },
        { "level.json", "--threads", "4x" },
        { "level.json", "--threads", "1e2" },
        { "level.json", "--threads", "4294967297" },
        { "level.json", "--threads", "99999999999999999999" },
        { "level.json", "--threads", "2", "--threads", "2" },
        { "level.json", "--fold", "greedy", "--fold", "dp" },
        { "level.json", "--fold", "fast" },
        { "level.json", "--fold", "DP" },
        { "level.json", "--fold", "" },
        { "level.json", "--thread", "2" },
        { "level.json", "--" },
        { "level.json", "--help" },
        { "level.json", "out.sgh", "extra.sgh" },
        { "level.txt" },
        { "level.sgh" },
        { "level" },
        { "" },
        { "level.json", "level.json" },
        { "level.json", "out.JSON" },
        { "level.json", "out" },
        { "level.json", "out.sgh.tmp" },
    };
    for (const std::vector<std::string>& args : bad)
    {
        baker::Options out = dirtyOptions();
        std::string error = "stale";
        const bool ok = baker::parseArgs(args, out, error);
        std::string joined;
        for (const std::string& token : args)
        {
            joined += "[" + token + "]";
        }
        if (ok)
        {
            BAKER_FAIL("parseArgs accepted " + joined);
        }
        if (error.empty() || error == "stale")
        {
            BAKER_FAIL("parseArgs failed without its own error for " + joined);
        }
        if (!isDefaultOptions(out))
        {
            BAKER_FAIL("parseArgs left a dirty Options for " + joined);
        }
    }
}

TEST(baker_invariant_parse_args_accepts_valid_forms)
{
    {
        baker::Options out = dirtyOptions();
        std::string error = "stale";
        EXPECT_TRUE(baker::parseArgs({ "dir/level.json" }, out, error));
        EXPECT_TRUE(error.empty());
        EXPECT_TRUE(out.input == std::filesystem::path("dir/level.json"));
        EXPECT_TRUE(out.output == std::filesystem::path("dir/level.sgh"));
        EXPECT_EQ(out.threadCount, 0u);
        EXPECT_TRUE(out.foldMethod == sgh::FoldMethod::LargestArea);
    }
    {
        baker::Options out;
        std::string error;
        EXPECT_TRUE(baker::parseArgs({ "A.JSON", "B.SGH", "--threads", "256", "--fold", "dp" }, out, error));
        EXPECT_TRUE(out.output == std::filesystem::path("B.SGH"));
        EXPECT_EQ(out.threadCount, baker::MAX_THREADS);
        EXPECT_TRUE(out.foldMethod == sgh::FoldMethod::CostDp);
    }
    for (const char* threads : { "1", "8", "0008", "256" })
    {
        baker::Options out;
        std::string error;
        EXPECT_TRUE(baker::parseArgs({ "level.json", "--threads", threads }, out, error));
        EXPECT_EQ(out.threadCount, static_cast<uint32_t>(std::stoul(threads)));
    }
    {
        baker::Options out;
        std::string error;
        EXPECT_TRUE(baker::parseArgs({ "level.json", "--fold", "greedy" }, out, error));
        EXPECT_TRUE(out.foldMethod == sgh::FoldMethod::LargestArea);
    }
    {
        baker::Options first;
        baker::Options second = dirtyOptions();
        std::string e1;
        std::string e2 = "stale";
        EXPECT_TRUE(baker::parseArgs({ "x.json", "y.sgh", "--fold", "dp" }, first, e1));
        EXPECT_TRUE(baker::parseArgs({ "x.json", "y.sgh", "--fold", "dp" }, second, e2));
        EXPECT_TRUE(sameOptions(first, second));
        EXPECT_TRUE(e2.empty());
    }
}

TEST(baker_commutativity_property_parse_args_flag_order_does_not_matter)
{
    const auto property = [] {
        std::vector<std::vector<std::string>> units;
        units.push_back({ "maps/level.json" });
        const bool withOutput = *rc::gen::arbitrary<bool>();
        if (withOutput)
        {
            units.push_back({ "out/level.sgh" });
        }
        const bool withThreads = *rc::gen::arbitrary<bool>();
        const uint32_t threads = static_cast<uint32_t>(*rc::gen::inRange(1, 257));
        if (withThreads)
        {
            units.push_back({ "--threads", std::to_string(threads) });
        }
        const bool withFold = *rc::gen::arbitrary<bool>();
        const bool dp = *rc::gen::arbitrary<bool>();
        if (withFold)
        {
            units.push_back({ "--fold", dp ? std::string("dp") : std::string("greedy") });
        }
        std::vector<std::string> canonical;
        for (const std::vector<std::string>& unit : units)
        {
            canonical.insert(canonical.end(), unit.begin(), unit.end());
        }
        for (size_t i = units.size(); i > 1; --i)
        {
            const size_t j = static_cast<size_t>(*rc::gen::inRange<int>(0, static_cast<int>(i)));
            std::swap(units[i - 1], units[j]);
        }
        size_t inputAt = units.size();
        size_t outputAt = units.size();
        for (size_t i = 0; i < units.size(); ++i)
        {
            if (units[i].front() == "maps/level.json")
            {
                inputAt = i;
            }
            if (units[i].front() == "out/level.sgh")
            {
                outputAt = i;
            }
        }
        if (outputAt < inputAt && inputAt < units.size())
        {
            std::swap(units[inputAt], units[outputAt]);
        }
        std::vector<std::string> shuffled;
        for (const std::vector<std::string>& unit : units)
        {
            shuffled.insert(shuffled.end(), unit.begin(), unit.end());
        }
        baker::Options a;
        baker::Options b;
        std::string ea;
        std::string eb;
        RC_ASSERT(baker::parseArgs(canonical, a, ea));
        RC_ASSERT(baker::parseArgs(shuffled, b, eb));
        RC_ASSERT(sameOptions(a, b));
        RC_ASSERT(a.threadCount == (withThreads ? threads : 0u));
        RC_ASSERT(a.foldMethod == (withFold && dp ? sgh::FoldMethod::CostDp : sgh::FoldMethod::LargestArea));
        RC_ASSERT(a.output == (withOutput ? std::filesystem::path("out/level.sgh") : std::filesystem::path("maps/level.sgh")));
    };
    EXPECT_PROPERTY("parseArgs gives the same Options for any order of the flag groups around the positionals", property);
}

TEST(baker_fuzz_property_parse_args_random_tokens_never_crash_and_keep_contract)
{
    const auto property = [] {
        const std::vector<std::string> vocabulary = {
            "level.json", "LEVEL.Json", "out.sgh", "o.SGH", "level.txt", "x.json.sgh", "--threads", "--fold", "--", "-", "--x",
            "0", "1", "8", "256", "257", "-1", "abc", "dp", "greedy", "", " ", "dir/a.json", "a.json.tmp"
        };
        const int count = *rc::gen::inRange(0, 9);
        std::vector<std::string> args;
        for (int i = 0; i < count; ++i)
        {
            if (*rc::gen::inRange(0, 5) == 0)
            {
                const int length = *rc::gen::inRange(0, 12);
                std::string token;
                for (int c = 0; c < length; ++c)
                {
                    token.push_back(static_cast<char>(*rc::gen::inRange(32, 127)));
                }
                args.push_back(token);
            }
            else
            {
                args.push_back(vocabulary[static_cast<size_t>(*rc::gen::inRange(0, static_cast<int>(vocabulary.size())))]);
            }
        }
        baker::Options out = dirtyOptions();
        std::string error = "stale";
        const bool ok = baker::parseArgs(args, out, error);
        if (ok)
        {
            RC_ASSERT(error.empty());
            RC_ASSERT(lowerExtensionOf(out.input) == ".json");
            RC_ASSERT(lowerExtensionOf(out.output) == ".sgh");
            RC_ASSERT(out.threadCount <= baker::MAX_THREADS);
            RC_ASSERT(out.input != out.output);
        }
        else
        {
            RC_ASSERT(!error.empty());
            RC_ASSERT(error != "stale");
            RC_ASSERT(isDefaultOptions(out));
        }
        baker::Options again = dirtyOptions();
        std::string againError;
        RC_ASSERT(baker::parseArgs(args, again, againError) == ok);
        RC_ASSERT(sameOptions(again, out));
        RC_ASSERT(againError == error);
    };
    EXPECT_PROPERTY("parseArgs never crashes on random tokens; success means .json in, .sgh out, threads <= MAX_THREADS; failure means an error and default Options; repeatable", property);
}

TEST(baker_roundtrip_default_output_path_restores_the_input)
{
    for (const char* input : { "level.json", "data/level.json", "C:/maps/a.b.json", "../x/Level.JSON", "dir.json/level.json" })
    {
        const std::filesystem::path in(input);
        std::filesystem::path out = baker::defaultOutputPath(in);
        EXPECT_TRUE(out.extension() == std::filesystem::path(".sgh"));
        EXPECT_TRUE(out.parent_path() == in.parent_path());
        out.replace_extension(in.extension());
        EXPECT_TRUE(out == in);
    }
    std::filesystem::path plain = baker::defaultOutputPath("level.json");
    plain.replace_extension(".json");
    EXPECT_TRUE(plain == std::filesystem::path("level.json"));
}

TEST(baker_roundtrip_write_file_atomically_and_fuzz_bad_targets)
{
    bakerTempDir dir("write");
    if (!dir.ready)
    {
        BAKER_FAIL("cannot create a temp directory");
        return;
    }
    const std::filesystem::path target = dir.root / "out.sgh";
    std::filesystem::path tmp = target;
    tmp += ".tmp";
    const std::vector<uint8_t> first = { 'S', 'G', 'H', 0, 1, 2, 3, 0xFF };
    std::vector<uint8_t> second(5000);
    for (size_t i = 0; i < second.size(); ++i)
    {
        second[i] = static_cast<uint8_t>((i * 31u) ^ (i >> 3));
    }
    std::string error = "stale";
    EXPECT_TRUE(baker::writeFileAtomically(target, first, error));
    EXPECT_TRUE(error.empty());
    std::vector<uint8_t> back;
    EXPECT_TRUE(readBytes(target, back) && back == first);
    EXPECT_FALSE(std::filesystem::exists(tmp));

    EXPECT_TRUE(baker::writeFileAtomically(target, second, error));
    EXPECT_TRUE(readBytes(target, back) && back == second);
    EXPECT_FALSE(std::filesystem::exists(tmp));

    EXPECT_FALSE(baker::writeFileAtomically(target, {}, error));
    EXPECT_FALSE(error.empty());
    EXPECT_TRUE(readBytes(target, back) && back == second);
    EXPECT_FALSE(std::filesystem::exists(tmp));

    const std::filesystem::path neverCreated = dir.root / "never.sgh";
    EXPECT_FALSE(baker::writeFileAtomically(neverCreated, {}, error));
    EXPECT_FALSE(std::filesystem::exists(neverCreated));

    const std::filesystem::path missingDir = dir.root / "no_such_dir" / "out.sgh";
    error.clear();
    EXPECT_FALSE(baker::writeFileAtomically(missingDir, first, error));
    EXPECT_FALSE(error.empty());
    EXPECT_FALSE(std::filesystem::exists(missingDir));

    error.clear();
    EXPECT_FALSE(baker::writeFileAtomically(std::filesystem::path(), first, error));
    EXPECT_FALSE(error.empty());

    const std::filesystem::path directoryTarget = dir.root / "a_directory.sgh";
    std::error_code ec;
    std::filesystem::create_directories(directoryTarget, ec);
    error.clear();
    EXPECT_FALSE(baker::writeFileAtomically(directoryTarget, first, error));
    EXPECT_FALSE(error.empty());
    std::filesystem::path directoryTmp = directoryTarget;
    directoryTmp += ".tmp";
    EXPECT_FALSE(std::filesystem::exists(directoryTmp));
    EXPECT_TRUE(std::filesystem::is_directory(directoryTarget));
}

TEST(baker_roundtrip_bake_level_on_a_temp_copy_of_the_real_map)
{
    const bakerAssertRecorder recorder;
    bakerTempDir dir("bake_real");
    if (!dir.ready || !copyRealLevel(dir.root))
    {
        BAKER_FAIL("cannot copy data/level.json and the model info files to a temp directory (run Tests.exe from Game)");
        return;
    }
    baker::Options options;
    std::string error;
    if (!baker::parseArgs({ (dir.root / "level.json").string() }, options, error))
    {
        BAKER_FAIL("parseArgs rejected the temp map: " + error);
        return;
    }
    const baker::BakeOutcome outcome = baker::bakeLevel(options);
    if (!outcome.ok)
    {
        BAKER_FAIL("bakeLevel failed on the real map: " + outcome.error);
        return;
    }
    EXPECT_TRUE(outcome.error.empty());
    EXPECT_FALSE(std::filesystem::exists(options.output));

    worldMapJson map;
    EXPECT_TRUE(worldload::parseMapFile((dir.root / "level.json").string(), map));
    scenebounds::HalfExtentTable table{};
    std::string tableError;
    EXPECT_TRUE(scenebounds::loadHalfExtentTable(dir.root, table, tableError));
    const std::vector<sgh::WorldBounds> scene = scenebounds::boundsFromMap(map, table);
    sgh::File accepted;
    const std::string rejection = scenebounds::acceptHierarchy(outcome.bytes, scene, accepted);
    if (!rejection.empty())
    {
        BAKER_FAIL("acceptHierarchy rejected the baked map: " + rejection);
    }
    EXPECT_EQ(accepted.instanceCount, static_cast<uint32_t>(worldload::loadableEntityIndices(map).size()));
    EXPECT_EQ(outcome.stats.instanceCount, accepted.instanceCount);

    const baker::BakeOutcome again = baker::bakeLevel(options);
    EXPECT_TRUE(again.ok && again.bytes == outcome.bytes && again.contentHash == outcome.contentHash);

    for (const char* threads : { "1", "8" })
    {
        baker::Options threaded;
        std::string threadError;
        EXPECT_TRUE(baker::parseArgs({ (dir.root / "level.json").string(), "--threads", threads }, threaded, threadError));
        const baker::BakeOutcome t = baker::bakeLevel(threaded);
        if (!t.ok || t.bytes != outcome.bytes)
        {
            BAKER_FAIL(std::format("--threads {} changed the baked bytes (ok={} error='{}')", threads, t.ok, t.error));
        }
    }

    baker::Options realOptions;
    std::string realError;
    if (baker::parseArgs({ REAL_LEVEL.string() }, realOptions, realError))
    {
        const baker::BakeOutcome real = baker::bakeLevel(realOptions);
        if (!real.ok || real.bytes != outcome.bytes)
        {
            BAKER_FAIL(std::format("baking data/level.json in place differs from baking its temp copy (ok={} error='{}')", real.ok, real.error));
        }
    }

    baker::Options dpOptions;
    std::string dpError;
    EXPECT_TRUE(baker::parseArgs({ (dir.root / "level.json").string(), "--fold", "dp" }, dpOptions, dpError));
    const baker::BakeOutcome dpOutcome = baker::bakeLevel(dpOptions);
    EXPECT_TRUE(dpOutcome.ok);
    sgh::File dpAccepted;
    EXPECT_TRUE(scenebounds::acceptHierarchy(dpOutcome.bytes, scene, dpAccepted).empty());
    EXPECT_EQ(recorder.count(), 0);
}

TEST(baker_fuzz_bake_level_missing_map_missing_info_rejected_and_capped_maps)
{
    const bakerAssertRecorder recorder;
    {
        bakerTempDir dir("bake_missing_map");
        baker::Options options;
        options.input = dir.root / "nothing_here.json";
        options.output = dir.root / "nothing_here.sgh";
        const baker::BakeOutcome outcome = baker::bakeLevel(options);
        EXPECT_FALSE(outcome.ok);
        EXPECT_EQ(outcome.error, std::format("cannot read map '{}'", options.input.string()));
        EXPECT_TRUE(outcome.bytes.empty());
    }
    {
        bakerTempDir dir("bake_garbage_map");
        EXPECT_TRUE(writeText(dir.root / "level.json", "{ not json"));
        baker::Options options;
        options.input = dir.root / "level.json";
        options.output = dir.root / "level.sgh";
        const baker::BakeOutcome outcome = baker::bakeLevel(options);
        EXPECT_FALSE(outcome.ok);
        EXPECT_FALSE(outcome.error.empty());
    }
    {
        bakerTempDir dir("bake_missing_info");
        std::error_code ec;
        std::filesystem::copy_file(REAL_LEVEL, dir.root / "level.json", ec);
        EXPECT_FALSE(static_cast<bool>(ec));
        baker::Options options;
        options.input = dir.root / "level.json";
        options.output = dir.root / "level.sgh";
        const baker::BakeOutcome outcome = baker::bakeLevel(options);
        EXPECT_FALSE(outcome.ok);
        EXPECT_FALSE(outcome.error.empty());
        EXPECT_TRUE(outcome.bytes.empty());
    }
    {
        bakerTempDir dir("bake_all_rejected");
        EXPECT_TRUE(copyModelInfos(dir.root));
        worldMapJson map;
        for (int i = 0; i < 5; ++i)
        {
            map.entities.push_back(makeEntity("bad", static_cast<uint>(msh::MESH_END) + static_cast<uint>(i), 0, 0.0f, 0.0f, 0.0f));
        }
        EXPECT_TRUE(worldload::writeMapFile((dir.root / "level.json").string(), map));
        baker::Options options;
        options.input = dir.root / "level.json";
        options.output = dir.root / "level.sgh";
        const baker::BakeOutcome outcome = baker::bakeLevel(options);
        if (outcome.ok)
        {
            const sgh::ReadResult rd = sgh::readFile(outcome.bytes);
            EXPECT_TRUE(rd.ok && rd.file.instanceCount == 0u);
            sgh::File accepted;
            EXPECT_TRUE(scenebounds::acceptHierarchy(outcome.bytes, {}, accepted).empty());
        }
        else
        {
            EXPECT_FALSE(outcome.error.empty());
        }
    }
    {
        bakerTempDir dir("bake_over_cap");
        EXPECT_TRUE(copyModelInfos(dir.root));
        worldMapJson map;
        for (int i = 0; i < 300; ++i)
        {
            map.entities.push_back(makeEntity(std::format("c{}", i), 0, 0, static_cast<float>(i % 20) * 4.0f, 0.0f, static_cast<float>(i / 20) * 4.0f));
        }
        map.entities[3].mesh = static_cast<uint>(msh::MESH_END);
        EXPECT_TRUE(worldload::writeMapFile((dir.root / "level.json").string(), map));
        baker::Options options;
        options.input = dir.root / "level.json";
        options.output = dir.root / "level.sgh";
        options.threadCount = 2;
        const baker::BakeOutcome outcome = baker::bakeLevel(options);
        if (!outcome.ok)
        {
            BAKER_FAIL("bakeLevel failed on a 300-entity map: " + outcome.error);
        }
        else
        {
            const sgh::ReadResult rd = sgh::readFile(outcome.bytes);
            EXPECT_TRUE(rd.ok);
            EXPECT_EQ(rd.file.instanceCount, static_cast<uint32_t>(MAX_OBJECTS) - 1);
        }
    }
    EXPECT_EQ(recorder.count(), 0);
}

TEST(baker_invariant_run_exit_codes_and_outputs)
{
    const bakerAssertRecorder recorder;
    bakerTempDir dir("run");
    if (!dir.ready || !copyRealLevel(dir.root))
    {
        BAKER_FAIL("cannot copy data/level.json and the model info files to a temp directory (run Tests.exe from Game)");
        return;
    }
    const std::filesystem::path level = dir.root / "level.json";
    std::vector<uint8_t> levelBefore;
    EXPECT_TRUE(readBytes(level, levelBefore));

    EXPECT_EQ(runBaker({}), exitCode(baker::ExitCode::Usage));
    EXPECT_EQ(runBaker({ "--threads", "0", level.string() }), exitCode(baker::ExitCode::Usage));
    EXPECT_EQ(runBaker({ level.string(), level.string() }), exitCode(baker::ExitCode::Usage));
    std::vector<uint8_t> levelAfter;
    EXPECT_TRUE(readBytes(level, levelAfter) && levelAfter == levelBefore);
    EXPECT_FALSE(std::filesystem::exists(dir.root / "level.sgh"));

    EXPECT_EQ(runBaker({ (dir.root / "missing.json").string() }), exitCode(baker::ExitCode::Bake));
    EXPECT_FALSE(std::filesystem::exists(dir.root / "missing.sgh"));

    const std::filesystem::path unwritable = dir.root / "no_such_dir" / "out.sgh";
    EXPECT_EQ(runBaker({ level.string(), unwritable.string() }), exitCode(baker::ExitCode::Write));
    EXPECT_FALSE(std::filesystem::exists(unwritable));

    EXPECT_EQ(runBaker({ level.string() }), exitCode(baker::ExitCode::Ok));
    const std::filesystem::path defaultOut = dir.root / "level.sgh";
    std::vector<uint8_t> written;
    if (!readBytes(defaultOut, written))
    {
        BAKER_FAIL("run returned Ok but level.sgh was not written next to the map");
    }
    else
    {
        worldMapJson map;
        EXPECT_TRUE(worldload::parseMapFile(level.string(), map));
        scenebounds::HalfExtentTable table{};
        std::string tableError;
        EXPECT_TRUE(scenebounds::loadHalfExtentTable(dir.root, table, tableError));
        sgh::File accepted;
        const std::string rejection = scenebounds::acceptHierarchy(written, scenebounds::boundsFromMap(map, table), accepted);
        if (!rejection.empty())
        {
            BAKER_FAIL("the file run wrote is rejected by acceptHierarchy: " + rejection);
        }
        baker::Options options;
        std::string error;
        EXPECT_TRUE(baker::parseArgs({ level.string() }, options, error));
        EXPECT_TRUE(baker::bakeLevel(options).bytes == written);
    }
    std::filesystem::path tmp = defaultOut;
    tmp += ".tmp";
    EXPECT_FALSE(std::filesystem::exists(tmp));

    const std::filesystem::path named = dir.root / "Named.SGH";
    EXPECT_EQ(runBaker({ level.string(), named.string(), "--threads", "3", "--fold", "greedy" }), exitCode(baker::ExitCode::Ok));
    std::vector<uint8_t> namedBytes;
    EXPECT_TRUE(readBytes(named, namedBytes) && namedBytes == written);
    EXPECT_EQ(runBaker({ level.string() }), exitCode(baker::ExitCode::Ok));
    std::vector<uint8_t> rewritten;
    EXPECT_TRUE(readBytes(defaultOut, rewritten) && rewritten == written);
    EXPECT_TRUE(readBytes(level, levelAfter) && levelAfter == levelBefore);
    EXPECT_EQ(recorder.count(), 0);
}
