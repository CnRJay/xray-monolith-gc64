#pragma once

// Hardware-aware CPU topology placement (Windows 10/11):
// - Pins Dual-CCD X3D systems (7900X3D/7950X3D/9900X3D/9950X3D) to the V-Cache CCD
//   and caps the TBB worker thread budget to that CCD's logical processor count.
// - Sets High QoS (disables Windows EcoQoS/power throttling) on both Main Thread and CRenderThread.
// - Isolates Main Thread on the top-ranked physical core (P-core / CPPC preferred core) and keeps
//   workers/driver/audio off both SMT siblings via Process Default CPU Sets.
// - Places CRenderThread on the second-best P-core / preferred core on the same L3/V-Cache domain.
// - Dynamically migrates away from sustained foreign load while respecting external affinity (Process Lasso).
namespace cpu_placement
{
// Main thread, called during xrCore::_initialize() before worker pools or auxiliary threads spawn.
XRCORE_API void initialize();
// Logical processor budget for the unified TBB worker pool; 0 when unconstrained.
XRCORE_API u32 thread_budget();
// Called on CRenderThread startup to apply High QoS and dedicated P-core / preferred-core placement.
XRCORE_API void place_render_thread();
// Main thread, once per rendered frame: records current processor for the busy-core monitor.
XRCORE_API void note_main_frame();
} // namespace cpu_placement
