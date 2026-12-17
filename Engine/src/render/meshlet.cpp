#include <render/meshlet.hpp>
#include <render/mesh.hpp>
#include <system/logger.hpp>

#include <algorithm>
#include <format>

namespace meshlet
{

namespace
{
	constexpr uint INVALID_RECORD = 0xFFFFFFFFu;

	uint findOrAppendSource(std::vector<uint>& table, const uint source)
	{
		for (uint i = 0; i < table.size(); ++i)
		{
			if (table[i] == source)
			{
				return i;
			}
		}
		table.push_back(source);
		return static_cast<uint>(table.size()) - 1u;
	}
}

uint triangleWordCount(const uint triangleCount)
{
	return static_cast<uint>((static_cast<uint64_t>(triangleCount) * TRIANGLE_BITS + 31u) / 32u);
}

uint packTriangleRecord(const uint base, const uint delta1, const uint delta2)
{
	if (base >= (1u << BASE_BITS) || delta1 > MAX_SPAN || delta2 > MAX_SPAN)
	{
		return INVALID_RECORD;
	}
	return base | (delta1 << BASE_BITS) | (delta2 << (BASE_BITS + DELTA_BITS));
}

void unpackTriangleRecord(const uint record, uint& base, uint& delta1, uint& delta2)
{
	base = record & ((1u << BASE_BITS) - 1u);
	delta1 = (record >> BASE_BITS) & ((1u << DELTA_BITS) - 1u);
	delta2 = (record >> (BASE_BITS + DELTA_BITS)) & ((1u << DELTA_BITS) - 1u);
}

uint readTriangleRecord(const std::span<const uint> triangleWords, const uint localTri)
{
	const uint64_t bitOffset = static_cast<uint64_t>(localTri) * TRIANGLE_BITS;
	const uint64_t wordIndex = bitOffset >> 5;
	const uint shift = static_cast<uint>(bitOffset & 31u);
	if (wordIndex >= triangleWords.size())
	{
		return INVALID_RECORD;
	}
	const bool straddles = shift + TRIANGLE_BITS > 32u;
	if (straddles && wordIndex + 1u >= triangleWords.size())
	{
		return INVALID_RECORD;
	}
	uint value = triangleWords[wordIndex] >> shift;
	if (straddles)
	{
		value |= triangleWords[wordIndex + 1u] << (32u - shift);
	}
	return value & ((1u << TRIANGLE_BITS) - 1u);
}

std::array<uint, 3> decodeLocalTriangle(const std::span<const uint> triangleWords, const uint localTri)
{
	const uint record = readTriangleRecord(triangleWords, localTri);
	if (record == INVALID_RECORD)
	{
		return { INVALID_RECORD, INVALID_RECORD, INVALID_RECORD };
	}
	uint base = 0;
	uint delta1 = 0;
	uint delta2 = 0;
	unpackTriangleRecord(record, base, delta1, delta2);
	return { base, base + delta1, base + delta2 };
}

encodeResult encodeMeshlet(const std::span<const uint> clusterIndices, const uint sourceVertexCount, encodedMeshlet& out)
{
	out = encodedMeshlet{};

	if (clusterIndices.empty())
	{
		return encodeResult::emptyCluster;
	}
	if (clusterIndices.size() % 3 != 0)
	{
		return encodeResult::notTriangleList;
	}
	if (clusterIndices.size() / 3 > MAX_TRIANGLES)
	{
		return encodeResult::tooManyTriangles;
	}
	for (const uint source : clusterIndices)
	{
		if (source >= sourceVertexCount)
		{
			return encodeResult::sourceOutOfRange;
		}
	}

	const uint triangleCount = static_cast<uint>(clusterIndices.size() / 3);
	out.triangleCount = triangleCount;
	out.triangleWords.assign(triangleWordCount(triangleCount), 0u);
	out.vertexTable.reserve(MAX_VERTICES);

	for (uint t = 0; t < triangleCount; ++t)
	{
		std::array<uint, 3> local = {};
		for (uint k = 0; k < 3; ++k)
		{
			local[k] = findOrAppendSource(out.vertexTable, clusterIndices[t * 3u + k]);
		}
		if (out.vertexTable.size() > MAX_VERTICES)
		{
			out = encodedMeshlet{};
			return encodeResult::tooManyVertices;
		}

		uint rotation = 0;
		for (uint k = 1; k < 3; ++k)
		{
			if (local[k] < local[rotation])
			{
				rotation = k;
			}
		}
		const uint base = local[rotation];
		const uint delta1 = local[(rotation + 1u) % 3u] - base;
		const uint delta2 = local[(rotation + 2u) % 3u] - base;
		if (delta1 > MAX_SPAN || delta2 > MAX_SPAN)
		{
			out = encodedMeshlet{};
			return encodeResult::spanExceeded;
		}
		const uint record = packTriangleRecord(base, delta1, delta2);
		TC_ASSERT(record != INVALID_RECORD);
		TC_ASSERT(base < out.vertexTable.size());
		const uint bitOffset = t * TRIANGLE_BITS;
		const uint wordIndex = bitOffset >> 5;
		const uint shift = bitOffset & 31u;
		out.triangleWords[wordIndex] |= record << shift;
		if (shift + TRIANGLE_BITS > 32u)
		{
			TC_ASSERT(wordIndex + 1u < out.triangleWords.size());
			out.triangleWords[wordIndex + 1u] |= record >> (32u - shift);
		}
	}

	TC_ASSERT(out.vertexTable.size() <= static_cast<size_t>(triangleCount) * 3u);
	TC_ASSERT(out.vertexTable.size() <= MAX_VERTICES);
	TC_ASSERT(out.triangleWords.size() == triangleWordCount(triangleCount));
	return encodeResult::ok;
}

bool decodeMeshlet(const encodedMeshlet& encoded, std::vector<uint>& outIndices)
{
	outIndices.clear();

	if (encoded.triangleCount > MAX_TRIANGLES || encoded.triangleWords.size() < triangleWordCount(encoded.triangleCount))
	{
		return false;
	}
	if (encoded.vertexTable.size() > MAX_VERTICES)
	{
		return false;
	}

	const uint tableSize = static_cast<uint>(encoded.vertexTable.size());
	outIndices.reserve(static_cast<size_t>(encoded.triangleCount) * 3u);
	for (uint t = 0; t < encoded.triangleCount; ++t)
	{
		const uint record = readTriangleRecord(encoded.triangleWords, t);
		if (record == INVALID_RECORD || (record >> RESERVED_SHIFT) != 0u)
		{
			outIndices.clear();
			return false;
		}
		uint base = 0;
		uint delta1 = 0;
		uint delta2 = 0;
		unpackTriangleRecord(record, base, delta1, delta2);
		if (base + delta1 >= tableSize || base + delta2 >= tableSize || base >= tableSize)
		{
			outIndices.clear();
			return false;
		}
		outIndices.push_back(encoded.vertexTable[base]);
		outIndices.push_back(encoded.vertexTable[base + delta1]);
		outIndices.push_back(encoded.vertexTable[base + delta2]);
	}
	return true;
}

std::string validateMeshlet(const encodedMeshlet& encoded)
{
	if (encoded.triangleCount > MAX_TRIANGLES)
	{
		return std::format("triangleCount {} exceeds {}", encoded.triangleCount, MAX_TRIANGLES);
	}
	if (encoded.triangleWords.size() != triangleWordCount(encoded.triangleCount))
	{
		return std::format("triangleWords has {} dwords, expected {}", encoded.triangleWords.size(), triangleWordCount(encoded.triangleCount));
	}
	if (encoded.vertexTable.size() > MAX_VERTICES)
	{
		return std::format("vertexTable has {} entries, exceeds {}", encoded.vertexTable.size(), MAX_VERTICES);
	}
	if (encoded.vertexTable.size() > 3u * static_cast<size_t>(encoded.triangleCount))
	{
		return std::format("vertexTable has {} entries for {} triangles", encoded.vertexTable.size(), encoded.triangleCount);
	}

	const uint usedBitsInLastWord = (encoded.triangleCount * TRIANGLE_BITS) % 32u;
	if (usedBitsInLastWord != 0)
	{
		const uint unusedBits = encoded.triangleWords.back() >> usedBitsInLastWord;
		if (unusedBits != 0)
		{
			return "unused trailing record bits are not zero";
		}
	}

	const uint tableSize = static_cast<uint>(encoded.vertexTable.size());
	for (uint t = 0; t < encoded.triangleCount; ++t)
	{
		if ((readTriangleRecord(encoded.triangleWords, t) >> RESERVED_SHIFT) != 0u)
		{
			return std::format("reserved bit set in triangle {}", t);
		}
		const std::array<uint, 3> local = decodeLocalTriangle(encoded.triangleWords, t);
		for (const uint index : local)
		{
			if (index >= tableSize)
			{
				return std::format("triangle {} references local vertex {} of {}", t, index, tableSize);
			}
		}
	}
	return std::string();
}

void packHeader(const meshletHeader& header, std::array<uint, HEADER_DWORDS>& out)
{
	out = { header.vertexOffset, header.triangleOffset, header.vertexCount, header.triangleCount };
}

meshletHeader unpackHeader(const std::array<uint, HEADER_DWORDS>& in)
{
	meshletHeader header;
	header.vertexOffset = in[0];
	header.triangleOffset = in[1];
	header.vertexCount = in[2];
	header.triangleCount = in[3];
	return header;
}

void encodeMeshStreams(const meshData& meshdata, const std::span<const uint> indices, const uint sourceVertexCount, meshStreams& out)
{
	out = meshStreams{};
	out.sourceIndexCount = static_cast<uint>(indices.size());

	const buf::meshDag& dag = meshdata.dag;
	const uint lodCount = (std::min)(meshdata.lodNum, static_cast<uint>(meshdata.lodData.size()));

	uint totalLodClusters = 0;
	for (uint j = 0; j < lodCount; ++j)
	{
		totalLodClusters += meshdata.lodData[j].clusterNum;
	}
	out.headers.reserve(static_cast<size_t>(totalLodClusters) + dag.leaves.size() + dag.clusters.size());

	uint spanFailures = 0;
	uint vertexTableFailures = 0;
	const auto appendSlice = [&](const std::span<const uint> slice, const bool sliceInRange)
	{
		meshletHeader header;
		encodedMeshlet encoded;
		const encodeResult result = sliceInRange ? encodeMeshlet(slice, sourceVertexCount, encoded) : encodeResult::emptyCluster;
		if (result == encodeResult::spanExceeded)
		{
			++spanFailures;
		}
		if (result == encodeResult::tooManyVertices)
		{
			++vertexTableFailures;
		}
		if (result == encodeResult::ok)
		{
			header.vertexOffset = static_cast<uint>(out.vertexTable.size());
			header.triangleOffset = static_cast<uint>(out.triangleWords.size());
			header.vertexCount = static_cast<uint>(encoded.vertexTable.size());
			header.triangleCount = encoded.triangleCount;
			out.vertexTable.insert(out.vertexTable.end(), encoded.vertexTable.begin(), encoded.vertexTable.end());
			out.triangleWords.insert(out.triangleWords.end(), encoded.triangleWords.begin(), encoded.triangleWords.end());
		}
		else
		{
			++out.failedClusters;
		}
		out.headers.push_back(header);
	};

	uint64_t runningOffset = 0;
	for (uint j = 0; j < lodCount; ++j)
	{
		const lodInfos& lod = meshdata.lodData[j];
		for (uint k = 0; k < lod.clusterNum; ++k)
		{
			const uint count = k < lod.indexSize.size() ? lod.indexSize[k] : 0u;
			const bool inRange = runningOffset + count <= indices.size();
			appendSlice(inRange ? indices.subspan(static_cast<size_t>(runningOffset), count) : std::span<const uint>(), inRange);
			runningOffset += count;
		}
	}

	const uint lodZeroClusterCount = lodCount > 0 ? meshdata.lodData[0].clusterNum : 0u;
	for (const buf::meshDagLeaf& leaf : dag.leaves)
	{
		if (leaf.lod0Cluster < lodZeroClusterCount && leaf.lod0Cluster < out.headers.size())
		{
			out.headers.push_back(out.headers[leaf.lod0Cluster]);
		}
		else
		{
			++out.failedClusters;
			out.headers.push_back(meshletHeader{});
		}
	}

	for (const buf::meshDagCluster& cluster : dag.clusters)
	{
		const bool inRange = static_cast<uint64_t>(cluster.indexOffset) + cluster.indexCount <= dag.indices.size();
		appendSlice(inRange ? std::span<const uint>(dag.indices).subspan(cluster.indexOffset, cluster.indexCount) : std::span<const uint>(), inRange);
	}

	if (spanFailures > 0)
	{
		TC_LOG_ERROR(std::format("[Meshlet] {} clusters exceed the meshlet delta window of {}; re-bake the mesh", spanFailures, MAX_SPAN).c_str());
	}
	if (vertexTableFailures > 0)
	{
		TC_LOG_ERROR(std::format("[Meshlet] {} clusters exceed the meshlet vertex table of {} entries; re-bake the mesh", vertexTableFailures, MAX_VERTICES).c_str());
	}

	TC_ASSERT(out.headers.size() == static_cast<size_t>(totalLodClusters) + dag.leaves.size() + dag.clusters.size());
	uint64_t triangleSum = 0;
	for (const meshletHeader& header : out.headers)
	{
		TC_ASSERT(static_cast<uint64_t>(header.vertexOffset) + header.vertexCount <= out.vertexTable.size());
		TC_ASSERT(static_cast<uint64_t>(header.triangleOffset) + triangleWordCount(header.triangleCount) <= out.triangleWords.size());
		triangleSum += header.triangleCount;
	}
	TC_ASSERT(out.vertexTable.size() <= 3u * triangleSum);
}

void streamExtent(const std::span<const meshletHeader> headers, uint& vertexWords, uint& triangleWords)
{
	vertexWords = 0;
	triangleWords = 0;
	for (const meshletHeader& header : headers)
	{
		const uint64_t vertexEnd = static_cast<uint64_t>(header.vertexOffset) + header.vertexCount;
		const uint64_t triangleEnd = static_cast<uint64_t>(header.triangleOffset) + (static_cast<uint64_t>(header.triangleCount) * TRIANGLE_BITS + 31u) / 32u;
		vertexWords = (std::max)(vertexWords, static_cast<uint>((std::min)(vertexEnd, static_cast<uint64_t>(0xFFFFFFFFu))));
		triangleWords = (std::max)(triangleWords, static_cast<uint>((std::min)(triangleEnd, static_cast<uint64_t>(0xFFFFFFFFu))));
	}
}

} // namespace meshlet
