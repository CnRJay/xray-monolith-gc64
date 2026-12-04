#pragma once

// ============================================================================
// xrRenderDX12 — CPU-Shadowed Dirty-Tracked Constant Buffer Ring Adapter
// ============================================================================

#include "dx12_rhi_types.h"
#include "dx12_allocator.h"

#include <cstdint>
#include <cstring>
#include <vector>

namespace xrDX12
{
	class CDx12ConstantBuffer
	{
	public:
		CDx12ConstantBuffer() = default;

		void Init(uint32_t byteSize);
		void Reset();

		void SetRaw(uint32_t offset, const void* data, uint32_t bytes);

		template <typename T>
		void Set(uint32_t offset, const T& val)
		{
			SetRaw(offset, &val, static_cast<uint32_t>(sizeof(T)));
		}

		// Uploads into per-frame ring buffer if dirty (or if frame changed) and returns GPU VA.
		D3D12_GPU_VIRTUAL_ADDRESS UploadAndGetGpuAddr(uint32_t frameSlot, uint32_t frameCounter);

		uint32_t GetAlignedSize() const { return static_cast<uint32_t>(m_cpuData.size()); }
		bool     IsDirty() const { return m_dirty; }

	private:
		std::vector<uint8_t>      m_cpuData;
		D3D12_GPU_VIRTUAL_ADDRESS m_lastGpuAddr = 0;
		uint32_t                  m_lastFrameCounter = 0xFFFFFFFFu;
		bool                      m_dirty = true;
	};
}
