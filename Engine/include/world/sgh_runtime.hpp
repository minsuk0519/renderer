#pragma once
#include <world/sgh_format.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace sgh
{
	struct Plane
	{
		float nx = 0.0f;
		float ny = 0.0f;
		float nz = 0.0f;
		float d = 0.0f;
	};

	struct IndexRange
	{
		uint32_t begin = 0;
		uint32_t end = 0;
	};

	enum class CullPath : uint8_t
	{
		Auto,
		Scalar,
		Simd
	};

	struct LaneClass
	{
		uint32_t outsideBits = 0;
		uint32_t childPlaneMask[NODE_WIDTH] = {};
	};

	struct CullResult
	{
		bool ok = false;
		std::string error;
		std::vector<IndexRange> groupRanges;
		std::vector<IndexRange> leafRanges;
#if ENGINE_VALIDATOR_ON
		uint32_t nodesTested = 0;
		uint32_t maxStackDepth = 0;
#endif // ENGINE_VALIDATOR_ON
	};

	constexpr uint32_t CULL_PLANE_COUNT = 6;

#if ENGINE_VALIDATOR_ON
	struct CullStats
	{
		uint64_t nodePlaneTests = 0;
		uint64_t lanePlaneTests = 0;
		uint64_t activePlaneHist[CULL_PLANE_COUNT + 1] = {};
		uint64_t planeActiveNodes[CULL_PLANE_COUNT] = {};
		uint64_t filledLanes = 0;
		uint64_t lanesCulled = 0;
		uint64_t insideShortcuts = 0;
		uint64_t rootInside = 0;
		uint64_t chunksInside = 0;
		uint64_t chunksStraddling = 0;
		uint64_t singletonsInside = 0;
		uint64_t singletonsStraddling = 0;
		uint64_t rangesAppended = 0;
		uint64_t insideSlots = 0;
		uint64_t straddlingSlots = 0;
	};

	struct StraddlingRanges
	{
		std::vector<IndexRange> groupRanges;
		std::vector<IndexRange> leafRanges;
	};
#endif // ENGINE_VALIDATOR_ON

	struct CullLists
	{
		std::vector<uint32_t> groups;
		std::vector<uint32_t> leaves;
		uint32_t memberCount = 0;
	};

	struct WorldBounds
	{
		double mn[3] = {};
		double mx[3] = {};
	};

	bool cpuHasSimd();
	LaneClass classifyNodeScalar(const Node& node, const Plane (&planes)[6], uint32_t activeMask);
	LaneClass classifyNodeSimd(const Node& node, const Plane (&planes)[6], uint32_t activeMask);
	CullResult cullFrustum(const File& file, const Plane (&planes)[6], CullPath path = CullPath::Auto);
	void extractFrustumPlanes(const float (&viewProj)[16], Plane (&out)[6]);
	float boxDistanceSq(const FloatBox& box, const float (&eye)[3]);
	CullLists buildCullLists(const File& file, const CullResult& cull, const float (&eye)[3]);
	std::string checkSceneMatch(const File& file, const std::vector<WorldBounds>& scene);
#if ENGINE_VALIDATOR_ON
	CullResult cullFrustumCounted(const File& file, const Plane (&planes)[6], CullStats& stats, CullPath path = CullPath::Auto);
	CullResult cullFrustumCounted(const File& file, const Plane (&planes)[6], CullStats& stats, StraddlingRanges& straddling, CullPath path = CullPath::Auto);
#endif // ENGINE_VALIDATOR_ON
}
