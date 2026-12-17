#include "property_harness.hpp"

#include <baker_cli.hpp>
#include <mesh_recon_cli.hpp>
#include <render/buffer.hpp>
#include <render/meshlet.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cfloat>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#define RECON_FAIL(message) ::test::recordFailure(__FILE__, __LINE__, (message))

namespace
{
    namespace mr = meshrecon;

    std::atomic<uint64_t> g_reconTempSerial{ 0 };

    class reconTempDir
    {
    public:
        explicit reconTempDir(const std::string& tag)
        {
            std::error_code ec;
            const uint64_t stamp = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
            root = std::filesystem::temp_directory_path(ec) / std::format("renderer_meshrecon_test_{}_{}_{}", tag, stamp, g_reconTempSerial.fetch_add(1));
            std::filesystem::remove_all(root, ec);
            ready = std::filesystem::create_directories(root, ec) && !ec;
        }

        ~reconTempDir()
        {
            std::error_code ec;
            std::filesystem::remove_all(root, ec);
        }

        reconTempDir(const reconTempDir&) = delete;
        reconTempDir& operator=(const reconTempDir&) = delete;

        std::filesystem::path root;
        bool ready = false;
    };

    const std::filesystem::path BUNNY_PLY = "../tools/baker/assets/bunny.ply";
    const std::filesystem::path SPHERE_PLY = "../tools/baker/assets/sphere.ply";
    const std::filesystem::path MODEL_DIR = "data/asset/model";

    const std::string XYZ_PROPERTIES = "property float x\nproperty float y\nproperty float z\n";
    const std::string FACE_LIST_PROPERTY = "property list uchar int vertex_indices\n";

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

    bool readCommittedText(const std::filesystem::path& path, std::string& out)
    {
        std::string raw;
        if (!readText(path, raw))
        {
            out.clear();
            return false;
        }
        out.clear();
        out.reserve(raw.size());
        for (size_t i = 0; i < raw.size(); ++i)
        {
            const bool crBeforeLf = raw[i] == '\r' && i + 1 < raw.size() && raw[i + 1] == '\n';
            if (!crBeforeLf)
            {
                out.push_back(raw[i]);
            }
        }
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

    std::string asciiPly(const std::string& headerBody, const std::string& body)
    {
        return "ply\nformat ascii 1.0\n" + headerBody + "end_header\n" + body;
    }

    std::string triangleHeader(const uint32_t vertexCount, const uint32_t faceCount)
    {
        return "element vertex " + std::to_string(vertexCount) + "\n" + XYZ_PROPERTIES + "element face " + std::to_string(faceCount) + "\n" + FACE_LIST_PROPERTY;
    }

    std::string plyTextOf(const std::vector<mr::Vec3d>& positions, const std::vector<mr::Triangle>& triangles)
    {
        std::string text = "ply\nformat ascii 1.0\n" + triangleHeader(static_cast<uint32_t>(positions.size()), static_cast<uint32_t>(triangles.size())) + "end_header\n";
        for (const mr::Vec3d& p : positions)
        {
            text += std::format("{:.17g} {:.17g} {:.17g}\n", p.x, p.y, p.z);
        }
        for (const mr::Triangle& t : triangles)
        {
            text += std::format("3 {} {} {}\n", t.i0, t.i1, t.i2);
        }
        return text;
    }

    mr::PlyMesh dirtyPlyMesh()
    {
        mr::PlyMesh mesh;
        mesh.positions.push_back(mr::Vec3d{ 9.0, 9.0, 9.0 });
        mesh.triangles.push_back(mr::Triangle{ 0, 0, 0 });
        return mesh;
    }

    bool sameVec(const mr::Vec3d& a, const mr::Vec3d& b)
    {
        return a.x == b.x && a.y == b.y && a.z == b.z;
    }

    bool closeVec(const mr::Vec3d& a, const mr::Vec3d& b, const double tolerance)
    {
        return std::abs(a.x - b.x) <= tolerance && std::abs(a.y - b.y) <= tolerance && std::abs(a.z - b.z) <= tolerance;
    }

    bool finiteVec(const mr::Vec3d& v)
    {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    bool sameTriangle(const mr::Triangle& a, const mr::Triangle& b)
    {
        return a.i0 == b.i0 && a.i1 == b.i1 && a.i2 == b.i2;
    }

    bool sameTriangles(const std::vector<mr::Triangle>& a, const std::vector<mr::Triangle>& b)
    {
        if (a.size() != b.size())
        {
            return false;
        }
        for (size_t i = 0; i < a.size(); ++i)
        {
            if (!sameTriangle(a[i], b[i]))
            {
                return false;
            }
        }
        return true;
    }

    bool samePositions(const std::vector<mr::Vec3d>& a, const std::vector<mr::Vec3d>& b)
    {
        if (a.size() != b.size())
        {
            return false;
        }
        for (size_t i = 0; i < a.size(); ++i)
        {
            if (!sameVec(a[i], b[i]))
            {
                return false;
            }
        }
        return true;
    }

    template <typename T>
    void shuffleWithRc(std::vector<T>& items)
    {
        for (size_t i = items.size(); i > 1; --i)
        {
            const size_t j = static_cast<size_t>(*rc::gen::inRange<int>(0, static_cast<int>(i)));
            std::swap(items[i - 1], items[j]);
        }
    }

    mr::PlyMesh gridMesh(const uint32_t columns, const uint32_t rows, const double cellSize, const uint32_t bumpSeed)
    {
        mr::PlyMesh mesh;
        const uint32_t stride = columns + 1;
        for (uint32_t r = 0; r <= rows; ++r)
        {
            for (uint32_t c = 0; c <= columns; ++c)
            {
                const double height = static_cast<double>((c * 7u + r * 13u + bumpSeed) % 5u) * cellSize * 0.25;
                mesh.positions.push_back(mr::Vec3d{ static_cast<double>(c) * cellSize, static_cast<double>(r) * cellSize, height });
            }
        }
        for (uint32_t r = 0; r < rows; ++r)
        {
            for (uint32_t c = 0; c < columns; ++c)
            {
                const uint32_t a = r * stride + c;
                const uint32_t b = a + 1;
                const uint32_t d = a + stride;
                const uint32_t e = d + 1;
                mesh.triangles.push_back(mr::Triangle{ a, b, e });
                mesh.triangles.push_back(mr::Triangle{ a, e, d });
            }
        }
        return mesh;
    }

    struct BuildInput
    {
        mr::PreparedMesh mesh;
        std::vector<mr::ClusterVertex> vertices;
        std::vector<uint32_t> indices;
    };

    bool prepareInput(const mr::PlyMesh& ply, BuildInput& out, std::string& error)
    {
        out = BuildInput{};
        if (!mr::prepareMesh(ply, out.mesh, error))
        {
            return false;
        }
        out.vertices = mr::toClusterVertices(out.mesh);
        out.indices = mr::flattenTriangles(out.mesh.triangles);
        return true;
    }

    bool sameSphere(const mr::SphereBounds& a, const mr::SphereBounds& b)
    {
        return std::memcmp(&a, &b, sizeof(mr::SphereBounds)) == 0;
    }

    bool sameBox(const mr::BoxBounds& a, const mr::BoxBounds& b)
    {
        return std::memcmp(&a, &b, sizeof(mr::BoxBounds)) == 0;
    }

    bool sameLevel(const mr::LodLevel& a, const mr::LodLevel& b)
    {
        return a.clusterCount == b.clusterCount && a.indexCount == b.indexCount && a.clusterOffset == b.clusterOffset;
    }

    bool sameChain(const mr::LodChain& a, const mr::LodChain& b)
    {
        if (a.levels.size() != b.levels.size() || a.clusters.size() != b.clusters.size())
        {
            return false;
        }
        for (size_t i = 0; i < a.levels.size(); ++i)
        {
            if (!sameLevel(a.levels[i], b.levels[i]))
            {
                return false;
            }
        }
        for (size_t i = 0; i < a.clusters.size(); ++i)
        {
            const mr::Cluster& x = a.clusters[i];
            const mr::Cluster& y = b.clusters[i];
            if (x.indices != y.indices || !sameSphere(x.self, y.self) || !sameBox(x.box, y.box))
            {
                return false;
            }
        }
        return true;
    }

    bool isEmptyChain(const mr::LodChain& chain)
    {
        return chain.levels.empty() && chain.clusters.empty();
    }

    std::vector<std::array<uint32_t, 3>> sortedRotatedTriangles(const std::vector<mr::Triangle>& triangles)
    {
        std::vector<std::array<uint32_t, 3>> rotated;
        rotated.reserve(triangles.size());
        for (const mr::Triangle& t : triangles)
        {
            std::array<uint32_t, 3> v = { t.i0, t.i1, t.i2 };
            while (v[0] > v[1] || v[0] > v[2])
            {
                v = { v[1], v[2], v[0] };
            }
            rotated.push_back(v);
        }
        std::sort(rotated.begin(), rotated.end());
        return rotated;
    }

    mr::LodChain dirtyChain()
    {
        mr::LodChain chain;
        chain.levels.push_back(mr::LodLevel{ 1, 3, 0 });
        chain.clusters.push_back(mr::Cluster{});
        chain.clusters.back().indices = { 0, 1, 2 };
        return chain;
    }

    size_t countLines(const std::string& text)
    {
        return static_cast<size_t>(std::count(text.begin(), text.end(), '\n'));
    }

    std::vector<std::string_view> splitLines(const std::string_view text)
    {
        std::vector<std::string_view> lines;
        size_t start = 0;
        while (start < text.size())
        {
            const size_t end = text.find('\n', start);
            if (end == std::string_view::npos)
            {
                lines.push_back(text.substr(start));
                break;
            }
            lines.push_back(text.substr(start, end - start));
            start = end + 1;
        }
        return lines;
    }

    std::string firstLines(const std::string& text, const size_t count)
    {
        size_t pos = 0;
        for (size_t i = 0; i < count; ++i)
        {
            const size_t newline = text.find('\n', pos);
            if (newline == std::string::npos)
            {
                return std::string();
            }
            pos = newline + 1;
        }
        return text.substr(0, pos);
    }

    bool closeTo(const double parsed, const double value)
    {
        return std::abs(parsed - value) <= 1.0e-6 + 2.5e-7 * std::abs(value);
    }

    bool closeTo3(const float (&parsed)[3], const float (&value)[3])
    {
        for (size_t a = 0; a < 3; ++a)
        {
            if (!closeTo(static_cast<double>(parsed[a]), static_cast<double>(value[a])))
            {
                return false;
            }
        }
        return true;
    }

    std::string infoMismatch(const std::string& infoText, const mr::LodChain& chain, const mr::Vec3d& extentLength)
    {
        buf::meshInfoRecord record;
        if (!buf::parseMeshInfoText(infoText, record))
        {
            return "buf::parseMeshInfoText rejected the info text";
        }
        if (static_cast<size_t>(record.lodNum) != chain.levels.size() || record.lods.size() != chain.levels.size())
        {
            return std::format("lodNum {} / lods {} but the chain has {} levels", record.lodNum, record.lods.size(), chain.levels.size());
        }
        for (size_t i = 0; i < chain.levels.size(); ++i)
        {
            if (record.lods[i].clusterCount != chain.levels[i].clusterCount || record.lods[i].totalIndicesCount != chain.levels[i].indexCount)
            {
                return std::format("level {} counts differ after the round trip", i);
            }
        }
        if (record.clusters.size() != chain.clusters.size())
        {
            return std::format("{} clusters parsed but the chain has {}", record.clusters.size(), chain.clusters.size());
        }
        for (size_t i = 0; i < chain.clusters.size(); ++i)
        {
            const buf::meshInfoCluster& parsed = record.clusters[i];
            const mr::Cluster& cluster = chain.clusters[i];
            if (static_cast<size_t>(parsed.indexCount) != cluster.indices.size())
            {
                return std::format("cluster {} index count differs", i);
            }
            if (!closeTo3(parsed.sphereCenter, cluster.self.center) || !closeTo(static_cast<double>(parsed.sphereRadius), static_cast<double>(cluster.self.radius)))
            {
                return std::format("cluster {} sphere differs", i);
            }
            if (!closeTo3(parsed.aabbCenter, cluster.box.center) || !closeTo3(parsed.aabbHalfExtent, cluster.box.halfExtent))
            {
                return std::format("cluster {} box differs", i);
            }
        }
        const double lengths[3] = { extentLength.x, extentLength.y, extentLength.z };
        for (size_t a = 0; a < 3; ++a)
        {
            const double expected = static_cast<double>(static_cast<float>(lengths[a]) / 2.0f);
            if (!closeTo(static_cast<double>(record.halfExtent[a]), expected))
            {
                return std::format("halfExtent[{}] {} is not float(len)/2 = {}", a, record.halfExtent[a], expected);
            }
        }
        return std::string();
    }

    struct ObjParsed
    {
        size_t declaredVertices = 0;
        size_t declaredFaces = 0;
        std::vector<mr::Vec3d> positions;
        std::vector<mr::Vec3d> normals;
        std::vector<mr::Triangle> faces;
    };

    bool parseDoubleTriple(std::string_view rest, mr::Vec3d& out)
    {
        double values[3] = {};
        for (double& value : values)
        {
            if (rest.empty() || rest.front() != ' ')
            {
                return false;
            }
            rest.remove_prefix(1);
            const auto [ptr, ec] = std::from_chars(rest.data(), rest.data() + rest.size(), value);
            if (ec != std::errc{})
            {
                return false;
            }
            rest.remove_prefix(static_cast<size_t>(ptr - rest.data()));
        }
        out = mr::Vec3d{ values[0], values[1], values[2] };
        return rest.empty();
    }

    bool parseIndexTriple(std::string_view rest, mr::Triangle& out)
    {
        uint32_t values[3] = {};
        for (uint32_t& value : values)
        {
            if (rest.empty() || rest.front() != ' ')
            {
                return false;
            }
            rest.remove_prefix(1);
            const auto [ptr, ec] = std::from_chars(rest.data(), rest.data() + rest.size(), value);
            if (ec != std::errc{})
            {
                return false;
            }
            rest.remove_prefix(static_cast<size_t>(ptr - rest.data()));
        }
        out = mr::Triangle{ values[0], values[1], values[2] };
        return rest.empty();
    }

    bool parseCountLine(const std::string_view line, const std::string_view suffix, size_t& out)
    {
        if (!line.starts_with("#") || !line.ends_with(suffix))
        {
            return false;
        }
        const std::string_view number = line.substr(1, line.size() - 1 - suffix.size());
        const auto [ptr, ec] = std::from_chars(number.data(), number.data() + number.size(), out);
        return ec == std::errc{} && ptr == number.data() + number.size() && !number.empty();
    }

    std::string parseObjText(const std::string& text, ObjParsed& out)
    {
        out = ObjParsed{};
        if (text.empty() || text.back() != '\n')
        {
            return "obj text does not end with a newline";
        }
        const std::vector<std::string_view> lines = splitLines(text);
        if (lines.size() < 3)
        {
            return "obj text has fewer than 3 lines";
        }
        if (!parseCountLine(lines[0], " vertices", out.declaredVertices) || !parseCountLine(lines[1], " faces", out.declaredFaces) || !lines[2].empty())
        {
            return "obj header is malformed";
        }
        int section = 0;
        for (size_t i = 3; i < lines.size(); ++i)
        {
            const std::string_view line = lines[i];
            if (line.starts_with("vn"))
            {
                mr::Vec3d n;
                if (section > 1 || !parseDoubleTriple(line.substr(2), n))
                {
                    return std::format("bad vn line {}", i + 1);
                }
                section = 1;
                out.normals.push_back(n);
            }
            else if (line.starts_with("v"))
            {
                mr::Vec3d p;
                if (section > 0 || !parseDoubleTriple(line.substr(1), p))
                {
                    return std::format("bad v line {}", i + 1);
                }
                out.positions.push_back(p);
            }
            else if (line.starts_with("f"))
            {
                mr::Triangle t;
                if (!parseIndexTriple(line.substr(1), t))
                {
                    return std::format("bad f line {}", i + 1);
                }
                section = 2;
                out.faces.push_back(t);
            }
            else
            {
                return std::format("unexpected obj line {}", i + 1);
            }
        }
        return std::string();
    }

    std::string objMismatch(const std::string& objText, const mr::PreparedMesh& mesh, const std::vector<mr::Triangle>& lodTriangles)
    {
        ObjParsed parsed;
        const std::string why = parseObjText(objText, parsed);
        if (!why.empty())
        {
            return why;
        }
        if (parsed.declaredVertices != mesh.positions.size() || parsed.positions.size() != mesh.positions.size() || parsed.normals.size() != mesh.normals.size())
        {
            return "obj vertex or normal count differs from the mesh";
        }
        if (parsed.declaredFaces != lodTriangles.size() || !sameTriangles(parsed.faces, lodTriangles))
        {
            return "obj faces differ from the LOD triangles";
        }
        for (size_t i = 0; i < mesh.positions.size(); ++i)
        {
            if (!closeVec(parsed.positions[i], mesh.positions[i], 1.0e-6) || !closeVec(parsed.normals[i], mesh.normals[i], 1.0e-6))
            {
                return std::format("obj vertex {} differs beyond the 6-decimal rounding", i);
            }
        }
        if (countLines(objText) != 3 + mesh.positions.size() * 2 + lodTriangles.size())
        {
            return "obj line count is not 3 + 2V + T";
        }
        return std::string();
    }

    bool bakeBeforeWindow(const std::string& plyText, const mr::LodBuildParams& params, mr::PreparedMesh& mesh, mr::LodChain& chain, std::string& error)
    {
        mesh = mr::PreparedMesh{};
        chain = mr::LodChain{};
        mr::PlyMesh ply;
        if (!mr::parsePly(plyText, ply, error) || !mr::prepareMesh(ply, mesh, error))
        {
            return false;
        }
        const std::vector<mr::ClusterVertex> vertices = mr::toClusterVertices(mesh);
        if (!mr::buildLodChain(vertices, mr::flattenTriangles(mesh.triangles), params, chain, error))
        {
            return false;
        }
        mr::ClusterDag dag;
        if (!mr::buildClusterDag(vertices, chain, params, dag, error))
        {
            return false;
        }
        chain.dag = std::move(dag);
        mr::computeClusterBoxes(vertices, chain);
        return true;
    }

    size_t distinctIndexCount(const std::vector<uint32_t>& indices)
    {
        return std::set<uint32_t>(indices.begin(), indices.end()).size();
    }

    bool sameDagSphere(const mr::DagSphere& a, const mr::DagSphere& b)
    {
        return std::memcmp(&a, &b, sizeof(mr::DagSphere)) == 0;
    }

    bool sameFloatBits(const float a, const float b)
    {
        return std::memcmp(&a, &b, sizeof(float)) == 0;
    }

    std::string dagShapeDifference(const mr::ClusterDag& a, const mr::ClusterDag& b)
    {
        if (a.groups.size() != b.groups.size() || a.leaves.size() != b.leaves.size() || a.clusters.size() != b.clusters.size() || a.bvh.size() != b.bvh.size())
        {
            return "DAG record counts changed";
        }
        for (size_t g = 0; g < a.groups.size(); ++g)
        {
            const mr::DagGroup& x = a.groups[g];
            const mr::DagGroup& y = b.groups[g];
            if (x.level != y.level || x.clusterOffset != y.clusterOffset || x.clusterCount != y.clusterCount || !sameDagSphere(x.bounds, y.bounds) || !sameFloatBits(x.error, y.error))
            {
                return std::format("DAG group {} changed", g);
            }
        }
        for (size_t i = 0; i < a.leaves.size(); ++i)
        {
            if (a.leaves[i].group != b.leaves[i].group || a.leaves[i].lod0Cluster != b.leaves[i].lod0Cluster)
            {
                return std::format("DAG leaf {} changed", i);
            }
        }
        for (size_t i = 0; i < a.clusters.size(); ++i)
        {
            const mr::DagCluster& x = a.clusters[i];
            const mr::DagCluster& y = b.clusters[i];
            if (x.group != y.group || x.childGroup != y.childGroup || !sameDagSphere(x.bounds, y.bounds) || !sameBox(x.box, y.box) || x.indices.size() != y.indices.size())
            {
                return std::format("DAG cluster {} changed beyond its index values", i);
            }
        }
        for (size_t i = 0; i < a.bvh.size(); ++i)
        {
            const mr::DagBvhNode& x = a.bvh[i];
            const mr::DagBvhNode& y = b.bvh[i];
            if (!sameDagSphere(x.bounds, y.bounds) || !sameFloatBits(x.error, y.error) || x.group != y.group || x.childOffset != y.childOffset || x.childCount != y.childCount)
            {
                return std::format("DAG BVH node {} changed", i);
            }
        }
        return std::string();
    }

    std::string windowRewriteViolation(const mr::PreparedMesh& before, const mr::LodChain& beforeChain, const mr::PreparedMesh& after, const mr::LodChain& afterChain)
    {
        const size_t original = before.positions.size();
        if (after.positions.size() != after.normals.size())
        {
            return std::format("{} positions but {} normals", after.positions.size(), after.normals.size());
        }
        if (after.positions.size() < original)
        {
            return "the window removed vertices";
        }
        for (size_t i = 0; i < original; ++i)
        {
            if (!sameVec(after.positions[i], before.positions[i]) || !sameVec(after.normals[i], before.normals[i]))
            {
                return std::format("original vertex {} changed", i);
            }
        }
        if (!sameTriangles(after.triangles, before.triangles) || !sameVec(after.extentLength, before.extentLength))
        {
            return "prepared triangles or extent changed";
        }
        if (afterChain.levels.size() != beforeChain.levels.size() || afterChain.clusters.size() != beforeChain.clusters.size())
        {
            return "LOD level or cluster count changed";
        }
        for (size_t i = 0; i < beforeChain.levels.size(); ++i)
        {
            if (!sameLevel(afterChain.levels[i], beforeChain.levels[i]))
            {
                return std::format("LOD level {} changed", i);
            }
        }
        const std::string dagDifference = dagShapeDifference(beforeChain.dag, afterChain.dag);
        if (!dagDifference.empty())
        {
            return dagDifference;
        }

        const size_t copyCount = after.positions.size() - original;
        constexpr int64_t UNSET = -1;
        std::vector<int64_t> copySource(copyCount, UNSET);
        std::vector<int64_t> copyOwner(copyCount, UNSET);
        std::vector<const std::vector<uint32_t>*> beforeLists;
        std::vector<const std::vector<uint32_t>*> afterLists;
        for (size_t i = 0; i < beforeChain.clusters.size(); ++i)
        {
            const mr::Cluster& x = beforeChain.clusters[i];
            const mr::Cluster& y = afterChain.clusters[i];
            if (!sameSphere(x.self, y.self) || !sameBox(x.box, y.box))
            {
                return std::format("LOD cluster {} bounds changed", i);
            }
            beforeLists.push_back(&x.indices);
            afterLists.push_back(&y.indices);
        }
        for (size_t i = 0; i < beforeChain.dag.clusters.size(); ++i)
        {
            beforeLists.push_back(&beforeChain.dag.clusters[i].indices);
            afterLists.push_back(&afterChain.dag.clusters[i].indices);
        }

        for (size_t list = 0; list < beforeLists.size(); ++list)
        {
            const std::vector<uint32_t>& from = *beforeLists[list];
            const std::vector<uint32_t>& to = *afterLists[list];
            if (from.size() != to.size())
            {
                return std::format("index list {} changed length", list);
            }
            for (size_t j = 0; j < from.size(); ++j)
            {
                const uint32_t source = from[j];
                const uint32_t target = to[j];
                if (target == source)
                {
                    continue;
                }
                if (target < original || target >= after.positions.size() || source >= original)
                {
                    return std::format("index list {} slot {} moved from {} to {}, which is not a fresh copy", list, j, source, target);
                }
                if (!sameVec(after.positions[target], before.positions[source]) || !sameVec(after.normals[target], before.normals[source]))
                {
                    return std::format("copy {} does not carry the position and normal of source {}", target, source);
                }
                const size_t slot = target - original;
                if (copySource[slot] == UNSET)
                {
                    copySource[slot] = source;
                    copyOwner[slot] = static_cast<int64_t>(list);
                }
                else if (copySource[slot] != static_cast<int64_t>(source) || copyOwner[slot] != static_cast<int64_t>(list))
                {
                    return std::format("copy {} is shared between sources or clusters", target);
                }
            }

            std::vector<uint32_t> table;
            std::vector<uint32_t> locals;
            mr::buildMeshletWindowTable(from, table, locals);
            if (distinctIndexCount(to) != table.size())
            {
                return std::format("index list {} uses {} vertices but the window table has {}", list, distinctIndexCount(to), table.size());
            }

            meshlet::encodedMeshlet encoded;
            const meshlet::encodeResult result = meshlet::encodeMeshlet(to, static_cast<uint32_t>(after.positions.size()), encoded);
            if (result != meshlet::encodeResult::ok)
            {
                return std::format("index list {} does not encode after windowing (result {})", list, static_cast<int>(result));
            }
        }
        for (size_t slot = 0; slot < copyCount; ++slot)
        {
            if (copySource[slot] == UNSET)
            {
                return std::format("appended vertex {} is never referenced", original + slot);
            }
        }
        return std::string();
    }

    std::string lodZeroCoverageViolation(const mr::LodChain& chain, const size_t originalVertexCount, const size_t vertexCount)
    {
        if (chain.levels.empty())
        {
            return "chain has no LOD 0";
        }
        const mr::LodLevel& lodZero = chain.levels.front();
        std::vector<uint8_t> referenced(vertexCount, 0);
        for (size_t i = lodZero.clusterOffset; i < static_cast<size_t>(lodZero.clusterOffset) + lodZero.clusterCount && i < chain.clusters.size(); ++i)
        {
            for (const uint32_t index : chain.clusters[i].indices)
            {
                if (index >= vertexCount)
                {
                    return std::format("LOD 0 references vertex {} of {}", index, vertexCount);
                }
                referenced[index] = 1;
            }
        }
        for (size_t v = 0; v < originalVertexCount && v < vertexCount; ++v)
        {
            if (referenced[v] == 0)
            {
                return std::format("original vertex {} is not referenced by LOD 0", v);
            }
        }
        return std::string();
    }

    size_t copiesOutsideLodZero(const mr::LodChain& chain, const size_t originalVertexCount, const size_t vertexCount)
    {
        std::vector<uint8_t> referenced(vertexCount, 0);
        const mr::LodLevel& lodZero = chain.levels.front();
        for (size_t i = lodZero.clusterOffset; i < static_cast<size_t>(lodZero.clusterOffset) + lodZero.clusterCount && i < chain.clusters.size(); ++i)
        {
            for (const uint32_t index : chain.clusters[i].indices)
            {
                if (index < vertexCount)
                {
                    referenced[index] = 1;
                }
            }
        }
        size_t outside = 0;
        for (size_t v = originalVertexCount; v < vertexCount; ++v)
        {
            outside += referenced[v] == 0 ? 1u : 0u;
        }
        return outside;
    }

    mr::PreparedMesh lineMesh(const uint32_t vertexCount)
    {
        mr::PreparedMesh mesh;
        for (uint32_t i = 0; i < vertexCount; ++i)
        {
            mesh.positions.push_back(mr::Vec3d{ static_cast<double>(i), static_cast<double>(i) * 0.5, -static_cast<double>(i) });
            mesh.normals.push_back(mr::Vec3d{ 0.0, static_cast<double>(i % 3), 1.0 });
        }
        return mesh;
    }

    std::vector<uint32_t> sharedRimFanIndices(const uint32_t centre, const uint32_t triangleCount)
    {
        std::vector<uint32_t> indices;
        for (uint32_t t = 0; t < triangleCount; ++t)
        {
            indices.insert(indices.end(), { centre, centre + t + 1u, centre + t + 2u });
        }
        return indices;
    }

    bool sameOptions(const mr::Options& a, const mr::Options& b)
    {
        return a.input == b.input && a.outDir == b.outDir && a.lod.clusterTriangles == b.lod.clusterTriangles;
    }

    bool isDefaultOptions(const mr::Options& o)
    {
        return sameOptions(o, mr::Options{});
    }

    mr::Options dirtyOptions()
    {
        mr::Options o;
        o.input = "dirty.ply";
        o.outDir = "dirty_dir";
        o.lod.clusterTriangles = 8;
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

    std::string joinArgs(const std::vector<std::string>& args)
    {
        std::string joined;
        for (const std::string& token : args)
        {
            joined += "[" + token + "]";
        }
        return joined;
    }

    int exitCode(const baker::ExitCode code)
    {
        return static_cast<int>(code);
    }

    std::filesystem::path tmpSibling(const std::filesystem::path& path)
    {
        std::filesystem::path tmp = path;
        tmp += ".tmp";
        return tmp;
    }
}

TEST(meshrecon_fuzz_parse_ply_rejects_malformed_inputs_with_empty_out)
{
    const std::string triangleBody = "0 0 0\n1 0 0\n0 1 0\n3 0 1 2\n";
    {
        mr::PlyMesh control;
        std::string error;
        EXPECT_TRUE(mr::parsePly(asciiPly(triangleHeader(3, 1), triangleBody), control, error));
        EXPECT_TRUE(error.empty());
        EXPECT_EQ(control.positions.size(), size_t{ 3 });
        EXPECT_EQ(control.triangles.size(), size_t{ 1 });
    }

    const std::vector<std::pair<std::string, std::string>> bad = {
        { "empty text", std::string() },
        { "only a newline", std::string("\n") },
        { "no ply magic", "plyx\nformat ascii 1.0\n" + triangleHeader(3, 1) + "end_header\n" + triangleBody },
        { "magic not on the first line", "format ascii 1.0\nply\n" + triangleHeader(3, 1) + "end_header\n" + triangleBody },
        { "binary little endian", "ply\nformat binary_little_endian 1.0\n" + triangleHeader(3, 1) + "end_header\n" + triangleBody },
        { "binary big endian", "ply\nformat binary_big_endian 1.0\n" + triangleHeader(3, 1) + "end_header\n" + triangleBody },
        { "ascii 2.0", "ply\nformat ascii 2.0\n" + triangleHeader(3, 1) + "end_header\n" + triangleBody },
        { "missing end_header", "ply\nformat ascii 1.0\n" + triangleHeader(3, 1) },
        { "missing end_header with a body", "ply\nformat ascii 1.0\n" + triangleHeader(3, 1) + triangleBody },
        { "non-numeric vertex count", asciiPly("element vertex abc\n" + XYZ_PROPERTIES + "element face 1\n" + FACE_LIST_PROPERTY, triangleBody) },
        { "negative vertex count", asciiPly("element vertex -3\n" + XYZ_PROPERTIES + "element face 1\n" + FACE_LIST_PROPERTY, triangleBody) },
        { "vertex count 2^32", asciiPly("element vertex 4294967296\n" + XYZ_PROPERTIES + "element face 1\n" + FACE_LIST_PROPERTY, triangleBody) },
        { "vertex count above the limit", asciiPly("element vertex " + std::to_string(mr::MAX_PLY_ELEMENT_COUNT + 1) + "\n" + XYZ_PROPERTIES + "element face 1\n" + FACE_LIST_PROPERTY, triangleBody) },
        { "face count above the limit", asciiPly("element vertex 3\n" + XYZ_PROPERTIES + "element face " + std::to_string(mr::MAX_PLY_ELEMENT_COUNT + 1) + "\n" + FACE_LIST_PROPERTY, triangleBody) },
        { "element line without a count", asciiPly("element vertex\n" + XYZ_PROPERTIES + "element face 1\n" + FACE_LIST_PROPERTY, triangleBody) },
        { "67M vertices declared, no body", asciiPly(triangleHeader(mr::MAX_PLY_ELEMENT_COUNT, 0), std::string()) },
        { "67M faces declared, no face lines", asciiPly(triangleHeader(3, mr::MAX_PLY_ELEMENT_COUNT), "0 0 0\n1 0 0\n0 1 0\n") },
        { "truncated vertex block", asciiPly(triangleHeader(3, 1), "0 0 0\n1 0 0\n") },
        { "truncated face block", asciiPly(triangleHeader(3, 2), triangleBody) },
        { "vertex with two numbers", asciiPly(triangleHeader(3, 1), "0 0 0\n1 0\n0 1 0\n3 0 1 2\n") },
        { "vertex with a word", asciiPly(triangleHeader(3, 1), "0 0 0\n1 0 abc\n0 1 0\n3 0 1 2\n") },
        { "empty vertex line", asciiPly(triangleHeader(3, 1), "0 0 0\n\n0 1 0\n3 0 1 2\n") },
        { "nan coordinate", asciiPly(triangleHeader(3, 1), "0 0 0\n1 nan 0\n0 1 0\n3 0 1 2\n") },
        { "inf coordinate", asciiPly(triangleHeader(3, 1), "0 0 0\n1 0 inf\n0 1 0\n3 0 1 2\n") },
        { "-inf coordinate", asciiPly(triangleHeader(3, 1), "-inf 0 0\n1 0 0\n0 1 0\n3 0 1 2\n") },
        { "1e400 coordinate", asciiPly(triangleHeader(3, 1), "0 0 0\n1e400 0 0\n0 1 0\n3 0 1 2\n") },
        { "-1e400 coordinate", asciiPly(triangleHeader(3, 1), "0 0 0\n0 0 -1e400\n0 1 0\n3 0 1 2\n") },
        { "face with 0 vertices", asciiPly(triangleHeader(3, 1), "0 0 0\n1 0 0\n0 1 0\n0\n") },
        { "face with 1 vertex", asciiPly(triangleHeader(3, 1), "0 0 0\n1 0 0\n0 1 0\n1 0\n") },
        { "face with 2 vertices", asciiPly(triangleHeader(3, 1), "0 0 0\n1 0 0\n0 1 0\n2 0 1\n") },
        { "face with 5 vertices", asciiPly(triangleHeader(3, 1), "0 0 0\n1 0 0\n0 1 0\n5 0 1 2 0 1\n") },
        { "face index == vertex count", asciiPly(triangleHeader(3, 1), "0 0 0\n1 0 0\n0 1 0\n3 0 1 3\n") },
        { "face index UINT32_MAX", asciiPly(triangleHeader(3, 1), "0 0 0\n1 0 0\n0 1 0\n3 0 4294967295 2\n") },
        { "face index 2^32", asciiPly(triangleHeader(3, 1), "0 0 0\n1 0 0\n0 1 0\n3 0 4294967296 2\n") },
        { "negative face index", asciiPly(triangleHeader(3, 1), "0 0 0\n1 0 0\n0 1 0\n3 0 -1 2\n") },
        { "face with fewer indices than its count", asciiPly(triangleHeader(3, 1), "0 0 0\n1 0 0\n0 1 0\n3 0 1\n") },
        { "quad with three indices", asciiPly(triangleHeader(4, 1), "0 0 0\n1 0 0\n1 1 0\n0 1 0\n4 0 1 2\n") },
        { "face line is a word", asciiPly(triangleHeader(3, 1), "0 0 0\n1 0 0\n0 1 0\nabc\n") },
        { "face element before vertex", asciiPly("element face 1\n" + FACE_LIST_PROPERTY + "element vertex 3\n" + XYZ_PROPERTIES, "3 0 1 2\n0 0 0\n1 0 0\n0 1 0\n") },
        { "vertex properties y x z", asciiPly("element vertex 3\nproperty float y\nproperty float x\nproperty float z\nelement face 1\n" + FACE_LIST_PROPERTY, triangleBody) },
        { "vertex properties x y only", asciiPly("element vertex 3\nproperty float x\nproperty float y\nelement face 1\n" + FACE_LIST_PROPERTY, triangleBody) },
        { "vertex property x is a list", asciiPly("element vertex 3\nproperty list uchar float x\nproperty float y\nproperty float z\nelement face 1\n" + FACE_LIST_PROPERTY, triangleBody) },
        { "vertex properties start with confidence", asciiPly("element vertex 3\nproperty float confidence\n" + XYZ_PROPERTIES + "element face 1\n" + FACE_LIST_PROPERTY, "1 0 0 0\n1 1 0 0\n1 0 1 0\n3 0 1 2\n") },
        { "face first property is scalar", asciiPly("element vertex 3\n" + XYZ_PROPERTIES + "element face 1\nproperty int vertex_indices\n", triangleBody) },
        { "missing face element", asciiPly("element vertex 3\n" + XYZ_PROPERTIES, "0 0 0\n1 0 0\n0 1 0\n") },
        { "missing vertex element", asciiPly("element face 1\n" + FACE_LIST_PROPERTY, "3 0 1 2\n") },
        { "property before any element", asciiPly(XYZ_PROPERTIES + triangleHeader(3, 1), triangleBody) },
    };

    for (const auto& [label, text] : bad)
    {
        mr::PlyMesh out = dirtyPlyMesh();
        std::string error = "stale";
        const bool ok = mr::parsePly(text, out, error);
        if (ok)
        {
            RECON_FAIL("parsePly accepted: " + label);
        }
        if (error.empty() || error == "stale")
        {
            RECON_FAIL("parsePly failed without its own error: " + label);
        }
        if (!out.positions.empty() || !out.triangles.empty())
        {
            RECON_FAIL("parsePly left a non-empty mesh on failure: " + label);
        }
    }
}

TEST(meshrecon_invariant_parse_ply_bunny_style_header_crlf_tabs_and_skipped_elements)
{
    const std::string text =
        "ply\r\n"
        "format ascii 1.0\r\n"
        "comment zipper output\r\n"
        "obj_info num_cols 1\r\n"
        "element vertex 4\r\n"
        "property float x\r\n"
        "property float y\r\n"
        "property float z\r\n"
        "property float confidence\r\n"
        "property float intensity\r\n"
        "element material 2\r\n"
        "property uchar red\r\n"
        "element face 3\r\n"
        "property list uchar int vertex_indices\r\n"
        "end_header\r\n"
        "-0.5 1.25 3 0.9 0.1\r\n"
        "  \t2\t-4.5   0.125 1 1\r\n"
        "1e2 2E-3 -0 0.5 0.5\r\n"
        "0 0 7 1 1\r\n"
        "255\r\n"
        "17\r\n"
        "3 0 1 2\r\n"
        "  3\t3 2 1\r\n"
        "3 1 1 3\r\n"
        "this trailing line is ignored\r\n";

    mr::PlyMesh mesh;
    std::string error = "stale";
    if (!mr::parsePly(text, mesh, error))
    {
        RECON_FAIL("parsePly rejected a bunny-style PLY: " + error);
        return;
    }
    EXPECT_TRUE(error.empty());
    const std::vector<mr::Vec3d> expectedPositions = {
        { -0.5, 1.25, 3.0 },
        { 2.0, -4.5, 0.125 },
        { 100.0, 0.002, 0.0 },
        { 0.0, 0.0, 7.0 },
    };
    EXPECT_TRUE(samePositions(mesh.positions, expectedPositions));
    const std::vector<mr::Triangle> expectedTriangles = { { 0, 1, 2 }, { 3, 2, 1 }, { 1, 1, 3 } };
    EXPECT_TRUE(sameTriangles(mesh.triangles, expectedTriangles));

    mr::PlyMesh again = dirtyPlyMesh();
    std::string againError = "stale";
    EXPECT_TRUE(mr::parsePly(text, again, againError));
    EXPECT_TRUE(againError.empty());
    EXPECT_TRUE(samePositions(again.positions, mesh.positions) && sameTriangles(again.triangles, mesh.triangles));

    mr::PlyMesh noFaces;
    EXPECT_TRUE(mr::parsePly(asciiPly(triangleHeader(2, 0), "1 2 3\n4 5 6\n"), noFaces, error));
    EXPECT_EQ(noFaces.positions.size(), size_t{ 2 });
    EXPECT_TRUE(noFaces.triangles.empty());

    mr::PlyMesh atLimit;
    EXPECT_FALSE(mr::parsePly(asciiPly(triangleHeader(mr::MAX_PLY_ELEMENT_COUNT, 0), "1 2 3\n"), atLimit, error));
    EXPECT_FALSE(error.empty());
}

TEST(meshrecon_invariant_parse_ply_quad_splits_on_the_shorter_diagonal)
{
    const std::string header = triangleHeader(4, 1);
    {
        mr::PlyMesh mesh;
        std::string error;
        EXPECT_TRUE(mr::parsePly(asciiPly(header, "0 0 0\n4 0 0\n4 1 0\n0 3 0\n4 0 1 2 3\n"), mesh, error));
        const std::vector<mr::Triangle> expected = { { 0, 1, 2 }, { 0, 2, 3 } };
        EXPECT_TRUE(sameTriangles(mesh.triangles, expected));
    }
    {
        mr::PlyMesh mesh;
        std::string error;
        EXPECT_TRUE(mr::parsePly(asciiPly(header, "0 0 0\n1 0 0\n9 9 0\n0 1 0\n4 0 1 2 3\n"), mesh, error));
        const std::vector<mr::Triangle> expected = { { 0, 1, 3 }, { 1, 2, 3 } };
        EXPECT_TRUE(sameTriangles(mesh.triangles, expected));
    }
    {
        mr::PlyMesh mesh;
        std::string error;
        EXPECT_TRUE(mr::parsePly(asciiPly(header, "0 0 0\n1 0 0\n1 1 0\n0 1 0\n4 0 1 2 3\n"), mesh, error));
        const std::vector<mr::Triangle> expected = { { 0, 1, 3 }, { 1, 2, 3 } };
        EXPECT_TRUE(sameTriangles(mesh.triangles, expected));
    }

    const auto property = [] {
        const int vertexCount = *rc::gen::inRange(4, 9);
        std::vector<mr::Vec3d> positions;
        for (int i = 0; i < vertexCount; ++i)
        {
            positions.push_back(mr::Vec3d{ static_cast<double>(*rc::gen::inRange(-64, 65)), static_cast<double>(*rc::gen::inRange(-64, 65)), static_cast<double>(*rc::gen::inRange(-64, 65)) });
        }
        std::vector<uint32_t> order(static_cast<size_t>(vertexCount));
        for (size_t i = 0; i < order.size(); ++i)
        {
            order[i] = static_cast<uint32_t>(i);
        }
        shuffleWithRc(order);
        const uint32_t q[4] = { order[0], order[1], order[2], order[3] };

        std::string text = "ply\nformat ascii 1.0\n" + triangleHeader(static_cast<uint32_t>(vertexCount), 1) + "end_header\n";
        for (const mr::Vec3d& p : positions)
        {
            text += std::format("{:.17g} {:.17g} {:.17g}\n", p.x, p.y, p.z);
        }
        text += std::format("4 {} {} {} {}\n", q[0], q[1], q[2], q[3]);

        mr::PlyMesh mesh;
        std::string error;
        RC_ASSERT(mr::parsePly(text, mesh, error));
        RC_ASSERT(mesh.triangles.size() == size_t{ 2 });

        const auto squared = [&](const uint32_t a, const uint32_t b) {
            const double dx = positions[a].x - positions[b].x;
            const double dy = positions[a].y - positions[b].y;
            const double dz = positions[a].z - positions[b].z;
            return dx * dx + dy * dy + dz * dz;
        };
        const bool d02IsLess = squared(q[0], q[2]) < squared(q[1], q[3]);
        const mr::Triangle first{ q[0], q[1], d02IsLess ? q[2] : q[3] };
        const mr::Triangle second{ d02IsLess ? q[0] : q[1], q[2], q[3] };
        RC_ASSERT(sameTriangle(mesh.triangles[0], first));
        RC_ASSERT(sameTriangle(mesh.triangles[1], second));

        std::set<uint32_t> covered;
        for (const mr::Triangle& t : mesh.triangles)
        {
            covered.insert(t.i0);
            covered.insert(t.i1);
            covered.insert(t.i2);
        }
        const std::set<uint32_t> quadIndices{ q[0], q[1], q[2], q[3] };
        RC_ASSERT(covered == quadIndices);

        const std::set<uint32_t> a{ mesh.triangles[0].i0, mesh.triangles[0].i1, mesh.triangles[0].i2 };
        const std::set<uint32_t> b{ mesh.triangles[1].i0, mesh.triangles[1].i1, mesh.triangles[1].i2 };
        std::vector<uint32_t> shared;
        std::set_intersection(a.begin(), a.end(), b.begin(), b.end(), std::back_inserter(shared));
        RC_ASSERT(shared.size() == size_t{ 2 });
        const double sharedLength = squared(shared[0], shared[1]);
        RC_ASSERT(sharedLength <= (std::max)(squared(q[0], q[2]), squared(q[1], q[3])));
        RC_ASSERT(sharedLength == (std::min)(squared(q[0], q[2]), squared(q[1], q[3])) || squared(q[0], q[2]) == squared(q[1], q[3]));
    };
    EXPECT_PROPERTY("a quad face splits into 2 triangles covering its 4 indices, sharing the shorter diagonal (p1-p3 on ties)", property);
}

TEST(meshrecon_roundtrip_property_ply_text_from_a_mesh_parses_back_exactly)
{
    const auto property = [] {
        const int vertexCount = *rc::gen::inRange(1, 41);
        std::vector<mr::Vec3d> positions;
        for (int i = 0; i < vertexCount; ++i)
        {
            double c[3] = {};
            for (double& value : c)
            {
                const int mantissa = *rc::gen::inRange(-(1 << 30), (1 << 30));
                const int exponent = *rc::gen::inRange(-60, 61);
                value = std::ldexp(static_cast<double>(mantissa), exponent);
            }
            positions.push_back(mr::Vec3d{ c[0], c[1], c[2] });
        }
        const int triangleCount = *rc::gen::inRange(0, 61);
        std::vector<mr::Triangle> triangles;
        for (int i = 0; i < triangleCount; ++i)
        {
            triangles.push_back(mr::Triangle{ static_cast<uint32_t>(*rc::gen::inRange(0, vertexCount)), static_cast<uint32_t>(*rc::gen::inRange(0, vertexCount)), static_cast<uint32_t>(*rc::gen::inRange(0, vertexCount)) });
        }

        const char* const separators[] = { " ", "\t", "  ", " \t " };
        const char* const newlines[] = { "\n", "\r\n" };
        const std::string sep = separators[*rc::gen::inRange(0, 4)];
        const std::string nl = newlines[*rc::gen::inRange(0, 2)];
        std::string text = "ply" + nl + "format ascii 1.0" + nl + "element vertex " + std::to_string(positions.size()) + nl + "property double x" + nl + "property double y" + nl + "property double z" + nl + "element face " + std::to_string(triangles.size()) + nl + "property list uchar uint vertex_indices" + nl + "end_header" + nl;
        for (const mr::Vec3d& p : positions)
        {
            text += std::format("{:.17g}", p.x) + sep + std::format("{:.17g}", p.y) + sep + std::format("{:.17g}", p.z) + nl;
        }
        for (const mr::Triangle& t : triangles)
        {
            text += "3" + sep + std::to_string(t.i0) + sep + std::to_string(t.i1) + sep + std::to_string(t.i2) + nl;
        }

        mr::PlyMesh mesh = dirtyPlyMesh();
        std::string error = "stale";
        RC_ASSERT(mr::parsePly(text, mesh, error));
        RC_ASSERT(error.empty());
        RC_ASSERT(samePositions(mesh.positions, positions));
        RC_ASSERT(sameTriangles(mesh.triangles, triangles));
    };
    EXPECT_PROPERTY("PLY text generated from an arbitrary triangle mesh (%.17g coordinates, mixed blanks and CRLF) parses back to the same positions and triangles", property);
}

TEST(meshrecon_invariant_property_compact_unused_vertices_keeps_geometry_and_order_and_is_idempotent)
{
    const auto property = [] {
        const int vertexCount = *rc::gen::inRange(1, 41);
        mr::PlyMesh mesh;
        for (int i = 0; i < vertexCount; ++i)
        {
            mesh.positions.push_back(mr::Vec3d{ static_cast<double>(i), -2.0 * static_cast<double>(i) + 0.5, static_cast<double>(*rc::gen::inRange(-100, 101)) });
        }
        const int triangleCount = *rc::gen::inRange(0, 41);
        for (int i = 0; i < triangleCount; ++i)
        {
            mesh.triangles.push_back(mr::Triangle{ static_cast<uint32_t>(*rc::gen::inRange(0, vertexCount)), static_cast<uint32_t>(*rc::gen::inRange(0, vertexCount)), static_cast<uint32_t>(*rc::gen::inRange(0, vertexCount)) });
        }

        std::vector<uint8_t> used(mesh.positions.size(), 0);
        std::vector<mr::Vec3d> trianglePositions;
        for (const mr::Triangle& t : mesh.triangles)
        {
            for (const uint32_t index : { t.i0, t.i1, t.i2 })
            {
                used[index] = 1;
                trianglePositions.push_back(mesh.positions[index]);
            }
        }
        std::vector<mr::Vec3d> expectedKept;
        for (size_t i = 0; i < mesh.positions.size(); ++i)
        {
            if (used[i] != 0)
            {
                expectedKept.push_back(mesh.positions[i]);
            }
        }

        std::string error = "stale";
        RC_ASSERT(mr::compactUnusedVertices(mesh, error));
        RC_ASSERT(error.empty());
        RC_ASSERT(mesh.triangles.size() == static_cast<size_t>(triangleCount));
        RC_ASSERT(samePositions(mesh.positions, expectedKept));

        std::vector<uint8_t> referenced(mesh.positions.size(), 0);
        size_t k = 0;
        for (const mr::Triangle& t : mesh.triangles)
        {
            for (const uint32_t index : { t.i0, t.i1, t.i2 })
            {
                RC_ASSERT(index < mesh.positions.size());
                referenced[index] = 1;
                RC_ASSERT(sameVec(mesh.positions[index], trianglePositions[k]));
                ++k;
            }
        }
        RC_ASSERT(std::all_of(referenced.begin(), referenced.end(), [](const uint8_t flag) { return flag != 0; }));

        const mr::PlyMesh once = mesh;
        std::string againError = "stale";
        RC_ASSERT(mr::compactUnusedVertices(mesh, againError));
        RC_ASSERT(againError.empty());
        RC_ASSERT(samePositions(mesh.positions, once.positions));
        RC_ASSERT(sameTriangles(mesh.triangles, once.triangles));
    };
    EXPECT_PROPERTY("compactUnusedVertices keeps exactly the referenced vertices in original order, keeps every triangle's positions, references every vertex, and is a no-op the second time", property);
}

TEST(meshrecon_fuzz_compact_unused_vertices_rejects_out_of_range_indices)
{
    const std::vector<mr::Triangle> badTriangles = {
        { 0, 1, 3 },
        { 3, 0, 1 },
        { 0, 4294967295u, 1 },
        { 0, 1, 2147483648u },
    };
    for (const mr::Triangle& bad : badTriangles)
    {
        mr::PlyMesh mesh;
        mesh.positions = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 } };
        mesh.triangles = { { 0, 1, 2 }, bad };
        std::string error;
        EXPECT_FALSE(mr::compactUnusedVertices(mesh, error));
        EXPECT_FALSE(error.empty());
    }
    {
        mr::PlyMesh empty;
        std::string error;
        EXPECT_TRUE(mr::compactUnusedVertices(empty, error));
        EXPECT_TRUE(empty.positions.empty() && empty.triangles.empty());
    }
    {
        mr::PlyMesh noTriangles;
        noTriangles.positions = { { 1, 2, 3 }, { 4, 5, 6 } };
        std::string error;
        EXPECT_TRUE(mr::compactUnusedVertices(noTriangles, error));
        EXPECT_TRUE(noTriangles.positions.empty());
    }
}

TEST(meshrecon_metamorphic_property_centering_is_translation_invariant_symmetric_and_idempotent)
{
    const auto property = [] {
        const int count = *rc::gen::inRange(1, 31);
        std::vector<mr::Vec3d> original;
        for (int i = 0; i < count; ++i)
        {
            original.push_back(mr::Vec3d{ static_cast<double>(*rc::gen::inRange(-8000, 8001)) / 8.0, static_cast<double>(*rc::gen::inRange(-8000, 8001)) / 8.0, static_cast<double>(*rc::gen::inRange(-8000, 8001)) / 8.0 });
        }
        std::vector<mr::Vec3d> shifted = original;
        for (mr::Vec3d& p : shifted)
        {
            p.x += 100.0;
            p.y -= 7.0;
            p.z += 3.0;
        }

        std::vector<mr::Vec3d> a = original;
        std::vector<mr::Vec3d> b = shifted;
        const mr::Vec3d lengthA = mr::centerOnBoundsMidpoint(a);
        const mr::Vec3d lengthB = mr::centerOnBoundsMidpoint(b);
        const double tolerance = 1.0e-9 * 1100.0;
        RC_ASSERT(closeVec(lengthA, lengthB, tolerance));
        RC_ASSERT(a.size() == original.size() && b.size() == original.size());
        for (size_t i = 0; i < a.size(); ++i)
        {
            RC_ASSERT(closeVec(a[i], b[i], tolerance));
        }

        mr::Vec3d mins{ DBL_MAX, DBL_MAX, DBL_MAX };
        mr::Vec3d maxs{ -DBL_MAX, -DBL_MAX, -DBL_MAX };
        mr::Vec3d originalMins{ DBL_MAX, DBL_MAX, DBL_MAX };
        mr::Vec3d originalMaxs{ -DBL_MAX, -DBL_MAX, -DBL_MAX };
        for (size_t i = 0; i < a.size(); ++i)
        {
            mins = mr::Vec3d{ (std::min)(mins.x, a[i].x), (std::min)(mins.y, a[i].y), (std::min)(mins.z, a[i].z) };
            maxs = mr::Vec3d{ (std::max)(maxs.x, a[i].x), (std::max)(maxs.y, a[i].y), (std::max)(maxs.z, a[i].z) };
            originalMins = mr::Vec3d{ (std::min)(originalMins.x, original[i].x), (std::min)(originalMins.y, original[i].y), (std::min)(originalMins.z, original[i].z) };
            originalMaxs = mr::Vec3d{ (std::max)(originalMaxs.x, original[i].x), (std::max)(originalMaxs.y, original[i].y), (std::max)(originalMaxs.z, original[i].z) };
            RC_ASSERT(closeVec(mr::Vec3d{ original[i].x - a[i].x, original[i].y - a[i].y, original[i].z - a[i].z }, mr::Vec3d{ original[0].x - a[0].x, original[0].y - a[0].y, original[0].z - a[0].z }, tolerance));
        }
        RC_ASSERT(closeVec(mins, mr::Vec3d{ -maxs.x, -maxs.y, -maxs.z }, tolerance));
        RC_ASSERT(closeVec(lengthA, mr::Vec3d{ originalMaxs.x - originalMins.x, originalMaxs.y - originalMins.y, originalMaxs.z - originalMins.z }, tolerance));
        RC_ASSERT(lengthA.x >= 0.0 && lengthA.y >= 0.0 && lengthA.z >= 0.0);

        std::vector<mr::Vec3d> again = a;
        const mr::Vec3d lengthAgain = mr::centerOnBoundsMidpoint(again);
        RC_ASSERT(closeVec(lengthAgain, lengthA, tolerance));
        for (size_t i = 0; i < a.size(); ++i)
        {
            RC_ASSERT(closeVec(again[i], a[i], tolerance));
        }
    };
    EXPECT_PROPERTY("centerOnBoundsMidpoint: translating the input gives the same lengths and centered positions; the result is a pure translation with symmetric bounds; re-centering changes nothing", property);
}

TEST(meshrecon_fuzz_centering_empty_and_single_point)
{
    std::vector<mr::Vec3d> empty;
    EXPECT_TRUE(sameVec(mr::centerOnBoundsMidpoint(empty), mr::Vec3d{ 0.0, 0.0, 0.0 }));
    EXPECT_TRUE(empty.empty());

    std::vector<mr::Vec3d> single = { { 12.5, -3.0, 1.0e6 } };
    EXPECT_TRUE(sameVec(mr::centerOnBoundsMidpoint(single), mr::Vec3d{ 0.0, 0.0, 0.0 }));
    EXPECT_EQ(single.size(), size_t{ 1 });
    EXPECT_TRUE(sameVec(single[0], mr::Vec3d{ 0.0, 0.0, 0.0 }));
}

TEST(meshrecon_fuzz_normals_degenerate_triangles_give_no_nan)
{
    const std::vector<mr::Vec3d> positions = {
        { 0.0, 0.0, 0.0 },
        { 1.0, 0.0, 0.0 },
        { 0.0, 1.0, 0.0 },
        { 0.0, 0.0, 0.0 },
        { 2.0, 0.0, 0.0 },
        { 5.0, 5.0, 5.0 },
    };
    const std::vector<mr::Triangle> degenerate = {
        { 0, 0, 1 },
        { 1, 0, 0 },
        { 2, 2, 2 },
        { 0, 3, 1 },
        { 3, 0, 2 },
        { 0, 1, 4 },
    };
    const std::vector<mr::Vec3d> allDegenerate = mr::computeVertexNormals(positions, degenerate);
    EXPECT_EQ(allDegenerate.size(), positions.size());
    for (const mr::Vec3d& n : allDegenerate)
    {
        EXPECT_TRUE(finiteVec(n));
        EXPECT_TRUE(sameVec(n, mr::Vec3d{ 0.0, 0.0, 0.0 }));
    }

    std::vector<mr::Triangle> mixed = degenerate;
    mixed.push_back(mr::Triangle{ 0, 1, 2 });
    const std::vector<mr::Vec3d> withOne = mr::computeVertexNormals(positions, mixed);
    EXPECT_EQ(withOne.size(), positions.size());
    for (const mr::Vec3d& n : withOne)
    {
        EXPECT_TRUE(finiteVec(n));
    }
    EXPECT_TRUE(sameVec(withOne[2], mr::Vec3d{ 0.0, 0.0, 1.0 }));
    EXPECT_TRUE(sameVec(withOne[5], mr::Vec3d{ 0.0, 0.0, 0.0 }));

    const std::vector<mr::Vec3d> outOfRange = mr::computeVertexNormals(positions, { mr::Triangle{ 0, 1, 99 }, mr::Triangle{ 4294967295u, 0, 1 } });
    EXPECT_EQ(outOfRange.size(), positions.size());
    for (const mr::Vec3d& n : outOfRange)
    {
        EXPECT_TRUE(sameVec(n, mr::Vec3d{ 0.0, 0.0, 0.0 }));
    }

    EXPECT_TRUE(mr::computeVertexNormals({}, {}).empty());
    const std::vector<mr::Vec3d> noTriangles = mr::computeVertexNormals(positions, {});
    EXPECT_EQ(noTriangles.size(), positions.size());
    for (const mr::Vec3d& n : noTriangles)
    {
        EXPECT_TRUE(sameVec(n, mr::Vec3d{ 0.0, 0.0, 0.0 }));
    }

    const std::vector<mr::Vec3d> huge = { { 1.0e300, 0.0, 0.0 }, { -1.0e300, 0.0, 0.0 }, { 0.0, 1.0e300, 0.0 } };
    for (const mr::Vec3d& n : mr::computeVertexNormals(huge, { mr::Triangle{ 0, 1, 2 } }))
    {
        EXPECT_TRUE(finiteVec(n));
    }
}

TEST(meshrecon_commutativity_property_normals_ignore_triangle_order_scale_and_translation)
{
    const auto property = [] {
        const int vertexCount = *rc::gen::inRange(3, 31);
        std::vector<mr::Vec3d> positions;
        for (int i = 0; i < vertexCount; ++i)
        {
            positions.push_back(mr::Vec3d{ static_cast<double>(*rc::gen::inRange(-50, 51)), static_cast<double>(*rc::gen::inRange(-50, 51)), static_cast<double>(*rc::gen::inRange(-50, 51)) });
        }
        const int triangleCount = *rc::gen::inRange(1, 41);
        std::vector<mr::Triangle> triangles;
        for (int i = 0; i < triangleCount; ++i)
        {
            triangles.push_back(mr::Triangle{ static_cast<uint32_t>(*rc::gen::inRange(0, vertexCount)), static_cast<uint32_t>(*rc::gen::inRange(0, vertexCount)), static_cast<uint32_t>(*rc::gen::inRange(0, vertexCount)) });
        }

        const std::vector<mr::Vec3d> base = mr::computeVertexNormals(positions, triangles);
        RC_ASSERT(base.size() == positions.size());
        for (const mr::Vec3d& n : base)
        {
            RC_ASSERT(finiteVec(n));
            RC_ASSERT(n.x * n.x + n.y * n.y + n.z * n.z <= 1.0 + 1.0e-9);
        }

        std::vector<mr::Triangle> shuffled = triangles;
        shuffleWithRc(shuffled);
        const std::vector<mr::Vec3d> permuted = mr::computeVertexNormals(positions, shuffled);
        RC_ASSERT(permuted.size() == base.size());
        for (size_t i = 0; i < base.size(); ++i)
        {
            RC_ASSERT(closeVec(permuted[i], base[i], 1.0e-12));
        }

        const double scales[] = { 0.5, 2.0, 3.0, 1000.0, 1.0e-3 };
        const double scale = scales[*rc::gen::inRange(0, 5)];
        std::vector<mr::Vec3d> scaledPositions = positions;
        for (mr::Vec3d& p : scaledPositions)
        {
            p = mr::Vec3d{ p.x * scale, p.y * scale, p.z * scale };
        }
        const std::vector<mr::Vec3d> scaled = mr::computeVertexNormals(scaledPositions, triangles);
        RC_ASSERT(scaled.size() == base.size());
        for (size_t i = 0; i < base.size(); ++i)
        {
            RC_ASSERT(closeVec(scaled[i], base[i], 1.0e-12));
        }

        std::vector<mr::Vec3d> movedPositions = positions;
        const mr::Vec3d offset{ static_cast<double>(*rc::gen::inRange(-1000, 1001)), static_cast<double>(*rc::gen::inRange(-1000, 1001)), static_cast<double>(*rc::gen::inRange(-1000, 1001)) };
        for (mr::Vec3d& p : movedPositions)
        {
            p = mr::Vec3d{ p.x + offset.x, p.y + offset.y, p.z + offset.z };
        }
        const std::vector<mr::Vec3d> moved = mr::computeVertexNormals(movedPositions, triangles);
        for (size_t i = 0; i < base.size(); ++i)
        {
            RC_ASSERT(closeVec(moved[i], base[i], 1.0e-12));
        }
    };
    EXPECT_PROPERTY("computeVertexNormals: output sized like positions, finite, |n| <= 1; permuting triangles, uniform scaling and translating keep the normals within 1e-12", property);
}

TEST(meshrecon_fuzz_prepare_mesh_rejects_empty_out_of_range_and_overflow)
{
    const auto expectRejected = [](const std::string& label, const mr::PlyMesh& mesh)
    {
        mr::PreparedMesh out;
        out.positions.push_back(mr::Vec3d{ 1.0, 1.0, 1.0 });
        out.normals.push_back(mr::Vec3d{ 1.0, 1.0, 1.0 });
        std::string error = "stale";
        if (mr::prepareMesh(mesh, out, error))
        {
            RECON_FAIL("prepareMesh accepted: " + label);
        }
        if (error.empty() || error == "stale")
        {
            RECON_FAIL("prepareMesh failed without its own error: " + label);
        }
        if (!out.positions.empty() || !out.normals.empty() || !out.triangles.empty())
        {
            RECON_FAIL("prepareMesh left a non-empty output on failure: " + label);
        }
    };

    expectRejected("empty mesh", mr::PlyMesh{});
    {
        mr::PlyMesh noTriangles;
        noTriangles.positions = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 } };
        expectRejected("vertices but no triangles", noTriangles);
    }
    {
        mr::PlyMesh outOfRange;
        outOfRange.positions = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 } };
        outOfRange.triangles = { { 0, 1, 3 } };
        expectRejected("triangle index == vertex count", outOfRange);
    }
    {
        mr::PlyMesh overflow;
        overflow.positions = { { 1.7e308, 0, 0 }, { 1.75e308, 0, 0 }, { 1.7e308, 1, 0 } };
        overflow.triangles = { { 0, 1, 2 } };
        expectRejected("max + min overflows to infinity", overflow);
    }
    {
        mr::PlyMesh wide;
        wide.positions = { { -1.7e308, 0, 0 }, { 1.7e308, 0, 0 }, { 0, 1, 0 } };
        wide.triangles = { { 0, 1, 2 } };
        mr::PreparedMesh out;
        std::string error;
        const bool ok = mr::prepareMesh(wide, out, error);
        if (ok)
        {
            EXPECT_TRUE(std::all_of(out.positions.begin(), out.positions.end(), finiteVec));
            EXPECT_TRUE(std::all_of(out.normals.begin(), out.normals.end(), finiteVec));
            EXPECT_TRUE(finiteVec(out.extentLength));
        }
        else
        {
            EXPECT_FALSE(error.empty());
        }
    }
}

TEST(meshrecon_invariant_property_prepare_mesh_sizes_agree_values_finite_and_centered)
{
    const auto property = [] {
        const int vertexCount = *rc::gen::inRange(3, 41);
        mr::PlyMesh mesh;
        for (int i = 0; i < vertexCount; ++i)
        {
            mesh.positions.push_back(mr::Vec3d{ static_cast<double>(*rc::gen::inRange(-5000, 5001)) / 4.0, static_cast<double>(*rc::gen::inRange(-5000, 5001)) / 4.0, static_cast<double>(*rc::gen::inRange(-5000, 5001)) / 4.0 });
        }
        const int triangleCount = *rc::gen::inRange(1, 41);
        for (int i = 0; i < triangleCount; ++i)
        {
            mesh.triangles.push_back(mr::Triangle{ static_cast<uint32_t>(*rc::gen::inRange(0, vertexCount)), static_cast<uint32_t>(*rc::gen::inRange(0, vertexCount)), static_cast<uint32_t>(*rc::gen::inRange(0, vertexCount)) });
        }

        mr::PreparedMesh out;
        std::string error = "stale";
        RC_ASSERT(mr::prepareMesh(mesh, out, error));
        RC_ASSERT(error.empty());
        RC_ASSERT(out.positions.size() == out.normals.size());
        RC_ASSERT(out.triangles.size() == mesh.triangles.size());
        RC_ASSERT(!out.positions.empty() && out.positions.size() <= mesh.positions.size());
        RC_ASSERT(std::all_of(out.positions.begin(), out.positions.end(), finiteVec));
        RC_ASSERT(std::all_of(out.normals.begin(), out.normals.end(), finiteVec));
        RC_ASSERT(finiteVec(out.extentLength));

        std::vector<uint8_t> referenced(out.positions.size(), 0);
        for (const mr::Triangle& t : out.triangles)
        {
            RC_ASSERT(t.i0 < out.positions.size() && t.i1 < out.positions.size() && t.i2 < out.positions.size());
            referenced[t.i0] = 1;
            referenced[t.i1] = 1;
            referenced[t.i2] = 1;
        }
        RC_ASSERT(std::all_of(referenced.begin(), referenced.end(), [](const uint8_t flag) { return flag != 0; }));

        double mins[3] = { DBL_MAX, DBL_MAX, DBL_MAX };
        double maxs[3] = { -DBL_MAX, -DBL_MAX, -DBL_MAX };
        for (const mr::Vec3d& p : out.positions)
        {
            const double c[3] = { p.x, p.y, p.z };
            for (size_t a = 0; a < 3; ++a)
            {
                mins[a] = (std::min)(mins[a], c[a]);
                maxs[a] = (std::max)(maxs[a], c[a]);
            }
        }
        const double lengths[3] = { out.extentLength.x, out.extentLength.y, out.extentLength.z };
        for (size_t a = 0; a < 3; ++a)
        {
            RC_ASSERT(std::abs(mins[a] + maxs[a]) <= 1.0e-9);
            RC_ASSERT(std::abs((maxs[a] - mins[a]) - lengths[a]) <= 1.0e-9);
        }

        mr::PreparedMesh again;
        std::string againError;
        RC_ASSERT(mr::prepareMesh(mesh, again, againError));
        RC_ASSERT(samePositions(again.positions, out.positions) && samePositions(again.normals, out.normals) && sameTriangles(again.triangles, out.triangles) && sameVec(again.extentLength, out.extentLength));
    };
    EXPECT_PROPERTY("prepareMesh: positions and normals sizes agree, everything finite, every vertex referenced, bounds centered with extentLength == max - min, repeatable", property);
}

TEST(meshrecon_fuzz_lod_params_boundaries)
{
    const auto valid = [](const uint32_t clusterTriangles) {
        mr::LodBuildParams params;
        params.clusterTriangles = clusterTriangles;
        std::string error = "stale";
        const bool ok = mr::validateLodBuildParams(params, error);
        if (ok && !error.empty())
        {
            RECON_FAIL(std::format("validateLodBuildParams({}) passed but left an error", clusterTriangles));
        }
        if (!ok && (error.empty() || error == "stale"))
        {
            RECON_FAIL(std::format("validateLodBuildParams({}) failed without its own error", clusterTriangles));
        }
        return ok;
    };

    const uint32_t uintMax = (std::numeric_limits<uint32_t>::max)();
    EXPECT_TRUE(valid(mr::DEFAULT_CLUSTER_TRIANGLES));
    EXPECT_EQ(mr::DEFAULT_CLUSTER_TRIANGLES, 64u);
    EXPECT_EQ(mr::LodBuildParams{}.clusterTriangles, mr::DEFAULT_CLUSTER_TRIANGLES);
    for (const uint32_t t : { 0u, 1u, 2u, 3u, 5u, 62u, 63u, 65u, 66u, 68u, 128u, 256u, 0x80000000u, uintMax - 3u, uintMax })
    {
        if (valid(t))
        {
            RECON_FAIL(std::format("cluster size {} accepted", t));
        }
    }
    for (uint32_t t = 0; t <= 300; ++t)
    {
        const bool expected = t >= 4 && t <= 64 && t % 4 == 0;
        if (valid(t) != expected)
        {
            RECON_FAIL(std::format("cluster size {} validity is wrong", t));
        }
    }
    EXPECT_TRUE(valid(4));
    EXPECT_TRUE(valid(64));
    EXPECT_FALSE(valid(0));
    EXPECT_FALSE(valid(uintMax));
    EXPECT_FALSE(valid(3));
}

TEST(meshrecon_invariant_meshlet_vertex_limit)
{
    EXPECT_EQ(mr::meshletVertexLimit(64), 192u);
    EXPECT_EQ(mr::meshletVertexLimit(4), 12u);
    EXPECT_EQ(mr::meshletVertexLimit(85), 255u);
    EXPECT_EQ(mr::meshletVertexLimit(86), 255u);
    EXPECT_EQ(mr::meshletVertexLimit((std::numeric_limits<uint32_t>::max)()), 255u);
    EXPECT_EQ(mr::meshletVertexLimit(0x80000000u), 255u);
    EXPECT_EQ(mr::meshletVertexLimit(0x55555556u), 255u);
    for (uint32_t t = mr::MIN_CLUSTER_TRIANGLES; t <= mr::MAX_CLUSTER_TRIANGLES; t += mr::CLUSTER_TRIANGLE_MULTIPLE)
    {
        const uint32_t limit = mr::meshletVertexLimit(t);
        EXPECT_TRUE(limit <= mr::MESHLET_VERTEX_LIMIT);
        EXPECT_EQ(limit, 3u * t);
        EXPECT_EQ(mr::meshletVertexLimit(t), limit);
    }
    for (uint32_t t = 0; t < 200; ++t)
    {
        EXPECT_EQ(mr::meshletVertexLimit(t), (std::min)(3u * t, 255u));
    }
}

TEST(meshrecon_fuzz_build_lod_chain_rejects_bad_input_and_resets_out)
{
    BuildInput grid;
    std::string prepError;
    if (!prepareInput(gridMesh(2, 2, 1.0, 0), grid, prepError))
    {
        RECON_FAIL("cannot prepare a 2x2 grid: " + prepError);
        return;
    }
    const uint32_t vertexCount = static_cast<uint32_t>(grid.vertices.size());
    const uint32_t uintMax = (std::numeric_limits<uint32_t>::max)();
    mr::LodBuildParams defaults;

    struct BadCase
    {
        std::string label;
        std::vector<mr::ClusterVertex> vertices;
        std::vector<uint32_t> indices;
        mr::LodBuildParams params;
    };
    const auto withParams = [](const uint32_t clusterTriangles) {
        mr::LodBuildParams p;
        p.clusterTriangles = clusterTriangles;
        return p;
    };
    const std::vector<BadCase> cases = {
        { "no vertices", {}, grid.indices, defaults },
        { "no indices", grid.vertices, {}, defaults },
        { "no vertices and no indices", {}, {}, defaults },
        { "index count 4", grid.vertices, { 0, 1, 2, 0 }, defaults },
        { "index count 1", grid.vertices, { 0 }, defaults },
        { "index count 2", grid.vertices, { 0, 1 }, defaults },
        { "index == vertex count", grid.vertices, { 0, 1, vertexCount }, defaults },
        { "index UINT32_MAX", grid.vertices, { 0, uintMax, 1 }, defaults },
        { "out of range index at the end", grid.vertices, [&] { std::vector<uint32_t> v = grid.indices; v.back() = vertexCount + 7; return v; }(), defaults },
        { "cluster size 0", grid.vertices, grid.indices, withParams(0) },
        { "cluster size 3", grid.vertices, grid.indices, withParams(3) },
        { "cluster size 66", grid.vertices, grid.indices, withParams(66) },
        { "cluster size 68", grid.vertices, grid.indices, withParams(68) },
        { "cluster size UINT32_MAX", grid.vertices, grid.indices, withParams(uintMax) },
        { "invalid params and no vertices", {}, {}, withParams(0) },
    };
    for (const BadCase& bad : cases)
    {
        mr::LodChain out = dirtyChain();
        std::string error = "stale";
        if (mr::buildLodChain(bad.vertices, bad.indices, bad.params, out, error))
        {
            RECON_FAIL("buildLodChain accepted: " + bad.label);
        }
        if (error.empty() || error == "stale")
        {
            RECON_FAIL("buildLodChain failed without its own error: " + bad.label);
        }
        if (!isEmptyChain(out))
        {
            RECON_FAIL("buildLodChain left a non-empty chain on failure: " + bad.label);
        }
    }
}

TEST(meshrecon_fuzz_build_lod_chain_single_triangle_gives_one_level_one_cluster)
{
    const std::vector<mr::ClusterVertex> vertices = {
        { 0.f, 0.f, 0.f, 0.f, 0.f, 1.f },
        { 1.f, 0.f, 0.f, 0.f, 0.f, 1.f },
        { 0.f, 1.f, 0.f, 0.f, 0.f, 1.f },
    };
    const std::vector<uint32_t> indices = { 0, 1, 2 };
    for (uint32_t t = mr::MIN_CLUSTER_TRIANGLES; t <= mr::MAX_CLUSTER_TRIANGLES; t += mr::CLUSTER_TRIANGLE_MULTIPLE)
    {
        mr::LodBuildParams params;
        params.clusterTriangles = t;
        mr::LodChain chain = dirtyChain();
        std::string error = "stale";
        if (!mr::buildLodChain(vertices, indices, params, chain, error))
        {
            RECON_FAIL(std::format("single triangle rejected at cluster size {}: {}", t, error));
            continue;
        }
        EXPECT_TRUE(error.empty());
        EXPECT_EQ(chain.levels.size(), size_t{ 1 });
        EXPECT_EQ(chain.clusters.size(), size_t{ 1 });
        if (chain.levels.size() != 1 || chain.clusters.size() != 1)
        {
            continue;
        }
        EXPECT_TRUE(sameLevel(chain.levels[0], mr::LodLevel{ 1, 3, 0 }));
        std::vector<uint32_t> sorted = chain.clusters[0].indices;
        std::sort(sorted.begin(), sorted.end());
        EXPECT_TRUE(sorted == indices);
        mr::computeClusterBoxes(vertices, chain);
        const std::string violation = mr::validateLodChain(vertices, 1, params, chain);
        if (!violation.empty())
        {
            RECON_FAIL("validateLodChain rejected the single-triangle chain: " + violation);
        }
        EXPECT_TRUE(infoMismatch(mr::formatInfo(chain, mr::Vec3d{ 1.0, 1.0, 0.0 }), chain, mr::Vec3d{ 1.0, 1.0, 0.0 }).empty());
    }
}

TEST(meshrecon_fuzz_build_lod_chain_coincident_and_collinear_geometry_does_not_crash)
{
    const auto runCase = [](const std::string& label, const std::vector<mr::ClusterVertex>& vertices, const std::vector<uint32_t>& indices) {
        for (const uint32_t t : { 4u, 64u })
        {
            mr::LodBuildParams params;
            params.clusterTriangles = t;
            mr::LodChain chain;
            std::string error;
            const bool ok = mr::buildLodChain(vertices, indices, params, chain, error);
            if (ok)
            {
                if (chain.levels.size() != 1 || chain.levels[0].clusterOffset != 0 || chain.levels[0].clusterCount != chain.clusters.size())
                {
                    RECON_FAIL(label + ": the chain is not exactly one level covering every cluster");
                }
                mr::computeClusterBoxes(vertices, chain);
                for (const mr::Cluster& cluster : chain.clusters)
                {
                    if (!std::isfinite(cluster.self.radius) || !std::isfinite(cluster.box.halfExtent[0]))
                    {
                        RECON_FAIL(label + ": non-finite cluster bounds");
                        break;
                    }
                }
            }
            else if (error.empty())
            {
                RECON_FAIL(label + ": failed without an error");
            }
        }
    };

    BuildInput grid;
    std::string prepError;
    if (!prepareInput(gridMesh(12, 12, 1.0, 3), grid, prepError))
    {
        RECON_FAIL("cannot prepare a 12x12 grid: " + prepError);
        return;
    }
    std::vector<mr::ClusterVertex> collapsed = grid.vertices;
    for (mr::ClusterVertex& v : collapsed)
    {
        v = mr::ClusterVertex{ 3.f, 3.f, 3.f, 0.f, 0.f, 0.f };
    }
    runCase("every vertex at one point", collapsed, grid.indices);

    std::vector<mr::ClusterVertex> line = grid.vertices;
    for (size_t i = 0; i < line.size(); ++i)
    {
        line[i] = mr::ClusterVertex{ static_cast<float>(i), 0.f, 0.f, 0.f, 0.f, 0.f };
    }
    runCase("every vertex on one line", line, grid.indices);

    std::vector<uint32_t> repeated;
    for (int i = 0; i < 200; ++i)
    {
        repeated.insert(repeated.end(), { 0u, 1u, 2u });
    }
    runCase("one triangle repeated 200 times", grid.vertices, repeated);

    std::vector<uint32_t> selfLoops;
    for (uint32_t i = 0; i < 100; ++i)
    {
        selfLoops.insert(selfLoops.end(), { i % 3u, i % 3u, i % 3u });
    }
    runCase("index-degenerate triangles", grid.vertices, selfLoops);
}

TEST(meshrecon_invariant_property_lod_chain_on_generated_grids_passes_validation)
{
    const auto property = [] {
        const uint32_t columns = static_cast<uint32_t>(*rc::gen::inRange(1, 21));
        const uint32_t rows = static_cast<uint32_t>(*rc::gen::inRange(1, 21));
        const double cellSizes[] = { 0.001, 1.0, 250.0 };
        const double cellSize = cellSizes[*rc::gen::inRange(0, 3)];
        const uint32_t bump = static_cast<uint32_t>(*rc::gen::inRange(0, 5));
        mr::LodBuildParams params;
        params.clusterTriangles = mr::CLUSTER_TRIANGLE_MULTIPLE * static_cast<uint32_t>(*rc::gen::inRange(1, 17));

        BuildInput input;
        std::string error;
        RC_ASSERT(prepareInput(gridMesh(columns, rows, cellSize, bump), input, error));
        mr::LodChain chain;
        RC_ASSERT(mr::buildLodChain(input.vertices, input.indices, params, chain, error));
        RC_ASSERT(error.empty());
        RC_ASSERT(chain.levels.size() == 1u);
        RC_ASSERT(chain.levels[0].clusterOffset == 0u);
        RC_ASSERT(chain.levels[0].clusterCount == chain.clusters.size());
        RC_ASSERT(chain.levels[0].indexCount == input.indices.size());

        mr::computeClusterBoxes(input.vertices, chain);
        const std::string violation = mr::validateLodChain(input.vertices, input.mesh.triangles.size(), params, chain);
        RC_ASSERT(violation.empty());

        const std::vector<mr::Triangle> lodTriangles = mr::collectLodTriangles(chain);
        size_t indexTotal = 0;
        for (const mr::LodLevel& level : chain.levels)
        {
            indexTotal += level.indexCount;
        }
        RC_ASSERT(lodTriangles.size() * 3 == indexTotal);
        RC_ASSERT(lodTriangles.size() == input.mesh.triangles.size());
        RC_ASSERT(sortedRotatedTriangles(lodTriangles) == sortedRotatedTriangles(input.mesh.triangles));
        for (const mr::Triangle& t : lodTriangles)
        {
            RC_ASSERT(t.i0 < input.vertices.size() && t.i1 < input.vertices.size() && t.i2 < input.vertices.size());
        }

        const std::string infoText = mr::formatInfo(chain, input.mesh.extentLength);
        RC_ASSERT(countLines(infoText) == 1 + chain.clusters.size());
        RC_ASSERT(infoText.starts_with("(") && infoText.find("Number of LODs") == std::string::npos && infoText.find("cluster Infos by LOD") == std::string::npos);
        RC_ASSERT(infoMismatch(infoText, chain, input.mesh.extentLength).empty());
        const std::string objText = mr::formatObj(input.mesh, lodTriangles);
        RC_ASSERT(objMismatch(objText, input.mesh, lodTriangles).empty());
    };
    EXPECT_PROPERTY("buildLodChain on generated grids at every valid cluster size gives one level holding exactly the input triangles, which validateLodChain accepts and whose formatted obj/info parse back consistently", property);
}

TEST(meshrecon_invariant_property_lod_chain_has_exactly_one_level_and_validation_rejects_zero_or_extra_levels)
{
    const auto property = [] {
        const uint32_t columns = static_cast<uint32_t>(*rc::gen::inRange(1, 17));
        const uint32_t rows = static_cast<uint32_t>(*rc::gen::inRange(1, 17));
        const uint32_t bump = static_cast<uint32_t>(*rc::gen::inRange(0, 5));
        mr::LodBuildParams params;
        params.clusterTriangles = mr::CLUSTER_TRIANGLE_MULTIPLE * static_cast<uint32_t>(*rc::gen::inRange(1, 17));

        BuildInput input;
        std::string error;
        RC_ASSERT(prepareInput(gridMesh(columns, rows, 1.0, bump), input, error));
        mr::LodChain chain;
        RC_ASSERT(mr::buildLodChain(input.vertices, input.indices, params, chain, error));
        RC_ASSERT(chain.levels.size() == 1u);
        RC_ASSERT(sameLevel(chain.levels[0], mr::LodLevel{ static_cast<uint32_t>(chain.clusters.size()), static_cast<uint32_t>(input.indices.size()), 0 }));
        size_t indexSum = 0;
        for (const mr::Cluster& cluster : chain.clusters)
        {
            RC_ASSERT(!cluster.indices.empty());
            RC_ASSERT(cluster.indices.size() <= static_cast<size_t>(params.clusterTriangles) * 3);
            indexSum += cluster.indices.size();
        }
        RC_ASSERT(indexSum == input.indices.size());
        mr::computeClusterBoxes(input.vertices, chain);
        const size_t triangleCount = input.mesh.triangles.size();
        RC_ASSERT(mr::validateLodChain(input.vertices, triangleCount, params, chain).empty());

        mr::LodChain noLevels = chain;
        noLevels.levels.clear();
        RC_ASSERT(!mr::validateLodChain(input.vertices, triangleCount, params, noLevels).empty());

        mr::LodChain legacy = chain;
        const uint32_t extraLevels = static_cast<uint32_t>(*rc::gen::inRange(1, 8));
        for (uint32_t level = 0; level < extraLevels; ++level)
        {
            const size_t source = static_cast<size_t>(*rc::gen::inRange(0, static_cast<int>(chain.clusters.size())));
            legacy.levels.push_back(mr::LodLevel{ 1, static_cast<uint32_t>(chain.clusters[source].indices.size()), static_cast<uint32_t>(legacy.clusters.size()) });
            legacy.clusters.push_back(chain.clusters[source]);
        }
        RC_ASSERT(legacy.levels.size() == static_cast<size_t>(extraLevels) + 1);
        RC_ASSERT(!mr::validateLodChain(input.vertices, triangleCount, params, legacy).empty());

        if (chain.clusters.size() >= 2)
        {
            const uint32_t split = static_cast<uint32_t>(*rc::gen::inRange(1, static_cast<int>(chain.clusters.size())));
            uint32_t headIndices = 0;
            for (uint32_t i = 0; i < split; ++i)
            {
                headIndices += static_cast<uint32_t>(chain.clusters[i].indices.size());
            }
            mr::LodChain splitChain = chain;
            splitChain.levels = { mr::LodLevel{ split, headIndices, 0 }, mr::LodLevel{ static_cast<uint32_t>(chain.clusters.size()) - split, static_cast<uint32_t>(input.indices.size()) - headIndices, split } };
            RC_ASSERT(!mr::validateLodChain(input.vertices, triangleCount, params, splitChain).empty());
        }
    };
    EXPECT_PROPERTY("buildLodChain always yields exactly one level (offset 0, every cluster, every input index), and validateLodChain rejects the same chain with zero levels, with 1..7 well-formed extra levels appended, or with LOD 0 split into two contiguous levels", property);
}

TEST(meshrecon_idempotence_property_lod_chain_build_is_deterministic)
{
    const auto property = [] {
        const uint32_t columns = static_cast<uint32_t>(*rc::gen::inRange(1, 17));
        const uint32_t rows = static_cast<uint32_t>(*rc::gen::inRange(1, 17));
        const uint32_t bump = static_cast<uint32_t>(*rc::gen::inRange(0, 5));
        mr::LodBuildParams params;
        params.clusterTriangles = mr::CLUSTER_TRIANGLE_MULTIPLE * static_cast<uint32_t>(*rc::gen::inRange(1, 17));

        BuildInput input;
        std::string error;
        RC_ASSERT(prepareInput(gridMesh(columns, rows, 0.5, bump), input, error));
        mr::LodChain first;
        mr::LodChain second = dirtyChain();
        RC_ASSERT(mr::buildLodChain(input.vertices, input.indices, params, first, error));
        RC_ASSERT(mr::buildLodChain(input.vertices, input.indices, params, second, error));
        RC_ASSERT(sameChain(first, second));
        mr::computeClusterBoxes(input.vertices, first);
        mr::computeClusterBoxes(input.vertices, second);
        RC_ASSERT(sameChain(first, second));
        mr::computeClusterBoxes(input.vertices, second);
        RC_ASSERT(sameChain(first, second));
        RC_ASSERT(mr::formatInfo(first, input.mesh.extentLength) == mr::formatInfo(second, input.mesh.extentLength));
    };
    EXPECT_PROPERTY("two buildLodChain calls on the same input give identical chains; computeClusterBoxes is idempotent", property);
}

TEST(meshrecon_fuzz_validate_lod_chain_reports_broken_chains)
{
    BuildInput input;
    std::string error;
    if (!prepareInput(gridMesh(10, 10, 1.0, 1), input, error))
    {
        RECON_FAIL("cannot prepare a 10x10 grid: " + error);
        return;
    }
    mr::LodBuildParams params;
    params.clusterTriangles = 8;
    mr::LodChain good;
    if (!mr::buildLodChain(input.vertices, input.indices, params, good, error))
    {
        RECON_FAIL("cannot build the 10x10 grid chain: " + error);
        return;
    }
    mr::computeClusterBoxes(input.vertices, good);
    const size_t triangleCount = input.mesh.triangles.size();
    if (!mr::validateLodChain(input.vertices, triangleCount, params, good).empty())
    {
        RECON_FAIL("the control chain is rejected");
        return;
    }

    const auto expectBroken = [&](const std::string& label, const mr::LodChain& chain, const size_t triangles, const mr::LodBuildParams& p) {
        if (mr::validateLodChain(input.vertices, triangles, p, chain).empty())
        {
            RECON_FAIL("validateLodChain accepted: " + label);
        }
    };

    expectBroken("empty chain", mr::LodChain{}, triangleCount, params);
    expectBroken("wrong triangle count", good, triangleCount + 1, params);
    EXPECT_EQ(good.levels.size(), size_t{ 1 });
    {
        mr::LodChain c = good;
        c.levels.clear();
        expectBroken("zero levels with the clusters kept", c, triangleCount, params);
    }
    {
        mr::LodChain c = good;
        c.levels.push_back(mr::LodLevel{ 1, static_cast<uint32_t>(good.clusters.front().indices.size()), static_cast<uint32_t>(good.clusters.size()) });
        c.clusters.push_back(good.clusters.front());
        expectBroken("a well-formed second level appended", c, triangleCount, params);
    }
    {
        mr::LodBuildParams smaller = params;
        smaller.clusterTriangles = 4;
        expectBroken("clusters larger than the cluster size", good, triangleCount, smaller);
    }
    {
        mr::LodChain c = good;
        c.levels[0].clusterOffset = 1;
        expectBroken("non-contiguous offset", c, triangleCount, params);
    }
    {
        mr::LodChain c = good;
        c.levels[0].indexCount += 3;
        expectBroken("level index count off by 3", c, triangleCount, params);
    }
    {
        mr::LodChain c = good;
        c.levels[0].clusterCount += 1000;
        expectBroken("level runs past the cluster array", c, triangleCount, params);
    }
    {
        mr::LodChain c = good;
        c.clusters.push_back(c.clusters.back());
        expectBroken("an extra cluster not covered by a level", c, triangleCount, params);
    }
    {
        mr::LodChain c = good;
        c.clusters[0].indices.push_back(0);
        expectBroken("cluster index count not a multiple of 3", c, triangleCount, params);
    }
    {
        mr::LodChain c = good;
        c.clusters[0].indices[1] = static_cast<uint32_t>(input.vertices.size());
        expectBroken("cluster index out of range", c, triangleCount, params);
    }
    {
        mr::LodChain c = good;
        c.clusters[0].indices[1] = (std::numeric_limits<uint32_t>::max)();
        expectBroken("cluster index UINT32_MAX", c, triangleCount, params);
    }
    {
        mr::LodChain c = good;
        c.clusters[0].self.radius = 0.f;
        c.clusters[0].self.center[0] += 1000.f;
        expectBroken("sphere does not contain its vertices", c, triangleCount, params);
    }
    {
        mr::LodChain c = good;
        c.clusters[0].self.radius = std::numeric_limits<float>::quiet_NaN();
        expectBroken("NaN sphere radius", c, triangleCount, params);
    }
    {
        mr::LodChain c = good;
        c.clusters[0].box.halfExtent[2] += 0.5f;
        expectBroken("box larger than its vertices", c, triangleCount, params);
    }
    {
        mr::LodChain c = good;
        c.clusters[0].box.center[1] = std::numeric_limits<float>::quiet_NaN();
        expectBroken("NaN box center", c, triangleCount, params);
    }
    if (good.clusters.size() >= 2)
    {
        mr::LodChain c = good;
        const uint32_t headIndices = static_cast<uint32_t>(good.clusters[0].indices.size());
        c.levels = { mr::LodLevel{ 1, headIndices, 0 }, mr::LodLevel{ static_cast<uint32_t>(good.clusters.size()) - 1, good.levels[0].indexCount - headIndices, 1 } };
        expectBroken("LOD 0 split into two contiguous levels", c, triangleCount, params);
    }
    else
    {
        RECON_FAIL("the 10x10 grid at cluster size 8 built a single cluster; expected several");
    }
    {
        BuildInput extra = input;
        extra.vertices.push_back(mr::ClusterVertex{ 50.f, 50.f, 50.f, 0.f, 0.f, 1.f });
        if (mr::validateLodChain(extra.vertices, triangleCount, params, good).empty())
        {
            RECON_FAIL("validateLodChain accepted a LOD 0 that misses a vertex");
        }
    }
    EXPECT_TRUE(mr::validateLodChain(input.vertices, triangleCount, params, good).empty());
}

TEST(meshrecon_roundtrip_format_obj_and_info_exact_text)
{
    mr::PreparedMesh mesh;
    mesh.positions = { { 1.5, -2.0, 0.0 }, { 0.25, 1.0e-7, 1234.5678916 } };
    mesh.normals = { { 0.0, 0.0, 1.0 }, { -0.5, 0.5, 0.0 } };
    mesh.triangles = { { 0, 1, 0 } };
    const std::string obj = mr::formatObj(mesh, { mr::Triangle{ 0, 1, 0 }, mr::Triangle{ 1, 0, 1 } });
    EXPECT_EQ(obj, std::string(
        "#2 vertices\n"
        "#2 faces\n"
        "\n"
        "v 1.500000 -2.000000 0.000000\n"
        "v 0.250000 0.000000 1234.567892\n"
        "vn 0.000000 0.000000 1.000000\n"
        "vn -0.500000 0.500000 0.000000\n"
        "f 0 1 0\n"
        "f 1 0 1\n"));
    EXPECT_EQ(countLines(obj), size_t{ 3 + 2 * 2 + 2 });

    mr::PreparedMesh empty;
    EXPECT_EQ(mr::formatObj(empty, {}), std::string("#0 vertices\n#0 faces\n\n"));

    mr::LodChain chain;
    chain.levels.push_back(mr::LodLevel{ 3, 12, 0 });
    for (int i = 0; i < 3; ++i)
    {
        mr::Cluster cluster;
        cluster.indices.assign(i == 0 ? size_t{ 6 } : size_t{ 3 }, 0u);
        const float base = static_cast<float>(i);
        cluster.self.center[0] = 1.f + base;
        cluster.self.center[1] = 2.f;
        cluster.self.center[2] = -3.f;
        cluster.self.radius = 4.f;
        cluster.self.error = 77.f;
        cluster.box.center[0] = 5.f;
        cluster.box.center[1] = 6.f;
        cluster.box.center[2] = 7.f;
        cluster.box.halfExtent[0] = 8.f;
        cluster.box.halfExtent[1] = 9.5f;
        cluster.box.halfExtent[2] = 10.f;
        chain.clusters.push_back(cluster);
    }
    const mr::Vec3d extent{ 2.0, 4.0, 6.0 };
    const std::string info = mr::formatInfo(chain, extent);
    EXPECT_EQ(info, std::string(
        "(2.000000, 4.000000, 6.000000)\n"
        "6, (1.000000, 2.000000, -3.000000), 4.000000, (5.000000, 6.000000, 7.000000), (8.000000, 9.500000, 10.000000)\n"
        "3, (2.000000, 2.000000, -3.000000), 4.000000, (5.000000, 6.000000, 7.000000), (8.000000, 9.500000, 10.000000)\n"
        "3, (3.000000, 2.000000, -3.000000), 4.000000, (5.000000, 6.000000, 7.000000), (8.000000, 9.500000, 10.000000)\n"));
    EXPECT_EQ(countLines(info), 1 + chain.clusters.size());
    const std::string mismatch = infoMismatch(info, chain, extent);
    if (!mismatch.empty())
    {
        RECON_FAIL("formatInfo text does not round-trip through buf::parseMeshInfoText: " + mismatch);
    }

    mr::LodChain legacy = chain;
    legacy.levels = { mr::LodLevel{ 2, 9, 0 }, mr::LodLevel{ 1, 3, 2 } };
    const std::string legacyInfo = mr::formatInfo(legacy, extent);
    EXPECT_EQ(legacyInfo, info);
    buf::meshInfoRecord legacyRecord;
    EXPECT_TRUE(buf::parseMeshInfoText(legacyInfo, legacyRecord));
    EXPECT_EQ(legacyRecord.lodNum, 1u);
    if (legacyRecord.lods.size() == 1)
    {
        EXPECT_EQ(legacyRecord.lods[0].clusterCount, 3u);
        EXPECT_EQ(legacyRecord.lods[0].totalIndicesCount, 12u);
    }

    buf::meshInfoRecord oldFormat;
    EXPECT_FALSE(buf::parseMeshInfoText("Number of LODs : 1\ncluster Infos by LOD : \n0 : 3, 12\n\n" + info, oldFormat));
}

TEST(meshrecon_fuzz_reconstruct_from_ply_text_rejects_garbage_and_degenerate_meshes)
{
    const std::vector<std::pair<std::string, std::string>> bad = {
        { "empty text", std::string() },
        { "garbage", std::string("hello, this is not a ply file\n\x01\x02\x03") },
        { "binary header", "ply\nformat binary_little_endian 1.0\n" + triangleHeader(3, 1) + "end_header\n\x00\x00\x80\x3f" },
        { "zero faces", asciiPly(triangleHeader(3, 0), "0 0 0\n1 0 0\n0 1 0\n") },
        { "zero vertices and faces", asciiPly(triangleHeader(0, 0), std::string()) },
        { "out-of-range face", asciiPly(triangleHeader(3, 1), "0 0 0\n1 0 0\n0 1 0\n3 0 1 5\n") },
        { "coordinate overflow after centering", asciiPly(triangleHeader(3, 1), "1.7e308 0 0\n1.75e308 0 0\n1.7e308 1 0\n3 0 1 2\n") },
    };
    for (const auto& [label, text] : bad)
    {
        for (const uint32_t clusterSize : { 4u, 64u })
        {
            mr::LodBuildParams params;
            params.clusterTriangles = clusterSize;
            mr::ReconResult out;
            out.objText = "stale";
            out.infoText = "stale";
            std::string error = "stale";
            if (mr::reconstructFromPlyText(text, params, out, error))
            {
                RECON_FAIL("reconstructFromPlyText accepted: " + label);
            }
            if (error.empty() || error == "stale")
            {
                RECON_FAIL("reconstructFromPlyText failed without its own error: " + label);
            }
            if (!out.objText.empty() || !out.infoText.empty() || !isEmptyChain(out.chain) || !out.mesh.positions.empty())
            {
                RECON_FAIL("reconstructFromPlyText left output on failure: " + label);
            }
        }
    }
    {
        mr::LodBuildParams invalid;
        invalid.clusterTriangles = 30;
        mr::ReconResult out;
        std::string error;
        EXPECT_FALSE(mr::reconstructFromPlyText(plyTextOf({ { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 } }, { { 0, 1, 2 } }), invalid, out, error));
        EXPECT_FALSE(error.empty());
        EXPECT_TRUE(out.objText.empty() && out.infoText.empty());
    }
    {
        mr::ReconResult out;
        std::string error;
        const bool ok = mr::reconstructFromPlyText(plyTextOf({ { 2, 2, 2 }, { 2, 2, 2 }, { 2, 2, 2 } }, { { 0, 1, 2 }, { 2, 1, 0 } }), mr::LodBuildParams{}, out, error);
        if (ok)
        {
            EXPECT_FALSE(out.objText.empty());
            EXPECT_TRUE(std::all_of(out.mesh.normals.begin(), out.mesh.normals.end(), finiteVec));
        }
        else
        {
            EXPECT_FALSE(error.empty());
        }
    }
}

TEST(meshrecon_idempotence_property_reconstruct_from_ply_text_is_pure_and_consistent)
{
    const auto property = [] {
        const uint32_t columns = static_cast<uint32_t>(*rc::gen::inRange(1, 15));
        const uint32_t rows = static_cast<uint32_t>(*rc::gen::inRange(1, 15));
        const double cellSizes[] = { 0.01, 1.0, 37.5 };
        const double cellSize = cellSizes[*rc::gen::inRange(0, 3)];
        const uint32_t bump = static_cast<uint32_t>(*rc::gen::inRange(0, 5));
        mr::LodBuildParams params;
        params.clusterTriangles = mr::CLUSTER_TRIANGLE_MULTIPLE * static_cast<uint32_t>(*rc::gen::inRange(1, 17));

        mr::PlyMesh grid = gridMesh(columns, rows, cellSize, bump);
        const mr::Vec3d offset{ static_cast<double>(*rc::gen::inRange(-500, 501)), static_cast<double>(*rc::gen::inRange(-500, 501)), static_cast<double>(*rc::gen::inRange(-500, 501)) };
        for (mr::Vec3d& p : grid.positions)
        {
            p = mr::Vec3d{ p.x + offset.x, p.y + offset.y, p.z + offset.z };
        }
        grid.positions.push_back(mr::Vec3d{ 1.0e5, 1.0e5, 1.0e5 });
        const std::string text = plyTextOf(grid.positions, grid.triangles);

        mr::ReconResult first;
        mr::ReconResult second;
        std::string error;
        RC_ASSERT(mr::reconstructFromPlyText(text, params, first, error));
        RC_ASSERT(error.empty());
        RC_ASSERT(mr::reconstructFromPlyText(text, params, second, error));
        RC_ASSERT(first.objText == second.objText);
        RC_ASSERT(first.infoText == second.infoText);
        RC_ASSERT(sameChain(first.chain, second.chain));

        RC_ASSERT(first.mesh.positions.size() >= grid.positions.size() - 1);
        RC_ASSERT(first.mesh.triangles.size() == grid.triangles.size());
        RC_ASSERT(first.chain.levels.size() == 1u);
        RC_ASSERT(first.chain.levels[0].clusterOffset == 0u && first.chain.levels[0].clusterCount == first.chain.clusters.size());
        RC_ASSERT(mr::collectLodTriangles(first.chain).size() == grid.triangles.size());
        RC_ASSERT(first.infoText.starts_with("("));
        RC_ASSERT(first.infoText.find("Number of LODs") == std::string::npos && first.infoText.find("cluster Infos by LOD") == std::string::npos);
        RC_ASSERT(first.objText == mr::formatObj(first.mesh, mr::collectLodTriangles(first.chain)));
        RC_ASSERT(first.infoText == mr::formatInfo(first.chain, first.mesh.extentLength));
        RC_ASSERT(infoMismatch(first.infoText, first.chain, first.mesh.extentLength).empty());
        RC_ASSERT(objMismatch(first.objText, first.mesh, mr::collectLodTriangles(first.chain)).empty());

        ObjParsed parsed;
        RC_ASSERT(parseObjText(first.objText, parsed).empty());
        bool sawZero = false;
        for (const mr::Triangle& t : parsed.faces)
        {
            RC_ASSERT(t.i0 < parsed.positions.size() && t.i1 < parsed.positions.size() && t.i2 < parsed.positions.size());
            sawZero = sawZero || t.i0 == 0 || t.i1 == 0 || t.i2 == 0;
        }
        RC_ASSERT(sawZero);

        mr::PreparedMesh unwindowed;
        mr::LodChain unwindowedChain;
        RC_ASSERT(bakeBeforeWindow(text, params, unwindowed, unwindowedChain, error));
        RC_ASSERT(unwindowed.positions.size() == grid.positions.size() - 1);
        const std::vector<mr::ClusterVertex> vertices = mr::toClusterVertices(unwindowed);
        RC_ASSERT(mr::validateLodChain(vertices, unwindowed.triangles.size(), params, unwindowedChain).empty());
        const std::string rewrite = windowRewriteViolation(unwindowed, unwindowedChain, first.mesh, first.chain);
        if (!rewrite.empty())
        {
            RC_FAIL(rewrite);
        }
        RC_ASSERT(first.chain.dag.groups.empty() || mr::validateClusterDag(mr::toClusterVertices(first.mesh), first.chain, params).empty());
        const std::string coverage = lodZeroCoverageViolation(first.chain, unwindowed.positions.size(), first.mesh.positions.size());
        if (!coverage.empty())
        {
            RC_FAIL(coverage);
        }

        mr::PreparedMesh windowedMesh = unwindowed;
        mr::LodChain windowedChain = unwindowedChain;
        RC_ASSERT(mr::applyMeshletWindow(windowedMesh, windowedChain, error));
        RC_ASSERT(samePositions(windowedMesh.positions, first.mesh.positions));
        RC_ASSERT(samePositions(windowedMesh.normals, first.mesh.normals));
        RC_ASSERT(sameChain(windowedChain, first.chain));
    };
    EXPECT_PROPERTY("reconstructFromPlyText is repeatable byte for byte; objText/infoText equal the formatters of its own mesh and chain, parse back consistently, the obj faces are 0-based, and the output is the validated unwindowed bake plus applyMeshletWindow", property);
}

TEST(meshrecon_roundtrip_real_sphere_bakes_one_level_and_matches_committed_obj_and_info)
{
    std::string plyText;
    std::string error;
    if (!mr::readTextFile(SPHERE_PLY, plyText, error))
    {
        RECON_FAIL("cannot read ../tools/baker/assets/sphere.ply (run Tests.exe from Game): " + error);
        return;
    }
    std::string committedInfo;
    std::string committedObj;
    if (!readCommittedText(MODEL_DIR / "sphere.info", committedInfo) || !readCommittedText(MODEL_DIR / "sphere.obj", committedObj))
    {
        RECON_FAIL("cannot read data/asset/model/sphere.info or sphere.obj (run Tests.exe from Game)");
        return;
    }

    mr::ReconResult result;
    if (!mr::reconstructFromPlyText(plyText, mr::LodBuildParams{}, result, error))
    {
        RECON_FAIL("reconstructFromPlyText failed on sphere.ply: " + error);
        return;
    }
    EXPECT_EQ(result.chain.levels.size(), size_t{ 1 });
    if (result.chain.levels.size() != 1 || !sameLevel(result.chain.levels[0], mr::LodLevel{ 14, 2520, 0 }))
    {
        RECON_FAIL("sphere does not bake to the single level { 14 clusters, 2520 indices, offset 0 }");
    }
    EXPECT_EQ(result.chain.clusters.size(), size_t{ 14 });
    EXPECT_EQ(result.mesh.triangles.size(), size_t{ 840 });
    EXPECT_EQ(mr::collectLodTriangles(result.chain).size(), size_t{ 840 });
    EXPECT_EQ(firstLines(result.infoText, 1), std::string("(251.000000, 253.000000, 254.000000)\n"));
    {
        const std::vector<std::string_view> lines = splitLines(result.infoText);
        EXPECT_TRUE(lines.size() > 16 && lines[15].empty() && lines[16] == "Cluster DAG version : 1");
    }
    EXPECT_TRUE(result.infoText.find("\nDAG Infos : 5, 5, 14, 14, 2358\n") != std::string::npos);
    EXPECT_TRUE(result.objText.find("\n#840 faces\n") != std::string::npos);
    EXPECT_TRUE(result.mesh.positions.size() <= size_t{ 631 });
    mr::PreparedMesh unwindowed;
    mr::LodChain unwindowedChain;
    if (bakeBeforeWindow(plyText, mr::LodBuildParams{}, unwindowed, unwindowedChain, error))
    {
        EXPECT_TRUE(result.mesh.positions.size() >= unwindowed.positions.size());
        EXPECT_TRUE(lodZeroCoverageViolation(result.chain, unwindowed.positions.size(), result.mesh.positions.size()).empty());
    }
    else
    {
        RECON_FAIL("the unwindowed sphere bake failed: " + error);
    }

    if (result.infoText != committedInfo)
    {
        RECON_FAIL("sphere infoText differs from data/asset/model/sphere.info");
    }
    if (result.objText != committedObj)
    {
        RECON_FAIL("sphere objText differs from data/asset/model/sphere.obj");
    }
    const std::string mismatch = infoMismatch(result.infoText, result.chain, result.mesh.extentLength);
    if (!mismatch.empty())
    {
        RECON_FAIL("sphere infoText does not round-trip: " + mismatch);
    }

    mr::ReconResult again;
    EXPECT_TRUE(mr::reconstructFromPlyText(plyText, mr::LodBuildParams{}, again, error));
    EXPECT_TRUE(again.objText == result.objText && again.infoText == result.infoText);
}

TEST(meshrecon_roundtrip_real_bunny_bakes_one_level_and_matches_committed_obj_and_info)
{
    std::string plyText;
    std::string error;
    if (!mr::readTextFile(BUNNY_PLY, plyText, error))
    {
        RECON_FAIL("cannot read ../tools/baker/assets/bunny.ply (run Tests.exe from Game): " + error);
        return;
    }
    std::string committedInfo;
    std::string committedObj;
    if (!readCommittedText(MODEL_DIR / "bunny.info", committedInfo) || !readCommittedText(MODEL_DIR / "bunny.obj", committedObj))
    {
        RECON_FAIL("cannot read data/asset/model/bunny.info or bunny.obj (run Tests.exe from Game)");
        return;
    }

    mr::ReconResult result;
    if (!mr::reconstructFromPlyText(plyText, mr::LodBuildParams{}, result, error))
    {
        RECON_FAIL("reconstructFromPlyText failed on bunny.ply: " + error);
        return;
    }
    EXPECT_EQ(result.chain.levels.size(), size_t{ 1 });
    if (result.chain.levels.size() != 1 || !sameLevel(result.chain.levels[0], mr::LodLevel{ 1086, 208353, 0 }))
    {
        RECON_FAIL("bunny does not bake to the single level { 1086 clusters, 208353 indices, offset 0 }");
    }
    EXPECT_EQ(result.chain.clusters.size(), size_t{ 1086 });
    EXPECT_EQ(result.mesh.triangles.size(), size_t{ 69451 });
    EXPECT_EQ(mr::collectLodTriangles(result.chain).size(), size_t{ 69451 });
    EXPECT_EQ(firstLines(result.infoText, 2), std::string(
        "(0.155699, 0.154334, 0.120673)\n"
        "192, (-0.048349, -0.074746, -0.004406), 0.004362, (-0.048715, -0.074234, -0.004241), (0.003661, 0.002573, 0.003319)\n"));
    EXPECT_TRUE(result.infoText.find("\nDAG Infos : 11, 139, 1086, 1130, 207978\n") != std::string::npos);
    EXPECT_TRUE(result.objText.find("\n#69451 faces\n") != std::string::npos);
    EXPECT_TRUE(result.mesh.positions.size() < size_t{ 52545 });
    mr::PreparedMesh unwindowed;
    mr::LodChain unwindowedChain;
    if (bakeBeforeWindow(plyText, mr::LodBuildParams{}, unwindowed, unwindowedChain, error))
    {
        EXPECT_TRUE(result.mesh.positions.size() >= unwindowed.positions.size());
        EXPECT_TRUE(lodZeroCoverageViolation(result.chain, unwindowed.positions.size(), result.mesh.positions.size()).empty());
    }
    else
    {
        RECON_FAIL("the unwindowed bunny bake failed: " + error);
    }

    if (result.infoText != committedInfo)
    {
        RECON_FAIL("bunny infoText differs from data/asset/model/bunny.info");
    }
    if (result.objText != committedObj)
    {
        RECON_FAIL("bunny objText differs from data/asset/model/bunny.obj");
    }
    const std::string mismatch = infoMismatch(result.infoText, result.chain, result.mesh.extentLength);
    if (!mismatch.empty())
    {
        RECON_FAIL("bunny infoText does not round-trip: " + mismatch);
    }
    const std::vector<std::string_view> committedLines = splitLines(committedInfo);
    EXPECT_TRUE(!committedLines.empty() && committedLines.front() == "(0.155699, 0.154334, 0.120673)");
    EXPECT_TRUE(committedLines.size() > 1088 && committedLines[1087].empty() && committedLines[1088] == "Cluster DAG version : 1");

    mr::ReconResult again;
    EXPECT_TRUE(mr::reconstructFromPlyText(plyText, mr::LodBuildParams{}, again, error));
    EXPECT_TRUE(again.objText == result.objText);
    EXPECT_TRUE(again.infoText == result.infoText);
}

TEST(meshrecon_fuzz_parse_args_rejects_bad_inputs_and_resets_out)
{
    const std::vector<std::vector<std::string>> bad = {
        {},
        { "--lod-max", "3" },
        { "a.ply", "b.ply" },
        { "a.ply", "-l" },
        { "a.obj" },
        { "a" },
        { "" },
        { "a.ply.txt" },
        { "dir.ply/a" },
        { "a.ply", "--lod-max" },
        { "a.ply", "--cluster-size" },
        { "a.ply", "--out-dir" },
        { "a.ply", "--lod-max", "0" },
        { "a.ply", "--lod-max", "9" },
        { "a.ply", "--lod-max", "-1" },
        { "a.ply", "--lod-max", "+3" },
        { "a.ply", "--lod-max", "3x" },
        { "a.ply", "--lod-max", "" },
        { "a.ply", "--lod-max", " 3" },
        { "a.ply", "--lod-max", "3 " },
        { "a.ply", "--lod-max", "1e1" },
        { "a.ply", "--lod-max", "0x3" },
        { "a.ply", "--lod-max", "9999999999" },
        { "a.ply", "--lod-max", "0000000003" },
        { "a.ply", "--lod-max", "4294967297" },
        { "a.ply", "--lod-max", "999999999" },
        { "a.ply", "--cluster-size", "30" },
        { "a.ply", "--cluster-size", "68" },
        { "a.ply", "--cluster-size", "0" },
        { "a.ply", "--cluster-size", "3" },
        { "a.ply", "--cluster-size", "65" },
        { "a.ply", "--cluster-size", "128" },
        { "a.ply", "--cluster-size", "-4" },
        { "a.ply", "--cluster-size", "" },
        { "a.ply", "--cluster-size", "4.0" },
        { "a.ply", "--cluster-size", "4294967300" },
        { "a.ply", "--lod-max", "3", "--lod-max", "3" },
        { "a.ply", "--cluster-size", "8", "--cluster-size", "16" },
        { "a.ply", "--out-dir", "x", "--out-dir", "y" },
        { "a.ply", "--out-dir", "" },
        { "a.ply", "--lodmax", "3" },
        { "a.ply", "--LOD-MAX", "3" },
        { "a.ply", "--" },
        { "a.ply", "--help" },
        { "--out-dir", "x" },
    };
    for (const std::vector<std::string>& args : bad)
    {
        mr::Options out = dirtyOptions();
        std::string error = "stale";
        const bool ok = mr::parseArgs(args, out, error);
        if (ok)
        {
            RECON_FAIL("parseArgs accepted " + joinArgs(args));
        }
        if (error.empty() || error == "stale")
        {
            RECON_FAIL("parseArgs failed without its own error for " + joinArgs(args));
        }
        if (!isDefaultOptions(out))
        {
            RECON_FAIL("parseArgs left a dirty Options for " + joinArgs(args));
        }
    }
    for (uint32_t t = 0; t <= 70; ++t)
    {
        const bool expected = t >= 4 && t <= 64 && t % 4 == 0;
        mr::Options out;
        std::string error;
        if (mr::parseArgs({ "a.ply", "--cluster-size", std::to_string(t) }, out, error) != expected)
        {
            RECON_FAIL(std::format("--cluster-size {} acceptance is wrong", t));
        }
    }
    for (uint32_t lods = 0; lods <= 12; ++lods)
    {
        for (const std::vector<std::string>& args : std::vector<std::vector<std::string>>{
                 { "a.ply", "--lod-max", std::to_string(lods) },
                 { "--lod-max", std::to_string(lods), "a.ply" },
                 { "a.ply", "--cluster-size", "8", "--lod-max", std::to_string(lods), "--out-dir", "o" } })
        {
            mr::Options out = dirtyOptions();
            std::string error = "stale";
            if (mr::parseArgs(args, out, error))
            {
                RECON_FAIL("the removed --lod-max flag was accepted in " + joinArgs(args));
            }
            if (error.empty() || error == "stale" || !isDefaultOptions(out))
            {
                RECON_FAIL("rejecting --lod-max left no error or a dirty Options for " + joinArgs(args));
            }
        }
    }
}

TEST(meshrecon_invariant_parse_args_defaults_and_output_paths)
{
    {
        mr::Options out = dirtyOptions();
        std::string error = "stale";
        EXPECT_TRUE(mr::parseArgs({ "bunny.ply" }, out, error));
        EXPECT_TRUE(error.empty());
        EXPECT_TRUE(out.input == std::filesystem::path("bunny.ply"));
        EXPECT_TRUE(out.outDir == std::filesystem::path("bunny.ply").parent_path());
        EXPECT_EQ(out.lod.clusterTriangles, 64u);
        EXPECT_TRUE(mr::objOutputPath(out) == std::filesystem::path("bunny_recon.obj"));
        EXPECT_TRUE(mr::infoOutputPath(out) == std::filesystem::path("bunny.info"));
    }
    {
        mr::Options out;
        std::string error;
        EXPECT_TRUE(mr::parseArgs({ "models/sub/a.b.PLY" }, out, error));
        EXPECT_TRUE(out.outDir == std::filesystem::path("models/sub"));
        EXPECT_TRUE(mr::objOutputPath(out) == std::filesystem::path("models/sub") / "a.b_recon.obj");
        EXPECT_TRUE(mr::infoOutputPath(out) == std::filesystem::path("models/sub") / "a.b.info");
        EXPECT_TRUE(mr::objOutputPath(out).filename() == std::filesystem::path("a.b_recon.obj"));
    }
    {
        mr::Options out;
        std::string error;
        EXPECT_FALSE(mr::parseArgs({ "x.Ply", "--out-dir", "out dir", "--lod-max", "1", "--cluster-size", "4" }, out, error));
        EXPECT_TRUE(isDefaultOptions(out));
        EXPECT_TRUE(mr::parseArgs({ "x.Ply", "--out-dir", "out dir", "--cluster-size", "4" }, out, error));
        EXPECT_TRUE(out.outDir == std::filesystem::path("out dir"));
        EXPECT_EQ(out.lod.clusterTriangles, 4u);
        EXPECT_TRUE(mr::objOutputPath(out) == std::filesystem::path("out dir") / "x_recon.obj");
        EXPECT_TRUE(mr::infoOutputPath(out) == std::filesystem::path("out dir") / "x.info");
    }
    {
        mr::Options out;
        std::string error;
        EXPECT_TRUE(mr::parseArgs({ "--cluster-size", "064", "in/x.ply" }, out, error));
        EXPECT_EQ(out.lod.clusterTriangles, 64u);
        EXPECT_TRUE(out.outDir == std::filesystem::path("in"));
    }
    {
        mr::Options out;
        std::string error;
        EXPECT_FALSE(mr::parseArgs({ "--lod-max", "000000003", "x.ply" }, out, error));
        EXPECT_FALSE(error.empty());
        EXPECT_TRUE(isDefaultOptions(out));
    }
    {
        mr::Options first;
        mr::Options second = dirtyOptions();
        std::string e1;
        std::string e2 = "stale";
        EXPECT_TRUE(mr::parseArgs({ "q.ply", "--out-dir", "o", "--cluster-size", "16" }, first, e1));
        EXPECT_TRUE(mr::parseArgs({ "q.ply", "--out-dir", "o", "--cluster-size", "16" }, second, e2));
        EXPECT_TRUE(sameOptions(first, second));
        EXPECT_TRUE(e2.empty());
        std::string params;
        EXPECT_TRUE(mr::validateLodBuildParams(first.lod, params));
    }
}

TEST(meshrecon_commutativity_property_parse_args_flag_order_does_not_matter)
{
    const auto property = [] {
        std::vector<std::vector<std::string>> units;
        units.push_back({ "maps/in.ply" });
        const bool withOutDir = *rc::gen::arbitrary<bool>();
        if (withOutDir)
        {
            units.push_back({ "--out-dir", "outs" });
        }
        const bool withCluster = *rc::gen::arbitrary<bool>();
        const uint32_t cluster = 4u * static_cast<uint32_t>(*rc::gen::inRange(1, 17));
        if (withCluster)
        {
            units.push_back({ "--cluster-size", std::to_string(cluster) });
        }
        std::vector<std::string> canonical;
        for (const std::vector<std::string>& unit : units)
        {
            canonical.insert(canonical.end(), unit.begin(), unit.end());
        }
        shuffleWithRc(units);
        std::vector<std::string> shuffled;
        for (const std::vector<std::string>& unit : units)
        {
            shuffled.insert(shuffled.end(), unit.begin(), unit.end());
        }

        mr::Options a;
        mr::Options b = dirtyOptions();
        std::string ea;
        std::string eb;
        RC_ASSERT(mr::parseArgs(canonical, a, ea));
        RC_ASSERT(mr::parseArgs(shuffled, b, eb));
        RC_ASSERT(sameOptions(a, b));
        RC_ASSERT(a.lod.clusterTriangles == (withCluster ? cluster : mr::DEFAULT_CLUSTER_TRIANGLES));
        RC_ASSERT(a.outDir == (withOutDir ? std::filesystem::path("outs") : std::filesystem::path("maps")));
        RC_ASSERT(mr::objOutputPath(a) == mr::objOutputPath(b));
        RC_ASSERT(mr::infoOutputPath(a) == mr::infoOutputPath(b));

        const uint32_t lods = static_cast<uint32_t>(*rc::gen::inRange(0, 10));
        const size_t at = static_cast<size_t>(*rc::gen::inRange(0, static_cast<int>(units.size()) + 1));
        units.insert(units.begin() + static_cast<std::ptrdiff_t>(at), std::vector<std::string>{ "--lod-max", std::to_string(lods) });
        std::vector<std::string> poisoned;
        for (const std::vector<std::string>& unit : units)
        {
            poisoned.insert(poisoned.end(), unit.begin(), unit.end());
        }
        mr::Options c = dirtyOptions();
        std::string ec;
        RC_ASSERT(!mr::parseArgs(poisoned, c, ec));
        RC_ASSERT(!ec.empty());
        RC_ASSERT(isDefaultOptions(c));
    };
    EXPECT_PROPERTY("parseArgs gives the same Options for any order of the positional and flag groups, and inserting the removed --lod-max group anywhere makes it fail with default Options", property);
}

TEST(meshrecon_fuzz_property_parse_args_random_tokens_never_crash_and_keep_contract)
{
    const auto property = [] {
        const std::vector<std::string> vocabulary = {
            "a.ply", "B.PLY", "x.obj", "dir/c.ply", "a.ply.bak", "--out-dir", "--lod-max", "--cluster-size", "--", "-", "--x",
            "0", "1", "3", "8", "9", "4", "64", "66", "-1", "", " ", "dir", "000000004"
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
        mr::Options out = dirtyOptions();
        std::string error = "stale";
        const bool ok = mr::parseArgs(args, out, error);
        if (ok)
        {
            RC_ASSERT(error.empty());
            RC_ASSERT(lowerExtensionOf(out.input) == ".ply");
            std::string paramsError;
            RC_ASSERT(mr::validateLodBuildParams(out.lod, paramsError));
            RC_ASSERT(mr::objOutputPath(out).filename().string() == out.input.stem().string() + "_recon.obj");
            RC_ASSERT(mr::infoOutputPath(out).filename().string() == out.input.stem().string() + ".info");
        }
        else
        {
            RC_ASSERT(!error.empty());
            RC_ASSERT(error != "stale");
            RC_ASSERT(isDefaultOptions(out));
        }
        mr::Options again = dirtyOptions();
        std::string againError;
        RC_ASSERT(mr::parseArgs(args, again, againError) == ok);
        RC_ASSERT(sameOptions(again, out));
        RC_ASSERT(againError == error);
    };
    EXPECT_PROPERTY("parseArgs never crashes on random tokens; success means a .ply input and valid LOD params; failure means an error and default Options; repeatable", property);
}

TEST(meshrecon_roundtrip_write_text_file_atomically_and_read_text_file)
{
    reconTempDir dir("write");
    if (!dir.ready)
    {
        RECON_FAIL("cannot create a temp directory");
        return;
    }
    const std::filesystem::path target = dir.root / "out.obj";
    constexpr char RAW_FIRST[] = "line one\nline two\r\n\0embedded zero\n";
    const std::string first(RAW_FIRST, sizeof(RAW_FIRST) - 1);
    std::string second(5000, 'x');
    for (size_t i = 0; i < second.size(); ++i)
    {
        second[i] = static_cast<char>('a' + static_cast<char>(i % 26));
    }

    std::string error = "stale";
    EXPECT_TRUE(mr::writeTextFileAtomically(target, second, error));
    EXPECT_TRUE(error.empty());
    std::string back = "stale";
    EXPECT_TRUE(mr::readTextFile(target, back, error));
    EXPECT_TRUE(back == second);
    EXPECT_FALSE(std::filesystem::exists(tmpSibling(target)));

    EXPECT_TRUE(mr::writeTextFileAtomically(target, first, error));
    EXPECT_TRUE(mr::readTextFile(target, back, error));
    EXPECT_TRUE(back == first);
    EXPECT_EQ(std::filesystem::file_size(target), static_cast<uintmax_t>(first.size()));
    EXPECT_FALSE(std::filesystem::exists(tmpSibling(target)));

    EXPECT_TRUE(mr::writeTextFileAtomically(target, std::string_view(), error));
    EXPECT_TRUE(std::filesystem::exists(target));
    EXPECT_EQ(std::filesystem::file_size(target), static_cast<uintmax_t>(0));
    back = "stale";
    EXPECT_TRUE(mr::readTextFile(target, back, error));
    EXPECT_TRUE(back.empty());

    error.clear();
    EXPECT_FALSE(mr::writeTextFileAtomically(std::filesystem::path(), first, error));
    EXPECT_FALSE(error.empty());

    const std::filesystem::path missingDir = dir.root / "no_such_dir" / "out.obj";
    error.clear();
    EXPECT_FALSE(mr::writeTextFileAtomically(missingDir, first, error));
    EXPECT_FALSE(error.empty());
    EXPECT_FALSE(std::filesystem::exists(missingDir));
    EXPECT_FALSE(std::filesystem::exists(tmpSibling(missingDir)));

    const std::filesystem::path directoryTarget = dir.root / "a_directory.obj";
    std::error_code ec;
    std::filesystem::create_directories(directoryTarget, ec);
    error.clear();
    EXPECT_FALSE(mr::writeTextFileAtomically(directoryTarget, first, error));
    EXPECT_FALSE(error.empty());
    EXPECT_TRUE(std::filesystem::is_directory(directoryTarget));
    EXPECT_FALSE(std::filesystem::exists(tmpSibling(directoryTarget)));

    std::string missing = "stale";
    error.clear();
    EXPECT_FALSE(mr::readTextFile(dir.root / "missing.ply", missing, error));
    EXPECT_FALSE(error.empty());
    EXPECT_TRUE(missing.empty());
}

TEST(meshrecon_invariant_baker_mesh_run_exit_codes_outputs_and_truncation)
{
    EXPECT_EQ(exitCode(baker::ExitCode::Ok), 0);
    EXPECT_EQ(exitCode(baker::ExitCode::Usage), 1);
    EXPECT_EQ(exitCode(baker::ExitCode::Bake), 2);
    EXPECT_EQ(exitCode(baker::ExitCode::Write), 3);
    EXPECT_EQ(exitCode(baker::ExitCode::Read), 4);
    EXPECT_EQ(exitCode(baker::ExitCode::Internal), 5);

    reconTempDir dir("run");
    if (!dir.ready)
    {
        RECON_FAIL("cannot create a temp directory");
        return;
    }
    const mr::PlyMesh grid = gridMesh(6, 5, 2.0, 2);
    const std::string gridText = plyTextOf(grid.positions, grid.triangles);
    const std::filesystem::path input = dir.root / "grid.ply";
    if (!writeText(input, gridText))
    {
        RECON_FAIL("cannot write the grid PLY");
        return;
    }
    mr::ReconResult expected;
    std::string error;
    if (!mr::reconstructFromPlyText(gridText, mr::LodBuildParams{}, expected, error))
    {
        RECON_FAIL("reconstructFromPlyText rejected the grid: " + error);
        return;
    }

    const auto runCli = [](const std::vector<std::string>& args, std::string& outText, std::string& errText) {
        std::vector<std::string> meshArgs = { "mesh" };
        meshArgs.insert(meshArgs.end(), args.begin(), args.end());
        std::istringstream in;
        std::ostringstream out;
        std::ostringstream err;
        const int code = baker::run(meshArgs, in, out, err);
        outText = out.str();
        errText = err.str();
        return code;
    };
    std::string outText;
    std::string errText;

    {
        std::istringstream emptyIn;
        std::ostringstream out;
        std::ostringstream err;
        EXPECT_EQ(baker::run({}, emptyIn, out, err), exitCode(baker::ExitCode::Usage));
    }
    EXPECT_EQ(runCli({}, outText, errText), 1);
    EXPECT_FALSE(errText.empty());
    EXPECT_TRUE(outText.empty());
    EXPECT_EQ(runCli({ input.string(), "--lod-max", "9" }, outText, errText), 1);
    EXPECT_FALSE(errText.empty());
    for (const char* lods : { "0", "1", "3", "7", "8" })
    {
        EXPECT_EQ(runCli({ input.string(), "--lod-max", lods }, outText, errText), 1);
        EXPECT_FALSE(errText.empty());
    }
    EXPECT_EQ(runCli({ input.string(), input.string() }, outText, errText), 1);
    EXPECT_EQ(runCli({ (dir.root / "grid.obj").string() }, outText, errText), 1);
    EXPECT_FALSE(std::filesystem::exists(dir.root / "grid_recon.obj"));
    EXPECT_FALSE(std::filesystem::exists(dir.root / "grid.info"));

    EXPECT_EQ(runCli({ (dir.root / "missing.ply").string() }, outText, errText), 4);
    EXPECT_FALSE(errText.empty());
    EXPECT_FALSE(std::filesystem::exists(dir.root / "missing_recon.obj"));

    const std::filesystem::path garbage = dir.root / "garbage.ply";
    EXPECT_TRUE(writeText(garbage, "this is not a ply file\n"));
    EXPECT_EQ(runCli({ garbage.string() }, outText, errText), 4);
    EXPECT_FALSE(std::filesystem::exists(dir.root / "garbage_recon.obj"));

    const std::filesystem::path binary = dir.root / "binary.ply";
    EXPECT_TRUE(writeText(binary, "ply\nformat binary_little_endian 1.0\n" + triangleHeader(3, 1) + "end_header\n"));
    EXPECT_EQ(runCli({ binary.string() }, outText, errText), 4);

    const std::filesystem::path noFaces = dir.root / "nofaces.ply";
    EXPECT_TRUE(writeText(noFaces, asciiPly(triangleHeader(3, 0), "0 0 0\n1 0 0\n0 1 0\n")));
    EXPECT_EQ(runCli({ noFaces.string() }, outText, errText), 2);
    EXPECT_FALSE(errText.empty());
    EXPECT_FALSE(std::filesystem::exists(dir.root / "nofaces_recon.obj"));
    EXPECT_FALSE(std::filesystem::exists(dir.root / "nofaces.info"));

    {
        mr::Options options;
        options.input = noFaces;
        options.outDir = dir.root / "never_created";
        const mr::MeshBakeOutcome outcome = mr::bakeMesh(options);
        EXPECT_TRUE(outcome.failure == mr::MeshBakeFailure::Build);
        EXPECT_FALSE(outcome.error.empty());
        EXPECT_FALSE(std::filesystem::exists(options.outDir));
        options.input = dir.root / "missing.ply";
        EXPECT_TRUE(mr::bakeMesh(options).failure == mr::MeshBakeFailure::Read);
        options.input = garbage;
        EXPECT_TRUE(mr::bakeMesh(options).failure == mr::MeshBakeFailure::Read);
        EXPECT_FALSE(std::filesystem::exists(options.outDir));
    }

    const std::filesystem::path fileAsDir = dir.root / "a_file";
    EXPECT_TRUE(writeText(fileAsDir, "x"));
    EXPECT_EQ(runCli({ input.string(), "--out-dir", fileAsDir.string() }, outText, errText), 3);
    EXPECT_FALSE(errText.empty());

    const std::filesystem::path blockedDir = dir.root / "blocked";
    std::error_code ec;
    std::filesystem::create_directories(blockedDir / "grid_recon.obj", ec);
    EXPECT_EQ(runCli({ input.string(), "--out-dir", blockedDir.string() }, outText, errText), 3);
    EXPECT_TRUE(std::filesystem::is_directory(blockedDir / "grid_recon.obj"));
    EXPECT_FALSE(std::filesystem::exists(tmpSibling(blockedDir / "grid_recon.obj")));

    const std::filesystem::path nested = dir.root / "made" / "on" / "demand";
    EXPECT_EQ(runCli({ input.string(), "--out-dir", nested.string() }, outText, errText), 0);
    EXPECT_FALSE(outText.empty());
    const std::filesystem::path objPath = nested / "grid_recon.obj";
    const std::filesystem::path infoPath = nested / "grid.info";
    std::string objBytes;
    std::string infoBytes;
    EXPECT_TRUE(readText(objPath, objBytes) && objBytes == expected.objText);
    EXPECT_TRUE(readText(infoPath, infoBytes) && infoBytes == expected.infoText);
    EXPECT_FALSE(std::filesystem::exists(tmpSibling(objPath)));
    EXPECT_FALSE(std::filesystem::exists(tmpSibling(infoPath)));

    EXPECT_EQ(runCli({ input.string(), "--out-dir", nested.string() }, outText, errText), 0);
    std::string objAgain;
    std::string infoAgain;
    EXPECT_TRUE(readText(objPath, objAgain) && objAgain == objBytes);
    EXPECT_TRUE(readText(infoPath, infoAgain) && infoAgain == infoBytes);

    EXPECT_TRUE(writeText(objPath, expected.objText + std::string(10000, 'Z')));
    EXPECT_TRUE(writeText(infoPath, expected.infoText + std::string(10000, 'Z')));
    EXPECT_EQ(runCli({ input.string(), "--out-dir", nested.string() }, outText, errText), 0);
    std::string objTruncated;
    std::string infoTruncated;
    EXPECT_TRUE(readText(objPath, objTruncated) && objTruncated == expected.objText);
    EXPECT_TRUE(readText(infoPath, infoTruncated) && infoTruncated == expected.infoText);

    EXPECT_EQ(runCli({ input.string() }, outText, errText), 0);
    std::string besideObj;
    std::string besideInfo;
    EXPECT_TRUE(readText(dir.root / "grid_recon.obj", besideObj) && besideObj == expected.objText);
    EXPECT_TRUE(readText(dir.root / "grid.info", besideInfo) && besideInfo == expected.infoText);

    mr::LodBuildParams oneLod;
    oneLod.clusterTriangles = 8;
    mr::ReconResult expectedOne;
    EXPECT_TRUE(mr::reconstructFromPlyText(gridText, oneLod, expectedOne, error));
    const std::filesystem::path refusedDir = dir.root / "refused";
    EXPECT_EQ(runCli({ "--cluster-size", "8", input.string(), "--lod-max", "1", "--out-dir", refusedDir.string() }, outText, errText), 1);
    EXPECT_FALSE(std::filesystem::exists(refusedDir));
    const std::filesystem::path oneDir = dir.root / "one";
    EXPECT_EQ(runCli({ "--cluster-size", "8", input.string(), "--out-dir", oneDir.string() }, outText, errText), 0);
    std::string oneInfo;
    EXPECT_TRUE(readText(oneDir / "grid.info", oneInfo) && oneInfo == expectedOne.infoText);
    EXPECT_TRUE(oneInfo.starts_with("("));
    EXPECT_TRUE(expected.infoText.starts_with("("));
    EXPECT_TRUE(oneInfo.find("Number of LODs") == std::string::npos && expected.infoText.find("cluster Infos by LOD") == std::string::npos);

    {
        mr::Options options;
        options.input = input;
        options.outDir = dir.root / "direct";
        const mr::MeshBakeOutcome outcome = mr::bakeMesh(options);
        EXPECT_TRUE(outcome.failure == mr::MeshBakeFailure::None);
        EXPECT_TRUE(outcome.error.empty());
        EXPECT_TRUE(outcome.objPath == mr::objOutputPath(options));
        EXPECT_TRUE(outcome.infoPath == mr::infoOutputPath(options));
        EXPECT_TRUE(outcome.result.objText == expected.objText && outcome.result.infoText == expected.infoText);
        std::string directObj;
        EXPECT_TRUE(readText(outcome.objPath, directObj) && directObj == expected.objText);
    }

    std::string gridAfter;
    EXPECT_TRUE(readText(input, gridAfter) && gridAfter == gridText);
}

TEST(meshrecon_invariant_apply_meshlet_window_copies_an_over_window_fan_once_per_cluster)
{
    mr::PreparedMesh mesh = lineMesh(70);
    mr::LodChain chain;
    chain.levels.push_back(mr::LodLevel{ 2, 64 * 3 + 9, 0 });
    chain.clusters.resize(2);
    chain.clusters[0].indices = sharedRimFanIndices(0, 64);
    chain.clusters[1].indices = { 66, 67, 68, 68, 67, 69, 1, 2, 3 };
    chain.dag.clusters.resize(1);
    chain.dag.clusters[0].indices = sharedRimFanIndices(0, 64);
    const mr::PreparedMesh before = mesh;
    const mr::LodChain beforeChain = chain;

    std::vector<uint32_t> table;
    std::vector<uint32_t> locals;
    mr::buildMeshletWindowTable(beforeChain.clusters[0].indices, table, locals);
    const size_t copiesPerFan = table.size() - 66;
    EXPECT_TRUE(copiesPerFan > 0);

    meshlet::encodedMeshlet rejected;
    EXPECT_TRUE(meshlet::encodeMeshlet(beforeChain.clusters[0].indices, 70, rejected) == meshlet::encodeResult::spanExceeded);

    std::string error = "stale";
    EXPECT_TRUE(mr::applyMeshletWindow(mesh, chain, error));
    EXPECT_TRUE(error.empty());
    const std::string violation = windowRewriteViolation(before, beforeChain, mesh, chain);
    if (!violation.empty())
    {
        RECON_FAIL("fan window rewrite: " + violation);
    }
    EXPECT_EQ(mesh.positions.size(), size_t{ 70 } + 2 * copiesPerFan);
    EXPECT_TRUE(chain.clusters[1].indices == beforeChain.clusters[1].indices);
    uint32_t highestLodFan = 0;
    for (const uint32_t index : chain.clusters[0].indices)
    {
        highestLodFan = (std::max)(highestLodFan, index);
    }
    uint32_t lowestDagCopy = UINT32_MAX;
    for (const uint32_t index : chain.dag.clusters[0].indices)
    {
        if (index >= 70)
        {
            lowestDagCopy = (std::min)(lowestDagCopy, index);
        }
    }
    EXPECT_EQ(static_cast<size_t>(highestLodFan), size_t{ 70 } + copiesPerFan - 1);
    EXPECT_EQ(static_cast<size_t>(lowestDagCopy), size_t{ 70 } + copiesPerFan);
    EXPECT_TRUE(lodZeroCoverageViolation(chain, 70, mesh.positions.size()).empty());
    EXPECT_EQ(copiesOutsideLodZero(chain, 70, mesh.positions.size()), copiesPerFan);

    const mr::PreparedMesh once = mesh;
    const mr::LodChain onceChain = chain;
    EXPECT_TRUE(mr::applyMeshletWindow(mesh, chain, error));
    EXPECT_TRUE(samePositions(mesh.positions, once.positions));
    EXPECT_TRUE(samePositions(mesh.normals, once.normals));
    EXPECT_TRUE(sameChain(chain, onceChain));
    EXPECT_TRUE(chain.dag.clusters[0].indices == onceChain.dag.clusters[0].indices);
}

TEST(meshrecon_invariant_property_apply_meshlet_window_on_random_grid_bakes)
{
    const auto property = [] {
        const uint32_t columns = static_cast<uint32_t>(*rc::gen::inRange(1, 21));
        const uint32_t rows = static_cast<uint32_t>(*rc::gen::inRange(1, 21));
        const uint32_t bump = static_cast<uint32_t>(*rc::gen::inRange(0, 5));
        mr::LodBuildParams params;
        params.clusterTriangles = mr::CLUSTER_TRIANGLE_MULTIPLE * static_cast<uint32_t>(*rc::gen::inRange(1, 17));
        const mr::PlyMesh grid = gridMesh(columns, rows, 1.0, bump);

        mr::PreparedMesh before;
        mr::LodChain beforeChain;
        std::string error;
        RC_ASSERT(bakeBeforeWindow(plyTextOf(grid.positions, grid.triangles), params, before, beforeChain, error));

        mr::PreparedMesh mesh = before;
        mr::LodChain chain = beforeChain;
        RC_ASSERT(mr::applyMeshletWindow(mesh, chain, error));
        RC_ASSERT(error.empty());
        const std::string violation = windowRewriteViolation(before, beforeChain, mesh, chain);
        if (!violation.empty())
        {
            RC_FAIL(violation);
        }

        const mr::PreparedMesh once = mesh;
        const mr::LodChain onceChain = chain;
        RC_ASSERT(mr::applyMeshletWindow(mesh, chain, error));
        RC_ASSERT(samePositions(mesh.positions, once.positions));
        RC_ASSERT(sameChain(chain, onceChain));
        for (size_t i = 0; i < chain.dag.clusters.size(); ++i)
        {
            RC_ASSERT(chain.dag.clusters[i].indices == onceChain.dag.clusters[i].indices);
        }

        mr::PreparedMesh moved = before;
        for (mr::Vec3d& p : moved.positions)
        {
            p = mr::Vec3d{ p.x + 100.0, p.y - 3.0, p.z };
        }
        mr::LodChain movedChain = beforeChain;
        RC_ASSERT(mr::applyMeshletWindow(moved, movedChain, error));
        RC_ASSERT(moved.positions.size() == once.positions.size());
        for (size_t i = 0; i < chain.clusters.size(); ++i)
        {
            RC_ASSERT(movedChain.clusters[i].indices == onceChain.clusters[i].indices);
        }
        for (size_t i = 0; i < chain.dag.clusters.size(); ++i)
        {
            RC_ASSERT(movedChain.dag.clusters[i].indices == onceChain.dag.clusters[i].indices);
        }
    };
    EXPECT_PROPERTY("applyMeshletWindow on a baked grid: originals untouched, every changed slot is a fresh cluster-local copy of its source, every LOD and DAG cluster encodes ok, applying twice adds nothing, and moving the vertices does not change the rewrite", property);
}

TEST(meshrecon_invariant_apply_meshlet_window_on_the_sphere_bake_keeps_geometry)
{
    std::string plyText;
    std::string error;
    if (!mr::readTextFile(SPHERE_PLY, plyText, error))
    {
        RECON_FAIL("cannot read ../tools/baker/assets/sphere.ply (run Tests.exe from Game): " + error);
        return;
    }
    mr::PreparedMesh before;
    mr::LodChain beforeChain;
    if (!bakeBeforeWindow(plyText, mr::LodBuildParams{}, before, beforeChain, error))
    {
        RECON_FAIL("unwindowed sphere bake failed: " + error);
        return;
    }
    mr::ReconResult result;
    if (!mr::reconstructFromPlyText(plyText, mr::LodBuildParams{}, result, error))
    {
        RECON_FAIL("reconstructFromPlyText failed on sphere.ply: " + error);
        return;
    }
    const std::string violation = windowRewriteViolation(before, beforeChain, result.mesh, result.chain);
    if (!violation.empty())
    {
        RECON_FAIL("sphere window rewrite: " + violation);
    }
    EXPECT_TRUE(mr::validateLodChain(mr::toClusterVertices(before), before.triangles.size(), mr::LodBuildParams{}, beforeChain).empty());
    const std::string coverage = lodZeroCoverageViolation(result.chain, before.positions.size(), result.mesh.positions.size());
    if (!coverage.empty())
    {
        RECON_FAIL("sphere baked LOD 0 coverage: " + coverage);
    }
    EXPECT_TRUE(objMismatch(result.objText, result.mesh, mr::collectLodTriangles(result.chain)).empty());
}

TEST(meshrecon_fuzz_apply_meshlet_window_rejects_bad_meshes_and_clusters)
{
    struct badCase
    {
        std::string name;
        mr::PreparedMesh mesh;
        mr::LodChain chain;
    };
    const auto withLod = [](const uint32_t vertexCount, const std::vector<uint32_t>& lod, const std::vector<uint32_t>& dag) {
        badCase c;
        c.mesh = lineMesh(vertexCount);
        c.chain.clusters.resize(1);
        c.chain.clusters[0].indices = lod;
        if (!dag.empty())
        {
            c.chain.dag.clusters.resize(1);
            c.chain.dag.clusters[0].indices = dag;
        }
        return c;
    };
    std::vector<uint32_t> sixtyFive;
    for (uint32_t i = 0; i < 65 * 3; ++i)
    {
        sixtyFive.push_back(i % 5);
    }
    std::vector<badCase> cases;
    cases.push_back(withLod(5, { 0, 1, 2 }, {}));
    cases.back().name = "one normal missing";
    cases.back().mesh.normals.pop_back();
    cases.push_back(withLod(5, { 0, 1, 2 }, {}));
    cases.back().name = "one extra normal";
    cases.back().mesh.normals.push_back(mr::Vec3d{});
    cases.push_back(withLod(5, { 0, 1, 5 }, {}));
    cases.back().name = "LOD index == vertex count";
    cases.push_back(withLod(5, { 0, 1, 2 }, { 0, 1, UINT32_MAX }));
    cases.back().name = "DAG index UINT32_MAX";
    cases.push_back(withLod(5, {}, {}));
    cases.back().name = "empty LOD cluster";
    cases.push_back(withLod(5, { 0, 1, 2, 3 }, {}));
    cases.back().name = "LOD cluster of 4 indices";
    cases.push_back(withLod(5, sixtyFive, {}));
    cases.back().name = "LOD cluster of 65 triangles";
    cases.push_back(withLod(5, { 0, 1, 2 }, { 0, 1 }));
    cases.back().name = "DAG cluster of 2 indices";
    cases.push_back(withLod(0, { 0, 0, 0 }, {}));
    cases.back().name = "no vertices";

    for (badCase& c : cases)
    {
        std::string error;
        if (mr::applyMeshletWindow(c.mesh, c.chain, error))
        {
            RECON_FAIL(c.name + ": applyMeshletWindow accepted it");
        }
        else if (error.empty())
        {
            RECON_FAIL(c.name + ": rejected without an error message");
        }
    }

    mr::PreparedMesh empty;
    mr::LodChain emptyChain;
    std::string error = "stale";
    EXPECT_TRUE(mr::applyMeshletWindow(empty, emptyChain, error));
    EXPECT_TRUE(error.empty());
    EXPECT_TRUE(empty.positions.empty() && empty.normals.empty());
    EXPECT_TRUE(isEmptyChain(emptyChain));
}
