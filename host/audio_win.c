/* c416: Windows sound output. Default: our own software mixer over WASAPI (audio_mix.inc); MW4X64_MIXER=0 or a mixer
   start failure = the real DirectSound backend of c372-c415 (audio_ds.inc, functions dsx_a_*). See audio.h.
   MW4X64_SOUND=0 turns sound off. */
#include "audio_ds.inc"
#include "audio_mix.inc"

static int a_mode;   /* 0 not decided, 1 mixer, 2 DirectSound, -1 off */
int a_is_mixer(void) { return a_mode == 1; }
int a_init(void) {
    if (a_mode) return a_mode > 0;
    const char *e = getenv("MW4X64_SOUND"); if (e && *e == '0') { a_mode = -1; fprintf(stderr, "[sound] off (MW4X64_SOUND=0)\n"); return 0; }
    const char *m = getenv("MW4X64_MIXER");
    if (!(m && *m == '0') && mx_init()) { a_mode = 1; return 1; }
    if (!(m && *m == '0')) fprintf(stderr, "[sound] mixer could not start - using DirectSound\n");
    if (dsx_a_init()) { a_mode = 2; return 1; }
    a_mode = -1; return 0;
}
#define MIX (a_mode == 1)
uint32_t a_buf_new(const void *w, uint32_t bytes, int want3d) { if (!a_init()) return 0; return MIX ? mx_buf_new(w, bytes, want3d) : dsx_a_buf_new(w, bytes, want3d); }
uint32_t a_buf_dup(uint32_t id) { return MIX ? mx_buf_dup(id) : dsx_a_buf_dup(id); }
void a_buf_free(uint32_t id) { if (MIX) mx_buf_free(id); else dsx_a_buf_free(id); }
void a_buf_write(uint32_t id, uint32_t off, const void *p, uint32_t n) { if (MIX) mx_buf_write(id, off, p, n); else dsx_a_buf_write(id, off, p, n); }
void a_buf_play(uint32_t id, int loop) { if (MIX) mx_buf_play(id, loop); else dsx_a_buf_play(id, loop); }
void a_buf_stop(uint32_t id) { if (MIX) mx_buf_stop(id); else dsx_a_buf_stop(id); }
uint32_t a_buf_status(uint32_t id) { return MIX ? mx_buf_status(id) : dsx_a_buf_status(id); }
void a_buf_pos(uint32_t id, uint32_t *play, uint32_t *write) { if (MIX) mx_buf_pos(id, play, write); else dsx_a_buf_pos(id, play, write); }
void a_buf_setpos(uint32_t id, uint32_t pos) { if (MIX) mx_buf_setpos(id, pos); else dsx_a_buf_setpos(id, pos); }
void a_buf_vol(uint32_t id, int32_t v) { if (MIX) mx_buf_vol(id, v); else dsx_a_buf_vol(id, v); }
void a_buf_pan(uint32_t id, int32_t p) { if (MIX) mx_buf_pan(id, p); else dsx_a_buf_pan(id, p); }
void a_buf_freq(uint32_t id, uint32_t f) { if (MIX) mx_buf_freq(id, f); else dsx_a_buf_freq(id, f); }
int a_buf_is3d(uint32_t id) { return MIX ? mx_buf_is3d(id) : dsx_a_buf_is3d(id); }
int a_buf_make3d(uint32_t id) { return MIX ? mx_buf_make3d(id) : dsx_a_buf_make3d(id); }
const char *a_buf_kind(uint32_t id) { return MIX ? mx_buf_kind(id) : dsx_a_buf_kind(id); }
int a_buf_info(uint32_t id, float *mn, float *mx, int *mode, int32_t *vol, int32_t *att) { return MIX ? mx_buf_info(id, mn, mx, mode, vol, att) : dsx_a_buf_info(id, mn, mx, mode, vol, att); }
void a_3d(uint32_t id, int what, const float *v, uint32_t apply) { if (MIX) mx_3d(id, what, v, apply); else dsx_a_3d(id, what, v, apply); }
int a_3d_get(uint32_t id, void *out) { return MIX ? mx_3d_get(id, out) : dsx_a_3d_get(id, out); }
void a_lis(int what, const float *v, uint32_t apply) { if (MIX) mx_lis(what, v, apply); else dsx_a_lis(what, v, apply); }
int a_lis_get(void *out) { return MIX ? mx_lis_get(out) : dsx_a_lis_get(out); }
void a_primary_format(const void *w) { if (MIX) { fprintf(stderr, "[sound] mixer: game primary format request ignored (mixer runs at %u Hz)\n", mx_rate); return; } dsx_a_primary_format(w); }
