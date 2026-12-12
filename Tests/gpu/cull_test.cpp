#include "cull_test.hpp"

#include "cull_compare.hpp"

#include <render/camera.hpp>
#include <render/cull_debug.hpp>
#include <render/mesh.hpp>
#include <render/shader_defines.hpp>
#include <render/transform.hpp>
#include <system/config.hpp>
#include <system/logger.hpp>
#include <world/object.hpp>
#include <world/world.hpp>

#include <Windows.h>
#include <DirectXMath.h>

#if ENGINE_USE_MS
#include <render/pipelinestate.hpp>
#include <render/renderer.hpp>
#endif // ENGINE_USE_MS

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace culltest
{
	using culldebug::frameCapture;
	using culldebug::nodeDeferMode;
	using culldebug::switches;

	namespace
	{
		constexpr uint WARMUP_FRAMES = 10;
		constexpr uint FRAME_LIMIT = 2000;
		constexpr uint COMPARE_FRAME_LIMIT = 3000;
		constexpr size_t MAX_PRINTED_ITEMS = 32;
		constexpr size_t MAX_PRINTED_REASONS = 8;
		constexpr uint HOLD_A_FRAMES = 4;
		constexpr uint STEADY_SETTLE_FRAMES = 4;
		constexpr float POSE_ALIGNMENT_MIN = 0.999f;
		constexpr float MIN_DIRECTION_LENGTH = 1e-6f;
		constexpr float T1_CAMERA_Y = -0.4f;
		constexpr std::array<float, 3> T1_POSE_Z = { 0.9f, 2.0f, 6.0f };
		constexpr std::array<float, 3> T2A_DISTANCES = { 0.5f, 0.6f, 0.7f };
		constexpr std::array<float, 6> T2B_LIFTS = { 0.15f, 0.2f, 0.25f, 0.3f, 0.35f, 0.4f };
		constexpr float T2B_DISTANCE = 0.6f;
		constexpr float T2_POSE_B_LIFT = 1.0f;

		constexpr uint INSTANCE_SHIFT = 16;
		constexpr uint SNAPSHOT = cullslots::STAT_PASS1_SNAPSHOT_BASE_SLOT;

		constexpr uint TINY_NODE_CAPACITY = 16;
		constexpr uint TINY_CLUSTER_CAPACITY = 64;
		constexpr uint TINY_DEFERRED_CAPACITY = 1;
		constexpr uint TINY_VISIBLE_CAPACITY = 32;
		constexpr uint SINGLE_CLUSTER_CAPACITY = 1;

		constexpr const char* MODE_ENV = "CULLTEST_MODE";
		constexpr const char* BASELINE_FILE_ENV = "CULLTEST_BASELINE_FILE";
		constexpr const char* BASELINE_WRITE_MODE = "baseline-write";
		constexpr const char* BASELINE_COMPARE_MODE = "baseline-compare";
		constexpr const char* MESH_EQUIVALENCE_MODE = "mesh-equivalence";
		constexpr uint BASELINE_SETTLE_FRAMES = 8;
		constexpr std::array<const char*, 2> BASELINE_VARIANT_NAMES = { "production", "nodeHzbOff" };
		constexpr std::array<uint, 3> COMPARE_SEED_DEPTHS = { 0, 1, 2 };
		constexpr std::array<uint, 2> COMPARE_GROUPS = { 512, 8192 };
		constexpr std::array<uint, 3> COMPARE_BATCHES = { 8, 32, 128 };

		enum RESULT
		{
			RESULT_PASS,
			RESULT_FAIL,
			RESULT_SETUP_NOT_MET,
			RESULT_SETUP_ERROR,
		};

		struct cameraPose
		{
			DirectX::XMFLOAT3 position{};
			DirectX::XMFLOAT3 direction{ 0.0f, 0.0f, -1.0f };
		};

		struct framePlan
		{
			cameraPose pose;
			switches frameSwitches;
		};

		using runCallback = std::function<void(const std::vector<frameCapture>&, bool)>;

		struct mainPostPair
		{
			cameraPose a;
			cameraPose b;
			bool valid = false;
		};

		struct sceneRoles
		{
			bool hasTarget = false;
			bool hasOccluder = false;
			uint target = 0;
			uint occluder = 0;
			DirectX::XMFLOAT3 targetPosition{};
			DirectX::XMFLOAT3 occluderPosition{};
		};

		struct resultCounts
		{
			uint pass = 0;
			uint fail = 0;
			uint setupNotMet = 0;
			uint setupError = 0;
		};

		struct traversalConfig
		{
			uint seedDepth = 0;
			uint groups = 0;
			uint batch = 0;
		};

		struct baselineEntry
		{
			std::array<std::vector<uint64_t>, 2> survivors;
			std::array<std::vector<uint>, 2> instances;
			bool seen = false;
		};

		using baselineKey = std::pair<size_t, std::string>;
		using baselineMap = std::map<baselineKey, baselineEntry>;

		struct compareAccumulator
		{
			uint captures = 0;
			uint mismatched = 0;
			std::vector<std::string> reasons;
		};

		struct discardSpec
		{
			std::string name;
			cameraPose pose;
			std::vector<switches> captureSwitches;
			std::function<RESULT(const std::vector<frameCapture>&, std::string&)> evaluate;
		};

		struct harnessState
		{
			bool finished = false;
			bool completed = false;
			uint frameCount = 0;
			uint warmupRemaining = WARMUP_FRAMES;
			std::vector<framePlan> runFrames;
			size_t runCursor = 0;
			bool runPoseOk = true;
			std::vector<frameCapture> runCaptures;
			runCallback onRunComplete;
			sceneRoles roles;
			mainPostPair pair;
			resultCounts results;
			std::string modeName;
			std::string baselineFile;
			std::vector<cameraPose> baselinePoses;
			std::vector<std::string> baselineLines;
			bool baselineComplete = true;
			baselineMap baseline;
			std::vector<traversalConfig> compareConfigs;
			compareAccumulator compare;
			std::vector<discardSpec> discardSpecs;
			std::vector<cameraPose> meshPoses;
			size_t meshRunsEvaluated = 0;
			size_t meshRunsPassed = 0;
			bool meshBunnyAndTerrainPassed = false;
		};

		harnessState& harness()
		{
			static harnessState state;
			return state;
		}

		void logLine(const std::string& text)
		{
			const std::string line = "[CullTest] " + text;
			TC_LOG_INFO(line.c_str());
		}

		const char* resultName(RESULT result)
		{
			switch (result)
			{
			case RESULT_PASS:
				return "PASS";
			case RESULT_FAIL:
				return "FAIL";
			case RESULT_SETUP_NOT_MET:
				return "SETUP_NOT_MET";
			case RESULT_SETUP_ERROR:
				return "SETUP_ERROR";
			}
			return "UNKNOWN";
		}

		void recordResult(RESULT result)
		{
			switch (result)
			{
			case RESULT_PASS:
				++harness().results.pass;
				break;
			case RESULT_FAIL:
				++harness().results.fail;
				break;
			case RESULT_SETUP_NOT_MET:
				++harness().results.setupNotMet;
				break;
			case RESULT_SETUP_ERROR:
				++harness().results.setupError;
				break;
			}
		}

		void reportResult(const std::string& text, RESULT result)
		{
			recordResult(result);
			logLine(std::format("{} RESULT={}", text, resultName(result)));
		}

		uint frameLimit()
		{
			return harness().modeName == BASELINE_COMPARE_MODE ? COMPARE_FRAME_LIMIT : FRAME_LIMIT;
		}

		uint instanceOf(uint packedEntry)
		{
			return packedEntry >> INSTANCE_SHIFT;
		}

		uint64_t pairKey(uint high, uint low)
		{
			return (static_cast<uint64_t>(high) << 32) | low;
		}

		uint keyHigh(uint64_t key)
		{
			return static_cast<uint>(key >> 32);
		}

		uint keyLow(uint64_t key)
		{
			return static_cast<uint>(key & 0xFFFFFFFFull);
		}

		std::string formatPairs(const std::vector<uint64_t>& keys)
		{
			std::string text = "[";
			const size_t shown = (std::min)(keys.size(), MAX_PRINTED_ITEMS);
			for (size_t i = 0; i < shown; ++i)
			{
				text += std::format("{}({},{})", i == 0 ? "" : " ", keyHigh(keys[i]), keyLow(keys[i]));
			}
			if (keys.size() > shown)
			{
				text += std::format(" ...+{}", keys.size() - shown);
			}
			text += "]";
			return text;
		}

		void logPairSet(const std::string& label, const std::vector<uint64_t>& keys)
		{
			if (!keys.empty())
			{
				logLine(std::format("  {} {}", label, formatPairs(keys)));
			}
		}

		std::vector<uint64_t> clusterKeysOf(uint instance, const std::vector<uint>& clusters)
		{
			std::vector<uint64_t> keys;
			keys.reserve(clusters.size());
			for (const uint cluster : clusters)
			{
				keys.push_back(pairKey(instance, cluster));
			}
			return keys;
		}

		void appendDrawnKeys(std::vector<uint64_t>& keys, const std::vector<std::array<uint, 3>>& entries, bool survivedOnly)
		{
			for (const std::array<uint, 3>& entry : entries)
			{
				if (!survivedOnly || (entry[2] & culltestcapture::FLAG_SURVIVED) != 0)
				{
					keys.push_back(pairKey(entry[0], entry[1]));
				}
			}
		}

		std::vector<uint64_t> sortedPassKeys(const std::vector<std::array<uint, 3>>& entries, bool survivedOnly)
		{
			std::vector<uint64_t> keys;
			appendDrawnKeys(keys, entries, survivedOnly);
			std::sort(keys.begin(), keys.end());
			return keys;
		}

		std::vector<uint64_t> sortedDrawnKeys(const frameCapture& capture, bool survivedOnly)
		{
			std::vector<uint64_t> keys;
			keys.reserve(capture.mainDrawn.size() + capture.postDrawn.size());
			appendDrawnKeys(keys, capture.mainDrawn, survivedOnly);
			appendDrawnKeys(keys, capture.postDrawn, survivedOnly);
			std::sort(keys.begin(), keys.end());
			return keys;
		}

		std::vector<uint64_t> uniqueCandidateKeys(const frameCapture& capture)
		{
			std::vector<uint64_t> keys = sortedDrawnKeys(capture, false);
			keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
			return keys;
		}

		std::vector<uint> instanceClusters(const std::vector<std::array<uint, 3>>& entries, uint instance, uint requiredFlag)
		{
			std::vector<uint> clusters;
			for (const std::array<uint, 3>& entry : entries)
			{
				if (entry[0] == instance && (entry[2] & requiredFlag) == requiredFlag)
				{
					clusters.push_back(entry[1]);
				}
			}
			std::sort(clusters.begin(), clusters.end());
			return clusters;
		}

		std::vector<uint> uniqueSorted(std::vector<uint> values)
		{
			std::sort(values.begin(), values.end());
			values.erase(std::unique(values.begin(), values.end()), values.end());
			return values;
		}

		std::vector<uint> sortedDifference(const std::vector<uint>& a, const std::vector<uint>& b)
		{
			std::vector<uint> difference;
			std::set_difference(a.begin(), a.end(), b.begin(), b.end(), std::back_inserter(difference));
			return difference;
		}

		std::vector<uint> sortedIntersection(const std::vector<uint>& a, const std::vector<uint>& b)
		{
			std::vector<uint> intersection;
			std::set_intersection(a.begin(), a.end(), b.begin(), b.end(), std::back_inserter(intersection));
			return intersection;
		}

		std::vector<uint64_t> keyDifference(const std::vector<uint64_t>& a, const std::vector<uint64_t>& b)
		{
			std::vector<uint64_t> difference;
			std::set_difference(a.begin(), a.end(), b.begin(), b.end(), std::back_inserter(difference));
			return difference;
		}

		std::vector<uint> instanceIds(const std::vector<uint>& packedEntries)
		{
			std::vector<uint> ids;
			ids.reserve(packedEntries.size());
			for (const uint packedEntry : packedEntries)
			{
				ids.push_back(instanceOf(packedEntry));
			}
			std::sort(ids.begin(), ids.end());
			return ids;
		}

		bool containsId(const std::vector<uint>& sortedIds, uint id)
		{
			return std::binary_search(sortedIds.begin(), sortedIds.end(), id);
		}

		bool sameMultiset(const std::vector<uint64_t>& a, const std::vector<uint64_t>& b)
		{
			const pairDiff diff = comparePairMultisets(a, b);
			return diff.missing.empty() && diff.extra.empty() && a.size() == b.size();
		}

		size_t survivedCount(const std::vector<std::array<uint, 3>>& entries)
		{
			return static_cast<size_t>(std::count_if(entries.begin(), entries.end(),
				[](const std::array<uint, 3>& entry) { return (entry[2] & culltestcapture::FLAG_SURVIVED) != 0; }));
		}

		void requireCheck(bool condition, std::string_view reason, bool& ok, std::string& reasons)
		{
			if (!condition)
			{
				ok = false;
				reasons += " ";
				reasons += reason;
			}
		}

		std::string reasonsSuffix(const std::string& reasons)
		{
			return reasons.empty() ? std::string() : " reasons:" + reasons;
		}

		uint headerWord(const frameCapture& capture, uint byteOffset)
		{
			return capture.traversalHeader[byteOffset / sizeof(uint)];
		}

		uint storedCount(uint written, uint capacity)
		{
			return (std::min)(written, capacity);
		}

		bool clusterEntriesWellFormed(const std::vector<uint>& entries)
		{
			return std::all_of(entries.begin(), entries.end(), [](uint entry)
				{
					return entry != traversal::NOT_READY && (entry >> traversal::CLUSTER_INSTANCE_SHIFT) < MAX_OBJECTS;
				});
		}

		bool deferredEntriesWellFormed(const std::vector<uint>& entries)
		{
			const uint aboveRetestMask = ~((traversal::NODE_RETEST_BIT << 1) - 1u);
			const uint nodeMask = (1u << traversal::NODE_INDEX_BITS) - 1u;
			const uint instanceMask = (1u << traversal::INSTANCE_BITS) - 1u;
			for (const uint entry : entries)
			{
				const bool retest = (entry & traversal::NODE_RETEST_BIT) != 0;
				const bool highBitsClear = (entry & aboveRetestMask) == 0;
				const bool nodeInRange = (entry & nodeMask) < MAX_DAG_BVH_NODES;
				const bool instanceInRange = ((entry >> traversal::NODE_INSTANCE_SHIFT) & instanceMask) < MAX_OBJECTS;
				if (!retest || !highBitsClear || !nodeInRange || !instanceInRange)
				{
					return false;
				}
			}
			std::vector<uint> sorted = entries;
			std::sort(sorted.begin(), sorted.end());
			return std::adjacent_find(sorted.begin(), sorted.end()) == sorted.end();
		}

		bool occludedClustersRetestedOnce(const frameCapture& capture)
		{
			const std::vector<uint64_t> postKeys = sortedPassKeys(capture.postDrawn, false);
			for (const std::array<uint, 3>& entry : capture.mainDrawn)
			{
				if ((entry[2] & culltestcapture::FLAG_HZB_OCCLUDED) == 0)
				{
					continue;
				}
				const auto range = std::equal_range(postKeys.begin(), postKeys.end(), pairKey(entry[0], entry[1]));
				if (std::distance(range.first, range.second) != 1)
				{
					return false;
				}
			}
			return true;
		}

		uint traversalDropTotal(const frameCapture& capture)
		{
			return capture.stats[dagstats::P1_NODE_QUEUE_DROPPED] + capture.stats[dagstats::P2_NODE_QUEUE_DROPPED]
				+ capture.stats[dagstats::P1_CLUSTER_QUEUE_DROPPED] + capture.stats[dagstats::P2_CLUSTER_QUEUE_DROPPED]
				+ capture.stats[dagstats::P1_DEFER_LIST_FULL] + capture.stats[dagstats::GUARD_REJECTED]
				+ capture.stats[cullslots::STAT_VISIBLE_DROPPED_SLOT] + capture.stats[SNAPSHOT + cullslots::STAT_VISIBLE_DROPPED_SLOT]
				+ capture.stats[dagstats::P1_ITERATION_CAP_HIT] + capture.stats[dagstats::P2_ITERATION_CAP_HIT];
		}

		bool traversalInvariantsHold(const frameCapture& capture, std::string_view label, std::string& reasons)
		{
			bool ok = true;
			const auto check = [&](bool condition, std::string_view reason)
				{
					requireCheck(condition, std::format("{}:{}", label, reason), ok, reasons);
				};

			const uint nodeWrite = headerWord(capture, traversal::HDR_NODE_WRITE);
			const uint nodeRead = headerWord(capture, traversal::HDR_NODE_READ);
			const uint pending = headerWord(capture, traversal::HDR_NODE_PENDING);
			const uint deferred = headerWord(capture, traversal::HDR_DEFERRED_COUNT);
			const uint p1Write = headerWord(capture, traversal::HDR_P1_CLUSTER_WRITE);
			const uint p1Read = headerWord(capture, traversal::HDR_P1_CLUSTER_READ);
			const uint p2Write = headerWord(capture, traversal::HDR_P2_CLUSTER_WRITE);
			const uint p2Read = headerWord(capture, traversal::HDR_P2_CLUSTER_READ);
			const uint nodeStored = storedCount(nodeWrite, capture.nodeQueueCapacity);
			const uint p1Stored = storedCount(p1Write, capture.clusterQueueCapacity);
			const uint p2Stored = storedCount(p2Write, capture.clusterQueueCapacity);
			const uint deferredStored = storedCount(deferred, capture.deferredCapacity);

			check(capture.nodeQueueCapacity <= traversal::NODE_QUEUE_CAPACITY && capture.clusterQueueCapacity <= traversal::CLUSTER_QUEUE_CAPACITY
				&& capture.deferredCapacity <= traversal::DEFERRED_CAPACITY && capture.visibleCapacity <= traversal::RASTER_MAX_GROUPS, "capacityAboveCompileTimeLimit");
			check(pending == 0, "nodesPendingAtEndOfFrame");
			check(nodeRead >= nodeStored, "nodeQueueNotDrained");
			check(p1Read >= p1Stored, "pass1ClusterQueueNotDrained");
			check(p2Read >= p2Stored, "pass2ClusterQueueNotDrained");
			check(capture.stats[dagstats::P2_NODE_QUEUE_DROPPED] == nodeWrite - nodeStored, "pass2NodeDropNotHeaderOverflow");
			check(capture.stats[dagstats::P1_CLUSTER_QUEUE_DROPPED] == p1Write - p1Stored, "pass1ClusterDropNotHeaderOverflow");
			check(capture.stats[dagstats::P2_CLUSTER_QUEUE_DROPPED] == p2Write - p2Stored, "pass2ClusterDropNotHeaderOverflow");
			check(capture.stats[dagstats::P1_DEFER_LIST_FULL] == deferred - deferredStored, "deferListFullNotHeaderOverflow");
			check(capture.stats[dagstats::P1_NODES_HZB_DEFERRED] == deferredStored, "deferredStatNotStoredCount");
			check(capture.pass1ClusterQueue.size() == p1Stored && capture.pass2ClusterQueue.size() == p2Stored && capture.deferredNodes.size() == deferredStored, "readbackSizeMismatch");
			check(clusterEntriesWellFormed(capture.pass1ClusterQueue), "pass1ClusterQueueHoleOrMalformedEntry");
			check(clusterEntriesWellFormed(capture.pass2ClusterQueue), "pass2ClusterQueueHoleOrMalformedEntry");
			check(deferredEntriesWellFormed(capture.deferredNodes), "deferredListHoleMalformedOrDuplicate");
			check(capture.stats[dagstats::GUARD_REJECTED] == 0, "guardRejected");
			check(capture.stats[dagstats::P1_ITERATION_CAP_HIT] == 0 && capture.stats[dagstats::P2_ITERATION_CAP_HIT] == 0, "iterationCapHit");

			check(capture.stats[SNAPSHOT + cullslots::STAT_CLUSTER_CANDIDATE_SLOT] == p1Stored, "pass1ClustersNotProcessedExactlyOnce");
			check(capture.stats[cullslots::STAT_CLUSTER_CANDIDATE_SLOT] == p2Stored, "pass2ClustersNotProcessedExactlyOnce");
			check(capture.stats[dagstats::P2_ITEMS] == nodeStored + p2Stored, "pass2ItemsNotExactlyOnce");
			check(capture.stats[dagstats::P1_ITEMS] >= p1Stored + capture.stats[dagstats::P1_SEED_NODES], "pass1ItemsBelowSeededWork");
			check(capture.stats[dagstats::P1_CLUSTERS_EMITTED] == p1Stored, "pass1EmittedNotEqualPass1QueueStored");
			check(capture.stats[dagstats::P2_CLUSTERS_EMITTED] == p2Stored, "pass2EmittedNotEqualPass2QueueStored");
			check(p2Write >= capture.stats[SNAPSHOT + cullslots::STAT_HZB_OCCLUDED_SLOT], "pass1OccludedClustersNotQueued");

			const uint survivors1 = capture.stats[SNAPSHOT + cullslots::STAT_SURVIVOR_SLOT];
			const uint survivors2 = capture.stats[cullslots::STAT_SURVIVOR_SLOT];
			const uint reserved2 = capture.clusterSize[cullslots::CLUSTER_SIZE_VISIBLE_RESERVED_SLOT];
			const uint drawCount2 = capture.clusterSize[cullslots::CLUSTER_SIZE_DRAW_COUNT_SLOT];
			check(survivors1 <= capture.visibleCapacity && survivors2 <= capture.visibleCapacity, "survivorsAboveVisibleCapacity");
			check(drawCount2 <= traversal::RASTER_MAX_GROUPS, "drawCountAboveDispatchLimit");
			check(capture.clusterSize[cullslots::CLUSTER_SIZE_SURVIVOR_SLOT] == survivors1 + survivors2, "survivorOffsetNotPassSum");
			check(drawCount2 == storedCount(reserved2, capture.visibleCapacity) && drawCount2 == survivors2, "pass2DrawCountMismatch");
			check(capture.stats[cullslots::STAT_VISIBLE_DROPPED_SLOT] == reserved2 - drawCount2, "pass2VisibleDropMismatch");
			check(survivedCount(capture.mainDrawn) == survivors1 && survivedCount(capture.postDrawn) == survivors2, "captureSurvivorsNotSurvivorStat");
			check(repeatedKeys(sortedDrawnKeys(capture, true)).empty(), "survivorDrawnTwice");
			if (capture.stats[dagstats::P2_CLUSTER_QUEUE_DROPPED] == 0)
			{
				check(occludedClustersRetestedOnce(capture), "pass1OccludedClusterNotRetestedExactlyOnce");
			}
			return ok;
		}

		std::string traversalSummary(const frameCapture& capture)
		{
			return std::format("p1Write={} p2Write={} nodeWriteP2={} deferred={} survivors1={} survivors2={} seedP1={} seedP2={} testedP1={} testedP2={} itemsP1={} itemsP2={} deferredStat={} revived={} p2Culled={} drops={} caps=n{}/c{}/d{}/v{}",
				headerWord(capture, traversal::HDR_P1_CLUSTER_WRITE), headerWord(capture, traversal::HDR_P2_CLUSTER_WRITE),
				headerWord(capture, traversal::HDR_NODE_WRITE), headerWord(capture, traversal::HDR_DEFERRED_COUNT),
				capture.stats[SNAPSHOT + cullslots::STAT_SURVIVOR_SLOT], capture.stats[cullslots::STAT_SURVIVOR_SLOT],
				capture.stats[dagstats::P1_SEED_NODES], capture.stats[dagstats::P2_SEED_NODES],
				capture.stats[dagstats::P1_NODES_TESTED], capture.stats[dagstats::P2_NODES_TESTED],
				capture.stats[dagstats::P1_ITEMS], capture.stats[dagstats::P2_ITEMS],
				capture.stats[dagstats::P1_NODES_HZB_DEFERRED], capture.stats[dagstats::P2_NODES_REVIVED], capture.stats[dagstats::P2_NODES_HZB_CULLED],
				traversalDropTotal(capture), capture.nodeQueueCapacity, capture.clusterQueueCapacity, capture.deferredCapacity, capture.visibleCapacity);
		}

		DirectX::XMFLOAT3 offsetPoint(const DirectX::XMFLOAT3& origin, const DirectX::XMFLOAT3& direction, float distance)
		{
			return { origin.x + direction.x * distance, origin.y + direction.y * distance, origin.z + direction.z * distance };
		}

		DirectX::XMFLOAT3 directionBetween(const DirectX::XMFLOAT3& from, const DirectX::XMFLOAT3& to)
		{
			const DirectX::XMVECTOR delta = DirectX::XMVectorSubtract(DirectX::XMLoadFloat3(&to), DirectX::XMLoadFloat3(&from));
			const float length = DirectX::XMVectorGetX(DirectX::XMVector3Length(delta));
			DirectX::XMFLOAT3 direction{};
			if (length > MIN_DIRECTION_LENGTH)
			{
				DirectX::XMStoreFloat3(&direction, DirectX::XMVectorScale(delta, 1.0f / length));
			}
			return direction;
		}

		bool applyPose(const cameraPose& pose)
		{
			const camera* mainCamera = e_globWorld.getMainCam();
			if (mainCamera == nullptr || mainCamera->getTransform() == nullptr)
			{
				return false;
			}
			transform* cameraTransform = mainCamera->getTransform();

			const DirectX::XMVECTOR rawDirection = DirectX::XMLoadFloat3(&pose.direction);
			const float length = DirectX::XMVectorGetX(DirectX::XMVector3Length(rawDirection));
			if (!(length > MIN_DIRECTION_LENGTH))
			{
				return false;
			}
			const DirectX::XMVECTOR direction = DirectX::XMVectorScale(rawDirection, 1.0f / length);
			DirectX::XMFLOAT3 unit{};
			DirectX::XMStoreFloat3(&unit, direction);

			const float pitch = std::asin(std::clamp(unit.y, -1.0f, 1.0f));
			const float yaw = std::atan2(-unit.x, -unit.z);
			cameraTransform->setPosition(DirectX::XMVectorSet(pose.position.x, pose.position.y, pose.position.z, 0.0f));
			cameraTransform->setRotation(DirectX::XMQuaternionRotationRollPitchYaw(pitch, yaw, 0.0f));

			const DirectX::XMVECTOR forward = DirectX::XMVector3Cross(cameraTransform->getUP(), cameraTransform->getRIGHT());
			return DirectX::XMVectorGetX(DirectX::XMVector3Dot(forward, direction)) >= POSE_ALIGNMENT_MIN;
		}

		DirectX::XMFLOAT3 objectPosition(const object& sceneObject)
		{
			DirectX::XMFLOAT3 position{};
			if (sceneObject.getTransform() != nullptr)
			{
				DirectX::XMStoreFloat3(&position, sceneObject.getTransform()->getPosition());
			}
			return position;
		}

		void resolveRoles()
		{
			sceneRoles roles;
			const object* objects = e_globWorld.getObjects();
			const uint objectCount = objects == nullptr ? 0 : e_globWorld.objectNum;
			for (uint i = 0; i < objectCount; ++i)
			{
				const object& candidate = objects[i];
				const mesh* candidateMesh = candidate.getMesh();
				if (candidateMesh == nullptr || candidateMesh->getData() == nullptr)
				{
					continue;
				}
				const bool isBunnyWithDag = candidate.getMeshIdx() == msh::MESH_BUNNY && !candidateMesh->getData()->dag.groups.empty();
				if (!roles.hasTarget && isBunnyWithDag)
				{
					roles.hasTarget = true;
					roles.target = i;
					roles.targetPosition = objectPosition(candidate);
				}
				if (!roles.hasOccluder && candidate.getMeshIdx() == msh::MESH_CUBE)
				{
					roles.hasOccluder = true;
					roles.occluder = i;
					roles.occluderPosition = objectPosition(candidate);
				}
			}
			harness().roles = roles;
			logLine(std::format("roles target={} occluder={}",
				roles.hasTarget ? std::to_string(roles.target) : std::string("missing"),
				roles.hasOccluder ? std::to_string(roles.occluder) : std::string("missing")));
		}

		bool rolesResolved()
		{
			return harness().roles.hasTarget && harness().roles.hasOccluder;
		}

		void scheduleRun(std::vector<framePlan> frames, runCallback onComplete)
		{
			harness().runFrames = std::move(frames);
			harness().runCursor = 0;
			harness().runPoseOk = true;
			harness().runCaptures.clear();
			harness().onRunComplete = std::move(onComplete);
		}

		switches capturing(const switches& base)
		{
			switches captured = base;
			captured.capture = true;
			return captured;
		}

		switches clusterLevelOnly()
		{
			switches clusterLevel;
			clusterLevel.disableNodeHzb = true;
			return clusterLevel;
		}

		switches hzbOff()
		{
			switches unoccluded;
			unoccluded.disableHzb = true;
			return unoccluded;
		}

		switches forcedDefer(nodeDeferMode mode)
		{
			switches forced;
			forced.forceNodeDefer = mode;
			return forced;
		}

		switches withTraversal(switches base, const traversalConfig& config)
		{
			base.overrideTraversal = true;
			base.seedDepth = config.seedDepth;
			base.groups = config.groups;
			base.nodeBatch = config.batch;
			base.clusterBatch = config.batch;
			return base;
		}

		cameraPose t1Pose(float poseZ)
		{
			return { { 0.0f, T1_CAMERA_Y, poseZ }, { 0.0f, 0.0f, -1.0f } };
		}

		void appendSettledCapture(std::vector<framePlan>& frames, const cameraPose& pose, const switches& frameSwitches, uint settleFrames)
		{
			for (uint i = 0; i < settleFrames; ++i)
			{
				frames.push_back({ pose, frameSwitches });
			}
			frames.push_back({ pose, capturing(frameSwitches) });
		}

		std::vector<framePlan> transitionRunFrames(const mainPostPair& pair, const switches& base)
		{
			std::vector<framePlan> frames;
			frames.reserve(static_cast<size_t>(HOLD_A_FRAMES) + STEADY_SETTLE_FRAMES + 2);
			for (uint i = 0; i < HOLD_A_FRAMES; ++i)
			{
				frames.push_back({ pair.a, base });
			}
			frames.push_back({ pair.b, capturing(base) });
			appendSettledCapture(frames, pair.b, base, STEADY_SETTLE_FRAMES);
			return frames;
		}

		mainPostPair poseBLookingAtTarget(const DirectX::XMFLOAT3& poseAPosition, const DirectX::XMFLOAT3& poseADirection, float distance)
		{
			const sceneRoles& roles = harness().roles;
			const DirectX::XMFLOAT3 towardTarget = directionBetween(roles.occluderPosition, roles.targetPosition);
			const DirectX::XMFLOAT3 behindOccluder = offsetPoint(roles.occluderPosition, towardTarget, -distance);
			const DirectX::XMFLOAT3 poseBPosition = offsetPoint(behindOccluder, { 0.0f, 0.0f, 1.0f }, T2_POSE_B_LIFT);

			mainPostPair pair;
			pair.a = { poseAPosition, poseADirection };
			pair.b = { poseBPosition, directionBetween(poseBPosition, roles.targetPosition) };
			pair.valid = true;
			return pair;
		}

		mainPostPair t2aPair(float distance)
		{
			const sceneRoles& roles = harness().roles;
			const DirectX::XMFLOAT3 towardTarget = directionBetween(roles.occluderPosition, roles.targetPosition);
			return poseBLookingAtTarget(offsetPoint(roles.occluderPosition, towardTarget, -distance), towardTarget, distance);
		}

		mainPostPair t2bPair(float lift)
		{
			const sceneRoles& roles = harness().roles;
			const DirectX::XMFLOAT3 towardTarget = directionBetween(roles.occluderPosition, roles.targetPosition);
			const DirectX::XMFLOAT3 behindOccluder = offsetPoint(roles.occluderPosition, towardTarget, -T2B_DISTANCE);
			return poseBLookingAtTarget(offsetPoint(behindOccluder, { 0.0f, 0.0f, 1.0f }, lift), towardTarget, T2B_DISTANCE);
		}

		template <size_t N>
		std::string formatFloats(const std::array<float, N>& values)
		{
			std::string text = "[";
			for (size_t i = 0; i < N; ++i)
			{
				text += std::format("{}{}", i == 0 ? "" : ",", values[i]);
			}
			text += "]";
			return text;
		}

		void finishHarness()
		{
			harness().finished = true;
			harness().completed = true;
			culldebug::editSwitches() = switches{};
			logLine(std::format("SUMMARY pass={} fail={} setupNotMet={} setupError={}",
				harness().results.pass, harness().results.fail, harness().results.setupNotMet, harness().results.setupError));
			PostQuitMessage(0);
		}

		void startT2a();
		void startT2b();
		void startT4();
		void startT4Transition();
		void startT4Forced();
		void startT4ForcedDepths();
		void startT4ForcedOdd();
		void startDiscard();

		void evaluateT1(float poseZ, const std::vector<frameCapture>& captures, bool poseOk)
		{
			const std::string head = std::format("T1 pose={}", poseZ);
			if (!poseOk || captures.size() != 2)
			{
				reportResult(std::format("{} poseOk={} captures={}", head, poseOk ? 1 : 0, captures.size()), RESULT_SETUP_ERROR);
				return;
			}
			const frameCapture& bvhRun = captures[0];
			const frameCapture& flatRun = captures[1];
			const std::vector<uint64_t> bvhKeys = sortedDrawnKeys(bvhRun, false);
			const std::vector<uint64_t> flatKeys = sortedDrawnKeys(flatRun, false);
			const pairDiff diff = comparePairMultisets(bvhKeys, flatKeys);

			bool ok = true;
			std::string reasons;
			requireCheck(diff.missing.empty() && diff.extra.empty() && bvhKeys.size() == flatKeys.size(), "candidateSetsDiffer", ok, reasons);
			requireCheck(diff.duplicatesA.empty() && diff.duplicatesB.empty(), "duplicateCandidates", ok, reasons);
			requireCheck(!bvhKeys.empty(), "noCandidates", ok, reasons);
			requireCheck(bvhRun.stats[dagstats::P1_BVH_INSTANCES] > 0, "noBvhInstance", ok, reasons);
			requireCheck(traversalDropTotal(bvhRun) == 0 && traversalDropTotal(flatRun) == 0, "drops", ok, reasons);
			requireCheck(flatRun.stats[dagstats::P1_SEED_NODES] == 0 && flatRun.stats[dagstats::P1_NODES_TESTED] == 0
				&& flatRun.stats[dagstats::P1_BVH_INSTANCES] == 0 && headerWord(flatRun, traversal::HDR_NODE_WRITE) == 0, "flatRunUsedNodeQueue", ok, reasons);
			ok = traversalInvariantsHold(bvhRun, "bvh", reasons) && ok;
			ok = traversalInvariantsHold(flatRun, "flat", reasons) && ok;

			reportResult(std::format("{} bvh={} flat={} missing={} extra={} bvhRun[{}] flatRun[{}]{}", head, bvhKeys.size(), flatKeys.size(),
				diff.missing.size(), diff.extra.size(), traversalSummary(bvhRun), traversalSummary(flatRun), reasonsSuffix(reasons)), ok ? RESULT_PASS : RESULT_FAIL);
			logPairSet("missing", diff.missing);
			logPairSet("extra", diff.extra);
		}

		void scheduleT1(size_t poseIndex)
		{
			if (poseIndex >= T1_POSE_Z.size())
			{
				startT2a();
				return;
			}
			const float poseZ = T1_POSE_Z[poseIndex];
			const cameraPose pose = t1Pose(poseZ);

			switches bvhSwitches;
			bvhSwitches.disableHzb = true;
			bvhSwitches.disableNodeHzb = true;
			bvhSwitches.disableDagFrustum = true;
			switches flatSwitches = bvhSwitches;
			flatSwitches.forceFlatDag = true;

			std::vector<framePlan> frames;
			appendSettledCapture(frames, pose, bvhSwitches, 1);
			appendSettledCapture(frames, pose, flatSwitches, 1);
			scheduleRun(std::move(frames), [poseIndex, poseZ](const std::vector<frameCapture>& captures, bool poseOk)
				{
					evaluateT1(poseZ, captures, poseOk);
					scheduleT1(poseIndex + 1);
				});
		}

		bool t2aPreconditionMet(const frameCapture& transition, uint target)
		{
			return containsId(instanceIds(transition.pass2Instances), target) && !containsId(instanceIds(transition.pass1Instances), target);
		}

		void evaluateT2a(float distance, const frameCapture& transition, const frameCapture& steady)
		{
			const uint target = harness().roles.target;
			const std::vector<uint> visible = uniqueSorted(instanceClusters(steady.mainDrawn, target, culltestcapture::FLAG_SURVIVED));
			const std::vector<uint> postSurvived = uniqueSorted(instanceClusters(transition.postDrawn, target, culltestcapture::FLAG_SURVIVED));
			const std::vector<uint> missing = sortedDifference(visible, postSurvived);
			const size_t mainSurvived = instanceClusters(transition.mainDrawn, target, culltestcapture::FLAG_SURVIVED).size();

			bool ok = true;
			std::string reasons;
			requireCheck(missing.empty(), "visibleClusterMissingInPass2", ok, reasons);
			requireCheck(mainSurvived == 0, "targetSurvivedInPass1", ok, reasons);
			requireCheck(!visible.empty() && !postSurvived.empty(), "noPass2Survivor", ok, reasons);
			requireCheck(transition.stats[dagstats::P2_BVH_INSTANCES] > 0 || transition.stats[dagstats::P2_CLUSTERS_EMITTED] > 0, "pass2SeededNothing", ok, reasons);
			requireCheck(traversalDropTotal(transition) == 0, "drops", ok, reasons);
			ok = traversalInvariantsHold(transition, "transition", reasons) && ok;
			ok = traversalInvariantsHold(steady, "steady", reasons) && ok;
			reportResult(std::format("T2a d={} target={} visible={} postSurvived={} missing={} mainSurvivedTarget={} transition[{}]{}",
				distance, target, visible.size(), postSurvived.size(), missing.size(), mainSurvived, traversalSummary(transition), reasonsSuffix(reasons)),
				ok ? RESULT_PASS : RESULT_FAIL);
			logPairSet("missing", clusterKeysOf(target, missing));
		}

		void tryT2a(size_t index)
		{
			if (index >= T2A_DISTANCES.size())
			{
				reportResult(std::format("T2a triedDistances={} reason=targetNeverFirstExpandedInPost", formatFloats(T2A_DISTANCES)), RESULT_SETUP_NOT_MET);
				startT2b();
				return;
			}
			const float distance = T2A_DISTANCES[index];
			const mainPostPair pair = t2aPair(distance);
			scheduleRun(transitionRunFrames(pair, clusterLevelOnly()), [index, distance, pair](const std::vector<frameCapture>& captures, bool poseOk)
				{
					if (!poseOk || captures.size() != 2)
					{
						reportResult(std::format("T2a d={} poseOk={} captures={}", distance, poseOk ? 1 : 0, captures.size()), RESULT_SETUP_ERROR);
						startT2b();
						return;
					}
					if (!t2aPreconditionMet(captures[0], harness().roles.target))
					{
						logLine(std::format("T2a d={} precondition not met; trying the next distance", distance));
						tryT2a(index + 1);
						return;
					}
					harness().pair = pair;
					evaluateT2a(distance, captures[0], captures[1]);
					startT2b();
				});
		}

		void startT2a()
		{
			if (!rolesResolved())
			{
				reportResult("T2a reason=rolesMissing", RESULT_SETUP_NOT_MET);
				startT2b();
				return;
			}
			tryT2a(0);
		}

		bool evaluateT2bIfMet(float lift, const frameCapture& transition, const frameCapture& steady)
		{
			const uint target = harness().roles.target;
			const std::vector<uint> occluded = uniqueSorted(instanceClusters(transition.mainDrawn, target, culltestcapture::FLAG_HZB_OCCLUDED));
			const std::vector<uint> visible = uniqueSorted(instanceClusters(steady.mainDrawn, target, culltestcapture::FLAG_SURVIVED));
			const std::vector<uint> occludedButVisible = sortedIntersection(occluded, visible);
			if (!containsId(instanceIds(transition.pass1Instances), target) || occludedButVisible.empty())
			{
				return false;
			}

			const std::vector<uint> postSurvived = uniqueSorted(instanceClusters(transition.postDrawn, target, culltestcapture::FLAG_SURVIVED));
			const std::vector<uint> missing = sortedDifference(occludedButVisible, postSurvived);

			bool ok = true;
			std::string reasons;
			requireCheck(missing.empty(), "occludedVisibleClusterMissingInPass2", ok, reasons);
			requireCheck(transition.pass2ClusterQueue.size() >= occluded.size(), "pass2QueueShorterThanOccluded", ok, reasons);
			requireCheck(transition.stats[dagstats::P2_CLUSTERS_EMITTED] >= occluded.size(), "pass1DeferralsNotCountedAsPass2Emitted", ok, reasons);
			requireCheck(traversalDropTotal(transition) == 0, "drops", ok, reasons);
			requireCheck(occludedClustersRetestedOnce(transition), "occludedNotRetestedExactlyOnce", ok, reasons);
			ok = traversalInvariantsHold(transition, "transition", reasons) && ok;
			ok = traversalInvariantsHold(steady, "steady", reasons) && ok;
			reportResult(std::format("T2b s={} target={} occludedInMain={} visibleSteady={} occludedAndVisible={} postSurvived={} missing={} transition[{}]{}",
				lift, target, occluded.size(), visible.size(), occludedButVisible.size(), postSurvived.size(), missing.size(), traversalSummary(transition), reasonsSuffix(reasons)),
				ok ? RESULT_PASS : RESULT_FAIL);
			logPairSet("missing", clusterKeysOf(target, missing));
			return true;
		}

		void tryT2b(size_t index)
		{
			if (index >= T2B_LIFTS.size())
			{
				reportResult(std::format("T2b triedLifts={} distance={} reason=noOccludedButVisibleTargetCluster", formatFloats(T2B_LIFTS), T2B_DISTANCE), RESULT_SETUP_NOT_MET);
				startT4();
				return;
			}
			const float lift = T2B_LIFTS[index];
			scheduleRun(transitionRunFrames(t2bPair(lift), clusterLevelOnly()), [index, lift](const std::vector<frameCapture>& captures, bool poseOk)
				{
					if (!poseOk || captures.size() != 2)
					{
						reportResult(std::format("T2b s={} poseOk={} captures={}", lift, poseOk ? 1 : 0, captures.size()), RESULT_SETUP_ERROR);
						startT4();
						return;
					}
					if (!evaluateT2bIfMet(lift, captures[0], captures[1]))
					{
						logLine(std::format("T2b s={} precondition not met; trying the next lift", lift));
						tryT2b(index + 1);
						return;
					}
					startT4();
				});
		}

		void startT2b()
		{
			if (!rolesResolved())
			{
				reportResult("T2b reason=rolesMissing", RESULT_SETUP_NOT_MET);
				startT4();
				return;
			}
			tryT2b(0);
		}

		struct t4Comparison
		{
			std::vector<uint64_t> onKeys;
			std::vector<uint64_t> offKeys;
			pairDiff diff;
			uint drops = 0;
			uint p1Deferred = 0;
			uint p2Culled = 0;
			uint p2Revived = 0;
		};

		t4Comparison compareNodeHzbRuns(const frameCapture& onRun, const frameCapture& offRun)
		{
			t4Comparison comparison;
			comparison.onKeys = sortedDrawnKeys(onRun, true);
			comparison.offKeys = sortedDrawnKeys(offRun, true);
			comparison.diff = comparePairMultisets(comparison.onKeys, comparison.offKeys);
			comparison.drops = traversalDropTotal(onRun) + traversalDropTotal(offRun);
			comparison.p1Deferred = onRun.stats[dagstats::P1_NODES_HZB_DEFERRED];
			comparison.p2Culled = onRun.stats[dagstats::P2_NODES_HZB_CULLED];
			comparison.p2Revived = onRun.stats[dagstats::P2_NODES_REVIVED];
			return comparison;
		}

		bool t4SurvivorsEqual(const t4Comparison& comparison)
		{
			return comparison.diff.missing.empty() && comparison.diff.extra.empty()
				&& comparison.diff.duplicatesA.empty() && comparison.diff.duplicatesB.empty()
				&& comparison.onKeys.size() == comparison.offKeys.size();
		}

		std::string t4Summary(const t4Comparison& comparison)
		{
			return std::format("nodeHzb={} nodeHzbOff={} missing={} extra={} drops={} p1Deferred={} p2Culled={} p2Revived={}",
				comparison.onKeys.size(), comparison.offKeys.size(), comparison.diff.missing.size(), comparison.diff.extra.size(),
				comparison.drops, comparison.p1Deferred, comparison.p2Culled, comparison.p2Revived);
		}

		void logT4Diff(const t4Comparison& comparison)
		{
			logPairSet("missing", comparison.diff.missing);
			logPairSet("extra", comparison.diff.extra);
		}

		void evaluateT4Static(float poseZ, const std::vector<frameCapture>& captures, bool poseOk)
		{
			const std::string head = std::format("T4 static pose={}", poseZ);
			if (!poseOk || captures.size() != 2)
			{
				reportResult(std::format("{} poseOk={} captures={}", head, poseOk ? 1 : 0, captures.size()), RESULT_SETUP_ERROR);
				return;
			}
			const t4Comparison comparison = compareNodeHzbRuns(captures[1], captures[0]);
			if (comparison.drops != 0 || comparison.offKeys.empty())
			{
				reportResult(std::format("{} {} reason={}", head, t4Summary(comparison), comparison.offKeys.empty() ? "noSurvivors" : "dropStatNonZero"), RESULT_SETUP_NOT_MET);
				return;
			}
			bool ok = t4SurvivorsEqual(comparison);
			std::string reasons;
			ok = traversalInvariantsHold(captures[0], "off", reasons) && ok;
			ok = traversalInvariantsHold(captures[1], "on", reasons) && ok;
			if (ok && comparison.p1Deferred == 0 && comparison.p2Culled == 0)
			{
				reportResult(std::format("{} {} reason=noNodeHzbEvent", head, t4Summary(comparison)), RESULT_SETUP_NOT_MET);
				return;
			}
			reportResult(std::format("{} {}{}", head, t4Summary(comparison), reasonsSuffix(reasons)), ok ? RESULT_PASS : RESULT_FAIL);
			logT4Diff(comparison);
		}

		void scheduleT4Static(size_t poseIndex)
		{
			if (poseIndex >= T1_POSE_Z.size())
			{
				startT4Transition();
				return;
			}
			const float poseZ = T1_POSE_Z[poseIndex];
			const cameraPose pose = t1Pose(poseZ);

			std::vector<framePlan> frames;
			appendSettledCapture(frames, pose, clusterLevelOnly(), STEADY_SETTLE_FRAMES);
			appendSettledCapture(frames, pose, switches{}, STEADY_SETTLE_FRAMES);
			scheduleRun(std::move(frames), [poseIndex, poseZ](const std::vector<frameCapture>& captures, bool poseOk)
				{
					evaluateT4Static(poseZ, captures, poseOk);
					scheduleT4Static(poseIndex + 1);
				});
		}

		void evaluateT4Transition(float lift, const frameCapture& onTransition, const frameCapture& offTransition)
		{
			const t4Comparison comparison = compareNodeHzbRuns(onTransition, offTransition);
			const std::string head = std::format("T4 transition s={}", lift);
			if (comparison.drops != 0)
			{
				reportResult(std::format("{} {} reason=dropStatNonZero", head, t4Summary(comparison)), RESULT_SETUP_NOT_MET);
				return;
			}
			bool ok = t4SurvivorsEqual(comparison);
			std::string reasons;
			ok = traversalInvariantsHold(onTransition, "on", reasons) && ok;
			ok = traversalInvariantsHold(offTransition, "off", reasons) && ok;
			reportResult(std::format("{} {}{}", head, t4Summary(comparison), reasonsSuffix(reasons)), ok ? RESULT_PASS : RESULT_FAIL);
			logT4Diff(comparison);
		}

		void tryT4Transition(size_t index)
		{
			if (index >= T2B_LIFTS.size())
			{
				reportResult(std::format("T4 transition triedLifts={} distance={} reason=noNodeRevived", formatFloats(T2B_LIFTS), T2B_DISTANCE), RESULT_SETUP_NOT_MET);
				startT4Forced();
				return;
			}
			const float lift = T2B_LIFTS[index];
			const mainPostPair pair = t2bPair(lift);

			scheduleRun(transitionRunFrames(pair, switches{}), [index, lift, pair](const std::vector<frameCapture>& onCaptures, bool onPoseOk)
				{
					if (!onPoseOk || onCaptures.size() != 2)
					{
						reportResult(std::format("T4 transition s={} poseOk={} captures={}", lift, onPoseOk ? 1 : 0, onCaptures.size()), RESULT_SETUP_ERROR);
						startT4Forced();
						return;
					}
					const frameCapture& onTransition = onCaptures[0];
					if (onTransition.stats[dagstats::P2_NODES_REVIVED] == 0)
					{
						logLine(std::format("T4 transition s={} precondition not met (no node revived) {}; trying the next lift", lift, traversalSummary(onTransition)));
						tryT4Transition(index + 1);
						return;
					}
					scheduleRun(transitionRunFrames(pair, clusterLevelOnly()), [lift, onTransitionCapture = onTransition](const std::vector<frameCapture>& offCaptures, bool offPoseOk)
						{
							if (!offPoseOk || offCaptures.size() != 2)
							{
								reportResult(std::format("T4 transition s={} off poseOk={} captures={}", lift, offPoseOk ? 1 : 0, offCaptures.size()), RESULT_SETUP_ERROR);
								startT4Forced();
								return;
							}
							evaluateT4Transition(lift, onTransitionCapture, offCaptures[0]);
							startT4Forced();
						});
				});
		}

		void startT4Transition()
		{
			if (!rolesResolved())
			{
				reportResult("T4 transition reason=rolesMissing", RESULT_SETUP_NOT_MET);
				startT4Forced();
				return;
			}
			tryT4Transition(0);
		}

		void startT4()
		{
			scheduleT4Static(0);
		}

		std::vector<uint> targetCandidates(const frameCapture& capture, uint target)
		{
			std::vector<uint> clusters = instanceClusters(capture.mainDrawn, target, 0);
			const std::vector<uint> postClusters = instanceClusters(capture.postDrawn, target, 0);
			clusters.insert(clusters.end(), postClusters.begin(), postClusters.end());
			return uniqueSorted(std::move(clusters));
		}

		bool candidatesMatchOffRun(const frameCapture& offRun, const frameCapture& forcedRun, uint target, std::string& reasons, size_t& missingCount, size_t& extraCount)
		{
			const std::vector<uint> offCandidates = targetCandidates(offRun, target);
			const std::vector<uint> forcedCandidates = targetCandidates(forcedRun, target);
			const std::vector<uint> missing = sortedDifference(offCandidates, forcedCandidates);
			const std::vector<uint> extra = sortedDifference(forcedCandidates, offCandidates);
			missingCount = missing.size();
			extraCount = extra.size();
			const bool exactRequired = forcedRun.stats[dagstats::P2_NODES_HZB_CULLED] == 0;
			bool ok = true;
			requireCheck(extra.empty() && (!exactRequired || missing.empty()), "candidateSetMismatch", ok, reasons);
			logPairSet("candidateMissing", clusterKeysOf(target, missing));
			logPairSet("candidateExtra", clusterKeysOf(target, extra));
			return ok;
		}

		void evaluateT4ForcedAll(float poseZ, const std::vector<frameCapture>& captures, bool poseOk)
		{
			const std::string head = std::format("T4F-all pose={}", poseZ);
			if (!poseOk || captures.size() != 2)
			{
				reportResult(std::format("{} poseOk={} captures={}", head, poseOk ? 1 : 0, captures.size()), RESULT_SETUP_ERROR);
				return;
			}
			const frameCapture& offRun = captures[0];
			const frameCapture& forcedRun = captures[1];
			const uint target = harness().roles.target;

			const bool targetInPass1 = containsId(instanceIds(offRun.pass1Instances), target) && containsId(instanceIds(forcedRun.pass1Instances), target);
			if (!targetInPass1 || forcedRun.stats[dagstats::P1_BVH_INSTANCES] == 0)
			{
				reportResult(std::format("{} {} reason={}", head, traversalSummary(forcedRun), targetInPass1 ? "noBvhInstance" : "targetNotInPass1"), RESULT_SETUP_NOT_MET);
				return;
			}

			bool ok = true;
			std::string reasons;
			requireCheck(forcedRun.stats[dagstats::P1_NODES_HZB_DEFERRED] != 0 && !forcedRun.deferredNodes.empty(), "noDeferral", ok, reasons);
			requireCheck(forcedRun.stats[dagstats::P2_NODES_REVIVED] != 0, "noRevival", ok, reasons);
			requireCheck(forcedRun.stats[dagstats::P2_NODES_TESTED] >= forcedRun.deferredNodes.size(), "deferredNotRetested", ok, reasons);
			requireCheck(instanceClusters(forcedRun.mainDrawn, target, 0).empty(), "targetClustersInPass1", ok, reasons);
			requireCheck(!instanceClusters(forcedRun.postDrawn, target, 0).empty(), "targetHasNoPass2Candidate", ok, reasons);
			requireCheck(!instanceClusters(forcedRun.postDrawn, target, culltestcapture::FLAG_SURVIVED).empty(), "targetHasNoPass2Survivor", ok, reasons);
			requireCheck(traversalDropTotal(forcedRun) == 0 && traversalDropTotal(offRun) == 0, "drops", ok, reasons);
			ok = traversalInvariantsHold(offRun, "off", reasons) && ok;
			ok = traversalInvariantsHold(forcedRun, "forced", reasons) && ok;
			size_t missingCount = 0;
			size_t extraCount = 0;
			ok = candidatesMatchOffRun(offRun, forcedRun, target, reasons, missingCount, extraCount) && ok;

			reportResult(std::format("{} {} candidateMissing={} candidateExtra={}{}", head, traversalSummary(forcedRun), missingCount, extraCount, reasonsSuffix(reasons)),
				ok ? RESULT_PASS : RESULT_FAIL);
		}

		void scheduleT4ForcedAll(size_t poseIndex)
		{
			if (poseIndex >= T1_POSE_Z.size())
			{
				startT4ForcedDepths();
				return;
			}
			const float poseZ = T1_POSE_Z[poseIndex];
			const cameraPose pose = t1Pose(poseZ);

			std::vector<framePlan> frames;
			appendSettledCapture(frames, pose, clusterLevelOnly(), STEADY_SETTLE_FRAMES);
			appendSettledCapture(frames, pose, forcedDefer(nodeDeferMode::all), STEADY_SETTLE_FRAMES);
			scheduleRun(std::move(frames), [poseIndex, poseZ](const std::vector<frameCapture>& captures, bool poseOk)
				{
					evaluateT4ForcedAll(poseZ, captures, poseOk);
					scheduleT4ForcedAll(poseIndex + 1);
				});
		}

		void startT4Forced()
		{
			if (!rolesResolved())
			{
				reportResult("T4F-all reason=rolesMissing", RESULT_SETUP_NOT_MET);
				startT4ForcedDepths();
				return;
			}
			scheduleT4ForcedAll(0);
		}

		void evaluateT4ForcedDepths(const std::vector<frameCapture>& captures, bool poseOk)
		{
			const std::string head = "T4F-depth pose=0.9 depths=0,1,2";
			if (!poseOk || captures.size() != 1 + traversal::MAX_SEED_DEPTH + 1)
			{
				reportResult(std::format("{} poseOk={} captures={}", head, poseOk ? 1 : 0, captures.size()), RESULT_SETUP_ERROR);
				return;
			}
			const frameCapture& offRun = captures[0];
			const uint target = harness().roles.target;
			bool ok = true;
			std::string reasons;
			ok = traversalInvariantsHold(offRun, "off", reasons) && ok;
			const std::vector<uint64_t> referenceCandidates = uniqueCandidateKeys(captures[1]);
			const std::vector<uint64_t> referenceSurvivors = sortedDrawnKeys(captures[1], true);
			for (size_t depth = 0; depth <= traversal::MAX_SEED_DEPTH; ++depth)
			{
				const frameCapture& forcedRun = captures[1 + depth];
				const std::string label = std::format("depth{}", depth);
				ok = traversalInvariantsHold(forcedRun, label, reasons) && ok;
				requireCheck(traversalDropTotal(forcedRun) == 0, label + ":drops", ok, reasons);
				requireCheck(forcedRun.stats[dagstats::P1_NODES_HZB_DEFERRED] != 0 && forcedRun.stats[dagstats::P2_NODES_REVIVED] != 0, label + ":noDeferRevive", ok, reasons);
				requireCheck(instanceClusters(forcedRun.mainDrawn, target, 0).empty(), label + ":targetClustersInPass1", ok, reasons);
				requireCheck(!instanceClusters(forcedRun.postDrawn, target, culltestcapture::FLAG_SURVIVED).empty(), label + ":targetHasNoPass2Survivor", ok, reasons);
				requireCheck(uniqueCandidateKeys(forcedRun) == referenceCandidates, label + ":candidatesDependOnSeedDepth", ok, reasons);
				requireCheck(sortedDrawnKeys(forcedRun, true) == referenceSurvivors, label + ":survivorsDependOnSeedDepth", ok, reasons);
				size_t missingCount = 0;
				size_t extraCount = 0;
				ok = candidatesMatchOffRun(offRun, forcedRun, target, reasons, missingCount, extraCount) && ok;
				logLine(std::format("  {} {}", label, traversalSummary(forcedRun)));
			}
			reportResult(std::format("{} candidates={} survivors={}{}", head, referenceCandidates.size(), referenceSurvivors.size(), reasonsSuffix(reasons)), ok ? RESULT_PASS : RESULT_FAIL);
		}

		void startT4ForcedDepths()
		{
			if (!rolesResolved())
			{
				reportResult("T4F-depth reason=rolesMissing", RESULT_SETUP_NOT_MET);
				startT4ForcedOdd();
				return;
			}
			const cameraPose pose = t1Pose(T1_POSE_Z.front());
			std::vector<framePlan> frames;
			appendSettledCapture(frames, pose, clusterLevelOnly(), STEADY_SETTLE_FRAMES);
			for (uint depth = 0; depth <= traversal::MAX_SEED_DEPTH; ++depth)
			{
				const switches forced = withTraversal(forcedDefer(nodeDeferMode::all), { depth, traversal::DEFAULT_GROUPS, traversal::DEFAULT_NODE_BATCH });
				appendSettledCapture(frames, pose, forced, STEADY_SETTLE_FRAMES);
			}
			scheduleRun(std::move(frames), [](const std::vector<frameCapture>& captures, bool poseOk)
				{
					evaluateT4ForcedDepths(captures, poseOk);
					startT4ForcedOdd();
				});
		}

		void evaluateT4ForcedOdd(const std::vector<frameCapture>& captures, bool poseOk)
		{
			const std::string head = "T4F-odd pose=0.9";
			if (!poseOk || captures.size() != 2)
			{
				reportResult(std::format("{} poseOk={} captures={}", head, poseOk ? 1 : 0, captures.size()), RESULT_SETUP_ERROR);
				return;
			}
			const frameCapture& offRun = captures[0];
			const frameCapture& forcedRun = captures[1];
			const uint target = harness().roles.target;
			const bool mixed = !instanceClusters(forcedRun.mainDrawn, target, 0).empty() && !instanceClusters(forcedRun.postDrawn, target, 0).empty();
			if (forcedRun.stats[dagstats::P1_NODES_HZB_DEFERRED] == 0 || !mixed)
			{
				reportResult(std::format("{} {} reason={}", head, traversalSummary(forcedRun), mixed ? "noDeferral" : "targetNotSplitAcrossPasses"), RESULT_SETUP_NOT_MET);
				return;
			}
			bool ok = true;
			std::string reasons;
			requireCheck(forcedRun.stats[dagstats::P2_NODES_REVIVED] != 0, "noRevival", ok, reasons);
			requireCheck(traversalDropTotal(forcedRun) == 0 && traversalDropTotal(offRun) == 0, "drops", ok, reasons);
			ok = traversalInvariantsHold(offRun, "off", reasons) && ok;
			ok = traversalInvariantsHold(forcedRun, "forced", reasons) && ok;
			size_t missingCount = 0;
			size_t extraCount = 0;
			ok = candidatesMatchOffRun(offRun, forcedRun, target, reasons, missingCount, extraCount) && ok;
			reportResult(std::format("{} {} candidateMissing={} candidateExtra={}{}", head, traversalSummary(forcedRun), missingCount, extraCount, reasonsSuffix(reasons)),
				ok ? RESULT_PASS : RESULT_FAIL);
		}

		void startT4ForcedOdd()
		{
			if (!rolesResolved())
			{
				reportResult("T4F-odd reason=rolesMissing", RESULT_SETUP_NOT_MET);
				startDiscard();
				return;
			}
			const cameraPose pose = t1Pose(T1_POSE_Z.front());
			std::vector<framePlan> frames;
			appendSettledCapture(frames, pose, clusterLevelOnly(), STEADY_SETTLE_FRAMES);
			appendSettledCapture(frames, pose, forcedDefer(nodeDeferMode::odd), STEADY_SETTLE_FRAMES);
			scheduleRun(std::move(frames), [](const std::vector<frameCapture>& captures, bool poseOk)
				{
					evaluateT4ForcedOdd(captures, poseOk);
					startDiscard();
				});
		}

		bool isSubset(const std::vector<uint64_t>& sub, const std::vector<uint64_t>& super)
		{
			return keyDifference(sub, super).empty();
		}

		bool capacitiesRecorded(const frameCapture& capture, const switches& requested)
		{
			return capture.nodeQueueCapacity == culldebug::capacityFor(requested.nodeQueueCapacity, traversal::NODE_QUEUE_CAPACITY)
				&& capture.clusterQueueCapacity == culldebug::capacityFor(requested.clusterQueueCapacity, traversal::CLUSTER_QUEUE_CAPACITY)
				&& capture.deferredCapacity == culldebug::capacityFor(requested.deferredCapacity, traversal::DEFERRED_CAPACITY)
				&& capture.visibleCapacity == culldebug::capacityFor(requested.visibleCapacity, traversal::RASTER_MAX_GROUPS);
		}

		RESULT cappedSubsetOfReference(const frameCapture& reference, const frameCapture& capped, uint observedDrops, const char* noDropReason, std::string& reasons)
		{
			bool ok = true;
			ok = traversalInvariantsHold(reference, "ref", reasons) && ok;
			ok = traversalInvariantsHold(capped, "capped", reasons) && ok;
			requireCheck(traversalDropTotal(reference) == 0, "referenceDrops", ok, reasons);
			requireCheck(isSubset(sortedDrawnKeys(capped, true), sortedDrawnKeys(reference, true)), "survivorsNotSubsetOfUncapped", ok, reasons);
			requireCheck(isSubset(uniqueCandidateKeys(capped), uniqueCandidateKeys(reference)), "candidatesNotSubsetOfUncapped", ok, reasons);
			if (ok && observedDrops == 0)
			{
				reasons += std::string(" ") + noDropReason;
				return RESULT_SETUP_NOT_MET;
			}
			return ok ? RESULT_PASS : RESULT_FAIL;
		}

		switches withCapacities(switches base, uint nodeCapacity, uint clusterCapacity, uint deferredCapacity, uint visibleCapacity)
		{
			base.nodeQueueCapacity = nodeCapacity;
			base.clusterQueueCapacity = clusterCapacity;
			base.deferredCapacity = deferredCapacity;
			base.visibleCapacity = visibleCapacity;
			return base;
		}

		void addDiscardSpecs(std::vector<discardSpec>& specs)
		{
			const cameraPose pose = t1Pose(T1_POSE_Z.front());
			const cameraPose awayPose{ { 0.0f, T1_CAMERA_Y, T1_POSE_Z.front() }, { 0.0f, 0.0f, 1.0f } };
			const switches reference = hzbOff();

			const switches nodeCapped = withCapacities(reference, TINY_NODE_CAPACITY, 0, 0, 0);
			specs.push_back({ std::format("D1 nodeCap={}", TINY_NODE_CAPACITY), pose, { reference, nodeCapped },
				[nodeCapped](const std::vector<frameCapture>& captures, std::string& reasons)
				{
					const frameCapture& capped = captures[1];
					bool recorded = true;
					requireCheck(capacitiesRecorded(capped, nodeCapped), "capacityNotApplied", recorded, reasons);
					const uint drops = capped.stats[dagstats::P1_NODE_QUEUE_DROPPED] + capped.stats[dagstats::P2_NODE_QUEUE_DROPPED];
					const RESULT result = cappedSubsetOfReference(captures[0], capped, drops, "noNodeDropped", reasons);
					return recorded ? result : RESULT_FAIL;
				} });

			const switches clusterCapped = withCapacities(reference, 0, TINY_CLUSTER_CAPACITY, 0, 0);
			specs.push_back({ std::format("D2 clusterCap={}", TINY_CLUSTER_CAPACITY), pose, { reference, clusterCapped },
				[clusterCapped](const std::vector<frameCapture>& captures, std::string& reasons)
				{
					const frameCapture& capped = captures[1];
					bool ok = true;
					requireCheck(capacitiesRecorded(capped, clusterCapped), "capacityNotApplied", ok, reasons);
					requireCheck(capped.stats[SNAPSHOT + cullslots::STAT_CLUSTER_CANDIDATE_SLOT] <= TINY_CLUSTER_CAPACITY, "pass1ProcessedAboveCapacity", ok, reasons);
					requireCheck(capped.pass1ClusterQueue.size() <= TINY_CLUSTER_CAPACITY, "pass1QueueAboveCapacity", ok, reasons);
					const RESULT result = cappedSubsetOfReference(captures[0], capped, capped.stats[dagstats::P1_CLUSTER_QUEUE_DROPPED], "noClusterDropped", reasons);
					return ok ? result : RESULT_FAIL;
				} });

			const switches visibleCapped = withCapacities(reference, 0, 0, 0, TINY_VISIBLE_CAPACITY);
			specs.push_back({ std::format("D3 visibleCap={}", TINY_VISIBLE_CAPACITY), pose, { reference, visibleCapped },
				[visibleCapped](const std::vector<frameCapture>& captures, std::string& reasons)
				{
					const frameCapture& referenceRun = captures[0];
					const frameCapture& capped = captures[1];
					const uint referenceSurvivors = referenceRun.stats[SNAPSHOT + cullslots::STAT_SURVIVOR_SLOT];
					bool ok = true;
					requireCheck(capacitiesRecorded(capped, visibleCapped), "capacityNotApplied", ok, reasons);
					requireCheck(uniqueCandidateKeys(capped) == uniqueCandidateKeys(referenceRun), "visibleCapChangedCandidates", ok, reasons);
					requireCheck(capped.stats[SNAPSHOT + cullslots::STAT_SURVIVOR_SLOT] == storedCount(referenceSurvivors, TINY_VISIBLE_CAPACITY), "pass1StoredNotMinOfVisibleAndCap", ok, reasons);
					requireCheck(capped.stats[SNAPSHOT + cullslots::STAT_VISIBLE_DROPPED_SLOT] == referenceSurvivors - storedCount(referenceSurvivors, TINY_VISIBLE_CAPACITY), "pass1VisibleDropNotOverflow", ok, reasons);
					const RESULT result = cappedSubsetOfReference(referenceRun, capped, capped.stats[SNAPSHOT + cullslots::STAT_VISIBLE_DROPPED_SLOT], "fewerVisibleThanCap", reasons);
					return ok ? result : RESULT_FAIL;
				} });

			const switches deferCapped = withCapacities(forcedDefer(nodeDeferMode::all), 0, 0, TINY_DEFERRED_CAPACITY, 0);
			specs.push_back({ std::format("D4 deferredCap={} forceDefer=all", TINY_DEFERRED_CAPACITY), pose, { clusterLevelOnly(), deferCapped },
				[deferCapped](const std::vector<frameCapture>& captures, std::string& reasons)
				{
					const frameCapture& offRun = captures[0];
					const frameCapture& forcedRun = captures[1];
					bool ok = true;
					requireCheck(capacitiesRecorded(forcedRun, deferCapped), "capacityNotApplied", ok, reasons);
					ok = traversalInvariantsHold(offRun, "off", reasons) && ok;
					ok = traversalInvariantsHold(forcedRun, "forced", reasons) && ok;
					requireCheck(forcedRun.deferredNodes.size() <= TINY_DEFERRED_CAPACITY, "deferredListAboveCapacity", ok, reasons);
					requireCheck(forcedRun.stats[dagstats::P2_NODES_TESTED] >= forcedRun.deferredNodes.size(), "deferredNotRetested", ok, reasons);
					const std::vector<uint64_t> offCandidates = uniqueCandidateKeys(offRun);
					const std::vector<uint64_t> forcedCandidates = uniqueCandidateKeys(forcedRun);
					const bool exactRequired = forcedRun.stats[dagstats::P2_NODES_HZB_CULLED] == 0;
					requireCheck(isSubset(forcedCandidates, offCandidates) && (!exactRequired || forcedCandidates == offCandidates), "listFullNodesNotTraversedImmediately", ok, reasons);
					if (ok && headerWord(forcedRun, traversal::HDR_DEFERRED_COUNT) <= TINY_DEFERRED_CAPACITY)
					{
						reasons += " deferListNeverFull";
						return RESULT_SETUP_NOT_MET;
					}
					return ok ? RESULT_PASS : RESULT_FAIL;
				} });

			const switches tiny = withCapacities(forcedDefer(nodeDeferMode::all), TINY_NODE_CAPACITY, TINY_CLUSTER_CAPACITY, TINY_DEFERRED_CAPACITY, TINY_VISIBLE_CAPACITY);
			specs.push_back({ "D5 allCapacitiesTiny forceDefer=all", pose, { tiny },
				[tiny](const std::vector<frameCapture>& captures, std::string& reasons)
				{
					const frameCapture& capture = captures[0];
					bool ok = true;
					requireCheck(capacitiesRecorded(capture, tiny), "capacityNotApplied", ok, reasons);
					ok = traversalInvariantsHold(capture, "tiny", reasons) && ok;
					requireCheck(capture.pass1ClusterQueue.size() <= TINY_CLUSTER_CAPACITY && capture.pass2ClusterQueue.size() <= TINY_CLUSTER_CAPACITY, "queueAboveCapacity", ok, reasons);
					if (ok && traversalDropTotal(capture) == 0)
					{
						reasons += " nothingDropped";
						return RESULT_SETUP_NOT_MET;
					}
					return ok ? RESULT_PASS : RESULT_FAIL;
				} });

			specs.push_back({ "D6 facingAway", awayPose, { reference },
				[](const std::vector<frameCapture>& captures, std::string& reasons)
				{
					const frameCapture& capture = captures[0];
					bool ok = traversalInvariantsHold(capture, "away", reasons);
					const size_t survivors = survivedCount(capture.mainDrawn) + survivedCount(capture.postDrawn);
					if (ok && survivors != 0)
					{
						reasons += " sceneVisibleFacingAway";
						return RESULT_SETUP_NOT_MET;
					}
					return ok ? RESULT_PASS : RESULT_FAIL;
				} });

			switches flat = reference;
			flat.forceFlatDag = true;
			specs.push_back({ "D7 clustersOnly forceFlatDag", pose, { reference, flat },
				[](const std::vector<frameCapture>& captures, std::string& reasons)
				{
					const frameCapture& referenceRun = captures[0];
					const frameCapture& flatRun = captures[1];
					bool ok = true;
					ok = traversalInvariantsHold(referenceRun, "bvh", reasons) && ok;
					ok = traversalInvariantsHold(flatRun, "flat", reasons) && ok;
					requireCheck(traversalDropTotal(referenceRun) == 0 && traversalDropTotal(flatRun) == 0, "drops", ok, reasons);
					requireCheck(flatRun.stats[dagstats::P1_SEED_NODES] == 0 && flatRun.stats[dagstats::P2_SEED_NODES] == 0
						&& flatRun.stats[dagstats::P1_NODES_TESTED] == 0 && flatRun.stats[dagstats::P2_NODES_TESTED] == 0
						&& headerWord(flatRun, traversal::HDR_NODE_WRITE) == 0, "flatRunUsedNodeQueue", ok, reasons);
					requireCheck(sortedDrawnKeys(flatRun, true) == sortedDrawnKeys(referenceRun, true), "flatSurvivorsDifferFromBvh", ok, reasons);
					requireCheck(isSubset(uniqueCandidateKeys(referenceRun), uniqueCandidateKeys(flatRun)), "bvhCandidateNotInFlat", ok, reasons);
					if (ok && referenceRun.stats[dagstats::P1_BVH_INSTANCES] == 0)
					{
						reasons += " noBvhInstance";
						return RESULT_SETUP_NOT_MET;
					}
					return ok ? RESULT_PASS : RESULT_FAIL;
				} });

			const switches singleCluster = withCapacities(reference, 0, SINGLE_CLUSTER_CAPACITY, 0, 0);
			specs.push_back({ std::format("D8 nodeHeavy clusterCap={}", SINGLE_CLUSTER_CAPACITY), pose, { reference, singleCluster },
				[](const std::vector<frameCapture>& captures, std::string& reasons)
				{
					const frameCapture& capped = captures[1];
					bool ok = true;
					requireCheck(capped.stats[SNAPSHOT + cullslots::STAT_CLUSTER_CANDIDATE_SLOT] <= SINGLE_CLUSTER_CAPACITY, "pass1ProcessedAboveCapacity", ok, reasons);
					requireCheck(capped.stats[SNAPSHOT + cullslots::STAT_SURVIVOR_SLOT] <= SINGLE_CLUSTER_CAPACITY, "pass1SurvivorsAboveCapacity", ok, reasons);
					const RESULT result = cappedSubsetOfReference(captures[0], capped, capped.stats[dagstats::P1_CLUSTER_QUEUE_DROPPED], "noClusterDropped", reasons);
					return ok ? result : RESULT_FAIL;
				} });

			const traversalConfig configs[] = {
				{ 0, 1, 1 },
				{ 2, traversal::MAX_GROUPS, traversal::MAX_BATCH },
				{ 0, 0, 0 },
				{ 7, traversal::MAX_GROUPS + 808, traversal::MAX_BATCH * 5 },
			};
			for (const traversalConfig& config : configs)
			{
				const uint expectedMaxGroups = std::clamp(config.groups, 1u, traversal::MAX_GROUPS);
				specs.push_back({ std::format("D9 config depth={} groups={} batch={}", config.seedDepth, config.groups, config.batch), pose, { reference, withTraversal(reference, config) },
					[expectedMaxGroups](const std::vector<frameCapture>& captures, std::string& reasons)
					{
						const frameCapture& referenceRun = captures[0];
						const frameCapture& configured = captures[1];
						bool ok = true;
						ok = traversalInvariantsHold(referenceRun, "ref", reasons) && ok;
						ok = traversalInvariantsHold(configured, "config", reasons) && ok;
						requireCheck(traversalDropTotal(referenceRun) == 0 && traversalDropTotal(configured) == 0, "drops", ok, reasons);
						requireCheck(sameMultiset(sortedDrawnKeys(configured, true), sortedDrawnKeys(referenceRun, true)), "survivorsDependOnConfig", ok, reasons);
						requireCheck(sameMultiset(sortedDrawnKeys(configured, false), sortedDrawnKeys(referenceRun, false)), "candidatesDependOnConfig", ok, reasons);
						requireCheck(configured.stats[dagstats::P1_GROUPS_WITH_WORK] >= 1 && configured.stats[dagstats::P1_GROUPS_WITH_WORK] <= expectedMaxGroups, "groupsWithWorkOutsideClampedGroupCount", ok, reasons);
						return ok ? RESULT_PASS : RESULT_FAIL;
					} });
			}

			const switches pass2ClusterCapped = withCapacities(forcedDefer(nodeDeferMode::all), 0, TINY_CLUSTER_CAPACITY, 0, 0);
			specs.push_back({ std::format("D10 pass2 clusterCap={} forceDefer=all", TINY_CLUSTER_CAPACITY), pose, { pass2ClusterCapped },
				[](const std::vector<frameCapture>& captures, std::string& reasons)
				{
					const frameCapture& capture = captures[0];
					bool ok = traversalInvariantsHold(capture, "forced", reasons);
					requireCheck(capture.stats[cullslots::STAT_CLUSTER_CANDIDATE_SLOT] <= TINY_CLUSTER_CAPACITY, "pass2ProcessedAboveCapacity", ok, reasons);
					requireCheck(capture.stats[dagstats::P2_NODES_REVIVED] != 0, "noRevival", ok, reasons);
					if (ok && capture.stats[dagstats::P2_CLUSTER_QUEUE_DROPPED] == 0)
					{
						reasons += " noPass2ClusterDropped";
						return RESULT_SETUP_NOT_MET;
					}
					return ok ? RESULT_PASS : RESULT_FAIL;
				} });

			const switches pass2VisibleCapped = withCapacities(forcedDefer(nodeDeferMode::all), 0, 0, 0, TINY_VISIBLE_CAPACITY);
			specs.push_back({ std::format("D11 pass2 visibleCap={} forceDefer=all", TINY_VISIBLE_CAPACITY), pose, { pass2VisibleCapped },
				[](const std::vector<frameCapture>& captures, std::string& reasons)
				{
					const frameCapture& capture = captures[0];
					bool ok = traversalInvariantsHold(capture, "forced", reasons);
					requireCheck(capture.clusterSize[cullslots::CLUSTER_SIZE_DRAW_COUNT_SLOT] <= TINY_VISIBLE_CAPACITY, "pass2DrawCountAboveCapacity", ok, reasons);
					if (ok && capture.stats[cullslots::STAT_VISIBLE_DROPPED_SLOT] == 0)
					{
						reasons += " pass2FewerVisibleThanCap";
						return RESULT_SETUP_NOT_MET;
					}
					return ok ? RESULT_PASS : RESULT_FAIL;
				} });

			const switches pass2NodeCapped = withCapacities(forcedDefer(nodeDeferMode::all), TINY_NODE_CAPACITY, 0, 0, 0);
			specs.push_back({ std::format("D12 pass2 nodeCap={} forceDefer=all", TINY_NODE_CAPACITY), pose, { pass2NodeCapped },
				[](const std::vector<frameCapture>& captures, std::string& reasons)
				{
					const frameCapture& capture = captures[0];
					bool ok = traversalInvariantsHold(capture, "forced", reasons);
					requireCheck(capture.stats[dagstats::P1_NODES_HZB_DEFERRED] != 0, "noDeferral", ok, reasons);
					if (ok && capture.stats[dagstats::P2_NODE_QUEUE_DROPPED] == 0)
					{
						reasons += " noPass2NodeDropped";
						return RESULT_SETUP_NOT_MET;
					}
					return ok ? RESULT_PASS : RESULT_FAIL;
				} });
		}

		void runDiscardSpec(size_t index)
		{
			if (index >= harness().discardSpecs.size())
			{
				return;
			}
			const discardSpec& spec = harness().discardSpecs[index];
			std::vector<framePlan> frames;
			for (const switches& captureSwitches : spec.captureSwitches)
			{
				appendSettledCapture(frames, spec.pose, captureSwitches, STEADY_SETTLE_FRAMES);
			}
			scheduleRun(std::move(frames), [index](const std::vector<frameCapture>& captures, bool poseOk)
				{
					const discardSpec& current = harness().discardSpecs[index];
					if (!poseOk || captures.size() != current.captureSwitches.size())
					{
						reportResult(std::format("{} poseOk={} captures={}", current.name, poseOk ? 1 : 0, captures.size()), RESULT_SETUP_ERROR);
					}
					else
					{
						std::string reasons;
						const RESULT result = current.evaluate(captures, reasons);
						reportResult(std::format("{} {}{}", current.name, traversalSummary(captures.back()), reasonsSuffix(reasons)), result);
					}
					runDiscardSpec(index + 1);
				});
		}

		void startDiscard()
		{
			harness().discardSpecs.clear();
			addDiscardSpecs(harness().discardSpecs);
			runDiscardSpec(0);
		}

		struct freeDeleter
		{
			void operator()(char* buffer) const
			{
				std::free(buffer);
			}
		};

		std::string environmentValue(const char* name)
		{
			char* raw = nullptr;
			size_t length = 0;
			const errno_t status = _dupenv_s(&raw, &length, name);
			const std::unique_ptr<char, freeDeleter> owned(raw);
			if (status != 0 || !owned)
			{
				return {};
			}
			return std::string(owned.get());
		}

		switches baselineVariantSwitches(size_t variant)
		{
			return variant == 0 ? switches{} : clusterLevelOnly();
		}

		std::string baselineHead(size_t poseIndex, size_t variant)
		{
			return std::format("pose={} variant={}", poseIndex, BASELINE_VARIANT_NAMES[variant]);
		}

		template <size_t N>
		std::string formatSlots(const char* prefix, const std::array<uint, N>& values)
		{
			std::string text;
			for (size_t i = 0; i < N; ++i)
			{
				text += std::format(" {}{}={}", prefix, i, values[i]);
			}
			return text;
		}

		void appendBaselineInstances(std::vector<std::string>& lines, const std::string& head, uint pass, const std::vector<uint>& packedEntries)
		{
			for (const uint id : instanceIds(packedEntries))
			{
				lines.push_back(std::format("inst {} pass={} id={}", head, pass, id));
			}
		}

		void appendBaselineSurvivors(std::vector<std::string>& lines, const std::string& head, uint pass, const std::vector<std::array<uint, 3>>& entries)
		{
			for (const uint64_t key : sortedPassKeys(entries, true))
			{
				lines.push_back(std::format("set {} pass={} inst={} cluster={}", head, pass, keyHigh(key), keyLow(key)));
			}
		}

		void recordBaselineCapture(size_t poseIndex, size_t variant, const frameCapture& capture)
		{
			const std::string head = baselineHead(poseIndex, variant);
			std::vector<std::string>& lines = harness().baselineLines;
			lines.push_back(std::format("stats {}{}", head, formatSlots("s", capture.stats)));
			lines.push_back(std::format("sizes {}{}", head, formatSlots("c", capture.clusterSize)));
			appendBaselineInstances(lines, head, 1, capture.pass1Instances);
			appendBaselineInstances(lines, head, 2, capture.pass2Instances);
			appendBaselineSurvivors(lines, head, 1, capture.mainDrawn);
			appendBaselineSurvivors(lines, head, 2, capture.postDrawn);
			logLine(std::format("BASELINE {} pass1Survivors={} pass2Survivors={} pass1Instances={} pass2Instances={}", head,
				survivedCount(capture.mainDrawn), survivedCount(capture.postDrawn), capture.pass1Instances.size(), capture.pass2Instances.size()));
		}

		void writeBaselineFile()
		{
			const std::string& path = harness().baselineFile;
			if (!harness().baselineComplete)
			{
				reportResult(std::format("BASELINE file={} reason=incompleteCapture written=0", path), RESULT_SETUP_ERROR);
				return;
			}
			std::ofstream out(path, std::ios::binary | std::ios::trunc);
			for (const std::string& line : harness().baselineLines)
			{
				out << line << '\n';
			}
			out.close();
			const bool written = !out.fail();
			reportResult(std::format("BASELINE file={} lines={} written={}", path, harness().baselineLines.size(), written ? 1 : 0),
				written ? RESULT_PASS : RESULT_SETUP_ERROR);
		}

		void scheduleBaselineStep(size_t step)
		{
			const size_t poseCount = harness().baselinePoses.size();
			if (step >= poseCount * BASELINE_VARIANT_NAMES.size())
			{
				writeBaselineFile();
				return;
			}
			const size_t poseIndex = step / BASELINE_VARIANT_NAMES.size();
			const size_t variant = step % BASELINE_VARIANT_NAMES.size();
			const cameraPose pose = harness().baselinePoses[poseIndex];

			std::vector<framePlan> frames;
			appendSettledCapture(frames, pose, baselineVariantSwitches(variant), BASELINE_SETTLE_FRAMES);
			scheduleRun(std::move(frames), [step, poseIndex, variant](const std::vector<frameCapture>& captures, bool poseOk)
				{
					if (!poseOk || captures.size() != 1)
					{
						harness().baselineComplete = false;
						reportResult(std::format("BASELINE {} poseOk={} captures={}", baselineHead(poseIndex, variant), poseOk ? 1 : 0, captures.size()),
							RESULT_SETUP_ERROR);
					}
					else
					{
						recordBaselineCapture(poseIndex, variant, captures.front());
					}
					scheduleBaselineStep(step + 1);
				});
		}

		bool collectBaselinePoses()
		{
			std::vector<cameraPose>& poses = harness().baselinePoses;
			poses.clear();
			for (const float poseZ : T1_POSE_Z)
			{
				poses.push_back(t1Pose(poseZ));
			}
			if (rolesResolved())
			{
				poses.push_back(t2aPair(T2A_DISTANCES.front()).b);
				return true;
			}
			return false;
		}

		void startBaselineWrite()
		{
			const std::string& path = harness().baselineFile;
			if (path.empty())
			{
				reportResult(std::format("BASELINE reason=missingEnv {}", BASELINE_FILE_ENV), RESULT_SETUP_ERROR);
				return;
			}
			std::error_code removeError;
			std::filesystem::remove(path, removeError);

			if (!collectBaselinePoses())
			{
				reportResult(std::format("BASELINE pose={} reason=rolesMissing", harness().baselinePoses.size()), RESULT_SETUP_NOT_MET);
			}
			harness().baselineLines.clear();
			harness().baselineComplete = true;
			scheduleBaselineStep(0);
		}

		bool tokenText(const std::string& line, std::string_view key, std::string& value)
		{
			const std::string needle = std::format(" {}=", key);
			const size_t at = line.find(needle);
			if (at == std::string::npos)
			{
				return false;
			}
			const size_t begin = at + needle.size();
			const size_t end = line.find(' ', begin);
			value = line.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
			return !value.empty();
		}

		bool tokenUint(const std::string& line, std::string_view key, uint& value)
		{
			std::string text;
			if (!tokenText(line, key, text))
			{
				return false;
			}
			const char* const last = text.data() + text.size();
			const auto [stop, error] = std::from_chars(text.data(), last, value);
			return error == std::errc{} && stop == last;
		}

		bool parseBaselineLine(const std::string& line, baselineMap& baseline)
		{
			const bool isSet = line.starts_with("set ");
			const bool isInstance = line.starts_with("inst ");
			if (!isSet && !isInstance)
			{
				return true;
			}
			uint pose = 0;
			uint pass = 0;
			std::string variant;
			if (!tokenUint(line, "pose", pose) || !tokenText(line, "variant", variant) || !tokenUint(line, "pass", pass) || pass < 1 || pass > 2)
			{
				return false;
			}
			baselineEntry& entry = baseline[{ pose, variant }];
			entry.seen = true;
			if (isSet)
			{
				uint instance = 0;
				uint cluster = 0;
				if (!tokenUint(line, "inst", instance) || !tokenUint(line, "cluster", cluster))
				{
					return false;
				}
				entry.survivors[pass - 1].push_back(pairKey(instance, cluster));
				return true;
			}
			uint id = 0;
			if (!tokenUint(line, "id", id))
			{
				return false;
			}
			entry.instances[pass - 1].push_back(id);
			return true;
		}

		bool loadBaseline(const std::string& path, baselineMap& baseline, std::string& error)
		{
			std::ifstream in(path, std::ios::binary);
			if (!in)
			{
				error = "cannotOpen";
				return false;
			}
			std::string line;
			size_t lineNumber = 0;
			while (std::getline(in, line))
			{
				++lineNumber;
				if (!line.empty() && line.back() == '\r')
				{
					line.pop_back();
				}
				if (!parseBaselineLine(line, baseline))
				{
					error = std::format("malformedLine={}", lineNumber);
					return false;
				}
			}
			for (auto& [key, entry] : baseline)
			{
				for (size_t pass = 0; pass < 2; ++pass)
				{
					std::sort(entry.survivors[pass].begin(), entry.survivors[pass].end());
					std::sort(entry.instances[pass].begin(), entry.instances[pass].end());
				}
			}
			return true;
		}

		std::string configName(const traversalConfig& config)
		{
			return std::format("depth={} groups={} batch={}", config.seedDepth, config.groups, config.batch);
		}

		void compareCapture(const frameCapture& capture, const baselineEntry& expected, const std::string& head, compareAccumulator& accumulator)
		{
			std::string reasons;
			bool ok = traversalInvariantsHold(capture, "run", reasons);
			requireCheck(traversalDropTotal(capture) == 0, "drops", ok, reasons);
			const std::array<std::vector<uint64_t>, 2> survivors = { sortedPassKeys(capture.mainDrawn, true), sortedPassKeys(capture.postDrawn, true) };
			for (size_t pass = 0; pass < 2; ++pass)
			{
				const pairDiff diff = comparePairMultisets(survivors[pass], expected.survivors[pass]);
				const bool same = diff.missing.empty() && diff.extra.empty() && survivors[pass].size() == expected.survivors[pass].size();
				requireCheck(same, std::format("pass{}SurvivorsDiffer", pass + 1), ok, reasons);
				if (!same)
				{
					logPairSet(std::format("{} pass{} missing", head, pass + 1), diff.missing);
					logPairSet(std::format("{} pass{} extra", head, pass + 1), diff.extra);
				}
			}
			std::vector<uint64_t> unionRun = survivors[0];
			unionRun.insert(unionRun.end(), survivors[1].begin(), survivors[1].end());
			std::sort(unionRun.begin(), unionRun.end());
			std::vector<uint64_t> unionExpected = expected.survivors[0];
			unionExpected.insert(unionExpected.end(), expected.survivors[1].begin(), expected.survivors[1].end());
			std::sort(unionExpected.begin(), unionExpected.end());
			requireCheck(unionRun == unionExpected, "unionSurvivorsDiffer", ok, reasons);
			requireCheck(instanceIds(capture.pass1Instances) == expected.instances[0] && instanceIds(capture.pass2Instances) == expected.instances[1], "instanceListsDiffer", ok, reasons);

			++accumulator.captures;
			if (!ok)
			{
				++accumulator.mismatched;
				if (accumulator.reasons.size() < MAX_PRINTED_REASONS)
				{
					accumulator.reasons.push_back(std::format("[{}{}]", head, reasons));
				}
			}
			logLine(std::format("COMPARE {} pass1={}/{} pass2={}/{} ok={}", head, survivors[0].size(), expected.survivors[0].size(),
				survivors[1].size(), expected.survivors[1].size(), ok ? 1 : 0));
		}

		void scheduleCompareStep(size_t step)
		{
			const size_t posesPerConfig = harness().baselinePoses.size() * BASELINE_VARIANT_NAMES.size();
			const size_t configIndex = step / posesPerConfig;
			if (configIndex >= harness().compareConfigs.size())
			{
				return;
			}
			const size_t within = step % posesPerConfig;
			const size_t poseIndex = within / BASELINE_VARIANT_NAMES.size();
			const size_t variant = within % BASELINE_VARIANT_NAMES.size();
			const traversalConfig config = harness().compareConfigs[configIndex];
			const cameraPose pose = harness().baselinePoses[poseIndex];

			std::vector<framePlan> frames;
			appendSettledCapture(frames, pose, withTraversal(baselineVariantSwitches(variant), config), BASELINE_SETTLE_FRAMES);
			scheduleRun(std::move(frames), [step, posesPerConfig, configIndex, poseIndex, variant, config](const std::vector<frameCapture>& captures, bool poseOk)
				{
					compareAccumulator& accumulator = harness().compare;
					const std::string head = std::format("{} {}", configName(config), baselineHead(poseIndex, variant));
					const auto found = harness().baseline.find({ poseIndex, BASELINE_VARIANT_NAMES[variant] });
					if (!poseOk || captures.size() != 1 || found == harness().baseline.end())
					{
						++accumulator.captures;
						++accumulator.mismatched;
						accumulator.reasons.push_back(std::format("[{} poseOk={} captures={} baselineEntry={}]", head, poseOk ? 1 : 0, captures.size(), found == harness().baseline.end() ? 0 : 1));
					}
					else
					{
						compareCapture(captures.front(), found->second, head, accumulator);
					}

					if ((step + 1) % posesPerConfig == 0)
					{
						std::string reasonText;
						for (const std::string& reason : accumulator.reasons)
						{
							reasonText += " " + reason;
						}
						reportResult(std::format("COMPARE {} captures={} mismatched={}{}", configName(harness().compareConfigs[configIndex]), accumulator.captures, accumulator.mismatched,
							reasonText), accumulator.mismatched == 0 && accumulator.captures == posesPerConfig ? RESULT_PASS : RESULT_FAIL);
						accumulator = compareAccumulator{};
					}
					scheduleCompareStep(step + 1);
				});
		}

		void startBaselineCompare()
		{
			const std::string& path = harness().baselineFile;
			if (path.empty())
			{
				reportResult(std::format("COMPARE reason=missingEnv {}", BASELINE_FILE_ENV), RESULT_SETUP_ERROR);
				return;
			}
			std::string error;
			harness().baseline.clear();
			if (!loadBaseline(path, harness().baseline, error))
			{
				reportResult(std::format("COMPARE file={} reason={}", path, error), RESULT_SETUP_ERROR);
				return;
			}
			const bool rolesOk = collectBaselinePoses();
			const size_t baselinePoseCount = harness().baseline.empty() ? 0 : harness().baseline.rbegin()->first.first + 1;
			bool complete = baselinePoseCount == harness().baselinePoses.size();
			for (size_t pose = 0; pose < harness().baselinePoses.size(); ++pose)
			{
				for (const char* variantName : BASELINE_VARIANT_NAMES)
				{
					const auto found = harness().baseline.find({ pose, variantName });
					complete = complete && found != harness().baseline.end() && found->second.seen && !found->second.survivors[0].empty();
				}
			}
			if (!complete)
			{
				reportResult(std::format("COMPARE file={} reason=baselinePosesDoNotMatch baselinePoses={} runPoses={} rolesResolved={}", path, baselinePoseCount,
					harness().baselinePoses.size(), rolesOk ? 1 : 0), RESULT_SETUP_ERROR);
				return;
			}

			harness().compareConfigs.clear();
			for (const uint depth : COMPARE_SEED_DEPTHS)
			{
				for (const uint groups : COMPARE_GROUPS)
				{
					for (const uint batch : COMPARE_BATCHES)
					{
						harness().compareConfigs.push_back({ depth, groups, batch });
					}
				}
			}
			harness().compare = compareAccumulator{};
			logLine(std::format("COMPARE file={} configs={} poses={}", path, harness().compareConfigs.size(), harness().baselinePoses.size()));
			scheduleCompareStep(0);
		}

#if ENGINE_USE_MS
		constexpr uint MESHEQ_SETTLE_FRAMES = 5;
		constexpr size_t MESHEQ_MIN_COVERED_PIXELS = 1000;
		constexpr size_t MESHEQ_TIE_LIMIT_DIVISOR = 1000;
		constexpr uint VISID_TRI_BITS = 6;
		constexpr uint VISID_TRI_MASK = (1u << VISID_TRI_BITS) - 1u;
		constexpr uint VISID_CLUSTER_MASK = (1u << 18) - 1u;
		constexpr uint CLUSTER_INDEX_CAPACITY = 3 * THREADS_NUM_CLUSTERS;
		constexpr uint PACKED_OBJECT_SHIFT = 16;
		constexpr std::array<const char*, 2> MESHEQ_VARIANT_NAMES = { "production", "hzbOff" };
		constexpr DirectX::XMFLOAT3 MESHEQ_OVERVIEW_OFFSET = { 0.0f, 1.0f, 2.5f };

		struct meshPixelKey
		{
			uint packedID = 0;
			uint indexOffset = 0;
			uint triangle = 0;

			bool operator==(const meshPixelKey&) const = default;
		};

		struct meshEquivalenceTally
		{
			size_t coveredVertex = 0;
			size_t coveredMesh = 0;
			size_t covered = 0;
			size_t coverageMismatch = 0;
			size_t mismatches = 0;
			size_t ties = 0;
			size_t badVisibleTri = 0;
			size_t badMeshTri = 0;
			uint maxSameKeyUlp = 0;
			std::vector<uint> coveredObjects;
		};

		uint meshTriangleCount(uint indexCount)
		{
			return (std::min)((std::min)(indexCount, CLUSTER_INDEX_CAPACITY) / 3, THREADS_NUM_CLUSTERS);
		}

		uint visIDSlot(uint visID)
		{
			return (visID >> VISID_TRI_BITS) & VISID_CLUSTER_MASK;
		}

		bool vertexPathPixelKey(const culldebug::visBufferCapture& vis, uint visID, meshPixelKey& key)
		{
			const uint slot = visIDSlot(visID);
			const uint compactedTri = visID & VISID_TRI_MASK;
			if (slot >= vis.clusterArgs.size())
			{
				return false;
			}
			const std::array<uint, 3>& args = vis.clusterArgs[slot];
			const size_t entry = static_cast<size_t>(slot) * THREADS_NUM_CLUSTERS + compactedTri;
			if (compactedTri >= args[1] / 3 || entry >= vis.visibleTris.size())
			{
				return false;
			}
			const uint firstIndex = vis.visibleTris[entry];
			if (firstIndex < args[0])
			{
				return false;
			}
			const uint indexDelta = firstIndex - args[0];
			if (indexDelta % 3 != 0 || indexDelta / 3 >= THREADS_NUM_CLUSTERS)
			{
				return false;
			}
			key = { args[2], args[0], indexDelta / 3 };
			return true;
		}

		bool meshPathPixelKey(const culldebug::visBufferCapture& vis, uint visID, meshPixelKey& key)
		{
			const uint slot = visIDSlot(visID);
			const uint triangle = visID & VISID_TRI_MASK;
			if (slot >= vis.clusterArgs.size())
			{
				return false;
			}
			const std::array<uint, 3>& args = vis.clusterArgs[slot];
			if (triangle >= meshTriangleCount(args[1]))
			{
				return false;
			}
			key = { args[2], args[0], triangle };
			return true;
		}

		std::vector<uint64_t> clusterIdentities(const culldebug::visBufferCapture& vis)
		{
			std::vector<uint64_t> keys;
			keys.reserve(vis.clusterArgs.size());
			for (const std::array<uint, 3>& args : vis.clusterArgs)
			{
				keys.push_back(pairKey(args[2], args[0]));
			}
			std::sort(keys.begin(), keys.end());
			return keys;
		}

		std::array<uint, 4> triangleStats(const frameCapture& capture)
		{
			return { capture.stats[SNAPSHOT + cullslots::STAT_TRI_CANDIDATE_SLOT], capture.stats[SNAPSHOT + cullslots::STAT_TRI_SURVIVOR_SLOT],
				capture.stats[cullslots::STAT_TRI_CANDIDATE_SLOT], capture.stats[cullslots::STAT_TRI_SURVIVOR_SLOT] };
		}

		uint64_t compactedTriangleSum(const culldebug::visBufferCapture& vis)
		{
			uint64_t sum = 0;
			for (const std::array<uint, 3>& args : vis.clusterArgs)
			{
				sum += args[1] / 3;
			}
			return sum;
		}

		uint64_t meshTriangleSum(const culldebug::visBufferCapture& vis)
		{
			uint64_t sum = 0;
			for (const std::array<uint, 3>& args : vis.clusterArgs)
			{
				sum += meshTriangleCount(args[1]);
			}
			return sum;
		}

		bool visBufferComplete(const culldebug::visBufferCapture& vis)
		{
			const size_t pixels = static_cast<size_t>(vis.width) * vis.height;
			return pixels != 0 && vis.visID.size() == pixels && vis.depth.size() == pixels
				&& vis.visibleTris.size() == vis.clusterArgs.size() * THREADS_NUM_CLUSTERS;
		}

		size_t coveredPixels(const culldebug::visBufferCapture& vis)
		{
			return static_cast<size_t>(std::count_if(vis.depth.begin(), vis.depth.end(), [](float depth) { return depth > 0.0f; }));
		}

		uint ulpDistance(float a, float b)
		{
			const uint bitsA = std::bit_cast<uint>(a);
			const uint bitsB = std::bit_cast<uint>(b);
			return bitsA > bitsB ? bitsA - bitsB : bitsB - bitsA;
		}

		meshEquivalenceTally comparePixels(const culldebug::visBufferCapture& vertexVis, const culldebug::visBufferCapture& meshVis)
		{
			meshEquivalenceTally tally;
			tally.coveredVertex = coveredPixels(vertexVis);
			tally.coveredMesh = coveredPixels(meshVis);
			for (size_t pixel = 0; pixel < vertexVis.depth.size(); ++pixel)
			{
				const float vertexDepth = vertexVis.depth[pixel];
				const float meshDepth = meshVis.depth[pixel];
				const bool vertexCovered = vertexDepth > 0.0f;
				const bool meshCovered = meshDepth > 0.0f;
				if (vertexCovered != meshCovered)
				{
					++tally.coverageMismatch;
					continue;
				}
				if (!vertexCovered)
				{
					continue;
				}
				++tally.covered;

				meshPixelKey vertexKey;
				meshPixelKey meshKey;
				const bool vertexKeyOk = vertexPathPixelKey(vertexVis, vertexVis.visID[pixel], vertexKey);
				const bool meshKeyOk = meshPathPixelKey(meshVis, meshVis.visID[pixel], meshKey);
				if (!vertexKeyOk)
				{
					++tally.badVisibleTri;
				}
				if (!meshKeyOk)
				{
					++tally.badMeshTri;
				}
				if (!vertexKeyOk || !meshKeyOk)
				{
					continue;
				}
				tally.coveredObjects.push_back(meshKey.packedID >> PACKED_OBJECT_SHIFT);

				if (vertexKey == meshKey)
				{
					tally.maxSameKeyUlp = (std::max)(tally.maxSameKeyUlp, ulpDistance(vertexDepth, meshDepth));
				}
				else if (std::bit_cast<uint>(vertexDepth) == std::bit_cast<uint>(meshDepth))
				{
					++tally.ties;
				}
				else
				{
					++tally.mismatches;
				}
			}
			tally.coveredObjects = uniqueSorted(std::move(tally.coveredObjects));
			return tally;
		}

		bool objectUsesMesh(uint objectIndex, uint meshIndex)
		{
			const object* objects = e_globWorld.getObjects();
			if (objects == nullptr || objectIndex >= e_globWorld.objectNum)
			{
				return false;
			}
			return objects[objectIndex].getMeshIdx() == meshIndex;
		}

		bool coversTerrain(const std::vector<uint>& objects)
		{
			return std::any_of(objects.begin(), objects.end(), [](uint objectIndex) { return objectUsesMesh(objectIndex, msh::MESH_TERRAIN); });
		}

		bool coversBunny(const std::vector<uint>& objects)
		{
			return harness().roles.hasTarget && containsId(objects, harness().roles.target);
		}

		std::string formatTriangleStats(const std::array<uint, 4>& values)
		{
			return std::format("p1={}/{} p2={}/{}", values[0], values[1], values[2], values[3]);
		}

		RESULT evaluateMeshEquivalence(size_t variant, const frameCapture& vertexRun, const frameCapture& meshRun, std::string& details, std::string& reasons)
		{
			const culldebug::visBufferCapture& vertexVis = vertexRun.visBuffer;
			const culldebug::visBufferCapture& meshVis = meshRun.visBuffer;
			details = std::format("size={}x{} meshPathRan={}/{} survivors={}/{}", meshVis.width, meshVis.height,
				vertexVis.meshPathRan ? 1 : 0, meshVis.meshPathRan ? 1 : 0, vertexVis.clusterArgs.size(), meshVis.clusterArgs.size());

			if (!visBufferComplete(vertexVis) || !visBufferComplete(meshVis) || vertexVis.width != meshVis.width || vertexVis.height != meshVis.height)
			{
				reasons += " visBufferNotCaptured";
				return RESULT_SETUP_ERROR;
			}
			if (!meshVis.meshPathRan)
			{
				reasons += " meshPathDidNotRun";
				return RESULT_SETUP_NOT_MET;
			}
			if (vertexVis.meshPathRan)
			{
				reasons += " vertexCaptureRanMeshPath";
				return RESULT_SETUP_NOT_MET;
			}
			if (meshRun.stats[SNAPSHOT + cullslots::STAT_TRI_CANDIDATE_SLOT] == 0)
			{
				reasons += " meshTriangleStatsZero";
				return RESULT_SETUP_NOT_MET;
			}
			if (traversalDropTotal(vertexRun) != 0 || traversalDropTotal(meshRun) != 0)
			{
				reasons += " drops";
				return RESULT_SETUP_NOT_MET;
			}

			const meshEquivalenceTally tally = comparePixels(vertexVis, meshVis);
			const std::array<uint, 4> vertexTris = triangleStats(vertexRun);
			const std::array<uint, 4> meshTris = triangleStats(meshRun);
			const bool bunny = coversBunny(tally.coveredObjects);
			const bool terrain = coversTerrain(tally.coveredObjects);
			details += std::format(" covered={} coveredVertex={} coveredMesh={} coverageMismatch={} mismatches={} ties={} maxSameKeyUlp={} badVisibleTri={} badMeshTri={} tris[vertex {} mesh {}] objects={} bunny={} terrain={}",
				tally.covered, tally.coveredVertex, tally.coveredMesh, tally.coverageMismatch, tally.mismatches, tally.ties, tally.maxSameKeyUlp,
				tally.badVisibleTri, tally.badMeshTri, formatTriangleStats(vertexTris), formatTriangleStats(meshTris), tally.coveredObjects.size(), bunny ? 1 : 0, terrain ? 1 : 0);

			if (tally.coveredVertex < MESHEQ_MIN_COVERED_PIXELS || tally.coveredMesh < MESHEQ_MIN_COVERED_PIXELS)
			{
				reasons += " lowCoverage";
				return RESULT_SETUP_NOT_MET;
			}

			const bool survivorsSame = clusterIdentities(vertexVis) == clusterIdentities(meshVis)
				&& sortedPassKeys(vertexRun.mainDrawn, true) == sortedPassKeys(meshRun.mainDrawn, true)
				&& sortedPassKeys(vertexRun.postDrawn, true) == sortedPassKeys(meshRun.postDrawn, true);
			if (!survivorsSame)
			{
				const bool hzbOffVariant = variant == 1;
				reasons += hzbOffVariant ? " survivorsDifferWithoutHzb" : " survivorsDiffer";
				return hzbOffVariant ? RESULT_FAIL : RESULT_SETUP_NOT_MET;
			}

			bool ok = true;
			ok = traversalInvariantsHold(vertexRun, "vertex", reasons) && ok;
			ok = traversalInvariantsHold(meshRun, "mesh", reasons) && ok;
			requireCheck(tally.coverageMismatch == 0, "coverageMismatch", ok, reasons);
			requireCheck(tally.mismatches == 0, "keyMismatchAtDifferentDepth", ok, reasons);
			requireCheck(tally.ties * MESHEQ_TIE_LIMIT_DIVISOR <= tally.covered, "tiesAboveOnePerMille", ok, reasons);
			requireCheck(tally.badVisibleTri == 0, "badVisibleTri", ok, reasons);
			requireCheck(tally.badMeshTri == 0, "badMeshTri", ok, reasons);
			requireCheck(vertexTris == meshTris, "triangleStatsDiffer", ok, reasons);
			requireCheck(compactedTriangleSum(vertexVis) == static_cast<uint64_t>(vertexTris[1]) + vertexTris[3], "vertexCompactedArgsNotSurvivorStat", ok, reasons);
			requireCheck(meshTriangleSum(meshVis) == static_cast<uint64_t>(meshTris[0]) + meshTris[2], "meshArgsNotCandidateStat", ok, reasons);
			requireCheck(meshTris[1] <= meshTris[0] && meshTris[3] <= meshTris[2], "survivorsAboveCandidates", ok, reasons);

			if (ok && bunny && terrain)
			{
				harness().meshBunnyAndTerrainPassed = true;
			}
			return ok ? RESULT_PASS : RESULT_FAIL;
		}

		std::vector<framePlan> meshEquivalenceFrames(const cameraPose& pose, size_t variant)
		{
			std::vector<framePlan> frames;
			const switches base = variant == 0 ? switches{} : hzbOff();
			for (const culldebug::geometryPath path : { culldebug::geometryPath::vertex, culldebug::geometryPath::mesh })
			{
				switches settle = base;
				settle.forcePath = path;
				for (uint i = 0; i < MESHEQ_SETTLE_FRAMES; ++i)
				{
					frames.push_back({ pose, settle });
				}
				switches captured = capturing(settle);
				captured.captureVisBuffer = true;
				frames.push_back({ pose, captured });
			}
			return frames;
		}

		void finishMeshEquivalence()
		{
			const harnessState& state = harness();
			const std::string head = std::format("MESHEQ SUMMARY runs={} passed={} bunnyAndTerrainPassed={}", state.meshRunsEvaluated, state.meshRunsPassed,
				state.meshBunnyAndTerrainPassed ? 1 : 0);
			if (state.meshRunsEvaluated == 0 || state.meshRunsPassed != state.meshRunsEvaluated)
			{
				reportResult(head + " reason=notEveryPoseAndVariantPassed", RESULT_SETUP_ERROR);
				return;
			}
			if (!state.meshBunnyAndTerrainPassed)
			{
				reportResult(head + " reason=noPassingPoseCoversBunnyAndTerrain", RESULT_SETUP_ERROR);
				return;
			}
			logLine(head);
		}

		void scheduleMeshEquivalenceStep(size_t step)
		{
			const size_t poseCount = harness().meshPoses.size();
			if (step >= poseCount * MESHEQ_VARIANT_NAMES.size())
			{
				finishMeshEquivalence();
				return;
			}
			const size_t poseIndex = step / MESHEQ_VARIANT_NAMES.size();
			const size_t variant = step % MESHEQ_VARIANT_NAMES.size();
			scheduleRun(meshEquivalenceFrames(harness().meshPoses[poseIndex], variant), [step, poseIndex, variant](const std::vector<frameCapture>& captures, bool poseOk)
				{
					const std::string head = std::format("MESHEQ pose={} variant={}", poseIndex, MESHEQ_VARIANT_NAMES[variant]);
					++harness().meshRunsEvaluated;
					if (!poseOk || captures.size() != 2)
					{
						reportResult(std::format("{} poseOk={} captures={}", head, poseOk ? 1 : 0, captures.size()), RESULT_SETUP_ERROR);
					}
					else
					{
						std::string details;
						std::string reasons;
						const RESULT result = evaluateMeshEquivalence(variant, captures[0], captures[1], details, reasons);
						if (result == RESULT_PASS)
						{
							++harness().meshRunsPassed;
						}
						reportResult(std::format("{} {}{}", head, details, reasonsSuffix(reasons)), result);
					}
					scheduleMeshEquivalenceStep(step + 1);
				});
		}

		void collectMeshEquivalencePoses()
		{
			std::vector<cameraPose>& poses = harness().meshPoses;
			poses.clear();
			for (const float poseZ : T1_POSE_Z)
			{
				poses.push_back(t1Pose(poseZ));
			}
			if (rolesResolved())
			{
				poses.push_back(t2aPair(T2A_DISTANCES.front()).b);
			}
			if (harness().roles.hasTarget)
			{
				const DirectX::XMFLOAT3& target = harness().roles.targetPosition;
				const DirectX::XMFLOAT3 overview = { target.x + MESHEQ_OVERVIEW_OFFSET.x, target.y + MESHEQ_OVERVIEW_OFFSET.y, target.z + MESHEQ_OVERVIEW_OFFSET.z };
				poses.push_back({ overview, directionBetween(overview, target) });
			}
		}

		void startMeshEquivalence()
		{
			if (!e_globRenderer.isMeshShaderAvailable())
			{
				reportResult("MESHEQ reason=meshShaderUnavailable", RESULT_SETUP_NOT_MET);
				return;
			}
			if (render::getpipelinestate(render::PSO_VISBUFFERMESH) == nullptr)
			{
				reportResult("MESHEQ reason=meshPipelineStateMissing", RESULT_SETUP_NOT_MET);
				return;
			}
			harness().meshRunsEvaluated = 0;
			harness().meshRunsPassed = 0;
			harness().meshBunnyAndTerrainPassed = false;
			collectMeshEquivalencePoses();
			logLine(std::format("MESHEQ poses={} variants={} rolesResolved={}", harness().meshPoses.size(), MESHEQ_VARIANT_NAMES.size(), rolesResolved() ? 1 : 0));
			scheduleMeshEquivalenceStep(0);
		}
#else
		void startMeshEquivalence()
		{
			reportResult("MESHEQ reason=engineBuiltWithoutMeshShaders", RESULT_SETUP_NOT_MET);
		}
#endif // ENGINE_USE_MS

		void startSelectedMode()
		{
			const std::string& modeName = harness().modeName;
			if (modeName.empty())
			{
				scheduleT1(0);
				return;
			}
			logLine(std::format("MODE {}", modeName));
			if (modeName == BASELINE_WRITE_MODE)
			{
				startBaselineWrite();
				return;
			}
			if (modeName == BASELINE_COMPARE_MODE)
			{
				startBaselineCompare();
				return;
			}
			if (modeName == MESH_EQUIVALENCE_MODE)
			{
				startMeshEquivalence();
				return;
			}
			reportResult(std::format("MODE unsupported={}", modeName), RESULT_SETUP_ERROR);
		}

		void beginFrame()
		{
			if (harness().finished)
			{
				return;
			}
			if (harness().warmupRemaining > 0 || harness().runCursor >= harness().runFrames.size())
			{
				culldebug::editSwitches() = switches{};
				return;
			}
			const framePlan& plan = harness().runFrames[harness().runCursor];
			culldebug::editSwitches() = plan.frameSwitches;
			if (!applyPose(plan.pose))
			{
				harness().runPoseOk = false;
			}
		}

		void submitCapture(const frameCapture& capture)
		{
			if (harness().finished || harness().runCursor >= harness().runFrames.size() || !harness().runFrames[harness().runCursor].frameSwitches.capture)
			{
				return;
			}
			harness().runCaptures.push_back(capture);
		}

		void endFrame()
		{
			if (harness().finished)
			{
				return;
			}

			++harness().frameCount;
			if (harness().frameCount >= frameLimit())
			{
				logLine(std::format("TIMEOUT frames={}", harness().frameCount));
				harness().finished = true;
				culldebug::editSwitches() = switches{};
				PostQuitMessage(0);
				return;
			}

			if (harness().warmupRemaining > 0)
			{
				--harness().warmupRemaining;
				if (harness().warmupRemaining == 0)
				{
					resolveRoles();
					startSelectedMode();
					if (harness().runFrames.empty())
					{
						finishHarness();
					}
				}
				return;
			}

			if (harness().runCursor < harness().runFrames.size())
			{
				++harness().runCursor;
			}
			if (harness().runCursor < harness().runFrames.size())
			{
				return;
			}

			const runCallback onComplete = std::exchange(harness().onRunComplete, nullptr);
			const std::vector<frameCapture> captures = std::exchange(harness().runCaptures, {});
			const bool poseOk = harness().runPoseOk;
			harness().runFrames.clear();
			harness().runCursor = 0;

			if (onComplete)
			{
				onComplete(captures, poseOk);
			}
			if (harness().runFrames.empty())
			{
				finishHarness();
			}
		}
	}

	void install()
	{
		harness().modeName = environmentValue(MODE_ENV);
		harness().baselineFile = environmentValue(BASELINE_FILE_ENV);
		culldebug::frameHooks hooks;
		hooks.beginFrame = beginFrame;
		hooks.onCapture = submitCapture;
		hooks.endFrame = endFrame;
		culldebug::setFrameHooks(hooks);
	}

	int exitCode()
	{
		const resultCounts& results = harness().results;
		const bool passed = harness().completed && results.fail == 0 && results.setupError == 0 && results.pass > 0;
		return passed ? 0 : 1;
	}
}
