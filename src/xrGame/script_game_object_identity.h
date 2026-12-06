#pragma once

#include <luabind/identity_back_reference.hpp>

class CScriptGameObject;

// Lightweight header included by xrGame StdAfx.h so every translation unit that
// pushes CScriptGameObject* to Lua shares the exact same identity cache specialization.
namespace luabind
{
	template <>
	struct identity_back_reference<CScriptGameObject>
	{
		static bool extract(lua_State* L, const CScriptGameObject* object);
		static void store(lua_State* L, const CScriptGameObject* object, int index);
		static void invalidate(lua_State* L, const CScriptGameObject* object);
	};
}
