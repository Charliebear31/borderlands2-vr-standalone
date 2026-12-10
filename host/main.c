/* Entry of the PC / Quest host: load the game image, bind imports, run the game's own entry
 * point (its C runtime startup, which calls WinMain). 64-bit version of fgm/host/main.c.
 * usage: bl2vr [--trace-imports] <Borderlands 2 VR folder (holds Binaries, Engine, WillowGame)> */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE                                   /* strcasestr */
#endif
#include "host.h"
#include <string.h>
#include <pthread.h>
uint64_t host_time_ns(void);
#ifdef _WIN32                                         /* mingw has no strcasestr */
#include <ctype.h>
static const char *strcasestr(const char *h, const char *n) {
    size_t nl = strlen(n);
    for (; *h; h++) { size_t i = 0; while (i < nl && tolower((unsigned char)h[i]) == tolower((unsigned char)n[i])) i++; if (i == nl) return h; }
    return 0;
}
#endif

extern void (*rt_import_hook)(Cpu *c, uint64_t target);
extern void (*rt_fatal_hook)(const char *why);

static int trace_imports;

void import_dispatch(Cpu *c, uint64_t target);
static void import_hook(Cpu *c, uint64_t target) { import_dispatch(c, target); }
/* code watchpoints for modules built with FGM_WHERE (build-gen.ps1, BL2VR_WATCH_GEN):
 * BL2VR_WATCH=addr[,addr] logs the registers each time (first 40) that instruction runs */
uint64_t rt_watch0 = 1, rt_watch1 = 1;
/* BL2VR_HWATCH_RBP=off: at the first watch hit, a hardware write-watch (8 bytes, this thread) on
 * guest RBP+off; each write logs the host instruction that did it (PC host only) */
static uint64_t hw_addr;
#ifdef _WIN32
#include <windows.h>
static LONG CALLBACK hw_veh(EXCEPTION_POINTERS *ep) {
    CONTEXT *x = ep->ContextRecord; DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code == 0xE0B12001u) {
        x->ContextFlags |= CONTEXT_DEBUG_REGISTERS;
        x->Dr0 = hw_addr; x->Dr7 = 1 | (1u << 16) | (2u << 18);   /* write, 8 bytes */
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (code == EXCEPTION_SINGLE_STEP && (x->Dr6 & 1)) {
        static int k;
        if (k++ < 20) host_log("HWATCH write to %llx by host %llx, now %llx", (unsigned long long)hw_addr,
                               (unsigned long long)x->Rip, (unsigned long long)*(uint64_t *)(uintptr_t)hw_addr);
        x->Dr6 = 0;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif
void rt_watch_hit(Cpu *c, uint64_t a) {
    static int n;
    const char *hw = getenv("BL2VR_HWATCH_RBP");
    const char *hs = getenv("BL2VR_HWATCH_RSI");          /* the same, on RSI+off */
    if ((hw || hs) && !hw_addr) {
        hw_addr = hw ? RBP + (uint64_t)strtoll(hw, 0, 16) : RSI + (uint64_t)strtoll(hs, 0, 16);
        host_log("HWATCH on %llx (rbp %llx), now %llx", (unsigned long long)hw_addr, (unsigned long long)RBP,
                 (unsigned long long)M8(hw_addr));
#ifdef _WIN32
        AddVectoredExceptionHandler(1, hw_veh);
        RaiseException(0xE0B12001u, 0, 0, 0);
#endif
    }
    /* BL2VR_WATCH_VEC=off: only report hits where [RCX+off],[RCX+off+8] is not a sane
     * begin/end pair (end < begin or over 4 GB apart): finds when an object first turns to junk */
    static const char *wv; static int wv_init;
    if (!wv_init) { wv_init = 1; wv = getenv("BL2VR_WATCH_VEC"); }
    if (wv) {
        uint64_t o = RCX + (uint64_t)strtoll(wv, 0, 16), b = M8(o), e = M8(o + 8);
        static uint64_t good; static int bad;
        if (e >= b && e - b < (1ull << 32)) { good++; return; }
        if (bad++ < 6) host_log("WATCH_VEC %llx [t%u] obj %llx begin %llx end %llx (after %llu good hits) ret %llx", (unsigned long long)a, c->tid,
                                (unsigned long long)RCX, (unsigned long long)b, (unsigned long long)e, (unsigned long long)good, (unsigned long long)M8(RSP));
        return;
    }
    if (n++ < 40)
        host_log("WATCH %llx [t%u] rax %llx rbx %llx rcx %llx rdx %llx rsp %llx rbp %llx rsi %llx rdi %llx [rsp] %llx",
                 (unsigned long long)a, c->tid, (unsigned long long)RAX, (unsigned long long)RBX, (unsigned long long)RCX,
                 (unsigned long long)RDX, (unsigned long long)RSP, (unsigned long long)RBP, (unsigned long long)RSI,
                 (unsigned long long)RDI, (unsigned long long)M8(RSP));
    if (n <= 40) host_log("   [rsp+0x28..0x40] %llx %llx %llx %llx", (unsigned long long)M8(RSP + 0x28), (unsigned long long)M8(RSP + 0x30),
                          (unsigned long long)M8(RSP + 0x38), (unsigned long long)M8(RSP + 0x40));
}
static void watch_init(void) {
    const char *w = getenv("BL2VR_WATCH");
    if (w) { unsigned long long a = 0, b = 0; sscanf(w, "%llx,%llx", &a, &b); rt_watch0 = a; rt_watch1 = b ? b : 1; }
}
void import_dispatch(Cpu *c, uint64_t target) {
    if (target >= G_IMPORT && (target - G_IMPORT) / 16 < g_nimports && !((target - G_IMPORT) & 15)) {
        uint32_t n = (uint32_t)((target - G_IMPORT) / 16);
        Import *im = &g_imports[n];
        /* counted only while tracing (BL2VR_TRACE_DLL): a counter every thread writes on every call
         * bounces its cache line between cores */
        static const char *tdll0 = (const char *)1;
        if (tdll0 == (const char *)1) tdll0 = getenv("BL2VR_TRACE_DLL");
        if (tdll0) im->calls++;
        if (trace_imports) host_log("  [t%u] %s!%s (ret %016llx)", c->tid, im->dll, im->name, (unsigned long long)M8(RSP));
        /* BL2VR_TRACE_DLL=a,b: the first 3 calls of each import from a DLL/interface whose name contains a or b */
        static const char *tdll = (const char *)1;
        if (tdll == (const char *)1) tdll = getenv("BL2VR_TRACE_DLL");
        /* ... and every 5 s, how often each of them was called since the last report */
        static uint64_t trep_ns; static uint32_t *tlast; static pthread_mutex_t tmx = PTHREAD_MUTEX_INITIALIZER;
        if (tdll && host_time_ns() - trep_ns > 5000000000ull && !pthread_mutex_trylock(&tmx)) {
            if (host_time_ns() - trep_ns > 5000000000ull) {
                trep_ns = host_time_ns();
                if (!tlast) tlast = calloc(65536, 4);
                char out[1024]; int o = 0;
                for (uint32_t k = 0; k < g_nimports && k < 65536; k++) {
                    uint32_t d = g_imports[k].calls - tlast[k]; tlast[k] = g_imports[k].calls;
                    if (!d || o > 900) continue;
                    char l[256]; snprintf(l, sizeof l, "%s", tdll); char *sv = 0;
                    for (char *t = strtok_r(l, ",", &sv); t; t = strtok_r(0, ",", &sv))
                        if (strcasestr(g_imports[k].dll, t)) { o += snprintf(out + o, sizeof out - o, " %.10s!%s:%u", g_imports[k].dll, g_imports[k].name, d); break; }
                }
                if (o) host_log("calls 5s:%s", out);
            }
            pthread_mutex_unlock(&tmx);
        }
        if (tdll && im->calls <= 3) {
            char l[256]; snprintf(l, sizeof l, "%s", tdll);
            char *sv = 0;
            for (char *t = strtok_r(l, ",", &sv); t; t = strtok_r(0, ",", &sv))
                if (strcasestr(im->dll, t)) {
                    host_log("trace %s!%s #%u (%llx, %llx, %llx, %llx) from %llx", im->dll, im->name, im->calls,
                             (unsigned long long)RCX, (unsigned long long)RDX, (unsigned long long)R8_,
                             (unsigned long long)R9_, (unsigned long long)M8(RSP));
                    break;
                }
        }
        /* BL2VR_TRACE_FROM=lo-hi: log imports called from code in [lo,hi) with args and result */
        static uint64_t tr_lo = 1, tr_hi;
        if (tr_lo == 1) { tr_lo = 0; const char *t = getenv("BL2VR_TRACE_FROM"); if (t) sscanf(t, "%llx-%llx", (unsigned long long *)&tr_lo, (unsigned long long *)&tr_hi); }
        uint64_t ra = M8(RSP);
        if (tr_hi && ra >= tr_lo && ra < tr_hi && im->fn) {
            host_log("  [t%u] %s(%llx, %llx, %llx, %llx) from %llx", c->tid, im->name, (unsigned long long)RCX,
                     (unsigned long long)RDX, (unsigned long long)R8_, (unsigned long long)R9_, (unsigned long long)ra);
            uint32_t prev = c->in_import; c->in_import = n + 1; c->pc = ra;
            im->fn(c);
            c->in_import = prev;
            host_log("  [t%u]   %s -> %llx", c->tid, im->name, (unsigned long long)RAX);
            return;
        }
        if (!im->fn) host_fatal("import not implemented: %s!%s (called from before %016llx)",
                                im->dll, im->name, (unsigned long long)M8(RSP));
        uint32_t prev = c->in_import;
        c->in_import = n + 1;
        c->pc = M8(RSP);
        im->fn(c);
        c->in_import = prev;
        return;
    }
    if (native_try_call(c, target)) return;
    if (getenv("BL2VR_DBG_OBJ")) {                 /* temporary: dump an object, its vtable and slots */
        uint64_t o = strtoull(getenv("BL2VR_DBG_OBJ"), 0, 16), p = M8(o), vt = p ? M8(p) : 0;
        host_log("dbg: [%llx] = %llx, vtable %llx: %llx %llx %llx", (unsigned long long)o, (unsigned long long)p,
                 (unsigned long long)vt, (unsigned long long)(vt ? M8(vt) : 0), (unsigned long long)(vt ? M8(vt + 8) : 0),
                 (unsigned long long)(vt ? M8(vt + 16) : 0));
    }
    host_fatal("call to %016llx: not a translated function or import (return address %016llx; rcx %llx rdx %llx r8 %llx rax %llx)",
               (unsigned long long)target, (unsigned long long)M8(RSP), (unsigned long long)RCX,
               (unsigned long long)RDX, (unsigned long long)R8_, (unsigned long long)RAX);
}

static void fatal_hook(const char *why) { host_fatal("runtime stop in %s", why); }

static int in_image(uint64_t v) { return v >= g_exe.base + 0x1000 && v < g_exe.base + g_exe.size; }

#ifdef _WIN32
#include <windows.h>
static void dump_threads(void);
/* host crash: say what was touched and where every guest thread was */
static LONG CALLBACK crash_handler(EXCEPTION_POINTERS *e) {
    DWORD code = e->ExceptionRecord->ExceptionCode;
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_INT_DIVIDE_BY_ZERO && code != EXCEPTION_STACK_OVERFLOW &&
        code != EXCEPTION_ILLEGAL_INSTRUCTION) return EXCEPTION_CONTINUE_SEARCH;
    uintptr_t a = e->ExceptionRecord->NumberParameters > 1 ? e->ExceptionRecord->ExceptionInformation[1] : 0;
    int write = e->ExceptionRecord->NumberParameters > 0 && e->ExceptionRecord->ExceptionInformation[0] == 1;
    uintptr_t hb = (uintptr_t)GetModuleHandleW(0), ha = (uintptr_t)e->ExceptionRecord->ExceptionAddress;
    fprintf(stderr, "HOST CRASH %08lx at host %p (bl2vr.exe 0x200000000 + %llx), %s %p\n", code, (void *)ha,
            (unsigned long long)(ha - hb), write ? "writing" : "reading", (void *)a);
    dump_threads();
    TerminateProcess(GetCurrentProcess(), code);
    return EXCEPTION_CONTINUE_SEARCH;
}
/* BL2VR_DUMP_AFTER=<seconds>: then show where every guest thread is and stop (hang hunting) */
static DWORD WINAPI dump_after(void *p) {
    Sleep((DWORD)(uintptr_t)p * 1000);
    fprintf(stderr, "THREAD DUMP after %u s\n", (unsigned)(uintptr_t)p);
    dump_threads();
    TerminateProcess(GetCurrentProcess(), 3);
    return 0;
}
static void dump_threads(void) {
    for (int i = 0; i < g_ncpus && i < 256; i++) {
        Cpu *c = g_cpus[i];
        if (c->in_import) fprintf(stderr, "  t%u in %s!%s, called from before %016llx\n", c->tid,
                                  g_imports[c->in_import - 1].dll, g_imports[c->in_import - 1].name, (unsigned long long)c->pc);
        else fprintf(stderr, "  t%u at %016llx rax %llx rcx %llx rdx %llx r8 %llx r9 %llx rsp %llx\n", c->tid, (unsigned long long)c->pc,
                     (unsigned long long)RAX, (unsigned long long)RCX, (unsigned long long)RDX,
                     (unsigned long long)R8_, (unsigned long long)R9_, (unsigned long long)RSP);
        fprintf(stderr, "     stack:");
        uint64_t sp = RSP;
        for (int k = 0, shown = 0; k < 2048 && shown < 24; k++, sp += 8) {
            MEMORY_BASIC_INFORMATION mi;
            if (!VirtualQuery((void *)(uintptr_t)sp, &mi, sizeof mi) || mi.State != MEM_COMMIT) break;
            uint64_t v = M8(sp);
            if (in_image(v)) { fprintf(stderr, " %llx", (unsigned long long)v); shown++; }
        }
        fprintf(stderr, "\n");
    }
    fflush(stderr);
}
#endif

int main(int argc, char **argv) {
#ifdef _WIN32
    AddVectoredExceptionHandler(0, crash_handler);
    if (getenv("BL2VR_DUMP_AFTER")) CreateThread(0, 0, dump_after, (void *)(uintptr_t)atoi(getenv("BL2VR_DUMP_AFTER")), 0, 0);
#endif
    const char *dir = 0;
    watch_init();
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--trace-imports")) trace_imports = 1;
        else if (!strcmp(argv[i], "--native")) native_mode_init();
        else dir = argv[i];
    }
    if (!dir) { fprintf(stderr, "usage: bl2vr [--trace-imports] <Borderlands 2 VR folder>\n"); return 2; }
    snprintf(g_game_dir, sizeof g_game_dir, "%s", dir);
    char path[1200];
    snprintf(path, sizeof path, "%s/Binaries/Win64/Borderlands2VR.exe", dir);
    if (!load_image(path, &g_exe)) host_fatal("cannot load %s", path);
    if (g_exe.base != G_IMAGE) host_fatal("unexpected image base %016llx", (unsigned long long)g_exe.base);
    host_log("loaded %s at %016llx, size %llx, entry %016llx", path, (unsigned long long)g_exe.base,
             (unsigned long long)g_exe.size, (unsigned long long)g_exe.entry);
    rt_import_hook = import_hook;
    rt_fatal_hook = fatal_hook;
    { extern void script_patches_start(void); script_patches_start(); }   /* script_patch.c */
    dlls_register();
    imports_bind();
    Cpu *c = cpu_new(G_STACK_SIZE);
    c->tid = 1;                      /* the main thread's id (shims_kernel.c cur_tid starts at 1) */
    dlls_init_pending(c);
    host_log("starting game entry %016llx", (unsigned long long)g_exe.entry);
    cpu_call(c, g_exe.entry, 0, 0);
    host_log("game entry returned, rax=%016llx", (unsigned long long)RAX);
    return 0;
}
