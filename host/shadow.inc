/* c425 / c429: sun shadows like Core Critical (c425-c428 = probe, c429 = the shadows).
   The game transforms everything itself (MLR, MidLevelRenderer: all draws are XYZRHW, fvf 0x1c4), so world positions
   have to be rebuilt from the screen position + rhw with the camera MLR used for that draw.
   - MLRClipper::StartDraw 0x4f1200 (thiscall: camera_to_world*, clip_matrix*, fog*, background*, state*, z_value*,
     viewport a, b, c, d) copies the clip matrix to clipper+0x74, camera_to_world (LinearMatrix4D, 12 floats) to +0x44,
     world_to_camera to +0x14 and world_to_clip (16 floats) to +0xb4. Stuff matrices: element (row r, col c) at [c*4 + r],
     row vectors (clip_j = sum_r v_r * M[j*4 + r]). Screen mapping 0x4f67d0: MulX [0x822a04] = (d-b)*W, MulY [0x822a00] =
     (c-a)*H, AddX [0x8229fc] = b*W, AddY [0x8229f8] = a*H.
   - Lights: MLRInfiniteLight ctor 0x4e72e0 (vtable 0x756f3c), MLRLight base 0x4f4a90: +0x8 intensity, +0xc..+0x14 colour,
     +0x18 light_to_world (direction = its Z row: +0x20, +0x30, +0x40).
   Probe results (c427-c429): StartDraw 0x5288d6 = main world camera (usually the only one per frame), 0x528948 = a second
   camera (inset views set W [0x79d5d8] to their width), 0x54ae3e = the game's articulated-shadow pass (identity). Draws follow their StartDraw. Screen sx = u*MulX + AddX
   with u = x_c / w (Stuff camera: X left, Y up, Z forward). Sun = the MLR light 0x7556ec type, dir (0.577 -0.577 -0.577).
   c429: world position = Q * (sx*w, sy*w, w, 1) per camera (w = 1/rhw). Casters (opaque, z write, world camera of the full
   screen) are rebuilt in world space every frame and drawn into an orthographic sun depth map at the frame end
   (r_sun_shadow); the next frame's receivers (scene draws with a depth test) get P = sun * Q and darken toward the ambient
   level with 3x3 PCF. The game's own shadows are switched off (shadow mode 0) while this is on.
   MW4X64_SUNSHADOW=0 off (game shadows back) | _RANGE half size in m (120) | _SIZE map texels (4096) | _DARK colour factor in
   full shadow (0.55) | _BIAS depth bias in m (0.25) | _MINRECV objects smaller than this (m) get no shadow (4). MW4X64_SHADOWPROBE=0 = no probe logs. */
#include <math.h>
static int sp_on = -1;
static int sp_enabled(void) { if (sp_on < 0) { const char *e = getenv("MW4X64_SHADOWPROBE"); sp_on = !(e && *e == '0'); } return sp_on; }

typedef struct { float w2c[16]; float c2w[12]; float vp[4]; uint32_t c2w_ptr, clipper, ret; int ident; float Q[3][4]; int kind; int qok; uint32_t seq; float map[4]; } MlrCam;   /* c465: map = screen mapping MulX, MulY, AddX, AddY used for Q */   /* kind: 0 identity, 2 world inset, 3 world main */
static int screencast(void);   /* c435 */
static uint32_t st_rej[4];   /* c439 caster rejection counts */
static int ci_cur = -1;   /* c460: cache entry of the shape being drawn (between DrawShape entry and return), -1 = none */
static void tl_begin(void); static void tl_note(uint32_t tex, int ref); static void tl_end(void); static void ci_drew_mark(void);   /* c511 */
/* c466: damaged mechs lit wrong by weapon / explosion light. MLRPointLight's per-vertex lighting (0x4e6ad0) gives a vertex with
   a normal colour x falloff x intensity x N.L, but a vertex without a normal 0.7071 x colour x falloff - the intensity left out:
   bright lights lit those parts too little, weak ones too much. gen_patches.py calls this there; the no-normal case gets the
   light's intensity (sunshadow.ini PointLightNoNormal=0 = stock). Both cases are counted ("[plnormal]" in the log). */
static int sun_plnn = 1; static uint64_t st_pl_n[2];
/* c582: user (0103, mortars + lasers): flashes of shadow on the terrain. c449 keeps the game's point-light share (weapon fire,
   explosions) out of the sun shadow by subtracting the per-pixel point light from the vertex colour - but the ground is lit by its
   light texture, its vertex colour holds no point light, so near every blast / laser hit the shadow on the ground was switched
   off for a moment. Ground receivers now skip that step (sunshadow.ini WeaponLightInShadeGround=1 = as before). */
static int sun_plgnd = 0;
float host_pl_nonormal(uint32_t light, int nonormal) {
    st_pl_n[nonormal ? 1 : 0]++;
    float in = RF32(light + 8);
    { static uint32_t lf; static int nl; if (nl < 12 && frames_drawn - lf > 1800 && (st_pl_n[0] || st_pl_n[1])) { lf = frames_drawn; nl++;
        fprintf(stderr, "[plnormal] point-lit vertices: %llu with normals, %llu without (those %s); light %08x intensity %.3f colour (%.2f %.2f %.2f)\n",
            (unsigned long long)st_pl_n[0], (unsigned long long)st_pl_n[1], sun_plnn ? "now get the intensity" : "stock 0.7071, no intensity", light, in, RF32(light + 0xc), RF32(light + 0x10), RF32(light + 0x14)); } }
    return (sun_plnn && nonormal && in >= 0.0f && in < 100.0f) ? in : 1.0f;
}
static void ci_mark_cutout(void); static int ci_cur_fast(void); static int ci_cur_terr(void); static int ci_cur_eye(void); static void ac_capture(const RVert *v, int n, int prim, const uint16_t *idx, int ni, int aref);   /* c463 */
static int mesh_fallback = 1;   /* c437: screen-space casters while the mesh casters give (almost) nothing */
static uint32_t bm_light, bm_tex; static float bm_T[2][4]; static int bm_ok;   /* c434 baked mission shadow layer */
static MlrCam sp_cur; static uint32_t sp_seq, sp_frame_starts;
static uint32_t sp_lights[1024]; static int sp_nlights;
static float sp_sun[3], sp_sun_col[3]; static int sp_have_sun;

void host_mlr_light(uint32_t self) {
    for (int i = 0; i < sp_nlights; i++) if (sp_lights[i] == self) return;
    if (sp_nlights == 1024) { int w = 0; for (int i = 0; i < sp_nlights; i++) { uint32_t vt = R32(sp_lights[i]); if (vt >= 0x740000u && vt < 0x780000u) sp_lights[w++] = sp_lights[i]; } sp_nlights = w; }   /* c439: prune dead lights */
    if (sp_nlights < 1024) sp_lights[sp_nlights++] = self;
    else {   /* c453: drop the oldest light that is not the sun. Before, the oldest entry was dropped, which after ~1000 weapon /
                explosion lights was the mission's lookup light: sun lost, baked terrain shadows removed for the rest of the mission */
        int d = 0; for (; d < 1024; d++) { uint32_t vt = R32(sp_lights[d]); if (vt != 0x7556ecu && vt != 0x756f3cu && vt != 0x756ea0u) break; }
        if (d == 1024) d = 0; memmove(sp_lights + d, sp_lights + d + 1, (size_t)(1023 - d) * 4); sp_lights[1023] = self; }
}
static uint32_t sp_sun_light;   /* c439: the light the sun comes from */
static void sp_find_sun(void) {
    /* c439: the game's own sun, by light class: the mission's MLRLookUpLight (0x7556ec, the .lights sun with the baked mask),
       else an MLRInfiniteLight (0x756f3c) / MLRInfiniteLightWithFalloff; never spot / point / shadow / ambient lights
       (c428 took the brightest light pointing down, which could be a lamp, and the 64-entry list could lose the sun). */
    static const uint32_t pref[3] = { 0x7556ecu, 0x756f3cu, 0x756ea0u };
    uint32_t pick = 0; int rank = 9; float best = -1;
    for (int i = 0; i < sp_nlights; i++) { uint32_t p = sp_lights[i]; uint32_t vt = R32(p); int r = 9;
        for (int k = 0; k < 3; k++) if (vt == pref[k]) r = k;
        if (r == 9) continue;
        float dx = RF32(p + 0x20), dy = RF32(p + 0x30), dz = RF32(p + 0x40), l = sqrtf(dx * dx + dy * dy + dz * dz);
        if (!(l > 0.5f && l < 2.0f) || !(dy / l < -0.05f)) continue;
        float lum = RF32(p + 8) * (RF32(p + 0xc) + RF32(p + 0x10) + RF32(p + 0x14));
        if (r < rank || (r == rank && lum > best)) { rank = r; best = lum; pick = p; } }
    sp_have_sun = pick != 0;
    if (!pick) return;
    float dx = RF32(pick + 0x20), dy = RF32(pick + 0x30), dz = RF32(pick + 0x40), l = sqrtf(dx * dx + dy * dy + dz * dz), in = RF32(pick + 8);
    /* c448: the lookup light's lighting direction (0x496050: intensity = -(n . d), d = light+0x50/+0x60/+0x70 in the lit shape's
       space, that shape's shape-to-world = light+0xb0) gives the direction the game really lights with. modl scrub: the
       +0x20/+0x30/+0x40 vector had its ground direction reversed (mech shadow opposite to the mission's baked shadows). Each
       frame votes whether the true direction is the vector or its ground mirror (-x, y, -z); the majority of 60 is used. */
    static uint32_t vote_light; static int vote, vote_n, mirror;
    if (pick != vote_light) { vote_light = pick; vote = vote_n = 0; mirror = 0; }
    if (rank == 0) { float M[12], d[3], w[3]; int ok = 1;
        for (int k = 0; k < 12; k++) { M[k] = RF32(pick + 0xb0 + 4 * k); if (!(fabsf(M[k]) < 1e7f)) ok = 0; }
        d[0] = RF32(pick + 0x50); d[1] = RF32(pick + 0x60); d[2] = RF32(pick + 0x70);
        for (int r = 0; r < 3; r++) w[r] = M[r * 4] * d[0] + M[r * 4 + 1] * d[1] + M[r * 4 + 2] * d[2];
        float wl = sqrtf(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
        if (ok && wl > 1e-3f && (dx * dx + dz * dz) > 0.01f * l * l) { float h = (w[0] * dx + w[2] * dz) / (wl * l);
            if (h > 0.3f) vote++; else if (h < -0.3f) vote--; if (++vote_n >= 60) { int m = vote < 0; vote = vote_n = 0;
                if (m != mirror) { mirror = m; fprintf(stderr, "[sunshadow] lookup light lighting direction (%.3f %.3f %.3f): sun ground direction %s\n", w[0] / wl, w[1] / wl, w[2] / wl, m ? "reversed (-x, -z)" : "as the light vector"); } } } }
    if (mirror) { dx = -dx; dz = -dz; }
    sp_sun[0] = dx / l; sp_sun[1] = dy / l; sp_sun[2] = dz / l; sp_sun_col[0] = RF32(pick + 0xc) * in; sp_sun_col[1] = RF32(pick + 0x10) * in; sp_sun_col[2] = RF32(pick + 0x14) * in;
    if (pick != sp_sun_light && rank != 0) { uint32_t vts[16]; int cn[16], nv = 0;   /* c461: no lookup light - which light classes are there (lunar03) */
        for (int i = 0; i < sp_nlights; i++) { uint32_t vt = R32(sp_lights[i]); int k = 0; for (; k < nv && vts[k] != vt; k++); if (k == nv && nv < 16) { vts[nv] = vt; cn[nv++] = 0; } if (k < 16) cn[k]++; }
        char b[400]; int o2 = snprintf(b, sizeof b, "[sunshadow] no lookup light among %d lights; classes:", sp_nlights); for (int k = 0; k < nv; k++) o2 += snprintf(b + o2, sizeof b - o2, " %08x x%d", vts[k], cn[k]); fprintf(stderr, "%s\n", b); }
    if (pick != sp_sun_light) { sp_sun_light = pick; fprintf(stderr, "[sunshadow] sun = %s light %08x, direction (%.3f %.3f %.3f), colour (%.2f %.2f %.2f)\n",
        rank == 0 ? "the mission's lookup (.lights)" : rank == 1 ? "infinite" : "infinite-with-falloff", pick, sp_sun[0], sp_sun[1], sp_sun[2], sp_sun_col[0], sp_sun_col[1], sp_sun_col[2]); }
}

/* invert a LinearMatrix4D (3x3 rotation/scale + translation row), result as 4x4 in [c*4+r] */
static void sp_lin_invert(const float *m, float *o) {
    /* m: 12 floats, element (r, c) at m[c*4 + r], r = 0..3 (row 3 = translation), c = 0..2 */
#define E(r, c) m[(c) * 4 + (r)]
    float a00 = E(0,0), a01 = E(0,1), a02 = E(0,2), a10 = E(1,0), a11 = E(1,1), a12 = E(1,2), a20 = E(2,0), a21 = E(2,1), a22 = E(2,2);
    float det = a00 * (a11 * a22 - a12 * a21) - a01 * (a10 * a22 - a12 * a20) + a02 * (a10 * a21 - a11 * a20);
    float id = fabsf(det) > 1e-20f ? 1.0f / det : 0.0f;
    float i00 = (a11 * a22 - a12 * a21) * id, i01 = (a02 * a21 - a01 * a22) * id, i02 = (a01 * a12 - a02 * a11) * id;
    float i10 = (a12 * a20 - a10 * a22) * id, i11 = (a00 * a22 - a02 * a20) * id, i12 = (a02 * a10 - a00 * a12) * id;
    float i20 = (a10 * a21 - a11 * a20) * id, i21 = (a01 * a20 - a00 * a21) * id, i22 = (a00 * a11 - a01 * a10) * id;
    float tx = E(3,0), ty = E(3,1), tz = E(3,2);
#undef E
    float R[4][4] = { { i00, i01, i02, 0 }, { i10, i11, i12, 0 }, { i20, i21, i22, 0 },
        { -(tx * i00 + ty * i10 + tz * i20), -(tx * i01 + ty * i11 + tz * i21), -(tx * i02 + ty * i12 + tz * i22), 1 } };
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) o[c * 4 + r] = R[r][c];
}
static void sp_mul(const float *a, const float *b, float *o) {   /* o = a * b, all [c*4+r] */
    float t[16]; for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) { float s = 0; for (int k = 0; k < 4; k++) s += a[k * 4 + r] * b[c * 4 + k]; t[c * 4 + r] = s; }
    memcpy(o, t, 64); }


static int sun_cfg_done, sun_enabled_v = 1, sun_size = 4096; static float sun_range = 120, sun_dark = 0.55f, sun_bias = 0.25f, sun_depth = 400, sun_minrecv = 1.5f;
static void sun_cfg(void) { if (sun_cfg_done) return; sun_cfg_done = 1; const char *e;
    if ((e = getenv("MW4X64_SUNSHADOW")) && *e == '0') sun_enabled_v = 0;
    if (!mo_new_shadows()) sun_enabled_v = 0;   /* c584: main menu New shadows = off */
    if ((e = getenv("MW4X64_SUNSHADOW_RANGE"))) { float v = (float)atof(e); if (v >= 20 && v <= 2000) sun_range = v; }
    if ((e = getenv("MW4X64_SUNSHADOW_SIZE"))) { int v = atoi(e); if (v >= 512 && v <= 8192) sun_size = v; }
    if ((e = getenv("MW4X64_SUNSHADOW_DARK"))) { float v = (float)atof(e); if (v >= 0 && v <= 1) sun_dark = v; }
    if ((e = getenv("MW4X64_SUNSHADOW_MINRECV"))) { float v = (float)atof(e); if (v >= 0 && v <= 100) sun_minrecv = v; }
    if ((e = getenv("MW4X64_SUNSHADOW_BIAS"))) { float v = (float)atof(e); if (v >= 0 && v <= 20) sun_bias = v; }
    fprintf(stderr, "[sunshadow] %s: range +-%.0f m, map %d, darkness %.2f, bias %.2f m (MW4X64_SUNSHADOW=0 = game shadows)\n", sun_enabled_v ? "ON" : "off", sun_range, sun_size, sun_dark, sun_bias); }
static int sun_on(void) { sun_cfg(); return sun_enabled_v; }
/* c437: live shadow editing - mw4x\sunshadow.ini is re-read whenever it is saved (checked twice a second while playing):
   [all] and [<mission>] sections (the mission section wins): Enabled, Darkness, Bias, Range, Softness, MinReceive,
   SunX/SunY/SunZ (direction the light travels; all 0 = the mission's sun). The mission's .shd file is reloaded when saved. */
static int sun_T_ok; static time_t ini_last;
static float sun_fast = 60.0f, sun_far = 1000.0f;   /* c443: FastNoCast m/s, FarRange m */
static float sun_soft = 1.0f, sun_ovr[3]; static int sun_bakednear = 1; static int sun_gndlive = 1;   /* c498; c503: 1 = ground live shadow darkness from the light texture */ static float bk_gdark = -1; static int sun_hideblob = 1; static int sun_shadefx = 0; static int sun_missdark = 1; static float sun_dark_m = -1; static int sun_pl = 1, sun_plshadow = 0,   /* c452: off by default (user) */ sun_plsize = 512; static float sun_plnear = 2.0f; static float sun_cullm = 60.0f; static int sun_alphacast = 1; static int sun_lmdedupe = 1;   /* c467 */ static int sun_decalfix = 1;   /* c473 */ static int sun_decalmul = 0;   /* c468; c469: off by default (user: more glitchy) */ static int bk_mapkept, bk_objmask; static int sun_relight = 0, tr_ok, tr_clear; static float tr_d[3], tr_el_ini2;   /* c470 terrainlight.inc */ static int sun_cutout = 1, sun_link = 1, sun_predict = 1; static int sun_mlrtree = 1, tw_on = 1;   /* c511 */ static int sun_hills = 1; static int sun_bkcol = 2; static float bk_gtarget = -1, bk_gcol[3] = { -1, -1, -1 };   /* c512; c514: 2 = live shadows take the light texture's shadow colour */ static float sun_nearclip = 0.5f;   /* c454; c476: 0.5 m by default (the cockpit cages come within 1.22 m of the eye, the game's near plane is 1 m: pieces cut when looking up / down / sideways) */ static int sun_ovr_on; static char sp_mission[200];
static int sun_flatdecal = 1, sun_cpshade = 1; static uint32_t st_flatdecal, st_cpshade;   /* c486, c487 */
static void ini_defaults(const char *fn) {
    FILE *o = fopen(fn, "w"); if (!o) return;
    fprintf(o, "; MW4x64 sun shadows - edit and save while the game runs, changes apply within half a second.\n"
               "; [all] applies everywhere; a section named after the mission (e.g. [lunar01_listeningpost], see run_win.log) overrides it.\n"
               "[all]\nEnabled=1\n; colour factor in full shadow (0 black .. 1 no shadow)\nDarkness=%.2f\n; depth bias in metres (raise if surfaces show stripes, lower if shadows float away from feet)\nBias=%.2f\n"
               "; half size of the live shadow area in metres (bigger = longer reach, blurrier)\nRange=%.0f\n; edge softness (1 = default, 2 = twice as soft)\nSoftness=1\n"
               "; objects smaller than this (metres) receive no shadow (missiles)\nMinReceiveSize=%.1f\n; object shadow distance in metres (second, coarser shadow map beyond Range; 0 = off)\nFarRange=1000\n; objects faster than this (m/s) and under 6 m cast no shadow (missiles, projectiles); 0 = off\nFastNoCast=60\n; 1 = hide the game's own blob shadows under vehicles / objects (they overlap the sun shadows)\nHideBlobShadows=1\n; 1 = light effects (blended, no depth write: glows, weapon / explosion light) also get sun shadows\nShadeEffects=0\n; 1 = flat see-through ground marks (footprints, craters, scorch / tread marks) are shaded like the ground under them\nFlatDecalsShaded=1\n; 1 = the cockpit model (drawn over the scene like the HUD) is shaded by buildings / hills\nCockpitShade=1\n; 1 = shadow darkness from the mission's own .lights (ShadowIntensity / intensity), 0 = Darkness above\nMissionDarkness=1\n; 1 = light from weapon fire / explosions (the game's point lights) is not darkened by sun shadows\nWeaponLightInShade=1\n; 1 = damage marks take the mech's lighting (multiply the lit surface); 0 = drawn full-bright as before\nDamageMarksLit=0\n; 1 = weapon light shows through damage marks (no bright triangles / dark patches)\nDamageMarkFix=1\n; 1 = terrain shadows made from the map's terrain with its own sun (hills shade mechs and buildings too, live shadows follow the same sun); 0 = the map's own light texture as it was, mission shadows on objects only (next map load)\nTerrainRelight=0\n; sun height for the terrain shadows in degrees (0 = from the map's own shading, kept within 20..60; next map load)\nTerrainSunElevation=0\n; 1 = the strongest point light near you casts shadows (muzzle flash throws your shadow behind you)\nPointShadows=0\n; point light shadows ignore geometry closer than this to the light (metres; the firing arm)\nPointShadowNear=2\n; point light shadow resolution per cube face\nPointShadowSize=512\n; metres: objects this far outside the view are still drawn (clipped) so their shadows reach into the view (0 = game culling)\nCullMargin=60\n; metres: pull the camera near plane in to this (cockpit pieces cut when looking up / down); 0 = game value (1 m)\nNearClip=0.5\n; 1 = alpha-tested cut-out shapes (trees, lattice towers, fences) cast no live shadow (it would be solid); the baked layer keeps theirs\nSkipCutouts=1\n; 1 = cut-out shapes (trees) cast through their texture alpha (leaf shapes, not squares), taken from how they were drawn on screen\nAlphaCasters=1\n; 1 = weapon / explosion light on mesh parts without normals uses the light's strength like the rest (damaged parts lit too much / too little); 0 = stock\nPointLightNoNormal=1\n; 1 = a weapon / explosion light-map triangle drawn twice in one frame is drawn once (stacked blue patches on damaged mechs)\nLightMapDedupe=1\n; 1 = your own mech's parts that are off screen keep casting (follow a visible part)\nLinkParts=1\n; 1 = moving objects cast from their next-frame position (no trailing shadow)\nPredictMotion=1\n; 1 = the mission's baked shadows (hills, far buildings) also near you, 0 = only the live shadows near you\nBakedNear=1\n; 1 = live shadows on the ground are as dark as the map's own (baked) ground shadows (one shadow look); 0 = Darkness / mission darkness\nGroundLiveShadows=1\n; sun direction (the way the light travels, y negative = from above); 0 0 0 = the mission's sun\nSunX=0\nSunY=0\nSunZ=0\n",
               sun_dark, sun_bias, sun_range, sun_minrecv);
    fclose(o); }
static void ini_apply_kv(const char *k, const char *v, int *changed) {
    float f = (float)atof(v); int e = 1;
    if (!strcasecmp(k, "Enabled")) { int b = atoi(v) != 0 && mo_new_shadows(); if (b != sun_enabled_v) { sun_enabled_v = b; if (!b) sun_T_ok = 0; } }
    else if (!strcasecmp(k, "Darkness") && f >= 0 && f <= 1) sun_dark = f;
    else if (!strcasecmp(k, "Bias") && f >= 0 && f <= 20) sun_bias = f;
    else if (!strcasecmp(k, "Range") && f >= 20 && f <= 2000) sun_range = f;
    else if (!strcasecmp(k, "Softness") && f >= 0.25f && f <= 8) sun_soft = f;
    else if (!strcasecmp(k, "MinReceiveSize") && f >= 0 && f <= 100) sun_minrecv = f;   /* c439 (the old MinReceive=4 kept mech legs / arms unshadowed; ignored) */
    else if (!strcasecmp(k, "BakedNear")) sun_bakednear = atoi(v) != 0;
    else if (!strcasecmp(k, "GroundLiveShadows")) sun_gndlive = atoi(v) != 0;   /* c498 */
    else if (!strcasecmp(k, "HillShadows")) sun_hills = atoi(v) != 0;   /* c514 terrainlight.inc tr_bake (next map load) */
    else if (!strcasecmp(k, "BakedShadowColour")) sun_bkcol = atoi(v);   /* c512: 1 = baked ground shadows recoloured to the live shadow; c514: 2 (default) = live shadows take the baked ground shadow colour; 0 = neither (next map load) */
    else if (!strcasecmp(k, "HideBlobShadows")) sun_hideblob = atoi(v) != 0;
    else if (!strcasecmp(k, "ShadeEffects")) sun_shadefx = atoi(v) != 0;   /* c446 */
    else if (!strcasecmp(k, "FlatDecalsShaded")) sun_flatdecal = atoi(v) != 0;   /* c486 */
    else if (!strcasecmp(k, "CockpitShade")) sun_cpshade = atoi(v) != 0;   /* c487 */
    else if (!strcasecmp(k, "MissionDarkness")) sun_missdark = atoi(v) != 0;   /* c448 */
    else if (!strcasecmp(k, "WeaponLightInShadeGround")) sun_plgnd = atoi(v) != 0;   /* c582 */
    else if (!strcasecmp(k, "WeaponLightInShade")) sun_pl = atoi(v) != 0;   /* c468: was PointLights (c449, off since c452; an old ini still says PointLights=0, so the key was renamed) */
    else if (!strcasecmp(k, "DamageMarksLit")) sun_decalmul = atoi(v) != 0;   /* c468 */
    else if (!strcasecmp(k, "DamageMarkFix")) sun_decalfix = atoi(v) != 0;   /* c473 */
    else if (!strcasecmp(k, "TerrainRelight")) sun_relight = atoi(v) != 0;   /* c470 (next map load) */
    else if (!strcasecmp(k, "TerrainSunElevation")) tr_el_ini2 = (float)atof(v);   /* c471 */
    else if (!strcasecmp(k, "CullMargin") && f >= 0 && f <= 500) sun_cullm = f;   /* c453 */
    else if (!strcasecmp(k, "NearClip") && f >= 0 && f <= 10) sun_nearclip = f;   /* c454 */
    else if (!strcasecmp(k, "SkipCutouts")) sun_cutout = atoi(v) != 0;   /* c460 */
    else if (!strcasecmp(k, "LinkParts")) sun_link = atoi(v) != 0;   /* c461 */
    else if (!strcasecmp(k, "AlphaCasters")) sun_alphacast = atoi(v) != 0;   /* c463 */
    else if (!strcasecmp(k, "TreeShadowsFromModel")) sun_mlrtree = atoi(v) != 0;   /* c511 */
    else if (!strcasecmp(k, "TowerLight")) tw_on = atoi(v) != 0;   /* c511 tower.inc */
    else if (!strcasecmp(k, "PointLightNoNormal")) sun_plnn = atoi(v) != 0;   /* c466 */
    else if (!strcasecmp(k, "LightMapDedupe")) sun_lmdedupe = atoi(v) != 0;   /* c467 */
    else if (!strcasecmp(k, "PredictMotion")) sun_predict = atoi(v) != 0;   /* c461 */
    else if (!strcasecmp(k, "PointShadows")) sun_plshadow = atoi(v) != 0;
    else if (!strcasecmp(k, "PointShadowNear") && f >= 0.2f && f <= 20) sun_plnear = f;
    else if (!strcasecmp(k, "PointShadowSize") && f >= 128 && f <= 2048) sun_plsize = (int)f;
    else if (!strcasecmp(k, "FarRange") && f >= 0 && f <= 4000) sun_far = f;
    else if (!strcasecmp(k, "FastNoCast") && f >= 0) sun_fast = f;
    else if (!strcasecmp(k, "SunX")) sun_ovr[0] = f; else if (!strcasecmp(k, "SunY")) sun_ovr[1] = f; else if (!strcasecmp(k, "SunZ")) sun_ovr[2] = f;
    else e = 0;
    if (e) *changed = 1; }
static void ini_poll(void) {
    static int made; char fnb[600]; extern const char *host_path(const char *g);
    snprintf(fnb, sizeof fnb, "%s", host_path("C:\\MW4\\mw4x\\sunshadow.ini"));
    struct stat st; if (stat(fnb, &st)) { if (!made++) ini_defaults(fnb); return; }
    if (st.st_mtime == ini_last) return; ini_last = st.st_mtime;
    { FILE *c = fopen(fnb, "r"); int has = 0; char ln[300]; if (c) { while (fgets(ln, sizeof ln, c)) if (strstr(ln, "MinReceiveSize")) has = 1; fclose(c); }
      if (c && !has && (c = fopen(fnb, "a"))) { fprintf(c, "\n; c439: replaces MinReceive (4 m kept mech legs / arms without shadow)\n[all]\nMinReceiveSize=1.5\n"); fclose(c); stat(fnb, &st); } }
    FILE *f = fopen(fnb, "r"); if (!f) return; char line[300], sec[200] = ""; int changed = 0; sun_ovr[0] = sun_ovr[1] = sun_ovr[2] = 0;
    for (int pass = 0; pass < 2; pass++) { rewind(f); sec[0] = 0;   /* pass 0: [all], pass 1: [<mission>] */
        while (fgets(line, sizeof line, f)) { char *q = line; while (*q == ' ' || *q == '\t') q++; if (*q == ';' || *q == '#' || *q < ' ') continue;
            for (char *z = q; *z; z++) if (*z == '\r' || *z == '\n') *z = 0;
            if (*q == '[') { char *z = strchr(q, ']'); if (z) *z = 0; snprintf(sec, sizeof sec, "%s", q + 1); continue; }
            char *eq = strchr(q, '='); if (!eq) continue; *eq = 0; char *k = q, *v = eq + 1; for (char *z = eq - 1; z >= k && (*z == ' ' || *z == '\t'); z--) *z = 0;
            if (pass == 0 ? !strcasecmp(sec, "all") : (sp_mission[0] && !strcasecmp(sec, sp_mission))) ini_apply_kv(k, v, &changed); } }
    fclose(f);
    sun_ovr_on = sun_ovr[0] != 0 || sun_ovr[1] != 0 || sun_ovr[2] != 0;
    if (changed) fprintf(stderr, "[sunshadow] sunshadow.ini applied%s%s: %s, darkness %.2f, bias %.2f, range %.0f, far %.0f, softness %.2f, min receive %.1f, sun %s (%.3f %.3f %.3f)\n",
        sp_mission[0] ? " for " : "", sp_mission, sun_enabled_v ? "on" : "off", sun_dark, sun_bias, sun_range, sun_far, sun_soft, sun_minrecv, sun_ovr_on ? "override" : "mission", sun_ovr[0], sun_ovr[1], sun_ovr[2]);
}

static MlrCam sp_main; static int sp_main_ok; static uint32_t sp_maxW;
static void cam_build_q(MlrCam *c, float MulX, float MulY, float AddX, float AddY) {
    const float *M = c->w2c; c->qok = 0;
    float A[3][3] = { { M[0], M[1], M[2] }, { M[4], M[5], M[6] }, { M[12], M[13], M[14] } };
    float det = A[0][0] * (A[1][1] * A[2][2] - A[1][2] * A[2][1]) - A[0][1] * (A[1][0] * A[2][2] - A[1][2] * A[2][0]) + A[0][2] * (A[1][0] * A[2][1] - A[1][1] * A[2][0]);
    if (!(fabsf(det) > 1e-20f) || MulX == 0 || MulY == 0) return;
    float id = 1.0f / det, Ai[3][3];
    Ai[0][0] = (A[1][1] * A[2][2] - A[1][2] * A[2][1]) * id; Ai[0][1] = (A[0][2] * A[2][1] - A[0][1] * A[2][2]) * id; Ai[0][2] = (A[0][1] * A[1][2] - A[0][2] * A[1][1]) * id;
    Ai[1][0] = (A[1][2] * A[2][0] - A[1][0] * A[2][2]) * id; Ai[1][1] = (A[0][0] * A[2][2] - A[0][2] * A[2][0]) * id; Ai[1][2] = (A[0][2] * A[1][0] - A[0][0] * A[1][2]) * id;
    Ai[2][0] = (A[1][0] * A[2][1] - A[1][1] * A[2][0]) * id; Ai[2][1] = (A[0][1] * A[2][0] - A[0][0] * A[2][1]) * id; Ai[2][2] = (A[0][0] * A[1][1] - A[0][1] * A[1][0]) * id;
    /* (x_c, y_c, w) = L * (hx, hy, hz) with hx = sx*w, hy = sy*w, hz = w */
    float L[3][3] = { { 1 / MulX, 0, -AddX / MulX }, { 0, 1 / MulY, -AddY / MulY }, { 0, 0, 1 } }; float tv[3] = { M[3], M[7], M[15] };
    for (int r = 0; r < 3; r++) { for (int k = 0; k < 3; k++) { float a = 0; for (int j = 0; j < 3; j++) a += Ai[r][j] * L[j][k]; c->Q[r][k] = a; }
        c->Q[r][3] = -(Ai[r][0] * tv[0] + Ai[r][1] * tv[1] + Ai[r][2] * tv[2]); }
    c->qok = 1;
}
static int sp_probe_left;
static int sp_cand = -1, sp_main_cand = 0; static uint64_t sp_cand_n[2]; static int sp_cand_run;
/* c616: looking straight up / down, the player's view drew few vertices and the target zoom window (StartDraw from 0x528948
   with a full-screen viewport, drawn into a small rectangle) won the c447 vertex count: it became the main camera - own mech
   fogged / without reflections, the target view's mech with them, laser beams in the target HUD. A camera that draws into a
   rectangle smaller than 90% of the screen is never a main camera candidate; its camera matrix pointer is remembered (2 s) so
   it is a plain view from its next StartDraw on. */
static MlrCam sp_main_prev; static int sp_main_prev_ok; static uint32_t sp_zoom_c2w[4], sp_zoom_fr[4];
static int sp_zoom_known(uint32_t p) { for (int k = 0; k < 4; k++) if (sp_zoom_c2w[k] == p && frames_drawn - sp_zoom_fr[k] < 120u) return 1; return 0; }
static void sp_zoom_note(uint32_t p) { int j = 0; for (int k = 0; k < 4; k++) { if (sp_zoom_c2w[k] == p) { j = k; break; } if (sp_zoom_fr[k] < sp_zoom_fr[j]) j = k; } sp_zoom_c2w[j] = p; sp_zoom_fr[j] = frames_drawn; }
/* c454: cockpit pieces (Cougar, Osiris) vanished / were cut when looking up or down: geometry nearer than the camera's near
   plane is cut by the clipper. The projection handed to MLRClipper::StartDraw (camera -> clip, 4x4) gives near / far; with
   sunshadow.ini NearClip=<metres> (live, 0 = game value) a larger near plane is pulled in to that distance (far kept). Each
   distinct camera's near / far is logged once ("[nearclip]"). */
static void near_clip(uint32_t pclip, uint32_t ret) {
    if (pclip < 0x10000u) return; float P[16]; memcpy(P, GP(pclip), 64);
    /* layout: the depth row (z) and the w row; w row = (0, 0, s, 0) somewhere - try both storage orders */
    for (int tr = 0; tr < 2; tr++) {
        #define E(r, c) P[tr ? (c) * 4 + (r) : (r) * 4 + (c)]
        int k = -1, bad = 0; for (int c = 0; c < 3; c++) { if (fabsf(E(3, c)) > 0.5f) { if (k >= 0) bad = 1; k = c; } else if (fabsf(E(3, c)) > 1e-4f) bad = 1; }
        if (bad || k < 0 || fabsf(E(3, 3)) > 1e-4f) continue;
        float s = E(3, k), a = E(2, k), b = E(2, 3); if (!(fabsf(a) > 1e-6f)) continue;
        float n = -b / a, f = (fabsf(s - a) > 1e-9f) ? b / (s - a) : 0;
        { static uint32_t seen_r[16]; static float seen_n[16]; static int ns; int known = 0; for (int i = 0; i < ns; i++) if (seen_r[i] == ret && fabsf(seen_n[i] - n) < 0.01f) known = 1;
          if (!known && ns < 16) { seen_r[ns] = ret; seen_n[ns] = n; ns++; fprintf(stderr, "[nearclip] camera from %08x: near %.3f m, far %.1f m (layout %d, depth axis %d)%s\n", ret, n, f, tr, k, sun_nearclip > 0 ? "" : " - sunshadow.ini NearClip=<m> to pull the near plane in"); } }
        if (sun_nearclip > 0.01f && n > sun_nearclip * 1.001f && f > n) { float nn = sun_nearclip, A = s * f / (f - nn);
            E(2, k) = A; E(2, 3) = -A * nn; memcpy(GP(pclip), P, 64); }
        #undef E
        return; }
}
void lb_cam_switch(uint32_t next_ret);   /* c510 laserbeam.inc: beams of the view that ends here (zoom window) */
void host_mlr_startdraw(uint32_t sp, uint32_t self) {
    lb_cam_switch(R32(sp));
    uint32_t pc2w = R32(sp + 4), pclip = R32(sp + 8);
    float w2c4[16], clip[16];
    near_clip(pclip, R32(sp));   /* c454 */
    memcpy(sp_cur.c2w, GP(pc2w), 48); memcpy(clip, GP(pclip), 64);
    sp_lin_invert(sp_cur.c2w, w2c4); sp_mul(w2c4, clip, sp_cur.w2c);
    for (int k = 0; k < 4; k++) sp_cur.vp[k] = RF32(sp + 0x1c + 4 * k);
    sp_cur.c2w_ptr = pc2w; sp_cur.clipper = self; sp_cur.ret = R32(sp); sp_cur.ident = pc2w == 0x8015e8u;
    sp_seq++; sp_frame_starts++; sp_cur.seq = sp_seq;
    /* screen mapping as 0x4f67d0 will set it: a, b, c, d = vp[0..3] */
    int32_t W = (int32_t)R32(0x79d5d8), H = (int32_t)R32(0x79d5dc);
    float MulX = (sp_cur.vp[3] - sp_cur.vp[1]) * W, MulY = (sp_cur.vp[2] - sp_cur.vp[0]) * H, AddX = sp_cur.vp[1] * W, AddY = sp_cur.vp[0] * H;
    if (W > 0 && (uint32_t)W > sp_maxW) sp_maxW = (uint32_t)W;
    /* c442: the main camera is the StartDraw from 0x5288d6 drawing the whole screen; a second full-width camera (from 0x528948:
       zoom window / other view) used to replace it as the shadow centre and caster source, so the shadow area jumped hundreds
       of metres away from the player (shadows gone far from spawn, zoom switching them on / off) */
    float vpw = fabsf(MulX), vph = fabsf(MulY);
    /* c447: both 0x5288d6 and 0x528948 can be the player's view (minerl01: after a while the player view came from 0x528948 and
       0x5288d6 stayed near the spawn, so the shadow area stayed there - shadows gone over time / far from spawn). The full-screen
       camera that draws the most vertices (counted per frame, switched after 20 frames in a row) is the main one. */
    int full = !sp_cur.ident && (uint32_t)W * 10 >= sp_maxW * 9 && vpw >= 0.9f * (float)W && vph >= 0.9f * (float)H;
    sp_cand = full && sp_cur.ret == 0x5288d6u ? 0 : full && sp_cur.ret == 0x528948u ? 1 : -1;
    { const float *P = (const float *)GP(pclip); int persp = fabsf(P[12]) > 0.5f || fabsf(P[13]) > 0.5f || fabsf(P[14]) > 0.5f;   /* row-major w row (layout 0, as logged by [nearclip]) */   /* c461: an orthographic camera (w row 0 0 0 1) is never the main view */
      if (!persp) sp_cand = -1; }
    if (sp_cand >= 0 && sp_zoom_known(pc2w) && !(sp_main_ok && sp_main.c2w_ptr == pc2w)) sp_cand = -1;   /* c616 */
    sp_cur.kind = sp_cur.ident ? 0 : (sp_cand >= 0 && sp_cand == sp_main_cand) ? 3 : 2;
    cam_build_q(&sp_cur, MulX, MulY, AddX, AddY); sp_cur.map[0] = MulX; sp_cur.map[1] = MulY; sp_cur.map[2] = AddX; sp_cur.map[3] = AddY;
    if (sp_cur.kind == 2) { static int nl; if (nl < 8) { nl++; fprintf(stderr, "[sunshadow] other camera from %08x (W %d, viewport %.0f x %.0f, pos %.1f %.1f %.1f): receives only\n", sp_cur.ret, W, vpw, vph, sp_cur.c2w[3], sp_cur.c2w[7], sp_cur.c2w[11]); } }
    if (sp_cur.kind == 3 && sp_cur.qok) { sp_main_prev = sp_main; sp_main_prev_ok = sp_main_ok; sp_main = sp_cur; sp_main_ok = 1; }
    if (!sp_enabled()) return;
    static uint32_t logged, log_frame = 0xffffffffu; uint32_t f = frames_drawn;
    if (sp_seq == 3000 || sp_seq == 30000) log_frame = f + 1;
    if (f == log_frame && logged < 40) { logged++; sp_probe_left = 2; const float *m = sp_cur.c2w;
        fprintf(stderr, "[shadowprobe] frame %u StartDraw from %08x kind %d W %d pos (%.1f %.1f %.1f) fwd (%.3f %.3f %.3f) mul %.1f %.1f add %.1f %.1f\n",
            f, sp_cur.ret, sp_cur.kind, W, m[3], m[7], m[11], m[2], m[6], m[10], MulX, MulY, AddX, AddY); }
}

/* sun matrices: built at the frame end from the main camera, used to draw the map and by the next frame's receivers */
static float sun_T[3][4]; static int sun_T_ok; static float sun_vp[16];
static float sunF_T[3][4], sunF_vp[16]; static int sunF_ok;   /* c443: far cascade */   /* T: world -> (u, v, depth); vp: world -> ndc (row vector [row*4+col]) */
static uint32_t sun_T_gen;
static void sun_build_c(const float *ctr, float E, float D, int size, float T[3][4], float *vp) {
    float f[3] = { sp_sun[0], sp_sun[1], sp_sun[2] }, up[3] = { 0, 1, 0 };
    if (sun_ovr_on) { float l = sqrtf(sun_ovr[0] * sun_ovr[0] + sun_ovr[1] * sun_ovr[1] + sun_ovr[2] * sun_ovr[2]); if (l > 1e-4f) for (int k = 0; k < 3; k++) f[k] = sun_ovr[k] / l; }   /* c437 */
    else if (tr_ok) for (int k = 0; k < 3; k++) f[k] = -tr_d[k];   /* c470: the relit map's sun (light travels away from it) */
    if (fabsf(f[1]) > 0.99f) { up[0] = 1; up[1] = 0; }
    float r[3] = { up[1] * f[2] - up[2] * f[1], up[2] * f[0] - up[0] * f[2], up[0] * f[1] - up[1] * f[0] }; float rl = sqrtf(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
    for (int k = 0; k < 3; k++) r[k] /= rl;
    float u[3] = { f[1] * r[2] - f[2] * r[1], f[2] * r[0] - f[0] * r[2], f[0] * r[1] - f[1] * r[0] };
    float tex = 2 * E / (float)size;
    float cr = ctr[0] * r[0] + ctr[1] * r[1] + ctr[2] * r[2], cu = ctr[0] * u[0] + ctr[1] * u[1] + ctr[2] * u[2], cf = ctr[0] * f[0] + ctr[1] * f[1] + ctr[2] * f[2];
    cr = floorf(cr / tex) * tex; cu = floorf(cu / tex) * tex;   /* texel snapped: no crawling edges when the camera moves */
    /* ndc: x = (p.r - cr) / E, y = (p.u - cu) / E, z = (p.f - cf) / (2D) + 0.5 */
    float X[4] = { r[0] / E, r[1] / E, r[2] / E, -cr / E }, Y[4] = { u[0] / E, u[1] / E, u[2] / E, -cu / E }, Z[4] = { f[0] / (2 * D), f[1] / (2 * D), f[2] / (2 * D), 0.5f - cf / (2 * D) };
    for (int i = 0; i < 4; i++) { vp[i * 4 + 0] = X[i]; vp[i * 4 + 1] = Y[i]; vp[i * 4 + 2] = Z[i]; vp[i * 4 + 3] = i == 3 ? 1.0f : 0.0f; }
    for (int i = 0; i < 4; i++) { T[0][i] = 0.5f * X[i] + (i == 3 ? 0.5f : 0); T[1][i] = -0.5f * Y[i] + (i == 3 ? 0.5f : 0); T[2][i] = Z[i]; }
}
static void sun_build(const float *ctr) {
    sun_build_c(ctr, sun_range, sun_depth, sun_size, sun_T, sun_vp);
    sunF_ok = sun_far > sun_range * 1.5f;
    if (sunF_ok) sun_build_c(ctr, sun_far, sun_far + 500.0f, sun_size, sunF_T, sunF_vp);
}
/* casters collected during the frame (world space) */
static float *cst_v; static uint32_t *cst_i; static int cst_nv, cst_ni, cst_vcap, cst_icap;
static uint32_t st_cast_draws, st_recv_draws, st_recv_blend, st_recv_bl, st_bl[8][2];
static int cst_room(int nv, int ni) {
    if (cst_nv + nv > 2000000 || cst_ni + ni > 6000000) return 0;
    if (cst_nv + nv > cst_vcap) { int nc = (cst_nv + nv) * 2; float *n = realloc(cst_v, (size_t)nc * 12); if (!n) return 0; cst_v = n; cst_vcap = nc; }
    if (cst_ni + ni > cst_icap) { int nc = (cst_ni + ni) * 2; uint32_t *n = realloc(cst_i, (size_t)nc * 4); if (!n) return 0; cst_i = n; cst_icap = nc; }
    return 1; }
/* c440 sun_hideblob declared above: the game's simple (blob) shadows under vehicles / objects are not drawn while the sun shadows are on */
static uint32_t st_blob;
/* c465: zoom shadows smeared / moving with the mech. The zoom camera (StartDraw from 0x528948) is handed a full-screen viewport
   (0, 0, 1, 1), but 0x528969 then calls 0x4f67d0 with the camera's own rectangle ([camera+0x2cc / 0x2c8 / 0x2d4 / 0x2d0]): the
   zoom window. The vertices are mapped with that (globals MulX 0x822a04, MulY 0x822a00, AddX 0x8229fc, AddY 0x8229f8), so the
   receivers' screen -> world mapping was built for the wrong screen rectangle. It is now taken from those globals at draw time. */
static void sp_sync_map(void) {
    float mx = RF32(0x822a04), my = RF32(0x822a00), ax = RF32(0x8229fc), ay = RF32(0x8229f8);
    if (!(fabsf(mx) > 1.0f && fabsf(my) > 1.0f && fabsf(mx) < 1e5f && fabsf(my) < 1e5f && fabsf(ax) < 1e5f && fabsf(ay) < 1e5f)) return;
    if (mx == sp_cur.map[0] && my == sp_cur.map[1] && ax == sp_cur.map[2] && ay == sp_cur.map[3]) return;
    if (fabsf(mx - sp_cur.map[0]) + fabsf(my - sp_cur.map[1]) + fabsf(ax - sp_cur.map[2]) + fabsf(ay - sp_cur.map[3]) > 1.0f) { static uint32_t lr[8]; static int nl; int k = 0; for (; k < nl && lr[k] != sp_cur.ret; k++); if (k == nl && nl < 8) { lr[nl++] = sp_cur.ret;
        fprintf(stderr, "[sunshadow] camera from %08x draws to %.0f x %.0f at (%.0f, %.0f), not the %.0f x %.0f at (%.0f, %.0f) of its StartDraw (zoom window): receivers use the real mapping\n", sp_cur.ret, mx, my, ax, ay, sp_cur.map[0], sp_cur.map[1], sp_cur.map[2], sp_cur.map[3]); } }
    sp_cur.map[0] = mx; sp_cur.map[1] = my; sp_cur.map[2] = ax; sp_cur.map[3] = ay;
    cam_build_q(&sp_cur, mx, my, ax, ay);
    int32_t W = (int32_t)R32(0x79d5d8), H = (int32_t)R32(0x79d5dc);
    if (W > 0 && H > 0 && (fabsf(mx) < 0.9f * (float)W || fabsf(my) < 0.9f * (float)H)) {   /* c616: a zoom window is never the main view */
        int was = sp_cur.kind == 3; sp_cand = -1;
        if (was) { sp_cur.kind = 2; sp_main = sp_main_prev; sp_main_ok = sp_main_prev_ok; }
        if (!(sp_main_ok && sp_main.c2w_ptr == sp_cur.c2w_ptr)) sp_zoom_note(sp_cur.c2w_ptr);
        { static int nl; if (was && nl < 6) { nl++; fprintf(stderr, "[sunshadow] camera from %08x draws into a %.0f x %.0f window: not the main view (c616)\n", sp_cur.ret, fabsf(mx), fabsf(my)); } } }
    if (W > 0 && H > 0) { sp_cur.vp[1] = ax / W; sp_cur.vp[3] = (ax + mx) / W; sp_cur.vp[0] = ay / H; sp_cur.vp[2] = (ay + my) / H; }
    sp_seq++; sp_cur.seq = sp_seq;   /* receiver matrices are rebuilt for the new mapping */
    if (sp_cur.kind == 3 && sp_cur.qok) sp_main = sp_cur;
}
/* c467: weapon / explosion light on mechs ("vertex light") is an additive (ONE / ONE) light-map pass over the lit triangles.
   frame_6: the same light-map triangles (same vertices, colour, light-map texture) were drawn 2-3 times in one frame on a damaged
   mech (its damage primitives repeat the geometry), so the light stacked to saturated blue patches. An additive draw identical to
   one already drawn this frame is skipped. sunshadow.ini LightMapDedupe=0 = off. */
#define LMD_H 8192
static uint64_t lmd_key[LMD_H]; static uint32_t lmd_gen[LMD_H], lmd_frame = 1, st_lmd_skip, st_lmd_all;
static int lmd_dup(const RVert *v, int n, const uint16_t *idx, int ni) {
    uint64_t h = 1469598103934665603ull ^ (uint64_t)rs_.tex[0] * 0x100000001b3ull;
    for (int i = 0; i < n; i++) { const uint32_t *w = (const uint32_t *)&v[i]; uint32_t k[7] = { w[0], w[1], w[2], w[3], v[i].diffuse, 0, 0 }; memcpy(&k[5], &v[i].u0, 8);
        for (int j = 0; j < 7; j++) { h ^= k[j]; h *= 0x100000001b3ull; } }
    for (int i = 0; i < ni; i++) { h ^= idx[i]; h *= 0x100000001b3ull; }
    h ^= (uint64_t)n << 40 ^ (uint64_t)ni << 52; if (!h) h = 1;
    uint32_t s0 = (uint32_t)(h ^ (h >> 29)) & (LMD_H - 1);
    for (int k = 0; k < 32; k++, s0 = (s0 + 1) & (LMD_H - 1)) {
        if (lmd_gen[s0] != lmd_frame) { lmd_gen[s0] = lmd_frame; lmd_key[s0] = h; return 0; }
        if (lmd_key[s0] == h) return 1; }
    return 0; }
static uint32_t st_decal, st_decal_dup, st_small_kept, st_dk_skip;
/* c473: positions of this frame's damage-mark draws (hash of x, y, z, rhw of all vertices) */
static uint64_t dk_h[64]; static int dk_n; static uint32_t dk_fr;
static uint64_t dk_hash(const RVert *v, int n) { uint64_t h = 1469598103934665603ull ^ (uint64_t)n; for (int i = 0; i < n; i++) { uint32_t k[4]; memcpy(k, &v[i].x, 16); for (int j = 0; j < 4; j++) { h ^= k[j]; h *= 0x100000001b3ull; } } return h; }
static void dk_add(const RVert *v, int n) { if (dk_fr != frames_drawn) { dk_fr = frames_drawn; dk_n = 0; } uint64_t h = dk_hash(v, n); dk_h[dk_n % 64] = h; dk_n++; }
static int dk_has(const RVert *v, int n) { if (dk_fr != frames_drawn || !dk_n) return 0; uint64_t h = dk_hash(v, n); int m = dk_n < 64 ? dk_n : 64; for (int i = 0; i < m; i++) if (dk_h[i] == h) return 1; return 0; }
static const char *gpath(const char *g, char *buf);
#include "cockpit.inc"   /* c472 */
static int flat_draw(const RVert *v, int n, int prim, const uint16_t *idx, int ni) {   /* c485: first real triangles lie flat (normal near world up) */
    if (prim < 4 || prim > 6 || !sp_cur.qok) return 0; int ntri = idx ? (prim == 4 ? ni / 3 : ni - 2) : (prim == 4 ? n / 3 : n - 2); int seen = 0;
    for (int t = 0; t < ntri && t < 8; t++) { uint32_t q[3];
        if (prim == 4) { q[0] = 3 * t; q[1] = 3 * t + 1; q[2] = 3 * t + 2; } else if (prim == 5) { q[0] = t; q[1] = t + 1; q[2] = t + 2; } else { q[0] = 0; q[1] = t + 1; q[2] = t + 2; }
        float P[3][3]; int ok = 1;
        for (int j = 0; j < 3; j++) { uint32_t k = idx ? idx[q[j]] : q[j]; if (k >= (uint32_t)n || !(v[k].w > 1e-7f)) { ok = 0; break; }
            float w = 1.0f / v[k].w, hx = v[k].x * w, hy = v[k].y * w; for (int c = 0; c < 3; c++) P[j][c] = sp_cur.Q[c][0] * hx + sp_cur.Q[c][1] * hy + sp_cur.Q[c][2] * w + sp_cur.Q[c][3]; }
        if (!ok) continue;
        float a[3] = { P[1][0] - P[0][0], P[1][1] - P[0][1], P[1][2] - P[0][2] }, b[3] = { P[2][0] - P[0][0], P[2][1] - P[0][1], P[2][2] - P[0][2] };
        float nx = a[1] * b[2] - a[2] * b[1], ny = a[2] * b[0] - a[0] * b[2], nz = a[0] * b[1] - a[1] * b[0], l2 = nx * nx + ny * ny + nz * nz;
        if (!(l2 > 1e-8f)) continue;
        if (ny * ny < 0.64f * l2) return 0;   /* |cos| < 0.8: standing up (billboard) */
        if (++seen >= 2) return 1; }
    return seen > 0; }
/* Alpha-tested and color-keyed scenery use the same reference for captured and model shadows.
   Some foliage uses ordinary source-alpha blending instead of enabling alpha test. */
static int shadow_alpha_ref(void) {
    const uint32_t *r = rs_.rs;
    if (!rs_.tex[0]) return -1;
    if (r[15] && r[14]) return (int)(r[24] & 255u);
    if (!r_tex_has_cutout(rs_.tex[0])) return -1;
    if (r[41] || (r[27] && r[19] == 5 && r[20] == 6 && r[14])) return 32;
    return -1;
}
/* c601: metal reflections (Mod Options > Enhanced effects; MW4X64_ENHFX=0/1 overrides). Solid parts of tracked shapes (mechs,
   vehicles, buildings; never the ground, cut-outs, blended layers or the cockpit) get smooth world normals here; the pixel
   shader adds a sun highlight (not inside the sun shadow) and the sky colour at grazing angles, both scaled by texture brightness.
   sunshadow.ini-free knobs: MW4X64_SPEC (strength, default 0.55), MW4X64_SPECPOW (default 48), MW4X64_SPECRIM (default 0.30). */
static float fx_envf(const char *k, float def) { const char *e = getenv(k); return e ? (float)atof(e) : def; }
static int fx_on(void) {
    static int env = -2; if (env == -2) { const char *e = getenv("MW4X64_ENHFX"); env = e ? (*e != '0') : -1; }
    return env >= 0 ? env : host_enhanced_fx();
}
static uint32_t fx_draws, fx_frame, fx_why[9];
#define FX_R 6.5f   /* c606: a vertex shines when within this distance of a moving part's origin */
static uint32_t fx_mob[2048]; static int fx_mob_n;   /* c608: shapes seen moving at least once (any instance) - parked units of that kind shine too */
static void fx_mob_add(uint32_t s) { uint32_t h = (s >> 4) & 2047; for (int k = 0; k < 2048; k++) { uint32_t *p = &fx_mob[(h + k) & 2047]; if (*p == s) return; if (!*p) { if (fx_mob_n < 1800) { *p = s; fx_mob_n++; } return; } } }
static int fx_mob_has(uint32_t s) { uint32_t h = (s >> 4) & 2047; for (int k = 0; k < 2048; k++) { uint32_t p = fx_mob[(h + k) & 2047]; if (p == s) return 1; if (!p) return 0; } return 0; }
static int fx_metal(const RVert *v, int n); static float fx_mv[512][3]; static int fx_mvn; static short fx_nr[64]; static int fx_nrn;   /* c618: parts near the current draw */ static uint32_t fx_big, fx_seen; static float fx_near = 1e9f;   /* c603: draws are flushed by the game's sorter after DrawShape returned (ci_cur is -1 for every scene draw), so mech / vehicle draws are found by position: near a part that moves */
static int gov_match(const RVert *v, int n, int *ground, int *gterr); static void gov_note(const RVert *v, int n, int ground, int gterr); static uint32_t st_gov, gov_fr, gov_gr;   /* c603 ground detail layer; c604 per-frame counts for the log */
static void fx_params(float *d) {
    static float S = -1, P, Rm; if (S < 0) { S = fx_envf("MW4X64_SPEC", 0.45f); P = fx_envf("MW4X64_SPECPOW", 20); Rm = fx_envf("MW4X64_SPECRIM", 0.20f);   /* c606: broader, softer highlight (was 0.55 / 48 / 0.30: glittered on the facets) */ if (P < 2) P = 2; }
    int on = fx_on() && sp_have_sun;
    d[0] = -sp_sun[0]; d[1] = -sp_sun[1]; d[2] = -sp_sun[2]; d[3] = on ? 1.0f : 0.0f;
    {   /* c601b: the sun hue at a usable brightness - many missions light with the lookup light / textures and keep the
           infinite light almost black (arctic01: 0.04), which made the highlight invisible. MW4X64_SPECSUNMIN (default 0.75) */
        static float mn = -1; if (mn < 0) mn = fx_envf("MW4X64_SPECSUNMIN", 0.75f);
        float c3[3], mx = 0; for (int k = 0; k < 3; k++) { c3[k] = sp_sun_col[k] > 0 ? sp_sun_col[k] : 0; if (c3[k] > mx) mx = c3[k]; }
        float br = mx < mn ? mn : mx > 1.5f ? 1.5f : mx;
        for (int k = 0; k < 3; k++) d[4 + k] = mx > 1e-4f ? c3[k] / mx * br : br; }
    d[7] = S; d[8] = P; d[9] = Rm; d[10] = 0.3f; d[11] = 0.12f;
    { static int nl; if (on && nl < 1) { nl++; fprintf(stderr, "[enhfx] metal reflections on: sun (%.2f %.2f %.2f), strength %.2f, power %.0f, rim %.2f\n", d[4], d[5], d[6], S, P, Rm); } }
    if (fx_frame != frames_drawn) { static int nl2; static uint32_t last_log;
        if (on && nl2 < 6 && frames_drawn > 600 && frames_drawn - last_log > 900) { nl2++; last_log = frames_drawn;
            fprintf(stderr, "[enhfx] frame %u: %u metal draws; receivers left out: not on a moving mech / vehicle %u (moving parts %d of %u drawn, mobile kinds %d, plain vertices %u, nearest part %.1f m), ground %u, cockpit %u, other camera %u, no z write %u, blended %u, not triangles %u; ground detail layers shaded %u of %u ground draws\n",
                frames_drawn, fx_draws, fx_why[1], fx_mvn, fx_seen, fx_mob_n, fx_big, fx_near < 1e8f ? sqrtf(fx_near) : -1.0f, fx_why[2], fx_why[3], fx_why[4], fx_why[5], fx_why[6], fx_why[8], gov_fr, gov_gr); }
        fx_frame = frames_drawn; fx_draws = 0; for (int k = 0; k < 9; k++) fx_why[k] = 0; fx_big = 0; fx_near = 1e9f; gov_fr = gov_gr = 0; }
}
static void fx_normals(RVert *v, int n, int prim, const uint16_t *idx, int ni) {
    static float *P, *N; static int cap; if (n > cap) { cap = n * 2; P = realloc(P, (size_t)cap * 3 * sizeof *P); N = realloc(N, (size_t)cap * 3 * sizeof *N); if (!P || !N) { cap = 0; return; } }
    const MlrCam *c = &sp_cur;
    for (int i = 0; i < n; i++) { float w = v[i].w > 1e-7f ? 1.0f / v[i].w : 1e7f, hx = v[i].x * w, hy = v[i].y * w;
        for (int k = 0; k < 3; k++) P[i * 3 + k] = c->Q[k][0] * hx + c->Q[k][1] * hy + c->Q[k][2] * w + c->Q[k][3]; }
    memset(N, 0, (size_t)n * 3 * sizeof *N);
    int ntri = idx ? (prim == 4 ? ni / 3 : ni - 2) : (prim == 4 ? n / 3 : n - 2);
    for (int t = 0; t < ntri; t++) { int a, b, d;
        if (prim == 4) { a = 3 * t; b = a + 1; d = a + 2; } else if (prim == 5) { a = t; b = t + 1; d = t + 2; if (t & 1) { int s = b; b = d; d = s; } } else { a = 0; b = t + 1; d = t + 2; }
        if (idx) { a = idx[a]; b = idx[b]; d = idx[d]; }
        if (a >= n || b >= n || d >= n) continue;
        float e1[3], e2[3]; for (int k = 0; k < 3; k++) { e1[k] = P[b * 3 + k] - P[a * 3 + k]; e2[k] = P[d * 3 + k] - P[a * 3 + k]; }
        float fn[3] = { e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };   /* area weighted */
        for (int k = 0; k < 3; k++) { N[a * 3 + k] += fn[k]; N[b * 3 + k] += fn[k]; N[d * 3 + k] += fn[k]; } }
    /* c606: smoothing - the meshes split vertices at texture seams / hard edges, so the highlight broke on every facet and
       glittered as the mech moved. Vertices at the same place (2 cm) share their normals when those are within 60 degrees.
       Vertices farther than FX_R from every moving part get no normal (no highlight): batched draws hold other objects too. */
    static int *H, *nxt, *Qi; static float *U; static int hcap, vcap2;
    int hs = 64; while (hs < 2 * n) hs <<= 1;
    if (hs > hcap) { int *h2 = realloc(H, (size_t)hs * sizeof *H); if (!h2) return; H = h2; hcap = hs; }
    if (n > vcap2) { int *a = realloc(nxt, (size_t)n * 2 * sizeof *a), *b = realloc(Qi, (size_t)n * 6 * sizeof *b); float *u = realloc(U, (size_t)n * 6 * sizeof *u);
        if (a) nxt = a; if (b) Qi = b; if (u) U = u; if (!a || !b || !u) { vcap2 = 0; return; } vcap2 = n * 2; }
    for (int k = 0; k < hs; k++) H[k] = -1;
    for (int i = 0; i < n; i++) { float x = N[i * 3], y = N[i * 3 + 1], z = N[i * 3 + 2], l = x * x + y * y + z * z;
        l = (l > 1e-20f && l < 1e30f) ? 1.0f / sqrtf(l) : 0; U[i * 3] = x * l; U[i * 3 + 1] = y * l; U[i * 3 + 2] = z * l;
        uint32_t h = 2166136261u; for (int k = 0; k < 3; k++) { Qi[i * 3 + k] = (int)floorf(P[i * 3 + k] * (1.0f / 0.06f)); h = (h ^ (uint32_t)Qi[i * 3 + k]) * 16777619u; }   /* c618: 6 cm cells (the 3 cm ball lies in 2 x 2 x 2 of them) */
        h &= (uint32_t)(hs - 1); nxt[i] = H[h]; H[h] = i; }
    for (int i = 0; i < n; i++) {
        float bd = 1e30f; for (int jj = 0; jj < fx_nrn; jj++) { int j = fx_nr[jj]; float ex = fx_mv[j][0] - P[i * 3], ey = fx_mv[j][1] - P[i * 3 + 1], ez = fx_mv[j][2] - P[i * 3 + 2], d2 = ex * ex + ey * ey + ez * ez; if (d2 < bd) bd = d2; }
        if (!(bd < FX_R * FX_R) || (U[i * 3] == 0 && U[i * 3 + 1] == 0 && U[i * 3 + 2] == 0)) { v[i].nx = v[i].ny = v[i].nz = 0; fx_big++; continue; }
        float wgt; { float d = sqrtf(bd), a = (d - (FX_R - 2.0f)) / 2.0f; a = a < 0 ? 0 : a > 1 ? 1 : a; wgt = 1.0f - a * a * (3.0f - 2.0f * a); if (wgt < 0.02f) wgt = 0.02f; }   /* c609: fades out over the last 2 m instead of switching off (flicker as parts moved) */
        float s[3] = { 0, 0, 0 };   /* c610: neighbours within 3 cm, searched in the 27 cells around (a fixed grid split the same corner
           into two cells as the mech moved - the smoothing switched on / off: flicker on the Thunderbolt's shoulders) */
        int sd[3]; for (int k = 0; k < 3; k++) sd[k] = P[i * 3 + k] * (1.0f / 0.06f) - (float)Qi[i * 3 + k] < 0.5f ? -1 : 1;   /* c618: the neighbour cell on the near side of each axis */
        for (int c = 0; c < 8; c++) { int q[3] = { Qi[i * 3] + ((c & 1) ? sd[0] : 0), Qi[i * 3 + 1] + ((c & 2) ? sd[1] : 0), Qi[i * 3 + 2] + ((c & 4) ? sd[2] : 0) };
            uint32_t h = 2166136261u; for (int k = 0; k < 3; k++) h = (h ^ (uint32_t)q[k]) * 16777619u; h &= (uint32_t)(hs - 1);
            for (int j = H[h]; j >= 0; j = nxt[j]) { if (Qi[j * 3] != q[0] || Qi[j * 3 + 1] != q[1] || Qi[j * 3 + 2] != q[2]) continue;
                float ex = P[j * 3] - P[i * 3], ey = P[j * 3 + 1] - P[i * 3 + 1], ez = P[j * 3 + 2] - P[i * 3 + 2]; if (ex * ex + ey * ey + ez * ez > 0.03f * 0.03f) continue;
                if (U[i * 3] * U[j * 3] + U[i * 3 + 1] * U[j * 3 + 1] + U[i * 3 + 2] * U[j * 3 + 2] < 0.5f) continue;
                for (int k = 0; k < 3; k++) s[k] += N[j * 3 + k]; } }
        float l = s[0] * s[0] + s[1] * s[1] + s[2] * s[2];
        if (l > 1e-20f && l < 1e30f) { l = wgt / sqrtf(l); v[i].nx = s[0] * l; v[i].ny = s[1] * l; v[i].nz = s[2] * l; } else { v[i].nx = U[i * 3] * wgt; v[i].ny = U[i * 3 + 1] * wgt; v[i].nz = U[i * 3 + 2] * wgt; } }   /* length = weight (shader) */
    fx_draws++;
}
static int rn_eat(const RVert *v, int n, int prim, int screen); static void rn_params(float *d);   /* c613: enhanced rain (rain.inc) */
static int lb_zoom_cam(void);
static int shadow_draw(RVert *v, int n, int prim, const uint16_t *idx, int ni, int screen) {
    rs_.shp[0] = 0; rs_.decal_mul = 0; rs_.decal_nozw = 0;
    if (rn_eat(v, n, prim, screen)) return 1;   /* c613: the mission's own rain - replaced by the enhanced rain (not drawn) */
    if (ci_cur >= 0 && screen && n > 0) ci_drew_mark();   /* c511 */
    if (screen && rs_.rhw && n > 0) {   /* c472: cockpit view = the cage (opaque, at the eye, < ~7 m) drawn this frame; additions go in before the HUD */
        if (ci_cur_eye() && rstate[14] && rstate[7] && v[0].w > 0.14f) cp_cage_frame = frames_drawn;
        cp_hook(v, n); }
    /* c440: game blob shadow = projected 64x64 clamped texture, alpha blended (src alpha / inv src alpha), no z write, vertex
       diffuse alpha 0x66 (frame capture: "1/0/4 blend 5/6 ... addr 3 3 t0 64x64 ... dif 66ffffff"). sunshadow.ini HideBlobShadows. */
    if (sun_hideblob && sun_on() && screen && rs_.rhw && n >= 3 && rstate[27] && rstate[19] == 5 && rstate[20] == 6 && !rstate[14]
        && tss_all[0][13] == 3 && tss_all[0][14] == 3 && (v[0].diffuse >> 24) == 0x66 && stage_tex[0]
        && R32(stage_tex[0] + S_DESC + 12) == 64 && R32(stage_tex[0] + S_DESC + 8) == 64) { st_blob++; return 1; }
    if (screen && rs_.rhw && (sp_cur.kind == 2 || sp_cur.kind == 3)) sp_sync_map();   /* c465 */
    if (screen && rs_.rhw && rstate[7] && rstate[23] != 8 &&
        sp_cur.kind == 2 && sp_cur.ret == 0x528948u &&
        fabsf(sp_cur.vp[3] - sp_cur.vp[1]) < 0.15f &&
        fabsf(sp_cur.vp[2] - sp_cur.vp[0]) < 0.15f &&
        fabsf(sp_cur.map[0]) > 1.0f && fabsf(sp_cur.map[1]) > 1.0f) {
        /* The targeting preview uses the viewport mapping set after StartDraw.
           Clip to that rectangle and draw the model without scene fog or reflections. */
        rs_.vp_x = fminf(sp_cur.map[2], sp_cur.map[2] + sp_cur.map[0]);
        rs_.vp_y = fminf(sp_cur.map[3], sp_cur.map[3] + sp_cur.map[1]);
        rs_.vp_w = fabsf(sp_cur.map[0]);
        rs_.vp_h = fabsf(sp_cur.map[1]);
        rs_.rs[28] = 0;
        return 0;
    }
    if (screen && sp_cand >= 0) sp_cand_n[sp_cand] += (uint64_t)n;   /* c447; c616: after the zoom-window check */
    /* c468: damage marks (Codex dm decals: z write, alpha blend + alpha test, clamped 64..256 square 32-bit texture, white vertex
       colour) were drawn full-bright over the lit mech - brighter than the mech at night / in shade, wrong under weapon light. They
       are now blended as a 2x multiply of the pixel under them (dest x lerp(1, 2 x texture, alpha)), so the mech's own lighting,
       sun shadow and weapon light carry through (the mark is "in" the mech texture). Same mark drawn twice in a frame: once.
       sunshadow.ini DamageMarksLit=0 = off. */
    /* c473: damage marks under weapon light. Each mark's triangles got the light-map pass of their own (lighting the whole triangle,
       also where the mark is see-through: bright triangles), and the mark wrote depth, so the light-map pass of the mech surface
       under it failed the depth test (dark patches). The mark no longer writes depth and its own light-map triangles are skipped:
       the mech surface's light shows through the mark. sunshadow.ini DamageMarkFix=0 = off. */
    if ((sun_decalmul || sun_decalfix) && screen && rs_.rhw && idx && rstate[7] && rstate[23] == 4 && rstate[14] && rstate[27] && rstate[19] == 5 && rstate[20] == 6 && rstate[15]
        && tss_all[0][13] == 3 && tss_all[0][14] == 3 && rs_.tex[0] && stage_tex[0]) { uint32_t tw = R32(stage_tex[0] + S_DESC + 12), th = R32(stage_tex[0] + S_DESC + 8);
        if (tw == th && (tw == 64 || tw == 128 || tw == 256)) {
            if (lmd_dup(v, n, idx, ni)) { st_decal_dup++; return 1; }
            dk_add(v, n); if (sun_decalfix) rs_.decal_nozw = 1;
            st_decal++;
            { static int nl; if (nl < 4 && (st_decal == 1 || st_decal == 5000)) { nl++; fprintf(stderr, "[decal] damage marks: %u (%s; repeats skipped %u, their light-map triangles skipped %u)\n", st_decal, sun_decalmul ? "multiply of the lit surface" : "no depth write, the surface's weapon light shows through", st_decal_dup, st_dk_skip); } }
            if (sun_decalmul) { rs_.decal_mul = 1; return 0; } } }   /* without the multiply the mark goes on as a shadow receiver */
    if (sun_lmdedupe && screen && rs_.rhw && rstate[27] && rstate[19] == 2 && rstate[20] == 2 && !rstate[14] && rstate[7] && rs_.tex[0] && n >= 3 && n <= 256) {   /* c467 */
        st_lmd_all++; if (lmd_dup(v, n, idx, ni)) { st_lmd_skip++; return 1; }
        if (sun_decalfix && dk_has(v, n)) { st_dk_skip++; return 1; } }   /* c473: light-map pass on a damage mark's triangles */
    if (!sun_on() || !screen || !rs_.rhw || n < 3 || !sun_T_ok || !sp_cur.qok || (sp_cur.kind != 2 && sp_cur.kind != 3)) return 0;
    const uint32_t *R = rstate; if (!R[7]) return 0;   /* scene draws only (depth test on) */
    int additive = R[27] && R[20] == 2;
    /* receiver: depth test that is not ALWAYS (HUD), not additive (glows / flares) */
    /* c431: small objects (missiles, projectiles, weapon models: world size under MINRECV m) do not receive - their shadow
       from the last frame's map lands beside them while they move fast */
    int small = 0;
    /* c548: the size is only computed where 'small' is used - inside a shape it is replaced by ci_cur_fast() below, and an
       additive draw (sparks, glows) neither receives nor is a flat decal: ~5000 particle draws a frame in ruin01 skipped it */
    if (n <= 400 && ci_cur < 0 && !additive) { float mn[3] = { 1e30f, 1e30f, 1e30f }, mx[3] = { -1e30f, -1e30f, -1e30f }; const MlrCam *c = &sp_cur;
        for (int i = 0; i < n; i++) { float w = v[i].w > 1e-7f ? 1.0f / v[i].w : 1e7f, hx = v[i].x * w, hy = v[i].y * w;
            for (int k = 0; k < 3; k++) { float p = c->Q[k][0] * hx + c->Q[k][1] * hy + c->Q[k][2] * w + c->Q[k][3]; if (p < mn[k]) mn[k] = p; if (p > mx[k]) mx[k] = p; } }
        float dx = mx[0] - mn[0], dy = mx[1] - mn[1], dz = mx[2] - mn[2]; small = dx * dx + dy * dy + dz * dz < sun_minrecv * sun_minrecv; }
    /* c460: inside a shape (mech part, building, vehicle) the draw size says nothing - a mech part's small pieces stayed lit
       inside a mountain's shadow. There only fast-moving shapes (missiles, c443 speed flag) are left out. */
    if (ci_cur >= 0) small = ci_cur_fast();
    else if (small && R[14] && !R[27]) { small = 0; st_small_kept++; }   /* c469: opaque depth-writing pieces drawn outside a tracked shape (Cougar arm parts, Griffin radar dish) stayed lit in shadow; only blended small things (sparks, particles) skip the shadow now */
    /* c460: alpha-tested cut-out geometry that writes depth (tree leaves, lattice towers, fences) would cast solid quads: the
       shape is marked and casts no live shadow (the mission's baked layer still has trees / towers) */
    int caster_ref = ci_cur >= 0 ? shadow_alpha_ref() : -1;
    if (ci_cur >= 0 && (caster_ref >= 0 || (R[15] && R[14]))) ci_mark_cutout();
    if (ci_cur >= 0 && (caster_ref >= 0 || (R[14] && !R[27])) && sun_alphacast && sp_cur.kind == 3)
        ac_capture(v, n, prim, idx, ni, caster_ref);
    /* c446: light effects (blended, no depth write: glows, explosion / weapon light, vertex-lit effect layers) receive no sun
       shadow - user: big light effects broke the ground shadows. sunshadow.ini ShadeEffects=1 shades them again. */
    int ovl = 0, ovl_ground = 0, ovl_gterr = 0;   /* c603: the ground's detail layer (alpha blended, no depth write, drawn on the same vertices right after the ground)
       stayed unshaded and painted the lit ground colour back over the sun shadow - shadows looked patchy / missing on the ground texture */
    if (R[27] && !R[14] && R[19] == 5 && R[20] == 6 && ci_cur < 0 && !(tss_all[0][13] == 3 && tss_all[0][14] == 3) && gov_match(v, n, &ovl_ground, &ovl_gterr)) { ovl = 1; small = 0; st_gov++; gov_fr++;
        { static int nl; if (nl < 2 && (st_gov == 1 || st_gov == 20000)) { nl++; fprintf(stderr, "[sunshadow] c603: ground detail layers shaded like the ground under them: %u (MW4X64_GNDOVL=0 = off)\n", st_gov); } } }
    int effect = !ovl && R[27] && !R[14] && !sun_shadefx && !(ci_cur >= 0 && R[19] == 5 && R[20] == 6);   /* c464: an alpha-blended layer drawn as part of a shape (mech damage textures / decals) is shaded like the surface under it - it stayed lit in shadow (mech parts lit in shade) */
    /* c486 (c485 part kept): ground decals (footprints, craters, scorch / tread marks: alpha-blended src alpha / inv src alpha, outside a shape, lying
       flat - world normal of their triangles within ~37 deg of up) stayed bright in shade: they were left out as light effects
       (no depth write) or as small blended things (one footprint is under MinReceiveSize). They now receive the shadow like the
       ground under them. Smoke / fire billboards face the camera and are not flat (except seen from straight above). */
    int flatdec = 0;
    if (R[27] && R[19] == 5 && R[20] == 6 && ci_cur < 0 && (effect || small) && sun_flatdecal && tss_all[0][13] == 3 && tss_all[0][14] == 3 && flat_draw(v, n, prim, idx, ni))   /* c494: clamped textures only (marks); the terrain's tiled blend layers (wrap, 1024 tiles) were caught too and came out bright on Lunar01 */ { effect = 0; small = 0; flatdec = 1; st_flatdecal++; }
    if (R[27]) { uint32_t key = (R[19] << 8 | R[20]) << 1 | (R[14] != 0); int k = 0; for (; k < 8 && st_bl[k][0] && st_bl[k][0] != key + 1; k++); if (k < 8) { st_bl[k][0] = key + 1; st_bl[k][1]++; } }
    /* c487 (c485 cockpit part back, user 06:47): the cockpit cage is drawn with depth test ALWAYS and no depth write (frame
       capture "z 1/0/8", like the HUD), so it never received the sun shadow - the cockpit stayed lit in shade. A z-ALWAYS draw of a
       shape at the eye (rhw < 0.99) receives; the HUD (no shape, rhw 1) does not. sunshadow.ini CockpitShade=0 = off. */
    int cage = R[23] == 8 && sun_cpshade && ci_cur_eye() && v[0].w > 0.15f && v[0].w < 0.99f;
    if (cage) { for (int i = 1; i < n; i++) if (v[i].w <= 0.15f) { cage = 0; break; } }   /* c547: every vertex within ~7 m, not only the first: the sky dome's lower ring (w 0.08..0.29, first vertex 0.2) passed and got the sun / baked shadow - a dark band at the horizon where the fog colour should be (arctic, third person) */
       /* c492: closer than ~7 m - the sky dome is also an eye shape drawn z ALWAYS (w ~0.01): it got building shadows as dark bands */ if (cage) st_cpshade++;
    if ((R[23] != 8 || cage) && !additive && !small && !effect) {
        static uint32_t pgen, pseq; static float P[16];
        if (pgen != sun_T_gen || pseq != sp_cur.seq) { pgen = sun_T_gen; pseq = sp_cur.seq;
            for (int i = 0; i < 4; i++) for (int j = 0; j < 3; j++) { float a = 0; for (int k = 0; k < 3; k++) a += sun_T[j][k] * sp_cur.Q[k][i]; if (i == 3) a += sun_T[j][3]; P[i * 4 + j] = a; }
            P[3] = P[7] = P[11] = 0; P[15] = 1; }
        static uint32_t bgen, bseq; static float B[16];
        if (bm_ok && (bseq != sp_cur.seq || bgen != (uint32_t)bm_tex)) { bseq = sp_cur.seq; bgen = (uint32_t)bm_tex;
            for (int i = 0; i < 4; i++) for (int j = 0; j < 2; j++) { float a = 0; for (int k = 0; k < 3; k++) a += bm_T[j][k] * sp_cur.Q[k][i]; if (i == 3) a += bm_T[j][3]; B[i * 4 + j] = a; }
            for (int i = 0; i < 4; i++) { B[i * 4 + 2] = 0; B[i * 4 + 3] = i == 3 ? 1.0f : 0.0f; } }
        int ground = ovl ? ovl_ground : (ci_cur_terr() || (ci_cur < 0 && tss_all[0][13] == 3 && tss_all[0][14] == 3)) && (tr_ok || bk_mapkept) && !flatdec;   /* c486: a decal has no light texture of its own: the baked mask darkens it like an object */   /* clamped texture outside a tracked shape (zoom view): ground tile */   /* c471: the baked (mission / hill) layer is for objects; the ground has its own light texture */
        if (bm_ok) { memcpy(rs_.shm2, B, 64); rs_.shb[0] = ground ? 2.0f : 1.0f;   /* c503: c498's replace mode (3) removed - it punched holes into hill shadows */ rs_.shb[1] = (float)sun_bakednear; } else rs_.shb[0] = 0;   /* c482: ground = 2: the mask only removes live shadow where the map's baked shadow already is (mech shadows showed inside baked shadows) */
        static uint32_t fgen, fseq; static float PF[16];
        if (sunF_ok && (fgen != sun_T_gen || fseq != sp_cur.seq)) { fgen = sun_T_gen; fseq = sp_cur.seq;
            for (int i = 0; i < 4; i++) for (int j = 0; j < 3; j++) { float a = 0; for (int k = 0; k < 3; k++) a += sunF_T[j][k] * sp_cur.Q[k][i]; if (i == 3) a += sunF_T[j][3]; PF[i * 4 + j] = a; }
            PF[3] = PF[7] = PF[11] = 0; PF[15] = 1; }
        if (sunF_ok) { memcpy(rs_.shm3, PF, 64); rs_.shb[2] = 1; { float tx = 2 * sun_far / (float)sun_size, fb = sun_bias > 1.5f * tx ? sun_bias : 1.5f * tx; rs_.shb[3] = fb / (2 * (sun_far + 500.0f)); } } else rs_.shb[2] = 0;   /* c443; c459: far-cascade bias 1.5 texels (~0.7 m), was Bias x Far/Range (~2 m): far moving objects' shadows sat detached from them (seen from high ground) */
        { float *W = rs_.shq; for (int i2 = 0; i2 < 4; i2++) { for (int k = 0; k < 3; k++) W[i2 * 4 + k] = sp_cur.Q[k][i2]; W[i2 * 4 + 3] = i2 == 3 ? 1.0f : 0.0f; } }   /* c449: world position for the point lights */
        memcpy(rs_.shm, P, 64); rs_.shp[0] = 1; rs_.shp[1] = sun_missdark && sun_dark_m >= 0 ? sun_dark_m : sun_dark; rs_.shp[2] = sun_soft / (float)sun_size; rs_.shp[3] = sun_bias / (2 * sun_depth); st_recv_draws++;
        { int gterr = ovl ? ovl_gterr : (ci_cur_terr() || (ci_cur < 0 && tss_all[0][13] == 3 && tss_all[0][14] == 3)) && !flatdec; rs_.pl_noground = gterr && !sun_plgnd; if (!ovl && gterr && R[14]) { gov_note(v, n, ground, gterr); gov_gr++; } }   /* c582 */
        if (fx_on()) {   /* c601; c601c: alpha test allowed when the texture has no see-through texels; reasons counted for the log */
            int why = (ci_cur_terr() || (tss_all[0][13] == 3 && tss_all[0][14] == 3)) ? 2 : cage ? 3 : (sp_cur.kind != 3 && !lb_zoom_cam()) ? 4 : !R[14] ? 5 : R[27] ? 6 : !(prim >= 4 && prim <= 6) ? 8 : !fx_metal(v, n) ? 1 : 0;   /* c604: cut-out textures allowed (mech textures with alpha) */   /* c603: by position, not by ci_cur */
            fx_why[why]++; if (!why) fx_normals(v, n, prim, idx, ni); }
        if (bk_gcol[0] > 0) rs_.shp[1] = -1.0f;   /* c514: the light texture's shadow colour (point_lights -> gsc) */
        else if (ground && bk_gtarget > 0) rs_.shp[1] = bk_gtarget;   /* c512: the baked ground shadows were recoloured to this live shadow level at load: the same on the ground */
        else if (ground && sun_gndlive && bk_gdark > 0) rs_.shp[1] = bk_gdark;   /* c503: live shadows on the ground as dark as the light texture's own (baked) shadows: one shadow look */
        if (R[27]) { st_recv_blend++; st_recv_bl = R[19] << 8 | R[20]; }   /* c445 diagnostics: blended receivers (light effects?) */
    }
    /* caster: opaque, z write, main camera, triangles */
    /* c432: terrain tiles (texture clamped in u and v) do not cast: the tile LOD changes as the camera moves and the hills'
       self-shadowing popped / flickered; meshes (wrapped textures) cast, like Core Critical (mesh casters, terrain receives) */
    int terrain = tss_all[0][13] == 3 && tss_all[0][14] == 3;
    if ((screencast() || mesh_fallback) && sp_cur.kind == 3 && R[14] && !R[27] && !R[15] && !R[41] && !terrain && prim >= 4 && prim <= 6) {
        int ntri = idx ? (prim == 4 ? ni / 3 : ni - 2) : (prim == 4 ? n / 3 : n - 2); if (ntri <= 0) return 0;
        if (!cst_room(n, ntri * 3)) return 0;
        uint32_t base = (uint32_t)cst_nv; float *o = cst_v + (size_t)cst_nv * 3; const MlrCam *c = &sp_cur;
        for (int i = 0; i < n; i++) { float w = v[i].w > 1e-7f ? 1.0f / v[i].w : 1e7f, hx = v[i].x * w, hy = v[i].y * w;
            for (int k = 0; k < 3; k++) o[i * 3 + k] = c->Q[k][0] * hx + c->Q[k][1] * hy + c->Q[k][2] * w + c->Q[k][3]; }
        cst_nv += n; uint32_t *ix = cst_i + cst_ni;
        for (int t = 0; t < ntri; t++) { uint32_t a, b, d;
            if (prim == 4) { a = 3 * t; b = a + 1; d = a + 2; } else if (prim == 5) { a = t; b = t + 1; d = t + 2; } else { a = 0; b = t + 1; d = t + 2; }
            if (idx) { a = idx[a]; b = idx[b]; d = idx[d]; }
            if (a >= (uint32_t)n || b >= (uint32_t)n || d >= (uint32_t)n) continue;
            *ix++ = base + a; *ix++ = base + b; *ix++ = base + d; }
        cst_ni = (int)(ix - cst_i); st_cast_draws++;
    }
    return 0;
}
/* c435: casters = whole MLR meshes (Core Critical style: full model geometry with its exact local-to-world transform),
   not the screen-clipped pre-transformed triangles (those cut the shadow where the mesh left the screen and changed with
   the view / zoom). MLRClipper::DrawShape 0x4f1830 (entry guard) gets DrawShapeInformation*: [+0] MLRShape, [+0x20]
   shape_to_world (LinearMatrix4D). MLRShape: [+0x14] primitive pointers, byte [+0x1c] count. Primitive: coords +0x14 /
   count +0x18 (Point3D), index +0x48 / count +0x4c (uint16, MLRIndexedPrimitiveBase), PMesh polygon lengths +0x60 / count
   +0x64 (bytes, fans); otherwise triangle lists. MLR_Terrain2 (vtable 0x755ce8) is skipped, shapes over 300 m too.
   Every instance (shape + matrix pointer) seen by the main camera is kept: static ones (matrix unchanged) for the whole
   mission, moving ones for 1 s after they were last drawn, so the shadow map does not depend on what is on screen this
   frame. MW4X64_SUNSHADOW_SCREENCAST=1 = the old screen-space casters. */
static int gok(uint32_t a, uint32_t n) {   /* c436: guest range check before touching mesh data (cached instances can point at freed memory) */
    if (a < 0x400000u || n > 0x4000000u) return 0;   /* c438: no alignment rule - MLR mesh data is packed (coords / index at odd addresses) */ uint64_t e = (uint64_t)a + n;
    return (a >= 0x10000000u && e <= 0x6c000000u) || (a >= 0x80000000u && e <= 0xf0000000u) || (a < 0x10000000u && e <= 0x10000000u); }
typedef struct { uint32_t shape, mptr; float m[12]; uint32_t seen, stable; uint8_t big, dead, fast, small; double t; uint32_t lshape, lmptr, lupd; float rel[12]; int lidx, fastn; float pv[3]; uint32_t pvf; uint8_t eye, cutout, everm, terr; uint16_t lstab; int ac; uint32_t drew; uint8_t drewever, tower, nodraw; int bucket_next; float p0[3]; uint8_t p0ok, tiny; uint32_t first, fxok; int32_t cell[3]; } CastInst;   /* c623: cell = 16 m grid cell it is indexed under */   /* c511: drew = last frame a draw came from inside its DrawShape; tower = tower.inc class */   /* c463: ac = alpha capture + 1 */   /* c443: fast / small / t; c448: link; c450: link index, fast count */
static CastInst *ci; static int ci_n, ci_cap; static uint32_t ci_frame;
/* c603: metal reflections - which scene draws belong to a mech / vehicle. The game's sorter draws a shape's primitives after
   MLRClipper::DrawShape has returned, so ci_cur (the shape being drawn) is -1 for them; the parts that DrawShape handed over
   this frame and that have moved since they were first seen (mechs, vehicles, turrets - not buildings, trees, rocks) are
   collected once a frame, and a draw counts as metal when its world box is small (< 16 m across) and centred within 7 m of
   such a part. Missiles (fast), the cockpit (eye), terrain and very big shapes are left out. */
static uint32_t fx_mvf = 0xffffffffu;
static int fx_metal(const RVert *v, int n) {
    if (fx_mvf != ci_frame) { fx_mvf = ci_frame; fx_mvn = 0; fx_seen = 0;
        int cockpit = cp_cage_frame + 2u >= frames_drawn;   /* c622: the 'at the camera' rule only matters in the cockpit view */
        for (int i = 0; i < ci_n && fx_mvn < 512; i++) { CastInst *e = &ci[i];
            if (e->seen + 2u >= ci_frame && !e->dead) fx_seen++;
            if (e->dead || e->terr || e->big || e->tower == 1 || e->tower == 2 || e->seen + 6u < ci_frame) continue;
            if ((e->everm || fx_mob_has(e->shape)) && !e->fast && !(e->eye && cockpit)) e->fxok = ci_frame + 1u;   /* c622: qualifies now */
            if (!e->fxok || ci_frame + 1u - e->fxok > 45u) continue;   /* c622: kept 45 frames after it last qualified - a walking mech's parts dropped out for single frames (camera within 6 m of the part, a fast flag from a shared-matrix hop) and its reflection / drops / shadow lookup switched on and off */   /* c605: tower is 3 (= not a tower piece) for every other shape - 'e->tower' alone left out everything */
            fx_mv[fx_mvn][0] = e->m[3]; fx_mv[fx_mvn][1] = e->m[7]; fx_mv[fx_mvn][2] = e->m[11]; fx_mvn++; } }
    if (!fx_mvn || n < 3 || !sp_cur.qok) return 0;
    const MlrCam *c = &sp_cur; float mn[3] = { 1e30f, 1e30f, 1e30f }, mx[3] = { -1e30f, -1e30f, -1e30f };
    for (int i = 0; i < n; i++) { float w = v[i].w > 1e-7f ? 1.0f / v[i].w : 1e7f, hx = v[i].x * w, hy = v[i].y * w;
        for (int k = 0; k < 3; k++) { float p = c->Q[k][0] * hx + c->Q[k][1] * hy + c->Q[k][2] * w + c->Q[k][3]; if (p < mn[k]) mn[k] = p; if (p > mx[k]) mx[k] = p; } }
    /* c606: no size limit any more - the game's sorter batches the triangles of several objects with the same texture into
       one draw (AI mechs / vehicles were in 'box > 16 m' draws). The draw qualifies when its box comes within FX_R of a moving
       part; fx_normals() then keeps the highlight only on the vertices near one (the rest of the draw stays plain). */
    fx_nrn = 0;   /* c618: every part near the draw (fx_normals tests each vertex only against these, was all moving parts) */
    for (int j = 0; j < fx_mvn; j++) { float d2 = 0; for (int k = 0; k < 3; k++) { float p = fx_mv[j][k], q = p < mn[k] ? mn[k] - p : p > mx[k] ? p - mx[k] : 0; d2 += q * q; }
        if (d2 < fx_near) fx_near = d2; if (d2 < FX_R * FX_R && fx_nrn < 64) fx_nr[fx_nrn++] = (short)j; }   /* (vertices beyond FX_R get no normal) */
    return fx_nrn > 0;
}
/* c603: the last ground draws of this frame (vertex positions hashed): a blended layer drawn on exactly the same vertices
   right after is the ground's detail texture and gets the same sun shadow as the ground. MW4X64_GNDOVL=0 = off. */
typedef struct { uint32_t frame, seq, h; int n, ground, gterr; } GovRec;
static GovRec gov[4]; static int gov_k;
static uint32_t gov_hash(const RVert *v, int n) { uint32_t h = 2166136261u; for (int i = 0; i < n; i++) { uint32_t a, b; memcpy(&a, &v[i].x, 4); memcpy(&b, &v[i].y, 4); h = (h ^ a) * 16777619u; h = (h ^ b) * 16777619u;   /* c618: word-wise (was byte-wise) */   /* c604: x, y only - the detail pass has its own depth (z) */ } return h; }
static int gov_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("MW4X64_GNDOVL"); on = !(e && *e == '0'); } return on; }
static void gov_note(const RVert *v, int n, int ground, int gterr) { if (!gov_on() || n < 3 || n > 4096) return; GovRec *g = &gov[gov_k++ & 3]; g->frame = frames_drawn; g->seq = sp_cur.seq; g->n = n; g->h = gov_hash(v, n); g->ground = ground; g->gterr = gterr; }
static int gov_match(const RVert *v, int n, int *ground, int *gterr) {
    if (!gov_on() || n < 3 || n > 4096) return 0; uint32_t h = 0; int hd = 0;
    for (int k = 0; k < 4; k++) { const GovRec *g = &gov[k]; if (g->n != n || g->frame != frames_drawn || g->seq != sp_cur.seq) continue;
        if (!hd) { h = gov_hash(v, n); hd = 1; } if (g->h == h) { *ground = g->ground; *gterr = g->gterr; return 1; } }
    return 0;
}
#define CAST_BUCKETS 16384u
static int ci_heads[CAST_BUCKETS];
/* c623 (user: swamp01 / arctic03 frame rate falling the longer the mission ran; profiler: host_mlr_drawshape 63 % of all
   samples): identical objects drawn through one shared scratch matrix (trees, rocks, debris of one kind) were all in ONE
   bucket, and every DrawShape walked all of them - work grew with the square of the objects cached so far. The index is now
   by shape, matrix pointer AND 16 m grid cell; a match searches the 27 cells around the position (the match radius is 8 m).
   An entry whose position left its cell is re-indexed at the frame end. */
#define CI_CELL 16.0f
static int32_t ci_cellc(float v) { if (!(v == v)) return 0; float c = floorf(v * (1.0f / CI_CELL)); return c < -1e6f ? -1000000 : c > 1e6f ? 1000000 : (int32_t)c; }
static unsigned ci_bucket(uint32_t shape, uint32_t mp, int32_t cx, int32_t cy, int32_t cz) {
    uint32_t h = (shape >> 2) * 0x9e3779b1u ^ (mp >> 2) * 0x85ebca6bu ^ (uint32_t)cx * 0x27d4eb2du ^ (uint32_t)cy * 0x165667b1u ^ (uint32_t)cz * 0xc2b2ae35u;
    return (h ^ (h >> 16)) & (CAST_BUCKETS - 1);
}
static void ci_index_at(int i, const float *m) {
    ci[i].cell[0] = ci_cellc(m[3]); ci[i].cell[1] = ci_cellc(m[7]); ci[i].cell[2] = ci_cellc(m[11]);
    unsigned b = ci_bucket(ci[i].shape, ci[i].mptr, ci[i].cell[0], ci[i].cell[1], ci[i].cell[2]);
    ci[i].bucket_next = ci_heads[b];
    ci_heads[b] = i + 1;
}
static void ci_index_add(int i) { ci_index_at(i, ci[i].m); }
static int ci_match(uint32_t shape, uint32_t mp, const float m[12], int *same) {
    int exact = ci_n, nearest = ci_n;
    float best = 64.0f;
    int32_t c0 = ci_cellc(m[3]), c1 = ci_cellc(m[7]), c2 = ci_cellc(m[11]);
    for (int nb = 0; nb < 27; nb++) { int32_t qx = c0 + nb % 3 - 1, qy = c1 + nb / 3 % 3 - 1, qz = c2 + nb / 9 - 1;   /* c623 */
    for (int link = ci_heads[ci_bucket(shape, mp, qx, qy, qz)]; link; link = ci[link - 1].bucket_next) {
        int i = link - 1;
        const CastInst *q = &ci[i];
        if (q->shape != shape || q->mptr != mp || q->cell[0] != qx || q->cell[1] != qy || q->cell[2] != qz) continue;
        if (q->seen == ci_frame) {
            if (i < exact && !memcmp(q->m, m, sizeof q->m)) exact = i;
            continue;
        }
        float dx = q->m[3] - m[3], dy = q->m[7] - m[7], dz = q->m[11] - m[11];
        float distance = dx * dx + dy * dy + dz * dz;
        if (distance < best || (distance == best && i < nearest && nearest != ci_n)) {
            best = distance;
            nearest = i;
        }
    } }
    *same = exact != ci_n;
    return *same ? exact : nearest;
}

#include "tower.inc"   /* c511: air control tower lamps / beam / light */
/* c511: tree shadows from the model data. Cut-out shapes (trees) cast from their MLR primitives - coordinates (+0x14 / +0x18),
   texture coordinates (+0x1c / +0x20, one per coordinate) and byte indices (+0x48 / +0x4c, PMesh fans +0x60 / +0x64) - with
   the leaf texture's alpha, instead of the c463 screen capture (no shadow until the tree had been fully on screen, the
   capture froze the level of detail it was first seen at, and its texture ids went stale when the game re-created its
   textures). The texture of a primitive is learned from the game's own draws: a shape's draws (between DrawShape's entry and
   return) are matched in order to its primitives' render states (+0x24, consecutive repeats merged); state -> texture id
   (+ alpha reference), checked against the texture's creation serial (r_tex_birth). A shape whose states are not all known
   yet uses the c463 capture (now also dropped when its texture was re-created). sunshadow.ini TreeShadowsFromModel=0 = off. */
typedef struct { uint32_t key, tex, birth; int ref; } TLMap;
static TLMap tl_map[4096]; static int tl_cnt;
static uint32_t tl_tx[16]; static int tl_rf[16], tl_n, tl_bad;
static void tl_begin(void) { tl_n = 0; tl_bad = 0; }
static void ci_drew_mark(void) { if (ci_cur < 0 || ci_cur >= ci_n) return; CastInst *ce = &ci[ci_cur]; ce->drew = ci_frame; ce->drewever = 1; ce->nodraw = 0; tl_note(rs_.tex[0], shadow_alpha_ref()); }
static void tl_note(uint32_t tex, int ref) { if (tl_bad) return; if (tl_n && tl_tx[tl_n - 1] == tex && tl_rf[tl_n - 1] == ref) return; if (tl_n >= 16) { tl_bad = 1; return; } tl_tx[tl_n] = tex; tl_rf[tl_n] = ref; tl_n++; }
static TLMap *tl_find(uint32_t key, int add) {
    uint32_t h = (key * 2654435761u) >> 20; for (int k = 0; k < 4096; k++) { TLMap *m = &tl_map[(h + (uint32_t)k) & 4095];
        if (m->key == key && m->tex) return m; if (!m->tex) { if (!add || tl_cnt > 3500) return NULL; m->key = key; tl_cnt++; return m; } }
    return NULL; }
static void tl_reset(void) { memset(tl_map, 0, sizeof tl_map); tl_cnt = 0; }
static int mlr_prim_ok(uint32_t p) { if (!gok(p, 0x70)) return 0; uint32_t vt = R32(p); return vt >= 0x740000u && vt < 0x780000u && vt != 0x755ce8u; }
static void tl_end(void) {
    if (!sun_mlrtree || tl_bad || tl_n <= 0 || ci_cur < 0 || ci_cur >= ci_n || !sp_cur.qok || sp_cur.kind != 3) return;
    CastInst *e = &ci[ci_cur]; if (!e->cutout) return;
    uint32_t sh = e->shape, prims = R32(sh + 0x14); int np = R8(sh + 0x1c); if (np <= 0 || np > 32 || !gok(prims, (uint32_t)np * 4u)) return;
    uint32_t keys[32]; int nk = 0;
    for (int pi = 0; pi < np; pi++) { uint32_t p = R32(prims + 4u * (uint32_t)pi); if (!mlr_prim_ok(p)) return; uint32_t k = R32(p + 0x24); if (nk && keys[nk - 1] == k) continue; keys[nk++] = k; }
    if (nk != tl_n) { static int nl; if (nl < 6) { nl++; fprintf(stderr, "[treeshadow] shape %08x: %d primitive states but %d textures drawn - not learned this time\n", sh, nk, tl_n); } return; }
    for (int i = 0; i < nk; i++) { TLMap *m = tl_find(keys[i], 1); if (!m) return; uint32_t b = r_tex_birth(tl_tx[i]);
        if (m->tex != tl_tx[i] || m->birth != b || m->ref != tl_rf[i]) { static int nl; if (nl < 16) { nl++; fprintf(stderr, "[treeshadow] primitive state %08x -> texture %u (alpha ref %d)\n", keys[i], tl_tx[i], tl_rf[i]); } }
        m->key = keys[i]; m->tex = tl_tx[i]; m->birth = b; m->ref = tl_rf[i]; } }
/* c476: where the camera really is inside the cockpit cage (cage model space: x right, y up, z forward; the c475 previews
   assumed the eye at the model origin) and where it looks. Shape matrix m = 3x4 rows [R | t] (world = R * local + t), camera
   c2w the same. Logged for shapes drawn at the eye with 4..8 primitives (the cages): the first 6 times, then whenever the
   eye moved > 10 cm or the view turned > 10 degrees (at most once a second, 80 lines). */
static void cp_eye_trace(uint32_t shape, const float *m) {
    int np = R8(shape + 0x1c); if (np < 4 || np > 8) return;
    static int nl; static double lt; static float le[3], lf[3]; if (nl >= 80) return;
    const float *c = sp_cur.c2w; float p[3] = { c[3] - m[3], c[7] - m[7], c[11] - m[11] }, e[3], f[3], fw[3] = { c[2], c[6], c[10] };
    for (int i = 0; i < 3; i++) { e[i] = m[i] * p[0] + m[4 + i] * p[1] + m[8 + i] * p[2]; f[i] = m[i] * fw[0] + m[4 + i] * fw[1] + m[8 + i] * fw[2]; }
    float sc = sqrtf(m[0] * m[0] + m[4] * m[4] + m[8] * m[8]); if (sc > 1e-6f) for (int i = 0; i < 3; i++) { e[i] /= sc * sc; f[i] /= sc; }
    double now = r_now_ms(); float de = sqrtf((e[0] - le[0]) * (e[0] - le[0]) + (e[1] - le[1]) * (e[1] - le[1]) + (e[2] - le[2]) * (e[2] - le[2])), dot = f[0] * lf[0] + f[1] * lf[1] + f[2] * lf[2];
    if (nl >= 6 && (now - lt < 1000.0 || (de < 0.10f && dot > 0.985f))) return;
    nl++; lt = now; memcpy(le, e, sizeof le); memcpy(lf, f, sizeof lf);
    fprintf(stderr, "[cockpit] cage shape %08x (%d primitives, scale %.3f, frame %u): eye at (%.3f %.3f %.3f) m in the cage, looking (%.3f %.3f %.3f) = yaw %.1f pitch %.1f deg\n",
        shape, np, sc, frames_drawn, e[0], e[1], e[2], f[0], f[1], f[2], atan2f(f[0], f[2]) * 57.29578f, asinf(f[1] < -1 ? -1 : f[1] > 1 ? 1 : f[1]) * 57.29578f);
}
static int screencast(void) { static int v = -1; if (v < 0) { const char *e = getenv("MW4X64_SUNSHADOW_SCREENCAST"); v = e && *e == '1'; } return v; }
void host_mlr_drawshape(uint32_t clipper, uint32_t info) {
    (void)clipper;
    if (!sun_on() || screencast() || !info || sp_cur.kind != 3) return;   /* c461: casters only from the main camera again - the other full-screen camera (0x528948, orthographic) draws scaled low-detail copies (doubled / blocky shadows) */
    if (sp_cur.kind != 3 && sp_main_ok) { float dx = sp_cur.c2w[3] - sp_main.c2w[3], dy = sp_cur.c2w[7] - sp_main.c2w[7], dz = sp_cur.c2w[11] - sp_main.c2w[11];
        if (dx * dx + dy * dy + dz * dz > 60.0f * 60.0f) return; }   /* c457: not from the far fixed full-screen camera (only the one near the player view) */
    uint32_t shape = R32(info), mp = R32(info + 0x20); if (!gok(shape, 0x20) || !gok(mp, 48)) return;
    float m[12]; memcpy(m, GP(mp), 48); if (!(m[3] == m[3]) || fabsf(m[3]) > 1e6f) return;
    /* c450: several objects can share one shape and one matrix pointer (identical trees / rocks / mechs drawn through the
       same scratch matrix): one cache entry flipped between them (shadows jumping, parts missing, a fast-moving false flag
       that hid Mad Dog arms for good). Among the entries of this (shape, matrix pointer) not yet drawn this frame, the one
       nearest to the new position is used (within 8 m); otherwise a new entry. */
    int same;
    int lo = ci_match(shape, mp, m, &same);
    if (same) { ci_cur = lo; return; }
    if (lo == ci_n) { if (ci_n == ci_cap) { int nc = ci_cap ? ci_cap * 2 : 1024; CastInst *n = realloc(ci, (size_t)nc * sizeof *n); if (!n) return; ci = n; ci_cap = nc; }
        memset(&ci[ci_n], 0, sizeof *ci); ci[ci_n].shape = shape; ci[ci_n].mptr = mp; ci[ci_n].first = ci_frame; ci_index_at(ci_n, m); ci_n++; }   /* c623: indexed at its position (e->m is filled below) */
    CastInst *e = &ci[lo];
    if (memcmp(e->m, m, 48)) {
        double now = r_now_ms(); float ddx = m[3] - e->m[3], ddy = m[7] - e->m[7], ddz = m[11] - e->m[11];
        if (e->t > 0 && now - e->t > 1.0 && now - e->t < 500.0 && e->seen + 1 == ci_frame) { float sp = sqrtf(ddx * ddx + ddy * ddy + ddz * ddz) / (float)((now - e->t) / 1000.0);
            if (sun_fast > 0 && sp > sun_fast && sp < 2000.0f) { if (e->fastn < 1000) e->fastn++; } else e->fastn = 0;
            e->fast = e->fastn >= 3; }   /* c443: missiles, by speed (meshes carry no name / id); c450: 3 fast frames in a row, cleared when slow */
        e->pv[0] = e->m[3]; e->pv[1] = e->m[7]; e->pv[2] = e->m[11]; e->pvf = e->seen;   /* c452: last position for the next-frame prediction */
        if (e->t > 0) { e->everm = 1;   /* c462: has moved since first drawn (mech, vehicle, turret) */
            if (!e->p0ok) { e->p0ok = 1; e->p0[0] = e->m[3]; e->p0[1] = e->m[7]; e->p0[2] = e->m[11]; }
            else if (!e->fast && !e->eye) { float sx = m[3] - e->m[3], sy = m[7] - e->m[7], sz = m[11] - e->m[11];
                if (sx * sx + sy * sy + sz * sz > 3.0f * 3.0f) { e->p0[0] = m[3]; e->p0[1] = m[7]; e->p0[2] = m[11]; }   /* c609: a jump = the entry hopped to another copy (shared matrix): start over */
                else { float hx = m[3] - e->p0[0], hz = m[11] - e->p0[2]; if (hx * hx + hz * hz > 15.0f * 15.0f) fx_mob_add(shape); } } }   /* c608: a shape that travelled > 15 m sideways is a unit kind (mech / vehicle) - falling trees or collapsing buildings do not get there */
        e->t = now; memcpy(e->m, m, 48); e->stable = 0; } else if (e->stable < 1000000) e->stable++;
    e->seen = ci_frame; e->dead = 0; ci_cur = lo;
    if (!e->tower) e->tower = (uint8_t)tw_class(shape);   /* c511 */
    tl_begin();   /* c511: this shape's draws -> texture of its primitives */
    { uint32_t pr = R32(shape + 0x14); e->terr = R8(shape + 0x1c) > 0 && gok(pr, 4) && gok(R32(pr), 4) && R32(R32(pr)) == 0x755ce8u; }   /* c471: MLR_Terrain2 shape (ground) */
    { float ex = m[3] - sp_cur.c2w[3], ey = m[7] - sp_cur.c2w[7], ez = m[11] - sp_cur.c2w[11]; e->eye = ex * ex + ey * ey + ez * ez < 36.0f; }   /* c457 */
    if (e->eye) cp_eye_trace(shape, m);   /* c476 */
}
/* c460: draws between DrawShape's entry and its return (gen_patches 0x4f2b03) belong to that shape */
void host_mlr_drawshape_end(void) { tl_end(); ci_cur = -1; }   /* c511: tl_end learns the primitives' textures */
static void ci_mark_cutout(void) { if (ci_cur >= 0 && ci_cur < ci_n) ci[ci_cur].cutout = 1; }
static int ci_cur_fast(void) { return ci_cur >= 0 && ci_cur < ci_n && ci[ci_cur].fast; }
static int ci_cur_terr(void) { return ci_cur >= 0 && ci_cur < ci_n && ci[ci_cur].terr; }   /* c471 */
static int ci_cur_eye(void) { return ci_cur >= 0 && ci_cur < ci_n && ci[ci_cur].eye; }   /* c472 */
/* c463: tree shadows from the leaf texture. A cut-out shape's draws (alpha-tested leaves and its opaque trunk, as the game drew
   them on screen) are turned back into world space (the camera's screen -> world mapping, as for the receivers), stored in the
   shape's local space (static trees: good for the whole mission) with texture and alpha reference, and cast through the alpha
   test. A frame's draws replace the stored ones only if none of them touched the screen edge (clipped geometry would cut the
   shadow). Until a shape has a capture, SkipCutouts decides (no live shadow, as c460). */
#define AC_PARTS 16
typedef struct { uint32_t tex; float ref; uint32_t first, count, birth; } ACPart;   /* c511: birth = texture creation serial */
typedef struct { float *v; uint32_t *ix; int nv, ni, cv, cix, np; ACPart p[AC_PARTS]; } ACBuf;   /* v: local x y z u v */
typedef struct { ACBuf cur, pend; uint32_t pend_fr; uint8_t pend_bad, used, ncommit; } ACap;
static ACap *acs; static int ac_n, ac_cap, ac_free = -1; static uint32_t st_ac_capt, st_ac_inst, st_ac_tris;
static int m34_inv(const float *A, float *I);
static void acb_clear(ACBuf *b) { b->nv = b->ni = b->np = 0; }
static void acb_free(ACBuf *b) { free(b->v); free(b->ix); memset(b, 0, sizeof *b); }
static void ac_release(int a) { if (a <= 0 || a > ac_n) return; ACap *c = &acs[a - 1]; acb_free(&c->cur); acb_free(&c->pend); c->used = 0; c->pend_fr = (uint32_t)ac_free; ac_free = a - 1; }
static void ac_reset_all(void) { for (int i = 0; i < ac_n; i++) { acb_free(&acs[i].cur); acb_free(&acs[i].pend); } ac_n = 0; ac_free = -1; }
static int ac_new(void) {
    int i; if (ac_free >= 0) { i = ac_free; ac_free = (int)acs[i].pend_fr; }
    else { if (ac_n == ac_cap) { int nc = ac_cap ? ac_cap * 2 : 256; ACap *n = realloc(acs, (size_t)nc * sizeof *n); if (!n) return 0; acs = n; ac_cap = nc; } i = ac_n++; }
    memset(&acs[i], 0, sizeof acs[i]); acs[i].used = 1; acs[i].pend_fr = 0xffffffffu; return i + 1; }
static void ac_capture(const RVert *v, int n, int prim, const uint16_t *idx, int ni, int aref) {
    if (ci_cur < 0 || ci_cur >= ci_n || n < 3 || n > 8192 || prim < 4 || prim > 6 || !sp_cur.qok) return;
    CastInst *e = &ci[ci_cur]; if (!e->cutout && aref < 0) return;   /* opaque draws only of shapes known to be cut-outs (trunk) */
    if (!e->ac) { e->ac = ac_new(); if (!e->ac) return; }
    ACap *c = &acs[e->ac - 1]; ACBuf *b = &c->pend;
    if (c->ncommit >= 3 && e->stable >= 30) return;   /* a still shape keeps its capture (CPU): 3 complete ones (the first can miss the trunk) */
    if (c->pend_fr != ci_frame) { c->pend_fr = ci_frame; c->pend_bad = 0; acb_clear(b); }
    if (c->pend_bad) return;
    int32_t W = (int32_t)R32(0x79d5d8), H = (int32_t)R32(0x79d5dc);
    float x0 = sp_cur.vp[1] * W, x1 = sp_cur.vp[3] * W, y0 = sp_cur.vp[0] * H, y1 = sp_cur.vp[2] * H;
    if (x0 > x1) { float t = x0; x0 = x1; x1 = t; } if (y0 > y1) { float t = y0; y0 = y1; y1 = t; }
    for (int i = 0; i < n; i++) if (!(v[i].x > x0 + 1.0f && v[i].x < x1 - 1.0f && v[i].y > y0 + 1.0f && v[i].y < y1 - 1.0f && v[i].w > 1e-7f)) { c->pend_bad = 1; return; }   /* clipped by the screen edge */
    int ntri = idx ? (prim == 4 ? ni / 3 : ni - 2) : (prim == 4 ? n / 3 : n - 2); if (ntri <= 0 || b->np >= AC_PARTS) { c->pend_bad = 1; return; }
    if (b->nv + n > b->cv) { int nc = (b->nv + n) * 2; float *nn = realloc(b->v, (size_t)nc * 20); if (!nn) { c->pend_bad = 1; return; } b->v = nn; b->cv = nc; }
    if (b->ni + ntri * 3 > b->cix) { int nc = (b->ni + ntri * 3) * 2; uint32_t *nn = realloc(b->ix, (size_t)nc * 4); if (!nn) { c->pend_bad = 1; return; } b->ix = nn; b->cix = nc; }
    float I[12]; if (!m34_inv(e->m, I)) { c->pend_bad = 1; return; }
    const MlrCam *cm = &sp_cur; float *o = b->v + (size_t)b->nv * 5;
    for (int i = 0; i < n; i++) { float w = 1.0f / v[i].w, hx = v[i].x * w, hy = v[i].y * w, P[3];
        for (int k = 0; k < 3; k++) P[k] = cm->Q[k][0] * hx + cm->Q[k][1] * hy + cm->Q[k][2] * w + cm->Q[k][3];
        for (int k = 0; k < 3; k++) o[5 * i + k] = I[k * 4] * P[0] + I[k * 4 + 1] * P[1] + I[k * 4 + 2] * P[2] + I[k * 4 + 3];
        o[5 * i + 3] = v[i].u0; o[5 * i + 4] = v[i].v0; }
    uint32_t base = (uint32_t)b->nv, *q = b->ix + b->ni, first = (uint32_t)b->ni;
    for (int t = 0; t < ntri; t++) { uint32_t a, bb, cc;
        if (prim == 4) { a = 3 * t; bb = 3 * t + 1; cc = 3 * t + 2; } else if (prim == 5) { a = t; bb = t + 1; cc = t + 2; } else { a = 0; bb = t + 1; cc = t + 2; }
        if (idx) { a = idx[a]; bb = idx[bb]; cc = idx[cc]; }
        if (a < (uint32_t)n && bb < (uint32_t)n && cc < (uint32_t)n) { *q++ = base + a; *q++ = base + bb; *q++ = base + cc; } }
    b->nv += n; b->ni = (int)(q - b->ix);
    ACPart *pp = &b->p[b->np++]; pp->tex = rs_.tex[0]; pp->birth = r_tex_birth(pp->tex); pp->ref = aref < 0 ? -1.0f : (float)aref / 255.0f; if (aref >= 0 && pp->ref < 0.02f) pp->ref = 0.02f; pp->first = first; pp->count = (uint32_t)b->ni - first;
    st_ac_capt++;
}
static void ac_commit(CastInst *e) {   /* frame end: a complete, unclipped capture of this frame replaces the stored one */
    if (!e->ac || e->ac > ac_n) return; ACap *c = &acs[e->ac - 1];
    if (c->pend_fr == ci_frame && !c->pend_bad && c->pend.np > 0) { ACBuf t = c->cur; c->cur = c->pend; c->pend = t; acb_clear(&c->pend); c->pend_fr = 0xffffffffu; if (c->ncommit < 255) c->ncommit++; } }
/* alpha casters of the frame (world x y z u v ref) and batches (texture, first index, count), sorted by texture */
static float *acv; static uint32_t *aci, *acb, *aci2; static int acv_n, acv_cap, aci_n, aci_cap, acb_n, acb_cap;
static int ac_emit(CastInst *e, const float *M) {
    if (!e->ac || e->ac > ac_n) return 0; ACBuf *b = &acs[e->ac - 1].cur; if (b->np <= 0 || b->nv <= 0) return 0;
    for (int pi = 0; pi < b->np; pi++) if (r_tex_birth(b->p[pi].tex) != b->p[pi].birth) { b->np = 0; acs[e->ac - 1].ncommit = 0; return 0; }   /* c511: texture re-created since the capture: capture again */
    if (acv_n + b->nv > 1500000 || aci_n + b->ni > 4500000) return 1;   /* full: nothing, but no solid fallback either */
    if (acv_n + b->nv > acv_cap) { int nc = (acv_n + b->nv) * 2; float *n = realloc(acv, (size_t)nc * 24); if (!n) return 1; acv = n; acv_cap = nc; }
    if (aci_n + b->ni > aci_cap) { int nc = (aci_n + b->ni) * 2; uint32_t *n = realloc(aci, (size_t)nc * 4); if (!n) return 1; aci = n; aci_cap = nc; }
    if (acb_n + b->np > acb_cap) { int nc = (acb_n + b->np) * 2 + 64; uint32_t *n = realloc(acb, (size_t)nc * 12); if (!n) return 1; acb = n; acb_cap = nc; }
    float *o = acv + (size_t)acv_n * 6; uint32_t base = (uint32_t)acv_n;
    for (int i = 0; i < b->nv; i++) { const float *s = b->v + 5 * i;
        for (int k = 0; k < 3; k++) o[6 * i + k] = s[0] * M[k * 4] + s[1] * M[k * 4 + 1] + s[2] * M[k * 4 + 2] + M[k * 4 + 3];
        o[6 * i + 3] = s[3]; o[6 * i + 4] = s[4]; o[6 * i + 5] = -1.0f; }
    for (int pi = 0; pi < b->np; pi++) { const ACPart *pp = &b->p[pi]; if (pp->first + pp->count > (uint32_t)b->ni) continue;
        uint32_t f = (uint32_t)aci_n;
        for (uint32_t k = 0; k < pp->count; k++) { uint32_t vi = b->ix[pp->first + k]; if (vi >= (uint32_t)b->nv) vi = 0; aci[aci_n++] = base + vi; o[6 * vi + 5] = pp->ref; }
        acb[3 * acb_n] = pp->tex; acb[3 * acb_n + 1] = f; acb[3 * acb_n + 2] = pp->count; acb_n++; st_ac_tris += pp->count / 3; }
    acv_n += b->nv; st_ac_inst++; return 1;
}
static uint32_t st_mlrtree, st_mlrtree_tris;
static int ac_room(int nv, int ni, int nb) {   /* c511: room in the alpha caster buffers */
    if (acv_n + nv > 1500000 || aci_n + ni > 4500000) return 0;
    if (acv_n + nv > acv_cap) { int nc = (acv_n + nv) * 2; float *n = realloc(acv, (size_t)nc * 24); if (!n) return 0; acv = n; acv_cap = nc; }
    if (aci_n + ni > aci_cap) { int nc = (aci_n + ni) * 2; uint32_t *n = realloc(aci, (size_t)nc * 4); if (!n) return 0; aci = n; aci_cap = nc; }
    if (acb_n + nb > acb_cap) { int nc = (acb_n + nb) * 2 + 64; uint32_t *n = realloc(acb, (size_t)nc * 12); if (!n) return 0; acb = n; acb_cap = nc; }
    return 1; }
/* cast a cut-out shape from its model data; 0 = not possible (unknown primitive state, no texture coordinates) */
static int mlr_alpha_emit(CastInst *e, const float *M) {
    if (!sun_mlrtree) return 0;
    uint32_t sh = e->shape; if (!gok(sh, 0x20)) return 0; uint32_t prims = R32(sh + 0x14); int np = R8(sh + 0x1c);
    if (np <= 0 || np > 32 || !gok(prims, (uint32_t)np * 4u)) return 0;
    int tv = 0, ti = 0; const TLMap *mp[32];
    for (int pi = 0; pi < np; pi++) { uint32_t p = R32(prims + 4u * (uint32_t)pi); if (!mlr_prim_ok(p)) return 0; uint32_t vt = R32(p);
        if (R32(vt + 0x88) != 0x4e4d70u || R32(vt + 0x8c) != 0x4e4d90u) return 0;   /* indexed primitives only */
        const TLMap *m = tl_find(R32(p + 0x24), 0); if (!m || r_tex_birth(m->tex) != m->birth) return 0; mp[pi] = m;
        int nc = (int)R32(p + 0x18), ni = (int)R32(p + 0x4c), ntc = (int)R32(p + 0x20);
        if (nc < 3 || nc > 65535 || ni < 3 || ni > 400000 || ntc != nc || !gok(R32(p + 0x14), (uint32_t)nc * 12u) || !gok(R32(p + 0x1c), (uint32_t)nc * 8u) || !gok(R32(p + 0x48), (uint32_t)ni)) return 0;
        tv += nc; ti += ni * 3; }
    if (!ac_room(tv, ti, np)) return 1;   /* full: nothing (no solid fallback) */
    for (int pi = 0; pi < np; pi++) { uint32_t p = R32(prims + 4u * (uint32_t)pi), vt = R32(p);
        uint32_t cp = R32(p + 0x14), tp = R32(p + 0x1c), ip = R32(p + 0x48); int nc = (int)R32(p + 0x18), ni = (int)R32(p + 0x4c);
        const uint8_t *pcb = (const uint8_t *)GP(cp), *tcb = (const uint8_t *)GP(tp), *ixb = (const uint8_t *)GP(ip);
        float ref = mp[pi]->ref < 0 ? -1.0f : (float)mp[pi]->ref / 255.0f; if (mp[pi]->ref >= 0 && ref < 0.02f) ref = 0.02f;
        uint32_t base = (uint32_t)acv_n; float *o = acv + (size_t)acv_n * 6;
        for (int i = 0; i < nc; i++) { float xyz[3], uv[2]; memcpy(xyz, pcb + 12 * (size_t)i, 12); memcpy(uv, tcb + 8 * (size_t)i, 8);
            for (int k = 0; k < 3; k++) o[6 * i + k] = xyz[0] * M[k * 4] + xyz[1] * M[k * 4 + 1] + xyz[2] * M[k * 4 + 2] + M[k * 4 + 3];
            o[6 * i + 3] = (uv[0] == uv[0] && fabsf(uv[0]) < 1e4f) ? uv[0] : 0; o[6 * i + 4] = (uv[1] == uv[1] && fabsf(uv[1]) < 1e4f) ? uv[1] : 0; o[6 * i + 5] = ref; }
        acv_n += nc;
        uint32_t first = (uint32_t)aci_n, *q = aci + aci_n;
        uint32_t lp = R32(p + 0x60); int nl = (int)R32(p + 0x64), pm = 0;
        if (R32(vt + 0x0c) == 0x4dfaa0u && nl > 0 && nl <= ni && gok(lp, (uint32_t)nl)) { int sum = 0; for (int k = 0; k < nl; k++) sum += R8(lp + (uint32_t)k); pm = sum == ni; }
        if (pm) { int at = 0; for (int k = 0; k < nl; k++) { int L = R8(lp + (uint32_t)k);
                for (int t = 1; t + 1 < L; t++) { uint32_t a = ixb[at], b = ixb[at + t], c = ixb[at + t + 1]; if (a < (uint32_t)nc && b < (uint32_t)nc && c < (uint32_t)nc) { *q++ = base + a; *q++ = base + b; *q++ = base + c; } }
                at += L; } }
        else for (int t = 0; t + 2 < ni; t += 3) { uint32_t a = ixb[t], b = ixb[t + 1], c = ixb[t + 2]; if (a < (uint32_t)nc && b < (uint32_t)nc && c < (uint32_t)nc) { *q++ = base + a; *q++ = base + b; *q++ = base + c; } }
        aci_n = (int)(q - aci); uint32_t cnt = (uint32_t)aci_n - first;
        if (cnt) { acb[3 * acb_n] = mp[pi]->tex; acb[3 * acb_n + 1] = first; acb[3 * acb_n + 2] = cnt; acb_n++; st_mlrtree_tris += cnt / 3; } }
    st_mlrtree++; return 1;
}
static int acb_cmp(const void *a, const void *b) { uint32_t x = ((const uint32_t *)a)[0], y = ((const uint32_t *)b)[0]; uint32_t fx = ((const uint32_t *)a)[1], fy = ((const uint32_t *)b)[1]; return x != y ? (x < y ? -1 : 1) : (fx < fy ? -1 : fx > fy); }
static void ac_sort(void) {   /* batches of one texture made contiguous: one draw per texture */
    if (acb_n <= 1) return; qsort(acb, (size_t)acb_n, 12, acb_cmp);
    uint32_t *n2 = realloc(aci2, (size_t)(aci_n > 0 ? aci_n : 1) * 4); if (!n2) return; aci2 = n2;
    int w = 0, o = 0; for (int k = 0; k < acb_n; k++) { uint32_t t = acb[3 * k], f = acb[3 * k + 1], c = acb[3 * k + 2];
        memcpy(aci2 + o, aci + f, (size_t)c * 4);
        if (w > 0 && acb[3 * (w - 1)] == t) acb[3 * (w - 1) + 2] += c; else { acb[3 * w] = t; acb[3 * w + 1] = (uint32_t)o; acb[3 * w + 2] = c; w++; }
        o += (int)c; }
    acb_n = w; memcpy(aci, aci2, (size_t)o * 4); aci_n = o;
}
static float sp_eye[3]; static uint32_t st_young;
/* c614: light cones (search lights on vehicles / mechs, lamp beams) are light, not bodies - they cast no shadow
   (user: the search light model showed a shadow). Recognised by shape: a small mesh (<= 48 coords), at least 10 m long,
   whose narrow end (< 20 % of the wide end) sits at the model's origin - the light's source. Pine trees and spires are
   the other way round (wide end at the origin). Result cached per primitive. MW4X64_CONESHADOW=1 = cones cast again. */
static uint32_t cone_p[1024]; static uint8_t cone_r[1024]; static uint32_t st_cone;
static int prim_is_cone(uint32_t p, const uint8_t *pcb, int nc) {
    static int on = -1; if (on < 0) { const char *e = getenv("MW4X64_CONESHADOW"); on = !(e && *e == '1'); } if (!on || nc < 4 || nc > 48) return 0;
    uint32_t h = (p >> 4) & 1023; for (int k = 0; k < 1024; k++) { uint32_t s = (h + (uint32_t)k) & 1023; if (cone_p[s] == p) return cone_r[s]; if (!cone_p[s]) { h = s; break; } }
    float mn[3] = { 1e30f, 1e30f, 1e30f }, mx[3] = { -1e30f, -1e30f, -1e30f };
    for (int i = 0; i < nc; i++) { float xyz[3]; memcpy(xyz, pcb + 12 * (size_t)i, 12); for (int a = 0; a < 3; a++) { if (!(fabsf(xyz[a]) < 1e4f)) return 0; if (xyz[a] < mn[a]) mn[a] = xyz[a]; if (xyz[a] > mx[a]) mx[a] = xyz[a]; } }
    int ax = 0; for (int a = 1; a < 3; a++) if (mx[a] - mn[a] > mx[ax] - mn[ax]) ax = a;
    float L = mx[ax] - mn[ax]; int r = 0;
    if (L >= 10.0f) {
        float w[2][2][2]; for (int e2 = 0; e2 < 2; e2++) for (int b = 0; b < 2; b++) { w[e2][b][0] = 1e30f; w[e2][b][1] = -1e30f; }
        for (int i = 0; i < nc; i++) { float xyz[3]; memcpy(xyz, pcb + 12 * (size_t)i, 12); float tt = (xyz[ax] - mn[ax]) / L; int e2 = tt < 0.15f ? 0 : tt > 0.85f ? 1 : -1; if (e2 < 0) continue;
            for (int b = 0, a = 0; a < 3; a++) { if (a == ax) continue; if (xyz[a] < w[e2][b][0]) w[e2][b][0] = xyz[a]; if (xyz[a] > w[e2][b][1]) w[e2][b][1] = xyz[a]; b++; } }
        float s0 = fmaxf(w[0][0][1] - w[0][0][0], w[0][1][1] - w[0][1][0]), s1 = fmaxf(w[1][0][1] - w[1][0][0], w[1][1][1] - w[1][1][0]);
        if (s0 >= 0 && s1 >= 0) { int narrow = s0 < s1 ? 0 : 1; float sn = narrow ? s1 : s0, sw = narrow ? s0 : s1;
            float oend = narrow ? mx[ax] : mn[ax];   /* the narrow end must be where the origin is */
            if (sw >= 1.0f && sn < 0.2f * sw && fabsf(oend) < 1.0f && mn[ax] <= 1.0f && mx[ax] >= -1.0f) r = 1;
            if (r) { static int nl; if (nl < 6) { nl++; fprintf(stderr, "[sunshadow] c614: light cone casts no shadow: prim %08x, %d coords, %.1f m long, %.1f m -> %.1f m wide\n", p, nc, L, sn, sw); } } } }
    cone_p[h] = p; cone_r[h] = (uint8_t)r; return r; }
static void cast_emit(CastInst *e, const float *ctr) {
    uint32_t sh = e->shape; if (!gok(sh, 0x20)) return; uint32_t prims = R32(sh + 0x14); int np = R8(sh + 0x1c);
    { static int nd; if (nd < 24) { nd++; fprintf(stderr, "[castdiag] instance shape %08x vt %08x prims %08x count %d (+0x18 %08x +0x1c %08x +0x20 %08x) pos %.1f %.1f %.1f\n", sh, R32(sh), prims, np, R32(sh + 0x18), R32(sh + 0x1c), R32(sh + 0x20), e->m[3], e->m[7], e->m[11]); } }
    if (np <= 0 || !gok(prims, (uint32_t)np * 4u)) return;   /* c448: no 64-primitive limit (damaged torsos have many) */
    float dx = e->m[3] - ctr[0], dz = e->m[11] - ctr[2]; float lim = (sun_far > sun_range ? sun_far : sun_range) + 80; if (dx * dx + dz * dz > lim * lim) return;
    /* c441: shapes centred on the camera (the sky box: 6 quads of +-100 m around the eye; cockpit / clouds) are not casters -
       they made a shadow that followed the player and darkened everything nearby */
    { float ex = e->m[3] - sp_eye[0], ey = e->m[7] - sp_eye[1], ez = e->m[11] - sp_eye[2]; if (e->eye || ex * ex + ey * ey + ez * ez < 6.0f * 6.0f) { st_rej[3]++; return; } }
    int cut_ac = e->cutout && sun_alphacast;   /* c463: cut-out cast through the texture alpha (below); c511: from its model data, else its capture */
    if (e->cutout && sun_cutout && !cut_ac) { st_rej[3]++; return; }   /* c460 */   /* c455: around the eye, not the shadow centre; c457: e->eye = it was at the drawing camera's eye when last drawn (cockpit cage): not cast from the cache either - after a switch to an outside view the cached cockpit cast a stray shadow */
    /* c452: the map drawn now is used by the NEXT frame's receivers, so a moving object's shadow trailed one frame behind it
       (worse with speed); moving objects drawn this frame cast from where they will be next frame (last step repeated) */
    float Mx[12]; memcpy(Mx, e->m, 48);
    if (sun_predict && e->stable < 30 && e->seen == ci_frame && e->pvf && e->seen > e->pvf && e->seen - e->pvf <= 3) { float k = 1.0f / (float)(e->seen - e->pvf);
        float vx = (e->m[3] - e->pv[0]) * k, vy = (e->m[7] - e->pv[1]) * k, vz = (e->m[11] - e->pv[2]) * k;
        if (vx * vx + vy * vy + vz * vz < 25.0f) { Mx[3] += vx; Mx[7] += vy; Mx[11] += vz; } }
    const float *M = Mx;
    if (cut_ac && (mlr_alpha_emit(e, M) || ac_emit(e, M))) return;   /* c463; c511 model data first */
    if (e->cutout && (sun_cutout || cut_ac)) { st_rej[3]++; return; }
    if (!e->tiny) {   /* c609: model size once (model space, all primitives) */
        float a0[3] = { 1e30f, 1e30f, 1e30f }, a1[3] = { -1e30f, -1e30f, -1e30f }; int any = 0;
        for (int pi = 0; pi < np; pi++) { uint32_t p = R32(prims + 4u * (uint32_t)pi); if (!gok(p, 0x70)) continue; uint32_t vt = R32(p); if (vt < 0x740000u || vt >= 0x780000u || vt == 0x755ce8u) continue;
            uint32_t cp = R32(p + 0x14); int nc = (int)R32(p + 0x18); if (nc < 3 || nc > 65535 || !gok(cp, (uint32_t)nc * 12u)) continue; const uint8_t *pc = (const uint8_t *)GP(cp);
            for (int i = 0; i < nc; i++) { float xyz[3]; memcpy(xyz, pc + 12 * (size_t)i, 12); for (int k = 0; k < 3; k++) { if (xyz[k] < a0[k]) a0[k] = xyz[k]; if (xyz[k] > a1[k]) a1[k] = xyz[k]; } } any = 1; }
        float ex = fmaxf(a1[0] - a0[0], fmaxf(a1[1] - a0[1], a1[2] - a0[2])); e->tiny = !any ? 2 : ex < 1.2f ? 1 : ex < 2.5f ? 3 : 2; }   /* c612: 3 = small (< 2.5 m) */
    if (e->tiny == 1 && e->stable < 30) { st_rej[3]++; return; }
    if (e->tiny != 2 && e->seen - e->first < 3u) { st_young++; return; }   /* c612: the new-entry wait (c609/c610) only for small models (< 2.5 m: shells, missiles) -
       it held mech parts back too (user: the own mech's shadow came back late after switching to third person) */   /* c609: tiny moving models (debris chunks from hits, shells, ejected bits: < 1.2 m) cast no live shadow - specks / flicker on the ground (user: when lasers hit a target) */
    for (int pi = 0; pi < np; pi++) {
        uint32_t p = R32(prims + 4u * (uint32_t)pi);
        { static int nd; if (nd < 48) { nd++; uint32_t v0 = gok(p, 0x70) ? R32(p) : 0;
            fprintf(stderr, "[castdiag] shape %08x prim %d/%d p %08x vt %08x slot34 %08x slot3 %08x coords %08x n %d index %08x n %d len %08x n %d\n", sh, pi, np, p, v0,
                v0 >= 0x740000u && v0 < 0x780000u ? R32(v0 + 0x88) : 0, v0 >= 0x740000u && v0 < 0x780000u ? R32(v0 + 0x0c) : 0,
                v0 ? R32(p + 0x14) : 0, v0 ? (int)R32(p + 0x18) : 0, v0 ? R32(p + 0x48) : 0, v0 ? (int)R32(p + 0x4c) : 0, v0 ? R32(p + 0x60) : 0, v0 ? (int)R32(p + 0x64) : 0); } }
        if (!gok(p, 0x70)) continue; uint32_t vt = R32(p);
        { static int nd; if (nd < 8 && gok(p, 0x80)) { nd++; char b[900]; int o2 = snprintf(b, sizeof b, "[primdump] prim %08x vt %08x:", p, vt);   /* c453: layout for alpha-tested casters (texture state / texcoords) */
            for (int w = 0; w < 32; w++) o2 += snprintf(b + o2, sizeof b - o2, " %08x", R32(p + 4u * (uint32_t)w)); fprintf(stderr, "%s\n", b); } }
        if (vt < 0x740000u || vt >= 0x780000u || vt == 0x755ce8u) continue;
        /* c436: indexed primitives only (SetIndexData / GetIndexData of MLRIndexedPrimitiveBase in the vtable) */
        if (R32(vt + 0x88) != 0x4e4d70u || R32(vt + 0x8c) != 0x4e4d90u) {   /* c455: log each skipped class once (ejection pod shadow) */
            static uint32_t sk[32]; static int nsk; int kn = 0; for (int k = 0; k < nsk; k++) if (sk[k] == vt) kn = 1;
            if (!kn && nsk < 32) { sk[nsk++] = vt; char b[700]; int o2 = snprintf(b, sizeof b, "[castskip] primitive class %08x (slot3 %08x) is not indexed - no shadow; shape %08x at %.1f %.1f %.1f:", vt, R32(vt + 0x0c), sh, e->m[3], e->m[7], e->m[11]);
                for (int w = 0; w < 30; w++) o2 += snprintf(b + o2, sizeof b - o2, " %08x", R32(p + 4u * (uint32_t)w)); fprintf(stderr, "%s\n", b); }
            continue; }
        uint32_t cp = R32(p + 0x14), ip = R32(p + 0x48); int nc = (int)R32(p + 0x18), ni = (int)R32(p + 0x4c);
        if (nc < 3 || nc > 65535 || ni < 3 || ni > 400000 || !gok(cp, (uint32_t)nc * 12u) || !gok(ip, (uint32_t)ni)) continue;
        const uint8_t *ixb = (const uint8_t *)GP(ip), *pcb = (const uint8_t *)GP(cp);   /* c438: unaligned data, read with memcpy */
        if (prim_is_cone(p, pcb, nc)) { st_cone++; continue; }   /* c614 */
#define IX(k) ((uint32_t)ixb[(size_t)(k)])   /* c440: MLR indices are BYTES (0x4dfd53 reads BYTE [index+i]; meshes have <= 256 coords) */
        uint32_t lp = R32(p + 0x60); int nl = (int)R32(p + 0x64); int pm = 0;
        if (R32(vt + 0x0c) == 0x4dfaa0u && nl > 0 && nl <= ni && gok(lp, (uint32_t)nl)) {   /* c436: PMesh lengths only for PMesh classes */ int sum = 0; for (int k = 0; k < nl; k++) sum += R8(lp + (uint32_t)k); pm = sum == ni; }
        int ntri = 0; if (pm) { for (int k = 0; k < nl; k++) { int L = R8(lp + (uint32_t)k); if (L >= 3) ntri += L - 2; } } else ntri = ni / 3;
        if (ntri <= 0 || !cst_room(nc, ntri * 3)) { st_rej[0]++; continue; }
        uint32_t base = (uint32_t)cst_nv; float *o = cst_v + (size_t)cst_nv * 3; float mn = 1e30f, mx = -1e30f;
        for (int i = 0; i < nc; i++) { float xyz[3]; memcpy(xyz, pcb + 12 * (size_t)i, 12); float x = xyz[0], y = xyz[1], z = xyz[2];
            for (int k = 0; k < 3; k++) o[3 * i + k] = x * M[k * 4] + y * M[k * 4 + 1] + z * M[k * 4 + 2] + M[k * 4 + 3];
            if (o[3 * i] < mn) mn = o[3 * i]; if (o[3 * i] > mx) mx = o[3 * i]; }
        if (mx - mn > 300.0f) { e->big = 1; st_rej[1]++; return; }
        if ((e->fast || (e->fastn >= 1 && e->tiny != 2)) && mx - mn < 6.0f) { st_rej[3]++; continue; }   /* c612: the first-fast-frame rule only for small models */   /* c610: from the first fast frame on (autocannon shells cast for the 3 frames before 'fast') */   /* c443: small fast meshes (missiles, projectiles) cast nothing */
        { float ymn = 1e30f, ymx = -1e30f; for (int i = 0; i < nc; i++) { if (o[3 * i + 1] < ymn) ymn = o[3 * i + 1]; if (o[3 * i + 1] > ymx) ymx = o[3 * i + 1]; } if (ymx - ymn > 300.0f) { e->big = 1; st_rej[1]++; return; } }
        uint32_t *q = cst_i + cst_ni;
        if (pm) { int at = 0; for (int k = 0; k < nl; k++) { int L = R8(lp + (uint32_t)k);
                for (int t = 1; t + 1 < L; t++) { uint32_t a = IX(at), b = IX(at + t), c = IX(at + t + 1); if (a < (uint32_t)nc && b < (uint32_t)nc && c < (uint32_t)nc) { *q++ = base + a; *q++ = base + b; *q++ = base + c; } }
                at += L; } }
        else for (int t = 0; t < ntri; t++) { uint32_t a = IX(3 * t), b = IX(3 * t + 1), c = IX(3 * t + 2); if (a < (uint32_t)nc && b < (uint32_t)nc && c < (uint32_t)nc) { *q++ = base + a; *q++ = base + b; *q++ = base + c; } else st_rej[2]++; }
        { static int nd; if (nd < 6 && nc >= 4) { nd++; char b[700]; int o2 = 0;
            o2 += snprintf(b + o2, sizeof b - o2, "[castdiag] data prim %08x nc %d ni %d pm %d coords:", p, nc, ni, pm);
            for (int i = 0; i < 4; i++) { float xyz[3]; memcpy(xyz, pcb + 12 * i, 12); o2 += snprintf(b + o2, sizeof b - o2, " (%.2f %.2f %.2f)", xyz[0], xyz[1], xyz[2]); }
            o2 += snprintf(b + o2, sizeof b - o2, " index:"); for (int i = 0; i < 12 && i < ni; i++) o2 += snprintf(b + o2, sizeof b - o2, " %u", IX(i));
            fprintf(stderr, "%s\n", b); } }
        cst_nv += nc; cst_ni = (int)(q - cst_i);
#undef IX
    }
}
static uint32_t st_inst;
static void m34_mul(const float *A, const float *B, float *C) {   /* C = A * B (3x4 affine, row major [r*4+c]) */
    for (int r = 0; r < 3; r++) { for (int c = 0; c < 4; c++) C[r * 4 + c] = A[r * 4] * B[c] + A[r * 4 + 1] * B[4 + c] + A[r * 4 + 2] * B[8 + c]; C[r * 4 + 3] += A[r * 4 + 3]; } }
static int m34_inv(const float *A, float *I) {
    float a = A[0], b = A[1], c = A[2], d = A[4], e = A[5], f = A[6], g = A[8], h = A[9], k = A[10];
    float det = a * (e * k - f * h) - b * (d * k - f * g) + c * (d * h - e * g); if (!(fabsf(det) > 1e-9f)) return 0; float id = 1 / det;
    I[0] = (e * k - f * h) * id; I[1] = (c * h - b * k) * id; I[2] = (b * f - c * e) * id;
    I[4] = (f * g - d * k) * id; I[5] = (a * k - c * g) * id; I[6] = (c * d - a * f) * id;
    I[8] = (d * h - e * g) * id; I[9] = (b * g - a * h) * id; I[10] = (a * e - b * d) * id;
    for (int r = 0; r < 3; r++) I[r * 4 + 3] = -(I[r * 4] * A[3] + I[r * 4 + 1] * A[7] + I[r * 4 + 2] * A[11]); return 1; }
/* c448: parts of a moving object that are off screen (top-down view, half the mech out of view) are not drawn, so their cached
   transform went stale and the shadow lost those parts. While drawn, each moving part remembers its transform relative to the
   drawn moving part (within 20 m) nearest to the shadow centre; while it is not drawn it follows that part. */
static void cast_link(const float *ctr) {
    /* c461: only parts of the player's own mech (within 15 m of the shadow centre = the mech) link, and a link is used only
       after its relative transform stayed the same for 20 frames (same rigid body): other mechs' parts had linked to the
       player's parts and moved with the player's arms / jumps */
    if (!sun_link) { for (int i = 0; i < ci_n; i++) ci[i].lshape = 0; return; }
    for (int i = 0; i < ci_n; i++) { CastInst *e = &ci[i]; if (e->seen != ci_frame || e->stable >= 30 || e->big) continue;
        { float ex = e->m[3] - ctr[0], ey = e->m[7] - ctr[1], ez = e->m[11] - ctr[2]; if (ex * ex + ey * ey + ez * ez > 225.0f) { e->lshape = 0; continue; } }
        int best = -1; float bd = 1e30f;
        for (int j = 0; j < ci_n; j++) { CastInst *q = &ci[j]; if (j == i || q->seen != ci_frame || q->stable >= 30 || q->big) continue;
            float dx = q->m[3] - e->m[3], dy = q->m[7] - e->m[7], dz = q->m[11] - e->m[11]; if (dx * dx + dy * dy + dz * dz > 225.0f) continue;
            float cx = q->m[3] - ctr[0], cy = q->m[7] - ctr[1], cz = q->m[11] - ctr[2], cd = cx * cx + cy * cy + cz * cz; if (cd < bd) { bd = cd; best = j; } }
        float ex = e->m[3] - ctr[0], ey = e->m[7] - ctr[1], ez = e->m[11] - ctr[2];
        if (best < 0 || bd >= ex * ex + ey * ey + ez * ez) { e->lshape = 0; continue; }   /* it is itself the anchor */
        float I[12], nr[12]; if (!m34_inv(ci[best].m, I)) continue; m34_mul(I, e->m, nr);
        int same = e->lshape && e->lidx == best && fabsf(nr[3] - e->rel[3]) < 0.25f && fabsf(nr[7] - e->rel[7]) < 0.25f && fabsf(nr[11] - e->rel[11]) < 0.25f;
        e->lstab = same ? (e->lstab < 60000 ? e->lstab + 1 : e->lstab) : 0;
        memcpy(e->rel, nr, 48); e->lshape = ci[best].shape; e->lmptr = ci[best].mptr; e->lidx = best; }
    for (int pass = 0; pass < 3; pass++)
        for (int i = 0; i < ci_n; i++) { CastInst *e = &ci[i]; if (e->seen == ci_frame || !e->lshape || e->lstab < 20 || e->lupd == ci_frame || e->stable >= 30) continue;
            { int j = e->lidx; if (j < 0 || j >= ci_n || j == i) continue; CastInst *q = &ci[j]; if (q->shape != e->lshape || q->mptr != e->lmptr) { e->lshape = 0; continue; }
                if (q->seen == ci_frame || q->lupd == ci_frame) { m34_mul(q->m, e->rel, e->m); e->lupd = ci_frame; } } }
}
static int *ci_map, ci_map_n;
static void cast_collect(const float *ctr) {
    if (screencast()) return;
    if (ci_map_n < ci_n) { int *nm = realloc(ci_map, (size_t)(ci_cap > ci_n ? ci_cap : ci_n) * sizeof *nm); if (!nm) return; ci_map = nm; ci_map_n = ci_cap > ci_n ? ci_cap : ci_n; }
    cast_link(ctr);
    /* c541: a second shadow of the player's mech far from it (user, frame_1 04:42). The player's parts are the (shape, matrix
       pointer) pairs drawn this frame within 15 m of the shadow centre (= the player's mech); another cache entry of the same
       pair that was not drawn this frame and lies more than 15 m away is a stale copy of a player part: dropped. Entries of
       those pairs that were drawn this frame far away are logged (a second drawing of the mech). MW4X64_SUNSHADOW_GHOST=0 off. */
    { static int gh = -1; if (gh < 0) { const char *ge = getenv("MW4X64_SUNSHADOW_GHOST"); gh = !(ge && *ge == '0'); }
      if (gh) { enum { PN = 256 }; uint32_t ps[PN], pm[PN]; int pn = 0;
        for (int i = 0; i < ci_n && pn < PN; i++) { CastInst *q = &ci[i]; if (q->seen != ci_frame || q->big) continue;
            float dx = q->m[3] - ctr[0], dy = q->m[7] - ctr[1], dz = q->m[11] - ctr[2]; if (dx * dx + dy * dy + dz * dz > 225.0f) continue;
            ps[pn] = q->shape; pm[pn] = q->mptr; pn++; }
        for (int i = 0; i < ci_n; i++) { CastInst *q = &ci[i]; if (q->big) continue;
            float dx = q->m[3] - ctr[0], dy = q->m[7] - ctr[1], dz = q->m[11] - ctr[2], d2 = dx * dx + dy * dy + dz * dz; if (d2 <= 225.0f) continue;
            int k = 0; for (; k < pn; k++) if (ps[k] == q->shape && pm[k] == q->mptr) break; if (k == pn) continue;
            static int nl; if (nl < 30) { nl++; fprintf(stderr, "[sunshadow] player part %08x/%08x also at (%.1f %.1f %.1f), %.0f m from the mech, %s (last drawn %u frames ago, stable %u, moved %d, linked %d)\n",
                q->shape, q->mptr, q->m[3], q->m[7], q->m[11], sqrtf(d2), q->seen == ci_frame ? "drawn this frame - kept" : "stale copy - dropped", ci_frame - q->seen, q->stable, q->everm, q->lshape != 0); }
            if (q->seen != ci_frame) { q->seen = ci_frame - 200000u; q->stable = 0; q->lshape = 0; q->lupd = 0; } } } }
    int w = 0; st_inst = 0; st_young = 0; acv_n = aci_n = acb_n = 0; st_ac_inst = st_ac_tris = 0; st_mlrtree = st_mlrtree_tris = 0;   /* c463; c511 */
    for (int i = 0; i < ci_n; i++) { CastInst *e = &ci[i]; uint32_t age = ci_frame - e->seen;
        int keep = age == 0 || (e->stable >= 30 ? age < (e->everm ? 300u : 108000u) : age < (e->lshape ? 60u : 6u)) || (e->lupd == ci_frame && age < 3600u);   /* c462: something that moved (a mech) and then stood keeps its cached shadow 5 s when no longer drawn, not 30 min: a destroyed mech's standing parts / an older detail level stayed as a second shadow */   /* c452: a moving object no longer drawn (and not following a drawn part) goes after 6 frames instead of staying put for 1 s */   /* c448: linked parts follow while the anchor is drawn */   /* static: 30 min, moving: 1 s */
        if (keep && sp_main_ok && !e->eye && (age > 20 || (age == 0 && e->drewever && ci_frame - e->drew > 20))) {
            /* c462: not drawn for 20 frames although its origin is in the main view: destroyed / removed.
               c511 (user: a destroyed tree / object kept its shadow until it was off screen): (1) the test covers the view plus
               the CullMargin the game now draws around it (60 % of it), from 1 m in front of the camera - a tree knocked down
               under the cockpit or beside the view was kept; (2) an object still handed to DrawShape whose draws stopped
               (the game keeps the destroyed element) casts nothing while its origin is well inside the view (nodraw, until it
               draws again). */
            const float *M = sp_main.w2c, *C = sp_main.c2w; float X = e->m[3], Y = e->m[7], Z = e->m[11];
            float cx = X * M[0] + Y * M[1] + Z * M[2] + M[3], cy = X * M[4] + Y * M[5] + Z * M[6] + M[7], cw = X * M[12] + Y * M[13] + Z * M[14] + M[15];
            if (cw > 1.0f && cw < 400.0f) { float sx = cx / cw, sy = cy / cw;
                if (age > 20) { float kx = fabsf(M[0] * C[0] + M[1] * C[4] + M[2] * C[8]) / cw, ky = fabsf(M[4] * C[1] + M[5] * C[5] + M[6] * C[9]) / cw;
                    float mx = 0.6f * sun_cullm * kx, my = 0.6f * sun_cullm * ky;
                    if (sx > 0.02f - mx && sx < 0.98f + mx && sy > 0.02f - my && sy < 0.98f + my) { keep = 0;
                        static int nl; if (nl < 20) { nl++; fprintf(stderr, "[sunshadow] cached caster at (%.1f %.1f %.1f) dropped: not drawn for %u frames inside the view%s (destroyed / removed)\n", X, Y, Z, age, (sx < 0 || sx > 1 || sy < 0 || sy > 1) ? " margin" : ""); } } }
                else if (cw > 5.0f && sx > 0.1f && sx < 0.9f && sy > 0.1f && sy < 0.9f && !e->nodraw) { e->nodraw = 1;
                    static int nl; if (nl < 20) { nl++; fprintf(stderr, "[sunshadow] caster at (%.1f %.1f %.1f) still handed over but no longer drawn: no shadow (destroyed)\n", X, Y, Z); } } } }
        if (!keep) { ci_map[i] = -1; ac_release(e->ac); continue; } ci_map[i] = w; ci[w++] = *e; e = &ci[w - 1];
        ac_commit(e);   /* c463 */
   /* c609: fast projectiles (autocannon shells) jump > 8 m a frame and get a new cache entry every frame - never 'fast', they cast specks / streaks on the ground. An entry casts once it was matched in 3 frames. */
        if (!e->big && !e->nodraw && e->tower != 1 && e->tower != 2) { cast_emit(e, ctr); st_inst++; } }   /* c511: nodraw; c522: tower lamps / light beam volume cast no shadow */
    { int moved = 0; for (int i = 0; i < w && !moved; i++) if (ci_cellc(ci[i].m[3]) != ci[i].cell[0] || ci_cellc(ci[i].m[7]) != ci[i].cell[1] || ci_cellc(ci[i].m[11]) != ci[i].cell[2]) moved = 1;   /* c623 */
      if (moved) w = -w - 1; }
    if (w < 0) { w = -w - 1; memset(ci_heads, 0, sizeof ci_heads); for (int i = 0; i < w; i++) ci_index_add(i); }
    else if (w != ci_n) {
        memset(ci_heads, 0, sizeof ci_heads);
        for (int i = 0; i < w; i++) ci_index_add(i);
    }
    ci_n = w;
    for (int i = 0; i < ci_n; i++) if (ci[i].lshape) { int j = ci[i].lidx; ci[i].lidx = (j >= 0 && j < ci_map_n) ? ci_map[j] : -1; if (ci[i].lidx < 0) ci[i].lshape = 0; }   /* c450 */
}
static void cast_reset(void) { ci_n = 0; memset(ci_heads, 0, sizeof ci_heads); ac_reset_all(); tw_reset(); tl_reset(); }   /* c511: tower shapes / learned textures (shape pointers and texture ids are per mission) */   /* c463: alpha captures too */
static void shadow_probe_draw(const RVert *v, int n, int screen) { (void)v; (void)n; (void)screen; if (sp_probe_left) sp_probe_left--; }
/* c434: baked shadows of the original game, off while the sun shadows are on (MW4X64_BAKEDLIGHT=1 keeps them):
   1) terrain: the map's light texture (compost texture "<map>_light_active", 1024x1024 15-bit with 2 more mip levels and
      borders) is multiplied into the terrain tiles when the map loads. Names come from the index file mw4x\sunshadow_baked.txt
      (one name per line, '#' comments; built at the first start from every ..\Resource\maps\*.mw4 table of contents:
      textures\composttexture\*light*.bid). The compost loader 0x540670 (gen_patches.py hook after the read at 0x540719)
      hands (texture object, name); a listed texture is flattened to its lit level (mean of its brightest quarter), so the
      tiles keep their brightness without the painted shadows. Applies when a map loads (Ctrl+F12 does not reload tiles).
   2) objects: the mission's .lights holds an MLRLookUpLight (vtable 0x7556ec) = the sun with a 1-bit baked shadow mask
      (MapOrigin +0x80/+0x88, ZoneSize +0x8c/+0x90, MapSize nx +0x9c / ny +0xa0, zone tiles +0xac (256x256 bits, 32-byte rows),
      ShadowIntensity +0xa8 used where the bit is 0, intensity +0x8 where it is 1; lighting 0x496050). ShadowIntensity is set to
      the intensity (restored on Ctrl+F12), so objects are no longer darkened by the baked mask.
   3) the same mask is saved once per mission as mw4x\sunshadow\<mission>.shd (text: header + one hex row of 256 bits per
      line; edit or delete to rebuild) and used by the sun shadows as the static shadow layer outside the live shadow map
      area, so far shadows exist everywhere without being recalculated. */
extern const char *host_path(const char *g);
static const char *gpath(const char *g, char *buf) { snprintf(buf, 600, "%s", host_path(g)); return buf; }   /* c436: absolute game paths (the host cwd follows the guest's) */
static int baked_keep(void) { static int v = -1; if (v < 0) { const char *e = getenv("MW4X64_BAKEDLIGHT"); v = e && *e == '1'; } return v; }
void host_tex_decode(uint32_t name, uint32_t surf) { (void)name; (void)surf; }   /* c433 entry guard, no longer used */
static char **bk_names; static int bk_nnames, bk_loaded;
/* Old mission assets can still submit these names to the renderer. */
static const char *bk_light_name(const char *name) {
    if (!strcmp(name, "codex_hd512_lunar01_light_active")) return "cx_hd512_lunar01_light_active";
    if (!strcmp(name, "codex_hd1024_lunar01_light_active")) return "cx_hd1024_lunar01_light_active";
    return name;
}
static void bk_lower(char *d, const char *s, int n) { int k = 0; for (; s[k] && k < n - 1; k++) d[k] = (char)(s[k] >= 'A' && s[k] <= 'Z' ? s[k] + 32 : s[k]); d[k] = 0; }
static void bk_index_build(const char *fn) {
    FILE *o = fopen(fn, "w"); if (!o) return; int found = 0;
    fprintf(o, "#v2\n# MW4x64 sun shadows: baked terrain light textures (compost texture names) that are flattened while the sun shadows are on.\n# Built from ..\\Resource\\maps\\*.mw4. One name per line; add or remove names freely (delete the file to rebuild it).\n");
    char mdir[600]; gpath("C:\\MW4\\Resource\\maps", mdir); DIR *d = opendir(mdir); struct dirent *e;
    while (d && (e = readdir(d))) {
        size_t L = strlen(e->d_name); if (L < 5 || strcasecmp(e->d_name + L - 4, ".mw4")) continue;
        char path[1300]; snprintf(path, sizeof path, "%s/%s", mdir, e->d_name); FILE *f = fopen(path, "rb"); if (!f) continue;
        uint8_t h[20]; if (fread(h, 1, 20, f) == 20 && !memcmp(h, "#VBD", 4)) {
            uint32_t doff; uint16_t c1; memcpy(&doff, h + 12, 4); memcpy(&c1, h + 16, 2);
            if (doff > 20 && doff < (64u << 20)) { uint8_t *t = malloc(doff - 20); if (t && fread(t, 1, doff - 20, f) == doff - 20) {
                size_t p = 0; for (int i = 0; i < c1 && p + 23 <= doff - 20; i++) { uint8_t nl = t[p + 22]; if (p + 23 + nl > doff - 20) break;
                    char nm[300]; memcpy(nm, t + p + 23, nl); nm[nl] = 0; p += 23 + nl; char lw[300]; bk_lower(lw, nm, sizeof lw);
                    char *b = strstr(lw, "composttexture\\"); if (!b) continue; b += 15; char *x = strstr(b, ".bid"); if (!x) continue; *x = 0; size_t bl = strlen(b);
                    if (!strstr(b, "_light_active") && !(bl > 6 && !strcmp(b + bl - 6, "_light"))) continue;   /* c437: not "lightgrey" etc. */
                    fprintf(o, "%s\n", bk_light_name(b)); found++; } }
              free(t); } }
        fclose(f); }
    if (d) closedir(d); fclose(o);
    fprintf(stderr, "[bakedlight] index %s built: %d light textures from ..\\Resource\\maps\n", fn, found);
}
static void bk_index_load(void) {
    if (bk_loaded) return; bk_loaded = 1; char fnb[600]; const char *fn = gpath("C:\\MW4\\mw4x\\sunshadow_baked.txt", fnb);
    FILE *f = fopen(fn, "r");
    if (f) { char l1[64] = ""; if (!fgets(l1, sizeof l1, f) || strncmp(l1, "#v2", 3)) { fclose(f); f = NULL; fprintf(stderr, "[bakedlight] old index (c434-c436 also caught *lightgrey* colour textures): rebuilt\n"); } else rewind(f); }
    if (!f) { bk_index_build(fn); f = fopen(fn, "r"); } if (!f) return;
    char line[300];
    while (fgets(line, sizeof line, f)) { char *q = line; while (*q == ' ' || *q == '\t') q++; if (*q == '#' || *q < ' ') continue;
        char lw[300]; bk_lower(lw, q, sizeof lw); for (char *z = lw; *z; z++) if (*z == '\r' || *z == '\n') *z = 0;
        const char *name = bk_light_name(lw);
        int dup = 0; for (int i = 0; i < bk_nnames; i++) if (!strcmp(bk_names[i], name)) dup = 1; if (dup || !*name) continue;
        char **n = realloc(bk_names, (size_t)(bk_nnames + 1) * sizeof *n); if (!n) break; bk_names = n; bk_names[bk_nnames++] = strdup(name); }
    fclose(f);
    if (!bk_nnames) { static int again; if (!again++) { bk_index_build(fn); bk_loaded = 0; bk_index_load(); return; } }   /* c436: an empty index (c434 looked in the wrong folder) is rebuilt once */
    fprintf(stderr, "[bakedlight] index %s: %d names\n", fn, bk_nnames);
}
/* c462: maps whose missions have no lookup light (no baked sun mask, e.g. lunar03: only an infinite light) lost their hill /
   terrain shadows for good when the terrain light texture was flattened. mw4x\sunshadow_keep.txt lists terrain light textures
   that are kept; a map whose mission still has no lookup light 30 s in is added (from its next load on). */
static char **kp_names; static int kp_n, kp_loaded; static char bk_last[64];   /* c463: this map's light texture was kept: no mission mask */
static void kp_add(const char *nm) { char **n = realloc(kp_names, (size_t)(kp_n + 1) * sizeof *n); if (!n) return; kp_names = n; kp_names[kp_n++] = strdup(nm); }
static int kp_has(const char *nm) { for (int i = 0; i < kp_n; i++) if (!strcmp(kp_names[i], nm)) return 1; return 0; }
/* c463: default entries (scrub02 = modl scrub: the user wants the map's own shadow layer instead of the mission's baked mask) */
static const char *kp_def[] = { "lunar03_light_active", "scrub02_light_active" };
static void kp_load(void) {
    if (kp_loaded) return; kp_loaded = 1; char fnb[600]; const char *fn = gpath("C:\\MW4\\mw4x\\sunshadow_keep.txt", fnb);
    for (unsigned d = 0; d < sizeof kp_def / sizeof *kp_def; d++) kp_add(kp_def[d]);
    FILE *f = fopen(fn, "r"); int v2 = 0;
    if (f) { char line[300]; int first = 1;
        while (fgets(line, sizeof line, f)) { if (first && !strncmp(line, "#v2", 3)) v2 = 1; first = 0; char *q = line; while (*q == ' ' || *q == '\t') q++; if (*q == '#' || *q < ' ') continue;
            char lw[300]; bk_lower(lw, q, sizeof lw); for (char *z = lw; *z; z++) if (*z == '\r' || *z == '\n' || *z == ' ') *z = 0;
            if (*lw && !kp_has(lw)) kp_add(lw); }
        fclose(f); }
    if (!v2) { FILE *o = fopen(fn, "w");   /* new or c462 file: rewritten with the defaults */
        if (o) { fprintf(o, "#v2\n# MW4x64 sun shadows: terrain light textures (the map's own shadow layer) that are NOT flattened. For these maps the\n# mission's baked shadow mask is not used; the map's hill / terrain shadows stay. Maps whose missions have no baked mask\n# are added automatically. One name per line; %s and %s are always used.\n", kp_def[0], kp_def[1]);
            for (int i = 0; i < kp_n; i++) fprintf(o, "%s\n", kp_names[i]); fclose(o); } }
    fprintf(stderr, "[bakedlight] keep list %s: %d names (the map's own shadow layer, no mission mask)\n", fn, kp_n);
}
static void kp_record(const char *nm) {
    kp_load(); if (kp_has(nm)) return; kp_add(nm); char fnb[600]; const char *fn = gpath("C:\\MW4\\mw4x\\sunshadow_keep.txt", fnb);
    FILE *o = fopen(fn, "a"); if (o) { fprintf(o, "%s\n", nm); fclose(o); }
    fprintf(stderr, "[bakedlight] this mission has no baked sun mask (no lookup light): %s added to %s - its terrain shadows stay from the next map load on\n", nm, fn);
}
#include <ctype.h>
#include "terrainlight.inc"   /* c470 */
void host_compost_loaded(uint32_t obj, uint32_t name) {
    if (!obj || !name || name < 0x10000u) return;
    { static double lastt; double now = r_now_ms(); if (now - lastt > 10000.0) { if (tr_ok) tr_clear = 1; tr_ok = 0; tr_pending = 0; bk_gtarget = -1; bk_gcol[0] = -1; } lastt = now; }   /* c512 / c514: per map */   /* c470: a new map's compost textures load in one burst */
    char nm[300]; int k = 0; for (; k < 299; k++) { uint8_t c = R8(name + (uint32_t)k); if (!c) break; nm[k] = (char)c; } nm[k] = 0;
    char lw[300]; bk_lower(lw, nm, sizeof lw); char *b = strrchr(lw, '\\'); b = b ? b + 1 : lw; char *x = strstr(b, ".bid"); if (x) *x = 0;
    const char *light_name = bk_light_name(b);
    bk_index_load(); int hit = 0; for (int i = 0; i < bk_nnames; i++) if (!strcmp(bk_names[i], light_name)) hit = 1;
    if (!hit && strstr(b, "_light_active")) hit = 1;   /* c445: any terrain light texture, listed or not */
    if (!hit) { if (strstr(b, "light") && !strstr(b, "lightgrey")) { static int nl; if (nl < 40) { nl++; fprintf(stderr, "[bakedlight] compost texture %s not in the index (kept)\n", b); } } return; }
    if (!sun_on() || baked_keep()) { fprintf(stderr, "[bakedlight] %s kept (sun shadows off or MW4X64_BAKEDLIGHT=1)\n", b); return; }
    if (!sun_relight && !baked_keep() && strstr(b, "_light_active")) { bk_last[0] = 0; bk_mapkept = 1; bk_objmask = 1;   /* c474: TerrainRelight=0 (default): the map's own light texture stays as it was (old ground shading); the mission mask is for objects only */
        { uint32_t data = R32(obj + 0x30), size = R32(obj + 0x2c), bpp = R32(obj + 0x20);   /* c503: the light texture's shadow depth = darkest 3 %% / brightest 25 %% of its texels */
          if (data && size >= 64 && bpp == 2 && gok(data, size)) { uint16_t *px = (uint16_t *)GP(data); uint32_t n = size / 2; static uint32_t h3[94]; memset(h3, 0, sizeof h3);
            if (sun_hills) tr_bake(b, px, size);   /* c514: hill shadows for listed maps (0201a), before the shadow level is measured */
            for (uint32_t i = 0; i < n; i++) { uint16_t v = px[i]; h3[((v >> 10) & 31) + ((v >> 5) & 31) + (v & 31)]++; }
            uint32_t acc = 0; int lo = 0, hi = 93; for (int v = 0; v < 94; v++) { acc += h3[v]; if (acc >= n / 33) { lo = v; break; } }
            double sl = 0; uint32_t cl = 0; acc = 0; for (int v = 93; v >= 0; v--) { acc += h3[v]; sl += (double)v * h3[v]; cl += h3[v]; if (acc >= n / 4) { hi = v; break; } }
            /* c580: ruin03 - its light texture has overlapping building shadows baked in (nearly black where they overlap); the darkest 3 %%
               were those overlaps (0.04 of lit) and every live shadow came out near black next to the 0.48 ground shadows. When the darkest
               3 %% lie far below the most common shadow level (the mode of the texels darker than 0.8 x lit: < 0.25 x it; ruin03 0.09, the
               other maps 0.41 and up) that mode is the shadow level instead. */
            int dlo = 0, dhi = lo; { int lim = cl ? (int)(0.8 * sl / cl) : 0, mo = -1; uint32_t best = 0;
              for (int v = 1; v + 1 < lim && v < 93; v++) { uint32_t c3 = h3[v - 1] + h3[v] + h3[v + 1]; if (c3 > best) { best = c3; mo = v; } }
              if (mo >= 6 && best >= n / 100 && lo * 4 < mo && strstr(b, "ruin03")) {   /* c588: ruin03 only - lunar03's darkest 3 %% are its mission baked shadows, they set the level */ fprintf(stderr, "[bakedlight] %s: darkest 3 %% (%d) far below the usual shadow level (%d of 93) - overlapping baked shadows; the usual level is used\n", b, lo, mo); lo = mo; dlo = mo - 1; dhi = mo + 1; } }
            float k = cl ? (float)lo / (float)(sl / cl) : -1; if (k > 0) { if (k < 0.25f) k = 0.25f; if (k > 0.95f) k = 0.95f; bk_gdark = k; }
            fprintf(stderr, "[bakedlight] %s: its shadows are %.2f of the lit level (darkest 3 %%: %d, brightest 25 %%: %.1f of 93)\n", b, bk_gdark, lo, cl ? sl / cl : 0.0); (void)hi;
            bk_gtarget = -1; bk_gcol[0] = -1;
            if (sun_bkcol == 2 && k > 0 && cl) {   /* c514 (user: recolour the live shadow to the baked ground texture's level instead): the live shadows
                (every receiver) use the light texture's own shadow colour per channel = mean of its darkest 3 %% / mean of its brightest 25 %% */
                double dr = 0, dg = 0, db = 0, lr = 0, lg = 0, lb = 0; uint32_t dn = 0, ln = 0;
                for (uint32_t i = 0; i < n; i++) { uint16_t v = px[i]; uint32_t r = (v >> 10) & 31, g = (v >> 5) & 31, bb = v & 31, sm = r + g + bb;
                    if (sm >= (uint32_t)dlo && sm <= (uint32_t)dhi) { dr += r; dg += g; db += bb; dn++; } if (sm >= (uint32_t)hi) { lr += r; lg += g; lb += bb; ln++; } }
                if (dn && ln && lr > 0.5 && lg > 0.5 && lb > 0.5) { double q[3] = { dr / dn / (lr / ln), dg / dn / (lg / ln), db / dn / (lb / ln) };
                    for (int c = 0; c < 3; c++) { float f = (float)q[c]; bk_gcol[c] = f < 0.08f ? 0.08f : f > 0.98f ? 0.98f : f; }
                    fprintf(stderr, "[bakedlight] %s: live shadows take its baked shadow colour %.2f %.2f %.2f of the lit colour (sunshadow.ini BakedShadowColour=2)\n", b, bk_gcol[0], bk_gcol[1], bk_gcol[2]); } }
            else if (sun_bkcol == 1 && k > 0 && cl) {   /* c512 (user: the shadow colour and the ground's baked shadow colour should be the same - based on the shadow colour):
                the light texture's shading is recoloured to the live shadow's look: every texel darker than the lit level becomes the lit
                colour (mean of the brightest 25 %%) times a level that runs from 1 (lit) to the live shadow darkness at the texture's
                darkest 3 %% (its baked shadows) - no blue / tinted shadow colour of its own, the same depth as the live shadows. The
                live shadows on the ground use the same level (shp[1]). sunshadow.ini BakedShadowColour=0 = the old c503 matching. */
                float S = sun_missdark && sun_dark_m >= 0 ? sun_dark_m : sun_dark; if (S < 0.05f) S = 0.05f; if (S > 0.98f) S = 0.98f;
                double lr = 0, lg = 0, lb = 0; uint32_t ln = 0, thr = (uint32_t)hi;
                for (uint32_t i = 0; i < n; i++) { uint16_t v = px[i]; uint32_t r = (v >> 10) & 31, g = (v >> 5) & 31, bb = v & 31; if (r + g + bb >= thr) { lr += r; lg += g; lb += bb; ln++; } }
                if (ln) { lr /= ln; lg /= ln; lb /= ln; double lsum = lr + lg + lb; uint32_t changed = 0;
                    if (lsum > 3) for (uint32_t i = 0; i < n; i++) { uint16_t v = px[i]; double r = (v >> 10) & 31, g = (v >> 5) & 31, bb = v & 31, sum = r + g + bb;
                        double vv = sum / lsum; if (vv >= 1.0) continue;
                        double d = (1.0 - vv) / (1.0 - k); if (d > 1) d = 1; if (d < 0) d = 0; double lv = 1.0 - d * (1.0 - S);
                        int nr = (int)(lr * lv + 0.5), ng = (int)(lg * lv + 0.5), nb = (int)(lb * lv + 0.5); if (nr > 31) nr = 31; if (ng > 31) ng = 31; if (nb > 31) nb = 31;
                        uint16_t nv = (uint16_t)((v & 0x8000) | nr << 10 | ng << 5 | nb); if (nv != v) { px[i] = nv; changed++; } }
                    bk_gtarget = S;
                    fprintf(stderr, "[bakedlight] %s: baked ground shading recoloured to the live shadow colour (lit colour %.0f %.0f %.0f of 31, darkest = %.2f of lit, %u of %u texels) - live ground shadows %.2f too (sunshadow.ini BakedShadowColour)\n",
                        b, lr, lg, lb, S, changed, n, S); } }
            else fprintf(stderr, "[bakedlight] ground live shadows use %.2f (sunshadow.ini GroundLiveShadows)\n", bk_gdark); } }
        fprintf(stderr, "[bakedlight] %s kept (old ground shading; mission shadow mask on objects only)\n", b); return; }
    if (sun_relight && strstr(b, "_light_active")) { uint32_t data = R32(obj + 0x30), size = R32(obj + 0x2c), bpp = R32(obj + 0x20);   /* c470 */
        if (data && size && bpp == 2 && gok(data, size) && tr_relight(b, (uint16_t *)GP(data), size)) { bk_last[0] = 0; bk_mapkept = 1; bk_objmask = 0; return; } }
    kp_load(); if (kp_has(b)) { bk_last[0] = 0; bk_mapkept = 1; bk_objmask = 0; fprintf(stderr, "[bakedlight] %s kept (mw4x\\sunshadow_keep.txt: no baked sun mask in its missions)\n", b); return; }   /* c462 */
    uint32_t data = R32(obj + 0x30), size = R32(obj + 0x2c), bpp = R32(obj + 0x20);
    if (!data || !size || bpp != 2) { fprintf(stderr, "[bakedlight] %s: unexpected format (bpp %u size %u)\n", b, bpp, size); return; }
    uint16_t *px = (uint16_t *)GP(data); uint32_t n = size / 2; static uint32_t hist[96];
    memset(hist, 0, sizeof hist); for (uint32_t i = 0; i < n; i++) { uint16_t v = px[i]; hist[((v >> 10) & 31) + ((v >> 5) & 31) + (v & 31)]++; }
    uint32_t acc = 0, lim = n - n / 4; int th = 93; for (int v = 0; v < 94; v++) { acc += hist[v]; if (acc >= lim) { th = v; break; } }
    double r = 0, g = 0, bl = 0; uint32_t c = 0;
    for (uint32_t i = 0; i < n; i++) { uint16_t v = px[i]; if (((v >> 10) & 31) + ((v >> 5) & 31) + (v & 31) >= th) { r += (v >> 10) & 31; g += (v >> 5) & 31; bl += v & 31; c++; } }
    if (!c) return; uint16_t lit = (uint16_t)((uint16_t)(r / c + 0.5) << 10 | (uint16_t)(g / c + 0.5) << 5 | (uint16_t)(bl / c + 0.5));
    for (uint32_t i = 0; i < n; i++) px[i] = lit;
    fprintf(stderr, "[bakedlight] terrain light texture %s flattened to %04x (lit level of %u texels)\n", b, lit, n);
    snprintf(bk_last, sizeof bk_last, "%s", b); bk_mapkept = 0; bk_objmask = 0;   /* c462 */
}
/* lookup light (mission object shadows) */
static uint32_t lk_light; static uint32_t lk_orig;
static void lookup_apply(void) {
    uint32_t p = 0; for (int i = 0; i < sp_nlights; i++) if (R32(sp_lights[i]) == 0x7556ecu) p = sp_lights[i];
    if (lk_light && lk_light != p) { lk_light = 0; sun_dark_m = -1; }
    if (!p) return;
    int want_off = sun_on() && !baked_keep();
    if (!lk_light) { lk_light = p; lk_orig = R32(p + 0xa8);
        /* c448: the mission's shadow strength: its baked shadows light with ShadowIntensity instead of the intensity */
        float in = RF32(p + 8), si; memcpy(&si, &lk_orig, 4); sun_dark_m = -1;
        /* c463: shadows were lighter than the game's own (minerl01, mountn04): 0.4 + 0.5 r kept at least 40 % light. The game lights a
           shadowed spot with ambient + ShadowIntensity x sun instead of ambient + intensity x sun, so the shadow keeps
           (A + si k) / (A + in k) of the light (k = 0.6, a typical sun angle; A = the mission's ambient light, class 0x756f80, else 0.25) */
        float A = -1; for (int i = 0; i < sp_nlights; i++) if (R32(sp_lights[i]) == 0x756f80u) { uint32_t q = sp_lights[i]; float ai = RF32(q + 8), ac = (RF32(q + 0xc) + RF32(q + 0x10) + RF32(q + 0x14)) / 3.0f; if (ai >= 0 && ai < 10 && ac >= 0 && ac < 10) A = ai * ac; }
        float sc = (RF32(p + 0xc) + RF32(p + 0x10) + RF32(p + 0x14)) / 3.0f; if (!(sc > 0.05f && sc < 10)) sc = 1;
        float Au = A >= 0 ? A : 0.25f;
        if (in > 1e-3f && si >= 0 && si < in * 1.01f) { float d = (Au + si * sc * 0.6f) / (Au + in * sc * 0.6f); sun_dark_m = d < 0.2f ? 0.2f : d > 0.85f ? 0.85f : d; }
        fprintf(stderr, "[sunshadow] mission shadow strength: ShadowIntensity %.3f / intensity %.3f, sun colour %.2f, ambient %.3f%s -> darkness %.2f (light kept in shadow; sunshadow.ini MissionDarkness=0 uses Darkness)\n", si, in, sc, Au, A >= 0 ? "" : " (no ambient light found)", sun_dark_m); }
    uint32_t v = want_off ? R32(p + 8) : lk_orig;
    if (R32(p + 0xa8) != v) { W32(p + 0xa8, v); fprintf(stderr, "[bakedlight] mission lookup light %08x: ShadowIntensity %s\n", p, want_off ? "= intensity (baked object shadows off)" : "restored"); }
}
/* the mission's baked mask: file + texture for the static shadow layer */
static void bm_build(uint32_t p) {
    bm_light = p; bm_ok = 0;
    int nx = (int)R32(p + 0x9c), ny = (int)R32(p + 0xa0); float ox = RF32(p + 0x80), oz = RF32(p + 0x88), zx = RF32(p + 0x8c), zz = RF32(p + 0x90);
    uint32_t tiles = R32(p + 0xac); if (nx <= 0 || ny <= 0 || nx > 16 || ny > 16 || !tiles || !(zx > 0) || !(zz > 0)) return;
    /* mission name from MapName ("content\missions\<mission>\<x>_light_lookup_active.raw") */
    char mn[200] = "unknown"; uint32_t sp = R32(p + 0xa4);
    if (sp > 0x10000u) { char t[300]; int k = 0; for (; k < 299; k++) { uint8_t c = R8(sp + (uint32_t)k); if (!c) break; t[k] = (char)c; } t[k] = 0;
        char *e = strrchr(t, '\\'); if (e) { *e = 0; char *f = strrchr(t, '\\'); snprintf(mn, sizeof mn, "%s", f ? f + 1 : t); } }
    int W = nx * 256, H = ny * 256; uint8_t *bits = malloc((size_t)W * H / 8); if (!bits) return;
    for (int iz = 0; iz < ny; iz++) for (int ix = 0; ix < nx; ix++) { uint32_t tp = R32(tiles + 4u * (uint32_t)(iz * nx + ix));
        for (int r = 0; r < 256; r++) for (int c8 = 0; c8 < 32; c8++) bits[(size_t)(iz * 256 + r) * (W / 8) + ix * 32 + c8] = tp ? R8(tp + (uint32_t)(r * 32 + c8)) : 0xff; }
    /* file: write it once, afterwards it is the source (editable) */
    char sdir[600], fn[900]; gpath("C:\\MW4\\mw4x\\sunshadow", sdir); mkdir(sdir, 0755); snprintf(fn, sizeof fn, "%s/%s.shd", sdir, mn);
    FILE *f = fopen(fn, "r");
    if (f) { char line[600]; int row = 0, okh = 0, fnx = 0, fny = 0;
        while (fgets(line, sizeof line, f)) {
            if (line[0] == '#') continue;
            if (!strncmp(line, "grid ", 5)) { okh = sscanf(line + 5, "%d %d", &fnx, &fny) == 2 && fnx == nx && fny == ny; continue; }
            if (!strncmp(line, "origin ", 7) || !strncmp(line, "zone ", 5) || !strncmp(line, "mission ", 8) || !strncmp(line, "sun ", 4)) continue;
            if (!okh || row >= H) continue;
            for (int k = 0; k < W / 8 && line[2 * k] && line[2 * k + 1]; k++) { unsigned v; if (sscanf(line + 2 * k, "%2x", &v) == 1) bits[(size_t)row * (W / 8) + k] = (uint8_t)v; }
            row++; }
        fclose(f); fprintf(stderr, "[sunshadow] mission shadows read from %s (%d rows)\n", fn, row);
    } else if ((f = fopen(fn, "w"))) {
        fprintf(f, "# MW4x64 sun shadows: the mission's baked shadow positions (from its .lights lookup light). 1 bit per texel, 1 = lit.\n# Edit freely; delete to rebuild from the mission.\nmission %s\nsun %.4f %.4f %.4f\norigin %.3f %.3f\nzone %.3f %.3f\ngrid %d %d\n",
            mn, RF32(p + 0x20), RF32(p + 0x30), RF32(p + 0x40), ox, oz, zx, zz, nx, ny);
        for (int r = 0; r < H; r++) { for (int k = 0; k < W / 8; k++) fprintf(f, "%02x", bits[(size_t)r * (W / 8) + k]); fputc('\n', f); }
        fclose(f); fprintf(stderr, "[sunshadow] mission shadows saved to %s (%dx%d)\n", fn, W, H); }
    /* texture (RGBA8 grey: 255 lit, 0 shadow); the shader filters it */
    uint8_t *rgba = malloc((size_t)W * H * 4);
    if (rgba) { for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { uint8_t v = (bits[(size_t)y * (W / 8) + (x >> 3)] & (0x80 >> (x & 7))) ? 255 : 0; uint8_t *q = rgba + ((size_t)y * W + x) * 4; q[0] = q[1] = q[2] = v; q[3] = 255; }
        if (!bm_tex) bm_tex = r_tex_new();
        if (bm_tex) { r_tex_upload(bm_tex, RF_RGBA8, W, H, rgba, W * 4); r_sun_baked(bm_tex); bm_ok = 1; }
        free(rgba); }
    free(bits);
    /* world (x, z) -> uv: a = nx*zx - x - ox, b = ny*zz - z - oz (0x496050); u = a / (nx*zx), v = b / (ny*zz) */
    float Wm = nx * zx, Hm = ny * zz;
    bm_T[0][0] = -1 / Wm; bm_T[0][1] = 0; bm_T[0][2] = 0; bm_T[0][3] = (Wm - ox) / Wm;
    bm_T[1][0] = 0; bm_T[1][1] = 0; bm_T[1][2] = -1 / Hm; bm_T[1][3] = (Hm - oz) / Hm;
    if (strcmp(sp_mission, mn)) { snprintf(sp_mission, sizeof sp_mission, "%s", mn); ini_last = 0; }   /* re-read sunshadow.ini for the mission section */
    fprintf(stderr, "[sunshadow] mission %s: baked shadow layer %dx%d texels, origin %.1f %.1f, zone %.1f x %.1f\n", mn, W, H, ox, oz, zx, zz);
}
static void baked_reupload(void) { }
/* c453: the game culls elements against the camera's 6 frustum planes (camera +0x1ac: normal, d; outside when n.p - d >= radius;
   sphere test 0x52ca60, box test 0x52cb00), so a mech or building just off screen was never drawn and cast no shadow (half a
   Cauldron-Born). The 4 side planes are moved out by CullMargin (d += margin) for the culling; near / far (the pair with opposite
   normals) stay, so nothing behind the eye reaches the clipper unclipped. Planes are re-moved whenever the game rebuilds them. */
#define CULL_N 8
static uint32_t cull_cam[CULL_N]; static float cull_w[CULL_N][6];
void host_cull_cam(uint32_t cam) {
    if (!cam || !gok(cam + 0x1ac, 96)) return;
    float M = sun_on() ? sun_cullm : 0.0f;
    int s = -1; for (int k = 0; k < CULL_N; k++) if (cull_cam[k] == cam) { s = k; break; }
    float P[6][4]; for (int k = 0; k < 6; k++) for (int j = 0; j < 4; j++) P[k][j] = RF32(cam + 0x1ac + 16 * k + 4 * j);
    if (s >= 0) { int same = 1; for (int k = 0; k < 6; k++) if (P[k][3] != cull_w[s][k]) same = 0; if (same) return; }   /* already moved */
    if (M <= 0) return;
    /* c463: c462's most-opposite-pair rule gave the zoom window's camera a margin too: objects outside the zoom window were drawn
       over the screen around it. Back to c453: a narrow camera (zoom window, more than one opposite pair) gets no margin. */
    int nf[6] = {0}; for (int a = 0; a < 6; a++) { float la = P[a][0] * P[a][0] + P[a][1] * P[a][1] + P[a][2] * P[a][2]; if (!(la > 0.9f && la < 1.1f)) return;
        for (int b = a + 1; b < 6; b++) if (P[a][0] * P[b][0] + P[a][1] * P[b][1] + P[a][2] * P[b][2] < -0.98f) { nf[a] = nf[b] = 1; } }
    int nn = 0; for (int k = 0; k < 6; k++) nn += nf[k]; if (nn != 2) { static int nl; if (nl < 3) { nl++; fprintf(stderr, "[cull] camera %08x: near / far planes not found (%d), no margin\n", cam, nn); } return; }
    if (s < 0) { static int rr; s = rr++ % CULL_N; cull_cam[s] = cam; }
    for (int k = 0; k < 6; k++) { float d = P[k][3] + (nf[k] ? 0.0f : M); WF32(cam + 0x1ac + 16 * k + 12, d); cull_w[s][k] = d; }
    { static int nl; if (nl < 4) { nl++; fprintf(stderr, "[cull] camera %08x: side planes moved out %.0f m (sunshadow.ini CullMargin)\n", cam, M); } }
}
/* c449: point lights (MLRPointLight, vtable 0x756e50: colour +0xc, intensity +0x8, light-to-world translation +0x24/+0x34/+0x44,
   full light inside +0x80, none beyond +0x84 (0x4e6ad0)). The lighting entry guards (0x4e6ad0 per vertex, 0x4e6c20 per shape)
   mark the lights the game lit something with this frame: weapon fire / explosion / lamp light. */
#define PLU_N 64
static uint32_t plu_p[PLU_N], plu_f[PLU_N], plu_frame = 1, plu_last;
void host_mlr_plight(uint32_t self) {
    if (self == plu_last) return; plu_last = self;
    int o = 0; for (int k = 0; k < PLU_N; k++) { if (plu_p[k] == self) { plu_f[k] = plu_frame; return; } if (plu_f[k] < plu_f[o]) o = k; }
    plu_p[o] = self; plu_f[o] = plu_frame;
}
static void point_lights(const float *ctr) {
    float d[PL_FLOATS]; memset(d, 0, sizeof d);
    typedef struct { float p[3], c[3], in, out, score; int lm; } PL; PL l[PLU_N]; int n = 0;
    for (int k = 0; k < PLU_N && sun_pl; k++) { uint32_t p = plu_p[k]; if (!p || plu_frame - plu_f[k] > 1 || !gok(p, 0x90) || R32(p) != 0x756e50u) continue;
        PL e; e.lm = R32(p + 0x8c) != 0;   /* c473: every point light is kept bright in shade (jump jet lights have no light map); c451's light-map rule now only decides the point shadow */
 e.p[0] = RF32(p + 0x24); e.p[1] = RF32(p + 0x34); e.p[2] = RF32(p + 0x44); float in = RF32(p + 8);
        for (int j = 0; j < 3; j++) e.c[j] = RF32(p + 0xc + 4 * j) * in;
        e.in = RF32(p + 0x80); e.out = RF32(p + 0x84);
        int ok = 1; for (int j = 0; j < 3; j++) if (!(fabsf(e.p[j]) < 1e6f) || !(e.c[j] >= 0 && e.c[j] < 1000)) ok = 0;
        if (!ok || !(e.out > 0.1f && e.out < 3000) || !(e.in >= 0 && e.in <= e.out)) continue;
        float dx = e.p[0] - ctr[0], dy = e.p[1] - ctr[1], dz = e.p[2] - ctr[2], dist = sqrtf(dx * dx + dy * dy + dz * dz);
        if (dist > sun_range + e.out) continue;
        float lum = e.c[0] + e.c[1] + e.c[2]; if (lum < 0.01f) continue;
        e.score = lum * (dist < e.out ? 1.0f : e.out / dist);
        static uint32_t seen[32]; int known = 0; for (int j = 0; j < 32; j++) if (seen[j] == p) known = 1;
        if (!known) { static int nl, wi; if (nl < 30) { nl++; fprintf(stderr, "[pointlight] %08x (light map %08x) at (%.1f %.1f %.1f), %.1f m from you, colour (%.2f %.2f %.2f), full to %.1f m, none beyond %.1f m\n", p, R32(p + 0x8c), e.p[0], e.p[1], e.p[2], dist, e.c[0], e.c[1], e.c[2], e.in, e.out); } seen[wi++ & 31] = p; }
        l[n++] = e; }
    for (int i = 1; i < n; i++) for (int j = i; j > 0 && l[j].score > l[j - 1].score; j--) { PL t = l[j]; l[j] = l[j - 1]; l[j - 1] = t; }
    int nh = tw_lights(d, 3);   /* c511: tower host lights in slots 7, 6, 5 */ d[3] = (float)nh;
    if (bk_gcol[0] > 0) { d[200] = bk_gcol[0]; d[201] = bk_gcol[1]; d[202] = bk_gcol[2]; d[203] = 1; }   /* c514 gsc */
    fx_params(d + 204);   /* c601 metal reflections */
    rn_params(d + 216);   /* c613 enhanced rain: wetness, time, strength (rnp / rnq) */
    { for (int j = 0; j < 3; j++) for (int k = 0; k < 4; k++) d[224 + 4 * j + k] = sun_T[j][k];   /* c618: world -> near shadow map (u, v, depth): mech parts sample it a little off their surface (no self-shadow acne) */
      d[236] = fx_on() ? 1.0f : 0.0f; d[237] = 2.0f * sun_range / (float)sun_size; }
    if (n > 8 - nh) n = 8 - nh;
    int shadow = n > 0 && sun_plshadow && cst_ni > 0 && l[0].lm;
    d[0] = (float)n; d[1] = shadow ? 1.0f : 0.0f; d[2] = 1.0f / (float)sun_plsize; d[4] = sp_main.c2w[3]; d[5] = sp_main.c2w[7]; d[6] = sp_main.c2w[11];
    for (int k = 0; k < n; k++) { d[8 + 4 * k] = l[k].p[0]; d[9 + 4 * k] = l[k].p[1]; d[10 + 4 * k] = l[k].p[2]; d[11 + 4 * k] = l[k].out;
        d[40 + 4 * k] = l[k].c[0]; d[41 + 4 * k] = l[k].c[1]; d[42 + 4 * k] = l[k].c[2]; d[43 + 4 * k] = l[k].in; }
    if (shadow) {   /* 6 faces, 90 degrees each, near PointShadowNear, far = the light's reach */
        static const float F[6][3] = { {1,0,0}, {-1,0,0}, {0,1,0}, {0,-1,0}, {0,0,1}, {0,0,-1} };
        const float *lp = l[0].p; float nn = sun_plnear, ff = l[0].out > nn * 2 ? l[0].out : nn * 2, A = ff / (ff - nn), B = -nn * ff / (ff - nn);
        for (int fc = 0; fc < 6; fc++) { const float *fw = F[fc]; float up[3] = { 0, 1, 0 }; if (fabsf(fw[1]) > 0.5f) { up[1] = 0; up[2] = 1; }
            float r[3] = { up[1] * fw[2] - up[2] * fw[1], up[2] * fw[0] - up[0] * fw[2], up[0] * fw[1] - up[1] * fw[0] };
            float u[3] = { fw[1] * r[2] - fw[2] * r[1], fw[2] * r[0] - fw[0] * r[2], fw[0] * r[1] - fw[1] * r[0] };
            float *M = d + 72 + 16 * fc; float tr = -(lp[0] * r[0] + lp[1] * r[1] + lp[2] * r[2]), tu = -(lp[0] * u[0] + lp[1] * u[1] + lp[2] * u[2]), tf = -(lp[0] * fw[0] + lp[1] * fw[1] + lp[2] * fw[2]);
            for (int i = 0; i < 3; i++) { M[i * 4 + 0] = r[i]; M[i * 4 + 1] = u[i]; M[i * 4 + 2] = A * fw[i]; M[i * 4 + 3] = fw[i]; }
            M[12] = tr; M[13] = tu; M[14] = A * tf + B; M[15] = tf; }
        r_point_shadow(cst_v, cst_nv, cst_i, cst_ni, d + 72, sun_plsize); }
    r_point_lights(d);
    { static int nl; if (n && nl < 10) { static uint32_t lf; if (plu_frame - lf > 600) { lf = plu_frame; nl++; fprintf(stderr, "[pointlight] %d point light(s) near you, strongest at (%.1f %.1f %.1f), shadow %s\n", n, l[0].p[0], l[0].p[1], l[0].p[2], shadow ? "on" : "off"); } } }
}
static void shadow_frame_end(uint32_t f) {
    lmd_frame++;   /* c467 */
    { static uint32_t lf; static int nl; if (st_lmd_skip && nl < 8 && f - lf > 1800) { lf = f; nl++; fprintf(stderr, "[lightmap] repeated additive light-map draws skipped: %u of %u (weapon / explosion light stacking on damaged mechs)\n", st_lmd_skip, st_lmd_all); } }
    if (++sp_cand_run >= 2) { int o = 1 - sp_main_cand; sp_cand_run = 0;   /* c447: compared over 60 scenes (the two cameras can be in different scenes) */
        if (sp_cand_n[o] > sp_cand_n[sp_main_cand] * 3 / 2 + 1000) { sp_main_cand = o;
            static int nl; if (nl < 20) { nl++; fprintf(stderr, "[sunshadow] main camera is now the one from %s (%llu vs %llu verts in 2 scenes)\n", o ? "00528948" : "005288d6", (unsigned long long)sp_cand_n[o], (unsigned long long)sp_cand_n[1 - o]); } }
        sp_cand_n[0] = sp_cand_n[1] = 0; }
    if (r_take_shade_toggle()) { sun_cfg(); sun_enabled_v = !sun_enabled_v; if (!sun_enabled_v) sun_T_ok = 0; baked_reupload();
        if (!sun_enabled_v) r_sun_baked(0); else if (bm_ok) r_sun_baked(bm_tex);
        fprintf(stderr, "[sunshadow] Ctrl+F12: %s\n", sun_enabled_v ? "sun shadows ON (game shadows off)" : "game's own shading (sun shadows off)"); }
    static uint32_t fr_with; if (sp_frame_starts) fr_with++;
    if (sp_frame_starts && (fr_with % 600 == 1 || !sp_have_sun)) sp_find_sun();
    if (sp_frame_starts && (fr_with % 120 == 7)) {   /* c437: live editing */
        ini_poll();
        if (sp_mission[0] && bm_light) { static time_t lt; static char lm[200]; char sd[600], fn[900]; struct stat st;
            gpath("C:\\MW4\\mw4x\\sunshadow", sd); snprintf(fn, sizeof fn, "%s/%s.shd", sd, sp_mission);
            if (!stat(fn, &st)) { if (strcmp(lm, sp_mission)) { snprintf(lm, sizeof lm, "%s", sp_mission); lt = st.st_mtime; }
                else if (st.st_mtime != lt) { lt = st.st_mtime; fprintf(stderr, "[sunshadow] %s saved: reloading\n", fn); bm_light = 0; } } } }
    if (tr_clear) { tr_clear = 0; if (!tr_pending && !bm_light) { bm_ok = 0; r_sun_baked(0); } }   /* c470: previous map's hill layer */
    if (sp_frame_starts) { tr_fit_poll(); tr_install(); }   /* c470; c471 worker result */
    if (sp_frame_starts && (fr_with % 60 == 1)) { lookup_apply();   /* c434 */
        uint32_t lp = 0; for (int i = 0; i < sp_nlights; i++) if (R32(sp_lights[i]) == 0x7556ecu) lp = sp_lights[i];
        if (lp && lp != bm_light) cast_reset();   /* c435: new mission */
        if (lp && lp != bm_light && bk_mapkept && tr_ok) { bm_light = lp; tr_fit_mask(lp); }   /* c471 */   /* c470: the relit map's hill shadow layer stays */
        else if (lp && lp != bm_light && bk_mapkept && bk_objmask && sun_on()) bm_build(lp);   /* c474: objects only (ground draws skip the layer) */
        else if (lp && lp != bm_light && bk_mapkept) { bm_light = lp; bm_ok = 0; r_sun_baked(0); fprintf(stderr, "[sunshadow] map's own shadow layer kept (mw4x\\sunshadow_keep.txt): mission baked mask not used\n"); }   /* c463 */
        else if (lp && lp != bm_light && sun_on()) bm_build(lp); else if (!lp && bm_light && !tr_ok) { bm_light = 0; bm_ok = 0; r_sun_baked(0); }
        { static int nolk; static char nolk_for[64];   /* c462: flattened terrain light texture but no lookup light after 30 s */
          if (strcmp(nolk_for, bk_last)) { snprintf(nolk_for, sizeof nolk_for, "%s", bk_last); nolk = 0; }
          if (lp) nolk = 0; else if (bk_last[0] && sp_have_sun && ++nolk == 30) kp_record(bk_last); } }
    if (sun_on() && sp_frame_starts && sp_main_ok && sp_have_sun) {
        float ctr[3] = { sp_main.c2w[3], sp_main.c2w[7], sp_main.c2w[11] };
        sp_eye[0] = ctr[0]; sp_eye[1] = ctr[1]; sp_eye[2] = ctr[2];
        /* c455: the shadow area is centred on the player's mech (world position [mech+0xd8] +0x8c/+0x9c/+0xac), not on the camera:
           switching views (cockpit / external / back view) moved the centre by the camera offset and the shadows visibly changed */
        { extern uint32_t host_player_mech; uint32_t m = host_player_mech, o = m ? R32(m + 0xd8) : 0;
          if (o >= 0x10000u) { float px = RF32(o + 0x8c), py = RF32(o + 0x9c), pz = RF32(o + 0xac), dx = px - ctr[0], dy = py - ctr[1], dz = pz - ctr[2];
              if (isfinite(px) && isfinite(py) && isfinite(pz) && dx * dx + dy * dy + dz * dz < 400.0f * 400.0f) { ctr[0] = px; ctr[1] = py; ctr[2] = pz; } } }
        sun_build(ctr); { int before = cst_ni; cast_collect(ctr); int mesh_tris = (cst_ni - before) / 3;
            static int had_mesh, low_run; if (mesh_tris >= 1000) had_mesh = 1; low_run = mesh_tris < 100 ? low_run + 1 : 0;
            int fb = !screencast() && !had_mesh && low_run >= 60; if (fb != mesh_fallback) {   /* c457: screen casters only if the mesh casters never worked and stay empty 60 frames (no one-frame stray shadows on view switches) */
 mesh_fallback = fb; fprintf(stderr, "[sunshadow] %s\n", fb ? "mesh casters give almost nothing: using the screen casters meanwhile" : "mesh casters in use"); } } ci_frame++;   /* c435: whole-mesh casters */
        ac_sort();   /* c463 */
        r_sun_shadow(cst_v, cst_nv, cst_i, cst_ni, sun_vp, sun_size, 0);
        if (acb_n) r_sun_shadow_alpha(acv, acv_n, aci, aci_n, acb, acb_n, sun_vp, 0);
        if (sunF_ok) { r_sun_shadow(cst_v, cst_nv, cst_i, cst_ni, sunF_vp, sun_size, 1); if (acb_n) r_sun_shadow_alpha(acv, acv_n, aci, aci_n, acb, acb_n, sunF_vp, 1); }   /* c443: far cascade, same casters */
        { static int nl; static uint32_t lf; if (acb_n && nl < 8 && fr_with - lf > 1200) { lf = fr_with; nl++; fprintf(stderr, "[sunshadow] alpha casters (trees through their leaf texture): %u shapes from the model data (%u tris), %u from screen captures (%u tris), %d textures, %u draws captured, %d primitive states known\n", st_mlrtree, st_mlrtree_tris, st_ac_inst, st_ac_tris, acb_n, st_ac_capt, tl_cnt); } st_ac_capt = 0; }
        point_lights(ctr);   /* c449 */
        sun_T_ok = 1; sun_T_gen++;
        static int nl; if (nl < 12 && fr_with % 1200 == 2) { nl++; fprintf(stderr, "[sunshadow] frame %u: casters %u instances (%d kept; rejected room %u big %u badtri %u at-camera/fast %u, new this frame %u) %u screen draws / %d verts / %d tris, receivers %u draws (%u blended, last blend %x), blob shadows hidden %u, sun (%.3f %.3f %.3f), centre (%.1f %.1f %.1f)\n",
            f, st_inst, ci_n, st_rej[0], st_rej[1], st_rej[2], st_rej[3], st_young, st_cast_draws, cst_nv, cst_ni / 3, st_recv_draws, st_recv_blend, st_recv_bl, st_blob, sp_sun[0], sp_sun[1], sp_sun[2], ctr[0], ctr[1], ctr[2]); }
        static int nl2; if (nl2 < nl) { nl2 = nl; char b[400]; int o = 0; for (int k = 0; k < 8 && st_bl[k][0]; k++) o += snprintf(b + o, sizeof b - o, " %x/%x%s:%u", ((st_bl[k][0] - 1) >> 9) & 0xff, ((st_bl[k][0] - 1) >> 1) & 0xff, ((st_bl[k][0] - 1) & 1) ? "z" : "", st_bl[k][1]); fprintf(stderr, "[sunshadow]   blended scene draws (src/dst, z = depth write): %s  (effects shaded: %d)\n", o ? b : " none", sun_shadefx);  fprintf(stderr, "[sunshadow]   flat decals shaded %u, cockpit draws shaded %u (sunshadow.ini FlatDecalsShaded / CockpitShade)\n", st_flatdecal, st_cpshade); }
    }
    { static int idle; if (sp_frame_starts) idle = 0; else if (++idle > 30) sun_T_ok = 0; }   /* menus / no scene for a while: nothing receives (a frame can have more than one screen scene) */
    if (!sp_frame_starts) return;   /* casters stay for the scene that has the StartDraws */
    cst_nv = cst_ni = 0; st_cast_draws = st_recv_draws = st_recv_blend = 0; st_flatdecal = st_cpshade = 0; memset(st_bl, 0, sizeof st_bl); st_blob = 0; memset(st_rej, 0, sizeof st_rej);
    if (sp_enabled() && sp_frame_starts) { static int n; if (n < 6 && fr_with % 1200 == 1) { n++;
        fprintf(stderr, "[shadowprobe] frame %u: %u StartDraws, %d lights, sun %s (%.3f %.3f %.3f) colour (%.2f %.2f %.2f)\n",
            f, sp_frame_starts, sp_nlights, sp_have_sun ? "found" : "none", sp_sun[0], sp_sun[1], sp_sun[2], sp_sun_col[0], sp_sun_col[1], sp_sun_col[2]); } }
    sp_frame_starts = 0; plu_frame++; plu_last = 0;
}
