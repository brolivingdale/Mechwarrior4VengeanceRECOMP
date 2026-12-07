/* headless DirectDraw7 / Direct3D7: correct objects, surfaces in guest memory, no drawing yet.
   The Windows build routes the same calls to the DX11 renderer. */
#include <stdarg.h>
static uint32_t gcall(CPU *C, uint32_t fn, int n, ...) {   /* call a guest stdcall callback */
    uint32_t a[8]; va_list ap; va_start(ap, n); for (int i = 0; i < n; i++) a[i] = va_arg(ap, uint32_t); va_end(ap);
    uint32_t sp = C->esp, ecx = C->ecx, edx = C->edx;
    for (int i = n - 1; i >= 0; i--) { C->esp -= 4; W32(C->esp, a[i]); }
    guest_call(C, fn);
    uint32_t r = C->eax; C->esp = sp; C->ecx = ecx; C->edx = edx; return r;
}
static uint32_t scr_w = 1024, scr_h = 768, scr_bpp = 32;
#define DD_OK 0
static void set_pf(uint32_t pf, int bpp, uint32_t flags, uint32_t r, uint32_t g, uint32_t b, uint32_t a, uint32_t fourcc) {
    memset(GP(pf), 0, 32); W32(pf, 32); W32(pf + 4, flags); W32(pf + 8, fourcc); W32(pf + 12, bpp);
    W32(pf + 16, r); W32(pf + 20, g); W32(pf + 24, b); W32(pf + 28, a);
}
static void pf_screen(uint32_t pf) { if (scr_bpp == 16) set_pf(pf, 16, 0x40, 0xf800, 0x7e0, 0x1f, 0, 0); else set_pf(pf, 32, 0x40, 0xff0000, 0xff00, 0xff, 0, 0); }

/* ---- surfaces: object extra = DDSURFACEDESC2 (124) + attached (4) + locked (4) + clipper (4) + palette (4) ---- */
#define S_DESC 16
#define S_ATTACH (16 + 124)
#define S_MEM (16 + 128)
static uint32_t surf_new(uint32_t desc_in) {
    uint32_t o = com_new(IF_DDS7, 160);
    uint32_t d = o + S_DESC; memset(GP(d), 0, 124); memcpy(GP(d), GP(desc_in), R32(desc_in) == 108 ? 108 : 124); W32(d, 124);   /* c397: v1 descriptors are 108 bytes */
    uint32_t fl = R32(d + 4), caps = R32(d + 104);
    if (caps & 0x200) { W32(d + 8, scr_h); W32(d + 12, scr_w); fl |= 6; }          /* primary */
    if (!(fl & 0x1000)) {
        if (caps & 0x20000) set_pf(d + 72, R32(d + 76) ? R32(d + 76) : 16, 0x400, 0, R32(d + 76) == 32 ? 0xffffff : 0xffff, 0, 0, 0);  /* zbuffer */
        else pf_screen(d + 72);
        fl |= 0x1000;
    }
    uint32_t w = R32(d + 12), h = R32(d + 8), bpp = R32(d + 72 + 12); if (!bpp) bpp = 16;
    uint32_t fourcc = (R32(d + 72 + 4) & 4) ? R32(d + 72 + 8) : 0;
    uint32_t pitch = fourcc ? ((w + 3) / 4) * (fourcc == 0x31545844 ? 8 : 16) : ((w * bpp / 8 + 3) & ~3u);
    uint32_t rows = fourcc ? (h + 3) / 4 : h;
    W32(d + 16, pitch); fl |= 8;
    uint32_t mem = gheap_alloc(pitch * (rows ? rows : 1) + 64);
    W32(o + S_MEM, mem); W32(d + 36, 0);
    W32(d + 4, fl);
    if (trace_imports) fprintf(stderr, "[dd] surface %08x %ux%u bpp %u caps %08x fourcc %08x\n", o, w, h, bpp, caps, fourcc);
    return o;
}
/* c397: the caller's descriptor can be the 108-byte DDSURFACEDESC (IDirectDrawSurface v1, e.g. the movie code 0x4258e3);
   copying 124 bytes overwrote the 16 bytes after it - the movie size the game had just read with GetFormat, so the
   movie surface was created 0 x 0 and full-screen movies stayed black. Copy only the caller's size; dwSize is kept. */
static void desc_out(uint32_t out, uint32_t o) { uint32_t sz = R32(out); if (sz != 108) sz = 124; memcpy(GP(out) + 4, GP(o + S_DESC) + 4, sz - 4); W32(out, sz); }
DEF(dds_GetSurfaceDesc) { uint32_t o = ARG(0), out = ARG(1); desc_out(out, o); RET_STD(2, DD_OK); }
DEF(dds_GetPixelFormat) { memcpy(GP(ARG(1)), GP(ARG(0) + S_DESC + 72), 32); RET_STD(2, DD_OK); }
DEF(dds_GetCaps) { memcpy(GP(ARG(1)), GP(ARG(0) + S_DESC + 104), 16); RET_STD(2, DD_OK); }
DEF(dds_Lock) { uint32_t o = ARG(0), out = ARG(2); desc_out(out, o); W32(out + 36, R32(o + S_MEM)); W32(out + 4, R32(out + 4) | 0x800); RET_STD(5, DD_OK); }
DEF(dds_Unlock) { RET_STD(2, DD_OK); }
DEF(dds_IsLost) { RET_STD(1, DD_OK); }
DEF(dds_Restore) { RET_STD(1, DD_OK); }
DEF(dds_Flip) { RET_STD(3, DD_OK); }
DEF(dds_Blt) { RET_STD(6, DD_OK); }
DEF(dds_BltFast) { RET_STD(6, DD_OK); }
DEF(dds_SetColorKey) { RET_STD(3, DD_OK); }
DEF(dds_GetColorKey) { memset(GP(ARG(2)), 0, 8); RET_STD(3, DD_OK); }
DEF(dds_SetClipper) { RET_STD(2, DD_OK); }
DEF(dds_SetPalette) { RET_STD(2, DD_OK); }
DEF(dds_GetDC) { W32(ARG(1), 0x00020002); RET_STD(2, DD_OK); }
DEF(dds_ReleaseDC) { RET_STD(2, DD_OK); }
DEF(dds_SetPriority) { RET_STD(2, DD_OK); }
DEF(dds_SetLOD) { RET_STD(2, DD_OK); }
DEF(dds_PageLock) { RET_STD(2, DD_OK); }
DEF(dds_PageUnlock) { RET_STD(2, DD_OK); }
DEF(dds_AddAttachedSurface) { uint32_t o = ARG(0), a = ARG(1);   /* the parent holds a reference, like DirectDraw */
    if (!R32(o + S_ATTACH) && a && a != o) { W32(o + S_ATTACH, a); W32(a + 4, R32(a + 4) + 1); } RET_STD(2, DD_OK); }
static void com_destroy(uint32_t o);
DEF(dds_DeleteAttachedSurface) { uint32_t o = ARG(0), a = ARG(2);
    if (R32(o + S_ATTACH) && (!a || a == R32(o + S_ATTACH))) { a = R32(o + S_ATTACH); W32(o + S_ATTACH, 0);
        if (R32(a + 4)) { W32(a + 4, R32(a + 4) - 1); if (!R32(a + 4)) com_destroy(a); } }
    RET_STD(3, DD_OK); }
static uint32_t mip_scr[14][14];
static int lg2(uint32_t v) { int k = 0; while ((1u << k) < v && k < 13) k++; return k; }
static uint32_t mip_scratch(uint32_t w, uint32_t h) {   /* c400 */
    int kw = lg2(w ? w : 1), kh = lg2(h ? h : 1); if (kw > 12 || kh > 12) return 0;
    uint32_t px = (1u << kw) * (1u << kh), mul = px <= 65536 ? 16 : 4;   /* 16x the level (4x above 256x256) */
    if (!mip_scr[kw][kh]) mip_scr[kw][kh] = gheap_alloc(px * 4u * mul + 4096);
    return mip_scr[kw][kh]; }
static int is_mip_scratch(uint32_t m) { if (!m) return 0; for (int i = 0; i < 14; i++) for (int j = 0; j < 14; j++) if (mip_scr[i][j] == m) return 1; return 0; }
DEF(dds_GetAttachedSurface) { uint32_t o = ARG(0), caps = ARG(1), out = ARG(2); uint32_t a = R32(o + S_ATTACH);
    if (!a) {   /* back buffer / mip level created on demand with the same description */
        uint32_t d = rtdata_alloc(124); memcpy(GP(d), GP(o + S_DESC), 124);
        uint32_t want = R32(caps);
        uint32_t c = R32(d + 104) & ~0x200u; if (want & 4) c |= 4;     /* BACKBUFFER */
        if (want & 0x400000) { W32(d + 12, R32(d + 12) > 1 ? R32(d + 12) / 2 : 1); W32(d + 8, R32(d + 8) > 1 ? R32(d + 8) / 2 : 1); }
        W32(d + 104, c);
        a = surf_new(d); W32(o + S_ATTACH, a);
        if (want & 0x400000) {
            /* c400: GameOS loads each mip level from its own image file (0x45b0c6: name digit + 1, 0x45b2c0 TGA/BMP/JPG
               loaders) straight into this surface. The heap check caught a load writing picture data past a 16x16 level
               (allocated from the mod's GetAttachedSurface hook 0x935010) into the next heap blocks - effect /
               searchlight objects -> glitches and crashes in effect creation. Mip levels are never uploaded (the GPU
               builds the mips from level 0), so their pixels now go to one shared scratch block per level size, 16x the
               level's own size (4x above 256x256): an oversized picture stays inside it. (c400 first gave every level its parent's
               allocation: 40 MB per 1024x1024 texture, heap exhausted.) */
            uint32_t am = R32(a + S_MEM), w = R32(a + S_DESC + 12), h = R32(a + S_DESC + 8), nm = mip_scratch(w, h);
            if (am && nm) { gheap_free(am); W32(a + S_MEM, nm); }
            { static int n; if (n++ < 6) fprintf(stderr, "[dd] mip level %08x %ux%u of %08x %ux%u: pixels in shared scratch %08x (%u bytes)\n", a, w, h, o, R32(o + S_DESC + 12), R32(o + S_DESC + 8), nm, nm ? gheap_size(nm) : 0); }
        }
    }
    W32(a + 4, R32(a + 4) + 1); W32(out, a); RET_STD(3, DD_OK); }
DEF(dds_GetDDInterface) { W32(ARG(1), g_dd7); RET_STD(2, DD_OK); }
DEF(dds_SetPrivateData) { RET_STD(5, DD_OK); }
DEF(dds_GetUniquenessValue) { W32(ARG(1), 1); RET_STD(2, DD_OK); }

/* ---- IDirectDraw7 ---- */
DEF(dd_SetCooperativeLevel) { fprintf(stderr, "[dd] SetCooperativeLevel(hwnd %x, flags %x)\n", ARG(1), ARG(2)); RET_STD(3, DD_OK); }
DEF(dd_SetDisplayMode) { scr_w = ARG(1); scr_h = ARG(2); scr_bpp = ARG(3); fprintf(stderr, "[dd] SetDisplayMode %ux%ux%u\n", scr_w, scr_h, scr_bpp); RET_STD(6, DD_OK); }
DEF(dd_RestoreDisplayMode) { RET_STD(1, DD_OK); }
DEF(dd_GetDisplayMode) { uint32_t d = ARG(1); memset(GP(d), 0, 124); W32(d, 124); W32(d + 4, 0x1000 | 8 | 6 | 0x40000); W32(d + 8, scr_h); W32(d + 12, scr_w);
    W32(d + 16, scr_w * scr_bpp / 8); W32(d + 24, 60); pf_screen(d + 72); RET_STD(2, DD_OK); }
static const uint32_t MODES[][2] = {{640, 480}, {800, 600}, {1024, 768}, {1280, 720}, {1280, 1024}, {1600, 900}, {1600, 1200}, {1920, 1080}, {2560, 1440}};
DEF(dd_EnumDisplayModes) { uint32_t ctx = ARG(3), cb = ARG(4); uint32_t d = rtdata_alloc(124);
    for (int bpp = 16; bpp <= 32; bpp += 16) for (unsigned i = 0; i < sizeof MODES / sizeof MODES[0]; i++) {
        memset(GP(d), 0, 124); W32(d, 124); W32(d + 4, 0x1000 | 8 | 6 | 0x40000); W32(d + 8, MODES[i][1]); W32(d + 12, MODES[i][0]);
        W32(d + 16, MODES[i][0] * bpp / 8); W32(d + 24, 60);
        if (bpp == 16) set_pf(d + 72, 16, 0x40, 0xf800, 0x7e0, 0x1f, 0, 0); else set_pf(d + 72, 32, 0x40, 0xff0000, 0xff00, 0xff, 0, 0);
        if (!gcall(C, cb, 2, d, ctx)) RET_STD(5, DD_OK);
    }
    RET_STD(5, DD_OK); }
DEF(dd_GetCaps) { uint32_t a = ARG(1), b = ARG(2);
    for (int k = 0; k < 2; k++) { uint32_t p = k ? b : a; if (!p) continue; uint32_t sz = R32(p); memset(GP(p) + 4, 0, sz > 4 ? sz - 4 : 0);
        W32(p + 4, 0x00000001 | 0x00000040 | 0x00080000 | 0x80000000u);     /* 3D, BLT, BLTSTRETCH, ... */
        W32(p + 0x3c, 0x00001000 | 0x00002000 | 0x00004000 | 0x00020000 | 0x400000 | 0x200 | 0x8 | 0x10 | 0x4); /* ddsCaps */
        if (sz > 0x48) { W32(p + 0x44, 256u << 20); W32(p + 0x48, 250u << 20); } }
    RET_STD(3, DD_OK); }
DEF(dd_GetAvailableVidMem) { if (ARG(2)) W32(ARG(2), 512u << 20); if (ARG(3)) W32(ARG(3), 500u << 20); RET_STD(4, DD_OK); }
DEF(dd_CreateSurface) { uint32_t o = surf_new(ARG(1)); if (!R32(o + S_DESC + 12) || !R32(o + S_DESC + 8)) { static int n; if (n++ < 8) fprintf(stderr, "[dd] CreateSurface %08x is %ux%u (descriptor size %u flags %x caps %x, from %08x)\n", o, R32(o + S_DESC + 12), R32(o + S_DESC + 8), R32(ARG(1)), R32(ARG(1) + 4), R32(ARG(1) + 104), R32(C->esp)); }   /* c397 */ W32(ARG(2), o); sref("create", o, R32(C->esp)); RET_STD(4, DD_OK); }
DEF(dd_CreateClipper) { W32(ARG(2), com_new(IF_CLIP, 16)); RET_STD(4, DD_OK); }
DEF(dd_CreatePalette) { W32(ARG(3), com_new(IF_PAL, 1024)); RET_STD(5, DD_OK); }
DEF(dd_TestCooperativeLevel) { RET_STD(1, DD_OK); }
DEF(dd_RestoreAllSurfaces) { RET_STD(1, DD_OK); }
DEF(dd_WaitForVerticalBlank) { RET_STD(3, DD_OK); }
DEF(dd_GetMonitorFrequency) { W32(ARG(1), 60); RET_STD(2, DD_OK); }
DEF(dd_GetFourCCCodes) { uint32_t n = ARG(1), arr = ARG(2); static const uint32_t cc[] = {0x31545844, 0x32545844, 0x33545844, 0x34545844, 0x35545844};
    if (arr) for (uint32_t i = 0; i < 5 && i < R32(n); i++) W32(arr + 4 * i, cc[i]); W32(n, 5); RET_STD(3, DD_OK); }
DEF(dd_GetDeviceIdentifier) { uint32_t p = ARG(1); memset(GP(p), 0, 1072); strcpy(GSTR(p), "mw4x64.dll"); strcpy(GSTR(p + 512), "MW4x64 renderer");
    W32(p + 1024, 0x00060012); W32(p + 1028, 0x0004000a); W32(p + 1032, 0x10de); W32(p + 1036, 0x2484); RET_STD(3, DD_OK); }

/* ---- IDirect3D7 ---- */
static const uint8_t GUID_TNLHAL[16] = {0x78, 0x9e, 0x04, 0xf5, 0x61, 0x48, 0xd2, 0x11, 0xa4, 0x07, 0x00, 0xa0, 0xc9, 0x06, 0x29, 0xa8};
static const uint8_t GUID_HAL[16] = {0xe0, 0x3d, 0xe6, 0x84, 0xaa, 0x46, 0xcf, 0x11, 0x81, 0x6f, 0x00, 0x00, 0xc0, 0x20, 0x15, 0x6e};
static void fill_devdesc(uint32_t p, const uint8_t *guid, int tnl) {
    memset(GP(p), 0, 236);
    W32(p, 0x000a0ef0u | (tnl ? 0x10000 : 0));                     /* dwDevCaps */
    for (int k = 0; k < 2; k++) { uint32_t pc = p + 4 + 56 * k; W32(pc, 56); for (int f = 1; f < 12; f++) W32(pc + 4 * f, 0x00ffffffu); }
    W32(p + 116, 0x500); W32(p + 120, 0x700); W32(p + 124, 1); W32(p + 128, 1); W32(p + 132, 2048); W32(p + 136, 2048);
    W32(p + 140, 8192); W32(p + 144, 2048); W32(p + 148, 16);
    float gb[4] = {-16384, -16384, 16384, 16384}; memcpy(GP(p + 152), gb, 16);
    W32(p + 172, 0xff); W32(p + 176, 0x00180008); W32(p + 180, 0x03ffffffu);
    W16(p + 184, 8); W16(p + 186, 8); W32(p + 188, 8); float mw = 1e10f; memcpy(GP(p + 192), &mw, 4);
    memcpy(GP(p + 196), guid, 16); W16(p + 212, 6); W16(p + 214, 4); W32(p + 216, tnl ? 0x3b : 0);
}
DEF(d3d_EnumDevices) { uint32_t cb = ARG(1), ctx = ARG(2); uint32_t d = rtdata_alloc(240);
    uint32_t n1 = rtdata_str("Direct3D T&L HAL"), n2 = rtdata_str("Direct3D HAL");
    fill_devdesc(d, GUID_TNLHAL, 1); if (!gcall(C, cb, 4, n1, n1, d, ctx)) RET_STD(3, DD_OK);
    fill_devdesc(d, GUID_HAL, 0); gcall(C, cb, 4, n2, n2, d, ctx);
    RET_STD(3, DD_OK); }
DEF(d3d_EnumZBufferFormats) { uint32_t cb = ARG(2), ctx = ARG(3); uint32_t pf = rtdata_alloc(32);
    set_pf(pf, 16, 0x400, 0, 0xffff, 0, 0, 0); if (!gcall(C, cb, 2, pf, ctx)) RET_STD(4, DD_OK);
    set_pf(pf, 32, 0x400, 0, 0xffffff, 0, 0, 0); gcall(C, cb, 2, pf, ctx);
    set_pf(pf, 32, 0x4400, 0, 0xffffff, 0xff000000u, 0, 0); W32(pf + 16, 8); gcall(C, cb, 2, pf, ctx);
    RET_STD(4, DD_OK); }
static uint32_t g_dev;
DEF(d3d_CreateDevice) { if (!g_dev) g_dev = com_new(IF_D3DDEV7, 64); W32(g_dev + 16, ARG(2)); if (ARG(2)) W32(ARG(2) + 4, R32(ARG(2) + 4) + 1); W32(ARG(3), g_dev);
    fprintf(stderr, "[d3d] CreateDevice -> %08x (render target %08x)\n", g_dev, ARG(2)); RET_STD(4, DD_OK); }
DEF(d3d_CreateVertexBuffer) { uint32_t desc = ARG(1); uint32_t n = R32(desc + 12), fvf = R32(desc + 8);
    uint32_t sz = 0; uint32_t pos = fvf & 0xe; sz = pos == 2 ? 12 : pos == 4 ? 16 : pos >= 6 ? 12 + 4 * ((pos - 4) / 2) : 0;
    if (fvf & 0x10) sz += 12; if (fvf & 0x20) sz += 4; if (fvf & 0x40) sz += 4; if (fvf & 0x80) sz += 4; sz += 8 * ((fvf >> 8) & 0xf);
    uint32_t o = com_new(IF_D3DVB7, 32); W32(o + 16, gheap_alloc(n * (sz ? sz : 32) + 64)); W32(o + 20, n); W32(o + 24, fvf);
    memcpy(GP(o + 28), GP(desc), 16);
    W32(ARG(2), o); RET_STD(4, DD_OK); }
DEF(d3d_EvictManagedTextures) { RET_STD(1, DD_OK); }
DEF(vb_Lock) { uint32_t o = ARG(0); W32(ARG(2), R32(o + 16)); if (ARG(3)) W32(ARG(3), 0); RET_STD(4, DD_OK); }
DEF(vb_Unlock) { RET_STD(1, DD_OK); }
DEF(vb_Optimize) { RET_STD(3, DD_OK); }
DEF(vb_GetVertexBufferDesc) { memcpy(GP(ARG(1)), GP(ARG(0) + 28), 16); RET_STD(2, DD_OK); }
DEF(vb_ProcessVertices) { RET_STD(8, DD_OK); }

/* ---- IDirect3DDevice7: state accepted, nothing drawn ---- */
static uint32_t rstate[256];
static uint32_t rg_gen = 1;   /* c421: bumped whenever render / texture-stage states or lights change (rg_prepare copies only then) */
DEF(dev_GetCaps) { fill_devdesc(ARG(1), GUID_TNLHAL, 1); RET_STD(2, DD_OK); }
DEF(dev_EnumTextureFormats) { uint32_t cb = ARG(1), ctx = ARG(2); uint32_t pf = rtdata_alloc(32);
    struct { int bpp; uint32_t fl, r, g, b, a, cc; } F[] = {
        {32, 0x41, 0xff0000, 0xff00, 0xff, 0xff000000u, 0}, {32, 0x40, 0xff0000, 0xff00, 0xff, 0, 0}, {16, 0x40, 0xf800, 0x7e0, 0x1f, 0, 0},
        {16, 0x41, 0x7c00, 0x3e0, 0x1f, 0x8000, 0}, {16, 0x41, 0xf00, 0xf0, 0xf, 0xf000, 0},
        {0, 4, 0, 0, 0, 0, 0x31545844}, {0, 4, 0, 0, 0, 0, 0x33545844}, {0, 4, 0, 0, 0, 0, 0x35545844}};
    for (unsigned i = 0; i < sizeof F / sizeof F[0]; i++) { set_pf(pf, F[i].bpp, F[i].fl, F[i].r, F[i].g, F[i].b, F[i].a, F[i].cc); if (!gcall(C, cb, 2, pf, ctx)) break; }
    RET_STD(3, DD_OK); }
static uint32_t frames_drawn;
static uint32_t st_devs_used, st_scenes;   /* c370: BeginScene count and distinct devices per 100 frames */
DEF(dev_BeginScene) { static uint32_t seen[8];
    st_scenes++; uint32_t d = ARG(0); int k; for (k = 0; k < (int)st_devs_used && k < 8; k++) if (seen[k] == d) break;
    if (k == (int)st_devs_used && k < 8) { seen[k] = d; st_devs_used++; }
    RET_STD(1, DD_OK); }
DEF(dev_EndScene) { frames_drawn++; if (frames_drawn % 100 == 1) fprintf(stderr, "[d3d] frame %u (guest heap top %08x)\n", frames_drawn, gheap_top()); RET_STD(1, DD_OK); }
DEF(dev_GetDirect3D) { if (!g_d3d7) g_d3d7 = com_new(IF_D3D7, 0); W32(ARG(1), g_d3d7); RET_STD(2, DD_OK); }
DEF(dev_SetRenderTarget) { W32(ARG(0) + 16, ARG(1)); if (ARG(1)) W32(ARG(1) + 4, R32(ARG(1) + 4) + 1); RET_STD(3, DD_OK); }
DEF(dev_GetRenderTarget) { uint32_t s = R32(ARG(0) + 16); W32(ARG(1), s); if (s) W32(s + 4, R32(s + 4) + 1); RET_STD(2, DD_OK); }
DEF(dev_Clear) { RET_STD(7, DD_OK); }
DEF(dev_SetTransform) { RET_STD(3, DD_OK); }
DEF(dev_GetTransform) { float id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}; memcpy(GP(ARG(2)), id, 64); RET_STD(3, DD_OK); }
DEF(dev_MultiplyTransform) { RET_STD(3, DD_OK); }
DEF(dev_SetViewport) { RET_STD(2, DD_OK); }
DEF(dev_GetViewport) { uint32_t v = ARG(1); W32(v, 0); W32(v + 4, 0); W32(v + 8, scr_w); W32(v + 12, scr_h); float z[2] = {0, 1}; memcpy(GP(v + 16), z, 8); RET_STD(2, DD_OK); }
DEF(dev_SetMaterial) { RET_STD(2, DD_OK); }
DEF(dev_GetMaterial) { memset(GP(ARG(1)), 0, 68); RET_STD(2, DD_OK); }
DEF(dev_SetLight) { RET_STD(3, DD_OK); }
DEF(dev_GetLight) { memset(GP(ARG(2)), 0, 104); RET_STD(3, DD_OK); }
DEF(dev_LightEnable) { RET_STD(3, DD_OK); }
DEF(dev_GetLightEnable) { W32(ARG(2), 0); RET_STD(3, DD_OK); }
DEF(dev_SetRenderState) { if (ARG(1) < 256 && rstate[ARG(1)] != ARG(2)) { rstate[ARG(1)] = ARG(2); rg_gen++; } RET_STD(3, DD_OK); }
DEF(dev_GetRenderState) { W32(ARG(2), ARG(1) < 256 ? rstate[ARG(1)] : 0); RET_STD(3, DD_OK); }
DEF(dev_DrawPrimitive) { RET_STD(6, DD_OK); }
DEF(dev_DrawIndexedPrimitive) { RET_STD(8, DD_OK); }
DEF(dev_DrawPrimitiveStrided) { RET_STD(6, DD_OK); }
DEF(dev_DrawIndexedPrimitiveStrided) { RET_STD(8, DD_OK); }
DEF(dev_DrawPrimitiveVB) { RET_STD(6, DD_OK); }
DEF(dev_DrawIndexedPrimitiveVB) { RET_STD(7, DD_OK); }
DEF(dev_SetClipStatus) { RET_STD(2, DD_OK); }
DEF(dev_GetClipStatus) { memset(GP(ARG(1)), 0, 32); RET_STD(2, DD_OK); }
DEF(dev_ComputeSphereVisibility) { for (uint32_t i = 0; i < ARG(3); i++) W32(ARG(5) + 4 * i, 0); RET_STD(6, DD_OK); }
DEF(dev_GetTexture) { W32(ARG(2), 0); RET_STD(3, DD_OK); }
DEF(dev_SetTexture) { RET_STD(3, DD_OK); }
DEF(dev_GetTextureStageState) { W32(ARG(3), 0); RET_STD(4, DD_OK); }
DEF(dev_SetTextureStageState) { RET_STD(4, DD_OK); }
DEF(dev_ValidateDevice) { W32(ARG(1), 1); RET_STD(2, DD_OK); }
DEF(dev_PreLoad) { RET_STD(2, DD_OK); }
DEF(dev_Load) { RET_STD(6, DD_OK); }
DEF(dev_SetClipPlane) { RET_STD(3, DD_OK); }
DEF(dev_GetClipPlane) { memset(GP(ARG(2)), 0, 16); RET_STD(3, DD_OK); }
DEF(dev_BeginStateBlock) { RET_STD(1, DD_OK); }
DEF(dev_EndStateBlock) { W32(ARG(1), 1); RET_STD(2, DD_OK); }
DEF(dev_ApplyStateBlock) { RET_STD(2, DD_OK); }
DEF(dev_CaptureStateBlock) { RET_STD(2, DD_OK); }
DEF(dev_DeleteStateBlock) { RET_STD(2, DD_OK); }
DEF(dev_CreateStateBlock) { W32(ARG(2), 1); RET_STD(3, DD_OK); }
DEF(dev_GetInfo) { RET_STD(4, 1); }
DEF(clip_SetHWnd) { RET_STD(3, DD_OK); }
DEF(clip_GetHWnd) { W32(ARG(1), 0); RET_STD(2, DD_OK); }
DEF(pal_SetEntries) { RET_STD(5, DD_OK); }
DEF(pal_GetEntries) { memset(GP(ARG(4)), 0, 4 * ARG(3)); RET_STD(5, DD_OK); }
DEF(gam_GetGammaRamp) { uint32_t p = ARG(2); for (int i = 0; i < 256; i++) for (int c = 0; c < 3; c++) W16(p + 512 * c + 2 * i, i * 257); RET_STD(3, DD_OK); }
DEF(gam_SetGammaRamp) { RET_STD(3, DD_OK); }

DEF(dds_GetClipper) { W32(ARG(1), 0); RET_STD(2, 0x887600e9u); }       /* DDERR_NOCLIPPERATTACHED */
DEF(dds_GetPalette) { W32(ARG(1), 0); RET_STD(2, 0x887600e8u); }       /* DDERR_NOPALETTEATTACHED */
DEF(dds_GetPrivateData) { RET_STD(4, 0x887600ffu); }                  /* DDERR_NOTFOUND */
DEF(dds_GetPriority) { W32(ARG(1), 0); RET_STD(2, DD_OK); }
DEF(dds_GetLOD) { W32(ARG(1), 0); RET_STD(2, DD_OK); }
DEF(dds_EnumAttachedSurfaces) { uint32_t a = R32(ARG(0) + S_ATTACH); if (a) { W32(a + 4, R32(a + 4) + 1); gcall(C, ARG(2), 3, a, a + S_DESC, ARG(1)); } RET_STD(3, DD_OK); }
DEF(dd_GetGDISurface) { W32(ARG(1), 0); RET_STD(2, 0x887600ffu); }
DEF(dd_GetScanLine) { W32(ARG(1), 0); RET_STD(2, DD_OK); }
DEF(dd_GetVerticalBlankStatus) { W32(ARG(1), 1); RET_STD(2, DD_OK); }
static int method_index(int iface, const char *n) { for (int m = 0; MNAMES[iface][m]; m++) if (!strcmp(MNAMES[iface][m], n)) return m; host_stop("no method %s", n); return 0; }
#define M(iface, name, fn) MIMPL[iface][method_index(iface, name)] = fn
static void rg_setup(void);
static void com_setup(void) {
    static int done; if (done) return; done = 1;
    com_init_iunknown();
    M(IF_DD7, "SetCooperativeLevel", dd_SetCooperativeLevel); M(IF_DD7, "SetDisplayMode", dd_SetDisplayMode);
    M(IF_DD7, "RestoreDisplayMode", dd_RestoreDisplayMode); M(IF_DD7, "GetDisplayMode", dd_GetDisplayMode);
    M(IF_DD7, "EnumDisplayModes", dd_EnumDisplayModes); M(IF_DD7, "GetCaps", dd_GetCaps); M(IF_DD7, "GetAvailableVidMem", dd_GetAvailableVidMem);
    M(IF_DD7, "CreateSurface", dd_CreateSurface); M(IF_DD7, "CreateClipper", dd_CreateClipper); M(IF_DD7, "CreatePalette", dd_CreatePalette);
    M(IF_DD7, "TestCooperativeLevel", dd_TestCooperativeLevel); M(IF_DD7, "RestoreAllSurfaces", dd_RestoreAllSurfaces);
    M(IF_DD7, "WaitForVerticalBlank", dd_WaitForVerticalBlank); M(IF_DD7, "GetMonitorFrequency", dd_GetMonitorFrequency);
    M(IF_DD7, "GetFourCCCodes", dd_GetFourCCCodes); M(IF_DD7, "GetDeviceIdentifier", dd_GetDeviceIdentifier);
    M(IF_DDS7, "GetSurfaceDesc", dds_GetSurfaceDesc); M(IF_DDS7, "GetPixelFormat", dds_GetPixelFormat); M(IF_DDS7, "GetCaps", dds_GetCaps);
    M(IF_DDS7, "Lock", dds_Lock); M(IF_DDS7, "Unlock", dds_Unlock); M(IF_DDS7, "IsLost", dds_IsLost); M(IF_DDS7, "Restore", dds_Restore);
    M(IF_DDS7, "Flip", dds_Flip); M(IF_DDS7, "Blt", dds_Blt); M(IF_DDS7, "BltFast", dds_BltFast); M(IF_DDS7, "SetColorKey", dds_SetColorKey);
    M(IF_DDS7, "GetColorKey", dds_GetColorKey); M(IF_DDS7, "SetClipper", dds_SetClipper); M(IF_DDS7, "SetPalette", dds_SetPalette);
    M(IF_DDS7, "GetDC", dds_GetDC); M(IF_DDS7, "ReleaseDC", dds_ReleaseDC); M(IF_DDS7, "SetPriority", dds_SetPriority); M(IF_DDS7, "SetLOD", dds_SetLOD);
    M(IF_DDS7, "PageLock", dds_PageLock); M(IF_DDS7, "PageUnlock", dds_PageUnlock); M(IF_DDS7, "AddAttachedSurface", dds_AddAttachedSurface);
    M(IF_DDS7, "DeleteAttachedSurface", dds_DeleteAttachedSurface); M(IF_DDS7, "GetAttachedSurface", dds_GetAttachedSurface);
    M(IF_DDS7, "GetDDInterface", dds_GetDDInterface); M(IF_DDS7, "SetPrivateData", dds_SetPrivateData); M(IF_DDS7, "GetUniquenessValue", dds_GetUniquenessValue);
    M(IF_DDS7, "GetClipper", dds_GetClipper); M(IF_DDS7, "GetPalette", dds_GetPalette); M(IF_DDS7, "GetPrivateData", dds_GetPrivateData);
    M(IF_DDS7, "GetPriority", dds_GetPriority); M(IF_DDS7, "GetLOD", dds_GetLOD); M(IF_DDS7, "EnumAttachedSurfaces", dds_EnumAttachedSurfaces);
    M(IF_DD7, "GetGDISurface", dd_GetGDISurface); M(IF_DD7, "GetScanLine", dd_GetScanLine); M(IF_DD7, "GetVerticalBlankStatus", dd_GetVerticalBlankStatus);
    M(IF_D3D7, "EnumDevices", d3d_EnumDevices); M(IF_D3D7, "EnumZBufferFormats", d3d_EnumZBufferFormats); M(IF_D3D7, "CreateDevice", d3d_CreateDevice);
    M(IF_D3D7, "CreateVertexBuffer", d3d_CreateVertexBuffer); M(IF_D3D7, "EvictManagedTextures", d3d_EvictManagedTextures);
    M(IF_D3DVB7, "Lock", vb_Lock); M(IF_D3DVB7, "Unlock", vb_Unlock); M(IF_D3DVB7, "Optimize", vb_Optimize);
    M(IF_D3DVB7, "GetVertexBufferDesc", vb_GetVertexBufferDesc); M(IF_D3DVB7, "ProcessVertices", vb_ProcessVertices);
#define D(n) M(IF_D3DDEV7, #n, dev_##n)
    D(GetCaps); D(EnumTextureFormats); D(BeginScene); D(EndScene); D(GetDirect3D); D(SetRenderTarget); D(GetRenderTarget); D(Clear);
    D(SetTransform); D(GetTransform); D(MultiplyTransform); D(SetViewport); D(GetViewport); D(SetMaterial); D(GetMaterial); D(SetLight);
    D(GetLight); D(LightEnable); D(GetLightEnable); D(SetRenderState); D(GetRenderState); D(DrawPrimitive); D(DrawIndexedPrimitive);
    D(DrawPrimitiveStrided); D(DrawIndexedPrimitiveStrided); D(DrawPrimitiveVB); D(DrawIndexedPrimitiveVB); D(SetClipStatus); D(GetClipStatus);
    D(ComputeSphereVisibility); D(GetTexture); D(SetTexture); D(GetTextureStageState); D(SetTextureStageState); D(ValidateDevice); D(PreLoad);
    D(Load); D(SetClipPlane); D(GetClipPlane); D(BeginStateBlock); D(EndStateBlock); D(ApplyStateBlock); D(CaptureStateBlock);
    D(DeleteStateBlock); D(CreateStateBlock); D(GetInfo);
    M(IF_CLIP, "SetHWnd", clip_SetHWnd); M(IF_CLIP, "GetHWnd", clip_GetHWnd);
    M(IF_PAL, "SetEntries", pal_SetEntries); M(IF_PAL, "GetEntries", pal_GetEntries);
    M(IF_GAMMA, "GetGammaRamp", gam_GetGammaRamp); M(IF_GAMMA, "SetGammaRamp", gam_SetGammaRamp);

    rg_setup();
}
#include "render_glue.inc"

/* ---- exports of ddraw.dll / blade.dll ---- */
DEF(x_DirectDrawCreateEx) { com_setup(); if (!g_dd7) g_dd7 = com_new(IF_DD7, 0); W32(ARG(1), g_dd7);
    fprintf(stderr, "[dd] DirectDrawCreateEx -> %08x\n", g_dd7); RET_STD(4, DD_OK); }
DEF(x_DirectDrawCreate) { com_setup(); if (!g_dd7) g_dd7 = com_new(IF_DD7, 0); W32(ARG(1), g_dd7); RET_STD(3, DD_OK); }
DEF(x_DirectDrawEnumerateA) { uint32_t cb = ARG(0), ctx = ARG(1); gcall(C, cb, 4, 0, rtdata_str("Primary Display Driver"), rtdata_str("display"), ctx); RET_STD(2, DD_OK); }
DEF(x_DirectDrawEnumerateExA) { uint32_t cb = ARG(0), ctx = ARG(1); gcall(C, cb, 5, 0, rtdata_str("Primary Display Driver"), rtdata_str("display"), ctx, 0); RET_STD(3, DD_OK); }
DEF(x_DirectDrawCreateClipper) { com_setup(); W32(ARG(1), com_new(IF_CLIP, 16)); RET_STD(3, DD_OK); }
DEF(x_GetDXVB) { fprintf(stderr, "[blade] GetDXVB(%x, %x, %x)\n", ARG(0), ARG(1), ARG(2)); RET_C(0); }
#define DDRAW_EXPORTS(dll) {dll, "DirectDrawCreateEx", x_DirectDrawCreateEx}, {dll, "DirectDrawCreate", x_DirectDrawCreate}, \
    {dll, "DirectDrawEnumerateA", x_DirectDrawEnumerateA}, {dll, "DirectDrawEnumerateExA", x_DirectDrawEnumerateExA}, \
    {dll, "DirectDrawCreateClipper", x_DirectDrawCreateClipper}, {dll, "GetDXVB", x_GetDXVB},
