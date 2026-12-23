#pragma once

// ============================================================================
// xrRenderDX12 — COM-Compatible Ref-Counted Resource & View Handles
// ============================================================================
// Bridges X-Ray's pointer-based resource/view ownership (_RELEASE / AddRef)
// cleanly onto native DX12 resources (CDx12Texture, CDx12RenderTarget) with
// zero DX11 dependencies and automatic RT state tracking.

#include "dx12_rhi_types.h"
#include "dx12_texture.h"
#include "dx12_rt.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace xrDX12
{
	struct SDx12ResourceHandle
	{
		std::atomic<uint32_t>         refCount{ 1 };
		std::shared_ptr<CDx12Texture> texture;
		CDx12RenderTarget*            renderTarget = nullptr;

		static SDx12ResourceHandle* FromTexture(const std::shared_ptr<CDx12Texture>& tex)
		{
			auto* h = new SDx12ResourceHandle();
			h->texture = tex;
			return h;
		}

		static SDx12ResourceHandle* FromRenderTarget(CDx12RenderTarget* rt)
		{
			auto* h = new SDx12ResourceHandle();
			h->renderTarget = rt;
			if (rt)
				rt->AddRef();
			return h;
		}

		uint32_t AddRef() { return refCount.fetch_add(1, std::memory_order_relaxed) + 1; }
		uint32_t Release()
		{
			const uint32_t prev = refCount.fetch_sub(1, std::memory_order_acq_rel);
			if (prev <= 1)
			{
				if (renderTarget)
				{
					renderTarget->Release();
					renderTarget = nullptr;
				}
				texture.reset();
				delete this;
				return 0;
			}
			return prev - 1;
		}

		uint32_t GetWidth() const
		{
			if (renderTarget) return renderTarget->GetWidth();
			if (texture) return texture->GetWidth();
			return 0;
		}

		uint32_t GetHeight() const
		{
			if (renderTarget) return renderTarget->GetHeight();
			if (texture) return texture->GetHeight();
			return 0;
		}

		DXGI_FORMAT GetFormat() const
		{
			if (renderTarget) return renderTarget->GetFormat();
			if (texture) return texture->GetFormat();
			return DXGI_FORMAT_UNKNOWN;
		}

		SDescriptorIndex GetSrvIndex() const
		{
			if (renderTarget) return renderTarget->GetSrvIndex();
			if (texture) return texture->GetActiveSrvIndex();
			return {};
		}

		ID3D12Resource* GetD3D12Resource() const
		{
			if (renderTarget) return renderTarget->GetResource();
			if (texture) return texture->GetResource();
			return nullptr;
		}

		void GetDesc(SDx12Texture2DDesc* desc) const
		{
			if (!desc) return;
			*desc = {};
			desc->Width = GetWidth();
			desc->Height = GetHeight();
			desc->MipLevels = 1;
			desc->ArraySize = 1;
			desc->Format = GetFormat();
		}
	};

	// Keeps the current sky on screen while the next one loads in the background. The blend starts at zero, so it can't be seen.
	inline void HoldSkyUntilLoaded(SDx12ResourceHandle* current, SDx12ResourceHandle*& next)
	{
		if (!current || !next || !next->texture || CDx12Texture::RequestOnDemand(next->texture))
			return;
		current->AddRef();
		next->Release();
		next = current;
	}

	struct SDx12SrvView
	{
		std::atomic<uint32_t>         refCount{ 1 };
		SDescriptorIndex              srvIndex;
		CDx12RenderTarget*            ownerRT = nullptr;
		std::shared_ptr<CDx12Texture> ownerTex;
		bool                          isStencil = false;

		static SDx12SrvView* FromTexture(const std::shared_ptr<CDx12Texture>& tex)
		{
			auto* v = new SDx12SrvView();
			v->ownerTex = tex;
			v->srvIndex = tex ? tex->GetBaseSrvIndex() : SDescriptorIndex{};
			return v;
		}

		static SDx12SrvView* FromRenderTarget(CDx12RenderTarget* rt, bool stencil = false)
		{
			auto* v = new SDx12SrvView();
			v->ownerRT = rt;
			v->isStencil = stencil;
			if (rt)
			{
				rt->AddRef();
				v->srvIndex = stencil ? rt->GetStencilSrvIndex() : rt->GetSrvIndex();
			}
			return v;
		}

		static SDx12SrvView* FromPersistentSrv(SDescriptorIndex idx)
		{
			auto* v = new SDx12SrvView();
			v->srvIndex = idx;
			return v;
		}

		SDescriptorIndex GetLiveSrvIndex() const
		{
			if (ownerTex) return ownerTex->GetActiveSrvIndex();
			if (ownerRT) return isStencil ? ownerRT->GetStencilSrvIndex() : ownerRT->GetSrvIndex();
			return srvIndex;
		}

		uint32_t AddRef() { return refCount.fetch_add(1, std::memory_order_relaxed) + 1; }
		uint32_t Release()
		{
			const uint32_t prev = refCount.fetch_sub(1, std::memory_order_acq_rel);
			if (prev <= 1)
			{
				if (ownerRT)
				{
					ownerRT->Release();
					ownerRT = nullptr;
				}
				ownerTex.reset();
				delete this;
				return 0;
			}
			return prev - 1;
		}
	};

	struct SDx12RtvView
	{
		std::atomic<uint32_t> refCount{ 1 };
		CDx12RenderTarget*    ownerRT = nullptr;
		bool                  isSwapchainBackbuffer = false;

		static SDx12RtvView* FromRenderTarget(CDx12RenderTarget* rt)
		{
			auto* v = new SDx12RtvView();
			v->ownerRT = rt;
			if (rt)
				rt->AddRef();
			return v;
		}

		static SDx12RtvView* CreateSwapchainProxy()
		{
			auto* v = new SDx12RtvView();
			v->isSwapchainBackbuffer = true;
			return v;
		}

		uint32_t AddRef() { return refCount.fetch_add(1, std::memory_order_relaxed) + 1; }
		uint32_t Release()
		{
			const uint32_t prev = refCount.fetch_sub(1, std::memory_order_acq_rel);
			if (prev <= 1)
			{
				if (ownerRT)
				{
					ownerRT->Release();
					ownerRT = nullptr;
				}
				delete this;
				return 0;
			}
			return prev - 1;
		}
	};

	struct SDx12DsvView
	{
		std::atomic<uint32_t> refCount{ 1 };
		CDx12RenderTarget*    ownerRT = nullptr;
		bool                  isSwapchainDepth = false;

		static SDx12DsvView* FromRenderTarget(CDx12RenderTarget* rt)
		{
			auto* v = new SDx12DsvView();
			v->ownerRT = rt;
			if (rt)
				rt->AddRef();
			return v;
		}

		static SDx12DsvView* CreateSwapchainProxy()
		{
			auto* v = new SDx12DsvView();
			v->isSwapchainDepth = true;
			return v;
		}

		uint32_t AddRef() { return refCount.fetch_add(1, std::memory_order_relaxed) + 1; }
		uint32_t Release()
		{
			const uint32_t prev = refCount.fetch_sub(1, std::memory_order_acq_rel);
			if (prev <= 1)
			{
				if (ownerRT)
				{
					ownerRT->Release();
					ownerRT = nullptr;
				}
				delete this;
				return 0;
			}
			return prev - 1;
		}
	};

	struct SDx12UavView
	{
		std::atomic<uint32_t> refCount{ 1 };
		SDescriptorIndex      uavIndex;
		CDx12RenderTarget*    ownerRT = nullptr;

		static SDx12UavView* FromRenderTarget(CDx12RenderTarget* rt)
		{
			auto* v = new SDx12UavView();
			v->ownerRT = rt;
			if (rt)
			{
				rt->AddRef();
				v->uavIndex = rt->GetUavIndex();
			}
			return v;
		}

		static SDx12UavView* FromPersistentUav(SDescriptorIndex idx)
		{
			auto* v = new SDx12UavView();
			v->uavIndex = idx;
			return v;
		}

		uint32_t AddRef() { return refCount.fetch_add(1, std::memory_order_relaxed) + 1; }
		uint32_t Release()
		{
			const uint32_t prev = refCount.fetch_sub(1, std::memory_order_acq_rel);
			if (prev <= 1)
			{
				if (ownerRT)
				{
					ownerRT->Release();
					ownerRT = nullptr;
				}
				delete this;
				return 0;
			}
			return prev - 1;
		}
	};

	struct SDx12InputLayout
	{
		std::atomic<uint32_t>                 refCount{ 1 };
		std::vector<D3D12_INPUT_ELEMENT_DESC> elems;
		uint64_t                              hash = 0;

		uint32_t AddRef() { return refCount.fetch_add(1, std::memory_order_relaxed) + 1; }
		uint32_t Release()
		{
			const uint32_t prev = refCount.fetch_sub(1, std::memory_order_acq_rel);
			if (prev <= 1)
			{
				delete this;
				return 0;
			}
			return prev - 1;
		}
	};

	struct SDx12Query
	{
		std::atomic<uint32_t> refCount{ 1 };
		uint32_t              slot = 0;
		uint64_t              result = 1;

		uint32_t AddRef() { return refCount.fetch_add(1, std::memory_order_relaxed) + 1; }
		uint32_t Release()
		{
			const uint32_t prev = refCount.fetch_sub(1, std::memory_order_acq_rel);
			if (prev <= 1)
			{
				delete this;
				return 0;
			}
			return prev - 1;
		}
	};
}
