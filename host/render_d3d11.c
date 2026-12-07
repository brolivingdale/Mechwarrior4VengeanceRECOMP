/* Direct3D 11 backend for the Direct3D 7 emulation: a real window, textures, fixed-function emulation in shaders.
   Single-threaded: called from the guest thread that owns the D3D7 device. */
#ifdef _WIN32
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "render.h"

static HWND hwnd;

/* -1 hides the scoreboard. Page Up/Down advances one page per press. */
int r_skirmish_score_page(void) {
    static int page, held;
    if (!hwnd || GetForegroundWindow() != hwnd || !(GetAsyncKeyState(VK_TAB) & 0x8000)) {
        held = 0;
        return -1;
    }
    int direction = (GetAsyncKeyState(VK_NEXT) & 0x8000) ? 1 :
                    (GetAsyncKeyState(VK_PRIOR) & 0x8000) ? -1 : 0;
    if (direction && !held) page = (page + direction + 4) % 4;
    held = direction;
    return page;
}

static int win_w, win_h, active;
static int menu_w, menu_h;
static ID3D11Device *dev;
static ID3D11DeviceContext *ctx;
static IDXGISwapChain *swap;
static ID3D11RenderTargetView *bb_rtv;   /* c374: the game's screen = an offscreen texture (gbb) of the game's resolution */
static ID3D11RenderTargetView *sw_rtv; static int sw_w, sw_h; static UINT sw_flags, sw_tear;   /* c376: 2048 = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING (true no-vsync) */   /* the swap chain = the window's client size */
static int scale_mode = 2; static int dst_x, dst_y, dst_w, dst_h;   /* menu/screen scaling: 0 centered 1:1, 1 stretched, 2 stretched keeping aspect */
static ID3D11Texture2D *bb_depth; static ID3D11DepthStencilView *bb_dsv;
static ID3D11VertexShader *vs_main, *vs_blit;
static ID3D11PixelShader *ps_main, *ps_blit;
static ID3D11InputLayout *layout;
static ID3D11Buffer *vbuf, *ibuf, *cb_vs, *cb_ps, *cb_blit, *cb_pl;
static ID3D11ShaderResourceView *white_srv;
#define VB_VERTS (1 << 18)
#define IB_IDX (1 << 20)
static int vb_pos, ib_pos;
/* current target */
static ID3D11RenderTargetView *cur_rtv; static ID3D11DepthStencilView *cur_dsv; static int cur_w, cur_h;

static void rlog(const char *fmt, ...) { va_list ap; va_start(ap, fmt); fprintf(stderr, "[dx11] "); vfprintf(stderr, fmt, ap); fprintf(stderr, "\n"); va_end(ap); }

/* ---- textures ---- */
#define NTEX 16384
struct rtex { ID3D11Texture2D *t; ID3D11ShaderResourceView *srv; ID3D11RenderTargetView *rtv; ID3D11Texture2D *dt; ID3D11DepthStencilView *dsv; int w, h, fmt, used, mips; uint64_t up_frame; int up_streak; uint32_t birth; uint8_t cutout; };   /* c511: birth = creation serial (a reused id gets a new one) */   /* c397: up_*: re-uploaded every frame (shadow pictures) */
static int mips_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("MW4X64_MIPMAPS"); v = !(e && *e == '0'); } return v; }
/* c375: DXT1/3/5 blocks -> RGBA8 (so every texture can get a generated mip chain) */
static void bc_color(const uint8_t *b, uint8_t out[4][4], int dxt1) {
    uint16_t c0 = (uint16_t)(b[0] | b[1] << 8), c1 = (uint16_t)(b[2] | b[3] << 8);
    int r0 = (c0 >> 11) * 255 / 31, g0 = ((c0 >> 5) & 63) * 255 / 63, b0 = (c0 & 31) * 255 / 31, r1 = (c1 >> 11) * 255 / 31, g1 = ((c1 >> 5) & 63) * 255 / 63, b1 = (c1 & 31) * 255 / 31;
    out[0][0] = r0; out[0][1] = g0; out[0][2] = b0; out[0][3] = 255; out[1][0] = r1; out[1][1] = g1; out[1][2] = b1; out[1][3] = 255;
    if (c0 > c1 || !dxt1) { out[2][0] = (2 * r0 + r1) / 3; out[2][1] = (2 * g0 + g1) / 3; out[2][2] = (2 * b0 + b1) / 3; out[2][3] = 255;
                            out[3][0] = (r0 + 2 * r1) / 3; out[3][1] = (g0 + 2 * g1) / 3; out[3][2] = (b0 + 2 * b1) / 3; out[3][3] = 255; }
    else { out[2][0] = (r0 + r1) / 2; out[2][1] = (g0 + g1) / 2; out[2][2] = (b0 + b1) / 2; out[2][3] = 255; out[3][0] = out[3][1] = out[3][2] = 0; out[3][3] = 0; }
}
static uint8_t *bc_buf; static size_t bc_cap;
static const uint8_t *bc_decode(int fmt, int w, int h, const uint8_t *src, int pitch) {   /* w, h multiples of 4; pitch = bytes per block row */
    size_t need = (size_t)w * h * 4; if (need > bc_cap) { free(bc_buf); bc_buf = malloc(need); bc_cap = bc_buf ? need : 0; } if (!bc_buf) return NULL;
    int bs = fmt == RF_BC1 ? 8 : 16;
    for (int by = 0; by < h / 4; by++) for (int bx = 0; bx < w / 4; bx++) {
        const uint8_t *b = src + (size_t)by * pitch + (size_t)bx * bs; uint8_t pal[4][4]; uint8_t alpha[16];
        for (int k = 0; k < 16; k++) alpha[k] = 255;
        if (fmt == RF_BC2) { for (int k = 0; k < 16; k++) { int v = (b[k / 2] >> (4 * (k & 1))) & 15; alpha[k] = (uint8_t)(v * 17); } b += 8; }
        else if (fmt == RF_BC3) { int a0 = b[0], a1 = b[1], ap[8]; ap[0] = a0; ap[1] = a1;
            if (a0 > a1) for (int k = 1; k < 7; k++) ap[k + 1] = ((7 - k) * a0 + k * a1) / 7; else { for (int k = 1; k < 5; k++) ap[k + 1] = ((5 - k) * a0 + k * a1) / 5; ap[6] = 0; ap[7] = 255; }
            uint64_t bits = 0; for (int k = 0; k < 6; k++) bits |= (uint64_t)b[2 + k] << (8 * k);
            for (int k = 0; k < 16; k++) alpha[k] = (uint8_t)ap[(bits >> (3 * k)) & 7]; b += 8; }
        bc_color(b, pal, fmt == RF_BC1);
        uint32_t idx = (uint32_t)(b[4] | b[5] << 8 | b[6] << 16 | (uint32_t)b[7] << 24);
        for (int k = 0; k < 16; k++) { int px = bx * 4 + (k & 3), py = by * 4 + (k >> 2); uint8_t *o = bc_buf + ((size_t)py * w + px) * 4; const uint8_t *c = pal[(idx >> (2 * k)) & 3];
            o[0] = c[0]; o[1] = c[1]; o[2] = c[2]; o[3] = fmt == RF_BC1 ? c[3] : alpha[k]; }
    }
    return bc_buf;
}
static struct rtex texs[NTEX];
static int ntex_hi = 1;

/* ---- shaders ---- */
static const char *HLSL =
"cbuffer VSC : register(b0) {\n"
"  row_major float4x4 world; row_major float4x4 view; row_major float4x4 proj;\n"
"  float4 rt;      /* target w, h, rhw flag, lighting flag */\n"
"  float4 vflags;  /* has diffuse, has specular, has normal, colorvertex */\n"
"  float4 fogp;    /* start, end, density, mode (0 none / use specular alpha, 1 exp, 2 exp2, 3 linear) */\n"
"  float4 fogsrc;  /* x: 1 = table fog (pixel depth), 0 = vertex */\n"
"  float4 matD, matA, matS, matE, amb;\n"
"  float4 ltype[4]; float4 lcol[4]; float4 lamb[4]; float4 lpos[4]; float4 ldir[4]; float4 latt[4];\n"
"  float4 nl;\n"
"  row_major float4x4 texm0; row_major float4x4 texm1;\n"
"  float4 tgen[2];  /* c370 per stage: TCI mode (0 pass, 1 cam normal, 2 cam position, 3 reflection), TTFF count, projected, unused */\n"
"  row_major float4x4 shm; float4 shp;   /* c429: sun shadow map coordinates from (sx*w, sy*w, w, 1); shp.x = receive */\n"
"  row_major float4x4 shm2; float4 shp3; /* c434: baked mission shadow mask coordinates; shp3.x = mask on, c443 .y = far cascade on */\n"
"  row_major float4x4 shm3;              /* c443: far cascade coordinates */\n"
"  row_major float4x4 shq;               /* c449: (sx*w, sy*w, w, 1) -> world position */\n"
"};\n"
"cbuffer PSC : register(b1) {\n"
"  int4 cop[2]; int4 aop[2];   /* op, arg1, arg2, texcoord index */\n"
"  float4 tfactor; float4 fogcolor;\n"
"  int4 misc;   /* alpha test enable, alpha func, colorkey enable, specular enable */\n"
"  float4 misc2; /* alpha ref, fog enable, tex0 bound, tex1 bound */\n"
"  float4 shp2;  /* c429: sun shadow receive, darkness, PCF texel size, depth bias */\n"
"  float4 shb2;  /* c434: baked mask on */\n"
"  float4 fx2;   /* c468: .x = damage mark as a 2x multiply of the lit surface under it; c582 .y = ground receiver */\n"
"};\n"
"#ifndef NOSUN\n"
"Texture2D<float> tsh : register(t2); SamplerComparisonState scmp : register(s2);\n"
"Texture2D tbk : register(t3); SamplerState sbk : register(s3);\n"
"Texture2D<float> tsf : register(t4);\n"
"Texture2D<float> tpl : register(t5);\n"
"cbuffer PLC : register(b4) { float4 plinfo; float4 plcam; float4 plp[8]; float4 plc[8]; row_major float4x4 plm[6]; float4 hld[8]; float4 gsc; float4 fxsun; float4 fxcol; float4 fxp; float4 rnp; float4 rnq; float4 shw[4]; };   /* c601: fxsun = to the sun + on, fxcol = sun colour + strength, fxp = power, rim, gloss min, gloss threshold */   /* c514: gsc = shadow colour (rgb, per channel) for receivers whose darkness is < 0 */   /* c511: hld = host light spot direction + cos cutoff (w 0 = point light); plinfo.w host lights in slots 7, 6, ... */   /* c449 point lights: n, shadow on, face texel */\n"
"float plvis(float3 wp, float3 D) {   /* D = light -> point; 6 faces in a 3 x 2 atlas */\n"
"  float3 a = abs(D); int f = a.x >= a.y && a.x >= a.z ? (D.x > 0 ? 0 : 1) : (a.y >= a.z ? (D.y > 0 ? 2 : 3) : (D.z > 0 ? 4 : 5));\n"
"  float4 c = mul(float4(wp, 1), plm[f]); if (c.w <= 0.01) return 1; c.xyz /= c.w;\n"
"  float2 uv = float2(clamp(c.x * 0.5 + 0.5, plinfo.z, 1 - plinfo.z) + (f % 3), clamp(0.5 - c.y * 0.5, plinfo.z, 1 - plinfo.z) + (f / 3)) / float2(3, 2);\n"
"  return tpl.SampleCmpLevelZero(scmp, uv, c.z);\n"
"}\n"
"#endif\n"
"Texture2D t0 : register(t0); Texture2D t1 : register(t1);\n"
"SamplerState s0 : register(s0); SamplerState s1 : register(s1);\n"
"struct VSIn { float4 pos : POSITION; float3 nrm : NORMAL; float4 dif : COLOR0; float4 spe : COLOR1; float4 uv : TEXCOORD0; };\n"
"struct PSIn { float4 pos : SV_Position; float4 dif : COLOR0; float4 spe : COLOR1; float4 t0c : TEXCOORD0; float4 t1c : TEXCOORD2; float fog : TEXCOORD1; float4 shc : TEXCOORD3; float4 shb : TEXCOORD4; float4 shf : TEXCOORD5; float4 wpp : TEXCOORD6; float4 nrm : TEXCOORD7; };\n"
"float fogf(float d) {\n"
"  if (fogp.w == 3) return saturate((fogp.y - d) / max(fogp.y - fogp.x, 1e-6));\n"
"  if (fogp.w == 1) return saturate(exp(-d * fogp.z));\n"
"  if (fogp.w == 2) return saturate(exp(-(d * fogp.z) * (d * fogp.z)));\n"
"  return 1;\n"
"}\n"
"float4 texgen(int k, float2 uv, float3 cp, float3 cn) {\n"
"  float4 g = tgen[k]; float4 v = float4(uv, 1, 0);\n"
"  if (g.x == 1) v = float4(cn, 1); else if (g.x == 2) v = float4(cp, 1);\n"
"  else if (g.x == 3) { float3 e = normalize(cp); v = float4(e - 2 * dot(e, cn) * cn, 1); }\n"
"  if (g.y > 0) v = mul(v, k == 0 ? texm0 : texm1);\n"
"  float dv = 1; if (g.z > 0) dv = g.y >= 4 ? v.w : g.y == 3 ? v.z : g.y == 2 ? v.y : 1;\n"
"  return float4(v.xy, 0, dv);\n"
"}\n"
"PSIn vsmain(VSIn i) {\n"
"  PSIn o; float4 dif = vflags.x > 0 ? i.dif.bgra : float4(1,1,1,1); float4 spe = vflags.y > 0 ? i.spe.bgra : float4(0,0,0,1);\n"
"  float depth; o.t0c = float4(i.uv.xy, 0, 1); o.t1c = float4(i.uv.zw, 0, 1); o.shc = float4(0, 0, 0, 1); o.shb = float4(-1, -1, 0, 1); o.shf = float4(-1, -1, 0, 1); o.wpp = float4(0, 0, 0, 1); o.nrm = float4(0, 0, 0, 0);\n"
"  if (rt.z > 0) {\n"
"    float w = i.pos.w > 0 ? 1.0 / i.pos.w : 1.0;\n"
"    float x = (i.pos.x + 0.5) / rt.x * 2 - 1, y = 1 - (i.pos.y + 0.5) / rt.y * 2;\n"
"    o.pos = float4(x * w, y * w, i.pos.z * w, w); depth = w;\n"
"    if (shp.x > 0) o.shc = mul(float4(i.pos.x * w, i.pos.y * w, w, 1), shm);\n"
"    if (shp.x > 0 && shp3.x > 0) o.shb = mul(float4(i.pos.x * w, i.pos.y * w, w, 1), shm2);\n"
"    if (shp.x > 0 && shp3.y > 0) o.shf = mul(float4(i.pos.x * w, i.pos.y * w, w, 1), shm3);\n"
"    if (shp.x > 0) o.wpp = mul(float4(i.pos.x * w, i.pos.y * w, w, 1), shq);   /* c449 */\n"
"    o.nrm = float4(i.nrm, 0);   /* c601: world normal from shadow.inc (metal surfaces), 0 elsewhere */\n"
"  } else {\n"
"    float4 wp = mul(float4(i.pos.xyz, 1), world); float4 vp = mul(wp, view); o.pos = mul(vp, proj); depth = vp.z;\n"
"    if (tgen[0].x != 0 || tgen[0].y != 0 || tgen[1].x != 0 || tgen[1].y != 0) {\n"
"      float3 cn = normalize(mul(mul(i.nrm, (float3x3)world), (float3x3)view) + 1e-9);\n"
"      o.t0c = texgen(0, i.uv.xy, vp.xyz, cn); o.t1c = texgen(1, i.uv.zw, vp.xyz, cn); }\n"
"    if (rt.w > 0 && vflags.z > 0) {\n"
"      float3 n = normalize(mul(i.nrm, (float3x3)world));\n"
"      float4 md = (vflags.w > 0 && vflags.x > 0) ? dif : matD;\n"
"      float3 c = matE.rgb + amb.rgb * matA.rgb; float3 s = 0;\n"
"      for (int k = 0; k < (int)nl.x; k++) {\n"
"        float3 L; float att = 1;\n"
"        if (ltype[k].x == 3) L = -normalize(ldir[k].xyz);\n"
"        else { float3 d = lpos[k].xyz - wp.xyz; float dl = length(d); L = d / max(dl, 1e-6);\n"
"               att = (latt[k].w > 0 && dl > latt[k].w) ? 0 : 1 / max(latt[k].x + latt[k].y * dl + latt[k].z * dl * dl, 1e-6); }\n"
"        c += lamb[k].rgb * matA.rgb * att + saturate(dot(n, L)) * lcol[k].rgb * md.rgb * att;\n"
"      }\n"
"      dif = float4(saturate(c), md.a);\n"
"    }\n"
"  }\n"
"  o.dif = dif; o.spe = spe;\n"
"  o.fog = (fogsrc.x > 0 || fogp.w > 0) ? fogf(depth) : spe.a;\n"
"  return o;\n"
"}\n"
"float4 arg(int a, float4 cur, float4 tex, float4 dif, float4 spe) {\n"
"  int s = a & 15; float4 v = cur;\n"
"  if (s == 0) v = dif; else if (s == 2) v = tex; else if (s == 3) v = tfactor; else if (s == 4) v = spe;\n"
"  if (a & 0x10) v = 1 - v; if (a & 0x20) v = v.aaaa; return v;\n"
"}\n"
"float4 top(int o, float4 x, float4 y, float4 dif, float4 tex, float4 cur) {\n"
"  if (o == 2) return x; if (o == 3) return y; if (o == 4) return x * y; if (o == 5) return saturate(2 * x * y);\n"
"  if (o == 6) return saturate(4 * x * y); if (o == 7) return saturate(x + y); if (o == 8) return saturate(x + y - 0.5);\n"
"  if (o == 9) return saturate(2 * (x + y - 0.5)); if (o == 10) return saturate(x - y); if (o == 11) return saturate(x + y - x * y);\n"
"  if (o == 12) return lerp(y, x, dif.a); if (o == 13) return lerp(y, x, tex.a); if (o == 14) return lerp(y, x, tfactor.a);\n"
"  if (o == 15) return saturate(x + y * (1 - tex.a)); if (o == 16) return lerp(y, x, cur.a);\n"
"  if (o == 18) return saturate(float4(x.rgb + x.a * y.rgb, x.a)); if (o == 19) return saturate(float4(x.rgb * y.rgb + x.a, x.a));\n"
"  if (o == 20) return saturate(float4((1 - x.a) * y.rgb + x.rgb, x.a)); if (o == 21) return saturate(float4((1 - x.rgb) * y.rgb + x.a, x.a));\n"
"  if (o == 24) { float d = saturate(dot(x.rgb - 0.5, y.rgb - 0.5) * 4); return float4(d, d, d, d); }\n"
"  return x * y;\n"
"}\n"
"#ifndef NORAIN\n"
"/* c613: enhanced rain helpers - hashes / value noise / ripple rings (cell coordinates wrapped to keep sin() precise) */\n"
"float2 rnwrap(float2 c) { return c - 289.0 * floor(c / 289.0); }\n"
"float rnh1(float2 c) { c = rnwrap(c); return frac(sin(dot(c, float2(127.1, 311.7))) * 43758.5453); }\n"
"float2 rnh2(float2 c) { c = rnwrap(c); return frac(sin(float2(dot(c, float2(127.1, 311.7)), dot(c, float2(269.5, 183.3)))) * 43758.5453); }\n"
"float rnoise(float2 p) { float2 c = floor(p), f = p - c; f = f * f * (3.0 - 2.0 * f);\n"
"  return lerp(lerp(rnh1(c), rnh1(c + float2(1, 0)), f.x), lerp(rnh1(c + float2(0, 1)), rnh1(c + float2(1, 1)), f.x), f.y); }\n"
"float rnripple(float2 p, float t) { float s = 0;\n"
"  [unroll] for (int k = 0; k < 2; k++) { float2 q = p * 1.6 + k * 0.37; float2 c = floor(q), f = q - c; float2 h = rnh2(c + k * 17.0);\n"
"    float ph = frac(t * (0.8 + 0.4 * h.x) + h.y); float d = length(f - (0.3 + 0.4 * h.yx)); float r = ph * 0.42;\n"
"    s += saturate(1.0 - abs(d - r) * 22.0) * (1.0 - ph) * step(h.x, 0.75); }\n"
"  return s; }\n"
"#endif\n"
"float4 psmain(PSIn i) : SV_Target {\n"
"  float4 cur = i.dif, tex0 = float4(1,1,1,1);\n"
"  float2 uva = i.t0c.xy / (abs(i.t0c.w) > 1e-8 ? i.t0c.w : 1e-8), uvb = i.t1c.xy / (abs(i.t1c.w) > 1e-8 ? i.t1c.w : 1e-8);\n"
"  float2 dax = ddx(uva), day = ddy(uva), dbx = ddx(uvb), dby = ddy(uvb);\n"
"  float3 wpdx = ddx(i.wpp.xyz), wpdy = ddy(i.wpp.xyz);   /* c449: face normal for the point lights (outside flow control) */\n"
"  [unroll] for (int s = 0; s < 2; s++) {\n"
"    if (cop[s].x <= 1) break;\n"
"    bool sb = cop[s].w == 1; float2 uv = sb ? uvb : uva, gx = sb ? dbx : dax, gy = sb ? dby : day;\n"
"    float4 tex = s == 0 ? (misc2.z > 0 ? t0.SampleGrad(s0, uv, gx, gy) : float4(1,1,1,1)) : (misc2.w > 0 ? t1.SampleGrad(s1, uv, gx, gy) : float4(1,1,1,1));\n"
"    if (s == 0) tex0 = tex;\n"
"    float4 c = top(cop[s].x, arg(cop[s].y, cur, tex, i.dif, i.spe), arg(cop[s].z, cur, tex, i.dif, i.spe), i.dif, tex, cur);\n"
"    float a = aop[s].x <= 1 ? cur.a : top(aop[s].x, arg(aop[s].y, cur, tex, i.dif, i.spe), arg(aop[s].z, cur, tex, i.dif, i.spe), i.dif, tex, cur).a;\n"
"    cur = float4(c.rgb, a);\n"
"  }\n"
"  if (misc.z && misc2.z > 0 && tex0.a < 0.5) discard;\n"   /* c382: < 0.5 (was <= 0): with mipmaps the colour-key texels blend into far mip levels */
"#ifndef NOSUN\n"
"  if (shp2.x > 0) {   /* c429: sun shadow, 3x3 bilinear PCF, fades out at the edge of the shadow area; darkens only toward the ambient level */\n"
"    float3 c = i.shc.xyz; float vis = 1, fade = 0;\n"
"#ifndef NOFX\n"
"    [branch] if (shw[3].x > 0 && fx2.y < 0.5 && dot(i.nrm.xyz, i.nrm.xyz) > 1e-4) {   /* c618: mech / vehicle parts look up the sun shadow a little off their surface\n"
"         (normal offset, 1-3 map texels): the shadow-map self-shadowing speckles / blocks on the body are gone, so the highlight is not cut up by them */\n"
"      float3 sn = normalize(i.nrm.xyz); if (dot(sn, plcam.xyz - i.wpp.xyz) < 0) sn = -sn;\n"
"      float4 op = float4(i.wpp.xyz + sn * (shw[3].y * (1.0 + 2.0 * (1.0 - abs(dot(sn, fxsun.xyz))))), 1);\n"
"      c = float3(dot(op, shw[0]), dot(op, shw[1]), dot(op, shw[2])); }\n"
"#endif\n"
"    if (c.x > 0 && c.x < 1 && c.y > 0 && c.y < 1 && c.z > 0 && c.z < 1) {\n"
"      float sh = 0; [unroll] for (int yy = 0; yy < 4; yy++) [unroll] for (int xx = 0; xx < 4; xx++) sh += tsh.SampleCmpLevelZero(scmp, c.xy + (float2(xx, yy) - 1.5) * shp2.z, c.z - shp2.w);   /* c464: 4x4 bilinear taps (smoother edge), was 3x3 */\n"
"      float2 e = min(c.xy, 1 - c.xy); fade = saturate(min(e.x, e.y) * 5); vis = sh / 16; }   /* c464: near -> far blend over the outer 20 % (was 10 %) */\n"
"    float vf = 1, ffade = 0;   /* c443: far cascade (objects out to ~1000 m) */\n"
"    [branch] if (shb2.z > 0 && fade < 1) { float3 d = i.shf.xyz;\n"
"      if (d.x > 0 && d.x < 1 && d.y > 0 && d.y < 1 && d.z > 0 && d.z < 1) {\n"
"        float s2 = 0; [unroll] for (int yy = 0; yy < 3; yy++) [unroll] for (int xx = 0; xx < 3; xx++) s2 += tsf.SampleCmpLevelZero(scmp, d.xy + (float2(xx, yy) - 1.0) * shp2.z, d.z - shb2.w);\n"
"        float2 e2 = min(d.xy, 1 - d.xy); ffade = saturate(min(e2.x, e2.y) * 10); vf = s2 / 9; } }\n"
"    vis = lerp(vf, vis, fade); fade = max(fade, ffade);\n"
"    float vb = 1;   /* c434: the mission's baked shadow mask outside the live map (static shadows everywhere, no recalculation) */\n"
"    if (shb2.x > 0 && i.shb.x > 0 && i.shb.x < 1 && i.shb.y > 0 && i.shb.y < 1) vb = tbk.SampleLevel(sbk, i.shb.xy, 0).r;\n"
"    if (shb2.x > 2.5) { float bk = max(lerp(shp2.y, 1, vb), 0.2); float M = lerp(1, lerp(shp2.y, 1, lerp(1, vis, fade)) / bk, fade); vis = (M - shp2.y) / max(1 - shp2.y, 0.01); }   /* c498: ground - live (building) shadows replace the light texture's baked shadows where the live map reaches (no mixing) */\n"
"    else if (shb2.x > 1.5) { vis = lerp(1, vis, fade); vis = 1 - vb * (1 - vis); }   /* c482: ground - its light texture already has the mission's baked shadows: no live shadow where the mask is shaded */\n"
"    else { vis = lerp(vb, vis, fade); if (shb2.y > 0) vis = min(vis, vb); }   /* c438: baked hills / far buildings near you too */\n"
"    float3 f3 = lerp(shp2.y < 0 ? gsc.rgb : shp2.yyy, 1, vis); float3 S = f3;   /* c514: darkness < 0 = the map light texture's own shadow colour (gsc) */\n"
"    if (plinfo.x > 0 && fx2.y < 0.5) {   /* c582: not on the ground (flashes in 0103 with mortars / lasers); c449: vertex light from point lights (weapon fire, explosions) is not darkened by the sun shadow; the strongest casts its own shadow */\n"
"      float3 wp = i.wpp.xyz; float3 n = cross(wpdx, wpdy); float nl2 = dot(n, n); n = nl2 > 1e-12 ? n * rsqrt(nl2) : float3(0, 1, 0); if (dot(n, plcam.xyz - wp) < 0) n = -n;\n"
"      float3 plu = 0, plv = 0;\n"
"      [loop] for (int k = 0; k < (int)plinfo.x; k++) {\n"
"        float3 L = plp[k].xyz - wp; float d = length(L); if (d >= plp[k].w) continue; float3 l = L / max(d, 0.001);\n"
"        float fall = d <= plc[k].w ? 1 : saturate((plp[k].w - d) / max(plp[k].w - plc[k].w, 0.001));\n"
"        float3 pc = plc[k].rgb * fall * saturate(dot(n, l)); float v = 1;\n"
"        if (k == 0 && plinfo.y > 0) v = plvis(wp + l * (0.2 + 0.02 * d) + n * 0.1, -L);\n"
"        plu += pc; plv += pc * v; }\n"
"      float3 vd = max(i.dif.rgb, 0.02); f3 = saturate((max(i.dif.rgb - plu, 0) * S + min(plv, i.dif.rgb)) / vd); }\n"
"    cur.rgb *= f3;\n"
"#ifndef NOFX\n"
"    [branch] if (fx2.z < 0.5) {   /* c620: never on blended effects (flares, smoke, beams): wet darkening / haze / sky on their transparent background drew it as a square */   /* c617: one surface model - the sun shadow, wetness, puddles, drops and the reflections work together: the base colour is\n"
"           darkened first (wet, puddle, drops), then ONE sun highlight (metal gloss rises when wet; none where the sun does not\n"
"           reach - shadows of buildings / other mechs / own parts, baked mission shadows) and ONE sky reflection (dimmer in shade) */\n"
"      bool hasn = fx2.y < 0.5 && dot(i.nrm.xyz, i.nrm.xyz) > 1e-4;   /* smooth normals = a mech / vehicle part (c603 by position) */\n"
"      bool mt = hasn && fxsun.w > 0;\n"
"      float wet = 0;\n"
"#ifndef NORAIN\n"
"      wet = rnp.x > 0.002 ? saturate(rnp.x) : 0;\n"
"#endif\n"
"      [branch] if (mt || wet > 0) {\n"
"      float3 wp = i.wpp.xyz; float3 V = plcam.xyz - wp; float dist = length(V); V /= max(dist, 0.001);\n"
"      float3 gn = cross(wpdx, wpdy); float g2 = dot(gn, gn); gn = g2 > 1e-12 ? gn * rsqrt(g2) : float3(0, 1, 0); if (dot(gn, V) < 0) gn = -gn;\n"
"      float nw = hasn ? length(i.nrm.xyz) : 0; float3 N = hasn ? i.nrm.xyz / nw : gn; if (dot(N, V) < 0) N = -N;   /* c609: normal length = fade weight */\n"
"      float3 L = fxsun.xyz; float3 H = normalize(L + V);\n"
"      float sunv = fxsun.w > 0 ? smoothstep(0.2, 0.8, vis) : 0;   /* c617: direct sun only where it reaches (was a 0.45 / 0.3 floor: highlights in shade) */\n"
"      float skyv = lerp(0.35, 1.0, vis);                            /* sky light: weaker in shade */\n"
"      float flt = smoothstep(0.82, 0.97, saturate(gn.y));\n"
"      float pud = 0, rip = 0, body = 0, rim = 0, glint = 0, stk = 0;\n"
"#ifndef NORAIN\n"
"      [branch] if (wet > 0) {   /* c613 rain masks: puddles + ripples on flat ground; drops / streaks on armour (c616: texture space, metres) */\n"
"        float2 xz = wp.xz;\n"
"        if (!hasn) { float pn = rnoise(xz * 0.21) * 0.6 + rnoise(xz * 0.73) * 0.4; pud = flt * smoothstep(0.50, 0.62, pn + 0.12 * (wet - 1.0)) * wet; }\n"
"        [branch] if (flt > 0 && dist < 45.0 && rnp.w > 0) rip = rnripple(xz, rnp.y) * flt * saturate(1.0 - dist / 45.0) * rnp.z;\n"
"        [branch] if (hasn && rnq.z > 0) {\n"
"          float a11 = dot(wpdx, wpdx), a12 = dot(wpdx, wpdy), a22 = dot(wpdy, wpdy), wdet = a11 * a22 - a12 * a12;\n"
"          float udet = abs(dax.x * day.y - dax.y * day.x);\n"
"          float ms = sqrt(sqrt(max(wdet, 0.0)) / max(udet, 1e-24));   /* metres per texture unit (this face) */\n"
"          float kq = exp2(round(log2(clamp(ms, 0.01, 65536.0))));\n"
"          float3 dw = float3(0, -1, 0) + gn * gn.y; float dwl = length(dw);   /* world down along the face */\n"
"          float2 d2 = float2(0, 1); float dnl = 0;   /* texture direction of 'down' (c618: also orients the drops) */\n"
"          [branch] if (wdet > 1e-24 && dwl > 0.05) { float b1 = dot(wpdx, dw), b2 = dot(wpdy, dw); float2 dn = dax * ((a22 * b1 - a12 * b2) / wdet) + day * ((a11 * b2 - a12 * b1) / wdet);\n"
"            dnl = dot(dn, dn); if (dnl > 1e-20) d2 = dn * rsqrt(dnl); }\n"
"          float cells = kq / 0.2;   /* ~20 cm cells */\n"
"          float2 du = uva * cells; float2 dc = floor(du), dfr = du - dc; float2 dh = rnh2(dc + 3.1);\n"
"          float rr = 0.09 + 0.10 * rnh1(dc + 7.7); float2 dq = (dfr - (0.2 + 0.6 * dh)) / rr; float dd = length(dq);\n"
"          float cpx = 1.0 / max(max(length(dax), length(day)) * cells, 1e-6);   /* cell size on screen (px) */\n"
"          float don = step(dh.x, 0.45) * saturate((cpx - 8.0) / 8.0) * wet;\n"
"          float dal = dot(dq, d2);   /* + = toward the bottom of the bead */\n"
"          body = saturate((1.0 - dd) * 4.0) * don;\n"
"          rim = saturate(1.0 - abs(dd - 0.62) * 5.0) * smoothstep(0.1, 0.7, dal) * don;   /* c618: bright crescent low in the bead (sky light focused through it) */\n"
"          glint = saturate(1.0 - length(dq + d2 * 0.45 + float2(-d2.y, d2.x) * 0.15) * 4.5) * don;   /* small spot high in the bead */\n"
"          [branch] if (dwl > 0.5 && dnl > 1e-20) { float2 pn = float2(-d2.y, d2.x);\n"
"            float al = dot(uva, d2) * (dwl * rsqrt(dnl)), ac = dot(uva, pn) * kq;\n"
"            float u = ac * 7.0; float cu = floor(u); float hu = rnh1(float2(cu, 5.3));\n"
"            float sv = frac(-al * 1.3 + rnp.y * (0.35 + 0.3 * hu) + hu * 7.0);\n"
"            float wpx = 1.0 / max(length(float2(dot(dax, pn), dot(day, pn))) * kq * 7.0, 1e-6);   /* column width on screen (px) */\n"
"            stk = step(hu, 0.3) * saturate(1.0 - abs(u - cu - 0.5) * 12.0) * smoothstep(0.0, 0.15, sv) * (1.0 - sv) * smoothstep(0.55, 0.77, dwl) * saturate((wpx - 6.0) / 6.0) * wet; } } }\n"
"#endif\n"
"      /* 1. base colour: wet surfaces darker, puddles darker still, drops are darker beads */\n"
"      cur.rgb *= lerp(1.0, hasn ? 0.86 : 0.74, wet) * lerp(1.0, 0.55, pud) * (1.0 - 0.30 * body - 0.12 * stk);\n"
"      /* 2. one sun highlight */\n"
"      float3 Nr = normalize(lerp(N, float3(0, 1, 0), pud));\n"
"      float nl = saturate(dot(Nr, L)), nv = saturate(dot(Nr, V)), nh = saturate(dot(Nr, H));\n"
"      float lum = dot(tex0.rgb, float3(0.299, 0.587, 0.114)); float gl = lerp(fxp.z, 1, smoothstep(fxp.w, 0.6, lum));   /* bright plates shine, dark joints much less */\n"
"      float wf = hasn ? saturate(nw) : 1.0;\n"
"      float pw = hasn ? fxp.x * (1.0 + 2.0 * wet) : lerp(24.0, 220.0, pud);   /* wet armour: tighter highlight */\n"
"      float ks = hasn ? (mt ? fxcol.w * gl * (1.0 + 0.5 * wet) : 0) + 0.15 * wet : wet * (0.35 + 1.2 * pud) * lerp(0.18, 1.0, pud);\n"
"      float sun = pow(nh, pw) * smoothstep(0.0, 0.35, nl) * sunv;\n"
"      float sp = sun * ks * wf + glint * 0.8 * smoothstep(0.0, 0.3, nl) * sunv + stk * 0.3 * pow(nh, 12.0) * smoothstep(0.0, 0.3, nl) * sunv;\n"
"      /* 3. one sky reflection (metal rim at grazing angles + the wet coat's Fresnel), dimmer in shade */\n"
"      float F = 0.02 + 0.98 * pow(1.0 - nv, 5.0); F = max(F, 0.35 * pud);   /* c616: puddles keep a visible sky reflection looking down on them */\n"
"      float3 Rv = reflect(-V, Nr); float3 envc = lerp(fogcolor.rgb * 0.35, fogcolor.rgb, smoothstep(-0.2, 0.3, Rv.y));   /* c620: what the surface mirrors - sky above the horizon, darker ground below */\n"
"      float env = mt ? gl * wf * (0.08 + 0.35 * pow(1.0 - nv, 3.0)) : 0;   /* c620: metal always mirrors its surroundings (in shade too, dimmer); only the sun highlight needs sunlight */\n"
"      float sky = F * 0.9 * wet * (hasn ? 0.5 : lerp(0.18, 1.0, pud));\n"
"      sky = min(sky, 0.6) + rip * 0.35 * wet + (0.30 * rim + 0.10 * stk + 0.35 * glint) * lerp(0.25, 1.0, vis);   /* c618: beads show the sky; c622: much dimmer inside a shadow (with skyv: 9 % of the lit look) */\n"
"      cur.rgb += fxcol.rgb * sp + fogcolor.rgb * (sky * skyv) + envc * (min(env, 0.5) * lerp(0.5, 1.0, vis));\n"
"#ifndef NORAIN\n"
"      cur.rgb = lerp(cur.rgb, fogcolor.rgb * 0.85, rnq.w * wet * saturate((dist - 20.0) / 260.0));   /* rain haze: moodier distance */\n"
"#endif\n"
"      } }\n"
"#endif\n"
"    if (plinfo.w > 0) {   /* c511: host lights (air control tower lamps / beam) add light to what they reach */\n"
"      float3 hwp = i.wpp.xyz; float3 hn = cross(wpdx, wpdy); float hn2 = dot(hn, hn); hn = hn2 > 1e-12 ? hn * rsqrt(hn2) : float3(0, 1, 0); if (dot(hn, plcam.xyz - hwp) < 0) hn = -hn;\n"
"      float3 hl = float3(0, 0, 0);\n"
"      [loop] for (int hk = 0; hk < (int)plinfo.w; hk++) { int j = 7 - hk;\n"
"        float3 L = plp[j].xyz - hwp; float d = length(L); if (d >= plp[j].w) continue; float3 l = L / max(d, 0.001);\n"
"        float fall = saturate((plp[j].w - d) / max(plp[j].w - plc[j].w, 0.001)); fall *= fall;\n"
"        float spot = 1; if (hld[j].w > 0) spot = saturate((dot(-l, hld[j].xyz) - hld[j].w) / max(1 - hld[j].w, 0.001) * 3);\n"
"        hl += plc[j].rgb * fall * spot * saturate(dot(hn, l) * 0.75 + 0.25); }\n"
"      cur.rgb += tex0.rgb * hl; } }\n"
"#endif\n"
"  if (misc.w) cur.rgb = saturate(cur.rgb + i.spe.rgb);\n"
"  if (misc2.y > 0) cur.rgb = lerp(fogcolor.rgb, cur.rgb, saturate(i.fog));\n"
"  if (misc.x) { float r = misc2.x; float a = cur.a; int f = misc.y; bool ok = true;\n"
"    if (f == 1) ok = false; else if (f == 2) ok = a < r; else if (f == 3) ok = abs(a - r) < 0.002; else if (f == 4) ok = a <= r;\n"
"    else if (f == 5) ok = a > r; else if (f == 6) ok = abs(a - r) >= 0.002; else if (f == 7) ok = a >= r;\n"
"    if (!ok) discard; }\n"
"  if (fx2.x > 0) cur = float4(lerp(float3(1, 1, 1), saturate(cur.rgb * 2), saturate(cur.a)), 1);   /* c468: blended as dest x src */\n"
"  return cur;\n"
"}\n"
"cbuffer SHC : register(b3) { row_major float4x4 svp; };\n"
"float4 vsshadow(float3 p : POSITION) : SV_Position { return mul(float4(p, 1), svp); }\n"
"struct AIn { float4 pos : SV_Position; float3 uvr : TEXCOORD0; };   /* c463: alpha-tested casters (tree leaves) */\n"
"AIn vsshadowa(float3 p : POSITION, float3 uvr : TEXCOORD0) { AIn o; o.pos = mul(float4(p, 1), svp); o.uvr = uvr; return o; }\n"
"void psshadowa(AIn i) { clip(t0.SampleLevel(s0, i.uvr.xy, 0).a - i.uvr.z); }\n"
"cbuffer BLC : register(b2) { float4 src; float4 dst; float4 bmisc; };\n"
"struct BIn { float4 pos : SV_Position; float2 uv : TEXCOORD0; };\n"
"BIn vsblit(uint id : SV_VertexID) { BIn o; float2 c = float2(id & 1, id >> 1);\n"
"  float2 p = lerp(dst.xy, dst.zw, c); o.pos = float4(p.x / bmisc.x * 2 - 1, 1 - p.y / bmisc.y * 2, 0, 1); o.uv = lerp(src.xy, src.zw, c); return o; }\n"
"float4 psblit(BIn i) : SV_Target { float4 c = t0.Sample(s0, i.uv); if (bmisc.z > 0 && c.a <= 0) discard; return float4(c.rgb, 1); }\n";

typedef HRESULT (WINAPI *PFN_COMPILE)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *, ID3DInclude *, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob **, ID3DBlob **);
static PFN_COMPILE pcompile;
static int sh_failed;   /* c429 */
static const D3D_SHADER_MACRO *hl_defs;   /* c429: { NOSUN } after a failed compile of the sun shadow code */
static ID3DBlob *compile(const char *entry, const char *target) {
    ID3DBlob *code = NULL, *err = NULL;
    HRESULT hr = pcompile(HLSL, strlen(HLSL), "mw4x64.hlsl", hl_defs, NULL, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL1, 0, &code, &err);
    if (FAILED(hr)) { rlog("shader %s failed: %s", entry, err ? (char *)ID3D10Blob_GetBufferPointer(err) : "?"); return NULL; }
    return code;
}

/* ---- window ---- */
/* ---- input events from the native window (read by the guest side through r_next_event) ---- */
static REvent evq[1024]; static int evh, evt; static CRITICAL_SECTION evcs; static int evcs_init; static DWORD win_thread;
static void ev_push(int type, int a, int b, int c) {
    if (!evcs_init) return;
    EnterCriticalSection(&evcs);
    int count = evt - evh;
    int motion = type == RE_MOVE || type == RE_RAWMOUSE;
    if (count && type == RE_MOVE && evq[(evt - 1) & 1023].type == RE_MOVE) {
        evq[(evt - 1) & 1023] = (REvent){type, a, b, c};
    } else if (count < (motion ? 960 : 1024)) {
        evq[evt & 1023] = (REvent){type, a, b, c};
        evt++;
    }
    LeaveCriticalSection(&evcs);
}
int r_next_event(REvent *e) {
    if (!evcs_init) return 0;
    if (GetCurrentThreadId() == win_thread) r_pump();
    int ok = 0; EnterCriticalSection(&evcs); if (evh != evt) { *e = evq[evh & 1023]; evh++; ok = 1; } LeaveCriticalSection(&evcs); return ok;
}
static void to_game(LPARAM l, int *x, int *y) {     /* client pixels -> back-buffer pixels */
    RECT rc; GetClientRect(hwnd, &rc); int cw = rc.right > 0 ? rc.right : 1, ch = rc.bottom > 0 ? rc.bottom : 1;
    int px = (short)LOWORD(l), py = (short)HIWORD(l);
    if (dst_w > 0 && dst_h > 0 && sw_w > 0 && sw_h > 0) {   /* client -> swap chain pixels -> the game picture's rectangle */
        double sx = (double)px * sw_w / cw, sy = (double)py * sw_h / ch;
        *x = (int)((sx - dst_x) * win_w / dst_w); *y = (int)((sy - dst_y) * win_h / dst_h);
    } else { *x = px * win_w / cw; *y = py * win_h / ch; }
    if (*x < 0) *x = 0; if (*y < 0) *y = 0; if (*x >= win_w) *x = win_w - 1; if (*y >= win_h) *y = win_h - 1;
}
static int borderless; static int clip_armed; static int xbtn_raw;   /* c555 */   /* c408: in a window the cursor is only locked after a click into the game picture */
static void clip_to_client(int on) {   /* like DirectInput's exclusive mouse: keep the cursor inside the game while it has focus */
    if (!on) { ClipCursor(NULL); return; }
    if (!borderless && !clip_armed) { ClipCursor(NULL); return; }   /* c408: title bar, buttons and edges stay reachable */
    RECT rc; GetClientRect(hwnd, &rc); POINT a = {rc.left, rc.top}, b = {rc.right, rc.bottom}; ClientToScreen(hwnd, &a); ClientToScreen(hwnd, &b);
    RECT s = {a.x, a.y, b.x, b.y}; ClipCursor(&s);
}
static volatile int capture_req; static volatile int shade_toggle_req;   /* c432: Ctrl+F12 */
int r_take_shade_toggle(void) { int r = shade_toggle_req; shade_toggle_req = 0; return r; }
static RECT saved_rect; static LONG saved_style; static int saved_ok; static void fit_window(int w, int h);
static void toggle_fullscreen(void) {      /* borderless window over the whole monitor (Alt+Enter / F11); the picture is scaled */
    if (!borderless) {
        GetWindowRect(hwnd, &saved_rect); saved_style = GetWindowLongA(hwnd, GWL_STYLE);
        saved_ok = (saved_rect.right - saved_rect.left) >= 640 && !IsIconic(hwnd) && !IsZoomed(hwnd);   /* c408: remember the user's window */
        MONITORINFO mi = {sizeof mi}; GetMonitorInfoA(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        if (IsZoomed(hwnd)) ShowWindow(hwnd, SW_RESTORE);
        SetWindowLongA(hwnd, GWL_STYLE, (saved_style & ~WS_OVERLAPPEDWINDOW) | WS_POPUP | WS_VISIBLE);
        SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED);
        borderless = 1; clip_armed = 1; if (GetFocus() == hwnd) clip_to_client(1);
    } else {
        borderless = 0; clip_armed = 0; ClipCursor(NULL);
        SetWindowLongA(hwnd, GWL_STYLE, (saved_style & ~WS_POPUP) | WS_OVERLAPPEDWINDOW | WS_VISIBLE);
        if (saved_ok) SetWindowPos(hwnd, HWND_NOTOPMOST, saved_rect.left, saved_rect.top, saved_rect.right - saved_rect.left, saved_rect.bottom - saved_rect.top, SWP_FRAMECHANGED);
        else { int dw, dh; r_desktop(&dw, &dh); fit_window(dw, dh); }   /* c408: as large as the work area (desktop shape); the picture is placed by the menu stretch mode */
    }
}
static void take_focus(void) {             /* bring the game window to the front even when started from a console */
    HWND fg = GetForegroundWindow(); DWORD me = GetCurrentThreadId(), other = fg ? GetWindowThreadProcessId(fg, NULL) : 0;
    if (other && other != me) AttachThreadInput(other, me, TRUE);
    ShowWindow(hwnd, SW_SHOW); BringWindowToTop(hwnd); SetForegroundWindow(hwnd); SetFocus(hwnd);
    if (other && other != me) AttachThreadInput(other, me, FALSE);
}
static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    int x, y;
    if ((m == WM_SYSKEYDOWN && w == VK_RETURN) || (m == WM_KEYDOWN && w == VK_F11)) { if (!(l & 0x40000000)) toggle_fullscreen(); return 0; }
    switch (m) {
    case WM_MOVE: case WM_SIZE: if (GetFocus() == h) clip_to_client(1); break;
    case WM_NCLBUTTONDOWN: case WM_NCRBUTTONDOWN: case WM_ENTERSIZEMOVE: if (!borderless) { clip_armed = 0; ClipCursor(NULL); } break;   /* c408: title bar / buttons / borders */
    case WM_EXITSIZEMOVE: break;
    case WM_CLOSE: rlog("window closed - exiting"); fflush(stderr); { extern void host_quit_win(int); host_quit_win(0); }   /* c407: via host_quit_win (PGO profile) */   /* c395: no DLL shutdown (could hang) */
    case WM_SETCURSOR: if (LOWORD(l) == HTCLIENT) { SetCursor(NULL); return TRUE; } break;   /* the game draws its own cursor */
    case WM_KEYDOWN: case WM_SYSKEYDOWN: case WM_KEYUP: case WM_SYSKEYUP:
        if (w == VK_BROWSER_BACK || w == VK_BROWSER_FORWARD) {   /* c555: mouse software that turns the side buttons into browser keys */
            static int nb; if (nb < 6) { nb++; rlog("[input] browser %s key - used as mouse %d", w == VK_BROWSER_BACK ? "back" : "forward", w == VK_BROWSER_BACK ? 4 : 5); }
            int up_ = m == WM_KEYUP || m == WM_SYSKEYUP; if (!up_ && (l & 0x40000000)) return 0;
            POINT p_; GetCursorPos(&p_); ScreenToClient(h, &p_); to_game(MAKELPARAM(p_.x, p_.y), &x, &y);
            ev_push(up_ ? RE_BUP : RE_BDOWN, w == VK_BROWSER_BACK ? 3 : 4, x, y); return 0; }
        if (m == WM_KEYUP || m == WM_SYSKEYUP) goto key_up_;
        if (w == VK_F12 && !(l & 0x40000000)) { if (GetKeyState(VK_CONTROL) < 0) shade_toggle_req = 1; else capture_req = 1; return 0; } ev_push(RE_KEYDOWN, (int)w, (int)((l >> 16) & 0xff) | (int)((l >> 24) & 1) << 8, (int)(l >> 30) & 1);
        if (m == WM_SYSKEYDOWN && w != VK_F4) return 0; break;
    key_up_: ev_push(RE_KEYUP, (int)w, (int)((l >> 16) & 0xff) | (int)((l >> 24) & 1) << 8, 0); if (m == WM_SYSKEYUP) return 0; break;
    case WM_CHAR: ev_push(RE_CHAR, (int)w, 0, 0); return 0;
    case WM_MOUSEMOVE: to_game(l, &x, &y); ev_push(RE_MOVE, x, y, 0); return 0;
    case WM_INPUT: {   /* raw mouse motion for DirectInput: keeps working when the clipped cursor sits at the window edge */
        RAWINPUT ri; UINT sz = sizeof ri;
        if (GetRawInputData((HRAWINPUT)l, RID_INPUT, &ri, &sz, sizeof(RAWINPUTHEADER)) != (UINT)-1 && ri.header.dwType == RIM_TYPEMOUSE) {
            if (!(ri.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) && (ri.data.mouse.lLastX || ri.data.mouse.lLastY))
                ev_push(RE_RAWMOUSE, (int)ri.data.mouse.lLastX, (int)ri.data.mouse.lLastY, 0);
            /* c555: side buttons from raw input (the user's mouse gave no WM_XBUTTON messages); WM_XBUTTON is then ignored */
            USHORT bf = ri.data.mouse.usButtonFlags;
            if (bf & (RI_MOUSE_BUTTON_4_DOWN | RI_MOUSE_BUTTON_4_UP | RI_MOUSE_BUTTON_5_DOWN | RI_MOUSE_BUTTON_5_UP)) {
                xbtn_raw = 1; POINT p_; GetCursorPos(&p_); ScreenToClient(h, &p_); to_game(MAKELPARAM(p_.x, p_.y), &x, &y);
                if (bf & RI_MOUSE_BUTTON_4_DOWN) ev_push(RE_BDOWN, 3, x, y);
                if (bf & RI_MOUSE_BUTTON_4_UP) ev_push(RE_BUP, 3, x, y);
                if (bf & RI_MOUSE_BUTTON_5_DOWN) ev_push(RE_BDOWN, 4, x, y);
                if (bf & RI_MOUSE_BUTTON_5_UP) ev_push(RE_BUP, 4, x, y);
                static int nr; if (nr < 6) { nr++; rlog("[input] raw mouse side button flags %#x", bf); } }
        }
        return DefWindowProcA(h, m, w, l); }
    case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN:
        if (!clip_armed) { clip_armed = 1; clip_to_client(1); }   /* c408: a click into the picture locks the cursor again */
        SetCapture(h); to_game(l, &x, &y); ev_push(RE_BDOWN, m == WM_LBUTTONDOWN ? 0 : m == WM_RBUTTONDOWN ? 1 : 2, x, y); return 0;
    case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP:
        ReleaseCapture(); to_game(l, &x, &y); ev_push(RE_BUP, m == WM_LBUTTONUP ? 0 : m == WM_RBUTTONUP ? 1 : 2, x, y); return 0;
    case WM_XBUTTONDOWN: case WM_XBUTTONUP:   /* side buttons: DirectInput buttons 3 and 4 */
        { static int nx; if (nx < 6) { nx++; rlog("[input] WM_XBUTTON%s %d%s", m == WM_XBUTTONDOWN ? "DOWN" : "UP", HIWORD(w), xbtn_raw ? " (raw input has them)" : ""); } }
        if (xbtn_raw) return TRUE;   /* c555: already taken from raw input */
        to_game(l, &x, &y); ev_push(m == WM_XBUTTONDOWN ? RE_BDOWN : RE_BUP, HIWORD(w) == XBUTTON1 ? 3 : 4, x, y); return TRUE;
    case WM_APPCOMMAND: { static int na; if (na < 6) { na++; rlog("[input] WM_APPCOMMAND %d (device %#x)", GET_APPCOMMAND_LPARAM(l), GET_DEVICE_LPARAM(l)); } } break;
    case WM_MOUSEWHEEL: ev_push(RE_WHEEL, (short)HIWORD(w), 0, 0); return 0;
    case WM_KILLFOCUS: {   /* c524: which window took the focus (menu mouse freezes: focus blips) */
        static int nk; if (nk < 20) { nk++; char cls[128] = "", exe[MAX_PATH] = "?"; HWND to = (HWND)w; DWORD pid = 0;
            if (to) { GetClassNameA(to, cls, sizeof cls); GetWindowThreadProcessId(to, &pid);
                HANDLE ph = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid); if (ph) { DWORD n_ = sizeof exe; if (!QueryFullProcessImageNameA(ph, 0, exe, &n_)) strcpy(exe, "?"); CloseHandle(ph); } }
            rlog("focus lost to window %p class \"%s\" process %lu (%s)%s", (void *)to, cls, (unsigned long)pid, exe, pid == GetCurrentProcessId() ? " = this game" : ""); } }
        clip_to_client(0); if (!borderless) clip_armed = 0; ev_push(RE_FOCUS, 0, 0, 0); ev_push(RE_ACTIVE, 0, 0, 0); break;
    case WM_SETFOCUS: clip_to_client(1); ev_push(RE_ACTIVE, 1, 0, 0); break;
    }
    return DefWindowProcA(h, m, w, l);
}
void r_pump(void) {
    if (!hwnd || GetCurrentThreadId() != win_thread) return;
    MSG msg; while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
}

static void make_depth(int w, int h, ID3D11Texture2D **t, ID3D11DepthStencilView **v) {
    D3D11_TEXTURE2D_DESC d = {0}; d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    *t = NULL; *v = NULL;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &d, NULL, t))) ID3D11Device_CreateDepthStencilView(dev, (ID3D11Resource *)*t, NULL, v);
}

static void fit_window(int w, int h) {   /* client w x h centred in the work area, scaled down (aspect kept) when it does not fit; c408: called with the desktop size only */
        MONITORINFO mi = {sizeof mi}; GetMonitorInfoA(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        int aw = mi.rcWork.right - mi.rcWork.left, ah = mi.rcWork.bottom - mi.rcWork.top, cw = w, ch = h;
        DWORD st = (DWORD)GetWindowLongA(hwnd, GWL_STYLE); if (st & WS_POPUP) st = WS_OVERLAPPEDWINDOW;
        RECT fr = {0, 0, 100, 100}; AdjustWindowRect(&fr, st, FALSE); int bw = fr.right - fr.left - 100, bh = fr.bottom - fr.top - 100;
        if (cw + bw > aw || ch + bh > ah) { double s = (double)(aw - bw) / cw, s2 = (double)(ah - bh) / ch; if (s2 < s) s = s2; cw = (int)(cw * s); ch = (int)(ch * s); }
        int x = mi.rcWork.left + (aw - (cw + bw)) / 2, y = mi.rcWork.top + (ah - (ch + bh)) / 2; if (x < mi.rcWork.left) x = mi.rcWork.left; if (y < mi.rcWork.top) y = mi.rcWork.top;
        SetWindowPos(hwnd, HWND_NOTOPMOST, x, y, cw + bw, ch + bh, SWP_FRAMECHANGED);
        rlog("windowed: window client %dx%d (picture placed by the menu stretch mode; the window can be moved, resized and maximized)", cw, ch);
        if (GetFocus() == hwnd) clip_to_client(1);
}
static void dpi_aware(void);
static void lw_flush(void);   /* c527 */
static void flush_draws(void); static unsigned bind_gen; static uint64_t rframe; static struct rtex gbb; static void tex_release(struct rtex *t); static int tex_create(struct rtex *t, int fmt, int w, int h, int rt);
static int make_gbb(int w, int h) {
    struct rtex next = {0};
    ID3D11Texture2D *depth = NULL;
    ID3D11DepthStencilView *dsv = NULL;
    if (tex_create(&next, RF_RGBA8, w, h, 1) && next.rtv && next.srv)
        make_depth(w, h, &depth, &dsv);
    if (!dsv) {
        tex_release(&next);
        if (depth) ID3D11Texture2D_Release(depth);
        rlog("game screen allocation %dx%d failed", w, h);
        return 0;
    }
    flush_draws();
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
    bind_gen++;
    if (bb_dsv) ID3D11DepthStencilView_Release(bb_dsv);
    if (bb_depth) ID3D11Texture2D_Release(bb_depth);
    tex_release(&gbb);
    gbb = next;
    bb_rtv = gbb.rtv;
    bb_depth = depth;
    bb_dsv = dsv;
    float black[4] = {0, 0, 0, 1};
    ID3D11DeviceContext_ClearRenderTargetView(ctx, bb_rtv, black);
    ID3D11DeviceContext_ClearDepthStencilView(ctx, bb_dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
    return 1;
}
static void swap_sync(void) {   /* swap chain follows the window's client size */
    bind_gen++;
    RECT rc; GetClientRect(hwnd, &rc); int cw = rc.right, ch = rc.bottom; if (cw < 16 || ch < 16 || (cw == sw_w && ch == sw_h)) return;
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL);
    if (sw_rtv) ID3D11RenderTargetView_Release(sw_rtv); sw_rtv = NULL; ID3D11DeviceContext_Flush(ctx);
    if (FAILED(IDXGISwapChain_ResizeBuffers(swap, 0, cw, ch, DXGI_FORMAT_UNKNOWN, sw_flags))) rlog("swap chain resize %dx%d failed", cw, ch); else { sw_w = cw; sw_h = ch; }
    ID3D11Texture2D *bb = NULL; IDXGISwapChain_GetBuffer(swap, 0, &IID_ID3D11Texture2D, (void **)&bb);
    if (bb) { ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)bb, NULL, &sw_rtv); ID3D11Texture2D_Release(bb); }
    rlog("output %dx%d", sw_w, sw_h);
}
void r_set_scale_mode(int m) { if (m >= 0 && m <= 2 && m != scale_mode) { scale_mode = m; rlog("screen scaling mode %d (%s)", m, m == 0 ? "centered" : m == 1 ? "stretched" : "stretched, aspect kept"); } }
int r_init(int w, int h, const char *title) {
    if (active) return 1;
    if (getenv("MW4X64_HEADLESS")) return 0;
    win_w = w; win_h = h;
    HMODULE dc = LoadLibraryA("d3dcompiler_47.dll"); if (dc) pcompile = (PFN_COMPILE)GetProcAddress(dc, "D3DCompile");
    if (!pcompile) { rlog("d3dcompiler_47.dll not found - staying headless"); return 0; }
    { HMODULE wm = LoadLibraryA("winmm.dll"); typedef UINT (WINAPI *TBP)(UINT); TBP tbp = wm ? (TBP)(void *)GetProcAddress(wm, "timeBeginPeriod") : NULL; if (tbp) tbp(1); }   /* c373: 1 ms timers for the game's own Sleep calls too */
    dpi_aware(); win_thread = GetCurrentThreadId(); InitializeCriticalSection(&evcs); evcs_init = 1;
    WNDCLASSEXA wc = {0}; wc.cbSize = sizeof wc; wc.lpfnWndProc = wndproc; wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = LoadCursor(NULL, IDC_ARROW); wc.lpszClassName = "MW4x64Window"; RegisterClassExA(&wc);
    RECT rc = {0, 0, w, h}; AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    hwnd = CreateWindowExA(0, wc.lpszClassName, title, WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT,
                           rc.right - rc.left, rc.bottom - rc.top, NULL, NULL, wc.hInstance, NULL);
    if (!hwnd) { rlog("CreateWindow failed"); return 0; }
    { RAWINPUTDEVICE rid = {0x01, 0x02, 0, hwnd}; if (!RegisterRawInputDevices(&rid, 1, sizeof rid)) rlog("raw mouse input unavailable"); }
    DXGI_SWAP_CHAIN_DESC sd = {0}; sd.BufferDesc.Width = w; sd.BufferDesc.Height = h; sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = 2; sd.OutputWindow = hwnd; sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0, got;
    /* c376: flip-model presents are still synced to the display by Windows' compositor unless tearing is allowed */
    sd.Flags = 2048; sw_flags = 2048;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &fl, 1, D3D11_SDK_VERSION, &sd, &swap, &dev, &got, &ctx);
    if (FAILED(hr)) { sd.Flags = 0; sw_flags = 0; hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &fl, 1, D3D11_SDK_VERSION, &sd, &swap, &dev, &got, &ctx); }
    sw_tear = sw_flags; rlog("v-sync off%s", sw_flags ? " (tearing allowed)" : " (tearing not supported: the compositor still syncs windowed output)");
    if (FAILED(hr)) { sd.Flags = 0; sw_flags = 0; sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD; sd.BufferCount = 1;
        hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &fl, 1, D3D11_SDK_VERSION, &sd, &swap, &dev, &got, &ctx); }
    if (FAILED(hr)) { rlog("D3D11CreateDeviceAndSwapChain failed %08lx", hr); return 0; }
    ID3D11Texture2D *bb = NULL; IDXGISwapChain_GetBuffer(swap, 0, &IID_ID3D11Texture2D, (void **)&bb);
    ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)bb, NULL, &sw_rtv); ID3D11Texture2D_Release(bb); sw_w = w; sw_h = h;
    if (!make_gbb(w, h)) return 0;
    {   /* DXGI's own Alt+Enter (exclusive fullscreen) would need buffer resizing we do not do: use our borderless toggle instead */
        IDXGIFactory *fac = NULL; if (SUCCEEDED(IDXGISwapChain_GetParent(swap, &IID_IDXGIFactory, (void **)&fac)) && fac) { IDXGIFactory_MakeWindowAssociation(fac, hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES); IDXGIFactory_Release(fac); } }
    { int dw, dh; r_desktop(&dw, &dh); fit_window(dw, dh); }   /* c408: back to c374 - the window does not follow the game's resolution (800x600 menus) */
    { const char *e = getenv("MW4X64_WINDOWED"); if (!(e && *e == '1')) toggle_fullscreen(); }   /* c373: start full screen (borderless, whole monitor); MW4X64_WINDOWED=1 or Alt+Enter/F11 for a window */
    take_focus();
    ID3DBlob *b;
    {   /* c429: if the shaders with the sun shadow code do not compile, build them without it (sun shadows off) */
        static const D3D_SHADER_MACRO nosun[] = { { "NOSUN", "1" }, { "NOFX", "1" }, { "NORAIN", "1" }, { NULL, NULL } };
        static const D3D_SHADER_MACRO nofx[] = { { "NOFX", "1" }, { "NORAIN", "1" }, { NULL, NULL } };
        static const D3D_SHADER_MACRO norain[] = { { "NORAIN", "1" }, { NULL, NULL } };   /* c613: first fallback - only the rain shading off; then c601 nofx (metal + rain off) */
        ID3DBlob *tv = compile("vsmain", "vs_5_0"), *tp = tv ? compile("psmain", "ps_5_0") : NULL;
        if (tv) ID3D10Blob_Release(tv); if (tp) ID3D10Blob_Release(tp);
        if (!tv || !tp) { hl_defs = norain; tv = compile("vsmain", "vs_5_0"); tp = tv ? compile("psmain", "ps_5_0") : NULL; if (tv) ID3D10Blob_Release(tv); if (tp) ID3D10Blob_Release(tp);
            if (tv && tp) rlog("c613 enhanced rain shader code failed to compile: rain shading off (streaks stay)"); }
        if (!tv || !tp) { hl_defs = nofx; tv = compile("vsmain", "vs_5_0"); tp = tv ? compile("psmain", "ps_5_0") : NULL; if (tv) ID3D10Blob_Release(tv); if (tp) ID3D10Blob_Release(tp);
            if (tv && tp) rlog("c601 metal reflection shader code failed to compile: metal reflections off");
            else { hl_defs = nosun; sh_failed = 1; rlog("sun shadow shader code failed to compile: sun shadows off"); } } }
    if (!(b = compile("vsmain", "vs_5_0"))) return 0;
    ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &vs_main);
    D3D11_INPUT_ELEMENT_DESC el[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 28, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 36, D3D11_INPUT_PER_VERTEX_DATA, 0}};
    hr = ID3D11Device_CreateInputLayout(dev, el, 5, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), &layout); ID3D10Blob_Release(b);
    if (FAILED(hr)) rlog("CreateInputLayout failed %08lx", hr);
    if (!(b = compile("psmain", "ps_5_0"))) return 0;
    ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &ps_main); ID3D10Blob_Release(b);
    if (!(b = compile("vsblit", "vs_5_0"))) return 0;
    ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &vs_blit); ID3D10Blob_Release(b);
    if (!(b = compile("psblit", "ps_5_0"))) return 0;
    ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &ps_blit); ID3D10Blob_Release(b);
    D3D11_BUFFER_DESC bd = {0}; bd.Usage = D3D11_USAGE_DYNAMIC; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    bd.ByteWidth = VB_VERTS * sizeof(RVert); bd.BindFlags = D3D11_BIND_VERTEX_BUFFER; ID3D11Device_CreateBuffer(dev, &bd, NULL, &vbuf);
    bd.ByteWidth = IB_IDX * 2; bd.BindFlags = D3D11_BIND_INDEX_BUFFER; ID3D11Device_CreateBuffer(dev, &bd, NULL, &ibuf);
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.ByteWidth = 1216; ID3D11Device_CreateBuffer(dev, &bd, NULL, &cb_vs);   /* c434: 288 floats; c449: 304 */
    bd.ByteWidth = PL_FLOATS * 4; ID3D11Device_CreateBuffer(dev, &bd, NULL, &cb_pl);   /* c449 point lights (b4) */
    bd.ByteWidth = 256; ID3D11Device_CreateBuffer(dev, &bd, NULL, &cb_ps);
    bd.ByteWidth = 64; ID3D11Device_CreateBuffer(dev, &bd, NULL, &cb_blit);
    rlog("objects: vs %p ps %p layout %p vb %p ib %p cb %p %p %p", (void *)vs_main, (void *)ps_main, (void *)layout, (void *)vbuf, (void *)ibuf, (void *)cb_vs, (void *)cb_ps, (void *)cb_blit);
    uint32_t white = 0xffffffffu; D3D11_TEXTURE2D_DESC td = {0}; td.Width = td.Height = td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sr = {&white, 4, 4}; ID3D11Texture2D *wt; ID3D11Device_CreateTexture2D(dev, &td, &sr, &wt);
    ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)wt, NULL, &white_srv); ID3D11Texture2D_Release(wt);
    cur_rtv = bb_rtv; cur_dsv = bb_dsv; cur_w = w; cur_h = h;
    if (bb_dsv) ID3D11DeviceContext_ClearDepthStencilView(ctx, bb_dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
    float black[4] = {0, 0, 0, 1}; ID3D11DeviceContext_ClearRenderTargetView(ctx, bb_rtv, black);
    { const char *e = getenv("MW4X64_SCALE"); if (e) scale_mode = atoi(e); }
    active = 1; rlog("Direct3D 11 renderer started, %dx%d window", w, h);
    return 1;
}
int r_active(void) { return active; }
extern int host_portable_launch;
const char *r_out_dir(void) { static char path[MAX_PATH]; if (!path[0]) { GetModuleFileNameA(NULL, path, MAX_PATH); char *s = strrchr(path, '\\'); if (s) *s = 0; if (!host_portable_launch) { s = strrchr(path, '\\'); if (s) *s = 0; } } return path; }
int r_width(void) { return win_w; }
static void dpi_aware(void) {   /* c373: real pixels from GetSystemMetrics / window sizes, also with Windows display scaling */
    static int done; if (done) return; done = 1;
    HMODULE u = GetModuleHandleA("user32.dll"); typedef BOOL (WINAPI *SDAC)(HANDLE); typedef BOOL (WINAPI *SPDA)(void);
    SDAC f = u ? (SDAC)(void *)GetProcAddress(u, "SetProcessDpiAwarenessContext") : NULL;
    if (!(f && f((HANDLE)(intptr_t)-4))) { SPDA g = u ? (SPDA)(void *)GetProcAddress(u, "SetProcessDPIAware") : NULL; if (g) g(); }
}
void r_desktop(int *w, int *h) {
    static int dw, dh; if (!dw) { dpi_aware(); const char *e = getenv("MW4X64_DESKTOP");
        if (!e || sscanf(e, "%dx%d", &dw, &dh) != 2 || dw < 320 || dh < 200) { dw = GetSystemMetrics(SM_CXSCREEN); dh = GetSystemMetrics(SM_CYSCREEN); }
        if (dw < 320 || dh < 200) { dw = 1920; dh = 1080; }
        rlog("desktop %dx%d (reported to the game)", dw, dh); }
    *w = dw; *h = dh;
}
/* keyboard layout helpers: the real Windows tables (the game builds its key-name and character tables from these) */
unsigned r_map_vk(unsigned code, unsigned type) { return MapVirtualKeyA(code, type); }
int r_key_name(long lparam, char *buf, int n) { return GetKeyNameTextA(lparam, buf, n); }
int r_has_focus(void) { return hwnd && GetFocus() == hwnd; }
int r_height(void) { return win_h; }

static uint32_t tex_birth_ctr;
uint32_t r_tex_birth(uint32_t id) { return (active && id && id < NTEX && texs[id].used) ? texs[id].birth : 0; }   /* c511 */
int r_tex_has_cutout(uint32_t id) {
    return active && id && id < NTEX && texs[id].used && texs[id].srv && !texs[id].rtv && texs[id].cutout;
}
/* The upload includes native alpha and any DirectDraw color key converted to alpha. */
static int rgba_has_cutout(const uint8_t *data, int w, int h, int pitch) {
    unsigned seen = 0;
    for (int y = 0; y < h; ++y) {
        const uint8_t *row = data + (size_t)y * pitch;
        for (int x = 0; x < w; ++x) {
            unsigned alpha = row[4 * x + 3];
            if (alpha <= 8) seen |= 1;
            if (alpha >= 128) seen |= 2;
            if (seen == 3) return 1;
        }
    }
    return 0;
}
uint32_t r_tex_new(void) {
    if (!active) return 0;
    for (int i = 1; i < NTEX; i++) { int k = (ntex_hi + i - 1) % (NTEX - 1) + 1; if (!texs[k].used) { memset(&texs[k], 0, sizeof texs[k]); texs[k].used = 1; texs[k].birth = ++tex_birth_ctr; ntex_hi = k + 1; return k; } }
    return 0;
}
static void tex_release(struct rtex *t) {
    if (t->srv) ID3D11ShaderResourceView_Release(t->srv); if (t->rtv) ID3D11RenderTargetView_Release(t->rtv);
    if (t->t) ID3D11Texture2D_Release(t->t); if (t->dsv) ID3D11DepthStencilView_Release(t->dsv); if (t->dt) ID3D11Texture2D_Release(t->dt);
    t->srv = NULL; t->rtv = NULL; t->t = NULL; t->dsv = NULL; t->dt = NULL;
}
void r_tex_free(uint32_t id) { flush_draws(); if (!active || !id || id >= NTEX) return; struct rtex *t = &texs[id];
    if (cur_rtv && cur_rtv == t->rtv) { cur_rtv = bb_rtv; cur_dsv = bb_dsv; cur_w = win_w; cur_h = win_h; }
    tex_release(t); t->used = 0; }
static DXGI_FORMAT dxgi_fmt(int f) { return f == RF_BC1 ? DXGI_FORMAT_BC1_UNORM : f == RF_BC2 ? DXGI_FORMAT_BC2_UNORM : f == RF_BC3 ? DXGI_FORMAT_BC3_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM; }
static int tex_create(struct rtex *t, int fmt, int w, int h, int rt) {
    D3D11_TEXTURE2D_DESC d = {0}; d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = dxgi_fmt(fmt);
    d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE | (rt ? D3D11_BIND_RENDER_TARGET : 0);
    t->mips = 0;
    if (!rt && fmt == RF_RGBA8 && w >= 2 && h >= 2 && mips_on()) {   /* c375: full mip chain (the game samples with mip filtering; level 0 only = glittering at a distance) */
        d.MipLevels = 0; d.BindFlags |= D3D11_BIND_RENDER_TARGET; d.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS; t->mips = 1; }
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &t->t))) { t->t = NULL; return 0; }
    ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)t->t, NULL, &t->srv);
    if (rt) ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)t->t, NULL, &t->rtv);
    t->w = w; t->h = h; t->fmt = fmt; return 1;
}
void r_tex_upload(uint32_t id, int fmt, int w, int h, const void *data, int pitch) { flush_draws();
    if (!active || !id || id >= NTEX || w <= 0 || h <= 0) return;
    struct rtex *t = &texs[id];
    if (fmt != RF_RGBA8) { w = (w + 3) & ~3; h = (h + 3) & ~3;
        if (mips_on()) { const uint8_t *d = bc_decode(fmt, w, h, (const uint8_t *)data, pitch); if (d) { data = d; pitch = w * 4; fmt = RF_RGBA8; } } }
    if (!t->t || t->w != w || t->h != h || t->fmt != fmt) { int rt = t->rtv != NULL; tex_release(t); if (!tex_create(t, fmt, w, h, rt)) return; }
    /* c397: textures uploaded on (nearly) every frame - the articulated shadow pictures, ~10-25 per frame in fights - skip
       the colour dilation below (4 passes over the texture; ~6 % of the frame in the profiler) */
    if (t->up_frame + 2 >= rframe && t->up_frame) t->up_streak++; else t->up_streak = 0; t->up_frame = rframe;
    { static int keep = -1; if (keep < 0) { const char *e = getenv("MW4X64_DILATEALL"); keep = e && *e == '1'; } if (keep) t->up_streak = 0; }   /* c404: A/B for the shadow glitches */
    if (t->up_streak < 4 && !t->rtv) {
        const uint8_t *rgba = data;
        int rgba_pitch = pitch;
        if (fmt != RF_RGBA8) {
            rgba = bc_decode(fmt, w, h, data, pitch);
            rgba_pitch = w * 4;
        }
        t->cutout = rgba && rgba_has_cutout(rgba, w, h, rgba_pitch);
    }
    if (t->mips && fmt == RF_RGBA8 && t->up_streak < 4) {   /* c382: transparent texels take a neighbour's colour, so mip levels do not blend in the key colour (dark/magenta fringes, "tree background") */
        static uint8_t *dl; static size_t dl_cap; size_t need = (size_t)w * h * 4; const uint8_t *src = (const uint8_t *)data; int any = 0;
        /* c386: only for binary (0/255) alpha with both transparent and opaque texels - a texture whose alpha is 0 everywhere
           (alpha not used, e.g. the SRM/LRM launcher skins) or graded (gloss / blend) is left as it is */
        { int z = 0, op = 0, mid = 0; for (int y = 0; y < h && !mid; y++) for (int x = 0; x < w; x++) { uint8_t av = src[(size_t)y * pitch + 4 * x + 3]; if (!av) z = 1; else if (av == 255) op = 1; else { mid = 1; break; } }
          any = z && op && !mid; }
        if (any) { if (need > dl_cap) { free(dl); dl = malloc(need); dl_cap = dl ? need : 0; }
            if (dl) { for (int y = 0; y < h; y++) memcpy(dl + (size_t)y * w * 4, src + (size_t)y * pitch, (size_t)w * 4);
                static uint8_t *mk; static size_t mk_cap; if ((size_t)w * h > mk_cap) { free(mk); mk = malloc((size_t)w * h); mk_cap = mk ? (size_t)w * h : 0; }
                if (mk) { for (size_t k = 0; k < (size_t)w * h; k++) mk[k] = dl[4 * k + 3] ? 2 : 0;   /* 2 = has a colour from an earlier pass */
                    static const int dx[4] = {-1, 1, 0, 0}, dy[4] = {0, 0, -1, 1};
                    for (int pass = 0; pass < 4; pass++) {
                        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { size_t at = (size_t)y * w + x; if (mk[at]) continue;
                            for (int k = 0; k < 4; k++) { int xx = x + dx[k], yy = y + dy[k]; if (xx < 0 || yy < 0 || xx >= w || yy >= h) continue; size_t nb = (size_t)yy * w + xx;
                                if (mk[nb] == 2) { memcpy(dl + 4 * at, dl + 4 * nb, 3); mk[at] = 1; break; } } }
                        for (size_t k = 0; k < (size_t)w * h; k++) if (mk[k] == 1) mk[k] = 2;
                    }
                    /* c386: texels more than 4 away from an opaque one keep their own colour (was black) */ }
                data = dl; pitch = w * 4; } } }
    ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)t->t, 0, NULL, data, pitch, 0);
    if (t->mips && t->srv) ID3D11DeviceContext_GenerateMips(ctx, t->srv);
}
/* c370: read a render-target texture back to the CPU (the game locks textures it rendered into) */
int r_tex_read(uint32_t id, int w, int h, uint8_t *rgba) { flush_draws();
    if (!active || !id || id >= NTEX) return 0;
    struct rtex *t = &texs[id];
    if (!t->t || t->fmt != RF_RGBA8 || t->w != w || t->h != h) return 0;
    static ID3D11Texture2D *stg; static int sw, sh;
    if (!stg || sw != w || sh != h) {
        if (stg) ID3D11Texture2D_Release(stg); stg = NULL;
        D3D11_TEXTURE2D_DESC d = {0}; d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &stg))) { stg = NULL; return 0; }
        sw = w; sh = h;
    }
    ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource *)stg, 0, 0, 0, 0, (ID3D11Resource *)t->t, 0, NULL);
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)stg, 0, D3D11_MAP_READ, 0, &m))) return 0;
    for (int y = 0; y < h; y++) memcpy(rgba + (size_t)y * w * 4, (const uint8_t *)m.pData + (size_t)y * m.RowPitch, (size_t)w * 4);
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)stg, 0);
    return 1;
}
/* c379: shadow pictures without GPU stalls. Each caster k of a frame copies its target into staging[k][frame % 3] and
   reads back the copy made 2 frames earlier (long finished on the GPU), so the CPU never waits for the frame being
   drawn. The shadow lags 2 frames. Returns 0 when there is no earlier copy (the caller then keeps the cleared pixels). */
/* c381: one staging atlas per ring entry (8 x 8 slots of up to 256 x 256) and ONE Map per frame for all casters
   (c379 mapped once per caster). The atlas written 2 frames ago is mapped at the first read of a frame and unmapped
   at present. */
#define LAG_SLOT 256
static ID3D11Texture2D *lag_atlas[3]; static uint64_t lag_stamp[64][3]; static int lag_w[64][3], lag_h[64][3]; static uint64_t rframe = 10;
static D3D11_MAPPED_SUBRESOURCE lag_map; static int lag_mapped = -1;
static void lag_unmap(void) { if (lag_mapped >= 0) { ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)lag_atlas[lag_mapped], 0); lag_mapped = -1; } }
int r_tex_read_lagged(uint32_t id, int slot, int w, int h, uint8_t *rgba) { flush_draws();
    if (!active || !id || id >= NTEX || slot < 0 || slot >= 64 || w > LAG_SLOT || h > LAG_SLOT) return 0;
    struct rtex *t = &texs[id]; if (!t->t || t->fmt != RF_RGBA8 || t->w != w || t->h != h) return 0;
    int cur = (int)(rframe % 3), old = (int)((rframe + 1) % 3);   /* old = written at rframe - 2 */
    for (int k = 0; k < 3; k++) if (!lag_atlas[k]) { D3D11_TEXTURE2D_DESC dd = {0}; dd.Width = 8 * LAG_SLOT; dd.Height = 8 * LAG_SLOT; dd.MipLevels = 1; dd.ArraySize = 1; dd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        dd.SampleDesc.Count = 1; dd.Usage = D3D11_USAGE_STAGING; dd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(ID3D11Device_CreateTexture2D(dev, &dd, NULL, &lag_atlas[k]))) { lag_atlas[k] = NULL; return 0; } }
    if (lag_mapped == cur) lag_unmap();   /* never copy into a mapped atlas */
    D3D11_BOX box = {0, 0, 0, (UINT)w, (UINT)h, 1};
    ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource *)lag_atlas[cur], 0, (UINT)((slot & 7) * LAG_SLOT), (UINT)((slot >> 3) * LAG_SLOT), 0, (ID3D11Resource *)t->t, 0, &box);
    lag_stamp[slot][cur] = rframe; lag_w[slot][cur] = w; lag_h[slot][cur] = h;
    if (lag_stamp[slot][old] + 2 != rframe || lag_w[slot][old] != w || lag_h[slot][old] != h) return 0;
    if (lag_mapped != old) { lag_unmap(); if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)lag_atlas[old], 0, D3D11_MAP_READ, 0, &lag_map))) return 0; lag_mapped = old; }
    const uint8_t *base = (const uint8_t *)lag_map.pData + (size_t)((slot >> 3) * LAG_SLOT) * lag_map.RowPitch + (size_t)((slot & 7) * LAG_SLOT) * 4;
    for (int y = 0; y < h; y++) memcpy(rgba + (size_t)y * w * 4, base + (size_t)y * lag_map.RowPitch, (size_t)w * 4);
    return 1;
}
void r_set_target(uint32_t id, int w, int h) { lw_flush(); flush_draws();
    if (!active) return;
    if (!id || id >= NTEX) { cur_rtv = bb_rtv; cur_dsv = bb_dsv; cur_w = win_w; cur_h = win_h; return; }
    struct rtex *t = &texs[id];
    if (!t->rtv || t->w != w || t->h != h) { tex_release(t); if (!tex_create(t, RF_RGBA8, w, h, 1)) { cur_rtv = bb_rtv; cur_dsv = bb_dsv; cur_w = win_w; cur_h = win_h; return; } }
    if (!t->dsv) { make_depth(w, h, &t->dt, &t->dsv); if (t->dsv) ID3D11DeviceContext_ClearDepthStencilView(ctx, t->dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0); }
    cur_rtv = t->rtv; cur_dsv = t->dsv; cur_w = w; cur_h = h;
}
void r_clear(uint32_t flags, uint32_t color, float z, int nrect, const int32_t *rects) { flush_draws();
    if (!active) return; (void)nrect; (void)rects;   /* rect lists: whole target for now */
    if (flags & 1) { float c[4] = {((color >> 16) & 255) / 255.f, ((color >> 8) & 255) / 255.f, (color & 255) / 255.f, (color >> 24) / 255.f};
        ID3D11DeviceContext_ClearRenderTargetView(ctx, cur_rtv, c); }
    if ((flags & 6) && cur_dsv) ID3D11DeviceContext_ClearDepthStencilView(ctx, cur_dsv, ((flags & 2) ? D3D11_CLEAR_DEPTH : 0) | ((flags & 4) ? D3D11_CLEAR_STENCIL : 0), z, 0);
}

/* ---- state objects (cached) ---- */
static const D3D11_BLEND blend_map[] = {D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_SRC_COLOR, D3D11_BLEND_INV_SRC_COLOR,
    D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_DEST_ALPHA, D3D11_BLEND_INV_DEST_ALPHA, D3D11_BLEND_DEST_COLOR,
    D3D11_BLEND_INV_DEST_COLOR, D3D11_BLEND_SRC_ALPHA_SAT, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA};
static ID3D11BlendState *bstates[2][14][14];
static ID3D11BlendState *get_blend(int en, int src, int dst) {
    if (src < 1 || src > 13) src = 2; if (dst < 1 || dst > 13) dst = 1; if (!en) { src = 2; dst = 1; }
    ID3D11BlendState **p = &bstates[en][src][dst]; if (*p) return *p;
    D3D11_BLEND s = blend_map[src], d = blend_map[dst];
    if (src == 12) { s = D3D11_BLEND_SRC_ALPHA; d = D3D11_BLEND_INV_SRC_ALPHA; }   /* BOTHSRCALPHA */
    if (src == 13) { s = D3D11_BLEND_INV_SRC_ALPHA; d = D3D11_BLEND_SRC_ALPHA; }   /* BOTHINVSRCALPHA */
    D3D11_BLEND_DESC bd = {0}; bd.RenderTarget[0].BlendEnable = en; bd.RenderTarget[0].SrcBlend = s; bd.RenderTarget[0].DestBlend = d;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    D3D11_BLEND sa = s, da = d;   /* alpha factors may not use colour terms */
    if (sa == D3D11_BLEND_SRC_COLOR) sa = D3D11_BLEND_SRC_ALPHA; if (sa == D3D11_BLEND_INV_SRC_COLOR) sa = D3D11_BLEND_INV_SRC_ALPHA;
    if (sa == D3D11_BLEND_DEST_COLOR) sa = D3D11_BLEND_DEST_ALPHA; if (sa == D3D11_BLEND_INV_DEST_COLOR) sa = D3D11_BLEND_INV_DEST_ALPHA;
    if (da == D3D11_BLEND_SRC_COLOR) da = D3D11_BLEND_SRC_ALPHA; if (da == D3D11_BLEND_INV_SRC_COLOR) da = D3D11_BLEND_INV_SRC_ALPHA;
    if (da == D3D11_BLEND_DEST_COLOR) da = D3D11_BLEND_DEST_ALPHA; if (da == D3D11_BLEND_INV_DEST_COLOR) da = D3D11_BLEND_INV_DEST_ALPHA;
    bd.RenderTarget[0].SrcBlendAlpha = sa; bd.RenderTarget[0].DestBlendAlpha = da; bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ID3D11Device_CreateBlendState(dev, &bd, p); return *p;
}
static ID3D11DepthStencilState *dstates[2][2][9];
static ID3D11DepthStencilState *get_depth(int en, int wr, int fn) {
    if (fn < 1 || fn > 8) fn = 4; ID3D11DepthStencilState **p = &dstates[en != 0][wr != 0][fn]; if (*p) return *p;
    D3D11_DEPTH_STENCIL_DESC d = {0}; d.DepthEnable = en != 0; d.DepthWriteMask = (en && wr) ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
    d.DepthFunc = (D3D11_COMPARISON_FUNC)fn;     /* D3DCMP_* has the same numbering as D3D11_COMPARISON_* */
    ID3D11Device_CreateDepthStencilState(dev, &d, p); return *p;
}
static ID3D11RasterizerState *rstates[4][2][2][2][2];
static ID3D11RasterizerState *get_raster_b(int cull, int wire, int scissor, int noclip, int bias);
static ID3D11RasterizerState *get_raster_c(int cull, int wire, int scissor, int noclip) { return get_raster_b(cull, wire, scissor, noclip, 0); }
static ID3D11RasterizerState *get_raster(int cull, int wire, int scissor) { return get_raster_c(cull, wire, scissor, 0); }
/* c391: bias = 1 for overlay passes drawn on top of existing geometry (damage marks / decals: blended, depth test
   LESSEQUAL, no depth write). The game draws them coplanar with the mech surface from separately computed vertices,
   so with a 24-bit depth buffer they flickered in and out ("glittering" damage textures). They are pulled slightly
   toward the camera. MW4X64_DECALBIAS=<units> (default 64, 0 = off); slope part 2.0 */
static int decal_bias_units(void) { static int v = -1; if (v < 0) { const char *e = getenv("MW4X64_DECALBIAS"); v = e ? atoi(e) : 64; if (v < 0) v = 0; } return v; }
static ID3D11RasterizerState *get_raster_b(int cull, int wire, int scissor, int noclip, int bias) {
    if (cull < 1 || cull > 3) cull = 1; ID3D11RasterizerState **p = &rstates[cull][wire != 0][scissor != 0][noclip != 0][bias != 0]; if (*p) return *p;
    D3D11_RASTERIZER_DESC r = {0}; r.FillMode = wire ? D3D11_FILL_WIREFRAME : D3D11_FILL_SOLID;
    r.CullMode = cull == 1 ? D3D11_CULL_NONE : cull == 3 ? D3D11_CULL_BACK : D3D11_CULL_FRONT; /* D3DCULL_CCW culls counter-clockwise */
    r.FrontCounterClockwise = FALSE; r.DepthClipEnable = noclip ? FALSE : TRUE; r.ScissorEnable = scissor != 0;   /* c375: pre-transformed vertices are not clipped by depth (D3D7 behaviour): far effects no longer vanish */
    if (bias && decal_bias_units()) { r.DepthBias = -decal_bias_units(); r.SlopeScaledDepthBias = -2.0f; r.DepthBiasClamp = 0; }
    ID3D11Device_CreateRasterizerState(dev, &r, p); return *p;
}
static ID3D11SamplerState *sstates[5][5][3][2];
static ID3D11SamplerState *get_sampler_m(int au, int av, int filt, int mip);
static ID3D11SamplerState *get_sampler(int au, int av, int filt) { return get_sampler_m(au, av, filt, 0); }
static ID3D11SamplerState *get_sampler_m(int au, int av, int filt, int mip) {   /* c375: mip = 1 uses the mip chain (D3DTSS_MIPFILTER point/linear) */
    if (au < 1 || au > 4) au = 1; if (av < 1 || av > 4) av = 1; mip = mip != 0; ID3D11SamplerState **p = &sstates[au][av][filt][mip]; if (*p) return *p;
    static const D3D11_TEXTURE_ADDRESS_MODE am[] = {D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_MIRROR, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_BORDER};
    static int aniso = -1; if (aniso < 0) { const char *e = getenv("MW4X64_ANISO"); aniso = e ? atoi(e) : 8; if (aniso > 16) aniso = 16; }
    D3D11_SAMPLER_DESC s = {0}; s.Filter = filt == 0 ? D3D11_FILTER_MIN_MAG_MIP_POINT : (filt == 2 || (mip && aniso > 1)) ? D3D11_FILTER_ANISOTROPIC : D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    s.AddressU = am[au]; s.AddressV = am[av]; s.AddressW = D3D11_TEXTURE_ADDRESS_WRAP; s.MaxAnisotropy = aniso > 1 ? aniso : 1; s.MaxLOD = mip ? D3D11_FLOAT32_MAX : 0;
    s.ComparisonFunc = D3D11_COMPARISON_NEVER;
    ID3D11Device_CreateSamplerState(dev, &s, p); return *p;
}

static float f32(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static void put4(float *d, float a, float b, float c, float e) { d[0] = a; d[1] = b; d[2] = c; d[3] = e; }
static void colf(float *d, uint32_t c) { put4(d, ((c >> 16) & 255) / 255.f, ((c >> 8) & 255) / 255.f, (c & 255) / 255.f, (c >> 24) / 255.f); }

/* c380: state cache. bind_main used to map both constant buffers and set every pipeline state for every draw (~3000
   draws per frame). Now the constant data is built on the stack and uploaded only when it changed, and each state is
   set only when it differs from the last one set. Anything else that touches the pipeline bumps bind_gen. */
static unsigned bind_gen = 1, bind_seen;
static float vs_last[304]; static int32_t ps_last[64]; static int vs_ok, ps_ok;
static ID3D11ShaderResourceView *l_srv[2]; static ID3D11SamplerState *l_smp[2]; static ID3D11BlendState *l_bs; static ID3D11DepthStencilState *l_ds;
static ID3D11RasterizerState *l_rs; static D3D11_VIEWPORT l_vp; static int l_vp_ok; static ID3D11RenderTargetView *l_rtv; static ID3D11DepthStencilView *l_dsv; static int l_topo = -1;
static uint32_t bk_id; static ID3D11ShaderResourceView *bk_srv;   /* c434 baked mission shadow mask */
void r_sun_baked(uint32_t id) { flush_draws(); bk_id = id; bind_gen++; }
static ID3D11Texture2D *sh_texs[2]; static ID3D11DepthStencilView *sh_dsvs[2]; static ID3D11ShaderResourceView *sh_srvs[2]; static ID3D11SamplerState *sh_smp;   /* c429 sun shadow map; c443 [0] near, [1] far */
#define sh_srv sh_srvs[0]
static ID3D11Texture2D *pl_tex; static ID3D11DepthStencilView *pl_dsv; static ID3D11ShaderResourceView *pl_srv; static int pl_face;   /* c449 point light shadow atlas (3 x 2 faces) */
static void bind_main(const RState *s) {
    int full = bind_seen != bind_gen || l_rtv != cur_rtv || l_dsv != cur_dsv;
    if (full) {
        bind_seen = bind_gen; l_rtv = cur_rtv; l_dsv = cur_dsv; vs_ok = ps_ok = 0; l_srv[0] = l_srv[1] = NULL; l_smp[0] = l_smp[1] = NULL; l_bs = NULL; l_ds = NULL; l_rs = NULL; l_vp_ok = 0; l_topo = -1;
        ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &cur_rtv, cur_dsv);
        ID3D11DeviceContext_IASetInputLayout(ctx, layout);
        ID3D11DeviceContext_VSSetShader(ctx, vs_main, NULL, 0); ID3D11DeviceContext_PSSetShader(ctx, ps_main, NULL, 0);
        UINT stride = sizeof(RVert), off = 0; ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &vbuf, &stride, &off);
        ID3D11DeviceContext_IASetIndexBuffer(ctx, ibuf, DXGI_FORMAT_R16_UINT, 0);
        ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 1, &cb_vs); ID3D11DeviceContext_PSSetConstantBuffers(ctx, 1, 1, &cb_ps);
        if (sh_srv) { ID3D11DeviceContext_PSSetShaderResources(ctx, 2, 1, &sh_srv); ID3D11DeviceContext_PSSetSamplers(ctx, 2, 1, &sh_smp); }   /* c429 */
        if (sh_srvs[1]) ID3D11DeviceContext_PSSetShaderResources(ctx, 4, 1, &sh_srvs[1]);   /* c443 far cascade */
        if (cb_pl) ID3D11DeviceContext_PSSetConstantBuffers(ctx, 4, 1, &cb_pl);   /* c449 point lights */
        { ID3D11ShaderResourceView *pv = pl_srv ? pl_srv : NULL; if (pv) ID3D11DeviceContext_PSSetShaderResources(ctx, 5, 1, &pv); }
        bk_srv = (bk_id && bk_id < NTEX) ? texs[bk_id].srv : NULL;   /* c434 */
        if (bk_srv) { ID3D11DeviceContext_PSSetShaderResources(ctx, 3, 1, &bk_srv); ID3D11SamplerState *sm = get_sampler(3, 3, 1); ID3D11DeviceContext_PSSetSamplers(ctx, 3, 1, &sm); }
    }
    D3D11_MAPPED_SUBRESOURCE m;
    {   float vsd[304];   /* c434: 288 floats (was 256); c449 304 */
        float *c = vsd; memset(c, 0, sizeof vsd);
        memcpy(c, s->world, 64); memcpy(c + 16, s->view, 64); memcpy(c + 32, s->proj, 64);
        put4(c + 48, (float)cur_w, (float)cur_h, s->rhw ? 1.f : 0.f, s->rs[137] ? 1.f : 0.f);
        put4(c + 52, s->has_diffuse ? 1.f : 0.f, s->has_specular ? 1.f : 0.f, s->has_normal ? 1.f : 0.f, s->rs[141] ? 1.f : 0.f);
        int fogon = s->rs[28] != 0, table = s->rs[35], vmode = s->rs[140];
        int mode = !fogon ? 0 : table ? table : (s->rhw ? 0 : vmode);
        put4(c + 56, f32(s->rs[36]), f32(s->rs[37]), f32(s->rs[38]), (float)mode);
        put4(c + 60, (fogon && table) ? 1.f : 0.f, 0, 0, 0);
        memcpy(c + 64, s->mat_diffuse, 16); memcpy(c + 68, s->mat_ambient, 16); memcpy(c + 72, s->mat_specular, 16); memcpy(c + 76, s->mat_emissive, 16);
        colf(c + 80, s->rs[139]);
        int n = s->nlights > 4 ? 4 : s->nlights;
        for (int k = 0; k < n; k++) {
            put4(c + 84 + 4 * k, (float)s->light[k].type, 0, 0, 0); memcpy(c + 100 + 4 * k, s->light[k].diffuse, 16); memcpy(c + 116 + 4 * k, s->light[k].ambient, 16);
            put4(c + 132 + 4 * k, s->light[k].pos[0], s->light[k].pos[1], s->light[k].pos[2], 1);
            put4(c + 148 + 4 * k, s->light[k].dir[0], s->light[k].dir[1], s->light[k].dir[2], 0);
            put4(c + 164 + 4 * k, s->light[k].att0, s->light[k].att1, s->light[k].att2, s->light[k].range);
        }
        put4(c + 180, (float)n, 0, 0, 0);
        memcpy(c + 184, s->texm[0], 64); memcpy(c + 200, s->texm[1], 64);
        if (!s->rhw) for (int k = 0; k < 2; k++) {   /* c370: texture coordinate generation + texture transforms (projected shadows) */
            uint32_t tci = s->tss[k][11] >> 16, ff = s->tss[k][24];
            put4(c + 216 + 4 * k, (float)(tci <= 3 ? tci : 0), (float)(ff & 255), (ff & 256) ? 1.f : 0.f, 0);
        }
        memcpy(c + 224, s->shm, 64); memcpy(c + 240, s->shp, 16);   /* c429 */
        memcpy(c + 244, s->shm2, 64); put4(c + 260, s->shb[0] > 0 && bk_srv ? 1.f : 0.f, s->shb[2] > 0 && sh_srvs[1] ? 1.f : 0.f, 0, 0);   /* c434; c443 far */
        memcpy(c + 264, s->shm3, 64);   /* c443 */
        memcpy(c + 280, s->shq, 64);   /* c449 */
        if (!vs_ok || memcmp(vsd, vs_last, sizeof vsd)) {
            if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)cb_vs, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) { memcpy(m.pData, vsd, sizeof vsd); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)cb_vs, 0); memcpy(vs_last, vsd, sizeof vsd); vs_ok = 1; }
        }
    }
    {   int32_t psd[64];
        int32_t *ci = psd; float *cf = (float *)psd; memset(ci, 0, 256);
        for (int k = 0; k < 2; k++) {
            ci[4 * k + 0] = s->tss[k][1]; ci[4 * k + 1] = s->tss[k][2]; ci[4 * k + 2] = s->tss[k][3]; ci[4 * k + 3] = s->tss[k][11] & 0xffff;
            ci[8 + 4 * k + 0] = s->tss[k][4]; ci[8 + 4 * k + 1] = s->tss[k][5]; ci[8 + 4 * k + 2] = s->tss[k][6];
        }
        colf(cf + 16, s->rs[60]); colf(cf + 20, s->rs[34]);
        ci[24] = s->rs[15] != 0; ci[25] = s->rs[25]; ci[26] = s->rs[41] != 0; ci[27] = s->rs[29] != 0;
        put4(cf + 28, (s->rs[24] & 255) / 255.f, s->rs[28] ? 1.f : 0.f, s->tex[0] ? 1.f : 0.f, s->tex[1] ? 1.f : 0.f);
        memcpy(cf + 32, s->shp, 16); if (!sh_srv) cf[32] = 0;   /* c429 */
        put4(cf + 36, s->shb[0] > 0 && bk_srv ? s->shb[0] : 0.f, s->shb[1], s->shb[2] > 0 && sh_srvs[1] ? 1.f : 0.f, s->shb[3]);
        put4(cf + 40, s->decal_mul ? 1.f : 0.f, s->pl_noground ? 1.f : 0.f, (s->rs[27] && !s->pl_noground) ? 1.f : 0.f, 0);   /* c620 .z: blended effect (flares, smoke, beams) - no enhanced shading */   /* c582 .y: ground, no point-light-in-shade */ if (s->decal_mul) cf[29] = 0;   /* c468: multiply decal, no fog tint */   /* c434; c438 .y = baked near; c443 .z far on, .w far bias */
        if (!ps_ok || memcmp(psd, ps_last, sizeof psd)) {
            if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)cb_ps, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) { memcpy(m.pData, psd, sizeof psd); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)cb_ps, 0); memcpy(ps_last, psd, sizeof psd); ps_ok = 1; }
        }
    }
    ID3D11ShaderResourceView *srv[2]; ID3D11SamplerState *smp[2];
    for (int k = 0; k < 2; k++) {
        uint32_t id = s->tex[k]; srv[k] = (id && id < NTEX && texs[id].srv && texs[id].rtv != cur_rtv) ? texs[id].srv : white_srv;
        int mag = s->tss[k][16], min = s->tss[k][17];
        int filt = (mag >= 2 || min >= 2) ? ((s->tss[k][21] > 1 && (min == 4 || mag == 4)) ? 2 : 1) : 0;
        /* c499: additive (ONE / ONE) light-map pass with a clamped texture (searchlight / weapon light on mechs): its texture
           coordinates run far outside 0..1 (-25..11) over the lit triangles, so the gradient picked the 1x1 mip = the light
           texture's average over the whole triangle (bright flat patches on mech parts at night). D3D7 had no mips for it:
           level 0 only, out-of-range texels = the black edge. MW4X64_LMNOMIP=0 = off */
        static int lmnm = -1; if (lmnm < 0) { const char *e = getenv("MW4X64_LMNOMIP"); lmnm = !(e && *e == '0'); }
        int lmp = lmnm && s->rs[27] && s->rs[19] == 2 && s->rs[20] == 2 && s->tss[k][13] == 3 && s->tss[k][14] == 3;
        smp[k] = get_sampler_m(s->tss[k][13], s->tss[k][14], filt, s->tss[k][18] >= 2 && !lmp);
    }
    if (srv[0] != l_srv[0] || srv[1] != l_srv[1]) { ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 2, srv); l_srv[0] = srv[0]; l_srv[1] = srv[1]; }
    if (smp[0] != l_smp[0] || smp[1] != l_smp[1]) { ID3D11DeviceContext_PSSetSamplers(ctx, 0, 2, smp); l_smp[0] = smp[0]; l_smp[1] = smp[1]; }
    { ID3D11BlendState *bs = s->decal_mul ? get_blend(1, 9, 1) : get_blend(s->rs[27] != 0, s->rs[19], s->rs[20]);   /* c468: DESTCOLOR / ZERO */ if (bs != l_bs) { float bf[4] = {0}; ID3D11DeviceContext_OMSetBlendState(ctx, bs, bf, 0xffffffffu); l_bs = bs; } }
    int zw_ = s->decal_nozw ? 0 : (int)s->rs[14];   /* c473 */
    { ID3D11DepthStencilState *ds = get_depth(s->rs[7] != 0 && cur_dsv, zw_, s->rs[23]); if (ds != l_ds) { ID3D11DeviceContext_OMSetDepthStencilState(ctx, ds, 0); l_ds = ds; } }
    /* c497: D3D7 clips pre-transformed vertices to the viewport; the game draws the target window (bottom left, the
       targeted mech) with a small viewport and relied on that - the mech's legs were drawn below the window. A viewport
       smaller than the target now becomes a scissor rect. MW4X64_VPSCISSOR=0 = off. */
    static int vpsc = -1; if (vpsc < 0) { const char *e = getenv("MW4X64_VPSCISSOR"); vpsc = !(e && *e == '0'); }
    float target_x = 1.0f, target_y = 1.0f;
    if (cur_rtv == gbb.rtv && gbb.rtv) {
        target_x = (float)gbb.w / cur_w;
        target_y = (float)gbb.h / cur_h;
    }
    int sc_ = 0; D3D11_RECT sr_ = {0};
    if (vpsc && s->rhw && s->vp_w > 0 && s->vp_h > 0 && (s->vp_x > 0 || s->vp_y > 0 || s->vp_w < cur_w || s->vp_h < cur_h)) {
        sc_ = 1;
        sr_.left = (LONG)(s->vp_x * target_x); sr_.top = (LONG)(s->vp_y * target_y);
        sr_.right = (LONG)((s->vp_x + s->vp_w) * target_x);
        sr_.bottom = (LONG)((s->vp_y + s->vp_h) * target_y);
        static D3D11_RECT l_sr; static int l_sr_ok; if (!l_sr_ok || memcmp(&sr_, &l_sr, sizeof sr_)) { ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &sr_); l_sr = sr_; l_sr_ok = 1; } }
    { ID3D11RasterizerState *rs = get_raster_b(s->rs[22], s->rs[8] == 2, sc_, s->rhw, s->rs[7] && !zw_ && s->rs[23] == 4 && s->rs[27] && cur_dsv); if (rs != l_rs) { ID3D11DeviceContext_RSSetState(ctx, rs); l_rs = rs; } }
    D3D11_VIEWPORT vp;
    if (s->rhw) { vp.TopLeftX = 0; vp.TopLeftY = 0; vp.Width = (float)cur_w; vp.Height = (float)cur_h; vp.MinDepth = 0; vp.MaxDepth = 1; }
    else { vp.TopLeftX = s->vp_x; vp.TopLeftY = s->vp_y; vp.Width = s->vp_w > 0 ? s->vp_w : cur_w; vp.Height = s->vp_h > 0 ? s->vp_h : cur_h;
           vp.MinDepth = s->vp_minz; vp.MaxDepth = s->vp_maxz > s->vp_minz ? s->vp_maxz : 1; }
    vp.TopLeftX *= target_x; vp.Width *= target_x;
    vp.TopLeftY *= target_y; vp.Height *= target_y;
    if (!l_vp_ok || memcmp(&vp, &l_vp, sizeof vp)) { ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp); l_vp = vp; l_vp_ok = 1; }
}

static int put_verts(const RVert *v, int n) {
    if (n > VB_VERTS) return -1;
    D3D11_MAP mode = D3D11_MAP_WRITE_NO_OVERWRITE; if (vb_pos + n > VB_VERTS) { vb_pos = 0; mode = D3D11_MAP_WRITE_DISCARD; }
    D3D11_MAPPED_SUBRESOURCE m; if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)vbuf, 0, mode, 0, &m))) return -1;
    memcpy((RVert *)m.pData + vb_pos, v, n * sizeof(RVert)); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)vbuf, 0);
    int at = vb_pos; vb_pos += n; return at;
}
static int put_idx(const uint16_t *ix, int n) {
    if (n > IB_IDX) return -1;
    D3D11_MAP mode = D3D11_MAP_WRITE_NO_OVERWRITE; if (ib_pos + n > IB_IDX) { ib_pos = 0; mode = D3D11_MAP_WRITE_DISCARD; }
    D3D11_MAPPED_SUBRESOURCE m; if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)ibuf, 0, mode, 0, &m))) return -1;
    memcpy((uint16_t *)m.pData + ib_pos, ix, n * 2); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)ibuf, 0);
    int at = ib_pos; ib_pos += n; return at;
}
/* c381: draw batching. r_draw only records (vertices/indices into CPU arrays, the state once per change, the target);
   flush_draws uploads all vertices and indices with one Map each and issues the recorded draws. Every other entry
   point that could change what a recorded draw sees (textures, targets, clears, blits, readbacks, present) flushes
   first, so the order of GPU work is unchanged. Replaces ~3000 vertex/index buffer Maps per frame. MW4X64_BATCH=0 = off. */
typedef struct { int st, topo, vb, nv, ib, ni, w, h; ID3D11RenderTargetView *rtv; ID3D11DepthStencilView *dsv; } DrawRec;
static RVert *bv; static uint16_t *bi; static int bv_n, bi_n;
static RState *bst; static int bst_n, bst_cap; static DrawRec *brec; static int brec_n, brec_cap; static int batch_on = -1;
static uint32_t st_flushes;
/* c545: draw merging. Consecutive recorded draws with the same state, target and a list topology (points, lines,
   triangles) become one GPU draw: the vertices are already contiguous in bv, so a non-indexed draw only grows nv and
   an indexed one appends its indices rebased to the first record's base vertex (kept when the rebased index fits 16 bits).
   Primitives inside one draw rasterize in order, so blending order is unchanged. Pre-transformed (rhw) draws also
   compare their state without the fields the rhw shader path never reads (matrices, texture transforms, depth range,
   material, lights), so particles / HUD quads that differ only there share one state. ruins01: ~9300 draws per frame,
   ~800 runs of equal state. MW4X64_MERGE=0 = off (the rhw state compare stays exact then too). */
static uint32_t st_rec_draws, st_gpu_draws; static int merge_on = -1;
static void rhw_canon(RState *t) {   /* c546: in place on the stored copy (was a 2.2 KB copy per rhw draw) */
    memset(t->world, 0, (size_t)((char *)&t->vp_x - (char *)t->world));   /* world, view, proj, texm */
    t->vp_minz = t->vp_maxz = 0;
    memset(t->mat_diffuse, 0, (size_t)((char *)t->shm - (char *)t->mat_diffuse));   /* material, nlights, lights */
}
static int rhw_same(const RState *c, const RState *s) {   /* c = stored canonical copy, s = new rhw state: compare only what the rhw path reads */
    const char *b = (const char *)s;
    return !memcmp(c, s, (size_t)((const char *)s->world - b)) && !memcmp(&c->vp_x, &s->vp_x, (size_t)((const char *)&s->vp_minz - (const char *)&s->vp_x))
        && !memcmp(c->shm, s->shm, sizeof *s - (size_t)((const char *)s->shm - b));
}
static void flush_draws(void) {
    if (!brec_n) return;
    st_flushes++;
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)vbuf, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) { brec_n = bv_n = bi_n = bst_n = 0; return; }
    memcpy(m.pData, bv, (size_t)bv_n * sizeof(RVert)); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)vbuf, 0);
    if (bi_n) { if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)ibuf, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) { brec_n = bv_n = bi_n = bst_n = 0; return; }
        memcpy(m.pData, bi, (size_t)bi_n * 2); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)ibuf, 0); }
    vb_pos = VB_VERTS; ib_pos = IB_IDX;   /* the unbatched path starts over with DISCARD */
    ID3D11RenderTargetView *srtv = cur_rtv; ID3D11DepthStencilView *sdsv = cur_dsv; int sw0 = cur_w, sh0 = cur_h;
    for (int k = 0; k < brec_n; k++) { DrawRec *r = &brec[k];
        cur_rtv = r->rtv; cur_dsv = r->dsv; cur_w = r->w; cur_h = r->h;
        /* c393: consecutive draws with the same state and target skip the constant-buffer rebuild (2 KB per draw) */
        if (!k || r->st != brec[k - 1].st || r->rtv != brec[k - 1].rtv || r->dsv != brec[k - 1].dsv || r->w != brec[k - 1].w || r->h != brec[k - 1].h) bind_main(&bst[r->st]);
        if (r->topo != l_topo) { ID3D11DeviceContext_IASetPrimitiveTopology(ctx, (D3D11_PRIMITIVE_TOPOLOGY)r->topo); l_topo = r->topo; }
        if (r->ni) ID3D11DeviceContext_DrawIndexed(ctx, r->ni, r->ib, r->vb); else ID3D11DeviceContext_Draw(ctx, r->nv, r->vb);
    }
    st_gpu_draws += brec_n;   /* c545 */
    cur_rtv = srtv; cur_dsv = sdsv; cur_w = sw0; cur_h = sh0;
    brec_n = bv_n = bi_n = bst_n = 0;
}
static int batch_draw(const RState *s, int topo, const RVert *v, int nv, const uint16_t *idx, int ni) {
    if (batch_on < 0) { const char *e = getenv("MW4X64_BATCH"); batch_on = !(e && *e == '0'); if (!bv) { bv = malloc((size_t)VB_VERTS * sizeof(RVert)); bi = malloc((size_t)IB_IDX * 2); } if (!bv || !bi) batch_on = 0;
        rlog("draw batching %s (MW4X64_BATCH=0 turns it off)", batch_on ? "on" : "off"); }
    if (!batch_on || nv > VB_VERTS || ni > IB_IDX) return 0;
    if (bv_n + nv > VB_VERTS || bi_n + ni > IB_IDX) flush_draws();
    if (merge_on < 0) { const char *e = getenv("MW4X64_MERGE"); merge_on = !(e && *e == '0'); rlog("draw merging %s (MW4X64_MERGE=0 turns it off)", merge_on ? "on" : "off"); }
    st_rec_draws++;
    int canon = merge_on && s->rhw;   /* c545; c546 */
    if (!bst_n || (canon ? !rhw_same(&bst[bst_n - 1], s) : memcmp(&bst[bst_n - 1], s, sizeof *s) != 0)) {
        if (bst_n == bst_cap) { int nc = bst_cap ? bst_cap * 2 : 256; RState *n = realloc(bst, (size_t)nc * sizeof *n); if (!n) { flush_draws(); return 0; } bst = n; bst_cap = nc; }
        memcpy(&bst[bst_n++], s, sizeof *s); if (canon) rhw_canon(&bst[bst_n - 1]); }
    if (merge_on && brec_n && (topo == 1 || topo == 2 || topo == 4)) {   /* c545 */
        DrawRec *p = &brec[brec_n - 1];
        if (p->st == bst_n - 1 && p->topo == topo && p->rtv == cur_rtv && p->dsv == cur_dsv && p->w == cur_w && p->h == cur_h && p->vb + p->nv == bv_n && (p->ni != 0) == (idx != NULL) && (idx ? p->ni : p->nv) % (topo == 4 ? 3 : topo) == 0 && (idx ? ni : nv) % (topo == 4 ? 3 : topo) == 0) {
            if (!idx) { memcpy(bv + bv_n, v, (size_t)nv * sizeof(RVert)); bv_n += nv; p->nv += nv; return 1; }
            int off = bv_n - p->vb, mx = 0; for (int k = 0; k < ni; k++) if (idx[k] > mx) mx = idx[k];
            if (off + mx <= 65535 && p->ib + p->ni == bi_n) {
                memcpy(bv + bv_n, v, (size_t)nv * sizeof(RVert)); bv_n += nv; p->nv += nv;
                for (int k = 0; k < ni; k++) bi[bi_n + k] = (uint16_t)(idx[k] + off);
                bi_n += ni; p->ni += ni; return 1; }
        }
    }
    if (brec_n == brec_cap) { int nc = brec_cap ? brec_cap * 2 : 1024; DrawRec *n = realloc(brec, (size_t)nc * sizeof *n); if (!n) { flush_draws(); return 0; } brec = n; brec_cap = nc; }
    DrawRec *r = &brec[brec_n++]; r->st = bst_n - 1; r->topo = topo; r->vb = bv_n; r->nv = nv; r->ib = bi_n; r->ni = idx ? ni : 0; r->rtv = cur_rtv; r->dsv = cur_dsv; r->w = cur_w; r->h = cur_h;
    memcpy(bv + bv_n, v, (size_t)nv * sizeof(RVert)); bv_n += nv;
    if (idx) { memcpy(bi + bi_n, idx, (size_t)ni * 2); bi_n += ni; }
    return 1;
}
/* c412: lens flares (gosFX::Flare: additive ONE/ONE, z test ALWAYS, no z write, pre-transformed) decide visibility with a
   ray cast in the game that does not catch the player's own lamp (its flare showed over the own mech in third person and
   as a haze over the lower screen in the cockpit). Each flare draw now also issues a D3D11 occlusion query: a 3x3 pixel
   quad at the flare's centre, at its depth, depth test LESSEQUAL against the scene drawn so far. The result read back two
   frames later fades the flare (0.25 per frame) in or out. Flares identified by their order in the frame (max 64).
   MW4X64_FLAREOCC=0 = off. */
#define FLQ 64
static ID3D11Query *flq[3][FLQ]; static int flq_used[3][FLQ]; static float fl_fade[FLQ] = {0}; static int fl_vis[FLQ]; static int fl_idx, fl_on = -1;
static void r_draw_inner(const RState *s, int prim, const RVert *v, int nv, const uint16_t *idx, int ni);
static int flare_draw(const RState *s, int prim, const RVert *v, int nv, const uint16_t *idx, int ni) {
    if (fl_on < 0) { const char *e = getenv("MW4X64_FLAREOCC"); fl_on = e && *e == '1'; for (int i = 0; i < FLQ; i++) { fl_vis[i] = 1; fl_fade[i] = 1; } rlog("flare occlusion test %s (c431: off by default = the game's own star / flare behaviour; MW4X64_FLAREOCC=1 turns it on)", fl_on ? "on" : "off"); }
    if (!fl_on || fl_idx >= FLQ || nv > 64 || cur_rtv != bb_rtv) return 0;   /* screen only */
    int k = fl_idx++; int f = (int)(rframe % 3), fr = (int)((rframe + 1) % 3);   /* fr = ring entry written two frames ago */
    if (flq_used[fr][k] && flq[fr][k]) { UINT64 n = 0; if (ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)flq[fr][k], &n, sizeof n, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK) { fl_vis[k] = n > 0; flq_used[fr][k] = 0; } }
    float cx = 0, cy = 0, zmin = 1e9f; for (int i = 0; i < nv; i++) { cx += v[i].x; cy += v[i].y; if (v[i].z < zmin) zmin = v[i].z; } cx /= nv; cy /= nv;
    int on_screen = cx >= 1 && cy >= 1 && cx < cur_w - 2 && cy < cur_h - 2;
    if (!on_screen) fl_vis[k] = 1;
    else {
        if (!flq[f][k]) { D3D11_QUERY_DESC qd = {D3D11_QUERY_OCCLUSION, 0}; ID3D11Device_CreateQuery(dev, &qd, &flq[f][k]); }
        if (flq[f][k]) {
            RState q = *s; q.rs[19] = 1; q.rs[20] = 2; q.rs[23] = 4; q.rs[14] = 0;   /* blend ZERO/ONE (no visible change), z LESSEQUAL, no z write */
            RVert t[6]; float zq = zmin > 1e-4f ? zmin - 1e-4f : zmin; const float px[6] = {-1.5f, 1.5f, -1.5f, 1.5f, 1.5f, -1.5f}, py[6] = {-1.5f, -1.5f, 1.5f, -1.5f, 1.5f, 1.5f};
            for (int i = 0; i < 6; i++) { t[i] = v[0]; t[i].x = cx + px[i]; t[i].y = cy + py[i]; t[i].z = zq; }
            flush_draws(); ID3D11DeviceContext_Begin(ctx, (ID3D11Asynchronous *)flq[f][k]);
            r_draw_inner(&q, 4, t, 6, NULL, 0); flush_draws();
            ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)flq[f][k]); flq_used[f][k] = 1;
        }
    }
    float tgt = fl_vis[k] ? 1.f : 0.f; fl_fade[k] += (tgt - fl_fade[k]) * 0.25f; if (fabsf(fl_fade[k] - tgt) < 0.02f) fl_fade[k] = tgt;
    { static int n; if (n < 12 && on_screen && !fl_vis[k]) { n++; rlog("flare %d hidden by the scene (centre %.0f,%.0f z %.4f)", k, cx, cy, zmin); } }
    if (fl_fade[k] <= 0.f) return 1;   /* fully hidden: skip */
    if (fl_fade[k] >= 1.f) return 0;   /* fully visible: normal draw */
    RVert w[64]; for (int i = 0; i < nv; i++) { w[i] = v[i]; uint32_t c = v[i].diffuse; float a = fl_fade[k];
        uint32_t r = (uint32_t)(((c >> 16) & 255) * a), g = (uint32_t)(((c >> 8) & 255) * a), b = (uint32_t)((c & 255) * a); w[i].diffuse = (c & 0xff000000u) | (r << 16) | (g << 8) | b; }
    r_draw_inner(s, prim, w, nv, idx, ni); return 1;
}
/* c417: layering of overlay passes (damage textures, ground light maps / decals). They are drawn coplanar with the
   surface below - damage / decal triangles from separately computed vertices, ground light maps on the triangles of one
   terrain tile, which do not match the neighbouring tile's level of detail - so with depth test LESSEQUAL they lost
   against the surface in patches ("glittering" damage, light maps half hidden under the next tile). The c391 depth bias
   (a few depth units, only for passes without z write) was far too small for the tile mismatch.
   Now every overlay pass is pulled toward the camera by a fraction of its own view distance (z only: x/y/rhw and so the
   picture and texturing stay the same), more for each further layer drawn on the same geometry in the frame:
   - overlay = pre-transformed, depth test LESSEQUAL, alpha blending on, and either no z write (decal / light pass) or
     clamped texture addressing (light map / damage texture with z write); repeated identical geometry adds a layer;
   - pull per layer MW4X64_DECALPULL percent of the distance (default 0.5; 0 = off), at most 4 layers.
   z = a - b*rhw for D3D projections; b is measured from the frame's own pre-transformed draws (z/rhw slope). */
static float lay_b = 1.0f; static int lay_b_ok;
static uint32_t lay_tag[4096], lay_hash[4096], lay_cnt[4096];
static float decal_pull(void) { static float v = -1; if (v < 0) { const char *e = getenv("MW4X64_DECALPULL"); v = e ? (float)atof(e) / 100.0f : 0.005f; if (v < 0) v = 0; if (v > 0.1f) v = 0.1f;
    rlog("overlay layering: pull %.2f %% of the view distance per layer (MW4X64_DECALPULL=0 off)", v * 100); } return v; }
static int layer_draw(const RState *s, int prim, const RVert *v, int nv, const uint16_t *idx, int ni) {
    if (!s->rhw || !s->rs[7] || !cur_dsv || cur_rtv != bb_rtv || nv < 3 || nv > 65536) return 0;   /* screen scene only (shadow / texture targets have other projections) */
    /* projection slope b from this draw (needs a usable spread of rhw) */
    { int imn = 0, imx = 0; for (int i = 1; i < nv; i++) { if (v[i].w < v[imn].w) imn = i; if (v[i].w > v[imx].w) imx = i; }
      float dr = v[imx].w - v[imn].w; if (dr > 0.2f * v[imx].w && dr > 1e-5f) { float b = (v[imn].z - v[imx].z) / dr; if (b > 1e-3f && b < 1e4f && isfinite(b)) { lay_b = b; lay_b_ok = 1; } } }
    float k = decal_pull(); if (k <= 0) return 0;
    int blend = s->rs[27] != 0, overlay = blend && s->rs[23] == 4 && (!s->rs[14] || (s->tss[0][13] == 3 && s->tss[0][14] == 3));
    /* identical geometry drawn again this frame = one more layer */
    /* key: vertex count + screen bounding box (1 px) + depth range (1/4096): the game recomputes overlay vertices
       separately, so exact positions can differ in the last bits */
    float bx0 = v[0].x, bx1 = v[0].x, by0 = v[0].y, by1 = v[0].y, bz0 = v[0].z, bz1 = v[0].z;
    for (int i = 1; i < nv; i++) { if (v[i].x < bx0) bx0 = v[i].x; if (v[i].x > bx1) bx1 = v[i].x; if (v[i].y < by0) by0 = v[i].y; if (v[i].y > by1) by1 = v[i].y; if (v[i].z < bz0) bz0 = v[i].z; if (v[i].z > bz1) bz1 = v[i].z; }
    uint32_t h = 2166136261u ^ (uint32_t)nv; int32_t q[6] = {(int32_t)lrintf(bx0), (int32_t)lrintf(bx1), (int32_t)lrintf(by0), (int32_t)lrintf(by1), (int32_t)lrintf(bz0 * 4096), (int32_t)lrintf(bz1 * 4096)};
    for (int c = 0; c < 6; c++) { h ^= (uint32_t)q[c]; h *= 16777619u; }
    uint32_t slot = h & 4095u, tag = (uint32_t)rframe + 1u; int prev = 0;
    if (lay_tag[slot] == tag && lay_hash[slot] == h) prev = (int)lay_cnt[slot]; else { lay_tag[slot] = tag; lay_hash[slot] = h; lay_cnt[slot] = 0; }
    lay_cnt[slot]++;
    /* c430: only passes drawn again on geometry already drawn this frame are layers (ground light maps on their terrain
       tile, damage textures on the mech). Single effect sprites (gauss star, rings, sparks) are no longer touched (user:
       c417 broke them; c428's additive rule was the wrong split). MW4X64_DECALMODE=1 = c417 rule (every overlay pass). */
    static int dmode = -1; if (dmode < 0) { const char *e = getenv("MW4X64_DECALMODE"); dmode = e && *e == '1'; }
    int layer = dmode ? (overlay ? 1 + prev : (blend && prev ? prev : 0)) : (blend && prev ? prev : 0); if (layer > 4) layer = 4;
    if (!layer || !lay_b_ok) return 0;
    static RVert *w; static int wcap; if (nv > wcap) { wcap = nv * 2; w = realloc(w, sizeof(RVert) * wcap); if (!w) { wcap = 0; return 0; } }
    float kk = k * layer, f = lay_b * kk / (1.0f - kk);
    for (int i = 0; i < nv; i++) { w[i] = v[i]; float z = v[i].z - f * v[i].w; w[i].z = z > 0 ? z : 0; }
    { static int n; if (n < 6) { n++; rlog("overlay layer %d: %d verts, z pulled by %.2f %% of the distance (projection b %.3f)", layer, nv, kk * 100, lay_b); } }
    r_draw_inner(s, prim, w, nv, idx, ni); return 1;
}
/* c522: the night search light cone of a mech was drawn up to 5 times with exactly the same vertices in one frame
   (frame_4: additive ONE/ONE, white, 128x128 texture, the same quads / cone 3-5x) - stacked to solid white planes sticking out
   of the mech. An exact repeat (same vertices, indices, texture, blend, viewport) of an all-white additive draw within one
   frame is skipped. Coloured additive draws (laser / effect segments) are not touched. MW4X64_ADDDEDUPE=0 = off. */
/* c550: the table was 4096 slots with unbounded linear probing and a byte-wise FNV hash. ruin01 (snow) has ~5150 white
   additive draws per frame (frame_2): past 4096 the table was full and every further draw scanned all 4096 slots
   (~4 million probes a frame), plus ~130 dependent multiplies per 3-vertex draw for the hash. Now 32768 slots
   (load <= ~16 %), at most 64 probes (a miss just draws it, like before c522), and a 64-bit word hash (8 bytes per
   step, murmur-style mix + final avalanche). Same keys: vertices, indices, texture, blend pair, viewport, counts. */
#define AD_SLOTS 32768u
static inline uint64_t ad_rotl(uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }
static inline uint64_t ad_step(uint64_t h, uint64_t w) { w *= 0x87c37b91114253d5ull; w = ad_rotl(w, 31); w *= 0x4cf5ad432745937full; h ^= w; h = ad_rotl(h, 27); return h * 5 + 0x52dce729ull; }
static uint64_t ad_bytes(uint64_t h, const void *p, size_t n) {
    const unsigned char *b = (const unsigned char *)p; uint64_t w;
    while (n >= 8) { memcpy(&w, b, 8); h = ad_step(h, w); b += 8; n -= 8; }
    if (n) { w = 0; memcpy(&w, b, n); h = ad_step(h, w ^ ((uint64_t)n << 56)); }
    return h; }
static int add_dedupe(const RState *s, const RVert *v, int nv, const uint16_t *idx, int ni) {
    static int on = -1; static uint64_t tab[AD_SLOTS]; static uint64_t tfr[AD_SLOTS]; static uint32_t nskip, nlog; static uint64_t lastlog;
    if (on < 0) { const char *e = getenv("MW4X64_ADDDEDUPE"); on = !(e && *e == '0'); rlog("additive repeat filter %s (c522, MW4X64_ADDDEDUPE=0 = off)", on ? "on" : "off"); }
    if (!on || !s->rs[27] || s->rs[20] != 2 || !s->tex[0] || s->rs[14] || nv > 4096) return 0;
    for (int i = 0; i < nv; i++) if (v[i].diffuse != 0xffffffffu) return 0;
    uint64_t h = 0x9e3779b97f4a7c15ull;
    h = ad_bytes(h, v, (size_t)nv * sizeof *v); if (idx) h = ad_bytes(h, idx, (size_t)ni * 2);
    h = ad_bytes(h, &s->tex[0], 4); h = ad_bytes(h, &s->rs[19], 8); h = ad_bytes(h, &s->vp_x, 16); h = ad_bytes(h, &nv, 4); h = ad_bytes(h, &ni, 4);
    h ^= h >> 33; h *= 0xff51afd7ed558ccdull; h ^= h >> 33; h *= 0xc4ceb9fe1a85ec53ull; h ^= h >> 33;   /* fmix64 */
    if (!h) h = 1;
    for (uint32_t k = 0; k < 64; k++) { uint32_t j = (uint32_t)(h + k) & (AD_SLOTS - 1);
        if (tfr[j] != rframe) { tfr[j] = rframe; tab[j] = h; return 0; }
        if (tab[j] == h) { nskip++; if (rframe - lastlog > 600 && nlog < 20) { lastlog = rframe; nlog++; rlog("[c522] %u repeated white additive draws skipped so far", nskip); } return 1; } }
    return 0; }
/* c527: light pools under water. The game draws the ground light of a searchlight / weapon / explosion light as an
   additive (ONE/ONE) pass over the terrain right after the terrain, depth tested, no depth write. The water comes
   later in the sorted transparent list (64x64 animated texture, alpha blended, no depth write) and covered those pools,
   so lights never showed in swamps / rivers. On maps with water those additive pools are now held back and drawn after
   the transparent list (before the first always-on-top draw: HUD / flares, or at a target change / present). The depth
   test still hides them behind solid objects. MW4X64_LIGHTOVERWATER=0 = old order. */
static uint64_t lw_water_frame; static int lw_n, lw_cap, lw_vn, lw_vcap, lw_in, lw_icap, lw_flushing;
static struct lw_draw { RState s; int prim, nv, ni, v0, i0; } *lw_q; static RVert *lw_v; static uint16_t *lw_i;
static int lw_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("MW4X64_LIGHTOVERWATER"); v = !(e && *e == '0'); } return v; }
static void r_draw_inner(const RState *s, int prim, const RVert *v, int nv, const uint16_t *idx, int ni);
static void lw_flush(void) {
    if (!lw_n || lw_flushing) return; lw_flushing = 1;
    for (int k = 0; k < lw_n; k++) { struct lw_draw *d = &lw_q[k]; r_draw_inner(&d->s, d->prim, lw_v + d->v0, d->nv, d->ni ? lw_i + d->i0 : NULL, d->ni); }
    { static int nl; if (nl < 5) { nl++; fprintf(stderr, "[dx11] %d ground light pass(es) drawn after the water (c527)\n", lw_n); } }
    lw_n = lw_vn = lw_in = 0; lw_flushing = 0;
}
static int lw_take(const RState *s, int prim, const RVert *v, int nv, const uint16_t *idx, int ni) {
    if (lw_flushing || !lw_on()) return 0;
    const uint32_t *rs = s->rs;
    if (!rs[7] || rs[23] == 8) { lw_flush(); return 0; }   /* always-on-top draw (HUD, flares) or no depth test: the scene is over */
    if (prim == 4 && nv == 3 && !idx && rs[27] && rs[19] == 5 && rs[20] == 6 && !rs[14] && s->tex[0] && s->tex[0] < NTEX && texs[s->tex[0]].w == 64 && texs[s->tex[0]].h == 64) lw_water_frame = rframe + 1;   /* water triangle */
    if (!(rs[27] && rs[19] == 2 && rs[20] == 2 && !rs[14] && rs[23] == 4 && prim >= 4)) return 0;
    if (!lw_water_frame || rframe > lw_water_frame + 120) return 0;   /* only on maps that showed water recently */
    if (lw_n == lw_cap) { lw_cap = lw_cap ? lw_cap * 2 : 64; lw_q = realloc(lw_q, sizeof *lw_q * lw_cap); }
    if (lw_vn + nv > lw_vcap) { lw_vcap = (lw_vn + nv) * 2; lw_v = realloc(lw_v, sizeof *lw_v * lw_vcap); }
    if (idx && lw_in + ni > lw_icap) { lw_icap = (lw_in + ni) * 2; lw_i = realloc(lw_i, sizeof *lw_i * lw_icap); }
    struct lw_draw *d = &lw_q[lw_n++]; d->s = *s; d->prim = prim; d->nv = nv; d->ni = idx ? ni : 0; d->v0 = lw_vn; d->i0 = lw_in;
    memcpy(lw_v + lw_vn, v, sizeof *v * nv); lw_vn += nv;
    if (idx) { memcpy(lw_i + lw_in, idx, sizeof *idx * ni); lw_in += ni; }
    return 1;
}
void r_draw(const RState *s, int prim, const RVert *v, int nv, const uint16_t *idx, int ni) {
    if (!active || nv <= 0) return;
    if (add_dedupe(s, v, nv, idx, ni)) return;
    if (lw_take(s, prim, v, nv, idx, ni)) return;   /* c527 */
    if (s->rhw && s->rs[27] && s->rs[19] == 2 && s->rs[20] == 2 && s->rs[7] && !s->rs[14] && s->rs[23] == 8 && s->tex[0] && flare_draw(s, prim, v, nv, idx, ni)) return;
    if (layer_draw(s, prim, v, nv, idx, ni)) return;
    r_draw_inner(s, prim, v, nv, idx, ni);
}
static void r_draw_inner(const RState *s, int prim, const RVert *v, int nv, const uint16_t *idx, int ni) {
    if (!active || nv <= 0) return;
    static uint16_t *fan; static int fan_cap;
    D3D11_PRIMITIVE_TOPOLOGY topo;
    switch (prim) {
    case 1: topo = D3D11_PRIMITIVE_TOPOLOGY_POINTLIST; break;
    case 2: topo = D3D11_PRIMITIVE_TOPOLOGY_LINELIST; break;
    case 3: topo = D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP; break;
    case 5: topo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP; break;
    case 6: {   /* fan -> list */
        int n = idx ? ni : nv; if (n < 3) return; int need = (n - 2) * 3;
        if (need > fan_cap) { fan_cap = need * 2; fan = realloc(fan, fan_cap * 2); }
        for (int k = 0; k < n - 2; k++) { fan[3 * k] = idx ? idx[0] : 0; fan[3 * k + 1] = idx ? idx[k + 1] : k + 1; fan[3 * k + 2] = idx ? idx[k + 2] : k + 2; }
        idx = fan; ni = need; topo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST; break; }
    default: topo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST; break;
    }
    if (batch_draw(s, (int)topo, v, nv, idx, ni)) return;
    flush_draws();
    bind_main(s);
    if ((int)topo != l_topo) { ID3D11DeviceContext_IASetPrimitiveTopology(ctx, topo); l_topo = (int)topo; }
    int vb = put_verts(v, nv); if (vb < 0) return;
    if (idx) { int ib = put_idx(idx, ni); if (ib < 0) return; ID3D11DeviceContext_DrawIndexed(ctx, ni, ib, vb); }
    else ID3D11DeviceContext_Draw(ctx, nv, vb);
}
void r_blit(uint32_t id, int tw, int th, const int32_t *src, const int32_t *dst, int use_ckey) { flush_draws();
    if (!active || !id || id >= NTEX || !texs[id].srv) return;
    bind_gen++;
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)cb_blit, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    float *c = (float *)m.pData;
    put4(c, src[0] / (float)tw, src[1] / (float)th, src[2] / (float)tw, src[3] / (float)th);
    put4(c + 4, (float)dst[0], (float)dst[1], (float)dst[2], (float)dst[3]);
    put4(c + 8, (float)cur_w, (float)cur_h, use_ckey ? 1.f : 0.f, 0);
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)cb_blit, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(ctx, 2, 1, &cb_blit); ID3D11DeviceContext_PSSetConstantBuffers(ctx, 2, 1, &cb_blit);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &texs[id].srv);
    ID3D11SamplerState *smp = get_sampler(3, 3, 0); ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &smp);
    float bf[4] = {0}; ID3D11DeviceContext_OMSetBlendState(ctx, get_blend(0, 2, 1), bf, 0xffffffffu);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, get_depth(0, 0, 8), 0);
    ID3D11DeviceContext_RSSetState(ctx, get_raster(1, 0, 0));
    int screen = gbb.rtv && cur_rtv == gbb.rtv;
    D3D11_VIEWPORT vp = {0, 0, (float)(screen ? gbb.w : cur_w), (float)(screen ? gbb.h : cur_h), 0, 1}; ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &cur_rtv, NULL);
    ID3D11DeviceContext_IASetInputLayout(ctx, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ID3D11DeviceContext_VSSetShader(ctx, vs_blit, NULL, 0); ID3D11DeviceContext_PSSetShader(ctx, ps_blit, NULL, 0);
    ID3D11DeviceContext_Draw(ctx, 4, 0);
}
/* screenshot of the back buffer to <exe folder>\..\shot_<frame>.bmp, for checking the picture from the log side */
static void save_shot(int frame) { flush_draws();
    ID3D11Texture2D *bb = NULL; if (FAILED(IDXGISwapChain_GetBuffer(swap, 0, &IID_ID3D11Texture2D, (void **)&bb))) return;
    D3D11_TEXTURE2D_DESC d; ID3D11Texture2D_GetDesc(bb, &d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    ID3D11Texture2D *st = NULL;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &d, NULL, &st))) {
        ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)bb);
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
            char path[MAX_PATH]; GetModuleFileNameA(NULL, path, MAX_PATH); char *s = strrchr(path, '\\'); if (s) *s = 0; if (!host_portable_launch) { s = strrchr(path, '\\'); if (s) *s = 0; }
            char fn[MAX_PATH + 32]; snprintf(fn, sizeof fn, "%s\\shot_%d.bmp", path, frame);
            FILE *f = fopen(fn, "wb");
            if (f) {
                int w = d.Width, h = d.Height; uint32_t sz = 54 + w * h * 4;
                uint8_t hd[54] = {'B', 'M'}; memcpy(hd + 2, &sz, 4); uint32_t v = 54; memcpy(hd + 10, &v, 4); v = 40; memcpy(hd + 14, &v, 4);
                memcpy(hd + 18, &w, 4); int nh = -h; memcpy(hd + 22, &nh, 4); hd[26] = 1; hd[28] = 32; fwrite(hd, 1, 54, f);
                uint8_t *row = malloc(w * 4);
                for (int y = 0; y < h; y++) { const uint8_t *p = (const uint8_t *)m.pData + (size_t)y * m.RowPitch;
                    for (int x = 0; x < w; x++) { row[4 * x] = p[4 * x + 2]; row[4 * x + 1] = p[4 * x + 1]; row[4 * x + 2] = p[4 * x]; row[4 * x + 3] = 255; }
                    fwrite(row, 1, w * 4, f); }
                free(row); fclose(f); rlog("screenshot %s", fn);
            }
            ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
        }
        ID3D11Texture2D_Release(st);
    }
    ID3D11Texture2D_Release(bb);
}
/* c535: the game's Options resolution (its main window size, set at start and when the player picks another one). In a
   window the window's picture area takes that size (scaled down, aspect kept, when it does not fit the monitor); full
   screen keeps the whole monitor and scales the picture. The first call (start) leaves the window as c408 placed it.
   MW4X64_FOLLOWRES=0 = old behaviour (window never follows). */
void r_game_mode(int w, int h) {
    static int calls, lw, lh; calls++;
    rlog("game resolution %dx%d (Options) - %s", w, h, borderless ? "full screen: picture scaled to the monitor" : "window");
    if (!active || w < 320 || h < 200) return;
    { const char *e = getenv("MW4X64_FOLLOWRES"); if (e && *e == '0') return; }
    if (calls > 1 && !borderless && (w != lw || h != lh)) fit_window(w, h);   /* c546: menu_w guard dropped (the menu backing no longer sizes the window) */
    lw = w; lh = h;
}
/* the game changed its screen resolution: resize the swap chain (and the window, within the monitor) */
static void save_shot(int frame); static int menu_target(int *w, int *h);
int r_capture_requested(void) { int r = capture_req; capture_req = 0; return r; }
void r_shot(int tag) { if (active) save_shot(tag); }
void r_resize(int w, int h) { flush_draws();
    if (!active || w < 320 || h < 200 || (w == win_w && h == win_h)) return;
    { const char *e = getenv("MW4X64_NORESIZE"); if (e && *e == '1') { rlog("resize to %dx%d skipped (MW4X64_NORESIZE)", w, h); return; } }
    int shell = w == 800 && h == 600 && menu_w && menu_h;
    if (shell) { int tw, th; if (menu_target(&tw, &th)) { menu_w = tw; menu_h = th; } }   /* c546 */
    if (shell && !make_gbb(menu_w, menu_h)) {
        menu_w = menu_h = 0;
        shell = 0;
    }
    if (!shell && !make_gbb(w, h)) return;
    win_w = w; win_h = h; cur_rtv = bb_rtv; cur_dsv = bb_dsv; cur_w = w; cur_h = h;
    if (bb_dsv) ID3D11DeviceContext_ClearDepthStencilView(ctx, bb_dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
    rlog("game screen %dx%d", w, h);
}
static int focus_tries;
static void keep_focus_at_start(void) {   /* the first seconds: pull the window to the front until it has had focus once */
    static int had; if (had || focus_tries > 40) return;
    if (GetForegroundWindow() == hwnd) { had = 1; return; }
    static int tick; if (++tick % 15) return;
    focus_tries++;
    take_focus();
    if (GetForegroundWindow() == hwnd) { had = 1; clip_to_client(1); rlog("window focused (attempt %d)", focus_tries); }
}
static double acc_wait_ms;
double r_now_ms(void) { static LARGE_INTEGER f; LARGE_INTEGER n; if (!f.QuadPart) QueryPerformanceFrequency(&f); QueryPerformanceCounter(&n); return (double)n.QuadPart * 1000.0 / (double)f.QuadPart; }
double r_take_wait_ms(void) { double w = acc_wait_ms; acc_wait_ms = 0; return w; }
/* c420: flat colored rectangle for host-drawn HUD parts (target-speed box), HUD coordinates 800x600 scaled to the
   game's screen like the game's own HUD; drawn in order with the game's HUD draws (no depth, alpha blended). */
void r_hud_rect(float x0, float y0, float x1, float y1, uint32_t argb) {
    if (!active || cur_rtv != bb_rtv || cur_w <= 0 || cur_h <= 0) return;
    static RState hs; static int init;
    if (!init) { init = 1; memset(&hs, 0, sizeof hs); hs.rhw = 1; hs.has_diffuse = 1; hs.ntex = 1;
        hs.rs[7] = 0; hs.rs[14] = 0; hs.rs[23] = 8; hs.rs[27] = 1; hs.rs[19] = 5; hs.rs[20] = 6; hs.rs[22] = 1; hs.rs[9] = 2;
        hs.tss[0][1] = 2; hs.tss[0][2] = 0; hs.tss[0][3] = 0; hs.tss[0][4] = 2; hs.tss[0][5] = 0; hs.tss[0][6] = 0; hs.tss[0][13] = 3; hs.tss[0][14] = 3;
        hs.tss[1][1] = 1; hs.tss[1][4] = 1; hs.tss[1][13] = 3; hs.tss[1][14] = 3; }
    float sx = (float)cur_w / 800.0f, sy = (float)cur_h / 600.0f;
    float a = x0 * sx, b = y0 * sy, c = x1 * sx, d = y1 * sy; if (c - a < 1.0f) c = a + 1.0f; if (d - b < 1.0f) d = b + 1.0f;
    RVert v[6]; memset(v, 0, sizeof v);
    const float px[6] = {0, 1, 0, 1, 1, 0}, py[6] = {0, 0, 1, 0, 1, 1};
    for (int i = 0; i < 6; i++) { v[i].x = px[i] ? c : a; v[i].y = py[i] ? d : b; v[i].z = 0; v[i].w = 1; v[i].diffuse = argb; v[i].specular = 0; }
    r_draw_inner(&hs, 4, v, 6, NULL, 0);
}
/* The shell authors its UI in 800x600 even when Options saves a larger mode.
   Keep those coordinates and rasterize directly into a backing surface at the selected size. */
extern const char *host_path(const char *guest_path);
/* c546/c547: the menus are drawn at the Options resolution: the game's ScreenWidth / ScreenHeight globals 0x78a2fc /
   0x78a300 (set at start from optionsx.ini and by the Options apply - the mod's 16-mode res_apply; the mission start
   passes them to gos_SetScreenMode), handed over by render_glue at every present (r_set_options_res).
   The menu picture is placed in that screen by the menu stretch mode (1 = all of it, 2 = the largest 4:3 part,
   0 = 800x600 at 1:1) and the backing has exactly that size, so a 4:3 menu is never squeezed into a 16:9 / 16:10
   surface (c546's reason). Full screen: that picture is then scaled to the monitor; in a window the window takes the
   new resolution when it changes (as c535 for the game's own mode change). Without a valid size the swap chain
   size is used. MW4X64_MENUNATIVE=0 = no backing (800x600). */
static int opt_w, opt_h, opt_new, opt_seen;
void r_set_options_res(int w, int h) {   /* c547: called every present with the game's ScreenWidth / ScreenHeight globals */
    if (w < 640 || w > 7680 || h < 480 || h > 4320 || (w == opt_w && h == opt_h)) return;
    opt_w = w; opt_h = h; opt_new = 1;
}
static int menu_target(int *w, int *h) {
    static int on = -1; if (on < 0) { const char *e = getenv("MW4X64_MENUNATIVE"); on = !(e && *e == '0'); }
    if (!on) return 0;
    int vw = opt_w, vh = opt_h; if (vw <= 0 || vh <= 0) { vw = sw_w; vh = sw_h; }
    if (vw <= 0 || vh <= 0) return 0;
    int tw, th;
    if (scale_mode == 1) { tw = vw; th = vh; }
    else if (scale_mode == 0 && 800 <= vw && 600 <= vh) { tw = 800; th = 600; }
    else if ((long long)vw * 600 <= (long long)vh * 800) { tw = vw; th = (int)((long long)vw * 600 / 800); }
    else { th = vh; tw = (int)((long long)vh * 800 / 600); }
    if (tw < 800 || th < 600) { tw = 800; th = 600; }
    if (tw > 7680) tw = 7680; if (th > 4320) th = 4320;
    *w = tw; *h = th; return 1;
}
static void sync_menu_resolution(void) {
    if (win_w != 800 || win_h != 600 || cur_rtv != bb_rtv) return;
    static ULONGLONG next_check;
    ULONGLONG now = GetTickCount64();
    if (now < next_check) return;
    next_check = now + 500;
    const char *follow = getenv("MW4X64_FOLLOWRES");
    const char *resize = getenv("MW4X64_NORESIZE");
    if ((follow && *follow == '0') || (resize && *resize == '1')) return;
    if (opt_new) { opt_new = 0;
        rlog("Options resolution %dx%d%s", opt_w, opt_h, !opt_seen ? "" : (borderless ? " (full screen: picture scaled to the monitor)" : " (window resized)"));
        if (opt_seen && !borderless) fit_window(opt_w, opt_h);
        opt_seen = 1; }
    int w, h; if (!menu_target(&w, &h)) return;
    if ((w == menu_w && h == menu_h) || (!menu_w && w == 800 && h == 600 && gbb.w == 800 && gbb.h == 600)) return;
    if (!make_gbb(w, h)) {
        next_check = now + 5000;
        return;
    }
    cur_rtv = bb_rtv;
    cur_dsv = bb_dsv;
    menu_w = w;
    menu_h = h;
    rlog("menu backing %dx%d (logical %dx%d, Options %dx%d, window picture %dx%d, mode %d)", menu_w, menu_h, win_w, win_h, opt_w, opt_h, sw_w, sw_h, scale_mode);
}
/* c585: FPS counter (Options > Video "Show FPS", applies at once): frames shown per second, measured over 0.5 s, as
   7-segment digits in a small box at the top right (HUD coordinates), and a bar under it (full = 500 fps, the mission
   limit; green >= 60, yellow >= 30, red below). Drawn with r_hud_rect just before the frame is presented. */
static void hud7(float x, float y, float w, float h, float t, int d, uint32_t col) {
    static const unsigned char seg[10] = { 0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f };
    int m = seg[d % 10]; float hm = y + h / 2;
    if (m & 0x01) r_hud_rect(x, y, x + w, y + t, col);
    if (m & 0x02) r_hud_rect(x + w - t, y, x + w, hm, col);
    if (m & 0x04) r_hud_rect(x + w - t, hm, x + w, y + h, col);
    if (m & 0x08) r_hud_rect(x, y + h - t, x + w, y + h, col);
    if (m & 0x10) r_hud_rect(x, hm, x + t, y + h, col);
    if (m & 0x20) r_hud_rect(x, y, x + t, hm, col);
    if (m & 0x40) r_hud_rect(x, hm - t / 2, x + w, hm + t / 2, col);
}
static void r_fps_draw(void) {
    extern int host_show_fps(void);
    static double t0; static int nf; static int shown = -1;
    double now = r_now_ms(); if (t0 <= 0) t0 = now;
    nf++; if (now - t0 >= 500.0) { shown = (int)(nf * 1000.0 / (now - t0) + 0.5); nf = 0; t0 = now; }
    if (!host_show_fps() || shown < 0 || !active || cur_rtv != bb_rtv) return;
    int v = shown > 9999 ? 9999 : shown, dg[4], n = 0; do { dg[n++] = v % 10; v /= 10; } while (v && n < 4);
    float w = 6.0f, h = 11.0f, t = 1.4f, gap = 2.5f, x1 = 796.0f, y0 = 4.0f, x0 = x1 - 8.0f - 4 * (w + gap);
    uint32_t col = shown >= 60 ? 0xf060f060u : shown >= 30 ? 0xf0f0d040u : 0xf0f05040u;
    r_hud_rect(x0, y0, x1, y0 + h + 10.0f, 0x90000000u);
    float x = x1 - 4.0f - w; for (int i = 0; i < n; i++) { hud7(x, y0 + 3.0f, w, h, t, dg[i], col); x -= w + gap; }
    float fr = shown / 500.0f; if (fr > 1) fr = 1;
    r_hud_rect(x0 + 2.0f, y0 + h + 6.0f, x1 - 2.0f, y0 + h + 8.0f, 0x60404040u);
    if (fr > 0) r_hud_rect(x0 + 2.0f, y0 + h + 6.0f, x0 + 2.0f + fr * (x1 - x0 - 4.0f), y0 + h + 8.0f, col);
}
void r_present(void) { r_fps_draw();
    lw_flush(); flush_draws(); fl_idx = 0;   /* c412; c527; c585 FPS counter */
    { static unsigned pf; static uint64_t sr, sg; sr += st_rec_draws; sg += st_gpu_draws; st_rec_draws = st_gpu_draws = 0;   /* c545 */
      if (++pf == 600) { rlog("[merge] last 600 frames: %.0f recorded draws, %.0f GPU draws per frame", sr / 600.0, sg / 600.0); pf = 0; sr = sg = 0; } }
    if (!active) return;
    double t_in = r_now_ms();
    keep_focus_at_start();
    static int presents; presents++;
    if ((!host_portable_launch && presents == 300) || (getenv("MW4X64_SHOTS") && presents % 600 == 0)) save_shot(presents);
    lag_unmap(); rframe++; bind_gen++;
    if (bb_rtv == gbb.rtv && gbb.srv) {   /* c374: game screen -> window with the scaling mode */
        swap_sync();
        int gw = gbb.w, gh = gbb.h;
        if (scale_mode == 1) { dst_x = 0; dst_y = 0; dst_w = sw_w; dst_h = sw_h; }
        else if (scale_mode == 0 && gw <= sw_w && gh <= sw_h) { dst_w = gw; dst_h = gh; dst_x = (sw_w - gw) / 2; dst_y = (sw_h - gh) / 2; }
        else { if ((long long)sw_w * win_h <= (long long)sw_h * win_w) { dst_w = sw_w; dst_h = (int)((long long)sw_w * win_h / win_w); } else { dst_h = sw_h; dst_w = (int)((long long)sw_h * win_w / win_h); }
               dst_x = (sw_w - dst_w) / 2; dst_y = (sw_h - dst_h) / 2; }
        float black[4] = {0, 0, 0, 1}; ID3D11DeviceContext_ClearRenderTargetView(ctx, sw_rtv, black);
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)cb_blit, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            float *c = (float *)m.pData; put4(c, 0, 0, 1, 1); put4(c + 4, (float)dst_x, (float)dst_y, (float)(dst_x + dst_w), (float)(dst_y + dst_h));
            put4(c + 8, (float)sw_w, (float)sw_h, 0, 0); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)cb_blit, 0);
            ID3D11DeviceContext_VSSetConstantBuffers(ctx, 2, 1, &cb_blit); ID3D11DeviceContext_PSSetConstantBuffers(ctx, 2, 1, &cb_blit);
            ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &sw_rtv, NULL);
            ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &gbb.srv);
            ID3D11SamplerState *smp = get_sampler(3, 3, (dst_w == gw && dst_h == gh) ? 0 : 1); ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &smp);
            float bf[4] = {0}; ID3D11DeviceContext_OMSetBlendState(ctx, get_blend(0, 2, 1), bf, 0xffffffffu);
            ID3D11DeviceContext_OMSetDepthStencilState(ctx, get_depth(0, 0, 8), 0); ID3D11DeviceContext_RSSetState(ctx, get_raster(1, 0, 0));
            D3D11_VIEWPORT vp = {0, 0, (float)sw_w, (float)sw_h, 0, 1}; ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
            ID3D11DeviceContext_IASetInputLayout(ctx, NULL); ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
            ID3D11DeviceContext_VSSetShader(ctx, vs_blit, NULL, 0); ID3D11DeviceContext_PSSetShader(ctx, ps_blit, NULL, 0);
            ID3D11DeviceContext_Draw(ctx, 4, 0);
            ID3D11ShaderResourceView *none = NULL; ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &none);
        }
    }
    {   /* c372: no v-sync (user request); the frame cap (MW4X64_FPS) still paces the game */
        HRESULT ph = IDXGISwapChain_Present(swap, 0, sw_tear ? 0x200u : 0);   /* DXGI_PRESENT_ALLOW_TEARING */
        if (FAILED(ph) && sw_tear) { sw_tear = 0; IDXGISwapChain_Present(swap, 0, 0); }
    }
    {   /* frame cap (MW4X64_FPS, default off since c379): MW4's weapon bursts, physics and collision may misbehave at high frame rates */
        static LARGE_INTEGER f, last; static double cap = -1;
        if (cap < 0) { const char *e = getenv("MW4X64_FPS"); cap = e ? atof(e) : (host_portable_launch ? 0.0 : 60.0);   /* c380: 60 again by default (the mod's laser beams/weapon timing were tuned at 60 fps); MW4X64_FPS=0 = no cap */ QueryPerformanceFrequency(&f); QueryPerformanceCounter(&last); rlog("frame cap %.0f fps", cap);
            /* 1 ms timer resolution, otherwise Sleep(1) lasts ~15.6 ms and the cap drops frames */
            HMODULE wm = LoadLibraryA("winmm.dll"); typedef UINT (WINAPI *TBP)(UINT); TBP tbp = wm ? (TBP)(void *)GetProcAddress(wm, "timeBeginPeriod") : NULL; if (tbp) tbp(1); }
        /* c549: hard limits on top of MW4X64_FPS. Uncapped, the 800x600 menus ran at 1300-6300 fps and missions at 120+:
           the GPU / power supply switching load thousands of times a second is audible (coil whine; user: "sound in my
           power supply"). Menus and loading screens (800x600 shell) never above 120 fps (c551, user's compromise; was 60); missions never above
           MW4X64_FPSMAX (default 300, user's choice) even with MW4X64_FPS=0. */
        static double fmax = -1; if (fmax < 0) { const char *e = getenv("MW4X64_FPSMAX"); fmax = e ? atof(e) : 500.0;   /* c585: 500 (user: the final limit for an uncapped mission) */ if (fmax < 30) fmax = 30; rlog("frame rate limit: menus 120 fps, missions %.0f fps (MW4X64_FPSMAX)", fmax); }
        double eff = cap > 0 && cap < fmax ? cap : fmax;
        { extern int host_fps_limit(void); int ul = host_fps_limit();   /* c595: the MOD OPTIONS slider (applies at once); 0 = unlimited (fmax) */
          if (ul >= 0) eff = ul > 0 && ul < fmax ? (double)ul : fmax; }
        if (win_w == 800 && win_h == 600 && eff > 120) eff = 120;
        if (eff > 0) {
            double per = (double)f.QuadPart / eff; LARGE_INTEGER now; QueryPerformanceCounter(&now);
            double target = (double)last.QuadPart + per;
            while ((double)now.QuadPart < target) { double ms = (target - (double)now.QuadPart) * 1000.0 / (double)f.QuadPart; if (ms > 3) Sleep((DWORD)(ms - 2)); else YieldProcessor(); QueryPerformanceCounter(&now); }
            last.QuadPart = (double)now.QuadPart - target > per ? now.QuadPart : (LONGLONG)target;
        }
    }
    acc_wait_ms += r_now_ms() - t_in;
    r_pump();
    sync_menu_resolution();
    /* flip-model swap chains need the target rebound every frame */
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &bb_rtv, bb_dsv);
    if (bb_dsv) ID3D11DeviceContext_ClearDepthStencilView(ctx, bb_dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);   /* fresh depth every frame */
}
#endif

/* ---- real GDI for the game's font rendering ---- */
#define NGDC 64
static HDC gdc[NGDC]; static HBITMAP gbmp[NGDC]; static HGDIOBJ gold[NGDC]; static void *gbits[NGDC]; static int gdw[NGDC], gdh[NGDC];
static HFONT gfont[512]; static int gfont_stock[512];
static HDC gdi_dc(int k) {
    if (k > 0 && k < NGDC && gdc[k]) return gdc[k];
    if (!gdc[0]) gdc[0] = CreateCompatibleDC(NULL);
    return gdc[0];
}
int r_gdi_dc_begin(int w, int h, const uint32_t *px) {
    if (w <= 0 || h <= 0) return 0;
    int k; for (k = 1; k < NGDC && gdc[k]; k++) ; if (k == NGDC) return 0;
    HDC dc = CreateCompatibleDC(NULL); if (!dc) return 0;
    BITMAPINFO bi; memset(&bi, 0, sizeof bi); bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL; HBITMAP b = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!b || !bits) { if (b) DeleteObject(b); DeleteDC(dc); return 0; }
    gold[k] = SelectObject(dc, b); memcpy(bits, px, (size_t)w * h * 4);
    gdc[k] = dc; gbmp[k] = b; gbits[k] = bits; gdw[k] = w; gdh[k] = h;
    return k;
}
void r_gdi_dc_end(int k, uint32_t *px) {
    if (k <= 0 || k >= NGDC || !gdc[k]) return;
    GdiFlush(); if (px) memcpy(px, gbits[k], (size_t)gdw[k] * gdh[k] * 4);
    SelectObject(gdc[k], gold[k]); DeleteObject(gbmp[k]); DeleteDC(gdc[k]); gdc[k] = NULL;
}
static int font_slot(HFONT f, int stock) { for (int i = 1; i < 512; i++) if (!gfont[i]) { gfont[i] = f; gfont_stock[i] = stock; return i; } return 0; }
int r_gdi_font(const void *lf) { LOGFONTA l; memcpy(&l, lf, sizeof l); l.lfFaceName[LF_FACESIZE - 1] = 0;
    HFONT f = CreateFontIndirectA(&l); return f ? font_slot(f, 0) : 0; }
int r_gdi_stock_font(int n) { HFONT f = (HFONT)GetStockObject(n); if (!f) return 0;
    for (int i = 1; i < 512; i++) if (gfont[i] == f) return i; return font_slot(f, 1); }
void r_gdi_font_free(int id) { if (id > 0 && id < 512 && gfont[id]) { if (!gfont_stock[id]) DeleteObject(gfont[id]); gfont[id] = NULL; } }
void r_gdi_select_font(int dc, int id) { HDC d = gdi_dc(dc); if (d) SelectObject(d, (id > 0 && id < 512 && gfont[id]) ? (HGDIOBJ)gfont[id] : GetStockObject(SYSTEM_FONT)); }
void r_gdi_set(int dc, int what, uint32_t v) { HDC d = gdi_dc(dc); if (!d) return;
    if (what == 0) SetTextColor(d, v); else if (what == 1) SetBkColor(d, v); else SetBkMode(d, (int)v); }
int r_gdi_draw_text(int dc, const char *s, int n, int32_t *rc, unsigned fmt) { HDC d = gdi_dc(dc); if (!d) return 0;
    RECT r = {rc[0], rc[1], rc[2], rc[3]}; int h = DrawTextA(d, s, n, &r, fmt); rc[0] = r.left; rc[1] = r.top; rc[2] = r.right; rc[3] = r.bottom; return h; }
int r_gdi_abc(int dc, unsigned first, unsigned last, int32_t *abc) { HDC d = gdi_dc(dc); if (!d || last < first || last - first > 1024) return 0;
    ABC a[1025]; if (GetCharABCWidthsA(d, first, last, a)) { for (unsigned i = 0; i <= last - first; i++) { abc[3 * i] = a[i].abcA; abc[3 * i + 1] = (int32_t)a[i].abcB; abc[3 * i + 2] = a[i].abcC; } return 1; }
    INT w[1025]; if (GetCharWidth32A(d, first, last, w)) { for (unsigned i = 0; i <= last - first; i++) { abc[3 * i] = 0; abc[3 * i + 1] = w[i]; abc[3 * i + 2] = 0; } return 1; }
    return 0; }
int r_gdi_blt(int ddc, int x, int y, int w, int h, int sdc, int sx, int sy, int sw, int sh, uint32_t rop) {
    HDC d = gdi_dc(ddc), s = gdi_dc(sdc); if (!d || !s) return 0;
    if (sw == w && sh == h) return BitBlt(d, x, y, w, h, s, sx, sy, rop);
    return StretchBlt(d, x, y, w, h, s, sx, sy, sw, sh, rop); }

/* c429: sun shadow map (Core Critical style): one orthographic depth map from the sun, rendered at the end of each frame
   from that frame's casters (world-space triangles rebuilt by host/shadow.inc) and sampled by the next frame's receivers
   (bind_main slot t2 / s2). Two-sided casters, slope-scaled bias; border = lit. */
static ID3D11VertexShader *vs_shadow; static ID3D11InputLayout *sh_layout; static ID3D11Buffer *sh_vb, *sh_ib, *sh_cb; static int sh_vb_cap, sh_ib_cap, sh_sizes[2];
static ID3D11RasterizerState *sh_rs; static ID3D11DepthStencilState *sh_ds;
static int sh_init(int size, int cc) {
    if (sh_failed) return 0;
    if (!vs_shadow) {
        ID3DBlob *b = compile("vsshadow", "vs_5_0"); if (!b) { sh_failed = 1; rlog("sun shadow: shader compile failed"); return 0; }
        ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &vs_shadow);
        D3D11_INPUT_ELEMENT_DESC el[1] = { { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 } };
        ID3D11Device_CreateInputLayout(dev, el, 1, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), &sh_layout); ID3D10Blob_Release(b);
        D3D11_BUFFER_DESC bd = {0}; bd.Usage = D3D11_USAGE_DYNAMIC; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bd.ByteWidth = 64;
        ID3D11Device_CreateBuffer(dev, &bd, NULL, &sh_cb);
        D3D11_RASTERIZER_DESC rd = {0}; rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = FALSE;
        rd.DepthBias = 64; rd.SlopeScaledDepthBias = 2.0f; rd.DepthBiasClamp = 0.002f;
        ID3D11Device_CreateRasterizerState(dev, &rd, &sh_rs);
        D3D11_DEPTH_STENCIL_DESC dd = {0}; dd.DepthEnable = TRUE; dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL; dd.DepthFunc = D3D11_COMPARISON_LESS;
        ID3D11Device_CreateDepthStencilState(dev, &dd, &sh_ds);
        D3D11_SAMPLER_DESC sd = {0}; sd.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT; sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
        sd.BorderColor[0] = sd.BorderColor[1] = sd.BorderColor[2] = sd.BorderColor[3] = 1.0f; sd.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL; sd.MaxLOD = 0;
        ID3D11Device_CreateSamplerState(dev, &sd, &sh_smp);
        if (!vs_shadow || !sh_layout || !sh_cb || !sh_rs || !sh_ds || !sh_smp) { sh_failed = 1; rlog("sun shadow: resource creation failed"); return 0; }
    }
    if (sh_sizes[cc] != size) {
        if (sh_srvs[cc]) { ID3D11ShaderResourceView_Release(sh_srvs[cc]); sh_srvs[cc] = NULL; } if (sh_dsvs[cc]) { ID3D11DepthStencilView_Release(sh_dsvs[cc]); sh_dsvs[cc] = NULL; } if (sh_texs[cc]) { ID3D11Texture2D_Release(sh_texs[cc]); sh_texs[cc] = NULL; }
        D3D11_TEXTURE2D_DESC td = {0}; td.Width = td.Height = (UINT)size; td.MipLevels = td.ArraySize = 1; td.Format = DXGI_FORMAT_R32_TYPELESS; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(ID3D11Device_CreateTexture2D(dev, &td, NULL, &sh_texs[cc]))) { if (!cc) sh_failed = 1; rlog("sun shadow: %dx%d map %d failed", size, size, cc); return 0; }
        D3D11_DEPTH_STENCIL_VIEW_DESC dv = {0}; dv.Format = DXGI_FORMAT_D32_FLOAT; dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        D3D11_SHADER_RESOURCE_VIEW_DESC sv = {0}; sv.Format = DXGI_FORMAT_R32_FLOAT; sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sv.Texture2D.MipLevels = 1;
        ID3D11Device_CreateDepthStencilView(dev, (ID3D11Resource *)sh_texs[cc], &dv, &sh_dsvs[cc]); ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)sh_texs[cc], &sv, &sh_srvs[cc]);
        if (!sh_dsvs[cc] || !sh_srvs[cc]) { if (!cc) sh_failed = 1; rlog("sun shadow: map %d views failed", cc); return 0; }
        sh_sizes[cc] = size; rlog("sun shadow map %d (%s) %dx%d ready", cc, cc ? "far" : "near", size, size);
    }
    return 1;
}
static int sh_grow(ID3D11Buffer **b, int *cap, int need, UINT bind) {
    if (need <= *cap && *b) return 1;
    if (*b) { ID3D11Buffer_Release(*b); *b = NULL; }
    int nc = need + need / 2 + 4096; D3D11_BUFFER_DESC bd = {0}; bd.Usage = D3D11_USAGE_DYNAMIC; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE; bd.BindFlags = bind; bd.ByteWidth = (UINT)nc;
    if (FAILED(ID3D11Device_CreateBuffer(dev, &bd, NULL, b))) { *cap = 0; return 0; } *cap = nc; return 1;
}
void r_sun_shadow(const float *xyz, int nv, const uint32_t *idx, int ni, const float *m, int size, int cascade) {
    int cc = cascade ? 1 : 0;
    if (!active) return;
    flush_draws();
    if (!sh_init(size, cc)) return;
    ID3D11ShaderResourceView *nul = NULL; ID3D11DeviceContext_PSSetShaderResources(ctx, cc ? 4 : 2, 1, &nul);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, sh_dsvs[cc]);
    ID3D11DeviceContext_ClearDepthStencilView(ctx, sh_dsvs[cc], D3D11_CLEAR_DEPTH, 1.0f, 0);
    if (nv > 0 && ni > 0 && sh_grow(&sh_vb, &sh_vb_cap, nv * 12, D3D11_BIND_VERTEX_BUFFER) && sh_grow(&sh_ib, &sh_ib_cap, ni * 4, D3D11_BIND_INDEX_BUFFER)) {
        D3D11_MAPPED_SUBRESOURCE mp;
        if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)sh_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mp))) { memcpy(mp.pData, xyz, (size_t)nv * 12); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)sh_vb, 0);
        if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)sh_ib, 0, D3D11_MAP_WRITE_DISCARD, 0, &mp))) { memcpy(mp.pData, idx, (size_t)ni * 4); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)sh_ib, 0);
        if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)sh_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mp))) { memcpy(mp.pData, m, 64); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)sh_cb, 0);
            D3D11_VIEWPORT vp = { 0, 0, (float)size, (float)size, 0, 1 }; ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
            ID3D11DeviceContext_RSSetState(ctx, sh_rs); ID3D11DeviceContext_OMSetDepthStencilState(ctx, sh_ds, 0);
            ID3D11DeviceContext_IASetInputLayout(ctx, sh_layout); UINT st = 12, off = 0;
            ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &sh_vb, &st, &off); ID3D11DeviceContext_IASetIndexBuffer(ctx, sh_ib, DXGI_FORMAT_R32_UINT, 0);
            ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ID3D11DeviceContext_VSSetShader(ctx, vs_shadow, NULL, 0); ID3D11DeviceContext_VSSetConstantBuffers(ctx, 3, 1, &sh_cb);
            ID3D11DeviceContext_PSSetShader(ctx, NULL, NULL, 0);
            ID3D11DeviceContext_DrawIndexed(ctx, (UINT)ni, 0, 0); } } }
    }
    bind_gen++;   /* everything is set again (and the map bound to t2) by the next bind_main */
}
/* c463: alpha-tested casters (tree leaves, fences): drawn into the same map after r_sun_shadow, texture alpha cuts the leaves out.
   v: x y z u v ref per vertex; bt: (texture id, first index, index count) per batch */
static ID3D11VertexShader *vs_shadowa; static ID3D11PixelShader *ps_shadowa; static ID3D11InputLayout *sha_layout; static ID3D11SamplerState *sha_smp;
static ID3D11Buffer *sha_vb, *sha_ib; static int sha_vb_cap, sha_ib_cap, sha_failed;
void r_sun_shadow_alpha(const float *v, int nv, const uint32_t *idx, int ni, const uint32_t *bt, int nb, const float *m, int cascade) {
    int cc = cascade ? 1 : 0;
    if (!active || sha_failed || nv <= 0 || ni <= 0 || nb <= 0 || !sh_dsvs[cc] || !sh_sizes[cc]) return;
    flush_draws();
    if (!vs_shadowa) {
        ID3DBlob *b = compile("vsshadowa", "vs_5_0"), *bp = compile("psshadowa", "ps_5_0");
        if (!b || !bp) { sha_failed = 1; rlog("alpha shadow casters: shader compile failed"); if (b) ID3D10Blob_Release(b); if (bp) ID3D10Blob_Release(bp); return; }
        ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &vs_shadowa);
        ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(bp), ID3D10Blob_GetBufferSize(bp), NULL, &ps_shadowa);
        D3D11_INPUT_ELEMENT_DESC el[2] = { { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 }, { "TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 } };
        ID3D11Device_CreateInputLayout(dev, el, 2, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), &sha_layout); ID3D10Blob_Release(b); ID3D10Blob_Release(bp);
        D3D11_SAMPLER_DESC sd = {0}; sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT; sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP; sd.MaxLOD = D3D11_FLOAT32_MAX; sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
        ID3D11Device_CreateSamplerState(dev, &sd, &sha_smp);
        if (!vs_shadowa || !ps_shadowa || !sha_layout || !sha_smp) { sha_failed = 1; rlog("alpha shadow casters: resource creation failed"); return; }
        rlog("alpha shadow casters ready");
    }
    if (!sh_grow(&sha_vb, &sha_vb_cap, nv * 24, D3D11_BIND_VERTEX_BUFFER) || !sh_grow(&sha_ib, &sha_ib_cap, ni * 4, D3D11_BIND_INDEX_BUFFER)) return;
    D3D11_MAPPED_SUBRESOURCE mp;
    if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)sha_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mp))) return; memcpy(mp.pData, v, (size_t)nv * 24); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)sha_vb, 0);
    if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)sha_ib, 0, D3D11_MAP_WRITE_DISCARD, 0, &mp))) return; memcpy(mp.pData, idx, (size_t)ni * 4); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)sha_ib, 0);
    if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)sh_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mp))) return; memcpy(mp.pData, m, 64); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)sh_cb, 0);
    ID3D11ShaderResourceView *nul = NULL; ID3D11DeviceContext_PSSetShaderResources(ctx, cc ? 4 : 2, 1, &nul);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, sh_dsvs[cc]);
    D3D11_VIEWPORT vp = { 0, 0, (float)sh_sizes[cc], (float)sh_sizes[cc], 0, 1 }; ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_RSSetState(ctx, sh_rs); ID3D11DeviceContext_OMSetDepthStencilState(ctx, sh_ds, 0);
    ID3D11DeviceContext_IASetInputLayout(ctx, sha_layout); UINT st = 24, off = 0;
    ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &sha_vb, &st, &off); ID3D11DeviceContext_IASetIndexBuffer(ctx, sha_ib, DXGI_FORMAT_R32_UINT, 0);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(ctx, vs_shadowa, NULL, 0); ID3D11DeviceContext_VSSetConstantBuffers(ctx, 3, 1, &sh_cb);
    ID3D11DeviceContext_PSSetShader(ctx, ps_shadowa, NULL, 0); ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &sha_smp);
    for (int k = 0; k < nb; k++) { uint32_t id = bt[3 * k], first = bt[3 * k + 1], cnt = bt[3 * k + 2];
        if (!cnt || first + cnt > (uint32_t)ni) continue;
        if (id && (id >= NTEX || !texs[id].srv || texs[id].rtv)) continue;
        ID3D11ShaderResourceView *srv = id ? texs[id].srv : white_srv;
        ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &srv);
        ID3D11DeviceContext_DrawIndexed(ctx, cnt, first, 0); }
    bind_gen++;   /* everything (shaders, t0, s0, map on t2 / t4) is set again by the next bind_main */
}
/* c449: point lights for the receivers (b4): their light is kept out of the sun shadow; the strongest one casts a shadow
   from a 6-face atlas (t5) rendered from the same world-space casters as the sun map */
void r_point_lights(const float *d) {
    if (!active || !cb_pl) return;
    static float last[PL_FLOATS]; static int ok; if (ok && !memcmp(last, d, sizeof last)) return;
    flush_draws(); D3D11_MAPPED_SUBRESOURCE mp;
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)cb_pl, 0, D3D11_MAP_WRITE_DISCARD, 0, &mp))) { memcpy(mp.pData, d, PL_FLOATS * 4); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)cb_pl, 0); memcpy(last, d, sizeof last); ok = 1; }
    bind_gen++;
}
void r_point_shadow(const float *xyz, int nv, const uint32_t *idx, int ni, const float *m6, int face) {
    if (!active || face < 64 || face > 2048) return;
    flush_draws();
    if (!sh_init(sh_sizes[0] ? sh_sizes[0] : 4096, 0)) return;   /* shared shader / states with the sun map */
    if (pl_face != face) {
        if (pl_srv) { ID3D11ShaderResourceView_Release(pl_srv); pl_srv = NULL; } if (pl_dsv) { ID3D11DepthStencilView_Release(pl_dsv); pl_dsv = NULL; } if (pl_tex) { ID3D11Texture2D_Release(pl_tex); pl_tex = NULL; }
        D3D11_TEXTURE2D_DESC td = {0}; td.Width = (UINT)face * 3; td.Height = (UINT)face * 2; td.MipLevels = td.ArraySize = 1; td.Format = DXGI_FORMAT_R32_TYPELESS; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        pl_face = 0; if (FAILED(ID3D11Device_CreateTexture2D(dev, &td, NULL, &pl_tex))) { rlog("point light shadow atlas failed"); return; }
        D3D11_DEPTH_STENCIL_VIEW_DESC dv = {0}; dv.Format = DXGI_FORMAT_D32_FLOAT; dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        D3D11_SHADER_RESOURCE_VIEW_DESC sv = {0}; sv.Format = DXGI_FORMAT_R32_FLOAT; sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sv.Texture2D.MipLevels = 1;
        ID3D11Device_CreateDepthStencilView(dev, (ID3D11Resource *)pl_tex, &dv, &pl_dsv); ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)pl_tex, &sv, &pl_srv);
        if (!pl_dsv || !pl_srv) { rlog("point light shadow atlas views failed"); return; }
        pl_face = face; rlog("point light shadow atlas %dx%d ready", face * 3, face * 2);
    }
    ID3D11ShaderResourceView *nul = NULL; ID3D11DeviceContext_PSSetShaderResources(ctx, 5, 1, &nul);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, pl_dsv);
    ID3D11DeviceContext_ClearDepthStencilView(ctx, pl_dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
    if (nv > 0 && ni > 0 && sh_grow(&sh_vb, &sh_vb_cap, nv * 12, D3D11_BIND_VERTEX_BUFFER) && sh_grow(&sh_ib, &sh_ib_cap, ni * 4, D3D11_BIND_INDEX_BUFFER)) {
        D3D11_MAPPED_SUBRESOURCE mp; int up = 0;
        if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)sh_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mp))) { memcpy(mp.pData, xyz, (size_t)nv * 12); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)sh_vb, 0);
            if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)sh_ib, 0, D3D11_MAP_WRITE_DISCARD, 0, &mp))) { memcpy(mp.pData, idx, (size_t)ni * 4); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)sh_ib, 0); up = 1; } }
        if (up) {
            static ID3D11RasterizerState *pl_rs; if (!pl_rs) { D3D11_RASTERIZER_DESC rd = {0}; rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;   /* near plane cuts what is right at the light (the firing arm) */
                rd.DepthBias = 16; rd.SlopeScaledDepthBias = 1.5f; rd.DepthBiasClamp = 0.001f; ID3D11Device_CreateRasterizerState(dev, &rd, &pl_rs); }
            ID3D11DeviceContext_RSSetState(ctx, pl_rs ? pl_rs : sh_rs); ID3D11DeviceContext_OMSetDepthStencilState(ctx, sh_ds, 0);
            ID3D11DeviceContext_IASetInputLayout(ctx, sh_layout); UINT st = 12, off = 0;
            ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &sh_vb, &st, &off); ID3D11DeviceContext_IASetIndexBuffer(ctx, sh_ib, DXGI_FORMAT_R32_UINT, 0);
            ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ID3D11DeviceContext_VSSetShader(ctx, vs_shadow, NULL, 0); ID3D11DeviceContext_VSSetConstantBuffers(ctx, 3, 1, &sh_cb);
            ID3D11DeviceContext_PSSetShader(ctx, NULL, NULL, 0);
            for (int f = 0; f < 6; f++) {
                if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)sh_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mp))) break;
                memcpy(mp.pData, m6 + 16 * f, 64); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)sh_cb, 0);
                D3D11_VIEWPORT vp = { (float)((f % 3) * face), (float)((f / 3) * face), (float)face, (float)face, 0, 1 }; ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
                ID3D11DeviceContext_DrawIndexed(ctx, (UINT)ni, 0, 0); } }
    }
    bind_gen++;
}

/* c542: joystick for dinput.inc (winmm, loaded at run time): the first Windows game controller that answers, or `want`. */
typedef struct { DWORD dwSize, dwFlags, dwXpos, dwYpos, dwZpos, dwRpos, dwUpos, dwVpos, dwButtons, dwButtonNumber, dwPOV, dwReserved1, dwReserved2; } RJOYINFOEX;
typedef struct { WORD wMid, wPid; char szPname[32]; UINT wXmin, wXmax, wYmin, wYmax, wZmin, wZmax, wNumButtons, wPeriodMin, wPeriodMax, wRmin, wRmax, wUmin, wUmax, wVmin, wVmax, wCaps, wMaxAxes, wNumAxes, wMaxButtons; char szRegKey[32], szOEMVxD[260]; } RJOYCAPSA;
typedef UINT (WINAPI *RJGN)(void); typedef UINT (WINAPI *RJGP)(UINT, RJOYINFOEX *); typedef UINT (WINAPI *RJGC)(UINT_PTR, RJOYCAPSA *, UINT);
static RJGP rj_pos; static RJOYCAPSA rj_caps; static int rj_id = -1;
int r_joy_open(int want, char *name, int *naxes, int *nbuttons, int *pov) {
    *naxes = *nbuttons = *pov = 0; name[0] = 0;
    HMODULE wm = LoadLibraryA("winmm.dll"); if (!wm) return -1;
    RJGN gn = (RJGN)(void *)GetProcAddress(wm, "joyGetNumDevs"); RJGC gc = (RJGC)(void *)GetProcAddress(wm, "joyGetDevCapsA"); rj_pos = (RJGP)(void *)GetProcAddress(wm, "joyGetPosEx");
    if (!gn || !gc || !rj_pos) return -1;
    UINT n = gn();
    for (UINT i = 0; i < n && i < 16; i++) {
        if (want >= 0 && (int)i != want) continue;
        RJOYINFOEX ji; memset(&ji, 0, sizeof ji); ji.dwSize = sizeof ji; ji.dwFlags = 0xff;
        if (rj_pos(i, &ji) != 0) continue;
        memset(&rj_caps, 0, sizeof rj_caps); if (gc(i, &rj_caps, sizeof rj_caps) != 0) continue;
        rj_id = (int)i; break; }
    if (rj_id < 0) return -1;
    snprintf(name, 64, "%s", rj_caps.szPname); *naxes = (int)rj_caps.wNumAxes; *nbuttons = (int)rj_caps.wNumButtons; *pov = (rj_caps.wCaps & 0x10) != 0;   /* JOYCAPS_HASPOV */
    return rj_id;
}
int r_joy_poll(uint32_t raw[7], uint32_t *buttons) {
    if (rj_id < 0 || !rj_pos) return 0;
    RJOYINFOEX ji; memset(&ji, 0, sizeof ji); ji.dwSize = sizeof ji; ji.dwFlags = 0xff;   /* JOY_RETURNALL */
    if (rj_pos((UINT)rj_id, &ji) != 0) return 0;
    UINT mn[6] = {rj_caps.wXmin, rj_caps.wYmin, rj_caps.wZmin, rj_caps.wRmin, rj_caps.wUmin, rj_caps.wVmin}, mx[6] = {rj_caps.wXmax, rj_caps.wYmax, rj_caps.wZmax, rj_caps.wRmax, rj_caps.wUmax, rj_caps.wVmax};
    DWORD v[6] = {ji.dwXpos, ji.dwYpos, ji.dwZpos, ji.dwRpos, ji.dwUpos, ji.dwVpos};
    for (int k = 0; k < 6; k++) { double r = mx[k] > mn[k] ? ((double)v[k] - mn[k]) / (double)(mx[k] - mn[k]) : 0.5; if (r < 0) r = 0; if (r > 1) r = 1; raw[k] = (uint32_t)(r * 65535.0 + 0.5); }
    raw[6] = (rj_caps.wCaps & 0x10) && ji.dwPOV != 0xffff ? ji.dwPOV : 0xffffffffu; *buttons = ji.dwButtons; return 1;
}
