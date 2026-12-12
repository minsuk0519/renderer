#include <render/cull_debug.hpp>

#if ENGINE_DEBUG_CULLTEST

#include <render/shader_defines.hpp>

#include <algorithm>

namespace culldebug
{
	namespace
	{
		switches activeSwitches;
		frameHooks activeHooks;
	}

	void setFrameHooks(const frameHooks& hooks)
	{
		activeHooks = hooks;
	}

	bool hasFrameHooks()
	{
		return activeHooks.beginFrame != nullptr || activeHooks.onCapture != nullptr || activeHooks.endFrame != nullptr;
	}

	const switches& getSwitches()
	{
		return activeSwitches;
	}

	switches& editSwitches()
	{
		return activeSwitches;
	}

	uint shaderFlags()
	{
		uint flags = 0;
		if (activeSwitches.forceFlatDag)
		{
			flags |= culltestcapture::SHADER_FLAG_FORCE_FLAT_DAG;
		}
		if (activeSwitches.disableDagFrustum)
		{
			flags |= culltestcapture::SHADER_FLAG_NO_DAG_FRUSTUM;
		}
		if (activeSwitches.capture)
		{
			flags |= culltestcapture::SHADER_FLAG_CAPTURE;
		}
		if (activeSwitches.forceNodeDefer == nodeDeferMode::all)
		{
			flags |= culltestcapture::SHADER_FLAG_FORCE_NODE_DEFER;
		}
		else if (activeSwitches.forceNodeDefer == nodeDeferMode::odd)
		{
			flags |= culltestcapture::SHADER_FLAG_FORCE_NODE_DEFER_ODD;
		}
		return flags;
	}

	uint capacityFor(uint overrideValue, uint realCapacity)
	{
		if (overrideValue == 0)
		{
			return realCapacity;
		}
		return (std::min)(overrideValue, realCapacity);
	}

	void beginFrame()
	{
		if (activeHooks.beginFrame != nullptr)
		{
			activeHooks.beginFrame();
		}
	}

	void submitCapture(const frameCapture& capture)
	{
		if (activeHooks.onCapture != nullptr)
		{
			activeHooks.onCapture(capture);
		}
	}

	void endFrame()
	{
		if (activeHooks.endFrame != nullptr)
		{
			activeHooks.endFrame();
		}
	}
}

#endif // #if ENGINE_DEBUG_CULLTEST
