#pragma once

#include <lod_builder.hpp>

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace meshrecon
{
	struct Options
	{
		std::filesystem::path input;
		std::filesystem::path outDir;
		LodBuildParams lod;
	};

	struct ReconResult
	{
		PreparedMesh mesh;
		LodChain chain;
		std::string objText;
		std::string infoText;
	};

	enum class MeshBakeFailure
	{
		None,
		Read,
		Build,
		Write
	};

	struct MeshBakeOutcome
	{
		MeshBakeFailure failure = MeshBakeFailure::None;
		std::string error;
		std::filesystem::path objPath;
		std::filesystem::path infoPath;
		ReconResult result;
	};

	bool parseArgs(const std::vector<std::string>& args, Options& out, std::string& error);
	std::filesystem::path objOutputPath(const Options& options);
	std::filesystem::path infoOutputPath(const Options& options);
	bool reconstructFromPlyText(std::string_view plyText, const LodBuildParams& params, ReconResult& out, std::string& error);
	MeshBakeOutcome bakeMesh(const Options& options);
}
