#include "property_harness.hpp"

#include <baker_cli.hpp>
#include <mesh_recon_cli.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#define DISPATCH_FAIL(message) ::test::recordFailure(__FILE__, __LINE__, (message))

namespace
{
    std::atomic<uint64_t> g_dispatchTempSerial{ 0 };

    class dispatchTempDir
    {
    public:
        explicit dispatchTempDir(const std::string& tag)
        {
            std::error_code ec;
            const uint64_t stamp = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
            root = std::filesystem::temp_directory_path(ec) / std::format("renderer_baker_dispatch_test_{}_{}_{}", tag, stamp, g_dispatchTempSerial.fetch_add(1));
            std::filesystem::remove_all(root, ec);
            ready = std::filesystem::create_directories(root, ec) && !ec;
        }

        ~dispatchTempDir()
        {
            std::error_code ec;
            std::filesystem::remove_all(root, ec);
        }

        dispatchTempDir(const dispatchTempDir&) = delete;
        dispatchTempDir& operator=(const dispatchTempDir&) = delete;

        std::filesystem::path root;
        bool ready = false;
    };

    const std::filesystem::path REAL_DATA_ROOT = "data";

    struct SessionResult
    {
        int code = -1;
        std::string out;
        std::string err;
    };

    SessionResult runSession(const std::string& script)
    {
        std::istringstream in(script);
        std::ostringstream out;
        std::ostringstream err;
        SessionResult result;
        result.code = baker::runInteractive(in, out, err);
        result.out = out.str();
        result.err = err.str();
        return result;
    }

    SessionResult runMenuThroughRun(const std::string& script)
    {
        std::istringstream in(script);
        std::ostringstream out;
        std::ostringstream err;
        SessionResult result;
        result.code = baker::run({}, in, out, err);
        result.out = out.str();
        result.err = err.str();
        return result;
    }

    SessionResult runArgs(const std::vector<std::string>& args)
    {
        std::istringstream in;
        std::ostringstream out;
        std::ostringstream err;
        SessionResult result;
        result.code = baker::run(args, in, out, err);
        result.out = out.str();
        result.err = err.str();
        return result;
    }

    int codeOf(const baker::ExitCode code)
    {
        return static_cast<int>(code);
    }

    size_t countOf(const std::string& text, const std::string& needle)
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

    bool readText(const std::filesystem::path& path, std::string& out)
    {
        out.clear();
        std::ifstream in(path, std::ios::binary);
        if (!in.is_open())
        {
            return false;
        }
        out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        return true;
    }

    bool writeText(const std::filesystem::path& path, const std::string& text)
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out.is_open())
        {
            return false;
        }
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.close();
        return !out.fail();
    }

    bool sameFiles(const std::filesystem::path& a, const std::filesystem::path& b)
    {
        std::string x;
        std::string y;
        return readText(a, x) && readText(b, y) && !x.empty() && x == y;
    }

    std::string gridPlyText(const uint32_t columns, const uint32_t rows)
    {
        const uint32_t stride = columns + 1;
        std::string body;
        for (uint32_t r = 0; r <= rows; ++r)
        {
            for (uint32_t c = 0; c <= columns; ++c)
            {
                body += std::format("{} {} {}\n", c * 2, r * 2, (c * 7u + r * 13u) % 5u);
            }
        }
        for (uint32_t r = 0; r < rows; ++r)
        {
            for (uint32_t c = 0; c < columns; ++c)
            {
                const uint32_t a = r * stride + c;
                body += std::format("3 {} {} {}\n3 {} {} {}\n", a, a + 1, a + stride + 1, a, a + stride + 1, a + stride);
            }
        }
        return std::format("ply\nformat ascii 1.0\nelement vertex {}\nproperty float x\nproperty float y\nproperty float z\nelement face {}\nproperty list uchar int vertex_indices\nend_header\n", stride * (rows + 1), columns * rows * 2) + body;
    }

    bool copyRealLevel(const std::filesystem::path& root)
    {
        std::error_code ec;
        std::filesystem::create_directories(root / "asset" / "model", ec);
        std::filesystem::copy_file(REAL_DATA_ROOT / "level.json", root / "level.json", std::filesystem::copy_options::overwrite_existing, ec);
        if (ec)
        {
            return false;
        }
        for (const char* name : { "sphere.info", "bunny.info" })
        {
            std::filesystem::copy_file(REAL_DATA_ROOT / "asset" / "model" / name, root / "asset" / "model" / name, std::filesystem::copy_options::overwrite_existing, ec);
            if (ec)
            {
                return false;
            }
        }
        return true;
    }

    bool sameBvhOptions(const baker::Options& a, const baker::Options& b)
    {
        return a.input == b.input && a.output == b.output && a.threadCount == b.threadCount && a.foldMethod == b.foldMethod;
    }

    bool sameMeshOptions(const meshrecon::Options& a, const meshrecon::Options& b)
    {
        return a.input == b.input && a.outDir == b.outDir && a.lod.clusterTriangles == b.lod.clusterTriangles;
    }

    bool sameCommand(const baker::Command& a, const baker::Command& b)
    {
        return a.mode == b.mode && sameBvhOptions(a.bvh, b.bvh) && sameMeshOptions(a.mesh, b.mesh);
    }

    bool isDefaultCommand(const baker::Command& c)
    {
        return sameCommand(c, baker::Command{});
    }

    baker::Command dirtyCommand()
    {
        baker::Command c;
        c.mode = baker::Mode::Mesh;
        c.bvh.input = "dirty.json";
        c.bvh.threadCount = 9;
        c.mesh.input = "dirty.ply";
        c.mesh.lod.clusterTriangles = 8;
        return c;
    }

    std::vector<std::string> prefixed(const std::string& head, const std::vector<std::string>& rest)
    {
        std::vector<std::string> args = { head };
        args.insert(args.end(), rest.begin(), rest.end());
        return args;
    }

    std::string joinArgs(const std::vector<std::string>& args)
    {
        std::string joined;
        for (const std::string& token : args)
        {
            joined += "[" + token + "]";
        }
        return joined;
    }

    std::string lines(const std::vector<std::string>& answers)
    {
        std::string script;
        for (const std::string& answer : answers)
        {
            script += answer + "\n";
        }
        return script;
    }
}

TEST(bakerDispatch_fuzz_parse_command_rejects_bad_forms_and_resets_out)
{
    const std::vector<std::vector<std::string>> bad = {
        {},
        { "bvh" },
        { "mesh" },
        { "" },
        { "unknown" },
        { "BVH", "a.json" },
        { "Mesh", "a.ply" },
        { "a.ply" },
        { "mesh", "a.json" },
        { "bvh", "a.ply" },
        { "bvh", "mesh", "a.ply" },
        { "mesh", "bvh", "a.json" },
        { "mesh", "a.ply", "--threads", "2" },
        { "bvh", "a.json", "--lod-max", "3" },
        { "mesh", "a.ply", "b.ply" },
        { "bvh", "a.json", "b.sgh", "c.sgh" },
        { "--fold", "dp" },
        { "mesh", "a.ply", "--lod-max", "9" },
        { "bvh", "a.json", "--threads", "0" },
        { "a.json", "--threads", "257" },
        { "mesh", "--out-dir", "x" },
    };
    for (const std::vector<std::string>& args : bad)
    {
        baker::Command out = dirtyCommand();
        std::string error = "stale";
        if (baker::parseCommand(args, out, error))
        {
            DISPATCH_FAIL("parseCommand accepted " + joinArgs(args));
        }
        if (error.empty() || error == "stale")
        {
            DISPATCH_FAIL("parseCommand failed without its own error for " + joinArgs(args));
        }
        if (!isDefaultCommand(out))
        {
            DISPATCH_FAIL("parseCommand left a dirty Command for " + joinArgs(args));
        }
    }
}

TEST(bakerDispatch_invariant_parse_command_routes_bvh_mesh_and_legacy_forms)
{
    {
        baker::Command bvh = dirtyCommand();
        baker::Command legacy = dirtyCommand();
        std::string e1 = "stale";
        std::string e2 = "stale";
        EXPECT_TRUE(baker::parseCommand({ "bvh", "maps/a.json" }, bvh, e1));
        EXPECT_TRUE(baker::parseCommand({ "maps/a.json" }, legacy, e2));
        EXPECT_TRUE(e1.empty() && e2.empty());
        EXPECT_TRUE(bvh.mode == baker::Mode::Bvh);
        EXPECT_TRUE(sameCommand(bvh, legacy));
        baker::Options direct;
        std::string e3;
        EXPECT_TRUE(baker::parseArgs({ "maps/a.json" }, direct, e3));
        EXPECT_TRUE(sameBvhOptions(bvh.bvh, direct));
        EXPECT_TRUE(bvh.bvh.output == std::filesystem::path("maps/a.sgh"));
        EXPECT_TRUE(sameMeshOptions(bvh.mesh, meshrecon::Options{}));
    }
    {
        baker::Command mesh = dirtyCommand();
        std::string error = "stale";
        EXPECT_TRUE(baker::parseCommand({ "mesh", "dir/a.ply", "--cluster-size", "16", "--out-dir", "o" }, mesh, error));
        EXPECT_TRUE(error.empty());
        EXPECT_TRUE(mesh.mode == baker::Mode::Mesh);
        meshrecon::Options direct;
        std::string e2;
        EXPECT_TRUE(meshrecon::parseArgs({ "dir/a.ply", "--cluster-size", "16", "--out-dir", "o" }, direct, e2));
        EXPECT_TRUE(sameMeshOptions(mesh.mesh, direct));
        EXPECT_TRUE(sameBvhOptions(mesh.bvh, baker::Options{}));
    }
    for (const char* lods : { "0", "1", "3", "7", "8", "9" })
    {
        baker::Command out = dirtyCommand();
        std::string commandError = "stale";
        meshrecon::Options direct;
        std::string directError;
        EXPECT_FALSE(baker::parseCommand({ "mesh", "dir/a.ply", "--lod-max", lods, "--out-dir", "o" }, out, commandError));
        EXPECT_FALSE(meshrecon::parseArgs({ "dir/a.ply", "--lod-max", lods, "--out-dir", "o" }, direct, directError));
        EXPECT_FALSE(directError.empty());
        EXPECT_EQ(commandError, directError);
        EXPECT_TRUE(isDefaultCommand(out));
    }
    const std::vector<std::pair<std::vector<std::string>, baker::Mode>> routed = {
        { { "bvh.json" }, baker::Mode::Bvh },
        { { "mesh.json" }, baker::Mode::Bvh },
        { { "bvh", "bvh.json" }, baker::Mode::Bvh },
        { { "mesh", "mesh.ply" }, baker::Mode::Mesh },
        { { "mesh", "MESH.PLY" }, baker::Mode::Mesh },
        { { "--threads", "4", "a.json", "out.sgh" }, baker::Mode::Bvh },
        { { "a.json", "--fold", "dp" }, baker::Mode::Bvh },
        { { "bvh", "--fold", "dp", "a.json" }, baker::Mode::Bvh },
        { { "mesh", "--cluster-size", "8", "a.ply" }, baker::Mode::Mesh },
    };
    for (const auto& [args, mode] : routed)
    {
        baker::Command out = dirtyCommand();
        std::string error = "stale";
        if (!baker::parseCommand(args, out, error))
        {
            DISPATCH_FAIL("parseCommand rejected " + joinArgs(args) + ": " + error);
            continue;
        }
        if (out.mode != mode)
        {
            DISPATCH_FAIL("parseCommand picked the wrong mode for " + joinArgs(args));
        }
        baker::Command again;
        std::string againError;
        EXPECT_TRUE(baker::parseCommand(args, again, againError));
        EXPECT_TRUE(sameCommand(again, out));
    }
    {
        baker::Command out;
        std::string commandError;
        baker::Options direct;
        std::string directError;
        EXPECT_FALSE(baker::parseCommand({ "bvh", "a.json", "--threads", "0" }, out, commandError));
        EXPECT_FALSE(baker::parseArgs({ "a.json", "--threads", "0" }, direct, directError));
        EXPECT_EQ(commandError, directError);
        std::string legacyError;
        EXPECT_FALSE(baker::parseCommand({ "a.json", "--threads", "0" }, out, legacyError));
        EXPECT_EQ(legacyError, directError);
    }
    {
        baker::Command out;
        std::string commandError;
        meshrecon::Options direct;
        std::string directError;
        EXPECT_FALSE(baker::parseCommand({ "mesh", "a.ply", "--cluster-size", "30" }, out, commandError));
        EXPECT_FALSE(meshrecon::parseArgs({ "a.ply", "--cluster-size", "30" }, direct, directError));
        EXPECT_EQ(commandError, directError);
    }
}

TEST(bakerDispatch_roundtrip_property_parse_command_forwards_to_the_same_parsers)
{
    const auto property = [] {
        const std::vector<std::string> vocabulary = {
            "a.json", "B.JSON", "a.ply", "B.PLY", "out.sgh", "x.obj", "bvh", "mesh", "--threads", "--fold", "--out-dir", "--lod-max", "--cluster-size",
            "--", "0", "1", "3", "4", "8", "9", "64", "257", "dp", "greedy", "", "dir", "dir/c.ply", "dir/c.json"
        };
        const int count = *rc::gen::inRange(0, 8);
        std::vector<std::string> args;
        for (int i = 0; i < count; ++i)
        {
            args.push_back(vocabulary[static_cast<size_t>(*rc::gen::inRange(0, static_cast<int>(vocabulary.size())))]);
        }

        baker::Options bvhDirect;
        std::string bvhDirectError;
        const bool bvhOk = baker::parseArgs(args, bvhDirect, bvhDirectError);
        baker::Command bvhCommand = dirtyCommand();
        std::string bvhCommandError = "stale";
        RC_ASSERT(baker::parseCommand(prefixed("bvh", args), bvhCommand, bvhCommandError) == bvhOk);
        RC_ASSERT(bvhCommandError == bvhDirectError);
        if (bvhOk)
        {
            RC_ASSERT(bvhCommand.mode == baker::Mode::Bvh);
            RC_ASSERT(sameBvhOptions(bvhCommand.bvh, bvhDirect));
            RC_ASSERT(sameMeshOptions(bvhCommand.mesh, meshrecon::Options{}));
        }
        else
        {
            RC_ASSERT(isDefaultCommand(bvhCommand));
        }

        meshrecon::Options meshDirect;
        std::string meshDirectError;
        const bool meshOk = meshrecon::parseArgs(args, meshDirect, meshDirectError);
        baker::Command meshCommand = dirtyCommand();
        std::string meshCommandError = "stale";
        RC_ASSERT(baker::parseCommand(prefixed("mesh", args), meshCommand, meshCommandError) == meshOk);
        RC_ASSERT(meshCommandError == meshDirectError);
        if (meshOk)
        {
            RC_ASSERT(meshCommand.mode == baker::Mode::Mesh);
            RC_ASSERT(sameMeshOptions(meshCommand.mesh, meshDirect));
            RC_ASSERT(sameBvhOptions(meshCommand.bvh, baker::Options{}));
        }
        else
        {
            RC_ASSERT(isDefaultCommand(meshCommand));
        }

        if (!args.empty() && args[0] != "bvh" && args[0] != "mesh")
        {
            baker::Command legacy = dirtyCommand();
            std::string legacyError = "stale";
            RC_ASSERT(baker::parseCommand(args, legacy, legacyError) == bvhOk);
            RC_ASSERT(legacyError == bvhDirectError);
            if (bvhOk)
            {
                RC_ASSERT(sameCommand(legacy, bvhCommand));
            }
        }
    };
    EXPECT_PROPERTY("parseCommand: 'bvh' + args and the legacy form equal baker::parseArgs(args); 'mesh' + args equals meshrecon::parseArgs(args); failures reset the Command", property);
}

TEST(bakerDispatch_fuzz_run_usage_and_missing_inputs_write_nothing)
{
    dispatchTempDir dir("run_usage");
    if (!dir.ready)
    {
        DISPATCH_FAIL("cannot create a temp directory");
        return;
    }
    const std::vector<std::vector<std::string>> usage = {
        { "bvh" },
        { "mesh" },
        { "bogus" },
        { "" },
        { "BVH", (dir.root / "a.json").string() },
        { "mesh", "--lod-max", "9", (dir.root / "a.ply").string() },
        { "mesh", (dir.root / "a.json").string() },
        { (dir.root / "a.ply").string() },
    };
    for (const std::vector<std::string>& args : usage)
    {
        const SessionResult r = runArgs(args);
        if (r.code != codeOf(baker::ExitCode::Usage))
        {
            DISPATCH_FAIL(std::format("run {} returned {} instead of Usage", joinArgs(args), r.code));
        }
        if (r.err.empty())
        {
            DISPATCH_FAIL("run printed no error for " + joinArgs(args));
        }
        if (!r.out.empty())
        {
            DISPATCH_FAIL("run printed to out for a usage error " + joinArgs(args));
        }
    }
    {
        const SessionResult r = runArgs({});
        EXPECT_EQ(r.code, codeOf(baker::ExitCode::Usage));
    }
    EXPECT_EQ(runArgs({ "mesh", (dir.root / "missing.ply").string() }).code, codeOf(baker::ExitCode::Read));
    EXPECT_EQ(runArgs({ "mesh", (dir.root / "missing.ply").string(), "--out-dir", (dir.root / "never").string() }).code, codeOf(baker::ExitCode::Read));
    EXPECT_EQ(runArgs({ "bvh", (dir.root / "missing.json").string() }).code, codeOf(baker::ExitCode::Bake));
    EXPECT_EQ(runArgs({ (dir.root / "missing.json").string() }).code, codeOf(baker::ExitCode::Bake));
    EXPECT_FALSE(std::filesystem::exists(dir.root / "never"));
    EXPECT_FALSE(std::filesystem::exists(dir.root / "missing.sgh"));
    EXPECT_FALSE(std::filesystem::exists(dir.root / "missing_recon.obj"));
    std::error_code ec;
    EXPECT_TRUE(std::filesystem::is_empty(dir.root, ec));
}

TEST(bakerDispatch_invariant_menu_quit_end_of_input_and_unknown_choice)
{
    for (const char* quit : { "0\n", "q\n", "Q\n", "  0 \r\n", "\"0\"\n", "0" })
    {
        const SessionResult r = runSession(quit);
        if (r.code != codeOf(baker::ExitCode::Ok))
        {
            DISPATCH_FAIL(std::format("quit script '{}' returned {}", quit, r.code));
        }
        EXPECT_TRUE(r.err.empty());
        EXPECT_EQ(countOf(r.out, "Select:"), size_t{ 1 });
    }
    {
        const SessionResult r = runSession("");
        EXPECT_EQ(r.code, codeOf(baker::ExitCode::Usage));
        EXPECT_EQ(countOf(r.out, "Select:"), size_t{ 1 });
    }
    {
        const SessionResult r = runSession("7\n0\n");
        EXPECT_EQ(r.code, codeOf(baker::ExitCode::Ok));
        EXPECT_EQ(countOf(r.out, "unknown choice"), size_t{ 1 });
        EXPECT_EQ(countOf(r.out, "Select:"), size_t{ 2 });
    }
    {
        const SessionResult r = runSession("7\n8\nabc\n00\n 3 \n0\n");
        EXPECT_EQ(r.code, codeOf(baker::ExitCode::Ok));
        EXPECT_EQ(countOf(r.out, "unknown choice"), size_t{ 5 });
        EXPECT_EQ(countOf(r.out, "Select:"), size_t{ 6 });
    }
    for (const char* noQuit : { "7\n", "\n", "\n\n\n", "abc" })
    {
        const SessionResult r = runSession(noQuit);
        if (r.code != codeOf(baker::ExitCode::Usage))
        {
            DISPATCH_FAIL(std::format("script without quit '{}' returned {} instead of Usage", noQuit, r.code));
        }
    }
    for (const char* script : { "", "0\n", "7\n0\n", "7\n" })
    {
        const SessionResult direct = runSession(script);
        const SessionResult viaRun = runMenuThroughRun(script);
        EXPECT_EQ(direct.code, viaRun.code);
        EXPECT_EQ(direct.out, viaRun.out);
        EXPECT_EQ(direct.err, viaRun.err);
    }
}

TEST(bakerDispatch_fuzz_menu_end_of_input_at_every_prompt_runs_no_job)
{
    dispatchTempDir dir("menu_eof");
    if (!dir.ready || !writeText(dir.root / "grid.ply", gridPlyText(4, 4)))
    {
        DISPATCH_FAIL("cannot prepare the temp grid");
        return;
    }
    const std::string ply = (dir.root / "grid.ply").string();
    const std::string outDir = (dir.root / "out").string();
    const std::vector<std::string> meshAnswers = { "2", ply, outDir, "8" };
    for (size_t k = 1; k < meshAnswers.size(); ++k)
    {
        const std::vector<std::string> prefix(meshAnswers.begin(), meshAnswers.begin() + static_cast<std::ptrdiff_t>(k));
        const SessionResult r = runSession(lines(prefix));
        if (r.code != codeOf(baker::ExitCode::Usage))
        {
            DISPATCH_FAIL(std::format("mesh menu cut after {} answers returned {}", k, r.code));
        }
    }
    {
        const SessionResult r = runSession("2\n" + ply);
        EXPECT_EQ(r.code, codeOf(baker::ExitCode::Usage));
    }
    EXPECT_FALSE(std::filesystem::exists(dir.root / "out"));
    EXPECT_FALSE(std::filesystem::exists(dir.root / "grid_recon.obj"));

    const std::string level = (dir.root / "level.json").string();
    const std::string sgh = (dir.root / "menu.sgh").string();
    const std::vector<std::string> bvhAnswers = { "1", level, sgh, "2", "dp" };
    for (size_t k = 1; k < bvhAnswers.size(); ++k)
    {
        const std::vector<std::string> prefix(bvhAnswers.begin(), bvhAnswers.begin() + static_cast<std::ptrdiff_t>(k));
        const SessionResult r = runSession(lines(prefix));
        if (r.code != codeOf(baker::ExitCode::Usage))
        {
            DISPATCH_FAIL(std::format("bvh menu cut after {} answers returned {}", k, r.code));
        }
        if (!r.err.empty())
        {
            DISPATCH_FAIL(std::format("bvh menu cut after {} answers ran a job or printed an error", k));
        }
    }
    EXPECT_FALSE(std::filesystem::exists(dir.root / "menu.sgh"));
}

TEST(bakerDispatch_invariant_menu_blank_required_path_cancels_back_to_the_menu)
{
    for (const char* script : { "2\n\n0\n", "1\n\n0\n", "2\n   \n0\n", "1\n\t\n0\n", "2\n\"\"\n0\n", "1\n  \"\"  \r\n0\n" })
    {
        const SessionResult r = runSession(script);
        if (r.code != codeOf(baker::ExitCode::Ok))
        {
            DISPATCH_FAIL(std::format("cancel script returned {}", r.code));
        }
        EXPECT_TRUE(r.err.empty());
        EXPECT_EQ(countOf(r.out, "Select:"), size_t{ 2 });
    }
    EXPECT_EQ(runSession("2\n\n").code, codeOf(baker::ExitCode::Usage));
    EXPECT_EQ(runSession("1\n\n").code, codeOf(baker::ExitCode::Usage));
}

TEST(bakerDispatch_roundtrip_menu_mesh_job_writes_the_same_bytes_as_the_command_line)
{
    dispatchTempDir dir("menu_mesh");
    if (!dir.ready)
    {
        DISPATCH_FAIL("cannot create a temp directory");
        return;
    }
    const std::string plyText = gridPlyText(6, 5);
    std::error_code ec;
    for (const char* sub : { "menu", "cli", "with space", "cli2" })
    {
        std::filesystem::create_directories(dir.root / sub, ec);
        EXPECT_TRUE(writeText(dir.root / sub / "grid.ply", plyText));
    }

    {
        const SessionResult menu = runSession(lines({ "2", (dir.root / "menu" / "grid.ply").string(), "", "", "0" }));
        EXPECT_EQ(menu.code, codeOf(baker::ExitCode::Ok));
        EXPECT_TRUE(menu.err.empty());
        const SessionResult cli = runArgs({ "mesh", (dir.root / "cli" / "grid.ply").string() });
        EXPECT_EQ(cli.code, codeOf(baker::ExitCode::Ok));
        EXPECT_TRUE(sameFiles(dir.root / "menu" / "grid_recon.obj", dir.root / "cli" / "grid_recon.obj"));
        EXPECT_TRUE(sameFiles(dir.root / "menu" / "grid.info", dir.root / "cli" / "grid.info"));
        EXPECT_EQ(countOf(menu.out, "Select:"), size_t{ 2 });
    }
    {
        const std::filesystem::path quotedInput = dir.root / "with space" / "grid.ply";
        const std::filesystem::path menuOut = dir.root / "menu out dir";
        const std::string script = "2\r\n  \"" + quotedInput.string() + "\"  \r\n\"" + menuOut.string() + "\"\r\n 8 \r\n0\r\n";
        const SessionResult menu = runSession(script);
        EXPECT_EQ(menu.code, codeOf(baker::ExitCode::Ok));
        if (!menu.err.empty())
        {
            DISPATCH_FAIL("quoted-path menu job failed: " + menu.err);
        }
        const std::filesystem::path cliOut = dir.root / "cli out dir";
        const SessionResult cli = runArgs({ "mesh", (dir.root / "cli2" / "grid.ply").string(), "--out-dir", cliOut.string(), "--cluster-size", "8" });
        EXPECT_EQ(cli.code, codeOf(baker::ExitCode::Ok));
        EXPECT_TRUE(sameFiles(menuOut / "grid_recon.obj", cliOut / "grid_recon.obj"));
        EXPECT_TRUE(sameFiles(menuOut / "grid.info", cliOut / "grid.info"));
        std::string info;
        EXPECT_TRUE(readText(menuOut / "grid.info", info));
        EXPECT_TRUE(info.starts_with("("));
        EXPECT_TRUE(info.find("Number of LODs") == std::string::npos && info.find("cluster Infos by LOD") == std::string::npos);
        EXPECT_EQ(countOf(menu.out, "Select:"), size_t{ 2 });
        EXPECT_FALSE(std::filesystem::exists(dir.root / "with space" / "grid_recon.obj"));
    }
}

TEST(bakerDispatch_invariant_menu_invalid_answer_prints_the_parser_error_and_returns_to_the_menu)
{
    dispatchTempDir dir("menu_invalid");
    if (!dir.ready || !writeText(dir.root / "grid.ply", gridPlyText(3, 3)))
    {
        DISPATCH_FAIL("cannot prepare the temp grid");
        return;
    }
    const std::string ply = (dir.root / "grid.ply").string();
    const std::string level = (dir.root / "level.json").string();

    struct InvalidCase
    {
        std::vector<std::string> answers;
        std::vector<std::string> equivalentArgs;
        bool mesh = true;
    };
    const std::vector<InvalidCase> cases = {
        { { "2", ply, "", "30" }, { ply, "--cluster-size", "30" }, true },
        { { "2", ply, "", "0" }, { ply, "--cluster-size", "0" }, true },
        { { "2", ply, "", "3" }, { ply, "--cluster-size", "3" }, true },
        { { "2", ply, "", "x3" }, { ply, "--cluster-size", "x3" }, true },
        { { "2", ply, "", "68" }, { ply, "--cluster-size", "68" }, true },
        { { "2", (dir.root / "grid.obj").string(), "", "" }, { (dir.root / "grid.obj").string() }, true },
        { { "1", level, "", "0", "" }, { level, "--threads", "0" }, false },
        { { "1", level, "", "", "fast" }, { level, "--fold", "fast" }, false },
        { { "1", level, (dir.root / "out.txt").string(), "", "" }, { level, (dir.root / "out.txt").string() }, false },
        { { "1", (dir.root / "level.txt").string(), "", "", "" }, { (dir.root / "level.txt").string() }, false },
    };
    for (const InvalidCase& invalid : cases)
    {
        std::string expectedError;
        if (invalid.mesh)
        {
            meshrecon::Options ignored;
            EXPECT_FALSE(meshrecon::parseArgs(invalid.equivalentArgs, ignored, expectedError));
        }
        else
        {
            baker::Options ignored;
            EXPECT_FALSE(baker::parseArgs(invalid.equivalentArgs, ignored, expectedError));
        }
        std::vector<std::string> answers = invalid.answers;
        answers.push_back("0");
        const SessionResult r = runSession(lines(answers));
        const std::string label = joinArgs(invalid.answers);
        if (r.code != codeOf(baker::ExitCode::Ok))
        {
            DISPATCH_FAIL(std::format("invalid answers {} then quit returned {} (no job ran, expected Ok)", label, r.code));
        }
        if (expectedError.empty() || r.err.find(expectedError) == std::string::npos)
        {
            DISPATCH_FAIL("the menu did not print the parser's own error for " + label + "; err was: " + r.err);
        }
        if (countOf(r.out, "Select:") != 2)
        {
            DISPATCH_FAIL("the menu was not shown again after the invalid answers " + label);
        }
        const SessionResult eof = runSession(lines(invalid.answers));
        if (eof.code != codeOf(baker::ExitCode::Usage))
        {
            DISPATCH_FAIL(std::format("invalid answers {} then end of input returned {} instead of Usage", label, eof.code));
        }
    }
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(dir.root, ec))
    {
        if (entry.path().filename() != "grid.ply")
        {
            DISPATCH_FAIL("an invalid menu answer still wrote " + entry.path().string());
        }
    }
}

TEST(bakerDispatch_invariant_menu_session_returns_the_last_job_code)
{
    dispatchTempDir dir("menu_last");
    if (!dir.ready || !writeText(dir.root / "good.ply", gridPlyText(3, 2)))
    {
        DISPATCH_FAIL("cannot prepare the temp grid");
        return;
    }
    const std::string noFacesPly = "ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\nproperty float y\nproperty float z\nelement face 0\nproperty list uchar int vertex_indices\nend_header\n0 0 0\n1 0 0\n0 1 0\n";
    EXPECT_TRUE(writeText(dir.root / "nofaces.ply", noFacesPly));
    const std::string good = (dir.root / "good.ply").string();
    const std::string missing = (dir.root / "missing.ply").string();
    const std::string noFaces = (dir.root / "nofaces.ply").string();
    const std::string missingLevel = (dir.root / "missing.json").string();

    const auto meshJob = [](const std::string& path) {
        return std::vector<std::string>{ "2", path, "", "" };
    };
    const auto script = [](const std::vector<std::vector<std::string>>& jobs, const bool quit) {
        std::vector<std::string> answers;
        for (const std::vector<std::string>& job : jobs)
        {
            answers.insert(answers.end(), job.begin(), job.end());
        }
        if (quit)
        {
            answers.push_back("0");
        }
        return lines(answers);
    };

    struct SessionCase
    {
        std::string label;
        std::string text;
        baker::ExitCode expected;
    };
    const std::vector<SessionCase> cases = {
        { "missing then quit", script({ meshJob(missing) }, true), baker::ExitCode::Read },
        { "missing then end of input", script({ meshJob(missing) }, false), baker::ExitCode::Read },
        { "missing then good", script({ meshJob(missing), meshJob(good) }, true), baker::ExitCode::Ok },
        { "good then missing", script({ meshJob(good), meshJob(missing) }, true), baker::ExitCode::Read },
        { "good then no faces, end of input", script({ meshJob(good), meshJob(noFaces) }, false), baker::ExitCode::Bake },
        { "missing then cancelled", script({ meshJob(missing), { "2", "" } }, true), baker::ExitCode::Read },
        { "missing then invalid answer", script({ meshJob(missing), { "2", good, "", "9" } }, true), baker::ExitCode::Read },
        { "missing then unknown choice", script({ meshJob(missing), { "7" } }, true), baker::ExitCode::Read },
        { "missing level", script({ { "1", missingLevel, "", "", "" } }, true), baker::ExitCode::Bake },
        { "missing level then good mesh", script({ { "1", missingLevel, "", "", "" }, meshJob(good) }, false), baker::ExitCode::Ok },
        { "good mesh then missing level", script({ meshJob(good), { "1", missingLevel, "", "", "" } }, true), baker::ExitCode::Bake },
    };
    for (const SessionCase& session : cases)
    {
        const SessionResult r = runSession(session.text);
        if (r.code != codeOf(session.expected))
        {
            DISPATCH_FAIL(std::format("session '{}' returned {} instead of {}", session.label, r.code, codeOf(session.expected)));
        }
        const SessionResult viaRun = runMenuThroughRun(session.text);
        if (viaRun.code != r.code)
        {
            DISPATCH_FAIL(std::format("session '{}' differs between run({{}}) and runInteractive", session.label));
        }
    }
    EXPECT_FALSE(std::filesystem::exists(dir.root / "missing_recon.obj"));
    EXPECT_FALSE(std::filesystem::exists(dir.root / "nofaces_recon.obj"));
    EXPECT_TRUE(std::filesystem::exists(dir.root / "good_recon.obj"));
}

TEST(bakerDispatch_roundtrip_menu_bvh_job_matches_bvh_and_legacy_command_lines)
{
    dispatchTempDir dir("menu_bvh");
    if (!dir.ready || !copyRealLevel(dir.root))
    {
        DISPATCH_FAIL("cannot copy data/level.json and the model info files (run Tests.exe from Game)");
        return;
    }
    const std::filesystem::path level = dir.root / "level.json";

    const SessionResult menu = runSession(lines({ "1", level.string(), "", "", "", "0" }));
    EXPECT_EQ(menu.code, codeOf(baker::ExitCode::Ok));
    if (!menu.err.empty())
    {
        DISPATCH_FAIL("menu BVH job printed an error: " + menu.err);
    }
    const std::filesystem::path menuDefault = dir.root / "level.sgh";
    EXPECT_TRUE(std::filesystem::exists(menuDefault));

    const SessionResult bvh = runArgs({ "bvh", level.string(), (dir.root / "bvh.sgh").string() });
    const SessionResult legacy = runArgs({ level.string(), (dir.root / "legacy.sgh").string() });
    EXPECT_EQ(bvh.code, codeOf(baker::ExitCode::Ok));
    EXPECT_EQ(legacy.code, codeOf(baker::ExitCode::Ok));
    EXPECT_TRUE(sameFiles(menuDefault, dir.root / "bvh.sgh"));
    EXPECT_TRUE(sameFiles(dir.root / "bvh.sgh", dir.root / "legacy.sgh"));

    const SessionResult menuDp = runSession(lines({ "1", "\"" + level.string() + "\"", (dir.root / "menu_dp.sgh").string(), "2", "dp", "0" }));
    EXPECT_EQ(menuDp.code, codeOf(baker::ExitCode::Ok));
    const SessionResult cliDp = runArgs({ "bvh", level.string(), (dir.root / "cli_dp.sgh").string(), "--threads", "2", "--fold", "dp" });
    EXPECT_EQ(cliDp.code, codeOf(baker::ExitCode::Ok));
    EXPECT_TRUE(sameFiles(dir.root / "menu_dp.sgh", dir.root / "cli_dp.sgh"));

    baker::Options options;
    std::string error;
    EXPECT_TRUE(baker::parseArgs({ level.string() }, options, error));
    const baker::BakeOutcome outcome = baker::bakeLevel(options);
    EXPECT_TRUE(outcome.ok);
    EXPECT_TRUE(outcome.skippedEntities <= outcome.entityCount);
    EXPECT_EQ(static_cast<size_t>(outcome.stats.instanceCount) + outcome.skippedEntities, outcome.entityCount);
}

TEST(bakerDispatch_fuzz_property_random_menu_scripts_terminate_and_write_nothing)
{
    std::error_code ec;
    const std::filesystem::path nowhere = std::filesystem::temp_directory_path(ec) / std::format("renderer_baker_dispatch_nowhere_{}", static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto property = [&nowhere] {
        const std::vector<std::string> vocabulary = {
            "0", "1", "2", "q", "", "  ", "\"\"", "\"", "7", "abc", "9", "30", "dp", "greedy", "fast", "3", "8", "--lod-max", "--threads",
            (nowhere / "m.ply").string(), "\"" + (nowhere / "M.PLY").string() + "\"", (nowhere / "l.json").string(), (nowhere / "o").string(),
            (nowhere / "x.sgh").string(), (nowhere / "x.obj").string()
        };
        const int count = *rc::gen::inRange(0, 16);
        std::string script;
        for (int i = 0; i < count; ++i)
        {
            if (*rc::gen::inRange(0, 3) != 0)
            {
                script += vocabulary[static_cast<size_t>(*rc::gen::inRange(1, static_cast<int>(vocabulary.size())))];
            }
            else
            {
                script += vocabulary[0];
            }
            script += *rc::gen::arbitrary<bool>() ? "\n" : "\r\n";
        }
        const SessionResult r = runSession(script);
        RC_ASSERT(r.code == codeOf(baker::ExitCode::Ok) || r.code == codeOf(baker::ExitCode::Usage) || r.code == codeOf(baker::ExitCode::Bake) || r.code == codeOf(baker::ExitCode::Read));
        RC_ASSERT(countOf(r.out, "Select:") <= static_cast<size_t>(count) + 1);
        RC_ASSERT(countOf(r.out, "Select:") >= 1);
        std::error_code existsError;
        RC_ASSERT(!std::filesystem::exists(nowhere, existsError));
        const SessionResult again = runSession(script);
        RC_ASSERT(again.code == r.code);
        RC_ASSERT(again.out == r.out);
    };
    EXPECT_PROPERTY("runInteractive ends on any scripted input (end of input or quit), returns Ok/Usage/Bake/Read when every path is missing, never writes, and is repeatable", property);
    std::filesystem::remove_all(nowhere, ec);
}
