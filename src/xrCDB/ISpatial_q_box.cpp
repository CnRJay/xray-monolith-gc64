#include "stdafx.h"
#include "ISpatial.h"

#if defined(__AVX__)
#	include <immintrin.h>
#endif

extern Fvector c_spatial_offset[8];

#if defined(__AVX__)
namespace
{
	constexpr u32 spatial_box_avx_batch_size = 8;

	u32 test_box_batch_avx(const ISpatialShared* items, const u32 type_mask, const Fvector& box_min,
		const Fvector& box_max)
	{
		alignas(32) float center_x[spatial_box_avx_batch_size];
		alignas(32) float center_y[spatial_box_avx_batch_size];
		alignas(32) float center_z[spatial_box_avx_batch_size];
		alignas(32) float radius[spatial_box_avx_batch_size];
		u32 active_mask = 0;

		for (u32 lane = 0; lane < spatial_box_avx_batch_size; ++lane)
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
		const __m256 min_x = _mm256_set1_ps(box_min.x);
		const __m256 min_y = _mm256_set1_ps(box_min.y);
		const __m256 min_z = _mm256_set1_ps(box_min.z);
		const __m256 max_x = _mm256_set1_ps(box_max.x);
		const __m256 max_y = _mm256_set1_ps(box_max.y);
		const __m256 max_z = _mm256_set1_ps(box_max.z);

		__m256 rejected = _mm256_cmp_ps(_mm256_add_ps(x, r), min_x, _CMP_LT_OQ);
		rejected = _mm256_or_ps(rejected, _mm256_cmp_ps(_mm256_add_ps(y, r), min_y, _CMP_LT_OQ));
		rejected = _mm256_or_ps(rejected, _mm256_cmp_ps(_mm256_add_ps(z, r), min_z, _CMP_LT_OQ));
		rejected = _mm256_or_ps(rejected, _mm256_cmp_ps(_mm256_sub_ps(x, r), max_x, _CMP_GT_OQ));
		rejected = _mm256_or_ps(rejected, _mm256_cmp_ps(_mm256_sub_ps(y, r), max_y, _CMP_GT_OQ));
		rejected = _mm256_or_ps(rejected, _mm256_cmp_ps(_mm256_sub_ps(z, r), max_z, _CMP_GT_OQ));
		return active_mask & ~static_cast<u32>(_mm256_movemask_ps(rejected));
	}
}
#endif

class _MM_ALIGN16 spatial_box_walker
{
public:
	u32 mask;
	Fvector center;
	Fvector size;
	Fbox box;
	ISpatial_DB* space;

	bool bFirst = false;
public:
	spatial_box_walker(ISpatial_DB* _space, u32 _mask, const Fvector& _center, const Fvector& _size)
	{
		mask = _mask;
		center = _center;
		size = _size;
		box.setb(center, size);
		space = _space;
	}

	void walk(xr_vector<ISpatialShared>& R, ISpatial_NODE* N, Fvector& n_C, float n_R)
	{
		// box
		const float n_vR = 2.f * n_R;
		if (n_C.x + n_vR < box.min.x || n_C.y + n_vR < box.min.y || n_C.z + n_vR < box.min.z ||
			n_C.x - n_vR > box.max.x || n_C.y - n_vR > box.max.y || n_C.z - n_vR > box.max.z)
			return;

		// test items (by index / const ref to avoid per-item ISpatialShared refcount traffic)
		u32 item_index = 0;
		const u32 item_count = static_cast<u32>(N->items.size());

#if defined(__AVX__)
		for (; item_index + spatial_box_avx_batch_size <= item_count; item_index += spatial_box_avx_batch_size)
		{
			const u32 visible_mask = test_box_batch_avx(
				&N->items[item_index], mask, box.min, box.max);
			for (u32 lane = 0; lane < spatial_box_avx_batch_size; ++lane)
			{
				if (!(visible_mask & (1u << lane)))
					continue;
				R.push_back(N->items[item_index + lane]);
				if (bFirst)
					return;
			}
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
			if (sC.x + sR < box.min.x || sC.y + sR < box.min.y || sC.z + sR < box.min.z ||
				sC.x - sR > box.max.x || sC.y - sR > box.max.y || sC.z - sR > box.max.z)
				continue;

			R.push_back(S);
			if (bFirst) return;
		}

		// recurse
		float c_R = n_R / 2;
		for (u32 octant = 0; octant < 8; octant++)
		{
			if (0 == N->children[octant]) continue;
			Fvector c_C;
			c_C.mad(n_C, c_spatial_offset[octant], c_R);
			walk(R, N->children[octant], c_C, c_R);
			if (bFirst && !R.empty()) return;
		}
	}
};

void ISpatial_DB::q_box(xr_vector<ISpatialShared>& R, u32 _o, u32 _mask, const Fvector& _center, const Fvector& _size)
{
	PROF_EVENT(PROF_CAT(Scene));
	xrSRWLockGuard guard(&db_lock, true);
	if (!m_root)
		return;

	R.clear();

	spatial_box_walker W(this, _mask, _center, _size);
	W.bFirst = !!(_o&O_ONLYFIRST);
	W.walk(R, m_root, m_center, m_bounds);
}

void ISpatial_DB::q_sphere(xr_vector<ISpatialShared>& R, u32 _o, u32 _mask, const Fvector& _center, const float _radius)
{
	Fvector _size = {_radius, _radius, _radius};
	q_box(R, _o, _mask, _center, _size);
}
