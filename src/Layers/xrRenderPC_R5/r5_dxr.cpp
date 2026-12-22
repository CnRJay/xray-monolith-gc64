#include "stdafx.h"

#if defined(USE_DX12)

#include "r5_dxr.h"
#include "r5_console.h"
#include "r5_texture_streamer.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_allocator.h"
#include "../xrRenderDX12/dx12_pso_cache.h"
#include "../xrRenderDX12/dx12_backend.h"
#include "../xrRenderDX12/dx12_resource_base.h"
#include "../xrRenderPC_R4/r4_dxc_compiler.h"
#include "../xrRenderPC_R4/r4_shader_cache.h"
#include "../xrRender/xrRender_console.h"
#include "../../xrCore/profiler.h"
#include "../../xrEngine/Environment.h"
#include "../../xrEngine/IGame_Persistent.h"

#include <algorithm>
#include <cmath>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace
{
	struct alignas(16) SDxrShadowPassCB
	{
		Fmatrix  mInvView;
		Fmatrix  mPrevViewProj;
		Fvector4 vProjParams;
		Fvector4 vSunDirWorld;
		Fvector4 vParams;
	};

	struct alignas(16) SDxrAoPassCB
	{
		Fmatrix  mInvView;
		Fmatrix  mView;
		Fmatrix  mPrevViewProj;
		Fvector4 vProjParams;
		Fvector4 vAoParams;
		Fvector4 vScreenInv;
	};

	struct alignas(16) SDxrReflPassCB
	{
		Fmatrix  mView;
		Fmatrix  mInvView;
		Fmatrix  mProj;
		Fmatrix  mPrevViewProj;
		Fvector4 vScreenParams;
		Fvector4 vProjParams;
		Fvector4 vSsrParams;
		Fvector4 vSsrConfig;
		Fvector4 vSsrEnv;
		Fvector4 vSsrFog;
		Fvector4 vSsrExtra;
		Fvector4 vSkyColor;
		Fvector4 vFogColorWorld;
		u32      vSamplers[4];
	};

	struct alignas(16) SDxrGiPassCB
	{
		Fmatrix  mView;
		Fmatrix  mInvView;
		Fmatrix  mPrevViewProj;
		Fvector4 vFullParams;
		Fvector4 vHalfParams;
		Fvector4 vProjParams;
		Fvector4 vSunDirWorld;
		Fvector4 vSunColor;
		Fvector4 vSkyColor;
		Fvector4 vParams;
	};

	struct alignas(16) SDxrSharcPassCB
	{
		Fmatrix  mInvView;
		Fvector4 vProjParams;
		Fvector4 vScreenInv;
	};

	struct alignas(16) SDxrDynLightPassCB
	{
		Fmatrix  mInvView;
		Fvector4 vProjParams;
		Fvector4 vScreenInv;
	};

	struct alignas(16) SDlssRRPassCB
	{
		Fmatrix mInvView;
	};

	constexpr D3D12_RESOURCE_STATES kSrvAll =
		D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

	void TransitionSrvBind(xrDX12::CDx12Device& dev, ID3D12GraphicsCommandList* cmd, const xrDX12::NativePass::SSrvBind& b)
	{
		if (b.rt)
		{
			b.rt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
		}
		else if (b.res && b.statePtr && *b.statePtr != kSrvAll)
		{
			dev.QueueTransition(cmd, b.res, *b.statePtr, kSrvAll, b.isBuffer, b.isDepth);
			*b.statePtr = kSrvAll;
		}
	}

	bool CreateDefaultBuffer(ID3D12Device* dev, uint64_t sizeBytes, D3D12_RESOURCE_FLAGS flags,
		D3D12_RESOURCE_STATES initState, ComPtr<ID3D12Resource>& outRes, const wchar_t* name)
	{
		D3D12_HEAP_PROPERTIES hp{};
		hp.Type = D3D12_HEAP_TYPE_DEFAULT;
		D3D12_RESOURCE_DESC rd{};
		rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		rd.Width = std::max<uint64_t>(sizeBytes, 256ull);
		rd.Height = 1;
		rd.DepthOrArraySize = 1;
		rd.MipLevels = 1;
		rd.Format = DXGI_FORMAT_UNKNOWN;
		rd.SampleDesc.Count = 1;
		rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		rd.Flags = flags;
		HRESULT hr = dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, initState, nullptr, IID_PPV_ARGS(&outRes));
		if (SUCCEEDED(hr) && outRes && name)
			outRes->SetName(name);
		return SUCCEEDED(hr) && outRes != nullptr;
	}

	bool CreateUploadBuffer(ID3D12Device* dev, const void* data, uint64_t sizeBytes, ComPtr<ID3D12Resource>& outRes)
	{
		D3D12_HEAP_PROPERTIES hp{};
		hp.Type = D3D12_HEAP_TYPE_UPLOAD;
		D3D12_RESOURCE_DESC rd{};
		rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		rd.Width = std::max<uint64_t>(sizeBytes, 256ull);
		rd.Height = 1;
		rd.DepthOrArraySize = 1;
		rd.MipLevels = 1;
		rd.Format = DXGI_FORMAT_UNKNOWN;
		rd.SampleDesc.Count = 1;
		rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		HRESULT hr = dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&outRes));
		if (FAILED(hr) || !outRes)
			return false;
		if (data && sizeBytes > 0)
		{
			void* mapped = nullptr;
			if (FAILED(outRes->Map(0, nullptr, &mapped)) || !mapped)
				return false;
			std::memcpy(mapped, data, static_cast<size_t>(sizeBytes));
			outRes->Unmap(0, nullptr);
		}
		return true;
	}

	bool CreateReadbackBuffer(ID3D12Device* dev, uint64_t sizeBytes, ComPtr<ID3D12Resource>& outRes)
	{
		D3D12_HEAP_PROPERTIES hp{};
		hp.Type = D3D12_HEAP_TYPE_READBACK;
		D3D12_RESOURCE_DESC rd{};
		rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		rd.Width = std::max<uint64_t>(sizeBytes, 256ull);
		rd.Height = 1;
		rd.DepthOrArraySize = 1;
		rd.MipLevels = 1;
		rd.Format = DXGI_FORMAT_UNKNOWN;
		rd.SampleDesc.Count = 1;
		rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		HRESULT hr = dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&outRes));
		return SUCCEEDED(hr) && outRes != nullptr;
	}

	bool UploadStaticBufferImmediate(
		xrDX12::CDx12NativeBuffer& buf,
		const char* name,
		const void* data,
		u32 elemCount,
		u32 strideBytes,
		bool allowUav = false)
	{
		if (!data || elemCount == 0 || strideBytes == 0)
			return false;
		if (!buf.CreateStructured(name, elemCount, strideBytes, allowUav))
			return false;

		const uint64_t totalBytes = uint64_t(elemCount) * strideBytes;
		xrDX12::SGpuAllocation staging;
		void* mapped = nullptr;
		if (!xrDX12::CDx12Allocator::Instance().CreateStagingBuffer(totalBytes, staging, &mapped) || !mapped)
		{
			buf.Destroy();
			return false;
		}
		std::memcpy(mapped, data, static_cast<size_t>(totalBytes));
		staging.resource->Unmap(0, nullptr);

		auto& dev = xrDX12::CDx12Device::Instance();
		bool inlineOnFrame = false;
		ID3D12GraphicsCommandList* cmd = dev.BeginUploadCommands(inlineOnFrame);
		if (!cmd)
		{
			staging.Reset();
			buf.Destroy();
			return false;
		}

		buf.TransitionTo(cmd, D3D12_RESOURCE_STATE_COPY_DEST);
		dev.FlushBarriers(cmd);
		cmd->CopyBufferRegion(buf.GetResource(), 0, staging.resource, 0, totalBytes);
		buf.TransitionTo(cmd, kSrvAll);
		dev.FlushBarriers(cmd);
		dev.EndUploadCommands(inlineOnFrame, staging, totalBytes);
		return true;
	}

	// Builds and compacts a triangle BLAS synchronously on Direct immediate commands
	bool BuildCompactedTriangleBlas(
		xrDX12::CDx12Device& dev,
		const Fvector* positions, u32 posCount,
		const u32* indices, u32 idxCount,
		bool opaque,
		const wchar_t* debugName,
		ComPtr<ID3D12Resource>& outBlas,
		uint64_t& outBytes,
		uint64_t* outRawBytes = nullptr)
	{
		ID3D12Device5* dev5 = dev.GetDevice5();
		if (!dev5 || !positions || posCount == 0 || !indices || idxCount < 3u)
			return false;

		const uint64_t vbBytes = uint64_t(posCount) * sizeof(Fvector);
		const uint64_t ibBytes = uint64_t(idxCount) * sizeof(u32);

		ComPtr<ID3D12Resource> vbUpload, ibUpload, vbGpu, ibGpu;
		if (!CreateUploadBuffer(dev5, positions, vbBytes, vbUpload) ||
			!CreateUploadBuffer(dev5, indices, ibBytes, ibUpload) ||
			!CreateDefaultBuffer(dev5, vbBytes, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, vbGpu, L"xrDX12_DXR_TmpVB") ||
			!CreateDefaultBuffer(dev5, ibBytes, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, ibGpu, L"xrDX12_DXR_TmpIB"))
		{
			return false;
		}

		D3D12_RAYTRACING_GEOMETRY_DESC geomDesc{};
		geomDesc.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
		geomDesc.Flags = opaque ? D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE : D3D12_RAYTRACING_GEOMETRY_FLAG_NONE;
		geomDesc.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
		geomDesc.Triangles.VertexCount = posCount;
		geomDesc.Triangles.VertexBuffer.StartAddress = vbGpu->GetGPUVirtualAddress();
		geomDesc.Triangles.VertexBuffer.StrideInBytes = sizeof(Fvector);
		geomDesc.Triangles.IndexFormat = DXGI_FORMAT_R32_UINT;
		geomDesc.Triangles.IndexCount = idxCount;
		geomDesc.Triangles.IndexBuffer = ibGpu->GetGPUVirtualAddress();

		D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS blasInputs{};
		blasInputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
		blasInputs.Flags =
			D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE |
			D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_COMPACTION;
		blasInputs.NumDescs = 1;
		blasInputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
		blasInputs.pGeometryDescs = &geomDesc;

		D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO blasInfo{};
		dev5->GetRaytracingAccelerationStructurePrebuildInfo(&blasInputs, &blasInfo);
		if (blasInfo.ResultDataMaxSizeInBytes == 0)
			return false;
		if (outRawBytes)
			*outRawBytes = blasInfo.ResultDataMaxSizeInBytes;

		ComPtr<ID3D12Resource> rawBlasRes, blasScratch, postbuildInfoGpu, postbuildReadback;
		if (!CreateDefaultBuffer(dev5, blasInfo.ResultDataMaxSizeInBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
				D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, rawBlasRes, L"xrDX12_DXR_RawBLAS") ||
			!CreateDefaultBuffer(dev5, blasInfo.ScratchDataSizeInBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
				D3D12_RESOURCE_STATE_COMMON, blasScratch, L"xrDX12_DXR_BlasScratch") ||
			!CreateDefaultBuffer(dev5, 256ull, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
				D3D12_RESOURCE_STATE_UNORDERED_ACCESS, postbuildInfoGpu, L"xrDX12_DXR_CompactionSize") ||
			!CreateReadbackBuffer(dev5, 256ull, postbuildReadback))
		{
			return false;
		}

		// Step 1: Upload geometry, build raw BLAS, query compacted size
		{
			ID3D12GraphicsCommandList* rawCmd = dev.BeginImmediateCommands(xrDX12::EQueueType::Direct);
			if (!rawCmd)
				return false;
			ComPtr<ID3D12GraphicsCommandList4> cmd4;
			if (FAILED(rawCmd->QueryInterface(IID_PPV_ARGS(&cmd4))) || !cmd4)
			{
				dev.EndImmediateCommands(xrDX12::EQueueType::Direct, true);
				return false;
			}

			rawCmd->CopyBufferRegion(vbGpu.Get(), 0, vbUpload.Get(), 0, vbBytes);
			rawCmd->CopyBufferRegion(ibGpu.Get(), 0, ibUpload.Get(), 0, ibBytes);

			D3D12_RESOURCE_BARRIER copyBarriers[2]{};
			copyBarriers[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
			copyBarriers[0].Transition.pResource = vbGpu.Get();
			copyBarriers[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
			copyBarriers[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
			copyBarriers[0].Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

			copyBarriers[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
			copyBarriers[1].Transition.pResource = ibGpu.Get();
			copyBarriers[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
			copyBarriers[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
			copyBarriers[1].Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
			rawCmd->ResourceBarrier(2, copyBarriers);

			D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC blasBuild{};
			blasBuild.DestAccelerationStructureData = rawBlasRes->GetGPUVirtualAddress();
			blasBuild.Inputs = blasInputs;
			blasBuild.ScratchAccelerationStructureData = blasScratch->GetGPUVirtualAddress();

			D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC postDesc{};
			postDesc.DestBuffer = postbuildInfoGpu->GetGPUVirtualAddress();
			postDesc.InfoType = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE;
			cmd4->BuildRaytracingAccelerationStructure(&blasBuild, 1, &postDesc);

			D3D12_RESOURCE_BARRIER postBarrier{};
			postBarrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
			postBarrier.Transition.pResource = postbuildInfoGpu.Get();
			postBarrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
			postBarrier.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
			postBarrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
			rawCmd->ResourceBarrier(1, &postBarrier);

			rawCmd->CopyBufferRegion(postbuildReadback.Get(), 0, postbuildInfoGpu.Get(), 0, sizeof(uint64_t));
			dev.EndImmediateCommands(xrDX12::EQueueType::Direct, true);
		}

		uint64_t compactedBytes = 0;
		{
			void* mapped = nullptr;
			D3D12_RANGE rr{ 0, sizeof(uint64_t) };
			if (SUCCEEDED(postbuildReadback->Map(0, &rr, &mapped)) && mapped)
			{
				std::memcpy(&compactedBytes, mapped, sizeof(uint64_t));
				D3D12_RANGE wr{ 0, 0 };
				postbuildReadback->Unmap(0, &wr);
			}
		}

		if (compactedBytes > 0 && compactedBytes < blasInfo.ResultDataMaxSizeInBytes)
		{
			ComPtr<ID3D12Resource> compactRes;
			if (CreateDefaultBuffer(dev5, compactedBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
				D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, compactRes, debugName))
			{
				ID3D12GraphicsCommandList* rawCmd = dev.BeginImmediateCommands(xrDX12::EQueueType::Direct);
				ComPtr<ID3D12GraphicsCommandList4> cmd4;
				if (rawCmd && SUCCEEDED(rawCmd->QueryInterface(IID_PPV_ARGS(&cmd4))) && cmd4)
				{
					cmd4->CopyRaytracingAccelerationStructure(
						compactRes->GetGPUVirtualAddress(),
						rawBlasRes->GetGPUVirtualAddress(),
						D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_COMPACT);

					D3D12_RESOURCE_BARRIER compactUav{};
					compactUav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
					compactUav.UAV.pResource = compactRes.Get();
					rawCmd->ResourceBarrier(1, &compactUav);
				}
				dev.EndImmediateCommands(xrDX12::EQueueType::Direct, true);
				outBlas = std::move(compactRes);
				outBytes = compactedBytes;
				return true;
			}
		}

		outBlas = std::move(rawBlasRes);
		outBytes = blasInfo.ResultDataMaxSizeInBytes;
		return true;
	}

	bool CompileBindlessComputePso(const char* file, const char* entry,
		std::unique_ptr<xrDX12::CDx12ShaderModule>& outMod, ID3D12PipelineState*& outPso)
	{
		ID3D12RootSignature* bindlessRS = xrDX12::CDx12PsoCache::Instance().GetBindlessRootSig();
		if (!bindlessRS)
			return false;

		auto mod = std::make_unique<xrDX12::CDx12ShaderModule>();
		if (!mod->CompileFileDXIL(file, entry, xrDX12::EShaderStage::Compute))
			return false;

		D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
		desc.pRootSignature = bindlessRS;
		desc.CS = mod->GetBytecode();
		xrDX12::SComputePsoKey key{};
		key.csHash = mod->GetHash();
		key.usesBindlessRootSig = true;
		ID3D12PipelineState* pso = xrDX12::CDx12PsoCache::Instance().GetOrCreateComputePso(key, desc);
		if (!pso)
			return false;

		outMod = std::move(mod);
		outPso = pso;
		return true;
	}

	void CopyFmatrixToDxrTransform(const Fmatrix& m, float dst[3][4])
	{
		// X-Ray row-vector Fmatrix (v * M) -> D3D12 row-major 3x4 (column-vector transpose)
		dst[0][0] = m._11; dst[0][1] = m._21; dst[0][2] = m._31; dst[0][3] = m._41;
		dst[1][0] = m._12; dst[1][1] = m._22; dst[1][2] = m._32; dst[1][3] = m._42;
		dst[2][0] = m._13; dst[2][1] = m._23; dst[2][2] = m._33; dst[2][3] = m._43;
	}
}

CDxrManagerDX12& CDxrManagerDX12::Instance()
{
	static CDxrManagerDX12 s_instance;
	return s_instance;
}

u32 CDxrManagerDX12::PackOctNormal(const Fvector& inN)
{
	Fvector n = inN;
	const float l2 = n.square_magnitude();
	if (l2 > 1e-8f)
		n.mul(1.0f / _sqrt(l2));
	else
		n.set(0.0f, 1.0f, 0.0f);

	const float l1 = _abs(n.x) + _abs(n.y) + _abs(n.z);
	float ox = n.x / _max(l1, 1e-6f);
	float oy = n.y / _max(l1, 1e-6f);
	if (n.z < 0.0f)
	{
		const float tx = (1.0f - _abs(oy)) * (ox >= 0.0f ? 1.0f : -1.0f);
		const float ty = (1.0f - _abs(ox)) * (oy >= 0.0f ? 1.0f : -1.0f);
		ox = tx;
		oy = ty;
	}
	const int16_t ix = static_cast<int16_t>(clampr(int(std::lround(ox * 32767.0f)), -32767, 32767));
	const int16_t iy = static_cast<int16_t>(clampr(int(std::lround(oy * 32767.0f)), -32767, 32767));
	return (u32(uint16_t(ix))) | (u32(uint16_t(iy)) << 16u);
}

void CDxrManagerDX12::CheckCameraCut(const Fvector& camPos)
{
	if (m_prevCamPosValid && m_prevCamPos.distance_to_sqr(camPos) > 625.0f)
		InvalidateHistory();
	m_prevCamPos = camPos;
	m_prevCamPosValid = true;
}

bool CDxrManagerDX12::EnsureShaders()
{
	if (m_shadersReady)
		return true;
	if (m_shadersAttempted)
		return false;
	m_shadersAttempted = true;

	auto& dev = xrDX12::CDx12Device::Instance();
	const auto& caps = dev.GetCaps();
	if (!dev.IsCreated() || !caps.supportsRaytracing11 || !caps.supportsShaderModel66 ||
		!dev.GetDevice5() || !xrShaderCompiler::IsDxcAvailable())
	{
		return false;
	}

	if (CompileBindlessComputePso("native_dxr_shadows.hlsl", "CSMain", m_csShadows, m_psoShadows) &&
		CompileBindlessComputePso("native_dxr_shadows.hlsl", "CSTemporal", m_csShadowsTemporal, m_psoShadowsTemporal) &&
		CompileBindlessComputePso("native_dxr_shadows.hlsl", "CSDenoise", m_csShadowsDenoise, m_psoShadowsDenoise) &&
		CompileBindlessComputePso("native_dxr_ao.hlsl", "CSMain", m_csAo, m_psoAo) &&
		CompileBindlessComputePso("native_dxr_ao.hlsl", "CSDenoiseAO", m_csAoDenoise, m_psoAoDenoise) &&
		CompileBindlessComputePso("native_dxr_reflections.hlsl", "CSMain", m_csRefl, m_psoRefl) &&
		CompileBindlessComputePso("native_dxr_reflections.hlsl", "CSResolve", m_csReflResolve, m_psoReflResolve) &&
		CompileBindlessComputePso("native_dxr_gi.hlsl", "CSMain", m_csGi, m_psoGi) &&
		CompileBindlessComputePso("native_dxr_gi.hlsl", "CSDenoise", m_csGiDenoise, m_psoGiDenoise) &&
		CompileBindlessComputePso("native_dxr_sharc.hlsl", "CSUpdate", m_csSharcUpdate, m_psoSharcUpdate) &&
		CompileBindlessComputePso("native_dxr_sharc.hlsl", "CSResolve", m_csSharcResolve, m_psoSharcResolve) &&
		CompileBindlessComputePso("native_dxr_sharc.hlsl", "CSClear", m_csSharcClear, m_psoSharcClear) &&
		CompileBindlessComputePso("native_dxr_dyn_lights.hlsl", "CSMain", m_csDynLights, m_psoDynLights) &&
		CompileBindlessComputePso("native_dxr_dyn_lights.hlsl", "CSDenoise", m_csDynLightsDenoise, m_psoDynLightsDenoise))
	{
		m_shadersReady = true;
		Msg("* [DX12 DXR 1.1] SM 6.6 Inline RayQuery suite (Hit-Surface + SHARC + Dynamic TLAS + RT Sun/DynLights/AO/Refl/GI + SVGF) compiled & READY.");
		return true;
	}

	Msg("~ [DX12 DXR 1.1] DXC SM 6.6 Inline RayQuery compile failed; DXR disabled.");
	return false;
}

bool CDxrManagerDX12::EnsureGuideShader()
{
	if (m_guideShaderReady)
		return true;
	if (m_guideShaderAttempted)
		return false;
	m_guideShaderAttempted = true;

	auto& dev = xrDX12::CDx12Device::Instance();
	const auto& caps = dev.GetCaps();
	if (!dev.IsCreated() || !caps.supportsShaderModel66 || !xrShaderCompiler::IsDxcAvailable())
		return false;

	if (CompileBindlessComputePso("native_dlss_rr_guides.hlsl", "CSMain", m_csRrGuides, m_psoRrGuides))
	{
		m_guideShaderReady = true;
		Msg("* [DX12 DLSS-RR] SM 6.6 G-Buffer guide packer compiled & READY.");
		return true;
	}
	return false;
}

bool CDxrManagerDX12::EnsureSharcResources()
{
	if (m_sharcReady)
		return true;
	if (!m_sharcHashBuf.CreateStructured("DxrSharcHash", kSharcCapacity, sizeof(u32) * 2u, true) ||
		!m_sharcAccumBuf.CreateStructured("DxrSharcAccum", kSharcCapacity, sizeof(u32) * 4u, true) ||
		!m_sharcResolvedBuf.CreateStructured("DxrSharcResolved", kSharcCapacity, sizeof(float) * 4u, true))
	{
		m_sharcHashBuf.Destroy();
		m_sharcAccumBuf.Destroy();
		m_sharcResolvedBuf.Destroy();
		return false;
	}
	m_sharcReady = true;
	m_sharcNeedsClear = true;
	return true;
}

bool CDxrManagerDX12::EnsureDynamicTlasResources()
{
	if (m_dynTlasReady)
		return true;

	auto& dev = xrDX12::CDx12Device::Instance();
	ID3D12Device5* dev5 = dev.GetDevice5();
	if (!dev.IsCreated() || !dev5)
		return false;

	D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS tlasInputs{};
	tlasInputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
	tlasInputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
	tlasInputs.NumDescs = kMaxDynInstances;
	tlasInputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;

	D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info{};
	dev5->GetRaytracingAccelerationStructurePrebuildInfo(&tlasInputs, &info);
	if (info.ResultDataMaxSizeInBytes == 0)
		return false;

	const uint64_t instBytes = uint64_t(kMaxDynInstances) * sizeof(D3D12_RAYTRACING_INSTANCE_DESC);
	for (u32 i = 0; i < xrDX12::kMaxFramesInFlight; ++i)
	{
		if (!CreateDefaultBuffer(dev5, info.ResultDataMaxSizeInBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
				D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, m_dynTlasRes[i], L"xrDX12_DXR_DynTLAS") ||
			!CreateDefaultBuffer(dev5, info.ScratchDataSizeInBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
				D3D12_RESOURCE_STATE_COMMON, m_dynTlasScratch[i], L"xrDX12_DXR_DynTlasScratch") ||
			!CreateUploadBuffer(dev5, nullptr, instBytes, m_dynTlasInstBuf[i]))
		{
			return false;
		}
		m_dynTlasSrv[i] = dev.GetSrvUavHeap().Allocate();
		if (!m_dynTlasSrv[i].IsValid())
			return false;

		D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
		sd.Format = DXGI_FORMAT_UNKNOWN;
		sd.ViewDimension = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
		sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		sd.RaytracingAccelerationStructure.Location = m_dynTlasRes[i]->GetGPUVirtualAddress();
		dev.GetSrvUavHeap().WriteSrv(dev.GetDevice(), m_dynTlasSrv[i].index, nullptr, &sd);
	}

	m_dynTlasReady = true;
	return true;
}

bool CDxrManagerDX12::BuildProxyBlases()
{
	auto& dev = xrDX12::CDx12Device::Instance();
	if (!dev.IsCreated() || !dev.GetDevice5())
		return false;

	// 1. Unit capsule proxy BLAS (radius 0.5, height 1.0 centered at origin along Y) for NPCs/mutants
	if (!m_capsuleBlasRes)
	{
		std::vector<Fvector> verts;
		std::vector<u32> idx;
		const u32 segs = 10u;
		const u32 rings = 6u;
		for (u32 r = 0; r <= rings; ++r)
		{
			const float v = float(r) / float(rings);
			const float phi = v * PI;
			const float sinP = std::sin(phi);
			const float cosP = std::cos(phi);
			const float y = cosP * 0.5f;
			const float rad = sinP * 0.5f;
			for (u32 s = 0; s < segs; ++s)
			{
				const float theta = (float(s) / float(segs)) * PI_MUL_2;
				verts.push_back(Fvector{ std::cos(theta) * rad, y, std::sin(theta) * rad });
			}
		}
		for (u32 r = 0; r < rings; ++r)
		{
			for (u32 s = 0; s < segs; ++s)
			{
				const u32 sn = (s + 1u) % segs;
				const u32 a = r * segs + s;
				const u32 b = r * segs + sn;
				const u32 c = (r + 1u) * segs + s;
				const u32 d = (r + 1u) * segs + sn;
				idx.push_back(a); idx.push_back(c); idx.push_back(b);
				idx.push_back(b); idx.push_back(c); idx.push_back(d);
			}
		}
		uint64_t bytes = 0;
		BuildCompactedTriangleBlas(dev, verts.data(), u32(verts.size()), idx.data(), u32(idx.size()),
			true, L"xrDX12_DXR_CapsuleProxyBLAS", m_capsuleBlasRes, bytes);
	}

	// 2. Unit box proxy BLAS ([-0.5..+0.5]^3) for dynamic props/doors/vehicles
	if (!m_boxBlasRes)
	{
		static const Fvector kBoxVerts[8] = {
			{ -0.5f, -0.5f, -0.5f }, {  0.5f, -0.5f, -0.5f },
			{  0.5f,  0.5f, -0.5f }, { -0.5f,  0.5f, -0.5f },
			{ -0.5f, -0.5f,  0.5f }, {  0.5f, -0.5f,  0.5f },
			{  0.5f,  0.5f,  0.5f }, { -0.5f,  0.5f,  0.5f },
		};
		static const u32 kBoxIdx[36] = {
			0,2,1, 0,3,2, 4,5,6, 4,6,7,
			0,1,5, 0,5,4, 2,3,7, 2,7,6,
			1,2,6, 1,6,5, 3,0,4, 3,4,7
		};
		uint64_t bytes = 0;
		BuildCompactedTriangleBlas(dev, kBoxVerts, 8u, kBoxIdx, 36u,
			true, L"xrDX12_DXR_BoxProxyBLAS", m_boxBlasRes, bytes);
	}
	return m_capsuleBlasRes != nullptr && m_boxBlasRes != nullptr;
}

bool CDxrManagerDX12::EnsureSizeResources(u32 width, u32 height)
{
	std::lock_guard<std::mutex> lock(m_resMutex);
	if (width == 0 || height == 0)
		return false;
	if (m_width == width && m_height == height && m_shadowOutTex.IsValid() && m_aoHistTex[0].IsValid() &&
		m_reflHistTex[0].IsValid() && m_giHistTex[0].IsValid())
	{
		return true;
	}

	ReleaseSizeResources();

	const u32 halfW = std::max(width / 2u, 1u);
	const u32 halfH = std::max(height / 2u, 1u);

	if (!m_shadowRawTex.Create("DxrShadowRaw", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_shadowHistTex[0].Create("DxrShadowHist0", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_shadowHistTex[1].Create("DxrShadowHist1", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_shadowOutTex.Create("DxrShadowOut", width, height, DXGI_FORMAT_R8_UNORM, 1, true) ||
		!m_aoRawTex.Create("DxrAoRaw", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_aoHistTex[0].Create("DxrAoHist0", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_aoHistTex[1].Create("DxrAoHist1", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_reflRawTex.Create("DxrReflRaw", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_reflMetaTex.Create("DxrReflMeta", width, height, DXGI_FORMAT_R8G8B8A8_UNORM, 1, true) ||
		!m_reflHitDistTex.Create("DxrReflHitDist", width, height, DXGI_FORMAT_R16_FLOAT, 1, true) ||
		!m_reflHistTex[0].Create("DxrReflHist0", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_reflHistTex[1].Create("DxrReflHist1", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_giRawTex.Create("DxrGiRaw", halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_giHistTex[0].Create("DxrGiHist0", halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_giHistTex[1].Create("DxrGiHist1", halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true))
	{
		ReleaseSizeResources();
		return false;
	}

	auto& dev = xrDX12::CDx12Device::Instance();
	if (ID3D12GraphicsCommandList* cmd = dev.GetCommandList())
	{
		m_shadowHistTex[0].ClearUavFloat(cmd, 1.0f, 0.0f, 0.0f, 0.0f);
		m_shadowHistTex[1].ClearUavFloat(cmd, 1.0f, 0.0f, 0.0f, 0.0f);
		m_shadowOutTex.ClearUavFloat(cmd, 1.0f, 1.0f, 1.0f, 1.0f);
		m_aoHistTex[0].ClearUavFloat(cmd, 0.0f, 0.5f, 1.0f, 1.0f);
		m_aoHistTex[1].ClearUavFloat(cmd, 0.0f, 0.5f, 1.0f, 1.0f);
		m_reflHitDistTex.ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 0.0f);
		m_reflHistTex[0].ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 0.0f);
		m_reflHistTex[1].ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 0.0f);
		m_giHistTex[0].ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 1.0f);
		m_giHistTex[1].ClearUavFloat(cmd, 0.0f, 0.0f, 0.0f, 1.0f);
	}

	m_width = width;
	m_height = height;
	m_halfW = halfW;
	m_halfH = halfH;
	InvalidateHistory();
	return true;
}

bool CDxrManagerDX12::EnsureGuideResources(u32 width, u32 height)
{
	if (width == 0 || height == 0)
		return false;
	if (m_guideW == width && m_guideH == height && m_rrDiffAlbedoTex.IsValid() &&
		m_rrSpecAlbedoTex.IsValid() && m_rrNormRoughTex.IsValid())
	{
		return true;
	}

	ReleaseGuideResources();

	if (!m_rrDiffAlbedoTex.Create("DlssRRDiffAlbedo", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_rrSpecAlbedoTex.Create("DlssRRSpecAlbedo", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_rrNormRoughTex.Create("DlssRRNormRough", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true))
	{
		ReleaseGuideResources();
		return false;
	}

	m_guideW = width;
	m_guideH = height;
	return true;
}

void CDxrManagerDX12::ReleaseSizeResources()
{
	m_shadowRawTex.Destroy();
	m_shadowHistTex[0].Destroy();
	m_shadowHistTex[1].Destroy();
	m_shadowOutTex.Destroy();
	m_aoRawTex.Destroy();
	m_aoHistTex[0].Destroy();
	m_aoHistTex[1].Destroy();
	m_reflRawTex.Destroy();
	m_reflMetaTex.Destroy();
	m_reflHitDistTex.Destroy();
	m_reflHistTex[0].Destroy();
	m_reflHistTex[1].Destroy();
	m_giRawTex.Destroy();
	m_giHistTex[0].Destroy();
	m_giHistTex[1].Destroy();
	m_dynLightRawTex.Destroy();
	m_width = 0;
	m_height = 0;
	m_halfW = 0;
	m_halfH = 0;
	InvalidateHistory();
}

void CDxrManagerDX12::ReleaseGuideResources()
{
	m_rrDiffAlbedoTex.Destroy();
	m_rrSpecAlbedoTex.Destroy();
	m_rrNormRoughTex.Destroy();
	m_guideW = 0;
	m_guideH = 0;
}

void CDxrManagerDX12::SetLevelGeometry(SDxrLevelGeometry&& geometry)
{
	m_pendingGeometry = std::move(geometry);
}

void CDxrManagerDX12::EnsureLevelAS()
{
	if (!ps_r4_native_graphics || !ps_r5_dxr || m_asReady || m_pendingGeometry.opaqueVerts.empty())
		return;

	// Taken out first: the build unloads the old level, which also drops pending geometry
	const SDxrLevelGeometry g = std::move(m_pendingGeometry);
	m_pendingGeometry = {};
	BuildStaticLevelAS(
		g.opaqueVerts.data(), u32(g.opaqueVerts.size()),
		g.opaqueIndices.data(), u32(g.opaqueIndices.size()),
		g.foliageVerts.empty() ? nullptr : g.foliageVerts.data(), u32(g.foliageVerts.size()),
		g.foliageIndices.empty() ? nullptr : g.foliageIndices.data(), u32(g.foliageIndices.size()),
		g.materials);
}

bool CDxrManagerDX12::BuildStaticLevelAS(
	const SDxrVertexGPU* opaqueVerts, u32 opaqueVertCount,
	const u32* opaqueIndices, u32 opaqueIdxCount,
	const SDxrVertexGPU* foliageVerts, u32 foliageVertCount,
	const u32* foliageIndices, u32 foliageIdxCount,
	const std::vector<SDxrMaterialInit>& materials)
{
	UnloadLevel();

	auto& dev = xrDX12::CDx12Device::Instance();
	const auto& caps = dev.GetCaps();
	ID3D12Device5* dev5 = dev.GetDevice5();
	if (!dev.IsCreated() || !caps.supportsRaytracing11 || !caps.supportsShaderModel66 || !dev5)
		return false;
	if (!opaqueVerts || opaqueVertCount == 0 || !opaqueIndices || opaqueIdxCount < 3u)
		return false;

	CTimer timer;
	timer.Start();

	// 1. Build compacted static opaque BLAS
	std::vector<Fvector> opaquePos(opaqueVertCount);
	for (u32 i = 0; i < opaqueVertCount; ++i)
		opaquePos[i] = opaqueVerts[i].pos;

	ComPtr<ID3D12Resource> opaqueBlas;
	uint64_t opaqueBlasBytes = 0, opaqueRawBytes = 0;
	if (!BuildCompactedTriangleBlas(dev, opaquePos.data(), opaqueVertCount, opaqueIndices, opaqueIdxCount,
		true, L"xrDX12_DXR_StaticOpaqueBLAS", opaqueBlas, opaqueBlasBytes, &opaqueRawBytes))
	{
		return false;
	}

	// 2. Build optional compacted alpha-tested foliage BLAS (non-opaque for RayQuery leaf cutouts)
	ComPtr<ID3D12Resource> foliageBlas;
	uint64_t foliageBlasBytes = 0;
	const bool hasFoliage = (foliageVerts && foliageVertCount > 0 && foliageIndices && foliageIdxCount >= 3u);
	if (hasFoliage)
	{
		std::vector<Fvector> folPos(foliageVertCount);
		for (u32 i = 0; i < foliageVertCount; ++i)
			folPos[i] = foliageVerts[i].pos;
		BuildCompactedTriangleBlas(dev, folPos.data(), foliageVertCount, foliageIndices, foliageIdxCount,
			false, L"xrDX12_DXR_StaticFoliageBLAS", foliageBlas, foliageBlasBytes);
	}

	// 3. Build single-instance static opaque TLAS (zero-overhead default when r5_dxr_dynamic_tlas == 0)
	D3D12_RAYTRACING_INSTANCE_DESC inst{};
	inst.Transform[0][0] = 1.0f;
	inst.Transform[1][1] = 1.0f;
	inst.Transform[2][2] = 1.0f;
	inst.InstanceID = 0;
	inst.InstanceMask = 0xFFu;
	inst.InstanceContributionToHitGroupIndex = 0;
	inst.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_OPAQUE;
	inst.AccelerationStructure = opaqueBlas->GetGPUVirtualAddress();

	ComPtr<ID3D12Resource> instUpload;
	if (!CreateUploadBuffer(dev5, &inst, sizeof(inst), instUpload))
		return false;

	D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS tlasInputs{};
	tlasInputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
	tlasInputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
	tlasInputs.NumDescs = 1;
	tlasInputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
	tlasInputs.InstanceDescs = instUpload->GetGPUVirtualAddress();

	D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO tlasInfo{};
	dev5->GetRaytracingAccelerationStructurePrebuildInfo(&tlasInputs, &tlasInfo);
	if (tlasInfo.ResultDataMaxSizeInBytes == 0)
		return false;

	ComPtr<ID3D12Resource> tlasRes, tlasScratch;
	if (!CreateDefaultBuffer(dev5, tlasInfo.ResultDataMaxSizeInBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, tlasRes, L"xrDX12_DXR_StaticTLAS") ||
		!CreateDefaultBuffer(dev5, tlasInfo.ScratchDataSizeInBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			D3D12_RESOURCE_STATE_COMMON, tlasScratch, L"xrDX12_DXR_TlasScratch"))
	{
		return false;
	}

	{
		ID3D12GraphicsCommandList* rawCmd = dev.BeginImmediateCommands(xrDX12::EQueueType::Direct);
		if (!rawCmd)
			return false;
		ComPtr<ID3D12GraphicsCommandList4> cmd4;
		if (FAILED(rawCmd->QueryInterface(IID_PPV_ARGS(&cmd4))) || !cmd4)
		{
			dev.EndImmediateCommands(xrDX12::EQueueType::Direct, true);
			return false;
		}

		D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC tlasBuild{};
		tlasBuild.DestAccelerationStructureData = tlasRes->GetGPUVirtualAddress();
		tlasBuild.Inputs = tlasInputs;
		tlasBuild.ScratchAccelerationStructureData = tlasScratch->GetGPUVirtualAddress();
		cmd4->BuildRaytracingAccelerationStructure(&tlasBuild, 0, nullptr);

		D3D12_RESOURCE_BARRIER tlasUav{};
		tlasUav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
		tlasUav.UAV.pResource = tlasRes.Get();
		rawCmd->ResourceBarrier(1, &tlasUav);
		dev.EndImmediateCommands(xrDX12::EQueueType::Direct, true);
	}

	const xrDX12::SDescriptorIndex srvSlot = dev.GetSrvUavHeap().Allocate();
	if (!srvSlot.IsValid())
		return false;

	D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
	srvDesc.Format = DXGI_FORMAT_UNKNOWN;
	srvDesc.ViewDimension = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
	srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	srvDesc.RaytracingAccelerationStructure.Location = tlasRes->GetGPUVirtualAddress();
	dev.GetSrvUavHeap().WriteSrv(dev.GetDevice(), srvSlot.index, nullptr, &srvDesc);

	// 4. Upload unified bindless hit-surface vertex, index & material buffers
	std::vector<SDxrVertexGPU> combinedVerts;
	combinedVerts.reserve(opaqueVertCount + (foliageBlas ? foliageVertCount : 0u));
	combinedVerts.insert(combinedVerts.end(), opaqueVerts, opaqueVerts + opaqueVertCount);
	if (foliageBlas)
		combinedVerts.insert(combinedVerts.end(), foliageVerts, foliageVerts + foliageVertCount);

	std::vector<u32> combinedIndices;
	combinedIndices.reserve(opaqueIdxCount + (foliageBlas ? foliageIdxCount : 0u));
	combinedIndices.insert(combinedIndices.end(), opaqueIndices, opaqueIndices + opaqueIdxCount);
	if (foliageBlas)
	{
		for (u32 i = 0; i < foliageIdxCount; ++i)
			combinedIndices.push_back(opaqueVertCount + foliageIndices[i]);
	}

	m_materialsCpu = materials;
	if (m_materialsCpu.empty())
		m_materialsCpu.push_back(SDxrMaterialInit{});

	std::vector<SDxrMaterialGPU> initMats(m_materialsCpu.size());
	for (size_t i = 0; i < m_materialsCpu.size(); ++i)
	{
		initMats[i].albedoSrvIdx = kInvalidSrv;
		initMats[i].flags = m_materialsCpu[i].flags;
		initMats[i].alphaRef = m_materialsCpu[i].alphaRef;
		initMats[i].roughness = m_materialsCpu[i].roughness;
	}

	UploadStaticBufferImmediate(m_dxrVertsBuf, "DxrHitVerts", combinedVerts.data(), u32(combinedVerts.size()), sizeof(SDxrVertexGPU));
	UploadStaticBufferImmediate(m_dxrIndicesBuf, "DxrHitIndices", combinedIndices.data(), u32(combinedIndices.size()), sizeof(u32));
	UploadStaticBufferImmediate(m_dxrMaterialsBuf, "DxrHitMaterials", initMats.data(), u32(initMats.size()), sizeof(SDxrMaterialGPU));

	m_worldLightsBuf.CreateStructured("DxrWorldLights", kMaxWorldLights, sizeof(SDxrWorldLightGPU), false);
	m_rtDynLightsBuf.CreateStructured("DxrRtDynLights", kMaxRtDynLights, sizeof(SDxrWorldLightGPU), false);

	m_blasRes = std::move(opaqueBlas);
	m_foliageBlasRes = std::move(foliageBlas);
	m_tlasRes = std::move(tlasRes);
	m_tlasSrv = srvSlot;
	m_activeTlasSrv = srvSlot;
	m_foliageIdxOffset = opaqueIdxCount;
	m_triCount = (opaqueIdxCount + (m_foliageBlasRes ? foliageIdxCount : 0u)) / 3u;
	m_asTotalBytes = opaqueBlasBytes + foliageBlasBytes + tlasInfo.ResultDataMaxSizeInBytes;
	m_materialsDirty = true;
	m_lastMatRefreshFrame = u32(-1);
	m_lastMatSrvVer = 0;
	m_asReady = true;
	InvalidateHistory();

	// Compile DXR SM 6.6 shaders immediately so r5_dxr can be toggled live at any time
	EnsureShaders();

	Msg("* [DX12 DXR 1.1] Built COMPACTED static level BLAS+TLAS: %u tris (%u opaque + %u foliage), %u mats (%.1f MB -> %.1f MB AS) in %u ms (Shaders=%s).",
		m_triCount, opaqueIdxCount / 3u, m_foliageBlasRes ? (foliageIdxCount / 3u) : 0u,
		u32(m_materialsCpu.size()),
		double(opaqueRawBytes) / (1024.0 * 1024.0),
		double(m_asTotalBytes) / (1024.0 * 1024.0),
		timer.GetElapsed_ms(),
		m_shadersReady ? "READY" : "UNAVAILABLE");
	return true;
}

void CDxrManagerDX12::RefreshMaterialTable(ID3D12GraphicsCommandList* cmd, u32 frameSlot, u32 frameIndex)
{
	if (!cmd || !m_dxrMaterialsBuf.IsValid() || m_materialsCpu.empty())
		return;
	// Refresh immediately whenever CTextureStreamerDX12 promotes/demotes/unloads any texture so
	// m_dxrMaterialsBuf can NEVER reference a demoted hiTex SRV after its 3-frame deferred release
	// (prevents GPU SM Warp MMU Fault / DXGI_ERROR_DEVICE_HUNG under VRAM pressure).
	const u64 curStreamVer = CTextureStreamerDX12::Instance().GetSrvVersion();
	if (!m_materialsDirty && m_lastMatSrvVer == curStreamVer &&
		m_lastMatRefreshFrame != u32(-1) && (frameIndex - m_lastMatRefreshFrame) < 64u)
		return;

	static std::vector<SDxrMaterialGPU> s_gpuMats;
	s_gpuMats.resize(m_materialsCpu.size());
	for (size_t i = 0; i < m_materialsCpu.size(); ++i)
	{
		const auto& src = m_materialsCpu[i];
		u32 srvIdx = kInvalidSrv;
		if (src.tex && src.tex->IsLoaded())
		{
			if (auto* srv = static_cast<xrDX12::SDx12SrvView*>(src.tex->get_SRView()))
			{
				const auto live = srv->GetLiveSrvIndex();
				if (live.IsValid())
					srvIdx = live.index;
			}
		}
		s_gpuMats[i].albedoSrvIdx = srvIdx;
		s_gpuMats[i].flags = src.flags;
		s_gpuMats[i].alphaRef = src.alphaRef;
		s_gpuMats[i].roughness = src.roughness;
	}

	if (m_dxrMaterialsBuf.UploadData(cmd, frameSlot, s_gpuMats.data(), uint64_t(s_gpuMats.size()) * sizeof(SDxrMaterialGPU)))
	{
		m_dxrMaterialsBuf.TransitionTo(cmd, kSrvAll);
		xrDX12::CDx12Device::Instance().FlushBarriers(cmd);
		m_materialsDirty = false;
		m_lastMatRefreshFrame = frameIndex;
		m_lastMatSrvVer = curStreamVer;
	}
}

bool CDxrManagerDX12::PrepareFrame(u32 width, u32 height, u32 frameIndex)
{
	if (!m_asReady || !EnsureShaders())
		return false;
	if (!EnsureSizeResources(width, height))
		return false;
	EnsureSharcResources();

	auto& dev = xrDX12::CDx12Device::Instance();
	if (ID3D12GraphicsCommandList* cmd = dev.GetCommandList(); cmd && dev.IsFrameActive())
	{
		RefreshMaterialTable(cmd, dev.GetFrameIndex(), frameIndex);
	}
	return true;
}

void CDxrManagerDX12::UpdateDynamicTLAS(const std::vector<SDxrDynamicInstance>& dynInstances, u32 /*frameIndex*/)
{
	m_lastDynInstCount = 0u;
	m_activeTlasSrv = m_tlasSrv;
	m_activeAlphaTest = false;

	if (!m_asReady || !ps_r4_native_graphics || !ps_r5_dxr || !ps_r5_dxr_dynamic_tlas)
		return;

	auto& dev = xrDX12::CDx12Device::Instance();
	ID3D12GraphicsCommandList* rawCmd = dev.GetCommandList();
	if (!rawCmd || !dev.IsFrameActive() || !EnsureDynamicTlasResources())
		return;

	BuildProxyBlases();

	ComPtr<ID3D12GraphicsCommandList4> cmd4;
	if (FAILED(rawCmd->QueryInterface(IID_PPV_ARGS(&cmd4))) || !cmd4)
		return;

	const u32 slot = dev.GetFrameIndex() % xrDX12::kMaxFramesInFlight;
	auto& instBuf = m_dynTlasInstBuf[slot];
	auto& tlasRes = m_dynTlasRes[slot];
	auto& scratchRes = m_dynTlasScratch[slot];
	if (!instBuf || !tlasRes || !scratchRes || !m_dynTlasSrv[slot].IsValid())
		return;

	PROF_EVENT("CDxrManagerDX12::UpdateDynamicTLAS", PROF_CAT(Rendering));

	D3D12_RAYTRACING_INSTANCE_DESC* mapped = nullptr;
	if (FAILED(instBuf->Map(0, nullptr, reinterpret_cast<void**>(&mapped))) || !mapped)
		return;

	u32 instCount = 0u;

	// Instance 0: Static opaque world geometry
	{
		D3D12_RAYTRACING_INSTANCE_DESC& d = mapped[instCount++];
		std::memset(&d, 0, sizeof(d));
		d.Transform[0][0] = 1.0f;
		d.Transform[1][1] = 1.0f;
		d.Transform[2][2] = 1.0f;
		d.InstanceID = 0u;
		d.InstanceMask = 0xFFu;
		d.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_OPAQUE;
		d.AccelerationStructure = m_blasRes->GetGPUVirtualAddress();
	}

	// Instance 1: Static alpha-tested foliage (if level has cutout trees/bushes/fences)
	if (m_foliageBlasRes && instCount < kMaxDynInstances)
	{
		D3D12_RAYTRACING_INSTANCE_DESC& d = mapped[instCount++];
		std::memset(&d, 0, sizeof(d));
		d.Transform[0][0] = 1.0f;
		d.Transform[1][1] = 1.0f;
		d.Transform[2][2] = 1.0f;
		d.InstanceID = 1u;
		d.InstanceMask = 0xFFu;
		d.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE | D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_NON_OPAQUE;
		d.AccelerationStructure = m_foliageBlasRes->GetGPUVirtualAddress();
		m_activeAlphaTest = true;
	}

	// Instances 2..N: Nearby dynamic NPC bone capsules & dynamic props/doors
	for (const auto& di : dynInstances)
	{
		if (instCount >= kMaxDynInstances)
			break;
		ID3D12Resource* blas = (di.proxyType == 0u) ? m_capsuleBlasRes.Get() : m_boxBlasRes.Get();
		if (!blas)
			continue;
		D3D12_RAYTRACING_INSTANCE_DESC& d = mapped[instCount];
		std::memset(&d, 0, sizeof(d));
		CopyFmatrixToDxrTransform(di.xform, d.Transform);
		d.InstanceID = instCount;
		d.InstanceMask = 0xFEu; // Rough stand-in shapes, hidden from reflections (mask 0x01)
		// Faces point inwards so the object inside does not shadow itself (the capsule is already built that way)
		d.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_OPAQUE |
			(di.proxyType == 0u ? D3D12_RAYTRACING_INSTANCE_FLAG_NONE : D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_FRONT_COUNTERCLOCKWISE);
		d.AccelerationStructure = blas->GetGPUVirtualAddress();
		++instCount;
	}

	instBuf->Unmap(0, nullptr);

	D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
	inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
	inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
	inputs.NumDescs = instCount;
	inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
	inputs.InstanceDescs = instBuf->GetGPUVirtualAddress();

	D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC buildDesc{};
	buildDesc.DestAccelerationStructureData = tlasRes->GetGPUVirtualAddress();
	buildDesc.Inputs = inputs;
	buildDesc.ScratchAccelerationStructureData = scratchRes->GetGPUVirtualAddress();
	dev.WriteGpuTimestamp(TS_DxrScene);
	cmd4->BuildRaytracingAccelerationStructure(&buildDesc, 0, nullptr);

	D3D12_RESOURCE_BARRIER uavBarrier{};
	uavBarrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
	uavBarrier.UAV.pResource = tlasRes.Get();
	rawCmd->ResourceBarrier(1, &uavBarrier);
	dev.WriteGpuTimestamp(TS_DxrScene + 1);

	m_activeTlasSrv = m_dynTlasSrv[slot];
	m_lastDynInstCount = instCount;
}

void CDxrManagerDX12::UpdateWorldLights(const SDxrWorldLightGPU* lights, u32 lightCount)
{
	m_worldLightCount = 0u;
	if (!lights || lightCount == 0u || !m_worldLightsBuf.IsValid())
		return;

	auto& dev = xrDX12::CDx12Device::Instance();
	ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
	if (!cmd || !dev.IsFrameActive())
		return;

	const u32 count = std::min(lightCount, kMaxWorldLights);
	if (m_worldLightsBuf.UploadData(cmd, dev.GetFrameIndex(), lights, uint64_t(count) * sizeof(SDxrWorldLightGPU)))
	{
		m_worldLightsBuf.TransitionTo(cmd, kSrvAll);
		dev.FlushBarriers(cmd);
		m_worldLightCount = count;
	}
}

CDxrManagerDX12::SDxrSceneCB CDxrManagerDX12::BuildSceneCB(
	const SR5ViewContext& vc,
	const CNativeWorldGI::SWgiSpecFallbackCB* wgiCb) const
{
	SDxrSceneCB sc{};
	if (wgiCb)
	{
		sc.vWgiClip0Origin = wgiCb->vClip0Origin;
		sc.vWgiClip0Extra  = wgiCb->vClip0Extra;
		sc.vWgiClip1Origin = wgiCb->vClip1Origin;
		sc.vWgiClip1Extra  = wgiCb->vClip1Extra;
	}

	const bool hasHitSurf = m_dxrVertsBuf.IsValid() && m_dxrIndicesBuf.IsValid() && m_dxrMaterialsBuf.IsValid();
	sc.vGeomIndices[0] = hasHitSurf ? m_dxrVertsBuf.GetSrv().index : kInvalidSrv;
	sc.vGeomIndices[1] = hasHitSurf ? m_dxrIndicesBuf.GetSrv().index : kInvalidSrv;
	sc.vGeomIndices[2] = hasHitSurf ? m_dxrMaterialsBuf.GetSrv().index : kInvalidSrv;
	sc.vGeomIndices[3] = m_foliageIdxOffset;

	const bool hasSharc = m_sharcReady && m_sharcHashBuf.IsValid() && m_sharcResolvedBuf.IsValid();
	sc.vCacheIndices[0] = hasSharc ? m_sharcHashBuf.GetSrv().index : kInvalidSrv;
	sc.vCacheIndices[1] = hasSharc ? m_sharcResolvedBuf.GetSrv().index : kInvalidSrv;
	sc.vCacheIndices[2] = (m_worldLightCount > 0 && m_worldLightsBuf.IsValid()) ? m_worldLightsBuf.GetSrv().index : kInvalidSrv;
	sc.vCacheIndices[3] = m_worldLightCount;

	sc.vSceneFlags[0] = hasHitSurf ? 1u : 0u;
	sc.vSceneFlags[1] = (hasSharc && !m_sharcNeedsClear) ? 1u : 0u;
	sc.vSceneFlags[2] = m_activeAlphaTest ? 1u : 0u;
	sc.vSceneFlags[3] = vc.frameIndex;

	const u32 smpWrap = xrDX12::NativePass::SmpLinearWrap().index;
	float smpWrapFloat = 0.0f;
	std::memcpy(&smpWrapFloat, &smpWrap, sizeof(u32));
	sc.vCamPosPad.set(vc.vCameraPos.x, vc.vCameraPos.y, vc.vCameraPos.z, smpWrapFloat);

	Fvector toSun{ -vc.vSunDir.x, -vc.vSunDir.y, -vc.vSunDir.z };
	toSun.normalize_safe();
	sc.vSunDirActive.set(toSun.x, toSun.y, toSun.z, vc.sunActive ? 1.0f : 0.0f);
	sc.vSunColorUnder.set(vc.vSunColor.x, vc.vSunColor.y, vc.vSunColor.z, ps_ssfx_is_underground ? 1.0f : 0.0f);
	sc.vHemiColorPad.set(vc.vHemiColor.x, vc.vHemiColor.y, vc.vHemiColor.z, 0.0f);
	return sc;
}

bool CDxrManagerDX12::DispatchSharcUpdate(
	xrDX12::CDx12RenderTarget* posRt,
	xrDX12::CDx12RenderTarget* colRt,
	xrDX12::CDx12RenderTarget* accumRt,
	xrDX12::CDx12RenderTarget* mvRt,
	xrDX12::CDx12NativeTexture3D* stbnTex,
	const SR5ViewContext& vc,
	u32 width,
	u32 height)
{
	m_sharcUpdatedThisFrame = false;
	if (!ps_r4_native_graphics || !ps_r5_dxr || (!ps_r5_dxr_reflections && !ps_r5_dxr_gi) || vc.isSVP)
		return false;
	if (!IsReady() || !EnsureSharcResources() || !posRt || !posRt->IsValid() || !colRt || !colRt->IsValid() ||
		!accumRt || !accumRt->IsValid() || !mvRt || !mvRt->IsValid() || !stbnTex || !stbnTex->IsValid())
	{
		return false;
	}

	auto& dev = xrDX12::CDx12Device::Instance();
	ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
	ID3D12RootSignature* bindlessRS = xrDX12::CDx12PsoCache::Instance().GetBindlessRootSig();
	if (!cmd || !dev.IsFrameActive() || !bindlessRS || !m_psoSharcUpdate || !m_psoSharcResolve || !m_psoSharcClear)
		return false;

	PROF_EVENT("CDxrManagerDX12::DispatchSharcUpdate", PROF_CAT(Rendering));
	CheckCameraCut(vc.vCameraPos);

	dev.WriteGpuTimestamp(TS_DxrCache);

	const u32 tileW = (width + 3u) / 4u;
	const u32 tileH = (height + 3u) / 4u;

	SDxrSharcPassCB cb{};
	cb.mInvView = vc.mInvView;
	cb.vProjParams.set(vc.mProj._11, vc.mProj._22, vc.mProj._31, vc.mProj._32);
	cb.vScreenInv.set(1.0f / float(width), 1.0f / float(height), float(tileW), float(tileH));
	const auto cbSlice = xrDX12::NativePass::UploadCB(&cb, sizeof(cb));

	uint32_t rc[16]{};
	rc[0]  = m_activeTlasSrv.index;
	rc[1]  = posRt->GetSrvIndex().index;
	rc[2]  = colRt->GetSrvIndex().index;
	rc[3]  = accumRt->GetSrvIndex().index;
	rc[4]  = mvRt->GetSrvIndex().index;
	rc[5]  = stbnTex->GetSrv().index;
	rc[6]  = m_sharcHashBuf.GetUav().index;
	rc[7]  = m_sharcAccumBuf.GetUav().index;
	rc[8]  = m_sharcResolvedBuf.GetUav().index;
	rc[9]  = width;
	rc[10] = height;
	rc[11] = vc.frameIndex;
	rc[12] =
		(CDX11ShaderCache::Instance().IsGBufferStereographic() ? 1u : 0u) |
		(CDX11ShaderCache::Instance().IsGBufferHemiSq() ? 2u : 0u);
	rc[13] = xrDX12::NativePass::SmpLinearWrap().index;

	// One-time / post-teleport GPU clear of SHARC hash table (100% D3D12-legal structured buffer clear)
	if (m_sharcNeedsClear)
	{
		m_sharcHashBuf.TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		m_sharcAccumBuf.TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		m_sharcResolvedBuf.TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		dev.FlushBarriers(cmd);

		cmd->SetComputeRootSignature(bindlessRS);
		cmd->SetPipelineState(m_psoSharcClear);
		cmd->SetComputeRoot32BitConstants(0, 16, rc, 0);
		cmd->SetComputeRootConstantBufferView(1, cbSlice.gpuAddr);
		cmd->Dispatch((kSharcCapacity + 63u) / 64u, 1u, 1u);

		D3D12_RESOURCE_BARRIER uavB[3]{};
		uavB[0].Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; uavB[0].UAV.pResource = m_sharcHashBuf.GetResource();
		uavB[1].Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; uavB[1].UAV.pResource = m_sharcAccumBuf.GetResource();
		uavB[2].Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; uavB[2].UAV.pResource = m_sharcResolvedBuf.GetResource();
		cmd->ResourceBarrier(3, uavB);
		m_sharcNeedsClear = false;
	}

	// Pass 1: Inject G-Buffer + 1/16th screen bounce rays into SHARC (reads prev resolved buffer lock-free!)
	SDxrSceneCB sceneCb = BuildSceneCB(vc, nullptr);
	sceneCb.vSceneFlags[1] = 0u; // Prevent UAV+SRV aliasing on sharcHashBuf during CSUpdate!
	const auto sceneSlice = xrDX12::NativePass::UploadCB(&sceneCb, sizeof(sceneCb));

	posRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
	colRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
	accumRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
	mvRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
	stbnTex->TransitionTo(cmd, kSrvAll);
	m_sharcHashBuf.TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	m_sharcAccumBuf.TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	m_sharcResolvedBuf.TransitionTo(cmd, kSrvAll);
	dev.FlushBarriers(cmd);

	cmd->SetComputeRootSignature(bindlessRS);
	cmd->SetPipelineState(m_psoSharcUpdate);
	cmd->SetComputeRoot32BitConstants(0, 16, rc, 0);
	cmd->SetComputeRootConstantBufferView(1, cbSlice.gpuAddr);
	cmd->SetComputeRootConstantBufferView(2, sceneSlice.gpuAddr);
	cmd->Dispatch((tileW + 7u) / 8u, (tileH + 7u) / 8u, 1u);

	// Pass 2: Resolve SHARC temporal EMA & evict stale cells
	m_sharcResolvedBuf.TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	dev.FlushBarriers(cmd);
	D3D12_RESOURCE_BARRIER uavSync[2]{};
	uavSync[0].Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; uavSync[0].UAV.pResource = m_sharcHashBuf.GetResource();
	uavSync[1].Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; uavSync[1].UAV.pResource = m_sharcAccumBuf.GetResource();
	cmd->ResourceBarrier(2, uavSync);

	cmd->SetPipelineState(m_psoSharcResolve);
	cmd->SetComputeRoot32BitConstants(0, 16, rc, 0);
	cmd->SetComputeRootConstantBufferView(1, cbSlice.gpuAddr);
	cmd->SetComputeRootConstantBufferView(2, sceneSlice.gpuAddr);
	cmd->Dispatch((kSharcCapacity + 63u) / 64u, 1u, 1u);

	// Transition SHARC hash & resolved buffers to SRV for Reflections + RTGI
	m_sharcHashBuf.TransitionTo(cmd, kSrvAll);
	m_sharcResolvedBuf.TransitionTo(cmd, kSrvAll);
	dev.FlushBarriers(cmd);
	dev.WriteGpuTimestamp(TS_DxrCache + 1);

	xrDX12::CDx12Backend::Instance().InvalidateBoundPipeline();
	m_sharcUpdatedThisFrame = true;
	++m_sharcDispatches;
	return true;
}

bool CDxrManagerDX12::DispatchRayTracedDynamicLights(
	xrDX12::CDx12RenderTarget* posRt,
	xrDX12::CDx12RenderTarget* lightRt,
	xrDX12::CDx12RenderTarget* mvRt,
	xrDX12::CDx12RenderTarget* accumRt,
	xrDX12::CDx12NativeTexture3D* stbnTex,
	const SDxrWorldLightGPU* rtLights,
	u32 rtLightCount,
	const SR5ViewContext& vc,
	bool dlssRRActive,
	u32 width,
	u32 height)
{
	m_dynLightsBuiltThisFrame = false;
	if (!ps_r4_native_graphics || !ps_r5_dxr || !ps_r5_dxr_dyn_lights)
		return false;
	if (!rtLights || rtLightCount == 0u)
		return false;
	if (!IsReady() || !m_rtDynLightsBuf.IsValid() || !posRt || !posRt->IsValid() || !lightRt || !lightRt->IsValid() ||
		!mvRt || !mvRt->IsValid() || !accumRt || !accumRt->IsValid() || !accumRt->GetUavIndex().IsValid() ||
		!stbnTex || !stbnTex->IsValid())
	{
		return false;
	}
	// Main and scope views share this, so it only grows
	if ((m_dynLightRawTex.GetWidth() < width || m_dynLightRawTex.GetHeight() < height) &&
		!m_dynLightRawTex.Create("DxrDynLightRaw", std::max(width, m_dynLightRawTex.GetWidth()),
			std::max(height, m_dynLightRawTex.GetHeight()), DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true))
		return false;

	auto& dev = xrDX12::CDx12Device::Instance();
	ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
	ID3D12RootSignature* bindlessRS = xrDX12::CDx12PsoCache::Instance().GetBindlessRootSig();
	if (!cmd || !dev.IsFrameActive() || !bindlessRS || !m_psoDynLights || !m_psoDynLightsDenoise)
		return false;

	PROF_EVENT("CDxrManagerDX12::DispatchRayTracedDynamicLights", PROF_CAT(Rendering));

	const u32 count = std::min(rtLightCount, kMaxRtDynLights);
	if (!m_rtDynLightsBuf.UploadData(cmd, dev.GetFrameIndex(), rtLights, uint64_t(count) * sizeof(SDxrWorldLightGPU)))
		return false;
	m_rtDynLightsBuf.TransitionTo(cmd, kSrvAll);

	posRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
	lightRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
	mvRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
	stbnTex->TransitionTo(cmd, kSrvAll);
	m_dynLightRawTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	dev.FlushBarriers(cmd);
	const u32 timer = vc.isSVP ? TS_DxrLightsScope : TS_DxrLights;
	dev.WriteGpuTimestamp(timer);

	SDxrDynLightPassCB cb{};
	cb.mInvView = vc.mInvView;
	cb.vProjParams.set(vc.mProj._11, vc.mProj._22, vc.mProj._31, vc.mProj._32);
	cb.vScreenInv.set(1.0f / float(width), 1.0f / float(height), 0.0f, 0.0f);
	const auto cbSlice = xrDX12::NativePass::UploadCB(&cb, sizeof(cb));

	const SDxrSceneCB sceneCb = BuildSceneCB(vc, nullptr);
	const auto sceneSlice = xrDX12::NativePass::UploadCB(&sceneCb, sizeof(sceneCb));

	const u32 quality = static_cast<u32>(clampr(ps_r5_dxr_quality, 0, 2));
	const bool isStereo = CDX11ShaderCache::Instance().IsGBufferStereographic();
	const u32 flags =
		(isStereo ? 1u : 0u) |
		(dlssRRActive ? 2u : 0u) |
		((quality & 3u) << 2u);

	uint32_t rc[16]{};
	rc[0]  = m_activeTlasSrv.index;
	rc[1]  = posRt->GetSrvIndex().index;
	rc[2]  = lightRt->GetSrvIndex().index;
	rc[3]  = mvRt->GetSrvIndex().index;
	rc[4]  = stbnTex->GetSrv().index;
	rc[5]  = m_rtDynLightsBuf.GetSrv().index;
	rc[6]  = m_dynLightRawTex.GetSrv().index;
	rc[7]  = m_dynLightRawTex.GetMipUav(0).index;
	rc[8]  = accumRt->GetUavIndex().index;
	rc[9]  = width;
	rc[10] = height;
	rc[11] = count;
	rc[12] = vc.frameIndex;
	rc[13] = flags;
	rc[14] = xrDX12::NativePass::SmpLinearWrap().index;

	const u32 gx = (width + 7u) / 8u;
	const u32 gy = (height + 7u) / 8u;

	// Pass 1: Trace soft area-light RayQuery shadows for top contributing dynamic lights
	cmd->SetComputeRootSignature(bindlessRS);
	cmd->SetPipelineState(m_psoDynLights);
	cmd->SetComputeRoot32BitConstants(0, 16, rc, 0);
	cmd->SetComputeRootConstantBufferView(1, cbSlice.gpuAddr);
	cmd->SetComputeRootConstantBufferView(2, sceneSlice.gpuAddr);
	cmd->Dispatch(gx, gy, 1u);

	// Pass 2: Bilateral edge-stopping denoise + additive blend into rt_Accumulator
	m_dynLightRawTex.TransitionTo(cmd, kSrvAll);
	accumRt->TransitionTo(cmd, xrDX12::EResourceState::UnorderedAccess);
	dev.FlushBarriers(cmd);
	dev.WriteGpuTimestamp(timer + 1);

	cmd->SetPipelineState(m_psoDynLightsDenoise);
	cmd->SetComputeRoot32BitConstants(0, 16, rc, 0);
	cmd->SetComputeRootConstantBufferView(1, cbSlice.gpuAddr);
	cmd->SetComputeRootConstantBufferView(2, sceneSlice.gpuAddr);
	cmd->Dispatch(gx, gy, 1u);

	accumRt->TransitionTo(cmd, xrDX12::EResourceState::RenderTarget);
	dev.FlushBarriers(cmd);
	dev.WriteGpuTimestamp(timer + 2);

	xrDX12::CDx12Backend::Instance().InvalidateBoundPipeline();
	m_dynLightsBuiltThisFrame = true;
	++m_dynLightDispatches;
	return true;
}

bool CDxrManagerDX12::DispatchRayTracedShadows(
	xrDX12::CDx12RenderTarget* posRt,
	xrDX12::CDx12RenderTarget* mvRt,
	xrDX12::CDx12NativeTexture3D* stbnTex,
	const SR5ViewContext& vc,
	const Fmatrix& prevViewProj,
	bool prevValid,
	bool dlssRRActive,
	u32 width,
	u32 height,
	ID3D12GraphicsCommandList* overrideCmdList)
{
	m_shadowsBuiltThisFrame = false;
	if (!ps_r4_native_graphics || !ps_r5_dxr || !ps_r5_dxr_shadows || !vc.sunActive || vc.isSVP)
		return false;
	if (!IsReady() || !posRt || !posRt->IsValid() || !stbnTex || !stbnTex->IsValid())
		return false;
	if (!EnsureSizeResources(width, height))
		return false;

	auto& dev = xrDX12::CDx12Device::Instance();
	ID3D12GraphicsCommandList* cmd = overrideCmdList ? overrideCmdList : dev.GetCommandList();
	if (!cmd || !dev.IsFrameActive())
		return false;

	ID3D12RootSignature* bindlessRS = xrDX12::CDx12PsoCache::Instance().GetBindlessRootSig();
	if (!bindlessRS || !m_psoShadows || !m_psoShadowsTemporal || !m_psoShadowsDenoise)
		return false;

	PROF_EVENT("CDxrManagerDX12::DispatchRayTracedShadows", PROF_CAT(Rendering));
	CheckCameraCut(vc.vCameraPos);

	const u32 prevIdx = m_shadowCurIdx;
	const u32 curIdx = 1u - prevIdx;

	if (!overrideCmdList)
	{
		posRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
		if (mvRt && mvRt->IsValid())
			mvRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
		stbnTex->TransitionTo(cmd, kSrvAll);
	}
	m_shadowRawTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	m_shadowHistTex[prevIdx].TransitionTo(cmd, kSrvAll);
	dev.FlushBarriers(cmd);
	dev.WriteGpuTimestamp(TS_DxrSun, cmd);

	SDxrShadowPassCB cb{};
	cb.mInvView = vc.mInvView;
	cb.mPrevViewProj = prevViewProj;
	cb.vProjParams.set(vc.mProj._11, vc.mProj._22, vc.mProj._31, vc.mProj._32);
	Fvector toSun;
	toSun.set(-vc.vSunDir.x, -vc.vSunDir.y, -vc.vSunDir.z);
	toSun.normalize_safe();
	cb.vSunDirWorld.set(toSun.x, toSun.y, toSun.z, 0.012f);
	cb.vParams.set(220.0f, 0.92f, 1.0f / float(width), 1.0f / float(height));
	const auto cbSlice = xrDX12::NativePass::UploadCB(&cb, sizeof(cb));

	const SDxrSceneCB sceneCb = BuildSceneCB(vc, nullptr);
	const auto sceneSlice = xrDX12::NativePass::UploadCB(&sceneCb, sizeof(sceneCb));

	const u32 isStereo = CDX11ShaderCache::Instance().IsGBufferStereographic() ? 1u : 0u;
	const u32 histValidFlag = (prevValid && m_shadowHistValid) ? 2u : 0u;
	const u32 rrFlag = dlssRRActive ? 4u : 0u;
	const u32 quality = static_cast<u32>(clampr(ps_r5_dxr_quality, 0, 2));

	uint32_t rc[16]{};
	rc[0]  = m_activeTlasSrv.index;
	rc[1]  = posRt->GetSrvIndex().index;
	rc[2]  = (mvRt && mvRt->IsValid()) ? mvRt->GetSrvIndex().index : 0u;
	rc[3]  = stbnTex->GetSrv().index;
	rc[4]  = m_shadowRawTex.GetSrv().index;
	rc[5]  = m_shadowRawTex.GetMipUav(0).index;
	rc[6]  = width;
	rc[7]  = height;
	rc[8]  = vc.frameIndex;
	rc[9]  = (mvRt && mvRt->IsValid()) ? 1u : 0u;
	rc[10] = m_shadowHistTex[prevIdx].GetSrv().index;
	rc[11] = xrDX12::NativePass::SmpLinearClamp().index;
	rc[12] = isStereo | histValidFlag | rrFlag;
	rc[13] = quality;

	const u32 gx = (width + 7u) / 8u;
	const u32 gy = (height + 7u) / 8u;

	// Pass 1: Hardware DXR RayQuery sun trace
	cmd->SetComputeRootSignature(bindlessRS);
	cmd->SetPipelineState(m_psoShadows);
	cmd->SetComputeRoot32BitConstants(0, 16, rc, 0);
	cmd->SetComputeRootConstantBufferView(1, cbSlice.gpuAddr);
	cmd->SetComputeRootConstantBufferView(2, sceneSlice.gpuAddr);
	cmd->Dispatch(gx, gy, 1u);

	// Pass 2: Temporal SVGF reprojection & variance clamping -> m_shadowHistTex[curIdx]
	m_shadowRawTex.TransitionTo(cmd, kSrvAll);
	m_shadowHistTex[curIdx].TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	dev.FlushBarriers(cmd);
	dev.WriteGpuTimestamp(TS_DxrSun + 1, cmd);

	rc[4] = m_shadowRawTex.GetSrv().index;
	rc[5] = m_shadowHistTex[curIdx].GetMipUav(0).index;
	cmd->SetPipelineState(m_psoShadowsTemporal);
	cmd->SetComputeRoot32BitConstants(0, 16, rc, 0);
	cmd->SetComputeRootConstantBufferView(1, cbSlice.gpuAddr);
	cmd->SetComputeRootConstantBufferView(2, sceneSlice.gpuAddr);
	cmd->Dispatch(gx, gy, 1u);

	// Pass 3: Contact-hardening edge-stopping spatial denoise -> m_shadowOutTex (R8)
	m_shadowHistTex[curIdx].TransitionTo(cmd, kSrvAll);
	m_shadowOutTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	dev.FlushBarriers(cmd);

	rc[4] = m_shadowHistTex[curIdx].GetSrv().index;
	rc[5] = m_shadowOutTex.GetMipUav(0).index;
	cmd->SetPipelineState(m_psoShadowsDenoise);
	cmd->SetComputeRoot32BitConstants(0, 16, rc, 0);
	cmd->SetComputeRootConstantBufferView(1, cbSlice.gpuAddr);
	cmd->SetComputeRootConstantBufferView(2, sceneSlice.gpuAddr);
	cmd->Dispatch(gx, gy, 1u);

	m_shadowOutTex.TransitionTo(cmd, kSrvAll);
	dev.FlushBarriers(cmd);
	dev.WriteGpuTimestamp(TS_DxrSun + 2, cmd);

	if (!overrideCmdList)
		xrDX12::CDx12Backend::Instance().InvalidateBoundPipeline();

	m_shadowCurIdx = curIdx;
	m_shadowHistValid = true;
	m_shadowsBuiltThisFrame = true;
	++m_shadowDispatches;
	return true;
}

bool CDxrManagerDX12::DispatchRayTracedAO(
	xrDX12::CDx12RenderTarget* posRt,
	xrDX12::CDx12RenderTarget* mvRt,
	xrDX12::CDx12NativeTexture3D* stbnTex,
	const SR5ViewContext& vc,
	const Fmatrix& prevViewProj,
	bool prevValid,
	bool dlssRRActive,
	u32 width,
	u32 height,
	ID3D12GraphicsCommandList* overrideCmdList)
{
	m_aoBuiltThisFrame = false;
	if (!ps_r4_native_graphics || !ps_r5_dxr || !ps_r5_dxr_ao || vc.isSVP)
		return false;
	if (!IsReady() || !posRt || !posRt->IsValid() || !stbnTex || !stbnTex->IsValid())
		return false;
	if (!EnsureSizeResources(width, height))
		return false;

	auto& dev = xrDX12::CDx12Device::Instance();
	ID3D12GraphicsCommandList* cmd = overrideCmdList ? overrideCmdList : dev.GetCommandList();
	if (!cmd || !dev.IsFrameActive())
		return false;

	ID3D12RootSignature* bindlessRS = xrDX12::CDx12PsoCache::Instance().GetBindlessRootSig();
	if (!bindlessRS || !m_psoAo || !m_psoAoDenoise)
		return false;

	PROF_EVENT("CDxrManagerDX12::DispatchRayTracedAO", PROF_CAT(Rendering));

	const u32 prevIdx = m_aoCurIdx;
	const u32 curIdx = 1u - prevIdx;

	if (!overrideCmdList)
	{
		posRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
		if (mvRt && mvRt->IsValid())
			mvRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
		stbnTex->TransitionTo(cmd, kSrvAll);
	}
	m_aoRawTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	m_aoHistTex[prevIdx].TransitionTo(cmd, kSrvAll);
	dev.FlushBarriers(cmd);
	dev.WriteGpuTimestamp(TS_DxrAo, cmd);

	const float aoRadius = clampr(ps_r4_native_gtao_radius * 2.2f, 0.8f, 5.0f);
	const float aoInt = clampr(ps_r4_native_gtao_intensity * 0.95f, 0.0f, 2.5f);
	const float minOcc = (ps_ssfx_ao_setup1.w > 0.01f) ? clampr(ps_ssfx_ao_setup1.w, 0.14f, 0.45f) : 0.22f;

	SDxrAoPassCB cb{};
	cb.mInvView = vc.mInvView;
	cb.mView = vc.mView;
	cb.mPrevViewProj = prevViewProj;
	cb.vProjParams.set(vc.mProj._11, vc.mProj._22, vc.mProj._31, vc.mProj._32);
	cb.vAoParams.set(aoRadius, aoInt, 140.0f, minOcc);
	cb.vScreenInv.set(1.0f / float(width), 1.0f / float(height), 0.0f, 0.0f);
	const auto cbSlice = xrDX12::NativePass::UploadCB(&cb, sizeof(cb));

	const SDxrSceneCB sceneCb = BuildSceneCB(vc, nullptr);
	const auto sceneSlice = xrDX12::NativePass::UploadCB(&sceneCb, sizeof(sceneCb));

	const u32 isStereo = CDX11ShaderCache::Instance().IsGBufferStereographic() ? 1u : 0u;
	const u32 histValidFlag = (prevValid && m_aoHistValid) ? 2u : 0u;
	const u32 rrFlag = dlssRRActive ? 4u : 0u;
	const u32 quality = static_cast<u32>(clampr(ps_r5_dxr_quality, 0, 2));

	uint32_t rc[16]{};
	rc[0]  = m_activeTlasSrv.index;
	rc[1]  = posRt->GetSrvIndex().index;
	rc[2]  = (mvRt && mvRt->IsValid()) ? mvRt->GetSrvIndex().index : 0u;
	rc[3]  = stbnTex->GetSrv().index;
	rc[4]  = m_aoRawTex.GetSrv().index;
	rc[5]  = m_aoRawTex.GetMipUav(0).index;
	rc[6]  = width;
	rc[7]  = height;
	rc[8]  = vc.frameIndex;
	rc[9]  = (mvRt && mvRt->IsValid()) ? 1u : 0u;
	rc[10] = m_aoHistTex[prevIdx].GetSrv().index;
	rc[11] = xrDX12::NativePass::SmpLinearClamp().index;
	rc[12] = isStereo | histValidFlag | rrFlag;
	rc[13] = quality;

	const u32 gx = (width + 7u) / 8u;
	const u32 gy = (height + 7u) / 8u;

	cmd->SetComputeRootSignature(bindlessRS);
	cmd->SetPipelineState(m_psoAo);
	cmd->SetComputeRoot32BitConstants(0, 16, rc, 0);
	cmd->SetComputeRootConstantBufferView(1, cbSlice.gpuAddr);
	cmd->SetComputeRootConstantBufferView(2, sceneSlice.gpuAddr);
	cmd->Dispatch(gx, gy, 1u);

	m_aoRawTex.TransitionTo(cmd, kSrvAll);
	m_aoHistTex[curIdx].TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	dev.FlushBarriers(cmd);
	dev.WriteGpuTimestamp(TS_DxrAo + 1, cmd);

	rc[4] = m_aoRawTex.GetSrv().index;
	rc[5] = m_aoHistTex[curIdx].GetMipUav(0).index;
	cmd->SetPipelineState(m_psoAoDenoise);
	cmd->SetComputeRoot32BitConstants(0, 16, rc, 0);
	cmd->SetComputeRootConstantBufferView(1, cbSlice.gpuAddr);
	cmd->SetComputeRootConstantBufferView(2, sceneSlice.gpuAddr);
	cmd->Dispatch(gx, gy, 1u);

	m_aoHistTex[curIdx].TransitionTo(cmd, kSrvAll);
	dev.FlushBarriers(cmd);
	dev.WriteGpuTimestamp(TS_DxrAo + 2, cmd);

	if (!overrideCmdList)
		xrDX12::CDx12Backend::Instance().InvalidateBoundPipeline();

	m_aoCurIdx = curIdx;
	m_aoHistValid = true;
	m_aoBuiltThisFrame = true;
	++m_aoDispatches;
	return true;
}

bool CDxrManagerDX12::DispatchRayTracedReflections(
	xrDX12::CDx12NativeTexture2D* hizTex,
	u32 hizMipCount,
	xrDX12::CDx12RenderTarget* posRt,
	xrDX12::CDx12RenderTarget* colRt,
	xrDX12::CDx12RenderTarget* sceneRt,
	xrDX12::CDx12RenderTarget* mvRt,
	xrDX12::CDx12NativeTexture3D* stbnTex,
	const xrDX12::NativePass::SSrvBind& env0Bind,
	const xrDX12::NativePass::SSrvBind& env1Bind,
	xrDX12::CDx12RenderTarget* tonemapRt,
	const CNativeWorldGI::SWgiSpecFallbackCB* wgiCb,
	const xrDX12::NativePass::SSrvBind& wgiClip0Bind,
	const xrDX12::NativePass::SSrvBind& wgiClip1Bind,
	const SR5ViewContext& vc,
	const Fmatrix& prevViewProj,
	bool prevValid,
	bool dlssRRActive,
	u32 width,
	u32 height)
{
	m_reflBuiltThisFrame = false;
	if (!ps_r4_native_graphics || !ps_r5_dxr || !ps_r5_dxr_reflections || vc.isSVP)
		return false;
	if (!IsReady() || !hizTex || !hizTex->IsValid() || !posRt || !posRt->IsValid() ||
		!colRt || !colRt->IsValid() || !sceneRt || !sceneRt->IsValid() ||
		!mvRt || !mvRt->IsValid() || !stbnTex || !stbnTex->IsValid() ||
		!env0Bind.srv.IsValid() || !env1Bind.srv.IsValid() || !tonemapRt || !tonemapRt->IsValid())
	{
		return false;
	}
	if (!EnsureSizeResources(width, height))
		return false;

	auto& dev = xrDX12::CDx12Device::Instance();
	ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
	if (!cmd || !dev.IsFrameActive())
		return false;

	ID3D12RootSignature* bindlessRS = xrDX12::CDx12PsoCache::Instance().GetBindlessRootSig();
	if (!bindlessRS || !m_psoRefl || !m_psoReflResolve)
		return false;

	PROF_EVENT("CDxrManagerDX12::DispatchRayTracedReflections", PROF_CAT(Rendering));
	CheckCameraCut(vc.vCameraPos);

	const u32 prevIdx = m_reflCurIdx;
	const u32 curIdx = 1u - prevIdx;

	const auto& RE = Device.m_rt_env;
	Fvector3 hemiCol = { 0.35f, 0.38f, 0.42f };
	Fvector3 skyCol = { 0.45f, 0.50f, 0.56f };
	Fvector3 fogCol = { 0.40f, 0.44f, 0.48f };
	Fvector3 sunCol = { 0.0f, 0.0f, 0.0f };
	float fogNear = 10.f, fogFar = 250.f, rainDens = 0.f, envWeight = 0.f, skyRot = 0.f;
	if (RE.valid)
	{
		hemiCol.set(RE.hemi_color.x, RE.hemi_color.y, RE.hemi_color.z);
		skyCol.set(RE.sky_color.x, RE.sky_color.y, RE.sky_color.z);
		fogCol.set(RE.fog_color.x, RE.fog_color.y, RE.fog_color.z);
		sunCol.set(RE.sun_color.x, RE.sun_color.y, RE.sun_color.z);
		fogNear = RE.fog_near;
		fogFar = RE.fog_far;
		rainDens = RE.rain_density;
		envWeight = RE.weight;
		skyRot = RE.sky_rotation;
	}
	else if (g_pGamePersistent && g_pGamePersistent->Environment().CurrentEnv)
	{
		const CEnvDescriptorMixer& desc = *g_pGamePersistent->Environment().CurrentEnv;
		hemiCol.set(desc.hemi_color.x, desc.hemi_color.y, desc.hemi_color.z);
		skyCol.set(desc.sky_color.x, desc.sky_color.y, desc.sky_color.z);
		fogCol.set(desc.fog_color.x, desc.fog_color.y, desc.fog_color.z);
		sunCol.set(desc.sun_color.x, desc.sun_color.y, desc.sun_color.z);
		fogNear = desc.fog_near;
		fogFar = desc.fog_far;
		rainDens = desc.rain_density;
		envWeight = desc.weight;
		skyRot = desc.sky_rotation;
	}

	const u32 quality = static_cast<u32>(clampr(ps_r5_dxr_quality, 0, 2));
	static const float kHizSteps[3] = { 16.0f, 24.0f, 32.0f };
	const float userInt = clampr(ps_r4_native_ssr_intensity, 0.0f, 2.0f);
	const float worldInt = (ps_ssfx_ssr_2.x > 0.01f ? clampr(ps_ssfx_ssr_2.x, 0.05f, 2.5f) : 1.0f) * userInt;
	const float skyInt = (ps_ssfx_ssr_2.y > 0.05f ? clampr(ps_ssfx_ssr_2.y, 0.2f, 2.5f) : 1.0f) * userInt;
	const float wpnInt = (ps_ssfx_ssr_2.z > 0.01f ? clampr(ps_ssfx_ssr_2.z, 0.0f, 1.5f) : 0.7f) * userInt;
	const float maxWpn = (ps_ssfx_ssr_2.w > 0.001f ? clampr(ps_ssfx_ssr_2.w * 0.22f, 0.02f, 0.22f) : 0.04f) * clampr(userInt, 0.0f, 1.25f);
	const float maxRough = clampr(ps_r4_native_ssr_max_roughness, 0.1f, 0.95f);
	const float temporal = (prevValid && m_reflHistValid) ? 0.80f : 0.0f;
	const bool underground = (ps_ssfx_is_underground != 0);
	const float sunLuma = clampr(sunCol.x * 0.2126f + sunCol.y * 0.7152f + sunCol.z * 0.0722f, 0.0f, 2.0f);

	const u32 flags =
		(CDX11ShaderCache::Instance().IsGBufferStereographic() ? 1u : 0u) |
		(CDX11ShaderCache::Instance().IsGBufferHemiSq() ? 2u : 0u) |
		(dlssRRActive ? 4u : 0u);
	float flagsAsFloat = 0.0f;
	std::memcpy(&flagsAsFloat, &flags, sizeof(u32));

	SDxrReflPassCB cb{};
	cb.mView = vc.mView;
	cb.mInvView = vc.mInvView;
	cb.mProj = vc.mProj;
	cb.mPrevViewProj = prevViewProj;
	cb.vScreenParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	cb.vProjParams.set(vc.mProj._11, vc.mProj._22, vc.mProj._31, vc.mProj._32);
	cb.vSsrParams.set(worldInt, skyInt, wpnInt, maxWpn);
	cb.vSsrConfig.set(kHizSteps[quality], maxRough, temporal, envWeight);
	cb.vSsrEnv.set(hemiCol.x * 1.05f, hemiCol.y * 1.05f, hemiCol.z * 1.05f, rainDens);
	cb.vSsrFog.set(fogNear, 1.0f / _max(fogFar - fogNear, 1.0f), 140.0f, underground ? 1.0f : 0.0f);
	cb.vSsrExtra.set(sunLuma, skyRot, float(vc.frameIndex & 63u), float(hizMipCount));
	cb.vSkyColor.set(skyCol.x, skyCol.y, skyCol.z, flagsAsFloat);
	cb.vFogColorWorld.set(fogCol.x, fogCol.y, fogCol.z, fogFar);
	cb.vSamplers[0] = xrDX12::NativePass::SmpPointClamp().index;
	cb.vSamplers[1] = xrDX12::NativePass::SmpLinearClamp().index;
	cb.vSamplers[2] = xrDX12::NativePass::SmpLinearWrap().index;
	cb.vSamplers[3] = quality;

	const bool hasWgi = (wgiCb != nullptr && wgiClip0Bind.srv.IsValid() && wgiClip1Bind.srv.IsValid());
	const SDxrSceneCB sceneCb = BuildSceneCB(vc, hasWgi ? wgiCb : nullptr);

	const auto cbSlice = xrDX12::NativePass::UploadCB(&cb, sizeof(cb));
	const auto sceneSlice = xrDX12::NativePass::UploadCB(&sceneCb, sizeof(sceneCb));

	hizTex->TransitionTo(cmd, kSrvAll);
	posRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
	colRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
	sceneRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
	mvRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
	stbnTex->TransitionTo(cmd, kSrvAll);
	tonemapRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
	TransitionSrvBind(dev, cmd, env0Bind);
	TransitionSrvBind(dev, cmd, env1Bind);
	if (hasWgi)
	{
		TransitionSrvBind(dev, cmd, wgiClip0Bind);
		TransitionSrvBind(dev, cmd, wgiClip1Bind);
	}
	m_reflRawTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	m_reflMetaTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	m_reflHitDistTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	m_reflHistTex[prevIdx].TransitionTo(cmd, kSrvAll);
	dev.FlushBarriers(cmd);
	dev.WriteGpuTimestamp(TS_DxrRefl);

	uint32_t rc[16]{};
	rc[0]  = m_activeTlasSrv.index;
	rc[1]  = hizTex->GetSrv().index;
	rc[2]  = posRt->GetSrvIndex().index;
	rc[3]  = colRt->GetSrvIndex().index;
	rc[4]  = sceneRt->GetSrvIndex().index;
	rc[5]  = mvRt->GetSrvIndex().index;
	rc[6]  = stbnTex->GetSrv().index;
	rc[7]  = env0Bind.srv.index;
	rc[8]  = env1Bind.srv.index;
	rc[9]  = tonemapRt->GetSrvIndex().index;
	rc[10] = hasWgi ? wgiClip0Bind.srv.index : stbnTex->GetSrv().index;
	rc[11] = hasWgi ? wgiClip1Bind.srv.index : stbnTex->GetSrv().index;
	rc[12] = m_reflRawTex.GetMipUav(0).index;
	rc[13] = m_reflMetaTex.GetMipUav(0).index;
	rc[14] = m_reflHitDistTex.GetMipUav(0).index;
	rc[15] = m_reflHistTex[prevIdx].GetSrv().index;

	const u32 gx = (width + 7u) / 8u;
	const u32 gy = (height + 7u) / 8u;

	// Pass 1: Hybrid Hi-Z + Hardware DXR 1.1 Trace + Real Hit-Surface Albedo + SHARC
	cmd->SetComputeRootSignature(bindlessRS);
	cmd->SetPipelineState(m_psoRefl);
	cmd->SetComputeRoot32BitConstants(0, 16, rc, 0);
	cmd->SetComputeRootConstantBufferView(1, cbSlice.gpuAddr);
	cmd->SetComputeRootConstantBufferView(2, sceneSlice.gpuAddr);
	cmd->Dispatch(gx, gy, 1u);

	// Pass 2: Roughness-adaptive spatial reuse + temporal SVGF resolve
	m_reflRawTex.TransitionTo(cmd, kSrvAll);
	m_reflMetaTex.TransitionTo(cmd, kSrvAll);
	m_reflHitDistTex.TransitionTo(cmd, kSrvAll);
	m_reflHistTex[curIdx].TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	dev.FlushBarriers(cmd);
	dev.WriteGpuTimestamp(TS_DxrRefl + 1);

	rc[12] = m_reflHistTex[curIdx].GetMipUav(0).index;
	rc[13] = m_reflRawTex.GetSrv().index;
	rc[14] = m_reflMetaTex.GetSrv().index;
	rc[15] = m_reflHistTex[prevIdx].GetSrv().index;

	cmd->SetPipelineState(m_psoReflResolve);
	cmd->SetComputeRoot32BitConstants(0, 16, rc, 0);
	cmd->SetComputeRootConstantBufferView(1, cbSlice.gpuAddr);
	cmd->SetComputeRootConstantBufferView(2, sceneSlice.gpuAddr);
	cmd->Dispatch(gx, gy, 1u);

	m_reflHistTex[curIdx].TransitionTo(cmd, kSrvAll);
	dev.FlushBarriers(cmd);
	dev.WriteGpuTimestamp(TS_DxrRefl + 2);

	xrDX12::CDx12Backend::Instance().InvalidateBoundPipeline();

	m_reflCurIdx = curIdx;
	m_reflHistValid = true;
	m_reflBuiltThisFrame = true;
	++m_reflDispatches;
	return true;
}

bool CDxrManagerDX12::DispatchRayTracedGI(
	xrDX12::CDx12NativeTexture2D* hizTex,
	xrDX12::CDx12RenderTarget* posRt,
	xrDX12::CDx12RenderTarget* colRt,
	xrDX12::CDx12RenderTarget* accumRt,
	xrDX12::CDx12RenderTarget* mvRt,
	xrDX12::CDx12NativeTexture3D* stbnTex,
	const CNativeWorldGI::SWgiSpecFallbackCB* wgiCb,
	const xrDX12::NativePass::SSrvBind& wgiClip0Bind,
	const xrDX12::NativePass::SSrvBind& wgiClip1Bind,
	const SR5ViewContext& vc,
	const Fmatrix& prevViewProj,
	bool prevValid,
	bool dlssRRActive,
	u32 width,
	u32 height)
{
	m_giBuiltThisFrame = false;
	if (!ps_r4_native_graphics || !ps_r5_dxr || !ps_r5_dxr_gi || vc.isSVP)
		return false;
	if (!IsReady() || !hizTex || !hizTex->IsValid() || !posRt || !posRt->IsValid() ||
		!colRt || !colRt->IsValid() || !accumRt || !accumRt->IsValid() ||
		!mvRt || !mvRt->IsValid() || !stbnTex || !stbnTex->IsValid())
	{
		return false;
	}
	if (!EnsureSizeResources(width, height))
		return false;

	auto& dev = xrDX12::CDx12Device::Instance();
	ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
	if (!cmd || !dev.IsFrameActive())
		return false;

	ID3D12RootSignature* bindlessRS = xrDX12::CDx12PsoCache::Instance().GetBindlessRootSig();
	if (!bindlessRS || !m_psoGi || !m_psoGiDenoise)
		return false;

	PROF_EVENT("CDxrManagerDX12::DispatchRayTracedGI", PROF_CAT(Rendering));
	CheckCameraCut(vc.vCameraPos);

	const u32 prevIdx = m_giCurIdx;
	const u32 curIdx = 1u - prevIdx;
	const u32 quality = static_cast<u32>(clampr(ps_r5_dxr_quality, 0, 2));
	const bool hasWgi = (wgiCb != nullptr && wgiClip0Bind.srv.IsValid() && wgiClip1Bind.srv.IsValid());

	hizTex->TransitionTo(cmd, kSrvAll);
	posRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
	colRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
	accumRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
	mvRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
	stbnTex->TransitionTo(cmd, kSrvAll);
	if (hasWgi)
	{
		TransitionSrvBind(dev, cmd, wgiClip0Bind);
		TransitionSrvBind(dev, cmd, wgiClip1Bind);
	}
	m_giRawTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	m_giHistTex[prevIdx].TransitionTo(cmd, kSrvAll);
	dev.FlushBarriers(cmd);
	dev.WriteGpuTimestamp(TS_DxrGi);

	SDxrGiPassCB cb{};
	cb.mView = vc.mView;
	cb.mInvView = vc.mInvView;
	cb.mPrevViewProj = prevViewProj;
	cb.vFullParams.set(float(width), float(height), 1.0f / float(width), 1.0f / float(height));
	cb.vHalfParams.set(float(m_halfW), float(m_halfH), 1.0f / float(m_halfW), 1.0f / float(m_halfH));
	cb.vProjParams.set(vc.mProj._11, vc.mProj._22, vc.mProj._31, vc.mProj._32);
	cb.vSunDirWorld.set(-vc.vSunDir.x, -vc.vSunDir.y, -vc.vSunDir.z, vc.sunActive ? 1.0f : 0.0f);
	cb.vSunColor.set(vc.vSunColor.x, vc.vSunColor.y, vc.vSunColor.z, float(vc.frameIndex & 63u));
	cb.vSkyColor.set(vc.vHemiColor.x, vc.vHemiColor.y, vc.vHemiColor.z, ps_ssfx_is_underground ? 1.0f : 0.0f);
	static const float kMaxRayDist[3] = { 24.0f, 36.0f, 52.0f };
	cb.vParams.set(0.0f, kMaxRayDist[quality], 110.0f, hasWgi ? 1.0f : 0.0f);

	const SDxrSceneCB sceneCb = BuildSceneCB(vc, hasWgi ? wgiCb : nullptr);

	const auto cbSlice = xrDX12::NativePass::UploadCB(&cb, sizeof(cb));
	const auto sceneSlice = xrDX12::NativePass::UploadCB(&sceneCb, sizeof(sceneCb));

	const u32 flags =
		(CDX11ShaderCache::Instance().IsGBufferStereographic() ? 1u : 0u) |
		(CDX11ShaderCache::Instance().IsGBufferHemiSq() ? 2u : 0u) |
		((prevValid && m_giHistValid) ? 4u : 0u) |
		(dlssRRActive ? 8u : 0u) |
		((quality & 3u) << 4u);

	uint32_t rc[16]{};
	rc[0]  = m_activeTlasSrv.index;
	rc[1]  = posRt->GetSrvIndex().index;
	rc[2]  = colRt->GetSrvIndex().index;
	rc[3]  = accumRt->GetSrvIndex().index;
	rc[4]  = mvRt->GetSrvIndex().index;
	rc[5]  = hizTex->GetSrv().index;
	rc[6]  = stbnTex->GetSrv().index;
	rc[7]  = hasWgi ? wgiClip0Bind.srv.index : stbnTex->GetSrv().index;
	rc[8]  = hasWgi ? wgiClip1Bind.srv.index : stbnTex->GetSrv().index;
	rc[9]  = m_giRawTex.GetSrv().index;
	rc[10] = m_giHistTex[prevIdx].GetSrv().index;
	rc[11] = m_giRawTex.GetMipUav(0).index;
	rc[12] = xrDX12::NativePass::SmpPointClamp().index;
	rc[13] = xrDX12::NativePass::SmpLinearClamp().index;
	rc[14] = xrDX12::NativePass::SmpLinearWrap().index;
	rc[15] = flags;

	const u32 hgx = (m_halfW + 7u) / 8u;
	const u32 hgy = (m_halfH + 7u) / 8u;

	// Pass 1: Half-res cosine-weighted hardware RayQuery diffuse bounce + Hit-Surface + SHARC
	cmd->SetComputeRootSignature(bindlessRS);
	cmd->SetPipelineState(m_psoGi);
	cmd->SetComputeRoot32BitConstants(0, 16, rc, 0);
	cmd->SetComputeRootConstantBufferView(1, cbSlice.gpuAddr);
	cmd->SetComputeRootConstantBufferView(2, sceneSlice.gpuAddr);
	cmd->Dispatch(hgx, hgy, 1u);

	// Pass 2: Half-res spatial bilateral + temporal SVGF denoise
	m_giRawTex.TransitionTo(cmd, kSrvAll);
	m_giHistTex[curIdx].TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	dev.FlushBarriers(cmd);
	dev.WriteGpuTimestamp(TS_DxrGi + 1);

	rc[9]  = m_giRawTex.GetSrv().index;
	rc[11] = m_giHistTex[curIdx].GetMipUav(0).index;
	cmd->SetPipelineState(m_psoGiDenoise);
	cmd->SetComputeRoot32BitConstants(0, 16, rc, 0);
	cmd->SetComputeRootConstantBufferView(1, cbSlice.gpuAddr);
	cmd->SetComputeRootConstantBufferView(2, sceneSlice.gpuAddr);
	cmd->Dispatch(hgx, hgy, 1u);

	m_giHistTex[curIdx].TransitionTo(cmd, kSrvAll);
	dev.FlushBarriers(cmd);
	dev.WriteGpuTimestamp(TS_DxrGi + 2);

	xrDX12::CDx12Backend::Instance().InvalidateBoundPipeline();

	m_giCurIdx = curIdx;
	m_giHistValid = true;
	m_giBuiltThisFrame = true;
	++m_giDispatches;
	return true;
}

bool CDxrManagerDX12::DispatchDlssRRGuides(
	xrDX12::CDx12RenderTarget* posRt,
	xrDX12::CDx12RenderTarget* colRt,
	xrDX12::CDx12RenderTarget* mvRt,
	const Fmatrix& invView,
	u32 width,
	u32 height)
{
	m_rrGuidesBuiltThisFrame = false;
	if (!posRt || !posRt->IsValid() || !colRt || !colRt->IsValid() || !mvRt || !mvRt->IsValid())
		return false;
	if (!EnsureGuideShader() || !EnsureGuideResources(width, height))
		return false;

	auto& dev = xrDX12::CDx12Device::Instance();
	ID3D12GraphicsCommandList* cmd = dev.GetCommandList();
	if (!cmd || !dev.IsFrameActive())
		return false;

	ID3D12RootSignature* bindlessRS = xrDX12::CDx12PsoCache::Instance().GetBindlessRootSig();
	if (!bindlessRS || !m_psoRrGuides)
		return false;

	PROF_EVENT("CDxrManagerDX12::DispatchDlssRRGuides", PROF_CAT(Rendering));

	posRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
	colRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
	mvRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
	m_rrDiffAlbedoTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	m_rrSpecAlbedoTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	m_rrNormRoughTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	dev.FlushBarriers(cmd);

	SDlssRRPassCB cb{};
	cb.mInvView = invView;
	const auto cbSlice = xrDX12::NativePass::UploadCB(&cb, sizeof(cb));

	uint32_t rc[16]{};
	rc[0] = posRt->GetSrvIndex().index;
	rc[1] = colRt->GetSrvIndex().index;
	rc[2] = mvRt->GetSrvIndex().index;
	rc[3] = m_rrDiffAlbedoTex.GetMipUav(0).index;
	rc[4] = m_rrSpecAlbedoTex.GetMipUav(0).index;
	rc[5] = m_rrNormRoughTex.GetMipUav(0).index;
	rc[6] = width;
	rc[7] = height;
	rc[8] = CDX11ShaderCache::Instance().IsGBufferStereographic() ? 1u : 0u;

	cmd->SetComputeRootSignature(bindlessRS);
	cmd->SetPipelineState(m_psoRrGuides);
	cmd->SetComputeRoot32BitConstants(0, 16, rc, 0);
	cmd->SetComputeRootConstantBufferView(1, cbSlice.gpuAddr);
	cmd->Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);

	m_rrDiffAlbedoTex.TransitionTo(cmd, kSrvAll);
	m_rrSpecAlbedoTex.TransitionTo(cmd, kSrvAll);
	m_rrNormRoughTex.TransitionTo(cmd, kSrvAll);
	dev.FlushBarriers(cmd);

	xrDX12::CDx12Backend::Instance().InvalidateBoundPipeline();
	m_rrGuidesBuiltThisFrame = true;
	return true;
}

xrDX12::NativePass::SSrvBind CDxrManagerDX12::GetShadowSrvBind()
{
	return HasShadowsThisFrame() ? xrDX12::NativePass::SSrvBind::FromTex2D(m_shadowOutTex) : xrDX12::NativePass::SSrvBind::Null();
}

xrDX12::NativePass::SSrvBind CDxrManagerDX12::GetAoSrvBind()
{
	return HasAoThisFrame() ? xrDX12::NativePass::SSrvBind::FromTex2D(m_aoHistTex[m_aoCurIdx]) : xrDX12::NativePass::SSrvBind::Null();
}

xrDX12::NativePass::SSrvBind CDxrManagerDX12::GetReflSrvBind()
{
	return HasReflectionsThisFrame() ? xrDX12::NativePass::SSrvBind::FromTex2D(m_reflHistTex[m_reflCurIdx]) : xrDX12::NativePass::SSrvBind::Null();
}

xrDX12::NativePass::SSrvBind CDxrManagerDX12::GetGiSrvBind()
{
	return HasGiThisFrame() ? xrDX12::NativePass::SSrvBind::FromTex2D(m_giHistTex[m_giCurIdx]) : xrDX12::NativePass::SSrvBind::Null();
}

void CDxrManagerDX12::UnloadLevel()
{
	auto& dev = xrDX12::CDx12Device::Instance();
	if (dev.IsCreated())
		dev.FlushAllQueues();

	if (m_tlasSrv.IsValid() && dev.IsCreated())
		dev.GetSrvUavHeap().FreeDeferred(m_tlasSrv, dev.GetCurrentFrameFenceTarget());
	m_tlasSrv = {};
	m_activeTlasSrv = {};

	for (u32 i = 0; i < xrDX12::kMaxFramesInFlight; ++i)
	{
		if (m_dynTlasSrv[i].IsValid() && dev.IsCreated())
			dev.GetSrvUavHeap().FreeDeferred(m_dynTlasSrv[i], dev.GetCurrentFrameFenceTarget());
		m_dynTlasSrv[i] = {};
		m_dynTlasRes[i].Reset();
		m_dynTlasScratch[i].Reset();
		m_dynTlasInstBuf[i].Reset();
	}
	m_dynTlasReady = false;

	m_tlasRes.Reset();
	m_blasRes.Reset();
	m_foliageBlasRes.Reset();
	m_capsuleBlasRes.Reset();
	m_boxBlasRes.Reset();

	m_dxrVertsBuf.Destroy();
	m_dxrIndicesBuf.Destroy();
	m_dxrMaterialsBuf.Destroy();
	m_worldLightsBuf.Destroy();
	m_rtDynLightsBuf.Destroy();
	m_sharcHashBuf.Destroy();
	m_sharcAccumBuf.Destroy();
	m_sharcResolvedBuf.Destroy();
	m_materialsCpu.clear();
	m_pendingGeometry = {};

	m_asReady = false;
	m_sharcReady = false;
	m_sharcNeedsClear = true;
	m_activeAlphaTest = false;
	m_materialsDirty = true;
	m_lastMatRefreshFrame = u32(-1);
	m_lastMatSrvVer = 0;
	m_prevCamPosValid = false;
	m_worldLightCount = 0;
	m_foliageIdxOffset = 0;
	m_lastDynInstCount = 0;
	ResetFrameFlags();
	InvalidateHistory();
	m_triCount = 0;
	m_asTotalBytes = 0;
}

void CDxrManagerDX12::Destroy()
{
	UnloadLevel();
	ReleaseSizeResources();
	ReleaseGuideResources();
	m_csShadows.reset();
	m_csShadowsTemporal.reset();
	m_csShadowsDenoise.reset();
	m_csAo.reset();
	m_csAoDenoise.reset();
	m_csRefl.reset();
	m_csReflResolve.reset();
	m_csGi.reset();
	m_csGiDenoise.reset();
	m_csSharcUpdate.reset();
	m_csSharcResolve.reset();
	m_csSharcClear.reset();
	m_csDynLights.reset();
	m_csDynLightsDenoise.reset();
	m_csRrGuides.reset();
	m_psoShadows = nullptr;
	m_psoShadowsTemporal = nullptr;
	m_psoShadowsDenoise = nullptr;
	m_psoAo = nullptr;
	m_psoAoDenoise = nullptr;
	m_psoRefl = nullptr;
	m_psoReflResolve = nullptr;
	m_psoGi = nullptr;
	m_psoGiDenoise = nullptr;
	m_psoSharcUpdate = nullptr;
	m_psoSharcResolve = nullptr;
	m_psoSharcClear = nullptr;
	m_psoDynLights = nullptr;
	m_psoDynLightsDenoise = nullptr;
	m_psoRrGuides = nullptr;
	m_shadersAttempted = false;
	m_shadersReady = false;
	m_guideShaderAttempted = false;
	m_guideShaderReady = false;
}

void CDxrManagerDX12::GetTelemetry(
	bool& outReady,
	u32& outTriCount,
	uint64_t& outAsBytes,
	u32& outShadowDispatches,
	u32& outAoDispatches,
	u32* outReflDispatches,
	u32* outGiDispatches,
	u32* outSharcDispatches,
	u32* outDynLightDispatches,
	u32* outDynInstCount,
	u32* outMatCount) const
{
	outReady = IsReady();
	outTriCount = m_triCount;
	outAsBytes = m_asTotalBytes;
	outShadowDispatches = m_shadowDispatches;
	outAoDispatches = m_aoDispatches;
	if (outReflDispatches) *outReflDispatches = m_reflDispatches;
	if (outGiDispatches) *outGiDispatches = m_giDispatches;
	if (outSharcDispatches) *outSharcDispatches = m_sharcDispatches;
	if (outDynLightDispatches) *outDynLightDispatches = m_dynLightDispatches;
	if (outDynInstCount) *outDynInstCount = m_lastDynInstCount;
	if (outMatCount) *outMatCount = u32(m_materialsCpu.size());
}

#endif // USE_DX12
