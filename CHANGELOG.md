# Changelog

All notable changes to **X-Ray Monolith (DX11 MT + True PIP + LuaJIT 2.1 GC64)** are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

---

## [Unreleased]

### Added
- **UE5-Style Debug Camera / Freecam (`freecam` / `demo_record`)**:
  - Overhauled `demo_record` (`FDemoRecord.h/.cpp`, `CameraManager.h/.cpp`, `igame_level.cpp`, `console_commands.cpp`) into a modern UE5-viewport-style freecam with crisp 1:1 framerate-independent mouse look, `WASD` / arrow 3D flight, `E` / `Space` world-up, `Q` / `C` / `LCtrl` world-down, `Mouse Wheel` continuous fly-speed scaling (`0.25-300 m/s`), `1`-`4` speed presets, `LShift` 3.5x sprint, and `LAlt` 0.2x precision crawl.
  - Added `Z` / `X` (`+` / `-`) live FOV zoom (`15-120 deg`), `[` / `]` camera roll, `R` / Middle-Mouse reset, `P` / `Pause` world freeze with full-FPS free-fly while paused (no red `"Paused"` overlay), `H` clean HUD toggle, `M` snappy vs cinematic inertia toggle, `Enter` upright actor teleport without requiring `-dbg`, `F1` toggleable telemetry/keybind overlay, and a `freecam` toggle command (plus no-argument `demo_record` support).
- **Native DX11 Compute Graphics Stack (`r4_native_graphics`)**:
  - **Tier 0 Foundation**: Per-viewport LDS-accelerated **Hi-Z Min/Max Linear Depth Pyramid** (`R16G16_FLOAT`) and 32x32x64 toroidal **Spatiotemporal Blue Noise (STBN)** volume (`r4_native_graphics.h/.cpp`).
  - **Native DX11 PBR Water (`r4_native_water`)**: Seamless `512x512` compute trochoidal wave + Voronoi caustic generator (`native_water_waves.cs`) sampled across 4 rotated world-space octaves (`native_water.vs/.ps`), featuring perturbation-based depth-clamped refraction, true 3D Beer-Lambert RGB depth absorption with submerged-surface darkening, overcast-aware animated sun caustics, world-height-guarded Hi-Z SSR with live rotated skybox cubemap fallback, Schlick Fresnel + GGX sun glint, organic shoreline foam, and roof-occluded raindrop ripples across non-MSAA, MSAA, and True PIP scopes.
  - **Native Compute Intel XeGTAO + Bent Normals (`r4_native_gtao`)**: Horizon-based Ground-Truth Ambient Occlusion with adaptive HUD near-field radius, thin-occluder halo suppression, Jimenez multi-bounce colored AO, and bilateral temporal denoising.
  - **Native Compute Hi-Z Sun & HUD Contact Shadows (`r4_native_contact_shadows`)**: Screen-space sun contact shadows with dedicated near-field HUD weapon/hand self-shadowing and bilateral denoising.
  - **Native Compute Half-Res Hi-Z SSGI + SVGF-Lite Denoiser (`r4_native_ssgi`)**: Half-resolution cosine-weighted multi-bounce global illumination with variance-clamped temporal accumulation, 2-iteration A-Trous wavelet filtering, and full-res joint-bilateral upsampling.
  - **Native Compute Stochastic Hi-Z GGX SSR (`r4_native_ssr`)**: Tile-early-out Heitz 2018 GGX VNDF screen-space reflections with 4-step binary Hi-Z refinement, HUD weapon safety, roughness-adaptive 3x3 spatial reuse, and reflection-parallax temporal resolve.
  - **Native PBR Wetness, Dynamic Puddles & Cached Rain Occlusion (`r4_native_wetness`)**: Cached `512x512` texel-snapped top-down rain occlusion map keeping interiors and overhangs dry, plus compute PBR wetness with porosity darkening, staged dynamic puddle formation/drying, concentric raindrop ripples, and vertical wall rain streaks.
  - **Native Volumetric Storm Rain & Squalls (`r4_native_rain`)**: 4-layer depth- and roof-occluded parallax volumetric storm rain curtains, 3D froxel visibility squalls, and high-speed close-up raindrop streaks.
  - **Native Physically-Based Sky, 3D Volumetric Clouds & Moving Cloud Shadows (`r4_native_sky`, `r4_native_clouds`, `r4_native_cloud_shadows`)**: GPU-generated `64x64x64` Perlin-Worley 3D cloud volume with checkerboard temporally reconstructed raymarching, live `256x256` drifting world-space cloud shadows, and 3 sky modes (`0` Off, `1` Mod Skybox + Aerial Perspective [default, preserving weather-mod skyboxes like Atmospherics], `2` Procedural Sky Blend) with weather-cycle cloud coverage sensing.
  - **Native Compute TAA + AMD FidelityFX RCAS (`r4_native_taa`)**: 16-phase Halton (2, 3) jitter, single-pass compute TAA with 5-tap Catmull-Rom bicubic history, Karis-weighted YCoCg variance clipping, True PIP scope lens & 3D PDA reactive masks, and post-TAA AMD FidelityFX RCAS sharpening.
  - **Native Compute Karis Dual-Kawase Bloom (`r4_native_bloom`)**: 6-mip (`1/2` to `1/64`) compute bloom pyramid with Karis inverse-luminance firefly suppression.
  - **Native AgX Filmic Tonemapping, 256-Bin Histogram Auto-Exposure & Sun Shadow Stabilization (`r4_native_tonemap`, `r4_native_exposure`, `r4_native_shadow_stab`)**: Center-weighted 256-bin log-luminance compute auto-exposure, Troy Sobotka AgX Filmic / AgX Punchy tonemapping, and exact 1-texel world-space sun cascade stabilization across all 3 cascades.
- **Native DX11 Hardware Upscalers & Low Latency (`r4_upscaler`, `r4_reflex`)**:
  - Integrated official **NVIDIA Streamline 2.11+ DLSS 4.5 / DLAA** (`r4_streamline.h/.cpp`, dynamically loaded from `sl.interposer.dll` + `nvngx_dlss.dll`) with DLAA/Quality/Balanced/Performance/Ultra Performance, Transformer presets (`default`, `F`, `J`, `K`, `L`, `M`), and **NVIDIA Reflex** (`Off`, `On`, `On + Boost`) via Streamline PCL / dynamic NVAPI fallback.
  - Integrated built-in MIT-licensed **AMD FidelityFX FSR 3.1.2 DX11** (`r4_fsr3.h/.cpp`) working out of the box on AMD, Intel, and NVIDIA GPUs with zero extra DLLs.
  - Added live **Dynamic Render Resolution Scaling** (no `vid_restart`), negative texture LOD auto mip-bias (`r4_upscaler_automipmap`), 100% native-resolution UI/HUD/3D PDA/ImGui rendering, and hybrid compute motion-vector + reactive mask preparation (keeping True PIP scopes and swaying 3D PDAs crisp with zero temporal smearing).
- **Expanded Object / Item ID Limit (`1,048,575` simultaneous IDs, 16x vanilla `65,535`)**:
  - Widened `ALife::_OBJECT_ID`, server/client entity IDs, `CID_Generator`, network/event packets, physics, and Lua bindings from 16-bit (`u16`) to 32-bit (`u32`) while reserving `INVALID_OBJECT_ID = 65535` and allocating `0..65534` first for script compatibility.
  - Added transparent dual-version ALife save compatibility (`0x0007` with legacy `0x0006` read support), scoped 16-bit binary layout preservation for direct Lua `STATE_Write` / `STATE_Read` calls (`utils_stpk.script`), and automatic Lua `for i = 0|1, 65534|65535` loop rewriting (`lua_65534_loop_replacement`, default `1`).
- **Overhauled In-Game Modded EXEs Graphics & Upscaling Menus**:
  - Added **Next-Gen Graphics** (`options_modded_exes_native_graphics.script`) and **Upscaling & Latency** (`options_modded_exes_upscaling.script`) pages under `Options -> Modded EXEs -> Visual` with quality presets (`r4_native_preset`), 1-click **Optimize Legacy FPS Traps** (`r4_optimize_legacy`), live contextual upscaler controls, and expanded PIP/Optimization settings.
- **Console Variables Added**:
  - `freecam`: Toggle UE5-style debug camera (alias for no-argument `demo_record`).
  - `lua_65534_loop_replacement` (`0-1`, default `1`), `alife_id_stats`, `spawn_antifreeze_budget_ms` (`0.0-50.0`, default `2.5`).
  - `r4_native_graphics` (`0-1`, default `1`), `r4_native_preset` (`0-3`, default `0`), `r4_optimize_legacy`, `r4_reflex` (`0-2`, default `1`).
  - `r4_upscaler` (`0-3`, default `1`), `r4_upscaler_quality` (`0-4`, default `0`), `r4_dlss_preset` (`0`, `6`, `10-13`, default `0`), `r4_upscaler_automipmap` (`0-1`, default `1`).
  - `r4_native_gtao` (`0-1`, default `1`), `r4_native_gtao_quality` (`0-2`, default `1`), `r4_native_gtao_radius` (`0.2-4.0`, default `1.25`), `r4_native_gtao_intensity` (`0.0-3.0`, default `1.20`).
  - `r4_native_contact_shadows` (`0-1`, default `1`), `r4_native_contact_shadows_quality` (`0-2`, default `1`), `r4_native_contact_shadows_len` (`0.2-3.0`, default `1.0`).
  - `r4_native_ssgi` (`0-1`, default `1`), `r4_native_ssgi_quality` (`0-2`, default `1`), `r4_native_ssgi_intensity` (`0.0-3.0`, default `1.25`), `r4_native_ssgi_radius` (`2.0-20.0`, default `9.0`).
  - `r4_native_ssr` (`0-1`, default `1`), `r4_native_ssr_quality` (`0-2`, default `1`), `r4_native_ssr_intensity` (`0.0-2.0`, default `1.0`), `r4_native_ssr_max_roughness` (`0.1-0.95`, default `0.72`).
  - `r4_native_water` (`0-1`, default `1`), `r4_native_water_quality` (`0-2`, default `1`), `r4_native_water_turbidity` (`0.1-4.0`, default `1.0`), `r4_native_water_reflections` (`0.0-2.0`, default `1.0`), `r4_native_water_caustics` (`0.0-2.0`, default `1.0`).
  - `r4_native_wetness` (`0-1`, default `1`), `r4_native_puddle_amount` (`0.0-2.0`, default `1.0`), `r4_native_wetness_override` (`-1.0-1.0`, default `-1.0`).
  - `r4_native_rain` (`0-1`, default `1`), `r4_native_rain_intensity` (`0.0-2.0`, default `1.0`).
  - `r4_native_taa` (`0-1`, default `1`), `r4_native_rcas_sharpness` (`0.0-1.0`, default `0.45`).
  - `r4_native_bloom` (`0-1`, default `1`), `r4_native_bloom_intensity` (`0.0-2.5`, default `1.0`), `r4_native_bloom_threshold` (`0.2-4.0`, default `1.05`).
  - `r4_native_sky` (`0-2`, default `1`), `r4_native_sky_blend` (`0.0-1.0`, default `0.65`), `r4_native_clouds` (`0-1`, default `1`), `r4_native_clouds_coverage` (`0.0-2.0`, default `1.0`), `r4_native_cloud_shadows` (`0-1`, default `1`).
  - `r4_native_exposure` (`0-1`, default `1`), `r4_native_tonemap` (`0-2`, default `1`), `r4_native_shadow_stab` (`0-1`, default `1`).

### Performance
- **Zero-Finalizer LuaJIT Userdata & Inline Trivial POD Allocation (Deep `GCSatomic` GC Stutter Fix)**:
  - Added `lua_newuserdata_nofinalize` (`lua.h`, `lj_udata.c`, `lj_api.c`) and upgraded Luabind so non-owning `cpp_class` pointers/references and trivially-destructible math/value PODs (`Fvector`, `Fmatrix`, `Frect`, `Fcolor`, `flags32`, `CTime`, etc.) allocate inline without separate heap churn or finalizer traversal, eliminating ~90%+ of LuaJIT `GCSatomic` pause overhead.
  - Raised default `lua_parallel_gc_trigger_mb` (`Level.cpp`) from `16` MB to `96` MB for GC64 heaps with automatic `user.ltx` migration (`engine_cfg_ver` v1 -> v2).
- **Time-Budgeted A-Life Spawn Processing (`spawn_antifreeze_budget_ms`, default `2.5` ms)**:
  - Added a per-frame FIFO time budget to `CLevel::ProcessSpawnEvents()` during active gameplay (unlimited during level loading) to eliminate 35-42 ms single-frame hitches during large online squad spawns.
- **True PIP Quick-Scoping Micro-Stutter Fix**:
  - Prevented `CRender::EnsureTargetSVP()` (`svp_target.cpp`) from destroying and recreating 40+ DX11 render targets as `svp_disc_px` varies during ADS, eliminating recurring 15-21 ms ADS micro-stutters.

### Fixed
- **Missing Grass with Decoupled Render Thread (`r__mt_decouple 1`)**:
  - Fixed all grass disappearing under `r__mt_decouple 1` when `r2_mt` (`R2FLAG_EXP_MT_CALC`) was disabled in `user.ltx` or after skipped render frames (menu/console/toggling decouple), by clearing `m_visibles` idempotently in `CDetailManager::UpdateVisibleM()`, removing the brittle `(frame_rendered + 1) == current_frame` lockout in `CDetailManager::MT_CALC()`, and running `Details->MT_CALC()` during `CRender::ExtractFrame()` whenever `MT_CALC` is not registered on `seqParallelRender`.
- **True PIP Scope Dynamic Zoom, Lens Reflections, Sight Picture Distortion & 3DSS Modpack Compatibility**:
  - Fixed variable-magnification PIP scopes losing mouse-wheel zoom in/out on 3DSS/Zona configs that author a single `magnification = N` with `scope_dynamic_zoom` on the weapon, scope, or upgrade (`pip_optic_profile.script`, `zzz_extra_scope_features.script`), preventing `CWeapon::UpdateZoomParams()` from downgrading dynamic scopes to fixed zoom.
  - Upgraded the shipped True PIP scope shaders (`scope_common.h`, `scope_3dss_common.h`, `scope_color_write.ps`, `scope_custom_image.h`, `scope_custom_reticle.h`, `scope_custom_shadow.h`, `scope_custom_lens.h`) to replace the stubbed `scope_custom_lens.h` with full 3-layer HSV tinted glass reflections/specular/dirt/vignette (restoring reflective tinted scope lenses when un-aimed), integrate `svp_hooks_*.h` physical optics, eliminate the black semicircular bottom bar on scopes like the Leupold and sight-picture distortion, and guard thermal/optical `"no thermal"` mode (`markswitch_current >= 2`) against zeroed `LENS_COLOR`.
  - Removed the stale `gamedata/scripts/z_3d_scopes_mcm.script` and redundant `models_reflex_reticle*.s` files that previously overwrote modern 3DSS modpack MCM/reticle-profile/mark-switch scripts.
- **PIP Scope HUD Weapon Texture Flicker & Frozen Motion Vectors on Decoupled Render Thread (`r__mt_decouple 1`)**:
  - Fixed `CRenderDevice::SnapshotRenderFrame()` (`device.cpp`) resetting `m_rt_view.dwViewport` every frame when `r__mt_decouple 1` was active, which previously locked `Parent->CurrentFrame` in `CSkeletonX::_Render()` on the first scoped frame, froze `Matrix_Prev` / `mRenderTransform_prev` at the old hipfire pose, and caused violent HUD gun texture ghosting/flicker while scoped with True PIP.
- **First-Person Legs & Actor Shadow Skeleton Bugs (`g_legs 1`, `r__actor_shadow on`)**:
  - Fixed `CKinematics::CopyBonesFrom()` (`SkeletonCustom.cpp`) to compute each destination bone's `mRenderTransform` using its own `m2b_transform`, validate bone names before taking the index fast-path, and traverse in parent-before-child hierarchy order so extra bones inherit `parent * bind_transform` instead of stretching back to bind-pose origin.
  - Fixed `player_legs_controller` (`player_hud_legs.cpp`, `Actor.cpp`): stopped calling `Bone_Calculate` on the unanimated legs visual (which snapped the spine/torso back to bind pose and desynced `bip01_pelvis.mRenderTransform`), tracked live `actor->cNameVisual()`, rendered `actor->Visual()` directly at `m_legs_transform` for full-body animated + IK-solved actor shadows, and updated `XFORMShadow` before offsetting weapon/attachment shadows.
- **3D PDA / Scripted Visual Shader Swap Crash on Decoupled Render Thread**:
  - Synchronized `dxRender_Visual::SetShaderTexture()` (`FBasicVisual.cpp`) with the decoupled render thread (`Device.FlushRenderThread()`) before replacing active visual shaders and added pass bounds validation in `CBackend::set_Element()`.
- **`demo_record` / `demo_play` Main Menu Crash**:
  - Guarded all `CCC_DemoRecord*` and `CCC_DemoPlay*` console commands against null `g_pGameLevel` so invoking them from the main menu prints a clean warning instead of crashing.
- **Shader-Pack Compatibility**:
  - Widened `ssfx_cascades_resolution`, `ssfx_volumetric`, and `ssfx_water` console variable validation bounds (`xrRender_console.cpp`), guarded `adopt_dx10options::_get_level()` against null `g_pGameLevel` during early startup shader compilation, and exposed expanded shader-pack render targets, constants, `afterupscaling(bool)`, and upscaler CVar aliases.

---

## [1.0.0-beta.3] - 2026-11-29

> **Beta Pre-Release**: Hotfix update for the `1.0.0` public beta fixing PIP scope shooting glitches, aiming flicker, and legacy SVP display corruption with the decoupled Render Thread. Use `STALKER-Anomaly-DX11_v1.0.0-beta.3.zip` for normal play (profiling disabled), or `STALKER-Anomaly-ProfiledDX11_v1.0.0-beta.3.zip` if you want to capture Optick profiles (`prof_capture`) for bug reports. Always delete `appdata/shaders_cache` after extracting.

### Fixed
- **PIP Scope Shooting Glitch, Aiming Flicker & Lens Blackout (`r__mt_decouple 1`)**:
  - Fixed firing with muzzle flash or barrel smoke in a True PIP scope causing the main monitor to temporarily render from inside the scope tube.
  - Fixed violent eyebox deflection, scope blackout frames on recoil, and quadrant mip-blur flicker by snapshotting all per-frame PIP/SVP camera, bone, and optic state cleanly for the decoupled Render Thread.
  - Fixed Legacy SVP (`r__svpscope 0`) flashing full-screen zoomed scope frames directly onto the monitor under `r__mt_decouple 1`.
  - Fixed missing sun shadows inside PIP scopes when `r__svp_smap_alloc 1` and eliminated double-accumulated sun lighting across viewports.

---

## [1.0.0-beta.2] - 2026-11-28

> **Beta Pre-Release**: Bugfix update for the `1.0.0` public beta. Use `STALKER-Anomaly-DX11_v1.0.0-beta.2.zip` for normal play (profiling disabled), or `STALKER-Anomaly-ProfiledDX11_v1.0.0-beta.2.zip` if you want to capture Optick profiles (`prof_capture`) for bug reports. Always delete `appdata/shaders_cache` after extracting.

### Fixed
- **Decoupled Render Thread Crash on Outfit Equip / HUD Swap / Quicksave**: Fixed a random `0xC0000005` crash when destroying renderables, equipping outfits, or swapping HUD attachments while the Render Thread is submitting Frame N (`r__mt_decouple 1`).
- **Save-Load Freeze in Memory Stats (`_heapwalk` Stall)**: Replaced blocking `_heapwalk()` memory scans with O(1) lock-free `K32GetProcessMemoryInfo`, eliminating multi-minute freezes during save loads on large heaps.
- **Screenshot Freeze / Deadlock (`r__mt_decouple 1`)**: Fixed hangs when taking screenshots (F12, save thumbnails, console `screenshot`, demo record, or Lua `TakeScreenshot`) while the decoupled Render Thread is active, and fixed backbuffer COM reference leaks.

### Changed
- **Rebalanced 3D Froxel Volumetric Fog Defaults (`r4_volumetric_froxels`)**:
  - Scaled base extinction by live weather `fog_density / fog_far` so clear days stay crisp while foggy and rainy weather remains richly atmospheric.
  - Tuned sun forward-scatter, sky blend, height-fog boost, and exposure scaling to prevent washed-out horizons when looking toward the sun from shade, and boosted dynamic point/spotlight scattering at night (`1.6x`).

---

## [1.0.0-beta] - 2026-11-27

> **Beta Pre-Release**: Public beta testing build ahead of the final `1.0.0` release. Use `STALKER-Anomaly-DX11_v1.0.0-beta.zip` for normal play (profiling disabled), or `STALKER-Anomaly-ProfiledDX11_v1.0.0-beta.zip` if you want to capture Optick profiles (`prof_capture`) for bug reports. One executable works on all 64-bit CPUs (AVX2 and AVX-512 are detected automatically at runtime). Always delete `appdata/shaders_cache` after extracting.

### Added
- **Versioned `user.ltx` Config Migration (`engine_cfg_ver`)**:
  - Automatic one-time `user.ltx` migration when upgrading from vanilla Anomaly, G.A.M.M.A., or older builds so players receive updated engine defaults without overwriting future manual tweaks.
- **Native DX11 Compute 3D Froxel Volumetric Fog & Lighting (`r4_volumetric_froxels`)**:
  - Replaced legacy `.peak` volumetric lights with a native DX11 Compute 3D Froxel volumetric pipeline (`r4_volumetric_froxels.h/.cpp` + 7 HLSL 5.0 shaders) supporting multi-cascade hardware-PCF sun shadows, shadow-atlas spotlights, up to 64 dynamic point/spot lights, weather-driven height fog with 3D wind noise, dual-lobe Henyey-Greenstein scattering, temporal reprojection, and analytical Beer-Lambert integration.
- **2-Stage Decoupled Render Thread (`r__mt_decouple`)**:
  - Dedicated persistent Render Thread (`CRenderThread`) overlapping Game Thread Frame N+1 with Render Thread Frame N DX11 submission and `Present()`, complete with frame view/environment snapshots, frozen skeleton bone arenas, deferred model deletion, and 2D/3D UI + ImGui command recording.
- **Physical Objective-Camera True PIP (`TheLostInPlace/xray-monolith-pip` Integration)**:
  - Integrated physical objective-camera True PIP (physical aperture/eyebox model, off-axis deferred lighting reconstruction, continuous barrel/handguard rendering, TAA/DLSS lens exclusion, hybrid reflex/magnifier support, typed Lua optic API, in-game ImGui optic workbench, and live `r__svp_stats` overlay).
- **LuaJIT 2.1 GC64**:
  - Upgraded the scripting runtime to LuaJIT 2.1 with `LUAJIT_ENABLE_GC64`, removing the legacy 2 GB LuaJIT memory ceiling for heavy modpacks.
- **DX11 GPU Pipeline Optimizations**:
  - Added `r4_cbuffer_skip_unchanged` (skip redundant constant buffer uploads), `r4_post_pingpong` (ping-pong post-process targets instead of full-screen copies), and `r4_sun_cascade_cache` (frame-cached far sun shadow cascade).

### Changed
- **Removed Legacy `.peak` Volumetric System**: Removed LVutner's `.peak` volumetric code and options in favor of native Compute 3D Froxel volumetrics.
- **Upstream Multithreading Baseline**: Merged `upstream/all-in-one-vs2022-wpo-mt`, adopting `CDSGraphManager`, Optick GPU/CPU profiler scopes, UI 3D icon atlas, and upstream MT improvements.
- **DX11-Only Packaging**: Streamlined release builds to DX11 (`x64`) in drag-and-drop Anomaly root layout (`bin/AnomalyDX11.exe` + unpacked `gamedata/`), with a separate Optick-enabled `ProfiledDX11` archive and separate PDB archives.

### Performance
> **Rough Reference Benchmarks**: On a heavily modded G.A.M.M.A. test install (Ryzen 9 9950X3D, 1440p DX11, 3,000-frame `ProfiledDX11` captures), these changes roughly moved average FPS from ~97 FPS (~10.3 ms) to ~136-154 FPS (~6.5-7.3 ms), 1% lows (`p99`) from ~23 FPS (~43 ms) to ~68 FPS (~14.8 ms), reduced > 50 ms stutters from ~28 to 0, cut combat audio updates from ~3.6 ms/f (14.5 ms max) to ~0.05 ms/f, and shortened MO2 USVFS `Init FileSystem` boot time from ~17.5 s to ~5.2-6.3 s. Numbers are approximate and will vary per CPU, GPU, resolution, and modlist.

- **Game Boot, Save Load & Level Load Overhaul**: Parallelized VFS startup scanning, `.db`/`.xdb` archive TOC decompression, `CHOM::terrain_load()`, `CModelPool::Prefetch()`, and `TREE-IB` `meshoptimizer` reordering via TBB, eliminated a redundant `level.geom` disk pass, and paused LuaJIT GC during level load.
- **LuaJIT GC64 Hysteresis & Time-Budgeted Parallel GC**: Fixed Windows `LUA_GCTIMEOUT` QPC scaling and replaced aggressive per-frame `LUA_GCSTEP` loops with heap-growth hysteresis (`lua_parallel_gc_trigger_mb`) and time-budgeted incremental slices (`lua_parallel_gc_budget_us`).
- **Combat Audio Occlusion & Deferred Scheduler Cap**: Early-out sound occlusion raycasts (`CDB::OPT_ONLYFIRST`) cached at 20 Hz per emitter, and capped `CSheduler` deferred AI time budget at `6.0 ms` (down from `66.0 ms`) to keep heavy gunfights smooth.
- **Runtime AVX2 / AVX-512 CPU & GPU Optimizations**: Added runtime CPUID-dispatched AVX2 bone palette matrix transpose (`BonePaletteSIMD`), Intel Masked Software Occlusion Culling (AVX2/AVX-512), 32-byte GPU grass instancing with TBB parallel visibility (`r__mt_details`), parallel scene-graph culling (`r4_parallel_cull`), TBB parallel bone and particle updates, non-sun light scissoring, null pixel shader sun shadow passes, per-frame cached tree grass-bender uploads, and overlapped sun cascade culling with HOM rasterization.

### Fixed
- **Tree Wind Motion Vector Frame Latch (`FTreeVisual`)**: Fixed `FTreeVisual_setup::calculate()` vs `FTreeVisual::Render()` comparing mismatched frame/viewport counters, improving TAA motion vectors on swaying foliage.

### Console Variables Added
| CVar | Range | Default | Description |
| :--- | :---: | :---: | :--- |
| `r4_cbuffer_skip_unchanged` | `0-1` | `1` | Skip `Map(WRITE_DISCARD)` on unchanged constant buffers |
| `r4_post_pingpong` | `0-1` | `1` | Ping-pong `rt_Generic_0`/`rt_Generic` across post-process passes |
| `r4_sun_cascade_cache` | `0-8` | `1` | Cache far sun shadow cascade (`1` = 4-frame cadence; `0` = off) |
| `r__mt_details` | `0-1` | `1` | Parallelize grass/detail visibility culling across TBB workers |
| `r4_parallel_cull` | `0-1` | `1` | Parallelize sun cascade, dynamic light, and main/SVP static culling |
| `r__mt_decouple` | `0-1` | `1` | Overlap Game Thread Frame N+1 with dedicated Render Thread Frame N submission |
| `r4_volumetric_froxels` | `0-1` | `1` | Enable Native DX11 Compute 3D Froxel Volumetric Fog & Lighting (`0` = legacy fallback) |
| `r4_volumetric_quality` | `0-2` | `1` | Froxel 3D grid resolution (`0` = `128x72x48`, `1` = `160x90x64`, `2` = `240x135x96`) |
| `r4_volumetric_range` | `30-250` | `120.0` | Maximum froxel volumetric fog & lighting distance (meters) |
| `r4_volumetric_density` | `0.0-4.0` | `1.0` | Global atmospheric scattering & volumetric fog density multiplier |
| `r4_volumetric_anisotropy` | `-0.5-0.92` | `0.65` | Henyey-Greenstein phase anisotropy controlling forward-scattering sun/spot beams |
| `r4_volumetric_temporal` | `0.0-0.96` | `0.90` | Temporal reprojection history blend factor (`0` disables temporal filtering) |
| `lua_parallel_gc_trigger_mb` | `8-512` | `16` | LuaJIT GC64 heap growth (MB) before starting a parallel GC cycle |
| `lua_parallel_gc_budget_us` | `100-5000` | `1500` | Per-frame time budget (us) for incremental parallel LuaJIT GC slices |
| `engine_cfg_ver` | `0-10000` | `1` | Stored `user.ltx` config schema version for automatic one-time default migrations |
