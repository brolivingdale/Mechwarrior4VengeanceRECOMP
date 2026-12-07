/* c472: MW3-style cockpit additions, drawn in the cockpit view only (the cockpit cage was drawn this frame: an opaque shape at the
   camera's eye, nearer than ~7 m), between the 3D scene and the HUD (first screen draw with pre-transformed w = 1 and depth
   func ALWAYS = the game's 2D layer):
   - canopy glass: faint reflection streaks over the view (MW3 cpit_window)
   - canopy frame: an overhead strut across the top (MW3 CPIT03) and two slanted side pillars (MW3 CPIT07)
   - cracks (MW3 cpit_crack01) - cockpit hits; the hit trigger is not wired yet (cp_crack() exists, nothing calls it)
   Textures: mw4x\cockpit\*.rgba ("RGBA", u32 w, u32 h, w*h*4 bytes). Settings: mw4x\cockpit.ini (created on first use, re-read
   when saved): Enabled, Glass (0..1 strength), Frame (0/1), TopHeight / PillarTop / PillarBottom (fractions of the screen),
   PillarLength (fraction of the screen height), FrameShade (0..1 brightness). */
static int cp_on = 0, cp_frame = 1;   /* c473: off by default - the user wants remodelled cockpit models, not texture overlays */ static float cp_glass = 0.45f, cp_top = 0.045f, cp_pt = 0.05f, cp_pb = 0.022f, cp_plen = 0.62f, cp_shade = 0.6f;
static uint32_t cp_cage_frame = 0xffffffffu, cp_done_frame = 0xffffffffu, cp_tex[4]; static int cp_tw[4], cp_th[4], cp_loaded; static time_t cp_ini_t;
static float cp_crack_x[8], cp_crack_y[8], cp_crack_s[8]; static int cp_ncrack;
static void cp_crack(void) { if (cp_ncrack >= 8) return; uint32_t r = (uint32_t)(r_now_ms() * 7919.0); cp_crack_x[cp_ncrack] = 0.15f + (r % 1000) / 1000.0f * 0.7f; cp_crack_y[cp_ncrack] = 0.1f + ((r / 1000) % 1000) / 1000.0f * 0.5f; cp_crack_s[cp_ncrack] = 0.18f + ((r / 1000000) % 100) / 1000.0f; cp_ncrack++; }
static void cp_ini(void) {
    char fnb[600]; const char *fn = gpath("C:\\MW4\\mw4x\\cockpit.ini", fnb); struct stat st;
    if (stat(fn, &st)) { FILE *o = fopen(fn, "w"); if (o) { fprintf(o, "; MW4x64 cockpit additions (cockpit view only), re-read when saved\n[cockpit]\n; 0 = off\nEnabled=0\n; canopy glass reflections, 0 = off .. 1 = strong\nGlass=0.45\n; overhead strut and side pillars (0 = off)\nFrame=1\n; strut height, pillar width at the top / bottom (fractions of the screen width / height)\nTopHeight=0.045\nPillarTop=0.05\nPillarBottom=0.022\n; how far down the pillars reach (fraction of the screen height)\nPillarLength=0.62\n; frame brightness 0..1\nFrameShade=0.6\n"); fclose(o); }
        if (stat(fn, &st)) return; }
    if (st.st_mtime == cp_ini_t) return; cp_ini_t = st.st_mtime;
    FILE *f = fopen(fn, "r"); if (!f) return; char l[300];
    while (fgets(l, sizeof l, f)) { char k[64]; float v; if (l[0] == ';' || l[0] == '[' || sscanf(l, " %63[^= ] = %f", k, &v) != 2) continue;
        if (!strcasecmp(k, "Enabled")) cp_on = v != 0; else if (!strcasecmp(k, "Glass")) cp_glass = v < 0 ? 0 : v > 1 ? 1 : v; else if (!strcasecmp(k, "Frame")) cp_frame = v != 0;
        else if (!strcasecmp(k, "TopHeight")) cp_top = v < 0 ? 0 : v > 0.3f ? 0.3f : v; else if (!strcasecmp(k, "PillarTop")) cp_pt = v < 0 ? 0 : v > 0.3f ? 0.3f : v;
        else if (!strcasecmp(k, "PillarBottom")) cp_pb = v < 0 ? 0 : v > 0.3f ? 0.3f : v; else if (!strcasecmp(k, "PillarLength")) cp_plen = v < 0 ? 0 : v > 1 ? 1 : v;
        else if (!strcasecmp(k, "FrameShade")) cp_shade = v < 0 ? 0 : v > 1 ? 1 : v; }
    fclose(f); fprintf(stderr, "[cockpit] %s: %s, glass %.2f, frame %d (top %.3f, pillars %.3f..%.3f, length %.2f, shade %.2f)\n", fn, cp_on ? "on" : "off", cp_glass, cp_frame, cp_top, cp_pt, cp_pb, cp_plen, cp_shade);
}
static void cp_load(void) {
    if (cp_loaded) return; cp_loaded = 1; static const char *nm[4] = { "glass", "crack", "top", "pillar" };
    for (int i = 0; i < 4; i++) { char g[200], fnb[600]; snprintf(g, sizeof g, "C:\\MW4\\mw4x\\cockpit\\%s.rgba", nm[i]); const char *fn = gpath(g, fnb);
        FILE *f = fopen(fn, "rb"); uint8_t h[12]; uint32_t w = 0, hh = 0;
        if (f && fread(h, 1, 12, f) == 12 && !memcmp(h, "RGBA", 4)) { memcpy(&w, h + 4, 4); memcpy(&hh, h + 8, 4); }
        if (w && hh && w <= 2048 && hh <= 2048) { uint8_t *d = malloc((size_t)w * hh * 4); if (d && fread(d, 1, (size_t)w * hh * 4, f) == (size_t)w * hh * 4) { cp_tex[i] = r_tex_new(); if (cp_tex[i]) { r_tex_upload(cp_tex[i], RF_RGBA8, (int)w, (int)hh, d, (int)w * 4); cp_tw[i] = (int)w; cp_th[i] = (int)hh; } } free(d); }
        if (f) fclose(f);
        fprintf(stderr, "[cockpit] texture %s: %s\n", fn, cp_tex[i] ? "loaded" : "missing"); }
}
static void cp_quad(const RState *st, uint32_t tex, const float xy[4][2], const float uv[4][2], uint32_t col) {
    RState s = *st; s.tex[0] = tex; RVert v[4]; memset(v, 0, sizeof v);
    for (int i = 0; i < 4; i++) { v[i].x = xy[i][0]; v[i].y = xy[i][1]; v[i].z = 0.0f; v[i].w = 1.0f; v[i].diffuse = col; v[i].specular = 0xff000000u; v[i].u0 = uv[i][0]; v[i].v0 = uv[i][1]; }
    static const uint16_t ix[6] = { 0, 1, 2, 0, 2, 3 }; r_draw(&s, 4, v, 4, ix, 6);
}
/* called from shadow_draw for every screen draw before it is issued */
static void cp_hook(const RVert *v, int n) {
    if (cp_done_frame == frames_drawn || cp_cage_frame != frames_drawn || n < 1 || v[0].w < 0.999f || rstate[23] != 8) return;
    cp_done_frame = frames_drawn;
    { static uint32_t lf; if (frames_drawn - lf > 120) { lf = frames_drawn; cp_ini(); } }
    if (!cp_on) return;
    cp_load();
    float W = (float)(int32_t)R32(0x79d5d8), H = (float)(int32_t)R32(0x79d5dc); if (!(W > 0 && H > 0)) return;
    RState s = rs_;   /* the HUD draw's state, turned into: alpha blended, no depth, no culling, texture x vertex colour */
    s.rhw = 1; s.has_diffuse = 1; s.has_specular = 0; s.ntex = 1; s.tex[1] = 0; s.shp[0] = 0; s.shb[0] = 0; s.decal_mul = 0;
    s.rs[7] = 0; s.rs[14] = 0; s.rs[15] = 0; s.rs[27] = 1; s.rs[19] = 5; s.rs[20] = 6; s.rs[22] = 1; s.rs[28] = 0; s.rs[29] = 0; s.rs[41] = 0;
    s.tss[0][1] = 4; s.tss[0][2] = 2; s.tss[0][3] = 0; s.tss[0][4] = 4; s.tss[0][5] = 2; s.tss[0][6] = 0; s.tss[0][11] = 0; s.tss[0][13] = 1; s.tss[0][14] = 1;
    s.tss[0][16] = 2; s.tss[0][17] = 2; s.tss[0][18] = 1; s.tss[0][24] = 0; s.tss[1][1] = 1; s.tss[1][4] = 1;
    if (cp_glass > 0 && cp_tex[0]) { float xy[4][2] = { { 0, 0 }, { W, 0 }, { W, H }, { 0, H } }, uv[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
        cp_quad(&s, cp_tex[0], xy, uv, (uint32_t)(cp_glass * 255) << 24 | 0xffffffu); }
    for (int i = 0; i < cp_ncrack && cp_tex[1]; i++) { float cx = cp_crack_x[i] * W, cy = cp_crack_y[i] * H, r = cp_crack_s[i] * H;
        float xy[4][2] = { { cx - r, cy - r }, { cx + r, cy - r }, { cx + r, cy + r }, { cx - r, cy + r } }, uv[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
        cp_quad(&s, cp_tex[1], xy, uv, 0xe0ffffffu); }
    if (cp_frame) { uint8_t g = (uint8_t)(cp_shade * 255); uint32_t col = 0xff000000u | (uint32_t)g << 16 | (uint32_t)g << 8 | g;
        if (cp_top > 0 && cp_tex[2]) { float th = cp_top * H, rep = W / (th * cp_tw[2] / (float)cp_th[2]);
            float xy[4][2] = { { 0, 0 }, { W, 0 }, { W, th }, { 0, th } }, uv[4][2] = { { 0, 0 }, { rep, 0 }, { rep, 1 }, { 0, 1 } }; cp_quad(&s, cp_tex[2], xy, uv, col); }
        if (cp_plen > 0 && cp_tex[3]) { float y0 = cp_top * H * 0.5f, y1 = cp_plen * H, a = cp_pt * W, b = cp_pb * W, rep = (y1 - y0) / (a * cp_th[3] / (float)cp_tw[3]);
            float L[4][2] = { { 0, y0 }, { a, y0 }, { b, y1 }, { 0, y1 } }, R[4][2] = { { W - a, y0 }, { W, y0 }, { W, y1 }, { W - b, y1 } };
            float uvL[4][2] = { { 0, 0 }, { 1, 0 }, { 1, rep }, { 0, rep } }, uvR[4][2] = { { 1, 0 }, { 0, 0 }, { 0, rep }, { 1, rep } };
            cp_quad(&s, cp_tex[3], L, uvL, col); cp_quad(&s, cp_tex[3], R, uvR, col); } }
    { static int nl; if (nl < 3) { nl++; fprintf(stderr, "[cockpit] additions drawn (frame %u): glass %.2f, frame %d, cracks %d\n", frames_drawn, cp_glass, cp_frame, cp_ncrack); } }
}
