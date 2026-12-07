/* Native renderer interface used by the DirectDraw7/Direct3D7 emulation (ddraw.inc).
   Windows: render_d3d11.c (real window + Direct3D 11). Linux / headless: render_null.c.
   All data passed here is already in host form: vertices converted to RVert, textures to RGBA8 or BCn blocks. */
#pragma once
#include <stdint.h>

typedef struct { float x, y, z, w; float nx, ny, nz; uint32_t diffuse, specular; float u0, v0, u1, v1; } RVert;

/* texture formats accepted by r_tex_upload */
enum { RF_RGBA8 = 0, RF_BC1 = 1, RF_BC2 = 2, RF_BC3 = 3 };

/* everything the draw needs from the D3D7 state (copied from the emulation's tables) */
typedef struct {
    uint32_t rs[256];               /* D3DRENDERSTATETYPE values */
    uint32_t tss[2][32];            /* texture stage states, stages 0..1 */
    uint32_t tex[2];                /* texture ids (0 = none) */
    int rhw;                        /* vertices are pre-transformed (XYZRHW) */
    int has_diffuse, has_specular, has_normal, ntex;
    float world[16], view[16], proj[16];
    float texm[2][16];              /* c370: D3DTS_TEXTURE0/1 (texture transforms; used when TSS 24 TEXTURETRANSFORMFLAGS is set) */
    float vp_x, vp_y, vp_w, vp_h, vp_minz, vp_maxz;
    float mat_diffuse[4], mat_ambient[4], mat_specular[4], mat_emissive[4], mat_power;
    int nlights;
    struct { int type; float diffuse[4], specular[4], ambient[4], pos[3], dir[3], range, att0, att1, att2; } light[4];
    float shm[16];                  /* c429: sun shadow: (sx*w, sy*w, w, 1) -> (u, v, depth, 1) of the sun shadow map (row vector, [row*4+col]) */
    float shp[4];                   /* c429: receive (0/1), darkness in full shadow, PCF texel size, depth bias */
    float shm2[16];                 /* c434: (sx*w, sy*w, w, 1) -> (u, v) of the mission's baked shadow mask */
    float shb[4];                   /* c434: baked mask on (0/1); c438 [1] baked near; c443 [2] far cascade on, [3] far bias */
    float shm3[16];                 /* c443: (sx*w, sy*w, w, 1) -> far cascade (u, v, depth) */
    float shq[16];                  /* c449: (sx*w, sy*w, w, 1) -> world position (point lights) */
    int decal_mul;                  /* c468: damage mark drawn as a 2x multiply over the lit surface (set per draw by shadow.inc) */
    int decal_nozw;                 /* c473: damage mark drawn without depth write (set per draw) */
    int pl_noground;                /* c582: ground receiver - weapon / explosion light is not kept out of the sun shadow (set per draw) */
} RState;

int  r_init(int w, int h, const char *title);   /* 1 = native renderer running */
int  r_active(void);
void r_pump(void);                               /* keep the native window responsive */
uint32_t r_tex_new(void);
int r_tex_has_cutout(uint32_t id);
uint32_t r_tex_birth(uint32_t id);   /* c511: creation serial of a texture id (0 = none) */
void r_tex_upload(uint32_t id, int fmt, int w, int h, const void *data, int pitch);
void r_tex_free(uint32_t id);
double r_now_ms(void);                            /* c370: high-resolution clock */
double r_take_wait_ms(void);                      /* c370: time spent in Present + frame cap since the last call */
int  r_tex_read(uint32_t id, int w, int h, uint8_t *rgba);   /* c370: GPU render target -> RGBA8 rows (w*4 bytes); 1 = ok */
int  r_tex_read_lagged(uint32_t id, int slot, int w, int h, uint8_t *rgba);   /* c379: read back 2 frames late, no GPU stall */
/* render targets: id 0 = the window's back buffer, else a texture id used as render target */
void r_set_target(uint32_t tex_id, int w, int h);
void r_clear(uint32_t flags, uint32_t color, float z, int nrect, const int32_t *rects);
void r_draw(const RState *s, int prim, const RVert *v, int nv, const uint16_t *idx, int ni);
/* 2D copy of a texture onto the current back buffer (DirectDraw Blt to the screen) */
void r_blit(uint32_t tex_id, int tex_w, int tex_h, const int32_t *src, const int32_t *dst, int use_ckey);
void r_present(void);
int  r_take_shade_toggle(void);                   /* c432: Ctrl+F12 pressed since the last call (sun shadows <-> the game's own shading) */
void r_point_lights(const float *d);           /* c449: PL_FLOATS floats: info(n, shadow on, 0, 0), campos, pos+outer[8], colour+inner[8], face matrices[6] (b4) */
void r_point_shadow(const float *xyz, int nv, const uint32_t *idx, int ni, const float *m6, int face);   /* c449: 6-face point light shadow atlas (t5) */
#define PL_FLOATS 240   /* c618: + shw[4] (sun shadow world -> map rows, normal offset; 224..239) */   /* c613: + rnp, rnq (enhanced rain, 216..223) */   /* c511: + host light spot directions hld[8] (floats 168..199); c601: + fxsun, fxcol, fxp (204..215) */
void r_sun_baked(uint32_t tex_id);                /* c434: texture with the mission's baked shadow mask (0 = none), bound to t3 */
void r_sun_shadow(const float *xyz, int nv, const uint32_t *idx, int ni, const float *m, int size, int cascade);
void r_sun_shadow_alpha(const float *v, int nv, const uint32_t *idx, int ni, const uint32_t *bt, int nb, const float *m, int cascade);   /* c463: alpha-tested casters (x y z u v ref), after r_sun_shadow */   /* c443: cascade 0 near, 1 far */   /* c429: render the sun shadow map from world-space casters (m: world -> ndc, row vector [row*4+col]); nv = 0 clears it */
void r_hud_rect(float x0, float y0, float x1, float y1, uint32_t argb);   /* c420: flat HUD rectangle in the game's 800x600 HUD coordinates (screen target only) */
void r_resize(int w, int h);
int  r_capture_requested(void);                  /* F12 pressed: dump the next frame */
void r_shot(int tag);                            /* save the back buffer as shot_<tag>.bmp */                     /* the game's screen resolution changed */
int  r_width(void);
void r_desktop(int *w, int *h);
void r_set_options_res(int w, int h);              /* c547: the game's selected resolution (0x78a2fc / 0x78a300), every present */
void r_set_scale_mode(int m);                    /* c374: 0 centered 1:1, 1 stretched, 2 stretched keeping aspect (the mod's menustretch) */                 /* c373: the real monitor size in pixels (MW4X64_DESKTOP=WxH overrides) */
/* input from the native window; coordinates are back-buffer pixels */
enum { RE_KEYDOWN = 1, RE_KEYUP, RE_CHAR, RE_MOVE, RE_BDOWN, RE_BUP, RE_WHEEL, RE_FOCUS, RE_ACTIVE, RE_RAWMOUSE };   /* RE_RAWMOUSE: a=dx b=dy (raw mouse counts, not limited by the window edge) */
typedef struct { int type, a, b, c; } REvent;   /* key: a = VK, b = scan code | extended << 8, c = repeat; button: a = 0 L / 1 R / 2 M, b,c = x,y; move: a,b = x,y; wheel: a = delta */
int  r_next_event(REvent *e);
int  r_has_focus(void);
unsigned r_map_vk(unsigned code, unsigned type);   /* MapVirtualKey */
int  r_key_name(long lparam, char *buf, int n);     /* GetKeyNameText */
const char *r_out_dir(void);         /* folder for diagnostic pictures */
int  r_height(void);
/* real GDI text (game fonts are drawn with GDI into DirectDraw surfaces). All return 0 when unavailable (headless).
   dc 0 = a scratch memory DC (for metrics on the screen DC); pixels are 0x00RRGGBB, top-down, w*h. */
int  r_gdi_dc_begin(int w, int h, const uint32_t *px);
void r_gdi_dc_end(int dc, uint32_t *px);
int  r_gdi_font(const void *logfonta);            /* 60-byte LOGFONTA -> font id */
int  r_gdi_stock_font(int n);                     /* GetStockObject font -> font id */
void r_gdi_font_free(int id);
void r_gdi_select_font(int dc, int id);
void r_gdi_set(int dc, int what, uint32_t v);     /* 0 text colour, 1 background colour, 2 background mode */
int  r_gdi_draw_text(int dc, const char *s, int n, int32_t *rect, unsigned fmt);
int  r_gdi_abc(int dc, unsigned first, unsigned last, int32_t *abc);
int  r_gdi_blt(int ddc, int x, int y, int w, int h, int sdc, int sx, int sy, int sw, int sh, uint32_t rop);
