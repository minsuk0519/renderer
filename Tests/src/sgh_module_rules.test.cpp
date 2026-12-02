#include "test_harness.hpp"

#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#define SGH_RULE_FAIL(message) ::test::recordFailure(__FILE__, __LINE__, (message))

namespace
{
    const char* const FORMAT_HEADER = "include/world/sgh_format.hpp";
    const char* const RUNTIME_HEADER = "include/world/sgh_runtime.hpp";
    const char* const BAKE_HEADER = "include/world/sgh_bake.hpp";
    const char* const AGGREGATE_HEADER = "include/world/spatial_hierarchy.hpp";

    std::filesystem::path engineRoot()
    {
        return std::filesystem::path("..") / "Engine";
    }

    bool readText(const std::filesystem::path& path, std::string& out)
    {
        std::ifstream in(path, std::ios::binary);
        if (!in)
        {
            return false;
        }
        std::ostringstream text;
        text << in.rdbuf();
        out = text.str();
        return true;
    }

    struct includeDirective
    {
        std::string target;
        bool angle = false;
    };

    std::vector<includeDirective> includesOf(const std::string& text)
    {
        std::vector<includeDirective> out;
        std::istringstream lines(text);
        std::string line;
        while (std::getline(lines, line))
        {
            const size_t first = line.find_first_not_of(" \t");
            if (first == std::string::npos || line[first] != '#')
            {
                continue;
            }
            const size_t word = line.find_first_not_of(" \t", first + 1);
            if (word == std::string::npos || line.compare(word, 7, "include") != 0)
            {
                continue;
            }
            const size_t open = line.find_first_of("<\"", word + 7);
            if (open == std::string::npos)
            {
                continue;
            }
            const char close = line[open] == '<' ? '>' : '"';
            const size_t end = line.find(close, open + 1);
            if (end == std::string::npos)
            {
                continue;
            }
            out.push_back(includeDirective{ line.substr(open + 1, end - open - 1), line[open] == '<' });
        }
        return out;
    }

    std::string engineNodeOf(const includeDirective& inc, const std::string& includingNode)
    {
        if (inc.angle && inc.target.rfind("world/", 0) == 0)
        {
            return "include/" + inc.target;
        }
        if (!inc.angle)
        {
            const std::string dir = includingNode.substr(0, includingNode.find_last_of('/') + 1);
            return dir + inc.target;
        }
        return {};
    }

    struct includeGraph
    {
        std::map<std::string, std::vector<std::string>> edges;
        std::map<std::string, std::vector<includeDirective>> directives;
        std::vector<std::string> unreadable;

        void load(const std::string& node)
        {
            if (edges.count(node) != 0)
            {
                return;
            }
            edges[node] = {};
            std::string text;
            if (!readText(engineRoot() / node, text))
            {
                unreadable.push_back(node);
                return;
            }
            const std::vector<includeDirective> incs = includesOf(text);
            directives[node] = incs;
            std::vector<std::string> targets;
            for (const includeDirective& inc : incs)
            {
                const std::string target = engineNodeOf(inc, node);
                if (!target.empty())
                {
                    targets.push_back(target);
                }
            }
            edges[node] = targets;
            for (const std::string& t : targets)
            {
                load(t);
            }
        }

        std::set<std::string> closureOf(const std::string& node) const
        {
            std::set<std::string> seen;
            std::vector<std::string> stack = { node };
            while (!stack.empty())
            {
                const std::string cur = stack.back();
                stack.pop_back();
                const auto found = edges.find(cur);
                if (found == edges.end())
                {
                    continue;
                }
                for (const std::string& next : found->second)
                {
                    if (seen.insert(next).second)
                    {
                        stack.push_back(next);
                    }
                }
            }
            return seen;
        }
    };

    enum class sghModule
    {
        format,
        bake,
        runtime,
        unknown
    };

    sghModule moduleOf(const std::string& fileName)
    {
        if (fileName.rfind("sgh_format", 0) == 0 || fileName.rfind("sgh_internal", 0) == 0)
        {
            return sghModule::format;
        }
        if (fileName.rfind("sgh_bake", 0) == 0)
        {
            return sghModule::bake;
        }
        if (fileName.rfind("sgh_runtime", 0) == 0)
        {
            return sghModule::runtime;
        }
        return sghModule::unknown;
    }

    std::vector<std::string> sghFilesIn(const std::string& relativeDir)
    {
        std::vector<std::string> out;
        std::error_code ec;
        const std::filesystem::path dir = engineRoot() / relativeDir;
        for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(dir, ec))
        {
            const std::string name = entry.path().filename().string();
            if (entry.is_regular_file() && name.rfind("sgh_", 0) == 0)
            {
                out.push_back(relativeDir + "/" + name);
            }
        }
        return out;
    }

    std::string fileNameOf(const std::string& node)
    {
        return node.substr(node.find_last_of('/') + 1);
    }

    std::string clCompileBlock(const std::string& project, const std::string& fileName)
    {
        const std::string open = "<ClCompile Include=\"src\\world\\" + fileName + "\"";
        const size_t at = project.find(open);
        if (at == std::string::npos)
        {
            return {};
        }
        const size_t tagEnd = project.find('>', at);
        if (tagEnd == std::string::npos)
        {
            return {};
        }
        if (project[tagEnd - 1] == '/')
        {
            return project.substr(at, tagEnd - at + 1);
        }
        const size_t close = project.find("</ClCompile>", tagEnd);
        if (close == std::string::npos)
        {
            return {};
        }
        return project.substr(at, close - at);
    }

    bool blockHasSetting(const std::string& block, const std::string& element, const std::string& configuration, const std::string& value)
    {
        std::istringstream lines(block);
        std::string line;
        while (std::getline(lines, line))
        {
            if (line.find("<" + element) != std::string::npos && line.find("'" + configuration + "'") != std::string::npos && line.find(">" + value + "</" + element + ">") != std::string::npos)
            {
                return true;
            }
        }
        return false;
    }
}

TEST(sghModuleRules_invariant_bake_format_runtime_include_direction)
{
    std::vector<std::string> files = sghFilesIn("include/world");
    const std::vector<std::string> sources = sghFilesIn("src/world");
    files.insert(files.end(), sources.begin(), sources.end());
    if (files.size() < 8)
    {
        SGH_RULE_FAIL(std::format("found {} sgh_* files under {} (run Tests.exe from Game so ../Engine resolves); expected the 8 module files", files.size(), engineRoot().string()));
        return;
    }
    includeGraph graph;
    for (const std::string& f : files)
    {
        graph.load(f);
    }
    for (const std::string& node : graph.unreadable)
    {
        SGH_RULE_FAIL("an sgh include resolves to a file that cannot be read: " + node);
    }
    for (const std::string& f : files)
    {
        const sghModule module = moduleOf(fileNameOf(f));
        if (module == sghModule::unknown)
        {
            SGH_RULE_FAIL(f + " belongs to no module (bake, format or runtime); classify it before shipping");
            continue;
        }
        std::vector<std::string> forbidden = { AGGREGATE_HEADER };
        if (module == sghModule::format)
        {
            forbidden.push_back(RUNTIME_HEADER);
            forbidden.push_back(BAKE_HEADER);
        }
        else if (module == sghModule::bake)
        {
            forbidden.push_back(RUNTIME_HEADER);
        }
        else
        {
            forbidden.push_back(BAKE_HEADER);
        }
        const std::set<std::string> closure = graph.closureOf(f);
        for (const std::string& bad : forbidden)
        {
            if (closure.count(bad) != 0)
            {
                SGH_RULE_FAIL(std::format("{} reaches {} through its includes (bake -> format <- runtime, no bake/runtime dependency)", f, bad));
            }
        }
        if (module != sghModule::format && closure.count(FORMAT_HEADER) == 0)
        {
            SGH_RULE_FAIL(f + " does not reach sgh_format.hpp; bake and runtime both depend on the format");
        }
    }
}

TEST(sghModuleRules_invariant_simd_units_include_only_public_headers_and_all_units_are_strict_fp)
{
    std::string project;
    if (!readText(engineRoot() / "Engine.vcxproj", project))
    {
        SGH_RULE_FAIL("cannot read ../Engine/Engine.vcxproj (run Tests.exe from Game)");
        return;
    }
    const std::vector<std::string> sources = sghFilesIn("src/world");
    uint32_t cppCount = 0;
    uint32_t simdUnits = 0;
    includeGraph graph;
    for (const std::string& node : sources)
    {
        const std::string name = fileNameOf(node);
        if (name.size() < 4 || name.compare(name.size() - 4, 4, ".cpp") != 0)
        {
            continue;
        }
        cppCount += 1;
        const std::string block = clCompileBlock(project, name);
        if (block.empty())
        {
            SGH_RULE_FAIL(name + " has no ClCompile entry in Engine.vcxproj");
            continue;
        }
        for (const char* configuration : { "Debug|x64", "Release|x64" })
        {
            if (!blockHasSetting(block, "FloatingPointModel", std::format("$(Configuration)|$(Platform)'=='{}", configuration), "Strict"))
            {
                SGH_RULE_FAIL(std::format("{} is not /fp:strict in {}", name, configuration));
            }
        }
        const bool simdUnit = block.find("AdvancedVectorExtensions2") != std::string::npos;
        if (!simdUnit)
        {
            continue;
        }
        simdUnits += 1;
        graph.load(node);
        for (const includeDirective& inc : graph.directives[node])
        {
            if (!inc.angle)
            {
                SGH_RULE_FAIL(std::format("SIMD unit {} includes \"{}\"; it may include only public headers", name, inc.target));
                continue;
            }
            const std::string target = engineNodeOf(inc, node);
            if (!target.empty() && !std::filesystem::exists(engineRoot() / target))
            {
                SGH_RULE_FAIL(std::format("SIMD unit {} includes <{}>, which is not a public Engine header", name, inc.target));
            }
        }
        for (const std::string& reached : graph.closureOf(node))
        {
            if (reached.rfind("include/", 0) != 0)
            {
                SGH_RULE_FAIL(std::format("SIMD unit {} reaches the private file {}", name, reached));
            }
        }
    }
    if (cppCount < 4)
    {
        SGH_RULE_FAIL(std::format("found {} sgh_*.cpp files under ../Engine/src/world, expected at least 4", cppCount));
    }
    if (simdUnits == 0)
    {
        SGH_RULE_FAIL("no sgh unit is compiled with AdvancedVectorExtensions2; classifyNodeSimd has no SIMD unit");
    }
}
