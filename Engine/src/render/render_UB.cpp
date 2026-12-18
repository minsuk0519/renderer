#include <render/render_UB.hpp>
#include <render/commandqueue.hpp>
#include <system/eventMarker.hpp>
#include <render/mesh.hpp>
#include <render/shader_defines.hpp>
#include <render/meshlet.hpp>

#include <system/config.hpp>
#include <system/logger.hpp>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cstdint>
#include <cstring>
#include <format>
#include <span>
#include <string>

namespace render
{

#if ENGINE_USE_MS
static_assert(meshlet::MAX_VERTICES == MESH_MS_MAX_VERTICES && meshlet::MAX_TRIANGLES <= MESH_MS_MAX_PRIMITIVES, "a meshlet must fit the mesh shader output limits");
#endif // ENGINE_USE_MS

struct lodInfo
{
	uint clusterCount;
	uint clusterOffset;
	uint indexSize;
};

struct clusterLodSelect
{
	float selfCenter[3];
	float selfRadius;
	float parentCenter[3];
	float parentRadius;
	float selfError;
	float parentError;
};
static_assert(sizeof(clusterLodSelect) == 40);

struct dagBvhGpuNode
{
	float center[3];
	float radius;
	float error;
	uint a;
	uint b;
	float minOwnError;
};
static_assert(sizeof(dagBvhGpuNode) == 32);

constexpr uint DAG_BVH_LEAF_BIT = 0x80000000u;
constexpr uint TEXCOORD_BYTES_PER_VERTEX = 2 * sizeof(float);

namespace
{
	clusterLodSelect alwaysSelected()
	{
		clusterLodSelect select{};
		select.parentError = FLT_MAX;
		return select;
	}

	void assignSelfGroup(clusterLodSelect& select, const buf::meshDagGroup& group)
	{
		select.selfCenter[0] = group.sphereCenter[0];
		select.selfCenter[1] = group.sphereCenter[1];
		select.selfCenter[2] = group.sphereCenter[2];
		select.selfRadius = group.sphereRadius;
		select.selfError = group.error;
	}

	void assignParentGroup(clusterLodSelect& select, const buf::meshDagGroup& group)
	{
		select.parentCenter[0] = group.sphereCenter[0];
		select.parentCenter[1] = group.sphereCenter[1];
		select.parentCenter[2] = group.sphereCenter[2];
		select.parentRadius = group.sphereRadius;
		select.parentError = group.error;
	}

	std::string dagBvhSkipReason(const buf::meshDag& dag, const uint curBvhNodeOffset)
	{
		if (dag.bvhNodes.empty())
		{
			return "mesh has no BVH section";
		}
		if (dag.bvhNodes.size() < dag.levelCount || dag.levelCount == 0)
		{
			return "BVH has fewer nodes than DAG levels";
		}
		if (static_cast<uint64_t>(curBvhNodeOffset) + dag.bvhNodes.size() > MAX_DAG_BVH_NODES)
		{
			return "BVH node buffer has no room";
		}
		if (dag.bvhNodes.size() > DAG_BVH_QUEUE_CAPACITY)
		{
			return "BVH has more nodes than the GPU walk queue";
		}
		for (const buf::meshDagBvhNode& node : dag.bvhNodes)
		{
			if (node.group != 0xFFFFFFFFu && node.group < dag.groups.size() && dag.groups[node.group].clusterCount >= DAG_BVH_LEAF_BIT)
			{
				return "a BVH leaf group has too many clusters for the leaf bit";
			}
		}
		return std::string();
	}

	std::vector<dagBvhGpuNode> makeDagBvhGpuNodes(const buf::meshDag& dag, const uint nodeOffset)
	{
		std::vector<dagBvhGpuNode> nodes(dag.bvhNodes.size());
		const std::vector<float> minOwn = buf::dagBvhMinOwnErrors(dag);
		TC_ASSERT(minOwn.size() == nodes.size());
		for (size_t i = 0; i < nodes.size(); ++i)
		{
			const buf::meshDagBvhNode& source = dag.bvhNodes[i];
			dagBvhGpuNode& node = nodes[i];
			node.center[0] = source.sphereCenter[0];
			node.center[1] = source.sphereCenter[1];
			node.center[2] = source.sphereCenter[2];
			node.radius = source.sphereRadius;
			node.error = source.error;

			if (source.group != 0xFFFFFFFFu)
			{
				const buf::meshDagGroup& group = dag.groups[source.group];
				node.a = group.level == 0 ? group.clusterOffset : static_cast<uint>(dag.leaves.size()) + group.clusterOffset;
				node.b = group.clusterCount | DAG_BVH_LEAF_BIT;
			}
			else
			{
				node.a = nodeOffset + source.childOffset;
				node.b = source.childCount;
			}
			node.minOwnError = minOwn[i];
		}
		return nodes;
	}

	std::string dagUploadFailure(const meshData& mesh, const uint lodNum, const uint curLodOffset, const uint curClusterOffset, const uint totalClusterCount, const uint objIndexCount, const uint sourceIndexCount)
	{
		const buf::meshDag& dag = mesh.dag;

		if (sourceIndexCount != objIndexCount)
		{
			return std::format("obj index count {} does not match the .info index total {}", sourceIndexCount, objIndexCount);
		}

		if (lodNum + 1 > MAX_LODS)
		{
			return "lod count leaves no slot for the DAG in the 3-bit lod field";
		}
		if (curLodOffset + lodNum + 1 > MAX_MESHES_LOD)
		{
			return "lod info buffer has no room for the DAG slot";
		}
		if (mesh.lodData.empty() || lodNum == 0)
		{
			return "mesh has no LOD 0";
		}

		const uint lodZeroClusterCount = mesh.lodData[0].clusterNum;
		const uint64_t dagClusterCount = static_cast<uint64_t>(dag.leaves.size()) + dag.clusters.size();
		if (static_cast<uint64_t>(curClusterOffset) + totalClusterCount + dagClusterCount > static_cast<uint64_t>(MAX_OBJECTS) * MAX_MESHES_CLUSTERS)
		{
			return "cluster buffers have no room for the DAG clusters";
		}
		if (mesh.clusterBounds.size() < lodZeroClusterCount)
		{
			return "mesh has fewer cluster bounds than LOD 0 clusters";
		}

		for (const buf::meshDagLeaf& leaf : dag.leaves)
		{
			if (leaf.lod0Cluster >= lodZeroClusterCount || leaf.group >= dag.groups.size())
			{
				return "a DAG leaf references a LOD 0 cluster or group out of range";
			}
		}
		for (const buf::meshDagCluster& cluster : dag.clusters)
		{
			if (cluster.indexCount > THREADS_NUM_CLUSTERS * 3)
			{
				return "a DAG cluster exceeds the rasterizer per-cluster triangle cap";
			}
			if (cluster.group >= dag.groups.size() || cluster.childGroup >= dag.groups.size())
			{
				return "a DAG cluster references a group out of range";
			}
			if (static_cast<uint64_t>(cluster.indexOffset) + cluster.indexCount > dag.indices.size())
			{
				return "a DAG cluster index range runs past the DAG index array";
			}
		}
		return std::string();
	}
}

bool UBManager::init()
{
	curVertexOffset = 0;
	curLodOffset = 0;
	curClusterOffset = 0;
	curBvhNodeOffset = 0;
	curMeshletVertexOffset = 0;
	curMeshletTriangleOffset = 0;

	unifiedVertexBuffer = e_globBufAllocator.alloc(nullptr, UVB_MAX_SIZE, 3, buf::GBF_SRV);
	texcoordBuffer = e_globBufAllocator.alloc(nullptr, MAX_VERTICES * 2 * sizeof(float), 2, buf::GBF_SRV);

	//todo : maybe we need to move it to renderer
	vertexIDBuffer = e_globBufAllocator.alloc(nullptr, VERTEXID_MAX_SIZE, 1, buf::GBF_UAV | buf::GBF_SRV);

	meshInfoBuffer = e_globBufAllocator.alloc(nullptr, MAX_MESHES * sizeof(meshInfo), 1, buf::GBF_SRV);
	lodInfoBuffer = e_globBufAllocator.alloc(nullptr, MAX_MESHES_LOD * sizeof(lodInfo), 1, buf::GBF_SRV);
	clusterBoundBuffer = e_globBufAllocator.alloc(nullptr, MAX_OBJECTS * MAX_MESHES_CLUSTERS * sizeof(clusterbounddata), 1, buf::GBF_SRV);
	clusterLodSelectBuffer = e_globBufAllocator.alloc(nullptr, MAX_OBJECTS * MAX_MESHES_CLUSTERS * sizeof(clusterLodSelect), 1, buf::GBF_SRV);
	dagBvhBuffer = e_globBufAllocator.alloc(nullptr, DAG_BVH_HEADER_BYTES + MAX_DAG_BVH_NODES * sizeof(dagBvhGpuNode), 1, buf::GBF_SRV);
	meshletHeaderBuffer = e_globBufAllocator.alloc(nullptr, MESHLET_HEADER_MAX_SIZE, 1, buf::GBF_SRV);
	meshletVertexBuffer = e_globBufAllocator.alloc(nullptr, MESHLET_VERTEX_TABLE_MAX_SIZE, 1, buf::GBF_SRV);
	meshletTriangleBuffer = e_globBufAllocator.alloc(nullptr, MESHLET_TRIANGLE_MAX_SIZE, 1, buf::GBF_SRV);

	if (!unifiedVertexBuffer)
	{
		return false;
	}
	if (!texcoordBuffer)
	{
		return false;
	}
	if (!vertexIDBuffer)
	{
		return false;
	}
	if (!meshInfoBuffer)
	{
		return false;
	}
	if (!lodInfoBuffer)
	{
		return false;
	}
	if (!clusterBoundBuffer)
	{
		return false;
	}
	if (!clusterLodSelectBuffer)
	{
		return false;
	}
	if (!dagBvhBuffer)
	{
		return false;
	}
	if (!meshletHeaderBuffer)
	{
		return false;
	}
	if (!meshletVertexBuffer)
	{
		return false;
	}
	if (!meshletTriangleBuffer)
	{
		return false;
	}

	return true;
}

void UBManager::uploadMeshToUB(buffer* vertex, buffer* norm, std::span<const float> texcoords, meshData* meshdata, uint meshID, uint flags)
{
	{
		meshInfo meshinfo;
		uint totalClusterCount = 0;

		const uint lodNum = meshdata->lodNum;
		meshinfo.numLod = lodNum;
		meshinfo.lodOffset = curLodOffset;
		meshinfo.vertexOffset = curVertexOffset;
		meshinfo.flags = flags;

		for (uint j = 0; j < lodNum; ++j)
		{
			const uint curClusterCount = meshdata->lodData[j].clusterNum;

			totalClusterCount += curClusterCount;
		}
		const uint vertexSize = vertex->getElemSize();
		curVertexOffset += vertexSize;

		uint objIndexCount = 0;
		for (uint j = 0; j < lodNum; ++j)
		{
			objIndexCount += meshdata->lodData[j].totalIndicesCount;
		}

		if (!meshdata->dag.groups.empty())
		{
			const std::string failure = dagUploadFailure(*meshdata, lodNum, curLodOffset, curClusterOffset, totalClusterCount, objIndexCount, meshdata->meshlets.sourceIndexCount);
			if (!failure.empty())
			{
				TC_LOG_WARNING(std::format("mesh {}: DAG rejected: {}", meshID, failure).c_str());
				meshdata->dag = buf::meshDag{};
			}
		}

		const bool hasDag = !meshdata->dag.groups.empty();
		uint bvhHeader[2] = { 0, 0 };
		std::vector<dagBvhGpuNode> bvhGpuNodes;
		const uint dagClusterCount = hasDag ? static_cast<uint>(meshdata->dag.leaves.size() + meshdata->dag.clusters.size()) : 0;
		const uint lodSlotCount = lodNum + (hasDag ? 1 : 0);
		const uint uploadClusterCount = totalClusterCount + dagClusterCount;

		lodInfo* lodInfos = new lodInfo[lodSlotCount];
		clusterbounddata* clusterBounds = new clusterbounddata[uploadClusterCount];
		clusterLodSelect* clusterSelects = new clusterLodSelect[uploadClusterCount];
		std::fill(clusterSelects, clusterSelects + uploadClusterCount, alwaysSelected());
		uint lodIndex = 0;
		uint clusterIndex = 0;
		const uint globalClusterBase = curClusterOffset;
		const uint clusterBoundOffset =curClusterOffset * sizeof(clusterbounddata);
		const uint clusterSelectOffset = curClusterOffset * sizeof(clusterLodSelect);

		uint meshClusterIndex = 0;
		for (uint j = 0; j < lodNum; ++j)
		{
			const uint curClusterCount = meshdata->lodData[j].clusterNum;
			lodInfos[lodIndex].clusterCount = curClusterCount;
			uint lodIndexSize = 0;

			for (uint k = 0; k < curClusterCount; ++k)
			{
				const uint indexCount = meshdata->lodData[j].indexSize[k];
				if (!(meshinfo.flags & MESH_INFO_FLAGS_TERRAIN))
				{
					clusterBounds[clusterIndex].sphere.center[0] = meshdata->clusterBounds[meshClusterIndex].sphere.center[0];
					clusterBounds[clusterIndex].sphere.center[1] = meshdata->clusterBounds[meshClusterIndex].sphere.center[1];
					clusterBounds[clusterIndex].sphere.center[2] = meshdata->clusterBounds[meshClusterIndex].sphere.center[2];
					clusterBounds[clusterIndex].sphere.radius = meshdata->clusterBounds[meshClusterIndex].sphere.radius;

					clusterBounds[clusterIndex].aabb.center[0] = meshdata->clusterBounds[meshClusterIndex].aabb.center[0];
					clusterBounds[clusterIndex].aabb.center[1] = meshdata->clusterBounds[meshClusterIndex].aabb.center[1];
					clusterBounds[clusterIndex].aabb.center[2] = meshdata->clusterBounds[meshClusterIndex].aabb.center[2];
					clusterBounds[clusterIndex].aabb.hExtent[0] = meshdata->clusterBounds[meshClusterIndex].aabb.hExtent[0];
					clusterBounds[clusterIndex].aabb.hExtent[1] = meshdata->clusterBounds[meshClusterIndex].aabb.hExtent[1];
					clusterBounds[clusterIndex].aabb.hExtent[2] = meshdata->clusterBounds[meshClusterIndex].aabb.hExtent[2];

					++meshClusterIndex;
				}

				lodIndexSize += indexCount;
				++clusterIndex;
			}
			lodInfos[lodIndex].clusterOffset = curClusterOffset;
			lodInfos[lodIndex].indexSize = lodIndexSize;
			curClusterOffset += curClusterCount;
			++lodIndex;
		}

		if (hasDag)
		{
			const buf::meshDag& dag = meshdata->dag;
			uint dagClusterIndex = totalClusterCount;
			uint dagIndexSize = 0;

			for (const buf::meshDagLeaf& leaf : dag.leaves)
			{
				clusterBounds[dagClusterIndex] = clusterBounds[leaf.lod0Cluster];
				assignParentGroup(clusterSelects[dagClusterIndex], dag.groups[leaf.group]);
				dagIndexSize += meshdata->lodData[0].indexSize[leaf.lod0Cluster];
				++dagClusterIndex;
			}

			for (const buf::meshDagCluster& cluster : dag.clusters)
			{
				clusterBounds[dagClusterIndex].sphere.center[0] = cluster.sphereCenter[0];
				clusterBounds[dagClusterIndex].sphere.center[1] = cluster.sphereCenter[1];
				clusterBounds[dagClusterIndex].sphere.center[2] = cluster.sphereCenter[2];
				clusterBounds[dagClusterIndex].sphere.radius = cluster.sphereRadius;
				clusterBounds[dagClusterIndex].aabb.center[0] = cluster.aabbCenter[0];
				clusterBounds[dagClusterIndex].aabb.center[1] = cluster.aabbCenter[1];
				clusterBounds[dagClusterIndex].aabb.center[2] = cluster.aabbCenter[2];
				clusterBounds[dagClusterIndex].aabb.hExtent[0] = cluster.aabbHalfExtent[0];
				clusterBounds[dagClusterIndex].aabb.hExtent[1] = cluster.aabbHalfExtent[1];
				clusterBounds[dagClusterIndex].aabb.hExtent[2] = cluster.aabbHalfExtent[2];

				assignSelfGroup(clusterSelects[dagClusterIndex], dag.groups[cluster.childGroup]);
				assignParentGroup(clusterSelects[dagClusterIndex], dag.groups[cluster.group]);
				dagIndexSize += cluster.indexCount;
				++dagClusterIndex;
			}

			lodInfos[lodIndex].clusterCount = dagClusterCount;
			lodInfos[lodIndex].clusterOffset = curClusterOffset;
			lodInfos[lodIndex].indexSize = dagIndexSize;
			curClusterOffset += dagClusterCount;
			++lodIndex;

			TC_LOG(std::format("mesh {}: DAG slot {} uploaded: {} groups, {} leaves, {} clusters, {} indices", meshID, lodNum, dag.groups.size(), dag.leaves.size(), dag.clusters.size(), dag.indices.size()).c_str());

			const std::string bvhSkipReason = dagBvhSkipReason(dag, curBvhNodeOffset);
			if (bvhSkipReason.empty())
			{
				bvhGpuNodes = makeDagBvhGpuNodes(dag, curBvhNodeOffset);
				bvhHeader[0] = curBvhNodeOffset;
				bvhHeader[1] = dag.levelCount;
				TC_LOG(std::format("mesh {}: DAG BVH uploaded: {} nodes, {} roots", meshID, bvhGpuNodes.size(), dag.levelCount).c_str());
			}
			else
			{
				TC_LOG_WARNING(std::format("mesh {}: DAG BVH skipped: {}", meshID, bvhSkipReason).c_str());
			}
		}

		uploadMeshlets(meshdata->meshlets, uploadClusterCount, globalClusterBase, meshID);

		Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> cmdList = getCmdQueue(QUEUE_COPY)->getCmdList();
		HRESULT resetHr = S_OK;
		resetHr = cmdList->Reset(getCmdQueue(QUEUE_COPY)->getAllocator().Get(), nullptr);
		TC_CONDITION(SUCCEEDED(resetHr), "Failed to reset copy command list");
		{
			GPU_EVENT(cmdList.Get(), "Upload MeshInfo");

			e_globRenderer.uploadGPUBuffer(cmdList, meshInfoBuffer, meshID * sizeof(meshInfo), &meshinfo, sizeof(meshInfo));
		}
		render::getCmdQueue(render::QUEUE_COPY)->execute({ cmdList });
		render::getCmdQueue(render::QUEUE_COPY)->flush();
		resetHr = cmdList->Reset(getCmdQueue(QUEUE_COPY)->getAllocator().Get(), nullptr);
		TC_CONDITION(SUCCEEDED(resetHr), "Failed to reset copy command list");
		{
			GPU_EVENT(cmdList.Get(), "Upload LodInfo");

			e_globRenderer.uploadGPUBuffer(cmdList, lodInfoBuffer, curLodOffset * sizeof(lodInfo), lodInfos, lodSlotCount * sizeof(lodInfo));
		}
		render::getCmdQueue(render::QUEUE_COPY)->execute({ cmdList });
		render::getCmdQueue(render::QUEUE_COPY)->flush();
		resetHr = cmdList->Reset(getCmdQueue(QUEUE_COPY)->getAllocator().Get(), nullptr);
		TC_CONDITION(SUCCEEDED(resetHr), "Failed to reset copy command list");
		curLodOffset += lodSlotCount;
		{
			GPU_EVENT(cmdList.Get(), "Upload ClusterBounds");

			e_globRenderer.uploadGPUBuffer(cmdList, clusterBoundBuffer, clusterBoundOffset, clusterBounds, uploadClusterCount * sizeof(clusterbounddata));
		}
		render::getCmdQueue(render::QUEUE_COPY)->execute({ cmdList });
		render::getCmdQueue(render::QUEUE_COPY)->flush();
		resetHr = cmdList->Reset(getCmdQueue(QUEUE_COPY)->getAllocator().Get(), nullptr);
		TC_CONDITION(SUCCEEDED(resetHr), "Failed to reset copy command list");
		{
			GPU_EVENT(cmdList.Get(), "Upload ClusterLodSelect");

			e_globRenderer.uploadGPUBuffer(cmdList, clusterLodSelectBuffer, clusterSelectOffset, clusterSelects, uploadClusterCount * sizeof(clusterLodSelect));
		}
		render::getCmdQueue(render::QUEUE_COPY)->execute({ cmdList });
		render::getCmdQueue(render::QUEUE_COPY)->flush();
		resetHr = cmdList->Reset(getCmdQueue(QUEUE_COPY)->getAllocator().Get(), nullptr);
		TC_CONDITION(SUCCEEDED(resetHr), "Failed to reset copy command list");

		{
			GPU_EVENT(cmdList.Get(), "Upload DAG BVH Header");

			e_globRenderer.uploadGPUBuffer(cmdList, dagBvhBuffer, meshID * sizeof(bvhHeader), bvhHeader, sizeof(bvhHeader));
		}
		render::getCmdQueue(render::QUEUE_COPY)->execute({ cmdList });
		render::getCmdQueue(render::QUEUE_COPY)->flush();
		resetHr = cmdList->Reset(getCmdQueue(QUEUE_COPY)->getAllocator().Get(), nullptr);
		TC_CONDITION(SUCCEEDED(resetHr), "Failed to reset copy command list");

		if (!bvhGpuNodes.empty())
		{
			{
				GPU_EVENT(cmdList.Get(), "Upload DAG BVH Nodes");

				e_globRenderer.uploadGPUBuffer(cmdList, dagBvhBuffer, DAG_BVH_HEADER_BYTES + curBvhNodeOffset * sizeof(dagBvhGpuNode), bvhGpuNodes.data(), static_cast<uint>(bvhGpuNodes.size() * sizeof(dagBvhGpuNode)));
			}
			render::getCmdQueue(render::QUEUE_COPY)->execute({ cmdList });
			render::getCmdQueue(render::QUEUE_COPY)->flush();
			resetHr = cmdList->Reset(getCmdQueue(QUEUE_COPY)->getAllocator().Get(), nullptr);
			TC_CONDITION(SUCCEEDED(resetHr), "Failed to reset copy command list");
			curBvhNodeOffset += static_cast<uint>(bvhGpuNodes.size());
		}

		delete[] clusterBounds;
		delete[] lodInfos;
		delete[] clusterSelects;

		{
			GPU_EVENT(cmdList.Get(), "Copy Vertex to UVB");

			e_globRenderer.copyGPUBuffer(cmdList, unifiedVertexBuffer, meshinfo.vertexOffset * sizeof(float) * 3, vertex, 0, vertex->getHeader()->dataSize);
		}
		render::getCmdQueue(render::QUEUE_COPY)->execute({ cmdList });
		render::getCmdQueue(render::QUEUE_COPY)->flush();
		resetHr = cmdList->Reset(getCmdQueue(QUEUE_COPY)->getAllocator().Get(), nullptr);
		TC_CONDITION(SUCCEEDED(resetHr), "Failed to reset copy command list");
		{
			GPU_EVENT(cmdList.Get(), "Copy Normal to UVB");

			e_globRenderer.copyGPUBuffer(cmdList, unifiedVertexBuffer, (MAX_VERTICES + meshinfo.vertexOffset) * sizeof(float) * 3, norm, 0, vertex->getHeader()->dataSize);
		}
		render::getCmdQueue(render::QUEUE_COPY)->execute({ cmdList });
		render::getCmdQueue(render::QUEUE_COPY)->flush();

		const uint vertexCount = vertex->getElemSize();
		const bool texcoordsFitBuffer = static_cast<uint64_t>(meshinfo.vertexOffset) + vertexCount <= MAX_VERTICES;
		TC_CONDITION(texcoordsFitBuffer, "texcoord upload runs past the texcoord buffer");
		if (!texcoordsFitBuffer)
		{
			TC_LOG_WARNING(std::format("mesh {}: texcoords skipped, vertex range exceeds the texcoord buffer", meshID).c_str());
			return;
		}

		std::vector<uint> texcoordWords(static_cast<size_t>(vertexCount) * 2, 0u);
		if (texcoords.size() == texcoordWords.size())
		{
			std::memcpy(texcoordWords.data(), texcoords.data(), texcoords.size() * sizeof(float));
		}
		else if (!texcoords.empty())
		{
			TC_LOG_WARNING(std::format("mesh {}: texcoord count {} does not match vertex count {}; using zero UVs", meshID, texcoords.size() / 2, vertexCount).c_str());
		}
		uploadChunked(texcoordBuffer, meshinfo.vertexOffset * TEXCOORD_BYTES_PER_VERTEX, texcoordWords);
	}
}

void UBManager::uploadChunked(buffer* dst, const uint dstOffset, std::vector<uint>& data)
{
	if (data.empty())
	{
		return;
	}
	TC_CONDITION(dst != nullptr, "[Meshlet] upload destination buffer is null");
	if (dst == nullptr)
	{
		return;
	}

	const uint totalBytes = static_cast<uint>(data.size() * sizeof(uint));
	const bool fitsDestination = static_cast<uint64_t>(dstOffset) + totalBytes <= dst->getHeader()->dataSize;
	TC_CONDITION(fitsDestination, "[Meshlet] upload runs past the destination buffer");
	if (!fitsDestination)
	{
		return;
	}

	commandqueue* copyQueue = getCmdQueue(QUEUE_COPY);
	auto cmdList = copyQueue->getCmdList();
	unsigned char* bytes = reinterpret_cast<unsigned char*>(data.data());

	for (uint chunkOffset = 0; chunkOffset < totalBytes; chunkOffset += COPYING_GPU_BUFFER_SIZE)
	{
		const uint chunkBytes = (std::min)(COPYING_GPU_BUFFER_SIZE, totalBytes - chunkOffset);
		const HRESULT resetHr = cmdList->Reset(copyQueue->getAllocator().Get(), nullptr);
		TC_CONDITION(SUCCEEDED(resetHr), "Failed to reset copy command list");
		{
			GPU_EVENT(cmdList.Get(), "Upload Meshlet Data");

			e_globRenderer.uploadGPUBuffer(cmdList, dst, dstOffset + chunkOffset, bytes + chunkOffset, chunkBytes);
		}
		copyQueue->execute({ cmdList });
		copyQueue->flush();
	}
}

void UBManager::uploadMeshlets(const meshlet::meshStreams& streams, const uint uploadClusterCount, const uint globalClusterBase, const uint meshID)
{
	if (uploadClusterCount == 0)
	{
		return;
	}
	const bool headersAvailable = streams.headers.size() >= uploadClusterCount;
	const bool headersFit = (static_cast<uint64_t>(globalClusterBase) + uploadClusterCount) * meshlet::HEADER_DWORDS * sizeof(uint) <= MESHLET_HEADER_MAX_SIZE;
	TC_CONDITION(headersAvailable && headersFit, "[Meshlet] header slots missing or past the header buffer");
	if (!headersAvailable || !headersFit)
	{
		return;
	}

	const std::span<const meshlet::meshletHeader> uploadHeaders = std::span<const meshlet::meshletHeader>(streams.headers).first(uploadClusterCount);
	uint vertexWords = 0;
	uint triangleWords = 0;
	meshlet::streamExtent(uploadHeaders, vertexWords, triangleWords);
	const bool extentInStreams = vertexWords <= streams.vertexTable.size() && triangleWords <= streams.triangleWords.size();
	TC_CONDITION(extentInStreams, "[Meshlet] header extent runs past the encoded streams");
	if (!extentInStreams)
	{
		return;
	}

	const uint64_t vertexBytesEnd = (static_cast<uint64_t>(curMeshletVertexOffset) + vertexWords) * sizeof(uint);
	const uint64_t triangleBytesEnd = (static_cast<uint64_t>(curMeshletTriangleOffset) + triangleWords) * sizeof(uint);
	const bool fitsBuffers = vertexBytesEnd <= MESHLET_VERTEX_TABLE_MAX_SIZE && triangleBytesEnd <= MESHLET_TRIANGLE_MAX_SIZE;
	TC_CONDITION(fitsBuffers, "[Meshlet] meshlet vertex or triangle buffer has no room");

	std::vector<uint> headerWords(static_cast<size_t>(uploadClusterCount) * meshlet::HEADER_DWORDS, 0u);
	std::vector<uint> vertexTable;
	std::vector<uint> triangleStream;
	if (fitsBuffers)
	{
		for (uint i = 0; i < uploadClusterCount; ++i)
		{
			meshlet::meshletHeader header = uploadHeaders[i];
			if (header.triangleCount == 0)
			{
				continue;
			}
			header.vertexOffset += curMeshletVertexOffset;
			header.triangleOffset += curMeshletTriangleOffset;

			std::array<uint, meshlet::HEADER_DWORDS> packed{};
			meshlet::packHeader(header, packed);
			for (uint d = 0; d < meshlet::HEADER_DWORDS; ++d)
			{
				headerWords[static_cast<size_t>(i) * meshlet::HEADER_DWORDS + d] = packed[d];
			}
		}
		vertexTable.assign(streams.vertexTable.begin(), streams.vertexTable.begin() + vertexWords);
		triangleStream.assign(streams.triangleWords.begin(), streams.triangleWords.begin() + triangleWords);
	}
	else
	{
		TC_LOG_WARNING(std::format("[Meshlet] mesh {}: meshlet buffers have no room; mesh gets no meshlet data", meshID).c_str());
	}

	const auto failedUploadedClusters = std::count_if(uploadHeaders.begin(), uploadHeaders.end(), [](const meshlet::meshletHeader& header)
	{
		return header.triangleCount == 0;
	});
	if (failedUploadedClusters > 0)
	{
		TC_LOG_WARNING(std::format("[Meshlet] mesh {}: {} clusters failed to encode", meshID, failedUploadedClusters).c_str());
	}

	uploadChunked(meshletHeaderBuffer, globalClusterBase * meshlet::HEADER_DWORDS * static_cast<uint>(sizeof(uint)), headerWords);
	uploadChunked(meshletVertexBuffer, curMeshletVertexOffset * static_cast<uint>(sizeof(uint)), vertexTable);
	uploadChunked(meshletTriangleBuffer, curMeshletTriangleOffset * static_cast<uint>(sizeof(uint)), triangleStream);
	curMeshletVertexOffset += static_cast<uint>(vertexTable.size());
	curMeshletTriangleOffset += static_cast<uint>(triangleStream.size());
}

}
