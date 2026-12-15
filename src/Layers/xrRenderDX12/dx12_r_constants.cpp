#include "stdafx.h"
#include "../xrRender/ResourceManager.h"
#include "../xrRender/r_constants.h"
#include "../xrRender/dxRenderDeviceRender.h"

namespace
{
	// Must match R_constant_table::get()'s std::lower_bound predicate (shared_str pointer order) in r_constants.cpp
	IC bool p_sort(const ref_constant& C1, const ref_constant& C2) noexcept
	{
		return C1->name < C2->name;
	}

	IC ref_constant find_linear(const R_constant_table::c_table& tbl, LPCSTR name)
	{
		shared_str s(name);
		for (const auto& c : tbl)
		{
			if (c && c->name.equal(s))
				return c;
		}
		return nullptr;
	}

	IC u32 dest_to_shift_value(u32 destination)
	{
		switch (destination & 0xFF)
		{
		case RC_dest_vertex:   return RC_dest_vertex_cb_index_shift;
		case RC_dest_pixel:    return RC_dest_pixel_cb_index_shift;
		case RC_dest_geometry: return RC_dest_geometry_cb_index_shift;
		case RC_dest_hull:     return RC_dest_hull_cb_index_shift;
		case RC_dest_domain:   return RC_dest_domain_cb_index_shift;
		case RC_dest_compute:  return RC_dest_compute_cb_index_shift;
		default:
			FATAL("invalid enumeration for shader");
			return 0;
		}
	}

	IC u32 dest_to_cbuf_type(u32 destination)
	{
		switch (destination & 0xFF)
		{
		case RC_dest_vertex:   return CB_BufferVertexShader;
		case RC_dest_pixel:    return CB_BufferPixelShader;
		case RC_dest_geometry: return CB_BufferGeometryShader;
		case RC_dest_hull:     return CB_BufferHullShader;
		case RC_dest_domain:   return CB_BufferDomainShader;
		case RC_dest_compute:  return CB_BufferComputeShader;
		default:
			FATAL("invalid enumeration for shader");
			return 0;
		}
	}
}

BOOL R_constant_table::parseConstants(ID3DShaderReflectionConstantBuffer* pTable, u32 destination)
{
	VERIFY(pTable);
	D3D_SHADER_BUFFER_DESC TableDesc{};
	CHK_DX(pTable->GetDesc(&TableDesc));

	for (u32 i = 0; i < TableDesc.Variables; ++i)
	{
		ID3DShaderReflectionVariable* pVar = pTable->GetVariableByIndex(i);
		VERIFY(pVar);
		D3D_SHADER_VARIABLE_DESC VarDesc{};
		pVar->GetDesc(&VarDesc);

		ID3DShaderReflectionType* pType = pVar->GetType();
		VERIFY(pType);
		D3D_SHADER_TYPE_DESC TypeDesc{};
		pType->GetDesc(&TypeDesc);

		LPCSTR name = VarDesc.Name;

		u16 type = u16(-1);
		switch (TypeDesc.Type)
		{
		case D3D_SVT_FLOAT:
			type = RC_float;
			break;
		case D3D_SVT_BOOL:
			type = RC_bool;
			break;
		case D3D_SVT_INT:
			type = RC_int;
			break;
		case D3D_SVT_UINT:
			// Shader bus lanes take raw unsigned values
			if (0 != strncmp(name, "bus_", 4))
				fatal("R_constant_table::parse: unexpected shader variable type.", name);
			type = RC_uint;
			break;
		default:
			continue;
		}

		VERIFY(VarDesc.StartOffset < 0x10000);
		const u16 r_index = u16(VarDesc.StartOffset);
		u16 r_type = u16(-1);
		BOOL bSkip = FALSE;

		switch (TypeDesc.Class)
		{
		case D3D_SVC_SCALAR:
			r_type = RC_1x1;
			break;
		case D3D_SVC_VECTOR:
			switch (TypeDesc.Columns)
			{
			case 4: r_type = RC_1x4; break;
			case 3: r_type = RC_1x3; break;
			case 2: r_type = RC_1x2; break;
			default: bSkip = TRUE; break;
			}
			break;
		case D3D_SVC_MATRIX_ROWS:
		case D3D_SVC_MATRIX_COLUMNS:
			if (TypeDesc.Columns == 4)
			{
				switch (TypeDesc.Rows)
				{
				case 2: r_type = RC_2x4; break;
				case 3: r_type = RC_3x4; break;
				case 4: r_type = RC_4x4; break;
				default: bSkip = TRUE; break;
				}
			}
			else
			{
				bSkip = TRUE;
			}
			break;
		default:
			bSkip = TRUE;
			break;
		}

		if (bSkip)
			continue;

		ref_constant C = find_linear(table, name);
		if (!C)
		{
			C = xr_new<R_constant>();
			C->name = name;
			C->destination = destination;
			C->type = type;
			C->used = 0 != (VarDesc.uFlags & D3D_SVF_USED);
			R_constant_load& L = C->get_load(destination);
			L.index = r_index;
			L.cls = r_type;
			L.size = VarDesc.Size;
			table.push_back(C);
		}
		else
		{
			C->destination |= destination;
			C->used |= 0 != (VarDesc.uFlags & D3D_SVF_USED);
			R_constant_load& L = C->get_load(destination);
			L.index = r_index;
			L.cls = r_type;
			L.size = VarDesc.Size;
		}
	}
	return TRUE;
}

BOOL R_constant_table::parseResources(ID3DShaderReflection* pReflection, int ResNum, u32 destination)
{
	for (int i = 0; i < ResNum; ++i)
	{
		D3D_SHADER_INPUT_BIND_DESC ResDesc{};
		pReflection->GetResourceBindingDesc(i, &ResDesc);

		u16 type = 0;
		switch (ResDesc.Type)
		{
		case D3D_SIT_TEXTURE:
		case D3D_SIT_STRUCTURED:
		case D3D_SIT_BYTEADDRESS:
			type = RC_dx10texture;
			break;
		case D3D_SIT_SAMPLER:
			type = RC_sampler;
			break;
		case D3D_SIT_UAV_RWTYPED:
		case D3D_SIT_UAV_RWSTRUCTURED:
		case D3D_SIT_UAV_RWBYTEADDRESS:
			type = RC_dx11UAV;
			break;
		default:
			continue;
		}

		u16 r_index = u16(-1);
		if (destination & RC_dest_pixel)         r_index = u16(ResDesc.BindPoint + CTexture::rstPixel);
		else if (destination & RC_dest_vertex)   r_index = u16(ResDesc.BindPoint + CTexture::rstVertex);
		else if (destination & RC_dest_geometry) r_index = u16(ResDesc.BindPoint + CTexture::rstGeometry);
		else if (destination & RC_dest_hull)     r_index = u16(ResDesc.BindPoint + CTexture::rstHull);
		else if (destination & RC_dest_domain)   r_index = u16(ResDesc.BindPoint + CTexture::rstDomain);
		else if (destination & RC_dest_compute)  r_index = u16(ResDesc.BindPoint + CTexture::rstCompute);
		else continue;

		ref_constant C = find_linear(table, ResDesc.Name);
		if (!C)
		{
			C = xr_new<R_constant>();
			C->name = ResDesc.Name;
			C->destination = RC_dest_sampler;
			C->type = type;
			R_constant_load& L = C->samp;
			L.index = r_index;
			L.cls = type;
			C->dimension = u8(ResDesc.Dimension);
			C->return_type = u8(ResDesc.ReturnType);
			C->components = u8(((ResDesc.uFlags & D3D_SIF_TEXTURE_COMPONENTS) >> 2) + 1);
			table.push_back(C);
		}
		else
		{
			// Allow same texture/sampler name across stages without fataling
			R_constant_load& L = C->samp;
			L.index = r_index;
			L.cls = type;
			C->dimension = u8(ResDesc.Dimension);
			C->return_type = u8(ResDesc.ReturnType);
			C->components = u8(((ResDesc.uFlags & D3D_SIF_TEXTURE_COMPONENTS) >> 2) + 1);
		}
	}
	return TRUE;
}

BOOL R_constant_table::parse(void* _desc, u32 destination)
{
	ID3DShaderReflection* pReflection = static_cast<ID3DShaderReflection*>(_desc);
	if (!pReflection)
		return FALSE;

	D3D_SHADER_DESC ShaderDesc{};
	pReflection->GetDesc(&ShaderDesc);

	if (ShaderDesc.ConstantBuffers)
	{
		m_CBTable.reserve(ShaderDesc.ConstantBuffers);
		u16 realBuf = 0;
		for (u16 iBuf = 0; iBuf < ShaderDesc.ConstantBuffers; ++iBuf)
		{
			ID3DShaderReflectionConstantBuffer* pTable = pReflection->GetConstantBufferByIndex(iBuf);
			if (!pTable)
				continue;

			D3D_SHADER_BUFFER_DESC BufDesc{};
			pTable->GetDesc(&BufDesc);
			if (BufDesc.Type != D3D_CT_CBUFFER)
			{
				if (BufDesc.Name && 0 == xr_strcmp(BufDesc.Name, "dt_instances"))
					dt_instance_size = u16(BufDesc.Size);
				continue;
			}

			// Look up the actual HLSL register bind point (bN) so explicit registers match DX12 RootSig A
			u16 bindSlot = realBuf;
			if (BufDesc.Name)
			{
				D3D_SHADER_INPUT_BIND_DESC bindDesc{};
				if (SUCCEEDED(pReflection->GetResourceBindingDescByName(BufDesc.Name, &bindDesc)))
					bindSlot = static_cast<u16>(bindDesc.BindPoint);
			}

			u32 updatedDest = destination | (static_cast<u32>(bindSlot) << dest_to_shift_value(destination));
			u32 uiBufferIndex = static_cast<u32>(bindSlot) | dest_to_cbuf_type(destination);

			parseConstants(pTable, updatedDest);
			ref_cbuffer tempBuffer = dxRenderDeviceRender::Instance().Resources->_CreateConstantBuffer(pTable);
			m_CBTable.push_back(cb_table_record(uiBufferIndex, tempBuffer));
			++realBuf;
		}
	}

	if (ShaderDesc.BoundResources)
		parseResources(pReflection, ShaderDesc.BoundResources, destination);

	std::sort(table.begin(), table.end(), p_sort);
	return TRUE;
}
