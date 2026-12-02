#include <lod_builder.hpp>
#include <meshoptimizer.h>
#include <system/logger.hpp>

#include <algorithm>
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
		TC_CONDITION(sizesMatch, "[MeshRecon] toClusterVertices received mismatched position and normal counts");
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
			const bool inRange = indicesInRange(cluster.indices, vertices.size());
			TC_CONDITION(inRange, "[MeshRecon] computeClusterBoxes received a cluster index out of range");
			if (!inRange || cluster.indices.size() < INDICES_PER_TRIANGLE)
			{
				cluster.box = BoxBounds{};
				continue;
			}

			float mins[3] = { FLT_MAX, FLT_MAX, FLT_MAX };
			float maxs[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
			for (size_t i = 0; i + INDICES_PER_TRIANGLE <= cluster.indices.size(); i += INDICES_PER_TRIANGLE)
			{
				accumulateTriangleBox(vertices[cluster.indices[i]], vertices[cluster.indices[i + 1]], vertices[cluster.indices[i + 2]], mins, maxs);
			}

			for (size_t axis = 0; axis < 3; ++axis)
			{
				cluster.box.center[axis] = (mins[axis] + maxs[axis]) * 0.5f;
				cluster.box.halfExtent[axis] = (maxs[axis] - mins[axis]) * 0.5f;
			}
		}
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
		return std::string();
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
		return text;
	}
}
