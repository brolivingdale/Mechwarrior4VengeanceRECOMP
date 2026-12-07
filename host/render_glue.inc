/* Direct3D 7 / DirectDraw 7 -> native renderer (render.h). Included at the end of ddraw.inc.
   Keeps the D3D7 device state, converts vertices and texture pixels to host form, and decides what reaches the screen:
   Flip / Blt to the primary surface presents, Blt of a plain surface onto the screen draws it as a 2D quad. */
#include "render.h"

#define S_HID   (16 + 132)          /* renderer texture id of this surface */
#define S_DIRTY (16 + 136)          /* CPU pixels changed since the last upload */
#define S_ISRT  (16 + 140)          /* used as a render target (pixels live on the GPU) */
#define DDSD_CKSRCBLT 0x10000u

static RState rs_;                  /* current D3D7 state in renderer form */
static uint32_t tss_all[8][32];
static uint32_t stage_tex[8];       /* guest surfaces bound with SetTexture */
static uint32_t cur_rt;             /* guest render target surface */
static struct { uint32_t enabled; uint8_t raw[104]; } lights[8];
static uint8_t viewport_raw[24];
static int rg_ready, rg_warned;
static int surf_is_screen(uint32_t o);
static uint32_t last_tex_rt, st_draw_screen_total, st_clear;
static uint32_t st_rt_lock, st_rt_readback;   /* c370 */
static double prof_t0, prof_up0, prof_draw_ms, prof_upload_ms, prof_last_ms; static uint64_t prof_upload_bytes; static uint32_t prof_draws;
static void timed_draw(const RState *s, int prim, const RVert *v, int nv, const uint16_t *idx, int ni) { r_draw(s, prim, v, nv, idx, ni); prof_draw_ms += r_now_ms() - prof_t0 - (prof_upload_ms - prof_up0); prof_draws++; }
static uint32_t st_draw_screen, st_draw_tex, st_present, st_blit, presented_this_frame, frames_without_present;
static void log_surf(const char *what, uint32_t s) {
    static uint32_t seen[64]; static int ns; for (int i = 0; i < ns; i++) if (seen[i] == s) return; if (ns < 64) seen[ns++] = s; else return;
    if (!s) { fprintf(stderr, "[render] %s: NULL\n", what); return; }
    fprintf(stderr, "[render] %s: surf %08x %ux%u caps %08x bpp %u%s\n", what, s, R32(s + S_DESC + 12), R32(s + S_DESC + 8), R32(s + S_DESC + 104),
            R32(s + S_DESC + 72 + 12), surf_is_screen(s) ? " (screen)" : "");
}

static int surf_caps(uint32_t o) { return (int)R32(o + S_DESC + 104); }
static int surf_is_screen(uint32_t o) {
    if (!o) return 0; int c = surf_caps(o);
    if (c & (0x200 | 0x4 | 0x10)) return 1;                 /* primary, back buffer, flipping chain */
    if ((c & 0x2000) && !(c & 0x1000)) return 1;            /* 3D device target that is not a texture */
    return 0;
}
static void surf_dirty(uint32_t o) { if (o && R32(o + 8) == IF_DDS7) W32(o + S_DIRTY, 1); }

static void rg_defaults(void) {
    memset(&rs_, 0, sizeof rs_); rg_gen++;
    rstate[7] = 1; rstate[8] = 3; rstate[9] = 2; rstate[14] = 1; rstate[19] = 2; rstate[20] = 1; rstate[22] = 3; rstate[23] = 4;
    rstate[25] = 8; rstate[60] = 0xffffffffu; rstate[136] = 1; rstate[137] = 1; rstate[141] = 1; rstate[145] = 1; rstate[146] = 2;
    for (int s = 0; s < 8; s++) {
        uint32_t *t = tss_all[s]; memset(t, 0, 128);
        t[1] = s ? 1 : 4; t[2] = 2; t[3] = 1; t[4] = s ? 1 : 2; t[5] = 2; t[6] = 1; t[11] = s; t[12] = 1; t[13] = 1; t[14] = 1;
        t[16] = 1; t[17] = 1; t[18] = 1; t[21] = 1;
    }
    float id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    memcpy(rs_.world, id, 64); memcpy(rs_.view, id, 64); memcpy(rs_.proj, id, 64); memcpy(rs_.texm[0], id, 64); memcpy(rs_.texm[1], id, 64);
    for (int k = 0; k < 4; k++) { rs_.mat_diffuse[k] = 1; rs_.mat_ambient[k] = 1; }
    rg_ready = 1;
}

/* per-device state: each IDirect3DDevice7 keeps its own render states, texture stages, textures, transforms, lights
   and viewport (the game drives a 256x256 target-view device next to the screen device and caches states per device;
   with one shared state the target view's ZENABLE=0 etc. leaked into the main view: terrain drawn without depth test) */
typedef struct { uint32_t dev; uint32_t rstate[256]; RState rs; uint32_t tss[8][32]; uint32_t stex[8];
                 struct { uint32_t enabled; uint8_t raw[104]; } lights[8]; uint8_t vp[24]; } DevState;
static DevState dev_states[8]; static uint32_t cur_state_dev;
static DevState *dev_slot(uint32_t dv, int create) {
    for (int k = 0; k < 8; k++) if (dev_states[k].dev == dv) return &dev_states[k];
    if (!create) return NULL;
    for (int k = 0; k < 8; k++) if (!dev_states[k].dev) { dev_states[k].dev = dv; return &dev_states[k]; }
    return NULL;
}
static void dev_switch(uint32_t dv) { rg_gen++;
    if (!dv || dv == cur_state_dev || !rg_ready) return;
    DevState *o = cur_state_dev ? dev_slot(cur_state_dev, 1) : NULL;
    if (o) { memcpy(o->rstate, rstate, sizeof rstate); o->rs = rs_; memcpy(o->tss, tss_all, sizeof tss_all); memcpy(o->stex, stage_tex, sizeof stage_tex);
             memcpy(o->lights, lights, sizeof lights); memcpy(o->vp, viewport_raw, sizeof viewport_raw); }
    DevState *n = dev_slot(dv, 0);
    if (n) { memcpy(rstate, n->rstate, sizeof rstate); rs_ = n->rs; memcpy(tss_all, n->tss, sizeof tss_all); memcpy(stage_tex, n->stex, sizeof stage_tex);
             memcpy(lights, n->lights, sizeof lights); memcpy(viewport_raw, n->vp, sizeof viewport_raw); }
    else { memset(rstate, 0, sizeof rstate); rg_defaults(); memset(stage_tex, 0, sizeof stage_tex); memset(lights, 0, sizeof lights); }   /* a new device starts from D3D defaults */
    cur_state_dev = dv;
}

/* start the window + Direct3D 11 the first time a device is created */
static void rg_start(uint32_t rt) {
    if (!rg_ready) rg_defaults();
    if (r_active()) { if (rt && surf_is_screen(rt)) r_resize((int)R32(rt + S_DESC + 12), (int)R32(rt + S_DESC + 8)); return; }
    int w = rt ? (int)R32(rt + S_DESC + 12) : (int)scr_w, h = rt ? (int)R32(rt + S_DESC + 8) : (int)scr_h;
    if (w < 320 || h < 200) { w = 800; h = 600; }     /* the game's windowed back buffer */
    if (!r_init(w, h, "MechWarrior 4 x64 (recompiled)") && !rg_warned) { rg_warned = 1; fprintf(stderr, "[render] no native renderer - headless\n"); }
}

/* ---- pixel conversion: any RGB / alpha mask format, or DXT blocks ---- */
static void mask_info(uint32_t m, int *shift, int *bits) { *shift = 0; *bits = 0; if (!m) return; while (!(m & 1)) { m >>= 1; (*shift)++; } while (m & 1) { m >>= 1; (*bits)++; } }
static inline uint32_t chan8(uint32_t px, int sh, int bits) {
    if (!bits) return 0; uint32_t v = (px >> sh) & ((1u << bits) - 1);
    return bits >= 8 ? (v >> (bits - 8)) : (v * 255 + ((1u << bits) - 1) / 2) / ((1u << bits) - 1);
}
static uint8_t *conv_buf; static size_t conv_cap;
static void surf_upload(uint32_t o) {
    if (!r_active() || !o || R32(o + 8) != IF_DDS7) return;
    uint32_t id = R32(o + S_HID); if (!id) { id = r_tex_new(); if (!id) return; W32(o + S_HID, id); W32(o + S_DIRTY, 1); }
    if (!R32(o + S_DIRTY)) return;
    W32(o + S_DIRTY, 0);
    if (R32(o + S_ISRT)) return;                            /* GPU-rendered: keep the GPU copy */
    double up_t0 = r_now_ms();
    uint32_t d = o + S_DESC, mem = R32(o + S_MEM); if (!mem) return;
    int w = (int)R32(d + 12), h = (int)R32(d + 8), pitch = (int)R32(d + 16); uint32_t pf = d + 72;
    uint32_t pff = R32(pf + 4), fourcc = (pff & 4) ? R32(pf + 8) : 0;
    if (fourcc) {
        int fmt = fourcc == 0x31545844 ? RF_BC1 : (fourcc == 0x32545844 || fourcc == 0x33545844) ? RF_BC2 : RF_BC3;
        int bw = (w + 3) / 4, bh = (h + 3) / 4, bs = fmt == RF_BC1 ? 8 : 16;
        size_t need = (size_t)bw * bh * bs; if (need > conv_cap) { conv_cap = need * 2; conv_buf = realloc(conv_buf, conv_cap); }
        for (int y = 0; y < bh; y++) memcpy(conv_buf + (size_t)y * bw * bs, GP(mem + (uint32_t)y * pitch), bw * bs);
        r_tex_upload(id, fmt, w, h, conv_buf, bw * bs); prof_upload_bytes += need; prof_upload_ms += r_now_ms() - up_t0; return;
    }
    int bpp = (int)R32(pf + 12); if (bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32) return;
    int rs, rb, gs, gb, bs, bb, as, ab;
    mask_info(R32(pf + 16), &rs, &rb); mask_info(R32(pf + 20), &gs, &gb); mask_info(R32(pf + 24), &bs, &bb);
    mask_info((pff & 1) ? R32(pf + 28) : 0, &as, &ab);
    if (bpp == 8 && !rb) { rs = 0; rb = 8; gs = 0; gb = 8; bs = 0; bb = 8; }   /* luminance / palette: grey for now */
    int ck = (R32(d + 4) & DDSD_CKSRCBLT) != 0; uint32_t ckl = R32(d + 64), ckh = R32(d + 68); if (ckh < ckl) ckh = ckl;
    size_t need = (size_t)w * h * 4; if (need > conv_cap) { conv_cap = need * 2; conv_buf = realloc(conv_buf, conv_cap); }
    int bytes = bpp / 8;
    if (bytes == 2) {   /* c395: 16-bit formats through a 64K-entry table (built once per format / colour key) */
        static uint32_t *lut; static uint32_t lk[7]; uint32_t key[7] = {R32(pf + 16), R32(pf + 20), R32(pf + 24), (pff & 1) ? R32(pf + 28) : 0, (uint32_t)ck, ckl, ckh};
        if (!lut) lut = malloc(65536 * 4);
        static int lut_ok; if (lut && (!lut_ok || memcmp(key, lk, sizeof key))) { memcpy(lk, key, sizeof key); lut_ok = 1;
            for (uint32_t px = 0; px < 65536; px++) { uint32_t r = chan8(px, rs, rb), g = chan8(px, gs, gb), b = chan8(px, bs, bb), al = ab ? chan8(px, as, ab) : 255;
                if (ck && px >= ckl && px <= ckh) al = 0; lut[px] = r | g << 8 | b << 16 | al << 24; } }
        if (lut) { for (int y = 0; y < h; y++) { const uint16_t *src = (const uint16_t *)GP(mem + (uint32_t)y * pitch); uint32_t *dst = (uint32_t *)(conv_buf + (size_t)y * w * 4);
                for (int x = 0; x < w; x++) dst[x] = lut[src[x]]; }
            goto converted; }
    }
    if (bytes == 4 && R32(pf + 16) == 0xff0000u && R32(pf + 20) == 0xff00u && R32(pf + 24) == 0xffu && !ck) {   /* c395: X8R8G8B8 / A8R8G8B8 */
        uint32_t am = (pff & 1) ? R32(pf + 28) : 0; int has_a = am == 0xff000000u;
        if (has_a || !am) { for (int y = 0; y < h; y++) { const uint32_t *src = (const uint32_t *)GP(mem + (uint32_t)y * pitch); uint32_t *dst = (uint32_t *)(conv_buf + (size_t)y * w * 4);
                for (int x = 0; x < w; x++) { uint32_t v = src[x]; dst[x] = (v >> 16 & 0xffu) | (v & 0xff00u) | (v & 0xffu) << 16 | (has_a ? (v & 0xff000000u) : 0xff000000u); } }
            goto converted; }
    }
    for (int y = 0; y < h; y++) {
        const uint8_t *src = GP(mem + (uint32_t)y * pitch); uint8_t *dst = conv_buf + (size_t)y * w * 4;
        for (int x = 0; x < w; x++, src += bytes, dst += 4) {
            uint32_t px = bytes == 4 ? *(const uint32_t *)src : bytes == 2 ? *(const uint16_t *)src : bytes == 3 ? (uint32_t)src[0] | src[1] << 8 | src[2] << 16 : src[0];
            dst[0] = chan8(px, rs, rb); dst[1] = chan8(px, gs, gb); dst[2] = chan8(px, bs, bb); dst[3] = ab ? chan8(px, as, ab) : 255;
            if (ck && px >= ckl && px <= ckh) dst[3] = 0;
        }
    }
    converted:
    { static int nt; if (nt < 40 && w >= 64 && h >= 64) { nt++;
        size_t nz = 0, na = 0; for (size_t i = 0; i < (size_t)w * h; i++) { if (conv_buf[4 * i] | conv_buf[4 * i + 1] | conv_buf[4 * i + 2]) nz++; if (conv_buf[4 * i + 3]) na++; }
        fprintf(stderr, "[render] upload surf %08x %dx%d bpp %d masks %08x %08x %08x %08x ck %d: %u%% coloured, %u%% non-transparent\n", o, w, h, bpp,
                R32(pf + 16), R32(pf + 20), R32(pf + 24), (pff & 1) ? R32(pf + 28) : 0, ck, (unsigned)(nz * 100 / ((size_t)w * h)), (unsigned)(na * 100 / ((size_t)w * h)));
        if (nt <= 6 && !host_portable_launch) { char fn[512]; snprintf(fn, sizeof fn, "%s/tex_%d.bmp", r_out_dir(), nt); FILE *f = fopen(fn, "wb");
            if (f) { uint32_t sz = 54 + w * h * 4; uint8_t hd[54] = {'B', 'M'}; memcpy(hd + 2, &sz, 4); uint32_t v = 54; memcpy(hd + 10, &v, 4); v = 40; memcpy(hd + 14, &v, 4);
                memcpy(hd + 18, &w, 4); int nh = -h; memcpy(hd + 22, &nh, 4); hd[26] = 1; hd[28] = 32; fwrite(hd, 1, 54, f);
                for (size_t i = 0; i < (size_t)w * h; i++) { uint8_t p[4] = {conv_buf[4 * i + 2], conv_buf[4 * i + 1], conv_buf[4 * i], conv_buf[4 * i + 3]}; fwrite(p, 1, 4, f); }
                fclose(f); } } } }
    r_tex_upload(id, RF_RGBA8, w, h, conv_buf, w * 4); prof_upload_bytes += (uint64_t)w * h * 4; prof_upload_ms += r_now_ms() - up_t0;
}

/* ---- vertices ---- */
static int fvf_layout(uint32_t fvf, int *off_n, int *off_d, int *off_s, int *off_t, int *tsz, int *ntex) {
    int pos = fvf & 0xe, o = pos == 2 ? 12 : pos == 4 ? 16 : pos >= 6 ? 12 + 4 * ((pos - 4) / 2) : 12;
    *off_n = (fvf & 0x10) ? o : -1; if (fvf & 0x10) o += 12;
    if (fvf & 0x20) o += 4;                                 /* D3DFVF_RESERVED1 (D3DLVERTEX) */
    *off_d = (fvf & 0x40) ? o : -1; if (fvf & 0x40) o += 4;
    *off_s = (fvf & 0x80) ? o : -1; if (fvf & 0x80) o += 4;
    int n = (fvf >> 8) & 0xf; *ntex = n;
    for (int k = 0; k < 8; k++) { int code = (fvf >> (16 + 2 * k)) & 3; tsz[k] = code == 0 ? 2 : code == 1 ? 3 : code == 2 ? 4 : 1; }
    for (int k = 0; k < n; k++) { off_t[k] = o; o += 4 * tsz[k]; }
    return o;
}
static RVert *vbuf_h; static int vbuf_cap;
static RVert *conv_verts(uint32_t fvf, uint32_t src, uint32_t stride, int n) {
    if (n > vbuf_cap) { vbuf_cap = n * 2; vbuf_h = realloc(vbuf_h, vbuf_cap * sizeof(RVert)); }
    int on, od, os, ot[8], tsz[8], nt; int sz = fvf_layout(fvf, &on, &od, &os, ot, tsz, &nt); if (!stride) stride = sz;
    rs_.rhw = (fvf & 0xe) == 4; rs_.has_normal = on >= 0; rs_.has_diffuse = od >= 0; rs_.has_specular = os >= 0; rs_.ntex = nt;
    /* c421: per-draw decisions hoisted out of the vertex loop; the common pre-transformed layout (XYZRHW, diffuse,
       specular, 1-2 texture sets: fvf 0x1c4 / 0x2c4) has its own straight loop */
    int i0 = tss_all[0][11] & 7, i1 = tss_all[1][11] & 7, o0 = i0 < nt ? ot[i0] : -1, o1 = i1 < nt ? ot[i1] : -1;
    const uint8_t *base = GP(src);
    if (rs_.rhw && on < 0 && od == 16 && os == 20 && o0 >= 0) {
        for (int i = 0; i < n; i++) { const uint8_t *p = base + (size_t)i * stride; RVert *v = &vbuf_h[i];
            memcpy(&v->x, p, 16); v->nx = v->ny = v->nz = 0; memcpy(&v->diffuse, p + 16, 8); memcpy(&v->u0, p + o0, 8); if (o1 >= 0) memcpy(&v->u1, p + o1, 8); else v->u1 = v->v1 = 0; }
    } else
    for (int i = 0; i < n; i++) {
        const uint8_t *p = base + (size_t)i * stride; RVert *v = &vbuf_h[i];
        memcpy(&v->x, p, 12); if (rs_.rhw) memcpy(&v->w, p + 12, 4); else v->w = 1;
        if (on >= 0) memcpy(&v->nx, p + on, 12); else v->nx = v->ny = v->nz = 0;
        v->diffuse = od >= 0 ? *(const uint32_t *)(p + od) : 0xffffffffu; v->specular = os >= 0 ? *(const uint32_t *)(p + os) : 0xff000000u;
        if (o0 >= 0) memcpy(&v->u0, p + o0, 8); else v->u0 = v->v0 = 0;
        if (o1 >= 0) memcpy(&v->u1, p + o1, 8); else v->u1 = v->v1 = 0;
    }
    if (rs_.rhw && n) {
        static uint32_t seen_z; uint32_t zm = rstate[7] & 3;
        if (!(seen_z & (1u << zm))) { seen_z |= 1u << zm;
            fprintf(stderr, "[render] first pre-transformed draw with ZENABLE=%u: v0 z %.5f rhw %.5f, %d verts\n", rstate[7], vbuf_h[0].z, vbuf_h[0].w, n); }
        if (rstate[7] == 2) {   /* D3DZB_USEW: depth comes from eye-space w (= 1/rhw) scaled by the projection's near/far, not from z */
            float m33 = rs_.proj[10], m43 = rs_.proj[14], wn = 1.0f, wf = 50000.0f;
            if (m33 > 1.0001f || (m33 > 0 && m33 < 0.9999f)) { float nn = -m43 / m33, ff = m33 * nn / (m33 - 1.0f); if (nn > 0 && ff > nn) { wn = nn; wf = ff; } }
            static int lw; if (!lw++) fprintf(stderr, "[render] W-buffer in use: near %.3f far %.3f\n", wn, wf);
            float sc = 1.0f / (wf - wn);
            for (int i = 0; i < n; i++) { RVert *v = &vbuf_h[i]; float we = v->w > 0 ? 1.0f / v->w : wf, d = (we - wn) * sc; v->z = d < 0 ? 0 : d > 1 ? 1 : d; }
        }
    }
    return vbuf_h;
}
static void dump_draw(const RVert *v, int n) {
    static int nd; if (nd >= 6) return; nd++;
    fprintf(stderr, "[render] draw sample: %d verts; v0 (%.1f %.1f %.3f w %.3f) col %08x uv %.3f %.3f; v1 (%.1f %.1f %.3f) | z %u/%u/%u blend %u %u/%u atest %u/%u/%u cull %u light %u fog %u | st0 op %u %u %u aop %u tex %u (%ux%u)\n",
        n, v[0].x, v[0].y, v[0].z, v[0].w, v[0].diffuse, v[0].u0, v[0].v0, n > 1 ? v[1].x : 0.f, n > 1 ? v[1].y : 0.f, n > 1 ? v[1].z : 0.f,
        rstate[7], rstate[14], rstate[23], rstate[27], rstate[19], rstate[20], rstate[15], rstate[25], rstate[24] & 255, rstate[22], rstate[137], rstate[28],
        tss_all[0][1], tss_all[0][2], tss_all[0][3], tss_all[0][4], rs_.tex[0], stage_tex[0] ? R32(stage_tex[0] + S_DESC + 12) : 0, stage_tex[0] ? R32(stage_tex[0] + S_DESC + 8) : 0);
    fprintf(stderr, "[render]   stage0 %u %u %u / %u %u %u tci %u | stage1 %u %u %u / %u %u %u tci %u tex %u | tfactor %08x fill %u ck %u spec %u zbias %u stencil %u v0 spec %08x rhw-1/w %.3f\n",
        tss_all[0][1], tss_all[0][2], tss_all[0][3], tss_all[0][4], tss_all[0][5], tss_all[0][6], tss_all[0][11],
        tss_all[1][1], tss_all[1][2], tss_all[1][3], tss_all[1][4], tss_all[1][5], tss_all[1][6], tss_all[1][11], rs_.tex[1],
        rstate[60], rstate[8], rstate[41], rstate[29], rstate[47], rstate[52], v[0].specular, v[0].w);
}
static int rg_debug;
static int tr_n;
#define TR(...) do { if (rg_debug && tr_n < 400) { tr_n++; fprintf(stderr, "[trace] " __VA_ARGS__); fputc('\n', stderr); } } while (0)
static void lb_maybe_flush(void);   /* c505 laserbeam.inc */
static int lb_eat(const RVert *v, int nv);   /* c507 */
static void rg_prepare(void) {
    /* c421: the render / texture-stage states and lights are copied into the draw state only when they changed since
       the last draw (rg_gen); textures and viewport are refreshed every draw. MW4X64_PREPALL=1 = copy every draw. */
    static uint32_t prep_gen; static int prep_all = -1; if (prep_all < 0) { const char *e = getenv("MW4X64_PREPALL"); prep_all = e && *e == '1'; }
    if (prep_gen != rg_gen || prep_all) { prep_gen = rg_gen;
    memcpy(rs_.rs, rstate, sizeof rs_.rs);
    /* c411: GameOS sets its default ALPHAFUNC = NOTEQUAL / ALPHAREF = 0 (0x44c310, run at the first BeginScene after a
       device change) only on the device current at that moment; with per-device state (c360) the screen device can
       keep the D3D default ALWAYS, and alpha-tested opaque draws (tree / foliage cards) then show their background.
       Alpha test on + ref 0 + ALWAYS is treated as the game's NOTEQUAL. MW4X64_ATESTFIX=0 = off. */
    { static int fix = -1; if (fix < 0) { const char *e = getenv("MW4X64_ATESTFIX"); fix = !(e && *e == '0'); }
      if (fix && rs_.rs[15] && rs_.rs[25] == 8 && (rs_.rs[24] & 255) == 0) { rs_.rs[25] = 6; static int n; if (!n++) fprintf(stderr, "[atest] alpha test with ALWAYS / ref 0 drawn as NOTEQUAL (game default; MW4X64_ATESTFIX=0 = off)\n"); } }
    if (rg_debug) { rs_.rs[15] = 0; rs_.rs[27] = 0; rs_.rs[41] = 0; }
    for (int s = 0; s < 2; s++) {
        memcpy(rs_.tss[s], tss_all[s], 128);
        rs_.tss[s][11] = s | (tss_all[s][11] & 0xffff0000u); /* conv_verts already picked the coordinate set; keep the generation mode (c370) */
    }
    /* stage 1 texture coordinates come from the second slot of RVert */
    rs_.tss[1][11] = 1 | (tss_all[1][11] & 0xffff0000u);
    rs_.nlights = 0;
    for (int k = 0; k < 8 && rs_.nlights < 4; k++) if (lights[k].enabled) {
        const uint8_t *L = lights[k].raw; float fl[25]; memcpy(fl, L + 4, 96); uint32_t type; memcpy(&type, L, 4);
        int n = rs_.nlights++; rs_.light[n].type = (int)type;
        memcpy(rs_.light[n].diffuse, fl, 16); memcpy(rs_.light[n].specular, fl + 4, 16); memcpy(rs_.light[n].ambient, fl + 8, 16);
        memcpy(rs_.light[n].pos, fl + 12, 12); memcpy(rs_.light[n].dir, fl + 15, 12); rs_.light[n].range = fl[18];
        rs_.light[n].att0 = fl[20]; rs_.light[n].att1 = fl[21]; rs_.light[n].att2 = fl[22];
    }
    }
    for (int s = 0; s < 2; s++) { uint32_t t = stage_tex[s]; if (t) surf_upload(t); rs_.tex[s] = t ? R32(t + S_HID) : 0; }
    float f[6]; memcpy(f, viewport_raw + 16, 8);
    uint32_t vx, vy, vw, vh; memcpy(&vx, viewport_raw, 4); memcpy(&vy, viewport_raw + 4, 4); memcpy(&vw, viewport_raw + 8, 4); memcpy(&vh, viewport_raw + 12, 4);
    rs_.vp_x = (float)vx; rs_.vp_y = (float)vy; rs_.vp_w = (float)vw; rs_.vp_h = (float)vh; rs_.vp_minz = f[0]; rs_.vp_maxz = f[1];
    rs_.rs[28] = rstate[28];   /* Restore fog before the per-draw target preview override. */
    rs_.shp[0] = 0;   /* c429: sun shadow receive is set per draw by shadow_draw */
    lb_maybe_flush();   /* c505: laser beams before the HUD */
}
static void rg_bind_target(uint32_t s);
static void cap_draw(const char *what, int prim, uint32_t fvf, const RVert *v, int nv, int ni);
static void cap_hud_quad(uint32_t caller, const RVert *v, int nv, int ni);
static void cap_sun(int skipped);   /* c487 */
static void dev_target(uint32_t dv) { uint32_t t = dv ? R32(dv + 16) : 0; if (t != cur_rt) rg_bind_target(t); }
static int rg_target_ok(void) {
    if (surf_is_screen(cur_rt)) { st_draw_screen++; st_draw_screen_total++; } else { st_draw_tex++; last_tex_rt = cur_rt; }
    return r_active();
}

/* census: first time each (call, fvf, primitive) appears */
static void draw_census(const char *what, uint32_t prim, uint32_t fvf, int n) {
    static uint32_t seen[128][3]; static int ns;
    for (int i = 0; i < ns; i++) if (seen[i][0] == (uint32_t)(uintptr_t)what && seen[i][1] == fvf && seen[i][2] == prim) return;
    if (ns < 128) { seen[ns][0] = (uint32_t)(uintptr_t)what; seen[ns][1] = fvf; seen[ns][2] = prim; ns++;
        fprintf(stderr, "[d3d] first %s prim %u fvf %08x (%d vertices) target %s\n", what, prim, fvf, n, surf_is_screen(cur_rt) ? "screen" : "texture"); }
}

static uint16_t *idx_h; static int idx_cap;
#include "shadow.inc"   /* c425: sun shadows (phase 1: probe) */
#include "laserbeam.inc"   /* c505 */
#include "rain.inc"   /* c611: enhanced rain */
static const uint16_t *conv_idx(uint32_t p, int n) {
    if (n > idx_cap) { idx_cap = n * 2; idx_h = realloc(idx_h, idx_cap * 2); }
    memcpy(idx_h, GP(p), (size_t)n * 2); return idx_h;
}
DEF(rg_DrawPrimitive) { TR("DrawPrimitive dev %08x target %08x n %u", ARG(0), R32(ARG(0) + 16), ARG(4)); dev_target(ARG(0)); uint32_t prim = ARG(1), fvf = ARG(2), v = ARG(3); int n = (int)ARG(4);
    draw_census("DrawPrimitive", prim, fvf, n);
    if (rg_target_ok() && (prof_t0 = r_now_ms(), prof_up0 = prof_upload_ms, 1) && n > 0) { RVert *hv = conv_verts(fvf, v, 0, n); rg_prepare(); cap_draw("DP", (int)prim, fvf, hv, n, 0); if (lb_eat(hv, n)) { cap_sun(1); } else { int sk_ = shadow_draw(hv, n, (int)prim, NULL, 0, surf_is_screen(cur_rt)); cap_sun(sk_); if (!sk_) timed_draw(&rs_, (int)prim, hv, n, NULL, 0); }   /* c507: laser trail cards -> one textured beam */ }
    RET_STD(6, DD_OK); }
DEF(rg_DrawIndexedPrimitive) { TR("DrawIndexedPrimitive dev %08x target %08x nv %u ni %u", ARG(0), R32(ARG(0) + 16), ARG(4), ARG(6)); dev_target(ARG(0)); uint32_t prim = ARG(1), fvf = ARG(2), v = ARG(3); int nv = (int)ARG(4); uint32_t ix = ARG(5); int ni = (int)ARG(6);
    draw_census("DrawIndexedPrimitive", prim, fvf, nv);
    if (rg_target_ok() && (prof_t0 = r_now_ms(), prof_up0 = prof_upload_ms, 1) && nv > 0 && ni > 0) { RVert *hv = conv_verts(fvf, v, 0, nv); const uint16_t *hi = conv_idx(ix, ni); rg_prepare(); dump_draw(hv, nv); cap_draw("DIP", (int)prim, fvf, hv, nv, ni); cap_hud_quad(R32(C->esp), hv, nv, ni); if (lb_eat(hv, nv)) { cap_sun(1); } else { int sk_ = shadow_draw(hv, nv, (int)prim, hi, ni, surf_is_screen(cur_rt)); cap_sun(sk_); if (!sk_) timed_draw(&rs_, (int)prim, hv, nv, hi, ni); }   /* c507 */ }
    RET_STD(8, DD_OK); }
DEF(rg_DrawPrimitiveVB) { TR("DrawPrimitiveVB"); dev_target(ARG(0)); uint32_t prim = ARG(1), vb = ARG(2), start = ARG(3); int n = (int)ARG(4);
    uint32_t fvf = R32(vb + 24); draw_census("DrawPrimitiveVB", prim, fvf, n);
    int on, od, os, ot[8], tsz[8], nt; uint32_t stride = fvf_layout(fvf, &on, &od, &os, ot, tsz, &nt);
    if (rg_target_ok() && (prof_t0 = r_now_ms(), prof_up0 = prof_upload_ms, 1) && n > 0) { RVert *hv = conv_verts(fvf, R32(vb + 16) + start * stride, stride, n); rg_prepare(); cap_draw("DPVB", (int)prim, fvf, hv, n, 0); if (!rn_eat(hv, n, (int)prim, surf_is_screen(cur_rt))) timed_draw(&rs_, (int)prim, hv, n, NULL, 0); }   /* c614: rain also through vertex buffers */
    RET_STD(6, DD_OK); }
DEF(rg_DrawIndexedPrimitiveVB) { TR("DrawIndexedPrimitiveVB"); dev_target(ARG(0)); uint32_t prim = ARG(1), vb = ARG(2), start = ARG(3); int nv = (int)ARG(4); uint32_t ix = ARG(5); int ni = (int)ARG(6);
    uint32_t fvf = R32(vb + 24); draw_census("DrawIndexedPrimitiveVB", prim, fvf, nv);
    int on, od, os, ot[8], tsz[8], nt; uint32_t stride = fvf_layout(fvf, &on, &od, &os, ot, tsz, &nt);
    if (rg_target_ok() && (prof_t0 = r_now_ms(), prof_up0 = prof_upload_ms, 1) && nv > 0 && ni > 0) { RVert *hv = conv_verts(fvf, R32(vb + 16) + start * stride, stride, nv); const uint16_t *hi = conv_idx(ix, ni);
        rg_prepare(); cap_draw("DIPVB", (int)prim, fvf, hv, nv, ni); if (!rn_eat(hv, nv, (int)prim, surf_is_screen(cur_rt))) timed_draw(&rs_, (int)prim, hv, nv, hi, ni); }   /* c614 */
    RET_STD(8, DD_OK); }
DEF(rg_DrawPrimitiveStrided) { draw_census("DrawPrimitiveStrided", ARG(1), ARG(2), (int)ARG(4)); RET_STD(6, DD_OK); }
DEF(rg_DrawIndexedPrimitiveStrided) { draw_census("DrawIndexedPrimitiveStrided", ARG(1), ARG(2), (int)ARG(4)); RET_STD(8, DD_OK); }

/* ---- device state ---- */
static int sb_rec; static void sb_add(int kind, int a, int b, uint32_t v, const float *m);
static float *xf_slot(uint32_t t);
DEF(rg_SetTransform) { uint32_t t = ARG(1); float *dst = xf_slot(t);
    if (dst) { if (sb_rec) sb_add(3 /* SB_XF */, 0, (int)t, 0, (const float *)GP(ARG(2))); else memcpy(dst, GP(ARG(2)), 64); } RET_STD(3, DD_OK); }
DEF(rg_GetTransform) { uint32_t t = ARG(1); float id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const float *s = xf_slot(t); if (!s) s = id; memcpy(GP(ARG(2)), s, 64); RET_STD(3, DD_OK); }
static void mat_mul(float *r, const float *a, const float *b) { float t[16]; for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) {
    float s = 0; for (int k = 0; k < 4; k++) s += a[i * 4 + k] * b[k * 4 + j]; t[i * 4 + j] = s; } memcpy(r, t, 64); }
DEF(rg_MultiplyTransform) { uint32_t t = ARG(1); float *dst = xf_slot(t);
    if (dst) { float m[16]; memcpy(m, GP(ARG(2)), 64); mat_mul(dst, m, dst); } RET_STD(3, DD_OK); }
DEF(rg_SetViewport) { memcpy(viewport_raw, GP(ARG(1)), 24); RET_STD(2, DD_OK); }
DEF(rg_GetViewport) { memcpy(GP(ARG(1)), viewport_raw, 24); RET_STD(2, DD_OK); }
DEF(rg_SetMaterial) { float m[17]; memcpy(m, GP(ARG(1)), 68); memcpy(rs_.mat_diffuse, m, 16); memcpy(rs_.mat_ambient, m + 4, 16);
    memcpy(rs_.mat_specular, m + 8, 16); memcpy(rs_.mat_emissive, m + 12, 16); rs_.mat_power = m[16]; RET_STD(2, DD_OK); }
DEF(rg_GetMaterial) { float m[17]; memcpy(m, rs_.mat_diffuse, 16); memcpy(m + 4, rs_.mat_ambient, 16); memcpy(m + 8, rs_.mat_specular, 16);
    memcpy(m + 12, rs_.mat_emissive, 16); m[16] = rs_.mat_power; memcpy(GP(ARG(1)), m, 68); RET_STD(2, DD_OK); }
DEF(rg_SetLight) { uint32_t i = ARG(1); if (i < 8) { memcpy(lights[i].raw, GP(ARG(2)), 104); rg_gen++; } RET_STD(3, DD_OK); }
DEF(rg_GetLight) { uint32_t i = ARG(1); if (i < 8) memcpy(GP(ARG(2)), lights[i].raw, 104); else memset(GP(ARG(2)), 0, 104); RET_STD(3, DD_OK); }
DEF(rg_LightEnable) { uint32_t i = ARG(1); if (i < 8) { lights[i].enabled = ARG(2) != 0; rg_gen++; } RET_STD(3, DD_OK); }
DEF(rg_GetLightEnable) { uint32_t i = ARG(1); W32(ARG(2), i < 8 ? lights[i].enabled : 0); RET_STD(3, DD_OK); }
/* state blocks (IDirect3DDevice7 Begin/End/Apply/Capture/Create/DeleteStateBlock): while recording, Set* calls are stored,
   not applied (D3D7 semantics); Apply replays them; Capture refreshes the stored values from the current state. */
enum { SB_RS, SB_TSS, SB_TEX, SB_XF };
typedef struct { uint8_t kind, a; uint16_t b; uint32_t v; float m[16]; } SBOp;
typedef struct { int used; int n, cap; SBOp *op; } SBlock;
static SBlock sblocks[256]; static int sb_rec;   /* recording into sblocks[sb_rec] when > 0 */
static void sb_add(int kind, int a, int b, uint32_t v, const float *m) {
    SBlock *s = &sblocks[sb_rec];
    for (int i = 0; i < s->n; i++) if (s->op[i].kind == kind && s->op[i].a == a && s->op[i].b == b) { s->op[i].v = v; if (m) memcpy(s->op[i].m, m, 64); return; }
    if (s->n == s->cap) { s->cap = s->cap ? s->cap * 2 : 32; s->op = realloc(s->op, s->cap * sizeof(SBOp)); }
    SBOp *o = &s->op[s->n++]; o->kind = (uint8_t)kind; o->a = (uint8_t)a; o->b = (uint16_t)b; o->v = v; if (m) memcpy(o->m, m, 64);
}
static int sb_new(void) { for (int k = 1; k < 256; k++) if (!sblocks[k].used) { sblocks[k].used = 1; sblocks[k].n = 0; return k; } return 0; }
static float *xf_slot(uint32_t t) { return t == 1 ? rs_.world : t == 2 ? rs_.view : t == 3 ? rs_.proj : t == 16 ? rs_.texm[0] : t == 17 ? rs_.texm[1] : NULL; }
static void tex_set(uint32_t s, uint32_t t) {
    if (s >= 8) return; if (t && R32(t + 8) != IF_DDS7) t = 0;
    if (t) W32(t + 4, R32(t + 4) + 1);
    uint32_t old = stage_tex[s]; stage_tex[s] = t;
    if (old) { uint32_t r = R32(old + 4); if (r) { W32(old + 4, --r); if (!r) com_destroy(old); } }
}
DEF(rg_SetRenderState) { uint32_t k = ARG(1), v = ARG(2);
    if (k == 15 || k == 24 || k == 25) { static int n; if (n++ < 40) fprintf(stderr, "[atest] dev %08x %s = %u (current device slot %08x, target %s)\n", ARG(0), k == 15 ? "ALPHATESTENABLE" : k == 24 ? "ALPHAREF" : "ALPHAFUNC", v, cur_state_dev, surf_is_screen(cur_rt) ? "screen" : "texture"); }   /* c411 */
    if (k < 256) { if (sb_rec) sb_add(SB_RS, 0, (int)k, v, NULL); else if (rstate[k] != v) { rstate[k] = v; rg_gen++; } } RET_STD(3, DD_OK); }
DEF(rg_BeginStateBlock) { sb_rec = sb_new(); { static int n; if (n++ < 5) fprintf(stderr, "[d3d] BeginStateBlock -> %d\n", sb_rec); } RET_STD(1, DD_OK); }
DEF(rg_EndStateBlock) { W32(ARG(1), (uint32_t)sb_rec); sb_rec = 0; RET_STD(2, DD_OK); }
DEF(rg_ApplyStateBlock) { uint32_t h = ARG(1); { static int n; if (n++ < 5) fprintf(stderr, "[d3d] ApplyStateBlock %u (%d ops)\n", h, h < 256 ? sblocks[h].n : -1); } if (h && h < 256 && sblocks[h].used) { SBlock *s = &sblocks[h]; rg_gen++;
    for (int i = 0; i < s->n; i++) { SBOp *o = &s->op[i];
        if (o->kind == SB_RS) rstate[o->b] = o->v;
        else if (o->kind == SB_TSS) { tss_all[o->a][o->b] = o->v; if (o->b == 12) { tss_all[o->a][13] = o->v; tss_all[o->a][14] = o->v; } }
        else if (o->kind == SB_TEX) tex_set(o->a, o->v);
        else if (o->kind == SB_XF) { float *d = xf_slot(o->b); if (d) memcpy(d, o->m, 64); } } }
    RET_STD(2, DD_OK); }
DEF(rg_CaptureStateBlock) { uint32_t h = ARG(1); if (h && h < 256 && sblocks[h].used) { SBlock *s = &sblocks[h];
    for (int i = 0; i < s->n; i++) { SBOp *o = &s->op[i];
        if (o->kind == SB_RS) o->v = rstate[o->b]; else if (o->kind == SB_TSS) o->v = tss_all[o->a][o->b];
        else if (o->kind == SB_TEX) o->v = stage_tex[o->a]; else if (o->kind == SB_XF) { float *d = xf_slot(o->b); if (d) memcpy(o->m, d, 64); } } }
    RET_STD(2, DD_OK); }
DEF(rg_DeleteStateBlock) { uint32_t h = ARG(1); if (h && h < 256) { sblocks[h].used = 0; sblocks[h].n = 0; } RET_STD(2, DD_OK); }
DEF(rg_CreateStateBlock) {   /* type 1 all, 2 pixel, 3 vertex: snapshot of the current values */
    int h = sb_new(), save = sb_rec; sb_rec = h; uint32_t ty = ARG(1);
    if (h) { for (int k = 0; k < 256; k++) if (rstate[k] || k == 7) sb_add(SB_RS, 0, k, rstate[k], NULL);
        if (ty != 3) for (int s = 0; s < 8; s++) { for (int k = 1; k < 32; k++) sb_add(SB_TSS, s, k, tss_all[s][k], NULL); sb_add(SB_TEX, s, 0, stage_tex[s], NULL); }
        if (ty != 2) for (int t = 1; t <= 3; t++) sb_add(SB_XF, 0, t, 0, xf_slot(t)); }
    sb_rec = save; W32(ARG(2), (uint32_t)h); RET_STD(3, DD_OK); }

DEF(rg_SetTexture) { uint32_t s = ARG(1), t = ARG(2); if (s < 8) { if (sb_rec) sb_add(SB_TEX, (int)s, 0, t, NULL); else tex_set(s, t); } RET_STD(3, DD_OK); }
DEF(rg_GetTexture) { uint32_t s = ARG(1), t = s < 8 ? stage_tex[s] : 0; if (t) W32(t + 4, R32(t + 4) + 1); W32(ARG(2), t); RET_STD(3, DD_OK); }
DEF(rg_SetTextureStageState) { uint32_t s = ARG(1), k = ARG(2), v = ARG(3);
    if (s < 8 && k < 32) { if (sb_rec) sb_add(SB_TSS, (int)s, (int)k, v, NULL); else { tss_all[s][k] = v; if (k == 12) { tss_all[s][13] = v; tss_all[s][14] = v; } rg_gen++; } } RET_STD(4, DD_OK); }
DEF(rg_GetTextureStageState) { uint32_t s = ARG(1), k = ARG(2); W32(ARG(3), (s < 8 && k < 32) ? tss_all[s][k] : 0); RET_STD(4, DD_OK); }
DEF(rg_Clear) { dev_target(ARG(0)); uint32_t n = ARG(1), rects = ARG(2), fl = ARG(3), col = ARG(4); float z; uint32_t zr = ARG(5); memcpy(&z, &zr, 4);
    TR("Clear flags %x", fl); (void)n; (void)rects; st_clear++; { static int nc; if (nc < 4) { nc++; fprintf(stderr, "[render] Clear flags %x colour %08x z %g\n", fl, col, z); } }
    if (r_active()) r_clear(fl, col, z, 0, NULL); RET_STD(7, DD_OK); }
static void rg_bind_target(uint32_t s) {
    cur_rt = s; if (!r_active()) return;
    if (!s || surf_is_screen(s)) { r_set_target(0, 0, 0); return; }
    if (!R32(s + S_HID)) { uint32_t id = r_tex_new(); W32(s + S_HID, id); }
    W32(s + S_ISRT, 1); W32(s + S_DIRTY, 0);
    r_set_target(R32(s + S_HID), (int)R32(s + S_DESC + 12), (int)R32(s + S_DESC + 8));
}
DEF(rg_SetRenderTarget) { uint32_t s = ARG(1); TR("SetRenderTarget dev %08x -> %08x", ARG(0), s); log_surf("SetRenderTarget", s); W32(ARG(0) + 16, s); if (s) W32(s + 4, R32(s + 4) + 1); rg_bind_target(s); RET_STD(3, DD_OK); }
/* F12 frame capture: every draw of the next frame is written to frame_<n>.txt with its state, plus shot_<9000+n>.bmp */
static FILE *cap_f; static int cap_n, cap_draws;
void host_capture_player_heat(uint32_t mech) {
    static int sampled_capture;
    if (!cap_f || sampled_capture == cap_n) return;
    uint32_t manager = R32(mech + 0x400u);
    if (manager < 0x10000u || manager >= 0xf0000000u) return;
    float heat = RF32(manager + 0x4cu), maximum = RF32(manager + 0x50u);
    if (!isfinite(heat) || !isfinite(maximum) || maximum <= 0.0f) return;
    sampled_capture = cap_n;
    fprintf(cap_f, "player heat %.3f / %.3f (%.1f%%), heat latch %08x\n",
            heat, maximum, 100.0f * (heat / maximum), R32(manager + 0x10u));
}
static void cap_hud_quad(uint32_t caller, const RVert *v, int nv, int ni) {
    if (!cap_f || nv != 4 || ni != 6 || !rs_.rhw || rs_.rs[23] != 8 || !surf_is_screen(cur_rt)) return;
    fprintf(cap_f, "       HUD quad caller %08x blend %u %u/%u texture-alpha %u/%u/%u",
            caller, rs_.rs[27], rs_.rs[19], rs_.rs[20], rs_.tss[0][4], rs_.tss[0][5], rs_.tss[0][6]);
    for (int i = 0; i < 4; ++i)
        fprintf(cap_f, " [%g %g uv %.5f %.5f diffuse %08x]", v[i].x, v[i].y,
                v[i].u0, v[i].v0, v[i].diffuse);
    fputc('\n', cap_f);
}

static void cap_tex(int s) {
    uint32_t t = stage_tex[s]; if (!t) { fprintf(cap_f, " t%d -", s); return; }
    uint32_t pf = t + S_DESC + 72, pff = R32(pf + 4);
    fprintf(cap_f, " t%d %ux%u %s%u a%08x ck%d rt%d", s, R32(t + S_DESC + 12), R32(t + S_DESC + 8), (pff & 4) ? "fourcc" : "bpp", (pff & 4) ? R32(pf + 8) : R32(pf + 12),
            (pff & 1) ? R32(pf + 28) : 0, (R32(t + S_DESC + 4) & DDSD_CKSRCBLT) != 0, R32(t + S_ISRT));
}
static void cap_draw(const char *what, int prim, uint32_t fvf, const RVert *v, int nv, int ni) {
    if (!cap_f) return;
    float mn[4] = {1e30f, 1e30f, 1e30f, 1e30f}, mx[4] = {-1e30f, -1e30f, -1e30f, -1e30f};
    for (int i = 0; i < nv; i++) { const float *p = &v[i].x; float q[4] = {p[0], p[1], p[2], v[i].w}; for (int k = 0; k < 4; k++) { if (q[k] < mn[k]) mn[k] = q[k]; if (q[k] > mx[k]) mx[k] = q[k]; } }
    fprintf(cap_f, "%4d %s prim %d nv %d ni %d fvf %x tgt %s %ux%u | z %u/%u/%u blend %u %u/%u atest %u ref %u fn %u cull %u fog %u col %08x zbias %u ck %u spec %u light %u shade %u |",
        cap_draws++, what, prim, nv, ni, fvf, surf_is_screen(cur_rt) ? "screen" : "tex", cur_rt ? R32(cur_rt + S_DESC + 12) : 0, cur_rt ? R32(cur_rt + S_DESC + 8) : 0,
        rstate[7], rstate[14], rstate[23], rstate[27], rstate[19], rstate[20], rstate[15], rstate[24], rstate[25], rstate[22], rstate[28], rstate[34], rstate[47], rstate[41], rstate[29], rstate[137], rstate[9]);
    for (int s = 0; s < 2; s++) fprintf(cap_f, " st%d %u %u %u / %u %u %u tci %u addr %u %u filt %u %u %u", s, tss_all[s][1], tss_all[s][2], tss_all[s][3], tss_all[s][4], tss_all[s][5], tss_all[s][6], tss_all[s][11], tss_all[s][13], tss_all[s][14], tss_all[s][16], tss_all[s][17], tss_all[s][18]);
    fprintf(cap_f, " tf %08x |", rstate[60]); cap_tex(0); cap_tex(1);
    if (nv) fprintf(cap_f, " | x %.1f..%.1f y %.1f..%.1f z %.4f..%.4f w %.4f..%.4f v0 dif %08x spe %08x uv %.3f %.3f",
        mn[0], mx[0], mn[1], mx[1], mn[2], mx[2], mn[3], mx[3], v[0].diffuse, v[0].specular, v[0].u0, v[0].v0);
    fputc('\n', cap_f);
}
/* c487: frame capture - after each DP / DIP line, how the sun shadow treated it: "sun recv" (shadow receiver), "sun -" (drawn
   without the shadow), "sun skip" (not drawn: hidden blob shadow / repeated mark), plus shape (MLR shape being drawn, eye = at
   the camera: cockpit cage / sky) */
static void cap_sun(int skipped) { if (!cap_f) return;
    fprintf(cap_f, "       sun %s shape %d eye %d\n", skipped ? "skip" : rs_.shp[0] > 0 ? "recv" : "-", ci_cur >= 0, ci_cur_eye()); }
static void cap_frame_end(void) {   /* called just before a real present */
    if (cap_f) { fclose(cap_f); cap_f = NULL; r_shot(9000 + cap_n); fprintf(stderr, "[render] F12 capture %d written (%d draws)\n", cap_n, cap_draws); }
    int auto_cap = 0;
    {   /* c378: MW4X64_AUTOCAPTURE=1 takes the F12 capture by itself 15 s and 30 s into the first mission (game screen >= 1024 wide) */
        static int on = -1; static unsigned n; if (on < 0) { const char *e = getenv("MW4X64_AUTOCAPTURE"); on = e && *e == '1'; }
        if (on && r_width() >= 1024) { n++; if (n == 900 || n == 1800) { auto_cap = 1; fprintf(stderr, "[render] automatic frame capture (mission frame %u)\n", n); } } }
    if (r_capture_requested() || auto_cap) { char fn[600]; cap_n++; snprintf(fn, sizeof fn, "%s/frame_%d.txt", r_out_dir(), cap_n); cap_f = fopen(fn, "w"); cap_draws = 0;
        if (cap_f) fprintf(cap_f, "frame capture %d: index call prim nv ni fvf target | renderstates | stages: colorop arg1 arg2 / alphaop arg1 arg2, texcoord, address u v, filter mag min mip | textures | vertex ranges\n", cap_n); }
}
static int st_present_ever;
static double st_fr_max; static uint32_t st_fr_slow;   /* c374: worst frame and frames slower than 25 ms */
static void present_now(void);
/* c371: system-memory render targets (DDSCAPS_SYSTEMMEMORY 0x800 + 3DDEVICE + TEXTURE: the articulated-shadow device,
   0x44f0b0). The game keeps the surface pointer from one Lock at creation (0x7f7d5c), clears those pixels with the CPU
   before each shadow (0x44f2a0), draws with the device and then copies the pixels with the CPU into the shadow texture
   (0x44f480). On the GPU the drawing never reached that memory, so the shadow texture stayed empty. Now BeginScene
   uploads the CPU pixels to the GPU target (picks up the CPU clear) and EndScene reads the drawing back into them. */
static uint32_t st_sysrt_sync; static void surf_readback(uint32_t o); static void surf_readback_slot(uint32_t o, int slot); static uint8_t *rb_buf; static int sysrt_idx;
static int sysrt_on = -1;   /* c379: on by default (user confirmed articulated shadows work); MW4X64_SHADOWS=0 turns it off */
static int sysrt_of(uint32_t dv, uint32_t *t) { *t = dv ? R32(dv + 16) : 0;
    if (sysrt_on < 0) { const char *e = getenv("MW4X64_SHADOWS"); sysrt_on = !(e && *e == '0'); fprintf(stderr, "[render] articulated shadow sync %s (MW4X64_SHADOWS=0 turns it off)\n", sysrt_on ? "ON" : "off"); }
    if (!sysrt_on) return 0;
    return *t && R32(*t + 8) == IF_DDS7 && !surf_is_screen(*t) && (surf_caps(*t) & 0x800) && R32(*t + S_MEM) && r_active(); }
DEF(rg_BeginScene) { static uint32_t seen[8];
    st_scenes++; uint32_t d = ARG(0); int k; for (k = 0; k < (int)st_devs_used && k < 8; k++) if (seen[k] == d) break;
    if (k == (int)st_devs_used && k < 8) { seen[k] = d; st_devs_used++; }
    uint32_t t; if (sysrt_of(d, &t)) {
        uint32_t keep = cur_rt;   /* c379: the game clears these pixels to 0 with the CPU (0x44f2a0): clear on the GPU instead of uploading them */
        rg_bind_target(t); r_clear(3, 0, 1.0f, 0, NULL); if (keep != t) rg_bind_target(keep);
        { static int n; if (n++ < 4) fprintf(stderr, "[render] system-memory render target %08x %ux%u: CPU pixels -> GPU at BeginScene, back at EndScene (shadow device)\n", t, R32(t + S_DESC + 12), R32(t + S_DESC + 8)); } }
    RET_STD(1, DD_OK); }
DEF(rg_EndScene) { TR("EndScene dev %08x", ARG(0)); if (surf_is_screen(cur_rt)) shadow_frame_end(frames_drawn); frames_drawn++; host_last_frame_ms = r_now_ms(); if (frames_drawn == 90) input_reactivate();
    {   /* c373: shadow mode. Articulated shadows (2) render every caster - trees too - on the shadow device (~25 extra scenes
           per frame in forests) but do not show yet, so the default is simple shadows (1). MW4X64_SHADOWMODE=2 / 1 / 0 picks one. */
        static int want = -2, game_mode = -1; if (want == -2) { const char *e = getenv("MW4X64_SHADOWMODE"); want = e ? atoi(e) : -1; if (want > 2) want = -1;   /* c379: default = the game's own setting */
            if (want >= 0) fprintf(stderr, "[render] shadow mode forced to %d (MW4X64_SHADOWMODE; 0 none, 1 simple, 2 articulated)\n", want);
            else fprintf(stderr, "[render] shadow mode from the game's options: %u (MW4X64_SHADOWMODE=0/1/2 overrides)\n", R32(0x78a334)); }
        /* c432: while the sun shadows are on the game's shadows are off (mode 0); switched back (Ctrl+F12) they get the game's own setting again */
        uint32_t cur = R32(0x78a334);
        if (game_mode < 0 && cur <= 2) game_mode = (int)cur;
        int w = want >= 0 ? want : sun_on() ? 0 : game_mode;
        if (!sun_on() && want < 0 && cur <= 2 && cur != 0) game_mode = (int)cur;   /* follows the options while the game's shadows are in use */
        if (w >= 0 && cur != (uint32_t)w && cur <= 2) W32(0x78a334, (uint32_t)w); }
    { uint32_t t; if (sysrt_of(ARG(0), &t) && R32(t + S_ISRT)) {
        static int lag = -1; if (lag < 0) { const char *e = getenv("MW4X64_SHADOWLAG"); lag = !(e && *e == '0'); }
        if (lag && sysrt_idx < 64) surf_readback_slot(t, sysrt_idx++); else surf_readback(t);   /* c379: no GPU stall per shadow caster */
        st_sysrt_sync++;
        static int nd; if (nd < 4 && rb_buf) { nd++;   /* c372: the first shadow pictures as drawn, for checking */
            int w = (int)R32(t + S_DESC + 12), h = (int)R32(t + S_DESC + 8); char fn[512]; snprintf(fn, sizeof fn, "%s/shadow_%d.bmp", r_out_dir(), nd); FILE *f = fopen(fn, "wb");
            if (f) { uint32_t sz = 54 + w * h * 4; uint8_t hd[54] = {'B', 'M'}; memcpy(hd + 2, &sz, 4); uint32_t v = 54; memcpy(hd + 10, &v, 4); v = 40; memcpy(hd + 14, &v, 4);
                memcpy(hd + 18, &w, 4); int nh = -h; memcpy(hd + 22, &nh, 4); hd[26] = 1; hd[28] = 32; fwrite(hd, 1, 54, f);
                for (size_t i = 0; i < (size_t)w * h; i++) { uint8_t p[4] = {rb_buf[4 * i + 2], rb_buf[4 * i + 1], rb_buf[4 * i], 255}; fwrite(p, 1, 4, f); }
                fclose(f); fprintf(stderr, "[render] shadow picture %d saved: %s\n", nd, fn); } } } }
    if (frames_drawn % 100 == 1) com_check(frames_drawn);   /* c369 */
    if (frames_drawn % 100 == 2) { extern void gheap_check(uint32_t frame); gheap_check(frames_drawn); }   /* c398: MW4X64_HEAPCHECK=1 */
    if (frames_drawn % 100 == 1) { fprintf(stderr, "[d3d] frame %u (heap top %08x) draws to screen %u / texture %u, presents %u, 2D copies %u, clears %u\n",
        frames_drawn, gheap_top(), st_draw_screen, st_draw_tex, st_present, st_blit, st_clear); uint32_t npres = st_present; st_draw_screen = st_draw_tex = st_present = st_blit = st_clear = 0;
        { double now = r_now_ms(), span = prof_last_ms ? now - prof_last_ms : 0, wait = r_take_wait_ms(); prof_last_ms = now;
          double nf = npres ? (double)npres : 100.0;   /* c371: per shown frame (a frame has several scenes when shadows are drawn) */
          if (span > 0) fprintf(stderr, "[perf] last %u shown frames: %.1f ms per frame (%.0f fps) = game code %.1f + draws %.1f (%.0f calls) + texture uploads %.1f (%.2f MB) + present/frame cap %.1f; game Sleep %u calls %u ms; worst frame %.0f ms, %u frames over 25 ms\n",
              (unsigned)nf, span / nf, nf * 1000.0 / span, (span - prof_draw_ms - prof_upload_ms - wait) / nf, prof_draw_ms / nf, prof_draws / nf, prof_upload_ms / nf, prof_upload_bytes / 1048576.0 / nf, wait / nf, st_guest_sleeps, st_guest_sleep_ms, st_fr_max, st_fr_slow); st_guest_sleeps = st_guest_sleep_ms = 0; st_fr_max = 0; st_fr_slow = 0;
          prof_draw_ms = prof_upload_ms = 0; prof_upload_bytes = 0; prof_draws = 0; }
        fprintf(stderr, "[d3d]   render-target locks %u (read back %u), devices used %u, scenes %u, shadow mode %u, shadow syncs %u\n", st_rt_lock, st_rt_readback, st_devs_used, st_scenes, R32(0x78a334), st_sysrt_sync); st_rt_lock = st_rt_readback = st_devs_used = st_scenes = st_sysrt_sync = 0; 
        { static uint32_t lastpeek; fprintf(stderr, "[input] last 100 frames: events %u, posted msgs %u, PeekMessage %u, GetCursorPos %u, Get(Async)KeyState %u, DirectInput reads %u, cursor %d,%d, game key ring w/r %u/%u\n",
          st_in_events, st_posted, frames - lastpeek, st_in_cursor, st_in_keys, st_in_di, in_mx_x, in_mx_y, R32(0x7ebf48), R32(0x7ebf4c)); lastpeek = frames; st_in_events = st_posted = st_in_cursor = st_in_keys = st_in_di = 0; } }
    /* safety net: if the game shows its frames some way we do not catch yet, present at the end of the scene */
    /* (only until the game has presented once: a frame can contain several scenes - e.g. the target view rendered
       into a texture - and presenting at their EndScene showed half-drawn frames: heavy flashing) */
    if (st_present_ever) frames_without_present = 0;
    else if (!presented_this_frame) { if (++frames_without_present >= 2 && r_active()) {
            /* nothing reached the screen: show the render-target texture the game drew into last, stretched to the window */
            if (!st_draw_screen_total && last_tex_rt && R32(last_tex_rt + 8) == IF_DDS7 && R32(last_tex_rt + S_HID)) {
                int32_t sr[4] = {0, 0, (int32_t)R32(last_tex_rt + S_DESC + 12), (int32_t)R32(last_tex_rt + S_DESC + 8)}, dr[4] = {0, 0, 0, 0};
                dr[2] = (int32_t)r_width(); dr[3] = (int32_t)r_height();
                r_set_target(0, 0, 0); r_blit(R32(last_tex_rt + S_HID), sr[2], sr[3], sr, dr, 0);
                { static int once; if (!once) { once = 1; log_surf("nothing presented - showing render target", last_tex_rt); } }
            }
            r_present(); rg_bind_target(cur_rt); } } else frames_without_present = 0;
    presented_this_frame = 0;
    r_pump(); RET_STD(1, DD_OK); }
DEF(rg_Load) { uint32_t dst = ARG(1), pt = ARG(2), src = ARG(3); (void)pt;
    { static int nl; if (nl < 5) { nl++; fprintf(stderr, "[render] Load %08x <- %08x\n", dst, src); } }
    if (dst && src && R32(dst + S_MEM) && R32(src + S_MEM)) {
        uint32_t n = R32(dst + S_DESC + 16) * R32(dst + S_DESC + 8), m = R32(src + S_DESC + 16) * R32(src + S_DESC + 8);
        memcpy(GP(R32(dst + S_MEM)), GP(R32(src + S_MEM)), n < m ? n : m); surf_dirty(dst);
    }
    RET_STD(6, DD_OK); }
DEF(rg_ProcessVertices) { static int n; if (++n <= 3) fprintf(stderr, "[d3d] ProcessVertices used (not implemented)\n"); RET_STD(8, DD_OK); }

/* ---- surfaces ---- */
/* c370: a surface the GPU rendered into is copied back into its guest pixels when the game locks it, and a
   writing lock hands the pixels back to the CPU (uploaded again on next use) */
static int surf_fmt(uint32_t o, int *bytes, int *sh, int *bt);
static size_t rb_cap;
static void surf_readback_slot(uint32_t o, int slot);
static void surf_readback(uint32_t o) { surf_readback_slot(o, -1); }
/* c401: RGBA8 -> 16-bit with SSE2, 8 pixels per step (shadow read-backs were ~10 % of a frame in fights) */
#include <emmintrin.h>
static inline void conv16_sse(uint16_t *p2, const uint8_t *q, int w, const int *sh, const int *bt, int ash, int abt) {
    int x = 0;
    __m128i m[4], cr[4], cl[4]; int nch = abt ? 4 : 3;
    for (int k = 0; k < 4; k++) { int b = k < 3 ? bt[k] : abt, s = k < 3 ? sh[k] : ash; m[k] = _mm_set1_epi32(b ? (1 << b) - 1 : 0); cr[k] = _mm_cvtsi32_si128(8 * k + 8 - b); cl[k] = _mm_cvtsi32_si128(s); }
    const __m128i bias32 = _mm_set1_epi32(0x8000), bias16 = _mm_set1_epi16((short)0x8000);
    for (; x + 8 <= w; x += 8) {
        __m128i a = _mm_loadu_si128((const __m128i *)(q + 4 * x)), b = _mm_loadu_si128((const __m128i *)(q + 4 * x + 16)), va = _mm_setzero_si128(), vb = _mm_setzero_si128();
        for (int k = 0; k < nch; k++) { va = _mm_or_si128(va, _mm_sll_epi32(_mm_and_si128(_mm_srl_epi32(a, cr[k]), m[k]), cl[k])); vb = _mm_or_si128(vb, _mm_sll_epi32(_mm_and_si128(_mm_srl_epi32(b, cr[k]), m[k]), cl[k])); }
        __m128i r = _mm_add_epi16(_mm_packs_epi32(_mm_sub_epi32(va, bias32), _mm_sub_epi32(vb, bias32)), bias16);
        _mm_storeu_si128((__m128i *)(p2 + x), r); }
    for (; x < w; x++) { const uint8_t *qq = q + 4 * x; uint32_t v = (uint32_t)(qq[0] >> (8 - bt[0])) << sh[0] | (uint32_t)(qq[1] >> (8 - bt[1])) << sh[1] | (uint32_t)(qq[2] >> (8 - bt[2])) << sh[2]; if (abt) v |= (uint32_t)(qq[3] >> (8 - abt)) << ash; p2[x] = (uint16_t)v; }
}
static void surf_readback_slot(uint32_t o, int slot) {
    int bytes, sh[3], bt[3]; if (!surf_fmt(o, &bytes, sh, bt)) return;
    int w = (int)R32(o + S_DESC + 12), h = (int)R32(o + S_DESC + 8), pitch = (int)R32(o + S_DESC + 16); uint32_t mem = R32(o + S_MEM), id = R32(o + S_HID);
    if (!mem || !id || w <= 0 || h <= 0) return;
    size_t need = (size_t)w * h * 4; if (need > rb_cap) { rb_cap = need; rb_buf = realloc(rb_buf, need); }
    if (slot >= 0 ? !r_tex_read_lagged(id, slot, w, h, rb_buf) : !r_tex_read(id, w, h, rb_buf)) return;
    uint32_t am = R32(o + S_DESC + 72 + 28) & ((R32(o + S_DESC + 72 + 4) & 1) ? 0xffffffffu : 0); int ash = 0, abt = 0; mask_info(am, &ash, &abt);
    if ((bytes == 2 || bytes == 4) && bt[0] <= 8 && bt[1] <= 8 && bt[2] <= 8 && abt <= 8 && bt[0] && bt[1] && bt[2]) {   /* c397: shadow read-backs (~10 per frame): fixed shifts */
        int r0 = 8 - bt[0], r1 = 8 - bt[1], r2 = 8 - bt[2], ra = 8 - abt;
        for (int y = 0; y < h; y++) { uint8_t *p = GP(mem + (uint32_t)y * pitch); const uint8_t *q = rb_buf + (size_t)y * w * 4;
            if (bytes == 2) conv16_sse((uint16_t *)p, q, w, sh, bt, ash, abt);
            else { uint32_t *p4 = (uint32_t *)p; for (int x = 0; x < w; x++, q += 4) { uint32_t v = (uint32_t)(q[0] >> r0) << sh[0] | (uint32_t)(q[1] >> r1) << sh[1] | (uint32_t)(q[2] >> r2) << sh[2];
                    if (abt) v |= (uint32_t)(q[3] >> ra) << ash; p4[x] = v; } } }
        st_rt_readback++; return;
    }
    for (int y = 0; y < h; y++) { uint8_t *p = GP(mem + (uint32_t)y * pitch); const uint8_t *q = rb_buf + (size_t)y * w * 4;
        for (int x = 0; x < w; x++, p += bytes, q += 4) { uint32_t v = 0; uint32_t ch[4] = {q[0], q[1], q[2], q[3]};
            for (int k = 0; k < 3; k++) v |= (bt[k] >= 8 ? ch[k] << (bt[k] - 8) : ch[k] >> (8 - bt[k])) << sh[k];
            if (abt) v |= (abt >= 8 ? ch[3] << (abt - 8) : ch[3] >> (8 - abt)) << ash;
            if (bytes == 2) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); } else if (bytes == 3) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); } else *(uint32_t *)p = v; } }
    st_rt_readback++;
}
DEF(rg_Lock) { uint32_t o = ARG(0), out = ARG(2);
    if (!R32(o + S_MEM)) { static int n; if (n++ < 10) fprintf(stderr, "[com] Lock on released surface %08x (from %08x)\n", o, R32(C->esp)); RET_STD(5, 0x887601c2u); }   /* DDERR_SURFACELOST */
    if (R32(o + S_ISRT) && !surf_is_screen(o)) { st_rt_lock++; { static int n; if (n++ < 8) fprintf(stderr, "[render] Lock on render-target texture %08x %ux%u flags %x (from %08x)\n", o, R32(o + S_DESC + 12), R32(o + S_DESC + 8), ARG(3), R32(C->esp)); }
        if (r_active()) surf_readback(o);
        if (!(ARG(3) & 0x10)) { W32(o + S_ISRT, 0); } }
    desc_out(out, o); W32(out + 36, R32(o + S_MEM)); W32(out + 4, R32(out + 4) | 0x800);
    if (!(ARG(3) & 0x10)) surf_dirty(o);    /* DDLOCK_READONLY leaves it clean */
    RET_STD(5, DD_OK); }
/* surface DCs: the pixels go to a real GDI memory DC (0x00RRGGBB) and come back on ReleaseDC; alpha bits are kept */
static uint32_t *dc_px; static size_t dc_px_cap;
static int surf_fmt(uint32_t o, int *bytes, int *sh, int *bt) {   /* RGB masks of a 16/24/32-bit surface; 0 if unsupported */
    uint32_t pf = o + S_DESC + 72; int bpp = (int)R32(pf + 12);
    if ((R32(pf + 4) & 4) || (bpp != 16 && bpp != 24 && bpp != 32)) return 0;
    *bytes = bpp / 8; for (int c = 0; c < 3; c++) mask_info(R32(pf + 16 + 4 * c), &sh[c], &bt[c]);
    return bt[0] && bt[1] && bt[2];
}
static uint32_t surf_dc_open(uint32_t o) {
    int bytes, sh[3], bt[3]; if (!surf_fmt(o, &bytes, sh, bt) || !R32(o + S_MEM)) return 0;
    int w = (int)R32(o + S_DESC + 12), h = (int)R32(o + S_DESC + 8), pitch = (int)R32(o + S_DESC + 16); uint32_t mem = R32(o + S_MEM);
    size_t need = (size_t)w * h; if (need > dc_px_cap) { dc_px_cap = need; dc_px = realloc(dc_px, need * 4); }
    for (int y = 0; y < h; y++) { const uint8_t *p = GP(mem + (uint32_t)y * pitch);
        for (int x = 0; x < w; x++, p += bytes) { uint32_t v = bytes == 2 ? (uint32_t)(p[0] | p[1] << 8) : bytes == 3 ? (uint32_t)(p[0] | p[1] << 8 | p[2] << 16) : *(const uint32_t *)p;
            dc_px[(size_t)y * w + x] = chan8(v, sh[0], bt[0]) << 16 | chan8(v, sh[1], bt[1]) << 8 | chan8(v, sh[2], bt[2]); } }
    int host = r_gdi_dc_begin(w, h, dc_px); if (!host) return 0;
    uint32_t hdc = gdi_dc_wrap(host, o); if (!hdc) { r_gdi_dc_end(host, NULL); return 0; }
    { static int n; if (n++ < 6) fprintf(stderr, "[gdi] surface DC %08x for surf %08x %dx%d %d-bit\n", hdc, o, w, h, bytes * 8); }
    return hdc;
}
static void surf_dc_close(uint32_t o, uint32_t hdc) {
    int host = gdi_dc_unwrap(hdc); if (!host) return;
    int bytes, sh[3], bt[3]; if (!surf_fmt(o, &bytes, sh, bt) || !R32(o + S_MEM)) { r_gdi_dc_end(host, NULL); return; }
    int w = (int)R32(o + S_DESC + 12), h = (int)R32(o + S_DESC + 8), pitch = (int)R32(o + S_DESC + 16); uint32_t mem = R32(o + S_MEM);
    size_t need = (size_t)w * h; if (need > dc_px_cap) { dc_px_cap = need; dc_px = realloc(dc_px, need * 4); }
    r_gdi_dc_end(host, dc_px);
    uint32_t rgbmask = R32(o + S_DESC + 72 + 16) | R32(o + S_DESC + 72 + 20) | R32(o + S_DESC + 72 + 24);
    for (int y = 0; y < h; y++) { uint8_t *p = GP(mem + (uint32_t)y * pitch);
        for (int x = 0; x < w; x++, p += bytes) { uint32_t c = dc_px[(size_t)y * w + x], v = 0;
            for (int k = 0; k < 3; k++) { uint32_t ch = (c >> (16 - 8 * k)) & 255; v |= (bt[k] >= 8 ? ch << (bt[k] - 8) : ch >> (8 - bt[k])) << sh[k]; }
            uint32_t old = bytes == 2 ? (uint32_t)(p[0] | p[1] << 8) : bytes == 3 ? (uint32_t)(p[0] | p[1] << 8 | p[2] << 16) : *(uint32_t *)p;
            v = (old & ~rgbmask) | (v & rgbmask);
            if (bytes == 2) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); } else if (bytes == 3) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); } else *(uint32_t *)p = v; } }
    surf_dirty(o);
}
DEF(rg_GetDC) { uint32_t o = ARG(0); surf_dirty(o); uint32_t h = surf_dc_open(o); W32(ARG(1), h ? h : 0x00020002); RET_STD(2, DD_OK); }
DEF(rg_ReleaseDC) { surf_dc_close(ARG(0), ARG(1)); RET_STD(2, DD_OK); }
DEF(rg_SetColorKey) { uint32_t o = ARG(0), fl = ARG(1), k = ARG(2);
    if (fl & 8) { if (k) { W32(o + S_DESC + 64, R32(k)); W32(o + S_DESC + 68, R32(k + 4)); W32(o + S_DESC + 4, R32(o + S_DESC + 4) | DDSD_CKSRCBLT); }
                  else W32(o + S_DESC + 4, R32(o + S_DESC + 4) & ~DDSD_CKSRCBLT); surf_dirty(o); }
    RET_STD(3, DD_OK); }
DEF(rg_GetColorKey) { uint32_t o = ARG(0), fl = ARG(1), k = ARG(2);
    if ((fl & 8) && (R32(o + S_DESC + 4) & DDSD_CKSRCBLT)) { W32(k, R32(o + S_DESC + 64)); W32(k + 4, R32(o + S_DESC + 68)); RET_STD(3, DD_OK); }
    memset(GP(k), 0, 8); RET_STD(3, 0x88760087u); }      /* DDERR_NOCOLORKEY */
static void rect_of(uint32_t o, uint32_t r, int32_t *out) {
    if (r) { out[0] = (int32_t)R32(r); out[1] = (int32_t)R32(r + 4); out[2] = (int32_t)R32(r + 8); out[3] = (int32_t)R32(r + 12); }
    else { out[0] = 0; out[1] = 0; out[2] = (int32_t)R32(o + S_DESC + 12); out[3] = (int32_t)R32(o + S_DESC + 8); }
}
/* CPU copy between surfaces in guest memory (same pixel size), nearest-neighbour stretch, optional source colour key */
static void cpu_blt(uint32_t dst, const int32_t *dr, uint32_t src, const int32_t *sr, int ckey) {
    uint32_t dm = R32(dst + S_MEM), sm = R32(src + S_MEM); if (!dm || !sm) return;
    int db = R32(dst + S_DESC + 72 + 12) / 8, sb = R32(src + S_DESC + 72 + 12) / 8;
    { static int nb; if (nb < 10) { nb++; fprintf(stderr, "[render] cpu Blt %08x(%ux%u %ubpp) <- %08x(%ux%u %ubpp)%s\n", dst, R32(dst + S_DESC + 12), R32(dst + S_DESC + 8), db * 8,
        src, R32(src + S_DESC + 12), R32(src + S_DESC + 8), sb * 8, db != sb ? " SKIPPED (different pixel size)" : ""); } }
    if (db != sb || db < 1 || db > 4) return;
    int dp = R32(dst + S_DESC + 16), sp = R32(src + S_DESC + 16);
    int dw = R32(dst + S_DESC + 12), dh = R32(dst + S_DESC + 8), sw = R32(src + S_DESC + 12), sh = R32(src + S_DESC + 8);
    int w = dr[2] - dr[0], h = dr[3] - dr[1], swd = sr[2] - sr[0], shd = sr[3] - sr[1]; if (w <= 0 || h <= 0 || swd <= 0 || shd <= 0) return;
    uint32_t kl = R32(src + S_DESC + 64), kh = R32(src + S_DESC + 68); if (kh < kl) kh = kl;
    if (w == swd && h == shd) {   /* c397: unscaled copy (GameOS system-memory -> video texture copies, ~10 per frame per shadow caster): whole rows */
        int x0 = 0, x1 = w, y0 = 0, y1 = h;
        if (x0 < -dr[0]) x0 = -dr[0]; if (x0 < -sr[0]) x0 = -sr[0]; if (x1 > dw - dr[0]) x1 = dw - dr[0]; if (x1 > sw - sr[0]) x1 = sw - sr[0];
        if (y0 < -dr[1]) y0 = -dr[1]; if (y0 < -sr[1]) y0 = -sr[1]; if (y1 > dh - dr[1]) y1 = dh - dr[1]; if (y1 > sh - sr[1]) y1 = sh - sr[1];
        if (x1 <= x0 || y1 <= y0) return;
        int n = x1 - x0, ys = 0, ye = y1 - y0, step = 1;
        if (dst == src && dr[1] > sr[1]) { ys = ye - 1; ye = -1; step = -1; }   /* overlapping copy inside one surface: bottom up */
        for (int y = ys; y != ye; y += step) { int yy = y0 + y;
            uint8_t *d = GP(dm + (uint32_t)((dr[1] + yy) * dp + (dr[0] + x0) * db)); const uint8_t *s = GP(sm + (uint32_t)((sr[1] + yy) * sp + (sr[0] + x0) * sb));
            if (!ckey) { memmove(d, s, (size_t)n * db); continue; }
            if (db == 2) { uint16_t *d2 = (uint16_t *)d; const uint16_t *s2 = (const uint16_t *)s; for (int x = 0; x < n; x++) { uint32_t px = s2[x]; if (px < kl || px > kh) d2[x] = (uint16_t)px; } }
            else if (db == 4) { uint32_t *d4 = (uint32_t *)d; const uint32_t *s4 = (const uint32_t *)s; for (int x = 0; x < n; x++) { uint32_t px = s4[x]; if (px < kl || px > kh) d4[x] = px; } }
            else for (int x = 0; x < n; x++) { uint32_t px = 0; memcpy(&px, s + x * sb, sb); if (px < kl || px > kh) memcpy(d + x * db, s + x * sb, db); } }
        surf_dirty(dst); return;
    }
    for (int y = 0; y < h; y++) { int dy = dr[1] + y, sy = sr[1] + y * shd / h; if (dy < 0 || dy >= dh || sy < 0 || sy >= sh) continue;
        for (int x = 0; x < w; x++) { int dx = dr[0] + x, sx = sr[0] + x * swd / w; if (dx < 0 || dx >= dw || sx < 0 || sx >= sw) continue;
            uint8_t *d = GP(dm + (uint32_t)(dy * dp + dx * db)); const uint8_t *s = GP(sm + (uint32_t)(sy * sp + sx * sb));
            if (ckey) { uint32_t px = 0; memcpy(&px, s, sb); if (px >= kl && px <= kh) continue; }
            memcpy(d, s, db); } }
    surf_dirty(dst);
}
static void cpu_fill(uint32_t dst, const int32_t *dr, uint32_t color) {
    uint32_t dm = R32(dst + S_MEM); if (!dm) return; int db = R32(dst + S_DESC + 72 + 12) / 8; if (db < 1 || db > 4) return;
    int dp = R32(dst + S_DESC + 16), dw = R32(dst + S_DESC + 12), dh = R32(dst + S_DESC + 8);
    for (int y = dr[1] < 0 ? 0 : dr[1]; y < dr[3] && y < dh; y++) for (int x = dr[0] < 0 ? 0 : dr[0]; x < dr[2] && x < dw; x++)
        memcpy(GP(dm + (uint32_t)(y * dp + x * db)), &color, db);
    surf_dirty(dst);
}
static uint32_t screen_back;     /* the surface that last received 3D drawing for the screen */
static void test_quad(void) {     /* magenta 64x64 square at the top left: proves the draw path itself works */
    RState t = rs_; memset(t.rs, 0, sizeof t.rs); t.rs[22] = 1; t.rs[8] = 3; t.rhw = 1; t.has_diffuse = 1; t.tex[0] = t.tex[1] = 0;
    memset(t.tss, 0, sizeof t.tss); t.tss[0][1] = 3; t.tss[0][3] = 0; t.tss[0][4] = 3; t.tss[0][6] = 0; t.tss[1][1] = 1; t.tss[1][4] = 1;
    RVert v[4]; memset(v, 0, sizeof v);
    for (int k = 0; k < 4; k++) { v[k].x = (k & 1) ? 64.f : 0.f; v[k].y = (k & 2) ? 64.f : 0.f; v[k].z = 0.5f; v[k].w = 1; v[k].diffuse = 0xffff00ffu; v[k].specular = 0xff000000u; }
    r_set_target(0, 0, 0); r_draw(&t, 5, v, 4, NULL, 0); rg_bind_target(cur_rt);
}
static int rg_debug_unused;   /* the frame shown at present 300 is drawn with alpha test, blending and colour key off (diagnostic) */
static void present_now(void) { static int np; st_present++; sysrt_idx = 0; lb_present(); lb_finish_frame();
    { static double lp; double t = r_now_ms(); if (lp) { double d = t - lp; if (d > st_fr_max) st_fr_max = d; if (d > 25) st_fr_slow++; { extern void host_hitch(double ms); host_hitch(d); } } lp = t; } st_present_ever = 1; presented_this_frame = 1; cap_frame_end();
    if (r_active()) { ++np; { uint32_t ms = R32(0x89de98); r_set_scale_mode(ms <= 2 ? (int)ms : 2); } r_set_options_res((int)R32(0x78a2fc), (int)R32(0x78a300));   /* c547: Options ScreenWidth / ScreenHeight (written by the Options apply) */ r_present(); rg_debug = getenv("MW4X64_RDEBUG") && (np == 299); if (rg_debug) fprintf(stderr, "[render] next frame: diagnostic (no alpha test / blending)\n"); } }
extern uint32_t host_mv_full_surf;   /* c504 (amstream.inc) */
static const int32_t *mv_fit(uint32_t dst, uint32_t src, const int32_t *sr, const int32_t *dr, int32_t *fr) {   /* c504: intro movie fitted to the whole screen surface */
    if (!src || src != host_mv_full_surf) return dr;
    int W = (int)R32(dst + S_DESC + 12), H = (int)R32(dst + S_DESC + 8), sw = sr[2] - sr[0], sh = sr[3] - sr[1];
    if (W <= 0 || H <= 0 || sw <= 0 || sh <= 0) return dr;
    fr[0] = 0; fr[1] = 0; fr[2] = W; fr[3] = H;   /* the whole screen surface (the shell's 800x600 is shown stretched to the window: a 16:9 movie comes out 16:9 on a 16:9 screen) */
    static int n; if (n++ < 2) fprintf(stderr, "[movie] intro blit %d,%d-%d,%d -> %d,%d-%d,%d (screen %dx%d)\n", dr[0], dr[1], dr[2], dr[3], fr[0], fr[1], fr[2], fr[3], W, H);
    return fr; }
static void to_screen(uint32_t src, const int32_t *sr, const int32_t *dr, int ckey) {
    if (!r_active() || !src || !R32(src + S_DESC + 12) || !R32(src + S_DESC + 8)) return;
    st_blit++; log_surf("2D copy to screen from", src);
    surf_upload(src); uint32_t id = R32(src + S_HID); if (!id) return;
    r_set_target(0, 0, 0);
    r_blit(id, (int)R32(src + S_DESC + 12), (int)R32(src + S_DESC + 8), sr, dr, ckey);
    rg_bind_target(cur_rt);
}
DEF(rg_Blt) { uint32_t dst = ARG(0), dr_p = ARG(1), src = ARG(2), sr_p = ARG(3), fl = ARG(4), fx = ARG(5);
    TR("Blt dst %08x (caps %x) src %08x (caps %x) flags %x", dst, surf_caps(dst), src, src ? surf_caps(src) : 0, fl);
    int32_t dr[4], sr[4]; rect_of(dst, dr_p, dr);
    if (fl & 0x400) {                                      /* DDBLT_COLORFILL */
        uint32_t col = fx ? R32(fx + 80) : 0;
        if (surf_caps(dst) & 0x200) { }                     /* primary: the next back-buffer Blt replaces it anyway */
        else if (surf_is_screen(dst)) { if (r_active()) { r_set_target(0, 0, 0); r_clear(1, col | 0xff000000u, 1, 0, NULL); rg_bind_target(cur_rt); } }
        else cpu_fill(dst, dr, col);
        RET_STD(6, DD_OK);
    }
    if (!src) RET_STD(6, DD_OK);
    rect_of(src, sr_p, sr);
    int ckey = (fl & 0x8000) != 0;                         /* DDBLT_KEYSRC */
    { static int nb; if (nb < 12 && (surf_is_screen(dst) || surf_is_screen(src))) { nb++; log_surf("Blt dst", dst); log_surf("Blt src", src); } }
    if (surf_is_screen(dst) && surf_is_screen(src)) {
        static unsigned mismatches;
        uint32_t sw = R32(src+S_DESC+12), sh = R32(src+S_DESC+8);
        uint32_t dw = R32(dst+S_DESC+12), dh = R32(dst+S_DESC+8);
        if ((sw != dw || sh != dh) && mismatches++ < 32)
            fprintf(stderr, "[shell-transition] screen blit %ux%u -> %ux%u (src=%08x dst=%08x rt=%08x device=%08x caller=%08x)\n",
                    sw, sh, dw, dh, src, dst, cur_rt, cur_state_dev, R32(C->esp));
        if (surf_caps(dst) & 0x200) present_now();
    }   /* back buffer -> primary */
    else if (surf_is_screen(dst)) { int32_t fr_[4]; to_screen(src, sr, mv_fit(dst, src, sr, dr, fr_), ckey); }
    else cpu_blt(dst, dr, src, sr, ckey);
    RET_STD(6, DD_OK); }
DEF(rg_BltFast) { uint32_t dst = ARG(0), x = ARG(1), y = ARG(2), src = ARG(3), sr_p = ARG(4), fl = ARG(5);
    TR("BltFast dst %08x (caps %x) at %u,%u src %08x flags %x", dst, surf_caps(dst), x, y, src, fl);
    if (!src) RET_STD(6, DD_OK);
    int32_t sr[4], dr[4]; rect_of(src, sr_p, sr); dr[0] = (int32_t)x; dr[1] = (int32_t)y; dr[2] = dr[0] + sr[2] - sr[0]; dr[3] = dr[1] + sr[3] - sr[1];
    int ckey = (fl & 1) != 0;                              /* DDBLTFAST_SRCCOLORKEY */
    if (surf_is_screen(dst) && surf_is_screen(src)) { if (surf_caps(dst) & 0x200) present_now(); }
    else if (surf_is_screen(dst)) { int32_t fr_[4]; to_screen(src, sr, mv_fit(dst, src, sr, dr, fr_), ckey); }
    else cpu_blt(dst, dr, src, sr, ckey);
    RET_STD(6, DD_OK); }
DEF(rg_Flip) { TR("Flip %08x", ARG(0)); log_surf("Flip", ARG(0)); present_now(); RET_STD(3, DD_OK); }
DEF(rg_CreateDevice) { g_dev = com_new(IF_D3DDEV7, 64);   /* one object per device: each keeps its own render target */ W32(g_dev + 16, ARG(2)); if (ARG(2)) W32(ARG(2) + 4, R32(ARG(2) + 4) + 1); W32(ARG(3), g_dev);
    fprintf(stderr, "[d3d] CreateDevice -> %08x (render target %08x, %ux%u)\n", g_dev, ARG(2), ARG(2) ? R32(ARG(2) + S_DESC + 12) : 0, ARG(2) ? R32(ARG(2) + S_DESC + 8) : 0);
    log_surf("CreateDevice target", ARG(2)); rg_start(ARG(2)); rg_bind_target(ARG(2)); dev_switch(g_dev); RET_STD(4, DD_OK); }

static void rg_setup(void) {
    rg_defaults();
    M(IF_D3D7, "CreateDevice", rg_CreateDevice);
    M(IF_D3DVB7, "ProcessVertices", rg_ProcessVertices);
#define G(n) M(IF_D3DDEV7, #n, rg_##n)
    G(DrawPrimitive); G(DrawIndexedPrimitive); G(DrawPrimitiveVB); G(DrawIndexedPrimitiveVB); G(DrawPrimitiveStrided); G(DrawIndexedPrimitiveStrided);
    G(SetTransform); G(GetTransform); G(MultiplyTransform); G(SetViewport); G(GetViewport); G(SetMaterial); G(GetMaterial);
    G(SetLight); G(GetLight); G(LightEnable); G(GetLightEnable); G(SetTexture); G(GetTexture); G(SetTextureStageState); G(GetTextureStageState);
    G(Clear); G(SetRenderTarget); G(BeginScene); G(EndScene); G(Load);
    G(SetRenderState); G(BeginStateBlock); G(EndStateBlock); G(ApplyStateBlock); G(CaptureStateBlock); G(DeleteStateBlock); G(CreateStateBlock);
#undef G
    M(IF_DDS7, "Lock", rg_Lock); M(IF_DDS7, "GetDC", rg_GetDC); M(IF_DDS7, "ReleaseDC", rg_ReleaseDC); M(IF_DDS7, "SetColorKey", rg_SetColorKey); M(IF_DDS7, "GetColorKey", rg_GetColorKey);
    M(IF_DDS7, "Blt", rg_Blt); M(IF_DDS7, "BltFast", rg_BltFast); M(IF_DDS7, "Flip", rg_Flip);
}
