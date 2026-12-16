#include <mesh_recon_cli.hpp>

#include <algorithm>
#include <cctype>
#include <format>
#include <system_error>
#include <utility>

namespace meshrecon
{
	namespace
	{
		constexpr size_t MAX_NUMBER_DIGITS = 9;

		std::string lowerExtension(const std::filesystem::path& path)
		{
			std::string extension = path.extension().string();
			std::transform(extension.begin(), extension.end(), extension.begin(), [](const unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return extension;
		}

		bool parseWholeNumber(const std::string& token, uint32_t& value)
		{
			if (token.empty() || token.size() > MAX_NUMBER_DIGITS)
			{
				return false;
			}
			uint32_t parsed = 0;
			for (const char c : token)
			{
				if (c < '0' || c > '9')
				{
					return false;
				}
				parsed = parsed * 10u + static_cast<uint32_t>(c - '0');
			}
			value = parsed;
			return true;
		}

		bool buildReconstruction(PlyMesh ply, const LodBuildParams& params, ReconResult& out, std::string& error)
		{
			out = ReconResult{};
			error.clear();

			ReconResult result;
			if (!prepareMesh(std::move(ply), result.mesh, error))
			{
				return false;
			}

			const std::vector<ClusterVertex> vertices = toClusterVertices(result.mesh);
			const std::vector<uint32_t> indices = flattenTriangles(result.mesh.triangles);
			if (!buildLodChain(vertices, indices, params, result.chain, error))
			{
				return false;
			}

			ClusterDag dag;
			if (!buildClusterDag(vertices, result.chain, params, dag, error))
			{
				return false;
			}
			result.chain.dag = std::move(dag);

			computeClusterBoxes(vertices, result.chain);
			const std::string violation = validateLodChain(vertices, result.mesh.triangles.size(), params, result.chain);
			if (!violation.empty())
			{
				error = "LOD chain invalid: " + violation;
				return false;
			}

			if (!applyMeshletWindow(result.mesh, result.chain, error))
			{
				error = "meshlet window: " + error;
				return false;
			}

			result.objText = formatObj(result.mesh, collectLodTriangles(result.chain));
			result.infoText = formatInfo(result.chain, result.mesh.extentLength);
			out = std::move(result);
			return true;
		}

		bool ensureOutputDirectory(const std::filesystem::path& dir, std::string& error)
		{
			if (dir.empty())
			{
				return true;
			}
			std::error_code createError;
			std::filesystem::create_directories(dir, createError);
			if (createError)
			{
				error = std::format("cannot create directory '{}': {}", dir.string(), createError.message());
				return false;
			}
			return true;
		}
	}

	bool parseArgs(const std::vector<std::string>& args, Options& out, std::string& error)
	{
		out = Options{};
		error.clear();

		Options result;
		std::vector<std::string> positionals;
		bool outDirSeen = false;
		bool lodMaxSeen = false;
		bool clusterSizeSeen = false;

		for (size_t i = 0; i < args.size(); ++i)
		{
			const std::string& token = args[i];
			if (!token.starts_with("--"))
			{
				positionals.push_back(token);
				continue;
			}

			bool* seen = nullptr;
			if (token == "--out-dir")
			{
				seen = &outDirSeen;
			}
			else if (token == "--lod-max")
			{
				seen = &lodMaxSeen;
			}
			else if (token == "--cluster-size")
			{
				seen = &clusterSizeSeen;
			}
			else
			{
				error = std::format("unknown flag '{}'", token);
				return false;
			}

			if (*seen)
			{
				error = std::format("repeated flag {}", token);
				return false;
			}
			*seen = true;
			if (i + 1 >= args.size())
			{
				error = std::format("{} needs a value", token);
				return false;
			}
			++i;
			const std::string& value = args[i];

			if (token == "--out-dir")
			{
				if (value.empty())
				{
					error = "--out-dir needs a non-empty value";
					return false;
				}
				result.outDir = value;
			}
			else if (token == "--lod-max")
			{
				LodBuildParams probe = result.lod;
				std::string rangeError;
				if (!parseWholeNumber(value, probe.maxLods) || !validateLodBuildParams(probe, rangeError))
				{
					error = std::format("--lod-max value '{}' must be a whole number from 1 to {}", value, MAX_LOD_COUNT);
					return false;
				}
				result.lod = probe;
			}
			else
			{
				LodBuildParams probe = result.lod;
				std::string rangeError;
				if (!parseWholeNumber(value, probe.clusterTriangles) || !validateLodBuildParams(probe, rangeError))
				{
					error = std::format("--cluster-size value '{}' must be a multiple of {} from {} to {}", value, CLUSTER_TRIANGLE_MULTIPLE, MIN_CLUSTER_TRIANGLES, MAX_CLUSTER_TRIANGLES);
					return false;
				}
				result.lod = probe;
			}
		}

		if (positionals.empty())
		{
			error = "missing input .ply file";
			return false;
		}
		if (positionals.size() > 1)
		{
			error = "too many positional arguments";
			return false;
		}

		result.input = positionals[0];
		if (lowerExtension(result.input) != ".ply")
		{
			error = std::format("input '{}' must have the .ply extension", positionals[0]);
			return false;
		}

		if (!outDirSeen)
		{
			result.outDir = result.input.parent_path();
		}

		out = std::move(result);
		return true;
	}

	std::filesystem::path objOutputPath(const Options& options)
	{
		return options.outDir / (options.input.stem().string() + "_recon.obj");
	}

	std::filesystem::path infoOutputPath(const Options& options)
	{
		return options.outDir / (options.input.stem().string() + ".info");
	}

	bool reconstructFromPlyText(const std::string_view plyText, const LodBuildParams& params, ReconResult& out, std::string& error)
	{
		out = ReconResult{};
		error.clear();

		PlyMesh ply;
		if (!parsePly(plyText, ply, error))
		{
			return false;
		}
		return buildReconstruction(std::move(ply), params, out, error);
	}

	MeshBakeOutcome bakeMesh(const Options& options)
	{
		MeshBakeOutcome outcome;

		std::string plyText;
		if (!readTextFile(options.input, plyText, outcome.error))
		{
			outcome.failure = MeshBakeFailure::Read;
			return outcome;
		}

		PlyMesh ply;
		std::string parseError;
		if (!parsePly(plyText, ply, parseError))
		{
			outcome.failure = MeshBakeFailure::Read;
			outcome.error = std::format("cannot parse '{}': {}", options.input.string(), parseError);
			return outcome;
		}

		std::string buildError;
		if (!buildReconstruction(std::move(ply), options.lod, outcome.result, buildError))
		{
			outcome.failure = MeshBakeFailure::Build;
			outcome.error = "reconstruction failed: " + buildError;
			return outcome;
		}

		std::string writeError;
		if (!ensureOutputDirectory(options.outDir, writeError))
		{
			outcome.failure = MeshBakeFailure::Write;
			outcome.error = writeError;
			return outcome;
		}

		outcome.objPath = objOutputPath(options);
		outcome.infoPath = infoOutputPath(options);
		if (!writeTextFileAtomically(outcome.objPath, outcome.result.objText, writeError) || !writeTextFileAtomically(outcome.infoPath, outcome.result.infoText, writeError))
		{
			outcome.failure = MeshBakeFailure::Write;
			outcome.error = "write failed: " + writeError;
			return outcome;
		}
		return outcome;
	}
}
