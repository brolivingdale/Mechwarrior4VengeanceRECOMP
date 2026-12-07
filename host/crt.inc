/* MSVCRT imports (included by imports.c). cdecl unless noted. Strings live in guest memory, which is
   contiguous host memory, so host string functions work on GP(p); returned pointers go back through H2G. */

static FPT fpop(CPU *C) { FPT v = C->fp[C->top & 7]; C->top = (C->top + 1) & 7; return v; }
static void fpush(CPU *C, FPT v) { C->top = (C->top - 1) & 7; C->fp[C->top] = v; }
static __attribute__((unused)) FPT fst0(CPU *C) { return C->fp[C->top & 7]; }
static double argd(CPU *C, int n) { double d; memcpy(&d, GP(C->esp + 4 + 4 * n), 8); return d; }
#define S(n) GSTR(ARG(n))
#define PRET(p) RET_C((p) ? H2G(p) : 0)

/* --- startup --- */
static uint32_t v_fmode, v_commode, v_acmdln_ptr, v_adjust_fdiv, v_pgmptr, v_argv, v_env;
static int crt_data_import(const char *name, uint32_t *val) {
    if (!v_fmode) {
        v_fmode = rtdata_alloc(4); v_commode = rtdata_alloc(4); v_adjust_fdiv = rtdata_alloc(4);
        v_acmdln_ptr = rtdata_alloc(4); W32(v_acmdln_ptr, rtdata_str("MW4x64.exe"));
        v_pgmptr = rtdata_alloc(4); W32(v_pgmptr, rtdata_str("C:\\MW4\\mw4x\\MW4x64.exe"));
        v_argv = rtdata_alloc(8); W32(v_argv, R32(v_pgmptr)); v_env = rtdata_alloc(4);
    }
    if (!strcmp(name, "_acmdln")) { *val = v_acmdln_ptr; return 1; }
    if (!strcmp(name, "_adjust_fdiv")) { *val = v_adjust_fdiv; return 1; }
    return 0;
}
DEF(c___set_app_type) { RET_C(0); }
DEF(c___p__fmode) { RET_C(v_fmode); }
DEF(c___p__commode) { RET_C(v_commode); }
DEF(c___p__pgmptr) { RET_C(v_pgmptr); }
DEF(c___setusermatherr) { RET_C(0); }
DEF(c___getmainargs) { W32(ARG(0), 1); W32(ARG(1), v_argv); W32(ARG(2), v_env); RET_C(0); }
DEF(c__initterm) { uint32_t a = ARG(0), e = ARG(1); for (; a < e; a += 4) { uint32_t f = R32(a); if (f) { uint32_t sp = C->esp; guest_call(C, f); C->esp = sp; } } RET_C(0); }
DEF(c__onexit) { RET_C(ARG(0)); }
DEF(c___dllonexit) { RET_C(ARG(0)); }
DEF(c__XcptFilter) { RET_C(0); }
DEF(c__except_handler3) { host_stop("SEH dispatch reached _except_handler3 (exceptions not implemented yet)"); }
DEF(c_exit) { extern void host_quit(int); fprintf(stderr, "[host] exit(%d)\n", ARG(0)); host_quit((int)ARG(0)); }
DEF(c__exit) { extern void host_quit(int); fprintf(stderr, "[host] _exit(%d)\n", ARG(0)); host_quit((int)ARG(0)); }
DEF(c__purecall) { host_stop("pure virtual call"); }
DEF(c_set_terminate) { RET_C(0); }
DEF(c_type_info_dtor) { RET_STD(0, 0); }          /* thiscall, no args */
/* setjmp/longjmp: the lifter turns each call to _setjmp3 into host_setjmp_arm + setjmp (the C library's, which unwinds properly on Win64) inside the calling
   lifted function, so the C frame that must be resumed owns the host jump buffer. longjmp restores the guest
   registers saved in the guest jmp_buf (MSVC layout: ebp ebx edi esi esp eip ...) and jumps to that buffer. */
typedef struct { uint32_t gbuf, gesp, teb_seh, top; int used; jmp_buf hb; } HostJmp;
static __thread HostJmp hjmp[16];
jmp_buf *host_setjmp_arm(CPU *C) {
    uint32_t gbuf = R32(C->esp + 4), slot = 16;
    for (uint32_t k = 0; k < 16; k++) if (hjmp[k].used && hjmp[k].gbuf == gbuf) { slot = k; break; }
    if (slot == 16) for (uint32_t k = 0; k < 16; k++) if (!hjmp[k].used || hjmp[k].gesp <= C->esp) { slot = k; break; }   /* free, or its frame is gone */
    if (slot == 16) slot = 15;
    HostJmp *h = &hjmp[slot];
    h->used = 1; h->gbuf = gbuf; h->gesp = C->esp + 4; h->teb_seh = R32(g_teb); h->top = C->top;
    W32(gbuf + 0, C->ebp); W32(gbuf + 4, C->ebx); W32(gbuf + 8, C->edi); W32(gbuf + 12, C->esi);
    W32(gbuf + 16, C->esp + 4); W32(gbuf + 20, R32(C->esp)); W32(gbuf + 24, h->teb_seh); W32(gbuf + 32, 0x56433230u);
    { static int n; if (n++ < 4) fprintf(stderr, "[host] setjmp(%08x) armed at %08x\n", gbuf, R32(C->esp)); }
    return &h->hb;
}
void host_setjmp_done(CPU *C) { C->esp += 4; C->eax = 0; }   /* normal return from setjmp: pop the return address, result 0 */
DEF(c__setjmp3) { fprintf(stderr, "[host] _setjmp3 reached without a lifted call site (longjmp to it will stop)\n"); RET_C(0); }
DEF(c_longjmp) {
    uint32_t gbuf = ARG(0), val = ARG(1);
    if (gbuf == 0x825f58u && R32(0x825f98u)) {   /* the mission-script compiler's error exit: show its message */
        uint32_t e = R32(0x825f98u); char m[256], f[256]; int k;
        for (k = 0; k < 255 && R8(e + k); k++) m[k] = (char)R8(e + k); m[k] = 0;
        for (k = 0; k < 255 && R8(e + 0xff + k); k++) f[k] = (char)R8(e + 0xff + k); f[k] = 0;
        fprintf(stderr, "[host] script compiler error: \"%s\" in \"%s\" line %d (code %d)\n", m, f, (int)R32(e + 0x200), (int)R32(e + 0x204));
    }
    for (int k = 0; k < 16; k++) {
        HostJmp *h = &hjmp[k];
        if (!h->used || h->gbuf != gbuf) continue;
        if (C->esp >= h->gesp) host_stop("longjmp(%08x): the setjmp frame has already returned", gbuf);
        fprintf(stderr, "[host] longjmp(%08x, %d) -> %08x\n", gbuf, val, R32(gbuf + 20));
        C->ebp = R32(gbuf + 0); C->ebx = R32(gbuf + 4); C->edi = R32(gbuf + 8); C->esi = R32(gbuf + 12);
        C->esp = R32(gbuf + 16); C->eax = val ? val : 1; C->top = h->top;
        W32(g_teb, h->teb_seh);
        longjmp(h->hb, 1);
    }
    host_stop("longjmp(%08x): no matching setjmp", gbuf);
}

/* --- x87 control word through MSVC _controlfp masks --- */
static uint32_t cw_to_abstract(uint32_t cw) {
    uint32_t a = 0;
    if (cw & 1) a |= 0x10; if (cw & 2) a |= 0x80000; if (cw & 4) a |= 8; if (cw & 8) a |= 4; if (cw & 16) a |= 2; if (cw & 32) a |= 1;
    switch ((cw >> 8) & 3) { case 0: a |= 0x20000; break; case 2: a |= 0x10000; break; default: break; }
    a |= ((cw >> 10) & 3) << 8;
    return a;
}
static uint32_t abstract_to_cw(uint32_t a, uint32_t cw) {
    cw &= ~0x0f3fu;
    if (a & 0x10) cw |= 1; if (a & 0x80000) cw |= 2; if (a & 8) cw |= 4; if (a & 4) cw |= 8; if (a & 2) cw |= 16; if (a & 1) cw |= 32;
    uint32_t pc = a & 0x30000; cw |= (pc == 0x20000 ? 0 : pc == 0x10000 ? 2 : 3) << 8;
    cw |= ((a >> 8) & 3) << 10;
    return cw;
}
DEF(c__controlfp) { uint32_t nw = ARG(0), mask = ARG(1) & 0x0008031fu & ~0u, cw = FGETCW();
    mask = ARG(1);
    uint32_t cur = cw_to_abstract(cw);
    if (mask) { cur = (cur & ~mask) | (nw & mask); FSETCW(abstract_to_cw(cur, cw)); }
    RET_C(cw_to_abstract(FGETCW())); }

/* --- memory --- */
DEF(c_malloc) { RET_C(gheap_alloc(ARG(0))); }
DEF(c_calloc) { RET_C(gheap_alloc(ARG(0) * ARG(1))); }
DEF(c_free) { gheap_free(ARG(0)); RET_C(0); }
DEF(c_realloc) { uint32_t p = ARG(0), n = ARG(1);
    if (!p) RET_C(gheap_alloc(n)); if (!n) { gheap_free(p); RET_C(0); }
    uint32_t old = gheap_size(p); if (old >= n) RET_C(p);
    uint32_t q = gheap_alloc(n); memcpy(GP(q), GP(p), old); gheap_free(p); RET_C(q); }
DEF(c_memmove) { memmove(GP(ARG(0)), GP(ARG(1)), ARG(2)); RET_C(ARG(0)); }
DEF(c__strdup) { uint32_t s = ARG(0); if (!s) RET_C(0); uint32_t d = gheap_alloc((uint32_t)strlen(GSTR(s)) + 1); strcpy(GSTR(d), GSTR(s)); RET_C(d); }

/* --- strings --- */
DEF(c_strchr) { PRET(strchr(S(0), (int)ARG(1))); }
DEF(c_strrchr) { PRET(strrchr(S(0), (int)ARG(1))); }
DEF(c_strstr) { PRET(strstr(S(0), S(1))); }
DEF(c_strpbrk) { PRET(strpbrk(S(0), S(1))); }
DEF(c_strcspn) { RET_C(strcspn(S(0), S(1))); }
DEF(c_strspn) { RET_C(strspn(S(0), S(1))); }
DEF(c_strncpy) { strncpy(S(0), S(1), ARG(2)); RET_C(ARG(0)); }
DEF(c_strncat) { strncat(S(0), S(1), ARG(2)); RET_C(ARG(0)); }
DEF(c_strncmp) { RET_C((uint32_t)strncmp(S(0), S(1), ARG(2))); }
DEF(c__stricmp) { RET_C((uint32_t)strcasecmp(S(0), S(1))); }
DEF(c__strnicmp) { RET_C((uint32_t)strncasecmp(S(0), S(1), ARG(2))); }
DEF(c__strupr) { for (char *s = S(0); *s; s++) *s = toupper((unsigned char)*s); RET_C(ARG(0)); }
DEF(c__strlwr) { for (char *s = S(0); *s; s++) *s = tolower((unsigned char)*s); RET_C(ARG(0)); }
DEF(c__strrev) { char *s = S(0); size_t n = strlen(s); for (size_t i = 0; i < n / 2; i++) { char t = s[i]; s[i] = s[n - 1 - i]; s[n - 1 - i] = t; } RET_C(ARG(0)); }
static char *tok_state;
DEF(c_strtok) { PRET(strtok_r(ARG(0) ? S(0) : NULL, S(1), &tok_state)); }
DEF(c_wcslen) { uint32_t p = ARG(0), n = 0; while (R16(p + 2 * n)) n++; RET_C(n); }
DEF(c_wcscpy) { uint32_t d = ARG(0), s = ARG(1), k = 0; do { W16(d + 2 * k, R16(s + 2 * k)); } while (R16(s + 2 * k++)); RET_C(d); }
DEF(c_wctomb) { if (ARG(0)) W8(ARG(0), ARG(1) & 0xff); RET_C(1); }
DEF(c_atoi) { RET_C((uint32_t)atoi(S(0))); }
DEF(c__atoi64) { long long v = atoll(S(0)); C->edx = (uint32_t)((uint64_t)v >> 32); RET_C((uint32_t)v); }
DEF(c_strtol) { char *e; long v = strtol(S(0), ARG(1) ? &e : NULL, (int)ARG(2)); if (ARG(1)) W32(ARG(1), H2G(e)); RET_C((uint32_t)v); }
DEF(c_strtoul) { char *e; unsigned long v = strtoul(S(0), ARG(1) ? &e : NULL, (int)ARG(2)); if (ARG(1)) W32(ARG(1), H2G(e)); RET_C((uint32_t)v); }
DEF(c__itoa) { int v = (int)ARG(0); int r = (int)ARG(2); char t[40]; if (r == 10) snprintf(t, 40, "%d", v); else if (r == 16) snprintf(t, 40, "%x", (unsigned)v);
    else { unsigned u = (unsigned)v; char b[40]; int i = 39; b[i] = 0; do { b[--i] = "0123456789abcdefghijklmnopqrstuvwxyz"[u % r]; u /= r; } while (u); strcpy(t, b + i); }
    strcpy(S(1), t); RET_C(ARG(1)); }
DEF(c_tolower) { RET_C(tolower((int)ARG(0))); }
DEF(c_toupper) { RET_C(toupper((int)ARG(0))); }
DEF(c_isspace) { RET_C(isspace((int)ARG(0)) ? 8 : 0); }
DEF(c_isdigit) { RET_C(isdigit((int)ARG(0)) ? 4 : 0); }
DEF(c_isalnum) { RET_C(isalnum((int)ARG(0)) ? 0x107 : 0); }
DEF(c_isleadbyte) { RET_C(0); }
/* _mbs*: single-byte code page */
DEF(c__mbscmp) { RET_C((uint32_t)strcmp(S(0), S(1))); }
DEF(c__mbsicmp) { RET_C((uint32_t)strcasecmp(S(0), S(1))); }
DEF(c__mbsnicmp) { RET_C((uint32_t)strncasecmp(S(0), S(1), ARG(2))); }
DEF(c__strcmpi) { RET_C((uint32_t)strcasecmp(S(0), S(1))); }
DEF(c__mbsstr) { PRET(strstr(S(0), S(1))); }
DEF(c__mbschr) { PRET(strchr(S(0), (int)ARG(1))); }
DEF(c__mbsrchr) { PRET(strrchr(S(0), (int)ARG(1))); }
DEF(c__mbslwr) { for (char *s = S(0); *s; s++) *s = tolower((unsigned char)*s); RET_C(ARG(0)); }
DEF(c__mbsinc) { RET_C(ARG(0) + 1); }
DEF(c__mbsninc) { uint32_t p = ARG(0), n = ARG(1); while (n-- && R8(p)) p++; RET_C(p); }
DEF(c__mbsnextc) { RET_C(R8(ARG(0))); }
DEF(c__mbstrlen) { RET_C(strlen(S(0))); }
DEF(c__mbscpy) { strcpy(S(0), S(1)); RET_C(ARG(0)); }
DEF(c__splitpath) { const char *p = S(0); const char *drv = (p[0] && p[1] == ':') ? p + 2 : p;
    const char *sl = NULL; for (const char *q = drv; *q; q++) if (*q == '\\' || *q == '/') sl = q;
    const char *fn = sl ? sl + 1 : drv; const char *dot = strrchr(fn, '.');
    if (ARG(1)) { if (drv != p) { W8(ARG(1), p[0]); W8(ARG(1) + 1, ':'); W8(ARG(1) + 2, 0); } else W8(ARG(1), 0); }
    if (ARG(2)) { size_t n = sl ? (size_t)(sl + 1 - drv) : 0; memcpy(S(2), drv, n); W8(ARG(2) + n, 0); }
    if (ARG(3)) { size_t n = dot ? (size_t)(dot - fn) : strlen(fn); memcpy(S(3), fn, n); W8(ARG(3) + n, 0); }
    if (ARG(4)) { strcpy(S(4), dot ? dot : ""); }
    RET_C(0); }

/* --- formatting --- */
int guest_printf(char *out, size_t cap, uint32_t fmt, uint32_t ap) {
    const char *f = GSTR(fmt); size_t o = 0;
    while (*f && o + 1 < cap) {
        if (*f != '%') { out[o++] = *f++; continue; }
        char spec[32]; int k = 0; spec[k++] = *f++;
        if (*f == '%') { out[o++] = '%'; f++; continue; }
        while (*f && strchr("-+ #0", *f) && k < 20) spec[k++] = *f++;
        if (*f == '*') { k += snprintf(spec + k, 12, "%d", (int)R32(ap)); ap += 4; f++; } else while (isdigit((unsigned char)*f) && k < 24) spec[k++] = *f++;
        if (*f == '.') { spec[k++] = *f++; if (*f == '*') { k += snprintf(spec + k, 12, "%d", (int)R32(ap)); ap += 4; f++; } else while (isdigit((unsigned char)*f) && k < 28) spec[k++] = *f++; }
        int lng = 0, i64 = 0;
        while (*f == 'l' || *f == 'h' || *f == 'L') { if (*f == 'l') lng++; f++; }
        if (f[0] == 'I' && f[1] == '6' && f[2] == '4') { i64 = 1; f += 3; }
        char c = *f++; spec[k++] = c; spec[k] = 0;
        char t[512]; int n = 0;
        switch (c) {
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': case 'c':
            if (i64) { uint64_t v = R64(ap); ap += 8; spec[k - 1] = 0; char s2[40]; snprintf(s2, 40, "%sll%c", spec, c); n = snprintf(t, sizeof t, s2, v); }
            else { uint32_t v = R32(ap); ap += 4; n = (c == 'd' || c == 'i') ? snprintf(t, sizeof t, spec, (int)v) : snprintf(t, sizeof t, spec, v); }
            break;
        case 'f': case 'e': case 'E': case 'g': case 'G': { double d; memcpy(&d, GP(ap), 8); ap += 8; n = snprintf(t, sizeof t, spec, d); break; }
        case 's': { uint32_t p = R32(ap); ap += 4; n = snprintf(t, sizeof t, spec, p ? GSTR(p) : "(null)"); break; }
        case 'p': { uint32_t p = R32(ap); ap += 4; n = snprintf(t, sizeof t, "%08X", p); break; }
        default: n = snprintf(t, sizeof t, "%s", spec); break;
        }
        (void)lng;
        for (int i = 0; i < n && o + 1 < cap && i < (int)sizeof t - 1; i++) out[o++] = t[i];
    }
    out[o] = 0; return (int)o;
}
DEF(c_sprintf) { char t[8192]; int n = guest_printf(t, sizeof t, ARG(1), C->esp + 12); memcpy(S(0), t, n + 1); RET_C(n); }
DEF(c_vsprintf) { char t[8192]; int n = guest_printf(t, sizeof t, ARG(1), ARG(2)); memcpy(S(0), t, n + 1); RET_C(n); }
DEF(c__snprintf) { char t[8192]; int n = guest_printf(t, sizeof t, ARG(2), C->esp + 16); uint32_t cap = ARG(1);
    if ((uint32_t)n >= cap) { memcpy(S(0), t, cap); RET_C(0xffffffffu); } memcpy(S(0), t, n + 1); RET_C(n); }
DEF(c__vsnprintf) { char t[8192]; int n = guest_printf(t, sizeof t, ARG(2), ARG(3)); uint32_t cap = ARG(1);
    if ((uint32_t)n >= cap) { memcpy(S(0), t, cap); RET_C(0xffffffffu); } memcpy(S(0), t, n + 1); RET_C(n); }
DEF(c_printf) { char t[8192]; int n = guest_printf(t, sizeof t, ARG(0), C->esp + 8); fputs(t, stdout); RET_C(n); }
DEF(c_puts) { puts(S(0)); RET_C(0); }
DEF(c_sscanf) {   /* subset: %d %i %u %x %f %lf %g %s %c, literal text, whitespace */
    const char *s = S(0), *f = S(1); uint32_t ap = C->esp + 12; int cnt = 0;
    while (*f) {
        if (isspace((unsigned char)*f)) { while (isspace((unsigned char)*s)) s++; f++; continue; }
        if (*f != '%') { if (*s != *f) break; s++; f++; continue; }
        f++; int sup = 0, lng = 0, width = 0; if (*f == '*') { sup = 1; f++; }
        while (isdigit((unsigned char)*f)) width = width * 10 + (*f++ - '0');
        while (*f == 'l' || *f == 'h') { if (*f == 'l') lng = 1; f++; }
        char c = *f++; char *e;
        if (c != 'c') while (isspace((unsigned char)*s)) s++;
        if (!*s) break;
        if (c == 'd' || c == 'i' || c == 'u' || c == 'x') { long v = strtol(s, &e, c == 'x' ? 16 : c == 'i' ? 0 : 10); if (e == s) break; s = e; if (!sup) { W32(R32(ap), (uint32_t)v); ap += 4; cnt++; } }
        else if (c == 'f' || c == 'g' || c == 'e') { double v = strtod(s, &e); if (e == s) break; s = e; if (!sup) { if (lng) { memcpy(GP(R32(ap)), &v, 8); } else { float fv = (float)v; memcpy(GP(R32(ap)), &fv, 4); } ap += 4; cnt++; } }
        else if (c == 's') { char *d = sup ? NULL : GSTR(R32(ap)); int n = 0; while (*s && !isspace((unsigned char)*s) && (!width || n < width)) { if (d) d[n] = *s; n++; s++; } if (d) { d[n] = 0; ap += 4; cnt++; } }
        else if (c == 'c') { if (!sup) { W8(R32(ap), *s); ap += 4; cnt++; } s++; }
        else break;
    }
    RET_C(cnt); }

/* --- stdio --- */
static FILE *gfiles[64];
DEF(c_fopen) { const char *h = host_path(S(0)); FILE *f = fopen(h, S(1));
    if (trace_imports) fprintf(stderr, "[host] fopen(%s,%s) %s\n", S(0), S(1), f ? "ok" : "failed");
    if (!f) RET_C(0); for (int i = 1; i < 64; i++) if (!gfiles[i]) { gfiles[i] = f; uint32_t g = rtdata_alloc(32); W32(g, i); W32(g + 4, 0x46494c45); RET_C(g); } RET_C(0); }
static FILE *gf(uint32_t g) { return (g && R32(g + 4) == 0x46494c45) ? gfiles[R32(g) & 63] : NULL; }
DEF(c_fclose) { FILE *f = gf(ARG(0)); if (f) { fclose(f); gfiles[R32(ARG(0)) & 63] = 0; } RET_C(0); }
DEF(c_fprintf) { char t[8192]; int n = guest_printf(t, sizeof t, ARG(1), C->esp + 12); FILE *f = gf(ARG(0)); if (f) fputs(t, f); RET_C(n); }

/* --- time / random --- */
DEF(c_time) { uint32_t t = (uint32_t)time(0); if (ARG(0)) W32(ARG(0), t); RET_C(t); }
static uint32_t g_tm;
DEF(c_localtime) { time_t t = (time_t)R32(ARG(0)); struct tm *m = localtime(&t); if (!g_tm) g_tm = rtdata_alloc(36);
    int v[9] = {m->tm_sec, m->tm_min, m->tm_hour, m->tm_mday, m->tm_mon, m->tm_year, m->tm_wday, m->tm_yday, m->tm_isdst};
    for (int i = 0; i < 9; i++) W32(g_tm + 4 * i, (uint32_t)v[i]); RET_C(g_tm); }
static uint32_t g_asc;
DEF(c_asctime) { if (!g_asc) g_asc = rtdata_alloc(32); struct tm m; memset(&m, 0, sizeof m); uint32_t p = ARG(0);
    m.tm_sec = R32(p); m.tm_min = R32(p + 4); m.tm_hour = R32(p + 8); m.tm_mday = R32(p + 12); m.tm_mon = R32(p + 16); m.tm_year = R32(p + 20); m.tm_wday = R32(p + 24);
    char b[64]; asctime_r(&m, b); strncpy(GSTR(g_asc), b, 31); RET_C(g_asc); }
static uint32_t rnd_state = 1;      /* MSVCRT rand: LCG 214013/2531011, 15 bits */
DEF(c_srand) { rnd_state = ARG(0); RET_C(0); }
DEF(c_rand) { rnd_state = rnd_state * 214013u + 2531011u; RET_C((rnd_state >> 16) & 0x7fff); }
DEF(c_setlocale) { static uint32_t c; if (!c) c = rtdata_str("C"); RET_C(c); }

/* --- sorting: comparator is guest code --- */
static CPU *qs_C; static uint32_t qs_cmp;
static int qs_call(uint32_t a, uint32_t b) { CPU *C = qs_C; uint32_t sp = C->esp; C->esp -= 8; W32(C->esp, a); W32(C->esp + 4, b);
    guest_call(C, qs_cmp); C->esp = sp; return (int32_t)C->eax; }
DEF(c_qsort) { uint32_t base = ARG(0), n = ARG(1), w = ARG(2); qs_C = C; qs_cmp = ARG(3);
    uint8_t *tmp = malloc(w);                  /* insertion sort: stable enough, comparator count is small */
    for (uint32_t i = 1; i < n; i++) {
        memcpy(tmp, GP(base + i * w), w); uint32_t j = i;
        uint32_t tg = rtdata_alloc(w); memcpy(GP(tg), tmp, w);
        while (j > 0 && qs_call(base + (j - 1) * w, tg) > 0) { memcpy(GP(base + j * w), GP(base + (j - 1) * w), w); j--; }
        memcpy(GP(base + j * w), tmp, w);
    }
    free(tmp); RET_C(0); }

/* --- x87-convention math helpers --- */
DEF(c__ftol) { FPT v = fpop(C); int64_t r = (int64_t)v; C->eax = (uint32_t)r; C->edx = (uint32_t)((uint64_t)r >> 32); C->esp += 4; }
DEF(c__CIpow) { long double y = fpop(C), x = fpop(C); fpush(C, powl(x, y)); C->esp += 4; }
DEF(c__CIfmod) { long double y = fpop(C), x = fpop(C); fpush(C, fmodl(x, y)); C->esp += 4; }
DEF(c__CIacos) { long double x = fpop(C); fpush(C, acosl(x)); C->esp += 4; }
DEF(c_ceil) { fpush(C, ceil(argd(C, 0))); C->esp += 4; }
DEF(c_floor) { fpush(C, floor(argd(C, 0))); C->esp += 4; }
DEF(c_atof) { fpush(C, atof(S(0))); C->esp += 4; }


#define CRT_TABLE \
    {"__set_app_type", c___set_app_type}, {"__p__fmode", c___p__fmode}, {"__p__commode", c___p__commode}, {"__p__pgmptr", c___p__pgmptr}, \
    {"__setusermatherr", c___setusermatherr}, {"__getmainargs", c___getmainargs}, {"_initterm", c__initterm}, {"_onexit", c__onexit}, \
    {"__dllonexit", c___dllonexit}, {"_XcptFilter", c__XcptFilter}, {"_except_handler3", c__except_handler3}, {"exit", c_exit}, {"_exit", c__exit}, \
    {"_purecall", c__purecall}, {"?set_terminate@@YAP6AXXZP6AXXZ@Z", c_set_terminate}, {"??1type_info@@UAE@XZ", c_type_info_dtor}, \
    {"_setjmp3", c__setjmp3}, {"longjmp", c_longjmp}, {"_beginthreadex", c__beginthreadex}, {"_endthreadex", c__endthreadex}, \
    {"_controlfp", c__controlfp}, {"malloc", c_malloc}, {"calloc", c_calloc}, {"free", c_free}, {"realloc", c_realloc}, {"memmove", c_memmove}, \
    {"_strdup", c__strdup}, {"strchr", c_strchr}, {"strrchr", c_strrchr}, {"strstr", c_strstr}, {"strpbrk", c_strpbrk}, {"strcspn", c_strcspn}, \
    {"strspn", c_strspn}, {"strncpy", c_strncpy}, {"strncat", c_strncat}, {"strncmp", c_strncmp}, {"_stricmp", c__stricmp}, {"_strnicmp", c__strnicmp}, \
    {"_strupr", c__strupr}, {"_strlwr", c__strlwr}, {"_strrev", c__strrev}, {"strtok", c_strtok}, {"wcslen", c_wcslen}, {"wcscpy", c_wcscpy}, \
    {"wctomb", c_wctomb}, {"atoi", c_atoi}, {"_atoi64", c__atoi64}, {"strtol", c_strtol}, {"strtoul", c_strtoul}, {"_itoa", c__itoa}, \
    {"tolower", c_tolower}, {"toupper", c_toupper}, {"isspace", c_isspace}, {"isdigit", c_isdigit}, {"isalnum", c_isalnum}, {"isleadbyte", c_isleadbyte}, \
    {"_mbscmp", c__mbscmp}, {"_mbsicmp", c__mbsicmp}, {"_mbsnicmp", c__mbsnicmp}, {"_strcmpi", c__strcmpi}, {"_mbsstr", c__mbsstr}, \
    {"_mbschr", c__mbschr}, {"_mbsrchr", c__mbsrchr}, {"_mbslwr", c__mbslwr}, {"_mbsinc", c__mbsinc}, {"_mbsninc", c__mbsninc}, \
    {"_mbsnextc", c__mbsnextc}, {"_mbstrlen", c__mbstrlen}, {"_mbscpy", c__mbscpy}, {"_splitpath", c__splitpath}, {"sprintf", c_sprintf}, \
    {"vsprintf", c_vsprintf}, {"_snprintf", c__snprintf}, {"_vsnprintf", c__vsnprintf}, {"printf", c_printf}, {"puts", c_puts}, {"sscanf", c_sscanf}, \
    {"fopen", c_fopen}, {"fclose", c_fclose}, {"fprintf", c_fprintf}, {"time", c_time}, {"localtime", c_localtime}, {"asctime", c_asctime}, \
    {"srand", c_srand}, {"rand", c_rand}, {"setlocale", c_setlocale}, {"qsort", c_qsort}, {"_ftol", c__ftol}, {"_CIpow", c__CIpow}, \
    {"_CIfmod", c__CIfmod}, {"_CIacos", c__CIacos}, {"ceil", c_ceil}, {"floor", c_floor}, {"atof", c_atof},
