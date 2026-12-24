# Changelog

All notable changes to **NextRay Engine** (multithreaded DX11 + True PIP + LuaJIT 2.1 GC64 for S.T.A.L.K.E.R. Anomaly 1.5.3) are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

---

## [1.0.8] - 2026-12-23

**New**
- The profiling build is now `ProfiledDX11.exe`, so it no longer replaces your normal game exe
- Added aim sensitivity sliders for 1x, 2x, 4x, 8x and 16x zoom in Control -> Mouse
- Your gun and its attachments are now see-through in True PIP scopes and fade out as you zoom in
- Added a Weapon Fade in Scope slider to the PIP menu if you want the solid gun back
- Added a Hide Weapon in Scope option to the PIP menu if you never want to see your gun in the scope
- Added an Interior Darkness slider to Advanced Graphics that makes the inside of buildings darker without touching the outdoors (off by default)
- Added headings to the Advanced Graphics menu so settings are easier to find
- Quality Preset in Advanced Graphics now has Off, Low, Medium, High and Ultra (Off turns every native effect off and falls back to your SSS and Atmospherics settings, and picking a preset previews what it changes before you apply it)
- Textures now load only as sharp as they look on your screen, cutting VRAM use on distant objects with no visible difference
- Uncompressed mod textures are now compressed in the background while you play and use about a quarter of the VRAM on your next launch (cached in `appdata\textures_cache`, up to 8 GB, without touching your mod files)
- Switched DLSS to Transformer Preset K for sharper, cleaner upscaling
- Added `get_motion_length` for modders
- The log now notes when an object loses its scripts after a script crash

**Fixes**
- Faster CPU and GPU performance from overlapping camera, occlusion culling, shadow and rain work with the render thread
- Faster rain performance by caching static roof rain shadowmaps instead of redrawing them every frame
- Faster sun shadows by reusing the middle sun cascade on alternate frames and staggering cascade updates
- Faster texture streaming by skipping shadow passes and reducing CPU overhead
- Overhauled Native Contact Shadows so held weapons and hands cast proper shadows
- Reset the default Contact Shadows length to 1.0 (and migrated old values) to fix dark artifacts on guns and terrain
- Fixed heavy ghosting with DLSS and FSR upscaling
- Fixed pixelated and blocky shading on character faces with DLSS
- Fixed smeared and ghosting tree canopies with TAA
- Fixed grass dancing and jittering when using FSR 3.1
- Fixed mid-range stalker NPCs ghosting with DLSS, FSR and TAA
- Fixed secondary and canted thermal sights not working properly under True PIP and upscaling
- Fixed blocky pixelation in canted thermal sights, legacy thermal scopes and HeatVision when using DLSS or FSR
- Fixed the player's own body shadow missing parts
- Fixed typing in menus like the F7 item spawner triggering in-game character keybinds
- Fixed NPCs getting stuck in frozen poses during gameplay
- Fixed NPCs sometimes being drawn or hit with a half-updated pose
- Fixed the game shrinking into the corner of a white or black screen with DLSS or FSR while holding some scopes and sights
- Fixed True PIP scopes getting darker the more you zoom in
- Fixed rain drops landing on the scope lens while you are indoors
- Fixed the gun disappearing from True PIP scopes when a laser is mounted on the top rail
- Fixed sight dots showing on top of the scope when the weapon is faded out
- Fixed wet ground flashing white near the edges of the screen when you look around
- Fixed the shadow of the PDA and detectors floating in front of your body shadow
- Fixed a crash when a mutant could not find a path to its target
- Fixed a crash in menus after a window was closed
- Fixed a crash when an NPC takes over an enemy that is being removed
- Fixed a crash when a script registers the same item twice
- Fixed a shutdown crash or hang when closing the game with DLSS and Streamline active
- Fixed the Quality Preset in Advanced Graphics jumping back to Custom after you pick one
- Fixed turning Native Graphics off or selecting the Off preset altering SSS 24 settings
- Fixed changes made right after picking a Quality Preset sometimes being lost
- Fixed patches of ground staying dry with hard straight edges in the rain
- Fixed saves taking minutes to load on big mod lists
- Fixed a false freeze report appearing in the log every time the game starts
- Fixed Native Bloom barely showing up in most weathers so lamps, fires and the sun glow again
- Fixed wide dark halos around thin things like grass, wires and fences with Native AO
- Fixed sun shafts and light beams disappearing when Native Graphics is turned off
- Fixed puddles barely forming in heavy rain by raising the default puddle level
- Fixed frozen water looking like smooth dark blue streaks with the SSS ice version on winter mods like Project INVERNO
- Fixed the player being listed as an online stalker for scripts
- Fixed textures taking too long to sharpen after loading a save, turning around or fast travelling
- Fixed some textures staying blurry when video memory runs low
- Fixed Sunrise suits, Holosun sights and some ground textures always taking full video memory
- Fixed old contact shadows staying frozen on screen after turning Contact Shadows off
- Fixed a close lamp missing its contact shadows when far lamps had taken all the slots
- Fixed Local lighting for grass and details (`r2_lights_details`) doing nothing when grass shadows are on
- Fixed a small memory leak in binocular target markers
- Fixed auto-exposure brightness drifting in SDR with upscaling
- Fixed motion blur running before upscaling and missing motion vectors on water
- Removed Native Global Illumination since it cost FPS without a visible difference
- Removed Volumetric Rain since it made rain harder to see and cost FPS in storms (your SSS rain settings now control rain)

---

## [1.0.7] - 2026-12-21

**New**
- Added a Contact Shadows Strength slider in Visual -> Native Graphics (`r4_native_contact_shadows_strength`)
- Added automatic freeze stack dumps to the log if the game ever hangs during loading or gameplay
- Added the NextRay Engine version and build type to the top of `xray_*.log`

**Fixes**
- Big performance boost when aiming down True PIP scopes (cut GPU overhead by over 60% and fixed CPU spikes from viewport switching and off-screen particles)
- Overhauled Native TAA to look much sharper while moving the camera, clean up shimmering wires and fences, and run faster
- Fixed True PIP scopes looking blurry when using DLSS or FSR upscaling
- Fixed fixed-zoom switch scopes (like Specter and Valday) showing huge shadow moons at max zoom
- Fixed freezes and infinite loading screens during level transitions (like Rostok to Garbage) and when loading saves with mods like zoneOS or Wearable Devices
- Fixed rare gameplay freezes during animation updates, texture uploads, and model unloading
- Fixed overly dark contact shadows on grass and foliage
- Fixed heavy FPS drops during rain around dense areas like Rostok Bar
- Fixed the frame limiter sleeping too long and tanking FPS when running below the cap

---

## [1.0.6] - 2026-12-20

**Fixes**
- Fixed an immediate crash on maps with SSS 24 water waves introduced in v1.0.5

---

## [1.0.5] - 2026-12-20

**Fixes**
- Fixed campfire lighting cutting off completely when looking away from the fire
- Fixed random multi-second hard FPS drops and lingering lag after fast traveling on large maps
- Fixed black screen when using DLSS or FSR upscaling during rain with helmet raindrops enabled or while using night vision
- Fixed Auto-Exposure turning the screen pitch black around toxic, psy, fire, or electric anomalies
- Fixed turning PIP scopes off causing a colorful sky "light show" and broken 3D scopes
- Fixed missing red dots on canted sights paired with thermal scopes
- Fixed loading a level-transition autosave (such as Army Warehouses) spawning you and your companions out of bounds underneath the previous map
- Fixed rare crashes and infinite loading screens during level transitions
- Fixed random crashes during animation updates (such as pulling out a detector or switching equipment while nearby characters animate)
- Fixed crash logs on release builds showing empty stack traces instead of readable crash info
- Fixed standing on roofs above cellars or bunkers (such as in Rookie Village) causing the outdoor world to disappear
- Fixed weather staying permanently stuck after closing the Debug Weather Editor and loading another save
- Fixed combat stutters and frozen NPCs or mutants during large firefights
- Fixed Screen Space Shaders TAA being blocked when disabling native TAA or upscaling, and made native TAA sharper when moving the camera
- Fixed broken water surfaces with SSS 24 water waves, overly bright snow with Global Illumination, and terrain disappearing near fire sources

---

## [1.0.4] - 2026-12-19

**New**
- Added a gameplay option to finish inserting the current shotgun shell before cancelling a reload (`g_shotgun_finish_shell_on_cancel`)
- Added a Terrain Puddle Level Scale slider in Visual -> Native Graphics (`r4_puddle_level_scale`) so terrain texture packs like IXRTR or Misery can push puddle levels higher without resetting on map loads
- Added a startup warning popup if you accidentally launch the wrong executable (like `AnomalyDX11AVX.exe` instead of `AnomalyDX11.exe`)

**Fixes**
- Fixed a crash when breaking boxes or triggering mutant reactions with missing animations
- Fixed anomalies and their lights randomly disappearing at close or medium range
- Fixed the Vektor-2M wrist detector beep light strobing intensely and casting bright flashes across your weapon and surroundings
- Fixed glowstick lighting cutting off in hard pie-slice patches across grass and first-person arms
- Fixed companions stopping dead at long barriers (like the Cordon railway fence) instead of routing around to the bridge, and kept them at full catch-up speed on long detours
- Fixed old reloaded corpses (like Lost Signal bodies) endlessly spazzing in corners and tanking framerate nearby
- Fixed staggered stalkers continuing to shoot while playing their stagger animation
- Fixed red dots missing on canted reflex sights paired with a primary scope
- Fixed turning PIP scopes off showing a solid white circle inside 3D scope lenses
- Fixed mixed shotgun ammo types resetting on save/load and fixed shotgun unjam animations
- Fixed rare crashes when tutorial or campfire prompts close, plus upstream fixes for level transitions and cover handling
- Fixed ghosting and smearing around night vision tube edges, gasmask overlays, and held weapons when moving the camera quickly with DLAA, DLSS, FSR, or TAA
- Fixed blurry True PIP scopes and reticles when using DLAA, DLSS, or FSR
- Fixed 3D PDA screens, reflex sights, and weapon laser dots shaking when upscaling or TAA is enabled
- Fixed terrain puddles and the SSS Parallax Water Level slider not responding when using DLSS/FSR scaling or after changing video settings
- Fixed framerate drops and grass stutters after fast traveling across large maps like the Swamps

---

## [1.0.3] - 2026-12-18

**New**
- Renamed graphics and upscaling menu options to standard game names (TAA, DLAA, FSR Native AA, Ambient Occlusion, Global Illumination, Contact Shadows, etc.)

**Fixes**
- Fixed bullet holes, wallmarks, rain wetness, and dynamic lights not showing up properly inside PIP scopes
- Fixed bright white edges on grass near screen borders and sun shadows disappearing near screen edges when looking toward the sun
- Fixed dark halos and ghosting trails around held weapons and moving characters with Ambient Occlusion and TAA
- Fixed oversharpened fence and roof edges and slightly soft distant textures when using TAA
- Fixed overly dark lighting and atmosphere on Atmospherics 2.69 and G.A.M.M.A.
- Fixed heat/anomaly distortion blur and optional Atmospherics clarity looking blank when bloom and volumetric fog are on

---

## [1.0.2] - 2026-12-17

**New**
- Added native engine-side prone fix (your character body, bullet hitboxes, shadow, and NPC line-of-sight now physically lie flat when prone, works on all outfits with no extra mods needed)
- Added True PIP support for 3-channel dual focal plane reticles and flipped-lens thermal scopes

**Fixes**
- Fixed pause menu music and script sounds leaking or overlapping into gameplay after loading a save on the same map
- Fixed Looting Takes Time Redux item silhouettes and loading spinners not showing up
- Fixed Mags Reloaded magazine loading spinners not showing up
- Fixed save-load crashes when a modpack update removes or disables a mod with leftover objects in an existing save (like disabling First Person Visible Body in G.A.M.M.A.)
- Fixed digital/thermal screen scopes (EOTS-62/ThermX Eliminator, Gauss Rifle scope, etc.) showing black top/bottom bars and a shrunken reticle with True PIP on
- Fixed thermal scopes rendering completely black when True PIP is off and DLSS/FSR upscaling is on
- Fixed wet roads and puddles suddenly darkening when looking down with native reflections (`r4_native_ssr`) enabled

---

## [1.0.1] - 2026-12-17

Bugfix release addressing post-1.0.0 reports across level transitions, AI, UI, scopes, shadows, and modpack compatibility.

**Fixes:**
- Fixed certain level transitions (Agroprom to Garbage, Agroprom to Yantar, Dead City to Army Warehouses) bouncing you right back to the previous level on load.
- Fixed companions and nearby NPCs stopping or lagging behind when out of view behind the player.
- Fixed hit registration issues on save load where bullets could pass through characters, and fixed high object IDs getting truncated in script bullet callbacks on long saves.
- Fixed crashes when a custom outfit or mod requests a missing animation (now logs a warning instead of crashing).
- Fixed the BHS HUD radiation bar staying empty while taking radiation damage.
- Fixed the equipment panel background turning transparent when moving a single multi-use item (like repair kits or vodka) in the inventory.
- Fixed invisible 3D weapon icons in the inventory (such as with Attachable Tacticoolness / OWC) with decoupled rendering enabled, in both direct and atlas modes (`r4_atlas 0` and `1`).
- Fixed DLSS/FSR settings resetting back to Screen Space Shaders 24 MCM values on launch after changing them in the Modded Exes Upscaling menu.
- Fixed weapon barrels and attachments disappearing inside True PIP scopes when aiming down at grass or nearby ground.
- Fixed flat-screen thermal scopes (like the ECHO 1-2x30mm) showing a circular cutout in the corners and appearing too zoomed out, and fixed oversized reticles on dual focal plane scopes (like the March-F Shorty).
- Fixed grass shadows disappearing or flickering while panning the camera left and right.
- Fixed the held weapon shadow floating in front of your body shadow when first-person legs (`g_legs 1`) are enabled.
- Fixed indoor doorway and stairwell walls briefly disappearing at certain viewing angles (such as the 100 Rads Bar entrance).
- Fixed bright grey puddle reflections bleeding through shallow water in Great Swamps with SSS 24 water.

---

## [1.0.0] - 2026-12-16

First official 1.0 release for Anomaly 1.5.3 (DX11). Built for big modpacks like G.A.M.M.A. with higher FPS, smoother combat, faster loading, 64-bit script memory, DLSS/FSR, upgraded lighting, and True PIP scopes.

**Performance & Engine:**
- Dedicated render thread (`r__mt_decouple`) so the game and graphics run on separate CPU threads at the same time.
- 64-bit LuaJIT 2.1 (`GC64`) built into the exe. Gets rid of the old 2 GB script memory crash limit, smooths out script stutters, and auto-loads older Modded Exes saves.
- Raised the object and item ID limit from 65,535 to over 1 million so long playthroughs and big modpacks don't run out of IDs.
- Better CPU and firefight performance: uses AMD X3D V-Cache / Intel P-cores automatically, uses AVX2 / AVX-512 when available, runs physics and particles in parallel, spreads out squad spawns, and smooths out AI and audio overhead.
- Much faster startup and save loading (~35-40% faster on G.A.M.M.A.) plus a unified DX11 shader cache that rebuilds changed shaders on its own. You don't need to delete `shaders_cache` anymore.
- Built-in GPU grass rendering and culling, faster world geometry culling, static light shadow caching, texture streaming to keep VRAM down, and lower input lag (`r4_low_latency`).

**Graphics & Upscaling:**
- Built-in NVIDIA DLSS 4.5 / DLAA, NVIDIA Reflex, AMD FSR 3.1.2, and Native TAA with live resolution scaling. Menus, HUD, 3D PDAs, and scope lenses stay at full native resolution.
- 3D volumetric fog and lighting (`r4_volumetric_froxels`) with sunbeams, flashlights, campfires, anomalies, and weather fog.
- Built-in bounce lighting, ambient occlusion, contact shadows, puddle/wet-surface reflections, bloom, auto-exposure, dynamic lighting on storm rain/smoke/campfires, and a live wind system that reacts to explosions and gunshots.

**Scopes, Mods & Tools:**
- True PIP scopes (`TheLostInPlace`) with proper eye relief, hybrid optics, and an in-game optic editor.
- Plug-and-play support for G.A.M.M.A., Screen Space Shaders 24, Atmospherics 2.69, 3DSS v5, Wearable Devices, and Beef's NVG.
- Synced with the latest upstream `xray-monolith` (`dev-mt`, Shader Bus v8, ImPlot, `details_reload`, HDR10 screenshots, and new script APIs).
- New in-game *Next-Gen Graphics* and *Upscaling & Latency* menus, smoother `freecam` / photo mode (world freeze, HUD toggle, FOV zoom, teleport), and timestamped `prof_capture` files.

**Fixes:**
- Fixed 2 GB LuaJIT memory crashes, 65,535 object ID crashes, long save-load freezes, and AMD RX 9000 load freezes.
- Fixed crashes from older Modded Exes saves, trader restocks/item duping, AI vision, script decals, and `lua_use_functor_cache 1`.
- Fixed cut-off inventory, weapon, knife, and script sounds, plus `g_legs 1` body glitches.
- Fixed 3D PDA and wearable device screens with upscaling, shrunk console UI under DLSS/FSR, and shader compile errors (`X4580`) on older Linux/Wine/Proton setups.
- Included latest upstream `xray-monolith` fixes for sound prefetch, 3DSS scopes, mutant/AI bugs, and Lua callbacks.

---

## [1.0.0-beta.7] - 2026-12-04

**New:**
- Much faster startup and save loading across the board (binary particle cache, faster config/script/XML/audio loading, and less MO2 overhead — cuts total launch + save load time by ~35–40% on heavy modpacks).
- Built-in GPU grass instancing and grass shadows that work out of the box with vanilla, Enhanced Shaders, SSS 23/24, and Atmospherics without needing a separate patch mod.
- GPU grass culling (`r4_gpu_grass_cull`), static level meshlet culling (`r4_meshlets`), and smooth dithered LOD transitions (`r4_dithered_lod`).
- Low-latency waitable swapchain (`r4_low_latency`) and high-precision frame pacer (`r__framelimit`) for snappier mouse feel and smoother frametimes.
- Mip-level texture streaming (`r4_tex_stream`) with automatic VRAM budgeting and smoother texture loading.
- Big UI, inventory, and CPU optimization pass for smoother FPS around big stashes, bags, traders, and dense grass.

**Fixes:**
- Fixed LuaJIT 2.1 GC64 memory allocation stalls on Windows x64 that caused multi-second load freezes and mid-gameplay hitches.
- Fixed infinite weapon/ammo disassembly duping, items dropping to the ground when stacking, workbench repair crashes, and traders piling up duplicate stock across restocks or past 65,535 object IDs.
- Fixed crash when opening trade menus while a trader mod refreshes items mid-frame.
- Fixed permanent freeze on save load on AMD Radeon RX 9000 (RDNA 4) GPUs.
- Fixed missing grass when Atmospherics / SSS 24's Experimental Grass Instancing option is installed.
- Fixed flashing psy/radiation/alcohol screen effects and invisible Hideout Furniture placement indicators when decoupled rendering is enabled.

---

## [1.0.0-beta.6] - 2026-12-02

**New:**
- Unified DX11 shader cache + multithreaded pre-warming on load. You don't need to delete `shaders_cache` anymore, it cleans up the old cache and auto-rebuilds changed shaders on its own.
- Dynamic lighting on storm rain, smoke, and campfire plumes.
- Explosions, blowouts, shockwaves, and nearby gunshots now affect wind/rain/fog/foliage.

**Fixes:**
- Fixed broken/tiled red dots, holo sights, and other Shader Bus-driven 3DSS/mod shaders (restored missing `bus_*` constant binding).
- Fixed black indoor scopes with headlamps and missing/flickering campfire light in True PIP.
- Fixed missing grass in legacy 3DSS scopes (`r__svpscope 0`) and made them stay sharp with DLSS/FSR/TAA.
- Fixed disappearing scope bodies when 3DSS Transparent Sights is enabled, plus the zoom snap on ACOG/Bravo/HAMR.
- Fixed scope shaking on FSR/TAA, ADS jitter, and distant texture flicker at high zoom.
- Fixed close wetness/reflection cutoff line, duplicate puddles, bright night clouds, dark overcast fog, and dark grass AO.
- Fixed delayed/missing knife, detector, and 2D script sounds.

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
