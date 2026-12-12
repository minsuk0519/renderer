#include "property_harness.hpp"

#include "cull_compare.hpp"

#include <render/cull_debug.hpp>
#include <system/config.hpp>
#include <system/defines.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <map>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    void culltestFail(const char* file, int line, const std::string& message)
    {
        ::test::recordFailure(file, line, message);
    }

#define CULLTEST_FAIL(message) culltestFail(__FILE__, __LINE__, (message))

    const std::filesystem::path ENGINE_ROOT = "../Engine";
    constexpr std::string_view GUARD_MACRO = "ENGINE_DEBUG_CULLTEST";

    bool isIdentifierChar(const char c)
    {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    }

    std::string_view trimmed(std::string_view text)
    {
        while (!text.empty() && (text.front() == ' ' || text.front() == '\t'))
        {
            text.remove_prefix(1);
        }
        while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r'))
        {
            text.remove_suffix(1);
        }
        return text;
    }

    std::string_view withoutLineComment(std::string_view text)
    {
        const size_t comment = text.find("//");
        return comment == std::string_view::npos ? text : text.substr(0, comment);
    }

    bool containsWordReference(const std::string_view line, const std::string_view token)
    {
        size_t at = line.find(token);
        while (at != std::string_view::npos)
        {
            const bool startOk = at == 0 || !isIdentifierChar(line[at - 1]);
            const size_t after = at + token.size();
            const bool endOk = token.back() == ':' || after >= line.size() || !isIdentifierChar(line[after]);
            if (startOk && endOk)
            {
                return true;
            }
            at = line.find(token, at + 1);
        }
        return false;
    }

    struct guardFrame
    {
        bool culltestBranch = false;
    };

    struct scanResult
    {
        size_t filesScanned = 0;
        size_t references = 0;
        bool sawCullDebugSource = false;
        std::vector<std::string> unguarded;
        std::vector<std::string> testCodeInEngine;
        std::vector<std::string> structuralErrors;
    };

    void scanFile(const std::filesystem::path& path, scanResult& result)
    {
        std::ifstream stream(path, std::ios::binary);
        if (!stream)
        {
            result.structuralErrors.push_back(std::format("cannot open {}", path.generic_string()));
            return;
        }
        ++result.filesScanned;
        if (path.filename() == "cull_debug.cpp")
        {
            result.sawCullDebugSource = true;
        }

        std::vector<guardFrame> stack;
        std::string line;
        size_t lineNumber = 0;
        while (std::getline(stream, line))
        {
            ++lineNumber;
            const std::string_view content = trimmed(line);
            if (!content.empty() && content.front() == '#')
            {
                const std::string_view directive = trimmed(content.substr(1));
                size_t keywordEnd = 0;
                while (keywordEnd < directive.size() && isIdentifierChar(directive[keywordEnd]))
                {
                    ++keywordEnd;
                }
                const std::string_view keyword = directive.substr(0, keywordEnd);
                const std::string_view condition = trimmed(withoutLineComment(directive.substr(keywordEnd)));
                if (keyword == "if" || keyword == "ifdef" || keyword == "ifndef")
                {
                    stack.push_back(guardFrame{ keyword == "if" && condition == GUARD_MACRO });
                }
                else if (keyword == "elif" || keyword == "else")
                {
                    if (stack.empty())
                    {
                        result.structuralErrors.push_back(std::format("{}:{} #{} without #if", path.generic_string(), lineNumber, keyword));
                        return;
                    }
                    stack.back().culltestBranch = false;
                }
                else if (keyword == "endif")
                {
                    if (stack.empty())
                    {
                        result.structuralErrors.push_back(std::format("{}:{} #endif without #if", path.generic_string(), lineNumber));
                        return;
                    }
                    stack.pop_back();
                }
                continue;
            }

            const std::string_view code = withoutLineComment(content);
            if (containsWordReference(code, "culltest::") || containsWordReference(code, "namespace culltest"))
            {
                result.testCodeInEngine.push_back(std::format("{}:{}: {}", path.generic_string(), lineNumber, std::string(code)));
            }
            const bool references = containsWordReference(code, "culldebug::") || containsWordReference(code, "namespace culldebug");
            if (!references)
            {
                continue;
            }
            ++result.references;
            const bool guarded = std::any_of(stack.begin(), stack.end(), [](const guardFrame& frame) { return frame.culltestBranch; });
            if (!guarded)
            {
                result.unguarded.push_back(std::format("{}:{}: {}", path.generic_string(), lineNumber, std::string(code)));
            }
        }
        if (!stack.empty())
        {
            result.structuralErrors.push_back(std::format("{}: {} unterminated #if blocks", path.generic_string(), stack.size()));
        }
    }
}

TEST(culltest_invariant_every_harness_reference_in_engine_sources_is_inside_the_culltest_guard)
{
    scanResult result;
    std::error_code error;
    for (const char* const sub : { "include", "src" })
    {
        const std::filesystem::path root = ENGINE_ROOT / sub;
        if (!std::filesystem::is_directory(root, error))
        {
            CULLTEST_FAIL(std::format("missing {} (run Tests.exe from Game)", root.generic_string()));
            return;
        }
        for (const std::filesystem::directory_entry& entry : std::filesystem::recursive_directory_iterator(root, error))
        {
            const std::filesystem::path& path = entry.path();
            const std::string extension = path.extension().string();
            if (entry.is_regular_file() && (extension == ".cpp" || extension == ".hpp" || extension == ".h"))
            {
                scanFile(path, result);
            }
        }
    }
    for (const std::string& problem : result.structuralErrors)
    {
        CULLTEST_FAIL("preprocessor structure: " + problem);
    }
    for (const std::string& site : result.unguarded)
    {
        CULLTEST_FAIL("harness reference outside #if ENGINE_DEBUG_CULLTEST: " + site);
    }
    for (const std::string& site : result.testCodeInEngine)
    {
        CULLTEST_FAIL("test code reference inside Engine: " + site);
    }
    EXPECT_TRUE(result.sawCullDebugSource);
    EXPECT_TRUE(result.filesScanned > 50);
    EXPECT_TRUE(result.references >= 10);
}

TEST(culltest_invariant_the_harness_switch_is_off_whenever_engine_debug_is_off)
{
    EXPECT_TRUE(!ENGINE_DEBUG_CULLTEST || ENGINE_DEBUG);
    EXPECT_TRUE(!ENGINE_DEBUG_CULLTEST || ENGINE_DEBUG_BUFFER);
    EXPECT_TRUE(!ENGINE_DEBUG_CULLTEST || ENGINE_DEBUG_STATS);
}

#if !ENGINE_DEBUG
namespace
{
    bool fileContains(const std::filesystem::path& path, const std::string_view needle, bool& contains)
    {
        std::ifstream stream(path, std::ios::binary);
        if (!stream)
        {
            return false;
        }
        constexpr size_t CHUNK = 1u << 20;
        std::string window;
        std::string chunk(CHUNK, '\0');
        contains = false;
        while (stream)
        {
            stream.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
            const size_t got = static_cast<size_t>(stream.gcount());
            if (got == 0)
            {
                break;
            }
            window.append(chunk.data(), got);
            if (window.find(needle) != std::string::npos)
            {
                contains = true;
                return true;
            }
            const size_t keep = needle.size() - 1;
            if (window.size() > keep)
            {
                window.erase(0, window.size() - keep);
            }
        }
        return true;
    }
}

TEST(culltest_invariant_release_engine_libraries_carry_no_culltest_symbols)
{
    bool contains = false;
    const std::filesystem::path validatorLib = "../Release-Validator/Engine.lib";
    for (const std::string_view needle : { "culldebug", "culltest" })
    {
        contains = false;
        if (!fileContains(validatorLib, needle, contains))
        {
            CULLTEST_FAIL(std::format("cannot read {} (the Release Tests build links it; run Tests.exe from Game)", validatorLib.generic_string()));
        }
        else if (contains)
        {
            CULLTEST_FAIL(std::format("{} contains {} symbols", validatorLib.generic_string(), needle));
        }
    }

    const std::filesystem::path gameLib = "../Release/Engine.lib";
    std::error_code error;
    if (std::filesystem::exists(gameLib, error))
    {
        for (const std::string_view needle : { "culldebug", "culltest" })
        {
            contains = false;
            if (!fileContains(gameLib, needle, contains))
            {
                CULLTEST_FAIL(std::format("cannot read {}", gameLib.generic_string()));
            }
            else if (contains)
            {
                CULLTEST_FAIL(std::format("{} contains {} symbols", gameLib.generic_string(), needle));
            }
        }
    }
}
#endif // #if !ENGINE_DEBUG

#if ENGINE_DEBUG_CULLTEST
namespace
{
    struct expectedDiff
    {
        std::vector<uint64_t> missing;
        std::vector<uint64_t> extra;
        std::vector<uint64_t> duplicatesA;
        std::vector<uint64_t> duplicatesB;
    };

    expectedDiff bruteDiff(const std::vector<uint64_t>& a, const std::vector<uint64_t>& b)
    {
        std::map<uint64_t, size_t> countA;
        std::map<uint64_t, size_t> countB;
        for (const uint64_t key : a)
        {
            ++countA[key];
        }
        for (const uint64_t key : b)
        {
            ++countB[key];
        }
        std::map<uint64_t, std::pair<size_t, size_t>> both;
        for (const auto& [key, count] : countA)
        {
            both[key].first = count;
        }
        for (const auto& [key, count] : countB)
        {
            both[key].second = count;
        }
        expectedDiff out;
        for (const auto& [key, counts] : both)
        {
            const size_t inA = counts.first;
            const size_t inB = counts.second;
            out.missing.insert(out.missing.end(), inB > inA ? inB - inA : 0, key);
            out.extra.insert(out.extra.end(), inA > inB ? inA - inB : 0, key);
            out.duplicatesA.insert(out.duplicatesA.end(), inA > 1 ? inA - 1 : 0, key);
            out.duplicatesB.insert(out.duplicatesB.end(), inB > 1 ? inB - 1 : 0, key);
        }
        return out;
    }

    bool sameDiff(const culltest::pairDiff& got, const expectedDiff& want)
    {
        return got.missing == want.missing && got.extra == want.extra && got.duplicatesA == want.duplicatesA && got.duplicatesB == want.duplicatesB;
    }

    bool sameDiff(const culltest::pairDiff& x, const culltest::pairDiff& y)
    {
        return x.missing == y.missing && x.extra == y.extra && x.duplicatesA == y.duplicatesA && x.duplicatesB == y.duplicatesB;
    }

    rc::Gen<std::vector<uint64_t>> pairKeys()
    {
        return rc::gen::container<std::vector<uint64_t>>(rc::gen::oneOf(rc::gen::inRange<uint64_t>(0, 6), rc::gen::arbitrary<uint64_t>(), rc::gen::just((std::numeric_limits<uint64_t>::max)())));
    }
}

TEST(culltest_fuzz_compare_pair_multisets_empty_and_extreme_inputs)
{
    const culltest::pairDiff empty = culltest::comparePairMultisets({}, {});
    EXPECT_TRUE(empty.missing.empty() && empty.extra.empty() && empty.duplicatesA.empty() && empty.duplicatesB.empty());

    const uint64_t top = (std::numeric_limits<uint64_t>::max)();
    const std::vector<uint64_t> b = { top, 0, top, 7 };
    const culltest::pairDiff onlyB = culltest::comparePairMultisets({}, b);
    EXPECT_TRUE((onlyB.missing == std::vector<uint64_t>{ 0, 7, top, top }));
    EXPECT_TRUE(onlyB.extra.empty());
    EXPECT_TRUE(onlyB.duplicatesA.empty());
    EXPECT_TRUE((onlyB.duplicatesB == std::vector<uint64_t>{ top }));

    const culltest::pairDiff onlyA = culltest::comparePairMultisets(b, {});
    EXPECT_TRUE((onlyA.extra == std::vector<uint64_t>{ 0, 7, top, top }));
    EXPECT_TRUE(onlyA.missing.empty());
    EXPECT_TRUE((onlyA.duplicatesA == std::vector<uint64_t>{ top }));
    EXPECT_TRUE(onlyA.duplicatesB.empty());

    const std::vector<uint64_t> triple = { 5, 5, 5 };
    const std::vector<uint64_t> single = { 5 };
    const culltest::pairDiff tripled = culltest::comparePairMultisets(triple, single);
    EXPECT_TRUE((tripled.extra == std::vector<uint64_t>{ 5, 5 }));
    EXPECT_TRUE(tripled.missing.empty());
    EXPECT_TRUE((tripled.duplicatesA == std::vector<uint64_t>{ 5, 5 }));
    EXPECT_TRUE(tripled.duplicatesB.empty());

    const culltest::pairDiff sameDuplicates = culltest::comparePairMultisets(triple, triple);
    EXPECT_TRUE(sameDuplicates.missing.empty() && sameDuplicates.extra.empty());
    EXPECT_TRUE((sameDuplicates.duplicatesA == std::vector<uint64_t>{ 5, 5 }));
    EXPECT_TRUE((sameDuplicates.duplicatesB == std::vector<uint64_t>{ 5, 5 }));
}

TEST(culltest_invariant_property_compare_pair_multisets_matches_brute_multiset_counts)
{
    const auto property = [] {
        const std::vector<uint64_t> a = *pairKeys();
        const std::vector<uint64_t> b = *pairKeys();
        RC_ASSERT(sameDiff(culltest::comparePairMultisets(a, b), bruteDiff(a, b)));
    };
    EXPECT_PROPERTY("comparePairMultisets reports missing/extra as the multiset differences and duplicates per side, each repeated count-1 times, sorted", property);
}

TEST(culltest_commutativity_property_compare_pair_multisets_ignores_input_order)
{
    const auto property = [] {
        std::vector<uint64_t> a = *pairKeys();
        std::vector<uint64_t> b = *pairKeys();
        const culltest::pairDiff reference = culltest::comparePairMultisets(a, b);
        std::mt19937_64 shuffler(*rc::gen::arbitrary<uint64_t>());
        std::shuffle(a.begin(), a.end(), shuffler);
        std::shuffle(b.begin(), b.end(), shuffler);
        RC_ASSERT(sameDiff(culltest::comparePairMultisets(a, b), reference));
    };
    EXPECT_PROPERTY("permuting either side never changes the comparePairMultisets result", property);
}

TEST(culltest_metamorphic_property_compare_pair_multisets_swapping_sides_swaps_the_report)
{
    const auto property = [] {
        const std::vector<uint64_t> a = *pairKeys();
        const std::vector<uint64_t> b = *pairKeys();
        const culltest::pairDiff forward = culltest::comparePairMultisets(a, b);
        const culltest::pairDiff backward = culltest::comparePairMultisets(b, a);
        RC_ASSERT(forward.missing == backward.extra);
        RC_ASSERT(forward.extra == backward.missing);
        RC_ASSERT(forward.duplicatesA == backward.duplicatesB);
        RC_ASSERT(forward.duplicatesB == backward.duplicatesA);
        const culltest::pairDiff self = culltest::comparePairMultisets(a, a);
        RC_ASSERT(self.missing.empty());
        RC_ASSERT(self.extra.empty());
        RC_ASSERT(self.duplicatesA == self.duplicatesB);
    };
    EXPECT_PROPERTY("comparePairMultisets(b, a) mirrors comparePairMultisets(a, b), and a multiset compared with itself has no missing or extra keys", property);
}

TEST(culltest_invariant_capacity_override_zero_means_real_and_never_exceeds_real)
{
    const uint top = (std::numeric_limits<uint>::max)();
    const uint reals[] = { 0u, 1u, 64u, MAX_CLUSTERS, top };
    const uint overrides[] = { 0u, 1u, 2u, 63u, 64u, 65u, MAX_CLUSTERS, top };
    for (const uint realCapacity : reals)
    {
        EXPECT_EQ(culldebug::capacityFor(0u, realCapacity), realCapacity);
        for (const uint overrideValue : overrides)
        {
            const uint got = culldebug::capacityFor(overrideValue, realCapacity);
            const uint expected = overrideValue == 0 ? realCapacity : (std::min)(overrideValue, realCapacity);
            if (got != expected)
            {
                CULLTEST_FAIL(std::format("capacityFor({}, {}) = {}, expected {}", overrideValue, realCapacity, got, expected));
            }
        }
    }
}

TEST(culltest_metamorphic_property_capacity_override_is_monotone_and_idempotent)
{
    const auto property = [] {
        const uint realCapacity = *rc::gen::oneOf(rc::gen::inRange<uint>(0, 70), rc::gen::arbitrary<uint>());
        const uint overrideA = *rc::gen::oneOf(rc::gen::inRange<uint>(0, 70), rc::gen::arbitrary<uint>());
        const uint overrideB = *rc::gen::oneOf(rc::gen::inRange<uint>(1, 70), rc::gen::arbitrary<uint>());
        const uint lowOverride = (std::min)(overrideA, overrideB);
        const uint highOverride = (std::max)(overrideA, overrideB);
        const uint once = culldebug::capacityFor(overrideA, realCapacity);
        RC_ASSERT(once <= realCapacity);
        RC_ASSERT(culldebug::capacityFor(once, realCapacity) == once || once == 0);
        RC_ASSERT(culldebug::capacityFor(overrideA, realCapacity) == once);
        if (lowOverride != 0)
        {
            RC_ASSERT(culldebug::capacityFor(lowOverride, realCapacity) <= culldebug::capacityFor(highOverride, realCapacity));
        }
        const uint lowReal = (std::min)(realCapacity, overrideB);
        RC_ASSERT(culldebug::capacityFor(overrideB, lowReal) <= culldebug::capacityFor(overrideB, realCapacity));
    };
    EXPECT_PROPERTY("capacityFor never exceeds the real capacity, is stable when re-applied, and never shrinks when the override or the real capacity grows", property);
}
#endif // #if ENGINE_DEBUG_CULLTEST
