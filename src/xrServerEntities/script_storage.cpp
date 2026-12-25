////////////////////////////////////////////////////////////////////////////
//	Module 		: script_storage.cpp
//	Created 	: 01.04.2004
//  Modified 	: [1/14/2015 Andrey]
//	Author		: Dmitriy Iassenev
//	Description : XRay Script Storage
////////////////////////////////////////////////////////////////////////////

#include "pch_script.h"
#include "script_storage.h"
#include "script_thread.h"
#include "../xrCore/mezz_stringbuffer.h"
#include <stdarg.h>
#include <unordered_map>
#include <set>
#include <sstream>
#include <regex>

#if !defined(DEBUG) && defined(USE_LUAJIT_ONE)
#	include "opt.lua.h"
#	include "opt_inline.lua.h"
#endif //!DEBUG && USE_LUAJIT_ONE
#ifndef USE_LUAJIT_ONE
#include "lua.hpp"
#endif

extern "C"
{
#include <lua.h>
	int luaopen_marshal(lua_State* L);

}
struct luajit
{
	static void open_lib(lua_State* L, pcstr module_name, lua_CFunction function)
	{
		lua_pushcfunction(L, function);
		lua_pushstring(L, module_name);
		lua_call(L, 1, 0);
	}
};

LPCSTR file_header_old =
	"\
                          local function script_name() \
                          return \"%s\" \
                          end \
                          local this = {} \
                          %s this %s \
                          setmetatable(this, {__index = _G}) \
                          setfenv(1, this) \
                                ";

LPCSTR file_header_new =
	"\
                          local function script_name() \
                          return \"%s\" \
                          end \
                          local this = {} \
                          this._G = _G \
                          %s this %s \
                          setfenv(1, this) \
                                ";

LPCSTR file_header = 0;

#ifndef ENGINE_BUILD
#	include "script_engine.h"
#	include "ai_space.h"
#else //ENGINE_BUILD
#	define NO_XRGAME_SCRIPT_ENGINE
#endif //!ENGINE_BUILD

#ifndef XRGAME_EXPORTS
#	define NO_XRGAME_SCRIPT_ENGINE
#endif //!XRGAME_EXPORTS

#ifndef NO_XRGAME_SCRIPT_ENGINE
#	include "ai_debug.h"
#endif //!NO_XRGAME_SCRIPT_ENGINE

#ifdef USE_DEBUGGER
#	include "script_debugger.h"
#endif

#ifndef PURE_ALLOC
//#	ifndef USE_MEMORY_MONITOR
//#		define USE_DL_ALLOCATOR
//#	endif //!USE_MEMORY_MONITOR
#endif //!PURE_ALLOC

#ifndef USE_DL_ALLOCATOR
static void* lua_alloc(void* ud, void* ptr, size_t osize, size_t nsize)
{
	(void)ud;
	(void)osize;
	if (nsize == 0)
	{
		xr_free(ptr);
		return NULL;
	}
	else
#ifdef DEBUG_MEMORY_NAME
        return Memory.mem_realloc		(ptr, nsize, "LUA");
#else // DEBUG_MEMORY_MANAGER
		return Memory.mem_realloc(ptr, nsize);
#endif // DEBUG_MEMORY_MANAGER
}

u32 game_lua_memory_usage()
{
	return (0);
}
#else //USE_DL_ALLOCATOR

#   ifdef USE_ARENA_ALLOCATOR
        static const u32			s_arena_size = 96*1024*1024;
        static char					s_fake_array[s_arena_size];
//        static doug_lea_allocator	s_allocator( s_fake_array, s_arena_size, "lua" );
#   else //-USE_ARENA_ALLOCATOR
//        static doug_lea_allocator	s_allocator(0, 0, "lua");
#   endif //-USE_ARENA_ALLOCATOR

static void *lua_alloc(void *ud, void *ptr, size_t osize, size_t nsize)
{
#ifndef USE_MEMORY_MONITOR
    (void)ud;
    (void) osize;
    if (!nsize)
    {
        s_allocator.free_impl(ptr);
        return 0;
    }
    if (!ptr)
        return s_allocator.malloc_impl((u32) nsize);

    return s_allocator.realloc_impl(ptr, (u32) nsize);
#else //USE_MEMORY_MONITOR
    if ( !nsize )	{
        memory_monitor::monitor_free(ptr);
        s_allocator.free_impl		(ptr);
        return						NULL;
    }

    if ( !ptr ) {
        void* const result			= s_allocator.malloc_impl((u32)nsize);
        memory_monitor::monitor_alloc (result,nsize,"LUA");
        return						result;
    }

    memory_monitor::monitor_free	(ptr);
    void* const result				= s_allocator.realloc_impl(ptr, (u32)nsize);
    memory_monitor::monitor_alloc	(result,nsize,"LUA");
    return							result;
#endif //!USE_MEMORY_MONITOR
}

u32 game_lua_memory_usage()
{
    return (s_allocator.get_allocated_size());
}
#endif //!USE_DL_ALLOCATOR

static LPVOID __cdecl luabind_allocator(
	luabind::memory_allocation_function_parameter const,
	void const* const pointer,
	size_t const size
)
{
	if (!size)
	{
		LPVOID non_const_pointer = const_cast<LPVOID>(pointer);
		xr_free(non_const_pointer);
		return (0);
	}

	if (!pointer)
	{
		return (Memory.mem_alloc(size));
	}

	LPVOID non_const_pointer = const_cast<LPVOID>(pointer);
	return (Memory.mem_realloc(non_const_pointer, size));
}

void setup_luabind_allocator()
{
	::luabind::allocator = &luabind_allocator;
	::luabind::allocator_parameter = 0;
}

#ifdef USE_LUAJIT_ONE //  [1/14/2015 Andrey]

/* ---- start of LuaJIT extensions */
static void l_message(lua_State* state, const char *msg)
{
    Msg("! [LUA_JIT] %s", msg);
}


static int report(lua_State *L, int status)
{
    if (status && !lua_isnil(L, -1))
    {
        const char *msg = lua_tostring(L, -1);
        if (msg == NULL) msg = "(error object is not a string)";
        l_message(L, msg);
        lua_pop(L, 1);
    }
    return status;
}

static int loadjitmodule(lua_State *L, const char *notfound)
{
    lua_getglobal(L, "require");
    lua_pushliteral(L, "jit.");
    lua_pushvalue(L, -3);
    lua_concat(L, 2);
    if (lua_pcall(L, 1, 1, 0))
    {
        const char *msg = lua_tostring(L, -1);
        if (msg && !strncmp(msg, "module ", 7))
        {
            l_message(L, notfound);
            return 1;
        }
        else
            return report(L, 1);
    }
    lua_getfield(L, -1, "start");
    lua_remove(L, -2);  /* drop module table */
    return 0;
}

/* JIT engine control command: try jit library first or load add-on module */
static int dojitcmd(lua_State *L, const char *cmd)
{
    const char *val = strchr(cmd, '=');
    lua_pushlstring(L, cmd, val ? val - cmd : xr_strlen(cmd));
    lua_getglobal(L, "jit");  /* get jit.* table */
    lua_pushvalue(L, -2);
    lua_gettable(L, -2);  /* lookup library function */
    if (!lua_isfunction(L, -1))
    {
        lua_pop(L, 2);  /* drop non-function and jit.* table, keep module name */
        if (loadjitmodule(L, "unknown luaJIT command"))
            return 1;
    }
    else
    {
        lua_remove(L, -2);  /* drop jit.* table */
    }
    lua_remove(L, -2);  /* drop module name */
    if (val) lua_pushstring(L, val + 1);
    return report(L, lua_pcall(L, val ? 1 : 0, 0, 0));
}

void jit_command(lua_State* state, LPCSTR command)
{
    dojitcmd(state, command);
}

#ifndef DEBUG
/* start optimizer */
static int dojitopt(lua_State *L, const char *opt)
{
    lua_pushliteral(L, "opt");
    if (loadjitmodule(L, "LuaJIT optimizer module not installed"))
        return 1;
    lua_remove(L, -2);  /* drop module name */
    if (*opt) lua_pushstring(L, opt);
    return report(L, lua_pcall(L, *opt ? 1 : 0, 0, 0));
}

static void put_function(lua_State* state, u8 const* buffer, u32 const buffer_size, LPCSTR package_id)
{
    lua_getglobal(state, "package");
    lua_pushstring(state, "preload");
    lua_gettable(state, -2);

    lua_pushstring(state, package_id);
    luaL_loadbuffer(state, (char*) buffer, buffer_size, package_id);
    lua_settable(state, -3);
}

/* ---- end of LuaJIT extensions */
#endif //!DEBUG
#endif //-USE_LUAJIT_ONE


#include <tbb/parallel_for.h>
#include <tbb/blocked_range.h>
#include <tbb/task_arena.h>
#include <unordered_map>

namespace
{
	struct SLooseScriptMeta
	{
		u64 lastWriteTime = 0;
		u64 fileSize = 0;
	};

	struct SCachedScript
	{
		xr_vector<u8> bytes;
		u64 lastWriteTime = 0;
		u64 fileSize = 0;
		bool isLoose = false;
	};

	std::unordered_map<std::string, SCachedScript> s_script_preload_cache;

	bool HasScriptExtension(const char* name)
	{
		const size_t len = xr_strlen(name);
		return len > 7 && _stricmp(name + len - 7, ".script") == 0;
	}

	void ScanLooseScriptsRecursive(
		const std::string& dirPath,
		const std::string& relPrefix,
		std::unordered_map<std::string, SLooseScriptMeta>& outMeta)
	{
		std::string pattern = dirPath;
		if (!pattern.empty() && pattern.back() != '\\' && pattern.back() != '/')
			pattern.push_back('\\');
		pattern.push_back('*');

		WIN32_FIND_DATAA fd{};
		HANDLE hFind = FindFirstFileExA(
			pattern.c_str(),
			FindExInfoBasic,
			&fd,
			FindExSearchNameMatch,
			nullptr,
			FIND_FIRST_EX_LARGE_FETCH);
		if (hFind == INVALID_HANDLE_VALUE)
			return;

		do
		{
			const char* name = fd.cFileName;
			if (name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0')))
				continue;

			if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
			{
				std::string subDir = dirPath;
				if (!subDir.empty() && subDir.back() != '\\' && subDir.back() != '/')
					subDir.push_back('\\');
				subDir.append(name);
				subDir.push_back('\\');

				std::string subRel = relPrefix;
				subRel.append(name);
				subRel.push_back('\\');

				ScanLooseScriptsRecursive(subDir, subRel, outMeta);
			}
			else if (HasScriptExtension(name))
			{
				std::string relPath = relPrefix;
				relPath.append(name);

				string_path full;
				FS.update_path(full, "$game_scripts$", relPath.c_str());
				xr_strlwr(full);

				SLooseScriptMeta meta{};
				meta.lastWriteTime = (static_cast<u64>(fd.ftLastWriteTime.dwHighDateTime) << 32)
					| static_cast<u64>(fd.ftLastWriteTime.dwLowDateTime);
				meta.fileSize = (static_cast<u64>(fd.nFileSizeHigh) << 32)
					| static_cast<u64>(fd.nFileSizeLow);
				outMeta[full] = meta;
			}
		} while (FindNextFileA(hFind, &fd));

		FindClose(hFind);
	}

	void ScanLooseScripts(std::unordered_map<std::string, SLooseScriptMeta>& outMeta)
	{
		string_path scriptsRoot;
		FS.update_path(scriptsRoot, "$game_scripts$", "");
		if (!scriptsRoot[0])
			return;
		ScanLooseScriptsRecursive(scriptsRoot, std::string(), outMeta);
	}

	bool ReadLooseFileBytes(const char* fullPath, xr_vector<u8>& outBytes)
	{
		outBytes.clear();
		HANDLE hFile = CreateFileA(
			fullPath,
			GENERIC_READ,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
			nullptr,
			OPEN_EXISTING,
			FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
			nullptr);
		if (hFile == INVALID_HANDLE_VALUE)
			return false;

		LARGE_INTEGER sz{};
		bool ok = GetFileSizeEx(hFile, &sz) != FALSE && sz.QuadPart >= 0 && sz.QuadPart <= 64LL * 1024LL * 1024LL;
		if (ok && sz.QuadPart > 0)
		{
			const size_t totalBytes = static_cast<size_t>(sz.QuadPart);
			outBytes.resize(totalBytes);
			size_t totalRead = 0;
			while (totalRead < totalBytes)
			{
				DWORD chunk = 0;
				const DWORD toRead = static_cast<DWORD>(_min<size_t>(totalBytes - totalRead, 16u * 1024u * 1024u));
				if (!ReadFile(hFile, outBytes.data() + totalRead, toRead, &chunk, nullptr) || chunk == 0)
				{
					ok = false;
					break;
				}
				totalRead += chunk;
			}
		}

		CloseHandle(hFile);
		if (!ok)
			outBytes.clear();
		return ok;
	}
}

void CScriptStorage::clear_script_preload_cache()
{
	s_script_preload_cache.clear();
}

void CScriptStorage::preload_scripts()
{
	s_script_preload_cache.clear();
	FS_FileSet fset;
	FS.file_list(fset, "$game_scripts$", FS_ListFiles, "*.script");
	if (fset.empty())
		return;

	std::unordered_map<std::string, SLooseScriptMeta> looseMeta;
	ScanLooseScripts(looseMeta);

	xr_vector<xr_string> paths;
	paths.reserve(fset.size());
	for (const FS_File& f : fset)
	{
		string_path full;
		FS.update_path(full, "$game_scripts$", f.name.c_str());
		xr_strlwr(full);
		paths.emplace_back(full);
	}

	xr_vector<xr_vector<u8>> buffers(paths.size());
	static const int s_preloadThreads = (GetModuleHandleA("usvfs_x64.dll") != nullptr) ? 4 : 8;
	tbb::task_arena preloadArena(s_preloadThreads);
	preloadArena.execute([&]() {
		tbb::parallel_for(tbb::blocked_range<size_t>(0, paths.size(), 16),
			[&](const tbb::blocked_range<size_t>& r)
			{
				for (size_t i = r.begin(); i < r.end(); ++i)
				{
					IReader* rd = FS.r_open(paths[i].c_str());
					if (!rd)
						continue;
					const int len = rd->length();
					if (len > 0)
					{
						buffers[i].resize(static_cast<size_t>(len));
						CopyMemory(buffers[i].data(), rd->pointer(), static_cast<size_t>(len));
					}
					FS.r_close(rd);
				}
			});
	});

	s_script_preload_cache.reserve(paths.size());
	for (size_t i = 0; i < paths.size(); ++i)
	{
		if (buffers[i].empty())
			continue;

		SCachedScript entry{};
		entry.bytes = std::move(buffers[i]);
		auto metaIt = looseMeta.find(paths[i].c_str());
		if (metaIt != looseMeta.end())
		{
			entry.isLoose = true;
			entry.lastWriteTime = metaIt->second.lastWriteTime;
			entry.fileSize = metaIt->second.fileSize;
		}
		s_script_preload_cache.emplace(paths[i].c_str(), std::move(entry));
	}
}

void CScriptStorage::refresh_script_preload_cache()
{
	if (s_script_preload_cache.empty())
	{
		preload_scripts();
		return;
	}

	std::unordered_map<std::string, SLooseScriptMeta> looseMeta;
	ScanLooseScripts(looseMeta);

	// Evict any previously cached loose scripts that were removed from disk
	for (auto it = s_script_preload_cache.begin(); it != s_script_preload_cache.end(); )
	{
		if (it->second.isLoose && looseMeta.find(it->first) == looseMeta.end())
			it = s_script_preload_cache.erase(it);
		else
			++it;
	}

	// Re-read only loose scripts that are new, now override a .db entry, or changed on disk
	for (const auto& kv : looseMeta)
	{
		const std::string& path = kv.first;
		const SLooseScriptMeta& meta = kv.second;

		auto it = s_script_preload_cache.find(path);
		if (it != s_script_preload_cache.end()
			&& it->second.isLoose
			&& it->second.lastWriteTime == meta.lastWriteTime
			&& it->second.fileSize == meta.fileSize)
		{
			continue;
		}

		xr_vector<u8> bytes;
		if (ReadLooseFileBytes(path.c_str(), bytes) && !bytes.empty())
		{
			SCachedScript entry{};
			entry.bytes = std::move(bytes);
			entry.lastWriteTime = meta.lastWriteTime;
			entry.fileSize = meta.fileSize;
			entry.isLoose = true;
			s_script_preload_cache[path] = std::move(entry);
		}
		else if (it != s_script_preload_cache.end())
		{
			// File became empty or unreadable: drop stale cache entry so do_file falls back to FS.r_open
			s_script_preload_cache.erase(it);
		}
	}
}

CScriptStorage::CScriptStorage()
{
	m_current_thread = 0;

#ifdef DEBUG
    m_stack_is_ready		= false;
#endif //-DEBUG

	m_virtual_machine = 0;

#ifdef USE_LUA_STUDIO
#	ifndef USE_DEBUGGER
    STATIC_CHECK( false, Do_Not_Define_USE_LUA_STUDIO_macro_without_USE_DEBUGGER_macro );
#	endif //!USE_DEBUGGER
#endif //-USE_LUA_STUDIO
}

CScriptStorage::~CScriptStorage()
{
	clear_script_preload_cache();
	if (m_virtual_machine)
	{
		lua_close(m_virtual_machine);
		m_virtual_machine = nullptr;
	}
}

extern int luaopen_lua_extensions(lua_State* L, bool IsDebug = false);
extern lua_CFunction luaopen_socket_core_init();
extern void pdebug_init_init(lua_State* L);

void disable_os_funcs(lua_State* L)
{
	lua_getglobal(L, "os");
	lua_pushnil(L);
	lua_setfield(L, -2, "execute");
	lua_pushnil(L);
	lua_setfield(L, -2, "rename");
	lua_pushnil(L);
	lua_setfield(L, -2, "remove");
	lua_pushnil(L);
	lua_setfield(L, -2, "exit");
	lua_pop(L, 1);

	lua_getglobal(L, "io");
	lua_pushnil(L);
	lua_setfield(L, -2, "popen");
	lua_pop(L, 1);
}

bool LoadKernelScriptToGlobal(lua_State* L, const char* name)
{
	string_path FileName;
	xr_string FixedFileName = name;
	//FixedFileName = "kernel\\" + FixedFileName; //When this line is enabled all lua files are not being loaded after loading a game

	if (FS.exist(FileName, "$game_scripts$", FixedFileName.data()))
	{
		int	start = lua_gettop(L);
		IReader* l_tpFileReader = FS.r_open(FileName);
		if (!l_tpFileReader)
			return false;

		string_path NameSpace;
		xr_strcpy(NameSpace, name);

		if (strext(NameSpace))
			*strext(NameSpace) = 0;

		int load_err = luaL_loadbuffer(L, (const char*)l_tpFileReader->pointer(), l_tpFileReader->length(), NameSpace);
		FS.r_close(l_tpFileReader);

		if (load_err)
		{
			lua_settop(L, start);
			return false;
		}
		else
		{
			int errFuncId = -1;
			int	l_iErrorCode = lua_pcall(L, 0, 0, (-1 == errFuncId) ? 0 : errFuncId);
			if (l_iErrorCode)
			{
#ifdef DEBUG
				g_pScriptEngine->print_output(L, name, l_iErrorCode);
#endif
				lua_settop(L, start);
				return false;
			}
		}
	}
	else
	{
		return false;
	}

	return true;
};

BOOL lua_debug = FALSE;

#ifdef USE_LUA_FUNCTOR_CACHE
BOOL lua_use_functor_cache = FALSE;
#endif

static int lua_alife_empty_next(lua_State* L)
{
	lua_pushnil(L);
	return 1;
}

static int lua_alife_snapshot_next(lua_State* L)
{
	const int count = (int)lua_tointeger(L, lua_upvalueindex(3));
	int idx = (int)lua_tointeger(L, lua_upvalueindex(4));
	while (++idx <= count)
	{
		lua_rawgeti(L, lua_upvalueindex(1), idx);
		lua_pushvalue(L, -1);
		lua_rawget(L, lua_upvalueindex(2));
		if (!lua_isnil(L, -1))
		{
			lua_pushinteger(L, idx);
			lua_replace(L, lua_upvalueindex(4));
			return 2;
		}
		lua_pop(L, 2);
	}
	lua_pushinteger(L, count);
	lua_replace(L, lua_upvalueindex(4));
	lua_pushnil(L);
	return 1;
}

static int lua_alife_pairs_impl(lua_State* L, bool skip0)
{
	if (!lua_istable(L, 1))
	{
		lua_pushcfunction(L, lua_alife_empty_next);
		lua_pushnil(L);
		lua_pushnil(L);
		return 3;
	}
	lua_createtable(L, 256, 0);
	const int keys_idx = lua_gettop(L);
	int count = 0;
	lua_pushnil(L);
	while (lua_next(L, 1))
	{
		lua_pop(L, 1);
		if (skip0 && lua_type(L, -1) == LUA_TNUMBER && lua_tonumber(L, -1) == 0.0)
			continue;
		lua_pushvalue(L, -1);
		lua_rawseti(L, keys_idx, ++count);
	}
	lua_pushvalue(L, keys_idx);
	lua_pushvalue(L, 1);
	lua_pushinteger(L, count);
	lua_pushinteger(L, 0);
	lua_pushcclosure(L, lua_alife_snapshot_next, 4);
	lua_pushnil(L);
	lua_pushnil(L);
	return 3;
}

static int lua_alife_pairs(lua_State* L)
{
	return lua_alife_pairs_impl(L, false);
}

static int lua_alife_pairs_skip0(lua_State* L)
{
	return lua_alife_pairs_impl(L, true);
}

void CScriptStorage::reinit()
{
	if (m_virtual_machine)
	{
		lua_close(m_virtual_machine);
		m_virtual_machine = nullptr;
	}

	// Preload all .script files into RAM on first init, and incrementally refresh modified loose scripts on reload
	refresh_script_preload_cache();
	
#ifdef USE_GSC_MEM_ALLOC
    m_virtual_machine = lua_newstate(lua_alloc, NULL);
#else
	m_virtual_machine = luaL_newstate();
#endif //-USE_GSC_MEM_ALLOC
	if (m_virtual_machine)
		luaJIT_gc_udhint(m_virtual_machine); // GC userdata walk hints go to the game state

	if (!m_virtual_machine)
	{
		Msg("! ERROR : Cannot initialize script virtual machine!");
		return;
	}


#ifndef USE_LUAJIT_ONE
	luaL_openlibs(lua());
	if (Core.ParamsData.test(ECoreParams::nojit))
		luaJIT_setmode(lua(), 0, LUAJIT_MODE_ENGINE | LUAJIT_MODE_OFF);
#else // USE_LUAJIT_ONE
    // initialize lua standard library functions    

    luajit::open_lib(lua(), "", luaopen_base);
    luajit::open_lib(lua(), LUA_LOADLIBNAME, luaopen_package);
    luajit::open_lib(lua(), LUA_TABLIBNAME, luaopen_table);
    luajit::open_lib(lua(), LUA_IOLIBNAME, luaopen_io);
    luajit::open_lib(lua(), LUA_OSLIBNAME, luaopen_os);
    luajit::open_lib(lua(), LUA_MATHLIBNAME, luaopen_math);
    luajit::open_lib(lua(), LUA_STRLIBNAME, luaopen_string);
    luajit::open_lib(lua(), LUA_JITLIBNAME, luaopen_jit);
	luajit::open_lib(lua(), LUA_BITLIBNAME, luaopen_bit);
	luajit::open_lib(lua(), LUA_FFILIBNAME, luaopen_ffi);

#ifdef DEBUG
    luajit::open_lib(lua(), LUA_DBLIBNAME, luaopen_debug);
#else //!DEBUG

    if (Core.isDebug())
        luajit::open_lib(lua(), LUA_DBLIBNAME, luaopen_debug);
#endif //-DEBUG

	if (!Core.ParamsData.test(ECoreParams::nojit))
	{
		luajit::open_lib(lua(), LUA_JITLIBNAME, luaopen_jit);
#ifndef DEBUG
		put_function(lua(), opt_lua_binary, sizeof(opt_lua_binary), "jit.opt");
		put_function(lua(), opt_inline_lua_binary, sizeof(opt_lua_binary), "jit.opt_inline");
		dojitopt(lua(), "2");
#endif //!DEBUG
	}

#endif //!USE_LUAJIT_ONE
	bool isDebugEnabled = lua_debug;
	luaopen_lua_extensions(lua(), isDebugEnabled);
	disable_os_funcs(lua());
	lua_register(lua(), "__alife_pairs", lua_alife_pairs);
	lua_register(lua(), "__alife_pairs_skip0", lua_alife_pairs_skip0);

	if (isDebugEnabled)
	{
		Msg("!lua_debug 1, opening socket and initializing LuaPanda");
		LoadKernelScriptToGlobal(lua(), "global.lua");
		LoadKernelScriptToGlobal(lua(), "dynamic_callbacks.lua");

		// Sockets
		luajit::open_lib(lua(), "socket.core", luaopen_socket_core_init());
		bool SocketTest = LoadKernelScriptToGlobal(lua(), "socket.lua");

		// Panda
		if (SocketTest)
		{
			pdebug_init_init(lua());
			LoadKernelScriptToGlobal(lua(), "LuaPanda.lua");
		}
	}
	
	if (Core.ParamsData.test(ECoreParams::_g))
		file_header = file_header_new; //AVO: I get fatal crash at the start if this is used
	else
		file_header = file_header_old;
}

void CScriptStorage::DebuggerAttach()
{
    const char* S = "debugger_attach()";
    shared_str m_script_name = "console command";
    int l_iErrorCode = luaL_loadbuffer(lua(), S, xr_strlen(S), "@console_command");

    if (!l_iErrorCode) {
        l_iErrorCode = lua_pcall(lua(), 0, 0, 0);
        if (l_iErrorCode) {
            print_output(lua(), *m_script_name, l_iErrorCode);
            return;
        }
    }

    print_output(lua(), *m_script_name, l_iErrorCode);
}

int CScriptStorage::vscript_log(ScriptStorage::ELuaMessageType tLuaMessageType, LPCSTR caFormat, va_list marker)
{
#ifndef NO_XRGAME_SCRIPT_ENGINE
#   ifdef DEBUG
        if (!psAI_Flags.test(aiLua) && (tLuaMessageType != ScriptStorage::eLuaMessageTypeError))
            return(0);
#   endif //-DEBUG
#endif //!NO_XRGAME_SCRIPT_ENGINE

	//#ifndef PRINT_CALL_STACK
	//return		(0);
	//#else //PRINT_CALL_STACK
#   ifndef NO_XRGAME_SCRIPT_ENGINE
	//AVO: allow LUA debug prints (i.e.: ai().script_engine().script_log(ScriptStorage::eLuaMessageTypeError, make_string("CWeapon [%s]: cannot access class member Weapon_IsScopeAttached!", object().cNameSect().c_str()).c_str());)
#       ifndef DEBUG

	if (!Core.isDebug())
		return (0);
#       endif //!DEBUG
#       ifndef LUA_DEBUG_PRINT
#           ifdef DEBUG
                if (!psAI_Flags.test(aiLua) && (tLuaMessageType != ScriptStorage::eLuaMessageTypeError))
                    return(0);
#           endif //-DEBUG
#       else //!LUA_DEBUG_PRINT
            if (!psAI_Flags.test(aiLua) && (tLuaMessageType != ScriptStorage::eLuaMessageTypeError))
                return(0);
#       endif //-LUA_DEBUG_PRINT
#endif //-NO_XRGAME_SCRIPT_ENGINE

	LPCSTR S = "", SS = "";
	LPSTR S1;
	string4096 S2;
	switch (tLuaMessageType)
	{
	case ScriptStorage::eLuaMessageTypeInfo:
		{
			S = "* [LUA] ";
			SS = "[INFO]        ";
			break;
		}
	case ScriptStorage::eLuaMessageTypeError:
		{
			S = "! [LUA] ";
			SS = "[ERROR]       ";
			break;
		}
	case ScriptStorage::eLuaMessageTypeMessage:
		{
			S = "~ [LUA] ";
			SS = "[MESSAGE]     ";
			break;
		}
	case ScriptStorage::eLuaMessageTypeHookCall:
		{
			S = "[LUA][HOOK_CALL] ";
			SS = "[CALL]        ";
			break;
		}
	case ScriptStorage::eLuaMessageTypeHookReturn:
		{
			S = "[LUA][HOOK_RETURN] ";
			SS = "[RETURN]      ";
			break;
		}
	case ScriptStorage::eLuaMessageTypeHookLine:
		{
			S = "[LUA][HOOK_LINE] ";
			SS = "[LINE]        ";
			break;
		}
	case ScriptStorage::eLuaMessageTypeHookCount:
		{
			S = "[LUA][HOOK_COUNT] ";
			SS = "[COUNT]       ";
			break;
		}
	case ScriptStorage::eLuaMessageTypeHookTailReturn:
		{
			S = "[LUA][HOOK_TAIL_RETURN] ";
			SS = "[TAIL_RETURN] ";
			break;
		}
	default: NODEFAULT;
	}

	va_list marker_copy;
	va_copy(marker_copy, marker);

	xr_strcpy(S2, S);
	size_t prefix_len = xr_strlen(S);
	S1 = S2 + prefix_len;
	int l_iResult = vsnprintf_s(S1, sizeof(S2) - prefix_len, _TRUNCATE, caFormat, marker);
	Msg("%s", S2);

	xr_strcpy(S2, SS);
	prefix_len = xr_strlen(SS);
	S1 = S2 + prefix_len;
	size_t avail = (sizeof(S2) > prefix_len + 2) ? (sizeof(S2) - prefix_len - 2) : 1;
	vsnprintf_s(S1, avail, _TRUNCATE, caFormat, marker_copy);
	va_end(marker_copy);
	xr_strcat(S2, "\r\n");

#ifdef LUA_DEBUG_PRINT //DEBUG
#	ifndef ENGINE_BUILD
        ai().script_engine().m_output.w(S2,xr_strlen(S2)*sizeof(char));
#	endif //!ENGINE_BUILD
#endif //-LUA_DEBUG_PRINT DEBUG

	return (l_iResult);
	//#endif //-PRINT_CALL_STACK
}

//#ifdef PRINT_CALL_STACK
void CScriptStorage::print_stack()
{
#ifdef DEBUG
    if (!m_stack_is_ready)
        return;

    m_stack_is_ready = false;
#endif //-DEBUG

	lua_State* L = lua();
	lua_Debug l_tDebugInfo;
	for (int i = 0; lua_getstack(L, i, &l_tDebugInfo); ++i)
	{
		lua_getinfo(L, "nSlu", &l_tDebugInfo);
		if (!l_tDebugInfo.name)
		{
			script_log_no_stack(ScriptStorage::eLuaMessageTypeError, "%2d : [%s] %s(%d) : %s", i, l_tDebugInfo.what,
			                    l_tDebugInfo.short_src, l_tDebugInfo.currentline, "");
			//script_log(ScriptStorage::eLuaMessageTypeError, "%2d : [%s] %s(%d) : %s", i, l_tDebugInfo.what, l_tDebugInfo.short_src, l_tDebugInfo.currentline, "");
		}
		else
		{
			if (!xr_strcmp(l_tDebugInfo.what, "C"))
			{
				script_log_no_stack(ScriptStorage::eLuaMessageTypeError, "%2d : [C  ] %s", i, l_tDebugInfo.name);
				//script_log(ScriptStorage::eLuaMessageTypeError, "%2d : [C  ] %s", i, l_tDebugInfo.name);
			}
			else
			{
				script_log_no_stack(ScriptStorage::eLuaMessageTypeError, "%2d : [%s] %s(%d) : %s", i, l_tDebugInfo.what,
				                    l_tDebugInfo.short_src, l_tDebugInfo.currentline, l_tDebugInfo.name);
				//script_log(ScriptStorage::eLuaMessageTypeError, "%2d : [%s] %s(%d) : %s", i, l_tDebugInfo.what, l_tDebugInfo.short_src, l_tDebugInfo.currentline, l_tDebugInfo.name);
			}
		}
	}
}

//#endif //-PRINT_CALL_STACK

//AVO: added to stop duplicate stack output prints in log
int __cdecl CScriptStorage::script_log_no_stack(ScriptStorage::ELuaMessageType tLuaMessageType, LPCSTR caFormat, ...)
{
	va_list marker;
	va_start(marker, caFormat);
	int result = vscript_log(tLuaMessageType, caFormat, marker);
	va_end(marker);
	return result;
}

//-AVO

int __cdecl CScriptStorage::script_log(ScriptStorage::ELuaMessageType tLuaMessageType, LPCSTR caFormat, ...)
{
	va_list marker;
	va_start(marker, caFormat);
	int result = vscript_log(tLuaMessageType, caFormat, marker);
	va_end(marker);

	static bool reenterability = false;
	if (!reenterability)
	{
		reenterability = true;
		if (tLuaMessageType == ScriptStorage::eLuaMessageTypeError)
			ai().script_engine().print_stack();
		reenterability = false;
	}

	// #ifdef PRINT_CALL_STACK
	// #	ifndef ENGINE_BUILD
	//     static bool	reenterability = false;
	//     if (!reenterability)
	//     {
	//         reenterability = true;
	//         if (eLuaMessageTypeError == tLuaMessageType)
	//             ai().script_engine().print_stack();
	//         reenterability = false;
	//     }
	// #	endif //!ENGINE_BUILD
	// #endif //-PRINT_CALL_STACK

	return (result);
}

bool CScriptStorage::parse_namespace(LPCSTR caNamespaceName, LPSTR b, u32 const b_size, LPSTR c, u32 const c_size)
{
	*b = 0;
	*c = 0;
	LPSTR S2;
	STRCONCAT(S2, caNamespaceName);
	LPSTR S = S2;
	for (int i = 0;; ++i)
	{
		if (!xr_strlen(S))
		{
			script_log(ScriptStorage::eLuaMessageTypeError, "the namespace name %s is incorrect!", caNamespaceName);
			return (false);
		}
		LPSTR S1 = strchr(S, '.');
		if (S1)
			*S1 = 0;

		if (i)
			xr_strcat(b, b_size, "{");
		xr_strcat(b, b_size, S);
		xr_strcat(b, b_size, "=");
		if (i)
			xr_strcat(c, c_size, "}");
		if (S1)
			S = ++S1;
		else
			break;
	}

	return (true);
}

bool CScriptStorage::load_buffer(lua_State* L, LPCSTR caBuffer, size_t tSize, LPCSTR caScriptName,
                                 LPCSTR caNameSpaceName)
{
	int l_iErrorCode;
	if (caNameSpaceName && xr_strcmp("_G", caNameSpaceName))
	{
		string512 insert, a, b;

		LPCSTR header = file_header;

		if (!parse_namespace(caNameSpaceName, a, sizeof(a), b, sizeof(b)))
			return (false);

		xr_sprintf(insert, header, caNameSpaceName, a, b);
		size_t const str_len = xr_strlen(insert);
		size_t const total_size = str_len + tSize;
		LPSTR script = 0;
		bool dynamic_allocation = false;

		__try
		{
			if (total_size < 768 * 1024)
				script = (LPSTR)_alloca(total_size);
			else
			{
#ifdef DEBUG
                script = (LPSTR)Memory.mem_alloc(total_size, "lua script file");
#else //!DEBUG
				script = (LPSTR)Memory.mem_alloc(total_size);
#endif //-DEBUG
				dynamic_allocation = true;
			}
		}
		__except (GetExceptionCode() == STATUS_STACK_OVERFLOW)
		{
			int errcode = _resetstkoflw();
			R_ASSERT2(errcode, "Could not reset the stack after \"Stack overflow\" exception!");
#ifdef DEBUG
            script					= (LPSTR)Memory.mem_alloc(total_size, "lua script file (after exception)");
#else //#ifdef DEBUG
			script = (LPSTR)Memory.mem_alloc(total_size);
#endif //#ifdef DEBUG
			dynamic_allocation = true;
		};

		CopyMemory(script, insert, str_len);
		if (tSize > 0)
			CopyMemory(script + str_len, caBuffer, tSize);

		l_iErrorCode = luaL_loadbuffer(L, script, total_size, caScriptName);

		if (dynamic_allocation)
			xr_free(script);
	}
	else
	{
		//		try
		{
			l_iErrorCode = luaL_loadbuffer(L, caBuffer, tSize, caScriptName);
		}
		//		catch(...) {
		//			l_iErrorCode= LUA_ERRSYNTAX;
		//		}
	}

	if (l_iErrorCode)
	{
//#ifdef DEBUG
		if (Core.isDebug()) print_output(L,caScriptName,l_iErrorCode);
//#endif //-DEBUG
		on_error(L);
		return (false);
	}
	return (true);
}

xr_unordered_map<xr_string, xr_set<xr_string>> unlocalizers;
bool unlocalizerPassed = false;

static xr_string join_list(const xr_vector<xr_string>& items_vec, xr_string delim = "\n") {
	xr_string ret;
	for (const auto& i : items_vec) {
		if (!ret.empty()) {
			ret += delim;
		}
		ret += i;
	}
	return ret;
};

static bool unlocalRegex(xr_set<xr_string>& unlocals, xr_string& s, const std::regex& pattern, const int group, const xr_string& replacement) {
	if (std::regex_match(s, pattern)) {
		//Msg("matching local function pattern");
		std::smatch match;
		std::regex_search(s, match, pattern);
		xr_string variable = std::string(match[group]).c_str();
		if (unlocals.find(variable) != unlocals.end()) {
			Msg("[unlocalRegex] found variable %s to unlocal", variable.c_str());
			s = std::regex_replace(s, pattern, replacement);
			return true;
		}
	} else {
		return false;
	}
	return false;
};

// Replaces legacy `for <var> = [0|1], 6553[4|5] do` scans with snapshot-backed server_objects_registry
// iteration so Lua scripts automatically visit expanded u32 object IDs (>= 65536) in O(N_alive).
// Skips Lua comments and string literals, preserves exact line count, excludes non-alife `level:object`
// receivers, and uses snapshot iterators (__alife_pairs / __alife_pairs_skip0) to avoid pairs() rehash UB.
static size_t lua_match_long_bracket_open(const xr_string& s, size_t pos, size_t& eq_count)
{
	if (pos >= s.size() || s[pos] != '[')
		return 0;
	size_t j = pos + 1;
	while (j < s.size() && s[j] == '=')
		++j;
	if (j < s.size() && s[j] == '[')
	{
		eq_count = j - (pos + 1);
		return j - pos + 1;
	}
	return 0;
}

static size_t lua_skip_long_bracket(const xr_string& s, size_t pos, size_t eq_count)
{
	const size_t n = s.size();
	while (pos < n)
	{
		if (s[pos] == ']')
		{
			size_t j = pos + 1;
			size_t eq = 0;
			while (j < n && s[j] == '=' && eq < eq_count)
			{
				++j;
				++eq;
			}
			if (eq == eq_count && j < n && s[j] == ']')
				return j + 1;
		}
		++pos;
	}
	return n;
}

static bool lua_is_excluded_object_receiver(const std::string& receiver)
{
	size_t b = 0;
	size_t e = receiver.size();
	while (b < e && (receiver[b] == ' ' || receiver[b] == '\t')) ++b;
	while (e > b && (receiver[e - 1] == ' ' || receiver[e - 1] == '\t')) --e;
	std::string trimmed = receiver.substr(b, e - b);
	if (trimmed == "level" || trimmed.find("level.") != std::string::npos || trimmed.find("db.") == 0)
		return true;
	return false;
}

static bool lua_rewrite_65534_code_segment(std::string& seg)
{
	if (seg.find("6553") == std::string::npos)
		return false;

	static const std::regex loopWithObjectInit(
		R"((^|[\r\n])([ \t]*)for\s+([_a-zA-Z][_a-zA-Z0-9]*)\s*=\s*([01])\s*,\s*6553[45]\b\s*do([ \t]*[\r\n]+)[ \t]*local\s+([_a-zA-Z][_a-zA-Z0-9]*)\s*=\s*([^\r\n:]+):object\s*\(\s*\3\s*\))"
	);
	static const std::regex legacyLoop(
		R"(\bfor\s+([_a-zA-Z][_a-zA-Z0-9]*)\s*=\s*([01])\s*,\s*6553[45]\b\s*do\b)"
	);

	bool replaced = false;

	{
		std::string out;
		out.reserve(seg.size());
		size_t last = 0;
		for (auto it = std::sregex_iterator(seg.begin(), seg.end(), loopWithObjectInit), end = std::sregex_iterator(); it != end; ++it)
		{
			const std::smatch& m = *it;
			if (lua_is_excluded_object_receiver(m[7].str()))
				continue;
			out.append(seg, last, (size_t)m.position() - last);
			const char* helper = (m[4].str() == "0") ? "__alife_pairs" : "__alife_pairs_skip0";
			out += m[1].str();
			out += m[2].str();
			out += "for ";
			out += m[3].str();
			out += ", ";
			out += m[6].str();
			out += " in ";
			out += helper;
			out += "(server_objects_registry) do";
			out += m[5].str();
			last = (size_t)m.position() + (size_t)m.length();
			replaced = true;
		}
		if (replaced)
		{
			out.append(seg, last, seg.size() - last);
			seg.swap(out);
		}
	}

	if (seg.find("6553") != std::string::npos)
	{
		std::string out;
		out.reserve(seg.size());
		size_t last = 0;
		bool local_replaced = false;
		for (auto it = std::sregex_iterator(seg.begin(), seg.end(), legacyLoop), end = std::sregex_iterator(); it != end; ++it)
		{
			const std::smatch& m = *it;
			out.append(seg, last, (size_t)m.position() - last);
			const char* helper = (m[2].str() == "0") ? "__alife_pairs" : "__alife_pairs_skip0";
			out += "for ";
			out += m[1].str();
			out += ", __alife_se_obj in ";
			out += helper;
			out += "(server_objects_registry) do";
			last = (size_t)m.position() + (size_t)m.length();
			local_replaced = true;
		}
		if (local_replaced)
		{
			out.append(seg, last, seg.size() - last);
			seg.swap(out);
			replaced = true;
		}
	}

	return replaced;
}

static bool LuaReplace65534Loop(xr_string& script)
{
	if (script.find("6553") == xr_string::npos)
		return false;

	const size_t n = script.size();
	xr_string result;
	result.reserve(n + 64);

	bool any_replaced = false;
	size_t i = 0;
	size_t code_start = 0;

	auto flush_code = [&](size_t code_end)
	{
		if (code_end <= code_start)
			return;
		std::string seg(script.data() + code_start, code_end - code_start);
		if (lua_rewrite_65534_code_segment(seg))
			any_replaced = true;
		result.append(seg.data(), seg.size());
	};

	while (i < n)
	{
		const char c = script[i];
		if (c == '-' && i + 1 < n && script[i + 1] == '-')
		{
			flush_code(i);
			size_t comment_start = i;
			i += 2;
			size_t eq_count = 0;
			size_t open_len = lua_match_long_bracket_open(script, i, eq_count);
			if (open_len > 0)
			{
				i = lua_skip_long_bracket(script, i + open_len, eq_count);
			}
			else
			{
				while (i < n && script[i] != '\n' && script[i] != '\r')
					++i;
			}
			result.append(script.data() + comment_start, i - comment_start);
			code_start = i;
			continue;
		}
		if (c == '"' || c == '\'')
		{
			flush_code(i);
			size_t str_start = i;
			char quote = c;
			++i;
			while (i < n && script[i] != quote)
			{
				if (script[i] == '\\' && i + 1 < n)
					i += 2;
				else if (script[i] == '\n')
					break;
				else
					++i;
			}
			if (i < n && script[i] == quote)
				++i;
			result.append(script.data() + str_start, i - str_start);
			code_start = i;
			continue;
		}
		if (c == '[')
		{
			size_t eq_count = 0;
			size_t open_len = lua_match_long_bracket_open(script, i, eq_count);
			if (open_len > 0)
			{
				flush_code(i);
				size_t str_start = i;
				i = lua_skip_long_bracket(script, i + open_len, eq_count);
				result.append(script.data() + str_start, i - str_start);
				code_start = i;
				continue;
			}
		}
		++i;
	}
	flush_code(n);

	if (any_replaced)
		script.swap(result);

	return any_replaced;
}

BOOL lua_65534_loop_replacement = TRUE;

bool CScriptStorage::do_file(LPCSTR caScriptName, LPCSTR caNameSpaceName)
{
	if (!unlocalizerPassed) {
		auto file_list = FS.file_list_open("$game_config$", "unlocalizers\\", FS_RootOnly | FS_ListFiles);
		if (!file_list) {
			unlocalizerPassed = true;
		} else {
			xr_string id;
			auto i = file_list->begin();
			auto e = file_list->end();
			for (; i != e; ++i)
			{
				u32 length = xr_strlen(*i);

				if (!((length >= 4) &&
					((*i)[length - 4] == '.') &&
					((*i)[length - 3] == 'l') &&
					((*i)[length - 2] == 't') &&
					((*i)[length - 1] == 'x')))
					continue;

				id.assign(*i, length - 4);

				string_path file_name;
				FS.update_path(file_name, "$game_config$", (xr_string("unlocalizers\\") + id).c_str());
				xr_strcat(file_name, ".ltx");

				Msg("opening file %s", file_name);
				auto config = xr_new<CInifile>(file_name);

				typedef CInifile::Root sections_type;
				sections_type& sections = config->sections();

				sections_type::const_iterator i = sections.begin();
				sections_type::const_iterator e = sections.end();
				for (; i != e; ++i)
				{
					auto sectionName = xr_string((*i).Name.c_str()).ToLowerCase();
					if (unlocalizers.find(sectionName) == unlocalizers.end()) {

						// construct set that contains top level variables to delocalize by section name
						unlocalizers[sectionName].clear();
						Msg("creating unlocalizer for script %s", sectionName.c_str());
					}
					auto& data = (*i).Data;
					for (auto& item : data) {
						unlocalizers[sectionName].insert(xr_string(item.first.c_str()));
						Msg("adding variable %s for unlocalizer for script %s", item.first.c_str(), sectionName.c_str());
					}
				}
				xr_delete(config);
			}
			FS.file_list_close(file_list);
			unlocalizerPassed = true;
		}
	}
	int start = lua_gettop(lua());
	string_path l_caLuaFileName;
	IReader* l_tpFileReader = nullptr;
	IReader cachedReader(nullptr, 0);
	bool fromPreloadCache = false;
	if (!s_script_preload_cache.empty())
	{
		string_path lowerScript;
		xr_strcpy(lowerScript, sizeof(lowerScript), caScriptName);
		xr_strlwr(lowerScript);
		auto it = s_script_preload_cache.find(lowerScript);
		if (it != s_script_preload_cache.end())
		{
			// Keep script bytes resident across VM reinits (save loads / quickloads) without copying or erasing
			cachedReader = IReader(it->second.bytes.data(), static_cast<int>(it->second.bytes.size()));
			l_tpFileReader = &cachedReader;
			fromPreloadCache = true;
		}
	}
	if (!l_tpFileReader)
		l_tpFileReader = FS.r_open(caScriptName);

	if (!l_tpFileReader)
	{
		script_log(eLuaMessageTypeError, "Cannot open file \"%s\"", caScriptName);
		return (false);
	}

	// Unlocalize variables in the script defined by unlocalizers map
	auto scriptContents = static_cast<LPCSTR>(l_tpFileReader->pointer());
	auto scriptLength = (size_t)l_tpFileReader->length();
	bool unlocalPerformed = false;
	bool Lua65534LoopReplaced = false;
	xr_string loweredNameSpaceName = caNameSpaceName;
	loweredNameSpaceName = loweredNameSpaceName.ToLowerCase();
	const bool needsUnlocal = (unlocalizers.find(loweredNameSpaceName) != unlocalizers.end());
	const bool mayHave65534 = lua_65534_loop_replacement &&
		(std::string_view(scriptContents, scriptLength).find("6553") != std::string_view::npos);

	xr_string rewriteResult;
	if (needsUnlocal || mayHave65534)
		rewriteResult.assign(scriptContents, scriptLength);

	if (needsUnlocal) {
		Msg("found script %s in unlocalizers data", caNameSpaceName);

		// Get contents of the script file and split by lines
		xr_vector<xr_string> tokens;
		std::stringstream stringStream(std::string(rewriteResult.c_str()));
		xr_string line;
		tokens.clear();
		while (std::getline(stringStream, line)) {
			tokens.push_back(line);
		}

		// Iterate lines and unlocalize variables
		auto& unlocals = unlocalizers[loweredNameSpaceName];

		static const std::regex s_localFuncPattern(R"((^local)([\t ]+)(function)([\t ]+)([_a-zA-Z].*)([\t ]*)(\(.*$))");
		static const std::regex s_localVarPattern(R"((^local)([\t ]+)(.*))");
		static const std::regex s_stripCommentPattern(R"((.*)--.*)");
		static const std::regex s_splitCommentPattern(R"((.*)(--.*))");

		for (auto& s : tokens) {
			trim(s, "\n\r");
			// Fast reject: unlocalizer only ever transforms top-level lines starting with "local"
			if (s.size() < 6 || strncmp(s.c_str(), "local", 5) != 0 || (s[5] != ' ' && s[5] != '\t')) {
				continue;
			}

			//local function x(a,b,c)
			if (unlocalRegex(unlocals, s, s_localFuncPattern, 5, "$3$4$5$6$7")) {
				unlocalPerformed = true;
				continue;
			}

			//local a = ...
			//local a
			//local a,b,c = ... (if one of a,b,c is in unlocalizers list - all of them will be unlocalized)
			//local x; local y; - unsupported yet
			if (std::regex_match(s, s_localVarPattern)) {
				std::smatch match;
				std::regex_search(s, match, s_localVarPattern);
				xr_string m = std::string(match[3]).c_str();

				// strip comments
				if (std::regex_match(m, s_stripCommentPattern)) {
					std::smatch noncomments;
					std::regex_search(m, noncomments, s_stripCommentPattern);
					m = std::string(noncomments[1]).c_str();
				}

				auto variablesAndValues = m.SplitStringLimit("=", 1);
				bool hasValue = variablesAndValues.size() > 1;
				auto variables = variablesAndValues[0].SplitStringMulti(",");
				for (auto v : variables) {
					trim(v);
					if (unlocals.find(v) != unlocals.end()) {
						unlocalPerformed = true;
						Msg("found variable %s to unlocal", v.c_str());
						s = std::regex_replace(s, s_localVarPattern, "$3");
						if (!hasValue) {
							// strip comments
							if (std::regex_match(s, s_splitCommentPattern)) {
								std::smatch noncomments;
								std::regex_search(s, noncomments, s_splitCommentPattern);
								s = xr_string((std::string(noncomments[1]) + "= nil " + std::string(noncomments[2])).c_str());
							} else {
								s += " = nil";
							}
						}
						break;
					}
				}
			}
		}

		// Store result back
		rewriteResult = join_list(tokens);
	}

	// Replace legacy 65534/65535 loops with server_objects_registry iteration
	if (mayHave65534)
	{
		Lua65534LoopReplaced = LuaReplace65534Loop(rewriteResult);
		if (Lua65534LoopReplaced)
			Msg("[LuaReplace65534Loop] Replaced in script %s", caNameSpaceName);
	}

	strconcat(sizeof(l_caLuaFileName), l_caLuaFileName, "@", caScriptName);

	bool bufferLoaded = false;
	if (unlocalPerformed || Lua65534LoopReplaced) {
		bufferLoaded = load_buffer(lua(), rewriteResult.c_str(), rewriteResult.length(), l_caLuaFileName, caNameSpaceName);
	} else {
		l_tpFileReader->rewind();
		bufferLoaded = load_buffer(lua(), static_cast<LPCSTR>(l_tpFileReader->pointer()), (size_t)l_tpFileReader->length(), l_caLuaFileName, caNameSpaceName);
	}

	if (!bufferLoaded)
	{
		//		VERIFY		(lua_gettop(lua()) >= 4);
		//		lua_pop		(lua(),4);
		//		VERIFY		(lua_gettop(lua()) == start - 3);
		lua_settop(lua(), start);
		if (!fromPreloadCache)
			FS.r_close(l_tpFileReader);
		return (false);
	}
	if (!fromPreloadCache)
		FS.r_close(l_tpFileReader);

	int errFuncId = -1;
#ifdef USE_DEBUGGER
#	ifndef USE_LUA_STUDIO
    if( ai().script_engine().debugger() )
        errFuncId = ai().script_engine().debugger()->PrepareLua(lua());
#	endif // #ifndef USE_LUA_STUDIO
#endif // #ifdef USE_DEBUGGER
	if (0) //.
	{
		for (int i = 0; lua_type(lua(), -i - 1); i++)
			Msg("%2d : %s", -i - 1, lua_typename(lua(), lua_type(lua(), -i - 1)));
	}

	// because that's the first and the only call of the main chunk - there is no point to compile it
	//	luaJIT_setmode	(lua(),0,LUAJIT_MODE_ENGINE|LUAJIT_MODE_OFF);						// Oles
	int l_iErrorCode = lua_pcall(lua(), 0, 0, (-1 == errFuncId) ? 0 : errFuncId); // new_Andy
	//	luaJIT_setmode	(lua(),0,LUAJIT_MODE_ENGINE|LUAJIT_MODE_ON);						// Oles

#ifdef USE_DEBUGGER
#	ifndef USE_LUA_STUDIO
    if( ai().script_engine().debugger() )
        ai().script_engine().debugger()->UnPrepareLua(lua(),errFuncId);
#	endif // #ifndef USE_LUA_STUDIO
#endif // #ifdef USE_DEBUGGER
	if (l_iErrorCode)
	{
//#ifdef DEBUG
		if (Core.isDebug()) print_output(lua(),caScriptName,l_iErrorCode);
//#endif
		on_error(lua());
		lua_settop(lua(), start);
		return (false);
	}

	return (true);
}

bool CScriptStorage::load_file_into_namespace(LPCSTR caScriptName, LPCSTR caNamespaceName)
{
	int start = lua_gettop(lua());
	if (!do_file(caScriptName, caNamespaceName))
	{
		Msg("! [ERROR] --- Failed to load script %s", caNamespaceName);
		lua_settop(lua(), start);
		return (false);
	}
	VERIFY(lua_gettop(lua()) == start);
	return (true);
}

bool CScriptStorage::namespace_loaded(LPCSTR N, bool remove_from_stack)
{
	int start = lua_gettop(lua());
	lua_pushstring(lua(), "_G");
	lua_rawget(lua(), LUA_GLOBALSINDEX);
	string256 S2;
	xr_strcpy(S2, N);
	LPSTR S = S2;
	for (;;)
	{
		if (!xr_strlen(S))
		{
			VERIFY(lua_gettop(lua()) >= 1);
			lua_pop(lua(), 1);
			VERIFY(start == lua_gettop(lua()));
			return (false);
		}
		LPSTR S1 = strchr(S, '.');
		if (S1)
			*S1 = 0;
		lua_pushstring(lua(), S);
		lua_rawget(lua(), -2);
		if (lua_isnil(lua(), -1))
		{
			//			lua_settop		(lua(),0);
			VERIFY(lua_gettop(lua()) >= 2);
			lua_pop(lua(), 2);
			VERIFY(start == lua_gettop(lua()));
			return (false); //	there is no namespace!
		}
		else if (!lua_istable(lua(), -1))
		{
			//				lua_settop	(lua(),0);
			VERIFY(lua_gettop(lua()) >= 1);
			lua_pop(lua(), 1);
			VERIFY(start == lua_gettop(lua()));
			FATAL(" Error : the namespace name is already being used by the non-table object!\n");
			return (false);
		}
		lua_remove(lua(), -2);
		if (S1)
			S = ++S1;
		else
			break;
	}
	if (!remove_from_stack)
	{
		VERIFY(lua_gettop(lua()) == start + 1);
	}
	else
	{
		VERIFY(lua_gettop(lua()) >= 1);
		lua_pop(lua(), 1);
		VERIFY(lua_gettop(lua()) == start);
	}
	return (true);
}

bool CScriptStorage::object(LPCSTR identifier, int type)
{
	int start = lua_gettop(lua());

	// Direct O(1) raw lookup on the namespace table. Only fall back to linear lua_next
	// when the key looks numeric (preserving legacy stringified numeric key matching);
	// missing optional callbacks return false in O(1) instead of scanning all of _G.
	if (lua_istable(lua(), -1))
	{
		lua_pushstring(lua(), identifier);
		const char first = identifier[0];
		const bool numeric_identifier = (first >= '0' && first <= '9') ||
			first == '-' || lua_isnumber(lua(), -1) != 0;
		lua_rawget(lua(), -2);
		const bool found = type != LUA_TNIL && lua_type(lua(), -1) == type;
		if (found || !numeric_identifier)
		{
			lua_pop(lua(), 2);
			VERIFY(lua_gettop(lua()) == start - 1);
			return found;
		}
		lua_pop(lua(), 1);
	}

	// Fallback for numeric keys or non-table values
	lua_pushnil(lua());
	while (lua_next(lua(), -2))
	{
		if (lua_type(lua(), -1) == type)
		{
			const int key_type = lua_type(lua(), -2);
			if (key_type == LUA_TSTRING)
			{
				const char* key_str = lua_tostring(lua(), -2);
				if (key_str && !xr_strcmp(identifier, key_str))
				{
					VERIFY(lua_gettop(lua()) >= 3);
					lua_pop(lua(), 3);
					VERIFY(lua_gettop(lua()) == start - 1);
					return (true);
				}
			}
			else if (key_type == LUA_TNUMBER)
			{
				// Copy numeric key before lua_tostring() so lua_next() key is not mutated in-place
				lua_pushvalue(lua(), -2);
				const char* key_str = lua_tostring(lua(), -1);
				const bool matched = key_str && !xr_strcmp(identifier, key_str);
				lua_pop(lua(), 1);
				if (matched)
				{
					VERIFY(lua_gettop(lua()) >= 3);
					lua_pop(lua(), 3);
					VERIFY(lua_gettop(lua()) == start - 1);
					return (true);
				}
			}
		}
		lua_pop(lua(), 1);
	}
	VERIFY(lua_gettop(lua()) >= 1);
	lua_pop(lua(), 1);
	VERIFY(lua_gettop(lua()) == start - 1);
	return (false);
}

bool CScriptStorage::object(LPCSTR namespace_name, LPCSTR identifier, int type)
{
	int start = lua_gettop(lua());
	if (xr_strlen(namespace_name) && !namespace_loaded(namespace_name, false))
	{
		VERIFY(lua_gettop(lua()) == start);
		return (false);
	}
	bool result = object(identifier, type);
	VERIFY(lua_gettop(lua()) == start);
	return (result);
}

::luabind::object CScriptStorage::name_space(LPCSTR namespace_name)
{
	string256 S1;
	xr_strcpy(S1, namespace_name);
	LPSTR S = S1;
	::luabind::object lua_namespace = ::luabind::get_globals(lua());
	for (;;)
	{
		if (!xr_strlen(S))
			return (lua_namespace);
		LPSTR I = strchr(S, '.');
		if (!I)
			return (lua_namespace[S]);
		*I = 0;
		lua_namespace = lua_namespace[S];
		S = I + 1;
	}
}



struct raii_guard : private xray::noncopyable
{
	int m_error_code;
	LPCSTR const& m_error_description;

	raii_guard(int error_code, LPCSTR const& m_description) : m_error_code(error_code),
	                                                          m_error_description(m_description)
	{
	}

	~raii_guard()
	{
#ifdef DEBUG
        bool lua_studio_connected = !!ai().script_engine().debugger();
        if (!lua_studio_connected)
#endif //-DEBUG
		{
#ifdef DEBUG
            static bool const break_on_assert	= Core.ParamsData.test(ECoreParams::break_on_assert);
#else //!DEBUG
			static bool const break_on_assert = false; //Alundaio: Can't get a proper stack trace with this enabled
#endif //-DEBUG
			if (!m_error_code)
				return;

			if (break_on_assert)
				R_ASSERT2(!m_error_code, m_error_description);
			else
				Msg("! [SCRIPT ERROR]: %s", m_error_description);
		}
	}
}; //-struct raii_guard

bool CScriptStorage::print_output(lua_State* L, LPCSTR caScriptFileName, int iErorCode)
{
	if (iErorCode)
		print_error(L, iErorCode);

	LPCSTR S = "see call_stack for details!";

	raii_guard guard(iErorCode, S);

	if (!lua_isstring(L, -1))
		return (false);

	S = lua_tostring(L, -1);
	if (!xr_strcmp(S, "cannot resume dead coroutine"))
	{
		VERIFY2("Please do not return any values from main!!!", caScriptFileName);
#ifdef USE_DEBUGGER
#	ifndef USE_LUA_STUDIO
        if(ai().script_engine().debugger() && ai().script_engine().debugger()->Active() ){
            ai().script_engine().debugger()->Write(S);
            ai().script_engine().debugger()->ErrorBreak();
        }
#	endif //!USE_LUA_STUDIO
#endif //-USE_DEBUGGER
	}
	else
	{
		if (!iErorCode)
			script_log(ScriptStorage::eLuaMessageTypeInfo, "Output from %s", caScriptFileName);
		script_log(iErorCode ? ScriptStorage::eLuaMessageTypeError : ScriptStorage::eLuaMessageTypeMessage, "%s", S);
#ifdef USE_DEBUGGER
#	ifndef USE_LUA_STUDIO
        if (ai().script_engine().debugger() && ai().script_engine().debugger()->Active()) {
            ai().script_engine().debugger()->Write		(S);
            ai().script_engine().debugger()->ErrorBreak	();
        }
#	endif //!USE_LUA_STUDIO
#endif //-USE_DEBUGGER
	}
	return (true);
}

void CScriptStorage::print_error(lua_State* L, int iErrorCode)
{
	switch (iErrorCode)
	{
	case LUA_ERRRUN:
		{
			script_log(ScriptStorage::eLuaMessageTypeError, "SCRIPT RUNTIME ERROR");
			break;
		}
	case LUA_ERRMEM:
		{
			script_log(ScriptStorage::eLuaMessageTypeError, "SCRIPT ERROR (memory allocation)");
			break;
		}
	case LUA_ERRERR:
		{
			script_log(ScriptStorage::eLuaMessageTypeError, "SCRIPT ERROR (while running the error handler function)");
			break;
		}
	case LUA_ERRFILE:
		{
			script_log(ScriptStorage::eLuaMessageTypeError, "SCRIPT ERROR (while running file)");
			break;
		}
	case LUA_ERRSYNTAX:
		{
			script_log(ScriptStorage::eLuaMessageTypeError, "SCRIPT SYNTAX ERROR");
			break;
		}
	case LUA_YIELD:
		{
			script_log(ScriptStorage::eLuaMessageTypeInfo, "Thread is yielded");
			break;
		}
	default: NODEFAULT;
	}
}

#ifdef LUA_DEBUG_PRINT //DEBUG
void CScriptStorage::flush_log()
{
    string_path			log_file_name;
    strconcat           (sizeof(log_file_name),log_file_name,Core.ApplicationName,"_",Core.UserName,"_lua.log");
    FS.update_path      (log_file_name,"$logs$",log_file_name);
    m_output.save_to	(log_file_name);
}
#endif //-LUA_DEBUG_PRINT DEBUG

int CScriptStorage::error_log(LPCSTR format, ...)
{
	va_list marker;
	va_start(marker, format);

	LPCSTR S = "! [LUA][ERROR] ";
	string4096 S2;
	xr_strcpy(S2, S);
	size_t const prefix_len = xr_strlen(S);

	int result = vsnprintf_s(S2 + prefix_len, sizeof(S2) - prefix_len, _TRUNCATE, format, marker);
	va_end(marker);

	Msg("%s", S2);

	return (result);
}
