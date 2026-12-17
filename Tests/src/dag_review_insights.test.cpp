#include "property_harness.hpp"

#include <lod_builder.hpp>
#include <mesh_recon.hpp>
#include <mesh_recon_cli.hpp>
#include <render/buffer.hpp>
#include <render/mesh.hpp>
#include <system/config.hpp>

#include <algorithm>
#include <bit>
#include <cfloat>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <random>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#define DAG_INSIGHT_FAIL(message) ::test::recordFailure(__FILE__, __LINE__, (message))

namespace buf
{
    bool loadMeshInfo(std::string fileName, ::meshData* meshData, uint vertexCount);
}

namespace
{
    namespace mr = meshrecon;

    constexpr double CONTRACT_RELATIVE_TOLERANCE = 1.0001;
    constexpr double CONTRACT_ABSOLUTE_TOLERANCE = 1e-5;
    constexpr uint NO_BVH_GROUP = 0xFFFFFFFFu;
    constexpr float TERMINAL_ERROR_LIMIT = 3.0e38f;
    constexpr float PROJECTED_DISTANCE_FLOOR = 1e-4f;
    constexpr int BOUNDARY_ULP_MARGIN = 4;

    const std::filesystem::path SPHERE_PLY = "../tools/baker/assets/sphere.ply";
    const std::filesystem::path BUNNY_PLY = "../tools/baker/assets/bunny.ply";
    const std::filesystem::path MODEL_DIR = "data/asset/model";
    const std::filesystem::path SHADER_HELPER = "data/shader/source/include/helper.hlsli";

    bool readWholeFile(const std::filesystem::path& path, std::string& out)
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

    double centerDistance(const float a[3], const float b[3])
    {
        const double dx = static_cast<double>(b[0]) - static_cast<double>(a[0]);
        const double dy = static_cast<double>(b[1]) - static_cast<double>(a[1]);
        const double dz = static_cast<double>(b[2]) - static_cast<double>(a[2]);
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    }

    double childReach(const float outerCenter[3], const float innerCenter[3], const float innerRadius)
    {
        return centerDistance(outerCenter, innerCenter) + static_cast<double>(innerRadius);
    }

    bool withinContract(const double reach, const float outerRadius)
    {
        return reach <= static_cast<double>(outerRadius) * CONTRACT_RELATIVE_TOLERANCE + CONTRACT_ABSOLUTE_TOLERANCE;
    }

    std::string bakerEnclosureViolation(const mr::ClusterDag& dag)
    {
        for (size_t i = 0; i < dag.clusters.size(); ++i)
        {
            const mr::DagCluster& cluster = dag.clusters[i];
            if (cluster.group >= dag.groups.size() || cluster.childGroup >= dag.groups.size())
            {
                return std::format("cluster {} group {} or childGroup {} out of range", i, cluster.group, cluster.childGroup);
            }
            const mr::DagSphere& outer = dag.groups[cluster.group].bounds;
            const mr::DagSphere& inner = dag.groups[cluster.childGroup].bounds;
            const double reach = childReach(outer.center, inner.center, inner.radius);
            if (!withinContract(reach, outer.radius))
            {
                return std::format("cluster {}: group {} radius {} does not enclose childGroup {} (reach {})", i, cluster.group, outer.radius, cluster.childGroup, reach);
            }
        }
        return {};
    }

    std::string engineEnclosureViolation(const buf::meshDag& dag)
    {
        for (size_t i = 0; i < dag.clusters.size(); ++i)
        {
            const buf::meshDagCluster& cluster = dag.clusters[i];
            if (cluster.group >= dag.groups.size() || cluster.childGroup >= dag.groups.size())
            {
                return std::format("cluster {} group {} or childGroup {} out of range", i, cluster.group, cluster.childGroup);
            }
            const buf::meshDagGroup& outer = dag.groups[cluster.group];
            const buf::meshDagGroup& inner = dag.groups[cluster.childGroup];
            const double reach = childReach(outer.sphereCenter, inner.sphereCenter, inner.sphereRadius);
            if (!withinContract(reach, outer.sphereRadius))
            {
                return std::format("cluster {}: group {} radius {} does not enclose childGroup {} (reach {})", i, cluster.group, outer.sphereRadius, cluster.childGroup, reach);
            }
        }
        return {};
    }

    struct bakedDag
    {
        mr::PreparedMesh mesh;
        std::vector<mr::ClusterVertex> vertices;
        mr::LodChain chain;
        mr::LodBuildParams params;
    };

    bool bakeDag(const mr::PlyMesh& ply, const mr::LodBuildParams& params, bakedDag& out, std::string& error)
    {
        out = bakedDag{};
        out.params = params;
        if (!mr::prepareMesh(ply, out.mesh, error))
        {
            return false;
        }
        out.vertices = mr::toClusterVertices(out.mesh);
        const std::vector<uint32_t> indices = mr::flattenTriangles(out.mesh.triangles);
        if (!mr::buildLodChain(out.vertices, indices, params, out.chain, error))
        {
            return false;
        }
        mr::ClusterDag dag;
        if (!mr::buildClusterDag(out.vertices, out.chain, params, dag, error))
        {
            return false;
        }
        out.chain.dag = std::move(dag);
        mr::computeClusterBoxes(out.vertices, out.chain);
        return true;
    }

    bool bakePlyFile(const std::filesystem::path& path, bakedDag& out, std::string& error)
    {
        out = bakedDag{};
        std::string text;
        if (!mr::readTextFile(path, text, error))
        {
            return false;
        }
        mr::ReconResult result;
        if (!mr::reconstructFromPlyText(text, mr::LodBuildParams{}, result, error))
        {
            return false;
        }
        out.mesh = std::move(result.mesh);
        out.vertices = mr::toClusterVertices(out.mesh);
        out.chain = std::move(result.chain);
        out.params = mr::LodBuildParams{};
        return true;
    }

    mr::PlyMesh heightGrid(const uint32_t columns, const uint32_t rows, const double cellSize, const std::vector<int>& heights)
    {
        mr::PlyMesh mesh;
        const uint32_t stride = columns + 1;
        for (uint32_t r = 0; r <= rows; ++r)
        {
            for (uint32_t c = 0; c <= columns; ++c)
            {
                const size_t slot = static_cast<size_t>(r) * stride + c;
                const int height = heights.empty() ? 0 : heights[slot % heights.size()];
                mesh.positions.push_back(mr::Vec3d{ static_cast<double>(c) * cellSize, static_cast<double>(r) * cellSize, static_cast<double>(height) * cellSize * 0.25 });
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

    std::vector<int> patternHeights(const uint32_t count, const uint32_t seed)
    {
        std::vector<int> heights(count);
        for (uint32_t i = 0; i < count; ++i)
        {
            heights[i] = static_cast<int>((i * 7u + (i / 13u) * 11u + seed) % 5u);
        }
        return heights;
    }

    bool bakeFixedGrid(bakedDag& out, std::string& error)
    {
        constexpr uint32_t side = 24;
        return bakeDag(heightGrid(side, side, 1.0, patternHeights((side + 1) * (side + 1), 3)), mr::LodBuildParams{}, out, error);
    }

    struct namedBake
    {
        std::string name;
        bakedDag bake;
    };

    std::vector<namedBake> mutationBakes()
    {
        std::vector<namedBake> bakes;
        std::string error;
        namedBake sphere{ "sphere.ply", {} };
        if (!bakePlyFile(SPHERE_PLY, sphere.bake, error))
        {
            DAG_INSIGHT_FAIL("cannot bake ../tools/baker/assets/sphere.ply (run Tests.exe from Game): " + error);
        }
        else
        {
            bakes.push_back(std::move(sphere));
        }
        namedBake grid{ "24x24 grid", {} };
        if (!bakeFixedGrid(grid.bake, error))
        {
            DAG_INSIGHT_FAIL("cannot bake the 24x24 grid: " + error);
        }
        else
        {
            bakes.push_back(std::move(grid));
        }
        return bakes;
    }

    struct parentTarget
    {
        bool found = false;
        size_t group = 0;
        double maxReach = 0.0;
    };

    parentTarget lastParentGroup(const mr::ClusterDag& dag)
    {
        parentTarget target;
        if (dag.clusters.empty())
        {
            return target;
        }
        target.found = true;
        target.group = dag.clusters.back().group;
        for (const mr::DagCluster& cluster : dag.clusters)
        {
            if (cluster.group == target.group)
            {
                const mr::DagSphere& outer = dag.groups[cluster.group].bounds;
                const mr::DagSphere& inner = dag.groups[cluster.childGroup].bounds;
                target.maxReach = (std::max)(target.maxReach, childReach(outer.center, inner.center, inner.radius));
            }
        }
        return target;
    }

    float stepFloat(float value, const int steps)
    {
        const float direction = steps >= 0 ? (std::numeric_limits<float>::infinity)() : 0.0f;
        const int count = steps >= 0 ? steps : -steps;
        for (int i = 0; i < count; ++i)
        {
            value = std::nextafter(value, direction);
        }
        return value;
    }

    float smallestEnclosingRadius(const double maxReach)
    {
        float radius = static_cast<float>((maxReach - CONTRACT_ABSOLUTE_TOLERANCE) / CONTRACT_RELATIVE_TOLERANCE);
        radius = (std::max)(radius, 0.0f);
        while (!withinContract(maxReach, radius))
        {
            radius = stepFloat(radius, 1);
        }
        while (radius > 0.0f && withinContract(maxReach, stepFloat(radius, -1)))
        {
            radius = stepFloat(radius, -1);
        }
        return radius;
    }

    bool setGroupRadius(mr::ClusterDag& dag, const size_t group, const float radius)
    {
        dag.groups[group].bounds.radius = radius;
        bool leafFound = false;
        for (mr::DagBvhNode& node : dag.bvh)
        {
            if (node.group == group)
            {
                node.bounds.radius = radius;
                leafFound = true;
            }
        }
        return leafFound;
    }

    std::string infoTextOf(const bakedDag& bake, const mr::LodChain& chain)
    {
        return mr::formatInfo(chain, bake.mesh.extentLength);
    }

    bool sameLods(const buf::meshInfoRecord& a, const buf::meshInfoRecord& b)
    {
        if (a.lodNum != b.lodNum || a.lods.size() != b.lods.size() || a.clusters.size() != b.clusters.size())
        {
            return false;
        }
        for (size_t i = 0; i < a.lods.size(); ++i)
        {
            if (a.lods[i].clusterCount != b.lods[i].clusterCount || a.lods[i].totalIndicesCount != b.lods[i].totalIndicesCount)
            {
                return false;
            }
        }
        return true;
    }

    struct realDag
    {
        std::string name;
        bool loaded = false;
        buf::meshInfoRecord record;
        std::vector<float> minOwn;
    };

    realDag loadRealDag(const std::string& fileName)
    {
        realDag out;
        out.name = fileName;
        std::string text;
        if (!readWholeFile(MODEL_DIR / fileName, text))
        {
            return out;
        }
        if (!buf::parseMeshInfoText(text, out.record) || out.record.dag.groups.empty() || out.record.dag.bvhNodes.empty())
        {
            return out;
        }
        out.minOwn = buf::dagBvhMinOwnErrors(out.record.dag);
        out.loaded = true;
        return out;
    }

    const std::vector<realDag>& realDags()
    {
        static const std::vector<realDag> dags = { loadRealDag("sphere.info"), loadRealDag("bunny.info") };
        return dags;
    }

    bool realDagsLoaded()
    {
        bool all = true;
        for (const realDag& dag : realDags())
        {
            if (!dag.loaded)
            {
                DAG_INSIGHT_FAIL("data/asset/model/" + dag.name + " has no parsable DAG with a BVH (run Tests.exe from Game)");
                all = false;
            }
        }
        return all;
    }

    std::vector<float> subtreeOwnErrors(const buf::meshDag& dag, const size_t root)
    {
        std::vector<float> errors;
        std::vector<size_t> stack{ root };
        while (!stack.empty())
        {
            const size_t index = stack.back();
            stack.pop_back();
            const buf::meshDagBvhNode& node = dag.bvhNodes[index];
            if (node.group != NO_BVH_GROUP)
            {
                const buf::meshDagGroup& group = dag.groups[node.group];
                for (uint k = 0; k < group.clusterCount; ++k)
                {
                    if (group.level == 0)
                    {
                        errors.push_back(0.0f);
                    }
                    else
                    {
                        const buf::meshDagCluster& cluster = dag.clusters[static_cast<size_t>(group.clusterOffset) + k];
                        errors.push_back(dag.groups[cluster.childGroup].error);
                    }
                }
                continue;
            }
            for (uint k = 0; k < node.childCount; ++k)
            {
                stack.push_back(static_cast<size_t>(node.childOffset) + k);
            }
        }
        return errors;
    }

    float expectedMinOwn(const buf::meshDag& dag, const size_t node)
    {
        const std::vector<float> errors = subtreeOwnErrors(dag, node);
        if (errors.empty())
        {
            return 0.0f;
        }
        return *std::ranges::min_element(errors);
    }

    std::string minOwnViolation(const buf::meshDag& dag, const std::vector<float>& minOwn)
    {
        if (minOwn.size() != dag.bvhNodes.size())
        {
            return std::format("dagBvhMinOwnErrors returned {} values for {} nodes", minOwn.size(), dag.bvhNodes.size());
        }
        for (size_t i = 0; i < dag.bvhNodes.size(); ++i)
        {
            const std::vector<float> errors = subtreeOwnErrors(dag, i);
            for (const float own : errors)
            {
                if (!(minOwn[i] <= own))
                {
                    return std::format("node {}: minOwn {} exceeds the own error {} of a cluster beneath it", i, minOwn[i], own);
                }
            }
            const float expected = errors.empty() ? 0.0f : *std::ranges::min_element(errors);
            if (minOwn[i] != expected)
            {
                return std::format("node {}: minOwn {} is not the minimum {} of the own errors beneath it", i, minOwn[i], expected);
            }
            const buf::meshDagBvhNode& node = dag.bvhNodes[i];
            if (node.group != NO_BVH_GROUP && dag.groups[node.group].level == 0 && minOwn[i] != 0.0f)
            {
                return std::format("node {}: level-0 leaf has minOwn {} instead of 0", i, minOwn[i]);
            }
        }
        return {};
    }

    using splitRng = std::mt19937_64;

    uint32_t below(splitRng& rng, const uint32_t n)
    {
        return n == 0 ? 0u : static_cast<uint32_t>(rng() % n);
    }

    float randomError(splitRng& rng)
    {
        const uint32_t pick = below(rng, 16);
        if (pick == 0)
        {
            return 0.0f;
        }
        if (pick == 1)
        {
            return (std::numeric_limits<float>::max)();
        }
        if (pick == 2)
        {
            return 1.0f;
        }
        return static_cast<float>(below(rng, 100000)) / 64.0f;
    }

    struct pendingNode
    {
        size_t index = 0;
        std::vector<uint32_t> groups;
        uint32_t depth = 0;
    };

    void buildRandomTree(buf::meshDag& dag, const size_t root, std::vector<uint32_t> groups, splitRng& rng)
    {
        std::vector<pendingNode> work;
        work.push_back(pendingNode{ root, std::move(groups), 0 });
        while (!work.empty())
        {
            pendingNode item = std::move(work.back());
            work.pop_back();
            const size_t count = item.groups.size();
            const bool forceLeaf = item.depth >= 6;
            if (count == 1 && (forceLeaf || below(rng, 4) != 0))
            {
                dag.bvhNodes[item.index].group = item.groups.front();
                dag.bvhNodes[item.index].childOffset = 0;
                dag.bvhNodes[item.index].childCount = 0;
                continue;
            }
            uint32_t fanout = 1;
            if (count > 1)
            {
                const uint32_t maxFan = static_cast<uint32_t>((std::min)(count, static_cast<size_t>(DAG_BVH_MAX_WIDTH)));
                fanout = 2 + below(rng, maxFan - 1);
            }
            std::vector<size_t> sizes(fanout, 1);
            for (size_t extra = fanout; extra < count; ++extra)
            {
                sizes[below(rng, fanout)] += 1;
            }
            const size_t childOffset = dag.bvhNodes.size();
            dag.bvhNodes.resize(childOffset + fanout);
            dag.bvhNodes[item.index].group = NO_BVH_GROUP;
            dag.bvhNodes[item.index].childOffset = static_cast<uint>(childOffset);
            dag.bvhNodes[item.index].childCount = fanout;
            size_t cursor = 0;
            for (uint32_t k = 0; k < fanout; ++k)
            {
                std::vector<uint32_t> slice(item.groups.begin() + static_cast<std::ptrdiff_t>(cursor), item.groups.begin() + static_cast<std::ptrdiff_t>(cursor + sizes[k]));
                cursor += sizes[k];
                work.push_back(pendingNode{ childOffset + k, std::move(slice), item.depth + 1 });
            }
        }
    }

    buf::meshDag syntheticDag(const std::vector<uint32_t>& groupsPerLevel, const uint64_t seed)
    {
        splitRng rng(seed);
        buf::meshDag dag;
        dag.levelCount = static_cast<uint>(groupsPerLevel.size());
        std::vector<std::vector<uint32_t>> levelGroups(groupsPerLevel.size());
        for (size_t level = 0; level < groupsPerLevel.size(); ++level)
        {
            for (uint32_t j = 0; j < groupsPerLevel[level]; ++j)
            {
                buf::meshDagGroup group{};
                group.level = static_cast<uint>(level);
                group.error = randomError(rng);
                group.sphereRadius = 1.0f;
                levelGroups[level].push_back(static_cast<uint32_t>(dag.groups.size()));
                dag.groups.push_back(group);
            }
        }
        for (size_t g = 0; g < dag.groups.size(); ++g)
        {
            buf::meshDagGroup& group = dag.groups[g];
            if (group.level == 0)
            {
                group.clusterOffset = static_cast<uint>(dag.leaves.size());
                group.clusterCount = 1 + below(rng, 3);
                for (uint k = 0; k < group.clusterCount; ++k)
                {
                    dag.leaves.push_back(buf::meshDagLeaf{ static_cast<uint>(g), static_cast<uint>(dag.leaves.size()) });
                }
                continue;
            }
            const std::vector<uint32_t>& children = levelGroups[group.level - 1];
            group.clusterOffset = static_cast<uint>(dag.clusters.size());
            group.clusterCount = below(rng, 4);
            for (uint k = 0; k < group.clusterCount; ++k)
            {
                buf::meshDagCluster cluster{};
                cluster.group = static_cast<uint>(g);
                cluster.childGroup = children[below(rng, static_cast<uint32_t>(children.size()))];
                cluster.indexCount = 3;
                dag.clusters.push_back(cluster);
            }
        }
        dag.bvhNodes.resize(groupsPerLevel.size());
        for (size_t level = 0; level < groupsPerLevel.size(); ++level)
        {
            std::vector<uint32_t> groups = levelGroups[level];
            std::shuffle(groups.begin(), groups.end(), rng);
            buildRandomTree(dag, level, std::move(groups), rng);
        }
        return dag;
    }

    std::vector<uint32_t> genGroupsPerLevel()
    {
        const int levels = *rc::gen::inRange(1, 6);
        std::vector<uint32_t> groupsPerLevel;
        for (int i = 0; i < levels; ++i)
        {
            groupsPerLevel.push_back(static_cast<uint32_t>(*rc::gen::inRange(1, 20)));
        }
        return groupsPerLevel;
    }

    buf::meshDag shuffledClusters(const buf::meshDag& dag, const uint64_t seed)
    {
        buf::meshDag out = dag;
        splitRng rng(seed);
        std::shuffle(out.clusters.begin(), out.clusters.end(), rng);
        return out;
    }

    bool sameFloats(const std::vector<float>& a, const std::vector<float>& b)
    {
        if (a.size() != b.size())
        {
            return false;
        }
        for (size_t i = 0; i < a.size(); ++i)
        {
            if (std::bit_cast<uint32_t>(a[i]) != std::bit_cast<uint32_t>(b[i]))
            {
                return false;
            }
        }
        return true;
    }

    bool readShaderConstant(const std::string& text, const std::string_view name, float& out)
    {
        const std::string key = std::format("static const float {} = ", name);
        const size_t at = text.find(key);
        if (at == std::string::npos)
        {
            return false;
        }
        const char* first = text.data() + at + key.size();
        const char* last = text.data() + text.size();
        const auto [ptr, ec] = std::from_chars(first, last, out);
        return ec == std::errc() && ptr != first;
    }

    struct shaderSlack
    {
        bool loaded = false;
        float prune = 0.0f;
        float ownSkip = 0.0f;
    };

    const shaderSlack& shaderSlacks()
    {
        static const shaderSlack slack = [] {
            shaderSlack s;
            std::string text;
            if (readWholeFile(SHADER_HELPER, text))
            {
                s.loaded = readShaderConstant(text, "DAG_BVH_PRUNE_SLACK", s.prune) && readShaderConstant(text, "DAG_BVH_OWN_SKIP_SLACK", s.ownSkip);
            }
            return s;
        }();
        return slack;
    }

    struct cameraView
    {
        float scale[3] = { 1.0f, 1.0f, 1.0f };
        float translate[3] = {};
        float camera[3] = {};
        float threshold = 1.0f;
    };

    float maxScaleOf(const cameraView& view)
    {
        return (std::max)(view.scale[0], (std::max)(view.scale[1], view.scale[2]));
    }

    void toWorld(const float center[3], const cameraView& view, float world[3])
    {
        for (int k = 0; k < 3; ++k)
        {
            world[k] = center[k] * view.scale[k] + view.translate[k];
        }
    }

    float cameraDistance(const float center[3], const cameraView& view)
    {
        float world[3] = {};
        toWorld(center, view, world);
        const float dx = world[0] - view.camera[0];
        const float dy = world[1] - view.camera[1];
        const float dz = world[2] - view.camera[2];
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    }

    float projectedError(const float center[3], const float radius, const float error, const cameraView& view)
    {
        const float s = maxScaleOf(view);
        const float distanceToSurface = (std::max)(cameraDistance(center, view) - radius * s, PROJECTED_DISTANCE_FLOOR);
        return error * s / distanceToSurface;
    }

    float groupProjectedError(const buf::meshDagGroup& group, const cameraView& view)
    {
        return projectedError(group.sphereCenter, group.sphereRadius, group.error, view);
    }

    bool parentRefines(const buf::meshDagGroup& parent, const cameraView& view)
    {
        return parent.error >= TERMINAL_ERROR_LIMIT || groupProjectedError(parent, view) > view.threshold;
    }

    size_t slotCount(const buf::meshDag& dag)
    {
        return dag.leaves.size() + dag.clusters.size();
    }

    bool slotSelected(const buf::meshDag& dag, const size_t slot, const cameraView& view)
    {
        const float origin[3] = {};
        if (slot < dag.leaves.size())
        {
            const bool selfAcceptable = projectedError(origin, 0.0f, 0.0f, view) <= view.threshold;
            return parentRefines(dag.groups[dag.leaves[slot].group], view) && selfAcceptable;
        }
        const buf::meshDagCluster& cluster = dag.clusters[slot - dag.leaves.size()];
        const bool selfAcceptable = groupProjectedError(dag.groups[cluster.childGroup], view) <= view.threshold;
        return parentRefines(dag.groups[cluster.group], view) && selfAcceptable;
    }

    std::vector<uint8_t> walkEmitted(const buf::meshDag& dag, const std::vector<float>& minOwn, const cameraView& view, const bool ownSkip, const shaderSlack& slack)
    {
        std::vector<uint8_t> emitted(slotCount(dag), 0);
        const float s = maxScaleOf(view);
        for (size_t root = 0; root < dag.levelCount; ++root)
        {
            std::vector<size_t> stack{ root };
            while (!stack.empty())
            {
                const size_t index = stack.back();
                stack.pop_back();
                const buf::meshDagBvhNode& node = dag.bvhNodes[index];
                const bool refines = node.error >= TERMINAL_ERROR_LIMIT || projectedError(node.sphereCenter, node.sphereRadius, node.error, view) > view.threshold * slack.prune;
                const float frustumRadius = (node.sphereRadius * DAG_SPHERE_RELATIVE_TOLERANCE + DAG_SPHERE_ABSOLUTE_TOLERANCE) * s;
                const float farDistance = (std::max)(cameraDistance(node.sphereCenter, view) + frustumRadius, PROJECTED_DISTANCE_FLOOR);
                const bool ownTooCoarse = minOwn[index] * s / farDistance > view.threshold * slack.ownSkip;
                if (!refines || (ownSkip && ownTooCoarse))
                {
                    continue;
                }
                if (node.group != NO_BVH_GROUP)
                {
                    const buf::meshDagGroup& group = dag.groups[node.group];
                    const size_t base = group.level == 0 ? group.clusterOffset : dag.leaves.size() + group.clusterOffset;
                    for (uint k = 0; k < group.clusterCount; ++k)
                    {
                        emitted[base + k] = 1;
                    }
                    continue;
                }
                for (uint k = 0; k < node.childCount; ++k)
                {
                    stack.push_back(static_cast<size_t>(node.childOffset) + k);
                }
            }
        }
        return emitted;
    }

    struct cutOutcome
    {
        size_t selected = 0;
        size_t emittedWithSkip = 0;
        size_t emittedWithoutSkip = 0;
        std::string violation;
    };

    cutOutcome evaluateCut(const realDag& mesh, const cameraView& view, const shaderSlack& slack)
    {
        cutOutcome outcome;
        const buf::meshDag& dag = mesh.record.dag;
        const std::vector<uint8_t> withSkip = walkEmitted(dag, mesh.minOwn, view, true, slack);
        const std::vector<uint8_t> withoutSkip = walkEmitted(dag, mesh.minOwn, view, false, slack);
        for (size_t slot = 0; slot < slotCount(dag); ++slot)
        {
            const bool selected = slotSelected(dag, slot, view);
            outcome.selected += selected ? 1 : 0;
            outcome.emittedWithSkip += withSkip[slot];
            outcome.emittedWithoutSkip += withoutSkip[slot];
            if (outcome.violation.empty() && selected && withSkip[slot] == 0)
            {
                outcome.violation = std::format("{}: selected slot {} is not emitted by the walk with the own-error skip", mesh.name, slot);
            }
            if (outcome.violation.empty() && selected && withoutSkip[slot] == 0)
            {
                outcome.violation = std::format("{}: selected slot {} is not emitted by the walk without the own-error skip", mesh.name, slot);
            }
            if (outcome.violation.empty() && withSkip[slot] != 0 && withoutSkip[slot] == 0)
            {
                outcome.violation = std::format("{}: slot {} is emitted with the skip but not without it", mesh.name, slot);
            }
        }
        if (outcome.violation.empty() && outcome.selected == 0)
        {
            outcome.violation = std::format("{}: the cut is empty", mesh.name);
        }
        return outcome;
    }

    std::string projectedOrderViolation(const realDag& mesh, const cameraView& view)
    {
        const buf::meshDag& dag = mesh.record.dag;
        for (size_t i = 0; i < dag.clusters.size(); ++i)
        {
            const buf::meshDagCluster& cluster = dag.clusters[i];
            const float child = groupProjectedError(dag.groups[cluster.childGroup], view);
            const float parent = groupProjectedError(dag.groups[cluster.group], view);
            if (!(child <= parent))
            {
                return std::format("{}: cluster {} projErr(childGroup {})={} > projErr(group {})={}", mesh.name, i, cluster.childGroup, child, cluster.group, parent);
            }
        }
        return {};
    }

    std::string closerCameraViolation(const realDag& mesh, const cameraView& view, const float lambda)
    {
        const buf::meshDag& dag = mesh.record.dag;
        for (size_t g = 0; g < dag.groups.size(); ++g)
        {
            const buf::meshDagGroup& group = dag.groups[g];
            if (group.error >= TERMINAL_ERROR_LIMIT)
            {
                continue;
            }
            float world[3] = {};
            toWorld(group.sphereCenter, view, world);
            cameraView closer = view;
            for (int k = 0; k < 3; ++k)
            {
                closer.camera[k] = world[k] + (view.camera[k] - world[k]) * lambda;
            }
            const float before = groupProjectedError(group, view);
            const float after = groupProjectedError(group, closer);
            if (!(after >= before))
            {
                return std::format("{}: group {} projErr dropped from {} to {} when the camera moved closer by {}", mesh.name, g, before, after, lambda);
            }
        }
        return {};
    }

    cameraView genCameraView(const realDag& mesh)
    {
        const buf::meshDagGroup& top = mesh.record.dag.groups.back();
        const float extent = (std::max)(top.sphereRadius, 1e-3f);
        cameraView view;
        for (int k = 0; k < 3; ++k)
        {
            view.scale[k] = static_cast<float>(*rc::gen::inRange(25, 401)) / 100.0f;
        }
        for (int k = 0; k < 3; ++k)
        {
            view.translate[k] = static_cast<float>(*rc::gen::inRange(-1000, 1001)) * extent / 100.0f;
        }
        const float spread = *rc::gen::element(0.5f, 2.0f, 10.0f, 100.0f) * extent * maxScaleOf(view);
        float world[3] = {};
        toWorld(top.sphereCenter, view, world);
        for (int k = 0; k < 3; ++k)
        {
            view.camera[k] = world[k] + static_cast<float>(*rc::gen::inRange(-1000, 1001)) / 1000.0f * spread;
        }
        view.threshold = std::pow(10.0f, static_cast<float>(*rc::gen::inRange(-700, 101)) / 100.0f);
        return view;
    }

    std::vector<cameraView> fixedCameraViews(const realDag& mesh)
    {
        const buf::meshDagGroup& top = mesh.record.dag.groups.back();
        std::vector<cameraView> views;
        for (const float distanceFactor : { 0.0f, 0.5f, 1.0f, 2.0f, 5.0f, 20.0f, 100.0f })
        {
            for (const float threshold : { 1e-6f, 1e-5f, 1e-4f, 1e-3f, 1e-2f, 1e-1f, 1.0f })
            {
                cameraView view;
                view.camera[0] = top.sphereCenter[0] + top.sphereRadius * distanceFactor;
                view.camera[1] = top.sphereCenter[1];
                view.camera[2] = top.sphereCenter[2];
                view.threshold = threshold;
                views.push_back(view);
            }
        }
        return views;
    }

    buf::meshDag handBuiltMalformedDag()
    {
        buf::meshDag dag;
        dag.levelCount = 2;
        buf::meshDagGroup g0{};
        g0.level = 0;
        g0.clusterOffset = 0;
        g0.clusterCount = 1;
        g0.error = 1.0f;
        buf::meshDagGroup g1{};
        g1.level = 1;
        g1.clusterOffset = 0;
        g1.clusterCount = 0;
        g1.error = 5.0f;
        buf::meshDagGroup g2{};
        g2.level = 1;
        g2.clusterOffset = 0;
        g2.clusterCount = 1;
        g2.error = 7.0f;
        buf::meshDagGroup g3{};
        g3.level = 1;
        g3.clusterOffset = 1;
        g3.clusterCount = 1;
        g3.error = 9.0f;
        dag.groups = { g0, g1, g2, g3 };
        dag.leaves = { buf::meshDagLeaf{ 0, 0 } };

        buf::meshDagCluster ownedByG2{};
        ownedByG2.group = 2;
        ownedByG2.childGroup = 0;
        buf::meshDagCluster childOutOfRange{};
        childOutOfRange.group = 3;
        childOutOfRange.childGroup = 99;
        buf::meshDagCluster groupOutOfRange{};
        groupOutOfRange.group = 77;
        groupOutOfRange.childGroup = 0;
        dag.clusters = { ownedByG2, childOutOfRange, groupOutOfRange };

        auto leaf = [](const uint group) {
            buf::meshDagBvhNode node{};
            node.group = group;
            return node;
        };
        auto internal = [](const uint childOffset, const uint childCount) {
            buf::meshDagBvhNode node{};
            node.group = NO_BVH_GROUP;
            node.childOffset = childOffset;
            node.childCount = childCount;
            return node;
        };
        dag.bvhNodes = {
            internal(1, 5),
            leaf(0),
            leaf(1),
            leaf(2),
            leaf(3),
            leaf(1234),
            internal(7, 1),
            leaf(2),
            internal(20, 2),
            internal(10, 0),
        };
        return dag;
    }

    mr::DagBvhNode bvhLeafFor(const mr::ClusterDag& dag, const uint32_t group)
    {
        mr::DagBvhNode node;
        node.bounds = dag.groups[group].bounds;
        node.error = dag.groups[group].error;
        node.group = group;
        return node;
    }

    mr::DagBvhNode bvhInternalOver(const mr::ClusterDag& dag, const uint32_t group, const uint32_t childOffset)
    {
        mr::DagBvhNode node;
        node.bounds = dag.groups[group].bounds;
        node.error = dag.groups[group].error;
        node.group = mr::DAG_BVH_NO_GROUP;
        node.childOffset = childOffset;
        node.childCount = 1;
        return node;
    }

    bool sphereBvhWithChainOnLevelZero(const mr::ClusterDag& dag, const bool childBeforeParent, std::vector<mr::DagBvhNode>& out)
    {
        out.clear();
        const uint32_t levels = mr::dagLevelCount(dag);
        if (levels < 2 || dag.groups.size() != levels)
        {
            return false;
        }
        out.push_back(bvhInternalOver(dag, 0, childBeforeParent ? levels + 1 : levels));
        for (uint32_t g = 1; g < levels; ++g)
        {
            out.push_back(bvhLeafFor(dag, g));
        }
        if (childBeforeParent)
        {
            out.push_back(bvhLeafFor(dag, 0));
            out.push_back(bvhInternalOver(dag, 0, levels));
        }
        else
        {
            out.push_back(bvhInternalOver(dag, 0, levels + 1));
            out.push_back(bvhLeafFor(dag, 0));
        }
        return true;
    }
}

TEST(dagInsight_invariant_baked_sample_meshes_group_sphere_encloses_child_group_spheres)
{
    for (const std::filesystem::path& ply : { SPHERE_PLY, BUNNY_PLY })
    {
        bakedDag bake;
        std::string error;
        if (!bakePlyFile(ply, bake, error))
        {
            DAG_INSIGHT_FAIL(std::format("cannot bake {} (run Tests.exe from Game): {}", ply.string(), error));
            continue;
        }
        const mr::ClusterDag& dag = bake.chain.dag;
        if (dag.clusters.empty())
        {
            DAG_INSIGHT_FAIL(ply.string() + ": the bake has no DAG clusters, the enclosure claim is not reached");
            continue;
        }
        const std::string violation = bakerEnclosureViolation(dag);
        if (!violation.empty())
        {
            DAG_INSIGHT_FAIL(ply.string() + ": " + violation);
        }
        EXPECT_TRUE(mr::validateClusterDag(bake.vertices, bake.chain, bake.params).empty());
    }
}

TEST(dagInsight_invariant_committed_info_dags_group_sphere_encloses_child_group_spheres)
{
    if (!realDagsLoaded())
    {
        return;
    }
    for (const realDag& mesh : realDags())
    {
        if (mesh.record.dag.clusters.empty())
        {
            DAG_INSIGHT_FAIL(mesh.name + ": no DAG clusters");
            continue;
        }
        const std::string violation = engineEnclosureViolation(mesh.record.dag);
        if (!violation.empty())
        {
            DAG_INSIGHT_FAIL(mesh.name + ": " + violation);
        }
    }
}

TEST(dagInsight_invariant_property_random_grid_bakes_enclose_and_load_in_the_engine)
{
    const auto property = [] {
        const uint32_t columns = static_cast<uint32_t>(*rc::gen::inRange(4, 33));
        const uint32_t rows = static_cast<uint32_t>(*rc::gen::inRange(4, 33));
        const double cellSize = *rc::gen::element(0.01, 1.0, 50.0);
        const std::vector<int> heights = *rc::gen::container<std::vector<int>>(static_cast<size_t>(columns + 1) * (rows + 1), rc::gen::inRange(0, 5));
        mr::LodBuildParams params;
        params.clusterTriangles = mr::CLUSTER_TRIANGLE_MULTIPLE * static_cast<uint32_t>(*rc::gen::inRange(2, 17));

        bakedDag bake;
        std::string error;
        const bool baked = bakeDag(heightGrid(columns, rows, cellSize, heights), params, bake, error);
        if (!baked)
        {
            RC_LOG() << "bake failed: " << error << "\n";
        }
        RC_ASSERT(baked);
        const std::string bakerViolation = bakerEnclosureViolation(bake.chain.dag);
        if (!bakerViolation.empty())
        {
            RC_LOG() << bakerViolation << "\n";
        }
        RC_ASSERT(bakerViolation.empty());
        const std::string chainViolation = mr::validateLodChain(bake.vertices, bake.mesh.triangles.size(), params, bake.chain);
        if (!chainViolation.empty())
        {
            RC_LOG() << chainViolation << "\n";
        }
        RC_ASSERT(chainViolation.empty());

        buf::meshInfoRecord record;
        RC_ASSERT(buf::parseMeshInfoText(infoTextOf(bake, bake.chain), record));
        RC_ASSERT(!bake.chain.dag.bvh.empty());
        if (record.dagStatus != buf::MESH_DAG_LOADED)
        {
            RC_LOG() << "dagStatus " << static_cast<int>(record.dagStatus) << " instead of MESH_DAG_LOADED\n";
        }
        RC_ASSERT(record.dagStatus == buf::MESH_DAG_LOADED);
        RC_ASSERT(record.dag.bvhNodes.size() == bake.chain.dag.bvh.size());
        RC_ASSERT(record.dag.groups.size() == bake.chain.dag.groups.size());
        RC_ASSERT(record.dag.clusters.size() == bake.chain.dag.clusters.size());
        RC_ASSERT(engineEnclosureViolation(record.dag).empty());
    };
    EXPECT_PROPERTY("every group sphere of a baked random height grid encloses its childGroup spheres within reach <= r*1.0001 + 1e-5, the bake validates, and the engine loads the DAG", property);
}

TEST(dagInsight_fuzz_baker_validation_rejects_inflated_child_group_sphere)
{
    for (const namedBake& item : mutationBakes())
    {
        const mr::ClusterDag& dag = item.bake.chain.dag;
        if (dag.clusters.empty())
        {
            DAG_INSIGHT_FAIL(item.name + ": no DAG clusters to mutate");
            continue;
        }
        const mr::DagCluster& cluster = dag.clusters[dag.clusters.size() / 2];
        const mr::DagSphere& outer = dag.groups[cluster.group].bounds;
        const mr::DagSphere& inner = dag.groups[cluster.childGroup].bounds;
        mr::LodChain mutated = item.bake.chain;
        mutated.dag.groups[cluster.childGroup].bounds.radius = outer.radius * 2.0f + static_cast<float>(centerDistance(outer.center, inner.center)) + 1.0f;

        const std::string violation = mr::validateClusterDag(item.bake.vertices, mutated, item.bake.params);
        if (violation.find("does not enclose") == std::string::npos)
        {
            DAG_INSIGHT_FAIL(std::format("{}: inflating childGroup {} past group {} gave '{}' instead of a 'does not enclose' message", item.name, cluster.childGroup, cluster.group, violation));
        }
        EXPECT_FALSE(mr::validateLodChain(item.bake.vertices, item.bake.mesh.triangles.size(), item.bake.params, mutated).empty());
    }
}

TEST(dagInsight_fuzz_baker_validation_rejects_shrunken_group_sphere)
{
    for (const namedBake& item : mutationBakes())
    {
        const parentTarget target = lastParentGroup(item.bake.chain.dag);
        if (!target.found)
        {
            DAG_INSIGHT_FAIL(item.name + ": no DAG clusters to mutate");
            continue;
        }
        const float justBelow = stepFloat(smallestEnclosingRadius(target.maxReach), -BOUNDARY_ULP_MARGIN);
        const float original = item.bake.chain.dag.groups[target.group].bounds.radius;
        for (const float radius : { original * 0.5f, justBelow, 0.0f })
        {
            mr::LodChain mutated = item.bake.chain;
            setGroupRadius(mutated.dag, target.group, radius);
            const std::string violation = mr::validateClusterDag(item.bake.vertices, mutated, item.bake.params);
            if (violation.empty())
            {
                DAG_INSIGHT_FAIL(std::format("{}: group {} radius {} (max child reach {}) passed validateClusterDag", item.name, target.group, radius, target.maxReach));
            }
        }
    }
}

TEST(dagInsight_fuzz_engine_parse_rejects_dag_with_shrunken_group_sphere_and_keeps_tolerance_band)
{
    for (const namedBake& item : mutationBakes())
    {
        const parentTarget target = lastParentGroup(item.bake.chain.dag);
        if (!target.found)
        {
            DAG_INSIGHT_FAIL(item.name + ": no DAG clusters to mutate");
            continue;
        }
        buf::meshInfoRecord control;
        if (!buf::parseMeshInfoText(infoTextOf(item.bake, item.bake.chain), control) || control.dag.groups.empty())
        {
            DAG_INSIGHT_FAIL(item.name + ": the unmutated bake does not load with a DAG");
            continue;
        }

        const float original = item.bake.chain.dag.groups[target.group].bounds.radius;
        const float boundary = smallestEnclosingRadius(target.maxReach);
        const float inBand = (std::min)(stepFloat(boundary, BOUNDARY_ULP_MARGIN), original);
        if (!(static_cast<double>(inBand) < target.maxReach))
        {
            DAG_INSIGHT_FAIL(std::format("{}: the tolerance band radius {} is not below the reach {}", item.name, inBand, target.maxReach));
        }
        mr::LodChain accepted = item.bake.chain;
        if (!setGroupRadius(accepted.dag, target.group, inBand))
        {
            DAG_INSIGHT_FAIL(std::format("{}: group {} has no BVH leaf", item.name, target.group));
            continue;
        }
        buf::meshInfoRecord acceptedRecord;
        const bool acceptedParsed = buf::parseMeshInfoText(infoTextOf(item.bake, accepted), acceptedRecord);
        if (!acceptedParsed || acceptedRecord.dag.groups.empty())
        {
            DAG_INSIGHT_FAIL(std::format("{}: group {} radius {} inside the tolerance band (reach {}) was rejected by the engine", item.name, target.group, inBand, target.maxReach));
        }

        for (const float radius : { stepFloat(boundary, -BOUNDARY_ULP_MARGIN), original * 0.5f })
        {
            mr::LodChain mutated = item.bake.chain;
            setGroupRadius(mutated.dag, target.group, radius);
            buf::meshInfoRecord record;
            const bool parsed = buf::parseMeshInfoText(infoTextOf(item.bake, mutated), record);
            if (parsed && !record.dag.groups.empty())
            {
                DAG_INSIGHT_FAIL(std::format("{}: group {} radius {} (max child reach {}) was accepted by the engine DAG parse", item.name, target.group, radius, target.maxReach));
            }
        }
    }
}

TEST(dagInsight_fuzz_engine_mesh_with_non_enclosing_dag_still_loads_without_the_dag)
{
    for (const namedBake& item : mutationBakes())
    {
        const parentTarget target = lastParentGroup(item.bake.chain.dag);
        if (!target.found)
        {
            DAG_INSIGHT_FAIL(item.name + ": no DAG clusters to mutate");
            continue;
        }
        buf::meshInfoRecord control;
        if (!buf::parseMeshInfoText(infoTextOf(item.bake, item.bake.chain), control))
        {
            DAG_INSIGHT_FAIL(item.name + ": the unmutated bake does not load");
            continue;
        }
        mr::LodChain mutated = item.bake.chain;
        setGroupRadius(mutated.dag, target.group, mutated.dag.groups[target.group].bounds.radius * 0.5f);
        buf::meshInfoRecord record;
        const bool parsed = buf::parseMeshInfoText(infoTextOf(item.bake, mutated), record);
        if (!parsed)
        {
            DAG_INSIGHT_FAIL(item.name + ": a .info whose DAG fails the enclosure check is rejected as a whole; the contract says the mesh loads without a DAG");
            continue;
        }
        EXPECT_TRUE(record.dag.groups.empty());
        EXPECT_TRUE(sameLods(record, control));
    }
}

TEST(dagInsight_fuzz_engine_parse_rejects_bvh_child_stored_before_its_parent)
{
    bakedDag bake;
    std::string error;
    if (!bakePlyFile(SPHERE_PLY, bake, error))
    {
        DAG_INSIGHT_FAIL("cannot bake ../tools/baker/assets/sphere.ply (run Tests.exe from Game): " + error);
        return;
    }

    mr::LodChain forward = bake.chain;
    if (!sphereBvhWithChainOnLevelZero(bake.chain.dag, false, forward.dag.bvh))
    {
        DAG_INSIGHT_FAIL("sphere.ply bake is not one group per level; the BVH layout cannot be crafted");
        return;
    }
    buf::meshInfoRecord forwardRecord;
    const bool forwardParsed = buf::parseMeshInfoText(infoTextOf(bake, forward), forwardRecord);
    EXPECT_TRUE(forwardParsed && !forwardRecord.dag.bvhNodes.empty());
    if (forwardParsed && !forwardRecord.dag.bvhNodes.empty())
    {
        const std::vector<float> minOwn = buf::dagBvhMinOwnErrors(forwardRecord.dag);
        EXPECT_TRUE(minOwnViolation(forwardRecord.dag, minOwn).empty());
    }

    mr::LodChain backward = bake.chain;
    sphereBvhWithChainOnLevelZero(bake.chain.dag, true, backward.dag.bvh);
    buf::meshInfoRecord backwardRecord;
    const bool backwardParsed = buf::parseMeshInfoText(infoTextOf(bake, backward), backwardRecord);
    if (backwardParsed && !backwardRecord.dag.bvhNodes.empty())
    {
        DAG_INSIGHT_FAIL("the engine accepts a DAG BVH whose internal node stores its child at a lower index than itself; dagBvhMinOwnErrors then trips TC_ASSERT(childOffset > index) at upload instead of falling back to 0");
    }
}

TEST(dagInsight_invariant_min_own_error_is_exact_subtree_minimum_on_committed_info)
{
    if (!realDagsLoaded())
    {
        return;
    }
    for (const realDag& mesh : realDags())
    {
        const std::string violation = minOwnViolation(mesh.record.dag, mesh.minOwn);
        if (!violation.empty())
        {
            DAG_INSIGHT_FAIL(mesh.name + ": " + violation);
        }
        size_t positive = 0;
        for (const float value : mesh.minOwn)
        {
            positive += value > 0.0f ? 1 : 0;
        }
        if (positive == 0)
        {
            DAG_INSIGHT_FAIL(mesh.name + ": no BVH node has a positive minOwn, the skip claim is not reached");
        }
    }
}

TEST(dagInsight_invariant_property_min_own_error_is_exact_subtree_minimum_on_random_dags)
{
    const auto property = [] {
        const std::vector<uint32_t> groupsPerLevel = genGroupsPerLevel();
        const uint64_t seed = *rc::gen::arbitrary<uint64_t>();
        const buf::meshDag dag = syntheticDag(groupsPerLevel, seed);
        const std::vector<float> minOwn = buf::dagBvhMinOwnErrors(dag);
        const std::string violation = minOwnViolation(dag, minOwn);
        if (!violation.empty())
        {
            RC_LOG() << "seed=" << seed << " levels=" << groupsPerLevel.size() << ": " << violation << "\n";
        }
        RC_ASSERT(violation.empty());
    };
    EXPECT_PROPERTY("on random DAGs and random BVH trees (children after parents), every node's minOwn is the exact minimum of the own errors of the clusters beneath it, 0 for level-0 and cluster-less leaves", property);
}

TEST(dagInsight_commutativity_property_min_own_error_ignores_cluster_order)
{
    const auto property = [] {
        const std::vector<uint32_t> groupsPerLevel = genGroupsPerLevel();
        const uint64_t seed = *rc::gen::arbitrary<uint64_t>();
        const uint64_t shuffleSeed = *rc::gen::arbitrary<uint64_t>();
        const buf::meshDag dag = syntheticDag(groupsPerLevel, seed);
        const std::vector<float> original = buf::dagBvhMinOwnErrors(dag);
        const std::vector<float> again = buf::dagBvhMinOwnErrors(dag);
        const std::vector<float> permuted = buf::dagBvhMinOwnErrors(shuffledClusters(dag, shuffleSeed));
        RC_ASSERT(sameFloats(original, again));
        RC_ASSERT(sameFloats(original, permuted));
    };
    EXPECT_PROPERTY("dagBvhMinOwnErrors is repeatable and gives bit-identical values when the cluster records are permuted", property);
}

TEST(dagInsight_commutativity_min_own_error_ignores_cluster_order_on_committed_info)
{
    if (!realDagsLoaded())
    {
        return;
    }
    for (const realDag& mesh : realDags())
    {
        for (const uint64_t seed : { 1ull, 7ull, 0x9E3779B97F4A7C15ull })
        {
            const std::vector<float> permuted = buf::dagBvhMinOwnErrors(shuffledClusters(mesh.record.dag, seed));
            if (!sameFloats(mesh.minOwn, permuted))
            {
                DAG_INSIGHT_FAIL(std::format("{}: permuting the clusters with seed {} changed minOwn", mesh.name, seed));
            }
        }
    }
}

TEST(dagInsight_fuzz_min_own_error_degenerate_inputs_fall_back_to_zero)
{
    EXPECT_TRUE(buf::dagBvhMinOwnErrors(buf::meshDag{}).empty());

    buf::meshDag noBvh = handBuiltMalformedDag();
    noBvh.bvhNodes.clear();
    EXPECT_TRUE(buf::dagBvhMinOwnErrors(noBvh).empty());

    const buf::meshDag dag = handBuiltMalformedDag();
    const std::vector<float> minOwn = buf::dagBvhMinOwnErrors(dag);
    const std::vector<float> expected = { 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f };
    EXPECT_EQ(minOwn.size(), expected.size());
    if (minOwn.size() == expected.size())
    {
        for (size_t i = 0; i < expected.size(); ++i)
        {
            if (minOwn[i] != expected[i])
            {
                DAG_INSIGHT_FAIL(std::format("hand-built malformed DAG node {}: minOwn {} expected {}", i, minOwn[i], expected[i]));
            }
        }
    }
}

TEST(dagInsight_fuzz_property_min_own_error_random_malformed_indices_never_crash)
{
    const auto property = [] {
        const uint64_t seed = *rc::gen::arbitrary<uint64_t>();
        splitRng rng(seed);
        buf::meshDag dag;
        const uint32_t groupCount = below(rng, 12);
        for (uint32_t g = 0; g < groupCount; ++g)
        {
            buf::meshDagGroup group{};
            group.level = below(rng, 3);
            group.error = randomError(rng);
            dag.groups.push_back(group);
        }
        const uint32_t clusterCount = below(rng, 24);
        for (uint32_t c = 0; c < clusterCount; ++c)
        {
            buf::meshDagCluster cluster{};
            cluster.group = below(rng, groupCount + 4);
            cluster.childGroup = below(rng, groupCount + 4);
            dag.clusters.push_back(cluster);
        }
        const uint32_t nodeCount = below(rng, 24);
        for (uint32_t i = 0; i < nodeCount; ++i)
        {
            buf::meshDagBvhNode node{};
            if (below(rng, 2) == 0)
            {
                node.group = below(rng, groupCount + 4);
            }
            else
            {
                node.group = NO_BVH_GROUP;
                node.childOffset = i + 1 + below(rng, nodeCount + 4);
                node.childCount = below(rng, DAG_BVH_MAX_WIDTH + 2);
            }
            dag.bvhNodes.push_back(node);
        }
        const std::vector<float> minOwn = buf::dagBvhMinOwnErrors(dag);
        RC_ASSERT(minOwn.size() == dag.bvhNodes.size());
        for (size_t i = 0; i < minOwn.size(); ++i)
        {
            RC_ASSERT(minOwn[i] >= 0.0f);
            const buf::meshDagBvhNode& node = dag.bvhNodes[i];
            if (node.group != NO_BVH_GROUP && node.group >= dag.groups.size())
            {
                RC_ASSERT(minOwn[i] == 0.0f);
            }
            if (node.group == NO_BVH_GROUP && (node.childCount == 0 || static_cast<uint64_t>(node.childOffset) + node.childCount > dag.bvhNodes.size()))
            {
                RC_ASSERT(minOwn[i] == 0.0f);
            }
            if (node.group != NO_BVH_GROUP && node.group < dag.groups.size() && dag.groups[node.group].level == 0)
            {
                RC_ASSERT(minOwn[i] == 0.0f);
            }
        }
    };
    EXPECT_PROPERTY("random malformed DAGs (out-of-range groups, childGroups, leaf groups, child spans, empty internal nodes) never crash dagBvhMinOwnErrors and fall back to 0", property);
}

TEST(dagInsight_invariant_own_error_skip_keeps_the_cut_on_fixed_cameras)
{
    if (!realDagsLoaded())
    {
        return;
    }
    const shaderSlack& slack = shaderSlacks();
    if (!slack.loaded)
    {
        DAG_INSIGHT_FAIL("cannot read DAG_BVH_PRUNE_SLACK / DAG_BVH_OWN_SKIP_SLACK from data/shader/source/include/helper.hlsli (run Tests.exe from Game)");
        return;
    }
    EXPECT_EQ(slack.prune, DAG_BVH_PRUNE_SLACK);
    for (const realDag& mesh : realDags())
    {
        bool skipReduced = false;
        for (const cameraView& view : fixedCameraViews(mesh))
        {
            const cutOutcome outcome = evaluateCut(mesh, view, slack);
            if (!outcome.violation.empty())
            {
                DAG_INSIGHT_FAIL(std::format("camera ({}, {}, {}) t={}: {}", view.camera[0], view.camera[1], view.camera[2], view.threshold, outcome.violation));
            }
            const std::string order = projectedOrderViolation(mesh, view);
            if (!order.empty())
            {
                DAG_INSIGHT_FAIL(std::format("camera ({}, {}, {}) t={}: {}", view.camera[0], view.camera[1], view.camera[2], view.threshold, order));
            }
            skipReduced = skipReduced || outcome.emittedWithSkip < outcome.emittedWithoutSkip;
        }
        if (!skipReduced)
        {
            DAG_INSIGHT_FAIL(mesh.name + ": the own-error skip never removed a cluster on the fixed cameras, the claim is not reached");
        }
    }
}

TEST(dagInsight_metamorphic_property_own_error_skip_never_changes_the_selected_cut)
{
    if (!realDagsLoaded())
    {
        return;
    }
    const shaderSlack& slack = shaderSlacks();
    if (!slack.loaded)
    {
        DAG_INSIGHT_FAIL("cannot read the DAG BVH slack constants from data/shader/source/include/helper.hlsli (run Tests.exe from Game)");
        return;
    }
    const auto property = [&slack] {
        const realDag& mesh = realDags()[static_cast<size_t>(*rc::gen::inRange(0, static_cast<int>(realDags().size())))];
        const cameraView view = genCameraView(mesh);
        const cutOutcome outcome = evaluateCut(mesh, view, slack);
        if (!outcome.violation.empty())
        {
            RC_LOG() << "camera (" << view.camera[0] << ", " << view.camera[1] << ", " << view.camera[2] << ") t=" << view.threshold << ": " << outcome.violation << "\n";
        }
        RC_ASSERT(outcome.violation.empty());
    };
    EXPECT_PROPERTY("for random cameras, scales and thresholds on the committed sphere/bunny DAGs, every exactly selected cluster is emitted by the BVH walk with and without the own-error skip, the skip only removes, and the cut is never empty", property);
}

TEST(dagInsight_metamorphic_property_child_group_projected_error_never_exceeds_group)
{
    if (!realDagsLoaded())
    {
        return;
    }
    const auto property = [] {
        const realDag& mesh = realDags()[static_cast<size_t>(*rc::gen::inRange(0, static_cast<int>(realDags().size())))];
        const cameraView view = genCameraView(mesh);
        const float lambda = static_cast<float>(*rc::gen::inRange(10, 91)) / 100.0f;
        std::string violation = projectedOrderViolation(mesh, view);
        if (violation.empty())
        {
            violation = closerCameraViolation(mesh, view, lambda);
        }
        if (!violation.empty())
        {
            RC_LOG() << "camera (" << view.camera[0] << ", " << view.camera[1] << ", " << view.camera[2] << "): " << violation << "\n";
        }
        RC_ASSERT(violation.empty());
    };
    EXPECT_PROPERTY("for random cameras, projErr(childGroup) <= projErr(group) for every DAG cluster, and moving the camera closer to a group never lowers its projected error", property);
}

namespace
{
    constexpr std::string_view DAG_SECTION_KEY = "\nCluster DAG version : ";
    constexpr std::string_view BVH_SECTION_KEY = "\nCluster BVH version : ";

    const char* dagStatusName(const buf::MESH_DAG_STATUS status)
    {
        switch (status)
        {
        case buf::MESH_DAG_NONE:
            return "MESH_DAG_NONE";
        case buf::MESH_DAG_LOADED:
            return "MESH_DAG_LOADED";
        case buf::MESH_DAG_BVH_DROPPED:
            return "MESH_DAG_BVH_DROPPED";
        case buf::MESH_DAG_DROPPED:
            return "MESH_DAG_DROPPED";
        default:
            return "unknown MESH_DAG_STATUS";
        }
    }

    bool sameFloatBits(const float a, const float b)
    {
        return std::bit_cast<uint32_t>(a) == std::bit_cast<uint32_t>(b);
    }

    bool sameFloat3Bits(const float a[3], const float b[3])
    {
        return sameFloatBits(a[0], b[0]) && sameFloatBits(a[1], b[1]) && sameFloatBits(a[2], b[2]);
    }

    std::string dagCoreDifference(const buf::meshDag& a, const buf::meshDag& b)
    {
        if (a.levelCount != b.levelCount)
        {
            return std::format("levelCount {} vs {}", a.levelCount, b.levelCount);
        }
        if (a.groups.size() != b.groups.size() || a.leaves.size() != b.leaves.size() || a.clusters.size() != b.clusters.size())
        {
            return std::format("groups/leaves/clusters {}/{}/{} vs {}/{}/{}", a.groups.size(), a.leaves.size(), a.clusters.size(), b.groups.size(), b.leaves.size(), b.clusters.size());
        }
        for (size_t i = 0; i < a.groups.size(); ++i)
        {
            const buf::meshDagGroup& x = a.groups[i];
            const buf::meshDagGroup& y = b.groups[i];
            const bool same = x.level == y.level && x.clusterOffset == y.clusterOffset && x.clusterCount == y.clusterCount && sameFloat3Bits(x.sphereCenter, y.sphereCenter) && sameFloatBits(x.sphereRadius, y.sphereRadius) && sameFloatBits(x.error, y.error);
            if (!same)
            {
                return std::format("group {} differs", i);
            }
        }
        for (size_t i = 0; i < a.leaves.size(); ++i)
        {
            if (a.leaves[i].group != b.leaves[i].group || a.leaves[i].lod0Cluster != b.leaves[i].lod0Cluster)
            {
                return std::format("leaf {} differs", i);
            }
        }
        for (size_t i = 0; i < a.clusters.size(); ++i)
        {
            const buf::meshDagCluster& x = a.clusters[i];
            const buf::meshDagCluster& y = b.clusters[i];
            const bool same = x.group == y.group && x.childGroup == y.childGroup && x.indexOffset == y.indexOffset && x.indexCount == y.indexCount && sameFloat3Bits(x.sphereCenter, y.sphereCenter) && sameFloatBits(x.sphereRadius, y.sphereRadius) && sameFloat3Bits(x.aabbCenter, y.aabbCenter) && sameFloat3Bits(x.aabbHalfExtent, y.aabbHalfExtent);
            if (!same)
            {
                return std::format("cluster {} differs", i);
            }
        }
        if (a.indices != b.indices)
        {
            return std::format("indices differ ({} vs {})", a.indices.size(), b.indices.size());
        }
        return {};
    }

    bool dagFullyEmpty(const buf::meshDag& dag)
    {
        return dag.levelCount == 0 && dag.groups.empty() && dag.leaves.empty() && dag.clusters.empty() && dag.indices.empty() && dag.bvhNodes.empty();
    }

    std::string baseDifference(const buf::meshInfoRecord& a, const buf::meshInfoRecord& b)
    {
        if (!sameLods(a, b))
        {
            return "LOD table differs";
        }
        if (!sameFloat3Bits(a.halfExtent, b.halfExtent))
        {
            return "halfExtent differs";
        }
        for (size_t i = 0; i < a.clusters.size(); ++i)
        {
            const buf::meshInfoCluster& x = a.clusters[i];
            const buf::meshInfoCluster& y = b.clusters[i];
            if (x.indexCount != y.indexCount || !sameFloat3Bits(x.sphereCenter, y.sphereCenter) || !sameFloatBits(x.sphereRadius, y.sphereRadius) || !sameFloat3Bits(x.aabbCenter, y.aabbCenter) || !sameFloat3Bits(x.aabbHalfExtent, y.aabbHalfExtent))
            {
                return std::format("base cluster {} differs", i);
            }
        }
        return {};
    }

    bool rewriteLineField(const std::string& text, const std::string_view label, const size_t field, const int64_t delta, std::string& out)
    {
        const size_t at = text.find(label);
        if (at == std::string::npos)
        {
            return false;
        }
        size_t cursor = at + label.size();
        const size_t lineEnd = text.find('\n', cursor);
        if (lineEnd == std::string::npos)
        {
            return false;
        }
        for (size_t k = 0; k < field; ++k)
        {
            const size_t comma = text.find(", ", cursor);
            if (comma == std::string::npos || comma > lineEnd)
            {
                return false;
            }
            cursor = comma + 2;
        }
        size_t fieldEnd = text.find(',', cursor);
        if (fieldEnd == std::string::npos || fieldEnd > lineEnd)
        {
            fieldEnd = lineEnd;
        }
        while (fieldEnd > cursor && text[fieldEnd - 1] == '\r')
        {
            --fieldEnd;
        }
        int64_t value = 0;
        const auto [ptr, ec] = std::from_chars(text.data() + cursor, text.data() + fieldEnd, value);
        if (ec != std::errc() || ptr != text.data() + fieldEnd)
        {
            return false;
        }
        out = text.substr(0, cursor) + std::to_string(value + delta) + text.substr(fieldEnd);
        return true;
    }

    std::string withoutLastLine(const std::string& text)
    {
        if (text.size() < 2)
        {
            return {};
        }
        const size_t previous = text.rfind('\n', text.size() - 2);
        return previous == std::string::npos ? std::string() : text.substr(0, previous + 1);
    }

    std::string withoutBvhSection(const std::string& text)
    {
        const size_t at = text.find(BVH_SECTION_KEY);
        return at == std::string::npos ? text : text.substr(0, at + 1);
    }

    struct textMutant
    {
        std::string name;
        std::string text;
    };

    void addTextMutant(std::vector<textMutant>& out, const std::string& name, const std::string& control, const std::string_view label, const size_t field, const int64_t delta)
    {
        std::string mutated;
        if (!rewriteLineField(control, label, field, delta, mutated))
        {
            DAG_INSIGHT_FAIL("cannot craft the '" + name + "' mutant: the label is missing from the baked .info text");
            return;
        }
        out.push_back(textMutant{ name, std::move(mutated) });
    }

    std::vector<textMutant> invalidBvhMutants(const bakedDag& bake, const std::string& control)
    {
        std::vector<textMutant> out;
        const mr::ClusterDag& dag = bake.chain.dag;
        const uint32_t levels = mr::dagLevelCount(dag);

        for (size_t i = 0; i < dag.bvh.size(); ++i)
        {
            if (dag.bvh[i].group == mr::DAG_BVH_NO_GROUP)
            {
                continue;
            }
            mr::LodChain outOfRange = bake.chain;
            outOfRange.dag.bvh[i].group = static_cast<uint32_t>(dag.groups.size());
            out.push_back(textMutant{ std::format("leaf node {} group id == group count {}", i, dag.groups.size()), infoTextOf(bake, outOfRange) });

            mr::LodChain detached = bake.chain;
            detached.dag.bvh[i].bounds.radius = dag.bvh[i].bounds.radius * 2.0f + 1.0f;
            out.push_back(textMutant{ std::format("leaf node {} sphere differs from its group sphere", i), infoTextOf(bake, detached) });
            break;
        }

        for (size_t i = 0; i < dag.bvh.size(); ++i)
        {
            if (dag.bvh[i].group != mr::DAG_BVH_NO_GROUP)
            {
                continue;
            }
            mr::LodChain childless = bake.chain;
            childless.dag.bvh[i].childCount = 0;
            out.push_back(textMutant{ std::format("internal node {} with zero children", i), infoTextOf(bake, childless) });

            mr::LodChain intoRoots = bake.chain;
            intoRoots.dag.bvh[i].childOffset = 0;
            out.push_back(textMutant{ std::format("internal node {} pointing into the root range", i), infoTextOf(bake, intoRoots) });

            mr::LodChain pastEnd = bake.chain;
            pastEnd.dag.bvh[i].childOffset = static_cast<uint32_t>(dag.bvh.size());
            out.push_back(textMutant{ std::format("internal node {} children past the node array", i), infoTextOf(bake, pastEnd) });
            break;
        }

        if (!dag.bvh.empty())
        {
            mr::LodChain nanError = bake.chain;
            nanError.dag.bvh.back().error = (std::numeric_limits<float>::quiet_NaN)();
            out.push_back(textMutant{ "last BVH node error NaN", infoTextOf(bake, nanError) });

            mr::LodChain negativeRadius = bake.chain;
            negativeRadius.dag.bvh.front().bounds.radius = -1.0f;
            out.push_back(textMutant{ "first BVH root radius -1", infoTextOf(bake, negativeRadius) });
        }

        addTextMutant(out, "BVH version + 1", control, "Cluster BVH version : ", 0, 1);
        addTextMutant(out, "BVH width 0", control, "BVH Infos : ", 0, -static_cast<int64_t>(mr::DAG_BVH_NODE_WIDTH));
        addTextMutant(out, "BVH width + max", control, "BVH Infos : ", 0, static_cast<int64_t>(DAG_BVH_MAX_WIDTH));
        addTextMutant(out, std::format("BVH root count {} + 1", levels), control, "BVH Infos : ", 1, 1);
        if (levels > 1)
        {
            addTextMutant(out, std::format("BVH root count {} - 1", levels), control, "BVH Infos : ", 1, -1);
        }
        addTextMutant(out, "BVH node count + 1", control, "BVH Infos : ", 2, 1);
        addTextMutant(out, "BVH node count - 1", control, "BVH Infos : ", 2, -1);
        out.push_back(textMutant{ "last BVH node line truncated away", withoutLastLine(control) });
        return out;
    }

    std::vector<textMutant> invalidDagCoreMutants(const bakedDag& bake, const std::string& control)
    {
        std::vector<textMutant> out;
        const mr::ClusterDag& dag = bake.chain.dag;

        if (!dag.leaves.empty())
        {
            mr::LodChain leafOutOfRange = bake.chain;
            leafOutOfRange.dag.leaves.front().lod0Cluster = static_cast<uint32_t>(dag.leaves.size());
            out.push_back(textMutant{ std::format("leaf lod0Cluster == LOD0 cluster count {}", dag.leaves.size()), infoTextOf(bake, leafOutOfRange) });
        }
        if (dag.leaves.size() >= 2)
        {
            mr::LodChain duplicateLeaf = bake.chain;
            duplicateLeaf.dag.leaves[1].lod0Cluster = dag.leaves[0].lod0Cluster;
            out.push_back(textMutant{ "two leaves share one lod0Cluster", infoTextOf(bake, duplicateLeaf) });
        }
        if (!dag.clusters.empty())
        {
            mr::LodChain selfChild = bake.chain;
            selfChild.dag.clusters.front().childGroup = dag.clusters.front().group;
            out.push_back(textMutant{ "cluster childGroup == its own group", infoTextOf(bake, selfChild) });

            mr::LodChain groupOutOfRange = bake.chain;
            groupOutOfRange.dag.clusters.back().group = static_cast<uint32_t>(dag.groups.size());
            out.push_back(textMutant{ std::format("cluster group == group count {}", dag.groups.size()), infoTextOf(bake, groupOutOfRange) });
        }
        if (!dag.groups.empty())
        {
            mr::LodChain negativeError = bake.chain;
            negativeError.dag.groups.front().error = -1.0f;
            out.push_back(textMutant{ "group 0 error -1", infoTextOf(bake, negativeError) });
        }

        addTextMutant(out, "DAG version + 1", control, "Cluster DAG version : ", 0, 1);
        addTextMutant(out, "DAG level count + 1", control, "DAG Infos : ", 0, 1);
        addTextMutant(out, "DAG group count + 1", control, "DAG Infos : ", 1, 1);
        addTextMutant(out, "DAG leaf count - 1", control, "DAG Infos : ", 2, -1);
        addTextMutant(out, "DAG index total + 1", control, "DAG Infos : ", 4, 1);
        addTextMutant(out, "DAG index total - 1", control, "DAG Infos : ", 4, -1);
        const size_t indicesAt = control.find("indices :");
        if (indicesAt == std::string::npos)
        {
            DAG_INSIGHT_FAIL("the baked .info text has no 'indices :' label");
        }
        else
        {
            out.push_back(textMutant{ "file ends before the DAG indices", control.substr(0, indicesAt) });
        }
        const size_t dagAt = control.find(DAG_SECTION_KEY);
        if (dagAt != std::string::npos)
        {
            out.push_back(textMutant{ "file ends right after the DAG label", control.substr(0, dagAt + DAG_SECTION_KEY.size()) });
        }
        return out;
    }

    struct controlBake
    {
        std::string name;
        bakedDag bake;
        std::string text;
        buf::meshInfoRecord record;
    };

    std::vector<controlBake> controlBakes()
    {
        std::vector<controlBake> out;
        for (namedBake& item : mutationBakes())
        {
            controlBake control{ item.name, std::move(item.bake), {}, {} };
            control.text = infoTextOf(control.bake, control.bake.chain);
            if (!buf::parseMeshInfoText(control.text, control.record))
            {
                DAG_INSIGHT_FAIL(control.name + ": the unmutated bake does not parse");
                continue;
            }
            if (control.record.dagStatus != buf::MESH_DAG_LOADED || control.record.dag.groups.empty() || control.record.dag.bvhNodes.empty() || control.record.dag.bvhNodes.size() != control.bake.chain.dag.bvh.size())
            {
                DAG_INSIGHT_FAIL(std::format("{}: the unmutated bake loads with {} and {} BVH nodes (baked {})", control.name, dagStatusName(control.record.dagStatus), control.record.dag.bvhNodes.size(), control.bake.chain.dag.bvh.size()));
                continue;
            }
            out.push_back(std::move(control));
        }
        return out;
    }

    void expectMeshKeptWithDag(const controlBake& control, const std::string& what, const buf::meshInfoRecord& record)
    {
        const std::string core = dagCoreDifference(record.dag, control.record.dag);
        if (!core.empty())
        {
            DAG_INSIGHT_FAIL(std::format("{} / {}: the DAG core changed: {}", control.name, what, core));
        }
        const std::string base = baseDifference(record, control.record);
        if (!base.empty())
        {
            DAG_INSIGHT_FAIL(std::format("{} / {}: the regular LOD data changed: {}", control.name, what, base));
        }
    }

    uint maxDagIndex(const buf::meshDag& dag)
    {
        return dag.indices.empty() ? 0u : *std::ranges::max_element(dag.indices);
    }

    bool sameLodData(const meshData& a, const meshData& b)
    {
        if (a.lodNum != b.lodNum || a.lodData.size() != b.lodData.size() || a.clusterBounds.size() != b.clusterBounds.size())
        {
            return false;
        }
        for (size_t i = 0; i < a.lodData.size(); ++i)
        {
            if (a.lodData[i].clusterNum != b.lodData[i].clusterNum || a.lodData[i].totalIndicesCount != b.lodData[i].totalIndicesCount || a.lodData[i].indexSize != b.lodData[i].indexSize)
            {
                return false;
            }
        }
        return true;
    }

    uint64_t g_infoTempSerial = 0;

    class tempInfoFile
    {
    public:
        explicit tempInfoFile(const std::string& text)
        {
            std::error_code ec;
            const std::filesystem::path dir = std::filesystem::temp_directory_path(ec);
            const uint64_t stamp = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
            const std::string stem = std::format("renderer_dag_fallback_{}_{}", stamp, ++g_infoTempSerial);
            objPath = dir / (stem + ".obj");
            infoPath = dir / (stem + ".info");
            std::ofstream out(infoPath, std::ios::binary | std::ios::trunc);
            out.write(text.data(), static_cast<std::streamsize>(text.size()));
            out.close();
            written = !ec && out.good();
        }

        ~tempInfoFile()
        {
            std::error_code ec;
            std::filesystem::remove(infoPath, ec);
        }

        tempInfoFile(const tempInfoFile&) = delete;
        tempInfoFile& operator=(const tempInfoFile&) = delete;
        tempInfoFile(tempInfoFile&&) = delete;
        tempInfoFile& operator=(tempInfoFile&&) = delete;

        std::filesystem::path objPath;
        std::filesystem::path infoPath;
        bool written = false;
    };

    bool loadInfoText(const std::string& text, const buf::meshInfoRecord& expectedBase, const uint vertexCount, meshData& out)
    {
        const tempInfoFile file(text);
        if (!file.written)
        {
            DAG_INSIGHT_FAIL("cannot write the temporary .info file " + file.infoPath.string());
            return false;
        }
        constexpr int attempts = 3;
        for (int attempt = 0; attempt < attempts; ++attempt)
        {
            out = meshData{};
            out.boundData.halfExtent[msh::AXIS_X] = expectedBase.halfExtent[0];
            out.boundData.halfExtent[msh::AXIS_Y] = expectedBase.halfExtent[1];
            out.boundData.halfExtent[msh::AXIS_Z] = expectedBase.halfExtent[2];
            if (buf::loadMeshInfo(file.objPath.string(), &out, vertexCount))
            {
                return true;
            }
        }
        return false;
    }

    struct damageFixture
    {
        bool loaded = false;
        std::string text;
        buf::meshInfoRecord control;
        size_t dagKeyEnd = 0;
        size_t bvhStart = 0;
    };

    const damageFixture& gridDamageFixture()
    {
        static const damageFixture fixture = [] {
            damageFixture f;
            bakedDag bake;
            std::string error;
            if (!bakeFixedGrid(bake, error))
            {
                return f;
            }
            f.text = infoTextOf(bake, bake.chain);
            const size_t dagAt = f.text.find(DAG_SECTION_KEY);
            f.bvhStart = f.text.find(BVH_SECTION_KEY);
            if (dagAt == std::string::npos || f.bvhStart == std::string::npos || !buf::parseMeshInfoText(f.text, f.control) || f.control.dagStatus != buf::MESH_DAG_LOADED)
            {
                return f;
            }
            f.dagKeyEnd = dagAt + DAG_SECTION_KEY.size();
            f.loaded = f.dagKeyEnd + 2 < f.bvhStart;
            return f;
        }();
        return fixture;
    }

    struct prefixOutcome
    {
        size_t checked = 0;
        std::string violation;
    };

    std::string prefixViolation(const bool parsed, const buf::meshInfoRecord& record, const size_t length, const size_t bvhStart, const buf::meshInfoRecord& full)
    {
        if (!parsed)
        {
            return "the mesh is rejected although the base section is complete";
        }
        const std::string base = baseDifference(record, full);
        if (!base.empty())
        {
            return "the regular LOD data differs from the full file: " + base;
        }
        if (record.dagStatus == buf::MESH_DAG_NONE)
        {
            return "MESH_DAG_NONE although the DAG label is present";
        }
        if (record.dagStatus == buf::MESH_DAG_DROPPED && !dagFullyEmpty(record.dag))
        {
            return "MESH_DAG_DROPPED with a non-empty DAG";
        }
        if (record.dagStatus == buf::MESH_DAG_BVH_DROPPED && (record.dag.groups.empty() || !record.dag.bvhNodes.empty()))
        {
            return "MESH_DAG_BVH_DROPPED without the DAG or with BVH nodes";
        }
        if (length <= bvhStart && (!record.dag.bvhNodes.empty() || record.dagStatus == buf::MESH_DAG_BVH_DROPPED))
        {
            return "a BVH result from a prefix that ends before the BVH section";
        }
        if (length < bvhStart)
        {
            return {};
        }
        if (record.dagStatus == buf::MESH_DAG_DROPPED)
        {
            return "the DAG is dropped although only the BVH section is cut";
        }
        const std::string core = dagCoreDifference(record.dag, full.dag);
        if (!core.empty())
        {
            return "the DAG core differs from the full file: " + core;
        }
        if (record.dagStatus == buf::MESH_DAG_LOADED && !record.dag.bvhNodes.empty() && record.dag.bvhNodes.size() != full.dag.bvhNodes.size())
        {
            return std::format("a cut BVH loads {} of {} nodes", record.dag.bvhNodes.size(), full.dag.bvhNodes.size());
        }
        return {};
    }

    void checkPrefix(const std::string& name, const std::string& text, const size_t length, const size_t bvhStart, const buf::meshInfoRecord& full, prefixOutcome& outcome)
    {
        ++outcome.checked;
        buf::meshInfoRecord record;
        const bool parsed = buf::parseMeshInfoText(text.substr(0, length), record);
        const std::string violation = prefixViolation(parsed, record, length, bvhStart, full);
        if (!violation.empty() && outcome.violation.empty())
        {
            outcome.violation = std::format("{}: prefix of {} bytes (BVH section at {}) gives {}: {}", name, length, bvhStart, dagStatusName(record.dagStatus), violation);
        }
    }

    std::vector<size_t> spreadCuts(const size_t begin, const size_t end, const size_t count)
    {
        std::vector<size_t> cuts;
        if (end <= begin)
        {
            return cuts;
        }
        for (size_t k = 0; k < count; ++k)
        {
            cuts.push_back(begin + (end - begin) * k / count);
        }
        cuts.push_back(end);
        return cuts;
    }
}

TEST(dagInsight_fuzz_engine_invalid_bvh_only_keeps_dag_and_drops_bvh)
{
    const std::vector<controlBake> controls = controlBakes();
    EXPECT_EQ(controls.size(), static_cast<size_t>(2));
    size_t mutantsChecked = 0;
    for (const controlBake& control : controls)
    {
        buf::meshInfoRecord stripped;
        const bool strippedParsed = buf::parseMeshInfoText(withoutBvhSection(control.text), stripped);
        if (!strippedParsed || stripped.dagStatus != buf::MESH_DAG_LOADED || !stripped.dag.bvhNodes.empty())
        {
            DAG_INSIGHT_FAIL(std::format("{}: the bake without its BVH section gives parsed={} {} with {} BVH nodes", control.name, strippedParsed, dagStatusName(stripped.dagStatus), stripped.dag.bvhNodes.size()));
        }
        else
        {
            expectMeshKeptWithDag(control, "BVH section removed", stripped);
        }

        for (const textMutant& mutant : invalidBvhMutants(control.bake, control.text))
        {
            ++mutantsChecked;
            buf::meshInfoRecord record;
            const bool parsed = buf::parseMeshInfoText(mutant.text, record);
            if (!parsed)
            {
                DAG_INSIGHT_FAIL(std::format("{} / {}: an invalid optional BVH rejects the whole mesh", control.name, mutant.name));
                continue;
            }
            if (record.dagStatus != buf::MESH_DAG_BVH_DROPPED || !record.dag.bvhNodes.empty())
            {
                DAG_INSIGHT_FAIL(std::format("{} / {}: expected MESH_DAG_BVH_DROPPED with no BVH nodes, got {} with {} nodes", control.name, mutant.name, dagStatusName(record.dagStatus), record.dag.bvhNodes.size()));
            }
            expectMeshKeptWithDag(control, mutant.name, record);
            if (strippedParsed && !dagCoreDifference(record.dag, stripped.dag).empty())
            {
                DAG_INSIGHT_FAIL(std::format("{} / {}: the record differs from the same file without a BVH section", control.name, mutant.name));
            }

            buf::meshInfoRecord again = record;
            const bool reparsed = buf::parseMeshInfoText(mutant.text, again);
            if (!reparsed || again.dagStatus != record.dagStatus || !dagCoreDifference(again.dag, record.dag).empty() || !again.dag.bvhNodes.empty())
            {
                DAG_INSIGHT_FAIL(std::format("{} / {}: parsing the same text again into the used record changes the result", control.name, mutant.name));
            }

            meshData committed;
            if (!buf::commitMeshInfo(record, committed))
            {
                DAG_INSIGHT_FAIL(std::format("{} / {}: commitMeshInfo rejects the BVH-dropped record", control.name, mutant.name));
                continue;
            }
            if (committed.dag.groups.size() != control.record.dag.groups.size() || !committed.dag.bvhNodes.empty())
            {
                DAG_INSIGHT_FAIL(std::format("{} / {}: committed mesh has {} groups and {} BVH nodes; the flat DAG scan needs the DAG and no BVH", control.name, mutant.name, committed.dag.groups.size(), committed.dag.bvhNodes.size()));
            }
        }
    }
    EXPECT_TRUE(mutantsChecked >= 20);
}

TEST(dagInsight_fuzz_engine_bvh_child_stored_before_its_parent_never_drops_the_dag_or_the_mesh)
{
    bakedDag bake;
    std::string error;
    if (!bakePlyFile(SPHERE_PLY, bake, error))
    {
        DAG_INSIGHT_FAIL("cannot bake ../tools/baker/assets/sphere.ply (run Tests.exe from Game): " + error);
        return;
    }
    controlBake control{ "sphere.ply", bake, infoTextOf(bake, bake.chain), {} };
    if (!buf::parseMeshInfoText(control.text, control.record) || control.record.dag.groups.empty())
    {
        DAG_INSIGHT_FAIL("sphere.ply: the unmutated bake does not load with a DAG");
        return;
    }
    mr::LodChain backward = bake.chain;
    if (!sphereBvhWithChainOnLevelZero(bake.chain.dag, true, backward.dag.bvh))
    {
        DAG_INSIGHT_FAIL("sphere.ply bake is not one group per level; the BVH layout cannot be crafted");
        return;
    }
    buf::meshInfoRecord record;
    if (!buf::parseMeshInfoText(infoTextOf(bake, backward), record))
    {
        DAG_INSIGHT_FAIL("sphere.ply: a child-before-parent BVH rejects the whole mesh");
        return;
    }
    if (record.dagStatus != buf::MESH_DAG_LOADED && record.dagStatus != buf::MESH_DAG_BVH_DROPPED)
    {
        DAG_INSIGHT_FAIL(std::format("sphere.ply: a child-before-parent BVH gives {}; only the BVH may be dropped", dagStatusName(record.dagStatus)));
    }
    expectMeshKeptWithDag(control, "child-before-parent BVH", record);
}

TEST(dagInsight_fuzz_engine_invalid_dag_with_valid_base_loads_regular_lods)
{
    const std::vector<controlBake> controls = controlBakes();
    EXPECT_EQ(controls.size(), static_cast<size_t>(2));
    size_t mutantsChecked = 0;
    for (const controlBake& control : controls)
    {
        meshData controlMesh;
        EXPECT_TRUE(buf::commitMeshInfo(control.record, controlMesh));
        for (const textMutant& mutant : invalidDagCoreMutants(control.bake, control.text))
        {
            ++mutantsChecked;
            buf::meshInfoRecord record;
            if (!buf::parseMeshInfoText(mutant.text, record))
            {
                DAG_INSIGHT_FAIL(std::format("{} / {}: an invalid DAG with a valid base mesh rejects the whole mesh", control.name, mutant.name));
                continue;
            }
            if (record.dagStatus != buf::MESH_DAG_DROPPED || !dagFullyEmpty(record.dag))
            {
                DAG_INSIGHT_FAIL(std::format("{} / {}: expected MESH_DAG_DROPPED with an empty DAG, got {} with {} groups and {} BVH nodes", control.name, mutant.name, dagStatusName(record.dagStatus), record.dag.groups.size(), record.dag.bvhNodes.size()));
            }
            const std::string base = baseDifference(record, control.record);
            if (!base.empty())
            {
                DAG_INSIGHT_FAIL(std::format("{} / {}: the regular LOD data changed: {}", control.name, mutant.name, base));
            }
            meshData committed;
            if (!buf::commitMeshInfo(record, committed))
            {
                DAG_INSIGHT_FAIL(std::format("{} / {}: commitMeshInfo rejects the DAG-dropped record", control.name, mutant.name));
                continue;
            }
            if (!committed.dag.groups.empty() || !sameLodData(committed, controlMesh))
            {
                DAG_INSIGHT_FAIL(std::format("{} / {}: the committed mesh keeps {} DAG groups or lost its regular LODs", control.name, mutant.name, committed.dag.groups.size()));
            }
        }
    }
    EXPECT_TRUE(mutantsChecked >= 20);
}

TEST(dagInsight_fuzz_engine_load_mesh_info_drops_only_the_broken_part_and_keeps_the_mesh)
{
    for (const controlBake& control : controlBakes())
    {
        const uint vertexCount = maxDagIndex(control.record.dag) + 1;

        meshData controlMesh;
        if (!loadInfoText(control.text, control.record, vertexCount, controlMesh))
        {
            DAG_INSIGHT_FAIL(control.name + ": loadMeshInfo rejects the unmutated bake");
            continue;
        }
        if (controlMesh.dag.groups.size() != control.record.dag.groups.size() || controlMesh.dag.bvhNodes.size() != control.record.dag.bvhNodes.size())
        {
            DAG_INSIGHT_FAIL(control.name + ": loadMeshInfo with vertexCount = max DAG index + 1 does not keep the DAG and BVH");
        }

        std::string badBvh;
        EXPECT_TRUE(rewriteLineField(control.text, "BVH Infos : ", 1, 1, badBvh));
        meshData bvhDropped;
        if (!loadInfoText(badBvh, control.record, vertexCount, bvhDropped))
        {
            DAG_INSIGHT_FAIL(control.name + ": loadMeshInfo rejects a mesh whose only defect is the BVH root count");
        }
        else
        {
            EXPECT_TRUE(bvhDropped.dag.groups.size() == control.record.dag.groups.size() && bvhDropped.dag.bvhNodes.empty());
            EXPECT_TRUE(sameLodData(bvhDropped, controlMesh));
        }

        std::string badDag;
        EXPECT_TRUE(rewriteLineField(control.text, "DAG Infos : ", 4, 1, badDag));
        meshData dagDropped;
        if (!loadInfoText(badDag, control.record, vertexCount, dagDropped))
        {
            DAG_INSIGHT_FAIL(control.name + ": loadMeshInfo rejects a mesh whose only defect is the DAG index total");
        }
        else
        {
            EXPECT_TRUE(dagFullyEmpty(dagDropped.dag));
            EXPECT_TRUE(sameLodData(dagDropped, controlMesh));
        }

        const uint tooFewCounts[] = { vertexCount - 1, 0u };
        for (const uint tooFew : tooFewCounts)
        {
            meshData outOfRange;
            if (!loadInfoText(control.text, control.record, tooFew, outOfRange))
            {
                DAG_INSIGHT_FAIL(std::format("{}: loadMeshInfo rejects the mesh when a DAG index is out of range (vertexCount {}, max index {})", control.name, tooFew, vertexCount - 1));
                continue;
            }
            if (!dagFullyEmpty(outOfRange.dag) || !sameLodData(outOfRange, controlMesh))
            {
                DAG_INSIGHT_FAIL(std::format("{}: an out-of-range DAG index (vertexCount {}) keeps {} DAG groups or loses the regular LODs", control.name, tooFew, outOfRange.dag.groups.size()));
            }
        }

        if (!control.text.starts_with("(") || control.text.find("Number of LODs") != std::string::npos || control.text.find("cluster Infos by LOD") != std::string::npos)
        {
            DAG_INSIGHT_FAIL(control.name + ": the baked .info text does not start with the extent line or still carries a LOD header");
            continue;
        }
        std::string badBase = control.text;
        badBase[0] = 'X';
        meshData rejected;
        EXPECT_FALSE(loadInfoText(badBase, control.record, vertexCount, rejected));
        meshData legacy;
        EXPECT_FALSE(loadInfoText("Number of LODs : 1\ncluster Infos by LOD : \n0 : " + std::to_string(control.record.lods.front().clusterCount) + ", " + std::to_string(control.record.lods.front().totalIndicesCount) + "\n\n" + control.text, control.record, vertexCount, legacy));
    }
}

TEST(dagInsight_invariant_dag_index_range_check_boundaries)
{
    const buf::meshDag empty;
    EXPECT_TRUE(buf::meshDagIndicesInRange(empty, 0));
    buf::meshDag dag;
    dag.indices = { 0, 7, 3 };
    EXPECT_TRUE(buf::meshDagIndicesInRange(dag, 8));
    EXPECT_FALSE(buf::meshDagIndicesInRange(dag, 7));
    EXPECT_FALSE(buf::meshDagIndicesInRange(dag, 0));
    dag.indices.push_back(0xFFFFFFFFu);
    EXPECT_FALSE(buf::meshDagIndicesInRange(dag, 0xFFFFFFFFu));
}

TEST(dagInsight_invariant_every_prefix_past_the_dag_label_keeps_the_mesh_and_bvh_cuts_keep_the_dag)
{
    const std::string names[] = { "sphere.info", "bunny.info" };
    for (const std::string& name : names)
    {
        std::string text;
        if (!readWholeFile(MODEL_DIR / name, text))
        {
            DAG_INSIGHT_FAIL("cannot read data/asset/model/" + name + " (run Tests.exe from Game)");
            continue;
        }
        buf::meshInfoRecord full;
        if (!buf::parseMeshInfoText(text, full) || full.dagStatus != buf::MESH_DAG_LOADED || full.dag.bvhNodes.empty())
        {
            DAG_INSIGHT_FAIL(std::format("{}: the committed file loads with {} and {} BVH nodes; expected MESH_DAG_LOADED with a BVH", name, dagStatusName(full.dagStatus), full.dag.bvhNodes.size()));
            continue;
        }
        const size_t dagAt = text.find(DAG_SECTION_KEY);
        const size_t bvhStart = text.find(BVH_SECTION_KEY);
        if (dagAt == std::string::npos || bvhStart == std::string::npos || bvhStart <= dagAt)
        {
            DAG_INSIGHT_FAIL(name + ": cannot locate the DAG and BVH sections");
            continue;
        }
        const size_t dagKeyEnd = dagAt + DAG_SECTION_KEY.size();
        prefixOutcome outcome;
        constexpr size_t exhaustiveLimit = 64 * 1024;
        if (text.size() < exhaustiveLimit)
        {
            for (size_t length = dagKeyEnd; length <= text.size(); ++length)
            {
                checkPrefix(name, text, length, bvhStart, full, outcome);
            }
        }
        else
        {
            for (const size_t length : spreadCuts(dagKeyEnd, bvhStart, 12))
            {
                checkPrefix(name, text, length, bvhStart, full, outcome);
            }
            for (const size_t length : spreadCuts(bvhStart, text.size(), 12))
            {
                checkPrefix(name, text, length, bvhStart, full, outcome);
            }
            for (size_t length = bvhStart; length <= (std::min)(text.size(), bvhStart + 40); ++length)
            {
                checkPrefix(name, text, length, bvhStart, full, outcome);
            }
        }
        if (!outcome.violation.empty())
        {
            DAG_INSIGHT_FAIL(outcome.violation);
        }
        EXPECT_TRUE(outcome.checked > 40);
    }
}

TEST(dagInsight_fuzz_property_random_damage_after_the_dag_label_never_rejects_the_mesh_and_bvh_damage_never_drops_the_dag)
{
    const auto property = [] {
        const damageFixture& fixture = gridDamageFixture();
        RC_ASSERT(fixture.loaded);
        const bool inBvh = *rc::gen::arbitrary<bool>();
        const int edits = *rc::gen::inRange(1, 5);
        std::string text = fixture.text;
        size_t coreEnd = fixture.bvhStart;
        const size_t regionBegin = inBvh ? fixture.bvhStart + 1 : fixture.dagKeyEnd;
        for (int e = 0; e < edits; ++e)
        {
            const size_t regionEnd = inBvh ? text.size() : coreEnd;
            RC_ASSERT(regionEnd > regionBegin + 1);
            const uint64_t span = static_cast<uint64_t>(regionEnd - regionBegin);
            const int op = *rc::gen::inRange(0, 3);
            const char byte = *rc::gen::element('0', '1', '5', '9', '-', '.', ',', ' ', '\n', 'n', 'e', 'x', '(', ')');
            if (op == 0)
            {
                const size_t at = regionBegin + static_cast<size_t>(*rc::gen::inRange<uint64_t>(0, span));
                text[at] = byte;
            }
            else if (op == 1)
            {
                const size_t at = regionBegin + static_cast<size_t>(*rc::gen::inRange<uint64_t>(0, span));
                text.erase(at, 1);
                if (!inBvh)
                {
                    --coreEnd;
                }
            }
            else
            {
                const size_t at = regionBegin + static_cast<size_t>(*rc::gen::inRange<uint64_t>(0, span + 1));
                text.insert(at, 1, byte);
                if (!inBvh)
                {
                    ++coreEnd;
                }
            }
        }

        buf::meshInfoRecord record;
        const bool parsed = buf::parseMeshInfoText(text, record);
        RC_ASSERT(parsed);
        const std::string base = baseDifference(record, fixture.control);
        if (!base.empty())
        {
            RC_LOG() << base << "\n";
        }
        RC_ASSERT(base.empty());
        RC_ASSERT(record.dagStatus != buf::MESH_DAG_NONE);
        RC_ASSERT(record.dagStatus != buf::MESH_DAG_DROPPED || dagFullyEmpty(record.dag));
        RC_ASSERT(record.dagStatus != buf::MESH_DAG_BVH_DROPPED || (!record.dag.groups.empty() && record.dag.bvhNodes.empty()));
        if (inBvh)
        {
            if (record.dagStatus == buf::MESH_DAG_DROPPED)
            {
                RC_LOG() << "BVH-only damage dropped the whole DAG\n";
            }
            RC_ASSERT(record.dagStatus != buf::MESH_DAG_DROPPED);
            const std::string core = dagCoreDifference(record.dag, fixture.control.dag);
            if (!core.empty())
            {
                RC_LOG() << "BVH-only damage changed the DAG core: " << core << "\n";
            }
            RC_ASSERT(core.empty());
        }
    };
    EXPECT_PROPERTY("random replace/delete/insert damage after the DAG label never rejects the mesh or changes its regular LODs, keeps the MESH_DAG_STATUS invariants, and damage confined to the BVH section never drops or changes the DAG core", property);
}

TEST(dagInsight_fuzz_engine_cluster_line_count_different_from_dag_leaves_drops_only_the_dag)
{
    size_t mutantsChecked = 0;
    for (const controlBake& control : controlBakes())
    {
        const size_t extentEnd = control.text.find('\n');
        const size_t dagAt = control.text.find("\nCluster DAG version : ");
        if (extentEnd == std::string::npos || dagAt == std::string::npos || extentEnd >= dagAt)
        {
            DAG_INSIGHT_FAIL(control.name + ": the baked .info text has no extent line before the DAG section");
            continue;
        }
        std::vector<std::pair<size_t, size_t>> clusterLines;
        size_t pos = extentEnd + 1;
        while (pos <= dagAt)
        {
            const size_t end = control.text.find('\n', pos);
            if (end == std::string::npos || end > dagAt)
            {
                break;
            }
            if (end > pos)
            {
                clusterLines.emplace_back(pos, end + 1);
            }
            pos = end + 1;
        }
        if (clusterLines.size() != control.record.clusters.size() || clusterLines.size() < 2)
        {
            DAG_INSIGHT_FAIL(std::format("{}: {} cluster lines but the record holds {} clusters", control.name, clusterLines.size(), control.record.clusters.size()));
            continue;
        }

        for (const size_t k : { size_t{ 0 }, clusterLines.size() / 2, clusterLines.size() - 1 })
        {
            const auto [start, end] = clusterLines[k];
            const std::string line = control.text.substr(start, end - start);
            const uint removedIndices = control.record.clusters[k].indexCount;
            std::string fewer = control.text;
            fewer.erase(start, end - start);
            std::string more = control.text;
            more.insert(end, line);

            for (const auto& [label, text, delta] : { std::tuple<const char*, const std::string*, int>{ "cluster line removed", &fewer, -1 }, std::tuple<const char*, const std::string*, int>{ "cluster line duplicated", &more, 1 } })
            {
                ++mutantsChecked;
                buf::meshInfoRecord record;
                if (!buf::parseMeshInfoText(*text, record))
                {
                    DAG_INSIGHT_FAIL(std::format("{} / {} {}: the mesh is rejected instead of keeping its base level", control.name, label, k));
                    continue;
                }
                const size_t expectedClusters = control.record.clusters.size() + static_cast<size_t>(static_cast<std::ptrdiff_t>(delta));
                const uint64_t expectedIndices = delta < 0 ? uint64_t{ control.record.lods.front().totalIndicesCount } - removedIndices : uint64_t{ control.record.lods.front().totalIndicesCount } + removedIndices;
                if (record.lodNum != 1u || record.lods.size() != 1u || record.clusters.size() != expectedClusters || record.lods.front().clusterCount != expectedClusters || record.lods.front().totalIndicesCount != expectedIndices)
                {
                    DAG_INSIGHT_FAIL(std::format("{} / {} {}: the base level is {} clusters / {} indices, expected {} / {}", control.name, label, k, record.clusters.size(), record.lods.empty() ? 0u : record.lods.front().totalIndicesCount, expectedClusters, expectedIndices));
                }
                if (record.dagStatus != buf::MESH_DAG_DROPPED || !dagFullyEmpty(record.dag))
                {
                    DAG_INSIGHT_FAIL(std::format("{} / {} {}: DAG leaves no longer match the cluster lines but the DAG status is {} with {} groups", control.name, label, k, dagStatusName(record.dagStatus), record.dag.groups.size()));
                }
            }
        }
    }
    EXPECT_TRUE(mutantsChecked >= 6);
}
