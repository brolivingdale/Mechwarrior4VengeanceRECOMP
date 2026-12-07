/* resource DLLs (Language.dll, MissionLangx.dll, ScriptStringsx.dll) mapped into guest memory, and PE resource lookup
   for them and for the EXE. These DLLs export nothing; their code (CRT DllMain) is never run. */
struct gmod { uint32_t base, size, rsrc; char name[128]; };
static struct gmod mods[16]; static int nmods;
static uint32_t dll_next = 0x08000000u;

static struct gmod *mod_of(uint32_t h) {
    if (h == 0 || h == HMOD_EXE) { static struct gmod exe; if (!exe.base) { exe.base = HMOD_EXE; exe.rsrc = HMOD_EXE + R32(HMOD_EXE + R32(HMOD_EXE + 0x3c) + 0x88); } return &exe; }
    for (int i = 0; i < nmods; i++) if (mods[i].base == h) return &mods[i];
    return NULL;
}
static uint32_t load_dll(const char *gname) {
    const char *base = gname; for (const char *p = gname; *p; p++) if (*p == '\\' || *p == '/') base = p + 1;
    for (int i = 0; i < nmods; i++) if (!strcasecmp(mods[i].name, base)) return mods[i].base;
    FILE *f = fopen(host_path(gname), "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc(n); if (fread(b, 1, n, f) != (size_t)n) { fclose(f); free(b); return 0; } fclose(f);
    uint32_t pe = *(uint32_t *)(b + 0x3c), soi = *(uint32_t *)(b + pe + 0x50), nsec = *(uint16_t *)(b + pe + 6), opt = *(uint16_t *)(b + pe + 0x14);
    uint32_t expsz = *(uint32_t *)(b + pe + 0x7c);
    if (expsz) {   /* a DLL with exports has code we cannot run in the 64-bit host (e.g. the old 32-bit DX11 renderer): report it as absent */
        fprintf(stderr, "[host] %s has exports (code DLL) - not loaded\n", base); free(b); return 0;
    }
    uint32_t at = dll_next; dll_next += (soi + 0xffffff) & ~0xffffffu;
    memcpy(GP(at), b, 0x400);
    for (uint32_t s = 0; s < nsec; s++) {
        uint8_t *sh = b + pe + 0x18 + opt + 40 * s;
        uint32_t va = *(uint32_t *)(sh + 12), raw = *(uint32_t *)(sh + 16), off = *(uint32_t *)(sh + 20);
        if (raw && off + raw <= (uint32_t)n) memcpy(GP(at + va), b + off, raw);
    }
    struct gmod *m = &mods[nmods++]; m->base = at; m->size = soi; snprintf(m->name, sizeof m->name, "%s", base);
    m->rsrc = *(uint32_t *)(b + pe + 0x88) ? at + *(uint32_t *)(b + pe + 0x88) : 0;
    free(b);
    fprintf(stderr, "[host] mapped %s at %08x (resources only)\n", base, at);
    return at;
}
/* find a directory entry by integer id or (case-insensitive) name; returns entry offset value or 0 */
static uint32_t res_find(uint32_t root, uint32_t dir, uint32_t key) {
    uint32_t nnamed = R16(dir + 12), nid = R16(dir + 14), e = dir + 16;
    for (uint32_t i = 0; i < nnamed + nid; i++, e += 8) {
        uint32_t nm = R32(e), off = R32(e + 4);
        if (key < 0x10000) { if (!(nm & 0x80000000u) && nm == key) return off; }
        else if (nm & 0x80000000u) {
            const char *s = GSTR(key); if (s[0] == '#') { if ((uint32_t)atoi(s + 1) == nm) return off; continue; }
            uint32_t us = root + (nm & 0x7fffffffu), len = R16(us), k;
            for (k = 0; k < len && s[k]; k++) if (toupper((unsigned char)s[k]) != toupper(R16(us + 2 + 2 * k))) break;
            if (k == len && !s[k]) return off;
        }
    }
    if (key >= 0x10000 && GSTR(key)[0] == '#') { uint32_t id = atoi(GSTR(key) + 1); return res_find(root, dir, id); }
    return 0;
}
/* returns the address of the IMAGE_RESOURCE_DATA_ENTRY or 0 */
static uint32_t res_lookup(struct gmod *m, uint32_t type, uint32_t name) {
    if (!m || !m->rsrc) return 0;
    uint32_t r = m->rsrc, o;
    if (!(o = res_find(r, r, type)) || !(o & 0x80000000u)) return 0;
    uint32_t d2 = r + (o & 0x7fffffffu);
    if (!(o = res_find(r, d2, name)) || !(o & 0x80000000u)) return 0;
    uint32_t d3 = r + (o & 0x7fffffffu);
    if (R16(d3 + 12) + R16(d3 + 14) == 0) return 0;
    o = R32(d3 + 16 + 4);                     /* first language */
    if (o & 0x80000000u) return 0;
    return r + o;
}
static uint32_t res_ptr(struct gmod *m, uint32_t de) { return m->base + R32(de); }

DEF(k_LoadLibraryA) { const char *g = GSTR(ARG(0)); uint32_t h = vdll_handle(g); if (!h) h = load_dll(g);
    fprintf(stderr, "[host] LoadLibraryA(%s) -> %08x\n", g, h); if (!h) last_error = 126; RET_STD(1, h); }
DEF(k_LoadLibraryExA) { const char *g = GSTR(ARG(0)); uint32_t h = vdll_handle(g); if (!h) h = load_dll(g);
    fprintf(stderr, "[host] LoadLibraryExA(%s) -> %08x\n", g, h); if (!h) last_error = 126; RET_STD(3, h); }
DEF(k_FindResourceA) { struct gmod *m = mod_of(ARG(0)); uint32_t de = res_lookup(m, ARG(2), ARG(1));
    if (trace_imports) fprintf(stderr, "[host] FindResourceA(%x, %s, %x) -> %x\n", ARG(0), ARG(1) >= 0x10000 ? GSTR(ARG(1)) : "#id", ARG(2), de);
    RET_STD(3, de); }
DEF(k_LoadResource) { struct gmod *m = mod_of(ARG(0)); RET_STD(2, (m && ARG(1)) ? res_ptr(m, ARG(1)) : 0); }
DEF(k_SizeofResource) { RET_STD(2, ARG(1) ? R32(ARG(1) + 4) : 0); }
DEF(k_FreeResource) { RET_STD(1, 1); }
DEF(k_EnumResourceNamesA) { RET_STD(4, 0); }
/* c496: extra / replacement strings for the game's string DLLs - mw4x\cl_strings.txt, lines "<dll> <id> <text>"
   (dll = file name without path, e.g. MissionLangx.dll; id decimal or 0x hex). Used for names of missions / maps the stock
   DLLs have no string for (new wave maps). Read once. */
const char *host_path(const char *g);
struct xstr { char dll[40]; uint32_t id; char *txt; }; static struct xstr *xs; static int nxs, xs_loaded;
static const char *xstr_find(struct gmod *m, uint32_t id) {
    if (!xs_loaded) { xs_loaded = 1; FILE *f = fopen(host_path("C:\\MW4\\mw4x\\game_strings.txt"), "rb");
        if (!f) f = fopen(host_path("C:\\MW4\\mw4x\\cl_strings.txt"), "rb");
        char ln[1200];
        if (f) { while (fgets(ln, sizeof ln, f)) { char d[40]; char idt[24]; int o = 0;
                if (ln[0] == ';' || ln[0] == '#' || sscanf(ln, "%39s %23s %n", d, idt, &o) < 2 || !o) continue;
                char *t = ln + o; size_t L = strlen(t); while (L && (t[L - 1] == '\n' || t[L - 1] == '\r')) t[--L] = 0;
                xs = realloc(xs, (nxs + 1) * sizeof *xs); snprintf(xs[nxs].dll, sizeof xs[nxs].dll, "%s", d);
                xs[nxs].id = (uint32_t)strtoul(idt, 0, 0); xs[nxs].txt = strdup(t); nxs++; }
            fclose(f); }
        fprintf(stderr, "[strings] loaded %d custom strings\n", nxs); }
    if (!m || !nxs) return 0;
    const char *bn = m->name; for (const char *q = m->name; *q; q++) if (*q == '\\' || *q == '/') bn = q + 1;
    for (int i = 0; i < nxs; i++) if (xs[i].id == id && !strcasecmp(xs[i].dll, bn)) return xs[i].txt;
    return 0; }
DEF(u_LoadStringA) { struct gmod *m = mod_of(ARG(0)); uint32_t id = ARG(1), buf = ARG(2), cap = ARG(3);
    { const char *x = xstr_find(m, id); if (x && cap) { uint32_t i; for (i = 0; x[i] && i + 1 < cap; i++) W8(buf + i, (uint8_t)x[i]); W8(buf + i, 0); RET_STD(4, i); } }
    uint32_t de = res_lookup(m, 6, id / 16 + 1);
    if (!de || !cap) { if (cap) W8(buf, 0); RET_STD(4, 0); }
    uint32_t p = res_ptr(m, de);
    for (uint32_t k = 0; k < id % 16; k++) p += 2 + 2 * R16(p);
    uint32_t len = R16(p), i;
    for (i = 0; i < len && i + 1 < cap; i++) { uint32_t c = R16(p + 2 + 2 * i); W8(buf + i, c < 256 ? c : '?'); }
    W8(buf + i, 0); RET_STD(4, i); }
uint32_t host_import_thunk(const char *dll, const char *name);
static char unk[256][96]; static int n_unk;
const char *unk_name(uint32_t i) { return i < 256 ? unk[i] : "?"; }
DEF(k_GetProcAddress) { uint32_t h = ARG(0), n = ARG(1); const char *nm = n >= 0x10000 ? GSTR(n) : "#ordinal";
    if (h >= HMOD_VDLL && h < HMOD_VDLL + 0x100000) {
        const char *dll = VDLLS[(h - HMOD_VDLL) / 0x10000];
        for (int i = 0; HOSTFNS[i].name; i++) if (!strcasecmp(HOSTFNS[i].dll, dll) && n >= 0x10000 && !strcmp(HOSTFNS[i].name, nm)) {
            fprintf(stderr, "[host] GetProcAddress(%s, %s) -> host\n", dll, nm); RET_STD(2, G_HOSTFN + 16 * i); }
        /* unknown export: hand out a placeholder address so presence checks pass; calling it stops with its name */
        for (int i = 0; i < n_unk; i++) if (!strcmp(unk[i], nm)) RET_STD(2, G_HOSTFN + 0x8000 + 16 * i);
        snprintf(unk[n_unk], 96, "%s!%s", dll, nm);
        fprintf(stderr, "[host] GetProcAddress(%s, %s) -> placeholder\n", dll, nm); RET_STD(2, G_HOSTFN + 0x8000 + 16 * n_unk++);
    }
    if ((h == HMOD_K32 || h == HMOD_U32) && n >= 0x10000) {    /* system DLL: hand out the EXE's own import thunk if it imports that name */
        const char *want = h == HMOD_K32 ? "KERNEL32.dll" : "USER32.dll";
        uint32_t th = host_import_thunk(want, nm);
        if (th) { fprintf(stderr, "[host] GetProcAddress(%s, %s) -> import thunk\n", want, nm); RET_STD(2, th); }
        for (int i = 0; HOSTFNS[i].name; i++) if (!strcasecmp(HOSTFNS[i].dll, want) && !strcmp(HOSTFNS[i].name, nm)) {
            fprintf(stderr, "[host] GetProcAddress(%s, %s) -> host\n", want, nm); RET_STD(2, G_HOSTFN + 16 * i); }
    }
    fprintf(stderr, "[host] GetProcAddress(%08x, %s) -> 0\n", h, nm); RET_STD(2, 0); }
