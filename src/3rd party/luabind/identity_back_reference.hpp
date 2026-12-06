// Optional identity cache for non-owning C++ objects exposed to Lua.
#pragma once

struct lua_State;

namespace luabind
{
	// Engine object types may specialize this trait to cache and reuse a single
	// Lua userdata wrapper across repeated C++->Lua pointer pushes.
	template <class T>
	struct identity_back_reference
	{
		static bool extract(lua_State*, const T*) { return false; }
		static void store(lua_State*, const T*, int) {}
	};
}
