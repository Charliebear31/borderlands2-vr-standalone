/* USER32.dll and IMM32.dll (Windows x64): the game's windows, message queue and a few queries.
 * There is no real Win32 window: the platform layer (PC window / Quest OpenXR session) owns the
 * display. Windows here are table entries; their window procedures are called directly.
 * Structure offsets are the x64 ones (MSG 48 bytes, CREATESTRUCTW 80 bytes). */
#include "shim.h"
#include <time.h>

#define S(name) static void shim_USER32_##name(Cpu *c)
#define E(name) { "USER32", #name, shim_USER32_##name }
#define SI(name) static void shim_IMM32_##name(Cpu *c)
#define EI(name) { "IMM32", #name, shim_IMM32_##name }

uint32_t g_screen_w = 1280, g_screen_h = 720;
uint8_t g_vk_down[256];                 /* key state for GetKeyState (platform layer fills it) */
int g_cursor_x = 640, g_cursor_y = 360; /* cursor in client coordinates (platform layer) */

/* ---- classes and windows ---- */
typedef struct { char name[64]; uint32_t atom; uint64_t proc; } WClass;
typedef struct { int used; uint64_t proc, userdata; uint32_t style, exstyle, tid; uint8_t extra[64]; } Win;
uint32_t host_tid(void);
static WClass classes[32]; static int nclasses;
static Win wins[16];
#define HWND_BASE 0x00010010ull
#define HWND_OF(i) (HWND_BASE + 0x10ull * (uint64_t)(i))
static uint64_t main_hwnd, focus_hwnd, active_hwnd;
static pthread_mutex_t user_lock = PTHREAD_MUTEX_INITIALIZER;

static Win *win_of(uint64_t h) {
    if (h < HWND_BASE || (h - HWND_BASE) % 0x10) return 0;
    uint64_t i = (h - HWND_BASE) / 0x10;
    return i < 16 && wins[i].used ? &wins[i] : 0;
}

static uint64_t wndproc_call(Cpu *c, uint64_t proc, uint64_t hwnd, uint64_t msg, uint64_t wp, uint64_t lp) {
    if (!proc) return 0;
    return guest_call(c, proc, 4, hwnd, msg, wp, lp);
}

static uint32_t class_add(const char *name, uint64_t proc) {
    pthread_mutex_lock(&user_lock);
    uint32_t atom = 0;
    if (nclasses < 32) {
        WClass *k = &classes[nclasses++];
        snprintf(k->name, sizeof k->name, "%s", name);
        k->atom = 0xC001u + (uint32_t)nclasses; k->proc = proc; atom = k->atom;
    }
    pthread_mutex_unlock(&user_lock);
    host_log("RegisterClass %s proc %llx", name, (unsigned long long)proc);
    return atom;
}
static void class_name(uint64_t p, char *out, size_t cap) {
    if (p < 0x10000) snprintf(out, cap, "#%u", (unsigned)p);
    else gw_to_utf8(GP(p), out, cap);
}
static WClass *class_find(uint64_t p) {
    char n[64]; class_name(p, n, sizeof n);
    for (int i = 0; i < nclasses; i++)
        if ((p < 0x10000 && classes[i].atom == p) || !strcmp(classes[i].name, n)) return &classes[i];
    return 0;
}

/* WNDCLASSEXW: cbSize, style, lpfnWndProc +8 ... lpszMenuName +56, lpszClassName +64;
 * WNDCLASSW: style (+4 pad), lpfnWndProc +8 ... lpszMenuName +56, lpszClassName +64 */
S(RegisterClassExW) { char n[64]; class_name(M8(ARG(0) + 64), n, sizeof n); RET(class_add(n, M8(ARG(0) + 8))); }
S(RegisterClassW) { char n[64]; class_name(M8(ARG(0) + 64), n, sizeof n); RET(class_add(n, M8(ARG(0) + 8))); }
S(UnregisterClassW) { RET(1); }

/* CreateWindowExW(exStyle, class, name, style, x, y, w, h, parent, menu, instance, param) */
S(CreateWindowExW) {
    uint64_t ex = ARG(0), cls = ARG(1), name = ARG(2), style = ARG(3), x = ARG(4), y = ARG(5), w = ARG(6), h = ARG(7);
    uint64_t parent = ARG(8), menu = ARG(9), inst = ARG(10), param = ARG(11);
    WClass *k = class_find(cls);
    char cn[64]; class_name(cls, cn, sizeof cn);
    if (!k) host_log("CreateWindowExW: class %s not registered", cn);
    pthread_mutex_lock(&user_lock);
    int i; for (i = 0; i < 16 && wins[i].used; i++) {}
    if (i == 16) { pthread_mutex_unlock(&user_lock); host_log("CreateWindowExW: too many windows"); RET(0); }
    memset(&wins[i], 0, sizeof wins[i]);
    wins[i].used = 1; wins[i].proc = k ? k->proc : 0; wins[i].style = (uint32_t)style; wins[i].exstyle = (uint32_t)ex;
    wins[i].tid = host_tid();
    pthread_mutex_unlock(&user_lock);
    uint64_t hwnd = HWND_OF(i);
    if (!main_hwnd) main_hwnd = focus_hwnd = active_hwnd = hwnd;
    host_log("CreateWindowExW class %s %dx%d style %08x -> %llx", cn, (int)w, (int)h, (unsigned)style, (unsigned long long)hwnd);
    /* the messages a new window receives first */
    uint8_t *cs = calloc(1, 80);
    *(uint64_t *)(cs + 0) = param; *(uint64_t *)(cs + 8) = inst; *(uint64_t *)(cs + 16) = menu;
    *(uint64_t *)(cs + 24) = parent; *(uint32_t *)(cs + 32) = (uint32_t)h; *(uint32_t *)(cs + 36) = (uint32_t)w;
    *(uint32_t *)(cs + 40) = (uint32_t)y; *(uint32_t *)(cs + 44) = (uint32_t)x; *(uint32_t *)(cs + 48) = (uint32_t)style;
    *(uint64_t *)(cs + 56) = name; *(uint64_t *)(cs + 64) = cls; *(uint32_t *)(cs + 72) = (uint32_t)ex;
    wndproc_call(c, wins[i].proc, hwnd, 0x81, 0, GA(cs));      /* WM_NCCREATE */
    wndproc_call(c, wins[i].proc, hwnd, 0x01, 0, GA(cs));      /* WM_CREATE */
    free(cs);
    RET(hwnd);
}
S(DestroyWindow) {
    uint64_t h = ARG(0); Win *w = win_of(h);
    if (!w) RET(0);
    wndproc_call(c, w->proc, h, 0x02, 0, 0);                   /* WM_DESTROY */
    wndproc_call(c, w->proc, h, 0x82, 0, 0);                   /* WM_NCDESTROY */
    w->used = 0;
    if (h == main_hwnd) main_hwnd = 0;
    if (focus_hwnd == h) focus_hwnd = 0;
    if (active_hwnd == h) {          /* Windows activates the next top-level window */
        active_hwnd = 0;
        if (main_hwnd) { void activate_main(Cpu *); activate_main(c); }
    }
    RET(1);
}
/* WM_NCCREATE must answer TRUE or the window is not created */
S(DefWindowProcW) { RET(RDX == 0x81 ? 1 : 0); }
S(CallWindowProcW) {
    uint64_t p = ARG(0), h = ARG(1), m = ARG(2), wp = ARG(3), lp = ARG(4);
    RET(wndproc_call(c, p, h, m, wp, lp));
}

/* Get/SetWindowLong(Ptr)W: GWLP_WNDPROC -4, GWL_STYLE -16, GWL_EXSTYLE -20, GWLP_USERDATA -21,
 * 0.. = the class's extra window bytes */
static uint64_t wlong(uint64_t h, int64_t idx, int set, uint64_t v, int size) {
    Win *w = win_of(h); uint64_t old = 0;
    if (!w) return 0;
    switch (idx) {
    case -4:  old = w->proc; if (set) w->proc = v; break;
    case -16: old = w->style; if (set) w->style = (uint32_t)v; break;
    case -20: old = w->exstyle; if (set) w->exstyle = (uint32_t)v; break;
    case -21: old = w->userdata; if (set) w->userdata = v; break;
    default:
        if (idx >= 0 && idx + size <= 64) {
            if (size == 8) { memcpy(&old, w->extra + idx, 8); if (set) memcpy(w->extra + idx, &v, 8); }
            else { uint32_t o; memcpy(&o, w->extra + idx, 4); old = o; if (set) { uint32_t n = (uint32_t)v; memcpy(w->extra + idx, &n, 4); } }
        } else host_log("WindowLong index %lld", (long long)idx);
    }
    return size == 8 ? old : (uint64_t)(uint32_t)old;
}
S(GetWindowLongPtrW) { RET(wlong(ARG(0), (int32_t)ARG(1), 0, 0, 8)); }
S(SetWindowLongPtrW) { RET(wlong(ARG(0), (int32_t)ARG(1), 1, ARG(2), 8)); }
S(GetWindowLongW) { RET(wlong(ARG(0), (int32_t)ARG(1), 0, 0, 4)); }
S(GetWindowLongA) { RET(wlong(ARG(0), (int32_t)ARG(1), 0, 0, 4)); }
S(GetWindowLongPtrA) { RET(wlong(ARG(0), (int32_t)ARG(1), 0, 0, 8)); }
S(GetDesktopWindow) { RET(0x10001); }
S(GetWindow) { RET(0); }
S(SetWindowLongW) { RET(wlong(ARG(0), (int32_t)ARG(1), 1, ARG(2), 4)); }

/* ---- activation and focus: Windows tells a window when it becomes the active/focused one
 * (UE3 keeps "window has focus" from these and drops input without it) ---- */
static void post_to(uint32_t tid, uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp);
static void send_msg(Cpu *c, uint64_t h, uint32_t msg, uint64_t wp, uint64_t lp) {
    Win *w = win_of(h); if (!w) return;
    if (w->tid == host_tid()) wndproc_call(c, w->proc, h, msg, wp, lp);
    else post_to(w->tid, h, msg, wp, lp);   /* another thread's window: it gets it from its queue */
}
static int app_active;
static void activate(Cpu *c, uint64_t h) {
    Win *w = win_of(h);
    if (!w || (w->style & 0x40000000u)) return;             /* WS_CHILD windows are not activated */
    uint64_t old = active_hwnd;
    if (old == h && app_active) return;
    if (old && old != h && win_of(old)) {
        send_msg(c, old, 0x06, 0, h);                       /* WM_ACTIVATE WA_INACTIVE */
        send_msg(c, old, 0x08, h, 0);                       /* WM_KILLFOCUS */
    }
    active_hwnd = focus_hwnd = h;
    if (!app_active) { app_active = 1; send_msg(c, h, 0x1C, 1, 0); }   /* WM_ACTIVATEAPP */
    send_msg(c, h, 0x86, 1, 0);                             /* WM_NCACTIVATE */
    send_msg(c, h, 0x06, 1, old != h ? old : 0);            /* WM_ACTIVATE WA_ACTIVE */
    send_msg(c, h, 0x07, old != h ? old : 0, 0);            /* WM_SETFOCUS */
    host_log("window %llx activated", (unsigned long long)h);
}
void activate_main(Cpu *c) { activate(c, main_hwnd); }
/* ShowWindow(hwnd, cmd): SW_HIDE 0, SW_SHOWNOACTIVATE 4, SW_SHOWMINNOACTIVE 7, SW_SHOWNA 8 do not activate */
S(ShowWindow) {
    uint32_t cmd = (uint32_t)ARG(1);
    if (cmd != 0 && cmd != 4 && cmd != 7 && cmd != 8) activate(c, ARG(0));
    RET(0);
}
S(UpdateWindow) { RET(1); }
S(InvalidateRect) { RET(1); }
/* SetWindowPos(hwnd, after, x, y, cx, cy, flags): SWP_SHOWWINDOW 0x40 shows it, and activates it
 * unless SWP_NOACTIVATE 0x10 */
S(SetWindowPos) {
    uint32_t f = (uint32_t)ARG(6);
    static int said; if (said++ < 10) host_log("SetWindowPos %llx flags %x", (unsigned long long)ARG(0), f);
    if (!(f & 0x10)) activate(c, ARG(0));
    RET(1);
}
S(SetWindowTextW) { RET(1); }
S(IsIconic) { RET(0); }
S(GetActiveWindow) { RET(active_hwnd); }
S(GetForegroundWindow) { RET(active_hwnd); }
S(GetFocus) { RET(focus_hwnd); }
S(GetTopWindow) { RET(main_hwnd); }
S(SetActiveWindow) { uint64_t o = active_hwnd; activate(c, ARG(0)); RET(o); }
S(SetFocus) {
    uint64_t o = focus_hwnd, h = ARG(0);
    if (h && h != o && win_of(h)) {
        if (o && win_of(o)) send_msg(c, o, 0x08, h, 0);    /* WM_KILLFOCUS */
        focus_hwnd = h; send_msg(c, h, 0x07, o, 0);         /* WM_SETFOCUS */
    }
    RET(o);
}
S(SetForegroundWindow) { activate(c, ARG(0)); RET(1); }
S(GetCapture) { RET(0); }
S(SetCapture) { RET(0); }
S(ReleaseCapture) { RET(1); }
S(GetWindowThreadProcessId) { Win *w = win_of(ARG(0)); if (ARG(1)) M4(ARG(1)) = 4242; RET(w ? w->tid : 0); }

static void put_rect(uint64_t o, int l, int t, int r, int b) {
    M4(o) = (uint32_t)l; M4(o + 4) = (uint32_t)t; M4(o + 8) = (uint32_t)r; M4(o + 12) = (uint32_t)b;
}
S(GetClientRect) { put_rect(ARG(1), 0, 0, (int)g_screen_w, (int)g_screen_h); RET(1); }
S(GetWindowRect) { put_rect(ARG(1), 0, 0, (int)g_screen_w, (int)g_screen_h); RET(1); }
S(AdjustWindowRect) { RET(1); }
S(SetRectEmpty) { put_rect(ARG(0), 0, 0, 0, 0); RET(1); }
/* the window sits at 0,0 on the only monitor: client = screen coordinates */
S(ClientToScreen) { RET(1); }
S(ScreenToClient) { RET(1); }
S(MapWindowPoints) { RET(0); }
/* WINDOWPLACEMENT: length, flags, showCmd, ptMinPosition +12, ptMaxPosition +20, rcNormalPosition +28 */
S(GetWindowPlacement) {
    uint64_t o = ARG(1); memset(GP(o + 4), 0, 40);
    M4(o + 8) = 1; put_rect(o + 28, 0, 0, (int)g_screen_w, (int)g_screen_h); RET(1);
}
S(SetWindowPlacement) { RET(1); }
S(MonitorFromWindow) { RET(0x00020001); }
/* MONITORINFO(EXW): cbSize, rcMonitor +4, rcWork +20, dwFlags +36, szDevice +40 */
S(GetMonitorInfoW) {
    uint64_t o = ARG(1);
    put_rect(o + 4, 0, 0, (int)g_screen_w, (int)g_screen_h); put_rect(o + 20, 0, 0, (int)g_screen_w, (int)g_screen_h);
    M4(o + 36) = 1;
    if (M4(o) >= 104) utf8_to_gw("\\\\.\\DISPLAY1", GP(o + 40), 32);
    RET(1);
}
S(GetSystemMetrics) {
    uint32_t i = (uint32_t)ARG(0);
    switch (i) {
    case 0: case 16: case 78: RET(g_screen_w);   /* SM_CXSCREEN, SM_CXFULLSCREEN, SM_CXVIRTUALSCREEN */
    case 1: case 17: case 79: RET(g_screen_h);
    case 80: RET(1);                             /* SM_CMONITORS */
    case 19: RET(1);                             /* SM_MOUSEPRESENT */
    case 43: RET(3);                             /* SM_CMOUSEBUTTONS */
    }
    RET(0);
}
/* SystemParametersInfoW(action, uiParam, pv, winIni) */
S(SystemParametersInfoW) {
    uint32_t a = (uint32_t)ARG(0); uint64_t pv = ARG(2);
    switch (a) {
    case 0x30: if (pv) put_rect(pv, 0, 0, (int)g_screen_w, (int)g_screen_h); RET(1);   /* SPI_GETWORKAREA */
    case 0x32: case 0x34: case 0x3A: if (pv) M4(pv + 4) = 0; RET(1);   /* GET FILTER/TOGGLE/STICKY KEYS: flags off */
    case 0x33: case 0x35: case 0x3B: RET(1);                              /* the matching SETs */
    }
    static int said; if (said++ < 20) host_log("SystemParametersInfoW(%x) not handled", a);
    RET(0);
}

/* ---- cursor ---- */
static int cursor_count;
int g_cursor_hidden;
S(ShowCursor) { cursor_count += ARG(0) ? 1 : -1; g_cursor_hidden = cursor_count < 0; RET((uint32_t)cursor_count); }
S(ClipCursor) { RET(1); }
S(GetClipCursor) { put_rect(ARG(0), 0, 0, (int)g_screen_w, (int)g_screen_h); RET(1); }
S(GetCursorPos) { M4(ARG(0)) = (uint32_t)g_cursor_x; M4(ARG(0) + 4) = (uint32_t)g_cursor_y; RET(1); }
S(SetCursorPos) {
    static int said, lx = -99999, ly;
    if ((int)ARG(0) != lx || (int)ARG(1) != ly) {
        lx = (int)ARG(0); ly = (int)ARG(1);
        if (said++ < 40) host_log("SetCursorPos %d,%d from %llx", lx, ly, (unsigned long long)M8(RSP));
    }
    g_cursor_x = (int)ARG(0); g_cursor_y = (int)ARG(1); RET(1);
}
/* CURSORINFO: cbSize, flags +4, hCursor +8, ptScreenPos +16 */
S(GetCursorInfo) {
    uint64_t o = ARG(0);
    M4(o + 4) = cursor_count >= 0 ? 1 : 0; M8(o + 8) = 0x00030001;
    M4(o + 16) = (uint32_t)g_cursor_x; M4(o + 20) = (uint32_t)g_cursor_y; RET(1);
}
S(SetCursor) { RET(0); }
S(LoadCursorW) { RET(0x00030001); }
S(LoadIconW) { RET(0x00030002); }
S(LoadImageW) { RET(0x00030003); }
S(GetKeyState) { RET(g_vk_down[ARG(0) & 0xff] ? 0xFF80u : 0); }
S(SendInput) { RET(ARG(0)); }

/* ---- message queue: posted messages and the platform layer's input ---- */
/* Like Win32, every thread has its own queue: a window's messages go to the thread that created
 * it (the splash thread waits for its WM_DESTROY while another thread also sits in GetMessageW). */
typedef struct { uint32_t tid, msg; uint64_t hwnd, wp, lp; } QMsg;
#define QMAX 512
static QMsg q[QMAX]; static int q_n;
static __thread int quit_posted; static __thread uint64_t quit_code;
static void post_to(uint32_t tid, uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    pthread_mutex_lock(&user_lock);
    if (q_n < QMAX) { QMsg *m = &q[q_n++]; m->tid = tid; m->hwnd = hwnd; m->msg = msg; m->wp = wp; m->lp = lp; }
    else { static int said; if (!said++) host_log("message queue full, dropping %x", msg); }
    pthread_mutex_unlock(&user_lock);
}
/* platform input and PostMessageW: to the window's thread (no window: the main window's thread) */
void user_post(uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    Win *w = win_of(hwnd ? hwnd : main_hwnd);
    post_to(w ? w->tid : 1, hwnd, msg, wp, lp);
}
S(PostMessageW) {
    uint64_t h = ARG(0);
    if (!h) { post_to(host_tid(), 0, (uint32_t)ARG(1), ARG(2), ARG(3)); RET(1); }
    Win *w = win_of(h);
    if (!w) { g_last_error = 1400; RET(0); }   /* ERROR_INVALID_WINDOW_HANDLE */
    post_to(w->tid, h, (uint32_t)ARG(1), ARG(2), ARG(3)); RET(1);
}
S(PostThreadMessageW) { post_to((uint32_t)ARG(0), 0, (uint32_t)ARG(1), ARG(2), ARG(3)); RET(1); }
S(PostQuitMessage) { quit_posted = 1; quit_code = ARG(0); RET_VOID(); }
/* MSG: hwnd +0, message +8, wParam +16, lParam +24, time +32, pt +36.
 * filter hwnd: 0 any, -1 thread messages only; msg range lo..hi (0,0 = all) */
static int take(uint64_t m, uint64_t fh, uint32_t lo, uint32_t hi, int remove) {
    uint32_t me = host_tid();
    pthread_mutex_lock(&user_lock);
    int got = 0;
    for (int i = 0; i < q_n; i++) {
        QMsg *e = &q[i];
        if (e->tid != me) continue;
        if (fh == (uint64_t)-1 ? e->hwnd != 0 : (fh && e->hwnd != fh)) continue;
        if ((lo || hi) && (e->msg < lo || e->msg > hi)) continue;
        memset(GP(m), 0, 48);
        M8(m) = e->hwnd; M4(m + 8) = e->msg; M8(m + 16) = e->wp; M8(m + 24) = e->lp;
        M4(m + 32) = (uint32_t)(host_time_ns() / 1000000);
        M4(m + 36) = (uint32_t)g_cursor_x; M4(m + 40) = (uint32_t)g_cursor_y;
        if (remove) { memmove(e, e + 1, (size_t)(q_n - i - 1) * sizeof *e); q_n--; }
        got = 1; break;
    }
    pthread_mutex_unlock(&user_lock);
    if (!got && quit_posted) {   /* WM_QUIT comes once the queue is empty */
        memset(GP(m), 0, 48); M4(m + 8) = 0x12; M8(m + 16) = quit_code;
        if (remove) quit_posted = 0;
        got = 1;
    }
    return got;
}
S(PeekMessageW) { RET(take(ARG(0), ARG(1), (uint32_t)ARG(2), (uint32_t)ARG(3), (ARG(4) & 1) != 0)); }
S(GetMessageW) {
    uint64_t m = ARG(0);
    while (!take(m, ARG(1), (uint32_t)ARG(2), (uint32_t)ARG(3), 1)) { struct timespec t = { 0, 1000000L }; nanosleep(&t, 0); }
    RET(M4(m + 8) == 0x12 ? 0 : 1);
}
S(TranslateMessage) { RET(0); }
S(DispatchMessageW) {
    uint64_t m = ARG(0); Win *w = win_of(M8(m));
    RET(w ? wndproc_call(c, w->proc, M8(m), M4(m + 8), M8(m + 16), M8(m + 24)) : 0);
}

/* ---- hooks, hotkeys, device notifications: accepted, never fire ---- */
S(SetWindowsHookExW) { RET(0x00050001); }
S(UnhookWindowsHookEx) { RET(1); }
S(CallNextHookEx) { RET(0); }
S(RegisterHotKey) { RET(1); }
S(UnregisterHotKey) { RET(1); }
S(RegisterDeviceNotificationW) { RET(0x00050002); }
S(UnregisterDeviceNotification) { RET(1); }

/* ---- clipboard: always empty ---- */
S(OpenClipboard) { RET(1); }
S(CloseClipboard) { RET(1); }
S(EmptyClipboard) { RET(1); }
S(GetClipboardData) { RET(0); }
S(SetClipboardData) { RET(ARG(1)); }

/* ---- painting and dialogs (crash reporter, splash): nothing is drawn ---- */
S(BeginPaint) { memset(ARGP(1), 0, 72); M8(ARG(1)) = 0x00040001; RET(0x00040001); }
S(EndPaint) { RET(1); }
S(FillRect) { RET(1); }
S(FrameRect) { RET(1); }
S(InvertRect) { RET(1); }
S(DrawStateW) { RET(1); }
S(DrawTextExW) { RET(16); }
S(DialogBoxParamW) { host_log("DialogBoxParamW(template %llx) refused", (unsigned long long)ARG(1)); RET((uint64_t)-1); }
S(EndDialog) { RET(1); }
S(GetDlgItem) { RET(0); }
S(SetDlgItemTextW) { RET(1); }
S(MessageBoxW) {
    char t[512] = "", m[4096] = "";
    if (ARG(2)) gw_to_utf8(GP(ARG(2)), t, sizeof t);
    if (ARG(1)) gw_to_utf8(GP(ARG(1)), m, sizeof m);
    host_log("MessageBox: %s: %s", t, m);
    RET(1);   /* IDOK */
}

S(MessageBoxA) { host_log("MessageBox: %s: %s", ARG(2) ? (char *)ARGP(2) : "", ARG(1) ? (char *)ARGP(1) : ""); RET(1); }

/* ---- IMM32: no input method ---- */
SI(ImmGetContext) { RET(0); }
SI(ImmReleaseContext) { RET(1); }
SI(ImmCreateContext) { RET(0x00060001); }
SI(ImmDestroyContext) { RET(1); }
SI(ImmAssociateContext) { RET(0); }
SI(ImmGetCompositionStringW) { RET(0); }

const ShimEnt shims_user[] = {
    E(RegisterClassExW), E(RegisterClassW), E(UnregisterClassW), E(CreateWindowExW), E(DestroyWindow),
    E(DefWindowProcW), E(CallWindowProcW), E(GetWindowLongPtrW), E(SetWindowLongPtrW), E(GetWindowLongW),
    E(GetWindowLongA), E(GetWindowLongPtrA), E(GetDesktopWindow), E(GetWindow),
    E(SetWindowLongW), E(ShowWindow), E(UpdateWindow), E(InvalidateRect), E(SetWindowPos), E(SetWindowTextW),
    E(IsIconic), E(GetActiveWindow), E(GetForegroundWindow), E(GetFocus), E(GetTopWindow), E(SetActiveWindow),
    E(SetFocus), E(SetForegroundWindow), E(GetCapture), E(SetCapture), E(ReleaseCapture),
    E(GetWindowThreadProcessId), E(GetClientRect), E(GetWindowRect), E(AdjustWindowRect), E(SetRectEmpty),
    E(ClientToScreen), E(ScreenToClient), E(MapWindowPoints), E(GetWindowPlacement), E(SetWindowPlacement),
    E(MonitorFromWindow), E(GetMonitorInfoW), E(GetSystemMetrics), E(SystemParametersInfoW), E(ShowCursor),
    E(ClipCursor), E(GetClipCursor), E(GetCursorPos), E(SetCursorPos), E(GetCursorInfo), E(SetCursor),
    E(LoadCursorW), E(LoadIconW), E(LoadImageW), E(GetKeyState), E(SendInput), E(PostMessageW),
    E(PostThreadMessageW), E(PostQuitMessage), E(PeekMessageW), E(GetMessageW), E(TranslateMessage),
    E(DispatchMessageW), E(SetWindowsHookExW), E(UnhookWindowsHookEx), E(CallNextHookEx), E(RegisterHotKey),
    E(UnregisterHotKey), E(RegisterDeviceNotificationW), E(UnregisterDeviceNotification), E(OpenClipboard),
    E(CloseClipboard), E(EmptyClipboard), E(GetClipboardData), E(SetClipboardData), E(BeginPaint), E(EndPaint),
    E(FillRect), E(FrameRect), E(InvertRect), E(DrawStateW), E(DrawTextExW), E(DialogBoxParamW), E(EndDialog),
    E(GetDlgItem), E(SetDlgItemTextW), E(MessageBoxW), E(MessageBoxA),
    EI(ImmGetContext), EI(ImmReleaseContext), EI(ImmCreateContext), EI(ImmDestroyContext), EI(ImmAssociateContext),
    EI(ImmGetCompositionStringW),
    { 0, 0, 0 }
};
