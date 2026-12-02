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
    const char* const FORMAT_HEADER = "Engine/include/world/sgh_format.hpp";
    const char* const RUNTIME_HEADER = "Engine/include/world/sgh_runtime.hpp";
    const char* const AGGREGATE_HEADER = "Engine/include/world/spatial_hierarchy.hpp";
    const char* const BAKE_HEADER = "tools/baker/include/sgh_bake.hpp";
    const char* const BAKE_SOURCE = "tools/baker/src/sgh_bake.cpp";
    const char* const BAKER_PUBLIC_DIR = "tools/baker/include/";
    const char* const ENGINE_PRIVATE_WORLD_DIR = "Engine/src/world/";
    constexpr size_t ENGINE_SGH_FILE_COUNT = 6;

    std::filesystem::path repoRoot()
    {
        return std::filesystem::path("..");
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

    bool repoFileExists(const std::string& node)
    {
        std::error_code ec;
        return std::filesystem::is_regular_file(repoRoot() / node, ec);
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

    bool startsWith(const std::string& text, const std::string& prefix)
    {
        return text.rfind(prefix, 0) == 0;
    }

    std::string resolveInclude(const includeDirective& inc, const std::string& includingNode)
    {
        if (inc.angle)
        {
            if (startsWith(inc.target, "world/"))
            {
                return "Engine/include/" + inc.target;
            }
            if (inc.target.find('/') == std::string::npos && repoFileExists(BAKER_PUBLIC_DIR + inc.target))
            {
                return BAKER_PUBLIC_DIR + inc.target;
            }
            return {};
        }
        const std::string dir = includingNode.substr(0, includingNode.find_last_of('/') + 1);
        const std::string local = dir + inc.target;
        if (repoFileExists(local))
        {
            return local;
        }
        if (startsWith(includingNode, "tools/baker/"))
        {
            return ENGINE_PRIVATE_WORLD_DIR + inc.target;
        }
        return local;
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
            if (!readText(repoRoot() / node, text))
            {
                unreadable.push_back(node);
                return;
            }
            const std::vector<includeDirective> incs = includesOf(text);
            directives[node] = incs;
            std::vector<std::string> targets;
            for (const includeDirective& inc : incs)
            {
                const std::string target = resolveInclude(inc, node);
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

    std::string fileNameOf(const std::string& node)
    {
        return node.substr(node.find_last_of('/') + 1);
    }

    sghModule moduleOf(const std::string& fileName)
    {
        if (startsWith(fileName, "sgh_format") || startsWith(fileName, "sgh_internal"))
        {
            return sghModule::format;
        }
        if (startsWith(fileName, "sgh_bake"))
        {
            return sghModule::bake;
        }
        if (startsWith(fileName, "sgh_runtime"))
        {
            return sghModule::runtime;
        }
        return sghModule::unknown;
    }

    std::vector<std::string> sghFilesIn(const std::string& relativeDir)
    {
        std::vector<std::string> out;
        std::error_code ec;
        const std::filesystem::path dir = repoRoot() / relativeDir;
        for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(dir, ec))
        {
            const std::string name = entry.path().filename().string();
            if (entry.is_regular_file() && startsWith(name, "sgh_"))
            {
                out.push_back(relativeDir + "/" + name);
            }
        }
        return out;
    }

    std::vector<std::string> sourceFilesUnder(const std::string& relativeDir)
    {
        std::vector<std::string> out;
        std::error_code ec;
        const std::filesystem::path dir = repoRoot() / relativeDir;
        if (!std::filesystem::is_directory(dir, ec))
        {
            return out;
        }
        for (std::filesystem::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        {
            if (!it->is_regular_file())
            {
                continue;
            }
            const std::string extension = it->path().extension().string();
            if (extension == ".cpp" || extension == ".hpp" || extension == ".h" || extension == ".inl")
            {
                out.push_back(std::filesystem::relative(it->path(), repoRoot(), ec).generic_string());
            }
        }
        return out;
    }

    std::string clCompileBlock(const std::string& project, const std::string& includePath)
    {
        const std::string open = "<ClCompile Include=\"" + includePath + "\"";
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

    void expectStrictInBothConfigurations(const std::string& block, const std::string& name, const std::string& projectName)
    {
        for (const char* configuration : { "Debug|x64", "Release|x64" })
        {
            if (!blockHasSetting(block, "FloatingPointModel", std::format("$(Configuration)|$(Platform)'=='{}", configuration), "Strict"))
            {
                SGH_RULE_FAIL(std::format("{} is not /fp:strict in {} of {}", name, configuration, projectName));
            }
        }
    }

    std::vector<std::string> moduleFiles()
    {
        std::vector<std::string> files = sghFilesIn("Engine/include/world");
        const std::vector<std::string> sources = sghFilesIn("Engine/src/world");
        files.insert(files.end(), sources.begin(), sources.end());
        return files;
    }
}

TEST(sghModuleRules_invariant_engine_holds_no_bake_source_or_reference)
{
    for (const char* dir : { "Engine/include", "Engine/src", "Game/include", "Game/src" })
    {
        for (const std::string& file : sourceFilesUnder(dir))
        {
            if (startsWith(fileNameOf(file), "sgh_bake"))
            {
                SGH_RULE_FAIL(std::format("{} is a bake file inside the game build; the bake lives only under tools/baker", file));
                continue;
            }
            std::string text;
            if (!readText(repoRoot() / file, text))
            {
                SGH_RULE_FAIL("cannot read " + file);
                continue;
            }
            for (const char* banned : { "sgh_bake", "sgh::build(", "BuildParams", "InstanceIn" })
            {
                if (text.find(banned) != std::string::npos)
                {
                    SGH_RULE_FAIL(std::format("{} mentions '{}'; the engine and game must not reach the bake", file, banned));
                }
            }
        }
    }
    if (sourceFilesUnder("Engine/src").empty() || sourceFilesUnder("Engine/include").empty())
    {
        SGH_RULE_FAIL("found no Engine sources (run Tests.exe from Game so ../Engine resolves)");
    }
    for (const char* projectFile : { "Engine/Engine.vcxproj", "Engine/Engine.vcxproj.filters" })
    {
        std::string project;
        if (!readText(repoRoot() / projectFile, project))
        {
            SGH_RULE_FAIL(std::format("cannot read ../{}", projectFile));
            continue;
        }
        if (project.find("sgh_bake") != std::string::npos)
        {
            SGH_RULE_FAIL(std::format("{} still lists an sgh_bake entry", projectFile));
        }
    }
}

TEST(sghModuleRules_invariant_bake_lives_under_tools_baker_and_is_strict_fp)
{
    for (const char* node : { BAKE_HEADER, BAKE_SOURCE })
    {
        if (!repoFileExists(node))
        {
            SGH_RULE_FAIL(std::format("../{} is missing (run Tests.exe from Game)", node));
        }
    }
    for (const char* retired : { "tools/baker/SghBake.vcxproj", "tools/meshReconstructor/MeshRecon.vcxproj", "tools/meshReconstructor/meshReconstructor.vcxproj" })
    {
        if (repoFileExists(retired))
        {
            SGH_RULE_FAIL(std::format("../{} still exists; Baker.vcxproj is the only bake project", retired));
        }
    }
    std::string project;
    if (!readText(repoRoot() / "tools/baker/Baker.vcxproj", project))
    {
        SGH_RULE_FAIL("cannot read ../tools/baker/Baker.vcxproj");
        return;
    }
    if (project.find("<ClInclude Include=\"include\\sgh_bake.hpp\"") == std::string::npos)
    {
        SGH_RULE_FAIL("Baker.vcxproj does not list include\\sgh_bake.hpp");
    }
    const std::string block = clCompileBlock(project, "src\\sgh_bake.cpp");
    if (block.empty())
    {
        SGH_RULE_FAIL("Baker.vcxproj has no ClCompile entry for src\\sgh_bake.cpp");
        return;
    }
    expectStrictInBothConfigurations(block, "sgh_bake.cpp", "Baker.vcxproj");
    if (project.find("ENGINE_VALIDATOR_ON=1") == std::string::npos || project.find("'$(EngineValidator)'=='true'") == std::string::npos)
    {
        SGH_RULE_FAIL("Baker.vcxproj has no EngineValidator flavor defining ENGINE_VALIDATOR_ON=1");
    }
    if (project.find("SghBake") != std::string::npos)
    {
        SGH_RULE_FAIL("Baker.vcxproj still references SghBake");
    }
    for (const char* meshSource : { "src\\mesh_recon.cpp", "src\\lod_builder.cpp", "src\\mesh_recon_cli.cpp" })
    {
        const std::string meshBlock = clCompileBlock(project, meshSource);
        if (meshBlock.empty())
        {
            SGH_RULE_FAIL(std::format("Baker.vcxproj has no ClCompile entry for {}", meshSource));
        }
        else if (meshBlock.find("FloatingPointModel") != std::string::npos)
        {
            SGH_RULE_FAIL(std::format("{} must stay at the default /fp:precise in Baker.vcxproj", meshSource));
        }
    }

    std::string tests;
    if (!readText(repoRoot() / "Tests/Tests.vcxproj", tests))
    {
        SGH_RULE_FAIL("cannot read ../Tests/Tests.vcxproj");
        return;
    }
    const std::string testsBlock = clCompileBlock(tests, "..\\tools\\baker\\src\\sgh_bake.cpp");
    if (testsBlock.empty())
    {
        SGH_RULE_FAIL("Tests.vcxproj has no ClCompile entry for ..\\tools\\baker\\src\\sgh_bake.cpp");
        return;
    }
    expectStrictInBothConfigurations(testsBlock, "sgh_bake.cpp", "Tests.vcxproj");
}

TEST(sghModuleRules_invariant_bake_format_runtime_include_direction)
{
    std::vector<std::string> files = moduleFiles();
    if (files.size() != ENGINE_SGH_FILE_COUNT)
    {
        SGH_RULE_FAIL(std::format("found {} sgh_* files under {}/Engine (run Tests.exe from Game so ../Engine resolves); expected the {} format and runtime files", files.size(), repoRoot().string(), ENGINE_SGH_FILE_COUNT));
        if (files.empty())
        {
            return;
        }
    }
    files.push_back(BAKE_HEADER);
    files.push_back(BAKE_SOURCE);
    includeGraph graph;
    for (const std::string& f : files)
    {
        graph.load(f);
    }
    graph.load(AGGREGATE_HEADER);
    for (const std::string& node : graph.unreadable)
    {
        SGH_RULE_FAIL("an sgh include resolves to a file that cannot be read: " + node);
    }
    uint32_t bakeFiles = 0;
    for (const std::string& f : files)
    {
        const sghModule module = moduleOf(fileNameOf(f));
        if (module == sghModule::unknown)
        {
            SGH_RULE_FAIL(f + " belongs to no module (bake, format or runtime); classify it before shipping");
            continue;
        }
        const bool underBaker = startsWith(f, "tools/baker/");
        if ((module == sghModule::bake) != underBaker)
        {
            SGH_RULE_FAIL(std::format("{} is in the wrong project: bake files belong under tools/baker, format and runtime under Engine", f));
        }
        std::vector<std::string> forbidden = { AGGREGATE_HEADER };
        if (module == sghModule::format)
        {
            forbidden.push_back(RUNTIME_HEADER);
            forbidden.push_back(BAKE_HEADER);
        }
        else if (module == sghModule::bake)
        {
            bakeFiles += 1;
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
        if (module != sghModule::bake)
        {
            for (const std::string& reached : closure)
            {
                if (startsWith(reached, "tools/"))
                {
                    SGH_RULE_FAIL(std::format("Engine file {} reaches the tool file {}", f, reached));
                }
            }
        }
    }
    if (bakeFiles != 2)
    {
        SGH_RULE_FAIL(std::format("expected the bake header and source as the two bake files, found {}", bakeFiles));
    }
    const std::set<std::string> bakeSourceClosure = graph.closureOf(BAKE_SOURCE);
    if (bakeSourceClosure.count(std::string(ENGINE_PRIVATE_WORLD_DIR) + "sgh_internal.hpp") == 0)
    {
        SGH_RULE_FAIL("sgh_bake.cpp does not resolve \"sgh_internal.hpp\" to Engine/src/world through its private include path");
    }
    const std::set<std::string> aggregateClosure = graph.closureOf(AGGREGATE_HEADER);
    if (aggregateClosure.count(BAKE_HEADER) != 0)
    {
        SGH_RULE_FAIL("spatial_hierarchy.hpp still reaches the bake header");
    }
    if (aggregateClosure.count(FORMAT_HEADER) == 0 || aggregateClosure.count(RUNTIME_HEADER) == 0)
    {
        SGH_RULE_FAIL("spatial_hierarchy.hpp no longer aggregates the format and runtime headers");
    }
}

TEST(sghModuleRules_invariant_simd_units_include_only_public_headers_and_all_units_are_strict_fp)
{
    std::string project;
    if (!readText(repoRoot() / "Engine/Engine.vcxproj", project))
    {
        SGH_RULE_FAIL("cannot read ../Engine/Engine.vcxproj (run Tests.exe from Game)");
        return;
    }
    const std::vector<std::string> sources = sghFilesIn("Engine/src/world");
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
        const std::string block = clCompileBlock(project, "src\\world\\" + name);
        if (block.empty())
        {
            SGH_RULE_FAIL(name + " has no ClCompile entry in Engine.vcxproj");
            continue;
        }
        expectStrictInBothConfigurations(block, name, "Engine.vcxproj");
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
            const std::string target = resolveInclude(inc, node);
            if (!target.empty() && !repoFileExists(target))
            {
                SGH_RULE_FAIL(std::format("SIMD unit {} includes <{}>, which is not a public Engine header", name, inc.target));
            }
        }
        for (const std::string& reached : graph.closureOf(node))
        {
            if (!startsWith(reached, "Engine/include/"))
            {
                SGH_RULE_FAIL(std::format("SIMD unit {} reaches the private file {}", name, reached));
            }
        }
    }
    if (cppCount < 3)
    {
        SGH_RULE_FAIL(std::format("found {} sgh_*.cpp files under ../Engine/src/world, expected at least 3 (format, runtime, SIMD runtime)", cppCount));
    }
    if (simdUnits == 0)
    {
        SGH_RULE_FAIL("no sgh unit is compiled with AdvancedVectorExtensions2; classifyNodeSimd has no SIMD unit");
    }
}
