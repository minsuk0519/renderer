#include "property_harness.hpp"

#include <system/defines.hpp>
#include <system/jsonhelper.hpp>

#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <string>

namespace
{
    const std::filesystem::path CONFIG_FILE_PATH = "data/config.json";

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

    bool readConfig(configJson& config, const std::string& text)
    {
        const auto error = glz::read_json(config, text);
        return error.ec == glz::error_code::none;
    }

    bool writeConfig(const configJson& config, std::string& text)
    {
        text.clear();
        const auto error = glz::write_json(config, text);
        return error.ec == glz::error_code::none;
    }

    bool parses(const std::string& text)
    {
        configJson config{};
        return readConfig(config, text);
    }
}

TEST(meshConfig_p4_committed_config_round_trips_byte_identically)
{
    const std::string committed = readText(CONFIG_FILE_PATH);
    if (committed.empty())
    {
        ::test::recordFailure(__FILE__, __LINE__, "cannot read data/config.json (run Tests.exe from Game)");
        return;
    }
    configJson config{};
    const bool readOk = readConfig(config, committed);
    EXPECT_TRUE(readOk);
    std::string written;
    const bool writeOk = writeConfig(config, written);
    EXPECT_TRUE(writeOk);
    EXPECT_EQ(written, committed);
    EXPECT_TRUE(written.find("renderer") == std::string::npos);
#if ENGINE_USE_MS
    EXPECT_FALSE(config.renderer.has_value());
#endif // ENGINE_USE_MS
}

TEST(meshConfig_p6_unknown_top_level_keys_are_rejected_in_every_build)
{
    const std::string typo = R"({"width":1600,"height":900,"rendrer":{"meshShaderPath":true}})";
    const std::string extra = R"({"width":1600,"height":900,"meshShaderPath":true})";
    const std::string plain = R"({"width":1600,"height":900})";
    EXPECT_FALSE(parses(typo));
    EXPECT_FALSE(parses(extra));
    EXPECT_TRUE(parses(plain));
}

#if ENGINE_USE_MS
TEST(meshConfig_p6_renderer_block_is_optional_strict_and_typed)
{
    const std::string enabled = R"({"width":1600,"height":900,"renderer":{"meshShaderPath":true}})";
    const std::string disabled = R"({"width":1600,"height":900,"renderer":{"meshShaderPath":false}})";
    const std::string empty = R"({"width":1600,"height":900,"renderer":{}})";
    const std::string innerTypo = R"({"width":1600,"height":900,"renderer":{"meshShaderPat":true}})";
    const std::string wrongType = R"({"width":1600,"height":900,"renderer":{"meshShaderPath":"on"}})";
    const std::string notAnObject = R"({"width":1600,"height":900,"renderer":5})";

    configJson config{};
    const bool enabledOk = readConfig(config, enabled);
    EXPECT_TRUE(enabledOk);
    EXPECT_TRUE(config.renderer.has_value() && config.renderer->meshShaderPath);

    configJson off{};
    const bool disabledOk = readConfig(off, disabled);
    EXPECT_TRUE(disabledOk);
    EXPECT_TRUE(off.renderer.has_value() && !off.renderer->meshShaderPath);

    configJson defaulted{};
    const bool emptyOk = readConfig(defaulted, empty);
    EXPECT_TRUE(emptyOk);
    EXPECT_TRUE(defaulted.renderer.has_value() && !defaulted.renderer->meshShaderPath);

    EXPECT_FALSE(parses(innerTypo));
    EXPECT_FALSE(parses(wrongType));
    EXPECT_FALSE(parses(notAnObject));
}

TEST(meshConfig_p4_present_renderer_block_is_written_back_and_absent_block_is_not_added)
{
    const std::string enabled = R"({"width":1600,"height":900,"renderer":{"meshShaderPath":true}})";
    configJson config{};
    const bool readOk = readConfig(config, enabled);
    EXPECT_TRUE(readOk);
    std::string written;
    const bool writeOk = writeConfig(config, written);
    EXPECT_TRUE(writeOk);
    EXPECT_EQ(written, enabled);

    configJson absent{};
    absent.width = 1600;
    absent.height = 900;
    std::string absentText;
    const bool absentOk = writeConfig(absent, absentText);
    EXPECT_TRUE(absentOk);
    EXPECT_TRUE(absentText.find("renderer") == std::string::npos);
}
#else
TEST(meshConfig_p6_vertex_only_build_refuses_a_renderer_block)
{
    const std::string enabled = R"({"width":1600,"height":900,"renderer":{"meshShaderPath":true}})";
    const std::string empty = R"({"width":1600,"height":900,"renderer":{}})";
    EXPECT_FALSE(parses(enabled));
    EXPECT_FALSE(parses(empty));
}
#endif // ENGINE_USE_MS

TEST(meshConfig_p3_write_read_write_is_idempotent_for_any_config)
{
    const auto property = [] {
        configJson config{};
        config.width = *rc::gen::arbitrary<uint>();
        config.height = *rc::gen::arbitrary<uint>();
#if ENGINE_USE_MS
        const int rendererState = *rc::gen::inRange(0, 3);
        if (rendererState == 1)
        {
            config.renderer = configRendererJson{ false };
        }
        if (rendererState == 2)
        {
            config.renderer = configRendererJson{ true };
        }
#endif // ENGINE_USE_MS
        std::string first;
        RC_ASSERT(writeConfig(config, first));
        configJson reread{};
        RC_ASSERT(readConfig(reread, first));
        RC_ASSERT(reread.width == config.width);
        RC_ASSERT(reread.height == config.height);
#if ENGINE_USE_MS
        RC_ASSERT(reread.renderer.has_value() == config.renderer.has_value());
        if (config.renderer.has_value())
        {
            RC_ASSERT(reread.renderer->meshShaderPath == config.renderer->meshShaderPath);
        }
#endif // ENGINE_USE_MS
        std::string second;
        RC_ASSERT(writeConfig(reread, second));
        RC_ASSERT(second == first);
    };
    EXPECT_PROPERTY("config write -> read -> write reproduces the same text and fields", property);
}
