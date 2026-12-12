#include <world/sgh_runtime.hpp>

#include <immintrin.h>

namespace sgh
{
	LaneClass classifyNodeSimd(const Node& node, const Plane (&planes)[6], uint32_t activeMask)
	{
		const uint32_t planeMask = activeMask & 0x3Fu;
		LaneClass result;
		for (uint32_t& childMask : result.childPlaneMask)
		{
			childMask = planeMask;
		}

		const __m256 zero = _mm256_setzero_ps();
		for (uint32_t i = 0; i < 6; ++i)
		{
			const uint32_t planeBit = 1u << i;
			if ((planeMask & planeBit) == 0)
			{
				continue;
			}
			const Plane& plane = planes[i];
			const bool positiveX = plane.nx >= 0.0f;
			const bool positiveY = plane.ny >= 0.0f;
			const bool positiveZ = plane.nz >= 0.0f;
			const __m256 nx = _mm256_set1_ps(plane.nx);
			const __m256 ny = _mm256_set1_ps(plane.ny);
			const __m256 nz = _mm256_set1_ps(plane.nz);
			const __m256 d = _mm256_set1_ps(plane.d);

			const auto nonNegativeLanes = [&](const float* x, const float* y, const float* z)
			{
				const __m256 px = _mm256_loadu_ps(x);
				const __m256 py = _mm256_loadu_ps(y);
				const __m256 pz = _mm256_loadu_ps(z);
				__m256 t = _mm256_mul_ps(nx, px);
				t = _mm256_add_ps(t, _mm256_mul_ps(ny, py));
				t = _mm256_add_ps(t, _mm256_mul_ps(nz, pz));
				t = _mm256_add_ps(t, d);
				return static_cast<uint32_t>(_mm256_movemask_ps(_mm256_cmp_ps(t, zero, _CMP_GE_OQ)));
			};

			const uint32_t geFar = nonNegativeLanes(
				positiveX ? node.maxX : node.minX,
				positiveY ? node.maxY : node.minY,
				positiveZ ? node.maxZ : node.minZ);
			const uint32_t geNear = nonNegativeLanes(
				positiveX ? node.minX : node.maxX,
				positiveY ? node.minY : node.maxY,
				positiveZ ? node.minZ : node.maxZ);

			result.outsideBits |= ~geFar & 0xFFu;
			for (uint32_t k = 0; k < NODE_WIDTH; ++k)
			{
				if ((geNear & (1u << k)) != 0)
				{
					result.childPlaneMask[k] &= ~planeBit;
				}
			}
		}
		return result;
	}
}
