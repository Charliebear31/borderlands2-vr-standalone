/* The game's own x64 DLLs (PhysX 2.8, APEX), translated like the exe by tools\dlls.ps1. Each was
 * rebased in Ghidra to its slot in dll-bases.txt (they all prefer 0x180000000); here it is
 * mapped at that slot from the user's file, relocated, its imports bound, and its DllMain run
 * (translated) when the game first loads it, by LoadLibrary or as an import of another module. */
#include "shim.h"
#include <strings.h>

#define DLLS(X) \
    X(PhysXLoader64, 0x1a0000000ull) X(PhysXCore64, 0x1a1000000ull) X(PhysXCooking64, 0x1a2000000ull) \
    X(PhysXExtensions64, 0x1a3000000ull) X(NxCharacter64, 0x1a4000000ull) X(ApexFramework_x64, 0x1a5000000ull) \
    X(APEX_Clothing_x64, 0x1a6000000ull) X(APEX_Clothing_Legacy_x64, 0x1a7000000ull) \
    X(APEX_Destructible_x64, 0x1a8000000ull) X(APEX_Destructible_Legacy_x64, 0x1a9000000ull) \
    X(bink2w64, 0x1aa000000ull)

#define DECL(n, b) extern const FnEnt gt_##n[]; extern const unsigned gt_##n##_count;
DLLS(DECL)
void rt_add_table(const FnEnt *t, unsigned n);

typedef struct { const char *name; uint64_t base; const FnEnt *table; const unsigned *count;
                 int state; Image img; } Dll;   /* state: 0 not loaded, 1 mapped, 2 initialised */
#define DLL_ENT(n, b) { #n, b, gt_##n, &gt_##n##_count, 0, { 0 } },
static Dll dlls[] = { DLLS(DLL_ENT) };
#define NDLL (sizeof dlls / sizeof *dlls)
static pthread_mutex_t mx;
static pthread_once_t mx_once = PTHREAD_ONCE_INIT;
static void mx_init(void) {
    pthread_mutexattr_t a; pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&mx, &a);
}

void dlls_register(void) {
    for (unsigned i = 0; i < NDLL; i++) rt_add_table(dlls[i].table, *dlls[i].count);
}

static Dll *find(const char *path) {
    const char *b = path; for (const char *p = path; *p; p++) if (*p == '\\' || *p == '/') b = p + 1;
    size_t n = strlen(b);
    if (n > 4 && !strcasecmp(b + n - 4, ".dll")) n -= 4;
    /* BL2VR_NO_DLL=name,...: use the host stand-in instead of the translated DLL (debugging) */
    const char *no = getenv("BL2VR_NO_DLL");
    for (unsigned i = 0; i < NDLL; i++)
        if (strlen(dlls[i].name) == n && !strncasecmp(dlls[i].name, b, n))
            return no && strstr(no, dlls[i].name) ? 0 : &dlls[i];
    return 0;
}

/* modules whose DllMain waits for a Cpu (imported by the exe, bound before any Cpu exists) */
static Dll *pending[NDLL]; static unsigned npending;
static void run_dllmain(Dll *d, Cpu *c) {
    if (d->img.entry) {
        host_log("DllMain(%s)", d->name);
        uint64_t r = guest_call(c, d->img.entry, 3, d->base, (uint64_t)1, (uint64_t)0);   /* DLL_PROCESS_ATTACH */
        if (!(uint32_t)r) host_log("DllMain(%s) returned FALSE", d->name);
    }
    d->state = 2;
}
void dlls_init_pending(Cpu *c) {
    for (unsigned i = 0; i < npending; i++) if (pending[i]->state == 1) run_dllmain(pending[i], c);
    npending = 0;
}

const Image *dll_image(const char *name, Cpu *c) {
    Dll *d = find(name);
    if (!d) return 0;
    pthread_once(&mx_once, mx_init);
    pthread_mutex_lock(&mx);
    if (!d->state) {
        char path[1200]; snprintf(path, sizeof path, "%s/Binaries/Win64/%s.dll", g_game_dir, d->name);
        if (!load_image_at(path, &d->img, d->base)) host_fatal("cannot load %s", path);
        host_log("loaded %s at %llx (translated, %u functions)", d->name, (unsigned long long)d->base, *d->count);
        d->state = 1;                                   /* before binding: import cycles */
        imports_bind_image(&d->img, c);
        if (c) run_dllmain(d, c);
        else pending[npending++] = d;
    }
    pthread_mutex_unlock(&mx);
    return &d->img;
}

uint64_t dll_loaded(const char *name) { Dll *d = find(name); return d && d->state ? d->base : 0; }
uint64_t dll_handle(const char *name, Cpu *c) { const Image *i = dll_image(name, c); return i ? i->base : 0; }

const Image *dll_by_base(uint64_t base) {
    for (unsigned i = 0; i < NDLL; i++) if (dlls[i].state && dlls[i].base == base) return &dlls[i].img;
    return 0;
}

/* the game image (exe or translated DLL) holding a code address, 0 if none */
const Image *image_at(uint64_t a) {
    if (a >= g_exe.base && a < g_exe.base + g_exe.size) return &g_exe;
    for (unsigned i = 0; i < NDLL; i++)
        if (dlls[i].state && a >= dlls[i].base && a < dlls[i].base + dlls[i].img.size) return &dlls[i].img;
    return 0;
}
