#include "stdafx.h"
#include "xrSIMD.h"
#include "cpuid.h"

namespace xrSIMD
{
	namespace Scalar
	{
		void FrustumCullSpheres(
			const float* cx, const float* cy, const float* cz, const float* r,
			u32 count,
			const _plane_simd* planes, u32 planeCount,
			u8* outVis)
		{
			for (u32 i = 0; i < count; ++i)
			{
				const float x = cx[i], y = cy[i], z = cz[i], rad = r[i];
				u8 state = 2; // fully inside
				for (u32 p = 0; p < planeCount; ++p)
				{
					const float dist = planes[p].nx * x + planes[p].ny * y + planes[p].nz * z + planes[p].d;
					if (dist > rad)
					{
						state = 0; // outside
						break;
					}
					if (dist > -rad)
						state = 1; // partial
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
			for (u32 i = 0; i < count; ++i)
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
			for (u32 i = 0; i < count; ++i)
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
			for (u32 i = 0; i < count; ++i)
			{
				float* f = reinterpret_cast<float*>(base + size_t(i) * strideBytes);
				f[offVel + 0] = f[offVel + 0] * dampX + addX;
				f[offVel + 1] = f[offVel + 1] * dampY + addY;
				f[offVel + 2] = f[offVel + 2] * dampZ + addZ;
			}
		}

		void Mul43(Fmatrix& out, const Fmatrix& a, const Fmatrix& b)
		{
			out.mul_43(a, b);
		}

		void BonePaletteMul43Batch(
			Fmatrix* outMatrices,
			const Fmatrix* const* worldBones,
			const Fmatrix* const* invBinds,
			u32 count)
		{
			for (u32 i = 0; i < count; ++i)
				outMatrices[i].mul_43(*worldBones[i], *invBinds[i]);
		}
	}

	// Forward declarations of AVX2+FMA3 kernels (compiled with /arch:AVX2 in xrSIMD_avx2.cpp)
	namespace AVX2
	{
		void FrustumCullSpheres(const float*, const float*, const float*, const float*, u32, const _plane_simd*, u32, u8*);
		void ComputeDistSq(const float*, const float*, const float*, u32, float, float, float, float*);
		void ParticleMoveAoS(void*, u32, u32, u32, u32, u32, u32, float);
		void ParticleAccelDampAoS(void*, u32, u32, u32, float, float, float, float, float, float);
		void Mul43(Fmatrix&, const Fmatrix&, const Fmatrix&);
		void BonePaletteMul43Batch(Fmatrix*, const Fmatrix* const*, const Fmatrix* const*, u32);
	}

	XRCORE_API SDispatchTable Dispatch = {
		&Scalar::FrustumCullSpheres,
		&Scalar::ComputeDistSq,
		&Scalar::ParticleMoveAoS,
		&Scalar::ParticleAccelDampAoS,
		&Scalar::Mul43,
		&Scalar::BonePaletteMul43Batch
	};

	static bool s_avx2Available = false;
	static bool s_avx2Active = false;

	static void BindScalar()
	{
		Dispatch.FrustumCullSpheres = &Scalar::FrustumCullSpheres;
		Dispatch.ComputeDistSq = &Scalar::ComputeDistSq;
		Dispatch.ParticleMoveAoS = &Scalar::ParticleMoveAoS;
		Dispatch.ParticleAccelDampAoS = &Scalar::ParticleAccelDampAoS;
		Dispatch.Mul43 = &Scalar::Mul43;
		Dispatch.BonePaletteMul43Batch = &Scalar::BonePaletteMul43Batch;
		s_avx2Active = false;
	}

	static void BindAVX2()
	{
		Dispatch.FrustumCullSpheres = &AVX2::FrustumCullSpheres;
		Dispatch.ComputeDistSq = &AVX2::ComputeDistSq;
		Dispatch.ParticleMoveAoS = &AVX2::ParticleMoveAoS;
		Dispatch.ParticleAccelDampAoS = &AVX2::ParticleAccelDampAoS;
		Dispatch.Mul43 = &AVX2::Mul43;
		Dispatch.BonePaletteMul43Batch = &AVX2::BonePaletteMul43Batch;
		s_avx2Active = true;
	}

	XRCORE_API void Initialize()
	{
		const u32 f = CPU::ID.feature;
		s_avx2Available = ((f & _CPU_FEATURE_AVX2) != 0) && ((f & _CPU_FEATURE_FMA) != 0);
		if (s_avx2Available)
		{
			BindAVX2();
			Msg("* [xrSIMD] Runtime CPUID dispatch: AVX2 + FMA3 kernels ACTIVE");
		}
		else
		{
			BindScalar();
			Msg("* [xrSIMD] Runtime CPUID dispatch: SSE2/Scalar fallback (AVX2+FMA not present)");
		}
	}

	XRCORE_API void SetAVX2Enabled(bool enabled)
	{
		if (enabled && s_avx2Available)
			BindAVX2();
		else
			BindScalar();
	}

	XRCORE_API bool IsAVX2Available() { return s_avx2Available; }
	XRCORE_API bool IsAVX2Active() { return s_avx2Active; }
}

void InitializeXRSIMD()
{
	xrSIMD::Initialize();
}
