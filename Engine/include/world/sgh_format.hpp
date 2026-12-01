#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>
#include <vector>

#include <system/defines.hpp>

#ifndef USE_WAVE64
#define USE_WAVE64 0
#endif

namespace sgh
{
	constexpr uint32_t CULL_FLAG_CAST_SHADOW = 1u;

#if USE_WAVE64
	constexpr uint32_t GROUP_MAX = 64;
#else
	constexpr uint32_t GROUP_MAX = 32;
#endif
	constexpr uint32_t CHILD_LEAF_BIT = 0x80000000u;
	constexpr uint32_t CHILD_INST_BIT = 0x40000000u;
	constexpr uint32_t CHILD_EMPTY = 0xFFFFFFFFu;
	constexpr uint32_t NODE_WIDTH = 8;
	constexpr uint32_t FILE_VERSION = 7;
	constexpr uint32_t SECTION_COUNT = 9;
	constexpr uint32_t HEADER_SIZE = 104;
	constexpr uint32_t SECTION_ENTRY_SIZE = 24;

	enum class SectionId : uint32_t
	{
		Nodes,
		InstanceBoxes,
		InstanceCullFlags,
		GroupSlotBegin,
		GroupLevel,
		SlotInstance,
		SlotKey,
		KeyToSlot,
		GroupBoxes
	};

	struct FloatBox
	{
		float mn[3] = {};
		float mx[3] = {};
	};
	static_assert(sizeof(FloatBox) == 24);

	struct alignas(64) Node
	{
		float minX[NODE_WIDTH] = {};
		float minY[NODE_WIDTH] = {};
		float minZ[NODE_WIDTH] = {};
		float maxX[NODE_WIDTH] = {};
		float maxY[NODE_WIDTH] = {};
		float maxZ[NODE_WIDTH] = {};
		uint32_t childRef[NODE_WIDTH] = {};
		uint32_t groupBegin[NODE_WIDTH + 1] = {};
		uint32_t leafBegin[NODE_WIDTH + 1] = {};
		uint32_t reserved[6] = {};
	};
	static_assert(sizeof(Node) == 320);
	static_assert(alignof(Node) == 64);
	static_assert(offsetof(Node, minX) == 0);
	static_assert(offsetof(Node, minY) == 32);
	static_assert(offsetof(Node, minZ) == 64);
	static_assert(offsetof(Node, maxX) == 96);
	static_assert(offsetof(Node, maxY) == 128);
	static_assert(offsetof(Node, maxZ) == 160);
	static_assert(offsetof(Node, childRef) == 192);
	static_assert(offsetof(Node, groupBegin) == 224);
	static_assert(offsetof(Node, leafBegin) == 260);
	static_assert(offsetof(Node, reserved) == 296);

	struct KeySlot
	{
		uint64_t key = 0;
		uint32_t slot = 0;
		uint32_t zero = 0;
	};
	static_assert(sizeof(KeySlot) == 16);
	static_assert(std::has_unique_object_representations_v<KeySlot>);

	struct SectionEntry
	{
		uint64_t offset = 0;
		uint64_t size = 0;
		uint32_t crc = 0;
		uint32_t alignment = 0;
	};
	static_assert(sizeof(SectionEntry) == SECTION_ENTRY_SIZE);
	static_assert(std::has_unique_object_representations_v<SectionEntry>);

	struct File
	{
		uint32_t version = 0;
		uint64_t configHash = 0;
		uint32_t levelId = 0;
		uint32_t quantShift = 0;
		int64_t origin[3] = {};
		uint32_t instanceCount = 0;
		uint32_t groupCount = 0;
		uint32_t nodeCount = 0;
		uint32_t rootRef = 0;
		uint32_t maxDepth = 0;
		FloatBox rootBox;
		uint32_t headerCrc = 0;
		SectionEntry sections[SECTION_COUNT] = {};
		std::vector<Node> nodes;
		std::vector<FloatBox> instanceBoxes;
		std::vector<uint32_t> cullFlags;
		std::vector<uint32_t> groupSlotBegin;
		std::vector<uint32_t> groupLevel;
		std::vector<uint32_t> slotInstance;
		std::vector<uint64_t> slotKey;
		std::vector<KeySlot> keyToSlot;
		std::vector<FloatBox> groupBoxes;
	};

	struct ReadResult
	{
		bool ok = false;
		std::string error;
		File file;
	};

#if ENGINE_VALIDATOR_ON
	using AssertHandler = void(*)(const char* expr, const char* file, int line);

	void setAssertHandler(AssertHandler handler);
#endif // ENGINE_VALIDATOR_ON
	uint64_t hashBytes(const std::vector<uint8_t>& bytes);
	ReadResult readFile(const std::vector<uint8_t>& bytes);
}
