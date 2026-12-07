/* loader, guest heap, call dispatch, entry */
#include "host.h"
#include <stdarg.h>
#include <unistd.h>
#include <sys/stat.h>
#include <strings.h>
#include <dirent.h>

#ifdef MW4X64_MEMVAR
uint8_t *MEM;
#endif
int trace_imports = 1;
static const char *exe_path, *game_root;
int host_portable_launch;
static uint32_t imp_count;
static imp_fn *imp_impl;          /* per import index */
static const struct impent **imp_ent;

void host_stop(const char *why, ...) {
    va_list ap; va_start(ap, why);
    fprintf(stderr, "\n*** HOST STOP: "); vfprintf(stderr, why, ap); fprintf(stderr, "\n");
    va_end(ap); fflush(stdout); _exit(10);
}
/* c395: leave without running the C runtime / DLL shutdown: with the sound, render, profiler and guest threads still
   running, exit() could hang the process when the game quit to the desktop */
#ifdef _WIN32
void host_quit_win(int code);
#endif
void host_quit(int code) { fflush(stdout); fflush(stderr);
#ifdef _WIN32
    host_quit_win(code);
#endif
    _exit(code); }
void guest_fault(uint32_t at) { host_stop("guest fault at %08x (division / unreachable)", at); }
void guest_int3(uint32_t at) { fprintf(stderr, "[int3 assert at %08x - continuing]\n", at); }
/* 0x965200 (mod patch, SSE2): sharpen a 32-bit image in place. cdecl (buf, width, height, pitch).
   Copies the rows packed to 0x966000, then for every inner pixel byte: s = c + ((4c-l-r-u-d) * K >> 8) (16-bit lanes,
   K = words at 0x965e40), saturated to 0..255, clamped to the min/max of the 5 neighbours, merged as
   (s & mask[0x965e50]) | (c & mask[0x965e60]); 4 pixels per step, (w-2)>>2 steps per row. */
static void host_sharpen_965200(CPU *C) {
    uint32_t buf = R32(C->esp + 4), w = R32(C->esp + 8), h = R32(C->esp + 12), pitch = R32(C->esp + 16), rb = w * 4, scr = 0x966000u;
    for (uint32_t y = 0; y < h; y++) memmove(GP(scr + y * rb), GP(buf + y * pitch), rb);
    int16_t K[8]; uint8_t m1[16], m2[16]; for (int k = 0; k < 8; k++) K[k] = (int16_t)R16(0x965e40u + 2 * k);
    for (int k = 0; k < 16; k++) { m1[k] = R8(0x965e50u + k); m2[k] = R8(0x965e60u + k); }
    uint32_t blocks = (w - 2) >> 2;
    if (h >= 2) for (uint32_t y = 0; y < h - 2; y++) {
        uint32_t s = scr + rb + 4 + y * rb, d = buf + pitch + 4 + y * pitch;
        for (uint32_t b = 0; b < blocks; b++, s += 16, d += 16)
            for (int k = 0; k < 16; k++) {
                int c = R8(s + k), l = R8(s - 4 + k), r = R8(s + 4 + k), u = R8(s - rb + k), dn = R8(s + rb + k);
                int16_t t = (int16_t)(4 * c - l - r - u - dn); t = (int16_t)(t * K[k & 7]); t = (int16_t)(t >> 8); t = (int16_t)(t + c);
                int v = t < 0 ? 0 : t > 255 ? 255 : t, mn = c, mx = c;
                if (l < mn) mn = l; if (r < mn) mn = r; if (u < mn) mn = u; if (dn < mn) mn = dn;
                if (l > mx) mx = l; if (r > mx) mx = r; if (u > mx) mx = u; if (dn > mx) mx = dn;
                if (v < mn) v = mn; if (v > mx) v = mx;
                W8(d + k, (uint8_t)((v & m1[k]) | (c & m2[k])));
            }
    }
    C->esp += 4;   /* plain ret */
}
void guest_unlifted(CPU *C, uint32_t at) {
    if (at == 0x965200u) { host_sharpen_965200(C); return; }
    host_stop("function %08x was not lifted", at);
}

/* ---- guest heap in guest space, 16-byte headers (size at a-8, free-list link at a-4) ----
   Small blocks (<= 64 KB) are rounded up to one of 48 size classes (16-byte steps to 256, then quarter-power-of-two
   steps) and recycled per class, so small allocations can never eat a freed big block. Big blocks live on one list,
   taken best-fit and split only into big pieces. Bit 0 of the size word marks a free block (double frees are ignored). */
static uint32_t heap_top = G_HEAP_LO;
static uint32_t heap2_top = G_HEAP2_LO;   /* c424: high arena, used when the low heap is full */
#define NCLS 48
static uint32_t cls_head[NCLS], big_head;
#include <pthread.h>
static pthread_mutex_t heap_mx = PTHREAD_MUTEX_INITIALIZER;
static int size_class(uint32_t *n) {        /* rounds *n up to its class size; -1 for big blocks */
    uint32_t v = (*n + 15) & ~15u; if (!v) v = 16;
    if (v <= 256) { *n = v; return (int)(v / 16) - 1; }
    if (v > 0x10000) { *n = v; return -1; }
    int p = 31 - __builtin_clz(v - 1);      /* 2^p < v <= 2^(p+1), p = 8..15 */
    uint32_t q = 1u << (p - 2), k = (v - (1u << p) + q - 1) / q;   /* k = 1..4 */
    *n = (1u << p) + k * q; return 16 + (p - 8) * 4 + (int)k - 1;
}
static uint32_t gheap_alloc_l(uint32_t n);
/* c394: guest stack of the import being run (call_import), for reports of huge allocations */
static volatile uint32_t imp_esp; static const char *volatile imp_name;
void host_note_call(uint32_t esp, const char *nm) { imp_esp = esp; imp_name = nm; }
static void big_alloc_report(uint32_t n, int fail) {
    uint32_t sp = imp_esp; const char *nm = imp_name;
    fprintf(stderr, "[heap] %s allocation of %u bytes (%.1f MB) via %s, heap top %08x; code addresses on the guest stack:", fail ? "FAILED" : "large", n, n / 1048576.0, nm ? nm : "host", heap_top);
    if (sp) for (uint32_t a = sp, k = 0; a < sp + 0x400 && k < 24; a += 4) { uint32_t v = R32(a); if (v >= 0x401000u && v < 0x9a0000u) { fprintf(stderr, " %08x", v); k++; } }
    fprintf(stderr, "\n"); fflush(stderr);
}
/* c398: MW4X64_HEAPCHECK=1 - guard bytes after every block (16 extra), freed blocks hashed while they wait in the
   quarantine (a changed hash = write after free), and a walk over the whole heap every 100 frames: reports the first overrun / write-after-free with
   the block's size and the game code that allocated it (header a-16 = caller, a-12 = requested size). */
static int hchk = -1;
static int heapcheck_on(void) { if (hchk < 0) { const char *e = getenv("MW4X64_HEAPCHECK"); hchk = e && *e == '1'; if (hchk) fprintf(stderr, "[heap] check mode on (MW4X64_HEAPCHECK=1): guard bytes, freed-block fill, heap walk every 100 frames\n"); } return hchk; }
static uint32_t alloc_caller(void) {
    uint32_t sp = imp_esp; if (!sp) return 0;
    for (uint32_t a = sp, k = 0; k < 64; a += 4, k++) { uint32_t v = R32(a); if (v >= 0x401000u && v < 0x9a0000u && !(v >= 0x407000u && v < 0x407600u)) return v; }
    return 0; }
uint32_t gheap_alloc(uint32_t n) { pthread_mutex_lock(&heap_mx);
    if (heapcheck_on()) { uint32_t req = n; uint32_t r = gheap_alloc_l(n + 16); if (r) { uint32_t sz = R32(r - 8) & ~15u; W32(r - 16, alloc_caller()); W32(r - 12, req); memset(GP(r + req), 0xab, sz - req); }
        pthread_mutex_unlock(&heap_mx); return r; }
    uint32_t r = gheap_alloc_l(n); pthread_mutex_unlock(&heap_mx); return r; }
static int quar_take_big(uint32_t n);
static uint32_t gheap_alloc_l(uint32_t n) {
    int c = size_class(&n);
    int retried = 0;
  again:
    if (c >= 0 && cls_head[c]) {
        uint32_t b = cls_head[c]; cls_head[c] = R32(b - 4); W32(b - 8, n); memset(GP(b), 0, n); return b;
    }
    if (c < 0) {
        uint32_t best = 0, bestprev = 0, bsz = 0xffffffffu, prev = 0;
        for (uint32_t b = big_head; b; prev = b, b = R32(b - 4)) {
            uint32_t sz = R32(b - 8) & ~15u;
            if (sz >= n && sz < bsz) { best = b; bestprev = prev; bsz = sz; if (sz == n) break; }
        }
        if (best) {
            uint32_t nx = R32(best - 4); if (bestprev) W32(bestprev - 4, nx); else big_head = nx;
            if (bsz >= n + 0x10000 + 32) {  /* split off a big tail */
                uint32_t t = best + n + 16; W32(t - 16, 0); W32(t - 12, 0); W32(t - 8, (bsz - n - 16) | 1); W32(t - 4, big_head); big_head = t; bsz = n;
            }
            W32(best - 8, bsz); memset(GP(best), 0, bsz); return best;
        }
        /* c405: a big block waiting in the quarantine could serve this request (the 133 MB game pool, freed and asked
           for again between missions, sat in the quarantine and a second pool was taken from the top -> "guest heap
           exhausted"): release the waiting big blocks and look again. */
        if (!retried && quar_take_big(n)) { retried = 1; goto again; }
    }
    uint32_t a = heap_top + 16;
    if (a + n >= G_HEAP_HI) {
        /* c424: the low heap is used up (fragmentation after a very long session: a 133 MB pool request at top
           0x64058110 stopped the game). Take the block from the high arena 0x80000000-0xf0000000 (reserved, unused
           until now). Same block headers, so frees go to the same lists and get reused. */
        uint32_t b = heap2_top + 16;
        if (n >= (16u << 20)) big_alloc_report(n, b + n >= G_HEAP2_HI);
        if (b + n >= G_HEAP2_HI || b + n < b) host_stop("guest heap exhausted (top %08x, high top %08x, request %u)", heap_top, heap2_top, n);
        if (heap2_top == G_HEAP2_LO) fprintf(stderr, "[heap] low heap full (top %08x, request %u): using the high arena from %08x\n", heap_top, n, G_HEAP2_LO);
        guest_commit(heap2_top, b + n - heap2_top);
        heap2_top = b + n;
        W32(b - 8, n); W32(b - 4, 0);
        return b;
    }
    if (n >= (16u << 20)) big_alloc_report(n, 0);
    guest_commit(heap_top, a + n - heap_top);
    heap_top = a + n;
    W32(a - 8, n); W32(a - 4, 0);
    return a;
}
/* c369: freed blocks wait in a FIFO before they can be handed out again. The game has use-after-free spots that are
   harmless on the Windows heap (freed memory is not reused at once); with our LIFO size classes the next allocation of
   the same size got the block back immediately and a late write through the stale pointer hit the new owner
   (seen: the primary surface's vtable overwritten at mission end -> "call to address 0"). Bit 1 of the size word marks
   a waiting block; a second free of it is ignored like any double free. */
#define QUAR_MAX   32768
#define QUAR_BYTES (96u << 20)
static uint32_t quar[QUAR_MAX]; static uint32_t quar_head, quar_n, quar_bytes;
static int quar_off = -1;
static void gheap_release_l(uint32_t a) {
    uint32_t sz = R32(a - 8) & ~3u;
    uint32_t n = sz; int c = size_class(&n);
    if (c >= 0 && n == sz) { W32(a - 8, sz | 1); W32(a - 4, cls_head[c]); cls_head[c] = a; }
    else if (c < 0) {
        /* c394: merge with following free big blocks, and give a block at the end of the heap back to the top, so
           big buffers that are freed and allocated again in other sizes no longer push the heap top up for good */
        static int merge = -1; if (merge < 0) { const char *e = getenv("MW4X64_HEAPMERGE"); merge = e && *e == '1'; }   /* c395: off by default (crash at 005091bb after c394; unproven link) */
        for (; merge && a < heap_top;) { uint32_t nx = a + sz + 16; if (nx >= heap_top) break; uint32_t ns = R32(nx - 8);
            if ((ns & 3) != 1 || (ns & ~15u) <= 0x10000) break;
            uint32_t p = 0, b = big_head; while (b && b != nx) { p = b; b = R32(b - 4); } if (!b) break;
            if (p) W32(p - 4, R32(nx - 4)); else big_head = R32(nx - 4);
            sz += (ns & ~15u) + 16; }
        if (merge && a < heap_top && a + sz == heap_top) { heap_top = a - 16; return; }
        W32(a - 8, sz | 1); W32(a - 4, big_head); big_head = a; }
    /* else: a small block whose size is not a class size (should not happen) - leaked */
}
static uint32_t blk_hash(uint32_t a, uint32_t bs) { uint32_t h = 2166136261u, n = bs < 256 ? bs : 256; const uint8_t *g = GP(a); for (uint32_t i = 0; i < n; i++) { h ^= g[i]; h *= 16777619u; } return h; }
static int heap_bad_n;
static void heap_bad(const char *what, uint32_t a, uint32_t off) {
    if (heap_bad_n >= 12) return; heap_bad_n++;
    uint32_t req = R32(a - 12), sz = R32(a - 8);
    fprintf(stderr, "[heap] CHECK: %s: block %08x (requested %u, size %u, flags %u) allocated from %08x, first bad byte at +%u (%08x):", what, a, req, sz & ~15u, sz & 3, R32(a - 16), off, a + off);
    for (uint32_t i = 0; i < 32; i++) fprintf(stderr, " %02x", R8(a + off + i)); fprintf(stderr, "\n"); fflush(stderr); }
void gheap_check(uint32_t frame) {   /* c398: walk the whole heap (MW4X64_HEAPCHECK=1) */
    if (!heapcheck_on() || heap_bad_n >= 12) return;
    pthread_mutex_lock(&heap_mx);
    uint32_t a = G_HEAP_LO + 16, prev = 0, nb = 0;
    while (a < heap_top) {
        uint32_t w = R32(a - 8), bs = w & ~15u;
        if (a + bs > heap_top || (w & 12)) {
            fprintf(stderr, "[heap] CHECK frame %u: broken block header at %08x (size word %08x); previous block %08x (requested %u, size %u, flags %u, allocated from %08x)\n",
                frame, a, w, prev, prev ? R32(prev - 12) : 0, prev ? R32(prev - 8) & ~15u : 0, prev ? R32(prev - 8) & 3 : 0, prev ? R32(prev - 16) : 0);
            heap_bad_n = 12; break; }
        if (!(w & 3)) { uint32_t req = R32(a - 12); if (req <= bs) { const uint8_t *g = GP(a + req); for (uint32_t i = 0; i < bs - req && i < 64; i++) if (g[i] != 0xab) { heap_bad("overrun", a, req + i); break; } } }
        prev = a; a += bs + 16; nb++; }
    pthread_mutex_unlock(&heap_mx);
    { static int n; if (n++ < 3) fprintf(stderr, "[heap] check frame %u: %u blocks walked\n", frame, nb); }
}
static int quar_take_big(uint32_t n) {   /* c405: release quarantined blocks of at least n bytes; 1 if any */
    int any = 0;
    for (uint32_t k = 0; k < quar_n; k++) { uint32_t i = (quar_head + QUAR_MAX - quar_n + k) % QUAR_MAX, o = quar[i];
        if (o && (R32(o - 8) & ~15u) >= n) { quar_bytes -= R32(o - 8) & ~15u; quar[i] = 0; gheap_release_l(o); any = 1; } }
    return any; }
void gheap_free(uint32_t a) {
    if (!a || (a & 15) || !((a >= G_HEAP_LO + 16 && a < heap_top) || (a >= G_HEAP2_LO + 16 && a < heap2_top))) return;   /* c424: high arena too */
    pthread_mutex_lock(&heap_mx);
    if (quar_off < 0) { const char *e = getenv("MW4X64_HEAPQUAR"); quar_off = (e && *e == '0'); }
    uint32_t sz = R32(a - 8);
    if (!(sz & 3)) {
        if (quar_off || (sz & ~15u) >= (16u << 20)) gheap_release_l(a);   /* c405: pools of 16 MB and more skip the quarantine */
        else {
            if (hchk == 1) { uint32_t req = R32(a - 12), bs = sz & ~15u; if (req <= bs) { const uint8_t *g = GP(a + req); for (uint32_t i = 0; i < bs - req; i++) if (g[i] != 0xab) { heap_bad("overrun found at free", a, req + i); break; } }
                W32(a - 12, blk_hash(a, bs)); }   /* contents are kept (the quarantine hides harmless reads after free); a hash finds writes */
            W32(a - 8, sz | 2);
            while (quar_n == QUAR_MAX || (quar_n && quar_bytes + sz > QUAR_BYTES)) {
                uint32_t o = quar[(quar_head + QUAR_MAX - quar_n) % QUAR_MAX]; quar_n--;
                if (!o) continue;   /* c405: taken back by quar_take_big */
                quar_bytes -= R32(o - 8) & ~15u;
                if (hchk == 1 && blk_hash(o, R32(o - 8) & ~15u) != R32(o - 12)) heap_bad("write after free (first 256 bytes changed while in the quarantine)", o, 0);
                gheap_release_l(o);
            }
            quar[quar_head] = a; quar_head = (quar_head + 1) % QUAR_MAX; quar_n++; quar_bytes += sz;
        }
    }
    pthread_mutex_unlock(&heap_mx);
}
/* c369: bump allocator for host COM objects (never freed; separate from the game heap) */
static uint32_t comobj_top = G_COMOBJ_LO;
uint32_t comobj_alloc(uint32_t n) {
    pthread_mutex_lock(&heap_mx);
    uint32_t a = comobj_top; n = (n + 15) & ~15u;
    if (a + n > G_COMOBJ_HI) { pthread_mutex_unlock(&heap_mx); return gheap_alloc(n); }
    guest_commit(a, n); comobj_top = a + n;
    pthread_mutex_unlock(&heap_mx);
    memset(GP(a), 0, n); return a;
}
uint32_t gheap_top(void) { return heap_top; }
uint32_t gheap_size(uint32_t a) { if (!a) return 0; if (hchk == 1) { uint32_t req = R32(a - 12); if (req <= (R32(a - 8) & ~15u)) return req; } return R32(a - 8) & ~15u; }

static uint32_t rt_top = G_RTDATA;
uint32_t rtdata_alloc(uint32_t n) { pthread_mutex_lock(&heap_mx); uint32_t a = rt_top; rt_top += (n + 15) & ~15u; pthread_mutex_unlock(&heap_mx); memset(GP(a), 0, n); return a; }
uint32_t rtdata_str(const char *s) { uint32_t a = rtdata_alloc((uint32_t)strlen(s) + 1); strcpy(GSTR(a), s); return a; }

/* ---- paths: guest sees the game in C:\MW4\ (mw4x subfolder holds the EXE) ---- */
const char *host_path(const char *g) {
    static char buf[4][1024]; static int k; char *o = buf[k++ & 3];
    const char *p = g;
    if ((p[0] | 32) >= 'a' && (p[0] | 32) <= 'z' && p[1] == ':') {
        p += 2;
        if (!strncasecmp(p, "\\MW4", 4) && (p[4] == '\\' || !p[4])) p += 4;
        snprintf(o, 1024, "%s%s", game_root, p);
    } else if (p[0] == '\\') snprintf(o, 1024, "%s%s", game_root, p);
    else snprintf(o, 1024, "%s", p);   /* relative: host cwd is kept in sync with the guest cwd */
    for (char *c = o; *c; c++) if (*c == '\\') *c = '/';
    /* Windows paths are case-insensitive: resolve each component against the directory listing */
    struct stat st;
    if (stat(o, &st) != 0) {
        char res[1024]; size_t rl = 0; const char *p2 = o; res[0] = 0;
        if (*p2 == '/') { res[rl++] = '/'; res[rl] = 0; p2++; }
        while (*p2) {
            const char *e = strchr(p2, '/'); size_t n = e ? (size_t)(e - p2) : strlen(p2);
            char comp[256]; snprintf(comp, sizeof comp, "%.*s", (int)n, p2);
            char cand[1024]; snprintf(cand, sizeof cand, "%s%s", res, comp);
            if (stat(cand, &st) != 0) {
                DIR *d = opendir(rl ? res : "."); struct dirent *de;
                if (d) { while ((de = readdir(d))) if (!strcasecmp(de->d_name, comp)) { snprintf(comp, sizeof comp, "%s", de->d_name); break; } closedir(d); }
            }
            rl += snprintf(res + rl, sizeof res - rl, "%s%s", comp, e ? "/" : "");
            if (!e) break; p2 = e + 1;
        }
        snprintf(o, 1024, "%s", res);
    }
    return o;
}

/* ---- calls ---- */
uint32_t host_import_thunk(const char *dll, const char *name) {   /* magic address of the EXE's import dll!name, 0 if not imported */
    for (uint32_t i = 0; i < imp_count; i++) if (!strcasecmp(IMPORTS[i].dll, dll) && !strcmp(IMPORTS[i].name, name)) return G_IMPTHUNK + 16 * i;
    return 0;
}
const char *volatile host_cur_dll, *volatile host_cur_name;
/* c380: duplicate free in the game's own heap (GameOS free 0x407530) - ignored instead of stopping the game */
void host_dupfree(uint32_t p, uint32_t ret) {
    static unsigned long total; total++;
    if (total <= 10 || total % 100 == 0) fprintf(stderr, "[fix] duplicate free of %08x ignored (called from %08x; %lu so far) - the game used to stop here\n", p, ret, total);
}
/* c373: lifted-code entry guards (lift.py ENTRY_GUARDS) report here: a NaN/Inf value was repaired */
void host_nanfix(uint32_t at, uint32_t obj, uint32_t ret) {
    static uint32_t seen[16]; static int ns; static unsigned long total; total++;
    for (int i = 0; i < ns; i++) if (seen[i] == ret) { if (total % 1000 == 0) fprintf(stderr, "[fix] NaN quaternion repairs so far: %lu\n", total); return; }
    if (ns < 16) { seen[ns++] = ret; fprintf(stderr, "[fix] NaN/Inf quaternion at %08x repaired to identity in f_%06x (called from %08x) - was a stack-overflow crash\n", obj, at, ret); }
}   /* c373: what the runtime is doing for the game (sampling profiler) */
void call_import(CPU *C, uint32_t slot) {
    int lo = 0, hi = (int)imp_count - 1; uint32_t idx = 0xffffffffu;
    while (lo <= hi) { int m = (lo + hi) / 2; if (IMPORTS[m].slot == slot) { idx = m; break; } if (IMPORTS[m].slot < slot) lo = m + 1; else hi = m - 1; }
    if (idx == 0xffffffffu) host_stop("call through IAT slot %08x", slot);
    { static unsigned long n_tr; if (trace_imports && ++n_tr == 400000) { fprintf(stderr, "[host] import trace stopped after 400000 lines (log size)\n"); trace_imports = 0; } }
    if (trace_imports && strcmp(IMPORTS[idx].name, "QueryPerformanceCounter") && strcmp(IMPORTS[idx].name, "GetTickCount") && strcmp(IMPORTS[idx].name, "timeGetTime")) fprintf(stderr, "[imp] %s!%s ret=%08x\n", IMPORTS[idx].dll, IMPORTS[idx].name, R32(C->esp));
    if (!imp_impl[idx]) host_stop("import not implemented: %s!%s (called from %08x)", IMPORTS[idx].dll, IMPORTS[idx].name, R32(C->esp));
    host_cur_dll = IMPORTS[idx].dll; host_cur_name = IMPORTS[idx].name; imp_esp = C->esp; imp_name = IMPORTS[idx].name;
    imp_impl[idx](C);
    host_cur_name = NULL;
}
/* computed jmp at the end of a lifted function. Patch code sometimes pops its own return address and jumps to it
   ("pop edx / add esp,8 / jmp edx"); when the target is not a function but sits right after a call instruction,
   returning from this C function resumes the caller exactly there (with the stack the jump left). */
void call_guest_jmp(CPU *C, uint32_t t) {
    int lo = 0, hi = NFUNCS - 1;
    while (lo <= hi) { int m = (lo + hi) / 2; if (FUNCS[m].addr == t) { FUNCS[m].fn(C); return; } if (FUNCS[m].addr < t) lo = m + 1; else hi = m - 1; }
    if (t >= 0x401006 && t < 0xd77000 && (R8(t - 5) == 0xe8 || (R8(t - 6) == 0xff && (R8(t - 5) & 0x38) == 0x10) || (R8(t - 2) == 0xff && (R8(t - 1) & 0xf8) == 0xd0)
                                          || (R8(t - 3) == 0xff && (R8(t - 2) & 0x38) == 0x10))) {
        static int n; if (n++ < 8) fprintf(stderr, "[host] jmp %08x treated as a return to the caller\n", t);
        return;
    }
    call_guest(C, t);
}
static void sv_abl_inventory_purge(uint32_t handler);
void call_guest(CPU *C, uint32_t t) {
    if (t == 0x5d1660u || t == 0x5d1740u) sv_abl_inventory_purge(t);
    if (t >= G_IMPTHUNK && t < G_IMPTHUNK + 16 * imp_count) { call_import(C, IMPORTS[(t - G_IMPTHUNK) / 16].slot); return; }
    { extern int host_fn_call(CPU *, uint32_t); extern int com_call(CPU *, uint32_t); if (host_fn_call(C, t) || com_call(C, t)) return; }
    if (t == G_RET_MAGIC) host_stop("guest jumped to the host return address");
    {   /* c375: direct-mapped cache in front of the binary search (virtual calls are frequent in the game's C++ code) */
        static const struct fnent *volatile cc[16384]; uint32_t h = (t >> 2) & 16383;   /* one pointer per slot: safe with several guest threads */
        const struct fnent *e = cc[h]; if (e && e->addr == t) { e->fn(C); return; }
        int lo = 0, hi = NFUNCS - 1;
        while (lo <= hi) { int m = (lo + hi) / 2; if (FUNCS[m].addr == t) { cc[h] = &FUNCS[m]; FUNCS[m].fn(C); return; } if (FUNCS[m].addr < t) lo = m + 1; else hi = m - 1; }
    }
    /* code generated at run time (patch thunks such as "mov [abs], imm32 / jmp rel32"): step through a few simple
       instructions until a lifted address is reached */
    if (t != 0) {
        uint32_t pc = t; int steps = 0, ok = 0;
        for (; steps < 16; steps++) {
            int found = 0; { int lo2 = 0, hi2 = NFUNCS - 1; while (lo2 <= hi2) { int m = (lo2 + hi2) / 2; if (FUNCS[m].addr == pc) { found = 1; break; } if (FUNCS[m].addr < pc) lo2 = m + 1; else hi2 = m - 1; } }
            if (found && steps) { ok = 1; break; }
            uint8_t b0 = R8(pc), b1 = R8(pc + 1);
            if (b0 == 0xc7 && b1 == 0x05) { W32(R32(pc + 2), R32(pc + 6)); pc += 10; continue; }          /* mov dword [abs], imm32 */
            if (b0 == 0xe9) { pc = pc + 5 + R32(pc + 1); continue; }                                        /* jmp rel32 */
            if (b0 == 0xeb) { pc = pc + 2 + (int8_t)b1; continue; }                                         /* jmp rel8 */
            if (b0 == 0x68) { C->esp -= 4; W32(C->esp, R32(pc + 1)); pc += 5; continue; }                   /* push imm32 */
            if (b0 >= 0xb8 && b0 <= 0xbf) { uint32_t v = R32(pc + 1); uint32_t *r[8] = {&C->eax, &C->ecx, &C->edx, &C->ebx, &C->esp, &C->ebp, &C->esi, &C->edi}; *r[b0 - 0xb8] = v; pc += 5; continue; }
            if (b0 == 0xff && b1 == 0x25) { pc = R32(R32(pc + 2)); continue; }                             /* jmp [abs] */
            break;
        }
        if (ok) {
            static int nlog; if (nlog++ < 8) fprintf(stderr, "[host] run-time thunk at %08x -> %08x (%d steps)\n", t, pc, steps);
            call_guest(C, pc); return;
        }
    }
    if (t == 0) {
        fprintf(stderr, "[host] null call: eax %08x ecx %08x edx %08x ebx %08x esi %08x edi %08x ebp %08x esp %08x\n", C->eax, C->ecx, C->edx, C->ebx, C->esi, C->edi, C->ebp, C->esp);
        if (C->ecx >= 0x10000) fprintf(stderr, "[host]   [ecx] = %08x %08x %08x %08x\n", R32(C->ecx), R32(C->ecx + 4), R32(C->ecx + 8), R32(C->ecx + 12));
        fprintf(stderr, "[host]   possible return addresses on the guest stack:");
        for (int k = 0, n = 0; k < 256 && n < 16; k++) { uint32_t v = R32(C->esp + 4 * k); if ((v >= 0x401000 && v < 0x742000) || (v >= 0x89e000 && v < 0xd77000)) { fprintf(stderr, " %08x", v); n++; } }
        fprintf(stderr, "\n");
        host_stop("call to address 0 (null function pointer), return address %08x", R32(C->esp));
    }
    { extern char missing_path[]; FILE *m = fopen(missing_path, "a"); if (m) { fprintf(m, "%x\n", t); fclose(m); } }
    fprintf(stderr, "[host] computed call to %08x from %08x; code addresses on the guest stack:", t, R32(C->esp));
    for (int k = 0, n = 0; k < 256 && n < 12; k++) { uint32_t v = R32(C->esp + 4 * k); if ((v >= 0x401000 && v < 0x742000) || (v >= 0x89e000 && v < 0xd77000)) { fprintf(stderr, " %08x", v); n++; } }
    fprintf(stderr, "\n");
    host_stop("computed call to %08x: no lifted function there (added to missing.txt)", t);
}
void guest_call(CPU *C, uint32_t fn) { C->esp -= 4; W32(C->esp, G_RET_MAGIC); call_guest(C, fn); }

/* ---- loader ---- */
static void load_image(void) {
    FILE *f = fopen(exe_path, "rb"); if (!f) host_stop("cannot open %s", exe_path);
    static uint8_t fb[0x900000]; size_t n = fread(fb, 1, sizeof fb, f); fclose(f);
    if (n < 0x38d000 + 0x4d9000) host_stop("exe too small");
    memcpy(MEM + 0x400000, fb, 0x38d000);           /* headers .text .txt2 .rdata .data(raw); bss stays zero */
    memcpy(MEM + 0x89e000, fb + 0x38d000, 0x4d9000);
    /* IAT: every slot -> its magic thunk address, or the address of a runtime variable for data imports */
    for (imp_count = 0; IMPORTS[imp_count].slot; imp_count++) ;
    imp_impl = calloc(imp_count, sizeof *imp_impl);
    int missing = 0;
    for (uint32_t i = 0; i < imp_count; i++) {
        uint32_t dataval = 0;
        imp_impl[i] = find_import_impl(IMPORTS[i].dll, IMPORTS[i].name, &dataval);
        W32(IMPORTS[i].slot, dataval ? dataval : G_IMPTHUNK + 16 * i);
        if (!imp_impl[i] && !dataval) missing++;
    }
    fprintf(stderr, "[host] %u imports, %d not implemented yet\n", imp_count, missing);
    /* TEB / PEB */
    uint32_t teb = TEB_MAIN;
    W32(teb + 0x00, 0xffffffffu);        /* SEH chain end */
    W32(teb + 0x04, G_STACK_TOP);        /* stack base */
    W32(teb + 0x08, G_STACK_LO);         /* stack limit */
    W32(teb + 0x18, teb);                /* self */
    W32(teb + 0x30, teb + 0x1000);       /* PEB */
    W32(teb + 0x1000 + 0x08, 0x400000);  /* PEB.ImageBaseAddress */
}

char missing_path[1100] = "missing.txt";
CPU *host_main_cpu;
int host_ff = 1;
/* c385: native versions of the hottest per-vertex leaf functions (lift.py ENTRY_GUARDS call them).
   MW4X64_NATIVE=0 runs the lifted originals instead. */
int host_native = 1;
static inline float hf(uint32_t a) { return RF32(a); }
/* 0x486d10 (thiscall fog object, vec3*): fog byte for a vertex, distance fog (fast sqrt bit trick) and height fog, min of both */
uint32_t host_fog(uint32_t c, uint32_t p) {
    float e = hf(0x7881ecu);
    float dx = hf(p) - hf(c + 0x20), dy = hf(p + 4) - hf(c + 0x24), dz = hf(p + 8) - hf(c + 0x28);
    float d2 = dz * dz + dy * dy + dx * dx; uint32_t bits; memcpy(&bits, &d2, 4);
    uint32_t ib = (uint32_t)((int32_t)bits >> 1) + 0x1fc00000u; float d; memcpy(&d, &ib, 4);
    uint32_t bl, dl;
    if (!(e + hf(c) <= d)) bl = 0xff;
    else if (!(e + d <= hf(c + 4))) bl = 0;
    else { float f = ((hf(0x74579cu) - (d - hf(c)) * hf(c + 8)) * hf(0x755214u) - hf(0x749094u)) + hf(0x7457c8u); uint32_t u; memcpy(&u, &f, 4); bl = u & 0xff; }
    dl = R8(c + 0x1c);
    if (dl == 0xff) return bl;
    float h = (hf(p + 8) - hf(c + 0x34)) * hf(c + 0x40) + (hf(p + 4) - hf(c + 0x30)) * hf(c + 0x3c) + (hf(p) - hf(c + 0x2c)) * hf(c + 0x38);
    if (e + hf(c + 0xc) <= h) {
        if (!(e + h <= hf(c + 0x10))) dl = 0xff;
        else { float f = (((h - hf(c + 0xc)) * hf(c + 0x18) + (float)dl) - hf(0x749094u)) + hf(0x7457c8u); uint32_t u; memcpy(&u, &f, 4); dl = u & 0xff; }
    }
    return bl < dl ? bl : dl;
}
/* c390: the per-vertex loop of 0x4bdc00 (mesh transform, no clipping; entered at 0x4bdd35 with esi = mesh, ebp = frame):
   transform + project each visible vertex (vis mask [0x822788]) into the mesh's 32-byte TL vertices, remap table
   [0x82277c], colour, uv (+ texture offset), fog byte. Same order of operations as the original x87 code. */
void host_mesh_xf(uint32_t o, uint32_t fp) {
    int n = (int)R32(fp - 0x10); uint32_t m = R32(fp + 8), fog = R32(fp + 0x10), color = R32(fp + 0x14);
    int offs = R8(fp - 1) != 0; float du = hf(fp - 0x14), dv = hf(fp - 0x18);
    uint32_t vis = R32(R32(0x822788u)), remap = R32(0x82277cu), pos = R32(o + 0x14), uv = R32(o + 0x1c);
    float one = hf(0x74579cu), sx = hf(0x822a04u), sy = hf(0x822a00u), ox = hf(0x8229fcu), oy = hf(0x8229f8u);
    float m0 = hf(m), m1 = hf(m + 4), m2 = hf(m + 8), m3 = hf(m + 0xc), m4 = hf(m + 0x10), m5 = hf(m + 0x14), m6 = hf(m + 0x18), m7 = hf(m + 0x1c);
    float m8 = hf(m + 0x20), m9 = hf(m + 0x24), m10 = hf(m + 0x28), m11 = hf(m + 0x2c), m12 = hf(m + 0x30), m13 = hf(m + 0x34), m14 = hf(m + 0x38), m15 = hf(m + 0x3c);
    int skipped = 0;
    for (int i = 0; i < n; i++) {
        if (!R8(vis + (uint32_t)i)) { skipped++; continue; }
        W32(remap + (uint32_t)i * 2, (uint32_t)(i - skipped));
        uint32_t v = pos + (uint32_t)i * 12, t = uv + (uint32_t)i * 8, ov = R32(o + 0x44) + R16(o + 0xa) * 32u;
        float x = hf(v), y = hf(v + 4), z = hf(v + 8);
        float W = ((m13 * y + m15) + m14 * z) + m12 * x;
        float Y = ((m5 * y + m7) + m6 * z) + m4 * x;
        float Z = ((m9 * y + m11) + m10 * z) + m8 * x;
        float X = ((m1 * y + m3) + m2 * z) + m0 * x;
        float r = one / W;
        WF32(ov + 0xc, r); WF32(ov + 8, r * Z); WF32(ov, r * X * sx + ox); W32(ov + 0x18, R32(t)); WF32(ov + 4, r * sy * Y + oy); W32(ov + 0x1c, R32(t + 4));
        W32(ov + 0x10, color);
        if (offs) { WF32(ov + 0x18, du + hf(ov + 0x18)); WF32(ov + 0x1c, dv + hf(ov + 0x1c)); }
        if (fog) W8(ov + 0x17, host_fog(fog, v));
        W16(o + 0xa, R16(o + 0xa) + 1);
    }
}
/* c390: 0x4bd9a0 backface test, flag 0x10 path (thiscall mesh, eye vec3*): face i visible when plane . eye - d >= K */
uint32_t host_backface(uint32_t o, uint32_t eye) {
    int n = (int)R32(o + 0x58); uint32_t pl = R32(o + 0x5c), mask = R32(R32(0x821a84u)); float k = hf(0x745ea4u);
    float ex = hf(eye), ey = hf(eye + 4), ez = hf(eye + 8); uint32_t any = 0;
    memset(GP(mask), 0, (size_t)n);
    for (int i = n - 1; i >= 0; i--) { uint32_t p = pl + (uint32_t)i * 16;
        float d = (hf(p + 4) * ey + hf(p + 8) * ez) + hf(p) * ex - hf(p + 12);
        if (!(d < k)) { W8(mask + (uint32_t)i, 1); any = 1; } }
    return any;
}
/* 0x4a2ed0 (thiscall out vec4, vec3*, matrix*): transform, perspective divide and viewport scale of one vertex */
void host_xform(uint32_t o, uint32_t v, uint32_t m) {
    float x = hf(v), y = hf(v + 4), z = hf(v + 8);
    float w = hf(m + 0x30) * x + hf(m + 0x38) * z + hf(m + 0x34) * y + hf(m + 0x3c);
    float Y = hf(m + 0x10) * x + hf(m + 0x14) * y + hf(m + 0x18) * z + hf(m + 0x1c);
    float Z = hf(m + 0x20) * x + hf(m + 0x24) * y + hf(m + 0x28) * z + hf(m + 0x2c);
    float X = hf(m + 4) * y + hf(m + 8) * z + hf(m + 0xc) + hf(m) * x;
    float r = 1.0f / w;
    WF32(o + 12, r); WF32(o + 8, r * Z); WF32(o, r * X * hf(0x822a04u) + hf(0x8229fcu)); WF32(o + 4, r * Y * hf(0x822a00u) + hf(0x8229f8u));
}
/* native crash (called by the Windows exception filter): nearest lifted function and the guest call chain */
void host_crash_report(void *rip) {
    uintptr_t best = 0; uint32_t ba = 0;
    for (int k = 0; k < NFUNCS; k++) { uintptr_t p = (uintptr_t)FUNCS[k].fn; if (p <= (uintptr_t)rip && p > best) { best = p; ba = FUNCS[k].addr; } }
    if (best && (uintptr_t)rip - best < 0x40000) fprintf(stderr, "[host]   in or after lifted function f_%x (+0x%llx)\n", ba, (unsigned long long)((uintptr_t)rip - best));
    CPU *C = host_main_cpu; if (!C) return;
    fprintf(stderr, "[host]   last synced guest registers: eax %08x ecx %08x edx %08x ebx %08x esi %08x edi %08x ebp %08x esp %08x\n", C->eax, C->ecx, C->edx, C->ebx, C->esi, C->edi, C->ebp, C->esp);
    fprintf(stderr, "[host]   code addresses on the guest stack:");
    for (int k = 0, n = 0; k < 1024 && n < 24; k++) { uint32_t v = R32(C->esp + 4 * k); if ((v >= 0x401000 && v < 0x742000) || (v >= 0x89e000 && v < 0xd77000)) { fprintf(stderr, " %08x", v); n++; } }
    fprintf(stderr, "\n"); fflush(stderr);
}
int main(int argc, char **argv) {
    { const char *e = getenv("MW4X64_MISSING"); if (e) snprintf(missing_path, sizeof missing_path, "%s", e); }
    { const char *e = getenv("MW4X64_NATIVE"); if (e && *e == '0') { host_native = 0; fprintf(stderr, "[host] native vertex functions OFF (MW4X64_NATIVE=0)\n"); } }   /* c385 */
    { const char *e = getenv("MW4X64_FLAGFLOW"); if (e && *e == '0') { host_ff = 0; fprintf(stderr, "[host] flag flow to/from patch code OFF\n"); } }
    const char *default_image = "c307.exe", *default_root = "game";
#ifdef _WIN32
    extern int host_enter_package(void);
    if (argc == 1 && host_enter_package()) {
        host_portable_launch = 1;
        default_image = "mw4x/game_runtime.bin";
        default_root = ".";
    }
#endif
    exe_path = argc > 1 ? argv[1] : default_image;
    static char rootbuf[1024]; if (!realpath(argc > 2 ? argv[2] : default_root, rootbuf)) { mkdir(argc > 2 ? argv[2] : default_root, 0755); realpath(argc > 2 ? argv[2] : default_root, rootbuf); } game_root = rootbuf;
    { uint8_t *m = guest_memory_reserve();   /* c401: at the fixed address MEM (rt.h) unless built with -DMW4X64_MEMVAR */
#ifdef MW4X64_MEMVAR
      MEM = m;
#endif
      if (!m || m != MEM) { fprintf(stderr, "cannot reserve the 4 GB guest address space at %p (got %p)\n", (void *)MEM, (void *)m); return 1; } }
#ifdef _WIN32
    { extern void host_prof_start(void); host_prof_start(); }   /* c370 */
#endif
    guest_commit(0x00010000u, 0x00200000u);              /* main stack area */
    guest_commit(G_IMAGE_LO, G_IMAGE_HI - G_IMAGE_LO);  /* EXE image */
    guest_commit(0x08000000u, 0x01000000u);              /* resource DLLs */
    guest_commit(G_RTDATA, 0x00200000u);                 /* runtime data, TEBs/PEB (0x7fe00000-0x80000000) */
    load_image();
    { extern void host_image_patches(void); host_image_patches(); }   /* c558 */
    char cwd[1024]; snprintf(cwd, sizeof cwd, "%s/mw4x", game_root); if (chdir(cwd)) fprintf(stderr, "[host] no %s\n", cwd);
    static CPU C; memset(&C, 0, sizeof C); host_main_cpu = &C;
    C.esp = G_STACK_TOP;
    __asm__ volatile("fninit"); FSETCW(0x27f);   /* Win32 process default: 53-bit precision */
    uint32_t entry = 0x400000 + R32(0x400000 + R32(0x40003c) + 0x28);
    fprintf(stderr, "[host] entry %08x\n", entry);
    guest_call(&C, entry);
    fprintf(stderr, "[host] entry returned eax=%08x\n", C.eax);
    host_quit((int)C.eax);   /* c395 */
    return (int)C.eax;
}

/* diagnostic: registers, stack arguments and any strings reachable from them, at the entry of traced functions */
static int str_at(uint32_t s, char *o) {
    if (s < 0x10000 || s >= 0xf0000000u) return 0;
    int n = 0; while (n < 60) { uint8_t c = R8(s + n); if (c < 32 || c > 126) break; n++; }
    if (n >= 4 && R8(s + n) == 0) { snprintf(o, 64, "\"%.*s\"", n, (const char *)GP(s)); return 1; }
    return 0;
}
static const char *guess_str(uint32_t p) {           /* a string at p, or reachable through one or two pointers inside it */
    static char b[8][80]; static int k; char *o = b[k++ & 7]; o[0] = 0; char t[64];
    if (p < 0x10000 || p >= 0xf0000000u) return o;
    if (str_at(p, t)) { snprintf(o, 80, "=%s", t); return o; }
    for (int i = 0; i < 24; i++) { uint32_t s = R32(p + 4 * i); if (str_at(s, t)) { snprintf(o, 80, "[+%x]->%s", 4 * i, t); return o; } }
    for (int i = 0; i < 12; i++) { uint32_t s = R32(p + 4 * i); if (s < 0x10000 || s >= 0xf0000000u) continue;
        for (int j = 0; j < 16; j++) { uint32_t s2 = R32(s + 4 * j); if (str_at(s2, t)) { snprintf(o, 80, "[+%x][+%x]->%s", 4 * i, 4 * j, t); return o; } } }
    return o;
}
void host_trace(CPU *C, uint32_t at) {
    static uint32_t seen[64], cnt[64]; int i;
    for (i = 0; i < 64 && seen[i] && seen[i] != at; i++) ;
    if (i == 64) return; seen[i] = at; if (++cnt[i] > 40) return;
    fprintf(stderr, "[trace] %08x ret %08x ecx %08x%s esi %08x%s edi %08x%s args", at, R32(C->esp), C->ecx, guess_str(C->ecx), C->esi, guess_str(C->esi), C->edi, guess_str(C->edi));
    for (int k = 1; k <= 4; k++) { uint32_t v = R32(C->esp + 4 * k); fprintf(stderr, " %08x%s", v, guess_str(v)); }
    fprintf(stderr, "\n");
}

/* c411: throttle / speed trace of the player's mech (entry of the speed update 0x5de5f0; the player's mech is the one with
   a cockpit sound object at +0x3b0). +0x424 throttle, +0x434 target speed, +0x438 current speed, +0x43c / +0x440 / +0x44c /
   +0x47c other speed terms. Every 250 ms while the throttle or speed changes, max 600 lines. */
#include <math.h>
/* c453: per-mech current speed at the start of the speed update (0x5de5f0), for the MW3-style acceleration below */
#define SPD_N 128
static uint32_t spd_m[SPD_N]; static float spd_prev[SPD_N], spd_pre[SPD_N];
static int spd_slot(uint32_t m) { uint32_t h = (m >> 4) & (SPD_N - 1); for (int k = 0; k < SPD_N; k++) { uint32_t i = (h + k) & (SPD_N - 1); if (spd_m[i] == m || !spd_m[i]) { spd_m[i] = m; return (int)i; } } spd_m[h] = m; return (int)h; }
static int spd_mode(int which) {   /* 0: acceleration decay (MW4X64_ACCELDECAY), 1: downhill over the limit (MW4X64_DOWNHILL) */
    static int v[2] = { -1, -1 };
    if (v[which] < 0) { const char *e = getenv(which ? "MW4X64_DOWNHILL" : "MW4X64_ACCELDECAY"); v[which] = !(e && *e == '0');
        fprintf(stderr, which ? "[speed] downhill: the current speed may pass the top speed while the target does (MW4X64_DOWNHILL=0 = stock cap) - %s\n"
                              : "[speed] MW3-style acceleration: strong from a stop, fading toward top speed (MW4X64_ACCELDECAY=0 = stock constant) - %s\n", v[which] ? "on" : "off"); }
    return v[which];
}
/* gen_patches.py c453, 0x5ded6c (after the game moved the current speed +0x438 toward the target +0x434, before the top-speed
   cap): forward acceleration scaled by f = 1.8 * (1 - v / vmax), kept in 0.35 .. 1.8 (vmax = [ebp+0x2c0] * [esp+0x10], the
   cap the game applies next); about the same time to top speed overall, quick off the line, slow near the top. */
void host_speed_accel(uint32_t m, float vmax_base, float vmax_f) {
    if (!m) return; int i = spd_slot(m);
    float prev = spd_prev[i], cur = RF32(m + 0x438u), tgt = RF32(m + 0x434u);
    if (spd_mode(0) && isfinite(prev) && isfinite(cur) && prev >= 0.0f && cur > prev && tgt > prev) {
        float vmax = vmax_base * vmax_f; if (!(vmax > 0.5f)) vmax = tgt > 0.5f ? tgt : 0.5f;
        float f = 1.8f * (1.0f - prev / vmax); if (f < 0.35f) f = 0.35f; if (f > 1.8f) f = 1.8f;
        float n = prev + (cur - prev) * f; if (n > tgt) n = tgt; WF32(m + 0x438u, n); }
    spd_pre[i] = RF32(m + 0x438u);
}
/* gen_patches.py c453, 0x5dedb4 (after the top-speed cap): downhill the target passes the top speed (slope bonus) but the cap
   held the current speed (what the HUD bar shows) at the top; it may now follow the target. */
void host_speed_cap(uint32_t m) {
    if (!m) return; int i = spd_slot(m);
    float cur = RF32(m + 0x438u), pre = spd_pre[i], tgt = RF32(m + 0x434u);
    if (spd_mode(1) && isfinite(pre) && pre > cur && cur >= 0.0f && tgt >= cur) WF32(m + 0x438u, pre < tgt ? pre : tgt);
    spd_prev[i] = RF32(m + 0x438u);
}
/* c483: jump jets touching the ground (gen_patches.py, mod hook jj_land 0x8ee4e5 at the end of the airborne update
   0x5e0820, after the ground ray hit). m = mech, bp = that function's frame: [bp-0x50] hit distance, mech +0x450 feet
   height, +0x16c vertical speed, +0x198 / +0x1a0 horizontal velocity, +0x970 jump jet ([jj+0xe0] FSM, state +0x14: 6 =
   thrust). Returns 1 = put the mech on the ground without landing (no "landed" events), 0 = the hook's own path.
   - Climbing into a slope (vertical speed > 0, ground above the feet): the mod lifts the mech onto the ground and lets it
     keep its horizontal speed, so it slid up the mountain side. Now the horizontal speed is cancelled at that contact:
     the mech rises straight up along the face until it is clear of it.
   - Still thrusting and barely descending at a ground hit (taking off while walking downhill): the native landing sent
     "landed" (mech FSM event 0xb -> walking) while the jets kept firing, so the walk cycle played in the air. Now the
     mech is only put on the ground (vertical speed 0) and the jets lift it on the next step.
   MW4X64_JJGROUND=0 = the mod's old behaviour. */
static int jjg_mode(void) { static int v = -1; if (v < 0) { const char *e = getenv("MW4X64_JJGROUND"); v = !(e && *e == '0'); } return v; }
int host_jj_ground(uint32_t m, uint32_t bp) {
    if (!m || !jjg_mode()) return 0;
    float vy = RF32(m + 0x16cu), hit = RF32(bp - 0x50u), feet = RF32(m + 0x450u);
    uint32_t jj = R32(m + 0x970u), fsm = jj ? R32(jj + 0xe0u) : 0, st = fsm ? R32(fsm + 0x14u) : 0;
    static int nlog;
    if (vy > 0.0f) {
        /* only against a steep face: rise this step (penetration + own climb) over the horizontal step > tan 35 deg;
           gentler slopes keep the mod's lift (taking off while walking uphill keeps its speed) */
        float dt = RF32(bp - 0xcu), vx = RF32(m + 0x198u), vz = RF32(m + 0x1a0u), hstep = sqrtf(vx * vx + vz * vz) * dt;
        if (hit < feet && dt > 0.0f && (feet - hit) + vy * dt > 0.7f * hstep) {
            if (nlog < 40) { nlog++; fprintf(stderr, "[jj] mech %08x climbing into the ground (hit %.2f < feet %.2f, vy %.2f, horizontal %.2f %.2f, jj state %u): horizontal speed cancelled\n", m, hit, feet, vy, RF32(m + 0x198u), RF32(m + 0x1a0u), st); }
            WF32(m + 0x198u, 0.0f); WF32(m + 0x1a0u, 0.0f);
        }
        return 0;
    }
    /* c535: was vy > -2: taking off while walking / running downhill the mech still has the slope's downward speed
       (e.g. -5 m/s at 80 kph on a 15 deg slope); the next ground hit then took the native landing and the jets cut out
       ("jump jets sometimes don't launch going downhill"). While the jets thrust, any ground contact slower than
       MW4X64_JJLANDMPS (default 15 m/s, a real fall) only puts the mech on the ground; the landing comes when the jets stop. */
    static float jjl = -1.0f; if (jjl < 0.0f) { const char *e = getenv("MW4X64_JJLANDMPS"); jjl = e ? (float)atof(e) : 15.0f; if (jjl < 2.0f) jjl = 2.0f; }
    if (st == 6 && vy > -jjl) {
        if (nlog < 40) { nlog++; fprintf(stderr, "[jj] mech %08x ground hit while thrusting (vy %.2f, hit %.2f, feet %.2f): put on the ground, no landing\n", m, vy, hit, feet); }
        WF32(m + 0x16cu, 0.0f);
        return 1;
    }
    return 0;
}
uint32_t host_player_mech;
void host_speedtrace(uint32_t m) {
    if (m) { int i = spd_slot(m); spd_prev[i] = RF32(m + 0x438u); }   /* c453 */
    if (!m || !R32(m + 0x3b0u)) return;
    host_player_mech = m;   /* c455: the player's mech (cockpit sound +0x3b0) for the shadow centre */
    extern void host_capture_player_heat(uint32_t mech);
    host_capture_player_heat(m);
    static uint32_t n, last_ms; static float lt, lc; if (n >= 600) return;
    extern double r_now_ms(void);
    float thr, tgt, cur, a, b, c, d; uint32_t u;
    u = R32(m + 0x424u); memcpy(&thr, &u, 4); u = R32(m + 0x434u); memcpy(&tgt, &u, 4); u = R32(m + 0x438u); memcpy(&cur, &u, 4);
    u = R32(m + 0x43cu); memcpy(&a, &u, 4); u = R32(m + 0x440u); memcpy(&b, &u, 4); u = R32(m + 0x44cu); memcpy(&c, &u, 4); u = R32(m + 0x47cu); memcpy(&d, &u, 4);
    uint32_t now = (uint32_t)r_now_ms();
    if (now - last_ms < 250 || (thr == lt && cur == lc && n > 4)) return;
    last_ms = now; lt = thr; lc = cur; n++;
    /* c414: the HUD speed gauge's two indicators (HUD manager [[0x822ccc]^[0x822cc8]+0x30]^0x85739531, gauge = mgr+0x120:
       +0x5c first indicator, +0x68 second / number, +0x60 / +0x64 forward / reverse range) */
    float g5c = 0, g68 = 0, g60 = 0, g64 = 0; uint32_t gp = 0, p0 = R32(0x822cccu);
    if (p0 >= 0x10000u) { uint32_t p1 = R32(p0) ^ R32(0x822cc8u); if (p1 >= 0x10000u && p1 < 0xfff00000u) { uint32_t mg = R32(p1 + 0x30u) ^ 0x85739531u;
        if (mg >= 0x10000u && mg < 0xfff00000u) { gp = R32(mg + 0x120u); if (gp >= 0x10000u && gp < 0xfff00000u) { u = R32(gp + 0x5cu); memcpy(&g5c, &u, 4); u = R32(gp + 0x68u); memcpy(&g68, &u, 4); u = R32(gp + 0x60u); memcpy(&g60, &u, 4); u = R32(gp + 0x64u); memcpy(&g64, &u, 4); } else gp = 0; } } }
    fprintf(stderr, "[speed] t %u ms mech %08x throttle %.3f target %.3f current %.3f | 43c %.3f 440 %.3f 44c %.3f 47c %.3f | gauge %08x 5c %.2f 68 %.2f range %.1f/%.1f\n", now, m, thr, tgt, cur, a, b, c, d, gp, g5c, g68, g60, g64);
}

/* c412: the stock HUD prints / draws the target speed (0x5a83c4 copies mech +0x440 to the controller field the gauge reads);
   the user wants the gauge to follow the actual speed while the mech accelerates / slows down. MW4X64_HUDSPEED=0 = stock. */
/* c415/c419: HUD speed gauge (class 0x68e600, draw 0x68e8b0): indicator A = +0x68 and the "%dkph" number (input of 0x66fea0),
   indicator B = +0x5c (the stock game smooths it toward A). MW4X64_HUDSPEED:
   3 (default, c419/c420) = bar, marker and number = current speed (decays / climbs like c412); the target speed is
     shown in a new box under the kph box (host_hud_target, HUD box 506,560 - 548,580: fill = target / max speed,
     green forward, red reverse, plus the target kph in digits);
   1 (c415) = A + number = target, B = current speed;  2 (c412) = everything current;  0 = stock (everything target). */
uint32_t host_hud_mech, host_hud_gauge;
int host_hud_current_speed(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("MW4X64_HUDSPEED"); v = (e && *e >= '0' && *e <= '3') ? *e - '0' : 3;
        fprintf(stderr, "[hud] speed gauge mode %d (MW4X64_HUDSPEED: 3 number/main = current + second = target, 1 the reverse, 2 all current, 0 stock)\n", v); }
    return v;
}
/* c418: projectile direct hits also get the splash share (gen_patches.py, 0x63ab70). MW4X64_DIRECTSPLASH: 0 = stock
   (direct hit only PercentageOfDamageToDirectHit, near misses did more), 1 = splash share as splash damage (default),
   2 = splash share with the weapon's own damage type. */
int host_direct_splash(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("MW4X64_DIRECTSPLASH"); v = (e && *e >= '0' && *e <= '2') ? *e - '0' : 1;
        fprintf(stderr, "[dmg] direct hits get the splash share too: mode %d (MW4X64_DIRECTSPLASH=0 stock, 1 as splash, 2 as the weapon's type)\n", v); }
    return v;
}

#include <math.h>
/* c420: target-speed box under the HUD's kph box (called at the end of the speed gauge draw 0x68e8b0, gen_patches.py) */
extern void r_hud_rect(float x0, float y0, float x1, float y1, uint32_t argb);
static void hud_digit(float x, float y, float w, float h, float t, int d, uint32_t col) {
    static const uint8_t seg[11] = {0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f, 0x40};   /* a b c d e f g; 10 = '-' */
    uint8_t m = seg[d < 0 || d > 10 ? 10 : d]; float hm = y + h / 2;
    if (m & 0x01) r_hud_rect(x, y, x + w, y + t, col);                 /* a */
    if (m & 0x02) r_hud_rect(x + w - t, y, x + w, hm, col);            /* b */
    if (m & 0x04) r_hud_rect(x + w - t, hm, x + w, y + h, col);        /* c */
    if (m & 0x08) r_hud_rect(x, y + h - t, x + w, y + h, col);         /* d */
    if (m & 0x10) r_hud_rect(x, hm, x + t, y + h, col);                /* e */
    if (m & 0x20) r_hud_rect(x, y, x + t, hm, col);                    /* f */
    if (m & 0x40) r_hud_rect(x, hm - t / 2, x + w, hm + t / 2, col);   /* g */
}
void host_hud_target(void) {
    if (host_hud_current_speed() != 3 || !host_hud_mech || !host_hud_gauge) return;
    float tgt = RF32(host_hud_mech + 0x440u), fwd = RF32(host_hud_gauge + 0x60u), rev = RF32(host_hud_gauge + 0x64u);
    if (!isfinite(tgt)) return;
    const float x0 = 506, y0 = 560, x1 = 548, y1 = 580;
    const uint32_t line = 0xe040dc40u, back = 0x50003000u;
    r_hud_rect(x0, y0, x1, y1, back);
    float fr = tgt >= 0 ? (fwd > 1 ? tgt / fwd : 0) : (rev < -1 ? tgt / rev : 0); if (fr < 0) fr = 0; if (fr > 1) fr = 1;
    if (fr > 0) r_hud_rect(x0 + 1, y0 + 1, x0 + 1 + fr * (x1 - x0 - 2), y1 - 1, tgt >= 0 ? 0x9030b030u : 0x90c03030u);
    r_hud_rect(x0, y0, x1, y0 + 0.5f, line); r_hud_rect(x0, y1 - 0.5f, x1, y1, line);
    r_hud_rect(x0, y0, x0 + 0.4f, y1, line); r_hud_rect(x1 - 0.4f, y0, x1, y1, line);
    int v = (int)lrintf(tgt), neg = v < 0; if (neg) v = -v; if (v > 999) v = 999;
    int dg[4], n = 0; do { dg[n++] = v % 10; v /= 10; } while (v && n < 3); if (neg) dg[n++] = 10;
    const float w = 4.0f, h = 12.0f, t = 0.9f, gap = 1.6f; float tw = n * w + (n - 1) * gap, x = (x0 + x1) / 2 - tw / 2, y = (y0 + y1) / 2 - h / 2;
    for (int i = n - 1; i >= 0; i--) { hud_digit(x + 0.4f, y + 0.4f, w, h, t, dg[i], 0xa0000000u); hud_digit(x, y, w, h, t, dg[i], 0xf0e0ffe0u); x += w + gap; }
}
/* c422: "%dkph" into guest memory (the game's format 0x772834) for the target-speed box text */
void host_kph_str(uint32_t dst, int v) { snprintf((char *)GP(dst), 32, "%dkph", v); }
/* c423: the mod's HUD boxes and texts in MW4's style, keeping their colours (MW4X64_HUDSTYLE=0 = the mod's own look).
   - Text: the mod draws its notices / status texts (ECM, MASC, JUMP JETS, salvage, "JUMP JETS DESTROYED", ...) with its
     own line font (0x8b6a9d: esi text, eax/edx HUD x/y, ebp colour). Now drawn with MW4's HUD font through the speed
     gauge's text object (like the kph text), in the same colour; the gauge's own text is restored afterwards.
   - Boxes: filled rectangles from the mod (0x5b7d10 called from 0x8a0000-0x910000) become MW4 boxes: the HUD outline
     (0x5b82e0, as the kph box) in the box's colour over a faint fill of the same colour (MW4X64_HUDFILL alpha, default 48). */
void call_guest(CPU *C, uint32_t target);
void f_5b7d10(CPU *C); void f_5b82e0(CPU *C); void f_5b9b70(CPU *C); void f_5b9b30(CPU *C); void f_5b9b50(CPU *C); void f_68f0d0(CPU *C);
extern int host_modopt_boot(int index);
/* Keep the legacy styling hooks dormant. HD Hud selects texture assets. */
static int hudstyle_on(void) { return 0; }
static void gpush(CPU *C, uint32_t v) { C->esp -= 4; W32(C->esp, v); }

/* The expansion's order-name builder hardcodes VOX/Erick. Vengeance
   restores the corresponding Ian clips already in the base voice bank. */
int host_campaign_order_voice(CPU *C) {
    if (R32(0x8b876au) != 1u) return 0; /* 1 = Vengeance */
    uint32_t name = R32(R32(C->esp + 4));
    uint32_t output = R32(C->esp + 8);
    if (!name || !output) return 0;
    static const struct {
        const char *order, *clips[2];
    } orders[] = {
        {"Attack",     {"Attack1", "Attack2"}},
        {"Defend",     {"Defend1", "Defend2"}},
        {"Form",       {"Form1", "Form2"}},
        {"Hold",       {"Hold1", "Hold2"}},
        {"Goto",       {"Goto1", "Goto2"}},
        {"Stop",       {"Stop1", "Stop2"}},
        {"Shutdown",   {"Shutdown1", "Shutdonw2"}},
        {"AttackNear", {"Attack1", "Attack2"}},
        {"Repair",     {"Repair1", "Repair2"}},
    };
    for (unsigned i = 0; i < sizeof orders / sizeof orders[0]; ++i) {
        if (strcasecmp((const char *)GP(name), orders[i].order)) continue;
        CPU saved = *C;
        guest_call(C, 0x415d40u); /* Same random choice used by the stock builder. */
        unsigned variant = (C->eax & 1u) ? 0 : 1;
        *C = saved;
        uint32_t path = C->esp - 96;
        snprintf((char *)GP(path), 96, "VO\\Generic\\%s_Ian.wav{handle}", orders[i].clips[variant]);
        C->esp = path;
        C->ecx = output;
        gpush(C, path);
        guest_call(C, 0x477cc0u); /* Assign the native managed string. */
        *C = saved;
        C->esp += 4; /* Original builder is caller-cleanup. */
        return 1;
    }
    return 0;
}

static void gcall(CPU *C, void (*fn)(CPU *)) { gpush(C, 0x5b7d10u); fn(C); }
static void gicall(CPU *C, uint32_t t) { gpush(C, 0x5b7d10u); call_guest(C, t); }
static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
int host_mod_box(CPU *C) {
    static int inside; uint32_t ra = R32(C->esp);
    if (inside || ra < 0x8a0000u || ra >= 0x910000u || !hudstyle_on()) return 0;
    uint32_t x0 = R32(C->esp + 4), y0 = R32(C->esp + 8), x1 = R32(C->esp + 12), y1 = R32(C->esp + 16), col = R32(C->esp + 20);
    static int fa = -1; if (fa < 0) { const char *e = getenv("MW4X64_HUDFILL"); fa = e ? atoi(e) : 48; if (fa < 0) fa = 0; if (fa > 255) fa = 255; }
    CPU save = *C; inside = 1;
    uint32_t a = col >> 24, dim = (col & 0xffffffu) | ((a * (uint32_t)fa / 255u) << 24);
    if (fa) { gpush(C, dim); gpush(C, y1); gpush(C, x1); gpush(C, y0); gpush(C, x0); gcall(C, f_5b7d10); C->esp += 20; }
    gpush(C, col); gpush(C, y1); gpush(C, x1); gpush(C, y0); gpush(C, x0); gcall(C, f_5b82e0); C->esp += 20;
    inside = 0; *C = save; return 1;
}
int host_mod_text(CPU *C) {
    if (!hudstyle_on() || !host_hud_gauge) return 0;
    uint32_t T = R32(host_hud_gauge + 0x70u), str = C->esi; if (!T || !str) return 0;
    int x = (int)C->eax, y = (int)C->edx; uint32_t col = C->ebp;
    CPU save = *C;
    C->esp -= 128; uint32_t s = C->esp; int n = 0; for (; n < 95; n++) { uint8_t ch = (uint8_t)R8(str + (uint32_t)n); W8(s + (uint32_t)n, ch); if (!ch) break; } W8(s + (uint32_t)n, 0);
    gpush(C, 0); gpush(C, 0); gpush(C, s); C->ecx = T; gcall(C, f_5b9b70);
    gpush(C, fbits((float)y)); gpush(C, fbits((float)x)); C->ecx = T; gcall(C, f_5b9b30);
    gpush(C, fbits((float)y + 40.0f)); gpush(C, fbits((float)x + 400.0f)); C->ecx = T; gcall(C, f_5b9b50);
    gpush(C, col >> 24); gpush(C, col & 255u); gpush(C, (col >> 8) & 255u); gpush(C, (col >> 16) & 255u); C->ecx = T; gcall(C, f_68f0d0);
    gpush(C, 1); C->esp -= 12; WF32(C->esp, (float)x); WF32(C->esp + 4, (float)y - 1.0f); WF32(C->esp + 8, 0.9f);
    C->ecx = T; gicall(C, R32(R32(T) + 0x14u));
    host_kph_str(s, (int)RF32(host_hud_gauge + 0x68u)); gpush(C, 0); gpush(C, 0); gpush(C, s); C->ecx = T; gcall(C, f_5b9b70);
    *C = save; return 1;
}

/* c499: AI pulse laser loop sound kept playing after the AI stopped firing. The mod's pulse module (0x902000) keeps an AI
   row "held" for 3 s after the AI's LAST FIRE REQUEST (pg_fire refreshes row+40 on every request, also when CanFire /
   energy refuse the shot), and the firing loop voice (row+56) only ends when that hold ends - an AI that keeps asking
   to fire without bolts leaving kept the loop going. Like the player's stall release (c126 pg_player_update), an AI row
   whose loop is on but which has fired no bolt for max(2 x row+20, 0.6 s) gets pg_end (0x902617: loop stops, end
   sound); the hold stays, so the next bolt restarts the loop (pg_begin). Called from the start of pg_ai_sweep
   (gen_patches.py). MW4X64_AIPULSESTALL=0 = off. */
void f_902617(CPU *C);
void host_pulse_ai_stall(CPU *C) {
    static int on = -1; if (on < 0) { const char *e = getenv("MW4X64_AIPULSESTALL"); on = !(e && *e == '0'); }
    if (!on) return;
    double now = RF64(0x9033b8u); if (!(now > 0.0)) return;   /* PG_NOW of the previous sweep */
    uint32_t player = R32(0x8ae074u); static unsigned nrel;
    for (uint32_t r = 0x903440u, k = 0; k < 0x200u; k++, r += 0x60u) {
        if (!R32(r) || R32(r + 12u) == player || !R32(r + 0x38u) || !R32(r + 0x34u) || !R32(r + 0x4cu)) continue;
        double last = RF64(r + 24u); float lim = 2.0f * RF32(r + 20u); if (!(lim >= 0.6f)) lim = 0.6f;
        if (!(last > 0.0) || now - last <= (double)lim) continue;
        CPU sv = *C; C->edi = r; C->esp -= 4; W32(C->esp, G_RET_MAGIC); f_902617(C); *C = sv;
        if (nrel++ < 20) fprintf(stderr, "[pulse] AI pulse row %08x: no bolt for %.2f s while the loop played - loop stopped\n", r, now - last);
    }
}

/* c499: trace of guided missile flight (user: locked LRMs dive into the ground near the shooter when running ~100 m from
   the target, also at 60 fps). Called at the start of the mod's missile steering 0x8c5914 (ecx = missile; gen_patches.py).
   The player's missiles (cached owner +0x234 = player mech 0x8ae074; the first 3 missiles of anybody are announced too, to
   check that owner field) are logged during their first 1.5 s, one line per 0.05 s of flight, at most 6000 lines:
   [lrm] missile, weapon id +0x238, state, age +0x290, position (+0xd8 matrix +0x8c/+0x9c/+0xac), velocity +0x168,
   force +0x180, aim point +0x284, unguided +0x299. MW4X64_LRMTRACE=0 = off. */
void host_lrm_trace(uint32_t m) {
    static int on = -1; if (on < 0) { const char *e = getenv("MW4X64_LRMTRACE"); on = !(e && *e == '0'); }
    static int lines, nany;
    if (!on || !m || lines >= 6000) return;
    uint32_t own = R32(m + 0x234u), pl = R32(0x8ae074u); float age = RF32(m + 0x290u);
    if (own != pl) { static uint32_t seen[3]; if (nany < 3 && seen[0] != m && seen[1] != m) { seen[nany++] = m; fprintf(stderr, "[lrm] other missile %08x owner %08x player %08x\n", m, own, pl); } return; }
    if (!(age >= 0.0f && age <= 1.5f)) return;
    static uint32_t sm[64]; static float sa[64]; unsigned h = (m >> 4) & 63u;
    if (sm[h] == m && age >= sa[h] && age - sa[h] < 0.05f) return;
    if (sm[h] != m || age < sa[h]) fprintf(stderr, "[lrm] new missile %08x (yours) id %u\n", m, R32(m + 0x238u)), lines++;
    sm[h] = m; sa[h] = age; lines++;
    uint32_t mx = R32(m + 0xd8u), fsm = R32(m + 0xe0u);
    fprintf(stderr, "[lrm] %08x st %u age %.3f pos %.2f %.2f %.2f vel %.2f %.2f %.2f force %.1f %.1f %.1f aim %.2f %.2f %.2f ung %u\n",
        m, fsm ? R32(fsm + 0x14u) : 0u, age,
        mx ? RF32(mx + 0x8cu) : 0.f, mx ? RF32(mx + 0x9cu) : 0.f, mx ? RF32(mx + 0xacu) : 0.f,
        RF32(m + 0x168u), RF32(m + 0x16cu), RF32(m + 0x170u), RF32(m + 0x180u), RF32(m + 0x184u), RF32(m + 0x188u),
        RF32(m + 0x284u), RF32(m + 0x288u), RF32(m + 0x28cu), R8(m + 0x299u));
}

/* c501/c503: one fire sound per laser shot. The mod's regular lasers (ids 1-6, 10, 14-16, 163-165: PPC-class projectile
   weapons, gm class 0x46e) fire a burst of up to 20 small projectiles; ProjectileWeapon update 0x634290 calls the native
   fire sound 0x63c300 for every projectile through the mod's hook 0x8c58cb, which already skips it for LRMs after the
   first missile of a volley (burst counter weapon+0x1d0 > 0). c503: the same skip for those lasers (c501 muted the flare
   effect instead, which is not where the sound is). Called at the start of f_8c58cb (gen_patches.py); returns 1 = skip
   (the caller returns at once). MW4X64_LASERSND=0 = off. */
int host_laser_snd_skip(CPU *C) {
    static int on = -1; if (on < 0) { const char *e = getenv("MW4X64_LASERSND"); on = !(e && *e == '0'); }
    uint32_t w = C->ecx; if (!on || !w || !R32(w + 0x1d0u)) return 0;
    uint32_t mo = w + 0x78u, vt = R32(mo); if (!vt) return 0;
    CPU sv = *C; C->ecx = mo; guest_call(C, R32(vt + 4u)); uint32_t gm = C->eax; *C = sv;
    if (!gm || R32(gm + 0x0cu) != 0x46eu) return 0;
    uint32_t id = R32(gm + 0x2cu);
    if (!((id >= 1 && id <= 6) || id == 10 || (id >= 14 && id <= 16) || (id >= 163 && id <= 165))) return 0;
    if (id == 2 && R32(gm + 0x44u) <= 1) return 0;   /* c505: id 2 is also the IS ER PPC (one shot) */
    static unsigned n; if (n++ < 6) fprintf(stderr, "[laser] weapon %08x (id %u) shot %u of the burst: fire sound skipped\n", w, id, R32(w + 0x1d0u));
    return 1;
}
/* c505: beam of a laser shot (laserbeam.inc). Called for every projectile of a regular laser burst (start of f_8c58cb,
   after the projectile was spawned): gun port = launch site world matrix (weapon+0x198 -> 0x56cd00, as 0x6343a0 does),
   end = the aim line (weapon+0x1d4: origin, direction, length) clamped to the weapon range gm+0x58. */
extern void lb_note(uint32_t w, uint32_t site, const float *s, const float *e, uint32_t col, float width, float hold_s, int final_shot, const char *tex);
extern int lb_tracks_muzzle(uint32_t w, uint32_t site);
extern void lb_move_muzzle(uint32_t w, uint32_t site, const float *muzzle);

static int laser_muzzle(CPU *C, uint32_t site, float muzzle[3]) {
    if (!site) return 0;
    uint32_t owner = R32(site + 0x40u);
    if (!owner || !R32(owner + 0xd8u)) return 0;
    CPU saved = *C;
    C->esp -= 0x80;
    uint32_t buffer = C->esp;
    C->esp -= 4;
    W32(C->esp, buffer);
    C->ecx = site;
    guest_call(C, 0x56cd00u);
    uint32_t matrix = C->eax;
    *C = saved;
    if (!matrix) return 0;
    for (int i = 0; i < 3; ++i) muzzle[i] = RF32(matrix + 0xcu + 0x10u * i);
    return isfinite(muzzle[0]) && isfinite(muzzle[1]) && isfinite(muzzle[2]);
}

void host_laser_track_muzzle(CPU *C) {
    uint32_t weapon = C->ecx;
    uint32_t site = R32(weapon + 0x198u);
    float muzzle[3];
    if (lb_tracks_muzzle(weapon, site) && laser_muzzle(C, site, muzzle))
        lb_move_muzzle(weapon, site, muzzle);
}

void host_laser_beam(CPU *C) {
    static int on = -1; if (on < 0) { const char *e = getenv("MW4X64_LASERBEAM"); on = !(e && *e == '0'); }
    uint32_t w = C->ecx; if (!on || !w) return;
    uint32_t mo = w + 0x78u, vt = R32(mo); if (!vt) return;
    CPU sv = *C; C->ecx = mo; guest_call(C, R32(vt + 4u)); uint32_t gm = C->eax; *C = sv;
    if (!gm || R32(gm + 0x0cu) != 0x46eu) return;
    uint32_t id = R32(gm + 0x2cu), nf = R32(gm + 0x44u);
    if (!((id >= 1 && id <= 6) || id == 10 || (id >= 14 && id <= 16) || (id >= 163 && id <= 165))) return;
    if (id == 2 && nf <= 1) return;
    uint32_t site = R32(w + 0x198u), aim = R32(w + 0x1d4u); if (!site || !aim) return;
    float s[3];
    if (!laser_muzzle(C, site, s)) return;
    float d[3] = { RF32(aim + 0x0cu), RF32(aim + 0x10u), RF32(aim + 0x14u) }, len = RF32(aim + 0x18u);
    float e[3] = { RF32(aim) + d[0] * len, RF32(aim + 4u) + d[1] * len, RF32(aim + 8u) + d[2] * len };
    float v[3] = { e[0] - s[0], e[1] - s[1], e[2] - s[2] }, dl = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]), rng = RF32(gm + 0x58u);
    if (!(dl > 0.5f) || !(dl < 1e5f)) return;
    if (rng > 1.0f && dl > rng) { float k = rng / dl; for (int i = 0; i < 3; i++) e[i] = s[i] + v[i] * k; }
    uint32_t col; float wd;
    switch (id) {
    case 4: col = 0xff2a18; wd = 0.55f; break; case 5: col = 0xff2a18; wd = 0.32f; break; case 6: col = 0xff2a18; wd = 0.30f; break;          /* IS L / M / S: red */
    case 14: col = 0xff4a20; wd = 0.55f; break; case 15: col = 0xff4a20; wd = 0.32f; break; case 16: col = 0xff4a20; wd = 0.30f; break;        /* IS ER: orange-red */
    case 1: col = 0x30ff40; wd = 0.55f; break; case 2: col = 0x30ff40; wd = 0.32f; break; case 3: col = 0x30ff40; wd = 0.30f; break;          /* clan ER (ppc2): green */
    case 163: col = 0x40ff60; wd = 0.70f; break; case 164: col = 0x40ff60; wd = 0.55f; break; case 165: col = 0x40ff60; wd = 0.40f; break;     /* heavy: green, wider */
    default: col = 0x4080ff; wd = 0.60f; break;                                                                                             /* binary: blue */
    }
    /* c509: exactly the texture of the weapon's projectile trail effect (heatx weapon +0x90 -> projectile +0x68 trail ->
       .video effect id -> that effect's #RLM texture in mwx.effects / mwx2.effects; c508 swapped in the _3 versions, so
       medium showed fxrmp_3, which looks like the large laser's fxrlp_3):
       largelaser (4/14/1) lpl_trail fxrlp_7, mediumlaser (5/15/2) mpl_trail fxrmp_7, ersmalllaser / iersmalllaser (16/3)
       spl_trail fxrsp_7, fxo\smalllaser (6) effect 5047 = rspl_trail fxrsp_3 (its name-table entry is a duplicate
       "rmpl_trail"), heavy L/M/S (163/164/165) xlpl/xmpl/xspl_trail fxblp_3/fxbmp_3/fxbsp_3, binarylaser (10) clpl_trail fxglp_3 */
    /* Medium beams share the green texture of the standard small pulse trail. */
    const char *tex;
    switch (id) {
    case 4: case 14: case 1: tex = "fxrlp_3"; break; case 5: case 15: case 2: tex = "fxrmp_3"; break; case 16: case 3: tex = "fxrsp_3"; break; case 6: tex = "fxrsp_3"; break;   /* c590: user - the HD _3 set (512x512) for the regular lasers, not the downgraded _7 (32x32 / 64x64) */
    case 163: tex = "fxblp_3"; break; case 164: tex = "fxbmp_3"; break; case 165: tex = "fxbsp_3"; break; default: tex = "fxglp_3"; break;
    }
    float rate = RF32(gm + 0x74u); float hold = nf > 1 ? 2.5f * rate : 0.15f; if (hold < 0.05f) hold = 0.05f; if (hold > 0.3f) hold = 0.3f;
    { static float wk = -1; if (wk < 0) { const char *ev = getenv("MW4X64_LASERWIDTH"); wk = ev ? (float)atof(ev) : 1.6f; if (!(wk > 0.1f) || wk > 5) wk = 1.6f; } wd *= wk; }   /* c590: user - beams too small (x1.6 default) */
    uint32_t shot = R32(w + 0x1d0u); /* zero-based, advanced after the emission hook */
    lb_note(w, site, s, e, col, wd, hold, !nf || shot >= nf - 1u, tex);
}

/* c528: archive member unpack cache. The game unpacks LZW-packed archive members with 0x40f310(dst, src, srclen)
   (stdcall, returns the unpacked size). Swamp 01 / Lunar 01 stutter every few seconds: 20 MB of the same members
   (sky textures) read and unpacked again mid-mission, 40-50 % of the 150-280 ms hitch in this decoder. Unpacked
   results of packed data >= 256 KB are kept (keyed by a hash of the packed bytes + their size, up to 768 MB, least
   recently used dropped first) and copied out on the next request. MW4X64_UNPACKCACHE=0 = off. */
#include <pthread.h>
typedef struct { uint64_t h; uint32_t slen, olen; uint8_t *o; uint64_t use; } lzc_e;
#define LZC_N 1024   /* c535: was 256 */
static lzc_e lzc[LZC_N]; static size_t lzc_bytes; static uint64_t lzc_tick; static pthread_mutex_t lzc_mx = PTHREAD_MUTEX_INITIALIZER;
static uint32_t lzc_hits, lzc_miss; static uint64_t lzc_saved;
static int lzc_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("MW4X64_UNPACKCACHE"); v = !(e && *e == '0'); } return v; }
static uint64_t lzc_hash(const uint8_t *p, uint32_t n) {
    uint64_t h = 0xcbf29ce484222325ull ^ n, a = 0x9e3779b97f4a7c15ull; uint32_t i = 0;
    for (; i + 8 <= n; i += 8) { uint64_t w; memcpy(&w, p + i, 8); h = (h ^ w) * 0x100000001b3ull; a += w * 0xff51afd7ed558ccdull; }
    for (; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h ^ (a >> 7) ^ (a << 29);
}
/* c535: menu switches unpacked the same fonts / screens (64..256 KB packed) every time (hitches of 60-90 ms in the log
   when switching menus quickly); smaller members are cached now too. MW4X64_UNPACKMINKB (default 32). */
static uint32_t lzc_min(void) { static uint32_t v; if (!v) { const char *e = getenv("MW4X64_UNPACKMINKB"); int k = e ? atoi(e) : 32; if (k < 4) k = 4; v = (uint32_t)k << 10; } return v; }
int host_lzw_hit(CPU *C) {
    if (!lzc_on()) return 0;
    uint32_t sp = C->esp, dst = R32(sp + 4), src = R32(sp + 8), len = R32(sp + 12);
    if (len < lzc_min() || !dst || !src) return 0;
    uint64_t h = lzc_hash(GP(src), len); int hit = -1;
    pthread_mutex_lock(&lzc_mx);
    for (int i = 0; i < LZC_N; i++) if (lzc[i].o && lzc[i].h == h && lzc[i].slen == len) { hit = i; break; }
    if (hit >= 0) { memcpy(GP(dst), lzc[hit].o, lzc[hit].olen); lzc[hit].use = ++lzc_tick; C->eax = lzc[hit].olen; lzc_hits++; lzc_saved += lzc[hit].olen;
        if (lzc_hits <= 10 || lzc_hits % 50 == 0) fprintf(stderr, "[unpack] cache hit %u: %u packed -> %u bytes copied instead of unpacked (%u misses, %.0f MB saved so far)\n", lzc_hits, len, lzc[hit].olen, lzc_miss, lzc_saved / 1048576.0); }
    pthread_mutex_unlock(&lzc_mx);
    if (hit < 0) return 0;
    C->esp = sp + 16;   /* ret 0xc */
    return 1;
}
void host_lzw_store(uint32_t dst, uint32_t end, uint32_t src, uint32_t len) {
    if (!lzc_on() || len < lzc_min() || end <= dst || !src) return;
    uint32_t olen = end - dst; if (olen > (64u << 20)) return;
    uint64_t h = lzc_hash(GP(src), len); uint8_t *o = malloc(olen); if (!o) return; memcpy(o, GP(dst), olen);
    pthread_mutex_lock(&lzc_mx); lzc_miss++;
    for (int i = 0; i < LZC_N; i++) if (lzc[i].o && lzc[i].h == h && lzc[i].slen == len) { pthread_mutex_unlock(&lzc_mx); free(o); return; }
    while (lzc_bytes + olen > (768u << 20)) { int lo = -1; for (int i = 0; i < LZC_N; i++) if (lzc[i].o && (lo < 0 || lzc[i].use < lzc[lo].use)) lo = i; if (lo < 0) break; lzc_bytes -= lzc[lo].olen; free(lzc[lo].o); lzc[lo].o = NULL; }
    int slot = -1; for (int i = 0; i < LZC_N; i++) if (!lzc[i].o) { slot = i; break; }
    if (slot < 0) { slot = 0; for (int i = 1; i < LZC_N; i++) if (lzc[i].use < lzc[slot].use) slot = i; lzc_bytes -= lzc[slot].olen; free(lzc[slot].o); }
    lzc[slot] = (lzc_e){h, len, olen, o, ++lzc_tick}; lzc_bytes += olen;
    pthread_mutex_unlock(&lzc_mx);
}

/* c535: helicopter deaths (mod code sx_heli 0x8f2918, gen_patches.py).
   1. The mod's spin / dive fall ends only when its ground ray (0x548060 from 0x8f2dc8) hits; when it never hits (ray
      misses, no collision world [0x8248a8]) the helicopter fell forever: never "destroyed" (0x53f740 not called), so it
      stayed in the target HUD, and its death smoke trail with the falling sound kept going. After MW4X64_HELIFALLMS
      (default 12000 ms) of falling the landing path (0x8f2dec) runs anyway.
   2. At the mod's landing (after 0x53f740) the death smoke trail (+0x540, gm+0x68, carries the falling / dying sound)
      was never ended - the native crash completion 0x602334 sends it state 5 and drops the handle; the mod skipped that
      to keep the wreck visible. Now the trail is ended the native way (the wreck and its own fire stay).
   MW4X64_HELIFIX=0 = old behaviour. */
static int heli_fix(void) { static int v = -1; if (v < 0) { const char *e = getenv("MW4X64_HELIFIX"); v = !(e && *e == '0'); } return v; }
int host_heli_fall_timeout(uint32_t ms, uint32_t heli) {
    if (!heli_fix()) return 0;
    static int lim = -1; if (lim < 0) { const char *e = getenv("MW4X64_HELIFALLMS"); lim = e ? atoi(e) : 12000; if (lim < 2000) lim = 2000; }
    if (ms < (uint32_t)lim || ms > 600000u) return 0;
    static int n; if (n++ < 20) fprintf(stderr, "[heli] helicopter %08x fell %u ms without a ground hit: landing it now (destroyed, trail ended)\n", heli, ms);
    return 1;
}
void host_heli_landed(CPU *C, uint32_t heli) {
    if (!heli_fix() || !heli) return;
    CPU save = *C; uint32_t h = heli + 0x540u;
    C->ecx = h; gicall(C, 0x484b90u); uint32_t obj = C->eax;            /* weak handle -> trail effect object */
    if (obj >= 0x10000u) {
        uint32_t fsm = R32(obj + 0xe0u);
        if (fsm >= 0x10000u && R32(fsm) >= 0x400000u) { gpush(C, 0); gpush(C, 5); C->ecx = fsm; gicall(C, R32(R32(fsm) + 4u)); }   /* native 0x60237a: state 5 = end */
        C->ecx = h; gicall(C, 0x484ac0u);                                 /* release the handle (0x602384) */
        W8(heli + 0x508u, 1);
    }
    /* Native helicopter death calls 0x540360 to clear the object's active
       world flags and refresh its registration while keeping the wreck model. */
    if (R32(heli) == 0x76b4ccu && (R32(heli + 0x10u) & 0xf000u) &&
        R32(0x76b4ecu) == 0x53f3c0u) {
        C->ecx = heli;
        gicall(C, 0x540360u);
    }
    static int n; if (n++ < 20) fprintf(stderr, "[heli] helicopter %08x landed: death trail %s\n", heli, obj >= 0x10000u ? "ended" : "already gone");
    *C = save;
}

/* c538: infantry (mech ids 200..205 at gamemodel +0x630, the same test as the salvage filter in part_008b).
   1. Stomp: mech-vs-mech collision (0x5dc420, gen_patches.py). The collision damage message (id 4, size 0x44, damage
      float at +0x14) a unit sends itself at 0x5dcb41: an infantry unit hit by a real mech gets MW4X64_STOMPDMG
      (default 100000) instead = instant kill (the c533 blood death effects play); a mech hit by infantry takes none.
   2. Body: at a mech's death 0x5ddbf7 / 0x5ddded hide its model ([+0xd8]+0x18 |= 0xc0) and spawn the death entity
      (0x646d50, gm+0x64 / +0x54 = core mechs\infantry_destroyed). For infantry the model stays visible (final pose
      of the death animation) and no infantry_destroyed body is spawned.
   MW4X64_INFANTRY=0 = old behaviour (bit 1 stomp, bit 2 body; default 3). */
static int inf_opt(void) { static int v = -1; if (v < 0) { const char *e = getenv("MW4X64_INFANTRY"); v = e ? atoi(e) : 3;
    fprintf(stderr, "[inf] infantry: stomp %s, keep own body at death %s (MW4X64_INFANTRY bits 1/2, default 3)\n", (v & 1) ? "on" : "off", (v & 2) ? "on" : "off"); } return v; }
static uint32_t mech_gm(CPU *C, uint32_t obj) {
    if (obj < 0x10000u) return 0;
    uint32_t ci = R32(obj + 4u); if (ci < 0x400000u || R32(ci) != 0x429u) return 0;   /* class Mech */
    uint32_t sub = obj + 0x78u, vt = R32(sub); if (vt < 0x400000u || vt >= 0x900000u) return 0;
    uint32_t fn = R32(vt + 4u); if (fn < 0x400000u || fn >= 0x980000u) return 0;
    CPU s = *C; C->ecx = sub; gicall(C, fn); uint32_t g = C->eax; *C = s;          /* the game model getter (as 0x5dc7fe) */
    return g >= 0x10000u ? g : 0;
}
/* Opt-in pose probe driven by the dedicated Hatchetman preview input. */
typedef struct {
    uint32_t owner;
    double start;
    unsigned sample;
    int blade_valid, contacted;
    float blade[3];
} HatchetPreview;
static HatchetPreview hatchet_preview[8];

static float hatchet_swing_angle(double age) {
    if (!(age >= 0.0 && age < 0.72)) return 0.0f;
    float from, to, t;
    if (age < 0.18) { from = 0.0f; to = -0.32f; t = (float)(age / 0.18); }
    else if (age < 0.34) { from = -0.32f; to = 0.70f; t = (float)((age - 0.18) / 0.16); }
    else { from = 0.70f; to = 0.0f; t = (float)((age - 0.34) / 0.38); }
    return from + (to - from) * t * t * (3.0f - 2.0f * t);
}

static int hatchet_preview_enabled(void) {
    static int enabled = -1;
    if (enabled < 0) {
        const char *value = getenv("MW4X64_HATCHET_PREVIEW");
        enabled = value && !strcmp(value, "1");
    }
    return enabled;
}

static unsigned hatchet_request_at;

void host_hatchet_preview_request(void) {
    if (!hatchet_preview_enabled()) return;
    extern double r_now_ms(void);
    __atomic_store_n(&hatchet_request_at, (unsigned)r_now_ms() | 1u, __ATOMIC_RELAXED);
}

static uint32_t hatchet_blade_site(CPU *C, uint32_t owner) {
    CPU saved = *C;
    static const char name[] = "site_ascia";
    C->esp -= 16;
    uint32_t guest_name = C->esp;
    memcpy(GP(guest_name), name, sizeof name);
    gpush(C, guest_name);
    C->ecx = owner;
    gicall(C, 0x645380u);
    uint32_t site = C->eax;
    *C = saved;
    return site;
}

static uint32_t hatchet_trace_contact(CPU *C, uint32_t owner, const float from[3], const float to[3], float *travel, unsigned *kind, float impact[3], float surface[3]) {
    uint32_t world = R32(0x8248a8u);
    float delta[3], length2 = 0.0f;
    for (int i = 0; i < 3; ++i) {
        delta[i] = to[i] - from[i];
        length2 += delta[i] * delta[i];
    }
    if (!world || !(length2 > 0.0001f && length2 <= 64.0f)) return 0;
    float length = sqrtf(length2);
    CPU saved = *C;
    C->esp -= 80u;
    uint32_t ray = C->esp, query = ray + 32u, normal = query + 24u;
    memset(GP(ray), 0, 80u);
    for (int i = 0; i < 3; ++i) {
        WF32(ray + 4u * i, from[i]);
        WF32(ray + 12u + 4u * i, delta[i] / length);
    }
    WF32(ray + 24u, length);
    W32(query, ray);
    W32(query + 4u, normal);
    W32(query + 16u, owner);
    W32(query + 20u, 0xf000u);  /* Same mixed-scene filter as the native beam query. */
    gpush(C, query);
    C->ecx = world;
    gicall(C, 0x548060u);
    uint32_t hit = C->eax;
    *travel = RF32(ray + 24u);
    *kind = R8(query + 12u);
    for (int i = 0; i < 3; ++i) {
        impact[i] = from[i] + delta[i] * (*travel / length);
        surface[i] = RF32(normal + 4u * i);
    }
    *C = saved;
    return hit != owner && *travel >= 0.0f && *travel <= length ? hit : 0;
}

static void hatchet_apply_damage(CPU *C, uint32_t owner, uint32_t target,
                                 const float impact[3], const float surface[3]) {
    static int enabled = -1;
    if (enabled < 0) {
        const char *value = getenv("MW4X64_HATCHET_DAMAGE");
        enabled = value && strcmp(value, "1") == 0;
    }
    if (!enabled) return;

    /* The mixed-scene query can return the terrain object as its fallback. */
    uint32_t manager = R32(0x822cccu);
    if (!manager) return;
    uint32_t scene = R32(manager) ^ R32(0x822cc8u);
    if (!scene || target == (R32(scene + 0x1cu) ^ 0x85739531u)) return;
    uint32_t flags = R32(target + 0x10u);
    if (!(flags & 0xf000u) || (flags & (1u << 19))) return;

    CPU saved = *C;
    C->esp -= 0x44u;
    uint32_t packet = C->esp;
    memset(GP(packet), 0, 0x44u);
    gpush(C, 0);
    gpush(C, 2);
    gpush(C, 0x44u);
    gpush(C, 4);
    C->ecx = packet;
    gicall(C, 0x592c80u);
    gpush(C, target + 0x14u);
    C->ecx = packet + 0x10u;
    gicall(C, 0x54f1a0u);
    WF32(packet + 0x14u, 10.0f);
    W8(packet + 0x18u, R8(owner + 0x14u));
    W16(packet + 0x1au, R16(owner + 0x16u));
    W8(packet + 0x1cu, 9);
    for (int i = 0; i < 3; ++i) {
        WF32(packet + 0x20u + 4u * i, surface[i]);
        WF32(packet + 0x2cu + 4u * i, impact[i]);
    }
    W32(packet + 0x40u, UINT32_MAX);
    gpush(C, packet);
    C->ecx = target;
    gicall(C, 0x53ac90u);
    *C = saved;
    fprintf(stderr, "[hatchet] dispatched test impact to %08x\n", target);
}

static void hatchet_trace_blade(CPU *C, uint32_t owner, unsigned slot, double now) {
    HatchetPreview *swing = &hatchet_preview[slot];
    static const double phase[] = {0.02, 0.18, 0.34, 0.60};
    double age = now - swing->start;
    if (swing->owner != owner || !(age >= phase[0] && age < 0.72)) return;
    unsigned sample = swing->sample;
    int log_phase = sample < sizeof phase / sizeof phase[0] && age >= phase[sample];
    int contact_window = age >= 0.15 && age < 0.40 && !swing->contacted;
    if (!log_phase && !contact_window) return;
    float blade[3];
    uint32_t site = hatchet_blade_site(C, owner);
    if (!site || !laser_muzzle(C, site, blade)) {
        fprintf(stderr, "[hatchet] swing cancelled: blade site unavailable on %08x\n", owner);
        *swing = (HatchetPreview){0};
        return;
    }
    if (log_phase) {
        while (sample + 1 < sizeof phase / sizeof phase[0] && age >= phase[sample + 1]) ++sample;
        swing->sample = sample + 1;
        fprintf(stderr, "[hatchet] blade phase %u age %.3f at %.3f %.3f %.3f\n", sample, age, blade[0], blade[1], blade[2]);
    }
    if (contact_window && age >= 0.18 && swing->blade_valid) {
        float travel, impact[3], surface[3];
        unsigned kind;
        uint32_t hit = hatchet_trace_contact(C, owner, swing->blade, blade, &travel, &kind, impact, surface);
        if (hit) {
            swing->contacted = 1;
            fprintf(stderr, "[hatchet] first blade contact %08x kind %u at %.3f m, age %.3f (preview)\n",
                    hit, kind, travel, age);
            hatchet_apply_damage(C, owner, hit, impact, surface);
        }
    }
    memcpy(swing->blade, blade, sizeof swing->blade);
    swing->blade_valid = contact_window;
}

void host_hatchet_preview_tick(CPU *C) {
    uint32_t owner = C->ecx;
    if (!owner || owner != host_player_mech || !R32(owner + 0x3b0u)) return;
    unsigned slot = (owner >> 4) & 7u;
    if (R32(owner + 0x10u) & (1u << 19)) {
        if (hatchet_preview[slot].owner == owner) hatchet_preview[slot].owner = 0;
        return;
    }
    double now = RF64(0x7b5bf0u);
    if (!(now > 0.0 && now < 1e9)) return;
    hatchet_trace_blade(C, owner, slot, now);
    unsigned request = __atomic_exchange_n(&hatchet_request_at, 0, __ATOMIC_RELAXED);
    if (!request) return;
    extern double r_now_ms(void);
    if (((unsigned)r_now_ms() | 1u) - request > 200u) return;
    uint32_t chassis = mech_gm(C, owner);
    if (!chassis || R32(chassis + 0x630u) != 48u) return;
    if (hatchet_preview[slot].owner == owner &&
        now >= hatchet_preview[slot].start && now - hatchet_preview[slot].start < 0.72)
        return;
    if (!hatchet_blade_site(C, owner)) {
        fprintf(stderr, "[hatchet] swing unavailable: no blade attachment on %08x\n", owner);
        return;
    }
    hatchet_preview[slot] = (HatchetPreview){.owner = owner, .start = now};
}

float host_hatchet_preview_pose(uint32_t owner) {
    if (!hatchet_preview_enabled() || !owner || (R32(owner + 0x10u) & (1u << 19))) return 0.0f;
    unsigned slot = (owner >> 4) & 7u;
    if (hatchet_preview[slot].owner != owner) return 0.0f;
    return hatchet_swing_angle(RF64(0x7b5bf0u) - hatchet_preview[slot].start);
}

static int mech_is_inf(CPU *C, uint32_t obj, int *is_mech) {
    uint32_t g = mech_gm(C, obj); if (is_mech) *is_mech = g != 0; if (!g) return 0;
    uint32_t id = R32(g + 0x630u); return id >= 200u && id <= 205u;
}
/* Refine the native lead using its selected weapon and filtered target motion. */
int host_c3_intercept(void) {
    const uint32_t target = 0x8b5af0u, velocity = 0x8b5b14u, shooter = 0x8b5b20u;
    double distance2 = 0.0, velocity2 = 0.0, radial = 0.0;
    for (unsigned i = 0; i < 12; i += 4) {
        double offset = (double)RF32(target + i) - RF32(shooter + i);
        double motion = RF32(velocity + i);
        distance2 += offset * offset;
        velocity2 += motion * motion;
        radial += offset * motion;
    }
    double speed = RF32(0x8b5b40u), accel = RF32(0x8b5b44u);
    double limit = RF32(0x8b5363u), time;
    if (!(distance2 > 0.0 && isfinite(distance2) && isfinite(velocity2) &&
          speed > 0.0 && isfinite(speed) && isfinite(accel) && limit > 0.0 && limit <= 10.0)) return 0;
    if (accel < 0.01) {
        double discriminant = radial * radial - (velocity2 - speed * speed) * distance2;
        if (discriminant < 0.0) return 0;
        double denom = sqrt(discriminant) - radial;
        if (!(denom > 0.0)) return 0;
        time = distance2 / denom;
    } else {
        /* Projectile distance is monotonic and overtakes the target at most
           once when muzzle speed already exceeds target speed. */
        if (speed * speed <= velocity2) return 0;
        double travel = limit * (speed + 0.5 * accel * limit);
        if (travel * travel < distance2 + limit * (2.0 * radial + limit * velocity2)) return 0;
        double low = 0.0, high = limit;
        for (int n = 0; n < 14; ++n) {
            double mid = (low + high) * 0.5;
            travel = mid * (speed + 0.5 * accel * mid);
            if (travel * travel < distance2 + mid * (2.0 * radial + mid * velocity2)) low = mid;
            else high = mid;
        }
        time = (low + high) * 0.5;
    }
    if (!(time > 0.0 && time <= limit)) return 0;
    WF32(0x8b5b4cu, (float)time);
    for (unsigned i = 0; i < 12; i += 4)
        WF32(0x8b5b2cu + i, (float)(RF32(target + i) + time * RF32(velocity + i)));
    return 1;
}

int host_zoom_bracket_fits(uint32_t bracket) {
    if (!R8(bracket + 0x71u)) return 0;
    float width = RF32(0x8da17cu), height = RF32(0x8da180u);
    float left = RF32(0x8da184u), top = RF32(0x8da188u);
    float right = fminf(left + width, (float)R32(0x79d5d8u));
    float bottom = fminf(top + height, (float)R32(0x79d5dcu));
    left = fmaxf(left, 0.0f);
    top = fmaxf(top, 0.0f);
    float x = RF32(bracket + 0x80u), y = RF32(bracket + 0x84u);
    float half_width = fabsf(RF32(bracket + 0x88u));
    float half_height = fabsf(RF32(bracket + 0x8cu));
    return x - half_width >= left && x + half_width <= right &&
           y - half_height >= top && y + half_height <= bottom;
}

void host_cinematic_trace(uint32_t camera, uint32_t viewport) {
    static int enabled = -1;
    if (enabled < 0) {
        const char *value = getenv("MW4X64_CINEMA_TRACE");
        enabled = value && strcmp(value, "1") == 0;
    }
    if (!enabled) return;
    static uint32_t previous_camera;
    static unsigned frames;
    if (previous_camera != camera) {
        previous_camera = camera;
        frames = 0;
    }
    unsigned sample = frames++;
    if (sample >= 8 && sample % 120 != 0) return;
    uint32_t matrix = R32(camera + 0xd8u);
    fprintf(stderr, "[cinema] sample %u camera %08x viewport %08x fade %g time %g/%g target %g",
            sample, camera, viewport, RF32(camera + 0x334u), RF32(camera + 0x32cu),
            RF32(camera + 0x330u), RF32(camera + 0x33cu));
    if (matrix) fprintf(stderr, " position %g %g %g", RF32(matrix + 0x5cu),
                        RF32(matrix + 0x6cu), RF32(matrix + 0x7cu));
    fputc('\n', stderr);
}

static uint32_t stomp_self; static int stomp_n, stomp_contact_n;
/* c624: battle armour is crushed too (user). Small unit = infantry 200-205 or battle armour 178 179 191 195-197 207-209
   (the c542 list); the stomp test uses this, the infantry-only rules (own body at death, death sounds) keep mech_is_inf. */
static int mech_is_small(CPU *C, uint32_t obj, int *is_mech) {
    uint32_t g = mech_gm(C, obj); if (is_mech) *is_mech = g != 0; if (!g) return 0;
    uint32_t id = R32(g + 0x630u);
    return (id >= 200u && id <= 205u) || id == 178u || id == 179u || id == 191u || (id >= 195u && id <= 197u) || (id >= 207u && id <= 209u);
}
/* c572: infantry that walk with the AI's "speed to target" flag move WITH the mech (same direction, similar speed), so the
   relative speed^2 at the contact ([esp+0x18]) stayed under the collision threshold ([esp+0x54]) and 0x5dc73f skipped the
   damage message - no stomp. Now, when an infantry unit (self) touches a real mech that itself moves faster than
   MW4X64_STOMPMINSPD (default 1.0 m/s; 0 = old behaviour), the relative speed^2 is raised just over the threshold, so the
   damage message (and the c538 stomp in host_stomp) follows. A standing mech still does not crush anybody. */
static float stomp_minspd(void) { static float v = -1; if (v < 0) { const char *e = getenv("MW4X64_STOMPMINSPD"); v = e ? (float)atof(e) : 1.0f; if (v < 0) v = 0;
    fprintf(stderr, "[inf] stomp also for infantry moving with the mech: mech speed >= %.1f m/s (MW4X64_STOMPMINSPD, 0 = off)\n", v); } return v; }
void host_stomp_contact(CPU *C, uint32_t self, uint32_t other, float rel2, float thr) {
    if (!(inf_opt() & 1)) return;
    int om = 0, a = mech_is_small(C, self, 0), b = mech_is_small(C, other, &om); if (a == b) return;   /* c624: + battle armour */
    int forced = 0; float ms2 = 0;
    if (a && om && !b && rel2 < thr && stomp_minspd() > 0) {
        float vx = RF32(other + 0x198u), vy = RF32(other + 0x19cu), vz = RF32(other + 0x1a0u); ms2 = vx * vx + vy * vy + vz * vz;
        float m = stomp_minspd();
        if (ms2 >= m * m) { WF32(C->esp + 0x18u, thr * 1.001f + 0.01f); forced = 1; }
    }
    if (stomp_contact_n >= 24) return;
    stomp_contact_n++;
    fprintf(stderr, "[inf] contact %08x (%s) with %08x (%s): relative speed^2 %.1f (needs %.1f)%s", self, a ? "infantry / BA" : "mech", other, b ? "infantry / BA" : "mech", rel2, thr, forced ? "" : "\n");
    if (forced) fprintf(stderr, " - mech moving (speed^2 %.1f): counted as a stomp (c572)\n", ms2);
}
void host_stomp(CPU *C, uint32_t self, uint32_t other, uint32_t msg) {
    stomp_self = 0;
    if (!(inf_opt() & 1) || msg < 0x10000u) return;
    int om = 0, si = mech_is_small(C, self, 0), oi = mech_is_small(C, other, &om);   /* c624: + battle armour */
    if (si && om && !oi) {
        static float dmg = -1; if (dmg < 0) { const char *e = getenv("MW4X64_STOMPDMG"); dmg = e ? (float)atof(e) : 100000.0f; if (dmg < 1) dmg = 1; }
        if (stomp_n < 30) fprintf(stderr, "[inf] stomp: infantry %08x run over by mech %08x (collision damage %.1f -> %.0f)\n", self, other, RF32(msg + 0x14u), dmg);
        /* c624: the collision message carries hit zone -1 (+0x40: the game picks the zone at the contact point - the feet / legs),
           so a stomp took a leg and a light mech needed ~3 stomps. Zone 6 = CenterTorso (0x54b850 zone names: LeftLeg 0, RightLeg 1,
           LeftArm 2, RightArm 3, RightTorso 4, LeftTorso 5, CenterTorso 6) - one stomp kills. */
        /* c625: c624's zone field (+0x40) is not what mechs use. The mech damage handler 0x5e3260 picks the zones from the
           hit side byte +0x1c (5 head + torsos, 6 / 12 both legs, 7 / 8 an arm + a leg, 9 CT + RT + LT, 10 rear CT; others none)
           and splits the damage evenly between them. A stomp touches the feet: side 6 = both legs, the infantry lost its
           legs and lived. Side 9 puts the stomp on the centre and side torsos: one stomp kills. */
        if (stomp_n < 30) fprintf(stderr, "[inf]   hit side %d -> 9 (centre + side torsos: instant kill)\n", (int)(int8_t)R8(msg + 0x1cu));
        W8(msg + 0x1cu, 9u);
        WF32(msg + 0x14u, dmg); stomp_self = self;
        { extern void stomp_pend_add(uint32_t unit, uint32_t msg); stomp_pend_add(self, msg); }   /* c631 */
        /* c627: the first stomp only ever stripped the armour (log: "hit", the next stomp "destroyed") - one damage message
           does not carry the excess into the internals. The same message is now delivered extra times first (0x53ac90, the
           entity message dispatch: thiscall, msg, ret 4), so the native send below is the killing one. MW4X64_STOMPHITS = number
           of hits per stomp (default 3, 1 = c625). If the unit is already destroyed the native send carries no damage. */
        { static int nh = -1; if (nh < 0) { const char *e = getenv("MW4X64_STOMPHITS"); nh = e ? atoi(e) : 1;   /* c631: same-frame repeats did not help (still "hit") */ if (nh < 1) nh = 1; if (nh > 8) nh = 8;
              fprintf(stderr, "[inf] stomp: %d damage messages per stomp (MW4X64_STOMPHITS)\n", nh); }
          for (int k = 1; k < nh && !(R32(self + 0x10u) >> 19 & 1); k++) {
              CPU s = *C; gpush(C, msg); C->ecx = self; gicall(C, 0x53ac90u); *C = s;
              W8(msg + 0x1cu, 9u); WF32(msg + 0x14u, dmg); }
          if (R32(self + 0x10u) >> 19 & 1) WF32(msg + 0x14u, 0.0f); }
    } else if (!si && oi) WF32(msg + 0x14u, 0.0f);   /* the mech takes no damage from the infantry */
    else if (!si && !oi && om) {   /* c625: mech rammed by a mech - the stock collision damage (a few points, split over 2-4 zones) is
        multiplied by MW4X64_RAMDMG (default 4.0; 1 = stock). Battle armour / infantry contacts are not changed. */
        static float k = -1; if (k < 0) { const char *e = getenv("MW4X64_RAMDMG"); k = e ? (float)atof(e) : 4.0f; if (k < 0) k = 0;
            fprintf(stderr, "[ram] mech-to-mech collision damage x %.2f (MW4X64_RAMDMG, 1 = stock)\n", k); }
        int sm = 0; (void)mech_is_small(C, self, &sm);
        if (sm) { float d0 = RF32(msg + 0x14u); WF32(msg + 0x14u, d0 * k);
            static int nr; if (nr++ < 12) fprintf(stderr, "[ram] mech %08x hit by mech %08x: collision damage %.1f -> %.1f (side %d)\n", self, other, d0, d0 * k, (int)(int8_t)R8(msg + 0x1cu)); } }
}
void host_stomp_after(uint32_t self) {
    if (!stomp_self || stomp_self != self) return;
    stomp_self = 0;
    if (stomp_n++ < 30) fprintf(stderr, "[inf] stomp result: infantry %08x %s\n", self, (R32(self + 0x10u) >> 19 & 1) ? "destroyed" : "hit (destroyed flag pending)");
}
/* c628: slope pose smoothing. The mech poses (stand / walk / run, up / down / left / right blends of the animscripts) follow
   LocalGroundPitch / LocalGroundRoll = mech +0x46c / +0x470 (attributes 0x63f6f9 / 0x63f737). The ground sampler 0x5ddfe0
   (and the airborne update 0x5e0820) sets them to the mean of the last 4 per-frame foot raycast samples - 4 FRAMES, so at
   the x64 build's frame rates that is a few hundredths of a second: every terrain triangle edge, rock or the crest of a
   slope snaps the legs between the up / even / down poses. Each mech now eases towards the sampled value with a time
   constant (game time, pauses freeze it): MW4X64_SLOPESMOOTH = seconds (default 0.30, 0 = off / stock). */
/* c631: one stomp still left the infantry alive (c627's extra messages in the SAME frame did not help either: log "hit"
   after 3 messages, the next stomp - a later frame - "destroyed"). The unit's damage state only takes the excess of a hit
   in a later frame, so the stomp message is now delivered again on the following frames (from the unit's own ground
   update, which every mech and infantry unit runs each frame) until the unit is destroyed: MW4X64_STOMPFOLLOW =
   follow-up hits (default 3, 0 = off). Log "[inf] follow-up". */
static struct { uint32_t unit; int frames, tries; uint8_t msg[0x44]; } stomp_pend[16];
void stomp_pend_add(uint32_t unit, uint32_t msg) {
    int k, f = -1;
    for (k = 0; k < 16; k++) { if (stomp_pend[k].unit == unit) { f = k; break; } if (f < 0 && !stomp_pend[k].unit) f = k; }
    if (f < 0) f = 0;
    stomp_pend[f].unit = unit; stomp_pend[f].frames = 0; stomp_pend[f].tries = 0;
    memcpy(stomp_pend[f].msg, GP(msg), 0x44);
}
static void stomp_pend_tick(CPU *C, uint32_t m) {
    static int nf = -1; if (nf < 0) { const char *e = getenv("MW4X64_STOMPFOLLOW"); nf = e ? atoi(e) : 3; if (nf < 0) nf = 0; if (nf > 10) nf = 10;
        fprintf(stderr, "[inf] stomp: up to %d follow-up hits on the next frames (MW4X64_STOMPFOLLOW)\n", nf); }
    for (int k = 0; k < 16; k++) {
        if (stomp_pend[k].unit != m) continue;
        if (R32(m + 0x10u) >> 19 & 1) { static int nl; if (nl++ < 30) fprintf(stderr, "[inf] follow-up: infantry %08x destroyed after %d follow-up hit(s)\n", m, stomp_pend[k].tries); stomp_pend[k].unit = 0; return; }
        if (stomp_pend[k].tries >= nf) { static int nl2; if (nl2++ < 30) fprintf(stderr, "[inf] follow-up: infantry %08x still alive after %d follow-up hit(s)\n", m, stomp_pend[k].tries); stomp_pend[k].unit = 0; return; }
        if (++stomp_pend[k].frames < 1) return;
        CPU s = *C; uint32_t sp = (C->esp - 0x200u) & ~15u;
        memcpy(GP(sp), stomp_pend[k].msg, 0x44);
        C->esp = sp; gpush(C, sp); C->ecx = m; gicall(C, 0x53ac90u); *C = s;
        stomp_pend[k].tries++;
        return;
    }
}
float host_torso_pitch_blend(float twist, float arm_share) {
    if (!host_modopt_boot(10)) return arm_share;
    const float start = 65.0f * 0.01745329252f;
    const float end = 80.0f * 0.01745329252f;
    float angle = fabsf(twist);
    if (!(angle > start) || !isfinite(arm_share)) return arm_share;
    if (angle >= end) return 0.0f;
    float t = (angle - start) / (end - start);
    return fminf(arm_share, 1.0f) * (1.0f - t * t * (3.0f - 2.0f * t));
}
void host_slope_smooth(CPU *C, uint32_t m) {
    if (m >= 0x10000u) stomp_pend_tick(C, m);
    static float tau = -1;
    if (tau < 0) { const char *e = getenv("MW4X64_SLOPESMOOTH"); tau = e && *e ? (float)atof(e) : host_modopt_boot(10) ? 0.30f : 0.0f; if (!(tau >= 0)) tau = 0; if (tau > 3) tau = 3;
        fprintf(stderr, "[slope] ground pitch / roll pose smoothing %.2f s (MW4X64_SLOPESMOOTH, 0 = stock)\n", tau); }
    if (tau <= 0 || m < 0x10000u) return;
    static struct { uint32_t m; double t; float p, r; } S[128];
    double now = RF64(0x7b5bf0u); if (!(now > 0.0 && now < 1e9)) return;
    float p = RF32(m + 0x46cu), r = RF32(m + 0x470u);
    if (!(p == p && r == r && fabsf(p) < 10.0f && fabsf(r) < 10.0f)) return;
    unsigned h = (m >> 4) & 127u, i = h, k;
    for (k = 0; k < 8; k++) { i = (h + k) & 127u; if (S[i].m == m) break; }
    if (k == 8) {                                   /* new mech: a free or stale slot (not updated for 2 s) */
        for (k = 0; k < 8; k++) { i = (h + k) & 127u; if (!S[i].m || !(now - S[i].t < 2.0 && now >= S[i].t)) break; }
        if (k == 8) return;
        S[i].m = m; S[i].t = now; S[i].p = p; S[i].r = r; return;
    }
    double dt = now - S[i].t;
    if (!(dt >= 0.0) || dt > 0.5) { S[i].t = now; S[i].p = p; S[i].r = r; return; }   /* restart / respawn / long gap: take as is */
    S[i].t = now;
    float a = 1.0f - expf(-(float)dt / tau);
    float dp = p - S[i].p, dr = r - S[i].r;
    S[i].p += dp * a; S[i].r += dr * a;
    WF32(m + 0x46cu, S[i].p); WF32(m + 0x470u, S[i].r);
    if (m == host_player_mech) { static int nl; if (nl < 20 && (fabsf(dp) > 0.10f || fabsf(dr) > 0.10f)) { nl++;
        fprintf(stderr, "[slope] player ground pose jump: sampled pitch %.1f roll %.1f deg, shown %.1f %.1f\n", p * 57.2958f, r * 57.2958f, S[i].p * 57.2958f, S[i].r * 57.2958f); } }
}
void host_inf_keepvis(CPU *C, uint32_t mech, uint32_t node) {
    if (!(inf_opt() & 2) || node < 0x10000u || !mech_is_inf(C, mech, 0)) return;
    W32(node + 0x18u, R32(node + 0x18u) & ~0xc0u);
    /* c624: the c543 death screams were never heard - c533 / c543 put the infantry death effect at game model +0x68, which the
       vehicle / building deaths play (0x5ef19d, 0x635c21) but the mech death code (infantry are mechs) never reads. It is played
       here, at the infantry's death, the way the game plays death effects: 0x646c00 (thiscall: &resource id, &position). */
    { static uint32_t last; uint32_t g = mech_gm(C, mech);
      if (g && last != mech && node >= 0x10000u && (R32(g + 0x68u) & 0xffffu) != 0xffffu && (R32(g + 0x68u) & 0xffffu) != 0) { last = mech;
        CPU s = *C; uint32_t sp = (C->esp - 0x100u) & ~15u;
        WF32(sp, RF32(node + 0x8cu)); WF32(sp + 4u, RF32(node + 0x9cu)); WF32(sp + 8u, RF32(node + 0xacu));
        C->esp = sp; gpush(C, sp); gpush(C, g + 0x68u); C->ecx = mech; gicall(C, 0x646c00u); uint32_t fx = C->eax; *C = s;
        static int nd; if (nd++ < 20) fprintf(stderr, "[inf] infantry %08x death sound / effect %u:%u played (effect %08x, death mode %u)\n", mech, R32(g + 0x68u) & 0xffffu, R32(g + 0x68u) >> 16, fx, R32(mech + 0x5a8u)); } }
    static int n; if (n++ < 20) fprintf(stderr, "[inf] infantry %08x died: its own body stays\n", mech);
}
int host_inf_nospawn(CPU *C, uint32_t obj) {
    if (!(inf_opt() & 2) || !mech_is_inf(C, obj, 0)) return 0;
    static int n; if (n++ < 20) fprintf(stderr, "[inf] infantry %08x: no infantry_destroyed body spawned\n", obj);
    return 1;
}

/* c541: target window (and the other small camera views) - the picture was stretched: the camera kept the main view's frustum
   aspect (top / right extent = screen height / width, 16:9 at 2560x1440) while its viewport has another shape (target box
   225 x 170, about 4:3): models 1.33x too tall (user: turret above the box, infantry below it). At StartDraw (0x528800) a
   camera whose viewport (fractions +0x2c8 x0, +0x2cc y0, +0x2d0 x1, +0x2d4 y1 of the screen) is smaller than half the screen
   and whose symmetric perspective frustum (+0x20c / +0x210 x, +0x214 / +0x218 y, +0x21c near, +0x220 far) does not have the
   viewport's shape gets its y extent set to x extent * viewport h / w (0x528c40 rebuilds the projection +0x284).
   MW4X64_VIEWASPECT=0 = off. */
void host_view_aspect(CPU *C, uint32_t cam) {
    static int on = -1; if (on < 0) { const char *e = getenv("MW4X64_VIEWASPECT"); on = !(e && *e == '0'); fprintf(stderr, "[view] small camera views keep their own aspect: %s (MW4X64_VIEWASPECT)\n", on ? "on" : "off"); }
    if (!on || cam < 0x10000u) return;
    float W = (float)(int32_t)R32(0x79d5d8), H = (float)(int32_t)R32(0x79d5dc); if (!(W > 0 && H > 0)) return;
    float x0 = RF32(cam + 0x2c8), y0 = RF32(cam + 0x2cc), x1 = RF32(cam + 0x2d0), y1 = RF32(cam + 0x2d4);
    float vw = fabsf(x1 - x0) * W, vh = fabsf(y1 - y0) * H;
    if (!(vw > 8 && vh > 8) || (vw > 0.5f * W && vh > 0.5f * H)) return;
    float l = RF32(cam + 0x20c), r = RF32(cam + 0x210), t = RF32(cam + 0x214), b = RF32(cam + 0x218), n = RF32(cam + 0x21c), f = RF32(cam + 0x220);
    if (!(n > 0 && f > n && fabsf(l) > 1e-6f && fabsf(t) > 1e-6f) || fabsf(l + r) > 1e-3f * fabsf(l) || fabsf(t + b) > 1e-3f * fabsf(t)) return;   /* symmetric perspective only */
    float want = fabsf(l) * vh / vw, k = want / fabsf(t);
    static uint32_t seen[8]; static int ns; int known = 0; for (int i = 0; i < ns; i++) if (seen[i] == cam) known = 1;
    if (!known && ns < 8) { seen[ns++] = cam; fprintf(stderr, "[view] camera %08x viewport %.0f x %.0f px (%.3f..%.3f, %.3f..%.3f), frustum x %.4f y %.4f near %.2f: aspect %.3f, viewport %.3f%s\n",
        cam, vw, vh, x0, x1, y0, y1, l, t, n, fabsf(t / l), vh / vw, (k > 1.03f || k < 0.97f) ? " -> corrected" : ""); }
    if (k < 1.03f && k > 0.97f) return;
    CPU s = *C;
    gpush(C, fbits(b * k)); gpush(C, fbits(t * k)); gpush(C, fbits(r)); gpush(C, fbits(l)); gpush(C, fbits(f)); gpush(C, fbits(n));
    C->ecx = cam; gicall(C, 0x528c40u); *C = s;
}

/* c542: no salvage from infantry or battle armour (user). Codex's filter in the salvage hook (part_008b, 0x8bb3e3) read
   R32(R32(mech + 0x78) + 0x630) - [mech + 0x78] is the model handle's vtable, not the game model, so it never matched.
   The game model comes from the handle's getter (as everywhere in the game: [mech+0x78] vt+4, mech_gm); its +0x630 mech id:
   infantry 200-205, battle armour 178 elemental, 179 kanazuchi, 191 longinus, 195 golem, 196 standard, 197 gnome,
   207 salamander, 208 gray death, 209 infiltrator. With the unit, its weapons / components / chassis are not salvaged. */
int host_no_salvage(CPU *C, uint32_t mech) {
    uint32_t g = mech_gm(C, mech); if (!g) return 0;
    uint32_t id = R32(g + 0x630u);
    int no = (id >= 200u && id <= 205u) || id == 178u || id == 179u || id == 191u || (id >= 195u && id <= 197u) || (id >= 207u && id <= 209u);
    if (no) { static int n; if (n++ < 20) fprintf(stderr, "[salvage] mech %08x (id %u, infantry / battle armour): no salvage\n", mech, id); }
    return no;
}

/* c542: no recoil from missile launchers (user: AI mechs recoiled when firing SRMs). The recoil kick 0x8a33f3 (ECX = the
   weapon) only skipped weapons on fixed resource-id lists (lasers, MGs, ...) - launchers added later (DF_SRM4 ...) were
   not on them. Now any MissileWeapon class (0x473 MissileWeapon, 0x474 SRM, 0x475 MRM, 0x476 LRM, 0x477 SSRM) gets no
   kick, for every mech. MW4X64_MISSILERECOIL=1 = old behaviour. */
int host_recoil_skip(uint32_t weapon) {
    static int on = -1; if (on < 0) { const char *e = getenv("MW4X64_MISSILERECOIL"); on = !(e && *e == '1'); }
    if (!on || weapon < 0x10000u) return 0;
    uint32_t ci = R32(weapon + 4u); if (ci < 0x400000u || ci >= 0x900000u) return 0;
    uint32_t cls = R32(ci); if (cls < 0x473u || cls > 0x477u) return 0;
    static int n; if (n++ < 10) fprintf(stderr, "[recoil] missile launcher %08x (class %#x): no recoil kick\n", weapon, cls);
    return 1;
}

/* c552: LBX cluster shot, MW3 style (user). LBX autocannons fire a cone of pellets: one trigger pull = one call of the LBX
   spawn (0x5e7320, reached through Codex's AI aim wrapper 0x9200ec = the class vtable +0xc4); the gen patch at
   L_5e7320 calls host_lbx. Outer call (LBX weapon id): the whole wrapper is run again N times from here (each run
   redoes the AI aim), and in every run (depth 1) the aim ray [weapon+0x1d4] (+0xc direction) gets a random direction
   inside a cone and the weapon model's damage +0x54 = damage / N. The spawn copies the damage into the mover
   (LBX mover +0x228, distance falloff at impact 0x5ec0f0), so each pellet carries its share; ray and damage are
   restored after each run. Ammo / recycle are handled by the fire code outside, once per trigger pull.
   Pellets N = round(damage / MW4X64_LBXPELLET (2.0)), 3..24; cone half angle MW4X64_LBXSPREAD degrees (3.0).
   LBX weapon ids (game model +0x2c): 91 92 103 104 105 106 700 (MW4X64_LBXIDS="a,b,..." replaces the list).
   MW4X64_LBX=0 = stock single slug.
   Fork (user: "a fork of the LBX weapon type"): LBX weapons get their own class vtable - a copy of the LBX class table
   0x768740 in guest memory, set by the LBX constructor 0x5e72b0 (gen patch after its vtable store) when the weapon model
   is an LBX id, or at the first shot if the model was not bound yet. Only objects with that vtable fire clusters;
   Snub-nose PPC / Sniper (same class 0x4bf) keep the stock table and are never touched. */
static int lbx_depth; static uint32_t lbx_ray, lbx_gm; static float lbx_dir[3], lbx_dmg, lbx_tan; static int lbx_n;
static uint32_t lbx_rng = 0x9e3779b9u;
static float lbx_rand(void) { lbx_rng ^= lbx_rng << 13; lbx_rng ^= lbx_rng >> 17; lbx_rng ^= lbx_rng << 5; return (float)(lbx_rng >> 8) * (1.0f / 16777216.0f); }
static uint32_t lbx_fork_vt; static int lbx_on = -1; static float lbx_pellet = 2.0f, lbx_spread = 1.5f, lbx_ai_slug = 250.0f; static int lbx_player_cluster = 0;   /* c558: slug by default (user) */   /* c555: cone 3 -> 1.5 deg (user: less spread) */ static uint32_t lbx_ids[32]; static int lbx_nids;
static void lbx_init(void) {
    const char *e = getenv("MW4X64_LBX"); lbx_on = !(e && *e == '0');
    if ((e = getenv("MW4X64_LBXPELLET")) && atof(e) > 0.1) lbx_pellet = (float)atof(e);
    if ((e = getenv("MW4X64_LBXSPREAD")) && atof(e) >= 0 && atof(e) < 30) lbx_spread = (float)atof(e);
    if ((e = getenv("MW4X64_LBXAISLUG")) && atof(e) >= 0) lbx_ai_slug = (float)atof(e);
    static const uint32_t def[] = { 91, 92, 103, 104, 105, 106, 700 };
    if ((e = getenv("MW4X64_LBXIDS")) && *e) { const char *p = e; while (*p && lbx_nids < 32) { char *q; unsigned long v = strtoul(p, &q, 10); if (q == p) { p++; continue; } lbx_ids[lbx_nids++] = (uint32_t)v; p = q; } }
    else for (int i = 0; i < 7; i++) lbx_ids[lbx_nids++] = def[i];
    lbx_tan = tanf(lbx_spread * 3.14159265f / 180.0f);
    fprintf(stderr, "[lbx] cluster shot %s: %.1f damage per pellet, cone %.1f deg, %d weapon ids (MW4X64_LBX / _LBXPELLET / _LBXSPREAD / _LBXIDS)\n", lbx_on ? "ON" : "off", lbx_pellet, lbx_spread, lbx_nids);
}
static uint32_t lbx_model(CPU *C, uint32_t w) {   /* the weapon's game model through its handle getter, as the spawn itself (0x5e732c) */
    uint32_t sub = w + 0x78u, vt = R32(sub); if (vt < 0x400000u || vt >= 0x900000u) return 0;
    uint32_t fn = R32(vt + 4u); if (fn < 0x400000u || fn >= 0x980000u) return 0;
    CPU s0 = *C; C->ecx = sub; gicall(C, fn); uint32_t gm = C->eax; *C = s0;
    return gm >= 0x10000u ? gm : 0;
}
static int lbx_is_id(uint32_t id) { for (int i = 0; i < lbx_nids; i++) if (lbx_ids[i] == id) return 1; return 0; }
static int lbx_fork(CPU *C, uint32_t w, uint32_t gm, const char *when) {   /* give this weapon the LBX cluster class table */
    if (!lbx_fork_vt) {
        CPU s0 = *C; gpush(C, 0x200u); gicall(C, 0x46d2e0u); uint32_t m = C->eax; *C = s0;   /* operator new (cdecl) */
        if (m < 0x10000u) { static int nf; if (nf++ < 3) fprintf(stderr, "[lbx] fork: no memory for the class table\n"); return 0; }
        for (uint32_t k = 0; k < 0x200u; k += 4) W32(m + k, R32(0x768740u + k));
        lbx_fork_vt = m; fprintf(stderr, "[lbx] LBX cluster class table %08x (copy of the LBX class 0x768740, spawn slot +0xc4 -> %08x)\n", m, R32(m + 0xc4u));
    }
    W32(w, lbx_fork_vt);
    static int nl; if (nl++ < 12) fprintf(stderr, "[lbx] weapon %08x (model %08x id %u) -> LBX cluster class (%s)\n", w, gm, R32(gm + 0x2cu), when);
    return 1;
}
void host_lbx_ctor(CPU *C, uint32_t w) {   /* gen patch: end of the LBX constructor 0x5e72b0, after [w] = 0x768740 */
    if (lbx_on < 0) lbx_init();
    if (!lbx_on || w < 0x10000u || R32(w) != 0x768740u) return;
    uint32_t gm = lbx_model(C, w); if (!gm) return;   /* not bound yet: forked at the first shot */
    if (lbx_is_id(R32(gm + 0x2cu))) lbx_fork(C, w, gm, "built");
}
/* c573: cluster pellets do their damage only where they hit. The LBX mover's impact 0x5ec0f0 (distance falloff, then the
   projectile impact 0x63aa70) splashes when the mover's SplashRadius [m+0x248] is not 0 (0x63aa7d: radius 0 = all damage
   to the hit object; else vt+0xa8 = 0x63ab70 splash, with c418's direct share). Each pellet already spreads, so a pellet
   (mover damage [m+0x228] = one of the recent pellet damages written by host_lbx) gets radius 0 at its impact (gen patch
   at the top of f_5ec0f0). Slugs keep the stock splash. MW4X64_LBXSPLASH=1 = pellets splash again. */
static float lbx_pv[16]; static int lbx_pvn;
static void lbx_note_pellet(float d) { for (int i = 0; i < lbx_pvn; i++) if (lbx_pv[i] == d) return; lbx_pv[lbx_pvn++ & 15] = d; if (lbx_pvn > 16) lbx_pvn = 16; }
void host_lbx_impact(uint32_t m) {
    static int keep = -1; if (keep < 0) { const char *e = getenv("MW4X64_LBXSPLASH"); keep = e && *e == '1'; }
    if (keep || m < 0x10000u || !lbx_pvn) return;
    float d = RF32(m + 0x228u), r = RF32(m + 0x248u);
    for (int i = 0; i < lbx_pvn; i++) if (lbx_pv[i] == d) {
        static int n; if (n < 8) { n++; fprintf(stderr, "[lbx] pellet impact: damage %.2f, splash radius %.1f -> 0 (direct hit only, c573)\n", d, r); }
        if (r != 0.0f) WF32(m + 0x248u, 0.0f);
        return;
    }
    static int ns; if (ns < 4) { ns++; fprintf(stderr, "[lbx] slug impact: damage %.2f, splash radius %.1f (stock)\n", d, r); }
}
int host_lbx(CPU *C) {
    uint32_t w = C->ecx;
    if (lbx_depth) {   /* one pellet: aim inside the cone, share of the damage */
        uint32_t ray = R32(w + 0x1d4u); lbx_ray = ray;
        if (ray >= 0x10000u) {
            float d[3] = { RF32(ray + 0xcu), RF32(ray + 0x10u), RF32(ray + 0x14u) };
            lbx_dir[0] = d[0]; lbx_dir[1] = d[1]; lbx_dir[2] = d[2];
            float L = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if (L > 1e-6f && lbx_tan > 0) {
                float n[3] = { d[0] / L, d[1] / L, d[2] / L }, a[3] = { 0, 1, 0 };
                if (fabsf(n[1]) > 0.9f) { a[0] = 1; a[1] = 0; }
                float u[3] = { n[1] * a[2] - n[2] * a[1], n[2] * a[0] - n[0] * a[2], n[0] * a[1] - n[1] * a[0] };
                float ul = sqrtf(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]); u[0] /= ul; u[1] /= ul; u[2] /= ul;
                float v[3] = { n[1] * u[2] - n[2] * u[1], n[2] * u[0] - n[0] * u[2], n[0] * u[1] - n[1] * u[0] };
                float r = sqrtf(lbx_rand()) * lbx_tan, ph = lbx_rand() * 6.2831853f, cu = r * cosf(ph), cv = r * sinf(ph);
                float o[3] = { n[0] + u[0] * cu + v[0] * cv, n[1] + u[1] * cu + v[1] * cv, n[2] + u[2] * cu + v[2] * cv };
                float ol = sqrtf(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]);
                WF32(ray + 0xcu, o[0] / ol * L); WF32(ray + 0x10u, o[1] / ol * L); WF32(ray + 0x14u, o[2] / ol * L);
            }
        }
        WF32(lbx_gm + 0x54u, lbx_dmg / (float)lbx_n); lbx_note_pellet(lbx_dmg / (float)lbx_n);
        return 0;
    }
    if (lbx_on < 0) lbx_init();
    if (!lbx_on || w < 0x10000u) return 0;
    uint32_t vt0 = R32(w); if (vt0 != lbx_fork_vt && vt0 != 0x768740u) return 0;   /* only the LBX class and its fork */
    uint32_t gm = lbx_model(C, w); if (!gm) return 0;
    uint32_t id = R32(gm + 0x2cu);
    if (vt0 == 0x768740u && lbx_is_id(id)) lbx_fork(C, w, gm, "first shot");
    int is = lbx_fork_vt && R32(w) == lbx_fork_vt;
    float dmg = RF32(gm + 0x54u);
    { static uint32_t seen[32]; static int ns; int k = 0; for (int i = 0; i < ns; i++) if (seen[i] == gm) k = 1;
      if (!k && ns < 32) { seen[ns++] = gm; fprintf(stderr, "[lbx] weapon model %08x id %u damage %.2f: %s\n", gm, id, dmg, is ? "cluster" : "not an LBX id - stock shot"); } }
    if (!is || !(dmg > 0) || dmg > 1000.0f || R32(w + 0x1d4u) < 0x10000u) return 0;
    {   /* c555: slug or cluster. The player picks with the LBX key (host_lbx_toggle); AI weapons fire slugs beyond
           MW4X64_LBXAISLUG metres (250) along the aim ray, clusters inside. c556: owner = [w+0x178] (subsystem owner
           getter 0x63d700, as the spawn uses for the launch speed); player = host_player_mech (c455). +0x17c was 0. */
        uint32_t own = R32(w + 0x178u); int player = own >= 0x10000u && own == host_player_mech;
        float dist = RF32(R32(w + 0x1d4u) + 0x18u); int slug = player ? !lbx_player_cluster : (dist > lbx_ai_slug);
        static int nd; if (nd < 16) { nd++; fprintf(stderr, "[lbx] shot by %s (owner %08x), aim %.0f m: %s\n", player ? "the player" : "AI", own, dist, slug ? "slug" : "cluster"); }
        if (slug) return 0; }
    int n = (int)lroundf(dmg / lbx_pellet); if (n < 3) n = 3; if (n > 24) n = 24;
    uint32_t a1 = R32(C->esp + 4u), a2 = R32(C->esp + 8u), ret = 0;
    CPU s = *C;
    lbx_depth = 1; lbx_gm = gm; lbx_dmg = dmg; lbx_n = n;
    for (int i = 0; i < n; i++) {
        *C = s; gpush(C, a2); gpush(C, a1); C->ecx = w; lbx_ray = 0;
        gicall(C, 0x9200ecu); ret = C->eax;
        if (lbx_ray >= 0x10000u) { WF32(lbx_ray + 0xcu, lbx_dir[0]); WF32(lbx_ray + 0x10u, lbx_dir[1]); WF32(lbx_ray + 0x14u, lbx_dir[2]); }
        WF32(gm + 0x54u, dmg);
    }
    lbx_depth = 0;
    { static int nl; if (nl < 10) { nl++; fprintf(stderr, "[lbx] cluster shot: weapon %08x id %u, %d pellets x %.2f damage\n", w, id, n, dmg / n); } }
    *C = s; C->eax = ret; C->esp = s.esp + 12u;   /* as the spawn's own "ret 8" */
    return 1;
}

/* c555: LBX ammo key (input.inc on a key press; MW4X64_LBXKEY = Windows key code, default 0xBF = the / key since c556) */
void host_lbx_toggle(void) {
    /* c558: one press switched twice in the c555 log (SLUG / CLUSTER pairs a few lines apart) - presses closer than
       300 ms to the last switch are ignored */
    { static uint64_t last; struct timespec t_; clock_gettime(CLOCK_MONOTONIC, &t_); uint64_t ms = (uint64_t)t_.tv_sec * 1000u + (uint64_t)t_.tv_nsec / 1000000u;
      if (last && ms - last < 300u) { fprintf(stderr, "[lbx] second switch %u ms after the last one ignored\n", (unsigned)(ms - last)); return; } last = ms; }
    lbx_player_cluster = !lbx_player_cluster;
    fprintf(stderr, "[lbx] player LBX ammo: %s\n", lbx_player_cluster ? "CLUSTER" : "SLUG");
}
int host_lbx_cluster(void) { return lbx_player_cluster; }
/* c585: HUD weapon list - the ammo count of the player's LB-X weapons gets "S " (slug) or "C " (cluster) in front.
   gen_patches.py c585 in the row renderer 0x684c80 after the ammo _itoa (0x6850a3, before the text is set; buf = the
   digits, row +0x40 = the weapon). LB-X = the cluster class fork or the stock LBX class with an LBX id (as host_lbx).
   MW4X64_LBXHUD=0 = off. */
void host_hud_ammo_prefix(CPU *C, uint32_t row, uint32_t buf) {
    static int on = -1; if (on < 0) { const char *e = getenv("MW4X64_LBXHUD"); on = !(e && *e == '0'); }
    if (!on || row < 0x10000u || buf < 0x10000u) return;
    if (lbx_on < 0) lbx_init();
    if (!lbx_on) return;
    uint32_t w = R32(row + 0x40u); if (w < 0x10000u) return;
    uint32_t vt = R32(w); if (vt != 0x768740u && (!lbx_fork_vt || vt != lbx_fork_vt)) return;
    if (vt == 0x768740u) { uint32_t gm = lbx_model(C, w); if (!gm || !lbx_is_id(R32(gm + 0x2cu))) return; }
    char *b = (char *)GP(buf); char t[24]; size_t n = strnlen(b, 16); if (n > 12) return;
    snprintf(t, sizeof t, "%c %.*s", lbx_player_cluster ? 'C' : 'S', (int)n, b); memcpy(b, t, strlen(t) + 1);
}

/* c558: default key changes in the EXE image (user). Codex's keybinds742 custom records (cmd, 0, modifiers, device 9 =
   keyboard, Windows key code, text id, group): MASC = record cmd 0x91 at 0x8f733c, key at 0x8f734c: Right Ctrl 0xA3 ->
   M 0x4D. Defaults only: a pilot that already has a MASC key keeps it until DEFAULT in the controls menu.
   MW4X64_MASCKEY = another Windows key code (0 = leave the EXE default). */
void host_image_patches(void) {
    const char *e = getenv("MW4X64_MASCKEY"); uint32_t k = e && *e ? (uint32_t)strtoul(e, NULL, 0) : 0x4Du;
    if (k && R32(0x8f733cu) == 0x91u && R32(0x8f7348u) == 9u && R32(0x8f734cu) == 0xA3u) {
        W32(0x8f734cu, k); fprintf(stderr, "[keys] MASC default key Right Ctrl -> %#x\n", k); }
    else fprintf(stderr, "[keys] MASC default key left as it is (%#x)\n", R32(0x8f734cu));
}

#include "evflags.inc"   /* c574: campaign event flags - log, test presets, mission variants */
#include "skirmish.inc"
#include "salvage.inc"   /* c579: battlefield salvage selection (needs evflags.inc) */
