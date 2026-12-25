#include "stdafx.h"
#include "dx12_texture.h"
#include "dx12_device.h"
#include "../xrRenderPC_R4/r4_texture_compressor.h"

#include "../../xrEngine/xrTheora_Surface.h"
#include "../../xrEngine/GIFResource.h"

#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>

extern xr_dedicated_task_group textures_load_tasks;

namespace xrDX12
{
	namespace
	{
		constexpr uint32_t kDdsMagic = 0x20534444u; // "DDS "
		constexpr uint32_t kDdpfAlphaPixels = 0x00000001u;
		constexpr uint32_t kDdpfAlpha = 0x00000002u;
		constexpr uint32_t kDdpfFourCC = 0x00000004u;
		constexpr uint32_t kDdpfRgb = 0x00000040u;
		constexpr uint32_t kDdpfLuminance = 0x00020000u;
		constexpr uint32_t kDdsCaps2Cubemap = 0x00000200u;
		constexpr uint32_t kDdsCaps2CubemapAllFaces = 0x0000FE00u;
		constexpr uint32_t kDdsCaps2Volume = 0x00200000u;

		constexpr uint32_t Make4CC(char a, char b, char c, char d)
		{
			return uint32_t(uint8_t(a)) | (uint32_t(uint8_t(b)) << 8u) |
				(uint32_t(uint8_t(c)) << 16u) | (uint32_t(uint8_t(d)) << 24u);
		}

#pragma pack(push, 1)
		struct DDS_PF
		{
			uint32_t dwSize;
			uint32_t dwFlags;
			uint32_t dwFourCC;
			uint32_t dwRGBBitCount;
			uint32_t dwRBitMask;
			uint32_t dwGBitMask;
			uint32_t dwBBitMask;
			uint32_t dwABitMask;
		};

		struct DDS_HDR
		{
			uint32_t dwSize;
			uint32_t dwFlags;
			uint32_t dwHeight;
			uint32_t dwWidth;
			uint32_t dwPitchOrLinearSize;
			uint32_t dwDepth;
			uint32_t dwMipMapCount;
			uint32_t dwReserved1[11];
			DDS_PF   ddspf;
			uint32_t dwCaps;
			uint32_t dwCaps2;
			uint32_t dwCaps3;
			uint32_t dwCaps4;
			uint32_t dwReserved2;
		};

		struct DDS_DXT10
		{
			DXGI_FORMAT dxgiFormat;
			uint32_t    resourceDimension;
			uint32_t    miscFlag;
			uint32_t    arraySize;
			uint32_t    miscFlags2;
		};
#pragma pack(pop)

		bool GetFormatMetrics(DXGI_FORMAT fmt, bool& isBC, uint32_t& bpb)
		{
			switch (fmt)
			{
			case DXGI_FORMAT_BC1_TYPELESS:
			case DXGI_FORMAT_BC1_UNORM:
			case DXGI_FORMAT_BC1_UNORM_SRGB:
			case DXGI_FORMAT_BC4_TYPELESS:
			case DXGI_FORMAT_BC4_UNORM:
			case DXGI_FORMAT_BC4_SNORM:
				isBC = true; bpb = 8; return true;

			case DXGI_FORMAT_BC2_TYPELESS:
			case DXGI_FORMAT_BC2_UNORM:
			case DXGI_FORMAT_BC2_UNORM_SRGB:
			case DXGI_FORMAT_BC3_TYPELESS:
			case DXGI_FORMAT_BC3_UNORM:
			case DXGI_FORMAT_BC3_UNORM_SRGB:
			case DXGI_FORMAT_BC5_TYPELESS:
			case DXGI_FORMAT_BC5_UNORM:
			case DXGI_FORMAT_BC5_SNORM:
			case DXGI_FORMAT_BC6H_TYPELESS:
			case DXGI_FORMAT_BC6H_UF16:
			case DXGI_FORMAT_BC6H_SF16:
			case DXGI_FORMAT_BC7_TYPELESS:
			case DXGI_FORMAT_BC7_UNORM:
			case DXGI_FORMAT_BC7_UNORM_SRGB:
				isBC = true; bpb = 16; return true;

			case DXGI_FORMAT_R8_UNORM:
			case DXGI_FORMAT_R8_SNORM:
			case DXGI_FORMAT_A8_UNORM:
				isBC = false; bpb = 1; return true;

			case DXGI_FORMAT_R8G8_UNORM:
			case DXGI_FORMAT_R8G8_SNORM:
			case DXGI_FORMAT_R16_FLOAT:
			case DXGI_FORMAT_R16_UNORM:
			case DXGI_FORMAT_B5G6R5_UNORM:
			case DXGI_FORMAT_B5G5R5A1_UNORM:
			case DXGI_FORMAT_B4G4R4A4_UNORM:
				isBC = false; bpb = 2; return true;

			case DXGI_FORMAT_R8G8B8A8_UNORM:
			case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
			case DXGI_FORMAT_B8G8R8A8_UNORM:
			case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
			case DXGI_FORMAT_B8G8R8X8_UNORM:
			case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
			case DXGI_FORMAT_R10G10B10A2_UNORM:
			case DXGI_FORMAT_R16G16_FLOAT:
			case DXGI_FORMAT_R32_FLOAT:
				isBC = false; bpb = 4; return true;

			case DXGI_FORMAT_R16G16B16A16_FLOAT:
			case DXGI_FORMAT_R16G16B16A16_UNORM:
			case DXGI_FORMAT_R32G32_FLOAT:
				isBC = false; bpb = 8; return true;

			case DXGI_FORMAT_R32G32B32A32_FLOAT:
				isBC = false; bpb = 16; return true;

			default:
				return false;
			}
		}

		enum class ELegacyExpand : uint8_t
		{
			None = 0,
			BGR24_To_RGBA8,
			RGB24_To_RGBA8,
			L8A8_To_RGBA8,
			A4L4_To_RGBA8
		};

		DXGI_FORMAT ResolveDdsFormat(const DDS_PF& pf, ELegacyExpand& outExpand, bool& outIsLuminance)
		{
			outExpand = ELegacyExpand::None;
			outIsLuminance = false;

			if (pf.dwFlags & kDdpfFourCC)
			{
				switch (pf.dwFourCC)
				{
				case Make4CC('D', 'X', 'T', '1'): return DXGI_FORMAT_BC1_UNORM;
				case Make4CC('D', 'X', 'T', '2'):
				case Make4CC('D', 'X', 'T', '3'): return DXGI_FORMAT_BC2_UNORM;
				case Make4CC('D', 'X', 'T', '4'):
				case Make4CC('D', 'X', 'T', '5'): return DXGI_FORMAT_BC3_UNORM;
				case Make4CC('A', 'T', 'I', '1'):
				case Make4CC('B', 'C', '4', 'U'): return DXGI_FORMAT_BC4_UNORM;
				case Make4CC('B', 'C', '4', 'S'): return DXGI_FORMAT_BC4_SNORM;
				case Make4CC('A', 'T', 'I', '2'):
				case Make4CC('B', 'C', '5', 'U'): return DXGI_FORMAT_BC5_UNORM;
				case Make4CC('B', 'C', '5', 'S'): return DXGI_FORMAT_BC5_SNORM;
				case 36:  return DXGI_FORMAT_R16G16B16A16_UNORM;
				case 111: return DXGI_FORMAT_R16_FLOAT;
				case 112: return DXGI_FORMAT_R16G16_FLOAT;
				case 113: return DXGI_FORMAT_R16G16B16A16_FLOAT;
				case 114: return DXGI_FORMAT_R32_FLOAT;
				case 115: return DXGI_FORMAT_R32G32_FLOAT;
				case 116: return DXGI_FORMAT_R32G32B32A32_FLOAT;
				default: return DXGI_FORMAT_UNKNOWN;
				}
			}

			if (pf.dwFlags & kDdpfRgb)
			{
				if (pf.dwRGBBitCount == 32)
				{
					if (pf.dwRBitMask == 0x000000FFu && pf.dwGBitMask == 0x0000FF00u && pf.dwBBitMask == 0x00FF0000u)
						return DXGI_FORMAT_R8G8B8A8_UNORM;
					if (pf.dwRBitMask == 0x00FF0000u && pf.dwGBitMask == 0x0000FF00u && pf.dwBBitMask == 0x000000FFu)
						return (pf.dwFlags & kDdpfAlphaPixels) ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_B8G8R8X8_UNORM;
				}
				else if (pf.dwRGBBitCount == 24)
				{
					outExpand = (pf.dwRBitMask == 0x00FF0000u) ? ELegacyExpand::BGR24_To_RGBA8 : ELegacyExpand::RGB24_To_RGBA8;
					return DXGI_FORMAT_R8G8B8A8_UNORM;
				}
				else if (pf.dwRGBBitCount == 16)
				{
					if (pf.dwRBitMask == 0xF800u && pf.dwGBitMask == 0x07E0u && pf.dwBBitMask == 0x001Fu)
						return DXGI_FORMAT_B5G6R5_UNORM;
					if (pf.dwRBitMask == 0x7C00u && pf.dwGBitMask == 0x03E0u && pf.dwBBitMask == 0x001Fu)
						return DXGI_FORMAT_B5G5R5A1_UNORM;
					if (pf.dwRBitMask == 0x0F00u && pf.dwGBitMask == 0x00F0u && pf.dwBBitMask == 0x000Fu)
						return DXGI_FORMAT_B4G4R4A4_UNORM;
				}
			}

			if (pf.dwFlags & kDdpfLuminance)
			{
				if (pf.dwRGBBitCount == 8)
				{
					if (pf.dwFlags & kDdpfAlphaPixels)
					{
						outExpand = ELegacyExpand::A4L4_To_RGBA8;
						return DXGI_FORMAT_R8G8B8A8_UNORM;
					}
					outIsLuminance = true;
					return DXGI_FORMAT_R8_UNORM;
				}
				if (pf.dwRGBBitCount == 16 && (pf.dwFlags & kDdpfAlphaPixels))
				{
					outExpand = ELegacyExpand::L8A8_To_RGBA8;
					return DXGI_FORMAT_R8G8B8A8_UNORM;
				}
			}

			if (((pf.dwFlags & kDdpfAlpha) || (pf.dwFlags & kDdpfAlphaPixels)) && pf.dwRGBBitCount == 8)
				return DXGI_FORMAT_A8_UNORM;

			return DXGI_FORMAT_UNKNOWN;
		}
	} // namespace

	CDx12Texture::~CDx12Texture()
	{
		auto& dev = CDx12Device::Instance();
		Destroy(dev.IsCreated() ? dev.GetCurrentFrameFenceTarget() : 0);
	}

	void CDx12Texture::Destroy(uint64_t retireFenceValue)
	{
		m_streamOverride.reset();
		if (m_theora)
		{
			xr_delete(m_theora);
			m_theora = nullptr;
		}
		m_videoScratch.clear();
		m_seqFrames.clear();
		m_gifDelaysMs.clear();
		m_gifCurrFrame = 0;
		m_gifTimeAccum = 0;
		m_gifLastTick = 0;

		if (m_srvIndex.IsValid())
		{
			CDx12Device::Instance().GetSrvUavHeap().FreeDeferred(m_srvIndex, retireFenceValue);
			m_srvIndex = {};
		}

		if (m_gpuAlloc.IsValid())
		{
			if (retireFenceValue > 0)
				CDx12Allocator::Instance().DeferRelease(m_gpuAlloc, retireFenceValue);
			else
				m_gpuAlloc.Reset();
		}

		m_width = 0;
		m_height = 0;
		m_mipLevels = 1;
		m_format = DXGI_FORMAT_UNKNOWN;
	}

	bool CDx12Texture::InitFromUploadedResource(SGpuAllocation& alloc, uint32_t width, uint32_t height, uint32_t mipLevels, DXGI_FORMAT fmt)
	{
		auto& dev = CDx12Device::Instance();
		Destroy(dev.IsCreated() ? dev.GetCurrentFrameFenceTarget() : 0);

		ID3D12Device* d3d = dev.GetDevice();
		if (!d3d || !alloc.IsValid() || width == 0 || height == 0)
			return false;

		m_gpuAlloc = alloc;
		alloc.allocation = nullptr;
		alloc.resource = nullptr;
		alloc.sizeBytes = 0;

		m_width = width;
		m_height = height;
		m_mipLevels = std::max(mipLevels, 1u);
		m_format = fmt;
		m_state = EResourceState::ShaderResourceAll;

		m_srvIndex = dev.GetSrvUavHeap().Allocate();
		if (!m_srvIndex.IsValid())
		{
			Destroy(0);
			return false;
		}

		D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = fmt;
		srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
		srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		srvDesc.Texture2D.MostDetailedMip = 0;
		srvDesc.Texture2D.MipLevels = m_mipLevels;
		dev.GetSrvUavHeap().WriteSrv(d3d, m_srvIndex.index, m_gpuAlloc.resource, &srvDesc);
		return true;
	}

	std::atomic<uint32_t> CDx12Texture::s_onDemandTick{ 0 };

	bool CDx12Texture::InitOnDemand(const char* fullPath, const void* ddsBytes, size_t ddsSize)
	{
		uint32_t magic = 0;
		DDS_HDR hdr{};
		if (!ddsBytes || ddsSize < 4 + sizeof(DDS_HDR))
			return false;
		memcpy(&magic, ddsBytes, 4);
		memcpy(&hdr, static_cast<const uint8_t*>(ddsBytes) + 4, sizeof(DDS_HDR));
		if (magic != kDdsMagic || hdr.dwSize != sizeof(DDS_HDR))
			return false;
		m_width = hdr.dwWidth;
		m_height = hdr.dwHeight;
		m_onDemandPath = fullPath;
		return true;
	}

	void CDx12Texture::LoadOnDemand()
	{
		std::lock_guard<std::mutex> lock(m_onDemandMutex);
		if (m_onDemandLoaded.load(std::memory_order_relaxed))
			return;

		bool ok = false;
		if (IReader* r = FS.r_open(m_onDemandPath.c_str()))
		{
			ok = CreateFromDDSMemory(r->pointer(), r->length(), L"xrDX12_Sky");
			FS.r_close(r);
		}
		if (!ok)
		{
			Msg("! [DX12] Failed to load sky '%s'", m_onDemandPath.c_str());
			const uint32_t white = 0xFFFFFFFFu;
			CreateFromMemoryRGBA8(1, 1, &white, L"xrDX12_Sky");
		}
		m_onDemandLastUse.store(s_onDemandTick.load(std::memory_order_relaxed), std::memory_order_relaxed);
		m_onDemandLoaded.store(true, std::memory_order_release);
	}

	bool CDx12Texture::RequestOnDemand(const std::shared_ptr<CDx12Texture>& tex)
	{
		if (tex->m_onDemandPath.empty() || tex->m_onDemandLoaded.load(std::memory_order_acquire))
			return true;
		if (!tex->m_onDemandRequested.exchange(true))
			textures_load_tasks.run([tex]() { tex->LoadOnDemand(); });
		return false;
	}

	void CDx12Texture::ReleaseIfIdle(uint64_t retireFenceValue)
	{
		constexpr uint32_t kIdleFrames = 600;
		if (!m_onDemandLoaded.load(std::memory_order_acquire) ||
			s_onDemandTick.load(std::memory_order_relaxed) - m_onDemandLastUse.load(std::memory_order_relaxed) < kIdleFrames)
			return;

		std::lock_guard<std::mutex> lock(m_onDemandMutex);
		if (!m_onDemandLoaded.load(std::memory_order_acquire) ||
			s_onDemandTick.load(std::memory_order_relaxed) - m_onDemandLastUse.load(std::memory_order_relaxed) < kIdleFrames)
			return;
		m_onDemandLoaded.store(false, std::memory_order_release);
		m_onDemandRequested.store(false, std::memory_order_relaxed);
		const uint32_t w = m_width, h = m_height;
		Destroy(retireFenceValue);
		m_width = w;
		m_height = h;
	}

	ID3D12Resource* CDx12Texture::GetResource() const
	{
		if (auto ov = GetStreamedOverride())
			return ov->m_gpuAlloc.resource;
		if (!m_onDemandPath.empty())
		{
			UseOnDemand();
			std::lock_guard<std::mutex> lock(m_onDemandMutex);
			return m_onDemandLoaded.load(std::memory_order_acquire) ? m_gpuAlloc.resource : nullptr;
		}
		return m_gpuAlloc.resource;
	}

	SDescriptorIndex CDx12Texture::GetActiveSrvIndex() const
	{
		if (auto ov = GetStreamedOverride())
			return ov->GetActiveSrvIndex();
		if (!m_onDemandPath.empty())
		{
			UseOnDemand();
			std::lock_guard<std::mutex> lock(m_onDemandMutex);
			return m_onDemandLoaded.load(std::memory_order_acquire) ? m_srvIndex : SDescriptorIndex{};
		}
		if (!m_seqFrames.empty())
		{
			if (!m_gifDelaysMs.empty() && m_gifDelaysMs.size() == m_seqFrames.size())
			{
				const uint32_t tc = Device.dwTimeContinual;
				if (m_gifLastTick == 0)
					m_gifLastTick = tc;
				m_gifTimeAccum += (tc - m_gifLastTick);
				m_gifLastTick = tc;

				uint32_t delay = std::max(m_gifDelaysMs[m_gifCurrFrame], 10u);
				if (m_gifTimeAccum >= delay)
				{
					constexpr uint32_t kMaxSkip = 10;
					uint32_t skipped = 0;
					do
					{
						m_gifTimeAccum -= delay;
						m_gifCurrFrame = (m_gifCurrFrame + 1u) % static_cast<uint32_t>(m_seqFrames.size());
						delay = std::max(m_gifDelaysMs[m_gifCurrFrame], 10u);
						if (++skipped >= kMaxSkip)
						{
							m_gifTimeAccum = 0;
							break;
						}
					} while (m_gifTimeAccum >= delay);
				}
				return m_seqFrames[m_gifCurrFrame] ? m_seqFrames[m_gifCurrFrame]->GetActiveSrvIndex() : SDescriptorIndex{};
			}

			const uint32_t ms = (m_seqMsPerFrame > 0) ? m_seqMsPerFrame : 100;
			uint32_t idx = Device.dwTimeContinual / ms;
			if (m_seqCycled)
				idx %= static_cast<uint32_t>(m_seqFrames.size());
			else
				idx = std::min(idx, static_cast<uint32_t>(m_seqFrames.size() - 1));
			return m_seqFrames[idx] ? m_seqFrames[idx]->GetActiveSrvIndex() : SDescriptorIndex{};
		}
		return m_srvIndex;
	}

	bool CDx12Texture::CreateFromMemoryRGBA8(uint32_t width, uint32_t height, const void* pixels, const wchar_t* debugName)
	{
		return CreateFromRaw2D(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, pixels, width * 4u, debugName);
	}

	bool CDx12Texture::CreateFromRaw1D(uint32_t width, DXGI_FORMAT fmt, const void* data, uint32_t dataSize, const wchar_t* debugName)
	{
		if (width == 0 || !data || dataSize == 0)
			return false;

		Destroy(0);

		auto& dev = CDx12Device::Instance();
		auto& alloc = CDx12Allocator::Instance();
		ID3D12Device* d3d = dev.GetDevice();
		if (!d3d)
			return false;

		D3D12_RESOURCE_DESC texDesc{};
		texDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE1D;
		texDesc.Width = width;
		texDesc.Height = 1;
		texDesc.DepthOrArraySize = 1;
		texDesc.MipLevels = 1;
		texDesc.Format = fmt;
		texDesc.SampleDesc.Count = 1;
		texDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

		if (!alloc.CreateResource(texDesc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, nullptr, m_gpuAlloc, debugName))
			return false;

		D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
		UINT numRows = 0;
		UINT64 rowSize = 0;
		UINT64 totalBytes = 0;
		d3d->GetCopyableFootprints(&texDesc, 0, 1, 0, &fp, &numRows, &rowSize, &totalBytes);

		SGpuAllocation staging;
		void* mapped = nullptr;
		if (!alloc.CreateStagingBuffer(totalBytes, staging, &mapped))
		{
			m_gpuAlloc.Reset();
			return false;
		}

		const size_t copyBytes = static_cast<size_t>(std::min<UINT64>(dataSize, rowSize));
		memcpy(static_cast<uint8_t*>(mapped) + fp.Offset, data, copyBytes);
		staging.resource->Unmap(0, nullptr);

		m_srvIndex = dev.GetSrvUavHeap().Allocate();
		if (!m_srvIndex.IsValid())
		{
			staging.Reset();
			m_gpuAlloc.Reset();
			return false;
		}

		bool inlineOnFrame = false;
		ID3D12GraphicsCommandList* cmd = dev.BeginUploadCommands(inlineOnFrame);
		if (!cmd)
		{
			dev.GetSrvUavHeap().FreeDeferred(m_srvIndex, 0);
			m_srvIndex = {};
			staging.Reset();
			m_gpuAlloc.Reset();
			return false;
		}
		dev.QueueTransition(cmd, m_gpuAlloc.resource, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
		dev.FlushBarriers(cmd);

		D3D12_TEXTURE_COPY_LOCATION dstLoc{};
		dstLoc.pResource = m_gpuAlloc.resource;
		dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		dstLoc.SubresourceIndex = 0;

		D3D12_TEXTURE_COPY_LOCATION srcLoc{};
		srcLoc.pResource = staging.resource;
		srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
		srcLoc.PlacedFootprint = fp;

		cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
		dev.TransitionTexture(cmd, m_gpuAlloc.resource, EResourceState::CopyDst, EResourceState::ShaderResourceAll);
		dev.FlushBarriers(cmd);
		dev.EndUploadCommands(inlineOnFrame, staging, totalBytes);

		D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
		srv.Format = fmt;
		srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE1D;
		srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		srv.Texture1D.MipLevels = 1;
		dev.GetSrvUavHeap().WriteSrv(d3d, m_srvIndex.index, m_gpuAlloc.resource, &srv);

		m_width = width;
		m_height = 1;
		m_mipLevels = 1;
		m_format = fmt;
		m_state = EResourceState::ShaderResourceAll;
		return true;
	}

	bool CDx12Texture::CreateFromRaw2D(uint32_t width, uint32_t height, DXGI_FORMAT fmt, const void* pixels, uint32_t rowPitch, const wchar_t* debugName)
	{
		if (width == 0 || height == 0 || !pixels || rowPitch == 0)
			return false;

		Destroy(0);

		auto& dev = CDx12Device::Instance();
		auto& alloc = CDx12Allocator::Instance();
		ID3D12Device* d3d = dev.GetDevice();
		if (!d3d)
			return false;

		D3D12_RESOURCE_DESC texDesc{};
		texDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		texDesc.Width = width;
		texDesc.Height = height;
		texDesc.DepthOrArraySize = 1;
		texDesc.MipLevels = 1;
		texDesc.Format = fmt;
		texDesc.SampleDesc.Count = 1;
		texDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

		if (!alloc.CreateResource(texDesc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, nullptr, m_gpuAlloc, debugName))
			return false;

		D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
		UINT numRows = 0;
		UINT64 rowSize = 0;
		UINT64 totalBytes = 0;
		d3d->GetCopyableFootprints(&texDesc, 0, 1, 0, &fp, &numRows, &rowSize, &totalBytes);

		SGpuAllocation staging;
		void* mapped = nullptr;
		if (!alloc.CreateStagingBuffer(totalBytes, staging, &mapped))
		{
			m_gpuAlloc.Reset();
			return false;
		}

		const uint8_t* src = static_cast<const uint8_t*>(pixels);
		uint8_t* dst = static_cast<uint8_t*>(mapped) + fp.Offset;
		const size_t copyBytes = static_cast<size_t>(std::min<UINT64>(rowPitch, rowSize));
		for (uint32_t y = 0; y < height; ++y)
			memcpy(dst + size_t(y) * fp.Footprint.RowPitch, src + size_t(y) * rowPitch, copyBytes);
		staging.resource->Unmap(0, nullptr);

		m_srvIndex = dev.GetSrvUavHeap().Allocate();
		if (!m_srvIndex.IsValid())
		{
			staging.Reset();
			m_gpuAlloc.Reset();
			return false;
		}

		bool inlineOnFrame = false;
		ID3D12GraphicsCommandList* cmd = dev.BeginUploadCommands(inlineOnFrame);
		if (!cmd)
		{
			dev.GetSrvUavHeap().FreeDeferred(m_srvIndex, 0);
			m_srvIndex = {};
			staging.Reset();
			m_gpuAlloc.Reset();
			return false;
		}
		dev.QueueTransition(cmd, m_gpuAlloc.resource, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
		dev.FlushBarriers(cmd);
		D3D12_TEXTURE_COPY_LOCATION dstLoc{};
		dstLoc.pResource = m_gpuAlloc.resource;
		dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		dstLoc.SubresourceIndex = 0;

		D3D12_TEXTURE_COPY_LOCATION srcLoc{};
		srcLoc.pResource = staging.resource;
		srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
		srcLoc.PlacedFootprint = fp;

		cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
		dev.TransitionTexture(cmd, m_gpuAlloc.resource, EResourceState::CopyDst, EResourceState::ShaderResourceAll);
		dev.FlushBarriers(cmd);
		dev.EndUploadCommands(inlineOnFrame, staging, totalBytes);

		D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
		srv.Format = fmt;
		srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
		srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		srv.Texture2D.MipLevels = 1;
		dev.GetSrvUavHeap().WriteSrv(d3d, m_srvIndex.index, m_gpuAlloc.resource, &srv);

		m_width = width;
		m_height = height;
		m_mipLevels = 1;
		m_format = fmt;
		m_state = EResourceState::ShaderResourceAll;
		return true;
	}

	bool CDx12Texture::CreateFromRaw3D(uint32_t width, uint32_t height, uint32_t depth, DXGI_FORMAT fmt, const void* data, uint32_t rowPitch, uint32_t slicePitch, const wchar_t* debugName)
	{
		if (width == 0 || height == 0 || depth == 0 || !data || rowPitch == 0)
			return false;

		Destroy(0);

		auto& dev = CDx12Device::Instance();
		auto& alloc = CDx12Allocator::Instance();
		ID3D12Device* d3d = dev.GetDevice();
		if (!d3d)
			return false;

		D3D12_RESOURCE_DESC texDesc{};
		texDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
		texDesc.Width = width;
		texDesc.Height = height;
		texDesc.DepthOrArraySize = static_cast<UINT16>(depth);
		texDesc.MipLevels = 1;
		texDesc.Format = fmt;
		texDesc.SampleDesc.Count = 1;
		texDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

		if (!alloc.CreateResource(texDesc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, nullptr, m_gpuAlloc, debugName))
			return false;

		D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
		UINT numRows = 0;
		UINT64 rowSize = 0;
		UINT64 totalBytes = 0;
		d3d->GetCopyableFootprints(&texDesc, 0, 1, 0, &fp, &numRows, &rowSize, &totalBytes);

		SGpuAllocation staging;
		void* mapped = nullptr;
		if (!alloc.CreateStagingBuffer(totalBytes, staging, &mapped))
		{
			m_gpuAlloc.Reset();
			return false;
		}

		const uint8_t* src = static_cast<const uint8_t*>(data);
		uint8_t* dst = static_cast<uint8_t*>(mapped) + fp.Offset;
		const size_t copyBytes = static_cast<size_t>(std::min<UINT64>(rowPitch, rowSize));
		const size_t dstSlicePitch = size_t(fp.Footprint.RowPitch) * size_t(numRows);
		for (uint32_t z = 0; z < depth; ++z)
		{
			const uint8_t* srcSlice = src + size_t(z) * slicePitch;
			uint8_t* dstSlice = dst + size_t(z) * dstSlicePitch;
			for (uint32_t y = 0; y < height; ++y)
				memcpy(dstSlice + size_t(y) * fp.Footprint.RowPitch, srcSlice + size_t(y) * rowPitch, copyBytes);
		}
		staging.resource->Unmap(0, nullptr);

		m_srvIndex = dev.GetSrvUavHeap().Allocate();
		if (!m_srvIndex.IsValid())
		{
			staging.Reset();
			m_gpuAlloc.Reset();
			return false;
		}

		bool inlineOnFrame = false;
		ID3D12GraphicsCommandList* cmd = dev.BeginUploadCommands(inlineOnFrame);
		if (!cmd)
		{
			dev.GetSrvUavHeap().FreeDeferred(m_srvIndex, 0);
			m_srvIndex = {};
			staging.Reset();
			m_gpuAlloc.Reset();
			return false;
		}
		dev.QueueTransition(cmd, m_gpuAlloc.resource, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
		dev.FlushBarriers(cmd);
		D3D12_TEXTURE_COPY_LOCATION dstLoc{};
		dstLoc.pResource = m_gpuAlloc.resource;
		dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		dstLoc.SubresourceIndex = 0;

		D3D12_TEXTURE_COPY_LOCATION srcLoc{};
		srcLoc.pResource = staging.resource;
		srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
		srcLoc.PlacedFootprint = fp;

		cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
		dev.TransitionTexture(cmd, m_gpuAlloc.resource, EResourceState::CopyDst, EResourceState::ShaderResourceAll);
		dev.FlushBarriers(cmd);
		dev.EndUploadCommands(inlineOnFrame, staging, totalBytes);

		D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
		srv.Format = fmt;
		srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
		srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		srv.Texture3D.MipLevels = 1;
		dev.GetSrvUavHeap().WriteSrv(d3d, m_srvIndex.index, m_gpuAlloc.resource, &srv);

		m_width = width;
		m_height = height;
		m_mipLevels = 1;
		m_format = fmt;
		m_state = EResourceState::ShaderResourceAll;
		return true;
	}

	bool CDx12Texture::CreateFromDDSMemory(const void* ddsBytes, size_t ddsSize, const wchar_t* debugName)
	{
		if (!ddsBytes || ddsSize < 4 + sizeof(DDS_HDR))
			return false;

		const uint8_t* bytes = static_cast<const uint8_t*>(ddsBytes);
		uint32_t magic = 0;
		memcpy(&magic, bytes, 4);
		if (magic != kDdsMagic)
		{
			// Fallback for mod textures saved as PNG/JPG/BMP with a .dds extension (e.g. item icons/skins)
			using Microsoft::WRL::ComPtr;
			ComPtr<IWICImagingFactory> factory;
			if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))))
			{
				ComPtr<IWICStream> stream;
				if (SUCCEEDED(factory->CreateStream(&stream)) &&
					SUCCEEDED(stream->InitializeFromMemory(const_cast<BYTE*>(bytes), static_cast<DWORD>(ddsSize))))
				{
					ComPtr<IWICBitmapDecoder> decoder;
					ComPtr<IWICBitmapFrameDecode> frame;
					ComPtr<IWICFormatConverter> conv;
					UINT w = 0, h = 0;
					if (SUCCEEDED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) &&
						SUCCEEDED(decoder->GetFrame(0, &frame)) &&
						SUCCEEDED(frame->GetSize(&w, &h)) && w > 0 && h > 0 &&
						SUCCEEDED(factory->CreateFormatConverter(&conv)) &&
						SUCCEEDED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
					{
						std::vector<uint8_t> rgba(size_t(w) * h * 4u);
						if (SUCCEEDED(conv->CopyPixels(nullptr, w * 4u, static_cast<UINT>(rgba.size()), rgba.data())))
							return CreateFromMemoryRGBA8(w, h, rgba.data(), debugName);
					}
				}
			}
			return false;
		}

		DDS_HDR hdr{};
		memcpy(&hdr, bytes + 4, sizeof(DDS_HDR));
		if (hdr.dwSize != sizeof(DDS_HDR) || hdr.dwWidth == 0 || hdr.dwHeight == 0)
			return false;

		if (hdr.dwCaps2 & kDdsCaps2Volume)
			return false; // 3D DDS handled in Sprint 13.2+

		size_t dataOffset = 4 + sizeof(DDS_HDR);
		DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
		ELegacyExpand expand = ELegacyExpand::None;
		bool isLuminance = false;
		uint32_t arraySize = 1;
		bool isCube = (hdr.dwCaps2 & kDdsCaps2Cubemap) != 0;

		if ((hdr.ddspf.dwFlags & kDdpfFourCC) && hdr.ddspf.dwFourCC == Make4CC('D', 'X', '1', '0'))
		{
			if (ddsSize < dataOffset + sizeof(DDS_DXT10))
				return false;
			DDS_DXT10 d10{};
			memcpy(&d10, bytes + dataOffset, sizeof(DDS_DXT10));
			dataOffset += sizeof(DDS_DXT10);
			fmt = d10.dxgiFormat;
			arraySize = std::max(d10.arraySize, 1u);
			if (d10.miscFlag & 0x4u) // D3D11_RESOURCE_MISC_TEXTURECUBE
			{
				isCube = true;
				arraySize *= 6;
			}
		}
		else
		{
			fmt = ResolveDdsFormat(hdr.ddspf, expand, isLuminance);
			if (isCube && (hdr.dwCaps2 & kDdsCaps2CubemapAllFaces) == kDdsCaps2CubemapAllFaces)
				arraySize = 6;
			else
				isCube = false;
		}

		bool isBC = false;
		uint32_t bpb = 0;
		if (fmt == DXGI_FORMAT_UNKNOWN || !GetFormatMetrics(fmt, isBC, bpb))
			return false;

		uint32_t origMipCount = std::max(hdr.dwMipMapCount, 1u);
		// Validate max legal mip count for dimensions
		uint32_t maxDim = std::max(hdr.dwWidth, hdr.dwHeight);
		uint32_t maxLegalMips = 1;
		while (maxDim > 1) { maxDim >>= 1; ++maxLegalMips; }
		origMipCount = std::min(origMipCount, maxLegalMips);

		Destroy(0);

		auto& dev = CDx12Device::Instance();
		auto& alloc = CDx12Allocator::Instance();
		ID3D12Device* d3d = dev.GetDevice();
		if (!d3d)
			return false;

		// VRAM-budget automatic mip-cap guard for huge 4K/8K mod textures (prevents WDDM PCIe eviction)
		uint32_t skipMips = 0;
		if (!isCube && origMipCount > 1 && std::max(hdr.dwWidth, hdr.dwHeight) >= 1024u)
		{
			extern int psTextureLOD;
			uint32_t maxDimCap = 4096u; // Always step 8K atlases down to 4K (-75% VRAM per texture)
			static std::atomic<uint64_t> s_lastVramQueryTick{ 0 };
			static std::atomic<uint64_t> s_cachedVramUsed{ 0 };
			static std::atomic<uint64_t> s_cachedVramBudget{ 0 };
			const uint64_t nowTick = GetTickCount64();
			const uint64_t prevTick = s_lastVramQueryTick.load(std::memory_order_relaxed);
			uint64_t vramUsed = s_cachedVramUsed.load(std::memory_order_relaxed);
			uint64_t vramBudget = s_cachedVramBudget.load(std::memory_order_relaxed);
			if (vramBudget == 0 || (nowTick - prevTick) >= 250ull)
			{
				dev.QueryVramPressure(vramUsed, vramBudget);
				s_cachedVramUsed.store(vramUsed, std::memory_order_relaxed);
				s_cachedVramBudget.store(vramBudget, std::memory_order_relaxed);
				s_lastVramQueryTick.store(nowTick, std::memory_order_relaxed);
			}
			if (vramBudget > 0)
			{
				const double pct = double(vramUsed) / double(vramBudget);
				if (pct >= 0.90)
					maxDimCap = 1024u;
				else if (pct >= 0.80)
					maxDimCap = 2048u;
			}

			uint32_t desiredSkip = static_cast<uint32_t>(std::clamp(psTextureLOD, 0, 4));
			uint32_t curW = hdr.dwWidth;
			uint32_t curH = hdr.dwHeight;
			while (skipMips < origMipCount - 1 && (curW >> 1) >= 4u && (curH >> 1) >= 4u)
			{
				const bool needForLod = (skipMips < desiredSkip) && std::max(curW, curH) > 512u;
				const bool needForCap = (curW > maxDimCap || curH > maxDimCap);
				if (!needForLod && !needForCap)
					break;
				curW >>= 1;
				curH >>= 1;
				++skipMips;
			}

			if (skipMips > 0)
			{
				static std::atomic<uint32_t> s_mipCapLogs{ 0 };
				const uint32_t n = s_mipCapLogs.fetch_add(1, std::memory_order_relaxed) + 1;
				if (n <= 12 || (n % 250u) == 0u)
				{
					Msg("* [DX12 VRAM] Mip-capped #%u (%ux%u -> %ux%u, skip=%u, vram=%llu/%lluMB)",
						n, hdr.dwWidth, hdr.dwHeight, curW, curH, skipMips,
						static_cast<unsigned long long>(vramUsed >> 20),
						static_cast<unsigned long long>(vramBudget >> 20));
				}
			}
		}

		const uint32_t effWidth = std::max(hdr.dwWidth >> skipMips, 1u);
		const uint32_t effHeight = std::max(hdr.dwHeight >> skipMips, 1u);
		const uint32_t mipCount = origMipCount - skipMips;

		D3D12_RESOURCE_DESC texDesc{};
		texDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		texDesc.Width = effWidth;
		texDesc.Height = effHeight;
		texDesc.DepthOrArraySize = static_cast<UINT16>(arraySize);
		texDesc.MipLevels = static_cast<UINT16>(mipCount);
		texDesc.Format = fmt;
		texDesc.SampleDesc.Count = 1;
		texDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

		if (!alloc.CreateResource(texDesc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, nullptr, m_gpuAlloc, debugName))
			return false;

		const uint32_t totalSubresources = mipCount * arraySize;
		std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints(totalSubresources);
		std::vector<UINT> numRows(totalSubresources);
		std::vector<UINT64> rowSizes(totalSubresources);
		UINT64 totalBytes = 0;
		d3d->GetCopyableFootprints(&texDesc, 0, totalSubresources, 0, footprints.data(), numRows.data(), rowSizes.data(), &totalBytes);

		SGpuAllocation staging;
		void* mapped = nullptr;
		if (!alloc.CreateStagingBuffer(totalBytes, staging, &mapped))
		{
			m_gpuAlloc.Reset();
			return false;
		}

		size_t srcCursor = dataOffset;
		uint8_t* dstBase = static_cast<uint8_t*>(mapped);
		bool ok = true;

		for (uint32_t slice = 0; slice < arraySize && ok; ++slice)
		{
			uint32_t mw = hdr.dwWidth;
			uint32_t mh = hdr.dwHeight;

			// Skip top mip levels in DDS payload if VRAM/LOD mip-cap is active
			for (uint32_t sk = 0; sk < skipMips; ++sk)
			{
				size_t skipBytes = 0;
				if (expand == ELegacyExpand::None)
				{
					const uint32_t srcRowPitch = isBC
						? (std::max(1u, (mw + 3u) / 4u) * bpb)
						: (mw * bpb);
					const uint32_t srcRows = isBC ? std::max(1u, (mh + 3u) / 4u) : mh;
					skipBytes = size_t(srcRowPitch) * srcRows;
				}
				else if (expand == ELegacyExpand::BGR24_To_RGBA8 || expand == ELegacyExpand::RGB24_To_RGBA8)
					skipBytes = size_t(mw) * 3u * mh;
				else if (expand == ELegacyExpand::L8A8_To_RGBA8)
					skipBytes = size_t(mw) * 2u * mh;
				else
					skipBytes = size_t(mw) * mh;

				if (srcCursor + skipBytes > ddsSize)
				{
					ok = false;
					break;
				}
				srcCursor += skipBytes;
				mw = std::max(mw >> 1, 1u);
				mh = std::max(mh >> 1, 1u);
			}
			if (!ok)
				break;

			for (uint32_t mip = 0; mip < mipCount; ++mip)
			{
				const uint32_t subIdx = slice * mipCount + mip;
				const auto& fp = footprints[subIdx];
				const uint32_t rows = numRows[subIdx];
				uint8_t* dstSub = dstBase + fp.Offset;

				if (expand == ELegacyExpand::None)
				{
					const uint32_t srcRowPitch = isBC
						? (std::max(1u, (mw + 3u) / 4u) * bpb)
						: (mw * bpb);
					const size_t srcSubBytes = size_t(srcRowPitch) * rows;
					if (srcCursor + srcSubBytes > ddsSize)
					{
						ok = false;
						break;
					}
					const uint32_t copyBytes = std::min<uint32_t>(srcRowPitch, static_cast<uint32_t>(rowSizes[subIdx]));
					for (uint32_t r = 0; r < rows; ++r)
						memcpy(dstSub + size_t(r) * fp.Footprint.RowPitch, bytes + srcCursor + size_t(r) * srcRowPitch, copyBytes);
					srcCursor += srcSubBytes;
				}
				else if (expand == ELegacyExpand::BGR24_To_RGBA8 || expand == ELegacyExpand::RGB24_To_RGBA8)
				{
					const size_t srcRowBytes = size_t(mw) * 3;
					if (srcCursor + srcRowBytes * mh > ddsSize)
					{
						ok = false;
						break;
					}
					for (uint32_t y = 0; y < mh; ++y)
					{
						const uint8_t* sRow = bytes + srcCursor + size_t(y) * srcRowBytes;
						uint8_t* dRow = dstSub + size_t(y) * fp.Footprint.RowPitch;
						for (uint32_t x = 0; x < mw; ++x)
						{
							if (expand == ELegacyExpand::BGR24_To_RGBA8)
							{
								dRow[x * 4 + 0] = sRow[x * 3 + 2];
								dRow[x * 4 + 1] = sRow[x * 3 + 1];
								dRow[x * 4 + 2] = sRow[x * 3 + 0];
							}
							else
							{
								dRow[x * 4 + 0] = sRow[x * 3 + 0];
								dRow[x * 4 + 1] = sRow[x * 3 + 1];
								dRow[x * 4 + 2] = sRow[x * 3 + 2];
							}
							dRow[x * 4 + 3] = 255;
						}
					}
					srcCursor += srcRowBytes * mh;
				}
				else if (expand == ELegacyExpand::A4L4_To_RGBA8)
				{
					const size_t srcRowBytes = size_t(mw);
					if (srcCursor + srcRowBytes * mh > ddsSize)
					{
						ok = false;
						break;
					}
					for (uint32_t y = 0; y < mh; ++y)
					{
						const uint8_t* sRow = bytes + srcCursor + size_t(y) * srcRowBytes;
						uint8_t* dRow = dstSub + size_t(y) * fp.Footprint.RowPitch;
						for (uint32_t x = 0; x < mw; ++x)
						{
							const uint8_t lum = static_cast<uint8_t>((sRow[x] & 0x0Fu) * 17u);
							const uint8_t a   = static_cast<uint8_t>(((sRow[x] >> 4u) & 0x0Fu) * 17u);
							dRow[x * 4 + 0] = lum;
							dRow[x * 4 + 1] = lum;
							dRow[x * 4 + 2] = lum;
							dRow[x * 4 + 3] = a;
						}
					}
					srcCursor += srcRowBytes * mh;
				}
				else if (expand == ELegacyExpand::L8A8_To_RGBA8)
				{
					const size_t srcRowBytes = size_t(mw) * 2;
					if (srcCursor + srcRowBytes * mh > ddsSize)
					{
						ok = false;
						break;
					}
					for (uint32_t y = 0; y < mh; ++y)
					{
						const uint8_t* sRow = bytes + srcCursor + size_t(y) * srcRowBytes;
						uint8_t* dRow = dstSub + size_t(y) * fp.Footprint.RowPitch;
						for (uint32_t x = 0; x < mw; ++x)
						{
							const uint8_t lum = sRow[x * 2 + 0];
							const uint8_t a = sRow[x * 2 + 1];
							dRow[x * 4 + 0] = lum;
							dRow[x * 4 + 1] = lum;
							dRow[x * 4 + 2] = lum;
							dRow[x * 4 + 3] = a;
						}
					}
					srcCursor += srcRowBytes * mh;
				}

				mw = std::max(mw >> 1, 1u);
				mh = std::max(mh >> 1, 1u);
			}
		}

		staging.resource->Unmap(0, nullptr);
		if (!ok)
		{
			staging.Reset();
			m_gpuAlloc.Reset();
			return false;
		}

		m_srvIndex = dev.GetSrvUavHeap().Allocate();
		if (!m_srvIndex.IsValid())
		{
			staging.Reset();
			m_gpuAlloc.Reset();
			return false;
		}

		bool inlineOnFrame = false;
		ID3D12GraphicsCommandList* cmd = dev.BeginUploadCommands(inlineOnFrame);
		if (!cmd)
		{
			dev.GetSrvUavHeap().FreeDeferred(m_srvIndex, 0);
			m_srvIndex = {};
			staging.Reset();
			m_gpuAlloc.Reset();
			return false;
		}
		dev.QueueTransition(cmd, m_gpuAlloc.resource, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
		dev.FlushBarriers(cmd);
		for (uint32_t subIdx = 0; subIdx < totalSubresources; ++subIdx)
		{
			D3D12_TEXTURE_COPY_LOCATION dstLoc{};
			dstLoc.pResource = m_gpuAlloc.resource;
			dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
			dstLoc.SubresourceIndex = subIdx;

			D3D12_TEXTURE_COPY_LOCATION srcLoc{};
			srcLoc.pResource = staging.resource;
			srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
			srcLoc.PlacedFootprint = footprints[subIdx];

			cmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
		}
		dev.TransitionTexture(cmd, m_gpuAlloc.resource, EResourceState::CopyDst, EResourceState::ShaderResourceAll);
		dev.FlushBarriers(cmd);
		dev.EndUploadCommands(inlineOnFrame, staging, totalBytes);

		D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = fmt;
		if (fmt == DXGI_FORMAT_A8_UNORM)
		{
			// Legacy 8-bit alpha-only fonts (DDPF_ALPHA): broadcast (1, 1, 1, A) so UI tint works cleanly
			srvDesc.Shader4ComponentMapping = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(
				D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1,
				D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1,
				D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1,
				D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_3);
		}
		else if (isLuminance && fmt == DXGI_FORMAT_R8_UNORM)
		{
			// Legacy 8-bit luminance (DDPF_LUMINANCE): broadcast (L, L, L, 1)
			srvDesc.Shader4ComponentMapping = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(
				D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0,
				D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0,
				D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0,
				D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1);
		}
		else
		{
			srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		}
		if (isCube)
		{
			srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
			srvDesc.TextureCube.MipLevels = mipCount;
		}
		else
		{
			srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
			srvDesc.Texture2D.MipLevels = mipCount;
		}
		dev.GetSrvUavHeap().WriteSrv(d3d, m_srvIndex.index, m_gpuAlloc.resource, &srvDesc);

		m_width = effWidth;
		m_height = effHeight;
		m_mipLevels = mipCount;
		m_format = fmt;
		m_state = EResourceState::ShaderResourceAll;
		return true;
	}

	bool CDx12Texture::CreateFromTheora(const char* ogmFullPath)
	{
		if (!ogmFullPath || !ogmFullPath[0])
			return false;

		Destroy(0);

		CTheoraSurface* theora = xr_new<CTheoraSurface>();
		if (!theora->Load(ogmFullPath))
		{
			xr_delete(theora);
			return false;
		}

		theora->Play(TRUE, Device.dwTimeContinual);

		const uint32_t texW = theora->Width(true);
		const uint32_t texH = theora->Height(true);
		if (texW == 0 || texH == 0)
		{
			xr_delete(theora);
			return false;
		}

		auto& dev = CDx12Device::Instance();
		auto& alloc = CDx12Allocator::Instance();
		ID3D12Device* d3d = dev.GetDevice();
		if (!d3d)
		{
			xr_delete(theora);
			return false;
		}

		D3D12_RESOURCE_DESC texDesc{};
		texDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		texDesc.Width = texW;
		texDesc.Height = texH;
		texDesc.DepthOrArraySize = 1;
		texDesc.MipLevels = 1;
		texDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		texDesc.SampleDesc.Count = 1;
		texDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

		if (!alloc.CreateResource(texDesc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, nullptr, m_gpuAlloc, L"xrDX12_TheoraVideo"))
		{
			xr_delete(theora);
			return false;
		}

		m_srvIndex = dev.GetSrvUavHeap().Allocate();
		if (!m_srvIndex.IsValid())
		{
			m_gpuAlloc.Reset();
			xr_delete(theora);
			return false;
		}

		D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = texDesc.Format;
		srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
		srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
		srvDesc.Texture2D.MipLevels = 1;
		dev.GetSrvUavHeap().WriteSrv(d3d, m_srvIndex.index, m_gpuAlloc.resource, &srvDesc);

		m_theora = theora;
		m_videoTexW = texW;
		m_videoTexH = texH;
		m_width = theora->Width(true);
		m_height = theora->Height(true);
		m_mipLevels = 1;
		m_format = texDesc.Format;
		m_state = EResourceState::Undefined;
		m_videoScratch.assign(size_t(texW) * texH, 0xFF000000u);
		return true;
	}

	bool CDx12Texture::CreateFromSequence(const std::vector<std::shared_ptr<CDx12Texture>>& frames, uint32_t msPerFrame, bool cycled)
	{
		if (frames.empty())
			return false;

		Destroy(0);
		m_seqFrames = frames;
		m_seqMsPerFrame = std::max(msPerFrame, 1u);
		m_seqCycled = cycled;
		m_width = frames[0]->GetWidth();
		m_height = frames[0]->GetHeight();
		m_format = frames[0]->GetFormat();
		return true;
	}

	void CDx12Texture::UpdateDynamic(ID3D12GraphicsCommandList* cmdList, uint32_t frameSlot)
	{
		if (!m_theora || !cmdList || !m_gpuAlloc.resource)
			return;

		if (m_videoLastUploadedFrame == Device.dwFrame)
			return;

		const uint32_t t = (m_videoSyncTime != 0xFFFFFFFFu) ? m_videoSyncTime : Device.dwTimeContinual;
		if (!m_theora->Update(t) && m_videoLastUploadedFrame != 0xFFFFFFFFu)
			return;

		int pos = 0;
		m_theora->DecompressFrame(m_videoScratch.data(), 0, pos);

		auto& dev = CDx12Device::Instance();
		D3D12_RESOURCE_DESC desc = m_gpuAlloc.resource->GetDesc();
		D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
		UINT numRows = 0;
		UINT64 rowSize = 0;
		UINT64 totalBytes = 0;
		dev.GetDevice()->GetCopyableFootprints(&desc, 0, 1, 0, &fp, &numRows, &rowSize, &totalBytes);

		SUploadSlice slice = CDx12Allocator::Instance().AllocateUpload(frameSlot, totalBytes, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
		if (!slice.IsValid())
			return;

		uint8_t* dst = static_cast<uint8_t*>(slice.cpuPtr);
		const uint8_t* src = reinterpret_cast<const uint8_t*>(m_videoScratch.data());
		for (uint32_t y = 0; y < m_videoTexH; ++y)
			memcpy(dst + size_t(y) * fp.Footprint.RowPitch, src + size_t(y) * m_videoTexW * 4, m_videoTexW * 4);

		fp.Offset = slice.offset;

		dev.TransitionTexture(cmdList, m_gpuAlloc.resource, m_state, EResourceState::CopyDst);
		dev.FlushBarriers(cmdList);

		D3D12_TEXTURE_COPY_LOCATION dstLoc{};
		dstLoc.pResource = m_gpuAlloc.resource;
		dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		dstLoc.SubresourceIndex = 0;

		D3D12_TEXTURE_COPY_LOCATION srcLoc{};
		srcLoc.pResource = slice.resource;
		srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
		srcLoc.PlacedFootprint = fp;

		cmdList->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
		dev.TransitionTexture(cmdList, m_gpuAlloc.resource, EResourceState::CopyDst, EResourceState::ShaderResourcePS);
		dev.FlushBarriers(cmdList);
		m_state = EResourceState::ShaderResourcePS;
		m_videoLastUploadedFrame = Device.dwFrame;
	}

	bool CDx12Texture::CreateFromGif(const char* gifFullPath)
	{
		if (!gifFullPath || !gifFullPath[0])
			return false;

		Destroy(0);

		CGIFResource res;
		if (!res.Load(gifFullPath))
			return false;

		const xr_vector<CGIFResource::Image>& images = res.GetImages();
		if (images.empty())
			return false;

		const uint32_t w = res.GetWidth();
		const uint32_t h = res.GetHeight();
		if (w == 0 || h == 0)
			return false;

		std::vector<std::shared_ptr<CDx12Texture>> frames;
		std::vector<uint32_t> delays;
		frames.reserve(images.size());
		delays.reserve(images.size());

		for (const CGIFResource::Image& img : images)
		{
			if (!img.data)
				continue;
			auto frameTex = std::make_shared<CDx12Texture>();
			if (!frameTex->CreateFromMemoryRGBA8(w, h, img.data, L"xrDX12_GifFrame"))
				continue;
			frames.push_back(std::move(frameTex));
			delays.push_back(std::max<uint32_t>(img.delay, 10u));
		}

		if (frames.empty())
			return false;

		m_seqFrames = std::move(frames);
		m_gifDelaysMs = std::move(delays);
		m_seqMsPerFrame = m_gifDelaysMs[0];
		m_seqCycled = true;
		m_gifCurrFrame = 0;
		m_gifTimeAccum = 0;
		m_gifLastTick = Device.dwTimeContinual;
		m_width = w;
		m_height = h;
		m_mipLevels = 1;
		m_format = DXGI_FORMAT_R8G8B8A8_UNORM;
		return true;
	}

	bool CDx12Texture::VideoIsPlaying() const
	{
		return m_theora ? (m_theora->IsPlaying() != FALSE) : false;
	}

	void CDx12Texture::VideoSync(uint32_t timeMs)
	{
		m_videoSyncTime = timeMs;
	}

	void CDx12Texture::VideoPlay(bool looped, uint32_t timeMs)
	{
		if (!m_theora)
			return;
		m_theora->Play(looped ? TRUE : FALSE, (timeMs != 0xFFFFFFFFu) ? timeMs : Device.dwTimeContinual);
	}

	void CDx12Texture::VideoStop()
	{
		if (m_theora)
			m_theora->Stop();
	}

	// =========================================================================
	// CDx12TextureManager
	// =========================================================================

	CDx12TextureManager& CDx12TextureManager::Instance()
	{
		static CDx12TextureManager s_instance;
		return s_instance;
	}

	std::string CDx12TextureManager::NormalizeName(const char* name)
	{
		if (!name || !name[0])
			return "";

		std::string s(name);
		for (char& c : s)
		{
			if (c == '/') c = '\\';
			c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		}

		// Trim whitespace
		while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
		size_t start = 0;
		while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
		if (start > 0) s.erase(0, start);

		// Strip .dds / .tga / .ogm / .seq / .gif extension if caller included one
		const size_t dot = s.rfind('.');
		if (dot != std::string::npos)
		{
			const std::string ext = s.substr(dot);
			if (ext == ".dds" || ext == ".tga" || ext == ".ogm" || ext == ".seq" || ext == ".gif")
				s.resize(dot);
		}
		return s;
	}

	bool CDx12TextureManager::Init()
	{
		Shutdown();
		m_whiteTex = std::make_shared<CDx12Texture>();
		const uint32_t whitePixel = 0xFFFFFFFFu;
		if (!m_whiteTex->CreateFromMemoryRGBA8(1, 1, &whitePixel, L"xrDX12_White1x1"))
			return false;

		m_greyTex = std::make_shared<CDx12Texture>();
		const uint32_t greyPixel = 0x80808080u;
		return m_greyTex->CreateFromMemoryRGBA8(1, 1, &greyPixel, L"xrDX12_Grey1x1");
	}

	std::shared_ptr<CDx12Texture> CDx12TextureManager::GetFallbackForKey(const std::string& key) const
	{
		auto endsWith = [&](const char* suffix) -> bool
		{
			const size_t slen = strlen(suffix);
			return key.size() >= slen && key.compare(key.size() - slen, slen, suffix) == 0;
		};
		if (m_greyTex && (endsWith("_bump#") || endsWith("_bump") || endsWith("_height")))
		{
			static std::atomic<uint32_t> s_bumpFallbackCount{ 0 };
			const uint32_t n = s_bumpFallbackCount.fetch_add(1, std::memory_order_relaxed) + 1;
			if (n <= 25)
				Msg("! [DX12] Missing/fallback bump texture #%u: '%s' -> 1x1 grey", n, key.c_str());
			return m_greyTex;
		}
		return m_whiteTex;
	}

	void CDx12TextureManager::UnloadLevelTextures()
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		const uint64_t retireFence = CDx12Device::Instance().GetCurrentFrameFenceTarget();
		for (const std::string& key : m_levelKeys)
		{
			auto it = m_cache.find(key);
			if (it != m_cache.end())
			{
				if (it->second && it->second != m_whiteTex && it->second != m_greyTex)
					it->second->Destroy(retireFence);
				m_cache.erase(it);
			}
		}
		m_levelKeys.clear();
	}

	void CDx12TextureManager::ReleaseIdleSkies()
	{
		CDx12Texture::AdvanceOnDemandTick();
		std::lock_guard<std::mutex> lock(m_mutex);
		const uint64_t retireFence = CDx12Device::Instance().GetCurrentFrameFenceTarget();
		m_skies.erase(
			std::remove_if(m_skies.begin(), m_skies.end(),
				[retireFence](const std::weak_ptr<CDx12Texture>& w)
				{
					auto t = w.lock();
					if (!t)
						return true;
					t->ReleaseIfIdle(retireFence);
					return false;
				}),
			m_skies.end());
	}

	void CDx12TextureManager::Shutdown()
	{
		CTextureCompressor::Instance().Shutdown();
		textures_load_tasks.wait();
		std::lock_guard<std::mutex> lock(m_mutex);
		for (auto& kv : m_cache)
		{
			if (kv.second)
				kv.second->Destroy(0);
		}
		m_cache.clear();
		m_levelKeys.clear();
		m_skies.clear();
		if (m_whiteTex)
		{
			m_whiteTex->Destroy(0);
			m_whiteTex.reset();
		}
		if (m_greyTex)
		{
			m_greyTex->Destroy(0);
			m_greyTex.reset();
		}
	}

	std::shared_ptr<CDx12Texture> CDx12TextureManager::Find(const char* name)
	{
		const std::string key = NormalizeName(name);
		if (key.empty())
			return nullptr;
		std::lock_guard<std::mutex> lock(m_mutex);
		auto it = m_cache.find(key);
		return (it != m_cache.end()) ? it->second : nullptr;
	}

	std::shared_ptr<CDx12Texture> CDx12TextureManager::Load(const char* name, bool noCache)
	{
		const std::string key = NormalizeName(name);
		if (key.empty() || key[0] == '$')
			return m_whiteTex;

		if (!noCache)
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			auto it = m_cache.find(key);
			if (it != m_cache.end())
				return it->second;
		}

		std::shared_ptr<CDx12Texture> tex;
		string_path fn{};
		bool fromSaves = false;

		// 1. Check for .ogm Theora video texture first (main menu / UI videos)
		if (FS.exist(fn, "$game_textures$", key.c_str(), ".ogm"))
		{
			auto t = std::make_shared<CDx12Texture>();
			if (t->CreateFromTheora(fn))
				tex = std::move(t);
		}

		auto loadDdsOnly = [&](const char* ddsName, const std::string& parentSeqKey, bool bypassCache, bool& outFromSaves) -> std::shared_ptr<CDx12Texture>
		{
			outFromSaves = false;
			const std::string ddsKey = NormalizeName(ddsName);
			if (ddsKey.empty() || ddsKey[0] == '$')
				return m_whiteTex;

			// If a .seq file references a frame with the same base name as the .seq itself
			// (e.g. foo.seq -> foo.dds), never look up or overwrite parentSeqKey in m_cache.
			const bool canUseCache = !bypassCache && (ddsKey != parentSeqKey);
			if (canUseCache)
			{
				std::lock_guard<std::mutex> lock(m_mutex);
				auto it = m_cache.find(ddsKey);
				if (it != m_cache.end())
					return it->second;
			}

			std::shared_ptr<CDx12Texture> ddsTex;
			string_path ddsFn{};
			bool fromLevel = false;
			bool found = FS.exist(ddsFn, "$game_textures$", ddsKey.c_str(), ".dds") != nullptr;
			if (!found)
			{
				found = FS.exist(ddsFn, "$level$", ddsKey.c_str(), ".dds") != nullptr;
				fromLevel = found;
			}
			if (!found)
			{
				found = FS.exist(ddsFn, "$game_saves$", ddsKey.c_str(), ".dds") != nullptr;
				if (!found)
				{
					string_path saveRel{};
					strconcat(sizeof(saveRel), saveRel, ddsKey.c_str(), ".dds");
					FS.update_path(ddsFn, "$game_saves$", saveRel);
					const DWORD attr = GetFileAttributesA(ddsFn);
					found = (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0);
				}
				outFromSaves = found;
			}
			if (!found)
			{
				string_path directDds{};
				strconcat(sizeof(directDds), directDds, ddsKey.c_str(), ".dds");
				if (FS.exist(directDds) != nullptr)
				{
					xr_strcpy(ddsFn, directDds);
					found = true;
					outFromSaves = true;
				}
			}

			if (found)
			{
				wchar_t wname[128]{};
				MultiByteToWideChar(CP_UTF8, 0, ddsKey.c_str(), -1, wname, 128);

				const bool isOnDemandSky = (canUseCache && ddsKey.compare(0, 4, "sky\\") == 0);
				if (!outFromSaves && !isOnDemandSky)
				{
					std::vector<u8> cachedDds;
					if (CTextureCompressor::Instance().LoadBytes(ddsFn, cachedDds))
					{
						auto t = std::make_shared<CDx12Texture>();
						if (t->CreateFromDDSMemory(cachedDds.data(), cachedDds.size(), wname))
							ddsTex = std::move(t);
					}
				}

				if (!ddsTex)
				{
					IReader* ddsReader = FS.r_open(ddsFn);
					if (ddsReader)
					{
						auto t = std::make_shared<CDx12Texture>();
						if (isOnDemandSky && t->InitOnDemand(ddsFn, ddsReader->pointer(), ddsReader->length()))
						{
							std::lock_guard<std::mutex> lock(m_mutex);
							m_skies.push_back(t);
							ddsTex = std::move(t);
						}
						else
						{
							if (!outFromSaves)
								CTextureCompressor::Instance().Consider(ddsFn, ddsKey.c_str(), ddsReader->pointer(), ddsReader->length());
							if (t->CreateFromDDSMemory(ddsReader->pointer(), ddsReader->length(), wname))
								ddsTex = std::move(t);
							else
								Msg("! [DX12] Failed to decode DDS '%s' (bytes=%u) — falling back to neutral 1x1", ddsKey.c_str(), ddsReader->length());
						}
						FS.r_close(ddsReader);
					}
				}
			}

			if (!ddsTex)
				ddsTex = GetFallbackForKey(ddsKey);

			// Never cache $game_saves$ thumbnails so overwritten saves always refresh immediately
			if (canUseCache && !outFromSaves)
			{
				std::lock_guard<std::mutex> lock(m_mutex);
				m_cache[ddsKey] = ddsTex;
				if (fromLevel)
					m_levelKeys.insert(ddsKey);
			}
			return ddsTex;
		};

		// 2. Check for .seq animated texture sequence
		if (!tex && FS.exist(fn, "$game_textures$", key.c_str(), ".seq"))
		{
			IReader* r = FS.r_open(fn);
			if (r)
			{
				string256 line{};
				bool cycled = false;
				r->r_string(line, sizeof(line));
				_Trim(line);
				if (0 == _stricmp(line, "cycled"))
				{
					cycled = true;
					if (!r->eof())
					{
						r->r_string(line, sizeof(line));
						_Trim(line);
					}
				}
				int fps = atoi(line);
				if (fps <= 0) fps = 10;

				std::vector<std::shared_ptr<CDx12Texture>> frames;
				std::unordered_map<std::string, std::shared_ptr<CDx12Texture>> localFrameCache;
				while (!r->eof())
				{
					r->r_string(line, sizeof(line));
					_Trim(line);
					if (line[0])
					{
						const std::string frameKey = NormalizeName(line);
						auto localIt = localFrameCache.find(frameKey);
						std::shared_ptr<CDx12Texture> f;
						if (localIt != localFrameCache.end())
						{
							f = localIt->second;
						}
						else
						{
							bool seqFrameFromSaves = false;
							f = loadDdsOnly(line, key, noCache, seqFrameFromSaves);
							localFrameCache[frameKey] = f;
						}
						if (f && f != m_whiteTex)
							frames.push_back(f);
					}
				}
				FS.r_close(r);

				if (!frames.empty())
				{
					auto t = std::make_shared<CDx12Texture>();
					if (t->CreateFromSequence(frames, static_cast<uint32_t>(1000 / fps), cycled))
						tex = std::move(t);
				}
			}
		}

		// 2b. Check for animated .gif texture (decoded via giflib / CGIFResource)
		if (!tex && FS.exist(fn, "$game_textures$", key.c_str(), ".gif"))
		{
			auto t = std::make_shared<CDx12Texture>();
			if (t->CreateFromGif(fn))
				tex = std::move(t);
		}

		// 3. Standard .dds texture in $game_textures$, $level$, or $game_saves$
		if (!tex)
			tex = loadDdsOnly(key.c_str(), "", noCache, fromSaves);

		if (!tex)
			tex = m_whiteTex;

		if (!noCache && !fromSaves)
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_cache[key] = tex;
		}
		return tex;
	}

	uint32_t CDx12TextureManager::GetLoadedCount() const
	{
		return static_cast<uint32_t>(m_cache.size());
	}
}
