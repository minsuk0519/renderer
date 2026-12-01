#include <world/sgh_runtime.hpp>
#include "sgh_internal.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <format>
#include <intrin.h>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace sgh
{
	namespace
	{
		constexpr uint32_t PLANE_COUNT = 6;
		constexpr uint32_t ALL_PLANES_MASK = (1u << PLANE_COUNT) - 1u;
		static_assert(PLANE_COUNT == CULL_PLANE_COUNT);

		using NodeClassifier = LaneClass(*)(const Node&, const Plane (&)[6], uint32_t);

		struct BoxClass
		{
			bool outside = false;
			uint32_t planeMask = 0;
		};

		float planeDistance(const Plane& plane, float x, float y, float z)
		{
			float t = plane.nx * x;
			t = t + plane.ny * y;
			t = t + plane.nz * z;
			t = t + plane.d;
			return t;
		}

		BoxClass classifyBox(const FloatBox& box, const Plane (&planes)[6], uint32_t activeMask)
		{
			BoxClass result;
			result.planeMask = activeMask;
			for (uint32_t i = 0; i < PLANE_COUNT; ++i)
			{
				const uint32_t planeBit = 1u << i;
				if ((activeMask & planeBit) == 0)
				{
					continue;
				}
				const Plane& plane = planes[i];
				const bool positiveX = plane.nx >= 0.0f;
				const bool positiveY = plane.ny >= 0.0f;
				const bool positiveZ = plane.nz >= 0.0f;
				const float tFar = planeDistance(plane,
					positiveX ? box.mx[0] : box.mn[0],
					positiveY ? box.mx[1] : box.mn[1],
					positiveZ ? box.mx[2] : box.mn[2]);
				const float qNear = planeDistance(plane,
					positiveX ? box.mn[0] : box.mx[0],
					positiveY ? box.mn[1] : box.mx[1],
					positiveZ ? box.mn[2] : box.mx[2]);
				if (!(tFar >= 0.0f))
				{
					result.outside = true;
				}
				if (qNear >= 0.0f)
				{
					result.planeMask &= ~planeBit;
				}
			}
			return result;
		}

		bool detectSimd()
		{
			int regs[4] = {};
			__cpuid(regs, 0);
			if (regs[0] < 7)
			{
				return false;
			}
			__cpuid(regs, 1);
			const bool hasOsxsave = (regs[2] & (1 << 27)) != 0;
			const bool hasAvx = (regs[2] & (1 << 28)) != 0;
			if (!hasOsxsave || !hasAvx)
			{
				return false;
			}
			if ((_xgetbv(0) & 0x6) != 0x6)
			{
				return false;
			}
			__cpuidex(regs, 7, 0);
			return (regs[1] & (1 << 5)) != 0;
		}

		bool isFinitePlane(const Plane& plane)
		{
			return std::isfinite(plane.nx) && std::isfinite(plane.ny) && std::isfinite(plane.nz) && std::isfinite(plane.d);
		}

		void appendRange(std::vector<IndexRange>& ranges, const IndexRange& range)
		{
			if (range.begin == range.end)
			{
				return;
			}
			if (!ranges.empty() && ranges.back().end == range.begin)
			{
				ranges.back().end = range.end;
				return;
			}
			ranges.push_back(range);
		}

		void verifyRanges(const std::vector<IndexRange>& ranges, uint32_t lowerBound, uint32_t upperBound)
		{
			for (size_t i = 0; i < ranges.size(); ++i)
			{
				SGH_VERIFY(ranges[i].begin < ranges[i].end);
				SGH_VERIFY(ranges[i].begin >= lowerBound && ranges[i].end <= upperBound);
				if (i > 0)
				{
					SGH_VERIFY(ranges[i - 1].end < ranges[i].begin);
				}
			}
		}

#if ENGINE_VALIDATOR_ON
		uint64_t rangeSlotCount(const File& file, const IndexRange& groups, const IndexRange& leaves)
		{
			uint64_t slots = 0;
			const bool groupsInTable = groups.begin <= groups.end && groups.end < file.groupSlotBegin.size();
			SGH_VERIFY(groupsInTable);
			if (groupsInTable)
			{
				slots += file.groupSlotBegin[groups.end] - file.groupSlotBegin[groups.begin];
			}
			const bool leavesOrdered = leaves.begin <= leaves.end;
			SGH_VERIFY(leavesOrdered);
			if (leavesOrdered)
			{
				slots += leaves.end - leaves.begin;
			}
			return slots;
		}

#endif // ENGINE_VALIDATOR_ON
		struct NoCullStats
		{
			void visitNode(const Node&, uint32_t) {}
			void cullLane(uint32_t) {}
			void acceptLane(const File&, uint32_t, uint32_t, const IndexRange&, const IndexRange&) {}
			void insideRoot(const File&, const IndexRange&, const IndexRange&) {}
			void emitRange(const IndexRange&) {}
		};

#if ENGINE_VALIDATOR_ON
		struct CountingCullStats
		{
			CullStats& out;
			StraddlingRanges* straddling = nullptr;

			void visitNode(const Node& node, uint32_t planeMask)
			{
				const uint32_t activePlanes = static_cast<uint32_t>(std::popcount(planeMask));
				out.nodePlaneTests += activePlanes;
				out.activePlaneHist[activePlanes] += 1;
				for (uint32_t i = 0; i < CULL_PLANE_COUNT; ++i)
				{
					if ((planeMask & (1u << i)) != 0)
					{
						out.planeActiveNodes[i] += 1;
					}
				}
				uint32_t filled = 0;
				for (const uint32_t ref : node.childRef)
				{
					if (ref != CHILD_EMPTY)
					{
						++filled;
					}
				}
				out.filledLanes += filled;
				out.lanePlaneTests += static_cast<uint64_t>(activePlanes) * filled;
			}

			void cullLane(uint32_t ref)
			{
				if (ref != CHILD_EMPTY)
				{
					out.lanesCulled += 1;
				}
			}

			void acceptLane(const File& file, uint32_t ref, uint32_t laneMask, const IndexRange& groups, const IndexRange& leaves)
			{
				const uint64_t slots = rangeSlotCount(file, groups, leaves);
				const bool inside = laneMask == 0;
				if (isNodeRef(ref))
				{
					out.insideShortcuts += 1;
				}
				else if ((ref & CHILD_LEAF_BIT) != 0)
				{
					uint64_t& chunks = inside ? out.chunksInside : out.chunksStraddling;
					chunks += 1;
				}
				else
				{
					uint64_t& singletons = inside ? out.singletonsInside : out.singletonsStraddling;
					singletons += 1;
				}
				uint64_t& slotTotal = inside ? out.insideSlots : out.straddlingSlots;
				slotTotal += slots;
				if (!inside && straddling != nullptr)
				{
					if (groups.begin != groups.end)
					{
						straddling->groupRanges.push_back(groups);
					}
					if (leaves.begin != leaves.end)
					{
						straddling->leafRanges.push_back(leaves);
					}
				}
			}

			void insideRoot(const File& file, const IndexRange& groups, const IndexRange& leaves)
			{
				out.rootInside += 1;
				out.insideSlots += rangeSlotCount(file, groups, leaves);
			}

			void emitRange(const IndexRange& range)
			{
				if (range.begin != range.end)
				{
					out.rangesAppended += 1;
				}
			}
		};

		void verifyCullStats(const File& file, const CullResult& result, const CullStats& stats)
		{
			uint64_t histNodes = 0;
			uint64_t histPlaneTests = 0;
			for (uint32_t k = 0; k <= CULL_PLANE_COUNT; ++k)
			{
				histNodes += stats.activePlaneHist[k];
				histPlaneTests += k * stats.activePlaneHist[k];
			}
			uint64_t perPlaneTests = 0;
			for (const uint64_t planeNodes : stats.planeActiveNodes)
			{
				perPlaneTests += planeNodes;
			}
			SGH_VERIFY(histNodes == result.nodesTested);
			SGH_VERIFY(stats.activePlaneHist[0] == 0);
			SGH_VERIFY(histPlaneTests == stats.nodePlaneTests);
			SGH_VERIFY(perPlaneTests == stats.nodePlaneTests);

			if (result.nodesTested > 0)
			{
				const uint64_t childVisits = uint64_t{ result.nodesTested } - 1;
				const uint64_t terminalLanes = stats.chunksInside + stats.chunksStraddling + stats.singletonsInside + stats.singletonsStraddling;
				SGH_VERIFY(stats.filledLanes == stats.lanesCulled + childVisits + stats.insideShortcuts + terminalLanes);
			}
			else
			{
				SGH_VERIFY(stats.filledLanes == 0);
				SGH_VERIFY(stats.lanesCulled == 0);
				SGH_VERIFY(stats.insideShortcuts == 0);
			}

			uint64_t emittedSlotCount = 0;
			for (const IndexRange& range : result.groupRanges)
			{
				emittedSlotCount += rangeSlotCount(file, range, IndexRange{});
			}
			for (const IndexRange& range : result.leafRanges)
			{
				emittedSlotCount += rangeSlotCount(file, IndexRange{}, range);
			}
			SGH_VERIFY(stats.insideSlots + stats.straddlingSlots == emittedSlotCount);

			SGH_VERIFY(stats.rangesAppended >= result.groupRanges.size() + result.leafRanges.size());
			SGH_VERIFY(stats.rootInside <= 1);
		}

		void verifyStraddlingRanges(const File& file, const StraddlingRanges& straddling, const CullStats& stats)
		{
			uint64_t recordedSlotCount = 0;
			for (const IndexRange& range : straddling.groupRanges)
			{
				recordedSlotCount += rangeSlotCount(file, range, IndexRange{});
			}
			for (const IndexRange& range : straddling.leafRanges)
			{
				recordedSlotCount += rangeSlotCount(file, IndexRange{}, range);
			}
			SGH_VERIFY(recordedSlotCount == stats.straddlingSlots);
		}

#endif // ENGINE_VALIDATOR_ON
		struct CullStep
		{
			bool descend = false;
			uint32_t node = 0;
			uint32_t planeMask = 0;
			IndexRange groups;
			IndexRange leaves;
		};

		bool pushBounded(std::vector<CullStep>& stack, const CullStep& step, size_t stackBound, CullResult& result)
		{
			SGH_VERIFY(stack.size() < stackBound);
			if (stack.size() >= stackBound)
			{
				result.error = "traversal stack exceeds the header depth bound";
				return false;
			}
			stack.push_back(step);
#if ENGINE_VALIDATOR_ON
			result.maxStackDepth = (std::max)(result.maxStackDepth, static_cast<uint32_t>(stack.size()));
#endif // ENGINE_VALIDATOR_ON
			return true;
		}

		template <typename Stats>
		bool traverseNodes(const File& file, const Plane (&planes)[6], NodeClassifier classify, uint32_t rootMask, CullResult& result, Stats& stats)
		{
			if (file.maxDepth > file.nodes.size())
			{
				result.error = "header maxDepth exceeds node count";
				return false;
			}
			const size_t stackBound = static_cast<size_t>(file.maxDepth) * (NODE_WIDTH - 1) + 1;
			std::vector<CullStep> stack;
			stack.reserve(stackBound);
			if (!pushBounded(stack, CullStep{ true, file.rootRef, rootMask, {}, {} }, stackBound, result))
			{
				return false;
			}
			while (!stack.empty())
			{
				const CullStep step = stack.back();
				stack.pop_back();
				if (!step.descend)
				{
					stats.emitRange(step.groups);
					appendRange(result.groupRanges, step.groups);
					stats.emitRange(step.leaves);
					appendRange(result.leafRanges, step.leaves);
					continue;
				}

#if ENGINE_VALIDATOR_ON
				++result.nodesTested;
#endif // ENGINE_VALIDATOR_ON
				const Node& node = file.nodes[step.node];
				const LaneClass lanes = classify(node, planes, step.planeMask);
				stats.visitNode(node, step.planeMask);

				CullStep pending[NODE_WIDTH] = {};
				uint32_t pendingCount = 0;
				for (uint32_t k = 0; k < NODE_WIDTH; ++k)
				{
					if ((lanes.outsideBits & (1u << k)) != 0)
					{
						stats.cullLane(node.childRef[k]);
						continue;
					}
					const uint32_t ref = node.childRef[k];
					CullStep next;
					if (lanes.childPlaneMask[k] == 0 || !isNodeRef(ref))
					{
						next.groups = IndexRange{ node.groupBegin[k], node.groupBegin[k + 1] };
						next.leaves = IndexRange{ node.leafBegin[k], node.leafBegin[k + 1] };
						stats.acceptLane(file, ref, lanes.childPlaneMask[k], next.groups, next.leaves);
					}
					else
					{
						const bool forwardChild = ref > step.node && ref < file.nodes.size();
						SGH_VERIFY(forwardChild);
						if (!forwardChild)
						{
							continue;
						}
						next.descend = true;
						next.node = ref;
						next.planeMask = lanes.childPlaneMask[k];
					}
					pending[pendingCount++] = next;
				}

				for (uint32_t i = pendingCount; i > 0; --i)
				{
					if (!pushBounded(stack, pending[i - 1], stackBound, result))
					{
						return false;
					}
				}
			}
			return true;
		}

		template <typename Stats>
		CullResult cullFrustumImpl(const File& file, const Plane (&planes)[6], CullPath path, Stats& stats)
		{
			CullResult result;
			for (const Plane& plane : planes)
			{
				if (!isFinitePlane(plane))
				{
					result.error = "plane has a non-finite component";
					return result;
				}
			}
			const bool simdAvailable = cpuHasSimd();
			if (path == CullPath::Simd && !simdAvailable)
			{
				result.error = "SIMD path requested on a CPU without AVX2 support";
				return result;
			}
			if (file.groupSlotBegin.empty())
			{
				result.error = "file has no group slot table";
				return result;
			}
			if (file.instanceCount == 0)
			{
				result.ok = true;
				return result;
			}
			const bool useSimd = path != CullPath::Scalar && simdAvailable;
			const NodeClassifier classify = useSimd ? &classifyNodeSimd : &classifyNodeScalar;
			const uint32_t chunkSlotCount = file.groupSlotBegin.back();

			const BoxClass root = classifyBox(file.rootBox, planes, ALL_PLANES_MASK);
			if (!root.outside)
			{
				if (root.planeMask == 0)
				{
					const IndexRange allGroups{ 0, file.groupCount };
					const IndexRange allLeaves{ chunkSlotCount, file.instanceCount };
					stats.insideRoot(file, allGroups, allLeaves);
					stats.emitRange(allGroups);
					appendRange(result.groupRanges, allGroups);
					stats.emitRange(allLeaves);
					appendRange(result.leafRanges, allLeaves);
				}
				else if (isNodeRef(file.rootRef))
				{
					if (file.rootRef >= file.nodes.size())
					{
						result.error = "root node is out of range";
						return result;
					}
					if (!traverseNodes(file, planes, classify, root.planeMask, result, stats))
					{
						return result;
					}
				}
				else if ((file.rootRef & CHILD_LEAF_BIT) != 0)
				{
					const uint32_t g = file.rootRef & ~CHILD_LEAF_BIT;
					const IndexRange rootGroup{ g, g + 1 };
					stats.acceptLane(file, file.rootRef, root.planeMask, rootGroup, IndexRange{});
					stats.emitRange(rootGroup);
					appendRange(result.groupRanges, rootGroup);
				}
				else
				{
					const uint32_t slot = file.rootRef & ~CHILD_INST_BIT;
					const IndexRange rootLeaf{ slot, slot + 1 };
					stats.acceptLane(file, file.rootRef, root.planeMask, IndexRange{}, rootLeaf);
					stats.emitRange(rootLeaf);
					appendRange(result.leafRanges, rootLeaf);
				}
			}

			verifyRanges(result.groupRanges, 0, file.groupCount);
			verifyRanges(result.leafRanges, chunkSlotCount, file.instanceCount);
			result.ok = true;
			return result;
		}

#if ENGINE_VALIDATOR_ON
		CullResult countedCull(const File& file, const Plane (&planes)[6], CullStats& stats, StraddlingRanges* straddling, CullPath path)
		{
			stats = CullStats{};
			if (straddling != nullptr)
			{
				*straddling = StraddlingRanges{};
			}
			CountingCullStats counter{ stats, straddling };
			CullResult result = cullFrustumImpl(file, planes, path, counter);
			if (result.ok)
			{
				verifyCullStats(file, result, stats);
				if (straddling != nullptr)
				{
					verifyStraddlingRanges(file, *straddling, stats);
				}
			}
			return result;
		}
#endif // ENGINE_VALIDATOR_ON
		Plane matrixColumn(const float (&matrix)[16], uint32_t column)
		{
			return Plane{ matrix[column], matrix[4 + column], matrix[8 + column], matrix[12 + column] };
		}

		Plane addPlanes(const Plane& a, const Plane& b)
		{
			return Plane{ a.nx + b.nx, a.ny + b.ny, a.nz + b.nz, a.d + b.d };
		}

		Plane subtractPlanes(const Plane& a, const Plane& b)
		{
			return Plane{ a.nx - b.nx, a.ny - b.ny, a.nz - b.nz, a.d - b.d };
		}

		float frontToBackKey(const FloatBox& box, const float (&eye)[3])
		{
			const float distance = boxDistanceSq(box, eye);
			return std::isnan(distance) ? std::numeric_limits<float>::infinity() : distance;
		}

		void sortFrontToBack(std::vector<uint32_t>& indices, const std::vector<FloatBox>& boxes, const float (&eye)[3])
		{
			std::vector<std::pair<float, uint32_t>> keyed;
			keyed.reserve(indices.size());
			for (const uint32_t index : indices)
			{
				keyed.emplace_back(frontToBackKey(boxes[index], eye), index);
			}
			std::sort(keyed.begin(), keyed.end());
			for (size_t i = 0; i < keyed.size(); ++i)
			{
				indices[i] = keyed[i].second;
			}
		}

		void appendVisibleGroup(const File& file, uint32_t g, CullLists& lists)
		{
			const uint32_t slotBegin = file.groupSlotBegin[g];
			const uint32_t slotEnd = file.groupSlotBegin[static_cast<size_t>(g) + 1];
			const bool spanOrdered = slotBegin <= slotEnd;
			SGH_VERIFY(spanOrdered);
			if (!spanOrdered)
			{
				return;
			}
			lists.groups.push_back(g);
			lists.memberCount += slotEnd - slotBegin;
		}

		bool isFiniteOrderedBounds(const WorldBounds& bounds)
		{
			for (int a = 0; a < 3; ++a)
			{
				if (!std::isfinite(bounds.mn[a]) || !std::isfinite(bounds.mx[a]) || bounds.mn[a] > bounds.mx[a])
				{
					return false;
				}
			}
			return true;
		}

		bool boxContainsBounds(const FloatBox& box, const WorldBounds& bounds)
		{
			for (int a = 0; a < 3; ++a)
			{
				if (!(static_cast<double>(box.mn[a]) <= bounds.mn[a]) || !(static_cast<double>(box.mx[a]) >= bounds.mx[a]))
				{
					return false;
				}
			}
			return true;
		}
	}

	bool cpuHasSimd()
	{
		static const bool supported = detectSimd();
		return supported;
	}

	LaneClass classifyNodeScalar(const Node& node, const Plane (&planes)[6], uint32_t activeMask)
	{
		const uint32_t planeMask = activeMask & ALL_PLANES_MASK;
		LaneClass result;
		for (uint32_t k = 0; k < NODE_WIDTH; ++k)
		{
			const BoxClass lane = classifyBox(laneBox(node, k), planes, planeMask);
			result.childPlaneMask[k] = lane.planeMask;
			if (lane.outside)
			{
				result.outsideBits |= 1u << k;
			}
		}
		return result;
	}

	CullResult cullFrustum(const File& file, const Plane (&planes)[6], CullPath path)
	{
		NoCullStats none;
		return cullFrustumImpl(file, planes, path, none);
	}

	void extractFrustumPlanes(const float (&viewProj)[16], Plane (&out)[6])
	{
		const Plane columnX = matrixColumn(viewProj, 0);
		const Plane columnY = matrixColumn(viewProj, 1);
		const Plane columnZ = matrixColumn(viewProj, 2);
		const Plane columnW = matrixColumn(viewProj, 3);
		out[0] = addPlanes(columnW, columnX);
		out[1] = subtractPlanes(columnW, columnX);
		out[2] = addPlanes(columnW, columnY);
		out[3] = subtractPlanes(columnW, columnY);
		out[4] = columnZ;
		out[5] = subtractPlanes(columnW, columnZ);
	}

	float boxDistanceSq(const FloatBox& box, const float (&eye)[3])
	{
		float total = 0.0f;
		for (int a = 0; a < 3; ++a)
		{
			const float below = box.mn[a] - eye[a];
			const float above = eye[a] - box.mx[a];
			const float gap = (std::max)((std::max)(below, above), 0.0f);
			total = total + gap * gap;
		}
		return total;
	}

	CullLists buildCullLists(const File& file, const CullResult& cull, const float (&eye)[3])
	{
		CullLists lists;
		if (!cull.ok)
		{
			return lists;
		}
		const bool groupTablesSized = file.groupBoxes.size() == file.groupCount
			&& file.groupSlotBegin.size() == static_cast<size_t>(file.groupCount) + 1;
		for (const IndexRange& range : cull.groupRanges)
		{
			const bool usable = groupTablesSized && range.begin <= range.end && range.end <= file.groupCount;
			SGH_VERIFY(usable);
			if (!usable)
			{
				continue;
			}
			for (uint32_t g = range.begin; g < range.end; ++g)
			{
				appendVisibleGroup(file, g, lists);
			}
		}
		const bool instanceTableSized = file.instanceBoxes.size() == file.instanceCount;
		for (const IndexRange& range : cull.leafRanges)
		{
			const bool usable = instanceTableSized && range.begin <= range.end && range.end <= file.instanceCount;
			SGH_VERIFY(usable);
			if (!usable)
			{
				continue;
			}
			for (uint32_t slot = range.begin; slot < range.end; ++slot)
			{
				lists.leaves.push_back(slot);
			}
		}
		const bool eyeFinite = std::isfinite(eye[0]) && std::isfinite(eye[1]) && std::isfinite(eye[2]);
		if (eyeFinite)
		{
			sortFrontToBack(lists.groups, file.groupBoxes, eye);
			sortFrontToBack(lists.leaves, file.instanceBoxes, eye);
		}
		return lists;
	}

	std::string checkSceneMatch(const File& file, const std::vector<WorldBounds>& scene)
	{
		if (file.instanceCount != scene.size())
		{
			return std::format("instance count {} != scene object count {}", file.instanceCount, scene.size());
		}
		if (file.slotKey.size() != file.instanceCount || file.instanceBoxes.size() != file.instanceCount)
		{
			return "instance tables do not match the instance count";
		}
		std::vector<uint8_t> keySeen(scene.size(), 0);
		for (uint32_t slot = 0; slot < file.instanceCount; ++slot)
		{
			const uint64_t key = file.slotKey[slot];
			if (key >= scene.size())
			{
				return std::format("slot {} key {} is out of the scene object range", slot, key);
			}
			const size_t objectIndex = static_cast<size_t>(key);
			if (keySeen[objectIndex] != 0)
			{
				return std::format("slot {} key {} is already used by another slot", slot, key);
			}
			keySeen[objectIndex] = 1;
			if (!isFiniteOrderedBounds(scene[objectIndex]))
			{
				return std::format("slot {} key {} has non-finite or inverted scene bounds", slot, key);
			}
			if (!boxContainsBounds(file.instanceBoxes[slot], scene[objectIndex]))
			{
				return std::format("slot {} key {} scene bounds leave the baked box", slot, key);
			}
		}
		return {};
	}

#if ENGINE_VALIDATOR_ON
	CullResult cullFrustumCounted(const File& file, const Plane (&planes)[6], CullStats& stats, CullPath path)
	{
		return countedCull(file, planes, stats, nullptr, path);
	}

	CullResult cullFrustumCounted(const File& file, const Plane (&planes)[6], CullStats& stats, StraddlingRanges& straddling, CullPath path)
	{
		return countedCull(file, planes, stats, &straddling, path);
	}
#endif // ENGINE_VALIDATOR_ON
}
