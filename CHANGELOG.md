# Changelog

All notable changes to **X-Ray Monolith (DX11 MT + True PIP + LuaJIT 2.1 GC64)** are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

---

## [Unreleased]

---

## [1.0.0-beta.6] - 2026-12-02

> **Beta Pre-Release (WIP)**: Modern unified DX11 shader cache & multi-threaded pre-warming, Forward+ rain/smoke lighting, GPU wind shockwaves, fused native scene composite, and major True PIP / legacy 3DSS / upscaling / audio bugfixes. Use `STALKER-Anomaly-DX11_v1.0.0-beta.6.zip` for normal play (profiling disabled), or `STALKER-Anomaly-ProfiledDX11_v1.0.0-beta.6.zip` if you want to capture Optick profiles (`prof_capture`) for bug reports. Manual `appdata/shaders_cache` deletion is no longer required — the new unified cache migrates and cleans up legacy cache files automatically on first launch.

### Added
- **Modern Unified DX11 Shader Cache & Multi-Threaded Pre-Warm Pipeline (`r4_shader_cache`, `r4_shader_prewarm`, `r4_shader_cache_clear`)**:
  - **No More Manual `shaders_cache` Deletion**: Replaces X-Ray's thousands of loose `appdata/shaders_cache/r4/*` files with a single content-addressed binary store (`appdata/shaders_cache/dx11_cache.bin`) keyed by a 128-bit hash of every shader's source, recursive `#include` tree, preprocessor macros, compile flags, `ShaderBus` version, and GPU/driver version. Modifying any shader, updating the EXE, installing shader mods, or updating GPU drivers automatically recompiles only affected shaders and migrates/cleans up the legacy `shaders_cache/r4/` folder automatically on first launch.
  - **Unified Caching for All Built-In DX11 Shaders**: All ~85 native compute/vertex/pixel shaders (Next-Gen Graphics, PCSS/PBR/Clustered Lighting, Post-Process, Wind Field, and 3D Froxel Volumetrics) now share the unified binary cache and pre-compile in parallel across all CPU cores on startup (`tbb::parallel_for`), cutting warm startup shader init to milliseconds.
  - **Multi-Threaded Level-Load Shader Pre-Warming**: Automatically records compiled legacy X-Ray shader permutations into a persistent manifest (`appdata/shaders_cache/dx11_manifest.bin`) and pre-compiles any missing or updated permutations in parallel across all CPU cores during level load with live `"Compiling shaders... X / Y (P%)"` loading-screen progress—eliminating in-game shader compilation stutters after updates or GPU driver upgrades while keeping warm loads instant.
- **Forward+ Clustered Lighting for Rain, Smoke & Particles (`r4_clustered_lights`, `r4_native_rain`)**:
  - Falling storm rain curtains, world smoke, gunsmoke, campfire plumes, and translucent particles are now dynamically illuminated by nearby flashlights, campfires, muzzle flashes, and lamps via the 3D light cluster grid.
- **Live GPU Wind Field & Blast Shockwave Simulation (`r4_native_wind`)**:
  - Wired explosions, anomaly blowouts, Burer/Pseudogiant shockwaves, and close gunshots into the 256x256 GPU wind-field simulation, driving synchronized wind gusts and blast rings across 3D volumetric mist/fog, storm rain curtains, and grass/tree foliage.

### Performance
- **Fused 4-in-1 Native Scene Composite & DX11 State Query Elimination**:
  - Merged native SSR, Sun GGX / Foliage SSS, Clustered Dynamic GGX, and POM self-shadowing into a single G-Buffer pass (`native_scene_composite.ps`), cutting full-screen memory bandwidth and removing redundant per-pass DX11 `Get*` COM state queries across native graphics and lighting passes.

### Console Variables Added
- `r4_shader_cache` (`0..1`, default `1`) — Enable unified content-addressed DX11 binary shader cache (`appdata/shaders_cache/dx11_cache.bin`).
- `r4_shader_prewarm` (`0..1`, default `1`) — Enable multi-threaded startup native shader pre-warming and level-load manifest pre-warming.
- `r4_shader_cache_clear` — Console command to purge the unified DX11 shader cache and permutation manifest on demand.

### Fixed
- **Hard Horizontal Seam / Cutoff on Close Wet Surfaces & Reflections (`r4_native_wetness`, `r4_native_ssr`, `r4_native_gtao`, `r4_native_ssgi`)**:
  - Fixed a razor-sharp camera-aligned seam where wetness, puddles, ripples, reflections, and AO abruptly cut off or changed appearance on floors, ledges, and walls within `1.35 m` of the camera (especially noticeable when looking down or standing near wet concrete). Replaced the `viewZ < 1.35` HUD depth heuristic across native wetness, SSR, GTAO, contact shadows, SSGI, motion vector prep, and TAA with an exact hardware-depth HUD mask pass (`rmNear` depth `<= 0.02`, blue-channel-only write into `rt_ssfx_motion_vectors.b`) that works uniformly with or without MSAA and across both modded and vanilla weapon shaders.
- **Duplicate Terrain Puddles & Stepped Parallax Layering in Puddles (`r4_native_wetness`, `ssfx_terrain_pom`, `ssfx_timedelta`)**:
  - Fixed terrain shaders stacking a second puddle/ripple/refraction layer underneath Native PBR Wetness & Dynamic Puddles by zeroing the terrain shader puddle water-level (`ssfx_terrain_pom.w`) whenever `r4_native_wetness` is active (seamlessly restored when `r4_native_wetness 0`).
  - Fixed `ssfx_timedelta.y` being hardcoded to `0` instead of the current frame counter, restoring per-frame IGN temporal dithering so terrain POM depressions smooth out cleanly under TAA/DLSS/FSR instead of showing static staircase layers inside puddles.
- **Laggy, Delayed, or Randomly Missing Knife, Detector & Scripted 2D Action Sounds (`luabind`, `xrSound`)**:
  - Fixed default-constructed POD userdata created by Lua scripts (`vector()`, `vector2()`, `matrix()`, `Frect()`, `Fbox()`, `flags32()`, etc.) retaining uninitialized recycled LuaJIT GC64 heap bytes (including NaN-boxed tag words) when allocated via the zero-GC in-place Luabind constructor. In `animation_common.script` (`snd_obj:play_no_feedback(..., sound_object.s2d, 0, vector(), ...)`), stale `NaN` bytes caused the sound emitter to immediately abort silently, while large finite garbage coordinates triggered OpenAL spatial attenuation or up to 3.5 seconds of speed-of-sound delay.
  - Hardened `CSoundRender_Emitter` so 2D sounds (`sm_2D`) always keep relative position `(0, 0, 0)`, never inherit 3D speed-of-sound distance delay, and no longer divide emitter priority by distance from world origin.
- **TAA / FSR 3.1.2 Compatibility, True PIP Scope Shaking, ADS Jitter & High-Zoom Z-Fighting (`r4_upscaler`, `r4_native_taa`, `r4_fsr3`, `svp_camera`)**:
  - Decoupled engine Native TAA / Upscaling (`r4_upscaler`, `r4_native_taa`) from the external script-driven `ssfx_taa` cvar when `r4_native_graphics 1` is active: turning off upscaling/TAA (`r4_upscaler 0` or `r4_native_taa 0`) now cleanly suppresses external TAA jitter and shader passes, while enabling Native TAA (`r4_upscaler 1`) always runs the temporal resolve even when `ssfx_taa.x` is `0` in older shader packs.
  - Fixed vertical sub-pixel shaking inside True PIP scope lenses under **FSR 3.1.2 (`r4_upscaler 3`)** and **Native TAA (`r4_upscaler 1`)**: fixed an inverted `dd.jitterOffset.y` sign in `r4_fsr3.cpp` (which previously doubled vertical Halton jitter to ~1.85 px inside reactive scope lenses instead of cancelling it) and passed the exact frame Halton-16 UV unjitter offset (`vTaaParams.zw`) into `native_taa.cs` for masked lens & 3D PDA bypass pixels.
  - Fixed whole-screen TAA/FSR/DLSS temporarily turning off and jittering during ADS aim-in animations by preventing `CRender::ResetSVPHistory()` from flushing `TargetMain`'s world temporal history when per-pixel scope lens masking (`ps_r4_native_graphics`) is active, preventing world-camera velocity fallback on HUD weapons/scopes in `native_taa.cs`, and decoupling `mPrevViewProj` validity from `r4_native_gtao`.
  - Fixed distant building signs and coplanar wall textures flickering/z-fighting through high-magnification True PIP scopes (such as the Leupold Mark 4 / CQBSS mounted behind a front sight or rail) by keeping the SVP world projection at full main-camera near-plane distance (`0.20 m`) while rendering the close weapon barrel and hybrid reflex sight with `svp_proj_hud` (`rmNear()`), restoring 40x distant 24-bit depth buffer precision.
  - Ensured Native XeGTAO always exports into `rt_ssfx_temp` / `rt_ssfx_ao` when external AO shaders are installed (even if `ssfx_ao.y` is `0`) so ambient occlusion is consistently applied to diffuse ambient lighting in `combine_1`.
- **Night Cloud Brightness, Dark Volumetric Fog, Excessive Rain Gloss/Puddles, Grass Base AO & Sun Brightness**:
  - Fixed overcast night clouds appearing overly bright compared to dark night terrain by properly gamma-linearizing dim night weather sky/fog colors and capping night auto-exposure lift on clouds and sky.
  - Fixed overly dark fog on overcast/foggy weathers by correcting ambient fog in-scattering equilibrium in 3D Froxel Volumetrics so shadowed mist converges naturally toward the active weather's `fog_color`.
  - Fixed excessive wet ground glossiness and near-100% water-sheet flooding during/after rain by tightening puddle slope gating, recalibrating puddle basin clustering (~18-28% natural flat-depression coverage), capping porous soil/mud wet sheen to realistic damp satin, and gating sky SSR away from rough damp dirt.
  - Fixed overly dark ambient occlusion rings at the base of grass and foliage by adding foliage-specific XeGTAO radius/intensity attenuation, removing a redundant second AO exponent, and lowering the default `r4_native_gtao_intensity` to `0.65` (with one-time `user.ltx` v4 migration alongside `r2_sun_lumscale 1.0` to prevent overblown sunlit hands and terrain).
- **True PIP Indoor Lighting, Transparent Scope Housings, ADS Zoom Snap & Legacy 3DSS Grass/Clarity (`r__svpscope`)**:
  - Fixed pitch-black indoor True PIP scopes (`r__svpscope 2`) when using headlamps or dynamic lights alongside screen-space shadow mods: initialized `rt_ssfx_sss*` targets to unshadowed white (`1.0`) and guarded `sss_id` per render target so `TargetSVP` never multiplies dynamic spotlights/point lights by an unrendered `0.0` buffer, and fixed scope-local exposure (`r__svp_local_exposure`) to read `TargetSVP`'s adapted luminance pool directly.
  - Fixed missing grass inside legacy 3DSS scopes (`r__svpscope 0`): restored the `mapScopeHUD` (`models_scope_zwrite`) depth-restore pass after HUD rendering so grass and LODs pass early-Z behind the scope opening, computed grass/LOD SSA thresholds against display resolution under DLSS/FSR upscaling, boosted center-cone grass SSA while aiming legacy 3DSS scopes, and deferred legacy 3DSS reticle rendering until after upscaling/TAA for crisp display-resolution scope clarity.
  - Added native True PIP compatibility for 3DSS **Transparent Sights** (`models_transparent_hud`), preventing translucent scope housings from disappearing when aiming with `r__svpscope 2`, and fixed the single-frame ADS zoom snap on fixed/hybrid optics (ACOG, Bravo4, HAMR).

---

## [1.0.0-beta.5] - 2026-12-01

> **Beta Pre-Release (WIP)**: Stability, visual polish, upscaling, and audio bugfix update for the `1.0.0` public beta. Use `STALKER-Anomaly-DX11_v1.0.0-beta.5.zip` for normal play (profiling disabled), or `STALKER-Anomaly-ProfiledDX11_v1.0.0-beta.5.zip` if you want to capture Optick profiles (`prof_capture`) for bug reports. Always delete `appdata/shaders_cache` after extracting.

### Fixed
- **Far Sun Shadow Flickering (`r4_native_pcss` + `r4_sun_cascade_cache`)**:
  - Fixed extreme strobing across distant terrain and buildings on cached far sun shadow cascades caused by the DX11 render graph and native post-process/lighting passes unbinding pixel-shader resource slots without invalidating X-Ray's shader resource state cache.
- **Crash Loading Saves with Custom/Mixed Grass Shaders (`dx10DetailManager_VS.cpp`)**:
  - Fixed a null-pointer crash in the legacy grass/detail render path when a detail vertex shader omits or declares a smaller `array` constant buffer than the default batch size (now dynamically clamps batch size to available cbuffer capacity and safely skips passes lacking `array`).
- **Floating Black Triangle Artifacts Above & Below Player (`g_legs 1`)**:
  - Fixed stretched pure-black triangles appearing in the sky when looking up and next to the weapon when looking down, caused by hidden child bones (head/arms) in `CKinematics::CopyBonesFrom` collapsing to different un-collapsed parent positions instead of a single ancestor point.
- **Speckled Light Flickering on Weapons & Scopes (`r4_native_ssr`, `r4_native_ssgi`)**:
  - Fixed noisy golden/bright flickering speckles across textured weapon receivers and scope tubes facing sunlight by switching HUD weapon reflections/GI to deterministic non-jittered sampling with soft HDR highlight compression and eliminating HUD self-bounce hits.
- **Native PBR Water Fog Mismatch & Dark Swamp Water (`r4_native_water`)**:
  - Fixed water cutting through heavy fog as dark patches (e.g., Great Swamps) by matching X-Ray's linear distance fog, height fog (`ssfx_fog`), and eye-adapted tonemapped fog color verbatim, and lifting overcast/murky deep-water ambient scattering so steep-angle water no longer crushes to black.
- **Native TAA Shimmering (`r4_native_taa`)**:
  - Reduced sub-pixel shimmering on gravel, grass, and tree silhouettes against the sky by raising stationary history convergence for 16-phase Halton jitter, disabling stationary disocclusion weight drops, adding stationary anti-flicker variance damping, and strengthening RCAS high-frequency noise damping.
- **Black / Crushed-Dark 3D Screen with Native Bloom (`r4_native_bloom`, Linux/DXVK & Modded Bloom Shaders)**:
  - Fixed a solid black or heavily crushed/bloom-only 3D viewport (while 2D HUD/UI remained visible) caused by (1) `DispatchAndExportBloom` unbinding its compute shader inside the multi-mip downsample/upsample loops, leaving the final bloom mip uninitialized on Linux/DXVK, and (2) writing `bloom.a = 1.0` into `rt_ssfx_bloom1`, which caused physical-bloom `combine_2_naa.ps` shader mods that interpret `bloom.a` as a linear scene-blend weight to wipe out the underlying scene. Native Karis bloom now re-binds compute state per mip, sanitizes all taps against `NaN`/`Inf`, composites directly onto the HDR scene target (`rt_Generic_0`) before AgX tonemapping (automatically disabled during NVG/HeatVision/HDR10 bloom), and clears `rt_ssfx_bloom1` to `(0, 0, 0, 0)` for universal modpack compatibility.
- **3D PDA & Wearable 3D Device Screens (Promin, Vektor, Detectors) with DLSS/FSR Upscaling (`r4_upscaler`)**:
  - Fixed the 3D PDA screen rendering pure black or showing a hall-of-mirrors feedback loop whenever dynamic render resolution scaling (DLSS/FSR Quality, Balanced, Performance, Ultra Performance) was active: `rt_ui_pda` is now allocated at native display resolution and `CBackend::OnFrameBegin()` switches to display resolution before pre-scene 3D PDA rendering so RTV/DSV dimensions match cleanly.
  - Fixed 3D HUD & camera-attached device screens (such as **Wearable Devices** Promin & Vektor `wd_ui.s` / `wd_crt*.s`) disappearing or failing depth tests under dynamic upscaling by clearing display-resolution `HW.secret_pBaseZB` and binding display-resolution `rt_upscaled_pos` to `$user$position` during post-combine 3D HUD/attachment UI replay so hardware Z-sorting and `wd_occlude()` depth occlusion run at full native display resolution.
- **Washed-Out Lighting & Over-Bright Interiors (`r4_native_ssgi`, `r4_native_exposure`, `r4_native_tonemap`)**:
  - Eliminated the runaway indirect-lighting feedback loop in enclosed bunkers and tunnels (e.g., Sidorovich's bunker) by physically multiplying bounced SSGI light by hit-surface linear diffuse albedo, reducing recursive multi-bounce gain below unity, grounding indirect bounce in corners/crevices via XeGTAO, and removing excessive specular sheen on matte interior walls.
  - Added a scotopic dark-scene ceiling to the 256-bin histogram auto-exposure so dark bunkers, underground labs, and nights remain moody and atmospheric instead of being auto-lifted into washed-out daylight.
  - Upgraded the AgX filmic tonemapper to preserve FP16 HDR highlight headroom above `1.0` (eliminating flat clipped sun/fire blobs) alongside a shadow-preserving black-point toe and subtle midtone S-curve contrast for deeper, grittier, higher-contrast Zone atmosphere without crushing near-black detail.
- **Blown-Out Sun & Sunlit Cloud Glare (`r4_native_clouds`, `r4_native_sky`, `r4_volumetric_froxels`)**:
  - Fixed a giant flat yellow-white sun blowout across the sky and sunlit clouds (unaffected by toggling bloom) caused by unclamped HDR weather-mod `sun_color` values stacking across 3D volumetric cloud forward scattering, the Mode 1 Mie sky aureole, and froxel sun scattering, then hard-clipping at `1.0` in AgX. Soft-compressed extreme sun radiance in clouds/sky/froxels, tightened the Mie solar aureole, added cloud highlight roll-off, and preserved HDR headroom through AgX so the sun and sunlit cloud silver-lining keep crisp natural detail.
- **Crash When Shooting NPCs / Placing Script Wallmarks (`ScriptWallmarksManager`, `script_attachment`)**:
  - Fixed a use-after-free access violation inside `ScriptWallmarksManager::FindSection` (`ucrtbase!strcmp`) triggered when combat/blood-decal scripts passed dynamically constructed Lua strings to `wallmarks_manager():place()` and LuaJIT GC later collected the raw `LPCSTR` pointer cached in `ScriptWallmarksArray::m_section`. Replaced raw `LPCSTR` storage with engine-owned `shared_str` in both `ScriptWallmarksArray::m_section` and `script_attachment::m_script_ui_func`, and added null visual/section guards.
- **Missing or Cut-Off Inventory / Weapon Equip & Unequip Sounds (`CScriptSound`, `HUD_SOUND_COLLECTION_LAYERED`)**:
  - Fixed fire-and-forget one-shot script sounds (such as inventory weapon equip/unequip/pickup sounds played via local `sound_object` instances in `itms_manager.play_item_sound` and `utils_obj.play_sound`) being randomly silenced or cut off mid-playback when LuaJIT GC finalized the temporary `CScriptSound` userdata (`~CScriptSound` now detaches active non-looped emitters so they finish naturally while still stopping dropped looped sounds).
  - Fixed a use-after-free on `alias_to_play` inside `HUD_SOUND_COLLECTION_LAYERED::PlaySound` when a Lua `on_before_play_hud_sound` callback overrode a weapon/HUD sound's `section`/`line`, which could intermittently drop overridden weapon sounds.
- **Random Crash on Post-Process / Color-Map Texture Load (`r__mt_decouple`)**:
  - Fixed a random `d3d11.dll` access violation during gameplay (most visible on Linux/DXVK when entering anomaly, radiation, or post-process zones) caused by `ColorMapManager::UpdateTexture()` calling `CTexture::surface_get()` -> `CTexture::ProcessStaging()` (`HW.pContext->CopyResource`) directly from the Game Thread while the decoupled Render Thread was concurrently using the D3D11 immediate context. Both `ColorMapManager::UpdateTexture()` and `CTexture::ProcessStaging()` now safely drain the Render Thread if invoked off the Render Thread.
- **FSR 3.1.2 Compatibility & Resource Leak (`r4_upscaler 3`)**:
  - Unbound stale PS/CS shader resource and UAV bindings prior to FidelityFX FSR 3.1.2 dispatch and fixed a per-frame COM texture reference leak during upscaler evaluation.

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
