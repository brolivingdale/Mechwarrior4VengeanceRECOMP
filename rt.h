/* runtime for lifted MW4 code (prototype): guest memory at MEM + 32-bit address, host x87 for FPU */
#include <stdint.h>
#include <string.h>
#include <setjmp.h>
/* c401: the 4 GB guest space is reserved at a fixed host address, so MEM is a constant: guest loads/stores no longer
   reload a global pointer after every store (any store may alias it). -DMW4X64_MEMVAR = old variable base. */
#ifdef MW4X64_MEMVAR
extern uint8_t *MEM;
#else
#define MEM_FIXED_BASE 0x100000000000ull
#define MEM ((uint8_t *)MEM_FIXED_BASE)
#endif
/* c384: the x87 stack is kept in host doubles (SSE) instead of long double: the lifted x87 code ran 4-6x slower than
   it needs to, mostly from 80-bit loads/stores. The game runs with the MSVC default control word (53-bit precision), so
   double arithmetic gives the same results. Conversions to integers (fist), frndint and the transcendental functions
   still go through the host x87 (rounding mode from the game's control word). Build with -DFPT_LONG for the old way. */
#ifdef FPT_LONG
typedef long double FPT;
#else
typedef double FPT;
#endif
/* c409: lifted functions take "CPUR C": the CPU struct is host memory, never inside the guest window, so guest loads /
   stores cannot change it and the compiler may keep CPU fields in registers (with ThinLTO it then removes most of the
   register copying around calls into small inlined functions). -DMW4X64_NORESTRICT = plain pointer (A/B test). */
#ifdef MW4X64_NORESTRICT
#define CPUR struct CPU *
#else
#define CPUR struct CPU *__restrict
#endif
typedef struct CPU {
    uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi;
    uint32_t cf, zf, sf, of, pf;
    FPT fp[8];
    uint32_t top, c0, c1, c2, c3;
    union { float f[4]; double d[2]; uint32_t u[4]; int32_t i[4]; uint64_t q[2]; } xmm[8];
    union { uint64_t q; uint32_t u[2]; int32_t i[2]; int16_t h[4]; } mm[8];   /* MMX kept separate from the x87 stack */
} CPU;
typedef uint8_t  __attribute__((may_alias)) u8a;
typedef uint16_t __attribute__((may_alias, aligned(1))) u16a;
typedef uint32_t __attribute__((may_alias, aligned(1))) u32a;
typedef uint64_t __attribute__((may_alias, aligned(1))) u64a;
typedef float    __attribute__((may_alias, aligned(1))) f32a;
typedef double   __attribute__((may_alias, aligned(1))) f64a;
#define GP(a) (MEM + (uint32_t)(a))
#define R8(a)  ((uint32_t)*(u8a *)GP(a))
#define R16(a) ((uint32_t)*(u16a *)GP(a))
#define R32(a) (*(u32a *)GP(a))
#define R64(a) (*(u64a *)GP(a))
#define W8(a, v)  (*(u8a *)GP(a) = (uint8_t)(v))
#define W16(a, v) (*(u16a *)GP(a) = (uint16_t)(v))
#define W32(a, v) (*(u32a *)GP(a) = (uint32_t)(v))
#define W64(a, v) (*(u64a *)GP(a) = (uint64_t)(v))
#define RF32(a) (*(f32a *)GP(a))
#define RF64(a) (*(f64a *)GP(a))
#define WF32(a, v) (*(f32a *)GP(a) = (v))
#define WF64(a, v) (*(f64a *)GP(a) = (v))
static inline FPT RF80(uint32_t a) { long double v = 0; memcpy(&v, GP(a), 10); return (FPT)v; }
static inline void WF80(uint32_t a, long double v) { memcpy(GP(a), &v, 10); }
static inline uint32_t PAR(uint32_t r) { return !__builtin_parity(r & 0xff); }
void guest_fault(uint32_t at);
void guest_int3(uint32_t at);   /* assert breakpoint in the original: log and continue */
#define TEB_MAIN 0x7ffde000u   /* main thread TEB: fs:0 = SEH chain head */
extern __thread uint32_t g_teb;   /* current thread's TEB (fs base) */
extern __thread uint32_t host_redir;   /* c413: mod helper jumped into its caller (see lift.py REDIR_JMP) */
#define TEB_BASE g_teb
#define GUEST_FAULT(a) guest_fault(a)

/* x87: stack values live in host long double (80-bit x87 registers on x86-64 GCC/Clang, MinGW too) */
#define FPU_LOCALS FPT *F = C->fp; uint32_t T = C->top
#define FPU_SAVE C->top = T
#define ST(i) F[(T + (i)) & 7]
#define FPUSH(v) do { FPT _v = (v); T = (T - 1) & 7; F[T] = _v; } while (0)
#define FPOP T = (T + 1) & 7
#define FINIT do { T = 0; FSETCW(0x37f); } while (0)
#define FCOM(x, y) do { FPT _a = (x), _b = (y); \
    if (_a != _a || _b != _b) { C->c3 = C->c2 = C->c0 = 1; } \
    else { C->c3 = _a == _b; C->c2 = 0; C->c0 = _a < _b; } } while (0)
#define FCOMI(x, y) do { FPT _a = (x), _b = (y); \
    if (_a != _a || _b != _b) { zf = pf = cf = 1; } else { zf = _a == _b; pf = 0; cf = _a < _b; } of = sf = 0; } while (0)
static inline uint32_t host_fsw(void) { uint16_t s; __asm__ volatile("fnstsw %0" : "=m"(s)); return s; }
#define FSW ((host_fsw() & 0x00ffu) | (C->c3 << 14) | ((T & 7) << 11) | (C->c2 << 10) | (C->c1 << 9) | (C->c0 << 8))
#define FSWT(t) ((host_fsw() & 0x00ffu) | (C->c3 << 14) | (((t) & 7) << 11) | (C->c2 << 10) | (C->c1 << 9) | (C->c0 << 8))   /* c392 fpu_static */
static inline uint32_t FGETCW(void) { uint16_t c; __asm__ volatile("fnstcw %0" : "=m"(c)); return c; }
static inline void FSETCW(uint32_t v) { uint16_t c = (uint16_t)v; __asm__ volatile("fldcw %0" : : "m"(c)); }
#define FXAM do { FPT _a = ST(0); int _c = __builtin_fpclassify(0,1,2,3,4,_a); \
    C->c1 = __builtin_signbit(_a) != 0; \
    switch (_c) { case 0: C->c3=0;C->c2=0;C->c0=1; break; case 1: C->c3=0;C->c2=1;C->c0=1; break; \
    case 2: C->c3=0;C->c2=1;C->c0=0; break; case 3: C->c3=1;C->c2=1;C->c0=0; break; default: C->c3=1;C->c2=0;C->c0=0; } } while (0)
static inline int16_t FIST16(long double v) { int16_t r; __asm__ volatile("fists %0" : "=m"(r) : "t"(v)); return r; }
static inline int32_t FIST32(long double v) { int32_t r; __asm__ volatile("fistl %0" : "=m"(r) : "t"(v)); return r; }
static inline int64_t FIST64(long double v) { int64_t r; __asm__ volatile("fld %%st(0)\n fistpll %0" : "=m"(r) : "t"(v)); return r; }
#define X87_1(ins, x) ({ long double _r = (x); __asm__ volatile(ins : "+t"(_r)); _r; })
#define X87_C(ins) ({ long double _r; __asm__ volatile(ins : "=t"(_r)); _r; })
#ifdef FPT_LONG
#define FSQRT(x) X87_1("fsqrt", x)
#else
#define FSQRT(x) __builtin_sqrt(x)   /* c384 */
#endif
/* st0 op st1 -> result replaces st1, pops (fpatan, fyl2x) */
#define X87_2(ins, x0, x1) ({ long double _r, _a = (x0), _b = (x1); __asm__ volatile(ins : "=t"(_r) : "0"(_a), "u"(_b) : "st(1)"); _r; })
/* st0 op st1 -> result in st0, st1 kept (fscale, fprem) */
#define X87_2K(ins, x0, x1) ({ long double _r = (x0), _b = (x1); __asm__ volatile(ins : "+t"(_r) : "u"(_b)); _r; })
/* fptan: returns C2 (1 = finite operand >= 2^63: unchanged, nothing pushed) */
static inline int FPTAN(long double x, long double *out) {
    if (__builtin_isfinite(x) && __builtin_fabsl(x) >= 0x1p63L) { *out = x; return 1; }
    long double t, one;
    __asm__ volatile("fptan" : "=t"(one), "=u"(t) : "0"(x));   /* st0 = 1.0, st1 = tan */
    *out = t; (void)one; return 0; }
/* fnsave/frstor/fnstenv/fldenv on the emulated stack (32-bit protected-mode layout) */
static inline void FNSTENV(CPU *C, uint32_t a) {
    uint32_t depth = (8 - C->top) & 7, tw = 0;
    for (uint32_t k = 0; k < 8; k++) { uint32_t phys = k; uint32_t rel = (phys - C->top) & 7; if (rel >= depth) tw |= 3u << (2 * phys); }
    memset(GP(a), 0, 28);
    W32(a, FGETCW() | 0xffff0000u);
    W32(a + 4, ((host_fsw() & 0xc0ffu) | (C->c3 << 14) | ((C->top & 7) << 11) | (C->c2 << 10) | (C->c1 << 9) | (C->c0 << 8)) | 0xffff0000u);
    W32(a + 8, tw | 0xffff0000u);
}
static inline void FLDENV(CPU *C, uint32_t a) {
    FSETCW(R16(a)); uint32_t sw = R16(a + 4);
    C->top = (sw >> 11) & 7; C->c0 = (sw >> 8) & 1; C->c1 = (sw >> 9) & 1; C->c2 = (sw >> 10) & 1; C->c3 = (sw >> 14) & 1;
}
static inline void FNSAVE(CPU *C, uint32_t a) {
    FNSTENV(C, a);
    for (int k = 0; k < 8; k++) { long double v = C->fp[(C->top + k) & 7]; memcpy(GP(a + 28 + 10 * k), &v, 10); }
    C->top = 0; C->c0 = C->c1 = C->c2 = C->c3 = 0; FSETCW(0x37f);
}
static inline void FRSTOR(CPU *C, uint32_t a) {
    FLDENV(C, a);
    for (int k = 0; k < 8; k++) { long double v = 0; memcpy(&v, GP(a + 28 + 10 * k), 10); C->fp[(C->top + k) & 7] = v; }
}
#define RF32B(a) RF32(a)
static inline void W128(uint32_t a, const void *p) { memcpy(GP(a), p, 16); }
static inline void R128(void *p, uint32_t a) { memcpy(p, GP(a), 16); }
static inline int16_t SAT16(int32_t v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)v; }
static inline int32_t SSE_CVTT32(double v) { if (!(v > -2147483649.0 && v < 2147483648.0)) return (int32_t)0x80000000; return (int32_t)v; }
static inline int32_t SSE_CVT32(double v) { if (!(v > -2147483649.0 && v < 2147483648.0)) return (int32_t)0x80000000; return (int32_t)__builtin_rint(v); }

void host_trace(CPU *C, uint32_t at);   /* diagnostic hook at the entry of functions listed in trace_funcs.txt */
jmp_buf *host_setjmp_arm(CPU *C);   /* lifted setjmp call sites */
void host_setjmp_done(CPU *C);
void call_guest_jmp(CPU *C, uint32_t t);
extern int host_ff;   /* 1 = flags flow between the mod's patch code and its callers (MW4X64_FLAGFLOW=0 turns it off) */   /* computed jmp (tail): may be a hand-made return */
