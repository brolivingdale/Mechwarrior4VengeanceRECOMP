/* c372: no sound output (Linux / headless build): every call is a no-op, id 0 = guest emulates positions */
#include "audio.h"
int a_init(void) { return 0; }
uint32_t a_buf_new(const void *w, uint32_t b, int t) { (void)w; (void)b; (void)t; return 0; }
uint32_t a_buf_dup(uint32_t id) { (void)id; return 0; }
void a_buf_free(uint32_t id) { (void)id; }
void a_buf_write(uint32_t id, uint32_t o, const void *p, uint32_t n) { (void)id; (void)o; (void)p; (void)n; }
void a_buf_play(uint32_t id, int l) { (void)id; (void)l; }
void a_buf_stop(uint32_t id) { (void)id; }
uint32_t a_buf_status(uint32_t id) { (void)id; return 0; }
void a_buf_pos(uint32_t id, uint32_t *p, uint32_t *w) { (void)id; if (p) *p = 0; if (w) *w = 0; }
void a_buf_setpos(uint32_t id, uint32_t p) { (void)id; (void)p; }
void a_buf_vol(uint32_t id, int32_t v) { (void)id; (void)v; }
void a_buf_pan(uint32_t id, int32_t p) { (void)id; (void)p; }
void a_buf_freq(uint32_t id, uint32_t f) { (void)id; (void)f; }
int a_buf_is3d(uint32_t id) { (void)id; return 0; }
const char *a_buf_kind(uint32_t id) { (void)id; return "none"; }
int a_buf_info(uint32_t id, float *mn, float *mx, int *mode, int32_t *vol, int32_t *att) { (void)id; (void)mn; (void)mx; (void)mode; (void)vol; (void)att; return 0; }
void a_3d(uint32_t id, int w, const float *v, uint32_t a) { (void)id; (void)w; (void)v; (void)a; }
int a_3d_get(uint32_t id, void *o) { (void)id; (void)o; return 0; }
void a_lis(int w, const float *v, uint32_t a) { (void)w; (void)v; (void)a; }
int a_lis_get(void *o) { (void)o; return 0; }
void a_primary_format(const void *w) { (void)w; }

int a_buf_make3d(uint32_t id) { (void)id; return 0; }
int a_is_mixer(void) { return 0; }
