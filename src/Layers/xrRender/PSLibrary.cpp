//----------------------------------------------------
// file: PSLibrary.cpp
//----------------------------------------------------
#include "stdafx.h"
#pragma hdrstop

#include "PSLibrary.h"
#include "ParticleEffect.h"
#include "ParticleGroup.h"

#ifndef _EDITOR
#	include <tbb/parallel_for.h>
#	include <tbb/task_arena.h>
#endif

#ifdef _EDITOR
#	include "ParticleEffectActions.h"
#include "../ECore/Editor/ui_main.h"
#endif

#define _game_data_			"$game_data$"

bool ped_sort_pred(const PS::CPEDef* a, const PS::CPEDef* b) { return xr_strcmp(a->Name(), b->Name()) < 0; }
bool pgd_sort_pred(const PS::CPGDef* a, const PS::CPGDef* b) { return xr_strcmp(a->m_Name, b->m_Name) < 0; }

bool ped_find_pred(const PS::CPEDef* a, LPCSTR b) { return xr_strcmp(a->Name(), b) < 0; }
bool pgd_find_pred(const PS::CPGDef* a, LPCSTR b) { return xr_strcmp(a->m_Name, b) < 0; }
//----------------------------------------------------
void CPSLibrary::OnCreate()
{
#ifdef _EDITOR
    if(pCreateEAction)
    {
        Load2();
    }else
#endif
	{
		string_path fn;
		FS.update_path(fn,_game_data_, "particles.xr");
		Load(fn);
	}
}

void CPSLibrary::OnDestroy()
{
	for (PS::PEDIt e_it = m_PEDs.begin(); e_it != m_PEDs.end(); ++e_it)
		(*e_it)->DestroyShader();

	for (PS::PEDIt e_it = m_PEDs.begin(); e_it != m_PEDs.end(); e_it++)
		xr_delete(*e_it);
	m_PEDs.clear();

	for (PS::PGDIt g_it = m_PGDs.begin(); g_it != m_PGDs.end(); ++g_it)
		xr_delete(*g_it);
	m_PGDs.clear();
    m_all_ps.clear();
}

//----------------------------------------------------
PS::PEDIt CPSLibrary::FindPEDIt(LPCSTR Name)
{
	if (!Name) return m_PEDs.end();
#ifdef _EDITOR
	for (PS::PEDIt it=m_PEDs.begin(); it!=m_PEDs.end(); it++)
    	if (0==xr_strcmp((*it)->Name(),Name)) return it;
	return m_PEDs.end();
#else
	PS::PEDIt I = std::lower_bound(m_PEDs.begin(), m_PEDs.end(), Name, ped_find_pred);
	if (I == m_PEDs.end() || (0 != xr_strcmp((*I)->m_Name, Name))) return m_PEDs.end();
	else return I;
#endif
}

PS::CPEDef* CPSLibrary::FindPED(LPCSTR Name)
{
	PS::PEDIt it = FindPEDIt(Name);
	return (it == m_PEDs.end()) ? 0 : *it;
}

PS::PGDIt CPSLibrary::FindPGDIt(LPCSTR Name)
{
	if (!Name) return m_PGDs.end();
#ifdef _EDITOR
	for (PS::PGDIt it=m_PGDs.begin(); it!=m_PGDs.end(); it++)
    	if (0==xr_strcmp((*it)->m_Name,Name)) return it;
	return m_PGDs.end();
#else
	PS::PGDIt I = std::lower_bound(m_PGDs.begin(), m_PGDs.end(), Name, pgd_find_pred);
	if (I == m_PGDs.end() || (0 != xr_strcmp((*I)->m_Name, Name))) return m_PGDs.end();
	else return I;
#endif
}

PS::CPGDef* CPSLibrary::FindPGD(LPCSTR Name)
{
	PS::PGDIt it = FindPGDIt(Name);
	return (it == m_PGDs.end()) ? 0 : *it;
}

void CPSLibrary::RenamePED(PS::CPEDef* src, LPCSTR new_name)
{
	R_ASSERT(src&&new_name&&new_name[0]);
	src->SetName(new_name);
}

void CPSLibrary::RenamePGD(PS::CPGDef* src, LPCSTR new_name)
{
	R_ASSERT(src&&new_name&&new_name[0]);
	src->SetName(new_name);
}

void CPSLibrary::Remove(const char* nm)
{
	PS::PEDIt it = FindPEDIt(nm);
	if (it != m_PEDs.end())
	{
		(*it)->DestroyShader();
		xr_delete(*it);
		m_PEDs.erase(it);
	}
	else
	{
		PS::PGDIt it = FindPGDIt(nm);
		if (it != m_PGDs.end())
		{
			xr_delete(*it);
			m_PGDs.erase(it);
		}
	}
}

//----------------------------------------------------
bool CPSLibrary::Load2()
{
	FS_FileSet files;
	string_path _path;
	FS.update_path(_path, "$game_particles$", "");

	FS.file_list(files, _path, FS_ListFiles, "*.pe,*.pg");

#ifdef _EDITOR
	SPBItem* pb = NULL;
	if(UI->m_bReady)
    pb 							= UI->ProgressStart(files.size(),"Loading particles...");
#endif
	FS_FileSet::iterator it = files.begin();
	FS_FileSet::iterator it_e = files.end();

	string_path p_path, p_name, p_ext;
	for (; it != it_e; ++it)
	{
		const FS_File& f = (*it);
		_splitpath(f.name.c_str(), 0, p_path, p_name, p_ext);
		FS.update_path(_path, "$game_particles$", f.name.c_str());
		CInifile ini(_path,TRUE,TRUE,FALSE);

#ifdef _EDITOR
        if(pb) pb->Inc					();
#endif

		xr_sprintf(_path, sizeof(_path), "%s%s", p_path, p_name);
		if (0 == stricmp(p_ext, ".pe"))
		{
			PS::CPEDef* def = xr_new<PS::CPEDef>();
			def->m_Name = _path;
			if (def->Load2(ini))
            {
                m_all_ps.push_back(def->m_Name);
                m_PEDs.push_back(def);
            }
			else
				xr_delete(def);
		}
		else if (0 == stricmp(p_ext, ".pg"))
		{
			PS::CPGDef* def = xr_new<PS::CPGDef>();
			def->m_Name = _path;
			if (def->Load2(ini))
            {
                m_all_ps.push_back(def->m_Name);
                m_PGDs.push_back(def);
            }
			else
				xr_delete(def);
		}
		else
		{
			R_ASSERT(0);
		}
	}

	std::sort(m_PEDs.begin(), m_PEDs.end(), ped_sort_pred);
	std::sort(m_PGDs.begin(), m_PGDs.end(), pgd_sort_pred);

	for (PS::PEDIt e_it = m_PEDs.begin(); e_it != m_PEDs.end(); ++e_it)
		(*e_it)->CreateShader();

#ifdef _EDITOR
    if(pb) UI->ProgressEnd		(pb);
#endif
	Msg("Loaded particles :%d", files.size());
	return true;
}


namespace
{
	static constexpr u32 kPSCacheMagic = 0x434C5350u; // 'PSLC'
	static constexpr u32 kPSCacheVersion = 1u;
	static constexpr u32 kPSChunkHeader = 0x50534C43u;
	static constexpr u32 kPSChunkAllPS  = 0x50534C44u;
	static constexpr u32 kPSChunkPEDs   = 0x50534C45u;
	static constexpr u32 kPSChunkPGDs   = 0x50534C46u;

	static u64 Fnv1a64Update(u64 h, const void* data, size_t len) noexcept
	{
		const u8* p = static_cast<const u8*>(data);
		for (size_t i = 0; i < len; ++i)
		{
			h ^= u64(p[i]);
			h *= 1099511628211ULL;
		}
		return h;
	}

	static u64 ComputeParticleFingerprint(const FS_FileSet& files, const char* xrPath)
	{
		u64 h = 14695981039346656037ULL;
		const u32 verTag = (u32(PS_VERSION) << 16) | u32(PED_VERSION);
		h = Fnv1a64Update(h, &verTag, sizeof(verTag));
		const u64 fileCount = files.size();
		h = Fnv1a64Update(h, &fileCount, sizeof(fileCount));
		for (const FS_File& f : files)
		{
			h = Fnv1a64Update(h, f.name.c_str(), f.name.size() + 1);
			h = Fnv1a64Update(h, &f.size, sizeof(f.size));
			h = Fnv1a64Update(h, &f.time_write, sizeof(f.time_write));
		}
		if (const CLocatorAPI::file* xr = FS.exist(xrPath))
		{
			const u8 hasXr = 1;
			h = Fnv1a64Update(h, &hasXr, sizeof(hasXr));
			h = Fnv1a64Update(h, &xr->size_real, sizeof(xr->size_real));
			h = Fnv1a64Update(h, &xr->modif, sizeof(xr->modif));
			h = Fnv1a64Update(h, &xr->vfs, sizeof(xr->vfs));
		}
		else
		{
			const u8 hasXr = 0;
			h = Fnv1a64Update(h, &hasXr, sizeof(hasXr));
		}
		return h;
	}

	static bool TryLoadParticleCache(
		const char* cachePath, u64 expectedFingerprint,
		PS::PEDVec& outPEDs, PS::PGDVec& outPGDs, xr_vector<shared_str>& outAllPS)
	{
		if (!FS.exist(cachePath))
			return false;

		IReader* F = FS.r_open(cachePath);
		if (!F)
			return false;

		auto fail = [&]() -> bool {
			for (PS::CPEDef* d : outPEDs) xr_delete(d);
			for (PS::CPGDef* g : outPGDs) xr_delete(g);
			outPEDs.clear();
			outPGDs.clear();
			outAllPS.clear();
			FS.r_close(F);
			return false;
		};

		if (!F->find_chunk(kPSChunkHeader))
			return fail();

		const u32 magic = F->r_u32();
		const u32 cacheVer = F->r_u32();
		const u16 psVer = F->r_u16();
		const u16 pedVer = F->r_u16();
		const u64 fp = F->r_u64();
		const u32 numPEDs = F->r_u32();
		const u32 numPGDs = F->r_u32();
		const u32 numAllPS = F->r_u32();

		if (magic != kPSCacheMagic || cacheVer != kPSCacheVersion ||
			psVer != PS_VERSION || pedVer != PED_VERSION || fp != expectedFingerprint)
		{
			return fail();
		}

		if (F->find_chunk(kPSChunkAllPS))
		{
			outAllPS.reserve(numAllPS);
			for (u32 i = 0; i < numAllPS; ++i)
			{
				shared_str s;
				F->r_stringZ(s);
				outAllPS.push_back(s);
			}
		}

		if (!F->find_chunk(kPSChunkPEDs))
			return fail();

		outPEDs.reserve(numPEDs);
		for (u32 i = 0; i < numPEDs; ++i)
		{
			PS::CPEDef* def = xr_new<PS::CPEDef>();
			F->r_stringZ(def->m_Name);
			def->m_MaxParticles = F->r_s32();
			def->m_uStep = F->r_u32();
			def->m_fStep = float(def->m_uStep) / 1000.f;
			def->m_Flags.assign(F->r_u32());

			const u32 actBytes = F->r_u32();
			if (actBytes > 0)
			{
				def->m_Actions.w(F->pointer(), actBytes);
				F->advance(int(actBytes));
			}

			if (def->m_Flags.is(PS::CPEDef::dfSprite))
			{
				F->r_stringZ(def->m_ShaderName);
				F->r_stringZ(def->m_TextureName);
			}
			if (def->m_Flags.is(PS::CPEDef::dfFramed))
				F->r(&def->m_Frame, sizeof(def->m_Frame));
			if (def->m_Flags.is(PS::CPEDef::dfTimeLimit))
				def->m_fTimeLimit = F->r_float();
			if (def->m_Flags.is(PS::CPEDef::dfCollision))
			{
				def->m_fCollideOneMinusFriction = F->r_float();
				def->m_fCollideResilience = F->r_float();
				def->m_fCollideSqrCutoff = F->r_float();
			}
			if (def->m_Flags.is(PS::CPEDef::dfVelocityScale))
				F->r_fvector3(def->m_VelocityScale);
			if (def->m_Flags.is(PS::CPEDef::dfAlignToPath))
				F->r_fvector3(def->m_APDefaultRotation);

			outPEDs.push_back(def);
		}

		if (numPGDs > 0)
		{
			IReader* OBJ = F->open_chunk(kPSChunkPGDs);
			if (!OBJ)
				return fail();
			outPGDs.reserve(numPGDs);
			for (u32 i = 0; i < numPGDs; ++i)
			{
				IReader* O = OBJ->open_chunk(i);
				if (!O)
				{
					OBJ->close();
					return fail();
				}
				PS::CPGDef* def = xr_new<PS::CPGDef>();
				if (!def->Load(*O))
				{
					xr_delete(def);
					O->close();
					OBJ->close();
					return fail();
				}
				outPGDs.push_back(def);
				O->close();
			}
			OBJ->close();
		}

		FS.r_close(F);
		return true;
	}

	static void SaveParticleCache(
		const char* cachePath, u64 fingerprint,
		const PS::PEDVec& peds, const PS::PGDVec& pgds, const xr_vector<shared_str>& allPS)
	{
		CMemoryWriter F;

		F.open_chunk(kPSChunkHeader);
		F.w_u32(kPSCacheMagic);
		F.w_u32(kPSCacheVersion);
		F.w_u16(PS_VERSION);
		F.w_u16(PED_VERSION);
		F.w_u64(fingerprint);
		F.w_u32(u32(peds.size()));
		F.w_u32(u32(pgds.size()));
		F.w_u32(u32(allPS.size()));
		F.close_chunk();

		F.open_chunk(kPSChunkAllPS);
		for (const shared_str& s : allPS)
			F.w_stringZ(s);
		F.close_chunk();

		F.open_chunk(kPSChunkPEDs);
		for (PS::CPEDef* def : peds)
		{
			F.w_stringZ(def->m_Name);
			F.w_s32(def->m_MaxParticles);
			F.w_u32(def->m_uStep);
			F.w_u32(def->m_Flags.get());

			const u32 actBytes = u32(def->m_Actions.size());
			F.w_u32(actBytes);
			if (actBytes > 0)
				F.w(def->m_Actions.pointer(), actBytes);

			if (def->m_Flags.is(PS::CPEDef::dfSprite))
			{
				F.w_stringZ(def->m_ShaderName);
				F.w_stringZ(def->m_TextureName);
			}
			if (def->m_Flags.is(PS::CPEDef::dfFramed))
				F.w(&def->m_Frame, sizeof(def->m_Frame));
			if (def->m_Flags.is(PS::CPEDef::dfTimeLimit))
				F.w_float(def->m_fTimeLimit);
			if (def->m_Flags.is(PS::CPEDef::dfCollision))
			{
				F.w_float(def->m_fCollideOneMinusFriction);
				F.w_float(def->m_fCollideResilience);
				F.w_float(def->m_fCollideSqrCutoff);
			}
			if (def->m_Flags.is(PS::CPEDef::dfVelocityScale))
				F.w_fvector3(def->m_VelocityScale);
			if (def->m_Flags.is(PS::CPEDef::dfAlignToPath))
				F.w_fvector3(def->m_APDefaultRotation);
		}
		F.close_chunk();

		F.open_chunk(kPSChunkPGDs);
		u32 chunk_id = 0;
		for (PS::CPGDef* def : pgds)
		{
			F.open_chunk(chunk_id++);
			def->Save(F);
			F.close_chunk();
		}
		F.close_chunk();

		F.save_to(cachePath);
	}
}

bool CPSLibrary::Load(const char* nm)
{
	CTimer loadTimer;
	loadTimer.Start();

	FS_FileSet files;
	string_path base_path;

	FS.update_path(base_path, "$game_particles$", "");
	FS.file_list(files, base_path, FS_ListFiles, "*.pe,*.pg");

	bool bRes = true;
	bool loadedFromCache = false;
	string_path cachePath{};
	u64 fingerprint = 0;

#ifndef _EDITOR
	if (FS.path_exist("$app_data_root$"))
	{
		FS.update_path(cachePath, "$app_data_root$", "particles_cache.bin");
		fingerprint = ComputeParticleFingerprint(files, nm);
		if (TryLoadParticleCache(cachePath, fingerprint, m_PEDs, m_PGDs, m_all_ps))
		{
			loadedFromCache = true;
			Msg("* [PSLibrary] Loaded %zu effects, %zu groups from binary cache (%.1f ms)",
				m_PEDs.size(), m_PGDs.size(), loadTimer.GetElapsed_sec() * 1000.0f);
		}
	}
#endif

	if (!loadedFromCache)
	{
		xr_unordered_flat_set<shared_str> existingPEDs;
		xr_unordered_flat_set<shared_str> existingPGDs;

		if (!files.empty())
		{
			xr_vector<FS_File> fileVec;
			fileVec.reserve(files.size());
			for (const auto& f : files)
				fileVec.push_back(f);

			struct SParticleLoadResult
			{
				PS::CPEDef* ped = nullptr;
				PS::CPGDef* pgd = nullptr;
				shared_str name;
			};
			xr_vector<SParticleLoadResult> results(fileVec.size());

			auto loadOne = [&](size_t idx)
			{
				const FS_File& f = fileVec[idx];
				string_path p_path, p_name, p_ext, full_path, folder_path, ps_name;
				_splitpath(f.name.c_str(), 0, p_path, p_name, p_ext);
				FS.update_path(full_path, "$game_particles$", f.name.c_str());

				IReader* R = FS.r_open(full_path);
				if (!R)
					return;

				string_path drive, dir;
				_splitpath_s(full_path, drive, sizeof(drive), dir, sizeof(dir), nullptr, 0, nullptr, 0);
				xr_strcpy(folder_path, sizeof(folder_path), drive);
				xr_strcat(folder_path, sizeof(folder_path), dir);

				// Load from IReader directly (skips unnecessary DLTX mod_*.ltx directory scans and CachedData bloat)
				CInifile ini(R, folder_path);
				FS.r_close(R);

				xr_sprintf(ps_name, sizeof(ps_name), "%s%s", p_path, p_name);
				if (0 == stricmp(p_ext, ".pe"))
				{
					PS::CPEDef* def = xr_new<PS::CPEDef>();
					def->m_Name = ps_name;
					if (def->Load2(ini))
					{
						results[idx].ped = def;
						results[idx].name = def->m_Name;
					}
					else
						xr_delete(def);
				}
				else if (0 == stricmp(p_ext, ".pg"))
				{
					PS::CPGDef* def = xr_new<PS::CPGDef>();
					def->m_Name = ps_name;
					if (def->Load2(ini))
					{
						results[idx].pgd = def;
						results[idx].name = def->m_Name;
					}
					else
						xr_delete(def);
				}
				else
				{
					R_ASSERT(0);
				}
			};

#ifndef _EDITOR
			if (fileVec.size() >= 32)
			{
				tbb::task_arena psArena(6);
				psArena.execute([&]() {
					tbb::parallel_for(tbb::blocked_range<size_t>(0, fileVec.size(), 16),
						[&](const tbb::blocked_range<size_t>& r) {
							for (size_t i = r.begin(); i < r.end(); ++i)
								loadOne(i);
						});
				});
			}
			else
#endif
			{
				for (size_t i = 0; i < fileVec.size(); ++i)
					loadOne(i);
			}

			m_PEDs.reserve(m_PEDs.size() + fileVec.size());
			m_PGDs.reserve(m_PGDs.size() + fileVec.size() / 4);
			m_all_ps.reserve(m_all_ps.size() + fileVec.size());
			existingPEDs.reserve(fileVec.size());
			existingPGDs.reserve(fileVec.size() / 4 + 16);

			for (const auto& r : results)
			{
				if (r.ped)
				{
					m_all_ps.push_back(r.name);
					m_PEDs.push_back(r.ped);
					existingPEDs.insert(r.name);
				}
				else if (r.pgd)
				{
					m_all_ps.push_back(r.name);
					m_PGDs.push_back(r.pgd);
					existingPGDs.insert(r.name);
				}
			}
		}

		if (FS.exist(nm))
		{
			IReader* F = FS.r_open(nm);
			R_ASSERT(F->find_chunk(PS_CHUNK_VERSION));
			u16 ver = F->r_u16();
			if (ver != PS_VERSION) return false;
			// second generation
			IReader* OBJ;
			OBJ = F->open_chunk(PS_CHUNK_SECONDGEN);
			if (OBJ)
			{
				IReader* O = OBJ->open_chunk(0);
				for (int count = 1; O; count++)
				{
					PS::CPEDef* def = xr_new<PS::CPEDef>();
					if (def->Load(*O))
					{
						if (existingPEDs.find(def->m_Name) != existingPEDs.end())
						{
							xr_delete(def);
						}
						else
						{
							existingPEDs.insert(def->m_Name);
							m_PEDs.push_back(def);
						}
					}
					else
					{
						bRes = false;
						xr_delete(def);
					}
					O->close();
					if (!bRes) break;
					O = OBJ->open_chunk(count);
				}
				OBJ->close();
			}
			// second generation
			OBJ = F->open_chunk(PS_CHUNK_THIRDGEN);
			if (OBJ)
			{
				IReader* O = OBJ->open_chunk(0);
				for (int count = 1; O; count++)
				{
					PS::CPGDef* def = xr_new<PS::CPGDef>();
					if (def->Load(*O))
					{
						if (existingPGDs.find(def->m_Name) != existingPGDs.end())
						{
							xr_delete(def);
						}
						else
						{
							existingPGDs.insert(def->m_Name);
							m_PGDs.push_back(def);
						}
					}
					else
					{
						bRes = false;
						xr_delete(def);
					}
					O->close();
					if (!bRes) break;
					O = OBJ->open_chunk(count);
				}
				OBJ->close();
			}

			FS.r_close(F);
		}

		std::sort(m_PEDs.begin(), m_PEDs.end(), ped_sort_pred);
		std::sort(m_PGDs.begin(), m_PGDs.end(), pgd_sort_pred);

#ifndef _EDITOR
		if (bRes && cachePath[0] && !m_PEDs.empty())
		{
			SaveParticleCache(cachePath, fingerprint, m_PEDs, m_PGDs, m_all_ps);
			Msg("* [PSLibrary] Built binary cache (%zu effects, %zu groups) in %.1f ms",
				m_PEDs.size(), m_PGDs.size(), loadTimer.GetElapsed_sec() * 1000.0f);
		}
#endif
	}

	// Deduplicate particle (shader, texture) pairs so CBlender_Particle::Compile + R_constant_table::merge
	// only runs once per unique combo instead of thousands of times.
	struct ShaderPairKey
	{
		const void* s;
		const void* t;
		bool operator==(const ShaderPairKey& o) const noexcept { return s == o.s && t == o.t; }
	};
	struct ShaderPairHash
	{
		size_t operator()(const ShaderPairKey& k) const noexcept
		{
			size_t h1 = std::hash<const void*>()(k.s);
			size_t h2 = std::hash<const void*>()(k.t);
			return h1 ^ (h2 + 0x9e3779b97f4a7c15ULL + (h1 << 6) + (h1 >> 2));
		}
	};
	xr_unordered_flat_map<ShaderPairKey, ref_shader, ShaderPairHash> shaderCache;
	shaderCache.reserve(512);

	for (PS::PEDIt e_it = m_PEDs.begin(); e_it != m_PEDs.end(); ++e_it)
	{
		PS::CPEDef* def = *e_it;
		if (*def->m_ShaderName && *def->m_TextureName)
		{
			ShaderPairKey key{ def->m_ShaderName._get(), def->m_TextureName._get() };
			auto it = shaderCache.find(key);
			if (it != shaderCache.end())
			{
				def->m_CachedShader = it->second;
			}
			else
			{
				def->CreateShader();
				shaderCache.emplace(key, def->m_CachedShader);
			}
		}
	}

	return bRes;
}

//----------------------------------------------------
void CPSLibrary::Reload()
{
	OnDestroy();
	OnCreate();
	Msg("PS Library was succesfully reloaded.");
}

//----------------------------------------------------

using PS::CPGDef;

CPGDef const* const* CPSLibrary::particles_group_begin() const
{
	return (m_PGDs.size() ? &*m_PGDs.begin() : 0);
}

CPGDef const* const* CPSLibrary::particles_group_end() const
{
	return (m_PGDs.size() ? &*m_PGDs.end() : 0);
}

void CPSLibrary::particles_group_next(PS::CPGDef const* const*& iterator) const
{
	VERIFY(iterator);
	VERIFY(iterator >= particles_group_begin());
	VERIFY(iterator < particles_group_end());
	++iterator;
}

shared_str const& CPSLibrary::particles_group_id(CPGDef const& particles_group) const
{
	return (particles_group.m_Name);
}

//------------------------------------------------------------------------------

bool CPSLibrary::Save()
{
	string_path fn;
	FS.update_path(fn, _game_data_, "particles.xr");
	Save(fn);
	return true;
}

//------------------------------------------------------------------------------

bool CPSLibrary::Save2()
{
	FS.dir_delete("$game_particles$", "", TRUE);
	string_path fn;
	for (PS::PEDIt it = m_PEDs.begin(); it != m_PEDs.end(); ++it)
	{
		PS::CPEDef* pe = (*it);
		FS.update_path(fn, "$game_particles$", pe->m_Name.c_str());
		strcat(fn, ".pe");
		CInifile ini(fn, FALSE, FALSE, FALSE);
		pe->Save2(ini);
		ini.save_as(fn);
	}

	for (PS::PGDIt g_it = m_PGDs.begin(); g_it != m_PGDs.end(); ++g_it)
	{
		PS::CPGDef* pg = (*g_it);
		FS.update_path(fn, "$game_particles$", pg->m_Name.c_str());
		strcat(fn, ".pg");
		CInifile ini(fn, FALSE, FALSE, FALSE);
		pg->Save2(ini);
		ini.save_as(fn);
	}
	return true;
}

bool CPSLibrary::Save(const char* nm)
{
	CMemoryWriter F;

	F.open_chunk(PS_CHUNK_VERSION);
	F.w_u16(PS_VERSION);
	F.close_chunk();

	F.open_chunk(PS_CHUNK_SECONDGEN);
	u32 chunk_id = 0;
	for (PS::PEDIt it = m_PEDs.begin(); it != m_PEDs.end(); ++it, ++chunk_id)
	{
		F.open_chunk(chunk_id);
		(*it)->Save(F);
		F.close_chunk();
	}
	F.close_chunk();

	F.open_chunk(PS_CHUNK_THIRDGEN);
	chunk_id = 0;
	for (PS::PGDIt g_it = m_PGDs.begin(); g_it != m_PGDs.end(); ++g_it, ++chunk_id)
	{
		F.open_chunk(chunk_id);
		(*g_it)->Save(F);
		F.close_chunk();
	}
	F.close_chunk();

	return F.save_to(nm);
}

//------------------------------------------------------------------------------
