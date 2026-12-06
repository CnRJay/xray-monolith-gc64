#pragma once

#include <algorithm>
#include "alife_space.h"

// Self-verifying 32-bit-ID-safe O(1) slot cache for memory object vectors (CVisibleObject,
// CSoundObject, CHitObject). Positive hits verify vec[slot] directly so shared squad vectors
// mutated in-place by teammates can never return a stale slot or false negative.
class CMemorySlotIndex
{
	xr_unordered_flat_map<ALife::_OBJECT_ID, u32> m_slots;
	const void* m_source = nullptr;

public:
	void clear()
	{
		m_slots.clear();
		m_source = nullptr;
	}

	void erase(ALife::_OBJECT_ID id)
	{
		m_slots.erase(id);
	}

	void record(const void* source, ALife::_OBJECT_ID id, u32 slot)
	{
		if (m_source != source)
		{
			m_slots.clear();
			m_source = source;
		}
		m_slots[id] = slot;
	}

	template <typename Vector, typename GetId>
	u32 find(const Vector& objects, ALife::_OBJECT_ID id, GetId get_id)
	{
		if (m_source != &objects)
		{
			m_slots.clear();
			m_source = &objects;
		}

		const auto it = m_slots.find(id);
		if (it != m_slots.end())
		{
			const u32 slot = it->second;
			if (slot < objects.size() && get_id(objects[slot]) == id)
				return slot;
			m_slots.erase(it);
		}

		for (u32 slot = 0, count = static_cast<u32>(objects.size()); slot < count; ++slot)
		{
			if (get_id(objects[slot]) == id)
			{
				m_slots[id] = slot;
				return slot;
			}
		}
		return u32(-1);
	}
};
