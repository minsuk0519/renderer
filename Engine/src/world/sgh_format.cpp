#include <world/sgh_format.hpp>
#include "sgh_internal.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <vector>

#include <system/logger.hpp>

static_assert(std::endian::native == std::endian::little);

namespace sgh
{
	static_assert(GROUP_MAX >= 1 && GROUP_MAX <= 65535);
	static_assert(NODE_WIDTH == 8);

	namespace
	{
#if ENGINE_VALIDATOR_ON
		void defaultAssertHandler(const char* expr, const char* file, int line)
		{
			std::fprintf(stderr, "[sgh] invariant failed: %s (%s:%d)\n", expr, file, line);
			std::abort();
		}

#endif // ENGINE_VALIDATOR_ON
		bool isEmptyLaneBox(const FloatBox& box)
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

		bool isFiniteOrderedBox(const FloatBox& box)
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

		template <typename T>
		T takeValue(const std::vector<uint8_t>& bytes, size_t& cursor)
		{
			T v{};
			std::memcpy(&v, bytes.data() + cursor, sizeof(T));
			cursor += sizeof(T);
			return v;
		}

		std::string readHeader(const std::vector<uint8_t>& bytes, File& file)
		{
			if (bytes.size() < HEADER_SIZE + SECTION_COUNT * SECTION_ENTRY_SIZE)
			{
				return "file is smaller than the header and section table";
			}
			constexpr uint8_t MAGIC[4] = { 'S', 'G', 'H', 0 };
			if (std::memcmp(bytes.data(), MAGIC, sizeof(MAGIC)) != 0)
			{
				return "bad magic";
			}

			size_t cursor = 4;
			file.version = takeValue<uint32_t>(bytes, cursor);
			if (file.version != FILE_VERSION)
			{
				return std::format("unsupported version {}", file.version);
			}
			file.configHash = takeValue<uint64_t>(bytes, cursor);
			file.levelId = takeValue<uint32_t>(bytes, cursor);
			file.quantShift = takeValue<uint32_t>(bytes, cursor);
			if (file.quantShift > QUANT_SHIFT_MAX)
			{
				return std::format("header quantShift exceeds {}", QUANT_SHIFT_MAX);
			}
			for (int a = 0; a < 3; ++a)
			{
				file.origin[a] = takeValue<int64_t>(bytes, cursor);
			}
			const uint32_t reservedZero = takeValue<uint32_t>(bytes, cursor);
			file.instanceCount = takeValue<uint32_t>(bytes, cursor);
			file.groupCount = takeValue<uint32_t>(bytes, cursor);
			file.nodeCount = takeValue<uint32_t>(bytes, cursor);
			file.rootRef = takeValue<uint32_t>(bytes, cursor);
			file.maxDepth = takeValue<uint32_t>(bytes, cursor);
			file.rootBox = takeValue<FloatBox>(bytes, cursor);
			const uint32_t sectionCount = takeValue<uint32_t>(bytes, cursor);
			if (sectionCount != SECTION_COUNT)
			{
				return std::format("unexpected section count {}", sectionCount);
			}
			file.headerCrc = takeValue<uint32_t>(bytes, cursor);
			SGH_VERIFY(cursor == HEADER_SIZE);

			for (SectionEntry& entry : file.sections)
			{
				entry = takeValue<SectionEntry>(bytes, cursor);
			}
			if (file.headerCrc != headerCrcOf(bytes))
			{
				return "header crc mismatch";
			}
			if (reservedZero != 0)
			{
				return "header reserved field is not zero";
			}
			if (file.maxDepth > file.nodeCount)
			{
				return "header maxDepth exceeds node count";
			}
			return {};
		}

		template <typename T>
		std::string decodeSection(const std::vector<uint8_t>& bytes, const File& file, SectionId id, uint64_t count, std::vector<T>& out)
		{
			const uint32_t index = static_cast<uint32_t>(id);
			const SectionEntry& entry = file.sections[index];
			if (entry.offset > bytes.size() || entry.size > bytes.size() - entry.offset)
			{
				return std::format("section {} exceeds the file size", index);
			}
			if (entry.alignment != sectionAlignment(id))
			{
				return std::format("section {} has unexpected alignment {}", index, entry.alignment);
			}
			if (entry.offset % entry.alignment != 0)
			{
				return std::format("section {} offset is misaligned", index);
			}
			if (entry.size != count * sizeof(T))
			{
				return std::format("section {} has unexpected size {}", index, entry.size);
			}
			const size_t offset = static_cast<size_t>(entry.offset);
			const size_t size = static_cast<size_t>(entry.size);
			if (crc32(bytes.data() + offset, size) != entry.crc)
			{
				return std::format("section {} CRC mismatch", index);
			}
			out.resize(static_cast<size_t>(count));
			if (size != 0)
			{
				std::memcpy(out.data(), bytes.data() + offset, size);
			}
			return {};
		}

		std::string readSections(const std::vector<uint8_t>& bytes, File& file)
		{
			std::string error;
			const auto decode = [&](SectionId id, uint64_t count, auto& out)
			{
				if (error.empty())
				{
					error = decodeSection(bytes, file, id, count, out);
				}
			};

			decode(SectionId::Nodes, file.nodeCount, file.nodes);
			decode(SectionId::InstanceBoxes, file.instanceCount, file.instanceBoxes);
			decode(SectionId::InstanceCullFlags, file.instanceCount, file.cullFlags);
			decode(SectionId::GroupSlotBegin, static_cast<uint64_t>(file.groupCount) + 1, file.groupSlotBegin);
			decode(SectionId::GroupLevel, file.groupCount, file.groupLevel);
			decode(SectionId::SlotInstance, file.instanceCount, file.slotInstance);
			decode(SectionId::SlotKey, file.instanceCount, file.slotKey);
			decode(SectionId::KeyToSlot, file.instanceCount, file.keyToSlot);
			decode(SectionId::GroupBoxes, file.groupCount, file.groupBoxes);
			return error;
		}

		bool laneRangesMatchChild(const File& file, const Node& node, uint32_t k)
		{
			const uint32_t ref = node.childRef[k];
			const bool noGroups = node.groupBegin[k] == node.groupBegin[k + 1];
			const bool noLeaves = node.leafBegin[k] == node.leafBegin[k + 1];
			if (ref == CHILD_EMPTY)
			{
				return noGroups && noLeaves;
			}
			if (isNodeRef(ref))
			{
				const Node& child = file.nodes[ref];
				return child.groupBegin[0] == node.groupBegin[k]
					&& child.groupBegin[NODE_WIDTH] == node.groupBegin[k + 1]
					&& child.leafBegin[0] == node.leafBegin[k]
					&& child.leafBegin[NODE_WIDTH] == node.leafBegin[k + 1];
			}
			if ((ref & CHILD_LEAF_BIT) != 0)
			{
				const uint32_t g = ref & ~CHILD_LEAF_BIT;
				return node.groupBegin[k] == g && node.groupBegin[k + 1] == g + 1 && noLeaves;
			}
			const uint32_t slot = ref & ~CHILD_INST_BIT;
			return node.leafBegin[k] == slot && node.leafBegin[k + 1] == slot + 1 && noGroups;
		}

		using BoxBits = std::array<uint32_t, sizeof(FloatBox) / sizeof(uint32_t)>;

		bool sameBoxBits(const FloatBox& a, const FloatBox& b)
		{
			return std::bit_cast<BoxBits>(a) == std::bit_cast<BoxBits>(b);
		}

		std::string checkNode(const File& file, uint32_t n)
		{
			const Node& node = file.nodes[n];
			for (uint32_t k = 0; k < NODE_WIDTH; ++k)
			{
				const uint32_t ref = node.childRef[k];
				const FloatBox box = laneBox(node, k);
				if (ref == CHILD_EMPTY)
				{
					if (!isEmptyLaneBox(box))
					{
						return std::format("node {} lane {} is empty without an inverted box", n, k);
					}
				}
				else
				{
					if (!isValidChildRef(ref, n, file.nodeCount, file.groupCount, file.instanceCount))
					{
						return std::format("node {} lane {} has an invalid child ref {}", n, k, ref);
					}
					if (!isFiniteOrderedBox(box))
					{
						return std::format("node {} lane {} has a non-finite or inverted box", n, k);
					}
					if ((ref & CHILD_LEAF_BIT) != 0 && !sameBoxBits(box, file.groupBoxes[ref & ~CHILD_LEAF_BIT]))
					{
						return std::format("node {} lane {} box differs from its group box", n, k);
					}
				}
				if (node.groupBegin[k] > node.groupBegin[k + 1] || node.leafBegin[k] > node.leafBegin[k + 1])
				{
					return std::format("node {} lane {} boundaries are not monotonic", n, k);
				}
				if (!laneRangesMatchChild(file, node, k))
				{
					return std::format("node {} lane {} ranges do not match its child", n, k);
				}
			}
			if (node.groupBegin[NODE_WIDTH] > file.groupCount)
			{
				return std::format("node {} group boundaries exceed the group count", n);
			}
			if (node.leafBegin[0] < file.groupSlotBegin.back() || node.leafBegin[NODE_WIDTH] > file.instanceCount)
			{
				return std::format("node {} leaf boundaries are outside the leaf slot range", n);
			}
			if (n == 0
				&& (node.groupBegin[0] != 0
					|| node.groupBegin[NODE_WIDTH] != file.groupCount
					|| node.leafBegin[0] != file.groupSlotBegin.back()
					|| node.leafBegin[NODE_WIDTH] != file.instanceCount))
			{
				return "root node boundaries do not span every group and leaf slot";
			}
			return {};
		}

		std::string checkEmptyStructure(const File& file)
		{
			if (file.nodeCount != 0)
			{
				return "empty file declares nodes";
			}
			if (file.groupCount != 0)
			{
				return "empty file declares groups";
			}
			if (file.rootRef != CHILD_EMPTY)
			{
				return "empty file root ref is not the empty ref";
			}
			if (!isEmptyLaneBox(file.rootBox))
			{
				return "empty file root box is not the empty box";
			}
			if (file.groupSlotBegin.size() != 1 || file.groupSlotBegin[0] != 0)
			{
				return "empty file group slot table must hold the single entry 0";
			}
			return {};
		}

		FloatBox rootContentBox(const File& file)
		{
			FloatBox content = emptyLaneBox();
			if (isNodeRef(file.rootRef))
			{
				const Node& root = file.nodes[file.rootRef];
				for (uint32_t k = 0; k < NODE_WIDTH; ++k)
				{
					if (root.childRef[k] != CHILD_EMPTY)
					{
						content = unionFloatBox(content, laneBox(root, k));
					}
				}
				return content;
			}

			if ((file.rootRef & CHILD_LEAF_BIT) != 0)
			{
				return file.groupBoxes[file.rootRef & ~CHILD_LEAF_BIT];
			}
			return unionFloatBox(content, file.instanceBoxes[file.rootRef & ~CHILD_INST_BIT]);
		}

		std::string checkStructure(const File& file)
		{
			if (file.instanceCount == 0)
			{
				return checkEmptyStructure(file);
			}
			if (file.nodeCount > 0)
			{
				if (file.rootRef != 0)
				{
					return "root ref must be node 0 when nodes exist";
				}
			}
			else if (!isValidChildRef(file.rootRef, 0, 0, file.groupCount, file.instanceCount))
			{
				return "root ref is not a valid group or instance";
			}
			if (!isFiniteOrderedBox(file.rootBox))
			{
				return "root box is non-finite or inverted";
			}
			for (uint32_t slot = 0; slot < file.instanceCount; ++slot)
			{
				if (!isFiniteOrderedBox(file.instanceBoxes[slot]))
				{
					return std::format("instance box {} is non-finite or inverted", slot);
				}
			}

			if (file.groupSlotBegin.front() != 0)
			{
				return "group slot table does not start at 0";
			}
			for (size_t g = 1; g < file.groupSlotBegin.size(); ++g)
			{
				if (file.groupSlotBegin[g - 1] > file.groupSlotBegin[g])
				{
					return "group slot table is decreasing";
				}
				const uint32_t span = file.groupSlotBegin[g] - file.groupSlotBegin[g - 1];
				if (span < 2 || span > GROUP_MAX)
				{
					return std::format("group {} has {} members, outside [2, {}]", g - 1, span, GROUP_MAX);
				}
			}
			if (file.groupSlotBegin.back() > file.instanceCount)
			{
				return "group slot table exceeds the instance count";
			}
			for (uint32_t g = 0; g < file.groupCount; ++g)
			{
				if (!isFiniteOrderedBox(file.groupBoxes[g]))
				{
					return std::format("group box {} is non-finite or inverted", g);
				}
				FloatBox memberUnion = emptyLaneBox();
				for (uint32_t slot = file.groupSlotBegin[g]; slot < file.groupSlotBegin[static_cast<size_t>(g) + 1]; ++slot)
				{
					memberUnion = unionFloatBox(memberUnion, file.instanceBoxes[slot]);
				}
				if (!sameBoxBits(file.groupBoxes[g], memberUnion))
				{
					return std::format("group box {} is not the union of its members", g);
				}
			}
			if (file.nodeCount == 0 && (file.rootRef & CHILD_LEAF_BIT) == 0
				&& (file.rootRef & ~CHILD_INST_BIT) < file.groupSlotBegin.back())
			{
				return "instance root slot lies inside the group slot range";
			}

			std::vector<uint8_t> hasParent(file.nodeCount, 0);
			std::vector<uint32_t> depth(file.nodeCount, 0);
			if (file.nodeCount > 0)
			{
				depth[0] = 1;
			}
			uint32_t treeDepth = 0;
			for (uint32_t n = 0; n < file.nodeCount; ++n)
			{
				std::string error = checkNode(file, n);
				if (!error.empty())
				{
					return error;
				}
				treeDepth = (std::max)(treeDepth, depth[n]);
				for (const uint32_t ref : file.nodes[n].childRef)
				{
					if (!isNodeRef(ref))
					{
						continue;
					}
					if (hasParent[ref] != 0)
					{
						return std::format("node {} has more than one parent", ref);
					}
					hasParent[ref] = 1;
					depth[ref] = depth[n] + 1;
				}
			}
			for (uint32_t n = 1; n < file.nodeCount; ++n)
			{
				if (hasParent[n] == 0)
				{
					return std::format("node {} is unreachable", n);
				}
			}
			if (file.maxDepth != treeDepth)
			{
				return "header maxDepth does not match the tree";
			}

			for (size_t i = 0; i < file.keyToSlot.size(); ++i)
			{
				if (i > 0 && file.keyToSlot[i - 1].key >= file.keyToSlot[i].key)
				{
					return "key table is not strictly increasing";
				}
				if (file.keyToSlot[i].slot >= file.instanceCount)
				{
					return "key table slot is out of range";
				}
				if (file.keyToSlot[i].zero != 0)
				{
					return "key table padding is not zero";
				}
				if (file.slotKey[file.keyToSlot[i].slot] != file.keyToSlot[i].key)
				{
					return "key table disagrees with the slot key table";
				}
			}
			if (!sameBoxBits(file.rootBox, rootContentBox(file)))
			{
				return "header rootBox is not the union of the root's content";
			}
			return {};
		}
	}

	namespace
	{
		thread_local BuildFailureCounter* t_buildFailureCounter = nullptr;
	}

	BuildFailureCounter* currentBuildFailureCounter()
	{
		return t_buildFailureCounter;
	}

	void setCurrentBuildFailureCounter(BuildFailureCounter* counter)
	{
		t_buildFailureCounter = counter;
	}

	void countBuildFailure()
	{
		if (t_buildFailureCounter != nullptr)
		{
			t_buildFailureCounter->fetch_add(1, std::memory_order_relaxed);
		}
	}

#if ENGINE_VALIDATOR_ON
	AssertHandler g_assertHandler = &defaultAssertHandler;
#else
	void invariantFailed(const char* expr, const char* file, int line)
	{
		TC_LOG_ERROR(std::format("[SpatialHierarchy] invariant failed: {} ({}:{})", expr, file, line).c_str());
		TC_ASSERT(false);
	}
#endif // ENGINE_VALIDATOR_ON

	uint64_t fnv1a64(const uint8_t* data, size_t size, uint64_t seed)
	{
		uint64_t h = seed;
		for (size_t i = 0; i < size; ++i)
		{
			h ^= static_cast<uint64_t>(data[i]);
			h *= 0x100000001b3ull;
		}
		return h;
	}

	uint32_t crc32(const uint8_t* data, size_t size)
	{
		uint32_t crc = 0xFFFFFFFFu;
		for (size_t i = 0; i < size; ++i)
		{
			crc ^= static_cast<uint32_t>(data[i]);
			for (int b = 0; b < 8; ++b)
			{
				const uint32_t mask = 0u - (crc & 1u);
				crc = (crc >> 1) ^ (0xEDB88320u & mask);
			}
		}
		return crc ^ 0xFFFFFFFFu;
	}

	uint32_t headerCrcOf(const std::vector<uint8_t>& bytes)
	{
		SGH_VERIFY(bytes.size() >= HEADER_SIZE + SECTION_TABLE_SIZE);
		if (bytes.size() < HEADER_SIZE + SECTION_TABLE_SIZE)
		{
			return 0;
		}
		std::vector<uint8_t> covered(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(HEADER_CRC_OFFSET));
		covered.insert(covered.end(), bytes.begin() + static_cast<std::ptrdiff_t>(HEADER_SIZE),
			bytes.begin() + static_cast<std::ptrdiff_t>(HEADER_SIZE + SECTION_TABLE_SIZE));
		return crc32(covered.data(), covered.size());
	}

#if ENGINE_VALIDATOR_ON
	void setAssertHandler(AssertHandler handler)
	{
		g_assertHandler = (handler != nullptr) ? handler : &defaultAssertHandler;
	}

#endif // ENGINE_VALIDATOR_ON
	uint64_t hashBytes(const std::vector<uint8_t>& bytes)
	{
		return fnv1a64(bytes.data(), bytes.size());
	}

	ReadResult readFile(const std::vector<uint8_t>& bytes)
	{
		ReadResult result;
		result.error = readHeader(bytes, result.file);
		if (result.error.empty())
		{
			result.error = readSections(bytes, result.file);
		}
		if (result.error.empty())
		{
			result.error = checkStructure(result.file);
		}
		result.ok = result.error.empty();
		return result;
	}
}
