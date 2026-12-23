#pragma once

// UV units per metre of a mesh, for picking texture mips by size on screen.
// Takes the most stretched direction of each triangle and returns the value only 10% of the
// surface is below, so the parts that need the sharpest texture decide. 0 = unknown.
template <class GetPos, class GetUV>
float MeasureUvDensity(const u16* idx, u32 idxCount, u32 vertCount, GetPos pos, GetUV uv)
{
	constexpr int kPerOctave = 4, kBuckets = 24 * kPerOctave, kBias = 14; // 2^-14 .. 2^10
	float area[kBuckets]{}, total = 0.f;
	for (u32 i = 0; i + 2 < idxCount; i += 3)
	{
		if (idx[i] >= vertCount || idx[i + 1] >= vertCount || idx[i + 2] >= vertCount)
			return 0.f;
		const Fvector p0 = pos(idx[i]);
		const Fvector2 t0 = uv(idx[i]), t1 = uv(idx[i + 1]), t2 = uv(idx[i + 2]);
		Fvector e1, e2, n;
		e1.sub(pos(idx[i + 1]), p0);
		e2.sub(pos(idx[i + 2]), p0);
		n.crossproduct(e1, e2);
		const float dblArea = n.magnitude(), len = e1.magnitude();
		if (!(dblArea > 1e-9f))
			continue;
		// the triangle in its own plane: e1 = (len, 0), e2 = (x, h), and the UV change along both axes
		const float x = e2.dotproduct(e1) / len, h = dblArea / len;
		const float ux = (t1.x - t0.x) / len, vx = (t1.y - t0.y) / len;
		const float uy = (t2.x - t0.x - ux * x) / h, vy = (t2.y - t0.y - vx * x) / h;
		// smallest singular value of that 2x2 matrix
		const float a = ux * ux + vx * vx, b = ux * uy + vx * vy, c = uy * uy + vy * vy;
		const float s2 = 0.5f * (a + c - _sqrt((a - c) * (a - c) + 4.f * b * b));
		const int bucket = s2 > 0.f ? int(floorf((0.5f * log2f(s2) + kBias) * kPerOctave)) : 0;
		area[clampr(bucket, 0, kBuckets - 1)] += dblArea;
		total += dblArea;
	}
	float sum = 0.f;
	for (int i = 0; i < kBuckets; ++i)
		if ((sum += area[i]) > total * 0.1f)
			return i ? exp2f(float(i) / kPerOctave - kBias) : 0.f;
	return 0.f;
}
