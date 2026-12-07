/* MW4x64 host runtime (prototype, Linux first; the Win32 build replaces the emulated pieces with real APIs) */
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "../rt.h"
#include "../rt_call.h"
#include "compat.h"

/* guest memory map */
#define G_IMAGE_LO   0x00400000u
#define G_IMAGE_HI   0x00d77000u
#define G_STACK_LO   0x00030000u      /* main thread stack: 1 MB, top 0x12fff0 like a real Win32 process */
#define G_STACK_TOP  0x0012fff0u
#define G_HEAP_LO    0x10000000u      /* guest heap for malloc/HeapAlloc/VirtualAlloc/GlobalAlloc */
#define G_HEAP_HI    0x6c000000u      /* c369: was 0x70000000; 0x6c000000-0x70000000 = COM objects */
#define G_COMOBJ_LO  0x6c000000u      /* c369: host COM objects that live for the whole run, away from the game heap */
#define G_COMOBJ_HI  0x70000000u
#define G_HEAP2_LO   0x80000000u      /* c424: high heap arena, used when the low heap is full */
#define G_HEAP2_HI   0xf0000000u
#define G_RTDATA     0x7fe00000u      /* runtime-owned guest data (CRT variables, strings, fake objects) */
#define G_IMPTHUNK   0x7ff00000u      /* one magic address per import: IAT slots hold these */
#define G_RET_MAGIC  0x7fffff00u      /* return address used when the host calls guest code */

#define ARG(n) R32(C->esp + 4 + 4 * (n))
/* stdcall: callee pops return address + n args */
#define RET_STD(n, v) do { C->eax = (uint32_t)(v); C->esp += 4 + 4 * (n); return; } while (0)
/* cdecl: callee pops only the return address */
#define RET_C(v) do { C->eax = (uint32_t)(v); C->esp += 4; return; } while (0)
#define GSTR(a) ((char *)GP(a))
static inline uint32_t H2G(const void *p) { return (uint32_t)((const uint8_t *)p - MEM); }

extern int trace_imports;
uint32_t gheap_top(void);
uint32_t gheap_alloc(uint32_t n);
void gheap_free(uint32_t a);
uint32_t gheap_size(uint32_t a);
uint32_t comobj_alloc(uint32_t n);
uint32_t rtdata_alloc(uint32_t n);
uint32_t rtdata_str(const char *s);
void guest_call(CPU *C, uint32_t fn);           /* call guest code from the host (args already pushed) */
void host_stop(const char *why, ...);
extern int host_portable_launch;
const char *host_path(const char *gpath);      /* guest Windows path -> host path */
typedef void (*imp_fn)(CPU *);
imp_fn find_import_impl(const char *dll, const char *name, uint32_t *data_slot_value);
int guest_printf(char *out, size_t cap, uint32_t fmt, uint32_t argp);   /* MSVCRT-style formatting from guest varargs */
