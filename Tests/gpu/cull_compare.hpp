#pragma once

#include <cstdint>
#include <vector>

namespace culltest
{
	struct pairDiff
	{
		std::vector<uint64_t> missing;
		std::vector<uint64_t> extra;
		std::vector<uint64_t> duplicatesA;
		std::vector<uint64_t> duplicatesB;
	};

	std::vector<uint64_t> repeatedKeys(const std::vector<uint64_t>& sortedKeys);
	pairDiff comparePairMultisets(std::vector<uint64_t> a, std::vector<uint64_t> b);
}
