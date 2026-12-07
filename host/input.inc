/* Input hub: events from the native window (render.h r_next_event) become
   - window messages for the game's window (WM_KEY*, WM_CHAR, WM_MOUSE*),
   - the key / button / cursor state behind GetAsyncKeyState, GetKeyState, GetCursorPos,
   - DirectInput keyboard and mouse state and buffered data (read by dinput.inc).
   Included by imports.c after win.inc. */
#include "render.h"

static pthread_mutex_t in_mx = PTHREAD_MUTEX_INITIALIZER;
static uint8_t in_vk[256], in_dik[256];
static uint32_t in_key_lparam[256];
static int in_mx_x = 400, in_mx_y = 300, in_btn[5];
static int in_dx, in_dy, in_dz, in_raw;
static uint32_t st_in_events, st_in_posted, st_in_cursor, st_in_keys, st_in_di;                         /* relative mouse motion since the last DirectInput read */
struct di_ev { uint32_t ofs, data, time, seq; };
static uint32_t di_kev, di_mev;                       /* events from SetEventNotification, signalled when data arrives */
void host_set_event(uint32_t h);
static struct di_ev di_kq[256], di_mq[512]; static int di_kh, di_kt, di_mh, di_mt; static uint32_t di_seq;

static uint32_t main_hwnd(void) { for (int i = 0; i < MAXWIN; i++) if (wins[i].used && !wins[i].parent) return HWND_BASE + i; return 0; }
static uint32_t now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000); }
static void di_k(uint32_t ofs, uint32_t data) { if (di_kt - di_kh < 256) { di_kq[di_kt & 255] = (struct di_ev){ofs, data, now_ms(), ++di_seq}; di_kt++; } if (di_kev) host_set_event(di_kev); }
/* c376: the game's mouse data format (SetDataFormat): where it wants axes 0-2 and buttons 0-7 (-1 = not wanted).
   Default = DIMOUSESTATE2 layout. di_m and in_mouse_state take the standard offsets (0/4/8, 12+button) and map them. */
static int mfmt_axis[3] = {0, 4, 8}, mfmt_btn[8] = {12, 13, 14, 15, 16, 17, 18, 19}; static uint32_t mfmt_size = 20;
static int mfmt_map(uint32_t std) { return std < 12 ? mfmt_axis[std / 4] : std - 12 < 8 ? mfmt_btn[std - 12] : -1; }
static void di_m(uint32_t ofs, uint32_t data) { { int m = mfmt_map(ofs); if (m < 0 && ofs == 16 && mfmt_size == 16) m = 16;   /* c542: mouse button 5 - the game's 4-button format has no place for it; buffered data still carries it at DIMOFS_BUTTON4 (16) */
    if (m < 0) return; ofs = (uint32_t)m; } if (di_mt - di_mh < 512) { di_mq[di_mt & 511] = (struct di_ev){ofs, data, now_ms(), ++di_seq}; di_mt++; } if (di_mev) host_set_event(di_mev); }
static int lbx_key(void) { static int k = -1; if (k < 0) { const char *e = getenv("MW4X64_LBXKEY"); k = e && *e ? (int)(strtol(e, NULL, 0) & 0xff) : 0xbf;   /* c556: / (user) */
    fprintf(stderr, "[lbx] slug / cluster key: Windows key code %#x (MW4X64_LBXKEY)\n", k); } return k; }   /* c555 */
static uint32_t mk_flags(void) { return (in_btn[0] ? 1 : 0) | (in_btn[1] ? 2 : 0) | (in_btn[2] ? 0x10 : 0) | (in_vk[0x10] ? 4 : 0) | (in_vk[0x11] ? 8 : 0); }

/* Forward XBUTTON events to the guest window procedure. GameOS handles these
   as mouse controls 4 and 5, with no keyboard scan code or keyboard message. */
static void post_side_button(uint32_t hw, int button, int down) {
    if (!hw) return;
    uint32_t which = (uint32_t)(button - 2);
    post(hw, down ? 0x020b : 0x020c, (which << 16) | mk_flags(),
         (uint32_t)in_mx_y << 16 | (uint32_t)in_mx_x);
}

/* c403: mission-load mouse guard. While a mission loads, the menu shell keeps running under the loading screen
   (32-bit game too): mouse moves hover its buttons and a click/release lands on whatever screen it switched to - the
   user saw a "Mission failed" debriefing drawn over the running mission and could open a second game / the MechLab
   from it (crash). host_hitch (mem_win.c) arms the guard when a long frame reads a .mw4 file (mission / map load);
   mouse moves, buttons and wheel then do not reach the game until 3 s after the last long (>= 100 ms) frame of the
   load (at most 30 s). Buttons released during the guard are cleared silently. MW4X64_LOADGUARD=0 = off. */
static volatile uint32_t in_guard_until, in_guard_max;
void host_input_guard(int arm, double frame_ms) {
    static int on = -1; if (on < 0) { const char *e = getenv("MW4X64_LOADGUARD"); on = !(e && *e == '0'); }
    if (!on) return; uint32_t t = now_ms();
    if (arm) { if (!in_guard_until || (int32_t)(t - in_guard_until) > 0) { in_guard_max = t + 30000; fprintf(stderr, "[input] mission loading: mouse input held back until the load is over\n"); } in_guard_until = t + 3000; }
    else if (in_guard_until && (int32_t)(in_guard_until - t) > 0 && frame_ms >= 100) in_guard_until = t + 3000;
    if (in_guard_until && (int32_t)(in_guard_until - in_guard_max) > 0) in_guard_until = in_guard_max;
}
static int in_guarded(void) { uint32_t g = in_guard_until; if (!g) return 0; if ((int32_t)(g - now_ms()) > 0) return 1;
    in_guard_until = 0; fprintf(stderr, "[input] mission loaded: mouse input on again\n"); return 0; }
/* c524: focus blips. In the menus (mechlab lists, drop boxes, screen changes) Windows sometimes takes the focus away
   from the game window and gives it back at once. The game was told "deactivated" + "activated" each time; GameOS
   stops reading the mouse while inactive and re-acquires it late, so the cursor froze for a moment. A deactivation is
   now only passed on when the focus stays away for more than 300 ms; a blip shorter than that is dropped (logged).
   MW4X64_FOCUSBLIP=0 = old behaviour. */
static uint32_t in_deact_at; static int in_deact_pend;
static int focus_debounce(void) { static int v = -1; if (v < 0) { const char *e_ = getenv("MW4X64_FOCUSBLIP"); v = !(e_ && *e_ == '0'); } return v; }
static void post_active(uint32_t hw, int on) {
    fprintf(stderr, "[input] window %s\n", on ? "activated" : "deactivated");
    if (hw) { post(hw, 0x001c, on ? 1 : 0, 0); post(hw, 0x0006, on ? 1 : 0, 0); post(hw, on ? 0x0007 : 0x0008, 0, 0); post(hw, 0x0086, on ? 1 : 0, 0); }
}
static void input_poll(void) {
    REvent e; uint32_t hw = main_hwnd();
    ai_flags_tick();   /* c525 (imports.c): per-mission AI jump flags */
    if (in_deact_pend && now_ms() - in_deact_at > 300u) { in_deact_pend = 0; pthread_mutex_lock(&in_mx); post_active(hw, 0); pthread_mutex_unlock(&in_mx); }
    while (r_next_event(&e)) {
        pthread_mutex_lock(&in_mx); st_in_events++;
        if ((e.type == RE_MOVE || e.type == RE_RAWMOUSE || e.type == RE_WHEEL || e.type == RE_BDOWN || e.type == RE_BUP) && in_guarded()) {
            if (e.type == RE_BUP && e.a >= 0 && e.a < 5) { int b = e.a; in_btn[b] = 0; if (b < 3) in_vk[b == 0 ? 1 : b == 1 ? 2 : 4] = 0; else { in_vk[b == 3 ? 5 : 6] = 0; post_side_button(hw, b, 0); } }
            pthread_mutex_unlock(&in_mx); continue; }
        { static int nl; if (nl < 20 && e.type != RE_MOVE) { nl++; fprintf(stderr, "[input] event %d %d %d %d -> window %x\n", e.type, e.a, e.b, e.c, hw); } }
        switch (e.type) {
        case RE_KEYDOWN: case RE_KEYUP: {
            int down = e.type == RE_KEYDOWN, vk = e.a & 255, sc = e.b & 0xff, ext = (e.b >> 8) & 1;
            int dik = sc | (ext ? 0x80 : 0);
            if (vk == 0x13) dik = 0xc5;                     /* Pause */
            if (in_dik[dik] != (down ? 0x80 : 0)) di_k(dik, down ? 0x80 : 0);
            if (down && !e.c && vk == 0x48 && (in_vk[0x11] || in_vk[0xa2] || in_vk[0xa3]) && (in_vk[0x10] || in_vk[0xa0] || in_vk[0xa1])) {
                extern void host_hatchet_preview_request(void); host_hatchet_preview_request();
            }
            if (down && !e.c && vk == lbx_key()) { extern void host_lbx_toggle(void); host_lbx_toggle(); }   /* c555: LBX slug / cluster */
            in_vk[vk] = down ? 0x80 : 0; in_dik[dik] = down ? 0x80 : 0;
            if (vk == 0xa0 || vk == 0xa1) in_vk[0x10] = in_vk[0xa0] | in_vk[0xa1];
            if (vk == 0x10) { in_vk[ext ? 0xa1 : 0xa0] = down ? 0x80 : 0; }
            if (vk == 0x11) { in_vk[ext ? 0xa3 : 0xa2] = down ? 0x80 : 0; }
            if (vk == 0x12) { in_vk[ext ? 0xa5 : 0xa4] = down ? 0x80 : 0; }
            uint32_t lp = 1 | (uint32_t)sc << 16 | (uint32_t)ext << 24 | (down ? (uint32_t)e.c << 30 : 0xc0000000u);
            in_key_lparam[vk] = down ? lp : 0;
            if (hw) post(hw, down ? 0x0100 : 0x0101, vk, lp);
            break; }
        case RE_CHAR: if (hw) post(hw, 0x0102, e.a, 1); break;
        case RE_RAWMOUSE: in_raw = 1; in_dx += e.a; in_dy += e.b; if (e.a) di_m(0, (uint32_t)e.a); if (e.b) di_m(4, (uint32_t)e.b); break;
        case RE_MOVE: {
            int dx = e.a - in_mx_x, dy = e.b - in_mx_y; in_mx_x = e.a; in_mx_y = e.b;
            if (!in_raw) { in_dx += dx; in_dy += dy; if (dx) di_m(0, (uint32_t)dx); if (dy) di_m(4, (uint32_t)dy); }   /* positions only until raw input arrives */
            if (hw && mq_tail - mq_head < 128) post(hw, 0x0200, mk_flags(), (uint32_t)in_mx_y << 16 | (uint32_t)in_mx_x);
            break; }
        case RE_BDOWN: case RE_BUP: {
            int down = e.type == RE_BDOWN, b = e.a; if (b < 0 || b > 4) break;
            in_mx_x = e.b; in_mx_y = e.c;
            if (b > 2 && in_btn[b] == down) break;
            in_btn[b] = down; di_m(12 + b, down ? 0x80 : 0);
            if (b > 2) {
                in_vk[b == 3 ? 5 : 6] = down ? 0x80 : 0;
                post_side_button(hw, b, down);
                break;
            }
            in_vk[b == 0 ? 1 : b == 1 ? 2 : 4] = down ? 0x80 : 0;
            static const uint32_t msg[3][2] = {{0x0202, 0x0201}, {0x0205, 0x0204}, {0x0208, 0x0207}};
            uint32_t m_ = msg[b][down];
            /* c484: Windows turns the second press within the double-click time (500 ms, GetDoubleClickTime) and 4 px
               into WM_xBUTTONDBLCLK for a class with CS_DBLCLKS; the mechlab lists install / remove on that message
               (GameOS queue table 0x570824: 0x203 / 0x206 / 0x209). We only ever posted plain presses. */
            if (down) { static uint32_t lt[3], lx[3], ly[3], arm[3]; uint32_t t_ = now_ms();
                int dx_ = (int)in_mx_x - (int)lx[b], dy_ = (int)in_mx_y - (int)ly[b];
                if (win_dblclks && arm[b] && t_ - lt[b] <= 500u && dx_ >= -4 && dx_ <= 4 && dy_ >= -4 && dy_ <= 4) { m_ = msg[b][1] + 2; arm[b] = 0;
                    static int nd; if (nd++ < 5) fprintf(stderr, "[input] double click (button %d)\n", b); }
                else arm[b] = 1;
                lt[b] = t_; lx[b] = in_mx_x; ly[b] = in_mx_y; }
            if (hw) post(hw, m_, mk_flags(), (uint32_t)in_mx_y << 16 | (uint32_t)in_mx_x);
            break; }
        case RE_WHEEL: in_dz += e.a; di_m(8, (uint32_t)e.a); if (hw) post(hw, 0x020a, (uint32_t)(e.a & 0xffff) << 16 | mk_flags(), (uint32_t)in_mx_y << 16 | (uint32_t)in_mx_x); break;
        case RE_ACTIVE:                                    /* tell the game its window became (in)active: GameOS only uses input while active */
            if (focus_debounce()) {                        /* c524: hold a deactivation back; drop it with its re-activation if the focus comes back within 300 ms */
                if (!e.a) { if (!in_deact_pend) { in_deact_pend = 1; in_deact_at = now_ms(); } break; }
                if (in_deact_pend) { static int nb; in_deact_pend = 0; if (nb++ < 30) fprintf(stderr, "[input] focus blip of %u ms ignored (the game keeps the mouse)\n", now_ms() - in_deact_at); break; }
            }
            post_active(hw, e.a != 0);
            break;
        case RE_FOCUS:                                     /* focus lost: release everything that is held */
            di_kh = di_kt;
            di_mh = di_mt;
            in_dx = in_dy = in_dz = in_raw = 0;
            for (int k = 0; k < 256; k++) {
                if (in_dik[k]) di_k(k, 0);
                if (hw && in_key_lparam[k]) post(hw, 0x0101, k, in_key_lparam[k] | 0xc0000000u);
                in_dik[k] = in_vk[k] = 0;
                in_key_lparam[k] = 0;
            }
            for (int b = 0; b < 5; b++) {
                if (!in_btn[b]) continue;
                in_btn[b] = 0;
                di_m(12 + b, 0);
                static const uint32_t release[] = {0x0202, 0x0205, 0x0208};
                if (hw && b < 3) post(hw, release[b], mk_flags(), (uint32_t)in_mx_y << 16 | (uint32_t)in_mx_x);
                if (b >= 3) post_side_button(hw, b, 0);
            }
            break;
        }
        pthread_mutex_unlock(&in_mx);
    }
}

/* DirectInput side (used by dinput.inc) */
static void in_keyboard_state(uint8_t *out, uint32_t n) { st_in_di++; input_poll(); pthread_mutex_lock(&in_mx); memcpy(out, in_dik, n < 256 ? n : 256); pthread_mutex_unlock(&in_mx); }
static void in_mouse_state(uint32_t out, uint32_t n) {
    st_in_di++; input_poll(); pthread_mutex_lock(&in_mx);
    memset(GP(out), 0, n); int32_t ax[3] = {in_dx, in_dy, in_dz};
    for (int k = 0; k < 3; k++) if (mfmt_axis[k] >= 0 && (uint32_t)mfmt_axis[k] + 4 <= n) W32(out + mfmt_axis[k], (uint32_t)ax[k]);
    for (int b = 0; b < 5; b++) if (mfmt_btn[b] >= 0 && (uint32_t)mfmt_btn[b] < n) W8(out + mfmt_btn[b], in_btn[b] ? 0x80 : 0);
    in_dx = in_dy = in_dz = 0; pthread_mutex_unlock(&in_mx);
}
static uint32_t in_device_data(int kb, uint32_t cb, uint32_t buf, uint32_t inout, uint32_t flags) {
    st_in_di++; input_poll(); pthread_mutex_lock(&in_mx);
    struct di_ev *q = kb ? di_kq : di_mq; int *h = kb ? &di_kh : &di_mh, t = kb ? di_kt : di_mt, mask = kb ? 255 : 511;
    uint32_t want = inout ? R32(inout) : 0, n = 0; int p = *h;
    while (p != t && n < want) { if (buf) { struct di_ev *e = &q[p & mask]; uint32_t d = buf + n * cb; W32(d, e->ofs); W32(d + 4, e->data); W32(d + 8, e->time); W32(d + 12, e->seq); if (cb >= 20) W32(d + 16, 0); }
        n++; p++; }
    if (!(flags & 1)) *h = p;                               /* DIGDD_PEEK leaves the data */
    if (inout) W32(inout, n);
    int overflow = (t - *h) > 0 && !buf;
    pthread_mutex_unlock(&in_mx);
    (void)overflow; return 0;
}

/* USER32 side */
DEF(u_GetAsyncKeyState) { st_in_keys++; input_poll(); uint32_t vk = ARG(0) & 255; RET_STD(1, in_vk[vk] ? 0x8000 : 0); }
DEF(u_GetKeyState) { st_in_keys++; input_poll(); uint32_t vk = ARG(0) & 255; RET_STD(1, in_vk[vk] ? 0xff80 : 0); }
DEF(u_GetKeyboardState) { input_poll(); memcpy(GP(ARG(0)), in_vk, 256); RET_STD(1, 1); }

/* the game's first activation can arrive before it is ready for it (it then ignores the mouse until the window is
   re-activated): repeat the activation once the menu is running */
static void input_reactivate(void) {
    uint32_t hw = main_hwnd(); if (!hw || !r_has_focus()) return;
    fprintf(stderr, "[input] re-sending window activation\n");
    post(hw, 0x001c, 0, 0); post(hw, 0x0006, 0, 0); post(hw, 0x0008, 0, 0);
    post(hw, 0x001c, 1, 0); post(hw, 0x0006, 1, 0); post(hw, 0x0007, 0, 0); post(hw, 0x0086, 1, 0);
}
