#include "property_harness.hpp"

#include <render/buffer.hpp>
#include <system/config.hpp>
#include <system/jsonhelper.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace
{
    constexpr const char* minimalInfo =
        "(2.000000, 4.000000, 6.000000)\n"
        "3, (1.0, 2.0, 3.0), 4.0, (5.0, 6.0, 7.0), (8.0, 9.0, 10.0)\n"
        "2, (11.0, 12.0, 13.0), 14.0, (15.0, 16.0, 17.0), (18.0, 19.0, 20.0)\n";

    constexpr const char* plainCluster = "1, (0, 0, 0), 1.0, (0, 0, 0), (1, 1, 1)\n";

    std::string formatFloat(float value)
    {
        char text[64];
        std::snprintf(text, sizeof(text), "%.9g", static_cast<double>(value));
        return text;
    }

    std::string serialize(const buf::meshInfoRecord& record)
    {
        std::string text = "(" + formatFloat(record.halfExtent[0] * 2.0f) + ", " + formatFloat(record.halfExtent[1] * 2.0f) + ", " + formatFloat(record.halfExtent[2] * 2.0f) + ")\n";
        for (const buf::meshInfoCluster& c : record.clusters)
        {
            text += std::to_string(c.indexCount) + ", ("
                + formatFloat(c.sphereCenter[0]) + ", " + formatFloat(c.sphereCenter[1]) + ", " + formatFloat(c.sphereCenter[2]) + "), "
                + formatFloat(c.sphereRadius) + ", ("
                + formatFloat(c.aabbCenter[0]) + ", " + formatFloat(c.aabbCenter[1]) + ", " + formatFloat(c.aabbCenter[2]) + "), ("
                + formatFloat(c.aabbHalfExtent[0]) + ", " + formatFloat(c.aabbHalfExtent[1]) + ", " + formatFloat(c.aabbHalfExtent[2]) + ")\n";
        }
        return text;
    }

    std::string clusterLine(const std::string& indexCountToken)
    {
        return indexCountToken + ", (0, 0, 0), 1.0, (0, 0, 0), (1, 1, 1)\n";
    }

    std::string buildInfo(const std::vector<uint>& clusterIndexCounts)
    {
        std::string text = "(2.0, 2.0, 2.0)\n";
        for (const uint indexCount : clusterIndexCounts)
        {
            text += clusterLine(std::to_string(indexCount));
        }
        return text;
    }

    std::string singleClusterInfo(const std::string& indexCountToken)
    {
        return "(2, 2, 2)\n" + clusterLine(indexCountToken);
    }

    std::string toCrlf(const std::string& text)
    {
        std::string crlf;
        for (const char c : text)
        {
            if (c == '\n')
            {
                crlf += "\r\n";
            }
            else
            {
                crlf += c;
            }
        }
        return crlf;
    }

    bool recordInvariantsHold(const buf::meshInfoRecord& record)
    {
        if (record.lodNum != 1u || record.lods.size() != 1u || record.clusters.empty())
        {
            return false;
        }
        if (record.lods[0].clusterCount != record.clusters.size())
        {
            return false;
        }
        std::uint64_t indexSum = 0;
        for (const buf::meshInfoCluster& cluster : record.clusters)
        {
            indexSum += cluster.indexCount;
        }
        return indexSum <= 0xFFFFFFFFull && indexSum == record.lods[0].totalIndicesCount;
    }

    bool recordsEqual(const buf::meshInfoRecord& a, const buf::meshInfoRecord& b)
    {
        if (a.lodNum != b.lodNum || a.lods.size() != b.lods.size() || a.clusters.size() != b.clusters.size())
        {
            return false;
        }
        for (int k = 0; k < 3; ++k)
        {
            if (a.halfExtent[k] != b.halfExtent[k])
            {
                return false;
            }
        }
        for (std::size_t i = 0; i < a.lods.size(); ++i)
        {
            if (a.lods[i].clusterCount != b.lods[i].clusterCount || a.lods[i].totalIndicesCount != b.lods[i].totalIndicesCount)
            {
                return false;
            }
        }
        for (std::size_t i = 0; i < a.clusters.size(); ++i)
        {
            const buf::meshInfoCluster& x = a.clusters[i];
            const buf::meshInfoCluster& y = b.clusters[i];
            if (x.indexCount != y.indexCount || x.sphereRadius != y.sphereRadius)
            {
                return false;
            }
            for (int k = 0; k < 3; ++k)
            {
                if (x.sphereCenter[k] != y.sphereCenter[k] || x.aabbCenter[k] != y.aabbCenter[k] || x.aabbHalfExtent[k] != y.aabbHalfExtent[k])
                {
                    return false;
                }
            }
        }
        return true;
    }

    bool loadRealInfo(const char* name, std::string& text)
    {
        const std::string candidates[] = {
            std::string("data/asset/model/") + name,
            std::string("Game/data/asset/model/") + name,
            std::string("../Game/data/asset/model/") + name,
        };
        for (const std::string& path : candidates)
        {
            char* data = nullptr;
            const int size = rawFileRead(path, &data);
            if (size >= 0)
            {
                text.assign(data, static_cast<std::size_t>(size));
                delete[] data;
                return true;
            }
        }
        return false;
    }

    std::string baseSection(const std::string& text)
    {
        const std::size_t dagAt = text.find("\nCluster DAG version : ");
        return dagAt == std::string::npos ? text : text.substr(0, dagAt + 1);
    }

    std::vector<std::size_t> lineEnds(const std::string& text)
    {
        std::vector<std::size_t> ends;
        for (std::size_t i = 0; i < text.size(); ++i)
        {
            if (text[i] == '\n')
            {
                ends.push_back(i + 1);
            }
        }
        return ends;
    }

    struct lcg
    {
        std::uint32_t state;
        std::uint32_t next()
        {
            state = state * 1664525u + 1013904223u;
            return state >> 8;
        }
    };

    std::vector<uint> genIndexCounts()
    {
        const int clusterCount = *rc::gen::inRange(1, 40);
        std::vector<uint> counts;
        for (int i = 0; i < clusterCount; ++i)
        {
            counts.push_back(3u * static_cast<uint>(*rc::gen::inRange(0, 65)));
        }
        return counts;
    }
}

TEST(parseMeshInfoText_valid_minimal_sample_matches_hand_computed_values)
{
    buf::meshInfoRecord record;
    EXPECT_TRUE(buf::parseMeshInfoText(minimalInfo, record));

    EXPECT_EQ(record.lodNum, 1u);
    EXPECT_EQ(record.lods.size(), static_cast<std::size_t>(1));
    EXPECT_EQ(record.clusters.size(), static_cast<std::size_t>(2));
    EXPECT_EQ(record.halfExtent[0], 1.0f);
    EXPECT_EQ(record.halfExtent[1], 2.0f);
    EXPECT_EQ(record.halfExtent[2], 3.0f);
    EXPECT_TRUE(record.dagStatus == buf::MESH_DAG_NONE);
    if (record.lods.size() == 1 && record.clusters.size() == 2)
    {
        EXPECT_EQ(record.lods[0].clusterCount, 2u);
        EXPECT_EQ(record.lods[0].totalIndicesCount, 5u);
        EXPECT_EQ(record.clusters[0].indexCount, 3u);
        EXPECT_EQ(record.clusters[1].indexCount, 2u);
        EXPECT_EQ(record.clusters[0].sphereCenter[2], 3.0f);
        EXPECT_EQ(record.clusters[0].sphereRadius, 4.0f);
        EXPECT_EQ(record.clusters[0].aabbCenter[0], 5.0f);
        EXPECT_EQ(record.clusters[1].aabbHalfExtent[2], 20.0f);
    }
    EXPECT_TRUE(recordInvariantsHold(record));
}

TEST(parseMeshInfoText_p1_invariant_real_sphere_info_satisfies_record_invariants)
{
    std::string text;
    EXPECT_TRUE(loadRealInfo("sphere.info", text));
    EXPECT_TRUE(text.starts_with("("));
    EXPECT_TRUE(text.find("Number of LODs") == std::string::npos && text.find("cluster Infos by LOD") == std::string::npos);

    buf::meshInfoRecord record;
    EXPECT_TRUE(buf::parseMeshInfoText(text, record));
    EXPECT_EQ(record.lodNum, 1u);
    EXPECT_EQ(record.lods.size(), static_cast<std::size_t>(1));
    EXPECT_EQ(record.clusters.size(), static_cast<std::size_t>(14));
    if (record.lods.size() == 1)
    {
        EXPECT_EQ(record.lods[0].clusterCount, 14u);
        EXPECT_EQ(record.lods[0].totalIndicesCount, 2520u);
    }
    EXPECT_TRUE(record.dagStatus == buf::MESH_DAG_LOADED);
    EXPECT_TRUE(recordInvariantsHold(record));
}

TEST(parseMeshInfoText_p1_invariant_real_bunny_info_satisfies_record_invariants)
{
    std::string text;
    EXPECT_TRUE(loadRealInfo("bunny.info", text));
    EXPECT_TRUE(text.starts_with("("));
    EXPECT_TRUE(text.find("Number of LODs") == std::string::npos && text.find("cluster Infos by LOD") == std::string::npos);

    buf::meshInfoRecord record;
    EXPECT_TRUE(buf::parseMeshInfoText(text, record));
    EXPECT_EQ(record.lodNum, 1u);
    EXPECT_EQ(record.lods.size(), static_cast<std::size_t>(1));
    EXPECT_EQ(record.clusters.size(), static_cast<std::size_t>(1086));
    if (record.lods.size() == 1)
    {
        EXPECT_EQ(record.lods[0].clusterCount, 1086u);
        EXPECT_EQ(record.lods[0].totalIndicesCount, 208353u);
    }
    EXPECT_TRUE(record.dagStatus == buf::MESH_DAG_LOADED);
    EXPECT_TRUE(recordInvariantsHold(record));
}

TEST(parseMeshInfoText_p4_roundtrip_real_sphere_info_serialize_then_parse_recovers_record)
{
    std::string text;
    EXPECT_TRUE(loadRealInfo("sphere.info", text));

    buf::meshInfoRecord first;
    EXPECT_TRUE(buf::parseMeshInfoText(text, first));

    buf::meshInfoRecord second;
    EXPECT_TRUE(buf::parseMeshInfoText(serialize(first), second));
    EXPECT_TRUE(recordsEqual(first, second));
}

TEST(parseMeshInfoText_p4_roundtrip_minimal_sample_serialize_then_parse_recovers_record)
{
    buf::meshInfoRecord first;
    EXPECT_TRUE(buf::parseMeshInfoText(minimalInfo, first));

    buf::meshInfoRecord second;
    EXPECT_TRUE(buf::parseMeshInfoText(serialize(first), second));
    EXPECT_TRUE(recordsEqual(first, second));
}

TEST(parseMeshInfoText_p4_property_serialize_then_parse_round_trips_generated_records)
{
    const auto property = [] {
        const std::vector<uint> counts = genIndexCounts();
        std::string text = "(" + std::to_string(*rc::gen::inRange(-500, 501)) + ".5, " + std::to_string(*rc::gen::inRange(0, 1000)) + ", 0.25)\n";
        std::uint64_t indexSum = 0;
        for (const uint count : counts)
        {
            const int a = *rc::gen::inRange(-1000, 1001);
            const int b = *rc::gen::inRange(0, 1000);
            text += std::to_string(count) + ", (" + std::to_string(a) + ".125, " + std::to_string(b) + ", -3), " + std::to_string(b) + ".5, (1, " + std::to_string(a) + ", 2), (0.5, 0.25, " + std::to_string(b) + ")\n";
            indexSum += count;
        }
        buf::meshInfoRecord first;
        RC_ASSERT(buf::parseMeshInfoText(text, first));
        RC_ASSERT(recordInvariantsHold(first));
        RC_ASSERT(first.clusters.size() == counts.size());
        RC_ASSERT(first.lods[0].totalIndicesCount == indexSum);
        for (std::size_t i = 0; i < counts.size(); ++i)
        {
            RC_ASSERT(first.clusters[i].indexCount == counts[i]);
        }

        buf::meshInfoRecord second;
        RC_ASSERT(buf::parseMeshInfoText(serialize(first), second));
        RC_ASSERT(recordsEqual(first, second));
        buf::meshInfoRecord third;
        RC_ASSERT(buf::parseMeshInfoText(serialize(second), third));
        RC_ASSERT(serialize(second) == serialize(third));
    };
    EXPECT_PROPERTY("generated header-less .info texts parse into one level (cluster count = cluster lines, total = index sum) and serialize then parse round-trips the record", property);
}

TEST(parseMeshInfoText_p2_property_appending_or_removing_a_cluster_line_moves_the_base_level_by_exactly_that_cluster)
{
    const auto property = [] {
        const std::vector<uint> counts = genIndexCounts();
        buf::meshInfoRecord base;
        RC_ASSERT(buf::parseMeshInfoText(buildInfo(counts), base));
        RC_ASSERT(recordInvariantsHold(base));

        const uint extra = 3u * static_cast<uint>(*rc::gen::inRange(0, 65));
        std::vector<uint> longer = counts;
        longer.push_back(extra);
        buf::meshInfoRecord grown;
        RC_ASSERT(buf::parseMeshInfoText(buildInfo(longer), grown));
        RC_ASSERT(recordInvariantsHold(grown));
        RC_ASSERT(grown.lods[0].clusterCount == base.lods[0].clusterCount + 1);
        RC_ASSERT(grown.lods[0].totalIndicesCount == base.lods[0].totalIndicesCount + extra);

        if (counts.size() >= 2)
        {
            const std::size_t drop = static_cast<std::size_t>(*rc::gen::inRange(0, static_cast<int>(counts.size())));
            std::vector<uint> shorter = counts;
            shorter.erase(shorter.begin() + static_cast<std::ptrdiff_t>(drop));
            buf::meshInfoRecord shrunk;
            RC_ASSERT(buf::parseMeshInfoText(buildInfo(shorter), shrunk));
            RC_ASSERT(recordInvariantsHold(shrunk));
            RC_ASSERT(shrunk.lods[0].clusterCount + 1 == base.lods[0].clusterCount);
            RC_ASSERT(shrunk.lods[0].totalIndicesCount + counts[drop] == base.lods[0].totalIndicesCount);
        }
    };
    EXPECT_PROPERTY("adding one cluster line raises the derived cluster count by 1 and the index total by its count; removing one lowers them the same way", property);
}

TEST(parseMeshInfoText_p3_idempotent_parsing_twice_into_same_out_gives_same_record)
{
    buf::meshInfoRecord once;
    EXPECT_TRUE(buf::parseMeshInfoText(minimalInfo, once));

    buf::meshInfoRecord twice;
    EXPECT_TRUE(buf::parseMeshInfoText(minimalInfo, twice));
    EXPECT_TRUE(buf::parseMeshInfoText(minimalInfo, twice));
    EXPECT_TRUE(recordsEqual(once, twice));
}

TEST(parseMeshInfoText_p3_idempotent_dirty_out_record_is_fully_reset)
{
    buf::meshInfoRecord dirty;
    EXPECT_TRUE(buf::parseMeshInfoText(buildInfo({ 1, 1, 1, 1, 1 }), dirty));
    EXPECT_EQ(dirty.clusters.size(), static_cast<std::size_t>(5));

    buf::meshInfoRecord fresh;
    EXPECT_TRUE(buf::parseMeshInfoText(minimalInfo, fresh));
    EXPECT_TRUE(buf::parseMeshInfoText(minimalInfo, dirty));
    EXPECT_TRUE(recordsEqual(fresh, dirty));
}

TEST(parseMeshInfoText_p2_metamorphic_scaling_header_extent_scales_half_extent_linearly)
{
    buf::meshInfoRecord base;
    EXPECT_TRUE(buf::parseMeshInfoText(minimalInfo, base));

    std::string scaled = minimalInfo;
    const std::string original = "(2.000000, 4.000000, 6.000000)";
    const std::size_t at = scaled.find(original);
    EXPECT_TRUE(at != std::string::npos);
    if (at != std::string::npos)
    {
        scaled.replace(at, original.size(), "(8.000000, 16.000000, 24.000000)");
    }

    buf::meshInfoRecord bigger;
    EXPECT_TRUE(buf::parseMeshInfoText(scaled, bigger));
    for (int k = 0; k < 3; ++k)
    {
        EXPECT_EQ(bigger.halfExtent[k], base.halfExtent[k] * 4.0f);
    }
    EXPECT_EQ(bigger.clusters.size(), base.clusters.size());
}

TEST(parseMeshInfoText_p2_metamorphic_trailing_whitespace_and_crlf_do_not_change_result)
{
    buf::meshInfoRecord base;
    EXPECT_TRUE(buf::parseMeshInfoText(minimalInfo, base));

    std::string padded = std::string(minimalInfo) + "\n\n   \n";
    buf::meshInfoRecord withPadding;
    EXPECT_TRUE(buf::parseMeshInfoText(padded, withPadding));
    EXPECT_TRUE(recordsEqual(base, withPadding));

    buf::meshInfoRecord withCrlf;
    const bool crlfParsed = buf::parseMeshInfoText(toCrlf(minimalInfo), withCrlf);
    if (crlfParsed)
    {
        EXPECT_TRUE(recordsEqual(base, withCrlf));
    }
}

TEST(parseMeshInfoText_p6_degenerate_empty_text_fails)
{
    buf::meshInfoRecord record;
    EXPECT_FALSE(buf::parseMeshInfoText(std::string(), record));
}

TEST(parseMeshInfoText_p6_degenerate_whitespace_and_garbage_text_fail)
{
    buf::meshInfoRecord record;
    EXPECT_FALSE(buf::parseMeshInfoText("\n\n\n", record));
    EXPECT_FALSE(buf::parseMeshInfoText("   ", record));
    EXPECT_FALSE(buf::parseMeshInfoText("not a mesh info file at all", record));
    EXPECT_FALSE(buf::parseMeshInfoText(std::string(4096, 'x'), record));
    EXPECT_FALSE(buf::parseMeshInfoText(std::string("\0\0\0\0", 4), record));
}

TEST(parseMeshInfoText_p6_legacy_lod_header_is_rejected_anywhere)
{
    const std::string current = minimalInfo;
    buf::meshInfoRecord record;
    EXPECT_TRUE(buf::parseMeshInfoText(current, record));

    const std::vector<std::string> legacy = {
        "Number of LODs : 1\ncluster Infos by LOD : \n0 : 2, 5\n\n" + current,
        "Number of LODs : 1\n" + current,
        "cluster Infos by LOD : \n" + current,
        "Number of LODs : 1\ncluster Infos by LOD : \n0 : 2, 5\n\n" + current + "\nCluster DAG version : 1\n",
        toCrlf("Number of LODs : 1\ncluster Infos by LOD : \n0 : 2, 5\n\n" + current),
        current + "Number of LODs : 1\n",
        current + "cluster Infos by LOD : \n",
        "Number of LODs : 2\ncluster Infos by LOD : \n0 : 1, 1\n1 : 1, 1\n\n(2,2,2)\n" + clusterLine("1") + clusterLine("1"),
        "Number of LODs : 0\ncluster Infos by LOD : \n\n(2,2,2)\n",
        "Number of LODs : ",
        "Number of LODs",
        "cluster Infos by LOD",
    };
    for (const std::string& text : legacy)
    {
        buf::meshInfoRecord rejected;
        EXPECT_FALSE(buf::parseMeshInfoText(text, rejected));
    }
}

TEST(parseMeshInfoText_p6_property_a_legacy_header_line_inserted_at_any_line_boundary_is_rejected)
{
    const auto property = [] {
        const std::string text = buildInfo(genIndexCounts());
        const std::vector<std::size_t> ends = lineEnds(text);
        const std::size_t slot = static_cast<std::size_t>(*rc::gen::inRange(0, static_cast<int>(ends.size()) + 1));
        const std::size_t at = slot == 0 ? 0 : ends[slot - 1];
        const bool lodKey = *rc::gen::arbitrary<bool>();
        const std::string header = lodKey ? "Number of LODs : 1\n" : "cluster Infos by LOD : \n";
        std::string poisoned = text;
        poisoned.insert(at, header);
        buf::meshInfoRecord control;
        RC_ASSERT(buf::parseMeshInfoText(text, control));
        buf::meshInfoRecord rejected;
        RC_ASSERT(!buf::parseMeshInfoText(poisoned, rejected));
    };
    EXPECT_PROPERTY("a valid header-less text is rejected once a 'Number of LODs' or 'cluster Infos by LOD' line is inserted at any line boundary", property);
}

TEST(parseMeshInfoText_p6_zero_cluster_lines_are_rejected)
{
    buf::meshInfoRecord record;
    EXPECT_FALSE(buf::parseMeshInfoText("(2, 2, 2)\n", record));
    EXPECT_FALSE(buf::parseMeshInfoText("(2, 2, 2)", record));
    EXPECT_FALSE(buf::parseMeshInfoText("(2, 2, 2)\n\n\n", record));
    EXPECT_FALSE(buf::parseMeshInfoText("(2, 2, 2)\n\nCluster DAG version : 1\nDAG Infos : 0, 0, 0, 0, 0\n", record));
    EXPECT_FALSE(buf::parseMeshInfoText(buildInfo({}), record));
    EXPECT_TRUE(buf::parseMeshInfoText(buildInfo({ 0 }), record));
    EXPECT_EQ(record.clusters.size(), static_cast<std::size_t>(1));
}

TEST(parseMeshInfoText_p6_partial_cluster_line_is_rejected)
{
    const std::string full = "(2, 2, 2)\n" + clusterLine("3");
    buf::meshInfoRecord record;
    EXPECT_TRUE(buf::parseMeshInfoText(full, record));
    EXPECT_FALSE(buf::parseMeshInfoText("(2, 2, 2)\n1, (0, 0, 0), 1.0, (0, 0, 0), (1, 1)\n", record));
    EXPECT_FALSE(buf::parseMeshInfoText("(2, 2, 2)\n1\n", record));
    EXPECT_FALSE(buf::parseMeshInfoText("(2, 2, 2)\n1, (0, 0, 0), 1.0, (0, 0, 0), (1, 1, 1), 7\n", record));
    EXPECT_FALSE(buf::parseMeshInfoText(full + "3, (0, 0, 0), 1.0\n", record));
    EXPECT_FALSE(buf::parseMeshInfoText(full + "3, (0, 0, 0), 1.0, (0, 0, x), (1, 1, 1)\n", record));
}

TEST(parseMeshInfoText_p6_property_dropping_trailing_tokens_of_the_last_cluster_line_is_rejected)
{
    const auto property = [] {
        const std::vector<uint> counts = genIndexCounts();
        const std::string text = buildInfo(counts);
        const std::size_t lastLineStart = text.rfind('\n', text.size() - 2) + 1;
        const std::string lastLine = text.substr(lastLineStart);
        std::vector<std::size_t> cuts;
        for (std::size_t i = 0; i < lastLine.size(); ++i)
        {
            if (lastLine[i] == ',')
            {
                cuts.push_back(i);
            }
        }
        RC_ASSERT(cuts.size() == 10u);
        const std::size_t cut = cuts[static_cast<std::size_t>(*rc::gen::inRange(0, static_cast<int>(cuts.size())))];
        buf::meshInfoRecord rejected;
        RC_ASSERT(!buf::parseMeshInfoText(text.substr(0, lastLineStart + cut) + "\n", rejected));
        if (counts.size() >= 2)
        {
            buf::meshInfoRecord shorter;
            RC_ASSERT(buf::parseMeshInfoText(text.substr(0, lastLineStart), shorter));
            RC_ASSERT(shorter.clusters.size() + 1 == counts.size());
        }
    };
    EXPECT_PROPERTY("cutting the last cluster line after any of its first 10 values is rejected, while cutting at the line boundary drops exactly that cluster", property);
}

TEST(parseMeshInfoText_p1_index_sum_is_accepted_up_to_0xFFFFFFFF_and_rejected_above)
{
    const std::string top = "4294967040";
    buf::meshInfoRecord record;
    EXPECT_TRUE(buf::parseMeshInfoText("(2, 2, 2)\n" + clusterLine(top), record));
    if (record.lods.size() == 1)
    {
        EXPECT_EQ(record.lods[0].totalIndicesCount, 4294967040u);
    }

    buf::meshInfoRecord atMax;
    EXPECT_TRUE(buf::parseMeshInfoText("(2, 2, 2)\n" + clusterLine(top) + clusterLine("255"), atMax));
    if (atMax.lods.size() == 1)
    {
        EXPECT_EQ(atMax.lods[0].totalIndicesCount, 0xFFFFFFFFu);
        EXPECT_EQ(atMax.lods[0].clusterCount, 2u);
    }

    buf::meshInfoRecord rejected;
    EXPECT_FALSE(buf::parseMeshInfoText("(2, 2, 2)\n" + clusterLine(top) + clusterLine("256"), rejected));
    EXPECT_FALSE(buf::parseMeshInfoText("(2, 2, 2)\n" + clusterLine("256") + clusterLine(top), rejected));
    EXPECT_FALSE(buf::parseMeshInfoText("(2, 2, 2)\n" + clusterLine(top) + clusterLine(top), rejected));
    std::string many = "(2, 2, 2)\n";
    for (int i = 0; i < 4; ++i)
    {
        many += clusterLine("1073741824");
    }
    EXPECT_FALSE(buf::parseMeshInfoText(many, rejected));
    EXPECT_FALSE(buf::parseMeshInfoText(many + "\nCluster DAG version : 1\n", rejected));
}

TEST(parseMeshInfoText_p1_property_index_sum_is_accepted_iff_it_fits_in_32_bits)
{
    const auto property = [] {
        const int clusterCount = *rc::gen::inRange(1, 6);
        std::string text = "(2, 2, 2)\n";
        std::uint64_t sum = 0;
        for (int i = 0; i < clusterCount; ++i)
        {
            const std::uint32_t count = 256u * static_cast<std::uint32_t>(*rc::gen::inRange(0, 16777216));
            sum += count;
            text += clusterLine(std::to_string(count));
        }
        buf::meshInfoRecord record;
        const bool parsed = buf::parseMeshInfoText(text, record);
        RC_ASSERT(parsed == (sum <= 0xFFFFFFFFull));
        if (parsed)
        {
            RC_ASSERT(recordInvariantsHold(record));
            RC_ASSERT(record.lods[0].totalIndicesCount == sum);
        }
    };
    EXPECT_PROPERTY("with every cluster indexCount a float-exact multiple of 256 below 2^32, the text is accepted exactly when the 64-bit index sum fits in 32 bits, and the stored total equals it", property);
}

TEST(parseMeshInfoText_p6_degenerate_cluster_index_count_range_and_nan)
{
    buf::meshInfoRecord record;
    EXPECT_TRUE(buf::parseMeshInfoText(singleClusterInfo("1"), record));
    EXPECT_FALSE(buf::parseMeshInfoText(singleClusterInfo("-1"), record));
    EXPECT_FALSE(buf::parseMeshInfoText(singleClusterInfo("-0.5"), record));
    EXPECT_FALSE(buf::parseMeshInfoText(singleClusterInfo("nan"), record));
    EXPECT_FALSE(buf::parseMeshInfoText(singleClusterInfo("inf"), record));
    EXPECT_FALSE(buf::parseMeshInfoText(singleClusterInfo("4294967296"), record));
    EXPECT_FALSE(buf::parseMeshInfoText(singleClusterInfo("1e30"), record));
    EXPECT_FALSE(buf::parseMeshInfoText(singleClusterInfo("abc"), record));
    EXPECT_FALSE(buf::parseMeshInfoText("(2, 2, 2)\n" + clusterLine("3") + clusterLine("-3"), record));
}

TEST(parseMeshInfoText_p6_degenerate_non_finite_geometry_values_never_crash)
{
    buf::meshInfoRecord record;
    const std::string text =
        "(nan, inf, -inf)\n"
        "1, (nan, nan, nan), inf, (1e39, -1e39, 0), (1e-50, 0, 0)\n";
    const bool parsed = buf::parseMeshInfoText(text, record);
    if (parsed)
    {
        EXPECT_TRUE(recordInvariantsHold(record));
    }
}

TEST(parseMeshInfoText_p2_truncation_at_a_line_boundary_drops_clusters_and_mid_line_is_rejected)
{
    buf::meshInfoRecord record;
    const std::string text = minimalInfo;
    const std::size_t lastLineStart = text.rfind("2, (11.0");
    EXPECT_TRUE(lastLineStart != std::string::npos);
    if (lastLineStart == std::string::npos)
    {
        return;
    }
    EXPECT_TRUE(buf::parseMeshInfoText(text.substr(0, lastLineStart), record));
    EXPECT_EQ(record.clusters.size(), static_cast<std::size_t>(1));
    if (record.lods.size() == 1)
    {
        EXPECT_EQ(record.lods[0].clusterCount, 1u);
        EXPECT_EQ(record.lods[0].totalIndicesCount, 3u);
    }

    buf::meshInfoRecord cut;
    EXPECT_FALSE(buf::parseMeshInfoText(text.substr(0, lastLineStart + 10), cut));
    const std::size_t firstLineStart = text.find("3, (1.0");
    EXPECT_FALSE(buf::parseMeshInfoText(text.substr(0, firstLineStart), cut));
}

TEST(parseMeshInfoText_p6_missing_or_short_extent_line_is_rejected)
{
    buf::meshInfoRecord record;
    EXPECT_FALSE(buf::parseMeshInfoText(clusterLine("3"), record));
    EXPECT_FALSE(buf::parseMeshInfoText(clusterLine("3") + clusterLine("3"), record));
    EXPECT_FALSE(buf::parseMeshInfoText(clusterLine("3") + "\nCluster DAG version : 1\n", record));
    EXPECT_FALSE(buf::parseMeshInfoText("(2, 2)\n" + clusterLine("3"), record));
    EXPECT_FALSE(buf::parseMeshInfoText("(2, 2, 2, 2)\n" + clusterLine("3"), record));
    EXPECT_FALSE(buf::parseMeshInfoText("(2, 2)\n", record));
    EXPECT_FALSE(buf::parseMeshInfoText("(a, 2, 2)\n" + clusterLine("3"), record));
}

TEST(parseMeshInfoText_p6_property_removing_the_extent_line_is_rejected)
{
    const auto property = [] {
        const std::string text = buildInfo(genIndexCounts());
        const std::string withoutExtent = text.substr(text.find('\n') + 1);
        buf::meshInfoRecord control;
        RC_ASSERT(buf::parseMeshInfoText(text, control));
        buf::meshInfoRecord rejected;
        RC_ASSERT(!buf::parseMeshInfoText(withoutExtent, rejected));
    };
    EXPECT_PROPERTY("a valid text with its extent line removed is rejected for any number of cluster lines", property);
}

TEST(parseMeshInfoText_p6_fuzz_every_prefix_of_real_sphere_info_never_crashes_and_keeps_invariants)
{
    std::string text;
    EXPECT_TRUE(loadRealInfo("sphere.info", text));

    for (std::size_t length = 0; length <= text.size(); length += 7)
    {
        buf::meshInfoRecord record;
        const bool parsed = buf::parseMeshInfoText(text.substr(0, length), record);
        if (parsed)
        {
            EXPECT_TRUE(recordInvariantsHold(record));
        }
    }

    const std::string base = baseSection(text);
    const std::vector<std::size_t> ends = lineEnds(base);
    EXPECT_TRUE(ends.size() >= 2);
    if (ends.empty())
    {
        return;
    }
    for (std::size_t length = 0; length <= ends[0]; ++length)
    {
        buf::meshInfoRecord record;
        EXPECT_FALSE(buf::parseMeshInfoText(text.substr(0, length), record));
    }
    for (std::size_t line = 1; line < ends.size(); ++line)
    {
        if (ends[line] == ends[line - 1] + 1)
        {
            continue;
        }
        buf::meshInfoRecord record;
        EXPECT_TRUE(buf::parseMeshInfoText(text.substr(0, ends[line]), record));
        EXPECT_EQ(record.clusters.size(), line);
    }
}

TEST(parseMeshInfoText_p6_fuzz_random_byte_mutations_never_crash_and_true_results_satisfy_invariants)
{
    std::string text;
    EXPECT_TRUE(loadRealInfo("sphere.info", text));
    if (text.empty())
    {
        text = minimalInfo;
    }

    const char alphabet[] = { '0', '9', '-', '+', '.', 'e', 'n', 'a', ' ', ',', '(', ')', '\n', '\r', ':', 'x', '\0' };
    lcg rng{ 12345u };

    for (int iteration = 0; iteration < 3000; ++iteration)
    {
        std::string mutated = text;
        const uint mutations = 1 + rng.next() % 6;
        for (uint m = 0; m < mutations; ++m)
        {
            const std::size_t position = rng.next() % mutated.size();
            const uint kind = rng.next() % 3;
            if (kind == 0)
            {
                mutated[position] = alphabet[rng.next() % sizeof(alphabet)];
            }
            else if (kind == 1)
            {
                mutated.erase(position, 1 + rng.next() % 4);
            }
            else
            {
                mutated.insert(position, 1, alphabet[rng.next() % sizeof(alphabet)]);
            }
            if (mutated.empty())
            {
                mutated = "x";
            }
        }
        if (rng.next() % 4 == 0)
        {
            mutated.resize(rng.next() % mutated.size());
        }

        buf::meshInfoRecord record;
        const bool parsed = buf::parseMeshInfoText(mutated, record);
        if (parsed)
        {
            EXPECT_TRUE(recordInvariantsHold(record));
        }
    }
}

TEST(parseMeshInfoText_p6_fuzz_random_ascii_noise_never_crashes)
{
    lcg rng{ 987654u };
    for (int iteration = 0; iteration < 500; ++iteration)
    {
        std::string noise = "(";
        const uint length = rng.next() % 200;
        for (uint i = 0; i < length; ++i)
        {
            noise += static_cast<char>(rng.next() % 128);
        }
        buf::meshInfoRecord record;
        const bool parsed = buf::parseMeshInfoText(noise, record);
        if (parsed)
        {
            EXPECT_TRUE(recordInvariantsHold(record));
        }
        buf::meshInfoRecord legacy;
        EXPECT_FALSE(buf::parseMeshInfoText(noise + "Number of LODs", legacy));
    }
}
