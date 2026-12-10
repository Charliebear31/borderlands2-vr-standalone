/* Runtime header for the C code bl2vr/tools/pc2c64.py generates from Borderlands2VR.exe (x86-64).
 * Based on fgm/rt/cpu.h (32-bit). Differences:
 * - guest address == host address: the exe image is mapped at its own base (0x140000000),
 *   heap, stacks and everything the shims hand out are plain host memory. MEM(a) is a cast,
 *   pointers pass between guest and host unchanged. Needs a 64-bit little-endian host
 *   (Windows x64 for the PC test host, Android arm64 for the Quest).
 * - registers at Ghidra's x86-64 offsets: RAX=0, RCX=8, RDX=0x10, RBX=0x18, RSP=0x20, RBP=0x28,
 *   RSI=0x30, RDI=0x38, R8..R15=0x80..0xb8, flags 0x200..0x20b (one byte each), RIP=0x288,
 *   MXCSR=0x1094, XMM0..15 = 0x1200 + 0x40*k (YMM space, only the low 16 bytes are used: no AVX). */
#pragma once
#include <stdint.h>
#include <string.h>
#include <math.h>

typedef struct { uint64_t lo, hi; } u128;

typedef struct Cpu {
    _Alignas(16) uint8_t r[0x1600];
    uint32_t top;            /* x87 stack-top field (kept for the shared helpers; x64 code has no x87) */
    uint32_t tid;
    volatile uint64_t pc;    /* FGM_WHERE builds: address of the guest instruction last started */
    volatile uint32_t in_import;   /* host: import being run (index+1), 0 when in guest code */
    uint64_t scratch;        /* address of a 64-byte scratch block (cpuid results) */
    uint64_t unsup_at;       /* last address that hit an untranslated operation */
    void *user;
    /* C++ exception in flight (host eh.c): every generated function returns at its next call
     * site until the one whose return address is unw_ret, which goes on at unw_k */
    volatile uint32_t unw_active;
    uint64_t unw_ret, unw_k;
} Cpu;

/* a general register held in a C local inside a generated function (pc2c64.py Gen.promote):
 * .q = RAX, .d = EAX, .w = AX, .b[0] = AL, .b[1] = AH (little-endian hosts only: x86-64, arm64) */
typedef union { uint64_t q; uint32_t d; uint16_t w; uint8_t b[8]; } GReg;

typedef void (*GenFn)(Cpu *);
typedef struct { uint64_t addr; GenFn fn; } FnEnt;
extern const FnEnt gen_table[];
extern const unsigned gen_count;
void rt_add_table(const FnEnt *t, unsigned n);     /* a translated DLL's functions */

#ifdef FGM_MEMCHK
/* test builds: every guest memory access goes through a checker */
uint8_t *rt_memchk(uint64_t a);
#define MEM(a) rt_memchk((uint64_t)(a))
#else
#define MEM(a) ((uint8_t *)(uintptr_t)(uint64_t)(a))
#endif
#ifndef FGM_FN_ENTRY
#define FGM_FN_ENTRY
#endif
/* on every backward jump of translated code (pc2c.py jump): guest memory is read again each pass */
#if defined(_MSC_VER) && !defined(__clang__)
#define FGM_LOOP_BARRIER _ReadWriteBarrier();
#else
#define FGM_LOOP_BARRIER __asm__ __volatile__("" ::: "memory");
#endif

#define R1(o)  (c->r[o])
#define R2(o)  (*(uint16_t *)(c->r + (o)))
#define R4(o)  (*(uint32_t *)(c->r + (o)))
#define R8(o)  (*(uint64_t *)(c->r + (o)))
#define R10(o) (*(double *)(c->r + (o)))
#define R16(o) (*(u128 *)(c->r + (o)))
#define M1(a)  (*(uint8_t *)MEM(a))
#define M2(a)  (*(uint16_t *)MEM(a))
#define M4(a)  (*(uint32_t *)MEM(a))
#define M8(a)  (*(uint64_t *)MEM(a))
#define M16(a) (*(u128 *)MEM(a))

/* LD/ST: guest loads and stores that other threads may see (pc2c64 uses plain M for the stack).
 * x86 keeps loads in order and stores in order (TSO); arm64 does not, and UE3's lock-free
 * structures (the render command ring buffer: the command is written, then the write pointer)
 * rely on it. On arm64 every such load is an acquire (ldapr with RCpc) and every store a
 * release (stlr): load->load, load->store and store->store stay in order, store->load may pass,
 * as on x86. BL2VR_WEAKMEM builds use plain accesses (faster, wrong for threaded code). */
#if defined(__aarch64__) && !defined(BL2VR_WEAKMEM)
/* ldapr/stlr fault on a misaligned address (no LSE2 on the Quest 2): those take a plain access
 * plus a barrier instead */
#define RT_LDA(T, a) ({ uint64_t a_ = (uint64_t)(a); T v_; \
    if (__builtin_expect(a_ & (sizeof(T) - 1), 0)) { v_ = *(T *)MEM(a_); __atomic_thread_fence(__ATOMIC_ACQUIRE); } \
    else v_ = __atomic_load_n((T *)MEM(a_), __ATOMIC_ACQUIRE); v_; })
#define RT_STR(T, a, v) do { uint64_t a_ = (uint64_t)(a); T v_ = (T)(v); \
    if (__builtin_expect(a_ & (sizeof(T) - 1), 0)) { __atomic_thread_fence(__ATOMIC_RELEASE); *(T *)MEM(a_) = v_; } \
    else __atomic_store_n((T *)MEM(a_), v_, __ATOMIC_RELEASE); } while (0)
#define LD1(a) RT_LDA(uint8_t, a)
#define LD2(a) RT_LDA(uint16_t, a)
#define LD4(a) RT_LDA(uint32_t, a)
#define LD8(a) RT_LDA(uint64_t, a)
#define ST1(a, v) RT_STR(uint8_t, a, v)
#define ST2(a, v) RT_STR(uint16_t, a, v)
#define ST4(a, v) RT_STR(uint32_t, a, v)
#define ST8(a, v) RT_STR(uint64_t, a, v)
/* 16 bytes: x86 gives no 16-byte atomicity either, only the order. Two 8-byte acquire loads /
 * release stores keep that order without the full barrier (dmb) the plain access + fence costs
 * (16-byte SSE moves are common: register saves, vectors, memcpy). Misaligned: fence as before. */
static inline u128 rt_ld16(uint64_t a) {
    u128 v;
    if (__builtin_expect(a & 7, 0)) { v = *(u128 *)MEM(a); __atomic_thread_fence(__ATOMIC_ACQUIRE); return v; }
    v.lo = __atomic_load_n((uint64_t *)MEM(a), __ATOMIC_ACQUIRE);
    v.hi = __atomic_load_n((uint64_t *)MEM(a + 8), __ATOMIC_ACQUIRE);
    return v;
}
static inline void rt_st16(uint64_t a, u128 v) {
    if (__builtin_expect(a & 7, 0)) { __atomic_thread_fence(__ATOMIC_RELEASE); *(u128 *)MEM(a) = v; return; }
    __atomic_store_n((uint64_t *)MEM(a), v.lo, __ATOMIC_RELEASE);
    __atomic_store_n((uint64_t *)MEM(a + 8), v.hi, __ATOMIC_RELEASE);
}
#define LD16(a) rt_ld16((uint64_t)(a))
#define ST16(a, v) rt_st16((uint64_t)(a), (v))
#else
#define LD1(a) M1(a)
#define LD2(a) M2(a)
#define LD4(a) M4(a)
#define LD8(a) M8(a)
#define LD16(a) M16(a)
#define ST1(a, v) ((void)(M1(a) = (v)))
#define ST2(a, v) ((void)(M2(a) = (v)))
#define ST4(a, v) ((void)(M4(a) = (v)))
#define ST8(a, v) ((void)(M8(a) = (v)))
#define ST16(a, v) ((void)(M16(a) = (v)))
#endif

static inline float F4(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
static inline double F8(uint64_t b) { double f; memcpy(&f, &b, 8); return f; }
static inline uint32_t B4(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }
static inline uint64_t B8(double f) { uint64_t b; memcpy(&b, &f, 8); return b; }

static inline u128 u128_lo(uint64_t v) { u128 x = { v, 0 }; return x; }
static inline u128 u128_and(u128 a, u128 b) { u128 x = { a.lo & b.lo, a.hi & b.hi }; return x; }
static inline u128 u128_or(u128 a, u128 b) { u128 x = { a.lo | b.lo, a.hi | b.hi }; return x; }
static inline u128 u128_xor(u128 a, u128 b) { u128 x = { a.lo ^ b.lo, a.hi ^ b.hi }; return x; }
static inline u128 u128_sx(int64_t v) { u128 x = { (uint64_t)v, v < 0 ? ~0ULL : 0 }; return x; }
static inline u128 u128_not(u128 a) { u128 x = { ~a.lo, ~a.hi }; return x; }
/* 128-bit integer maths (x64 MUL/IMUL r64 into RDX:RAX); wraps like p-code */
static inline u128 u128_mult(u128 a, u128 b) {
    unsigned __int128 x = ((unsigned __int128)a.hi << 64) | a.lo, y = ((unsigned __int128)b.hi << 64) | b.lo, p = x * y;
    u128 r = { (uint64_t)p, (uint64_t)(p >> 64) }; return r; }
static inline u128 u128_add(u128 a, u128 b) {
    u128 r = { a.lo + b.lo, a.hi + b.hi + (a.lo + b.lo < a.lo) }; return r; }
static inline u128 u128_sub(u128 a, u128 b) {
    u128 r = { a.lo - b.lo, a.hi - b.hi - (a.lo < b.lo) }; return r; }
typedef unsigned __int128 U128_;
static inline U128_ u128_n(u128 a) { return ((U128_)a.hi << 64) | a.lo; }
static inline u128 u128_w(U128_ v) { u128 r = { (uint64_t)v, (uint64_t)(v >> 64) }; return r; }
static inline int u128_eq(u128 a, u128 b) { return a.lo == b.lo && a.hi == b.hi; }
/* p-code shifts by the width or more give 0; the count operand may be any integer size */
static inline u128 u128_shl(u128 a, uint64_t n) { return n >= 128 ? u128_w(0) : u128_w(u128_n(a) << n); }
static inline u128 u128_shrv(u128 a, uint64_t n) { return n >= 128 ? u128_w(0) : u128_w(u128_n(a) >> n); }
void rt_div0(struct Cpu *c);
static inline u128 u128_div(struct Cpu *c, u128 a, u128 b) {
    if (!u128_n(b)) { rt_div0(c); return u128_w(0); } return u128_w(u128_n(a) / u128_n(b)); }
static inline u128 u128_rem(struct Cpu *c, u128 a, u128 b) {
    if (!u128_n(b)) { rt_div0(c); return u128_w(0); } return u128_w(u128_n(a) % u128_n(b)); }
static inline u128 u128_sdiv(struct Cpu *c, u128 a, u128 b) {
    __int128 x = (__int128)u128_n(a), y = (__int128)u128_n(b);
    if (!y) { rt_div0(c); return u128_w(0); } if (y == -1) return u128_w((U128_)0 - (U128_)x); return u128_w((U128_)(x / y)); }
static inline u128 u128_srem(struct Cpu *c, u128 a, u128 b) {
    __int128 x = (__int128)u128_n(a), y = (__int128)u128_n(b);
    if (!y) { rt_div0(c); return u128_w(0); } if (y == -1) return u128_w(0); return u128_w((U128_)(x % y)); }
static inline uint64_t u128_shr(u128 a, int sh) {
    if (sh == 0) return a.lo;
    if (sh < 64) return (a.lo >> sh) | (a.hi << (64 - sh));
    return a.hi >> (sh - 64);
}

#define SCARRY1(a, b)  ({ int8_t t_;  (uint8_t)__builtin_add_overflow((int8_t)(a),  (int8_t)(b),  &t_); })
#define SCARRY2(a, b)  ({ int16_t t_; (uint8_t)__builtin_add_overflow((int16_t)(a), (int16_t)(b), &t_); })
#define SCARRY4(a, b)  ({ int32_t t_; (uint8_t)__builtin_add_overflow((int32_t)(a), (int32_t)(b), &t_); })
#define SCARRY8(a, b)  ({ int64_t t_; (uint8_t)__builtin_add_overflow((int64_t)(a), (int64_t)(b), &t_); })
#define SBORROW1(a, b) ({ int8_t t_;  (uint8_t)__builtin_sub_overflow((int8_t)(a),  (int8_t)(b),  &t_); })
#define SBORROW2(a, b) ({ int16_t t_; (uint8_t)__builtin_sub_overflow((int16_t)(a), (int16_t)(b), &t_); })
#define SBORROW4(a, b) ({ int32_t t_; (uint8_t)__builtin_sub_overflow((int32_t)(a), (int32_t)(b), &t_); })
#define SBORROW8(a, b) ({ int64_t t_; (uint8_t)__builtin_sub_overflow((int64_t)(a), (int64_t)(b), &t_); })

/* p-code shifts: a shift by the width or more gives 0 (or all sign bits) */
#define SHL1(a, b) ((uint8_t)((uint64_t)(b) >= 8 ? 0 : (uint8_t)(a) << (b)))
#define SHL2(a, b) ((uint16_t)((uint64_t)(b) >= 16 ? 0 : (uint16_t)(a) << (b)))
#define SHL4(a, b) ((uint32_t)((uint64_t)(b) >= 32 ? 0 : (uint32_t)(a) << (b)))
#define SHL8(a, b) ((uint64_t)((uint64_t)(b) >= 64 ? 0 : (uint64_t)(a) << (b)))
#define SHR1(a, b) ((uint8_t)((uint64_t)(b) >= 8 ? 0 : (uint8_t)(a) >> (b)))
#define SHR2(a, b) ((uint16_t)((uint64_t)(b) >= 16 ? 0 : (uint16_t)(a) >> (b)))
#define SHR4(a, b) ((uint32_t)((uint64_t)(b) >= 32 ? 0 : (uint32_t)(a) >> (b)))
#define SHR8(a, b) ((uint64_t)((uint64_t)(b) >= 64 ? 0 : (uint64_t)(a) >> (b)))
#define SAR1(a, b) ((uint8_t)((int8_t)(a) >> ((uint64_t)(b) >= 8 ? 7 : (b))))
#define SAR2(a, b) ((uint16_t)((int16_t)(a) >> ((uint64_t)(b) >= 16 ? 15 : (b))))
#define SAR4(a, b) ((uint32_t)((int32_t)(a) >> ((uint64_t)(b) >= 32 ? 31 : (b))))
#define SAR8(a, b) ((uint64_t)((int64_t)(a) >> ((uint64_t)(b) >= 64 ? 63 : (b))))

void rt_div0(Cpu *c);
#define DIVF(name, T, S, op) static inline T name(Cpu *c, T a, T b) { \
    if (!b) { rt_div0(c); return 0; } \
    if ((S)-1 < 0 && (S)b == (S)-1) return (T)((0 op 1) ? 0 : (T)(0 - a)); \
    return (T)((S)a op (S)b); }
DIVF(DIV1, uint8_t, uint8_t, /)   DIVF(DIV2, uint16_t, uint16_t, /)
DIVF(DIV4, uint32_t, uint32_t, /) DIVF(DIV8, uint64_t, uint64_t, /)
DIVF(REM1, uint8_t, uint8_t, %)   DIVF(REM2, uint16_t, uint16_t, %)
DIVF(REM4, uint32_t, uint32_t, %) DIVF(REM8, uint64_t, uint64_t, %)
DIVF(SDIV1, uint8_t, int8_t, /)   DIVF(SDIV2, uint16_t, int16_t, /)
DIVF(SDIV4, uint32_t, int32_t, /) DIVF(SDIV8, uint64_t, int64_t, /)
DIVF(SREM1, uint8_t, int8_t, %)   DIVF(SREM2, uint16_t, int16_t, %)
DIVF(SREM4, uint32_t, int32_t, %) DIVF(SREM8, uint64_t, int64_t, %)

/* float -> int the x86 way: out of range or NaN gives the "integer indefinite" value */
static inline int64_t TRUNC8(double v) {
    return (v >= -9223372036854775808.0 && v < 9223372036854775808.0) ? (int64_t)v : INT64_MIN; }
static inline int32_t TRUNC4(double v) {
    return (v >= -2147483648.0 && v < 2147483648.0) ? (int32_t)v : INT32_MIN; }
static inline int16_t TRUNC2(double v) {
    return (v >= -32768.0 && v < 32768.0) ? (int16_t)v : INT16_MIN; }

/* round to integer in the guest's rounding mode (0 nearest-even, 1 down, 2 up, 3 toward zero) */
static inline double rt_round(unsigned rc, double v) {
    switch (rc & 3) {
    case 0: return rint(v);
    case 1: return floor(v);
    case 2: return ceil(v);
    default: return trunc(v);
    }
}

/* 80-bit x87 values in memory (fld/fstp tbyte) */
double ld80(const uint8_t *p);
void st80(uint8_t *p, double v);

/* calls and jumps whose target is only known at run time */
void call_ind(Cpu *c, uint64_t target);
void jmp_ind(Cpu *c, uint64_t target);
void rt_unsup(Cpu *c, uint64_t addr);
/* Trace builds call rt_trace before every guest instruction (used to find the first
 * instruction where the translated code and the original disagree). */
#ifdef FGM_TRACE
void rt_trace(Cpu *c, uint64_t addr);
#define TR(a) rt_trace(c, a)
#elif defined(FGM_WHERE)
/* host builds: where each guest thread is (stall watchdog), plus up to two code watchpoints
 * (FGM_WATCH=addr,addr) that log when that guest instruction runs */
extern uint64_t rt_watch0, rt_watch1;
void rt_watch_hit(Cpu *c, uint64_t a);
#define TR(a) do { c->pc = (a); if ((a) == rt_watch0 || (a) == rt_watch1) rt_watch_hit(c, (a)); } while (0)
#else
#define TR(a) ((void)0)
#endif
/* Checking builds: after a call, the return address the callee popped (left in RIP, 0x288)
 * must be the instruction after the call. Anything else is a function that "returns" to
 * somewhere else on purpose, which plain C calls cannot express. */
void rt_badret(Cpu *c, uint64_t expected);
/* after every call: a return address other than the expected one means a C++ exception is
 * unwinding (rt_retmiss says whether this function returns now) or, in FGM_RETCHK builds, a bug */
int rt_retmiss(Cpu *c, uint64_t expected);
#define RETCHK(a) do { if (__builtin_expect(R8(0x288) != (a), 0) && rt_retmiss(c, a)) return; } while (0)
#define UNSUP(c, a) rt_unsup(c, a)

/* instructions Ghidra leaves as named operations */
uint64_t co_rdtsc(Cpu *c);
uint32_t co_swi(Cpu *c, uint64_t at, uint8_t n);
uint32_t co_in(Cpu *c, uint16_t port);
void co_out(Cpu *c, uint16_t port, uint32_t v);
uint64_t rt_cpuid(Cpu *c, uint32_t leaf);   /* address of EAX,EBX,EDX,ECX in c->scratch */
#define co_cpuid(c, l) rt_cpuid(c, l)
#define co_cpuid_basic_info(c, l) rt_cpuid(c, l)
#define co_cpuid_Version_info(c, l) rt_cpuid(c, l)
#define co_cpuid_cache_tlb_info(c, l) rt_cpuid(c, l)
#define co_cpuid_serial_info(c, l) rt_cpuid(c, l)
#define co_cpuid_Deterministic_Cache_Parameters_info(c, l) rt_cpuid(c, l)
#define co_cpuid_MONITOR_MWAIT_Features_info(c, l) rt_cpuid(c, l)
#define co_cpuid_Thermal_Power_Management_info(c, l) rt_cpuid(c, l)
#define co_cpuid_Extended_Feature_Enumeration_info(c, l) rt_cpuid(c, l)
#define co_cpuid_Direct_Cache_Access_info(c, l) rt_cpuid(c, l)
#define co_cpuid_Architectural_Performance_Monitoring_info(c, l) rt_cpuid(c, l)
#define co_cpuid_Extended_Topology_info(c, l) rt_cpuid(c, l)
#define co_cpuid_Processor_Extended_States_info(c, l) rt_cpuid(c, l)
#define co_cpuid_Quality_of_Service_info(c, l) rt_cpuid(c, l)
#define co_cpuid_brand_part1_info(c, l) rt_cpuid(c, l)
#define co_cpuid_brand_part2_info(c, l) rt_cpuid(c, l)
#define co_cpuid_brand_part3_info(c, l) rt_cpuid(c, l)

static inline void u128_f(u128 a, float f[4]) { memcpy(f, &a, 16); }
static inline u128 f_u128(const float f[4]) { u128 x; memcpy(&x, f, 16); return x; }
static inline uint32_t co_movmskps(Cpu *c, uint32_t old, u128 a) {
    (void)c; (void)old;
    return (uint32_t)(((a.lo >> 31) & 1) | ((a.lo >> 62) & 2) | ((a.hi >> 29) & 4) | ((a.hi >> 60) & 8)); }
/* MAXPS/MINPS: if either is NaN or both are zero, the second operand is returned */
static inline u128 co_maxps(Cpu *c, u128 a, u128 b) {
    float x[4], y[4]; (void)c; u128_f(a, x); u128_f(b, y);
    for (int i = 0; i < 4; i++) x[i] = x[i] > y[i] ? x[i] : y[i];
    return f_u128(x); }
static inline u128 co_minps(Cpu *c, u128 a, u128 b) {
    float x[4], y[4]; (void)c; u128_f(a, x); u128_f(b, y);
    for (int i = 0; i < 4; i++) x[i] = x[i] < y[i] ? x[i] : y[i];
    return f_u128(x); }
/* RSQRT/RCP are approximations on a real CPU (12 bits); see rt.c */
float rt_rsqrt(float v);
float rt_rcp(float v);
static inline u128 co_rsqrtss(Cpu *c, u128 a, u128 b) {
    float x[4], y[4]; (void)c; u128_f(a, x); u128_f(b, y); x[0] = rt_rsqrt(y[0]); return f_u128(x); }
static inline u128 co_rsqrtps(Cpu *c, u128 a, u128 b) {
    float y[4]; (void)c; (void)a; u128_f(b, y);
    for (int i = 0; i < 4; i++) y[i] = rt_rsqrt(y[i]);
    return f_u128(y); }
static inline u128 co_rcpps(Cpu *c, u128 a, u128 b) {
    float y[4]; (void)c; (void)a; u128_f(b, y);
    for (int i = 0; i < 4; i++) y[i] = rt_rcp(y[i]);
    return f_u128(y); }
static inline u128 co_paddusw(Cpu *c, u128 a, u128 b) {
    uint16_t x[8], y[8]; u128 r; (void)c; memcpy(x, &a, 16); memcpy(y, &b, 16);
    for (int i = 0; i < 8; i++) { uint32_t s = (uint32_t)x[i] + y[i]; x[i] = s > 0xffff ? 0xffff : (uint16_t)s; }
    memcpy(&r, x, 16); return r; }
static inline u128 co_packssdw(Cpu *c, u128 a, u128 b) {
    int32_t x[8]; int16_t o[8]; u128 r; (void)c; memcpy(x, &a, 16); memcpy(x + 4, &b, 16);
    for (int i = 0; i < 8; i++) o[i] = x[i] > 32767 ? 32767 : x[i] < -32768 ? -32768 : (int16_t)x[i];
    memcpy(&r, o, 16); return r; }
static inline double co_fcos(Cpu *c, double v) { (void)c; return cos(v); }
/* x87 transcendental helpers as Ghidra splits them (FYL2X = ST1 * log2(ST0), etc.) */
static inline double co_fsin(Cpu *c, double v) { (void)c; return sin(v); }
static inline double co_log2(Cpu *c, double v) { (void)c; return log2(v); }
static inline double co_f2xm1(Cpu *c, double v) { (void)c; return exp2(v) - 1.0; }
static inline double co_fscale(Cpu *c, double st0, double st1) { (void)c; return ldexp(st0, (int)trunc(st1)); }
static inline double co_fpatan(Cpu *c, double st1, double st0) { (void)c; return atan2(st1, st0); }
static inline u128 co_rcpss(Cpu *c, u128 a, u128 b) {
    float x[4], y[4]; (void)c; u128_f(a, x); u128_f(b, y); x[0] = rt_rcp(y[0]); return f_u128(x); }
/* 16-bit lane ops (Bink's MMX/SSE2 video code); N lanes = 4 (MMX, _64) or 8 (XMM) */
#define RT_W16(name, T, N, expr) \
    static inline T name(Cpu *c, T a, T b) { int16_t x[N], y[N]; T r; (void)c; memcpy(x, &a, sizeof a); memcpy(y, &b, sizeof b); \
        for (int i = 0; i < N; i++) { int32_t X = x[i], Y = y[i]; uint32_t UX = (uint16_t)x[i], UY = (uint16_t)y[i]; (void)X; (void)Y; (void)UX; (void)UY; x[i] = (int16_t)(expr); } \
        memcpy(&r, x, sizeof r); return r; }
#define RT_SAT_S(v) ((v) > 32767 ? 32767 : (v) < -32768 ? -32768 : (v))
/* SSE ops first seen in bink2w64 */
static inline u128 co_psraw_n(Cpu *c, u128 a, uint64_t n) {
    int16_t x[8]; (void)c; if (n > 15) n = 15; memcpy(x, &a, 16);
    for (int i = 0; i < 8; i++) x[i] = (int16_t)(x[i] >> n); memcpy(&a, x, 16); return a; }
/* the count is an immediate or an xmm register (its low 64 bits) */
static inline u128 co_psraw_x(Cpu *c, u128 a, u128 n) { return co_psraw_n(c, a, n.lo); }
#define co_psraw(c, a, n) _Generic((n), u128: co_psraw_x, default: co_psraw_n)(c, a, n)
static inline uint8_t co_pavgb(Cpu *c, uint8_t a, uint8_t b) { (void)c; return (uint8_t)(((unsigned)a + b + 1) >> 1); }
static inline uint16_t co_pavgw(Cpu *c, uint16_t a, uint16_t b) { (void)c; return (uint16_t)(((uint32_t)a + b + 1) >> 1); }
/* PMADDUBSW: unsigned bytes of a times signed bytes of b, adjacent pairs added, signed saturation */
static inline u128 co_pmaddubsw(Cpu *c, u128 a, u128 b) {
    uint8_t x[16]; int8_t y[16]; int16_t r[8]; u128 o; (void)c; memcpy(x, &a, 16); memcpy(y, &b, 16);
    for (int i = 0; i < 8; i++) { int32_t v = x[2 * i] * y[2 * i] + x[2 * i + 1] * y[2 * i + 1]; r[i] = (int16_t)RT_SAT_S(v); }
    memcpy(&o, r, 16); return o; }
RT_W16(co_paddsw_64, uint64_t, 4, RT_SAT_S(X + Y))
RT_W16(co_paddsw, u128, 8, RT_SAT_S(X + Y))
RT_W16(co_psubusw_64, uint64_t, 4, UX > UY ? UX - UY : 0)
RT_W16(co_psubusw, u128, 8, UX > UY ? UX - UY : 0)
RT_W16(co_pmulhw_64, uint64_t, 4, (X * Y) >> 16)
RT_W16(co_pmulhw, u128, 8, (X * Y) >> 16)
static inline uint64_t co_psllw_64(Cpu *c, uint64_t a, uint64_t n) {
    uint16_t x[4]; (void)c; if (n > 15) return 0; memcpy(x, &a, 8);
    for (int i = 0; i < 4; i++) x[i] = (uint16_t)(x[i] << n); memcpy(&a, x, 8); return a; }
static inline u128 co_psllw_n(Cpu *c, u128 a, uint64_t n) {
    uint16_t x[8]; u128 r; (void)c; memset(&r, 0, sizeof r); if (n > 15) return r; memcpy(x, &a, 16);
    for (int i = 0; i < 8; i++) x[i] = (uint16_t)(x[i] << n); memcpy(&r, x, 16); return r; }
static inline u128 co_psllw_x(Cpu *c, u128 a, u128 n) { return co_psllw_n(c, a, n.lo); }
#define co_psllw(c, a, n) _Generic((n), u128: co_psllw_x, default: co_psllw_n)(c, a, n)
/* new for x64 (Borderlands2VR.exe); argument shapes as Ghidra exports them: (old dest, src[, imm]) */
static inline uint32_t co_movmskpd(Cpu *c, uint32_t old, u128 a) {
    (void)c; (void)old; return (uint32_t)(((a.lo >> 63) & 1) | ((a.hi >> 62) & 2)); }
static inline u128 co_sqrtps(Cpu *c, u128 old, u128 b) {
    float y[4]; (void)c; (void)old; u128_f(b, y);
    for (int i = 0; i < 4; i++) y[i] = sqrtf(y[i]);
    return f_u128(y); }
static inline u128 co_divps(Cpu *c, u128 a, u128 b) {
    float x[4], y[4]; (void)c; u128_f(a, x); u128_f(b, y);
    for (int i = 0; i < 4; i++) x[i] = x[i] / y[i];
    return f_u128(x); }
/* PSHUFHW: low 64 bits copied, the four high words picked by imm; PSHUFLW the other way round */
static inline u128 co_pshufhw(Cpu *c, u128 old, u128 b, uint64_t imm) {
    uint16_t s[8], d[8]; u128 r; (void)c; (void)old; memcpy(s, &b, 16); memcpy(d, s, 16);
    for (int i = 0; i < 4; i++) d[4 + i] = s[4 + ((imm >> (2 * i)) & 3)];
    memcpy(&r, d, 16); return r; }
static inline u128 co_pshuflw(Cpu *c, u128 old, u128 b, uint64_t imm) {
    uint16_t s[8], d[8]; u128 r; (void)c; (void)old; memcpy(s, &b, 16); memcpy(d, s, 16);
    for (int i = 0; i < 4; i++) d[i] = s[(imm >> (2 * i)) & 3];
    memcpy(&r, d, 16); return r; }
/* LOCK prefix: Ghidra brackets the locked instruction with LOCK/UNLOCK; one global lock makes it atomic
   against other locked instructions (guest threads are real host threads) */
void rt_lock(void);
void rt_unlock(void);
#define co_LOCK(c) rt_lock()
#define co_UNLOCK(c) rt_unlock()
/* MMX (64-bit) form: two int32 from each operand -> four saturated int16 */
static inline uint64_t co_packssdw_64(Cpu *c, uint64_t a, uint64_t b) {
    int32_t x[4]; int16_t o[4]; uint64_t r; (void)c; memcpy(x, &a, 8); memcpy(x + 2, &b, 8);
    for (int i = 0; i < 4; i++) o[i] = x[i] > 32767 ? 32767 : x[i] < -32768 ? -32768 : (int16_t)x[i];
    memcpy(&r, o, 8); return r; }
