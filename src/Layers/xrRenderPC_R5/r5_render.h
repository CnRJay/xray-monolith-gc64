#pragma once

#include "../../xrEngine/Render.h"

class CRenderTargetR5 final : public IRender_Target
{
public:
	void set_blur(float f) override { m_blur = f; }
	void set_gray(float f) override { m_gray = f; }
	void set_duality_h(float f) override { m_dualityH = f; }
	void set_duality_v(float f) override { m_dualityV = f; }
	void set_noise(float f) override { m_noise = f; }
	void set_noise_scale(float f) override { m_noiseScale = f; }
	void set_noise_fps(float f) override { m_noiseFps = f; }
	void set_color_base(u32 f) override { m_colorBase = f; }
	void set_color_gray(u32 f) override { m_colorGray = f; }
	void set_color_add(const Fvector& f) override { m_colorAdd = f; }
	u32  get_width() override;
	u32  get_height() override;
	void set_cm_imfluence(float f) override { m_cmInfluence = f; }
	void set_cm_interpolate(float f) override { m_cmInterpolate = f; }
	void set_cm_textures(const shared_str& tex0, const shared_str& tex1) override { m_cmTex0 = tex0; m_cmTex1 = tex1; }

private:
	float      m_blur = 0.0f;
	float      m_gray = 0.0f;
	float      m_dualityH = 0.0f;
	float      m_dualityV = 0.0f;
	float      m_noise = 0.0f;
	float      m_noiseScale = 1.0f;
	float      m_noiseFps = 1.0f;
	u32        m_colorBase = 0;
	u32        m_colorGray = 0;
	Fvector    m_colorAdd{ 0, 0, 0 };
	float      m_cmInfluence = 0.0f;
	float      m_cmInterpolate = 0.0f;
	shared_str m_cmTex0;
	shared_str m_cmTex1;
};

class CDSGraphManagerR5 final : public IDSGraphManager
{
public:
	void add_Static(IRenderVisual* /*pVisual*/, CFrustum& /*frustum*/, u32 /*planes*/) override {}
	void add_Dynamic(IRenderVisual* /*piVisual*/, Fmatrix* /*xform*/) override {}
	void add_RenderableUI(IRenderable* /*object*/) override {}
	void set_Object(IRenderable* O = nullptr) override { val_pObject = O; }
};

class CRenderR5 final : public IRender_interface
{
public:
	CRenderR5();
	~CRenderR5() override = default;

	GenerationLevel get_generation() override { return GENERATION_R2; }
	bool is_sun_static() override { return false; }
	DWORD get_dx_level() override { return 0x000C0000; }

	void create() override;
	void destroy() override;
	void reset_begin() override;
	void reset_end() override;

	void level_Load(IReader* fs) override;
	void level_Unload() override;

	HRESULT shader_compile(
		LPCSTR name,
		DWORD const* pSrcData,
		UINT SrcDataLen,
		LPCSTR pFunctionName,
		LPCSTR pTarget,
		DWORD Flags,
		void*& result) override;

	LPCSTR getShaderPath() override { return "r3\\"; }
	IRender_Sector* getSector(int /*id*/) override { return nullptr; }
	IRenderVisual* getVisual(int /*id*/) override { return nullptr; }
	IRender_Sector* detectSector(const Fvector& /*P*/) override { return nullptr; }
	IRender_Target* getTarget() override { return &m_target; }

	IDSGraphManager* GetUI3DGraph() override { return &m_ui3dGraph; }
	void flush() override {}
	void add_Occluder(Fbox2& /*bb_screenspace*/) override {}
	void add_StaticWallmark(const wm_shader& /*S*/, const Fvector& /*P*/, float /*s*/, CDB::TRI* /*T*/, Fvector* /*V*/) override {}
	void add_StaticWallmark(IWallMarkArray* /*pArray*/, const Fvector& /*P*/, float /*s*/, CDB::TRI* /*T*/, Fvector* /*V*/, float /*ttl*/, bool /*ignore_opt*/, bool /*random_rotation*/) override {}
	void add_StaticWallmark(IWallMarkArray* /*pArray*/, const Fvector& /*P*/, float /*s*/, CDB::TRI* /*T*/, Fvector* /*V*/, float /*ttl*/, bool /*ignore_opt*/, float /*rotation*/) override {}
	void clear_static_wallmarks() override {}
	void add_SkeletonWallmark(const Fmatrix* /*xf*/, IKinematics* /*obj*/, IWallMarkArray* /*pArray*/, const Fvector& /*start*/, const Fvector& /*dir*/, float /*size*/, float /*ttl*/, bool /*ignore_opt*/) override {}
	void remove_SkeletonWallmarksFromObject(IKinematics* /*obj*/) override {}
	void update_Wallmarks() override {}

	IRender_ObjectSpecific* ros_create(IRenderable* parent) override;
	void ros_destroy(IRender_ObjectSpecific*& ros) override;

	IRender_Light* light_create() override;
	void light_destroy(IRender_Light* p_) override;
	IRender_Glow* glow_create() override;
	void glow_destroy(IRender_Glow* p_) override;

	IRenderVisual* model_CreateParticles(LPCSTR /*name*/) override { return nullptr; }
	IRenderVisual* model_Create(LPCSTR /*name*/, IReader* /*data*/) override { return nullptr; }
	IRenderVisual* model_CreateChild(LPCSTR /*name*/, IReader* /*data*/) override { return nullptr; }
	IRenderVisual* model_Duplicate(IRenderVisual* /*V*/) override { return nullptr; }
	void model_Delete(IRenderVisual*& V, BOOL /*bDiscard*/) override { V = nullptr; }
	void model_Delete_Deffered(IRenderVisual*& V) override { V = nullptr; }
	void model_Logging(BOOL /*bEnable*/) override {}
	void models_Prefetch() override {}
	void models_PrefetchOne(LPCSTR /*name*/, bool /*assert*/) override {}
	void models_Clear(BOOL /*b_complete*/) override {}
	bool models_Exists(LPCSTR /*name*/, bool /*no_prefetch*/) override { return false; }

	void TakeScreenshot(LPCSTR /*path*/, Fvector2 /*dimensions*/, DxEncoding /*encoding*/) override {}

	BOOL occ_visible(vis_data& /*V*/) override { return TRUE; }
	BOOL occ_visible(Fbox& /*B*/) override { return TRUE; }
	BOOL occ_visible(sPoly& /*P*/) override { return TRUE; }

	void Calculate() override {}
	void Render() override;
	void RenderUI3DDirect() override {}

	void Screenshot(ScreenshotMode mode = SM_NORMAL, LPCSTR name = nullptr) override;
	void Screenshot(ScreenshotMode mode, CMemoryWriter& memory_writer) override;
	void ScreenshotAsyncBegin() override {}
	void ScreenshotAsyncEnd(CMemoryWriter& /*memory_writer*/) override {}

	void rmNear() override {}
	void rmFar() override {}
	void rmNormal() override {}
	u32  active_phase() override { return phase; }
	void RenderToTarget(RRT /*target*/) override {}

protected:
	void ScreenshotImpl(ScreenshotMode /*mode*/, LPCSTR /*name*/, CMemoryWriter* /*memory_writer*/) override {}

private:
	CRenderTargetR5   m_target;
	CDSGraphManagerR5 m_ui3dGraph;
};

extern CRenderR5 RImplementationR5;
