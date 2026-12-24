#include "stdafx.h"
#pragma hdrstop
#include "detailmodel.h"

CDetail::~CDetail()
{
}

void CDetail::Unload()
{
	if (vertices)
	{
		xr_free(vertices);
		vertices = 0;
	}
	if (indices)
	{
		xr_free(indices);
		indices = 0;
	}
	shader.destroy();
}

void CDetail::transfer(Fmatrix& mXform, fvfVertexOut* vDest, u32 C, u16* iDest, u32 iOffset)
{
	// Transfer vertices
	{
		CDetail::fvfVertexIn *srcIt = vertices, *srcEnd = vertices + number_vertices;
		CDetail::fvfVertexOut* dstIt = vDest;
		for (; srcIt != srcEnd; srcIt++, dstIt++)
		{
			mXform.transform_tiny(dstIt->P, srcIt->P);
			dstIt->C = C;
			dstIt->u = srcIt->u;
			dstIt->v = srcIt->v;
		}
	}

	// Transfer indices (in 32bit lines)
	VERIFY(iOffset<65535);
	{
		u32 item = (iOffset << 16) | iOffset;
		u32 count = number_indices / 2;
		LPDWORD sit = LPDWORD(indices);
		LPDWORD send = sit + count;
		LPDWORD dit = LPDWORD(iDest);
		for (; sit != send; dit++, sit++) *dit = *sit + item;
		if (number_indices & 1)
			iDest[number_indices - 1] = u16(indices[number_indices - 1] + u16(iOffset));
	}
}

void CDetail::transfer(Fmatrix& mXform, fvfVertexOut* vDest, u32 C, u16* iDest, u32 iOffset, float du, float dv)
{
	// Transfer vertices
	{
		CDetail::fvfVertexIn *srcIt = vertices, *srcEnd = vertices + number_vertices;
		CDetail::fvfVertexOut* dstIt = vDest;
		for (; srcIt != srcEnd; srcIt++, dstIt++)
		{
			mXform.transform_tiny(dstIt->P, srcIt->P);
			dstIt->C = C;
			dstIt->u = srcIt->u + du;
			dstIt->v = srcIt->v + dv;
		}
	}

	// Transfer indices (in 32bit lines)
	VERIFY(iOffset<65535);
	{
		u32 item = (iOffset << 16) | iOffset;
		u32 count = number_indices / 2;
		LPDWORD sit = LPDWORD(indices);
		LPDWORD send = sit + count;
		LPDWORD dit = LPDWORD(iDest);
		for (; sit != send; dit++, sit++) *dit = *sit + item;
		if (number_indices & 1)
			iDest[number_indices - 1] = u16(indices[number_indices - 1] + u16(iOffset));
	}
}

void CDetail::Load(IReader* S)
{
	// Shader
	string256 fnT, fnS;
	S->r_stringZ(fnS, sizeof(fnS));
	S->r_stringZ(fnT, sizeof(fnT));
	shader.create(fnS, fnT);
	shader_name = fnS;
	texture_name = fnT;

	// Params
	m_Flags.assign(S->r_u32());
	m_fMinScale = S->r_float();
	m_fMaxScale = S->r_float();
	number_vertices = S->r_u32();
	number_indices = S->r_u32();
	R_ASSERT(0==(number_indices%3));

	// Vertices                             
	u32 size_vertices = number_vertices * sizeof(fvfVertexIn);
	vertices = xr_alloc<CDetail::fvfVertexIn>(number_vertices);
	S->r(vertices, size_vertices);

	// Indices
	u32 size_indices = number_indices * sizeof(u16);
	indices = xr_alloc<u16>(number_indices);
	S->r(indices, size_indices);

	// Validate indices
#ifdef DEBUG
	for (u32 idx = 0; idx<number_indices; idx++)
		R_ASSERT	(indices[idx]<(u16)number_vertices);
#endif

	// Calc BB & SphereRadius
	bv_bb.invalidate();
	for (u32 i = 0; i < number_vertices; i++)
		bv_bb.modify(vertices[i].P);
	bv_bb.getsphere(bv_sphere.P, bv_sphere.R);

#ifndef _EDITOR
	Optimize();
#endif
}

#ifndef _EDITOR
#include "xrstripify.h"
#if defined(USE_DX11) || defined(USE_DX12)
#include "../../3rd party/meshoptimizer/meshoptimizer.h"
#endif

void CDetail::Optimize()
{
#if defined(USE_DX11) || defined(USE_DX12)
	if (number_indices < 3 || number_vertices == 0)
		return;

	xr_vector<u16> opt_indices(number_indices);
	meshopt_optimizeVertexCache(opt_indices.data(), indices, number_indices, number_vertices);

	xr_vector<u16> remap(number_vertices, u16(0xFFFF));
	xr_vector<fvfVertexIn> opt_verts;
	opt_verts.reserve(number_vertices);
	for (u32 i = 0; i < number_indices; ++i)
	{
		const u16 oldIdx = opt_indices[i];
		u16& mapped = remap[oldIdx];
		if (mapped == u16(0xFFFF))
		{
			mapped = u16(opt_verts.size());
			opt_verts.push_back(vertices[oldIdx]);
		}
		opt_indices[i] = mapped;
	}
	for (u32 v = 0; v < number_vertices; ++v)
	{
		if (remap[v] == u16(0xFFFF))
			opt_verts.push_back(vertices[v]);
	}

	CopyMemory(indices, opt_indices.data(), number_indices * sizeof(u16));
	CopyMemory(vertices, opt_verts.data(), number_vertices * sizeof(fvfVertexIn));
	return;
#endif
	xr_vector<u16> vec_indices, vec_permute;
	const int cache = HW.Caps.geometry.dwVertexCache;

	// Stripify
	vec_indices.assign(indices, indices + number_indices);
	vec_permute.resize(number_vertices);
	int vt_old = xrSimulate(vec_indices, cache);
	xrStripify(vec_indices, vec_permute, cache, 0);
	int vt_new = xrSimulate(vec_indices, cache);
	if (vt_new < vt_old)
	{
		// Msg					("* DM: %d verts, %d indices, VT: %d/%d",number_vertices,number_indices,vt_old,vt_new);

		// Copy faces
		CopyMemory(indices, &*vec_indices.begin(), vec_indices.size()*sizeof(u16));

		// Permute vertices
		xr_vector<fvfVertexIn> verts;
		verts.assign(vertices, vertices + number_vertices);
		for (u32 i = 0; i < verts.size(); i++)
			vertices[i] = verts[vec_permute[i]];
	}
}
#endif
