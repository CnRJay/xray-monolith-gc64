#include "stdafx.h"
#include "dx12_cbuffer_compat.h"
#include "dx12_device.h"
#include "dx12_allocator.h"
#include "../xrRender/r_constants.h"
#include "../xrRender/ResourceManager.h"

extern int ps_r4_cbuffer_skip_unchanged;

dx10ConstantBuffer::dx10ConstantBuffer(ID3DShaderReflectionConstantBuffer* pTable)
{
	D3D_SHADER_BUFFER_DESC desc{};
	R_CHK(pTable->GetDesc(&desc));

	m_strBufferName = desc.Name ? desc.Name : "$Globals";
	m_eBufferType = desc.Type;
	m_uiBufferSize = desc.Size;
	m_alignedSize = (std::max(desc.Size, 16u) + 255u) & ~255u;

	m_pBufferData = xr_malloc(m_alignedSize);
	ZeroMemory(m_pBufferData, m_alignedSize);

	m_MembersList.resize(desc.Variables);
	m_MembersNames.resize(desc.Variables);
	for (UINT i = 0; i < desc.Variables; ++i)
	{
		ID3DShaderReflectionVariable* pVar = pTable->GetVariableByIndex(i);
		D3D_SHADER_VARIABLE_DESC vdesc{};
		R_CHK(pVar->GetDesc(&vdesc));
		ID3DShaderReflectionType* pType = pVar->GetType();
		D3D_SHADER_TYPE_DESC tdesc{};
		R_CHK(pType->GetDesc(&tdesc));
		m_MembersList[i] = tdesc;
		m_MembersNames[i] = vdesc.Name ? vdesc.Name : "";
	}

	m_uiMembersCRC = crc32(m_MembersList.data(), static_cast<u32>(m_MembersList.size() * sizeof(D3D_SHADER_TYPE_DESC)));
	m_bChanged = true;
}

dx10ConstantBuffer::~dx10ConstantBuffer()
{
	if (m_pBufferData)
	{
		xr_free(m_pBufferData);
		m_pBufferData = nullptr;
	}
}

bool dx10ConstantBuffer::Similar(dx10ConstantBuffer& _in)
{
	if (m_strBufferName != _in.m_strBufferName) return false;
	if (m_eBufferType != _in.m_eBufferType) return false;
	if (m_uiBufferSize != _in.m_uiBufferSize) return false;
	if (m_uiMembersCRC != _in.m_uiMembersCRC) return false;
	if (m_MembersList.size() != _in.m_MembersList.size()) return false;
	for (size_t i = 0; i < m_MembersList.size(); ++i)
	{
		if (memcmp(&m_MembersList[i], &_in.m_MembersList[i], sizeof(D3D_SHADER_TYPE_DESC)) != 0)
			return false;
		if (m_MembersNames[i] != _in.m_MembersNames[i])
			return false;
	}
	return true;
}

void dx10ConstantBuffer::Flush()
{
	auto& dev = xrDX12::CDx12Device::Instance();
	if (!dev.IsFrameActive() || !m_pBufferData)
		return;

	const uint64_t frameId = dev.GetGlobalFrameNumber();
	if (!m_bChanged && m_gpuAddr != 0 && m_lastUploadFrame == frameId)
		return;

	const xrDX12::SUploadSlice slice = xrDX12::CDx12Allocator::Instance().AllocateUpload(
		dev.GetFrameIndex(), m_alignedSize, 256);
	if (!slice.IsValid())
	{
		m_gpuAddr = 0;
		return;
	}

	memcpy(slice.cpuPtr, m_pBufferData, m_alignedSize);
	m_gpuAddr = slice.gpuAddr;
	m_lastUploadFrame = frameId;
	m_bChanged = false;
}

void* dx10ConstantBuffer::RawData(u16 offset)
{
	VERIFY(offset < m_uiBufferSize);
	return static_cast<BYTE*>(m_pBufferData) + offset;
}

Fvector4* dx10ConstantBuffer::Access(u16 offset)
{
	m_bChanged = true;
	return reinterpret_cast<Fvector4*>(RawData(offset));
}

void dx10ConstantBuffer::WriteChecked(u32 offset, const void* src, u32 bytes)
{
	if (offset + bytes > m_alignedSize)
		return;
	BYTE* dst = static_cast<BYTE*>(m_pBufferData) + offset;
	if (m_bChanged || !ps_r4_cbuffer_skip_unchanged)
	{
		CopyMemory(dst, src, bytes);
		m_bChanged = true;
	}
	else if (memcmp(dst, src, bytes) != 0)
	{
		CopyMemory(dst, src, bytes);
		m_bChanged = true;
	}
}

void dx10ConstantBuffer::set(R_constant* C, R_constant_load& L, const Fmatrix& A)
{
	VERIFY(RC_float == C->type);
	Fvector4 rows[4];
	u32 rowCount = 0;
	switch (L.cls)
	{
	case RC_2x4:
		rows[0].set(A._11, A._21, A._31, A._41);
		rows[1].set(A._12, A._22, A._32, A._42);
		rowCount = 2;
		break;
	case RC_3x4:
		rows[0].set(A._11, A._21, A._31, A._41);
		rows[1].set(A._12, A._22, A._32, A._42);
		rows[2].set(A._13, A._23, A._33, A._43);
		rowCount = 3;
		break;
	case RC_4x4:
		rows[0].set(A._11, A._21, A._31, A._41);
		rows[1].set(A._12, A._22, A._32, A._42);
		rows[2].set(A._13, A._23, A._33, A._43);
		rows[3].set(A._14, A._24, A._34, A._44);
		rowCount = 4;
		break;
	default:
		return;
	}
	WriteChecked(static_cast<u32>(L.index), rows, rowCount * lineSize);
}

void dx10ConstantBuffer::set(R_constant* C, R_constant_load& L, const Fvector4& A)
{
	VERIFY(RC_float == C->type);
	u32 count = 4;
	switch (L.cls)
	{
	case RC_1x1: count = 1; break;
	case RC_1x2: count = 2; break;
	case RC_1x3: count = 3; break;
	case RC_1x4: count = 4; break;
	default: break;
	}
	WriteChecked(static_cast<u32>(L.index), &A[0], count * sizeof(float));
}

void dx10ConstantBuffer::set(R_constant* C, R_constant_load& L, float A)
{
	VERIFY(RC_float == C->type);
	if (static_cast<u32>(L.index) + sizeof(float) > m_alignedSize)
		return;
	WriteChecked(static_cast<u32>(L.index), &A, sizeof(float));
}

void dx10ConstantBuffer::set(R_constant* C, R_constant_load& L, int A)
{
	VERIFY(RC_int == C->type || RC_uint == C->type || RC_bool == C->type);
	if (static_cast<u32>(L.index) + sizeof(int) > m_alignedSize)
		return;
	WriteChecked(static_cast<u32>(L.index), &A, sizeof(int));
}

void dx10ConstantBuffer::seta(R_constant* C, R_constant_load& L, u32 e, const Fmatrix& A)
{
	VERIFY(RC_float == C->type);
	Fvector4 rows[4];
	u32 rowCount = 0;
	switch (L.cls)
	{
	case RC_2x4:
		rows[0].set(A._11, A._21, A._31, A._41);
		rows[1].set(A._12, A._22, A._32, A._42);
		rowCount = 2;
		break;
	case RC_3x4:
		rows[0].set(A._11, A._21, A._31, A._41);
		rows[1].set(A._12, A._22, A._32, A._42);
		rows[2].set(A._13, A._23, A._33, A._43);
		rowCount = 3;
		break;
	case RC_4x4:
		rows[0].set(A._11, A._21, A._31, A._41);
		rows[1].set(A._12, A._22, A._32, A._42);
		rows[2].set(A._13, A._23, A._33, A._43);
		rows[3].set(A._14, A._24, A._34, A._44);
		rowCount = 4;
		break;
	default:
		return;
	}
	const u32 base = static_cast<u32>(L.index) + rowCount * lineSize * e;
	WriteChecked(base, rows, rowCount * lineSize);
}

void dx10ConstantBuffer::seta(R_constant* C, R_constant_load& L, u32 e, const Fvector4& A)
{
	VERIFY(RC_float == C->type);
	const u32 base = static_cast<u32>(L.index) + lineSize * e;
	WriteChecked(base, &A[0], lineSize);
}

void dx10ConstantBuffer::set_bytes(R_constant_load& L, const void* data, u32 bytes)
{
	const u32 copy = (bytes < L.size) ? bytes : L.size;
	if (copy > 0 && data)
		WriteChecked(static_cast<u32>(L.index), data, copy);
	if (L.size > copy)
	{
		const u32 tail = L.size - copy;
		if (static_cast<u32>(L.index) + copy + tail <= m_alignedSize)
		{
			BYTE* dst = static_cast<BYTE*>(m_pBufferData) + static_cast<u32>(L.index) + copy;
			bool anyNonZero = false;
			for (u32 i = 0; i < tail; ++i)
			{
				if (dst[i] != 0) { anyNonZero = true; break; }
			}
			if (anyNonZero)
			{
				ZeroMemory(dst, tail);
				m_bChanged = true;
			}
		}
	}
}

void* dx10ConstantBuffer::AccessDirect(R_constant_load& L, u32 DataSize)
{
	if (static_cast<u32>(L.index) + DataSize > m_alignedSize)
		return nullptr;
	m_bChanged = true;
	return static_cast<BYTE*>(m_pBufferData) + static_cast<u32>(L.index);
}
