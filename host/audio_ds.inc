/* c372: Windows sound output through the real (64-bit) DirectSound (c416: the fallback backend, MW4X64_MIXER=0; included by audio_win.c,
   functions renamed dsx_a_*). See audio.h. MW4X64_SOUND=0 turns sound off. */
#define COBJMACROS

#include <windows.h>
#include <mmsystem.h>
#include <dsound.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "audio.h"

#define NBUF 8192
#include <math.h>
/* emu: 3D buffer whose sample is stereo (DirectSound 3D needs mono): distance attenuation and panning are computed here
   from the same 3D parameters (c373) - before, such sounds played at full volume wherever they were */
typedef struct { int emu; float pos[3], mn, mx; int mode; int32_t vol; int pmask; float ppos[3], pmn, pmx; int pmode; } Emu3D;   /* c405: p* = deferred settings, applied at the listener commit */
static struct { IDirectSoundBuffer *b; IDirectSound3DBuffer *b3; Emu3D e; } bufs[NBUF];
static struct { float pos[3], front[3], top[3], rolloff, dist; } L = {{0, 0, 0}, {0, 0, 1}, {0, 1, 0}, 1, 1};
static uint32_t n3d_real, n3d_emu;
static IDirectSound8 *ds; static IDirectSoundBuffer *prim; static IDirectSound3DListener *lis;
static CRITICAL_SECTION lk; static int state;   /* 0 not tried, 1 running, -1 off */
static uint32_t live, peak, fails;

static void wfx_from(WAVEFORMATEX *w, const void *p) {
    const uint8_t *b = (const uint8_t *)p; memset(w, 0, sizeof *w);
    memcpy(&w->wFormatTag, b, 2); memcpy(&w->nChannels, b + 2, 2); memcpy(&w->nSamplesPerSec, b + 4, 4); memcpy(&w->nAvgBytesPerSec, b + 8, 4);
    memcpy(&w->nBlockAlign, b + 12, 2); memcpy(&w->wBitsPerSample, b + 14, 2); w->cbSize = 0;
}
int dsx_a_init(void) {
    if (state) return state > 0;
    const char *e = getenv("MW4X64_SOUND"); if (e && *e == '0') { state = -1; fprintf(stderr, "[sound] off (MW4X64_SOUND=0)\n"); return 0; }
    InitializeCriticalSection(&lk);
    HRESULT hr = DirectSoundCreate8(NULL, &ds, NULL);
    if (FAILED(hr)) { state = -1; fprintf(stderr, "[sound] DirectSoundCreate8 failed %08lx - no sound\n", (unsigned long)hr); return 0; }
    hr = IDirectSound8_SetCooperativeLevel(ds, GetDesktopWindow(), DSSCL_PRIORITY);
    if (FAILED(hr)) IDirectSound8_SetCooperativeLevel(ds, GetDesktopWindow(), DSSCL_NORMAL);
    DSBUFFERDESC d = {0}; d.dwSize = sizeof d; d.dwFlags = DSBCAPS_PRIMARYBUFFER | DSBCAPS_CTRL3D | DSBCAPS_CTRLVOLUME;
    if (SUCCEEDED(IDirectSound8_CreateSoundBuffer(ds, &d, &prim, NULL))) {
        WAVEFORMATEX w = {WAVE_FORMAT_PCM, 2, 44100, 44100 * 4, 4, 16, 0}; IDirectSoundBuffer_SetFormat(prim, &w);
        IDirectSoundBuffer_QueryInterface(prim, &IID_IDirectSound3DListener, (void **)&lis);
    }
    state = 1; fprintf(stderr, "[sound] DirectSound output on (primary %s, 3D listener %s; MW4X64_SOUND=0 turns sound off)\n", prim ? "ok" : "missing", lis ? "ok" : "missing");
    return 1;
}
static void emu_apply(uint32_t i) {     /* volume = game volume + distance attenuation, pan from the listener's right vector */
    Emu3D *e = &bufs[i].e; if (!e->emu || !bufs[i].b) return;
    int32_t att = 0, pan = 0;
    if (e->mode != 2) {                   /* DS3DMODE_DISABLE */
        float d[3];
        for (int k = 0; k < 3; k++) d[k] = e->mode == 1 ? e->pos[k] : e->pos[k] - L.pos[k];   /* 1 = head-relative */
        float dist = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]), mn = e->mn > 0 ? e->mn : 1, mx = e->mx > mn ? e->mx : mn;
        if (dist > mn) { float dd = dist < mx ? dist : mx; att = (int32_t)(-2000.0f * log10f(dd / mn) * (L.rolloff > 0 ? L.rolloff : 0));
            /* c397: beyond the max distance DirectSound keeps the volume; the game's weapon sounds use 10/100 m, so pulse
               bolts 200-500 m away stayed at -20 dB. Emulated sounds now keep falling off past the max distance
               (MW4X64_SND_FAR dB per doubling, default 12; 0 = DirectSound behaviour). */
            static float fardb = -1; if (fardb < 0) { const char *ev = getenv("MW4X64_SND_FAR"); fardb = ev ? (float)atof(ev) : 0.0f;   /* c407: default 0 = DirectSound behaviour */ if (fardb < 0) fardb = 0; }
            if (dist > mx && fardb > 0) att += (int32_t)(-100.0f * fardb * log2f(dist / mx)); }
        if (dist > 1e-3f) {
            float r[3] = {L.top[1] * L.front[2] - L.top[2] * L.front[1], L.top[2] * L.front[0] - L.top[0] * L.front[2], L.top[0] * L.front[1] - L.top[1] * L.front[0]};
            float rl = sqrtf(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]); if (rl > 1e-6f) {
                float x = e->mode == 1 ? d[0] / dist : (d[0] * r[0] + d[1] * r[1] + d[2] * r[2]) / (dist * rl);
                pan = (int32_t)(x * 2000.0f); }
        }
    }
    int32_t v = e->vol + att; if (v < -10000) v = -10000; if (v > 0) v = 0;
    IDirectSoundBuffer_SetVolume(bufs[i].b, v); IDirectSoundBuffer_SetPan(bufs[i].b, pan);
}
static void emu_all(void) { if (!n3d_emu) return; for (uint32_t i = 1; i < NBUF; i++) if (bufs[i].b && bufs[i].e.emu) emu_apply(i); }
static uint32_t slot_put(IDirectSoundBuffer *b, IDirectSound3DBuffer *b3) {
    EnterCriticalSection(&lk);
    for (uint32_t i = 1; i < NBUF; i++) if (!bufs[i].b) { bufs[i].b = b; bufs[i].b3 = b3; memset(&bufs[i].e, 0, sizeof bufs[i].e); bufs[i].e.mn = 1; bufs[i].e.mx = 1e9f; live++; if (live > peak) peak = live; LeaveCriticalSection(&lk); return i; }
    LeaveCriticalSection(&lk);
    static int n; if (n++ < 3) fprintf(stderr, "[sound] buffer table full (%d) - sound dropped\n", NBUF);
    if (b3) IDirectSound3DBuffer_Release(b3); IDirectSoundBuffer_Release(b); return 0;
}
#define GETB(id) ((state > 0 && (id) && (id) < NBUF) ? bufs[id].b : NULL)
uint32_t dsx_a_buf_new(const void *wfx18, uint32_t bytes, int want3d) {
    if (!dsx_a_init()) return 0;
    WAVEFORMATEX w; wfx_from(&w, wfx18);
    if (w.wFormatTag != WAVE_FORMAT_PCM || !w.nChannels || !w.nSamplesPerSec || !w.nBlockAlign) { static int n; if (n++ < 5) fprintf(stderr, "[sound] unsupported format tag %u ch %u rate %lu\n", w.wFormatTag, w.nChannels, (unsigned long)w.nSamplesPerSec); return 0; }
    if (bytes < DSBSIZE_MIN) bytes = DSBSIZE_MIN;
    DSBUFFERDESC d = {0}; d.dwSize = sizeof d; d.dwBufferBytes = bytes;   /* guid3DAlgorithm zero = DS3DALG_DEFAULT */ d.lpwfxFormat = &w;
    DWORD base = DSBCAPS_CTRLVOLUME | DSBCAPS_CTRLFREQUENCY | DSBCAPS_GETCURRENTPOSITION2 | DSBCAPS_GLOBALFOCUS;
    IDirectSoundBuffer *b = NULL; IDirectSound3DBuffer *b3 = NULL; HRESULT hr = E_FAIL;
    /* c405: every 3D sound now goes through our own distance model (emu_apply: inverse distance from min to max, further
       falloff past max, pan from the listener's right vector) - like the c373 stereo sounds -, not only stereo ones.
       The pulse laser loop / end clips are mono, so they used DirectSound 3D and were heard as if near.
       MW4X64_DS3D=1 = DirectSound 3D for mono sounds again. */
    static int real3d = -1; if (real3d < 0) { const char *ev = getenv("MW4X64_DS3D"); real3d = !(ev && *ev == '0'); }   /* c407: real DirectSound 3D for mono sounds by default (user: c395 sound is right); MW4X64_DS3D=0 = c405 emulation */
    if (want3d && w.nChannels == 1 && real3d) { d.dwFlags = base | DSBCAPS_CTRL3D; hr = IDirectSound8_CreateSoundBuffer(ds, &d, &b, NULL); }
    if (FAILED(hr)) { d.dwFlags = base | DSBCAPS_CTRLPAN; hr = IDirectSound8_CreateSoundBuffer(ds, &d, &b, NULL); }
    if (FAILED(hr)) { fails++; static int n; if (n++ < 5) fprintf(stderr, "[sound] CreateSoundBuffer failed %08lx (%lu bytes, %u ch, %lu Hz, %u bit)\n", (unsigned long)hr, (unsigned long)bytes, w.nChannels, (unsigned long)w.nSamplesPerSec, w.wBitsPerSample); return 0; }
    if (d.dwFlags & DSBCAPS_CTRL3D) IDirectSoundBuffer_QueryInterface(b, &IID_IDirectSound3DBuffer, (void **)&b3);
    uint32_t id = slot_put(b, b3);
    if (id && want3d) { if (b3) n3d_real++; else { bufs[id].e.emu = 1; n3d_emu++; emu_apply(id); }
        static int n; if (n++ < 4 || (n % 200) == 0) fprintf(stderr, "[sound] 3D buffer %u: %s (%u ch); 3D buffers real %u, emulated %u\n", id, b3 ? "DirectSound 3D" : "emulated (stereo sample)", w.nChannels, n3d_real, n3d_emu); }
    return id;
}
uint32_t dsx_a_buf_dup(uint32_t id) {
    IDirectSoundBuffer *s = GETB(id), *b = NULL; if (!s) return 0;
    if (FAILED(IDirectSound8_DuplicateSoundBuffer(ds, s, &b))) { fails++; return 0; }
    IDirectSound3DBuffer *b3 = NULL; if (bufs[id].b3) IDirectSoundBuffer_QueryInterface(b, &IID_IDirectSound3DBuffer, (void **)&b3);
    Emu3D e = bufs[id].e; uint32_t n = slot_put(b, b3);
    if (n && e.emu) { bufs[n].e = e; n3d_emu++; emu_apply(n); }
    return n;
}
void dsx_a_buf_free(uint32_t id) {
    IDirectSoundBuffer *b = GETB(id); if (!b) return;
    EnterCriticalSection(&lk); IDirectSound3DBuffer *b3 = bufs[id].b3; if (bufs[id].e.emu && n3d_emu) n3d_emu--; bufs[id].e.emu = 0; bufs[id].b = NULL; bufs[id].b3 = NULL; live--; LeaveCriticalSection(&lk);
    IDirectSoundBuffer_Stop(b); if (b3) IDirectSound3DBuffer_Release(b3); IDirectSoundBuffer_Release(b);
}
static void restore(IDirectSoundBuffer *b) { DWORD st = 0; if (SUCCEEDED(IDirectSoundBuffer_GetStatus(b, &st)) && (st & DSBSTATUS_BUFFERLOST)) IDirectSoundBuffer_Restore(b); }
void dsx_a_buf_write(uint32_t id, uint32_t off, const void *p, uint32_t n) {
    IDirectSoundBuffer *b = GETB(id); if (!b || !n) return;
    void *p1, *p2; DWORD n1, n2;
    HRESULT hr = IDirectSoundBuffer_Lock(b, off, n, &p1, &n1, &p2, &n2, 0);
    if (hr == DSERR_BUFFERLOST) { IDirectSoundBuffer_Restore(b); hr = IDirectSoundBuffer_Lock(b, off, n, &p1, &n1, &p2, &n2, 0); }
    if (FAILED(hr)) return;
    memcpy(p1, p, n1); if (p2 && n2) memcpy(p2, (const uint8_t *)p + n1, n2);
    IDirectSoundBuffer_Unlock(b, p1, n1, p2, n2);
}
void dsx_a_buf_play(uint32_t id, int loop) { IDirectSoundBuffer *b = GETB(id); if (!b) return; restore(b); IDirectSoundBuffer_Play(b, 0, 0, loop ? DSBPLAY_LOOPING : 0); }
void dsx_a_buf_stop(uint32_t id) { IDirectSoundBuffer *b = GETB(id); if (b) IDirectSoundBuffer_Stop(b); }
uint32_t dsx_a_buf_status(uint32_t id) { IDirectSoundBuffer *b = GETB(id); DWORD st = 0; if (b) IDirectSoundBuffer_GetStatus(b, &st); return st & (DSBSTATUS_PLAYING | DSBSTATUS_LOOPING); }
void dsx_a_buf_pos(uint32_t id, uint32_t *play, uint32_t *write) { IDirectSoundBuffer *b = GETB(id); DWORD p = 0, w = 0; if (b) IDirectSoundBuffer_GetCurrentPosition(b, &p, &w); if (play) *play = p; if (write) *write = w; }
void dsx_a_buf_setpos(uint32_t id, uint32_t pos) { IDirectSoundBuffer *b = GETB(id); if (b) IDirectSoundBuffer_SetCurrentPosition(b, pos); }
void dsx_a_buf_vol(uint32_t id, int32_t v) { IDirectSoundBuffer *b = GETB(id); if (!b) return; if (v > 0) v = 0; if (v < -10000) v = -10000; if (bufs[id].e.emu) { bufs[id].e.vol = v; emu_apply(id); return; } IDirectSoundBuffer_SetVolume(b, v); }
void dsx_a_buf_pan(uint32_t id, int32_t p) { IDirectSoundBuffer *b = GETB(id); if (!b || bufs[id].b3 || bufs[id].e.emu) return; if (p > 10000) p = 10000; if (p < -10000) p = -10000; IDirectSoundBuffer_SetPan(b, p); }
void dsx_a_buf_freq(uint32_t id, uint32_t f) { IDirectSoundBuffer *b = GETB(id); if (!b) return; if (f && f < DSBFREQUENCY_MIN) f = DSBFREQUENCY_MIN; if (f > 200000) f = 200000; IDirectSoundBuffer_SetFrequency(b, f); }
const char *dsx_a_buf_kind(uint32_t id) { if (!GETB(id)) return "none"; return bufs[id].b3 ? "DS3D" : bufs[id].e.emu ? "emulated 3D" : "2D"; }
int dsx_a_buf_info(uint32_t id, float *mn, float *mx, int *mode, int32_t *vol, int32_t *att) {   /* c397 */
    IDirectSoundBuffer *b = GETB(id); if (!b) return 0; LONG v = 0; IDirectSoundBuffer_GetVolume(b, &v); *vol = v; *att = 0;
    if (bufs[id].e.emu) { Emu3D *e = &bufs[id].e; *mn = e->mn; *mx = e->mx; *mode = e->mode; *att = v - e->vol; return 1; }
    if (bufs[id].b3) { DS3DBUFFER p; memset(&p, 0, sizeof p); p.dwSize = sizeof p; if (SUCCEEDED(IDirectSound3DBuffer_GetAllParameters(bufs[id].b3, &p))) { *mn = p.flMinDistance; *mx = p.flMaxDistance; *mode = (int)p.dwMode; } return 1; }
    *mn = *mx = 0; *mode = -1; return 1; }
int dsx_a_buf_make3d(uint32_t id) {   /* c397 */
    if (!GETB(id)) return 0; if (bufs[id].b3 || bufs[id].e.emu) return 1;
    EnterCriticalSection(&lk); bufs[id].e.emu = 1; n3d_emu++; LeaveCriticalSection(&lk); emu_apply(id); return 1; }
int dsx_a_buf_is3d(uint32_t id) { return GETB(id) && (bufs[id].b3 || bufs[id].e.emu); }
void dsx_a_3d(uint32_t id, int what, const float *v, uint32_t apply) {
    if (!GETB(id)) return;
    { static int n; if (n < 8 && (what == 2 || what == 3 || what == 4 || what == 8)) { n++; float a = v[0], b2 = 0; if (what == 8) { memcpy(&a, (const uint8_t *)v + 52, 4); memcpy(&b2, (const uint8_t *)v + 56, 4); }
        fprintf(stderr, "[sound] buffer %u 3D %s %.2f %.2f (%s)\n", id, what == 2 ? "min distance" : what == 3 ? "max distance" : what == 4 ? "mode" : "all: min/max", a, b2, bufs[id].e.emu ? "emulated" : "DirectSound"); } }
    static int defer = -1; if (defer < 0) { const char *ev = getenv("MW4X64_DS3DDEFER"); defer = !(ev && *ev == '0'); }
    if (bufs[id].e.emu && apply && defer) { Emu3D *e = &bufs[id].e;   /* c405: deferred like DirectSound: kept until the listener commit */
        if (what == 0) { memcpy(e->ppos, v, 12); e->pmask |= 1; } else if (what == 2) { e->pmn = v[0]; e->pmask |= 2; } else if (what == 3) { e->pmx = v[0]; e->pmask |= 4; }
        else if (what == 4) { e->pmode = (int)v[0]; e->pmask |= 8; }
        else if (what == 8) { memcpy(e->ppos, (const uint8_t *)v + 4, 12); memcpy(&e->pmn, (const uint8_t *)v + 52, 4); memcpy(&e->pmx, (const uint8_t *)v + 56, 4); uint32_t m; memcpy(&m, (const uint8_t *)v + 60, 4); e->pmode = (int)m; e->pmask |= 15; }
        return; }
    if (bufs[id].e.emu) { Emu3D *e = &bufs[id].e;
        if (what == 0) memcpy(e->pos, v, 12); else if (what == 2) e->mn = v[0]; else if (what == 3) e->mx = v[0]; else if (what == 4) e->mode = (int)v[0];
        else if (what == 8) { memcpy(e->pos, (const uint8_t *)v + 4, 12); memcpy(&e->mn, (const uint8_t *)v + 52, 4); memcpy(&e->mx, (const uint8_t *)v + 56, 4); uint32_t m; memcpy(&m, (const uint8_t *)v + 60, 4); e->mode = (int)m; }
        else return;
        emu_apply(id); return; }
    /* c396: 3D buffer settings are applied at once even when the game defers them (MW4X64_DS3DDEFER=1 keeps deferring):
       a one-shot sound (pulse laser) could start playing at the buffer's previous position until the next commit */
    /* c404: back to the game's own choice (deferred until the listener commit, like the 32-bit game): the pulse laser
       loop / end sounds were heard as if near since c396. MW4X64_DS3DDEFER=0 = c396 immediate mode. */
    if (!bufs[id].b3) return; IDirectSound3DBuffer *b = bufs[id].b3; DWORD ap = (apply && defer) ? DS3D_DEFERRED : DS3D_IMMEDIATE;
    switch (what) {
    case 0: IDirectSound3DBuffer_SetPosition(b, v[0], v[1], v[2], ap); break;
    case 1: IDirectSound3DBuffer_SetVelocity(b, v[0], v[1], v[2], ap); break;
    case 2: IDirectSound3DBuffer_SetMinDistance(b, v[0], ap); break;
    case 3: IDirectSound3DBuffer_SetMaxDistance(b, v[0], ap); break;
    case 4: IDirectSound3DBuffer_SetMode(b, (DWORD)v[0], ap); break;
    case 5: IDirectSound3DBuffer_SetConeAngles(b, (DWORD)v[0], (DWORD)v[1], ap); break;
    case 6: IDirectSound3DBuffer_SetConeOrientation(b, v[0], v[1], v[2], ap); break;
    case 7: IDirectSound3DBuffer_SetConeOutsideVolume(b, (LONG)v[0], ap); break;
    case 8: { DS3DBUFFER p; memcpy(&p, v, 64); p.dwSize = sizeof p; IDirectSound3DBuffer_SetAllParameters(b, &p, ap); break; }
    }
}
int dsx_a_3d_get(uint32_t id, void *out) {
    if (GETB(id) && bufs[id].e.emu) { Emu3D *e = &bufs[id].e; uint8_t *o = (uint8_t *)out; memset(o, 0, 64); uint32_t sz = 64, m = (uint32_t)e->mode; float cv = 0, f1 = 0;
        memcpy(o, &sz, 4); memcpy(o + 4, (e->pmask & 1) ? e->ppos : e->pos, 12); memcpy(o + 52, (e->pmask & 2) ? &e->pmn : &e->mn, 4); memcpy(o + 56, (e->pmask & 4) ? &e->pmx : &e->mx, 4); if (e->pmask & 8) m = (uint32_t)e->pmode; memcpy(o + 60, &m, 4); (void)cv; (void)f1; return 1; }
    if (!GETB(id) || !bufs[id].b3) return 0; DS3DBUFFER p; memset(&p, 0, sizeof p); p.dwSize = sizeof p;
    if (FAILED(IDirectSound3DBuffer_GetAllParameters(bufs[id].b3, &p))) return 0; memcpy(out, &p, 64); return 1;
}
void dsx_a_lis(int what, const float *v, uint32_t apply) {
    if (state <= 0) return;
    {   /* copy for the emulated 3D buffers */
        if (what == 0) memcpy(L.pos, v, 12); else if (what == 2) { memcpy(L.front, v, 12); memcpy(L.top, v + 3, 12); }
        else if (what == 3) L.dist = v[0]; else if (what == 5) L.rolloff = v[0];
        else if (what == 7) { const uint8_t *b = (const uint8_t *)v; memcpy(L.pos, b + 4, 12); memcpy(L.front, b + 28, 12); memcpy(L.top, b + 40, 12); memcpy(&L.dist, b + 52, 4); memcpy(&L.rolloff, b + 56, 4); }
        if (what == 6 && n3d_emu) for (uint32_t i = 1; i < NBUF; i++) { Emu3D *e = &bufs[i].e; if (!bufs[i].b || !e->emu || !e->pmask) continue;   /* c405: commit */
            if (e->pmask & 1) memcpy(e->pos, e->ppos, 12); if (e->pmask & 2) e->mn = e->pmn; if (e->pmask & 4) e->mx = e->pmx; if (e->pmask & 8) e->mode = e->pmode; e->pmask = 0; }
        if (what == 0 || what == 2 || what == 5 || what == 6 || what == 7) emu_all();
        static int n; if (n < 6 && what != 0 && what != 1 && what != 2 && what != 6) { n++; fprintf(stderr, "[sound] listener %s %.3f\n", what == 3 ? "distance factor" : what == 4 ? "doppler factor" : what == 5 ? "rolloff factor" : "all parameters (distance/rolloff)", what == 7 ? L.rolloff : v[0]); }
    }
    if (!lis) return; DWORD ap = apply ? DS3D_DEFERRED : DS3D_IMMEDIATE;
    switch (what) {
    case 0: IDirectSound3DListener_SetPosition(lis, v[0], v[1], v[2], ap); break;
    case 1: IDirectSound3DListener_SetVelocity(lis, v[0], v[1], v[2], ap); break;
    case 2: IDirectSound3DListener_SetOrientation(lis, v[0], v[1], v[2], v[3], v[4], v[5], ap); break;
    case 3: IDirectSound3DListener_SetDistanceFactor(lis, v[0], ap); break;
    case 4: IDirectSound3DListener_SetDopplerFactor(lis, v[0], ap); break;
    case 5: IDirectSound3DListener_SetRolloffFactor(lis, v[0], ap); break;
    case 6: IDirectSound3DListener_CommitDeferredSettings(lis); break;
    case 7: { DS3DLISTENER p; memcpy(&p, v, 64); p.dwSize = sizeof p; IDirectSound3DListener_SetAllParameters(lis, &p, ap); break; }
    }
}
int dsx_a_lis_get(void *out) {
    if (state <= 0 || !lis) return 0; DS3DLISTENER p; memset(&p, 0, sizeof p); p.dwSize = sizeof p;
    if (FAILED(IDirectSound3DListener_GetAllParameters(lis, &p))) return 0; memcpy(out, &p, 64); return 1;
}
void dsx_a_primary_format(const void *wfx18) {
    if (state <= 0 || !prim) return; WAVEFORMATEX w; wfx_from(&w, wfx18);
    if (w.wFormatTag == WAVE_FORMAT_PCM && w.nChannels && w.nSamplesPerSec) IDirectSoundBuffer_SetFormat(prim, &w);
    fprintf(stderr, "[sound] primary format %u ch %lu Hz %u bit (live buffers %u, peak %u, failures %u)\n", w.nChannels, (unsigned long)w.nSamplesPerSec, w.wBitsPerSample, live, peak, fails);
}
