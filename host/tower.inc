/* c511: air control tower night light (user: brighter roof lamps, a visible rotating beam, light cast on the surroundings).
   Tower pieces (props buildings\air_control_tower, c476 / c500 notes):
     light.erf  = 4 roof-corner lamps, one 32-vertex mesh (crossed 1 m quads, centres (+-7.4, 20.65, -6.57 / 7.69), root joint)
                  drawn by the game as tiny additive "RunningLight" sprites in the sorted pass;
     radar01.erf = the rotating light on joint_actradar01: a 1 m lamp quad at the joint + a 10-vertex beam volume 38.4 m long
                  along local +Z (15.8 m square at the end), animated by ACTLight_Rotate.
   The shapes are recognised from their mesh data when MLRClipper::DrawShape hands them over (host_mlr_drawshape: cached
   per shape pointer), and their instances (shape + world matrix) come from the caster cache. Per frame the host then
     - draws a soft glow sprite at each roof lamp (red, steady; additive, depth tested a little toward the camera),
     - draws the rotating beam as a soft additive light shaft from the lamp along the joint's +Z (longer than the model's
       38 m volume, fading out) plus a flare when it points at the camera,
     - adds lights to the scene shader (render_d3d11.c host lights): a red point light around the roof and a white spot
       light along the beam, so the ground / buildings around the tower are lit.
   Strength follows the scene: full when the game's fog colour is dark (night), about a fifth in daylight (lamps half).
   sunshadow.ini TowerLight=0 = off (live). Logged: "[tower] ...". */
typedef struct { uint32_t shape; int cls; float c[4][3]; float apex[3], len, half; } TwShape;   /* cls 1 lamps, 2 beam, 3 neither */
static TwShape tw_sh[256];   /* tw_on: shadow.inc (sunshadow.ini TowerLight) */
static int tw_class(uint32_t shape) {
    uint32_t h = (shape >> 4) & 255; for (int k = 0; k < 256; k++) { TwShape *t = &tw_sh[(h + k) & 255];
        if (t->shape == shape) return t->cls;
        if (!t->shape) { t->shape = shape; t->cls = 3;
            uint32_t prims = R32(shape + 0x14); int np = R8(shape + 0x1c);
            if (np > 0 && np <= 16 && gok(prims, (uint32_t)np * 4u))
                for (int pi = 0; pi < np && t->cls == 3; pi++) { uint32_t p = R32(prims + 4u * (uint32_t)pi); if (!gok(p, 0x70)) continue; uint32_t vt = R32(p);
                    if (vt < 0x740000u || vt >= 0x780000u) continue;
                    uint32_t cp = R32(p + 0x14); int nc = (int)R32(p + 0x18);
                    if (nc >= 4 && nc <= 64 && nc != 32 && nc != 10 && gok(cp, (uint32_t)nc * 12u)) {   /* c522: log long thin small meshes (light beam candidates) */
                        static int nd; float a0[3] = { 1e30f, 1e30f, 1e30f }, a1[3] = { -1e30f, -1e30f, -1e30f }; const float *W = (const float *)GP(cp);
                        for (int i = 0; i < nc; i++) for (int a = 0; a < 3; a++) { float x = W[3 * i + a]; if (x < a0[a]) a0[a] = x; if (x > a1[a]) a1[a] = x; }
                        float ex[3] = { a1[0] - a0[0], a1[1] - a0[1], a1[2] - a0[2] }; float mxe = fmaxf(ex[0], fmaxf(ex[1], ex[2]));
                        if (nd < 12 && mxe > 25.0f && mxe < 300.0f) { nd++; fprintf(stderr, "[tower] beam candidate? shape %08x prim %d: %d coords, x %.1f..%.1f y %.1f..%.1f z %.1f..%.1f\n", shape, pi, nc, a0[0], a1[0], a0[1], a1[1], a0[2], a1[2]); } }
                    if ((nc != 32 && nc != 10) || !gok(cp, (uint32_t)nc * 12u)) continue;
                    float V[32][3]; memcpy(V, GP(cp), (size_t)nc * 12); float mn[3] = { 1e30f, 1e30f, 1e30f }, mx[3] = { -1e30f, -1e30f, -1e30f };
                    for (int i = 0; i < nc; i++) for (int a = 0; a < 3; a++) { if (!(fabsf(V[i][a]) < 1e4f)) { mn[0] = 1e30f; break; } if (V[i][a] < mn[a]) mn[a] = V[i][a]; if (V[i][a] > mx[a]) mx[a] = V[i][a]; }
                    if (nc == 32 && mn[1] > 19.8f && mx[1] < 21.5f && mn[0] > -8.6f && mx[0] < 8.6f && mn[2] > -7.6f && mx[2] < 8.7f && mx[0] - mn[0] > 14.0f && mx[2] - mn[2] > 13.0f) {
                        int ok = 1; for (int g = 0; g < 4; g++) { float s[3] = { 0, 0, 0 }, gm[3] = { 1e30f, 1e30f, 1e30f }, gx[3] = { -1e30f, -1e30f, -1e30f };
                            for (int i = 0; i < 8; i++) for (int a = 0; a < 3; a++) { float x = V[8 * g + i][a]; s[a] += x; if (x < gm[a]) gm[a] = x; if (x > gx[a]) gx[a] = x; }
                            for (int a = 0; a < 3; a++) { t->c[g][a] = s[a] / 8.0f; if (gx[a] - gm[a] > 1.6f) ok = 0; } }
                        if (ok) t->cls = 1; }
                    else if (nc == 10 && mn[2] > -0.6f && mn[2] < 0.6f && mx[2] > 36.0f && mx[2] < 41.0f) {
                        float s[3] = { 0, 0, 0 }; int k2 = 0; for (int i = 0; i < nc; i++) if (V[i][2] < 1.0f) { for (int a = 0; a < 3; a++) s[a] += V[i][a]; k2++; }
                        if (k2) { for (int a = 0; a < 3; a++) t->apex[a] = s[a] / k2; t->len = mx[2]; t->half = 0.25f * ((mx[0] - mn[0]) + (mx[1] - mn[1])); t->cls = 2; } } }
            if (t->cls != 3) { static int nl; if (nl < 8) { nl++; if (t->cls == 1) fprintf(stderr, "[tower] roof lamps recognised (shape %08x): (%.2f %.2f %.2f) (%.2f %.2f %.2f) (%.2f %.2f %.2f) (%.2f %.2f %.2f)\n", shape,
                t->c[0][0], t->c[0][1], t->c[0][2], t->c[1][0], t->c[1][1], t->c[1][2], t->c[2][0], t->c[2][1], t->c[2][2], t->c[3][0], t->c[3][1], t->c[3][2]);
                else fprintf(stderr, "[tower] rotating light recognised (shape %08x): lamp at (%.2f %.2f %.2f), beam %.1f m, %.1f m wide at the end\n", shape, t->apex[0], t->apex[1], t->apex[2], t->len, 2 * t->half); } }
            return t->cls; } }
    return 3; }
static TwShape *tw_get(uint32_t shape) { uint32_t h = (shape >> 4) & 255; for (int k = 0; k < 256; k++) { TwShape *t = &tw_sh[(h + k) & 255]; if (t->shape == shape) return t; if (!t->shape) return NULL; } return NULL; }
static void tw_reset(void) { memset(tw_sh, 0, sizeof tw_sh); }
static void m34_pt(const float *M, const float *p, float *o) { for (int k = 0; k < 3; k++) o[k] = M[k * 4] * p[0] + M[k * 4 + 1] * p[1] + M[k * 4 + 2] * p[2] + M[k * 4 + 3]; }
static void m34_dir(const float *M, const float *p, float *o) { for (int k = 0; k < 3; k++) o[k] = M[k * 4] * p[0] + M[k * 4 + 1] * p[1] + M[k * 4 + 2] * p[2]; }
/* this frame's tower lamps (world) and beams (world apex, direction, length) from the caster cache */
typedef struct { float p[3]; } TwLamp; typedef struct { float a[3], d[3], len, half; } TwBeam;
static TwLamp tw_lamp[32]; static TwBeam tw_beam[8]; static int tw_nl, tw_nb; static uint32_t tw_frame = 0xffffffffu;
static void tw_gather(void) {
    if (tw_frame == ci_frame) return; tw_frame = ci_frame; tw_nl = tw_nb = 0; if (!tw_on || !sp_main_ok) return;
    const float *cam = sp_main.c2w;
    for (int i = 0; i < ci_n; i++) { CastInst *e = &ci[i]; if (!e->tower || e->tower == 3) continue;
        uint32_t age = ci_frame - e->seen; if (age > (e->tower == 2 ? 3u : 108000u)) continue;   /* lamps: cached (static), beam: drawn now */
        float dx = e->m[3] - cam[3], dz = e->m[11] - cam[11]; if (dx * dx + dz * dz > 1500.0f * 1500.0f) continue;
        TwShape *t = tw_get(e->shape); if (!t) continue;
        if (e->tower == 1) for (int g = 0; g < 4 && tw_nl < 32; g++) m34_pt(e->m, t->c[g], tw_lamp[tw_nl++].p);
        else if (tw_nb < 8) { TwBeam *b = &tw_beam[tw_nb++]; static const float zf[3] = { 0, 0, 1 }; m34_pt(e->m, t->apex, b->a); m34_dir(e->m, zf, b->d);
            float l = sqrtf(b->d[0] * b->d[0] + b->d[1] * b->d[1] + b->d[2] * b->d[2]); if (l < 1e-6f) { tw_nb--; continue; } for (int k = 0; k < 3; k++) b->d[k] /= l;
            b->len = t->len * l; b->half = t->half * l; } }
    { static int nl; static uint32_t lf; if ((tw_nl || tw_nb) && nl < 6 && ci_frame - lf > 3000) { lf = ci_frame; nl++; fprintf(stderr, "[tower] %d roof lamp(s), %d rotating light(s) near you%s\n", tw_nl, tw_nb,
        tw_nb ? "" : " (rotating light not drawn this frame)"); } }
}
/* how dark the scene is: from the game's fog colour (render state 34; night missions use a dark fog) - 1 = night, ~0.2 = day */
static float tw_night(void) { uint32_t c = rstate[34]; float l = (float)(((c >> 16) & 255) * 0.3 + ((c >> 8) & 255) * 0.59 + (c & 255) * 0.11);
    float k = (110.0f - l) / 70.0f; return k < 0.2f ? 0.2f : k > 1.0f ? 1.0f : k; }
/* scene host lights for the shader: slots 7, 6, ... of the point light buffer; returns how many */
static int tw_lights(float *d, int maxn) {
    tw_gather(); int n = 0; if (!tw_on) return 0; float kn = tw_night();
    /* one red light per tower roof (mean of its 4 lamps) */
    for (int g = 0; g + 3 < tw_nl && n < maxn; g += 4) { float c[3] = { 0, 0, 0 }; for (int k = 0; k < 4; k++) for (int a = 0; a < 3; a++) c[a] += tw_lamp[g + k].p[a] * 0.25f;
        int j = 7 - n; d[8 + 4 * j] = c[0]; d[9 + 4 * j] = c[1] + 1.0f; d[10 + 4 * j] = c[2]; d[11 + 4 * j] = 45.0f;
        d[40 + 4 * j] = 0.55f * kn; d[41 + 4 * j] = 0.10f * kn; d[42 + 4 * j] = 0.07f * kn; d[43 + 4 * j] = 6.0f; d[168 + 4 * j + 3] = 0; n++; }
    for (int b = 0; b < tw_nb && n < maxn; b++) { const TwBeam *B = &tw_beam[b]; int j = 7 - n;
        d[8 + 4 * j] = B->a[0]; d[9 + 4 * j] = B->a[1]; d[10 + 4 * j] = B->a[2]; d[11 + 4 * j] = 220.0f;
        d[40 + 4 * j] = 1.6f * kn; d[41 + 4 * j] = 1.5f * kn; d[42 + 4 * j] = 1.3f * kn; d[43 + 4 * j] = 40.0f;
        float cs = cosf(atanf(B->half / (B->len > 1 ? B->len : 1)) * 1.15f);
        d[168 + 4 * j] = B->d[0]; d[169 + 4 * j] = B->d[1]; d[170 + 4 * j] = B->d[2]; d[171 + 4 * j] = cs; n++; }
    return n; }
/* glow textures: 0 = round lamp glow (white core, red halo), 1 = beam shaft (soft across, fading along u) */
static uint32_t tw_tex[3]; static int tw_tex_done;   /* 2 = white flare */
static void tw_make_tex(void) {
    if (tw_tex_done) return; tw_tex_done = 1; enum { N = 128 }; static uint8_t px[N * N * 4];
    for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) { float fx = (x + 0.5f) / N * 2 - 1, fy = (y + 0.5f) / N * 2 - 1, r2 = fx * fx + fy * fy;
        float core = expf(-r2 * 60.0f), halo = expf(-r2 * 7.0f) * (r2 < 1 ? 1 - r2 : 0); uint8_t *q = px + 4 * (y * N + x);
        float R = core + halo * 1.0f, G = core + halo * 0.16f, B = core + halo * 0.10f;
        q[0] = (uint8_t)(255 * (R > 1 ? 1 : R)); q[1] = (uint8_t)(255 * (G > 1 ? 1 : G)); q[2] = (uint8_t)(255 * (B > 1 ? 1 : B)); q[3] = 255; }
    tw_tex[0] = r_tex_new(); if (tw_tex[0]) r_tex_upload(tw_tex[0], RF_RGBA8, N, N, px, N * 4);
    for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) { float u = (x + 0.5f) / N, v = (y + 0.5f) / N * 2 - 1;
        float across = expf(-v * v * 5.0f) * (1 - v * v), along = (1 - u) * (1 - u) * (0.35f + 0.65f * expf(-u * 6.0f)) + 0.0f;
        float I = across * along; uint8_t *q = px + 4 * (y * N + x); q[0] = (uint8_t)(255 * I); q[1] = (uint8_t)(255 * I * 0.97f); q[2] = (uint8_t)(255 * I * 0.88f); q[3] = 255; }
    tw_tex[1] = r_tex_new(); if (tw_tex[1]) r_tex_upload(tw_tex[1], RF_RGBA8, N, N, px, N * 4);
    for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) { float fx = (x + 0.5f) / N * 2 - 1, fy = (y + 0.5f) / N * 2 - 1, r2 = fx * fx + fy * fy;
        float I = expf(-r2 * 40.0f) + 0.45f * expf(-r2 * 6.0f) * (r2 < 1 ? 1 - r2 : 0); if (I > 1) I = 1; uint8_t *q = px + 4 * (y * N + x);
        q[0] = (uint8_t)(255 * I); q[1] = (uint8_t)(255 * I * 0.97f); q[2] = (uint8_t)(255 * I * 0.88f); q[3] = 255; }
    tw_tex[2] = r_tex_new(); if (tw_tex[2]) r_tex_upload(tw_tex[2], RF_RGBA8, N, N, px, N * 4);
    fprintf(stderr, "[tower] glow textures %u / %u / %u\n", tw_tex[0], tw_tex[1], tw_tex[2]);
}
/* world -> screen with a camera (x, y px, z depth, w = 1/w); depth mode as the laser beams */
static int tw_proj(const MlrCam *cam, const float *p, float *o, uint32_t zmode, float wn, float wf) {
    const float *M = cam->w2c;
    float x = M[0] * p[0] + M[1] * p[1] + M[2] * p[2] + M[3], y = M[4] * p[0] + M[5] * p[1] + M[6] * p[2] + M[7];
    float z = M[8] * p[0] + M[9] * p[1] + M[10] * p[2] + M[11], w = M[12] * p[0] + M[13] * p[1] + M[14] * p[2] + M[15];
    if (!(w > 0.3f)) return 0;
    o[0] = x / w * cam->map[0] + cam->map[2]; o[1] = y / w * cam->map[1] + cam->map[3]; o[2] = z / w; o[3] = 1.0f / w;
    if (zmode == 2) { float dd = (w - wn) / (wf - wn); o[2] = dd < 0 ? 0 : dd > 1 ? 1 : dd; }
    return 1; }
static void tw_quad(const RState *s, const float *c, float hx, float hy, uint32_t col) {   /* screen-aligned square around c (screen px) */
    RVert q[4]; static const uint16_t qi[6] = { 0, 1, 2, 0, 2, 3 }; static const float U[4] = { 0, 1, 1, 0 }, V[4] = { 0, 0, 1, 1 };
    for (int k = 0; k < 4; k++) { RVert *o = &q[k]; memset(o, 0, sizeof *o); o->x = c[0] + (U[k] * 2 - 1) * hx; o->y = c[1] + (V[k] * 2 - 1) * hy; o->z = c[2]; o->w = c[3];
        o->diffuse = col; o->specular = 0xff000000u; o->u0 = U[k]; o->v0 = V[k]; }
    r_draw(s, 4, q, 4, qi, 6); }
static void tw_draw(const MlrCam *cam, const RState *base, uint32_t zmode, float wn, float wf) {
    tw_gather(); if (!tw_on || (!tw_nl && !tw_nb) || !cam || !cam->qok) return; tw_make_tex(); if (!tw_tex[0] || !tw_tex[1] || !tw_tex[2]) return;
    RState s = *base; s.rs[27] = 1; s.rs[19] = 2; s.rs[20] = 2; s.rs[7] = 1; s.rs[14] = 0; s.rs[23] = 4; s.rs[28] = 0; s.rs[15] = 0; s.rs[22] = 1; s.rs[137] = 0;
    s.rhw = 1; s.has_diffuse = 1; s.has_specular = 0; s.has_normal = 0; s.ntex = 1; s.tex[1] = 0;
    s.tss[0][1] = 4; s.tss[0][2] = 2; s.tss[0][3] = 0; s.tss[0][4] = 4; s.tss[0][5] = 2; s.tss[0][6] = 0; s.tss[1][1] = 1; s.tss[1][4] = 1;
    s.tss[0][13] = 3; s.tss[0][14] = 3; s.tss[0][16] = 2; s.tss[0][17] = 2; s.tss[0][18] = 2; s.tss[0][11] = 0;
    s.shp[0] = 0; s.shb[0] = 0; s.shb[2] = 0; s.decal_mul = 0; s.decal_nozw = 0;
    const float *M = cam->w2c; float fx = sqrtf(M[0] * M[0] + M[1] * M[1] + M[2] * M[2]) * fabsf(cam->map[0]);
    const float *cp = cam->c2w; float eye[3] = { cp[3], cp[7], cp[11] }; float kn = tw_night(); uint32_t lg = (uint32_t)(216.0f * (0.5f + 0.5f * kn)), bg = (uint32_t)(138.0f * kn);
    /* roof lamps */
    s.tex[0] = tw_tex[0];
    for (int i = 0; i < tw_nl; i++) { float p[3]; memcpy(p, tw_lamp[i].p, 12); float t[3] = { eye[0] - p[0], eye[1] - p[1], eye[2] - p[2] }, dl = sqrtf(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]);
        if (dl > 1.5f) for (int k = 0; k < 3; k++) p[k] += t[k] / dl * 1.2f;   /* in front of the lamp's own model */
        float o[4]; if (!tw_proj(cam, p, o, zmode, wn, wf)) continue;
        float hs = 2.2f * fx * o[3]; if (hs < 5.0f) hs = 5.0f; if (hs > 400.0f) hs = 400.0f;
        tw_quad(&s, o, hs, hs, 0xff000000u | lg << 16 | lg << 8 | lg); }
    /* rotating beams */
    for (int b = 0; b < tw_nb; b++) { const TwBeam *B = &tw_beam[b];
        float L = B->len * 3.0f, tipw = B->half * 2.2f; float a[3], c[3]; memcpy(a, B->a, 12); for (int k = 0; k < 3; k++) c[k] = a[k] + B->d[k] * L;
        float pa[4], pc[4]; int ia = tw_proj(cam, a, pa, zmode, wn, wf), ic = tw_proj(cam, c, pc, zmode, wn, wf);
        if (ia && ic) { float dx = pc[0] - pa[0], dy = pc[1] - pa[1], dl = sqrtf(dx * dx + dy * dy);
            if (dl > 1.0f) { float nx = -dy / dl, ny = dx / dl; float ra = 0.6f * fx * pa[3], rc = tipw * fx * pc[3]; if (ra < 1.5f) ra = 1.5f; if (rc < 2.0f) rc = 2.0f;
                RVert q[4]; static const uint16_t qi[6] = { 0, 1, 3, 0, 3, 2 }; const float *P[2] = { pa, pc }; float R[2] = { ra, rc };
                s.tex[0] = tw_tex[1];
                for (int e = 0; e < 2; e++) for (int j = 0; j < 2; j++) { RVert *o = &q[e * 2 + j]; memset(o, 0, sizeof *o); float off = j ? R[e] : -R[e];
                    o->x = P[e][0] + nx * off; o->y = P[e][1] + ny * off; o->z = P[e][2]; o->w = P[e][3]; o->diffuse = 0xff000000u | bg << 16 | bg << 8 | bg; o->specular = 0xff000000u; o->u0 = (float)e; o->v0 = (float)j; }
                r_draw(&s, 4, q, 4, qi, 6); } }
        /* flare at the lamp, strongest when the beam points at the camera */
        float t[3] = { eye[0] - a[0], eye[1] - a[1], eye[2] - a[2] }, tl = sqrtf(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]); if (tl < 1.0f) continue;
        float dot = (t[0] * B->d[0] + t[1] * B->d[1] + t[2] * B->d[2]) / tl; float k = dot > 0 ? powf(dot, 6.0f) : 0; k = 0.25f + 0.75f * k;
        float p[3]; for (int q2 = 0; q2 < 3; q2++) p[q2] = a[q2] + t[q2] / tl * 1.5f; float o[4]; if (!tw_proj(cam, p, o, zmode, wn, wf)) continue;
        float hs = (1.5f + 6.0f * k) * fx * o[3]; if (hs < 4.0f) hs = 4.0f; if (hs > 600.0f) hs = 600.0f;
        uint32_t g8 = (uint32_t)(220 * k * (0.4f + 0.6f * kn)); s.tex[0] = tw_tex[2];   /* white flare */
        tw_quad(&s, o, hs, hs, 0xff000000u | g8 << 16 | g8 << 8 | g8); }
}
