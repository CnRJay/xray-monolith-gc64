#include "stdafx.h"
#include "dx12_pso_cache.h"
#include "dx12_device.h"

#include <d3dcompiler.h>
#include <d3d12shader.h>
#include <cstdio>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace xrDX12
{
	CDx12PsoCache& CDx12PsoCache::Instance()
	{
		static CDx12PsoCache s_instance;
		return s_instance;
	}

	uint64_t CDx12PsoCache::HashBytes(const void* data, size_t size)
	{
		const uint8_t* p = static_cast<const uint8_t*>(data);
		uint64_t h = 14695981039346656037ull;
		for (size_t i = 0; i < size; ++i)
		{
			h ^= p[i];
			h *= 1099511628211ull;
		}
		return h;
	}

	size_t CDx12PsoCache::SGraphicsKeyHash::operator()(const SGraphicsPsoKey& k) const
	{
		uint64_t h = 14695981039346656037ull;
		auto mix = [&](uint64_t v) { h ^= v; h *= 1099511628211ull; };
		mix(k.vsHash);
		mix(k.psHash);
		mix(k.gsHash);
		mix(k.hsHash);
		mix(k.dsHash);
		mix(k.inputLayoutHash);
		mix(k.renderStateHash);
		mix(k.rootSigKind);
		return static_cast<size_t>(h);
	}

	size_t CDx12PsoCache::SComputeKeyHash::operator()(const SComputePsoKey& k) const
	{
		return static_cast<size_t>(k.csHash ^ (k.usesBindlessRootSig ? 0x9E3779B97F4A7C15ull : 0ull));
	}

	size_t CDx12PsoCache::SMeshKeyHash::operator()(const SMeshShaderPsoKey& k) const
	{
		uint64_t h = 14695981039346656037ull;
		auto mix = [&](uint64_t v) { h ^= v; h *= 1099511628211ull; };
		mix(k.asHash);
		mix(k.msHash);
		mix(k.psHash);
		mix(k.renderStateHash);
		return static_cast<size_t>(h);
	}

	bool CDx12PsoCache::CreateRootSignatures(bool supportsSm66Bindless)
	{
		// ---------------------------------------------------------------------
		// 1. UI / 2D Root Signature (b0 Root CBV + 1 SRV t0 + 1 Sampler s0)
		// ---------------------------------------------------------------------
		{
			D3D12_DESCRIPTOR_RANGE1 srvRange{};
			srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
			srvRange.NumDescriptors = 1;
			srvRange.BaseShaderRegister = 0;
			srvRange.RegisterSpace = 0;
			srvRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
			srvRange.OffsetInDescriptorsFromTableStart = 0;

			D3D12_DESCRIPTOR_RANGE1 smpRange{};
			smpRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
			smpRange.NumDescriptors = 1;
			smpRange.BaseShaderRegister = 0;
			smpRange.RegisterSpace = 0;
			smpRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_NONE;
			smpRange.OffsetInDescriptorsFromTableStart = 0;

			D3D12_ROOT_PARAMETER1 params[3]{};
			params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
			params[0].Descriptor.ShaderRegister = 0;
			params[0].Descriptor.RegisterSpace = 0;
			params[0].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
			params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

			params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
			params[1].DescriptorTable.NumDescriptorRanges = 1;
			params[1].DescriptorTable.pDescriptorRanges = &srvRange;
			params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

			params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
			params[2].DescriptorTable.NumDescriptorRanges = 1;
			params[2].DescriptorTable.pDescriptorRanges = &smpRange;
			params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

			D3D12_VERSIONED_ROOT_SIGNATURE_DESC rsDesc{};
			rsDesc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
			rsDesc.Desc_1_1.NumParameters = 3;
			rsDesc.Desc_1_1.pParameters = params;
			rsDesc.Desc_1_1.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

			ComPtr<ID3DBlob> sigBlob, errBlob;
			HRESULT hr = D3D12SerializeVersionedRootSignature(&rsDesc, &sigBlob, &errBlob);
			if (FAILED(hr))
			{
				Msg("! [DX12] Failed to serialize UI RootSignature: %s",
					errBlob ? static_cast<const char*>(errBlob->GetBufferPointer()) : "unknown");
				return false;
			}
			hr = m_device->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(), IID_PPV_ARGS(&m_uiRootSig));
			if (FAILED(hr))
				return false;
			m_uiRootSig->SetName(L"xrDX12_RootSig_UI");
		}

		// ---------------------------------------------------------------------
		// 2. Root Signature A — Mod-Compatibility Graphics (FXC SM 5.0 DXBC)
		//    Direct Root CBVs for hot VS/PS b0 & b1 (ZERO descriptor heap cost!)
		//    plus descriptor tables for secondary CBVs, SRVs, and Samplers.
		//    Param 0, 1   : VS Root CBV b0, b1
		//    Param 2      : VS CBV table (b2..b13, 12 descriptors)
		//    Param 3, 4   : PS Root CBV b0, b1
		//    Param 5      : PS CBV table (b2..b13, 12 descriptors)
		//    Param 6..8   : GS, HS, DS CBV tables (b0..b13)
		//    Param 9..12  : PS (t0..t31), VS (t0..t15), GS (t0..t15), DS (t0..t15) SRVs
		//    Param 13..16 : PS, VS, GS, DS Samplers (s0..s15)
		// ---------------------------------------------------------------------
		{
			D3D12_DESCRIPTOR_RANGE1 cbvHiRange{};
			cbvHiRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
			cbvHiRange.NumDescriptors = 12; // b2..b13
			cbvHiRange.BaseShaderRegister = 2;
			cbvHiRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;

			D3D12_DESCRIPTOR_RANGE1 cbvRange{};
			cbvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
			cbvRange.NumDescriptors = 14; // b0..b13
			cbvRange.BaseShaderRegister = 0;
			cbvRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;

			D3D12_DESCRIPTOR_RANGE1 psSrvRange{};
			psSrvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
			psSrvRange.NumDescriptors = 128; // t0..t127 (full DX11 Shader Bus / ps-texture-slots parity)
			psSrvRange.BaseShaderRegister = 0;
			psSrvRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;

			D3D12_DESCRIPTOR_RANGE1 stageSrvRange{};
			stageSrvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
			stageSrvRange.NumDescriptors = 16; // t0..t15
			stageSrvRange.BaseShaderRegister = 0;
			stageSrvRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;

			D3D12_DESCRIPTOR_RANGE1 smpRange{};
			smpRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
			smpRange.NumDescriptors = 16; // s0..s15
			smpRange.BaseShaderRegister = 0;
			smpRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;

			D3D12_ROOT_PARAMETER1 params[17]{};
			auto setRootCbv = [&](int idx, UINT reg, D3D12_SHADER_VISIBILITY vis)
			{
				params[idx].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
				params[idx].Descriptor.ShaderRegister = reg;
				params[idx].Descriptor.RegisterSpace = 0;
				params[idx].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
				params[idx].ShaderVisibility = vis;
			};
			auto setTable = [&](int idx, const D3D12_DESCRIPTOR_RANGE1* range, D3D12_SHADER_VISIBILITY vis)
			{
				params[idx].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
				params[idx].DescriptorTable = { 1, range };
				params[idx].ShaderVisibility = vis;
			};

			setRootCbv(0, 0, D3D12_SHADER_VISIBILITY_VERTEX);
			setRootCbv(1, 1, D3D12_SHADER_VISIBILITY_VERTEX);
			setTable(2,  &cbvHiRange,    D3D12_SHADER_VISIBILITY_VERTEX);
			setRootCbv(3, 0, D3D12_SHADER_VISIBILITY_PIXEL);
			setRootCbv(4, 1, D3D12_SHADER_VISIBILITY_PIXEL);
			setTable(5,  &cbvHiRange,    D3D12_SHADER_VISIBILITY_PIXEL);
			setTable(6,  &cbvRange,      D3D12_SHADER_VISIBILITY_GEOMETRY);
			setTable(7,  &cbvRange,      D3D12_SHADER_VISIBILITY_HULL);
			setTable(8,  &cbvRange,      D3D12_SHADER_VISIBILITY_DOMAIN);
			setTable(9,  &psSrvRange,    D3D12_SHADER_VISIBILITY_PIXEL);
			setTable(10, &stageSrvRange, D3D12_SHADER_VISIBILITY_VERTEX);
			setTable(11, &stageSrvRange, D3D12_SHADER_VISIBILITY_GEOMETRY);
			setTable(12, &stageSrvRange, D3D12_SHADER_VISIBILITY_DOMAIN);
			setTable(13, &smpRange,      D3D12_SHADER_VISIBILITY_PIXEL);
			setTable(14, &smpRange,      D3D12_SHADER_VISIBILITY_VERTEX);
			setTable(15, &smpRange,      D3D12_SHADER_VISIBILITY_GEOMETRY);
			setTable(16, &smpRange,      D3D12_SHADER_VISIBILITY_DOMAIN);

			D3D12_VERSIONED_ROOT_SIGNATURE_DESC rsDesc{};
			rsDesc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
			rsDesc.Desc_1_1.NumParameters = 17;
			rsDesc.Desc_1_1.pParameters = params;
			rsDesc.Desc_1_1.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

			ComPtr<ID3DBlob> sigBlob, errBlob;
			HRESULT hr = D3D12SerializeVersionedRootSignature(&rsDesc, &sigBlob, &errBlob);
			if (FAILED(hr))
			{
				Msg("! [DX12] Failed to serialize ModCompat RootSignature: %s",
					errBlob ? static_cast<const char*>(errBlob->GetBufferPointer()) : "unknown");
				return false;
			}
			hr = m_device->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(), IID_PPV_ARGS(&m_modCompatRootSig));
			if (FAILED(hr))
				return false;
			m_modCompatRootSig->SetName(L"xrDX12_RootSig_ModCompat");
		}

		// ---------------------------------------------------------------------
		// 2b. Root Signature A-Compute — Mod-Compatibility Compute (FXC SM 5.0)
		//     Param 0: CBV (b0..b13), Param 1: SRV (t0..t31),
		//     Param 2: Sampler (s0..s15), Param 3: UAV (u0..u7)
		// ---------------------------------------------------------------------
		{
			D3D12_DESCRIPTOR_RANGE1 cbvRange{};
			cbvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
			cbvRange.NumDescriptors = 14;
			cbvRange.BaseShaderRegister = 0;
			cbvRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;

			D3D12_DESCRIPTOR_RANGE1 srvRange{};
			srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
			srvRange.NumDescriptors = 128; // t0..t127
			srvRange.BaseShaderRegister = 0;
			srvRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;

			D3D12_DESCRIPTOR_RANGE1 smpRange{};
			smpRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
			smpRange.NumDescriptors = 16;
			smpRange.BaseShaderRegister = 0;
			smpRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;

			D3D12_DESCRIPTOR_RANGE1 uavRange{};
			uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
			uavRange.NumDescriptors = 8;
			uavRange.BaseShaderRegister = 0;
			uavRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;

			D3D12_ROOT_PARAMETER1 params[4]{};
			params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
			params[0].DescriptorTable = { 1, &cbvRange };
			params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

			params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
			params[1].DescriptorTable = { 1, &srvRange };
			params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

			params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
			params[2].DescriptorTable = { 1, &smpRange };
			params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

			params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
			params[3].DescriptorTable = { 1, &uavRange };
			params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

			D3D12_VERSIONED_ROOT_SIGNATURE_DESC rsDesc{};
			rsDesc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
			rsDesc.Desc_1_1.NumParameters = 4;
			rsDesc.Desc_1_1.pParameters = params;
			rsDesc.Desc_1_1.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

			ComPtr<ID3DBlob> sigBlob, errBlob;
			HRESULT hr = D3D12SerializeVersionedRootSignature(&rsDesc, &sigBlob, &errBlob);
			if (FAILED(hr))
			{
				Msg("! [DX12] Failed to serialize ModCompatCompute RootSignature: %s",
					errBlob ? static_cast<const char*>(errBlob->GetBufferPointer()) : "unknown");
				return false;
			}
			hr = m_device->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(), IID_PPV_ARGS(&m_modCompatComputeRootSig));
			if (FAILED(hr))
				return false;
			m_modCompatComputeRootSig->SetName(L"xrDX12_RootSig_ModCompatCompute");
		}

		// ---------------------------------------------------------------------
		// 3. Root Signature B — Native SM 6.6 Bindless & Mesh-Shader (DXC DXIL)
		// ---------------------------------------------------------------------
		if (supportsSm66Bindless)
		{
			D3D12_ROOT_PARAMETER1 params[3]{};
			params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
			params[0].Constants.ShaderRegister = 0; // b0: 16 bindless descriptor indices
			params[0].Constants.RegisterSpace = 0;
			params[0].Constants.Num32BitValues = 16;
			params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

			params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
			params[1].Descriptor.ShaderRegister = 1; // b1: per-frame/view CB
			params[1].Descriptor.RegisterSpace = 0;
			params[1].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
			params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

			params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
			params[2].Descriptor.ShaderRegister = 2; // b2: per-pass CB
			params[2].Descriptor.RegisterSpace = 0;
			params[2].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
			params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

			D3D12_VERSIONED_ROOT_SIGNATURE_DESC rsDesc{};
			rsDesc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
			rsDesc.Desc_1_1.NumParameters = 3;
			rsDesc.Desc_1_1.pParameters = params;
			rsDesc.Desc_1_1.Flags =
				D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
				D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED;

			ComPtr<ID3DBlob> sigBlob, errBlob;
			HRESULT hr = D3D12SerializeVersionedRootSignature(&rsDesc, &sigBlob, &errBlob);
			if (SUCCEEDED(hr))
			{
				hr = m_device->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(), IID_PPV_ARGS(&m_bindlessRootSig));
				if (SUCCEEDED(hr))
					m_bindlessRootSig->SetName(L"xrDX12_RootSig_BindlessSM66");
			}
			else
			{
				Msg("! [DX12] Failed to serialize Bindless RootSignature: %s",
					errBlob ? static_cast<const char*>(errBlob->GetBufferPointer()) : "unknown");
			}
		}

		return true;
	}

	bool CDx12PsoCache::Init(ID3D12Device* device, bool supportsSm66Bindless, const char* pipelineLibraryCachePath)
	{
		if (!device)
			return false;

		Shutdown();
		m_device = device;
		m_cachePath = pipelineLibraryCachePath ? pipelineLibraryCachePath : "";

		if (!CreateRootSignatures(supportsSm66Bindless))
			return false;

		// Load optional ID3D12PipelineLibrary1 disk blob
		ComPtr<ID3D12Device1> device1;
		if (SUCCEEDED(m_device->QueryInterface(IID_PPV_ARGS(&device1))))
		{
			if (!m_cachePath.empty())
			{
				FILE* f = nullptr;
				if (fopen_s(&f, m_cachePath.c_str(), "rb") == 0 && f)
				{
					fseek(f, 0, SEEK_END);
					const long sz = ftell(f);
					fseek(f, 0, SEEK_SET);
					if (sz > 0 && sz < (128 * 1024 * 1024))
					{
						m_loadedLibBlob.resize(static_cast<size_t>(sz));
						if (fread(m_loadedLibBlob.data(), 1, m_loadedLibBlob.size(), f) != m_loadedLibBlob.size())
							m_loadedLibBlob.clear();
					}
					fclose(f);
				}
			}

			HRESULT hr = E_FAIL;
			if (!m_loadedLibBlob.empty())
			{
				hr = device1->CreatePipelineLibrary(m_loadedLibBlob.data(), m_loadedLibBlob.size(), IID_PPV_ARGS(&m_pipelineLib));
				if (FAILED(hr))
				{
					// Driver/GPU version changed -> discard stale disk blob and create fresh library
					m_loadedLibBlob.clear();
				}
			}

			if (!m_pipelineLib)
				device1->CreatePipelineLibrary(nullptr, 0, IID_PPV_ARGS(&m_pipelineLib));
		}

		Msg("* [DX12] PSO Cache initialized (UI + ModCompat + BindlessSM66=%d, PipelineLibrary=%d)",
			m_bindlessRootSig ? 1 : 0, m_pipelineLib ? 1 : 0);
		return true;
	}

	void CDx12PsoCache::SaveLibraryToDisk()
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (!m_pipelineLib || !m_libDirty || m_cachePath.empty())
			return;

		const SIZE_T sz = m_pipelineLib->GetSerializedSize();
		if (sz == 0)
			return;

		std::vector<uint8_t> blob(sz);
		if (FAILED(m_pipelineLib->Serialize(blob.data(), blob.size())))
			return;

		// Ensure parent directory exists
		const size_t slash = m_cachePath.find_last_of("\\/");
		if (slash != std::string::npos)
		{
			std::string dir = m_cachePath.substr(0, slash);
			CreateDirectoryA(dir.c_str(), nullptr);
		}

		FILE* f = nullptr;
		if (fopen_s(&f, m_cachePath.c_str(), "wb") == 0 && f)
		{
			fwrite(blob.data(), 1, blob.size(), f);
			fclose(f);
			m_libDirty = false;
		}
	}

	void CDx12PsoCache::Shutdown()
	{
		SaveLibraryToDisk();

		std::lock_guard<std::mutex> lock(m_mutex);
		m_graphicsPsos.clear();
		m_computePsos.clear();
		m_meshPsos.clear();
		m_pipelineLib.Reset();
		m_loadedLibBlob.clear();
		m_uiRootSig.Reset();
		m_bindlessRootSig.Reset();
		m_modCompatComputeRootSig.Reset();
		m_modCompatRootSig.Reset();
		m_device = nullptr;
		m_graphicsPsoCount = 0;
		m_computePsoCount = 0;
		m_meshPsoCount = 0;
		m_libDirty = false;
	}

	ID3D12PipelineState* CDx12PsoCache::GetOrCreateGraphicsPso(const SGraphicsPsoKey& key, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc)
	{
		if (!m_device || CDx12Device::Instance().IsDeviceRemoved())
			return nullptr;

		std::lock_guard<std::mutex> lock(m_mutex);
		auto it = m_graphicsPsos.find(key);
		if (it != m_graphicsPsos.end())
			return it->second.Get();

		ComPtr<ID3D12PipelineState> pso;
		wchar_t libName[64];
		swprintf_s(libName, L"G_%016llX", static_cast<unsigned long long>(SGraphicsKeyHash{}(key)));

		if (m_pipelineLib)
			m_pipelineLib->LoadGraphicsPipeline(libName, &desc, IID_PPV_ARGS(&pso));

		if (!pso)
		{
			// DX12 strict InputLayout validation: ensure every non-system VS input semantic is present
			// in desc.InputLayout (e.g. legacy packed SHORT4 TEXCOORD0 carrying lightmap UV in .zw
			// while the shader declares separate TEXCOORD0 + TEXCOORD1).
			D3D12_GRAPHICS_PIPELINE_STATE_DESC effectiveDesc = desc;
			std::vector<D3D12_INPUT_ELEMENT_DESC> paddedElems;
			std::vector<std::string> ownedSemanticNames;
			if (desc.VS.pShaderBytecode && desc.VS.BytecodeLength > 0 && desc.InputLayout.NumElements > 0)
			{
				ComPtr<ID3D12ShaderReflection> vsRefl;
				if (SUCCEEDED(D3DReflect(desc.VS.pShaderBytecode, desc.VS.BytecodeLength, IID_PPV_ARGS(&vsRefl))) && vsRefl)
				{
					D3D12_SHADER_DESC sd{};
					if (SUCCEEDED(vsRefl->GetDesc(&sd)) && sd.InputParameters > 0)
					{
						for (UINT p = 0; p < sd.InputParameters; ++p)
						{
							D3D12_SIGNATURE_PARAMETER_DESC param{};
							if (FAILED(vsRefl->GetInputParameterDesc(p, &param)) || !param.SemanticName)
								continue;
							if (_strnicmp(param.SemanticName, "SV_", 3) == 0)
								continue;
							bool found = false;
							for (UINT e = 0; e < desc.InputLayout.NumElements; ++e)
							{
								const auto& ie = desc.InputLayout.pInputElementDescs[e];
								if (ie.SemanticName && _stricmp(ie.SemanticName, param.SemanticName) == 0 &&
									ie.SemanticIndex == param.SemanticIndex)
								{
									found = true;
									break;
								}
							}
							if (!found)
							{
								if (paddedElems.empty())
								{
									paddedElems.assign(desc.InputLayout.pInputElementDescs,
										desc.InputLayout.pInputElementDescs + desc.InputLayout.NumElements);
									ownedSemanticNames.reserve(8);
								}
								ownedSemanticNames.emplace_back(param.SemanticName);
								D3D12_INPUT_ELEMENT_DESC synth{};
								synth.SemanticName = ownedSemanticNames.back().c_str();
								synth.SemanticIndex = param.SemanticIndex;
								synth.InputSlot = 0;
								synth.AlignedByteOffset = 0;
								synth.InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
								synth.InstanceDataStepRate = 0;

								// Packed SHORT4 TEXCOORD0 (.xy = base UV, .zw = lightmap UV) -> alias TEXCOORD1 to +4 bytes
								bool aliasedPackedTc = false;
								if (_stricmp(param.SemanticName, "TEXCOORD") == 0 && param.SemanticIndex == 1)
								{
									for (UINT e = 0; e < desc.InputLayout.NumElements; ++e)
									{
										const auto& ie = desc.InputLayout.pInputElementDescs[e];
										if (ie.SemanticName && _stricmp(ie.SemanticName, "TEXCOORD") == 0 &&
											ie.SemanticIndex == 0 &&
											(ie.Format == DXGI_FORMAT_R16G16B16A16_SINT || ie.Format == DXGI_FORMAT_R16G16B16A16_SNORM))
										{
											synth.InputSlot = ie.InputSlot;
											synth.AlignedByteOffset = ie.AlignedByteOffset + 4;
											synth.Format = (ie.Format == DXGI_FORMAT_R16G16B16A16_SINT)
												? DXGI_FORMAT_R16G16_SINT : DXGI_FORMAT_R16G16_SNORM;
											aliasedPackedTc = true;
											break;
										}
									}
								}
								if (!aliasedPackedTc)
								{
									if (param.ComponentType == D3D_REGISTER_COMPONENT_SINT32)
										synth.Format = DXGI_FORMAT_R16G16_SINT;
									else if (param.ComponentType == D3D_REGISTER_COMPONENT_UINT32)
										synth.Format = DXGI_FORMAT_R8G8B8A8_UINT;
									else
										synth.Format = DXGI_FORMAT_R32G32B32_FLOAT;
								}
								paddedElems.push_back(synth);
							}
						}
						if (!paddedElems.empty())
						{
							// Re-anchor semantic pointers in case vector reallocated
							const size_t baseCount = desc.InputLayout.NumElements;
							for (size_t i = 0; i < ownedSemanticNames.size(); ++i)
								paddedElems[baseCount + i].SemanticName = ownedSemanticNames[i].c_str();
							effectiveDesc.InputLayout.pInputElementDescs = paddedElems.data();
							effectiveDesc.InputLayout.NumElements = static_cast<UINT>(paddedElems.size());
						}
					}
				}
			}

			HRESULT hr = m_device->CreateGraphicsPipelineState(&effectiveDesc, IID_PPV_ARGS(&pso));
			if (FAILED(hr) || !pso)
			{
				std::string layoutStr;
				for (UINT i = 0; i < desc.InputLayout.NumElements; ++i)
				{
					const auto& e = desc.InputLayout.pInputElementDescs[i];
					char buf[64];
					snprintf(buf, sizeof(buf), "%s%s%u(fmt=%u,off=%u)",
						i ? "," : "", e.SemanticName ? e.SemanticName : "?", e.SemanticIndex,
						unsigned(e.Format), unsigned(e.AlignedByteOffset));
					layoutStr += buf;
				}
				const auto& b0 = desc.BlendState.RenderTarget[0];
				const bool devRemoved = (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET);
				if (devRemoved && m_device)
				{
					const HRESULT reason = m_device->GetDeviceRemovedReason();
					Msg("! [DX12] CreateGraphicsPipelineState DEVICE REMOVED: hr=0x%08X reason=0x%08X", hr, reason);
					CDx12Device::Instance().MarkDeviceRemoved(reason);
				}
				Msg("! [DX12] CreateGraphicsPipelineState failed: hr=0x%08X vs=%016llX ps=%016llX gs=%d hs=%d ds=%d topo=%u rtvs=%u rtv0=%u dsv=%u blend=(en=%d,s=%u,d=%u,sA=%u,dA=%u,ind=%d) ds=(z=%d,zw=%d,zf=%u,st=%d) layout=[%s]",
					hr,
					static_cast<unsigned long long>(key.vsHash),
					static_cast<unsigned long long>(key.psHash),
					desc.GS.BytecodeLength ? 1 : 0,
					desc.HS.BytecodeLength ? 1 : 0,
					desc.DS.BytecodeLength ? 1 : 0,
					unsigned(desc.PrimitiveTopologyType),
					desc.NumRenderTargets,
					unsigned(desc.RTVFormats[0]),
					unsigned(desc.DSVFormat),
					int(b0.BlendEnable), unsigned(b0.SrcBlend), unsigned(b0.DestBlend),
					unsigned(b0.SrcBlendAlpha), unsigned(b0.DestBlendAlpha),
					int(desc.BlendState.IndependentBlendEnable),
					int(desc.DepthStencilState.DepthEnable), int(desc.DepthStencilState.DepthWriteMask),
					unsigned(desc.DepthStencilState.DepthFunc), int(desc.DepthStencilState.StencilEnable),
					layoutStr.c_str());
				// Cache nullptr so we don't re-attempt a failing PSO every draw (unless device was removed)
				if (!devRemoved)
					m_graphicsPsos.emplace(key, nullptr);
				return nullptr;
			}
			if (m_pipelineLib && SUCCEEDED(m_pipelineLib->StorePipeline(libName, pso.Get())))
				m_libDirty = true;
		}

		ID3D12PipelineState* raw = pso.Get();
		m_graphicsPsos.emplace(key, std::move(pso));
		++m_graphicsPsoCount;
		return raw;
	}

	ID3D12PipelineState* CDx12PsoCache::GetOrCreateComputePso(const SComputePsoKey& key, const D3D12_COMPUTE_PIPELINE_STATE_DESC& desc)
	{
		if (!m_device || CDx12Device::Instance().IsDeviceRemoved())
			return nullptr;

		std::lock_guard<std::mutex> lock(m_mutex);
		auto it = m_computePsos.find(key);
		if (it != m_computePsos.end())
			return it->second.Get();

		ComPtr<ID3D12PipelineState> pso;
		wchar_t libName[64];
		swprintf_s(libName, L"C_%016llX", static_cast<unsigned long long>(SComputeKeyHash{}(key)));

		if (m_pipelineLib)
			m_pipelineLib->LoadComputePipeline(libName, &desc, IID_PPV_ARGS(&pso));

		if (!pso)
		{
			HRESULT hr = m_device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pso));
			if (FAILED(hr) || !pso)
			{
				if ((hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) && m_device)
					CDx12Device::Instance().MarkDeviceRemoved(m_device->GetDeviceRemovedReason());
				Msg("! [DX12] CreateComputePipelineState failed: hr=0x%08X", hr);
				return nullptr;
			}
			if (m_pipelineLib && SUCCEEDED(m_pipelineLib->StorePipeline(libName, pso.Get())))
				m_libDirty = true;
		}

		ID3D12PipelineState* raw = pso.Get();
		m_computePsos.emplace(key, std::move(pso));
		++m_computePsoCount;
		return raw;
	}

	ID3D12PipelineState* CDx12PsoCache::GetOrCreateMeshShaderPso(const SMeshShaderPsoKey& key, const SMeshShaderPsoDesc& desc)
	{
		if (!m_device || !desc.pRootSignature || !desc.MS.pShaderBytecode || desc.MS.BytecodeLength == 0)
			return nullptr;

		std::lock_guard<std::mutex> lock(m_mutex);
		auto it = m_meshPsos.find(key);
		if (it != m_meshPsos.end())
			return it->second.Get();

		ComPtr<ID3D12Device2> dev2;
		if (FAILED(m_device->QueryInterface(IID_PPV_ARGS(&dev2))) || !dev2)
		{
			m_meshPsos.emplace(key, nullptr);
			return nullptr;
		}

		// Build standard 8-byte-aligned D3D12_PIPELINE_STATE_STREAM_DESC for AS + MS + PS
		struct alignas(void*) SSubRootSig     { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE; ID3D12RootSignature* v = nullptr; };
		struct alignas(void*) SSubAS          { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS; D3D12_SHADER_BYTECODE v{}; };
		struct alignas(void*) SSubMS          { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS; D3D12_SHADER_BYTECODE v{}; };
		struct alignas(void*) SSubPS          { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS; D3D12_SHADER_BYTECODE v{}; };
		struct alignas(void*) SSubBlend       { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND; D3D12_BLEND_DESC v{}; };
		struct alignas(void*) SSubSampleMask  { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK; UINT v = UINT_MAX; };
		struct alignas(void*) SSubRaster      { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER; D3D12_RASTERIZER_DESC v{}; };
		struct alignas(void*) SSubDepthSt     { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL; D3D12_DEPTH_STENCIL_DESC v{}; };
		struct alignas(void*) SSubRtvFormats  { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS; D3D12_RT_FORMAT_ARRAY v{}; };
		struct alignas(void*) SSubDsvFormat   { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT; DXGI_FORMAT v = DXGI_FORMAT_UNKNOWN; };
		struct alignas(void*) SSubSampleDesc  { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC; DXGI_SAMPLE_DESC v{ 1, 0 }; };

		struct SMeshStream
		{
			SSubRootSig    rs;
			SSubAS         as;
			SSubMS         ms;
			SSubPS         ps;
			SSubBlend      blend;
			SSubSampleMask sampleMask;
			SSubRaster     raster;
			SSubDepthSt    depthStencil;
			SSubRtvFormats rtvFormats;
			SSubDsvFormat  dsvFormat;
			SSubSampleDesc sampleDesc;
		} stream{};

		stream.rs.v = desc.pRootSignature;
		stream.as.v = desc.AS;
		stream.ms.v = desc.MS;
		stream.ps.v = desc.PS;
		stream.blend.v = desc.BlendState;
		stream.sampleMask.v = desc.SampleMask;
		stream.raster.v = desc.RasterizerState;
		stream.depthStencil.v = desc.DepthStencilState;
		stream.rtvFormats.v = desc.RTVFormats;
		stream.dsvFormat.v = desc.DSVFormat;
		stream.sampleDesc.v = desc.SampleDesc;

		D3D12_PIPELINE_STATE_STREAM_DESC streamDesc{};
		streamDesc.SizeInBytes = sizeof(stream);
		streamDesc.pPipelineStateSubobjectStream = &stream;

		ComPtr<ID3D12PipelineState> pso;
		const HRESULT hr = dev2->CreatePipelineState(&streamDesc, IID_PPV_ARGS(&pso));
		if (FAILED(hr) || !pso)
		{
			Msg("! [DX12] CreatePipelineState(MeshShader AS/MS) failed: hr=0x%08X", hr);
			m_meshPsos.emplace(key, nullptr);
			return nullptr;
		}

		ID3D12PipelineState* raw = pso.Get();
		m_meshPsos.emplace(key, std::move(pso));
		++m_meshPsoCount;
		return raw;
	}
}
