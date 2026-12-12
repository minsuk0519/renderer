#include <baker_cli.hpp>
#include <world/scene_bounds.hpp>
#include <world/world_load.hpp>
#include <system/logger.hpp>

#include <algorithm>
#include <cctype>
#include <format>
#include <exception>
#include <fstream>
#include <istream>
#include <iterator>
#include <ostream>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

namespace
{
	constexpr const char* USAGE =
		"usage: Baker.exe\n"
		"       Baker.exe bvh <level.json> [<out.sgh>] [--threads N] [--fold greedy|dp]\n"
		"       Baker.exe mesh <input.ply> [--out-dir DIR] [--lod-max 1-8] [--cluster-size 4-64, multiple of 4]\n"
		"       Baker.exe <level.json> [<out.sgh>] [--threads N] [--fold greedy|dp]";
	constexpr const char* MENU =
		"Baker\n"
		"  1. Build BVH  (level .json -> .sgh)\n"
		"  2. Build mesh (.ply -> <name>_recon.obj + <name>.info)\n"
		"  0. Quit\n";
	constexpr size_t MAX_THREAD_DIGITS = 9;

	std::string lowerExtension(const std::filesystem::path& path)
	{
		std::string extension = path.extension().string();
		std::transform(extension.begin(), extension.end(), extension.begin(), [](const unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return extension;
	}

	bool parseThreadCount(const std::string& token, uint32_t& value)
	{
		if (token.empty() || token.size() > MAX_THREAD_DIGITS)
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
		if (parsed < 1 || parsed > baker::MAX_THREADS)
		{
			return false;
		}
		value = parsed;
		return true;
	}

	bool parseFoldMethod(const std::string& token, sgh::FoldMethod& method)
	{
		if (token == "greedy")
		{
			method = sgh::FoldMethod::LargestArea;
			return true;
		}
		if (token == "dp")
		{
			method = sgh::FoldMethod::CostDp;
			return true;
		}
		return false;
	}

	bool keysStrictlyIncrease(const std::vector<sgh::InstanceIn>& instances)
	{
		for (size_t i = 1; i < instances.size(); ++i)
		{
			if (instances[i - 1].key >= instances[i].key)
			{
				return false;
			}
		}
		return true;
	}

	int exitCodeValue(const baker::ExitCode code)
	{
		return static_cast<int>(code);
	}

	enum class AnswerResult
	{
		Collected,
		Cancelled,
		EndOfInput
	};

	bool isBlankChar(const char c)
	{
		return c == ' ' || c == '\t' || c == '\r' || c == '\n';
	}

	std::string trimAnswer(std::string_view text)
	{
		size_t begin = 0;
		size_t end = text.size();
		while (begin < end && isBlankChar(text[begin]))
		{
			++begin;
		}
		while (end > begin && isBlankChar(text[end - 1]))
		{
			--end;
		}
		text = text.substr(begin, end - begin);
		if (text.size() >= 2 && text.front() == '"' && text.back() == '"')
		{
			text = text.substr(1, text.size() - 2);
		}
		return std::string(text);
	}

	bool readAnswer(std::istream& in, std::ostream& out, const std::string_view prompt, std::string& answer)
	{
		out << prompt << std::flush;
		std::string line;
		if (!std::getline(in, line))
		{
			answer.clear();
			return false;
		}
		answer = trimAnswer(line);
		return true;
	}

	AnswerResult collectOptionalFlag(std::istream& in, std::ostream& out, const std::string_view prompt, const char* const flag, std::vector<std::string>& tokens)
	{
		std::string answer;
		if (!readAnswer(in, out, prompt, answer))
		{
			return AnswerResult::EndOfInput;
		}
		if (!answer.empty())
		{
			tokens.emplace_back(flag);
			tokens.push_back(answer);
		}
		return AnswerResult::Collected;
	}

	AnswerResult collectBvhTokens(std::istream& in, std::ostream& out, std::vector<std::string>& tokens)
	{
		tokens.assign(1, "bvh");

		std::string level;
		if (!readAnswer(in, out, "Level .json path: ", level))
		{
			return AnswerResult::EndOfInput;
		}
		if (level.empty())
		{
			return AnswerResult::Cancelled;
		}
		tokens.push_back(level);

		std::string output;
		const std::string defaultOutput = baker::defaultOutputPath(level).string();
		if (!readAnswer(in, out, std::format("Output .sgh path [{}]: ", defaultOutput), output))
		{
			return AnswerResult::EndOfInput;
		}
		if (!output.empty())
		{
			tokens.push_back(output);
		}

		if (collectOptionalFlag(in, out, "Threads [auto]: ", "--threads", tokens) == AnswerResult::EndOfInput)
		{
			return AnswerResult::EndOfInput;
		}
		return collectOptionalFlag(in, out, "Fold method greedy|dp [greedy]: ", "--fold", tokens);
	}

	AnswerResult collectMeshTokens(std::istream& in, std::ostream& out, std::vector<std::string>& tokens)
	{
		tokens.assign(1, "mesh");

		std::string input;
		if (!readAnswer(in, out, "Mesh .ply path: ", input))
		{
			return AnswerResult::EndOfInput;
		}
		if (input.empty())
		{
			return AnswerResult::Cancelled;
		}
		tokens.push_back(input);

		std::string defaultDirectory = std::filesystem::path(input).parent_path().string();
		if (defaultDirectory.empty())
		{
			defaultDirectory = ".";
		}
		if (collectOptionalFlag(in, out, std::format("Output directory [{}]: ", defaultDirectory), "--out-dir", tokens) == AnswerResult::EndOfInput)
		{
			return AnswerResult::EndOfInput;
		}
		if (collectOptionalFlag(in, out, std::format("LOD max 1-8 [{}]: ", meshrecon::DEFAULT_LOD_MAX), "--lod-max", tokens) == AnswerResult::EndOfInput)
		{
			return AnswerResult::EndOfInput;
		}
		return collectOptionalFlag(in, out, std::format("Cluster size 4-64, multiple of 4 [{}]: ", meshrecon::DEFAULT_CLUSTER_TRIANGLES), "--cluster-size", tokens);
	}

	baker::ExitCode exitCodeForMeshFailure(const meshrecon::MeshBakeFailure failure)
	{
		if (failure == meshrecon::MeshBakeFailure::Read)
		{
			return baker::ExitCode::Read;
		}
		if (failure == meshrecon::MeshBakeFailure::Write)
		{
			return baker::ExitCode::Write;
		}
		return baker::ExitCode::Bake;
	}
}

bool baker::parseArgs(const std::vector<std::string>& args, Options& out, std::string& error)
{
	out = Options{};
	error.clear();

	Options result;
	std::vector<std::string> positionals;
	bool threadsSeen = false;
	bool foldSeen = false;

	for (size_t i = 0; i < args.size(); ++i)
	{
		const std::string& token = args[i];
		if (!token.starts_with("--"))
		{
			positionals.push_back(token);
			continue;
		}

		if (token == "--threads")
		{
			if (threadsSeen)
			{
				error = "repeated flag --threads";
				return false;
			}
			threadsSeen = true;
			if (i + 1 >= args.size())
			{
				error = "--threads needs a value";
				return false;
			}
			++i;
			if (!parseThreadCount(args[i], result.threadCount))
			{
				error = std::format("--threads value '{}' must be a whole number from 1 to {}", args[i], MAX_THREADS);
				return false;
			}
		}
		else if (token == "--fold")
		{
			if (foldSeen)
			{
				error = "repeated flag --fold";
				return false;
			}
			foldSeen = true;
			if (i + 1 >= args.size())
			{
				error = "--fold needs a value";
				return false;
			}
			++i;
			if (!parseFoldMethod(args[i], result.foldMethod))
			{
				error = std::format("--fold value '{}' must be greedy or dp", args[i]);
				return false;
			}
		}
		else
		{
			error = std::format("unknown flag '{}'", token);
			return false;
		}
	}

	if (positionals.empty())
	{
		error = "missing input level file";
		return false;
	}
	if (positionals.size() > 2)
	{
		error = "too many positional arguments";
		return false;
	}

	result.input = positionals[0];
	if (lowerExtension(result.input) != ".json")
	{
		error = std::format("input '{}' must have the .json extension", positionals[0]);
		return false;
	}

	if (positionals.size() == 2)
	{
		result.output = positionals[1];
		if (lowerExtension(result.output) != ".sgh")
		{
			error = std::format("output '{}' must have the .sgh extension", positionals[1]);
			return false;
		}
	}
	else
	{
		result.output = defaultOutputPath(result.input);
	}

	out = std::move(result);
	return true;
}

std::filesystem::path baker::defaultOutputPath(const std::filesystem::path& input)
{
	std::filesystem::path output = input;
	output.replace_extension(".sgh");
	return output;
}

std::vector<sgh::InstanceIn> baker::instancesFromBounds(const std::vector<sgh::WorldBounds>& scene)
{
	std::vector<sgh::InstanceIn> instances(scene.size());
	for (size_t i = 0; i < scene.size(); ++i)
	{
		sgh::InstanceIn& in = instances[i];
		in.key = i;
		std::copy(std::begin(scene[i].mn), std::end(scene[i].mn), std::begin(in.worldMin));
		std::copy(std::begin(scene[i].mx), std::end(scene[i].mx), std::begin(in.worldMax));
	}
	return instances;
}

baker::BakeOutcome baker::bakeLevel(const Options& options)
{
	BakeOutcome outcome;

	worldMapJson map;
	if (!worldload::parseMapFile(options.input.string(), map))
	{
		outcome.error = std::format("cannot read map '{}'", options.input.string());
		return outcome;
	}

	std::filesystem::path dataRoot = options.input.parent_path();
	if (dataRoot.empty())
	{
		dataRoot = ".";
	}

	scenebounds::HalfExtentTable table;
	std::string tableError;
	if (!scenebounds::loadHalfExtentTable(dataRoot, table, tableError))
	{
		outcome.error = tableError;
		return outcome;
	}

	const std::vector<sgh::WorldBounds> scene = scenebounds::boundsFromMap(map, table);
	outcome.entityCount = map.entities.size();
	outcome.skippedEntities = scene.size() < map.entities.size() ? map.entities.size() - scene.size() : 0;

	const std::vector<sgh::InstanceIn> instances = instancesFromBounds(scene);
	TC_ASSERT(instances.size() == scene.size());
	const bool keysOrdered = keysStrictlyIncrease(instances);
	TC_CONDITION(keysOrdered, "[Baker] instance keys are not strictly increasing");
	if (!keysOrdered)
	{
		outcome.error = "instance keys are not strictly increasing";
		return outcome;
	}

	sgh::BuildParams params;
	params.threadCount = options.threadCount == 0 ? (std::max)(1u, std::thread::hardware_concurrency()) : options.threadCount;
	params.foldMethod = options.foldMethod;

	const sgh::BuildResult built = sgh::build(instances, 0, params);
	if (!built.ok)
	{
		outcome.error = built.error;
		return outcome;
	}

	sgh::File accepted;
	const std::string rejection = scenebounds::acceptHierarchy(built.bytes, scene, accepted);
	if (!rejection.empty())
	{
		outcome.error = std::format("baked file rejected: {}", rejection);
		return outcome;
	}

	outcome.ok = true;
	outcome.bytes = built.bytes;
	outcome.contentHash = built.contentHash;
	outcome.stats = built.stats;
	return outcome;
}

bool baker::writeFileAtomically(const std::filesystem::path& path, const std::vector<uint8_t>& bytes, std::string& error)
{
	error.clear();

	if (path.empty())
	{
		error = "empty output path";
		return false;
	}
	if (bytes.empty())
	{
		error = "refusing to write an empty file";
		return false;
	}

	std::filesystem::path tmpPath = path;
	tmpPath += ".tmp";

	{
		std::ofstream f(tmpPath, std::ios::binary | std::ios::trunc);
		if (!f.is_open())
		{
			error = std::format("cannot open '{}' for writing", tmpPath.string());
			return false;
		}
		f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
		f.close();
		if (f.fail())
		{
			error = std::format("failed while writing '{}'", tmpPath.string());
			std::error_code removeError;
			std::filesystem::remove(tmpPath, removeError);
			return false;
		}
	}

	std::error_code renameError;
	std::filesystem::rename(tmpPath, path, renameError);
	if (renameError)
	{
		error = std::format("cannot move '{}' to '{}': {}", tmpPath.string(), path.string(), renameError.message());
		std::error_code removeError;
		std::filesystem::remove(tmpPath, removeError);
		return false;
	}
	return true;
}

bool baker::parseCommand(const std::vector<std::string>& args, Command& out, std::string& error)
{
	out = Command{};
	error.clear();

	if (args.empty())
	{
		error = "missing arguments";
		return false;
	}

	Command result;
	bool parsed = false;
	if (args[0] == "bvh")
	{
		const std::vector<std::string> rest(args.begin() + 1, args.end());
		parsed = parseArgs(rest, result.bvh, error);
	}
	else if (args[0] == "mesh")
	{
		const std::vector<std::string> rest(args.begin() + 1, args.end());
		result.mode = Mode::Mesh;
		parsed = meshrecon::parseArgs(rest, result.mesh, error);
	}
	else
	{
		parsed = parseArgs(args, result.bvh, error);
	}
	if (!parsed)
	{
		return false;
	}

	out = std::move(result);
	return true;
}

int baker::runBvh(const Options& options, std::ostream& out, std::ostream& err)
{
	const BakeOutcome outcome = bakeLevel(options);
	if (outcome.skippedEntities > 0)
	{
		out << std::format("[Baker] {} of {} entities skipped (the game's loadMap skips the same ones)", outcome.skippedEntities, outcome.entityCount) << '\n';
	}
	if (!outcome.ok)
	{
		err << "[Baker] bake failed: " << outcome.error << '\n';
		return exitCodeValue(ExitCode::Bake);
	}

	std::string error;
	if (!writeFileAtomically(options.output, outcome.bytes, error))
	{
		err << "[Baker] write failed: " << error << '\n';
		return exitCodeValue(ExitCode::Write);
	}

	out << std::format("[Baker] wrote '{}': {} instances, {} levels, {} groups, {} nodes, hash {:016x}",
		options.output.string(), outcome.stats.instanceCount, outcome.stats.levelCount, outcome.stats.groupCount, outcome.stats.nodeCount, outcome.contentHash) << '\n';
	return exitCodeValue(ExitCode::Ok);
}

int baker::runMesh(const meshrecon::Options& options, std::ostream& out, std::ostream& err)
{
	const meshrecon::MeshBakeOutcome outcome = meshrecon::bakeMesh(options);
	if (outcome.failure != meshrecon::MeshBakeFailure::None)
	{
		err << "[Baker] mesh: " << outcome.error << '\n';
		return exitCodeValue(exitCodeForMeshFailure(outcome.failure));
	}

	const meshrecon::ReconResult& result = outcome.result;
	out << std::format("[Baker] mesh: wrote '{}' and '{}': {} vertices, {} triangles at LOD 0, {} LODs",
		outcome.objPath.string(), outcome.infoPath.string(), result.mesh.positions.size(), result.mesh.triangles.size(), result.chain.levels.size()) << '\n';
	for (size_t i = 0; i < result.chain.levels.size(); ++i)
	{
		out << std::format("[Baker] mesh: lod {}: {} clusters, {} indices", i, result.chain.levels[i].clusterCount, result.chain.levels[i].indexCount) << '\n';
	}
	const meshrecon::ClusterDag& dag = result.chain.dag;
	out << std::format("[Baker] mesh: DAG: {} groups, {} leaf clusters, {} simplified clusters, {} levels", dag.groups.size(), dag.leaves.size(), dag.clusters.size(), meshrecon::dagLevelCount(dag)) << '\n';
	return exitCodeValue(ExitCode::Ok);
}

int baker::runInteractive(std::istream& in, std::ostream& out, std::ostream& err)
{
	int lastCode = exitCodeValue(ExitCode::Ok);
	bool jobRan = false;

	while (true)
	{
		out << MENU;
		std::string choice;
		if (!readAnswer(in, out, "Select: ", choice))
		{
			return jobRan ? lastCode : exitCodeValue(ExitCode::Usage);
		}
		if (choice == "0" || choice == "q" || choice == "Q")
		{
			return lastCode;
		}
		if (choice != "1" && choice != "2")
		{
			out << "unknown choice\n";
			continue;
		}

		std::vector<std::string> tokens;
		const AnswerResult collected = choice == "1" ? collectBvhTokens(in, out, tokens) : collectMeshTokens(in, out, tokens);
		if (collected == AnswerResult::EndOfInput)
		{
			return jobRan ? lastCode : exitCodeValue(ExitCode::Usage);
		}
		if (collected == AnswerResult::Cancelled)
		{
			continue;
		}

		Command command;
		std::string error;
		if (!parseCommand(tokens, command, error))
		{
			err << "[Baker] " << error << '\n';
			continue;
		}

		lastCode = command.mode == Mode::Mesh ? runMesh(command.mesh, out, err) : runBvh(command.bvh, out, err);
		jobRan = true;
	}
}

int baker::run(const std::vector<std::string>& args, std::istream& in, std::ostream& out, std::ostream& err)
{
	try
	{
		if (args.empty())
		{
			return runInteractive(in, out, err);
		}

		Command command;
		std::string error;
		if (!parseCommand(args, command, error))
		{
			err << "[Baker] " << error << '\n' << USAGE << '\n';
			return exitCodeValue(ExitCode::Usage);
		}

		if (command.mode == Mode::Mesh)
		{
			return runMesh(command.mesh, out, err);
		}
		return runBvh(command.bvh, out, err);
	}
	catch (const std::exception& e)
	{
		err << "[Baker] internal error: " << e.what() << '\n';
		return exitCodeValue(ExitCode::Internal);
	}
}
