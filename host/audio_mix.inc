/* c416: MW4x64 software sound mixer ("better sound system"), output through WASAPI (shared mode, event driven).
   Replaces the real DirectSound for every guest sound buffer (MW4X64_MIXER=0 = the old DirectSound backend, audio_ds.inc).
   - Every 3D sound is positioned by one model, whatever its sample format: stereo samples are folded to mono for 3D
     (DirectSound 3D only accepts mono, so stereo sounds used to play without distance).
   - DirectSound 3D semantics: inverse distance min..max with the listener's rolloff factor (no further fall-off past max
     unless MW4X64_SND_FAR dB per doubling > 0), head-relative / disabled modes, deferred settings applied at the listener
     commit, Doppler from source / listener velocity (MW4X64_DOPPLER=0 off), pan from the listener's right vector.
   - Volume / pan changes are ramped per mix block (no clicks); a soft limiter on the sum stops clipping when many loud
     sounds overlap (the old path summed and clipped). NaN / inf positions are ignored (sound stays where it was).
   Buffers keep the guest's raw PCM bytes (8 / 16 bit, 1 / 2 channels, any rate); linear resampling to the device rate.
   The play / write cursors the game polls (streams, movie audio) come from the mixer position. */
#include <math.h>
#ifndef MX_TEST
#include <audioclient.h>
#include <mmdeviceapi.h>
#endif

#define MX_N 8192
typedef struct { volatile LONG refs; uint8_t *raw; uint32_t bytes, frames, rate; int ch, bits, align; } MxSmp;
typedef struct { float p[3], v[3], mn, mx; int mode; } Mx3;
typedef struct {
    int used, playing, loop, is3d, ramp0; MxSmp *s; uint64_t pos;  /* 32.32 frames */
    uint32_t freq; int32_t vol, pan; Mx3 d, pd; int pmask;           /* pd/pmask: deferred 3D settings */
    float gl, gr; int32_t att; float lastdist;
} MxV;
static MxV mxv[MX_N];
typedef struct { float pos[3], vel[3], front[3], top[3], dist, doppler, rolloff; } MxL;
static MxL mxl = {{0, 0, 0}, {0, 0, 0}, {0, 0, 1}, {0, 1, 0}, 1, 1, 1}, mxlp; static int mxl_pmask;
static SRWLOCK mx_lk = SRWLOCK_INIT;
static uint32_t mx_rate = 48000, mx_ch = 2; static int mx_float = 1, mx_bits = 32;
static volatile LONG mx_state;   /* 0 starting, 1 running, -1 failed */
static uint32_t mx_live, mx_peak, mx_playing_peak; static float mx_lim = 1.0f, mx_lim_min = 1.0f;
static uint64_t mx_frames_out; static uint32_t mx_underruns, mx_reinit;

#ifndef MX_TEST
static const GUID mx_CLSID_MMDeviceEnumerator = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
static const GUID mx_IID_IMMDeviceEnumerator = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
static const GUID mx_IID_IAudioClient = {0x1CB9AD4C, 0xDBFA, 0x4C32, {0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2}};
static const GUID mx_IID_IAudioRenderClient = {0xF294ACFC, 0x3146, 0x4483, {0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2}};
static const GUID mx_SUB_FLOAT = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
static const GUID mx_SUB_PCM = {0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};

#endif
static float mx_env(const char *n, float def) { const char *e = getenv(n); return e && *e ? (float)atof(e) : def; }
static float mx_db(int32_t mb) { if (mb <= -10000) return 0.0f; if (mb >= 0) return 1.0f; return powf(10.0f, (float)mb / 2000.0f); }
static int mx_fin3(const float *p) { return isfinite(p[0]) && isfinite(p[1]) && isfinite(p[2]); }

/* gains (left/right linear) and pitch ratio of one voice; called with the lock held */
static void mx_gains(MxV *v, float *gl, float *gr, float *pitch) {
    float g = mx_db(v->vol), pl = 1, pr = 1; *pitch = 1; v->att = 0;
    if (v->is3d && v->d.mode != 2) {
        float rel[3], right[3], dist;
        const float *f = mxl.front, *t = mxl.top;
        right[0] = t[1] * f[2] - t[2] * f[1]; right[1] = t[2] * f[0] - t[0] * f[2]; right[2] = t[0] * f[1] - t[1] * f[0];
        float rl = sqrtf(right[0] * right[0] + right[1] * right[1] + right[2] * right[2]); if (rl > 1e-6f) for (int k = 0; k < 3; k++) right[k] /= rl;
        for (int k = 0; k < 3; k++) rel[k] = v->d.mode == 1 ? v->d.p[k] : v->d.p[k] - mxl.pos[k];
        dist = sqrtf(rel[0] * rel[0] + rel[1] * rel[1] + rel[2] * rel[2]); if (!isfinite(dist)) dist = v->lastdist; v->lastdist = dist;
        float mn = v->d.mn > 0 ? v->d.mn : 1.0f, mxd = v->d.mx > mn ? v->d.mx : mn, ro = mxl.rolloff >= 0 ? mxl.rolloff : 0;
        float dd = dist < mxd ? dist : mxd, a = 1.0f;
        if (dd > mn) a = mn / (mn + ro * (dd - mn));                         /* DirectSound 3D inverse distance (rolloff) */
        static float far_db = -1; if (far_db < 0) { far_db = mx_env("MW4X64_SND_FAR", 0); if (far_db < 0) far_db = 0; }
        if (dist > mxd && far_db > 0) a *= powf(10.0f, -far_db * log2f(dist / mxd) / 20.0f);
        g *= a; v->att = a > 1e-5f ? (int32_t)(2000.0f * log10f(a)) : -10000;
        if (dist > 1e-3f) {
            float x = v->d.mode == 1 ? rel[0] / dist : (rel[0] * right[0] + rel[1] * right[1] + rel[2] * right[2]) / dist;
            static float span = -1; if (span < 0) span = mx_env("MW4X64_SND_PAN3D", 2000);   /* mB of the far ear at 90 degrees */
            int32_t pan = (int32_t)(x * span);
            if (pan > 0) pl = mx_db(-pan); else pr = mx_db(pan);
            static int dop = -1; if (dop < 0) { const char *e = getenv("MW4X64_DOPPLER"); dop = !(e && *e == '0'); }
            if (dop && mxl.doppler > 0 && v->d.mode == 0) {
                float c = 343.3f / (mxl.dist > 0 ? mxl.dist : 1.0f), u[3] = {rel[0] / dist, rel[1] / dist, rel[2] / dist};
                float vl = (mxl.vel[0] * u[0] + mxl.vel[1] * u[1] + mxl.vel[2] * u[2]) * mxl.doppler, vs = (v->d.v[0] * u[0] + v->d.v[1] * u[1] + v->d.v[2] * u[2]) * mxl.doppler;
                if (isfinite(vl) && isfinite(vs)) { if (vl > 0.9f * c) vl = 0.9f * c; if (vl < -0.9f * c) vl = -0.9f * c; if (vs > 0.9f * c) vs = 0.9f * c; if (vs < -0.9f * c) vs = -0.9f * c;
                    float r = (c + vl) / (c + vs); if (r < 0.5f) r = 0.5f; if (r > 2.0f) r = 2.0f; *pitch = r; }
            }
        }
    } else if (!v->is3d) {
        if (v->pan > 0) pl = mx_db(-v->pan); else if (v->pan < 0) pr = mx_db(v->pan);
    }
    *gl = g * pl; *gr = g * pr;
}
static inline float mx_smp(const MxSmp *s, uint32_t fr, int c) {
    if (fr >= s->frames) return 0.0f;
    if (s->bits == 16) { int16_t x; memcpy(&x, s->raw + (size_t)fr * s->align + 2 * c, 2); return (float)x * (1.0f / 32768.0f); }
    return ((float)s->raw[(size_t)fr * s->align + c] - 128.0f) * (1.0f / 128.0f);
}
static float *mx_acc; static uint32_t mx_acc_n;
static void mx_mix(uint32_t n, float *out /* n * 2 */) {
    memset(out, 0, sizeof(float) * 2 * n);
    uint32_t playing = 0;
    AcquireSRWLockExclusive(&mx_lk);
    for (uint32_t i = 1; i < MX_N; i++) {
        MxV *v = &mxv[i]; if (!v->used || !v->playing || !v->s || !v->s->frames) continue; playing++;
        MxSmp *s = v->s; float tl, tr, pitch; mx_gains(v, &tl, &tr, &pitch);
        if (v->ramp0) { v->gl = tl; v->gr = tr; v->ramp0 = 0; }
        float gl = v->gl, gr = v->gr, dl = (tl - gl) / (float)n, dr = (tr - gr) / (float)n;
        double fr = (double)(v->freq ? v->freq : s->rate) * pitch; uint64_t step = (uint64_t)(fr / (double)mx_rate * 4294967296.0); if (!step) step = 1;
        uint64_t pos = v->pos, end = (uint64_t)s->frames << 32; int st = s->ch >= 2 && !v->is3d, mono3d = s->ch >= 2 && v->is3d;
        for (uint32_t k = 0; k < n; k++) {
            uint32_t i0 = (uint32_t)(pos >> 32), i1 = i0 + 1; float t = (float)(uint32_t)pos * (1.0f / 4294967296.0f);
            if (i1 >= s->frames) i1 = v->loop ? 0 : s->frames;
            float a, b;
            if (st) { a = mx_smp(s, i0, 0); a += (mx_smp(s, i1, 0) - a) * t; b = mx_smp(s, i0, 1); b += (mx_smp(s, i1, 1) - b) * t; }
            else { a = mx_smp(s, i0, 0); a += (mx_smp(s, i1, 0) - a) * t;
                if (mono3d) { float c = mx_smp(s, i0, 1); c += (mx_smp(s, i1, 1) - c) * t; a = 0.5f * (a + c); } b = a; }
            gl += dl; gr += dr; out[2 * k] += a * gl; out[2 * k + 1] += b * gr;
            pos += step;
            if (pos >= end) { if (v->loop) pos -= end; else { v->playing = 0; pos = 0; break; } }
        }
        v->pos = pos; v->gl = tl; v->gr = tr;
    }
    if (playing > mx_playing_peak) mx_playing_peak = playing;
    ReleaseSRWLockExclusive(&mx_lk);
    /* soft limiter: instant attack to keep the peak under 0.95, ~0.5 s release */
    float pk = 0; for (uint32_t k = 0; k < 2 * n; k++) { float a = fabsf(out[k]); if (a > pk) pk = a; }
    float want = (pk * mx_lim > 0.95f) ? 0.95f / pk : 1.0f; float g0 = mx_lim, g1 = want < mx_lim ? want : mx_lim + (1.0f - mx_lim) * (float)n / (0.5f * (float)mx_rate);
    if (g1 > 1.0f) g1 = 1.0f; if (want < g1) g1 = want;
    for (uint32_t k = 0; k < n; k++) { float g = g0 + (g1 - g0) * (float)k / (float)n; if (g > want && want < g0) g = want; out[2 * k] *= g; out[2 * k + 1] *= g; }
    mx_lim = g1; if (g1 < mx_lim_min) mx_lim_min = g1;
}

#ifndef MX_TEST
static HRESULT (WINAPI *p_CoInitializeEx)(void *, DWORD); static HRESULT (WINAPI *p_CoCreateInstance)(REFCLSID, void *, DWORD, REFIID, void **);
static void (WINAPI *p_CoTaskMemFree)(void *);
static HANDLE mx_ready;
static int mx_open(IAudioClient **pac, IAudioRenderClient **prc, HANDLE ev, uint32_t *bufframes) {
    IMMDeviceEnumerator *en = NULL; IMMDevice *dev = NULL; IAudioClient *ac = NULL; IAudioRenderClient *rc = NULL; WAVEFORMATEX *wf = NULL; HRESULT hr;
    hr = p_CoCreateInstance(&mx_CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &mx_IID_IMMDeviceEnumerator, (void **)&en); if (FAILED(hr)) goto fail;
    hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, eConsole, &dev); if (FAILED(hr)) goto fail;
    hr = IMMDevice_Activate(dev, &mx_IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&ac); if (FAILED(hr)) goto fail;
    hr = IAudioClient_GetMixFormat(ac, &wf); if (FAILED(hr)) goto fail;
    { int isf = wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT, isp = wf->wFormatTag == WAVE_FORMAT_PCM;
      if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wf->cbSize >= 22) { const GUID *g = &((WAVEFORMATEXTENSIBLE *)wf)->SubFormat; isf = !memcmp(g, &mx_SUB_FLOAT, sizeof *g); isp = !memcmp(g, &mx_SUB_PCM, sizeof *g); }
      if (!(isf && wf->wBitsPerSample == 32) && !(isp && wf->wBitsPerSample == 16)) { hr = E_FAIL; fprintf(stderr, "[sound] mixer: device format not float32/pcm16 (tag %u, %u bit)\n", wf->wFormatTag, wf->wBitsPerSample); goto fail; }
      mx_float = isf; mx_bits = wf->wBitsPerSample; mx_rate = wf->nSamplesPerSec; mx_ch = wf->nChannels; }
    hr = IAudioClient_Initialize(ac, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 400000 /* 40 ms */, 0, wf, NULL); if (FAILED(hr)) goto fail;
    hr = IAudioClient_SetEventHandle(ac, ev); if (FAILED(hr)) goto fail;
    UINT32 bf = 0; hr = IAudioClient_GetBufferSize(ac, &bf); if (FAILED(hr)) goto fail;
    hr = IAudioClient_GetService(ac, &mx_IID_IAudioRenderClient, (void **)&rc); if (FAILED(hr)) goto fail;
    hr = IAudioClient_Start(ac); if (FAILED(hr)) goto fail;
    p_CoTaskMemFree(wf); IMMDevice_Release(dev); IMMDeviceEnumerator_Release(en);
    *pac = ac; *prc = rc; *bufframes = bf; return 1;
fail:
    { static int n; if (n++ < 4) fprintf(stderr, "[sound] mixer: WASAPI open failed %08lx\n", (unsigned long)hr); }
    if (rc) IAudioRenderClient_Release(rc); if (ac) IAudioClient_Release(ac); if (wf) p_CoTaskMemFree(wf); if (dev) IMMDevice_Release(dev); if (en) IMMDeviceEnumerator_Release(en);
    return 0;
}
/* c581: windowed mode kept playing sound with the game in the background. The mix is faded out (~0.1 s) while the foreground
   window is not one of the game's own (checked here, in the mixer thread, by process id) and faded back in on return. Voices keep
   running so music / loops stay in step. MW4X64_BGSOUND=1 = keep the sound in the background. */
static float mx_fg_g = 1.0f;
static void mx_focus_apply(uint32_t n, float *out) {
    static int keep = -1; if (keep < 0) { const char *e = getenv("MW4X64_BGSOUND"); keep = e && *e == '1'; fprintf(stderr, "[sound] background mute: %s (MW4X64_BGSOUND=1 = keep playing)\n", keep ? "off" : "on"); }
    float want = 1.0f;
    if (!keep) { HWND f = GetForegroundWindow(); DWORD pid = 0; if (f) GetWindowThreadProcessId(f, &pid); want = (f && pid == GetCurrentProcessId()) ? 1.0f : 0.0f;
        static float lastw = 1.0f; if (want != lastw) { lastw = want; static int nl; if (nl++ < 40) fprintf(stderr, "[sound] game %s: sound %s\n", want > 0 ? "in front" : "in the background", want > 0 ? "back on" : "muted"); } }
    float g0 = mx_fg_g, step = (float)n / (0.1f * (float)mx_rate), g1 = want > g0 ? (g0 + step > want ? want : g0 + step) : (g0 - step < want ? want : g0 - step);
    if (g0 == 1.0f && g1 == 1.0f) return;
    for (uint32_t k = 0; k < n; k++) { float g = g0 + (g1 - g0) * (float)k / (float)n; out[2 * k] *= g; out[2 * k + 1] *= g; }
    mx_fg_g = g1;
}
static DWORD WINAPI mx_thread(void *arg) {
    (void)arg; p_CoInitializeEx(NULL, 0 /* COINIT_MULTITHREADED */);
    HANDLE ev = CreateEventA(NULL, FALSE, FALSE, NULL); IAudioClient *ac = NULL; IAudioRenderClient *rc = NULL; uint32_t bf = 0;
    if (!mx_open(&ac, &rc, ev, &bf)) { InterlockedExchange(&mx_state, -1); SetEvent(mx_ready); return 0; }
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    fprintf(stderr, "[sound] mixer on: WASAPI %u Hz %u ch %s, buffer %u frames (MW4X64_MIXER=0 = DirectSound)\n", mx_rate, mx_ch, mx_float ? "float" : "16 bit", bf);
    InterlockedExchange(&mx_state, 1); SetEvent(mx_ready);
    uint64_t last_rep = GetTickCount64();
    for (;;) {
        WaitForSingleObject(ev, 200);
        UINT32 pad = 0; HRESULT hr = IAudioClient_GetCurrentPadding(ac, &pad);
        if (SUCCEEDED(hr) && pad < bf) {
            uint32_t n = bf - pad; BYTE *d = NULL;
            hr = IAudioRenderClient_GetBuffer(rc, n, &d);
            if (SUCCEEDED(hr)) {
                if (mx_acc_n < n) { free(mx_acc); mx_acc = (float *)malloc(sizeof(float) * 2 * n); mx_acc_n = mx_acc ? n : 0; }
                if (mx_acc) { mx_mix(n, mx_acc); mx_focus_apply(n, mx_acc);
                    for (uint32_t k = 0; k < n; k++) for (uint32_t c = 0; c < mx_ch; c++) {
                        float x = mx_ch == 1 ? 0.5f * (mx_acc[2 * k] + mx_acc[2 * k + 1]) : c < 2 ? mx_acc[2 * k + c] : 0.0f;
                        if (x > 1) x = 1; if (x < -1) x = -1;
                        if (mx_float) ((float *)d)[k * mx_ch + c] = x; else ((int16_t *)d)[k * mx_ch + c] = (int16_t)lrintf(x * 32767.0f); }
                    IAudioRenderClient_ReleaseBuffer(rc, n, 0); }
                else IAudioRenderClient_ReleaseBuffer(rc, n, AUDCLNT_BUFFERFLAGS_SILENT);
                mx_frames_out += n; if (pad == 0) mx_underruns++;
            }
        }
        if (FAILED(hr)) {   /* device lost (unplugged / default changed): reopen */
            IAudioClient_Stop(ac); IAudioRenderClient_Release(rc); IAudioClient_Release(ac); ac = NULL; rc = NULL; mx_reinit++;
            fprintf(stderr, "[sound] mixer: output lost (%08lx), reopening\n", (unsigned long)hr);
            while (!mx_open(&ac, &rc, ev, &bf)) Sleep(1000);
        }
        uint64_t now = GetTickCount64();
        if (now - last_rep > 60000) { last_rep = now;
            fprintf(stderr, "[sound] mixer: buffers %u (peak %u), playing peak %u, limiter now %.2f min %.2f, underruns %u, reopens %u\n", mx_live, mx_peak, mx_playing_peak, mx_lim, mx_lim_min, mx_underruns, mx_reinit);
            mx_playing_peak = 0; mx_lim_min = 1.0f; }
    }
    return 0;
}
static int mx_init(void) {
    HMODULE ole = LoadLibraryA("ole32.dll"); if (!ole) return 0;
    p_CoInitializeEx = (void *)GetProcAddress(ole, "CoInitializeEx"); p_CoCreateInstance = (void *)GetProcAddress(ole, "CoCreateInstance"); p_CoTaskMemFree = (void *)GetProcAddress(ole, "CoTaskMemFree");
    if (!p_CoInitializeEx || !p_CoCreateInstance || !p_CoTaskMemFree) return 0;
    mx_ready = CreateEventA(NULL, TRUE, FALSE, NULL);
    HANDLE th = CreateThread(NULL, 0, mx_thread, NULL, 0, NULL); if (!th) return 0; CloseHandle(th);
    WaitForSingleObject(mx_ready, 5000);
    return mx_state > 0;
}

#endif
/* ---- audio.h API on the mixer ---- */
#define MXV(id) (((id) && (id) < MX_N && mxv[id].used) ? &mxv[id] : NULL)
static uint32_t mx_slot(MxSmp *s) {
    for (uint32_t i = 1; i < MX_N; i++) if (!mxv[i].used) { MxV *v = &mxv[i]; memset(v, 0, sizeof *v); v->used = 1; v->s = s; v->ramp0 = 1; v->d.mn = 1; v->d.mx = 1e9f; v->lastdist = 0;
        mx_live++; if (mx_live > mx_peak) mx_peak = mx_live; return i; }
    return 0;
}
static uint32_t mx_buf_new(const void *wfx18, uint32_t bytes, int want3d) {
    const uint8_t *b = (const uint8_t *)wfx18; uint16_t tag, ch, align, bits; uint32_t rate;
    memcpy(&tag, b, 2); memcpy(&ch, b + 2, 2); memcpy(&rate, b + 4, 4); memcpy(&align, b + 12, 2); memcpy(&bits, b + 14, 2);
    if (tag != 1 || !ch || ch > 2 || !rate || (bits != 8 && bits != 16) || align != ch * bits / 8) { static int n; if (n++ < 5) fprintf(stderr, "[sound] mixer: unsupported format tag %u ch %u rate %u bits %u\n", tag, ch, rate, bits); return 0; }
    if (bytes < 4) bytes = 4;
    MxSmp *s = (MxSmp *)calloc(1, sizeof *s); if (!s) return 0; s->raw = (uint8_t *)calloc(1, bytes + 8); if (!s->raw) { free(s); return 0; }
    if (bits == 8) memset(s->raw, 0x80, bytes);
    s->refs = 1; s->bytes = bytes; s->rate = rate; s->ch = ch; s->bits = bits; s->align = align; s->frames = bytes / align;
    AcquireSRWLockExclusive(&mx_lk); uint32_t id = mx_slot(s); if (id) mxv[id].is3d = want3d != 0; ReleaseSRWLockExclusive(&mx_lk);
    if (!id) { free(s->raw); free(s); static int n; if (n++ < 3) fprintf(stderr, "[sound] mixer: buffer table full\n"); return 0; }
    if (want3d) { static int n; if (n++ < 4) fprintf(stderr, "[sound] mixer 3D buffer %u (%u ch %u Hz)\n", id, ch, rate); }
    return id;
}
static uint32_t mx_buf_dup(uint32_t id) {
    AcquireSRWLockExclusive(&mx_lk); MxV *v = MXV(id); uint32_t n = 0;
    if (v) { InterlockedIncrement(&v->s->refs); n = mx_slot(v->s); if (n) { MxV *w = &mxv[n]; w->is3d = v->is3d; w->vol = v->vol; w->pan = v->pan; w->freq = v->freq; w->d = v->d; } else InterlockedDecrement(&v->s->refs); }
    ReleaseSRWLockExclusive(&mx_lk); return n;
}
static void mx_buf_free(uint32_t id) {
    MxSmp *s = NULL; AcquireSRWLockExclusive(&mx_lk); MxV *v = MXV(id);
    if (v) { if (InterlockedDecrement(&v->s->refs) == 0) s = v->s; v->used = 0; v->playing = 0; v->s = NULL; mx_live--; }
    ReleaseSRWLockExclusive(&mx_lk); if (s) { free(s->raw); free(s); }
}
static void mx_buf_write(uint32_t id, uint32_t off, const void *p, uint32_t n) {
    MxV *v = MXV(id); if (!v || !n) return; MxSmp *s = v->s; if (off >= s->bytes) off %= s->bytes;
    uint32_t a = n < s->bytes - off ? n : s->bytes - off; memcpy(s->raw + off, p, a); if (n > a) { uint32_t b = n - a; if (b > off) b = off; memcpy(s->raw, (const uint8_t *)p + a, b); }
}
static void mx_buf_play(uint32_t id, int loop) {
    AcquireSRWLockExclusive(&mx_lk); MxV *v = MXV(id); if (v) { if (!v->playing) v->ramp0 = 1; v->playing = 1; v->loop = loop != 0; } ReleaseSRWLockExclusive(&mx_lk);
}
static void mx_buf_stop(uint32_t id) { AcquireSRWLockExclusive(&mx_lk); MxV *v = MXV(id); if (v) v->playing = 0; ReleaseSRWLockExclusive(&mx_lk); }
static uint32_t mx_buf_status(uint32_t id) { MxV *v = MXV(id); if (!v || !v->playing) return 0; return 1u | (v->loop ? 4u : 0u); }
static void mx_buf_pos(uint32_t id, uint32_t *play, uint32_t *write) {
    MxV *v = MXV(id); uint32_t p = 0, w = 0;
    if (v) { MxSmp *s = v->s; uint32_t fr = (uint32_t)(v->pos >> 32); if (fr >= s->frames) fr = 0; p = fr * s->align;
        uint32_t ahead = (s->rate * 15u / 1000u) * s->align; w = v->playing ? (p + ahead) % s->bytes : p; w -= w % s->align; }
    if (play) *play = p; if (write) *write = w;
}
static void mx_buf_setpos(uint32_t id, uint32_t pos) { AcquireSRWLockExclusive(&mx_lk); MxV *v = MXV(id); if (v) { uint32_t fr = pos / v->s->align; if (fr >= v->s->frames) fr = 0; v->pos = (uint64_t)fr << 32; } ReleaseSRWLockExclusive(&mx_lk); }
static void mx_buf_vol(uint32_t id, int32_t vol) { MxV *v = MXV(id); if (!v) return; if (vol > 0) vol = 0; if (vol < -10000) vol = -10000; v->vol = vol; }
static void mx_buf_pan(uint32_t id, int32_t p) { MxV *v = MXV(id); if (!v) return; if (p > 10000) p = 10000; if (p < -10000) p = -10000; v->pan = p; }
static void mx_buf_freq(uint32_t id, uint32_t f) { MxV *v = MXV(id); if (!v) return; if (f && f < 100) f = 100; if (f > 200000) f = 200000; v->freq = f; }
static int mx_buf_is3d(uint32_t id) { MxV *v = MXV(id); return v && v->is3d; }
static int mx_buf_make3d(uint32_t id) { MxV *v = MXV(id); if (!v) return 0; v->is3d = 1; return 1; }
static const char *mx_buf_kind(uint32_t id) { MxV *v = MXV(id); if (!v) return "none"; return v->is3d ? (v->s->ch >= 2 ? "mixer 3D (stereo folded)" : "mixer 3D") : "mixer 2D"; }
static int mx_buf_info(uint32_t id, float *mn, float *mx, int *mode, int32_t *vol, int32_t *att) {
    MxV *v = MXV(id); if (!v) return 0; *vol = v->vol; *att = v->att;
    if (v->is3d) { *mn = v->d.mn; *mx = v->d.mx; *mode = v->d.mode; } else { *mn = *mx = 0; *mode = -1; }
    return 1;
}
static void mx_set3(Mx3 *d, int *mask, int what, const float *v) {
    switch (what) {
    case 0: if (!mx_fin3(v)) return; memcpy(d->p, v, 12); if (mask) *mask |= 1; break;
    case 1: if (!mx_fin3(v)) return; memcpy(d->v, v, 12); if (mask) *mask |= 2; break;
    case 2: if (isfinite(v[0])) { d->mn = v[0]; if (mask) *mask |= 4; } break;
    case 3: if (isfinite(v[0])) { d->mx = v[0]; if (mask) *mask |= 8; } break;
    case 4: d->mode = (int)v[0]; if (mask) *mask |= 16; break;
    case 8: { const uint8_t *b = (const uint8_t *)v; float p[3], q[3], mn, mxd; uint32_t m;
        memcpy(p, b + 4, 12); memcpy(q, b + 16, 12); memcpy(&mn, b + 52, 4); memcpy(&mxd, b + 56, 4); memcpy(&m, b + 60, 4);
        if (mx_fin3(p)) memcpy(d->p, p, 12); if (mx_fin3(q)) memcpy(d->v, q, 12); if (isfinite(mn)) d->mn = mn; if (isfinite(mxd)) d->mx = mxd; d->mode = (int)m; if (mask) *mask |= 31; break; }
    default: break;   /* cones: not modelled (MW4 does not use them for weapons) */
    }
}
static void mx_3d(uint32_t id, int what, const float *v, uint32_t apply) {
    MxV *w = MXV(id); if (!w) return;
    static int defer = -1; if (defer < 0) { const char *ev = getenv("MW4X64_DS3DDEFER"); defer = !(ev && *ev == '0'); }
    AcquireSRWLockExclusive(&mx_lk);
    if (apply && defer) { if (!w->pmask) w->pd = w->d; mx_set3(&w->pd, &w->pmask, what, v); }
    else { mx_set3(&w->d, NULL, what, v); if (w->pmask) mx_set3(&w->pd, NULL, what, v); }
    ReleaseSRWLockExclusive(&mx_lk);
}
static int mx_3d_get(uint32_t id, void *out) {
    MxV *w = MXV(id); if (!w) return 0; const Mx3 *d = w->pmask ? &w->pd : &w->d; uint8_t *o = (uint8_t *)out; memset(o, 0, 64);
    uint32_t sz = 64, m = (uint32_t)d->mode, ci = 360, co = 360; memcpy(o, &sz, 4); memcpy(o + 4, d->p, 12); memcpy(o + 16, d->v, 12);
    memcpy(o + 28, &ci, 4); memcpy(o + 32, &co, 4); memcpy(o + 52, &d->mn, 4); memcpy(o + 56, &d->mx, 4); memcpy(o + 60, &m, 4); return 1;
}
static void mx_lset(MxL *l, int what, const float *v) {
    switch (what) {
    case 0: if (mx_fin3(v)) memcpy(l->pos, v, 12); break;
    case 1: if (mx_fin3(v)) memcpy(l->vel, v, 12); break;
    case 2: if (mx_fin3(v) && mx_fin3(v + 3)) { memcpy(l->front, v, 12); memcpy(l->top, v + 3, 12); } break;
    case 3: if (v[0] > 0) l->dist = v[0]; break;
    case 4: if (v[0] >= 0) l->doppler = v[0]; break;
    case 5: if (v[0] >= 0) l->rolloff = v[0]; break;
    case 7: { const uint8_t *b = (const uint8_t *)v; float t[3]; memcpy(t, b + 4, 12); if (mx_fin3(t)) memcpy(l->pos, t, 12); memcpy(t, b + 16, 12); if (mx_fin3(t)) memcpy(l->vel, t, 12);
        memcpy(l->front, b + 28, 12); memcpy(l->top, b + 40, 12); memcpy(&l->dist, b + 52, 4); memcpy(&l->rolloff, b + 56, 4); memcpy(&l->doppler, b + 60, 4); break; }
    default: break;
    }
}
static void mx_lis(int what, const float *v, uint32_t apply) {
    AcquireSRWLockExclusive(&mx_lk);
    if (what == 6) {   /* commit: listener and every buffer's deferred 3D settings */
        if (mxl_pmask) { mxl = mxlp; mxl_pmask = 0; }
        for (uint32_t i = 1; i < MX_N; i++) { MxV *w = &mxv[i]; if (w->used && w->pmask) { w->d = w->pd; w->pmask = 0; } }
    } else if (apply) { if (!mxl_pmask) mxlp = mxl; mx_lset(&mxlp, what, v); mxl_pmask = 1; }
    else { mx_lset(&mxl, what, v); if (mxl_pmask) mx_lset(&mxlp, what, v); }
    ReleaseSRWLockExclusive(&mx_lk);
    { static int n; if (n < 6 && (what == 3 || what == 4 || what == 5)) { n++; fprintf(stderr, "[sound] mixer listener %s %.3f\n", what == 3 ? "distance factor" : what == 4 ? "doppler factor" : "rolloff factor", v[0]); } }
}
static int mx_lis_get(void *out) {
    const MxL *l = mxl_pmask ? &mxlp : &mxl; uint8_t *o = (uint8_t *)out; memset(o, 0, 64); uint32_t sz = 64; memcpy(o, &sz, 4);
    memcpy(o + 4, l->pos, 12); memcpy(o + 16, l->vel, 12); memcpy(o + 28, l->front, 12); memcpy(o + 40, l->top, 12); memcpy(o + 52, &l->dist, 4); memcpy(o + 56, &l->rolloff, 4); memcpy(o + 60, &l->doppler, 4); return 1;
}
