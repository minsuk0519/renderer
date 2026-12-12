#include "cull_test.hpp"

#include <engine.hpp>
#include <system/logger.hpp>

int main()
{
	culltest::install();

	char emptyArgs[] = "";
	if (!e_globEngine.init(GetModuleHandle(nullptr), SW_SHOW, emptyArgs))
	{
		TC_LOG_ERROR("Engine initialization failed; shutting down");
		return 1;
	}

	e_globEngine.run();

	e_globEngine.close();

	return culltest::exitCode();
}
