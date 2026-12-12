#include <baker_cli.hpp>
#include <system/logger.hpp>
#include <system/logger_internal.hpp>

#include <cstddef>
#include <iostream>
#include <span>
#include <string>
#include <vector>

int main(int argc, char** argv)
{
	logger::init_logger();

	int code = static_cast<int>(baker::ExitCode::Internal);
	try
	{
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
		code = baker::run(args, std::cin, std::cout, std::cerr);
	}
	catch (...)
	{
		code = static_cast<int>(baker::ExitCode::Internal);
	}

	logger::logger_end();
	return code;
}
