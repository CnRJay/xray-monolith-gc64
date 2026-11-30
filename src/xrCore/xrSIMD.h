#pragma once

// ============================================================================
// Runtime CPUID-Dispatched AVX2 + FMA3 SIMD Kernel Architecture (xrSIMD)
// ============================================================================
// xrSIMD_avx2.cpp is compiled individually with /arch:AVX2 so the binary stays
// 100% compatible with non-AVX2 x64 CPUs while dispatching full 256-bit AVX2 +
// FMA3 kernels at runtime on Haswell+ / Zen+ / Zen 5 processors.

struct _plane_simd
{
	float nx, ny, nz, d;
};

namespace xrSIMD
{
	struct SDispatchTable
	{
		// Batch sphere-vs-frustum cull: outVis[i] = 0 (outside), 1 (partial), 2 (fully inside)
		void (*FrustumCullSpheres)(
			const float* cx, const float* cy, const float* cz, const float* r,
			u32 count,
			const _plane_simd* planes, u32 planeCount,
			u8* outVis);

		// Batch squared-distance from eye to 3D points (SoA)
		void (*ComputeDistSq)(
			const float* px, const float* py, const float* pz,
			u32 count,
			float eyeX, float eyeY, float eyeZ,
			float* outDistSq);

		// Particle linear integration: posB = pos; pos += vel * dt; age += dt;
		// Stride-aware over AoS Particle struct (offsets passed in floats)
		void (*ParticleMoveAoS)(
			void* particlesBase, u32 count, u32 strideBytes,
			u32 offPos, u32 offPosB, u32 offVel, u32 offAge,
			float dt);

		// Particle gravity + damping: vel = vel * damp + accelDt
		void (*ParticleAccelDampAoS)(
			void* particlesBase, u32 count, u32 strideBytes,
			u32 offVel,
			float addX, float addY, float addZ,
			float dampX, float dampY, float dampZ);

		// 4x3 affine matrix multiply (A * B -> Out, row-major Fmatrix layout)
		void (*Mul43)(Fmatrix& out, const Fmatrix& a, const Fmatrix& b);

		// Batch bone palette finalization: out[i] = mul_43(worldBone[i], bindInv[i])
		void (*BonePaletteMul43Batch)(
			Fmatrix* outMatrices,
			const Fmatrix* const* worldBones,
			const Fmatrix* const* invBinds,
			u32 count);
	};

	XRCORE_API extern SDispatchTable Dispatch;

	XRCORE_API void Initialize();
	XRCORE_API void SetAVX2Enabled(bool enabled);
	XRCORE_API bool IsAVX2Available();
	XRCORE_API bool IsAVX2Active();
}
