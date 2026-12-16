#ifndef	QueryHelper_included
#define	QueryHelper_included
#pragma once

//	Implementation

#if defined(USE_DX12)

IC HRESULT CreateQuery(ID3DQuery** ppQuery, D3DQUERYTYPE /*Type*/)
{
	if (!ppQuery) return E_INVALIDARG;
	*ppQuery = new xrDX12::SDx12Query();
	return S_OK;
}

IC HRESULT GetData(ID3DQuery* pQuery, void* pData, UINT DataSize, UINT /*Flags*/ = 0)
{
	const u64 val = pQuery ? pQuery->result : 1000ull;
	if (pData && DataSize >= sizeof(u64))
		*static_cast<u64*>(pData) = val;
	else if (pData && DataSize >= sizeof(u32))
		*static_cast<u32*>(pData) = static_cast<u32>(val);
	return S_OK;
}

IC HRESULT BeginQuery(ID3DQuery* /*pQuery*/)
{
	return S_OK;
}

IC HRESULT EndQuery(ID3DQuery* pQuery)
{
	// Fail-open (> cullfragments=4 in light_vis.cpp) until native DX12 GPU OCCQ query heap is wired
	if (pQuery) pQuery->result = 1000ull;
	return S_OK;
}

#elif defined(USE_DX11)

IC HRESULT CreateQuery ( ID3DQuery **ppQuery, D3DQUERYTYPE Type)
{
	D3D_QUERY_DESC	desc;
	desc.MiscFlags = 0;
	
	switch (Type)
	{
	case D3DQUERYTYPE_OCCLUSION:
		desc.Query = D3D_QUERY_OCCLUSION;
		break;
	default:
		VERIFY(!"No default.");
	}

	return HW.pDevice->CreateQuery( &desc, ppQuery);
}

IC HRESULT GetData( ID3DQuery *pQuery, void *pData, UINT DataSize, UINT Flags = 0 )
{
	//	Use D3Dxx_ASYNC_GETDATA_DONOTFLUSH for prevent flushing
	return HW.pContext->GetData(pQuery, pData, DataSize, Flags);
}

IC HRESULT BeginQuery( ID3DQuery *pQuery)
{
	HW.pContext->Begin(pQuery);
	return S_OK;
}

IC HRESULT EndQuery( ID3DQuery *pQuery)
{
	HW.pContext->End(pQuery);
	return S_OK;
}

#elif defined(USE_DX10)

IC HRESULT CreateQuery(ID3DQuery** ppQuery, D3DQUERYTYPE Type)
{
	D3D_QUERY_DESC desc;
	desc.MiscFlags = 0;

	switch (Type)
	{
	case D3DQUERYTYPE_OCCLUSION:
		desc.Query = D3D_QUERY_OCCLUSION;
		break;
	default:
		VERIFY(!"No default.");
	}

	return HW.pDevice->CreateQuery(&desc, ppQuery);
}

IC HRESULT GetData(ID3DQuery* pQuery, void* pData, UINT DataSize, UINT Flags = 0)
{
	//	Use D3Dxx_ASYNC_GETDATA_DONOTFLUSH for prevent flushing
	return pQuery->GetData(pData, DataSize, Flags);
}

IC HRESULT BeginQuery(ID3DQuery* pQuery)
{
	pQuery->Begin();
	return S_OK;
}

IC HRESULT EndQuery(ID3DQuery* pQuery)
{
	pQuery->End();
	return S_OK;
}

#else	//	USE_DX10

IC HRESULT CreateQuery ( ID3DQuery **ppQuery, D3DQUERYTYPE Type)
{
	return HW.pDevice->CreateQuery(Type, ppQuery);
}

IC HRESULT GetData( ID3DQuery *pQuery, void *pData, UINT DataSize, UINT Flags = 0 )
{
	return pQuery->GetData( pData, DataSize, D3DGETDATA_FLUSH);
}

IC HRESULT BeginQuery( ID3DQuery *pQuery)
{
	return pQuery->Issue( D3DISSUE_BEGIN);
}

IC HRESULT EndQuery( ID3DQuery *pQuery)
{
	return pQuery->Issue( D3DISSUE_END);
}

#endif	//	USE_DX10

#endif	//	QueryHelper_included
