/* c505: one attached laser beam per shot (user: vanilla-like lasers - one beam that follows the gun, damage over the beam
   time, one sound). The mod's regular lasers stay PPC-class projectile weapons (loadouts untouched): a shot is a burst of
   up to 20 projectiles 12-17 ms apart at 6000 m/s (practically hitscan), each 1/N of the damage, each aimed where the gun
   points at that moment -> the damage already lands over the beam time and only while the aim is on the target.
   What changes: each projectile reports (core.c host_laser_snd_skip -> lb_note) the gun port (launch site) and the aim
   end point; one beam per weapon is drawn from the port to the aim point while the burst lasts (the projectiles' own
   trail effects are switched off in the data, package claude_c505). The beam is a soft additive ribbon (coloured glow +
   white core, gentle smooth pulse; c506: was a 60 Hz stepped flicker that looked choppy), depth-tested against the scene, drawn after the 3D scene before the HUD.
   c507: the user's own laser textures: the projectiles' trail draws are not switched off in the data any more (c505 data
   package not needed). While a beam is active, blended textured draws of the 3D pass that lie along the beam's screen
   line and are elongated along it (= the projectiles' trail cards) are skipped (lb_eat, from DrawPrimitive /
   DrawIndexedPrimitive) and their texture, blend, colour, across-width and uv orientation are taken over; the beam is
   then drawn as one ribbon with that texture (uv along the beam 0..1, across as in the trail). Until a trail was seen,
   the untextured glow is drawn. MW4X64_LASEREAT=0 = trails not skipped / not used.
   c509: names are now exactly the trail effects' textures (core.c), e.g. fxrmp_7 for the medium laser; archives searched:
   Content\textures, Resource\vengeance.mw4, Resource\textures.mw4.
   c508: c507's capture took random effect draws (wrong textures / colours). Now the beam loads the laser's own texture
   by name - the user's detailed 512x512 laser textures in Content\textures (fxrlp_3 = large, fxrmp_3 = medium / small,
   fxrsp_3 = ER small, fxblp_3 / fxbmp_3 / fxbsp_3 = heavy L / M / S, fxglp_3 = binary; core.c picks the name per weapon
   id from the weapon's projectile and its trail effect), falling back to textures.mw4. All colour comes from the texture
   (diffuse = white x fade, additive ONE / ONE): the texture's top row (white core) runs down the beam's centre line and
   its bottom (black) at both edges; u = 0..1 along the beam. lb_eat is off (no draws skipped); the projectiles' own
   trails are switched off by the c505 data package. Untextured glow only if the texture cannot be loaded.
   c510: (1) beams run on the game's pausable clock (double seconds at 0x7b5bf0, excludes paused time): a paused game keeps
   its beams frozen instead of letting them run out; (2) the texture repeats along the beam with square texels (one repeat
   per beam-width x texture aspect - as the trail cards showed it) instead of one stretch over the whole beam, and the
   ribbon is drawn MW4X64_LASERBRIGHT times (default 2, additive) - the burst's overlapping trails were that bright;
   (3) also drawn in the zoom window / other views of the player's mech (a perspective camera within 100 m of the main
   one), right when that view's camera hands over (lb_cam_switch from host_mlr_startdraw) or at its first 2D draw.
   MW4X64_LASERBEAM=0 = off.
   c590: (1) flicker: the beam faded during its own hold time (hold 0.05 s, fade window 0.12 s -> 0..42 % brightness that
   jumped every frame); now full brightness while the burst's projectiles arrive, then a 0.12 s fade. (2) depth of a point
   pulled toward the camera (min(1.5 m, 2 %)) so the beam's end on the hit surface no longer z-fights. (3) soft outer glow
   pass (MW4X64_LASERGLOW 0.35); core.c: widths x1.6 (MW4X64_LASERWIDTH), HD _3 textures for the regular lasers. */
typedef struct { uint32_t w, site; float s[3], e[3]; double t_last, t_end; int final_shot; uint32_t col; float width; char tex[24]; } LBeam;
static LBeam lb_tab[32];
static int lb_on = -1;
static double lb_now(void) {   /* c510: game clock in ms (paused time excluded); real time if the clock is not running yet */
    double g = RF64(0x7b5bf0u); static int warned; if (g > 0.0 && g < 1e9) return g * 1000.0;
    if (!warned) { warned = 1; fprintf(stderr, "[laserbeam] game clock not running - real time used\n"); } return r_now_ms(); }
static int lb_enabled(void) { if (lb_on < 0) { const char *e = getenv("MW4X64_LASERBEAM"); lb_on = !(e && *e == '0'); } return lb_on; }
void lb_note(uint32_t w, uint32_t site, const float *s, const float *e, uint32_t col, float width, float hold_s, int final_shot, const char *tex) {
    if (!lb_enabled()) return;
    double now = lb_now(); int k = -1, fr = -1;
    for (int i = 0; i < 32; i++) { if (lb_tab[i].t_last > now + 1000.0) lb_tab[i].t_end = 0;   /* clock went back (new mission) */
        if (lb_tab[i].w == w && lb_tab[i].t_end > now) { k = i; break; } if (fr < 0 && lb_tab[i].t_end <= now) fr = i; }
    if (k < 0) { if (fr < 0) return; k = fr; lb_tab[k].w = w; }
    LBeam *b = &lb_tab[k]; b->site = site; memcpy(b->s, s, 12); memcpy(b->e, e, 12); b->t_last = now; b->t_end = now + hold_s * 1000.0; b->final_shot = final_shot; b->col = col; b->width = width;
    snprintf(b->tex, sizeof b->tex, "%s", tex ? tex : "");
    static int n; if (n++ < 4) fprintf(stderr, "[laserbeam] weapon %08x: port (%.1f %.1f %.1f) -> (%.1f %.1f %.1f), texture %s, %.2f m\n", w, s[0], s[1], s[2], e[0], e[1], e[2], tex ? tex : "-", width);
}
/* Update from a live weapon callback. Render code only consumes the copied position. */
static LBeam *lb_live_muzzle(uint32_t w, uint32_t site) {
    if (!site || lb_on != 1) return NULL;
    for (int i = 0; i < 32; ++i) {
        LBeam *beam = &lb_tab[i];
        if (beam->w != w || beam->site != site) continue;
        double now = lb_now();
        if (beam->t_end > now && beam->t_last <= now) return beam;
    }
    return NULL;
}
int lb_tracks_muzzle(uint32_t w, uint32_t site) {
    return lb_live_muzzle(w, site) != NULL;
}
void lb_move_muzzle(uint32_t w, uint32_t site, const float *muzzle) {
    LBeam *beam = lb_live_muzzle(w, site);
    if (beam) memcpy(beam->s, muzzle, sizeof beam->s);
}
/* The final damaging shot can appear in its current frame only. */
static void lb_finish_frame(void) {
    for (int i = 0; i < 32; ++i)
        if (lb_tab[i].final_shot) {
            lb_tab[i].t_end = 0;
            lb_tab[i].final_shot = 0;
        }
}
static uint32_t lb_seq = 0xffffffffu, lb_drawn_seq = 0xffffffffu, lb_depth_draws, lb_main_depth; static uint32_t lb_zmode = 1; static float lb_wn = 1.0f, lb_wf = 50000.0f;   /* scene depth mode (W-buffer: conv_verts) */
/* c508: laser textures by name (Content\textures\<name>.tga, else textures\<name>.tga in Resource\textures.mw4) */
static uint8_t *lb_tga(const uint8_t *d, uint32_t n, int *pw, int *ph) {   /* TGA type 2 / 10, 24 / 32 bit -> RGBA8 top-down, alpha 255 */
    if (n < 18) return NULL; int idl = d[0], cm = d[1], ty = d[2], w = d[12] | d[13] << 8, h = d[14] | d[15] << 8, bpp = d[16], desc = d[17];
    if (cm || (ty != 2 && ty != 10) || (bpp != 24 && bpp != 32) || w <= 0 || h <= 0 || w > 4096 || h > 4096) return NULL;
    int bp = bpp / 8; size_t np = (size_t)w * h, p = 18 + (size_t)idl; uint8_t *o = malloc(np * 4); if (!o) return NULL;
    for (size_t k = 0; k < np; ) {
        int run = 1, raw = 1; if (ty == 10) { if (p >= n) break; uint8_t c = d[p++]; run = (c & 127) + 1; raw = !(c & 128); }
        if (ty == 2) run = (int)(np - k);
        for (int r = 0; r < run && k < np; r++, k++) {
            if (raw || r == 0) { if (p + (size_t)bp > n) { free(o); return NULL; } }
            const uint8_t *px = d + p; if (raw || r == run - 1) p += (size_t)bp;
            size_t y = k / (size_t)w, x = k % (size_t)w; if (!(desc & 0x20)) y = (size_t)h - 1 - y;   /* bottom-up unless bit 5 */
            uint8_t *q = o + (y * (size_t)w + x) * 4; q[0] = px[2]; q[1] = px[1]; q[2] = px[0]; q[3] = 255; } }
    *pw = w; *ph = h; return o; }
typedef struct { char name[24]; uint32_t tex; int tried, ax, tw, th; float ac, ae0, ae1, bc; } LTexN;   /* c514: bc = brightest coordinate along */   /* c509: ax 0 = across the beam is v (1 = u); centre / edge coordinates */
static LTexN lb_tn[16];
static LTexN *lb_tex_get(const char *name) {
    if (!name || !*name) return NULL; LTexN *t = NULL;
    for (int i = 0; i < 16; i++) if (lb_tn[i].tried && !strcasecmp(lb_tn[i].name, name)) return lb_tn[i].tex ? &lb_tn[i] : NULL;
    for (int i = 0; i < 16 && !t; i++) if (!lb_tn[i].tried) t = &lb_tn[i];
    if (!t) return NULL; t->tried = 1; snprintf(t->name, sizeof t->name, "%s", name);
    char g[200], fnb[600]; uint8_t *d = NULL; uint32_t n = 0; const char *from = "Content\\textures";
    snprintf(g, sizeof g, "C:\\MW4\\Content\\textures\\%s.tga", name); FILE *f = fopen(gpath(g, fnb), "rb");
    if (f) { fseek(f, 0, SEEK_END); long L = ftell(f); fseek(f, 0, SEEK_SET); if (L > 18 && L < (64L << 20) && (d = malloc((size_t)L)) && fread(d, 1, (size_t)L, f) == (size_t)L) n = (uint32_t)L; else { free(d); d = NULL; } fclose(f); }
    static const char *const arc[2] = { "vengeance.mw4", "textures.mw4" };   /* c509: also Resource\\vengeance.mw4 */
    for (int ai = 0; ai < 2 && !d; ai++) { TrVbd v; char ap[200]; snprintf(ap, sizeof ap, "C:\\MW4\\Resource\\%s", arc[ai]); from = arc[ai];
        if (tr_vbd_open(&v, gpath(ap, fnb))) { snprintf(g, sizeof g, "textures\\%s.tga", name); d = tr_vbd_get(&v, g, &n); tr_vbd_close(&v); } }
    int w = 0, h = 0; uint8_t *px = d ? lb_tga(d, n, &w, &h) : NULL; free(d);
    if (px) {   /* c509: which way the texture's glow runs: the axis whose brightness profile varies most is "across the beam";
                   its brightest point goes on the centre line, the dark end(s) at the edges (c508 assumed top = core) */
        double *pr = calloc((size_t)(w + h), sizeof(double));
        if (pr) { for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { const uint8_t *q = px + ((size_t)y * w + x) * 4; double l = q[0] * 0.3 + q[1] * 0.59 + q[2] * 0.11; pr[y] += l / w; pr[h + x] += l / h; }
            double vr[2]; for (int a = 0; a < 2; a++) { const double *p = a ? pr + h : pr; int n2 = a ? w : h; double m = 0, m2 = 0; for (int k = 0; k < n2; k++) { m += p[k]; m2 += p[k] * p[k]; } m /= n2; vr[a] = m2 / n2 - m * m; }
            int ax = vr[1] > vr[0], n2 = ax ? w : h; const double *p = ax ? pr + h : pr; int km = 0; for (int k = 1; k < n2; k++) if (p[k] > p[km]) km = k;
            float c = (km + 0.5f) / n2; t->ax = ax; t->ac = c;
            { const double *q = ax ? pr : pr + h; int n3 = ax ? h : w, kb = 0; for (int k = 1; k < n3; k++) if (q[k] > q[kb]) kb = k; t->bc = (kb + 0.5f) / n3; }   /* c514 */
            if (c < 0.25f) t->ae0 = t->ae1 = 1.0f - 0.5f / n2; else if (c > 0.75f) t->ae0 = t->ae1 = 0.5f / n2; else { t->ae0 = 0.5f / n2; t->ae1 = 1.0f - 0.5f / n2; }
            free(pr); }
        else { t->ax = 0; t->ac = 0.004f; t->ae0 = t->ae1 = 0.996f; }
        t->tw = w; t->th = h; t->tex = r_tex_new(); if (t->tex) r_tex_upload(t->tex, RF_RGBA8, w, h, px, w * 4); free(px); }
    fprintf(stderr, "[laserbeam] texture %s: %s (%dx%d, from %s), across the beam = %s, core at %.2f, edges %.2f / %.2f\n", name, t->tex ? "loaded" : "NOT loaded - untextured glow", w, h,
        t->tex ? from : "-", t->ax ? "u" : "v", t->ac, t->ae0, t->ae1);
    return t->tex ? t : NULL; }
/* world -> game screen vertex (x, y in the game's screen pixels, z = depth, w = 1/w) with the main camera; 0 = behind */
static const MlrCam *lb_cam = &sp_main;   /* c510: camera the beams are drawn for (main view or zoom window) */
static int lb_proj(const float *p, float *o, float *wc) {
    const float *M = lb_cam->w2c;
    float x = M[0] * p[0] + M[1] * p[1] + M[2] * p[2] + M[3], y = M[4] * p[0] + M[5] * p[1] + M[6] * p[2] + M[7];
    float z = M[8] * p[0] + M[9] * p[1] + M[10] * p[2] + M[11], w = M[12] * p[0] + M[13] * p[1] + M[14] * p[2] + M[15];
    *wc = w; if (!(w > 0.05f)) return 0;
    o[0] = x / w * lb_cam->map[0] + lb_cam->map[2]; o[1] = y / w * lb_cam->map[1] + lb_cam->map[3]; o[2] = z / w; o[3] = 1.0f / w;
    {   /* c590: depth of a point pulled toward the camera (min(1.5 m, 2 % of the distance)): the beam ends ON the surface it
           hits and skims the ground near it - with the same depth it z-fought there (flicker that depended on the range) */
        const float *C = lb_cam->c2w; float t[3] = { C[3] - p[0], C[7] - p[1], C[11] - p[2] }, L = sqrtf(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]);
        if (L > 0.5f) { float k = 0.02f * L; if (k > 1.5f) k = 1.5f; k /= L; float q[3] = { p[0] + t[0] * k, p[1] + t[1] * k, p[2] + t[2] * k };
            float zq = M[8] * q[0] + M[9] * q[1] + M[10] * q[2] + M[11], wq = M[12] * q[0] + M[13] * q[1] + M[14] * q[2] + M[15];
            if (wq > 0.05f) { z = zq; w = wq; o[2] = z / w; } } }
    if (lb_zmode == 2) { float d = (w - lb_wn) / (lb_wf - lb_wn); o[2] = d < 0 ? 0 : d > 1 ? 1 : d; }   /* same depth as conv_verts' W-buffer path */
    return 1;
}
static void rn_draw(const MlrCam *cam, int main_view);   /* c611: enhanced rain (rain.inc) */
static void lb_draw_all(const MlrCam *cam, int main_view) {
    if (!cam || !cam->qok) return;
    { RState tb = rs_; if (main_view) { int32_t W = (int32_t)R32(0x79d5d8), H = (int32_t)R32(0x79d5dc); if (W > 0 && H > 0) { tb.vp_x = 0; tb.vp_y = 0; tb.vp_w = (float)W; tb.vp_h = (float)H; tb.vp_minz = 0; tb.vp_maxz = 1; } }
      else { float x0 = cam->map[2] + (cam->map[0] < 0 ? cam->map[0] : 0), y0 = cam->map[3] + (cam->map[1] < 0 ? cam->map[1] : 0);   /* c513: clipped to that view's own rectangle */
             tb.vp_x = x0 < 0 ? 0 : x0; tb.vp_y = y0 < 0 ? 0 : y0; tb.vp_w = fabsf(cam->map[0]); tb.vp_h = fabsf(cam->map[1]); tb.vp_minz = 0; tb.vp_maxz = 1; }
      tw_draw(cam, &tb, lb_zmode, lb_wn, lb_wf); }   /* c511: air control tower lamps / beam (tower.inc) */
    rn_draw(cam, main_view);   /* c611: enhanced rain streaks (main view) */
    if (lb_on == 0) return;
    double now = lb_now(); int any = 0;
    for (int i = 0; i < 32; i++) if (lb_tab[i].t_end > now && lb_tab[i].t_last <= now + 1000.0) any = 1;
    if (!any) return;
    lb_cam = cam;
    RState s = rs_;
    if (!main_view) { float x0 = cam->map[2] + (cam->map[0] < 0 ? cam->map[0] : 0), y0 = cam->map[3] + (cam->map[1] < 0 ? cam->map[1] : 0); s.vp_x = x0 < 0 ? 0 : x0; s.vp_y = y0 < 0 ? 0 : y0; s.vp_w = fabsf(cam->map[0]); s.vp_h = fabsf(cam->map[1]); s.vp_minz = 0; s.vp_maxz = 1; }   /* c513 */
    if (main_view) { int32_t W = (int32_t)R32(0x79d5d8), H = (int32_t)R32(0x79d5dc); if (W > 0 && H > 0) { s.vp_x = 0; s.vp_y = 0; s.vp_w = (float)W; s.vp_h = (float)H; s.vp_minz = 0; s.vp_maxz = 1; } }   /* c510: whole screen (not a zoom window's viewport) */
    s.rs[27] = 1; s.rs[19] = 2; s.rs[20] = 2;          /* additive ONE / ONE */
    s.rs[7] = 1; s.rs[14] = 0; s.rs[23] = 4;            /* depth test LESSEQUAL, no depth write */
    s.rs[28] = 0; s.rs[15] = 0; s.rs[22] = 1; s.rs[137] = 0;   /* no fog, no alpha test, no culling, no lighting */
    s.tex[0] = s.tex[1] = 0; s.rhw = 1; s.has_diffuse = 1; s.has_specular = 0; s.has_normal = 0; s.ntex = 0;
    s.tss[0][1] = 2; s.tss[0][2] = 0; s.tss[0][4] = 2; s.tss[0][5] = 0; s.tss[1][1] = 1; s.tss[1][4] = 1;   /* diffuse only */
    s.shp[0] = 0; s.shb[0] = 0; s.shb[2] = 0; s.decal_mul = 0; s.decal_nozw = 0;
    const float *M = cam->w2c; float fx = sqrtf(M[0] * M[0] + M[1] * M[1] + M[2] * M[2]) * fabsf(cam->map[0]);
    static RVert v[12]; static const uint16_t ix[24] = { 0,1,4, 0,4,3, 1,2,5, 1,5,4, 6,7,10, 6,10,9, 7,8,11, 7,11,10 };
    for (int i = 0; i < 32; i++) { LBeam *b = &lb_tab[i]; if (b->t_end <= now || b->t_last > now + 1000.0) continue;
        float a[3], c[3]; memcpy(a, b->s, 12); memcpy(c, b->e, 12);
        float wa, wc2, pa[4], pc[4];
        int ia = lb_proj(a, pa, &wa), ic = lb_proj(c, pc, &wc2);
        if (!ia && !ic) continue;
        if (!ia || !ic) {   /* clip the part behind the camera */
            float t = (0.05f - wa) / (wc2 - wa); if (!(t > 0 && t < 1)) continue; float m[3] = { a[0] + (c[0] - a[0]) * t, a[1] + (c[1] - a[1]) * t, a[2] + (c[2] - a[2]) * t };
            if (!ia) { memcpy(a, m, 12); ia = lb_proj(a, pa, &wa); } else { memcpy(c, m, 12); ic = lb_proj(c, pc, &wc2); } if (!ia || !ic) continue; }
        float dx = pc[0] - pa[0], dy = pc[1] - pa[1], dl = sqrtf(dx * dx + dy * dy); if (dl < 0.5f) continue;
        float nx = -dy / dl, ny = dx / dl;
        float fl = 0.94f + 0.06f * (float)sin(now * 0.012 + i * 2.1);   /* c506: smooth slow pulse */
        const float fade = 1.0f;
        uint32_t cr = (b->col >> 16) & 255, cg = (b->col >> 8) & 255, cb = b->col & 255;
        { LTexN *tn = lb_tex_get(b->tex); uint32_t tx = tn ? tn->tex : 0;
          if (tx) {   /* c508: the laser's own texture; colour only from the texture */
            RState ts = s; ts.tex[0] = tx; ts.ntex = 1;
            ts.tss[0][1] = 4; ts.tss[0][2] = 2; ts.tss[0][3] = 0; ts.tss[0][4] = 4; ts.tss[0][5] = 2; ts.tss[0][6] = 0;   /* texture x diffuse */
            ts.tss[0][13] = tn->ax ? 3 : 1; ts.tss[0][14] = tn->ax ? 1 : 3; ts.tss[0][16] = 2; ts.tss[0][17] = 2; ts.tss[0][18] = 2; ts.tss[0][11] = 0;   /* c510: along wraps, across clamps; linear */
            float hw = b->width * 1.25f * fl; float ra = hw * fx * pa[3], rc = hw * fx * pc[3]; if (ra < 3.0f) ra = 3.0f; if (rc < 3.0f) rc = 3.0f;
            uint32_t g8 = (uint32_t)(255.0f * fade), dc = 0xff000000u | g8 << 16 | g8 << 8 | g8;
            float seg[3] = { c[0] - a[0], c[1] - a[1], c[2] - a[2] }, Lm = sqrtf(seg[0] * seg[0] + seg[1] * seg[1] + seg[2] * seg[2]);
            float t0 = 0, t1 = 1; { float sa[3] = { a[0] - b->s[0], a[1] - b->s[1], a[2] - b->s[2] }; t0 = sqrtf(sa[0] * sa[0] + sa[1] * sa[1] + sa[2] * sa[2]); t1 = t0 + Lm; }   /* metres from the gun port */
            float along_px = (float)(tn->ax ? tn->th : tn->tw), across_px = (float)(tn->ax ? tn->tw : tn->th);
            float span = fabsf(tn->ac - tn->ae0) > 0.01f ? fabsf(tn->ac - tn->ae0) : 0.5f;   /* share of the texture between core and edge */
            float rep_m = (2.0f * b->width * 1.25f) * (along_px / (across_px * span * 2.0f)); if (!(rep_m > 0.05f)) rep_m = 1.0f;   /* square texels */
            (void)t0; (void)t1; (void)rep_m;
            float U[2] = { tn->bc, tn->bc };   /* c514 (user: the repeating pattern looks bad, the beam cut off): one column of the texture - its brightest -
                                                  all along the beam: the texture's own colour profile across, no repeats / seams (c510 tiled it every metre) */
            RVert q[6]; static const uint16_t qi[12] = { 0, 1, 4, 0, 4, 3, 1, 2, 5, 1, 5, 4 }; const float *P[2] = { pa, pc }; float R[2] = { ra, rc };
            for (int e = 0; e < 2; e++) for (int j = 0; j < 3; j++) { RVert *o = &q[e * 3 + j]; memset(o, 0, sizeof *o);
                float off = (float)(j - 1) * R[e]; o->x = P[e][0] + nx * off; o->y = P[e][1] + ny * off; o->z = P[e][2]; o->w = P[e][3]; o->diffuse = dc; o->specular = 0xff000000u;
                float ac = j == 1 ? tn->ac : j ? tn->ae1 : tn->ae0; if (tn->ax) { o->u0 = ac; o->v0 = U[e]; } else { o->u0 = U[e]; o->v0 = ac; } }   /* c509: texture's bright part on the centre line, dark part at the edges */
            static int passes = -1; if (passes < 0) { const char *ev = getenv("MW4X64_LASERBRIGHT"); passes = ev ? atoi(ev) : 2; if (passes < 1) passes = 1; if (passes > 4) passes = 4; }
            for (int ps = 0; ps < passes; ps++) r_draw(&ts, 4, q, 6, qi, 12);
            {   /* c590: soft outer glow - the same texture on a ribbon 2.4x as wide at 35 % (MW4X64_LASERGLOW, 0 = off) */
                static float gk = -1; if (gk < 0) { const char *ev = getenv("MW4X64_LASERGLOW"); gk = ev ? (float)atof(ev) : 0.35f; if (!(gk >= 0) || gk > 1) gk = 0.35f; }
                if (gk > 0) { uint32_t g2 = (uint32_t)(255.0f * fade * gk), dg = 0xff000000u | g2 << 16 | g2 << 8 | g2;
                    for (int e = 0; e < 2; e++) for (int j = 0; j < 3; j++) { RVert *o = &q[e * 3 + j]; float off = (float)(j - 1) * R[e] * 2.4f; o->x = P[e][0] + nx * off; o->y = P[e][1] + ny * off; o->diffuse = dg; }
                    r_draw(&ts, 4, q, 6, qi, 12); } }
            continue; } }
        for (int layer = 0; layer < 2; layer++) {
            float hw = b->width * 0.5f * fl * (layer ? 0.35f : 1.0f);
            float ra = hw * fx * pa[3], rc = hw * fx * pc[3]; if (ra < 1.0f) ra = 1.0f; if (rc < 1.0f) rc = 1.0f;
            float k = fade * (layer ? 0.9f : 0.75f); uint32_t col = layer ? ((uint32_t)(255 * k) << 16 | (uint32_t)(235 * k) << 8 | (uint32_t)(220 * k))
                                                                         : ((uint32_t)(cr * k) << 16 | (uint32_t)(cg * k) << 8 | (uint32_t)(cb * k));
            const float *P[2] = { pa, pc }; float R[2] = { ra, rc };
            for (int e = 0; e < 2; e++) for (int j = 0; j < 3; j++) { RVert *q = &v[layer * 6 + e * 3 + j]; memset(q, 0, sizeof *q);
                float off = (float)(j - 1) * R[e]; q->x = P[e][0] + nx * off; q->y = P[e][1] + ny * off; q->z = P[e][2]; q->w = P[e][3];
                q->diffuse = 0xff000000u | (j == 1 ? col : 0); }
        }
        r_draw(&s, 4 /* triangle list */, v, 12, ix, 24);
    }
}
/* c510: per camera. Main view: drawn once per frame at the first 2D (z ALWAYS) draw after its scene (HUD), or at present.
   Zoom window / other views of the player's mech: drawn when that camera's scene ends (the next StartDraw) or at its first
   2D draw, if it drew depth-tested geometry. */
static uint32_t lb_camno, lb_zdone = 0xffffffffu, lb_view_depth;
static int lb_zoom_cam(void) {
    if (sp_cur.ident || !sp_cur.qok || sp_cur.kind != 2 || !sp_main_ok) return 0;
    const float *M = sp_cur.w2c; if (fabsf(M[12]) + fabsf(M[13]) + fabsf(M[14]) < 1e-6f) return 0;   /* orthographic */
    /* The target model uses the same perspective renderer as the zoom inset.
       Reject its small viewport even when its camera is close to the player. */
    if (fabsf(sp_cur.vp[3] - sp_cur.vp[1]) < 0.15f ||
        fabsf(sp_cur.vp[2] - sp_cur.vp[0]) < 0.15f) return 0;
    float dx = sp_cur.c2w[3] - sp_main.c2w[3], dy = sp_cur.c2w[7] - sp_main.c2w[7], dz = sp_cur.c2w[11] - sp_main.c2w[11];
    return dx * dx + dy * dy + dz * dz < 5.0f * 5.0f; }   /* c513: the zoom view looks from your eye; the target window's camera (same 0x528948 path) sits near the target - 100 m let it in (user: an extra laser in the target window and over the left of the screen) */
static void lb_zoom_flush(void) {
    if (lb_zdone == lb_camno || lb_depth_draws == lb_view_depth || !lb_zoom_cam() || !surf_is_screen(cur_rt)) return;
    lb_zdone = lb_camno; static int n; if (n++ < 3) fprintf(stderr, "[laserbeam] beams drawn in the view from %08x (%.0f x %.0f at %.0f, %.0f)\n", sp_cur.ret, sp_cur.map[0], sp_cur.map[1], sp_cur.map[2], sp_cur.map[3]);
    lb_draw_all(&sp_cur, 0); }
static void lb_main_flush(void) {
    if (lb_drawn_seq == lb_seq || lb_depth_draws == lb_main_depth || !surf_is_screen(cur_rt)) return;
    lb_drawn_seq = lb_seq; lb_draw_all(&sp_main, 1); }
void lb_cam_switch(uint32_t next_ret) {   /* c510: from host_mlr_startdraw, before the new camera is taken */
    if (sp_main_ok) {
        lb_zoom_flush();
        if (sp_cur.kind == 3 && next_ret != sp_cur.ret) lb_main_flush();
    }
    lb_camno++;
    lb_view_depth = lb_depth_draws; }
static void lb_maybe_flush(void) {   /* from rg_prepare: the first z-ALWAYS 2D draw after the main camera drew its scene = HUD */
    if (!sp_main_ok) return;
    if (!surf_is_screen(cur_rt)) return;
    if (sp_main.seq != lb_seq) {
        lb_seq = sp_main.seq;
        lb_main_depth = lb_depth_draws;
    }
    /* Count scene depth draws independently of the optional sun-shadow receiver path. */
    if (rs_.rs[23] != 8 && rstate[7] && rs_.rs[14] && (sp_cur.kind == 2 || sp_cur.kind == 3)) {
        lb_depth_draws++;
        lb_zmode = rstate[7];
        if (lb_zmode == 2) { float m33 = rs_.proj[10], m43 = rs_.proj[14], wn = 1.0f, wf = 50000.0f;
            if (m33 > 1.0001f || (m33 > 0 && m33 < 0.9999f)) { float nn = -m43 / m33, ff = m33 * nn / (m33 - 1.0f); if (nn > 0 && ff > nn) { wn = nn; wf = ff; } }
            lb_wn = wn; lb_wf = wf; } }
    if (!rs_.rhw || rs_.rs[23] != 8) return;
    if (lb_zoom_cam()) { lb_zoom_flush(); return; }   /* 2D draws after a zoom view: its beams (the main ones were drawn at the camera switch) */
    lb_main_flush();
}
static void lb_present(void) {   /* fallback: no HUD draw this frame */
    if (!sp_main_ok) return;
    if (!surf_is_screen(cur_rt)) return; lb_zoom_flush();
    if (lb_drawn_seq == sp_main.seq) return; lb_drawn_seq = sp_main.seq; lb_draw_all(&sp_main, 1);
}

/* c507 trail capture removed in c508 (it took unrelated effect draws); kept as a no-op for the draw hooks */
static int lb_eat(const RVert *v, int nv) { (void)v; (void)nv; return 0; }
