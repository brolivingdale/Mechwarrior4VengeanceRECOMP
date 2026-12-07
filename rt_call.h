/* call plumbing for whole-program lifted code */
typedef void (*fn_t)(CPU *);
struct fnent { uint32_t addr; fn_t fn; };
struct impent { uint32_t slot; const char *dll, *name; };
extern const struct fnent FUNCS[];
extern const int NFUNCS;
extern const struct impent IMPORTS[];
void call_guest(CPU *C, uint32_t target);   /* computed call/jmp: look up lifted function or fault */
void call_import(CPU *C, uint32_t slot);    /* host implementation of a Win32/CRT import */
