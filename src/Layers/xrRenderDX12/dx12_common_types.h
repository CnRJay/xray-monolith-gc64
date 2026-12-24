#pragma once

// ============================================================================
// xrRenderDX12 — Pure DX12 Common Types (Zero DX11 Dependencies)
// ============================================================================
// Included by src/Layers/xrRender/xrD3DDefs.h when USE_DX12 is defined.
// Maps X-Ray's API-agnostic typedefs (ID3DVertexBuffer, ID3DPixelShader, etc.)
// cleanly onto native DX12 RHI objects.

#include <d3d12.h>
#include <d3dcommon.h>
#include <d3dcompiler.h>
#include <d3d12shader.h>
#include <d3d9types.h>

#include "dx12_rhi_types.h"
#include "dx12_buffer.h"
#include "dx12_shader.h"
#include "dx12_resource_base.h"

class dx10State;

typedef D3D12_BLEND                D3D_BLEND;
typedef D3D12_BLEND_OP             D3D_BLEND_OP;
typedef D3D12_TEXTURE_ADDRESS_MODE D3D_TEXTURE_ADDRESS_MODE;
typedef D3D12_COMPARISON_FUNC      D3D_COMPARISON_FUNC;
typedef D3D12_STENCIL_OP           D3D_STENCIL_OP;
typedef D3D12_FILL_MODE            D3D_FILL_MODE;
typedef D3D12_CULL_MODE            D3D_CULL_MODE;
typedef D3D12_FILTER               D3D_FILTER;

typedef D3D12_SAMPLER_DESC         D3D_SAMPLER_DESC;
typedef D3D12_RASTERIZER_DESC      D3D_RASTERIZER_DESC;
typedef D3D12_DEPTH_STENCIL_DESC   D3D_DEPTH_STENCIL_DESC;
typedef D3D12_BLEND_DESC           D3D_BLEND_DESC;
typedef D3D12_INPUT_ELEMENT_DESC   D3D_INPUT_ELEMENT_DESC;
typedef D3D12_VIEWPORT             D3D_VIEWPORT;

typedef D3D12_SHADER_TYPE_DESC     D3D_SHADER_TYPE_DESC;
typedef D3D12_SHADER_BUFFER_DESC   D3D_SHADER_BUFFER_DESC;
typedef D3D12_SHADER_VARIABLE_DESC D3D_SHADER_VARIABLE_DESC;
typedef D3D12_SHADER_DESC          D3D_SHADER_DESC;
typedef D3D12_SHADER_INPUT_BIND_DESC D3D_SHADER_INPUT_BIND_DESC;

typedef ID3D12ShaderReflection               ID3DShaderReflection;
typedef ID3D12ShaderReflectionConstantBuffer ID3DShaderReflectionConstantBuffer;
typedef ID3D12ShaderReflectionVariable       ID3DShaderReflectionVariable;
typedef ID3D12ShaderReflectionType           ID3DShaderReflectionType;

typedef xrDX12::SDx12Texture2DDesc D3D_TEXTURE2D_DESC;
typedef xrDX12::SDx12BufferDesc    D3D_BUFFER_DESC;

typedef UINT D3D_USAGE;

typedef xrDX12::CDx12Buffer         ID3DBuffer;
typedef xrDX12::CDx12Buffer         ID3DVertexBuffer;
typedef xrDX12::CDx12Buffer         ID3DIndexBuffer;
typedef xrDX12::SDx12InputLayout    ID3DInputLayout;
typedef xrDX12::CDx12ShaderModule   ID3DVertexShader;
typedef xrDX12::CDx12ShaderModule   ID3DGeometryShader;
typedef xrDX12::CDx12ShaderModule   ID3DPixelShader;
typedef xrDX12::CDx12ShaderModule   ID3DHullShader;
typedef xrDX12::CDx12ShaderModule   ID3DDomainShader;
typedef xrDX12::CDx12ShaderModule   ID3DComputeShader;
typedef xrDX12::SDx12ResourceHandle ID3DTexture1D;
typedef xrDX12::SDx12ResourceHandle ID3DTexture2D;
typedef xrDX12::SDx12ResourceHandle ID3DTexture3D;
typedef xrDX12::SDx12ResourceHandle ID3DBaseTexture;
typedef xrDX12::SDx12ResourceHandle ID3DResource;
typedef xrDX12::SDx12RtvView        ID3DRenderTargetView;
typedef xrDX12::SDx12DsvView        ID3DDepthStencilView;
typedef xrDX12::SDx12SrvView        ID3DShaderResourceView;
typedef xrDX12::SDx12UavView        ID3DUnorderedAccessView;
typedef xrDX12::SDx12Query          ID3DQuery;
typedef ID3D12Device                ID3DDevice;
typedef ID3D12GraphicsCommandList   ID3DDeviceContext;
typedef dx10State                   ID3DState;

// Legacy DX11-named aliases used in a couple of shared xrRender/ headers
typedef ID3DHullShader              ID3D11HullShader;
typedef ID3DDomainShader            ID3D11DomainShader;
typedef ID3DComputeShader           ID3D11ComputeShader;
typedef ID3DUnorderedAccessView     ID3D11UnorderedAccessView;
typedef ID3DShaderResourceView      ID3D11ShaderResourceView;
typedef ID3DRenderTargetView        ID3D11RenderTargetView;
typedef ID3DDepthStencilView        ID3D11DepthStencilView;
typedef ID3DResource                ID3D11Resource;
typedef ID3DTexture2D               ID3D11Texture2D;
typedef ID3DBuffer                  ID3D11Buffer;
typedef ID3DDevice                  ID3D11Device;
typedef ID3DDeviceContext           ID3D11DeviceContext;

#define D3D10_SHADER_PACK_MATRIX_ROW_MAJOR              D3DCOMPILE_PACK_MATRIX_ROW_MAJOR
#define D3D10_SHADER_PACK_MATRIX_COLUMN_MAJOR           D3DCOMPILE_PACK_MATRIX_COLUMN_MAJOR
#define D3D10_SHADER_ENABLE_BACKWARDS_COMPATIBILITY     D3DCOMPILE_ENABLE_BACKWARDS_COMPATIBILITY
#define D3D10_SHADER_OPTIMIZATION_LEVEL3                D3DCOMPILE_OPTIMIZATION_LEVEL3
#define D3D10_SHADER_DEBUG                              D3DCOMPILE_DEBUG
#define D3D10_SHADER_SKIP_OPTIMIZATION                  D3DCOMPILE_SKIP_OPTIMIZATION
#define D3D10_SHADER_AVOID_FLOW_CONTROL                 D3DCOMPILE_AVOID_FLOW_CONTROL
#define D3D10_SHADER_PREFER_FLOW_CONTROL                D3DCOMPILE_PREFER_FLOW_CONTROL
#define D3D10_SHADER_IEEE_STRICTNESS                    D3DCOMPILE_IEEE_STRICTNESS

#define D3D_PRIMITIVE_TOPOLOGY_UNDEFINED                D3D_PRIMITIVE_TOPOLOGY_UNDEFINED
#define D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST           D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST
#define D3D11_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST D3D_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST

#define D3D_COMMONSHADER_SAMPLER_SLOT_COUNT     16
#define D3D_REQ_TEXTURE2D_U_OR_V_DIMENSION      16384
#define D3D_STANDARD_MULTISAMPLE_PATTERN        0xFFFFFFFFu

#define D3D_USAGE_DEFAULT                       0u
#define D3D_USAGE_IMMUTABLE                     1u
#define D3D_USAGE_DYNAMIC                       2u
#define D3D_USAGE_STAGING                       3u

#define D3D10_BIND_SHADER_RESOURCE              0x8u
#define D3D10_BIND_RENDER_TARGET                0x20u
#define D3D_BIND_SHADER_RESOURCE                0x8u
#define D3D_BIND_RENDER_TARGET                  0x20u

struct D3D_TEXTURE3D_DESC
{
	UINT        Width;
	UINT        Height;
	UINT        Depth;
	UINT        MipLevels;
	DXGI_FORMAT Format;
	UINT        Usage;
	UINT        BindFlags;
	UINT        CPUAccessFlags;
	UINT        MiscFlags;
};

#define D3D_CULL_NONE                           D3D12_CULL_MODE_NONE
#define D3D_CULL_FRONT                          D3D12_CULL_MODE_FRONT
#define D3D_CULL_BACK                           D3D12_CULL_MODE_BACK

#define D3D_FILL_SOLID                          D3D12_FILL_MODE_SOLID
#define D3D_FILL_WIREFRAME                      D3D12_FILL_MODE_WIREFRAME

#define D3D_FILTER_MIN_MAG_MIP_POINT            D3D12_FILTER_MIN_MAG_MIP_POINT
#define D3D_FILTER_MIN_MAG_MIP_LINEAR           D3D12_FILTER_MIN_MAG_MIP_LINEAR
#define D3D_FILTER_ANISOTROPIC                  D3D12_FILTER_ANISOTROPIC
#define D3D_FILTER_COMPARISON_MIN_MAG_MIP_POINT D3D12_FILTER_COMPARISON_MIN_MAG_MIP_POINT
#define D3D_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR D3D12_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR

#define D3D_COLOR_WRITE_ENABLE_RED              D3D12_COLOR_WRITE_ENABLE_RED
#define D3D_COLOR_WRITE_ENABLE_GREEN            D3D12_COLOR_WRITE_ENABLE_GREEN
#define D3D_COLOR_WRITE_ENABLE_BLUE             D3D12_COLOR_WRITE_ENABLE_BLUE
#define D3D_COLOR_WRITE_ENABLE_ALPHA            D3D12_COLOR_WRITE_ENABLE_ALPHA

#define D3D_COMPARISON_NEVER                    D3D12_COMPARISON_FUNC_NEVER
#define D3D_COMPARISON_LESS                     D3D12_COMPARISON_FUNC_LESS
#define D3D_COMPARISON_EQUAL                    D3D12_COMPARISON_FUNC_EQUAL
#define D3D_COMPARISON_LESS_EQUAL               D3D12_COMPARISON_FUNC_LESS_EQUAL
#define D3D_COMPARISON_GREATER                  D3D12_COMPARISON_FUNC_GREATER
#define D3D_COMPARISON_NOT_EQUAL                D3D12_COMPARISON_FUNC_NOT_EQUAL
#define D3D_COMPARISON_GREATER_EQUAL            D3D12_COMPARISON_FUNC_GREATER_EQUAL
#define D3D_COMPARISON_ALWAYS                   D3D12_COMPARISON_FUNC_ALWAYS

#define D3D_STENCIL_OP_KEEP                     D3D12_STENCIL_OP_KEEP
#define D3D_STENCIL_OP_ZERO                     D3D12_STENCIL_OP_ZERO
#define D3D_STENCIL_OP_REPLACE                  D3D12_STENCIL_OP_REPLACE
#define D3D_STENCIL_OP_INCR_SAT                 D3D12_STENCIL_OP_INCR_SAT
#define D3D_STENCIL_OP_DECR_SAT                 D3D12_STENCIL_OP_DECR_SAT
#define D3D_STENCIL_OP_INVERT                   D3D12_STENCIL_OP_INVERT
#define D3D_STENCIL_OP_INCR                     D3D12_STENCIL_OP_INCR
#define D3D_STENCIL_OP_DECR                     D3D12_STENCIL_OP_DECR

#define D3D_BLEND_ZERO                          D3D12_BLEND_ZERO
#define D3D_BLEND_ONE                           D3D12_BLEND_ONE
#define D3D_BLEND_SRC_COLOR                     D3D12_BLEND_SRC_COLOR
#define D3D_BLEND_INV_SRC_COLOR                 D3D12_BLEND_INV_SRC_COLOR
#define D3D_BLEND_SRC_ALPHA                     D3D12_BLEND_SRC_ALPHA
#define D3D_BLEND_INV_SRC_ALPHA                 D3D12_BLEND_INV_SRC_ALPHA
#define D3D_BLEND_DEST_ALPHA                    D3D12_BLEND_DEST_ALPHA
#define D3D_BLEND_INV_DEST_ALPHA                D3D12_BLEND_INV_DEST_ALPHA
#define D3D_BLEND_DEST_COLOR                    D3D12_BLEND_DEST_COLOR
#define D3D_BLEND_INV_DEST_COLOR                D3D12_BLEND_INV_DEST_COLOR
#define D3D_BLEND_SRC_ALPHA_SAT                 D3D12_BLEND_SRC_ALPHA_SAT
#define D3D_BLEND_BLEND_FACTOR                  D3D12_BLEND_BLEND_FACTOR
#define D3D_BLEND_INV_BLEND_FACTOR              D3D12_BLEND_INV_BLEND_FACTOR
#define D3D_BLEND_SRC1_COLOR                    D3D12_BLEND_SRC1_COLOR
#define D3D_BLEND_INV_SRC1_COLOR                D3D12_BLEND_INV_SRC1_COLOR
#define D3D_BLEND_SRC1_ALPHA                    D3D12_BLEND_SRC1_ALPHA
#define D3D_BLEND_INV_SRC1_ALPHA                D3D12_BLEND_INV_SRC1_ALPHA

#define D3D_BLEND_OP_ADD                        D3D12_BLEND_OP_ADD
#define D3D_BLEND_OP_SUBTRACT                   D3D12_BLEND_OP_SUBTRACT
#define D3D_BLEND_OP_REV_SUBTRACT               D3D12_BLEND_OP_REV_SUBTRACT
#define D3D_BLEND_OP_MIN                        D3D12_BLEND_OP_MIN
#define D3D_BLEND_OP_MAX                        D3D12_BLEND_OP_MAX

#define D3D_TEXTURE_ADDRESS_WRAP                D3D12_TEXTURE_ADDRESS_MODE_WRAP
#define D3D_TEXTURE_ADDRESS_MIRROR              D3D12_TEXTURE_ADDRESS_MODE_MIRROR
#define D3D_TEXTURE_ADDRESS_CLAMP               D3D12_TEXTURE_ADDRESS_MODE_CLAMP
#define D3D_TEXTURE_ADDRESS_BORDER              D3D12_TEXTURE_ADDRESS_MODE_BORDER
#define D3D_TEXTURE_ADDRESS_MIRROR_ONCE         D3D12_TEXTURE_ADDRESS_MODE_MIRROR_ONCE

#define D3D_COLOR_WRITE_ENABLE_ALL              D3D12_COLOR_WRITE_ENABLE_ALL
#define D3D_DEPTH_WRITE_MASK_ALL                D3D12_DEPTH_WRITE_MASK_ALL
#define D3D_DEPTH_WRITE_MASK_ZERO               D3D12_DEPTH_WRITE_MASK_ZERO

#define DX10_ONLY(expr)                         expr

namespace xrDX12
{
	inline DXGI_FORMAT ConvertD3DFORMAT(D3DFORMAT fmt)
	{
		switch (static_cast<u32>(fmt))
		{
		case D3DFMT_A8R8G8B8:
		case D3DFMT_X8R8G8B8:
		case D3DFMT_A8B8G8R8:
		case D3DFMT_X8B8G8R8:       return DXGI_FORMAT_R8G8B8A8_UNORM;
		case D3DFMT_R16F:           return DXGI_FORMAT_R16_FLOAT;
		case D3DFMT_G16R16F:        return DXGI_FORMAT_R16G16_FLOAT;
		case D3DFMT_A16B16G16R16F:  return DXGI_FORMAT_R16G16B16A16_FLOAT;
		case D3DFMT_R32F:           return DXGI_FORMAT_R32_FLOAT;
		case D3DFMT_G32R32F:        return DXGI_FORMAT_R32G32_FLOAT;
		case D3DFMT_A32B32G32R32F:  return DXGI_FORMAT_R32G32B32A32_FLOAT;
		case D3DFMT_A16B16G16R16:   return DXGI_FORMAT_R16G16B16A16_UNORM;
		case D3DFMT_G16R16:         return DXGI_FORMAT_R16G16_UNORM;
		case D3DFMT_A2R10G10B10:
		case D3DFMT_A2B10G10R10:    return DXGI_FORMAT_R10G10B10A2_UNORM;
		case D3DFMT_L8:
		case D3DFMT_A8:             return DXGI_FORMAT_R8_UNORM;
		case D3DFMT_L16:            return DXGI_FORMAT_R16_UNORM;
		case D3DFMT_V8U8:           return DXGI_FORMAT_R8G8_SNORM;
		case D3DFMT_Q8W8V8U8:       return DXGI_FORMAT_R8G8B8A8_SNORM;
		case D3DFMT_V16U16:         return DXGI_FORMAT_R11G11B10_FLOAT;
		case D3DFMT_D24S8:
		case D3DFMT_D24X8:
		case MAKEFOURCC('D','F','2','4'):
			return DXGI_FORMAT_D24_UNORM_S8_UINT;
		case D3DFMT_D32F_LOCKABLE:  return DXGI_FORMAT_D32_FLOAT;
		case D3DFMT_D16:
		case D3DFMT_D16_LOCKABLE:   return DXGI_FORMAT_D16_UNORM;
		default:                    return DXGI_FORMAT_R8G8B8A8_UNORM;
		}
	}

	inline bool IsDepthD3DFORMAT(D3DFORMAT fmt)
	{
		switch (static_cast<u32>(fmt))
		{
		case D3DFMT_D24X8:
		case D3DFMT_D24S8:
		case D3DFMT_D15S1:
		case D3DFMT_D16:
		case D3DFMT_D16_LOCKABLE:
		case D3DFMT_D32F_LOCKABLE:
		case MAKEFOURCC('D','F','2','4'):
			return true;
		default:
			return false;
		}
	}
}

// Pure-C++ zero-D3DX9 replacements for legacy FVF / D3DVERTEXELEMENT9 helpers
#ifndef MAX_FVF_DECL_SIZE
#define MAX_FVF_DECL_SIZE (MAXD3DDECLLENGTH + 1)
#endif
inline UINT D3DXGetDeclLength(const D3DVERTEXELEMENT9* pDecl)
{
	if (!pDecl) return 0;
	UINT n = 0;
	while (n < MAXD3DDECLLENGTH && pDecl[n].Stream != 0xFF && pDecl[n].Type != D3DDECLTYPE_UNUSED)
		++n;
	return n;
}

inline UINT D3DXGetDeclVertexSize(const D3DVERTEXELEMENT9* pDecl, DWORD Stream)
{
	if (!pDecl) return 0;
	UINT maxEnd = 0;
	for (UINT i = 0; i < MAXD3DDECLLENGTH && pDecl[i].Stream != 0xFF && pDecl[i].Type != D3DDECLTYPE_UNUSED; ++i)
	{
		if (pDecl[i].Stream != Stream) continue;
		UINT sz = 4;
		switch (pDecl[i].Type)
		{
		case D3DDECLTYPE_FLOAT1:    sz = 4;  break;
		case D3DDECLTYPE_FLOAT2:    sz = 8;  break;
		case D3DDECLTYPE_FLOAT3:    sz = 12; break;
		case D3DDECLTYPE_FLOAT4:    sz = 16; break;
		case D3DDECLTYPE_D3DCOLOR:  sz = 4;  break;
		case D3DDECLTYPE_UBYTE4:    sz = 4;  break;
		case D3DDECLTYPE_SHORT2:    sz = 4;  break;
		case D3DDECLTYPE_SHORT4:    sz = 8;  break;
		case D3DDECLTYPE_UBYTE4N:   sz = 4;  break;
		case D3DDECLTYPE_SHORT2N:   sz = 4;  break;
		case D3DDECLTYPE_SHORT4N:   sz = 8;  break;
		case D3DDECLTYPE_USHORT2N:  sz = 4;  break;
		case D3DDECLTYPE_USHORT4N:  sz = 8;  break;
		case D3DDECLTYPE_UDEC3:     sz = 4;  break;
		case D3DDECLTYPE_DEC3N:     sz = 4;  break;
		case D3DDECLTYPE_FLOAT16_2: sz = 4;  break;
		case D3DDECLTYPE_FLOAT16_4: sz = 8;  break;
		default:                    sz = 4;  break;
		}
		const UINT end = pDecl[i].Offset + sz;
		if (end > maxEnd) maxEnd = end;
	}
	return maxEnd;
}

inline HRESULT D3DXDeclaratorFromFVF(DWORD FVF, D3DVERTEXELEMENT9 pDeclarator[MAX_FVF_DECL_SIZE])
{
	UINT idx = 0;
	WORD offset = 0;
	auto push = [&](BYTE type, BYTE usage, BYTE usageIdx, WORD bytes)
	{
		pDeclarator[idx].Stream = 0;
		pDeclarator[idx].Offset = offset;
		pDeclarator[idx].Type = type;
		pDeclarator[idx].Method = D3DDECLMETHOD_DEFAULT;
		pDeclarator[idx].Usage = usage;
		pDeclarator[idx].UsageIndex = usageIdx;
		++idx;
		offset += bytes;
	};

	const DWORD posMask = FVF & D3DFVF_POSITION_MASK;
	if (posMask == D3DFVF_XYZ)         push(D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_POSITION, 0, 12);
	else if (posMask == D3DFVF_XYZRHW) push(D3DDECLTYPE_FLOAT4, D3DDECLUSAGE_POSITIONT, 0, 16);
	else if (posMask == D3DFVF_XYZW)   push(D3DDECLTYPE_FLOAT4, D3DDECLUSAGE_POSITION, 0, 16);

	if (FVF & D3DFVF_NORMAL)   push(D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_NORMAL, 0, 12);
	if (FVF & D3DFVF_PSIZE)    push(D3DDECLTYPE_FLOAT1, D3DDECLUSAGE_PSIZE, 0, 4);
	if (FVF & D3DFVF_DIFFUSE)  push(D3DDECLTYPE_D3DCOLOR, D3DDECLUSAGE_COLOR, 0, 4);
	if (FVF & D3DFVF_SPECULAR) push(D3DDECLTYPE_D3DCOLOR, D3DDECLUSAGE_COLOR, 1, 4);

	const DWORD texCount = (FVF & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
	for (DWORD i = 0; i < texCount; ++i)
	{
		const DWORD bits = (FVF >> (16 + i * 2)) & 0x3;
		BYTE type = D3DDECLTYPE_FLOAT2;
		WORD bytes = 8;
		switch (bits)
		{
		case D3DFVF_TEXTUREFORMAT1: type = D3DDECLTYPE_FLOAT1; bytes = 4;  break;
		case D3DFVF_TEXTUREFORMAT2: type = D3DDECLTYPE_FLOAT2; bytes = 8;  break;
		case D3DFVF_TEXTUREFORMAT3: type = D3DDECLTYPE_FLOAT3; bytes = 12; break;
		case D3DFVF_TEXTUREFORMAT4: type = D3DDECLTYPE_FLOAT4; bytes = 16; break;
		}
		push(type, D3DDECLUSAGE_TEXCOORD, static_cast<BYTE>(i), bytes);
	}
	pDeclarator[idx] = D3DDECL_END();
	return S_OK;
}

inline UINT D3DXGetFVFVertexSize(DWORD FVF)
{
	D3DVERTEXELEMENT9 decl[MAX_FVF_DECL_SIZE];
	D3DXDeclaratorFromFVF(FVF, decl);
	return D3DXGetDeclVertexSize(decl, 0);
}

// Pure-C++ 4x4 matrix & vector helpers (replaces legacy d3dx9 math with zero SDK dependency)
struct D3DXVECTOR3
{
	float x, y, z;
	D3DXVECTOR3() = default;
	D3DXVECTOR3(float _x, float _y, float _z) : x(_x), y(_y), z(_z) {}
};

struct D3DXVECTOR4
{
	float x, y, z, w;
	D3DXVECTOR4() = default;
	D3DXVECTOR4(float _x, float _y, float _z, float _w) : x(_x), y(_y), z(_z), w(_w) {}
};

typedef uint16_t D3DXFLOAT16;

inline D3DXFLOAT16* D3DXFloat32To16Array(D3DXFLOAT16* pOut, const float* pIn, UINT n)
{
	if (!pOut || !pIn)
		return pOut;
	for (UINT i = 0; i < n; ++i)
	{
		uint32_t f = 0;
		std::memcpy(&f, &pIn[i], sizeof(uint32_t));
		const uint32_t sign = (f >> 16) & 0x8000u;
		const int32_t exp = int32_t((f >> 23) & 0xFFu) - 127 + 15;
		uint32_t mant = f & 0x007FFFFFu;
		if (exp <= 0)
		{
			if (exp < -10)
				pOut[i] = static_cast<uint16_t>(sign);
			else
			{
				mant = (mant | 0x00800000u) >> (14 - exp);
				pOut[i] = static_cast<uint16_t>(sign | mant);
			}
		}
		else if (exp >= 31)
		{
			pOut[i] = static_cast<uint16_t>(sign | 0x7C00u);
		}
		else
		{
			pOut[i] = static_cast<uint16_t>(sign | (uint32_t(exp) << 10) | (mant >> 13));
		}
	}
	return pOut;
}

struct D3DXMATRIX
{
	union
	{
		struct
		{
			float _11, _12, _13, _14;
			float _21, _22, _23, _24;
			float _31, _32, _33, _34;
			float _41, _42, _43, _44;
		};
		float m[4][4];
		float v[16];
	};

	D3DXMATRIX operator*(const D3DXMATRIX& rhs) const
	{
		D3DXMATRIX out{};
		for (int r = 0; r < 4; ++r)
		{
			for (int c = 0; c < 4; ++c)
			{
				out.m[r][c] =
					m[r][0] * rhs.m[0][c] +
					m[r][1] * rhs.m[1][c] +
					m[r][2] * rhs.m[2][c] +
					m[r][3] * rhs.m[3][c];
			}
		}
		return out;
	}
};

inline D3DXMATRIX* D3DXMatrixIdentity(D3DXMATRIX* pOut)
{
	if (!pOut) return nullptr;
	std::memset(pOut, 0, sizeof(D3DXMATRIX));
	pOut->_11 = pOut->_22 = pOut->_33 = pOut->_44 = 1.0f;
	return pOut;
}

inline D3DXMATRIX* D3DXMatrixScaling(D3DXMATRIX* pOut, float sx, float sy, float sz)
{
	if (!pOut) return nullptr;
	D3DXMatrixIdentity(pOut);
	pOut->_11 = sx;
	pOut->_22 = sy;
	pOut->_33 = sz;
	return pOut;
}

inline D3DXMATRIX* D3DXMatrixTranslation(D3DXMATRIX* pOut, float x, float y, float z)
{
	if (!pOut) return nullptr;
	D3DXMatrixIdentity(pOut);
	pOut->_41 = x;
	pOut->_42 = y;
	pOut->_43 = z;
	return pOut;
}

inline float D3DXVec3Length(const D3DXVECTOR3* pV)
{
	return pV ? sqrtf(pV->x * pV->x + pV->y * pV->y + pV->z * pV->z) : 0.0f;
}

inline D3DXVECTOR4* D3DXVec3Transform(D3DXVECTOR4* pOut, const D3DXVECTOR3* pV, const D3DXMATRIX* pM)
{
	if (!pOut || !pV || !pM) return nullptr;
	const float x = pV->x, y = pV->y, z = pV->z;
	pOut->x = x * pM->_11 + y * pM->_21 + z * pM->_31 + pM->_41;
	pOut->y = x * pM->_12 + y * pM->_22 + z * pM->_32 + pM->_42;
	pOut->z = x * pM->_13 + y * pM->_23 + z * pM->_33 + pM->_43;
	pOut->w = x * pM->_14 + y * pM->_24 + z * pM->_34 + pM->_44;
	return pOut;
}

inline D3DXMATRIX* D3DXMatrixInverse(D3DXMATRIX* pOut, float* pDeterminant, const D3DXMATRIX* pM)
{
	if (!pOut || !pM)
		return nullptr;

	const float* a = pM->v;
	float inv[16];

	inv[0] =  a[5]*a[10]*a[15] - a[5]*a[11]*a[14] - a[9]*a[6]*a[15] + a[9]*a[7]*a[14] + a[13]*a[6]*a[11] - a[13]*a[7]*a[10];
	inv[4] = -a[4]*a[10]*a[15] + a[4]*a[11]*a[14] + a[8]*a[6]*a[15] - a[8]*a[7]*a[14] - a[12]*a[6]*a[11] + a[12]*a[7]*a[10];
	inv[8] =  a[4]*a[9]*a[15]  - a[4]*a[11]*a[13] - a[8]*a[5]*a[15] + a[8]*a[7]*a[13] + a[12]*a[5]*a[11] - a[12]*a[7]*a[9];
	inv[12] = -a[4]*a[9]*a[14] + a[4]*a[10]*a[13] + a[8]*a[5]*a[14] - a[8]*a[6]*a[13] - a[12]*a[5]*a[10] + a[12]*a[6]*a[9];

	inv[1] = -a[1]*a[10]*a[15] + a[1]*a[11]*a[14] + a[9]*a[2]*a[15] - a[9]*a[3]*a[14] - a[13]*a[2]*a[11] + a[13]*a[3]*a[10];
	inv[5] =  a[0]*a[10]*a[15] - a[0]*a[11]*a[14] - a[8]*a[2]*a[15] + a[8]*a[3]*a[14] + a[12]*a[2]*a[11] - a[12]*a[3]*a[10];
	inv[9] = -a[0]*a[9]*a[15]  + a[0]*a[11]*a[13] + a[8]*a[1]*a[15] - a[8]*a[3]*a[13] - a[12]*a[1]*a[11] + a[12]*a[3]*a[9];
	inv[13] = a[0]*a[9]*a[14]  - a[0]*a[10]*a[13] - a[8]*a[1]*a[14] + a[8]*a[2]*a[13] + a[12]*a[1]*a[10] - a[12]*a[2]*a[9];

	inv[2] =  a[1]*a[6]*a[15]  - a[1]*a[7]*a[14]  - a[5]*a[2]*a[15] + a[5]*a[3]*a[14] + a[13]*a[2]*a[7]  - a[13]*a[3]*a[6];
	inv[6] = -a[0]*a[6]*a[15]  + a[0]*a[7]*a[14]  + a[4]*a[2]*a[15] - a[4]*a[3]*a[14] - a[12]*a[2]*a[7]  + a[12]*a[3]*a[6];
	inv[10] = a[0]*a[5]*a[15]  - a[0]*a[7]*a[13]  - a[4]*a[1]*a[15] + a[4]*a[3]*a[13] + a[12]*a[1]*a[7]  - a[12]*a[3]*a[5];
	inv[14] = -a[0]*a[5]*a[14] + a[0]*a[6]*a[13]  + a[4]*a[1]*a[14] - a[4]*a[2]*a[13] - a[12]*a[1]*a[6]  + a[12]*a[2]*a[5];

	inv[3] = -a[1]*a[6]*a[11]  + a[1]*a[7]*a[10]  + a[5]*a[2]*a[11] - a[5]*a[3]*a[10] - a[9]*a[2]*a[7]   + a[9]*a[3]*a[6];
	inv[7] =  a[0]*a[6]*a[11]  - a[0]*a[7]*a[10]  - a[4]*a[2]*a[11] + a[4]*a[3]*a[10] + a[8]*a[2]*a[7]   - a[8]*a[3]*a[6];
	inv[11] = -a[0]*a[5]*a[11] + a[0]*a[7]*a[9]   + a[4]*a[1]*a[11] - a[4]*a[3]*a[9]  - a[8]*a[1]*a[7]   + a[8]*a[3]*a[5];
	inv[15] = a[0]*a[5]*a[10]  - a[0]*a[6]*a[9]   - a[4]*a[1]*a[10] + a[4]*a[2]*a[9]  + a[8]*a[1]*a[6]   - a[8]*a[2]*a[5];

	const float det = a[0]*inv[0] + a[1]*inv[4] + a[2]*inv[8] + a[3]*inv[12];
	if (pDeterminant)
		*pDeterminant = det;
	if (det == 0.0f)
		return nullptr;

	const float invDet = 1.0f / det;
	for (int i = 0; i < 16; ++i)
		pOut->v[i] = inv[i] * invDet;
	return pOut;
}
