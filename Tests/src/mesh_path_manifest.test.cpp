#include "property_harness.hpp"

#include <render/shader.hpp>
#include <render/shader_defines.hpp>
#include <system/jsonhelper.hpp>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    void manifestFail(const char* file, int line, const std::string& message)
    {
        ::test::recordFailure(file, line, message);
    }

#define MANIFEST_FAIL(message) manifestFail(__FILE__, __LINE__, (message))

    const std::filesystem::path SHADER_MANIFEST = "data/shader.json";
    const std::filesystem::path PSO_MANIFEST = "data/pso.json";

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

    template <typename T>
    bool parseStrict(T& value, const std::string& text)
    {
        const auto error = glz::read_json(value, text);
        return error.ec == glz::error_code::none;
    }

    bool loadShaders(std::vector<shaderJson>& entries)
    {
        const std::string text = readText(SHADER_MANIFEST);
        if (text.empty() || !parseStrict(entries, text))
        {
            MANIFEST_FAIL("data/shader.json is missing or does not parse with the engine's strict options (run Tests.exe from Game)");
            return false;
        }
        return true;
    }

    bool loadPsos(std::vector<psoJson>& entries)
    {
        const std::string text = readText(PSO_MANIFEST);
        if (text.empty() || !parseStrict(entries, text))
        {
            MANIFEST_FAIL("data/pso.json is missing or does not parse with the engine's strict options (run Tests.exe from Game)");
            return false;
        }
        return true;
    }

    const shaderJson* shaderAt(const std::vector<shaderJson>& shaders, uint shaderIndex)
    {
        const auto found = std::find_if(shaders.begin(), shaders.end(), [shaderIndex](const shaderJson& entry) { return entry.shaderIndex == shaderIndex; });
        return found == shaders.end() ? nullptr : &*found;
    }

    const psoJson* psoAt(const std::vector<psoJson>& psos, uint psoIndex)
    {
        const auto found = std::find_if(psos.begin(), psos.end(), [psoIndex](const psoJson& entry) { return entry.psoIndex == psoIndex; });
        return found == psos.end() ? nullptr : &*found;
    }

    std::string_view targetPrefixFor(uint shaderType)
    {
        switch (shaderType)
        {
        case shaders::SHADER_VS:
            return "vs_6_";
        case shaders::SHADER_PS:
            return "ps_6_";
        case shaders::SHADER_CS:
            return "cs_6_";
        case shaders::SHADER_MS:
            return "ms_6_";
        default:
            return {};
        }
    }

    int targetMinorVersion(const std::string& target)
    {
        const size_t underscore = target.find_last_of('_');
        if (underscore == std::string::npos || underscore + 1 >= target.size())
        {
            return -1;
        }
        return std::atoi(target.c_str() + underscore + 1);
    }
}

TEST(meshManifest_p1_shader_table_indices_unique_dense_and_types_known)
{
    std::vector<shaderJson> shaderEntries;
    if (!loadShaders(shaderEntries))
    {
        return;
    }
    std::set<uint> indices;
    for (const shaderJson& entry : shaderEntries)
    {
        EXPECT_TRUE(indices.insert(entry.shaderIndex).second);
        EXPECT_TRUE(entry.shaderIndex < shaderEntries.size());
        EXPECT_TRUE(entry.shaderType <= shaders::SHADER_MS);
        const std::string_view prefix = targetPrefixFor(entry.shaderType);
        if (prefix.empty() || !entry.target.starts_with(prefix))
        {
            MANIFEST_FAIL(std::format("shader {} ({}) has target '{}' that does not match shaderType {}", entry.shaderIndex, entry.entryPoint, entry.target, entry.shaderType));
        }
    }
}

TEST(meshManifest_p1_the_mesh_shader_entry_is_visBuffer_ms_at_sm_6_5_or_later)
{
    std::vector<shaderJson> shaderEntries;
    if (!loadShaders(shaderEntries))
    {
        return;
    }
    size_t meshShaders = 0;
    for (const shaderJson& entry : shaderEntries)
    {
        if (entry.shaderType != shaders::SHADER_MS)
        {
            continue;
        }
        ++meshShaders;
        EXPECT_EQ(entry.entryPoint, std::string("visBuffer_ms"));
        EXPECT_EQ(entry.shaderFile, std::string("data/shader/source/visBuffer.hlsl"));
        EXPECT_TRUE(targetMinorVersion(entry.target) >= 5);
        const std::string source = readText(entry.shaderFile);
        EXPECT_TRUE(source.find("void " + entry.entryPoint + "(") != std::string::npos);
    }
    EXPECT_EQ(meshShaders, static_cast<size_t>(1));
}

TEST(meshManifest_p1_pso_count_equals_PSO_END_and_indices_are_unique)
{
    std::vector<psoJson> psoEntries;
    if (!loadPsos(psoEntries))
    {
        return;
    }
    EXPECT_EQ(psoEntries.size(), static_cast<size_t>(render::PSO_END));
    std::set<uint> indices;
    for (const psoJson& entry : psoEntries)
    {
        EXPECT_TRUE(entry.psoIndex < render::PSO_END);
        EXPECT_TRUE(indices.insert(entry.psoIndex).second);
    }
}

TEST(meshManifest_p1_mesh_flag_holds_exactly_when_the_first_stage_is_a_mesh_shader)
{
    std::vector<shaderJson> shaderEntries;
    std::vector<psoJson> psoEntries;
    if (!loadShaders(shaderEntries) || !loadPsos(psoEntries))
    {
        return;
    }
    size_t meshPsos = 0;
    for (const psoJson& entry : psoEntries)
    {
        const shaderJson* first = shaderAt(shaderEntries, entry.vertexIndex);
        if (first == nullptr)
        {
            MANIFEST_FAIL(std::format("pso '{}' references missing shader {}", entry.psoName, entry.vertexIndex));
            continue;
        }
        const bool firstIsMesh = first->shaderType == shaders::SHADER_MS;
        if (entry.mesh != firstIsMesh)
        {
            MANIFEST_FAIL(std::format("pso '{}' mesh={} but its first stage '{}' has shaderType {}", entry.psoName, entry.mesh, first->entryPoint, first->shaderType));
        }
        if (entry.mesh)
        {
            ++meshPsos;
            EXPECT_FALSE(entry.cs);
            const shaderJson* pixel = shaderAt(shaderEntries, entry.pixelIndex);
            EXPECT_TRUE(pixel != nullptr && pixel->shaderType == shaders::SHADER_PS);
        }
    }
    EXPECT_EQ(meshPsos, static_cast<size_t>(1));
    const psoJson* meshPso = psoAt(psoEntries, render::PSO_VISBUFFERMESH);
    EXPECT_TRUE(meshPso != nullptr && meshPso->mesh);
}

TEST(meshManifest_p1_mesh_pso_writes_the_same_targets_and_pixel_shader_as_the_vertex_visbuffer_pso)
{
    std::vector<psoJson> psoEntries;
    if (!loadPsos(psoEntries))
    {
        return;
    }
    const psoJson* vertexPso = psoAt(psoEntries, render::PSO_VISBUFFER);
    const psoJson* meshPso = psoAt(psoEntries, render::PSO_VISBUFFERMESH);
    if (vertexPso == nullptr || meshPso == nullptr)
    {
        MANIFEST_FAIL("pso.json lacks the VisBuffer or VisBufferMesh entry");
        return;
    }
    EXPECT_TRUE(meshPso->formats == vertexPso->formats);
    EXPECT_EQ(meshPso->depth, vertexPso->depth);
    EXPECT_EQ(meshPso->wireframe, vertexPso->wireframe);
    EXPECT_EQ(meshPso->pixelIndex, vertexPso->pixelIndex);
    EXPECT_FALSE(vertexPso->mesh);
}

TEST(meshManifest_p6_pso_entry_with_mesh_key_parses_in_every_build_and_unknown_keys_still_fail)
{
    const std::string meshEntry = R"({"psoIndex":34,"psoName":"VisBufferMesh","vertexIndex":39,"pixelIndex":32,"formats":[42,42],"cs":false,"mesh":true,"depth":true,"wireframe":false})";
    const std::string vertexEntry = R"({"psoIndex":27,"psoName":"VisBuffer","vertexIndex":31,"pixelIndex":32,"formats":[42,42],"cs":false,"depth":true,"wireframe":false})";
    const std::string typoEntry = R"({"psoIndex":34,"psoName":"VisBufferMesh","meshh":true})";
    const std::string wrongTypeEntry = R"({"psoIndex":34,"psoName":"VisBufferMesh","mesh":"yes"})";

    psoJson withMesh;
    const bool meshParsed = parseStrict(withMesh, meshEntry);
    EXPECT_TRUE(meshParsed);
    EXPECT_TRUE(withMesh.mesh);

    psoJson withoutMesh;
    const bool vertexParsed = parseStrict(withoutMesh, vertexEntry);
    EXPECT_TRUE(vertexParsed);
    EXPECT_FALSE(withoutMesh.mesh);

    psoJson typo;
    const bool typoParsed = parseStrict(typo, typoEntry);
    EXPECT_FALSE(typoParsed);
    psoJson wrongType;
    const bool wrongTypeParsed = parseStrict(wrongType, wrongTypeEntry);
    EXPECT_FALSE(wrongTypeParsed);
}

TEST(meshManifest_p6_fuzz_corrupted_pso_manifest_never_crashes_the_parser)
{
    const std::string original = readText(PSO_MANIFEST);
    if (original.empty())
    {
        MANIFEST_FAIL("cannot read data/pso.json (run Tests.exe from Game)");
        return;
    }
    const auto property = [original] {
        std::string corrupted = original;
        const size_t edits = *rc::gen::inRange<size_t>(1, 6);
        for (size_t i = 0; i < edits; ++i)
        {
            const size_t at = *rc::gen::inRange<size_t>(0, corrupted.size());
            const char replacement = *rc::gen::arbitrary<char>();
            corrupted[at] = replacement;
        }
        const size_t cut = *rc::gen::inRange<size_t>(0, corrupted.size() + 1);
        corrupted.resize(cut);
        std::vector<psoJson> entries;
        const bool parsed = parseStrict(entries, corrupted);
        RC_ASSERT(!parsed || entries.size() <= corrupted.size());
    };
    EXPECT_PROPERTY("a randomly corrupted or truncated pso.json is rejected or parsed without crashing", property);
}
