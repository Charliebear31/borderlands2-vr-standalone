/* Loads the user's Borderlands2VR.exe (PE32+, x86-64) at its preferred base and binds its
 * imports. Only the data in the user's file is used; code bytes are loaded too (the game reads
 * constants and jump tables from .text/.rdata) but never executed: execution is the translated C.
 * The image goes at 0x140000000 exactly, so no relocations are needed (the translated code has
 * that base built in). 64-bit version of fgm/host/loader.c. */
#include "host.h"
#include <string.h>
#include <strings.h>
#include <ctype.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

Image g_exe;
char g_game_dir[1024];
Import *g_imports;
unsigned g_nimports;

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const uint8_t *p) { return rd32(p) | (uint64_t)rd32(p + 4) << 32; }

static void *map_fixed(uint64_t addr, uint64_t size) {
#ifdef _WIN32
    return VirtualAlloc((void *)(uintptr_t)addr, (SIZE_T)size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
    void *p = mmap((void *)(uintptr_t)addr, (size_t)size, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED) return 0;
    if ((uintptr_t)p != addr) { munmap(p, (size_t)size); return 0; }   /* old kernels ignore the flag */
    return p;
#endif
}

int load_image(const char *path, Image *img) { return load_image_at(path, img, 0); }

/* base relocations (IMAGE_REL_BASED_DIR64 = 10, ABSOLUTE = 0 is padding) */
static void relocate(uint64_t base, uint32_t rva, uint32_t size, uint64_t delta) {
    uint64_t p = base + rva, end = p + size;
    while (p + 8 <= end) {
        uint32_t page = M4(p), bsize = M4(p + 4);
        if (bsize < 8) break;
        for (uint64_t e = p + 8; e + 2 <= p + bsize; e += 2) {
            uint16_t v = M2(e); unsigned type = v >> 12;
            if (type == 10) M8(base + page + (v & 0xfff)) += delta;
            else if (type == 3) M4(base + page + (v & 0xfff)) += (uint32_t)delta;
            else if (type != 0) host_fatal("relocation type %u not handled", type);
        }
        p += bsize;
    }
}

/* force_base != 0: map there instead of the preferred base and apply the relocations (the
 * translated DLLs were rebased to the same address in Ghidra) */
int load_image_at(const char *path, Image *img, uint64_t force_base) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)n);
    if (!b || fread(b, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(b); return 0; }
    fclose(f);
    if (n < 0x400 || b[0] != 'M' || b[1] != 'Z') { free(b); return 0; }
    const uint8_t *nt = b + rd32(b + 0x3c);
    if (rd32(nt) != 0x4550 || rd16(nt + 4) != 0x8664) { free(b); return 0; }      /* PE, x86-64 */
    unsigned nsec = rd16(nt + 6), optsz = rd16(nt + 20);
    const uint8_t *opt = nt + 24;
    if (rd16(opt) != 0x20b) { free(b); return 0; }                                /* PE32+ */
    uint64_t pref = rd64(opt + 24);
    img->base = force_base ? force_base : pref;
    img->size = rd32(opt + 56);
    img->entry = rd32(opt + 16) ? img->base + rd32(opt + 16) : 0;
    const uint8_t *dd = opt + 112;                                                 /* data directories */
    img->export_rva = rd32(dd + 0);  img->export_size = rd32(dd + 4);
    img->import_rva = rd32(dd + 8);  img->import_size = rd32(dd + 12);
    img->rsrc_rva = rd32(dd + 16);   img->rsrc_size = rd32(dd + 20);
    img->pdata_rva = rd32(dd + 24);  img->pdata_size = rd32(dd + 28);
    uint32_t reloc_rva = rd32(dd + 40), reloc_size = rd32(dd + 44);
    if (!map_fixed(img->base, img->size)) {
        free(b);
        host_fatal("cannot map %s at its base %016llx (size %llx): that address is taken",
                   path, (unsigned long long)img->base, (unsigned long long)img->size);
    }
    memcpy(GP(img->base), b, rd32(opt + 60));                                     /* headers */
    const uint8_t *s = opt + optsz;
    for (unsigned i = 0; i < nsec; i++, s += 40) {
        uint32_t vsize = rd32(s + 8), va = rd32(s + 12), rsize = rd32(s + 16), raw = rd32(s + 20);
        uint32_t cp = rsize < vsize ? rsize : vsize;
        if ((uint64_t)raw + cp > (uint64_t)n) { free(b); return 0; }
        memcpy(GP(img->base + va), b + raw, cp);                                  /* the rest stays zero */
    }
    free(b);
    if (img->base != pref) {
        if (!reloc_rva) host_fatal("%s cannot move from %llx: no relocations", path, (unsigned long long)pref);
        relocate(img->base, reloc_rva, reloc_size, img->base - pref);
        M8(img->base + rd32(GP(img->base + 0x3c)) + 24 + 24) = img->base;           /* header ImageBase */
    }
    if (g_native_game) native_image_exec(img->base, img->size);
    return 1;
}

static void dll_upper(const char *dll, char *d, size_t cap) {
    size_t i;
    for (i = 0; dll[i] && i < cap - 1; i++) d[i] = (char)toupper((unsigned char)dll[i]);
    d[i] = 0;
    char *dot = strrchr(d, '.'); if (dot && (!strcmp(dot, ".DLL") || !strcmp(dot, ".EXE"))) *dot = 0;
}

uint64_t export_of_exe(const char *name) { return export_of(&g_exe, name); }

/* address of one of an image's exports, by name ("ordinal_N" for an ordinal) */
uint64_t export_of(const Image *img, const char *name) {
    uint64_t base = img->base, ed = base + img->export_rva;
    if (!img->export_rva) return 0;
    if (!strncmp(name, "ordinal_", 8)) {
        uint32_t o = (uint32_t)atoi(name + 8) - M4(ed + 16);
        return o < M4(ed + 20) ? base + M4(base + M4(ed + 28) + 4 * (uint64_t)o) : 0;
    }
    uint32_t nfn = M4(ed + 20), nnames = M4(ed + 24);
    uint64_t fns = base + M4(ed + 28), names = base + M4(ed + 32), ords = base + M4(ed + 36);
    /* names are sorted: binary search */
    uint32_t lo = 0, hi = nnames;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        int r = strcmp((const char *)GP(base + M4(names + 4 * (uint64_t)mid)), name);
        if (!r) {
            uint32_t idx = M2(ords + 2 * (uint64_t)mid);
            if (idx >= nfn) return 0;
            return base + M4(fns + 4 * (uint64_t)idx);
        }
        if (r < 0) lo = mid + 1; else hi = mid;
    }
    return 0;
}

/* Every imported function gets a fake address G_IMPORT + 16*index. call_ind() sends calls in
 * that range to the import hook (main.c), which runs the shim or stops with the import's name. */
static Shim find_shim(const char *dll, const char *name) {
    static const ShimEnt *const tables[] = { shims_crt, shims_kernel, shims_user, shims_misc, shims_ext, shims_steam, shims_dinput, shims_openvr, shims_ovr, shims_ovr_trust, shims_dsound };
    char d[40]; dll_upper(dll, d, sizeof d);
    for (unsigned t = 0; t < sizeof tables / sizeof *tables; t++)
        for (const ShimEnt *e = tables[t]; e->dll; e++)
            if (!strcmp(e->name, name) && !strcmp(e->dll, d)) return e->fn;
    return 0;
}

static uint64_t add_import(const char *dll, const char *name, uint32_t ordinal) {
    static unsigned cap;
    for (unsigned i = 0; i < g_nimports; i++)
        if (!strcmp(g_imports[i].name, name) && !strcasecmp(g_imports[i].dll, dll)) return G_IMPORT + 16ull * i;
    if (g_nimports == cap) { cap = cap ? cap * 2 : 1024; g_imports = realloc(g_imports, cap * sizeof *g_imports); }
    Import *im = &g_imports[g_nimports];
    memset(im, 0, sizeof *im);
    snprintf(im->dll, sizeof im->dll, "%s", dll);
    snprintf(im->name, sizeof im->name, "%s", name);
    im->ordinal = ordinal;
    im->fn = find_shim(dll, name);
    uint64_t a = G_IMPORT + 16ull * g_nimports++;
    if (g_native_game) native_slot(a);
    return a;
}

uint64_t import_stub_for(const char *dll, const char *name) { return add_import(dll, name, 0); }
/* the stub only if a shim handles it, else 0 (GetProcAddress on system DLLs: "not there") */
uint64_t import_stub_if_shim(const char *dll, const char *name) { return find_shim(dll, name) ? add_import(dll, name, 0) : 0; }

/* A callable address for a host function that is not an import: COM methods (vtable slots of
 * the objects handed to the game), callbacks. */
uint64_t stub_new(const char *iface, const char *method, Shim fn) {
    uint64_t a = add_import(iface, method, 0);
    g_imports[(a - G_IMPORT) / 16].fn = fn;
    return a;
}

void imports_bind(void) { imports_bind_image(&g_exe, 0); }

void imports_bind_image(Image *img, Cpu *c) {
    unsigned missing = 0, self = 0, total = 0;
    for (uint64_t d = img->base + img->import_rva; img->import_rva && M4(d + 12); d += 20) {
        const char *dll = GP(img->base + M4(d + 12));
        uint64_t ilt = M4(d) ? M4(d) : M4(d + 16), iat = M4(d + 16);
        char du[40]; dll_upper(dll, du, sizeof du);
        /* the exe links Wwise statically, exports it, and imports it back from itself under its
         * build-time name: those go straight to the translated code */
        int is_self = !strcmp(du, "SHIPPINGPC-WILLOWGAME-PCCONSOLE");
        for (unsigned i = 0;; i++) {
            uint64_t e = M8(img->base + ilt + 8 * (uint64_t)i);
            if (!e) break;
            total++;
            char ordname[24];
            const char *name;
            if (e >> 63) { snprintf(ordname, sizeof ordname, "ordinal_%u", (unsigned)(e & 0xffff)); name = ordname; }
            else name = GP(img->base + (uint32_t)e + 2);
            uint64_t slot = img->base + iat + 8 * (uint64_t)i;
            if (is_self) {
                uint64_t a = export_of_exe(name);
                if (!a) host_fatal("the exe imports %s from itself, but does not export it", name);
                M8(slot) = a; self++;
                continue;
            }
            /* another translated DLL of the game: loaded (and initialised) now, bound to its export */
            const Image *dm = dll_image(dll, c);
            if (dm) {
                uint64_t a = export_of(dm, name);
                if (!a) host_fatal("%s imports %s from %s, which does not export it", img == &g_exe ? "the exe" : "a DLL", name, dll);
                M8(slot) = a; continue;
            }
#if defined(_WIN32) && defined(__x86_64__)
            /* BL2VR_REAL_STEAM=1 (PC reference runs only, with --native and Steam running): the
             * game's own steam_api64.dll instead of the offline stand-in, to compare behaviour */
            if (!strcmp(du, "STEAM_API64") && getenv("BL2VR_REAL_STEAM")) {
                static HMODULE sm;
                if (!sm) {
                    char p[1200]; snprintf(p, sizeof p, "%s/Binaries/Win64/steam_api64.dll", g_game_dir);
                    sm = LoadLibraryA(p);
                    host_log("real Steam: %s -> %p", p, (void *)sm);
                    if (!sm) host_fatal("BL2VR_REAL_STEAM: cannot load %s", p);
                }
                uint64_t a = (uint64_t)(uintptr_t)GetProcAddress(sm, name);
                if (!a) host_fatal("real steam_api64 has no %s", name);
                M8(slot) = a; continue;
            }
#endif
            if (!strcmp(du, "MSVCR100")) {                 /* imported variable, not a function */
                uint64_t dv = crt_data_import(name);
                if (dv) { M8(slot) = dv; continue; }
            }
            uint64_t stub = add_import(dll, name, e >> 63 ? (uint32_t)(e & 0xffff) : 0);
            M8(slot) = stub;
            if (!g_imports[(stub - G_IMPORT) / 16].fn) missing++;
        }
    }
    if (img == &g_exe) host_log("imports: %u, %u from the exe itself, %u without a shim yet", total, self, missing);
    else host_log("  imports: %u, %u without a shim yet", total, missing);
}
