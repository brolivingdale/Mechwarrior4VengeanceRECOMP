/* c470: terrain shadows regenerated from the map's own terrain, matching the live (object) shadows.
   The map's light texture (compost "<map>_light_active", 1026 x 1026 15-bit + 514 + 258 mips, 1-texel border, covering the whole
   map with u = -x, v = -z) has baked slope shading, hill shadows, building / tree shadows and painted marks, lit by the map's own
   sun - which the live shadows did not follow (modl scrub: opposite directions; lunar03: no mission mask at all).
   At map load the map archive (Resource\maps\<map>.mw4) is read: the terrain tiles maps\<map>\XY.erf (MLR_Terrain2 meshes,
   x / height / z triangles) give a height grid at the light texture's resolution. The map's sun direction is fitted to the old
   texture (slope shading correlation). The texture is rewritten with slope shading only (per channel a + b * N.L, fitted to the
   old texture, so the map keeps its colour / brightness), and the hill shadows (ray march over the height grid toward that sun)
   become the baked shadow layer that every receiver uses - terrain, mechs, buildings - with the live shadow darkness. The live
   shadows use the same sun direction. Buildings / trees cast only live shadows (no doubled baked ones).
   sunshadow.ini TerrainRelight=0 = off (the old behaviour: flattened texture + mission mask, or kept texture). */
static int tr_pending;
static volatile int tf_busy, tf_done; static uint8_t *tf_rgba;   /* c471 mask-fit worker */
#define tr_el_ini tr_el_ini2   /* c471: sunshadow.ini TerrainSunElevation (shadow.inc) */
static uint8_t *tr_rgba; static int tr_w; static float tr_x0, tr_z0, tr_ext; static char tr_map[80];

static int tr_lzw(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen) {   /* #VBD member LZW (claude_vbd_c43.py lzw_decompress) */
    static uint16_t pre[4096], len[4096]; static uint8_t suf[4096], fst[4096];
    size_t bit = 0, o = 0; int width = 9, next = 258, limit = 512, old = -1;
    for (int i = 0; i < 256; i++) { pre[i] = 0xffff; suf[i] = (uint8_t)i; fst[i] = (uint8_t)i; len[i] = 1; }
    for (;;) {
        if (bit + (size_t)width > inlen * 8 + 32) return 0;
        size_t bp = bit >> 3; uint32_t w = 0; for (int k = 0; k < 4; k++) w |= (uint32_t)(bp + k < inlen ? in[bp + k] : 0) << (8 * k);
        int code = (int)((w >> (bit & 7)) & ((1u << width) - 1)); bit += (size_t)width;
        if (code == 257) break;
        if (code == 256) { width = 9; next = 258; limit = 512;
            bp = bit >> 3; w = 0; for (int k = 0; k < 4; k++) w |= (uint32_t)(bp + k < inlen ? in[bp + k] : 0) << (8 * k);
            code = (int)((w >> (bit & 7)) & ((1u << width) - 1)); bit += (size_t)width;
            if (code == 257) break; if (code > 255 || o >= outlen) return 0;
            out[o++] = (uint8_t)code; old = code; continue; }
        if (old < 0) return 0;
        int L; uint8_t firstc;
        if (code < next) { L = len[code]; firstc = fst[code]; } else if (code == next) { L = len[old] + 1; firstc = fst[old]; } else return 0;
        if (o + (size_t)L > outlen) return 0;
        if (code < next) { int p = code; for (int k = L - 1; k >= 0; k--) { out[o + (size_t)k] = suf[p]; p = pre[p]; } }
        else { int p = old; for (int k = L - 2; k >= 0; k--) { out[o + (size_t)k] = suf[p]; p = pre[p]; } out[o + (size_t)L - 1] = fst[old]; }
        o += (size_t)L;
        if (next >= 4096) return 0;
        pre[next] = (uint16_t)old; suf[next] = firstc; fst[next] = fst[old]; len[next] = (uint16_t)(len[old] + 1); next++;
        if (next >= limit && width < 12) { width++; limit <<= 1; }
        old = code; }
    return o == outlen;
}
typedef struct { FILE *f; uint32_t doff; int n; uint8_t *toc; uint32_t toclen; } TrVbd;
static int tr_vbd_open(TrVbd *v, const char *path) {
    memset(v, 0, sizeof *v); v->f = fopen(path, "rb"); if (!v->f) return 0;
    uint8_t h[20]; if (fread(h, 1, 20, v->f) != 20 || memcmp(h, "#VBD", 4)) { fclose(v->f); v->f = NULL; return 0; }
    memcpy(&v->doff, h + 12, 4); uint16_t c1; memcpy(&c1, h + 16, 2); v->n = c1;
    if (v->doff <= 20 || v->doff > (64u << 20)) { fclose(v->f); v->f = NULL; return 0; }
    v->toclen = v->doff - 20; v->toc = malloc(v->toclen); if (!v->toc || fread(v->toc, 1, v->toclen, v->f) != v->toclen) { free(v->toc); fclose(v->f); v->f = NULL; return 0; }
    return 1; }
static void tr_vbd_close(TrVbd *v) { if (v->f) fclose(v->f); free(v->toc); memset(v, 0, sizeof *v); }
/* member by name (case-insensitive); returns malloc'd data and its size */
static uint8_t *tr_vbd_get(TrVbd *v, const char *name, uint32_t *size) {
    size_t p = 0; for (int i = 0; i < v->n && p + 23 <= v->toclen; i++) {
        uint32_t e[5]; memcpy(e, v->toc + p, 20); uint8_t nl = v->toc[p + 22]; if (p + 23 + nl > v->toclen) break;
        const char *nm = (const char *)v->toc + p + 23; p += 23 + nl;
        if (strlen(name) != nl || strncasecmp(nm, name, nl)) continue;
        uint32_t usz = e[2], ssz = e[3], off = e[4]; if (usz > (64u << 20) || ssz > (64u << 20)) return NULL;
        uint8_t *raw = malloc(ssz ? ssz : 1); if (!raw) return NULL;
        if (fseek(v->f, (long)(v->doff + off), SEEK_SET) || fread(raw, 1, ssz, v->f) != ssz) { free(raw); return NULL; }
        if (usz == ssz) { *size = usz; return raw; }
        uint8_t *out = malloc(usz ? usz : 1); if (!out || !tr_lzw(raw, ssz, out, usz)) { free(raw); free(out); return NULL; }
        free(raw); *size = usz; return out; }
    return NULL; }

/* triangles of one terrain tile rasterised into H (n x n, texel centres x0 + (i - 1 + 0.5) * step) */
static int tr_tile(const uint8_t *d, uint32_t len, float *H, int n, float x0, float z0, float step, int *ntri) {
    int prims = 0;
    for (uint32_t p = 40; p + 16 < len; p++) {
        if (strncasecmp((const char *)d + p, "maps\\", 5)) continue;
        uint32_t ln; memcpy(&ln, d + p - 4, 4); if (ln < 8 || ln > 120 || p + ln + 1 + 8 > len || d[p + ln] != 0) continue;
        /* name ends with _<digit>_<4 digits> */
        const char *nm = (const char *)d + p; int okn = ln > 7 && nm[ln - 7] == '_' && nm[ln - 5] == '_' && isdigit((unsigned char)nm[ln - 6]);
        for (int k = 1; k <= 4 && okn; k++) if (!isdigit((unsigned char)nm[ln - k])) okn = 0;
        if (!okn) continue;
        int64_t end = (int64_t)p - 4 - 29; int cnt = 0;
        for (int k = 3; k < 256; k++) { int64_t o = end - 12 * k - 4; if (o < 0) break; uint32_t c; memcpy(&c, d + o, 4); if (c == (uint32_t)k) { cnt = k; break; } }
        if (!cnt) continue;
        float V[255][3]; for (int i = 0; i < cnt; i++) memcpy(V[i], d + end - 12 * cnt + 12 * i, 12);
        uint32_t q = p + ln + 1 + 4, ni; if (q + 4 > len) continue; memcpy(&ni, d + q, 4); q += 4;
        if (ni % 3 || ni > 3000 || q + ni > len) continue;
        int bad = 0; for (uint32_t i = 0; i < ni; i++) if (d[q + i] >= cnt) bad = 1; if (bad) continue;
        prims++;
        for (uint32_t t = 0; t < ni / 3; t++) { const float *a = V[d[q + 3 * t]], *b = V[d[q + 3 * t + 1]], *c = V[d[q + 3 * t + 2]];
            float det = (b[2] - c[2]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[2] - c[2]); if (fabsf(det) < 1e-9f) continue;
            float mnx = fminf(a[0], fminf(b[0], c[0])), mxx = fmaxf(a[0], fmaxf(b[0], c[0])), mnz = fminf(a[2], fminf(b[2], c[2])), mxz = fmaxf(a[2], fmaxf(b[2], c[2]));
            int ix0 = (int)floorf((mnx - x0) / step - 0.5f) + 1, ix1 = (int)ceilf((mxx - x0) / step - 0.5f) + 1, iz0 = (int)floorf((mnz - z0) / step - 0.5f) + 1, iz1 = (int)ceilf((mxz - z0) / step - 0.5f) + 1;
            if (ix0 < 0) ix0 = 0; if (iz0 < 0) iz0 = 0; if (ix1 > n - 1) ix1 = n - 1; if (iz1 > n - 1) iz1 = n - 1;
            for (int iz = iz0; iz <= iz1; iz++) { float Z = z0 + (iz - 1 + 0.5f) * step;
                for (int ix = ix0; ix <= ix1; ix++) { float X = x0 + (ix - 1 + 0.5f) * step;
                    float l1 = ((b[2] - c[2]) * (X - c[0]) + (c[0] - b[0]) * (Z - c[2])) / det, l2 = ((c[2] - a[2]) * (X - c[0]) + (a[0] - c[0]) * (Z - c[2])) / det, l3 = 1 - l1 - l2;
                    if (l1 >= -1e-5f && l2 >= -1e-5f && l3 >= -1e-5f) H[(size_t)iz * n + ix] = l1 * a[1] + l2 * b[1] + l3 * c[1]; } } }
        (*ntri) += (int)(ni / 3); }
    return prims;
}
/* visibility toward the sun direction d (unit, y up) at coarse texel (z, x), soft over 2 m */
static float tr_vis(const float *Hc, int m, float stc, float hmax, const float *d, int z, int x) {
    float hd = sqrtf(d[0] * d[0] + d[2] * d[2]); float ux = hd > 1e-6f ? d[0] / hd : 0, uz = hd > 1e-6f ? d[2] / hd : 0, sl = hd > 1e-6f ? d[1] / hd : 1e6f;
    float h0 = Hc[(size_t)z * m + x], ex = -1e9f;
    for (int k = 1; k < 4 * m; k++) { float dist = k * stc * 0.5f, ray = h0 + dist * sl; if (ray > hmax) break;
        float X = x + ux * dist / stc, Z = z + uz * dist / stc; if (X < 0 || Z < 0 || X > m - 1.001f || Z > m - 1.001f) break;
        int xi = (int)X, zi = (int)Z; float fx = X - xi, fz = Z - zi; const float *r0 = Hc + (size_t)zi * m + xi, *r1 = r0 + m;
        float h = r0[0] * (1 - fx) * (1 - fz) + r0[1] * fx * (1 - fz) + r1[0] * (1 - fx) * fz + r1[1] * fx * fz;
        if (h - ray > ex) { ex = h - ray; if (ex > 6.0f) break; } }
    return ex <= 0 ? 1.0f : ex >= 6.0f ? 0.0f : 1.0f - ex / 6.0f; }   /* c473: soft over 6 m (was 2: hard, pixel-stepped edges) */
static void tr_blur_mask(uint8_t *rgba, int W) {   /* c473: two 3x3 box passes over the hill mask: no stair-stepped shadow edges */
    uint8_t *t = malloc((size_t)W * W); if (!t) return;
    for (int pass = 0; pass < 2; pass++) {
        for (int z = 0; z < W; z++) for (int x = 0; x < W; x++) { int acc = 0, c = 0;
            for (int dz = -1; dz <= 1; dz++) for (int dx = -1; dx <= 1; dx++) { int zz = z + dz, xx = x + dx; if (zz < 0 || xx < 0 || zz >= W || xx >= W) continue; acc += rgba[((size_t)zz * W + xx) * 4]; c++; }
            t[(size_t)z * W + x] = (uint8_t)((acc + c / 2) / c); }
        for (size_t i = 0; i < (size_t)W * W; i++) rgba[i * 4] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = t[i]; }
    free(t); }
static float *tr_Hc; static int tr_m; static float tr_stc, tr_hmax;   /* c471: kept for the fit to the mission's shadow mask */
static int tr_relight(const char *tex, uint16_t *px, uint32_t size) {
    double t0 = r_now_ms();
    /* c471: a mask-fit worker of the previous map still running reads tr_Hc: wait for it and drop its result */
    for (int w = 0; tf_busy && !__atomic_load_n(&tf_done, __ATOMIC_ACQUIRE) && w < 3000; w++) { struct timespec ts = { 0, 5000000 }; nanosleep(&ts, NULL); }
    if (tf_busy) { if (__atomic_load_n(&tf_done, __ATOMIC_ACQUIRE)) { free(tf_rgba); tf_rgba = NULL; tf_busy = 0; tf_done = 0; } else return 0; }
    /* texture layout: n^2 + m^2 + k^2 texels, m = (n - 2) / 2 + 2, k = (m - 2) / 2 + 2 */
    int n = 0; for (int c = 66; c <= 4098; c += 2) { int m = (c - 2) / 2 + 2, k = (m - 2) / 2 + 2; if (2u * ((uint32_t)c * c + (uint32_t)m * m + (uint32_t)k * k) == size) { n = c; break; } }
    if (!n) { fprintf(stderr, "[terrainlight] %s: unexpected size %u, left as it is\n", tex, size); return 0; }
    /* map name: the texture name without "_light_active", leading "<prefix>_" parts dropped until the archive exists */
    char base[120]; snprintf(base, sizeof base, "%s", tex); char *s = strstr(base, "_light_active"); if (!s) return 0; *s = 0;
    char mdir[600]; gpath("C:\\MW4\\Resource\\maps", mdir); TrVbd v; char *mp = base; int opened = 0; char path[900];
    while (mp && *mp) { snprintf(path, sizeof path, "%s/%s.mw4", mdir, mp); if (tr_vbd_open(&v, path)) { opened = 1; break; } mp = strchr(mp, '_'); if (mp) mp++; }
    if (!opened) { fprintf(stderr, "[terrainlight] %s: no map archive found in %s\n", tex, mdir); return 0; }
    char mem[300]; uint32_t hl = 0; snprintf(mem, sizeof mem, "maps\\%s\\%s.erf", mp, mp); uint8_t *hdr = tr_vbd_get(&v, mem, &hl);
    if (!hdr || hl < 52) { free(hdr); tr_vbd_close(&v); fprintf(stderr, "[terrainlight] %s: %s missing\n", tex, mem); return 0; }
    int tx = hdr[34], tz = hdr[35]; float tsx, tsz, ox, oz; memcpy(&tsx, hdr + 36, 4); memcpy(&tsz, hdr + 40, 4); memcpy(&ox, hdr + 44, 4); memcpy(&oz, hdr + 48, 4); free(hdr);
    if (tx < 1 || tx > 16 || tz < 1 || tz > 16 || !(tsx > 10 && tsx < 100000) || fabsf(tsx - tsz) > 1e-3f || tx != tz) { tr_vbd_close(&v); fprintf(stderr, "[terrainlight] %s: tile layout %dx%d %.0f not handled\n", tex, tx, tz, tsx); return 0; }
    float ext = tx * tsx, step = ext / (float)(n - 2);
    float *H = malloc((size_t)n * n * 4); if (!H) { tr_vbd_close(&v); return 0; } for (size_t i = 0; i < (size_t)n * n; i++) H[i] = NAN;
    int prims = 0, ntri = 0, tiles = 0;
    for (int a = 0; a < tz; a++) for (int b = 0; b < tx; b++) {
        snprintf(mem, sizeof mem, "maps\\%s\\%c%c.erf", mp, 'A' + a, 'A' + b); uint32_t tl = 0; uint8_t *td = tr_vbd_get(&v, mem, &tl);
        if (td) { prims += tr_tile(td, tl, H, n, ox, oz, step, &ntri); tiles++; free(td); } }
    tr_vbd_close(&v);
    if (tiles != tx * tz || ntri < 100) { free(H); fprintf(stderr, "[terrainlight] %s: %d of %d tiles, %d triangles - left as it is\n", tex, tiles, tx * tz, ntri); return 0; }
    /* gaps (borders) from neighbours */
    for (int it = 0; it < 6; it++) { int left = 0;
        for (int z = 0; z < n; z++) for (int x = 0; x < n; x++) { float *h = &H[(size_t)z * n + x]; if (!isnan(*h)) continue; float acc = 0; int c = 0;
            for (int dz = -1; dz <= 1; dz++) for (int dx = -1; dx <= 1; dx++) { int zz = z + dz, xx = x + dx; if (zz < 0 || xx < 0 || zz >= n || xx >= n) continue; float q = H[(size_t)zz * n + xx]; if (!isnan(q) && (dz || dx)) { acc += q; c++; } }
            if (c) *h = acc / c; else left++; }
        if (!left) break; }
    for (size_t i = 0; i < (size_t)n * n; i++) if (isnan(H[i])) H[i] = 0;
    { float *T = malloc((size_t)n * n * 4);   /* c473: 3x3 smoothing of the triangle heights: less faceted slope shading */
      if (T) { for (int z = 0; z < n; z++) for (int x = 0; x < n; x++) { float acc = 0; int c = 0;
                for (int dz = -1; dz <= 1; dz++) for (int dx = -1; dx <= 1; dx++) { int zz = z + dz, xx = x + dx; if (zz < 0 || xx < 0 || zz >= n || xx >= n) continue; acc += H[(size_t)zz * n + xx]; c++; }
                T[(size_t)z * n + x] = acc / c; }
               memcpy(H, T, (size_t)n * n * 4); free(T); } }
    /* normals from the height grid (y up), computed where needed */
#define TR_NORMAL(G, nn, st, z, x, o) do { int x0i_ = (x) > 0 ? (x) - 1 : (x), x1i_ = (x) < (nn) - 1 ? (x) + 1 : (x), z0i_ = (z) > 0 ? (z) - 1 : (z), z1i_ = (z) < (nn) - 1 ? (z) + 1 : (z); \
        float gx_ = (G[(size_t)(z) * (nn) + x1i_] - G[(size_t)(z) * (nn) + x0i_]) / ((x1i_ - x0i_) * (st)), gz_ = (G[(size_t)z1i_ * (nn) + (x)] - G[(size_t)z0i_ * (nn) + (x)]) / ((z1i_ - z0i_) * (st)); \
        float l_ = sqrtf(gx_ * gx_ + 1 + gz_ * gz_); (o)[0] = -gx_ / l_; (o)[1] = 1 / l_; (o)[2] = -gz_ / l_; } while (0)
    float *lum = malloc((size_t)n * n * 4), *ndl = malloc((size_t)n * n * 4); if (!lum || !ndl) { free(H); free(lum); free(ndl); return 0; }
    for (int z = 0; z < n; z++) for (int x = 0; x < n; x++) { uint16_t t = px[(size_t)(n - 1 - z) * n + (n - 1 - x)]; lum[(size_t)z * n + x] = (float)(((t >> 10) & 31) + ((t >> 5) & 31) + (t & 31)); }
    /* sun fit: slope shading correlation with the old texture (every 4th texel), coarse then fine (the azimuth; elevation below) */
    double bestc = -2; float bd[3] = { 0, 1, 0 }; int sf = n / 256 > 4 ? n / 256 : 4;   /* c471: ~256^2 samples (lunar01's 3074^2 texture took 20 s) */
    for (int pass = 0; pass < 2; pass++) {
        float bel = 0, baz = 0; if (pass) { bel = asinf(bd[1]); baz = atan2f(bd[2], bd[0]); }
        for (int ie = 0; ie < (pass ? 11 : 14); ie++) for (int ia = 0; ia < (pass ? 11 : 72); ia++) {
            float el = pass ? bel + (ie - 5) * 0.0175f : (5 + ie * 5) * 0.017453f, az = pass ? baz + (ia - 5) * 0.0175f : ia * 5 * 0.017453f;
            if (el < 0.03f || el > 1.5f) continue;
            float d[3] = { cosf(el) * cosf(az), sinf(el), cosf(el) * sinf(az) };
            double sx = 0, sy = 0, sxx = 0, syy = 0, sxy = 0; long cnt = 0;
            for (int z = 1; z < n - 1; z += sf) for (int x = 1; x < n - 1; x += sf) { float o[3]; TR_NORMAL(H, n, step, z, x, o); float s1 = d[0] * o[0] + d[1] * o[1] + d[2] * o[2]; if (s1 < 0) s1 = 0; float y = lum[(size_t)z * n + x];
                sx += s1; sy += y; sxx += (double)s1 * s1; syy += (double)y * y; sxy += (double)s1 * y; cnt++; }
            double vx = sxx - sx * sx / cnt, vy = syy - sy * sy / cnt; if (vx <= 1e-12 || vy <= 1e-12) continue;
            double c = (sxy - sx * sy / cnt) / sqrt(vx * vy); if (c > bestc) { bestc = c; bd[0] = d[0]; bd[1] = d[1]; bd[2] = d[2]; } } }
    if (bestc < 0.35) { free(H); free(lum); free(ndl); fprintf(stderr, "[terrainlight] %s: sun fit too weak (correlation %.2f) - left as it is\n", tex, bestc); return 0; }
    float A[3], B[3];
#define TR_FIT() do { double S_[3][2] = {{0}}; double s0_ = 0, s1_ = 0, s11_ = 0; \
        for (int z = 0; z < n; z++) for (int x = 0; x < n; x++) { float o[3]; TR_NORMAL(H, n, step, z, x, o); float q = bd[0] * o[0] + bd[1] * o[1] + bd[2] * o[2]; ndl[(size_t)z * n + x] = q < 0 ? 0 : q; } \
        for (int z = 1; z < n - 1; z++) for (int x = 1; x < n - 1; x++) { float q = ndl[(size_t)z * n + x]; uint16_t t = px[(size_t)(n - 1 - z) * n + (n - 1 - x)]; float ch[3] = { (float)((t >> 10) & 31), (float)((t >> 5) & 31), (float)(t & 31) }; \
            s0_ += 1; s1_ += q; s11_ += (double)q * q; for (int k = 0; k < 3; k++) { S_[k][0] += ch[k]; S_[k][1] += q * ch[k]; } } \
        double den_ = s0_ * s11_ - s1_ * s1_; for (int k = 0; k < 3; k++) { B[k] = den_ > 1e-9 ? (float)((s0_ * S_[k][1] - s1_ * S_[k][0]) / den_) : 0; A[k] = (float)((S_[k][0] - B[k] * s1_) / s0_); } } while (0)
    TR_FIT();
    /* coarse height grid (<= 1026) for the shadows */
    int m = n > 1026 ? 1026 : n; float stc = ext / (float)(m - 2); float *Hc = malloc((size_t)m * m * 4); if (!Hc) { free(H); free(lum); free(ndl); return 0; }
    for (int z = 0; z < m; z++) for (int x = 0; x < m; x++) { float fz = (z - 0.5f) * stc / step + 0.5f, fx = (x - 0.5f) * stc / step + 0.5f;
        if (fz < 0) fz = 0; if (fx < 0) fx = 0; if (fz > n - 1.001f) fz = n - 1.001f; if (fx > n - 1.001f) fx = n - 1.001f; int zi = (int)fz, xi = (int)fx; float a = fz - zi, b = fx - xi;
        const float *r0 = H + (size_t)zi * n + xi, *r1 = r0 + n; Hc[(size_t)z * m + x] = r0[0] * (1 - a) * (1 - b) + r0[1] * b * (1 - a) + r1[0] * (1 - b) * a + r1[1] * a * b; }
    float hmax = -1e30f; for (size_t i = 0; i < (size_t)m * m; i++) if (Hc[i] > hmax) hmax = Hc[i];
    /* visibility toward d at coarse texel (z, x) (interior index from 1), soft over 2 m */
    /* elevation: the slope fit pins the direction around, not the height of the sun; the old texture's dark (shadowed) areas do:
       the elevation whose hill shadows best match where the old texture is darker than its slope shading */
    float Alum = A[0] + A[1] + A[2], Blum = B[0] + B[1] + B[2]; float el_slope = asinf(bd[1]) * 57.2958f, el_best = el_slope; double sc_best = -2;
    { float az = atan2f(bd[2], bd[0]);
      for (int ie = 0; ie <= 28; ie++) { float el = (5.0f + ie * 2.5f) * 0.017453f; float d[3] = { cosf(el) * cosf(az), sinf(el), cosf(el) * sinf(az) };
          double sx = 0, sy = 0, sxx = 0, syy = 0, sxy = 0; long cnt = 0;
          for (int z = 1; z < m - 1; z += 8) for (int x = 1; x < m - 1; x += 8) { float vis; vis = tr_vis(Hc, m, stc, hmax, d, z, x);
              int fz = (int)((z - 0.5f) * stc / step + 0.5f), fx = (int)((x - 0.5f) * stc / step + 0.5f); if (fz > n - 1) fz = n - 1; if (fx > n - 1) fx = n - 1;
              float dk = Alum + Blum * ndl[(size_t)fz * n + fx] - lum[(size_t)fz * n + fx]; if (dk < 0) dk = 0; float s1 = 1 - vis;
              sx += s1; sy += dk; sxx += (double)s1 * s1; syy += (double)dk * dk; sxy += (double)s1 * dk; cnt++; }
          double vx = sxx - sx * sx / cnt, vy = syy - sy * sy / cnt; if (vx <= 1e-12 || vy <= 1e-12) continue;
          double c = (sxy - sx * sy / cnt) / sqrt(vx * vy); if (c > sc_best) { sc_best = c; el_best = 5.0f + ie * 2.5f; } }
      /* c471: the shadow match is only trusted near the slope fit (minerl01: pit floors painted darker pulled it to 12 deg, shadows far
         too long); the result is kept within 20..60 deg (lunar01's slope fit gave 8 deg = 36 % of the map in shadow), and
         sunshadow.ini TerrainSunElevation=<deg> (0 = auto) sets it outright */
      float el_use = el_slope; if (sc_best > 0.15 && fabsf(el_best - el_slope) <= 6.0f) el_use = 0.5f * (el_best + el_slope);
      if (el_use < 20.0f) el_use = 20.0f; if (el_use > 60.0f) el_use = 60.0f; if (tr_el_ini > 1.0f && tr_el_ini < 89.0f) el_use = tr_el_ini;
      el_best = el_use;
      if (fabsf(el_best - el_slope) > 0.5f) { float el = el_best * 0.017453f; bd[0] = cosf(el) * cosf(az); bd[1] = sinf(el); bd[2] = cosf(el) * sinf(az); TR_FIT(); Alum = A[0] + A[1] + A[2]; Blum = B[0] + B[1] + B[2]; }
      else el_best = el_slope; }
    /* hill shadows on the coarse grid: world-aligned mask for the baked layer (objects) and baked into the texture (ground) */
    int W = m - 2; uint8_t *rgba = malloc((size_t)W * W * 4); long shadowed = 0;
    if (rgba) for (int z = 0; z < W; z++) for (int x = 0; x < W; x++) { float vis; vis = tr_vis(Hc, m, stc, hmax, bd, z + 1, x + 1); if (vis < 0.5f) shadowed++;
        uint8_t *q = rgba + ((size_t)z * W + x) * 4; q[0] = q[1] = q[2] = (uint8_t)lrintf(vis * 255); q[3] = 255; }
    if (rgba) tr_blur_mask(rgba, W);
    /* new texture: slope shading + the old texture's fine detail (rock grain: old minus its slope shading, minus a 5 x 5 blur of
       that, +-2 levels per channel), hill shadows of the map's sun - no building shadows, no painted marks */
    { float *bl = H;   /* H no longer needed at full resolution: reused for the residual / blur */
      for (size_t i = 0; i < (size_t)n * n; i++) bl[i] = lum[i] - (Alum + Blum * ndl[i]);
      float *tmp = lum;   /* old luminance no longer needed */
      for (int z = 0; z < n; z++) { double acc = 0; for (int x = -2; x <= 2; x++) acc += bl[(size_t)z * n + (x < 0 ? 0 : x)];
          for (int x = 0; x < n; x++) { tmp[(size_t)z * n + x] = (float)(acc / 5); int xa = x + 3 > n - 1 ? n - 1 : x + 3, xr = x - 2 < 0 ? 0 : x - 2; acc += bl[(size_t)z * n + xa] - bl[(size_t)z * n + xr]; } }
      for (int x = 0; x < n; x++) { double acc = 0; for (int z = -2; z <= 2; z++) acc += tmp[(size_t)(z < 0 ? 0 : z) * n + x];
          float col[5] = { 0 }; (void)col;
          for (int z = 0; z < n; z++) { float blur = (float)(acc / 5); float hp = bl[(size_t)z * n + x] - blur; if (hp > 6) hp = 6; if (hp < -6) hp = -6;
              int za = z + 3 > n - 1 ? n - 1 : z + 3, zr = z - 2 < 0 ? 0 : z - 2; acc += tmp[(size_t)za * n + x] - tmp[(size_t)zr * n + x];
              float q = ndl[(size_t)z * n + x]; uint16_t t = 0;
              if (rgba) {   /* c471: the hill shadows are part of the ground texture again (the map's own sun); the shadow layer is for objects */
                  float cx = (x - 0.5f) * step / stc - 0.5f, cz = (z - 0.5f) * step / stc - 0.5f; if (cx < 0) cx = 0; if (cz < 0) cz = 0; if (cx > W - 1.001f) cx = W - 1.001f; if (cz > W - 1.001f) cz = W - 1.001f;
                  int xi = (int)cx, zi = (int)cz; float fx = cx - xi, fz = cz - zi; const uint8_t *r0 = rgba + ((size_t)zi * W + xi) * 4, *r1 = r0 + (size_t)W * 4;
                  q *= (r0[0] * (1 - fx) * (1 - fz) + r0[4] * fx * (1 - fz) + r1[0] * (1 - fx) * fz + r1[4] * fx * fz) / 255.0f; }
              for (int k = 0; k < 3; k++) { float c = A[k] + B[k] * q + hp / 3; int ci = (int)lrintf(c); if (ci < 0) ci = 0; if (ci > 31) ci = 31; t |= (uint16_t)(ci << (10 - 5 * k)); }
              px[(size_t)(n - 1 - z) * n + (n - 1 - x)] = t; } } }
    { uint16_t *lv = px; int ln = n;
      for (int lvl = 1; lvl <= 2; lvl++) {   /* mips: 2x2 box of the interior, 1-texel border copied from the edge */
        int mm = (ln - 2) / 2 + 2; uint16_t *nv = lv + (size_t)ln * ln;
        for (int z = 1; z < mm - 1; z++) for (int x = 1; x < mm - 1; x++) { int r = 0, g = 0, b = 0;
            for (int dz = 0; dz < 2; dz++) for (int dx = 0; dx < 2; dx++) { uint16_t t = lv[(size_t)(1 + 2 * (z - 1) + dz) * ln + 1 + 2 * (x - 1) + dx]; r += (t >> 10) & 31; g += (t >> 5) & 31; b += t & 31; }
            nv[(size_t)z * mm + x] = (uint16_t)(((r + 2) / 4) << 10 | ((g + 2) / 4) << 5 | ((b + 2) / 4)); }
        for (int i = 0; i < mm; i++) { int c = i < 1 ? 1 : i > mm - 2 ? mm - 2 : i; nv[i] = nv[(size_t)mm + c]; nv[(size_t)(mm - 1) * mm + i] = nv[(size_t)(mm - 2) * mm + c]; nv[(size_t)i * mm] = nv[(size_t)i * mm + 1]; nv[(size_t)i * mm + mm - 1] = nv[(size_t)i * mm + mm - 2]; }
        lv = nv; ln = mm; } }
    free(H); free(lum); free(ndl);
    free(tr_Hc); tr_Hc = Hc; tr_m = m; tr_stc = stc; tr_hmax = hmax;
#undef TR_NORMAL
#undef TR_FIT
    if (!rgba) return 1;
    free(tr_rgba); tr_rgba = rgba; tr_w = W; tr_x0 = ox; tr_z0 = oz; tr_ext = ext; tr_d[0] = bd[0]; tr_d[1] = bd[1]; tr_d[2] = bd[2]; tr_ok = 1; tr_pending = 1; snprintf(tr_map, sizeof tr_map, "%.79s", mp);
    fprintf(stderr, "[terrainlight] %s: map %s %dx%d tiles of %.0f m, %d meshes / %d triangles, texture %d^2 (%.2f m/texel); map sun from its old shading: direction fit %.2f, elevation %.0f deg (slope fit %.0f, shadow fit %.2f; 20..60, TerrainSunElevation=<deg> to set it): to the sun (%.3f %.3f %.3f); hill shadows %.1f %% of the map (%d^2 mask); new texture colour = (%.1f %.1f %.1f) + (%.1f %.1f %.1f) x N.L + old fine detail; %.0f ms\n",
        tex, mp, tx, tz, tsx, prims, ntri, n, step, bestc, el_best, el_slope, sc_best, bd[0], bd[1], bd[2], 100.0 * shadowed / ((double)W * W), W, A[0], A[1], A[2], B[0], B[1], B[2], r_now_ms() - t0);
    return 1;
}
/* frame end: the hill shadow mask becomes the baked layer (world (x, z) -> uv) */
static void tr_install(void) {
    if (!tr_pending || !tr_rgba) return; tr_pending = 0;
    if (!bm_tex) bm_tex = r_tex_new(); if (!bm_tex) return;
    r_tex_upload(bm_tex, RF_RGBA8, tr_w, tr_w, tr_rgba, tr_w * 4); r_sun_baked(bm_tex); bm_ok = 1;
    bm_T[0][0] = 1 / tr_ext; bm_T[0][1] = 0; bm_T[0][2] = 0; bm_T[0][3] = -tr_x0 / tr_ext;
    bm_T[1][0] = 0; bm_T[1][1] = 0; bm_T[1][2] = 1 / tr_ext; bm_T[1][3] = -tr_z0 / tr_ext;
    fprintf(stderr, "[terrainlight] %s: hill shadow layer %dx%d in use (terrain, mechs, buildings); live shadows from the map's sun\n", tr_map, tr_w, tr_w);
}
/* c471: the mission's own baked shadow mask (its .lights lookup light; the designers' sun) decides the terrain sun when there is
   one: minerl01's light texture shading suggested 29 deg, its mission mask has the pits in shadow (fit: 14 deg). The sun whose hill
   shadows (from the terrain grid) best match the mask is used for the hill layer and the live shadows. The mask is copied on the
   game thread; the search (on a 4x coarser grid) and the new hill layer run on a worker thread (~1-2 s), installed when done. */
#include <pthread.h>
static uint8_t *tf_msk; static int tf_mw, tf_mh; static float tf_ox, tf_oz, tf_wm, tf_hm;
 static float tf_d[3]; static double tf_c; static char tf_log[400];
static void *tr_fit_worker(void *arg) {
    (void)arg; double t0 = r_now_ms(); int m = tr_m; float stc = tr_stc; const float *Hc = tr_Hc;
    int ms = (m - 2) / 4 + 2; float sts = stc * 4; float *Hs = malloc((size_t)ms * ms * 4);
    if (!Hs) { tf_busy = 0; return NULL; }
    for (int z = 0; z < ms; z++) for (int x = 0; x < ms; x++) { int zc = 1 + (z - 1) * 4 + 2, xc = 1 + (x - 1) * 4 + 2; if (zc < 0) zc = 0; if (xc < 0) xc = 0; if (zc > m - 1) zc = m - 1; if (xc > m - 1) xc = m - 1; Hs[(size_t)z * ms + x] = Hc[(size_t)zc * m + xc]; }
    double bestc = -2; float best[3] = { tr_d[0], tr_d[1], tr_d[2] }; float az0 = atan2f(tr_d[2], tr_d[0]);
    for (int pass = 0; pass < 2; pass++) {
        float baz = pass ? atan2f(best[2], best[0]) : az0, bel = pass ? asinf(best[1]) : 0;
        for (int ia = 0; ia < (pass ? 7 : 17); ia++) for (int ie = 0; ie < (pass ? 7 : 23); ie++) {
            float az = pass ? baz + (ia - 3) * 0.0175f : az0 + (ia - 8) * 5 * 0.017453f, el = pass ? bel + (ie - 3) * 0.0175f : (5 + ie * 2.5f) * 0.017453f;
            if (el < 0.05f || el > 1.4f) continue;
            float d[3] = { cosf(el) * cosf(az), sinf(el), cosf(el) * sinf(az) };
            double sx = 0, sy = 0, sxx = 0, syy = 0, sxy = 0; long cnt = 0;
            for (int z = 1; z < ms - 1; z += 2) for (int x = 1; x < ms - 1; x += 2) {
                float X = tr_x0 + (x - 0.5f) * sts, Z = tr_z0 + (z - 0.5f) * sts; float u = (tf_wm - tf_ox - X) / tf_wm, v = (tf_hm - tf_oz - Z) / tf_hm;
                int c = (int)(u * tf_mw), r = (int)(v * tf_mh); if (c < 0 || r < 0 || c >= tf_mw || r >= tf_mh) continue; int mk = tf_msk[(size_t)r * tf_mw + c];
                float s1 = 1 - tr_vis(Hs, ms, sts, tr_hmax, d, z, x);
                sx += s1; sy += mk; sxx += (double)s1 * s1; syy += (double)mk * mk; sxy += (double)s1 * mk; cnt++; }
            if (cnt < 100) continue; double vx = sxx - sx * sx / cnt, vy = syy - sy * sy / cnt; if (vx <= 1e-12 || vy <= 1e-12) continue;
            double c = (sxy - sx * sy / cnt) / sqrt(vx * vy); if (c > bestc) { bestc = c; best[0] = d[0]; best[1] = d[1]; best[2] = d[2]; } } }
    free(Hs);
    uint8_t *rgba = NULL; long shadowed = 0; int W = m - 2;
    if (bestc >= 0.3 && (rgba = malloc((size_t)W * W * 4)))
        for (int z = 0; z < W; z++) for (int x = 0; x < W; x++) { float vis = tr_vis(Hc, m, stc, tr_hmax, best, z + 1, x + 1); if (vis < 0.5f) shadowed++;
            uint8_t *q = rgba + ((size_t)z * W + x) * 4; q[0] = q[1] = q[2] = (uint8_t)lrintf(vis * 255); q[3] = 255; }
    if (rgba) tr_blur_mask(rgba, W);
    snprintf(tf_log, sizeof tf_log, rgba ? "sun fitted to the mission's shadow mask (match %.2f): elevation %.0f deg, azimuth %.0f deg (map shading said %.0f / %.0f); hill shadows %.1f %% of the map; %.0f ms on a worker thread"
                                         : "mission shadow mask does not fit the terrain (best %.2f, elevation %.0f / azimuth %.0f) - map sun kept (%.0f / %.0f)%.0f%.0f",
        bestc, asinf(best[1]) * 57.2958f, atan2f(best[2], best[0]) * 57.2958f, asinf(tr_d[1]) * 57.2958f, atan2f(tr_d[2], tr_d[0]) * 57.2958f, rgba ? 100.0 * shadowed / ((double)W * W) : 0.0, r_now_ms() - t0);
    tf_rgba = rgba; tf_d[0] = best[0]; tf_d[1] = best[1]; tf_d[2] = best[2]; tf_c = bestc;
    __atomic_store_n(&tf_done, 1, __ATOMIC_RELEASE); return NULL;
}
static void tr_fit_mask(uint32_t p) {
    if (!tr_ok || !tr_Hc || tf_busy) return;
    int nx = (int)R32(p + 0x9c), ny = (int)R32(p + 0xa0); float ox = RF32(p + 0x80), oz = RF32(p + 0x88), zx = RF32(p + 0x8c), zz = RF32(p + 0x90);
    uint32_t tiles = R32(p + 0xac); if (nx <= 0 || ny <= 0 || nx > 16 || ny > 16 || !tiles || !(zx > 0) || !(zz > 0)) return;
    int MW = nx * 256, MH = ny * 256; uint8_t *msk = malloc((size_t)MW * MH); if (!msk) return;
    for (int r = 0; r < MH; r++) for (int c = 0; c < MW; c++) { uint32_t tp = R32(tiles + 4u * (uint32_t)((r / 256) * nx + c / 256));
        int b = tp ? (R8(tp + (uint32_t)((r % 256) * 32 + (c % 256) / 8)) >> (7 - (c & 7))) & 1 : 1; msk[(size_t)r * MW + c] = b ? 0 : 1; }
    free(tf_msk); tf_msk = msk; tf_mw = MW; tf_mh = MH; tf_ox = ox; tf_oz = oz; tf_wm = nx * zx; tf_hm = ny * zz;
    tf_busy = 1; tf_done = 0; pthread_t th;
    if (pthread_create(&th, NULL, tr_fit_worker, NULL)) { tf_busy = 0; return; } pthread_detach(th);
}
static void tr_fit_poll(void) {   /* frame end */
    if (!tf_busy || !__atomic_load_n(&tf_done, __ATOMIC_ACQUIRE)) return;
    tf_busy = 0; tf_done = 0; fprintf(stderr, "[terrainlight] %s: %s\n", tr_map, tf_log);
    if (tf_rgba && tr_ok) { free(tr_rgba); tr_rgba = tf_rgba; tr_w = tr_m - 2; tr_d[0] = tf_d[0]; tr_d[1] = tf_d[1]; tr_d[2] = tf_d[2]; tr_pending = 1; } else free(tf_rgba);
    tf_rgba = NULL;
}

/* c514: hill shadows baked into a map's own light texture (user: "add baked in shadows to the arctic 01 map based on the
   arctic 01 sun location and terrain elevation"; that map is Resource\maps\0201a.mw4). Unlike TerrainRelight the texture
   keeps its own shading and detail; only where a hill blocks the sun is it darkened, to the texture's own baked shadow level
   (its darkest 3 %% / brightest 25 %%). Height grid from the map archive's terrain tiles as in tr_relight; sun = the
   mission's lookup light (arctic01_reconarea.lights: light matrix column 2, travel (0.6408, -0.7071, -0.2988), 45 deg up);
   the ground direction is taken as it is or mirrored in x / z (c448), whichever matches the texture's slope shading better.
   sunshadow.ini HillShadows=0 = off (next map load). Logged "[terrainlight] ... hill shadows baked ...". */
typedef struct { const char *map; float to_sun[3]; } TrBakeMap;
static const TrBakeMap tr_bake_maps[] = { { "0201a", { -0.6408f, 0.7071f, 0.2988f } } };
static int tr_bake(const char *tex, uint16_t *px, uint32_t size) {
    double t0 = r_now_ms();
    int n = 0; for (int c = 66; c <= 4098; c += 2) { int m = (c - 2) / 2 + 2, k = (m - 2) / 2 + 2; if (2u * ((uint32_t)c * c + (uint32_t)m * m + (uint32_t)k * k) == size) { n = c; break; } }
    if (!n) return 0;
    char base[120]; snprintf(base, sizeof base, "%s", tex); char *s = strstr(base, "_light_active"); if (!s) return 0; *s = 0;
    const TrBakeMap *bm = NULL;
    for (unsigned i = 0; i < sizeof tr_bake_maps / sizeof *tr_bake_maps; i++) { size_t L = strlen(tr_bake_maps[i].map), B = strlen(base);
        if (B >= L && !strcasecmp(base + B - L, tr_bake_maps[i].map) && (B == L || base[B - L - 1] == '_')) bm = &tr_bake_maps[i]; }
    if (!bm) return 0;
    char mdir[600]; gpath("C:\\MW4\\Resource\\maps", mdir); TrVbd v; char path[900]; snprintf(path, sizeof path, "%s/%s.mw4", mdir, bm->map);
    if (!tr_vbd_open(&v, path)) { fprintf(stderr, "[terrainlight] %s: hill shadows: %s not readable\n", tex, path); return 0; }
    const char *mp = bm->map; char mem[300]; uint32_t hl = 0; snprintf(mem, sizeof mem, "maps\\%s\\%s.erf", mp, mp); uint8_t *hdr = tr_vbd_get(&v, mem, &hl);
    if (!hdr || hl < 52) { free(hdr); tr_vbd_close(&v); fprintf(stderr, "[terrainlight] %s: hill shadows: %s missing\n", tex, mem); return 0; }
    int tx = hdr[34], tz = hdr[35]; float tsx, tsz, ox, oz; memcpy(&tsx, hdr + 36, 4); memcpy(&tsz, hdr + 40, 4); memcpy(&ox, hdr + 44, 4); memcpy(&oz, hdr + 48, 4); free(hdr);
    if (tx < 1 || tx > 16 || tx != tz || !(tsx > 10 && tsx < 100000) || fabsf(tsx - tsz) > 1e-3f) { tr_vbd_close(&v); fprintf(stderr, "[terrainlight] %s: hill shadows: tile layout %dx%d not handled\n", tex, tx, tz); return 0; }
    float ext = tx * tsx, step = ext / (float)(n - 2);
    float *H = malloc((size_t)n * n * 4); if (!H) { tr_vbd_close(&v); return 0; } for (size_t i = 0; i < (size_t)n * n; i++) H[i] = NAN;
    int ntri = 0, tiles = 0;
    for (int a = 0; a < tz; a++) for (int b = 0; b < tx; b++) { snprintf(mem, sizeof mem, "maps\\%s\\%c%c.erf", mp, 'A' + a, 'A' + b); uint32_t tl = 0; uint8_t *td = tr_vbd_get(&v, mem, &tl);
        if (td) { tr_tile(td, tl, H, n, ox, oz, step, &ntri); tiles++; free(td); } }
    tr_vbd_close(&v);
    if (tiles != tx * tz || ntri < 100) { free(H); fprintf(stderr, "[terrainlight] %s: hill shadows: %d of %d tiles, %d triangles - left as it is\n", tex, tiles, tx * tz, ntri); return 0; }
    for (int it = 0; it < 8; it++) { int left = 0;
        for (int z = 0; z < n; z++) for (int x = 0; x < n; x++) { float *h = &H[(size_t)z * n + x]; if (!isnan(*h)) continue; float acc = 0; int c = 0;
            for (int dz = -1; dz <= 1; dz++) for (int dx = -1; dx <= 1; dx++) { int zz = z + dz, xx = x + dx; if (zz < 0 || xx < 0 || zz >= n || xx >= n) continue; float q = H[(size_t)zz * n + xx]; if (!isnan(q) && (dz || dx)) { acc += q; c++; } }
            if (c) *h = acc / c; else left++; }
        if (!left) break; }
    for (size_t i = 0; i < (size_t)n * n; i++) if (isnan(H[i])) H[i] = 0;
    /* which ground direction: correlation of slope shading with the texture */
    float cand[2][3] = { { bm->to_sun[0], bm->to_sun[1], bm->to_sun[2] }, { -bm->to_sun[0], bm->to_sun[1], -bm->to_sun[2] } }; double cc[2] = { -2, -2 };
    for (int ci = 0; ci < 2; ci++) { const float *d = cand[ci]; double sx = 0, sy = 0, sxx = 0, syy = 0, sxy = 0; long cnt = 0;
        for (int z = 2; z < n - 2; z += 4) for (int x = 2; x < n - 2; x += 4) {
            float gx = (H[(size_t)z * n + x + 1] - H[(size_t)z * n + x - 1]) / (2 * step), gz = (H[(size_t)(z + 1) * n + x] - H[(size_t)(z - 1) * n + x]) / (2 * step), l = sqrtf(gx * gx + 1 + gz * gz);
            float q = (-gx * d[0] + d[1] - gz * d[2]) / l; if (q < 0) q = 0; uint16_t t = px[(size_t)(n - 1 - z) * n + (n - 1 - x)]; float y = (float)(((t >> 10) & 31) + ((t >> 5) & 31) + (t & 31));
            sx += q; sy += y; sxx += (double)q * q; syy += (double)y * y; sxy += (double)q * y; cnt++; }
        double vx = sxx - sx * sx / cnt, vy = syy - sy * sy / cnt; if (vx > 1e-12 && vy > 1e-12) cc[ci] = (sxy - sx * sy / cnt) / sqrt(vx * vy); }
    int pick = cc[1] > cc[0]; float d[3] = { cand[pick][0], cand[pick][1], cand[pick][2] }; float dl = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]); for (int k = 0; k < 3; k++) d[k] /= dl;
    /* visibility on a grid of at most 1026 */
    int m = n > 1026 ? 1026 : n; float stc = ext / (float)(m - 2); float *Hc = malloc((size_t)m * m * 4); if (!Hc) { free(H); return 0; }
    for (int z = 0; z < m; z++) for (int x = 0; x < m; x++) { float fz = (z - 0.5f) * stc / step + 0.5f, fx = (x - 0.5f) * stc / step + 0.5f;
        if (fz < 0) fz = 0; if (fx < 0) fx = 0; if (fz > n - 1.001f) fz = n - 1.001f; if (fx > n - 1.001f) fx = n - 1.001f; int zi = (int)fz, xi = (int)fx; float a = fz - zi, b = fx - xi;
        const float *r0 = H + (size_t)zi * n + xi, *r1 = r0 + n; Hc[(size_t)z * m + x] = r0[0] * (1 - a) * (1 - b) + r0[1] * b * (1 - a) + r1[0] * (1 - b) * a + r1[1] * a * b; }
    free(H);
    float hmax = -1e30f; for (size_t i = 0; i < (size_t)m * m; i++) if (Hc[i] > hmax) hmax = Hc[i];
    int W = m - 2; uint8_t *rgba = malloc((size_t)W * W * 4); long shadowed = 0; if (!rgba) { free(Hc); return 0; }
    for (int z = 0; z < W; z++) for (int x = 0; x < W; x++) { float vis = tr_vis(Hc, m, stc, hmax, d, z + 1, x + 1); if (vis < 0.5f) shadowed++; uint8_t *q = rgba + ((size_t)z * W + x) * 4; q[0] = q[1] = q[2] = (uint8_t)lrintf(vis * 255); q[3] = 255; }
    free(Hc); tr_blur_mask(rgba, W);
    /* the texture's own shadow level */
    static uint32_t h3[94]; memset(h3, 0, sizeof h3); uint32_t nn = (uint32_t)n * n;
    for (uint32_t i = 0; i < nn; i++) { uint16_t t = px[i]; h3[((t >> 10) & 31) + ((t >> 5) & 31) + (t & 31)]++; }
    uint32_t acc = 0; int lo = 0; for (int q = 0; q < 94; q++) { acc += h3[q]; if (acc >= nn / 33) { lo = q; break; } }
    double sl = 0; uint32_t cl = 0; acc = 0; for (int q = 93; q >= 0; q--) { acc += h3[q]; sl += (double)q * h3[q]; cl += h3[q]; if (acc >= nn / 4) break; }
    float lit = cl ? (float)(sl / cl) : 93.0f, kd = lit > 0 ? (float)lo / lit : 0.5f; if (kd < 0.2f) kd = 0.2f; if (kd > 0.9f) kd = 0.9f;
    for (int z = 0; z < n; z++) for (int x = 0; x < n; x++) {
        float cx = (x - 0.5f) * step / stc - 0.5f, cz = (z - 0.5f) * step / stc - 0.5f; if (cx < 0) cx = 0; if (cz < 0) cz = 0; if (cx > W - 1.001f) cx = W - 1.001f; if (cz > W - 1.001f) cz = W - 1.001f;
        int xi = (int)cx, zi = (int)cz; float fx = cx - xi, fz = cz - zi; const uint8_t *r0 = rgba + ((size_t)zi * W + xi) * 4, *r1 = r0 + (size_t)W * 4;
        float vis = (r0[0] * (1 - fx) * (1 - fz) + r0[4] * fx * (1 - fz) + r1[0] * (1 - fx) * fz + r1[4] * fx * fz) / 255.0f; if (vis > 0.995f) continue;
        uint16_t *tp = &px[(size_t)(n - 1 - z) * n + (n - 1 - x)], t = *tp; int r = (t >> 10) & 31, g = (t >> 5) & 31, bb = t & 31; float sum = (float)(r + g + bb);
        float f = sum > 0.5f ? kd * lit / sum : 1.0f; if (f > 1) f = 1; float fac = vis + (1 - vis) * f;
        int nr = (int)lrintf(r * fac), ng = (int)lrintf(g * fac), nb = (int)lrintf(bb * fac); *tp = (uint16_t)((t & 0x8000) | nr << 10 | ng << 5 | nb); }
    free(rgba);
    { uint16_t *lv = px; int ln = n;   /* mips as tr_relight */
      for (int lvl = 1; lvl <= 2; lvl++) { int mm = (ln - 2) / 2 + 2; uint16_t *nv = lv + (size_t)ln * ln;
        for (int z = 1; z < mm - 1; z++) for (int x = 1; x < mm - 1; x++) { int r = 0, g = 0, b = 0;
            for (int dz = 0; dz < 2; dz++) for (int dx = 0; dx < 2; dx++) { uint16_t t = lv[(size_t)(1 + 2 * (z - 1) + dz) * ln + 1 + 2 * (x - 1) + dx]; r += (t >> 10) & 31; g += (t >> 5) & 31; b += t & 31; }
            nv[(size_t)z * mm + x] = (uint16_t)(((r + 2) / 4) << 10 | ((g + 2) / 4) << 5 | ((b + 2) / 4)); }
        for (int i = 0; i < mm; i++) { int c = i < 1 ? 1 : i > mm - 2 ? mm - 2 : i; nv[i] = nv[(size_t)mm + c]; nv[(size_t)(mm - 1) * mm + i] = nv[(size_t)(mm - 2) * mm + c]; nv[(size_t)i * mm] = nv[(size_t)i * mm + 1]; nv[(size_t)i * mm + mm - 1] = nv[(size_t)i * mm + mm - 2]; }
        lv = nv; ln = mm; } }
    fprintf(stderr, "[terrainlight] %s: hill shadows baked from map %s (%dx%d tiles, %d triangles, texture %d^2): to the sun (%.3f %.3f %.3f) %s (slope match %.2f vs %.2f), %.1f %% shadowed, shadow level %.2f, %.0f ms\n",
        tex, mp, tx, tz, ntri, n, d[0], d[1], d[2], pick ? "mirrored" : "as the light", cc[pick], cc[!pick], 100.0 * shadowed / ((double)W * W), kd, r_now_ms() - t0);
    return 1; }
