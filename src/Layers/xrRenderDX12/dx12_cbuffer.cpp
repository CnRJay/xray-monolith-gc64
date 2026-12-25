#include "stdafx.h"
#include "dx12_cbuffer.h"

namespace xrDX12
{
	void CDx12ConstantBuffer::Init(uint32_t byteSize)
	{
		const uint32_t aligned = (byteSize + 255u) & ~255u;
		m_cpuData.assign(aligned > 0 ? aligned : 256u, 0);
		m_lastGpuAddr = 0;
		m_lastFrameCounter = 0xFFFFFFFFu;
		m_dirty = true;
	}

	void CDx12ConstantBuffer::Reset()
	{
		m_cpuData.clear();
		m_lastGpuAddr = 0;
		m_lastFrameCounter = 0xFFFFFFFFu;
		m_dirty = true;
	}

	void CDx12ConstantBuffer::SetRaw(uint32_t offset, const void* data, uint32_t bytes)
	{
		if (!data || bytes == 0 || offset + bytes > m_cpuData.size())
			return;
		if (memcmp(m_cpuData.data() + offset, data, bytes) != 0)
		{
			memcpy(m_cpuData.data() + offset, data, bytes);
			m_dirty = true;
		}
	}

	D3D12_GPU_VIRTUAL_ADDRESS CDx12ConstantBuffer::UploadAndGetGpuAddr(uint32_t frameSlot, uint32_t frameCounter)
	{
		if (m_cpuData.empty())
			return 0;

		if (m_dirty || m_lastFrameCounter != frameCounter || m_lastGpuAddr == 0)
		{
			SUploadSlice slice = CDx12Allocator::Instance().AllocateUpload(frameSlot, m_cpuData.size(), 256);
			if (!slice.IsValid())
			{
				m_lastGpuAddr = 0;
				return 0;
			}

			memcpy(slice.cpuPtr, m_cpuData.data(), m_cpuData.size());
			m_lastGpuAddr = slice.gpuAddr;
			m_lastFrameCounter = frameCounter;
			m_dirty = false;
		}
		return m_lastGpuAddr;
	}
}
