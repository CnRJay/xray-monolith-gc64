#pragma once

// ============================================================================
// xrRenderDX12 — R_constants Cache (Pure DX12)
// ============================================================================

class ECORE_API R_constants
{
	enum BufferType
	{
		BT_PixelBuffer,
		BT_VertexBuffer,
		BT_GeometryBuffer,
		BT_HullBuffer,
		BT_DomainBuffer,
		BT_Compute
	};

public:
	void flush_cache();

	template <typename T>
	ICF void set(R_constant* C, const T& A)
	{
		if (C->destination & RC_dest_pixel)    { set(C, C->ps, A, BT_PixelBuffer); }
		if (C->destination & RC_dest_vertex)   { set(C, C->vs, A, BT_VertexBuffer); }
		if (C->destination & RC_dest_geometry) { set(C, C->gs, A, BT_GeometryBuffer); }
		if (C->destination & RC_dest_hull)     { set(C, C->hs, A, BT_HullBuffer); }
		if (C->destination & RC_dest_domain)   { set(C, C->ds, A, BT_DomainBuffer); }
		if (C->destination & RC_dest_compute)  { set(C, C->cs, A, BT_Compute); }
	}

	template <typename T>
	ICF void seta(R_constant* C, u32 e, const T& A)
	{
		if (C->destination & RC_dest_pixel)    { seta(C, C->ps, e, A, BT_PixelBuffer); }
		if (C->destination & RC_dest_vertex)   { seta(C, C->vs, e, A, BT_VertexBuffer); }
		if (C->destination & RC_dest_geometry) { seta(C, C->gs, e, A, BT_GeometryBuffer); }
		if (C->destination & RC_dest_hull)     { seta(C, C->hs, e, A, BT_HullBuffer); }
		if (C->destination & RC_dest_domain)   { seta(C, C->ds, e, A, BT_DomainBuffer); }
		if (C->destination & RC_dest_compute)  { seta(C, C->cs, e, A, BT_Compute); }
	}

	ICF void set(R_constant* C, float x, float y, float z, float w)
	{
		Fvector4 data;
		data.set(x, y, z, w);
		set(C, data);
	}

	ICF void seta(R_constant* C, u32 e, float x, float y, float z, float w)
	{
		Fvector4 data;
		data.set(x, y, z, w);
		seta(C, e, data);
	}

	ICF void set_bytes(R_constant* C, const void* data, u32 bytes)
	{
		if (C->destination & RC_dest_pixel)    { set_bytes(C, C->ps, data, bytes, BT_PixelBuffer); }
		if (C->destination & RC_dest_vertex)   { set_bytes(C, C->vs, data, bytes, BT_VertexBuffer); }
		if (C->destination & RC_dest_geometry) { set_bytes(C, C->gs, data, bytes, BT_GeometryBuffer); }
		if (C->destination & RC_dest_hull)     { set_bytes(C, C->hs, data, bytes, BT_HullBuffer); }
		if (C->destination & RC_dest_domain)   { set_bytes(C, C->ds, data, bytes, BT_DomainBuffer); }
		if (C->destination & RC_dest_compute)  { set_bytes(C, C->cs, data, bytes, BT_Compute); }
	}

	ICF void flush() { flush_cache(); }

	ICF void access_direct(R_constant* C, u32 DataSize, void** ppVData, void** ppGData, void** ppPData)
	{
		if (ppPData)
		{
			if (C->destination & RC_dest_pixel) access_direct(C, C->ps, ppPData, DataSize, BT_PixelBuffer);
			else *ppPData = nullptr;
		}
		if (ppVData)
		{
			if (C->destination & RC_dest_vertex) access_direct(C, C->vs, ppVData, DataSize, BT_VertexBuffer);
			else *ppVData = nullptr;
		}
		if (ppGData)
		{
			if (C->destination & RC_dest_geometry) access_direct(C, C->gs, ppGData, DataSize, BT_GeometryBuffer);
			else *ppGData = nullptr;
		}
	}

private:
	void set(R_constant* C, R_constant_load& L, const Fmatrix& A, BufferType BType)
	{
		GetCBuffer(C, BType).set(C, L, A);
	}
	void set(R_constant* C, R_constant_load& L, const Fvector4& A, BufferType BType)
	{
		GetCBuffer(C, BType).set(C, L, A);
	}
	void set(R_constant* C, R_constant_load& L, float A, BufferType BType)
	{
		GetCBuffer(C, BType).set(C, L, A);
	}
	void set(R_constant* C, R_constant_load& L, int A, BufferType BType)
	{
		GetCBuffer(C, BType).set(C, L, A);
	}
	void seta(R_constant* C, R_constant_load& L, u32 e, const Fmatrix& A, BufferType BType)
	{
		GetCBuffer(C, BType).seta(C, L, e, A);
	}
	void seta(R_constant* C, R_constant_load& L, u32 e, const Fvector4& A, BufferType BType)
	{
		GetCBuffer(C, BType).seta(C, L, e, A);
	}
	void set_bytes(R_constant* C, R_constant_load& L, const void* data, u32 bytes, BufferType BType)
	{
		GetCBuffer(C, BType).set_bytes(L, data, bytes);
	}
	void access_direct(R_constant* C, R_constant_load& L, void** ppData, u32 DataSize, BufferType BType)
	{
		*ppData = GetCBuffer(C, BType).AccessDirect(L, DataSize);
	}

	dx10ConstantBuffer& GetCBuffer(R_constant* C, BufferType BType);
};
