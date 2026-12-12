#pragma once

#include <string>
#include <optional>

#include <glaze/glaze.hpp>

#include "defines.hpp"
#include "logger.hpp"

#if ENGINE_USE_MS
struct configRendererJson
{
	bool meshShaderPath = false;
};
#endif // ENGINE_USE_MS

struct configJson
{
	uint width;
	uint height;
#if ENGINE_USE_MS
	std::optional<configRendererJson> renderer;
#endif // ENGINE_USE_MS
};

struct shaderJson
{
	std::string shaderFile;
	std::string entryPoint;
	std::string target;
	uint shaderType = 0;
	uint shaderIndex = 0;
};

struct psoJson
{
	uint psoIndex = 0;
	std::string psoName;
	uint vertexIndex = 0;
	uint pixelIndex = 0;
	std::vector<uint> formats;
	bool cs = false;
	bool depth = false;
	bool wireframe = false;
	bool mesh = false;
	std::optional<uint> taskIndex;
};

struct memLayoutFieldJson
{
	std::string name;
	std::string type;
	uint offset = 0;
};

struct memLayoutJson
{
	std::string name;
	std::vector<memLayoutFieldJson> fields;
};

enum JSON_FILE_NAME
{
	CONFIG_FILE = 0,
	SHADER_FILE,
	PSO_FILE,
	MAX_FILE,
};

const std::string JSON_FILE_PATHS[MAX_FILE] = {
	"data/config.json",
	"data/shader.json",
	"data/pso.json",
};

//arbitrary buffersize
constexpr uint BUFFERSIZE = 1024 * 1024 * 64;

int rawFileRead(const std::string& fileName, char** data, uint bufferSize = 0);

template <typename Buffer>
bool readJsonFile(Buffer& buf, const std::string& filePath)
{
	std::string str{};
	auto error = glz::read_file_json(buf, filePath, str);

	if (error.ec != glz::error_code::none)
	{
		std::string errorMessage = "Failed to read file : " + filePath
								 + " : " + glz::format_error(error, str);
		TC_LOG_ERROR(errorMessage.c_str());
		return false;
	}

	return true;
}

template <typename Buffer>
void readJsonBuffer(Buffer& buf, const JSON_FILE_NAME& fileIndex)
{
	readJsonFile(buf, JSON_FILE_PATHS[fileIndex]);
}

template <typename Buffer>
void writeJsonBuffer(const Buffer& buf, const JSON_FILE_NAME& fileIndex)
{
	std::string str{};
	auto error = glz::write_file_json(buf, JSON_FILE_PATHS[fileIndex], str);

	if (error.ec != glz::error_code::none)
	{
		std::string errorMessage = "Failed to write file : " + JSON_FILE_PATHS[fileIndex]
								 + " : " + glz::format_error(error, str);
		TC_LOG_ERROR(errorMessage.c_str());
	}
}

template <auto Opts, typename Buffer>
bool readJsonFileOpts(Buffer& buf, const std::string& filePath)
{
	std::string str{};
	auto error = glz::read_file_json<Opts>(buf, filePath, str);

	if (error.ec != glz::error_code::none)
	{
		std::string errorMessage = "Failed to read file : " + filePath
								 + " : " + glz::format_error(error, str);
		TC_LOG_ERROR(errorMessage.c_str());
		return false;
	}

	return true;
}

template <auto Opts, typename Buffer>
bool writeJsonFileOpts(const Buffer& buf, const std::string& filePath)
{
	std::string str{};
	auto error = glz::write_file_json<Opts>(buf, filePath, str);

	if (error.ec != glz::error_code::none)
	{
		std::string errorMessage = "Failed to write file : " + filePath
								 + " : " + glz::format_error(error, str);
		TC_LOG_ERROR(errorMessage.c_str());
		return false;
	}

	return true;
}