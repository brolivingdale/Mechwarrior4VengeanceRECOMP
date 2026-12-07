/* DirectShow multimedia streaming (intro/briefing movies, menu backgrounds) */
#define MS_S_ENDOFSTREAM 0x00040003u
static uint32_t g_amms_event;
uint32_t host_create_event(int manual, int signaled);
/* c376: real playback. The multimedia stream object (IF_AMMS, extra 48): +20 fake-frame flag (no movie), +24 movie
   handle (movie.c), +28 end-of-stream event, +32 end reported to the filter graph, +36 last surface written.
   Video and sound are decoded on the host (pl_mpeg); each IDirectDrawStreamSample::Update paces itself to the movie
   clock and writes the current picture into the sample's surface in the surface's pixel format. */
#include "movie.h"
static int am_ok(uint32_t am) { return am && R32(am + 8) == IF_AMMS; }
static int am_mv(uint32_t am) { return am_ok(am) ? (int)R32(am + 24) : 0; }
static uint32_t am_event(uint32_t am) { if (!am_ok(am)) { if (!g_amms_event) g_amms_event = host_create_event(1, 1); return g_amms_event; }
    if (!R32(am + 28)) W32(am + 28, host_create_event(1, am_mv(am) ? 0 : 1)); return R32(am + 28); }
static void am_ended(uint32_t am) { if (am_ok(am)) { host_set_event(am_event(am)); } }
DEF(am_Initialize) { RET_STD(4, 0); }
DEF(am_AddMediaStream) { if (ARG(4)) W32(ARG(4), 0); RET_STD(5, 0); }
/* c504: the Vengeance intro Gameopen.mpg is 480x272; the opening cinema script blits it 1:1 (scale ignored) -> it filled only
   the top-left 60 %. Its sample surface is remembered and its screen Blt is fitted to the whole screen surface
   (render_glue.inc). Only movies named Gameopen*.mpg. MW4X64_INTROFIT=0 = off. */
uint32_t host_mv_full_surf; static uint32_t mv_full_am;
DEF(am_OpenFile) { char fn[260]; uint32_t w = ARG(1); int i; for (i = 0; i < 259 && R16(w + 2 * i); i++) fn[i] = (char)R16(w + 2 * i); fn[i] = 0;
    uint32_t am = ARG(0); if (am_mv(am)) { mv_close(am_mv(am)); W32(am + 24, 0); }
    const char *e = getenv("MW4X64_MOVIES"); int h = (e && *e == '0') ? 0 : mv_open(host_path(fn));
    W32(am + 24, (uint32_t)h); W32(am + 32, 0);
    if (R32(am + 28)) { extern void host_reset_event(uint32_t); if (h) host_reset_event(R32(am + 28)); else host_set_event(R32(am + 28)); }
    if (!h) fprintf(stderr, "[movie] OpenFile(%s) - not played (%s)\n", fn, e && *e == '0' ? "MW4X64_MOVIES=0" : "could not decode");
    { const char *b = strrchr(fn, '\\'); const char *b2 = strrchr(fn, '/'); if (b2 > b) b = b2; b = b ? b + 1 : fn; const char *ie = getenv("MW4X64_INTROFIT");
      if (h && !(ie && *ie == '0') && !_strnicmp(b, "gameopen", 8)) { mv_full_am = am; fprintf(stderr, "[movie] %s: fitted to the whole screen (c504)\n", b); } else if (am == mv_full_am) { mv_full_am = 0; host_mv_full_surf = 0; } }
    RET_STD(3, 0); }
DEF(am_GetMediaStream) { uint32_t s = com_new(IF_DDMS, 16); W32(s + 16, ARG(0));   /* stream -> its multimedia stream */ W32(ARG(2), s); RET_STD(3, 0); }
DEF(am_SetState) { int h = am_mv(ARG(0)); if (h) mv_run(h, ARG(1) == 1); RET_STD(2, 0); }
DEF(am_GetState) { int h = am_mv(ARG(0)); W32(ARG(1), (h && !mv_ended(h) && mv_time(h) > 0) ? 1 : 0); RET_STD(2, 0); }
DEF(am_GetTime) { int h = am_mv(ARG(0)); W64(ARG(1), h ? (uint64_t)(mv_time(h) * 1e7) : 0); RET_STD(2, 0); }
DEF(am_GetDuration) { int h = am_mv(ARG(0)); int w, hh; double fps, dur; mv_info(h, &w, &hh, &fps, &dur); W64(ARG(1), h ? (uint64_t)(dur * 1e7) : 0); RET_STD(2, h ? 0 : 1); }
DEF(am_Seek) { uint32_t am = ARG(0); W32(am + 20, 0); int h = am_mv(am);
    if (h) { mv_rewind(h); W32(am + 32, 0); { extern void host_reset_event(uint32_t); host_reset_event(am_event(am)); } }   /* looping movies (menu backgrounds) rewind */
    RET_STD(3, 0); }
DEF(am_GetEndOfStreamEventHandle) { W32(ARG(1), am_event(ARG(0))); RET_STD(2, 0); }
DEF(ms_GetFormat) { uint32_t am = R32(ARG(0) + 16); int h = am_mv(am), mw = 320, mh = 240; double fps, dur; if (h) mv_info(h, &mw, &mh, &fps, &dur);
    for (int k = 0; k < 2; k++) { uint32_t d = ARG(k == 0 ? 1 : 3); if (!d) continue; uint32_t sz = R32(d) ? R32(d) : 124;
        memset(GP(d) + 4, 0, sz - 4); W32(d + 4, 0x1007); W32(d + 8, (uint32_t)mh); W32(d + 12, (uint32_t)mw); pf_screen(d + 72); W32(d + 104, 0x40); }
    if (ARG(2)) W32(ARG(2), 0); if (ARG(4)) W32(ARG(4), 0); RET_STD(5, 0); }
DEF(ms_SetFormat) { RET_STD(3, 0); }
DEF(ms_CreateSample) { uint32_t smp = com_new(IF_DDSS, 40); W32(smp + 16, ARG(1)); W32(smp + 20, R32(ARG(0) + 16)); if (ARG(1) && mv_full_am && R32(ARG(0) + 16) == mv_full_am) host_mv_full_surf = ARG(1);   /* c504 */
    if (ARG(2)) { W32(smp + 24, 1); memcpy(GP(smp + 28), GP(ARG(2)), 16); }   /* c380: the sample's rectangle (the picture goes there 1:1) */ if (ARG(1)) { W32(ARG(1) + 4, R32(ARG(1) + 4) + 1); sref("sample+", ARG(1), R32(C->esp)); } W32(ARG(4), smp); RET_STD(5, 0); }
DEF(ms_GetTimePerFrame) { int h = am_mv(R32(ARG(0) + 16)); int w, hh; double fps = 30, dur; if (h) mv_info(h, &w, &hh, &fps, &dur); W64(ARG(1), (uint64_t)(1e7 / (fps > 1 ? fps : 30))); RET_STD(2, 0); }
/* without a movie: each (re)start shows one blank frame, then reports end of stream (the old behaviour) */
static uint32_t fake_frame(uint32_t smp) { uint32_t am = R32(smp + 20); if (!am_ok(am)) return MS_S_ENDOFSTREAM;
    if (R32(am + 20)) return MS_S_ENDOFSTREAM; W32(am + 20, 1); return 0; }
static uint8_t *mv_rgba; static size_t mv_cap;
static void mv_to_surface(uint32_t s, const uint8_t *rgba, int mw, int mh, const int32_t *rc) {   /* c380: 1:1 into the sample rectangle (scaled only if it is a different size), in the surface format */
    int bytes, sh[3], bt[3]; if (!s || R32(s + 8) != IF_DDS7 || !R32(s + S_MEM) || !surf_fmt(s, &bytes, sh, bt)) return;
    int sw = (int)R32(s + S_DESC + 12), shh = (int)R32(s + S_DESC + 8), pitch = (int)R32(s + S_DESC + 16); uint32_t mem = R32(s + S_MEM); if (sw <= 0 || shh <= 0) return;
    int x0 = 0, y0 = 0, w = mw, h = mh;
    if (rc) { x0 = rc[0]; y0 = rc[1]; w = rc[2] - rc[0]; h = rc[3] - rc[1]; }
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x0 + w > sw) w = sw - x0; if (y0 + h > shh) h = shh - y0; if (w <= 0 || h <= 0) return;
    if (!rc) { if (w > mw) w = mw; if (h > mh) h = mh; }
    uint32_t am = R32(s + S_DESC + 72 + 28) & ((R32(s + S_DESC + 72 + 4) & 1) ? 0xffffffffu : 0); int ash = 0, abt = 0; mask_info(am, &ash, &abt);
    int full_w = rc ? w : mw, full_h = rc ? h : mh;   /* source scale: picture size -> rectangle size */
    for (int y = 0; y < h; y++) { uint8_t *p = GP(mem + (uint32_t)(y + y0) * pitch) + (size_t)x0 * bytes; const uint8_t *row = rgba + (size_t)(y * mh / full_h) * mw * 4;
        for (int x = 0; x < w; x++, p += bytes) { const uint8_t *q = row + (size_t)(x * mw / full_w) * 4; uint32_t v = 0; uint32_t ch[4] = {q[0], q[1], q[2], 255};
            for (int k = 0; k < 3; k++) v |= (bt[k] >= 8 ? ch[k] << (bt[k] - 8) : ch[k] >> (8 - bt[k])) << sh[k];
            if (abt) v |= (abt >= 8 ? ch[3] << (abt - 8) : ch[3] >> (8 - abt)) << ash;
            if (bytes == 2) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); } else if (bytes == 3) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); } else *(uint32_t *)p = v; } }
    surf_dirty(s);
}
DEF(ss_Update) { uint32_t smp = ARG(0), am = R32(smp + 20); int h = am_mv(am);
    if (!h) RET_STD(5, fake_frame(smp));
    int mw, mh; double fps, dur; mv_info(h, &mw, &mh, &fps, &dur);
    size_t need = (size_t)mw * mh * 4; if (need > mv_cap) { free(mv_rgba); mv_rgba = malloc(need); mv_cap = mv_rgba ? need : 0; } if (!mv_rgba) RET_STD(5, MS_S_ENDOFSTREAM);
    int r = mv_update(h, mv_rgba, 0);   /* c377: no waiting for the next movie frame (kept the menus at 30 fps); the frame cap paces */
    if (r < 0) { am_ended(am); RET_STD(5, MS_S_ENDOFSTREAM); }
    if (r > 0) mv_to_surface(R32(smp + 16), mv_rgba, mw, mh, R32(smp + 24) ? (const int32_t *)GP(smp + 28) : NULL);
    if ((ARG(1) & 1) && ARG(2)) host_set_event(ARG(2));   /* SSUPDATE_ASYNC with an event: done already */
    RET_STD(5, 0); }
DEF(ss_CompletionStatus) { uint32_t am = R32(ARG(0) + 20); int h = am_mv(am);
    if (h) RET_STD(3, mv_ended(h) ? MS_S_ENDOFSTREAM : 0);
    RET_STD(3, (am_ok(am) && !R32(am + 20)) ? 0 : MS_S_ENDOFSTREAM); }
DEF(ss_GetSampleTimes) { int h = am_mv(R32(ARG(0) + 20)); uint64_t t = h ? (uint64_t)(mv_time(h) * 1e7) : 0;
    if (ARG(1)) W64(ARG(1), t); if (ARG(2)) W64(ARG(2), t + 333333); if (ARG(3)) W64(ARG(3), t); RET_STD(4, 0); }
DEF(ss_GetSurface) { uint32_t s = R32(ARG(0) + 16); int h = am_mv(R32(ARG(0) + 20)), mw = 320, mh = 240; double fps, dur; if (h) mv_info(h, &mw, &mh, &fps, &dur);
    if (ARG(1)) { W32(ARG(1), s); if (s) W32(s + 4, R32(s + 4) + 1); } if (ARG(2)) { W32(ARG(2), 0); W32(ARG(2) + 4, 0); W32(ARG(2) + 8, (uint32_t)mw); W32(ARG(2) + 12, (uint32_t)mh); } RET_STD(3, 0); }
DEF(am_GetFilterGraph) { uint32_t g = com_new(IF_FG, 16); W32(g + 20, ARG(0)); W32(ARG(1), g); fprintf(stderr, "[movie] GetFilterGraph -> graph %08x\n", g); RET_STD(2, 0); }
/* filter-graph side (objects carry their multimedia stream at +20) */
static int fg_mv(uint32_t o) { return am_mv(R32(o + 20)); }
DEF(mc_GetState) { int h = fg_mv(ARG(0)); if (ARG(2)) W32(ARG(2), (h && !mv_ended(h)) ? 2 : 0); RET_STD(3, 0); }   /* State_Running / State_Stopped */
DEF(mc_Run) { int h = fg_mv(ARG(0)); if (h) mv_run(h, 1); RET_STD(1, 0); }
DEF(mc_Pause) { int h = fg_mv(ARG(0)); if (h) mv_run(h, 0); RET_STD(1, 0); }
DEF(mc_Stop) { int h = fg_mv(ARG(0)); if (h) mv_run(h, 0); RET_STD(1, 0); }
DEF(me_GetEventHandle) { W32(ARG(1), am_event(R32(ARG(0) + 20))); RET_STD(2, 0); }
DEF(me_GetEvent) { uint32_t o = ARG(0); int h = fg_mv(o);
    if (h && !mv_ended(h)) RET_STD(5, 0x80004004u);                                   /* E_ABORT: nothing yet */
    if (R32(o + 16)) { RET_STD(5, 0x80004004u); }
    W32(o + 16, 1); if (ARG(1)) W32(ARG(1), 1); if (ARG(2)) W32(ARG(2), 0); if (ARG(3)) W32(ARG(3), 0); RET_STD(5, 0); }   /* EC_COMPLETE */
DEF(me_WaitForCompletion) { int h = fg_mv(ARG(0)); if (h && !mv_ended(h)) { RET_STD(3, 0x80040069u); }   /* VFW_E_WRONG_STATE-like timeout */
    if (ARG(2)) W32(ARG(2), 1); RET_STD(3, 0); }
static void put_double(uint32_t a, double v) { if (a) memcpy(GP(a), &v, 8); }
DEF(mp_get0) { put_double(ARG(1), 0.0); RET_STD(2, 0); }
DEF(mp_getDur) { int h = fg_mv(ARG(0)); int w, hh; double fps, dur = 0; if (h) mv_info(h, &w, &hh, &fps, &dur); put_double(ARG(1), dur); RET_STD(2, 0); }
DEF(mp_getPos) { int h = fg_mv(ARG(0)); put_double(ARG(1), h ? mv_time(h) : 0.0); RET_STD(2, 0); }
DEF(mp_getRate) { put_double(ARG(1), 1.0); RET_STD(2, 0); }
DEF(ba_put_Volume) { int h = fg_mv(ARG(0)); if (h) mv_volume(h, (int32_t)ARG(1)); RET_STD(2, 0); }
static void am_setup(void) {
    static int done; if (done) return; done = 1; com_setup();
    M(IF_AMMS, "Initialize", am_Initialize); M(IF_AMMS, "AddMediaStream", am_AddMediaStream); M(IF_AMMS, "OpenFile", am_OpenFile);
    M(IF_AMMS, "GetMediaStream", am_GetMediaStream); M(IF_AMMS, "SetState", am_SetState); M(IF_AMMS, "GetState", am_GetState);
    M(IF_AMMS, "GetTime", am_GetTime); M(IF_AMMS, "GetDuration", am_GetDuration); M(IF_AMMS, "Seek", am_Seek);
    M(IF_AMMS, "GetEndOfStreamEventHandle", am_GetEndOfStreamEventHandle); M(IF_AMMS, "GetFilterGraph", am_GetFilterGraph);
    M(IF_MCTL, "GetState", mc_GetState); M(IF_MCTL, "Run", mc_Run); M(IF_MCTL, "Pause", mc_Pause); M(IF_MCTL, "Stop", mc_Stop);
    M(IF_MEV, "GetEventHandle", me_GetEventHandle); M(IF_MEV, "GetEvent", me_GetEvent); M(IF_BAUD, "put_Volume", ba_put_Volume);
    M(IF_MEV, "WaitForCompletion", me_WaitForCompletion); M(IF_MPOS, "get_Duration", mp_getDur); M(IF_MPOS, "get_CurrentPosition", mp_getPos);
    M(IF_MPOS, "get_StopTime", mp_get0); M(IF_MPOS, "get_PrerollTime", mp_get0); M(IF_MPOS, "get_Rate", mp_getRate);
    M(IF_DDMS, "GetFormat", ms_GetFormat); M(IF_DDMS, "SetFormat", ms_SetFormat); M(IF_DDMS, "CreateSample", ms_CreateSample);
    M(IF_DDMS, "GetTimePerFrame", ms_GetTimePerFrame);
    M(IF_DDSS, "Update", ss_Update); M(IF_DDSS, "CompletionStatus", ss_CompletionStatus); M(IF_DDSS, "GetSurface", ss_GetSurface); M(IF_DDSS, "GetSampleTimes", ss_GetSampleTimes);
}
