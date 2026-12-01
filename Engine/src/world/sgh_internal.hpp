#pragma once
#include <world/sgh_format.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace sgh
{
	using BuildFailureCounter = std::atomic<uint32_t>;

	BuildFailureCounter* currentBuildFailureCounter();
	void setCurrentBuildFailureCounter(BuildFailureCounter* counter);
	void countBuildFailure();

	class BuildFailureScope
	{
	public:
		explicit BuildFailureScope(BuildFailureCounter* counter)
			: m_previous(currentBuildFailureCounter())
		{
			setCurrentBuildFailureCounter(counter);
		}

		~BuildFailureScope()
		{
			setCurrentBuildFailureCounter(m_previous);
		}

		BuildFailureScope(const BuildFailureScope&) = delete;
		BuildFailureScope& operator=(const BuildFailureScope&) = delete;
		BuildFailureScope(BuildFailureScope&&) = delete;
		BuildFailureScope& operator=(BuildFailureScope&&) = delete;

	private:
		BuildFailureCounter* m_previous;
	};

#if ENGINE_VALIDATOR_ON
	extern AssertHandler g_assertHandler;

#define SGH_VERIFY(cond) do { if (!(cond)) { ::sgh::countBuildFailure(); g_assertHandler(#cond, __FILE__, __LINE__); } } while (0)
#else
	void invariantFailed(const char* expr, const char* file, int line);

#define SGH_VERIFY(cond) do { if (!(cond)) { ::sgh::countBuildFailure(); invariantFailed(#cond, __FILE__, __LINE__); } } while (0)
#endif // ENGINE_VALIDATOR_ON

	constexpr uint32_t QUANT_SHIFT_MAX = 16;
	constexpr size_t HEADER_CRC_OFFSET = HEADER_SIZE - sizeof(uint32_t);
	constexpr size_t SECTION_TABLE_SIZE = static_cast<size_t>(SECTION_COUNT) * SECTION_ENTRY_SIZE;

	uint64_t fnv1a64(const uint8_t* data, size_t size, uint64_t seed = 0xcbf29ce484222325ull);
	uint32_t crc32(const uint8_t* data, size_t size);
	uint32_t headerCrcOf(const std::vector<uint8_t>& bytes);

	inline bool isNodeRef(uint32_t ref)
	{
		return (ref & (CHILD_LEAF_BIT | CHILD_INST_BIT)) == 0;
	}

	inline bool isValidChildRef(uint32_t ref, uint32_t parent, uint32_t nodeCount, uint32_t groupCount, uint32_t instanceCount)
	{
		if ((ref & CHILD_LEAF_BIT) != 0)
		{
			return (ref & ~CHILD_LEAF_BIT) < groupCount;
		}
		if ((ref & CHILD_INST_BIT) != 0)
		{
			return (ref & ~CHILD_INST_BIT) < instanceCount;
		}
		return ref > parent && ref < nodeCount;
	}

	inline FloatBox laneBox(const Node& node, uint32_t lane)
	{
		return FloatBox{
			{ node.minX[lane], node.minY[lane], node.minZ[lane] },
			{ node.maxX[lane], node.maxY[lane], node.maxZ[lane] }
		};
	}

	inline FloatBox emptyLaneBox()
	{
		constexpr float INF = std::numeric_limits<float>::infinity();
		return FloatBox{ { INF, INF, INF }, { -INF, -INF, -INF } };
	}

	inline bool isEmptyLaneBox(const FloatBox& box)
	{
		constexpr float INF = std::numeric_limits<float>::infinity();
		for (int a = 0; a < 3; ++a)
		{
			if (box.mn[a] != INF || box.mx[a] != -INF)
			{
				return false;
			}
		}
		return true;
	}

	inline bool isFiniteOrderedBox(const FloatBox& box)
	{
		for (int a = 0; a < 3; ++a)
		{
			if (!std::isfinite(box.mn[a]) || !std::isfinite(box.mx[a]) || box.mn[a] > box.mx[a])
			{
				return false;
			}
		}
		return true;
	}

	inline FloatBox unionFloatBox(const FloatBox& a, const FloatBox& b)
	{
		FloatBox r;
		for (int i = 0; i < 3; ++i)
		{
			r.mn[i] = (std::min)(a.mn[i], b.mn[i]);
			r.mx[i] = (std::max)(a.mx[i], b.mx[i]);
		}
		return r;
	}

	inline uint32_t sectionAlignment(SectionId id)
	{
		return id == SectionId::Nodes ? 64u : 16u;
	}
}
