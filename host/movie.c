/* c376: see movie.h */
#include <stddef.h>
#include <stdio.h>
#define PL_MPEG_IMPLEMENTATION
#include "pl_mpeg.h"
#include "movie.h"
#include "audio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
static double now_s(void) { static LARGE_INTEGER f; LARGE_INTEGER c; if (!f.QuadPart) QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c); return (double)c.QuadPart / f.QuadPart; }
static void sleep_ms(int ms) { Sleep(ms); }
#else
#include <unistd.h>
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static void sleep_ms(int ms) { usleep(ms * 1000); }
#endif

#define NMV 16
#define ABUF_SEC 2.0
typedef struct {
    plm_t *p; int w, h; double fps, dur;
    int running, ended, have_pic; double t0, tpause;   /* movie time = now - t0 while running */
    double vt;                                          /* time of the picture last shown */
    uint32_t ab; int rate; uint32_t ab_size; uint64_t ab_written;   /* host sound buffer (16-bit stereo ring) */
    int16_t *pcm;
} Movie;
static Movie mv[NMV];

int mv_open(const char *path) {
    int i; for (i = 1; i < NMV; i++) if (!mv[i].p) break; if (i >= NMV) return 0;
    plm_t *p = plm_create_with_filename(path);
    if (!p) { fprintf(stderr, "[movie] cannot open %s\n", path); return 0; }
    if (!plm_probe(p, 5000 * 1024)) { fprintf(stderr, "[movie] %s: no MPEG-1 video/audio found\n", path); plm_destroy(p); return 0; }
    Movie *m = &mv[i]; memset(m, 0, sizeof *m); m->p = p;
    plm_set_loop(p, 0);
    m->w = plm_get_width(p); m->h = plm_get_height(p); m->fps = plm_get_framerate(p); if (m->fps <= 1) m->fps = 25; m->dur = plm_get_duration(p);
    m->vt = -1;
    if (plm_get_num_audio_streams(p) > 0) { plm_set_audio_enabled(p, 1); plm_set_audio_stream(p, 0); m->rate = plm_get_samplerate(p); } else plm_set_audio_enabled(p, 0);
    if (m->rate > 0) {
        m->ab_size = ((uint32_t)(m->rate * ABUF_SEC) & ~3u) * 4;
        uint8_t wfx[18] = {0}; uint16_t v16; uint32_t v32;
        v16 = 1; memcpy(wfx, &v16, 2); v16 = 2; memcpy(wfx + 2, &v16, 2); v32 = (uint32_t)m->rate; memcpy(wfx + 4, &v32, 4); v32 = (uint32_t)m->rate * 4; memcpy(wfx + 8, &v32, 4);
        v16 = 4; memcpy(wfx + 12, &v16, 2); v16 = 16; memcpy(wfx + 14, &v16, 2);
        m->ab = a_buf_new(wfx, m->ab_size, 0);
        if (m->ab) { void *z = calloc(1, m->ab_size); if (z) { a_buf_write(m->ab, 0, z, m->ab_size); free(z); } }
    }
    fprintf(stderr, "[movie] %s: %dx%d %.2f fps %.1f s, sound %d Hz%s\n", path, m->w, m->h, m->fps, m->dur, m->rate, m->ab ? "" : (m->rate ? " (no sound output)" : ""));
    return i;
}
static Movie *get(int h) { return (h > 0 && h < NMV && mv[h].p) ? &mv[h] : NULL; }
void mv_close(int h) { Movie *m = get(h); if (!m) return; if (m->ab) { a_buf_stop(m->ab); a_buf_free(m->ab); } plm_destroy(m->p); free(m->pcm); memset(m, 0, sizeof *m); }
void mv_info(int h, int *w, int *hgt, double *fps, double *dur) { Movie *m = get(h); if (!m) { *w = 320; *hgt = 240; *fps = 30; *dur = 0; return; } *w = m->w; *hgt = m->h; *fps = m->fps; *dur = m->dur; }
double mv_time(int h) { Movie *m = get(h); if (!m) return 0; return m->running ? now_s() - m->t0 : m->tpause; }
void mv_volume(int h, int32_t v) { Movie *m = get(h); if (m && m->ab) a_buf_vol(m->ab, v); }
int mv_ended(int h) { Movie *m = get(h); return !m || m->ended; }
void mv_run(int h, int run) {
    Movie *m = get(h); if (!m || run == m->running) return;
    if (run) { m->t0 = now_s() - m->tpause; m->running = 1; if (m->ab && !m->ended) a_buf_play(m->ab, 1); }
    else { m->tpause = now_s() - m->t0; m->running = 0; if (m->ab) a_buf_stop(m->ab); }
}
void mv_rewind(int h) {
    Movie *m = get(h); if (!m) return;
    plm_rewind(m->p); m->ended = 0; m->vt = -1; m->tpause = 0; m->t0 = now_s();
    if (m->ab) { a_buf_stop(m->ab); void *z = calloc(1, m->ab_size); if (z) { a_buf_write(m->ab, 0, z, m->ab_size); free(z); } a_buf_setpos(m->ab, 0); m->ab_written = 0; if (m->running) a_buf_play(m->ab, 1); }
}
static void feed_audio(Movie *m, double t) {   /* keep the sound ring 0.25-0.5 s ahead of the movie clock */
    if (!m->ab || m->ended) return;
    double ahead = (double)m->ab_written / 4.0 / m->rate - t;
    if (ahead < -0.2) { m->ab_written = (uint64_t)((t + 0.05) * m->rate) * 4; }   /* fell behind (game stalled): skip */
    for (int n = 0; n < 64 && (double)m->ab_written / 4.0 / m->rate - t < 0.5; n++) {
        plm_samples_t *s = plm_decode_audio(m->p); if (!s) break;
        if (!m->pcm) m->pcm = malloc(PLM_AUDIO_SAMPLES_PER_FRAME * 2 * sizeof(int16_t)); if (!m->pcm) return;
        int cnt = (int)s->count; for (int k = 0; k < cnt * 2; k++) { float v = s->interleaved[k]; if (v > 1) v = 1; if (v < -1) v = -1; m->pcm[k] = (int16_t)(v * 32767); }
        uint32_t bytes = (uint32_t)cnt * 4, off = (uint32_t)(m->ab_written % m->ab_size), first = bytes < m->ab_size - off ? bytes : m->ab_size - off;
        a_buf_write(m->ab, off, m->pcm, first); if (first < bytes) a_buf_write(m->ab, 0, (uint8_t *)m->pcm + first, bytes - first);
        m->ab_written += bytes;
    }
}
int mv_update(int h, uint8_t *rgba, int wait) {
    Movie *m = get(h); if (!m) return -1; if (m->ended) return -1;
    if (!m->running) mv_run(h, 1);
    double t = now_s() - m->t0, next = m->vt < 0 ? 0 : m->vt + 1.0 / m->fps;
    if (wait && t < next) { int ms = (int)((next - t) * 1000); if (ms > 100) ms = 100; if (ms > 0) sleep_ms(ms); t = now_s() - m->t0; }
    feed_audio(m, t);
    plm_frame_t *f = NULL, *g;
    while ((m->vt < 0 || m->vt + 1.0 / m->fps <= t + 0.001) && (g = plm_decode_video(m->p))) { f = g; m->vt = g->time; if (m->vt + 1.0 / m->fps > t) break; }
    if (!f) {
        if (plm_has_ended(m->p) || (m->dur > 0 && t > m->dur + 1.0)) { m->ended = 1; if (m->ab) a_buf_stop(m->ab); return -1; }
        return 0;
    }
    plm_frame_to_rgba(f, rgba, m->w * 4);
    for (int k = 0; k < m->w * m->h; k++) rgba[4 * k + 3] = 255;
    return 1;
}
