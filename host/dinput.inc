/* DirectInput7: keyboard + mouse fed from the native window through input.inc */
static const uint8_t GUID_SysMouse[16] = {0x60, 0x2b, 0x1d, 0x6f, 0xa0, 0xd5, 0xcf, 0x11, 0xbf, 0xc7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00};
static const uint8_t GUID_SysKeyboard[16] = {0x61, 0x2b, 0x1d, 0x6f, 0xa0, 0xd5, 0xcf, 0x11, 0xbf, 0xc7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00};
static void devinst(uint32_t p, int kb) {
    memset(GP(p), 0, 580); W32(p, 580); memcpy(GP(p + 4), kb ? GUID_SysKeyboard : GUID_SysMouse, 16); memcpy(GP(p + 20), kb ? GUID_SysKeyboard : GUID_SysMouse, 16);
    W32(p + 36, kb ? 0x0403 : 0x0202); strcpy(GSTR(p + 40), kb ? "Keyboard" : "Mouse"); strcpy(GSTR(p + 300), kb ? "Keyboard" : "Mouse");
}
/* c542: joystick (user: joystick controls did not work - the host offered no joystick device, the options showed
   "None"). The first Windows game controller (winmm joyGetPosEx: up to 6 axes, 32 buttons, 1 POV) is offered as a
   DirectInput joystick: EnumDevices (all / joystick), CreateDevice, the data format the game sets (axes / sliders / POV /
   buttons found by their GUIDs or types), DIPROP_RANGE / DEADZONE, GetDeviceState, buffered data from state changes.
   No force feedback. MW4X64_JOYSTICK=0 = no joystick; MW4X64_JOYID=<n> = which Windows controller (default first found). */
/* platform side (render_d3d11.c winmm joyGetPosEx; render_null.c none) */
int r_joy_open(int want, char *name, int *naxes, int *nbuttons, int *pov);
int r_joy_poll(uint32_t raw[7], uint32_t *buttons);
static int joy_id = -1, joy_tried, joy_na, joy_nb, joy_pov; static char joy_name[64];
static const uint8_t GUID_HostJoy[16] = {0x70, 0x2b, 0x1d, 0x6f, 0xa0, 0xd5, 0xcf, 0x11, 0xbf, 0xc7, 0x44, 0x45, 0x53, 0x54, 0x4a, 0x31};
static const uint8_t GUID_HostJoyProd[16] = {0x71, 0x2b, 0x1d, 0x6f, 0xa0, 0xd5, 0xcf, 0x11, 0xbf, 0xc7, 0x44, 0x45, 0x53, 0x54, 0x4a, 0x31};
/* sources: 0..5 axes X Y Z R U V, 6 POV, 100+n button n */
enum { JS_MAX = 64 };
static int jf_n; static int jf_src[JS_MAX]; static uint32_t jf_ofs[JS_MAX]; static uint32_t jf_size; static int32_t jf_min[JS_MAX], jf_max[JS_MAX], jf_dz[JS_MAX];
static uint32_t jf_last[JS_MAX]; static int jf_have_last;
static struct di_ev joy_q[256]; static int joy_qh, joy_qt; static uint32_t joy_ev;
static int joy_naxes(void) { return joy_id >= 0 ? joy_na : 0; }
static int joy_avail(void) {
    if (joy_tried) return joy_id >= 0; joy_tried = 1;
    { const char *e = getenv("MW4X64_JOYSTICK"); if (e && *e == '0') { fprintf(stderr, "[di] joystick off (MW4X64_JOYSTICK=0)\n"); return 0; } }
    int want = -1; { const char *e = getenv("MW4X64_JOYID"); if (e && *e) want = atoi(e); }
    joy_id = r_joy_open(want, joy_name, &joy_na, &joy_nb, &joy_pov);
    if (joy_na > 6) joy_na = 6; if (joy_nb > 32) joy_nb = 32;
    if (joy_id >= 0) fprintf(stderr, "[di] joystick: Windows controller %d \"%s\" - %d axes, %d buttons%s\n", joy_id, joy_name, joy_na, joy_nb, joy_pov ? ", POV hat" : "");
    else fprintf(stderr, "[di] joystick: no Windows game controller found\n");
    return joy_id >= 0;
}
static void joyinst(uint32_t p) {
    memset(GP(p), 0, 580); W32(p, 580); memcpy(GP(p + 4), GUID_HostJoy, 16); memcpy(GP(p + 20), GUID_HostJoyProd, 16);
    W32(p + 36, 0x00010104);   /* DIDEVTYPE_JOYSTICK, traditional, HID */
    snprintf(GSTR(p + 40), 260, "%s", joy_name[0] ? joy_name : "Joystick"); snprintf(GSTR(p + 300), 260, "%s", joy_name[0] ? joy_name : "Joystick");
}
/* raw value of a source, -1 = none */
static int joy_read(uint32_t raw[7], uint32_t *buttons) { if (joy_id < 0) return 0; return r_joy_poll(raw, buttons); }
static uint32_t joy_value(int k, const uint32_t raw[7], uint32_t buttons) {
    int s = jf_src[k];
    if (s >= 100) return (buttons >> (s - 100) & 1) ? 0x80 : 0;
    if (s == 6) return raw[6];
    if (s < 0 || s > 5) return 0;
    int32_t lo = jf_min[k], hi = jf_max[k]; double r = raw[s] / 65535.0;
    if (jf_dz[k] > 0) { double c = r * 2 - 1, dz = jf_dz[k] / 10000.0; if (fabs(c) < dz) c = 0; else c = (c > 0 ? c - dz : c + dz) / (1 - dz); r = (c + 1) / 2; }
    return (uint32_t)(int32_t)(lo + (double)(hi - lo) * r + (r >= 0.5 ? 0.5 : -0.5) * 0);
}
static void joy_fill(uint32_t out, uint32_t n) {
    memset(GP(out), 0, n); uint32_t raw[7], bt = 0; if (!joy_read(raw, &bt)) { for (int k = 0; k < jf_n; k++) if (jf_src[k] == 6 && jf_ofs[k] + 4 <= n) W32(out + jf_ofs[k], 0xffffffffu); return; }
    for (int k = 0; k < jf_n; k++) { uint32_t v = joy_value(k, raw, bt);
        if (jf_src[k] >= 100) { if (jf_ofs[k] < n) W8(out + jf_ofs[k], (uint8_t)v); } else if (jf_ofs[k] + 4 <= n) W32(out + jf_ofs[k], v); }
}
static void joy_events(void) {   /* buffered data: state changes since the last look */
    uint32_t raw[7], bt = 0; if (!joy_read(raw, &bt)) return;
    for (int k = 0; k < jf_n; k++) { uint32_t v = joy_value(k, raw, bt);
        if (jf_have_last && v != jf_last[k] && joy_qt - joy_qh < 256) { joy_q[joy_qt & 255] = (struct di_ev){jf_ofs[k], v, now_ms(), ++di_seq}; joy_qt++; }
        jf_last[k] = v; }
    jf_have_last = 1;
}
static void joy_format(uint32_t f) {
    uint32_t nobj = R32(f + 16), odf = R32(f + 20), osz = R32(f + 4) ? R32(f + 4) : 16; int nb = 0, na = 0, nsl = 0; jf_n = 0; jf_size = R32(f + 12); jf_have_last = 0;
    static const uint32_t gax[6] = {0xa36d02e0u, 0xa36d02e1u, 0xa36d02e2u, 0xa36d02e3u, 0xa36d02f4u, 0xa36d02f5u};   /* X Y Z Rz Rx Ry */
    int axmap[6] = {0, 1, 2, 3, 4, 5};   /* X Y Z, R(udder) -> Rz, U -> Rx, V -> Ry */
    for (uint32_t k = 0; k < nobj && k < 128 && jf_n < JS_MAX; k++) {
        uint32_t o = odf + k * osz, pg = R32(o), ofs = R32(o + 4), ty = R32(o + 8), g = pg ? R32(pg) : 0, inst = (ty >> 8) & 0xffff; int src = -1;
        if (g == 0xa36d02f0u || (!pg && (ty & 0x0c))) { int b = inst == 0xffff ? nb : (int)inst; src = 100 + b; nb = b + 1; if (b >= 32) src = -1; }
        else if (g == 0xa36d02f2u || (!pg && (ty & 0x10))) src = 6;
        else if (g == 0xa36d02e4u) { src = 4 + nsl; nsl++; }   /* sliders: U, V */
        else { for (int a = 0; a < 6; a++) if (g == gax[a]) src = axmap[a]; if (src < 0 && !pg && (ty & 3)) src = na; if (src >= 0) na++; }
        if (src < 0 || (src < 6 && src >= joy_naxes() && src > 1)) continue;
        jf_src[jf_n] = src; jf_ofs[jf_n] = ofs; jf_min[jf_n] = 0; jf_max[jf_n] = 65535; jf_dz[jf_n] = 0; jf_n++; }
    fprintf(stderr, "[di] joystick SetDataFormat: %u bytes, %d objects used\n", jf_size, jf_n);
}
static void joy_prop(uint32_t prop, uint32_t hdr, int set) {
    uint32_t obj = R32(hdr + 8), how = R32(hdr + 12);
    for (int k = 0; k < jf_n; k++) { if (jf_src[k] > 5) continue; if (how == 1 && jf_ofs[k] != obj) continue;
        if (prop == 4) { if (set) { jf_min[k] = (int32_t)R32(hdr + 16); jf_max[k] = (int32_t)R32(hdr + 20); } else { W32(hdr + 16, (uint32_t)jf_min[k]); W32(hdr + 20, (uint32_t)jf_max[k]); return; } }
        else if (prop == 5) { if (set) jf_dz[k] = (int32_t)R32(hdr + 16); else { W32(hdr + 16, (uint32_t)jf_dz[k]); return; } } }
    if (!set && prop == 4) { W32(hdr + 16, 0); W32(hdr + 20, 65535); }
}
DEF(di_EnumDevices) { uint32_t type = ARG(1), cb = ARG(2), ctx = ARG(3); uint32_t p = rtdata_alloc(580);
    if (type == 0 || type == 2) { devinst(p, 0); if (!gcall(C, cb, 2, p, ctx)) RET_STD(5, 0); }
    if (type == 0 || type == 3) { devinst(p, 1); if (!gcall(C, cb, 2, p, ctx)) RET_STD(5, 0); }
    if ((type == 0 || type == 4) && joy_avail()) { joyinst(p); gcall(C, cb, 2, p, ctx); }   /* c542 */
    RET_STD(5, 0); }
static uint32_t dev_kind(uint32_t g) { if (!memcmp(GP(g), GUID_HostJoy, 16) && joy_avail()) return 2; return R32(g) == 0x6f1d2b61u ? 1 : 0; }   /* c542: 0 mouse, 1 keyboard, 2 joystick */
DEF(di_CreateDevice) { uint32_t g = ARG(1); uint32_t o = com_new(IF_DID, 32); W32(o + 16, dev_kind(g));
    if (R32(o + 16) == 2) { fprintf(stderr, "[di] CreateDevice(joystick) -> %08x\n", o); W32(ARG(2), o); RET_STD(4, 0); }
    fprintf(stderr, "[di] CreateDevice(%s) -> %08x\n", R32(g) == 0x6f1d2b61u ? "keyboard" : R32(g) == 0x6f1d2b60u ? "mouse" : "other", o);
    W32(ARG(2), o); RET_STD(4, 0); }
DEF(di_CreateDeviceEx) { uint32_t g = ARG(1); uint32_t o = com_new(IF_DID, 32); W32(o + 16, dev_kind(g)); W32(ARG(3), o);
    if (R32(o + 16) == 2) { fprintf(stderr, "[di] CreateDeviceEx(joystick) -> %08x\n", o); RET_STD(5, 0); }
    fprintf(stderr, "[di] CreateDeviceEx(%s) -> %08x\n", R32(g) == 0x6f1d2b61u ? "keyboard" : R32(g) == 0x6f1d2b60u ? "mouse" : "other", o); RET_STD(5, 0); }
DEF(di_GetDeviceStatus) { RET_STD(2, 0); }
DEF(did_GetCapabilities) { uint32_t p = ARG(1); uint32_t kb = R32(ARG(0) + 16);
    if (kb == 2) { memset(GP(p) + 4, 0, R32(p) - 4); W32(p + 4, 1); W32(p + 8, 0x00010104);
        W32(p + 12, (uint32_t)joy_naxes()); W32(p + 16, (uint32_t)joy_nb); W32(p + 20, joy_pov ? 1 : 0);
        RET_STD(2, 0); } memset(GP(p) + 4, 0, R32(p) - 4); W32(p + 4, 5); W32(p + 8, kb ? 0x0403 : 0x0202);
    W32(p + 12, kb ? 0 : 3); W32(p + 16, kb ? 128 : 5); RET_STD(2, 0); }   /* c376: mouse has 5 buttons (left, right, middle, side 1, side 2) */
DEF(did_SetDataFormat) { uint32_t f = ARG(1), kb = R32(ARG(0) + 16);
    if (kb == 2) { joy_format(f); RET_STD(2, 0); }
    fprintf(stderr, "[di] %s SetDataFormat(data size %u, %u objects)\n", kb ? "keyboard" : "mouse", R32(f + 12), R32(f + 16));
    if (!kb) {   /* c376: map the mouse objects the game asked for */
        uint32_t nobj = R32(f + 16), odf = R32(f + 20), osz = R32(f + 4) ? R32(f + 4) : 16; int nb = 0;
        for (int k = 0; k < 3; k++) mfmt_axis[k] = -1; for (int k = 0; k < 8; k++) mfmt_btn[k] = -1; mfmt_size = R32(f + 12);
        for (uint32_t k = 0; k < nobj && k < 32; k++) {
            uint32_t o = odf + k * osz, pg = R32(o), ofs = R32(o + 4), ty = R32(o + 8), g = pg ? R32(pg) : 0, inst = (ty >> 8) & 0xffff;
            int is_btn = g == 0xa36d02f0u || (!pg && (ty & 0x0c));
            if (g == 0xa36d02e0u) mfmt_axis[0] = ofs; else if (g == 0xa36d02e1u) mfmt_axis[1] = ofs; else if (g == 0xa36d02e2u) mfmt_axis[2] = ofs;
            else if (is_btn) { int b = inst == 0xffff ? nb : (int)inst; if (b < 8) mfmt_btn[b] = ofs; nb = (inst == 0xffff ? nb : b) + 1; }
            else if (!pg && (ty & 3)) { int a = inst == 0xffff ? 0 : (int)inst; for (int q = 0; q < 3; q++) if (mfmt_axis[q] < 0) { a = q; break; } if (a < 3) mfmt_axis[a] = ofs; }
        }
        fprintf(stderr, "[di] mouse format: axes at %d %d %d, buttons at %d %d %d %d %d\n", mfmt_axis[0], mfmt_axis[1], mfmt_axis[2], mfmt_btn[0], mfmt_btn[1], mfmt_btn[2], mfmt_btn[3], mfmt_btn[4]);
    }
    RET_STD(2, 0); }
static const char *dev_name(uint32_t o) { uint32_t k = R32(o + 16); return k == 2 ? "joystick" : k ? "keyboard" : "mouse"; }
DEF(did_SetCooperativeLevel) { fprintf(stderr, "[di] %s SetCooperativeLevel(%x)\n", dev_name(ARG(0)), ARG(2)); RET_STD(3, 0); }
DEF(did_SetProperty) { if (R32(ARG(0) + 16) == 2 && ARG(1) < 0x10000u && ARG(2)) joy_prop(ARG(1), ARG(2), 1); RET_STD(3, 0); }
DEF(did_GetProperty) { if (R32(ARG(0) + 16) == 2 && (ARG(1) == 4 || ARG(1) == 5) && ARG(2)) { joy_prop(ARG(1), ARG(2), 0); RET_STD(3, 0); } RET_STD(3, 0x80070057u); }
DEF(did_Acquire) { static int n; if (n++ < 6) fprintf(stderr, "[di] %s Acquire\n", dev_name(ARG(0))); RET_STD(1, 0); }
DEF(did_Unacquire) { RET_STD(1, 0); }
DEF(did_Poll) { RET_STD(1, 1); }
DEF(did_GetDeviceState) { uint32_t kb = R32(ARG(0) + 16);
    if (kb == 2) { joy_fill(ARG(2), ARG(1)); RET_STD(3, 0); }
    if (kb) in_keyboard_state(GP(ARG(2)), ARG(1)); else in_mouse_state(ARG(2), ARG(1)); RET_STD(3, 0); }
static uint32_t joy_device_data(uint32_t cb, uint32_t buf, uint32_t inout, uint32_t flags) {
    joy_events(); uint32_t want = inout ? R32(inout) : 0, n = 0; int p = joy_qh;
    while (p != joy_qt && n < want) { if (buf) { struct di_ev *e = &joy_q[p & 255]; uint32_t d = buf + n * cb; W32(d, e->ofs); W32(d + 4, e->data); W32(d + 8, e->time); W32(d + 12, e->seq); if (cb >= 20) W32(d + 16, 0); } n++; p++; }
    if (!(flags & 1)) joy_qh = p; if (inout) W32(inout, n); return 0; }
DEF(did_GetDeviceData) { if (R32(ARG(0) + 16) == 2) RET_STD(5, joy_device_data(ARG(1), ARG(2), ARG(3), ARG(4))); RET_STD(5, in_device_data(R32(ARG(0) + 16) != 0, ARG(1), ARG(2), ARG(3), ARG(4))); }
DEF(did_SetEventNotification) { uint32_t kb = R32(ARG(0) + 16); if (kb == 2) { joy_ev = ARG(1); RET_STD(2, 0); } if (kb) di_kev = ARG(1); else di_mev = ARG(1);
    fprintf(stderr, "[di] SetEventNotification(%s, event %x)\n", kb ? "keyboard" : "mouse", ARG(1)); RET_STD(2, 0); }
DEF(did_GetDeviceInfo) { if (R32(ARG(0) + 16) == 2) joyinst(ARG(1)); else devinst(ARG(1), R32(ARG(0) + 16)); RET_STD(2, 0); }
DEF(did_EnumObjects) {   /* c376: list the mouse's 3 axes and 5 buttons (the game builds its bindable controls from this) */
    uint32_t kb = R32(ARG(0) + 16), cb = ARG(1), ctx = ARG(2), fl = ARG(3);
    if (kb == 2) {   /* c542: joystick axes (X Y Z Rz Rx Ry at their DIJOYSTATE offsets), POV, buttons */
        static const uint32_t gax[6] = {0xa36d02e0u, 0xa36d02e1u, 0xa36d02e2u, 0xa36d02e3u, 0xa36d02f4u, 0xa36d02f5u}; static const uint32_t aofs[6] = {0, 4, 8, 20, 12, 16};
        static const char *an[6] = {"X Axis", "Y Axis", "Z Axis", "Rudder", "U Axis", "V Axis"};
        uint32_t p = rtdata_alloc(316); int na = joy_naxes(), nbt = 0, pov = 0;
        nbt = joy_nb; pov = joy_pov;
        for (int k = 0; k < na + pov + nbt; k++) {
            int ax = k < na, ispov = !ax && k < na + pov; int b = k - na - pov;
            uint32_t type = ax ? (0x02 | (uint32_t)k << 8) : ispov ? (0x10 | 0u << 8) : (0x04 | (uint32_t)b << 8);
            if (fl && !(fl & (ax ? 0x03 : ispov ? 0x10 : 0x0c))) continue;
            memset(GP(p), 0, 316); W32(p, 316); W32(p + 4, ax ? gax[k] : ispov ? 0xa36d02f2u : 0xa36d02f0u); W16(p + 8, 0xc9f3); W16(p + 10, 0x11cf); memcpy(GP(p + 12), "\xbf\xc7\x44\x45\x53\x54\x00\x00", 8);
            W32(p + 20, ax ? aofs[k] : ispov ? 32 : 48 + (uint32_t)b); W32(p + 24, type);
            if (ax) strcpy(GSTR(p + 32), an[k]); else if (ispov) strcpy(GSTR(p + 32), "Hat Switch"); else snprintf(GSTR(p + 32), 260, "Button %d", b + 1);
            if (!gcall(C, cb, 2, p, ctx)) break; }
        RET_STD(4, 0); }
    if (kb) RET_STD(4, 0);
    static const uint32_t gaxis[3] = {0xa36d02e0u, 0xa36d02e1u, 0xa36d02e2u}; static const char *nm[8] = {"X-axis", "Y-axis", "Wheel", "Left button", "Right button", "Middle button", "Button 4", "Button 5"};
    uint32_t p = rtdata_alloc(316);
    for (int k = 0; k < 8; k++) {
        int btn = k >= 3; uint32_t type = btn ? (0x0c | (uint32_t)(k - 3) << 8) : (0x01 | (uint32_t)k << 8);   /* DIDFT_PSHBUTTON 4|TGLBUTTON 8, DIDFT_RELAXIS 1 */
        if (fl && !(fl & (btn ? 0x0c : 0x03))) continue;
        memset(GP(p), 0, 316); W32(p, 316); W32(p + 4, btn ? 0xa36d02f0u : gaxis[k]); W16(p + 8, 0xc9f3); W16(p + 10, 0x11cf); memcpy(GP(p + 12), "\xbf\xc7\x44\x45\x53\x54\x00\x00", 8);
        W32(p + 20, btn ? 12 + (k - 3) : 4 * k); W32(p + 24, type); strcpy(GSTR(p + 32), nm[k]);
        if (!gcall(C, cb, 2, p, ctx)) break;
    }
    RET_STD(4, 0); }
DEF(did_EnumEffects) { RET_STD(4, 0); }
DEF(did_CreateEffect) { if (ARG(3)) W32(ARG(3), 0); RET_STD(5, 0x80004001u); }   /* c542: no force feedback */
DEF(did_GetForceFeedbackState) { if (ARG(1)) W32(ARG(1), 0); RET_STD(2, 0x80004001u); }
DEF(did_SendForceFeedbackCommand) { RET_STD(2, 0x80004001u); }
DEF(did_GetEffectInfo) { RET_STD(3, 0x80004001u); }
DEF(did_EnumCreatedEffectObjects) { RET_STD(4, 0); }
DEF(did_Escape) { RET_STD(2, 0x80004001u); }
DEF(did_RunControlPanel) { RET_STD(3, 0); }
DEF(did_SendDeviceData) { RET_STD(5, 0x80004001u); }
static void di_setup(void) {
    static int done; if (done) return; done = 1; com_setup();
    M(IF_DI, "EnumDevices", di_EnumDevices); M(IF_DI, "CreateDevice", di_CreateDevice); M(IF_DI, "CreateDeviceEx", di_CreateDeviceEx);
    M(IF_DI, "GetDeviceStatus", di_GetDeviceStatus);
#define V(n) M(IF_DID, #n, did_##n)
    V(GetCapabilities); V(SetDataFormat); V(SetCooperativeLevel); V(SetProperty); V(GetProperty); V(Acquire); V(Unacquire); V(Poll);
    V(GetDeviceState); V(GetDeviceData); V(SetEventNotification); V(GetDeviceInfo); V(EnumObjects); V(EnumEffects);
    V(CreateEffect); V(GetForceFeedbackState); V(SendForceFeedbackCommand); V(GetEffectInfo); V(EnumCreatedEffectObjects); V(Escape); V(RunControlPanel); V(SendDeviceData);   /* c542 */
}
DEF(x_DirectInputCreateEx) { di_setup(); uint32_t o = com_new(IF_DI, 16); W32(ARG(3), o); fprintf(stderr, "[di] DirectInputCreateEx(ver %x) -> %08x\n", ARG(1), o); RET_STD(5, 0); }
DEF(x_DirectInputCreateA) { di_setup(); uint32_t o = com_new(IF_DI, 16); W32(ARG(2), o); RET_STD(4, 0); }
#define DINPUT_EXPORTS {"dinput.dll", "DirectInputCreateEx", x_DirectInputCreateEx}, {"dinput.dll", "DirectInputCreateA", x_DirectInputCreateA},
/* imm32 (input method editor): no IME */
DEF(i_ImmGetContext) { RET_STD(1, 0); }
DEF(i_ImmReleaseContext) { RET_STD(2, 1); }
DEF(i_ImmAssociateContext) { RET_STD(2, 0); }
DEF(i_ImmGetCompositionStringA) { RET_STD(4, 0); }
DEF(i_ImmGetOpenStatus) { RET_STD(1, 0); }
DEF(i_ImmSetOpenStatus) { RET_STD(2, 1); }
DEF(i_ImmGetConversionStatus) { if (ARG(1)) W32(ARG(1), 0); if (ARG(2)) W32(ARG(2), 0); RET_STD(3, 1); }
DEF(i_ImmGetCandidateListA) { RET_STD(4, 0); }
DEF(i_ImmGetVirtualKey) { RET_STD(1, 0); }
DEF(i_ImmLockIMC) { RET_STD(1, 0); }
DEF(i_ImmGetDefaultIMEWnd) { RET_STD(1, 0); }
DEF(i_ImmUnlockIMC) { RET_STD(1, 1); }
#define IMM_EXPORTS {"imm32.dll", "ImmGetContext", i_ImmGetContext}, {"imm32.dll", "ImmReleaseContext", i_ImmReleaseContext}, \
    {"imm32.dll", "ImmAssociateContext", i_ImmAssociateContext}, {"imm32.dll", "ImmGetCompositionStringA", i_ImmGetCompositionStringA}, \
    {"imm32.dll", "ImmGetOpenStatus", i_ImmGetOpenStatus}, {"imm32.dll", "ImmSetOpenStatus", i_ImmSetOpenStatus}, \
    {"imm32.dll", "ImmGetConversionStatus", i_ImmGetConversionStatus}, {"imm32.dll", "ImmGetCandidateListA", i_ImmGetCandidateListA}, \
    {"imm32.dll", "ImmGetVirtualKey", i_ImmGetVirtualKey}, {"imm32.dll", "ImmLockIMC", i_ImmLockIMC}, {"imm32.dll", "ImmUnlockIMC", i_ImmUnlockIMC}, {"imm32.dll", "ImmGetDefaultIMEWnd", i_ImmGetDefaultIMEWnd},
DEF(q_AMGetErrorTextA) { fprintf(stderr, "[host] AMGetErrorTextA(hr %08x)\n", ARG(0)); if (ARG(2)) snprintf(GSTR(ARG(1)), ARG(2), "HRESULT 0x%08X", ARG(0)); RET_STD(3, strlen(GSTR(ARG(1)))); }
#define QUARTZ_EXPORTS {"quartz.dll", "AMGetErrorTextA", q_AMGetErrorTextA},
DEF(e_EBUEula) { fprintf(stderr, "[host] EBUEula: EULA accepted\n"); RET_C(1); }   /* cdecl, 4 args */
#define EULA_EXPORTS {"ebueula.dll", "EBUEula", e_EBUEula},
