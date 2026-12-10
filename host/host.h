/* Host side of the Borderlands 2 VR port: loads the user's Borderlands2VR.exe at its own base
 * and stands in for Windows. Shared by the PC (Windows x64) and Quest (Android arm64) builds.
 * 64-bit version of fgm/host/host.h. Guest address == host address (see rt/cpu.h), so guest
 * pointers are plain host pointers and shims pass them through unchanged. */
#pragma once
#include "cpu.h"
#include <stdio.h>
#include <stdlib.h>

/* ---- address map ----
 * 0x0000000140000000  game image (the exe's preferred base, sections from the user's file)
 * anything else       ordinary host memory (heap, stacks, VirtualAlloc, shim objects)
 * 0x00007ff000000000  import stubs: one fake address per imported function (never mapped).
 *                     rt.c hands calls in this range to the import hook. */
#define G_IMAGE      0x0000000140000000ULL
#define G_IMPORT     0x00007ff000000000ULL
#define G_STACK_SIZE (8u << 20)               /* main thread; CreateThread asks for its own */

#define GP(a)   ((void *)(uintptr_t)(a))      /* guest address -> host pointer (identity) */
#define GA(p)   ((uint64_t)(uintptr_t)(p))    /* host pointer -> guest address */

/* ---- registers (Ghidra x86-64 offsets) ---- */
#define RAX  R8(0x00)
#define RCX  R8(0x08)
#define RDX  R8(0x10)
#define RBX  R8(0x18)
#define RSP  R8(0x20)
#define RBP  R8(0x28)
#define RSI  R8(0x30)
#define RDI  R8(0x38)
#define R8_  R8(0x80)
#define R9_  R8(0x88)
#define RIP  R8(0x288)
#define XMM(i) R16(0x1200 + 0x40 * (i))
#define XMMF(i) (*(float *)(c->r + 0x1200 + 0x40 * (i)))
#define XMMD(i) (*(double *)(c->r + 0x1200 + 0x40 * (i)))

/* ---- import shims: Windows x64 calling convention ----
 * A shim runs with the guest stack as the caller left it: [rsp] = return address, rsp+8..+0x27
 * = the caller's 32-byte shadow space, rsp+0x28 = fifth argument. Arguments 1-4 are in
 * RCX, RDX, R8, R9 (or XMM0-3 when they are float/double). The shim pops the return address
 * into RIP (what the translated RET would do) and leaves the result in RAX (or XMM0). */
static inline uint64_t shim_arg(Cpu *c, int i) {
    switch (i) { case 0: return RCX; case 1: return RDX; case 2: return R8_; case 3: return R9_; }
    return M8(RSP + 8 + 8 * (uint64_t)i);
}
#define ARG(i)   shim_arg(c, (i))
#define ARGP(i)  ((void *)(uintptr_t)shim_arg(c, (i)))
#define ARGF(i)  XMMF(i)                       /* float argument i (i < 4) */
#define ARGD(i)  XMMD(i)                       /* double argument i (i < 4) */
#define RET(v)   do { uint64_t v_ = (uint64_t)(v); RIP = M8(RSP); RSP += 8; RAX = v_; return; } while (0)
#define RET_VOID() do { RIP = M8(RSP); RSP += 8; return; } while (0)
#define RET_F(v)   do { float f_ = (float)(v); XMM(0) = u128_lo(0); XMMF(0) = f_; RIP = M8(RSP); RSP += 8; return; } while (0)
#define RET_D(v)   do { double d_ = (double)(v); XMM(0) = u128_lo(0); XMMD(0) = d_; RIP = M8(RSP); RSP += 8; return; } while (0)
/* varargs (printf family): the callee may read every argument from memory, so the register
 * arguments are stored in the caller's shadow space; returns the address of argument `first` */
static inline uint64_t shim_va(Cpu *c, int first) {
    M8(RSP + 8) = RCX; M8(RSP + 16) = RDX; M8(RSP + 24) = R8_; M8(RSP + 32) = R9_;
    return RSP + 8 + 8 * (uint64_t)first;
}

typedef void (*Shim)(Cpu *c);
typedef struct { const char *dll, *name; Shim fn; } ShimEnt;
#define SHIM(dll, name) static void shim_##dll##_##name(Cpu *c)
#define ENT(dll, name)  { #dll, #name, shim_##dll##_##name }

/* each shim file exports a table ending in {0,0,0} */
extern const ShimEnt shims_crt[], shims_kernel[], shims_user[], shims_misc[], shims_ext[], shims_steam[], shims_dinput[], shims_openvr[], shims_ovr[], shims_ovr_trust[], shims_dsound[];

/* loader.c */
typedef struct { char dll[40]; char name[96]; uint32_t ordinal; Shim fn; uint64_t calls; } Import;
extern Import *g_imports;
extern unsigned g_nimports;
typedef struct { uint64_t base, size, entry; uint32_t export_rva, export_size, import_rva, import_size,
                 rsrc_rva, rsrc_size, pdata_rva, pdata_size; } Image;
int load_image(const char *path, Image *img);
int load_image_at(const char *path, Image *img, uint64_t force_base);   /* 0 = preferred base */
void imports_bind(void);                      /* fills the exe's import table with stub addresses */
void imports_bind_image(Image *img, Cpu *c);  /* the same for a loaded DLL (c runs DLLs it pulls in) */
uint64_t export_of(const Image *img, const char *name);
/* dlls.c: the game's own DLLs, translated (PhysX, APEX) */
const Image *dll_image(const char *name, Cpu *c);   /* loads + initialises on first use; 0 if not one of them */
uint64_t dll_handle(const char *name, Cpu *c);       /* its base (HMODULE), or 0 */
const Image *image_at(uint64_t addr);                /* exe or translated DLL holding addr, or 0 */
/* eh.c: MSVC x64 C++ exceptions (throw -> unwind guest frames -> catch funclet -> resume) */
void eh_throw(Cpu *c, uint64_t obj, uint64_t throw_info);
const Image *dll_by_base(uint64_t base);
uint64_t dll_loaded(const char *name);        /* its base if already loaded, else 0 */
void dlls_register(void);                     /* adds every DLL's function table (before the game runs) */
void dlls_init_pending(Cpu *c);               /* DllMain of DLLs the exe imports, once a Cpu exists */
uint64_t import_stub_for(const char *dll, const char *name);   /* stub address by name (GetProcAddress) */
uint64_t import_stub_if_shim(const char *dll, const char *name);   /* same, 0 if no shim handles it */
uint64_t stub_new(const char *iface, const char *method, Shim fn);   /* guest-callable address for a host function */
uint64_t export_of_exe(const char *name);     /* the exe's own exports (it imports Wwise from itself) */
extern Image g_exe;
extern char g_game_dir[1024];                 /* the game's root folder (Binaries, Engine, WillowGame, DLC) */
uint64_t crt_data_import(const char *name);   /* address of an imported CRT variable, or 0 */

/* native.c: real DLLs on the PC host (none on Quest) */
int native_try_call(Cpu *c, uint64_t target);  /* 1 = target was native code and has been called */
uint64_t native_load(const char *base);        /* real module handle, or 0 if not a native DLL */
uint64_t native_module(const char *base);      /* handle of a loaded native DLL, or 0 */
uint64_t native_proc(uint64_t module, const char *name);   /* (uint64_t)-1 if module is not native */
/* --native reference runs: the original game code executes natively with the same shims */
extern int g_native_game;
void native_mode_init(void);
void native_slot(uint64_t stub_addr);         /* makes an import stub address callable by native code */
void native_image_exec(uint64_t base, uint64_t size);
void native_cpu_call(Cpu *c, uint64_t fn, int nargs, const uint64_t *args);

/* shims_openvr.c: the headset the game sees (fixed on the PC; xr_quest.c fills it on the Quest) */
typedef struct {
    uint32_t width, height;           /* recommended render size per eye */
    float tan_l, tan_r, tan_u, tan_d; /* eye FOV tangents (all positive) */
    float ipd, hz;
    float pose[3][12];                /* 0 head, 1 left hand, 2 right hand: 3x4 row-major, standing space */
    int connected[3];
    uint64_t buttons[3], touched[3];
    float axis[3][5][2];
    uint64_t eye_tex[2];              /* last submitted ID3D11Texture2D per eye */
    float eye_bounds[2][4];           /* uMin vMin uMax vMax */
    uint64_t frames;
} VrState;
extern VrState g_vr;
/* xr_quest.c (Quest only; the PC build has no-op versions): 1 = OpenXR paced the frame / took it */
int xr_frame_begin(void);                     /* IVRCompositor::WaitGetPoses */
int xr_submit(int eye, uint64_t tex, const float bounds[4]);   /* IVRCompositor::Submit */
void vr_set_controller(int dev, uint64_t buttons, uint64_t touched, const float axis[5][2]);   /* dev 1 left, 2 right */
/* shims_ovr.c: the same headset as an Oculus runtime (LibOVR 1.10), so the game runs its own
 * Oculus Rift + Touch code (Touch prompts, Touch input) instead of its SteamVR/Vive code.
 * xr_quest.c fills g_touch with the raw controller state in LibOVR terms. */
typedef struct {
    uint32_t buttons, touches;        /* ovrButton_* / ovrTouch_* bits */
    float trigger[2], grip[2], stick[2][2];   /* [0] left, [1] right */
    float pose[2][7];                 /* grip pose: quat x y z w, pos x y z (standing space) */
    int pose_ok[2], connected[2];
} TouchState;
extern TouchState g_touch;
int ovr_runtime_on(void);
extern volatile int g_vr_recenter;                     /* 1: the game sees an Oculus runtime (BL2VR_OVR) */
void xr_set_layer_fov(int eye, const float tan_lrud[4]);   /* FOV the next submitted eye was rendered with */
void xr_set_layer_pose(int eye, const float q[4], const float p[3]);   /* pose it was rendered with (standing space) */
void xr_haptic(int hand, float amplitude, float frequency);  /* 0 stops */
/* LibOVR quad layers (loading screens): set before the frame's eyes are submitted; pose is
 * quat x y z w + pos x y z in standing space, or relative to the head when head_locked */
void xr_quad(int i, uint64_t tex, const float bounds[4], const float pose[7], const float size[2], int head_locked);
void xr_quad_count(int n);
int xr_end_quads_only(void);                  /* ends an open frame that has no eye layer: quads only */

/* threads.c */
Cpu *cpu_new(uint64_t stack_size);            /* a Cpu with its own guest stack */
void cpu_call(Cpu *c, uint64_t fn, int nargs, const uint64_t *args);   /* Windows x64 call */
uint64_t guest_call(Cpu *c, uint64_t fn, int nargs, ...);             /* returns RAX */
extern Cpu *g_cpus[256];
extern volatile int g_ncpus;

/* util.c */
void host_fatal(const char *fmt, ...);
void host_log(const char *fmt, ...);
void host_check_write(const char *hp);        /* stops the PC build before it writes into the game folder */
void host_write_path(char *hp, size_t cap);   /* redirects a write in the game folder to <user>/Game/..., then checks */
const char *host_game_rel(const char *hp);    /* the path below the game folder, or 0 */
