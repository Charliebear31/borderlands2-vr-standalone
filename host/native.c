/* Native DLLs on the PC test host. Guest address == host address, so the game can use real
 * Windows DLLs (DXGI / D3D11 for now) directly: their COM objects, vtables and mapped memory are
 * ordinary host pointers. Only the call needs bridging: a guest call to an address inside a
 * native DLL (not translated code, not an import stub) runs native_thunk, which loads the
 * guest's RCX/RDX/R8/R9 and XMM0-3, copies 16 stack argument slots, calls the function on the
 * host stack and hands RAX/XMM0 back. The Windows x64 convention puts argument i in either the
 * integer or the XMM register of slot i, so loading both serves every signature.
 * The Quest build has no native DLLs: there these calls go to the port's own D3D11 layer. */
#include "shim.h"

#if defined(_WIN32) && defined(__x86_64__)
#include <windows.h>
#include <tlhelp32.h>

typedef struct {
    uint64_t gpr[4];      /* 0x00 */
    uint64_t xmm[4];      /* 0x20 */
    uint64_t fn;          /* 0x40 */
    uint64_t nstack;      /* 0x48 */
    uint64_t rax;         /* 0x50 */
    uint64_t xmm0;        /* 0x58 */
    uint64_t stack[16];   /* 0x60: arguments 5..20 */
    uint64_t newsp;       /* 0xE0: run on this stack (0 = the current one) */
} NativeCall;

__attribute__((naked)) static void native_thunk(NativeCall *b) {
    __asm__ volatile(
        ".intel_syntax noprefix\n"
        "push rbp\n mov rbp, rsp\n push rbx\n push rsi\n push rdi\n"
        "sub rsp, 8\n"                                  /* rsp 16-aligned again after 4 pushes */
        "mov rbx, rcx\n"
        "mov rax, [rbx + 0xE0]\n test rax, rax\n jz 1f\n and rax, -16\n mov rsp, rax\n 1:\n"
        "mov rcx, [rbx + 0x48]\n"
        "lea rax, [rcx * 8 + 32 + 15]\n and rax, -16\n sub rsp, rax\n"
        "lea rsi, [rbx + 0x60]\n lea rdi, [rsp + 32]\n rep movsq\n"
        "mov rcx, [rbx]\n mov rdx, [rbx + 8]\n mov r8, [rbx + 16]\n mov r9, [rbx + 24]\n"
        "movq xmm0, [rbx + 0x20]\n movq xmm1, [rbx + 0x28]\n movq xmm2, [rbx + 0x30]\n movq xmm3, [rbx + 0x38]\n"
        "call qword ptr [rbx + 0x40]\n"
        "mov [rbx + 0x50], rax\n movq [rbx + 0x58], xmm0\n"
        "lea rsp, [rbp - 24]\n pop rdi\n pop rsi\n pop rbx\n pop rbp\n ret\n"
        ".att_syntax prefix\n");
}

static HMODULE self_module;
/* code of a native DLL: an image mapping that is neither this host exe nor the game exe */
static int is_native_code(uint64_t a) {
    MEMORY_BASIC_INFORMATION mi;
    if (!VirtualQuery((void *)(uintptr_t)a, &mi, sizeof mi)) return 0;
    if (mi.Type != MEM_IMAGE) return 0;
    if (!self_module) self_module = GetModuleHandleW(0);
    uint64_t base = (uint64_t)(uintptr_t)mi.AllocationBase;
    return base != (uint64_t)(uintptr_t)self_module && base != G_IMAGE;
}

int native_try_call(Cpu *c, uint64_t target) {
    if (!is_native_code(target)) return 0;
    NativeCall b;
    b.gpr[0] = RCX; b.gpr[1] = RDX; b.gpr[2] = R8_; b.gpr[3] = R9_;
    for (int i = 0; i < 4; i++) b.xmm[i] = M8(GA(c->r) + 0x1200 + 0x40 * (uint64_t)i);
    b.fn = target; b.nstack = 16; b.newsp = 0;
    for (int i = 0; i < 16; i++) b.stack[i] = M8(RSP + 0x28 + 8 * (uint64_t)i);   /* [RSP] = return address */
    native_thunk(&b);
    RAX = b.rax;
    M8(GA(c->r) + 0x1200) = b.xmm0;
    RIP = M8(RSP); RSP += 8;
    return 1;
}

/* ================= --native: the ORIGINAL game code, run natively in the same host =========
 * Reference runs on the PC: the exe and the game DLLs execute as they are (x64 on x64), with
 * every import going to the same shims as the translated build. Same files, same shims, same
 * stand-ins: any difference in behaviour between the two runs is a translation bug.
 * Import stubs become real code: the slot at G_IMPORT + 16*n is `call [G_IMPORT - 8]`, which
 * enters native_import_entry; the slot's own address names the import. The entry copies the
 * argument registers into this thread's Cpu, runs the shim exactly as for translated code
 * (the shim reads RSP/stack, pops the return address into RIP, sets RAX/XMM0), then continues
 * the game at RIP with the shim's RSP and results. */
int g_native_game;
static __thread Cpu *t_cpu;
#define NATIVE_SLOTS (1u << 20)

void native_mode_init(void) {
    uint64_t lo = G_IMPORT - 0x10000;                 /* reservations are 64 KB aligned */
    void *p = VirtualAlloc((void *)(uintptr_t)lo, 0x10000 + 16ull * NATIVE_SLOTS, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if ((uint64_t)(uintptr_t)p != lo) host_fatal("--native: cannot map the import stub area at %llx", (unsigned long long)lo);
    extern void native_import_entry(void);
    M8(G_IMPORT - 8) = (uint64_t)(uintptr_t)native_import_entry;
    g_native_game = 1;
    host_log("--native: running the ORIGINAL game code natively (reference run)");
}
void native_slot(uint64_t a) {                        /* call qword ptr [rip + disp32] -> [G_IMPORT - 8] */
    uint8_t *s = GP(a);
    int32_t disp = (int32_t)((int64_t)(G_IMPORT - 8) - (int64_t)(a + 6));
    s[0] = 0xFF; s[1] = 0x15; memcpy(s + 2, &disp, 4);
    s[6] = 0xCC;
}
/* ---- logging breakpoints (native runs only): BL2VR_BP=addr[,addr...]; BL2VR_BP_MAX=n hits each ----
 * int3 at the address; on a hit log rcx rdx r8 r9 [rsp+20] [rsp+28] and rip's first call target,
 * put the byte back, single-step one instruction, re-arm. */
typedef struct { uint64_t a; uint8_t orig; int hits; } Bp;
static Bp bps[16]; static int nbp, bp_max = 40;
static __thread int bp_step = -1;
static LONG CALLBACK bp_veh(EXCEPTION_POINTERS *ep) {
    CONTEXT *x = ep->ContextRecord; DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code == EXCEPTION_BREAKPOINT) {
        for (int i = 0; i < nbp; i++) if (bps[i].a == x->Rip) {
            Bp *b = &bps[i];
            if (b->hits++ < bp_max) {
                uint64_t *sp = (uint64_t *)(uintptr_t)x->Rsp;
                host_log("BP %llx #%d rcx %llx rdx %llx r8 %llx r9 %llx [sp+20] %llx [sp+28] %llx rax %llx ret %llx",
                         (unsigned long long)b->a, b->hits, (unsigned long long)x->Rcx, (unsigned long long)x->Rdx,
                         (unsigned long long)x->R8, (unsigned long long)x->R9, (unsigned long long)sp[4],
                         (unsigned long long)sp[5], (unsigned long long)x->Rax, (unsigned long long)sp[0]);
                /* BL2VR_BP_DEREF=reg[+hexoff] (any general register): also print 4 qwords there */
                const char *dr = getenv("BL2VR_BP_DEREF");
                if (dr && *dr) {
                    static const char *rn[16] = { "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
                                                  "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15" };
                    uint64_t rv[16] = { x->Rax, x->Rcx, x->Rdx, x->Rbx, x->Rsp, x->Rbp, x->Rsi, x->Rdi,
                                        x->R8, x->R9, x->R10, x->R11, x->R12, x->R13, x->R14, x->R15 };
                    uint64_t p = 0; const char *plus = strchr(dr, '+');
                    size_t nl = plus ? (size_t)(plus - dr) : strlen(dr);
                    for (int k = 0; k < 16; k++) if (strlen(rn[k]) == nl && !strncmp(dr, rn[k], nl)) p = rv[k];
                    if (plus) p += strtoull(plus + 1, 0, 16);
                    /* BL2VR_BP_WATCH=1: hardware write watch (4 bytes, this thread) on that address from now on */
                    if (getenv("BL2VR_BP_WATCH") && !x->Dr0 && p > 0x10000) {
                        x->ContextFlags |= CONTEXT_DEBUG_REGISTERS;
                        x->Dr0 = p; x->Dr7 = 1 | (1u << 16) | (3u << 18);
                        host_log("   watching writes to %llx", (unsigned long long)p);
                    }
                    if (p > 0x10000 && !IsBadReadPtr((void *)(uintptr_t)p, 32)) {
                        uint64_t *q = (uint64_t *)(uintptr_t)p;
                        host_log("   [%s] %llx %llx %llx %llx", dr, (unsigned long long)q[0], (unsigned long long)q[1],
                                 (unsigned long long)q[2], (unsigned long long)q[3]);
                    }
                }
                /* BL2VR_BP_VT=off: also print the virtual function [[rcx]+off] (what a call through rcx's vtable reaches) */
                const char *vt = getenv("BL2VR_BP_VT");
                if (vt && x->Rcx > 0x10000) {
                    uint64_t v = *(uint64_t *)(uintptr_t)x->Rcx;
                    if (v > 0x140000000ull && v < 0x150000000ull)
                        host_log("   vtable %llx, entry +%s = %llx", (unsigned long long)v, vt,
                                 (unsigned long long)*(uint64_t *)(uintptr_t)(v + strtoull(vt, 0, 16)));
                }
            }
            *(uint8_t *)(uintptr_t)b->a = b->orig;
            FlushInstructionCache(GetCurrentProcess(), (void *)(uintptr_t)b->a, 1);
            bp_step = i; x->EFlags |= 0x100;               /* trap flag: one instruction */
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    } else if (code == EXCEPTION_SINGLE_STEP && (x->Dr6 & 0xF)) {
        /* BL2VR_BP_WATCH: a write to the watched address (rip is just past the writing instruction) */
        static int whits;
        if (whits++ < 30) {
            uint64_t *sp = (uint64_t *)(uintptr_t)x->Rsp;
            extern uint64_t vr_frames(void);
            host_log("WATCH frame %llu dr6 %llx thread %lu access at %llx (after it) value %x, stack %llx %llx %llx %llx",
                     (unsigned long long)vr_frames(), (unsigned long long)(x->Dr6 & 0xF), GetCurrentThreadId(),
                     (unsigned long long)x->Rip,
                     *(uint32_t *)(uintptr_t)x->Dr0, (unsigned long long)sp[0], (unsigned long long)sp[1],
                     (unsigned long long)sp[2], (unsigned long long)sp[3]);
        }
        x->Dr6 = 0;
        if (bp_step < 0) return EXCEPTION_CONTINUE_EXECUTION;
        *(uint8_t *)(uintptr_t)bps[bp_step].a = 0xCC;
        FlushInstructionCache(GetCurrentProcess(), (void *)(uintptr_t)bps[bp_step].a, 1);
        bp_step = -1;
        return EXCEPTION_CONTINUE_EXECUTION;
    } else if (code == EXCEPTION_SINGLE_STEP && bp_step >= 0) {
        *(uint8_t *)(uintptr_t)bps[bp_step].a = 0xCC;
        FlushInstructionCache(GetCurrentProcess(), (void *)(uintptr_t)bps[bp_step].a, 1);
        bp_step = -1;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
static void bp_arm(uint64_t base, uint64_t size) {
    const char *s = getenv("BL2VR_BP");
    if (!s || !*s) return;
    if (getenv("BL2VR_BP_MAX")) bp_max = atoi(getenv("BL2VR_BP_MAX"));
    static int veh; if (!veh++) AddVectoredExceptionHandler(1, bp_veh);
    while (*s && nbp < 16) {
        char *e; uint64_t a = strtoull(s, &e, 16);
        if (e == s) break;
        if (a >= base && a < base + size) {
            bps[nbp].a = a; bps[nbp].orig = *(uint8_t *)(uintptr_t)a;
            *(uint8_t *)(uintptr_t)a = 0xCC; nbp++;
            host_log("BP armed at %llx", (unsigned long long)a);
        }
        s = *e ? e + 1 : e;
    }
}
/* ---- BL2VR_FINDF=hex32[,seconds]: after that many seconds (default 60), scan writable memory for
 * the 4-byte value, log each hit with the nearest exe pointer before it (the object's vtable, so
 * hit - that = the field's offset), and put a hardware read/write watch on the first 4 hits in
 * every thread (WATCH lines). Finds the code that reads an ini value. ---- */
static uint64_t ff_base, ff_size;
static DWORD WINAPI findf_thread(void *arg) {
    (void)arg;
    const char *s = getenv("BL2VR_FINDF"); char *e;
    uint32_t v = (uint32_t)strtoul(s, &e, 16);
    int secs = *e == ',' ? atoi(e + 1) : 60;
    Sleep((DWORD)secs * 1000);
    /* BL2VR_FINDB=hex bytes (no spaces): also log every place those bytes are, with 96 bytes before
     * and 160 after (finds script bytecode in memory) */
    const char *fb = getenv("BL2VR_FINDB");
    if (fb && *fb) {
        uint8_t pat[64]; int pn = 0;
        for (const char *q = fb; q[0] && q[1] && pn < 64; q += 2) { char h[3] = { q[0], q[1], 0 }; pat[pn++] = (uint8_t)strtoul(h, 0, 16); }
        MEMORY_BASIC_INFORMATION bi; int found = 0;
        for (uint8_t *a = 0; VirtualQuery(a, &bi, sizeof bi); a = (uint8_t *)bi.BaseAddress + bi.RegionSize) {
            if (bi.State != MEM_COMMIT || !(bi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) || (bi.Protect & PAGE_GUARD)) continue;
            uint8_t *p = bi.BaseAddress, *end = p + bi.RegionSize - pn;
            for (; p < end && found < 20; p++) if (p[0] == pat[0] && !memcmp(p, pat, pn)) {
                found++;
                char hx[800]; int k = 0;
                uint8_t *from = p - 96 >= (uint8_t *)bi.BaseAddress ? p - 96 : (uint8_t *)bi.BaseAddress;
                for (uint8_t *q = from; q < p + 160 && q < (uint8_t *)bi.BaseAddress + bi.RegionSize && k < 790; q++) k += sprintf(hx + k, "%02X", *q);
                host_log("FINDB %llx (dump from %llx): %s", (unsigned long long)(uintptr_t)p, (unsigned long long)(uintptr_t)from, hx);
            }
        }
        host_log("FINDB: %d hits", found);
    }
    uint64_t hits[4]; int nh = 0, total = 0;
    MEMORY_BASIC_INFORMATION mi;
    for (uint8_t *a = 0; VirtualQuery(a, &mi, sizeof mi); a = (uint8_t *)mi.BaseAddress + mi.RegionSize) {
        if (mi.State != MEM_COMMIT || !(mi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) || (mi.Protect & PAGE_GUARD)) continue;
        uint64_t rb = (uint64_t)(uintptr_t)mi.BaseAddress;
        if (rb >= ff_base && rb < ff_base + ff_size) continue;
        uint32_t *p = mi.BaseAddress, *end = (uint32_t *)((uint8_t *)mi.BaseAddress + mi.RegionSize);
        for (; p < end; p++) if (*p == v) {
            uint64_t ha = (uint64_t)(uintptr_t)p, ob = 0;
            for (uint64_t q = (ha & ~7ull); q + 0x3000 > ha && q >= rb; q -= 8) {
                uint64_t w = *(uint64_t *)(uintptr_t)q;
                if (w >= ff_base && w < ff_base + ff_size) { ob = q; break; }
            }
            if (total++ < 40)
                host_log("FINDF hit %llx, object %llx (vtable %llx) offset +%llx", (unsigned long long)ha, (unsigned long long)ob,
                         ob ? (unsigned long long)*(uint64_t *)(uintptr_t)ob : 0ull, ob ? (unsigned long long)(ha - ob) : 0ull);
            if (nh < 4) hits[nh++] = ha;
        }
    }
    host_log("FINDF: %d hits", total);
    HANDLE sn = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0); THREADENTRY32 te = { sizeof te };
    int armed = 0;
    for (BOOL ok = Thread32First(sn, &te); ok; ok = Thread32Next(sn, &te)) {
        if (te.th32OwnerProcessID != GetCurrentProcessId() || te.th32ThreadID == GetCurrentThreadId()) continue;
        HANDLE t = OpenThread(THREAD_ALL_ACCESS, FALSE, te.th32ThreadID); if (!t) continue;
        SuspendThread(t);
        CONTEXT cx; memset(&cx, 0, sizeof cx); cx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        if (GetThreadContext(t, &cx)) {
            DWORD64 *dr[4] = { &cx.Dr0, &cx.Dr1, &cx.Dr2, &cx.Dr3 };
            cx.Dr7 = 0;
            for (int i = 0; i < nh; i++) { *dr[i] = hits[i]; cx.Dr7 |= (1ull << (2 * i)) | (3ull << (16 + 4 * i)) | (3ull << (18 + 4 * i)); }
            if (SetThreadContext(t, &cx)) armed++;
        }
        ResumeThread(t); CloseHandle(t);
    }
    CloseHandle(sn);
    host_log("FINDF: watching %d addresses in %d threads", nh, armed);
    return 0;
}
void native_image_exec(uint64_t base, uint64_t size) {
    if (getenv("BL2VR_FINDF") && !ff_base && size > 0x1000000) {
        ff_base = base; ff_size = size;
        static int veh; if (!veh++) AddVectoredExceptionHandler(1, bp_veh);
        CreateThread(0, 0, findf_thread, 0, 0, 0);
    }
    DWORD old;
    if (!VirtualProtect((void *)(uintptr_t)base, (SIZE_T)size, PAGE_EXECUTE_READWRITE, &old))
        host_fatal("--native: cannot make %llx executable", (unsigned long long)base);
    /* BL2VR_POKE=addr:byte[,addr:byte...] (hex): change code bytes for an experiment */
    for (const char *s = getenv("BL2VR_POKE"); s && *s; ) {
        char *e; uint64_t a = strtoull(s, &e, 16);
        if (*e != ':') break;
        unsigned v = (unsigned)strtoul(e + 1, &e, 16);
        if (a >= base && a < base + size) {
            host_log("POKE %llx: %02x -> %02x", (unsigned long long)a, *(uint8_t *)(uintptr_t)a, v);
            *(uint8_t *)(uintptr_t)a = (uint8_t)v;
        }
        s = *e ? e + 1 : e;
    }
    bp_arm(base, size);
}

void import_dispatch(Cpu *c, uint64_t target);        /* main.c: runs the shim */
/* buf: in [0-3] rcx, rdx, r8, r9, [4-7] xmm0-3; out [0] rax, [1] xmm0, [2] rsp, [3] rip;
 * both ways [8-15] rbx rbp rsi rdi r12-r15, [16-35] xmm6-15 (a C++ throw changes them all) */
static const int nv_off[8] = { 0x18, 0x28, 0x30, 0x38, 0xa0, 0xa8, 0xb0, 0xb8 };
void native_import_c(uint64_t target, uint64_t *buf, uint64_t game_rsp) {
    Cpu *c = t_cpu;
    if (!c) host_fatal("--native: import %llx called on a thread without a Cpu", (unsigned long long)target);
    RCX = buf[0]; RDX = buf[1]; R8_ = buf[2]; R9_ = buf[3];
    for (int i = 0; i < 4; i++) M8(GA(c->r) + 0x1200 + 0x40 * (uint64_t)i) = buf[4 + i];
    for (int i = 0; i < 8; i++) R8(nv_off[i]) = buf[8 + i];
    for (int i = 0; i < 10; i++) memcpy(c->r + 0x1200 + 0x40 * (6 + i), &buf[16 + 2 * i], 16);
    RSP = game_rsp;
    import_dispatch(c, target);
    buf[0] = RAX; buf[1] = M8(GA(c->r) + 0x1200); buf[2] = RSP; buf[3] = RIP;
    /* callee-saved registers come back changed only after a C++ throw resumed at a catch
     * (eh.c marks it with unw_active 2); otherwise c->r may hold a nested callback's values */
    if (c->unw_active == 2) {
        c->unw_active = 0;
        for (int i = 0; i < 8; i++) buf[8 + i] = R8(nv_off[i]);
        for (int i = 0; i < 10; i++) memcpy(&buf[16 + 2 * i], c->r + 0x1200 + 0x40 * (6 + i), 16);
    }
}
__attribute__((naked)) void native_import_entry(void) {
    __asm__ volatile(
        ".intel_syntax noprefix\n"
        "pop r10\n sub r10, 6\n"                       /* the slot = which import */
        "mov r11, rsp\n"                               /* [rsp] = the game's return address */
        "sub rsp, 0x148\n"                             /* 16-aligned: shadow 0x20 + buf 0x120 */
        "mov [rsp + 0x20], rcx\n mov [rsp + 0x28], rdx\n mov [rsp + 0x30], r8\n mov [rsp + 0x38], r9\n"
        "movq [rsp + 0x40], xmm0\n movq [rsp + 0x48], xmm1\n movq [rsp + 0x50], xmm2\n movq [rsp + 0x58], xmm3\n"
        "mov [rsp + 0x60], rbx\n mov [rsp + 0x68], rbp\n mov [rsp + 0x70], rsi\n mov [rsp + 0x78], rdi\n"
        "mov [rsp + 0x80], r12\n mov [rsp + 0x88], r13\n mov [rsp + 0x90], r14\n mov [rsp + 0x98], r15\n"
        "movdqu [rsp + 0xa0], xmm6\n movdqu [rsp + 0xb0], xmm7\n movdqu [rsp + 0xc0], xmm8\n movdqu [rsp + 0xd0], xmm9\n"
        "movdqu [rsp + 0xe0], xmm10\n movdqu [rsp + 0xf0], xmm11\n movdqu [rsp + 0x100], xmm12\n movdqu [rsp + 0x110], xmm13\n"
        "movdqu [rsp + 0x120], xmm14\n movdqu [rsp + 0x130], xmm15\n"
        "mov rcx, r10\n lea rdx, [rsp + 0x20]\n mov r8, r11\n"
        "call native_import_c\n"
        "mov rbx, [rsp + 0x60]\n mov rbp, [rsp + 0x68]\n mov rsi, [rsp + 0x70]\n mov rdi, [rsp + 0x78]\n"
        "mov r12, [rsp + 0x80]\n mov r13, [rsp + 0x88]\n mov r14, [rsp + 0x90]\n mov r15, [rsp + 0x98]\n"
        "movdqu xmm6, [rsp + 0xa0]\n movdqu xmm7, [rsp + 0xb0]\n movdqu xmm8, [rsp + 0xc0]\n movdqu xmm9, [rsp + 0xd0]\n"
        "movdqu xmm10, [rsp + 0xe0]\n movdqu xmm11, [rsp + 0xf0]\n movdqu xmm12, [rsp + 0x100]\n movdqu xmm13, [rsp + 0x110]\n"
        "movdqu xmm14, [rsp + 0x120]\n movdqu xmm15, [rsp + 0x130]\n"
        "mov rax, [rsp + 0x20]\n movq xmm0, [rsp + 0x28]\n mov r11, [rsp + 0x38]\n mov rsp, [rsp + 0x30]\n"
        "jmp r11\n"
        ".att_syntax prefix\n");
}
/* cpu_call in --native mode: the host calls game code (entry, DllMain, thread starts, callbacks) */
void native_cpu_call(Cpu *c, uint64_t fn, int nargs, const uint64_t *args) {
    Cpu *prev = t_cpu; t_cpu = c;
    uint64_t sp0 = RSP, rip0 = RIP;
    NativeCall b; memset(&b, 0, sizeof b);
    for (int i = 0; i < nargs && i < 4; i++) b.gpr[i] = args[i];
    for (int i = 4; i < nargs && i < 20; i++) b.stack[i - 4] = args[i];
    for (int i = 0; i < 4; i++) b.xmm[i] = M8(GA(c->r) + 0x1200 + 0x40 * (uint64_t)i);
    b.fn = fn; b.nstack = nargs > 4 ? (uint64_t)(nargs - 4) : 0;
    /* outermost call on this thread: run on the Cpu's big guest stack (UE3 wants MBs), and
     * tell Windows about it (stack checks in exception dispatch use the TEB's limits) */
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    void *base0 = tib->StackBase, *limit0 = tib->StackLimit;
    if (!prev) {
        b.newsp = sp0 - 0x100;
        uint64_t teb = R8(0x118);                 /* the Cpu's own small TEB knows its stack */
        tib->StackBase = (void *)(uintptr_t)M8(teb + 8);
        tib->StackLimit = (void *)(uintptr_t)M8(teb + 0x10);
    }
    native_thunk(&b);
    tib->StackBase = base0; tib->StackLimit = limit0;
    RAX = b.rax; M8(GA(c->r) + 0x1200) = b.xmm0;
    RSP = sp0; RIP = rip0;
    t_cpu = prev;
}

/* DLLs the PC host loads for real */
static const char *const native_ok[] = { "dxgi.dll", "d3d11.dll", 0 };
uint64_t native_load(const char *base) {
    for (int i = 0; native_ok[i]; i++)
        if (!_stricmp(base, native_ok[i])) {
            HMODULE m = LoadLibraryA(native_ok[i]);
            host_log("LoadLibrary(%s) -> native module %p", base, (void *)m);
            return (uint64_t)(uintptr_t)m;
        }
    return 0;
}
uint64_t native_module(const char *base) {
    for (int i = 0; native_ok[i]; i++)
        if (!_stricmp(base, native_ok[i])) return (uint64_t)(uintptr_t)GetModuleHandleA(native_ok[i]);
    return 0;
}
uint64_t native_proc(uint64_t module, const char *name) {
    if (!is_native_code(module)) return (uint64_t)-1;
    return (uint64_t)(uintptr_t)GetProcAddress((HMODULE)(uintptr_t)module, name);
}
#elif !defined(__aarch64__)          /* arm64 (Quest): native_android.c bridges to DXVK */
int g_native_game;
void native_mode_init(void) { host_fatal("--native needs the Windows x64 PC host"); }
void native_slot(uint64_t a) { (void)a; }
void native_image_exec(uint64_t base, uint64_t size) { (void)base; (void)size; }
void native_cpu_call(Cpu *c, uint64_t fn, int nargs, const uint64_t *args) { (void)c; (void)fn; (void)nargs; (void)args; }
int native_try_call(Cpu *c, uint64_t target) { (void)c; (void)target; return 0; }
uint64_t native_load(const char *base) { (void)base; return 0; }
uint64_t native_module(const char *base) { (void)base; return 0; }
uint64_t native_proc(uint64_t module, const char *name) { (void)module; (void)name; return (uint64_t)-1; }
#endif
