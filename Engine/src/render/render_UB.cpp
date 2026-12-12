#include <render/render_UB.hpp>
#include <render/commandqueue.hpp>
#include <system/eventMarker.hpp>
#include <render/mesh.hpp>
#include <render/shader_defines.hpp>

#include <system/config.hpp>
#include <system/logger.hpp>

#include <algorithm>
#include <cfloat>
#include <cstdint>
#include <format>
#include <string>

namespace render
{

struct unifiedConsts
{
	uint vertexCount = 0;
	uint indexCount = 0;
	uint indexOffset = 0;
	uint vertexOffset = 0;
};

struct lodInfo
{
	uint clusterCount;
	uint clusterOffset;
	uint indexSize;
};

struct clusterInfo
{
	uint indexCount;
	uint indexOffset;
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

	std::string dagUploadFailure(const meshData& mesh, const uint lodNum, const uint curLodOffset, const uint curClusterOffset, const uint curIndexOffset, const uint totalClusterCount, const uint objIndexCount, const uint objIndexBytes)
	{
		const buf::meshDag& dag = mesh.dag;

		if (static_cast<uint64_t>(objIndexBytes) != static_cast<uint64_t>(objIndexCount) * sizeof(uint))
		{
			return std::format("obj index count {} does not match the .info index total {}", objIndexBytes / sizeof(uint), objIndexCount);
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
		if ((static_cast<uint64_t>(curIndexOffset) + objIndexCount + dag.indices.size()) * sizeof(uint) > static_cast<uint64_t>(UIB_MAX_SIZE))
		{
			return "unified index buffer has no room for the DAG indices";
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

	unifiedVertexBuffer = e_globBufAllocator.alloc(nullptr, UVB_MAX_SIZE, 3, buf::GBF_SRV);
	unifiedIndexBuffer = e_globBufAllocator.alloc(nullptr, UIB_MAX_SIZE, 1, buf::GBF_SRV);

	//todo : maybe we need to move it to renderer
	vertexIDBuffer = e_globBufAllocator.alloc(nullptr, VERTEXID_MAX_SIZE, 1, buf::GBF_UAV | buf::GBF_SRV);

	meshInfoBuffer = e_globBufAllocator.alloc(nullptr, MAX_MESHES * sizeof(meshInfo), 1, buf::GBF_SRV);
	lodInfoBuffer = e_globBufAllocator.alloc(nullptr, MAX_MESHES_LOD * sizeof(lodInfo), 1, buf::GBF_SRV);
	clusterInfoBuffer = e_globBufAllocator.alloc(nullptr, MAX_OBJECTS * MAX_MESHES_CLUSTERS * sizeof(clusterInfo), 1, buf::GBF_SRV);
	clusterBoundBuffer = e_globBufAllocator.alloc(nullptr, MAX_OBJECTS * MAX_MESHES_CLUSTERS * sizeof(clusterbounddata), 1, buf::GBF_SRV);
	clusterLodSelectBuffer = e_globBufAllocator.alloc(nullptr, MAX_OBJECTS * MAX_MESHES_CLUSTERS * sizeof(clusterLodSelect), 1, buf::GBF_SRV);
	dagBvhBuffer = e_globBufAllocator.alloc(nullptr, DAG_BVH_HEADER_BYTES + MAX_DAG_BVH_NODES * sizeof(dagBvhGpuNode), 1, buf::GBF_SRV);

	if (!unifiedVertexBuffer) return false;
	if (!unifiedIndexBuffer) return false;
	if (!vertexIDBuffer) return false;
	if (!meshInfoBuffer) return false;
	if (!lodInfoBuffer) return false;
	if (!clusterInfoBuffer) return false;
	if (!clusterBoundBuffer) return false;
	if (!clusterLodSelectBuffer) return false;
	if (!dagBvhBuffer) return false;

	return true;
}

void UBManager::uploadMeshToUB(buffer* vertex, buffer* norm, buffer* index, meshData* meshdata, uint meshID, uint flags)
{
	{
		meshInfo meshinfo;
		uint totalClusterCount = 0;

		const uint lodNum = meshdata->lodNum;
		meshinfo.numLod = lodNum;
		meshinfo.lodOffset = curLodOffset;
		meshinfo.vertexOffset = curVertexOffset;
		meshinfo.flags = flags;
		const uint meshIndexOffset = curIndexOffset;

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
			const std::string failure = dagUploadFailure(*meshdata, lodNum, curLodOffset, curClusterOffset, curIndexOffset, totalClusterCount, objIndexCount, index->getHeader()->dataSize);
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
		clusterInfo* clusterInfos = new clusterInfo[uploadClusterCount];
		clusterLodSelect* clusterSelects = new clusterLodSelect[uploadClusterCount];
		std::fill(clusterSelects, clusterSelects + uploadClusterCount, alwaysSelected());
		uint lodIndex = 0;
		uint clusterIndex = 0;
		const uint clusterInfoOffset =curClusterOffset * sizeof(clusterInfo);
		const uint clusterBoundOffset =curClusterOffset * sizeof(clusterbounddata);
		const uint clusterSelectOffset = curClusterOffset * sizeof(clusterLodSelect);
		uint indexOffset = curIndexOffset;
		uint totalIndexSize = 0;

		uint meshClusterIndex = 0;
		for (uint j = 0; j < lodNum; ++j)
		{
			const uint curClusterCount = meshdata->lodData[j].clusterNum;
			lodInfos[lodIndex].clusterCount = curClusterCount;
			uint lodIndexSize = 0;

			for (uint k = 0; k < curClusterCount; ++k)
			{
				const uint indexCount = meshdata->lodData[j].indexSize[k];
				clusterInfos[clusterIndex].indexCount = indexCount;
				clusterInfos[clusterIndex].indexOffset = indexOffset;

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

				indexOffset += indexCount;
				lodIndexSize += indexCount;
				++clusterIndex;
			}
			lodInfos[lodIndex].clusterOffset = curClusterOffset;
			lodInfos[lodIndex].indexSize = lodIndexSize;
			curClusterOffset += curClusterCount;
			totalIndexSize += lodIndexSize;
			++lodIndex;
		}

		curIndexOffset += totalIndexSize;

		if (hasDag)
		{
			const buf::meshDag& dag = meshdata->dag;
			const uint dagIndexBase = curIndexOffset;
			uint dagClusterIndex = totalClusterCount;
			uint dagIndexSize = 0;

			for (const buf::meshDagLeaf& leaf : dag.leaves)
			{
				clusterInfos[dagClusterIndex] = clusterInfos[leaf.lod0Cluster];
				clusterBounds[dagClusterIndex] = clusterBounds[leaf.lod0Cluster];
				assignParentGroup(clusterSelects[dagClusterIndex], dag.groups[leaf.group]);
				dagIndexSize += clusterInfos[dagClusterIndex].indexCount;
				++dagClusterIndex;
			}

			for (const buf::meshDagCluster& cluster : dag.clusters)
			{
				clusterInfos[dagClusterIndex].indexCount = cluster.indexCount;
				clusterInfos[dagClusterIndex].indexOffset = dagIndexBase + cluster.indexOffset;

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
			curIndexOffset += static_cast<uint>(dag.indices.size());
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
			GPU_EVENT(cmdList.Get(), "Upload ClusterInfo");

			e_globRenderer.uploadGPUBuffer(cmdList, clusterInfoBuffer, clusterInfoOffset, clusterInfos, uploadClusterCount * sizeof(clusterInfo));
		}
		render::getCmdQueue(render::QUEUE_COPY)->execute({ cmdList });
		render::getCmdQueue(render::QUEUE_COPY)->flush();
		resetHr = cmdList->Reset(getCmdQueue(QUEUE_COPY)->getAllocator().Get(), nullptr);
		TC_CONDITION(SUCCEEDED(resetHr), "Failed to reset copy command list");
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
		delete[] clusterInfos;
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
		resetHr = cmdList->Reset(getCmdQueue(QUEUE_COPY)->getAllocator().Get(), nullptr);
		TC_CONDITION(SUCCEEDED(resetHr), "Failed to reset copy command list");
		{
			GPU_EVENT(cmdList.Get(), "Copy Index to UIB");

			e_globRenderer.copyGPUBuffer(cmdList, unifiedIndexBuffer, meshIndexOffset * sizeof(uint), index, 0, index->getHeader()->dataSize);
		}
		render::getCmdQueue(render::QUEUE_COPY)->execute({ cmdList });
		render::getCmdQueue(render::QUEUE_COPY)->flush();

		if (hasDag)
		{
			resetHr = cmdList->Reset(getCmdQueue(QUEUE_COPY)->getAllocator().Get(), nullptr);
			TC_CONDITION(SUCCEEDED(resetHr), "Failed to reset copy command list");
			{
				GPU_EVENT(cmdList.Get(), "Upload DAG Indices");

				e_globRenderer.uploadGPUBuffer(cmdList, unifiedIndexBuffer, (meshIndexOffset + totalIndexSize) * sizeof(uint), meshdata->dag.indices.data(), static_cast<uint>(meshdata->dag.indices.size() * sizeof(uint)));
			}
			render::getCmdQueue(render::QUEUE_COPY)->execute({ cmdList });
			render::getCmdQueue(render::QUEUE_COPY)->flush();
		}
	}
}

}