#include "stdafx.h"
#include "ISpatial.h"
#include "frustum.h"

#if defined(__AVX__)
#	include <immintrin.h>
#endif

extern Fvector c_spatial_offset[8];

#if defined(__AVX__)
namespace
{
	constexpr u32 spatial_avx_batch_size = 8;

	u32 test_sphere_batch_avx(const ISpatialShared* items, const u32 type_mask, const CFrustum& frustum,
		u32 frustum_mask)
	{
		alignas(32) float center_x[spatial_avx_batch_size];
		alignas(32) float center_y[spatial_avx_batch_size];
		alignas(32) float center_z[spatial_avx_batch_size];
		alignas(32) float radius[spatial_avx_batch_size];
		u32 active_mask = 0;

		for (u32 lane = 0; lane < spatial_avx_batch_size; ++lane)
		{
			const ISpatial* spatial = items[lane].get();
			if (!spatial || !(spatial->spatial.type & type_mask))
			{
				center_x[lane] = 0.f;
				center_y[lane] = 0.f;
				center_z[lane] = 0.f;
				radius[lane] = 0.f;
				continue;
			}
			const Fsphere& sphere = spatial->spatial.sphere;
			center_x[lane] = sphere.P.x;
			center_y[lane] = sphere.P.y;
			center_z[lane] = sphere.P.z;
			radius[lane] = sphere.R;
			active_mask |= 1u << lane;
		}

		if (!active_mask)
			return 0;

		const __m256 x = _mm256_load_ps(center_x);
		const __m256 y = _mm256_load_ps(center_y);
		const __m256 z = _mm256_load_ps(center_z);
		const __m256 r = _mm256_load_ps(radius);
		u32 visible_mask = active_mask;

		for (int plane_index = 0; plane_index < frustum.p_count && visible_mask;
			++plane_index, frustum_mask >>= 1)
		{
			if (!(frustum_mask & 1u))
				continue;

			const CFrustum::fplane& plane = frustum.planes[plane_index];
			const __m256 classify_x = _mm256_mul_ps(x, _mm256_set1_ps(plane.n.x));
			const __m256 classify_xy = _mm256_add_ps(classify_x, _mm256_mul_ps(y, _mm256_set1_ps(plane.n.y)));
			const __m256 classify_xyz = _mm256_add_ps(classify_xy, _mm256_mul_ps(z, _mm256_set1_ps(plane.n.z)));
			const __m256 classify = _mm256_add_ps(classify_xyz, _mm256_set1_ps(plane.d));
			const u32 rejected = static_cast<u32>(_mm256_movemask_ps(_mm256_cmp_ps(classify, r, _CMP_GT_OQ)));
			visible_mask &= ~rejected;
		}

		return visible_mask;
	}
}
#endif

class _MM_ALIGN16 spatial_frustum_walker
{
public:
	u32 mask;
	CFrustum* F;
	ISpatial_DB* space;
	Fbox BB;

public:
	spatial_frustum_walker(ISpatial_DB* _space, u32 _mask, const CFrustum* _F)
	{
		mask = _mask;
		F = (CFrustum*)_F;
		space = _space;
	}

	void walk(xr_vector<ISpatialShared>& R, ISpatial_NODE* N, Fvector& n_C, float n_R, u32 fmask)
	{
		// box
		float n_vR = 2 * n_R;
		BB.set(n_C.x - n_vR, n_C.y - n_vR, n_C.z - n_vR, n_C.x + n_vR, n_C.y + n_vR, n_C.z + n_vR);

		if (fcvNone == F->testAABB(BB.data(), fmask))
			return;

		// test items (by index / const ref to avoid per-item ISpatialShared refcount traffic)
		u32 item_index = 0;
		const u32 item_count = static_cast<u32>(N->items.size());

#if defined(__AVX__)
		for (; item_index + spatial_avx_batch_size <= item_count; item_index += spatial_avx_batch_size)
		{
			const u32 visible_mask = test_sphere_batch_avx(
				&N->items[item_index], mask, *F, fmask);
			for (u32 lane = 0; lane < spatial_avx_batch_size; ++lane)
				if (visible_mask & (1u << lane))
					R.push_back(N->items[item_index + lane]);
		}
#endif

		for (; item_index < item_count; ++item_index)
		{
			const ISpatialShared& S = N->items[item_index];
			const ISpatial* spatial = S.get();
			if (!spatial) continue;
			if (0 == (spatial->spatial.type & mask))
				continue;

			const Fvector& sC = spatial->spatial.sphere.P;
			const float sR = spatial->spatial.sphere.R;
			u32 tmask = fmask;

			if (fcvNone == F->testSphere(sC, sR, tmask))
				continue;

			R.push_back(S);
		}

		// recurse
		float c_R = n_R / 2;
		for (u32 octant = 0; octant < 8; octant++)
		{
			if (0 == N->children[octant])
				continue;

			Fvector c_C;
			c_C.mad(n_C, c_spatial_offset[octant], c_R);
			walk(R, N->children[octant], c_C, c_R, fmask);
		}
	}
};

void ISpatial_DB::q_frustum(xr_vector<ISpatialShared>& R, u32 _o, u32 _mask, const CFrustum& _frustum)
{
	PROF_EVENT("ISpatial_DB::q_frustum", PROF_CAT(Visibility));
	xrSRWLockGuard guard(&db_lock, true);
	if (!m_root)
		return;

	R.clear();
	spatial_frustum_walker W(this,_mask,&_frustum);
	W.walk(R,m_root,m_center,m_bounds,_frustum.getMask());
}
