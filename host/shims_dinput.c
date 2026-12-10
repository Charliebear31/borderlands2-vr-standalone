/* DINPUT8: a DirectInput 8 stand-in (UE3's WinDrv reads the system mouse and keyboard through
 * it). DirectInput8Create hands out a host IDirectInput8W; CreateDevice makes GUID_SysMouse /
 * GUID_SysKeyboard devices whose state comes from the platform layer (g_vk_down, mouse deltas
 * in g_dinput_mouse_dx/dy/dz/buttons). No joysticks: controllers come in through XInput/VR.
 * COM calls: this in RCX, then RDX, R8, R9, stack. Slots with no implementation stop the run
 * with "<interface>!slot N", so only methods the game uses get written. */
#include "shim.h"
#include <string.h>

#define NSLOT 32
int g_dinput_mouse_dx, g_dinput_mouse_dy, g_dinput_mouse_dz;   /* accumulated since last read */
uint8_t g_dinput_mouse_btn[8];
extern uint8_t g_vk_down[256];

typedef struct { const char *name; Shim fn[NSLOT]; uint64_t vt; } Vt;
static uint64_t vt_make(Vt *v) {
    if (!v->vt) {
        uint64_t *t = calloc(NSLOT, 8);
        for (int i = 0; i < NSLOT; i++) { char n[32]; snprintf(n, sizeof n, "slot %d", i); t[i] = stub_new(v->name, strdup(n), v->fn[i]); }
        v->vt = GA(t);
    }
    return v->vt;
}

/* a device object: [0] vtable, [1] kind (0 mouse, 1 keyboard), [2] acquired */
static void d_AddRef(Cpu *c) { RET(1); }
static void d_Release(Cpu *c) { RET(0); }
static void d_QueryInterface(Cpu *c) { if (ARG(2)) M8(ARG(2)) = ARG(0); RET(0); }
static void d_GetCapabilities(Cpu *c) {          /* DIDEVCAPS: dwSize, dwFlags, dwDevType, dwAxes, dwButtons, dwPOVs */
    uint64_t o = ARG(0), p = ARG(1);
    int kb = (int)M8(o + 8);
    M4(p + 4) = 1;                                /* DIDC_ATTACHED */
    M4(p + 8) = kb ? 0x13 : 0x12;                 /* DI8DEVTYPE_KEYBOARD / DI8DEVTYPE_MOUSE */
    M4(p + 12) = kb ? 0 : 3;
    M4(p + 16) = kb ? 128 : 8;
    M4(p + 20) = 0;
    RET(0);
}
static void d_GetProperty(Cpu *c) { RET(0x80004001u); }                     /* E_NOTIMPL */
static void d_SetProperty(Cpu *c) { RET(0); }
static void d_Acquire(Cpu *c) { uint64_t o = ARG(0); int was = (int)M8(o + 16); M8(o + 16) = 1; RET(was ? 1 : 0); }
static void d_Unacquire(Cpu *c) { uint64_t o = ARG(0); int was = (int)M8(o + 16); M8(o + 16) = 0; RET(was ? 0 : 1); }

/* virtual-key -> DirectInput scan code (DIK_*) for the keys a game reads */
static uint8_t vk_to_dik(int vk) {
    if (vk >= 'A' && vk <= 'Z') {
        static const uint8_t az[26] = { 0x1E,0x30,0x2E,0x20,0x12,0x21,0x22,0x23,0x17,0x24,0x25,0x26,0x32,
                                        0x31,0x18,0x19,0x10,0x13,0x1F,0x14,0x16,0x2F,0x11,0x2D,0x15,0x2C };
        return az[vk - 'A'];
    }
    if (vk >= '1' && vk <= '9') return (uint8_t)(0x02 + vk - '1');
    if (vk >= 0x70 && vk <= 0x79) return (uint8_t)(0x3B + vk - 0x70);   /* F1-F10 */
    switch (vk) {
    case '0': return 0x0B; case 0x1B: return 0x01; case 0x08: return 0x0E; case 0x09: return 0x0F;
    case 0x0D: return 0x1C; case 0x20: return 0x39; case 0xA0: case 0x10: return 0x2A; case 0xA1: return 0x36;
    case 0xA2: case 0x11: return 0x1D; case 0xA3: return 0x9D; case 0xA4: case 0x12: return 0x38; case 0xA5: return 0xB8;
    case 0x26: return 0xC8; case 0x28: return 0xD0; case 0x25: return 0xCB; case 0x27: return 0xCD;
    case 0x2D: return 0xD2; case 0x2E: return 0xD3; case 0x24: return 0xC7; case 0x23: return 0xCF;
    case 0x21: return 0xC9; case 0x22: return 0xD1; case 0x7A: return 0x57; case 0x7B: return 0x58;
    case 0xC0: return 0x29; case 0xBD: return 0x0C; case 0xBB: return 0x0D;
    }
    return 0;
}
static void d_GetDeviceState(Cpu *c) {
    uint64_t o = ARG(0), p = ARG(2); uint32_t n = (uint32_t)ARG(1);
    memset(GP(p), 0, n);
    if (M8(o + 8)) {                              /* keyboard: 256 bytes, 0x80 = down */
        for (int vk = 1; vk < 256; vk++) if (g_vk_down[vk]) { uint8_t k = vk_to_dik(vk); if (k && k < n) M1(p + k) = 0x80; }
    } else {                                      /* DIMOUSESTATE(2): lX, lY, lZ, buttons */
        if (n >= 12) {
            M4(p) = (uint32_t)g_dinput_mouse_dx; M4(p + 4) = (uint32_t)g_dinput_mouse_dy; M4(p + 8) = (uint32_t)g_dinput_mouse_dz;
            g_dinput_mouse_dx = g_dinput_mouse_dy = g_dinput_mouse_dz = 0;
            for (uint32_t i = 0; i < 8 && 12 + i < n; i++) M1(p + 12 + i) = g_dinput_mouse_btn[i] ? 0x80 : 0;
        }
    }
    RET(0);
}
/* buffered input: none queued (the game also polls GetDeviceState) */
static void d_GetDeviceData(Cpu *c) { if (ARG(3)) M4(ARG(3)) = 0; RET(0); }
static void d_SetDataFormat(Cpu *c) { RET(0); }
static void d_SetEventNotification(Cpu *c) { RET(0); }
static void d_SetCooperativeLevel(Cpu *c) { RET(0); }
static void d_Poll(Cpu *c) { RET(1); }                                     /* DI_NOEFFECT: not a polled device */
static Vt dev_vt = { "IDirectInputDevice8W", { [0] = d_QueryInterface, [1] = d_AddRef, [2] = d_Release,
    [3] = d_GetCapabilities, [5] = d_GetProperty, [6] = d_SetProperty, [7] = d_Acquire, [8] = d_Unacquire,
    [9] = d_GetDeviceState, [10] = d_GetDeviceData, [11] = d_SetDataFormat, [12] = d_SetEventNotification,
    [13] = d_SetCooperativeLevel, [25] = d_Poll } };

/* IDirectInput8W */
static void i_CreateDevice(Cpu *c) {              /* (this, REFGUID, IDirectInputDevice8W **, outer) */
    uint32_t g = M4(ARG(1));
    if (g != 0x6F1D2B60u && g != 0x6F1D2B61u) {   /* GUID_SysMouse / GUID_SysKeyboard */
        host_log("DirectInput: CreateDevice of a device that is not there (%08x)", g);
        if (ARG(2)) M8(ARG(2)) = 0;
        RET(0x80040154u);                         /* DIERR_DEVICENOTREG */
    }
    uint64_t *o = calloc(4, 8);
    o[0] = vt_make(&dev_vt); o[1] = g == 0x6F1D2B61u;
    M8(ARG(2)) = GA(o);
    RET(0);
}
static void i_EnumDevices(Cpu *c) { RET(0); }     /* no game controllers through DirectInput */
static void i_GetDeviceStatus(Cpu *c) { uint32_t g = M4(ARG(1)); RET(g == 0x6F1D2B60u || g == 0x6F1D2B61u ? 0 : 1); }
static Vt di_vt = { "IDirectInput8W", { [0] = d_QueryInterface, [1] = d_AddRef, [2] = d_Release,
    [3] = i_CreateDevice, [4] = i_EnumDevices, [5] = i_GetDeviceStatus } };

static void shim_DINPUT8_DirectInput8Create(Cpu *c) {   /* (hinst, version, riid, ppv, outer) */
    static uint64_t *obj;
    if (!obj) { obj = calloc(2, 8); obj[0] = vt_make(&di_vt); }
    if (ARG(3)) M8(ARG(3)) = GA(obj);
    RET(0);
}

const ShimEnt shims_dinput[] = {
    { "DINPUT8", "DirectInput8Create", shim_DINPUT8_DirectInput8Create },
    { 0, 0, 0 }
};
