#pragma once

// ============================================================================
// xrRenderDX12 — Buffer Utilities Compatibility Facade (Zero DX11)
// ============================================================================
// Implements dx10BufferUtils::* directly on top of xrDX12::CDx12Buffer so
// shared X-Ray visual/skin/particle/resource loaders work natively on DX12.

#include "dx12_common_types.h"

namespace dx10BufferUtils
{
	HRESULT CreateVertexBuffer(ID3DVertexBuffer** ppBuffer, const void* pData, UINT DataSize, bool bImmutable = true);
	HRESULT CreateIndexBuffer(ID3DIndexBuffer** ppBuffer, const void* pData, UINT DataSize, bool bImmutable = true);
	HRESULT CreateConstantBuffer(ID3DBuffer** ppBuffer, UINT DataSize);
	void ConvertVertexDeclaration(const xr_vector<D3DVERTEXELEMENT9>& declIn,
	                              xr_vector<D3D_INPUT_ELEMENT_DESC>& declOut);
}
