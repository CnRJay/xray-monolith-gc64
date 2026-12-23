#include "stdafx.h"
#include "dxDebugRender.h"
#include "dxUIShader.h"
#include "dxRenderDeviceRender.h"
#if defined(USE_DX12)
#include "../xrRenderPC_R5/r5_ui_render.h"
#endif

dxDebugRender DebugRenderImpl;

void dxDebugRender::CaptureForRenderThread()
{
	xrCriticalSectionGuard guard(&m_cs);
	m_rt_line_vertices.clear();
	m_rt_line_indices.clear();
	m_rt_line_vertices_hud.clear();
	m_rt_line_indices_hud.clear();
	m_rt_line_vertices.swap(m_line_vertices);
	m_rt_line_indices.swap(m_line_indices);
	m_rt_line_vertices_hud.swap(m_line_vertices_hud);
	m_rt_line_indices_hud.swap(m_line_indices_hud);
}

void dxDebugRender::Render()
{
	const bool on_rt = CRenderThread::IsOnRenderThread();
	if (!on_rt && (Device.m_decoupled_ui_recording || Device.IsDecoupledRenderBusy()))
		return;

	xr_unordered_map<u32, xr_vector<FVF::L>> local_verts;
	xr_unordered_map<u32, xr_vector<u16>> local_inds;
	xr_unordered_map<u32, xr_vector<FVF::L>> local_verts_hud;
	xr_unordered_map<u32, xr_vector<u16>> local_inds_hud;

	if (!on_rt)
	{
		xrCriticalSectionGuard guard(&m_cs);
		local_verts.swap(m_line_vertices);
		local_inds.swap(m_line_indices);
		local_verts_hud.swap(m_line_vertices_hud);
		local_inds_hud.swap(m_line_indices_hud);
	}

	auto& verts_hud = on_rt ? m_rt_line_vertices_hud : local_verts_hud;
	auto& inds_hud = on_rt ? m_rt_line_indices_hud : local_inds_hud;
	auto& verts = on_rt ? m_rt_line_vertices : local_verts;
	auto& inds = on_rt ? m_rt_line_indices : local_inds;

	if (verts_hud.empty() && verts.empty())
		return;

	const Fmatrix& viewM = on_rt ? Device.m_rt_view.mView : Device.mView;
	const Fmatrix& projM = on_rt ? Device.m_rt_view.mProject : Device.mProject;
	const Fmatrix& projHudM = on_rt ? Device.m_rt_view.mProjectHud : Device.mProjectHud;

	RCache.set_xform_world(Fidentity);
	RCache.set_xform_view(viewM);
	RCache.set_xform_project(projM);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Scissor(NULL);

	if (!verts_hud.empty())
	{
		// Change projection
		Fmatrix FTold = on_rt ? Device.m_rt_view.mFullTransform : Device.mFullTransform;
		if (on_rt)
			Device.m_rt_view.mFullTransform = Device.m_rt_view.mFullTransformHud;
		else
			Device.mFullTransform = Device.mFullTransformHud;
		RCache.set_xform_project(projHudM);

		// Rendering
		::Render->rmNear();

		for (auto& m_vert : verts_hud)
		{
			const u32& color = m_vert.first;
			xr_vector<FVF::L>& vert_vec = m_vert.second;
			auto& ind_vec = inds_hud.at(color);

#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
			RCache.set_Shader(dxRenderDeviceRender::Instance().m_WireShader);
			RCache.set_c("tfactor", float(color_get_R(color)) / 255.f, float(color_get_G(color)) / 255.f, float(color_get_B(color)) / 255.f, float(color_get_A(color)) / 255.f);
#endif
			RCache.dbg_Draw(D3DPT_LINELIST, &vert_vec.front(), vert_vec.size(), &ind_vec.front(), ind_vec.size() / 2);
		}

		verts_hud.clear();
		inds_hud.clear();

		::Render->rmNormal();

		// Restore projection
		if (on_rt)
			Device.m_rt_view.mFullTransform = FTold;
		else
			Device.mFullTransform = FTold;
		RCache.set_xform_project(projM);
	}

	if (verts.empty())
		return;

	for (auto& m_vert : verts)
	{
		const u32& color = m_vert.first;
		xr_vector<FVF::L>& vert_vec = m_vert.second;
		auto& ind_vec = inds.at(color);

#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
		RCache.set_Shader(dxRenderDeviceRender::Instance().m_WireShader);
		RCache.set_c("tfactor", float(color_get_R(color)) / 255.f, float(color_get_G(color)) / 255.f, float(color_get_B(color)) / 255.f, float(color_get_A(color)) / 255.f);
#endif
		RCache.dbg_Draw(D3DPT_LINELIST, &vert_vec.front(), vert_vec.size(), &ind_vec.front(), ind_vec.size() / 2);
	}

	verts.clear();
	inds.clear();
}

void dxDebugRender::add_lines(Fvector const* vertices, u32 const& vertex_count, u16 const* pairs, u32 const& pair_count, u32 const& color, bool bHud)
{
	auto appendTo = [&](xr_unordered_map<u32, xr_vector<FVF::L>>& vmap,
	                    xr_unordered_map<u32, xr_vector<u16>>& imap,
	                    xr_unordered_map<u32, xr_vector<FVF::L>>& vmap_hud,
	                    xr_unordered_map<u32, xr_vector<u16>>& imap_hud,
	                    bool canFlushNow)
	{
		size_t all_verts_count{}, all_inds_count{};
		for (auto& m_vert : vmap)
		{
			const u32& c = m_vert.first;
			all_verts_count += m_vert.second.size();
			all_inds_count += imap.at(c).size();
		}
		for (auto& m_vert : vmap_hud)
		{
			const u32& c = m_vert.first;
			all_verts_count += m_vert.second.size();
			all_inds_count += imap_hud.at(c).size();
		}

		if (((all_verts_count + vertex_count) >= u16(-1)) || ((all_inds_count + 2 * pair_count) >= u16(-1)))
		{
			if (!canFlushNow)
				return;
			Render();
		}

		auto& vert_vec = bHud ? vmap_hud[color] : vmap[color];
		auto& ind_vec = bHud ? imap_hud[color] : imap[color];

		const auto vertices_size = vert_vec.size(), indices_size = ind_vec.size();

		ind_vec.resize(indices_size + 2 * pair_count);
		auto I = ind_vec.begin() + indices_size, E = ind_vec.end();
		const u16* J = pairs;
		for (; I != E; ++I, ++J)
			*I = u16(vertices_size + *J);

		vert_vec.resize(vertices_size + vertex_count);
		auto i = vert_vec.begin() + vertices_size, e = vert_vec.end();
		Fvector const* j = vertices;
		for (; i != e; ++i, ++j)
		{
			i->color = color;
			i->p = *j;
		}
	};

	if (CRenderThread::IsOnRenderThread())
	{
		appendTo(m_rt_line_vertices, m_rt_line_indices, m_rt_line_vertices_hud, m_rt_line_indices_hud, true);
		return;
	}

	const bool canFlush = !Device.m_decoupled_ui_recording && !Device.IsDecoupledRenderBusy();
	if (canFlush)
	{
		bool needFlush = false;
		{
			xrCriticalSectionGuard guard(&m_cs);
			size_t all_verts_count{}, all_inds_count{};
			for (auto& m_vert : m_line_vertices)
			{
				all_verts_count += m_vert.second.size();
				all_inds_count += m_line_indices.at(m_vert.first).size();
			}
			for (auto& m_vert : m_line_vertices_hud)
			{
				all_verts_count += m_vert.second.size();
				all_inds_count += m_line_indices_hud.at(m_vert.first).size();
			}
			needFlush = ((all_verts_count + vertex_count) >= u16(-1)) || ((all_inds_count + 2 * pair_count) >= u16(-1));
		}
		if (needFlush)
			Render();
	}

	xrCriticalSectionGuard guard(&m_cs);
	appendTo(m_line_vertices, m_line_indices, m_line_vertices_hud, m_line_indices_hud, false);
}

void dxDebugRender::NextSceneMode()
{
//	This mode is not supported in DX10/DX11/DX12
#if	!(defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12))
	HW.Caps.SceneMode			= (HW.Caps.SceneMode+1)%3;
#endif	//	USE_DX10
}

void dxDebugRender::ZEnable(bool bEnable)
{
	RCache.set_Z(bEnable);
}

void dxDebugRender::OnFrameEnd()
{
	if (!CRenderThread::IsOnRenderThread() && (Device.m_decoupled_ui_recording || Device.IsDecoupledRenderBusy()))
		return;
	RCache.OnFrameEnd();
}

void dxDebugRender::SetShader(const debug_shader &shader)
{
#if defined(USE_DX12)
	const auto* uiSh = static_cast<const dxUIShaderR5*>(&*shader);
	if (uiSh && uiSh->GetCustomShader())
		RCache.set_Shader(const_cast<ref_shader&>(uiSh->GetCustomShader()));
#else
	RCache.set_Shader(((dxUIShader*)&*shader)->hShader);
#endif
}

void dxDebugRender::CacheSetXformWorld(const Fmatrix& M)
{
	RCache.set_xform_world(M);
}

void dxDebugRender::CacheSetCullMode(CullMode m)
{
	RCache.set_CullMode	(CULL_NONE+m);
}

void dxDebugRender::SetAmbient(u32 colour)
{
#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
	//	TODO: DX10: Check if need this for DX10
	(void)colour;
#else	//	USE_DX10
	CHK_DX(HW.pDevice->SetRenderState (D3DRS_AMBIENT, colour));
#endif	//	USE_DX10
}

void dxDebugRender::SetDebugShader(dbgShaderHandle shdHandle)
{
	R_ASSERT(shdHandle<dbgShaderCount);

	static const LPCSTR dbgShaderParams[][2] = 
	{
		{"hud\\default", "ui\\ui_pop_up_active_back"},
	};

	if(!m_dbgShaders[shdHandle])
		m_dbgShaders[shdHandle].create(
			dbgShaderParams[shdHandle][0], dbgShaderParams[shdHandle][1]);
	
	RCache.set_Shader(m_dbgShaders[shdHandle]);
}

void dxDebugRender::DestroyDebugShader(dbgShaderHandle shdHandle)
{
	R_ASSERT(shdHandle<dbgShaderCount);
	m_dbgShaders[shdHandle].destroy();
}

void dxDebugRender::dbg_DrawTRI(Fmatrix& T, Fvector& p1, Fvector& p2, Fvector& p3, u32 C)
{
	RCache.dbg_DrawTRI(T, p1, p2, p3, C);
}

struct RDebugRender: public dxDebugRender, public pureRender
{
public:
	RDebugRender()
	{
		Device.seqRender.Add(this,REG_PRIORITY_LOW-100);
	}

	virtual	~RDebugRender()
	{
		Device.seqRender.Remove(this);
	}

	void OnRender()
	{
		Render();
	}

	virtual void add_lines(Fvector const *vertices, u32 const &vertex_count, u16 const *pairs, u32 const &pair_count, u32 const &color, bool bHud = false)
	{
		__super::add_lines(vertices, vertex_count, pairs, pair_count, color, bHud);
	}
} rdebug_render_impl;

dxDebugRender *rdebug_render = &rdebug_render_impl; 