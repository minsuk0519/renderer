#include <lod_builder.hpp>
#include <meshoptimizer.h>
#include <render/meshlet.hpp>
#include <system/logger.hpp>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <format>
#include <numeric>
#include <utility>

namespace meshrecon
{
	static_assert(sizeof(ClusterVertex) == 6 * sizeof(float));

	namespace
	{
		using ClusterIdList = std::vector<size_t>;

		constexpr double SPHERE_RELATIVE_TOLERANCE = 1.0001;
		constexpr double SPHERE_ABSOLUTE_TOLERANCE = 1e-5;
		constexpr float SIMPLIFY_STUCK_RATIO = 0.85f;
		constexpr size_t INDICES_PER_TRIANGLE = 3;

		const float* positionsOf(const std::vector<ClusterVertex>& vertices)
		{
			return &vertices.front().px;
		}

		const float* normalsOf(const std::vector<ClusterVertex>& vertices)
		{
			return &vertices.front().nx;
		}

		float lesserOf(const float a, const float b)
		{
			return (a < b) ? a : b;
		}

		float greaterOf(const float a, const float b)
		{
			return (a > b) ? a : b;
		}

		bool indicesInRange(const std::vector<uint32_t>& indices, const size_t vertexCount)
		{
			return std::ranges::all_of(indices, [vertexCount](const uint32_t index) { return index < vertexCount; });
		}

		bool allVerticesReferenced(const std::vector<uint32_t>& indices, const size_t vertexCount, size_t& firstUnreferenced)
		{
			std::vector<unsigned char> referenced(vertexCount, 0);
			for (const uint32_t index : indices)
			{
				if (index < vertexCount)
				{
					referenced[index] = 1;
				}
			}
			for (size_t i = 0; i < vertexCount; ++i)
			{
				if (referenced[i] == 0)
				{
					firstUnreferenced = i;
					return false;
				}
			}
			return true;
		}

		void accumulateTriangleBox(const ClusterVertex& a, const ClusterVertex& b, const ClusterVertex& c, float (&mins)[3], float (&maxs)[3])
		{
			mins[0] = lesserOf(mins[0], lesserOf(lesserOf(a.px, b.px), c.px));
			mins[1] = lesserOf(mins[1], lesserOf(lesserOf(a.py, b.py), c.py));
			mins[2] = lesserOf(mins[2], lesserOf(lesserOf(a.pz, b.pz), c.pz));
			maxs[0] = greaterOf(maxs[0], greaterOf(greaterOf(a.px, b.px), c.px));
			maxs[1] = greaterOf(maxs[1], greaterOf(greaterOf(a.py, b.py), c.py));
			maxs[2] = greaterOf(maxs[2], greaterOf(greaterOf(a.pz, b.pz), c.pz));
		}

		BoxBounds triangleBox(const std::vector<ClusterVertex>& vertices, const std::vector<uint32_t>& indices)
		{
			const bool inRange = indicesInRange(indices, vertices.size());
			TC_CONDITION(inRange, "[Baker] triangleBox received an index out of range");
			if (!inRange || indices.size() < INDICES_PER_TRIANGLE)
			{
				return BoxBounds{};
			}

			float mins[3] = { FLT_MAX, FLT_MAX, FLT_MAX };
			float maxs[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
			for (size_t i = 0; i + INDICES_PER_TRIANGLE <= indices.size(); i += INDICES_PER_TRIANGLE)
			{
				accumulateTriangleBox(vertices[indices[i]], vertices[indices[i + 1]], vertices[indices[i + 2]], mins, maxs);
			}

			BoxBounds box;
			for (size_t axis = 0; axis < 3; ++axis)
			{
				box.center[axis] = (mins[axis] + maxs[axis]) * 0.5f;
				box.halfExtent[axis] = (maxs[axis] - mins[axis]) * 0.5f;
			}
			return box;
		}

		SphereBounds clusterBounds(const std::vector<ClusterVertex>& vertices, const std::vector<uint32_t>& indices, const float error)
		{
			const meshopt_Bounds bounds = meshopt_computeClusterBounds(indices.data(), indices.size(), positionsOf(vertices), vertices.size(), sizeof(ClusterVertex));

			SphereBounds result;
			result.center[0] = bounds.center[0];
			result.center[1] = bounds.center[1];
			result.center[2] = bounds.center[2];
			result.radius = bounds.radius;
			result.error = error;
			return result;
		}

		SphereBounds mergeBounds(const std::vector<Cluster>& clusters, const ClusterIdList& group)
		{
			SphereBounds result;

			float weight = 0.f;
			for (const size_t clusterId : group)
			{
				const SphereBounds& self = clusters[clusterId].self;
				result.center[0] += self.center[0] * self.radius;
				result.center[1] += self.center[1] * self.radius;
				result.center[2] += self.center[2] * self.radius;
				weight += self.radius;
			}

			if (weight > 0.f)
			{
				result.center[0] /= weight;
				result.center[1] /= weight;
				result.center[2] /= weight;
			}

			result.radius = 0.f;
			for (const size_t clusterId : group)
			{
				const SphereBounds& self = clusters[clusterId].self;
				const float dx = self.center[0] - result.center[0];
				const float dy = self.center[1] - result.center[1];
				const float dz = self.center[2] - result.center[2];
				result.radius = (std::max)(result.radius, self.radius + std::sqrt(dx * dx + dy * dy + dz * dz));
			}

			result.error = 0.f;
			for (const size_t clusterId : group)
			{
				result.error = (std::max)(result.error, clusters[clusterId].self.error);
			}

			return result;
		}

		std::vector<Cluster> clusterize(const std::vector<ClusterVertex>& vertices, const std::vector<uint32_t>& indices, const uint32_t clusterTriangles)
		{
			TC_ASSERT(!indices.empty());

			const size_t maxVertices = meshletVertexLimit(clusterTriangles);
			const size_t maxTriangles = clusterTriangles;

			const size_t maxMeshlets = meshopt_buildMeshletsBound(indices.size(), maxVertices, maxTriangles);

			std::vector<meshopt_Meshlet> meshlets(maxMeshlets);
			std::vector<uint32_t> meshletVertices(maxMeshlets * maxVertices);
			std::vector<unsigned char> meshletTriangles(maxMeshlets * maxTriangles * INDICES_PER_TRIANGLE);

			const size_t meshletCount = meshopt_buildMeshlets(meshlets.data(), meshletVertices.data(), meshletTriangles.data(), indices.data(), indices.size(), positionsOf(vertices), vertices.size(), sizeof(ClusterVertex), maxVertices, maxTriangles, 0.f);
			meshlets.resize(meshletCount);

			std::vector<Cluster> clusters(meshletCount);
			for (size_t i = 0; i < meshletCount; ++i)
			{
				const meshopt_Meshlet& meshlet = meshlets[i];

				meshopt_optimizeMeshlet(&meshletVertices[meshlet.vertex_offset], &meshletTriangles[meshlet.triangle_offset], meshlet.triangle_count, meshlet.vertex_count);

				clusters[i].indices.resize(static_cast<size_t>(meshlet.triangle_count) * INDICES_PER_TRIANGLE);
				for (size_t j = 0; j < clusters[i].indices.size(); ++j)
				{
					clusters[i].indices[j] = meshletVertices[meshlet.vertex_offset + meshletTriangles[meshlet.triangle_offset + j]];
				}

				clusters[i].parent.error = FLT_MAX;
			}

			return clusters;
		}

		std::vector<ClusterIdList> partition(const ClusterIdList& pending)
		{
			std::vector<ClusterIdList> result;
			if (!pending.empty())
			{
				result.push_back(pending);
			}
			return result;
		}

		void lockBoundary(std::vector<unsigned char>& locks, const std::vector<ClusterIdList>& groups, const std::vector<Cluster>& clusters, const std::vector<uint32_t>& remap)
		{
			std::vector<int> groupmap(locks.size(), -1);

			for (size_t i = 0; i < groups.size(); ++i)
			{
				const int groupId = static_cast<int>(i);
				for (const size_t clusterId : groups[i])
				{
					for (const uint32_t v : clusters[clusterId].indices)
					{
						const uint32_t r = remap[v];
						TC_ASSERT(r < groupmap.size());
						if (groupmap[r] == -1 || groupmap[r] == groupId)
						{
							groupmap[r] = groupId;
						}
						else
						{
							groupmap[r] = -2;
						}
					}
				}
			}

			for (size_t i = 0; i < locks.size(); ++i)
			{
				const uint32_t r = remap[i];
				TC_ASSERT(r < groupmap.size());
				locks[i] = static_cast<unsigned char>(groupmap[r] == -2 ? 1 : 0);
			}
		}

		std::vector<uint32_t> simplifyGroup(const std::vector<ClusterVertex>& vertices, const std::vector<uint32_t>& indices, const std::vector<unsigned char>& locks, const size_t targetCount, float& error)
		{
			if (targetCount > indices.size())
			{
				return indices;
			}

			std::vector<uint32_t> lod(indices.size());
			const unsigned int options = static_cast<unsigned int>(meshopt_SimplifySparse) | static_cast<unsigned int>(meshopt_SimplifyErrorAbsolute);
			const float normalWeights[3] = { 0.5f, 0.5f, 0.5f };
			const size_t simplifiedCount = meshopt_simplifyWithAttributes(lod.data(), indices.data(), indices.size(), positionsOf(vertices), vertices.size(), sizeof(ClusterVertex), normalsOf(vertices), sizeof(ClusterVertex), normalWeights, 3, locks.data(), targetCount, FLT_MAX, options, &error);
			lod.resize(simplifiedCount);
			return lod;
		}

		size_t sumIndexCount(const std::vector<Cluster>& clusters, const ClusterIdList& ids)
		{
			size_t sum = 0;
			for (const size_t clusterId : ids)
			{
				sum += clusters[clusterId].indices.size();
			}
			return sum;
		}

		std::string float3Text(const float (&f)[3])
		{
			return "(" + std::to_string(f[0]) + ", " + std::to_string(f[1]) + ", " + std::to_string(f[2]) + ")";
		}

		std::string vec3Text(const Vec3d& v)
		{
			return std::to_string(v.x) + " " + std::to_string(v.y) + " " + std::to_string(v.z);
		}

		std::string checkClusterGeometry(const std::vector<ClusterVertex>& vertices, const Cluster& cluster, const size_t clusterIndex)
		{
			float mins[3] = { FLT_MAX, FLT_MAX, FLT_MAX };
			float maxs[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };

			for (const uint32_t index : cluster.indices)
			{
				const ClusterVertex& vertex = vertices[index];
				const double dx = static_cast<double>(vertex.px) - static_cast<double>(cluster.self.center[0]);
				const double dy = static_cast<double>(vertex.py) - static_cast<double>(cluster.self.center[1]);
				const double dz = static_cast<double>(vertex.pz) - static_cast<double>(cluster.self.center[2]);
				const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
				const double allowed = static_cast<double>(cluster.self.radius) * SPHERE_RELATIVE_TOLERANCE + SPHERE_ABSOLUTE_TOLERANCE;
				if (!(distance <= allowed))
				{
					return std::format("cluster {} vertex {} lies outside its bounding sphere", clusterIndex, index);
				}

				mins[0] = lesserOf(mins[0], vertex.px);
				mins[1] = lesserOf(mins[1], vertex.py);
				mins[2] = lesserOf(mins[2], vertex.pz);
				maxs[0] = greaterOf(maxs[0], vertex.px);
				maxs[1] = greaterOf(maxs[1], vertex.py);
				maxs[2] = greaterOf(maxs[2], vertex.pz);
			}

			for (size_t axis = 0; axis < 3; ++axis)
			{
				const float expectedCenter = (mins[axis] + maxs[axis]) * 0.5f;
				const float expectedHalfExtent = (maxs[axis] - mins[axis]) * 0.5f;
				if (cluster.box.center[axis] != expectedCenter || cluster.box.halfExtent[axis] != expectedHalfExtent)
				{
					return std::format("cluster {} box does not match its vertices on axis {}", clusterIndex, axis);
				}
			}
			return std::string();
		}

		std::string checkChainStructure(const std::vector<ClusterVertex>& vertices, const LodBuildParams& params, const LodChain& chain)
		{
			if (chain.levels.empty() || chain.levels.size() > params.maxLods)
			{
				return std::format("level count {} is outside 1..{}", chain.levels.size(), params.maxLods);
			}

			const size_t maxClusterIndices = static_cast<size_t>(params.clusterTriangles) * INDICES_PER_TRIANGLE;
			size_t expectedOffset = 0;
			for (size_t level = 0; level < chain.levels.size(); ++level)
			{
				const LodLevel& info = chain.levels[level];
				if (info.clusterOffset != expectedOffset)
				{
					return std::format("level {} offset {} is not contiguous (expected {})", level, info.clusterOffset, expectedOffset);
				}
				if (expectedOffset + info.clusterCount > chain.clusters.size())
				{
					return std::format("level {} runs past the cluster array", level);
				}

				size_t indexSum = 0;
				for (size_t i = expectedOffset; i < expectedOffset + info.clusterCount; ++i)
				{
					const std::vector<uint32_t>& indices = chain.clusters[i].indices;
					if (indices.empty() || indices.size() % INDICES_PER_TRIANGLE != 0 || indices.size() > maxClusterIndices)
					{
						return std::format("cluster {} has an invalid index count {}", i, indices.size());
					}
					if (!indicesInRange(indices, vertices.size()))
					{
						return std::format("cluster {} references a vertex out of range", i);
					}
					indexSum += indices.size();
				}
				if (indexSum != info.indexCount)
				{
					return std::format("level {} index count {} does not match its clusters ({})", level, info.indexCount, indexSum);
				}
				expectedOffset += info.clusterCount;
			}

			if (expectedOffset != chain.clusters.size())
			{
				return std::format("levels cover {} clusters but the chain holds {}", expectedOffset, chain.clusters.size());
			}
			return std::string();
		}

		std::string checkLodZeroAndMonotonicity(const std::vector<ClusterVertex>& vertices, const size_t triangleCount, const LodChain& chain)
		{
			const LodLevel& lodZero = chain.levels.front();
			if (lodZero.indexCount != triangleCount * INDICES_PER_TRIANGLE)
			{
				return std::format("LOD 0 holds {} indices but the mesh has {} triangles", lodZero.indexCount, triangleCount);
			}

			std::vector<uint8_t> referenced(vertices.size(), 0);
			for (size_t i = lodZero.clusterOffset; i < static_cast<size_t>(lodZero.clusterOffset) + lodZero.clusterCount; ++i)
			{
				for (const uint32_t index : chain.clusters[i].indices)
				{
					referenced[index] = 1;
				}
			}
			if (!std::ranges::all_of(referenced, [](const uint8_t flag) { return flag != 0; }))
			{
				return "LOD 0 does not reference every vertex";
			}

			for (size_t level = 1; level < chain.levels.size(); ++level)
			{
				if (chain.levels[level].indexCount > chain.levels[level - 1].indexCount)
				{
					return std::format("level {} has more indices than level {}", level, level - 1);
				}
			}
			return std::string();
		}
	}

	bool validateLodBuildParams(const LodBuildParams& params, std::string& error)
	{
		error.clear();

		if (params.clusterTriangles < MIN_CLUSTER_TRIANGLES || params.clusterTriangles > MAX_CLUSTER_TRIANGLES)
		{
			error = std::format("cluster triangle count {} must be from {} to {}", params.clusterTriangles, MIN_CLUSTER_TRIANGLES, MAX_CLUSTER_TRIANGLES);
			return false;
		}
		if (params.clusterTriangles % CLUSTER_TRIANGLE_MULTIPLE != 0)
		{
			error = std::format("cluster triangle count {} must be a multiple of {}", params.clusterTriangles, CLUSTER_TRIANGLE_MULTIPLE);
			return false;
		}
		if (params.maxLods < 1 || params.maxLods > MAX_LOD_COUNT)
		{
			error = std::format("LOD count {} must be from 1 to {}", params.maxLods, MAX_LOD_COUNT);
			return false;
		}
		return true;
	}

	uint32_t meshletVertexLimit(const uint32_t clusterTriangles)
	{
		const uint64_t threeVerticesPerTriangle = static_cast<uint64_t>(clusterTriangles) * INDICES_PER_TRIANGLE;
		return static_cast<uint32_t>((std::min)(threeVerticesPerTriangle, static_cast<uint64_t>(MESHLET_VERTEX_LIMIT)));
	}

	std::vector<ClusterVertex> toClusterVertices(const PreparedMesh& mesh)
	{
		const bool sizesMatch = mesh.positions.size() == mesh.normals.size();
		TC_CONDITION(sizesMatch, "[Baker] toClusterVertices received mismatched position and normal counts");
		if (!sizesMatch)
		{
			return std::vector<ClusterVertex>();
		}

		std::vector<ClusterVertex> vertices(mesh.positions.size());
		for (size_t i = 0; i < vertices.size(); ++i)
		{
			vertices[i].px = static_cast<float>(mesh.positions[i].x);
			vertices[i].py = static_cast<float>(mesh.positions[i].y);
			vertices[i].pz = static_cast<float>(mesh.positions[i].z);
			vertices[i].nx = static_cast<float>(mesh.normals[i].x);
			vertices[i].ny = static_cast<float>(mesh.normals[i].y);
			vertices[i].nz = static_cast<float>(mesh.normals[i].z);
		}
		return vertices;
	}

	std::vector<uint32_t> flattenTriangles(const std::vector<Triangle>& triangles)
	{
		std::vector<uint32_t> indices;
		indices.reserve(triangles.size() * INDICES_PER_TRIANGLE);
		for (const Triangle& triangle : triangles)
		{
			indices.push_back(triangle.i0);
			indices.push_back(triangle.i1);
			indices.push_back(triangle.i2);
		}
		return indices;
	}

	bool buildLodChain(const std::vector<ClusterVertex>& vertices, const std::vector<uint32_t>& indices, const LodBuildParams& params, LodChain& out, std::string& error)
	{
		out = LodChain{};
		error.clear();

		if (!validateLodBuildParams(params, error))
		{
			return false;
		}
		if (vertices.empty())
		{
			error = "mesh has no vertices";
			return false;
		}
		if (indices.empty())
		{
			error = "mesh has no indices";
			return false;
		}
		if (indices.size() % INDICES_PER_TRIANGLE != 0)
		{
			error = std::format("index count {} is not a multiple of 3", indices.size());
			return false;
		}
		if (!indicesInRange(indices, vertices.size()))
		{
			error = std::format("an index is out of range (vertex count {})", vertices.size());
			return false;
		}
		size_t firstUnreferenced = 0;
		if (!allVerticesReferenced(indices, vertices.size(), firstUnreferenced))
		{
			error = std::format("vertex {} is not referenced by any triangle (compact the mesh first)", firstUnreferenced);
			return false;
		}

		LodChain chain;
		chain.clusters = clusterize(vertices, indices, params.clusterTriangles);
		for (Cluster& cluster : chain.clusters)
		{
			cluster.self = clusterBounds(vertices, cluster.indices, 0.f);
		}

		ClusterIdList pending(chain.clusters.size());
		std::iota(pending.begin(), pending.end(), static_cast<size_t>(0));

		std::vector<unsigned char> locks(vertices.size());

		std::vector<uint32_t> remap(vertices.size());
		const meshopt_Stream positionStream = { positionsOf(vertices), sizeof(float) * 3, sizeof(ClusterVertex) };
		const size_t uniquePositions = meshopt_generateVertexRemapMulti(remap.data(), indices.data(), indices.size(), vertices.size(), &positionStream, 1);
		TC_ASSERT(uniquePositions <= vertices.size());

		chain.levels.push_back(LodLevel{ static_cast<uint32_t>(chain.clusters.size()), static_cast<uint32_t>(sumIndexCount(chain.clusters, pending)), 0 });
		uint32_t clusterOffset = static_cast<uint32_t>(chain.clusters.size());

		while (pending.size() > 1)
		{
			if (chain.levels.size() >= params.maxLods)
			{
				break;
			}

			const std::vector<ClusterIdList> groups = partition(pending);
			pending.clear();

			ClusterIdList retry;

			size_t triangles = 0;
			size_t stuckTriangles = 0;

			lockBoundary(locks, groups, chain.clusters, remap);

			for (const ClusterIdList& group : groups)
			{
				if (group.empty())
				{
					continue;
				}

				if (group.size() == 1)
				{
					stuckTriangles += chain.clusters[group[0]].indices.size() / INDICES_PER_TRIANGLE;
					retry.push_back(group[0]);
					continue;
				}

				std::vector<uint32_t> merged;
				for (const size_t clusterId : group)
				{
					const std::vector<uint32_t>& clusterIndices = chain.clusters[clusterId].indices;
					merged.insert(merged.end(), clusterIndices.begin(), clusterIndices.end());
				}

				const size_t targetSize = ((group.size() + 1) / 2) * params.clusterTriangles * INDICES_PER_TRIANGLE;
				float simplifyError = 0.f;
				const std::vector<uint32_t> simplified = simplifyGroup(vertices, merged, locks, targetSize, simplifyError);
				const size_t clusterIndexStride = static_cast<size_t>(params.clusterTriangles) * INDICES_PER_TRIANGLE;
				const bool overThreshold = static_cast<float>(simplified.size()) > static_cast<float>(merged.size()) * SIMPLIFY_STUCK_RATIO
					|| simplified.size() / clusterIndexStride >= merged.size() / clusterIndexStride;
				if (simplified.empty() || overThreshold)
				{
					stuckTriangles += merged.size() / INDICES_PER_TRIANGLE;
					retry.insert(retry.end(), group.begin(), group.end());
					continue;
				}

				SphereBounds groupBounds = mergeBounds(chain.clusters, group);
				groupBounds.error += simplifyError;

				std::vector<Cluster> split = clusterize(vertices, simplified, params.clusterTriangles);

				for (const size_t clusterId : group)
				{
					TC_ASSERT(chain.clusters[clusterId].parent.error == FLT_MAX);
					chain.clusters[clusterId].parent = groupBounds;
				}

				for (Cluster& piece : split)
				{
					piece.self = clusterBounds(vertices, piece.indices, 0.f);
					triangles += piece.indices.size() / INDICES_PER_TRIANGLE;
					chain.clusters.push_back(std::move(piece));
					pending.push_back(chain.clusters.size() - 1);
				}
			}

			if (pending.empty())
			{
				break;
			}

			const uint32_t levelClusterCount = static_cast<uint32_t>(pending.size());
			chain.levels.push_back(LodLevel{ levelClusterCount, static_cast<uint32_t>(sumIndexCount(chain.clusters, pending)), clusterOffset });
			clusterOffset += levelClusterCount;

			if (triangles < stuckTriangles / 3)
			{
				break;
			}

			pending.insert(pending.end(), retry.begin(), retry.end());
		}

		size_t clusterCountSum = 0;
		bool offsetsContiguous = true;
		for (const LodLevel& level : chain.levels)
		{
			offsetsContiguous = offsetsContiguous && level.clusterOffset == clusterCountSum;
			clusterCountSum += level.clusterCount;
		}
		TC_ASSERT(offsetsContiguous);
		TC_ASSERT(clusterCountSum == chain.clusters.size());
		TC_ASSERT(!chain.levels.empty() && chain.levels.size() <= params.maxLods);

		out = std::move(chain);
		return true;
	}

	void computeClusterBoxes(const std::vector<ClusterVertex>& vertices, LodChain& chain)
	{
		for (Cluster& cluster : chain.clusters)
		{
			cluster.box = triangleBox(vertices, cluster.indices);
		}
	}

	namespace
	{
		static_assert(sizeof(DagSphere) == 4 * sizeof(float));

		constexpr unsigned int DAG_SIMPLIFY_OPTIONS = static_cast<unsigned int>(meshopt_SimplifySparse) | static_cast<unsigned int>(meshopt_SimplifyErrorAbsolute) | static_cast<unsigned int>(meshopt_SimplifyErrorClamped);
		constexpr uint32_t NO_PARTITION_OWNER = UINT32_MAX;
		constexpr uint32_t SHARED_PARTITION_OWNER = UINT32_MAX - 1;

		struct DagWork
		{
			std::vector<uint32_t> indices;
			DagSphere sphere;
			float error = 0.f;
			int64_t lod0Cluster = -1;
			uint32_t childGroup = 0;
		};

		using PartitionBuckets = std::vector<std::vector<size_t>>;

		DagSphere toDagSphere(const meshopt_Bounds& bounds)
		{
			DagSphere result;
			result.center[0] = bounds.center[0];
			result.center[1] = bounds.center[1];
			result.center[2] = bounds.center[2];
			result.radius = bounds.radius;
			return result;
		}

		DagSphere ownBounds(const std::vector<ClusterVertex>& vertices, const std::vector<uint32_t>& indices)
		{
			return toDagSphere(meshopt_computeClusterBounds(indices.data(), indices.size(), positionsOf(vertices), vertices.size(), sizeof(ClusterVertex)));
		}

		DagSphere memberBounds(const std::vector<DagWork>& members)
		{
			TC_ASSERT(!members.empty());

			std::vector<DagSphere> spheres;
			spheres.reserve(members.size());
			for (const DagWork& member : members)
			{
				spheres.push_back(member.sphere);
			}
			return toDagSphere(meshopt_computeSphereBounds(spheres.front().center, spheres.size(), sizeof(DagSphere), &spheres.front().radius, sizeof(DagSphere)));
		}

		std::string checkDagSeed(const std::vector<ClusterVertex>& vertices, const LodChain& chain, const LodBuildParams& params)
		{
			std::string paramError;
			if (!validateLodBuildParams(params, paramError))
			{
				return paramError;
			}
			if (vertices.empty())
			{
				return "mesh has no vertices";
			}
			if (chain.levels.empty())
			{
				return "LOD chain has no levels";
			}

			const LodLevel& lodZero = chain.levels.front();
			if (lodZero.clusterOffset != 0)
			{
				return std::format("LOD 0 offset {} is not 0", lodZero.clusterOffset);
			}
			if (lodZero.clusterCount == 0)
			{
				return "LOD 0 has no clusters";
			}
			if (lodZero.clusterCount > chain.clusters.size())
			{
				return std::format("LOD 0 cluster count {} exceeds the cluster array ({})", lodZero.clusterCount, chain.clusters.size());
			}

			for (size_t i = 0; i < lodZero.clusterCount; ++i)
			{
				const std::vector<uint32_t>& indices = chain.clusters[i].indices;
				if (indices.empty() || indices.size() % INDICES_PER_TRIANGLE != 0 || !indicesInRange(indices, vertices.size()))
				{
					return std::format("LOD 0 cluster {} has invalid indices", i);
				}
			}
			return std::string();
		}

		std::vector<DagWork> seedWork(const std::vector<ClusterVertex>& vertices, const LodChain& chain)
		{
			const size_t leafCount = chain.levels.front().clusterCount;
			std::vector<DagWork> work(leafCount);
			for (size_t i = 0; i < leafCount; ++i)
			{
				work[i].indices = chain.clusters[i].indices;
				work[i].sphere = ownBounds(vertices, work[i].indices);
				work[i].error = 0.f;
				work[i].lod0Cluster = static_cast<int64_t>(i);
			}
			return work;
		}

		size_t emitGroup(ClusterDag& dag, const std::vector<ClusterVertex>& vertices, const uint32_t level, const DagSphere& bounds, const float error, const std::vector<DagWork>& members)
		{
			const size_t groupId = dag.groups.size();

			DagGroup group;
			group.level = level;
			group.bounds = bounds;
			group.error = error;
			group.clusterCount = static_cast<uint32_t>(members.size());

			if (level == 0)
			{
				group.clusterOffset = static_cast<uint32_t>(dag.leaves.size());
				for (const DagWork& member : members)
				{
					TC_ASSERT(member.lod0Cluster >= 0);
					dag.leaves.push_back(DagLeaf{ static_cast<uint32_t>(groupId), static_cast<uint32_t>(member.lod0Cluster) });
				}
			}
			else
			{
				group.clusterOffset = static_cast<uint32_t>(dag.clusters.size());
				for (const DagWork& member : members)
				{
					DagCluster cluster;
					cluster.indices = member.indices;
					cluster.group = static_cast<uint32_t>(groupId);
					cluster.childGroup = member.childGroup;
					cluster.bounds = ownBounds(vertices, cluster.indices);
					cluster.box = triangleBox(vertices, cluster.indices);
					dag.clusters.push_back(std::move(cluster));
				}
			}

			dag.groups.push_back(group);
			return groupId;
		}

		bool partitionPending(const std::vector<ClusterVertex>& vertices, const std::vector<uint32_t>& remap, const std::vector<DagWork>& pending, PartitionBuckets& buckets, std::string& error)
		{
			if (pending.size() <= DAG_PARTITION_SIZE)
			{
				buckets.assign(1, std::vector<size_t>(pending.size()));
				std::iota(buckets.front().begin(), buckets.front().end(), static_cast<size_t>(0));
				return true;
			}

			std::vector<uint32_t> remappedIndices;
			std::vector<unsigned int> counts;
			counts.reserve(pending.size());
			for (const DagWork& item : pending)
			{
				counts.push_back(static_cast<unsigned int>(item.indices.size()));
				for (const uint32_t index : item.indices)
				{
					remappedIndices.push_back(remap[index]);
				}
			}

			std::vector<unsigned int> partitionOf(pending.size());
			const size_t partitionCount = meshopt_partitionClusters(partitionOf.data(), remappedIndices.data(), remappedIndices.size(), counts.data(), counts.size(), positionsOf(vertices), vertices.size(), sizeof(ClusterVertex), DAG_PARTITION_SIZE);

			buckets.assign(partitionCount, std::vector<size_t>());
			for (size_t i = 0; i < partitionOf.size(); ++i)
			{
				if (partitionOf[i] >= partitionCount)
				{
					error = std::format("cluster partition id {} is out of range (partition count {})", partitionOf[i], partitionCount);
					return false;
				}
				buckets[partitionOf[i]].push_back(i);
			}
			return true;
		}

		void lockSharedBorders(std::vector<unsigned char>& locks, const std::vector<uint32_t>& remap, const PartitionBuckets& buckets, const std::vector<DagWork>& pending)
		{
			std::vector<uint32_t> owner(locks.size(), NO_PARTITION_OWNER);
			for (size_t partitionId = 0; partitionId < buckets.size(); ++partitionId)
			{
				for (const size_t member : buckets[partitionId])
				{
					for (const uint32_t index : pending[member].indices)
					{
						const uint32_t position = remap[index];
						TC_ASSERT(position < owner.size());
						if (owner[position] == NO_PARTITION_OWNER)
						{
							owner[position] = static_cast<uint32_t>(partitionId);
						}
						else if (owner[position] != static_cast<uint32_t>(partitionId))
						{
							owner[position] = SHARED_PARTITION_OWNER;
						}
					}
				}
			}

			for (size_t i = 0; i < locks.size(); ++i)
			{
				locks[i] = static_cast<unsigned char>(owner[remap[i]] == SHARED_PARTITION_OWNER ? 1 : 0);
			}
		}

		bool buildNextLevel(const std::vector<ClusterVertex>& vertices, const std::vector<uint32_t>& remap, const std::vector<DagWork>& pending, const uint32_t level, const uint32_t clusterTriangles, ClusterDag& dag, std::vector<unsigned char>& locks, std::vector<DagWork>& next, std::string& error)
		{
			PartitionBuckets buckets;
			if (!partitionPending(vertices, remap, pending, buckets, error))
			{
				return false;
			}
			lockSharedBorders(locks, remap, buckets, pending);

			for (const std::vector<size_t>& bucket : buckets)
			{
				if (bucket.empty())
				{
					continue;
				}
				if (dag.groups.size() >= UINT32_MAX)
				{
					error = "cluster DAG group count overflows 32 bits";
					return false;
				}

				std::vector<DagWork> members;
				std::vector<uint32_t> merged;
				float groupError = 0.f;
				for (const size_t id : bucket)
				{
					members.push_back(pending[id]);
					merged.insert(merged.end(), pending[id].indices.begin(), pending[id].indices.end());
					groupError = greaterOf(groupError, pending[id].error);
				}

				const DagSphere groupBounds = memberBounds(members);
				const size_t mergedTriangles = merged.size() / INDICES_PER_TRIANGLE;
				const size_t targetCount = static_cast<size_t>(static_cast<float>(mergedTriangles) * DAG_SIMPLIFY_RATIO) * INDICES_PER_TRIANGLE;

				std::vector<uint32_t> lod(merged.size());
				float simplifyError = 0.f;
				const float normalWeights[3] = { 0.5f, 0.5f, 0.5f };
				const size_t lodCount = meshopt_simplifyWithAttributes(lod.data(), merged.data(), merged.size(), positionsOf(vertices), vertices.size(), sizeof(ClusterVertex), normalsOf(vertices), sizeof(ClusterVertex), normalWeights, 3, locks.data(), targetCount, FLT_MAX, DAG_SIMPLIFY_OPTIONS, &simplifyError);
				lod.resize(lodCount);

				const bool stuck = lod.empty() || static_cast<float>(lod.size()) > static_cast<float>(merged.size()) * SIMPLIFY_STUCK_RATIO;
				if (stuck)
				{
					emitGroup(dag, vertices, level, groupBounds, FLT_MAX, members);
					continue;
				}

				groupError = greaterOf(groupError, simplifyError);
				std::vector<Cluster> pieces = clusterize(vertices, lod, clusterTriangles);
				if (pieces.empty())
				{
					error = "re-splitting a simplified cluster group produced no clusters";
					return false;
				}

				const size_t groupId = emitGroup(dag, vertices, level, groupBounds, groupError, members);
				for (Cluster& piece : pieces)
				{
					DagWork work;
					work.indices = std::move(piece.indices);
					work.sphere = groupBounds;
					work.error = groupError;
					work.lod0Cluster = -1;
					work.childGroup = static_cast<uint32_t>(groupId);
					next.push_back(std::move(work));
				}
			}
			return true;
		}

		bool insideSphere(const ClusterVertex& vertex, const DagSphere& sphere)
		{
			const double dx = static_cast<double>(vertex.px) - static_cast<double>(sphere.center[0]);
			const double dy = static_cast<double>(vertex.py) - static_cast<double>(sphere.center[1]);
			const double dz = static_cast<double>(vertex.pz) - static_cast<double>(sphere.center[2]);
			const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
			return distance <= static_cast<double>(sphere.radius) * SPHERE_RELATIVE_TOLERANCE + SPHERE_ABSOLUTE_TOLERANCE;
		}

		bool sphereEncloses(const DagSphere& outer, const DagSphere& inner)
		{
			const double dx = static_cast<double>(inner.center[0]) - static_cast<double>(outer.center[0]);
			const double dy = static_cast<double>(inner.center[1]) - static_cast<double>(outer.center[1]);
			const double dz = static_cast<double>(inner.center[2]) - static_cast<double>(outer.center[2]);
			const double reach = std::sqrt(dx * dx + dy * dy + dz * dz) + static_cast<double>(inner.radius);
			return reach <= static_cast<double>(outer.radius) * SPHERE_RELATIVE_TOLERANCE + SPHERE_ABSOLUTE_TOLERANCE;
		}

		bool isTerminalError(const float error)
		{
			return error == FLT_MAX;
		}

		std::vector<const std::vector<uint32_t>*> memberIndexLists(const ClusterDag& dag, const LodChain& chain, const DagGroup& group)
		{
			std::vector<const std::vector<uint32_t>*> lists;
			lists.reserve(group.clusterCount);
			for (size_t k = 0; k < group.clusterCount; ++k)
			{
				const size_t record = static_cast<size_t>(group.clusterOffset) + k;
				if (group.level == 0)
				{
					lists.push_back(&chain.clusters[dag.leaves[record].lod0Cluster].indices);
				}
				else
				{
					lists.push_back(&dag.clusters[record].indices);
				}
			}
			return lists;
		}

		std::string checkDagLeaves(const LodChain& chain, const ClusterDag& dag)
		{
			const size_t lodZeroCount = chain.levels.front().clusterCount;
			if (lodZeroCount > chain.clusters.size())
			{
				return std::format("LOD 0 cluster count {} exceeds the cluster array", lodZeroCount);
			}
			if (dag.leaves.size() != lodZeroCount)
			{
				return std::format("leaf count {} does not match LOD 0 cluster count {}", dag.leaves.size(), lodZeroCount);
			}

			std::vector<uint8_t> seen(lodZeroCount, 0);
			for (size_t i = 0; i < dag.leaves.size(); ++i)
			{
				const DagLeaf& leaf = dag.leaves[i];
				if (leaf.lod0Cluster >= lodZeroCount)
				{
					return std::format("leaf {} references LOD 0 cluster {} out of range", i, leaf.lod0Cluster);
				}
				if (seen[leaf.lod0Cluster] != 0)
				{
					return std::format("LOD 0 cluster {} is referenced by more than one leaf", leaf.lod0Cluster);
				}
				seen[leaf.lod0Cluster] = 1;
				if (leaf.group >= dag.groups.size())
				{
					return std::format("leaf {} group {} is out of range", i, leaf.group);
				}
			}
			return std::string();
		}

		std::string checkDagStructure(const std::vector<ClusterVertex>& vertices, const LodChain& chain, const LodBuildParams& params, const ClusterDag& dag)
		{
			if (dag.groups.empty())
			{
				return "no groups";
			}
			if (chain.levels.empty())
			{
				return "LOD chain has no levels";
			}

			std::string violation = checkDagLeaves(chain, dag);
			if (!violation.empty())
			{
				return violation;
			}

			for (size_t i = 0; i < chain.levels.front().clusterCount; ++i)
			{
				const std::vector<uint32_t>& lodZeroIndices = chain.clusters[i].indices;
				if (lodZeroIndices.empty() || lodZeroIndices.size() % INDICES_PER_TRIANGLE != 0 || !indicesInRange(lodZeroIndices, vertices.size()))
				{
					return std::format("LOD 0 cluster {} has invalid indices", i);
				}
			}

			const size_t maxClusterIndices = static_cast<size_t>(params.clusterTriangles) * INDICES_PER_TRIANGLE;
			for (size_t i = 0; i < dag.clusters.size(); ++i)
			{
				const DagCluster& cluster = dag.clusters[i];
				const std::vector<uint32_t>& indices = cluster.indices;
				if (indices.empty() || indices.size() % INDICES_PER_TRIANGLE != 0 || indices.size() > maxClusterIndices)
				{
					return std::format("cluster {} has an invalid index count {}", i, indices.size());
				}
				if (!indicesInRange(indices, vertices.size()))
				{
					return std::format("cluster {} references a vertex out of range", i);
				}

				std::vector<uint32_t> unique = indices;
				std::ranges::sort(unique);
				const size_t uniqueCount = static_cast<size_t>(std::ranges::unique(unique).begin() - unique.begin());
				if (uniqueCount > meshletVertexLimit(params.clusterTriangles))
				{
					return std::format("cluster {} uses {} vertices (limit {})", i, uniqueCount, meshletVertexLimit(params.clusterTriangles));
				}
				if (cluster.group >= dag.groups.size() || cluster.childGroup >= dag.groups.size())
				{
					return std::format("cluster {} group {} or childGroup {} is out of range", i, cluster.group, cluster.childGroup);
				}
			}
			return std::string();
		}

		template <typename Record>
		std::string checkGroupRange(const std::vector<Record>& records, const DagGroup& group, const size_t groupId, size_t& cursor)
		{
			if (group.clusterCount < 1)
			{
				return std::format("group {} is empty", groupId);
			}
			if (group.clusterOffset != cursor)
			{
				return std::format("group {} offset {} is not contiguous (expected {})", groupId, group.clusterOffset, cursor);
			}
			if (static_cast<size_t>(group.clusterOffset) + group.clusterCount > records.size())
			{
				return std::format("group {} range runs past its record list", groupId);
			}
			for (size_t i = cursor; i < cursor + group.clusterCount; ++i)
			{
				if (records[i].group != groupId)
				{
					return std::format("record {} of group {} belongs to group {}", i, groupId, records[i].group);
				}
			}
			cursor += group.clusterCount;
			return std::string();
		}

		std::string checkDagRanges(const ClusterDag& dag)
		{
			size_t leafCursor = 0;
			size_t clusterCursor = 0;
			for (size_t g = 0; g < dag.groups.size(); ++g)
			{
				const DagGroup& group = dag.groups[g];
				const std::string violation = group.level == 0 ? checkGroupRange(dag.leaves, group, g, leafCursor) : checkGroupRange(dag.clusters, group, g, clusterCursor);
				if (!violation.empty())
				{
					return violation;
				}
			}
			if (leafCursor != dag.leaves.size() || clusterCursor != dag.clusters.size())
			{
				return "group ranges do not tile the leaf and cluster lists";
			}
			return std::string();
		}

		std::string checkDagLevels(const ClusterDag& dag)
		{
			if (dag.groups.front().level != 0)
			{
				return "first group is not at level 0";
			}
			for (size_t g = 1; g < dag.groups.size(); ++g)
			{
				const uint32_t previous = dag.groups[g - 1].level;
				const uint32_t current = dag.groups[g].level;
				if (current < previous || current > previous + 1)
				{
					return std::format("group {} level {} does not follow level {}", g, current, previous);
				}
			}
			for (size_t i = 0; i < dag.clusters.size(); ++i)
			{
				const DagCluster& cluster = dag.clusters[i];
				if (cluster.childGroup >= cluster.group)
				{
					return std::format("cluster {} childGroup {} is not before group {}", i, cluster.childGroup, cluster.group);
				}
				if (dag.groups[cluster.group].level != dag.groups[cluster.childGroup].level + 1)
				{
					return std::format("cluster {} group level {} is not childGroup level {} + 1", i, dag.groups[cluster.group].level, dag.groups[cluster.childGroup].level);
				}
			}
			return std::string();
		}

		std::string checkDagErrors(const ClusterDag& dag)
		{
			for (size_t g = 0; g < dag.groups.size(); ++g)
			{
				const float error = dag.groups[g].error;
				if (!(error >= 0.f) || error > FLT_MAX)
				{
					return std::format("group {} has an invalid error {}", g, error);
				}
			}

			std::vector<uint8_t> hasChildren(dag.groups.size(), 0);
			for (size_t i = 0; i < dag.clusters.size(); ++i)
			{
				const DagCluster& cluster = dag.clusters[i];
				const float childError = dag.groups[cluster.childGroup].error;
				const float parentError = dag.groups[cluster.group].error;
				if (isTerminalError(childError))
				{
					return std::format("cluster {} childGroup {} is terminal", i, cluster.childGroup);
				}
				if (childError > parentError)
				{
					return std::format("cluster {} error(childGroup {})={} > error(group {})={}", i, cluster.childGroup, childError, cluster.group, parentError);
				}
				hasChildren[cluster.childGroup] = 1;
			}

			for (size_t g = 0; g < dag.groups.size(); ++g)
			{
				if (!isTerminalError(dag.groups[g].error) && hasChildren[g] == 0)
				{
					return std::format("group {} has a finite error but produced no clusters", g);
				}
			}
			return std::string();
		}

		std::string checkDagBounds(const std::vector<ClusterVertex>& vertices, const LodChain& chain, const ClusterDag& dag)
		{
			for (size_t g = 0; g < dag.groups.size(); ++g)
			{
				const DagGroup& group = dag.groups[g];
				for (const std::vector<uint32_t>* indices : memberIndexLists(dag, chain, group))
				{
					for (const uint32_t index : *indices)
					{
						if (!insideSphere(vertices[index], group.bounds))
						{
							return std::format("group {} member vertex {} lies outside the group sphere", g, index);
						}
					}
				}
			}

			for (const DagCluster& cluster : dag.clusters)
			{
				if (!sphereEncloses(dag.groups[cluster.group].bounds, dag.groups[cluster.childGroup].bounds))
				{
					return std::format("group {} sphere does not enclose childGroup {} sphere", cluster.group, cluster.childGroup);
				}
			}

			for (size_t i = 0; i < dag.clusters.size(); ++i)
			{
				const DagCluster& cluster = dag.clusters[i];
				for (const uint32_t index : cluster.indices)
				{
					if (!insideSphere(vertices[index], cluster.bounds))
					{
						return std::format("cluster {} vertex {} lies outside its bounding sphere", i, index);
					}
				}

				const BoxBounds expected = triangleBox(vertices, cluster.indices);
				for (size_t axis = 0; axis < 3; ++axis)
				{
					if (cluster.box.center[axis] != expected.center[axis] || cluster.box.halfExtent[axis] != expected.halfExtent[axis])
					{
						return std::format("cluster {} box does not match its vertices on axis {}", i, axis);
					}
				}
			}
			return std::string();
		}

		std::string checkDagLevelBorders(const std::vector<uint32_t>& remap, const LodChain& chain, const ClusterDag& dag, const std::vector<std::vector<uint32_t>>& childPositions, const std::vector<size_t>& levelGroups)
		{
			constexpr int64_t NO_GROUP = -1;
			std::vector<int64_t> owner(remap.size(), NO_GROUP);
			std::vector<uint8_t> shared(remap.size(), 0);

			for (const size_t g : levelGroups)
			{
				for (const std::vector<uint32_t>* indices : memberIndexLists(dag, chain, dag.groups[g]))
				{
					for (const uint32_t index : *indices)
					{
						const uint32_t position = remap[index];
						if (owner[position] == NO_GROUP)
						{
							owner[position] = static_cast<int64_t>(g);
						}
						else if (owner[position] != static_cast<int64_t>(g))
						{
							shared[position] = 1;
						}
					}
				}
			}

			for (const size_t g : levelGroups)
			{
				if (isTerminalError(dag.groups[g].error))
				{
					continue;
				}
				for (const std::vector<uint32_t>* indices : memberIndexLists(dag, chain, dag.groups[g]))
				{
					for (const uint32_t index : *indices)
					{
						const uint32_t position = remap[index];
						if (shared[position] != 0 && !std::ranges::binary_search(childPositions[g], position))
						{
							return std::format("group {} drops locked border position {}", g, position);
						}
					}
				}
			}
			return std::string();
		}

		std::string checkDagCracks(const std::vector<ClusterVertex>& vertices, const LodChain& chain, const ClusterDag& dag)
		{
			std::vector<uint32_t> remap(vertices.size());
			meshopt_generatePositionRemap(remap.data(), positionsOf(vertices), vertices.size(), sizeof(ClusterVertex));

			std::vector<std::vector<uint32_t>> childPositions(dag.groups.size());
			for (const DagCluster& cluster : dag.clusters)
			{
				for (const uint32_t index : cluster.indices)
				{
					childPositions[cluster.childGroup].push_back(remap[index]);
				}
			}
			for (std::vector<uint32_t>& positions : childPositions)
			{
				std::ranges::sort(positions);
				positions.erase(std::ranges::unique(positions).begin(), positions.end());
			}

			std::vector<std::vector<size_t>> groupsByLevel(dagLevelCount(dag));
			for (size_t g = 0; g < dag.groups.size(); ++g)
			{
				groupsByLevel[dag.groups[g].level].push_back(g);
			}

			for (const std::vector<size_t>& levelGroups : groupsByLevel)
			{
				const std::string violation = checkDagLevelBorders(remap, chain, dag, childPositions, levelGroups);
				if (!violation.empty())
				{
					return violation;
				}
			}
			return std::string();
		}

		std::string checkBvhNodeShape(const ClusterDag& dag, const size_t index, const size_t levelCount)
		{
			const DagBvhNode& node = dag.bvh[index];
			if (node.group != DAG_BVH_NO_GROUP)
			{
				if (node.group >= dag.groups.size())
				{
					return std::format("BVH: leaf {} group {} is out of range", index, node.group);
				}
				const DagGroup& group = dag.groups[node.group];
				const bool sameBounds = node.bounds.center[0] == group.bounds.center[0] && node.bounds.center[1] == group.bounds.center[1] && node.bounds.center[2] == group.bounds.center[2] && node.bounds.radius == group.bounds.radius;
				if (!sameBounds || node.error != group.error)
				{
					return std::format("BVH: leaf {} bounds or error differ from group {}", index, node.group);
				}
				return std::string();
			}

			if (node.childCount < 1 || node.childCount > DAG_BVH_NODE_WIDTH)
			{
				return std::format("BVH: node {} child count {} is outside 1..{}", index, node.childCount, DAG_BVH_NODE_WIDTH);
			}
			if (node.childOffset < levelCount || node.childOffset <= index || static_cast<uint64_t>(node.childOffset) + node.childCount > dag.bvh.size())
			{
				return std::format("BVH: node {} child range [{}, +{}) is invalid", index, node.childOffset, node.childCount);
			}
			return std::string();
		}

		std::string checkBvhChildBounds(const ClusterDag& dag, const size_t index)
		{
			const DagBvhNode& node = dag.bvh[index];
			for (uint32_t k = 0; k < node.childCount; ++k)
			{
				const DagBvhNode& child = dag.bvh[static_cast<size_t>(node.childOffset) + k];
				if (node.error < child.error)
				{
					return std::format("BVH: node {} error {} is below child {} error {}", index, node.error, node.childOffset + k, child.error);
				}
				if (!sphereEncloses(node.bounds, child.bounds))
				{
					return std::format("BVH: node {} sphere does not enclose child {}", index, node.childOffset + k);
				}
			}
			return std::string();
		}

		std::string checkBvhTraversal(const ClusterDag& dag, const size_t levelCount)
		{
			std::vector<uint32_t> parentCount(dag.bvh.size(), 0);
			for (const DagBvhNode& node : dag.bvh)
			{
				if (node.group == DAG_BVH_NO_GROUP)
				{
					for (uint32_t k = 0; k < node.childCount; ++k)
					{
						++parentCount[static_cast<size_t>(node.childOffset) + k];
					}
				}
			}
			for (size_t i = 0; i < dag.bvh.size(); ++i)
			{
				const uint32_t expected = i < levelCount ? 0 : 1;
				if (parentCount[i] != expected)
				{
					return std::format("BVH: node {} has {} parents (expected {})", i, parentCount[i], expected);
				}
			}

			std::vector<uint8_t> visited(dag.bvh.size(), 0);
			std::vector<uint8_t> groupSeen(dag.groups.size(), 0);
			size_t visitedCount = 0;
			for (size_t root = 0; root < levelCount; ++root)
			{
				std::vector<std::pair<size_t, size_t>> stack;
				stack.emplace_back(root, 0);
				while (!stack.empty())
				{
					const auto [index, depth] = stack.back();
					stack.pop_back();
					if (visited[index] != 0 || depth > DAG_BVH_MAX_DEPTH)
					{
						return std::format("BVH: node {} is revisited or deeper than {}", index, DAG_BVH_MAX_DEPTH);
					}
					visited[index] = 1;
					++visitedCount;

					const DagBvhNode& node = dag.bvh[index];
					if (node.group != DAG_BVH_NO_GROUP)
					{
						if (groupSeen[node.group] != 0 || dag.groups[node.group].level != root)
						{
							return std::format("BVH: group {} is duplicated or under the wrong level root {}", node.group, root);
						}
						groupSeen[node.group] = 1;
						continue;
					}
					for (uint32_t k = 0; k < node.childCount; ++k)
					{
						stack.emplace_back(static_cast<size_t>(node.childOffset) + k, depth + 1);
					}
				}
			}

			if (visitedCount != dag.bvh.size())
			{
				return std::format("BVH: {} of {} nodes are reachable", visitedCount, dag.bvh.size());
			}
			if (!std::ranges::all_of(groupSeen, [](const uint8_t seen) { return seen != 0; }))
			{
				return "BVH: a group is not covered by any leaf";
			}
			return std::string();
		}

		std::string checkDagBvh(const ClusterDag& dag)
		{
			const size_t levelCount = dagLevelCount(dag);
			if (dag.bvh.size() < levelCount || dag.bvh.empty())
			{
				return std::format("BVH: node count {} is below level count {}", dag.bvh.size(), levelCount);
			}

			for (size_t i = 0; i < dag.bvh.size(); ++i)
			{
				const std::string violation = checkBvhNodeShape(dag, i, levelCount);
				if (!violation.empty())
				{
					return violation;
				}
			}
			for (size_t i = 0; i < dag.bvh.size(); ++i)
			{
				if (dag.bvh[i].group == DAG_BVH_NO_GROUP)
				{
					const std::string violation = checkBvhChildBounds(dag, i);
					if (!violation.empty())
					{
						return violation;
					}
				}
			}
			return checkBvhTraversal(dag, levelCount);
		}

		DagBvhNode mergeBvhChildren(const std::vector<DagBvhNode>& nodes, const size_t offset, const size_t count)
		{
			const DagBvhNode& first = nodes[offset];

			DagBvhNode merged;
			merged.bounds = toDagSphere(meshopt_computeSphereBounds(first.bounds.center, count, sizeof(DagBvhNode), &first.bounds.radius, sizeof(DagBvhNode)));
			for (size_t i = 0; i < count; ++i)
			{
				merged.error = greaterOf(merged.error, nodes[offset + i].error);
			}
			merged.group = DAG_BVH_NO_GROUP;
			merged.childOffset = static_cast<uint32_t>(offset);
			merged.childCount = static_cast<uint32_t>(count);
			return merged;
		}

		std::vector<DagBvhNode> orderBvhParentsFirst(const std::vector<DagBvhNode>& built, const size_t levelCount)
		{
			if (levelCount > built.size())
			{
				return {};
			}

			std::vector<DagBvhNode> ordered;
			ordered.reserve(built.size());
			for (size_t root = 0; root < levelCount; ++root)
			{
				ordered.push_back(built[root]);
			}

			for (size_t cursor = 0; cursor < ordered.size(); ++cursor)
			{
				if (ordered[cursor].group != DAG_BVH_NO_GROUP)
				{
					continue;
				}

				const size_t oldOffset = ordered[cursor].childOffset;
				const size_t childCount = ordered[cursor].childCount;
				if (oldOffset + childCount > built.size() || ordered.size() + childCount > built.size())
				{
					return {};
				}

				ordered[cursor].childOffset = static_cast<uint32_t>(ordered.size());
				for (size_t k = 0; k < childCount; ++k)
				{
					ordered.push_back(built[oldOffset + k]);
				}
			}
			return ordered;
		}

		std::string formatBvhSection(const ClusterDag& dag)
		{
			std::string text;
			text += std::format("\nCluster BVH version : {}\n", DAG_BVH_FORMAT_VERSION);
			text += std::format("BVH Infos : {}, {}, {}\n", DAG_BVH_NODE_WIDTH, dagLevelCount(dag), dag.bvh.size());
			text += "nodes : \n";
			for (const DagBvhNode& node : dag.bvh)
			{
				const bool leaf = node.group != DAG_BVH_NO_GROUP;
				text += std::format("{}, {}, {}, ({}, {}, {}), {}, {}\n", leaf ? 1 : 0, leaf ? node.group : node.childOffset, leaf ? 0u : node.childCount, node.bounds.center[0], node.bounds.center[1], node.bounds.center[2], node.bounds.radius, node.error);
			}
			return text;
		}

		std::string formatDagSection(const ClusterDag& dag)
		{
			size_t totalIndices = 0;
			for (const DagCluster& cluster : dag.clusters)
			{
				totalIndices += cluster.indices.size();
			}

			std::string text;
			text += std::format("\nCluster DAG version : {}\n", DAG_FORMAT_VERSION);
			text += std::format("DAG Infos : {}, {}, {}, {}, {}\n", dagLevelCount(dag), dag.groups.size(), dag.leaves.size(), dag.clusters.size(), totalIndices);

			text += "groups : \n";
			for (const DagGroup& group : dag.groups)
			{
				text += std::format("{}, {}, {}, ({}, {}, {}), {}, {}\n", group.level, group.clusterOffset, group.clusterCount, group.bounds.center[0], group.bounds.center[1], group.bounds.center[2], group.bounds.radius, group.error);
			}

			text += "leaf clusters : \n";
			for (const DagLeaf& leaf : dag.leaves)
			{
				text += std::format("{}, {}\n", leaf.group, leaf.lod0Cluster);
			}

			text += "clusters : \n";
			for (const DagCluster& cluster : dag.clusters)
			{
				text += std::format("{}, {}, {}, ({}, {}, {}), {}, ({}, {}, {}), ({}, {}, {})\n", cluster.group, cluster.childGroup, cluster.indices.size(), cluster.bounds.center[0], cluster.bounds.center[1], cluster.bounds.center[2], cluster.bounds.radius, cluster.box.center[0], cluster.box.center[1], cluster.box.center[2], cluster.box.halfExtent[0], cluster.box.halfExtent[1], cluster.box.halfExtent[2]);
			}

			text += "indices : \n";
			for (const DagCluster& cluster : dag.clusters)
			{
				for (size_t i = 0; i < cluster.indices.size(); ++i)
				{
					if (i > 0)
					{
						text += ", ";
					}
					text += std::to_string(cluster.indices[i]);
				}
				text += "\n";
			}
			if (!dag.bvh.empty())
			{
				text += formatBvhSection(dag);
			}
			return text;
		}
	}

	uint32_t dagLevelCount(const ClusterDag& dag)
	{
		return dag.groups.empty() ? 0 : dag.groups.back().level + 1;
	}

	bool buildDagBvh(const ClusterDag& dag, std::vector<DagBvhNode>& out, std::string& error)
	{
		out.clear();
		error.clear();

		if (dag.groups.empty())
		{
			error = "DAG has no groups for the BVH";
			return false;
		}

		const size_t levelCount = dagLevelCount(dag);
		std::vector<DagBvhNode> nodes(levelCount);
		std::vector<DagBvhNode> row;
		std::vector<unsigned int> order;

		for (size_t level = 0; level < levelCount; ++level)
		{
			row.clear();
			for (size_t g = 0; g < dag.groups.size(); ++g)
			{
				if (dag.groups[g].level == level)
				{
					DagBvhNode leaf;
					leaf.bounds = dag.groups[g].bounds;
					leaf.error = dag.groups[g].error;
					leaf.group = static_cast<uint32_t>(g);
					row.push_back(leaf);
				}
			}
			if (row.empty())
			{
				error = std::format("DAG level {} has no groups for the BVH", level);
				return false;
			}

			size_t rounds = 0;
			while (row.size() > 1)
			{
				++rounds;
				if (rounds > DAG_BVH_MAX_DEPTH)
				{
					error = std::format("BVH of level {} is deeper than {}", level, DAG_BVH_MAX_DEPTH);
					return false;
				}

				const size_t count = row.size();
				order.resize(count);
				meshopt_spatialClusterPoints(order.data(), row.front().bounds.center, count, sizeof(DagBvhNode), DAG_BVH_NODE_WIDTH);

				const size_t offset = nodes.size();
				for (size_t i = 0; i < count; ++i)
				{
					nodes.push_back(row[order[i]]);
				}
				if (nodes.size() >= UINT32_MAX)
				{
					error = "BVH node count overflows 32 bits";
					return false;
				}

				row.clear();
				for (size_t i = 0; i < count; i += DAG_BVH_NODE_WIDTH)
				{
					row.push_back(mergeBvhChildren(nodes, offset + i, (std::min)(static_cast<size_t>(DAG_BVH_NODE_WIDTH), count - i)));
				}
			}

			nodes[level] = row.front();
		}

		std::vector<DagBvhNode> ordered = orderBvhParentsFirst(nodes, levelCount);
		if (ordered.size() != nodes.size())
		{
			error = "BVH reorder lost nodes";
			return false;
		}

		out = std::move(ordered);
		return true;
	}

	bool buildClusterDag(const std::vector<ClusterVertex>& vertices, const LodChain& chain, const LodBuildParams& params, ClusterDag& out, std::string& error)
	{
		out = ClusterDag{};
		error.clear();

		error = checkDagSeed(vertices, chain, params);
		if (!error.empty())
		{
			return false;
		}

		ClusterDag dag;
		std::vector<DagWork> pending = seedWork(vertices, chain);

		std::vector<uint32_t> remap(vertices.size());
		meshopt_generatePositionRemap(remap.data(), positionsOf(vertices), vertices.size(), sizeof(ClusterVertex));
		std::vector<unsigned char> locks(vertices.size(), 0);

		uint32_t level = 0;
		while (pending.size() > 1)
		{
			std::vector<DagWork> next;
			if (!buildNextLevel(vertices, remap, pending, level, params.clusterTriangles, dag, locks, next, error))
			{
				return false;
			}
			pending = std::move(next);
			++level;
		}

		if (pending.size() == 1)
		{
			emitGroup(dag, vertices, level, pending.front().sphere, FLT_MAX, pending);
		}

		std::vector<DagBvhNode> bvh;
		if (!buildDagBvh(dag, bvh, error))
		{
			return false;
		}
		dag.bvh = std::move(bvh);

		out = std::move(dag);
		return true;
	}

	std::string validateClusterDag(const std::vector<ClusterVertex>& vertices, const LodChain& chain, const LodBuildParams& params)
	{
		const ClusterDag& dag = chain.dag;

		std::string violation = checkDagStructure(vertices, chain, params, dag);
		if (!violation.empty())
		{
			return violation;
		}

		violation = checkDagRanges(dag);
		if (!violation.empty())
		{
			return violation;
		}

		violation = checkDagLevels(dag);
		if (!violation.empty())
		{
			return violation;
		}

		violation = checkDagErrors(dag);
		if (!violation.empty())
		{
			return violation;
		}

		violation = checkDagBounds(vertices, chain, dag);
		if (!violation.empty())
		{
			return violation;
		}

		violation = checkDagCracks(vertices, chain, dag);
		if (!violation.empty())
		{
			return violation;
		}

		return checkDagBvh(dag);
	}

	std::string validateLodChain(const std::vector<ClusterVertex>& vertices, const size_t triangleCount, const LodBuildParams& params, const LodChain& chain)
	{
		std::string violation = checkChainStructure(vertices, params, chain);
		if (!violation.empty())
		{
			return violation;
		}

		violation = checkLodZeroAndMonotonicity(vertices, triangleCount, chain);
		if (!violation.empty())
		{
			return violation;
		}

		for (size_t i = 0; i < chain.clusters.size(); ++i)
		{
			violation = checkClusterGeometry(vertices, chain.clusters[i], i);
			if (!violation.empty())
			{
				return violation;
			}
		}

		if (!chain.dag.groups.empty())
		{
			violation = validateClusterDag(vertices, chain, params);
			if (!violation.empty())
			{
				return "DAG: " + violation;
			}
		}
		return std::string();
	}

	namespace
	{
		constexpr uint32_t NO_COPY = 0xFFFFFFFFu;

		uint32_t highestTableCopy(const std::vector<uint32_t>& table, const uint32_t source)
		{
			for (uint32_t i = static_cast<uint32_t>(table.size()); i > 0; --i)
			{
				if (table[i - 1u] == source)
				{
					return i - 1u;
				}
			}
			return NO_COPY;
		}

		uint32_t countDistinctNewSources(const std::array<uint32_t, 3>& sources, const std::array<uint32_t, 3>& copies)
		{
			uint32_t distinct = 0;
			for (uint32_t k = 0; k < 3; ++k)
			{
				if (copies[k] != NO_COPY)
				{
					continue;
				}
				bool seenEarlier = false;
				for (uint32_t j = 0; j < k; ++j)
				{
					if (copies[j] == NO_COPY && sources[j] == sources[k])
					{
						seenEarlier = true;
					}
				}
				if (!seenEarlier)
				{
					++distinct;
				}
			}
			return distinct;
		}

		void dropLowestExistingCopy(const std::array<uint32_t, 3>& sources, std::array<uint32_t, 3>& copies, const uint32_t lowestCopy)
		{
			uint32_t lowestSource = 0;
			for (uint32_t k = 0; k < 3; ++k)
			{
				if (copies[k] == lowestCopy)
				{
					lowestSource = sources[k];
				}
			}
			for (uint32_t k = 0; k < 3; ++k)
			{
				if (sources[k] == lowestSource)
				{
					copies[k] = NO_COPY;
				}
			}
		}

		void fitTriangleToWindow(const std::array<uint32_t, 3>& sources, std::array<uint32_t, 3>& copies, const uint32_t tableSize)
		{
			for (;;)
			{
				const uint32_t newCount = countDistinctNewSources(sources, copies);
				uint32_t lowest = tableSize;
				uint32_t highest = 0;
				bool anyExisting = false;
				for (uint32_t k = 0; k < 3; ++k)
				{
					if (copies[k] == NO_COPY)
					{
						continue;
					}
					anyExisting = true;
					lowest = (std::min)(lowest, copies[k]);
					highest = (std::max)(highest, copies[k]);
				}
				if (newCount > 0)
				{
					highest = (std::max)(highest, tableSize + newCount - 1u);
				}
				if (!anyExisting || highest - lowest <= meshlet::MAX_SPAN)
				{
					return;
				}
				dropLowestExistingCopy(sources, copies, lowest);
			}
		}

		bool rewriteClusterIndices(PreparedMesh& mesh, std::vector<uint32_t>& indices, const char* kind, const size_t clusterNumber, std::string& error)
		{
			const size_t sourceVertexCount = mesh.positions.size();
			if (!std::ranges::all_of(indices, [sourceVertexCount](const uint32_t index) { return index < sourceVertexCount; }))
			{
				error = std::format("{} cluster {} references a vertex out of range", kind, clusterNumber);
				return false;
			}

			std::vector<uint32_t> table;
			std::vector<uint32_t> local;
			buildMeshletWindowTable(indices, table, local);
			if (table.empty())
			{
				error = std::format("{} cluster {} cannot be windowed ({} indices)", kind, clusterNumber, indices.size());
				return false;
			}

			std::vector<uint32_t> globalOf(table.size(), 0);
			for (size_t e = 0; e < table.size(); ++e)
			{
				const bool alreadySeen = std::find(table.begin(), table.begin() + static_cast<std::ptrdiff_t>(e), table[e]) != table.begin() + static_cast<std::ptrdiff_t>(e);
				if (alreadySeen)
				{
					const Vec3d copiedPosition = mesh.positions[table[e]];
					const Vec3d copiedNormal = mesh.normals[table[e]];
					mesh.positions.push_back(copiedPosition);
					mesh.normals.push_back(copiedNormal);
					globalOf[e] = static_cast<uint32_t>(mesh.positions.size() - 1u);
				}
				else
				{
					globalOf[e] = table[e];
				}
			}

			for (size_t i = 0; i < indices.size(); ++i)
			{
				TC_ASSERT(local[i] < globalOf.size());
				indices[i] = globalOf[local[i]];
			}

			meshlet::encodedMeshlet encoded;
			const meshlet::encodeResult result = meshlet::encodeMeshlet(indices, static_cast<uint32_t>(mesh.positions.size()), encoded);
			if (result != meshlet::encodeResult::ok)
			{
				error = std::format("{} cluster {} does not encode after windowing (result {})", kind, clusterNumber, static_cast<unsigned>(result));
				return false;
			}
			return true;
		}
	}

	void buildMeshletWindowTable(const std::vector<uint32_t>& clusterIndices, std::vector<uint32_t>& vertexTable, std::vector<uint32_t>& localIndices)
	{
		vertexTable.clear();
		localIndices.clear();

		if (clusterIndices.empty() || clusterIndices.size() % 3 != 0 || clusterIndices.size() / 3 > meshlet::MAX_TRIANGLES)
		{
			return;
		}

		const size_t triangleCount = clusterIndices.size() / 3;
		localIndices.assign(clusterIndices.size(), 0);
		vertexTable.reserve(clusterIndices.size());

		for (size_t t = 0; t < triangleCount; ++t)
		{
			const std::array<uint32_t, 3> sources = { clusterIndices[t * 3 + 0], clusterIndices[t * 3 + 1], clusterIndices[t * 3 + 2] };
			std::array<uint32_t, 3> copies = { NO_COPY, NO_COPY, NO_COPY };
			for (uint32_t k = 0; k < 3; ++k)
			{
				copies[k] = highestTableCopy(vertexTable, sources[k]);
			}

			fitTriangleToWindow(sources, copies, static_cast<uint32_t>(vertexTable.size()));

			for (uint32_t k = 0; k < 3; ++k)
			{
				if (copies[k] != NO_COPY)
				{
					continue;
				}
				const uint32_t appendedIndex = static_cast<uint32_t>(vertexTable.size());
				vertexTable.push_back(sources[k]);
				for (uint32_t j = k; j < 3; ++j)
				{
					if (sources[j] == sources[k])
					{
						copies[j] = appendedIndex;
					}
				}
			}

			for (uint32_t k = 0; k < 3; ++k)
			{
				localIndices[t * 3 + k] = copies[k];
			}
		}

		TC_ASSERT(vertexTable.size() <= clusterIndices.size());
		TC_ASSERT(localIndices.size() == clusterIndices.size());
	}

	bool applyMeshletWindow(PreparedMesh& mesh, LodChain& chain, std::string& error)
	{
		error.clear();
		if (mesh.positions.size() != mesh.normals.size())
		{
			error = std::format("position count {} differs from normal count {}", mesh.positions.size(), mesh.normals.size());
			return false;
		}

		for (size_t i = 0; i < chain.clusters.size(); ++i)
		{
			if (!rewriteClusterIndices(mesh, chain.clusters[i].indices, "LOD", i, error))
			{
				return false;
			}
		}
		for (size_t i = 0; i < chain.dag.clusters.size(); ++i)
		{
			if (!rewriteClusterIndices(mesh, chain.dag.clusters[i].indices, "DAG", i, error))
			{
				return false;
			}
		}

		TC_ASSERT(mesh.positions.size() == mesh.normals.size());
		return true;
	}

	std::vector<Triangle> collectLodTriangles(const LodChain& chain)
	{
		std::vector<Triangle> triangles;
		for (const LodLevel& level : chain.levels)
		{
			const size_t begin = (std::min)(static_cast<size_t>(level.clusterOffset), chain.clusters.size());
			const size_t end = (std::min)(begin + level.clusterCount, chain.clusters.size());
			for (size_t i = begin; i < end; ++i)
			{
				const std::vector<uint32_t>& indices = chain.clusters[i].indices;
				for (size_t j = 0; j + INDICES_PER_TRIANGLE <= indices.size(); j += INDICES_PER_TRIANGLE)
				{
					triangles.push_back(Triangle{ indices[j], indices[j + 1], indices[j + 2] });
				}
			}
		}
		return triangles;
	}

	std::string formatObj(const PreparedMesh& mesh, const std::vector<Triangle>& lodTriangles)
	{
		std::string text;

		text += "#" + std::to_string(mesh.positions.size()) + " vertices\n";
		text += "#" + std::to_string(lodTriangles.size()) + " faces\n\n";

		for (const Vec3d& position : mesh.positions)
		{
			text += "v " + vec3Text(position) + "\n";
		}

		for (const Vec3d& normal : mesh.normals)
		{
			text += "vn " + vec3Text(normal) + "\n";
		}

		for (const Triangle& triangle : lodTriangles)
		{
			text += "f " + std::to_string(triangle.i0) + " " + std::to_string(triangle.i1) + " " + std::to_string(triangle.i2) + "\n";
		}
		return text;
	}

	std::string formatInfo(const LodChain& chain, const Vec3d& extentLength)
	{
		std::string text;

		text += "Number of LODs : ";
		text += std::to_string(chain.levels.size());
		text += "\n";

		text += "cluster Infos by LOD : \n";
		for (size_t i = 0; i < chain.levels.size(); ++i)
		{
			text += std::to_string(i) + " : ";
			text += std::to_string(chain.levels[i].clusterCount);
			text += ", ";
			text += std::to_string(chain.levels[i].indexCount);
			text += "\n";
		}
		text += "\n";

		text += "(" + std::to_string(extentLength.x) + ", " + std::to_string(extentLength.y) + ", " + std::to_string(extentLength.z) + ")" + "\n";
		for (const Cluster& cluster : chain.clusters)
		{
			text += std::to_string(cluster.indices.size()) + ", " + float3Text(cluster.self.center) + ", " + std::to_string(cluster.self.radius) + ", " + float3Text(cluster.box.center) + ", " + float3Text(cluster.box.halfExtent) + "\n";
		}

		if (!chain.dag.groups.empty())
		{
			text += formatDagSection(chain.dag);
		}
		return text;
	}
}
