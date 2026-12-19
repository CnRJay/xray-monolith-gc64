#pragma once

#include "../../Include/xrRender/UIRender.h"
#include "../../Include/xrRender/UIShader.h"
#include "../../Include/xrRender/UISequenceVideoItem.h"
#include "../../Include/xrRender/FontRender.h"
#include "../../Include/xrRender/ConsoleRender.h"
#include "../../Include/xrRender/ApplicationRender.h"
#include "../../Include/xrRender/StatGraphRender.h"
#include "../../Include/xrRender/StatsRender.h"

#include "../xrRenderDX12/dx12_texture.h"

#include <memory>
#include <string>
#include <vector>

enum class ER5UiBlendMode : uint8_t
{
	AlphaBlend = 0, // SRC_ALPHA, INV_SRC_ALPHA
	Additive   = 1, // SRC_ALPHA, ONE
	Opaque     = 2  // ONE, ZERO
};

struct SR5UiVertexTL
{
	float x, y, z, rhw;
	u32   color;
	float u, v;
};

struct SR5UiVertexLIT
{
	float x, y, z;
	u32   color;
	float u, v;
};

class dxUIShaderR5 : public IUIShader
{
public:
	dxUIShaderR5() = default;
	~dxUIShaderR5() override = default;

	void Copy(IUIShader& _in) override;
	void create(LPCSTR sh, LPCSTR tex = nullptr, bool no_cache = false) override;
	bool inited() override { return m_inited; }

	std::shared_ptr<xrDX12::CDx12Texture> GetTexture() const { return m_texture; }
	const ref_shader&                     GetCustomShader() const { return m_customShader; }
	bool                                  IsNullShader() const { return m_isNull; }
	ER5UiBlendMode                        GetBlendMode() const { return m_blendMode; }
	bool                                  IsInvertedAlpha() const { return m_invertAlpha; }
	bool                                  UseClampSampler() const { return m_clampSampler; }

private:
	std::shared_ptr<xrDX12::CDx12Texture> m_texture;
	ref_shader                            m_customShader;
	std::string                           m_shaderName;
	ER5UiBlendMode                        m_blendMode = ER5UiBlendMode::AlphaBlend;
	bool                                  m_invertAlpha = false;
	bool                                  m_clampSampler = true;
	bool                                  m_isNull = false;
	bool                                  m_inited = false;
};

class dxUISequenceVideoItemR5 : public IUISequenceVideoItem
{
public:
	dxUISequenceVideoItemR5() = default;
	~dxUISequenceVideoItemR5() override = default;

	void Copy(IUISequenceVideoItem& _in) override;
	bool HasTexture() override { return m_texture != nullptr && m_texture->IsVideo(); }
	void CaptureTexture() override;
	void ResetTexture() override { m_texture.reset(); }
	BOOL video_IsPlaying() override;
	void video_Sync(u32 _time) override;
	void video_Play(BOOL looped, u32 _time = 0xFFFFFFFF) override;
	void video_Stop() override;

private:
	std::shared_ptr<xrDX12::CDx12Texture> m_texture;
};

class dxUIRenderR5 : public IUIRender
{
public:
	static constexpr int kNumBuckets = 4;

	dxUIRenderR5() = default;

	void CreateUIGeom() override;
	void DestroyUIGeom() override;

	void SetShader(IUIShader& shader) override;
	void SetAlphaRef(int aref) override;
	void SetScissor(Irect* rect = nullptr) override;
	void GetActiveTextureResolution(Fvector2& res) override;
	bool GetTextureResolution(LPCSTR name, Fvector2& res) override;
	void PushPoint(float x, float y, float z, u32 C, float u, float v) override;
	void StartPrimitive(u32 iMaxVerts, ePrimitiveType primType, ePointType pointType) override;
	void FlushPrimitive() override;
	LPCSTR UpdateShaderName(LPCSTR tex_name, LPCSTR sh_name) override;
	void CacheSetXformWorld(const Fmatrix& M) override;
	void CacheSetCullMode(CullMode m) override;

	void BeginRecord(int bucket, bool clear = true) override;
	void EndRecord() override;
	void Replay(int bucket) override;
	bool IsRecording() const override { return m_recordingBucket >= 0; }
	void RecordUI3DDirect(u32 batch_idx) override;

	// Helpers used by dxFontRenderR5, dxConsoleRenderR5, dxApplicationRenderR5
	void DrawQuadsTL(const std::shared_ptr<xrDX12::CDx12Texture>& tex,
		ER5UiBlendMode blend, bool invertAlpha, bool clampSampler,
		const SR5UiVertexTL* verts, u32 vertCount);
	void DrawPrimTL(const std::shared_ptr<xrDX12::CDx12Texture>& tex,
		const ref_shader& customShader, bool isNullShader,
		ER5UiBlendMode blend, bool invertAlpha, bool clampSampler,
		ePrimitiveType primType, const SR5UiVertexTL* verts, u32 vertCount);
	void DrawPrimLIT(const std::shared_ptr<xrDX12::CDx12Texture>& tex,
		const ref_shader& customShader, bool isNullShader,
		ER5UiBlendMode blend, bool invertAlpha, bool clampSampler,
		ePrimitiveType primType, const SR5UiVertexLIT* verts, u32 vertCount);

	std::shared_ptr<xrDX12::CDx12Texture> GetActiveTexture() const { return m_activeTex; }
	void SetViewProj(const Fmatrix& mV, const Fmatrix& mP);

private:
	struct SUiCmd
	{
		enum EType : u8
		{
			SetShader,
			SetAlphaRef,
			SetScissor,
			SetXformWorld,
			SetCullMode,
			DrawTL,
			DrawLIT,
			DrawFontQuads,
			DrawUI3DDirect
		};
		EType                                 type = DrawTL;
		u8                                    primType = 0;
		u8                                    cullMode = 0;
		bool                                  hasScissor = false;
		int                                   intArg = 0;
		Irect                                 scissor{};
		Fmatrix                               xform = Fidentity;
		std::shared_ptr<xrDX12::CDx12Texture> tex;
		ref_shader                            customShader;
		bool                                  isNullShader = false;
		ER5UiBlendMode                        blend = ER5UiBlendMode::AlphaBlend;
		bool                                  invertAlpha = false;
		bool                                  clampSampler = true;
		u32                                   vertOffset = 0;
		u32                                   vertCount = 0;
	};

	struct SUiBucket
	{
		std::vector<SUiCmd>         cmds;
		std::vector<SR5UiVertexTL>  tlVerts;
		std::vector<SR5UiVertexLIT> litVerts;
		void Clear()
		{
			cmds.clear();
			tlVerts.clear();
			litVerts.clear();
		}
	};

	bool CompileUiShaders();
	ID3D12PipelineState* GetUiPso(bool isLit, ER5UiBlendMode blend, D3D12_PRIMITIVE_TOPOLOGY_TYPE topoType, CullMode cull);

	std::vector<uint8_t> m_vsTLBytecode;
	std::vector<uint8_t> m_vsLITBytecode;
	std::vector<uint8_t> m_psUiBytecode;
	uint64_t             m_vsTLHash = 0;
	uint64_t             m_vsLITHash = 0;
	uint64_t             m_psUiHash = 0;
	bool                 m_shadersReady = false;

	// Immediate primitive state
	ref_geom                              m_geomTL;
	ref_geom                              m_geomLIT;
	std::shared_ptr<xrDX12::CDx12Texture> m_activeTex;
	ref_shader                            m_activeCustomShader;
	bool                                  m_activeNullShader = false;
	ER5UiBlendMode                        m_activeBlend = ER5UiBlendMode::AlphaBlend;
	bool                                  m_activeInvertAlpha = false;
	bool                                  m_activeClampSampler = true;
	int                                   m_alphaRef = 0;
	bool                                  m_hasScissor = false;
	bool                                  m_scissorEmpty = false;
	Irect                                 m_scissor{};
	CullMode                              m_cullMode = cmNONE;
	Fmatrix                               m_xformWorld = Fidentity;
	Fmatrix                               m_xformView = Fidentity;
	Fmatrix                               m_xformProj = Fidentity;

	ePrimitiveType                        m_primType = ptNone;
	ePointType                            m_pointType = pttNone;
	u32                                   m_maxVerts = 0;
	std::vector<SR5UiVertexTL>            m_scratchTL;
	std::vector<SR5UiVertexLIT>           m_scratchLIT;

	// Recording buckets + state deduplication cache
	int                                   m_recordingBucket = -1;
	u32                                   m_recVertStart = 0;
	bool                                  m_recShaderSet = false;
	std::shared_ptr<xrDX12::CDx12Texture> m_recTex;
	ref_shader                            m_recCustomShader;
	bool                                  m_recNullShader = false;
	ER5UiBlendMode                        m_recBlend = ER5UiBlendMode::AlphaBlend;
	bool                                  m_recInvertAlpha = false;
	bool                                  m_recClampSampler = true;
	int                                   m_recAlphaRef = -1;
	bool                                  m_recScissorSet = false;
	bool                                  m_recHasScissor = false;
	Irect                                 m_recScissor{};
	bool                                  m_recCullSet = false;
	CullMode                              m_recCullMode = cmNONE;
	SUiBucket                             m_buckets[kNumBuckets];
};

extern dxUIRenderR5 UIRenderImplR5;

class dxFontRender : public IFontRender
{
public:
	dxFontRender() = default;
	~dxFontRender() override = default;

	void Initialize(LPCSTR cShader, LPCSTR cTexture) override;
	void OnRender(CGameFont& owner) override;

private:
	std::shared_ptr<xrDX12::CDx12Texture> m_texture;
	bool                                  m_invertAlpha = false;
};

class dxConsoleRenderR5 : public IConsoleRender
{
public:
	dxConsoleRenderR5() = default;
	~dxConsoleRenderR5() override = default;

	void Copy(IConsoleRender& _in) override { (void)_in; }
	void OnRender(bool bGame) override;
};

class dxApplicationRender : public IApplicationRender
{
public:
	dxApplicationRender() = default;
	~dxApplicationRender() override = default;

	void Copy(IApplicationRender& _in) override;
	void LoadBegin() override;
	void destroy_loading_shaders() override;
	void setLevelLogo(LPCSTR pszLogoName) override;
	void load_draw_internal(CApplication& owner) override;
	void KillHW() override;

private:
	void DrawFace(const std::shared_ptr<xrDX12::CDx12Texture>& tex, Frect& coords, Frect& texCoords, const Fvector2& tsz);

	std::shared_ptr<xrDX12::CDx12Texture> m_progressTex;
	std::shared_ptr<xrDX12::CDx12Texture> m_sidePanelsTex;
	std::shared_ptr<xrDX12::CDx12Texture> m_levelLogoTex;
};

class dxStatGraphRenderR5 : public IStatGraphRender
{
public:
	dxStatGraphRenderR5() = default;
	~dxStatGraphRenderR5() override = default;

	void Copy(IStatGraphRender& _in) override { (void)_in; }
	void OnDeviceCreate() override {}
	void OnDeviceDestroy() override {}
	void OnRender(CStatGraph& owner) override { (void)owner; }
};

class dxStatsRenderR5 : public IStatsRender
{
public:
	dxStatsRenderR5() = default;
	~dxStatsRenderR5() override = default;

	void Copy(IStatsRender& _in) override { (void)_in; }
	void OutData1(CGameFont& F) override;
	void OutData2(CGameFont& F) override { (void)F; }
	void OutData3(CGameFont& F) override { (void)F; }
	void OutData4(CGameFont& F) override { (void)F; }
	void GuardVerts(CGameFont& F) override { (void)F; }
	void GuardDrawCalls(CGameFont& F) override { (void)F; }
	void SetDrawParams(IRenderDeviceRender* pRender) override { (void)pRender; }
};
