/* XAudio2 2.7 (CLSID_XAudio2 {5A508685-...}) for the game's sound engine (Wwise, statically in
 * the exe). Without it Wwise finds no output (DirectSound is refused too) and the game is silent.
 *
 * What is here: IXAudio2 (2.7 vtable, with IUnknown), source / submix / mastering voices
 * (IXAudio2Voice vtables, no IUnknown), buffer queues with PlayBegin/Length and loops, PCM 8/16/
 * 24/32 and float input, a linear resampler, volumes and output matrices, the voice and engine
 * callbacks. Every voice is mixed straight into one stereo 48 kHz output (submix voices only pass
 * their volume on); no effects, no filters.
 *
 * Threads: a mixer thread runs one processing pass per 10 ms (paced by how full the output ring
 * is), calling the game's callbacks on its own guest Cpu with no lock held. Output: AAudio on
 * Android; elsewhere the samples are dropped (the PC test host is silent, as before). */
#include "shim.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#if defined(__ANDROID__)
#include <aaudio/AAudio.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

#define OUT_RATE 48000
#define OUT_CH 2
#define PASS_FRAMES 480                          /* 10 ms */
#define VT_SLOTS 32

static uint32_t f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float u2f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
#define XLOG(...) do { static int n_; if (n_++ < 6) host_log("xaudio2 call: " __VA_ARGS__); } while (0)
#define ONCE(...) do { static int said_; if (!said_++) host_log(__VA_ARGS__); } while (0)

/* ---- output ring (stereo float) ---- */
#define RING (OUT_RATE / 2 * OUT_CH)              /* 0.5 s */
static float ring[RING];
static volatile uint32_t ring_w, ring_r;          /* sample counters (mod RING by index) */
static uint32_t ring_fill(void) { return ring_w - ring_r; }
/* set by xr_quest.c while the XR session is stopped (the player left to the home menu or took the
 * headset off): the game goes on running behind it and was still heard */
volatile int g_audio_muted;
/* set by xr_quest.c when the session is focused: a stream opened while the app was hidden (headset
 * asleep) is muted by the system (dumpsys audio: mutedState:appOps) and stays muted, so open anew */
volatile int g_audio_reopen;
#if defined(__ANDROID__)
static AAudioStream *astream;
static volatile uint64_t a_calls, a_frames, a_short;
static aaudio_data_callback_result_t a_cb(AAudioStream *s, void *u, void *data, int32_t frames) {
    (void)s; (void)u;
    a_calls++; a_frames += (uint64_t)frames; if (ring_fill() < (uint32_t)frames * OUT_CH) a_short++;
    float *o = data; uint32_t need = (uint32_t)frames * OUT_CH, have = ring_fill();
    uint32_t n = have < need ? have : need, r = ring_r;
    for (uint32_t i = 0; i < n; i++) o[i] = g_audio_muted ? 0 : ring[(r + i) % RING];
    for (uint32_t i = n; i < need; i++) o[i] = 0;
    __atomic_store_n(&ring_r, r + n, __ATOMIC_RELEASE);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}
static void a_err(AAudioStream *s, void *u, aaudio_result_t e) { (void)s; (void)u; host_log("xaudio2: AAudio error %d", (int)e); }
static int out_open(void) {
    AAudioStreamBuilder *b;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return 0;
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setChannelCount(b, OUT_CH);
    AAudioStreamBuilder_setSampleRate(b, OUT_RATE);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_NONE);
    AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_GAME);
    AAudioStreamBuilder_setContentType(b, AAUDIO_CONTENT_TYPE_SONIFICATION);
    AAudioStreamBuilder_setDataCallback(b, a_cb, 0);
    AAudioStreamBuilder_setErrorCallback(b, a_err, 0);
    aaudio_result_t r = AAudioStreamBuilder_openStream(b, &astream);
    AAudioStreamBuilder_delete(b);
    if (r != AAUDIO_OK) { host_log("xaudio2: AAudio open failed (%d)", (int)r); astream = 0; return 0; }
    AAudioStream_requestStart(astream);
    static int opens; if (opens++ < 3) host_log("xaudio2: AAudio output %d Hz, %d ch, burst %d", AAudioStream_getSampleRate(astream),
             AAudioStream_getChannelCount(astream), AAudioStream_getFramesPerBurst(astream));
    return 1;
}
#else
static int out_open(void) { return 0; }
#endif
static int out_live;

/* ---- voices ---- */
typedef struct { uint32_t flags, bytes; uint64_t data; uint32_t play_begin, play_len, loop_begin, loop_len, loop_count; uint64_t ctx; } XBuf;
enum { V_SOURCE, V_SUBMIX, V_MASTER, V_DS };       /* V_DS: a DirectSound buffer (bink2w64's movie sound) */
typedef struct Voice {
    uint64_t vtbl;                    /* the guest object: first field = vtable */
    int kind, started, destroyed;
    uint32_t ch, rate, flags, fmt, bits, block;      /* fmt 1 PCM, 3 float */
    float vol, chvol[8], freq, *matrix;              /* matrix [OUT_CH][ch], 0 = default */
    uint64_t cb;                                     /* IXAudio2VoiceCallback* */
    XBuf q[64]; int nq; int head_started;
    double pos;                                      /* frame position in the head buffer */
    uint32_t loops_done;
    uint64_t played;
    uint8_t *dsbuf; uint32_t dsbytes; int dsloop, dsprimary; float pan_l, pan_r;   /* V_DS */
    struct Voice *next;
} Voice;
static Voice *voices;
static uint64_t dry_passes;
static float master_vol = 1.f;
static pthread_mutex_t vmx = PTHREAD_MUTEX_INITIALIZER;
static uint64_t engine_cb[8]; static int n_engine_cb;
static int engine_on, thread_up;

/* callbacks collected under the lock, called after it */
typedef struct { uint64_t cb; int slot; int nargs; uint64_t a1, a2; } Ev;
static Ev evs[512]; static int nev;
static void ev(uint64_t cb, int slot, int nargs, uint64_t a1, uint64_t a2) {
    if (!cb || nev >= 512) return;
    evs[nev].cb = cb; evs[nev].slot = slot; evs[nev].nargs = nargs; evs[nev].a1 = a1; evs[nev].a2 = a2; nev++;
}

static float sample_at(Voice *v, const uint8_t *p, uint32_t frame, uint32_t c) {
    const uint8_t *s = p + (size_t)frame * v->block + (size_t)c * (v->bits / 8);
    if (v->fmt == 3) { float f; memcpy(&f, s, 4); return f; }
    switch (v->bits) {
    case 8: return ((float)s[0] - 128.f) / 128.f;
    case 16: { int16_t x; memcpy(&x, s, 2); return x / 32768.f; }
    case 24: { int32_t x = (int32_t)((uint32_t)s[0] << 8 | (uint32_t)s[1] << 16 | (uint32_t)s[2] << 24); return x / 2147483648.f; }
    case 32: { int32_t x; memcpy(&x, s, 4); return x / 2147483648.f; }
    }
    return 0;
}
/* the head buffer's playing region [lo, hi) in frames */
static void region(Voice *v, XBuf *b, uint32_t *lo, uint32_t *hi) {
    uint32_t total = v->block ? b->bytes / v->block : 0;
    *lo = b->play_begin; *hi = b->play_len ? b->play_begin + b->play_len : total;
    if (*hi > total) *hi = total;
    if (b->loop_count && v->loops_done < b->loop_count) {           /* inside the loop: loop end is the limit */
        uint32_t le = b->loop_len ? b->loop_begin + b->loop_len : *hi;
        if (le <= *hi) *hi = le;
    }
}
static void buffer_done(Voice *v) {
    XBuf b = v->q[0];
    memmove(v->q, v->q + 1, (size_t)(--v->nq) * sizeof *v->q);
    v->head_started = 0; v->pos = 0; v->loops_done = 0;
    ev(v->cb, 4, 2, b.ctx, 0);                                       /* OnBufferEnd */
    if (b.flags & 0x40) ev(v->cb, 2, 1, 0, 0);                       /* XAUDIO2_END_OF_STREAM -> OnStreamEnd */
}
/* sums PASS_FRAMES output frames of one source voice into mix */
static void mix_voice(Voice *v, float *mix, float gain) {
    double step = (double)v->rate * v->freq / OUT_RATE;
    for (int f = 0; f < PASS_FRAMES && v->nq; ) {
        XBuf *b = &v->q[0];
        if (!v->head_started) { v->head_started = 1; v->pos = b->play_begin; ev(v->cb, 3, 2, b->ctx, 0); }   /* OnBufferStart */
        uint32_t lo, hi; region(v, b, &lo, &hi);
        if (!b->data || hi <= lo || v->pos >= hi) {
            if (b->loop_count && v->loops_done < b->loop_count && hi > lo) {
                v->loops_done++; v->pos = b->loop_begin; ev(v->cb, 5, 2, b->ctx, 0);   /* OnLoopEnd */
                continue;
            }
            buffer_done(v); continue;
        }
        const uint8_t *p = GP(b->data);
        for (; f < PASS_FRAMES && v->pos < hi; f++) {
            uint32_t i0 = (uint32_t)v->pos; float t = (float)(v->pos - i0);
            uint32_t i1 = i0 + 1 < hi ? i0 + 1 : i0;
            float in[8];
            uint32_t nc = v->ch < 8 ? v->ch : 8;
            for (uint32_t c = 0; c < nc; c++) {
                float a = sample_at(v, p, i0, c), bb = sample_at(v, p, i1, c);
                in[c] = (a + (bb - a) * t) * v->chvol[c];
            }
            for (int o = 0; o < OUT_CH; o++) {
                float s = 0;
                if (v->matrix) for (uint32_t c = 0; c < nc; c++) s += v->matrix[o * v->ch + c] * in[c];
                else if (nc == 1) s = in[0];
                else if (nc >= 2) s = in[o] + (nc > 2 ? 0.707f * in[2] : 0) + (nc > 4 ? 0.707f * in[o + 4 < nc ? o + 4 : 0] : 0);
                mix[f * OUT_CH + o] += s * gain;
            }
            v->pos += step; v->played++;
        }
    }
}

/* a playing DirectSound buffer: a ring read at its frequency, looping or once */
static void mix_ds(Voice *v, float *mix) {
    uint32_t total = v->block ? v->dsbytes / v->block : 0;
    if (!total || !v->dsbuf || v->dsprimary) return;
    double step = (double)v->rate * v->freq / OUT_RATE;
    float gl = v->vol * v->pan_l * master_vol, gr = v->vol * v->pan_r * master_vol;
    const uint8_t *p = v->dsbuf;
    for (int f = 0; f < PASS_FRAMES; f++) {
        if (v->pos >= total) {
            if (v->dsloop) v->pos -= (double)total * (uint32_t)(v->pos / total);
            else { v->started = 0; v->pos = 0; break; }
        }
        uint32_t i0 = (uint32_t)v->pos, i1 = i0 + 1 < total ? i0 + 1 : (v->dsloop ? 0 : i0);
        float t = (float)(v->pos - i0);
        float l = sample_at(v, p, i0, 0), l1 = sample_at(v, p, i1, 0), r = l, r1 = l1;
        if (v->ch >= 2) { r = sample_at(v, p, i0, 1); r1 = sample_at(v, p, i1, 1); }
        mix[f * OUT_CH] += (l + (l1 - l) * t) * gl;
        mix[f * OUT_CH + 1] += (r + (r1 - r) * t) * gr;
        v->pos += step;
    }
}

/* ---- the mixer thread ---- */
static void *mixer(void *arg) {
    (void)arg;
    Cpu *c = cpu_new(1 << 20);
    c->tid = 1;      /* GetCurrentThreadId answered 1 here before (shims_kernel.c cur_tid default): kept */
#if defined(__ANDROID__)
    { int r = setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), -16); host_log("xaudio2: mixer thread nice -16%s", r ? " FAILED" : ""); }
#endif
    float mix[PASS_FRAMES * OUT_CH];
    uint64_t next = host_time_ns();
    for (;;) {
#if defined(__ANDROID__)
        if (g_audio_reopen) {
            g_audio_reopen = 0;
            if (astream) { AAudioStream_requestStop(astream); AAudioStream_close(astream); astream = 0; }
            out_live = out_open();
            static int said; if (said++ < 10) host_log("xaudio2: output reopened for the focused session (%d)", out_live);
        }
#endif
        /* pacing: keep about 40 ms queued in the ring, or follow the clock without output */
        if (out_live) {
            uint64_t t0 = host_time_ns();
            while (ring_fill() > 8 * PASS_FRAMES * OUT_CH) {
                struct timespec t = { 0, 2000000 }; nanosleep(&t, 0);
                if (host_time_ns() - t0 > 200000000ull) {          /* the output stopped pulling: drop, keep the clock */
                    static int said;
#if defined(__ANDROID__)
                    /* the Quest stops pulling a stream while the app's 2D window is hidden (before the
                     * VR session is focused): open a new stream, at most every 2 s */
                    static uint64_t last_reopen; static int reopens;
                    if (said++ < 5) host_log("xaudio2: output stalled (AAudio state %d, %llu callbacks)", astream ? (int)AAudioStream_getState(astream) : -1, (unsigned long long)a_calls);
                    if (!g_audio_muted && host_time_ns() - last_reopen > 2000000000ull) {   /* not while asleep */
                        last_reopen = host_time_ns();
                        if (astream) { AAudioStream_requestStop(astream); AAudioStream_close(astream); astream = 0; }
                        out_live = out_open();
                        if (++reopens <= 10 || reopens % 50 == 0) host_log("xaudio2: output reopened (%d)", reopens);
                    }
#else
                    (void)said;
#endif
                    __atomic_store_n(&ring_r, ring_w - 2 * PASS_FRAMES * OUT_CH, __ATOMIC_RELEASE);
                    break;
                }
            }
        } else {
            uint64_t now = host_time_ns();
            if (now < next) { struct timespec t = { 0, (long)(next - now) }; nanosleep(&t, 0); }
            next += 10000000ull; if (host_time_ns() > next + 100000000ull) next = host_time_ns();
        }
        if (!engine_on) continue;
        /* pass start: engine callbacks, then each started source voice says how much it wants */
        uint64_t ecb[8]; int necb;
        pthread_mutex_lock(&vmx); necb = n_engine_cb; memcpy(ecb, engine_cb, sizeof ecb);
        nev = 0;
        for (Voice *v = voices; v; v = v->next)
            if (v->kind == V_SOURCE && v->started && !v->destroyed && v->cb) {
                /* bytes not yet played; Wwise renders on its own thread after this call, so ask
                 * for three passes ahead or the voice runs dry before the buffer arrives */
                uint64_t queued = 0;
                for (int i = 0; i < v->nq; i++) queued += v->q[i].bytes;
                if (v->nq && v->head_started) { uint64_t used = (uint64_t)v->pos * v->block; queued = queued > used ? queued - used : 0; }
                uint32_t want = (uint32_t)(3 * PASS_FRAMES * v->rate * v->freq / OUT_RATE + 2) * v->block;
                ev(v->cb, 0, 2, queued >= want ? 0 : want - queued, 0);      /* OnVoiceProcessingPassStart */
            }
        Ev pre[512]; int npre = nev; memcpy(pre, evs, (size_t)npre * sizeof *evs); nev = 0;
        pthread_mutex_unlock(&vmx);
        for (int i = 0; i < necb; i++) guest_call(c, M8(M8(ecb[i]) + 0), 1, ecb[i]);          /* OnProcessingPassStart */
        { static int said; if (npre && said < 3) { said++; host_log("xaudio2: pass start -> callback %llx wants %llu bytes", (unsigned long long)pre[0].cb, (unsigned long long)pre[0].a1); } }
        for (int i = 0; i < npre; i++) guest_call(c, M8(M8(pre[i].cb) + 8ull * pre[i].slot), 2, pre[i].cb, pre[i].a1);
        { static int said; if (npre && said < 3) { said++; host_log("xaudio2: pass start callback returned"); } }
        /* mix */
        memset(mix, 0, sizeof mix);
        pthread_mutex_lock(&vmx);
        for (Voice *v = voices; v; v = v->next)
            if (v->kind == V_SOURCE && v->started && !v->destroyed) { if (!v->nq) dry_passes++; mix_voice(v, mix, v->vol * master_vol); if (v->cb) ev(v->cb, 1, 1, 0, 0); }
            else if (v->kind == V_DS && v->started && !v->destroyed) mix_ds(v, mix);
        Ev post[512]; int npost = nev; memcpy(post, evs, (size_t)npost * sizeof *evs); nev = 0;
        pthread_mutex_unlock(&vmx);
        for (int i = 0; i < npost; i++) {
            Ev *e = &post[i];
            if (e->nargs == 1) guest_call(c, M8(M8(e->cb) + 8ull * e->slot), 1, e->cb);
            else guest_call(c, M8(M8(e->cb) + 8ull * e->slot), 2, e->cb, e->a1);
        }
        for (int i = 0; i < necb; i++) guest_call(c, M8(M8(ecb[i]) + 8), 1, ecb[i]);          /* OnProcessingPassEnd */
        /* out */
        uint32_t w = ring_w;
        for (int i = 0; i < PASS_FRAMES * OUT_CH; i++) {
            float s = mix[i]; ring[(w + (uint32_t)i) % RING] = s > 1.f ? 1.f : s < -1.f ? -1.f : s;
        }
        __atomic_store_n(&ring_w, w + PASS_FRAMES * OUT_CH, __ATOMIC_RELEASE);
        { static uint64_t passes; passes++;
          if (passes % 1000 == 0 && passes <= 30000) { float pk = 0; for (int i = 0; i < PASS_FRAMES * OUT_CH; i++) pk = fmaxf(pk, fabsf(mix[i]));
              int nv = 0; for (Voice *v = voices; v; v = v->next) nv += v->kind == V_SOURCE && v->started;
#if defined(__ANDROID__)
              host_log("xaudio2: pass %llu (dry %llu): %d playing voices, peak %.3f; output callbacks %llu, frames %llu, short %llu, state %d",
                       (unsigned long long)passes, (unsigned long long)dry_passes, nv, (double)pk, (unsigned long long)a_calls, (unsigned long long)a_frames,
                       (unsigned long long)a_short, astream ? (int)AAudioStream_getState(astream) : -1);
#else
              host_log("xaudio2: pass %llu: %d playing voices, peak %.3f", (unsigned long long)passes, nv, (double)pk);
#endif
          } }
    }
    return 0;
}

/* ---- guest objects: {vtable, Voice*} ---- */
#define THIS ((Voice *)GP(M8(ARG(0) + 8)))
static uint64_t make_obj(uint64_t vtbl, Voice *v) { uint64_t *o = calloc(2, 8); o[0] = vtbl; o[1] = GA(v); return GA(o); }
static uint64_t vt_new(const char *name, Shim *fns, int n) {
    uint64_t *vt = calloc((size_t)n, 8);
    for (int i = 0; i < n; i++) { char s[16]; snprintf(s, sizeof s, "slot %d", i); vt[i] = stub_new(name, strdup(s), fns[i]); }
    return GA(vt);
}

/* IXAudio2Voice (slots 0-18) */
static void x_ok(Cpu *c) { RET(0); }
static void x_void(Cpu *c) { RET_VOID(); }
static void v_GetVoiceDetails(Cpu *c) { XLOG("Voice::GetVoiceDetails"); Voice *v = THIS; uint64_t d = ARG(1); if (d) { M4(d) = v->flags; M4(d + 4) = v->ch; M4(d + 8) = v->rate; } RET_VOID(); }
static void v_GetEffectState(Cpu *c) { if (ARG(2)) M4(ARG(2)) = 0; RET_VOID(); }
static void v_GetFilterParameters(Cpu *c) { uint64_t p = ARG(1); if (p) { M4(p) = 0; M4(p + 4) = f2u(1.f); M4(p + 8) = f2u(1.f); } RET_VOID(); }
static void v_GetOutputFilterParameters(Cpu *c) { uint64_t p = ARG(2); if (p) { M4(p) = 0; M4(p + 4) = f2u(1.f); M4(p + 8) = f2u(1.f); } RET_VOID(); }
static void v_SetVolume(Cpu *c) { Voice *v = THIS; float f = XMMF(1); { static int n; if (n++ < 20) host_log("xaudio2: SetVolume kind %d -> %.3f", v->kind, (double)f); } pthread_mutex_lock(&vmx); if (v->kind == V_MASTER) master_vol = f; else v->vol = f; pthread_mutex_unlock(&vmx); RET(0); }
static void v_GetVolume(Cpu *c) { Voice *v = THIS; if (ARG(1)) M4(ARG(1)) = f2u(v->kind == V_MASTER ? master_vol : v->vol); RET_VOID(); }
static void v_SetChannelVolumes(Cpu *c) {
    Voice *v = THIS; uint32_t n = (uint32_t)ARG(1); uint64_t p = ARG(2);
    pthread_mutex_lock(&vmx);
    for (uint32_t i = 0; i < n && i < 8 && p; i++) v->chvol[i] = u2f(M4(p + 4ull * i));
    pthread_mutex_unlock(&vmx);
    RET(0);
}
static void v_GetChannelVolumes(Cpu *c) { Voice *v = THIS; uint32_t n = (uint32_t)ARG(1); uint64_t p = ARG(2); for (uint32_t i = 0; i < n && i < 8 && p; i++) M4(p + 4ull * i) = f2u(v->chvol[i]); RET_VOID(); }
/* (this, dest, srcCh, dstCh, const float *matrix [dst][src], op): kept when it maps to stereo */
static void v_SetOutputMatrix(Cpu *c) {
    Voice *v = THIS; uint32_t sc = (uint32_t)ARG(2), dc = (uint32_t)ARG(3); uint64_t m = ARG(4);
    ONCE("xaudio2: output matrix %ux%u", sc, dc);
    if (v->kind != V_SOURCE || !m || sc != v->ch) RET(0);
    float *mx = calloc((size_t)OUT_CH * sc, sizeof(float));
    for (uint32_t o = 0; o < OUT_CH; o++)
        for (uint32_t i = 0; i < sc; i++) {
            float s = 0;
            if (dc <= 2) s = o < dc ? u2f(M4(m + 4ull * (o * sc + i))) : 0;
            else {                                         /* 5.1/7.1 down to stereo: FL/FR + 0.7 C + 0.7 rear side */
                s = u2f(M4(m + 4ull * (o * sc + i)));
                if (dc > 2) s += 0.707f * u2f(M4(m + 4ull * (2 * sc + i)));
                if (dc > 5) s += 0.707f * u2f(M4(m + 4ull * ((4 + o) * sc + i)));
            }
            mx[o * sc + i] = s;
        }
    pthread_mutex_lock(&vmx); float *old = v->matrix; v->matrix = mx; pthread_mutex_unlock(&vmx); free(old);
    RET(0);
}
static void v_GetOutputMatrix(Cpu *c) { uint32_t sc = (uint32_t)ARG(2), dc = (uint32_t)ARG(3); uint64_t m = ARG(4); if (m) for (uint32_t i = 0; i < sc * dc; i++) M4(m + 4ull * i) = f2u(i % (sc + 1) == 0 ? 1.f : 0.f); RET_VOID(); }
static void v_DestroyVoice(Cpu *c) {
    Voice *v = THIS;
    pthread_mutex_lock(&vmx);
    for (Voice **pp = &voices; *pp; pp = &(*pp)->next) if (*pp == v) { *pp = v->next; break; }
    pthread_mutex_unlock(&vmx);
    /* the Voice stays allocated: the mixer thread may still hold a callback for it */
    v->destroyed = 1;
    RET_VOID();
}
/* IXAudio2SourceVoice (slots 19-28) */
static void s_Start(Cpu *c) { Voice *v = THIS; ONCE("xaudio2: Start (voice %p, %d buffers queued)", (void *)v, v->nq); pthread_mutex_lock(&vmx); v->started = 1; pthread_mutex_unlock(&vmx); RET(0); }
static void s_Stop(Cpu *c) { Voice *v = THIS; pthread_mutex_lock(&vmx); v->started = 0; pthread_mutex_unlock(&vmx); RET(0); }
/* (this, const XAUDIO2_BUFFER*, const XAUDIO2_BUFFER_WMA*) */
static void s_SubmitSourceBuffer(Cpu *c) {
    Voice *v = THIS; uint64_t b = ARG(1);
    if (!b) RET(0x80070057u);
    XBuf x = { M4(b), M4(b + 4), M8(b + 8), M4(b + 16), M4(b + 20), M4(b + 24), M4(b + 28), M4(b + 32), M8(b + 36) };   /* XAudio2 structs are #pragma pack(1): pContext at 36 */
    if (x.loop_count == 255) x.loop_count = 0xffffffffu;
    pthread_mutex_lock(&vmx);
    int ok = v->nq < 64;
    if (ok) v->q[v->nq++] = x;
    pthread_mutex_unlock(&vmx);
    { static uint64_t n; static float pk; static uint64_t loud; n++;
      if (v->fmt == 3 && x.data) { float p = 0; for (uint32_t i = 0; i + 4 <= x.bytes; i += 4) p = fmaxf(p, fabsf(u2f(M4(x.data + i)))); pk = fmaxf(pk, p); if (p > 0.001f) loud++; }
      if (n % 1000 == 0) { host_log("xaudio2: buffers %llu, %llu with sound, peak of last 1000 %.4f", (unsigned long long)n, (unsigned long long)loud, (double)pk); pk = 0; } }
    ONCE("xaudio2: first buffer: %u bytes, %u ch %u Hz %u bit fmt %u", x.bytes, v->ch, v->rate, v->bits, v->fmt);
    RET(ok ? 0 : 0x88960001u);                              /* XAUDIO2_E_INVALID_CALL */
}
static void s_FlushSourceBuffers(Cpu *c) {
    Voice *v = THIS;
    uint64_t ctx[64]; int n = 0;
    pthread_mutex_lock(&vmx);
    int keep = v->head_started ? 1 : 0;
    for (int i = keep; i < v->nq; i++) ctx[n++] = v->q[i].ctx;
    v->nq = keep;
    pthread_mutex_unlock(&vmx);
    for (int i = 0; i < n && v->cb; i++) guest_call(c, M8(M8(v->cb) + 8 * 4), 2, v->cb, ctx[i]);   /* OnBufferEnd */
    RET(0);
}
static void s_Discontinuity(Cpu *c) { Voice *v = THIS; pthread_mutex_lock(&vmx); if (v->nq) v->q[v->nq - 1].flags |= 0x40; pthread_mutex_unlock(&vmx); RET(0); }
static void s_ExitLoop(Cpu *c) { Voice *v = THIS; pthread_mutex_lock(&vmx); if (v->nq) v->q[0].loop_count = 0; pthread_mutex_unlock(&vmx); RET(0); }
/* XAUDIO2_VOICE_STATE (pack 1): pCurrentBufferContext 0, BuffersQueued 8, SamplesPlayed 12 */
static void s_GetState(Cpu *c) {
    Voice *v = THIS; uint64_t p = ARG(1);
    pthread_mutex_lock(&vmx);
    if (p) { M8(p) = v->nq ? v->q[0].ctx : 0; M4(p + 8) = (uint32_t)v->nq; M8(p + 12) = v->played;   /* pack(1) */ }
    pthread_mutex_unlock(&vmx);
    RET_VOID();
}
static void s_SetFrequencyRatio(Cpu *c) { Voice *v = THIS; float f = XMMF(1); { static int n; if (n++ < 10) host_log("xaudio2: SetFrequencyRatio %.4f", (double)f); } if (f < 0.0005f) f = 0.0005f; v->freq = f; RET(0); }
static void s_GetFrequencyRatio(Cpu *c) { Voice *v = THIS; if (ARG(1)) M4(ARG(1)) = f2u(v->freq); RET_VOID(); }
static void s_SetSourceSampleRate(Cpu *c) { Voice *v = THIS; v->rate = (uint32_t)ARG(1); RET(0); }

static uint64_t vt_source, vt_other;
static void vtables(void) {
    if (vt_source) return;
    Shim f[29] = {
        v_GetVoiceDetails, x_ok, x_ok, x_ok, x_ok, v_GetEffectState, x_ok, x_ok, x_ok, v_GetFilterParameters,
        x_ok, v_GetOutputFilterParameters, v_SetVolume, v_GetVolume, v_SetChannelVolumes, v_GetChannelVolumes,
        v_SetOutputMatrix, v_GetOutputMatrix, v_DestroyVoice,
        s_Start, s_Stop, s_SubmitSourceBuffer, s_FlushSourceBuffers, s_Discontinuity, s_ExitLoop, s_GetState,
        s_SetFrequencyRatio, s_GetFrequencyRatio, s_SetSourceSampleRate };
    vt_source = vt_new("IXAudio2SourceVoice", f, 29);
    vt_other = vt_new("IXAudio2Voice", f, 19);
    (void)x_void;
}
static Voice *voice_new(int kind, uint32_t ch, uint32_t rate) {
    Voice *v = calloc(1, sizeof *v);
    v->kind = kind; v->ch = ch ? ch : OUT_CH; v->rate = rate ? rate : OUT_RATE; v->vol = 1.f; v->freq = 1.f;
    for (int i = 0; i < 8; i++) v->chvol[i] = 1.f;
    return v;
}
static void voice_add(Voice *v) { pthread_mutex_lock(&vmx); v->next = voices; voices = v; pthread_mutex_unlock(&vmx); }

/* ---- IXAudio2 (2.7) ---- */
static int refs = 1;
/* only IUnknown and IXAudio2 2.7 {8bcf1f58-...}: bink asks for the 2.8 interface and, told yes,
 * calls the 2.8 vtable (slot 5 = CreateSourceVoice there, Initialize here) -> silent movies */
static void e_QueryInterface(Cpu *c) {
    uint32_t d1 = ARG(1) ? M4(ARG(1)) : 0;
    { static int n; if (n++ < 6) host_log("xaudio2: QueryInterface %08x -> %s", d1, d1 == 0x8bcf1f58u || d1 == 0 ? "yes" : "no"); }
    if (d1 != 0x8bcf1f58u && d1 != 0) { if (ARG(2)) M8(ARG(2)) = 0; RET(0x80004002u); }
    if (ARG(2)) M8(ARG(2)) = ARG(0); refs++; RET(0);
}
static void e_QueryInterface_unused(Cpu *c) { if (ARG(2)) M8(ARG(2)) = ARG(0); refs++; RET(0); }
static void e_AddRef(Cpu *c) { RET((uint32_t)++refs); }
static void e_Release(Cpu *c) { RET((uint32_t)(refs > 1 ? --refs : 1)); }
static void e_GetDeviceCount(Cpu *c) { XLOG("IXAudio2::GetDeviceCount"); if (ARG(1)) M4(ARG(1)) = 1; RET(0); }
/* XAUDIO2_DEVICE_DETAILS: DeviceID[256], DisplayName[256], Role, WAVEFORMATEXTENSIBLE OutputFormat */
static void e_GetDeviceDetails(Cpu *c) { XLOG("IXAudio2::GetDeviceDetails %llu", (unsigned long long)ARG(1));
    uint64_t d = ARG(2);
    if (!d) RET(0x80070057u);
    memset(GP(d), 0, 1068);
    utf8_to_gw("bl2vr-out", GP(d), 256); utf8_to_gw("Headset speakers", GP(d + 512), 256);
    M4(d + 1024) = 0xf;                                      /* GlobalDefaultDevice */
    uint64_t w = d + 1028;
    M2(w) = 0xfffe; M2(w + 2) = OUT_CH; M4(w + 4) = OUT_RATE; M4(w + 8) = OUT_RATE * OUT_CH * 4; M2(w + 12) = OUT_CH * 4; M2(w + 14) = 32;
    M2(w + 16) = 22; M2(w + 18) = 32; M4(w + 20) = 3;        /* FRONT_LEFT | FRONT_RIGHT */
    static const uint8_t flt[16] = { 3, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71 };
    memcpy(GP(w + 24), flt, 16);
    RET(0);
}
static void e_Initialize(Cpu *c) { XLOG("IXAudio2::Initialize flags %llx", (unsigned long long)ARG(1)); RET(0); }
static void e_RegisterForCallbacks(Cpu *c) { XLOG("IXAudio2::RegisterForCallbacks"); pthread_mutex_lock(&vmx); if (n_engine_cb < 8 && ARG(1)) engine_cb[n_engine_cb++] = ARG(1); pthread_mutex_unlock(&vmx); RET(0); }
static void e_UnregisterForCallbacks(Cpu *c) {
    pthread_mutex_lock(&vmx);
    for (int i = 0; i < n_engine_cb; i++) if (engine_cb[i] == ARG(1)) { engine_cb[i] = engine_cb[--n_engine_cb]; break; }
    pthread_mutex_unlock(&vmx);
    RET_VOID();
}
/* (this, IXAudio2SourceVoice**, const WAVEFORMATEX*, Flags, float MaxFrequencyRatio, callback*, sends*, effects*) */
static void e_CreateSourceVoice(Cpu *c) { XLOG("IXAudio2::CreateSourceVoice wf %llx flags %llx cb %llx sends %llx", (unsigned long long)ARG(2), (unsigned long long)ARG(3), (unsigned long long)ARG(5), (unsigned long long)ARG(6));
    uint64_t out = ARG(1), wf = ARG(2);
    if (!out || !wf) RET(0x80070057u);
    vtables();
    Voice *v = voice_new(V_SOURCE, M2(wf + 2), M4(wf + 4));
    uint32_t tag = M2(wf);
    v->bits = M2(wf + 14); v->block = M2(wf + 12); v->flags = (uint32_t)ARG(3); v->cb = ARG(5);
    v->fmt = tag == 3 ? 3 : tag == 1 ? 1 : 0;
    if (tag == 0xfffe && M2(wf + 16) >= 22) v->fmt = M4(wf + 24) == 3 ? 3 : M4(wf + 24) == 1 ? 1 : 0;
    if (!v->fmt) host_log("xaudio2: source format tag %x not supported (voice stays silent)", tag);
    if (!v->block) v->block = v->ch * v->bits / 8;
    voice_add(v);
    M8(out) = make_obj(vt_source, v);
    { static int n; if (n++ < 8) host_log("xaudio2: source voice %u ch %u Hz %u bit tag %x callback %llx", v->ch, v->rate, v->bits, tag, (unsigned long long)v->cb); }
    if (v->cb) { static int said; if (!said++) { uint64_t vt = M8(v->cb);
        host_log("xaudio2: callback vtable %llx: %llx %llx %llx %llx %llx %llx %llx", (unsigned long long)vt,
                 (unsigned long long)M8(vt), (unsigned long long)M8(vt + 8), (unsigned long long)M8(vt + 16), (unsigned long long)M8(vt + 24),
                 (unsigned long long)M8(vt + 32), (unsigned long long)M8(vt + 40), (unsigned long long)M8(vt + 48)); } }
    RET(0);
}
static void e_CreateSubmixVoice(Cpu *c) { XLOG("IXAudio2::CreateSubmixVoice %llu ch %llu Hz", (unsigned long long)ARG(2), (unsigned long long)ARG(3));
    uint64_t out = ARG(1); if (!out) RET(0x80070057u);
    vtables();
    Voice *v = voice_new(V_SUBMIX, (uint32_t)ARG(2), (uint32_t)ARG(3)); voice_add(v);
    M8(out) = make_obj(vt_other, v);
    RET(0);
}
static void mixer_start(void);
/* (this, IXAudio2MasteringVoice**, channels, rate, flags, deviceIndex, effects*) */
static void e_CreateMasteringVoice(Cpu *c) {
    uint64_t out = ARG(1); if (!out) RET(0x80070057u);
    vtables();
    Voice *v = voice_new(V_MASTER, OUT_CH, OUT_RATE); voice_add(v);
    M8(out) = make_obj(vt_other, v);
    host_log("xaudio2: mastering voice (asked %u ch %u Hz, gets %u ch %u Hz)", (unsigned)ARG(2), (unsigned)ARG(3), OUT_CH, OUT_RATE);
    engine_on = 1; mixer_start();
    RET(0);
}
static void e_StartEngine(Cpu *c) { XLOG("IXAudio2::StartEngine"); engine_on = 1; mixer_start(); RET(0); }
static void e_StopEngine(Cpu *c) { XLOG("IXAudio2::StopEngine"); engine_on = 0; RET_VOID(); }
static void e_GetPerformanceData(Cpu *c) { if (ARG(1)) memset(GP(ARG(1)), 0, 64); RET_VOID(); }

static void mixer_start(void) {
    static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&m);
    if (!thread_up) {
        thread_up = 1;
        out_live = out_open();
        pthread_t t; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setstacksize(&a, 1 << 20);
        pthread_create(&t, &a, mixer, 0);
    }
    pthread_mutex_unlock(&m);
}

/* CoCreateInstance hook (shims_misc.c): 1 = made it */
int xaudio2_create(const uint8_t clsid[16], uint64_t out) {
    static const uint8_t xa27[16] = { 0x85, 0x86, 0x50, 0x5a, 0x54, 0xa2, 0xba, 0x4f, 0x9b, 0x82, 0x9a, 0x24, 0xb0, 0x03, 0x06, 0xaf };
    static const uint8_t xa27d[16] = { 0x35, 0xea, 0x05, 0xdb, 0x29, 0x03, 0x4b, 0x4d, 0xa5, 0x3a, 0x6d, 0xea, 0xd0, 0x3d, 0x38, 0x52 };
    if (memcmp(clsid, xa27, 16) && memcmp(clsid, xa27d, 16)) return 0;
    static uint64_t obj;
    if (!obj) {
        Shim f[16] = { e_QueryInterface, e_AddRef, e_Release, e_GetDeviceCount, e_GetDeviceDetails, e_Initialize,
                       e_RegisterForCallbacks, e_UnregisterForCallbacks, e_CreateSourceVoice, e_CreateSubmixVoice,
                       e_CreateMasteringVoice, e_StartEngine, e_StopEngine, x_ok, e_GetPerformanceData, x_void };
        obj = make_obj(vt_new("IXAudio2", f, 16), 0);
        host_log("xaudio2: engine created (XAudio2 2.7)");
    }
    refs++;
    if (out) M8(out) = obj;
    return 1;
}

/* ================= DirectSound (bink2w64's movie sound) =================
 * DirectSoundCreate(8) -> IDirectSound8; CreateSoundBuffer -> IDirectSoundBuffer8 over a host ring
 * that the mixer thread plays (V_DS voices). Bink writes with Lock/Unlock behind the play cursor. */
static float ds_db(int32_t hundredths) { return hundredths <= -10000 ? 0.f : powf(10.f, (float)hundredths / 2000.f); }
static void ds_ok(Cpu *c) { RET(0); }
static int ds_refs = 1;
static void ds_QueryInterface(Cpu *c) { if (ARG(2)) M8(ARG(2)) = ARG(0); RET(0); }
static void ds_AddRef(Cpu *c) { RET((uint32_t)++ds_refs); }
static void ds_ReleaseObj(Cpu *c) { RET((uint32_t)(ds_refs > 1 ? --ds_refs : 1)); }
/* IDirectSoundBuffer::Release: the ring stays (the mixer may hold it), the voice stops */
static void db_Release(Cpu *c) {
    Voice *v = THIS;
    if (v) { pthread_mutex_lock(&vmx); v->started = 0; v->destroyed = 1;
        for (Voice **pp = &voices; *pp; pp = &(*pp)->next) if (*pp == v) { *pp = v->next; break; }
        pthread_mutex_unlock(&vmx); }
    RET(0);
}
static void db_GetCaps(Cpu *c) { Voice *v = THIS; uint64_t p = ARG(1); if (p) { M4(p + 4) = v->dsprimary ? 1 : 0x100c0; M4(p + 8) = v->dsbytes; M4(p + 12) = 0; M4(p + 16) = 0; } RET(0); }
static uint32_t ds_play_bytes(Voice *v) { uint32_t total = v->block ? v->dsbytes / v->block : 0; return total ? ((uint32_t)v->pos % total) * v->block : 0; }
/* (this, play*, write*): the write cursor is 20 ms ahead of the play cursor */
static void db_GetCurrentPosition(Cpu *c) {
    Voice *v = THIS; pthread_mutex_lock(&vmx);
    uint32_t pl = ds_play_bytes(v), ahead = v->block * (v->rate / 50);
    uint32_t wr = v->dsbytes ? (pl + ahead) % v->dsbytes : 0;
    pthread_mutex_unlock(&vmx);
    if (ARG(1)) M4(ARG(1)) = pl;
    if (ARG(2)) M4(ARG(2)) = wr;
    RET(0);
}
/* (this, WAVEFORMATEX*, size, written*) */
static void db_GetFormat(Cpu *c) {
    Voice *v = THIS; uint64_t w = ARG(1);
    if (w && ARG(2) >= 18) { M2(w) = v->fmt == 3 ? 3 : 1; M2(w + 2) = (uint16_t)v->ch; M4(w + 4) = v->rate; M4(w + 8) = v->rate * v->block; M2(w + 12) = (uint16_t)v->block; M2(w + 14) = (uint16_t)v->bits; M2(w + 16) = 0; }
    if (ARG(3)) M4(ARG(3)) = 18;
    RET(0);
}
static void db_GetVolume(Cpu *c) { Voice *v = THIS; if (ARG(1)) M4(ARG(1)) = v->vol <= 0 ? (uint32_t)-10000 : (uint32_t)(int32_t)(2000.f * log10f(v->vol)); RET(0); }
static void db_GetPan(Cpu *c) { if (ARG(1)) M4(ARG(1)) = 0; RET(0); }
static void db_GetFrequency(Cpu *c) { Voice *v = THIS; if (ARG(1)) M4(ARG(1)) = (uint32_t)(v->rate * v->freq); RET(0); }
static void db_GetStatus(Cpu *c) { Voice *v = THIS; if (ARG(1)) M4(ARG(1)) = v->started ? (1u | (v->dsloop ? 4u : 0u)) : 0; RET(0); }
/* (this, offset, bytes, ptr1*, bytes1*, ptr2*, bytes2*, flags): FROMWRITECURSOR 1, ENTIREBUFFER 2 */
static void db_Lock(Cpu *c) {
    Voice *v = THIS; uint32_t off = (uint32_t)ARG(1), n = (uint32_t)ARG(2), fl = (uint32_t)ARG(7);
    uint64_t p1 = ARG(3), b1 = ARG(4), p2 = ARG(5), b2 = ARG(6);
    if (!v->dsbuf) RET(0x80070057u);
    if (fl & 2) { off = 0; n = v->dsbytes; }
    if (fl & 1) { pthread_mutex_lock(&vmx); off = (ds_play_bytes(v) + v->block * (v->rate / 50)) % v->dsbytes; pthread_mutex_unlock(&vmx); }
    off %= v->dsbytes; if (n > v->dsbytes) n = v->dsbytes;
    uint32_t first = v->dsbytes - off < n ? v->dsbytes - off : n;
    if (p1) M8(p1) = GA(v->dsbuf + off);
    if (b1) M4(b1) = first;
    if (p2) M8(p2) = n > first ? GA(v->dsbuf) : 0;
    if (b2) M4(b2) = n - first;
    RET(0);
}
/* (this, reserved, priority, flags): LOOPING 1 */
static void db_Play(Cpu *c) {
    Voice *v = THIS; pthread_mutex_lock(&vmx); v->dsloop = (ARG(3) & 1) != 0; v->started = 1; pthread_mutex_unlock(&vmx);
    { static int n; if (n++ < 6) host_log("dsound: Play %u bytes, %u ch %u Hz %u bit%s", v->dsbytes, v->ch, v->rate, v->bits, v->dsloop ? ", looping" : ""); }
    RET(0);
}
static void db_SetCurrentPosition(Cpu *c) { Voice *v = THIS; pthread_mutex_lock(&vmx); v->pos = v->block ? (double)((uint32_t)ARG(1) / v->block) : 0; pthread_mutex_unlock(&vmx); RET(0); }
static int ds_set_format(Voice *v, uint64_t wf) {
    if (!wf) return 0;
    uint32_t tag = M2(wf);
    v->ch = M2(wf + 2); v->rate = M4(wf + 4); v->block = M2(wf + 12); v->bits = M2(wf + 14);
    v->fmt = tag == 3 ? 3 : tag == 1 ? 1 : 0;
    if (tag == 0xfffe && M2(wf + 16) >= 22) v->fmt = M4(wf + 24) == 3 ? 3 : M4(wf + 24) == 1 ? 1 : 0;
    if (!v->block) v->block = v->ch * v->bits / 8;
    return v->fmt != 0;
}
static void db_SetFormat(Cpu *c) { Voice *v = THIS; ds_set_format(v, ARG(1)); RET(0); }
static void db_SetVolume(Cpu *c) { Voice *v = THIS; v->vol = ds_db((int32_t)ARG(1)); RET(0); }
static void db_SetPan(Cpu *c) {
    Voice *v = THIS; int32_t p = (int32_t)ARG(1);
    v->pan_l = p > 0 ? ds_db(-p) : 1.f; v->pan_r = p < 0 ? ds_db(p) : 1.f;
    RET(0);
}
static void db_SetFrequency(Cpu *c) { Voice *v = THIS; uint32_t f = (uint32_t)ARG(1); v->freq = (f && v->rate) ? (float)f / (float)v->rate : 1.f; RET(0); }
static void db_Stop(Cpu *c) { Voice *v = THIS; pthread_mutex_lock(&vmx); v->started = 0; pthread_mutex_unlock(&vmx); RET(0); }

static uint64_t vt_dsbuf;
/* IDirectSound::CreateSoundBuffer(this, const DSBUFFERDESC*, IDirectSoundBuffer**, outer)
 * DSBUFFERDESC (x64): dwSize 0, dwFlags 4, dwBufferBytes 8, dwReserved 12, lpwfxFormat 16 */
static void ds_CreateSoundBuffer(Cpu *c) {
    uint64_t d = ARG(1), out = ARG(2);
    if (!d || !out) RET(0x80070057u);
    if (!vt_dsbuf) {
        Shim f[24] = { ds_QueryInterface, ds_AddRef, db_Release, db_GetCaps, db_GetCurrentPosition, db_GetFormat, db_GetVolume,
                       db_GetPan, db_GetFrequency, db_GetStatus, ds_ok, db_Lock, db_Play, db_SetCurrentPosition, db_SetFormat,
                       db_SetVolume, db_SetPan, db_SetFrequency, db_Stop, ds_ok, ds_ok, ds_ok, ds_ok, ds_ok };
        vt_dsbuf = vt_new("IDirectSoundBuffer8", f, 24);
    }
    Voice *v = calloc(1, sizeof *v);
    v->kind = V_DS; v->vol = 1.f; v->freq = 1.f; v->pan_l = v->pan_r = 1.f;
    uint32_t flags = M4(d + 4);
    v->dsprimary = (flags & 1) != 0;
    if (!v->dsprimary) {
        if (!ds_set_format(v, M8(d + 16))) host_log("dsound: buffer format not supported (silent)");
        v->dsbytes = M4(d + 8); v->dsbuf = calloc(1, v->dsbytes ? v->dsbytes : 1);
        pthread_mutex_lock(&vmx); v->next = voices; voices = v; pthread_mutex_unlock(&vmx);
    } else { v->ch = 2; v->rate = OUT_RATE; v->bits = 16; v->block = 4; v->fmt = 1; }
    M8(out) = make_obj(vt_dsbuf, v);
    { static int n; if (n++ < 6) host_log("dsound: %s buffer %u bytes, %u ch %u Hz %u bit (flags %x)", v->dsprimary ? "primary" : "secondary", v->dsbytes, v->ch, v->rate, v->bits, flags); }
    RET(0);
}
static void ds_GetCaps(Cpu *c) { uint64_t p = ARG(1); if (p) { uint32_t sz = M4(p); memset(GP(p + 4), 0, sz > 4 && sz < 512 ? sz - 4 : 92); M4(p + 4) = 0xf0f; } RET(0); }
static void ds_GetSpeakerConfig(Cpu *c) { if (ARG(1)) M4(ARG(1)) = 4; RET(0); }   /* DSSPEAKER_STEREO */
static uint64_t ds_object(void) {
    static uint64_t obj;
    if (!obj) {
        Shim f[12] = { ds_QueryInterface, ds_AddRef, ds_ReleaseObj, ds_CreateSoundBuffer, ds_GetCaps, ds_ok /* Duplicate: unused */,
                       ds_ok, ds_ok, ds_GetSpeakerConfig, ds_ok, ds_ok, ds_ok };
        obj = make_obj(vt_new("IDirectSound8", f, 12), 0);
        host_log("dsound: device created (mixed with XAudio2 into AAudio)");
    }
    engine_on = 1; mixer_start();
    return obj;
}
/* DirectSoundCreate(8)(guid, IDirectSound**, outer) */
static void ds_create(Cpu *c) { if (ARG(1)) M8(ARG(1)) = ds_object(); RET(0); }
const ShimEnt shims_dsound[] = {
    { "DSOUND", "DirectSoundCreate", ds_create }, { "DSOUND", "DirectSoundCreate8", ds_create },
    { "DSOUND", "ordinal_1", ds_create }, { "DSOUND", "ordinal_11", ds_create },
    { 0, 0, 0 }
};