#include "stdafx.h"
#include "dx12_buffer_utils.h"

namespace dx10BufferUtils
{
	HRESULT CreateVertexBuffer(ID3DVertexBuffer** ppBuffer, const void* pData, UINT DataSize, bool bImmutable)
	{
		if (!ppBuffer || DataSize == 0)
			return E_INVALIDARG;

		auto* buf = new xrDX12::CDx12Buffer();
		bool ok = false;
		if (bImmutable && pData)
			ok = buf->CreateStatic(pData, DataSize, L"xrDX12_VB");
		else
		{
			ok = buf->CreateDynamic(DataSize, L"xrDX12_DynVB");
			if (ok && pData)
				buf->UpdateDynamic(pData, DataSize);
		}

		if (!ok)
		{
			buf->Release();
			*ppBuffer = nullptr;
			return E_FAIL;
		}
		*ppBuffer = buf;
		return S_OK;
	}

	HRESULT CreateIndexBuffer(ID3DIndexBuffer** ppBuffer, const void* pData, UINT DataSize, bool bImmutable)
	{
		if (!ppBuffer || DataSize == 0)
			return E_INVALIDARG;

		auto* buf = new xrDX12::CDx12Buffer();
		bool ok = false;
		if (bImmutable && pData)
			ok = buf->CreateStatic(pData, DataSize, L"xrDX12_IB");
		else
		{
			ok = buf->CreateDynamic(DataSize, L"xrDX12_DynIB");
			if (ok && pData)
				buf->UpdateDynamic(pData, DataSize);
		}

		if (!ok)
		{
			buf->Release();
			*ppBuffer = nullptr;
			return E_FAIL;
		}
		*ppBuffer = buf;
		return S_OK;
	}

	HRESULT CreateConstantBuffer(ID3DBuffer** ppBuffer, UINT DataSize)
	{
		if (!ppBuffer || DataSize == 0)
			return E_INVALIDARG;

		const UINT aligned = (DataSize + 255u) & ~255u;
		auto* buf = new xrDX12::CDx12Buffer();
		if (!buf->CreateDynamic(aligned, L"xrDX12_CB"))
		{
			buf->Release();
			*ppBuffer = nullptr;
			return E_FAIL;
		}
		*ppBuffer = buf;
		return S_OK;
	}

	u64 ConvertVertexDeclaration(const xr_vector<D3DVERTEXELEMENT9>& declIn,
	                              xr_vector<D3D_INPUT_ELEMENT_DESC>& declOut)
	{
		std::vector<D3D12_INPUT_ELEMENT_DESC> tmp;
		uint32_t stride = 0;
		const u64 hash = xrDX12::ConvertVertexDeclaration(declIn.data(), tmp, stride);
		declOut.resize(tmp.size());
		for (size_t i = 0; i < tmp.size(); ++i)
			declOut[i] = tmp[i];
		return hash;
	}
}
