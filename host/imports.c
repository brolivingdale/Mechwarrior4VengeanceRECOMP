#include <pthread.h>
/* Win32 / CRT imports (Linux emulation for bring-up). Each function follows the guest calling convention:
   arguments at [esp+4..], result in eax, stdcall pops its arguments (RET_STD), cdecl does not (RET_C). */
#include "host.h"
#include <time.h>
#include <unistd.h>
#include <errno.h>
#include <sys/stat.h>
#include <dirent.h>
#include <strings.h>
#include <ctype.h>
#include <math.h>

static uint32_t last_error;
#define DEF(name) static void name(CPU *C)

/* ================= KERNEL32 ================= */
#define HMOD_EXE 0x00400000u
#define HMOD_K32 0x7c800000u
#define HMOD_U32 0x77d40000u
DEF(k_GetModuleHandleA) { uint32_t n = ARG(0);
    if (!n) RET_STD(1, HMOD_EXE);
    const char *s = GSTR(n);
    if (!strncasecmp(s, "kernel32", 8)) RET_STD(1, HMOD_K32);
    if (!strncasecmp(s, "user32", 6)) RET_STD(1, HMOD_U32);
    fprintf(stderr, "[host] GetModuleHandleA(%s) -> 0\n", s); RET_STD(1, 0); }

DEF(k_GetLastError) { RET_STD(0, last_error); }
DEF(k_SetLastError) { last_error = ARG(0); RET_STD(1, 0); }
DEF(k_GetVersionExA) { uint32_t p = ARG(0); W32(p + 4, 5); W32(p + 8, 1); W32(p + 12, 2600); W32(p + 16, 2); strcpy(GSTR(p + 20), "Service Pack 3"); RET_STD(1, 1); }
DEF(k_GetStartupInfoA) { uint32_t p = ARG(0); memset(GP(p), 0, 68); W32(p, 68); RET_STD(1, 0); }
DEF(k_GetModuleFileNameA) { uint32_t buf = ARG(1), n = ARG(2); extern int host_portable_launch; const char *s = host_portable_launch ? "C:\\MW4\\MW4x64.exe" : "C:\\MW4\\mw4x\\MW4x64.exe";
    strncpy(GSTR(buf), s, n); RET_STD(3, strlen(s)); }
static uint64_t t0_ns;
static uint64_t now_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec; }
DEF(k_GetTickCount) { RET_STD(0, (uint32_t)((now_ns() - t0_ns) / 1000000 + 100000)); }
DEF(w_timeGetTime) { RET_STD(0, (uint32_t)((now_ns() - t0_ns) / 1000000 + 100000)); }
DEF(w_timeBeginPeriod) { RET_STD(1, 0); }
DEF(w_timeEndPeriod) { RET_STD(1, 0); }
DEF(k_QueryPerformanceFrequency) { W64(ARG(0), 10000000ull); RET_STD(1, 1); }
DEF(k_QueryPerformanceCounter) { W64(ARG(0), (now_ns() - t0_ns) / 100 + 1000000); RET_STD(1, 1); }
void r_desktop(int *w, int *h);
static uint32_t st_guest_sleep_ms, st_guest_sleeps;   /* c373: shown in the [perf] line */
static void stall_check(CPU *C, const char *what, uint32_t h);   /* c374, threads.inc */
static double host_last_frame_ms;   /* c374: time of the last EndScene (stall detector) */
DEF(k_Sleep) { stall_check(C, "Sleep", ARG(0)); st_guest_sleep_ms += ARG(0); st_guest_sleeps++; usleep(ARG(0) * 1000); RET_STD(1, 0); }
DEF(k_GetCurrentProcessId) { RET_STD(0, 1234); }
DEF(k_GetCurrentProcess) { RET_STD(0, 0xffffffffu); }
DEF(k_GetCurrentThread) { RET_STD(0, 0xfffffffeu); }
DEF(k_GlobalMemoryStatus) { uint32_t p = ARG(0); W32(p, 32); W32(p + 4, 30); W32(p + 8, 0x7fff0000u); W32(p + 12, 0x7fff0000u);
    W32(p + 16, 0x7fff0000u); W32(p + 20, 0x7fff0000u); W32(p + 24, 0x7ffe0000u); W32(p + 28, 0x7ffe0000u); RET_STD(1, 0); }
DEF(k_GetSystemInfo) { uint32_t p = ARG(0); memset(GP(p), 0, 36); W32(p + 4, 4096); W32(p + 8, 0x10000); W32(p + 12, 0x7ffeffff);
    W32(p + 16, 1); W32(p + 20, 1); W32(p + 24, 586); W32(p + 28, 0x10000); W16(p + 32, 6); RET_STD(1, 0); }
DEF(k_SetErrorMode) { RET_STD(1, 0); }
DEF(k_SetUnhandledExceptionFilter) { RET_STD(1, 0); }
DEF(k_OutputDebugStringA) { const char *m = GSTR(ARG(0)); fprintf(stderr, "[dbg] %s", m);
    if (strstr(m, "STOP") || strstr(m, "Duplicate free") || strstr(m, "corrupted")) {   /* game fatal error: show who called */
        fprintf(stderr, "\n[host] game error - code addresses on the guest stack:");
        for (int k = 0, n = 0; k < 2048 && n < 40; k++) { uint32_t v = R32(C->esp + 4 * k); if ((v >= 0x401000 && v < 0x742000) || (v >= 0x89e000 && v < 0xd77000)) { fprintf(stderr, " %08x", v); n++; } }
        fprintf(stderr, "\n");
    }
    RET_STD(1, 0); }
DEF(k_GetACP) { RET_STD(0, 1252); }
DEF(k_GetCPInfo) { uint32_t p = ARG(1); memset(GP(p), 0, 20); W32(p, 1); W8(p + 4, '?'); RET_STD(2, 1); }
DEF(k_IsDBCSLeadByte) { RET_STD(1, 0); }
DEF(k_lstrlenA) { RET_STD(1, ARG(0) ? strlen(GSTR(ARG(0))) : 0); }
DEF(k_lstrcmpiA) { RET_STD(2, (uint32_t)strcasecmp(GSTR(ARG(0)), GSTR(ARG(1)))); }
DEF(k_GetEnvironmentVariableA) { RET_STD(3, 0); }
DEF(k_GetWindowsDirectoryA) { strcpy(GSTR(ARG(0)), "C:\\WINDOWS"); RET_STD(2, 10); }
DEF(k_GetSystemDirectoryA) { strcpy(GSTR(ARG(0)), "C:\\WINDOWS\\system32"); RET_STD(2, 19); }
DEF(k_GetComputerNameA) { strcpy(GSTR(ARG(0)), "MW4X64"); W32(ARG(1), 6); RET_STD(2, 1); }
DEF(k_FreeLibrary) { RET_STD(1, 1); }
/* memory */
/* VirtualAlloc: 64 KB aligned blocks carved from the guest heap; the raw block is remembered so VirtualFree(MEM_RELEASE) can give it back */
#define NVA 4096
static uint32_t va_al[NVA], va_raw[NVA]; static pthread_mutex_t va_mx = PTHREAD_MUTEX_INITIALIZER;
DEF(k_VirtualAlloc) { uint32_t a = ARG(0), n = ARG(1); if (a) RET_STD(4, a); uint32_t raw = gheap_alloc(n + 0x10000); uint32_t r = (raw + 0xffff) & ~0xffffu;
    pthread_mutex_lock(&va_mx); for (int k = 0; k < NVA; k++) if (!va_al[k]) { va_al[k] = r; va_raw[k] = raw; break; } pthread_mutex_unlock(&va_mx);
    RET_STD(4, r); }   /* Win32 allocation granularity is 64 KB */
DEF(k_VirtualFree) { uint32_t a = ARG(0), raw = 0;
    if (ARG(2) & 0x8000) { pthread_mutex_lock(&va_mx); for (int k = 0; k < NVA; k++) if (va_al[k] == a) { raw = va_raw[k]; va_al[k] = 0; break; } pthread_mutex_unlock(&va_mx); }
    if (raw) gheap_free(raw); RET_STD(3, 1); }   /* MEM_DECOMMIT keeps the block */
DEF(k_VirtualQuery) { uint32_t p = ARG(1); memset(GP(p), 0, 28); W32(p, ARG(0) & ~4095u); W32(p + 12, 4096); W32(p + 16, 0x1000); W32(p + 20, 4); RET_STD(3, 28); }
DEF(k_GlobalAlloc) { RET_STD(2, gheap_alloc(ARG(1))); }
DEF(k_GlobalLock) { RET_STD(1, ARG(0)); }
DEF(k_GlobalUnlock) { RET_STD(1, 1); }
DEF(k_LocalAlloc) { RET_STD(2, gheap_alloc(ARG(1))); }
DEF(k_LocalFree) { gheap_free(ARG(0)); RET_STD(1, 0); }
DEF(k_LocalHandle) { RET_STD(1, ARG(0)); }
DEF(k_IsBadReadPtr) { RET_STD(2, 0); }
DEF(k_IsBadWritePtr) { RET_STD(2, 0); }
DEF(k_IsBadStringPtrA) { RET_STD(2, 0); }
DEF(k_IsBadStringPtrW) { RET_STD(2, 0); }
/* files: handles are small ints | 0x100 */
static FILE *fh[256];
static char fh_mode[256];
#include "modopts.inc"   /* c584: main menu mod options (vanilla overlays / patches) */
/* c386: the mod's logs (claude_*.log, about 100 lines per second in fights) are opened, appended and closed per line;
   each open costs ~3 ms on Windows (318 ms frames in fights). Write handles of *.log files are kept open after
   CloseHandle (flushed) and handed out again to the next CreateFileA of the same file, at offset 0 like a new handle.
   MW4X64_LOGCACHE=0 turns it off. */
static char fh_path[256][300]; static char fh_wr[256];
static struct { char path[300]; FILE *f; } lcache[8]; static int lc_next, lc_on = -1;
static pthread_mutex_t lc_mx = PTHREAD_MUTEX_INITIALIZER;
/* c387: the mod's diagnostic logs are off (user request): opens of these names get a shared sink (the NUL device),
   writes are discarded, nothing is created. MW4X64_MODLOGS=1 writes them again. */
static FILE *ml_sink; static char fh_sink[256]; static int ml_off = -1;
static int is_modlog(const char *h) { const char *b = h; for (const char *q = h; *q; q++) if (*q == '/' || *q == '\\') b = q + 1;
    return !strcasecmp(b, "claude_ecm.log") || !strcasecmp(b, "claude_ams.log") || !strcasecmp(b, "claude_perf.log"); }
static int is_log(const char *h) { size_t n = strlen(h); return n > 4 && !strcasecmp(h + n - 4, ".log"); }
static FILE *lc_take(const char *h) { FILE *f = NULL; pthread_mutex_lock(&lc_mx);
    for (int i = 0; i < 8; i++) if (lcache[i].f && !strcasecmp(lcache[i].path, h)) { f = lcache[i].f; lcache[i].f = NULL; break; }
    pthread_mutex_unlock(&lc_mx); return f; }
static void lc_put(const char *h, FILE *f) { fflush(f); pthread_mutex_lock(&lc_mx);
    int i = lc_next; lc_next = (lc_next + 1) & 7; FILE *old = lcache[i].f; snprintf(lcache[i].path, sizeof lcache[i].path, "%s", h); lcache[i].f = f;
    pthread_mutex_unlock(&lc_mx); if (old) fclose(old); }
/* c385: files opened and bytes read since the last shown frame, reported with a slow frame (host_hitch, mem_win.c) */
char host_fr_files[8][40]; int host_fr_nf; uint64_t host_fr_read; int host_fr_mission_open;
static void fr_file(const char *g, int ok) { const char *b = g; for (const char *q = g; *q; q++) if (*q == '\\' || *q == '/') b = q + 1;
    if (host_fr_nf < 8) snprintf(host_fr_files[host_fr_nf], sizeof host_fr_files[0], "%s%s", ok ? "" : "(missing) ", b); host_fr_nf++; }
/* c525: per-mission AI jump settings. Content\AIAim.ini (the mod's AI code) stays the global setting; the file
   mw4x\cl_ai_missions.ini overrides JumpShortcut / LancemateJump for single missions:
       [arctic1_breakout]          <- the mission file name (Resource\Missions\arctic1_breakout.mw4)
       JumpShortcut=0
       LancemateJump=0
   Every other mission gets the AIAim.ini values. The mod keeps the flags in its data (JumpShortcut 0x92253c,
   LancemateJump 0x922540, written by its ini reader 0x92067e / 0x920718, read when the AI decides). The mission is the
   last Resource\Missions\*.mw4 the game opened (it opens it at launch); the flags are set from the input poll, and set
   again if the mod reads its ini afterwards (first mission of a session). */
static char aim_mission[128]; static volatile int aim_dirty; static double aim_open_s;
static void aim_mission_open(const char *g) {
    size_t n = strlen(g); if (n < 5 || strcasecmp(g + n - 4, ".mw4")) return;
    char low[400]; snprintf(low, sizeof low, "%s", g); for (char *q = low; *q; q++) *q = (char)tolower((unsigned char)*q);
    if (!strstr(low, "missions\\") && !strstr(low, "missions/")) return;
    const char *b = g; for (const char *q = g; *q; q++) if (*q == '\\' || *q == '/') b = q + 1;
    char nm[128]; snprintf(nm, sizeof nm, "%.*s", (int)(strlen(b) - 4), b);
    if (strcasecmp(nm, aim_mission)) { snprintf(aim_mission, sizeof aim_mission, "%s", nm); aim_dirty = 1; }
    { struct timespec t_; clock_gettime(CLOCK_MONOTONIC, &t_); aim_open_s = (double)t_.tv_sec + t_.tv_nsec * 1e-9; }   /* c527: mission launch time (big-read log skips the load) */
}
static void ai_flags_tick(void) {
    static const uint32_t addr[2] = {0x92253cu, 0x922540u}; static const char *key[2] = {"JumpShortcut", "LancemateJump"};
    static uint32_t glob[2], wrote[2], want[2]; static int have, active;
    static int on = -1; if (on < 0) { const char *e = getenv("MW4X64_AIMISSION"); on = !(e && *e == '0'); }
    if (!on || (!aim_dirty && !active)) return;
    if (!aim_dirty) {   /* the mod (re)read AIAim.ini after we set the flags: take its values as the global ones, set ours again */
        int ch = 0; for (int i = 0; i < 2; i++) { uint32_t v = R32(addr[i]); if (v != wrote[i]) { glob[i] = v; ch = 1; } }
        if (!ch) return;
        for (int i = 0; i < 2; i++) { W32(addr[i], want[i]); wrote[i] = want[i]; }
        fprintf(stderr, "[aimission] AIAim.ini read again: %s keeps JumpShortcut %u, LancemateJump %u\n", aim_mission, want[0], want[1]); return; }
    aim_dirty = 0;
    for (int i = 0; i < 2; i++) { uint32_t v = R32(addr[i]); if (!have || v != wrote[i]) glob[i] = v; }
    have = 1; want[0] = glob[0]; want[1] = glob[1]; int found = 0;
    FILE *f = fopen(host_path("C:\\MW4\\mw4x\\mission_ai.ini"), "r");
    if (!f) f = fopen(host_path("C:\\MW4\\mw4x\\cl_ai_missions.ini"), "r");
    if (f) { char line[400], sec[128] = ""; while (fgets(line, sizeof line, f)) {
            char *s = line; while (*s == ' ' || *s == '\t') s++; if (*s == ';' || *s == '#' || *s == '\r' || *s == '\n' || !*s) continue;
            if (*s == '[') { char *e = strchr(s, ']'); if (e) { *e = 0; snprintf(sec, sizeof sec, "%s", s + 1); } continue; }
            if (strcasecmp(sec, aim_mission)) continue;
            char *eq = strchr(s, '='); if (!eq) continue; *eq = 0; char *ke = eq; while (ke > s && (ke[-1] == ' ' || ke[-1] == '\t')) *--ke = 0;
            for (int i = 0; i < 2; i++) if (!strcasecmp(s, key[i])) { want[i] = (uint32_t)atoi(eq + 1); found = 1; } }
        fclose(f); }
    for (int i = 0; i < 2; i++) { W32(addr[i], want[i]); wrote[i] = want[i]; }
    active = found;   /* only an overridden mission needs watching */
    fprintf(stderr, "[aimission] %s: JumpShortcut %u, LancemateJump %u (%s)\n", aim_mission, want[0], want[1], found ? "mission override" : "AIAim.ini");
}
static int pilot_profile_path(const char *path) {
    for (const char *p = path; *p; ++p)
        if ((p == path || p[-1] == '/') &&
            (!strncasecmp(p, "Pilotsx/", 8) || !strncasecmp(p, "PilotsV/", 8))) return 1;
    return 0;
}
/* Only the staged Skirmish menu and its containing archive are redirected. */
static const char *skirmish_test_asset(const char *guest, char path[1024]) {
    extern int host_skirmish_enabled(void);
    if (!host_skirmish_enabled()) return NULL;
    const char *stage = getenv("MW4X64_SKIRMISH_STAGE");
    const char *enabled = getenv("MW4X64_SKIRMISH_LOCAL");
    if (!stage || !*stage || !enabled || strcmp(enabled, "1")) return NULL;
    char normalized[256];
    if (strlen(guest) >= sizeof normalized) return NULL;
    strcpy(normalized, guest);
    for (char *p = normalized; *p; ++p)
        if (*p == '\\') *p = '/';
    const char *relative = normalized;
    if (!strncasecmp(relative, "C:/MW4/", 7)) relative += 7;
    while (!strncmp(relative, "../", 3)) relative += 3;
    if (!strncmp(relative, "./", 2)) relative += 2;
    extern int host_skirmish_arena_armed(void);
    extern int host_skirmish_mission_path(const char *staged, char out[1024]);
    size_t relative_length = strlen(relative);
    if (!strncasecmp(relative, "Resource/missions/", 18) && !strchr(relative + 18, '/') &&
        relative_length > 22 && !strcasecmp(relative + relative_length - 4, ".mw4")) {
        /* c664: any Instant Action mission with a staged Skirmish arena, while a Skirmish launch is armed */
        if (!host_skirmish_arena_armed()) return NULL;
        char staged[1024];
        int staged_length = snprintf(staged, sizeof staged, "%s/%s", stage, relative);
        if (staged_length < 0 || staged_length >= (int)sizeof staged) return NULL;
        return host_skirmish_mission_path(staged, path) ? path : NULL;
    } else if (strcasecmp(relative, "Resource/propse.mw4") &&
        strcasecmp(relative, "Content/ShellScriptsX/mainmenu.script") &&
        strcasecmp(relative, "Content/ShellScriptsX/instantaction.script") &&
        strcasecmp(relative, "Vanilla/Textures/Resource/propse.mw4.cvp"))
        return NULL;
    int length = snprintf(path, 1024, "%s/%s", stage, relative);
    return length >= 0 && length < 1024 ? path : NULL;
}

DEF(k_CreateFileA) { const char *g = GSTR(ARG(0)); uint32_t acc = ARG(1), disp = ARG(4);
    char skirmish_original_path[1024];
    const char *skirmish_original = NULL;
    if (!(acc & 0x40000000u))
        skirmish_original = skirmish_test_asset(g, skirmish_original_path);
    fr_file(g, 1);   /* c385 */
    if (!(acc & 0x40000000u)) aim_mission_open(g);   /* c525 */
    if (!(acc & 0x40000000u)) { extern const char *host_mission_variant(CPU *C, const char *g); const char *v_ = host_mission_variant(C, g); if (v_) g = v_; }   /* c574: flag-chosen mission variant (evflags.inc) */
    const char *mo_pp = NULL; if (!(acc & 0x40000000u)) { const char *o_ = host_overlay(g, &mo_pp); if (o_) { static int no_; if (no_++ < 64) fprintf(stderr, "[modopts] %s -> %s\n", g, o_); g = o_; } }   /* c584 */
    extern int host_portable_launch;
    const char *h = host_path(host_portable_launch && !strcasecmp(g, "C:\\MW4\\mw4x\\MW4x64.exe")
                              ? "C:\\MW4\\MW4x64.exe" : g);
    char skirmish_path[1024], skirmish_patch[1024];
    const char *native_patch = NULL;
    if (!(acc & 0x40000000u)) {
        const char *staged = skirmish_original;
        if (!staged) staged = skirmish_test_asset(g, skirmish_path);
        if (staged) {
            h = staged;
            const char *leaf = strrchr(staged, '/');
            size_t leaf_length = leaf ? strlen(leaf + 1) : 0;   /* c664: every staged arena, not only mountn03_prison */
            if (leaf_length > 4 && !strcasecmp(leaf + 1 + leaf_length - 4, ".mw4") && strcasecmp(leaf + 1, "propse.mw4")) mo_pp = NULL;
            if (mo_pp) native_patch = skirmish_test_asset(mo_pp, skirmish_patch);
            fprintf(stderr, "[skirmish] loading %s\n", h);
        }
        const char *test_archive = getenv("MW4X64_SCRUB5_TEST_ARCHIVE");
        if (test_archive && *test_archive) {
            const char *base = g;
            for (const char *cursor = g; *cursor; ++cursor)
                if (*cursor == '/' || *cursor == '\\') base = cursor + 1;
            if (!strcasecmp(base, "scrub02_modl.mw4")) {
                fprintf(stderr, "[cinema] Scrub 5 test archive: %s\n", test_archive);
                h = test_archive;
            }
        }
    }
    const char *mode;
    if (acc & 0x40000000u) mode = (disp == 3 || disp == 4) ? "r+b" : "w+b"; else mode = "rb";
    if (lc_on < 0) { const char *e = getenv("MW4X64_LOGCACHE"); lc_on = !(e && *e == '0'); }
    FILE *f = NULL; int sink = 0;
    if (ml_off < 0) { const char *e = getenv("MW4X64_MODLOGS"); ml_off = !(e && *e == '1'); if (ml_off) fprintf(stderr, "[host] mod diagnostic logs off (MW4X64_MODLOGS=1 turns them on)\n"); }
    if (ml_off && is_modlog(h)) { if (!ml_sink) ml_sink = fopen("NUL", "w+b"); if (ml_sink) { f = ml_sink; sink = 1; } }
    if (!f && lc_on && is_log(h)) { FILE *c = lc_take(h); if (c) { if (mode[1] == '+' && mode[0] == 'r') { fseek(c, 0, SEEK_SET); f = c; } else fclose(c); } }
    if (!f) f = fopen(h, mode);
    if (!f && (acc & 0x40000000u) && disp == 4) f = fopen(h, "w+b");
    if ((acc & 0x40000000u) && pilot_profile_path(h))
        fprintf(stderr, "[roster] write open %s: %s\n", h, f ? "ok" : strerror(errno));
    if (!f) { static int nf; if (trace_imports || nf++ < 200) fprintf(stderr, "[host] CreateFileA(%s) failed (%s)\n", g, h); last_error = 2; RET_STD(7, 0xffffffffu); }
    { static int nfull; int i; for (i = 1; i < 256 && fh[i]; i++) ; if (i == 256 && nfull++ < 5) fprintf(stderr, "[host] CreateFileA(%s): all 255 file handles in use\n", g); }
    if (!(acc & 0x40000000u)) {
        const char *p = h;
        if (p[0] && p[1] == ':') p += 2;
        while (*p == '/' || (*p == '.' && p[1] == '/')) p += *p == '.' ? 2 : 1;
        const char *leaf = strrchr(p, '/');
        size_t n = strlen(p);
        if (leaf && n > 4 && !strcasecmp(p+n-4, ".mw4")) {
            const char *dir = leaf;
            while (dir > p && dir[-1] != '/') --dir;
            if (leaf-dir == 8 && !strncasecmp(dir, "missions", 8)) host_fr_mission_open = 1;
        }
    }
    for (int i = 1; i < 256; i++) if (!fh[i]) { mo_vclose(i); if (mo_pp) mo_vp[i] = mo_patch_open(native_patch ? native_patch : host_path(mo_pp), f, g); fh[i] = f; fh_mode[i] = mode[0]; fh_wr[i] = mode[1] == '+'; fh_sink[i] = (char)sink; snprintf(fh_path[i], sizeof fh_path[i], "%s", h); if (trace_imports) fprintf(stderr, "[host] CreateFileA(%s) -> %x\n", g, 0x100 | i); RET_STD(7, 0x100 | i); }
    host_stop("too many files"); }
static FILE *getf(uint32_t h) { return (h >= 0x100 && h < 0x200) ? fh[h & 0xff] : NULL; }
DEF(k_ReadFile) { FILE *f = getf(ARG(0)); if (!f) RET_STD(5, 0);
    long at = -1;   /* c527: large reads 45 s or more after a mission launch (not the load itself) */
    if (ARG(2) >= (512u << 10) && aim_open_s > 0) { struct timespec t_; clock_gettime(CLOCK_MONOTONIC, &t_); if ((double)t_.tv_sec + t_.tv_nsec * 1e-9 - aim_open_s > 45.0) at = ftell(f); }
    struct vpatch *vp_ = mo_vp[ARG(0) & 0xffu]; if (vp_ && at >= 0) at = (long)vp_->pos;
    size_t n = vp_ ? mo_vread(vp_, f, GP(ARG(1)), ARG(2)) : fread(GP(ARG(1)), 1, ARG(2), f); host_fr_read += n; if (ARG(3)) W32(ARG(3), (uint32_t)n);
    if (at >= 0) { static int nb; if (nb < 400) { nb++; uint32_t h_ = ARG(0) & 0xffu; const char *p_ = h_ < 256 ? fh_path[h_] : "?", *b_ = p_;
        for (const char *q = p_; *q; q++) if (*q == '\\' || *q == '/') b_ = q + 1;
        fprintf(stderr, "[bigread] %s offset %ld: %u bytes   (c527: large file read; tells which archive member a mid-mission hitch loads)\n", b_, at, (unsigned)n); } }
    RET_STD(5, 1); }
DEF(k_WriteFile) { FILE *f = getf(ARG(0)); if (!f) RET_STD(5, 0);
    size_t n = fwrite(GP(ARG(1)), 1, ARG(2), f); if (ARG(3)) W32(ARG(3), (uint32_t)n); RET_STD(5, 1); }
DEF(k_SetFilePointer) { FILE *f = getf(ARG(0)); if (!f) RET_STD(4, 0xffffffffu);
    { struct vpatch *v = mo_vp[ARG(0) & 0xffu]; if (v) { int64_t b_ = ARG(3) == 0 ? 0 : ARG(3) == 1 ? (int64_t)v->pos : (int64_t)mo_vsize(v), np = b_ + (int32_t)ARG(1);
        if (np < 0) { last_error = 131; RET_STD(4, 0xffffffffu); } v->pos = (uint64_t)np; RET_STD(4, (uint32_t)np); } }   /* c584 */
    fseek(f, (int32_t)ARG(1), ARG(3) == 0 ? SEEK_SET : ARG(3) == 1 ? SEEK_CUR : SEEK_END); RET_STD(4, (uint32_t)ftell(f)); }
DEF(k_GetFileSize) { FILE *f = getf(ARG(0)); if (!f) RET_STD(2, 0xffffffffu);
    if (mo_vp[ARG(0) & 0xffu]) { if (ARG(1)) W32(ARG(1), 0); RET_STD(2, (uint32_t)mo_vsize(mo_vp[ARG(0) & 0xffu])); }   /* c584 */ long c = ftell(f); fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, c, SEEK_SET);
    if (ARG(1)) W32(ARG(1), 0); RET_STD(2, (uint32_t)n); }
DEF(k_FlushFileBuffers) { FILE *f = getf(ARG(0)); if (f) fflush(f); RET_STD(1, 1); }
static int close_sync(uint32_t h);
DEF(k_CloseHandle) { uint32_t h = ARG(0); if (getf(h)) { int i = h & 0xff; mo_vclose(i); if (fh_sink[i]) fh_sink[i] = 0; else if (lc_on > 0 && fh_wr[i] && is_log(fh_path[i])) lc_put(fh_path[i], fh[i]); else fclose(fh[i]); fh[i] = 0; } else close_sync(h); RET_STD(1, 1); }
DEF(k_GetFileAttributesA) { struct stat st; if (stat(host_path(GSTR(ARG(0))), &st)) { last_error = 2; RET_STD(1, 0xffffffffu); }
    RET_STD(1, S_ISDIR(st.st_mode) ? 0x10 : 0x80); }
DEF(k_SetFileAttributesA) { RET_STD(2, 1); }
DEF(k_DeleteFileA) { const char *h = host_path(GSTR(ARG(0))); { FILE *c = lc_take(h); if (c) fclose(c); } RET_STD(1, unlink(h) == 0); }
DEF(k_CreateDirectoryA) { RET_STD(2, mkdir(host_path(GSTR(ARG(0))), 0755) == 0); }
static char g_cwd[260] = "C:\\MW4\\mw4x";
DEF(k_GetCurrentDirectoryA) { snprintf(GSTR(ARG(1)), ARG(0), "%s", g_cwd); RET_STD(2, strlen(g_cwd)); }
DEF(k_SetCurrentDirectoryA) { const char *g = GSTR(ARG(0)); fprintf(stderr, "[host] SetCurrentDirectoryA(%s)\n", g);
    if (chdir(host_path(g))) RET_STD(1, 0); snprintf(g_cwd, sizeof g_cwd, "%s", g); size_t n = strlen(g_cwd); if (n > 3 && g_cwd[n - 1] == '\\') g_cwd[n - 1] = 0; RET_STD(1, 1); }
DEF(k_GetFullPathNameA) { const char *s = GSTR(ARG(0)); char t[512];
    if (s[1] == ':' || s[0] == '\\') snprintf(t, sizeof t, "%s", s); else snprintf(t, sizeof t, "C:\\MW4\\mw4x\\%s", s);
    strncpy(GSTR(ARG(2)), t, ARG(1)); if (ARG(3)) { char *b = strrchr(GSTR(ARG(2)), '\\'); W32(ARG(3), b ? H2G(b + 1) : ARG(2)); }
    RET_STD(4, strlen(t)); }
/* FindFirstFile over a host directory with a simple * ? matcher */
struct findst { DIR *d; char dir[512], pat[256]; };
static struct findst finds[64];
static int wmatch(const char *p, const char *s) { if (!*p) return !*s; if (*p == '*') return wmatch(p + 1, s) || (*s && wmatch(p, s + 1));
    if (*s && (*p == '?' || tolower((unsigned char)*p) == tolower((unsigned char)*s))) return wmatch(p + 1, s + 1); return 0; }
/* Win32 accepts all names for *.*, including extensionless pilot directories. */
static const char *find_pattern(const char *pattern) {
    return strcmp(pattern, "*.*") == 0 ? "*" : pattern;
}
static int find_next(int k, uint32_t wfd) {
    struct dirent *e;
    while ((e = readdir(finds[k].d))) {
        if (!wmatch(find_pattern(finds[k].pat), e->d_name)) continue;
        char full[1024]; snprintf(full, sizeof full, "%s/%s", finds[k].dir, e->d_name);
        struct stat st; if (stat(full, &st)) continue;
        memset(GP(wfd), 0, 320);
        W32(wfd, S_ISDIR(st.st_mode) ? 0x10 : 0x80); W32(wfd + 32, (uint32_t)st.st_size);
        { extern uint64_t host_filetime(time_t t); W64(wfd + 4, host_filetime(st.st_ctime)); W64(wfd + 12, host_filetime(st.st_atime)); W64(wfd + 20, host_filetime(st.st_mtime)); }   /* c586: real times (save list order) */
        strncpy(GSTR(wfd + 44), e->d_name, 259); return 1;
    }
    return 0;
}
DEF(k_FindFirstFileA) { const char *h = host_path(GSTR(ARG(0))); uint32_t wfd = ARG(1);
    const char *leaf = strrchr(h, '/');
    const char *dir = leaf;
    if (dir) while (dir > h && dir[-1] != '/') --dir;
    int roster = leaf && leaf-dir == 7 &&
        (!strncasecmp(dir, "Pilotsx", 7) || !strncasecmp(dir, "PilotsV", 7));

    for (int k = 1; k < 64; k++) if (!finds[k].d) {
        const char *sl = strrchr(h, '/');
        if (sl) { snprintf(finds[k].dir, 512, "%.*s", (int)(sl - h), h); snprintf(finds[k].pat, 256, "%s", sl + 1); }
        else { strcpy(finds[k].dir, "."); snprintf(finds[k].pat, 256, "%s", h); }
        finds[k].d = opendir(finds[k].dir);
        if (!finds[k].d) { if (roster) fprintf(stderr, "[roster] cannot open %s: %s\n", finds[k].dir, strerror(errno)); last_error = 3; RET_STD(2, 0xffffffffu); }
        if (!find_next(k, wfd)) { if (roster) fprintf(stderr, "[roster] no entries for %s\n", h); closedir(finds[k].d); finds[k].d = 0; last_error = 18; RET_STD(2, 0xffffffffu); }
        if (roster) fprintf(stderr, "[roster] scanning %s with pattern %s\n", finds[k].dir, find_pattern(finds[k].pat));
        RET_STD(2, 0x300 | k);
    }
    RET_STD(2, 0xffffffffu); }
DEF(k_FindNextFileA) { int k = ARG(0) & 0xff; if (!finds[k].d) RET_STD(2, 0); if (!find_next(k, ARG(1))) { last_error = 18; RET_STD(2, 0); } RET_STD(2, 1); }
DEF(k_FindClose) { int k = ARG(0) & 0xff; if (finds[k].d) closedir(finds[k].d); finds[k].d = 0; RET_STD(1, 1); }
DEF(k_GetLocalTime) { uint32_t p = ARG(0); time_t t = time(0); struct tm *m = localtime(&t);
    W16(p, m->tm_year + 1900); W16(p + 2, m->tm_mon + 1); W16(p + 4, m->tm_wday); W16(p + 6, m->tm_mday);
    W16(p + 8, m->tm_hour); W16(p + 10, m->tm_min); W16(p + 12, m->tm_sec); W16(p + 14, 0); RET_STD(1, 0); }
DEF(k_GetSystemTimeAsFileTime) { uint64_t ft = (uint64_t)time(0) * 10000000ull + 116444736000000000ull; W64(ARG(0), ft); RET_STD(1, 0); }
/* sync objects: single-threaded bring-up */
static uint32_t next_handle = 0x1000;
DEF(k_GetPriorityClass) { RET_STD(1, 0x20); }
DEF(k_SetPriorityClass) { RET_STD(2, 1); }
DEF(k_GetThreadPriority) { RET_STD(1, 0); }
DEF(k_SetThreadPriority) { RET_STD(2, 1); }
DEF(k_FatalExit) { host_stop("FatalExit(%d)", ARG(0)); }
DEF(k_TerminateProcess) { extern void host_quit(int); fprintf(stderr, "[host] TerminateProcess(%d)\n", ARG(1)); host_quit((int)ARG(1)); }
DEF(k_GetDiskFreeSpaceA) { W32(ARG(1), 8); W32(ARG(2), 512); W32(ARG(3), 0x1000000); W32(ARG(4), 0x2000000); RET_STD(5, 1); }
DEF(k_GetVolumeInformationA) { if (ARG(1)) strncpy(GSTR(ARG(1)), "MW4", ARG(2)); if (ARG(3)) W32(ARG(3), 0x12345678); if (ARG(4)) W32(ARG(4), 255);
    if (ARG(5)) W32(ARG(5), 0); if (ARG(6)) strncpy(GSTR(ARG(6)), "NTFS", ARG(7)); RET_STD(8, 1); }
DEF(k_GetLogicalDriveStringsA) { char *b = GSTR(ARG(1)); memcpy(b, "C:\\\0\0", 5); RET_STD(2, 4); }
DEF(k_MultiByteToWideChar) { const char *s = GSTR(ARG(2)); int n = (int32_t)ARG(3); uint32_t w = ARG(4), cap = ARG(5);
    if (n < 0) n = (int)strlen(s) + 1; if (!cap) RET_STD(6, n); int k; for (k = 0; k < n && (uint32_t)k < cap; k++) W16(w + 2 * k, (uint8_t)s[k]); RET_STD(6, k); }
DEF(k_WideCharToMultiByte) { uint32_t s = ARG(2); int n = (int32_t)ARG(3); uint32_t o = ARG(4), cap = ARG(5);
    if (n < 0) { n = 0; while (R16(s + 2 * n)) n++; n++; } if (!cap) RET_STD(8, n); int k; for (k = 0; k < n && (uint32_t)k < cap; k++) { uint32_t c = R16(s + 2 * k); W8(o + k, c < 256 ? c : '?'); } RET_STD(8, k); }

/* ================= ADVAPI32: empty registry ================= */
DEF(a_RegOpenKeyExA) { if (trace_imports) fprintf(stderr, "[host] RegOpenKeyExA(%s) -> not found\n", ARG(1) ? GSTR(ARG(1)) : ""); RET_STD(5, 2); }
DEF(a_RegOpenKeyA) { RET_STD(3, 2); }
DEF(a_RegCreateKeyA) { W32(ARG(2), 0x80001000u); RET_STD(3, 0); }
DEF(a_RegQueryValueExA) { RET_STD(6, 2); }
DEF(a_RegSetValueExA) { RET_STD(6, 0); }
DEF(a_RegCloseKey) { RET_STD(1, 0); }
DEF(a_RegDeleteKeyA) { RET_STD(2, 0); }
DEF(a_RegEnumKeyExA) { RET_STD(8, 259); }
DEF(a_GetUserNameA) { strcpy(GSTR(ARG(0)), "Player"); W32(ARG(1), 7); RET_STD(2, 1); }

/* ================= USER32 (minimal) ================= */
DEF(u_MessageBoxA) { fprintf(stderr, "[MessageBox] %s: %s\n", ARG(2) ? GSTR(ARG(2)) : "", ARG(1) ? GSTR(ARG(1)) : ""); RET_STD(4, 1); }
DEF(u_GetSystemMetrics) { uint32_t i = ARG(0); int dw, dh; r_desktop(&dw, &dh); RET_STD(1, (i == 0 || i == 16 || i == 78) ? (uint32_t)dw : (i == 1 || i == 17 || i == 79) ? (uint32_t)dh : (i == 36 || i == 37) ? 4u : 0); }   /* c484: SM_CXDOUBLECLK / SM_CYDOUBLECLK */
DEF(u_wsprintfA) { char t[4096]; int n = guest_printf(t, sizeof t, ARG(1), C->esp + 12); strcpy(GSTR(ARG(0)), t); RET_C(n); }
DEF(u_CharUpperA) { uint32_t p = ARG(0); if (p < 0x10000) RET_STD(1, toupper(p)); for (char *s = GSTR(p); *s; s++) *s = toupper((unsigned char)*s); RET_STD(1, p); }
DEF(u_CharLowerA) { uint32_t p = ARG(0); if (p < 0x10000) RET_STD(1, tolower(p)); for (char *s = GSTR(p); *s; s++) *s = tolower((unsigned char)*s); RET_STD(1, p); }
DEF(u_CharNextA) { uint32_t p = ARG(0); RET_STD(1, R8(p) ? p + 1 : p); }
DEF(u_CharPrevA) { uint32_t s = ARG(0), p = ARG(1); RET_STD(2, p > s ? p - 1 : s); }
DEF(u_GetKeyboardType) { RET_STD(1, ARG(0) == 0 ? 4 : ARG(0) == 2 ? 12 : 0); }
DEF(u_GetDoubleClickTime) { RET_STD(0, 500); }
DEF(u_GetCaretBlinkTime) { RET_STD(0, 530); }
DEF(u_FindWindowA) { RET_STD(2, 0); }
DEF(u_SystemParametersInfoA) { RET_STD(4, 1); }
DEF(u_ShowCursor) { RET_STD(1, 0); }

/* ================= ole32 ================= */
DEF(o_CoInitialize) { RET_STD(1, 0); }
DEF(o_CoUninitialize) { RET_STD(0, 0); }
uint32_t com_create_class(uint32_t clsid);
DEF(o_CoCreateInstance) { uint32_t o = com_create_class(ARG(0)); fprintf(stderr, "[com] CoCreateInstance(clsid %08x) -> %08x\n", R32(ARG(0)), o);
    if (ARG(4)) W32(ARG(4), o); RET_STD(5, o ? 0 : 0x80040154u); }
DEF(o_CoCreateGuid) { uint32_t p = ARG(0); for (int i = 0; i < 16; i++) W8(p + i, rand()); RET_STD(1, 0); }

/* ================= copy protection / patcher DLLs ================= */
DEF(x_CdaSysInstall) { RET_STD(0, 1); }
DEF(x_CdaSysUpgrade) { RET_STD(0, 1); }
DEF(x_CdaSysGetLastError) { RET_STD(0, 0); }
DEF(x_AutoRTPatch32) { RET_C(0); }

#include "threads.inc"
#include "crt.inc"
#include "win.inc"
#include "vdll.inc"
#include "res.inc"

struct impdef { const char *name; imp_fn fn; };
static const struct impdef TABLE[] = {
#define K(n) {#n, k_##n}
    K(GetModuleHandleA), K(GetProcAddress), K(GetLastError), K(SetLastError), K(GetVersionExA), K(GetStartupInfoA),
    K(GetModuleFileNameA), K(GetTickCount), K(QueryPerformanceFrequency), K(QueryPerformanceCounter), K(Sleep),
    K(GetCurrentProcessId), K(GetCurrentThreadId), K(GetCurrentProcess), K(GetCurrentThread), K(InitializeCriticalSection),
    K(DeleteCriticalSection), K(EnterCriticalSection), K(LeaveCriticalSection), K(InterlockedIncrement), K(InterlockedDecrement),
    K(GlobalMemoryStatus), K(GetSystemInfo), K(SetErrorMode), K(SetUnhandledExceptionFilter), K(OutputDebugStringA), K(GetACP),
    K(GetCPInfo), K(IsDBCSLeadByte), K(lstrlenA), K(lstrcmpiA), K(GetEnvironmentVariableA), K(GetWindowsDirectoryA),
    K(GetSystemDirectoryA), K(GetComputerNameA), K(FreeLibrary), K(LoadLibraryA), K(LoadLibraryExA), K(VirtualAlloc), K(VirtualFree),
    K(VirtualQuery), K(GlobalAlloc), K(GlobalLock), K(GlobalUnlock), K(LocalAlloc), K(LocalFree), K(LocalHandle), K(IsBadReadPtr),
    K(IsBadWritePtr), K(IsBadStringPtrA), K(IsBadStringPtrW), K(CreateFileA), K(ReadFile), K(WriteFile), K(SetFilePointer),
    K(GetFileSize), K(FlushFileBuffers), K(CloseHandle), K(GetFileAttributesA), K(SetFileAttributesA), K(DeleteFileA),
    K(CreateDirectoryA), K(GetCurrentDirectoryA), K(SetCurrentDirectoryA), K(GetFullPathNameA), K(FindFirstFileA),
    K(FindNextFileA), K(FindClose), K(GetLocalTime), K(GetSystemTimeAsFileTime), K(CreateEventA), K(CreateMutexA),
    K(CreateSemaphoreA), K(SetEvent), K(ResetEvent), K(ReleaseMutex), K(ReleaseSemaphore), K(WaitForSingleObject),
    K(GetPriorityClass), K(SetPriorityClass), K(GetThreadPriority), K(SetThreadPriority), K(FatalExit), K(TerminateProcess),
    K(GetDiskFreeSpaceA), K(GetVolumeInformationA), K(GetLogicalDriveStringsA), K(MultiByteToWideChar), K(WideCharToMultiByte),
#define A(n) {#n, a_##n}
    A(RegOpenKeyExA), A(RegOpenKeyA), A(RegCreateKeyA), A(RegQueryValueExA), A(RegSetValueExA), A(RegCloseKey), A(RegDeleteKeyA),
    A(RegEnumKeyExA), A(GetUserNameA),
#define U(n) {#n, u_##n}
    U(MessageBoxA), U(GetSystemMetrics), U(wsprintfA), U(LoadStringA), U(CharUpperA), U(CharLowerA), U(CharNextA), U(CharPrevA),
    U(GetKeyboardType), U(GetDoubleClickTime), U(GetCaretBlinkTime), U(GetAsyncKeyState), U(GetKeyState), U(FindWindowA),
    U(SystemParametersInfoA), U(ShowCursor),
    {"timeGetTime", w_timeGetTime}, {"timeBeginPeriod", w_timeBeginPeriod}, {"timeEndPeriod", w_timeEndPeriod},
    {"CoInitialize", o_CoInitialize}, {"CoUninitialize", o_CoUninitialize}, {"CoCreateInstance", o_CoCreateInstance},
    {"CoCreateGuid", o_CoCreateGuid},
    {"CdaSysInstall", x_CdaSysInstall}, {"CdaSysUpgrade", x_CdaSysUpgrade}, {"CdaSysGetLastError", x_CdaSysGetLastError},
    {"AutoRTPatch32", x_AutoRTPatch32},
    CRT_TABLE
    WIN_TABLE
    {0, 0}};

imp_fn find_import_impl(const char *dll, const char *name, uint32_t *dataval) {
    (void)dll;
    if (!t0_ns) t0_ns = now_ns();
    if (crt_data_import(name, dataval)) return 0;
    for (int i = 0; TABLE[i].name; i++) if (!strcmp(TABLE[i].name, name)) return TABLE[i].fn;
    return 0;
}
