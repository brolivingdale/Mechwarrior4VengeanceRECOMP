/* DirectSound. c372: real output through the host (audio.h). Buffer bytes stay in guest memory (Lock hands out guest
   pointers); Unlock copies the written ranges into the host buffer. Without a host buffer (headless, or creation failed)
   the play position advances with time as before, so the game's streaming logic keeps working. */
#include "audio.h"
#define DS_OK 0
static uint64_t ds_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec; }
/* buffer extra: +16 mem, +20 size, +24 WAVEFORMATEX(18)+pad, +44 flags, +48 playing, +52 looping, +56 start_ns lo, +60 hi, +64 volume, +68 pan, +72 freq,
   +76 primary, +80 host buffer id.  3D buffer object: +16 owning sound buffer */
#define DSB_EXTRA 128   /* c386: +96..+107 first loop position, +108..+119 last, +120 deferred updates, +124 replays, +128 last position ms, +132..+143 last valid position (c415) */
static void loop_end(uint32_t o, const char *how);   /* c385 */
#define HB(o) R32((o) + 80)
static float ds_f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static uint32_t st_ds_new, st_ds_dup, st_ds_play;
static uint32_t st3_imm, st3_def, st3_commit; static float lis_pos[3];   /* c386: 3D position updates immediate / deferred, listener commits */

/* Opt-in capture after the normal one-shot trace budgets have been exhausted. */
static void audio_cue_trace(CPU *C, const char *event, uint32_t o, int detail) {
    static int on = -1;
    static unsigned count;
    if (on < 0) { const char *env = getenv("MW4X64_CUETRACE"); on = env && *env == '1'; }
    if (!on || count >= 12000 || R32(o + 76)) return;
    ++count;
    uint32_t host = HB(o);
    int32_t game_volume = (int32_t)R32(o + 64), effective = game_volume, attenuation = 0;
    float min_distance = 0, max_distance = 0;
    int mode = -1;
    if (host) a_buf_info(host, &min_distance, &max_distance, &mode, &effective, &attenuation);
    fprintf(stderr, "[cue] %llu %s guest=%08x host=%u bytes=%u %uHz/%uch flags=%08x detail=%d vol=%d effective=%d atten=%d caller=%08x\n",
            (unsigned long long)(ds_ns()/1000000ull), event, o, host, R32(o+20), R32(o+28),
            R16(o+26), R32(o+44), detail, game_volume, effective, attenuation, R32(C->esp));
}
DEF(ds_SetCooperativeLevel) { a_init(); RET_STD(3, DS_OK); }
DEF(ds_GetCaps) { uint32_t p = ARG(1); uint32_t sz = R32(p); memset(GP(p) + 4, 0, sz > 4 ? sz - 4 : 0); W32(p + 4, 0xf5f); W32(p + 8, 100); W32(p + 12, 100000);
    W32(p + 20, 64); W32(p + 24, 64); W32(p + 28, 64); W32(p + 32, 64); RET_STD(2, DS_OK); }
DEF(ds_GetSpeakerConfig) { W32(ARG(1), 4); RET_STD(2, DS_OK); }
DEF(ds_SetSpeakerConfig) { RET_STD(2, DS_OK); }
DEF(ds_Compact) { RET_STD(1, DS_OK); }
DEF(ds_CreateSoundBuffer) { uint32_t d = ARG(1); uint32_t fl = R32(d + 4), bytes = R32(d + 8), wf = R32(d + 16);
    uint32_t o = com_new(IF_DSB, DSB_EXTRA); if (!bytes) bytes = 4096;
    W32(o + 16, gheap_alloc(bytes)); W32(o + 20, bytes); if (wf) memcpy(GP(o + 24), GP(wf), 18); else { W16(o + 24, 1); W16(o + 26, 2); W32(o + 28, 22050); W32(o + 32, 88200); W16(o + 36, 4); W16(o + 38, 16); }
    W32(o + 44, fl); W32(o + 72, R32(o + 28));
    if (fl & 1) W32(o + 76, 1);                                   /* DSBCAPS_PRIMARYBUFFER: listener / format only */
    else { W32(o + 80, a_buf_new(GP(o + 24), bytes, (fl & 0x10) != 0)); st_ds_new++; }
    { static int n; if (n < 6) { n++; fprintf(stderr, "[ds] CreateSoundBuffer flags %x bytes %u fmt %u ch %u Hz %u bit -> %08x host %u\n", fl, bytes, R16(o + 26), R32(o + 28), R16(o + 38), o, HB(o)); } }
    audio_cue_trace(C, "create", o, 0);
    W32(ARG(2), o); RET_STD(4, DS_OK); }
DEF(ds_DuplicateSoundBuffer) { uint32_t s = ARG(1); uint32_t o = com_new(IF_DSB, DSB_EXTRA); memcpy(GP(o + 16), GP(s + 16), 64); W32(o + 48, 0);
    W32(o + 80, a_buf_dup(HB(s))); st_ds_dup++;
    if (HB(o)) { a_buf_vol(HB(o), (int32_t)R32(o + 64)); a_buf_pan(HB(o), (int32_t)R32(o + 68)); a_buf_freq(HB(o), R32(o + 72)); }   /* c373: keep the source settings */ audio_cue_trace(C, "duplicate", o, (int)HB(s)); W32(ARG(2), o); RET_STD(3, DS_OK); }
static uint32_t dsb_pos(uint32_t o) {
    if (HB(o)) { uint32_t p; a_buf_pos(HB(o), &p, NULL); return p; }
    if (!R32(o + 48)) return 0; uint64_t t = ds_ns() - (R32(o + 56) | ((uint64_t)R32(o + 60) << 32));
    uint64_t bytes = t * R32(o + 72) / 1000000000ull * R16(o + 36); uint32_t sz = R32(o + 20);
    if (!R32(o + 52) && bytes >= sz) { W32(o + 48, 0); return 0; } return (uint32_t)(bytes % sz); }
DEF(dsb_GetCaps) { uint32_t p = ARG(1); W32(p + 4, R32(ARG(0) + 44)); W32(p + 8, R32(ARG(0) + 20)); RET_STD(2, DS_OK); }
DEF(dsb_GetCurrentPosition) { uint32_t o = ARG(0), p, w;
    if (HB(o)) a_buf_pos(HB(o), &p, &w); else { p = dsb_pos(o); w = (p + 4096) % R32(o + 20); }
    if (ARG(1)) W32(ARG(1), p); if (ARG(2)) W32(ARG(2), w); RET_STD(3, DS_OK); }
DEF(dsb_GetFormat) { if (ARG(1)) memcpy(GP(ARG(1)), GP(ARG(0) + 24), ARG(2) < 18 ? ARG(2) : 18); if (ARG(3)) W32(ARG(3), 18); RET_STD(4, DS_OK); }
DEF(dsb_GetVolume) { W32(ARG(1), R32(ARG(0) + 64)); RET_STD(2, DS_OK); }
DEF(dsb_GetPan) { W32(ARG(1), R32(ARG(0) + 68)); RET_STD(2, DS_OK); }
DEF(dsb_GetFrequency) { W32(ARG(1), R32(ARG(0) + 72)); RET_STD(2, DS_OK); }
DEF(dsb_GetStatus) { uint32_t o = ARG(0), st;
    if (HB(o)) st = a_buf_status(HB(o)); else { dsb_pos(o); st = R32(o + 48) ? (1 | (R32(o + 52) ? 4 : 0)) : 0; }
    W32(ARG(1), st); RET_STD(2, DS_OK); }
DEF(dsb_Lock) { uint32_t o = ARG(0), off = ARG(1), n = ARG(2), sz = R32(o + 20), fl = ARG(7);
    if (fl & 2) n = sz;
    if (fl & 1) { if (HB(o)) a_buf_pos(HB(o), NULL, &off); else off = dsb_pos(o); }
    off %= sz; if (n > sz) n = sz;
    uint32_t n1 = off + n <= sz ? n : sz - off;
    W32(ARG(3), R32(o + 16) + off); W32(ARG(4), n1);
    if (ARG(5)) W32(ARG(5), n1 < n ? R32(o + 16) : 0); if (ARG(6)) W32(ARG(6), n - n1); RET_STD(8, DS_OK); }
DEF(dsb_Unlock) { uint32_t o = ARG(0), mem = R32(o + 16), sz = R32(o + 20);
    if (HB(o)) for (int k = 0; k < 2; k++) { uint32_t p = ARG(1 + 2 * k), n = ARG(2 + 2 * k);
        if (p && n && p >= mem && p - mem < sz) { uint32_t off = p - mem; if (n > sz - off) n = sz - off; a_buf_write(HB(o), off, GP(p), n); } }
    RET_STD(5, DS_OK); }
/* c405: trace of the mod's voices (sx_start 0x8f1000.., pulse code 0x902000..0x903800 on the guest stack at Play):
   every Play and every 3D call on those buffers, with mode, distances and the host's volume (first 400 lines). */
static uint32_t sx_buf[64]; static int sx_nb, sx_lines;
static int sx_marked(uint32_t o) { for (int i = 0; i < sx_nb; i++) if (sx_buf[i] == o) return 1; return 0; }
static uint32_t sx_from(CPU *C) { for (uint32_t a = C->esp, k = 0; k < 96; a += 4, k++) { uint32_t v = R32(a); if ((v >= 0x8f1000u && v < 0x8f1300u) || (v >= 0x902000u && v < 0x903800u)) return v; } return 0; }
static void sx_info(uint32_t o, const char *what, CPU *C, int loop) {
    if (sx_lines >= 400) return; sx_lines++;
    float q[3], mn = 0, mx = 0; memcpy(q, GP(o + 108), 12); int mode = -1; int32_t vol = 0, att = 0; a_buf_info(HB(o), &mn, &mx, &mode, &vol, &att);
    float dx = q[0] - lis_pos[0], dy = q[1] - lis_pos[1], dz = q[2] - lis_pos[2];
    fprintf(stderr, "[sx] %s buffer %08x (host %u, %s, %u bytes%s) from %08x: at %.0f %.0f %.0f, listener %.0f %.0f %.0f, %.0f m; host min/max %.1f/%.1f mode %d volume %d (emulated attenuation %d)\n",
        what, o, HB(o), a_buf_kind(HB(o)), R32(o + 20), loop ? ", loop" : "", C ? sx_from(C) : 0, q[0], q[1], q[2], lis_pos[0], lis_pos[1], lis_pos[2], sqrtf(dx * dx + dy * dy + dz * dz), mn, mx, mode, vol, att); }
static void sx_call(uint32_t o3, const char *what, const float *v, int n, uint32_t apply) {
    uint32_t s = R32(o3 + 16); if (!s || !sx_marked(s) || sx_lines >= 400) return; sx_lines++;
    fprintf(stderr, "[sx]   %s on %08x:", what, s); for (int i = 0; i < n; i++) fprintf(stderr, " %.2f", v[i]); fprintf(stderr, " (%s)\n", apply ? "deferred" : "immediate"); }
/* c401: positional sounds on 2D channels. The mod's pulse start / loop / end voices (sx_start 0x8f1000 -> native voice
   0x550530, min/max SX_CMIN/SX_CMAX) get a GameOS channel without 3D, so DirectSound plays them at full volume
   wherever the mech is ([snd2d] 97228-byte clip). GameOS still keeps the channel's position (+0x20..0x28, set by
   0x459e30) and min/max distance (+0x50/+0x54). A 2D buffer that starts while its channel holds a fresh position is
   made emulated 3D with that position and distance range, and follows the channel position at every listener commit.
   MW4X64_POS2D=0 turns it off. Channel table: 0x8cade0[h], count [0x79b320]; channel +0 = its sound buffer. */
#define CH_MAX 256
static float ch_last[CH_MAX][3]; static uint32_t ch_time[CH_MAX];
static uint32_t pz_buf[128], pz_ch[128]; static int pz_n;
static int pos2d_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("MW4X64_POS2D"); v = (e && *e) ? *e == '1' : a_is_mixer();
    fprintf(stderr, "[sound] positional 2D channel sounds %s (MW4X64_POS2D=0/1)\n", v ? "on" : "off"); } return v; }   /* c407: off with DirectSound; c416: on with our mixer (stereo pulse clips get distance) */
static uint32_t ch_count(void) { uint32_t n = R32(0x79b320u); return n > CH_MAX ? CH_MAX : n; }
static void ch_scan(uint32_t now_ms) {
    uint32_t n = ch_count();
    for (uint32_t h = 0; h < n; h++) { uint32_t ch = R32(0x8cade0u + 4 * h); if (!ch) continue; float p[3]; memcpy(p, GP(ch + 0x20), 12);
        if (memcmp(p, ch_last[h], 12)) { memcpy(ch_last[h], p, 12); ch_time[h] = now_ms; } }
    for (int i = 0; i < pz_n; i++) { uint32_t o = pz_buf[i], ch = pz_ch[i];
        if (!ch || R32(ch) != o || R32(o + 8) != IF_DSB || !HB(o)) { pz_buf[i] = pz_buf[--pz_n]; pz_ch[i] = pz_ch[pz_n]; i--; continue; }
        float p[3]; memcpy(p, GP(ch + 0x20), 12); a_3d(HB(o), 0, p, 0); memcpy(GP(o + 108), p, 12); }
}
static void pos2d_play(uint32_t o) {
    if (!pos2d_on() || !HB(o) || R32(o + 76)) return;
    int ours = (R32(o + 44) & 0x40000000u) != 0; if (a_buf_is3d(HB(o)) && !ours) return;   /* a real 3D buffer */
    uint32_t n = ch_count(), now = (uint32_t)(ds_ns() / 1000000ull);
    for (uint32_t h = 0; h < n; h++) { uint32_t ch = R32(0x8cade0u + 4 * h); if (!ch || R32(ch) != o) continue;
        float p[3]; memcpy(p, GP(ch + 0x20), 12);
        if (!(p[0] || p[1] || p[2]) || p[0] != p[0]) return;                        /* no position (menu / cockpit sound) */
        int fresh = ours || memcmp(p, ch_last[h], 12) || (uint32_t)(now - ch_time[h]) < 1000u;
        if (!fresh) return;                                                          /* stale position from an earlier use */
        float mn = RF32(ch + 0x50), mx = RF32(ch + 0x54); if (!(mn > 0)) mn = 20; if (!(mx > mn)) mx = mn * 30;
        if (!a_buf_make3d(HB(o))) return;
        W32(o + 44, R32(o + 44) | 0x40000010u); a_3d(HB(o), 2, &mn, 0); a_3d(HB(o), 3, &mx, 0); a_3d(HB(o), 0, p, 0); memcpy(GP(o + 108), p, 12);
        { int seen = 0; for (int i = 0; i < pz_n; i++) if (pz_buf[i] == o) { pz_ch[i] = ch; seen = 1; } if (!seen && pz_n < 128) { pz_buf[pz_n] = o; pz_ch[pz_n] = ch; pz_n++; } }
        if (!ours) { static int k; if (k++ < 12) { float dx = p[0] - lis_pos[0], dy = p[1] - lis_pos[1], dz = p[2] - lis_pos[2];
            fprintf(stderr, "[sound] 2D channel %u buffer %08x (%u bytes) has a position: now emulated 3D, %.0f m away, min/max %.0f/%.0f\n", h, o, R32(o + 20), sqrtf(dx * dx + dy * dy + dz * dz), mn, mx); } }
        return; }
}
/* c406: loudness of a buffer for the loop trace: distance to the listener, min/max, mode, game volume, host volume, attenuation */
static void loud_str(uint32_t o, char *out, size_t n) {
    float q[3], mn = 0, mx = 0; memcpy(q, GP(o + 108), 12); int mode = -1; int32_t vol = 0, att = 0; a_buf_info(HB(o), &mn, &mx, &mode, &vol, &att);
    float dx = q[0] - lis_pos[0], dy = q[1] - lis_pos[1], dz = q[2] - lis_pos[2];
    snprintf(out, n, "%u bytes, %.0f m away, min/max %.1f/%.1f mode %d, game volume %d, host volume %d (attenuation %d)", R32(o + 20), sqrtf(dx * dx + dy * dy + dz * dz), mn, mx, mode, (int32_t)R32(o + 64), vol, att);
}
/* c397: one-shot trace with loudness: the first 40 3D plays, then 3D plays farther than 120 m from the listener (first 60)
   and 2D plays (first 40): kind, sample bytes, game volume, min/max distance, mode, host volume and emulated attenuation */
/* c414: guest return addresses on the stack (call sites in the game or mod code) to tell which code plays a sound */
static int ret_ok(uint32_t v) {
    if (!((v >= 0x401005u && v < 0x740000u) || (v >= 0x8a0005u && v < 0x910000u))) return 0;
    return R8(v - 5) == 0xe8u || (R8(v - 6) == 0xffu && (R8(v - 5) & 0x38u) == 0x10u) || (R8(v - 2) == 0xffu && (R8(v - 1) & 0x38u) == 0x10u) || (R8(v - 3) == 0xffu && (R8(v - 2) & 0x38u) == 0x10u);
}
static void guest_callers(CPU *C, char *out, size_t n) {
    size_t k = 0; int m = 0; out[0] = 0; if (!C) return;
    for (uint32_t a = C->esp, i = 0; i < 160 && m < 8; a += 4, i++) { uint32_t v = R32(a); if (ret_ok(v)) { k += snprintf(out + k, n > k ? n - k : 0, " %06x", v); m++; if (k >= n) break; } }
}
static CPU *snd_cpu;   /* c414: CPU of the current dsb_Play, for snd_loud */
static void snd_loud(uint32_t o, uint32_t ns, int is3d, uint64_t t) {
    float q[3], mn = 0, mx = 0; memcpy(q, GP(o + 108), 12); int mode = -1; int32_t vol = 0, att = 0; uint32_t lt = R32(o + 128);
    float dx = q[0] - lis_pos[0], dy = q[1] - lis_pos[1], dz = q[2] - lis_pos[2]; float dist = sqrtf(dx * dx + dy * dy + dz * dz);
    a_buf_info(HB(o), &mn, &mx, &mode, &vol, &att);
    if (is3d) fprintf(stderr, "[snd1] one-shot 3D #%u buffer %08x (host %u, %s, %u bytes) at %.0f %.0f %.0f (set %d ms ago), listener %.0f %.0f %.0f, distance %.0f m, min/max %.1f/%.1f mode %d, game volume %d, host volume %d (attenuation %d)\n",
        ns, o, HB(o), a_buf_kind(HB(o)), R32(o + 20), q[0], q[1], q[2], lt ? (int)((uint32_t)(t / 1000000ull) - lt) : -1, lis_pos[0], lis_pos[1], lis_pos[2], dist, mn, mx, mode, (int32_t)R32(o + 64), vol, att);
    else { char cs[96]; guest_callers(snd_cpu, cs, sizeof cs);
        fprintf(stderr, "[snd2d] one-shot 2D #%u buffer %08x (host %u, %u bytes, %u Hz %u ch), game volume %d, pan %d, called from%s\n", ns, o, HB(o), R32(o + 20), R32(o + 28), R16(o + 26), (int32_t)R32(o + 64), (int32_t)R32(o + 68), cs); }
}
DEF(dsb_Play) { uint32_t o = ARG(0); pos2d_play(o); if (HB(o) && sx_from(C)) { if (!sx_marked(o)) { if (sx_nb < 64) sx_buf[sx_nb++] = o; else sx_buf[sx_lines % 64] = o; } sx_info(o, "Play", C, ARG(3) & 1); } uint64_t t = ds_ns(); if (R32(o + 48) && R32(o + 92)) W32(o + 124, R32(o + 124) + 1);
    if (!(ARG(3) & 1) && HB(o)) { static uint32_t ns, nf, n2; int is3 = a_buf_is3d(HB(o));
        if (is3) { float q[3]; memcpy(q, GP(o + 108), 12); float dx = q[0] - lis_pos[0], dy = q[1] - lis_pos[1], dz = q[2] - lis_pos[2];
            if (ns < 40) snd_loud(o, ++ns, 1, t); else if (nf < 60 && dx * dx + dy * dy + dz * dz > 120.f * 120.f) { snd_loud(o, 1000 + ++nf, 1, t); } }
        else { /* c414: up to 3 lines per sample size, 150 in all */
            static uint32_t szs[64], cnt[64]; static int nsz; uint32_t b = R32(o + 20); int i; for (i = 0; i < nsz && szs[i] != b; i++) {}
            if (i == nsz && nsz < 64) { szs[nsz] = b; cnt[nsz++] = 0; }
            if (i < 64 && cnt[i] < 3 && n2 < 150) { cnt[i]++; snd_cpu = C; snd_loud(o, ++n2, 0, t); snd_cpu = 0; } } }
    if ((ARG(3) & 1) && !R32(o + 48) && !R32(o + 92) && HB(o) && a_buf_is3d(HB(o))) { static uint32_t nl; if (nl < 200) { nl++; W32(o + 92, nl); W32(o + 84, 0); W32(o + 120, 0); W32(o + 124, 0); W32(o + 88, (uint32_t)(t / 1000000ull));
        char ls[200]; loud_str(o, ls, sizeof ls); fprintf(stderr, "[sndloop] #%u buffer %08x (host %u, %s) looping 3D sound started: %s\n", nl, o, HB(o), a_buf_kind(HB(o)), ls); } } W32(o + 56, (uint32_t)t); W32(o + 60, (uint32_t)(t >> 32)); W32(o + 48, 1); W32(o + 52, ARG(3) & 1);
    if (HB(o)) { a_buf_play(HB(o), ARG(3) & 1); st_ds_play++; }
    audio_cue_trace(C, "play", o, ARG(3) & 1);
    if (st_ds_play % 1000 == 1 && HB(o)) fprintf(stderr, "[ds] sound plays %u, buffers created %u, duplicated %u; 3D position updates immediate %u deferred %u, listener commits %u\n", st_ds_play, st_ds_new, st_ds_dup, st3_imm, st3_def, st3_commit);
    RET_STD(4, DS_OK); }
DEF(dsb_Stop) { audio_cue_trace(C, "stop", ARG(0), 0); if (sx_marked(ARG(0))) sx_info(ARG(0), "Stop", 0, 0); loop_end(ARG(0), "stopped"); W32(ARG(0) + 48, 0); if (HB(ARG(0))) a_buf_stop(HB(ARG(0))); RET_STD(1, DS_OK); }
DEF(dsb_SetCurrentPosition) { if (HB(ARG(0))) a_buf_setpos(HB(ARG(0)), ARG(1)); RET_STD(2, DS_OK); }
DEF(dsb_SetFormat) { memcpy(GP(ARG(0) + 24), GP(ARG(1)), 18); if (R32(ARG(0) + 76)) a_primary_format(GP(ARG(1))); RET_STD(2, DS_OK); }
DEF(dsb_SetVolume) { W32(ARG(0) + 64, ARG(1)); if (HB(ARG(0))) a_buf_vol(HB(ARG(0)), (int32_t)ARG(1)); if (R16(ARG(0)+26)==2 && R32(ARG(0)+20)>=262144u) audio_cue_trace(C, "volume", ARG(0), (int32_t)ARG(1)); RET_STD(2, DS_OK); }
DEF(dsb_SetPan) { W32(ARG(0) + 68, ARG(1)); if (HB(ARG(0))) a_buf_pan(HB(ARG(0)), (int32_t)ARG(1)); RET_STD(2, DS_OK); }
DEF(dsb_SetFrequency) { W32(ARG(0) + 72, ARG(1) ? ARG(1) : R32(ARG(0) + 28)); if (HB(ARG(0))) a_buf_freq(HB(ARG(0)), ARG(1)); RET_STD(2, DS_OK); }
DEF(dsb_Restore) { RET_STD(1, DS_OK); }
/* IDirectSound3DBuffer (object +16 = its sound buffer) */
static uint32_t d3h(uint32_t o) { uint32_t s = R32(o + 16); return (s && R32(s + 8) == IF_DSB) ? HB(s) : 0; }
/* c385: trace of looping sounds (first 60): start, position updates, stop - to find loops that are never moved or stopped.
   buffer extra +84 position updates, +88 start ms, +92 trace number */
static void loop_pos3(uint32_t o3, const float *p, uint32_t deferred) { uint32_t s = R32(o3 + 16); if (deferred) st3_def++; else st3_imm++;
    if (s && R32(s + 8) == IF_DSB && p && !R32(s + 92)) { memcpy(GP(s + 108), p, 12); W32(s + 128, (uint32_t)(ds_ns() / 1000000ull)); }   /* c396: last position of any 3D buffer */
    if (!(s && R32(s + 8) == IF_DSB && R32(s + 92))) return; uint32_t n = R32(s + 84); W32(s + 84, n + 1);
    if (p) { if (!n) memcpy(GP(s + 96), p, 12); memcpy(GP(s + 108), p, 12); } if (deferred) W32(s + 120, R32(s + 120) + 1); }
static void loop_pos(uint32_t o3) { (void)o3; }
static void loud_str(uint32_t o, char *out, size_t n);
static void loop_end(uint32_t o, const char *how) { uint32_t n = R32(o + 92); if (!n || !R32(o + 48)) return;
    { char ls[200]; loud_str(o, ls, sizeof ls); fprintf(stderr, "[sndloop] #%u at the end: %s\n", n, ls); }
    W32(o + 92, 0);
    float a[3], b[3]; memcpy(a, GP(o + 96), 12); memcpy(b, GP(o + 108), 12);
    fprintf(stderr, "[sndloop] #%u buffer %08x (host %u, %s) %s after %u ms, %u position updates (%u deferred), first %.0f %.0f %.0f last %.0f %.0f %.0f, listener %.0f %.0f %.0f, %u replays\n",
        n, o, HB(o), a_buf_kind(HB(o)), how, (uint32_t)(ds_ns() / 1000000ull) - R32(o + 88), R32(o + 84), R32(o + 120), a[0], a[1], a[2], b[0], b[1], b[2], lis_pos[0], lis_pos[1], lis_pos[2], R32(o + 124)); }
/* c415: a NaN in a 3D position made DirectSound play the sound as if at the listener (building pulse loops heard as the
   player's own: [sndloop] "nan m away"). NaN / inf components are replaced by the buffer's last valid position; with none,
   the sound is placed far away (silent). Velocity NaN -> 0. MW4X64_NANPOS=0 = off. */
static int nanpos_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("MW4X64_NANPOS"); v = !(e && *e == '0'); } return v; }
static void pos_fix(CPU *C, uint32_t o3, float *v, int what) {
    if (!nanpos_on() || (isfinite(v[0]) && isfinite(v[1]) && isfinite(v[2]))) {
        if (what == 0) { uint32_t s = R32(o3 + 16); if (s && R32(s + 8) == IF_DSB) memcpy(GP(s + 132), v, 12); }   /* c415: last valid position at +132..+143 (object = 16 + DSB_EXTRA bytes) */
        return; }
    static int nlog; float in[3] = {v[0], v[1], v[2]};
    if (what == 1) { v[0] = v[1] = v[2] = 0; }
    else { uint32_t s = R32(o3 + 16); float lv[3] = {NAN, NAN, NAN}; if (s && R32(s + 8) == IF_DSB) memcpy(lv, GP(s + 132), 12);
        if (isfinite(lv[0]) && isfinite(lv[1]) && isfinite(lv[2]) && (lv[0] != 0 || lv[1] != 0 || lv[2] != 0)) memcpy(v, lv, 12);
        else { v[0] = lis_pos[0] + 100000.0f; v[1] = lis_pos[1]; v[2] = lis_pos[2]; } }
    if (nlog < 40) { char cs[96]; guest_callers(C, cs, sizeof cs); nlog++;
        fprintf(stderr, "[nanpos] 3D %s %.1f %.1f %.1f on %08x -> %.1f %.1f %.1f, called from%s\n", what == 1 ? "velocity" : "position", in[0], in[1], in[2], o3, v[0], v[1], v[2], cs); }
}
static void d3v(CPU *C, int what, int nf) { float v[3] = {0, 0, 0}; for (int k = 0; k < nf; k++) v[k] = ds_f(ARG(1 + k)); if (what <= 1) pos_fix(C, ARG(0), v, what); if (what == 0) loop_pos3(ARG(0), v, ARG(1 + nf)); { static const char *nm[] = {"SetPosition", "SetVelocity", "SetMinDistance", "SetMaxDistance", "?", "?", "SetConeOrientation"}; if (what != 1) sx_call(ARG(0), nm[what], v, nf, ARG(1 + nf)); } a_3d(d3h(ARG(0)), what, v, ARG(1 + nf)); }
DEF(ds3_SetPosition) { d3v(C, 0, 3); RET_STD(5, DS_OK); }
DEF(ds3_SetVelocity) { d3v(C, 1, 3); RET_STD(5, DS_OK); }
DEF(ds3_SetConeOrientation) { d3v(C, 6, 3); RET_STD(5, DS_OK); }
DEF(ds3_SetMinDistance) { d3v(C, 2, 1); RET_STD(3, DS_OK); }
DEF(ds3_SetMaxDistance) { d3v(C, 3, 1); RET_STD(3, DS_OK); }
DEF(ds3_SetMode) { float v = (float)ARG(1); sx_call(ARG(0), "SetMode", &v, 1, ARG(2)); a_3d(d3h(ARG(0)), 4, &v, ARG(2)); RET_STD(3, DS_OK); }
DEF(ds3_SetConeOutsideVolume) { float v = (float)(int32_t)ARG(1); a_3d(d3h(ARG(0)), 7, &v, ARG(2)); RET_STD(3, DS_OK); }
DEF(ds3_SetConeAngles) { float v[2] = {(float)ARG(1), (float)ARG(2)}; a_3d(d3h(ARG(0)), 5, v, ARG(3)); RET_STD(4, DS_OK); }
DEF(ds3_SetAllParameters) { float v[16]; memcpy(v, GP(ARG(1)), 64); pos_fix(C, ARG(0), v + 1, 0); pos_fix(C, ARG(0), v + 4, 1); { float w[5] = {v[1], v[2], v[3], v[13], v[14]}; float m = (float)R32(ARG(1) + 60); float w2[6] = {w[0], w[1], w[2], w[3], w[4], m}; sx_call(ARG(0), "SetAllParameters pos/min/max/mode", w2, 6, ARG(2)); } loop_pos3(ARG(0), v + 1, ARG(2)); a_3d(d3h(ARG(0)), 8, v, ARG(2)); RET_STD(3, DS_OK); }
DEF(ds3_GetAllParameters) { uint8_t b[64]; if (a_3d_get(d3h(ARG(0)), b)) memcpy(GP(ARG(1)) + 4, b + 4, 60); else memset(GP(ARG(1)) + 4, 0, 60); RET_STD(2, DS_OK); }
/* IDirectSound3DListener */
static void lsv(CPU *C, int what, int nf) { float v[6] = {0}; for (int k = 0; k < nf; k++) v[k] = ds_f(ARG(1 + k)); a_lis(what, v, ARG(1 + nf)); }
DEF(ds3l_SetPosition) { lis_pos[0] = ds_f(ARG(1)); lis_pos[1] = ds_f(ARG(2)); lis_pos[2] = ds_f(ARG(3)); lsv(C, 0, 3); RET_STD(5, DS_OK); }
DEF(ds3l_SetVelocity) { lsv(C, 1, 3); RET_STD(5, DS_OK); }
DEF(ds3l_SetOrientation) { lsv(C, 2, 6); RET_STD(8, DS_OK); }
DEF(ds3l_SetDistanceFactor) { lsv(C, 3, 1); RET_STD(3, DS_OK); }
DEF(ds3l_SetDopplerFactor) { lsv(C, 4, 1); RET_STD(3, DS_OK); }
DEF(ds3l_SetRolloffFactor) { lsv(C, 5, 1); RET_STD(3, DS_OK); }
DEF(ds3l_Commit) { st3_commit++; if (pos2d_on()) ch_scan((uint32_t)(ds_ns() / 1000000ull)); a_lis(6, NULL, 0); RET_STD(1, DS_OK); }
DEF(ds3l_SetAllParameters) { float v[16]; memcpy(v, GP(ARG(1)), 64); memcpy(lis_pos, v + 1, 12); a_lis(7, v, ARG(2)); RET_STD(3, DS_OK); }
DEF(ds3l_GetAllParameters) { uint8_t b[64]; if (a_lis_get(b)) memcpy(GP(ARG(1)) + 4, b + 4, 60); else memset(GP(ARG(1)) + 4, 0, 60); RET_STD(2, DS_OK); }
static void ds_setup(void) {
    static int done; if (done) return; done = 1; com_setup();
    M(IF_DS, "SetCooperativeLevel", ds_SetCooperativeLevel); M(IF_DS, "GetCaps", ds_GetCaps); M(IF_DS, "CreateSoundBuffer", ds_CreateSoundBuffer);
    M(IF_DS, "DuplicateSoundBuffer", ds_DuplicateSoundBuffer); M(IF_DS, "GetSpeakerConfig", ds_GetSpeakerConfig); M(IF_DS, "SetSpeakerConfig", ds_SetSpeakerConfig);
    M(IF_DS, "Compact", ds_Compact);
#define B(n) M(IF_DSB, #n, dsb_##n)
    B(GetCaps); B(GetCurrentPosition); B(GetFormat); B(GetVolume); B(GetPan); B(GetFrequency); B(GetStatus); B(Lock); B(Unlock); B(Play); B(Stop);
    B(SetCurrentPosition); B(SetFormat); B(SetVolume); B(SetPan); B(SetFrequency); B(Restore);
#define B3(n) M(IF_DS3DB, #n, ds3_##n)
    B3(SetPosition); B3(SetVelocity); B3(SetConeOrientation); B3(SetMinDistance); B3(SetMaxDistance); B3(SetMode); B3(SetConeOutsideVolume);
    B3(SetConeAngles); B3(SetAllParameters); B3(GetAllParameters);
#define L3(n) M(IF_DS3DL, #n, ds3l_##n)
    L3(SetPosition); L3(SetVelocity); L3(SetOrientation); L3(SetDistanceFactor); L3(SetDopplerFactor); L3(SetRolloffFactor);
    M(IF_DS3DL, "CommitDeferredSettings", ds3l_Commit); L3(SetAllParameters); L3(GetAllParameters);
}
DEF(x_DirectSoundCreate) { ds_setup(); a_init(); uint32_t o = com_new(IF_DS, 16); W32(ARG(1), o); fprintf(stderr, "[ds] DirectSoundCreate -> %08x\n", o); RET_STD(3, DS_OK); }
DEF(x_DirectSoundEnumerateA) { uint32_t cb = ARG(0), ctx = ARG(1); gcall(C, cb, 4, 0, rtdata_str("Primary Sound Driver"), rtdata_str(""), ctx); RET_STD(2, DS_OK); }
/* Intel JPEG library: report failure for reads (JPEG textures/screens unavailable in this headless build) */
DEF(j_ijlInit) { RET_STD(1, 0); }
DEF(j_ijlFree) { RET_STD(1, 0); }
DEF(j_ijlRead) { fprintf(stderr, "[ijl] ijlRead - not available\n"); RET_STD(2, (uint32_t)-1); }
DEF(j_ijlWrite) { RET_STD(2, (uint32_t)-1); }
#define DSOUND_EXPORTS {"dsound.dll", "DirectSoundCreate", x_DirectSoundCreate}, {"dsound.dll", "DirectSoundEnumerateA", x_DirectSoundEnumerateA}, \
    {"ijl10.dll", "ijlInit", j_ijlInit}, {"ijl10.dll", "ijlFree", j_ijlFree}, {"ijl10.dll", "ijlRead", j_ijlRead}, {"ijl10.dll", "ijlWrite", j_ijlWrite},
