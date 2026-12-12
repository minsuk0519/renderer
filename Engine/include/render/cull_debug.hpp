#pragma once

#include <system/defines.hpp>

#if ENGINE_DEBUG_CULLTEST

#include <array>
#include <cstdint>
#include <vector>

namespace culldebug
{
	enum class nodeDeferMode : uint_8
	{
		none,
		all,
		odd
	};

#if ENGINE_USE_MS
	enum class geometryPath : uint_8
	{
		automatic,
		vertex,
		mesh
	};
#endif // ENGINE_USE_MS

	struct switches
	{
		bool forceFlatDag = false;
		bool disableDagFrustum = false;
		bool disableHzb = false;
		bool capture = false;
		bool disableNodeHzb = false;
		nodeDeferMode forceNodeDefer = nodeDeferMode::none;
		uint nodeQueueCapacity = 0;
		uint clusterQueueCapacity = 0;
		uint deferredCapacity = 0;
		uint visibleCapacity = 0;
		bool overrideTraversal = false;
		uint seedDepth = 0;
		uint groups = 0;
		uint nodeBatch = 0;
		uint clusterBatch = 0;
#if ENGINE_USE_MS
		geometryPath forcePath = geometryPath::automatic;
		bool captureVisBuffer = false;
#endif // ENGINE_USE_MS
	};

#if ENGINE_USE_MS
	struct visBufferCapture
	{
		uint width = 0;
		uint height = 0;
		bool meshPathRan = false;
		std::vector<uint> visID;
		std::vector<float> depth;
		std::vector<std::array<uint, 3>> clusterArgs;
		std::vector<uint> visibleTris;
	};
#endif // ENGINE_USE_MS

	struct frameCapture
	{
		std::array<uint, 28> clusterSize{};
		std::array<uint, 64> stats{};
		std::vector<uint> pass1Instances;
		std::vector<uint> pass2Instances;
		std::vector<std::array<uint, 3>> mainDrawn;
		std::vector<std::array<uint, 3>> postDrawn;
		std::array<uint, 16> traversalHeader{};
		std::vector<uint> pass1ClusterQueue;
		std::vector<uint> pass2ClusterQueue;
		std::vector<uint> deferredNodes;
		uint nodeQueueCapacity = 0;
		uint clusterQueueCapacity = 0;
		uint deferredCapacity = 0;
		uint visibleCapacity = 0;
#if ENGINE_USE_MS
		visBufferCapture visBuffer;
#endif // ENGINE_USE_MS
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
	uint capacityFor(uint overrideValue, uint realCapacity);

	void beginFrame();
	void submitCapture(const frameCapture& capture);
	void endFrame();
}

#endif // #if ENGINE_DEBUG_CULLTEST
