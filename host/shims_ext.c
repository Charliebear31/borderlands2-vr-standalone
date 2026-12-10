/* Third-party and optional DLLs, answered as "not available" for now so the game takes its own
 * fallback paths (Steam is in shims_steam.c): WINHTTP/WININET (offline), DINPUT8, gdiplus
 * (no splash image), d3d9/D3DCOMPILER_43 (D3D11 + shader cache are used), XAPOFX/X3DAudio,
 * bink2w64 (movies fail to open), openvr_api (no headset yet: the OpenXR layer replaces this).
 * tbbmalloc is real: aligned allocations on the host heap. */
#include "shim.h"

#define SX(dll, name) static void shim_##dll##_##name(Cpu *c)
#define EX(dll, name) { #dll, #name, shim_##dll##_##name }

/* ---- tbbmalloc: [raw pointer][size] stored just below the aligned block ---- */
static void *am(uint64_t size, uint64_t align) {
    if (align < 16) align = 16;
    uint8_t *raw = malloc(size + align + 16);
    if (!raw) return 0;
    uintptr_t p = ((uintptr_t)raw + 16 + align - 1) & ~(uintptr_t)(align - 1);
    ((void **)p)[-1] = raw; ((uint64_t *)p)[-2] = size;
    return (void *)p;
}
static void af(void *p) { if (p) free(((void **)p)[-1]); }
SX(TBBMALLOC, scalable_aligned_malloc) { RET(GA(am(ARG(0), ARG(1)))); }
SX(TBBMALLOC, scalable_aligned_free) { af(ARGP(0)); RET_VOID(); }
SX(TBBMALLOC, scalable_aligned_realloc) {
    void *old = ARGP(0); uint64_t size = ARG(1), align = ARG(2);
    if (!size) { af(old); RET(0); }
    void *n = am(size, align);
    if (old && n) { uint64_t os = ((uint64_t *)old)[-2]; memcpy(n, old, os < size ? os : size); af(old); }
    RET(GA(n));
}

/* ---- WINHTTP / WININET: offline (ERROR_INTERNET_CANNOT_CONNECT 12029) ---- */
#define OFFLINE(dll, name) SX(dll, name) { g_last_error = 12029; RET(0); }
OFFLINE(WINHTTP, WinHttpOpen) OFFLINE(WINHTTP, WinHttpConnect) OFFLINE(WINHTTP, WinHttpOpenRequest)
OFFLINE(WINHTTP, WinHttpSendRequest) OFFLINE(WINHTTP, WinHttpReceiveResponse) OFFLINE(WINHTTP, WinHttpQueryDataAvailable)
OFFLINE(WINHTTP, WinHttpReadData) OFFLINE(WINHTTP, WinHttpWriteData) OFFLINE(WINHTTP, WinHttpQueryHeaders)
OFFLINE(WINHTTP, WinHttpSetTimeouts) OFFLINE(WINHTTP, WinHttpCrackUrl)
SX(WINHTTP, WinHttpCloseHandle) { RET(1); }
SX(WINHTTP, WinHttpSetStatusCallback) { RET(0); }
OFFLINE(WININET, InternetOpenW) OFFLINE(WININET, InternetConnectW) OFFLINE(WININET, HttpOpenRequestW)
OFFLINE(WININET, HttpSendRequestW) OFFLINE(WININET, InternetReadFile) OFFLINE(WININET, InternetQueryOptionW)
OFFLINE(WININET, InternetSetOptionW) OFFLINE(WININET, InternetCrackUrlW)
SX(WININET, InternetCloseHandle) { RET(1); }
SX(WININET, InternetSetStatusCallbackW) { RET(0); }

/* ---- DINPUT8: shims_dinput.c ---- */

/* ---- gdiplus: GdiplusStartup fails (status 1 = GenericError) ---- */
SX(GDIPLUS, GdiplusStartup) { if (ARG(0)) M8(ARG(0)) = 0; RET(1); }
SX(GDIPLUS, GdipAlloc) { RET(GA(malloc(ARG(0) ? ARG(0) : 1))); }
SX(GDIPLUS, GdipFree) { free(ARGP(0)); RET_VOID(); }
SX(GDIPLUS, GdipCreateBitmapFromFile) { if (ARG(1)) M8(ARG(1)) = 0; RET(1); }
SX(GDIPLUS, GdipCreateHBITMAPFromBitmap) { if (ARG(1)) M8(ARG(1)) = 0; RET(1); }
SX(GDIPLUS, GdipCloneImage) { if (ARG(1)) M8(ARG(1)) = 0; RET(1); }
SX(GDIPLUS, GdipDisposeImage) { RET(0); }
SX(MSIMG32, AlphaBlend) { RET(1); }

/* ---- d3d9 / D3DCOMPILER_43 ---- */
SX(D3D9, Direct3DCreate9) { RET(0); }
SX(D3D9, D3DPERF_BeginEvent) { RET(0); }
SX(D3D9, D3DPERF_EndEvent) { RET(0); }
SX(D3D9, D3DPERF_SetOptions) { RET_VOID(); }
/* ---- d3dx9_43: matrix inverse (row-major 4x4 floats, as D3DX computes it: cofactors in
 * float), version check; the shader tools fail (the game uses its shader cache) ---- */
SX(D3DX9_43, D3DXMatrixInverse) {
    float *o = ARGP(0); uint64_t pdet = ARG(1); const float *m = ARGP(2);
    float inv[16];
    inv[0] = m[5]*m[10]*m[15] - m[5]*m[11]*m[14] - m[9]*m[6]*m[15] + m[9]*m[7]*m[14] + m[13]*m[6]*m[11] - m[13]*m[7]*m[10];
    inv[4] = -m[4]*m[10]*m[15] + m[4]*m[11]*m[14] + m[8]*m[6]*m[15] - m[8]*m[7]*m[14] - m[12]*m[6]*m[11] + m[12]*m[7]*m[10];
    inv[8] = m[4]*m[9]*m[15] - m[4]*m[11]*m[13] - m[8]*m[5]*m[15] + m[8]*m[7]*m[13] + m[12]*m[5]*m[11] - m[12]*m[7]*m[9];
    inv[12] = -m[4]*m[9]*m[14] + m[4]*m[10]*m[13] + m[8]*m[5]*m[14] - m[8]*m[6]*m[13] - m[12]*m[5]*m[10] + m[12]*m[6]*m[9];
    inv[1] = -m[1]*m[10]*m[15] + m[1]*m[11]*m[14] + m[9]*m[2]*m[15] - m[9]*m[3]*m[14] - m[13]*m[2]*m[11] + m[13]*m[3]*m[10];
    inv[5] = m[0]*m[10]*m[15] - m[0]*m[11]*m[14] - m[8]*m[2]*m[15] + m[8]*m[3]*m[14] + m[12]*m[2]*m[11] - m[12]*m[3]*m[10];
    inv[9] = -m[0]*m[9]*m[15] + m[0]*m[11]*m[13] + m[8]*m[1]*m[15] - m[8]*m[3]*m[13] - m[12]*m[1]*m[11] + m[12]*m[3]*m[9];
    inv[13] = m[0]*m[9]*m[14] - m[0]*m[10]*m[13] - m[8]*m[1]*m[14] + m[8]*m[2]*m[13] + m[12]*m[1]*m[10] - m[12]*m[2]*m[9];
    inv[2] = m[1]*m[6]*m[15] - m[1]*m[7]*m[14] - m[5]*m[2]*m[15] + m[5]*m[3]*m[14] + m[13]*m[2]*m[7] - m[13]*m[3]*m[6];
    inv[6] = -m[0]*m[6]*m[15] + m[0]*m[7]*m[14] + m[4]*m[2]*m[15] - m[4]*m[3]*m[14] - m[12]*m[2]*m[7] + m[12]*m[3]*m[6];
    inv[10] = m[0]*m[5]*m[15] - m[0]*m[7]*m[13] - m[4]*m[1]*m[15] + m[4]*m[3]*m[13] + m[12]*m[1]*m[7] - m[12]*m[3]*m[5];
    inv[14] = -m[0]*m[5]*m[14] + m[0]*m[6]*m[13] + m[4]*m[1]*m[14] - m[4]*m[2]*m[13] - m[12]*m[1]*m[6] + m[12]*m[2]*m[5];
    inv[3] = -m[1]*m[6]*m[11] + m[1]*m[7]*m[10] + m[5]*m[2]*m[11] - m[5]*m[3]*m[10] - m[9]*m[2]*m[7] + m[9]*m[3]*m[6];
    inv[7] = m[0]*m[6]*m[11] - m[0]*m[7]*m[10] - m[4]*m[2]*m[11] + m[4]*m[3]*m[10] + m[8]*m[2]*m[7] - m[8]*m[3]*m[6];
    inv[11] = -m[0]*m[5]*m[11] + m[0]*m[7]*m[9] + m[4]*m[1]*m[11] - m[4]*m[3]*m[9] - m[8]*m[1]*m[7] + m[8]*m[3]*m[5];
    inv[15] = m[0]*m[5]*m[10] - m[0]*m[6]*m[9] - m[4]*m[1]*m[10] + m[4]*m[2]*m[9] + m[8]*m[1]*m[6] - m[8]*m[2]*m[5];
    float det = m[0]*inv[0] + m[1]*inv[4] + m[2]*inv[8] + m[3]*inv[12];
    if (pdet) *(float *)GP(pdet) = det;
    if (det == 0.0f) RET(0);
    float r = 1.0f / det;
    for (int i = 0; i < 16; i++) o[i] = inv[i] * r;
    RET(GA(o));
}
SX(D3DX9_43, D3DXCheckVersion) { RET(1); }
SX(D3DX9_43, D3DXDebugMute) { RET(0); }
SX(D3DX9_43, D3DXCompileShader) { host_log("D3DXCompileShader refused"); RET(0x80004005u); }
SX(D3DX9_43, D3DXPreprocessShader) { RET(0x80004005u); }
SX(D3DX9_43, D3DXDisassembleShader) { RET(0x80004005u); }
SX(D3DX11_43, D3DX11CheckVersion) { RET(1); }        /* versions match */
SX(D3DCOMPILER_43, D3DCompile) { host_log("D3DCompile refused"); RET(0x80004005u); }
SX(D3DCOMPILER_43, D3DPreprocess) { RET(0x80004005u); }
SX(D3DCOMPILER_43, D3DReflect) { RET(0x80004005u); }

/* ---- XAPOFX / X3DAudio: no effects; X3DAudio handle zeroed, calculations leave outputs as given ---- */
SX(XAPOFX1_5, CreateFX) { if (ARG(1)) M8(ARG(1)) = 0; RET(0x80004005u); }
SX(X3DAUDIO1_7, X3DAudioInitialize) { if (ARG(2)) memset(ARGP(2), 0, 20); RET(0); }
SX(X3DAUDIO1_7, X3DAudioCalculate) { RET_VOID(); }

/* ---- bink2w64: a stand-in movie. The game must get a movie back (the intro after NEW GAME is
 * fatal without one), so BinkOpen gives a 64x64 movie of one frame that is already on its last
 * frame: the player shows nothing and moves on. BINK starts Width, Height, Frames, FrameNum,
 * LastFrameNum, FrameRate, FrameRateDiv (U32 each). ---- */
#define BINK_W 64
#define BINK_H 64
static int bink_said;
#define BLOG(...) do { if (bink_said++ < 60) host_log(__VA_ARGS__); } while (0)
SX(BINK2W64, BinkOpen) {
    char name[200] = ""; uint64_t p = ARG(0);
    for (int i = 0; p && i < 199 && M1(p + i); i++) name[i] = (char)M1(p + i);
    uint8_t *b = calloc(1, 4096);
    uint32_t *u = (uint32_t *)b;
    u[0] = BINK_W; u[1] = BINK_H; u[2] = 1; u[3] = 1; u[4] = 1; u[5] = 30; u[6] = 1;
    BLOG("BinkOpen %s flags %llx -> stand-in movie %llx", name, (unsigned long long)ARG(1), (unsigned long long)GA(b));
    RET(GA(b));
}
/* BINKFRAMEBUFFERS: TotalFrames, YABufferWidth, YABufferHeight, cRcBBufferWidth, cRcBBufferHeight,
 * FrameNum, then the plane sets (filled by the game) */
SX(BINK2W64, BinkGetFrameBuffersInfo) {
    BLOG("BinkGetFrameBuffersInfo %llx %llx", (unsigned long long)ARG(0), (unsigned long long)ARG(1));
    uint64_t f = ARG(1);
    if (f) { M4(f) = 1; M4(f + 4) = BINK_W; M4(f + 8) = BINK_H; M4(f + 12) = BINK_W / 2; M4(f + 16) = BINK_H / 2; M4(f + 20) = 0; }
    RET_VOID();
}
#define BLOGZ(name) SX(BINK2W64, name) { BLOG(#name " %llx %llx", (unsigned long long)ARG(0), (unsigned long long)ARG(1)); RET(0); }
BLOGZ(BinkSetSoundSystem) BLOGZ(BinkSetSoundSystem2) BLOGZ(BinkOpenDirectSound) BLOGZ(BinkOpenXAudio2)
BLOGZ(BinkGetRects) BLOGZ(BinkSetIOSize) BLOGZ(BinkGetKeyFrame) BLOGZ(BinkSetPan) BLOGZ(BinkNextFrame)
BLOGZ(BinkShouldSkip) BLOGZ(BinkWait) BLOGZ(BinkSetVolume) BLOGZ(BinkRegisterFrameBuffers) BLOGZ(BinkGoto)
BLOGZ(BinkSetSoundTrack) BLOGZ(BinkGetRealtime) BLOGZ(BinkDoFrame) BLOGZ(BinkPause)
SX(BINK2W64, BinkClose) { BLOG("BinkClose %llx", (unsigned long long)ARG(0)); if (ARG(0)) free(ARGP(0)); RET_VOID(); }

/* ---- openvr_api: shims_openvr.c ---- */

/* ---- WSOCK32 (imported by ordinal): WSAStartup works, the network is down ---- */
#define SO_(n) static void shim_WSOCK32_ordinal_##n(Cpu *c)
#define EO_(n) { "WSOCK32", "ordinal_" #n, shim_WSOCK32_ordinal_##n }
static __thread uint32_t wsa_error;
#define NETDOWN(n) SO_(n) { wsa_error = 10050; RET((uint64_t)-1); }   /* WSAENETDOWN, SOCKET_ERROR/INVALID_SOCKET */
/* WSAStartup(version, WSADATA*): wVersion, wHighVersion, ... 408 bytes on x64 */
SO_(115) { uint8_t *d = ARGP(1); memset(d, 0, 408); d[0] = d[2] = 2; d[1] = d[3] = 2; strcpy((char *)d + 16, "WinSock 2.0"); RET(0); }
SO_(116) { RET(0); }                                  /* WSACleanup */
SO_(111) { RET(wsa_error); }                          /* WSAGetLastError */
/* Sockets: BL2 always hosts its game (a listen server, even alone), and with no socket the
 * IpNetDriver fails and NEW GAME shows "Connection Failed". So sockets exist and work as a
 * private loopback with no one on it: bind/listen/options succeed, sends are dropped, nothing
 * ever arrives (WSAEWOULDBLOCK), connects are refused. No real network is touched.
 * WSOCK32 ordinals: 1 accept 2 bind 3 closesocket 4 connect 6 getsockname 7 getsockopt
 * 10 inet_addr 11 inet_ntoa 12 ioctlsocket 13 listen 16 recv 17 recvfrom 18 select 19 send 20 sendto 21 setsockopt 23 socket */
#define NLOG(...) do { static int n_; if (n_++ < 4) host_log("wsock: " __VA_ARGS__); } while (0)
static uint16_t sock_port[64];                        /* network order, per handle 0x100 + i */
static int nsock;
static int sock_ix(uint64_t s) { return s >= 0x100 && s < 0x100 + 64 ? (int)(s - 0x100) : -1; }
SO_(23) { NLOG("socket(af %d, type %d, proto %d)", (int)ARG(0), (int)ARG(1), (int)ARG(2)); if (nsock == 64) { wsa_error = 10024; RET((uint64_t)-1); } RET(0x100 + nsock++); }
SO_(2) {                                              /* bind(s, sockaddr_in *, len) */
    int i = sock_ix(ARG(0)); uint16_t p = ARG(1) ? M2(ARG(1) + 2) : 0;
    if (!p) { static uint16_t next = 0x611e; p = next; next += 0x100; }   /* 7777, 7778, ... (network order) */
    if (i >= 0) sock_port[i] = p;
    NLOG("bind port %u", (unsigned)__builtin_bswap16(p));
    RET(0);
}
SO_(6) {                                              /* getsockname(s, sockaddr_in *, int *len) */
    int i = sock_ix(ARG(0)); uint8_t *a = ARGP(1);
    if (!a) { wsa_error = 10014; RET((uint64_t)-1); }
    memset(a, 0, 16); a[0] = 2; memcpy(a + 2, &sock_port[i < 0 ? 0 : i], 2);
    a[4] = 127; a[7] = 1;
    if (ARG(2)) M4(ARG(2)) = 16;
    RET(0);
}
SO_(7) { if (ARG(3)) memset(ARGP(3), 0, ARG(4) ? M4(ARG(4)) : 4); RET(0); }   /* getsockopt: zeros */
SO_(21) { RET(0); }                                   /* setsockopt */
SO_(12) { if ((uint32_t)ARG(1) == 0x4004667fu && ARG(2)) M4(ARG(2)) = 0; RET(0); }   /* ioctlsocket (FIONREAD: 0 bytes) */
SO_(3) { RET(0); }                                    /* closesocket */
SO_(13) { RET(0); }                                   /* listen */
SO_(1) { wsa_error = 10035; RET((uint64_t)-1); }      /* accept: WSAEWOULDBLOCK */
SO_(16) { wsa_error = 10035; RET((uint64_t)-1); }     /* recv */
SO_(17) { wsa_error = 10035; RET((uint64_t)-1); }     /* recvfrom */
SO_(19) { RET((uint32_t)ARG(2)); }                    /* send: dropped */
SO_(20) { RET((uint32_t)ARG(2)); }                    /* sendto: dropped */
SO_(4) { NLOG("connect refused"); wsa_error = 10061; RET((uint64_t)-1); }   /* WSAECONNREFUSED */
SO_(18) {                                             /* select(n, r, w, e, timeout): writable at once, never readable */
    if (ARG(1)) M4(ARG(1)) = 0;
    if (ARG(3)) M4(ARG(3)) = 0;
    RET(ARG(2) ? M4(ARG(2)) : 0);
}
SO_(8) { uint32_t v = (uint32_t)ARG(0); RET(__builtin_bswap32(v)); }                 /* htonl */
SO_(14) { uint32_t v = (uint32_t)ARG(0); RET(__builtin_bswap32(v)); }                /* ntohl */
SO_(9) { uint16_t v = (uint16_t)ARG(0); RET(__builtin_bswap16(v)); }                 /* htons */
SO_(15) { uint16_t v = (uint16_t)ARG(0); RET(__builtin_bswap16(v)); }                /* ntohs */
/* inet_addr("a.b.c.d") -> network order, INADDR_NONE on error */
SO_(10) {
    const char *s = ARGP(0); unsigned a, b, cc, d;
    if (!s || sscanf(s, "%u.%u.%u.%u", &a, &b, &cc, &d) != 4 || a > 255 || b > 255 || cc > 255 || d > 255) RET(0xffffffffu);
    RET((uint32_t)(a | b << 8 | cc << 16 | d << 24));
}
/* inet_ntoa(in_addr by value) */
SO_(11) { static __thread char buf[20]; uint32_t v = (uint32_t)ARG(0); snprintf(buf, sizeof buf, "%u.%u.%u.%u", v & 255, v >> 8 & 255, v >> 16 & 255, v >> 24); RET(GA(buf)); }
/* gethostbyname: this machine's name and "localhost" are 127.0.0.1, anything else is not found.
 * hostent (x64): h_name 0, h_aliases 8, h_addrtype 16, h_length 18, h_addr_list 24 */
SO_(52) {
    const char *n = ARGP(0);
    NLOG("gethostbyname(%s)", n ? n : "(null)");
    if (!n || (strcmp(n, "bl2vr") && strcmp(n, "localhost") && *n)) { wsa_error = 11001; RET(0); }
    static uint8_t addr[4] = { 127, 0, 0, 1 };
    static uint64_t list[2], aliases[1];
    static uint8_t he[32];
    static const char name[] = "bl2vr";
    list[0] = GA(addr);
    memset(he, 0, sizeof he);
    uint64_t v = GA(name); memcpy(he, &v, 8);
    v = GA(aliases); memcpy(he + 8, &v, 8);
    he[16] = 2; he[18] = 4;
    v = GA(list); memcpy(he + 24, &v, 8);
    RET(GA(he));
}
SO_(57) { if ((int)ARG(1) < 6) { wsa_error = 10014; RET((uint64_t)-1); } strcpy(ARGP(0), "bl2vr"); RET(0); }   /* gethostname */

/* ---- XINPUT1_3 (by ordinal): no pad connected (ERROR_DEVICE_NOT_CONNECTED), unless a test
 * scripts one: BL2VR_PAD="frame:button[:frames],..." with a b x y start back up down left right
 * (frames = OpenVR frames, held 8 unless given) ---- */
uint64_t vr_frames(void);
typedef struct { uint64_t at, len; uint16_t bits; int said; } PadPress;
static PadPress pad[64]; static int npad = -1;
static void pad_parse(void) {
    npad = 0;
    const char *s = getenv("BL2VR_PAD");
    static const struct { const char *n; uint16_t b; } names[] = {
        { "up", 1 }, { "down", 2 }, { "left", 4 }, { "right", 8 }, { "start", 0x10 }, { "back", 0x20 },
        { "a", 0x1000 }, { "b", 0x2000 }, { "x", 0x4000 }, { "y", 0x8000 } };
    while (s && *s && npad < 64) {
        unsigned long long at = 0, len = 8; char btn[16] = ""; int used = 0;
        if (sscanf(s, "%llu:%15[^:,]%n", &at, btn, &used) < 2) break;
        s += used;
        if (*s == ':') { int u2 = 0; sscanf(s + 1, "%llu%n", &len, &u2); s += 1 + u2; }
        uint16_t b = 0;
        for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) if (!strcmp(btn, names[i].n)) b = names[i].b;
        pad[npad++] = (PadPress){ at, len, b, 0 };
        while (*s == ',' || *s == ' ') s++;
    }
    if (npad) host_log("XInput: %d scripted pad presses", npad);
}
/* BL2VR_SKIP_MOVIES=1 (launcher, Game Improvements): A on the right controller skips a movie.
 * The movie key handler (0x140c1a100) turns a key into A/Enter only for a gamepad (device type 3);
 * the VR controllers are type 5. So while a movie file is open, right A is also a pad A here.
 * The pad is "connected" only from that press until 1 s after it: a pad left connected put the
 * game in gamepad mode (both hands on long guns when jumping, user 2026-12-09). */
extern int g_movies_open;
static int skip_pad_seen;                              /* pad shown as connected now */
static uint16_t movie_skip_bits(void) {
    static int on = -1; static uint64_t until;
    if (on < 0) { const char *e = getenv("BL2VR_SKIP_MOVIES"); on = !e || *e == '1'; }   /* on unless switched off */
    if (!on) return 0;
    uint64_t now = host_time_ns();
    if (__atomic_load_n(&g_movies_open, __ATOMIC_SEQ_CST) > 0 && (g_touch.buttons & 1u)) {   /* ovrButton_A */
        if (!skip_pad_seen) host_log("movie: A pressed, skipping (pad A)");
        skip_pad_seen = 1; until = now + 1000000000ull;
        return 0x1000;
    }
    if (skip_pad_seen && now > until) { skip_pad_seen = 0; host_log("movie: pad unplugged again"); }
    return 0;
}
SX(XINPUT1_3, ordinal_2) {                             /* XInputGetState(user, XINPUT_STATE*) */
    if (npad < 0) pad_parse();
    uint16_t skip = ARG(0) == 0 ? movie_skip_bits() : 0;
    if (!npad && ARG(0) == 0 && (skip || skip_pad_seen)) {
        static uint32_t packet;
        uint64_t st = ARG(1);
        if (st) { memset(GP(st), 0, 16); M4(st) = ++packet; M2(st + 4) = skip; }
        RET(0);
    }
    if (!npad || ARG(0) != 0) RET(1167);
    uint64_t f = vr_frames(), st = ARG(1); uint16_t bits = skip;
    for (int i = 0; i < npad; i++)
        if (f >= pad[i].at && f < pad[i].at + pad[i].len) {
            bits |= pad[i].bits;
            if (!pad[i].said++) host_log("XInput: frame %llu pad buttons %x", (unsigned long long)f, pad[i].bits);
        }
    if (st) { memset(GP(st), 0, 16); M4(st) = (uint32_t)f; M2(st + 4) = bits; }
    RET(0);
}
SX(XINPUT1_3, ordinal_3) { RET(1167); }               /* XInputSetState */

/* ---- OLEAUT32 (by ordinal): BSTR = 4-byte byte length, UTF-16 text, terminator ---- */
SX(OLEAUT32, ordinal_2) {                             /* SysAllocString */
    const gwchar *s = ARGP(0); if (!s) RET(0);
    size_t n = gw_len(s); uint8_t *b = malloc(4 + 2 * n + 2);
    *(uint32_t *)b = (uint32_t)(2 * n); memcpy(b + 4, s, 2 * n + 2);
    RET(GA(b + 4));
}
SX(OLEAUT32, ordinal_6) { if (ARG(0)) free((uint8_t *)ARGP(0) - 4); RET_VOID(); }   /* SysFreeString */

/* ---- nvtt_64 (NVIDIA Texture Tools, C++ exports): option objects hold nothing; process()
 * fails and is logged (the shipped game has its textures compressed already) ---- */
static void nv_ctor(Cpu *c) { M8(RCX) = 0; RET(RCX); }
static void nv_void(Cpu *c) { RET_VOID(); }
static void nv_true(Cpu *c) { RET(1); }
static void nv_zero(Cpu *c) { RET(0); }
static void nv_process(Cpu *c) { static int said; if (said++ < 10) host_log("nvtt Compressor::process refused"); RET(0); }
#define NV(mangled, fn) { "NVTT_64", mangled, fn }

/* IPHLPAPI GetAdaptersInfo(buf, len*): no network adapters (ERROR_NO_DATA) */
SX(IPHLPAPI, GetAdaptersInfo) { RET(232); }
/* NTDLL NtSetInformationThread(thread, class, info, len): the game hides threads from debuggers
 * (class 0x11); nothing to do here. STATUS_SUCCESS. */
SX(NTDLL, NtSetInformationThread) { RET(0); }
/* NtQueryInformationProcess(process, class, buf, len, retlen): debugger checks answer "none".
 * 7 ProcessDebugPort -> 0; 0x1e ProcessDebugObjectHandle -> STATUS_PORT_NOT_SET;
 * 0x1f ProcessDebugFlags -> 1 (NoDebugInherit: not debugged) */
SX(NTDLL, NtQueryInformationProcess) {
    uint32_t cls = (uint32_t)ARG(1), len = (uint32_t)ARG(3);
    uint64_t buf = ARG(2), rl = M8(RSP + 0x28);
    if (buf && len) memset(GP(buf), 0, len);
    if (cls == 7 || cls == 0x1f) {
        if (cls == 0x1f && len >= 4) M4(buf) = 1;
        if (rl) M4(rl) = cls == 7 ? 8 : 4;
        RET(0);
    }
    if (cls == 0x1e) { if (rl) M4(rl) = 8; RET(0xC0000353u); }
    host_log("NtQueryInformationProcess class %u: not supported", cls);
    RET(0xC0000003u);                                  /* STATUS_INVALID_INFO_CLASS */
}

const ShimEnt shims_ext[] = {
    EX(IPHLPAPI, GetAdaptersInfo), EX(NTDLL, NtSetInformationThread), EX(NTDLL, NtQueryInformationProcess),
    NV("??0Compressor@nvtt@@QEAA@XZ", nv_ctor), NV("??0OutputOptions@nvtt@@QEAA@XZ", nv_ctor),
    NV("??0CompressionOptions@nvtt@@QEAA@XZ", nv_ctor), NV("??0InputOptions@nvtt@@QEAA@XZ", nv_ctor),
    NV("??1InputOptions@nvtt@@QEAA@XZ", nv_void), NV("??1CompressionOptions@nvtt@@QEAA@XZ", nv_void),
    NV("??1OutputOptions@nvtt@@QEAA@XZ", nv_void), NV("??1Compressor@nvtt@@QEAA@XZ", nv_void),
    NV("?process@Compressor@nvtt@@QEBA_NAEBUInputOptions@2@AEBUCompressionOptions@2@AEBUOutputOptions@2@@Z", nv_process),
    NV("?estimateSize@Compressor@nvtt@@QEBAHAEBUInputOptions@2@AEBUCompressionOptions@2@@Z", nv_zero),
    NV("?enableCudaAcceleration@Compressor@nvtt@@QEAAX_N@Z", nv_void),
    NV("?setErrorHandler@OutputOptions@nvtt@@QEAAXPEAUErrorHandler@2@@Z", nv_void),
    NV("?setOutputHandler@OutputOptions@nvtt@@QEAAXPEAUOutputHandler@2@@Z", nv_void),
    NV("?setOutputHeader@OutputOptions@nvtt@@QEAAX_N@Z", nv_void),
    NV("?setNormalMap@InputOptions@nvtt@@QEAAX_N@Z", nv_void),
    NV("?setColorWeights@CompressionOptions@nvtt@@QEAAXMMMM@Z", nv_void),
    NV("?setQuality@CompressionOptions@nvtt@@QEAAXW4Quality@2@@Z", nv_void),
    NV("?setFormat@CompressionOptions@nvtt@@QEAAXW4Format@2@@Z", nv_void),
    NV("?setFormat@InputOptions@nvtt@@QEAAXW4InputFormat@2@@Z", nv_void),
    NV("?setWrapMode@InputOptions@nvtt@@QEAAXW4WrapMode@2@@Z", nv_void),
    NV("?setGamma@InputOptions@nvtt@@QEAAXMM@Z", nv_void),
    NV("?setMipmapData@InputOptions@nvtt@@QEAA_NPEBXHHHHH@Z", nv_true),
    NV("?setMipmapGeneration@InputOptions@nvtt@@QEAAX_NH@Z", nv_void),
    NV("?setTextureLayout@InputOptions@nvtt@@QEAAXW4TextureType@2@HHH@Z", nv_void),
    EO_(115), EO_(116), EO_(111), EO_(1), EO_(2), EO_(3), EO_(4), EO_(6), EO_(7), EO_(10), EO_(13), EO_(16), EO_(17),
    EO_(18), EO_(19), EO_(20), EO_(21), EO_(23), EO_(8), EO_(14), EO_(9), EO_(15), EO_(11), EO_(12), EO_(52), EO_(57),
    EX(XINPUT1_3, ordinal_2), EX(XINPUT1_3, ordinal_3), EX(OLEAUT32, ordinal_2), EX(OLEAUT32, ordinal_6),
    EX(TBBMALLOC, scalable_aligned_malloc), EX(TBBMALLOC, scalable_aligned_free), EX(TBBMALLOC, scalable_aligned_realloc),
    EX(WINHTTP, WinHttpOpen), EX(WINHTTP, WinHttpConnect), EX(WINHTTP, WinHttpOpenRequest), EX(WINHTTP, WinHttpSendRequest),
    EX(WINHTTP, WinHttpReceiveResponse), EX(WINHTTP, WinHttpQueryDataAvailable), EX(WINHTTP, WinHttpReadData),
    EX(WINHTTP, WinHttpWriteData), EX(WINHTTP, WinHttpQueryHeaders), EX(WINHTTP, WinHttpSetTimeouts),
    EX(WINHTTP, WinHttpCrackUrl), EX(WINHTTP, WinHttpCloseHandle), EX(WINHTTP, WinHttpSetStatusCallback),
    EX(WININET, InternetOpenW), EX(WININET, InternetConnectW), EX(WININET, HttpOpenRequestW), EX(WININET, HttpSendRequestW),
    EX(WININET, InternetReadFile), EX(WININET, InternetQueryOptionW), EX(WININET, InternetSetOptionW),
    EX(WININET, InternetCrackUrlW), EX(WININET, InternetCloseHandle), EX(WININET, InternetSetStatusCallbackW),
    EX(GDIPLUS, GdiplusStartup), EX(GDIPLUS, GdipAlloc), EX(GDIPLUS, GdipFree), EX(GDIPLUS, GdipCreateBitmapFromFile),
    EX(GDIPLUS, GdipCreateHBITMAPFromBitmap), EX(GDIPLUS, GdipCloneImage), EX(GDIPLUS, GdipDisposeImage),
    EX(MSIMG32, AlphaBlend),
    EX(D3D9, Direct3DCreate9), EX(D3D9, D3DPERF_BeginEvent), EX(D3D9, D3DPERF_EndEvent), EX(D3D9, D3DPERF_SetOptions),
    EX(D3DX9_43, D3DXMatrixInverse), EX(D3DX9_43, D3DXCheckVersion), EX(D3DX9_43, D3DXDebugMute),
    EX(D3DX9_43, D3DXCompileShader), EX(D3DX9_43, D3DXPreprocessShader), EX(D3DX9_43, D3DXDisassembleShader),
    EX(D3DX11_43, D3DX11CheckVersion), EX(D3DCOMPILER_43, D3DCompile), EX(D3DCOMPILER_43, D3DPreprocess), EX(D3DCOMPILER_43, D3DReflect),
    EX(XAPOFX1_5, CreateFX), EX(X3DAUDIO1_7, X3DAudioInitialize), EX(X3DAUDIO1_7, X3DAudioCalculate),
    EX(BINK2W64, BinkOpen), EX(BINK2W64, BinkSetSoundSystem), EX(BINK2W64, BinkSetSoundSystem2),
    EX(BINK2W64, BinkOpenDirectSound), EX(BINK2W64, BinkOpenXAudio2), EX(BINK2W64, BinkGetRects),
    EX(BINK2W64, BinkSetIOSize), EX(BINK2W64, BinkGetKeyFrame), EX(BINK2W64, BinkSetPan), EX(BINK2W64, BinkNextFrame),
    EX(BINK2W64, BinkShouldSkip), EX(BINK2W64, BinkWait), EX(BINK2W64, BinkSetVolume),
    EX(BINK2W64, BinkRegisterFrameBuffers), EX(BINK2W64, BinkGoto), EX(BINK2W64, BinkSetSoundTrack),
    EX(BINK2W64, BinkGetRealtime), EX(BINK2W64, BinkDoFrame), EX(BINK2W64, BinkGetFrameBuffersInfo),
    EX(BINK2W64, BinkClose), EX(BINK2W64, BinkPause),
    { 0, 0, 0 }
};
