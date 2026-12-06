////////////////////////////////////////////////////////////////////////////
//	Module 		: agent_memory_manager.cpp
//	Created 	: 24.05.2004
//  Modified 	: 14.01.2005
//	Author		: Dmitriy Iassenev
//	Description : Agent memory manager
////////////////////////////////////////////////////////////////////////////

#include "stdafx.h"
#include "agent_memory_manager.h"
#include "agent_manager.h"
#include "agent_member_manager.h"
#include "ai_object_location.h"
#include "level_graph.h"
#include "entity_alive.h"
#include "memory_space_impl.h"

void CAgentMemoryManager::update()
{
	reset_memory_masks();
}

void CAgentMemoryManager::remove_links(CObject* object)
{
}

template <typename T>
IC void CAgentMemoryManager::reset_memory_masks(T& objects)
{
	typename T::iterator I = objects.begin();
	typename T::iterator E = objects.end();
	for (; I != E; ++I)
		if (object().member().combat_mask() & (*I).m_squad_mask.get())
			(*I).m_squad_mask.assign((*I).m_squad_mask.get() | object().member().combat_mask());
}

void CAgentMemoryManager::reset_memory_masks()
{
	reset_memory_masks(visibles());
	reset_memory_masks(sounds());
	reset_memory_masks(hits());
}

template <typename T>
IC void CAgentMemoryManager::update_memory_masks(const squad_mask_type& mask, T& objects)
{
	typename T::iterator I = objects.begin();
	typename T::iterator E = objects.end();
	for (; I != E; ++I)
	{
		squad_mask_type m = (*I).m_squad_mask.get();
		update_memory_mask(mask, m);
		(*I).m_squad_mask.assign(m);
	}
}

void CAgentMemoryManager::update_memory_masks(const squad_mask_type& mask)
{
	update_memory_masks(mask, visibles());
	update_memory_masks(mask, sounds());
	update_memory_masks(mask, hits());

	VISIBLES::iterator I = visibles().begin();
	VISIBLES::iterator E = visibles().end();
	for (; I != E; ++I)
	{
		squad_mask_type m = (*I).m_visible.get();
		update_memory_mask(mask, m);
		(*I).m_visible.assign(m);
	}
}

void CAgentMemoryManager::object_information(const CObject* object, u32& level_time, Fvector& position)
{
	const ALife::_OBJECT_ID id = object_id(object);
	auto get_id = [](const auto& entry) -> ALife::_OBJECT_ID { return object_id(entry.m_object); };

	{
		const VISIBLES& v = visibles();
		const u32 idx = m_visible_index.find(v, id, get_id);
		if (idx != u32(-1))
		{
			level_time = v[idx].m_last_level_time;
			position = v[idx].m_object_params.m_position;
		}
	}

	{
		const SOUNDS& s = sounds();
		const u32 idx = m_sound_index.find(s, id, get_id);
		if (idx != u32(-1) && (level_time < s[idx].m_last_level_time))
		{
			level_time = s[idx].m_last_level_time;
			position = s[idx].m_object_params.m_position;
		}
	}

	{
		const HITS& h = hits();
		const u32 idx = m_hit_index.find(h, id, get_id);
		if (idx != u32(-1) && (level_time < h[idx].m_last_level_time))
		{
			level_time = h[idx].m_last_level_time;
			position = h[idx].m_object_params.m_position;
		}
	}
}
