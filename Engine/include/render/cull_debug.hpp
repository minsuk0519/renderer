#pragma once

#include <system/defines.hpp>

#if ENGINE_DEBUG_CULLTEST

#include <array>
#include <cstdint>
#include <vector>

namespace culldebug
{
	enum class spillMode : uint_8
	{
		normal,
		all,
		none
	};

	enum class nodeDeferMode : uint_8
	{
		none,
		all,
		odd
	};

	struct switches
	{
		bool forceFlatDag = false;
		bool disableDagFrustum = false;
		bool disableHzb = false;
		bool limitCandidates = false;
		int candidateLimitDelta = 0;
		bool capture = false;
		spillMode spill = spillMode::normal;
		bool disableNodeHzb = false;
		bool zeroPass2Reserve = false;
		nodeDeferMode forceNodeDefer = nodeDeferMode::none;
	};

	struct frameCapture
	{
		std::array<uint, 28> clusterSize{};
		std::array<uint, 64> stats{};
		std::vector<uint> pass1Instances;
		std::vector<uint> pass2Instances;
		std::vector<std::array<uint, 3>> mainCandidates;
		std::vector<std::array<uint, 3>> postBuffer;
		std::vector<std::array<uint, 3>> mainDrawn;
		std::vector<std::array<uint, 3>> postDrawn;
		uint candidateFloor = 0;
		uint candidateLimit = 0;
		bool cpuOverBudget = false;
	};

	struct frameHooks
	{
		void (*beginFrame)() = nullptr;
		void (*onCapture)(const frameCapture&) = nullptr;
		void (*endFrame)() = nullptr;
	};

	void setFrameHooks(const frameHooks& hooks);
	bool hasFrameHooks();

	const switches& getSwitches();
	switches& editSwitches();
	uint shaderFlags();
	uint candidateLimitFor(uint candidateFloor);

	void beginFrame();
	void submitCapture(const frameCapture& capture);
	void endFrame();
}

#endif // #if ENGINE_DEBUG_CULLTEST
