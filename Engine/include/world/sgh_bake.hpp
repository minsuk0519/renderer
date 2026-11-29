#pragma once
#include <world/sgh_format.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace sgh
{
	struct InstanceIn
	{
		uint64_t key = 0;
		double worldMin[3] = {};
		double worldMax[3] = {};
		uint32_t cullFlags = CULL_FLAG_CAST_SHADOW;
	};

	enum class FoldMethod : uint32_t
	{
		LargestArea = 0,
		CostDp = 1
	};

	struct BuildParams
	{
		uint32_t quantShift = 8;
		uint32_t bvhWidth = 8;
		uint32_t threadCount = 1;
		uint32_t mergeKNum = 2;
		uint32_t mergeKDen = 1;
		bool crossCheckBrute = false;
		uint32_t maxPromoteLevels = 2;
		uint32_t nodeWindow = 16;
		FoldMethod foldMethod = FoldMethod::LargestArea;
	};

	constexpr uint32_t MAX_PROMOTE_LEVELS = 8;
	constexpr uint32_t MERGE_SIZE_RATIO = 2;
	constexpr uint32_t GROWTH_BUCKETS = 6;

	struct RoundStats
	{
		uint32_t mergedPool = 0;
		uint32_t unmergedPool = 0;
		uint32_t blockCount = 0;
		uint32_t maxBlockPop = 0;
		uint32_t merges = 0;
		uint32_t finalized = 0;
		uint64_t aabbTests = 0;
		uint64_t aabbPasses = 0;
		uint64_t pairEvals = 0;
		uint64_t rejectCount = 0;
		uint64_t rejectRatio = 0;
		uint64_t rejectGrowth = 0;
		uint64_t growthHist[GROWTH_BUCKETS] = {};
		uint64_t growthHistKTested[GROWTH_BUCKETS] = {};
	};

	struct LevelStats
	{
		uint32_t exp = 0;
		uint32_t groupCount = 0;
		uint32_t leafCount = 0;
		uint32_t poolGroups = 0;
		uint32_t poolSingles = 0;
		double areaSum = 0.0;
		double groupAreaSum = 0.0;
		uint32_t fill[GROUP_MAX + 1] = {};
		std::vector<RoundStats> roundStats;
		double mergeMs = 0.0;
	};

	struct BuildStats
	{
		uint32_t levelCount = 0;
		uint32_t instanceCount = 0;
		uint32_t groupCount = 0;
		uint32_t nodeCount = 0;
		uint32_t threadCount = 0;
		double sweepMs = 0.0;
		double bvhMs = 0.0;
		double totalMs = 0.0;
		double laneAreaQuantized = 0.0;
		double laneAreaFinal = 0.0;
		double instanceAreaQuantized = 0.0;
		double instanceAreaFinal = 0.0;
		std::vector<LevelStats> levels;
		uint32_t nodeRounds = 0;
		uint32_t treeDepth = 0;
		uint32_t nodeFill[NODE_WIDTH + 1] = {};
		double nodePassMs = 0.0;
		double foldCost = 0.0;
		double foldMs = 0.0;
	};

	struct BuildResult
	{
		bool ok = false;
		std::string error;
		std::vector<uint8_t> bytes;
		uint64_t contentHash = 0;
		BuildStats stats;
	};

	BuildResult build(const std::vector<InstanceIn>& instances, uint32_t levelId, const BuildParams& params);
}
