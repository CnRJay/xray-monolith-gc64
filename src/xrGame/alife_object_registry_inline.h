////////////////////////////////////////////////////////////////////////////
//	Module 		: alife_object_registry_inline.h
//	Created 	: 15.01.2003
//  Modified 	: 12.05.2004
//	Author		: Dmitriy Iassenev
//	Description : ALife object registry inline functions
////////////////////////////////////////////////////////////////////////////

#pragma once

IC void CALifeObjectRegistry::add(CSE_ALifeDynamicObject* object)
{
	const ALife::_OBJECT_ID id = object->ID;
	if (id <= ALife::MAX_OBJECT_ID)
	{
		if (id >= m_fast_lookup.size())
		{
			size_t new_sz = m_fast_lookup.empty() ? 65536 : m_fast_lookup.size();
			while (new_sz <= id)
				new_sz = _min<size_t>(new_sz * 2, size_t(ALife::MAX_OBJECT_ID) + 1);
			m_fast_lookup.resize(new_sz, nullptr);
		}
		CSE_ALifeDynamicObject* existing = m_fast_lookup[id];
		if (existing != nullptr)
		{
			THROW2(existing == object,
			       "The specified object is already presented in the Object Registry!");
			THROW2(existing != object,
			       "Object with the specified ID is already presented in the Object Registry!");
		}
		m_fast_lookup[id] = object;
	}
	else if (objects().find(id) != objects().end())
	{
		THROW2((*(objects().find(id))).second == object,
		       "The specified object is already presented in the Object Registry!");
		THROW2((*(objects().find(id))).second != object,
		       "Object with the specified ID is already presented in the Object Registry!");
	}

	m_objects.insert(std::make_pair(id, object));
}

IC void CALifeObjectRegistry::remove(const ALife::_OBJECT_ID& id, bool no_assert)
{
	if (id < m_fast_lookup.size())
	{
		if (m_fast_lookup[id] == nullptr)
		{
			THROW2(no_assert, "The specified object hasn't been found in the Object Registry!");
			return;
		}
		m_fast_lookup[id] = nullptr;
		m_objects.erase(id);
		return;
	}

	OBJECT_REGISTRY::iterator I = m_objects.find(id);
	if (I == m_objects.end())
	{
		THROW2(no_assert, "The specified object hasn't been found in the Object Registry!");
		return;
	}

	m_objects.erase(I);
}

IC CSE_ALifeDynamicObject* CALifeObjectRegistry::object(const ALife::_OBJECT_ID& id, bool no_assert) const
{
	START_PROFILE("ALife/objects::object", PROF_CAT(AI))
		if (id <= ALife::MAX_OBJECT_ID)
		{
			CSE_ALifeDynamicObject* res = (id < m_fast_lookup.size()) ? m_fast_lookup[id] : nullptr;
			if (!res)
			{
#ifdef DEBUG
				if (!no_assert)
					Msg("There is no object with id %d!", id);
#endif
				THROW2(no_assert, "Specified object hasn't been found in the object registry!");
				return (0);
			}
			return res;
		}

		OBJECT_REGISTRY::const_iterator I = objects().find(id);

		if (objects().end() == I)
		{
#ifdef DEBUG
		if (!no_assert)
			Msg					("There is no object with id %d!",id);
#endif
			THROW2(no_assert, "Specified object hasn't been found in the object registry!");
			return (0);
		}

		return ((*I).second);
	STOP_PROFILE
}

IC const CALifeObjectRegistry::OBJECT_REGISTRY& CALifeObjectRegistry::objects() const
{
	return (m_objects);
}

IC CALifeObjectRegistry::OBJECT_REGISTRY& CALifeObjectRegistry::objects()
{
	return (m_objects);
}
