/*
** Machine code management.
** Copyright (C) 2005-2021 Mike Pall. See Copyright Notice in luajit.h
*/

#define lj_mcode_c
#define LUA_CORE

#include "lj_obj.h"
#if LJ_HASJIT
#include "lj_gc.h"
#include "lj_err.h"
#include "lj_jit.h"
#include "lj_mcode.h"
#include "lj_trace.h"
#include "lj_dispatch.h"
#include "lj_prng.h"
#endif
#if LJ_HASJIT || LJ_HASFFI
#include "lj_vm.h"
#endif

/* -- OS-specific functions ----------------------------------------------- */

#if LJ_HASJIT || LJ_HASFFI

/* Define this if you want to run LuaJIT with Valgrind. */
#ifdef LUAJIT_USE_VALGRIND
#include <valgrind/valgrind.h>
#endif

#if LJ_TARGET_IOS
void sys_icache_invalidate(void *start, size_t len);
#endif

/* Synchronize data/instruction cache. */
void lj_mcode_sync(void *start, void *end)
{
#ifdef LUAJIT_USE_VALGRIND
  VALGRIND_DISCARD_TRANSLATIONS(start, (char *)end-(char *)start);
#endif
#if LJ_TARGET_X86ORX64
  UNUSED(start); UNUSED(end);
#elif LJ_TARGET_IOS
  sys_icache_invalidate(start, (char *)end-(char *)start);
#elif LJ_TARGET_PPC
  lj_vm_cachesync(start, end);
#elif defined(__GNUC__) || defined(__clang__)
  __clear_cache(start, end);
#else
#error "Missing builtin to flush instruction cache"
#endif
}

#endif

#if LJ_HASJIT

#if LJ_TARGET_WINDOWS

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#define MCPROT_RW	PAGE_READWRITE
#define MCPROT_RX	PAGE_EXECUTE_READ
#define MCPROT_RWX	PAGE_EXECUTE_READWRITE

static void *mcode_alloc_at(jit_State *J, uintptr_t hint, size_t sz, DWORD prot)
{
  void *p = LJ_WIN_VALLOC((void *)hint, sz,
			  MEM_RESERVE|MEM_COMMIT|MEM_TOP_DOWN, prot);
  if (!p && !hint)
    lj_trace_err(J, LJ_TRERR_MCODEAL);
  return p;
}

#if LJ_64
static int mcpool_free(void *p, size_t sz);
#endif

static void mcode_free(jit_State *J, void *p, size_t sz)
{
  UNUSED(J); UNUSED(sz);
#if LJ_64
  if (mcpool_free(p, sz)) return;
#endif
  VirtualFree(p, 0, MEM_RELEASE);
}

static int mcode_setprot(void *p, size_t sz, DWORD prot)
{
  DWORD oprot;
  return !LJ_WIN_VPROTECT(p, sz, prot, &oprot);
}

#elif LJ_TARGET_POSIX

#include <sys/mman.h>

#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS	MAP_ANON
#endif

#define MCPROT_RW	(PROT_READ|PROT_WRITE)
#define MCPROT_RX	(PROT_READ|PROT_EXEC)
#define MCPROT_RWX	(PROT_READ|PROT_WRITE|PROT_EXEC)

static void *mcode_alloc_at(jit_State *J, uintptr_t hint, size_t sz, int prot)
{
  void *p = mmap((void *)hint, sz, prot, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) {
    if (!hint) lj_trace_err(J, LJ_TRERR_MCODEAL);
    p = NULL;
  }
  return p;
}

static void mcode_free(jit_State *J, void *p, size_t sz)
{
  UNUSED(J);
  munmap(p, sz);
}

static int mcode_setprot(void *p, size_t sz, int prot)
{
  return mprotect(p, sz, prot);
}

#else

#error "Missing OS support for explicit placement of executable memory"

#endif

/* -- MCode area protection ----------------------------------------------- */

#if LUAJIT_SECURITY_MCODE == 0

/* Define this ONLY if page protection twiddling becomes a bottleneck.
**
** It's generally considered to be a potential security risk to have
** pages with simultaneous write *and* execute access in a process.
**
** Do not even think about using this mode for server processes or
** apps handling untrusted external data.
**
** The security risk is not in LuaJIT itself -- but if an adversary finds
** any *other* flaw in your C application logic, then any RWX memory pages
** simplify writing an exploit considerably.
*/
#define MCPROT_GEN	MCPROT_RWX
#define MCPROT_RUN	MCPROT_RWX

static void mcode_protect(jit_State *J, int prot)
{
  UNUSED(J); UNUSED(prot); UNUSED(mcode_setprot);
}

#else

/* This is the default behaviour and much safer:
**
** Most of the time the memory pages holding machine code are executable,
** but NONE of them is writable.
**
** The current memory area is marked read-write (but NOT executable) only
** during the short time window while the assembler generates machine code.
*/
#define MCPROT_GEN	MCPROT_RW
#define MCPROT_RUN	MCPROT_RX

/* Protection twiddling failed. Probably due to kernel security. */
static LJ_NOINLINE void mcode_protfail(jit_State *J)
{
  lua_CFunction panic = J2G(J)->panic;
  if (panic) {
    lua_State *L = J->L;
    setstrV(L, L->top++, lj_err_str(L, LJ_ERR_JITPROT));
    panic(L);
  }
}

/* Change protection of MCode area. */
static void mcode_protect(jit_State *J, int prot)
{
  if (J->mcprot != prot) {
    if (LJ_UNLIKELY(mcode_setprot(J->mcarea, J->szmcarea, prot)))
      mcode_protfail(J);
    J->mcprot = prot;
  }
}

#endif

/* -- MCode area allocation ----------------------------------------------- */

#if LJ_64
#define mcode_validptr(p)	(p)
#else
#define mcode_validptr(p)	((p) && (uintptr_t)(p) < 0xffff0000)
#endif

#ifdef LJ_TARGET_JUMPRANGE

#if LJ_TARGET_WINDOWS && LJ_64
typedef PVOID (WINAPI *LJ_PFN_VirtualAlloc2)(
  HANDLE Process, PVOID BaseAddress, SIZE_T Size,
  ULONG AllocationType, ULONG PageProtection,
  PVOID ExtendedParameters, ULONG ParameterCount);

typedef struct _LJ_MEM_ADDRESS_REQUIREMENTS {
  PVOID LowestStartingAddress;
  PVOID HighestEndingAddress;
  SIZE_T Alignment;
} LJ_MEM_ADDRESS_REQUIREMENTS;

typedef struct _LJ_MEM_EXTENDED_PARAMETER {
  DWORD64 TypeAndReserved; /* bits 0..7 = Type (1 = MemExtendedParameterAddressRequirements) */
  PVOID Pointer;
} LJ_MEM_EXTENDED_PARAMETER;

static void *mcode_alloc_win64_range(uintptr_t lo, uintptr_t hi, size_t sz,
				     DWORD type, DWORD prot)
{
  /* 1. Fast path: VirtualAlloc2 (Windows 10 1803+) asks the kernel VAD tree directly in 1 syscall. */
  static LJ_PFN_VirtualAlloc2 s_pfnVirtualAlloc2 = NULL;
  static int s_resolved = 0;
  if (!s_resolved) {
    HMODULE hKb = GetModuleHandleA("kernelbase.dll");
    if (hKb)
      s_pfnVirtualAlloc2 = (LJ_PFN_VirtualAlloc2)GetProcAddress(hKb, "VirtualAlloc2");
    s_resolved = 1;
  }

  /* Align lo up to 64KB, hi down to 64KB-1 (exact VirtualAlloc2 requirement). */
  lo = (lo + 0xFFFFu) & ~(uintptr_t)0xFFFFu;
  hi = (hi & ~(uintptr_t)0xFFFFu) - 1u;
  if (lo < 0x10000u) lo = 0x10000u;
  if (hi <= lo || (hi - lo + 1u) < sz)
    return NULL;

  if (s_pfnVirtualAlloc2) {
    LJ_MEM_ADDRESS_REQUIREMENTS req;
    LJ_MEM_EXTENDED_PARAMETER ext;
    req.LowestStartingAddress = (PVOID)lo;
    req.HighestEndingAddress = (PVOID)hi;
    req.Alignment = 0x10000u;
    ext.TypeAndReserved = 1u; /* MemExtendedParameterAddressRequirements */
    ext.Pointer = &req;
    void *p = s_pfnVirtualAlloc2(GetCurrentProcess(), NULL, sz,
                                 type, prot, &ext, 1);
    if (p)
      return p;
    /* The kernel searched the whole range. Walking it again can't find more,
    ** and is very slow once the range is full of small heap regions. */
    if (GetLastError() == ERROR_NOT_ENOUGH_MEMORY)
      return NULL;
  }

  /* 2. Fallback: VirtualQuery walk finds the first actual MEM_FREE hole instead of blind probing. */
  uintptr_t cur = lo;
  while (cur + sz <= hi + 1u) {
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery((LPCVOID)cur, &mbi, sizeof(mbi)))
      break;
    uintptr_t regBase = (uintptr_t)mbi.BaseAddress;
    uintptr_t regEnd = regBase + mbi.RegionSize;
    if (mbi.State == MEM_FREE) {
      uintptr_t cand = (cur + 0xFFFFu) & ~(uintptr_t)0xFFFFu;
      if (cand >= regBase && cand + sz <= regEnd && cand + sz <= hi + 1u) {
        void *p = LJ_WIN_VALLOC((void *)cand, sz, type, prot);
        if (p)
          return p;
      }
    }
    if (regEnd <= cur)
      break;
    cur = (regEnd + 0xFFFFu) & ~(uintptr_t)0xFFFFu;
  }
  return NULL;
}

/* Address space near our code, set aside before the process heap grows into it.
** Every MCode area must be within jump range of the VM, but heap allocations
** eventually fill that range. No area could be allocated from then on, so each
** hot loop was recorded, assembled, thrown away and tried again forever.
** Only address space is reserved. Memory is committed one area at a time.
*/
#define MCPOOL_SLOT	((size_t)0x10000u)
#define MCPOOL_SLOTS	1024u

static SRWLOCK mcpool_lock = SRWLOCK_INIT;  /* Shared by all Lua states. */
static char *mcpool_base = NULL;
static int mcpool_tried = 0;
static uint8_t mcpool_used[MCPOOL_SLOTS];

/* Allowed address range for MCode areas. */
static void mcode_win64_window(uintptr_t *lo, uintptr_t *hi)
{
  uintptr_t target = (uintptr_t)(void *)lj_vm_exit_handler & ~(uintptr_t)0xffff;
  uintptr_t range = (1u << (LJ_TARGET_JUMPRANGE-1)) - (1u << 21) - 0x10000u;
  *lo = (target > range) ? (target - range) : 0x10000u;
  *hi = target + range;
}

/* Reserve the pool. Called when a Lua state sets up the JIT compiler. */
void lj_mcode_pool_init(void)
{
  AcquireSRWLockExclusive(&mcpool_lock);
  if (!mcpool_tried) {
    uintptr_t lo, hi;
    mcpool_tried = 1;
    mcode_win64_window(&lo, &hi);
    mcpool_base = (char *)mcode_alloc_win64_range(lo, hi,
      MCPOOL_SLOT*MCPOOL_SLOTS, MEM_RESERVE, PAGE_NOACCESS);
  }
  ReleaseSRWLockExclusive(&mcpool_lock);
}

static void *mcpool_alloc(size_t sz, DWORD prot)
{
  uint32_t need = (uint32_t)((sz + MCPOOL_SLOT-1) / MCPOOL_SLOT);
  uint32_t i, run = 0;
  void *p = NULL;
  if (!mcpool_base) return NULL;
  AcquireSRWLockExclusive(&mcpool_lock);
  for (i = 0; i < MCPOOL_SLOTS; i++) {
    run = mcpool_used[i] ? 0 : run+1;
    if (run == need) {
      uint32_t first = i+1-need;
      p = VirtualAlloc(mcpool_base + first*MCPOOL_SLOT, sz, MEM_COMMIT, prot);
      if (p) memset(mcpool_used + first, 1, need);
      break;
    }
  }
  ReleaseSRWLockExclusive(&mcpool_lock);
  return p;
}

/* Returns 0 if the area doesn't belong to the pool. */
static int mcpool_free(void *p, size_t sz)
{
  size_t ofs = (size_t)((char *)p - mcpool_base);
  if (!mcpool_base || ofs >= MCPOOL_SLOT*MCPOOL_SLOTS) return 0;
  AcquireSRWLockExclusive(&mcpool_lock);
  VirtualFree(p, sz, MEM_DECOMMIT);
  memset(mcpool_used + ofs/MCPOOL_SLOT, 0, (sz + MCPOOL_SLOT-1)/MCPOOL_SLOT);
  ReleaseSRWLockExclusive(&mcpool_lock);
  return 1;
}
#endif

/* Get memory within relative jump distance of our code in 64 bit mode. */
static void *mcode_alloc(jit_State *J, size_t sz)
{
  /* Target an address in the static assembler code (64K aligned).
  ** Try addresses within a distance of target-range/2+1MB..target+range/2-1MB.
  ** Use half the jump range so every address in the range can reach any other.
  */
#if LJ_TARGET_MIPS
  /* Use the middle of the 256MB-aligned region. */
  uintptr_t target = ((uintptr_t)(void *)lj_vm_exit_handler &
		      ~(uintptr_t)0x0fffffffu) + 0x08000000u;
#else
  uintptr_t target = (uintptr_t)(void *)lj_vm_exit_handler & ~(uintptr_t)0xffff;
#endif
  const uintptr_t range = (1u << (LJ_TARGET_JUMPRANGE-1)) - (1u << 21);
  /* First try a contiguous area below the last one. */
  uintptr_t hint = J->mcarea ? (uintptr_t)J->mcarea - sz : 0;
#if LJ_TARGET_WINDOWS && LJ_64
  {
    void *p = mcpool_alloc(sz, MCPROT_GEN);
    if (p) return p;
  }
  if (mcode_validptr(hint)) {
    void *p = mcode_alloc_at(J, hint, sz, MCPROT_GEN);
    if (mcode_validptr(p) &&
	((uintptr_t)p + sz - target < range || target - (uintptr_t)p < range))
      return p;
    if (p) mcode_free(J, p, sz);
  }
  {
    uintptr_t lo, hi;
    void *p;
    mcode_win64_window(&lo, &hi);
    p = mcode_alloc_win64_range(lo, hi, sz, MEM_RESERVE|MEM_COMMIT, MCPROT_GEN);
    if (mcode_validptr(p) &&
	((uintptr_t)p + sz - target < range || target - (uintptr_t)p < range))
      return p;
    if (p) mcode_free(J, p, sz);
  }
#else
  int i;
  /* Limit probing iterations, depending on the available pool size. */
  for (i = 0; i < LJ_TARGET_JUMPRANGE; i++) {
    if (mcode_validptr(hint)) {
      void *p = mcode_alloc_at(J, hint, sz, MCPROT_GEN);

      if (mcode_validptr(p) &&
	  ((uintptr_t)p + sz - target < range || target - (uintptr_t)p < range))
	return p;
      if (p) mcode_free(J, p, sz);  /* Free badly placed area. */
    }
    /* Next try probing 64K-aligned pseudo-random addresses. */
    do {
      hint = lj_prng_u64(&J2G(J)->prng) & ((1u<<LJ_TARGET_JUMPRANGE)-0x10000);
    } while (!(hint + sz < range+range));
    hint = target + hint - range;
  }
#endif
  lj_trace_err(J, LJ_TRERR_MCODEAL);  /* Give up. OS probably ignores hints? */
  return NULL;
}

#else

/* All memory addresses are reachable by relative jumps. */
static void *mcode_alloc(jit_State *J, size_t sz)
{
#if defined(__OpenBSD__) || LJ_TARGET_UWP
  /* Allow better executable memory allocation for OpenBSD W^X mode. */
  void *p = mcode_alloc_at(J, 0, sz, MCPROT_RUN);
  if (p && mcode_setprot(p, sz, MCPROT_GEN)) {
    mcode_free(J, p, sz);
    return NULL;
  }
  return p;
#else
  return mcode_alloc_at(J, 0, sz, MCPROT_GEN);
#endif
}

#endif

/* -- MCode area management ----------------------------------------------- */

/* Allocate a new MCode area. */
static void mcode_allocarea(jit_State *J)
{
  MCode *oldarea = J->mcarea;
  size_t sz = (size_t)J->param[JIT_P_sizemcode] << 10;
  sz = (sz + LJ_PAGESIZE-1) & ~(size_t)(LJ_PAGESIZE - 1);
  J->mcarea = (MCode *)mcode_alloc(J, sz);
  J->szmcarea = sz;
  J->mcprot = MCPROT_GEN;
  J->mctop = (MCode *)((char *)J->mcarea + J->szmcarea);
  J->mcbot = (MCode *)((char *)J->mcarea + sizeof(MCLink));
  ((MCLink *)J->mcarea)->next = oldarea;
  ((MCLink *)J->mcarea)->size = sz;
  J->szallmcarea += sz;
}

/* Free all MCode areas. */
void lj_mcode_free(jit_State *J)
{
  MCode *mc = J->mcarea;
  J->mcarea = NULL;
  J->szallmcarea = 0;
  while (mc) {
    MCode *next = ((MCLink *)mc)->next;
    mcode_free(J, mc, ((MCLink *)mc)->size);
    mc = next;
  }
}

/* -- MCode transactions -------------------------------------------------- */

/* Reserve the remainder of the current MCode area. */
MCode *lj_mcode_reserve(jit_State *J, MCode **lim)
{
  if (!J->mcarea)
    mcode_allocarea(J);
  else
    mcode_protect(J, MCPROT_GEN);
  *lim = J->mcbot;
  return J->mctop;
}

/* Commit the top part of the current MCode area. */
void lj_mcode_commit(jit_State *J, MCode *top)
{
  J->mctop = top;
  mcode_protect(J, MCPROT_RUN);
}

/* Abort the reservation. */
void lj_mcode_abort(jit_State *J)
{
  if (J->mcarea)
    mcode_protect(J, MCPROT_RUN);
}

/* Set/reset protection to allow patching of MCode areas. */
MCode *lj_mcode_patch(jit_State *J, MCode *ptr, int finish)
{
#if LUAJIT_SECURITY_MCODE == 0
  UNUSED(J); UNUSED(ptr); UNUSED(finish);
  return NULL;
#else
  if (finish) {
    if (J->mcarea == ptr)
      mcode_protect(J, MCPROT_RUN);
    else if (LJ_UNLIKELY(mcode_setprot(ptr, ((MCLink *)ptr)->size, MCPROT_RUN)))
      mcode_protfail(J);
    return NULL;
  } else {
    MCode *mc = J->mcarea;
    /* Try current area first to use the protection cache. */
    if (ptr >= mc && ptr < (MCode *)((char *)mc + J->szmcarea)) {
      mcode_protect(J, MCPROT_GEN);
      return mc;
    }
    /* Otherwise search through the list of MCode areas. */
    for (;;) {
      mc = ((MCLink *)mc)->next;
      lj_assertJ(mc != NULL, "broken MCode area chain");
      if (ptr >= mc && ptr < (MCode *)((char *)mc + ((MCLink *)mc)->size)) {
	if (LJ_UNLIKELY(mcode_setprot(mc, ((MCLink *)mc)->size, MCPROT_GEN)))
	  mcode_protfail(J);
	return mc;
      }
    }
  }
#endif
}

/* Limit of MCode reservation reached. */
void lj_mcode_limiterr(jit_State *J, size_t need)
{
  size_t sizemcode, maxmcode;
  lj_mcode_abort(J);
  sizemcode = (size_t)J->param[JIT_P_sizemcode] << 10;
  sizemcode = (sizemcode + LJ_PAGESIZE-1) & ~(size_t)(LJ_PAGESIZE - 1);
  maxmcode = (size_t)J->param[JIT_P_maxmcode] << 10;
  if ((size_t)need > sizemcode)
    lj_trace_err(J, LJ_TRERR_MCODEOV);  /* Too long for any area. */
  if (J->szallmcarea + sizemcode > maxmcode)
    lj_trace_err(J, LJ_TRERR_MCODEAL);
  mcode_allocarea(J);
  lj_trace_err(J, LJ_TRERR_MCODELM);  /* Retry with new area. */
}

#endif
