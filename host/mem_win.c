/* Windows: reserve 4 GB, commit 64 KB chunks on first touch from a vectored exception handler */
#ifdef _WIN32
#include <windows.h>
#include <stdio.h>
#include <wchar.h>
#include <string.h>
int host_replace_storage_file(const char *source, const char *target) {
    return MoveFileExA(source, target, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}
int host_enter_package(void) {
    wchar_t path[32768];
    DWORD n = GetModuleFileNameW(NULL, path, sizeof path / sizeof *path);
    if (!n || n >= sizeof path / sizeof *path) return 0;
    wchar_t *file = wcsrchr(path, L'\\');
    static const wchar_t guest[] = L"mw4x\\game_runtime.bin";
    if (!file || (size_t)(file + 1 - path) + sizeof guest / sizeof *guest > sizeof path / sizeof *path) return 0;
    memcpy(file + 1, guest, sizeof guest);
    DWORD attr = GetFileAttributesW(path);
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) return 0;
    file[1] = 0;
    return SetCurrentDirectoryW(path) != 0;
}

#ifdef MW4X64_PGO_GEN
/* c407: PGO training build (clang -fprofile-instr-generate): the counters are normally written at exit by the C runtime,
   but host_quit ends the process with TerminateProcess (c395), so they are written here; and every 60 s while playing
   (host_pgo_tick from host_hitch), so a crash in a long training session keeps most of the profile. */
int __llvm_profile_write_file(void);
static void pgo_write(void) { int r = __llvm_profile_write_file(); static int n; if (n++ < 3) fprintf(stderr, "[pgo] profile written (%s)\n", r ? "FAILED" : "ok"); }
static void host_pgo_tick(void) { static DWORD last; DWORD t = GetTickCount(); if (!last) last = t; if (t - last >= 60000) { last = t; pgo_write(); } }
#else
static void pgo_write(void) {}
static void host_pgo_tick(void) {}
#endif
void host_quit_win(int code) { fflush(stderr); pgo_write(); TerminateProcess(GetCurrentProcess(), (UINT)code); }   /* c395; c407 PGO */
#include <stdint.h>
#include <stdio.h>
static uint8_t *base;
static LONG CALLBACK commit_on_touch(EXCEPTION_POINTERS *e) {
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    uint8_t *a = (uint8_t *)e->ExceptionRecord->ExceptionInformation[1];
    if (a < base || a >= base + (1ull << 32)) return EXCEPTION_CONTINUE_SEARCH;
    uint8_t *page = (uint8_t *)((uintptr_t)a & ~(uintptr_t)0xffff);
    if (!VirtualAlloc(page, 0x10000, MEM_COMMIT, PAGE_READWRITE)) return EXCEPTION_CONTINUE_SEARCH;
    return EXCEPTION_CONTINUE_EXECUTION;
}
extern void host_crash_report(void *rip);
static LONG WINAPI host_crash(EXCEPTION_POINTERS *e) {   /* a crash in the host or lifted code: log where, then let Windows end the process */
    static int busy; if (busy++) return EXCEPTION_CONTINUE_SEARCH;
    void *rip = (void *)e->ContextRecord->Rip; HMODULE m = GetModuleHandleA(NULL);
    fprintf(stderr, "\n*** NATIVE CRASH: exception %08lx at %p (exe+0x%llx)", e->ExceptionRecord->ExceptionCode, rip, (unsigned long long)((uintptr_t)rip - (uintptr_t)m));
    if (e->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
        uintptr_t a = e->ExceptionRecord->ExceptionInformation[1];
        fprintf(stderr, ", %s address %p", e->ExceptionRecord->ExceptionInformation[0] ? "writing" : "reading", (void *)a);
        if (a >= (uintptr_t)base && a < (uintptr_t)base + (1ull << 32)) fprintf(stderr, " (guest %08llx)", (unsigned long long)(a - (uintptr_t)base));
    }
    fprintf(stderr, "\n"); host_crash_report(rip);
    return EXCEPTION_CONTINUE_SEARCH;
}
static LONG CALLBACK fatal_first_chance(EXCEPTION_POINTERS *e) {   /* crashes the unhandled filter cannot report (stack overflow) */
    DWORD c = e->ExceptionRecord->ExceptionCode;
    if (c == EXCEPTION_STACK_OVERFLOW) {
        static int once; if (once++) return EXCEPTION_CONTINUE_SEARCH;
        fprintf(stderr, "\n*** NATIVE CRASH: stack overflow at %p (thread %lu)\n", (void *)e->ContextRecord->Rip, GetCurrentThreadId());
        host_crash_report((void *)e->ContextRecord->Rip); fflush(stderr);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
uint8_t *guest_memory_reserve(void) {
    SetUnhandledExceptionFilter(host_crash);
    { ULONG g = 256 * 1024; SetThreadStackGuarantee(&g); }   /* room to report a stack overflow on the main thread */
    AddVectoredExceptionHandler(0, fatal_first_chance);
#ifdef MW4X64_MEMVAR
    base = VirtualAlloc(NULL, 1ull << 32, MEM_RESERVE, PAGE_READWRITE);
#else
    base = VirtualAlloc((void *)0x100000000000ull, 1ull << 32, MEM_RESERVE, PAGE_READWRITE);   /* c401: fixed address = rt.h MEM_FIXED_BASE */
    if (!base) fprintf(stderr, "[host] VirtualAlloc of the guest space at %p failed, error %lu\n", (void *)0x100000000000ull, (unsigned long)GetLastError());
#endif
    if (!base) return NULL;
    AddVectoredExceptionHandler(1, commit_on_touch);
    return base;
}
void guest_commit(uint32_t a, uint32_t n) {
    uintptr_t lo = (uintptr_t)a & ~(uintptr_t)0xffff, hi = ((uintptr_t)a + n + 0xffff) & ~(uintptr_t)0xffff;
    if (hi > lo && !VirtualAlloc(base + lo, hi - lo, MEM_COMMIT, PAGE_READWRITE)) fprintf(stderr, "[host] commit %08x+%x failed\n", a, n);
}
#endif

/* c370: sampling profiler. A background thread stops the main thread every 2 ms, notes where it was (lifted game
   function, our runtime, or a system DLL such as the graphics driver) and every 20 s writes the top entries to the log
   as "[prof]" lines. MW4X64_PROFILE=0 turns it off. */
#ifdef _WIN32
#include "../rt.h"
#include "../rt_call.h"
#include <stdlib.h>
#include <string.h>
static HANDLE prof_main;
static struct pfn { uintptr_t p; uint32_t a; } *prof_fn; static int prof_nfn; static uintptr_t prof_lo, prof_hi;
static int pfn_cmp(const void *x, const void *y) { uintptr_t a = ((const struct pfn *)x)->p, b = ((const struct pfn *)y)->p; return a < b ? -1 : a > b; }
#define PROF_SLOTS 8192
static struct { uint64_t key; uint32_t n; } prof_h[PROF_SLOTS];      /* key: guest address, or 0x1_0000_0000 + module base>>16 */
static uint32_t prof_total, prof_lifted, prof_runtime, prof_other;
extern const char *volatile host_cur_dll, *volatile host_cur_name;
static struct { const char *d, *n; } prof_nm[255]; static int prof_nnm;   /* c373: import / COM method being run for the game */
static int prof_name(const char *d, const char *n) { if (!n) return 0;
    for (int i = 0; i < prof_nnm; i++) if (prof_nm[i].n == n && prof_nm[i].d == d) return i + 1;
    if (prof_nnm < 255) { prof_nm[prof_nnm].d = d; prof_nm[prof_nnm].n = n; return ++prof_nnm; } return 0; }
static void prof_add(uint64_t key) {
    uint32_t i = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 51) & (PROF_SLOTS - 1);
    for (int k = 0; k < PROF_SLOTS; k++, i = (i + 1) & (PROF_SLOTS - 1)) {
        if (prof_h[i].key == key) { prof_h[i].n++; return; }
        if (!prof_h[i].n) { prof_h[i].key = key; prof_h[i].n = 1; return; }
    }
}
static void prof_keyname(uint64_t k, char *out, size_t n) {
    if (k >> 32) { char nm[MAX_PATH] = "?"; uint32_t mk = (uint32_t)k; int ni = (int)((k >> 40) & 0xff);
        if (mk == 0xffffffffu) strcpy(nm, "MW4x64 runtime (host code)"); else GetModuleFileNameA((HMODULE)(uintptr_t)((uint64_t)mk << 16), nm, sizeof nm);
        const char *b = strrchr(nm, '\\');
        if (ni && ni <= prof_nnm) snprintf(out, n, "%s  (game called %s!%s)", b ? b + 1 : nm, prof_nm[ni - 1].d, prof_nm[ni - 1].n);
        else snprintf(out, n, "%s", b ? b + 1 : nm); }
    else snprintf(out, n, "f_%06x", (uint32_t)k);
}
/* c385: samples of the current frame (ring), reported for a slow frame by host_hitch() */
static volatile uint64_t prof_fr[1024]; static volatile uint32_t prof_frn; static int prof_on;
int host_write_profile(const char *sec, const char *key, const char *value, const char *path) {
    char full[32768];
    DWORD n = GetFullPathNameA(path, (DWORD)sizeof full, full, NULL);
    if (!n || n >= sizeof full) return 0;
    return WritePrivateProfileStringA(sec, key, value, full) != 0;
}
void host_hitch(double ms) { host_pgo_tick();
    extern char host_fr_files[8][40]; extern int host_fr_nf; extern uint64_t host_fr_read;
    static uint32_t start; static int nrep; uint32_t end = prof_frn;
    if (ms >= 60 && nrep < 150) { nrep++;
        uint32_t from = end - start > 1024 ? end - 1024 : start, tot = end - from;
        fprintf(stderr, "[hitch] frame took %.0f ms: %u profiler samples, %d files opened, %.1f MB read", ms, tot, host_fr_nf, host_fr_read / 1048576.0);
        for (int i = 0; i < host_fr_nf && i < 8; i++) fprintf(stderr, "%s%s", i ? ", " : " (", host_fr_files[i]); fprintf(stderr, "%s\n", host_fr_nf ? (host_fr_nf > 8 ? ", ...)" : ")") : "");
        if (prof_on && tot) { uint64_t key[24]; uint32_t cnt[24]; int nk = 0;
            for (uint32_t i = from; i != end; i++) { uint64_t k = prof_fr[i & 1023]; int j; for (j = 0; j < nk; j++) if (key[j] == k) { cnt[j]++; break; } if (j == nk && nk < 24) { key[nk] = k; cnt[nk++] = 1; } }
            for (int r = 0; r < 6 && nk; r++) { int b = 0; for (int j = 1; j < nk; j++) if (cnt[j] > cnt[b]) b = j; if (!cnt[b]) break;
                char nm[300]; prof_keyname(key[b], nm, sizeof nm); fprintf(stderr, "[hitch]   %3.0f%%  %s\n", cnt[b] * 100.0 / tot, nm); cnt[b] = 0; } }
        fflush(stderr); }
    { extern void host_input_guard(int arm, double frame_ms);
      extern int host_fr_mission_open;
      host_input_guard(ms >= 150 && host_fr_mission_open, ms);
      host_fr_mission_open = 0; }
    start = end; host_fr_nf = 0; host_fr_read = 0;
}
/* c393: where in MW4x64's own host code the samples fall (RVA, 16-byte buckets), resolved with bin\MW4x64.map */
#define RVA_SLOTS 4096
static struct { uint32_t rva, n; } prof_rva[RVA_SLOTS];
static void prof_rva_add(uint32_t rva) { uint32_t b = rva & ~15u, h = (b * 2654435761u) >> 20;
    for (int i = 0; i < RVA_SLOTS; i++) { uint32_t k = (h + i) & (RVA_SLOTS - 1); if (prof_rva[k].rva == b) { prof_rva[k].n++; return; } if (!prof_rva[k].n) { prof_rva[k].rva = b; prof_rva[k].n = 1; return; } } }
static void prof_report(void) {
    if (!prof_total) return;
    int idx[40]; int ni = 0;
    for (int r = 0; r < 40; r++) { int best = -1; for (int i = 0; i < PROF_SLOTS; i++) { if (!prof_h[i].n) continue; int used = 0; for (int j = 0; j < ni; j++) if (idx[j] == i) used = 1; if (used) continue; if (best < 0 || prof_h[i].n > prof_h[best].n) best = i; } if (best < 0) break; idx[ni++] = best; }
    fprintf(stderr, "[prof] %u samples: lifted game code %.1f%%, MW4x64 runtime %.1f%%, other modules (driver, system, waiting) %.1f%%\n",
            prof_total, prof_lifted * 100.0 / prof_total, prof_runtime * 100.0 / prof_total, prof_other * 100.0 / prof_total);
    for (int j = 0; j < ni; j++) { uint64_t k = prof_h[idx[j]].key; double pc = prof_h[idx[j]].n * 100.0 / prof_total;
        if (k >> 32) { char nm[MAX_PATH] = "?"; uint32_t mk = (uint32_t)k; int ni = (int)((k >> 40) & 0xff);
            if (mk == 0xffffffffu) strcpy(nm, "MW4x64 runtime (host code)"); else GetModuleFileNameA((HMODULE)(uintptr_t)((uint64_t)mk << 16), nm, sizeof nm);
            const char *b = strrchr(nm, '\\');
            if (ni && ni <= prof_nnm) fprintf(stderr, "[prof]   %5.1f%%  %s  (game called %s!%s)\n", pc, b ? b + 1 : nm, prof_nm[ni - 1].d, prof_nm[ni - 1].n);
            else fprintf(stderr, "[prof]   %5.1f%%  %s\n", pc, b ? b + 1 : nm); }
        else fprintf(stderr, "[prof]   %5.1f%%  f_%06x\n", pc, (uint32_t)k); }
    { int top[20]; int nt = 0; for (int r = 0; r < 20; r++) { int b = -1; for (int i = 0; i < RVA_SLOTS; i++) { if (!prof_rva[i].n) continue; int u = 0; for (int j = 0; j < nt; j++) if (top[j] == i) u = 1; if (u) continue; if (b < 0 || prof_rva[i].n > prof_rva[b].n) b = i; } if (b < 0) break; top[nt++] = b; }
      fprintf(stderr, "[prof] host code by function start (MW4x64.exe RVA, see bin\\MW4x64.map):");
      for (int j = 0; j < nt; j++) fprintf(stderr, "%s %x %.1f%%", j % 5 ? "," : "\n[prof]   ", prof_rva[top[j]].rva, prof_rva[top[j]].n * 100.0 / prof_total);
      fprintf(stderr, "\n"); memset(prof_rva, 0, sizeof prof_rva); }
    fflush(stderr);
    memset(prof_h, 0, sizeof prof_h); prof_total = prof_lifted = prof_runtime = prof_other = 0;
}
static DWORD WINAPI prof_thread(LPVOID u) {
    (void)u; DWORD last = GetTickCount();
    HMODULE self = GetModuleHandleA(NULL);
    for (;;) {
        Sleep(2);
        if (SuspendThread(prof_main) == (DWORD)-1) continue;
        CONTEXT c; memset(&c, 0, sizeof c); c.ContextFlags = CONTEXT_CONTROL;
        BOOL ok = GetThreadContext(prof_main, &c);
        const char *cd = host_cur_dll, *cn = host_cur_name;
        ResumeThread(prof_main);
        if (!ok) continue;
        uintptr_t rip = (uintptr_t)c.Rip; prof_total++;
        /* c410: with ThinLTO the runtime's functions sit between the lifted ones, so "nearest lifted function below rip"
           misattributed runtime code. Use the x64 unwind table: the function containing rip (following chained entries of
           split hot/cold parts) is lifted only if it starts exactly at a lifted function's entry. Code inlined into a
           lifted function counts for that function. */
        uintptr_t fstart = 0;
        { DWORD64 ib = 0; PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry((DWORD64)rip, &ib, NULL);
          for (int g = 0; rf && g < 8; g++) { const uint8_t *ui = (const uint8_t *)(uintptr_t)(ib + rf->UnwindData);
              if (!((ui[0] >> 3) & 0x4)) break;   /* UNW_FLAG_CHAININFO */
              rf = (PRUNTIME_FUNCTION)(ui + 4 + ((ui[2] + 1) & ~1) * 2); }
          if (rf) fstart = (uintptr_t)(ib + rf->BeginAddress); }
        int f = -1;
        if (fstart && fstart >= prof_lo && fstart < prof_hi) {
            int lo = 0, hi = prof_nfn - 1; while (lo <= hi) { int m = (lo + hi) / 2; if (prof_fn[m].p == fstart) { f = m; break; } if (prof_fn[m].p < fstart) lo = m + 1; else hi = m - 1; } }
        if (f >= 0) { prof_lifted++; prof_add(prof_fn[f].a); prof_fr[prof_frn & 1023] = prof_fn[f].a; prof_frn++; }
        else {
            HMODULE m = NULL; GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)rip, &m);
            uint64_t nk = (uint64_t)prof_name(cd, cn) << 40;
            uint64_t key = (m == self) ? (0x100000000ull | nk | 0xffffffffull) : (0x100000000ull | nk | (((uint64_t)(uintptr_t)m >> 16) & 0xffffffffull));
            if (m == self) { prof_runtime++; prof_rva_add((uint32_t)((fstart ? fstart : rip) - (uintptr_t)self)); } else prof_other++;   /* c410: by function start */
            prof_add(key); prof_fr[prof_frn & 1023] = key; prof_frn++;
        }
        if (GetTickCount() - last >= 20000) { last = GetTickCount(); prof_report(); }
    }
    return 0;
}
void host_prof_start(void) {
    const char *e = getenv("MW4X64_PROFILE"); if (e && *e == '0') return; prof_on = 1;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &prof_main, THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0);
    prof_fn = malloc(sizeof *prof_fn * (size_t)NFUNCS); if (!prof_fn) return;
    for (int k = 0; k < NFUNCS; k++) { prof_fn[k].p = (uintptr_t)FUNCS[k].fn; prof_fn[k].a = FUNCS[k].addr; }
    qsort(prof_fn, NFUNCS, sizeof *prof_fn, pfn_cmp); prof_nfn = NFUNCS;
    prof_lo = prof_fn[0].p; prof_hi = prof_fn[NFUNCS - 1].p + 0x10000;
    CreateThread(NULL, 0, prof_thread, NULL, 0, NULL);
    fprintf(stderr, "[prof] sampling profiler on (every 2 ms, report every 20 s; MW4X64_PROFILE=0 turns it off)\n");
}
#endif
