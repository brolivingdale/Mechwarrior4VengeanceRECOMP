/* host-implemented ("virtual") DLLs: LoadLibrary returns a fake module handle, GetProcAddress returns a magic
   guest address in G_HOSTFN that call_guest routes to the host function (stdcall). */
#define G_HOSTFN 0x7ff80000u
struct hostfn { const char *dll, *name; imp_fn fn; };
DEF(d_DirectXSetupGetVersion) { if (ARG(0)) W32(ARG(0), 0x00040009); if (ARG(1)) W32(ARG(1), 0x00000384); RET_STD(2, 1); }
/* KERNEL32 profile (INI) functions the mod's patch code fetches with GetProcAddress (optionsx.ini, market.ini, ...) */
static int ini_find(const char *file, const char *sec, const char *key, char *out, int n) {   /* 1 if found */
    FILE *f = fopen(host_path(file), "r"); if (!f) return 0;
    char line[1024]; int in = 0, found = 0;
    while (fgets(line, sizeof line, f)) {
        char *s = line; while (*s == ' ' || *s == '\t') s++;
        char *e = s + strlen(s); while (e > s && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
        if (*s == '[') { char *c = strchr(s, ']'); if (c) *c = 0; in = !strcasecmp(s + 1, sec); continue; }
        if (!in || *s == ';' || *s == '#') continue;
        char *eq = strchr(s, '='); if (!eq) continue;
        char *ke = eq; while (ke > s && (ke[-1] == ' ' || ke[-1] == '\t')) ke--; *ke = 0;
        if (strcasecmp(s, key)) continue;
        char *val = eq + 1; while (*val == ' ' || *val == '\t') val++;
        snprintf(out, n, "%s", val); found = 1; break;
    }
    fclose(f); return found;
}
DEF(k_GetPrivateProfileIntA) { char b[256]; const char *sec = GSTR(ARG(0)), *key = GSTR(ARG(1)), *file = ARG(3) ? GSTR(ARG(3)) : "win.ini";
    int32_t v = (int32_t)ARG(2); int hit = ini_find(file, sec, key, b, sizeof b); if (hit) v = (int32_t)strtol(b, NULL, 10);
    { static int n; if (n++ < 400) fprintf(stderr, "[ini] Int %s [%s] %s = %d%s (from %08x)\n", file, sec, key, v, hit ? "" : " (default)", R32(C->esp)); }
    RET_STD(4, (uint32_t)v); }
DEF(k_GetPrivateProfileStringA) { uint32_t out = ARG(3), n = ARG(4); char b[1024]; const char *file = ARG(5) ? GSTR(ARG(5)) : "win.ini";
    if (!n) RET_STD(6, 0);
    const char *v = (ARG(0) && ARG(1) && ini_find(file, GSTR(ARG(0)), GSTR(ARG(1)), b, sizeof b)) ? b : (ARG(2) ? GSTR(ARG(2)) : "");
    { static int n; if (n++ < 200) fprintf(stderr, "[ini] Str %s [%s] %s = \"%.60s\" (from %08x)\n", file, ARG(0) ? GSTR(ARG(0)) : "(null)", ARG(1) ? GSTR(ARG(1)) : "(null)", v, R32(C->esp)); }
    uint32_t len = (uint32_t)strlen(v); if (len > n - 1) len = n - 1; memcpy(GP(out), v, len); W8(out + len, 0); RET_STD(6, len); }
DEF(k_GetPrivateProfileSectionA) { uint32_t out = ARG(1), n = ARG(2); const char *sec = GSTR(ARG(0)), *file = GSTR(ARG(3));
    uint32_t pos = 0; if (n < 2) RET_STD(4, 0);
    FILE *f = fopen(host_path(file), "r"); char line[1024]; int in = 0;
    if (f) { while (fgets(line, sizeof line, f)) {
        char *s = line; while (*s == ' ' || *s == '\t') s++;
        char *e = s + strlen(s); while (e > s && (e[-1] == '\n' || e[-1] == '\r')) *--e = 0;
        if (*s == '[') { char *c = strchr(s, ']'); if (c) *c = 0; in = !strcasecmp(s + 1, sec); continue; }
        if (!in || !*s || *s == ';') continue;
        uint32_t l = (uint32_t)strlen(s); if (pos + l + 2 > n) break; memcpy(GP(out + pos), s, l + 1); pos += l + 1; }
        fclose(f); }
    W8(out + pos, 0); RET_STD(4, pos); }
DEF(k_WritePrivateProfileStringA) {
#ifdef _WIN32
    extern int host_write_profile(const char *, const char *, const char *, const char *);
    const char *sec = ARG(0) ? GSTR(ARG(0)) : NULL;
    const char *key = ARG(1) ? GSTR(ARG(1)) : NULL;
    const char *val = ARG(2) ? GSTR(ARG(2)) : NULL;
    const char *file = ARG(3) ? GSTR(ARG(3)) : "win.ini";
    int ok = host_write_profile(sec, key, val, host_path(file));
    if (sec && key && !strcasecmp(sec, "graphics options"))
        fprintf(stderr, "[ini] Write %s [%s] %s = %.60s: %s (from %08x)\n", file, sec, key,
                val ? val : "(delete)", ok ? "saved" : "failed", R32(C->esp));
    RET_STD(4, ok);
#else
    RET_STD(4, 0);
#endif
}
#include "dx.inc"
static const struct hostfn HOSTFNS[] = {
    {"dsetup.dll", "DirectXSetupGetVersion", d_DirectXSetupGetVersion},
    {"KERNEL32.dll", "GetPrivateProfileIntA", k_GetPrivateProfileIntA}, {"KERNEL32.dll", "GetPrivateProfileStringA", k_GetPrivateProfileStringA},
    {"KERNEL32.dll", "GetPrivateProfileSectionA", k_GetPrivateProfileSectionA}, {"KERNEL32.dll", "WritePrivateProfileStringA", k_WritePrivateProfileStringA},
    DX_HOSTFNS
    {0, 0, 0}};
static const char *VDLLS[] = {"dsetup.dll", "ddraw.dll", "dinput.dll", "dsound.dll", "dplayx.dll", "d3dim.dll", "blade.dll", "bladed.dll", "ijl10.dll", "wsock32.dll", "amstream.dll", "quartz.dll", "msadp32.acm", "dplay.dll", "imm32.dll", "ebueula.dll", 0};
#define HMOD_VDLL 0x7f000000u
static uint32_t vdll_handle(const char *g) {
    const char *b = g; for (const char *p = g; *p; p++) if (*p == '\\' || *p == '/') b = p + 1;
    for (int i = 0; VDLLS[i]; i++) if (!strcasecmp(b, VDLLS[i])) return HMOD_VDLL + 0x10000 * i;
    return 0;
}
int host_fn_call(CPU *C, uint32_t t) {
    if (t < G_HOSTFN || t >= G_HOSTFN + 0x10000) return 0;
    uint32_t i = (t - G_HOSTFN) / 16;
    if (t >= G_HOSTFN + 0x8000) { extern const char *unk_name(uint32_t); host_stop("called unimplemented export %s (ret %08x)", unk_name((t - G_HOSTFN - 0x8000) / 16), R32(C->esp)); }
    if (trace_imports) fprintf(stderr, "[vdll] %s!%s ret=%08x\n", HOSTFNS[i].dll, HOSTFNS[i].name, R32(C->esp));
    HOSTFNS[i].fn(C); return 1;
}
