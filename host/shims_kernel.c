/* KERNEL32.dll: the 136 functions Borderlands2VR.exe imports (files, threads, synchronisation,
 * memory, time, modules, misc), Windows x64 convention. Based on fgm/host/shims_kernel.c, with
 * the x64 structure layouts. Portable C: the same file runs on the Quest. */
#define _FILE_OFFSET_BITS 64
#include "shim.h"
#include "cpu_ext.h"
#include <time.h>
#include <errno.h>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#include <ctype.h>
#include <sched.h>
#include <strings.h>
#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#include <io.h>
#include <malloc.h>
#else
#include <sys/mman.h>
#include <malloc.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#endif

#define S(name) static void shim_KERNEL32_##name(Cpu *c)
#define E(name) { "KERNEL32", #name, shim_KERNEL32_##name }
#define INVALID32 0xffffffffu
#define INVALID_H ((uint64_t)-1)

#ifdef _WIN32
#define fseek64 _fseeki64
#define ftell64 _ftelli64
#else
#define fseek64 fseeko
#define ftell64 ftello
#endif

static void wpath(uint64_t g, char *out, size_t cap) { host_path_w(GP(g), out, cap); }
static const char *caller(Cpu *c) { static __thread char b[24]; snprintf(b, sizeof b, "%llx", (unsigned long long)M8(RSP)); return b; }

/* ================= waitable objects ================= */
enum { W_EVENT, W_MUTEX, W_SEM, W_THREAD };
typedef struct WObj {
    pthread_mutex_t m; pthread_cond_t cv;
    int kind, signaled, manual, count, max, rec;
    pthread_t owner; int owned;
    uint32_t exit_code, tid;
    Cpu *cpu; uint64_t start, arg; int suspended;
    volatile int ltid, nice_set, nice_val;      /* Linux thread id once running; SetThreadPriority's nice */
} WObj;

static WObj *wobj_new(int kind) {
    WObj *o = calloc(1, sizeof *o);
    pthread_mutex_init(&o->m, 0); pthread_cond_init(&o->cv, 0);
    o->kind = kind;
    return o;
}
static int wobj_ready(WObj *o) {
    switch (o->kind) {
    case W_EVENT: case W_THREAD: return o->signaled;
    case W_SEM: return o->count > 0;
    default: return !o->owned || pthread_equal(o->owner, pthread_self());
    }
}
static void wobj_take(WObj *o) {
    switch (o->kind) {
    case W_EVENT: if (!o->manual) o->signaled = 0; break;
    case W_SEM: o->count--; break;
    case W_MUTEX: o->owned = 1; o->owner = pthread_self(); o->rec++; break;
    default: break;
    }
}
/* returns 0 = WAIT_OBJECT_0, 0x102 = WAIT_TIMEOUT */
static uint32_t wobj_wait(WObj *o, uint32_t ms) {
    struct timespec until;
    if (ms != INVALID32) {
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_sec += ms / 1000; until.tv_nsec += (long)(ms % 1000) * 1000000L;
        if (until.tv_nsec >= 1000000000L) { until.tv_sec++; until.tv_nsec -= 1000000000L; }
    }
    pthread_mutex_lock(&o->m);
    while (!wobj_ready(o)) {
        if (ms == INVALID32) pthread_cond_wait(&o->cv, &o->m);
        else if (ms == 0 || pthread_cond_timedwait(&o->cv, &o->m, &until) == ETIMEDOUT) {
            if (!wobj_ready(o)) { pthread_mutex_unlock(&o->m); return 0x102; }
        }
    }
    wobj_take(o);
    pthread_mutex_unlock(&o->m);
    return 0;
}
static WObj *wobj_of(uint64_t h) {
    Handle *x = handle_get(h, 0);
    if (!x) return 0;
    return (x->type == H_EVENT || x->type == H_MUTEX || x->type == H_SEM || x->type == H_THREAD) ? x->p : 0;
}
static void wobj_signal(WObj *o) { pthread_mutex_lock(&o->m); o->signaled = 1; pthread_cond_broadcast(&o->cv); pthread_mutex_unlock(&o->m); }
void guest_event_set(uint64_t h) { WObj *o = wobj_of(h); if (o) wobj_signal(o); }   /* host side (audio callbacks) */

/* CreateEvent(sa, manual, initial, name) */
static uint64_t event_new(int manual, int initial) { WObj *o = wobj_new(W_EVENT); o->manual = manual; o->signaled = initial; return handle_new(H_EVENT, o); }
S(CreateEventA) { RET(event_new((int)ARG(1), (int)ARG(2))); }
S(CreateEventW) { RET(event_new((int)ARG(1), (int)ARG(2))); }
/* OpenEventW(access, inherit, name): only the Oculus runtime's "headset connected" event exists
 * (shims_ovr.c; LibOVR's ovr_Detect waits on it) */
S(OpenEventW) {
    char n[128] = ""; if (ARG(2)) gw_to_utf8(ARGP(2), n, sizeof n);
    if (!strcmp(n, "OculusHMDConnected") && ovr_runtime_on()) RET(event_new(1, 1));   /* the caller closes it */
    g_last_error = 2; RET(0);
}
S(SetEvent) { WObj *o = wobj_of(ARG(0)); if (!o) RET(0); wobj_signal(o); RET(1); }
S(ResetEvent) { WObj *o = wobj_of(ARG(0)); if (o) { pthread_mutex_lock(&o->m); o->signaled = 0; pthread_mutex_unlock(&o->m); } RET(o != 0); }
S(PulseEvent) { WObj *o = wobj_of(ARG(0)); if (!o) RET(0); pthread_mutex_lock(&o->m); o->signaled = 1; pthread_cond_broadcast(&o->cv); pthread_mutex_unlock(&o->m);
                struct timespec t = { 0, 1000000 }; nanosleep(&t, 0); pthread_mutex_lock(&o->m); o->signaled = 0; pthread_mutex_unlock(&o->m); RET(1); }
/* CreateMutexA(sa, initialOwner, name) */
S(CreateMutexA) { WObj *o = wobj_new(W_MUTEX); if (ARG(1)) { o->owned = 1; o->owner = pthread_self(); o->rec = 1; } g_last_error = 0; RET(handle_new(H_MUTEX, o)); }
S(ReleaseMutex) {
    WObj *o = wobj_of(ARG(0)); if (!o) RET(0);
    pthread_mutex_lock(&o->m);
    if (o->rec > 0 && --o->rec == 0) { o->owned = 0; pthread_cond_broadcast(&o->cv); }
    pthread_mutex_unlock(&o->m);
    RET(1);
}
/* CreateSemaphoreA(sa, initial, max, name) */
S(CreateSemaphoreA) { WObj *o = wobj_new(W_SEM); o->count = (int)ARG(1); o->max = (int)ARG(2); RET(handle_new(H_SEM, o)); }
S(ReleaseSemaphore) {
    WObj *o = wobj_of(ARG(0)); if (!o) RET(0);
    pthread_mutex_lock(&o->m);
    if (ARG(2)) M4(ARG(2)) = (uint32_t)o->count;
    o->count += (int)ARG(1); pthread_cond_broadcast(&o->cv);
    pthread_mutex_unlock(&o->m);
    RET(1);
}
/* Wait for any (or all) of n handles (an array of 8-byte HANDLEs). Returns the index of the
 * signaled one (any), 0 (all), or 0x102 on timeout. Polls every millisecond. */
static uint32_t wait_multiple(uint32_t n, uint64_t handles, int all, uint32_t ms) {
    uint64_t end = host_time_ns() + (uint64_t)ms * 1000000ull;
    for (;;) {
        if (all) {
            int ready = 1;
            for (uint32_t i = 0; i < n && ready; i++) {
                WObj *o = wobj_of(M8(handles + 8ull * i)); if (!o) continue;
                pthread_mutex_lock(&o->m); ready = wobj_ready(o); pthread_mutex_unlock(&o->m);
            }
            if (ready) {
                for (uint32_t i = 0; i < n; i++) { WObj *o = wobj_of(M8(handles + 8ull * i)); if (o) { pthread_mutex_lock(&o->m); wobj_take(o); pthread_mutex_unlock(&o->m); } }
                return 0;
            }
        } else {
            for (uint32_t i = 0; i < n; i++) {
                WObj *o = wobj_of(M8(handles + 8ull * i)); if (!o) continue;
                pthread_mutex_lock(&o->m);
                if (wobj_ready(o)) { wobj_take(o); pthread_mutex_unlock(&o->m); return i; }
                pthread_mutex_unlock(&o->m);
            }
        }
        if (ms != INVALID32 && host_time_ns() >= end) return 0x102;
        struct timespec t = { 0, 1000000 }; nanosleep(&t, 0);
    }
}
S(WaitForSingleObject) {
    WObj *o = wobj_of(ARG(0));
    if (!o) { host_log("WaitForSingleObject on unknown handle %llx (from before %s)", (unsigned long long)ARG(0), caller(c)); RET(INVALID32); }
    uint32_t ms = (uint32_t)ARG(1);
    if (ms >= 5000 && ms != 0xffffffffu) { static int n; if (n++ < 20) host_log("long wait %u ms (from before %s)", ms, caller(c)); }
    uint32_t r = wobj_wait(o, ms);
    if (ms >= 5000 && ms != 0xffffffffu && r) { static int n; if (n++ < 20) host_log("long wait %u ms timed out (from before %s)", ms, caller(c)); }
    RET(r);
}
S(WaitForMultipleObjectsEx) { RET(wait_multiple((uint32_t)ARG(0), ARG(1), (int)ARG(2), (uint32_t)ARG(3))); }
static void sleep_ms(uint32_t ms) { if (ms) { struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L }; nanosleep(&t, 0); } else sched_yield(); }
S(Sleep) { sleep_ms((uint32_t)ARG(0)); RET(0); }
S(SleepEx) { sleep_ms((uint32_t)ARG(0)); RET(0); }

/* ---- critical sections (x64 CRITICAL_SECTION is 40 bytes): the struct's first dword holds an
 * index into this table ---- */
#define MAXCS 65536
static pthread_mutex_t *cs_tab[MAXCS];
static pthread_mutex_t cs_tab_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t *cs_get(uint64_t g) {
    uint32_t i = M4(g);
    if (i >= 1 && i < MAXCS && cs_tab[i]) return cs_tab[i];
    pthread_mutex_lock(&cs_tab_mx);
    i = M4(g);
    if (!(i >= 1 && i < MAXCS && cs_tab[i])) {
        static uint32_t next = 1;
        for (uint32_t k = 0; k < MAXCS && cs_tab[next]; k++) next = next + 1 < MAXCS ? next + 1 : 1;
        i = next;
        if (cs_tab[i]) host_fatal("too many critical sections");
        pthread_mutexattr_t at; pthread_mutexattr_init(&at); pthread_mutexattr_settype(&at, PTHREAD_MUTEX_RECURSIVE);
        cs_tab[i] = malloc(sizeof(pthread_mutex_t)); pthread_mutex_init(cs_tab[i], &at);
        M4(g) = i;
    }
    pthread_mutex_unlock(&cs_tab_mx);
    return cs_tab[i];
}
S(InitializeCriticalSection) { memset(ARGP(0), 0, 40); cs_get(ARG(0)); RET(0); }
S(SetCriticalSectionSpinCount) { RET(0); }
S(DeleteCriticalSection) {
    uint32_t i = M4(ARG(0));
    pthread_mutex_lock(&cs_tab_mx);
    if (i >= 1 && i < MAXCS && cs_tab[i]) { pthread_mutex_destroy(cs_tab[i]); free(cs_tab[i]); cs_tab[i] = 0; M4(ARG(0)) = 0; }
    pthread_mutex_unlock(&cs_tab_mx);
    RET(0);
}
S(EnterCriticalSection) { pthread_mutex_lock(cs_get(ARG(0))); RET(0); }
S(TryEnterCriticalSection) { RET(pthread_mutex_trylock(cs_get(ARG(0))) == 0); }
S(LeaveCriticalSection) { pthread_mutex_unlock(cs_get(ARG(0))); RET(0); }

/* ================= threads ================= */
static __thread uint32_t cur_tid = 1;
static __thread WObj *cur_thread;            /* the thread object of this thread (DuplicateHandle) */
#define NTLS 1088
/* the values live in the Cpu (rt/cpu_ext.h): __thread costs a resolver call per access on Android */
static uint8_t tls_used[NTLS];
/* Windows' TlsFree clears the slot in every thread: a slot reused by a later TlsAlloc must read 0,
 * not the old owner's pointer (PhysX's profiler zones freed and reallocated -> use after free).
 * Each free bumps the slot's generation; a value set under an older generation reads as 0. */
static uint32_t tls_gen[NTLS];
_Static_assert(NTLS == CPU_EXT_NTLS, "cpu_ext.h NTLS");
static uint64_t tls_get(Cpu *c, uint32_t i) { CpuExt *e = cpu_ext(c); return i < NTLS && e->tls_vgen[i] == __atomic_load_n(&tls_gen[i], __ATOMIC_ACQUIRE) ? e->tls_vals[i] : 0; }
static int tls_set(Cpu *c, uint32_t i, uint64_t v) { if (i >= NTLS) return 0; CpuExt *e = cpu_ext(c); e->tls_vals[i] = v; e->tls_vgen[i] = __atomic_load_n(&tls_gen[i], __ATOMIC_ACQUIRE); return 1; }
static void tls_free(uint32_t i) { if (i < NTLS) { __atomic_add_fetch(&tls_gen[i], 1, __ATOMIC_RELEASE); __atomic_store_n(&tls_used[i], 0, __ATOMIC_RELEASE); } }
static uint32_t next_tid = 2;
static int ltid_of[4096];                    /* Windows thread id -> Linux thread id */
uint32_t host_tid(void) { return cur_tid; }   /* message queues in shims_user.c are per thread */

static void *thread_main(void *p) {
    WObj *o = p;
    Cpu *c = o->cpu;
    cur_tid = o->tid; cur_thread = o; c->tid = o->tid;
    pthread_mutex_lock(&o->m);
    while (o->suspended) pthread_cond_wait(&o->cv, &o->m);
#if !defined(_WIN32)
    o->ltid = (int)syscall(SYS_gettid);
    if (o->tid < 4096) ltid_of[o->tid] = o->ltid;
    if (o->nice_set) setpriority(PRIO_PROCESS, (id_t)o->ltid, o->nice_val);
#endif
    pthread_mutex_unlock(&o->m);
    uint64_t args[1] = { o->arg };
    cpu_call(c, o->start, 1, args);
    host_log("thread t%u (start %llx) ended, exit code %u", c->tid, (unsigned long long)o->start, (uint32_t)RAX);
    pthread_mutex_lock(&o->m);
    o->exit_code = (uint32_t)RAX; o->signaled = 1; pthread_cond_broadcast(&o->cv);
    pthread_mutex_unlock(&o->m);
    return 0;
}
/* CreateThread(sa, stack, start, param, flags, tid*) */
S(CreateThread) {
    uint64_t stack = ARG(1), start = ARG(2), arg = ARG(3); uint32_t flags = (uint32_t)ARG(4); uint64_t tid_out = ARG(5);
    WObj *o = wobj_new(W_THREAD);
    if (stack < (1u << 20)) stack = 1u << 20;
    o->cpu = cpu_new((stack + 0xffffu) & ~0xffffull);
    o->start = start; o->arg = arg; o->suspended = (flags & 4) != 0;
    o->tid = __sync_fetch_and_add(&next_tid, 1);
    if (tid_out) M4(tid_out) = o->tid;
    uint64_t h = handle_new(H_THREAD, o);
    pthread_t t;
    pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setstacksize(&at, 64u << 20);   /* host stack: translated calls nest deeply */
    if (pthread_create(&t, &at, thread_main, o)) host_fatal("cannot create thread");
    pthread_detach(t);
    host_log("thread created: t%u start %llx arg %llx flags %x", o->cpu->tid, (unsigned long long)start, (unsigned long long)arg, flags);
    RET(h);
}
S(ResumeThread) {
    WObj *o = wobj_of(ARG(0)); if (!o) RET(INVALID32);
    pthread_mutex_lock(&o->m); int was = o->suspended; o->suspended = 0; pthread_cond_broadcast(&o->cv); pthread_mutex_unlock(&o->m);
    RET(was);
}
S(SuspendThread) { host_log("SuspendThread ignored (from before %s)", caller(c)); RET(0); }
S(TerminateThread) { host_log("TerminateThread ignored (from before %s)", caller(c)); RET(1); }
/* SetThreadPriority(h, prio): on Linux a nice value per thread (Wwise raises its audio threads;
 * without it they starve behind the game's busy threads and the sound underruns) */
S(SetThreadPriority) {
#if !defined(_WIN32)
    int p = (int)(int32_t)ARG(1);
    int nv = p <= -15 ? 19 : p == -2 ? 10 : p == -1 ? 5 : p == 0 ? 0 : p == 1 ? -4 : p == 2 ? -8 : p >= 15 ? -16 : 0;
    WObj *o = ARG(0) == (uint64_t)-2 ? cur_thread : wobj_of(ARG(0));
    int r = 0, lt = 0;
    if (ARG(0) == (uint64_t)-2 && !o) { lt = (int)syscall(SYS_gettid); r = setpriority(PRIO_PROCESS, (id_t)lt, nv); }
    else if (o) {
        pthread_mutex_lock(&o->m);
        o->nice_set = 1; o->nice_val = nv; lt = o->ltid;
        if (lt) r = setpriority(PRIO_PROCESS, (id_t)lt, nv);
        pthread_mutex_unlock(&o->m);
    }
    { static int n; if (n++ < 30) host_log("SetThreadPriority %d -> nice %d (tid %d)%s", p, nv, lt, r ? " FAILED" : ""); }
#endif
    RET(1);
}
S(SetThreadAffinityMask) { RET(1); }
S(SetThreadIdealProcessor) { RET(0); }
#define PSEUDO_THREAD  ((uint64_t)-2)
#define PSEUDO_PROCESS ((uint64_t)-1)
S(GetCurrentThread) { RET(PSEUDO_THREAD); }
S(GetCurrentThreadId) { RET(c->tid); }      /* == cur_tid (thread_main, main.c, xaudio2.c set it) */
S(GetCurrentProcess) { RET(PSEUDO_PROCESS); }
S(GetCurrentProcessId) { RET(4242); }
S(GetProcessId) { RET(ARG(0) == PSEUDO_PROCESS ? 4242 : 0); }
/* DuplicateHandle(srcProc, src, dstProc, dst*, access, inherit, options): the game turns
 * GetCurrentThread() into a real handle of its own thread */
S(DuplicateHandle) {
    uint64_t src = ARG(1), out = ARG(3);
    if (src == PSEUDO_THREAD) {
        if (!cur_thread) { cur_thread = wobj_new(W_THREAD); cur_thread->tid = cur_tid; }
        if (out) M8(out) = handle_new(H_THREAD, cur_thread);
        RET(1);
    }
    Handle *x = handle_get(src, 0);
    if (!x) { g_last_error = 6; RET(0); }
    if (out) M8(out) = handle_new(x->type == H_FILE ? H_MISC : x->type, x->p);
    RET(1);
}
S(TlsAlloc) { for (uint32_t i = 1; i < NTLS; i++) if (!__sync_lock_test_and_set(&tls_used[i], 1)) RET(i); RET(INVALID32); }
/* Windows clears the last error here; nothing in the game reads it after a TlsGetValue, and the
 * write was a thread-local access on the hottest shim, so it is left as it was */
S(TlsGetValue) { RET(tls_get(c, (uint32_t)ARG(0))); }
S(TlsSetValue) { RET(tls_set(c, (uint32_t)ARG(0), ARG(1))); }

/* ================= processes (the game can start helper programs: refused) ================= */
S(CreateProcessW) { char t[600] = ""; if (ARG(1)) gw_to_utf8(ARGP(1), t, sizeof t); else if (ARG(0)) gw_to_utf8(ARGP(0), t, sizeof t);
                    host_log("CreateProcessW(%s) refused", t); g_last_error = 2; RET(0); }
S(OpenProcess) { g_last_error = 87; RET(0); }
S(GetExitCodeProcess) { if (ARG(1)) M4(ARG(1)) = 0; RET(1); }
S(CreatePipe) { g_last_error = 5; RET(0); }
S(ExitProcess) { host_log("game called ExitProcess(%u)", (unsigned)ARG(0)); exit((int)ARG(0)); }
S(TerminateProcess) { host_log("game called TerminateProcess(%u)", (unsigned)ARG(1)); exit((int)ARG(1)); }

/* ================= files ================= */
typedef struct { FILE *f; char path[1100]; int console; int movie; int written; } HFile;
/* set by the Quest host (android_main.c): told when the game has written and closed an .ini */
void (*host_ini_written)(const char *path);
/* movie files (.bik, not the loading screen's) open now: A on the right controller skips them
 * (BL2VR_SKIP_MOVIES, shims_ext.c XInputGetState) */
int g_movies_open;
static uint64_t h_stdout, h_stderr, h_stdin;
static void std_handles(void) {
    if (h_stdout) return;
    HFile *o = calloc(1, sizeof *o); o->f = stdout; o->console = 1; h_stdout = handle_new(H_FILE, o);
    HFile *e = calloc(1, sizeof *e); e->f = stderr; e->console = 1; h_stderr = handle_new(H_FILE, e);
    HFile *i = calloc(1, sizeof *i); i->f = stdin; i->console = 1; h_stdin = handle_new(H_FILE, i);
}
static int log_files = -1;
/* file logging (BL2VR_LOG_FILES) starts at the first scripted button press */
volatile int g_log_files_now;
/* BL2VR_PROF_IO=1: from the first scripted press on, every 5 s the time spent in file calls */
enum { P_OPEN, P_READ, P_FIND, P_ATTR, P_N };
static uint64_t prof_ns[P_N], prof_n[P_N], prof_bytes, prof_last;
static pthread_mutex_t prof_mx = PTHREAD_MUTEX_INITIALIZER;
static void prof_add(int k, uint64_t t0, uint64_t bytes) {
    static int on = -1; if (on < 0) on = getenv("BL2VR_PROF_IO") != 0;
    if (!on || !g_log_files_now) return;
    uint64_t now = host_time_ns();
    pthread_mutex_lock(&prof_mx);
    prof_ns[k] += now - t0; prof_n[k]++; prof_bytes += bytes;
    if (!prof_last) prof_last = now;
    if (now - prof_last > 5000000000ull) {
        host_log("io 5s: open %llu (%.0f ms) read %llu (%.0f ms, %.1f MB) find %llu (%.0f ms) attr %llu (%.0f ms)",
                 (unsigned long long)prof_n[0], prof_ns[0] / 1e6, (unsigned long long)prof_n[1], prof_ns[1] / 1e6, prof_bytes / 1048576.0,
                 (unsigned long long)prof_n[2], prof_ns[2] / 1e6, (unsigned long long)prof_n[3], prof_ns[3] / 1e6);
        memset(prof_ns, 0, sizeof prof_ns); memset(prof_n, 0, sizeof prof_n); prof_bytes = 0; prof_last = now;
    }
    pthread_mutex_unlock(&prof_mx);
}
static int copy_file(const char *a, const char *b) {
    FILE *in = fopen(a, "rb"); if (!in) return 0;
    FILE *out = fopen(b, "wb"); if (!out) { fclose(in); return 0; }
    char buf[65536]; size_t n;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) fwrite(buf, 1, n, out);
    fclose(in); fclose(out); return 1;
}
static uint64_t file_create(char *hp, size_t cap, uint32_t access, uint32_t disp) {
    /* disp: 1 CREATE_NEW, 2 CREATE_ALWAYS, 3 OPEN_EXISTING, 4 OPEN_ALWAYS, 5 TRUNCATE_EXISTING */
    FILE *f = 0;
    int write = (access & 0x40000000u) != 0;
    struct stat st;
    if (write || disp == 1 || disp == 2 || disp == 5) {
        char orig[1100]; snprintf(orig, sizeof orig, "%s", hp);
        host_write_path(hp, cap);
        /* a game file opened for update: copy it into the overlay first */
        if (strcmp(orig, hp) && (disp == 3 || disp == 4) && stat(hp, &st) && !stat(orig, &st) && !S_ISDIR(st.st_mode))
            copy_file(orig, hp);
    }
    if (!write && (disp == 3 || disp == 5) && host_game_file_absent(hp)) { g_last_error = 2; return INVALID_H; }
    int exists = stat(hp, &st) == 0;
    if (exists && S_ISDIR(st.st_mode)) { g_last_error = 5; return INVALID_H; }
    if (!exists && (write || disp == 1 || disp == 2 || disp == 4)) {       /* make the folder */
        char dir[1100]; snprintf(dir, sizeof dir, "%s", hp); char *s = strrchr(dir, '/'); if (s) { *s = 0; host_mkdirs(dir); }
    }
    if (disp == 3 || disp == 5) { if (!exists) { g_last_error = 2; return INVALID_H; } f = fopen(hp, disp == 5 ? "w+b" : write ? "r+b" : "rb"); }
    else if (disp == 1) { if (exists) { g_last_error = 80; return INVALID_H; } f = fopen(hp, "w+b"); }
    else if (disp == 2) f = fopen(hp, "w+b");
    else f = fopen(hp, exists ? (write ? "r+b" : "rb") : "w+b");
    if (!f) { g_last_error = errno == ENOENT ? 3 : 5; return INVALID_H; }
    HFile *h = calloc(1, sizeof *h); h->f = f; snprintf(h->path, sizeof h->path, "%s", hp); h->written = write;
    { size_t L = strlen(hp); if (L > 4 && !strcasecmp(hp + L - 4, ".bik")) {
        const char *base = strrchr(hp, '/'); base = base ? base + 1 : hp;
        if (strncasecmp(base, "Loading", 7)) { h->movie = 1; __atomic_add_fetch(&g_movies_open, 1, __ATOMIC_SEQ_CST); }
        host_log("movie opened: %s", hp);
    } }
    g_last_error = (exists && (disp == 2 || disp == 4)) ? 183 : 0;
    return handle_new(H_FILE, h);
}
/* CreateFileW(name, access, share, sa, disposition, flags, template) */
S(CreateFileW) {
    uint64_t pt0 = host_time_ns();
    char hp[1100]; wpath(ARG(0), hp, sizeof hp);
    uint64_t h = file_create(hp, sizeof hp, (uint32_t)ARG(1), (uint32_t)ARG(4));
    if (log_files < 0) log_files = getenv("BL2VR_LOG_FILES") != 0;
    if (log_files > 0 && g_log_files_now) host_log("[%.2f] open %s %s -> %s", host_time_ns() / 1e9, (ARG(1) & 0x40000000u) ? "w" : "r", hp, h == INVALID_H ? "FAILED" : "ok");
    prof_add(P_OPEN, pt0, 0);
    RET(h);
}
static HFile *hfile(uint64_t h) { Handle *x = handle_get(h, H_FILE); return x ? x->p : 0; }
static FILE *fh(uint64_t h) { HFile *f = hfile(h); return f ? f->f : 0; }
S(CloseHandle) {
    Handle *x = handle_get(ARG(0), 0);
    if (!x) RET(0);
    if (x->type == H_FILE) { HFile *f = x->p; if (f->movie) __atomic_sub_fetch(&g_movies_open, 1, __ATOMIC_SEQ_CST); if (!f->console) fclose(f->f);
        if (f->written && host_ini_written) { size_t L = strlen(f->path); if (L > 4 && !strcasecmp(f->path + L - 4, ".ini")) host_ini_written(f->path); }
        free(f); }
    else if (x->type == H_FIND) { /* FindClose's job */ }
    /* events / threads: the object stays alive, other threads may still wait on it */
    if (x->type == H_FILE || x->type == H_MAPPING || x->type == H_MISC) handle_free(ARG(0));
    else if (x->type == H_EVENT || x->type == H_MUTEX || x->type == H_SEM || x->type == H_THREAD) handle_free(ARG(0));
    RET(1);
}
/* OVERLAPPED (x64): Internal 0, InternalHigh 8, Offset 16, OffsetHigh 20, hEvent 24.
 * Overlapped I/O is done at once; the event is set so the game's wait returns immediately. */
static void ov_done(uint64_t ov, uint32_t n) {
    M8(ov) = 0; M8(ov + 8) = n;
    WObj *o = M8(ov + 24) ? wobj_of(M8(ov + 24)) : 0;
    if (o) wobj_signal(o);
}
/* ReadFile(h, buf, n, nread*, ov*) */
S(ReadFile) {
    uint64_t pt0 = host_time_ns();
    FILE *f = fh(ARG(0)); uint64_t ov = ARG(4);
    if (!f) { g_last_error = 6; RET(0); }
    if (ov) fseek64(f, (int64_t)(M4(ov + 16) | (uint64_t)M4(ov + 20) << 32), SEEK_SET);
    uint32_t n = (uint32_t)fread(ARGP(1), 1, (uint32_t)ARG(2), f);
    if (ARG(3)) M4(ARG(3)) = n;
    if (log_files > 0) { static int k; HFile *hf = hfile(ARG(0));
        if (hf && strstr(hf->path, "Audio_") && k++ < 40)
            host_log("read %s at %llx: %u of %u%s", strrchr(hf->path, '/') + 1, (unsigned long long)(ov ? (M4(ov + 16) | (uint64_t)M4(ov + 20) << 32) : 0), n, (uint32_t)ARG(2), ov ? " (overlapped)" : ""); }
    /* BL2VR_LOG_AUDIO=1: every read of the streamed sound package (not the voice one), with the
     * time - which sounds play when (tools find the launcher's menu music with it) */
    { static int la = -1; if (la < 0) la = getenv("BL2VR_LOG_AUDIO") != 0;
      HFile *hf; if (la && (hf = hfile(ARG(0))) && strstr(hf->path, "CookedPCConsole/Audio_Streaming.pck"))
        host_log("[%.2f] audio read at %llx: %u", host_time_ns() / 1e9,
                 (unsigned long long)(ov ? (M4(ov + 16) | (uint64_t)M4(ov + 20) << 32) : (uint64_t)ftello(f) - n), n); }
    if (ov) ov_done(ov, n);
    prof_add(P_READ, pt0, n);
    RET(1);
}
S(WriteFile) {
    HFile *hf = hfile(ARG(0)); uint64_t ov = ARG(4);
    if (!hf) { g_last_error = 6; RET(0); }
    if (ov) fseek64(hf->f, (int64_t)(M4(ov + 16) | (uint64_t)M4(ov + 20) << 32), SEEK_SET);
    uint32_t n = (uint32_t)fwrite(ARGP(1), 1, (uint32_t)ARG(2), hf->f);
    fflush(hf->f);
    if (ARG(3)) M4(ARG(3)) = n;
    if (ov) ov_done(ov, n);
    RET(1);
}
S(FlushFileBuffers) { FILE *f = fh(ARG(0)); if (f) fflush(f); RET(f != 0); }
static int64_t file_size(FILE *f) { int64_t p = ftell64(f); fseek64(f, 0, SEEK_END); int64_t n = ftell64(f); fseek64(f, p, SEEK_SET); return n; }
S(GetFileSize) { FILE *f = fh(ARG(0)); if (!f) RET(INVALID32); int64_t n = file_size(f); if (ARG(1)) M4(ARG(1)) = (uint32_t)(n >> 32); RET((uint32_t)n); }
S(GetFileSizeEx) { FILE *f = fh(ARG(0)); if (!f) RET(0); M8(ARG(1)) = (uint64_t)file_size(f); RET(1); }
/* SetFilePointer(h, low, high*, method) */
S(SetFilePointer) {
    FILE *f = fh(ARG(0)); if (!f) RET(INVALID32);
    int64_t off = ARG(2) ? (int64_t)((uint32_t)ARG(1) | (uint64_t)M4(ARG(2)) << 32) : (int64_t)(int32_t)ARG(1);
    fseek64(f, off, ARG(3) == 0 ? SEEK_SET : ARG(3) == 1 ? SEEK_CUR : SEEK_END);
    int64_t p = ftell64(f);
    if (ARG(2)) M4(ARG(2)) = (uint32_t)(p >> 32);
    g_last_error = 0;
    RET((uint32_t)p);
}
static uint64_t filetime_of(time_t t) { return ((uint64_t)t + 11644473600ull) * 10000000ull; }
S(GetFileTime) {
    HFile *h = hfile(ARG(0)); struct stat st;
    if (!h || stat(h->path, &st)) RET(0);
    uint64_t ft = filetime_of(st.st_mtime);
    if (ARG(1)) M8(ARG(1)) = ft;
    if (ARG(2)) M8(ARG(2)) = ft;
    if (ARG(3)) M8(ARG(3)) = ft;
    RET(1);
}
static uint32_t attrs_of(const char *hp) { struct stat st; if (stat(hp, &st)) return INVALID32; return S_ISDIR(st.st_mode) ? 0x10 : 0x80; }
S(GetFileAttributesW) {
    uint64_t pt0 = host_time_ns();
    char hp[1100]; wpath(ARG(0), hp, sizeof hp); uint32_t a = attrs_of(hp); if (a == INVALID32) g_last_error = 2;
    if (g_log_files_now && getenv("BL2VR_LOG_FILES")) host_log("attrs %s -> %x", hp, a);
    prof_add(P_ATTR, pt0, 0);
    RET(a);
}
S(SetFileAttributesW) { char hp[1100]; wpath(ARG(0), hp, sizeof hp); if (host_game_rel(hp)) RET(attrs_of(hp) != INVALID32); host_check_write(hp); RET(attrs_of(hp) != INVALID32); }
static int make_dir(const char *hp) {
#ifdef _WIN32
    return _mkdir(hp);
#else
    return mkdir(hp, 0775);
#endif
}
S(CreateDirectoryW) {
    char hp[1100]; wpath(ARG(0), hp, sizeof hp);
    host_write_path(hp, sizeof hp);
    int r = make_dir(hp);
    if (r) g_last_error = errno == EEXIST ? 183 : 3;
    RET(r == 0);
}
S(RemoveDirectoryW) { char hp[1100]; wpath(ARG(0), hp, sizeof hp); host_write_path(hp, sizeof hp); RET(rmdir(hp) == 0); }
S(DeleteFileW) { char hp[1100]; wpath(ARG(0), hp, sizeof hp); host_write_path(hp, sizeof hp); int r = remove(hp); if (r) g_last_error = 2; RET(r == 0); }
S(MoveFileW) {
    char a[1100], b[1100]; wpath(ARG(0), a, sizeof a); wpath(ARG(1), b, sizeof b);
    host_write_path(a, sizeof a); host_write_path(b, sizeof b);
    int r = rename(a, b); if (r) g_last_error = 2; RET(r == 0);
}
/* CopyFileW(from, to, failIfExists) */
S(CopyFileW) {
    char a[1100], b[1100]; wpath(ARG(0), a, sizeof a); wpath(ARG(1), b, sizeof b);
    host_write_path(b, sizeof b);
    struct stat st; if (ARG(2) && !stat(b, &st)) { g_last_error = 80; RET(0); }
    FILE *in = fopen(a, "rb"); if (!in) { g_last_error = 2; RET(0); }
    FILE *out = fopen(b, "wb"); if (!out) { fclose(in); g_last_error = 5; RET(0); }
    char buf[65536]; size_t n;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) fwrite(buf, 1, n, out);
    fclose(in); fclose(out); RET(1);
}
/* FindFirstFileW: pattern = folder + "\" + name with * and ?. WIN32_FIND_DATAW: attrs 0,
 * times 4/12/20, size high 28, low 32, reserved 36/40, name 44 (260 wchar), alt name 564 */
typedef struct { DIR *d; char dir[1100]; char pat[260]; } Find;
static int wild(const char *p, const char *s) {
    if (!*p) return !*s;
    if (*p == '*') { for (;; s++) { if (wild(p + 1, s)) return 1; if (!*s) return 0; } }
    if (!*s) return 0;
    if (*p == '?' || tolower((unsigned char)*p) == tolower((unsigned char)*s)) return wild(p + 1, s + 1);
    return 0;
}
static int find_next(Find *fd, uint64_t out) {
    struct dirent *e;
    while ((e = readdir(fd->d))) {
        if (!wild(fd->pat, e->d_name) && strcmp(fd->pat, "*.*") != 0) continue;
        char full[1400]; snprintf(full, sizeof full, "%s/%s", fd->dir, e->d_name);
        struct stat st; if (stat(full, &st)) continue;
        memset(GP(out), 0, 592);
        M4(out) = S_ISDIR(st.st_mode) ? 0x10 : 0x80;
        M8(out + 4) = M8(out + 12) = M8(out + 20) = filetime_of(st.st_mtime);
        M4(out + 28) = (uint32_t)((uint64_t)st.st_size >> 32); M4(out + 32) = (uint32_t)st.st_size;
        utf8_to_gw(e->d_name, GP(out + 44), 260);
        return 1;
    }
    return 0;
}
S(FindFirstFileW) {
    uint64_t pt0 = host_time_ns();
    char hp[1100]; wpath(ARG(0), hp, sizeof hp);
    Find *fd = calloc(1, sizeof *fd);
    const char *slash = strrchr(hp, '/');
    if (slash) { snprintf(fd->dir, sizeof fd->dir, "%.*s", (int)(slash - hp), hp); snprintf(fd->pat, sizeof fd->pat, "%s", slash + 1); }
    else { snprintf(fd->dir, sizeof fd->dir, "."); snprintf(fd->pat, sizeof fd->pat, "%s", hp); }
    fd->d = opendir(fd->dir);
    int ok = fd->d && find_next(fd, ARG(1));
    prof_add(P_FIND, pt0, 0);
    if (g_log_files_now && getenv("BL2VR_LOG_FILES")) host_log("[%.2f] find %s -> %s", host_time_ns() / 1e9, hp, ok ? "found" : "none");
    if (!ok) { if (fd->d) closedir(fd->d); free(fd); g_last_error = 2; RET(INVALID_H); }
    RET(handle_new(H_FIND, fd));
}
S(FindNextFileW) { uint64_t pt0 = host_time_ns(); Handle *x = handle_get(ARG(0), H_FIND); int ok = x && find_next(x->p, ARG(1)); prof_add(P_FIND, pt0, 0); if (!ok) { g_last_error = 18; RET(0); } RET(1); }
S(FindClose) { Handle *x = handle_get(ARG(0), H_FIND); if (x) { Find *fd = x->p; closedir(fd->d); free(fd); handle_free(ARG(0)); } RET(1); }

/* the game believes it lives at C:\BL2VR (shimutil.c host_path maps that back) */
static const char exe_path[] = "C:\\BL2VR\\Binaries\\Win64\\Borderlands2VR.exe";
static const char exe_dir[] = "C:\\BL2VR\\Binaries\\Win64";
static uint32_t put_w(uint64_t dst, uint32_t cap, const char *s) {   /* returns chars written, or the size needed */
    uint32_t n = (uint32_t)strlen(s);
    if (n + 1 > cap) return n + 1;
    utf8_to_gw(s, GP(dst), cap); return n;
}
/* GetFullPathNameW(name, cap, buf, filepart*) */
S(GetFullPathNameW) {
    char in[1024], full[1100]; gw_to_utf8(ARGP(0), in, sizeof in);
    if ((isalpha((unsigned char)in[0]) && in[1] == ':') || (in[0] == '\\' && in[1] == '\\')) snprintf(full, sizeof full, "%s", in);
    else snprintf(full, sizeof full, "%s\\%s", exe_dir, in);
    for (char *p = full; *p; p++) if (*p == '/') *p = '\\';
    uint32_t r = put_w(ARG(2), (uint32_t)ARG(1), full);
    if (r <= (uint32_t)ARG(1) && r == strlen(full) && ARG(3)) {
        gwchar *b = ARGP(2), *last = b; for (gwchar *p = b; *p; p++) if (*p == '\\') last = p + 1;
        M8(ARG(3)) = GA(last);
    }
    RET(r);
}
/* SearchPathW(path, file, ext, cap, buf, filepart*): only plain file names next to the exe */
S(SearchPathW) {
    char f[600], hp[1100], g[1100]; gw_to_utf8(ARGP(1), f, sizeof f);
    snprintf(g, sizeof g, "%s\\%s", exe_dir, f); host_path(g, hp, sizeof hp);
    if (attrs_of(hp) == INVALID32) { g_last_error = 2; RET(0); }
    RET(put_w(ARG(4), (uint32_t)ARG(3), g));
}
S(SetCurrentDirectoryW) { char t[600]; gw_to_utf8(ARGP(0), t, sizeof t); host_log("SetCurrentDirectoryW(%s) (ignored: the working folder stays Binaries\\Win64)", t); RET(1); }
S(GetModuleFileNameW) { uint32_t cap = (uint32_t)ARG(2); uint32_t n = (uint32_t)strlen(exe_path); if (cap == 0) RET(0);
                        char t[sizeof exe_path]; snprintf(t, sizeof t, "%s", exe_path); if (n + 1 > cap) t[cap - 1] = 0;
                        utf8_to_gw(t, ARGP(1), cap); RET(n + 1 > cap ? cap : n); }
S(GetTempPathW) { char t[1100]; snprintf(t, sizeof t, "C:\\BL2VR\\Temp\\"); uint32_t r = put_w(ARG(1), (uint32_t)ARG(0), t); RET(r); }
S(SetDllDirectoryW) { RET(1); }

/* ================= memory ================= */
#ifndef _WIN32
/* VirtualAlloc on the Quest: reserve = PROT_NONE mapping, commit = mprotect (zero pages) */
typedef struct { uint64_t base, size; } Resv;
static Resv resv[4096]; static int nresv;
static pthread_mutex_t resv_mx = PTHREAD_MUTEX_INITIALIZER;
#endif
/* VirtualAlloc(addr, size, type, protect) */
S(VirtualAlloc) {
    uint64_t addr = ARG(0), size = ARG(1); uint32_t type = (uint32_t)ARG(2);
#ifdef _WIN32
    void *p = VirtualAlloc((void *)(uintptr_t)addr, (SIZE_T)size, type, PAGE_READWRITE);
    if (!p) g_last_error = GetLastError();
    RET(GA(p));
#else
    uint64_t sz = (size + 0xfff) & ~0xfffull;
    if (!addr) {
        void *p = mmap(0, (size_t)sz, (type & 0x1000) ? PROT_READ | PROT_WRITE : PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) { g_last_error = 8; RET(0); }
        pthread_mutex_lock(&resv_mx); if (nresv < 4096) { resv[nresv].base = GA(p); resv[nresv].size = sz; nresv++; } pthread_mutex_unlock(&resv_mx);
        RET(GA(p));
    }
    uint64_t lo = addr & ~0xfffull, hi = (addr + size + 0xfff) & ~0xfffull;
    if (type & 0x1000) { if (mprotect(GP(lo), (size_t)(hi - lo), PROT_READ | PROT_WRITE)) { g_last_error = 487; RET(0); } }
    RET(lo);
#endif
}
/* VirtualFree(addr, size, type): MEM_DECOMMIT 0x4000, MEM_RELEASE 0x8000 */
S(VirtualFree) {
#ifdef _WIN32
    RET(VirtualFree(ARGP(0), (SIZE_T)ARG(1), (DWORD)ARG(2)) != 0);
#else
    uint64_t a = ARG(0);
    if (ARG(2) & 0x8000) {
        pthread_mutex_lock(&resv_mx);
        for (int i = 0; i < nresv; i++) if (resv[i].base == a) { munmap(GP(a), (size_t)resv[i].size); resv[i] = resv[--nresv]; break; }
        pthread_mutex_unlock(&resv_mx);
    } else {
        uint64_t lo = a & ~0xfffull, hi = (a + ARG(1) + 0xfff) & ~0xfffull;
        madvise(GP(lo), (size_t)(hi - lo), MADV_DONTNEED); mprotect(GP(lo), (size_t)(hi - lo), PROT_NONE);
    }
    RET(1);
#endif
}
#define PROCESS_HEAP 0x00110000ull
S(GetProcessHeap) { RET(PROCESS_HEAP); }
/* HeapAlloc(heap, flags, size): HEAP_ZERO_MEMORY 8 */
S(HeapAlloc) { uint64_t n = ARG(2) ? ARG(2) : 1; void *p = (ARG(1) & 8) ? calloc(1, n) : malloc(n); RET(GA(p)); }
S(HeapFree) { free(ARGP(2)); RET(1); }
/* GlobalAlloc / LocalAlloc: GMEM_MOVEABLE handles are plain pointers here (Lock returns them) */
S(GlobalAlloc) { uint64_t n = ARG(1) ? ARG(1) : 1; RET(GA((ARG(0) & 0x40) ? calloc(1, n) : malloc(n))); }
S(GlobalLock) { RET(ARG(0)); }
S(GlobalUnlock) { RET(1); }
S(LocalAlloc) { uint64_t n = ARG(1) ? ARG(1) : 1; RET(GA((ARG(0) & 0x40) ? calloc(1, n) : malloc(n))); }
/* MEMORYSTATUSEX: length 0, load 4, total phys 8, avail phys 16, total page 24, avail page 32,
 * total virtual 40, avail virtual 48, ext 56. The Quest 2 numbers: 6 GB, ~3.5 GB for the app. */
S(GlobalMemoryStatusEx) {
    uint64_t o = ARG(0); M4(o + 4) = 30;
    M8(o + 8) = 6ull << 30; M8(o + 16) = 3584ull << 20; M8(o + 24) = 8ull << 30; M8(o + 32) = 4ull << 30;
    M8(o + 40) = 128ull << 40; M8(o + 48) = 127ull << 40; M8(o + 56) = 0;
    RET(1);
}
/* SYSTEM_INFO (x64): arch 0 (AMD64 = 9), page size 4, min app address 8, max 16, active
 * processor mask 24, number of processors 32, processor type 36, granularity 40, level 44,
 * revision 46. Four cores, like the Quest's big cores the game can use. */
S(GetSystemInfo) {
    uint8_t *o = ARGP(0); memset(o, 0, 48);
    *(uint16_t *)o = 9; *(uint32_t *)(o + 4) = 0x1000; *(uint64_t *)(o + 8) = 0x10000; *(uint64_t *)(o + 16) = 0x7ffffffeffffull;
    *(uint64_t *)(o + 24) = 0xf; *(uint32_t *)(o + 32) = 4; *(uint32_t *)(o + 36) = 8664; *(uint32_t *)(o + 40) = 0x10000;
    *(uint16_t *)(o + 44) = 6; *(uint16_t *)(o + 46) = 0x3c03;
    RET(0);
}

/* ================= time ================= */
S(QueryPerformanceFrequency) { M8(ARG(0)) = 10000000ull; RET(1); }
S(QueryPerformanceCounter) { M8(ARG(0)) = host_time_ns() / 100; RET(1); }
S(GetTickCount) { RET((uint32_t)(host_time_ns() / 1000000)); }
S(GetSystemTimeAsFileTime) { M8(ARG(0)) = (host_wall_ms() + 11644473600000ull) * 10000ull; RET(0); }
static void put_systemtime(uint64_t o, time_t t, int ms, int local) {
    struct tm tmv, *tm = &tmv;
#ifdef _WIN32
    if (local) localtime_s(tm, &t); else gmtime_s(tm, &t);
#else
    if (local) localtime_r(&t, tm); else gmtime_r(&t, tm);
#endif
    M2(o) = (uint16_t)(tm->tm_year + 1900); M2(o + 2) = (uint16_t)(tm->tm_mon + 1); M2(o + 4) = (uint16_t)tm->tm_wday; M2(o + 6) = (uint16_t)tm->tm_mday;
    M2(o + 8) = (uint16_t)tm->tm_hour; M2(o + 10) = (uint16_t)tm->tm_min; M2(o + 12) = (uint16_t)tm->tm_sec; M2(o + 14) = (uint16_t)ms;
}
S(GetLocalTime) { uint64_t ms = host_wall_ms(); put_systemtime(ARG(0), (time_t)(ms / 1000), (int)(ms % 1000), 1); RET(0); }
S(GetSystemTime) { uint64_t ms = host_wall_ms(); put_systemtime(ARG(0), (time_t)(ms / 1000), (int)(ms % 1000), 0); RET(0); }
S(FileTimeToSystemTime) { uint64_t ft = M8(ARG(0)); uint64_t ms = ft / 10000 - 11644473600000ull; put_systemtime(ARG(1), (time_t)(ms / 1000), (int)(ms % 1000), 0); RET(1); }
S(FileTimeToLocalFileTime) { M8(ARG(1)) = M8(ARG(0)); RET(1); }       /* the port runs in UTC */
S(SystemTimeToFileTime) {
    uint64_t s = ARG(0); struct tm tm; memset(&tm, 0, sizeof tm);
    tm.tm_year = M2(s) - 1900; tm.tm_mon = M2(s + 2) - 1; tm.tm_mday = M2(s + 6); tm.tm_hour = M2(s + 8); tm.tm_min = M2(s + 10); tm.tm_sec = M2(s + 12);
#ifdef _WIN32
    time_t t = _mkgmtime(&tm);
#else
    time_t t = timegm(&tm);
#endif
    M8(ARG(1)) = filetime_of(t) + (uint64_t)M2(s + 14) * 10000ull; RET(1);
}
S(GetTimeZoneInformation) { memset(ARGP(0), 0, 172); RET(0); }

/* ================= modules ================= */
/* Fake module handles for the DLLs the game opens at run time; GetProcAddress hands out named
 * import stubs, so the first call of a function with no shim stops the run with its name. */
#define MOD_BASE 0x00007fe000000000ull
static char mod_names[64][64]; static int nmods;
static pthread_mutex_t mod_mx = PTHREAD_MUTEX_INITIALIZER;
/* kernel32 is always loaded on Windows: bink2w64 asks GetModuleHandleA("KERNEL32") for
 * IsDebuggerPresent and calls address 1 if that fails. GetProcAddress on this handle gives
 * the shimmed functions only, 0 for the rest. */
#define K32_HANDLE 0x00007fdff0000000ull
static int is_kernel32(const char *n) { return !strcasecmp(n, "kernel32") || !strcasecmp(n, "kernel32.dll"); }
static int is_self_name(const char *n) {
    return !strcasecmp(n, "Borderlands2VR.exe") || !strcasecmp(n, "ShippingPC-WillowGame-PCConsole.exe") ||
           !strcasecmp(n, "ShippingPC-WillowGame-PCConsole");
}
/* DLLs the port does not provide: LoadLibrary fails for them, as on a PC without them */
static int refused_dll(const char *n) {
    static const char *const no[] = { "cudart", "nvtt", "fbxsdk", "EasyHook", "dbghelp",
                                      "faultrep", "PhysXDevice", "NVCPL", "atiadl", "nvapi", "ATIMGPUD", "aticfx", "PhysXUpdateLoader", "AgPerfMon", 0 };   /* DSOUND: xaudio2.c has it (movie sound) */
    for (int i = 0; no[i]; i++) if (!strncasecmp(n, no[i], strlen(no[i]))) return 1;
    return 0;
}
static uint64_t module_open(Cpu *c, const char *path) {
    const char *b = path; for (const char *p = path; *p; p++) if (*p == '\\' || *p == '/') b = p + 1;
    if (is_self_name(b)) return G_IMAGE;
    if (refused_dll(b)) { host_log("LoadLibrary(%s) -> refused", path); g_last_error = 126; return 0; }
    uint64_t nat = native_load(b);
    if (nat) return nat;
    uint64_t tr = dll_handle(b, c);
    if (tr) return tr;
    pthread_mutex_lock(&mod_mx);
    for (int i = 0; i < nmods; i++) if (!strcasecmp(mod_names[i], b)) { pthread_mutex_unlock(&mod_mx); return MOD_BASE + 0x100000ull * (uint64_t)i; }
    if (nmods >= 64) { pthread_mutex_unlock(&mod_mx); host_fatal("too many modules"); }
    snprintf(mod_names[nmods], sizeof mod_names[0], "%s", b);
    uint64_t h = MOD_BASE + 0x100000ull * (uint64_t)nmods++;
    pthread_mutex_unlock(&mod_mx);
    host_log("LoadLibrary(%s) -> module %llx (functions resolved by name, stub per function)", path, (unsigned long long)h);
    return h;
}
/* module_open may run a DllMain (guest code) on this Cpu: the arguments are read first */
S(LoadLibraryA) { char t[600]; snprintf(t, sizeof t, "%s", (char *)ARGP(0)); RET(module_open(c, t)); }
S(LoadLibraryW) { char t[600]; gw_to_utf8(ARGP(0), t, sizeof t); RET(module_open(c, t)); }
S(FreeLibrary) { RET(1); }
S(GetModuleHandleW) {
    if (!ARG(0)) RET(G_IMAGE);
    char t[600]; gw_to_utf8(ARGP(0), t, sizeof t);
    const char *b = t; for (const char *p = t; *p; p++) if (*p == '\\' || *p == '/') b = p + 1;
    if (is_self_name(b)) RET(G_IMAGE);
    if (is_kernel32(b)) RET(K32_HANDLE);
    uint64_t nat = native_module(b);
    if (nat) RET(nat);
    uint64_t tr = dll_loaded(b);
    if (tr) RET(tr);
    pthread_mutex_lock(&mod_mx);
    for (int i = 0; i < nmods; i++) if (!strcasecmp(mod_names[i], b)) { pthread_mutex_unlock(&mod_mx); RET(MOD_BASE + 0x100000ull * (uint64_t)i); }
    pthread_mutex_unlock(&mod_mx);
    g_last_error = 126; RET(0);
}
/* GetModuleHandleA: the same lookup as the W version */
S(GetModuleHandleA) {
    if (!ARG(0)) RET(G_IMAGE);
    char t[600]; snprintf(t, sizeof t, "%s", (char *)ARGP(0));
    const char *b = t; for (const char *p = t; *p; p++) if (*p == '\\' || *p == '/') b = p + 1;
    if (is_self_name(b)) RET(G_IMAGE);
    if (is_kernel32(b)) RET(K32_HANDLE);
    uint64_t nat = native_module(b);
    if (nat) RET(nat);
    uint64_t tr = dll_loaded(b);
    if (tr) RET(tr);
    pthread_mutex_lock(&mod_mx);
    for (int i = 0; i < nmods; i++) if (!strcasecmp(mod_names[i], b)) { pthread_mutex_unlock(&mod_mx); RET(MOD_BASE + 0x100000ull * (uint64_t)i); }
    pthread_mutex_unlock(&mod_mx);
    g_last_error = 126; RET(0);
}
/* (buf, cap) -> length; bink2w64 asks for these when it looks for its sound DLLs */
static void dir_a(Cpu *c, const char *s) {
    uint32_t n = (uint32_t)strlen(s), cap = (uint32_t)ARG(1);
    if (!ARG(0) || cap <= n) RET(n + 1);
    memcpy(ARGP(0), s, n + 1); RET(n);
}
S(GetWindowsDirectoryA) { dir_a(c, "C:\\Windows"); }
S(GetSystemDirectoryA) { dir_a(c, "C:\\Windows\\system32"); }
S(GetEnvironmentVariableA) { g_last_error = 203; RET(0); }
/* vectored handlers: never called (guest exceptions are not raised through them) */
S(AddVectoredExceptionHandler) { RET(1); }
S(RemoveVectoredExceptionHandler) { RET(1); }
S(GetThreadPriority) { RET(0); }
S(GetProcAddress) {
    uint64_t m = ARG(0), n = ARG(1);
    char ord[24]; const char *name = n > 0xffff ? (const char *)GP(n) : (snprintf(ord, sizeof ord, "ordinal_%u", (unsigned)n), ord);
    if (m == G_IMAGE) {
        uint64_t a = n > 0xffff ? export_of_exe(name) : 0;
        if (!a) { host_log("GetProcAddress(exe, %s) -> 0", name); g_last_error = 127; }
        RET(a);
    }
    if (m == K32_HANDLE) {
        uint64_t a = n > 0xffff ? import_stub_if_shim("KERNEL32.dll", name) : 0;
        if (!a) { host_log("GetProcAddress(KERNEL32, %s) -> 0", name); g_last_error = 127; }
        RET(a);
    }
    if (m >= MOD_BASE && m < MOD_BASE + 0x100000ull * 64) {
        int i = (int)((m - MOD_BASE) / 0x100000ull);
        RET(import_stub_for(mod_names[i], name));
    }
    const Image *ti = dll_by_base(m);
    if (ti) {
        uint64_t a = export_of(ti, name);
        if (!a) { host_log("GetProcAddress(%llx, %s) -> 0", (unsigned long long)m, name); g_last_error = 127; }
        RET(a);
    }
    uint64_t np = native_proc(m, name);
    if (np != (uint64_t)-1) { if (!np) g_last_error = 127; RET(np); }
    host_log("GetProcAddress(%llx, %s) -> 0", (unsigned long long)m, name); g_last_error = 127; RET(0);
}

/* ================= resources (the exe's .rsrc) =================
 * HRSRC = address of the IMAGE_RESOURCE_DATA_ENTRY; HGLOBAL = address of the data. */
static int res_name_match(uint64_t rsrc, uint64_t entry, uint64_t want) {
    uint32_t name = M4(entry);
    if (want < 0x10000u) return !(name & 0x80000000u) && (name & 0xffff) == want;           /* integer id */
    if (!(name & 0x80000000u)) {                                                            /* "#101" form */
        const gwchar *w = GP(want);
        if (w[0] != '#') return 0;
        uint32_t v = 0; for (int i = 1; w[i]; i++) v = v * 10 + (uint32_t)(w[i] - '0');
        return (name & 0xffff) == v;
    }
    uint64_t s = rsrc + (name & 0x7fffffffu);
    uint16_t len = M2(s);
    const gwchar *a = GP(s + 2), *b = GP(want);
    for (uint16_t i = 0; i < len; i++) {
        gwchar x = a[i], y = b[i];
        if (!y) return 0;
        if (x >= 'a' && x <= 'z') x -= 32;
        if (y >= 'a' && y <= 'z') y -= 32;
        if (x != y) return 0;
    }
    return b[len] == 0;
}
static uint64_t res_find(uint64_t rsrc, uint64_t dir, uint64_t want) {
    uint32_t n = (uint32_t)M2(dir + 12) + M2(dir + 14);
    for (uint32_t i = 0; i < n; i++) {
        uint64_t e = dir + 16 + 8ull * i;
        if (want == ~0ull || res_name_match(rsrc, e, want)) return e;
    }
    return 0;
}
/* FindResourceW(module, name, type) */
S(FindResourceW) {
    uint64_t mod = ARG(0) ? ARG(0) : G_IMAGE;
    if (mod != G_IMAGE || !g_exe.rsrc_rva) { g_last_error = 1813; RET(0); }
    uint64_t rsrc = G_IMAGE + g_exe.rsrc_rva;
    uint64_t t = res_find(rsrc, rsrc, ARG(2));
    if (!t || !(M4(t + 4) & 0x80000000u)) { g_last_error = 1813; RET(0); }
    uint64_t nd = rsrc + (M4(t + 4) & 0x7fffffffu);
    uint64_t nm = res_find(rsrc, nd, ARG(1));
    if (!nm || !(M4(nm + 4) & 0x80000000u)) { g_last_error = 1814; RET(0); }
    uint64_t ld = rsrc + (M4(nm + 4) & 0x7fffffffu);
    uint64_t lg = res_find(rsrc, ld, ~0ull);
    if (!lg || (M4(lg + 4) & 0x80000000u)) { g_last_error = 1815; RET(0); }
    RET(rsrc + M4(lg + 4));
}
S(SizeofResource) { RET(ARG(1) ? M4(ARG(1) + 4) : 0); }
S(LoadResource) { RET(ARG(1) ? G_IMAGE + M4(ARG(1)) : 0); }
S(LockResource) { RET(ARG(0)); }

/* ================= errors, exceptions, debugging ================= */
S(GetLastError) { RET(g_last_error); }
S(SetErrorMode) { RET(0); }
S(IsDebuggerPresent) { RET(0); }
S(EncodePointer) { RET(ARG(0)); }
S(DecodePointer) { RET(ARG(0)); }
S(OutputDebugStringA) { host_log("[game] %s", (const char *)ARGP(0)); RET(0); }
S(OutputDebugStringW) { char t[4096]; gw_to_utf8(ARGP(0), t, sizeof t); size_t n = strlen(t); while (n && (t[n - 1] == '\n' || t[n - 1] == '\r')) t[--n] = 0; host_log("[game] %s", t); RET(0); }
S(UnhandledExceptionFilter) { host_fatal("UnhandledExceptionFilter reached (from before %s)", caller(c)); }
S(SetUnhandledExceptionFilter) { RET(0); }
/* RaiseException(code, flags, nargs, args*). 0x406D1388 is MSVC's "set thread name" message
 * for debuggers (THREADNAME_INFO: type 0, name 8, thread id 16, flags 20). */
S(RaiseException) {
    if ((uint32_t)ARG(0) == 0x406D1388u) {
        uint64_t a = ARG(3);
        if (ARG(2) >= 2 && a && M8(a + 8)) {
            const char *nm = (const char *)GP(M8(a + 8)); uint32_t wt = M4(a + 16);
            host_log("thread named \"%s\"", nm);
#if !defined(_WIN32)
            /* the Linux thread gets the name too (top -H shows which game thread is busy) */
            int lt = (wt == 0xffffffffu || wt == cur_tid) ? (int)syscall(SYS_gettid) : (wt < 4096 ? ltid_of[wt] : 0);
            if (lt) { char p[64]; snprintf(p, sizeof p, "/proc/self/task/%d/comm", lt);
                FILE *f = fopen(p, "w"); if (f) { fprintf(f, "%.15s", nm); fclose(f); } }
#endif
        }
        RET(0);
    }
    if (ARG(0) == 1) {
        /* UE3 Logf into GError (0x1400caec0): the FString at its rsp+0x30 holds the message; it calls
         * the device's Serialize from 0x1400caf7d, which raises - find that frame on the stack */
        char msg[1024]; int n = 0; uint64_t p = 0;
        for (uint64_t s = RSP; s < RSP + 0x8000; s += 8)
            if (M8(s) == 0x1400caf80ull) { p = M8(s + 8 + 0x38); break; }
        for (; p && n < 1023; n++, p += 2) { uint16_t ch = M2(p); if (!ch) break; msg[n] = ch < 0x80 && ch >= 0x20 ? (char)ch : (ch == '\n' ? '|' : '?'); }
        msg[n] = 0;
        host_log("appError: %s", msg);
    }
    host_fatal("RaiseException(code %08x) from before %s: exceptions are not supported yet", (unsigned)ARG(0), caller(c));
}
/* stack walking (crash reports, memory tracking): report no frames */
S(RtlCaptureStackBackTrace) { if (ARG(3)) M4(ARG(3)) = 0; RET(0); }
S(RtlCaptureContext) { memset(ARGP(0), 0, 0x4d0); RET_VOID(); }
S(RtlLookupFunctionEntry) { if (ARG(1)) M8(ARG(1)) = G_IMAGE; RET(0); }
S(RtlVirtualUnwind) { RET(0); }

/* ================= process info ================= */
/* OSVERSIONINFOEXW: size 0, major 4, minor 8, build 12, platform 16, csd 20 (128 wchar) */
S(GetVersionExW) { uint64_t o = ARG(0); uint32_t sz = M4(o); memset(GP(o + 4), 0, sz - 4); M4(o + 4) = 6; M4(o + 8) = 1; M4(o + 12) = 7601; M4(o + 16) = 2; RET(1); }
S(VerifyVersionInfoW) { RET(1); }                     /* "at least Windows 7 SP1": yes */
S(VerSetConditionMask) { RET(ARG(0)); }
S(GetComputerNameW) { uint32_t cap = M4(ARG(1)); if (cap < 6) { M4(ARG(1)) = 6; g_last_error = 111; RET(0); } utf8_to_gw("QUEST", ARGP(0), cap); M4(ARG(1)) = 5; RET(1); }
/* STARTUPINFOW (x64) is 104 bytes */
S(GetStartupInfoW) { memset(ARGP(0), 0, 104); M4(ARG(0)) = 104; RET(0); }
/* The command line the game sees. BL2VR_ARGS adds arguments (e.g. -nostartupmovies). */
S(GetCommandLineW) {
    static gwchar *p;
    if (!p) { char t[1200]; const char *e = getenv("BL2VR_ARGS"); snprintf(t, sizeof t, "\"%s\"%s%s", exe_path, e ? " " : "", e ? e : ""); p = gw_dup_utf8(t); host_log("command line: %s", t); }
    RET(GA(p));
}
/* GetEnvironmentVariableW(name, buf, cap): none set (0 = not found) */
S(GetEnvironmentVariableW) { g_last_error = 203; RET(0); }
/* FormatMessageW(flags, source, id, lang, buf, size, args) */
S(FormatMessageW) {
    char t[64]; snprintf(t, sizeof t, "Error %u", (unsigned)ARG(2));
    uint32_t flags = (uint32_t)ARG(0);
    if (flags & 0x100) { gwchar *w = gw_dup_utf8(t); M8(ARG(4)) = GA(w); RET(strlen(t)); }   /* ALLOCATE_BUFFER */
    if (ARG(4) && ARG(5)) { utf8_to_gw(t, ARGP(4), (uint32_t)ARG(5)); RET(strlen(t)); }
    RET(0);
}

/* ================= strings ================= */
/* MultiByteToWideChar(cp, flags, src, n, dst, cap): code page 65001 = UTF-8, else Latin-1 */
S(MultiByteToWideChar) {
    uint32_t cp = (uint32_t)ARG(0); const char *s = ARGP(2); int n = (int)ARG(3); uint32_t cap = (uint32_t)ARG(5);
    size_t len = n < 0 ? strlen(s) + 1 : (size_t)n;
    gwchar *tmp = malloc((len + 1) * sizeof(gwchar)); size_t out = 0;
    if (cp == 65001) {
        char *z = malloc(len + 1); memcpy(z, s, len); z[len] = 0;
        utf8_to_gw(z, tmp, len + 1); out = gw_len(tmp); if (n < 0 || (len && !s[len - 1])) out++;   /* count the terminator */
        free(z);
    } else { for (size_t i = 0; i < len; i++) tmp[i] = (unsigned char)s[i]; out = len; }
    if (!cap) { free(tmp); RET(out); }
    if (out > cap) { free(tmp); g_last_error = 122; RET(0); }
    memcpy(ARGP(4), tmp, out * sizeof(gwchar)); free(tmp);
    RET(out);
}
/* WideCharToMultiByte(cp, flags, src, n, dst, cap, default, used*) */
S(WideCharToMultiByte) {
    uint32_t cp = (uint32_t)ARG(0); const gwchar *s = ARGP(2); int n = (int)ARG(3); uint32_t cap = (uint32_t)ARG(5);
    size_t len = n < 0 ? gw_len(s) + 1 : (size_t)n;
    char *tmp = malloc(len * 4 + 4); size_t out = 0;
    if (cp == 65001) {
        gwchar *z = malloc((len + 1) * sizeof(gwchar)); memcpy(z, s, len * sizeof(gwchar)); z[len] = 0;
        gw_to_utf8(z, tmp, len * 4 + 4); out = strlen(tmp); if (n < 0 || (len && !s[len - 1])) out++;
        free(z);
    } else { for (size_t i = 0; i < len; i++) tmp[i] = s[i] < 256 ? (char)s[i] : '?'; out = len; }
    if (!cap) { free(tmp); RET(out); }
    if (out > cap) { free(tmp); g_last_error = 122; RET(0); }
    memcpy(ARGP(4), tmp, out); free(tmp);
    if (ARG(7)) M4(ARG(7)) = 0;
    RET(out);
}
S(lstrlenA) { RET(ARG(0) ? strlen(ARGP(0)) : 0); }
S(lstrlenW) { RET(ARG(0) ? gw_len(ARGP(0)) : 0); }
/* CompareStringA(locale, flags, a, na, b, nb): 1 less, 2 equal, 3 greater; NORM_IGNORECASE 1 */
S(CompareStringA) {
    const char *a = ARGP(2), *b = ARGP(4); int na = (int)ARG(3), nb = (int)ARG(5); int ci = (ARG(1) & 1) != 0;
    size_t la = na < 0 ? strlen(a) : (size_t)na, lb = nb < 0 ? strlen(b) : (size_t)nb;
    for (size_t i = 0; i < la && i < lb; i++) {
        int x = (unsigned char)a[i], y = (unsigned char)b[i];
        if (ci) { x = tolower(x); y = tolower(y); }
        if (x != y) RET(x < y ? 1 : 3);
    }
    RET(la == lb ? 2 : la < lb ? 1 : 3);
}
S(MulDiv) { int64_t a = (int32_t)ARG(0), b = (int32_t)ARG(1), d = (int32_t)ARG(2); if (!d) RET((uint32_t)-1); int64_t r = a * b; r = (r >= 0) == (d > 0) ? (r + d / 2) / d : (r - d / 2) / d; RET((uint32_t)(int32_t)r); }

/* ================= console (the game's log window: printed to the host log) ================= */
S(AllocConsole) { RET(1); }
S(FreeConsole) { RET(1); }
S(GetConsoleWindow) { RET(0); }
S(GetStdHandle) { std_handles(); int32_t which = (int32_t)ARG(0); RET(which == -11 ? h_stdout : which == -12 ? h_stderr : h_stdin); }
S(SetStdHandle) { RET(1); }
S(GetConsoleScreenBufferInfo) { memset(ARGP(1), 0, 22); RET(0); }
S(SetConsoleScreenBufferSize) { RET(1); }
S(SetConsoleTextAttribute) { RET(1); }
S(SetConsoleTitleW) { RET(1); }
S(SetConsoleCtrlHandler) { RET(1); }
/* WriteConsoleW(h, text, n, written*, reserved) */
S(WriteConsoleW) {
    uint32_t n = (uint32_t)ARG(2); gwchar *t = malloc(((size_t)n + 1) * 2); memcpy(t, ARGP(1), (size_t)n * 2); t[n] = 0;
    char *u = malloc((size_t)n * 4 + 4); gw_to_utf8(t, u, (size_t)n * 4 + 4); fputs(u, stderr); free(u); free(t);
    if (ARG(3)) M4(ARG(3)) = n;
    RET(1);
}

/* ================= the static CRT of the PhysX / APEX DLLs ================= */
S(SetLastError) { g_last_error = (uint32_t)ARG(0); RET_VOID(); }
S(SwitchToThread) { sched_yield(); RET(1); }
S(WaitForMultipleObjects) {
    uint32_t ms = (uint32_t)ARG(3);
    if (ms >= 5000 && ms != 0xffffffffu) { static int n; if (n++ < 20) host_log("long multi-wait %u ms (from before %s)", ms, caller(c)); }
    RET(wait_multiple((uint32_t)ARG(0), ARG(1), (int)ARG(2), ms));
}
S(ExitThread) {
    WObj *o = cur_thread;
    if (!o) host_fatal("ExitThread(%u) on a thread the game did not create", (unsigned)ARG(0));
    host_log("thread t%u: ExitThread(%u)", cur_tid, (unsigned)ARG(0));
    pthread_mutex_lock(&o->m);
    o->exit_code = (uint32_t)ARG(0); o->signaled = 1; pthread_cond_broadcast(&o->cv);
    pthread_mutex_unlock(&o->m);
    pthread_exit(0);
}
S(FatalAppExitA) { host_fatal("FatalAppExit: %s", ARG(1) ? (char *)ARGP(1) : ""); }
S(InitializeCriticalSectionAndSpinCount) { memset(ARGP(0), 0, 40); cs_get(ARG(0)); RET(1); }
/* fiber-local storage = thread-local storage (no fibers); the FLS destructor callback is not run */
S(FlsAlloc) { for (uint32_t i = 1; i < NTLS; i++) if (!__sync_lock_test_and_set(&tls_used[i], 1)) RET(i); RET(INVALID32); }
S(FlsFree) { tls_free((uint32_t)ARG(0)); RET(1); }
S(TlsFree) { tls_free((uint32_t)ARG(0)); RET(1); }
S(FlsGetValue) { RET(tls_get(c, (uint32_t)ARG(0))); }
S(FlsSetValue) { RET(tls_set(c, (uint32_t)ARG(0), ARG(1))); }
/* interlocked singly linked lists: SLIST_HEADER = first entry (8) + depth (8); one lock */
static pthread_mutex_t slist_mx = PTHREAD_MUTEX_INITIALIZER;
S(InitializeSListHead) { memset(ARGP(0), 0, 16); RET_VOID(); }
S(InterlockedPushEntrySList) {
    uint64_t h = ARG(0), e = ARG(1);
    pthread_mutex_lock(&slist_mx); uint64_t old = M8(h); M8(e) = old; M8(h) = e; M8(h + 8)++; pthread_mutex_unlock(&slist_mx);
    RET(old);
}
S(InterlockedPopEntrySList) {
    uint64_t h = ARG(0);
    pthread_mutex_lock(&slist_mx); uint64_t e = M8(h); if (e) { M8(h) = M8(e); M8(h + 8)--; } pthread_mutex_unlock(&slist_mx);
    RET(e);
}
S(InterlockedFlushSList) {
    uint64_t h = ARG(0);
    pthread_mutex_lock(&slist_mx); uint64_t e = M8(h); M8(h) = 0; M8(h + 8) = 0; pthread_mutex_unlock(&slist_mx);
    RET(e);
}
/* private heaps are the C heap */
static uint64_t heap_size(void *p) {
#ifdef _WIN32
    return p ? _msize(p) : 0;
#else
    return p ? malloc_usable_size(p) : 0;
#endif
}
S(HeapCreate) { static uint64_t n; RET(0x00120000ull + 0x10 * __sync_fetch_and_add(&n, 1)); }
S(HeapDestroy) { RET(1); }
S(HeapSetInformation) { RET(1); }
S(HeapValidate) { RET(1); }
S(HeapWalk) { g_last_error = 259; RET(0); }                 /* ERROR_NO_MORE_ITEMS */
S(HeapSize) { RET(heap_size(ARGP(2))); }
/* HeapReAlloc(heap, flags, p, size): HEAP_ZERO_MEMORY 8, HEAP_REALLOC_IN_PLACE_ONLY 0x10 */
S(HeapReAlloc) {
    uint32_t fl = (uint32_t)ARG(1); void *p = ARGP(2); uint64_t n = ARG(3) ? ARG(3) : 1;
    uint64_t old = heap_size(p);
    if (fl & 0x10) { if (n <= old) RET(GA(p)); g_last_error = 8; RET(0); }
    uint8_t *q = realloc(p, n);
    if (q && (fl & 8) && n > old) memset(q + old, 0, n - old);
    RET(GA(q));
}
S(LocalFree) { free(ARGP(0)); RET(0); }
/* code pages and locale: US English, ANSI 1252 */
S(GetACP) { RET(1252); }
S(GetOEMCP) { RET(437); }
S(GetConsoleCP) { RET(437); }
S(GetConsoleOutputCP) { RET(437); }
S(GetConsoleMode) { if (ARG(1)) M4(ARG(1)) = 0; g_last_error = 6; RET(0); }
S(IsValidCodePage) { uint32_t cp = (uint32_t)ARG(0); RET(cp == 1252 || cp == 437 || cp == 65001); }
/* CPINFO: MaxCharSize 0, DefaultChar[2] 4, LeadByte[12] 6 */
S(GetCPInfo) { uint8_t *o = ARGP(1); memset(o, 0, 20); M4(ARG(1)) = (uint32_t)ARG(0) == 65001 ? 4 : 1; o[4] = '?'; RET(1); }
S(GetUserDefaultLCID) { RET(0x409); }
S(IsValidLocale) { RET(1); }
S(EnumSystemLocalesA) { RET(1); }
static const char *locale_str(uint32_t type) {
    switch (type & 0xffff) {
    case 0x1004: return "1252";            /* LOCALE_IDEFAULTANSICODEPAGE */
    case 0x000B: return "437";             /* LOCALE_IDEFAULTCODEPAGE */
    case 0x1001: return "English";         /* LOCALE_SENGLANGUAGE */
    case 0x1002: return "United States";   /* LOCALE_SENGCOUNTRY */
    case 0x0003: return "ENU";             /* LOCALE_SABBREVLANGNAME */
    case 0x0007: return "USA";             /* LOCALE_SABBREVCTRYNAME */
    case 0x0059: return "en";              /* LOCALE_SISO639LANGNAME */
    case 0x005A: return "US";              /* LOCALE_SISO3166CTRYNAME */
    case 0x000E: return ".";               /* LOCALE_SDECIMAL */
    case 0x000F: return ",";               /* LOCALE_STHOUSAND */
    case 0x0001: return "0409";            /* LOCALE_ILANGUAGE */
    }
    return "";
}
S(GetLocaleInfoA) {
    const char *s = locale_str((uint32_t)ARG(1)); uint32_t n = (uint32_t)strlen(s) + 1, cap = (uint32_t)ARG(3);
    if (!cap) RET(n);
    if (n > cap) { g_last_error = 122; RET(0); }
    memcpy(ARGP(2), s, n); RET(n);
}
S(GetLocaleInfoW) {
    const char *s = locale_str((uint32_t)ARG(1)); uint32_t n = (uint32_t)strlen(s) + 1, cap = (uint32_t)ARG(3);
    if (!cap) RET(n);
    if (n > cap) { g_last_error = 122; RET(0); }
    utf8_to_gw(s, ARGP(2), cap); RET(n);
}
/* CT_CTYPE1 flags of one character */
static uint16_t ctype1(uint32_t ch) {
    if (ch > 127) return 0x300;                                       /* ALPHA | DEFINED */
    uint16_t f = 0x200;
    if (isupper((int)ch)) f |= 0x101; if (islower((int)ch)) f |= 0x102; if (isdigit((int)ch)) f |= 4;
    if (isspace((int)ch)) f |= 8; if (ispunct((int)ch)) f |= 0x10; if (iscntrl((int)ch)) f |= 0x20;
    if (ch == ' ' || ch == '\t') f |= 0x40; if (isxdigit((int)ch)) f |= 0x80;
    return f;
}
/* GetStringTypeA(locale, type, src, n, WORD *out) / GetStringTypeW(type, src, n, out) */
S(GetStringTypeA) {
    const uint8_t *s = ARGP(2); int n = (int)ARG(3); uint64_t o = ARG(4);
    if (n < 0) n = (int)strlen((const char *)s) + 1;
    for (int i = 0; i < n; i++) M2(o + 2 * (uint64_t)i) = (uint32_t)ARG(1) == 1 ? ctype1(s[i]) : 0;
    RET(1);
}
S(GetStringTypeW) {
    const gwchar *s = ARGP(1); int n = (int)ARG(2); uint64_t o = ARG(3);
    if (n < 0) n = (int)gw_len(s) + 1;
    for (int i = 0; i < n; i++) M2(o + 2 * (uint64_t)i) = (uint32_t)ARG(0) == 1 ? ctype1(s[i]) : 0;
    RET(1);
}
/* LCMapStringA/W(locale, flags, src, n, dst, cap): LCMAP_LOWERCASE 0x100, LCMAP_UPPERCASE 0x200 */
S(LCMapStringA) {
    uint32_t fl = (uint32_t)ARG(1); const char *s = ARGP(2); int n = (int)ARG(3); uint32_t cap = (uint32_t)ARG(5);
    uint32_t len = n < 0 ? (uint32_t)strlen(s) + 1 : (uint32_t)n;
    if (!cap) RET(len);
    if (len > cap) { g_last_error = 122; RET(0); }
    char *d = ARGP(4);
    for (uint32_t i = 0; i < len; i++) d[i] = (char)((fl & 0x100) ? tolower((unsigned char)s[i]) : (fl & 0x200) ? toupper((unsigned char)s[i]) : s[i]);
    RET(len);
}
S(LCMapStringW) {
    uint32_t fl = (uint32_t)ARG(1); const gwchar *s = ARGP(2); int n = (int)ARG(3); uint32_t cap = (uint32_t)ARG(5);
    uint32_t len = n < 0 ? (uint32_t)gw_len(s) + 1 : (uint32_t)n;
    if (!cap) RET(len);
    if (len > cap) { g_last_error = 122; RET(0); }
    gwchar *d = ARGP(4);
    for (uint32_t i = 0; i < len; i++) {
        gwchar ch = s[i];
        if ((fl & 0x100) && ch < 128) ch = (gwchar)tolower(ch); else if ((fl & 0x200) && ch < 128) ch = (gwchar)toupper(ch);
        d[i] = ch;
    }
    RET(len);
}
S(CompareStringW) {
    const gwchar *a = ARGP(2), *b = ARGP(4); int na = (int)ARG(3), nb = (int)ARG(5); int ci = (ARG(1) & 1) != 0;
    size_t la = na < 0 ? gw_len(a) : (size_t)na, lb = nb < 0 ? gw_len(b) : (size_t)nb;
    for (size_t i = 0; i < la && i < lb; i++) {
        uint32_t x = a[i], y = b[i];
        if (ci && x < 128) x = (uint32_t)tolower((int)x); if (ci && y < 128) y = (uint32_t)tolower((int)y);
        if (x != y) RET(x < y ? 1 : 3);
    }
    RET(la == lb ? 2 : la < lb ? 1 : 3);
}
/* GetDateFormatA / GetTimeFormatA(lcid, flags, SYSTEMTIME*, format, buf, cap): fixed US formats.
 * SYSTEMTIME: year 0, month 2, dow 4, day 6, hour 8, minute 10, second 12 */
static uint32_t put_a(uint64_t buf, uint32_t cap, const char *s) {
    uint32_t n = (uint32_t)strlen(s) + 1;
    if (!cap) return n;
    if (n > cap) { g_last_error = 122; return 0; }
    memcpy(GP(buf), s, n); return n;
}
static void now_fields(uint64_t st, int *f) {
    if (st) { for (int i = 0; i < 7; i++) f[i] = M2(st + 2 * (uint64_t)i); return; }
    time_t t = time(0); struct tm tm;
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    f[0] = tm.tm_year + 1900; f[1] = tm.tm_mon + 1; f[2] = tm.tm_wday; f[3] = tm.tm_mday; f[4] = tm.tm_hour; f[5] = tm.tm_min; f[6] = tm.tm_sec;
}
S(GetDateFormatA) { int f[7]; now_fields(ARG(2), f); char s[32]; snprintf(s, sizeof s, "%02d/%02d/%04d", f[1], f[3], f[0]); RET(put_a(ARG(4), (uint32_t)ARG(5), s)); }
S(GetTimeFormatA) { int f[7]; now_fields(ARG(2), f); char s[32]; snprintf(s, sizeof s, "%02d:%02d:%02d", f[4], f[5], f[6]); RET(put_a(ARG(4), (uint32_t)ARG(5), s)); }
S(GetVersion) { RET(0x1DB10106u); }                        /* 6.1 build 7601 (Windows 7 SP1) */
S(GetCommandLineA) {
    static char *p;
    if (!p) { const char *e = getenv("BL2VR_ARGS"); size_t n = strlen(exe_path) + (e ? strlen(e) : 0) + 8; p = malloc(n); snprintf(p, n, "\"%s\"%s%s", exe_path, e ? " " : "", e ? e : ""); }
    RET(GA(p));
}
S(GetModuleFileNameA) {
    uint32_t cap = (uint32_t)ARG(2), n = (uint32_t)strlen(exe_path);
    if (!cap) RET(0);
    char *d = ARGP(1); uint32_t k = n + 1 > cap ? cap - 1 : n;
    memcpy(d, exe_path, k); d[k] = 0; RET(k);
}
S(GetStartupInfoA) { memset(ARGP(0), 0, 104); M4(ARG(0)) = 104; RET_VOID(); }
static const uint8_t empty_env[4];
S(GetEnvironmentStrings) { RET(GA(empty_env)); }
S(GetEnvironmentStringsW) { RET(GA(empty_env)); }
S(FreeEnvironmentStringsA) { RET(1); }
S(FreeEnvironmentStringsW) { RET(1); }
S(SetEnvironmentVariableA) { RET(1); }
S(SetHandleCount) { RET(ARG(0)); }
/* GetFileType: FILE_TYPE_DISK 1, FILE_TYPE_CHAR 2 */
S(GetFileType) { HFile *f = hfile(ARG(0)); if (!f) { std_handles(); f = hfile(ARG(0)); } RET(!f ? 0 : f->console ? 2 : 1); }
S(SetEndOfFile) {
    HFile *f = hfile(ARG(0)); if (!f) { g_last_error = 6; RET(0); }
    fflush(f->f); int64_t pos = ftell64(f->f);
#ifdef _WIN32
    RET(_chsize_s(_fileno(f->f), pos) == 0);
#else
    RET(ftruncate(fileno(f->f), (off_t)pos) == 0);
#endif
}
S(CreateFileA) {
    char hp[1100]; host_path((const char *)ARGP(0), hp, sizeof hp);
    RET(file_create(hp, sizeof hp, (uint32_t)ARG(1), (uint32_t)ARG(4)));
}
S(WriteConsoleA) { uint32_t n = (uint32_t)ARG(2); fwrite(ARGP(1), 1, n, stderr); if (ARG(3)) M4(ARG(3)) = n; RET(1); }
/* RtlPcToFileHeader(pc, base*): the translated module that holds pc */
S(RtlPcToFileHeader) {
    uint64_t pc = ARG(0), b = 0;
    if (pc >= g_exe.base && pc < g_exe.base + g_exe.size) b = g_exe.base;
    else for (uint64_t s = 0x1a0000000ull; s < 0x1b0000000ull; s += 0x1000000ull) {
        const Image *i = dll_by_base(s);
        if (i && pc >= i->base && pc < i->base + i->size) { b = i->base; break; }
    }
    if (ARG(1)) M8(ARG(1)) = b;
    RET(b);
}
S(RtlUnwindEx) { host_fatal("RtlUnwindEx from before %s: exceptions are not supported yet", caller(c)); }

const ShimEnt shims_kernel[] = {
    E(SetLastError), E(SwitchToThread), E(WaitForMultipleObjects), E(ExitThread), E(FatalAppExitA),
    E(InitializeCriticalSectionAndSpinCount), E(FlsAlloc), E(FlsFree), E(TlsFree), E(FlsGetValue), E(FlsSetValue),
    E(InitializeSListHead), E(InterlockedPushEntrySList), E(InterlockedPopEntrySList), E(InterlockedFlushSList),
    E(HeapCreate), E(HeapDestroy), E(HeapSetInformation), E(HeapValidate), E(HeapWalk), E(HeapSize), E(HeapReAlloc),
    E(LocalFree), E(GetACP), E(GetOEMCP), E(GetConsoleCP), E(GetConsoleOutputCP), E(GetConsoleMode), E(IsValidCodePage),
    E(GetCPInfo), E(GetUserDefaultLCID), E(IsValidLocale), E(EnumSystemLocalesA), E(GetLocaleInfoA), E(GetLocaleInfoW),
    E(GetStringTypeA), E(GetStringTypeW), E(LCMapStringA), E(LCMapStringW), E(CompareStringW), E(GetDateFormatA),
    E(GetTimeFormatA), E(GetVersion), E(GetCommandLineA), E(GetModuleFileNameA), E(GetStartupInfoA),
    E(GetEnvironmentStrings), E(GetEnvironmentStringsW), E(FreeEnvironmentStringsA), E(FreeEnvironmentStringsW),
    E(SetEnvironmentVariableA), E(SetHandleCount), E(GetFileType), E(SetEndOfFile), E(CreateFileA), E(WriteConsoleA),
    E(RtlPcToFileHeader), E(RtlUnwindEx),
    E(CreateEventA), E(CreateEventW), E(OpenEventW), E(SetEvent), E(ResetEvent), E(PulseEvent), E(CreateMutexA),
    E(ReleaseMutex), E(CreateSemaphoreA), E(ReleaseSemaphore), E(WaitForSingleObject), E(WaitForMultipleObjectsEx),
    E(Sleep), E(SleepEx), E(InitializeCriticalSection), E(SetCriticalSectionSpinCount), E(DeleteCriticalSection),
    E(EnterCriticalSection), E(TryEnterCriticalSection), E(LeaveCriticalSection),
    E(CreateThread), E(ResumeThread), E(SuspendThread), E(TerminateThread), E(SetThreadPriority), E(SetThreadAffinityMask),
    E(SetThreadIdealProcessor), E(GetCurrentThread), E(GetCurrentThreadId), E(GetCurrentProcess), E(GetCurrentProcessId),
    E(GetProcessId), E(DuplicateHandle), E(TlsAlloc), E(TlsGetValue), E(TlsSetValue),
    E(CreateProcessW), E(OpenProcess), E(GetExitCodeProcess), E(CreatePipe), E(ExitProcess), E(TerminateProcess),
    E(CreateFileW), E(CloseHandle), E(ReadFile), E(WriteFile), E(FlushFileBuffers), E(GetFileSize), E(GetFileSizeEx),
    E(SetFilePointer), E(GetFileTime), E(GetFileAttributesW), E(SetFileAttributesW), E(CreateDirectoryW),
    E(RemoveDirectoryW), E(DeleteFileW), E(MoveFileW), E(CopyFileW), E(FindFirstFileW), E(FindNextFileW), E(FindClose),
    E(GetFullPathNameW), E(SearchPathW), E(SetCurrentDirectoryW), E(GetModuleFileNameW), E(GetTempPathW), E(SetDllDirectoryW),
    E(VirtualAlloc), E(VirtualFree), E(GetProcessHeap), E(HeapAlloc), E(HeapFree), E(GlobalAlloc), E(GlobalLock),
    E(GlobalUnlock), E(LocalAlloc), E(GlobalMemoryStatusEx), E(GetSystemInfo),
    E(QueryPerformanceFrequency), E(QueryPerformanceCounter), E(GetTickCount), E(GetSystemTimeAsFileTime),
    E(GetLocalTime), E(GetSystemTime), E(FileTimeToSystemTime), E(FileTimeToLocalFileTime), E(SystemTimeToFileTime),
    E(GetTimeZoneInformation),
    E(LoadLibraryA), E(LoadLibraryW), E(FreeLibrary), E(GetModuleHandleW), E(GetProcAddress),
    E(GetModuleHandleA), E(GetWindowsDirectoryA), E(GetSystemDirectoryA), E(GetEnvironmentVariableA),
    E(AddVectoredExceptionHandler), E(RemoveVectoredExceptionHandler), E(GetThreadPriority),
    E(FindResourceW), E(SizeofResource), E(LoadResource), E(LockResource),
    E(GetLastError), E(SetErrorMode), E(IsDebuggerPresent), E(EncodePointer), E(DecodePointer), E(OutputDebugStringA),
    E(OutputDebugStringW), E(UnhandledExceptionFilter), E(SetUnhandledExceptionFilter), E(RaiseException),
    E(RtlCaptureStackBackTrace), E(RtlCaptureContext), E(RtlLookupFunctionEntry), E(RtlVirtualUnwind),
    E(GetVersionExW), E(VerifyVersionInfoW), E(VerSetConditionMask), E(GetComputerNameW), E(GetStartupInfoW),
    E(GetCommandLineW), E(GetEnvironmentVariableW), E(FormatMessageW),
    E(MultiByteToWideChar), E(WideCharToMultiByte), E(lstrlenA), E(lstrlenW), E(CompareStringA), E(MulDiv),
    E(AllocConsole), E(FreeConsole), E(GetConsoleWindow), E(GetStdHandle), E(SetStdHandle), E(GetConsoleScreenBufferInfo),
    E(SetConsoleScreenBufferSize), E(SetConsoleTextAttribute), E(SetConsoleTitleW), E(SetConsoleCtrlHandler), E(WriteConsoleW),
    { 0, 0, 0 }
};
