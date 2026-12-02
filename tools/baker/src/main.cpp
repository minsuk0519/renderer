#include <baker_cli.hpp>
#include <system/logger.hpp>
#include <system/logger_internal.hpp>

#include <cstddef>
#include <span>
#include <string>
#include <vector>

int main(int argc, char** argv)
{
	logger::init_logger();

	std::vector<std::string> args;
	if (argc > 1 && argv != nullptr)
	{
		const std::span<char*> allArgs(argv, static_cast<size_t>(argc));
		for (const char* arg : allArgs.subspan(1))
		{
			if (arg != nullptr)
			{
				args.emplace_back(arg);
			}
		}
	}

	const int code = baker::run(args);

	logger::logger_end();
	return code;
}
