#include "stdafx.h"
#include "../../Include/xrRender/DebugRender.h"
#include "../../Include/xrRender/DrawUtils.h"

class CDebugRenderR5 final : public IDebugRender
{
public:
	void Render() override {}
	void add_lines(Fvector const* /*vertices*/, u32 const& /*vertex_count*/, u16 const* /*pairs*/, u32 const& /*pair_count*/, u32 const& /*color*/, bool /*bHud*/) override {}
	void NextSceneMode() override {}
	void ZEnable(bool /*bEnable*/) override {}
	void OnFrameEnd() override {}
	void SetShader(const debug_shader& /*shader*/) override {}
	void CacheSetXformWorld(const Fmatrix& /*M*/) override {}
	void CacheSetCullMode(CullMode /*m*/) override {}
	void SetAmbient(u32 /*colour*/) override {}
	void SetDebugShader(dbgShaderHandle /*shdHandle*/) override {}
	void DestroyDebugShader(dbgShaderHandle /*shdHandle*/) override {}
	void dbg_DrawTRI(Fmatrix& /*T*/, Fvector& /*p1*/, Fvector& /*p2*/, Fvector& /*p3*/, u32 /*C*/) override {}
};

class CDrawUtilitiesR5 final : public CDUInterface
{
public:
	void __stdcall DrawCross(const Fvector&, float, float, float, float, float, float, u32, BOOL) override {}
	void __stdcall DrawCross(const Fvector&, float, u32, BOOL) override {}
	void __stdcall DrawFlag(const Fvector&, float, float, float, float, u32, BOOL) override {}
	void __stdcall DrawRomboid(const Fvector&, float, u32) override {}
	void __stdcall DrawJoint(const Fvector&, float, u32) override {}
	void __stdcall DrawSpotLight(const Fvector&, const Fvector&, float, float, u32) override {}
	void __stdcall DrawDirectionalLight(const Fvector&, const Fvector&, float, float, u32) override {}
	void __stdcall DrawPointLight(const Fvector&, float, u32) override {}
	void __stdcall DrawSound(const Fvector&, float, u32) override {}
	void __stdcall DrawLineSphere(const Fvector&, float, u32, BOOL) override {}
	void __stdcall dbgDrawPlacement(const Fvector&, int, u32, LPCSTR, u32) override {}
	void __stdcall dbgDrawVert(const Fvector&, u32, LPCSTR) override {}
	void __stdcall dbgDrawEdge(const Fvector&, const Fvector&, u32, LPCSTR) override {}
	void __stdcall dbgDrawFace(const Fvector&, const Fvector&, const Fvector&, u32, LPCSTR) override {}
	void __stdcall DrawFace(const Fvector&, const Fvector&, const Fvector&, u32, u32, BOOL, BOOL) override {}
	void __stdcall DrawLine(const Fvector&, const Fvector&, u32) override {}
	void __stdcall DrawLink(const Fvector&, const Fvector&, float, u32) override {}
	void __stdcall DrawFaceNormal(const Fvector&, const Fvector&, const Fvector&, float, u32) override {}
	void __stdcall DrawFaceNormal(const Fvector*, float, u32) override {}
	void __stdcall DrawFaceNormal(const Fvector&, const Fvector&, float, u32) override {}
	void __stdcall DrawSelectionBox(const Fvector&, const Fvector&, u32*) override {}
	void __stdcall DrawSelectionBoxB(const Fbox&, u32*) override {}
	void __stdcall DrawIdentSphere(BOOL, BOOL, u32, u32) override {}
	void __stdcall DrawIdentSpherePart(BOOL, BOOL, u32, u32) override {}
	void __stdcall DrawIdentCone(BOOL, BOOL, u32, u32) override {}
	void __stdcall DrawIdentCylinder(BOOL, BOOL, u32, u32) override {}
	void __stdcall DrawIdentBox(BOOL, BOOL, u32, u32) override {}
	void __stdcall DrawBox(const Fvector&, const Fvector&, BOOL, BOOL, u32, u32) override {}
	void __stdcall DrawAABB(const Fvector&, const Fvector&, u32, u32, BOOL, BOOL) override {}
	void __stdcall DrawAABB(const Fmatrix&, const Fvector&, const Fvector&, u32, u32, BOOL, BOOL) override {}
	void __stdcall DrawOBB(const Fmatrix&, const Fobb&, u32, u32) override {}
	void __stdcall DrawSphere(const Fmatrix&, const Fvector&, float, u32, u32, BOOL, BOOL) override {}
	void __stdcall DrawSphere(const Fmatrix&, const Fsphere&, u32, u32, BOOL, BOOL) override {}
	void __stdcall DrawCylinder(const Fmatrix&, const Fvector&, const Fvector&, float, float, u32, u32, BOOL, BOOL) override {}
	void __stdcall DrawCone(const Fmatrix&, const Fvector&, const Fvector&, float, float, u32, u32, BOOL, BOOL) override {}
	void __stdcall DrawPlane(const Fvector&, const Fvector2&, const Fvector&, u32, u32, BOOL, BOOL, BOOL) override {}
	void __stdcall DrawPlane(const Fvector&, const Fvector&, const Fvector2&, u32, u32, BOOL, BOOL, BOOL) override {}
	void __stdcall DrawRectangle(const Fvector&, const Fvector&, const Fvector&, u32, u32, BOOL, BOOL) override {}
	void __stdcall DrawGrid() override {}
	void __stdcall DrawPivot(const Fvector&, float) override {}
	void __stdcall DrawAxis(const Fmatrix&) override {}
	void __stdcall DrawObjectAxis(const Fmatrix&, float, BOOL) override {}
	void __stdcall DrawSelectionRect(const Ivector2&, const Ivector2&) override {}
	void __stdcall DrawIndexedPrimitive(int, u32, const Fvector&, const Fvector*, const u32&, const u32*, const u32&, const u32&, float) override {}
	void __stdcall OutText(const Fvector&, LPCSTR, u32, u32) override {}
	void __stdcall OnDeviceDestroy() override {}
};

CDebugRenderR5   DebugRenderImplR5;
CDrawUtilitiesR5 DUImplR5;

IDebugRender* GetDebugRenderR5() { return &DebugRenderImplR5; }
CDUInterface* GetDrawUtilitiesR5() { return &DUImplR5; }
