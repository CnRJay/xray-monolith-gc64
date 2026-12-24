#include "stdafx.h"
#include "r5_render.h"
#include "r5_ui_render.h"
#include "../xrRenderDX12/dx12_device.h"

CRenderR5 RImplementationR5;

namespace
{
	class CRosR5 final : public IRender_ObjectSpecific
	{
	public:
		void   force_mode(u32 /*mode*/) override {}
		float  get_luminocity() override { return 0.5f; }
		float  get_luminocity_hemi() override { return 0.5f; }
		float* get_luminocity_hemi_cube() override { return m_hemi; }
	private:
		float m_hemi[6]{ 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f };
	};

	class CLightR5 final : public IRender_Light
	{
	public:
		CLightR5() = default;
		void set_type(LT type) override { m_type = type; }
		LT get_type() override { return m_type; }
		void set_active(bool b) override { m_active = b; }
		bool get_active() override { return m_active; }
		void set_shadow(bool b) override { m_shadow = b; }
		void set_volumetric(bool b) override { m_volumetric = b; }
		void set_volumetric_quality(float f) override { m_volQuality = f; }
		void set_volumetric_intensity(float f) override { m_volIntensity = f; }
		void set_volumetric_distance(float f) override { m_volDist = f; }
		void set_position(const Fvector& P, const float /*eps*/) override { m_pos = P; }
		const Fvector& get_position() const override { return m_pos; }
		void set_rotation(const Fvector& D, const Fvector& R, const float /*eps*/) override { m_dir = D; m_right = R; }
		const Fvector& get_rotation() const override { return m_dir; }
		const Fvector& get_right() const override { return m_right; }
		void set_cone(float angle) override { m_cone = angle; }
		const float& get_cone() const override { return m_cone; }
		void set_range(float R) override { m_range = R; }
		void set_virtual_size(float R) override { m_vsize = R; }
		void set_texture(LPCSTR /*name*/) override {}
		void set_color(const Fcolor& C) override { m_color = C; }
		void set_color(float r, float g, float b) override { m_color.set(r, g, b, 1.0f); }
		void set_hud_mode(bool b) override { m_hud = b; }
		bool get_hud_mode() override { return m_hud; }
		void set_ortho(bool b) override { m_ortho = b; }
		bool get_ortho() override { return m_ortho; }
		void set_is_playerlight(bool b) override { m_player = b; }
		bool get_is_playerlight() override { return m_player; }
		vis_data& get_homdata() override { return m_vis; }
		void set_occq_mode(bool b) override { m_occq = b; }
		bool get_occq_mode() override { return m_occq; }
		void set_ignore_object(CObject* O) override { m_ignore = O; }
		CObject* get_ignore_object() override { return m_ignore; }
		void set_decor_object(CObject* O, int idx) override { if (idx >= 0 && idx < 4) m_decor[idx] = O; }
		CObject* get_decor_object(int idx) override { return (idx >= 0 && idx < 4) ? m_decor[idx] : nullptr; }
		void destroy(bool /*deffered*/) override { xr_delete(this); }

	private:
		LT       m_type = POINT;
		bool     m_active = false;
		bool     m_shadow = false;
		bool     m_volumetric = false;
		bool     m_hud = false;
		bool     m_ortho = false;
		bool     m_player = false;
		bool     m_occq = false;
		float    m_volQuality = 1.0f;
		float    m_volIntensity = 1.0f;
		float    m_volDist = 1.0f;
		float    m_cone = PI_DIV_4;
		float    m_range = 10.0f;
		float    m_vsize = 0.1f;
		Fvector  m_pos{ 0, 0, 0 };
		Fvector  m_dir{ 0, 0, 1 };
		Fvector  m_right{ 1, 0, 0 };
		Fcolor   m_color{ 1, 1, 1, 1 };
		vis_data m_vis{};
		CObject* m_ignore = nullptr;
		CObject* m_decor[4]{};
	};

	class CGlowR5 final : public IRender_Glow
	{
	public:
		void set_active(bool b) override { m_active = b; }
		bool get_active() override { return m_active; }
		void set_position(const Fvector& P, const float /*eps*/) override { m_pos = P; }
		void set_direction(const Fvector& D) override { m_dir = D; }
		void set_radius(float R) override { m_radius = R; }
		void set_texture(LPCSTR /*name*/) override {}
		void set_color(const Fcolor& C) override { m_color = C; }
		void set_color(float r, float g, float b) override { m_color.set(r, g, b, 1.0f); }
	private:
		bool    m_active = false;
		Fvector m_pos{ 0, 0, 0 };
		Fvector m_dir{ 0, 0, 1 };
		float   m_radius = 1.0f;
		Fcolor  m_color{ 1, 1, 1, 1 };
	};
}

u32 CRenderTargetR5::get_width()
{
	return xrDX12::CDx12Device::Instance().GetWidth();
}

u32 CRenderTargetR5::get_height()
{
	return xrDX12::CDx12Device::Instance().GetHeight();
}

CRenderR5::CRenderR5()
{
	hud_loading = false;
	m_MSAASample = -1;
	bSUN = TRUE;
}

void CRenderR5::create()
{
	Msg("* [DX12] CRenderR5::create() complete (Sprint 13.1 UI/Menu + Core RHI active)");
}

void CRenderR5::destroy()
{
}

void CRenderR5::reset_begin()
{
}

void CRenderR5::reset_end()
{
}

void CRenderR5::level_Load(IReader* /*fs*/)
{
	b_loaded = TRUE;
	Msg("* [DX12] CRenderR5::level_Load() — Sprint 13.2 scene pipeline pending");
}

void CRenderR5::level_Unload()
{
	b_loaded = FALSE;
}

HRESULT CRenderR5::shader_compile(
	LPCSTR name,
	DWORD const* pSrcData,
	UINT SrcDataLen,
	LPCSTR pFunctionName,
	LPCSTR pTarget,
	DWORD Flags,
	void*& result)
{
	ID3DBlob* code = nullptr;
	ID3DBlob* errs = nullptr;
	HRESULT hr = D3DCompile(pSrcData, SrcDataLen, name, nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
		pFunctionName, pTarget, Flags, 0, &code, &errs);
	if (errs)
		errs->Release();
	result = code;
	return hr;
}

IRender_ObjectSpecific* CRenderR5::ros_create(IRenderable* /*parent*/)
{
	return xr_new<CRosR5>();
}

void CRenderR5::ros_destroy(IRender_ObjectSpecific*& ros)
{
	xr_delete(ros);
}

IRender_Light* CRenderR5::light_create()
{
	return xr_new<CLightR5>();
}

void CRenderR5::light_destroy(IRender_Light* p_)
{
	if (p_)
		p_->destroy(false);
}

IRender_Glow* CRenderR5::glow_create()
{
	return xr_new<CGlowR5>();
}

void CRenderR5::glow_destroy(IRender_Glow* p_)
{
	xr_delete(p_);
}

void CRenderR5::Render()
{
	auto& dev = xrDX12::CDx12Device::Instance();
	if (!dev.IsFrameActive())
		return;

	const float clearCol[4] = { 0.02f, 0.025f, 0.03f, 1.0f };
	dev.BindBackBuffer();
	dev.ClearBackBuffer(clearCol, 1.0f, 0);

	// Render Main Menu / Pause Menu PPUI when active (CMainMenu::OnRender defers dialogs here)
	if (g_pGamePersistent && g_pGamePersistent->OnRenderPPUI_query())
	{
		UIRender->SetScissor(nullptr);
		UIRender->CacheSetCullMode(IUIRender::cmNONE);
		g_pGamePersistent->OnRenderPPUI_main();
		UIRender->SetScissor(nullptr);
	}
}

void CRenderR5::Screenshot(ScreenshotMode mode, LPCSTR name)
{
	ScreenshotImpl(mode, name, nullptr);
}

void CRenderR5::Screenshot(ScreenshotMode mode, CMemoryWriter& memory_writer)
{
	ScreenshotImpl(mode, nullptr, &memory_writer);
}
