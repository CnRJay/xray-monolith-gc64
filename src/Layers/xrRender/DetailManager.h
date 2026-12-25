// DetailManager.h: interface for the CDetailManager class.
//
//////////////////////////////////////////////////////////////////////

#ifndef DetailManagerH
#define DetailManagerH
#pragma once

#include "../../xrCore/xrpool.h"
#include "../../xrCDB/Frustum.h"
#include "detailformat.h"
#include "detailmodel.h"
#include "light.h"

#ifdef _EDITOR
//.	#include	"ESceneClassList.h"
	const int	dm_max_decompress	= 14;
	class CCustomObject;
	typedef u32	ObjClassID;

    typedef xr_list<CCustomObject*> 		ObjectList;
    typedef ObjectList::iterator 			ObjectIt;
    typedef xr_map<ObjClassID,ObjectList> 	ObjectMap;
    typedef ObjectMap::iterator 			ObjectPairIt;

#else
const int dm_max_decompress = 7;
#endif
//const int		dm_size				= 24;								//!
const int dm_cache1_count = 4; // 
//const int 		dm_cache1_line		= dm_size*2/dm_cache1_count;		//! dm_size*2 must be div dm_cache1_count
const int dm_max_objects = 16383; // v4 14-bit id range (0x3FFF reserved for empty)
const int dm_obj_in_slot = 4;
//const int		dm_cache_line		= dm_size+1+dm_size;
//const int		dm_cache_size		= dm_cache_line*dm_cache_line;
//const float		dm_fade				= float(2*dm_size)-.5f;
const float dm_slot_size = DETAIL_SLOT_SIZE;


//AVO: detail radius
#include "../../build_config_defines.h"
#ifdef DETAIL_RADIUS
const u32 dm_max_cache_size = 62001 * 2; // assuming max dm_size = 124
extern u32 dm_size;
extern u32 dm_cache1_line;
extern u32 dm_cache_line;
extern u32 dm_cache_size;
extern float dm_fade;
extern u32 dm_current_size; //				= iFloor((float)ps_r__detail_radius/4)*2;				//!
extern u32 dm_current_cache1_line;
//		= dm_current_size*2/dm_cache1_count;		//! dm_current_size*2 must be div dm_cache1_count
extern u32 dm_current_cache_line; //		= dm_current_size+1+dm_current_size;
extern u32 dm_current_cache_size; //		= dm_current_cache_line*dm_current_cache_line;
extern float dm_current_fade; //				= float(2*dm_current_size)-.5f;
extern float ps_current_detail_density;
extern float ps_current_detail_height;
#else
const int		dm_size = 24;								//!
const int 		dm_cache1_line = dm_size * 2 / dm_cache1_count;		//! dm_size*2 must be div dm_cache1_count
const int		dm_cache_line = dm_size + 1 + dm_size;
const int		dm_cache_size = dm_cache_line * dm_cache_line;
const float		dm_fade = float(2 * dm_size) - .5f;
#endif


class ECORE_API CDetailManager
{
public:

	float fade_distance = 99999;
	Fvector light_position;

	void details_clear();

#if defined(USE_DX11) || defined(USE_DX12)
#pragma pack(push, 1)
	struct InstanceHW
	{
		float px, py, pz; // world position
		s16 q[3];         // rotation, smallest three
		u16 qidx;         // dropped rotation component
		u16 nx, ny;       // terrain normal, octahedral
		u16 alpha;        // unorm
		u8 c_sun;         // unorm
		u8 c_hemi;        // unorm
		float scale;      // uniform draw scale
	};
#pragma pack(pop)
	static_assert(sizeof(InstanceHW) == 32, "InstanceHW must be 32 bytes");

	static ICF u16 dm_unorm16(float v) { return u16(iFloor(clampr(v, 0.f, 1.f) * 65535.f + .5f)); }
	static ICF u8 dm_unorm8(float v) { return u8(iFloor(clampr(v, 0.f, 1.f) * 255.f + .5f)); }

	static ICF void dm_oct_encode(const Fvector& n, u16& ox, u16& oy)
	{
		const float inv = 1.f / (_abs(n.x) + _abs(n.y) + _abs(n.z));
		float px = n.x * inv;
		float py = n.y * inv;
		if (n.z <= 0.f)
		{
			const float fx = 1.f - _abs(py);
			const float fy = 1.f - _abs(px);
			px = px >= 0.f ? fx : -fx;
			py = py >= 0.f ? fy : -fy;
		}
		ox = dm_unorm16(px * .5f + .5f);
		oy = dm_unorm16(py * .5f + .5f);
	}

	static ICF void dm_quat_encode(const Fmatrix& M, s16* qs, u16& qidx)
	{
		float t, q[4];
		if (M._33 < 0.f)
		{
			if (M._11 > M._22)
			{
				t = 1.f + M._11 - M._22 - M._33;
				q[0] = t; q[1] = M._12 + M._21; q[2] = M._31 + M._13; q[3] = M._23 - M._32;
			}
			else
			{
				t = 1.f - M._11 + M._22 - M._33;
				q[0] = M._12 + M._21; q[1] = t; q[2] = M._23 + M._32; q[3] = M._31 - M._13;
			}
		}
		else
		{
			if (M._11 < -M._22)
			{
				t = 1.f - M._11 - M._22 + M._33;
				q[0] = M._31 + M._13; q[1] = M._23 + M._32; q[2] = t; q[3] = M._12 - M._21;
			}
			else
			{
				t = 1.f + M._11 + M._22 + M._33;
				q[0] = M._23 - M._32; q[1] = M._31 - M._13; q[2] = M._12 - M._21; q[3] = t;
			}
		}

		const float mag = _sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
		const float inv = mag > 0.f ? 1.f / mag : 0.f;

		u32 idx = 0;
		float best = _abs(q[0]);
		for (u32 c = 1; c < 4; c++)
		{
			const float a = _abs(q[c]);
			if (a > best) { best = a; idx = c; }
		}

		const float enc = (q[idx] < 0.f ? -inv : inv) * 46340.95f;
		u32 w = 0;
		for (u32 c = 0; c < 4; c++)
		{
			if (c == idx) continue;
			qs[w++] = s16(clampr(iFloor(q[c] * enc + .5f), -32767, 32767));
		}
		qidx = u16(idx);
	}
#endif

	struct SlotItem
	{
		// один кустик
		float scale;
		Fmatrix mRotY;
		float scale_calculated; // draw scale for this frame, mRotY stays unscaled
		u32 vis_ID; // индекс в visibility списке он же тип [не качается, качается1, качается2]
		float c_hemi;
		float c_sun;
		float distance;
		Fvector position;
		float radius; // slot sphere radius, position holds the same sphere's centre
		Fvector normal;
		float alpha;
		float alpha_target;
#if defined(USE_DX11) || defined(USE_DX12)
		InstanceHW hw_packed; // pre-packed static grass instance (pos/quat/oct-normal/sun/hemi); only alpha/scale update dynamically
#endif
#if RENDER==R_R1
		Fvector c_rgb;
#endif
	};

	DEFINE_VECTOR(SlotItem*, SlotItemVec, SlotItemVecIt);

	struct SlotPart
	{
		// 
		u32 id; // ID модельки
		SlotItemVec items; // список кустиков
		SlotItemVec r_items[3]; // список кустиков for render
	};

	enum SlotType
	{
		stReady = 0,
		// Ready to use
		stPending,
		// Pending for decompression

		stFORCEDWORD = 0xffffffff
	};

	struct Slot
	{
		// распакованый слот размером DETAIL_SLOT_SIZE
		struct
		{
			u32 empty :1;
			u32 type :1;
			u32 frame :30;
		};

		int sx, sz; // координаты слота X x Y
		vis_data vis; // 
		SlotPart G[dm_obj_in_slot]; // 
		bool hidden;
#if defined(USE_DX11) || defined(USE_DX12)
		xr_vector<u32> gpu_blocks;              // resident GPU pool block IDs (64 instances/block)
		xr_vector<u16> gpu_block_cnt;           // valid instance count per block (1..64)
		u16 gpu_part_counts[dm_obj_in_slot][3]; // [sp_id][baseVisId] counts for O(1) CPU bucket sizing
		float gpu_part_min_scale[dm_obj_in_slot]; // exact min uploaded item.scale per slot part
		float gpu_part_max_scale[dm_obj_in_slot]; // exact max uploaded item.scale per slot part
		float gpu_spawn_alpha;                  // smooth 0..1 fade-in alpha for streamed/revealed slots
#endif

		Slot()
		{
			frame = 0;
			empty = 1;
			type = stReady;
			sx = sz = 0;
			vis.clear();
			hidden = false;
#if defined(USE_DX11) || defined(USE_DX12)
			ZeroMemory(gpu_part_counts, sizeof(gpu_part_counts));
			ZeroMemory(gpu_part_min_scale, sizeof(gpu_part_min_scale));
			ZeroMemory(gpu_part_max_scale, sizeof(gpu_part_max_scale));
			gpu_spawn_alpha = 0.f;
#endif
		}
	};

	struct CacheSlot1
	{
		u32 empty;
		vis_data vis;
		Slot** slots[dm_cache1_count * dm_cache1_count];

		CacheSlot1()
		{
			empty = 1;
			vis.clear();
		}
	};

	typedef xr_vector<xr_vector<SlotItemVec*>> vis_list;
	typedef xr_vector<CDetail*> DetailVec; // dynamic; 14-bit id range enforced at Load()
	typedef DetailVec::iterator DetailIt;
	typedef poolSS<SlotItem, 4096> PSS;
public:
	int dither [16][16];
public:
	// swing values
	struct SSwingValue
	{
		float rot1;
		float rot2;
		float amp1;
		float amp2;
		float speed;
		void lerp(const SSwingValue& v1, const SSwingValue& v2, float factor);
	};

	SSwingValue swing_desc[2];
	SSwingValue swing_current;
	float m_time_rot_1;
	float m_time_rot_2;
	float m_time_pos;
	float m_global_time_old;
public:
	IReader* dtFS;
	DetailHeader dtH;
	DetailSlot* dtSlots; // note: pointer into VFS
	DetailSlot DS_empty;

public:
	DetailVec objects;
	vis_list m_visibles [3]; // 0=still, 1=Wave1, 2=Wave2

#ifndef _EDITOR
	xrXRC xrc;
#endif
	//AVO: detail draw raius
	//CacheSlot1 					cache_level1[dm_cache1_line][dm_cache1_line];
	//Slot*							cache		[dm_cache_line][dm_cache_line];	// grid-cache itself
	//svector<Slot*,dm_cache_size>	cache_task;									// non-unpacked slots
	//Slot							cache_pool	[dm_cache_size];				// just memory for slots

#ifdef DETAIL_RADIUS
	CacheSlot1** cache_level1;
	Slot*** cache; // grid-cache itself
	svector<Slot*, dm_max_cache_size> cache_task; // non-unpacked slots
	Slot* cache_pool; // just memory for slots
#else
    CacheSlot1 						cache_level1[dm_cache1_line][dm_cache1_line];
    Slot*							cache[dm_cache_line][dm_cache_line];	// grid-cache itself
    svector<Slot*, dm_cache_size>	cache_task;									// non-unpacked slots
    Slot							cache_pool[dm_cache_size];				// just memory for slots*/
#endif

	int cache_cx;
	int cache_cz;

	PSS poolSI; // pool из которого выделяются SlotItem
	xrCriticalSection m_poolSI_lock;

	struct DetailVisEntry
	{
		u16 vis_id;
		u16 obj_id;
		SlotItemVec* items;
	};
	xr_vector<xr_vector<DetailVisEntry>> m_row_visibles;

	void UpdateVisibleM();
	void UpdateVisibleS();
public:
#ifdef _EDITOR
	virtual ObjectList* 			GetSnapList		()=0;
#endif

	IC bool UseVS() { return HW.Caps.geometry_major >= 1; }

	// Software processor
	ref_geom soft_Geom;
	void soft_Load();
	void soft_Unload();
	void soft_Render();

	// Hardware processor
	ref_geom hw_Geom;
	u32 hw_BatchSize;
	ID3DVertexBuffer* hw_VB;
	ID3DIndexBuffer* hw_IB;
#if defined(USE_DX11) || defined(USE_DX12)
	// one instance record is f32 position and scale, a packed rotation quaternion and octahedral
	// terrain normal, then unorm alpha, sun and hemi
	enum { hw_InstanceStride = 32 };
#ifdef USE_DX11
	ID3DBuffer* hw_instanceVB;
	ID3DShaderResourceView* hw_instanceSRV;
#endif
#ifdef USE_DX12
	void* hw_instanceBuf_dx12; // owns xrDX12::CDx12NativeBuffer* for 32-byte InstanceHW records
#endif
	// per var_id per object ranges into the instance buffer, indexed vid * objects.size() + O
	xr_vector<u32> hw_inst_base;
	xr_vector<u32> hw_inst_count;
	// optional auto-simplified LOD1 index range appended to hw_IB (shares LOD0 vertices in hw_VB)
	struct DetailLod1
	{
		u32 startIndex = 0;
		u32 indexCount = 0;
		float distSq = 0.f;
	};
	xr_vector<DetailLod1> hw_obj_lod1;
	xr_vector<u8> hw_obj_smap_ok; // 1 if E[2] passes all decode dt_instance_base with hw_InstanceStride

	// GPU-resident 64-instance block pool (eliminates per-frame hw_Fill_Instances PCIe uploads)
	enum { kResidentBlockSize = 64, kMaxResidentBlocks = 32768 };
	struct SResidentBlockUpload
	{
		u32 poolBlockId = 0;
		u32 count = 0;
		InstanceHW instances[kResidentBlockSize];
		u32 meta[kResidentBlockSize]; // bits 0..13: objId, bits 14..15: baseVisId, bits 16..31: itemIndex
	};
	struct SResidentRetiredBlock
	{
		u32 poolBlockId = 0;
		u32 retireFrame = 0;
	};
	struct SResidentActiveBlock
	{
		u32   poolBlockId;
		u32   count;
		u32   slotHash;
		float slotDistSq;
		float spawnAlpha;
		float ssaScale;
		float keepP;
		float alphaInv;
	};
	static_assert(sizeof(SResidentActiveBlock) == 32, "SResidentActiveBlock must be 32 bytes");

	xrCriticalSection m_gpu_pool_lock;
	u32 m_gpu_pool_block_next = 0;
	bool m_gpu_pool_overflow_logged = false;
	bool m_gpu_pool_reset_pending = false;
	xr_vector<u32> m_gpu_free_blocks;
	xr_vector<SResidentRetiredBlock> m_gpu_retired_blocks;
	xr_vector<SResidentBlockUpload> m_gpu_pending_uploads;

	// Per-frame resident slot snapshot built by UpdateVisibleM() and consumed by hw_Render()
	xr_vector<xr_vector<SResidentActiveBlock>> m_row_active_blocks;
	xr_vector<xr_vector<u32>> m_row_bucket_counts;
	xr_vector<SResidentActiveBlock> m_res_active_blocks;
	xr_vector<u32> m_res_bucket_max_counts;
	xr_vector<float> m_res_obj_radii;
	bool m_gpu_resident_enabled = false;
	bool m_res_snapshot_valid = false;
	bool m_res_frame_active = false;
	bool m_gpu_cull_frame_active = false;
	bool m_res_no_scale = false;
	float m_res_ssa_discard = 0.f;
	float m_res_ssa_cheap = 0.f;
	float m_res_fade_start_ssa = 0.f;
	float m_res_ssa_discard_exp = 1.f;

	void gpu_SyncResidentMode();
	void gpu_PoolReset();
	void gpu_SlotFreeBlocks(Slot& S);
	void gpu_SlotUploadDecompressed(Slot& S);
	void gpu_PoolRetireUpTo(u32 completedFrame);

	u32 hw_frame_filled;
	u32 hw_instance_cap;
	bool hw_instancing; // latched from r__detail_instancing at level load
	bool hw_overflow_logged;
	void hw_Fill_Instances();
	enum { hw_probe_ok = 0, hw_probe_no_decode, hw_probe_bad_record };
	u32 hw_Probe_Instance_Shaders();

	// one slot sphere per visible slot behind the instance ranges, filled in the same walk order
	struct SlotSphere
	{
		Fvector center;
		float radius;
		u32 inst_first; // absolute index of this slot's first packed instance
		u32 inst_count; // instances this slot packed, zero is legal and keeps runs contiguous
	};
	xr_vector<SlotSphere> hw_run_slots;
	// where each var_id and object range sits in hw_run_slots, indexed like hw_inst_base
	xr_vector<u32> hw_run_base;
	xr_vector<u32> hw_run_count;
	// cascade frustum the grass draw measures against, null everywhere else
	const CFrustum* hw_run_frustum;
	// which bracket armed the frustum, the walk reads its own cvar and exclusions from this
	enum { hw_run_site_none = 0, hw_run_site_sun, hw_run_site_svp };
	u32 hw_run_site;
	CFrustum hw_run_frustum_own; // built by the matrix form of Begin, hw_run_frustum points at it
	u32 hw_run_cascade;
	u32 hw_run_tested;
	u32 hw_run_kept;
	u32 hw_run_runs;
	u32 hw_run_max;
	u32 hw_run_dropped; // instances the emitter left unsubmitted
	u32 hw_run_draws;   // sub range draws the emitter issued
	void hw_Run_Begin(const CFrustum* F, u32 cascade);
	void hw_Run_Begin_Scope(Fmatrix& full_xform);
	void hw_Run_End();
#endif
	ref_constant hwc_consts;
	ref_constant hwc_wave;
	ref_constant hwc_wind;
	ref_constant hwc_array;
	ref_constant hwc_s_consts;
	ref_constant hwc_s_xform;
	ref_constant hwc_s_array;
	void hw_Load();
	void hw_Load_Geom();
	void hw_Load_Shaders();
	void hw_Unload();
	void hw_Render(light* L = nullptr);
#if defined(USE_DX10) || defined(USE_DX11) || defined(USE_DX12)
	void hw_Render_dump(const Fvector4 &consts, const Fvector4 &wave, const Fvector4 &wind, const Fvector4& prev_wave, const Fvector4& prev_wind, u32 var_id, u32 lod_id, light* L = nullptr);
#else	//	USE_DX10
	void hw_Render_dump(ref_constant array, u32 var_id, u32 lod_id, u32 c_base, light* L = nullptr);
#endif	//	USE_DX10

public:
	// get unpacked slot
	DetailSlot& QueryDB(int sx, int sz);

	void cache_Initialize();
	void cache_Update(int sx, int sz, Fvector& view, int limit);
	void cache_Task(int gx, int gz, Slot* D);
	Slot* cache_Query(int sx, int sz);
	void cache_Decompress(Slot* D);
#ifndef _EDITOR
	void cache_Decompress(Slot* D, xrXRC& collider, bool lock_pool);
#endif
	BOOL cache_Validate();
	// cache grid to world
	int cg2w_X(int x) { return cache_cx - dm_size + x; }
	int cg2w_Z(int z) { return cache_cz - dm_size + (dm_cache_line - 1 - z); }
	// world to cache grid 
	int w2cg_X(int x) { return x - cache_cx + dm_size; }
	int w2cg_Z(int z) { return cache_cz - dm_size + (dm_cache_line - 1 - z); }

	void Load();
	void Unload();
	void Render();

	/// MT stuff
	u32 m_frame_calc;
	xr_atomic_u32 m_frame_rendered;
	xrCriticalSection m_mt_calc_guard;
	u32 m_mt_calc_registration_tid; // thread that queued MT_CALC, a same-thread calc run means it fell back inline
	bool m_mt_calc_registered;
	// Prior-frame SVP matrices captured on Render() before the next frame's FlushRenderThread() barrier
	// so UpdateVisibleM() running concurrently with ExtractFrame()/svpCamera() never races on Device.matrices[1].
	Fmatrix m_svp_view_cached = Fidentity;
	Fmatrix m_svp_proj_cached = { 0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0 };
	bool IsMTCalcRegistered() const { return m_mt_calc_registered; }
	void __stdcall MT_CALC();

	CDetailManager();
	virtual ~CDetailManager();
};

extern bool details_reload_pending;
void details_reload(CDetailManager*& D);

#endif //DetailManagerH
