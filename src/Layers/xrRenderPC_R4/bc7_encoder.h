#pragma once

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstring>

// Small BC7 encoder for the background texture cache. Per 4x4 block it tries
//   mode 6: one RGBA line, 16 steps     - most blocks
//   mode 5: three channels + a separate one, 4 steps each - bumps and gloss that do not follow the colour
//   mode 1: two RGB lines, 8 steps      - opaque blocks with an edge between two colours
// and keeps the one with the smallest squared error.
namespace bc7
{
	struct Bits
	{
		uint64_t v[2]{};
		uint32_t pos = 0;
		void Put(uint32_t value, uint32_t count)
		{
			v[pos >> 6] |= uint64_t(value) << (pos & 63);
			if ((pos & 63) + count > 64)
				v[1] |= uint64_t(value) >> (64 - (pos & 63));
			pos += count;
		}
	};

	inline const int* Weights(int bits)
	{
		static const int w2[]{ 0, 21, 43, 64 };
		static const int w3[]{ 0, 9, 18, 27, 37, 46, 55, 64 };
		static const int w4[]{ 0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64 };
		return bits == 2 ? w2 : bits == 3 ? w3 : w4;
	}

	// One line through a set of pixels
	struct Line
	{
		int q[2][4]{};   // quantised endpoints, without the p-bit
		int p[2]{};      // p-bits
		uint8_t idx[16]{};
		int err = INT32_MAX;
	};

	enum EPBit { NoPBit, SharedPBit, UniquePBit };

	// px: 16 pixels of 4 floats. mask: which pixels belong to the line. Uses channels [c0, c1).
	inline Line FitLine(const float (*px)[4], uint32_t mask, int c0, int c1, int endBits, EPBit pMode, int idxBits)
	{
		int list[16], n = 0;
		for (int i = 0; i < 16; ++i)
			if (mask >> i & 1)
				list[n++] = i;

		float mean[4]{}, cov[4][4]{}, axis[4]{};
		for (int k = 0; k < n; ++k)
			for (int c = c0; c < c1; ++c)
				mean[c] += px[list[k]][c];
		for (int c = c0; c < c1; ++c)
			mean[c] /= float(n);
		for (int k = 0; k < n; ++k)
			for (int a = c0; a < c1; ++a)
				for (int b = c0; b < c1; ++b)
					cov[a][b] += (px[list[k]][a] - mean[a]) * (px[list[k]][b] - mean[b]);

		// principal axis: start from the channel that varies most, then power iterations
		int widest = c0;
		for (int c = c0; c < c1; ++c)
			if (cov[c][c] > cov[widest][widest])
				widest = c;
		for (int c = c0; c < c1; ++c)
			axis[c] = cov[widest][c];
		for (int it = 0; it < 6; ++it)
		{
			float next[4]{}, peak = 0.f;
			for (int a = c0; a < c1; ++a)
			{
				for (int b = c0; b < c1; ++b)
					next[a] += cov[a][b] * axis[b];
				peak = std::max(peak, std::fabs(next[a]));
			}
			if (peak <= 1e-6f)
				break;
			for (int c = c0; c < c1; ++c)
				axis[c] = next[c] / peak;
		}
		float len2 = 0.f, lo = 0.f, hi = 0.f;
		for (int c = c0; c < c1; ++c)
			len2 += axis[c] * axis[c];
		if (len2 > 1e-12f)
		{
			lo = FLT_MAX, hi = -FLT_MAX;
			for (int k = 0; k < n; ++k)
			{
				float t = 0.f;
				for (int c = c0; c < c1; ++c)
					t += (px[list[k]][c] - mean[c]) * axis[c];
				lo = std::min(lo, t / len2);
				hi = std::max(hi, t / len2);
			}
		}
		float end[2][4]{};
		for (int c = c0; c < c1; ++c)
		{
			end[0][c] = mean[c] + axis[c] * lo;
			end[1][c] = mean[c] + axis[c] * hi;
		}

		const int* weights = Weights(idxBits);
		const int steps = (1 << idxBits) - 1, maxQ = (1 << endBits) - 1;
		const int fullBits = endBits + (pMode != NoPBit);
		const auto expand = [&](int q, int p)
		{
			const int v = pMode != NoPBit ? (q << 1) | p : q;
			return fullBits == 8 ? v : (v << (8 - fullBits)) | (v >> (2 * fullBits - 8));
		};
		const auto quant = [&](float v, int p)
		{
			const float full = v * float((1 << fullBits) - 1) / 255.f;
			return std::clamp(int(pMode != NoPBit ? (full - float(p)) * 0.5f + 0.5f : full + 0.5f), 0, maxQ);
		};

		Line best;
		for (int pass = 0; pass < 3; ++pass)
		{
			Line cur;
			float perr[2][2]{};
			for (int e = 0; e < 2; ++e)
				for (int p = 0; p < 2; ++p)
					for (int c = c0; c < c1; ++c)
					{
						const float d = float(expand(quant(end[e][c], p), p)) - end[e][c];
						perr[e][p] += d * d;
					}
			if (pMode == SharedPBit)
				cur.p[0] = cur.p[1] = perr[0][1] + perr[1][1] < perr[0][0] + perr[1][0];
			else if (pMode == UniquePBit)
				for (int e = 0; e < 2; ++e)
					cur.p[e] = perr[e][1] < perr[e][0];

			int pal[16][4]{};
			float dir[4]{}, dirLen = 0.f;
			int ex[2][4]{};
			for (int c = c0; c < c1; ++c)
			{
				for (int e = 0; e < 2; ++e)
					ex[e][c] = expand(cur.q[e][c] = quant(end[e][c], cur.p[e]), cur.p[e]);
				dir[c] = float(ex[1][c] - ex[0][c]);
				dirLen += dir[c] * dir[c];
			}
			for (int s = 0; s <= steps; ++s)
				for (int c = c0; c < c1; ++c)
					pal[s][c] = (ex[0][c] * (64 - weights[s]) + ex[1][c] * weights[s] + 32) >> 6;

			cur.err = 0;
			for (int k = 0; k < n; ++k)
			{
				const float* v = px[list[k]];
				float t = 0.f;
				for (int c = c0; c < c1; ++c)
					t += (v[c] - float(ex[0][c])) * dir[c];
				const int s = dirLen > 0.f ? std::clamp(int(t / dirLen * float(steps) + 0.5f), 0, steps) : 0;
				cur.idx[list[k]] = uint8_t(s);
				for (int c = c0; c < c1; ++c)
				{
					const int d = pal[s][c] - int(v[c]);
					cur.err += d * d;
				}
			}
			if (cur.err < best.err)
				best = cur;
			else
				break;
			if (best.err == 0)
				break;

			// least squares: the endpoints that suit these indices best
			float aa = 0.f, ab = 0.f, bb = 0.f, va[4]{}, vb[4]{};
			for (int k = 0; k < n; ++k)
			{
				const float b = float(weights[cur.idx[list[k]]]) / 64.f, a = 1.f - b;
				aa += a * a, ab += a * b, bb += b * b;
				for (int c = c0; c < c1; ++c)
					va[c] += a * px[list[k]][c], vb[c] += b * px[list[k]][c];
			}
			const float det = aa * bb - ab * ab;
			if (std::fabs(det) < 1e-4f)
				break;
			for (int c = c0; c < c1; ++c)
			{
				end[0][c] = std::clamp((va[c] * bb - vb[c] * ab) / det, 0.f, 255.f);
				end[1][c] = std::clamp((vb[c] * aa - va[c] * ab) / det, 0.f, 255.f);
			}
		}
		return best;
	}

	// The first index of a line is stored without its top bit, swap the ends when that bit is set
	inline void FixAnchor(Line& l, int anchor, uint32_t mask, int idxBits)
	{
		if (l.idx[anchor] >> (idxBits - 1) == 0)
			return;
		std::swap(l.q[0], l.q[1]);
		std::swap(l.p[0], l.p[1]);
		for (int i = 0; i < 16; ++i)
			if (mask >> i & 1)
				l.idx[i] = uint8_t((1 << idxBits) - 1 - l.idx[i]);
	}

	// rgba: 16 pixels, out: 16 bytes. Returns the squared error of the block over all channels.
	inline int EncodeBlock(const uint8_t* rgba, uint8_t* out)
	{
		float px[16][4];
		bool opaque = true;
		for (int i = 0; i < 16; ++i)
		{
			for (int c = 0; c < 4; ++c)
				px[i][c] = float(rgba[i * 4 + c]);
			opaque &= rgba[i * 4 + 3] == 255;
		}

		constexpr int kGood = 64; // half a step per channel, nothing left to gain
		Line best6 = FitLine(px, 0xffff, 0, 4, 7, UniquePBit, 4);
		int err = best6.err, mode = 6;

		Line rgb5, a5;
		int rot5 = 0;
		if (err > kGood)
			for (int rot = 0; rot < 4; ++rot)
			{
				float r[16][4];
				std::memcpy(r, px, sizeof(r));
				if (rot)
					for (auto& v : r)
						std::swap(v[3], v[rot - 1]);
				const Line a = FitLine(r, 0xffff, 3, 4, 8, NoPBit, 2);
				if (a.err >= err)
					continue;
				const Line rgb = FitLine(r, 0xffff, 0, 3, 7, NoPBit, 2);
				if (a.err + rgb.err < err)
					err = a.err + rgb.err, mode = 5, rot5 = rot, rgb5 = rgb, a5 = a;
			}

		// the first 16 two-colour shapes, pixel 15 always belongs to the second line
		static const uint16_t shapes[16]{ 0xCCCC, 0x8888, 0xEEEE, 0xECC8, 0xC880, 0xFEEC, 0xFEC8, 0xEC80,
			0xC800, 0xFFEC, 0xFE80, 0xE800, 0xFFE8, 0xFF00, 0xFFF0, 0xF000 };
		Line one[2];
		int shape1 = 0;
		if (err > kGood && opaque)
		{
			// the shapes that split the block into the two tightest groups
			std::pair<float, int> order[16];
			for (int s = 0; s < 16; ++s)
			{
				float sum[2][3]{}, sq = 0.f;
				int cnt[2]{};
				for (int i = 0; i < 16; ++i)
				{
					const int g = shapes[s] >> i & 1;
					++cnt[g];
					for (int c = 0; c < 3; ++c)
						sum[g][c] += px[i][c], sq += px[i][c] * px[i][c];
				}
				for (int g = 0; g < 2; ++g)
					for (int c = 0; c < 3; ++c)
						sq -= sum[g][c] * sum[g][c] / float(cnt[g]);
				order[s] = { sq, s };
			}
			std::partial_sort(order, order + 4, order + 16);
			for (int k = 0; k < 4; ++k)
			{
				const uint32_t mask = shapes[order[k].second];
				const Line l0 = FitLine(px, ~mask & 0xffff, 0, 3, 6, SharedPBit, 3);
				if (l0.err >= err)
					continue;
				const Line l1 = FitLine(px, mask, 0, 3, 6, SharedPBit, 3);
				if (l0.err + l1.err < err)
					err = l0.err + l1.err, mode = 1, shape1 = order[k].second, one[0] = l0, one[1] = l1;
			}
		}

		Bits b;
		if (mode == 6)
		{
			FixAnchor(best6, 0, 0xffff, 4);
			b.Put(1u << 6, 7);
			for (int c = 0; c < 4; ++c)
				for (int e = 0; e < 2; ++e)
					b.Put(best6.q[e][c], 7);
			b.Put(best6.p[0], 1);
			b.Put(best6.p[1], 1);
			for (int i = 0; i < 16; ++i)
				b.Put(best6.idx[i], i ? 4 : 3);
		}
		else if (mode == 5)
		{
			FixAnchor(rgb5, 0, 0xffff, 2);
			FixAnchor(a5, 0, 0xffff, 2);
			b.Put(1u << 5, 6);
			b.Put(rot5, 2);
			for (int c = 0; c < 3; ++c)
				for (int e = 0; e < 2; ++e)
					b.Put(rgb5.q[e][c], 7);
			b.Put(a5.q[0][3], 8);
			b.Put(a5.q[1][3], 8);
			for (int i = 0; i < 16; ++i)
				b.Put(rgb5.idx[i], i ? 2 : 1);
			for (int i = 0; i < 16; ++i)
				b.Put(a5.idx[i], i ? 2 : 1);
		}
		else
		{
			const uint32_t mask = shapes[shape1];
			FixAnchor(one[0], 0, ~mask & 0xffff, 3);
			FixAnchor(one[1], 15, mask, 3);
			b.Put(1u << 1, 2);
			b.Put(shape1, 6);
			for (int c = 0; c < 3; ++c)
				for (int s = 0; s < 2; ++s)
					for (int e = 0; e < 2; ++e)
						b.Put(one[s].q[e][c], 6);
			b.Put(one[0].p[0], 1);
			b.Put(one[1].p[0], 1);
			for (int i = 0; i < 16; ++i)
				b.Put(one[mask >> i & 1].idx[i], i == 0 || i == 15 ? 2 : 3);
		}
		std::memcpy(out, b.v, 16);
		return err;
	}
}
