#include "cull_compare.hpp"

#include <algorithm>
#include <iterator>

namespace culltest
{
	std::vector<uint64_t> repeatedKeys(const std::vector<uint64_t>& sortedKeys)
	{
		std::vector<uint64_t> repeats;
		for (size_t i = 1; i < sortedKeys.size(); ++i)
		{
			if (sortedKeys[i] == sortedKeys[i - 1])
			{
				repeats.push_back(sortedKeys[i]);
			}
		}
		return repeats;
	}

	pairDiff comparePairMultisets(std::vector<uint64_t> a, std::vector<uint64_t> b)
	{
		std::sort(a.begin(), a.end());
		std::sort(b.begin(), b.end());

		pairDiff diff;
		std::set_difference(b.begin(), b.end(), a.begin(), a.end(), std::back_inserter(diff.missing));
		std::set_difference(a.begin(), a.end(), b.begin(), b.end(), std::back_inserter(diff.extra));
		diff.duplicatesA = repeatedKeys(a);
		diff.duplicatesB = repeatedKeys(b);
		return diff;
	}
}
