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


bool CPSLibrary::Load(const char* nm)
{
	FS_FileSet files;
	string_path base_path;

	FS.update_path(base_path, "$game_particles$", "");
	FS.file_list(files, base_path, FS_ListFiles, "*.pe,*.pg");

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

	bool bRes = true;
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
