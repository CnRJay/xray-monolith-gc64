////////////////////////////////////////////////////////////////////////////
//	Module 		: alife_human_object_handler.cpp
//	Created 	: 07.10.2005
//  Modified 	: 07.10.2005
//	Author		: Dmitriy Iassenev
//	Description : ALife human object handler class
////////////////////////////////////////////////////////////////////////////

#include "stdafx.h"
#include "alife_human_object_handler.h"
#include "xrServer_Objects_ALife_Monsters.h"
#include "ai_space.h"
#include "alife_simulator.h"
#include "alife_world_engine.h"

u16 CALifeHumanObjectHandler::get_available_ammo_count(const CSE_ALifeItemWeapon* weapon, ALife::OBJECT_VECTOR& objects)
{
	if (g_alife_overhaul)
	{
		if (const CALifeSimulator* sim = ai().get_alife())
		{
			if (const CALifeWorldEngine* we = sim->get_world_engine())
				return we->count_available_ammo(&object(), weapon);
		}
	}
	return (0);
}

u16 CALifeHumanObjectHandler::get_available_ammo_count(const CSE_ALifeItemWeapon* weapon, ALife::ITEM_P_VECTOR& items,
                                                       ALife::OBJECT_VECTOR* objects)
{
	if (g_alife_overhaul)
	{
		if (const CALifeSimulator* sim = ai().get_alife())
		{
			if (const CALifeWorldEngine* we = sim->get_world_engine())
				return we->count_available_ammo(&object(), weapon);
		}
	}
	return (0);
}

void CALifeHumanObjectHandler::attach_available_ammo(CSE_ALifeItemWeapon* weapon, ALife::ITEM_P_VECTOR& items,
                                                     ALife::OBJECT_VECTOR* objects)
{
}

bool CALifeHumanObjectHandler::can_take_item(CSE_ALifeInventoryItem* inventory_item)
{
	return (false);
}

void CALifeHumanObjectHandler::collect_ammo_boxes()
{
}

int CALifeHumanObjectHandler::choose_equipment(ALife::OBJECT_VECTOR* objects)
{
	return (-1);
}

int CALifeHumanObjectHandler::choose_weapon(const ALife::EWeaponPriorityType& weapon_priority_type,
                                            ALife::OBJECT_VECTOR* objects)
{
	return (-1);
}

int CALifeHumanObjectHandler::choose_food(ALife::OBJECT_VECTOR* objects)
{
	return (-1);
}

int CALifeHumanObjectHandler::choose_medikit(ALife::OBJECT_VECTOR* objects)
{
	return (-1);
}

int CALifeHumanObjectHandler::choose_detector(ALife::OBJECT_VECTOR* objects)
{
	return (-1);
}

int CALifeHumanObjectHandler::choose_valuables()
{
	return (-1);
}

bool CALifeHumanObjectHandler::choose_fast()
{
	return (false);
}

void CALifeHumanObjectHandler::choose_group(CSE_ALifeGroupAbstract* group_abstract)
{
}


void CALifeHumanObjectHandler::detach_all(bool fictitious)
{
}

void CALifeHumanObjectHandler::update_weapon_ammo()
{
}

void CALifeHumanObjectHandler::process_items()
{
}

CSE_ALifeDynamicObject* CALifeHumanObjectHandler::best_detector()
{
	if (g_alife_overhaul)
	{
		if (const CALifeSimulator* sim = ai().get_alife())
		{
			if (const CALifeWorldEngine* we = sim->get_world_engine())
				return we->find_best_detector(&object());
		}
	}
	return (0);
}

CSE_ALifeItemWeapon* CALifeHumanObjectHandler::best_weapon()
{
	if (g_alife_overhaul)
	{
		if (const CALifeSimulator* sim = ai().get_alife())
		{
			if (const CALifeWorldEngine* we = sim->get_world_engine())
				return we->find_best_weapon(&object());
		}
	}
	return (0);
}

void CALifeHumanObjectHandler::attach_items()
{
}
