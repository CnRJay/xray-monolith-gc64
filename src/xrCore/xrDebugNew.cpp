#include "stdafx.h"
#pragma hdrstop

#include "xrdebug.h"
#include "os_clipboard.h"

#include <sal.h>
#include <dxerr.h>

#pragma warning(push)
#pragma warning(disable:4995)
#include <malloc.h>
#include <direct.h>
#pragma warning(pop)

#include "../build_config_defines.h"

extern bool shared_str_initialized;

#ifdef __BORLANDC__
# include "d3d9.h"
# include "d3dx9.h"
# include "D3DX_Wrapper.h"
# pragma comment(lib,"EToolsB.lib")
# define DEBUG_INVOKE DebugBreak()
static BOOL bException = TRUE;
# define USE_BUG_TRAP
#else
#ifndef NO_BUG_TRAP
# define USE_BUG_TRAP
#endif //-!NO_BUG_TRAP
# define DEBUG_INVOKE __asm int 3
static BOOL bException = FALSE;
#endif

#ifndef USE_BUG_TRAP
# include <exception>
#endif

#ifndef _M_AMD64
# ifndef __BORLANDC__
# pragma comment(lib,"dxerr.lib")
# endif
#endif

#include <dbghelp.h> // MiniDump flags

#ifdef USE_BUG_TRAP
# include <BugTrap/source/BugTrap.h> // for BugTrap functionality
#ifndef __BORLANDC__
# pragma comment(lib,"BugTrap.lib") // Link to ANSI DLL
#else
# pragma comment(lib,"BugTrapB.lib") // Link to ANSI DLL
#endif
#endif // USE_BUG_TRAP

#include <new.h> // for _set_new_mode
#include <signal.h> // for signals

#ifdef NO_BUG_TRAP //DEBUG
# define USE_OWN_ERROR_MESSAGE_WINDOW
#else
# define USE_OWN_MINI_DUMP
#endif //-NO_BUG_TRAP //DEBUG

XRCORE_API xrDebug Debug;

static bool error_after_dialog = false;

namespace crash_saving
{
    void (*save_impl)() = nullptr;
	BOOL enabled = TRUE;

    void save()
    {
        if (enabled && save_impl != nullptr)
        {
            (*save_impl)();
        }
    }
}

// demonized: print stack trace
#include <Windows.h>
#include <tlhelp32.h>
#include <dbghelp.h>
#include <vector>
#include "mezz_stringbuffer.h"
#include "../3rd party/stackwalker/include/StackWalker.h"
class xr_StackWalker : public StackWalker {
public:
    xr_StackWalker() : StackWalker(StackWalker::StackWalkOptions::RetrieveSymbol
        | StackWalker::StackWalkOptions::RetrieveLine
        | StackWalker::StackWalkOptions::RetrieveModuleInfo
        | StackWalker::StackWalkOptions::SymBuildPath
    ) {}
protected:    
    virtual void OnLoadModule(LPCSTR /*img*/, LPCSTR /*mod*/, DWORD64 /*baseAddr*/, DWORD /*size*/, DWORD /*result*/, LPCSTR /*symType*/, LPCSTR /*pdbName*/, ULONGLONG /*fileVersion*/) override
    {
        // Suppress noisy per-DLL module load spam; CallstackEntry logs module+RVA per frame directly.
    }
    virtual void OnCallstackEntry(CallstackEntryType eType, CallstackEntry& entry) override
    {
        if ((eType != lastEntry) && (entry.offset != 0))
        {
            char modName[MAX_PATH] = {};
            DWORD64 rva = 0;
            HMODULE hMod = nullptr;
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCSTR>(entry.offset), &hMod) && hMod)
            {
                char fullPath[MAX_PATH] = {};
                if (GetModuleFileNameA(hMod, fullPath, sizeof(fullPath)))
                {
                    const char* slash = strrchr(fullPath, '\\');
                    xr_strcpy(modName, slash ? (slash + 1) : fullPath);
                }
                rva = entry.offset - reinterpret_cast<DWORD64>(hMod);
            }
            else if (entry.moduleName[0])
            {
                xr_strcpy(modName, entry.moduleName);
                rva = entry.offset - entry.baseOfImage;
            }
            else
            {
                xr_strcpy(modName, "<unknown>");
            }

            const bool hasFunc = (entry.undFullName[0] != 0 || entry.undName[0] != 0 || entry.name[0] != 0);
            const char* func = entry.undFullName[0] ? entry.undFullName : (entry.undName[0] ? entry.undName : (entry.name[0] ? entry.name : ""));
            if (hasFunc && entry.lineFileName[0])
                Msg("  0x%016llX %s+0x%llX %s() [%s:%u]", entry.offset, modName, rva, func, entry.lineFileName, entry.lineNumber);
            else if (hasFunc)
                Msg("  0x%016llX %s+0x%llX %s()", entry.offset, modName, rva, func);
            else
                Msg("  0x%016llX %s+0x%llX", entry.offset, modName, rva);
        }
    }
    virtual void OnOutput(LPCSTR szText) override {
        std::string s = szText;
        std::string sLowered = s;
        toLowerCase(sLowered);
        if (sLowered.find("__scrt_common_main_seh") != std::string::npos) return;
        if (s.find("ERROR: SymGetSymFromAddr64") != std::string::npos) return;
        if (s.find("ERROR: SymGetLineFromAddr64") != std::string::npos) return;
        trim(s);
        if (!s.empty())
            Msg("%s", s.c_str());
    }
};
extern void printLuaStack();
void LogStackTrace(LPCSTR header = nullptr, bool printStack = false, const CONTEXT* pContext = nullptr)
{
	if (!shared_str_initialized)
		return;

    if (header)
	    Msg("%s", header);

    if (printStack) {
        printLuaStack();
        Msg("\n");
        auto s = xr_StackWalker();
        s.ShowCallstack(GetCurrentThread(), pContext);
    }
}

#if defined(_M_AMD64)
static bool SafeCopyMemorySEH(void* dst, const void* src, size_t len)
{
    __try
    {
        CopyMemory(dst, src, len);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

static size_t CopyStackSnapshotSEH(DWORD64 rsp, u8* outBuf, size_t maxBytes)
{
    if (!rsp || !outBuf || maxBytes == 0)
        return 0;

    size_t copied = 0;
    constexpr size_t kPageSize = 4096;
    while (copied < maxBytes)
    {
        const DWORD64 addr = rsp + copied;
        const size_t pageRem = kPageSize - static_cast<size_t>(addr & (kPageSize - 1));
        const size_t chunk = (maxBytes - copied < pageRem) ? (maxBytes - copied) : pageRem;
        if (!SafeCopyMemorySEH(outBuf + copied, reinterpret_cast<const void*>(addr), chunk))
            break;
        copied += chunk;
    }
    return copied;
}

// Suspends the target thread ONLY long enough to grab CONTEXT + stack memory snapshot
// (pure kernel syscalls + memory reads; never calls RtlLookupFunctionEntry/DbgHelp while suspended
// so ntdll dynamic function-table/loader locks can never deadlock).
static bool CaptureThreadContextAndStackSafe(HANDLE hThread, CONTEXT& outCtx, u8* stackBuf, size_t maxStackBytes, size_t& outStackLen)
{
    outStackLen = 0;
    if (!hThread)
        return false;

    if (SuspendThread(hThread) == static_cast<DWORD>(-1))
        return false;

    ZeroMemory(&outCtx, sizeof(outCtx));
    outCtx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    const bool gotCtx = (GetThreadContext(hThread, &outCtx) != FALSE);
    if (gotCtx && outCtx.Rsp != 0)
        outStackLen = CopyStackSnapshotSEH(outCtx.Rsp, stackBuf, maxStackBytes);

    ResumeThread(hThread);
    return gotCtx;
}

static SRWLOCK s_dbgHelpLock = SRWLOCK_INIT;
struct SAutoSRWExclusive
{
    SRWLOCK* lock;
    explicit SAutoSRWExclusive(SRWLOCK* l) : lock(l) { AcquireSRWLockExclusive(lock); }
    ~SAutoSRWExclusive() { ReleaseSRWLockExclusive(lock); }
};
static DWORD64 s_snapStackBase = 0;
static size_t s_snapStackLen = 0;
static const u8* s_snapStackData = nullptr;

static BOOL CALLBACK ReadMemFromStackSnapshot(HANDLE /*hProcess*/, DWORD64 lpBaseAddress, PVOID lpBuffer, DWORD nSize, LPDWORD lpNumberOfBytesRead)
{
    if (lpNumberOfBytesRead)
        *lpNumberOfBytesRead = 0;
    if (!lpBuffer || nSize == 0)
        return FALSE;

    if (s_snapStackData && s_snapStackLen > 0 &&
        lpBaseAddress >= s_snapStackBase &&
        nSize <= s_snapStackLen &&
        (lpBaseAddress - s_snapStackBase) <= (s_snapStackLen - nSize))
    {
        CopyMemory(lpBuffer, s_snapStackData + (lpBaseAddress - s_snapStackBase), nSize);
        if (lpNumberOfBytesRead)
            *lpNumberOfBytesRead = nSize;
        return TRUE;
    }

    if (SafeCopyMemorySEH(lpBuffer, reinterpret_cast<const void*>(lpBaseAddress), nSize))
    {
        if (lpNumberOfBytesRead)
            *lpNumberOfBytesRead = nSize;
        return TRUE;
    }
    return FALSE;
}
#endif

XRCORE_API void LogAllThreadsStackTrace(LPCSTR header, DWORD primaryThreadId)
{
    if (!shared_str_initialized)
        return;

#if defined(_M_AMD64)
    constexpr u32 kMaxFrames = 24;
    constexpr size_t kStackSnapBytes = 64 * 1024;
    struct SThreadSnap
    {
        DWORD tid = 0;
        u32 frameCount = 0;
        DWORD64 frames[kMaxFrames]{};
        char name[96]{};
    };

    using GetThreadDescriptionFn = HRESULT(WINAPI*)(HANDLE, PWSTR*);
    static auto pGetThreadDescription = reinterpret_cast<GetThreadDescriptionFn>(
        GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetThreadDescription"));

    using SymSetOptionsFn = DWORD(WINAPI*)(DWORD);
    using SymInitializeFn = BOOL(WINAPI*)(HANDLE, PCSTR, BOOL);
    using SymFromAddrFn = BOOL(WINAPI*)(HANDLE, DWORD64, PDWORD64, PSYMBOL_INFO);
    using SymGetLineFromAddr64Fn = BOOL(WINAPI*)(HANDLE, DWORD64, PDWORD, PIMAGEHLP_LINE64);
    using StackWalk64Fn = BOOL(WINAPI*)(DWORD, HANDLE, HANDLE, LPSTACKFRAME64, PVOID, PREAD_PROCESS_MEMORY_ROUTINE64,
        PFUNCTION_TABLE_ACCESS_ROUTINE64, PGET_MODULE_BASE_ROUTINE64, PTRANSLATE_ADDRESS_ROUTINE64);
    using SymFunctionTableAccess64Fn = PVOID(WINAPI*)(HANDLE, DWORD64);
    using SymGetModuleBase64Fn = DWORD64(WINAPI*)(HANDLE, DWORD64);

    static HMODULE hDbgHelp = LoadLibraryA("dbghelp.dll");
    static auto pSymSetOptions = hDbgHelp ? reinterpret_cast<SymSetOptionsFn>(GetProcAddress(hDbgHelp, "SymSetOptions")) : nullptr;
    static auto pSymInitialize = hDbgHelp ? reinterpret_cast<SymInitializeFn>(GetProcAddress(hDbgHelp, "SymInitialize")) : nullptr;
    static auto pSymFromAddr = hDbgHelp ? reinterpret_cast<SymFromAddrFn>(GetProcAddress(hDbgHelp, "SymFromAddr")) : nullptr;
    static auto pSymGetLineFromAddr64 = hDbgHelp ? reinterpret_cast<SymGetLineFromAddr64Fn>(GetProcAddress(hDbgHelp, "SymGetLineFromAddr64")) : nullptr;
    static auto pStackWalk64 = hDbgHelp ? reinterpret_cast<StackWalk64Fn>(GetProcAddress(hDbgHelp, "StackWalk64")) : nullptr;
    static auto pSymFunctionTableAccess64 = hDbgHelp ? reinterpret_cast<SymFunctionTableAccess64Fn>(GetProcAddress(hDbgHelp, "SymFunctionTableAccess64")) : nullptr;
    static auto pSymGetModuleBase64 = hDbgHelp ? reinterpret_cast<SymGetModuleBase64Fn>(GetProcAddress(hDbgHelp, "SymGetModuleBase64")) : nullptr;

    const HANDLE hProc = GetCurrentProcess();
    static bool s_symInited = false;
    {
        SAutoSRWExclusive dbgGuard(&s_dbgHelpLock);
        if (!s_symInited && pSymInitialize)
        {
            if (pSymSetOptions)
                pSymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
            char exeDir[MAX_PATH]{};
            if (GetModuleFileNameA(nullptr, exeDir, MAX_PATH))
            {
                if (char* slash = strrchr(exeDir, '\\'))
                    *slash = 0;
            }
            pSymInitialize(hProc, exeDir[0] ? exeDir : nullptr, TRUE);
            s_symInited = true;
        }
    }

    const DWORD myPid = GetCurrentProcessId();
    const DWORD myTid = GetCurrentThreadId();

    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (hSnap == INVALID_HANDLE_VALUE)
        return;

    std::vector<SThreadSnap> snaps;
    snaps.reserve(96);
    std::vector<u8> stackBuf(kStackSnapBytes);

    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    if (Thread32First(hSnap, &te))
    {
        do
        {
            if (te.dwSize >= FIELD_OFFSET(THREADENTRY32, th32OwnerProcessID) + sizeof(te.th32OwnerProcessID) &&
                te.th32OwnerProcessID == myPid &&
                te.th32ThreadID != myTid)
            {
                HANDLE hThread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID);
                if (!hThread)
                    continue;

                SThreadSnap snap{};
                snap.tid = te.th32ThreadID;
                if (pGetThreadDescription)
                {
                    PWSTR wdesc = nullptr;
                    if (SUCCEEDED(pGetThreadDescription(hThread, &wdesc)) && wdesc)
                    {
                        if (wdesc[0])
                            WideCharToMultiByte(CP_UTF8, 0, wdesc, -1, snap.name, sizeof(snap.name) - 1, nullptr, nullptr);
                        LocalFree(wdesc);
                    }
                }

                CONTEXT ctx{};
                size_t stackLen = 0;
                const bool captured = CaptureThreadContextAndStackSafe(hThread, ctx, stackBuf.data(), stackBuf.size(), stackLen);
                CloseHandle(hThread);

                // Unwind AFTER target thread is resumed so no thread is suspended during DbgHelp/unwind calls.
                if (captured && ctx.Rip != 0)
                {
                    if (pStackWalk64 && pSymFunctionTableAccess64 && pSymGetModuleBase64)
                    {
                        SAutoSRWExclusive dbgGuard(&s_dbgHelpLock);
                        s_snapStackBase = ctx.Rsp;
                        s_snapStackLen = stackLen;
                        s_snapStackData = stackBuf.data();

                        STACKFRAME64 sf{};
                        sf.AddrPC.Offset = ctx.Rip;
                        sf.AddrPC.Mode = AddrModeFlat;
                        sf.AddrFrame.Offset = ctx.Rbp;
                        sf.AddrFrame.Mode = AddrModeFlat;
                        sf.AddrStack.Offset = ctx.Rsp;
                        sf.AddrStack.Mode = AddrModeFlat;

                        for (u32 f = 0; f < kMaxFrames; ++f)
                        {
                            if (!pStackWalk64(IMAGE_FILE_MACHINE_AMD64, hProc, nullptr, &sf, &ctx,
                                ReadMemFromStackSnapshot, pSymFunctionTableAccess64, pSymGetModuleBase64, nullptr))
                                break;
                            if (sf.AddrPC.Offset == 0)
                                break;
                            snap.frames[snap.frameCount++] = sf.AddrPC.Offset;
                        }

                        s_snapStackData = nullptr;
                        s_snapStackLen = 0;
                        s_snapStackBase = 0;
                    }
                    else
                    {
                        snap.frames[snap.frameCount++] = ctx.Rip;
                    }
                }

                if (snap.frameCount > 0)
                    snaps.push_back(snap);
            }
            te.dwSize = sizeof(te);
        } while (Thread32Next(hSnap, &te));
    }
    CloseHandle(hSnap);

    const HMODULE hMainMod = GetModuleHandleA(nullptr);

    Msg("=================================================================");
    Msg("! %s", header ? header : "FREEZE DETECTED - ALL-THREAD STACK DUMP");
    Msg("=================================================================");

    u32 dumpedCount = 0;
    u32 skippedCount = 0;

    // Sort primary thread to the top for immediate readability.
    for (size_t i = 1; i < snaps.size(); ++i)
    {
        if (primaryThreadId != 0 && snaps[i].tid == primaryThreadId)
        {
            std::swap(snaps[0], snaps[i]);
            break;
        }
    }

    for (const SThreadSnap& snap : snaps)
    {
        const bool isPrimary = (primaryThreadId != 0 && snap.tid == primaryThreadId);
        bool touchesEngine = isPrimary || (snap.name[0] != 0);
        if (!touchesEngine && hMainMod)
        {
            for (u32 f = 0; f < snap.frameCount; ++f)
            {
                HMODULE hMod = nullptr;
                if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    reinterpret_cast<LPCSTR>(snap.frames[f]), &hMod) && hMod == hMainMod)
                {
                    touchesEngine = true;
                    break;
                }
            }
        }

        if (!touchesEngine)
        {
            ++skippedCount;
            continue;
        }

        ++dumpedCount;
        Msg("[Thread 0x%04X]%s%s%s%s (%u frames)",
            snap.tid,
            isPrimary ? " [MAIN]" : "",
            snap.name[0] ? " \"" : "",
            snap.name[0] ? snap.name : "",
            snap.name[0] ? "\"" : "",
            snap.frameCount);

        alignas(SYMBOL_INFO) char symBuf[sizeof(SYMBOL_INFO) + 256]{};
        auto* sym = reinterpret_cast<PSYMBOL_INFO>(symBuf);
        sym->SizeOfStruct = sizeof(SYMBOL_INFO);
        sym->MaxNameLen = 255;

        for (u32 f = 0; f < snap.frameCount; ++f)
        {
            const DWORD64 addr = snap.frames[f];
            char modName[MAX_PATH] = "<unknown>";
            DWORD64 rva = 0;
            HMODULE hMod = nullptr;
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCSTR>(addr), &hMod) && hMod)
            {
                char fullPath[MAX_PATH]{};
                if (GetModuleFileNameA(hMod, fullPath, sizeof(fullPath)))
                {
                    const char* slash = strrchr(fullPath, '\\');
                    xr_strcpy(modName, slash ? (slash + 1) : fullPath);
                }
                rva = addr - reinterpret_cast<DWORD64>(hMod);
            }

            DWORD64 disp = 0;
            bool hasSym = false;
            IMAGEHLP_LINE64 lineInfo{};
            lineInfo.SizeOfStruct = sizeof(lineInfo);
            DWORD lineDisp = 0;
            bool hasLine = false;
            {
                SAutoSRWExclusive dbgGuard(&s_dbgHelpLock);
                hasSym = (pSymFromAddr && pSymFromAddr(hProc, addr, &disp, sym));
                hasLine = (hasSym && pSymGetLineFromAddr64 && pSymGetLineFromAddr64(hProc, addr, &lineDisp, &lineInfo) && lineInfo.FileName);
            }

            if (hasSym && hasLine)
                Msg("  #%02u 0x%016llX %s+0x%llX %s+0x%llX [%s:%u]", f, addr, modName, rva, sym->Name, disp, lineInfo.FileName, lineInfo.LineNumber);
            else if (hasSym)
                Msg("  #%02u 0x%016llX %s+0x%llX %s+0x%llX", f, addr, modName, rva, sym->Name, disp);
            else
                Msg("  #%02u 0x%016llX %s+0x%llX", f, addr, modName, rva);
        }
    }

    Msg("=================================================================");
    Msg("! [FREEZE DUMP] Dumped %u active engine thread(s), skipped %u idle OS/driver thread(s).", dumpedCount, skippedCount);
    Msg("=================================================================");
    xrLogger::FlushLog();
#else
    if (header)
        Msg("! %s", header);
    xrLogger::FlushLog();
#endif
}

void xrDebug::gather_info(const char* expression, const char* description, const char* argument0, const char* argument1,
                          const char* file, int line, const char* function, LPSTR assertion_info,
                          u32 const assertion_info_size)
{
	if (!expression)
		expression = "<no expression>";
	LPSTR buffer_base = assertion_info;
	LPSTR buffer = assertion_info;
	int assertion_size = (int)assertion_info_size;
	LPCSTR endline = "\n";
	LPCSTR prefix = "[error]";
	bool extended_description = (description && !argument0 && strchr(description, '\n'));
	for (int i = 0; i < 2; ++i)
	{
		if (!i)
			buffer += xr_sprintf(buffer, assertion_size - u32(buffer - buffer_base), "%sFATAL ERROR%s%s", endline,
			                     endline, endline);
		buffer += xr_sprintf(buffer, assertion_size - u32(buffer - buffer_base), "%sExpression    : %s%s", prefix,
		                     expression, endline);
		buffer += xr_sprintf(buffer, assertion_size - u32(buffer - buffer_base), "%sFunction      : %s%s", prefix,
		                     function, endline);
		buffer += xr_sprintf(buffer, assertion_size - u32(buffer - buffer_base), "%sFile          : %s%s", prefix, file,
		                     endline);
		buffer += xr_sprintf(buffer, assertion_size - u32(buffer - buffer_base), "%sLine          : %d%s", prefix, line,
		                     endline);

		if (extended_description)
		{
			buffer += xr_sprintf(buffer, assertion_size - u32(buffer - buffer_base), "%s%s%s", endline, description,
			                     endline);
			if (argument0)
			{
				if (argument1)
				{
					buffer += xr_sprintf(buffer, assertion_size - u32(buffer - buffer_base), "%s%s", argument0,
					                     endline);
					buffer += xr_sprintf(buffer, assertion_size - u32(buffer - buffer_base), "%s%s", argument1,
					                     endline);
				}
				else
					buffer += xr_sprintf(buffer, assertion_size - u32(buffer - buffer_base), "%s%s", argument0,
					                     endline);
			}
		}
		else
		{
			buffer += xr_sprintf(buffer, assertion_size - u32(buffer - buffer_base), "%sDescription   : %s%s", prefix,
			                     description, endline);
			if (argument0)
			{
				if (argument1)
				{
					buffer += xr_sprintf(buffer, assertion_size - u32(buffer - buffer_base), "%sArgument 0    : %s%s",
					                     prefix, argument0, endline);
					buffer += xr_sprintf(buffer, assertion_size - u32(buffer - buffer_base), "%sArgument 1    : %s%s",
					                     prefix, argument1, endline);
				}
				else
					buffer += xr_sprintf(buffer, assertion_size - u32(buffer - buffer_base), "%sArguments     : %s%s",
					                     prefix, argument0, endline);
			}
		}

		buffer += xr_sprintf(buffer, assertion_size - u32(buffer - buffer_base), "%s", endline);
		if (!i)
		{
			if (shared_str_initialized)
			{
				Msg("%s", assertion_info);
				xrLogger::FlushLog();
			}
			buffer = assertion_info;
			endline = "\r\n";
			prefix = "";
		}
	}

#ifdef USE_MEMORY_MONITOR
    memory_monitor::flush_each_time(true);
    memory_monitor::flush_each_time(false);
#endif //-USE_MEMORY_MONITOR

	if (!IsDebuggerPresent() && !strstr(GetCommandLine(), "-no_call_stack_assert"))
	{
		if (shared_str_initialized)
			Msg("stack trace:\n");

        LogStackTrace(nullptr, true);

#ifdef USE_OWN_ERROR_MESSAGE_WINDOW
		buffer += xr_sprintf(buffer, assertion_size - u32(buffer - buffer_base), "stack trace:%s%s", endline, endline);
#endif //-USE_OWN_ERROR_MESSAGE_WINDOW

		//        BuildStackTrace();

		//        for (int i = 2; i < g_stackTraceCount; ++i)
		//        {
		//            if (shared_str_initialized)
		//                Msg("%s", g_stackTrace[i]);
		//
		//#ifdef USE_OWN_ERROR_MESSAGE_WINDOW
		//            buffer += xr_sprintf(buffer, assertion_size - u32(buffer - buffer_base), "%s%s", g_stackTrace[i], endline);
		//#endif //-USE_OWN_ERROR_MESSAGE_WINDOW
		//        }

		if (shared_str_initialized)
			xrLogger::FlushLog();

		os_clipboard::copy_to_clipboard(assertion_info);
	}
}

void xrDebug::do_exit(const std::string& message)
{
	xrLogger::FlushLog();
	MessageBox(NULL, message.c_str(), "Error", MB_OK | MB_ICONERROR | MB_SYSTEMMODAL);
	TerminateProcess(GetCurrentProcess(), 1);
}

#ifdef NO_BUG_TRAP
//AVO: simplified function
void xrDebug::backend(const char* expression, const char* description, const char* argument0, const char* argument1,
                      const char* file, int line, const char* function, bool& ignore_always)
{
    // we save first
    crash_saving::save();
    
	static xrCriticalSection CS
#ifdef PROFILE_CRITICAL_SECTIONS
        (MUTEX_PROFILE_ID(xrDebug::backend))
#endif //-PROFILE_CRITICAL_SECTIONS
		;

	CS.Enter();

	string4096 assertion_info;

	gather_info(expression, description, argument0, argument1, file, line, function, assertion_info,
	            sizeof(assertion_info));

	LPCSTR endline = "\r\n";
	LPSTR buffer = assertion_info + xr_strlen(assertion_info);
	buffer += xr_sprintf(buffer, sizeof(assertion_info) - u32(buffer - &assertion_info[0]),
	                     "%sPress OK to abort execution%s", endline, endline);

	if (handler)
		handler();

	xrLogger::FlushLog();

    if (IsDebuggerPresent())
        DebugBreak();

	ShowCursor(true);
	ShowWindow(GetActiveWindow(), SW_FORCEMINIMIZE);
	MessageBox(
		NULL,
		assertion_info,
		"Fatal Error",
		MB_OK | MB_ICONERROR | MB_SYSTEMMODAL
	);

	CS.Leave();

	TerminateProcess(GetCurrentProcess(), 1);
}

//-AVO
#else
void xrDebug::backend(const char* expression, const char* description, const char* argument0, const char* argument1, const char* file, int line, const char* function, bool& ignore_always)
{
    static xrCriticalSection CS
#ifdef PROFILE_CRITICAL_SECTIONS
        (MUTEX_PROFILE_ID(xrDebug::backend))
#endif // PROFILE_CRITICAL_SECTIONS
        ;

    CS.Enter();

    error_after_dialog = true;

    string4096 assertion_info;

    gather_info(expression, description, argument0, argument1, file, line, function, assertion_info, sizeof(assertion_info));

#ifdef USE_OWN_ERROR_MESSAGE_WINDOW
    LPCSTR endline = "\r\n";
    LPSTR buffer = assertion_info + xr_strlen(assertion_info);
    buffer += xr_sprintf(buffer, sizeof(assertion_info) - u32(buffer - &assertion_info[0]), "%sPress CANCEL to abort execution%s", endline, endline);

    buffer += xr_sprintf(buffer, sizeof(assertion_info) - u32(buffer - &assertion_info[0]), "Press TRY AGAIN to continue execution%s", endline);
    buffer += xr_sprintf(buffer, sizeof(assertion_info) - u32(buffer - &assertion_info[0]), "Press CONTINUE to continue execution and ignore all the errors of this type%s%s", endline, endline);
#endif // USE_OWN_ERROR_MESSAGE_WINDOW

    if (handler)
        handler();

    if (get_on_dialog())
        get_on_dialog() (true);

    FlushLog();

#ifdef XRCORE_STATIC
    MessageBox (NULL,assertion_info,"X-Ray error",MB_OK|MB_ICONERROR|MB_SYSTEMMODAL);
#else
# ifdef USE_OWN_ERROR_MESSAGE_WINDOW
    ShowCursor(true);
    ShowWindow(GetActiveWindow(), SW_FORCEMINIMIZE);
    int result =
        MessageBox(
        GetTopWindow(NULL),
        assertion_info,
        "Fatal Error",
        /*MB_CANCELTRYCONTINUE*/MB_OK | MB_ICONERROR | /*MB_SYSTEMMODAL |*/ MB_DEFBUTTON1 | MB_SETFOREGROUND
        );

    switch (result)
    {
    case IDCANCEL:
    {
# ifdef USE_BUG_TRAP
        BT_SetUserMessage(assertion_info);
# endif // USE_BUG_TRAP
        DEBUG_INVOKE;
        break;
    }
    case IDTRYAGAIN:
    {
        error_after_dialog = false;
        break;
    }
    case IDCONTINUE:
    {
        error_after_dialog = false;
        ignore_always = true;
        break;
    }
    case IDOK:
    {
        FlushLog();
        TerminateProcess(GetCurrentProcess(), 1);
    }
    default:
        DEBUG_INVOKE;
    }
# else // USE_OWN_ERROR_MESSAGE_WINDOW
# ifdef USE_BUG_TRAP
    BT_SetUserMessage (assertion_info);
# endif // USE_BUG_TRAP
    DEBUG_INVOKE;
# endif // USE_OWN_ERROR_MESSAGE_WINDOW
#endif

    if (get_on_dialog())
        get_on_dialog() (false);

    CS.Leave();
}
#endif

LPCSTR xrDebug::error2string(long code)
{
	char* result = 0;
	static string1024 desc_storage;

#ifdef _M_AMD64
#else
	WCHAR err_result[1024];
    DXGetErrorDescription(code,err_result,sizeof(err_result));
	wcstombs(result, err_result, sizeof(err_result));
#endif
	if (0 == result)
	{
		FormatMessage(FORMAT_MESSAGE_FROM_SYSTEM, 0, code, 0, desc_storage, sizeof(desc_storage) - 1, 0);
		result = desc_storage;
	}
	return result;
}

void xrDebug::error(long hr, const char* expr, const char* file, int line, const char* function, bool& ignore_always)
{
	backend(expr, error2string(hr), 0, 0, file, line, function, ignore_always);
}

void xrDebug::error(long hr, const char* expr, const char* e2, const char* file, int line, const char* function,
                    bool& ignore_always)
{
	backend(expr, error2string(hr), e2, 0, file, line, function, ignore_always);
}

void xrDebug::fail(const char* e1, const char* file, int line, const char* function, bool& ignore_always)
{
	backend(e1, "assertion failed", 0, 0, file, line, function, ignore_always);
}

void xrDebug::fail(const char* e1, const std::string& e2, const char* file, int line, const char* function,
                   bool& ignore_always)
{
	backend(e1, e2.c_str(), 0, 0, file, line, function, ignore_always);
}

void xrDebug::fail(const char* e1, const char* e2, const char* file, int line, const char* function,
                   bool& ignore_always)
{
	backend(e1, e2, 0, 0, file, line, function, ignore_always);
}

void xrDebug::fail(const char* e1, const char* e2, const char* e3, const char* file, int line, const char* function,
                   bool& ignore_always)
{
	backend(e1, e2, e3, 0, file, line, function, ignore_always);
}

void xrDebug::fail(const char* e1, const char* e2, const char* e3, const char* e4, const char* file, int line,
                   const char* function, bool& ignore_always)
{
	backend(e1, e2, e3, e4, file, line, function, ignore_always);
}

bool ignore_verify = true;

//AVO: print, dont crash
void xrDebug::soft_fail(LPCSTR e1, LPCSTR file, int line, LPCSTR function)
{
	if (!ignore_verify)
	Msg("! VERIFY_FAILED: %s[%d] {%s}  %s", file, line, function, e1);
}

void xrDebug::soft_fail(LPCSTR e1, const std::string& e2, LPCSTR file, int line, LPCSTR function)
{
	if (!ignore_verify)
	Msg("! VERIFY_FAILED: %s[%d] {%s}  %s %s", file, line, function, e1, e2.c_str());
}

void xrDebug::soft_fail(LPCSTR e1, LPCSTR e2, LPCSTR file, int line, LPCSTR function)
{
	if (!ignore_verify)
	Msg("! VERIFY_FAILED: %s[%d] {%s}  %s %s", file, line, function, e1, e2);
}

void xrDebug::soft_fail(LPCSTR e1, LPCSTR e2, LPCSTR e3, LPCSTR file, int line, LPCSTR function)
{
	if (!ignore_verify)
	Msg("! VERIFY_FAILED: %s[%d] {%s}  %s %s %s", file, line, function, e1, e2, e3);
}

void xrDebug::soft_fail(LPCSTR e1, LPCSTR e2, LPCSTR e3, LPCSTR e4, LPCSTR file, int line, LPCSTR function)
{
	if (!ignore_verify)
	Msg("! VERIFY_FAILED: %s[%d] {%s}  %s %s %s %s", file, line, function, e1, e2, e3, e4);
}

void xrDebug::soft_fail(LPCSTR e1, LPCSTR e2, LPCSTR e3, LPCSTR e4, LPCSTR e5, LPCSTR file, int line, LPCSTR function)
{
	if (!ignore_verify)
	Msg("! VERIFY_FAILED: %s[%d] {%s}  %s %s %s %s %s", file, line, function, e1, e2, e3, e4, e5);
}

//-AVO

void __cdecl xrDebug::fatal(const char* file, int line, const char* function, const char* F, ...)
{
	string1024 buffer;

	va_list p;
	va_start(p, F);
	vsnprintf_s(buffer, sizeof(buffer), _TRUNCATE, F, p);
	va_end(p);

	bool ignore_always = true;

	backend(nullptr, "fatal error", buffer, 0, file, line, function, ignore_always);
}

typedef void (*full_memory_stats_callback_type)(bool);
XRCORE_API full_memory_stats_callback_type g_full_memory_stats_callback = 0;

int out_of_memory_handler(size_t size)
{
	Msg("* [x-ray]: OOM requesting %lld bytes", size);

	if (g_full_memory_stats_callback)
		g_full_memory_stats_callback(true);
	else
	{
		Memory.mem_compact();
		size_t process_heap = Memory.mem_usage();
        u32 eco_strings_count = 0;
        u32 eco_strings_unique_count = 0;
		int eco_strings = (int)g_pStringContainer->stat_economy(eco_strings_count, eco_strings_unique_count);
		size_t smem_usage = 0;
		s64 eco_smem = g_pSharedMemoryContainer->stat_economy(&smem_usage);
		Msg("* [x-ray]: process heap[%llu K]", process_heap / 1024);
		Msg("* [x-ray]: strings: memory[%ld K], count[%lu], unique[%lu]", eco_strings / 1024, eco_strings_count, eco_strings_unique_count);
		Msg("* [x-ray]: shared memory: memory[%zu K], economy[%lld K]", smem_usage / 1024, eco_smem / 1024);
	}

	Debug.fatal(DEBUG_INFO, "Out of memory. Memory request: %lld K", size / 1024);
	return 1;
}

extern LPCSTR log_name();

XRCORE_API string_path g_bug_report_file;

void CALLBACK PreErrorHandler(INT_PTR)
{
#ifdef USE_BUG_TRAP
    if (!xr_FS || !FS.m_Flags.test(CLocatorAPI::flReady))
        return;

    string_path log_folder;

    __try
    {
        FS.update_path(log_folder, "$logs$", "");
        if ((log_folder[0] != '\\') && (log_folder[1] != ':'))
        {
            string256 current_folder;
            _getcwd(current_folder, sizeof(current_folder));

            string256 relative_path;
            xr_strcpy(relative_path, sizeof(relative_path), log_folder);
            strconcat(sizeof(log_folder), log_folder, current_folder, "\\", relative_path);
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        xr_strcpy(log_folder, sizeof(log_folder), "logs");
    }

    string_path temp;
    strconcat(sizeof(temp), temp, log_folder, log_name());
    BT_AddLogFile(temp);

    if (*g_bug_report_file)
        BT_AddLogFile(g_bug_report_file);

    BT_SaveSnapshot(0);
#endif // USE_BUG_TRAP
}

#ifdef USE_BUG_TRAP
void SetupExceptionHandler(const bool& dedicated)
{
	UINT prevMode = SetErrorMode(SEM_NOGPFAULTERRORBOX);
	SetErrorMode(prevMode|SEM_NOGPFAULTERRORBOX);
    BT_InstallSehFilter();
#if 1//ndef USE_OWN_ERROR_MESSAGE_WINDOW
    if (!dedicated && !strstr(GetCommandLine(), "-silent_error_mode"))
        BT_SetActivityType(BTA_SHOWUI);
    else
        BT_SetActivityType(BTA_SAVEREPORT);
#else // USE_OWN_ERROR_MESSAGE_WINDOW
    BT_SetActivityType (BTA_SAVEREPORT);
#endif // USE_OWN_ERROR_MESSAGE_WINDOW

    BT_SetDialogMessage(
        BTDM_INTRO2,
        "\
                                                This is X-Ray Engine v1.6 crash reporting client. \
                                                                                                                                                                        To help the development process, \
                                                                                                                                                                                                                                                                                                                                                                                                                                                                please Submit Bug or save report and email it manually (button More...).\
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                \r\nMany thanks in advance and sorry for the inconvenience."
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                );

    BT_SetPreErrHandler(PreErrorHandler, 0);
    BT_SetAppName("XRay Engine");
    BT_SetReportFormat(BTRF_TEXT);
    BT_SetFlags(/**/BTF_DETAILEDMODE | /**BTF_EDIETMAIL | /**/BTF_ATTACHREPORT /**| BTF_LISTPROCESSES /**| BTF_SHOWADVANCEDUI /**| BTF_SCREENCAPTURE/**/);

    u32 const minidump_flags =
#ifndef MASTER_GOLD
        (
        MiniDumpWithDataSegs |
        // MiniDumpWithFullMemory |
// MiniDumpWithHandleData |
// MiniDumpFilterMemory |
// MiniDumpScanMemory |
// MiniDumpWithUnloadedModules |
# ifndef _EDITOR
        MiniDumpWithIndirectlyReferencedMemory |
# endif // _EDITOR
// MiniDumpFilterModulePaths |
// MiniDumpWithProcessThreadData |
// MiniDumpWithPrivateReadWriteMemory |
// MiniDumpWithoutOptionalData |
// MiniDumpWithFullMemoryInfo |
// MiniDumpWithThreadInfo |
        // MiniDumpWithCodeSegs |
        0
        );
#else // #ifndef MASTER_GOLD
        dedicated ?
    MiniDumpNoDump :
                   (
                   MiniDumpWithDataSegs |
                   // MiniDumpWithFullMemory |
// MiniDumpWithHandleData |
// MiniDumpFilterMemory |
// MiniDumpScanMemory |
// MiniDumpWithUnloadedModules |
# ifndef _EDITOR
                   MiniDumpWithIndirectlyReferencedMemory |
# endif // _EDITOR
// MiniDumpFilterModulePaths |
// MiniDumpWithProcessThreadData |
// MiniDumpWithPrivateReadWriteMemory |
// MiniDumpWithoutOptionalData |
// MiniDumpWithFullMemoryInfo |
// MiniDumpWithThreadInfo |
                   // MiniDumpWithCodeSegs |
                   0
                   );
#endif // #ifndef MASTER_GOLD

    BT_SetDumpType(minidump_flags);
    BT_SetSupportEMail("cop-crash-report@stalker-game.com");
    // BT_SetSupportServer ("localhost", 9999);
    // BT_SetSupportURL ("www.gsc-game.com");
}
#endif //-USE_BUG_TRAP

//extern void BuildStackTrace(struct _EXCEPTION_POINTERS* pExceptionInfo);
typedef LONG WINAPI UnhandledExceptionFilterType(struct _EXCEPTION_POINTERS* pExceptionInfo);
typedef LONG (__stdcall* PFNCHFILTFN)(EXCEPTION_POINTERS* pExPtrs);
extern "C" BOOL __stdcall SetCrashHandlerFilter(PFNCHFILTFN pFn);

static UnhandledExceptionFilterType* previous_filter = 0;

#ifdef USE_OWN_MINI_DUMP
typedef BOOL (WINAPI* MINIDUMPWRITEDUMP)(HANDLE hProcess, DWORD dwPid, HANDLE hFile, MINIDUMP_TYPE DumpType,
    CONST PMINIDUMP_EXCEPTION_INFORMATION ExceptionParam,
    CONST PMINIDUMP_USER_STREAM_INFORMATION UserStreamParam,
    CONST PMINIDUMP_CALLBACK_INFORMATION CallbackParam
    );

void save_mini_dump (_EXCEPTION_POINTERS* pExceptionInfo)
{
    // firstly see if dbghelp.dll is around and has the function we need
// look next to the EXE first, as the one in System32 might be old
    // (e.g. Windows 2000)
    HMODULE hDll = NULL;
    string_path szDbgHelpPath;

    if (GetModuleFileName( NULL, szDbgHelpPath, _MAX_PATH ))
    {
        char* pSlash = strrchr( szDbgHelpPath, '\\' );
        if (pSlash)
        {
            xr_strcpy (pSlash+1, sizeof(szDbgHelpPath)-(pSlash - szDbgHelpPath) - 1, "DBGHELP.DLL" );
            hDll = ::LoadLibrary( szDbgHelpPath );
        }
    }

    if (hDll==NULL)
    {
        // load any version we can
        hDll = ::LoadLibrary( "DBGHELP.DLL" );
    }

    LPCTSTR szResult = NULL;

    if (hDll)
    {
        MINIDUMPWRITEDUMP pDump = (MINIDUMPWRITEDUMP)::GetProcAddress( hDll, "MiniDumpWriteDump" );
        if (pDump)
        {
            string_path szDumpPath;
            string_path szScratch;
            string64 t_stemp;

            timestamp (t_stemp);
            xr_strcpy ( szDumpPath, Core.ApplicationName);
            xr_strcat ( szDumpPath, "_" );
            xr_strcat ( szDumpPath, Core.UserName );
            xr_strcat ( szDumpPath, "_" );
            xr_strcat ( szDumpPath, t_stemp );
            xr_strcat ( szDumpPath, ".mdmp" );

            __try
            {
                if (FS.path_exist("$logs$"))
                    FS.update_path (szDumpPath,"$logs$",szDumpPath);
            }
            __except( EXCEPTION_EXECUTE_HANDLER )
            {
                string_path temp;
                xr_strcpy (temp,szDumpPath);
                xr_strcpy (szDumpPath,"logs/");
                xr_strcat (szDumpPath,temp);
            }

            // create the file
            HANDLE hFile = ::CreateFile( szDumpPath, GENERIC_WRITE, FILE_SHARE_WRITE, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL );
            if (INVALID_HANDLE_VALUE==hFile)
            {
                // try to place into current directory
                if (strncmp(szDumpPath, "logs/", 5) == 0 || strncmp(szDumpPath, "logs\\", 5) == 0)
                    MoveMemory (szDumpPath, szDumpPath + 5, strlen(szDumpPath + 5) + 1);
                hFile = ::CreateFile( szDumpPath, GENERIC_WRITE, FILE_SHARE_WRITE, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL );
            }
            if (hFile!=INVALID_HANDLE_VALUE)
            {
                _MINIDUMP_EXCEPTION_INFORMATION ExInfo;

                ExInfo.ThreadId = ::GetCurrentThreadId();
                ExInfo.ExceptionPointers = pExceptionInfo;
                ExInfo.ClientPointers = NULL;

                // write the dump
                MINIDUMP_TYPE dump_flags = MINIDUMP_TYPE(MiniDumpNormal | MiniDumpFilterMemory | MiniDumpScanMemory );

                BOOL bOK = pDump( GetCurrentProcess(), GetCurrentProcessId(), hFile, dump_flags, &ExInfo, NULL, NULL );
                if (bOK)
                {
                    xr_sprintf( szScratch, "Saved dump file to '%s'", szDumpPath );
                    szResult = szScratch;
                    // retval = EXCEPTION_EXECUTE_HANDLER;
                }
                else
                {
                    xr_sprintf( szScratch, "Failed to save dump file to '%s' (error %d)", szDumpPath, GetLastError() );
                    szResult = szScratch;
                }
                ::CloseHandle(hFile);
            }
            else
            {
                xr_sprintf( szScratch, "Failed to create dump file '%s' (error %d)", szDumpPath, GetLastError() );
                szResult = szScratch;
            }
        }
        else
        {
            szResult = "DBGHELP.DLL too old";
        }
    }
    else
    {
        szResult = "DBGHELP.DLL not found";
    }
}
#endif //-USE_OWN_MINI_DUMP

void format_message(LPSTR buffer, const u32& buffer_size)
{
	LPVOID message;
	DWORD error_code = GetLastError();

	if (!error_code)
	{
		*buffer = 0;
		return;
	}

	FormatMessage(
		FORMAT_MESSAGE_ALLOCATE_BUFFER |
		FORMAT_MESSAGE_FROM_SYSTEM,
		NULL,
		error_code,
		MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
		(LPSTR)&message,
		0,
		NULL
	);

	xr_sprintf(buffer, buffer_size, "[error][%8d] : %s", error_code, message);
	LocalFree(message);
}

#ifndef _EDITOR
#include <errorrep.h>
#pragma comment( lib, "faultrep.lib" )
#endif //-!_EDITOR

#ifdef NO_BUG_TRAP
//AVO: simplify function
LONG WINAPI UnhandledFilter(_EXCEPTION_POINTERS* pExceptionInfo)
{
    xrLogger::SetImmediateMode(true);
	string256 error_message;
	format_message(error_message, sizeof(error_message));

	CONTEXT save = *pExceptionInfo->ContextRecord;
	//    BuildStackTrace(pExceptionInfo);
	*pExceptionInfo->ContextRecord = save;

    if (Debug.get_crashhandler())
        Debug.get_crashhandler()();

	if (shared_str_initialized)
		Msg("stack trace:\n");

	if (pExceptionInfo->ExceptionRecord)
	{
		const EXCEPTION_RECORD* er = pExceptionInfo->ExceptionRecord;
		char modName[MAX_PATH] = "<unknown>";
		DWORD64 rva = 0;
		HMODULE hMod = nullptr;
		if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			reinterpret_cast<LPCSTR>(er->ExceptionAddress), &hMod) && hMod)
		{
			char fullPath[MAX_PATH] = {};
			if (GetModuleFileNameA(hMod, fullPath, sizeof(fullPath)))
			{
				const char* slash = strrchr(fullPath, '\\');
				xr_strcpy(modName, slash ? (slash + 1) : fullPath);
			}
			rva = reinterpret_cast<DWORD64>(er->ExceptionAddress) - reinterpret_cast<DWORD64>(hMod);
		}
		if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2)
		{
			const char* op = (er->ExceptionInformation[0] == 0) ? "read" : ((er->ExceptionInformation[0] == 1) ? "write" : "DEP");
			Msg("Exception 0x%08X (ACCESS_VIOLATION %s 0x%016llX) at 0x%p (%s+0x%llX) [tid=%lu]",
				er->ExceptionCode, op, static_cast<unsigned long long>(er->ExceptionInformation[1]),
				er->ExceptionAddress, modName, rva, GetCurrentThreadId());
		}
		else
		{
			Msg("Exception 0x%08X at 0x%p (%s+0x%llX) [tid=%lu]",
				er->ExceptionCode, er->ExceptionAddress, modName, rva, GetCurrentThreadId());
		}
	}

    LogStackTrace(nullptr, true, pExceptionInfo->ContextRecord);

	if (!IsDebuggerPresent())
	{
		os_clipboard::copy_to_clipboard("stack trace:\r\n\r\n");
	}

	//    string4096 buffer;
	//    for (int i = 0; i < g_stackTraceCount; ++i)
	//    {
	//        if (shared_str_initialized)
	//            Msg("%s", g_stackTrace[i]);
	//        xr_sprintf(buffer, sizeof(buffer), "%s\r\n", g_stackTrace[i]);
	//#ifdef DEBUG
	//        if (!IsDebuggerPresent())
	//            os_clipboard::update_clipboard(buffer);
	//#endif //-DEBUG
	//    }

	if (*error_message)
	{
		if (shared_str_initialized)
			Msg("\n%s", error_message);

		xr_strcat(error_message, sizeof(error_message), "\r\n");
#ifdef DEBUG
        if (!IsDebuggerPresent())
            os_clipboard::update_clipboard(buffer);
#endif //-DEBUG
	}

	if (pExceptionInfo->ExceptionRecord)
	{
		Msg("at address 0x%p", pExceptionInfo->ExceptionRecord->ExceptionAddress);
	}
	//return EXCEPTION_CONTINUE_EXECUTION;

    xrLogger::FlushLog();

# ifdef USE_OWN_MINI_DUMP
	save_mini_dump(pExceptionInfo);
# endif // USE_OWN_MINI_DUMP

    if (IsDebuggerPresent())
        DebugBreak();

	ShowCursor(true);
	ShowWindow(GetActiveWindow(), SW_FORCEMINIMIZE);
	MessageBox(
		GetTopWindow(NULL),
		"Unhandled exception occured. See log for details",
		"Fatal Error",
		MB_OK | MB_ICONERROR | MB_SYSTEMMODAL
	);
	//    TerminateProcess(GetCurrentProcess(), 1);

	return (EXCEPTION_CONTINUE_SEARCH);
}

//-AVO
#else
LONG WINAPI UnhandledFilter(_EXCEPTION_POINTERS* pExceptionInfo)
{
    string256 error_message;
    format_message(error_message, sizeof(error_message));

    if (!error_after_dialog && !strstr(GetCommandLine(), "-no_call_stack_assert"))
    {
        CONTEXT save = *pExceptionInfo->ContextRecord;
        BuildStackTrace(pExceptionInfo);
        *pExceptionInfo->ContextRecord = save;

        if (shared_str_initialized)
            Msg("stack trace:\n");

        if (!IsDebuggerPresent())
        {
            os_clipboard::copy_to_clipboard("stack trace:\r\n\r\n");
        }

        string4096 buffer;
        for (int i = 0; i < g_stackTraceCount; ++i)
        {
            if (shared_str_initialized)
                Msg("%s", g_stackTrace[i]);
            xr_sprintf(buffer, sizeof(buffer), "%s\r\n", g_stackTrace[i]);
#ifdef DEBUG
            if (!IsDebuggerPresent())
                os_clipboard::update_clipboard(buffer);
#endif //-DEBUG
        }

        if (*error_message)
        {
            if (shared_str_initialized)
                Msg("\n%s", error_message);

            xr_strcat(error_message, sizeof(error_message), "\r\n");
#ifdef DEBUG
            if (!IsDebuggerPresent())
                os_clipboard::update_clipboard(buffer);
#endif //-DEBUG
        }
    }

    if (shared_str_initialized)
        FlushLog();

#ifndef USE_OWN_ERROR_MESSAGE_WINDOW
# ifdef USE_OWN_MINI_DUMP
    save_mini_dump (pExceptionInfo);
# endif // USE_OWN_MINI_DUMP
#else // USE_OWN_ERROR_MESSAGE_WINDOW
    if (!error_after_dialog)
    {
        if (Debug.get_on_dialog())
            Debug.get_on_dialog() (true);
        MessageBox(
            NULL,
            "Fatal error occured\n\nPress OK to abort program execution",
            "Fatal Error",
            MB_OK | MB_ICONERROR | MB_SYSTEMMODAL
            );
    }

#endif // USE_OWN_ERROR_MESSAGE_WINDOW

#ifndef _EDITOR
    ReportFault(pExceptionInfo, 0);
#endif

    if (!previous_filter)
    {
#ifdef USE_OWN_ERROR_MESSAGE_WINDOW
        if (Debug.get_on_dialog())
            Debug.get_on_dialog() (false);
#endif // USE_OWN_ERROR_MESSAGE_WINDOW

        return (EXCEPTION_CONTINUE_SEARCH);
    }

    previous_filter(pExceptionInfo);

#ifdef USE_OWN_ERROR_MESSAGE_WINDOW
    if (Debug.get_on_dialog())
        Debug.get_on_dialog() (false);
#endif // USE_OWN_ERROR_MESSAGE_WINDOW
    return (EXCEPTION_CONTINUE_SEARCH);
}
#endif //-NO_BUG_TRAP

//////////////////////////////////////////////////////////////////////
#ifdef M_BORLAND
namespace std
{
    extern new_handler _RTLENTRY _EXPFUNC set_new_handler(new_handler new_p);
};

static void __cdecl def_new_handler()
{
    FATAL ("Out of memory.");
}

void xrDebug::_initialize (const bool& dedicated)
{
    handler = 0;
    m_on_dialog = 0;
    std::set_new_handler (def_new_handler); // exception-handler for 'out of memory' condition
    // ::SetUnhandledExceptionFilter (UnhandledFilter); // exception handler to all "unhandled" exceptions
}
#else
typedef int (__cdecl* _PNH)(size_t);
_CRTIMP int __cdecl _set_new_mode(int);
//_CRTIMP _PNH __cdecl _set_new_handler(_PNH);

#ifdef LEGACY_CODE
#ifndef USE_BUG_TRAP
void _terminate()
{
    if (strstr(GetCommandLine(),"-silent_error_mode"))
        exit (-1);

    string4096 assertion_info;

    Debug.gather_info (
        nullptr,
        "Unexpected application termination",
        0,
        0,
#ifdef ANONYMOUS_BUILD
        "",
        0,
#else
        __FILE__,
        __LINE__,
#endif
#ifndef _EDITOR
        __FUNCTION__,
#else // _EDITOR
        "",
#endif // _EDITOR
        assertion_info
        );

    LPCSTR endline = "\r\n";
    LPSTR buffer = assertion_info + xr_strlen(assertion_info);
    buffer += xr_sprintf(buffer, sizeof(buffer), "Press OK to abort execution%s",endline);

    MessageBox (
        GetTopWindow(NULL),
        assertion_info,
        "Fatal Error",
        MB_OK|MB_ICONERROR|MB_SYSTEMMODAL
        );

    exit (-1);
    // FATAL ("Unexpected application termination");
}
#endif //-!USE_BUG_TRAP
#endif //-LEGACY_CODE

static void handler_base(LPCSTR reason_string)
{
	bool ignore_always = false;
	Debug.backend(
		nullptr,
		reason_string,
		0,
		0,
		DEBUG_INFO,
		ignore_always
	);
}

static void invalid_parameter_handler(
	const wchar_t* expression,
	const wchar_t* function,
	const wchar_t* file,
	unsigned int line,
	uintptr_t reserved
)
{
	bool ignore_always = false;

	string4096 expression_;
	string4096 function_;
	string4096 file_;
	size_t converted_chars = 0;
	// errno_t err =
	if (expression)
		wcstombs_s(
			&converted_chars,
			expression_,
			sizeof(expression_),
			expression,
			_TRUNCATE
		);
	else
		xr_strcpy(expression_, "");

	if (function)
		wcstombs_s(
			&converted_chars,
			function_,
			sizeof(function_),
			function,
			_TRUNCATE
		);
	else
		xr_strcpy(function_, __FUNCTION__);

	if (file)
		wcstombs_s(
			&converted_chars,
			file_,
			sizeof(file_),
			file,
			_TRUNCATE
		);
	else
	{
		line = __LINE__;
		xr_strcpy(file_, __FILE__);
	}

	Debug.backend(
		expression_,
		"invalid parameter",
		0,
		0,
		file_,
		line,
		function_,
		ignore_always
	);
}

static void pure_call_handler()
{
	handler_base("pure virtual function call");
}

#ifdef XRAY_USE_EXCEPTIONS
static void unexpected_handler()
{
    handler_base("unexpected program termination");
}
#endif // XRAY_USE_EXCEPTIONS

static void abort_handler(int signal)
{
	handler_base("application is aborting");
}

static void floating_point_handler(int signal)
{
	handler_base("floating point error");
}

static void illegal_instruction_handler(int signal)
{
	handler_base("illegal instruction");
}

// static void storage_access_handler (int signal)
// {
// handler_base ("illegal storage access");
// }

static void termination_handler(int signal)
{
	handler_base("termination with exit code 3");
}

void debug_on_thread_spawn()
{
#ifdef USE_BUG_TRAP
    BT_SetTerminate();
#else // USE_BUG_TRAP
	//std::set_terminate (_terminate);
#endif // USE_BUG_TRAP

	_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
	signal(SIGABRT, abort_handler);
	signal(SIGABRT_COMPAT, abort_handler);
	signal(SIGFPE, floating_point_handler);
	signal(SIGILL, illegal_instruction_handler);
	signal(SIGINT, 0);
	// signal (SIGSEGV, storage_access_handler);
	signal(SIGTERM, termination_handler);

	_set_invalid_parameter_handler(&invalid_parameter_handler);

	_set_new_mode(1);
	_set_new_handler(&out_of_memory_handler);
	// std::set_new_handler (&std_out_of_memory_handler);

	_set_purecall_handler(&pure_call_handler);

#if 0// should be if we use exceptions
    std::set_unexpected(_terminate);
#endif
}

void xrDebug::_initialize(const bool& dedicated)
{
	static bool is_dedicated = dedicated;

	*g_bug_report_file = 0;

	debug_on_thread_spawn();

#ifdef USE_BUG_TRAP
    SetupExceptionHandler(is_dedicated);
#endif // USE_BUG_TRAP
	previous_filter = ::SetUnhandledExceptionFilter(UnhandledFilter); // exception handler to all "unhandled" exceptions

#if 0
    struct foo
    {
        static void recurs(const u32& count)
        {
            if (!count)
                return;

            _alloca (4096);
            recurs (count - 1);
        }
    };
    foo::recurs (u32(-1));
    std::terminate ();
#endif // 0
}
#endif
