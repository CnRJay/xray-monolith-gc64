#pragma once

// ============================================================================
// xrRenderDX12 — X-Ray Reflected Constant Buffer on DX12 Upload Ring
// ============================================================================
// Implements X-Ray's dx10ConstantBuffer interface directly over DX12's
// per-frame linear GPU upload ring (zero Map/Unmap stalls).

#include "dx12_common_types.h"
#include "../../xrCore/xr_resource.h"

struct R_constant;
struct R_constant_load;

class dx10ConstantBuffer : public xr_resource_named
{
public:
	dx10ConstantBuffer(ID3DShaderReflectionConstantBuffer* pTable);
	~dx10ConstantBuffer();

	bool Similar(dx10ConstantBuffer& _in);
	ID3DBuffer* GetBuffer() { return nullptr; }
	u32 GetSize() const { return m_uiBufferSize; }
	u32 GetAlignedSize() const { return m_alignedSize; }
	D3D12_GPU_VIRTUAL_ADDRESS GetGpuAddress() const { return m_gpuAddr; }

	void Flush();
	bool IsChanged() const { return m_bChanged; }

	// Plain buffer members
	void set(R_constant* C, R_constant_load& L, const Fmatrix& A);
	void set(R_constant* C, R_constant_load& L, const Fvector4& A);
	void set(R_constant* C, R_constant_load& L, float A);
	void set(R_constant* C, R_constant_load& L, int A);
	// Array buffer members
	void seta(R_constant* C, R_constant_load& L, u32 e, const Fmatrix& A);
	void seta(R_constant* C, R_constant_load& L, u32 e, const Fvector4& A);
	// Raw bytes over declared size (tail zeroed)
	void set_bytes(R_constant_load& L, const void* data, u32 bytes);

	void* AccessDirect(R_constant_load& L, u32 DataSize);

private:
	Fvector4* Access(u16 offset);
	void* RawData(u16 offset);
	void WriteChecked(u32 offset, const void* src, u32 bytes);

private:
	shared_str                     m_strBufferName;
	D3D_CBUFFER_TYPE               m_eBufferType = D3D_CT_CBUFFER;

	u32                            m_uiMembersCRC = 0;
	xr_vector<D3D_SHADER_TYPE_DESC> m_MembersList;
	xr_vector<shared_str>          m_MembersNames;

	u32                            m_uiBufferSize = 0;
	u32                            m_alignedSize = 256;
	void*                          m_pBufferData = nullptr;
	bool                           m_bChanged = true;

	D3D12_GPU_VIRTUAL_ADDRESS      m_gpuAddr = 0;
	uint64_t                       m_lastUploadFrame = 0xFFFFFFFFFFFFFFFFull;

	static const u32 lineSize = sizeof(Fvector4);

	dx10ConstantBuffer(const dx10ConstantBuffer&) = delete;
	dx10ConstantBuffer& operator=(const dx10ConstantBuffer&) = delete;
};

typedef resptr_core<dx10ConstantBuffer, resptr_base<dx10ConstantBuffer>> ref_cbuffer;
