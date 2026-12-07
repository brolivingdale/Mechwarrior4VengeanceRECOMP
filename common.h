/* shared between the 32-bit original-code harness and the 64-bit lifted-code harness:
   identical guest memory layout and inputs from the same seed */
#define SCR 0x10000000u
#define SCR_N 0x100000u
#define STK 0x20000000u
#define STK_N 0x100000u
#define RET_MAGIC 0x30000000u
#define ESP0 (STK + 0xF0000u)
static uintptr_t BASE;
#define P8(a) ((unsigned char *)(BASE + (uintptr_t)(unsigned)(a)))
#define P32(a) ((unsigned *)(BASE + (uintptr_t)(unsigned)(a)))
static unsigned rs;
static unsigned rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static unsigned val(void) {
    unsigned k = rnd() & 7;
    if (k < 5) return SCR + ((rnd() % (SCR_N - 0x1000)) & ~3u);        /* pointer into scratch */
    if (k == 5) return rnd() & 0xff;                                  /* small int */
    if (k == 6) { union { float f; unsigned u; } x; x.f = (float)((int)(rnd() % 20001) - 10000) / 100.0f; return x.u; } /* float */
    { unsigned v = rnd(); if ((v >> 24) == 0x70) v ^= 0x01000000u; return v; }   /* never inside the 32-bit harness itself */
}
static void fill(unsigned seed, unsigned *regs) {
    rs = seed * 2654435761u + 12345u; if (!rs) rs = 1;
    for (unsigned a = SCR; a < SCR + SCR_N; a += 4) *P32(a) = val();
    for (unsigned a = STK; a < STK + STK_N; a += 4) *P32(a) = val();
    for (int i = 0; i < 8; i++) regs[i] = val();
    regs[4] = ESP0;                   /* esp */
    *P32(ESP0) = RET_MAGIC;
}
static unsigned fnv(unsigned h, unsigned a, unsigned n) {
    const unsigned *p = P32(a);
    for (unsigned i = 0; i < n / 4; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}
static unsigned memhash(void) {
    unsigned h = 2166136261u;
    h = fnv(h, 0x786000u, 0x89e000u - 0x786000u);
    h = fnv(h, 0x89e000u, 0xd77000u - 0x89e000u);
    h = fnv(h, SCR, SCR_N);
    h = fnv(h, STK, STK_N);
    return h;
}
static void hex8(char *o, unsigned v) { for (int k = 7; k >= 0; k--) { int d = (v >> (4 * k)) & 15; *o++ = d < 10 ? '0' + d : 'a' + d - 10; } }
/* record: "addr case eax ecx edx ebx esp ebp esi edi mem depth st0(20 hex)..." */
static int record(char *o, unsigned fn, unsigned c, const unsigned *r, unsigned mh, int depth, const unsigned char *st) {
    char *s = o;
    hex8(o, fn); o += 8; *o++ = ' '; hex8(o, c); o += 8;
    for (int i = 0; i < 8; i++) { *o++ = ' '; hex8(o, r[i]); o += 8; }
    *o++ = ' '; hex8(o, mh); o += 8;
    *o++ = ' '; *o++ = '0' + depth;
    for (int k = 0; k < depth; k++) {
        *o++ = ' ';
        for (int b = 9; b >= 0; b--) { unsigned v = st[k * 10 + b]; *o++ = "0123456789abcdef"[v >> 4]; *o++ = "0123456789abcdef"[v & 15]; }
    }
    *o++ = '\n';
    return (int)(o - s);
}
