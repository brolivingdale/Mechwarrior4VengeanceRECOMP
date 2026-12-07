/* c574: campaign event flags (SetEventFlag / GetEventFlag in mission scripts) - log, test presets, mission variants.
   Native system (EXE): flags are named booleans kept by the campaign; seteventflag (0x5c8530) stores into the career
   object only while a campaign runs, geteventflag (0x5c8490) reads the campaign (0x8475d4, lookup 0x5ea6b0).
   gen_patches.py c574 calls host_evflag_set (0x5c8584: name in esi, value in ecx), host_evflag_getname (0x5c84be: name
   in eax) and host_evflag_getres (0x5c8509: result in bl).
     - every set and every changed read goes to stderr and to mw4x\cl_eventflags.txt (with the mission)
     - MW4X64_SETFLAGS=A,B,C (or mw4x\cl_setflags.txt, one flag per line) = flags that read as TRUE in scripts and in
       the variant rules, also outside a campaign (Instant Action) - for testing alternate versions
     - mw4x\cl_flagrules.txt: "variant <mission> <variant file> FLAG !FLAG ..." - when the game opens
       Resource\Missions\<mission>.mw4 and every FLAG is set (and every !FLAG is not), Resource\Missions\<variant file>.mw4
       is opened instead. The variant is a copy of the mission with the same member names, so the campaign node, its
       completion and its unlocks stay the mission's own. First matching line wins.
   MW4X64_EVFLAGS=0 = no logging and no variants (presets off too). */
#include <time.h>
static int evf_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("MW4X64_EVFLAGS"); v = !(e && *e == '0');
    fprintf(stderr, "[evflag] event flag log / presets / mission variants: %s (MW4X64_EVFLAGS=0 = off)\n", v ? "on" : "off"); } return v; }
static char evf_pre[64][64]; static int evf_npre = -1;
static char evf_ses[256][64]; static unsigned char evf_sesv[256]; static int evf_nses;   /* flags set in this run */
static char evf_mission[96] = "?";
static void evf_add_pre(const char *s) {
    while (*s == ' ' || *s == '\t') s++;
    char b[64]; snprintf(b, sizeof b, "%s", s); size_t n = strlen(b);
    while (n && (b[n-1] == '\r' || b[n-1] == '\n' || b[n-1] == ' ' || b[n-1] == '\t')) b[--n] = 0;
    if (!n || b[0] == '#' || b[0] == ';' || evf_npre >= 64) return;
    snprintf(evf_pre[evf_npre++], 64, "%s", b);
}
static void evf_load_pre(void) {
    if (evf_npre >= 0) return; evf_npre = 0;
    const char *e = getenv("MW4X64_SETFLAGS");
    if (e && *e) { char b[1024]; snprintf(b, sizeof b, "%s", e); for (char *t = strtok(b, ",;"); t; t = strtok(NULL, ",;")) evf_add_pre(t); }
    FILE *f = fopen(host_path("C:\\MW4\\mw4x\\cl_setflags.txt"), "r");
    if (f) { char l[256]; while (fgets(l, sizeof l, f)) evf_add_pre(l); fclose(f); }
    for (int i = 0; i < evf_npre; i++) fprintf(stderr, "[evflag] preset (test): %s reads TRUE\n", evf_pre[i]);
}
static int evf_is_pre(const char *n) { evf_load_pre(); for (int i = 0; i < evf_npre; i++) if (!strcmp(evf_pre[i], n)) return 1; return 0; }
static void evf_logf(const char *fmt, ...) {
    char b[512]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    fprintf(stderr, "[evflag] %s\n", b);
    FILE *f = fopen(host_path("C:\\MW4\\mw4x\\cl_eventflags.txt"), "a");
    if (f) { time_t t = time(NULL); char ts[32]; strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", localtime(&t)); fprintf(f, "%s  %-24s %s\n", ts, evf_mission, b); fclose(f); }
}
static void evf_gstr(uint32_t a, char *out, size_t cap) {
    out[0] = 0; if (a < 0x10000u) return;
    size_t i = 0; for (; i + 1 < cap; i++) { char c = (char)R8(a + (uint32_t)i); if (!c) break; out[i] = c; } out[i] = 0;
}
uint32_t host_evflag_set(uint32_t name, uint32_t val) {
    { extern int host_skirmish_event(const char *flag); char sk[64]; evf_gstr(name, sk, sizeof sk);   /* c665: Skirmish score board flags */
      if (sk[0] && host_skirmish_event(sk)) return val; }
    if (!evf_on()) return val;
    char n[64]; evf_gstr(name, n, sizeof n); if (!n[0]) return val;
    int i; for (i = 0; i < evf_nses; i++) if (!strcmp(evf_ses[i], n)) break;
    if (i == evf_nses && evf_nses < 256) snprintf(evf_ses[evf_nses++], 64, "%s", n);
    if (i < 256) evf_sesv[i] = val == 1u;
    { uint32_t k = R32(R32(0x822cccu)) ^ R32(0x822cc8u); int camp = (R32(k + 0x34u) ^ 0x85739531u) != 0;   /* as the EXE checks */
      evf_logf("SET %s = %s%s", n, val == 1u ? "TRUE" : "FALSE", camp ? "" : "  (no campaign running: the game ignores it)"); }
    return val;
}
static char evf_getn[64];
void host_evflag_getname(uint32_t name) { if (evf_on()) evf_gstr(name, evf_getn, sizeof evf_getn); else evf_getn[0] = 0; }
uint32_t host_evflag_getres(uint32_t r) {
    if (!evf_on() || !evf_getn[0]) return r;
    if (!strcmp(evf_getn, "SKCONQUEST")) {
        extern int host_skirmish_conquest_mode(void);
        evf_getn[0] = 0;
        return host_skirmish_conquest_mode();
    }
    { extern int host_skirmish_query(const char *flag, int *value); int v;   /* c669: Skirmish lancemate orders (SKO...) */
      if (host_skirmish_query(evf_getn, &v)) { evf_getn[0] = 0; return (uint32_t)v; } }
    int pre = !r && evf_is_pre(evf_getn); if (pre) r = 1;
    static char last[64][64]; static unsigned char lastv[64]; static int nl, nlog;
    int i; for (i = 0; i < nl; i++) if (!strcmp(last[i], evf_getn)) break;
    if (i == nl || lastv[i] != (unsigned char)r) {
        if (i == nl && nl < 64) snprintf(last[nl++], 64, "%s", evf_getn);
        if (i < 64) lastv[i] = (unsigned char)r;
        if (nlog++ < 400) evf_logf("GET %s -> %s%s", evf_getn, r ? "TRUE" : "FALSE", pre ? " (preset)" : "");
    }
    evf_getn[0] = 0; return r;
}
/* the campaign's value, read the way geteventflag does (MString 0x477ab0, campaign lookup 0x5ea6b0); -1 = no campaign */
static int evf_campaign(CPU *C, const char *n) {
    uint32_t camp = R32(0x8475d4u); if (!camp) return -1;
    { uint32_t vt = R32(camp); if (vt < G_IMAGE_LO || vt >= G_IMAGE_HI || !R32(camp + 0x30u)) return -1; }   /* no live campaign object */
    CPU sv = *C;
    C->esp = (C->esp - 0x200u) & ~15u; uint32_t s = C->esp; snprintf((char *)GP(s), 0x100, "%s", n);
    C->esp -= 0x10u; uint32_t slot = C->esp + 0xcu; W32(slot, 0);
    C->esp = slot; C->esp -= 4; W32(C->esp, s); C->ecx = slot; guest_call(C, 0x477ab0u);   /* ret 4: esp back at slot */
    C->esp = slot; C->ecx = camp; guest_call(C, 0x5ea6b0u);                                 /* takes the MString by value */
    int r = (int)(C->eax & 0xffu); *C = sv; return r != 0;
}
static int evf_value(CPU *C, const char *n, const char **why) {
    if (evf_is_pre(n)) { *why = "preset"; return 1; }
    for (int i = 0; i < evf_nses; i++) if (!strcmp(evf_ses[i], n)) { *why = "set this run"; return evf_sesv[i]; }
    int c = evf_campaign(C, n); *why = c < 0 ? "no campaign" : "campaign"; return c > 0;
}
/* imports.c CreateFileA: a read of Resource\Missions\<m>.mw4 may be sent to a variant file */
const char *host_mission_variant(CPU *C, const char *g) {
    size_t n = strlen(g); if (n < 5 || strcasecmp(g + n - 4, ".mw4")) return NULL;
    const char *b = g; for (const char *q = g; *q; q++) if (*q == '\\' || *q == '/') b = q + 1;
    if (b - g < 9 || strncasecmp(b - 9, "missions", 8)) return NULL;
    char m[96]; snprintf(m, sizeof m, "%.*s", (int)(strlen(b) - 4), b);
    snprintf(evf_mission, sizeof evf_mission, "%s", m);
    if (!evf_on()) return NULL;
    evf_load_pre();   /* before the strtok loop below (it uses strtok too) */
    FILE *f = fopen(host_path("C:\\MW4\\mw4x\\cl_flagrules.txt"), "r"); if (!f) return NULL;
    static char out[400]; const char *res = NULL; char l[512], why[256];
    while (!res && fgets(l, sizeof l, f)) {
        char *tok[24]; int nt = 0; for (char *t = strtok(l, " \t\r\n"); t && nt < 24; t = strtok(NULL, " \t\r\n")) tok[nt++] = t;
        if (nt < 3 || tok[0][0] == '#' || tok[0][0] == ';' || strcasecmp(tok[0], "variant") || strcasecmp(tok[1], m)) continue;
        int ok = 1; why[0] = 0;
        for (int i = 3; i < nt && ok; i++) {
            int neg = tok[i][0] == '!'; const char *fl = tok[i] + neg, *w = ""; int v = evf_value(C, fl, &w);
            if (v == neg) ok = 0;
            size_t k = strlen(why); snprintf(why + k, sizeof why - k, "%s%s=%d(%s)", k ? " " : "", fl, v, w);
        }
        char vp[400]; snprintf(vp, sizeof vp, "%.*s%s.mw4", (int)(b - g), g, tok[2]);
        static char lastmsg[600]; char msg[600];
        if (ok) { FILE *t = fopen(host_path(vp), "rb");
            if (t) { fclose(t); snprintf(out, sizeof out, "%s", vp); res = out; snprintf(msg, sizeof msg, "mission %s -> variant %s [%s]", m, tok[2], why); }
            else snprintf(msg, sizeof msg, "mission %s: variant %s wanted [%s] but %s is missing - original kept", m, tok[2], why, vp); }
        else snprintf(msg, sizeof msg, "mission %s: variant %s not used [%s]", m, tok[2], why);
        if (strcmp(msg, lastmsg)) { snprintf(lastmsg, sizeof lastmsg, "%s", msg); evf_logf("%s", msg); }
    }
    fclose(f); return res;
}
