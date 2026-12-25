#ifndef LAYERS_XRRENDER_LIGHT_H_INCLUDED
#define LAYERS_XRRENDER_LIGHT_H_INCLUDED

#include "../../xrcdb/ispatial.h"

//#include "../../xrEngine/xr_object.h"

#if (RENDER==R_R2) || (RENDER==R_R3) || (RENDER==R_R4) || (RENDER==R_R5)
#	include "light_package.h"
#	include "light_GI.h"
#include "../xrRender/r__dsgraph_manager.h"
#endif //(RENDER==R_R2) || (RENDER==R_R3) || (RENDER==R_R4) || (RENDER==R_R5)

extern Fvector4 ps_ssfx_volumetric;
class CObject;

class light :
	public IRender_Light
{
public:
	struct
	{
		u32 type : 4;
		u32 bStatic : 1;
		u32 bActive : 1;
		u32 bShadow : 1;
		u32 bVolumetric:1;
		u32 bHudMode: 1;
		u32 bOccq:       1;
		u32 bOrtho: 1;
	} flags;

	Fvector position, position_internal;
	Fvector direction, direction_internal;
	Fvector right, right_internal;
	float range;
	float cone;
	Fcolor color;

	CObject *ignore_object, *decor_object[6];

	vis_data hom;
	u32 frame_render;
	light* m_parent;
	u8 m_moving_frames;

	int omnipart_num;
	int sss_id;
	int sss_refresh;
    int sss_remove_latency;
	s8 sss_priority;
	bool sss_is_playerlight;
    xr_delegate<void(light*)> sss_on_light_destroy;

	light* omipart_parent;
	float distance;
	float distance_lpos;

#if RENDER!=R_R1 && !XRCPU_PIPE_EXPORTS
	FixedSet<IRender_Sector*> m_sectors;
#endif	//	RENDER!=R_R1

	float m_volumetric_quality;
	float m_volumetric_intensity;
	float m_volumetric_distance;

#ifndef XRCPU_PIPE_EXPORTS
#ifndef _EDITOR
	CDSGraphManager GMLight = CDSGraphManager(u32(0),
#if RENDER==R_R1
		u32(STYPE_RENDERABLE),
#else
		u32(STYPE_RENDERABLE + STYPE_RENDERABLESHADOW),
#endif
		{ true,false,false,false,true,false,false });
#endif
#endif

	float virtual_size;
	float m_spatial_range = 0.f;	// last range written to SpatialComponent->spatial.sphere.R

#if (RENDER==R_R2) || (RENDER==R_R3) || (RENDER==R_R4) || (RENDER==R_R5)
	float			falloff;			// precalc to make light equal to zero at light range
	float	        attenuation0;		// Constant attenuation		
	float	        attenuation1;		// Linear attenuation		
	float	        attenuation2;		// Quadratic attenuation	

	light*						omnipart	[6]	;
	xr_vector<light_indirect>	indirect		;
	u32							indirect_photons;

	ref_shader		s_spot;
	ref_shader		s_point;
	ref_shader		s_volumetric;

#if (RENDER==R_R3) || (RENDER==R_R4) || (RENDER==R_R5)
	ref_shader		s_spot_msaa[8];
	ref_shader		s_point_msaa[8];
	ref_shader		s_volumetric_msaa[8];
#endif	//	(RENDER==R_R3) || (RENDER==R_R4) || (RENDER==R_R5)

	u32				m_xform_frame, m_parent_p_frame, m_parent_u_frame;
	Fmatrix			m_xform;

	// Per-frame frozen snapshot captured in ExtractFrame() (sync window) so the decoupled
	// Render Thread never races with Main Thread FrameMove() mutating live light fields.
	struct _rt_snap
	{
		Fvector position;
		Fvector direction;
		Fvector right;
		float range;
		float cone;
		Fcolor color;
		Fmatrix m_xform;
		Fmatrix s_view;
		Fmatrix s_project;
		Fmatrix s_combine;
		Fsphere sphere;
		float distance;
		bool active;
		u32 frame;
	} rt_snap{};

	IC void capture_rt_snapshot(u32 frame)
	{
		rt_snap.position = position;
		rt_snap.direction = direction;
		rt_snap.right = right;
		rt_snap.range = range;
		rt_snap.cone = cone;
		rt_snap.color = color;
		rt_snap.m_xform = m_xform;
		if (flags.type == SPOT || flags.type == OMNIPART)
		{
			rt_snap.s_view = X.S.view;
			rt_snap.s_project = X.S.project;
			rt_snap.s_combine = X.S.combine;
		}
		if (SpatialComponent)
			rt_snap.sphere = SpatialComponent->spatial.sphere;
		else
			rt_snap.sphere.set(position, range);
		rt_snap.distance = distance;
		rt_snap.active = !!flags.bActive;
		rt_snap.frame = frame;
	}

	IC bool use_rt_snap() const { return CRenderThread::IsOnRenderThread() && rt_snap.frame == Device.m_rt_view.dwFrame; }
	IC const Fvector& rt_position() const { return use_rt_snap() ? rt_snap.position : position; }
	IC const Fvector& rt_direction() const { return use_rt_snap() ? rt_snap.direction : direction; }
	IC const Fvector& rt_right() const { return use_rt_snap() ? rt_snap.right : right; }
	IC float rt_range() const { return use_rt_snap() ? rt_snap.range : range; }
	IC float rt_cone() const { return use_rt_snap() ? rt_snap.cone : cone; }
	IC const Fcolor& rt_color() const { return use_rt_snap() ? rt_snap.color : color; }
	IC const Fmatrix& rt_xform() const { return use_rt_snap() ? rt_snap.m_xform : m_xform; }
	IC const Fmatrix& rt_s_view() const { return use_rt_snap() ? rt_snap.s_view : X.S.view; }
	IC const Fmatrix& rt_s_project() const { return use_rt_snap() ? rt_snap.s_project : X.S.project; }
	IC const Fmatrix& rt_s_combine() const { return use_rt_snap() ? rt_snap.s_combine : X.S.combine; }
	IC const Fsphere& rt_sphere() const { return use_rt_snap() ? rt_snap.sphere : SpatialComponent->spatial.sphere; }
	IC float rt_distance() const { return use_rt_snap() ? rt_snap.distance : distance; }
	IC bool rt_active() const { return use_rt_snap() ? rt_snap.active : !!flags.bActive; }

#if (RENDER == R_R4) || (RENDER == R_R5)
	// Persistent GPU static shadow depth cache slot (lights_render.cpp / r5_R_render.cpp);
	// swaying trees and dynamic casters are overlaid over the blitted static depth every frame.
	struct _smap_cache
	{
		u16			cell = 0;
		u8			cells = 0;
		u16			x = 0, y = 0;
		bool		valid = false;
		bool		static_casters = false;
		bool		has_trees = false;
		bool		uncacheable = false;
		u32			size = 0;
		u32			used_frame = 0;
		float		camera_distance = 0.f;
		Fmatrix		combine = Fidentity;
	}				smap_cache;
#endif

	struct _vis		{
		u32			frame2test;		// frame the test is sheduled to
		u32			queryframe;		// frame queries are issued on
		u32			query_id;		// ID of occlusion query
		u32			query_order;	// order of occlusion query
		u32			query_epoch = 0;// HWOCC epoch when r4_queries handles were issued
		ID3DQuery*	Q;
		xr_vector<std::pair<u32, R_occlusion::occq_try_result>> r4_queries;
		float		visible_frags;
		float		accumulating_frags;
		bool		visible;		// visible/invisible
		bool		pending;		// test is still pending
		u16			smap_ID;
		float		distance;
	}				vis;

	union			_xform	{
		struct		_D		{
			Fmatrix						combine	;
			s32							minX,maxX	;
			s32							minY,maxY	;
			BOOL						transluent	;
		}	D;
		struct		_P		{
			Fmatrix						world		;
			Fmatrix						view		;
			Fmatrix						project		;
			Fmatrix						combine		;
		}	P;
		struct		_S		{
			Fmatrix						view		;
			Fmatrix						project		;
			Fmatrix						combine		;
			u32							size		;
			u32							posX		;
			u32							posY		;
			BOOL						transluent	;
			CFrustum					frustum;
		}	S;
	}	X;
#endif	//	(RENDER==R_R2) || (RENDER==R_R3) || (RENDER==R_R4)

public:
	virtual void set_type(LT type) { flags.type = type; m_spatial_range = 0.f; }
	virtual LT get_type() { return (LT)flags.type; }
	virtual void set_active(bool b);
	virtual bool get_active() { return flags.bActive; }

#if RENDER!=R_R1 && !XRCPU_PIPE_EXPORTS
	void get_sectors();
	bool has_light_visible_from_sectors(CDSGraphManager& DM);
	bool has_outdoor_light();
	xrCriticalSection sectors_lc;
#endif	//	RENDER!=R_R1
	virtual void set_ortho(bool b)
	{
		flags.bOrtho = b;
	}
	virtual bool get_ortho() { return flags.bOrtho; }


	virtual void set_shadow(bool b);
	virtual void set_volumetric(bool b)
	{
		if (ps_ssfx_volumetric.x > 0)
			b = true;

		flags.bVolumetric = b;
	}

	virtual void set_volumetric_quality(float fValue) { m_volumetric_quality = fValue; }
	virtual void set_volumetric_intensity(float fValue) { m_volumetric_intensity = ps_ssfx_volumetric.y; }
	virtual void set_volumetric_distance(float fValue) { m_volumetric_distance = 1.0f; }

	virtual void set_position(const Fvector& P, const float eps = EPS);
	virtual const Fvector& get_position() const { return position_internal; }
	virtual void set_rotation(const Fvector& D, const Fvector& R, const float eps = EPS);
	virtual const Fvector& get_rotation() const { return direction_internal; }
	virtual const Fvector& get_right() const { return right_internal; }
	virtual void set_cone(float angle);
	virtual const float& get_cone() const { return cone; }
	virtual void set_range(float R);

	virtual void set_virtual_size(float R)
	{ 
		virtual_size = R; 
	};

	virtual void set_color(const Fcolor& C) { color.set(C); }
	virtual void set_color(float r, float g, float b) { color.set(r, g, b, 1); }
	virtual void set_texture(LPCSTR name);
	virtual void set_hud_mode(bool b);
	virtual bool get_hud_mode() { return flags.bHudMode; };

	virtual void set_occq_mode(bool b) { flags.bOccq = b; }
	virtual bool get_occq_mode() { return flags.bOccq; }

	virtual void set_ignore_object(CObject* O) { ignore_object = O; };
	virtual CObject* get_ignore_object() { return ignore_object; };

	virtual void set_decor_object(CObject* O, int index = 0) { decor_object[index] = O; };
	virtual CObject* get_decor_object(int index = 0) { return decor_object[index]; };

	virtual void set_is_playerlight(bool b) { sss_is_playerlight = b; };
	virtual bool get_is_playerlight() { return sss_is_playerlight; };

	virtual void spatial_move();
	virtual Fvector spatial_sector_point();

	virtual IRender_Light* dcast_Light() { return this; }

	virtual vis_data& get_homdata();
#if (RENDER==R_R2) || (RENDER==R_R3) || (RENDER==R_R4) || (RENDER==R_R5)
	void			gi_generate				();
	void			xform_calc				();
	void			vis_prepare				();
	void			vis_update				();
	void			export_					();
	void			set_attenuation_params	(float a0, float a1, float a2, float fo);
	void			optimize_smap_size		();
#endif // (RENDER==R_R2) || (RENDER==R_R3) || (RENDER==R_R4) || (RENDER==R_R5)

	float get_LOD();

	light();
	virtual ~light();
	virtual void destroy(bool deffered = true);
};

#endif // #define LAYERS_XRRENDER_LIGHT_H_INCLUDED
