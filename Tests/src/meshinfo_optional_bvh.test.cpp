#include "property_harness.hpp"

#include <render/buffer.hpp>

#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace
{
    constexpr std::string_view BVH_LABEL_LINE = "\nCluster BVH version : ";
    constexpr std::string_view SEPARATORS = " \t,()\r\n";

    const char* const COMMITTED_INFO_FILES[] = {
        "data/asset/model/sphere.info",
        "data/asset/model/bunny.info",
    };

    void optionalBvhFail(const char* file, int line, const std::string& message)
    {
        ::test::recordFailure(file, line, message);
    }

#define OPTIONAL_BVH_FAIL(message) optionalBvhFail(__FILE__, __LINE__, (message))

    bool readWholeFile(const std::filesystem::path& path, std::string& out)
    {
        std::ifstream stream(path, std::ios::binary);
        if (!stream)
        {
            return false;
        }
        out.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
        return !out.empty();
    }

    template <typename T>
    bool sameElementBytes(const std::vector<T>& a, const std::vector<T>& b)
    {
        static_assert(std::is_trivially_copyable_v<T>);
        return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(T)) == 0);
    }

    std::string dagCoreMismatch(const buf::meshDag& a, const buf::meshDag& b)
    {
        if (a.levelCount != b.levelCount)
        {
            return std::format("levelCount {} vs {}", a.levelCount, b.levelCount);
        }
        if (!sameElementBytes(a.groups, b.groups))
        {
            return std::format("groups differ ({} vs {})", a.groups.size(), b.groups.size());
        }
        if (!sameElementBytes(a.leaves, b.leaves))
        {
            return std::format("leaves differ ({} vs {})", a.leaves.size(), b.leaves.size());
        }
        if (!sameElementBytes(a.clusters, b.clusters))
        {
            return std::format("clusters differ ({} vs {})", a.clusters.size(), b.clusters.size());
        }
        if (!sameElementBytes(a.indices, b.indices))
        {
            return std::format("indices differ ({} vs {})", a.indices.size(), b.indices.size());
        }
        return {};
    }

    std::string baseMeshMismatch(const buf::meshInfoRecord& a, const buf::meshInfoRecord& b)
    {
        if (a.lodNum != b.lodNum)
        {
            return std::format("lodNum {} vs {}", a.lodNum, b.lodNum);
        }
        if (std::memcmp(a.halfExtent, b.halfExtent, sizeof(a.halfExtent)) != 0)
        {
            return "halfExtent differs";
        }
        if (!sameElementBytes(a.lods, b.lods))
        {
            return "lods differ";
        }
        if (!sameElementBytes(a.clusters, b.clusters))
        {
            return "clusters differ";
        }
        return {};
    }

    struct committedInfo
    {
        std::string name;
        std::string text;
        size_t bvhLabelLine = std::string::npos;
        buf::meshInfoRecord full;
    };

    std::vector<committedInfo> loadCommittedInfos()
    {
        std::vector<committedInfo> out;
        for (const char* const path : COMMITTED_INFO_FILES)
        {
            committedInfo info;
            info.name = path;
            if (!readWholeFile(path, info.text))
            {
                OPTIONAL_BVH_FAIL(std::format("cannot read {} (run Tests.exe from Game)", path));
                continue;
            }
            info.bvhLabelLine = info.text.find(BVH_LABEL_LINE);
            if (info.bvhLabelLine == std::string::npos)
            {
                OPTIONAL_BVH_FAIL(std::format("{} has no Cluster BVH section", path));
                continue;
            }
            if (!buf::parseMeshInfoText(info.text, info.full) || info.full.dagStatus != buf::MESH_DAG_LOADED || info.full.dag.groups.empty() || info.full.dag.bvhNodes.empty())
            {
                OPTIONAL_BVH_FAIL(std::format("{}: the committed file does not load as MESH_DAG_LOADED with a DAG and a BVH", path));
                continue;
            }
            out.push_back(std::move(info));
        }
        return out;
    }

    std::string withoutBvh(const committedInfo& info)
    {
        return info.text.substr(0, info.bvhLabelLine);
    }

    std::string withBvhLabelReplaced(const committedInfo& info, const std::string_view replacementLabel)
    {
        std::string text = info.text;
        text.replace(info.bvhLabelLine + 1, BVH_LABEL_LINE.size() - 1, replacementLabel);
        return text;
    }

    std::string checkOutcome(const committedInfo& info, const std::string& text, const buf::MESH_DAG_STATUS expected)
    {
        buf::meshInfoRecord record;
        if (!buf::parseMeshInfoText(text, record))
        {
            return "parseMeshInfoText rejected the whole mesh";
        }
        if (record.dagStatus != expected)
        {
            return std::format("dagStatus {} instead of {}", static_cast<int>(record.dagStatus), static_cast<int>(expected));
        }
        if (!record.dag.bvhNodes.empty())
        {
            return std::format("{} BVH nodes survived", record.dag.bvhNodes.size());
        }
        const std::string core = dagCoreMismatch(record.dag, info.full.dag);
        if (!core.empty())
        {
            return "DAG core differs from the file with its BVH: " + core;
        }
        const std::string base = baseMeshMismatch(record, info.full);
        if (!base.empty())
        {
            return "base mesh differs: " + base;
        }
        return {};
    }

    bool onlySeparators(const std::string& suffix)
    {
        return suffix.find_first_not_of(SEPARATORS) == std::string::npos;
    }
}

TEST(optionalBvh_roundtrip_absent_bvh_is_quiet_loaded_with_the_same_dag)
{
    const std::vector<committedInfo> infos = loadCommittedInfos();
    EXPECT_EQ(infos.size(), static_cast<size_t>(2));
    const char* const quietTails[] = { "", "\r", "\r\n", "\r\n\r\n", "\n", " ", "\t\t", " , ( ) \r\n" };
    for (const committedInfo& info : infos)
    {
        for (const char* const tail : quietTails)
        {
            const std::string text = withoutBvh(info) + tail;
            const std::string problem = checkOutcome(info, text, buf::MESH_DAG_LOADED);
            if (!problem.empty())
            {
                OPTIONAL_BVH_FAIL(std::format("{} without its BVH, tail of {} separator bytes: {}", info.name, std::strlen(tail), problem));
            }
        }
    }
}

TEST(optionalBvh_fuzz_junk_or_wrong_label_after_the_dag_drops_only_the_bvh)
{
    const std::vector<committedInfo> infos = loadCommittedInfos();
    EXPECT_EQ(infos.size(), static_cast<size_t>(2));
    for (const committedInfo& info : infos)
    {
        struct mutant
        {
            const char* name;
            std::string text;
        };
        const std::string stripped = withoutBvh(info);
        const mutant mutants[] = {
            { "label replaced by junk", withBvhLabelReplaced(info, "Cluster BVX version : ") },
            { "label lower-cased", withBvhLabelReplaced(info, "cluster bvh version : ") },
            { "label without colon", withBvhLabelReplaced(info, "Cluster BVH version   ") },
            { "label replaced by a number", withBvhLabelReplaced(info, "12345 ") },
            { "single junk word after the DAG", stripped + "\r\ngarbage" },
            { "single digit after the DAG", stripped + "\r\n0" },
            { "label alone, nothing after it", stripped + "\r\nCluster BVH version : " },
            { "label and version only", stripped + "\r\nCluster BVH version : 1\r\n" },
            { "label with an absurd version", stripped + "\r\nCluster BVH version : 4294967295\r\n" },
        };
        for (const mutant& m : mutants)
        {
            const std::string problem = checkOutcome(info, m.text, buf::MESH_DAG_BVH_DROPPED);
            if (!problem.empty())
            {
                OPTIONAL_BVH_FAIL(std::format("{} / {}: {}", info.name, m.name, problem));
            }
        }
    }
}

TEST(optionalBvh_idempotence_parsing_into_a_used_record_gives_the_same_status)
{
    const std::vector<committedInfo> infos = loadCommittedInfos();
    for (const committedInfo& info : infos)
    {
        const std::string texts[] = { withoutBvh(info), withBvhLabelReplaced(info, "Cluster BVX version : "), info.text };
        const buf::MESH_DAG_STATUS expected[] = { buf::MESH_DAG_LOADED, buf::MESH_DAG_BVH_DROPPED, buf::MESH_DAG_LOADED };
        buf::meshInfoRecord reused;
        for (int round = 0; round < 2; ++round)
        {
            for (size_t i = 0; i < std::size(texts); ++i)
            {
                if (!buf::parseMeshInfoText(texts[i], reused))
                {
                    OPTIONAL_BVH_FAIL(std::format("{} variant {} round {}: rejected", info.name, i, round));
                    continue;
                }
                if (reused.dagStatus != expected[i])
                {
                    OPTIONAL_BVH_FAIL(std::format("{} variant {} round {}: dagStatus {} instead of {}", info.name, i, round, static_cast<int>(reused.dagStatus), static_cast<int>(expected[i])));
                }
                const bool expectBvh = i == 2;
                if (expectBvh != !reused.dag.bvhNodes.empty())
                {
                    OPTIONAL_BVH_FAIL(std::format("{} variant {} round {}: {} BVH nodes left in the reused record", info.name, i, round, reused.dag.bvhNodes.size()));
                }
                if (expectBvh && !sameElementBytes(reused.dag.bvhNodes, info.full.dag.bvhNodes))
                {
                    OPTIONAL_BVH_FAIL(std::format("{} variant {} round {}: BVH nodes differ from a fresh parse", info.name, i, round));
                }
                const std::string core = dagCoreMismatch(reused.dag, info.full.dag);
                if (!core.empty())
                {
                    OPTIONAL_BVH_FAIL(std::format("{} variant {} round {}: {}", info.name, i, round, core));
                }
            }
        }
    }
}

TEST(optionalBvh_fuzz_property_random_tail_after_the_dag_is_quiet_iff_only_separators)
{
    const std::vector<committedInfo> infos = loadCommittedInfos();
    if (infos.empty())
    {
        return;
    }
    const auto property = [&infos] {
        const size_t which = *rc::gen::inRange<size_t>(0, infos.size());
        const committedInfo& info = infos[which];
        const std::string alphabet = std::string(SEPARATORS) + "0123456789.-+eE:abcxyzCBVH";
        const std::vector<size_t> picks = *rc::gen::container<std::vector<size_t>>(rc::gen::inRange<size_t>(0, alphabet.size()));
        std::string tail;
        for (const size_t pick : picks)
        {
            tail.push_back(alphabet[pick]);
        }
        const bool withLabel = *rc::gen::arbitrary<bool>();
        const std::string suffix = withLabel ? std::string("\r\nCluster BVH version : ") + tail : tail;
        const buf::MESH_DAG_STATUS expected = onlySeparators(suffix) ? buf::MESH_DAG_LOADED : buf::MESH_DAG_BVH_DROPPED;
        const std::string problem = checkOutcome(info, withoutBvh(info) + suffix, expected);
        if (!problem.empty())
        {
            RC_LOG() << info.name << " tail [" << suffix << "]: " << problem << "\n";
        }
        RC_ASSERT(problem.empty());
    };
    EXPECT_PROPERTY("a tail after the DAG made only of separators loads quietly; any other tail (including a broken BVH) drops only the BVH and keeps the same DAG and base mesh", property);
}
