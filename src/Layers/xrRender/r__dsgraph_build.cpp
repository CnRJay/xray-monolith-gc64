#include "stdafx.h"

#include "fhierrarhyvisual.h"
#include "SkeletonCustom.h"
#include "SkeletonX.h"
#include "../../xrEngine/fmesh.h"
#include "../../xrEngine/irenderable.h"

#include "flod.h"
#include "particlegroup.h"
#include "FTreeVisual.h"

using namespace R_dsgraph;

////////////////////////////////////////////////////////////////////////////////////////////////////
// Scene graph actual insertion and sorting ////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////
float r_ssaDISCARD;
float r_ssaDONTSORT;
float r_ssaLOD_A, r_ssaLOD_B;
float r_ssaGLOD_start, r_ssaGLOD_end;
float r_ssaHZBvsTEX;

ICF float CalcSSA(float& distSQ, Fvector& C, float R)
{
	distSQ = Device.vCameraPosition.distance_to_sqr(C) + EPS;
    return (R * R / distSQ);
}

ICF float CalcSSA(float& distSQ, Fvector& C, dxRender_Visual* V)
{
    return CalcSSA(distSQ, C, V->vis.sphere.R);
}

#if RENDER == R_R4 || RENDER == R_R5
// Fast IEEE-754 log2 approximation for positive floats (max error < 0.012 mips, zero libm call).
ICF float FastLog2Pos(float x)
{
	u32 bits;
	std::memcpy(&bits, &x, sizeof(bits));
	const int exp = int(bits >> 23) - 127;
	const float m = float(bits & 0x7fffffu) * (1.f / 8388608.f);
	return float(exp) + m * (1.34f - 0.34f * m);
}

// Per-frame invariant scale factor: 0.5 * height * mProject._22 * exp2(-mipBias) * 2.0
ICF float TextureNeedFrameScale()
{
	static thread_local u32 s_cachedFrame = u32(-1);
	static thread_local float s_cachedMipBias = -999.f;
	static thread_local float s_cachedScale = 0.f;

	const u32 curFrame = Device.dwFrame;
	const float mipBias = RImplementation.m_lastAppliedMipBias;
	if (s_cachedFrame != curFrame || s_cachedMipBias != mipBias)
	{
		const CRenderTarget* target = RImplementation.TargetMain;
		if (!target)
			return 0.f;
		float height = float(target->Height);
		extern float g_pip_scope_ratio;
		extern float g_pip_scope_magnification;
		if (Device.true_pip_on && Device.m_SecondViewport.IsSVPActive())
			height = _max(height, float(target->DisplayHeight) * g_pip_scope_ratio * g_pip_scope_magnification);
		// Factor of 2 keeps one extra mip sharp ahead of approach/ADS.
		s_cachedScale = height * Device.mProject._22 * exp2f(-mipBias);
		s_cachedFrame = curFrame;
		s_cachedMipBias = mipBias;
	}
	return s_cachedScale;
}

// Texture sharpness a mesh needs at its nearest point, in CTexture::NoteNeed units. World-space meshes pass no xform.
ICF u16 TextureNeed(const dxRender_Visual* V, const Fmatrix* xform)
{
	if (V->uv_density <= 0.f)
		return 0xffff;

	const float frameScale = TextureNeedFrameScale();
	if (frameScale <= 0.f)
		return 0xffff;

	const Fvector& eye = Device.vCameraPosition;
	float dist, scale = 1.f;
	if (xform)
	{
		Fvector center;
		xform->transform_tiny(center, V->vis.sphere.P);
		scale = xform->i.magnitude();
		dist = eye.distance_to(center) - V->vis.sphere.R * scale * 1.5f; // animation moves parts out of the bind pose
	}
	else
	{
		const Fbox& bb = V->vis.box;
		Fvector p;
		p.set(clampr(eye.x, bb.min.x, bb.max.x), clampr(eye.y, bb.min.y, bb.max.y), clampr(eye.z, bb.min.z, bb.max.z));
		dist = eye.distance_to(p);
	}

	const float texelsPerUv = frameScale * scale / (_max(dist, 0.25f) * V->uv_density);
	if (texelsPerUv <= 1.f)
		return 1u;
	const float need = FastLog2Pos(texelsPerUv) * 1024.f;
	return need < 65535.f ? u16(_max(need, 1.f)) : u16(0xffff);
}

ICF void NoteTextureNeed(ShaderElement* sh, u16 need)
{
	if (!sh)
		return;
	const u32 frame = Device.dwFrame;
	for (auto& pass : sh->passes)
		if (pass && pass->T)
			pass->T->NoteNeed(frame, need);
}
#endif

ICF bool R4FullDetailRejectStatic(dxRender_Visual* pVisual, bool normalPhase)
{
#if RENDER == R_R4 || RENDER == R_R5
	if (ps_r4_full_detail_distance_scale >= 1.f || !normalPhase ||
		pVisual->flags.test(IRenderVisualFlags::eIgnoreOptimization) || !g_pGamePersistent ||
		!g_pGamePersistent->Environment().CurrentEnv)
		return false;

	// Keep the engine's normal LOD selection alive beyond the full-detail range.
	if (pVisual->Type == MT_LOD)
		return false;

	const float farPlane = g_pGamePersistent->Environment().CurrentEnv->far_plane;
	const float fullDetailDistance = std::max(100.f, farPlane * ps_r4_full_detail_distance_scale);
	float distanceSquared;
	const float ssa = CalcSSA(distanceSquared, pVisual->vis.sphere.P, pVisual);
	const float nearestDistance = _sqrt(distanceSquared) - pVisual->vis.sphere.R;
	if (nearestDistance <= fullDetailDistance)
		return false;

	const float transitionRange = std::max(1.f, farPlane - fullDetailDistance);
	const float transition = clampr((nearestDistance - fullDetailDistance) / transitionRange, 0.f, 1.f);
	return ssa <= r_ssaDISCARD * (1.f + transition * 11.f);
#else
	return false;
#endif
}

void CDSGraphManager::r_dsgraph_insert_dynamic(dxRender_Visual *pVisual, Fmatrix* xform)
{
	Fvector Center;
	xform->transform_tiny(Center, pVisual->vis.sphere.P);
    // Attachments can submit the same visual at several instance transforms in one pass.
    // Under decoupled rendering, always own a snapshot of the dynamic transform so Frame N+1
    // updates to CObject::XFORM() never race with Render Thread Frame N submission.
    if (!get_UI3D() && (g_rt_bone_arena.active || (val_pObject && !val_pObject->dcast_CObject())))
    {
        owned_transforms.push_back(*xform);
        xform = &owned_transforms.back();
    }
    if (get_UI3D())
    {
        VERIFY(pVisual->shader._get());
        const float distance_squared = Device.vCameraPosition.distance_to_sqr(Center);
#if RENDER == R_R4 || RENDER == R_R5
        // Match main's DX11 icon classification and SSA test, outside world HOM culling.
        const float icon_ssa = pVisual->vis.sphere.R / (distance_squared + EPS);
        if (icon_ssa <= r_ssaDISCARD) return;
        ShaderElement* shader = RImplementation.rimp_select_sh_dynamic(pVisual, distance_squared + EPS);
        if (!shader) return;
#endif
        owned_transforms.push_back(*xform);
        Fmatrix* icon_transform = &owned_transforms.back();
#if RENDER == R_R4 || RENDER == R_R5
        NoteTextureNeed(shader, 0xffff);
        NoteTextureNeed(pVisual->shader->E[4]._get(), 0xffff);
        if (shader->flags.bStrictB2F)
            RGraph.mapUI3DSorted.emplace_back(distance_squared + EPS, icon_ssa, nullptr, pVisual, icon_transform, shader, false);
        else
        {
            RGraph.mapUI3D.emplace_back(distance_squared + EPS, icon_ssa, nullptr, pVisual, icon_transform, shader, false);
            if (shader->flags.bEmissive)
                RGraph.mapUI3DEmissive.emplace_back(distance_squared + EPS, icon_ssa, nullptr, pVisual,
                    icon_transform, pVisual->shader->E[4]._get(), false);
        }
#else
        // DX8/9/10 use the dedicated icon shader for every mesh, far to near.
        RGraph.mapUI3DSorted.emplace_back(distance_squared, 1.f, nullptr, pVisual, icon_transform, nullptr, false);
#endif
        return;
    }


	float distSQ;
	float SSA = CalcSSA(distSQ, Center, pVisual);
    Flags16& flags = pVisual->flags;
    ShaderElement* sh_d = &*pVisual->shader->E[4];
    if (!(flags.test(IRenderVisualFlags::eIgnoreOptimization) || (sh_d && sh_d->flags.bEmissive)))
    {
		// pip the ssa is main-view, the magnified scope replays this shared graph and resolves
		// mag-times smaller parts (distant NPC heads), scale the discard by the scope coverage
		float ssa_discard = r_ssaDISCARD;
		{
			extern float g_pip_scope_ratio;
			extern float g_pip_scope_magnification;
			if (ps_r__svp_npc_detail && Device.true_pip_on && Device.m_SecondViewport.IsSVPActive()
				&& g_pip_scope_magnification > 1.f)
			{
				const float m = g_pip_scope_ratio * g_pip_scope_magnification;
				ssa_discard /= m * m;
			}
		}
        if (SSA < ssa_discard)
        {
            //Msg("SSA %.2f discarded", SSA);
            return;
        }
    }
    

	// HOM occlusion culling for dynamic objects
    if (ps_r__common_flags.test(RFLAG_HOM_DYNAMIC))
    {
#if RENDER!=R_R1
        if (i_mask[CDSGraphManager::fl_normal])
#endif
        {
            Fbox world_bb;
            world_bb.xform(pVisual->vis.box, *xform);
            if (!RImplementation.HOM.visible(world_bb) && !(bus_layer_bits && ((val_busTag & bus_layer_bits) || ShaderBus::layer_root(val_pObject))
                && !pVisual->dcast_ParticleCustom()))
                return;
        }
    }

	// an object the game does not draw goes to the object mask alone
	if (bus_mask_only)
	{
		if (ShaderElement* sh = RImplementation.rimp_select_sh_dynamic(pVisual, distSQ))
			bus_hidden.emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh, false, 0, val_fCustomFOV, val_busTag);
		return;
	}

	// Distortive geometry should be marked and R2 special-cases it
	// a) Allow to optimize RT order
	// b) Should be rendered to special distort buffer in another pass
	VERIFY(pVisual->shader._get());

	if (sh_d && sh_d->flags.bDistort && i_mask[sh_d->flags.iPriority/2])
	{
		bool drop = false;
		if (ps_r__svp_skip_hud_distort && Device.true_pip_on && Device.m_SecondViewport.IsSVPActive())
		{
			IParticleCustom* pc = pVisual->dcast_ParticleCustom();
			drop = pc && pc->GetHudMode() && pc->GetWeaponFX();
		}
		if (!drop)
		{
			if (val_fCustomFOV != 0.f)
				RGraph.mapCustomFOVSorted.Distort.emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh_d, false, 0, val_fCustomFOV);
			else if (i_mask[CDSGraphManager::fl_hud])
				RGraph.mapHUDSorted.Distort.emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh_d,
					i_mask[CDSGraphManager::fl_hud], val_hud_role);
			else
				RGraph.mapDynamicSorted.Distort.emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh_d, i_mask[CDSGraphManager::fl_hud]);
		}
	}

	// Select shader
#if RENDER == R_R4 || RENDER == R_R5
	const bool isNormalPhase = i_mask[CDSGraphManager::fl_normal];
	ShaderElement* sh = RImplementation.rimp_select_sh_dynamic(pVisual, distSQ, isNormalPhase);
#else
	ShaderElement* sh = RImplementation.rimp_select_sh_dynamic(pVisual, distSQ);
#endif

	if (0==sh)
		return;
	u32 shader_priority = sh->flags.iPriority/2;
	if (!i_mask[shader_priority])
		return;

#if RENDER == R_R4 || RENDER == R_R5
	if (ps_r4_tex_stream && ps_r4_tex_stream_screen_size && isNormalPhase)
	{
		const bool close = i_mask[CDSGraphManager::fl_hud] || i_mask[CDSGraphManager::fl_cam] || get_HUD() || val_fCustomFOV != 0.f;
		const u16 need = close ? u16(0xffff) : TextureNeed(pVisual, xform);
		NoteTextureNeed(sh, need);
		if (sh_d && (sh_d->flags.bDistort || sh->flags.bEmissive))
			NoteTextureNeed(sh_d, need);
	}
#endif

	// Create common node
	// NOTE: Invisible elements exist only in R1

#if defined(USE_DX11) || defined(USE_DX12) //  Redotix99: for 3D Shader Based Scopes
	if (Device.true_pip_on && sh->flags.iScopeLense > 0)
	{
		if (sh->flags.iScopeLense == 3)
		{
			// Aiming an alt/secondary sight (e.g. canted T-12W thermal alongside a primary scope):
			// SVP is inactive and the stock 3DSS reticle pass renders the secondary optic, so keep
			// every visible scopelense(3) mesh instead of collapsing to the rearmost primary eyepiece.
			if (Device.m_SecondViewport.svp_alt_sight)
			{
				if (CSkeletonX* skeleton = fast_dynamic_cast<CSkeletonX*>(pVisual))
				{
					if (!skeleton->SVP_LensBoneVisible())
						return;
				}
				for (const auto& n : RGraph.mapScopeHUDSorted)
					if (n.pVisual == pVisual && n.pMatrix == xform)
						return;
				RGraph.mapScopeHUDSorted.emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh,
					i_mask[CDSGraphManager::fl_hud], val_hud_role);
				return;
			}

			auto lens_center = [](dxRender_Visual* visual, Fmatrix* root, Fvector& center)
			{
				Fmatrix world = *root;
				if (CSkeletonX* skeleton = fast_dynamic_cast<CSkeletonX*>(visual))
				{
					if (!skeleton->SVP_LensBoneVisible())
						return false;
					Fmatrix bone;
					if (skeleton->SVP_LensBoneXform(bone))
						world.mulB_43(bone);
				}
				world.transform_tiny(center, visual->getVisData().sphere.P);
				return true;
			};
			Fvector lp;
			if (!lens_center(pVisual, xform, lp))
				return;
			Fvector wfwd;
			wfwd.set(xform->k);
			wfwd.normalize_safe();
			const float lens_axial = lp.dotproduct(wfwd);
			if (!_valid(lens_axial))
				return;

			auto& M = RGraph.mapScopeHUDSorted;
			bool keep_oc = M.empty();
			if (!keep_oc)
			{
				auto& f = M.front();
				Fvector ep;
				if (!lens_center(f.pVisual, f.pMatrix, ep))
				{
					M.clear();
					keep_oc = true;
				}
				else
				{
					const float previous_axial = ep.dotproduct(wfwd);
					keep_oc = !_valid(previous_axial) || lens_axial < previous_axial;
				}
			}
			if (keep_oc)
			{
				M.clear();
				M.emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh,
					i_mask[CDSGraphManager::fl_hud], val_hud_role);
			}

			auto& O = RGraph.mapScopeHUDObjective;
			bool keep_obj = O.empty();
			if (!keep_obj)
			{
				auto& f = O.front();
				Fvector op;
				if (!lens_center(f.pVisual, f.pMatrix, op))
				{
					O.clear();
					keep_obj = true;
				}
				else
				{
					const float previous_axial = op.dotproduct(wfwd);
					keep_obj = !_valid(previous_axial) || lens_axial > previous_axial;
				}
			}
			if (keep_obj)
			{
				O.clear();
				O.emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh,
					i_mask[CDSGraphManager::fl_hud], val_hud_role);
			}
			return;
		}
		if (sh->flags.iScopeLense == 10 || sh->flags.iScopeLense == 12)
		{
			for (const auto& n : RGraph.mapReflexHUDSorted)
				if (n.pVisual == pVisual && n.pMatrix == xform)
					return;
			RGraph.mapReflexHUDSorted.emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh,
				i_mask[CDSGraphManager::fl_hud], val_hud_role);
			return;
		}
		if (sh->flags.iScopeLense == 11)
		{
			for (const auto& n : RGraph.mapTransparentHUDSorted)
				if (n.pVisual == pVisual)
					return;
			RGraph.mapTransparentHUDSorted.emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh,
				i_mask[CDSGraphManager::fl_hud], val_hud_role);
			return;
		}
		if (Device.m_SecondViewport.IsSVPActive())
			return;
	}
	switch (sh->flags.iScopeLense) {
		case 0:
			break;
		case 1: {
			(get_CamAttached() ? RGraph.mapCamAttached : RGraph.mapHUD).emplace_back(EPS, SSA, val_pObject, pVisual, xform, sh,
				i_mask[CDSGraphManager::fl_hud], val_hud_role, val_fCustomFOV, val_busTag | (get_HUD() ? ShaderBus::hud_lens : 0));
			return;
		}
		case 2: {
			(get_CamAttached() ? RGraph.mapScopeCamAttached : RGraph.mapScopeHUD).emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh,
				i_mask[CDSGraphManager::fl_hud], val_hud_role, val_fCustomFOV, val_busTag | (get_HUD() ? ShaderBus::hud_lens : 0));
			return;
		}
		case 3:
		case 11:
		case 12:
			RGraph.mapScopeHUDSorted.emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh,
				i_mask[CDSGraphManager::fl_hud], val_hud_role);
			return;
	}
#endif

    if (get_HUD() && val_fCustomFOV != 0.f)
    {
        if (sh->flags.bStrictB2F)
            RGraph.mapCustomFOVSorted.Sorted.emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh, false, 0, val_fCustomFOV);
        else
            RGraph.mapCustomFOV.emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh, false, val_hud_role, val_fCustomFOV, val_busTag);
#if RENDER != R_R1
        if (sh->flags.bEmissive)
            RGraph.mapCustomFOVSorted.Emissive.emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh_d, false, 0, val_fCustomFOV);
#endif
        return;
    }

	// HUD rendering
	if (i_mask[CDSGraphManager::fl_hud])
	{
#if RENDER == R_R4 || RENDER == R_R5
		if (sh->flags.bAfterUpscaling && !i_mask[CDSGraphManager::fl_cam] && !RImplementation.o.dx10_msaa &&
			ps_r2_nightvision == 0 && ps_r2_heatvision == 0)
		{
			RGraph.mapHUDAfterUpscaling.emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh,
				i_mask[CDSGraphManager::fl_hud], val_hud_role);
			return;
		}
#endif
		if (sh->flags.bStrictB2F)
		{
#if RENDER!=R_R1
			if (sh->flags.bEmissive)
			{
				if (i_mask[CDSGraphManager::fl_cam])
					RGraph.mapCamAttachedSorted.Emissive.emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh_d, i_mask[CDSGraphManager::fl_cam]);
				else
					RGraph.mapHUDSorted.Emissive.emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh_d,
						i_mask[CDSGraphManager::fl_hud], val_hud_role);
			}
#endif // RENDER!=R_R1
			if (i_mask[CDSGraphManager::fl_cam])
				RGraph.mapCamAttachedSorted.Sorted.emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh, i_mask[CDSGraphManager::fl_cam]);
			else
				RGraph.mapHUDSorted.Sorted.emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh,
					i_mask[CDSGraphManager::fl_hud], val_hud_role);
			return;
		}
		else
		{
			if (i_mask[CDSGraphManager::fl_cam])
				RGraph.mapCamAttached.emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh, i_mask[CDSGraphManager::fl_cam], 0, 0.f, val_busTag);
			else
				RGraph.mapHUD.emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh, i_mask[CDSGraphManager::fl_hud], val_hud_role, 0.f, val_busTag);

			/*
#if RENDER==R_R4
			if (RImplementation.o.ssfx_core && !sh->passes[0]->ps->hud_disabled)
			{
				HUDMask_Node* N2 = val_bCamAttached ? HUDMaskCamAttached.insertInAnyWay(distSQ) : HUDMask.insertInAnyWay(distSQ);
				N2->val.ssa = SSA;
				N2->val.pObject = RI.val_pObject;
				N2->val.pVisual = pVisual;
				N2->val.Matrix = *RI.val_pTransform;
				N2->val.se = sh;
			}
#endif*/

#if RENDER!=R_R1
			if (sh->flags.bEmissive)
			{
				if (i_mask[CDSGraphManager::fl_cam])
					RGraph.mapCamAttachedSorted.Emissive.emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh_d, i_mask[CDSGraphManager::fl_cam]);
				else
					RGraph.mapHUDSorted.Emissive.emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh_d,
						i_mask[CDSGraphManager::fl_hud], val_hud_role);
			}
				
#endif	//	RENDER!=R_R1

			return;
		}
	}

	// Shadows registering
#if RENDER==R_R1
	DSGraphItem<u32, false> item = { 0, SSA, val_pObject, pVisual, xform, nullptr, get_HUD(), val_fCustomFOV };
	R_dsgraph::mapDSGraphItemsMap<u32, false>::TNode N = { 0, item };
	RImplementation.L_Shadows->add_element(N);
#endif
	if (i_mask[CDSGraphManager::fl_invisible])
		return;

	// strict-sorting selection
	if (sh->flags.bStrictB2F && !pVisual->dcast_ParticleCustom())
	{
		auto& graph = val_fCustomFOV != 0.f ? RGraph.mapCustomFOVSorted.Sorted : RGraph.mapDynamicSorted.Sorted;
		graph.emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh, get_HUD(), val_hud_role, val_fCustomFOV, val_busTag);
		return;
	}

#if RENDER!=R_R1
	// Emissive geometry should be marked and R2 special-cases it
	// a) Allow to skeep already lit pixels
	// b) Allow to make them 100% lit and really bright
	// c) Should not cast shadows
	// d) Should be rendered to accumulation buffer in the second pass
	if (sh->flags.bEmissive)
	{
		auto& graph = val_fCustomFOV != 0.f ? RGraph.mapCustomFOVSorted.Emissive : RGraph.mapDynamicSorted.Emissive;
		graph.emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh_d, get_HUD(), val_hud_role, val_fCustomFOV);
	}

	if (sh->flags.bWmark && i_mask[CDSGraphManager::fl_wmarks])
	{
		if (i_mask[CDSGraphManager::fl_hud])
			RGraph.mapHUDSorted.Wmark.emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh,
				i_mask[CDSGraphManager::fl_hud], val_hud_role, val_fCustomFOV);
		else
			RGraph.mapDynamicSorted.Wmark.emplace_back(distSQ, SSA, val_pObject, pVisual, xform, sh, get_HUD(), 0, val_fCustomFOV);
		return;
	}
#endif

	for (u32 iPass = 0; iPass < sh->passes.size(); ++iPass)
	{
		// the most common node
		
		if (sh->passes[iPass] == nullptr)
		{
			continue;
		}

		SPass& pass = *sh->passes[iPass];

#if RENDER==R_R1
		AddToRenderQueue(RGraph.mapDynamicPasses[shader_priority][iPass], item, pass);
#else
		AddToRenderQueue(RGraph.mapDynamicPasses[shader_priority][iPass], { 0, SSA, val_pObject, pVisual, xform, sh, get_HUD(), val_hud_role, val_fCustomFOV, val_busTag }, pass);
#endif
	}
}

extern float ps_r__ssaDISCARD_exp;
extern float ps_r__ssaDISCARD_fade_k;
void CDSGraphManager::r_dsgraph_insert_static(dxRender_Visual *pVisual)
{
	if (m_static_seen.find(pVisual) != m_static_seen.end())
	{
		if (PortalTraverseDbg_Enabled())
		{
			PortalTraverseDebugStats& dbg = PortalTraverseDbg_Get();
			const bool opt_bucket = PortalTraverseDbg_IsOptions(i_options);
			++dbg.static_dedup_skipped;
			if (opt_bucket)
				++dbg.static_dedup_skipped_opt;
			else
				++dbg.static_dedup_skipped_noopt;
		}
		return;
	}
	m_static_seen.insert(pVisual);
	if (PortalTraverseDbg_Enabled())
	{
		PortalTraverseDebugStats& dbg = PortalTraverseDbg_Get();
		const bool opt_bucket = PortalTraverseDbg_IsOptions(i_options);
		++dbg.static_dedup_seen;
		if (opt_bucket)
			++dbg.static_dedup_seen_opt;
		else
			++dbg.static_dedup_seen_noopt;
	}

	float distSQ;
	float SSA = CalcSSA(distSQ, pVisual->vis.sphere.P, pVisual);
    Flags16& flags = pVisual->flags;
    ShaderElement* sh_d = &*pVisual->shader->E[4];
    if (!(flags.test(IRenderVisualFlags::eIgnoreOptimization) || (sh_d && sh_d->flags.bEmissive)))
    {
        if (SSA < r_ssaDISCARD)
            return;

        // demonized: Replace hard cutoff with gradient cutoff
        // Smaller objects that fail the SSA test will still render depending on how much smaller they are than the discard limit.
        // Reduces the "rendering radius" effect and makes pop-in less noticeable
        // Allows to increase the discard limit for better performance without making pop-in much worse
        // Define where the "thinning" begins. 
        // E.g., objects 4x the size of the discard limit start fading.
        float fade_start = r_ssaDISCARD * ps_r__ssaDISCARD_fade_k;

        // The Gradient Zone
        if (SSA < fade_start)
        {
            // Calculate a linear survival probability between 0.0 and 1.0
            float survival_chance = (SSA - r_ssaDISCARD) / (fade_start - r_ssaDISCARD);

            // Convert the 32-bit hash to a float between 0.0 and 1.0
            // Multiplying by 1.0 / 2^32 is faster than float division
            u32 hash = GetFvectorHash(pVisual->vis.sphere.P);
            constexpr float hash_to_float = 1.0f / 4294967296.0f;
            float val = hash * hash_to_float;

            // If the object's hash value is higher than its survival chance, cull it
            if (val > _powf(survival_chance, ps_r__ssaDISCARD_exp))
                return;
        }
    }

	// Distortive geometry should be marked and R2 special-cases it
	// a) Allow to optimize RT order
	// b) Should be rendered to special distort buffer in another pass
	VERIFY(pVisual->shader._get());
	if (sh_d && sh_d->flags.bDistort && i_mask[sh_d->flags.iPriority/2])
		RGraph.mapStaticSorted.Distort.emplace_back(distSQ, SSA, nullptr, pVisual, &Fidentity, sh_d, false);

	// Select shader
#if RENDER == R_R4 || RENDER == R_R5
	const bool isNormalPhase = i_mask[CDSGraphManager::fl_normal];
	ShaderElement* sh = RImplementation.rimp_select_sh_static(pVisual, distSQ, isNormalPhase);
#else
	ShaderElement* sh = RImplementation.rimp_select_sh_static(pVisual, distSQ);
#endif

	if (0 == sh)
		return;
	u32 shader_priority = sh->flags.iPriority / 2;
	if (!i_mask[shader_priority])
		return;

#if RENDER == R_R4 || RENDER == R_R5
	if (ps_r4_tex_stream && ps_r4_tex_stream_screen_size && isNormalPhase)
	{
		const u16 need = TextureNeed(pVisual, nullptr);
		NoteTextureNeed(sh, need);
		if (sh_d && (sh_d->flags.bDistort || sh->flags.bEmissive))
			NoteTextureNeed(sh_d, need);
	}
#endif

	// Water rendering
#if (RENDER == R_R4) || (RENDER == R_R5)
	if (sh->flags.isWater && (RImplementation.o.ssfx_water || RImplementation.o.ssfx_ice))
	{
		RGraph.mapWater.emplace_back(distSQ, SSA, nullptr, pVisual, &Fidentity, sh, false);
		return;
	}
#endif

	// strict-sorting selection
	if (sh->flags.bStrictB2F)
	{
		RGraph.mapStaticSorted.Sorted.emplace_back(distSQ, SSA, nullptr, pVisual, &Fidentity, sh, false);
		return;
	}

#if RENDER!=R_R1
	// Emissive geometry should be marked and R2 special-cases it
	// a) Allow to skeep already lit pixels
	// b) Allow to make them 100% lit and really bright
	// c) Should not cast shadows
	// d) Should be rendered to accumulation buffer in the second pass
	if (sh->flags.bEmissive)
		RGraph.mapStaticSorted.Emissive.emplace_back(distSQ, SSA, nullptr, pVisual, &Fidentity, sh_d, false );

	if (sh->flags.bWmark && i_mask[CDSGraphManager::fl_wmarks])
	{
		RGraph.mapStaticSorted.Wmark.emplace_back(distSQ, SSA, nullptr, pVisual, &Fidentity, sh, false);
		return;
	}
#endif

	for (u32 iPass = 0; iPass < sh->passes.size(); ++iPass)
	{
		// the most common node
		if (sh->passes[iPass] == nullptr)
			continue;

		SPass& pass	= *sh->passes[iPass];

		AddToRenderQueue(RGraph.mapStaticPasses[shader_priority][iPass], { 0, SSA, nullptr, pVisual, nullptr, nullptr, false }, pass);
	}
}

void CDSGraphManager::AddToRenderQueue(R_dsgraph::RenderQueue& queue, const R_dsgraph::DSGraphItem<u32, false>& item, const SPass& pass)
{
	if (PortalTraverseDbg_Enabled())
	{
		PortalTraverseDebugStats& dbg = PortalTraverseDbg_Get();
		const bool opt_bucket = PortalTraverseDbg_IsOptions(i_options);
		// Static items use nullptr matrix/object in current pipeline.
		if (item.pMatrix == nullptr && item.pObject == nullptr)
		{
			++dbg.queue_static_packets;
			if (opt_bucket)
				++dbg.queue_static_packets_opt;
			else
				++dbg.queue_static_packets_noopt;
		}
		else
		{
			++dbg.queue_dynamic_packets;
			if (opt_bucket)
				++dbg.queue_dynamic_packets_opt;
			else
				++dbg.queue_dynamic_packets_noopt;
		}
	}

	queue.sorted = false; // the sole insertion path, an append drops the sort memo
	queue.emplace_back(item, pass);
}

////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////
void CDSGraphManager::add_Dynamic(IRenderVisual* piVisual, Fmatrix* xform)
{
	
	dxRender_Visual* pVisual = (dxRender_Visual*)piVisual;
	if (!pVisual) return;

	Flags16& flags = piVisual->flags;

	if (!i_mask[CDSGraphManager::fl_normal] && !!flags.test(IRenderVisualFlags::eNoShadow))
		return;

	// Visual is 100% visible - simply add it
	switch (pVisual->Type)
	{
	case MT_PARTICLE_GROUP:
	{
		// Add all children, doesn't perform any tests
		PS::CParticleGroup* pG = (PS::CParticleGroup*)pVisual->dcast_ParticleCustom();
		xrCriticalSectionGuard guard(&pG->onframe_lock);
		for (PS::CParticleGroup::SItem& I_ : pG->items)
		{
			add_Dynamic(I_._effect, xform);
			add_leafs_Dynamic(I_._children_related, xform);
			add_leafs_Dynamic(I_._children_free, xform);
		}
	}return;

	case MT_HIERRARHY:
	{
		// Add all children, doesn't perform any tests
		FHierrarhyVisual* pV = (FHierrarhyVisual*)pVisual;
		add_leafs_Dynamic(pV->children, xform);
	}return;

	case MT_SKELETON_ANIM:
	case MT_SKELETON_RIGID:
	{
		// Add all children, doesn't perform any tests
		CKinematics* pV = (CKinematics*)pVisual;
		BOOL _use_lod = FALSE;
		if (pV->m_lod && !get_UI3D())
		{
			Fvector Tpos;
			float D;
			xform->transform_tiny(Tpos, pV->vis.sphere.P);
			float ssa = CalcSSA(D, Tpos, pV->vis.sphere.R * 0.5f);	// assume dynamics never consume full sphere
			if (ssa < r_ssaLOD_A)
				_use_lod = TRUE;
		}
		if (_use_lod)
			add_Dynamic(pV->m_lod, xform);
		else
		{
			if (get_UI3D() || ((val_busTag & ~ShaderBus::hud_mask_bits) && bus_mask_runs()))
				pV->CalculateBones(TRUE);
			if (!get_UI3D() && i_mask[CDSGraphManager::fl_normal] && !bus_mask_only)
				pV->CalculateWallmarks();
			if (g_rt_bone_arena.active)
				pV->SnapshotBonesForRT();
			add_leafs_Dynamic(pV->children, xform);
		}
	}return;

	default:
	{
		// General type of visual
		// Calculate distance to it's center
		r_dsgraph_insert_dynamic(pVisual, xform);
	}return;
	}
}

void CDSGraphManager::add_Dynamic(dxRender_Visual* pVisual, Fmatrix* xform)
{
	if (!pVisual) return;

	Flags16& flags = pVisual->dcast_RenderVisual()->flags;

	if (!i_mask[CDSGraphManager::fl_normal] && !!flags.test(IRenderVisualFlags::eNoShadow))
		return;

	// Visual is 100% visible - simply add it
	switch (pVisual->Type)
	{
	case MT_PARTICLE_GROUP:
	{
		// Add all children, doesn't perform any tests
		PS::CParticleGroup* pG = (PS::CParticleGroup*)pVisual->dcast_ParticleCustom();
		xrCriticalSectionGuard guard(&pG->onframe_lock);
		for (PS::CParticleGroup::SItem& I_ : pG->items)
		{
			add_Dynamic(I_._effect, xform);
			add_leafs_Dynamic(I_._children_related, xform);
			add_leafs_Dynamic(I_._children_free, xform);
		}
	}break;

	case MT_HIERRARHY:
	{
		// Add all children, doesn't perform any tests
		FHierrarhyVisual* pV = (FHierrarhyVisual*)pVisual;
		add_leafs_Dynamic(pV->children, xform);
	}break;

	case MT_SKELETON_ANIM:
	case MT_SKELETON_RIGID:
	{
		// Add all children, doesn't perform any tests
		CKinematics* pV = (CKinematics*)pVisual;
		BOOL _use_lod = FALSE;
		if (pV->m_lod && !get_UI3D())
		{
			Fvector Tpos;
			float D;
			xform->transform_tiny(Tpos, pV->vis.sphere.P);
			float ssa = CalcSSA(D, Tpos, pV->vis.sphere.R * 0.5f);	// assume dynamics never consume full sphere
			if (ssa < r_ssaLOD_A)
				_use_lod = TRUE;
		}
		if (_use_lod)
			add_Dynamic(pV->m_lod, xform);
		else
		{
			if (get_UI3D() || ((val_busTag & ~ShaderBus::hud_mask_bits) && bus_mask_runs()))
				pV->CalculateBones(TRUE);
			if (!get_UI3D() && i_mask[CDSGraphManager::fl_normal] && !bus_mask_only)
				pV->CalculateWallmarks();
			if (g_rt_bone_arena.active)
				pV->SnapshotBonesForRT();
			add_leafs_Dynamic(pV->children, xform);
		}
	}break;

	default:
	{
		// General type of visual
		// Calculate distance to it's center
		r_dsgraph_insert_dynamic(pVisual, xform);
	}break;
	}
}

void CDSGraphManager::add_leafs_Dynamic(xr_vector<dxRender_Visual*>& children, Fmatrix* xform)
{
	for (dxRender_Visual* pVisual : children)
	{
		add_Dynamic(pVisual, xform);
	}
}

void CDSGraphManager::add_leafs_Dynamic(xr_vector<IRenderVisual*>& children, Fmatrix* xform)
{
	for (IRenderVisual* pVisual : children)
	{
		add_Dynamic(pVisual, xform);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////
void CDSGraphManager::add_Static(IRenderVisual* piVisual, CFrustum& frustum, u32 planes)
{
	dxRender_Visual* pVisual = (dxRender_Visual*)piVisual;
	if (!pVisual) return;

	Flags16& flags = piVisual->flags;
	if (!i_mask[CDSGraphManager::fl_normal] && !!flags.test(IRenderVisualFlags::eNoShadow))
		return;

	// Check frustum visibility and calculate distance to visual's center
	vis_data& vis = pVisual->vis;
	EFC_Visible VIS = frustum.testSAABB(vis.sphere.P, vis.sphere.R, vis.box.data(), planes);

	if (fcvNone == VIS)
		return;

	if (R4FullDetailRejectStatic(pVisual, i_mask[CDSGraphManager::fl_normal]))
		return;

#if RENDER!=R_R1
	if (i_mask[CDSGraphManager::fl_normal])//phase normal
#endif
		if (!RImplementation.HOM.visible(vis))
			return;

	// If we get here visual is visible or partially visible
	switch (pVisual->Type)
	{
	case MT_HIERRARHY:
	{
		// Add all children
		FHierrarhyVisual* pV = (FHierrarhyVisual*)pVisual;
		if (fcvPartial == VIS)
		{
			for (auto V : pV->children)
				add_Static(V, frustum, planes);
		}
		else
			add_leafs_Static(pV->children);
	}break;

	case MT_LOD:
	{
		FLOD* pV = (FLOD*)pVisual;
		float D;
		float ssa = CalcSSA(D, pV->vis.sphere.P, pV) * pV->lod_factor;

		if (ssa < r_ssaLOD_A)
		{
			if (ssa < r_ssaDISCARD)
				return;

			// shadow graphs never draw lods so the entry would only grow the vector
			if (!(ps_r__sun_lod_skip && i_mask[CDSGraphManager::fl_shmap]))
				RGraph.mapLOD.emplace_back(D, ssa, nullptr, pVisual, nullptr, nullptr, false);
		}

#if RENDER!=R_R1
		if (ssa > r_ssaLOD_B || i_mask[CDSGraphManager::fl_shmap])//phase shmap
#else
		if (ssa > r_ssaLOD_B)
#endif
		{
			// Add all children, perform tests
			add_leafs_Static(pV->children);
		}
	}break;

	case MT_TREE_ST:
	case MT_TREE_PM:
	default:
	{
		// General type of visual
		r_dsgraph_insert_static(pVisual);
	}return;
	}
}

void CDSGraphManager::add_Static_MultiFrustum(IRenderVisual* piVisual, const xr_vector<CFrustum>& frustums, const xr_vector<u32>& masks)
{
	add_Static_MultiFrustumImpl(piVisual, frustums, masks.data(), static_cast<u32>(masks.size()));
}

void CDSGraphManager::add_Static_MultiFrustumImpl(IRenderVisual* piVisual, const xr_vector<CFrustum>& frustums, const u32* masks, u32 maskCount)
{
	constexpr u32 FULLY_VISIBLE_MASK = u32(-1);

	dxRender_Visual* pVisual = (dxRender_Visual*)piVisual;
	if (!pVisual) return;

	Flags16& flags = piVisual->flags;
	if (!i_mask[CDSGraphManager::fl_normal] && !!flags.test(IRenderVisualFlags::eNoShadow))
		return;

	// Check visibility against all active frustums and propagate per-frustum masks.
	// Use a stack-inline buffer for the common case (<= 16 frustums) to avoid per-node heap allocations.
	vis_data& vis = pVisual->vis;
	bool anyVisible = false;
	bool hasFullyVisibleFrustum = false;
	u32 inlineChildMasks[16];
	xr_vector<u32> heapChildMasks;
	u32* childMasks = inlineChildMasks;
	if (maskCount > std::size(inlineChildMasks))
	{
		heapChildMasks.resize(maskCount, 0);
		childMasks = heapChildMasks.data();
	}
	else
	{
		std::memset(inlineChildMasks, 0, maskCount * sizeof(u32));
	}

	for (u32 i = 0; i < maskCount; ++i)
	{
		u32 planeMask = masks[i];
		if (!planeMask)
			continue;

		// Propagated from parent: this visual is fully visible in this frustum.
		if (planeMask == FULLY_VISIBLE_MASK)
		{
			anyVisible = true;
			hasFullyVisibleFrustum = true;
			childMasks[i] = FULLY_VISIBLE_MASK;
			continue;
		}

		EFC_Visible VIS = frustums[i].testSAABB(vis.sphere.P, vis.sphere.R, vis.box.data(), planeMask);
		if (VIS == fcvNone)
		{
			continue;
		}

		anyVisible = true;
		if (VIS == fcvFully)
		{
			// In original per-frustum traversal this path immediately adds leafs.
			// Preserve union semantics by marking this frustum as fully visible.
			hasFullyVisibleFrustum = true;
			childMasks[i] = FULLY_VISIBLE_MASK;
		}
		else
		{
			childMasks[i] = planeMask;
		}
	}

	if (!anyVisible)
		return;

	if (R4FullDetailRejectStatic(pVisual, i_mask[CDSGraphManager::fl_normal]))
		return;

#if RENDER!=R_R1
	if (i_mask[CDSGraphManager::fl_normal])//phase normal
#endif
		if (!RImplementation.HOM.visible(vis))
			return;

	// If we get here visual is visible in at least one frustum
	switch (pVisual->Type)
	{
	case MT_HIERRARHY:
	{
		FHierrarhyVisual* pV = (FHierrarhyVisual*)pVisual;
		if (hasFullyVisibleFrustum)
			add_leafs_Static(pV->children);
		else
		{
			for (auto V : pV->children)
				add_Static_MultiFrustumImpl(V, frustums, childMasks, maskCount);
		}
	}break;

	case MT_LOD:
	{
		FLOD* pV = (FLOD*)pVisual;
		float D;
		float ssa = CalcSSA(D, pV->vis.sphere.P, pV) * pV->lod_factor;

		if (ssa < r_ssaLOD_A)
		{
			if (ssa < r_ssaDISCARD)
				return;

			// shadow graphs never draw lods so the entry would only grow the vector
			if (!(ps_r__sun_lod_skip && i_mask[CDSGraphManager::fl_shmap]))
				RGraph.mapLOD.emplace_back(D, ssa, nullptr, pVisual, nullptr, nullptr, false);
		}

#if RENDER!=R_R1
		if (ssa > r_ssaLOD_B || i_mask[CDSGraphManager::fl_shmap])//phase shmap
#else
		if (ssa > r_ssaLOD_B)
#endif
		{
			add_leafs_Static(pV->children);
		}
	}break;

	case MT_TREE_ST:
	case MT_TREE_PM:
	default:
	{
		r_dsgraph_insert_static(pVisual);
	}return;
	}
}

void CDSGraphManager::add_leaf_Static(dxRender_Visual* pVisual)
{
	if (R4FullDetailRejectStatic(pVisual, i_mask[CDSGraphManager::fl_normal]))
		return;

#if RENDER!=R_R1
	if (i_mask[CDSGraphManager::fl_normal])//phase normal
#endif
		if (!RImplementation.HOM.visible(pVisual->vis))
			return;

	// Visual is 100% visible - simply add it
	switch (pVisual->Type)
	{
	case MT_HIERRARHY:
	{
		FHierrarhyVisual* pV = (FHierrarhyVisual*)pVisual;
		add_leafs_Static(pV->children);
	}break;

	case MT_LOD:
	{
		FLOD* pV = (FLOD*)pVisual;
		float D;
		float ssa = CalcSSA(D, pV->vis.sphere.P, pV) * pV->lod_factor;

		if (ssa < r_ssaLOD_A)
		{
			if (ssa < r_ssaDISCARD)
				break;

			// shadow graphs never draw lods so the entry would only grow the vector
			if (!(ps_r__sun_lod_skip && i_mask[CDSGraphManager::fl_shmap]))
				RGraph.mapLOD.emplace_back(D, ssa, nullptr, pVisual, nullptr, nullptr, false);
		}

#if RENDER!=R_R1
		if (ssa > r_ssaLOD_B || i_mask[CDSGraphManager::fl_shmap])//phase shmap
#else
		if (ssa > r_ssaLOD_B)
#endif
		{
			// Add all children, doesn't perform any tests
			add_leafs_Static(pV->children);
		}
	}break;

	case MT_TREE_PM:
	case MT_TREE_ST:
	default:
	{
		// General type of visual
		r_dsgraph_insert_static(pVisual);
	}break;
	}
}

void CDSGraphManager::add_leafs_Static(xr_vector<dxRender_Visual*>& children)
{
	for (dxRender_Visual* pVisual : children)
	{
		add_leaf_Static(pVisual);
	}
}

void CDSGraphManager::add_leafs_Static(xr_vector<IRenderVisual*>& children)
{
	for (IRenderVisual* pVisual : children)
	{
		dxRender_Visual* pV = (dxRender_Visual*)pVisual;
		if (!pV) continue;
		add_leaf_Static(pV);
	}
}
