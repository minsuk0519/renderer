#include "property_harness.hpp"

#include <render/shader_defines.hpp>
#include <system/config.hpp>
#include <system/defines.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <numeric>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    void traversalFail(const char* file, int line, const std::string& message)
    {
        ::test::recordFailure(file, line, message);
    }

#define TRAVERSAL_FAIL(message) traversalFail(__FILE__, __LINE__, (message))

    const std::filesystem::path CULLING_SHADER = "data/shader/source/culling.hlsl";
    const std::filesystem::path SHADER_SOURCE = "../Engine/src/render/shader.cpp";

    constexpr uint INSTANCE_FIELD_MAX = (1u << traversal::INSTANCE_BITS) - 1u;
    constexpr uint NODE_FIELD_MAX = (1u << traversal::NODE_INDEX_BITS) - 1u;
    constexpr uint CLUSTER_FIELD_MAX = (1u << traversal::CLUSTER_INDEX_BITS) - 1u;

    struct nodeEntry
    {
        uint instanceID = 0;
        uint nodeIndex = 0;
        bool retest = false;
    };

    struct clusterEntry
    {
        uint instanceID = 0;
        uint clusterIndex = 0;
    };

    uint packNode(uint instanceID, uint nodeIndex, bool retest)
    {
        return nodeIndex | (instanceID << traversal::NODE_INSTANCE_SHIFT) | (retest ? traversal::NODE_RETEST_BIT : 0u);
    }

    nodeEntry unpackNode(uint entry)
    {
        nodeEntry out;
        out.nodeIndex = entry & NODE_FIELD_MAX;
        out.instanceID = (entry >> traversal::NODE_INSTANCE_SHIFT) & INSTANCE_FIELD_MAX;
        out.retest = (entry & traversal::NODE_RETEST_BIT) != 0;
        return out;
    }

    uint packCluster(uint instanceID, uint clusterIndex)
    {
        return clusterIndex | (instanceID << traversal::CLUSTER_INSTANCE_SHIFT);
    }

    clusterEntry unpackCluster(uint entry)
    {
        clusterEntry out;
        out.clusterIndex = entry & CLUSTER_FIELD_MAX;
        out.instanceID = (entry >> traversal::CLUSTER_INSTANCE_SHIFT) & INSTANCE_FIELD_MAX;
        return out;
    }

    uint fitOf(uint base, uint count, uint capacity)
    {
        return base < capacity ? (std::min)(count, capacity - base) : 0u;
    }

    uint readyPrefixModel(const std::vector<bool>& ready, uint laneCount)
    {
        std::array<uint, 4> ballot{};
        for (uint lane = 0; lane < laneCount && lane < 128; ++lane)
        {
            if (ready[lane])
            {
                ballot[lane / 32] |= 1u << (lane % 32);
            }
        }
        uint prefix = 0;
        for (uint word = 0; word < 4; ++word)
        {
            const uint unready = ~ballot[word];
            if (unready != 0)
            {
                prefix += static_cast<uint>(std::countr_zero(unready));
                break;
            }
            prefix += 32;
        }
        return (std::min)(prefix, laneCount);
    }

    uint leadingReady(const std::vector<bool>& ready, uint laneCount)
    {
        uint count = 0;
        while (count < laneCount && ready[count])
        {
            ++count;
        }
        return count;
    }

    std::string readText(const std::filesystem::path& path)
    {
        std::ifstream stream(path, std::ios::binary);
        std::string out;
        char c = 0;
        while (stream.get(c))
        {
            out.push_back(c);
        }
        return out;
    }

    std::string withoutWhitespace(const std::string& text)
    {
        std::string out;
        out.reserve(text.size());
        for (const char c : text)
        {
            if (c != ' ' && c != '\t' && c != '\r' && c != '\n')
            {
                out.push_back(c);
            }
        }
        return out;
    }

    size_t occurrences(const std::string& text, std::string_view needle)
    {
        size_t count = 0;
        size_t at = text.find(needle);
        while (at != std::string::npos)
        {
            ++count;
            at = text.find(needle, at + needle.size());
        }
        return count;
    }

    bool isIdentifierChar(char c)
    {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    }

    std::set<std::string> identifiersWithPrefix(const std::string& text, std::string_view prefix)
    {
        std::set<std::string> found;
        size_t at = text.find(prefix);
        while (at != std::string::npos)
        {
            const bool startOk = at == 0 || !isIdentifierChar(text[at - 1]);
            size_t end = at;
            while (end < text.size() && isIdentifierChar(text[end]))
            {
                ++end;
            }
            if (startOk && end > at + prefix.size())
            {
                found.insert(text.substr(at, end - at));
            }
            at = text.find(prefix, end);
        }
        return found;
    }

    void expectPinned(const std::string& normalized, const std::filesystem::path& source, std::string_view statement, size_t minimumCount = 1)
    {
        if (occurrences(normalized, statement) < minimumCount)
        {
            TRAVERSAL_FAIL(std::format("{} no longer contains '{}' at least {} time(s); update the model in traversal_layout.test.cpp", source.generic_string(), statement, minimumCount));
        }
    }

    struct region
    {
        const char* name = "";
        uint begin = 0;
        uint end = 0;
    };
}

TEST(traversal_roundtrip_node_entries_at_field_bounds)
{
    const uint instances[] = { 0u, 1u, MAX_OBJECTS - 1, INSTANCE_FIELD_MAX };
    const uint nodes[] = { 0u, 1u, MAX_DAG_BVH_NODES - 1, NODE_FIELD_MAX };
    for (const uint instanceID : instances)
    {
        for (const uint nodeIndex : nodes)
        {
            for (const bool retest : { false, true })
            {
                const uint packed = packNode(instanceID, nodeIndex, retest);
                const nodeEntry back = unpackNode(packed);
                if (back.instanceID != instanceID || back.nodeIndex != nodeIndex || back.retest != retest)
                {
                    TRAVERSAL_FAIL(std::format("node entry ({}, {}, {}) unpacked as ({}, {}, {})", instanceID, nodeIndex, retest, back.instanceID, back.nodeIndex, back.retest));
                }
                EXPECT_NE(packed, traversal::NOT_READY);
                EXPECT_EQ(packed >> (traversal::NODE_INSTANCE_SHIFT + traversal::INSTANCE_BITS + 1), 0u);
            }
        }
    }
}

TEST(traversal_roundtrip_cluster_entries_at_field_bounds)
{
    const uint instances[] = { 0u, 1u, MAX_OBJECTS - 1, INSTANCE_FIELD_MAX };
    const uint clusters[] = { 0u, 1u, MAX_MESHES_CLUSTERS - 1, MAX_OBJECTS * MAX_MESHES_CLUSTERS - 1, CLUSTER_FIELD_MAX };
    for (const uint instanceID : instances)
    {
        for (const uint clusterIndex : clusters)
        {
            const uint packed = packCluster(instanceID, clusterIndex);
            const clusterEntry back = unpackCluster(packed);
            if (back.instanceID != instanceID || back.clusterIndex != clusterIndex)
            {
                TRAVERSAL_FAIL(std::format("cluster entry ({}, {}) unpacked as ({}, {})", instanceID, clusterIndex, back.instanceID, back.clusterIndex));
            }
            EXPECT_NE(packed, traversal::NOT_READY);
        }
    }
    EXPECT_TRUE(MAX_OBJECTS - 1 <= INSTANCE_FIELD_MAX);
    EXPECT_TRUE(MAX_DAG_BVH_NODES - 1 <= NODE_FIELD_MAX);
    EXPECT_TRUE(MAX_OBJECTS * MAX_MESHES_CLUSTERS - 1 <= CLUSTER_FIELD_MAX);
}

TEST(traversal_roundtrip_property_entries_are_injective_and_never_not_ready)
{
    const auto property = [] {
        const uint instanceA = *rc::gen::inRange<uint>(0, MAX_OBJECTS);
        const uint instanceB = *rc::gen::oneOf(rc::gen::just(instanceA), rc::gen::inRange<uint>(0, MAX_OBJECTS));
        const uint nodeA = *rc::gen::oneOf(rc::gen::inRange<uint>(0, MAX_DAG_BVH_NODES), rc::gen::just(MAX_DAG_BVH_NODES - 1));
        const uint nodeB = *rc::gen::oneOf(rc::gen::just(nodeA), rc::gen::inRange<uint>(0, MAX_DAG_BVH_NODES));
        const bool retestA = *rc::gen::arbitrary<bool>();
        const bool retestB = *rc::gen::arbitrary<bool>();
        const uint clusterA = *rc::gen::oneOf(rc::gen::inRange<uint>(0, CLUSTER_FIELD_MAX + 1), rc::gen::just(CLUSTER_FIELD_MAX));
        const uint clusterB = *rc::gen::oneOf(rc::gen::just(clusterA), rc::gen::inRange<uint>(0, CLUSTER_FIELD_MAX + 1));

        const uint nodePackedA = packNode(instanceA, nodeA, retestA);
        const uint nodePackedB = packNode(instanceB, nodeB, retestB);
        RC_ASSERT(nodePackedA != traversal::NOT_READY);
        const nodeEntry nodeBack = unpackNode(nodePackedA);
        RC_ASSERT(nodeBack.instanceID == instanceA);
        RC_ASSERT(nodeBack.nodeIndex == nodeA);
        RC_ASSERT(nodeBack.retest == retestA);
        const bool sameNodeTuple = instanceA == instanceB && nodeA == nodeB && retestA == retestB;
        RC_ASSERT((nodePackedA == nodePackedB) == sameNodeTuple);

        const uint clusterPackedA = packCluster(instanceA, clusterA);
        const uint clusterPackedB = packCluster(instanceB, clusterB);
        RC_ASSERT(clusterPackedA != traversal::NOT_READY);
        const clusterEntry clusterBack = unpackCluster(clusterPackedA);
        RC_ASSERT(clusterBack.instanceID == instanceA);
        RC_ASSERT(clusterBack.clusterIndex == clusterA);
        RC_ASSERT((clusterPackedA == clusterPackedB) == (instanceA == instanceB && clusterA == clusterB));
    };
    EXPECT_PROPERTY("node and cluster entries round-trip every in-range field, distinct tuples pack to distinct words, and no entry equals NOT_READY", property);
}

TEST(traversal_invariant_shader_pack_functions_match_the_model)
{
    const std::string shader = withoutWhitespace(readText(CULLING_SHADER));
    if (shader.empty())
    {
        TRAVERSAL_FAIL(std::format("cannot read {} (run Tests.exe from Game)", CULLING_SHADER.generic_string()));
        return;
    }
    expectPinned(shader, CULLING_SHADER, "returnnodeIndex|(instanceID<<TRAV_NODE_INSTANCE_SHIFT)|(retest?TRAV_NODE_RETEST_BIT:0u);");
    expectPinned(shader, CULLING_SHADER, "nodeIndex=entry&((1u<<TRAV_NODE_INDEX_BITS)-1u);instanceID=(entry>>TRAV_NODE_INSTANCE_SHIFT)&((1u<<TRAV_INSTANCE_BITS)-1u);retest=(entry&TRAV_NODE_RETEST_BIT)!=0;");
    expectPinned(shader, CULLING_SHADER, "returnclusterIndex|(instanceID<<TRAV_CLUSTER_INSTANCE_SHIFT);");
    expectPinned(shader, CULLING_SHADER, "clusterIndex=entry&((1u<<TRAV_CLUSTER_INDEX_BITS)-1u);instanceID=(entry>>TRAV_CLUSTER_INSTANCE_SHIFT)&((1u<<TRAV_INSTANCE_BITS)-1u);");
    expectPinned(shader, CULLING_SHADER, "uint4ballot=WaveActiveBallot(ready);uintprefix=0;for(uintword=0;word<4;++word){uintunready=~ballot[word];if(unready!=0){prefix+=firstbitlow(unready);break;}prefix+=32;}returnmin(prefix,WaveGetLaneCount());");
    expectPinned(shader, CULLING_SHADER, "uintfit=base<capacity?min(count,capacity-base):0;", 2);
    expectPinned(shader, CULLING_SHADER, "uintfit=occludedBase<capacity?min(occludedTotal,capacity-occludedBase):0;");
    expectPinned(shader, CULLING_SHADER, "if(occludedByHZB&&slot<capacity)");
    expectPinned(shader, CULLING_SHADER, "if(listIndex>=deferredLimit())");
    expectPinned(shader, CULLING_SHADER, "uintstoredCount=min(reserved,visibleLimit());");
}

TEST(traversal_invariant_every_traversal_define_the_shader_uses_is_emitted_by_shader_cpp)
{
    const std::string shader = readText(CULLING_SHADER);
    const std::string source = readText(SHADER_SOURCE);
    if (shader.empty() || source.empty())
    {
        TRAVERSAL_FAIL("cannot read culling.hlsl or shader.cpp (run Tests.exe from Game)");
        return;
    }
    const std::set<std::string> emitted = identifiersWithPrefix(source, "TRAV_");
    const std::set<std::string> emittedStats = identifiersWithPrefix(source, "DAGSTAT_");
    size_t used = 0;
    for (const std::string& name : identifiersWithPrefix(shader, "TRAV_"))
    {
        ++used;
        if (!emitted.contains(name))
        {
            TRAVERSAL_FAIL(std::format("culling.hlsl uses {} but shader.cpp never defines it", name));
        }
    }
    for (const std::string& name : identifiersWithPrefix(shader, "DAGSTAT_"))
    {
        ++used;
        if (!emittedStats.contains(name))
        {
            TRAVERSAL_FAIL(std::format("culling.hlsl uses {} but shader.cpp never defines it", name));
        }
    }
    EXPECT_TRUE(used >= 20);

    const std::string normalizedSource = withoutWhitespace(source);
    const char* const definePins[] = {
        "makeShaderDefine(L\"TRAV_NOT_READY\",traversal::NOT_READY)",
        "makeShaderDefine(L\"TRAV_NODE_INSTANCE_SHIFT\",traversal::NODE_INSTANCE_SHIFT)",
        "makeShaderDefine(L\"TRAV_NODE_RETEST_BIT\",traversal::NODE_RETEST_BIT)",
        "makeShaderDefine(L\"TRAV_NODE_INDEX_BITS\",traversal::NODE_INDEX_BITS)",
        "makeShaderDefine(L\"TRAV_INSTANCE_BITS\",traversal::INSTANCE_BITS)",
        "makeShaderDefine(L\"TRAV_CLUSTER_INDEX_BITS\",traversal::CLUSTER_INDEX_BITS)",
        "makeShaderDefine(L\"TRAV_CLUSTER_INSTANCE_SHIFT\",traversal::CLUSTER_INSTANCE_SHIFT)",
        "makeShaderDefine(L\"TRAV_NODE_QUEUE_OFFSET\",traversal::NODE_QUEUE_OFFSET)",
        "makeShaderDefine(L\"TRAV_P1_CLUSTER_QUEUE_OFFSET\",traversal::P1_CLUSTER_QUEUE_OFFSET)",
        "makeShaderDefine(L\"TRAV_P2_CLUSTER_QUEUE_OFFSET\",traversal::P2_CLUSTER_QUEUE_OFFSET)",
        "makeShaderDefine(L\"TRAV_DEFERRED_OFFSET\",traversal::DEFERRED_OFFSET)",
    };
    for (const char* const pin : definePins)
    {
        expectPinned(normalizedSource, SHADER_SOURCE, pin);
    }
}

TEST(traversal_invariant_property_reservations_store_exactly_min_of_total_and_capacity)
{
    const auto property = [] {
        const uint capacity = *rc::gen::oneOf(rc::gen::inRange<uint>(0, 80), rc::gen::just(traversal::CLUSTER_QUEUE_CAPACITY));
        const std::vector<uint> counts = *rc::gen::container<std::vector<uint>>(rc::gen::oneOf(rc::gen::inRange<uint>(0, 40), rc::gen::just(0u)));
        uint cursor = 0;
        uint storedTotal = 0;
        uint dropped = 0;
        std::vector<uint> writes;
        for (const uint count : counts)
        {
            const uint base = cursor;
            cursor += count;
            const uint fit = fitOf(base, count, capacity);
            RC_ASSERT(fit <= count);
            for (uint i = 0; i < fit; ++i)
            {
                RC_ASSERT(base + i < capacity);
                writes.push_back(base + i);
            }
            storedTotal += fit;
            dropped += count - fit;
        }
        RC_ASSERT(storedTotal == (std::min)(cursor, capacity));
        RC_ASSERT(dropped == cursor - (std::min)(cursor, capacity));
        std::sort(writes.begin(), writes.end());
        for (size_t i = 0; i < writes.size(); ++i)
        {
            RC_ASSERT(writes[i] == i);
        }
    };
    EXPECT_PROPERTY("for any reservation sequence the stored slots are exactly [0, min(write, cap)) once each, and the drop count is write - min(write, cap)", property);
}

TEST(traversal_commutativity_property_reservation_order_does_not_change_stored_or_dropped_totals)
{
    const auto property = [] {
        const uint capacity = *rc::gen::inRange<uint>(0, 100);
        std::vector<uint> counts = *rc::gen::container<std::vector<uint>>(rc::gen::inRange<uint>(0, 30));
        const auto totals = [capacity](const std::vector<uint>& order) {
            uint cursor = 0;
            uint storedTotal = 0;
            for (const uint count : order)
            {
                storedTotal += fitOf(cursor, count, capacity);
                cursor += count;
            }
            return std::array<uint, 2>{ storedTotal, cursor - storedTotal };
        };
        const std::array<uint, 2> reference = totals(counts);
        std::mt19937_64 shuffler(*rc::gen::arbitrary<uint64_t>());
        std::shuffle(counts.begin(), counts.end(), shuffler);
        RC_ASSERT(totals(counts) == reference);
    };
    EXPECT_PROPERTY("permuting the order of queue reservations never changes how many entries are stored or dropped", property);
}

TEST(traversal_fuzz_reservation_fit_at_capacity_boundaries)
{
    const uint top = (std::numeric_limits<uint>::max)();
    EXPECT_EQ(fitOf(0, 0, 0), 0u);
    EXPECT_EQ(fitOf(0, 5, 0), 0u);
    EXPECT_EQ(fitOf(0, 5, 5), 5u);
    EXPECT_EQ(fitOf(4, 5, 5), 1u);
    EXPECT_EQ(fitOf(5, 5, 5), 0u);
    EXPECT_EQ(fitOf(6, 1, 5), 0u);
    EXPECT_EQ(fitOf(top, 1, top), 0u);
    EXPECT_EQ(fitOf(top - 1, 5, top), 1u);
    EXPECT_EQ(fitOf(0, top, traversal::NODE_QUEUE_CAPACITY), traversal::NODE_QUEUE_CAPACITY);
}

TEST(traversal_invariant_property_ready_prefix_counts_leading_ready_lanes)
{
    const auto property = [] {
        const uint laneCount = *rc::gen::element(4u, 16u, 32u, 64u, 128u);
        std::vector<bool> ready(128, false);
        const uint mode = *rc::gen::inRange<uint>(0, 3);
        const uint cut = *rc::gen::inRange<uint>(0, laneCount + 1);
        for (uint lane = 0; lane < 128; ++lane)
        {
            ready[lane] = mode == 0 ? *rc::gen::arbitrary<bool>() : (mode == 1 ? lane < cut : true);
        }
        RC_ASSERT(readyPrefixModel(ready, laneCount) == leadingReady(ready, laneCount));
        RC_ASSERT(readyPrefixModel(ready, laneCount) <= laneCount);
    };
    EXPECT_PROPERTY("readyPrefix equals the number of consecutive ready lanes from lane 0 and never exceeds the wave size", property);
}

TEST(traversal_invariant_buffer_regions_are_ordered_contiguous_and_fill_exactly_the_queues)
{
    const region regions[] = {
        { "header", 0, traversal::HEADER_BYTES },
        { "instanceTable", traversal::INSTANCE_TABLE_OFFSET, traversal::INSTANCE_TABLE_OFFSET + MAX_OBJECTS * 4 },
        { "groupWork", traversal::GROUP_WORK_OFFSET, traversal::GROUP_WORK_OFFSET + traversal::MAX_GROUPS * 4 },
        { "nodeQueue", traversal::NODE_QUEUE_OFFSET, traversal::NODE_QUEUE_OFFSET + traversal::NODE_QUEUE_CAPACITY * 4 },
        { "p1ClusterQueue", traversal::P1_CLUSTER_QUEUE_OFFSET, traversal::P1_CLUSTER_QUEUE_OFFSET + traversal::CLUSTER_QUEUE_CAPACITY * 4 },
        { "p2ClusterQueue", traversal::P2_CLUSTER_QUEUE_OFFSET, traversal::P2_CLUSTER_QUEUE_OFFSET + traversal::CLUSTER_QUEUE_CAPACITY * 4 },
        { "deferred", traversal::DEFERRED_OFFSET, traversal::DEFERRED_OFFSET + traversal::DEFERRED_CAPACITY * 4 },
    };
    for (size_t i = 0; i < std::size(regions); ++i)
    {
        EXPECT_TRUE(regions[i].begin % 4 == 0);
        EXPECT_TRUE(regions[i].begin <= regions[i].end);
        if (i > 0 && regions[i].begin != regions[i - 1].end)
        {
            TRAVERSAL_FAIL(std::format("{} starts at {} but {} ends at {}", regions[i].name, regions[i].begin, regions[i - 1].name, regions[i - 1].end));
        }
    }
    EXPECT_EQ(regions[std::size(regions) - 1].end, traversal::BYTES);
    EXPECT_TRUE(static_cast<unsigned long long>(traversal::BYTES) <= static_cast<unsigned long long>(BUFFER_MAX_SIZE));

    EXPECT_EQ(traversal::NODE_QUEUE_OFFSET + traversal::FRAME_FILL_DWORDS * 4, traversal::DEFERRED_OFFSET);
    EXPECT_EQ(traversal::NODE_QUEUE_OFFSET + traversal::PASS2_FILL_DWORDS * 4, traversal::P1_CLUSTER_QUEUE_OFFSET);
    EXPECT_TRUE(traversal::FILL_GROUPS * traversal::FILL_THREADS >= traversal::FRAME_FILL_DWORDS);
    EXPECT_TRUE((traversal::FILL_GROUPS - 1) * traversal::FILL_THREADS < traversal::FRAME_FILL_DWORDS);
    EXPECT_TRUE(traversal::GROUP_WORK_OFFSET + traversal::MAX_GROUPS * 4 <= traversal::NODE_QUEUE_OFFSET);
    EXPECT_TRUE((traversal::PASS2_FILL_DWORDS + traversal::FILL_THREADS - 1) / traversal::FILL_THREADS * traversal::FILL_THREADS >= traversal::MAX_GROUPS);
}

TEST(traversal_invariant_header_fields_and_stat_slots_are_distinct_and_in_range)
{
    const uint headerFields[] = {
        traversal::HDR_NODE_WRITE, traversal::HDR_NODE_READ, traversal::HDR_NODE_PENDING, traversal::HDR_DEFERRED_COUNT,
        traversal::HDR_P1_CLUSTER_WRITE, traversal::HDR_P1_CLUSTER_READ, traversal::HDR_P2_CLUSTER_WRITE, traversal::HDR_P2_CLUSTER_READ,
    };
    std::set<uint> seenHeader;
    for (const uint field : headerFields)
    {
        EXPECT_TRUE(field % 4 == 0);
        EXPECT_TRUE(field + 4 <= traversal::HEADER_BYTES);
        EXPECT_TRUE(seenHeader.insert(field).second);
    }
    EXPECT_EQ(traversal::HEADER_DWORDS * 4, traversal::HEADER_BYTES);

    const uint dagSlots[] = {
        dagstats::P1_NODES_TESTED, dagstats::P1_CLUSTERS_EMITTED, dagstats::P1_BVH_INSTANCES, dagstats::P2_NODES_TESTED,
        dagstats::P2_CLUSTERS_EMITTED, dagstats::P2_BVH_INSTANCES, dagstats::P1_NODES_HZB_DEFERRED, dagstats::P1_DEFER_LIST_FULL,
        dagstats::P2_NODES_HZB_CULLED, dagstats::P2_NODES_REVIVED, dagstats::GUARD_REJECTED, dagstats::P1_SEED_NODES,
        dagstats::P2_SEED_NODES, dagstats::P1_NODE_QUEUE_DROPPED, dagstats::P2_NODE_QUEUE_DROPPED, dagstats::P1_CLUSTER_QUEUE_DROPPED,
        dagstats::P2_CLUSTER_QUEUE_DROPPED, dagstats::P1_ITERATIONS, dagstats::P2_ITERATIONS, dagstats::P1_ITEMS,
        dagstats::P2_ITEMS, dagstats::P1_EMPTY_POLLS, dagstats::P2_EMPTY_POLLS, dagstats::P1_GROUPS_WITH_WORK,
        dagstats::P2_GROUPS_WITH_WORK, dagstats::P1_ITERATION_CAP_HIT, dagstats::P2_ITERATION_CAP_HIT,
    };
    std::set<uint> seenStats;
    for (const uint slot : dagSlots)
    {
        EXPECT_TRUE(slot >= cullslots::STAT_PASS1_SNAPSHOT_BASE_SLOT + cullslots::STAT_PASS_SLOT_COUNT);
        EXPECT_TRUE(slot <= dagstats::LAST_SLOT);
        EXPECT_TRUE(slot < cullslots::DEBUG_STATS_SLOT_COUNT);
        EXPECT_TRUE(seenStats.insert(slot).second);
    }
    EXPECT_EQ(*seenStats.rbegin(), dagstats::LAST_SLOT);

    const uint perPassStats[] = {
        cullslots::STAT_CLUSTER_CANDIDATE_SLOT, cullslots::STAT_FRUSTUM_CULLED_SLOT, cullslots::STAT_HZB_OCCLUDED_SLOT, cullslots::STAT_SURVIVOR_SLOT,
        cullslots::STAT_TRI_CANDIDATE_SLOT, cullslots::STAT_TRI_SURVIVOR_SLOT, cullslots::STAT_VISIBLE_DROPPED_SLOT,
    };
    std::set<uint> seenPerPass;
    for (const uint slot : perPassStats)
    {
        EXPECT_TRUE(slot < cullslots::STAT_PASS_SLOT_COUNT);
        EXPECT_TRUE(seenPerPass.insert(slot).second);
    }

    std::vector<uint> clusterSizeWords;
    for (uint i = 0; i < 4; ++i)
    {
        clusterSizeWords.push_back(cullslots::CLUSTER_SIZE_DRAW_ARGS_SLOT + i);
    }
    clusterSizeWords.push_back(cullslots::CLUSTER_SIZE_SURVIVOR_SLOT);
    clusterSizeWords.push_back(cullslots::CLUSTER_SIZE_VISIBLE_RESERVED_SLOT);
    clusterSizeWords.push_back(cullslots::CLUSTER_SIZE_DRAW_COUNT_SLOT);
    clusterSizeWords.push_back(cullslots::CLUSTER_SIZE_RASTER_ARGS_YZ_SLOT);
    clusterSizeWords.push_back(cullslots::CLUSTER_SIZE_RASTER_ARGS_YZ_SLOT + 1);
    std::set<uint> seenSizes;
    for (const uint word : clusterSizeWords)
    {
        EXPECT_TRUE(word < cullslots::CLUSTER_SIZE_SLOT_COUNT);
        if (!seenSizes.insert(word).second)
        {
            TRAVERSAL_FAIL(std::format("localClusterSize word {} is used by two slots", word));
        }
    }
    EXPECT_EQ(cullslots::CLUSTER_SIZE_RASTER_ARGS_YZ_SLOT, cullslots::CLUSTER_SIZE_DRAW_COUNT_SLOT + 1);
}

TEST(traversal_invariant_capacities_and_knob_defaults_fit_their_encodings)
{
    EXPECT_EQ(traversal::RASTER_MAX_GROUPS, 65535u);
    EXPECT_TRUE(2ull * traversal::RASTER_MAX_GROUPS <= MAX_CLUSTERS);
    EXPECT_EQ(traversal::CLUSTER_QUEUE_CAPACITY, MAX_CLUSTERS);
    EXPECT_EQ(traversal::NODE_QUEUE_CAPACITY, MAX_OBJECTS * DAG_BVH_QUEUE_CAPACITY);
    EXPECT_EQ(traversal::DEFERRED_CAPACITY, traversal::NODE_QUEUE_CAPACITY);
    EXPECT_TRUE(traversal::NODE_QUEUE_CAPACITY < traversal::NOT_READY);
    EXPECT_TRUE(traversal::CLUSTER_QUEUE_CAPACITY < traversal::NOT_READY);
    EXPECT_TRUE(traversal::DEFAULT_SEED_DEPTH <= traversal::MAX_SEED_DEPTH);
    EXPECT_TRUE(traversal::DEFAULT_GROUPS >= 1 && traversal::DEFAULT_GROUPS <= traversal::MAX_GROUPS);
    EXPECT_TRUE(traversal::DEFAULT_NODE_BATCH >= 1 && traversal::DEFAULT_NODE_BATCH <= traversal::MAX_BATCH);
    EXPECT_TRUE(traversal::DEFAULT_CLUSTER_BATCH >= 1 && traversal::DEFAULT_CLUSTER_BATCH <= traversal::MAX_BATCH);
    EXPECT_TRUE(traversal::MAX_GROUPS <= 65535u);
    EXPECT_TRUE(traversal::FILL_GROUPS <= 65535u);
}
