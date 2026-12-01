#include <world/sgh_bake.hpp>
#include "sgh_internal.hpp"
#include <system/logger.hpp>

#include <algorithm>
#include <bit>
#if ENGINE_VALIDATOR_ON
#include <chrono>
#endif // ENGINE_VALIDATOR_ON
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <numeric>
#include <thread>
#include <vector>

namespace sgh
{
	namespace
	{
		constexpr uint32_t PAR_CHUNK = 64;

		template <typename Fn>
		void runParallelJob(uint32_t count, uint32_t threadCount, Fn fn)
		{
			if (count == 0)
			{
				return;
			}

			const uint32_t chunkCount = (count + PAR_CHUNK - 1) / PAR_CHUNK;
			const uint32_t t = (std::max)(1u, (std::min)(threadCount, chunkCount));

			BuildFailureCounter* const failureCounter = currentBuildFailureCounter();
			auto worker = [&](uint32_t tid)
			{
				const BuildFailureScope failureScope(failureCounter);
				for (uint32_t c = tid; c < chunkCount; c += t)
				{
					const uint32_t b = c * PAR_CHUNK;
					fn(b, (std::min)(b + PAR_CHUNK, count));
				}
			};

			if (t <= 1)
			{
				worker(0);
				return;
			}

			std::vector<std::thread> threads;
			threads.reserve(t);
			for (uint32_t i = 0; i < t; ++i)
			{
				threads.emplace_back(worker, i);
			}
			for (std::thread& th : threads)
			{
				th.join();
			}
		}

		struct IAabb
		{
			int32_t mn[3];
			int32_t mx[3];
		};

		IAabb unionBox(const IAabb& a, const IAabb& b)
		{
			IAabb r{};
			for (int i = 0; i < 3; ++i)
			{
				r.mn[i] = (std::min)(a.mn[i], b.mn[i]);
				r.mx[i] = (std::max)(a.mx[i], b.mx[i]);
			}
			return r;
		}

		template <typename Box>
		bool sameBounds(const Box& a, const Box& b)
		{
			for (int i = 0; i < 3; ++i)
			{
				if (a.mn[i] != b.mn[i] || a.mx[i] != b.mx[i])
				{
					return false;
				}
			}
			return true;
		}

		constexpr uint32_t WORLD_EXTENT_LOG2 = 30;
		constexpr uint32_t MERGE_K_MAX = 3;

		static_assert(MERGE_K_MAX <= (std::numeric_limits<uint64_t>::max)() / (3ull << (2 * WORLD_EXTENT_LOG2)));
		static_assert(5ull <= (std::numeric_limits<uint64_t>::max)() / (3ull << (2 * WORLD_EXTENT_LOG2)));
		static_assert(WORLD_EXTENT_LOG2 + PROMOTE_LEVELS + 1 < 62);
		static_assert(QUANT_SHIFT <= QUANT_SHIFT_MAX);

		uint64_t surfaceArea(const IAabb& b)
		{
			const uint64_t dx = (std::max)(uint64_t{ 1 }, static_cast<uint64_t>(static_cast<int64_t>(b.mx[0]) - b.mn[0]));
			const uint64_t dy = (std::max)(uint64_t{ 1 }, static_cast<uint64_t>(static_cast<int64_t>(b.mx[1]) - b.mn[1]));
			const uint64_t dz = (std::max)(uint64_t{ 1 }, static_cast<uint64_t>(static_cast<int64_t>(b.mx[2]) - b.mn[2]));
			return dx * dy + dy * dz + dz * dx;
		}

		int64_t longestAxis(const IAabb& b)
		{
			int64_t longest = 1;
			for (int a = 0; a < 3; ++a)
			{
				longest = (std::max)(longest, static_cast<int64_t>(b.mx[a]) - b.mn[a]);
			}
			return longest;
		}

		int64_t floorToPow2Multiple(int64_t v, uint32_t s)
		{
			SGH_VERIFY(s < 62);
			if (s >= 62)
			{
				return 0;
			}
			if (v >= 0)
			{
				return (v >> s) << s;
			}
			const int64_t roundUpBias = (int64_t{ 1 } << s) - 1;
			return -(((-v + roundUpBias) >> s) << s);
		}

		uint64_t part1by2(uint64_t v)
		{
			v &= 0x1fffffull;
			v = (v | (v << 32)) & 0x1f00000000ffffull;
			v = (v | (v << 16)) & 0x1f0000ff0000ffull;
			v = (v | (v << 8))  & 0x100f00f00f00f00full;
			v = (v | (v << 4))  & 0x10c30c30c30c30c3ull;
			v = (v | (v << 2))  & 0x1249249249249249ull;
			return v;
		}

		uint64_t morton3(uint64_t x, uint64_t y, uint64_t z)
		{
			return part1by2(x) | (part1by2(y) << 1) | (part1by2(z) << 2);
		}

		struct MortonKey
		{
			uint64_t hi = 0;
			uint64_t lo = 0;

			auto operator<=>(const MortonKey&) const = default;
		};

		MortonKey interleave96(uint32_t x, uint32_t y, uint32_t z)
		{
			constexpr uint64_t LOW_MASK = 0x1fffffull;
			const uint64_t lowPart = morton3(x & LOW_MASK, y & LOW_MASK, z & LOW_MASK);
			const uint64_t highPart = morton3(x >> 21, y >> 21, z >> 21);
			MortonKey key;
			key.lo = lowPart | (highPart << 63);
			key.hi = highPart >> 1;
			return key;
		}

		uint64_t compact1by2(uint64_t v)
		{
			v &= 0x1249249249249249ull;
			v = (v | (v >> 2)) & 0x10c30c30c30c30c3ull;
			v = (v | (v >> 4)) & 0x100f00f00f00f00full;
			v = (v | (v >> 8)) & 0x1f0000ff0000ffull;
			v = (v | (v >> 16)) & 0x1f00000000ffffull;
			v = (v | (v >> 32)) & 0x1fffffull;
			return v;
		}

		void deinterleave96(const MortonKey& k, uint32_t out[3])
		{
			constexpr uint64_t LOW_PART_MASK = (1ull << 63) - 1;
			const uint64_t lowPart = k.lo & LOW_PART_MASK;
			const uint64_t highPart = (k.hi << 1) | (k.lo >> 63);
			for (int a = 0; a < 3; ++a)
			{
				const uint64_t lowAxis = compact1by2(lowPart >> a);
				const uint64_t highAxis = compact1by2(highPart >> a);
				out[a] = static_cast<uint32_t>(lowAxis | (highAxis << 21));
			}
		}

		MortonKey shr128(const MortonKey& k, uint32_t bits)
		{
			SGH_VERIFY(bits < 64);
			if (bits == 0)
			{
				return k;
			}
			MortonKey r;
			r.lo = (k.lo >> bits) | (k.hi << (64 - bits));
			r.hi = k.hi >> bits;
			return r;
		}

		MortonKey absDiff128(const MortonKey& a, const MortonKey& b)
		{
			const MortonKey& larger = (a < b) ? b : a;
			const MortonKey& smaller = (a < b) ? a : b;
			MortonKey r;
			r.lo = larger.lo - smaller.lo;
			r.hi = larger.hi - smaller.hi - ((larger.lo < smaller.lo) ? 1ull : 0ull);
			return r;
		}

		uint32_t ceilLog2(int64_t d)
		{
			return d <= 1 ? 0u : static_cast<uint32_t>(std::bit_width(static_cast<uint64_t>(d - 1)));
		}

		float roundDown(double exact)
		{
			float f = static_cast<float>(exact);
			if (static_cast<double>(f) > exact)
			{
				f = std::nextafter(f, -std::numeric_limits<float>::infinity());
			}
			return f;
		}

		float roundUp(double exact)
		{
			float f = static_cast<float>(exact);
			if (static_cast<double>(f) < exact)
			{
				f = std::nextafter(f, std::numeric_limits<float>::infinity());
			}
			return f;
		}

		float toFloatDown(int64_t q)
		{
			return roundDown(std::ldexp(static_cast<double>(q), -static_cast<int>(QUANT_SHIFT)));
		}

		float toFloatUp(int64_t q)
		{
			return roundUp(std::ldexp(static_cast<double>(q), -static_cast<int>(QUANT_SHIFT)));
		}

		struct ByteWriter
		{
			std::vector<uint8_t> bytes;

			template <typename T>
			void put(const T& v)
			{
				const size_t o = bytes.size();
				bytes.resize(o + sizeof(T));
				std::memcpy(bytes.data() + o, &v, sizeof(T));
			}

			void padTo(size_t align)
			{
				while (bytes.size() % align != 0)
				{
					bytes.push_back(0);
				}
			}
		};

		void setLaneBox(Node& node, uint32_t lane, const FloatBox& box)
		{
			node.minX[lane] = box.mn[0];
			node.minY[lane] = box.mn[1];
			node.minZ[lane] = box.mn[2];
			node.maxX[lane] = box.mx[0];
			node.maxY[lane] = box.mx[1];
			node.maxZ[lane] = box.mx[2];
		}

		bool containsFloatBox(const FloatBox& outer, const FloatBox& inner)
		{
			for (int a = 0; a < 3; ++a)
			{
				if (!(outer.mn[a] <= inner.mn[a]) || !(outer.mx[a] >= inner.mx[a]))
				{
					return false;
				}
			}
			return true;
		}

		struct InstRec
		{
			uint64_t key = 0;
			IAabb box{};
			uint32_t e = 0;
			uint32_t level = 0;
			uint32_t cullFlags = 0;
			double srcMin[3] = {};
			double srcMax[3] = {};
		};

		FloatBox sourceFloatBox(const InstRec& rec)
		{
			FloatBox box;
			for (int a = 0; a < 3; ++a)
			{
				box.mn[a] = roundDown(rec.srcMin[a]);
				box.mx[a] = roundUp(rec.srcMax[a]);
			}
			return box;
		}

		bool containsSource(const FloatBox& outer, const InstRec& rec)
		{
			for (int a = 0; a < 3; ++a)
			{
				if (!(static_cast<double>(outer.mn[a]) <= rec.srcMin[a]) || !(static_cast<double>(outer.mx[a]) >= rec.srcMax[a]))
				{
					return false;
				}
			}
			return true;
		}

#if ENGINE_VALIDATOR_ON
		double floatBoxArea(const FloatBox& box)
		{
			const double dx = static_cast<double>(box.mx[0]) - static_cast<double>(box.mn[0]);
			const double dy = static_cast<double>(box.mx[1]) - static_cast<double>(box.mn[1]);
			const double dz = static_cast<double>(box.mx[2]) - static_cast<double>(box.mn[2]);
			return dx * dy + dy * dz + dz * dx;
		}

#endif // ENGINE_VALIDATOR_ON
		struct FinalGroup
		{
			uint32_t level = 0;
			IAabb box{};
			std::vector<uint32_t> members;
		};

		struct BvhNode
		{
			IAabb box{};
			uint32_t firstChild = 0;
			uint8_t childCount = 0;
		};

		struct ClosedLeaf
		{
			uint32_t inst = 0;
			uint32_t level = 0;
		};

		struct BuildCtx
		{
			BuildParams params;
			uint32_t levelId = 0;
			std::vector<InstRec> inst;
			uint32_t levelExpMin = 0;
			uint32_t levelCount = 0;
#if ENGINE_VALIDATOR_ON
			std::vector<LevelStats> levelStats;
#endif // ENGINE_VALIDATOR_ON
			int64_t worldMin[3] = {};
			int64_t worldMax[3] = {};
			int64_t origin[3] = {};
			std::vector<FinalGroup> groups;
			std::vector<ClosedLeaf> leaves;
			uint32_t chunkSlotCount = 0;
			std::vector<BvhNode> nodes;
			std::vector<uint32_t> childRefs;
			uint32_t rootRef = 0;
			std::vector<uint32_t> slotOf;
			std::vector<uint32_t> slotInst;
			std::vector<uint32_t> groupInstBegin;
			std::vector<Node> finalNodes;
			std::vector<FloatBox> instFloat;
			std::vector<FloatBox> groupFloat;
			std::vector<FloatBox> nodeFloat;
			uint32_t maxDepth = 0;
#if ENGINE_VALIDATOR_ON
			BuildStats stats;
#endif // ENGINE_VALIDATOR_ON
			std::string error;
		};

		uint32_t keyShiftFor(uint32_t expL)
		{
			return expL >= 2 ? expL - 2 : 0u;
		}

		MortonKey centerKey(const BuildCtx& ctx, uint32_t shift, const IAabb& b)
		{
			uint64_t q[3] = {};
			for (int a = 0; a < 3; ++a)
			{
				const int64_t d = static_cast<int64_t>(b.mn[a]) + b.mx[a] - 2 * ctx.worldMin[a];
				SGH_VERIFY(d >= 0);
				q[a] = static_cast<uint64_t>(d < 0 ? 0 : d) >> shift;
				SGH_VERIFY(q[a] < (1ull << 32));
			}
			const uint32_t qx = static_cast<uint32_t>(q[0]);
			const uint32_t qy = static_cast<uint32_t>(q[1]);
			const uint32_t qz = static_cast<uint32_t>(q[2]);
			return interleave96(qx, qy, qz);
		}

		uint32_t levelExpOf(const BuildCtx& ctx, uint32_t L)
		{
			SGH_VERIFY(L < ctx.levelCount);
			return ctx.levelExpMin + (L < ctx.levelCount ? L : 0u);
		}

		MortonKey mortonKey(const BuildCtx& ctx, uint32_t level, const IAabb& b)
		{
			return centerKey(ctx, keyShiftFor(levelExpOf(ctx, level)), b);
		}

		bool quantizeInstance(const InstanceIn& in, InstRec& rec)
		{
			const double lowBound = static_cast<double>((std::numeric_limits<int32_t>::min)());
			const double highBound = static_cast<double>((std::numeric_limits<int32_t>::max)());
			const int shift = static_cast<int>(QUANT_SHIFT);

			for (int a = 0; a < 3; ++a)
			{
				const double qmn = std::floor(std::ldexp(in.worldMin[a], shift));
				const double qmx = std::ceil(std::ldexp(in.worldMax[a], shift));
				if (qmn < lowBound || qmn > highBound || qmx < lowBound || qmx > highBound)
				{
					return false;
				}
				rec.box.mn[a] = static_cast<int32_t>(qmn);
				rec.box.mx[a] = static_cast<int32_t>(qmx);
			}

			rec.e = ceilLog2(longestAxis(rec.box));
			return true;
		}

		bool prepare(BuildCtx& ctx, const std::vector<InstanceIn>& instances)
		{
			const uint32_t N = static_cast<uint32_t>(instances.size());
			if (N == 0)
			{
				ctx.inst.clear();
				return true;
			}

			std::vector<uint32_t> order(N);
			std::iota(order.begin(), order.end(), 0u);
			std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b)
			{
				return instances[a].key < instances[b].key;
			});

			for (uint32_t k = 1; k < N; ++k)
			{
				if (instances[order[k - 1]].key == instances[order[k]].key)
				{
					ctx.error = std::format("duplicate instance key {}", instances[order[k]].key);
					return false;
				}
			}

			for (uint32_t k = 0; k < N; ++k)
			{
				const InstanceIn& in = instances[order[k]];
				for (int a = 0; a < 3; ++a)
				{
					if (!std::isfinite(in.worldMin[a]) || !std::isfinite(in.worldMax[a]))
					{
						ctx.error = std::format("instance key {} has non-finite bounds", in.key);
						return false;
					}
					if (in.worldMin[a] > in.worldMax[a])
					{
						ctx.error = std::format("instance key {} has min > max", in.key);
						return false;
					}
				}
			}

			ctx.inst.clear();
			ctx.inst.resize(N);
			std::vector<uint8_t> failed(N, 0);

			runParallelJob(N, ctx.params.threadCount, [&](uint32_t begin, uint32_t end)
			{
				for (uint32_t k = begin; k < end; ++k)
				{
					const InstanceIn& in = instances[order[k]];
					InstRec& rec = ctx.inst[k];
					rec.key = in.key;
					rec.cullFlags = in.cullFlags;
					for (int a = 0; a < 3; ++a)
					{
						rec.srcMin[a] = in.worldMin[a];
						rec.srcMax[a] = in.worldMax[a];
					}
					failed[k] = quantizeInstance(in, rec) ? 0 : 1;
				}
			});

			for (uint32_t k = 0; k < N; ++k)
			{
				if (failed[k] != 0)
				{
					ctx.error = std::format("instance key {} out of int32 range", instances[order[k]].key);
					return false;
				}
			}

			for (int a = 0; a < 3; ++a)
			{
				ctx.worldMin[a] = ctx.inst[0].box.mn[a];
				ctx.worldMax[a] = ctx.inst[0].box.mx[a];
			}
			for (uint32_t k = 1; k < N; ++k)
			{
				for (int a = 0; a < 3; ++a)
				{
					ctx.worldMin[a] = (std::min)(ctx.worldMin[a], static_cast<int64_t>(ctx.inst[k].box.mn[a]));
					ctx.worldMax[a] = (std::max)(ctx.worldMax[a], static_cast<int64_t>(ctx.inst[k].box.mx[a]));
				}
			}

			int64_t extent = 0;
			for (int a = 0; a < 3; ++a)
			{
				extent = (std::max)(extent, ctx.worldMax[a] - ctx.worldMin[a]);
			}
			if (extent > (static_cast<int64_t>(1) << WORLD_EXTENT_LOG2))
			{
				ctx.error = "world extent exceeds 2^30 quanta";
				return false;
			}

			return true;
		}

		void deriveLevels(BuildCtx& ctx)
		{
			const uint32_t N = static_cast<uint32_t>(ctx.inst.size());

			uint32_t eMin = ctx.inst[0].e;
			uint32_t eMax = ctx.inst[0].e;
			for (uint32_t k = 1; k < N; ++k)
			{
				eMin = (std::min)(eMin, ctx.inst[k].e);
				eMax = (std::max)(eMax, ctx.inst[k].e);
			}

			ctx.levelExpMin = eMin;
			ctx.levelCount = eMax - eMin + 1 + PROMOTE_LEVELS;
#if ENGINE_VALIDATOR_ON
			ctx.levelStats.assign(ctx.levelCount, LevelStats{});
			for (uint32_t L = 0; L < ctx.levelCount; ++L)
			{
				ctx.levelStats[L].exp = levelExpOf(ctx, L);
			}
#endif // ENGINE_VALIDATOR_ON

			const uint32_t eTop = ctx.levelExpMin + ctx.levelCount;
			for (int a = 0; a < 3; ++a)
			{
				ctx.origin[a] = floorToPow2Multiple(ctx.worldMin[a], eTop);
			}

			for (uint32_t k = 0; k < N; ++k)
			{
				InstRec& r = ctx.inst[k];
				r.level = r.e - eMin;
			}
		}

		void finalizeGroup(BuildCtx& ctx, uint32_t level, const IAabb& box, const std::vector<uint32_t>& mem)
		{
			FinalGroup fg;
			fg.level = level;
			fg.box = box;
			fg.members = mem;
			ctx.groups.push_back(std::move(fg));
		}

		struct MergeItem
		{
			IAabb box{};
			uint32_t count = 0;
			uint32_t ref = 0;
			uint32_t id = 0;
			MortonKey key;
			uint32_t minAxis = 0;
			uint32_t maxAxis = 0;
			uint32_t risen = 0;
			bool mergedHere = false;
		};

		struct BestCand
		{
			bool valid = false;
			uint64_t cost = 0;
			uint8_t notPartner = 0;
			MortonKey keyDist;
			uint32_t dist = 0;
			uint32_t idLo = 0;
			uint32_t idHi = 0;
			uint32_t pos = 0;
		};

		struct GroupTable
		{
			std::vector<uint32_t> slots;
			std::vector<uint32_t> freeBlocks;

			uint32_t alloc()
			{
				if (!freeBlocks.empty())
				{
					const uint32_t b = freeBlocks.back();
					freeBlocks.pop_back();
					return b;
				}
				const uint32_t b = static_cast<uint32_t>(slots.size() / GROUP_MAX);
				slots.resize(slots.size() + GROUP_MAX, 0);
				return b;
			}

			void release(uint32_t b)
			{
				freeBlocks.push_back(b);
			}
		};

		std::vector<uint32_t> membersOf(const MergeItem& it, const GroupTable& gt)
		{
			SGH_VERIFY(it.count >= 1 && it.count <= GROUP_MAX);
			if (it.count < 1 || it.count > GROUP_MAX)
			{
				return {};
			}
			if (it.count == 1)
			{
				return std::vector<uint32_t>{ it.ref };
			}
			const uint32_t* base = gt.slots.data() + static_cast<size_t>(it.ref) * GROUP_MAX;
			return std::vector<uint32_t>(base, base + it.count);
		}

		uint32_t writeBlock(GroupTable& gt, const std::vector<uint32_t>& sorted)
		{
			SGH_VERIFY(sorted.size() >= 1 && sorted.size() <= GROUP_MAX);
			const uint32_t b = gt.alloc();
			for (size_t i = 0; i < sorted.size(); ++i)
			{
				gt.slots[static_cast<size_t>(b) * GROUP_MAX + i] = sorted[i];
			}
			return b;
		}

		struct MergeLimits { int64_t sL = 0; uint32_t kNum = 0; uint32_t kDen = 0; };

		enum class PairVerdict : uint8_t
		{
			Allowed,
			CountCap,
			Extent,
			SizeRatio,
			Growth
		};

		struct DefaultMergePolicy
		{
			static PairVerdict verdict(const MergeItem& a, const MergeItem& b, const IAabb& u, const MergeLimits& lim)
			{
				if (a.count + b.count > GROUP_MAX)
				{
					return PairVerdict::CountCap;
				}
				for (int i = 0; i < 3; ++i)
				{
					if (static_cast<int64_t>(u.mx[i]) - u.mn[i] > lim.sL)
					{
						return PairVerdict::Extent;
					}
				}
				if (static_cast<uint64_t>((std::max)(a.maxAxis, b.maxAxis)) > static_cast<uint64_t>(MERGE_SIZE_RATIO) * (std::min)(a.minAxis, b.minAxis))
				{
					return PairVerdict::SizeRatio;
				}
				const uint64_t scaledUnionArea = surfaceArea(u) * lim.kDen;
				if (scaledUnionArea >= static_cast<uint64_t>(lim.kNum) * surfaceArea(a.box)
					|| scaledUnionArea >= static_cast<uint64_t>(lim.kNum) * surfaceArea(b.box))
				{
					return PairVerdict::Growth;
				}
				return PairVerdict::Allowed;
			}

			static uint64_t cost(const MergeItem&, const MergeItem&, const IAabb& u)
			{
				return surfaceArea(u);
			}

			static bool better(const BestCand& a, const BestCand& b)
			{
				if (a.cost != b.cost)
				{
					return a.cost < b.cost;
				}
				if (a.notPartner != b.notPartner)
				{
					return a.notPartner < b.notPartner;
				}
				if (a.keyDist != b.keyDist)
				{
					return a.keyDist < b.keyDist;
				}
				if (a.dist != b.dist)
				{
					return a.dist < b.dist;
				}
				if (a.idLo != b.idLo)
				{
					return a.idLo < b.idLo;
				}
				return a.idHi < b.idHi;
			}
		};

		constexpr uint32_t NO_BLOCK = (std::numeric_limits<uint32_t>::max)();

		constexpr uint32_t BLOCK_EDGE_SHIFT = 1;

		uint32_t blockBitsFor(uint32_t expL)
		{
			const uint32_t result = expL + 1 + BLOCK_EDGE_SHIFT - keyShiftFor(expL);
			SGH_VERIFY(result >= 1 && result <= 4);
			return result;
		}

		struct BlockRange
		{
			MortonKey prefix;
			uint32_t begin = 0;
			uint32_t end = 0;
			uint32_t coord[3] = {};
		};

		struct BlockTable
		{
			uint32_t bits = 0;
			uint32_t shift = 0;
			std::vector<BlockRange> blocks;
			std::vector<uint32_t> blockOf;
			std::vector<uint32_t> neighbors;
		};

		void buildBlockTable(const BuildCtx& ctx, uint32_t expL, const std::vector<MergeItem>& pool, BlockTable& out)
		{
			const uint32_t n = static_cast<uint32_t>(pool.size());
			const uint32_t bits = blockBitsFor(expL);
			const uint32_t shift = keyShiftFor(expL);
			out.bits = bits;
			out.shift = shift;
			out.blocks.clear();
			out.blockOf.assign(n, 0);

			for (uint32_t p = 0; p < n; ++p)
			{
				const MergeItem& item = pool[p];
				if (p > 0)
				{
					SGH_VERIFY(pool[p - 1].key < item.key || (pool[p - 1].key == item.key && pool[p - 1].id < item.id));
				}

				uint32_t q[3] = {};
				deinterleave96(item.key, q);
				for (int a = 0; a < 3; ++a)
				{
					const int64_t cellLo = static_cast<int64_t>(q[a]) << shift;
					const int64_t cellHi = (static_cast<int64_t>(q[a]) + 1) << shift;
					const int64_t boxLo = 2 * static_cast<int64_t>(item.box.mn[a]) - 2 * ctx.worldMin[a];
					const int64_t boxHi = 2 * static_cast<int64_t>(item.box.mx[a]) - 2 * ctx.worldMin[a];
					SGH_VERIFY(cellLo <= boxHi && cellHi > boxLo);
				}

				const MortonKey prefix = shr128(item.key, 3 * bits);
				if (out.blocks.empty() || out.blocks.back().prefix != prefix)
				{
					SGH_VERIFY(out.blocks.empty() || out.blocks.back().prefix < prefix);
					SGH_VERIFY(interleave96(q[0], q[1], q[2]) == item.key);
					BlockRange block;
					block.prefix = prefix;
					block.begin = p;
					block.end = p + 1;
					for (int a = 0; a < 3; ++a)
					{
						block.coord[a] = q[a] >> bits;
					}
					out.blocks.push_back(block);
				}
				else
				{
					out.blocks.back().end = p + 1;
				}
				out.blockOf[p] = static_cast<uint32_t>(out.blocks.size() - 1);
			}

			if (n > 0)
			{
				SGH_VERIFY(out.blocks.front().begin == 0);
				SGH_VERIFY(out.blocks.back().end == n);
			}
			for (size_t b = 0; b < out.blocks.size(); ++b)
			{
				SGH_VERIFY(out.blocks[b].begin < out.blocks[b].end);
				if (b > 0)
				{
					SGH_VERIFY(out.blocks[b - 1].end == out.blocks[b].begin);
				}
			}
		}

		uint32_t findBlockIndex(const std::vector<BlockRange>& blocks, uint32_t from, const MortonKey& target)
		{
			const uint64_t count = blocks.size();
			SGH_VERIFY(from < count);
			if (blocks[from].prefix == target)
			{
				return from;
			}

			uint64_t lo = 0;
			uint64_t hi = from;
			uint64_t step = 1;
			if (blocks[from].prefix < target)
			{
				lo = static_cast<uint64_t>(from) + 1;
				while (from + step < count && blocks[from + step].prefix < target)
				{
					lo = from + step + 1;
					step *= 2;
				}
				hi = (std::min)(count, static_cast<uint64_t>(from) + step + 1);
			}
			else
			{
				while (step <= from && !(blocks[from - step].prefix < target))
				{
					hi = from - step + 1;
					step *= 2;
				}
				lo = (step <= from) ? from - step + 1 : 0;
			}

			const auto first = blocks.begin() + static_cast<std::ptrdiff_t>(lo);
			const auto last = blocks.begin() + static_cast<std::ptrdiff_t>(hi);
			const auto it = std::lower_bound(first, last, target, [](const BlockRange& b, const MortonKey& k)
			{
				return b.prefix < k;
			});
			if (it != blocks.end() && it->prefix == target)
			{
				return static_cast<uint32_t>(it - blocks.begin());
			}
			return NO_BLOCK;
		}

		void resolveNeighbors(const BuildCtx& ctx, BlockTable& t)
		{
			const uint32_t blockCount = static_cast<uint32_t>(t.blocks.size());
			t.neighbors.assign(static_cast<size_t>(27) * blockCount, NO_BLOCK);
			const int64_t coordLimit = static_cast<int64_t>(1) << 32;

			runParallelJob(blockCount, ctx.params.threadCount, [&](uint32_t begin, uint32_t end)
			{
				for (uint32_t b = begin; b < end; ++b)
				{
					const BlockRange& block = t.blocks[b];
					for (int o = 0; o < 27; ++o)
					{
						const int64_t cx = static_cast<int64_t>(block.coord[0]) + (o % 3) - 1;
						const int64_t cy = static_cast<int64_t>(block.coord[1]) + ((o / 3) % 3) - 1;
						const int64_t cz = static_cast<int64_t>(block.coord[2]) + (o / 9) - 1;
						if (cx < 0 || cy < 0 || cz < 0)
						{
							continue;
						}
						if ((cx << t.bits) >= coordLimit || (cy << t.bits) >= coordLimit || (cz << t.bits) >= coordLimit)
						{
							continue;
						}
						const MortonKey target = interleave96(static_cast<uint32_t>(cx), static_cast<uint32_t>(cy), static_cast<uint32_t>(cz));
						t.neighbors[static_cast<size_t>(27) * b + static_cast<size_t>(o)] = findBlockIndex(t.blocks, b, target);
					}
				}
			});
		}

		void remapNeighbors(const BlockTable& prev, BlockTable& next)
		{
			const size_t prevCount = prev.blocks.size();
			const size_t nextCount = next.blocks.size();
			SGH_VERIFY(prev.neighbors.size() == static_cast<size_t>(27) * prevCount);
			std::vector<uint32_t> newOf(prevCount, NO_BLOCK);
			std::vector<uint32_t> oldOf(nextCount, NO_BLOCK);
			size_t nb = 0;
			for (size_t ob = 0; ob < prevCount && nb < nextCount; ++ob)
			{
				if (prev.blocks[ob].prefix == next.blocks[nb].prefix)
				{
					newOf[ob] = static_cast<uint32_t>(nb);
					oldOf[nb] = static_cast<uint32_t>(ob);
					nb += 1;
				}
			}
			SGH_VERIFY(nb == nextCount);

			next.neighbors.assign(static_cast<size_t>(27) * nextCount, NO_BLOCK);
			for (size_t b = 0; b < nextCount; ++b)
			{
				if (oldOf[b] == NO_BLOCK)
				{
					continue;
				}
				for (size_t o = 0; o < 27; ++o)
				{
					const uint32_t oldTarget = prev.neighbors[static_cast<size_t>(27) * oldOf[b] + o];
					const uint32_t mapped = (oldTarget == NO_BLOCK) ? NO_BLOCK : newOf[oldTarget];
					SGH_VERIFY(mapped == NO_BLOCK || mapped < nextCount);
					next.neighbors[27 * b + o] = mapped;
				}
			}
		}

		bool insideSearchBox(const IAabb& cand, const IAabb& self, int64_t sL)
		{
			for (int a = 0; a < 3; ++a)
			{
				if (static_cast<int64_t>(cand.mn[a]) < static_cast<int64_t>(self.mx[a]) - sL
					|| static_cast<int64_t>(cand.mx[a]) > static_cast<int64_t>(self.mn[a]) + sL)
				{
					return false;
				}
			}
			return true;
		}

		template <typename Item>
		BestCand makeCandidate(const std::vector<Item>& pool, uint32_t p, uint32_t j, uint64_t cost)
		{
			BestCand c;
			c.valid = true;
			c.cost = cost;
			c.notPartner = (j == (p ^ 1u)) ? 0 : 1;
			c.keyDist = absDiff128(pool[p].key, pool[j].key);
			c.dist = j > p ? j - p : p - j;
			c.idLo = (std::min)(pool[p].id, pool[j].id);
			c.idHi = (std::max)(pool[p].id, pool[j].id);
			c.pos = j;
			return c;
		}

#if ENGINE_VALIDATOR_ON
		uint32_t growthBucket(uint64_t saUnion, uint64_t saMin)
		{
			static_assert(GROWTH_BUCKETS == 6);
			SGH_VERIFY(saMin >= 1 && saUnion >= saMin);
			if (saMin < 1 || saUnion < saMin)
			{
				return 0;
			}
			if (2 * saUnion < 3 * saMin)
			{
				return 0;
			}
			if (saUnion < 2 * saMin)
			{
				return 1;
			}
			if (2 * saUnion < 5 * saMin)
			{
				return 2;
			}
			if (saUnion < 3 * saMin)
			{
				return 3;
			}
			if (saUnion < 4 * saMin)
			{
				return 4;
			}
			return 5;
		}

#endif // ENGINE_VALIDATOR_ON
		template <typename Policy>
		PairVerdict evalCandidate(const std::vector<MergeItem>& pool, uint32_t p, uint32_t j, const MergeLimits& lim, BestCand& out)
		{
			const MergeItem& a = pool[p];
			const MergeItem& b = pool[j];
			const IAabb u = unionBox(a.box, b.box);
			const PairVerdict verdict = Policy::verdict(a, b, u, lim);
			if (verdict != PairVerdict::Allowed)
			{
				return verdict;
			}
			const BestCand cand = makeCandidate(pool, p, j, Policy::cost(a, b, u));
			if (!out.valid || Policy::better(cand, out))
			{
				out = cand;
			}
			return verdict;
		}

#if ENGINE_VALIDATOR_ON
		struct SearchCounters
		{
			uint64_t aabbTests = 0;
			uint64_t aabbPasses = 0;
			uint64_t pairEvals = 0;
			uint64_t rejectCount = 0;
			uint64_t rejectExtent = 0;
			uint64_t rejectRatio = 0;
			uint64_t rejectGrowth = 0;
			uint64_t growthHist[GROWTH_BUCKETS] = {};
			uint64_t growthHistKTested[GROWTH_BUCKETS] = {};
		};

		void recordPair(SearchCounters& cnt, uint32_t bucket, PairVerdict verdict)
		{
			cnt.growthHist[bucket] += 1;
			switch (verdict)
			{
			case PairVerdict::CountCap:
				cnt.rejectCount += 1;
				break;
			case PairVerdict::Extent:
				cnt.rejectExtent += 1;
				break;
			case PairVerdict::SizeRatio:
				cnt.rejectRatio += 1;
				break;
			case PairVerdict::Growth:
				cnt.rejectGrowth += 1;
				cnt.growthHistKTested[bucket] += 1;
				break;
			case PairVerdict::Allowed:
				cnt.growthHistKTested[bucket] += 1;
				cnt.pairEvals += 1;
				break;
			}
		}

		void foldCounters(const std::vector<SearchCounters>& counters, RoundStats& rs)
		{
			uint64_t rejectExtent = 0;
			for (const SearchCounters& cnt : counters)
			{
				rs.aabbTests += cnt.aabbTests;
				rs.aabbPasses += cnt.aabbPasses;
				rs.pairEvals += cnt.pairEvals;
				rs.rejectCount += cnt.rejectCount;
				rejectExtent += cnt.rejectExtent;
				rs.rejectRatio += cnt.rejectRatio;
				rs.rejectGrowth += cnt.rejectGrowth;
				for (uint32_t bucket = 0; bucket < GROWTH_BUCKETS; ++bucket)
				{
					rs.growthHist[bucket] += cnt.growthHist[bucket];
					rs.growthHistKTested[bucket] += cnt.growthHistKTested[bucket];
				}
			}

			SGH_VERIFY(rejectExtent == 0);
			SGH_VERIFY(rs.aabbPasses == rs.rejectCount + rs.rejectRatio + rs.rejectGrowth + rs.pairEvals);
			SGH_VERIFY(rs.aabbPasses % 2 == 0 && rs.pairEvals % 2 == 0);
			SGH_VERIFY(rs.rejectCount % 2 == 0 && rs.rejectRatio % 2 == 0 && rs.rejectGrowth % 2 == 0);
			uint64_t histTotal = 0;
			uint64_t kTestedTotal = 0;
			for (uint32_t bucket = 0; bucket < GROWTH_BUCKETS; ++bucket)
			{
				SGH_VERIFY(rs.growthHist[bucket] % 2 == 0 && rs.growthHistKTested[bucket] % 2 == 0);
				histTotal += rs.growthHist[bucket];
				kTestedTotal += rs.growthHistKTested[bucket];
			}
			SGH_VERIFY(histTotal == rs.aabbPasses);
			SGH_VERIFY(kTestedTotal == rs.rejectGrowth + rs.pairEvals);
		}

		struct CountingSearchProbe
		{
			std::vector<SearchCounters> counters;
			std::vector<uint32_t>* passCount = nullptr;

			void aabbTest(uint32_t chunk)
			{
				counters[chunk].aabbTests += 1;
			}

			void aabbPass(uint32_t chunk)
			{
				counters[chunk].aabbPasses += 1;
			}

			void pair(uint32_t chunk, const MergeItem& a, const MergeItem& b, PairVerdict verdict)
			{
				const uint32_t bucket = growthBucket(surfaceArea(unionBox(a.box, b.box)), (std::min)(surfaceArea(a.box), surfaceArea(b.box)));
				recordPair(counters[chunk], bucket, verdict);
			}

			void allowed(uint32_t p)
			{
				if (passCount != nullptr)
				{
					(*passCount)[p] += 1;
				}
			}
		};

#endif // ENGINE_VALIDATOR_ON
		struct NoSearchProbe
		{
			void aabbTest(uint32_t) {}
			void aabbPass(uint32_t) {}
			void pair(uint32_t, const MergeItem&, const MergeItem&, PairVerdict) {}
			void allowed(uint32_t) {}
		};

		template <typename Policy, typename Probe>
		void findBest(const BuildCtx& ctx, const std::vector<MergeItem>& pool, const BlockTable& t, const MergeLimits& lim,
			std::vector<BestCand>& best, Probe& probe)
		{
			const uint32_t n = static_cast<uint32_t>(pool.size());
			SGH_VERIFY(best.size() == n && t.blockOf.size() == n);

			runParallelJob(n, ctx.params.threadCount, [&](uint32_t begin, uint32_t end)
			{
				const uint32_t chunk = begin / PAR_CHUNK;
				for (uint32_t p = begin; p < end; ++p)
				{
					const MergeItem& self = pool[p];
					const uint32_t ownIdx = t.blockOf[p];
					const BlockRange& own = t.blocks[ownIdx];
					int32_t offset[3] = {};
					for (int a = 0; a < 3; ++a)
					{
						const int64_t loD = (std::max)(int64_t{ 0 }, 2 * (static_cast<int64_t>(self.box.mx[a]) - lim.sL) - 2 * ctx.worldMin[a]);
						const int64_t hiD = 2 * (static_cast<int64_t>(self.box.mn[a]) + lim.sL) - 2 * ctx.worldMin[a];
						const int64_t ownCoord = static_cast<int64_t>(own.coord[a]);
						SGH_VERIFY(loD >= 0 && hiD >= loD);
						const int64_t lo = static_cast<int64_t>((static_cast<uint64_t>(loD) >> t.shift) >> t.bits);
						const int64_t hi = static_cast<int64_t>((static_cast<uint64_t>(hiD) >> t.shift) >> t.bits);
						SGH_VERIFY(lo >= ownCoord - 1 && hi <= ownCoord + 1 && hi - lo <= 1 && lo <= ownCoord && ownCoord <= hi);
						offset[a] = (lo < ownCoord) ? -1 : ((hi > ownCoord) ? 1 : 0);
					}

					BestCand out;
					for (uint32_t mask = 0; mask < 8; ++mask)
					{
						int32_t step[3] = {};
						bool reachable = true;
						for (int a = 0; a < 3; ++a)
						{
							const bool takesStep = ((mask >> a) & 1u) != 0;
							if (takesStep && offset[a] == 0)
							{
								reachable = false;
							}
							step[a] = takesStep ? offset[a] : 0;
						}
						if (!reachable)
						{
							continue;
						}
						const int32_t neighborSlot = 13 + step[2] * 9 + step[1] * 3 + step[0];
						const uint32_t nb = t.neighbors[static_cast<size_t>(27) * ownIdx + static_cast<size_t>(neighborSlot)];
						if (nb == NO_BLOCK)
						{
							continue;
						}
						const BlockRange& block = t.blocks[nb];
						for (uint32_t j = block.begin; j < block.end; ++j)
						{
							if (j == p)
							{
								continue;
							}
							probe.aabbTest(chunk);
							if (!insideSearchBox(pool[j].box, self.box, lim.sL))
							{
								continue;
							}
							probe.aabbPass(chunk);
							const PairVerdict verdict = evalCandidate<Policy>(pool, p, j, lim, out);
							probe.pair(chunk, self, pool[j], verdict);
							if (verdict == PairVerdict::Allowed)
							{
								probe.allowed(p);
							}
						}
					}
					best[p] = out;
				}
			});
		}

#if ENGINE_VALIDATOR_ON
		template <typename Policy>
		void findBestBrute(const BuildCtx& ctx, const std::vector<MergeItem>& pool, const MergeLimits& lim,
			std::vector<BestCand>& best, std::vector<uint32_t>& passCount)
		{
			const uint32_t n = static_cast<uint32_t>(pool.size());
			SGH_VERIFY(best.size() == n && passCount.size() == n);

			runParallelJob(n, ctx.params.threadCount, [&](uint32_t begin, uint32_t end)
			{
				for (uint32_t p = begin; p < end; ++p)
				{
					BestCand out;
					for (uint32_t j = 0; j < n; ++j)
					{
						if (j == p)
						{
							continue;
						}
						if (evalCandidate<Policy>(pool, p, j, lim, out) == PairVerdict::Allowed)
						{
							passCount[p] += 1;
						}
					}
					best[p] = out;
				}
			});
		}

		template <typename Policy>
		void findBestChecked(const BuildCtx& ctx, const std::vector<MergeItem>& pool, const BlockTable& t, const MergeLimits& lim,
			std::vector<BestCand>& best, RoundStats* rs)
		{
			const bool verbose = ctx.params.verbose;
			const bool crossCheck = ctx.params.crossCheckBrute;
			if (!verbose && !crossCheck)
			{
				NoSearchProbe probe;
				findBest<Policy>(ctx, pool, t, lim, best, probe);
				return;
			}

			const uint32_t n = static_cast<uint32_t>(pool.size());
			std::vector<uint32_t> bestPass;
			if (crossCheck)
			{
				bestPass.assign(n, 0);
			}
			CountingSearchProbe probe{ std::vector<SearchCounters>((static_cast<size_t>(n) + PAR_CHUNK - 1) / PAR_CHUNK),
				crossCheck ? &bestPass : nullptr };
			SGH_VERIFY(probe.passCount == nullptr || probe.passCount->size() == n);
			findBest<Policy>(ctx, pool, t, lim, best, probe);

			if (verbose)
			{
				SGH_VERIFY(rs != nullptr);
				if (rs != nullptr)
				{
					foldCounters(probe.counters, *rs);
				}
			}

			if (crossCheck)
			{
				std::vector<BestCand> bruteBest(n);
				std::vector<uint32_t> brutePass(n, 0);
				findBestBrute<Policy>(ctx, pool, lim, bruteBest, brutePass);
				for (uint32_t p = 0; p < n; ++p)
				{
					SGH_VERIFY(bestPass[p] == brutePass[p]);
					SGH_VERIFY(best[p].valid == bruteBest[p].valid);
					SGH_VERIFY(!best[p].valid || best[p].pos == bruteBest[p].pos);
				}
			}
		}

#endif // ENGINE_VALIDATOR_ON
		bool canMerge(const std::vector<BestCand>& best, const std::vector<uint8_t>& dead, uint32_t i, uint32_t j)
		{
			if (i >= j || j >= best.size() || !best[i].valid || !best[j].valid || best[j].pos != i)
			{
				return false;
			}
			SGH_VERIFY(dead[i] == 0 && dead[j] == 0);
			return true;
		}

		struct MergeCounts
		{
			uint32_t merges = 0;
			uint32_t finalized = 0;
		};

		MergeCounts applyMerges(BuildCtx& ctx, uint32_t L, std::vector<MergeItem>& pool, GroupTable& gt,
			const std::vector<BestCand>& best, std::vector<uint8_t>& dead, uint32_t& mergedLive, uint32_t& unmergedLive)
		{
			const uint32_t n = static_cast<uint32_t>(pool.size());
			SGH_VERIFY(best.size() == n && dead.size() == n);
			MergeCounts counts;

			for (uint32_t i = 0; i < n; ++i)
			{
				const uint32_t j = best[i].pos;
				if (!canMerge(best, dead, i, j))
				{
					continue;
				}

				const std::vector<uint32_t> ma = membersOf(pool[i], gt);
				const std::vector<uint32_t> mb = membersOf(pool[j], gt);
				std::vector<uint32_t> merged(ma.size() + mb.size());
				std::merge(ma.begin(), ma.end(), mb.begin(), mb.end(), merged.begin());
				const IAabb u = unionBox(pool[i].box, pool[j].box);
				const uint32_t count = pool[i].count + pool[j].count;
				const uint32_t minAxis = (std::min)(pool[i].minAxis, pool[j].minAxis);
				const uint32_t maxAxis = (std::max)(pool[i].maxAxis, pool[j].maxAxis);
				const uint32_t id = pool[i].id;
				const MortonKey key = pool[i].key;

				for (const uint32_t side : { i, j })
				{
					if (pool[side].count >= 2)
					{
						gt.release(pool[side].ref);
						SGH_VERIFY(mergedLive >= 1);
						mergedLive -= 1;
					}
					else
					{
						SGH_VERIFY(unmergedLive >= 1);
						unmergedLive -= 1;
					}
				}

				if (merged.size() == GROUP_MAX)
				{
					finalizeGroup(ctx, L, u, merged);
					dead[i] = 1;
					counts.finalized += 1;
				}
				else
				{
					MergeItem g;
					g.box = u;
					g.count = count;
					g.ref = writeBlock(gt, merged);
					g.id = id;
					g.key = key;
					g.minAxis = minAxis;
					g.maxAxis = maxAxis;
					g.mergedHere = true;
					pool[i] = g;
					mergedLive += 1;
				}
				dead[j] = 1;
				counts.merges += 1;
			}

			return counts;
		}

		template <typename Policy>
		void runRounds(BuildCtx& ctx, uint32_t L, std::vector<MergeItem>& pool, GroupTable& gt)
		{
			const uint32_t expL = levelExpOf(ctx, L);
			const MergeLimits lim{ static_cast<int64_t>(1) << expL, ctx.params.mergeKNum, ctx.params.mergeKDen };
			BlockTable table;
			BlockTable previous;
			uint32_t mergedLive = 0;
			uint32_t unmergedLive = 0;
			for (const MergeItem& poolItem : pool)
			{
				if (poolItem.count >= 2)
				{
					mergedLive += 1;
				}
				else
				{
					unmergedLive += 1;
				}
			}
			SGH_VERIFY(mergedLive + unmergedLive == pool.size());

			const uint32_t initialSize = static_cast<uint32_t>(pool.size());
			for (uint32_t round = 0; round < initialSize && pool.size() >= 2; ++round)
			{
				const uint32_t n = static_cast<uint32_t>(pool.size());

#if ENGINE_VALIDATOR_ON
				RoundStats* rs = nullptr;
				if (ctx.params.verbose)
				{
					std::vector<RoundStats>& roundStats = ctx.levelStats[L].roundStats;
					roundStats.emplace_back();
					rs = &roundStats.back();
					rs->mergedPool = mergedLive;
					rs->unmergedPool = unmergedLive;
				}
#endif // ENGINE_VALIDATOR_ON

				std::swap(previous, table);
				buildBlockTable(ctx, expL, pool, table);
				if (round == 0)
				{
					resolveNeighbors(ctx, table);
				}
				else
				{
					remapNeighbors(previous, table);
				}
				previous = BlockTable{};
#if ENGINE_VALIDATOR_ON
				if (rs != nullptr)
				{
					rs->blockCount = static_cast<uint32_t>(table.blocks.size());
					for (const BlockRange& block : table.blocks)
					{
						rs->maxBlockPop = (std::max)(rs->maxBlockPop, block.end - block.begin);
					}
				}
#endif // ENGINE_VALIDATOR_ON

				std::vector<BestCand> best(n);
#if ENGINE_VALIDATOR_ON
				findBestChecked<Policy>(ctx, pool, table, lim, best, rs);
#else
				NoSearchProbe probe;
				findBest<Policy>(ctx, pool, table, lim, best, probe);
#endif // ENGINE_VALIDATOR_ON

				const bool anyValid = std::any_of(best.begin(), best.end(), [](const BestCand& c)
				{
					return c.valid;
				});
				if (!anyValid)
				{
					break;
				}

				std::vector<uint8_t> dead(n, 0);
				const MergeCounts counts = applyMerges(ctx, L, pool, gt, best, dead, mergedLive, unmergedLive);
				SGH_VERIFY(counts.merges >= 1);
#if ENGINE_VALIDATOR_ON
				if (rs != nullptr)
				{
					rs->merges = counts.merges;
					rs->finalized = counts.finalized;
				}
#endif // ENGINE_VALIDATOR_ON

				uint32_t w = 0;
				for (uint32_t i = 0; i < n; ++i)
				{
					if (dead[i] != 0)
					{
						continue;
					}
					if (w != i)
					{
						pool[w] = pool[i];
					}
					w += 1;
				}
				pool.resize(w);
				SGH_VERIFY(mergedLive + unmergedLive == pool.size());
			}

#if ENGINE_VALIDATOR_ON
			if (ctx.params.crossCheckBrute && pool.size() >= 2)
			{
				const uint32_t n = static_cast<uint32_t>(pool.size());
				std::vector<BestCand> bruteBest(n);
				std::vector<uint32_t> brutePass(n, 0);
				findBestBrute<Policy>(ctx, pool, lim, bruteBest, brutePass);
				for (uint32_t p = 0; p < n; ++p)
				{
					SGH_VERIFY(!bruteBest[p].valid);
				}
			}
#endif // ENGINE_VALIDATOR_ON
		}

		template <typename Policy>
		void mergeLevel(BuildCtx& ctx, uint32_t L, std::vector<std::vector<MergeItem>>& pools, GroupTable& gt)
		{
			const int64_t sL = static_cast<int64_t>(1) << levelExpOf(ctx, L);
			const uint32_t topLevel = ctx.levelCount - 1;
			std::vector<MergeItem>& pool = pools[L];
#if ENGINE_VALIDATOR_ON
			LevelStats& stats = ctx.levelStats[L];
			const bool verbose = ctx.params.verbose;
			std::chrono::steady_clock::time_point mergeStart{};
			if (verbose)
			{
				mergeStart = std::chrono::steady_clock::now();
			}
#endif // ENGINE_VALIDATOR_ON

			std::sort(pool.begin(), pool.end(), [](const MergeItem& a, const MergeItem& b)
			{
				if (a.key != b.key)
				{
					return a.key < b.key;
				}
				return a.id < b.id;
			});

			const uint32_t instanceCount = static_cast<uint32_t>(ctx.inst.size());
			std::vector<uint8_t> seenId(instanceCount, 0);
			for (const MergeItem& it : pool)
			{
				SGH_VERIFY(it.id < instanceCount && seenId[it.id] == 0);
				if (it.id >= instanceCount)
				{
					continue;
				}
				seenId[it.id] = 1;
			}

#if ENGINE_VALIDATOR_ON
			if (verbose)
			{
				for (const MergeItem& it : pool)
				{
					if (it.count >= 2)
					{
						stats.poolGroups += 1;
					}
					else if (it.count == 1)
					{
						stats.poolSingles += 1;
					}
				}
				SGH_VERIFY(stats.poolGroups + stats.poolSingles == pool.size());
			}
#endif // ENGINE_VALIDATOR_ON

			runRounds<Policy>(ctx, L, pool, gt);

#if ENGINE_VALIDATOR_ON
			if (verbose && !stats.roundStats.empty())
			{
				SGH_VERIFY(stats.roundStats.front().mergedPool == stats.poolGroups
					&& stats.roundStats.front().unmergedPool == stats.poolSingles);
			}
#endif // ENGINE_VALIDATOR_ON

			for (MergeItem& it : pool)
			{
				SGH_VERIFY(it.count >= 2 || !it.mergedHere);
				SGH_VERIFY(it.count >= 2 || it.risen <= PROMOTE_LEVELS);
				if (it.count == 1)
				{
					SGH_VERIFY(it.ref < ctx.inst.size());
					if (it.ref >= ctx.inst.size())
					{
						continue;
					}
					SGH_VERIFY(L == ctx.inst[it.ref].level + it.risen);
				}
				const int64_t longestLength = longestAxis(it.box);
				SGH_VERIFY(longestLength <= sL);

				const bool moveUp = L < topLevel && (it.count >= 2 ? it.mergedHere : it.risen < PROMOTE_LEVELS);
				if (moveUp)
				{
					it.mergedHere = false;
					if (it.count == 1)
					{
						it.risen += 1;
					}
					it.key = mortonKey(ctx, L + 1, it.box);
					pools[L + 1].push_back(it);
					continue;
				}

				const std::vector<uint32_t> mem = membersOf(it, gt);
				if (it.count >= 2)
				{
					gt.release(it.ref);
					finalizeGroup(ctx, L, it.box, mem);
				}
				else
				{
					ClosedLeaf leaf;
					leaf.inst = mem[0];
					leaf.level = L;
					ctx.leaves.push_back(leaf);
				}
			}

#if ENGINE_VALIDATOR_ON
			if (verbose)
			{
				stats.mergeMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - mergeStart).count();
			}
#endif // ENGINE_VALIDATOR_ON
			pool.clear();
			pool.shrink_to_fit();
		}

		void sweepLevels(BuildCtx& ctx)
		{
			const uint32_t N = static_cast<uint32_t>(ctx.inst.size());
			const uint32_t levelCount = ctx.levelCount;

			std::vector<std::vector<MergeItem>> pools(levelCount);
			for (uint32_t k = 0; k < N; ++k)
			{
				const InstRec& r = ctx.inst[k];
				MergeItem it;
				it.box = r.box;
				it.count = 1;
				it.ref = k;
				it.id = k;
				it.key = mortonKey(ctx, r.level, r.box);
				it.minAxis = static_cast<uint32_t>(longestAxis(r.box));
				it.maxAxis = it.minAxis;
				pools[r.level].push_back(it);
			}

			GroupTable gt;
			for (uint32_t L = 0; L < levelCount; ++L)
			{
				if (pools[L].empty())
				{
					continue;
				}
				mergeLevel<DefaultMergePolicy>(ctx, L, pools, gt);
			}

			std::vector<uint8_t> seen(N, 0);
			uint32_t total = 0;
			for (const FinalGroup& fg : ctx.groups)
			{
				for (const uint32_t k : fg.members)
				{
					SGH_VERIFY(seen[k] == 0);
					seen[k] = 1;
					total += 1;
				}
			}
			for (const ClosedLeaf& leaf : ctx.leaves)
			{
				SGH_VERIFY(seen[leaf.inst] == 0);
				seen[leaf.inst] = 1;
				total += 1;
			}
			SGH_VERIFY(total == N);

			for (const ClosedLeaf& leaf : ctx.leaves)
			{
				SGH_VERIFY(leaf.inst < N);
				if (leaf.inst >= N)
				{
					continue;
				}
				SGH_VERIFY(leaf.level == ctx.inst[leaf.inst].level + PROMOTE_LEVELS);
			}

#if ENGINE_VALIDATOR_ON
			if (ctx.params.verbose)
			{
				for (const FinalGroup& fg : ctx.groups)
				{
					SGH_VERIFY(fg.level < ctx.levelStats.size());
					SGH_VERIFY(fg.members.size() <= GROUP_MAX);
					if (fg.level >= ctx.levelStats.size() || fg.members.size() > GROUP_MAX)
					{
						continue;
					}
					LevelStats& stats = ctx.levelStats[fg.level];
					stats.groupCount += 1;
					stats.fill[fg.members.size()] += 1;
					stats.areaSum += static_cast<double>(surfaceArea(fg.box));
					stats.groupAreaSum += static_cast<double>(surfaceArea(fg.box));
				}
				for (const ClosedLeaf& leaf : ctx.leaves)
				{
					SGH_VERIFY(leaf.level < ctx.levelStats.size());
					if (leaf.level >= ctx.levelStats.size())
					{
						continue;
					}
					LevelStats& stats = ctx.levelStats[leaf.level];
					stats.leafCount += 1;
					stats.areaSum += static_cast<double>(surfaceArea(ctx.inst[leaf.inst].box));
				}
				for (const LevelStats& ls : ctx.levelStats)
				{
					SGH_VERIFY(ls.groupAreaSum <= ls.areaSum);
					SGH_VERIFY((ls.groupCount == 0) == (ls.groupAreaSum == 0.0));
				}
			}
#endif // ENGINE_VALIDATOR_ON
		}

		struct NodeItem
		{
			IAabb box{};
			MortonKey key;
			uint32_t id = 0;
			uint32_t ref = 0;
		};

		struct BinNode
		{
			IAabb box{};
			uint32_t left = 0;
			uint32_t right = 0;
		};

		struct FoldEntry
		{
			uint32_t bin = 0;
			uint32_t patchIndex = 0;
			uint32_t depth = 0;
		};

		constexpr uint32_t NO_PATCH = (std::numeric_limits<uint32_t>::max)();

		struct FoldPlan
		{
			uint32_t width = 0;
			std::vector<double> cost;
			std::vector<uint8_t> rootCount;
			std::vector<uint8_t> split;
		};

		struct FoldCut
		{
			uint32_t ref = 0;
			uint32_t roots = 0;
		};

		std::vector<NodeItem> seedNodePool(const BuildCtx& ctx)
		{
			const uint32_t N = static_cast<uint32_t>(ctx.inst.size());
			std::vector<NodeItem> pool;
			pool.reserve(ctx.groups.size() + ctx.leaves.size());

			for (uint32_t g = 0; g < ctx.groups.size(); ++g)
			{
				const FinalGroup& fg = ctx.groups[g];
				SGH_VERIFY(!fg.members.empty());
				if (fg.members.empty())
				{
					continue;
				}
				const uint32_t id = *std::min_element(fg.members.begin(), fg.members.end());
				pool.push_back(NodeItem{ fg.box, centerKey(ctx, 0, fg.box), id, CHILD_LEAF_BIT | g });
			}

			for (const ClosedLeaf& leaf : ctx.leaves)
			{
				SGH_VERIFY(leaf.inst < N);
				if (leaf.inst >= N)
				{
					continue;
				}
				const IAabb& box = ctx.inst[leaf.inst].box;
				pool.push_back(NodeItem{ box, centerKey(ctx, 0, box), leaf.inst, CHILD_INST_BIT | leaf.inst });
			}

			std::vector<uint8_t> seenId(N, 0);
			for (const NodeItem& item : pool)
			{
				SGH_VERIFY(item.id < N && seenId[item.id] == 0);
				if (item.id >= N)
				{
					continue;
				}
				seenId[item.id] = 1;
			}

			std::sort(pool.begin(), pool.end(), [](const NodeItem& a, const NodeItem& b)
			{
				if (a.key != b.key)
				{
					return a.key < b.key;
				}
				return a.id < b.id;
			});
			return pool;
		}

		void findBestInWindow(const BuildCtx& ctx, const std::vector<NodeItem>& pool, std::vector<BestCand>& best)
		{
			const uint32_t n = static_cast<uint32_t>(pool.size());
			SGH_VERIFY(best.size() == n);
			if (best.size() != n)
			{
				return;
			}
			const uint32_t window = ctx.params.nodeWindow;

			runParallelJob(n, ctx.params.threadCount, [&](uint32_t begin, uint32_t end)
			{
				for (uint32_t p = begin; p < end; ++p)
				{
					const uint32_t first = p > window ? p - window : 0u;
					const uint32_t last = static_cast<uint32_t>((std::min)(static_cast<uint64_t>(p) + window + 1, static_cast<uint64_t>(n)));
					BestCand out;
					for (uint32_t j = first; j < last; ++j)
					{
						if (j == p)
						{
							continue;
						}
						const BestCand cand = makeCandidate(pool, p, j, surfaceArea(unionBox(pool[p].box, pool[j].box)));
						if (!out.valid || DefaultMergePolicy::better(cand, out))
						{
							out = cand;
						}
					}
					best[p] = out;
				}
			});

			for (const BestCand& candidate : best)
			{
				SGH_VERIFY(candidate.valid);
			}
		}

		uint32_t mergeMutualPairs(std::vector<NodeItem>& pool, const std::vector<BestCand>& best, std::vector<BinNode>& binNodes)
		{
			const uint32_t n = static_cast<uint32_t>(pool.size());
			SGH_VERIFY(best.size() == n);
			if (best.size() != n)
			{
				return 0;
			}
			std::vector<uint8_t> dead(n, 0);
			uint32_t merges = 0;

			for (uint32_t i = 0; i < n; ++i)
			{
				const uint32_t j = best[i].pos;
				if (!canMerge(best, dead, i, j))
				{
					continue;
				}

				const IAabb u = unionBox(pool[i].box, pool[j].box);
				const uint32_t binIndex = static_cast<uint32_t>(binNodes.size());
				binNodes.push_back(BinNode{ u, pool[i].ref, pool[j].ref });
				pool[i] = NodeItem{ u, pool[i].key, pool[i].id, binIndex };
				dead[j] = 1;
				merges += 1;
			}

			uint32_t w = 0;
			for (uint32_t i = 0; i < n; ++i)
			{
				if (dead[i] != 0)
				{
					continue;
				}
				if (w != i)
				{
					pool[w] = pool[i];
				}
				w += 1;
			}
			pool.resize(w);
			return merges;
		}

		void largestAreaChildren(const BuildCtx& ctx, const std::vector<BinNode>& binNodes, std::vector<uint32_t>& children)
		{
			while (children.size() < ctx.params.bvhWidth)
			{
				size_t openAt = children.size();
				uint64_t openArea = 0;
				for (size_t c = 0; c < children.size(); ++c)
				{
					if (!isNodeRef(children[c]))
					{
						continue;
					}
					SGH_VERIFY(children[c] < binNodes.size());
					if (children[c] >= binNodes.size())
					{
						continue;
					}
					const uint64_t area = surfaceArea(binNodes[children[c]].box);
					if (area > openArea)
					{
						openAt = c;
						openArea = area;
					}
				}
				if (openAt == children.size())
				{
					break;
				}
				const BinNode& opened = binNodes[children[openAt]];
				children[openAt] = opened.left;
				children.insert(children.begin() + static_cast<std::ptrdiff_t>(openAt) + 1, opened.right);
			}
		}

		bool planCostDpFold(const BuildCtx& ctx, const std::vector<BinNode>& binNodes, FoldPlan& plan)
		{
			const uint32_t width = ctx.params.bvhWidth;
			const bool plannable = width >= 2 && width <= NODE_WIDTH && !binNodes.empty();
			SGH_VERIFY(plannable);
			if (!plannable)
			{
				return false;
			}
			const uint32_t binCount = static_cast<uint32_t>(binNodes.size());
			const size_t entryCount = static_cast<size_t>(binCount) * width;
			plan.width = width;
			plan.cost.assign(entryCount, 0.0);
			plan.rootCount.assign(entryCount, 0);
			plan.split.assign(entryCount, 0);

			const auto childCost = [&plan, width](uint32_t ref, uint32_t roots)
			{
				return isNodeRef(ref) ? plan.cost[static_cast<size_t>(ref) * width + roots - 1] : 0.0;
			};

			for (uint32_t b = 0; b < binCount; ++b)
			{
				const BinNode& binary = binNodes[b];
				const bool childrenPrecede = (!isNodeRef(binary.left) || binary.left < b) && (!isNodeRef(binary.right) || binary.right < b);
				SGH_VERIFY(childrenPrecede);
				if (!childrenPrecede)
				{
					return false;
				}

				const size_t row = static_cast<size_t>(b) * width;
				double distributed[NODE_WIDTH + 1] = {};
				for (uint32_t i = 2; i <= width; ++i)
				{
					double bestCost = childCost(binary.left, 1) + childCost(binary.right, i - 1);
					uint32_t bestLeftShare = 1;
					for (uint32_t k = 2; k < i; ++k)
					{
						const double candidate = childCost(binary.left, k) + childCost(binary.right, i - k);
						if (candidate < bestCost)
						{
							bestCost = candidate;
							bestLeftShare = k;
						}
					}
					distributed[i] = bestCost;
					plan.split[row + i - 1] = static_cast<uint8_t>(bestLeftShare);
				}

				plan.cost[row] = static_cast<double>(surfaceArea(binary.box)) + distributed[width];
				plan.rootCount[row] = 1;
				for (uint32_t i = 2; i <= width; ++i)
				{
					const size_t at = row + i - 1;
					if (distributed[i] < plan.cost[at - 1])
					{
						plan.cost[at] = distributed[i];
						plan.rootCount[at] = static_cast<uint8_t>(i);
					}
					else
					{
						plan.cost[at] = plan.cost[at - 1];
						plan.rootCount[at] = plan.rootCount[at - 1];
					}
				}
			}
			return true;
		}

		void costDpChildren(const FoldPlan& plan, const std::vector<BinNode>& binNodes, uint32_t bin, std::vector<uint32_t>& children)
		{
			children.clear();
			const uint32_t width = plan.width;
			const size_t entryCount = binNodes.size() * width;
			const bool planCoversBin = width >= 2 && width <= NODE_WIDTH && bin < binNodes.size()
				&& plan.rootCount.size() == entryCount && plan.split.size() == entryCount;
			SGH_VERIFY(planCoversBin);
			if (!planCoversBin)
			{
				return;
			}
			const uint32_t rootLeftShare = plan.split[static_cast<size_t>(bin) * width + width - 1];
			const bool validRootShare = rootLeftShare >= 1 && rootLeftShare < width;
			SGH_VERIFY(validRootShare);
			if (!validRootShare)
			{
				return;
			}

			std::vector<FoldCut> work;
			work.push_back(FoldCut{ binNodes[bin].right, width - rootLeftShare });
			work.push_back(FoldCut{ binNodes[bin].left, rootLeftShare });
			while (!work.empty())
			{
				const FoldCut cut = work.back();
				work.pop_back();
				if (!isNodeRef(cut.ref))
				{
					children.push_back(cut.ref);
					continue;
				}
				const bool cutInPlan = cut.ref < binNodes.size() && cut.roots >= 1 && cut.roots <= width;
				SGH_VERIFY(cutInPlan);
				if (!cutInPlan)
				{
					children.clear();
					return;
				}
				const size_t row = static_cast<size_t>(cut.ref) * width;
				const uint32_t used = plan.rootCount[row + cut.roots - 1];
				const bool validUse = used >= 1 && used <= cut.roots;
				SGH_VERIFY(validUse);
				if (!validUse)
				{
					children.clear();
					return;
				}
				if (used == 1)
				{
					children.push_back(cut.ref);
					continue;
				}
				const uint32_t leftShare = plan.split[row + used - 1];
				const bool validShare = leftShare >= 1 && leftShare < used;
				SGH_VERIFY(validShare);
				if (!validShare)
				{
					children.clear();
					return;
				}
				work.push_back(FoldCut{ binNodes[cut.ref].right, used - leftShare });
				work.push_back(FoldCut{ binNodes[cut.ref].left, leftShare });
			}
		}

		uint64_t foldBinaryTree(BuildCtx& ctx, const std::vector<BinNode>& binNodes, uint32_t rootBin, const FoldPlan* plan)
		{
			uint64_t filledLanes = 0;
			std::vector<FoldEntry> stack;
			stack.push_back(FoldEntry{ rootBin, NO_PATCH, 1 });
			while (!stack.empty())
			{
				const FoldEntry entry = stack.back();
				stack.pop_back();
				SGH_VERIFY(entry.bin < binNodes.size());
				if (entry.bin >= binNodes.size())
				{
					continue;
				}

				const uint32_t wideIndex = static_cast<uint32_t>(ctx.nodes.size());
				if (entry.patchIndex != NO_PATCH)
				{
					SGH_VERIFY(entry.patchIndex < ctx.childRefs.size());
					if (entry.patchIndex >= ctx.childRefs.size())
					{
						continue;
					}
					ctx.childRefs[entry.patchIndex] = wideIndex;
				}

				const BinNode& binary = binNodes[entry.bin];
				std::vector<uint32_t> children{ binary.left, binary.right };
				if (plan == nullptr)
				{
					largestAreaChildren(ctx, binNodes, children);
				}
				else
				{
					costDpChildren(*plan, binNodes, entry.bin, children);
				}

				const bool validFanout = children.size() >= 2 && children.size() <= ctx.params.bvhWidth && children.size() <= NODE_WIDTH;
				SGH_VERIFY(validFanout);
				if (!validFanout)
				{
					continue;
				}

				BvhNode node;
				node.box = binary.box;
				node.firstChild = static_cast<uint32_t>(ctx.childRefs.size());
				node.childCount = static_cast<uint8_t>(children.size());
				ctx.nodes.push_back(node);
				ctx.childRefs.insert(ctx.childRefs.end(), children.begin(), children.end());
				filledLanes += children.size();
				ctx.maxDepth = (std::max)(ctx.maxDepth, entry.depth);
#if ENGINE_VALIDATOR_ON
				if (ctx.params.verbose)
				{
					ctx.stats.foldCost += static_cast<double>(surfaceArea(binary.box));
					ctx.stats.nodeFill[children.size()] += 1;
					ctx.stats.treeDepth = ctx.maxDepth;
				}
#endif // ENGINE_VALIDATOR_ON

				for (size_t c = children.size(); c > 0; --c)
				{
					const uint32_t child = children[c - 1];
					if (isNodeRef(child))
					{
						stack.push_back(FoldEntry{ child, node.firstChild + static_cast<uint32_t>(c - 1), entry.depth + 1 });
					}
				}
			}
			return filledLanes;
		}

		void buildNodePass(BuildCtx& ctx)
		{
			std::vector<NodeItem> pool = seedNodePool(ctx);
			SGH_VERIFY(!pool.empty());
			if (pool.empty())
			{
				return;
			}
			if (pool.size() == 1)
			{
				ctx.rootRef = pool.front().ref;
				return;
			}

#if ENGINE_VALIDATOR_ON
			const bool verbose = ctx.params.verbose;
			std::chrono::steady_clock::time_point passStart{};
			if (verbose)
			{
				passStart = std::chrono::steady_clock::now();
			}
#endif // ENGINE_VALIDATOR_ON
			const uint32_t initialSize = static_cast<uint32_t>(pool.size());
			std::vector<BinNode> binNodes;
			binNodes.reserve(initialSize - 1);
			for (uint32_t round = 0; round < initialSize && pool.size() >= 2; ++round)
			{
				std::vector<BestCand> best(pool.size());
				findBestInWindow(ctx, pool, best);
				const uint32_t merges = mergeMutualPairs(pool, best, binNodes);
				SGH_VERIFY(merges >= 1);
#if ENGINE_VALIDATOR_ON
				if (verbose)
				{
					ctx.stats.nodeRounds += 1;
				}
#endif // ENGINE_VALIDATOR_ON
			}

			const bool singleTree = pool.size() == 1 && binNodes.size() == static_cast<size_t>(initialSize) - 1;
			SGH_VERIFY(singleTree);
			if (!singleTree)
			{
				return;
			}

#if ENGINE_VALIDATOR_ON
			std::chrono::steady_clock::time_point foldStart{};
			if (verbose)
			{
				foldStart = std::chrono::steady_clock::now();
			}
#endif // ENGINE_VALIDATOR_ON
			const uint32_t rootBin = pool.front().ref;
			uint64_t filledLanes = 0;
			if (ctx.params.foldMethod == FoldMethod::CostDp)
			{
				FoldPlan plan;
				const bool planned = planCostDpFold(ctx, binNodes, plan);
				SGH_VERIFY(planned);
				if (!planned)
				{
					return;
				}
				filledLanes = foldBinaryTree(ctx, binNodes, rootBin, &plan);
#if ENGINE_VALIDATOR_ON
				if (verbose && rootBin < binNodes.size())
				{
					const double plannedCost = plan.cost[static_cast<size_t>(rootBin) * plan.width];
					SGH_VERIFY(std::abs(ctx.stats.foldCost - plannedCost) <= 1e-9 * (std::max)(1.0, plannedCost));
				}
#endif // ENGINE_VALIDATOR_ON
			}
			else
			{
				filledLanes = foldBinaryTree(ctx, binNodes, rootBin, nullptr);
			}
#if ENGINE_VALIDATOR_ON
			if (verbose)
			{
				ctx.stats.foldMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - foldStart).count();
			}
#endif // ENGINE_VALIDATOR_ON
			ctx.rootRef = 0;

			SGH_VERIFY(filledLanes + 1 == ctx.nodes.size() + ctx.groups.size() + ctx.leaves.size());

#if ENGINE_VALIDATOR_ON
			if (verbose)
			{
				ctx.stats.nodePassMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - passStart).count();
			}
#endif // ENGINE_VALIDATOR_ON
		}

		void renumberDfs(BuildCtx& ctx)
		{
			const uint32_t groupCount = static_cast<uint32_t>(ctx.groups.size());
			const uint32_t nodeCount = static_cast<uint32_t>(ctx.nodes.size());
			const uint32_t N = static_cast<uint32_t>(ctx.inst.size());

			std::vector<uint32_t> dfsOrder;
			dfsOrder.reserve(groupCount);
			std::vector<uint32_t> dfsInsts;
			dfsInsts.reserve(ctx.leaves.size());
			std::vector<uint8_t> seen(groupCount, 0);
			uint32_t preorderCount = 0;

			std::vector<uint32_t> stack;
			stack.push_back(ctx.rootRef);
			while (!stack.empty())
			{
				const uint32_t ref = stack.back();
				stack.pop_back();

				if ((ref & CHILD_LEAF_BIT) != 0)
				{
					const uint32_t g = ref & ~CHILD_LEAF_BIT;
					SGH_VERIFY(g < groupCount);
					if (g >= groupCount)
					{
						continue;
					}
					SGH_VERIFY(seen[g] == 0);
					if (seen[g] != 0)
					{
						continue;
					}
					seen[g] = 1;
					dfsOrder.push_back(g);
				}
				else if ((ref & CHILD_INST_BIT) != 0)
				{
					const uint32_t k = ref & ~CHILD_INST_BIT;
					SGH_VERIFY(k < N);
					if (k >= N)
					{
						continue;
					}
					dfsInsts.push_back(k);
				}
				else
				{
					const bool inPreorder = ref < nodeCount && ref == preorderCount;
					SGH_VERIFY(inPreorder);
					if (!inPreorder)
					{
						continue;
					}
					preorderCount += 1;
					const BvhNode& node = ctx.nodes[ref];
					for (uint32_t j = node.childCount; j > 0; --j)
					{
						stack.push_back(ctx.childRefs[node.firstChild + j - 1]);
					}
				}
			}
			const bool walkComplete = dfsOrder.size() == groupCount && dfsInsts.size() == ctx.leaves.size() && preorderCount == nodeCount;
			SGH_VERIFY(walkComplete);
			if (!walkComplete)
			{
				return;
			}

			std::vector<uint32_t> newIdx(groupCount, 0);
			for (uint32_t pos = 0; pos < groupCount; ++pos)
			{
				newIdx[dfsOrder[pos]] = pos;
			}

			std::vector<FinalGroup> reordered(groupCount);
			for (uint32_t pos = 0; pos < groupCount; ++pos)
			{
				reordered[pos] = std::move(ctx.groups[dfsOrder[pos]]);
			}
			ctx.groups = std::move(reordered);

			for (uint32_t& ref : ctx.childRefs)
			{
				if ((ref & CHILD_LEAF_BIT) != 0)
				{
					ref = CHILD_LEAF_BIT | newIdx[ref & ~CHILD_LEAF_BIT];
				}
			}
			if ((ctx.rootRef & CHILD_LEAF_BIT) != 0)
			{
				ctx.rootRef = CHILD_LEAF_BIT | newIdx[ctx.rootRef & ~CHILD_LEAF_BIT];
			}

			ctx.groupInstBegin.assign(groupCount, 0);
			ctx.slotInst.clear();
			ctx.slotInst.reserve(N);
			ctx.slotOf.assign(N, UINT32_MAX);
			for (uint32_t g = 0; g < groupCount; ++g)
			{
				ctx.groupInstBegin[g] = static_cast<uint32_t>(ctx.slotInst.size());
				for (const uint32_t k : ctx.groups[g].members)
				{
					SGH_VERIFY(k < N);
					if (k >= N)
					{
						continue;
					}
					const uint32_t slot = static_cast<uint32_t>(ctx.slotInst.size());
					SGH_VERIFY(ctx.slotOf[k] == UINT32_MAX);
					if (ctx.slotOf[k] != UINT32_MAX)
					{
						continue;
					}
					ctx.slotOf[k] = slot;
					ctx.slotInst.push_back(k);
				}
			}
			ctx.chunkSlotCount = static_cast<uint32_t>(ctx.slotInst.size());
			for (const uint32_t k : dfsInsts)
			{
				const uint32_t slot = static_cast<uint32_t>(ctx.slotInst.size());
				SGH_VERIFY(ctx.slotOf[k] == UINT32_MAX);
				if (ctx.slotOf[k] != UINT32_MAX)
				{
					continue;
				}
				ctx.slotOf[k] = slot;
				ctx.slotInst.push_back(k);
			}
			SGH_VERIFY(ctx.slotInst.size() == N);
			if (ctx.slotInst.size() != N)
			{
				return;
			}

			for (uint32_t& ref : ctx.childRefs)
			{
				if ((ref & CHILD_INST_BIT) != 0)
				{
					ref = CHILD_INST_BIT | ctx.slotOf[ref & ~CHILD_INST_BIT];
				}
			}
			if ((ctx.rootRef & CHILD_INST_BIT) != 0)
			{
				ctx.rootRef = CHILD_INST_BIT | ctx.slotOf[ctx.rootRef & ~CHILD_INST_BIT];
			}
		}

		const IAabb& refBox(const BuildCtx& ctx, uint32_t ref)
		{
			if ((ref & CHILD_LEAF_BIT) != 0)
			{
				return ctx.groups[ref & ~CHILD_LEAF_BIT].box;
			}
			if ((ref & CHILD_INST_BIT) != 0)
			{
				return ctx.inst[ctx.slotInst[ref & ~CHILD_INST_BIT]].box;
			}
			return ctx.nodes[ref].box;
		}

		void assertInvariants(const BuildCtx& ctx)
		{
			const uint32_t N = static_cast<uint32_t>(ctx.inst.size());
			const uint32_t groupCount = static_cast<uint32_t>(ctx.groups.size());
			const uint32_t nodeCount = static_cast<uint32_t>(ctx.nodes.size());
			const uint32_t W = ctx.params.bvhWidth;

			const bool tablesComplete = ctx.groupInstBegin.size() == groupCount && ctx.slotInst.size() == N && ctx.slotOf.size() == N;
			SGH_VERIFY(tablesComplete);
			if (!tablesComplete)
			{
				return;
			}

			for (uint32_t g = 0; g < groupCount; ++g)
			{
				const FinalGroup& fg = ctx.groups[g];
				const uint32_t size = static_cast<uint32_t>(fg.members.size());
				SGH_VERIFY(size >= 2 && size <= GROUP_MAX);

				SGH_VERIFY(fg.level < ctx.levelCount);
				if (fg.level < ctx.levelCount)
				{
					const int64_t levelSize = static_cast<int64_t>(1) << levelExpOf(ctx, fg.level);
					for (int a = 0; a < 3; ++a)
					{
						SGH_VERIFY(static_cast<int64_t>(fg.box.mx[a]) - fg.box.mn[a] <= levelSize);
					}
				}

				int64_t minLongest = (std::numeric_limits<int64_t>::max)();
				int64_t maxLongest = 0;
				bool membersValid = size > 0;
				bool memberUnionStarted = false;
				IAabb memberUnion{};
				for (const uint32_t k : fg.members)
				{
					SGH_VERIFY(k < N);
					if (k >= N)
					{
						membersValid = false;
						continue;
					}
					const InstRec& r = ctx.inst[k];
					memberUnion = memberUnionStarted ? unionBox(memberUnion, r.box) : r.box;
					memberUnionStarted = true;
					SGH_VERIFY(r.level <= fg.level);
					const int64_t memberLength = longestAxis(r.box);
					minLongest = (std::min)(minLongest, memberLength);
					maxLongest = (std::max)(maxLongest, memberLength);
				}
				if (membersValid)
				{
					SGH_VERIFY(sameBounds(fg.box, memberUnion));
				}
				SGH_VERIFY(maxLongest <= static_cast<int64_t>(MERGE_SIZE_RATIO) * minLongest);

				if (g == 0)
				{
					SGH_VERIFY(ctx.groupInstBegin[0] == 0);
				}
				const uint32_t groupEnd = ctx.groupInstBegin[g] + size;
				const uint32_t expectedEnd = (g + 1 < groupCount) ? ctx.groupInstBegin[g + 1] : ctx.chunkSlotCount;
				SGH_VERIFY(groupEnd == expectedEnd);
			}

			for (uint32_t s = 0; s < N; ++s)
			{
				SGH_VERIFY(ctx.slotInst[s] < N);
				if (ctx.slotInst[s] < N)
				{
					SGH_VERIFY(ctx.slotOf[ctx.slotInst[s]] == s);
				}
			}
			for (uint32_t k = 0; k < N; ++k)
			{
				SGH_VERIFY(ctx.slotOf[k] < N);
				if (ctx.slotOf[k] < N)
				{
					SGH_VERIFY(ctx.slotInst[ctx.slotOf[k]] == k);
				}
			}

			for (uint32_t n = 0; n < nodeCount; ++n)
			{
				const BvhNode& node = ctx.nodes[n];
				SGH_VERIFY(node.childCount >= 2 && node.childCount <= W);
				SGH_VERIFY(static_cast<size_t>(node.firstChild) + node.childCount <= ctx.childRefs.size());
				if (static_cast<size_t>(node.firstChild) + node.childCount > ctx.childRefs.size())
				{
					continue;
				}

				bool childrenValid = node.childCount > 0;
				IAabb childUnion{};
				for (uint32_t c = 0; c < node.childCount; ++c)
				{
					const uint32_t ref = ctx.childRefs[node.firstChild + c];
					bool refValid = false;
					if ((ref & CHILD_LEAF_BIT) != 0)
					{
						const uint32_t g = ref & ~CHILD_LEAF_BIT;
						SGH_VERIFY(g < groupCount);
						refValid = g < groupCount;
					}
					else if ((ref & CHILD_INST_BIT) != 0)
					{
						const uint32_t slot = ref & ~CHILD_INST_BIT;
						SGH_VERIFY(slot < N);
						refValid = slot < N && ctx.slotInst[slot] < N;
					}
					else
					{
						SGH_VERIFY(ref > n && ref < nodeCount);
						refValid = ref > n && ref < nodeCount;
					}
					if (!refValid)
					{
						childrenValid = false;
						continue;
					}
					const IAabb& childBox = refBox(ctx, ref);
					childUnion = (c == 0) ? childBox : unionBox(childUnion, childBox);
				}
				if (childrenValid)
				{
					SGH_VERIFY(sameBounds(node.box, childUnion));
				}
			}
		}

		const FloatBox& refFloatBox(const BuildCtx& ctx, uint32_t ref)
		{
			if ((ref & CHILD_LEAF_BIT) != 0)
			{
				return ctx.groupFloat[ref & ~CHILD_LEAF_BIT];
			}
			if ((ref & CHILD_INST_BIT) != 0)
			{
				return ctx.instFloat[ctx.slotInst[ref & ~CHILD_INST_BIT]];
			}
			return ctx.nodeFloat[ref];
		}

		FloatBox rootFloatBox(const BuildCtx& ctx)
		{
			if (ctx.rootRef == CHILD_EMPTY)
			{
				return emptyLaneBox();
			}
			return refFloatBox(ctx, ctx.rootRef);
		}

		FloatBox toFloatBox(const IAabb& b)
		{
			FloatBox out;
			for (int a = 0; a < 3; ++a)
			{
				out.mn[a] = toFloatDown(static_cast<int64_t>(b.mn[a]));
				out.mx[a] = toFloatUp(static_cast<int64_t>(b.mx[a]));
			}
			return out;
		}

		struct SubtreeCount
		{
			uint32_t groups = 0;
			uint32_t leaves = 0;
		};

		SubtreeCount subtreeCount(uint32_t ref, const std::vector<SubtreeCount>& nodeCounts)
		{
			if (isNodeRef(ref))
			{
				return nodeCounts[ref];
			}
			if ((ref & CHILD_LEAF_BIT) != 0)
			{
				return SubtreeCount{ 1, 0 };
			}
			return SubtreeCount{ 0, 1 };
		}

		bool hasValidChildSpan(const BuildCtx& ctx, const BvhNode& node)
		{
			return node.childCount <= NODE_WIDTH
				&& static_cast<size_t>(node.firstChild) + node.childCount <= ctx.childRefs.size();
		}

		void polishBounds(BuildCtx& ctx)
		{
			const uint32_t N = static_cast<uint32_t>(ctx.inst.size());
			const uint32_t groupCount = static_cast<uint32_t>(ctx.groups.size());
			const uint32_t nodeCount = static_cast<uint32_t>(ctx.nodes.size());

			ctx.instFloat.assign(N, emptyLaneBox());
			for (uint32_t k = 0; k < N; ++k)
			{
				ctx.instFloat[k] = sourceFloatBox(ctx.inst[k]);
			}

			ctx.groupFloat.assign(groupCount, emptyLaneBox());
			for (uint32_t g = 0; g < groupCount; ++g)
			{
				for (const uint32_t member : ctx.groups[g].members)
				{
					TC_ASSERT(member < N);
					ctx.groupFloat[g] = unionFloatBox(ctx.groupFloat[g], ctx.instFloat[member]);
				}
			}

			ctx.nodeFloat.assign(nodeCount, emptyLaneBox());
			for (uint32_t remaining = nodeCount; remaining > 0; --remaining)
			{
				const uint32_t n = remaining - 1;
				const BvhNode& node = ctx.nodes[n];
				TC_ASSERT(hasValidChildSpan(ctx, node));
				for (uint32_t k = 0; k < node.childCount; ++k)
				{
					const uint32_t ref = ctx.childRefs[node.firstChild + k];
					TC_ASSERT(isValidChildRef(ref, n, nodeCount, groupCount, N));
					ctx.nodeFloat[n] = unionFloatBox(ctx.nodeFloat[n], refFloatBox(ctx, ref));
				}
			}
		}

		void finalizeData(BuildCtx& ctx)
		{
			const uint32_t N = static_cast<uint32_t>(ctx.inst.size());
			const uint32_t groupCount = static_cast<uint32_t>(ctx.groups.size());
			const uint32_t nodeCount = static_cast<uint32_t>(ctx.nodes.size());

			ctx.finalNodes.assign(nodeCount, Node{});
			std::vector<SubtreeCount> nodeCounts(nodeCount);

			for (uint32_t remaining = nodeCount; remaining > 0; --remaining)
			{
				const uint32_t n = remaining - 1;
				const BvhNode& node = ctx.nodes[n];
				TC_ASSERT(hasValidChildSpan(ctx, node));
				for (uint32_t k = 0; k < node.childCount; ++k)
				{
					const uint32_t ref = ctx.childRefs[node.firstChild + k];
					TC_ASSERT(isValidChildRef(ref, n, nodeCount, groupCount, N));
					const SubtreeCount child = subtreeCount(ref, nodeCounts);
					nodeCounts[n].groups += child.groups;
					nodeCounts[n].leaves += child.leaves;
				}
			}

			if (nodeCount > 0)
			{
				ctx.finalNodes[0].groupBegin[0] = 0;
				ctx.finalNodes[0].leafBegin[0] = ctx.chunkSlotCount;
			}

			for (uint32_t n = 0; n < nodeCount; ++n)
			{
				const BvhNode& node = ctx.nodes[n];
				Node& wide = ctx.finalNodes[n];
				TC_ASSERT(hasValidChildSpan(ctx, node));

				for (uint32_t k = 0; k < NODE_WIDTH; ++k)
				{
					setLaneBox(wide, k, emptyLaneBox());
					wide.childRef[k] = CHILD_EMPTY;
					SubtreeCount lane;

					if (k < node.childCount)
					{
						const uint32_t ref = ctx.childRefs[node.firstChild + k];
						TC_ASSERT(isValidChildRef(ref, n, nodeCount, groupCount, N));
						setLaneBox(wide, k, refFloatBox(ctx, ref));
						wide.childRef[k] = ref;
						lane = subtreeCount(ref, nodeCounts);
						if (isNodeRef(ref))
						{
							ctx.finalNodes[ref].groupBegin[0] = wide.groupBegin[k];
							ctx.finalNodes[ref].leafBegin[0] = wide.leafBegin[k];
						}
					}

					wide.groupBegin[k + 1] = wide.groupBegin[k] + lane.groups;
					wide.leafBegin[k + 1] = wide.leafBegin[k] + lane.leaves;
				}
			}
		}

		void assertFinalizedData(const BuildCtx& ctx)
		{
			const uint32_t N = static_cast<uint32_t>(ctx.inst.size());
			const uint32_t groupCount = static_cast<uint32_t>(ctx.groups.size());
			const uint32_t nodeCount = static_cast<uint32_t>(ctx.nodes.size());

			SGH_VERIFY(ctx.finalNodes.size() == ctx.nodes.size());
			if (ctx.finalNodes.size() != ctx.nodes.size())
			{
				return;
			}
			const bool polished = ctx.instFloat.size() == N && ctx.groupFloat.size() == groupCount && ctx.nodeFloat.size() == nodeCount;
			SGH_VERIFY(polished);
			if (!polished)
			{
				return;
			}

			for (uint32_t g = 0; g < groupCount; ++g)
			{
				FloatBox memberUnion = emptyLaneBox();
				for (const uint32_t member : ctx.groups[g].members)
				{
					TC_ASSERT(member < N);
					memberUnion = unionFloatBox(memberUnion, ctx.instFloat[member]);
				}
				SGH_VERIFY(sameBounds(ctx.groupFloat[g], memberUnion));
			}

			for (uint32_t n = 0; n < nodeCount; ++n)
			{
				const BvhNode& node = ctx.nodes[n];
				const Node& wide = ctx.finalNodes[n];
				SGH_VERIFY(hasValidChildSpan(ctx, node));
				if (!hasValidChildSpan(ctx, node))
				{
					continue;
				}

				bool childFloatBoxesValid = true;
				FloatBox childFloatUnion = emptyLaneBox();
				for (uint32_t k = 0; k < NODE_WIDTH; ++k)
				{
					const uint32_t ref = wide.childRef[k];
					if (k >= node.childCount)
					{
						continue;
					}
					const FloatBox lane = laneBox(wide, k);

					SGH_VERIFY(ref == ctx.childRefs[node.firstChild + k]);
					const bool validRef = isValidChildRef(ref, n, nodeCount, groupCount, N);
					SGH_VERIFY(validRef);
					if (!validRef)
					{
						childFloatBoxesValid = false;
						continue;
					}
					childFloatUnion = unionFloatBox(childFloatUnion, refFloatBox(ctx, ref));
					SGH_VERIFY(sameBounds(lane, refFloatBox(ctx, ref)));
					SGH_VERIFY(containsFloatBox(toFloatBox(refBox(ctx, ref)), lane));
				}
				if (childFloatBoxesValid)
				{
					SGH_VERIFY(sameBounds(ctx.nodeFloat[n], childFloatUnion));
				}
			}

			const bool validRoot = (nodeCount > 0) ? (ctx.rootRef == 0) : isValidChildRef(ctx.rootRef, 0, 0, groupCount, N);
			SGH_VERIFY(validRoot);
			if (!validRoot)
			{
				return;
			}
			const FloatBox rootBox = rootFloatBox(ctx);
			SGH_VERIFY(containsFloatBox(toFloatBox(refBox(ctx, ctx.rootRef)), rootBox));
			for (uint32_t k = 0; k < N; ++k)
			{
				SGH_VERIFY(containsSource(ctx.instFloat[k], ctx.inst[k]));
				SGH_VERIFY(containsFloatBox(toFloatBox(ctx.inst[k].box), ctx.instFloat[k]));
			}
		}

#if ENGINE_VALIDATOR_ON
		void measureBoundsShrink(const BuildCtx& ctx, BuildStats& stats)
		{
			for (const Node& wide : ctx.finalNodes)
			{
				for (uint32_t k = 0; k < NODE_WIDTH; ++k)
				{
					const uint32_t ref = wide.childRef[k];
					if (ref == CHILD_EMPTY)
					{
						continue;
					}
					stats.laneAreaQuantized += floatBoxArea(toFloatBox(refBox(ctx, ref)));
					stats.laneAreaFinal += floatBoxArea(laneBox(wide, k));
				}
			}
			if (ctx.rootRef != CHILD_EMPTY)
			{
				stats.laneAreaQuantized += floatBoxArea(toFloatBox(refBox(ctx, ctx.rootRef)));
				stats.laneAreaFinal += floatBoxArea(rootFloatBox(ctx));
			}

			SGH_VERIFY(ctx.instFloat.size() == ctx.inst.size());
			if (ctx.instFloat.size() != ctx.inst.size())
			{
				return;
			}
			for (size_t k = 0; k < ctx.inst.size(); ++k)
			{
				stats.instanceAreaQuantized += floatBoxArea(toFloatBox(ctx.inst[k].box));
				stats.instanceAreaFinal += floatBoxArea(ctx.instFloat[k]);
			}

			SGH_VERIFY(stats.laneAreaFinal <= stats.laneAreaQuantized);
			SGH_VERIFY(stats.instanceAreaFinal <= stats.instanceAreaQuantized);
		}

#endif // ENGINE_VALIDATOR_ON
		void serialize(const BuildCtx& ctx, std::vector<uint8_t>& out)
		{
			const uint32_t N = static_cast<uint32_t>(ctx.inst.size());
			const uint32_t qs = QUANT_SHIFT;
			const uint32_t groupCount = static_cast<uint32_t>(ctx.groups.size());
			const uint32_t nodeCount = static_cast<uint32_t>(ctx.nodes.size());

			const bool groupBoxesComplete = ctx.groupFloat.size() == groupCount;
			SGH_VERIFY(groupBoxesComplete);
			if (!groupBoxesComplete)
			{
				return;
			}

			std::vector<ByteWriter> sec(SECTION_COUNT);
			const auto section = [&](SectionId id) -> ByteWriter&
			{
				return sec[static_cast<uint32_t>(id)];
			};

			for (const Node& node : ctx.finalNodes)
			{
				section(SectionId::Nodes).put<Node>(node);
			}

			for (uint32_t slot = 0; slot < N; ++slot)
			{
				const InstRec& rec = ctx.inst[ctx.slotInst[slot]];
				section(SectionId::InstanceBoxes).put<FloatBox>(ctx.instFloat[ctx.slotInst[slot]]);
				section(SectionId::InstanceCullFlags).put<uint32_t>(rec.cullFlags);
				section(SectionId::SlotInstance).put<uint32_t>(ctx.slotInst[slot]);
				section(SectionId::SlotKey).put<uint64_t>(rec.key);
			}

			for (uint32_t g = 0; g < groupCount; ++g)
			{
				section(SectionId::GroupSlotBegin).put<uint32_t>(ctx.groupInstBegin[g]);
				section(SectionId::GroupLevel).put<uint32_t>(ctx.groups[g].level);
				section(SectionId::GroupBoxes).put<FloatBox>(ctx.groupFloat[g]);
			}
			section(SectionId::GroupSlotBegin).put<uint32_t>(ctx.chunkSlotCount);

			for (uint32_t k = 0; k < N; ++k)
			{
				if (k > 0)
				{
					SGH_VERIFY(ctx.inst[k - 1].key < ctx.inst[k].key);
				}
				section(SectionId::KeyToSlot).put<uint64_t>(ctx.inst[k].key);
				section(SectionId::KeyToSlot).put<uint32_t>(ctx.slotOf[k]);
				section(SectionId::KeyToSlot).put<uint32_t>(0);
			}

			ByteWriter w;
			w.put<uint8_t>('S');
			w.put<uint8_t>('G');
			w.put<uint8_t>('H');
			w.put<uint8_t>(0);
			w.put<uint32_t>(FILE_VERSION);

			ByteWriter hashIn;
			hashIn.put<uint32_t>(GROUP_MAX);
			hashIn.put<uint32_t>(QUANT_SHIFT);
			hashIn.put<uint32_t>(ctx.params.bvhWidth);
			hashIn.put<uint32_t>(NODE_WIDTH);
			hashIn.put<uint32_t>(ctx.params.mergeKNum);
			hashIn.put<uint32_t>(ctx.params.mergeKDen);
			hashIn.put<uint32_t>(PROMOTE_LEVELS);
			hashIn.put<uint32_t>(MERGE_SIZE_RATIO);
			hashIn.put<uint32_t>(ctx.params.nodeWindow);
			if (ctx.params.foldMethod != FoldMethod::LargestArea)
			{
				hashIn.put<uint32_t>(static_cast<uint32_t>(ctx.params.foldMethod));
			}
			w.put<uint64_t>(fnv1a64(hashIn.bytes.data(), hashIn.bytes.size()));

			w.put<uint32_t>(ctx.levelId);
			w.put<uint32_t>(qs);
			for (int a = 0; a < 3; ++a)
			{
				w.put<int64_t>(ctx.origin[a]);
			}
			w.put<uint32_t>(0);
			w.put<uint32_t>(N);
			w.put<uint32_t>(groupCount);
			w.put<uint32_t>(nodeCount);
			w.put<uint32_t>(ctx.rootRef);
			w.put<uint32_t>(ctx.maxDepth);
			w.put<FloatBox>(rootFloatBox(ctx));
			w.put<uint32_t>(SECTION_COUNT);
			w.put<uint32_t>(0);
			SGH_VERIFY(w.bytes.size() == HEADER_SIZE);

			w.bytes.resize(w.bytes.size() + static_cast<size_t>(SECTION_COUNT) * SECTION_ENTRY_SIZE, 0);
			SGH_VERIFY(w.bytes.size() == HEADER_SIZE + SECTION_COUNT * SECTION_ENTRY_SIZE);

			ByteWriter table;
			for (uint32_t i = 0; i < SECTION_COUNT; ++i)
			{
				SectionEntry entry;
				entry.alignment = sectionAlignment(static_cast<SectionId>(i));
				w.padTo(entry.alignment);
				entry.offset = static_cast<uint64_t>(w.bytes.size());
				entry.size = static_cast<uint64_t>(sec[i].bytes.size());
				entry.crc = crc32(sec[i].bytes.data(), sec[i].bytes.size());
				w.bytes.insert(w.bytes.end(), sec[i].bytes.begin(), sec[i].bytes.end());
				table.put<SectionEntry>(entry);
			}
			std::memcpy(w.bytes.data() + HEADER_SIZE, table.bytes.data(), table.bytes.size());

			const uint32_t headerCrc = headerCrcOf(w.bytes);
			std::memcpy(w.bytes.data() + HEADER_CRC_OFFSET, &headerCrc, sizeof(headerCrc));

			out = std::move(w.bytes);
		}
	}

	namespace
	{
		bool failBuildOnInvariantFailures(const BuildFailureCounter& counter, BuildResult& result)
		{
			const uint32_t failures = counter.load(std::memory_order_relaxed);
			if (failures == 0)
			{
				return false;
			}
			result.ok = false;
			result.bytes.clear();
			result.contentHash = 0;
			result.error = std::format("{} invariant check(s) failed during build", failures);
			return true;
		}
	}

	BuildResult build(const std::vector<InstanceIn>& instances, uint32_t levelId, const BuildParams& params)
	{
		BuildResult result;

		if (params.bvhWidth < 2 || params.bvhWidth > NODE_WIDTH)
		{
			result.error = "bvhWidth must be in [2, 8]";
			return result;
		}
		if (params.mergeKDen < 1 || params.mergeKNum <= params.mergeKDen || params.mergeKNum > MERGE_K_MAX)
		{
			result.error = std::format("merge growth k must satisfy 1 <= mergeKDen < mergeKNum <= {}", MERGE_K_MAX);
			return result;
		}
		if (params.nodeWindow == 0)
		{
			result.error = "nodeWindow must be >= 1";
			return result;
		}
		if (params.foldMethod != FoldMethod::LargestArea && params.foldMethod != FoldMethod::CostDp)
		{
			result.error = "foldMethod must be LargestArea or CostDp";
			return result;
		}
		if (instances.size() > CHILD_INST_BIT)
		{
			result.error = "instance count exceeds 2^30";
			return result;
		}

#if ENGINE_VALIDATOR_ON
		const bool verbose = params.verbose;
		const auto stamp = [verbose]()
		{
			return verbose ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
		};
		const auto totalStart = stamp();
#endif // ENGINE_VALIDATOR_ON
		BuildFailureCounter failureCounter{ 0 };
		const BuildFailureScope failureScope(&failureCounter);

		BuildCtx ctx;
		ctx.params = params;
		ctx.levelId = levelId;

		if (!prepare(ctx, instances))
		{
			result.error = ctx.error;
			return result;
		}

#if ENGINE_VALIDATOR_ON
		auto sweepStart = stamp();
		auto bvhStart = sweepStart;
#endif // ENGINE_VALIDATOR_ON
		if (ctx.inst.empty())
		{
			ctx.rootRef = CHILD_EMPTY;
		}
		else
		{
			deriveLevels(ctx);
#if ENGINE_VALIDATOR_ON
			sweepStart = stamp();
#endif // ENGINE_VALIDATOR_ON
			sweepLevels(ctx);
			if (failBuildOnInvariantFailures(failureCounter, result))
			{
				return result;
			}
#if ENGINE_VALIDATOR_ON
			bvhStart = stamp();
#endif // ENGINE_VALIDATOR_ON
			buildNodePass(ctx);
			if (failBuildOnInvariantFailures(failureCounter, result))
			{
				return result;
			}
			renumberDfs(ctx);
			if (failBuildOnInvariantFailures(failureCounter, result))
			{
				return result;
			}
			assertInvariants(ctx);
			if (failBuildOnInvariantFailures(failureCounter, result))
			{
				return result;
			}
			polishBounds(ctx);
			if (failBuildOnInvariantFailures(failureCounter, result))
			{
				return result;
			}
			finalizeData(ctx);
			if (failBuildOnInvariantFailures(failureCounter, result))
			{
				return result;
			}
			assertFinalizedData(ctx);
			if (failBuildOnInvariantFailures(failureCounter, result))
			{
				return result;
			}
		}

		serialize(ctx, result.bytes);
		result.contentHash = hashBytes(result.bytes);
#if ENGINE_VALIDATOR_ON
		const auto bvhEnd = stamp();
#endif // ENGINE_VALIDATOR_ON

		const ReadResult check = readFile(result.bytes);
		SGH_VERIFY(check.ok);
		SGH_VERIFY(check.file.nodeCount == ctx.nodes.size()
			&& check.file.instanceCount == ctx.inst.size()
			&& check.file.groupCount == ctx.groups.size());
		if (failBuildOnInvariantFailures(failureCounter, result))
		{
			return result;
		}

#if ENGINE_VALIDATOR_ON
		result.stats = ctx.stats;
		result.stats.levelCount = ctx.levelCount;
		result.stats.instanceCount = static_cast<uint32_t>(ctx.inst.size());
		result.stats.groupCount = static_cast<uint32_t>(ctx.groups.size());
		result.stats.nodeCount = static_cast<uint32_t>(ctx.nodes.size());
		result.stats.threadCount = params.threadCount;
		if (verbose)
		{
			result.stats.levels = ctx.levelStats;
			result.stats.sweepMs = std::chrono::duration<double, std::milli>(bvhStart - sweepStart).count();
			result.stats.bvhMs = std::chrono::duration<double, std::milli>(bvhEnd - bvhStart).count();
			result.stats.totalMs = std::chrono::duration<double, std::milli>(stamp() - totalStart).count();
			measureBoundsShrink(ctx, result.stats);
		}
#else
		result.stats.levelCount = ctx.levelCount;
		result.stats.instanceCount = static_cast<uint32_t>(ctx.inst.size());
		result.stats.groupCount = static_cast<uint32_t>(ctx.groups.size());
		result.stats.nodeCount = static_cast<uint32_t>(ctx.nodes.size());
#endif // ENGINE_VALIDATOR_ON
		result.ok = true;
		return result;
	}
}
