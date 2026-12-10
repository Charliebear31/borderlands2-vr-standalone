/* Quest: the game's D3D11/DXGI go to DXVK (libdxvk_d3d11.so / libdxvk_dxgi.so, arm64, built by
 * tools/build-dxvk.ps1). Guest address == host address, so DXVK's COM objects, vtables and mapped
 * memory are ordinary pointers for the game, exactly as with the real DLLs on the PC host. Only
 * the call needs bridging: a guest call to an address inside a DXVK library comes here, and the
 * Windows x64 arguments are moved into an AAPCS64 call.
 *  - Which arguments are integers and which floats: com_sigs.h (tools/gen-comsigs.py, from DXVK's
 *    own d3d11/dxgi headers), one signature per vtable slot. The slot is found by looking the
 *    target up in the vtable of `this` (RCX); the interface that vtable belongs to is found once
 *    per vtable by asking the object (QueryInterface for every known IID: the deepest interface
 *    that answers with the same pointer). Exports (D3D11CreateDevice...) have fixed signatures.
 *  - Win64: argument k is in RCX/RDX/R8/R9 or XMM0-3 by position, k >= 4 at [RSP + 8 + 8k]
 *    (RSP points at the return address). AAPCS64: integers packed into x0-x7 then the stack,
 *    floats into v0-v7. A double-typed parameter carries a float's bits unchanged in its low half.
 * The resolved signature is cached per target address (lock-free reads, a mutex for inserts). */
#include "shim.h"

#if defined(__aarch64__) && !defined(_WIN32)
#include <dlfcn.h>
#include <link.h>
#include <pthread.h>
#include <string.h>
#include <strings.h>
#include "com_sigs.h"

/* ---- the DXVK libraries and their code ranges ---- */
typedef struct { const char *dll, *so; void *h; } Lib;
static Lib libs[] = { { "dxgi.dll", "libdxvk_dxgi.so", 0 }, { "d3d11.dll", "libdxvk_d3d11.so", 0 } };
#define NLIBS (sizeof libs / sizeof *libs)
static struct { uint64_t lo, hi; } code[8];
static int ncode;

static int phdr_cb(struct dl_phdr_info *in, size_t sz, void *u) {
    (void)sz; (void)u;
    if (!in->dlpi_name || !strstr(in->dlpi_name, "libdxvk_")) return 0;
    for (int i = 0; i < in->dlpi_phnum && ncode < 8; i++) {
        const ElfW(Phdr) *p = &in->dlpi_phdr[i];
        if (p->p_type != PT_LOAD || !(p->p_flags & PF_X)) continue;
        uint64_t lo = in->dlpi_addr + p->p_vaddr, hi = lo + p->p_memsz;
        int dup = 0;
        for (int k = 0; k < ncode; k++) if (code[k].lo == lo) dup = 1;
        if (!dup) { code[ncode].lo = lo; code[ncode].hi = hi; ncode++;
                    host_log("native: %s code %llx-%llx", in->dlpi_name, (unsigned long long)lo, (unsigned long long)hi); }
    }
    return 0;
}
static int is_native_code(uint64_t a) {
    for (int i = 0; i < ncode; i++) if (a >= code[i].lo && a < code[i].hi) return 1;
    return 0;
}

/* ---- signature cache: target address -> signature ---- */
#define NCACHE 16384
static struct { uint64_t key; const char *sig; const char *name; } cache[NCACHE];
static pthread_mutex_t cache_mx = PTHREAD_MUTEX_INITIALIZER;
static int cache_find(uint64_t a, const char **sig, const char **name) {
    for (uint32_t i = (uint32_t)(a >> 2) & (NCACHE - 1), n = 0; n < NCACHE; i = (i + 1) & (NCACHE - 1), n++) {
        uint64_t k = __atomic_load_n(&cache[i].key, __ATOMIC_ACQUIRE);
        if (k == a) { *sig = cache[i].sig; if (name) *name = cache[i].name; return 1; }
        if (!k) return 0;
    }
    return 0;
}
static void cache_put(uint64_t a, const char *sig, const char *name) {   /* cache_mx held */
    for (uint32_t i = (uint32_t)(a >> 2) & (NCACHE - 1), n = 0; n < NCACHE; i = (i + 1) & (NCACHE - 1), n++) {
        if (cache[i].key == a) return;
        if (!cache[i].key) { cache[i].sig = sig; cache[i].name = name; __atomic_store_n(&cache[i].key, a, __ATOMIC_RELEASE); return; }
    }
    host_fatal("native: signature cache full");
}

/* ---- vtable -> interface (found once per vtable) ---- */
#define NVT 1024
static struct { uint64_t vt; const ComIface *ifc; } vts[NVT];
static int nvt;
typedef int32_t (*QiFn)(void *, const void *, void **);
typedef uint32_t (*RelFn)(void *);
static const ComIface *vtable_iface(uint64_t obj, uint64_t vt) {   /* cache_mx held */
    for (int i = 0; i < nvt; i++) if (vts[i].vt == vt) return vts[i].ifc;
    const ComIface *best = 0;
    QiFn qi = (QiFn)(uintptr_t)M8(vt);
    RelFn rel = (RelFn)(uintptr_t)M8(vt + 16);
    /* deepest interfaces first, stop at the first one answered with this same pointer (every
     * miss makes DXVK log a warning) */
    static const ComIface *order[N_COM_IFACES]; static unsigned nord;
    if (!nord) {
        for (unsigned k = 0; k < N_COM_IFACES; k++) order[nord++] = &com_ifaces[k];
        for (unsigned i = 1; i < nord; i++)
            for (unsigned j = i; j > 0 && order[j]->n > order[j - 1]->n; j--) { const ComIface *t = order[j]; order[j] = order[j - 1]; order[j - 1] = t; }
    }
    if (is_native_code((uint64_t)(uintptr_t)qi))
        for (unsigned k = 0; k < nord && !best; k++) {
            void *out = 0;
            if (qi((void *)(uintptr_t)obj, order[k]->iid, &out) >= 0 && out) {
                if ((uint64_t)(uintptr_t)out == obj) best = order[k];
                ((RelFn)(uintptr_t)M8(M8((uint64_t)(uintptr_t)out) + 16))(out);
            }
        }
    (void)rel;
    if (nvt < NVT) { vts[nvt].vt = vt; vts[nvt].ifc = best; nvt++; }
    if (getenv("BL2VR_NATIVE_LOG")) host_log("native: vtable %llx of %llx is %s", (unsigned long long)vt, (unsigned long long)obj, best ? best->name : "?");
    return best;
}

/* ---- the exports the game asks for ---- */
static const struct { const char *name, *sig; } exports[] = {
    { "CreateDXGIFactory", "iii" }, { "CreateDXGIFactory1", "iii" }, { "CreateDXGIFactory2", "iiii" },
    { "D3D11CreateDevice", "iiiiiiiiiii" }, { "D3D11CreateDeviceAndSwapChain", "iiiiiiiiiiiii" },
    { "DXGIGetDebugInterface1", "iiii" }, { "DXGIDeclareAdapterRemovalSupport", "i" },
    { 0, 0 } };

/* ---- the call ---- */
typedef uint64_t (*FnI)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                        double, double, double, double, double, double, double, double,
                        uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
typedef double (*FnF)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                      double, double, double, double, double, double, double, double,
                      uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
#define XMM(k) M8(GA(c->r) + 0x1200 + 0x40 * (uint64_t)(k))

static void call_sig(Cpu *c, uint64_t fn, const char *sig, const char *name) {
    uint64_t iv[16] = { 0 }; double fv[8] = { 0 };
    int ni = 0, nf = 0, nargs = (int)strlen(sig) - 1;
    for (int k = 0; k < nargs; k++) {
        char t = sig[1 + k];
        uint64_t raw = k == 0 ? RCX : k == 1 ? RDX : k == 2 ? R8_ : k == 3 ? R9_ : M8(RSP + 8 + 8 * (uint64_t)k);
        if (t == 'f' || t == 'd') {
            uint64_t bits = k < 4 ? XMM(k) : raw;
            if (t == 'f') bits &= 0xffffffffull;
            if (nf >= 8) host_fatal("native: %s has more than 8 float arguments", name);
            memcpy(&fv[nf++], &bits, 8);
        } else if (t == 'g') {                         /* GUID by value: Win64 pointer, AAPCS64 two registers */
            if (ni + 2 > 16) host_fatal("native: %s has too many arguments", name);
            iv[ni++] = M8(raw); iv[ni++] = M8(raw + 8);
        } else {
            if (ni >= 16) host_fatal("native: %s has more than 16 integer arguments", name);
            iv[ni++] = raw;
        }
    }
    if (sig[0] == 'f' || sig[0] == 'd') {
        double r = ((FnF)(uintptr_t)fn)(iv[0], iv[1], iv[2], iv[3], iv[4], iv[5], iv[6], iv[7],
                                       fv[0], fv[1], fv[2], fv[3], fv[4], fv[5], fv[6], fv[7],
                                       iv[8], iv[9], iv[10], iv[11], iv[12], iv[13], iv[14], iv[15]);
        uint64_t bits; memcpy(&bits, &r, 8);
        XMM(0) = sig[0] == 'f' ? bits & 0xffffffffull : bits;
    } else {
        uint64_t r = ((FnI)(uintptr_t)fn)(iv[0], iv[1], iv[2], iv[3], iv[4], iv[5], iv[6], iv[7],
                                         fv[0], fv[1], fv[2], fv[3], fv[4], fv[5], fv[6], fv[7],
                                         iv[8], iv[9], iv[10], iv[11], iv[12], iv[13], iv[14], iv[15]);
        if (sig[0] != 'v') RAX = r;
    }
}

int native_try_call(Cpu *c, uint64_t target) {
    if (!is_native_code(target)) return 0;
    const char *sig = 0, *name = 0;
    if (!cache_find(target, &sig, &name)) {
        pthread_mutex_lock(&cache_mx);
        if (!cache_find(target, &sig, &name)) {
            uint64_t obj = RCX, vt = obj > 0x10000 ? M8(obj) : 0;
            const ComIface *ifc = vt && is_native_code(M8(vt)) ? vtable_iface(obj, vt) : 0;
            int slot = -1;
            if (ifc) for (unsigned i = 0; i < ifc->n; i++) if (M8(vt + 8ull * i) == target) { slot = (int)i; break; }
            if (slot < 0) {
                pthread_mutex_unlock(&cache_mx);
                host_fatal("native: call to DXVK code %llx that is not a known export or a method of rcx %llx (vtable %llx, %s); return address %llx",
                           (unsigned long long)target, (unsigned long long)obj, (unsigned long long)vt, ifc ? ifc->name : "unknown interface",
                           (unsigned long long)M8(RSP));
            }
            sig = ifc->sig[slot];
            static char names[8192][64]; static int nn;
            if (nn < 8192) { snprintf(names[nn], 64, "%s::%s", ifc->name, ifc->meth[slot]); name = names[nn++]; } else name = "?";
            cache_put(target, sig, name);
            if (getenv("BL2VR_NATIVE_LOG")) host_log("native: %llx = %s (%s)", (unsigned long long)target, name, sig);
        }
        pthread_mutex_unlock(&cache_mx);
    }
    call_sig(c, target, sig, name);
    RIP = M8(RSP); RSP += 8;
    return 1;
}

static Lib *lib_by_dll(const char *base) {
    for (unsigned i = 0; i < NLIBS; i++) if (!strcasecmp(base, libs[i].dll)) return &libs[i];
    return 0;
}
uint64_t native_load(const char *base) {
    Lib *l = lib_by_dll(base);
    if (!l) return 0;
    pthread_mutex_lock(&cache_mx);
    if (!l->h) {
        l->h = dlopen(l->so, RTLD_NOW | RTLD_LOCAL);
        if (!l->h) { pthread_mutex_unlock(&cache_mx); host_fatal("native: dlopen(%s): %s", l->so, dlerror()); }
        ncode = 0; dl_iterate_phdr(phdr_cb, 0);
    }
    pthread_mutex_unlock(&cache_mx);
    host_log("LoadLibrary(%s) -> DXVK %s %p", base, l->so, l->h);
    return (uint64_t)(uintptr_t)l->h;
}
uint64_t native_module(const char *base) {
    Lib *l = lib_by_dll(base);
    return l && l->h ? (uint64_t)(uintptr_t)l->h : 0;
}
uint64_t native_proc(uint64_t module, const char *name) {
    Lib *l = 0;
    for (unsigned i = 0; i < NLIBS; i++) if (libs[i].h && (uint64_t)(uintptr_t)libs[i].h == module) l = &libs[i];
    if (!l) return (uint64_t)-1;
    for (int i = 0; exports[i].name; i++)
        if (!strcmp(exports[i].name, name)) {
            void *p = dlsym(l->h, name);
            if (!p) break;
            pthread_mutex_lock(&cache_mx);
            cache_put((uint64_t)(uintptr_t)p, exports[i].sig, exports[i].name);
            pthread_mutex_unlock(&cache_mx);
            host_log("GetProcAddress(%s, %s) -> DXVK %p", l->dll, name, p);
            return (uint64_t)(uintptr_t)p;
        }
    host_log("GetProcAddress(%s, %s) -> 0 (not bridged)", l->dll, name);
    return 0;
}

int g_native_game;
void native_mode_init(void) { host_fatal("--native needs the Windows x64 PC host"); }
void native_slot(uint64_t a) { (void)a; }
void native_image_exec(uint64_t base, uint64_t size) { (void)base; (void)size; }
void native_cpu_call(Cpu *c, uint64_t fn, int nargs, const uint64_t *args) { (void)c; (void)fn; (void)nargs; (void)args; }
#endif
