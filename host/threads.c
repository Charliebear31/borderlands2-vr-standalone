/* Guest CPU contexts: one per thread, each with its own stack (plain host memory) and a small
 * TEB that GS points at (the exe's thread-local data goes through TlsGetValue, not the TEB). */
#include "host.h"
#include <stdarg.h>
#include <string.h>

Cpu *g_cpus[256];
volatile int g_ncpus;

Cpu *cpu_new(uint64_t stack_size) {
    Cpu *c;
#ifdef _WIN32
    c = _aligned_malloc(sizeof *c, 64);
#else
    if (posix_memalign((void **)&c, 64, sizeof *c)) c = 0;
#endif
    if (!c) host_fatal("out of memory");
    memset(c, 0, sizeof *c);
    uint8_t *stack = malloc(stack_size + 64);
    if (!stack) host_fatal("out of memory for a %llu byte guest stack", (unsigned long long)stack_size);
    uint8_t *scratch = calloc(1, 64);
    uint64_t top = (GA(stack) + stack_size) & ~15ull;
    RSP = top - 0x100;                  /* 16-byte aligned; cpu_call pushes from here */
    /* a small TEB: only two instructions in the exe read GS, the CRT startup's gs:[0x30] (TEB
     * self pointer, then its StackBase at +8) and the stack probe's gs:[0x10] (StackLimit) */
    uint8_t *teb = calloc(1, 0x1000);
    *(uint64_t *)(teb + 0x08) = top;              /* StackBase */
    *(uint64_t *)(teb + 0x10) = GA(stack);        /* StackLimit */
    *(uint64_t *)(teb + 0x30) = GA(teb);          /* Self */
    R8(0x118) = GA(teb);                          /* GS_OFFSET */
    R4(0x1094) = 0x1f80;                /* MXCSR: all exceptions masked, round to nearest */
    c->scratch = GA(scratch);
    int n = __sync_fetch_and_add(&g_ncpus, 1);
    if (n < 256) g_cpus[n] = c;
    c->tid = (uint32_t)n + 1;
    return c;
}

/* Calls guest code from the host with the Windows x64 convention: the first four arguments in
 * RCX, RDX, R8, R9 (also written to the shadow space), the rest on the stack after the 32-byte
 * shadow space, RSP 16-byte aligned at the call (so 8 off inside the callee after the return
 * address). Returns with RSP restored. */
#define RET_MAGIC 0xFFFFFFFFFFFFFFF0ull
void cpu_call(Cpu *c, uint64_t fn, int nargs, const uint64_t *args) {
    if (g_native_game && fn < G_IMPORT) { native_cpu_call(c, fn, nargs, args); return; }
    uint64_t sp0 = RSP;
    uint64_t nstack = nargs > 4 ? (uint64_t)nargs : 4;
    uint64_t sp = (sp0 - 8 * nstack) & ~15ull;          /* argument block, aligned */
    for (int i = 0; i < nargs; i++) M8(sp + 8 * (uint64_t)i) = args[i];
    if (nargs > 0) RCX = args[0];
    if (nargs > 1) RDX = args[1];
    if (nargs > 2) R8_ = args[2];
    if (nargs > 3) R9_ = args[3];
    /* float arguments: a caller that passes them sets XMM0-3 itself before calling */
    sp -= 8; M8(sp) = RET_MAGIC;
    RSP = sp;
    call_ind(c, fn);
    if (c->unw_active) host_fatal("a C++ exception left game code called back by the host (fn %llx)", (unsigned long long)fn);
    RSP = sp0;
}

uint64_t guest_call(Cpu *c, uint64_t fn, int nargs, ...) {
    uint64_t args[16];
    va_list ap; va_start(ap, nargs);
    for (int i = 0; i < nargs && i < 16; i++) args[i] = va_arg(ap, uint64_t);
    va_end(ap);
    cpu_call(c, fn, nargs, args);
    return RAX;
}
