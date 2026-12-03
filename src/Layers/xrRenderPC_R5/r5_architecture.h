#pragma once

// ============================================================================
// xrRenderPC_R5 — Native DirectX 12 Renderer Architecture Contract (Milestone 13)
// ============================================================================
// Separation Policy:
//   - xrRender_R4 (AnomalyDX11.exe) remains 100% intact and independently
//     supported for players on DX11-only hardware.
//   - xrRender_R5 (AnomalyDX12.exe) implements the engine's existing
//     IRender_interface and IRenderDeviceRender boundaries cleanly inside
//     src/Layers/xrRenderDX12/ + src/Layers/xrRenderPC_R5/, matching the
//     R1 / R2 / R3 / R4 separation pattern.
//
// Shared Pre-DX12 Foundations Already Live & Verified:
//   1. D3DX11-Free Image & DDS I/O (r4_image_io.h/.cpp)
//      - Native DDS 2D/Cubemap loader, BC1/RGBA8 DDS encoder, WIC JPG/PNG/BMP.
//   2. Dual-Compiler Shader Pipeline (r4_dxc_compiler.h/.cpp + dx12_pso_cache.h)
//      - FXC SM 5.0 DXBC for 100% Day-1 Anomaly/GAMMA mod shader compatibility.
//      - DXC SM 6.6 DXIL for bindless ResourceDescriptorHeap + AS/MS meshlets.
//   3. Low-Latency Frame Pipeline (Milestone 9)
//      - DXGI waitable swapchain + pre-input Reflex/PCL + drift-free pacer.
//   4. Mip-Level Texture Streamer (Milestone 10)
//      - Evolves cleanly onto Copy Queue + DirectStorage + Sampler Feedback.
//   5. GPU-Driven Hi-Z Grass & 128-Tri Meshlets (Milestones 11 & 12)
//      - Static meshlets plug directly into DX12 Amplification/Mesh Shaders
//        (as_6_6 / ms_6_6) with ExecuteIndirect fallback on non-Mesh-Shader GPUs.
//   6. Declarative Render Graph (r4_render_graph.h -> dx12_render_graph.h)
//      - Maps 1:1 to DX12 Enhanced Barriers, Async Compute, and heap aliasing.

#include "../xrRenderDX12/dx12_rhi_types.h"
#include "../xrRenderDX12/dx12_device.h"
#include "../xrRenderDX12/dx12_pso_cache.h"
#include "../xrRenderDX12/dx12_render_graph.h"
