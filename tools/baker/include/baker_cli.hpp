#pragma once

#include <mesh_recon_cli.hpp>
#include <sgh_bake.hpp>
#include <world/sgh_runtime.hpp>

#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <string>
#include <vector>

namespace baker
{
	constexpr uint32_t MAX_THREADS = 256;

	struct Options
	{
		std::filesystem::path input;
		std::filesystem::path output;
		uint32_t threadCount = 0;
		sgh::FoldMethod foldMethod = sgh::FoldMethod::LargestArea;
	};

	struct BakeOutcome
	{
		bool ok = false;
		std::string error;
		std::vector<uint8_t> bytes;
		uint64_t contentHash = 0;
		sgh::BuildStats stats;
		size_t entityCount = 0;
		size_t skippedEntities = 0;
	};

	enum class ExitCode : int
	{
		Ok = 0,
		Usage = 1,
		Bake = 2,
		Write = 3,
		Read = 4,
		Internal = 5
	};

	enum class Mode
	{
		Bvh,
		Mesh
	};

	struct Command
	{
		Mode mode = Mode::Bvh;
		Options bvh;
		meshrecon::Options mesh;
	};

	bool parseArgs(const std::vector<std::string>& args, Options& out, std::string& error);
	std::filesystem::path defaultOutputPath(const std::filesystem::path& input);
	std::vector<sgh::InstanceIn> instancesFromBounds(const std::vector<sgh::WorldBounds>& scene);
	BakeOutcome bakeLevel(const Options& options);
	bool writeFileAtomically(const std::filesystem::path& path, const std::vector<uint8_t>& bytes, std::string& error);
	bool parseCommand(const std::vector<std::string>& args, Command& out, std::string& error);
	int runBvh(const Options& options, std::ostream& out, std::ostream& err);
	int runMesh(const meshrecon::Options& options, std::ostream& out, std::ostream& err);
	int runInteractive(std::istream& in, std::ostream& out, std::ostream& err);
	int run(const std::vector<std::string>& args, std::istream& in, std::ostream& out, std::ostream& err);
}
