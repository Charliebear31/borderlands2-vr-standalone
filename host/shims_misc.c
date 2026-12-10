/* Small system DLLs (Windows x64): GDI32 (splash/crash dialogs only, nothing is drawn),
 * ADVAPI32 (user name, an empty registry), ole32 (COM: no classes registered yet), SHELL32,
 * WINMM (timer), PSAPI (memory counters). */
#include "shim.h"
#include <time.h>

#define SG(name) static void shim_GDI32_##name(Cpu *c)
#define EG(name) { "GDI32", #name, shim_GDI32_##name }
#define SA(name) static void shim_ADVAPI32_##name(Cpu *c)
#define EA(name) { "ADVAPI32", #name, shim_ADVAPI32_##name }
#define SO(name) static void shim_OLE32_##name(Cpu *c)
#define EO(name) { "OLE32", #name, shim_OLE32_##name }
#define SS(name) static void shim_SHELL32_##name(Cpu *c)
#define ES(name) { "SHELL32", #name, shim_SHELL32_##name }
#define SW(name) static void shim_WINMM_##name(Cpu *c)
#define EW(name) { "WINMM", #name, shim_WINMM_##name }
#define SP(name) static void shim_PSAPI_##name(Cpu *c)
#define EP(name) { "PSAPI", #name, shim_PSAPI_##name }

/* ---- GDI32: objects are H_MISC handles (a DIB section keeps its pixel memory in p,
 * width | height << 32 in a, bits per pixel in b); stock objects are fixed values ---- */
#define STOCK(i) (0x00900000ull + (uint64_t)(i))
static uint64_t gdi_new(void) { return handle_new(H_MISC, 0); }
SG(CreateCompatibleDC) { RET(gdi_new()); }
SG(CreateDCA) { RET(gdi_new()); }
SG(DeleteDC) { if (handle_get(ARG(0), H_MISC)) handle_free(ARG(0)); RET(1); }
SG(CreateCompatibleBitmap) { RET(gdi_new()); }
SG(CreateFontIndirectW) { RET(gdi_new()); }
SG(CreatePen) { RET(gdi_new()); }
SG(CreateRectRgn) { RET(gdi_new()); }
SG(CreateSolidBrush) { RET(gdi_new()); }
/* CreateDIBSection(hdc, BITMAPINFO*, usage, void **bits, section, offset):
 * BITMAPINFOHEADER biWidth +4, biHeight +8, biBitCount +14 */
SG(CreateDIBSection) {
    uint64_t bmi = ARG(1), pbits = ARG(3);
    int32_t w = (int32_t)M4(bmi + 4), h = (int32_t)M4(bmi + 8); uint32_t bpp = M2(bmi + 14);
    if (w < 0) w = -w; if (h < 0) h = -h;
    uint64_t stride = (((uint64_t)w * bpp + 31) / 32) * 4;
    void *p = calloc(1, stride * (uint64_t)h + 16);
    uint64_t hd = handle_new(H_MISC, p);
    Handle *e = handle_get(hd, H_MISC);
    if (e) { e->a = (uint64_t)(uint32_t)w | (uint64_t)(uint32_t)h << 32; e->b = bpp; }
    if (pbits) M8(pbits) = GA(p);
    RET(hd);
}
SG(DeleteObject) {
    Handle *e = handle_get(ARG(0), H_MISC);
    if (e) { free(e->p); handle_free(ARG(0)); }
    RET(1);
}
/* GetObjectW(h, cb, BITMAP*): bmType, bmWidth +4, bmHeight +8, bmWidthBytes +12, bmPlanes +16,
 * bmBitsPixel +18, bmBits +24 */
SG(GetObjectW) {
    Handle *e = handle_get(ARG(0), H_MISC); uint64_t o = ARG(2);
    if (!e || !e->p || !o || ARG(1) < 32) RET(0);
    uint32_t w = (uint32_t)e->a, h = (uint32_t)(e->a >> 32), bpp = (uint32_t)e->b;
    memset(GP(o), 0, 32);
    M4(o + 4) = w; M4(o + 8) = h; M4(o + 12) = ((w * bpp + 31) / 32) * 4; M2(o + 16) = 1; M2(o + 18) = (uint16_t)bpp;
    M8(o + 24) = GA(e->p);
    RET(32);
}
SG(GetStockObject) { RET(STOCK(ARG(0))); }
SG(SelectObject) { RET(STOCK(0)); }
SG(SelectClipRgn) { RET(2); }        /* SIMPLEREGION */
SG(BitBlt) { RET(1); }
SG(GdiFlush) { RET(1); }
SG(GetDIBits) { RET(0); }
/* GetTextExtentPoint32W(hdc, text, n, SIZE*): a fixed 8x16 cell */
SG(GetTextExtentPoint32W) { M4(ARG(3)) = (uint32_t)(8 * ARG(2)); M4(ARG(3) + 4) = 16; RET(1); }
SG(TextOutW) { RET(1); }
SG(LineTo) { RET(1); }
SG(MoveToEx) { if (ARG(3)) M8(ARG(3)) = 0; RET(1); }
SG(Rectangle) { RET(1); }
SG(OffsetViewportOrgEx) { if (ARG(3)) M8(ARG(3)) = 0; RET(1); }
SG(SetViewportOrgEx) { if (ARG(3)) M8(ARG(3)) = 0; RET(1); }
SG(SetMapMode) { RET(1); }
SG(SetBkColor) { RET(0); }
SG(SetBkMode) { RET(1); }
SG(SetTextColor) { RET(0); }

/* ---- ADVAPI32 ---- */
/* GetUserNameW(buf, DWORD *len): len in characters including the terminator */
SA(GetUserNameW) {
    uint64_t b = ARG(0), pl = ARG(1);
    if (M4(pl) < 7) { M4(pl) = 7; g_last_error = 122; RET(0); }   /* ERROR_INSUFFICIENT_BUFFER */
    utf8_to_gw("Player", GP(b), M4(pl)); M4(pl) = 7; RET(1);
}
/* an empty registry: every key is missing (ERROR_FILE_NOT_FOUND) */
SA(RegOpenKeyExA) {
    static int said; if (said++ < 20 && ARG(1)) host_log("RegOpenKeyExA %s: not found", (char *)ARGP(1));
    if (ARG(4)) M8(ARG(4)) = 0;
    RET(2);
}
SA(RegQueryValueExA) { RET(2); }
SA(RegCloseKey) { RET(0); }

/* ---- ole32 ---- */
SO(CoInitialize) { RET(0); }
SO(CoInitializeEx) { RET(0); }
SO(CoUninitialize) { RET_VOID(); }
SO(CoFreeUnusedLibraries) { RET_VOID(); }
SO(CoSetProxyBlanket) { RET(0); }
SO(CoTaskMemAlloc) { RET(GA(malloc(ARG(0) ? ARG(0) : 1))); }
SO(CoTaskMemFree) { free(ARGP(0)); RET_VOID(); }
static void guid_str(const uint8_t *g, char *out) {
    uint32_t d1; uint16_t d2, d3; memcpy(&d1, g, 4); memcpy(&d2, g + 4, 2); memcpy(&d3, g + 6, 2);
    sprintf(out, "{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", d1, d2, d3,
            g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15]);
}
SO(CoCreateGuid) {
    static uint64_t s; if (!s) s = host_wall_ms() * 6364136223846793005ull + 1442695040888963407ull;
    uint8_t *g = ARGP(0);
    for (int i = 0; i < 16; i++) { s = s * 6364136223846793005ull + 1442695040888963407ull; g[i] = (uint8_t)(s >> 56); }
    g[7] = (uint8_t)((g[7] & 0x0f) | 0x40); g[8] = (uint8_t)((g[8] & 0x3f) | 0x80);
    RET(0);
}
SO(StringFromGUID2) {
    char s[48]; guid_str(ARGP(0), s);
    if ((int)ARG(2) < 39) RET(0);
    utf8_to_gw(s, ARGP(1), 39); RET(39);
}
/* CoCreateInstance(clsid, outer, ctx, iid, void **out): XAudio2 2.7 (xaudio2.c), nothing else */
int xaudio2_create(const uint8_t clsid[16], uint64_t out);
SO(CoCreateInstance) {
    if (ARG(0) && xaudio2_create(ARGP(0), ARG(4))) RET(0);
    char s[48]; guid_str(ARGP(0), s);
    host_log("CoCreateInstance %s: class not registered", s);
    if (ARG(4)) M8(ARG(4)) = 0;
    RET(0x80040154u);   /* REGDB_E_CLASSNOTREG */
}

/* ---- SHELL32 ---- */
/* CommandLineToArgvW(cmd, int *argc): Windows rules (quotes group, \" is a quote, 2n backslashes
 * before a quote are n). One malloc'd block: the pointer array, then the strings. */
SS(CommandLineToArgvW) {
    const gwchar *s = ARGP(0); size_t n = gw_len(s);
    gwchar *buf = malloc((n + 1) * sizeof(gwchar)); uint64_t *argv0 = malloc(sizeof(uint64_t) * (n / 2 + 2));
    int argc = 0; size_t bo = 0, i = 0;
    while (i < n) {
        while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
        if (i >= n) break;
        argv0[argc++] = bo;
        int inq = 0;
        while (i < n && (inq || (s[i] != ' ' && s[i] != '\t'))) {
            if (s[i] == '\\') {
                size_t k = 0; while (i < n && s[i] == '\\') { k++; i++; }
                if (i < n && s[i] == '"') { for (size_t j = 0; j < k / 2; j++) buf[bo++] = '\\'; if (k & 1) { buf[bo++] = '"'; i++; } }
                else for (size_t j = 0; j < k; j++) buf[bo++] = '\\';
            } else if (s[i] == '"') { inq = !inq; i++; }
            else buf[bo++] = s[i++];
        }
        buf[bo++] = 0;
    }
    size_t ptrs = sizeof(uint64_t) * (size_t)(argc + 1);
    uint8_t *blk = malloc(ptrs + bo * sizeof(gwchar) + 2);
    memcpy(blk + ptrs, buf, bo * sizeof(gwchar));
    for (int k = 0; k < argc; k++) ((uint64_t *)blk)[k] = GA(blk + ptrs + argv0[k] * sizeof(gwchar));
    ((uint64_t *)blk)[argc] = 0;
    free(buf); free(argv0);
    if (ARG(1)) M4(ARG(1)) = (uint32_t)argc;
    RET(GA(blk));
}
/* SHGetFolderPathW(hwnd, csidl, token, flags, out): the game's per-user folders live under
 * C:\Users\Player, which host_path maps to the port's user folder */
SS(SHGetFolderPathW) {
    uint32_t id = (uint32_t)ARG(1) & 0xff; const char *p;
    switch (id) {
    case 0x05: p = "C:\\Users\\Player\\Documents"; break;           /* CSIDL_PERSONAL */
    case 0x1a: p = "C:\\Users\\Player\\AppData\\Roaming"; break;    /* CSIDL_APPDATA */
    case 0x1c: p = "C:\\Users\\Player\\AppData\\Local"; break;      /* CSIDL_LOCAL_APPDATA */
    case 0x23: p = "C:\\ProgramData"; break;                        /* CSIDL_COMMON_APPDATA */
    case 0x2e: p = "C:\\Users\\Public\\Documents"; break;           /* CSIDL_COMMON_DOCUMENTS */
    default: host_log("SHGetFolderPathW csidl %x", id); p = "C:\\Users\\Player"; break;
    }
    utf8_to_gw(p, ARGP(4), 260);
    RET(0);
}
SS(ShellExecuteW) {
    char f[512] = ""; if (ARG(2)) gw_to_utf8(ARGP(2), f, sizeof f);
    host_log("ShellExecuteW %s: refused", f);
    RET(2);   /* <= 32: failed */
}

/* ---- WINMM ---- */
SW(timeBeginPeriod) { RET(0); }
SW(timeEndPeriod) { RET(0); }
SW(timeGetTime) { RET((uint32_t)(host_time_ns() / 1000000)); }

/* ---- PSAPI ---- */
/* GetProcessMemoryInfo(process, PROCESS_MEMORY_COUNTERS*, cb): cb, PageFaultCount, then 8-byte sizes
 * (PeakWorkingSetSize +8, WorkingSetSize +16, ... PagefileUsage +56, PeakPagefileUsage +64) */
SP(GetProcessMemoryInfo) {
    uint64_t o = ARG(1); uint32_t cb = (uint32_t)ARG(2);
    if (cb < 72) RET(0);
    memset(GP(o), 0, cb); M4(o) = cb;
    M8(o + 8) = M8(o + 16) = M8(o + 56) = M8(o + 64) = 1ull << 30;
    RET(1);
}

const ShimEnt shims_misc[] = {
    EG(CreateCompatibleDC), EG(CreateDCA), EG(DeleteDC), EG(CreateCompatibleBitmap), EG(CreateFontIndirectW),
    EG(CreatePen), EG(CreateRectRgn), EG(CreateSolidBrush), EG(CreateDIBSection), EG(DeleteObject), EG(GetObjectW),
    EG(GetStockObject), EG(SelectObject), EG(SelectClipRgn), EG(BitBlt), EG(GdiFlush), EG(GetDIBits),
    EG(GetTextExtentPoint32W), EG(TextOutW), EG(LineTo), EG(MoveToEx), EG(Rectangle), EG(OffsetViewportOrgEx),
    EG(SetViewportOrgEx), EG(SetMapMode), EG(SetBkColor), EG(SetBkMode), EG(SetTextColor),
    EA(GetUserNameW), EA(RegOpenKeyExA), EA(RegQueryValueExA), EA(RegCloseKey),
    EO(CoInitialize), EO(CoInitializeEx), EO(CoUninitialize), EO(CoFreeUnusedLibraries), EO(CoSetProxyBlanket),
    EO(CoTaskMemAlloc), EO(CoTaskMemFree), EO(CoCreateGuid), EO(StringFromGUID2), EO(CoCreateInstance),
    ES(CommandLineToArgvW), ES(SHGetFolderPathW), ES(ShellExecuteW),
    EW(timeBeginPeriod), EW(timeEndPeriod), EW(timeGetTime),
    EP(GetProcessMemoryInfo),
    { 0, 0, 0 }
};
