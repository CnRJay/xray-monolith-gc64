#include "xrCore.h"
#include "xrSIMD.h"
#include <immintrin.h>

// ============================================================================
// Compiled with /arch:AVX2 (per-TU) — ONLY dispatched after CPUID + XGETBV!
// ============================================================================

namespace xrSIMD
{
	namespace AVX2
	{
		void FrustumCullSpheres(
			const float* cx, const float* cy, const float* cz, const float* r,
			u32 count,
			const _plane_simd* planes, u32 planeCount,
			u8* outVis)
		{
			u32 i = 0;
			const __m256 signFlip = _mm256_set1_ps(-0.0f);

			for (; i + 8 <= count; i += 8)
			{
				const __m256 vx = _mm256_loadu_ps(cx + i);
				const __m256 vy = _mm256_loadu_ps(cy + i);
				const __m256 vz = _mm256_loadu_ps(cz + i);
				const __m256 vr = _mm256_loadu_ps(r + i);
				const __m256 negVr = _mm256_xor_ps(vr, signFlip);

				__m256 outsideMask = _mm256_setzero_ps();
				__m256 partialMask = _mm256_setzero_ps();

				for (u32 p = 0; p < planeCount; ++p)
				{
					const __m256 pnx = _mm256_set1_ps(planes[p].nx);
					const __m256 pny = _mm256_set1_ps(planes[p].ny);
					const __m256 pnz = _mm256_set1_ps(planes[p].nz);
					const __m256 pd  = _mm256_set1_ps(planes[p].d);

					__m256 dist = _mm256_fmadd_ps(pnx, vx, pd);
					dist = _mm256_fmadd_ps(pny, vy, dist);
					dist = _mm256_fmadd_ps(pnz, vz, dist);

					outsideMask = _mm256_or_ps(outsideMask, _mm256_cmp_ps(dist, vr, _CMP_GT_OQ));
					partialMask = _mm256_or_ps(partialMask, _mm256_cmp_ps(dist, negVr, _CMP_GT_OQ));
				}

				const int outBits = _mm256_movemask_ps(outsideMask);
				const int partBits = _mm256_movemask_ps(partialMask);

				for (int lane = 0; lane < 8; ++lane)
				{
					const int bit = 1 << lane;
					outVis[i + lane] = (outBits & bit) ? 0u : ((partBits & bit) ? 1u : 2u);
				}
			}

			// Scalar tail for remaining < 8 spheres
			for (; i < count; ++i)
			{
				const float x = cx[i], y = cy[i], z = cz[i], rad = r[i];
				u8 state = 2;
				for (u32 p = 0; p < planeCount; ++p)
				{
					const float dist = planes[p].nx * x + planes[p].ny * y + planes[p].nz * z + planes[p].d;
					if (dist > rad) { state = 0; break; }
					if (dist > -rad) state = 1;
				}
				outVis[i] = state;
			}
		}

		void ComputeDistSq(
			const float* px, const float* py, const float* pz,
			u32 count,
			float eyeX, float eyeY, float eyeZ,
			float* outDistSq)
		{
			const __m256 ex = _mm256_set1_ps(eyeX);
			const __m256 ey = _mm256_set1_ps(eyeY);
			const __m256 ez = _mm256_set1_ps(eyeZ);

			u32 i = 0;
			for (; i + 8 <= count; i += 8)
			{
				const __m256 dx = _mm256_sub_ps(_mm256_loadu_ps(px + i), ex);
				const __m256 dy = _mm256_sub_ps(_mm256_loadu_ps(py + i), ey);
				const __m256 dz = _mm256_sub_ps(_mm256_loadu_ps(pz + i), ez);

				__m256 d2 = _mm256_mul_ps(dx, dx);
				d2 = _mm256_fmadd_ps(dy, dy, d2);
				d2 = _mm256_fmadd_ps(dz, dz, d2);
				_mm256_storeu_ps(outDistSq + i, d2);
			}

			for (; i < count; ++i)
			{
				const float dx = px[i] - eyeX;
				const float dy = py[i] - eyeY;
				const float dz = pz[i] - eyeZ;
				outDistSq[i] = dx * dx + dy * dy + dz * dz;
			}
		}

		void ParticleMoveAoS(
			void* particlesBase, u32 count, u32 strideBytes,
			u32 offPos, u32 offPosB, u32 offVel, u32 offAge,
			float dt)
		{
			u8* base = static_cast<u8*>(particlesBase);
			const __m128 vDt = _mm_set1_ps(dt);

			// Unrolled 2-particle AVX/FMA3 pass with prefetching over AoS Particle layout
			u32 i = 0;
			for (; i + 2 <= count; i += 2)
			{
				if (i + 8 < count)
					_mm_prefetch(reinterpret_cast<const char*>(base + size_t(i + 8) * strideBytes), _MM_HINT_T0);

				float* f0 = reinterpret_cast<float*>(base + size_t(i + 0) * strideBytes);
				float* f1 = reinterpret_cast<float*>(base + size_t(i + 1) * strideBytes);

				f0[offAge] += dt;
				f1[offAge] += dt;

				// Load pos (xyz + 4th element preserved via masked/scalar store for exact 3-float safety)
				const __m128 p0 = _mm_set_ps(0.0f, f0[offPos + 2], f0[offPos + 1], f0[offPos + 0]);
				const __m128 v0 = _mm_set_ps(0.0f, f0[offVel + 2], f0[offVel + 1], f0[offVel + 0]);
				const __m128 np0 = _mm_fmadd_ps(v0, vDt, p0);

				const __m128 p1 = _mm_set_ps(0.0f, f1[offPos + 2], f1[offPos + 1], f1[offPos + 0]);
				const __m128 v1 = _mm_set_ps(0.0f, f1[offVel + 2], f1[offVel + 1], f1[offVel + 0]);
				const __m128 np1 = _mm_fmadd_ps(v1, vDt, p1);

				f0[offPosB + 0] = f0[offPos + 0];
				f0[offPosB + 1] = f0[offPos + 1];
				f0[offPosB + 2] = f0[offPos + 2];

				f1[offPosB + 0] = f1[offPos + 0];
				f1[offPosB + 1] = f1[offPos + 1];
				f1[offPosB + 2] = f1[offPos + 2];

				alignas(16) float out0[4], out1[4];
				_mm_store_ps(out0, np0);
				_mm_store_ps(out1, np1);
				f0[offPos + 0] = out0[0]; f0[offPos + 1] = out0[1]; f0[offPos + 2] = out0[2];
				f1[offPos + 0] = out1[0]; f1[offPos + 1] = out1[1]; f1[offPos + 2] = out1[2];
			}

			for (; i < count; ++i)
			{
				float* f = reinterpret_cast<float*>(base + size_t(i) * strideBytes);
				f[offAge] += dt;
				f[offPosB + 0] = f[offPos + 0];
				f[offPosB + 1] = f[offPos + 1];
				f[offPosB + 2] = f[offPos + 2];
				f[offPos + 0] += f[offVel + 0] * dt;
				f[offPos + 1] += f[offVel + 1] * dt;
				f[offPos + 2] += f[offVel + 2] * dt;
			}
		}

		void ParticleAccelDampAoS(
			void* particlesBase, u32 count, u32 strideBytes,
			u32 offVel,
			float addX, float addY, float addZ,
			float dampX, float dampY, float dampZ)
		{
			u8* base = static_cast<u8*>(particlesBase);
			const __m256 vAdd = _mm256_set_ps(0.0f, addZ, addY, addX, 0.0f, addZ, addY, addX);
			const __m256 vDamp = _mm256_set_ps(1.0f, dampZ, dampY, dampX, 1.0f, dampZ, dampY, dampX);

			u32 i = 0;
			for (; i + 2 <= count; i += 2)
			{
				if (i + 8 < count)
					_mm_prefetch(reinterpret_cast<const char*>(base + size_t(i + 8) * strideBytes), _MM_HINT_T0);

				float* f0 = reinterpret_cast<float*>(base + size_t(i + 0) * strideBytes);
				float* f1 = reinterpret_cast<float*>(base + size_t(i + 1) * strideBytes);

				const __m256 v = _mm256_set_ps(
					0.0f, f1[offVel + 2], f1[offVel + 1], f1[offVel + 0],
					0.0f, f0[offVel + 2], f0[offVel + 1], f0[offVel + 0]);
				const __m256 r = _mm256_fmadd_ps(v, vDamp, vAdd);

				alignas(32) float out[8];
				_mm256_store_ps(out, r);
				f0[offVel + 0] = out[0]; f0[offVel + 1] = out[1]; f0[offVel + 2] = out[2];
				f1[offVel + 0] = out[4]; f1[offVel + 1] = out[5]; f1[offVel + 2] = out[6];
			}

			for (; i < count; ++i)
			{
				float* f = reinterpret_cast<float*>(base + size_t(i) * strideBytes);
				f[offVel + 0] = f[offVel + 0] * dampX + addX;
				f[offVel + 1] = f[offVel + 1] * dampY + addY;
				f[offVel + 2] = f[offVel + 2] * dampZ + addZ;
			}
		}

		// 256-bit AVX2 + FMA3 4x3 affine matrix multiply:
		// Computes 2 output rows in parallel per YMM register (only 6 FMA instructions total!)
		void Mul43(Fmatrix& out, const Fmatrix& A, const Fmatrix& B)
		{
			const __m128 a0 = _mm_loadu_ps(&A.m[0][0]);
			const __m128 a1 = _mm_loadu_ps(&A.m[1][0]);
			const __m128 a2 = _mm_loadu_ps(&A.m[2][0]);
			const __m128 a3 = _mm_loadu_ps(&A.m[3][0]);

			const __m256 a0_dup = _mm256_broadcast_ps(&a0);
			const __m256 a1_dup = _mm256_broadcast_ps(&a1);
			const __m256 a2_dup = _mm256_broadcast_ps(&a2);

			// Rows 0 and 1 simultaneously
			const __m256 b01_c0 = _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_broadcast_ss(&B.m[0][0])), _mm_broadcast_ss(&B.m[1][0]), 1);
			const __m256 b01_c1 = _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_broadcast_ss(&B.m[0][1])), _mm_broadcast_ss(&B.m[1][1]), 1);
			const __m256 b01_c2 = _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_broadcast_ss(&B.m[0][2])), _mm_broadcast_ss(&B.m[1][2]), 1);

			__m256 r01 = _mm256_mul_ps(a0_dup, b01_c0);
			r01 = _mm256_fmadd_ps(a1_dup, b01_c1, r01);
			r01 = _mm256_fmadd_ps(a2_dup, b01_c2, r01);

			// Rows 2 and 3 simultaneously
			const __m256 b23_c0 = _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_broadcast_ss(&B.m[2][0])), _mm_broadcast_ss(&B.m[3][0]), 1);
			const __m256 b23_c1 = _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_broadcast_ss(&B.m[2][1])), _mm_broadcast_ss(&B.m[3][1]), 1);
			const __m256 b23_c2 = _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_broadcast_ss(&B.m[2][2])), _mm_broadcast_ss(&B.m[3][2]), 1);
			const __m256 zero_a3 = _mm256_insertf128_ps(_mm256_setzero_ps(), a3, 1);

			__m256 r23 = _mm256_fmadd_ps(a0_dup, b23_c0, zero_a3);
			r23 = _mm256_fmadd_ps(a1_dup, b23_c1, r23);
			r23 = _mm256_fmadd_ps(a2_dup, b23_c2, r23);

			_mm256_storeu_ps(&out.m[0][0], r01);
			_mm256_storeu_ps(&out.m[2][0], r23);
			out.m[0][3] = 0.0f;
			out.m[1][3] = 0.0f;
			out.m[2][3] = 0.0f;
			out.m[3][3] = 1.0f;
		}

		void BonePaletteMul43Batch(
			Fmatrix* outMatrices,
			const Fmatrix* const* worldBones,
			const Fmatrix* const* invBinds,
			u32 count)
		{
			for (u32 i = 0; i < count; ++i)
			{
				if (i + 2 < count)
				{
					_mm_prefetch(reinterpret_cast<const char*>(worldBones[i + 2]), _MM_HINT_T0);
					_mm_prefetch(reinterpret_cast<const char*>(invBinds[i + 2]), _MM_HINT_T0);
				}
				Mul43(outMatrices[i], *worldBones[i], *invBinds[i]);
			}
		}
	}
}
