/* PC test host: saves a submitted OpenVR eye texture (a real ID3D11Texture2D on the PC) as PNG,
 * so test runs show what the game rendered without capturing the screen.
 * BL2VR_SHOT_FRAMES="120,600" saves frames 120 and 600 to E:\bl2vr\shots\frame_<n>_<eye>.png
 * (folder: BL2VR_SHOT_DIR). Called from the compositor's Submit on the game's render thread,
 * which owns the immediate context. */
#include "shim.h"
#include <string.h>
#include <math.h>

#if defined(_WIN32) && defined(__x86_64__)
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>

static uint32_t crc_tab[256];
static uint32_t crc32_(const uint8_t *p, size_t n, uint32_t c) {
    if (!crc_tab[1]) for (uint32_t i = 0; i < 256; i++) { uint32_t k = i; for (int j = 0; j < 8; j++) k = k & 1 ? 0xEDB88320u ^ (k >> 1) : k >> 1; crc_tab[i] = k; }
    c = ~c; while (n--) c = crc_tab[(c ^ *p++) & 0xff] ^ (c >> 8); return ~c;
}
static void be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static void chunk(FILE *f, const char *type, const uint8_t *d, uint32_t n) {
    uint8_t h[8]; be32(h, n); memcpy(h + 4, type, 4); fwrite(h, 1, 8, f);
    if (n) fwrite(d, 1, n, f);
    uint32_t c = crc32_((const uint8_t *)type, 4, 0); c = crc32_(d, n, c);
    uint8_t t[4]; be32(t, c); fwrite(t, 1, 4, f);
}
/* RGB rows -> PNG with stored (uncompressed) deflate blocks */
static int write_png(const char *path, const uint8_t *rgb, uint32_t w, uint32_t h) {
    FILE *f = fopen(path, "wb"); if (!f) return 0;
    static const uint8_t sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    fwrite(sig, 1, 8, f);
    uint8_t ihdr[13]; be32(ihdr, w); be32(ihdr + 4, h); ihdr[8] = 8; ihdr[9] = 2; ihdr[10] = ihdr[11] = ihdr[12] = 0;
    chunk(f, "IHDR", ihdr, 13);
    size_t raw_n = (size_t)h * (1 + 3 * (size_t)w);
    uint8_t *raw = malloc(raw_n);
    for (uint32_t y = 0; y < h; y++) { raw[y * (1 + 3 * (size_t)w)] = 0; memcpy(raw + y * (1 + 3 * (size_t)w) + 1, rgb + (size_t)y * w * 3, 3 * (size_t)w); }
    size_t nblk = (raw_n + 65534) / 65535, zn = 2 + raw_n + 5 * nblk + 4;
    uint8_t *z = malloc(zn), *q = z;
    *q++ = 0x78; *q++ = 0x01;
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < raw_n; i++) { a = (a + raw[i]) % 65521; b = (b + a) % 65521; }
    for (size_t o = 0; o < raw_n; o += 65535) {
        uint32_t n = (uint32_t)(raw_n - o < 65535 ? raw_n - o : 65535);
        *q++ = o + n >= raw_n; *q++ = (uint8_t)n; *q++ = (uint8_t)(n >> 8); *q++ = (uint8_t)~n; *q++ = (uint8_t)(~n >> 8);
        memcpy(q, raw + o, n); q += n;
    }
    be32(q, (b << 16) | a); q += 4;
    chunk(f, "IDAT", z, (uint32_t)(q - z));
    chunk(f, "IEND", 0, 0);
    fclose(f); free(raw); free(z);
    return 1;
}
static float half_to_float(uint16_t h) {
    uint32_t s = (uint32_t)(h >> 15) << 31, e = (h >> 10) & 31, m = h & 1023, u;
    if (!e) { if (!m) u = s; else { float v = ldexpf((float)m, -24); return s ? -v : v; } }
    else if (e == 31) u = s | 0x7f800000u | (m << 13);
    else u = s | ((e + 112) << 23) | (m << 13);
    float f; memcpy(&f, &u, 4); return f;
}
static uint8_t to8(float v) { if (!(v > 0)) return 0; if (v >= 1) return 255; return (uint8_t)(powf(v, 1.0f / 2.2f) * 255.0f + 0.5f); }

static int shot_due(uint64_t frame) {
    const char *s = getenv("BL2VR_SHOT_FRAMES");
    if (!s) return 0;
    while (*s) {
        char *e; unsigned long long v = strtoull(s, &e, 10);
        if (e == s) break;
        if (v == frame) return 1;
        s = *e ? e + 1 : e;
    }
    return 0;
}

/* ---- live mirror window (PC test host): the left eye of every 2nd frame, scaled to fit.
 * On unless BL2VR_MIRROR=0. Two staging textures: frame N is mapped while N+1 is copied, so the
 * game's render thread does not wait for the GPU. The window has its own thread and message loop. */
#define MW 960
#define MH 1056
static uint32_t mirror_px[MW * MH];
static int mirror_w = MW, mirror_h = MH, mirror_new;
static CRITICAL_SECTION mirror_cs;
static HWND mirror_hwnd;
static LRESULT CALLBACK mirror_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PAINT) {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); RECT r; GetClientRect(h, &r);
        BITMAPINFO bi; memset(&bi, 0, sizeof bi);
        bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
        EnterCriticalSection(&mirror_cs);
        bi.bmiHeader.biWidth = mirror_w; bi.bmiHeader.biHeight = -mirror_h;
        SetStretchBltMode(dc, HALFTONE);
        StretchDIBits(dc, 0, 0, r.right, r.bottom, 0, 0, mirror_w, mirror_h, mirror_px, &bi, DIB_RGB_COLORS, SRCCOPY);
        LeaveCriticalSection(&mirror_cs);
        EndPaint(h, &ps); return 0;
    }
    if (m == WM_CLOSE) { ShowWindow(h, SW_MINIMIZE); return 0; }   /* closing it does not stop the run */
    return DefWindowProcW(h, m, w, l);
}
static DWORD WINAPI mirror_thread(void *p) {
    (void)p;
    WNDCLASSW wc; memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = mirror_proc; wc.hInstance = GetModuleHandleW(0); wc.lpszClassName = L"bl2vr_mirror";
    wc.hCursor = LoadCursorW(0, (LPCWSTR)IDC_ARROW);
    RegisterClassW(&wc);
    RECT r = { 0, 0, 960, 528 };                    /* the eye images are 2880x1584 (16:8.8) */
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, 0);
    mirror_hwnd = CreateWindowExW(0, wc.lpszClassName, L"Borderlands 2 VR port - left eye (test mirror)",
                                  WS_OVERLAPPEDWINDOW | WS_VISIBLE, 40, 40, r.right - r.left, r.bottom - r.top, 0, 0, wc.hInstance, 0);
    SetTimer(mirror_hwnd, 1, 33, 0);
    MSG m;
    while (GetMessageW(&m, 0, 0, 0) > 0) {
        if (m.message == WM_TIMER && mirror_new) { mirror_new = 0; InvalidateRect(mirror_hwnd, 0, FALSE); }
        TranslateMessage(&m); DispatchMessageW(&m);
    }
    return 0;
}
static uint32_t px_bgra(DXGI_FORMAT f, const uint8_t *p) {
    switch (f) {
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        return (uint32_t)p[2] | (uint32_t)p[1] << 8 | (uint32_t)p[0] << 16;
    case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16;
    case DXGI_FORMAT_R10G10B10A2_UNORM: case DXGI_FORMAT_R10G10B10A2_TYPELESS: {
        uint32_t v; memcpy(&v, p, 4);
        return ((v >> 22) & 255) | (((v >> 12) & 255) << 8) | (((v >> 2) & 255) << 16); }
    case DXGI_FORMAT_R16G16B16A16_FLOAT: case DXGI_FORMAT_R16G16B16A16_TYPELESS: {
        uint16_t h[4]; memcpy(h, p, 8);
        return (uint32_t)to8(half_to_float(h[2])) | (uint32_t)to8(half_to_float(h[1])) << 8 | (uint32_t)to8(half_to_float(h[0])) << 16; }
    default: return 0xff00ff;
    }
}
static void mirror_submit(uint64_t frame, int eye, uint64_t tex_ptr) {
    static int state;              /* 0 unknown, 1 on, -1 off */
    static ID3D11Texture2D *st[2]; static D3D11_TEXTURE2D_DESC sd; static int filled[2];
    static uint32_t sw;            /* width of the copied region (left eye) */
    if (!state) {
        const char *e = getenv("BL2VR_MIRROR");
        state = e && e[0] == '0' ? -1 : 1;
        if (state > 0) { InitializeCriticalSection(&mirror_cs); CreateThread(0, 0, mirror_thread, 0, 0, 0); }
    }
    if (state < 0 || eye != 0 || (frame & 1)) return;
    ID3D11Texture2D *tex = (ID3D11Texture2D *)(uintptr_t)tex_ptr;
    ID3D11Device *dev = 0; ID3D11DeviceContext *ctx = 0;
    ID3D11Texture2D_GetDevice(tex, &dev);
    if (!dev) return;
    ID3D11Device_GetImmediateContext(dev, &ctx);
    D3D11_TEXTURE2D_DESC d; ID3D11Texture2D_GetDesc(tex, &d);
    if (d.SampleDesc.Count > 1) goto out;   /* the game resolves before Submit; MSAA not mirrored */
    uint32_t want_w = d.Width;
    if (!st[0] || sd.Height != d.Height || sd.Format != d.Format || sw != want_w) {
        for (int i = 0; i < 2; i++) { if (st[i]) ID3D11Texture2D_Release(st[i]); st[i] = 0; filled[i] = 0; }
        sd = d; sd.Width = want_w; sd.MipLevels = 1; sd.ArraySize = 1; sd.Usage = D3D11_USAGE_STAGING;
        sd.BindFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ; sd.MiscFlags = 0;
        for (int i = 0; i < 2; i++) if (FAILED(ID3D11Device_CreateTexture2D(dev, &sd, 0, &st[i]))) { state = -1; host_log("mirror: no staging texture"); goto out; }
        sw = want_w;
    }
    int cur = (int)((frame >> 1) & 1), prev = cur ^ 1;
    D3D11_BOX box = { 0, 0, 0, sw, d.Height, 1 };
    ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource *)st[cur], 0, 0, 0, 0, (ID3D11Resource *)tex, 0, &box);
    filled[cur] = 1;
    D3D11_MAPPED_SUBRESOURCE m;
    if (filled[prev] && SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st[prev], 0, D3D11_MAP_READ, 0, &m))) {
        uint32_t bpp = (sd.Format == DXGI_FORMAT_R16G16B16A16_FLOAT || sd.Format == DXGI_FORMAT_R16G16B16A16_TYPELESS) ? 8 : 4;
        uint32_t ow = sw < MW ? sw : MW, oh = sd.Height < MH ? sd.Height : MH;
        EnterCriticalSection(&mirror_cs);
        mirror_w = (int)ow; mirror_h = (int)oh;
        for (uint32_t y = 0; y < oh; y++) {
            const uint8_t *row = (const uint8_t *)m.pData + (size_t)(y * sd.Height / oh) * m.RowPitch;
            for (uint32_t x = 0; x < ow; x++) mirror_px[y * ow + x] = px_bgra(sd.Format, row + (size_t)(x * sw / ow) * bpp);
        }
        mirror_new = 1;
        LeaveCriticalSection(&mirror_cs);
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st[prev], 0);
    }
out:
    if (ctx) ID3D11DeviceContext_Release(ctx);
    ID3D11Device_Release(dev);
}

void vrshot_submit(uint64_t frame, int eye, uint64_t tex_ptr) {
    if (tex_ptr) mirror_submit(frame, eye, tex_ptr);
    if (!tex_ptr || !shot_due(frame)) return;
    ID3D11Texture2D *tex = (ID3D11Texture2D *)(uintptr_t)tex_ptr;
    ID3D11Device *dev = 0; ID3D11DeviceContext *ctx = 0;
    ID3D11Texture2D_GetDevice(tex, &dev);
    if (!dev) return;
    ID3D11Device_GetImmediateContext(dev, &ctx);
    D3D11_TEXTURE2D_DESC d; ID3D11Texture2D_GetDesc(tex, &d);
    D3D11_TEXTURE2D_DESC sd = d;
    sd.MipLevels = 1; sd.ArraySize = 1; sd.SampleDesc.Count = 1; sd.SampleDesc.Quality = 0;
    sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ; sd.MiscFlags = 0;
    ID3D11Texture2D *st = 0;
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &sd, 0, &st))) { host_log("vrshot: no staging texture (format %u)", d.Format); goto out; }
    if (d.SampleDesc.Count > 1) {
        D3D11_TEXTURE2D_DESC rd = sd; rd.Usage = D3D11_USAGE_DEFAULT; rd.CPUAccessFlags = 0;
        ID3D11Texture2D *rs = 0;
        ID3D11Device_CreateTexture2D(dev, &rd, 0, &rs);
        ID3D11DeviceContext_ResolveSubresource(ctx, (ID3D11Resource *)rs, 0, (ID3D11Resource *)tex, 0, d.Format);
        ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)rs);
        ID3D11Texture2D_Release(rs);
    } else {
        ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource *)st, 0, 0, 0, 0, (ID3D11Resource *)tex, 0, 0);
    }
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) { host_log("vrshot: map failed"); goto out; }
    uint8_t *rgb = malloc((size_t)d.Width * d.Height * 3);
    int ok = 1;
    for (uint32_t y = 0; y < d.Height; y++) {
        const uint8_t *row = (const uint8_t *)m.pData + (size_t)y * m.RowPitch;
        uint8_t *o = rgb + (size_t)y * d.Width * 3;
        for (uint32_t x = 0; x < d.Width; x++, o += 3) {
            switch (d.Format) {
            case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: case DXGI_FORMAT_R8G8B8A8_TYPELESS:
                o[0] = row[4 * x]; o[1] = row[4 * x + 1]; o[2] = row[4 * x + 2]; break;
            case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8A8_TYPELESS:
                o[0] = row[4 * x + 2]; o[1] = row[4 * x + 1]; o[2] = row[4 * x]; break;
            case DXGI_FORMAT_R10G10B10A2_UNORM: case DXGI_FORMAT_R10G10B10A2_TYPELESS: {
                uint32_t v; memcpy(&v, row + 4 * x, 4);
                o[0] = (uint8_t)((v & 1023) >> 2); o[1] = (uint8_t)(((v >> 10) & 1023) >> 2); o[2] = (uint8_t)(((v >> 20) & 1023) >> 2); break; }
            case DXGI_FORMAT_R16G16B16A16_FLOAT: case DXGI_FORMAT_R16G16B16A16_TYPELESS: {
                uint16_t h[4]; memcpy(h, row + 8 * x, 8);
                o[0] = to8(half_to_float(h[0])); o[1] = to8(half_to_float(h[1])); o[2] = to8(half_to_float(h[2])); break; }
            default: ok = 0; o[0] = o[1] = o[2] = 0;
            }
        }
    }
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
    if (!ok) host_log("vrshot: texture format %u not converted", d.Format);
    char path[600];
    const char *dir = getenv("BL2VR_SHOT_DIR"); if (!dir) dir = "E:\\bl2vr\\shots";
    CreateDirectoryA(dir, 0);
    snprintf(path, sizeof path, "%s\\frame_%llu_%s.png", dir, (unsigned long long)frame, eye ? "right" : "left");
    if (write_png(path, rgb, d.Width, d.Height)) host_log("vrshot: %s (%ux%u format %u)", path, d.Width, d.Height, d.Format);
    free(rgb);
out:
    if (st) ID3D11Texture2D_Release(st);
    if (ctx) ID3D11DeviceContext_Release(ctx);
    ID3D11Device_Release(dev);
}
#else
void vrshot_submit(uint64_t frame, int eye, uint64_t tex_ptr) { (void)frame; (void)eye; (void)tex_ptr; }
#endif
