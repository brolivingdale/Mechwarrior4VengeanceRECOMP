/* headless renderer (Linux tests, or Windows when Direct3D 11 cannot start) */
#include "render.h"
int r_init(int w, int h, const char *title) { (void)w; (void)h; (void)title; return 0; }
int r_active(void) { return 0; }
void r_pump(void) {}
uint32_t r_tex_new(void) { return 0; }
int r_tex_has_cutout(uint32_t id) { (void)id; return 0; }
uint32_t r_tex_birth(uint32_t id) { return id ? 1u : 0u; }   /* c511 */
void r_tex_upload(uint32_t id, int fmt, int w, int h, const void *data, int pitch) { (void)id; (void)fmt; (void)w; (void)h; (void)data; (void)pitch; }
void r_tex_free(uint32_t id) { (void)id; }
#include <time.h>
double r_now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000.0 + t.tv_nsec / 1e6; }
double r_take_wait_ms(void) { return 0; }
int r_tex_read(uint32_t id, int w, int h, uint8_t *rgba) { (void)id; (void)w; (void)h; (void)rgba; return 0; }
void r_set_target(uint32_t id, int w, int h) { (void)id; (void)w; (void)h; }
void r_clear(uint32_t flags, uint32_t color, float z, int n, const int32_t *r) { (void)flags; (void)color; (void)z; (void)n; (void)r; }
void r_draw(const RState *s, int prim, const RVert *v, int nv, const uint16_t *idx, int ni) { (void)s; (void)prim; (void)v; (void)nv; (void)idx; (void)ni; }
void r_blit(uint32_t id, int tw, int th, const int32_t *s, const int32_t *d, int ck) { (void)id; (void)tw; (void)th; (void)s; (void)d; (void)ck; }
void r_present(void) {}
int r_width(void) { return 0; }
void r_desktop(int *w, int *h) { *w = 1920; *h = 1080; }
void r_set_scale_mode(int m) { (void)m; }
void r_set_options_res(int w, int h) { (void)w; (void)h; }   /* c547 */
int r_height(void) { return 0; }
const char *r_out_dir(void) { return "."; }
int r_next_event(REvent *e) { (void)e; return 0; }
int r_has_focus(void) { return 0; }
/* minimal US layout for headless runs */
static const char *us_sc = "\0\0331234567890-=\b\tqwertyuiop[]\r\0asdfghjkl;'`\0\\zxcvbnm,./";
unsigned r_map_vk(unsigned code, unsigned type) {
    if (type == 2) { if (code >= 'A' && code <= 'Z') return code + 32; if (code >= '0' && code <= '9') return code; if (code == 0x20) return ' '; return 0; }
    if (type == 0) { for (int s = 0; s < 54; s++) { char c = us_sc[s]; if (c && ((code >= 'A' && code <= 'Z' && c == (char)(code + 32)) || (code >= '0' && code <= '9' && c == (char)code))) return s; } return 0; }
    if (type == 1 || type == 3) { if (code < 54) { char c = us_sc[code]; if (c >= 'a' && c <= 'z') return c - 32; if (c >= '0' && c <= '9') return c; } return 0; }
    return 0;
}
int r_key_name(long lparam, char *buf, int n) { unsigned sc = (lparam >> 16) & 0xff; if (n < 2) return 0; char c = sc < 54 ? us_sc[sc] : 0;
    if (c >= 'a' && c <= 'z') c -= 32; if (c > ' ') { buf[0] = c; buf[1] = 0; return 1; } buf[0] = 0; return 0; }
int  r_gdi_dc_begin(int w, int h, const uint32_t *px) { (void)w; (void)h; (void)px; return 0; }
void r_gdi_dc_end(int dc, uint32_t *px) { (void)dc; (void)px; }
int  r_gdi_font(const void *lf) { (void)lf; return 0; }
int  r_gdi_stock_font(int n) { (void)n; return 0; }
void r_gdi_font_free(int id) { (void)id; }
void r_gdi_select_font(int dc, int id) { (void)dc; (void)id; }
void r_gdi_set(int dc, int what, uint32_t v) { (void)dc; (void)what; (void)v; }
int  r_gdi_draw_text(int dc, const char *s, int n, int32_t *rect, unsigned fmt) { (void)dc; (void)s; (void)n; (void)rect; (void)fmt; return 0; }
int  r_gdi_abc(int dc, unsigned first, unsigned last, int32_t *abc) { (void)dc; (void)first; (void)last; (void)abc; return 0; }
int  r_gdi_blt(int ddc, int x, int y, int w, int h, int sdc, int sx, int sy, int sw, int sh, uint32_t rop) { (void)ddc; (void)x; (void)y; (void)w; (void)h; (void)sdc; (void)sx; (void)sy; (void)sw; (void)sh; (void)rop; return 0; }
void r_resize(int w, int h) { (void)w; (void)h; }
void r_game_mode(int w, int h) { (void)w; (void)h; }   /* c535 */
int r_capture_requested(void) { return 0; }
void r_shot(int tag) { (void)tag; }
int r_tex_read_lagged(uint32_t id, int slot, int w, int h, uint8_t *rgba) { (void)id; (void)slot; (void)w; (void)h; (void)rgba; return 0; }
void r_sun_shadow(const float *xyz, int nv, const uint32_t *idx, int ni, const float *m, int size, int cascade) { (void)xyz; (void)nv; (void)idx; (void)ni; (void)m; (void)size; (void)cascade; }
void r_sun_shadow_alpha(const float *v, int nv, const uint32_t *idx, int ni, const uint32_t *bt, int nb, const float *m, int cascade) { (void)v; (void)nv; (void)idx; (void)ni; (void)bt; (void)nb; (void)m; (void)cascade; }
int r_take_shade_toggle(void) { return 0; }
void r_sun_baked(uint32_t tex_id) { (void)tex_id; }
void r_point_lights(const float *d) { (void)d; }
void r_point_shadow(const float *xyz, int nv, const uint32_t *idx, int ni, const float *m6, int face) { (void)xyz; (void)nv; (void)idx; (void)ni; (void)m6; (void)face; }

/* c542: no joystick without Windows */
int r_joy_open(int want, char *name, int *naxes, int *nbuttons, int *pov) { (void)want; name[0] = 0; *naxes = *nbuttons = *pov = 0; return -1; }
int r_joy_poll(uint32_t raw[7], uint32_t *buttons) { (void)raw; (void)buttons; return 0; }
