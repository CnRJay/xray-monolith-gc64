#include "stdafx.h"

#if defined(USE_DX12)

#include "r5_dxr.h"
#include "r5_console.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_allocator.h"
#include "../xrRenderDX12/dx12_pso_cache.h"
#include "../xrRenderDX12/dx12_backend.h"
#include "../xrRenderPC_R4/r4_dxc_compiler.h"
#include "../xrRender/xrRender_console.h"
#include "../../xrCore/profiler.h"

#include <algorithm>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace
{
	struct alignas(16) SDxrShadowPassCB
	{
		Fmatrix  mInvView;
		Fvector4 vProjParams;
		Fvector4 vSunDirWorld;
		Fvector4 vParams;
	};

	struct alignas(16) SDxrAoPassCB
	{
		Fmatrix  mInvView;
		Fvector4 vProjParams;
		Fvector4 vAoParams;
		Fvector4 vScreenInv;
	};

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
		void* mapped = nullptr;
		if (FAILED(outRes->Map(0, nullptr, &mapped)) || !mapped)
			return false;
		std::memcpy(mapped, data, static_cast<size_t>(sizeBytes));
		outRes->Unmap(0, nullptr);
		return true;
	}
}

CDxrManagerDX12& CDxrManagerDX12::Instance()
{
	static CDxrManagerDX12 s_instance;
	return s_instance;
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

	ID3D12RootSignature* bindlessRS = xrDX12::CDx12PsoCache::Instance().GetBindlessRootSig();
	if (!bindlessRS)
		return false;

	auto compilePso = [&](const char* file, const char* entry, std::unique_ptr<xrDX12::CDx12ShaderModule>& outMod, ID3D12PipelineState*& outPso) -> bool
	{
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
	};

	if (compilePso("native_dxr_shadows.hlsl", "CSMain", m_csShadows, m_psoShadows) &&
		compilePso("native_dxr_shadows.hlsl", "CSDenoise", m_csShadowsDenoise, m_psoShadowsDenoise) &&
		compilePso("native_dxr_ao.hlsl", "CSMain", m_csAo, m_psoAo) &&
		compilePso("native_dxr_ao.hlsl", "CSDenoiseAO", m_csAoDenoise, m_psoAoDenoise))
	{
		m_shadersReady = true;
		Msg("* [DX12 DXR 1.1] SM 6.6 Inline RayQuery shaders (RT Sun Shadows + RT AO) compiled & READY.");
		return true;
	}

	Msg("~ [DX12 DXR 1.1] DXC SM 6.6 Inline RayQuery compile failed; DXR disabled.");
	return false;
}

bool CDxrManagerDX12::EnsureSizeResources(u32 width, u32 height)
{
	std::lock_guard<std::mutex> lock(m_resMutex);
	if (width == 0 || height == 0)
		return false;
	if (m_width == width && m_height == height && m_shadowOutTex.IsValid() && m_aoOutTex.IsValid())
		return true;

	ReleaseSizeResources();

	if (!m_shadowRawTex.Create("DxrShadowRaw", width, height, DXGI_FORMAT_R8_UNORM, 1, true) ||
		!m_shadowOutTex.Create("DxrShadowOut", width, height, DXGI_FORMAT_R8_UNORM, 1, true) ||
		!m_aoRawTex.Create("DxrAoRaw", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true) ||
		!m_aoOutTex.Create("DxrAoOut", width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, true))
	{
		ReleaseSizeResources();
		return false;
	}

	m_width = width;
	m_height = height;
	return true;
}

void CDxrManagerDX12::ReleaseSizeResources()
{
	m_shadowRawTex.Destroy();
	m_shadowOutTex.Destroy();
	m_aoRawTex.Destroy();
	m_aoOutTex.Destroy();
	m_width = 0;
	m_height = 0;
}

bool CDxrManagerDX12::BuildStaticLevelAS(const Fvector* positions, u32 posCount, const u32* indices, u32 idxCount)
{
	UnloadLevel();

	auto& dev = xrDX12::CDx12Device::Instance();
	const auto& caps = dev.GetCaps();
	ID3D12Device5* dev5 = dev.GetDevice5();
	if (!dev.IsCreated() || !caps.supportsRaytracing11 || !caps.supportsShaderModel66 || !dev5)
		return false;
	if (!positions || posCount == 0 || !indices || idxCount < 3u)
		return false;

	CTimer timer;
	timer.Start();

	const uint64_t vbBytes = uint64_t(posCount) * sizeof(Fvector);
	const uint64_t ibBytes = uint64_t(idxCount) * sizeof(u32);

	ComPtr<ID3D12Resource> vbUpload, ibUpload, vbGpu, ibGpu;
	if (!CreateUploadBuffer(dev5, positions, vbBytes, vbUpload) ||
		!CreateUploadBuffer(dev5, indices, ibBytes, ibUpload) ||
		!CreateDefaultBuffer(dev5, vbBytes, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, vbGpu, L"xrDX12_DXR_VB") ||
		!CreateDefaultBuffer(dev5, ibBytes, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, ibGpu, L"xrDX12_DXR_IB"))
	{
		return false;
	}

	// Describe BLAS triangle geometry
	D3D12_RAYTRACING_GEOMETRY_DESC geomDesc{};
	geomDesc.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
	geomDesc.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
	geomDesc.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
	geomDesc.Triangles.VertexCount = posCount;
	geomDesc.Triangles.VertexBuffer.StartAddress = vbGpu->GetGPUVirtualAddress();
	geomDesc.Triangles.VertexBuffer.StrideInBytes = sizeof(Fvector);
	geomDesc.Triangles.IndexFormat = DXGI_FORMAT_R32_UINT;
	geomDesc.Triangles.IndexCount = idxCount;
	geomDesc.Triangles.IndexBuffer = ibGpu->GetGPUVirtualAddress();

	D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS blasInputs{};
	blasInputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
	blasInputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
	blasInputs.NumDescs = 1;
	blasInputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
	blasInputs.pGeometryDescs = &geomDesc;

	D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO blasInfo{};
	dev5->GetRaytracingAccelerationStructurePrebuildInfo(&blasInputs, &blasInfo);
	if (blasInfo.ResultDataMaxSizeInBytes == 0)
		return false;

	ComPtr<ID3D12Resource> blasRes, blasScratch;
	if (!CreateDefaultBuffer(dev5, blasInfo.ResultDataMaxSizeInBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, blasRes, L"xrDX12_DXR_StaticBLAS") ||
		!CreateDefaultBuffer(dev5, blasInfo.ScratchDataSizeInBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
			D3D12_RESOURCE_STATE_COMMON, blasScratch, L"xrDX12_DXR_BlasScratch"))
	{
		return false;
	}

	// Describe single-instance TLAS
	D3D12_RAYTRACING_INSTANCE_DESC inst{};
	inst.Transform[0][0] = 1.0f;
	inst.Transform[1][1] = 1.0f;
	inst.Transform[2][2] = 1.0f;
	inst.InstanceID = 0;
	inst.InstanceMask = 0xFFu;
	inst.InstanceContributionToHitGroupIndex = 0;
	inst.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_NONE;
	inst.AccelerationStructure = blasRes->GetGPUVirtualAddress();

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

	// Execute copy + BLAS build + TLAS build synchronously during level_Load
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
	blasBuild.DestAccelerationStructureData = blasRes->GetGPUVirtualAddress();
	blasBuild.Inputs = blasInputs;
	blasBuild.ScratchAccelerationStructureData = blasScratch->GetGPUVirtualAddress();
	cmd4->BuildRaytracingAccelerationStructure(&blasBuild, 0, nullptr);

	D3D12_RESOURCE_BARRIER blasUav{};
	blasUav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
	blasUav.UAV.pResource = blasRes.Get();
	rawCmd->ResourceBarrier(1, &blasUav);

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

	// Register bindless TLAS SRV (D3D12 spec requires pResource == nullptr for RTAS SRV!)
	const xrDX12::SDescriptorIndex srvSlot = dev.GetSrvUavHeap().Allocate();
	if (!srvSlot.IsValid())
		return false;

	D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
	srvDesc.Format = DXGI_FORMAT_UNKNOWN;
	srvDesc.ViewDimension = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
	srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	srvDesc.RaytracingAccelerationStructure.Location = tlasRes->GetGPUVirtualAddress();
	dev.GetSrvUavHeap().WriteSrv(dev.GetDevice(), srvSlot.index, nullptr, &srvDesc);

	m_blasRes = std::move(blasRes);
	m_tlasRes = std::move(tlasRes);
	m_tlasSrv = srvSlot;
	m_triCount = idxCount / 3u;
	m_asTotalBytes = blasInfo.ResultDataMaxSizeInBytes + tlasInfo.ResultDataMaxSizeInBytes;
	m_asReady = true;

	EnsureShaders();

	Msg("* [DX12 DXR 1.1] Built static level BLAS+TLAS: %u tris (%.1f MB VRAM) in %u ms (Shaders=%s).",
		m_triCount, double(m_asTotalBytes) / (1024.0 * 1024.0), timer.GetElapsed_ms(),
		m_shadersReady ? "READY" : "UNAVAILABLE");
	return true;
}

bool CDxrManagerDX12::DispatchRayTracedShadows(
	xrDX12::CDx12RenderTarget* posRt,
	xrDX12::CDx12RenderTarget* mvRt,
	xrDX12::CDx12NativeTexture3D* stbnTex,
	const SR5ViewContext& vc,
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
	if (!bindlessRS || !m_psoShadows || !m_psoShadowsDenoise)
		return false;

	PROF_EVENT("CDxrManagerDX12::DispatchRayTracedShadows", PROF_CAT(Rendering));

	posRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
	if (mvRt && mvRt->IsValid())
		mvRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
	stbnTex->TransitionTo(cmd, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	m_shadowRawTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	dev.FlushBarriers(cmd);

	SDxrShadowPassCB cb{};
	cb.mInvView = vc.mInvView;
	cb.vProjParams.set(vc.mProj._11, vc.mProj._22, vc.mProj._31, vc.mProj._32);
	Fvector toSun;
	toSun.set(-vc.vSunDir.x, -vc.vSunDir.y, -vc.vSunDir.z);
	toSun.normalize_safe();
	cb.vSunDirWorld.set(toSun.x, toSun.y, toSun.z, 0.012f); // ~0.68 deg soft solar penumbra
	cb.vParams.set(220.0f, 0.92f, 1.0f / float(width), 1.0f / float(height));
	const auto cbSlice = xrDX12::NativePass::UploadCB(&cb, sizeof(cb));

	uint32_t rc[16]{};
	rc[0] = m_tlasSrv.index;
	rc[1] = posRt->GetSrvIndex().index;
	rc[2] = (mvRt && mvRt->IsValid()) ? mvRt->GetSrvIndex().index : 0u;
	rc[3] = stbnTex->GetSrv().index;
	rc[4] = m_shadowRawTex.GetSrv().index;
	rc[5] = m_shadowRawTex.GetMipUav(0).index;
	rc[6] = width;
	rc[7] = height;
	rc[8] = vc.frameIndex;
	rc[9] = (mvRt && mvRt->IsValid()) ? 1u : 0u;

	const u32 gx = (width + 7u) / 8u;
	const u32 gy = (height + 7u) / 8u;

	cmd->SetComputeRootSignature(bindlessRS);
	cmd->SetPipelineState(m_psoShadows);
	cmd->SetComputeRoot32BitConstants(0, 16, rc, 0);
	cmd->SetComputeRootConstantBufferView(1, cbSlice.gpuAddr);
	cmd->Dispatch(gx, gy, 1u);

	// Bilateral spatial denoise pass
	m_shadowRawTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	m_shadowOutTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	dev.FlushBarriers(cmd);

	rc[4] = m_shadowRawTex.GetSrv().index;
	rc[5] = m_shadowOutTex.GetMipUav(0).index;
	cmd->SetPipelineState(m_psoShadowsDenoise);
	cmd->SetComputeRoot32BitConstants(0, 16, rc, 0);
	cmd->SetComputeRootConstantBufferView(1, cbSlice.gpuAddr);
	cmd->Dispatch(gx, gy, 1u);

	m_shadowOutTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	dev.FlushBarriers(cmd);

	if (!overrideCmdList)
		xrDX12::CDx12Backend::Instance().InvalidateBoundPipeline();

	m_shadowsBuiltThisFrame = true;
	++m_shadowDispatches;
	return true;
}

bool CDxrManagerDX12::DispatchRayTracedAO(
	xrDX12::CDx12RenderTarget* posRt,
	xrDX12::CDx12RenderTarget* mvRt,
	xrDX12::CDx12NativeTexture3D* stbnTex,
	const SR5ViewContext& vc,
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

	posRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
	if (mvRt && mvRt->IsValid())
		mvRt->TransitionTo(cmd, xrDX12::EResourceState::ShaderResourceAll);
	stbnTex->TransitionTo(cmd, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	m_aoRawTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	dev.FlushBarriers(cmd);

	SDxrAoPassCB cb{};
	cb.mInvView = vc.mInvView;
	cb.vProjParams.set(vc.mProj._11, vc.mProj._22, vc.mProj._31, vc.mProj._32);
	cb.vAoParams.set(3.2f, 0.95f, 140.0f, 1.0f / float(width));
	cb.vScreenInv.set(1.0f / float(width), 1.0f / float(height), 0.0f, 0.0f);
	const auto cbSlice = xrDX12::NativePass::UploadCB(&cb, sizeof(cb));

	uint32_t rc[16]{};
	rc[0] = m_tlasSrv.index;
	rc[1] = posRt->GetSrvIndex().index;
	rc[2] = (mvRt && mvRt->IsValid()) ? mvRt->GetSrvIndex().index : 0u;
	rc[3] = stbnTex->GetSrv().index;
	rc[4] = m_aoRawTex.GetSrv().index;
	rc[5] = m_aoRawTex.GetMipUav(0).index;
	rc[6] = width;
	rc[7] = height;
	rc[8] = vc.frameIndex;
	rc[9] = (mvRt && mvRt->IsValid()) ? 1u : 0u;

	const u32 gx = (width + 7u) / 8u;
	const u32 gy = (height + 7u) / 8u;

	cmd->SetComputeRootSignature(bindlessRS);
	cmd->SetPipelineState(m_psoAo);
	cmd->SetComputeRoot32BitConstants(0, 16, rc, 0);
	cmd->SetComputeRootConstantBufferView(1, cbSlice.gpuAddr);
	cmd->Dispatch(gx, gy, 1u);

	m_aoRawTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	m_aoOutTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	dev.FlushBarriers(cmd);

	rc[4] = m_aoRawTex.GetSrv().index;
	rc[5] = m_aoOutTex.GetMipUav(0).index;
	cmd->SetPipelineState(m_psoAoDenoise);
	cmd->SetComputeRoot32BitConstants(0, 16, rc, 0);
	cmd->SetComputeRootConstantBufferView(1, cbSlice.gpuAddr);
	cmd->Dispatch(gx, gy, 1u);

	m_aoOutTex.TransitionTo(cmd, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	dev.FlushBarriers(cmd);

	if (!overrideCmdList)
		xrDX12::CDx12Backend::Instance().InvalidateBoundPipeline();

	m_aoBuiltThisFrame = true;
	++m_aoDispatches;
	return true;
}

xrDX12::NativePass::SSrvBind CDxrManagerDX12::GetShadowSrvBind()
{
	return HasShadowsThisFrame() ? xrDX12::NativePass::SSrvBind::FromTex2D(m_shadowOutTex) : xrDX12::NativePass::SSrvBind::Null();
}

xrDX12::NativePass::SSrvBind CDxrManagerDX12::GetAoSrvBind()
{
	return HasAoThisFrame() ? xrDX12::NativePass::SSrvBind::FromTex2D(m_aoOutTex) : xrDX12::NativePass::SSrvBind::Null();
}

void CDxrManagerDX12::UnloadLevel()
{
	auto& dev = xrDX12::CDx12Device::Instance();
	if (dev.IsCreated())
		dev.FlushAllQueues();

	if (m_tlasSrv.IsValid() && dev.IsCreated())
		dev.GetSrvUavHeap().FreeDeferred(m_tlasSrv, dev.GetCurrentFrameFenceTarget());
	m_tlasSrv = {};
	m_tlasRes.Reset();
	m_blasRes.Reset();
	m_asReady = false;
	m_shadowsBuiltThisFrame = false;
	m_aoBuiltThisFrame = false;
	m_triCount = 0;
	m_asTotalBytes = 0;
}

void CDxrManagerDX12::Destroy()
{
	UnloadLevel();
	ReleaseSizeResources();
	m_csShadows.reset();
	m_csShadowsDenoise.reset();
	m_csAo.reset();
	m_csAoDenoise.reset();
	m_psoShadows = nullptr;
	m_psoShadowsDenoise = nullptr;
	m_psoAo = nullptr;
	m_psoAoDenoise = nullptr;
	m_shadersAttempted = false;
	m_shadersReady = false;
}

void CDxrManagerDX12::GetTelemetry(
	bool& outReady,
	u32& outTriCount,
	uint64_t& outAsBytes,
	u32& outShadowDispatches,
	u32& outAoDispatches) const
{
	outReady = IsReady();
	outTriCount = m_triCount;
	outAsBytes = m_asTotalBytes;
	outShadowDispatches = m_shadowDispatches;
	outAoDispatches = m_aoDispatches;
}

#endif // USE_DX12
