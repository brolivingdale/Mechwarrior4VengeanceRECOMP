/* c611 / c613 / c614 (Claude): enhanced rain - part of "Enhanced effects" (mod options, [gfx] enhanced_fx).
   With Enhanced effects on, a mission's own rain is recognised by its draws and replaced:
     - the game's rain: the gosFX ShardCloud 'Moving_rain' / 'Moving_light_rain' (mwx / mwx3 'rain' / 'light_rain'): untextured,
       alpha blended triangle lists whose vertex colour is (0.60, 0.70, 0.82) x fade. Those draws are not drawn any more (rn_eat)
       and their triangle count gives the strength (heavy rain ~ 384 shards, light ~ 128).
     - streaks: thin wind-tilted rain streaks in a box around the camera, one pass after the 3D scene (with the laser beams,
       before the HUD), depth tested (rn_draw)
     - wet world (shader, render_d3d11.c 'NORAIN' block, rn_params -> b4 rnp / rnq): surfaces darker and glossier as they get wet
       (wetness rises over ~15 s of rain, dries over ~90 s), puddles with a sharp sun glint and sky reflection on flat ground,
       expanding ripple rings on flat wet ground and water near you, drops that stay on mech / vehicle armour (texture space)
       and streaks running down their steep sides, a cool rain haze in the distance
     - cockpit glass: drops that land, sit and slide down the glass in the cockpit view (rn_glass)
   Switches: MW4X64_RAIN=1 forces it on in any mission (look / test, run_win_rain.bat), MW4X64_RAIN=0 keeps the game's rain.
   Tunables: MW4X64_RAINDROPS (streaks at full strength, 2400), MW4X64_RAINWIND "x,z" m/s (3,1.5), MW4X64_RAINALPHA (0.30),
   MW4X64_RAINGLASS=0 (no cockpit drops). */
#define RN_MAX 6000
static int rn_mode = -2, rn_n; static float rn_b[RN_MAX][3], rn_wx = 3.0f, rn_wz = 1.5f, rn_alpha = 0.40f;   /* c622: alpha 0.40 (was 0.30) */ static int rn_glass_override = -1;
extern int host_enhanced_rain(void);
extern int host_cockpit_raindrops(void);
static int rn_glass_enabled(void) {
    return rn_glass_override >= 0 ? rn_glass_override : host_cockpit_raindrops();
}
static uint32_t rn_seen_frame = 0xfff00000u, rn_tri_frame, rn_tris, rn_tris_last; static float rn_str = 0.0f, rn_wet = 0.0f; static double rn_t_last = -1;
static uint32_t rn_eaten; static double rn_seen_t = -1e9;   /* c616: time (s) the game's rain was last drawn */
/* c619: rain kept apart from snow / other weather. The colour test alone took other effects for rain (and the wetness of
   one mission was carried into the next, e.g. a snow map). Now: everything is reset when a mission loads; a draw that
   passes the colour test is only a candidate (still drawn by the game) until its texture has shown such draws in 60
   frames (gaps under 30 frames); then that texture is THE rain of this mission and only it is replaced. */
static uint32_t rn_tex = 0xffffffffu, rn_ct[4], rn_cf[4], rn_cd[4], rn_cn[4]; static int rn_cused[4], rn_logn, rn_candlog;
static void rn_reset(void) {
    if (rn_tex != 0xffffffffu || rn_wet > 0) fprintf(stderr, "[rain] mission load: enhanced rain reset (was %s, wetness %.2f)\n", rn_tex != 0xffffffffu ? "on" : "off", rn_wet);
    rn_tex = 0xffffffffu; memset(rn_cused, 0, sizeof rn_cused); rn_wet = rn_str = 0; rn_seen_t = -1e9; rn_seen_frame = 0xfff00000u; rn_tris = rn_tris_last = 0; rn_logn = rn_candlog = 0; }
static void rn_load_check(void) { static int loading; if (in_guard_until) { if (!loading) { loading = 1; rn_reset(); } } else loading = 0; }
static void rn_init(void) {
    const char *e = getenv("MW4X64_RAIN"); rn_mode = e && *e == '1' ? 1 : e && *e == '0' ? 0 : -1;   /* 1 forced on, 0 off, -1 = follow the mission's rain */
    e = getenv("MW4X64_RAINDROPS"); rn_n = e ? atoi(e) : 2400; if (rn_n < 100) rn_n = 100; if (rn_n > RN_MAX) rn_n = RN_MAX;
    e = getenv("MW4X64_RAINWIND"); if (e) { float a, b; if (sscanf(e, "%f,%f", &a, &b) == 2 && fabsf(a) < 30 && fabsf(b) < 30) { rn_wx = a; rn_wz = b; } }
    e = getenv("MW4X64_RAINALPHA"); if (e) { float a = (float)atof(e); if (a > 0 && a <= 1) rn_alpha = a; }
    e = getenv("MW4X64_RAINGLASS"); rn_glass_override = e && *e ? *e != '0' : -1;
    uint32_t s = 0x1234567u; for (int i = 0; i < rn_n; i++) for (int k = 0; k < 3; k++) { s = s * 1664525u + 1013904223u; rn_b[i][k] = (float)(s >> 8) / 16777216.0f; }
    fprintf(stderr, "[rain] c613 enhanced rain: %s, %d streaks at full strength, wind %.1f / %.1f m/s, alpha %.2f, cockpit drops %s\n",
        rn_mode == 1 ? "FORCED ON (MW4X64_RAIN=1)" : rn_mode == 0 ? "off (MW4X64_RAIN=0)" : "replaces the mission's rain while Enhanced effects is on",
        rn_n, rn_wx, rn_wz, rn_alpha, rn_glass_enabled() ? "on" : "off"); }
static int rn_fx(void) { if (rn_mode == -2) rn_init(); return rn_mode == 1 || (rn_mode == -1 && fx_on() && host_enhanced_rain()); }
static int rn_active(void) { if (!rn_fx()) return 0; double ds = lb_now() / 1000.0 - rn_seen_t; return rn_mode == 1 || (ds >= 0 && ds < 5.0); }   /* c621: the game's rain effect drawn within 5 s (host_fx_shard_draw) */   /* c616: the game's rain drawn within 25 s (was 90 frames: it is not drawn in every view - looking up / down switched the rain on and off) */
/* from shadow_draw (every screen draw): 1 = this is the game's rain and enhanced rain replaces it (do not draw) */
static int rn_eat(const RVert *v, int n, int prim, int screen) { (void)v; (void)n; (void)prim; (void)screen; rn_load_check(); return 0; }   /* c621: draws are no longer guessed from their colour (see host_fx_shard_draw) */
/* c621: the rain switch. The game's rain is a gosFX::ShardCloud effect (vtable 0x757878, class data 0x822b1c) whose
   specification is named like 'rain' / 'light_rain' / 'Moving_rain'. gen_patches.py calls this at the start of
   ShardCloud::Draw (0x50db40, thiscall, ret 4) with the effect: effect +0x10 = specification, specification +0x4 = name
   (MString char *), effect +0xa0 = live particles. While such an effect is drawn the enhanced rain is on (held 5 s), and
   with Enhanced effects on the game's own rain cloud is not drawn (return 1 = skip the draw). Snow, sparks and every other
   ShardCloud are left alone. Every distinct ShardCloud name is logged once ("[weather] ..."). */
static int rn_is_rain_name(const char *nm) {
    char l[72]; int k = 0; for (; nm[k] && k < 71; k++) l[k] = (char)tolower((unsigned char)nm[k]); l[k] = 0;
    for (const char *p = strstr(l, "rain"); p; p = strstr(p + 1, "rain")) if (p == l || !isalpha((unsigned char)p[-1])) return 1;   /* not 'terrain' / 'train' */
    return 0; }
int host_fx_shard_draw(uint32_t fx) {
    if (fx < 0x10000u || !gok(fx, 0xb0)) return 0;
    uint32_t spec = R32(fx + 0x10u); if (spec < 0x10000u || !gok(spec, 8)) return 0;
    uint32_t sp = R32(spec + 4u); char nm[72]; int k = 0;
    if (sp >= 0x10000u && gok(sp, 1)) for (; k < 71; k++) { uint8_t c = R8(sp + (uint32_t)k); if (!c || c < 32 || c > 126) break; nm[k] = (char)c; }
    nm[k] = 0;
    int rain = k > 0 && rn_is_rain_name(nm);
    { static char seen[24][72]; static int ns; int known = 0; for (int i = 0; i < ns; i++) if (!strcmp(seen[i], nm)) known = 1;
      if (!known && ns < 24) { snprintf(seen[ns], 72, "%s", nm); ns++; fprintf(stderr, "[weather] effect '%s' (gosFX ShardCloud, %u particles) playing - %s\n", nm, R32(fx + 0xa0u), rain ? "RAIN: enhanced rain switch on" : "not rain, left alone"); } }
    if (!rain) return 0;
    if (rn_mode == -2) rn_init();
    rn_load_check();
    if (rn_tri_frame != frames_drawn) { rn_tris_last = rn_tri_frame + 1 == frames_drawn ? rn_tris : 0; rn_tri_frame = frames_drawn; rn_tris = 0; }
    rn_tris += R32(fx + 0xa0u); rn_seen_frame = frames_drawn; rn_seen_t = lb_now() / 1000.0;
    if (rn_mode == 0 || !rn_fx()) return 0;   /* Enhanced effects off / MW4X64_RAIN=0: the game's rain stays */
    rn_eaten++; return 1; }
/* once a frame from point_lights: wetness / strength -> PLC rnp, rnq */
static void rn_params(float *d) {
    if (rn_mode == -2) rn_init();
    rn_load_check();   /* c619 */
    double now = lb_now() / 1000.0; float dt = rn_t_last < 0 ? 0 : (float)(now - rn_t_last); rn_t_last = now; if (!(dt >= 0) || dt > 0.25f) dt = 0;
    int act = rn_active();
    float target = rn_mode == 1 ? 1.0f : (float)(rn_tris > rn_tris_last ? rn_tris : rn_tris_last) / 300.0f;   /* c621: live rain particles of the game's rain cloud(s) / 300 */ if (target < 0.35f) target = 0.35f; if (target > 1) target = 1;
    if (act && frames_drawn - rn_seen_frame > 90u) target = rn_str > 0.35f ? rn_str : 0.35f;   /* c616: not seen just now - keep the strength */
    if (act) { rn_str += (target - rn_str) * (dt * 0.5f > 1 ? 1 : dt * 0.5f); if (rn_str < 0.05f) rn_str = 0.05f; rn_wet += dt / 15.0f; if (rn_wet > 1) rn_wet = 1; }
    else { rn_wet -= dt / 90.0f; if (rn_wet < 0) rn_wet = 0; if (rn_wet == 0) rn_str = 0; }
    { static int was; if (act != was) { was = act; fprintf(stderr, "[rain] enhanced rain %s (strength %.2f, wetness %.2f)\n", act ? "STARTS" : "stops - surfaces dry slowly", rn_str, rn_wet); } }
    int on = rn_fx() && rn_wet > 0.001f;
    d[0] = on ? rn_wet * (0.6f + 0.4f * (rn_str > 0 ? rn_str : 1)) : 0; d[1] = (float)fmod(now, 600.0); d[2] = rn_str; d[3] = on && act ? 1.0f : 0.0f;
    d[4] = rn_wx; d[5] = rn_wz; d[6] = on ? 1.0f : 0.0f; d[7] = on ? 1.0f : 0.0f; }
static float rn_wrap(float v, float c, float B) { float d = v - c; d -= B * floorf(d / B + 0.5f); return c + d; }   /* into [c - B/2, c + B/2) */
static RState rn_state(const MlrCam *cam) {
    RState s = rs_; (void)cam;
    { int32_t W = (int32_t)R32(0x79d5d8), H = (int32_t)R32(0x79d5dc); if (W > 0 && H > 0) { s.vp_x = 0; s.vp_y = 0; s.vp_w = (float)W; s.vp_h = (float)H; s.vp_minz = 0; s.vp_maxz = 1; } }
    s.rs[27] = 1; s.rs[19] = 5; s.rs[20] = 6;            /* alpha blend */
    s.rs[7] = 1; s.rs[14] = 0; s.rs[23] = 4;             /* depth test LESSEQUAL, no depth write */
    s.rs[28] = 0; s.rs[15] = 0; s.rs[22] = 1; s.rs[137] = 0;
    s.tex[0] = s.tex[1] = 0; s.rhw = 1; s.has_diffuse = 1; s.has_specular = 0; s.has_normal = 0; s.ntex = 0;
    s.tss[0][1] = 2; s.tss[0][2] = 0; s.tss[0][4] = 2; s.tss[0][5] = 0; s.tss[1][1] = 1; s.tss[1][4] = 1;   /* diffuse colour and alpha */
    s.shp[0] = 0; s.shb[0] = 0; s.shb[2] = 0; s.decal_mul = 0; s.decal_nozw = 0;
    return s; }
/* cockpit glass drops: a small round drop sprite (made here), drops land at random, sit, some run down the glass */
#define RG_N 48
static struct { float x, y, r, life, age, vy; int run; } rg_d[RG_N];
static uint32_t rg_tex; static int rg_tried; static double rg_t_last = -1, rg_spawn_acc;
static void rg_make_tex(void) {
    rg_tried = 1; const int S = 64; uint8_t *p = malloc((size_t)S * S * 4); if (!p) return;
    for (int y = 0; y < S; y++) for (int x = 0; x < S; x++) {
        float u = (x + 0.5f) / S * 2 - 1, v = (y + 0.5f) / S * 2 - 1, r = sqrtf(u * u + v * v); uint8_t *q = p + ((size_t)y * S + x) * 4;
        float a = r < 1 ? 1 : 0; float rim = r > 0.72f && r < 1 ? (r - 0.72f) / 0.28f : 0;           /* darker rim (the drop bends the light) */
        float hl = expf(-((u + 0.35f) * (u + 0.35f) + (v + 0.4f) * (v + 0.4f)) * 40.0f);          /* small bright spot, upper left */
        float lo = expf(-((u - 0.25f) * (u - 0.25f) + (v - 0.45f) * (v - 0.45f)) * 18.0f) * 0.5f; /* soft light at the bottom */
        float c = 0.62f + 0.38f * hl + 0.2f * lo - 0.35f * rim; if (c < 0) c = 0; if (c > 1) c = 1;
        float al = a * (0.22f + 0.45f * rim + 0.6f * hl + 0.2f * lo); if (al > 1) al = 1;
        q[0] = (uint8_t)(c * 230); q[1] = (uint8_t)(c * 238); q[2] = (uint8_t)(c * 250); q[3] = (uint8_t)(al * 255); }
    rg_tex = r_tex_new(); if (rg_tex) r_tex_upload(rg_tex, RF_RGBA8, S, S, p, S * 4); free(p); }
static void rg_draw(void) {
    if (!rn_glass_enabled() || cp_cage_frame + 2u < frames_drawn) { rg_t_last = -1; return; }   /* cockpit view only */
    if (!rg_tried) rg_make_tex(); if (!rg_tex) return;
    int32_t W = (int32_t)R32(0x79d5d8), H = (int32_t)R32(0x79d5dc); if (W <= 0 || H <= 0) return;
    double now = lb_now() / 1000.0; float dt = rg_t_last < 0 ? 0 : (float)(now - rg_t_last); rg_t_last = now; if (!(dt >= 0) || dt > 0.25f) dt = 0;
    int act = rn_active(); float sc = (float)H / 1080.0f;
    if (act) { rg_spawn_acc += dt * (2.0f + 10.0f * rn_str);
        while (rg_spawn_acc >= 1) { rg_spawn_acc -= 1; int k = -1; for (int i = 0; i < RG_N && k < 0; i++) if (rg_d[i].age >= rg_d[i].life) k = i; if (k < 0) break;
            uint32_t h = (uint32_t)(now * 1000.0) * 2654435761u ^ (uint32_t)k * 40503u; h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15;
            rg_d[k].x = (float)(h & 1023) / 1023.0f * W; rg_d[k].y = (float)(h >> 10 & 1023) / 1023.0f * H * 0.78f;   /* not on the dashboard */
            rg_d[k].r = (5.0f + (float)(h >> 20 & 15)) * sc; rg_d[k].life = 3.0f + (float)(h >> 24 & 7); rg_d[k].age = 0;
            rg_d[k].run = (h >> 27 & 3) == 0; rg_d[k].vy = rg_d[k].run ? (30.0f + (float)(h >> 29 & 3) * 25.0f) * sc : 0; } }
    RState s = rn_state(&sp_main); s.rs[7] = 0; s.rs[23] = 8;   /* on the glass: no depth test */
    s.tex[0] = rg_tex; s.ntex = 1; s.tss[0][1] = 4; s.tss[0][2] = 2; s.tss[0][3] = 0; s.tss[0][4] = 4; s.tss[0][5] = 2; s.tss[0][6] = 0;   /* texture x diffuse */
    s.tss[0][13] = 3; s.tss[0][14] = 3; s.tss[0][16] = 2; s.tss[0][17] = 2; s.tss[0][11] = 0;
    RVert v[RG_N * 4]; uint16_t ix[RG_N * 6]; int nq = 0;
    for (int i = 0; i < RG_N; i++) { if (rg_d[i].age >= rg_d[i].life) continue;
        rg_d[i].age += dt; if (rg_d[i].run && rg_d[i].age > 0.6f) rg_d[i].y += rg_d[i].vy * dt;
        float f = rg_d[i].age < 0.15f ? rg_d[i].age / 0.15f : rg_d[i].life - rg_d[i].age < 1.0f ? (rg_d[i].life - rg_d[i].age) : 1; if (f <= 0) continue; if (!act) f *= 0.8f;
        float r = rg_d[i].r, ry = rg_d[i].run && rg_d[i].age > 0.6f ? r * 1.6f : r;   /* a running drop stretches */
        uint32_t A = (uint32_t)(f * 255.0f) & 255, col = A << 24 | 0xffffffu; RVert *o = v + nq * 4; memset(o, 0, 4 * sizeof *o);
        float xs[4] = { -r, r, r, -r }, ys[4] = { -ry, -ry, ry, ry }, us[4] = { 0, 1, 1, 0 }, vs[4] = { 0, 0, 1, 1 };
        for (int k = 0; k < 4; k++) { o[k].x = rg_d[i].x + xs[k]; o[k].y = rg_d[i].y + ys[k]; o[k].z = 0; o[k].w = 1; o[k].diffuse = col; o[k].specular = 0xff000000u; o[k].u0 = us[k]; o[k].v0 = vs[k]; }
        uint16_t b = (uint16_t)(nq * 4); uint16_t *q = ix + nq * 6; q[0] = b; q[1] = b + 1; q[2] = b + 2; q[3] = b; q[4] = b + 2; q[5] = b + 3; nq++; }
    if (nq) r_draw(&s, 4, v, nq * 4, ix, nq * 6); }
static void rn_draw(const MlrCam *cam, int main_view) {
    if (rn_mode == -2) rn_init();
    if (!main_view || !cam || !cam->qok) return;
    if (rn_fx() && rn_mode != 0) rg_draw();
    if (!rn_active()) return;
    const MlrCam *keep = lb_cam; lb_cam = cam;
    RState s = rn_state(cam);
    const float *M = cam->w2c; float fx = sqrtf(M[0] * M[0] + M[1] * M[1] + M[2] * M[2]) * fabsf(cam->map[0]);
    const float BX = 50.0f, BY = 32.0f, VY = -11.0f, TL = 0.075f;   /* box (m), fall speed (m/s), streak = 75 ms of travel */
    float vx = rn_wx, vz = rn_wz, cx = cam->c2w[3], cy = cam->c2w[7], cz = cam->c2w[11];
    double t = lb_now() / 1000.0;
    int nd = (int)((float)rn_n * (rn_mode == 1 ? 1.0f : (rn_str < 0.6f ? 0.6f : rn_str))); if (nd > rn_n) nd = rn_n;   /* c622: at least 60 % (light rain read as nearly nothing) */
    static RVert v[4 * 1000]; static uint16_t ix[6 * 1000]; static int ixok;
    if (!ixok) { for (int q = 0; q < 1000; q++) { uint16_t b = (uint16_t)(q * 4); uint16_t *o = ix + q * 6; o[0] = b; o[1] = b + 1; o[2] = b + 2; o[3] = b; o[4] = b + 2; o[5] = b + 3; } ixok = 1; }
    int nq = 0, drawn = 0, why[4] = { 0, 0, 0, 0 };   /* c622: near camera, not projected, off screen, too far */
    for (int i = 0; i < nd; i++) {
        /* c623: every drop falls from its own height (c611 added the height offset to the phase as well, the two cancelled and ALL
           drops were at one height: a single flat sheet of streaks that swept down through the box - the rain looked broken) */
        double tt = fmod(t, 3600.0);
        float p[3] = { (float)(rn_b[i][0] * BX + vx * tt), (float)(rn_b[i][1] * BY + VY * tt), (float)(rn_b[i][2] * BX + vz * tt) };
        p[0] = rn_wrap(p[0], cx, BX); p[1] = rn_wrap(p[1], cy, BY); p[2] = rn_wrap(p[2], cz, BX);
        float d2 = (p[0] - cx) * (p[0] - cx) + (p[1] - cy) * (p[1] - cy) + (p[2] - cz) * (p[2] - cz); if (d2 < 1.0f) { why[0]++; continue; }
        float q2[3] = { p[0] - vx * TL, p[1] - VY * TL, p[2] - vz * TL }, pa[4], pb[4], wa, wb;
        if (!lb_proj(p, pa, &wa) || !lb_proj(q2, pb, &wb)) { why[1]++; continue; }
        if (pa[0] < -50 || pa[0] > cam->map[2] * 2 + 50 || pa[1] < -50 || pa[1] > cam->map[3] * 2 + 50) { why[2]++; continue; }
        float dx = pb[0] - pa[0], dy = pb[1] - pa[1], dl = sqrtf(dx * dx + dy * dy); if (dl < 0.5f) { dx = 0; dy = 1; dl = 1; }
        float nx = -dy / dl, ny = dx / dl;
        float ra = 0.006f * fx * pa[3], rb = 0.006f * fx * pb[3]; if (ra < 0.9f) ra = 0.9f; if (rb < 0.9f) rb = 0.9f;   /* c622: at least ~2 px wide (was 1.2) */ if (ra > 2.5f) ra = 2.5f; if (rb > 2.5f) rb = 2.5f;
        float dist = sqrtf(d2), a = rn_alpha * (1.0f - dist / (0.5f * BX + 2.0f)); if (a <= 0.01f) { why[3]++; continue; }
        uint32_t A = (uint32_t)(a * 255.0f), col = A << 24 | 0xb8c4d0u;   /* cool grey-white */
        RVert *o = v + nq * 4; memset(o, 0, 4 * sizeof *o);
        o[0].x = pa[0] + nx * ra; o[0].y = pa[1] + ny * ra; o[1].x = pa[0] - nx * ra; o[1].y = pa[1] - ny * ra;
        o[2].x = pb[0] - nx * rb; o[2].y = pb[1] - ny * rb; o[3].x = pb[0] + nx * rb; o[3].y = pb[1] + ny * rb;
        for (int k = 0; k < 4; k++) { const float *P = k < 2 ? pa : pb; o[k].z = P[2]; o[k].w = P[3]; o[k].diffuse = k < 2 ? col : (col & 0x00ffffffu) | (A / 3) << 24; o[k].specular = 0xff000000u; }
        nq++; drawn++;
        if (nq == 1000) { r_draw(&s, 4, v, nq * 4, ix, nq * 6); nq = 0; } }
    if (nq) r_draw(&s, 4, v, nq * 4, ix, nq * 6);
    { static int nl; static double lt = -1e9; if (nl < 15 && t - lt > 20.0) { nl++; lt = t; fprintf(stderr, "[rain] streaks drawn: %d of %d (left out: at the camera %d, behind %d, off screen %d, too far %d; strength %.2f, wetness %.2f, game rain cloud draws replaced %u, camera at %.0f %.0f %.0f, screen map %.0f %.0f %.0f %.0f)\n",
        drawn, nd, why[0], why[1], why[2], why[3], rn_str, rn_wet, rn_eaten, cx, cy, cz, cam->map[0], cam->map[1], cam->map[2], cam->map[3]); } }   /* c622: every 20 s */
    lb_cam = keep; }
