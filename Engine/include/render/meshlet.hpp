#pragma once

#include <array>
#include <span>
#include <string>
#include <vector>

#include <system/defines.hpp>
#include <system/config.hpp>

struct meshData;

namespace meshlet
{
	constexpr uint DELTA_BITS = 4;
	constexpr uint BASE_BITS = 8;
	constexpr uint TRIANGLE_BITS = BASE_BITS + 2 * DELTA_BITS;
	constexpr uint TRIANGLES_PER_DWORD = 32 / TRIANGLE_BITS;
	constexpr uint MAX_SPAN = (1u << DELTA_BITS) - 1u;
	constexpr uint MAX_TRIANGLES = THREADS_NUM_CLUSTERS;
	constexpr uint MAX_VERTICES = 3 * MAX_TRIANGLES;
	constexpr uint HEADER_DWORDS = 4;
	static_assert(32 % TRIANGLE_BITS == 0, "triangle records must tile a dword without straddling");
	static_assert(MAX_VERTICES <= (1u << BASE_BITS), "the base field must address every local vertex");
	static_assert(MAX_SPAN >= 2, "an all-new triangle must always fit the delta window");

	enum class encodeResult : uint_8
	{
		ok,
		emptyCluster,
		notTriangleList,
		tooManyTriangles,
		sourceOutOfRange
	};

	struct meshletHeader
	{
		uint vertexOffset = 0;
		uint triangleOffset = 0;
		uint vertexCount = 0;
		uint triangleCount = 0;

		bool operator==(const meshletHeader& other) const = default;
	};

	struct encodedMeshlet
	{
		std::vector<uint> vertexTable;
		std::vector<uint> triangleWords;
		uint triangleCount = 0;
		uint duplicateCount = 0;
	};

	struct meshStreams
	{
		std::vector<meshletHeader> headers;
		std::vector<uint> vertexTable;
		std::vector<uint> triangleWords;
		uint sourceIndexCount = 0;
		uint failedClusters = 0;
	};

	uint packTriangleRecord(uint base, uint delta1, uint delta2);
	void unpackTriangleRecord(uint record, uint& base, uint& delta1, uint& delta2);
	uint readTriangleRecord(std::span<const uint> triangleWords, uint localTri);
	std::array<uint, 3> decodeLocalTriangle(std::span<const uint> triangleWords, uint localTri);

	encodeResult encodeMeshlet(std::span<const uint> clusterIndices, uint sourceVertexCount, encodedMeshlet& out);
	bool decodeMeshlet(const encodedMeshlet& encoded, std::vector<uint>& outIndices);
	std::string validateMeshlet(const encodedMeshlet& encoded);

	void packHeader(const meshletHeader& header, std::array<uint, HEADER_DWORDS>& out);
	meshletHeader unpackHeader(const std::array<uint, HEADER_DWORDS>& in);

	void encodeMeshStreams(const meshData& meshdata, std::span<const uint> indices, uint sourceVertexCount, meshStreams& out);
	void streamExtent(std::span<const meshletHeader> headers, uint& vertexWords, uint& triangleWords);
}
