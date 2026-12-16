#include "property_harness.hpp"

#include <render/shader.hpp>
#include <render/shader_defines.hpp>
#include <system/jsonhelper.hpp>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <format>
#include <fstream>
#include <optional>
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
        case shaders::SHADER_AS:
            return "as_6_";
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

    bool writeJson(const std::vector<psoJson>& entries, std::string& text)
    {
        text.clear();
        const auto error = glz::write_json(entries, text);
        return error.ec == glz::error_code::none;
    }

    bool samePso(const psoJson& a, const psoJson& b)
    {
        return a.psoIndex == b.psoIndex && a.psoName == b.psoName && a.vertexIndex == b.vertexIndex && a.pixelIndex == b.pixelIndex
            && a.formats == b.formats && a.cs == b.cs && a.depth == b.depth && a.wireframe == b.wireframe && a.mesh == b.mesh
            && a.taskIndex == b.taskIndex;
    }

    bool samePsoList(const std::vector<psoJson>& a, const std::vector<psoJson>& b)
    {
        if (a.size() != b.size())
        {
            return false;
        }
        for (size_t i = 0; i < a.size(); ++i)
        {
            if (!samePso(a[i], b[i]))
            {
                return false;
            }
        }
        return true;
    }

    std::string generatePlainName()
    {
        const size_t length = *rc::gen::inRange<size_t>(0, 24);
        std::string name;
        for (size_t i = 0; i < length; ++i)
        {
            name.push_back(static_cast<char>(*rc::gen::inRange<int>('a', 'z' + 1)));
        }
        return name;
    }

    psoJson generatePso()
    {
        psoJson entry;
        entry.psoIndex = *rc::gen::arbitrary<uint>();
        entry.psoName = generatePlainName();
        entry.vertexIndex = *rc::gen::arbitrary<uint>();
        entry.pixelIndex = *rc::gen::arbitrary<uint>();
        entry.formats = *rc::gen::arbitrary<std::vector<uint>>();
        entry.cs = *rc::gen::arbitrary<bool>();
        entry.depth = *rc::gen::arbitrary<bool>();
        entry.wireframe = *rc::gen::arbitrary<bool>();
        entry.mesh = *rc::gen::arbitrary<bool>();
        if (*rc::gen::arbitrary<bool>())
        {
            entry.taskIndex = *rc::gen::arbitrary<uint>();
        }
        return entry;
    }
}

TEST(meshManifest_p1_shader_type_numbering_matches_the_manifest_integer_encoding)
{
    EXPECT_EQ(static_cast<uint>(shaders::SHADER_VS), 0u);
    EXPECT_EQ(static_cast<uint>(shaders::SHADER_PS), 1u);
    EXPECT_EQ(static_cast<uint>(shaders::SHADER_CS), 2u);
    EXPECT_EQ(static_cast<uint>(shaders::SHADER_MS), 3u);
    EXPECT_EQ(static_cast<uint>(shaders::SHADER_AS), 4u);
}

TEST(meshManifest_p1_the_amplification_shader_entry_is_rasterizer_ts_beside_the_mesh_shader_at_sm_6_5_or_later)
{
    std::vector<shaderJson> shaderEntries;
    if (!loadShaders(shaderEntries))
    {
        return;
    }
    size_t taskShaders = 0;
    for (const shaderJson& entry : shaderEntries)
    {
        if (entry.shaderType != shaders::SHADER_AS)
        {
            continue;
        }
        ++taskShaders;
        EXPECT_EQ(entry.entryPoint, std::string("rasterizer_ts"));
        EXPECT_EQ(entry.shaderFile, std::string("data/shader/source/visBuffer.hlsl"));
        EXPECT_TRUE(entry.target.starts_with("as_6_"));
        EXPECT_TRUE(targetMinorVersion(entry.target) >= 5);
        const std::string source = readText(entry.shaderFile);
        EXPECT_TRUE(source.find("void " + entry.entryPoint + "(") != std::string::npos);
        for (const shaderJson& other : shaderEntries)
        {
            if (other.shaderType == shaders::SHADER_MS)
            {
                EXPECT_EQ(other.shaderFile, entry.shaderFile);
                EXPECT_EQ(targetMinorVersion(other.target), targetMinorVersion(entry.target));
            }
        }
    }
    EXPECT_EQ(taskShaders, static_cast<size_t>(1));
}

TEST(meshManifest_p1_task_index_is_present_exactly_on_mesh_psos_and_names_the_amplification_shader)
{
    std::vector<shaderJson> shaderEntries;
    std::vector<psoJson> psoEntries;
    if (!loadShaders(shaderEntries) || !loadPsos(psoEntries))
    {
        return;
    }
    size_t withTask = 0;
    for (const psoJson& entry : psoEntries)
    {
        if (entry.mesh != entry.taskIndex.has_value())
        {
            MANIFEST_FAIL(std::format("pso '{}' mesh={} but taskIndex present={}", entry.psoName, entry.mesh, entry.taskIndex.has_value()));
        }
        const shaderJson* first = shaderAt(shaderEntries, entry.vertexIndex);
        const shaderJson* pixel = shaderAt(shaderEntries, entry.pixelIndex);
        if (first != nullptr && first->shaderType == shaders::SHADER_AS)
        {
            MANIFEST_FAIL(std::format("pso '{}' uses amplification shader '{}' as its first stage", entry.psoName, first->entryPoint));
        }
        if (!entry.cs && pixel != nullptr && pixel->shaderType == shaders::SHADER_AS)
        {
            MANIFEST_FAIL(std::format("pso '{}' uses amplification shader '{}' as its pixel stage", entry.psoName, pixel->entryPoint));
        }
        if (!entry.taskIndex.has_value())
        {
            continue;
        }
        ++withTask;
        const shaderJson* task = shaderAt(shaderEntries, *entry.taskIndex);
        if (task == nullptr || task->shaderType != shaders::SHADER_AS)
        {
            MANIFEST_FAIL(std::format("pso '{}' taskIndex {} is missing or not an amplification shader", entry.psoName, *entry.taskIndex));
            continue;
        }
        if (first != nullptr)
        {
            EXPECT_EQ(task->shaderFile, first->shaderFile);
        }
    }
    EXPECT_EQ(withTask, static_cast<size_t>(1));
    const psoJson* meshPso = psoAt(psoEntries, render::PSO_VISBUFFERMESH);
    if (meshPso == nullptr || !meshPso->taskIndex.has_value())
    {
        MANIFEST_FAIL("VisBufferMesh carries no taskIndex");
        return;
    }
    const shaderJson* task = shaderAt(shaderEntries, *meshPso->taskIndex);
    EXPECT_TRUE(task != nullptr && task->entryPoint == "rasterizer_ts");
    const psoJson* vertexPso = psoAt(psoEntries, render::PSO_VISBUFFER);
    EXPECT_TRUE(vertexPso != nullptr && !vertexPso->taskIndex.has_value());
}

TEST(meshManifest_p4_committed_pso_manifest_round_trips_through_write_and_strict_read)
{
    std::vector<psoJson> psoEntries;
    if (!loadPsos(psoEntries))
    {
        return;
    }
    std::string written;
    const bool writeOk = writeJson(psoEntries, written);
    EXPECT_TRUE(writeOk);
    std::vector<psoJson> reread;
    const bool rereadOk = parseStrict(reread, written);
    EXPECT_TRUE(rereadOk);
    EXPECT_TRUE(samePsoList(psoEntries, reread));
    std::string rewritten;
    const bool rewriteOk = writeJson(reread, rewritten);
    EXPECT_TRUE(rewriteOk);
    EXPECT_EQ(rewritten, written);
}

TEST(meshManifest_p4_any_pso_entry_with_or_without_task_index_round_trips)
{
    const auto property = [] {
        const size_t count = *rc::gen::inRange<size_t>(0, 6);
        std::vector<psoJson> entries;
        for (size_t i = 0; i < count; ++i)
        {
            entries.push_back(generatePso());
        }
        std::string written;
        RC_ASSERT(writeJson(entries, written));
        std::vector<psoJson> reread;
        RC_ASSERT(parseStrict(reread, written));
        RC_ASSERT(samePsoList(entries, reread));
        std::string rewritten;
        RC_ASSERT(writeJson(reread, rewritten));
        RC_ASSERT(rewritten == written);
    };
    EXPECT_PROPERTY("write_json then strict read_json reproduces every psoJson field, including an absent or present taskIndex", property);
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
        EXPECT_TRUE(entry.shaderType <= shaders::SHADER_AS);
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

    EXPECT_FALSE(withMesh.taskIndex.has_value());
    EXPECT_FALSE(withoutMesh.taskIndex.has_value());
}

TEST(meshManifest_p6_task_index_key_parses_in_every_build_and_malformed_task_keys_fail)
{
    const std::string taskEntry = R"({"psoIndex":34,"psoName":"VisBufferMesh","vertexIndex":39,"pixelIndex":32,"formats":[42,42],"cs":false,"mesh":true,"taskIndex":40,"depth":true,"wireframe":false})";
    const std::string zeroTaskEntry = R"({"psoIndex":34,"psoName":"VisBufferMesh","mesh":true,"taskIndex":0})";
    const std::string maxTaskEntry = R"({"psoIndex":34,"psoName":"VisBufferMesh","mesh":true,"taskIndex":4294967295})";
    const std::string typoEntry = R"({"psoIndex":34,"psoName":"VisBufferMesh","mesh":true,"taskindex":40})";
    const std::string stringEntry = R"({"psoIndex":34,"psoName":"VisBufferMesh","mesh":true,"taskIndex":"40"})";
    const std::string arrayEntry = R"({"psoIndex":34,"psoName":"VisBufferMesh","mesh":true,"taskIndex":[40]})";

    psoJson withTask;
    const bool taskParsed = parseStrict(withTask, taskEntry);
    EXPECT_TRUE(taskParsed);
    EXPECT_TRUE(withTask.mesh);
    EXPECT_TRUE(withTask.taskIndex == std::optional<uint>(40u));

    psoJson zeroTask;
    const bool zeroParsed = parseStrict(zeroTask, zeroTaskEntry);
    EXPECT_TRUE(zeroParsed);
    EXPECT_TRUE(zeroTask.taskIndex == std::optional<uint>(0u));

    psoJson maxTask;
    const bool maxParsed = parseStrict(maxTask, maxTaskEntry);
    EXPECT_TRUE(maxParsed);
    EXPECT_TRUE(maxTask.taskIndex == std::optional<uint>(4294967295u));

    psoJson typo;
    const bool typoParsed = parseStrict(typo, typoEntry);
    EXPECT_FALSE(typoParsed);
    psoJson asString;
    const bool stringParsed = parseStrict(asString, stringEntry);
    EXPECT_FALSE(stringParsed);
    psoJson asArray;
    const bool arrayParsed = parseStrict(asArray, arrayEntry);
    EXPECT_FALSE(arrayParsed);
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

TEST(meshManifest_p1_every_pso_enum_names_its_manifest_entry_and_first_stage)
{
    std::vector<shaderJson> shaderTable;
    std::vector<psoJson> psos;
    if (!loadShaders(shaderTable) || !loadPsos(psos))
    {
        return;
    }
    struct expectedPso
    {
        render::PSO_INDEX index;
        std::string_view name;
        std::string_view firstStage;
    };
    const expectedPso table[] = {
        { render::PSO_PBR, "PBR", "pbr_vs" },
        { render::PSO_GBUFFER, "Gbuffer", "gbuffer_vs" },
        { render::PSO_WIREFRAME, "WireframeDebug", "wireframeMeshView_vs" },
        { render::PSO_SSAO, "SSAO", "ssao_cs" },
        { render::PSO_SSAOBLURX, "SSAO_BlurHorizontal", "blur_horizontal_cs" },
        { render::PSO_SSAOBLURY, "SSAO_BlurVertical", "blur_vertical_cs" },
        { render::PSO_GENTERRAIN, "GenTerrain", "genTerrainVert_cs" },
        { render::PSO_GENNOISE, "GenNoise", "noise_cs" },
        { render::PSO_GBUFFERINDIRECT, "GbufferIndirect", "gbufferIndirect_vs" },
        { render::PSO_AABBDEBUGDRAW, "WireframeAABB", "wireframeAABB_vs" },
        { render::PSO_FILLCULLQUEUES, "FillCullQueues", "fillCullQueues_cs" },
        { render::PSO_TRAVERSE, "Traverse", "traverse_cs" },
        { render::PSO_INITCLUSTER, "initCluster", "initCluster_cs" },
        { render::PSO_GENHZB, "genHZB", "genHZB_cs" },
        { render::PSO_RASTERIZER, "Rasterizer", "rasterizer_cs" },
        { render::PSO_TRAVERSEPOST, "TraversePost", "traversePost_cs" },
        { render::PSO_PREPPOSTARGS, "PrepPostArgs", "prepPostArgs_cs" },
        { render::PSO_TRAVERSESEEDPOST, "TraverseSeedPost", "traverseSeedPost_cs" },
        { render::PSO_VISBUFFERINITMATERIALCOUNT, "VisBufferInitMaterialCount", "visBuffer_initMaterialCount_cs" },
        { render::PSO_VISBUFFERMATERIALCOUNT, "VisBufferMaterialCount", "visBuffer_materialCount_cs" },
        { render::PSO_VISBUFFERMATERIALOFFSET, "VisBufferMaterialOffset", "visBuffer_materialOffset_cs" },
        { render::PSO_VISBUFFERPIXELINFO, "VisBufferPixelInfo", "visBuffer_pixelInfo_cs" },
        { render::PSO_VISBUFFERGBUFFERARGS, "VisBufferGbufferArgs", "visBuffer_gbufferArgs_cs" },
        { render::PSO_VISBUFFERGBUFFER, "VisBufferGbuffer", "visBuffer_gbuffer_cs" },
        { render::PSO_VISBUFFER, "VisBuffer", "visBuffer_vs" },
        { render::PSO_TEXPREVIEWFLOAT, "TexPreviewFloat", "texPreviewFloat_cs" },
        { render::PSO_TEXPREVIEWUINT, "TexPreviewUint", "texPreviewUint_cs" },
        { render::PSO_INSTCULL, "InstCull", "instCull_cs" },
        { render::PSO_WRITERASTERARGS, "WriteRasterArgs", "writeRasterArgs_cs" },
        { render::PSO_GROUPCULL, "GroupCull", "groupCull_cs" },
        { render::PSO_TRAVERSESEED, "TraverseSeed", "traverseSeed_cs" },
        { render::PSO_VISBUFFERMESH, "VisBufferMesh", "visBuffer_ms" },
    };
    EXPECT_EQ(std::size(table), static_cast<size_t>(render::PSO_END));
    EXPECT_EQ(static_cast<uint>(render::PSO_END), 32u);
    EXPECT_EQ(psos.size(), static_cast<size_t>(32));
    EXPECT_EQ(shaderTable.size(), static_cast<size_t>(38));
    for (size_t i = 0; i < std::size(table); ++i)
    {
        EXPECT_EQ(static_cast<size_t>(table[i].index), i);
        const psoJson* pso = psoAt(psos, static_cast<uint>(table[i].index));
        if (pso == nullptr)
        {
            MANIFEST_FAIL(std::format("pso.json has no entry for PSO index {} ({})", static_cast<uint>(table[i].index), table[i].name));
            continue;
        }
        if (pso->psoName != table[i].name)
        {
            MANIFEST_FAIL(std::format("PSO index {} is named '{}' but the enum expects '{}'", pso->psoIndex, pso->psoName, table[i].name));
        }
        const shaderJson* first = shaderAt(shaderTable, pso->vertexIndex);
        if (first == nullptr || first->entryPoint != table[i].firstStage)
        {
            MANIFEST_FAIL(std::format("PSO '{}' first stage is '{}' but must be '{}'", table[i].name, first == nullptr ? std::string("<missing>") : first->entryPoint, table[i].firstStage));
        }
    }
}

TEST(meshManifest_p1_every_stage_index_resolves_and_compute_psos_use_one_cs_entry)
{
    std::vector<shaderJson> shaderTable;
    std::vector<psoJson> psos;
    if (!loadShaders(shaderTable) || !loadPsos(psos))
    {
        return;
    }
    std::set<uint> referenced;
    for (const psoJson& pso : psos)
    {
        const shaderJson* first = shaderAt(shaderTable, pso.vertexIndex);
        const shaderJson* pixel = shaderAt(shaderTable, pso.pixelIndex);
        if (first == nullptr || pixel == nullptr)
        {
            MANIFEST_FAIL(std::format("PSO '{}' references a missing shader index (vertex {}, pixel {})", pso.psoName, pso.vertexIndex, pso.pixelIndex));
            continue;
        }
        referenced.insert(pso.vertexIndex);
        referenced.insert(pso.pixelIndex);
        if (pso.taskIndex.has_value())
        {
            const shaderJson* task = shaderAt(shaderTable, *pso.taskIndex);
            EXPECT_TRUE(task != nullptr && task->shaderType == shaders::SHADER_AS);
            referenced.insert(*pso.taskIndex);
        }
        if (pso.cs)
        {
            EXPECT_EQ(pso.vertexIndex, pso.pixelIndex);
            EXPECT_EQ(first->shaderType, static_cast<uint>(shaders::SHADER_CS));
            EXPECT_FALSE(pso.mesh);
            EXPECT_FALSE(pso.taskIndex.has_value());
        }
        else
        {
            EXPECT_TRUE(first->shaderType == shaders::SHADER_VS || first->shaderType == shaders::SHADER_MS);
            EXPECT_EQ(pixel->shaderType, static_cast<uint>(shaders::SHADER_PS));
        }
    }
    EXPECT_EQ(referenced.size(), shaderTable.size());
}

TEST(meshManifest_p6_every_shader_file_exists_and_defines_its_entry_point)
{
    std::vector<shaderJson> shaderTable;
    if (!loadShaders(shaderTable))
    {
        return;
    }
    for (const shaderJson& shader : shaderTable)
    {
        const std::string source = readText(shader.shaderFile);
        if (source.empty())
        {
            MANIFEST_FAIL(std::format("shader {} file '{}' is missing or empty", shader.shaderIndex, shader.shaderFile));
            continue;
        }
        std::string compact;
        for (const char c : source)
        {
            if (c != ' ' && c != '\t' && c != '\r' && c != '\n')
            {
                compact.push_back(c);
            }
        }
        if (compact.find(shader.entryPoint + "(") == std::string::npos)
        {
            MANIFEST_FAIL(std::format("{} does not define entry point '{}'", shader.shaderFile, shader.entryPoint));
        }
    }
}

TEST(meshManifest_invariant_deleted_index_path_shaders_are_gone_from_manifests_and_disk)
{
    const std::string shaderText = readText(SHADER_MANIFEST);
    const std::string psoText = readText(PSO_MANIFEST);
    if (shaderText.empty() || psoText.empty())
    {
        MANIFEST_FAIL("cannot read data/shader.json or data/pso.json (run Tests.exe from Game)");
        return;
    }
    for (const std::string_view removed : { std::string_view("unified_cs"), std::string_view("genCmdBuf_cs"), std::string_view("genTerrainIndex_cs"), std::string_view("cmdBuffer.hlsl"), std::string_view("unified.hlsl") })
    {
        EXPECT_TRUE(shaderText.find(removed) == std::string::npos);
        EXPECT_TRUE(psoText.find(removed) == std::string::npos);
    }
    for (const std::string_view removedPso : { std::string_view("\"GenUnified\""), std::string_view("\"GenCmdBuf\""), std::string_view("\"GenTerrainIndex\"") })
    {
        EXPECT_TRUE(psoText.find(removedPso) == std::string::npos);
    }
    EXPECT_FALSE(std::filesystem::exists("data/shader/source/cmdBuffer.hlsl"));
    EXPECT_FALSE(std::filesystem::exists("data/shader/source/unified.hlsl"));
    EXPECT_TRUE(std::filesystem::exists("data/shader/source/terrain.hlsl"));
}
