# Changelog

All notable changes to **X-Ray Monolith (DX11 MT + True PIP + LuaJIT 2.1 GC64)** are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

---

## [Unreleased]

---

## [1.0.0-beta.4] - 2026-11-30

> **Beta Pre-Release (WIP)**: Major feature update for the `1.0.0` public beta adding the built-in Next-Gen Graphics overhaul, NVIDIA DLSS 4.5 / AMD FSR 3.1.2 / NVIDIA Reflex, 1M+ object ID limit, Freecam overhaul, runtime AVX2 acceleration, and Beta 3 grass/PIP scope fixes. This build is still a work in progress and some features may have rough edges -- please report bugs with screenshots, videos, and your `appdata/logs/xray_*.log`. Use `STALKER-Anomaly-DX11_v1.0.0-beta.4.zip` for normal play (profiling disabled), or `STALKER-Anomaly-ProfiledDX11_v1.0.0-beta.4.zip` if you want to capture Optick profiles (`prof_capture`) for bug reports. Always delete `appdata/shaders_cache` after extracting.

### Added
- **Built-In Next-Gen Visual Overhaul (`r4_native_graphics`, on by default)**:
  - **Realistic Water (`r4_native_water`)**: Animated rolling waves, crystal-clear shoreline depth, sunlight caustics shimmering on riverbeds, reflections of the live sky and clouds, shoreline foam, and raindrop ripples that stay dry under bridges and roofs.
  - **Ambient Occlusion & Bounce Lighting (`r4_native_gtao`, `r4_native_ssgi`)**: Richer contact shadows in corners, under props, and on your weapon/hands, paired with soft color-bounced indirect lighting from sunlit walls, campfires, and interiors.
  - **Soft Sun Shadows & Fine Surface Shadows (`r4_native_pcss`, `r4_native_contact_shadows`, `r4_native_pom`)**: Distance-softened sun shadows with smooth transitions across shadow distances, fine screen-space contact shadows on grass, debris, and your weapon, and micro-relief self-shadowing that brings out brick mortar, rough bark, and rocky ground.
  - **Enhanced Reflections, Sun Glint & Sunlit Foliage (`r4_native_ssr`, `r4_native_pbr_lighting`, `r4_native_foliage_sss`)**: Realistic reflections on puddles, wet roads, and weapons, crisper sunlight highlights on metallic and rough surfaces, and warm backlit glow through leaves and grass when looking toward the sun.
  - **Dynamic Rain, Wetness & Puddles (`r4_native_wetness`, `r4_native_rain`, `r4_native_visor_rain`)**: Rain gradually darkens porous surfaces, forms expanding puddles with concentric raindrop ripples that slowly dry out after a storm, adds layered wind-blown rain curtains, and beads sliding raindrops on your helmet visor while keeping interiors and overhangs dry.
  - **3D Volumetric Clouds, Cloud Shadows & Upgraded Volumetric Fog (`r4_native_sky`, `r4_native_clouds`, `r4_native_cloud_shadows`, `r4_volumetric_height_fog`, `r4_volumetric_multiscatter`)**: Drifting 3D clouds that cast moving shadows across the Zone, glowing multi-scattered sunbeams, low-lying mist banks in valleys and swamps, and atmospheric haze around campfires and anomalies. Preserves weather-mod skyboxes (such as Atmospherics) by default.
  - **Modern Anti-Aliasing, Bloom, Auto-Exposure & Filmic Color (`r4_native_taa`, `r4_native_bloom`, `r4_native_exposure`, `r4_native_tonemap`, `r4_native_shadow_stab`)**: Cleaner anti-aliasing with sharpening that keeps PIP scopes and 3D PDAs crisp, softer firefly-free bloom, smoother eye adaptation when moving between dark interiors and bright daylight, optional AgX filmic color grading, and shimmer-free sun shadows.
  - **Aim-Down-Sights Depth of Field, Motion Blur & Dynamic Wind (`r4_native_dof`, `r4_native_mblur`, `r4_native_wind`)**: Subtle optical bokeh around your sights and PIP optics while keeping the scope sight picture razor sharp, optional directional motion blur (off by default) that excludes weapons and scopes, and a live wind simulation driving foliage and weather gusts.
- **NVIDIA DLSS 4.5 / DLAA, AMD FSR 3.1.2 & NVIDIA Reflex (`r4_upscaler`, `r4_reflex`)**:
  - Built-in **NVIDIA DLSS 4.5 / DLAA** (with Transformer model presets) and **NVIDIA Reflex** low-latency mode -- official signed Streamline `v2.14.16` and DLSS `v310.9.16` runtime DLLs are bundled in `bin/` so DLSS works out of the box on RTX GPUs.
  - Built-in **AMD FidelityFX FSR 3.1.2** compiled directly into the executable, working out of the box on AMD, Intel, and NVIDIA GPUs with zero extra files required.
  - Live resolution scaling without needing to restart the game, automatic texture sharpness compensation, and full native-resolution UI, HUD, 3D PDA, and crisp PIP scopes.
- **New In-Game Graphics & Upscaling Menus**:
  - Added **Next-Gen Graphics** and **Upscaling & Latency** pages under `Options -> Modded EXEs -> Visual`, featuring one-click **Performance / Balanced / Ultra** presets (`r4_native_preset`), a one-click **Optimize Legacy FPS Traps** button (`r4_optimize_legacy`), and individual sliders/toggles for every visual effect.
- **16x Larger Object & Item Limit (`1,048,575` Simultaneous IDs)**:
  - Raised the engine's object/item ID ceiling from `65,535` to over 1 million so massive modpacks and long playthroughs no longer run out of IDs and crash.
  - Existing saves load seamlessly, and legacy mods that scan up to `65534` are handled automatically (`lua_65534_loop_replacement`).
- **Modern Freecam / Photo Mode (`freecam` / `demo_record`)**:
  - Overhauled the debug camera with smooth framerate-independent mouse look, `WASD` flight, `E`/`Space` up, `Q`/`C`/`Ctrl` down, `Mouse Wheel` speed adjustment, `1`-`4` speed presets, `Shift` sprint, `Alt` slow crawl, `Z`/`X` FOV zoom, `[`/`]` camera roll, `P` world freeze (fly freely at full FPS with no `"Paused"` overlay), `H` clean HUD toggle, `Enter` actor teleport, and `F1` on-screen controls help.

### Performance
- **Automatic AVX2 CPU Acceleration (`r__simd_avx2`, on by default)**:
  - Automatically detects modern AVX2/FMA3 processors at startup to speed up grass visibility culling, particle physics, and character bone math while staying 100% compatible with older CPUs.
- **Faster Dynamic Lighting & Shadows (`r4_clustered_lights`, `r4_static_shadow_cache`)**:
  - Added clustered dynamic lighting for smoother performance around multi-light scenes and smart shadow caching for distant stationary lamps and campfires.
- **Smoother Gameplay & Fewer Micro-Stutters**:
  - Dramatically reduced Lua garbage-collection hitches during long sessions and raised the default parallel GC threshold (`96` MB, automatically migrated in `user.ltx`).
  - Spread heavy A-Life squad spawns across frames (`spawn_antifreeze_budget_ms`) to eliminate sudden 35-40 ms traversal hitches.
  - Eliminated micro-stutters when quickly aiming in and out of True PIP scopes.

### Fixed
- **Missing Grass with Decoupled Render Thread (`r__mt_decouple 1`)**:
  - Fixed all grass disappearing when `r2_mt` was turned off or after opening menus/console while the decoupled Render Thread was enabled.
- **True PIP Scopes (Dynamic Zoom, Tinted Lenses, Distortion & Thermal Modes)**:
  - Fixed variable-zoom PIP scopes losing mouse-wheel zoom in/out on 3DSS/Zona weapon configs.
  - Restored realistic reflective tinted scope lenses when un-aimed, fixed sight-picture distortion and the black semicircular bar at the bottom of scopes like the Leupold, and fixed thermal scopes getting stuck when switching to their non-thermal view.
  - Removed outdated bundled 3DSS script/shader overrides so modern modpack scope menus and reticle profiles work properly.
- **PIP Scope Weapon Flicker (`r__mt_decouple 1`)**:
  - Fixed violent weapon texture flickering and ghosting while aiming through True PIP scopes with the decoupled Render Thread enabled.
- **First-Person Legs & Player Shadow Glitches (`g_legs 1`, `r__actor_shadow on`)**:
  - Fixed stretched/disconnected limbs, rigid bind-pose torso snapping, and misaligned weapon attachment shadows on the player's first-person legs and body shadow.
- **3D PDA & Freecam Stability**:
  - Fixed rare crashes when scripts swap shaders on active 3D PDAs or visuals while the decoupled Render Thread is running, and fixed `demo_record` / `demo_play` crashing if typed from the main menu.
- **Screen Space Shaders 24 (SSS 24) & Modpack Shader Compatibility**:
  - Added full engine compatibility for Screen Space Shaders 24 (SSS 24), widened shader-pack console variable limits, and fixed early-startup crashes so popular weather and shader modpacks load cleanly alongside the new engine.

### Console Variables Added
- **Graphics Master & Presets**: `r4_native_graphics`, `r4_native_preset`, `r4_optimize_legacy`
- **Upscaling & Latency**: `r4_upscaler`, `r4_upscaler_quality`, `r4_dlss_preset`, `r4_upscaler_automipmap`, `r4_reflex`
- **Shadows & Lighting**: `r4_native_gtao` (`_quality`, `_radius`, `_intensity`), `r4_native_contact_shadows` (`_quality`, `_len`), `r4_native_ssgi` (`_quality`, `_intensity`, `_radius`), `r4_native_pcss` (`_softness`), `r4_native_pbr_lighting`, `r4_native_foliage_sss`, `r4_native_pom` (`_strength`), `r4_native_shadow_stab`, `r4_clustered_lights`, `r4_static_shadow_cache`
- **Water, Reflections & Weather**: `r4_native_water` (`_quality`, `_turbidity`, `_reflections`, `_caustics`), `r4_native_ssr` (`_quality`, `_intensity`, `_max_roughness`), `r4_native_wetness`, `r4_native_puddle_amount`, `r4_native_wetness_override`, `r4_native_rain` (`_intensity`), `r4_native_visor_rain` (`_strength`), `r4_native_wind` (`_strength`)
- **Sky, Clouds & Volumetrics**: `r4_native_sky` (`_blend`), `r4_native_clouds` (`_coverage`), `r4_native_cloud_shadows`, `r4_volumetric_multiscatter`, `r4_volumetric_height_fog`
- **Post-Processing & Camera**: `r4_native_taa`, `r4_native_rcas_sharpness`, `r4_native_bloom` (`_intensity`, `_threshold`), `r4_native_exposure`, `r4_native_tonemap`, `r4_native_dof` (`_strength`), `r4_native_mblur` (`_strength`), `freecam`
- **Engine & Performance**: `r__simd_avx2`, `lua_65534_loop_replacement`, `alife_id_stats`, `spawn_antifreeze_budget_ms`

### Fixed
- **Missing Grass with Decoupled Render Thread (`r__mt_decouple 1`)**:
  - Fixed all grass disappearing under `r__mt_decouple 1` when `r2_mt` (`R2FLAG_EXP_MT_CALC`) was disabled in `user.ltx` or after skipped render frames (menu/console/toggling decouple), by clearing `m_visibles` idempotently in `CDetailManager::UpdateVisibleM()`, removing the brittle `(frame_rendered + 1) == current_frame` lockout in `CDetailManager::MT_CALC()`, and running `Details->MT_CALC()` during `CRender::ExtractFrame()` whenever `MT_CALC` is not registered on `seqParallelRender`.
- **True PIP Scope Dynamic Zoom, Lens Reflections, Sight Picture Distortion & 3DSS Modpack Compatibility**:
  - Fixed variable-magnification PIP scopes losing mouse-wheel zoom in/out on 3DSS/Zona configs that author a single `magnification = N` with `scope_dynamic_zoom` on the weapon, scope, or upgrade (`pip_optic_profile.script`, `zzz_extra_scope_features.script`), preventing `CWeapon::UpdateZoomParams()` from downgrading dynamic scopes to fixed zoom.
  - Upgraded the shipped True PIP scope shaders (`scope_common.h`, `scope_3dss_common.h`, `scope_color_write.ps`, `scope_custom_image.h`, `scope_custom_reticle.h`, `scope_custom_shadow.h`, `scope_custom_lens.h`) to replace the stubbed `scope_custom_lens.h` with full 3-layer HSV tinted glass reflections/specular/dirt/vignette (restoring reflective tinted scope lenses when un-aimed), integrate `svp_hooks_*.h` physical optics, eliminate the black semicircular bottom bar on scopes like the Leupold and sight-picture distortion, and guard thermal/optical `"no thermal"` mode (`markswitch_current >= 2`) against zeroed `LENS_COLOR`.
  - Removed the stale `gamedata/scripts/z_3d_scopes_mcm.script` and redundant `models_reflex_reticle*.s` files that previously overwrote modern 3DSS modpack MCM/reticle-profile/mark-switch scripts.
- **PIP Scope HUD Weapon Texture Flicker & Frozen Motion Vectors on Decoupled Render Thread (`r__mt_decouple 1`)**:
  - Fixed `CRenderDevice::SnapshotRenderFrame()` (`device.cpp`) overwriting `m_rt_view.dwViewport` back to `0` every frame when `r__mt_decouple 1` was active, which caused `CSkeletonX::_Render()` to lock `Parent->CurrentFrame` on the first scoped frame and freeze `Matrix_Prev` / `mRenderTransform_prev` at the old hipfire pose, generating huge fake HUD weapon motion vectors and causing violent gun texture ghosting/flicker under TAA and motion blur while scoped in with True PIP. Also updated `rendertarget_phase_blur.cpp` to read the Render Thread viewport counter.
- **New-Game / Lua `utils_stpk.script` Crash with 32-Bit Object IDs**:
  - Added `SEngineSpawnPacketScope` and `SLuaStatePacketIDScope` (`net_utils.h`, `NET_utils.cpp`, `xrServer_Object_Base.cpp`, `xrServer_Objects*.cpp`, `spawn_overlays.cpp`) so direct Lua `se_obj:STATE_Write` / `STATE_Read` calls from legacy packet parsers preserve vanilla 16-bit object ID layout while engine `Spawn_Write` / `Spawn_Read`, `.scop` saves, and network events keep full 32-bit object IDs.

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
