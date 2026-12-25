#include "stdafx.h"
#include "player_hud_legs.h"
#include "player_hud.h"
#include "actor.h"
#include "inventory_item.h"
#include "Inventory.h"
#include "../Include/xrRender/Kinematics.h"
#include "../Include/xrRender/KinematicsAnimated.h"
#include "../xrEngine/FDemoRecord.h"
#include "../xrEngine/CameraBase.h"
#include "ai_space.h"
#include "script_engine.h"

BOOL g_legs_enabled = FALSE;
float legs_fwd_offset = -0.5f;
BOOL legs_attach_to_camera = TRUE;
extern int showActorBody;
extern xr_unordered_set<CDemoRecord*> pDemoRecords;

void player_legs_controller::destroy()
{
    for (IKinematics** model : { &m_model, &m_shadow_model })
    {
        if (!*model)
            continue;

        if (IRenderVisual* v = (*model)->dcast_RenderVisual())
            ::Render->model_Delete(v);

        *model = nullptr;
    }

    m_visual_name = "";
    m_last_outfit_sect = "";
    m_last_actor_visual = "";
    m_last_model = "";
}

bool player_legs_controller::resolve_config(CActor* actor, shared_str& sect, shared_str& model)
{
    PIItem outfit = actor->inventory().ItemFromSlot(OUTFIT_SLOT);
    shared_str current_outfit = outfit
        ? outfit->object().cNameSect()
        : shared_str("actor");
    shared_str current_actor_visual = actor->cNameVisual();

    if (m_last_outfit_sect == current_outfit && m_last_actor_visual == current_actor_visual)
    {
        sect = m_last_outfit_sect;
        model = m_last_model;
        return m_last_model.size() != 0;
    }

    m_last_outfit_sect = current_outfit;
    m_last_actor_visual = current_actor_visual;

    if (outfit)
    {
        if (pSettings->line_exist(m_last_outfit_sect, "legs_visual"))
        {
            sect = m_last_outfit_sect;
            m_last_model = pSettings->r_string(m_last_outfit_sect, "legs_visual");
            model = m_last_model;
            return true;
        }
    }

    // Prefer the actor's live visual so dynamically swapped visuals (scripts/outfits/disguises) always match.
    if (current_actor_visual.size() > 0)
    {
        sect = m_last_outfit_sect;
        m_last_model = current_actor_visual;
        model = m_last_model;
        return true;
    }

    if (outfit)
    {
        if (pSettings->line_exist(m_last_outfit_sect, "actor_visual"))
        {
            sect = m_last_outfit_sect;
            m_last_model = pSettings->r_string(m_last_outfit_sect, "actor_visual");
            model = m_last_model;
            return true;
        }

        warn_once("outfit [%s] has no legs_visual or actor_visual, fallback to default", m_last_outfit_sect.c_str());
    }

    // default
    if (pSettings->line_exist("actor", "legs_visual"))
    {
        sect = m_last_outfit_sect;
        m_last_model = pSettings->r_string("actor", "legs_visual");
        model = m_last_model;
        return true;
    }

    if (pSettings->line_exist(m_last_outfit_sect, "visual"))
    {
        sect = m_last_outfit_sect;
        m_last_model = pSettings->r_string(m_last_outfit_sect, "visual");
        model = m_last_model;
        return true;
    }

    warn_once("actor has no legs_visual or visual");

    return false;
}

void player_legs_controller::warn_once(const char* fmt, ...)
{
    string512 buf;
    va_list args;
    va_start(args, fmt);
    vsprintf_s(buf, sizeof(buf), fmt, args);
    va_end(args);

    xr_string s = make_string("! [player_legs] %s", buf).c_str();
    static xr_unordered_flat_set<xr_string> warnings;
    if (warnings.find(s) == warnings.end())
    {
        warnings.insert(s);
        Msg(s.c_str());
    }
}

bool player_legs_controller::ensure_model(const shared_str& sect, const shared_str& model)
{
    if (m_model && m_visual_name == model)
        return true;

    destroy();

    // Main pass uses a dedicated legs-only visual with upper-body bones hidden.
    // The shadow pass renders actor->Visual() directly at m_legs_transform so full-body shadows
    // always use the actor's live animated + IK-solved skeleton with zero hidden-bone interference.
    IRenderVisual* raw = ::Render->model_Create(model.c_str());
    if (!raw)
    {
        destroy();
        warn_once("failed to create model [%s]", model.c_str());
        return false;
    }

    IKinematics* K = smart_cast<IKinematics*>(raw);
    if (!K)
    {
        ::Render->model_Delete(raw);
        destroy();
        warn_once("model [%s] is not a skeleton", model.c_str());
        return false;
    }

    m_model = K;
    m_visual_name = model;

    static LPCSTR bonesToHide[] = { "bip01_neck", "bip01_l_upperarm", "bip01_r_upperarm" };
    for (const auto& bone : bonesToHide)
    {
        u16 bone_id = m_model->LL_BoneID(bone);
        if (bone_id != BI_NONE)
            m_model->LL_SetBoneVisible(bone_id, false, true);
    }

    if (pSettings->line_exist(sect, "legs_fwd_offset"))
        m_fwd_offset = pSettings->r_float(sect, "legs_fwd_offset");
    else
        m_fwd_offset = std::nullopt;

    ::luabind::functor<void> funct;
    if (ai().script_engine().functor("_G.player_legs_controller__OnCreateLegs", funct))
        funct(sect.c_str());

    return true;
}

// TODO : clean up later
float legs_spine_offset_y = 0.1f;
void player_legs_controller::copy_bones_from_actor(CActor* actor)
{
    if (!actor || !m_model || !actor->Visual())
        return;

    IKinematics* actor_K = actor->Visual()->dcast_PKinematics();
    if (!actor_K)
        return;

    actor_K->CalculateBones(TRUE);

    // Legs only for the main pass
    m_model->CopyBonesFrom(actor_K);

    // Offset spine & descendants vertically WITHOUT calling Bone_Calculate (m_model has no playing
    // animations, so Bone_Calculate would overwrite the copied animation with raw bind pose!).
    if (!fis_zero(legs_spine_offset_y))
    {
        if (u16 spine_id = m_model->LL_BoneID("bip01_spine"); spine_id != BI_NONE)
        {
            std::function<void(u16)> shift_spine = [&](u16 bid)
            {
                CBoneData& bd = m_model->LL_GetData(bid);
                CBoneInstance& bi = m_model->LL_GetBoneInstance(bid);
                bi.mTransformHidden.c.y += legs_spine_offset_y;
                bi.mTransform.c.y += legs_spine_offset_y;
                bi.mRenderTransform.mul_43(bi.mTransform, bd.m2b_transform);
                for (CBoneData* child : bd.children)
                    shift_spine(child->GetSelfID());
            };
            shift_spine(spine_id);
        }
    }

    static LPCSTR bonesToHide[] = { "bip01_neck", "bip01_l_upperarm", "bip01_r_upperarm" };
    for (const auto& bone : bonesToHide)
    {
        u16 bone_id = m_model->LL_BoneID(bone);
        if (bone_id != BI_NONE && m_model->LL_GetBoneVisible(bone_id))
            m_model->LL_SetBoneVisible(bone_id, false, true);
    }
}

void player_legs_controller::update(CActor* actor, bool isShadowPass)
{
    if (!actor)
    {
        destroy();
        return;
    }

    actor->XFORMShadow.set(actor->XFORM());

    if (!g_legs_enabled || showActorBody != 0)
    {
        destroy();
        return;
    }

    if (actor->Holder() != nullptr)
    {
        destroy();
        return;
    }

    shared_str sect;
    shared_str model;
    if (!resolve_config(actor, sect, model))
    {
        destroy();
        return;
    }

    if (!ensure_model(sect, model))
        return;

    // Bones are set up once per frame, outside of the shadow pass
    if (!isShadowPass)
        copy_bones_from_actor(actor);

    m_legs_transform.set(actor->XFORM());
    if (legs_attach_to_camera && pDemoRecords.empty())
        m_legs_transform.c.set(Device.vCameraPosition.x, m_legs_transform.c.y, Device.vCameraPosition.z);

    Fvector fwd = m_legs_transform.k;
    fwd.y = 0.f;
    fwd.normalize_safe();

    float offset = m_fwd_offset.has_value() ? m_fwd_offset.value() : legs_fwd_offset;
    m_legs_transform.c.mad(fwd, offset);

    // Move actor's XFORM for correct shadow placement
    actor->XFORMShadow.translate_over(m_legs_transform.c);
}

void player_legs_controller::render(IDSGraphManager* DM, bool isShadowPass)
{
    CActor* actor = Actor();
    if (!actor)
        return;

    u32 move_state = actor->MovingState();
    if (move_state & mcClimb)
        return;

    IRenderVisual* visual = isShadowPass
        ? actor->Visual()
        : (m_model ? m_model->dcast_RenderVisual() : nullptr);
    if (!visual)
        return;

    DM->add_Dynamic(visual, &m_legs_transform);
}
