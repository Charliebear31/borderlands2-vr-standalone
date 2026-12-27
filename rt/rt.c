/* Runtime support for the translated Borderlands2VR.exe (x86-64 guest). 64-bit copy of
 * fgm/rt/rt.c: guest address == host address, function addresses are 64-bit. */
#include "cpu.h"
#include "cpu_ext.h"
#include <stdio.h>
#include <stdlib.h>

/* hooks a host program can replace (test harness, Win32 layer) */
void (*rt_import_hook)(Cpu *c, uint64_t target);
void (*rt_fatal_hook)(const char *why);
static void rt_fatal(const char *why) {
    if (rt_fatal_hook) rt_fatal_hook(why);
    abort();
}
#define abort() rt_fatal(__func__)

/* Host import stubs live in a range no real code uses (see bl2vr/host/host.h G_IMPORT). */
#define RT_IMPORT_LO 0x00007ff000000000ULL
#define RT_IMPORT_HI 0x00007ff100000000ULL

/* address -> translated function: the exe's table plus one per translated DLL */
static const FnEnt *tables[24] = { gen_table };
static unsigned table_counts[24], ntables = 1;
void rt_add_table(const FnEnt *t, unsigned n) { if (ntables < 24) { tables[ntables] = t; table_counts[ntables++] = n; } }

/* Every indirect call and vtable call looks its target up: one hash of all tables, built once
 * the tables are complete (before guest threads start) and read-only after that. */
static FnEnt *hash; static uint64_t hash_mask; static unsigned hash_built_for;
static uint64_t hidx(uint64_t a) { return (a * 0x9E3779B97F4A7C15ULL) >> 20; }
/* host replacements for guest functions reached by indirect / vtable calls (direct calls in the
 * generated code are redirected at build time, tools\build-gen.ps1). Set before guest threads
 * start; they win over the tables. The host function calls the generated f_X itself. */
static FnEnt overrides[32]; static unsigned noverrides;
static unsigned override_gen;                              /* flushes the per-thread caches */
/* Also called while guest threads run (the movement getter and FindSkelControl hooks are found at
 * level load). The hash must not be rebuilt then: freeing it under other threads' lookups damaged
 * the heap (crashes on loading a level, user 2026-12-26). A guest function is already in it, so
 * only its pointer is stored. */
void rt_override(uint64_t addr, GenFn fn) {
    if (noverrides >= 32) return;
    overrides[noverrides].addr = addr; overrides[noverrides].fn = fn; noverrides++;
    if (hash)
        for (uint64_t j = hidx(addr) & hash_mask; hash[j].fn; j = (j + 1) & hash_mask)
            if (hash[j].addr == addr) { __atomic_store_n(&hash[j].fn, fn, __ATOMIC_RELEASE); break; }
    __atomic_add_fetch(&override_gen, 1, __ATOMIC_RELEASE);
}
static void hash_build(void) {
    table_counts[0] = gen_count;
    unsigned total = noverrides; for (unsigned i = 0; i < ntables; i++) total += table_counts[i];
    uint64_t size = 1; while (size < (uint64_t)total * 2) size <<= 1;
    FnEnt *h = calloc(size, sizeof *h);
    for (unsigned k = noverrides; k-- > 0;) {
        uint64_t j = hidx(overrides[k].addr) & (size - 1);
        while (h[j].fn && h[j].addr != overrides[k].addr) j = (j + 1) & (size - 1);
        if (!h[j].fn) h[j] = overrides[k];
    }
    for (unsigned i = 0; i < ntables; i++)
        for (unsigned k = 0; k < table_counts[i]; k++) {
            uint64_t j = hidx(tables[i][k].addr) & (size - 1);
            while (h[j].fn && h[j].addr != tables[i][k].addr) j = (j + 1) & (size - 1);
            if (!h[j].fn) h[j] = tables[i][k];          /* first table wins */
        }
    free(hash); hash = h; hash_mask = size - 1; hash_built_for = ntables;
}
static GenFn find_slow(uint64_t a) {
    if (hash_built_for != ntables) hash_build();
    for (uint64_t j = hidx(a) & hash_mask;; j = (j + 1) & hash_mask) {
        if (!hash[j].fn) return 0;
        if (hash[j].addr == a) return hash[j].fn;
    }
}
/* The hash is megabytes, so each lookup was a cache miss (4% of the Quest render thread). A small
 * cache per thread of the targets it called lately (16 KB, stays in the CPU's cache) answers
 * almost every virtual call; per thread, so no locking and no torn entries. */
/* The cache lives in the Cpu (one Cpu runs on one thread at a time), not in __thread storage:
 * thread-locals of a dlopen'd library cost a tlsdesc resolver call on every access on Android. */
/* stored in Cpu.user (rt/cpu_ext.h), so cpu.h and the generated code stay as they are */
static GenFn find_cached(Cpu *c, uint64_t a) {
    CpuExt *e = cpu_ext(c);
    unsigned i = (unsigned)((a >> 4) ^ (a >> 14)) & ((1u << CPU_EXT_FC_BITS) - 1);
    const unsigned now = ntables + 256u * __atomic_load_n(&override_gen, __ATOMIC_ACQUIRE);
    if (e->fc[i].addr == a && e->fc_for == now && a) return (GenFn)e->fc[i].fn;
    if (e->fc_for != now) { memset(e->fc, 0, sizeof e->fc); e->fc_for = now; }
    GenFn f = find_slow(a);
    if (f) { e->fc[i].addr = a; e->fc[i].fn = (void *)f; }
    return f;
}
GenFn rt_find_fn(uint64_t a) { return find_slow(a); }

void call_ind(Cpu *c, uint64_t target) {
    if (target >= RT_IMPORT_LO && target < RT_IMPORT_HI && rt_import_hook) { rt_import_hook(c, target); return; }
    GenFn f = find_cached(c, target);
    if (f) { f(c); return; }
    if (rt_import_hook) { rt_import_hook(c, target); return; }
    fprintf(stderr, "call_ind: no function at %016llx\n", (unsigned long long)target);
    abort();
}

void jmp_ind(Cpu *c, uint64_t target) { call_ind(c, target); }

void rt_unsup(Cpu *c, uint64_t addr) {
    c->unsup_at = addr;
    fprintf(stderr, "untranslated operation at %016llx\n", (unsigned long long)addr);
    abort();
}

void rt_badret(Cpu *c, uint64_t expected) {
    fprintf(stderr, "call returned to %016llx, expected %016llx\n",
            (unsigned long long)R8(0x288), (unsigned long long)expected);
    abort();
}

int rt_retmiss(Cpu *c, uint64_t expected) {
    if (c->unw_active) {
        if (expected != c->unw_ret) return 1;          /* a frame the exception leaves: return now */
        c->unw_active = 0;                             /* the frame with the catch: go on after it */
        jmp_ind(c, c->unw_k);
        return 1;                                      /* the continuation ran this function's return */
    }
#ifdef FGM_RETCHK
    rt_badret(c, expected);
#endif
    return 0;
}

void rt_div0(Cpu *c) { (void)c; fprintf(stderr, "guest divide by zero\n"); abort(); }

/* kept for the shared header; x64 MSVC code has no x87 */
double ld80(const uint8_t *p) {
    uint64_t m; uint16_t se;
    memcpy(&m, p, 8); memcpy(&se, p + 8, 2);
    int e = se & 0x7fff;
    double v;
    if (e == 0 && m == 0) v = 0.0;
    else if (e == 0x7fff) v = (m << 1) ? NAN : INFINITY;
    else v = ldexp((double)m, e - 16383 - 63);
    return (se & 0x8000) ? -v : v;
}
void st80(uint8_t *p, double v) {
    uint64_t m = 0; uint16_t se = 0;
    if (isnan(v)) { m = 0xC000000000000000ULL; se = 0x7fff; }
    else if (isinf(v)) { m = 0x8000000000000000ULL; se = 0x7fff | (v < 0 ? 0x8000 : 0); }
    else if (v != 0.0) {
        int e; double f = frexp(fabs(v), &e);
        m = (uint64_t)ldexp(f, 64);
        se = (uint16_t)(e - 1 + 16383) | (v < 0 ? 0x8000 : 0);
    } else if (signbit(v)) se = 0x8000;
    memcpy(p, &m, 8); memcpy(p + 8, &se, 2);
}

/* counts of instructions whose result depends on the machine or the moment (tests skip
 * functions that used them) */
unsigned rt_rdtsc_calls, rt_cpuid_calls;
#include <stdatomic.h>
/* LOCK-prefixed instructions: one global lock makes each locked read-modify-write atomic
 * against the others (guest threads are real host threads). */
static atomic_flag rt_lock_flag = ATOMIC_FLAG_INIT;
void rt_lock(void) { while (atomic_flag_test_and_set_explicit(&rt_lock_flag, memory_order_acquire)) { } }
void rt_unlock(void) { atomic_flag_clear_explicit(&rt_lock_flag, memory_order_release); }
uint64_t (*rt_rdtsc_hook)(Cpu *c);
uint64_t co_rdtsc(Cpu *c) { static uint64_t t; rt_rdtsc_calls++; if (rt_rdtsc_hook) return rt_rdtsc_hook(c); return t += 1000; }
uint32_t (*rt_swi_hook)(Cpu *c, uint64_t at, uint8_t n);
uint32_t co_swi(Cpu *c, uint64_t at, uint8_t n) {
    if (rt_swi_hook) return rt_swi_hook(c, at, n);
    /* INT3: the game's asserts / debug breaks. Print registers that point at text and the code
     * addresses on the stack, then stop. */
    fprintf(stderr, "guest INT %u at %016llx (rsp %016llx)\n", n, (unsigned long long)at, (unsigned long long)R8(0x20));
    static const char *rn[16] = { "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
                                  "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15" };
    for (int i = 0; i < 16; i++) {
        uint64_t p = R8(i < 8 ? i * 8 : 0x80 + (i - 8) * 8);
        if (p < 0x10000u || p >= 0x800000000000ULL) continue;
        fprintf(stderr, "  %s = %016llx\n", rn[i], (unsigned long long)p);
    }
    abort();
}
uint32_t co_in(Cpu *c, uint16_t port) { (void)c; (void)port; return 0; }
void co_out(Cpu *c, uint16_t port, uint32_t v) { (void)c; (void)port; (void)v; }

/* Reports a plain SSE2..SSE4.1 x86-64 CPU. Results go to the scratch block as EAX,EBX,EDX,ECX
 * (the order the generated code reads them back). */
uint64_t rt_cpuid(Cpu *c, uint32_t leaf) {
    uint32_t *o = (uint32_t *)MEM(c->scratch);
    rt_cpuid_calls++;
    o[0] = o[1] = o[2] = o[3] = 0;
    if (leaf == 0) { o[0] = 1; memcpy(&o[1], "Genu", 4); memcpy(&o[2], "ineI", 4); memcpy(&o[3], "ntel", 4); }
    else if (leaf == 1) { o[0] = 0x000306C3; o[2] = 0x07808111 | (1u << 25) | (1u << 26) | (1u << 23) | (1u << 15); o[3] = 1; }
    else if (leaf == 0x80000000u) { o[0] = 0x80000004u; }
    else if (leaf >= 0x80000002u && leaf <= 0x80000004u) {
        static const char brand[49] = "Translated x86-64 CPU (Borderlands 2 VR port)   ";
        memcpy(o, brand + 16 * (leaf - 0x80000002u), 16);
    }
    return c->scratch;   /* x64 p-code reads the result through an 8-byte pointer */
}

/* The real instructions use a lookup table; exact bits differ per CPU model.
 * These give the correctly rounded value, which is inside the documented error bound. */
float rt_rsqrt(float v) { return (float)(1.0 / sqrt((double)v)); }
float rt_rcp(float v) { return (float)(1.0 / (double)v); }
