/* MSVC x64 C++ exceptions for the translated game (and the --native reference run).
 *
 * The game's code was built with MSVC 2010: every function with try/catch or with objects to
 * destroy has .pdata unwind info whose language handler is __CxxFrameHandler3 and whose
 * handler data is a FuncInfo (state machine: ip -> state, unwind map, try blocks). Guest
 * frames live on the guest stack exactly as on Windows, so this does what Windows +
 * MSVCR100 do, on the guest stack:
 *   1. walk the frames from the throw (virtual unwind with the images' own unwind codes),
 *      find the first try block whose catch accepts the thrown type;
 *   2. walk again, running the unwind funclets (destructors) of every frame on the way and
 *      of the catching frame down to the try's state;
 *   3. copy the thrown object into the catch's variable, call the catch funclet (it returns
 *      where to go on), restore the catching frame's registers;
 *   4. let the host C stack catch up: every generated function returns at its next call site
 *      (RETCHK sees an unexpected return address, rt_retmiss) until the catching frame's
 *      call site, which jumps to the continuation. In --native mode the import entry just
 *      loads the registers and jumps there.
 * Not done: exceptions that cross a host callback (cpu_call from a shim), rethrow (throw;)
 * from inside a catch, exception specifications, SEH (__try/__except) frames. */
#include "shim.h"
#include <string.h>

typedef struct { uint64_t gpr[16]; u128 xmm[16]; uint64_t rip; } Ctx;   /* gpr in unwind-code order */

static uint64_t *cpu_gpr(Cpu *c, int n) {   /* RAX RCX RDX RBX RSP RBP RSI RDI R8..R15 */
    return (uint64_t *)(c->r + (n < 8 ? 8 * n : 0x80 + 8 * (n - 8)));
}
static void ctx_from_cpu(Ctx *x, Cpu *c) {
    for (int i = 0; i < 16; i++) { x->gpr[i] = *cpu_gpr(c, i); memcpy(&x->xmm[i], c->r + 0x1200 + 0x40 * i, 16); }
}
static void ctx_to_cpu(const Ctx *x, Cpu *c) {
    static const int nonvol[] = { 3, 4, 5, 6, 7, 12, 13, 14, 15 };
    for (unsigned i = 0; i < sizeof nonvol / sizeof *nonvol; i++) *cpu_gpr(c, nonvol[i]) = x->gpr[nonvol[i]];
    for (int i = 6; i < 16; i++) memcpy(c->r + 0x1200 + 0x40 * i, &x->xmm[i], 16);
}

/* RUNTIME_FUNCTION of an address: binary search of the image's .pdata */
static uint64_t pdata_find(const Image *im, uint64_t a) {
    if (!im->pdata_rva) return 0;
    uint32_t rva = (uint32_t)(a - im->base), lo = 0, hi = im->pdata_size / 12;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        uint64_t e = im->base + im->pdata_rva + 12ull * mid;
        if (rva < M4(e)) hi = mid;
        else if (rva >= M4(e + 4)) lo = mid + 1;
        else return e;
    }
    return 0;
}

typedef struct { uint64_t handler, hdata, frame; int has_frame; } Frame;

/* Unwinds one frame of x (x->rip inside function rf of image im), like RtlVirtualUnwind for
 * a call site (never inside a prologue's middle or an epilogue at a call). Fills f with the
 * frame's language handler (EHANDLER|UHANDLER), its data and its establisher frame. */
static void unwind_frame(const Image *im, uint64_t rf, Ctx *x, Frame *f) {
    uint64_t base = im->base;
    uint64_t rsp = x->gpr[4], frame = rsp;
    uint64_t fn = rf;
    uint32_t off = (uint32_t)(x->rip - base - M4(rf));
    int first = 1;
    f->handler = f->hdata = 0;
    for (;;) {
        uint64_t ui = base + M4(fn + 8);
        uint8_t vf = M1(ui), prolog = M1(ui + 1), count = M1(ui + 2), fr = M1(ui + 3);
        uint8_t flags = vf >> 3;
        uint32_t poff = first ? off : 0xffffffffu;
        if (!first) poff = 0xffffffffu;
        if (first && off >= prolog) poff = 0xffffffffu;   /* past the prologue: every code applies */
        if (fr & 15) frame = x->gpr[fr & 15] - 16ull * (fr >> 4);
        for (uint32_t i = 0; i < count;) {
            uint64_t uc = ui + 4 + 2ull * i;
            uint8_t coff = M1(uc), op = M1(uc + 1) & 15, info = M1(uc + 1) >> 4;
            uint32_t size = 1;
            if (op == 1) size = info ? 3 : 2;
            else if (op == 4 || op == 8 || op == 6) size = 2;
            else if (op == 5 || op == 9) size = 3;
            if (poff == 0xffffffffu || coff <= poff) {
                switch (op) {
                case 0: x->gpr[info] = M8(x->gpr[4]); x->gpr[4] += 8; break;                      /* PUSH_NONVOL */
                case 1: x->gpr[4] += info ? M4(uc + 2) : 8ull * M2(uc + 2); break;                /* ALLOC_LARGE */
                case 2: x->gpr[4] += 8ull * info + 8; break;                                      /* ALLOC_SMALL */
                case 3: x->gpr[4] = frame; break;                                                 /* SET_FPREG */
                case 4: x->gpr[info] = M8(frame + 8ull * M2(uc + 2)); break;                      /* SAVE_NONVOL */
                case 5: x->gpr[info] = M8(frame + M4(uc + 2)); break;                             /* SAVE_NONVOL_FAR */
                case 8: memcpy(&x->xmm[info], GP(frame + 16ull * M2(uc + 2)), 16); break;         /* SAVE_XMM128 */
                case 9: memcpy(&x->xmm[info], GP(frame + M4(uc + 2)), 16); break;                 /* SAVE_XMM128_FAR */
                case 10: host_fatal("eh: PUSH_MACHFRAME in a game frame (%llx)", (unsigned long long)x->rip);
                default: break;                                                                   /* 6: epilog (v2) */
                }
            }
            i += size;
        }
        uint64_t tail = ui + 4 + 2ull * ((count + 1) & ~1u);
        if (first) {
            f->has_frame = (fr & 15) != 0;
            f->frame = (fr & 15) ? frame : rsp;
            if (flags & 3) { f->handler = base + M4(tail); f->hdata = tail + 4; }
        }
        if (!(flags & 4)) break;                         /* CHAININFO: the primary entry follows */
        fn = tail; first = 0;
    }
    x->rip = M8(x->gpr[4]); x->gpr[4] += 8;
}

/* FuncInfo (x64, all offsets image-relative) */
typedef struct { uint32_t magic; int32_t maxState; uint32_t unwindMap, nTry, tryMap, nIp, ipMap; } FuncInfo;
static int read_funcinfo(uint64_t base, uint64_t fi, FuncInfo *f) {
    const Image *im = image_at(base);
    if (!im || fi < base + 0x1000 || fi + 28 > base + im->size) return 0;
    f->magic = M4(fi); f->maxState = (int32_t)M4(fi + 4); f->unwindMap = M4(fi + 8); f->nTry = M4(fi + 12);
    f->tryMap = M4(fi + 16); f->nIp = M4(fi + 20); f->ipMap = M4(fi + 24);
    uint32_t m = f->magic & 0x1fffffff;
    return m >= 0x19930520 && m <= 0x19930522;
}
/* a C++ EH frame: __CxxFrameHandler3 (imported) or the static CRT's __GSHandlerCheck_EH (stack
 * cookie check + the same FuncInfo as first handler-data word). Recognised by the FuncInfo
 * magic; __C_specific_handler's scope table (count first) never carries it. */
static int cxx_frame(const Image *im, const Frame *f, FuncInfo *fi) {
    if (!f->handler) return 0;
    return read_funcinfo(im->base, im->base + M4(f->hdata), fi);
}
static int state_of(uint64_t base, const FuncInfo *f, uint64_t ip) {
    int st = -1;
    for (uint32_t i = 0; i < f->nIp; i++) {
        uint64_t e = base + f->ipMap + 8ull * i;
        if (base + M4(e) > ip) break;
        st = (int32_t)M4(e + 4);
    }
    return st;
}
static void run_unwind(Cpu *c, uint64_t base, const FuncInfo *f, int from, int to, uint64_t frame) {
    int st = from;
    while (st > to && st >= 0 && st < f->maxState) {
        uint64_t e = base + f->unwindMap + 8ull * (uint32_t)st;
        uint32_t act = M4(e + 4);
        st = (int32_t)M4(e);
        if (act) guest_call(c, base + act, 2, (uint64_t)0, frame);
    }
}

/* thrown type names: CatchableTypeArray of the ThrowInfo */
static const char *td_name(uint64_t td) { return (const char *)GP(td + 16); }

typedef struct {
    uint64_t obj, ti, tibase;
    /* the match */
    uint64_t handler, catchtype;     /* HandlerType entry, CatchableType used (0 for catch(...)) */
} Throw;

static int match_handler(const Throw *t, uint64_t hbase, uint64_t ht, uint64_t *ct_out) {
    uint32_t adj = M4(ht), ptype = M4(ht + 4);
    (void)adj;
    if (!ptype || !M1(hbase + ptype + 16)) { *ct_out = 0; return 1; }                 /* catch (...) */
    const char *want = td_name(hbase + ptype);
    uint64_t cta = t->tibase + M4(t->ti + 12);
    uint32_t n = M4(cta);
    for (uint32_t i = 0; i < n; i++) {
        uint64_t ct = t->tibase + M4(cta + 4 + 4ull * i);
        if (!strcmp(td_name(t->tibase + M4(ct + 4)), want)) { *ct_out = ct; return 1; }
    }
    return 0;
}

static void describe(const Throw *t, char *out, size_t cap) {
    out[0] = 0;
    if (!t->ti) return;
    uint64_t cta = t->tibase + M4(t->ti + 12);
    uint32_t n = M4(cta);
    for (uint32_t i = 0; i < n && i < 6; i++) {
        uint64_t ct = t->tibase + M4(cta + 4 + 4ull * i);
        size_t l = strlen(out);
        snprintf(out + l, cap - l, "%s%s", l ? " < " : "", td_name(t->tibase + M4(ct + 4)));
    }
}

void eh_throw(Cpu *c, uint64_t obj, uint64_t ti) {
    Throw t = { obj, ti, 0, 0, 0 };
    char types[512];
    if (!ti) host_fatal("eh: rethrow (throw;) is not supported yet");
    const Image *tim = image_at(ti);
    t.tibase = tim ? tim->base : G_IMAGE;
    describe(&t, types, sizeof types);
    int verbose = getenv("BL2VR_LOG_EH") != 0;
    int is_msg = !strncmp(types, ".PEA_W", 6) && obj && M8(obj);
    char msg[1024] = "";
    if (is_msg) gw_to_utf8(GP(M8(obj)), msg, sizeof msg);

    /* the thrower's frame: the shim runs with [RSP] = return address into it */
    Ctx start; ctx_from_cpu(&start, c);
    start.rip = M8(RSP); start.gpr[4] = RSP + 8;

    /* pass 1: find the catch */
    Ctx x = start;
    int depth = 0, found = 0;
    uint64_t tgt_ht = 0, tgt_ct = 0, tgt_base = 0, tgt_frame = 0, tgt_ret = 0;
    FuncInfo tgt_fi; int tgt_try_low = 0, tgt_state = 0;
    for (; depth < 4096; depth++) {
        uint64_t pc = x.rip;
        const Image *im = image_at(pc);
        if (!im) break;                                  /* left the game's code (host callback, thread start) */
        uint64_t rf = pdata_find(im, pc);
        if (!rf) rf = pdata_find(im, pc - 1);
        if (!rf) { x.rip = M8(x.gpr[4]); x.gpr[4] += 8; continue; }   /* leaf function: [rsp] = return */
        Frame f; uint64_t ret_here = pc;
        unwind_frame(im, rf, &x, &f);
        FuncInfo fi;
        if (!cxx_frame(im, &f, &fi)) continue;
        int st = state_of(im->base, &fi, pc);
        for (uint32_t k = 0; k < fi.nTry && !found; k++) {
            uint64_t tb = im->base + fi.tryMap + 20ull * k;
            int lo = (int32_t)M4(tb), hi = (int32_t)M4(tb + 4);
            if (st < lo || st > hi) continue;
            uint32_t nc = M4(tb + 12), ha = M4(tb + 16);
            for (uint32_t h = 0; h < nc; h++) {
                uint64_t ht = im->base + ha + 20ull * h, ct;
                if (!match_handler(&t, im->base, ht, &ct)) continue;
                found = 1; tgt_ht = ht; tgt_ct = ct; tgt_base = im->base; tgt_frame = f.frame;
                tgt_ret = ret_here; tgt_fi = fi; tgt_try_low = lo; tgt_state = st;
                break;
            }
        }
        if (found) break;
    }
    if (!found) {
        /* show the walk: where each frame was and what handler it has */
        Ctx w = start;
        for (int d = 0; d < 64; d++) {
            const Image *im = image_at(w.rip);
            if (!im) { host_log("eh walk %d: %llx outside the game images (rsp %llx)", d, (unsigned long long)w.rip, (unsigned long long)w.gpr[4]); break; }
            uint64_t rf = pdata_find(im, w.rip); if (!rf) rf = pdata_find(im, w.rip - 1);
            uint64_t pc = w.rip;
            if (!rf) { host_log("eh walk %d: %llx leaf", d, (unsigned long long)pc); w.rip = M8(w.gpr[4]); w.gpr[4] += 8; continue; }
            Frame f; unwind_frame(im, rf, &w, &f);
            FuncInfo fi; int cxx = cxx_frame(im, &f, &fi);
            host_log("eh walk %d: %llx fn %llx handler %llx%s state %d tries %u", d, (unsigned long long)pc,
                     (unsigned long long)(im->base + M4(rf)), (unsigned long long)f.handler, cxx ? " (C++)" : "",
                     cxx ? state_of(im->base, &fi, pc) : -9, cxx ? fi.nTry : 0);
        }
        if (is_msg) host_fatal("game error (appErrorf, from before %016llx, no catch): %s", (unsigned long long)start.rip, msg);
        host_fatal("C++ throw of %s (object %016llx, from before %016llx): no catch found", types[0] ? types : "?",
                   (unsigned long long)obj, (unsigned long long)start.rip);
    }
    if (verbose || is_msg)
        host_log("eh: %s thrown before %llx caught by frame %llx (depth %d)%s%s", types, (unsigned long long)start.rip,
                 (unsigned long long)tgt_ret, depth, is_msg ? ": " : "", msg);

    /* pass 2: destructors of the frames in between, then the catching frame's down to the try */
    x = start;
    for (;;) {
        uint64_t pc = x.rip;
        const Image *im = image_at(pc);
        uint64_t rf = pdata_find(im, pc);
        if (!rf) rf = pdata_find(im, pc - 1);
        if (!rf) { x.rip = M8(x.gpr[4]); x.gpr[4] += 8; continue; }
        Frame f;
        unwind_frame(im, rf, &x, &f);
        if (pc == tgt_ret && f.frame == tgt_frame) {
            run_unwind(c, tgt_base, &tgt_fi, tgt_state, tgt_try_low, tgt_frame);
            break;
        }
        FuncInfo fi;
        if (cxx_frame(im, &f, &fi))
            run_unwind(c, im->base, &fi, state_of(im->base, &fi, pc), -1, f.frame);
    }
    /* x is now the catching frame's caller; the catching frame's own registers are the ones
     * the unwind of its callee produced: redo the walk up to (not through) it */
    Ctx y = start;
    for (;;) {
        uint64_t pc = y.rip;
        if (pc == tgt_ret) {
            /* y.gpr[4] is the catching frame's RSP at its call site; check it is that frame */
            const Image *im = image_at(pc);
            uint64_t rf = pdata_find(im, pc); if (!rf) rf = pdata_find(im, pc - 1);
            Ctx z = y; Frame f; unwind_frame(im, rf, &z, &f);
            if (f.frame == tgt_frame) break;
        }
        const Image *im = image_at(pc);
        uint64_t rf = pdata_find(im, pc);
        if (!rf) rf = pdata_find(im, pc - 1);
        if (!rf) { y.rip = M8(y.gpr[4]); y.gpr[4] += 8; continue; }
        Frame f; unwind_frame(im, rf, &y, &f);
    }

    /* the catch variable */
    uint32_t adj = M4(tgt_ht);
    int32_t disp = (int32_t)M4(tgt_ht + 8);
    if (tgt_ct && disp) {
        uint64_t dst = tgt_frame + (int64_t)disp;
        uint32_t props = M4(tgt_ct);
        int32_t mdisp = (int32_t)M4(tgt_ct + 8);
        uint32_t size = M4(tgt_ct + 20), copy = M4(tgt_ct + 24);
        uint64_t src = obj + (int64_t)mdisp;
        if (adj & 8) M8(dst) = src;                                     /* catch by reference */
        else if (props & 1) memcpy(GP(dst), GP(obj), size ? size : 8);  /* simple type (pointer, int) */
        else if (copy) guest_call(c, t.tibase + copy, 2, dst, src);
        else memcpy(GP(dst), GP(src), size);
    }
    /* the catch funclet: rdx = establisher frame, returns the continuation */
    uint64_t k = guest_call(c, tgt_base + M4(tgt_ht + 12), 2, (uint64_t)0, tgt_frame);
    /* the thrown object dies with the catch (by-value catches got a copy) */
    uint32_t dtor = M4(ti + 4);
    if (dtor && !(tgt_ct && (M4(tgt_ct) & 1))) guest_call(c, t.tibase + dtor, 1, obj);
    if (verbose) host_log("eh: catch returned to %llx, frame rsp %llx", (unsigned long long)k, (unsigned long long)y.gpr[4]);

    ctx_to_cpu(&y, c);
    RSP = y.gpr[4];
    c->unw_ret = tgt_ret; c->unw_k = k;
    if (g_native_game) { RIP = k; c->unw_active = 2; return; }   /* native.c loads the registers */
    c->unw_active = 1;
    RIP = 0;                                                            /* no call site expects this */
}
