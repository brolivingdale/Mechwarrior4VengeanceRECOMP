/* headless USER32/GDI32 + remaining KERNEL32 for bring-up (included by imports.c).
   Windows are handles with a guest WndProc; messages are delivered by calling the WndProc as guest code. */

#define MAXWIN 64
struct gwin { uint32_t used, proc, style, exstyle, parent, userdata, x, y, w, h, visible; char cls[64], title[128]; };
static struct gwin wins[MAXWIN];
struct gcls { char name[64]; uint32_t proc, icon, cursor, menu, style; };
static int win_dblclks;   /* c484: a window class asked for CS_DBLCLKS (double-click messages) */
static struct gcls classes[32];
static int ncls;
#define HWND_BASE 0x00010000u
static struct gwin *W_(uint32_t h) { uint32_t i = h - HWND_BASE; return (h >= HWND_BASE && i < MAXWIN && wins[i].used) ? &wins[i] : NULL; }
static uint32_t win_send(CPU *C, uint32_t h, uint32_t msg, uint32_t wp, uint32_t lp) {
    struct gwin *w = W_(h); if (!w || !w->proc) return 0;
    uint32_t sp = C->esp, eax = C->eax, ecx = C->ecx, edx = C->edx;
    C->esp -= 16; W32(C->esp, h); W32(C->esp + 4, msg); W32(C->esp + 8, wp); W32(C->esp + 12, lp);
    if (trace_imports) fprintf(stderr, "[win] -> wndproc %08x msg %04x\n", w->proc, msg);
    guest_call(C, w->proc);                  /* stdcall: pops its 4 args */
    uint32_t r = C->eax; C->esp = sp; C->eax = eax; C->ecx = ecx; C->edx = edx; return r;
}
/* message queue */
struct gmsg { uint32_t h, msg, wp, lp, time; };
static struct gmsg mq[256]; static int mq_head, mq_tail;
static uint32_t st_posted;
static void post(uint32_t h, uint32_t m, uint32_t w, uint32_t l) { st_posted++; if (mq_tail - mq_head >= 255) return; struct timespec t_; clock_gettime(CLOCK_MONOTONIC, &t_); mq[mq_tail & 255] = (struct gmsg){h, m, w, l, (uint32_t)(t_.tv_sec * 1000 + t_.tv_nsec / 1000000)}; mq_tail++; }   /* c484: MSG.time */
#include "input.inc"

DEF(u_RegisterClassA) { uint32_t wc = ARG(0); if (ncls >= 32) RET_STD(1, 0);
    struct gcls *c = &classes[ncls]; c->proc = R32(wc + 4); c->icon = R32(wc + 20); c->cursor = R32(wc + 24); c->menu = R32(wc + 32);
    uint32_t nm = R32(wc + 36); snprintf(c->name, 64, "%s", nm >= 0x10000 ? GSTR(nm) : "#atom"); c->style = R32(wc); if (c->style & 8) win_dblclks = 1;
    fprintf(stderr, "[win] RegisterClass %s proc %08x style %x\n", c->name, c->proc, c->style); RET_STD(1, 0xc000 + ncls++); }
DEF(u_CreateWindowExA) { uint32_t cn = ARG(1), tn = ARG(2);
    const char *cname = cn >= 0x10000 ? GSTR(cn) : "#atom"; struct gcls *cls = NULL;
    for (int i = 0; i < ncls; i++) if ((cn < 0x10000 && cn == 0xc000u + i) || (cn >= 0x10000 && !strcasecmp(classes[i].name, cname))) cls = &classes[i];
    int k; for (k = 0; k < MAXWIN && wins[k].used; k++) ; if (k == MAXWIN) RET_STD(12, 0);
    struct gwin *w = &wins[k]; memset(w, 0, sizeof *w); w->used = 1; w->proc = cls ? cls->proc : 0; w->exstyle = ARG(0); w->style = ARG(3);
    w->x = ARG(4); w->y = ARG(5); w->w = ARG(6); w->h = ARG(7); w->parent = ARG(8);
    if (w->x == 0x80000000u) w->x = 0; if (w->y == 0x80000000u) w->y = 0; if (w->w == 0x80000000u) w->w = 800; if (w->h == 0x80000000u) w->h = 600;
    snprintf(w->cls, 64, "%s", cls ? cls->name : cname); snprintf(w->title, 128, "%s", tn ? GSTR(tn) : "");
    uint32_t h = HWND_BASE + k;
    fprintf(stderr, "[win] CreateWindowEx '%s' class %s at %d,%d %dx%d style %x -> %x\n", w->title, w->cls, (int)w->x, (int)w->y, (int)w->w, (int)w->h, w->style, h);
    uint32_t cs = rtdata_alloc(48);   /* CREATESTRUCTA */
    W32(cs, ARG(11)); W32(cs + 4, ARG(10)); W32(cs + 8, ARG(9)); W32(cs + 12, ARG(8)); W32(cs + 16, ARG(7)); W32(cs + 20, ARG(6));
    W32(cs + 24, ARG(5)); W32(cs + 28, ARG(4)); W32(cs + 32, ARG(3)); W32(cs + 36, tn); W32(cs + 40, cn); W32(cs + 44, ARG(0));
    uint32_t ret_esp = C->esp;
    win_send(C, h, 0x0081, 0, cs);      /* WM_NCCREATE */
    if ((int32_t)win_send(C, h, 0x0001, 0, cs) == -1) { w->used = 0; C->esp = ret_esp; RET_STD(12, 0); }   /* WM_CREATE */
    C->esp = ret_esp;
    RET_STD(12, h); }
DEF(u_DestroyWindow) { struct gwin *w = W_(ARG(0)); if (w) { win_send(C, ARG(0), 0x0002, 0, 0); w->used = 0; } RET_STD(1, 1); }
DEF(u_DefWindowProcA) { uint32_t m = ARG(1); RET_STD(4, m == 0x0081 ? 1 : 0); }
DEF(u_ShowWindow) { struct gwin *w = W_(ARG(0)); if (w) w->visible = ARG(1) != 0; RET_STD(2, 1); }
DEF(u_IsWindowVisible) { struct gwin *w = W_(ARG(0)); RET_STD(1, w ? w->visible : 0); }
DEF(u_IsIconic) { RET_STD(1, 0); }
DEF(u_SetWindowPos) { struct gwin *w = W_(ARG(0)); uint32_t fl = ARG(6);
    { static int n; if (n++ < 40) fprintf(stderr, "[win] SetWindowPos(%x, %d,%d %dx%d flags %x)\n", ARG(0), (int)ARG(2), (int)ARG(3), (int)ARG(4), (int)ARG(5), fl); }
    if (w) { if (!(fl & 2)) { w->x = ARG(2); w->y = ARG(3); } if (!(fl & 1)) { w->w = ARG(4); w->h = ARG(5);
        /* c535: the game sizes its main window to the resolution chosen in Options (at start and when it is changed) */
        if (ARG(0) == main_hwnd()) { extern void r_game_mode(int w, int h); r_game_mode((int)ARG(4), (int)ARG(5)); } } } RET_STD(7, 1); }
DEF(u_MoveWindow) { struct gwin *w = W_(ARG(0));
    { static int n; if (n++ < 6) fprintf(stderr, "[win] MoveWindow(%x, %d,%d %dx%d)\n", ARG(0), (int)ARG(1), (int)ARG(2), (int)ARG(3), (int)ARG(4)); }
    if (w) { w->x = ARG(1); w->y = ARG(2); w->w = ARG(3); w->h = ARG(4); } RET_STD(6, 1); }
DEF(u_CloseWindow) { RET_STD(1, 1); }
DEF(u_EnableWindow) { RET_STD(2, 0); }
DEF(u_SetFocus) { RET_STD(1, 0); }
DEF(u_SetForegroundWindow) { RET_STD(1, 1); }
DEF(u_GetForegroundWindow) { for (int i = 0; i < MAXWIN; i++) if (wins[i].used) RET_STD(0, HWND_BASE + i); RET_STD(0, 0); }
DEF(u_GetDesktopWindow) { RET_STD(0, 0x0000fff0); }
DEF(u_GetParent) { struct gwin *w = W_(ARG(0)); RET_STD(1, w ? w->parent : 0); }
DEF(u_GetWindowLongA) { struct gwin *w = W_(ARG(0)); int32_t i = (int32_t)ARG(1); if (!w) RET_STD(2, 0);
    RET_STD(2, i == -4 ? w->proc : i == -16 ? w->style : i == -20 ? w->exstyle : i == -21 ? w->userdata : 0); }
DEF(u_SetWindowLongA) { struct gwin *w = W_(ARG(0)); int32_t i = (int32_t)ARG(1); uint32_t v = ARG(2), old = 0; if (!w) RET_STD(3, 0);
    if (i == -4) { old = w->proc; w->proc = v; } else if (i == -16) { old = w->style; w->style = v; } else if (i == -20) { old = w->exstyle; w->exstyle = v; }
    else if (i == -21) { old = w->userdata; w->userdata = v; } RET_STD(3, old); }
DEF(u_GetWindowRect) { struct gwin *w = W_(ARG(0)); uint32_t r = ARG(1);
    { static int n; if (n++ < 6 && w) fprintf(stderr, "[win] GetWindowRect(%x) -> %d,%d %dx%d\n", ARG(0), (int)w->x, (int)w->y, (int)w->w, (int)w->h); }
    if (!w) { int dw, dh; r_desktop(&dw, &dh); W32(r, 0); W32(r + 4, 0); W32(r + 8, dw); W32(r + 12, dh); RET_STD(2, 1); }
    W32(r, w->x); W32(r + 4, w->y); W32(r + 8, w->x + w->w); W32(r + 12, w->y + w->h); RET_STD(2, 1); }
DEF(u_AdjustWindowRect) { RET_STD(3, 1); }
/* screen coordinates = client coordinates + the game window's origin, so every way the game converts the cursor agrees */
static void win_origin(int32_t *x, int32_t *y) { *x = 0; *y = 0; uint32_t h = main_hwnd(); struct gwin *w = W_(h);
    if (w) { *x = (int32_t)w->x; *y = (int32_t)w->y; if (*x < -10000 || *x > 10000) *x = 0; if (*y < -10000 || *y > 10000) *y = 0; } }
DEF(u_ClientToScreen) { int32_t ox, oy; win_origin(&ox, &oy); uint32_t p = ARG(1);
    { static int n; if (n++ < 4) fprintf(stderr, "[win] ClientToScreen(%x, %d,%d) origin %d,%d\n", ARG(0), (int)R32(p), (int)R32(p + 4), ox, oy); }
    W32(p, R32(p) + ox); W32(p + 4, R32(p + 4) + oy); RET_STD(2, 1); }
DEF(u_GetWindowPlacement) { uint32_t p = ARG(1); memset(GP(p) + 4, 0, 40); W32(p + 8, 1); RET_STD(2, 1); }
DEF(u_SetWindowPlacement) { RET_STD(2, 1); }
DEF(u_GetWindowTextA) { struct gwin *w = W_(ARG(0)); if (!w || !ARG(2)) RET_STD(3, 0); snprintf(GSTR(ARG(1)), ARG(2), "%s", w->title); RET_STD(3, strlen(GSTR(ARG(1)))); }
DEF(u_SetWindowTextA) { struct gwin *w = W_(ARG(0)); if (w) snprintf(w->title, 128, "%s", GSTR(ARG(1))); RET_STD(2, 1); }
DEF(u_EnumWindows) { RET_STD(2, 1); }
DEF(u_UpdateWindow) { RET_STD(1, 1); }
DEF(u_ValidateRect) { RET_STD(2, 1); }
DEF(u_BeginPaint) { memset(GP(ARG(1)), 0, 64); RET_STD(2, 0x00020001); }
DEF(u_EndPaint) { RET_STD(2, 1); }
DEF(u_GetDC) { RET_STD(1, 0x00020001); }
DEF(u_ReleaseDC) { RET_STD(2, 1); }
DEF(u_LoadCursorA) { RET_STD(2, 0x00030001); }
DEF(u_LoadIconA) { RET_STD(2, 0x00030002); }
DEF(u_SetCursor) { RET_STD(1, 0x00030001); }
DEF(u_GetCursor) { RET_STD(0, 0x00030001); }
DEF(u_DestroyIcon) { RET_STD(1, 1); }
/* the game resizes its window to the desktop (1920x1080) while drawing 800x600: report the cursor in the window's own size */
static void cursor_screen(int32_t *x, int32_t *y) {
    int32_t ox, oy; win_origin(&ox, &oy); struct gwin *gw = W_(main_hwnd()); int rw = r_width(), rh = r_height();
    int32_t cx = in_mx_x, cy = in_mx_y;
    if (gw && rw > 0 && rh > 0 && gw->w > 0 && gw->h > 0) { cx = (int32_t)((int64_t)in_mx_x * (int32_t)gw->w / rw); cy = (int32_t)((int64_t)in_mx_y * (int32_t)gw->h / rh); }
    *x = cx + ox; *y = cy + oy;
}
DEF(u_GetCursorPos) { st_in_cursor++; input_poll(); int32_t x, y; cursor_screen(&x, &y); W32(ARG(0), x); W32(ARG(0) + 4, y); RET_STD(1, 1); }
DEF(u_SetCursorPos) { RET_STD(2, 1); }
DEF(u_ClipCursor) { RET_STD(1, 1); }
DEF(u_GetMessagePos) { int32_t x, y; cursor_screen(&x, &y); RET_STD(0, ((uint32_t)y << 16) | ((uint32_t)x & 0xffff)); }
DEF(u_SetTimer) { RET_STD(4, ARG(1) ? ARG(1) : 1); }
DEF(u_KillTimer) { RET_STD(2, 1); }
DEF(u_GetKeyboardLayout) { RET_STD(1, 0x04090409); }
DEF(u_MapVirtualKeyA) { RET_STD(2, r_map_vk(ARG(0), ARG(1))); }
DEF(u_GetKeyNameTextA) { int n = (int)ARG(2); if (n <= 0) RET_STD(3, 0); char b[256]; int r = r_key_name((long)ARG(0), b, n < 256 ? n : 256); if (r < 0) r = 0; b[r < 255 ? r : 255] = 0; memcpy(GP(ARG(1)), b, r + 1); RET_STD(3, r); }
DEF(u_OemToCharA) { if (ARG(0) != ARG(1)) strcpy(GSTR(ARG(1)), GSTR(ARG(0))); RET_STD(2, 1); }
DEF(u_CharToOemA) { if (ARG(0) != ARG(1)) strcpy(GSTR(ARG(1)), GSTR(ARG(0))); RET_STD(2, 1); }
static int quit_posted;
DEF(u_PostQuitMessage) { quit_posted = 1; post(0, 0x0012, ARG(0), 0); RET_STD(1, 0); }
static uint32_t frames;
DEF(u_PeekMessageA) { uint32_t m = ARG(0), rm = ARG(4);
    frames++; input_poll();
    if (mq_head != mq_tail) { struct gmsg g = mq[mq_head & 255]; if (rm & 1) mq_head++;
        W32(m, g.h); W32(m + 4, g.msg); W32(m + 8, g.wp); W32(m + 12, g.lp); W32(m + 16, g.time); { int32_t x_, y_; cursor_screen(&x_, &y_); W32(m + 20, (uint32_t)x_); W32(m + 24, (uint32_t)y_); } RET_STD(5, 1); }   /* c484: time and pt filled */
    RET_STD(5, 0); }
DEF(u_WaitMessage) { RET_STD(0, 1); }
DEF(u_TranslateMessage) { RET_STD(1, 0); }
DEF(u_DispatchMessageA) { uint32_t m = ARG(0); uint32_t r = win_send(C, R32(m), R32(m + 4), R32(m + 8), R32(m + 12)); RET_STD(1, r); }
DEF(u_SendMessageA) { uint32_t r = win_send(C, ARG(0), ARG(1), ARG(2), ARG(3)); RET_STD(4, r); }
DEF(u_IsDialogMessageA) { RET_STD(2, 0); }
/* dialogs / menus / clipboard: not available headless */
DEF(u_DialogBoxParamA) { fprintf(stderr, "[win] DialogBoxParamA(template %x) -> -1\n", ARG(1)); RET_STD(5, 0xffffffffu); }
DEF(u_DialogBoxIndirectParamA) { RET_STD(5, 0xffffffffu); }
DEF(u_CreateDialogParamA) { RET_STD(5, 0); }
DEF(u_EndDialog) { RET_STD(2, 1); }
DEF(u_GetDlgItem) { RET_STD(2, 0); }
DEF(u_GetDlgItemInt) { if (ARG(2)) W32(ARG(2), 0); RET_STD(4, 0); }
DEF(u_SetDlgItemInt) { RET_STD(4, 1); }
DEF(u_GetDlgItemTextA) { if (ARG(3)) W8(ARG(2), 0); RET_STD(4, 0); }
DEF(u_SetDlgItemTextA) { RET_STD(3, 1); }
DEF(u_SendDlgItemMessageA) { RET_STD(5, 0); }
DEF(u_LoadMenuA) { RET_STD(2, 0x00040001); }
DEF(u_CreatePopupMenu) { RET_STD(0, 0x00040002); }
DEF(u_GetSubMenu) { RET_STD(2, 0x00040003); }
DEF(u_DestroyMenu) { RET_STD(1, 1); }
DEF(u_EnableMenuItem) { RET_STD(3, 0); }
DEF(u_InsertMenuItemA) { RET_STD(4, 1); }
DEF(u_TrackPopupMenu) { RET_STD(7, 0); }
DEF(u_OpenClipboard) { RET_STD(1, 0); }
DEF(u_CloseClipboard) { RET_STD(0, 1); }
DEF(u_EmptyClipboard) { RET_STD(0, 1); }
DEF(u_GetClipboardData) { RET_STD(1, 0); }
DEF(u_SetClipboardData) { RET_STD(2, 0); }
DEF(u_IsClipboardFormatAvailable) { RET_STD(1, 0); }

/* GDI: the game renders its font textures with GDI (CreateFontIndirect / DrawText into a DirectDraw surface DC).
   Text calls go to real GDI through the platform layer (r_gdi_*); DC handles 0x0003xxxx wrap a host memory DC,
   any other DC (window/screen) maps to a scratch DC for metrics. Font handles 0x0006xxxx. */
typedef struct { int used, host; uint32_t surf, font, tcol, bcol, bkmode; } GuestDC;
static GuestDC gdcs[64];
static GuestDC gdc_scratch = {1, 0, 0, 0, 0, 0xffffff, 2};
static GuestDC *gdc_of(uint32_t h) { if ((h >> 16) == 3 && (h & 0xffff) < 64 && gdcs[h & 0xffff].used) return &gdcs[h & 0xffff]; return &gdc_scratch; }
static uint32_t gdi_dc_wrap(int host, uint32_t surf) {
    for (int k = 1; k < 64; k++) if (!gdcs[k].used) { gdcs[k] = (GuestDC){1, host, surf, 0, 0, 0xffffff, 2}; return 0x00030000u | k; }
    return 0;
}
static int gdi_dc_unwrap(uint32_t h) { if ((h >> 16) != 3) return 0; GuestDC *g = gdc_of(h); if (g == &gdc_scratch) return 0; g->used = 0; return g->host; }
static int gdi_font_id(uint32_t f) { if ((f >> 16) == 6) return (int)(f & 0xffff); if ((f >> 16) == 5 && (f & 0xffff) >= 10 && (f & 0xffff) <= 17) return r_gdi_stock_font((int)(f & 0xffff)); return 0; }
DEF(g_GetDeviceCaps) { uint32_t i = ARG(1); int dw, dh; r_desktop(&dw, &dh); RET_STD(2, i == 8 ? (uint32_t)dw : i == 10 ? (uint32_t)dh : i == 12 ? 32 : i == 88 || i == 90 ? 96 : 0); }
DEF(g_GetStockObject) { RET_STD(1, 0x00050000 | ARG(0)); }
DEF(g_SelectObject) { GuestDC *g = gdc_of(ARG(0)); uint32_t o = ARG(1);
    if ((o >> 16) == 6 || ((o >> 16) == 5 && (o & 0xffff) >= 10 && (o & 0xffff) <= 17)) {
        uint32_t prev = g->font ? g->font : 0x0005000du; g->font = o; r_gdi_select_font(g->host, gdi_font_id(o)); RET_STD(2, prev); }
    RET_STD(2, 0x00050001); }
DEF(g_DeleteObject) { uint32_t o = ARG(0); if ((o >> 16) == 6) r_gdi_font_free((int)(o & 0xffff)); RET_STD(1, 1); }
DEF(g_SetBkMode) { GuestDC *g = gdc_of(ARG(0)); uint32_t p = g->bkmode; g->bkmode = ARG(1); r_gdi_set(g->host, 2, ARG(1)); RET_STD(2, p); }
DEF(g_SetBkColor) { GuestDC *g = gdc_of(ARG(0)); uint32_t p = g->bcol; g->bcol = ARG(1); r_gdi_set(g->host, 1, ARG(1)); RET_STD(2, p); }
DEF(g_SetTextColor) { GuestDC *g = gdc_of(ARG(0)); uint32_t p = g->tcol; g->tcol = ARG(1); r_gdi_set(g->host, 0, ARG(1)); RET_STD(2, p); }
DEF(g_SetStretchBltMode) { RET_STD(2, 1); }
DEF(g_CreateFontIndirectA) { int id = r_gdi_font(GP(ARG(0)));
    { static int n; if (n++ < 12) fprintf(stderr, "[gdi] CreateFont '%s' height %d weight %d -> %d\n", GSTR(ARG(0) + 28), (int)R32(ARG(0)), (int)R32(ARG(0) + 16), id); }
    RET_STD(1, id ? 0x00060000u | id : 0x00050010u); }
DEF(g_GetCharABCWidthsA) { uint32_t f = ARG(1), l = ARG(2), p = ARG(3); GuestDC *g = gdc_of(ARG(0));
    if (l >= f && l - f <= 1024) { static int32_t abc[3 * 1025]; if (r_gdi_abc(g->host, f, l, abc)) { memcpy(GP(p), abc, (size_t)(l - f + 1) * 12); RET_STD(4, 1); } }
    for (uint32_t c = f; c <= l; c++, p += 12) { W32(p, 0); W32(p + 4, 8); W32(p + 8, 0); } RET_STD(4, 1); }
DEF(g_BitBlt) { r_gdi_blt(gdc_of(ARG(0))->host, (int)ARG(1), (int)ARG(2), (int)ARG(3), (int)ARG(4), gdc_of(ARG(5))->host, (int)ARG(6), (int)ARG(7), (int)ARG(3), (int)ARG(4), ARG(8)); RET_STD(9, 1); }
DEF(g_StretchBlt) { r_gdi_blt(gdc_of(ARG(0))->host, (int)ARG(1), (int)ARG(2), (int)ARG(3), (int)ARG(4), gdc_of(ARG(5))->host, (int)ARG(6), (int)ARG(7), (int)ARG(8), (int)ARG(9), ARG(10)); RET_STD(11, 1); }

DEF(u_DrawTextA) { uint32_t s = ARG(1), rc = ARG(3); int n = (int)ARG(2); char buf[4096];
    if (n < 0) n = (int)strlen(GSTR(s)); if (n > 4095) n = 4095; memcpy(buf, GP(s), n); buf[n] = 0;
    int32_t r[4]; memcpy(r, GP(rc), 16); int h = r_gdi_draw_text(gdc_of(ARG(0))->host, buf, n, r, ARG(4));
    { static int c; if (c++ < 6) fprintf(stderr, "[gdi] DrawText \"%.40s\" fmt %x -> %d\n", buf, ARG(4), h); }
    if (!h) RET_STD(5, 16);
    if (ARG(4) & 0x400) memcpy(GP(rc), r, 16);   /* DT_CALCRECT */
    RET_STD(5, h); }

/* KERNEL32 rest */
DEF(k_DuplicateHandle) { if (ARG(3)) W32(ARG(3), next_handle++); RET_STD(7, 1); }
DEF(k_GetThreadContext) { RET_STD(2, 0); }
DEF(k_SetThreadContext) { RET_STD(2, 0); }
DEF(k_GetExitCodeProcess) { W32(ARG(1), 0); RET_STD(2, 1); }
DEF(k_CreateProcessA) { RET_STD(10, 0); }
DEF(k_GetTempPathA) { snprintf(GSTR(ARG(1)), ARG(0), "C:\\MW4\\temp\\"); RET_STD(2, 12); }
DEF(k_GetTempFileNameA) { static int n; snprintf(GSTR(ARG(3)), 260, "%s\\tmp%04x.tmp", GSTR(ARG(0)), ++n); RET_STD(4, n); }
DEF(k_MoveFileA) { char a[1024]; strcpy(a, host_path(GSTR(ARG(0)))); RET_STD(2, rename(a, host_path(GSTR(ARG(1)))) == 0); }
DEF(k_RemoveDirectoryA) { RET_STD(1, rmdir(host_path(GSTR(ARG(0)))) == 0); }
/* c586: real file times (the campaign save list is sorted by them: with every time 0 / the same, leaving the mechlab
   loaded the FIRST save on disk instead of the newest - "the game resets to the first save over and over").
   FindFirstFile / FindNextFile fill the WIN32_FIND_DATA times (imports.c), GetFileTime reads the open file's times,
   FileTimeToLocalFileTime / FileTimeToSystemTime / GetDateFormat / GetTimeFormat convert properly. */
static int64_t wt_days(int y, unsigned m, unsigned d) { y -= m <= 2; int64_t era = (y >= 0 ? y : y - 399) / 400; unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1; unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy; return era * 146097 + (int64_t)doe - 719468; }
static int64_t wt_local_offset(int64_t t) {   /* local time - UTC, seconds, at unix time t */
    time_t tt = (time_t)t; struct tm *m = localtime(&tt); if (!m) return 0;
    int64_t as_utc = wt_days(m->tm_year + 1900, (unsigned)m->tm_mon + 1, (unsigned)m->tm_mday) * 86400 + m->tm_hour * 3600 + m->tm_min * 60 + m->tm_sec;
    return as_utc - t; }
static uint64_t wt_ft(int64_t unix_s) { return (uint64_t)(unix_s + 11644473600LL) * 10000000ULL; }
static int64_t wt_unix(uint64_t ft) { return (int64_t)(ft / 10000000ULL) - 11644473600LL; }
uint64_t host_filetime(time_t t) { return wt_ft((int64_t)t); }
DEF(k_GetFileTime) { FILE *f = getf(ARG(0)); uint64_t c = 132000000000000000ull, a = c, w = c;
    if (f) { struct stat st; if (!fstat(fileno(f), &st)) { w = wt_ft((int64_t)st.st_mtime); a = wt_ft((int64_t)st.st_atime); c = wt_ft((int64_t)st.st_ctime); } }
    if (ARG(1)) W64(ARG(1), c); if (ARG(2)) W64(ARG(2), a); if (ARG(3)) W64(ARG(3), w); RET_STD(4, f ? 1 : 0); }
DEF(k_FileTimeToLocalFileTime) { uint64_t ft = R64(ARG(0)); W64(ARG(1), ft + (uint64_t)(wt_local_offset(wt_unix(ft)) * 10000000LL)); RET_STD(2, 1); }
static void wt_systime(uint32_t p, uint64_t ft) {   /* SYSTEMTIME from a FILETIME, no time zone change */
    int64_t s = (int64_t)(ft / 10000000ULL) - 11644473600LL, days = s >= 0 ? s / 86400 : -((-s + 86399) / 86400), sec = s - days * 86400;
    int64_t z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097; unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365; int y = (int)(yoe + era * 400); unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153, d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9; y += m <= 2;
    W16(p, (uint16_t)y); W16(p + 2, (uint16_t)m); W16(p + 4, (uint16_t)((days % 7 + 11) % 7)); W16(p + 6, (uint16_t)d);
    W16(p + 8, (uint16_t)(sec / 3600)); W16(p + 10, (uint16_t)(sec / 60 % 60)); W16(p + 12, (uint16_t)(sec % 60)); W16(p + 14, (uint16_t)(ft / 10000ULL % 1000ULL)); }
DEF(k_FileTimeToSystemTime) { wt_systime(ARG(1), R64(ARG(0))); RET_STD(2, 1); }
DEF(k_GetDateFormatA) { uint32_t st = ARG(2); char s[32];
    if (st) { snprintf(s, sizeof s, "%02u/%02u/%04u", R16(st + 2), R16(st + 6), R16(st)); }
    else { int64_t t = (int64_t)time(0) + wt_local_offset((int64_t)time(0)); time_t tt = (time_t)t; struct tm *m = gmtime(&tt); snprintf(s, sizeof s, "%02d/%02d/%04d", m ? m->tm_mon + 1 : 1, m ? m->tm_mday : 1, m ? m->tm_year + 1900 : 2026); }
    uint32_t n = (uint32_t)strlen(s) + 1; if (ARG(5)) { if (ARG(5) < n) { last_error = 122; RET_STD(6, 0); } memcpy(GSTR(ARG(4)), s, n); } RET_STD(6, n); }
DEF(k_GetTimeFormatA) { uint32_t st = ARG(2); char s[32];
    if (st) snprintf(s, sizeof s, "%02u:%02u:%02u", R16(st + 8), R16(st + 10), R16(st + 12));
    else { int64_t t = (int64_t)time(0) + wt_local_offset((int64_t)time(0)); time_t tt = (time_t)t; struct tm *m = gmtime(&tt); snprintf(s, sizeof s, "%02d:%02d:%02d", m ? m->tm_hour : 12, m ? m->tm_min : 0, m ? m->tm_sec : 0); }
    uint32_t n = (uint32_t)strlen(s) + 1; if (ARG(5)) { if (ARG(5) < n) { last_error = 122; RET_STD(6, 0); } memcpy(GSTR(ARG(4)), s, n); } RET_STD(6, n); }
DEF(k_GetNumberFormatA) { if (ARG(5)) snprintf(GSTR(ARG(4)), ARG(5), "%s", GSTR(ARG(2))); RET_STD(6, strlen(GSTR(ARG(2))) + 1); }
DEF(k_GetStringTypeExA) { uint32_t s = ARG(2), n = ARG(3), o = ARG(4); if ((int32_t)n < 0) n = strlen(GSTR(s));
    for (uint32_t i = 0; i < n; i++) { int c = R8(s + i); W16(o + 2 * i, (isupper(c) ? 1 : 0) | (islower(c) ? 2 : 0) | (isdigit(c) ? 4 : 0) | (isspace(c) ? 8 : 0) | (ispunct(c) ? 16 : 0) | (isalpha(c) ? 0x100 : 0)); }
    RET_STD(5, 1); }
DEF(k_GetProfileStringA) { snprintf(GSTR(ARG(3)), ARG(4), "%s", ARG(2) ? GSTR(ARG(2)) : ""); RET_STD(5, strlen(GSTR(ARG(3)))); }
DEF(k_DeviceIoControl) { RET_STD(8, 0); }
DEF(k_FormatMessageA) { if (ARG(5)) snprintf(GSTR(ARG(4)), ARG(5), "error %u", ARG(2)); RET_STD(7, strlen(GSTR(ARG(4)))); }
DEF(k_CreateFileMappingA) { RET_STD(6, 0); }
DEF(k_MapViewOfFile) { RET_STD(5, 0); }
DEF(k_UnmapViewOfFile) { RET_STD(1, 1); }
/* resources of the EXE itself: not parsed yet */
DEF(a_OpenProcessToken) { RET_STD(3, 0); }
DEF(a_OpenThreadToken) { RET_STD(4, 0); }
DEF(a_GetTokenInformation) { RET_STD(5, 0); }
DEF(a_LookupAccountSidA) { RET_STD(7, 0); }
DEF(v_GetFileVersionInfoSizeA) { RET_STD(2, 0); }
DEF(v_GetFileVersionInfoA) { RET_STD(4, 0); }
DEF(v_VerQueryValueA) { RET_STD(4, 0); }
DEF(w_timeGetDevCaps) { W32(ARG(0), 1); W32(ARG(0) + 4, 1000000); RET_STD(2, 0); }
DEF(w_timeGetSystemTime) { RET_STD(2, 0); }
DEF(s_ShellExecuteA) { RET_STD(6, 2); }
DEF(o_CLSIDFromString) { RET_STD(2, 0x800401f3u); }
/* audio compression manager: decodes MS ADPCM (tag 2) and IMA ADPCM (tag 0x11) to 16-bit PCM; other formats give silence */
typedef struct { int used, tag, ch, align, spb; int16_t coef[32][2]; int ncoef; } AcmStream;
static AcmStream acm_s[32];
static void acm_pcm_from(uint32_t src, uint32_t dst, uint32_t cb) {   /* write a 16-bit PCM format matching src into dst */
    uint32_t ch = R16(src + 2) ? R16(src + 2) : 1, rate = R32(src + 4);
    W16(dst, 1); W16(dst + 2, ch); W32(dst + 4, rate); W32(dst + 8, rate * ch * 2); W16(dst + 12, ch * 2); W16(dst + 14, 16);
    if (cb >= 18) W16(dst + 16, 0);
}
static uint32_t acm_out_size(AcmStream *a, uint32_t in) {   /* PCM bytes produced from `in` source bytes */
    if (a->tag == 1 || a->align <= 0 || a->spb <= 0) return in * (a->tag == 1 ? 1 : 4);
    return (in / a->align) * a->spb * a->ch * 2;
}
DEF(m_acmFormatSuggest) { uint32_t src = ARG(1), dst = ARG(2), cb = ARG(3);
    acm_pcm_from(src, dst, cb); RET_STD(5, 0); }
DEF(m_acmStreamOpen) { uint32_t phas = ARG(0), src = ARG(2), fl = ARG(7);
    if (fl & 1) RET_STD(8, 0);                                   /* ACM_STREAMOPENF_QUERY */
    int k; for (k = 0; k < 32 && acm_s[k].used; k++) ; if (k == 32) RET_STD(8, 7);   /* MMSYSERR_NOMEM */
    AcmStream *a = &acm_s[k]; memset(a, 0, sizeof *a); a->used = 1;
    a->tag = R16(src); a->ch = R16(src + 2) ? R16(src + 2) : 1; a->align = R16(src + 12);
    uint32_t extra = R16(src + 16);
    if (a->tag == 2 && extra >= 4) { a->spb = R16(src + 18); a->ncoef = R16(src + 20); if (a->ncoef > 32) a->ncoef = 32;
        for (int i = 0; i < a->ncoef; i++) { a->coef[i][0] = (int16_t)R16(src + 22 + 4 * i); a->coef[i][1] = (int16_t)R16(src + 24 + 4 * i); } }
    else if (a->tag == 0x11 && extra >= 2) a->spb = R16(src + 18);
    else if (a->align > 0) a->spb = a->tag == 2 ? (a->align - 7 * a->ch) * 2 / a->ch + 2 : (a->align - 4 * a->ch) * 2 / a->ch + 1;
    { static int n; if (n++ < 4) fprintf(stderr, "[acm] stream open: format %u, %u ch, block %u, %u samples/block\n", a->tag, a->ch, a->align, a->spb); }
    if (phas) W32(phas, 0x7a000000u + k); RET_STD(8, 0); }
static AcmStream *acm_get(uint32_t h) { uint32_t k = h - 0x7a000000u; return k < 32 && acm_s[k].used ? &acm_s[k] : 0; }
DEF(m_acmStreamClose) { AcmStream *a = acm_get(ARG(0)); if (a) a->used = 0; RET_STD(2, 0); }
DEF(m_acmStreamSize) { AcmStream *a = acm_get(ARG(0)); uint32_t in = ARG(1), out = ARG(2), fl = ARG(3);
    if (!a) RET_STD(4, 5);                                       /* MMSYSERR_INVALHANDLE */
    uint32_t r;
    if (fl & 1) {                                                /* ACM_STREAMSIZEF_DESTINATION: source bytes needed for `in` PCM bytes */
        uint32_t per = acm_out_size(a, a->align > 0 ? a->align : 1);
        r = a->tag == 1 ? in : (per ? (in / per) * (a->align > 0 ? a->align : 1) : 0);
    } else r = acm_out_size(a, in);
    W32(out, r); RET_STD(4, r ? 0 : 0x200); }
static const int ima_step[89] = {7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,13899,15289,16818,18500,20350,22385,24623,27086,29794,32767};
static const int ima_idx[16] = {-1,-1,-1,-1,2,4,6,8,-1,-1,-1,-1,2,4,6,8};
static int16_t clamp16(int v) { return v < -32768 ? -32768 : v > 32767 ? 32767 : (int16_t)v; }
static uint32_t acm_block(AcmStream *a, const uint8_t *s, int16_t *o) {   /* decode one block, returns samples per channel */
    int ch = a->ch > 2 ? 2 : a->ch, n = a->spb;
    if (a->tag == 2) {
        static const int adapt[16] = {230,230,230,230,307,409,512,614,768,614,512,409,307,230,230,230};
        int pred[2], delta[2], s1[2], s2[2]; const uint8_t *p = s;
        for (int c = 0; c < ch; c++) { pred[c] = *p++; if (pred[c] >= a->ncoef) pred[c] = 0; }
        for (int c = 0; c < ch; c++) { delta[c] = (int16_t)(p[0] | p[1] << 8); p += 2; }
        for (int c = 0; c < ch; c++) { s1[c] = (int16_t)(p[0] | p[1] << 8); p += 2; }
        for (int c = 0; c < ch; c++) { s2[c] = (int16_t)(p[0] | p[1] << 8); p += 2; }
        for (int c = 0; c < ch; c++) o[c] = (int16_t)s2[c];
        for (int c = 0; c < ch; c++) o[ch + c] = (int16_t)s1[c];
        int k = 2 * ch, total = n * ch;
        for (; k < total; k++) {
            int nib = (k & 1) == 0 ? (*p >> 4) : (*p++ & 15), c = k % ch;
            int sn = nib & 8 ? nib - 16 : nib;
            int pr = (s1[c] * a->coef[pred[c]][0] + s2[c] * a->coef[pred[c]][1]) / 256 + sn * delta[c];
            int16_t v = clamp16(pr); s2[c] = s1[c]; s1[c] = v; o[k] = v;
            delta[c] = adapt[nib] * delta[c] / 256; if (delta[c] < 16) delta[c] = 16;
        }
        return n;
    }
    if (a->tag == 0x11) {
        int pv[2], ix[2]; const uint8_t *p = s;
        for (int c = 0; c < ch; c++) { pv[c] = (int16_t)(p[0] | p[1] << 8); ix[c] = p[2] > 88 ? 88 : p[2]; p += 4; o[c] = (int16_t)pv[c]; }
        for (int done = 1; done < n; done += 8)                 /* 8 samples per 4-byte group, channels interleaved by group */
            for (int c = 0; c < ch; c++) {
                for (int j = 0; j < 8; j++) {
                    int nib = (p[j >> 1] >> ((j & 1) * 4)) & 15, st = ima_step[ix[c]], d = st >> 3;
                    if (nib & 4) d += st; if (nib & 2) d += st >> 1; if (nib & 1) d += st >> 2;
                    pv[c] = clamp16(nib & 8 ? pv[c] - d : pv[c] + d); ix[c] += ima_idx[nib]; ix[c] = ix[c] < 0 ? 0 : ix[c] > 88 ? 88 : ix[c];
                    if (done + j < n) o[(done + j) * ch + c] = (int16_t)pv[c];
                }
                p += 4;
            }
        return n;
    }
    memset(o, 0, (size_t)n * ch * 2); return n;
}
DEF(m_acmStreamConvert) { AcmStream *a = acm_get(ARG(0)); uint32_t h = ARG(1);
    if (!a) RET_STD(3, 5);
    uint32_t src = R32(h + 12), sl = R32(h + 16), dst = R32(h + 28), dl = R32(h + 32), used = 0, made = 0;
    if (a->tag == 1) { uint32_t n = sl < dl ? sl : dl; memcpy(GP(dst), GP(src), n); used = made = n; }
    else if (a->align > 0 && a->spb > 0) {
        uint32_t per = (uint32_t)a->spb * a->ch * 2; static int16_t tmp[65536];
        while (used + (uint32_t)a->align <= sl && made + per <= dl && per <= sizeof tmp) {
            acm_block(a, GP(src + used), tmp); memcpy(GP(dst + made), tmp, per); used += a->align; made += per;
        }
    }
    W32(h + 20, used); W32(h + 36, made); W32(h + 4, R32(h + 4) | 0x10000);   /* ACMSTREAMHEADER_STATUSF_DONE */
    RET_STD(3, 0); }
DEF(m_acmStreamPrepareHeader) { W32(ARG(1) + 4, R32(ARG(1) + 4) | 0x20000); RET_STD(3, 0); }
DEF(m_acmStreamUnprepareHeader) { W32(ARG(1) + 4, R32(ARG(1) + 4) & ~0x20000u); RET_STD(3, 0); }
/* WSOCK32 by ordinal: report "network down" */
DEF(ws_fail_std1) { RET_STD(1, 0xffffffffu); }
DEF(ws_WSAStartup) { RET_STD(2, 10091); }      /* #115 WSASYSNOTREADY */
DEF(ws_WSACleanup) { RET_STD(0, 0); }         /* #116 */
DEF(ws_WSAGetLastError) { RET_STD(0, 10050); }  /* #111 WSAENETDOWN */

#define WIN_TABLE \
    U(RegisterClassA), U(CreateWindowExA), U(DestroyWindow), U(DefWindowProcA), U(ShowWindow), U(IsWindowVisible), U(IsIconic), U(SetWindowPos), \
    U(MoveWindow), U(CloseWindow), U(EnableWindow), U(SetFocus), U(SetForegroundWindow), U(GetForegroundWindow), U(GetDesktopWindow), U(GetParent), \
    U(GetWindowLongA), U(SetWindowLongA), U(GetWindowRect), U(AdjustWindowRect), U(ClientToScreen), U(GetWindowPlacement), U(SetWindowPlacement), \
    U(GetWindowTextA), U(SetWindowTextA), U(EnumWindows), U(UpdateWindow), U(ValidateRect), U(BeginPaint), U(EndPaint), U(GetDC), U(ReleaseDC), \
    U(LoadCursorA), U(LoadIconA), U(SetCursor), U(GetCursor), U(DestroyIcon), U(GetCursorPos), U(SetCursorPos), U(ClipCursor), U(GetMessagePos), \
    U(SetTimer), U(KillTimer), U(GetKeyboardLayout), U(MapVirtualKeyA), U(GetKeyNameTextA), U(OemToCharA), U(CharToOemA), U(DrawTextA), \
    U(PostQuitMessage), U(PeekMessageA), U(WaitMessage), U(TranslateMessage), U(DispatchMessageA), U(SendMessageA), U(IsDialogMessageA), \
    U(DialogBoxParamA), U(DialogBoxIndirectParamA), U(CreateDialogParamA), U(EndDialog), U(GetDlgItem), U(GetDlgItemInt), U(SetDlgItemInt), \
    U(GetDlgItemTextA), U(SetDlgItemTextA), U(SendDlgItemMessageA), U(LoadMenuA), U(CreatePopupMenu), U(GetSubMenu), U(DestroyMenu), \
    U(EnableMenuItem), U(InsertMenuItemA), U(TrackPopupMenu), U(OpenClipboard), U(CloseClipboard), U(EmptyClipboard), U(GetClipboardData), \
    U(SetClipboardData), U(IsClipboardFormatAvailable), \
    {"GetDeviceCaps", g_GetDeviceCaps}, {"GetStockObject", g_GetStockObject}, {"SelectObject", g_SelectObject}, {"DeleteObject", g_DeleteObject}, \
    {"SetBkMode", g_SetBkMode}, {"SetBkColor", g_SetBkColor}, {"SetTextColor", g_SetTextColor}, {"SetStretchBltMode", g_SetStretchBltMode}, \
    {"CreateFontIndirectA", g_CreateFontIndirectA}, {"GetCharABCWidthsA", g_GetCharABCWidthsA}, {"BitBlt", g_BitBlt}, {"StretchBlt", g_StretchBlt}, \
    K(DuplicateHandle), K(CreateThread), K(ResumeThread), K(SuspendThread), K(ExitThread), K(GetThreadContext), K(SetThreadContext), \
    K(WaitForMultipleObjects), K(GetExitCodeProcess), K(CreateProcessA), K(GetTempPathA), K(GetTempFileNameA), K(MoveFileA), K(RemoveDirectoryA), \
    K(GetFileTime), K(FileTimeToLocalFileTime), K(FileTimeToSystemTime), K(GetDateFormatA), K(GetTimeFormatA), K(GetNumberFormatA), \
    K(GetStringTypeExA), K(GetProfileStringA), K(DeviceIoControl), K(FormatMessageA), K(CreateFileMappingA), K(MapViewOfFile), K(UnmapViewOfFile), \
    K(FindResourceA), K(LoadResource), K(SizeofResource), K(FreeResource), K(EnumResourceNamesA), \
    A(OpenProcessToken), A(OpenThreadToken), A(GetTokenInformation), A(LookupAccountSidA), \
    {"GetFileVersionInfoSizeA", v_GetFileVersionInfoSizeA}, {"GetFileVersionInfoA", v_GetFileVersionInfoA}, {"VerQueryValueA", v_VerQueryValueA}, \
    {"timeGetDevCaps", w_timeGetDevCaps}, {"timeGetSystemTime", w_timeGetSystemTime}, {"ShellExecuteA", s_ShellExecuteA}, \
    {"CLSIDFromString", o_CLSIDFromString}, {"acmStreamOpen", m_acmStreamOpen}, {"acmStreamClose", m_acmStreamClose}, \
    {"acmStreamSize", m_acmStreamSize}, {"acmStreamConvert", m_acmStreamConvert}, {"acmStreamPrepareHeader", m_acmStreamPrepareHeader}, \
    {"acmStreamUnprepareHeader", m_acmStreamUnprepareHeader}, {"acmFormatSuggest", m_acmFormatSuggest}, \
    {"#115", ws_WSAStartup}, {"#116", ws_WSACleanup}, {"#111", ws_WSAGetLastError},
