#pragma once

// ============================================================================
// xrRenderPC_R5 — Native DirectX 12 Renderer (CRender / RImplementation)
// ============================================================================

#include "../xrRender/r__dsgraph_manager.h"
#include "../xrRender/r__sector.h"
#include "../xrRender/r__occlusion.h"
#include "../xrRender/PSLibrary.h"
#include "../xrRender/hom.h"
#include "../xrRender/detailmanager.h"
#include "../xrRender/modelpool.h"
#include "../xrRender/wallmarksengine.h"
#include "../xrRender/light_db.h"
#include "../xrRender/LightTrack.h"
#include "../xrRender/r_sun_cascades.h"
#include "../xrRender/FBasicVisual.h"
#include "../xrRender/sun_caster_watch.h"
#include "../xrRenderPC_R4/smap_allocator.h"
#include "r5_rendertarget.h"

#include "../../xrEngine/irenderable.h"
#include "../../xrEngine/fmesh.h"

class CRender : public IRender_interface, public pureFrame
{
public:
	enum
	{
		MSAA_ATEST_NONE = 0x0,
		MSAA_ATEST_DX10_0_ATOC = 0x1,
		MSAA_ATEST_DX10_1_NATIVE = 0x2,
		MSAA_ATEST_DX10_1_ATOC = 0x3,
	};

public:
	struct _options
	{
		u32 ssfx_branches : 1;
		u32 ssfx_blood : 1;
		u32 ssfx_rain : 1;
		u32 ssfx_hud_raindrops : 1;
		u32 ssfx_ssr : 1;
		u32 ssfx_terrain : 1;
		u32 ssfx_volumetric : 1;
		u32 ssfx_water : 1;
		u32 ssfx_ice : 1;
		u32 ssfx_ao : 1;
		u32 ssfx_il : 1;
		u32 ssfx_core : 1;
		u32 ssfx_bloom : 1;
		u32 ssfx_sss : 1;
		u32 ssfx_fog : 1;
		u32 ssfx_motionblur : 1;
		u32 ssfx_taa : 1;
		u32 ssfx_mv_header : 1;
		u32 ssfx_motionvectors : 1;
		u32 ssfx_sss_extra : 1;
		u32 ssfx_glass : 1;
		u32 ssfx_special_pos : 1;
		u32 ssfx_terrain_build : 1;
		u32 ssfx_rain_ripples : 1;
		u32 ssfx_water_waves_build : 1;

		u32 bug : 1;

		u32 ssao_blur_on : 1;
		u32 ssao_opt_data : 1;
		u32 ssao_half_data : 1;
		u32 ssao_hbao : 1;
		u32 ssao_hdao : 1;
		u32 ssao_ultra : 1;
		u32 hbao_vectorized : 1;

		u32 volsize : 16;
		u32 smapsize : 16;
		u32 depth16 : 1;
		u32 mrt : 1;
		u32 mrtmixdepth : 1;
		u32 fp16_filter : 1;
		u32 fp16_blend : 1;
		u32 albedo_wo : 1;
		u32 HW_smap : 1;
		u32 HW_smap_PCF : 1;
		u32 HW_smap_FETCH4 : 1;
		u32 HW_smap_FORMAT : 32;

		u32 nvstencil : 1;
		u32 nvdbt : 1;
		u32 nullrt : 1;
		u32 no_ram_textures : 1;
		u32 distortion : 1;
		u32 distortion_enabled : 1;

		u32 sunfilter : 1;
		u32 sunstatic : 1;
		u32 sjitter : 1;
		u32 noshadows : 1;
		u32 Tshadows : 1;
		u32 disasm : 1;
		u32 advancedpp : 1;
		u32 volumetricfog : 1;

		u32 dx10_msaa : 1;
		u32 dx10_msaa_hybrid : 1;
		u32 dx10_msaa_opt : 1;
		u32 dx10_sm4_1 : 1;
		u32 dx10_msaa_alphatest : 2;
		u32 dx10_msaa_samples : 4;
		u32 dx10_minmax_sm : 2;
		u32 dx10_minmax_sm_screenarea_threshold;
		u32 dx11_enable_tessellation : 1;

		u32 forcegloss : 1;
		u32 forceskinw : 1;
		u32 dx11_hdr10 : 1;
		float forcegloss_v;
	} o;

	struct _stats
	{
		u32 l_total, l_visible;
		u32 l_shadowed, l_unshadowed;
		s32 s_used, s_merged, s_finalclip;
		u32 o_queries, o_culled;
		u32 ic_total, ic_culled;
		u32 ls_shadowed_in;
		u32 ls_shadowed_after_vis;
		u32 ls_shadowed_rendered;
		u32 ls_shadowed_pending_skipped;
		u32 ls_shadowed_invisible_skipped;
		u32 ls_shadowed_peak_in;
		u32 ls_shadowed_peak_after_vis;
		u32 ls_unshadowed_point_in;
		u32 ls_unshadowed_spot_in;
		u32 ls_unshadowed_point_rendered;
		u32 ls_unshadowed_spot_rendered;
	} stats;

public:
	bool is_sun();

	// Sector detection and visibility
	CSector* pLastSector = nullptr;
	CSector* pOutdoorSector = nullptr;
	Fvector vLastCameraPos{ 0, 0, 0 };
	u32 uLastLTRACK = 0;
	xr_vector<IRender_Portal*> Portals;
	xr_vector<IRender_Sector*> Sectors;
	xrXRC Sectors_xrc;
	CDB::MODEL* rmPortals = nullptr;
	CHOM HOM;
	R_occlusion HWOCC;

	// Global level geometry & visual containers
	xr_vector<FSlideWindowItem> SWIs;
	xr_vector<ref_shader> Shaders;
	typedef svector<D3DVERTEXELEMENT9, MAXD3DDECLLENGTH + 1> VertexDeclarator;
	xr_vector<VertexDeclarator> nDC, xDC;
	xr_vector<ID3DVertexBuffer*> nVB, xVB;
	xr_vector<ID3DIndexBuffer*> nIB, xIB;
	xr_vector<dxRender_Visual*> Visuals;
	CPSLibrary PSLibrary;

	CDetailManager* Details = nullptr;
	CModelPool* Models = nullptr;
	CWallmarksEngine* Wallmarks = nullptr;
	string64 MapTextures[4] = {};
	bool UpdateSSFXTerrain_Textures = false;

	CRenderTarget* Target = nullptr;
	CRenderTarget* TargetMain = nullptr;
	CRenderTarget* TargetSVP = nullptr;

	CLight_DB Lights;
	SMAP_Allocator LP_smap_pool;
	light_Package LP_normal;
	light_Package LP_pending;

	shared_str c_sbase;
	shared_str c_lmaterial;
	bool o_hotness_own = false;
	float o_hemi = 0.0f;
	float o_hemi_cube[CROS_impl::NUM_FACES]{};
	float o_sun = 0.0f;

	bool m_bMakeAsyncSS = false;
	bool m_bFirstFrameAfterReset = false;
	xr_vector<sun::cascade> m_sun_cascades;

	struct CascadeCache
	{
		bool valid = false;
		u32 last_frame = 0;
		Fmatrix xform = Fidentity;
		Fvector cam_pos{ 0, 0, 0 };
		Fvector cam_dir{ 0, 0, 1 };
		Fvector sun_dir{ 0, 0, 0 };
		bool casters_still = false;
		bool reused = false; // kept as is this frame
	} m_cascade1_cache, m_cascade2_cache;
	CascadeCache* sun_cascade_cache(u32 cascade_ind);
	ref_rt& sun_cascade_smap(u32 cascade_ind);
	void note_sun_casters(u32 cascade_ind);
	sun_caster_watch m_sun_casters;

	// Per-cascade light-NDC Z bounds [zNear, zFar] for tight receiver cuboid accumulation
	Fvector2 m_sun_cascade_zrecv[3] = { { 0.0f, 1.0f }, { 0.0f, 1.0f }, { 0.0f, 1.0f } };

	bool m_rt_sun_need_shafts = false;

	CFrustum ViewBase;

	CDSGraphManager GMUI3D = CDSGraphManager(0, 0, { true, true, false, true, false, false, false });
	virtual IDSGraphManager* GetUI3DGraph() override { return &GMUI3D; }

	CDSGraphManager GMBase = CDSGraphManager(
		u32(CDSGraphManager::VQ_HOM + CDSGraphManager::VQ_SSA + CDSGraphManager::VQ_FADE),
		u32(STYPE_RENDERABLE + STYPE_PARTICLE + STYPE_LIGHTSOURCE),
		{ true, true, true, true, false, false, false });

	CDSGraphManager GMBaseSVP = CDSGraphManager(
		u32(CDSGraphManager::VQ_HOM + CDSGraphManager::VQ_SSA + CDSGraphManager::VQ_FADE),
		u32(STYPE_RENDERABLE + STYPE_PARTICLE + STYPE_LIGHTSOURCE),
		{ true, true, true, true, false, false, false });

	CFrustum rainwet_cull_frustum;
	Fvector3 rainwet_cull_COP{ 0, 0, 0 };
	Fmatrix  rainwet_cull_xform = Fidentity;
	struct RainSmapCache
	{
		bool valid = false;
		Fvector pos = { 0, 0, 0 };
		float rain_far = 0.f;
		s32 limit = 0;
		Fmatrix combine = Fidentity;
	} m_rain_smap_cache;
	bool m_rt_rain_needs_smap = false;
	CDSGraphManager GMRainWet = CDSGraphManager(u32(0), u32(STYPE_RENDERABLE), { true, false, false, false, true, false, false });

	IC CDSGraphManager& ActiveGM() { return GMBase; }

	xr_task_group main_task_static, main_task_dynamic, sun_cascades_task;

	xr_set<light*>  v_all_lights;
	xrCriticalSection v_all_lights_dque_lock;
	xr_list<light*> v_all_lights_dque;

	// Persistent GPU static light shadow depth cache (TargetMain->rt_smap_cache: 2x1 atlas pages,
	// 128x128 grid cells, max 64x32 cells). Guarded by m_smapCacheLock for decoupled Render Thread safety.
	enum { SMAP_CACHE_CELL = 128, SMAP_CACHE_GRID = 64 };
	xrCriticalSection m_smapCacheLock;
	light*            m_smapCacheOwner[SMAP_CACHE_GRID * (SMAP_CACHE_GRID / 2)] = {};
	void              smap_cache_release_locked(light* L);
	void              smap_cache_release(light* L);
	void              smap_cache_invalidate();
	bool              smap_cache_acquire(light* L, u32 cur_frame);
	bool              smap_cache_reusable(light* L, const Fvector& cam_pos);
	void              render_light_shadowmap_r5(light* L, bool decorative_light, bool wantGrassShadow, const Fvector& cam_pos, u32 cur_frame);

	// Frame state
	u32  marker = 0;
	u32  dwFrame = 0;
	u32  i_phase = 0;
	BOOL b_loaded = FALSE;

private:
	void LoadBuffers(CStreamReader* fs, BOOL _alternative);
	void LoadVisuals(IReader* fs);
	void LoadLights(IReader* fs);
	void LoadPortals(IReader* fs);
	void LoadSectors(IReader* fs);
	void LoadSWIs(CStreamReader* fs);
	void Load3DFluid();

public:
	IRender_Sector* rimp_detectSector(Fvector& P, Fvector& D);
	void renderGBuffer(bool clearGraph, bool preExtracted = false);
	void render_forward();
	void render_Reticle();
	void render_smap_direct(Fmatrix& mCombined);
	void render_indirect(light* L);
	void extract_lights_shadowmaps(light_Package& LP);
	void render_lights_shadowmaps(light_Package& LP);
	void render_lights(light_Package& LP);
	void render_menu();
	bool is_raining();
	void extract_rain_smap();
	void shadowmap_rain_submit();
	void render_rain();

	void render_sun_cascade(u32 cascade_ind);
	void init_cacades();
	void extract_sun_cascades_static();
	void extract_sun_cascades_dynamic();
	void extract_sun_cascades();
	bool prepare_sun_cascade(u32 cascade_ind);
	void draw_sun_cascade_smap(u32 cascade_ind);
	void shadowmap_sun_cascades();
	void shadowmap_sun_cascade(u32 cascade_ind);
	void render_sun_cascades();

	// Decoupled Render Thread handoff state (ExtractFrame -> RenderSubmit)
	bool    m_rt_extracted = false;
	bool    m_rt_skip_scene = false;
	bool    m_rt_menu_pp = false;
	BOOL    m_rt_bSUN = FALSE;
	bool    m_rt_svp = false;
	bool    m_rt_rain = false;
	bool    m_rt_defer_occq = false;
	xr_vector<light*> m_rt_occq_lights;
	xr_vector<u8> m_rt_sun_needs_render;
	xr_vector<u8> m_rt_sun_skipped_cascades;
	bool    m_rt_sun_cascade_reused[3]{};
	Fmatrix m_rt_sun_light_view[3]{};
	Fmatrix m_rt_sun_light_proj[3]{};

	ShaderElement* rimp_select_sh_static(dxRender_Visual* pVisual, float cdist_sq, bool normalPhase);
	ShaderElement* rimp_select_sh_dynamic(dxRender_Visual* pVisual, float cdist_sq, bool normalPhase);
	ShaderElement* rimp_select_sh_static(dxRender_Visual* pVisual, float cdist_sq);
	ShaderElement* rimp_select_sh_dynamic(dxRender_Visual* pVisual, float cdist_sq);
	D3DVERTEXELEMENT9* getVB_Format(int id, BOOL _alt = FALSE);
	ID3DVertexBuffer* getVB(int id, BOOL _alt = FALSE);
	ID3DIndexBuffer* getIB(int id, BOOL _alt = FALSE);
	FSlideWindowItem* getSWI(int id);
	IRender_Portal* getPortal(int id);
	IRender_Sector* getSectorActive();
	IRenderVisual* model_CreatePE(LPCSTR name);
	IRender_DetailModel* model_CreateDM(IReader* F);
	void model_Delete(IRender_DetailModel*& F);
	IRender_Sector* detectSector(const Fvector& P, Fvector& D);
	IRender_Sector* detectLastSector(const Fvector& P);
	void detectSectors_sphere(CSector* sector, FixedSet<IRender_Sector*>& m_sectors, const Fvector& b_center, const Fvector& b_dim);
	void detectSectors_frustum(CSector* sector, FixedSet<IRender_Sector*>& m_sectors, CFrustum* _frustum);
	int translateSector(IRender_Sector* pSector);

	float GetLiveWindGustFactor() const;
	void PushWindShockwave(const Fvector& worldPos, float maxRadius, float strength) override;

	// HW-occlusion culling
	IC u32 occq_begin(u32& ID) { return HWOCC.occq_begin(ID); }
	IC void occq_end(u32& ID) { HWOCC.occq_end(ID); }
	IC R_occlusion::occq_try_result occq_try_get(u32 ID) { return HWOCC.occq_try_get(ID); }
	IC R_occlusion::occq_result occq_get(u32& ID) { return HWOCC.occq_get(ID); }

	ICF void apply_object(IRenderable* O)
	{
		if (g_rt_object_arena.active && CRenderThread::IsOnRenderThread())
		{
			const SObjectRenderSnapshot* snap = O ? g_rt_object_arena.find(O) : nullptr;
			RCache.bus_object.apply_values((snap && snap->has_bus_values) ? &snap->bus_values : nullptr);
			if (!snap || !snap->has_ros) return;
			o_hemi = snap->hemi;
			o_sun = snap->sun;
			o_hotness_own = snap->hotness_own;
			RCache.hemi.set_hotness(snap->hotness, snap->transparency, 0.f, 0.f);
			RCache.hemi.set_glowing(sil_glow_color.x, sil_glow_color.y, sil_glow_color.z, snap->glowing);
			CopyMemory(o_hemi_cube, snap->hemi_cube, CROS_impl::NUM_FACES * sizeof(float));
			return;
		}
		RCache.bus_object.apply(O);
		if (nullptr == O) return;
		if (nullptr == O->renderable_ROS()) return;
		CROS_impl& LT = *((CROS_impl*)O->renderable_ROS());
		LT.update_smooth(O);
		o_hemi = 0.75f * LT.get_hemi();
		o_sun = 0.75f * LT.get_sun();
		float hotness = O->GetHotness();
		o_hotness_own = ShaderBus::object_hotness(O->renderable.bus_values, hotness);
		RCache.hemi.set_hotness(hotness, O->GetTransparency(), 0.f, 0.f);
		RCache.hemi.set_glowing(sil_glow_color.x, sil_glow_color.y, sil_glow_color.z, O->GetGlowing());
		CopyMemory(o_hemi_cube, LT.get_hemi_cube(), CROS_impl::NUM_FACES * sizeof(float));
	}

	IC void apply_lmaterial()
	{
		RCache.bus_object.apply_static();
		const bool hotness_own = o_hotness_own;
		o_hotness_own = false;
		R_constant* C = RCache.get_c_sbase(c_sbase);
		if (nullptr == C) return;
		VERIFY(RC_dest_sampler == C->destination);
		VERIFY(RC_dx10texture == C->type);
		CTexture* T = RCache.get_ActiveTexture(u32(C->samp.index));
		float mtl = T ? T->m_material : 0.f;
		if (!hotness_own && !(T && T->m_is_hot))
			RCache.hemi.set_hotness(0.f, 0.f, 0.f, 0.f);
		if (!(T && T->m_is_glowing))
			RCache.hemi.set_glowing(0.f, 0.f, 0.f, 0.f);

		RCache.hemi.set_material(o_hemi, o_sun, 0, (mtl < 5 ? (mtl + .5f) / 4.f : mtl));
		RCache.hemi.set_pos_faces(
			o_hemi_cube[CROS_impl::CUBE_FACE_POS_X],
			o_hemi_cube[CROS_impl::CUBE_FACE_POS_Y],
			o_hemi_cube[CROS_impl::CUBE_FACE_POS_Z]);
		RCache.hemi.set_neg_faces(
			o_hemi_cube[CROS_impl::CUBE_FACE_NEG_X],
			o_hemi_cube[CROS_impl::CUBE_FACE_NEG_Y],
			o_hemi_cube[CROS_impl::CUBE_FACE_NEG_Z]);
	}

public:
	CRender();
	virtual ~CRender() override;

	virtual GenerationLevel get_generation() override { return IRender_interface::GENERATION_R2; }
	virtual bool is_sun_static() override { return o.sunstatic != 0; }
	virtual DWORD get_dx_level() override { return 0x000A0001; } // Keep DX11+ mod scripts happy

	virtual void create() override;
	virtual void destroy() override;
	void initializeTargets();
	void deleteTargets();
	virtual void reset_begin() override;
	virtual void reset_end() override;

	virtual void level_Load(IReader*) override;
	virtual void level_Unload() override;

	ID3DBaseTexture* texture_load(LPCSTR fname, u32& msize, bool bStaging = false);
	virtual HRESULT shader_compile(
		LPCSTR name,
		DWORD const* pSrcData,
		UINT SrcDataLen,
		LPCSTR pFunctionName,
		LPCSTR pTarget,
		DWORD Flags,
		void*& result) override;

	virtual void Statistics(CGameFont* F) override;
	virtual LPCSTR getShaderPath() override { return "r3\\"; }
	virtual ref_shader getShader(int id);
	virtual IRender_Sector* getSector(int id) override;
	virtual IRenderVisual* getVisual(int id) override;
	virtual IRender_Sector* detectSector(const Fvector& P) override;
	virtual IRender_Target* getTarget() override;
	void SetMatrices(Fmatrix view, Fmatrix projection, Fmatrix projection_hud);
	void EnsureTargetSVP();
	void EnsureMainRenderScale();
	void deriveScopeLens();
	void ResetSVPHistory();

	// Loading / Unloading models
	virtual IRenderVisual* model_CreateParticles(LPCSTR name) override;
	virtual IRenderVisual* model_Create(LPCSTR name, IReader* data = 0) override;
	virtual IRenderVisual* model_CreateChild(LPCSTR name, IReader* data) override;
	virtual IRenderVisual* model_Duplicate(IRenderVisual* V) override;
	virtual void model_Delete(IRenderVisual*& V, BOOL bDiscard) override;
	virtual void model_Delete_Deffered(IRenderVisual*& V) override;
	virtual void model_Logging(BOOL bEnable) override;
	virtual void models_Prefetch() override;
	virtual void models_PrefetchOne(LPCSTR name, bool assert) override;
	virtual void models_Clear(BOOL b_complete) override;
	virtual bool models_Exists(LPCSTR name, bool no_prefetch) override;

	// Scene / Visibility
	virtual void flush() override { GMBase.r_dsgraph_render_graph(0); }
	virtual void add_Occluder(Fbox2& bb_screenspace) override;
	virtual void add_Visual(IRenderVisual* V);
	virtual void add_Geometry(IRenderVisual* V);
	virtual void add_StaticWallmark(const wm_shader& S, const Fvector& P, float s, CDB::TRI* T, Fvector* V) override;
	virtual void add_StaticWallmark(IWallMarkArray* pArray, const Fvector& P, float s, CDB::TRI* T, Fvector* V, float ttl, bool ignore_opt, bool random_rotation) override;
	virtual void add_StaticWallmark(IWallMarkArray* pArray, const Fvector& P, float s, CDB::TRI* T, Fvector* V, float ttl, bool ignore_opt, float rotation) override;
	void add_StaticWallmark(ref_shader& S, const Fvector& P, float s, CDB::TRI* T, Fvector* verts, float ttl = 0.f, bool ignore_opt = false, bool random_rotation = true);
	void add_StaticWallmark(ref_shader& S, const Fvector& P, float s, CDB::TRI* T, Fvector* verts, float ttl, bool ignore_opt, float rotation);
	virtual void clear_static_wallmarks() override;
	void add_SkeletonWallmark(intrusive_ptr<CSkeletonWallmark> wm);
	void add_SkeletonWallmark(const Fmatrix* xf, CKinematics* obj, ref_shader& sh, const Fvector& start, const Fvector& dir, float size, float ttl = 0.f, bool ignore_opt = false);
	virtual void add_SkeletonWallmark(const Fmatrix* xf, IKinematics* obj, IWallMarkArray* pArray, const Fvector& start, const Fvector& dir, float size, float ttl, bool ignore_opt) override;
	virtual void remove_SkeletonWallmarksFromObject(IKinematics* obj) override;
	virtual void update_Wallmarks() override;

	virtual IRender_ObjectSpecific* ros_create(IRenderable* parent) override;
	virtual void ros_destroy(IRender_ObjectSpecific*& ros) override;

	virtual IRender_Light* light_create() override;
	virtual void light_destroy(IRender_Light* p_) override;
	virtual IRender_Glow* glow_create() override;
	virtual void glow_destroy(IRender_Glow* p_) override;

	virtual BOOL occ_visible(vis_data& V) override;
	virtual BOOL occ_visible(Fbox& B) override;
	virtual BOOL occ_visible(sPoly& P) override;

	virtual void Calculate() override;
	virtual void Render() override;
	virtual bool SupportsDecoupledRender() const override { return true; }
	virtual void ExtractFrame() override;
	virtual void RenderSubmit() override;
	virtual void CaptureDebugRender() override;
	virtual void FlushDebugRender() override;
	virtual void RenderUI3DDirect() override;
	virtual bool GetUI3DIconAtlasInfo(u32& width, u32& height, float& resolution) override;
	virtual bool BeginUI3DIconAtlas() override;
	virtual void BeginUI3DIconAtlasItem() override;
	virtual void EndUI3DIconAtlas() override;
	virtual void FlushUI3DIconAtlas() override;
	virtual void ReplayUI3DDirect(u32 batch_idx) override;
	virtual void PreRenderHOM() override { HOM.MT_RENDER(); }
	virtual void EndDecoupledFrame() override;
	xrCriticalSection m_deferred_ros_lock;
	xr_vector<IRender_ObjectSpecific*> m_deferred_ros;
	void FlushDeferredROS();
	void FlushDeferredDeletes();
	virtual void OnFrame() override;

	virtual void Screenshot(ScreenshotMode mode = SM_NORMAL, LPCSTR name = 0) override;
	virtual void Screenshot(ScreenshotMode mode, CMemoryWriter& memory_writer) override;
	virtual void ScreenshotAsyncBegin() override;
	virtual void ScreenshotAsyncEnd(CMemoryWriter& memory_writer) override;
	virtual void TakeScreenshot(LPCSTR path, Fvector2 dimensions, DxEncoding encoding) override;

	virtual void rmNear() override;
	virtual void rmFar() override;
	virtual void rmNormal() override;
	virtual u32  active_phase() override { return phase; }
	virtual void RenderToTarget(RRT target) override;

	// Blender factory & shader-option hook
	virtual IBlender* blender_create(CLASS_ID cls);
	virtual void blender_destroy(IBlender*& B);
	virtual void shader_option_skinning(s32 mode);
	virtual LPCSTR getShaderMacros() { return ""; }

	void addShaderOption(const char* name, const char* value);
	void clearAllShaderOptions() { m_ShaderOptions.clear(); }
	u64 ComputeShaderSettingsSignature() const;
	float m_lastAppliedMipBias = 0.0f;

protected:
	virtual void ScreenshotImpl(ScreenshotMode mode, LPCSTR name, CMemoryWriter* memory_writer) override;

private:
	xr_vector<D3D_SHADER_MACRO> m_ShaderOptions;
	s32 m_skinning = -1;
	bool m_ui3d_atlas_pending = false;
	bool m_ui3d_atlas_deferred = false;
	CDSGraphManager::SUI3DIconBatch m_ui3d_atlas_batch;
	xr_vector<CDSGraphManager::SUI3DIconBatch> m_ui3d_direct_batches;
	bool m_bHudMode = false;
	xr_vector<IRenderVisual*> m_deferredDeletes;
	bool m_bLevelLoaded = false;
};

extern CRender RImplementation;
