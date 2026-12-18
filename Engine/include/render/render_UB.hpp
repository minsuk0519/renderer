#pragma once

#include <span>
#include <vector>

#include <render/renderer.hpp>
#include <render/buffer.hpp>
#include <render/meshlet.hpp>

class renderer;

namespace render
{
	class UBManager
	{
	public:
		friend class ::renderer;

	private:
		buffer* unifiedVertexBuffer = nullptr;
		buffer* texcoordBuffer = nullptr;
		buffer* vertexIDBuffer = nullptr;

		buffer* meshInfoBuffer = nullptr;
		buffer* lodInfoBuffer = nullptr;
		buffer* clusterBoundBuffer = nullptr;
		buffer* clusterLodSelectBuffer = nullptr;
		buffer* dagBvhBuffer = nullptr;

		uint curVertexOffset = 0;
		uint curLodOffset = 0;
		uint curClusterOffset = 0;
		uint curBvhNodeOffset = 0;

		buffer* meshletHeaderBuffer = nullptr;
		buffer* meshletVertexBuffer = nullptr;
		buffer* meshletTriangleBuffer = nullptr;

		uint curMeshletVertexOffset = 0;
		uint curMeshletTriangleOffset = 0;

		bool init();
		void uploadMeshToUB(buffer* vertex, buffer* norm, std::span<const float> texcoords, meshData* meshdata, uint meshID, uint flags);
		void uploadChunked(buffer* dst, uint dstOffset, std::vector<uint>& data);
		void uploadMeshlets(const meshlet::meshStreams& streams, uint uploadClusterCount, uint globalClusterBase, uint meshID);
	};
};