#include <render/cull_debug.hpp>

#if ENGINE_DEBUG_CULLTEST

#include <render/shader_defines.hpp>

#include <algorithm>
#include <cstdint>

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
		if (activeSwitches.spill == spillMode::all)
		{
			flags |= culltestcapture::SHADER_FLAG_SPILL_ALL;
		}
		else if (activeSwitches.spill == spillMode::none)
		{
			flags |= culltestcapture::SHADER_FLAG_SPILL_NONE;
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

	uint candidateLimitFor(uint candidateFloor)
	{
		if (!activeSwitches.limitCandidates)
		{
			return MAX_CLUSTERS;
		}
		const int64_t requested = static_cast<int64_t>(candidateFloor) + activeSwitches.candidateLimitDelta;
		return static_cast<uint>(std::clamp<int64_t>(requested, 0, MAX_CLUSTERS));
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
