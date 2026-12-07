/* real guest threads (pthreads) and Win32 synchronisation objects. Each guest thread has its own CPU state,
   a 1 MB guest stack and its own TEB (fs base, thread-local in the lifted code). */
#include <pthread.h>
#include <errno.h>
__thread uint32_t g_teb = TEB_MAIN;
__thread uint32_t host_redir;   /* c413 redirect return target, 0 = none */
static pthread_mutex_t big = PTHREAD_MUTEX_INITIALIZER;     /* protects the object table */
enum { H_FREE, H_EVENT, H_MUTEX, H_SEM, H_THREAD };
struct hobj { int type, manual, signaled, count, max; pthread_t th; uint32_t exitcode, tid; pthread_t owner; int rec; };
#define NH 1024
static struct hobj hobjs[NH];
static pthread_cond_t hcond = PTHREAD_COND_INITIALIZER;     /* one condition for all objects: simple and correct */
static uint32_t h_new(int type) { pthread_mutex_lock(&big); for (int i = 1; i < NH; i++) if (hobjs[i].type == H_FREE) { memset(&hobjs[i], 0, sizeof hobjs[i]); hobjs[i].type = type; pthread_mutex_unlock(&big); return 0x1000 + i; } pthread_mutex_unlock(&big); host_stop("out of handles"); return 0; }
static struct hobj *h_get(uint32_t h) { return (h >= 0x1001 && h < 0x1000 + NH && hobjs[h - 0x1000].type) ? &hobjs[h - 0x1000] : NULL; }
static int h_ready(struct hobj *o) {   /* called with big held */
    switch (o->type) { case H_EVENT: case H_THREAD: return o->signaled; case H_SEM: return o->count > 0;
        case H_MUTEX: return o->count == 0 || pthread_equal(o->owner, pthread_self()); }
    return 1;
}
static void h_take(struct hobj *o) {
    if (o->type == H_EVENT && !o->manual) o->signaled = 0;
    else if (o->type == H_SEM) o->count--;
    else if (o->type == H_MUTEX) { o->count++; o->owner = pthread_self(); }
}
static uint32_t wait_objs(int n, const uint32_t *hs, int all, uint32_t ms) {
    struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl);
    if (ms != 0xffffffffu) { dl.tv_sec += ms / 1000; dl.tv_nsec += (ms % 1000) * 1000000L; if (dl.tv_nsec >= 1000000000L) { dl.tv_sec++; dl.tv_nsec -= 1000000000L; } }
    pthread_mutex_lock(&big);
    for (;;) {
        int ready = -1, nready = 0;
        for (int i = 0; i < n; i++) { struct hobj *o = h_get(hs[i]); if (!o || h_ready(o)) { nready++; if (ready < 0) ready = i; } }
        if (all ? nready == n : ready >= 0) {
            if (all) { for (int i = 0; i < n; i++) { struct hobj *o = h_get(hs[i]); if (o) h_take(o); } ready = 0; }
            else { struct hobj *o = h_get(hs[ready]); if (o) h_take(o); }
            pthread_mutex_unlock(&big); return (uint32_t)ready;
        }
        if (ms == 0) { pthread_mutex_unlock(&big); return 0x102; }
        int r = ms == 0xffffffffu ? pthread_cond_wait(&hcond, &big) : pthread_cond_timedwait(&hcond, &big, &dl);
        if (r == ETIMEDOUT) { pthread_mutex_unlock(&big); return 0x102; }   /* WAIT_TIMEOUT */
    }
}
DEF(k_CreateEventA) { uint32_t h = h_new(H_EVENT); struct hobj *o = h_get(h); o->manual = ARG(1); o->signaled = ARG(2); RET_STD(4, h); }
DEF(k_SetEvent) { pthread_mutex_lock(&big); struct hobj *o = h_get(ARG(0)); if (o) o->signaled = 1; pthread_cond_broadcast(&hcond); pthread_mutex_unlock(&big); RET_STD(1, o != 0); }
DEF(k_ResetEvent) { pthread_mutex_lock(&big); struct hobj *o = h_get(ARG(0)); if (o) o->signaled = 0; pthread_mutex_unlock(&big); RET_STD(1, o != 0); }
DEF(k_CreateMutexA) { uint32_t h = h_new(H_MUTEX); if (ARG(1)) { struct hobj *o = h_get(h); o->count = 1; o->owner = pthread_self(); } RET_STD(3, h); }
DEF(k_ReleaseMutex) { pthread_mutex_lock(&big); struct hobj *o = h_get(ARG(0)); if (o && o->count) o->count--; pthread_cond_broadcast(&hcond); pthread_mutex_unlock(&big); RET_STD(1, 1); }
DEF(k_CreateSemaphoreA) { uint32_t h = h_new(H_SEM); struct hobj *o = h_get(h); o->count = ARG(1); o->max = ARG(2); RET_STD(4, h); }
DEF(k_ReleaseSemaphore) { pthread_mutex_lock(&big); struct hobj *o = h_get(ARG(0)); uint32_t prev = o ? o->count : 0; if (o) o->count += ARG(1);
    if (ARG(2)) W32(ARG(2), prev); pthread_cond_broadcast(&hcond); pthread_mutex_unlock(&big); RET_STD(3, 1); }
DEF(k_WaitForSingleObject) { uint32_t h = ARG(0); stall_check(C, "WaitForSingleObject", h); RET_STD(2, wait_objs(1, &h, 0, ARG(1))); }
DEF(k_WaitForMultipleObjects) { uint32_t n = ARG(0), hs[64]; for (uint32_t i = 0; i < n && i < 64; i++) hs[i] = R32(ARG(1) + 4 * i);
    RET_STD(4, wait_objs((int)n, hs, ARG(2), ARG(3))); }
static int close_sync(uint32_t h) { pthread_mutex_lock(&big); struct hobj *o = h_get(h); if (o && o->type != H_THREAD) o->type = H_FREE; pthread_mutex_unlock(&big); return o != 0; }

/* critical sections: guest CRITICAL_SECTION address -> host recursive mutex (pointer stored in the guest struct's DebugInfo slot index) */
static pthread_mutex_t *cs_tab[8192]; static int n_cs;
static pthread_mutex_t *cs_get(uint32_t cs) {
    uint32_t id = R32(cs + 20);     /* SpinCount field reused as our index (+1) */
    if (id && id <= (uint32_t)n_cs && R32(cs) == 0xC5C5C5C5u) return cs_tab[id - 1];
    pthread_mutex_lock(&big);
    id = R32(cs + 20);
    if (!(id && id <= (uint32_t)n_cs && R32(cs) == 0xC5C5C5C5u)) {
        if (n_cs >= 8192) host_stop("too many critical sections");
        pthread_mutex_t *m = malloc(sizeof *m); pthread_mutexattr_t a; pthread_mutexattr_init(&a); pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
        pthread_mutex_init(m, &a); cs_tab[n_cs++] = m; W32(cs, 0xC5C5C5C5u); W32(cs + 20, n_cs); id = n_cs;
    }
    pthread_mutex_unlock(&big);
    return cs_tab[id - 1];
}
DEF(k_InitializeCriticalSection) { memset(GP(ARG(0)), 0, 24); cs_get(ARG(0)); RET_STD(1, 0); }
DEF(k_DeleteCriticalSection) { RET_STD(1, 0); }
DEF(k_EnterCriticalSection) { pthread_mutex_lock(cs_get(ARG(0))); RET_STD(1, 0); }
DEF(k_LeaveCriticalSection) { pthread_mutex_unlock(cs_get(ARG(0))); RET_STD(1, 0); }
DEF(k_InterlockedIncrement) { RET_STD(1, __atomic_add_fetch((uint32_t *)GP(ARG(0)), 1, __ATOMIC_SEQ_CST)); }
DEF(k_InterlockedDecrement) { RET_STD(1, __atomic_sub_fetch((uint32_t *)GP(ARG(0)), 1, __ATOMIC_SEQ_CST)); }

/* threads */
static __thread uint32_t my_tid = 1238, my_handle;
/* c374: stall detector. When the main thread has not finished a scene for 4 s but keeps calling Sleep / WaitFor..., report
   (every 4 s, up to 12 times) what it waits on and the code addresses on its guest stack, so a hang can be traced */
double r_now_ms(void);
static void stall_check(CPU *C, const char *what, uint32_t h) {
    if (my_handle || !host_last_frame_ms) return;
    double now = r_now_ms(); static double last; static int n;
    if (now - host_last_frame_ms < 4000 || now - last < 4000 || n >= 12) return;
    last = now; n++;
    fprintf(stderr, "[stall] no frame for %.0f s; main thread in %s(", (now - host_last_frame_ms) / 1000, what);
    if (!strcmp(what, "Sleep")) fprintf(stderr, "%u ms)", h);
    else { struct hobj *o = h_get(h); fprintf(stderr, "handle %x: %s, signaled %d, count %d, thread id %u)", h,
        !o ? "invalid" : o->type == H_EVENT ? "event" : o->type == H_MUTEX ? "mutex" : o->type == H_SEM ? "semaphore" : o->type == H_THREAD ? "thread" : "free", o ? o->signaled : 0, o ? o->count : 0, o ? o->tid : 0); }
    fprintf(stderr, " called from %08x; code addresses on the guest stack:", R32(C->esp));
    for (int k = 1, m = 0; k < 400 && m < 24; k++) { uint32_t v = R32(C->esp + 4 * k); if ((v >= 0x401000 && v < 0x742000) || (v >= 0x89e000 && v < 0xd77000)) { fprintf(stderr, " %08x", v); m++; } }
    fprintf(stderr, "\n"); fflush(stderr);
}
static uint32_t next_tid = 1300;
struct tstart { uint32_t fn, param, handle, teb, stack_top, tid; };
static void *thread_main(void *p) {
    struct tstart s = *(struct tstart *)p; free(p);
    g_teb = s.teb; my_tid = s.tid; my_handle = s.handle;
    CPU *C = calloc(1, sizeof(CPU)); C->esp = s.stack_top;
    __asm__ volatile("fninit"); FSETCW(0x27f);
    fprintf(stderr, "[thread %u] start %08x(%08x)\n", s.tid, s.fn, s.param);
    C->esp -= 4; W32(C->esp, s.param);
    guest_call(C, s.fn);                      /* stdcall thread proc */
    fprintf(stderr, "[thread %u] exit %u\n", s.tid, C->eax);
    pthread_mutex_lock(&big); struct hobj *o = h_get(s.handle); if (o) { o->signaled = 1; o->exitcode = C->eax; } pthread_cond_broadcast(&hcond); pthread_mutex_unlock(&big);
    return NULL;
}
static uint32_t start_thread(uint32_t fn, uint32_t param, uint32_t *tid_out) {
    uint32_t h = h_new(H_THREAD);
    struct tstart *s = malloc(sizeof *s); s->fn = fn; s->param = param; s->handle = h;
    uint32_t stk = gheap_alloc(0x100000 + 0x10000); s->stack_top = ((stk + 0x100000) & ~0xfu) - 16;
    s->teb = (rtdata_alloc(0x3000) + 0xfff) & ~0xfffu;
    W32(s->teb, 0xffffffffu); W32(s->teb + 4, s->stack_top + 16); W32(s->teb + 8, stk); W32(s->teb + 0x18, s->teb); W32(s->teb + 0x30, TEB_MAIN + 0x1000);
    pthread_mutex_lock(&big); s->tid = next_tid++; pthread_mutex_unlock(&big);
    W32(s->teb + 0x24, s->tid);
    if (tid_out) *tid_out = s->tid;
    struct hobj *o = h_get(h); o->tid = s->tid;
    pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setstacksize(&a, 8 << 20);
    if (pthread_create(&o->th, &a, thread_main, s)) host_stop("pthread_create failed");
    pthread_detach(o->th);
    return h;
}
DEF(c__beginthreadex) { uint32_t tid; uint32_t h = start_thread(ARG(2), ARG(3), &tid); if (ARG(5)) W32(ARG(5), tid); RET_C(h); }
static void thread_exit(uint32_t code) {
    if (!my_handle) host_stop("main thread called _endthreadex/ExitThread");
    fprintf(stderr, "[thread %u] _endthreadex(%u)\n", my_tid, code);
    pthread_mutex_lock(&big); struct hobj *o = h_get(my_handle); if (o) { o->signaled = 1; o->exitcode = code; } pthread_cond_broadcast(&hcond); pthread_mutex_unlock(&big);
    pthread_exit(NULL);
}
DEF(c__endthreadex) { thread_exit(ARG(0)); }
DEF(k_CreateThread) { uint32_t tid; uint32_t h = start_thread(ARG(2), ARG(3), &tid); if (ARG(5)) W32(ARG(5), tid); RET_STD(6, h); }
DEF(k_ExitThread) { thread_exit(ARG(0)); }
DEF(k_GetCurrentThreadId) { RET_STD(0, my_tid); }
DEF(k_ResumeThread) { RET_STD(1, 1); }
DEF(k_SuspendThread) { RET_STD(1, 0); }
uint32_t host_create_event(int manual, int signaled) { uint32_t h = h_new(H_EVENT); struct hobj *o = h_get(h); o->manual = manual; o->signaled = signaled; return h; }
void host_reset_event(uint32_t h) { pthread_mutex_lock(&big); struct hobj *o = h_get(h); if (o && o->type == H_EVENT) o->signaled = 0; pthread_mutex_unlock(&big); }
void host_set_event(uint32_t h) { pthread_mutex_lock(&big); struct hobj *o = h_get(h); if (o && o->type == H_EVENT) o->signaled = 1; pthread_cond_broadcast(&hcond); pthread_mutex_unlock(&big); }
