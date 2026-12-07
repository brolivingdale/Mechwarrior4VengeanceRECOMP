#include <errno.h>
/* c584: main menu MOD options (Options > Video, right column) - for the release.
   Stored in the game's optionsx.ini (the root one the game and the mod read as ".\optionsx.ini"):
     [modoptions] vanilla_textures=0/1  old_sounds=0/1  vanilla_missions=0/1  new_shadows=1/0
     [gfx]        best_lod=1/0          (the mod's own key: 0 = the game's normal LOD distances)
   Shell callbacks (salvage.inc host_shell_cb routes them here): 1003 get(n0..n4), 1004 set(index, value).
   All five are read once at start (first use) - a change applies after a restart (the menu says so).

   Vanilla textures / old sounds / vanilla missions = overlay folders built by claude_build_vanilla_options.bat:
     <game>\Vanilla\Textures\        <game>\Vanilla\Sounds\        <game>\Vanilla\TexturesSounds\ (both on)
     <game>\Vanilla\Missions\
   holding, under the same relative path as the game file (e.g. Vanilla\Textures\Resource\textures.mw4.cvp):
     <file>.cvp  a member patch for an archive: new #VBD header + TOC (same size as the original's) + replacement member
                 data; the host serves  [patched header/TOC][original data region][replacement data]  as the file. It
                 is used only while the original still has the size and header/TOC checksum the patch was made from.
     <file>      a whole replacement file (missions).
   MW4X64_MODOPTS=0 = ignore all of it (no overlays, shadows/LOD as their own settings). */
/* c585: + old_reload_sounds (the game's own reload / recharge sounds instead of the mod's reload loops), show_fps (FPS
   counter, top right; applies at once), salvage_tonnage (campaign salvage selection with the tonnage limit; applies at once) */
#define MO_N 14   /* c601: + enhanced_fx ([gfx], applies at once) */
static const char *mo_key[MO_N] = { "vanilla_textures", "old_sounds", "vanilla_missions", "new_shadows", "best_lod", "old_reload_sounds", "show_fps", "salvage_tonnage", "enhanced_fx", "hd_hud", "slope_smoothing", "enhanced_rain", "cockpit_raindrops", "vengeance_market" };
static const char *mo_sec[MO_N] = { "modoptions", "modoptions", "modoptions", "modoptions", "gfx", "modoptions", "modoptions", "modoptions", "gfx", "gfx", "modoptions", "gfx", "gfx", "modoptions" };
static const int   mo_def[MO_N] = { 0, 0, 0, 1, 1, 0, 0, 1, 0, 1, 1, 1, 1, 1 };
static int mo_live[MO_N], mo_live_ok;   /* c585: current values (the ones that apply at once read these) */
#define MO_INI ".\\optionsx.ini"
static int mo_disabled(void) { static int v = -1; if (v < 0) { const char *e = getenv("MW4X64_MODOPTS"); v = e && *e == '0'; } return v; }
/* ini helpers (own copy: imports.c sees this before vdll.inc) */
static int mo_ini_read(const char *sec, const char *key, int def) {
    FILE *f = fopen(host_path(MO_INI), "r"); if (!f) return def;
    char line[1024]; int in = 0, v = def;
    while (fgets(line, sizeof line, f)) {
        char *s = line; while (*s == ' ' || *s == '\t') s++;
        char *e = s + strlen(s); while (e > s && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
        if (*s == '[') { char *c = strchr(s, ']'); if (c) *c = 0; in = !strcasecmp(s + 1, sec); continue; }
        if (!in) continue;
        char *eq = strchr(s, '='); if (!eq) continue;
        char *ke = eq; while (ke > s && (ke[-1] == ' ' || ke[-1] == '\t')) ke--;
        if ((size_t)(ke - s) == strlen(key) && !strncasecmp(s, key, (size_t)(ke - s))) { v = atoi(eq + 1); break; }
    }
    fclose(f); return v;
}
static int mo_ini_write(const char *sec, const char *key, int val) {
    const char *p = host_path(MO_INI); char path[1024];
    if (snprintf(path, sizeof path, "%s", p) >= (int)sizeof path) return 0;
    FILE *f = fopen(path, "rb"); char *buf = NULL; long n = 0;
    if (f) {
        int ok = fseek(f, 0, SEEK_END) == 0 && (n = ftell(f)) >= 0 && fseek(f, 0, SEEK_SET) == 0;
        if (ok) buf = malloc((size_t)n + 1);
        ok = buf && fread(buf, 1, (size_t)n, f) == (size_t)n;
        if (fclose(f) != 0) ok = 0;
        if (!ok) { free(buf); return 0; }
    } else {
        if (errno != ENOENT) return 0;
        buf = malloc(1);
        if (!buf) return 0;
    }
    buf[n] = 0;
    const char *nl = strstr(buf, "\r\n") ? "\r\n" : "\n";
    char tmp[1040]; snprintf(tmp, sizeof tmp, "%s.claude_tmp", path);
    FILE *o = fopen(tmp, "wb"); if (!o) { free(buf); return 0; }
    int in = 0, done = 0, seen = 0; char *s = buf;
    while (*s) {
        char *e = strchr(s, '\n'); size_t len = e ? (size_t)(e - s + 1) : strlen(s);
        char line[1024]; size_t l = len < sizeof line - 1 ? len : sizeof line - 1; memcpy(line, s, l); line[l] = 0;
        char *t = line; while (*t == ' ' || *t == '\t') t++;
        if (*t == '[') {
            if (in && !done) { fprintf(o, "%s=%d%s", key, val, nl); done = 1; }   /* end of our section: append */
            char *c = strchr(t, ']'); in = c && (size_t)(c - t - 1) == strlen(sec) && !strncasecmp(t + 1, sec, strlen(sec)); if (in) seen = 1;
        } else if (in && !done) {
            char *eq = strchr(t, '=');
            if (eq) { char *ke = eq; while (ke > t && (ke[-1] == ' ' || ke[-1] == '\t')) ke--;
                if ((size_t)(ke - t) == strlen(key) && !strncasecmp(t, key, strlen(key))) { fprintf(o, "%s=%d%s", key, val, nl); done = 1; s += len; continue; } }
        }
        fwrite(s, 1, len, o); s += len;
    }
    if (!done) { if (n && buf[n - 1] != '\n') fputs(nl, o); if (!seen) fprintf(o, "%s[%s]%s", nl, sec, nl); fprintf(o, "%s=%d%s", key, val, nl); }
    int saved = !ferror(o) && fflush(o) == 0;
    if (fclose(o) != 0) saved = 0;
    free(buf);
#ifdef _WIN32
    extern int host_replace_storage_file(const char *, const char *);
    if (saved) saved = host_replace_storage_file(tmp, path);
#else
    if (saved) saved = rename(tmp, path) == 0;
#endif
    if (!saved) remove(tmp);
    return saved;
}
int host_modopt_get(int i) { return (i >= 0 && i < MO_N) ? (mo_ini_read(mo_sec[i], mo_key[i], mo_def[i]) != 0) : 0; }
void host_modopt_set(int i, int v) {
    if (i < 0 || i >= MO_N) return;
    if (!mo_ini_write(mo_sec[i], mo_key[i], v ? 1 : 0)) {
        fprintf(stderr, "[modopts] could not save %s in optionsx.ini\n", mo_key[i]);
        return;
    }
    if (mo_live_ok) mo_live[i] = v ? 1 : 0;
    fprintf(stderr, "[modopts] %s = %d (%s)\n", mo_key[i], v ? 1 : 0, ((i >= 6 && i <= 8) || i >= 11) ? "now" : "applies after a restart");
}
/* value at start: read once, so a change in the menu waits for the restart */
int host_modopt_boot(int i) {
    static int v[MO_N], done;
    if (!done) { done = 1; for (int k = 0; k < MO_N; k++) v[k] = mo_live[k] = host_modopt_get(k); mo_live_ok = 1;
        fprintf(stderr, "[modopts] at start: vanilla textures %d, old sounds %d, vanilla missions %d, new shadows %d, best LOD %d, old reload sounds %d, show FPS %d, salvage tonnage %d%s\n",
                v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], mo_disabled() ? "  (MW4X64_MODOPTS=0: overlays and the shadow / reload switches ignored)" : ""); }
    return (i >= 0 && i < MO_N) ? v[i] : 0;
}

/* ---- overlays ---- */
struct vpatch { FILE *pf; uint64_t hdr_off, hdr_len, orig_end, tail_off, tail_len, pos; unsigned char *header; };
static struct vpatch *mo_vp[256];
#define CVP_MAGIC "CVBDP1\0\0"
static uint32_t mo_crc32(const unsigned char *p, size_t n, uint32_t c) {
    c = ~c; for (size_t i = 0; i < n; i++) { c ^= p[i]; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u))); } return ~c; }
/* the overlay folders that apply, most specific first */
static int mo_folders(const char **out) {
    int n = 0; if (mo_disabled()) return 0;
    int t = host_modopt_boot(0), s = host_modopt_boot(1), m = host_modopt_boot(2);
    /* Vanilla missions ship matching whole maps and skies. A texture delta
       over the modded map must never shadow those mission dependencies. */
    if (m) out[n++] = "Missions";
    if (t && s) out[n++] = "TexturesSounds";
    if (t) out[n++] = "Textures";
    if (s) out[n++] = "Sounds";
    return n;
}
/* relative game path ("Resource\...") of a guest path, or NULL */
static const char *mo_rel(const char *g) {
    if (!strncasecmp(g, "C:\\MW4\\", 7)) g += 7;
    else if (g[0] == '.' && (g[1] == '\\' || g[1] == '/')) g += 2;
    else if (g[0] && g[1] == ':') return NULL;
    if (strncasecmp(g, "resource\\", 9) && strncasecmp(g, "resource/", 9)) return NULL;
    size_t n = strlen(g); if (n < 5 || strcasecmp(g + n - 4, ".mw4")) return NULL;
    return g;
}
/* CreateFileA (read): a whole-file overlay (returned path) or a patch (*patch = path of the .cvp) */
const char *host_overlay(const char *g, const char **patch) {
    *patch = NULL; const char *rel = mo_rel(g); if (!rel) return NULL;
    const char *fold[4]; int nf = mo_folders(fold); if (!nf) return NULL;
    static char outp[600], outq[620]; struct stat st;
    for (int i = 0; i < nf; i++) {
        snprintf(outp, sizeof outp, "C:\\MW4\\Vanilla\\%s\\%s", fold[i], rel);
        if (!stat(host_path(outp), &st) && S_ISREG(st.st_mode)) return outp;
        snprintf(outq, sizeof outq, "%s.cvp", outp);
        if (!stat(host_path(outq), &st) && S_ISREG(st.st_mode)) { *patch = outq; return NULL; }
    }
    return NULL;
}
/* VBD headers have a 20-byte prefix and 23-byte TOC entries followed by
   their names. Keep gameplay HUD members from the mod archive, while the
   vanilla textures patch still supplies scenery and campaign map pictures. */
static int mo_keep_hd_hud(unsigned char *overlay, const unsigned char *base, size_t length) {
    if (length < 20 || memcmp(base, "#VBD", 4) || memcmp(overlay, "#VBD", 4)) return 0;
    uint16_t count, patched_count;
    memcpy(&count, base + 16, sizeof count);
    memcpy(&patched_count, overlay + 16, sizeof patched_count);
    if (count != patched_count) return 0;
    size_t position = 20;
    for (unsigned i = 0; i < count; ++i) {
        if (length - position < 23) return 0;
        size_t name_length = base[position + 22];
        if (name_length != overlay[position + 22] || name_length > length - position - 23)
            return 0;
        const char *name = (const char *)base + position + 23;
        if (memcmp(name, overlay + position + 23, name_length)) return 0;
        static const char prefix[] = "textures\\hud\\";
        size_t prefix_length = sizeof prefix - 1;
        if (name_length >= prefix_length + 3 && !strncasecmp(name, prefix, prefix_length)
            && strncasecmp(name + prefix_length, "cm_", 3))
            memcpy(overlay + position, base + position, 23);
        position += 23 + name_length;
    }
    return position == length;
}

/* open the patch for the original file f (already open); NULL = does not fit (logged) */
static struct vpatch *mo_patch_open(const char *pp, FILE *f, const char *g) {
    FILE *pf = fopen(pp, "rb"); if (!pf) return NULL;
    unsigned char h[48]; struct vpatch *v = NULL;
    if (fread(h, 1, 48, pf) == 48 && !memcmp(h, CVP_MAGIC, 8)) {
        uint64_t osize, olen, oend, tlen; uint32_t ocrc;
        memcpy(&osize, h + 8, 8); memcpy(&olen, h + 16, 8); memcpy(&oend, h + 24, 8); memcpy(&tlen, h + 32, 8); memcpy(&ocrc, h + 40, 4);
        long c = ftell(f); fseek(f, 0, SEEK_END); uint64_t fsz = (uint64_t)ftell(f); fseek(f, 0, SEEK_SET);
        int ok = fsz == osize && olen > 0 && olen < (64u << 20) && oend <= fsz;
        unsigned char *base = NULL, *header = NULL;
        if (ok) {
            base = malloc((size_t)olen);
            ok = base && fread(base, 1, (size_t)olen, f) == olen && mo_crc32(base, (size_t)olen, 0) == ocrc;
        }
        if (ok && host_modopt_boot(9)) {
            header = malloc((size_t)olen);
            ok = header && fread(header, 1, (size_t)olen, pf) == olen
                 && mo_keep_hd_hud(header, base, (size_t)olen);
        }
        free(base);
        fseek(f, c, SEEK_SET);
        if (ok) v = calloc(1, sizeof *v);
        if (v) {
            v->pf = pf; v->hdr_off = 48; v->hdr_len = olen; v->orig_end = oend;
            v->tail_off = 48 + olen; v->tail_len = tlen; v->header = header;
        } else {
            free(header);
            fprintf(stderr, "[modopts] %s: patch %s was made for another version of this file - not used (run claude_build_vanilla_options.bat again)\n", g, pp);
        }
    }
    if (!v) fclose(pf);
    else fprintf(stderr, "[modopts] %s: archive patch %s\n", g, pp);
    return v;
}
static uint64_t mo_vsize(struct vpatch *v) { return v->orig_end + v->tail_len; }
static size_t mo_vread(struct vpatch *v, FILE *f, void *dst, size_t n) {
    unsigned char *d = dst; size_t got = 0;
    while (got < n) {
        uint64_t p = v->pos; size_t want = n - got, r = 0;
        if (p < v->hdr_len) {
            size_t k = (size_t)(v->hdr_len - p < want ? v->hdr_len - p : want);
            if (v->header) { memcpy(d + got, v->header + p, k); r = k; }
            else { fseek(v->pf, (long)(v->hdr_off + p), SEEK_SET); r = fread(d + got, 1, k, v->pf); }
        }
        else if (p < v->orig_end) { size_t k = (size_t)(v->orig_end - p < want ? v->orig_end - p : want); fseek(f, (long)p, SEEK_SET); r = fread(d + got, 1, k, f); }
        else if (p < mo_vsize(v)) { size_t k = (size_t)(mo_vsize(v) - p < want ? mo_vsize(v) - p : want); fseek(v->pf, (long)(v->tail_off + (p - v->orig_end)), SEEK_SET); r = fread(d + got, 1, k, v->pf); }
        if (!r) break;
        got += r; v->pos += r;
    }
    return got;
}
static void mo_vclose(int i) { if (mo_vp[i]) { fclose(mo_vp[i]->pf); free(mo_vp[i]->header); free(mo_vp[i]); mo_vp[i] = NULL; } }
/* shadow.inc: New shadows off = the game's own shadows (overrides sunshadow.ini Enabled=1; Ctrl+F12 still switches live) */
static int mo_new_shadows(void) { return mo_disabled() || host_modopt_boot(3); }
/* c585: gen_patches.py reload hooks (mod recycle loop 0x8f164d, mod reload-event sound 0x8f17d8): 1 = take the stock path */
int host_old_reload(void) { return !mo_disabled() && host_modopt_boot(5); }
/* c585: FPS counter (render_d3d11.c) and salvage selection (salvage.inc) follow the menu at once */
int host_show_fps(void) { host_modopt_boot(0); return mo_live[6]; }
/* c595: in-game FPS limit (MOD OPTIONS slider, applies at once). optionsx.ini [modoptions] fps_limit = 30..300, 0 = unlimited
   (the 500 fps hard limit of c585 still applies), missing = the old behaviour (MW4X64_FPS / 60). Slider position 0..27 =
   30..300 fps in steps of 10, 28 = unlimited. Menus stay at most 120 fps (render_d3d11.c). */
static int mo_fps = -2;   /* -2 not read yet, -1 not set */
int host_fps_limit(void) { if (mo_fps == -2) { mo_fps = mo_ini_read("modoptions", "fps_limit", -1); if (mo_fps > 0 && mo_fps < 30) mo_fps = 30; if (mo_fps > 500) mo_fps = 500; } return mo_fps; }
static int mo_fps_now(void) {   /* the limit that applies now, in fps (0 = unlimited) */
    int v = host_fps_limit(); if (v >= 0) return v;
    const char *e = getenv("MW4X64_FPS"); double c = e ? atof(e) : 60.0; return c > 0 ? (int)(c + 0.5) : 0; }
void host_fps_slider_get(int *pos, int *fps) {
    int v = mo_fps_now(); *fps = v; if (v <= 0 || v > 300) *pos = 28; else { int p = (v + 5) / 10 - 3; *pos = p < 0 ? 0 : p > 27 ? 27 : p; } }
int host_fps_slider_set(int pos) {
    int v = pos >= 28 ? 0 : (pos < 0 ? 0 : pos) * 10 + 30;
    if (!mo_ini_write("modoptions", "fps_limit", v)) {
        fprintf(stderr, "[modopts] could not save fps_limit in optionsx.ini\n");
        return mo_fps_now();
    }
    mo_fps = v;
    fprintf(stderr, "[modopts] fps_limit = %d%s (now)\n", v, v ? "" : " (unlimited)"); return v; }
int host_salvage_tonnage(void) { host_modopt_boot(0); return mo_live[7]; }
int host_enhanced_fx(void) { host_modopt_boot(0); return mo_live[8]; }   /* c601: metal reflections (rain later); applies at once */

int host_enhanced_rain(void) { host_modopt_boot(0); return mo_live[11]; }
int host_cockpit_raindrops(void) { host_modopt_boot(0); return mo_live[12]; }
