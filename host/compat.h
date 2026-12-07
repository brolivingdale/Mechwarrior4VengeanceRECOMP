/* POSIX bits the host uses, mapped for MinGW-w64 (Windows build) */
#pragma once
#ifdef _WIN32
#include <direct.h>
#include <io.h>
#define mkdir(p, m) _mkdir(p)
#define realpath(a, b) _fullpath((b), (a), 1024)
#include <time.h>
#include <pthread_time.h>
static inline char *asctime_r_compat(const struct tm *t, char *b) { strcpy(b, asctime(t)); return b; }
#define asctime_r asctime_r_compat
#endif
static inline char *strtok_r_compat(char *s, const char *d, char **st) {
    if (!s) s = *st; if (!s) return NULL;
    s += strspn(s, d); if (!*s) { *st = NULL; return NULL; }
    char *e = s + strcspn(s, d); if (*e) { *e = 0; *st = e + 1; } else *st = NULL; return s;
}
#define strtok_r strtok_r_compat
uint8_t *guest_memory_reserve(void);   /* 4 GB guest address space */
void guest_commit(uint32_t a, uint32_t n);   /* make a guest range usable by host code too (file reads into it etc.) */
