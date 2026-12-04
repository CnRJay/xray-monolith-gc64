#include "stdafx.h"
#include "dx12_backend.h"

void R_constants::flush_cache()
{
	auto& backend = xrDX12::CDx12Backend::Instance();

	auto flushStage = [&](ref_cbuffer* arr, const u8* slots, u8 count, xrDX12::EShaderStage stage)
	{
		for (u8 i = 0; i < count; ++i)
		{
			const u8 slot = slots[i];
			if (slot >= CBackend::MaxCBuffers)
				continue;
			dx10ConstantBuffer* cb = arr[slot]._get();
			if (cb)
			{
				cb->Flush();
				backend.SetStageCBV(stage, slot, cb->GetGpuAddress(), cb->GetAlignedSize());
			}
			else
			{
				backend.SetStageCBV(stage, slot, 0, 0);
			}
		}
	};

	flushStage(RCache.m_aVertexConstants,   RCache.m_cb_slots[CBackend::CBStage_Vertex],   RCache.m_cb_slot_count[CBackend::CBStage_Vertex],   xrDX12::EShaderStage::Vertex);
	flushStage(RCache.m_aPixelConstants,    RCache.m_cb_slots[CBackend::CBStage_Pixel],    RCache.m_cb_slot_count[CBackend::CBStage_Pixel],    xrDX12::EShaderStage::Pixel);
	flushStage(RCache.m_aGeometryConstants, RCache.m_cb_slots[CBackend::CBStage_Geometry], RCache.m_cb_slot_count[CBackend::CBStage_Geometry], xrDX12::EShaderStage::Geometry);
	flushStage(RCache.m_aHullConstants,     RCache.m_cb_slots[CBackend::CBStage_Hull],     RCache.m_cb_slot_count[CBackend::CBStage_Hull],     xrDX12::EShaderStage::Hull);
	flushStage(RCache.m_aDomainConstants,   RCache.m_cb_slots[CBackend::CBStage_Domain],   RCache.m_cb_slot_count[CBackend::CBStage_Domain],   xrDX12::EShaderStage::Domain);
	flushStage(RCache.m_aComputeConstants,  RCache.m_cb_slots[CBackend::CBStage_Compute],  RCache.m_cb_slot_count[CBackend::CBStage_Compute],  xrDX12::EShaderStage::Compute);
}
