#ifndef	dx10ConstantBuffer_impl_included
#define	dx10ConstantBuffer_impl_included
#pragma once

#include <immintrin.h>

extern int ps_r4_cbuffer_skip_unchanged;

namespace dx10_constant_buffer_detail
{
ICF bool equal_16_bytes(const BYTE* left, const BYTE* right)
{
	const __m128i difference = _mm_xor_si128(
		_mm_loadu_si128(reinterpret_cast<const __m128i*>(left)),
		_mm_loadu_si128(reinterpret_cast<const __m128i*>(right)));
	return _mm_testz_si128(difference, difference) != 0;
}

#if defined(__AVX__)
ICF bool equal_32_bytes(const BYTE* left, const BYTE* right)
{
	const __m256i difference = _mm256_castps_si256(_mm256_xor_ps(
		_mm256_loadu_ps(reinterpret_cast<const float*>(left)),
		_mm256_loadu_ps(reinterpret_cast<const float*>(right))));
	return _mm256_testz_si256(difference, difference) != 0;
}
#else
ICF bool equal_32_bytes(const BYTE* left, const BYTE* right)
{
	return equal_16_bytes(left, right) && equal_16_bytes(left + 16, right + 16);
}
#endif

template <typename T>
ICF T load_unaligned(const BYTE* source)
{
	T value;
	CopyMemory(&value, source, sizeof(value));
	return value;
}

ICF bool equal_data(const BYTE* left, const BYTE* right, u32 size)
{
	if (left == right)
		return true;

	switch (size)
	{
	case 4:
		return load_unaligned<u32>(left) == load_unaligned<u32>(right);
	case 8:
		return load_unaligned<u64>(left) == load_unaligned<u64>(right);
	case 12:
		return load_unaligned<u64>(left) == load_unaligned<u64>(right) &&
			load_unaligned<u32>(left + 8) == load_unaligned<u32>(right + 8);
	case 16:
		return equal_16_bytes(left, right);
	case 32:
		return equal_32_bytes(left, right);
	case 48:
		return equal_32_bytes(left, right) && equal_16_bytes(left + 32, right + 32);
	case 64:
		return equal_32_bytes(left, right) && equal_32_bytes(left + 32, right + 32);
	default:
		return memcmp(left, right, size) == 0;
	}
}
} // namespace dx10_constant_buffer_detail

IC void* dx10ConstantBuffer::RawData(u16 offset)
{
	VERIFY(offset < (int)m_uiBufferSize);
	return ((BYTE*)m_pBufferData) + offset;
}

IC Fvector4* dx10ConstantBuffer::Access(u16 offset)
{
	m_bChanged = true;
	return (Fvector4*)RawData(offset);
}

IC void dx10ConstantBuffer::WriteChecked(u32 offset, const void* src, u32 bytes)
{
	VERIFY(offset + bytes <= m_uiBufferSize);
	BYTE* dst = ((BYTE*)m_pBufferData) + offset;
	if (!m_bChanged && ps_r4_cbuffer_skip_unchanged &&
		dx10_constant_buffer_detail::equal_data(dst, static_cast<const BYTE*>(src), bytes))
	{
		return;
	}
	CopyMemory(dst, src, bytes);
	m_bChanged = true;
}

template <u32 Size>
ICF void dx10ConstantBuffer::WriteCheckedFixed(u32 offset, const void* src)
{
	VERIFY(offset + Size <= m_uiBufferSize);
	BYTE* dst = ((BYTE*)m_pBufferData) + offset;
	if (!m_bChanged && ps_r4_cbuffer_skip_unchanged &&
		dx10_constant_buffer_detail::equal_data(dst, static_cast<const BYTE*>(src), Size))
	{
		return;
	}
	CopyMemory(dst, src, Size);
	m_bChanged = true;
}

IC void dx10ConstantBuffer::set(R_constant* C, R_constant_load& L, const Fmatrix& A)
{
	VERIFY(RC_float == C->type);

	Fvector4 rows[4];
	switch (L.cls)
	{
	case RC_2x4:
		rows[0].set(A._11, A._21, A._31, A._41);
		rows[1].set(A._12, A._22, A._32, A._42);
		WriteCheckedFixed<2 * lineSize>((u32)L.index, rows);
		return;
	case RC_3x4:
		rows[0].set(A._11, A._21, A._31, A._41);
		rows[1].set(A._12, A._22, A._32, A._42);
		rows[2].set(A._13, A._23, A._33, A._43);
		WriteCheckedFixed<3 * lineSize>((u32)L.index, rows);
		return;
	case RC_4x4:
		rows[0].set(A._11, A._21, A._31, A._41);
		rows[1].set(A._12, A._22, A._32, A._42);
		rows[2].set(A._13, A._23, A._33, A._43);
		rows[3].set(A._14, A._24, A._34, A._44);
		WriteCheckedFixed<4 * lineSize>((u32)L.index, rows);
		return;
	default:
#ifdef DEBUG
		Debug.fatal(DEBUG_INFO, "Invalid constant run-time-type for '%s'", *C->name);
#else
		NODEFAULT;
#endif
	}
}

IC void dx10ConstantBuffer::set(R_constant* C, R_constant_load& L, const Fvector4& A)
{
	VERIFY(RC_float == C->type);
	VERIFY(RC_1x4 == L.cls || RC_1x3 == L.cls || RC_1x2 == L.cls || RC_1x1 == L.cls);

	switch (L.cls)
	{
	case RC_1x1: WriteCheckedFixed<sizeof(float)>((u32)L.index, &A[0]); return;
	case RC_1x2: WriteCheckedFixed<2 * sizeof(float)>((u32)L.index, &A[0]); return;
	case RC_1x3: WriteCheckedFixed<3 * sizeof(float)>((u32)L.index, &A[0]); return;
	case RC_1x4: WriteCheckedFixed<4 * sizeof(float)>((u32)L.index, &A[0]); return;
	default: WriteCheckedFixed<4 * sizeof(float)>((u32)L.index, &A[0]); return;
	}
}

IC void dx10ConstantBuffer::set(R_constant* C, R_constant_load& L, float A)
{
	VERIFY(RC_float == C->type);
	VERIFY(RC_1x1 == L.cls);
	WriteCheckedFixed<sizeof(float)>((u32)L.index, &A);
}

IC void dx10ConstantBuffer::set(R_constant* C, R_constant_load& L, int A)
{
	VERIFY(RC_int == C->type);
	VERIFY(RC_1x1 == L.cls);
	WriteCheckedFixed<sizeof(int)>((u32)L.index, &A);
}

IC void dx10ConstantBuffer::seta(R_constant* C, R_constant_load& L, u32 e, const Fmatrix& A)
{
	VERIFY(RC_float == C->type);
	Fvector4 rows[4];
	switch (L.cls)
	{
	case RC_2x4:
		rows[0].set(A._11, A._21, A._31, A._41);
		rows[1].set(A._12, A._22, A._32, A._42);
		WriteCheckedFixed<2 * lineSize>((u32)L.index + 2 * lineSize * e, rows);
		return;
	case RC_3x4:
		rows[0].set(A._11, A._21, A._31, A._41);
		rows[1].set(A._12, A._22, A._32, A._42);
		rows[2].set(A._13, A._23, A._33, A._43);
		WriteCheckedFixed<3 * lineSize>((u32)L.index + 3 * lineSize * e, rows);
		return;
	case RC_4x4:
		rows[0].set(A._11, A._21, A._31, A._41);
		rows[1].set(A._12, A._22, A._32, A._42);
		rows[2].set(A._13, A._23, A._33, A._43);
		rows[3].set(A._14, A._24, A._34, A._44);
		WriteCheckedFixed<4 * lineSize>((u32)L.index + 4 * lineSize * e, rows);
		return;
	default:
#ifdef DEBUG
		Debug.fatal(DEBUG_INFO, "Invalid constant run-time-type for '%s'", *C->name);
#else
		NODEFAULT;
#endif
	}
}

IC void dx10ConstantBuffer::seta(R_constant* C, R_constant_load& L, u32 e, const Fvector4& A)
{
	VERIFY(RC_float == C->type);
	VERIFY(RC_1x4 == L.cls || RC_1x3 == L.cls || RC_1x2 == L.cls);

	WriteCheckedFixed<lineSize>((u32)L.index + lineSize * e, &A[0]);
}

IC void dx10ConstantBuffer::set_bytes(R_constant_load& L, const void* data, u32 bytes)
{
	VERIFY((u32)L.index + L.size <= m_uiBufferSize);
	BYTE* it = (BYTE*)RawData(L.index);
	const u32 copied = _min(bytes, L.size);
	const u32 tail = L.size - copied;
	if (!m_bChanged && ps_r4_cbuffer_skip_unchanged)
	{
		bool same = (copied == 0 || dx10_constant_buffer_detail::equal_data(it, static_cast<const BYTE*>(data), copied));
		if (same && tail > 0)
		{
			for (u32 i = 0; i < tail; ++i)
			{
				if (it[copied + i] != 0)
				{
					same = false;
					break;
				}
			}
		}
		if (same)
			return;
	}
	if (copied > 0)
		CopyMemory(it, data, copied);
	if (tail > 0)
		ZeroMemory(it + copied, tail);
	m_bChanged = true;
}

IC void* dx10ConstantBuffer::AccessDirect(R_constant_load& L, u32 DataSize)
{
	VERIFY(L.index < (int)m_uiBufferSize);
	BYTE* res = ((BYTE*)m_pBufferData) + L.index;

	if ((u32)L.index + DataSize <= m_uiBufferSize)
	{
		m_bChanged = true;
		return res;
	}
	else return 0;
}

IC bool dx10ConstantBuffer::WriteDirectChecked(R_constant_load& L, const void* src, u32 DataSize)
{
	if ((u32)L.index + DataSize > m_uiBufferSize)
		return false;
	WriteChecked((u32)L.index, src, DataSize);
	return true;
}

#endif	//	dx10ConstantBuffer_impl_included
