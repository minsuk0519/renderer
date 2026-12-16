#include <rapidobj/rapidobj.hpp>

#include <render/buffer.hpp>
#include <render/commandqueue.hpp>
#include <render/renderer.hpp>
#include <render/render_debug.hpp>
#include <render/mesh.hpp>
#include <system/window.hpp>
#include <system/logger.hpp>
#include <system/jsonhelper.hpp>
#include <system/mathhelper.hpp>
#include <system/gui.hpp>

#include <vector>
#include <format>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <utility>
#include <cstddef>
#include <limits>
#include <span>
#include <string_view>

#include <d3d12.h>
#include <d3dx12.h>
#include <DirectXTex.h>

constexpr uint CBVALLIGNMENT = 256;

buffer_allocator e_globBufAllocator;

constexpr uint BUFFER_HEADER_SIZE = ((4 + 4 + 4 + 4));
constexpr uint BUFFER_VIEW_OFFSET = sizeof(buffer);

TC_STATICASSERT((BUFFER_HEADER_SIZE) == sizeof(buffer_header));
TC_STATICASSERT((BUFFER_ARENA_ALIGNMENT & (BUFFER_ARENA_ALIGNMENT - 1)) == 0);
TC_STATICASSERT(alignof(descriptor) <= BUFFER_ARENA_ALIGNMENT);
TC_STATICASSERT(sizeof(buffer) % alignof(descriptor) == 0);
TC_STATICASSERT(BUFFER_MAX_SIZE % BUFFER_ARENA_ALIGNMENT == 0);
TC_STATICASSERT(BUFFER_ARENA_ALIGNMENT <= __STDCPP_DEFAULT_NEW_ALIGNMENT__);

namespace meshloadhelper
{
    struct vertindex
    {
        std::vector<float> vertices;
        std::vector<float> normals;
        std::vector<uint> indices;
        std::vector<uint> indicesLine;
    };
}

namespace img
{
    void ResourceBarrier(const D3D12_RESOURCE_BARRIER& /*barrier*/)
    {
        //if (barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION)
        //{
        //    const D3D12_RESOURCE_TRANSITION_BARRIER& transitionBarrier = barrier.Transition;

        //    {
        //        // If the known final state of the resource is different...
        //        if (transitionBarrier.Subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES)
        //        {
        //            // First transition all of the subresources if they are different than the StateAfter.
        //            D3D12_RESOURCE_BARRIER newBarrier = barrier;
        //            newBarrier.Transition.Subresource = subresourceState.first;
        //            newBarrier.Transition.StateBefore = subresourceState.second;
        //        }
        //        else
        //        {
        //            auto finalState = resourceState.GetSubresourceState(transitionBarrier.Subresource);
        //            if (transitionBarrier.StateAfter != finalState)
        //            {
        //                // Push a new transition barrier with the correct before state.
        //                D3D12_RESOURCE_BARRIER newBarrier = barrier;
        //                newBarrier.Transition.StateBefore = finalState;
        //            }
        //        }
        //    }
        //}
        //else
        //{
        //    // Just push non-transition barriers to the resource barriers array.
        //    m_ResourceBarriers.push_back(barrier);
        //}
    }
}

namespace buf
{
    inline constexpr void TrimLeft(std::string& text)
    {
        size_t index = 0;
        while (index < text.size() && (text[index] == ' ' || text[index] == '\t' || text[index] == ',' || text[index] == ')' || text[index] == '(' || text[index] == '\n' || text[index] == '\r')) ++index;
        
        text.erase(0, index);
    }

    inline bool ParseReals(std::string& text, uint count, float* out)
    {
        uint parsedCount = 0;

        TrimLeft(text);

        while (!text.empty() && parsedCount < count) 
        {
            auto [ptr, rc] = fast_float::from_chars(text.data(), text.data() + text.size(), *out);
            if (rc != std::errc())
            {
                return false;
            }
            
            auto num_parsed = static_cast<size_t>(ptr - text.data());
            text.erase(0, num_parsed);

            TrimLeft(text);

            ++parsedCount;
            ++out;
        }

        TrimLeft(text);

        return parsedCount == count;
    }

    std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> intermediates;

#if ENGINE_DEBUG_RESOURCEVIEW
    resourceDebugInfo* resource_debug_table::ensure(uint bufferId)
    {
        if (bufferId < entries.size())
        {
            return &entries[bufferId];
        }
        if (bufferId == entries.size() && bufferId != BUFFER_ID_INVALID)
        {
            entries.emplace_back();
            return &entries.back();
        }
        return nullptr;
    }

    resourceDebugInfo* resource_debug_table::find(uint bufferId)
    {
        return bufferId < entries.size() ? &entries[bufferId] : nullptr;
    }

    const resourceDebugInfo* resource_debug_table::find(uint bufferId) const
    {
        return bufferId < entries.size() ? &entries[bufferId] : nullptr;
    }

    uint resource_debug_table::count() const
    {
        return static_cast<uint>(entries.size());
    }

    static resource_debug_table debugInfoTable;

    const char* getResourceDisplayName(uint bufferId)
    {
        const resourceDebugInfo* info = debugInfoTable.find(bufferId);
        if (info == nullptr)
        {
            return "buffer #INVALID";
        }
        if (!info->valid)
        {
            return "buffer #UNKNOWN";
        }

        return info->name;
    }

    uint getResourceDebugInfoCount()
    {
        return debugInfoTable.count();
    }

    bool isBufferResource(uint bufferId)
    {
        const resourceDebugInfo* info = debugInfoTable.find(bufferId);
        return info != nullptr && info->valid && info->owner != nullptr && info->dimension == D3D12_RESOURCE_DIMENSION_BUFFER;
    }

    bool isTextureResource(uint bufferId)
    {
        const resourceDebugInfo* info = debugInfoTable.find(bufferId);
        return info != nullptr && info->valid && info->owner != nullptr && info->texture;
    }

    buffer* getResourceOwner(uint bufferId)
    {
        const resourceDebugInfo* info = debugInfoTable.find(bufferId);
        if (info == nullptr || !info->valid)
        {
            return nullptr;
        }
        return info->owner;
    }

    UINT64 getResourceWidth(uint bufferId)
    {
        const resourceDebugInfo* info = debugInfoTable.find(bufferId);
        if (info == nullptr || !info->valid)
        {
            return 0;
        }
        return info->width;
    }

    void recordResourceView(buffer* buf, const descriptor& desc, BUFFER_TYPE type)
    {
        if (buf == nullptr)
        {
            return;
        }

        resourceDebugInfo* info = debugInfoTable.find(buf->getHeader()->bufferId);
        if (info == nullptr)
        {
            return;
        }

        info->views.push_back({ (uint)desc.heapIndex, desc.heapOffset, type });
    }

#endif // ENGINE_DEBUG_RESOURCEVIEW

    namespace
    {
        bool parseIntField(std::string_view field, int& out)
        {
            size_t start = 0;
            while (start < field.size() && (field[start] == ' ' || field[start] == '\t' || field[start] == '\r' || field[start] == '\n'))
            {
                ++start;
            }
            if (start < field.size() && field[start] == '+')
            {
                ++start;
            }

            const char* first = field.data() + start;
            const char* last = field.data() + field.size();
            const auto [ptr, ec] = std::from_chars(first, last, out);
            return ec == std::errc() && ptr != first;
        }
    }

    namespace
    {
        constexpr uint DAG_FORMAT_VERSION_SUPPORTED = 1;
        constexpr uint INDICES_PER_TRIANGLE_DAG = 3;
        constexpr size_t DAG_INFO_COUNT = 5;
        constexpr uint DAG_BVH_FORMAT_VERSION_SUPPORTED = 1;
        constexpr uint DAG_BVH_NO_GROUP_ID = 0xFFFFFFFFu;

        struct dagCursor
        {
            std::string_view text;
            size_t position = 0;

            static bool isSeparator(const char c)
            {
                return c == ' ' || c == '\t' || c == ',' || c == ')' || c == '(' || c == '\n' || c == '\r';
            }

            void skipSeparators()
            {
                while (position < text.size() && isSeparator(text[position]))
                {
                    ++position;
                }
            }

            bool expectLabel(const std::string_view label)
            {
                skipSeparators();
                if (text.substr(position, label.size()) != label)
                {
                    return false;
                }
                position += label.size();
                return true;
            }

            bool readUint(uint& out)
            {
                skipSeparators();
                const char* first = text.data() + position;
                const char* last = text.data() + text.size();
                const auto [ptr, ec] = std::from_chars(first, last, out);
                if (ec != std::errc() || ptr == first)
                {
                    return false;
                }
                position += static_cast<size_t>(ptr - first);
                return position == text.size() || isSeparator(text[position]);
            }

            bool atEnd()
            {
                skipSeparators();
                return position >= text.size();
            }

            bool startsWithLabel(const std::string_view label)
            {
                skipSeparators();
                return text.substr(position, label.size()) == label;
            }

            bool readFloat(float& out)
            {
                skipSeparators();
                const char* first = text.data() + position;
                const char* last = text.data() + text.size();
                const auto [ptr, ec] = fast_float::from_chars(first, last, out);
                if (ec != std::errc() || ptr == first || !std::isfinite(out))
                {
                    return false;
                }
                position += static_cast<size_t>(ptr - first);
                return true;
            }

            bool readFloats(const uint count, float* out)
            {
                for (uint i = 0; i < count; ++i)
                {
                    if (!readFloat(out[i]))
                    {
                        return false;
                    }
                }
                return true;
            }
        };

        bool readDagGroups(dagCursor& cursor, const uint count, std::vector<meshDagGroup>& groups)
        {
            if (!cursor.expectLabel("groups :"))
            {
                return false;
            }
            for (uint i = 0; i < count; ++i)
            {
                meshDagGroup group{};
                float values[5] = {};
                if (!cursor.readUint(group.level) || !cursor.readUint(group.clusterOffset) || !cursor.readUint(group.clusterCount) || !cursor.readFloats(5, values))
                {
                    return false;
                }
                group.sphereCenter[0] = values[0];
                group.sphereCenter[1] = values[1];
                group.sphereCenter[2] = values[2];
                group.sphereRadius = values[3];
                group.error = values[4];
                groups.push_back(group);
            }
            return true;
        }

        bool readDagLeaves(dagCursor& cursor, const uint count, std::vector<meshDagLeaf>& leaves)
        {
            if (!cursor.expectLabel("leaf clusters :"))
            {
                return false;
            }
            for (uint i = 0; i < count; ++i)
            {
                meshDagLeaf leaf{};
                if (!cursor.readUint(leaf.group) || !cursor.readUint(leaf.lod0Cluster))
                {
                    return false;
                }
                leaves.push_back(leaf);
            }
            return true;
        }

        bool readDagClusters(dagCursor& cursor, const uint count, std::vector<meshDagCluster>& clusters)
        {
            if (!cursor.expectLabel("clusters :"))
            {
                return false;
            }

            uint64_t runningOffset = 0;
            for (uint i = 0; i < count; ++i)
            {
                meshDagCluster cluster{};
                float values[10] = {};
                if (!cursor.readUint(cluster.group) || !cursor.readUint(cluster.childGroup) || !cursor.readUint(cluster.indexCount) || !cursor.readFloats(10, values))
                {
                    return false;
                }
                if (runningOffset > (std::numeric_limits<uint>::max)())
                {
                    return false;
                }
                cluster.indexOffset = static_cast<uint>(runningOffset);
                runningOffset += cluster.indexCount;

                cluster.sphereCenter[0] = values[0];
                cluster.sphereCenter[1] = values[1];
                cluster.sphereCenter[2] = values[2];
                cluster.sphereRadius = values[3];
                cluster.aabbCenter[0] = values[4];
                cluster.aabbCenter[1] = values[5];
                cluster.aabbCenter[2] = values[6];
                cluster.aabbHalfExtent[0] = values[7];
                cluster.aabbHalfExtent[1] = values[8];
                cluster.aabbHalfExtent[2] = values[9];
                clusters.push_back(cluster);
            }
            return runningOffset <= (std::numeric_limits<uint>::max)();
        }

        bool readDagIndices(dagCursor& cursor, const std::vector<meshDagCluster>& clusters, std::vector<uint>& indices)
        {
            if (!cursor.expectLabel("indices :"))
            {
                return false;
            }
            for (const meshDagCluster& cluster : clusters)
            {
                for (uint i = 0; i < cluster.indexCount; ++i)
                {
                    uint index = 0;
                    if (!cursor.readUint(index))
                    {
                        return false;
                    }
                    indices.push_back(index);
                }
            }
            return true;
        }

        template <typename Record>
        bool dagRangeValid(const std::vector<Record>& records, const meshDagGroup& group, const size_t groupId, size_t& cursor)
        {
            if (group.clusterCount < 1 || group.clusterOffset != cursor)
            {
                return false;
            }
            if (static_cast<uint64_t>(group.clusterOffset) + group.clusterCount > records.size())
            {
                return false;
            }
            for (size_t i = cursor; i < cursor + group.clusterCount; ++i)
            {
                if (records[i].group != groupId)
                {
                    return false;
                }
            }
            cursor += group.clusterCount;
            return true;
        }

        bool dagGroupsValid(const meshDag& dag)
        {
            if (dag.groups.empty() || dag.groups.front().level != 0 || dag.levelCount != dag.groups.back().level + 1)
            {
                return false;
            }

            size_t leafCursor = 0;
            size_t clusterCursor = 0;
            for (size_t g = 0; g < dag.groups.size(); ++g)
            {
                const meshDagGroup& group = dag.groups[g];
                if (!(group.error >= 0.0f) || !(group.sphereRadius >= 0.0f))
                {
                    return false;
                }
                if (g > 0)
                {
                    const uint previous = dag.groups[g - 1].level;
                    if (group.level < previous || group.level > previous + 1)
                    {
                        return false;
                    }
                }
                const bool rangeValid = group.level == 0 ? dagRangeValid(dag.leaves, group, g, leafCursor) : dagRangeValid(dag.clusters, group, g, clusterCursor);
                if (!rangeValid)
                {
                    return false;
                }
            }
            return leafCursor == dag.leaves.size() && clusterCursor == dag.clusters.size();
        }

        bool dagLeavesValid(const meshDag& dag, const uint lodZeroClusterCount)
        {
            if (dag.leaves.size() != lodZeroClusterCount)
            {
                return false;
            }
            std::vector<uint8_t> used(lodZeroClusterCount, 0);
            for (const meshDagLeaf& leaf : dag.leaves)
            {
                if (leaf.lod0Cluster >= lodZeroClusterCount || used[leaf.lod0Cluster] != 0)
                {
                    return false;
                }
                used[leaf.lod0Cluster] = 1;
            }
            return true;
        }

        bool reachWithinSphereTolerance(const double reach, const float outerRadius)
        {
            return reach <= static_cast<double>(outerRadius) * static_cast<double>(DAG_SPHERE_RELATIVE_TOLERANCE) + static_cast<double>(DAG_SPHERE_ABSOLUTE_TOLERANCE);
        }

        bool dagClustersValid(const meshDag& dag)
        {
            constexpr float terminalError = (std::numeric_limits<float>::max)();
            for (const meshDagCluster& cluster : dag.clusters)
            {
                if (cluster.group >= dag.groups.size() || cluster.childGroup >= cluster.group)
                {
                    return false;
                }
                const meshDagGroup& group = dag.groups[cluster.group];
                const meshDagGroup& child = dag.groups[cluster.childGroup];
                if (group.level != child.level + 1 || child.error == terminalError || child.error > group.error)
                {
                    return false;
                }
                if (cluster.indexCount == 0 || cluster.indexCount % INDICES_PER_TRIANGLE_DAG != 0 || !(cluster.sphereRadius >= 0.0f))
                {
                    return false;
                }
            }
            return true;
        }

        bool dagGroupSpheresNested(const meshDag& dag)
        {
            for (const meshDagCluster& cluster : dag.clusters)
            {
                if (cluster.group >= dag.groups.size() || cluster.childGroup >= dag.groups.size())
                {
                    return false;
                }
                const meshDagGroup& group = dag.groups[cluster.group];
                const meshDagGroup& child = dag.groups[cluster.childGroup];
                const double dx = static_cast<double>(child.sphereCenter[0]) - static_cast<double>(group.sphereCenter[0]);
                const double dy = static_cast<double>(child.sphereCenter[1]) - static_cast<double>(group.sphereCenter[1]);
                const double dz = static_cast<double>(child.sphereCenter[2]) - static_cast<double>(group.sphereCenter[2]);
                const double reach = std::sqrt(dx * dx + dy * dy + dz * dz) + static_cast<double>(child.sphereRadius);
                if (!reachWithinSphereTolerance(reach, group.sphereRadius))
                {
                    return false;
                }
            }
            return true;
        }

        bool readDagBvh(dagCursor& cursor, std::vector<meshDagBvhNode>& nodes, uint& width, uint& rootCount)
        {
            uint version = 0;
            uint nodeCount = 0;
            if (!cursor.expectLabel("Cluster BVH version :") || !cursor.readUint(version) || version != DAG_BVH_FORMAT_VERSION_SUPPORTED)
            {
                return false;
            }
            if (!cursor.expectLabel("BVH Infos :") || !cursor.readUint(width) || !cursor.readUint(rootCount) || !cursor.readUint(nodeCount) || !cursor.expectLabel("nodes :"))
            {
                return false;
            }
            if (width < 1 || width > DAG_BVH_MAX_WIDTH)
            {
                return false;
            }

            for (uint i = 0; i < nodeCount; ++i)
            {
                uint kind = 0;
                uint a = 0;
                uint b = 0;
                float values[5] = {};
                if (!cursor.readUint(kind) || !cursor.readUint(a) || !cursor.readUint(b) || !cursor.readFloats(5, values) || kind > 1)
                {
                    return false;
                }

                meshDagBvhNode node{};
                if (kind == 1)
                {
                    if (b != 0)
                    {
                        return false;
                    }
                    node.group = a;
                }
                else
                {
                    node.childOffset = a;
                    node.childCount = b;
                }
                node.sphereCenter[0] = values[0];
                node.sphereCenter[1] = values[1];
                node.sphereCenter[2] = values[2];
                node.sphereRadius = values[3];
                node.error = values[4];
                nodes.push_back(node);
            }
            return true;
        }

        bool bvhNodeShapeValid(const meshDag& dag, const size_t index, const uint width)
        {
            const meshDagBvhNode& node = dag.bvhNodes[index];
            if (!(node.error >= 0.0f) || !(node.sphereRadius >= 0.0f))
            {
                return false;
            }

            if (node.group != DAG_BVH_NO_GROUP_ID)
            {
                if (node.group >= dag.groups.size())
                {
                    return false;
                }
                const meshDagGroup& group = dag.groups[node.group];
                const bool sameBounds = node.sphereCenter[0] == group.sphereCenter[0] && node.sphereCenter[1] == group.sphereCenter[1] && node.sphereCenter[2] == group.sphereCenter[2] && node.sphereRadius == group.sphereRadius;
                return sameBounds && node.error == group.error;
            }

            if (node.childCount < 1 || node.childCount > width || node.childOffset < dag.levelCount)
            {
                return false;
            }
            return static_cast<uint64_t>(node.childOffset) + node.childCount <= dag.bvhNodes.size();
        }

        bool bvhChildBoundsValid(const meshDag& dag, const size_t index)
        {
            const meshDagBvhNode& node = dag.bvhNodes[index];
            for (uint k = 0; k < node.childCount; ++k)
            {
                const meshDagBvhNode& child = dag.bvhNodes[static_cast<size_t>(node.childOffset) + k];
                if (node.error < child.error)
                {
                    return false;
                }
                const double dx = static_cast<double>(child.sphereCenter[0]) - static_cast<double>(node.sphereCenter[0]);
                const double dy = static_cast<double>(child.sphereCenter[1]) - static_cast<double>(node.sphereCenter[1]);
                const double dz = static_cast<double>(child.sphereCenter[2]) - static_cast<double>(node.sphereCenter[2]);
                const double reach = std::sqrt(dx * dx + dy * dy + dz * dz) + static_cast<double>(child.sphereRadius);
                if (!reachWithinSphereTolerance(reach, node.sphereRadius))
                {
                    return false;
                }
            }
            return true;
        }

        bool bvhTraversalValid(const meshDag& dag)
        {
            const size_t rootCount = dag.levelCount;
            std::vector<uint> parentCount(dag.bvhNodes.size(), 0);
            for (const meshDagBvhNode& node : dag.bvhNodes)
            {
                if (node.group == DAG_BVH_NO_GROUP_ID)
                {
                    for (uint k = 0; k < node.childCount; ++k)
                    {
                        ++parentCount[static_cast<size_t>(node.childOffset) + k];
                    }
                }
            }
            for (size_t i = 0; i < parentCount.size(); ++i)
            {
                if (parentCount[i] != (i < rootCount ? 0u : 1u))
                {
                    return false;
                }
            }

            std::vector<uint8_t> visited(dag.bvhNodes.size(), 0);
            std::vector<uint8_t> groupSeen(dag.groups.size(), 0);
            size_t visitedCount = 0;
            for (size_t root = 0; root < rootCount; ++root)
            {
                std::vector<std::pair<size_t, size_t>> stack;
                stack.emplace_back(root, 0);
                while (!stack.empty())
                {
                    const auto [index, depth] = stack.back();
                    stack.pop_back();
                    if (visited[index] != 0 || depth > DAG_BVH_MAX_DEPTH)
                    {
                        return false;
                    }
                    visited[index] = 1;
                    ++visitedCount;

                    const meshDagBvhNode& node = dag.bvhNodes[index];
                    if (node.group != DAG_BVH_NO_GROUP_ID)
                    {
                        if (groupSeen[node.group] != 0 || dag.groups[node.group].level != root)
                        {
                            return false;
                        }
                        groupSeen[node.group] = 1;
                        continue;
                    }
                    for (uint k = 0; k < node.childCount; ++k)
                    {
                        stack.emplace_back(static_cast<size_t>(node.childOffset) + k, depth + 1);
                    }
                }
            }

            return visitedCount == dag.bvhNodes.size() && std::ranges::all_of(groupSeen, [](const uint8_t seen) { return seen != 0; });
        }

        bool dagBvhValid(const meshDag& dag, const uint width, const uint rootCount)
        {
            if (rootCount != dag.levelCount || dag.bvhNodes.size() < rootCount || dag.bvhNodes.empty())
            {
                return false;
            }
            for (size_t i = 0; i < dag.bvhNodes.size(); ++i)
            {
                if (!bvhNodeShapeValid(dag, i, width))
                {
                    return false;
                }
            }
            for (size_t i = 0; i < dag.bvhNodes.size(); ++i)
            {
                if (dag.bvhNodes[i].group == DAG_BVH_NO_GROUP_ID && !bvhChildBoundsValid(dag, i))
                {
                    return false;
                }
            }
            return bvhTraversalValid(dag);
        }

        MESH_DAG_STATUS parseMeshDag(const std::string_view section, const meshInfoRecord& base, meshDag& out)
        {
            out = meshDag{};

            if (base.lods.empty())
            {
                return MESH_DAG_DROPPED;
            }

            dagCursor cursor{ section };
            uint version = 0;
            uint infos[DAG_INFO_COUNT] = {};
            bool parsed = cursor.expectLabel("Cluster DAG version :") && cursor.readUint(version) && version == DAG_FORMAT_VERSION_SUPPORTED && cursor.expectLabel("DAG Infos :");
            for (size_t i = 0; parsed && i < DAG_INFO_COUNT; ++i)
            {
                parsed = cursor.readUint(infos[i]);
            }

            meshDag dag;
            parsed = parsed && readDagGroups(cursor, infos[1], dag.groups) && readDagLeaves(cursor, infos[2], dag.leaves) && readDagClusters(cursor, infos[3], dag.clusters) && readDagIndices(cursor, dag.clusters, dag.indices);
            dag.levelCount = infos[0];

            parsed = parsed && dag.indices.size() == infos[4] && dagGroupsValid(dag) && dagLeavesValid(dag, base.lods.front().clusterCount) && dagClustersValid(dag) && dagGroupSpheresNested(dag);
            if (!parsed)
            {
                return MESH_DAG_DROPPED;
            }

            if (!cursor.atEnd())
            {
                uint bvhWidth = 0;
                uint bvhRootCount = 0;
                const bool bvhParsed = cursor.startsWithLabel("Cluster BVH version :") && readDagBvh(cursor, dag.bvhNodes, bvhWidth, bvhRootCount) && dagBvhValid(dag, bvhWidth, bvhRootCount);
                if (!bvhParsed)
                {
                    dag.bvhNodes.clear();
                    out = std::move(dag);
                    return MESH_DAG_BVH_DROPPED;
                }
            }

            out = std::move(dag);
            return MESH_DAG_LOADED;
        }
    }

    std::vector<float> dagBvhMinOwnErrors(const meshDag& dag)
    {
        constexpr float unsetError = (std::numeric_limits<float>::max)();
        std::vector<float> groupMinOwn(dag.groups.size(), unsetError);
        for (const meshDagCluster& cluster : dag.clusters)
        {
            if (cluster.group < dag.groups.size() && cluster.childGroup < dag.groups.size())
            {
                groupMinOwn[cluster.group] = (std::min)(groupMinOwn[cluster.group], dag.groups[cluster.childGroup].error);
            }
        }
        for (size_t g = 0; g < groupMinOwn.size(); ++g)
        {
            if (dag.groups[g].level == 0 || groupMinOwn[g] == unsetError)
            {
                groupMinOwn[g] = 0.0f;
            }
        }

        std::vector<float> nodeMinOwn(dag.bvhNodes.size(), 0.0f);
        for (size_t i = dag.bvhNodes.size(); i-- > 0;)
        {
            const meshDagBvhNode& node = dag.bvhNodes[i];
            if (node.group != DAG_BVH_NO_GROUP_ID)
            {
                nodeMinOwn[i] = node.group < groupMinOwn.size() ? groupMinOwn[node.group] : 0.0f;
                continue;
            }

            TC_ASSERT(node.childOffset > i);
            const bool childrenInRange = node.childOffset > i && static_cast<uint64_t>(node.childOffset) + node.childCount <= dag.bvhNodes.size();
            if (!childrenInRange || node.childCount == 0)
            {
                nodeMinOwn[i] = 0.0f;
                continue;
            }
            float minOwn = unsetError;
            for (uint k = 0; k < node.childCount; ++k)
            {
                minOwn = (std::min)(minOwn, nodeMinOwn[static_cast<size_t>(node.childOffset) + k]);
            }
            nodeMinOwn[i] = minOwn;
        }
        return nodeMinOwn;
    }

    bool parseMeshInfoText(const std::string& text, meshInfoRecord& out)
    {
        out = meshInfoRecord{};

        constexpr std::string_view lodKey = "Number of LODs : ";
        const size_t lodKeyPos = text.find(lodKey);
        if (lodKeyPos == std::string::npos)
        {
            return false;
        }

        std::string_view rest = std::string_view(text).substr(lodKeyPos + lodKey.size());

        constexpr int BAKED_LOD_COUNT = 1;
        int lodNum = 0;
        if (!parseIntField(rest.substr(0, rest.find('\n')), lodNum) || lodNum < 0)
        {
            return false;
        }
        if (lodNum != BAKED_LOD_COUNT)
        {
            TC_LOG_ERROR(std::format("parseMeshInfoText: {} LODs found; only a single base level is supported, re-bake the mesh", lodNum).c_str());
            return false;
        }
        out.lodNum = static_cast<uint>(lodNum);

        constexpr std::string_view firstLodKey = "\n0 : ";
        const size_t firstLodPos = rest.find(firstLodKey);
        if (firstLodPos == std::string_view::npos)
        {
            return false;
        }
        rest = rest.substr(firstLodPos + 1);

        out.lods.reserve(out.lodNum);
        for (uint i = 0; i < out.lodNum; ++i)
        {
            const size_t colon = rest.find(" : ");
            if (colon == std::string_view::npos)
            {
                return false;
            }
            int lodIndex = 0;
            if (!parseIntField(rest.substr(0, colon), lodIndex) || lodIndex < 0 || static_cast<uint>(lodIndex) != i)
            {
                return false;
            }
            rest = rest.substr(colon + 3);

            const size_t comma = rest.find(", ");
            if (comma == std::string_view::npos)
            {
                return false;
            }
            int clusterCount = 0;
            if (!parseIntField(rest.substr(0, comma), clusterCount) || clusterCount < 0)
            {
                return false;
            }
            rest = rest.substr(comma + 2);

            const size_t lineEnd = rest.find('\n');
            if (lineEnd == std::string_view::npos)
            {
                return false;
            }
            int totalIndices = 0;
            if (!parseIntField(rest.substr(0, lineEnd), totalIndices) || totalIndices < 0)
            {
                return false;
            }
            rest = rest.substr(lineEnd + 1);

            out.lods.push_back(meshInfoLod{ static_cast<uint>(clusterCount), static_cast<uint>(totalIndices) });
        }

        const size_t dataStart = rest.find('\n');
        if (dataStart == std::string_view::npos)
        {
            return false;
        }
        const std::string_view tail = rest.substr(dataStart + 1);
        constexpr std::string_view dagKey = "\nCluster DAG version : ";
        const size_t dagPos = tail.find(dagKey);
        const bool hasDag = dagPos != std::string_view::npos;
        std::string numbers(hasDag ? tail.substr(0, dagPos) : tail);

        float halfExtentRaw[3] = {};
        if (!ParseReals(numbers, 3, halfExtentRaw))
        {
            return false;
        }
        for (uint k = 0; k < 3; ++k)
        {
            out.halfExtent[k] = halfExtentRaw[k] / 2.0f;
        }

        constexpr float uintRangeEnd = 4294967296.0f;
        for (const meshInfoLod& lod : out.lods)
        {
            uint totalIndexCount = 0;
            for (uint j = 0; j < lod.clusterCount; ++j)
            {
                float values[11] = {};
                if (!ParseReals(numbers, 11, values) || !(values[0] >= 0.0f) || values[0] >= uintRangeEnd)
                {
                    return false;
                }

                meshInfoCluster cluster{};
                cluster.indexCount = static_cast<uint>(values[0]);
                cluster.sphereCenter[0] = values[1];
                cluster.sphereCenter[1] = values[2];
                cluster.sphereCenter[2] = values[3];
                cluster.sphereRadius = values[4];
                cluster.aabbCenter[0] = values[5];
                cluster.aabbCenter[1] = values[6];
                cluster.aabbCenter[2] = values[7];
                cluster.aabbHalfExtent[0] = values[8];
                cluster.aabbHalfExtent[1] = values[9];
                cluster.aabbHalfExtent[2] = values[10];

                out.clusters.push_back(cluster);
                totalIndexCount += cluster.indexCount;
            }

            if (totalIndexCount != lod.totalIndicesCount)
            {
                return false;
            }
        }

        out.dagStatus = hasDag ? parseMeshDag(tail.substr(dagPos), out, out.dag) : MESH_DAG_NONE;
        TC_ASSERT(out.dagStatus != MESH_DAG_DROPPED || out.dag.groups.empty());
        TC_ASSERT(out.dagStatus != MESH_DAG_BVH_DROPPED || (!out.dag.groups.empty() && out.dag.bvhNodes.empty()));

        return true;
    }

    bool meshDagIndicesInRange(const meshDag& dag, const uint vertexCount)
    {
        return std::ranges::all_of(dag.indices, [vertexCount](const uint index) { return index < vertexCount; });
    }

    bool alignArenaSize(UINT64 rawSize, uint& alignedSize)
    {
        if (rawSize > 0xFFFFFFFFull)
        {
            alignedSize = 0;
            return false;
        }

        const UINT64 aligned = (rawSize + (BUFFER_ARENA_ALIGNMENT - 1)) & ~static_cast<UINT64>(BUFFER_ARENA_ALIGNMENT - 1);
        if (aligned > 0xFFFFFFFFull)
        {
            alignedSize = 0;
            return false;
        }

        alignedSize = static_cast<uint>(aligned);
        return true;
    }

    bool uploadRangeValid(UINT64 capacity, uint offset, uint size)
    {
        return static_cast<UINT64>(offset) + static_cast<UINT64>(size) <= capacity;
    }

    bool commitMeshInfo(const meshInfoRecord& info, meshData& out)
    {
        if (info.lodNum == 0 || info.lods.size() != info.lodNum)
        {
            return false;
        }

        size_t totalClusterCount = 0;
        for (const meshInfoLod& lod : info.lods)
        {
            totalClusterCount += lod.clusterCount;
        }
        if (totalClusterCount != info.clusters.size())
        {
            return false;
        }

        out.lodNum = info.lodNum;
        out.lodData.assign(info.lodNum, lodInfos{});
        out.clusterBounds.clear();

        size_t clusterIndex = 0;
        for (uint i = 0; i < info.lodNum; ++i)
        {
            const meshInfoLod& lod = info.lods[i];
            out.lodData[i].clusterNum = lod.clusterCount;
            out.lodData[i].totalIndicesCount = lod.totalIndicesCount;
            for (uint j = 0; j < lod.clusterCount; ++j)
            {
                out.lodData[i].indexSize.push_back(info.clusters[clusterIndex].indexCount);
                ++clusterIndex;
            }
        }

        out.boundData.halfExtent[msh::AXIS_X] = info.halfExtent[0];
        out.boundData.halfExtent[msh::AXIS_Y] = info.halfExtent[1];
        out.boundData.halfExtent[msh::AXIS_Z] = info.halfExtent[2];

        for (const meshInfoCluster& cluster : info.clusters)
        {
            spherebound sphere{};
            sphere.center[0] = cluster.sphereCenter[0];
            sphere.center[1] = cluster.sphereCenter[1];
            sphere.center[2] = cluster.sphereCenter[2];
            sphere.radius = cluster.sphereRadius;

            aabbbound aabb{};
            aabb.center[0] = cluster.aabbCenter[0];
            aabb.center[1] = cluster.aabbCenter[1];
            aabb.center[2] = cluster.aabbCenter[2];
            aabb.hExtent[0] = cluster.aabbHalfExtent[0];
            aabb.hExtent[1] = cluster.aabbHalfExtent[1];
            aabb.hExtent[2] = cluster.aabbHalfExtent[2];

            out.clusterBounds.push_back({ sphere, aabb });
        }

        out.dag = info.dag;

        return true;
    }

    bool loadMeshInfo(std::string fileName, meshData* meshData, uint vertexCount)
    {
        auto pos = fileName.find(".obj");

        fileName = fileName.substr(0, pos) + ".info";

        char* data = nullptr;
        const int size = rawFileRead(fileName, &data);

        if (size < 0)
        {
            TC_LOG_ERROR(std::format("loadMeshInfo: cannot read '{}'", fileName).c_str());
            return false;
        }

        const std::string stringData = data;
        delete[] data;

        meshInfoRecord info;
        if (!parseMeshInfoText(stringData, info))
        {
            TC_LOG_ERROR(std::format("loadMeshInfo: malformed '{}'", fileName).c_str());
            return false;
        }

        if (info.dagStatus == MESH_DAG_BVH_DROPPED)
        {
            TC_LOG_WARNING(std::format("loadMeshInfo: DAG BVH invalid in '{}'; keeping the DAG with the flat scan", fileName).c_str());
        }
        else if (info.dagStatus == MESH_DAG_DROPPED)
        {
            TC_LOG_WARNING(std::format("loadMeshInfo: DAG invalid in '{}'; loading regular LODs only", fileName).c_str());
        }

        if (!meshDagIndicesInRange(info.dag, vertexCount))
        {
            TC_LOG_WARNING(std::format("loadMeshInfo: DAG index out of range in '{}'; loading regular LODs only", fileName).c_str());
            info.dag = buf::meshDag{};
            info.dagStatus = buf::MESH_DAG_DROPPED;
        }

#if ENGINE_DEBUG_DATATEST
        TC_ASSERT(math::compare_float(info.halfExtent[0], meshData->boundData.halfExtent[msh::AXIS_X]));
        TC_ASSERT(math::compare_float(info.halfExtent[1], meshData->boundData.halfExtent[msh::AXIS_Y]));
        TC_ASSERT(math::compare_float(info.halfExtent[2], meshData->boundData.halfExtent[msh::AXIS_Z]));
#endif // #if ENGINE_DEBUG_DATATEST

        if (!commitMeshInfo(info, *meshData))
        {
            TC_LOG_ERROR(std::format("loadMeshInfo: inconsistent record in '{}'", fileName).c_str());
            return false;
        }

        return true;
    }

    void loadFiletoMesh(const std::string& fileName, meshData* meshdata, uint id)
    {
        auto result = rapidobj::ParseFile(fileName);

        if (result.error)
        {
            auto errorMsg = result.error.code.message();
            const std::string errorLog = "Failed to load file : " + fileName + '\n' + errorMsg;
            TC_LOG_ERROR(errorLog.c_str());
            return;
        }

        rapidobj::Triangulate(result);

        if (result.error)
        {
            auto errorMsg = result.error.code.message();
            const std::string errorLog = "Failed to triangulate file : " + fileName + '\n' + errorMsg;
            TC_LOG_ERROR(errorLog.c_str());
            return;
        }

        std::vector<uint> indices;

        for (const auto& shape : result.shapes)
        {
            for (auto index : shape.mesh.indices)
            {
                indices.push_back(index.position_index);
            }
        }

        meshdata->boundData.halfExtent[msh::AXIS_X] = 0.0f;
        meshdata->boundData.halfExtent[msh::AXIS_Y] = 0.0f;
        meshdata->boundData.halfExtent[msh::AXIS_Z] = 0.0f;

        //check if the mesh is centered correctly(0,0,0)
#if ENGINE_DEBUG_DATATEST
        float xMin = FLT_MAX;
        float yMin = FLT_MAX;
        float zMin = FLT_MAX;
#endif // #if ENGINE_DEBUG_DATATEST

        for (uint i = 0; i < result.attributes.positions.size(); i += 3)
        {
            const float x = result.attributes.positions[i + 0];
            const float y = result.attributes.positions[i + 1];
            const float z = result.attributes.positions[i + 2];

#if ENGINE_DEBUG_DATATEST
            meshdata->boundData.halfExtent[msh::AXIS_X] = std::max(meshdata->boundData.halfExtent[msh::AXIS_X], x);
            meshdata->boundData.halfExtent[msh::AXIS_Y] = std::max(meshdata->boundData.halfExtent[msh::AXIS_Y], y);
            meshdata->boundData.halfExtent[msh::AXIS_Z] = std::max(meshdata->boundData.halfExtent[msh::AXIS_Z], z);

            xMin = std::min(xMin, x);
            yMin = std::min(yMin, y);
            zMin = std::min(zMin, z);
        }

        math::compare_float(xMin + meshdata->boundData.halfExtent[msh::AXIS_X], 0.0f);
        math::compare_float(yMin + meshdata->boundData.halfExtent[msh::AXIS_Y], 0.0f);
        math::compare_float(zMin + meshdata->boundData.halfExtent[msh::AXIS_Z], 0.0f);
#else // #if ENGINE_DEBUG_DATATEST
        }
#endif // #else // #if ENGINE_DEBUG_DATATEST

        buffer* vbs = e_globBufAllocator.alloc(reinterpret_cast<char*>(result.attributes.positions.data()), static_cast<uint>(sizeof(float) * result.attributes.positions.size()), 3,
            GBF_NONE, buf::RESOURCE_ONETIME | buf::RESOURCE_UPLOAD);
        buffer* norm = nullptr;
        //make sure that the model file contains normal data and it's vertex normal not face normal
        if (result.attributes.normals.size() > 0)
        {
            norm = e_globBufAllocator.alloc(reinterpret_cast<char*>(result.attributes.normals.data()), static_cast<uint>(sizeof(float) * result.attributes.normals.size()), 3,
                GBF_NONE, buf::RESOURCE_ONETIME | buf::RESOURCE_UPLOAD);
            TC_ASSERT(result.attributes.normals.size() == result.attributes.positions.size());
        }
        else
        {
            norm = nullptr;
        }
        //TODO : not support now
        //meshdata->idxLine = createIndexBuffer(result.shapes[0].lines.indices.data(), static_cast<uint>(sizeof(uint) * result.shapes[0].lines.indices.size()));

        if (!loadMeshInfo(fileName, meshdata, static_cast<uint>(result.attributes.positions.size() / 3)))
        {
            return;
        }

        meshlet::encodeMeshStreams(*meshdata, indices, static_cast<uint>(result.attributes.positions.size() / 3), meshdata->meshlets);

        e_globRenderer.uploadMeshToUB(vbs, norm, meshdata, id, 0);
    }

    void uploadLoadedMesh(meshData* meshdata, float* p, float* n, uint* i, uint vNum, uint iNum, uint id)
    {
        buffer* vbs = e_globBufAllocator.alloc(reinterpret_cast<char*>(p), static_cast<uint>(sizeof(float) * 3 * vNum), 3,
            buf::GBF_SRV, buf::RESOURCE_ONETIME | buf::RESOURCE_UPLOAD);
        buffer* norm = e_globBufAllocator.alloc(reinterpret_cast<char*>(n), static_cast<uint>(sizeof(float) * 3 * vNum), 3,
            buf::GBF_SRV, buf::RESOURCE_ONETIME | buf::RESOURCE_UPLOAD);

        meshlet::encodeMeshStreams(*meshdata, std::span<const uint>(i, iNum), vNum, meshdata->meshlets);

        e_globRenderer.uploadMeshToUB(vbs, norm, meshdata, id, 0);
    }

    buffer* loadTextureFromFile(const std::wstring& filename, bool mip)
    {
        DirectX::TexMetadata metadata{};
        DirectX::ScratchImage scratchImage;
        DirectX::ScratchImage mipImage;

        const HRESULT loadResult = DirectX::LoadFromHDRFile(filename.c_str(), &metadata, scratchImage);
        if (FAILED(loadResult))
        {
            TC_LOG_ERROR("loadTextureFromFile: LoadFromHDRFile failed");
            return nullptr;
        }

        //we assume there will be only one image from one file
        const DirectX::Image* image = scratchImage.GetImages();
        if (image == nullptr || scratchImage.GetImageCount() == 0)
        {
            TC_LOG_ERROR("loadTextureFromFile: no image data after load");
            return nullptr;
        }

        const uint maxDim = std::max(static_cast<uint>(image->width), static_cast<uint>(image->height));

        uint mipSize = 1;

        if (mip)
        {
            mipSize = static_cast<uint>(log2(maxDim));
            DirectX::GenerateMipMaps(*image, DirectX::TEX_FILTER_DEFAULT, mipSize, mipImage);
            image = mipImage.GetImages();
        }

        std::vector<D3D12_SUBRESOURCE_DATA> subresources;

        for (uint i = 0; i < mipSize; ++i)
        {
            D3D12_SUBRESOURCE_DATA subresource;
            subresource.RowPitch = image[i].rowPitch;
            subresource.SlicePitch = image[i].slicePitch;
            subresource.pData = image[i].pixels;

            subresources.push_back(subresource);
        }

        const uint uWidth = static_cast<uint>(image->width);
        const uint uHeight = static_cast<uint>(image->height);
        buffer* buf = e_globBufAllocator.alloc(nullptr, uWidth * uHeight, 1, buf::GBF_SRV, buf::RESOURCE_TEXTURE, image->format, uWidth, uHeight, static_cast<UINT16>(mipSize));

        {
            const HRESULT allocResetResult = render::getCmdQueue(render::QUEUE_COPY)->getAllocator()->Reset();
            TC_CONDITION(SUCCEEDED(allocResetResult), "Failed to reset copy allocator for texture upload");
            const HRESULT listResetResult = render::getCmdQueue(render::QUEUE_COPY)->getCmdList()->Reset(render::getCmdQueue(render::QUEUE_COPY)->getAllocator().Get(), nullptr);
            TC_CONDITION(SUCCEEDED(listResetResult), "Failed to reset copy command list for texture upload");
            //render::getCmdQueue(render::QUEUE_COPY)->getCmdList()->Close();
            //// The "before" state is not important. It will be resolved by the resource state tracker.
            //CD3DX12_RESOURCE_BARRIER barrier = CD3DX12_RESOURCE_BARRIER::Transition(buffer->resource.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES);
            //render::getCmdQueue(render::QUEUE_COPY)->getCmdList()->ResourceBarrier(1, &barrier);
        
            const UINT64 requiredSize = GetRequiredIntermediateSize(buf->getResource(), 0, static_cast<uint>(subresources.size()));
            
            // Create a temporary (intermediate) resource for uploading the subresources
            Microsoft::WRL::ComPtr<ID3D12Resource> intermediateResource;
            
            CD3DX12_HEAP_PROPERTIES heap_property = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
            CD3DX12_RESOURCE_DESC bufDesc = CD3DX12_RESOURCE_DESC::Buffer(requiredSize);
            
            const HRESULT intermediateResult = e_globRenderer.device->CreateCommittedResource(&heap_property, D3D12_HEAP_FLAG_NONE, &bufDesc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&intermediateResource));
            TC_CONDITION(SUCCEEDED(intermediateResult), "Failed to create intermediate upload resource");
            
            UpdateSubresources(render::getCmdQueue(render::QUEUE_COPY)->getCmdList().Get(), buf->getResource(), intermediateResource.Get(), 0, 0, static_cast<uint>(subresources.size()), subresources.data());

            intermediates.push_back(intermediateResource);
        }

        render::getCmdQueue(render::QUEUE_COPY)->execute({ render::getCmdQueue(render::QUEUE_COPY)->getCmdList().Get() });

        render::getCmdQueue(render::QUEUE_COPY)->flush();
        intermediates.clear();

        return buf;
    }
}

namespace buf
{
    bool copyResource(Microsoft::WRL::ComPtr<ID3D12Resource>& resource, void* data, uint offset, uint size)
    {
        if (data == nullptr)
        {
            return true;
        }

        if (!uploadRangeValid(resource->GetDesc().Width, offset, size))
        {
            TC_LOG_ERROR(std::format("buf::copyResource: offset {} + size {} exceeds resource width {}; upload rejected", offset, size, resource->GetDesc().Width).c_str());
            return false;
        }

        UINT8* pVertexDataBegin = nullptr;
        CD3DX12_RANGE readRange(0, 0);
        const HRESULT mapResult = resource->Map(0, &readRange, reinterpret_cast<void**>(&pVertexDataBegin));
        if (FAILED(mapResult) || pVertexDataBegin == nullptr)
        {
            TC_LOG_ERROR(std::format("buf::copyResource: Map failed (hr 0x{:08X}); upload skipped", static_cast<unsigned long>(mapResult)).c_str());
            return false;
        }
        memcpy(pVertexDataBegin + offset, data, size);
        resource->Unmap(0, nullptr);
        return true;
    }

    D3D12_RESOURCE_STATES createResource(Microsoft::WRL::ComPtr<ID3D12Resource>& resource, CD3DX12_RESOURCE_DESC* bufDesc, uint size, void* data, CD3DX12_CLEAR_VALUE* clear, uint flags)
    {
        CD3DX12_HEAP_PROPERTIES heap_property;
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;

        if (flags & RESOURCE_UPLOAD)
        {
            heap_property = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
            state = D3D12_RESOURCE_STATE_GENERIC_READ;
        }
        else if (flags & RESOURCE_READBACK)
        {
            heap_property = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_READBACK);
            state = D3D12_RESOURCE_STATE_COPY_DEST;
        }
        else if (flags & RESOURCE_COPY)
        {
            heap_property = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
            state = D3D12_RESOURCE_STATE_COPY_DEST;
        }
        else
        {
            heap_property = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
            state = D3D12_RESOURCE_STATE_COMMON;
        }

        if (flags & RESOURCE_DEPTH)
        {
            state = D3D12_RESOURCE_STATE_DEPTH_WRITE;
        }

        const HRESULT committedResult = e_globRenderer.device->CreateCommittedResource(&heap_property, D3D12_HEAP_FLAG_NONE, bufDesc,
            state, clear, IID_PPV_ARGS(&resource));
        TC_CONDITION(SUCCEEDED(committedResult), "Failed to create committed resource");

        if (data)
        {
            if (flags & RESOURCE_UPLOAD)
            {
                copyResource(resource, data, 0, size);
            }
            else
            {
                //cannot do direct map/unmap for non-upload resources
                e_globRenderer.uploadCopyGPUBuffer(resource.Get(), data, size);
            }
        }

        return state;
    }

	bool loadResources()
	{
        //create depth buffer
        //{
        //    uint width = e_globWindow.width();
        //    uint height = e_globWindow.height();

        //    buffer* depth = e_globBufAllocator.alloc(nullptr, 0, 3, GBF_DEPTH_STENCIL, buf::RESOURCE_DEPTH | buf::RESOURCE_TEXTURE, DXGI_FORMAT_D32_FLOAT, width, height, 1);
        //}

        //create image buffer
        {
            uint width = e_globWindow.width();
            uint height = e_globWindow.height();

            e_globBufAllocator.alloc(nullptr, 0, 3, buf::GBF_RT | buf::GBF_SRV, buf::RESOURCE_TEXTURE, DXGI_FORMAT_R32_UINT, width, height, 1);

            //{
            //    bufferContainer[IMAGE_IRRADIANCE] = loadTextureFromFile(L"asset/texture/Sierra_Madre_B_Ref.irr.hdr", true);
            //    bufferContainer[IMAGE_ENVIRONMENT] = loadTextureFromFile(L"asset/texture/Sierra_Madre_B_Ref.hdr", true);
            //}

            //after copying all image buffer flush
            //cmdqueue::getCmdQueue(cmdqueue::QUEUE_COPY)->execute({ render::getCmdQueue(render::QUEUE_COPY)->getCmdList().Get() });
            //
            //cmdqueue::getCmdQueue(cmdqueue::QUEUE_COPY)->flush();
            //intermediates.clear();
        }

		return true;
	}

    void cleanUp()
    {
    }


    //uint_8
    static_assert(graphicBufferFlags::GBF_COUNT < 8);

    constexpr uint DESCRIPTOR_SIZE = sizeof(descriptor);

    uint estimateBufferSize(uint_8 flags)
    {
        uint count = 0;

        for (uint i = 0; i < graphicBufferFlags::GBF_COUNT; ++i)
        {
            if(flags & (1 << i)) count += DESCRIPTOR_SIZE;
        }

        //buffer struct
        count += sizeof(buffer);

        return count;
    }

    char* viewAllocator::allocateUAVs(char* viewPos, buffer* buf, [[maybe_unused]] const CD3DX12_RESOURCE_DESC& bufDesc, UINT16 mipSlice, [[maybe_unused]] UINT16 mipViewCount)
    {
        D3D12_UNORDERED_ACCESS_VIEW_DESC view = {};
        if (bufDesc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D)
        {
            view.Format = bufDesc.Format;
            view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            view.Texture2D.MipSlice = mipSlice;
            view.Texture2D.PlaneSlice = 0;
        }
        else
        {
            //we will forcely use R32 for UAVs since we will use our own packing unpacking for raw byte buffer
            view.Format = DXGI_FORMAT_R32_FLOAT;
            view.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            view.Buffer.FirstElement = 0;
            view.Buffer.NumElements = buf->header.dataSize / sizeof(float);
        }

        descriptor* descriptorPos = reinterpret_cast<descriptor*>(viewPos);

        *descriptorPos = render::getHeap(render::DESCRIPTORHEAP_BUFFER)->requestdescriptor(buf::BUFFER_UAV_TYPE, buf, &view);

#if ENGINE_DEBUG_RESOURCEVIEW
        recordResourceView(buf, *descriptorPos, buf::BUFFER_UAV_TYPE);
#endif // ENGINE_DEBUG_RESOURCEVIEW

        return viewPos + sizeof(descriptor);
    }

    char* viewAllocator::allocateCBVs(char* viewPos, buffer* buf, [[maybe_unused]] const CD3DX12_RESOURCE_DESC& bufDesc, [[maybe_unused]] UINT16 mipSlice, [[maybe_unused]] UINT16 mipViewCount)
    {
        D3D12_CONSTANT_BUFFER_VIEW_DESC view = {};

        const uint size = buf->header.dataSize;

        view.BufferLocation = buf->resource->GetGPUVirtualAddress();
        view.SizeInBytes = size;

        descriptor* descriptorPos = reinterpret_cast<descriptor*>(viewPos);

        *descriptorPos = render::getHeap(render::DESCRIPTORHEAP_BUFFER)->requestdescriptor(buf::BUFFER_CONSTANT_TYPE, buf, &view);

#if ENGINE_DEBUG_RESOURCEVIEW
        recordResourceView(buf, *descriptorPos, buf::BUFFER_CONSTANT_TYPE);
#endif // ENGINE_DEBUG_RESOURCEVIEW

        return viewPos + sizeof(descriptor);
    }

    char* viewAllocator::allocateSRVs(char* viewPos, buffer* buf, const CD3DX12_RESOURCE_DESC& bufDesc, UINT16 mipSlice, UINT16 mipViewCount)
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC view = {};
        descriptor* descriptorPos = reinterpret_cast<descriptor*>(viewPos);

        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        if (buf->header.packedData.texture)
        {
            view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            view.Texture2D.MipLevels = (mipViewCount == 0) ? bufDesc.MipLevels : mipViewCount;
            view.Texture2D.MostDetailedMip = mipSlice;
            view.Format = bufDesc.Format;
        }
        else
        {
            D3D12_BUFFER_SRV desc = {};
            desc.NumElements = buf->header.dataSize / sizeof(float);
            desc.StructureByteStride = 0;
            desc.FirstElement = 0;
            desc.Flags = D3D12_BUFFER_SRV_FLAG_RAW;

            view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            view.Format = DXGI_FORMAT_R32_TYPELESS;
            view.Buffer = desc;
        }

        *descriptorPos = render::getHeap(render::DESCRIPTORHEAP_BUFFER)->requestdescriptor(buf::BUFFER_IMAGE_TYPE, buf, &view);

#if ENGINE_DEBUG_RESOURCEVIEW
        recordResourceView(buf, *descriptorPos, buf::BUFFER_IMAGE_TYPE);
#endif // ENGINE_DEBUG_RESOURCEVIEW

        return viewPos + sizeof(descriptor);
    }

    char* viewAllocator::allocateDepthViews(char* viewPos, buffer* buf, [[maybe_unused]] const CD3DX12_RESOURCE_DESC& bufDesc, [[maybe_unused]] UINT16 mipSlice, [[maybe_unused]] UINT16 mipViewCount)
    {
        D3D12_DEPTH_STENCIL_VIEW_DESC view = {};

        //TODO : pass the value for format size
        view.Format = DXGI_FORMAT_D32_FLOAT;
        view.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        view.Flags = D3D12_DSV_FLAG_NONE;

        descriptor* descriptorPos = reinterpret_cast<descriptor*>(viewPos);

        *descriptorPos = render::getHeap(render::DESCRIPTORHEAP_DEPTH)->requestdescriptor(buf::BUFFER_DEPTH_TYPE, buf, &view);

#if ENGINE_DEBUG_RESOURCEVIEW
        recordResourceView(buf, *descriptorPos, buf::BUFFER_DEPTH_TYPE);
#endif // ENGINE_DEBUG_RESOURCEVIEW

        return viewPos + sizeof(descriptor);
    }

    char* viewAllocator::allocateRenderTarget(char* viewPos, buffer* buf, const CD3DX12_RESOURCE_DESC& bufDesc, [[maybe_unused]] UINT16 mipSlice, [[maybe_unused]] UINT16 mipViewCount)
    {
        D3D12_RENDER_TARGET_VIEW_DESC view = {};
        view.Format = bufDesc.Format;
        //force render target to texture2d
        view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;

        descriptor* descriptorPos = reinterpret_cast<descriptor*>(viewPos);

        *descriptorPos = render::getHeap(render::DESCRIPTORHEAP_RENDERTARGET)->requestdescriptor(buf::BUFFER_RT_TYPE, buf, &view);

#if ENGINE_DEBUG_RESOURCEVIEW
        recordResourceView(buf, *descriptorPos, buf::BUFFER_RT_TYPE);
#endif // ENGINE_DEBUG_RESOURCEVIEW

        return viewPos + sizeof(descriptor);
    }
};

uint buffer::getElemSize() const
{
    return header.dataSize / (header.packedData.stride * sizeof(float));
}

uint buffer::getId() const
{
    return header.bufferId;
}

ID3D12Resource* buffer::getResource() const
{
    return resource.Get();
}

buffer_header* buffer::getHeader()
{
    return &header;
}

const buffer_header* buffer::getHeader() const
{
    return &header;
}

bool buffer::uploadBuffer(uint size, uint offset, void* data)
{
    if (data == nullptr)
    {
        TC_LOG_ERROR("buffer::uploadBuffer: data is nullptr; nothing uploaded");
        return false;
    }

    if (size == 0)
    {
        return true;
    }

    if (!buf::uploadRangeValid(header.dataSize, offset, size))
    {
        TC_LOG_ERROR(std::format("buffer::uploadBuffer: offset {} + size {} exceeds capacity {} (buffer id {}); upload rejected",
            offset, size, header.dataSize, header.bufferId).c_str());
        return false;
    }

    UINT8* pVertexDataBegin = nullptr;
    CD3DX12_RANGE readRange(0, 0);
    const HRESULT mapResult = resource->Map(0, &readRange, reinterpret_cast<void**>(&pVertexDataBegin));
    if (FAILED(mapResult) || pVertexDataBegin == nullptr)
    {
        TC_LOG_ERROR(std::format("buffer::uploadBuffer: Map failed (hr 0x{:08X}, buffer id {}); upload skipped",
            static_cast<unsigned long>(mapResult), header.bufferId).c_str());
        return false;
    }

    memcpy(pVertexDataBegin + offset, data, size);
    resource->Unmap(0, nullptr);
    return true;
}

descriptor* buffer::getDesc(buf::graphicBufferFlags flag)
{
    uint offset = 0;
    for (uint j = 1; j < flag; j <<= 1)
    {
        if (header.packedData.viewFlags & j)
        {
            offset += buf::DESCRIPTOR_SIZE;
        }
    }

    TC_ASSERT(header.packedData.viewFlags & flag);

    char* loc = reinterpret_cast<char*>(this) + offset + BUFFER_VIEW_OFFSET;

    return reinterpret_cast<descriptor*>(loc);
}

CD3DX12_RESOURCE_BARRIER buffer::getTransition(D3D12_RESOURCE_STATES after)
{
    if (curState == after) TC_LOG_WARNING("You are trying to transit same state");

    const D3D12_RESOURCE_STATES before = curState;
    curState = after;

    return CD3DX12_RESOURCE_BARRIER::Transition(resource.Get(), before, after);
}

D3D12_RESOURCE_STATES buffer::getCurResourceState() const
{
    return curState;
}

bool buffer::mapBuffer(unsigned char** dataPtr)
{
    if (dataPtr == nullptr)
    {
        TC_LOG_ERROR("buffer::mapBuffer: dataPtr is nullptr; not mapped");
        return false;
    }

    *dataPtr = nullptr;
    CD3DX12_RANGE readRange(0, 0);
    const HRESULT mapResult = resource->Map(0, &readRange, reinterpret_cast<void**>(dataPtr));
    if (FAILED(mapResult) || *dataPtr == nullptr)
    {
        *dataPtr = nullptr;
        TC_LOG_ERROR(std::format("buffer::mapBuffer: Map failed (hr 0x{:08X}, buffer id {})",
            static_cast<unsigned long>(mapResult), header.bufferId).c_str());
        return false;
    }
    return true;
}

void buffer::unmapBuffer()
{
    resource->Unmap(0, nullptr);
}

bool buffer::mapReadbackBuffer(unsigned char** dataPtr, uint readSize)
{
    CD3DX12_RANGE readRange(0, readSize);
    const HRESULT hr = resource->Map(0, &readRange, reinterpret_cast<void**>(dataPtr));
    if (FAILED(hr) || *dataPtr == nullptr)
    {
        *dataPtr = nullptr;
        return false;
    }
    return true;
}

void buffer::unmapReadbackBuffer()
{
    CD3DX12_RANGE writtenRange(0, 0);
    resource->Unmap(0, &writtenRange);
}

void arena_free_list::reset(uint capacity)
{
    capacityBytes = capacity;
    blocks.clear();

    if (capacity > 0)
    {
        blocks.emplace_back(0, capacity);
    }
}

bool arena_free_list::reserve(uint size, uint& start)
{
    if (size == 0)
    {
        return false;
    }

    const auto fit = std::find_if(blocks.begin(), blocks.end(), [size](const std::pair<uint, uint>& block) { return block.second >= size; });
    if (fit == blocks.end())
    {
        return false;
    }

    start = fit->first;
    fit->first += size;
    fit->second -= size;

    if (fit->second == 0)
    {
        blocks.erase(fit);
    }

    return true;
}

bool arena_free_list::release(uint start, uint size)
{
    if (size == 0)
    {
        return false;
    }

    const UINT64 end = static_cast<UINT64>(start) + size;
    if (end > capacityBytes)
    {
        return false;
    }

    auto next = std::find_if(blocks.begin(), blocks.end(), [start](const std::pair<uint, uint>& block) { return block.first >= start; });
    auto prev = next;
    const bool hasPrev = next != blocks.begin();
    if (hasPrev)
    {
        --prev;
    }
    const bool hasNext = next != blocks.end();

    const bool overlapsPrev = hasPrev && (static_cast<UINT64>(prev->first) + prev->second > start);
    const bool overlapsNext = hasNext && (end > next->first);
    if (overlapsPrev || overlapsNext)
    {
        return false;
    }

    const bool joinsPrev = hasPrev && (static_cast<UINT64>(prev->first) + prev->second == start);
    const bool joinsNext = hasNext && (end == next->first);
    if (joinsPrev && joinsNext)
    {
        prev->second += size + next->second;
        blocks.erase(next);
    }
    else if (joinsPrev)
    {
        prev->second += size;
    }
    else if (joinsNext)
    {
        next->first = start;
        next->second += size;
    }
    else
    {
        blocks.insert(next, std::make_pair(start, size));
    }

    return true;
}

#if ENGINE_DEBUG_RESOURCEVIEW || ENGINE_VALIDATOR_ON
uint arena_free_list::capacity() const
{
    return capacityBytes;
}

uint arena_free_list::usedBytes() const
{
    uint freeBytes = 0;
    for (const auto& block : blocks)
    {
        freeBytes += block.second;
    }

    TC_ASSERT(freeBytes <= capacityBytes);
    return capacityBytes - freeBytes;
}

uint arena_free_list::blockCount() const
{
    return static_cast<uint>(blocks.size());
}

bool arena_free_list::block(uint index, uint& start, uint& size) const
{
    if (index < blocks.size())
    {
        start = blocks[index].first;
        size = blocks[index].second;
        return true;
    }

    start = 0;
    size = 0;
    return false;
}
#endif // ENGINE_DEBUG_RESOURCEVIEW || ENGINE_VALIDATOR_ON

void buffer_allocator::freeInternal(uint startPos, uint size, uint bufferId)
{
    if (!freeList.release(startPos, size))
    {
        TC_LOG_ERROR("freeInternal Error! freed range overlaps the free list or exceeds the arena");
        return;
    }

    for (auto iter = memBlocks.begin(); iter < memBlocks.end(); ++iter)
    {
        auto& current = *iter;

        if (current->header.bufferId == bufferId)
        {
#if ENGINE_DEBUG_RESOURCEVIEW
            buf::resourceDebugInfo* info = buf::debugInfoTable.find(bufferId);
            if (info != nullptr)
            {
                info->owner = nullptr;
            }
#endif // ENGINE_DEBUG_RESOURCEVIEW

            current->~buffer();
            memBlocks.erase(iter);
            return;
        }
    }

    TC_LOG_ERROR("freeInternal Error! something wrong with memBlocks");
}

void buffer_id_source::reset(uint firstId)
{
    nextId = firstId;
}

bool buffer_id_source::acquire(uint& id)
{
    if (nextId == BUFFER_ID_INVALID)
    {
        id = BUFFER_ID_INVALID;
        return false;
    }

    id = nextId;
    ++nextId;
    return true;
}

void buffer_allocator::init()
{
    data = new char[BUFFER_MAX_SIZE];
    idSource.reset(0);

    freeList.reset(BUFFER_MAX_SIZE);
}

buffer* buffer_allocator::alloc(char* bufferData, uint size, uint stride, uint_8 viewFlags,
    uint flag, DXGI_FORMAT format, UINT64 width, UINT height, UINT16 mipLevels, DirectX::XMFLOAT4 clearColor, ID3D12Resource* resource, UINT16 mipSlice, UINT16 mipViewCount, const char* debugName, std::source_location debugLoc)
{
    //cbv size should be multiplied by 256 bytes
    if (viewFlags & (buf::graphicBufferFlags::GBF_CBV))
    {
        size = ((size / CBVALLIGNMENT) + 1) * CBVALLIGNMENT;
    }

    const UINT64 rawSize = static_cast<UINT64>(buf::estimateBufferSize(viewFlags)) + (bufferData != nullptr ? size : 0u);
    uint totalSize = 0;
    if (!buf::alignArenaSize(rawSize, totalSize))
    {
        TC_LOG_ERROR("buffer_allocator::alloc: allocation size overflows the arena size type");
        return nullptr;
    }

    uint pos = 0;
    if (!freeList.reserve(totalSize, pos))
    {
        return nullptr;
    }
    TC_ASSERT((pos % BUFFER_ARENA_ALIGNMENT) == 0);

    uint newId = BUFFER_ID_INVALID;
    if (!idSource.acquire(newId))
    {
        freeList.release(pos, totalSize);
        TC_LOG_ERROR("buffer_allocator::alloc: buffer id space exhausted");
        return nullptr;
    }

    char* allocatedData = data + pos;

    buffer* buf = new (allocatedData) buffer();

    buf->header.dataSize = size;
    buf->header.totalSize = totalSize;
    buf->header.bufferId = newId;
    buf->header.packedData.allocated = 1;
    buf->header.packedData.viewFlags = viewFlags;
    buf->header.packedData.stride = stride;
    buf->header.packedData.lifetime = (flag & buf::RESOURCE_ONETIME) ? 1 : 0;
    buf->header.packedData.texture = (flag & buf::RESOURCE_TEXTURE) ? 1 : 0;
    buf->header.packedData.external = (resource != nullptr) ? 1 : 0;

    D3D12_RESOURCE_FLAGS resourceFlag = D3D12_RESOURCE_FLAG_NONE;

    if (viewFlags & (buf::graphicBufferFlags::GBF_DEPTH_STENCIL))
    {
        resourceFlag |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    }
    if (viewFlags & (buf::graphicBufferFlags::GBF_UAV))
    {
        resourceFlag |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    }
    if (viewFlags & (buf::graphicBufferFlags::GBF_RT))
    {
        resourceFlag |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    }
    if (!(viewFlags & (buf::graphicBufferFlags::GBF_SRV)))
    {
        resourceFlag |= D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
    }

    CD3DX12_RESOURCE_DESC bufDesc;
    
    if (flag & buf::RESOURCE_TEXTURE)
    {
        bufDesc = CD3DX12_RESOURCE_DESC::Tex2D(format, width, height, 1, (UINT16)mipLevels, 1, 0);
    }
    else
    {
        bufDesc = CD3DX12_RESOURCE_DESC::Buffer(size);
    }

    bufDesc.Flags = resourceFlag;

    CD3DX12_CLEAR_VALUE clearValue;

    if (resource == nullptr)
    {
        if (flag & buf::RESOURCE_CLEAR)
        {
            if ((flag & buf::RESOURCE_DEPTH))
            {
                clearValue = CD3DX12_CLEAR_VALUE(format, 0.0f, 0);
            }
            else if (flag & buf::RESOURCE_TEXTURE)
            {
                float color[4];
                color[0] = clearColor.x;
                color[1] = clearColor.y;
                color[2] = clearColor.z;
                color[3] = clearColor.w;

                clearValue = CD3DX12_CLEAR_VALUE(format, color);
            }

            buf->curState = buf::createResource(buf->resource, &bufDesc, size, bufferData, &clearValue, flag);
        }
        else
        {
            buf->curState = buf::createResource(buf->resource, &bufDesc, size, bufferData, nullptr, flag);
        }
    }
    else
    {
        if (flag & buf::RESOURCE_SHARED)
        {
            buf->resource = resource;
        }
        else
        {
            buf->resource.Attach(resource);
        }
        buf->curState = D3D12_RESOURCE_STATE_COMMON;
    }

#if ENGINE_DEBUG_RESOURCEVIEW
    {
        const uint bufferId = buf->header.bufferId;
        buf::resourceDebugInfo* viewInfo = buf::debugInfoTable.ensure(bufferId);
        if (viewInfo != nullptr)
        {
            viewInfo->views.clear();
        }
    }
#endif // ENGINE_DEBUG_RESOURCEVIEW

    //views
    char* viewPos = allocatedData + BUFFER_VIEW_OFFSET;

    for (uint i = 0; i < buf::graphicBufferFlags::GBF_COUNT; ++i)
    {
        if (viewFlags & (1 << i))
        {
            viewPos = buf::allocateViews[i](viewPos, buf, bufDesc, mipSlice, mipViewCount);
        }
    }

    buf->baseLoc = viewPos;

    //cpu data
    if (bufferData)
    {
        memcpy(viewPos, bufferData, size);
        viewPos += size;
    }

    const uint addrDiff = (uint)(viewPos - allocatedData);

    TC_ASSERT(addrDiff <= totalSize && (totalSize - addrDiff) < BUFFER_ARENA_ALIGNMENT);

#if ENGINE_DEBUG_RESOURCEVIEW
    {
        const uint bufferId = buf->header.bufferId;
        buf::resourceDebugInfo* infoPtr = buf::debugInfoTable.ensure(bufferId);
        if (infoPtr != nullptr)
        {
            buf::resourceDebugInfo& info = *infoPtr;
            info.valid = true;
            info.owner = buf;
            info.cpuArenaBytes = buf->header.totalSize;
            info.viewFlags = buf->header.packedData.viewFlags;
            info.texture = buf->header.packedData.texture ? true : false;
            info.external = buf->header.packedData.external ? true : false;
            info.oneTime = buf->header.packedData.lifetime ? true : false;

            // Format the name once into info.name
#if ENGINE_DEBUG_RESOURCENAME
            if (debugName != nullptr)
            {
                snprintf(info.name, sizeof(info.name), "%s", debugName);
            }
            else
            {
                const char* fileName = debugLoc.file_name();
                const char* lastSlash = strrchr(fileName, '\\');
                if (lastSlash != nullptr)
                {
                    fileName = lastSlash + 1;
                }
                snprintf(info.name, sizeof(info.name), "%s:%u", fileName, debugLoc.line());
            }
#else // ENGINE_DEBUG_RESOURCENAME
            {
                const char* fileName = debugLoc.file_name();
                const char* lastSlash = strrchr(fileName, '\\');
                if (lastSlash != nullptr)
                {
                    fileName = lastSlash + 1;
                }
                snprintf(info.name, sizeof(info.name), "%s:%u", fileName, debugLoc.line());
            }
            (void)debugName;
#endif // ENGINE_DEBUG_RESOURCENAME

            const char* fileName = debugLoc.file_name();
            const char* lastSlash = strrchr(fileName, '\\');
            if (lastSlash != nullptr)
            {
                fileName = lastSlash + 1;
            }
            info.file = fileName;
            info.line = debugLoc.line();

            // Cache immutable resource metadata
            ID3D12Resource* res = buf->resource.Get();
            if (res != nullptr)
            {
                const D3D12_RESOURCE_DESC desc = res->GetDesc();
                info.dimension = desc.Dimension;
                info.format = desc.Format;
                info.width = desc.Width;
                info.height = desc.Height;
                info.mipLevels = desc.MipLevels;

                info.gpuBytes = e_globRenderer.device->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;

                D3D12_HEAP_PROPERTIES props = {};
                D3D12_HEAP_FLAGS heapFlags = D3D12_HEAP_FLAG_NONE;
                res->GetHeapProperties(&props, &heapFlags);
                info.heapType = props.Type;
            }
            else
            {
                info.gpuBytes = 0;
                info.heapType = D3D12_HEAP_TYPE_DEFAULT;
                info.dimension = D3D12_RESOURCE_DIMENSION_UNKNOWN;
                info.format = DXGI_FORMAT_UNKNOWN;
                info.width = 0;
                info.height = 0;
                info.mipLevels = 0;
            }
        }
    }
#endif // ENGINE_DEBUG_RESOURCEVIEW

    memBlocks.push_back(buf);

    return buf;
}

void buffer_allocator::free(uint index)
{
    bool found = false;
    std::ptrdiff_t startDiff = 0;
    uint size = 0;

    for (auto& mem : memBlocks)
    {
        if (mem->header.bufferId == index)
        {
            startDiff = reinterpret_cast<char*>(mem) - data;
            found = true;
            size = mem->header.totalSize;
        }
    }

    if (!found)
    {
        TC_LOG_ERROR("Trying to free vacant buffer");
        return;
    }

    if (startDiff < 0 || startDiff > static_cast<std::ptrdiff_t>((std::numeric_limits<uint>::max)()))
    {
        TC_LOG_ERROR("Trying to free buffer with an out-of-range arena offset");
        return;
    }

    freeInternal(static_cast<uint>(startDiff), size, index);
}

#if ENGINE_DEBUG_RESOURCEVIEW
uint buffer_allocator::getArenaCapacity() const
{
    return freeList.capacity();
}

uint buffer_allocator::getArenaUsed() const
{
    return freeList.usedBytes();
}

uint buffer_allocator::getFreeBlockCount() const
{
    return freeList.blockCount();
}

void buffer_allocator::getFreeBlock(uint i, uint& start, uint& size) const
{
    freeList.block(i, start, size);
}

namespace buf
{
    inline const char* formatBytes(UINT64 bytes)
    {
        static char buffer[32];
        if (bytes < 1024)
        {
            snprintf(buffer, sizeof(buffer), "%llu B", bytes);
        }
        else if (bytes < 1024 * 1024)
        {
            snprintf(buffer, sizeof(buffer), "%.2f KiB", bytes / 1024.0);
        }
        else if (bytes < 1024 * 1024 * 1024)
        {
            snprintf(buffer, sizeof(buffer), "%.2f MiB", bytes / (1024.0 * 1024.0));
        }
        else
        {
            snprintf(buffer, sizeof(buffer), "%.2f GiB", bytes / (1024.0 * 1024.0 * 1024.0));
        }
        return buffer;
    }

    static const char* viewTypeLabel(BUFFER_TYPE type)
    {
        switch (type)
        {
        case BUFFER_VERTEX_TYPE:
            return "VB";
        case BUFFER_CONSTANT_TYPE:
            return "CBV";
        case BUFFER_UAV_TYPE:
            return "UAV";
        case BUFFER_IMAGE_TYPE:
            return "SRV";
        case BUFFER_RT_TYPE:
            return "RTV";
        case BUFFER_INDEX_TYPE:
            return "IB";
        case BUFFER_DEPTH_TYPE:
            return "DSV";
        default:
            return "UNKNOWN";
        }
    }

    void guiResourceViewerSetting()
    {
        uint liveCount = 0;
        uint viewCount = 0;
        uint viewsPerHeap[render::DESCRIPTORHEAP_MAX] = {};
        for (uint id = 0; id < debugInfoTable.count(); ++id)
        {
            const resourceDebugInfo& info = *debugInfoTable.find(id);
            if (info.valid && info.owner != nullptr)
            {
                liveCount++;
                viewCount += (uint)info.views.size();
                for (const auto& rec : info.views)
                {
                    if (rec.heapIndex < render::DESCRIPTORHEAP_MAX)
                    {
                        viewsPerHeap[rec.heapIndex]++;
                    }
                }
            }
        }

        ImGui::Text("%u views across %u resources | RTV %u | CBV_SRV_UAV %u | DSV %u",
                    viewCount, liveCount, viewsPerHeap[render::DESCRIPTORHEAP_RENDERTARGET],
                    viewsPerHeap[render::DESCRIPTORHEAP_BUFFER], viewsPerHeap[render::DESCRIPTORHEAP_DEPTH]);

        const ImVec2 tableOuterSize(0.0f, ImGui::GetContentRegionAvail().y * 0.65f);
        if (ImGui::BeginTable("ViewList", 8, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY, tableOuterSize))
        {
            ImGui::TableSetupColumn("Resource");
            ImGui::TableSetupColumn("Id");
            ImGui::TableSetupColumn("View Type");
            ImGui::TableSetupColumn("Desc Heap");
            ImGui::TableSetupColumn("Slot");
            ImGui::TableSetupColumn("Kind");
            ImGui::TableSetupColumn("Size");
            ImGui::TableSetupColumn("State");
            ImGui::TableHeadersRow();

            uint rowIndex = 0;
            for (uint id = 0; id < debugInfoTable.count(); ++id)
            {
                const resourceDebugInfo& info = *debugInfoTable.find(id);
                if (!info.valid || info.owner == nullptr || info.views.empty())
                {
                    continue;
                }

                for (uint v = 0; v < info.views.size(); ++v)
                {
                    const auto& rec = info.views[v];

                    ImGui::PushID((int)rowIndex);
                    ImGui::TableNextRow();

                    if (info.external)
                    {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
                    }

                    ImGui::TableSetColumnIndex(0);
                    if (ImGui::Selectable(info.name, render::getSelectedResourceId() == id, ImGuiSelectableFlags_SpanAllColumns))
                    {
                        render::setSelectedResourceId(render::getSelectedResourceId() == id ? BUFFER_ID_INVALID : id);
                    }

                    ImGui::TableSetColumnIndex(1);
                    ImGui::Text("%u", id);

                    ImGui::TableSetColumnIndex(2);
                    ImGui::Text("%s", viewTypeLabel(rec.viewType));

                    ImGui::TableSetColumnIndex(3);
                    ImGui::Text("%s", render::getDescHeapLabel(static_cast<render::descriptorHeapIndex>(rec.heapIndex)));

                    ImGui::TableSetColumnIndex(4);
                    ImGui::Text("%u", rec.heapOffset);

                    ImGui::TableSetColumnIndex(5);
                    if (info.texture)
                    {
                        const char* dimStr = "UNKNOWN";
                        switch (info.dimension)
                        {
                        case D3D12_RESOURCE_DIMENSION_TEXTURE2D:
                            dimStr = "TEXTURE2D";
                            break;
                        case D3D12_RESOURCE_DIMENSION_TEXTURE3D:
                            dimStr = "TEXTURE3D";
                            break;
                        default:
                            break;
                        }
                        ImGui::Text("%s / %u", dimStr, info.format);
                    }
                    else
                    {
                        ImGui::Text("BUFFER");
                    }

                    ImGui::TableSetColumnIndex(6);
                    ImGui::Text("%s", formatBytes(info.gpuBytes));

                    ImGui::TableSetColumnIndex(7);
                    const char* stateStr = "COMMON";
                    if (info.owner != nullptr)
                    {
                        const D3D12_RESOURCE_STATES state = info.owner->getCurResourceState();
                        switch (state)
                        {
                        case D3D12_RESOURCE_STATE_GENERIC_READ:
                            stateStr = "READ";
                            break;
                        case D3D12_RESOURCE_STATE_UNORDERED_ACCESS:
                            stateStr = "UAV";
                            break;
                        case D3D12_RESOURCE_STATE_COPY_DEST:
                            stateStr = "COPY_DST";
                            break;
                        case D3D12_RESOURCE_STATE_COPY_SOURCE:
                            stateStr = "COPY_SRC";
                            break;
                        default:
                            break;
                        }
                    }
                    ImGui::Text("%s", stateStr);

                    if (info.external)
                    {
                        ImGui::PopStyleColor();
                    }

                    ImGui::PopID();
                    rowIndex++;
                }
            }

            ImGui::EndTable();
        }

        const uint selectedId = render::getSelectedResourceId();
        if (selectedId != BUFFER_ID_INVALID)
        {
            ImGui::Separator();
            ImGui::Text("Selected: %s", getResourceDisplayName(selectedId));

            if (selectedId < debugInfoTable.count())
            {
                const resourceDebugInfo& info = *debugInfoTable.find(selectedId);
                if (info.valid && info.owner != nullptr)
                {
                    ImGui::Text("BufferId: %u", selectedId);
                    ImGui::Text("CPU Arena: %u bytes", info.cpuArenaBytes);
                    ImGui::Text("GPU Memory: %s", formatBytes(info.gpuBytes));
                    ImGui::Text("Dim/Format/Mips: %u %u %u", info.width, info.height, info.mipLevels);
                    ImGui::Text("Views: %u", (uint)info.views.size());
                }
            }
        }
    }

    void guiMemoryViewerSetting()
    {
        const uint capacity = e_globBufAllocator.getArenaCapacity();
        const uint used = e_globBufAllocator.getArenaUsed();
        const float fraction = (float)used / (float)capacity;

        ImGui::ProgressBar(fraction, ImVec2(-1, 0), "");
        ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
        ImGui::Text("%u / %u MiB", used / (1024 * 1024), capacity / (1024 * 1024));

        ImDrawList* drawList = ImGui::GetWindowDrawList();
        const ImVec2 contentPos = ImGui::GetCursorScreenPos();
        ImVec2 contentSize = ImGui::GetContentRegionAvail();
        contentSize.y = 30;

        const float barWidth = contentSize.x;
        const ImU32 allocColor = ImGui::GetColorU32(ImVec4(0.2f, 0.8f, 0.2f, 1.0f));
        const ImU32 freeColor = ImGui::GetColorU32(ImVec4(0.2f, 0.2f, 0.2f, 1.0f));

        uint allocatedStart = 0;
        const uint freeBlockCount = e_globBufAllocator.getFreeBlockCount();
        for (uint i = 0; i < freeBlockCount; ++i)
        {
            uint start = 0, size = 0;
            e_globBufAllocator.getFreeBlock(i, start, size);

            if (start > allocatedStart)
            {
                float startFrac = (float)allocatedStart / (float)capacity;
                float sizeFrac = (float)(start - allocatedStart) / (float)capacity;
                float x0 = contentPos.x + startFrac * barWidth;
                float x1 = x0 + sizeFrac * barWidth;
                drawList->AddRectFilled(ImVec2(x0, contentPos.y), ImVec2(x1, contentPos.y + contentSize.y), allocColor);
            }

            float startFrac = (float)start / (float)capacity;
            float sizeFrac = (float)size / (float)capacity;
            float x0 = contentPos.x + startFrac * barWidth;
            float x1 = x0 + sizeFrac * barWidth;
            drawList->AddRectFilled(ImVec2(x0, contentPos.y), ImVec2(x1, contentPos.y + contentSize.y), freeColor);

            allocatedStart = start + size;
        }

        if (allocatedStart < capacity)
        {
            float startFrac = (float)allocatedStart / (float)capacity;
            float sizeFrac = (float)(capacity - allocatedStart) / (float)capacity;
            float x0 = contentPos.x + startFrac * barWidth;
            float x1 = x0 + sizeFrac * barWidth;
            drawList->AddRectFilled(ImVec2(x0, contentPos.y), ImVec2(x1, contentPos.y + contentSize.y), allocColor);
        }

        ImGui::Dummy(ImVec2(0, 30));

        uint debugLiveBufferCount = 0;
        for (uint id = 0; id < debugInfoTable.count(); ++id)
        {
            if (debugInfoTable.find(id)->valid && debugInfoTable.find(id)->owner != nullptr)
            {
                debugLiveBufferCount++;
            }
        }

        ImGui::Text("Live buffers: %u", debugLiveBufferCount);
        ImGui::Text("Free blocks: %u", freeBlockCount);

        ImGui::Separator();

        UINT64 localBudget = 0, localUsage = 0;
        UINT64 nonLocalBudget = 0, nonLocalUsage = 0;
        const bool localAvailable = e_globRenderer.getVideoMemoryInfo(DXGI_MEMORY_SEGMENT_GROUP_LOCAL, localBudget, localUsage);
        const bool nonLocalAvailable = e_globRenderer.getVideoMemoryInfo(DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, nonLocalBudget, nonLocalUsage);

        if (localAvailable)
        {
            char localUsageText[32];
            char localBudgetText[32];
            snprintf(localUsageText, sizeof(localUsageText), "%s", formatBytes(localUsage));
            snprintf(localBudgetText, sizeof(localBudgetText), "%s", formatBytes(localBudget));
            ImGui::Text("Local VRAM: %s / %s", localUsageText, localBudgetText);
        }
        else
        {
            ImGui::Text("Local VRAM: unavailable");
        }

        if (nonLocalAvailable)
        {
            char nonLocalUsageText[32];
            char nonLocalBudgetText[32];
            snprintf(nonLocalUsageText, sizeof(nonLocalUsageText), "%s", formatBytes(nonLocalUsage));
            snprintf(nonLocalBudgetText, sizeof(nonLocalBudgetText), "%s", formatBytes(nonLocalBudget));
            ImGui::Text("Non-Local VRAM: %s / %s", nonLocalUsageText, nonLocalBudgetText);
        }
        else
        {
            ImGui::Text("Non-Local VRAM: unavailable");
        }

        ImGui::Separator();

        struct HeapGroup
        {
            D3D12_HEAP_TYPE type;
            const char* label;
            UINT64 totalSize;
            uint resourceCount;
            uint maxResourceSize;
        };

        HeapGroup heapGroups[5] = {
            { D3D12_HEAP_TYPE_DEFAULT, "Default", 0, 0, 0 },
            { D3D12_HEAP_TYPE_UPLOAD, "Upload", 0, 0, 0 },
            { D3D12_HEAP_TYPE_READBACK, "Readback", 0, 0, 0 },
            { D3D12_HEAP_TYPE_CUSTOM, "Custom", 0, 0, 0 },
            { (D3D12_HEAP_TYPE)999, "Attached (External)", 0, 0, 0 }
        };

        for (uint id = 0; id < debugInfoTable.count(); ++id)
        {
            const resourceDebugInfo& info = *debugInfoTable.find(id);
            if (!info.valid || info.owner == nullptr)
            {
                continue;
            }

            int groupIdx = -1;
            if (info.external)
            {
                groupIdx = 4;
            }
            else if (info.heapType == D3D12_HEAP_TYPE_DEFAULT)
            {
                groupIdx = 0;
            }
            else if (info.heapType == D3D12_HEAP_TYPE_UPLOAD)
            {
                groupIdx = 1;
            }
            else if (info.heapType == D3D12_HEAP_TYPE_READBACK)
            {
                groupIdx = 2;
            }
            else if (info.heapType == D3D12_HEAP_TYPE_CUSTOM)
            {
                groupIdx = 3;
            }

            if (groupIdx >= 0)
            {
                if (!info.external)
                {
                    heapGroups[groupIdx].totalSize += info.gpuBytes;
                }
                heapGroups[groupIdx].resourceCount++;
                if (info.gpuBytes > heapGroups[groupIdx].maxResourceSize)
                {
                    heapGroups[groupIdx].maxResourceSize = (uint)info.gpuBytes;
                }
            }
        }

        for (int i = 0; i < 5; ++i)
        {
            if (heapGroups[i].resourceCount > 0)
            {
                char headerLabel[256];
                char totalSizeText[32];
                snprintf(totalSizeText, sizeof(totalSizeText), "%s", formatBytes(heapGroups[i].totalSize));
                snprintf(headerLabel, sizeof(headerLabel), "%s - %u resources, %s", heapGroups[i].label, heapGroups[i].resourceCount, totalSizeText);
                if (ImGui::CollapsingHeader(headerLabel))
                {
                    for (uint id = 0; id < debugInfoTable.count(); ++id)
                    {
                        const resourceDebugInfo& info = *debugInfoTable.find(id);
                        if (!info.valid || info.owner == nullptr)
                        {
                            continue;
                        }

                        bool match = false;
                        if (i == 4 && info.external)
                        {
                            match = true;
                        }
                        else if (i < 4 && !info.external)
                        {
                            if ((i == 0 && info.heapType == D3D12_HEAP_TYPE_DEFAULT) ||
                                (i == 1 && info.heapType == D3D12_HEAP_TYPE_UPLOAD) ||
                                (i == 2 && info.heapType == D3D12_HEAP_TYPE_READBACK) ||
                                (i == 3 && info.heapType == D3D12_HEAP_TYPE_CUSTOM))
                            {
                                match = true;
                            }
                        }

                        if (match && heapGroups[i].maxResourceSize > 0)
                        {
                            const float barFrac = (float)info.gpuBytes / (float)heapGroups[i].maxResourceSize;
                            ImGui::ProgressBar(barFrac, ImVec2(-1, 0), "");
                            ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
                            ImGui::Text("%s (%s)", info.name, formatBytes(info.gpuBytes));
                        }
                    }
                }
            }
        }
    }
}
#endif // ENGINE_DEBUG_RESOURCEVIEW
