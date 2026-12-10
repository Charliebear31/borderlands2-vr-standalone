/* MSVCR100.dll / MSVCP100.dll: the C runtime functions Borderlands2VR.exe imports (all 162 + 4),
 * Windows x64 convention (host.h). Based on fgm/host/shims_crt.c; pointers are host pointers. */
#include "shim.h"
#include <math.h>
#include <ctype.h>
#include <time.h>
#include <errno.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#ifdef _WIN32
#include <direct.h>
#include <sys/utime.h>
#else
#include <utime.h>
#endif

#define S(name) static void shim_MSVCR100_##name(Cpu *c)
#define E(name) { "MSVCR100", #name, shim_MSVCR100_##name }
#define EX(sym, fn) { "MSVCR100", sym, fn }

/* ---- imported variables: the import slot holds the address of the variable ---- */
static uint64_t *v_acmdln; static int32_t *v_commode, *v_fmode;
uint64_t crt_data_import(const char *name) {
    if (!v_acmdln) {
        v_acmdln = calloc(1, 8); *v_acmdln = GA(strdup("Borderlands2VR.exe"));
        v_commode = calloc(1, 4); v_fmode = calloc(1, 4);
    }
    if (!strcmp(name, "_acmdln")) return GA(v_acmdln);
    if (!strcmp(name, "_commode")) return GA(v_commode);
    if (!strcmp(name, "_fmode")) return GA(v_fmode);
    return 0;
}

/* ---- startup / exit ---- */
S(__set_app_type) { RET(0); }
S(__setusermatherr) { RET(0); }
S(_configthreadlocale) { RET(0); }
S(__crt_debugger_hook) { RET(0); }
S(_set_abort_behavior) { RET(0); }
S(_set_invalid_parameter_handler) { RET(0); }
S(_set_purecall_handler) { RET(0); }
S(_initterm) {
    uint64_t p = ARG(0), end = ARG(1);
    for (; p < end; p += 8) if (M8(p)) guest_call(c, M8(p), 0);
    RET(0);
}
S(_initterm_e) {
    uint64_t p = ARG(0), end = ARG(1); uint32_t r = 0;
    for (; p < end && !r; p += 8) if (M8(p)) r = (uint32_t)guest_call(c, M8(p), 0);
    RET(r);
}
S(__getmainargs) {
    static uint64_t argv[2], envp[1];
    argv[0] = *v_acmdln; argv[1] = 0; envp[0] = 0;
    M4(ARG(0)) = 1; M8(ARG(1)) = GA(argv); M8(ARG(2)) = GA(envp);
    RET(0);
}
static uint64_t atexit_fns[1024]; static int n_atexit;
static pthread_mutex_t atexit_mx = PTHREAD_MUTEX_INITIALIZER;
S(_onexit) { uint64_t f = ARG(0); pthread_mutex_lock(&atexit_mx); if (n_atexit < 1024) atexit_fns[n_atexit++] = f; pthread_mutex_unlock(&atexit_mx); RET(f); }
S(__dllonexit) { uint64_t f = ARG(0); pthread_mutex_lock(&atexit_mx); if (n_atexit < 1024) atexit_fns[n_atexit++] = f; pthread_mutex_unlock(&atexit_mx); RET(f); }
static void run_atexit(Cpu *c) { while (n_atexit > 0) guest_call(c, atexit_fns[--n_atexit], 0); }
S(exit) { uint32_t code = (uint32_t)ARG(0); run_atexit(c); host_log("game called exit(%u)", code); exit((int)code); }
S(_exit) { host_log("game called _exit(%u)", (unsigned)ARG(0)); exit((int)ARG(0)); }
S(abort) { host_fatal("game called abort() (return address %016llx)", (unsigned long long)M8(RSP)); }
S(_cexit) { run_atexit(c); RET(0); }
S(_amsg_exit) { host_fatal("C runtime error %u (_amsg_exit)", (unsigned)ARG(0)); }
S(_purecall) { host_fatal("pure virtual function call (return address %016llx)", (unsigned long long)M8(RSP)); }
S(_XcptFilter) { RET(0); }
S(_lock) { RET(0); }
S(_unlock) { RET(0); }
static __thread int t_errno;
S(_errno) { RET(GA(&t_errno)); }
/* exception machinery: Windows calls these while an exception unwinds; none is supported yet,
 * so reaching one stops the run with its name (the game's own crash path) */
S(__C_specific_handler) { host_fatal("__C_specific_handler reached (structured exception)"); }
S(__CxxFrameHandler3) { host_fatal("__CxxFrameHandler3 reached (C++ exception)"); }
/* _CxxThrowException(object, ThrowInfo*). x64 ThrowInfo holds image-relative offsets:
 * pCatchableTypeArray at +12 -> { count, RVA[] } -> CatchableType { properties, pType RVA } ->
 * TypeDescriptor { vftable, spare, name at +16 }. eh.c finds the catch and resumes there. */
S(_CxxThrowException) { eh_throw(c, ARG(0), ARG(1)); }   /* eh.c; UE3's appThrowf throws a TCHAR* */
S(_setjmp) { host_fatal("_setjmp is not supported yet (return address %016llx)", (unsigned long long)M8(RSP)); }
S(longjmp) { host_fatal("longjmp is not supported yet"); }
static void sh_terminate(Cpu *c) { (void)c; host_fatal("terminate() called"); }
static void sh_type_info_dtor(Cpu *c) { RET_VOID(); }

/* std::exception (MSVCR100's): { vftable*, const char *_Mywhat, bool _Mydofree } */
static uint64_t exc_vtbl[2];
static void exc_vdtor(Cpu *c) {        /* scalar deleting destructor(this, flags) */
    uint64_t t = ARG(0);
    if (M1(t + 16) && M8(t + 8)) free(GP(M8(t + 8)));
    if (ARG(1) & 1) free(GP(t));
    RET(t);
}
static void exc_what(Cpu *c) { uint64_t t = ARG(0); RET(M8(t + 8) ? M8(t + 8) : GA("Unknown exception")); }
static void exc_init_vtbl(void) {
    if (!exc_vtbl[0]) { exc_vtbl[0] = stub_new("MSVCR100", "exception::`scalar deleting destructor'", exc_vdtor);
                        exc_vtbl[1] = stub_new("MSVCR100", "exception::what", exc_what); }
}
static void exc_ctor_default(Cpu *c) { uint64_t t = ARG(0); exc_init_vtbl(); M8(t) = GA(exc_vtbl); M8(t + 8) = 0; M1(t + 16) = 0; RET(t); }
static void exc_ctor_str(Cpu *c) {     /* exception(const char *const &) */
    uint64_t t = ARG(0), pp = ARG(1); exc_init_vtbl(); M8(t) = GA(exc_vtbl);
    const char *s = M8(pp) ? GP(M8(pp)) : 0;
    M8(t + 8) = s ? GA(strdup(s)) : 0; M1(t + 16) = s ? 1 : 0; RET(t);
}
static void exc_ctor_copy(Cpu *c) {    /* exception(const exception &) */
    uint64_t t = ARG(0), o = ARG(1); exc_init_vtbl(); M8(t) = GA(exc_vtbl);
    if (M1(o + 16) && M8(o + 8)) { M8(t + 8) = GA(strdup(GP(M8(o + 8)))); M1(t + 16) = 1; }
    else { M8(t + 8) = M8(o + 8); M1(t + 16) = 0; }
    RET(t);
}
static void exc_dtor(Cpu *c) { uint64_t t = ARG(0); if (M1(t + 16) && M8(t + 8)) free(GP(M8(t + 8))); M8(t + 8) = 0; RET_VOID(); }
static void exc_what_direct(Cpu *c) { exc_what(c); }

/* ---- memory and strings: the host C library works directly on guest memory ---- */
S(malloc) { RET(GA(malloc(ARG(0) ? ARG(0) : 1))); }
S(free) { free(ARGP(0)); RET(0); }
S(realloc) { RET(GA(realloc(ARGP(0), ARG(1)))); }
S(memcpy) { memcpy(ARGP(0), ARGP(1), ARG(2)); RET(ARG(0)); }
S(memmove) { memmove(ARGP(0), ARGP(1), ARG(2)); RET(ARG(0)); }
S(memset) { memset(ARGP(0), (int)ARG(1), ARG(2)); RET(ARG(0)); }
S(memcmp) { int r = memcmp(ARGP(0), ARGP(1), ARG(2)); RET((uint64_t)(int64_t)(r < 0 ? -1 : r > 0)); }
#define PRET(expr) do { const void *r_ = (expr); RET(GA(r_)); } while (0)
#define IRET(v) RET((uint64_t)(int64_t)(int)(v))
S(strchr) { PRET(strchr(ARGP(0), (int)ARG(1))); }
S(strrchr) { PRET(strrchr(ARGP(0), (int)ARG(1))); }
S(strstr) { PRET(strstr(ARGP(0), ARGP(1))); }
S(strncmp) { int r = strncmp(ARGP(0), ARGP(1), ARG(2)); IRET(r < 0 ? -1 : r > 0); }
S(strncpy) { strncpy(ARGP(0), ARGP(1), ARG(2)); RET(ARG(0)); }
S(strncat) { strncat(ARGP(0), ARGP(1), ARG(2)); RET(ARG(0)); }
S(strcspn) { RET(strcspn(ARGP(0), ARGP(1))); }
S(strspn) { RET(strspn(ARGP(0), ARGP(1))); }
S(_strdup) { RET(ARG(0) ? GA(strdup(ARGP(0))) : 0); }
static int ci_cmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        int x = tolower((unsigned char)a[i]), y = tolower((unsigned char)b[i]);
        if (x != y) return x < y ? -1 : 1;
        if (!x) break;
    }
    return 0;
}
S(_stricmp) { IRET(ci_cmp(ARGP(0), ARGP(1), (size_t)-1)); }
#define TRUNCATE ((uint64_t)-1)
S(strcpy_s) {
    char *d = ARGP(0); uint64_t cap = ARG(1); const char *s = ARGP(2);
    if (!d || !cap) RET(22);
    if (strlen(s) >= cap) { d[0] = 0; RET(34); }
    strcpy(d, s); RET(0);
}
S(strcat_s) {
    char *d = ARGP(0); uint64_t cap = ARG(1); const char *s = ARGP(2);
    size_t dl = strnlen(d, cap);
    if (dl == cap || dl + strlen(s) >= cap) { if (cap) d[0] = 0; RET(34); }
    strcpy(d + dl, s); RET(0);
}
S(strncpy_s) {
    char *d = ARGP(0); uint64_t cap = ARG(1), n = ARG(3); const char *s = ARGP(2);
    if (!d || !cap) RET(22);
    size_t len = s ? strlen(s) : 0;
    if (n != TRUNCATE && len > n) len = n;
    if (len >= cap) { if (n == TRUNCATE) { memcpy(d, s, cap - 1); d[cap - 1] = 0; RET(80); } d[0] = 0; RET(34); }
    memcpy(d, s, len); d[len] = 0; RET(0);
}
S(isxdigit) { RET(ARG(0) < 256 && isxdigit((int)ARG(0)) ? 0x80 : 0); }
S(isspace) { RET(ARG(0) < 256 && isspace((int)ARG(0)) ? 8 : 0); }
S(isdigit) { RET(ARG(0) < 256 && isdigit((int)ARG(0)) ? 4 : 0); }
S(tolower) { uint32_t v = (uint32_t)ARG(0); RET(v < 256 ? (uint32_t)tolower((int)v) : v); }
S(iswpunct) { uint32_t v = (uint32_t)ARG(0) & 0xffff; RET(v < 128 && ispunct((int)v) ? 0x10 : 0); }
S(_ismbblead) { RET(0); }
S(atoi) { IRET(atoi(ARGP(0))); }
S(atof) { RET_D(atof(ARGP(0))); }
#define ENDP(e, s0) do { if (ARG(1)) M8(ARG(1)) = GA(e); } while (0)
S(strtol) { char *e; long long v = strtoll(ARGP(0), &e, (int)ARG(2)); if (v > 0x7fffffffLL) v = 0x7fffffffLL; if (v < -0x80000000LL) v = -0x80000000LL; ENDP(e, 0); IRET(v); }
S(strtoul) { char *e; unsigned long long v = strtoull(ARGP(0), &e, (int)ARG(2)); if (v > 0xffffffffULL) v = 0xffffffffULL; ENDP(e, 0); RET((uint32_t)v); }
S(_strtoui64) { char *e; unsigned long long v = strtoull(ARGP(0), &e, (int)ARG(2)); ENDP(e, 0); RET(v); }
S(strtod) { char *e; double v = strtod(ARGP(0), &e); ENDP(e, 0); RET_D(v); }
S(_itoa_s) {
    int v = (int)ARG(0); char *d = ARGP(1); uint64_t cap = ARG(2); unsigned radix = (unsigned)ARG(3);
    char tmp[40]; int n = 0; unsigned u = (radix == 10 && v < 0) ? (unsigned)-v : (unsigned)v;
    do { unsigned r = u % radix; tmp[n++] = (char)(r < 10 ? '0' + r : 'a' + r - 10); u /= radix; } while (u);
    if (radix == 10 && v < 0) tmp[n++] = '-';
    if ((uint64_t)n >= cap) { if (cap) d[0] = 0; RET(34); }
    for (int i = 0; i < n; i++) d[i] = tmp[n - 1 - i];
    d[n] = 0; RET(0);
}
S(ldiv) { int32_t a = (int32_t)ARG(0), b = (int32_t)ARG(1); int32_t q = b ? a / b : 0, r = b ? a % b : 0; RET((uint64_t)(uint32_t)q | (uint64_t)(uint32_t)r << 32); }
/* MSVC's rand: this exact generator, per thread as in MSVCR100's multithreaded CRT */
static __thread uint32_t rand_seed = 1;
S(srand) { rand_seed = (uint32_t)ARG(0); RET(0); }
S(rand) { rand_seed = rand_seed * 214013u + 2531011u; RET((rand_seed >> 16) & 0x7fff); }
S(getenv) { RET(0); }

/* ---- wide strings (UTF-16) ---- */
static int gw_cmp(const gwchar *a, const gwchar *b, size_t n, int ci) {
    for (size_t i = 0; i < n; i++, a++, b++) {
        unsigned x = *a, y = *b;
        if (ci) { if (x < 128) x = (unsigned)tolower((int)x); if (y < 128) y = (unsigned)tolower((int)y); }
        if (x != y) return x < y ? -1 : 1;
        if (!x) return 0;
    }
    return 0;
}
S(wcscoll) { IRET(gw_cmp(ARGP(0), ARGP(1), (size_t)-1, 0)); }
S(_wcsicoll) { IRET(gw_cmp(ARGP(0), ARGP(1), (size_t)-1, 1)); }
S(_wcsicmp) { IRET(gw_cmp(ARGP(0), ARGP(1), (size_t)-1, 1)); }
S(_wcsnicmp) { IRET(gw_cmp(ARGP(0), ARGP(1), ARG(2), 1)); }
S(wcschr) { gwchar *s = ARGP(0); gwchar ch = (gwchar)ARG(1); for (;; s++) { if (*s == ch) RET(GA(s)); if (!*s) RET(0); } }
S(wcsrchr) { gwchar *s = ARGP(0), *last = 0; gwchar ch = (gwchar)ARG(1); for (;; s++) { if (*s == ch) last = s; if (!*s) break; } RET(GA(last)); }
S(wcsstr) {
    gwchar *h = ARGP(0); const gwchar *n = ARGP(1); size_t nl = gw_len(n);
    for (;; h++) { if (!memcmp(h, n, nl * 2)) RET(GA(h)); if (!*h) break; }
    RET(0);
}
S(wcsnlen) { const gwchar *s = ARGP(0); uint64_t n = ARG(1), i = 0; while (i < n && s[i]) i++; RET(i); }
S(wcscpy_s) {
    gwchar *d = ARGP(0); uint64_t cap = ARG(1); const gwchar *s = ARGP(2);
    if (!d || !cap) RET(22);
    size_t len = gw_len(s);
    if (len >= cap) { d[0] = 0; RET(34); }
    memcpy(d, s, (len + 1) * 2); RET(0);
}
S(wcscat_s) {
    gwchar *d = ARGP(0); uint64_t cap = ARG(1); const gwchar *s = ARGP(2);
    size_t dl = 0; while (dl < cap && d[dl]) dl++;
    size_t sl = gw_len(s);
    if (dl == cap || dl + sl >= cap) { if (cap) d[0] = 0; RET(34); }
    memcpy(d + dl, s, (sl + 1) * 2); RET(0);
}
S(wcsncpy_s) {
    gwchar *d = ARGP(0); uint64_t cap = ARG(1), n = ARG(3); const gwchar *s = ARGP(2);
    if (!d || !cap) RET(22);
    size_t len = s ? gw_len(s) : 0;
    if (n != TRUNCATE && len > n) len = n;
    if (len >= cap) { if (n == TRUNCATE) { memcpy(d, s, (cap - 1) * 2); d[cap - 1] = 0; RET(80); } d[0] = 0; RET(34); }
    memcpy(d, s, len * 2); d[len] = 0; RET(0);
}
S(wcsncat_s) {
    gwchar *d = ARGP(0); uint64_t cap = ARG(1), n = ARG(3); const gwchar *s = ARGP(2);
    size_t dl = 0; while (dl < cap && d[dl]) dl++;
    if (dl == cap) RET(22);
    size_t len = gw_len(s);
    if (n != TRUNCATE && len > n) len = n;
    if (dl + len >= cap) { if (n == TRUNCATE) { size_t k = cap - 1 - dl; memcpy(d + dl, s, k * 2); d[cap - 1] = 0; RET(80); } d[0] = 0; RET(34); }
    memcpy(d + dl, s, len * 2); d[dl + len] = 0; RET(0);
}
/* wide -> number: convert the ASCII prefix and reuse the narrow parsers */
static size_t wnarrow(const gwchar *s, char *t, size_t cap) { size_t i = 0; while (s[i] && i + 1 < cap) { t[i] = s[i] < 128 ? (char)s[i] : '?'; i++; } t[i] = 0; return i; }
S(_wtoi) { char t[80]; wnarrow(ARGP(0), t, sizeof t); IRET(atoi(t)); }
S(_wtoi64) { char t[80]; wnarrow(ARGP(0), t, sizeof t); RET((uint64_t)strtoll(t, 0, 10)); }
S(_wtof) { char t[120]; wnarrow(ARGP(0), t, sizeof t); RET_D(atof(t)); }
S(wcstod) { char t[120], *e; wnarrow(ARGP(0), t, sizeof t); double v = strtod(t, &e); if (ARG(1)) M8(ARG(1)) = ARG(0) + 2 * (uint64_t)(e - t); RET_D(v); }
S(wcstoul) { char t[80], *e; wnarrow(ARGP(0), t, sizeof t); unsigned long long v = strtoull(t, &e, (int)ARG(2)); if (v > 0xffffffffULL) v = 0xffffffffULL; if (ARG(1)) M8(ARG(1)) = ARG(0) + 2 * (uint64_t)(e - t); RET((uint32_t)v); }
S(_wcstoui64) { char t[80], *e; wnarrow(ARGP(0), t, sizeof t); unsigned long long v = strtoull(t, &e, (int)ARG(2)); if (ARG(1)) M8(ARG(1)) = ARG(0) + 2 * (uint64_t)(e - t); RET(v); }

/* ---- printf family ---- */
static FILE *hf(uint64_t g);
static int snp(char *d, uint64_t cap, uint64_t count, const char *f, uint64_t va, int msvc_s) {
    int n = g_vformat(0, 0, f, va);
    char *t = malloc((size_t)n + 1);
    g_vformat(t, (size_t)n + 1, f, va);
    int r = n;
    if (!msvc_s) {                                  /* _snprintf/_vsnprintf: no terminator when full, -1 */
        if ((uint64_t)n < cap) memcpy(d, t, (size_t)n + 1);
        else { memcpy(d, t, cap); r = -1; }
    } else {                                        /* _s forms: count = max chars or _TRUNCATE */
        uint64_t lim = (count == TRUNCATE || count >= cap) ? cap - 1 : count;
        if ((uint64_t)n > lim) { memcpy(d, t, lim); d[lim] = 0; r = -1; } else memcpy(d, t, (size_t)n + 1);
    }
    free(t);
    return r;
}
static int snpw(gwchar *d, uint64_t cap, uint64_t count, const gwchar *f, uint64_t va, int msvc_s) {
    int n = g_vformat_w(0, 0, f, va);
    gwchar *t = malloc(((size_t)n + 1) * 2);
    g_vformat_w(t, (size_t)n + 1, f, va);
    int r = n;
    if (!msvc_s) {
        if ((uint64_t)n < cap) memcpy(d, t, ((size_t)n + 1) * 2);
        else { memcpy(d, t, cap * 2); r = -1; }
    } else {
        uint64_t lim = (count == TRUNCATE || count >= cap) ? cap - 1 : count;
        if ((uint64_t)n > lim) { memcpy(d, t, lim * 2); d[lim] = 0; r = -1; } else memcpy(d, t, ((size_t)n + 1) * 2);
    }
    free(t);
    return r;
}
S(_snprintf) { uint64_t va = shim_va(c, 3); IRET(snp(ARGP(0), ARG(1), 0, ARGP(2), va, 0)); }
S(_vsnprintf) { IRET(snp(ARGP(0), ARG(1), 0, ARGP(2), ARG(3), 0)); }
S(_vsnprintf_s) { IRET(snp(ARGP(0), ARG(1), ARG(2), ARGP(3), ARG(4), 1)); }
S(vsprintf_s) { IRET(snp(ARGP(0), ARG(1), TRUNCATE, ARGP(2), ARG(3), 1)); }
S(_vsnwprintf) { IRET(snpw(ARGP(0), ARG(1), 0, ARGP(2), ARG(3), 0)); }
S(_vsnwprintf_s) { IRET(snpw(ARGP(0), ARG(1), ARG(2), ARGP(3), ARG(4), 1)); }
S(vswprintf_s) { IRET(snpw(ARGP(0), ARG(1), TRUNCATE, ARGP(2), ARG(3), 1)); }
S(_vswprintf_c_l) { IRET(snpw(ARGP(0), ARG(1), 0, ARGP(2), ARG(4), 0)); }     /* (buf, count, fmt, locale, va) */
S(swprintf_s) { uint64_t va = shim_va(c, 3); IRET(snpw(ARGP(0), ARG(1), TRUNCATE, ARGP(2), va, 1)); }
S(printf) {
    uint64_t va = shim_va(c, 1);
    int n = g_vformat(0, 0, ARGP(0), va); char *t = malloc((size_t)n + 1);
    g_vformat(t, (size_t)n + 1, ARGP(0), va); fputs(t, stdout); free(t); IRET(n);
}
S(wprintf) {
    uint64_t va = shim_va(c, 1);
    int n = g_vformat_w(0, 0, ARGP(0), va); gwchar *t = malloc(((size_t)n + 1) * 2);
    g_vformat_w(t, (size_t)n + 1, ARGP(0), va);
    char *u = malloc((size_t)n * 4 + 4); gw_to_utf8(t, u, (size_t)n * 4 + 4); fputs(u, stdout); free(u); free(t); IRET(n);
}
S(fprintf) {
    uint64_t va = shim_va(c, 2);
    int n = g_vformat(0, 0, ARGP(1), va); char *t = malloc((size_t)n + 1);
    g_vformat(t, (size_t)n + 1, ARGP(1), va);
    FILE *f = hf(ARG(0)); if (f) fputs(t, f);
    free(t); IRET(n);
}
/* swscanf_s(const wchar_t *in, const wchar_t *fmt, ...): MSVC wide scanf (2-byte wchar_t).
 * %d %i %u %x %X %o %f %e %g %a %s %c %[...] %n %%, with * (no store), width, and the size
 * prefixes hh h l ll I64 I32 L. The _s rule: %s %c %[ take a buffer and then its size (in
 * characters, as an unsigned int). In the wide functions %s/%c/%[ store wchar_t unless written
 * %hs/%hc/%h[. The game reached it while "Searching for new content" (2026-12-09). */
static int wsc_space(uint16_t ch) { return ch == ' ' || (ch >= 9 && ch <= 13); }
S(swscanf_s) {
    const uint16_t *in = ARGP(0), *f = ARGP(1);
    uint64_t va = shim_va(c, 2); int ai = 0;
    { static int logged; if (logged++ < 5) { char a[96], b[96]; int i;
        for (i = 0; i < 95 && in[i]; i++) a[i] = in[i] < 128 ? (char)in[i] : '?'; a[i] = 0;
        for (i = 0; i < 95 && f[i]; i++) b[i] = f[i] < 128 ? (char)f[i] : '?'; b[i] = 0;
        host_log("swscanf_s(\"%s\", \"%s\") from %llx", a, b, (unsigned long long)M8(RSP)); } }
    #define NEXTARG() M8(va + 8 * (uint64_t)(ai++))
    int assigned = 0, conv_tried = 0; const uint16_t *s = in;
    while (*f) {
        if (wsc_space(*f)) { while (wsc_space(*f)) f++; while (wsc_space(*s)) s++; continue; }
        if (*f != '%') { if (*s != *f) break; s++; f++; continue; }
        f++;
        if (*f == '%') { while (wsc_space(*s)) s++; if (*s != '%') break; s++; f++; continue; }
        int noassign = 0, width = 0, size = 0, narrow = 0;          /* size: -2 hh, -1 h, 1 l, 2 ll/I64, 3 L */
        if (*f == '*') { noassign = 1; f++; }
        while (*f >= '0' && *f <= '9') width = width * 10 + (*f++ - '0');
        for (;;) {
            if (*f == 'h') { size = size == -1 ? -2 : -1; narrow = 1; f++; }
            else if (*f == 'l') { size = size == 1 ? 2 : 1; f++; }
            else if (*f == 'L') { size = 3; f++; }
            else if (*f == 'w') { f++; }
            else if (*f == 'I' && f[1] == '6' && f[2] == '4') { size = 2; f += 3; }
            else if (*f == 'I' && f[1] == '3' && f[2] == '2') { size = 0; f += 3; }
            else if (*f == 'I') { size = 2; f++; }
            else break;
        }
        uint16_t cv = *f++;
        if (!cv) break;
        if (cv == 'n') { if (!noassign) { uint64_t p = NEXTARG(); if (size == 2) M8(p) = (uint64_t)(s - in); else M4(p) = (uint32_t)(s - in); } continue; }
        if (cv != 'c' && cv != '[') while (wsc_space(*s)) s++;
        if (!*s) { if (!conv_tried) { assigned = -1; } break; }
        conv_tried = 1;
        if (!width) width = cv == 'c' ? 1 : 0x7fffffff;
        if (cv == 's' || cv == 'c' || cv == '[') {
            /* character class for %[ */
            int neg = 0; const uint16_t *cls = 0, *cle = 0;
            if (cv == '[') {
                if (*f == '^') { neg = 1; f++; }
                cls = f; if (*f == ']') f++;
                while (*f && *f != ']') f++;
                cle = f; if (*f) f++;
            }
            uint64_t buf = 0, cap = 0;
            if (!noassign) { buf = NEXTARG(); cap = (uint32_t)NEXTARG(); }
            int n = 0;
            while (*s && n < width) {
                uint16_t ch = *s;
                if (cv == 's' && wsc_space(ch)) break;
                if (cv == '[') {
                    int in_set = 0;
                    for (const uint16_t *q = cls; q < cle; q++) {
                        if (q + 2 < cle && q[1] == '-' && q != cls) { if (ch >= q[0] && ch <= q[2]) in_set = 1; q += 2; }
                        else if (*q == ch) in_set = 1;
                    }
                    if (in_set == neg) break;
                }
                if (!noassign) {
                    if ((uint64_t)n + (cv != 'c') >= cap) { /* too small: MSVC empties the buffer and stops */
                        if (cap) { if (narrow) M1(buf) = 0; else M2(buf) = 0; }
                        IRET(assigned);
                    }
                    if (narrow) M1(buf + (uint64_t)n) = (uint8_t)ch; else M2(buf + 2 * (uint64_t)n) = ch;
                }
                s++; n++;
            }
            if (!n) break;
            if (!noassign) { if (cv != 'c') { if (narrow) M1(buf + (uint64_t)n) = 0; else M2(buf + 2 * (uint64_t)n) = 0; } assigned++; }
            continue;
        }
        /* numbers: copy at most `width` characters to a narrow buffer and use the C library */
        char nb[128]; int k = 0;
        while (s[k] && k < width && k < 127 && s[k] < 128) { nb[k] = (char)s[k]; k++; }
        nb[k] = 0;
        char *end = nb;
        if (cv == 'f' || cv == 'e' || cv == 'g' || cv == 'E' || cv == 'G' || cv == 'a' || cv == 'A') {
            double d = strtod(nb, &end);
            if (end == nb) break;
            if (!noassign) { uint64_t p = NEXTARG(); if (size >= 1) { memcpy(GP(p), &d, 8); } else { float fl = (float)d; memcpy(GP(p), &fl, 4); } assigned++; }
        } else {
            int base = cv == 'x' || cv == 'X' ? 16 : cv == 'o' ? 8 : cv == 'i' ? 0 : 10;
            unsigned long long u; long long v;
            if (cv == 'd' || cv == 'i') { v = strtoll(nb, &end, base); u = (unsigned long long)v; }
            else u = strtoull(nb, &end, base);
            if (end == nb) break;
            if (!noassign) {
                uint64_t p = NEXTARG();
                if (size == 2) M8(p) = u; else if (size == -1) M2(p) = (uint16_t)u; else if (size == -2) M1(p) = (uint8_t)u; else M4(p) = (uint32_t)u;
                assigned++;
            }
        }
        s += end - nb;
    }
    #undef NEXTARG
    IRET(assigned);
}

/* ---- files: a guest FILE* is a 48-byte block (x64 MSVC FILE); the host FILE* is kept beside it.
 * __iob_func returns the three standard ones (stdin, stdout, stderr) in a row. ---- */
#define MAXF 512
static uint8_t iob[3 * 48];
static struct { uint64_t g; FILE *f; } files[MAXF];
static pthread_mutex_t fmx = PTHREAD_MUTEX_INITIALIZER;
static FILE *hf(uint64_t g) {
    if (g >= GA(iob) && g < GA(iob) + sizeof iob) { int i = (int)((g - GA(iob)) / 48); return i == 0 ? stdin : i == 1 ? stdout : stderr; }
    for (int i = 0; i < MAXF; i++) if (files[i].g == g) return files[i].f;
    return 0;
}
static uint64_t file_open(const char *hp0, const char *mode) {
    char hp[1100]; snprintf(hp, sizeof hp, "%s", hp0);
    if (strpbrk(mode, "wa+")) host_write_path(hp, sizeof hp);
    char m[8]; int j = 0, hasb = 0;
    for (int i = 0; mode[i] && j < 6; i++) {
        if (mode[i] == 't' || mode[i] == ',') { if (mode[i] == ',') break; continue; }   /* ",ccs=UNICODE" */
        if (mode[i] == 'b') hasb = 1;
        m[j++] = mode[i];
    }
    if (!hasb) m[j++] = 'b';                   /* no text-mode translation: data and ini files */
    m[j] = 0;
    if (strpbrk(m, "wa")) { char dir[1100]; snprintf(dir, sizeof dir, "%s", hp); char *s = strrchr(dir, '/'); if (s) { *s = 0; host_mkdirs(dir); } }
    FILE *f = fopen(hp, m);
    { extern volatile int g_log_files_now; if (g_log_files_now && getenv("BL2VR_LOG_FILES")) host_log("fopen %s %s -> %s", m, hp, f ? "ok" : "FAILED"); }
    if (!f) { t_errno = 2; return 0; }
    pthread_mutex_lock(&fmx);
    for (int i = 0; i < MAXF; i++) if (!files[i].g) { files[i].g = GA(calloc(1, 48)); files[i].f = f; pthread_mutex_unlock(&fmx); return files[i].g; }
    pthread_mutex_unlock(&fmx);
    host_fatal("too many open files");
    return 0;
}
static uint64_t wfile_open(const gwchar *path, const gwchar *mode) {
    char hp[1100], m[32]; host_path_w(path, hp, sizeof hp); gw_to_utf8(mode, m, sizeof m);
    return file_open(hp, m);
}
S(_wfopen) { RET(wfile_open(ARGP(0), ARGP(1))); }
S(_wfopen_s) { uint64_t g = wfile_open(ARGP(1), ARGP(2)); M8(ARG(0)) = g; RET(g ? 0 : 2); }
S(fclose) {
    uint64_t g = ARG(0);
    pthread_mutex_lock(&fmx);
    for (int i = 0; i < MAXF; i++) if (files[i].g == g) { fclose(files[i].f); free(GP(g)); files[i].g = 0; pthread_mutex_unlock(&fmx); RET(0); }
    pthread_mutex_unlock(&fmx);
    IRET(-1);
}
S(fread) { FILE *f = hf(ARG(3)); RET(f ? fread(ARGP(0), ARG(1), ARG(2), f) : 0); }
S(fwrite) { FILE *f = hf(ARG(3)); RET(f ? fwrite(ARGP(0), ARG(1), ARG(2), f) : 0); }
S(fseek) { FILE *f = hf(ARG(0)); IRET(f ? fseek(f, (long)(int32_t)ARG(1), (int)ARG(2)) : -1); }
S(ftell) { FILE *f = hf(ARG(0)); IRET(f ? (int)ftell(f) : -1); }
S(rewind) { FILE *f = hf(ARG(0)); if (f) rewind(f); RET(0); }
S(feof) { FILE *f = hf(ARG(0)); IRET(f ? feof(f) != 0 : 1); }
S(fflush) { FILE *f = ARG(0) ? hf(ARG(0)) : 0; fflush(f); RET(0); }
S(fgets) { FILE *f = hf(ARG(2)); char *r = f ? fgets(ARGP(0), (int)ARG(1), f) : 0; RET(GA(r)); }
S(__iob_func) { RET(GA(iob)); }
/* _stat64 (x64): dev 0, ino 4, mode 6, nlink 8, uid 10, gid 12, rdev 16, size 24, atime 32,
 * mtime 40, ctime 48; 56 bytes */
S(_wstat64) {
    char hp[1100]; host_path_w(ARGP(0), hp, sizeof hp);
    struct stat st;
    if (stat(hp, &st)) { t_errno = 2; IRET(-1); }
    uint8_t *o = ARGP(1); memset(o, 0, 56);
    uint16_t mode = (uint16_t)((S_ISDIR(st.st_mode) ? 0x4000 : 0x8000) | 0x1b6 | (S_ISDIR(st.st_mode) ? 0x49 : 0));
    *(uint16_t *)(o + 6) = mode; *(uint16_t *)(o + 8) = 1;
    *(int64_t *)(o + 24) = (int64_t)st.st_size;
    *(int64_t *)(o + 32) = (int64_t)st.st_atime; *(int64_t *)(o + 40) = (int64_t)st.st_mtime; *(int64_t *)(o + 48) = (int64_t)st.st_ctime;
    RET(0);
}
S(_wmkdir) {
    char hp[1100]; host_path_w(ARGP(0), hp, sizeof hp); host_write_path(hp, sizeof hp);
#ifdef _WIN32
    int r = _mkdir(hp);
#else
    int r = mkdir(hp, 0775);
#endif
    if (r) { t_errno = errno == EEXIST ? 17 : 2; IRET(-1); }
    RET(0);
}
S(_wutime64) {
    char hp[1100]; host_path_w(ARGP(0), hp, sizeof hp); (void)hp;
    RET(0);      /* file times are not needed by the port */
}

/* ---- time ---- */
S(_time64) { uint64_t t = host_wall_ms() / 1000; if (ARG(0)) M8(ARG(0)) = t; RET(t); }
S(_ftime64) { uint64_t ms = host_wall_ms(); uint8_t *p = ARGP(0); *(int64_t *)p = (int64_t)(ms / 1000); *(uint16_t *)(p + 8) = (uint16_t)(ms % 1000); *(int16_t *)(p + 10) = 0; *(int16_t *)(p + 12) = 0; RET(0); }
static void put_tm(int32_t *o, const struct tm *tm) {
    o[0] = tm->tm_sec; o[1] = tm->tm_min; o[2] = tm->tm_hour; o[3] = tm->tm_mday; o[4] = tm->tm_mon;
    o[5] = tm->tm_year; o[6] = tm->tm_wday; o[7] = tm->tm_yday; o[8] = tm->tm_isdst;
}
S(_gmtime64_s) {
    time_t t = (time_t)M8(ARG(1)); struct tm tm;
#ifdef _WIN32
    if (gmtime_s(&tm, &t)) RET(22);
#else
    if (!gmtime_r(&t, &tm)) RET(22);
#endif
    put_tm(ARGP(0), &tm); RET(0);
}
static void local_now(struct tm *tm) {
    time_t t = (time_t)(host_wall_ms() / 1000);
#ifdef _WIN32
    localtime_s(tm, &t);
#else
    localtime_r(&t, tm);
#endif
}
S(_wstrdate_s) { struct tm tm; local_now(&tm); char b[16]; snprintf(b, sizeof b, "%02d/%02d/%02d", tm.tm_mon + 1, tm.tm_mday, tm.tm_year % 100); if (ARG(1) < 9) RET(34); utf8_to_gw(b, ARGP(0), ARG(1)); RET(0); }
S(_wstrtime_s) { struct tm tm; local_now(&tm); char b[16]; snprintf(b, sizeof b, "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec); if (ARG(1) < 9) RET(34); utf8_to_gw(b, ARGP(0), ARG(1)); RET(0); }
S(localeconv) {
    /* struct lconv: first members decimal_point, thousands_sep, grouping (char*) */
    static uint64_t lc[16];
    if (!lc[0]) { lc[0] = GA("."); lc[1] = GA(""); lc[2] = GA(""); for (int i = 3; i < 16; i++) lc[i] = GA(""); }
    RET(GA(lc));
}

/* ---- math: doubles in XMM0/XMM1, floats in the low lane, results in XMM0 ---- */
#define M1D(n, f) S(n) { RET_D(f(ARGD(0))); }
#define M2D(n, f) S(n) { RET_D(f(ARGD(0), ARGD(1))); }
#define M1F(n, f) S(n) { RET_F(f(ARGF(0))); }
#define M2F(n, f) S(n) { RET_F(f(ARGF(0), ARGF(1))); }
M1D(acos, acos) M1D(asin, asin) M1D(atan, atan) M1D(ceil, ceil) M1D(cos, cos) M1D(exp, exp) M1D(floor, floor)
M1D(log, log) M1D(log10, log10) M1D(sin, sin) M1D(sqrt, sqrt) M1D(tan, tan)
M2D(atan2, atan2) M2D(fmod, fmod) M2D(pow, pow)
M1F(acosf, acosf) M1F(asinf, asinf) M1F(atanf, atanf) M1F(ceilf, ceilf) M1F(cosf, cosf) M1F(expf, expf)
M1F(floorf, floorf) M1F(logf, logf) M1F(log10f, log10f) M1F(sinf, sinf) M1F(sqrtf, sqrtf) M1F(tanf, tanf)
M2F(atan2f, atan2f) M2F(fmodf, fmodf) M2F(powf, powf)
S(frexp) { int e; double m = frexp(ARGD(0), &e); M4(ARG(1)) = (uint32_t)e; RET_D(m); }
S(ldexp) { RET_D(ldexp(ARGD(0), (int)(int32_t)ARG(1))); }
S(_finite) { RET(isfinite(ARGD(0)) ? 1 : 0); }
S(_isnan) { RET(isnan(ARGD(0)) ? 1 : 0); }
S(_fpclass) {     /* _FPCLASS_*: SNAN 1 QNAN 2 NINF 4 NN 8 ND 0x10 NZ 0x20 PZ 0x40 PD 0x80 PN 0x100 PINF 0x200 */
    double v = ARGD(0); int neg = signbit(v) != 0;
    switch (fpclassify(v)) {
    case FP_NAN: RET(2);
    case FP_INFINITE: RET(neg ? 4 : 0x200);
    case FP_ZERO: RET(neg ? 0x20 : 0x40);
    case FP_SUBNORMAL: RET(neg ? 0x10 : 0x80);
    default: RET(neg ? 8 : 0x100);
    }
}

/* ---- qsort with a guest comparison function ----
 * NOTE: binary insertion sort, not MSVC's algorithm; if recorded runs ever differ because of
 * the order of equal elements, port MSVC's exact qsort here (same note as fgm). */
S(qsort) {
    uint8_t *base = ARGP(0); uint64_t n = ARG(1), sz = ARG(2), cmp = ARG(3);
    uint8_t *key = malloc(sz ? sz : 1);
    for (uint64_t i = 1; i < n; i++) {
        memcpy(key, base + i * sz, sz);
        uint64_t lo = 0, hi = i;
        while (lo < hi) {
            uint64_t mid = (lo + hi) / 2;
            if ((int32_t)guest_call(c, cmp, 2, GA(key), GA(base + mid * sz)) < 0) hi = mid; else lo = mid + 1;
        }
        memmove(base + (lo + 1) * sz, base + lo * sz, (size_t)(i - lo) * sz);
        memcpy(base + lo * sz, key, sz);
    }
    free(key);
    RET(0);
}

/* ---- MSVCP100 ---- */
static void p_container_dtor(Cpu *c) { RET_VOID(); }
static void p_orphan_all(Cpu *c) { RET_VOID(); }
static void p_xlength(Cpu *c) { host_fatal("std::_Xlength_error(\"%s\")", ARG(0) ? (const char *)ARGP(0) : ""); }
static void p_xrange(Cpu *c) { host_fatal("std::_Xout_of_range(\"%s\")", ARG(0) ? (const char *)ARGP(0) : ""); }

const ShimEnt shims_crt[] = {
    E(__set_app_type), E(__setusermatherr), E(_configthreadlocale), E(__crt_debugger_hook), E(_set_abort_behavior),
    E(_set_invalid_parameter_handler), E(_set_purecall_handler), E(_initterm), E(_initterm_e), E(__getmainargs),
    E(_onexit), E(__dllonexit), E(exit), E(_exit), E(abort), E(_cexit), E(_amsg_exit), E(_purecall), E(_XcptFilter),
    E(_lock), E(_unlock), E(_errno), E(__C_specific_handler), E(__CxxFrameHandler3), E(_CxxThrowException),
    E(_setjmp), E(longjmp),
    EX("?terminate@@YAXXZ", sh_terminate),
    EX("?_type_info_dtor_internal_method@type_info@@QEAAXXZ", sh_type_info_dtor),
    EX("??0exception@std@@QEAA@XZ", exc_ctor_default),
    EX("??0exception@std@@QEAA@AEBQEBD@Z", exc_ctor_str),
    EX("??0exception@std@@QEAA@AEBV01@@Z", exc_ctor_copy),
    EX("??1exception@std@@UEAA@XZ", exc_dtor),
    EX("?what@exception@std@@UEBAPEBDXZ", exc_what_direct),
    E(malloc), E(free), E(realloc), E(memcpy), E(memmove), E(memset), E(memcmp), E(strchr), E(strrchr), E(strstr),
    E(strncmp), E(strncpy), E(strncat), E(strcspn), E(strspn), E(_strdup), E(_stricmp), E(strcpy_s), E(strcat_s),
    E(strncpy_s), E(isxdigit), E(isspace), E(isdigit), E(tolower), E(iswpunct), E(_ismbblead), E(atoi), E(atof),
    E(strtol), E(strtoul), E(_strtoui64), E(strtod), E(_itoa_s), E(ldiv), E(srand), E(rand), E(getenv),
    E(wcscoll), E(_wcsicoll), E(_wcsicmp), E(_wcsnicmp), E(wcschr), E(wcsrchr), E(wcsstr), E(wcsnlen),
    E(wcscpy_s), E(wcscat_s), E(wcsncpy_s), E(wcsncat_s), E(_wtoi), E(_wtoi64), E(_wtof), E(wcstod), E(wcstoul), E(_wcstoui64),
    E(_snprintf), E(_vsnprintf), E(_vsnprintf_s), E(vsprintf_s), E(_vsnwprintf), E(_vsnwprintf_s), E(vswprintf_s),
    E(_vswprintf_c_l), E(swprintf_s), E(printf), E(wprintf), E(fprintf), E(swscanf_s),
    E(_wfopen), E(_wfopen_s), E(fclose), E(fread), E(fwrite), E(fseek), E(ftell), E(rewind), E(feof), E(fflush), E(fgets),
    E(__iob_func), E(_wstat64), E(_wmkdir), E(_wutime64),
    E(_time64), E(_ftime64), E(_gmtime64_s), E(_wstrdate_s), E(_wstrtime_s), E(localeconv),
    E(acos), E(asin), E(atan), E(ceil), E(cos), E(exp), E(floor), E(log), E(log10), E(sin), E(sqrt), E(tan),
    E(atan2), E(fmod), E(pow), E(acosf), E(asinf), E(atanf), E(ceilf), E(cosf), E(expf), E(floorf), E(logf),
    E(log10f), E(sinf), E(sqrtf), E(tanf), E(atan2f), E(fmodf), E(powf), E(frexp), E(ldexp), E(_finite), E(_isnan),
    E(_fpclass), E(qsort),
    { "MSVCP100", "??1_Container_base12@std@@QEAA@XZ", p_container_dtor },
    { "MSVCP100", "?_Orphan_all@_Container_base0@std@@QEAAXXZ", p_orphan_all },
    { "MSVCP100", "?_Xlength_error@std@@YAXPEBD@Z", p_xlength },
    { "MSVCP100", "?_Xout_of_range@std@@YAXPEBD@Z", p_xrange },
    { 0, 0, 0 }
};
