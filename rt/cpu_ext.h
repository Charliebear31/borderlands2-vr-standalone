/* Per-thread host data kept in Cpu.user (one Cpu runs on one thread at a time).
 * Android's linker serves every __thread access in a dlopen'd library through the tlsdesc
 * resolver (a call per access): 2.5% of the Quest game thread. The hot per-thread state of the
 * runtime (rt.c call cache) and of the hot shims (TlsGetValue / FlsGetValue / TlsSetValue)
 * lives here instead, reached from the Cpu every shim already has. */
#pragma once
#include <stdlib.h>
#include "cpu.h"

#define CPU_EXT_FC_BITS 10
#define CPU_EXT_NTLS 1088

typedef struct {
    unsigned fc_for;                                            /* rt.c: table count the cache is for */
    struct { uint64_t addr; void *fn; } fc[1 << CPU_EXT_FC_BITS];   /* rt.c: indirect-call targets */
    uint64_t tls_vals[CPU_EXT_NTLS];                            /* shims_kernel.c: TlsSetValue values */
    uint32_t tls_vgen[CPU_EXT_NTLS];                            /* slot generation each value was set under */
} CpuExt;

static inline CpuExt *cpu_ext(Cpu *c) {
    CpuExt *e = (CpuExt *)c->user;
    if (__builtin_expect(!e, 0)) {
        e = (CpuExt *)calloc(1, sizeof *e);
        if (!e) abort();
        c->user = e;
    }
    return e;
}
