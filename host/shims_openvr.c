/* openvr_api.dll stand-in (OpenVR SDK v1.0.2: IVRSystem_012, IVRCompositor_016, IVROverlay_013,
 * IVRSettings_001, IVRChaperone_003, IVRRenderModels_005, IVRApplications_006, ...).
 * The game loads openvr_api.dll itself and asks VR_GetGenericInterface for each interface; every
 * interface here is a host object whose vtable slots are stubs (slot order = declaration order
 * in openvr.h v1.0.2, no base classes, no virtual destructors).
 *
 * The headset it describes is the one the port runs on: on the PC test host a fixed virtual
 * headset (head 1.7 m up, both controllers in front, nothing moves) whose eye images the
 * compositor keeps for the mirror window; on the Quest the OpenXR layer fills g_vr each frame
 * and takes the submitted eye textures.
 *
 * Calling convention notes (MSVC x64 member functions): this in RCX; a returned struct larger
 * than 8 bytes (HmdMatrix34_t, HmdMatrix44_t, DistortionCoordinates_t, HiddenAreaMesh_t) goes
 * through a hidden pointer in RDX and every other argument moves one slot right; float
 * arguments use the XMM register of their slot. */
#include "shim.h"
#include <string.h>
#include <math.h>
#include <time.h>

static uint32_t f32_bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float f32_from_bits(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

/* ---- the headset state (VrState in host.h; the Quest OpenXR layer, xr_quest.c, writes it) ---- */
VrState g_vr = {
    1440, 1584, 1.0f, 1.0f, 1.0f, 1.0f, 0.064f, 72.0f,
    { { 1, 0, 0, 0,     0, 1, 0, 1.7f,  0, 0, 1, 0 },
      { 1, 0, 0, -0.2f, 0, 1, 0, 1.3f,  0, 0, 1, -0.4f },
      { 1, 0, 0, 0.2f,  0, 1, 0, 1.3f,  0, 0, 1, -0.4f } },
    { 1, 1, 1 }, { 0 }, { 0 }, { { { 0 } } }, { 0 }, { { 0, 0, 1, 1 }, { 0, 0, 1, 1 } }, 0
};
uint64_t vr_frames(void) { return g_vr.frames; }

void vrshot_submit(uint64_t frame, int eye, uint64_t tex_ptr);   /* vrshot.c (PC test host) */

#define NSLOT 80
typedef struct { const char *name; Shim fn[NSLOT]; int nslot; Shim dflt; uint64_t obj; } VIface;
static void v_zero(Cpu *c) { RET(0); }
static uint64_t viface_obj(VIface *f) {
    if (!f->obj) {
        uint64_t *vt = calloc(NSLOT, 8);
        for (int i = 0; i < f->nslot; i++) {
            char n[32]; snprintf(n, sizeof n, "slot %d", i);
            vt[i] = stub_new(f->name, strdup(n), f->fn[i] ? f->fn[i] : f->dflt);
        }
        uint64_t *o = calloc(2, 8); o[0] = GA(vt);
        f->obj = GA(o);
    }
    return f->obj;
}

static const char *const empty = "";
static void ret_str(Cpu *c, const char *s) { RET(GA(s)); }
static void put_str(uint64_t dst, uint32_t cap, const char *s, uint32_t *need) {
    uint32_t n = (uint32_t)strlen(s) + 1;
    if (need) *need = n;
    if (dst && cap) { uint32_t k = n < cap ? n : cap; memcpy(GP(dst), s, k); M1(dst + k - 1) = 0; }
}
static void mat34(uint64_t dst, const float *m) { memcpy(GP(dst), m, 48); }
static const float ident34[12] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };

/* TrackedDevicePose_t: mDeviceToAbsoluteTracking[3][4], vVelocity, vAngularVelocity,
 * eTrackingResult, bPoseIsValid, bDeviceIsConnected (80 bytes) */
static void fill_pose(uint64_t p, uint32_t dev, float height_off) {
    memset(GP(p), 0, 80);
    if (dev < 3 && g_vr.connected[dev]) {
        float m[12]; memcpy(m, g_vr.pose[dev], 48); m[7] += height_off;
        mat34(p, m);
        M4(p + 72) = 200;                        /* TrackingResult_Running_OK */
        M1(p + 76) = 1; M1(p + 77) = 1;
    } else {
        M4(p + 72) = 1;                          /* TrackingResult_Uninitialized */
    }
}
static int g_origin = 1;                         /* TrackingUniverseStanding (0 = seated) */
static float origin_off(int origin) { return origin == 0 ? -g_vr.pose[0][7] : 0.0f; }

/* ================= IVRSystem_012 ================= */
static void s_GetRecommendedRenderTargetSize(Cpu *c) { if (ARG(1)) M4(ARG(1)) = g_vr.width; if (ARG(2)) M4(ARG(2)) = g_vr.height; RET_VOID(); }
static void raw(int eye, float *l, float *r, float *t, float *b) {
    (void)eye;
    *l = -g_vr.tan_l; *r = g_vr.tan_r; *t = -g_vr.tan_u; *b = g_vr.tan_d;
}
/* (this, ret*, eye, near, far, conv): HmdMatrix44_t, the same matrix openvr_api builds */
static void s_GetProjectionMatrix(Cpu *c) {
    uint64_t out = ARG(1); int eye = (int)ARG(2);
    float zn = XMMF(3), zf = f32_from_bits((uint32_t)ARG(4));
    uint32_t conv = (uint32_t)ARG(5);
    float l, r, t, b; raw(eye, &l, &r, &t, &b);
    float idx = 1.0f / (r - l), idy = 1.0f / (b - t), idz = 1.0f / (zf - zn), sx = r + l, sy = b + t;
    float m[16] = { 2 * idx, 0, sx * idx, 0,  0, 2 * idy, sy * idy, 0,  0, 0, -zf * idz, -zf * zn * idz,  0, 0, -1, 0 };
    if (conv == 1) { m[10] = -(zf + zn) * idz; m[11] = -2 * zf * zn * idz; }      /* API_OpenGL */
    memcpy(GP(out), m, 64);
    RET(out);
}
static void s_GetProjectionRaw(Cpu *c) {
    float l, r, t, b; raw((int)ARG(1), &l, &r, &t, &b);
    if (ARG(2)) M4(ARG(2)) = f32_bits(l);
    if (ARG(3)) M4(ARG(3)) = f32_bits(r);
    if (ARG(4)) M4(ARG(4)) = f32_bits(t);
    if (ARG(5)) M4(ARG(5)) = f32_bits(b);
    RET_VOID();
}
/* (this, ret*, eye, u, v): no lens distortion, every colour lands where it was */
static void s_ComputeDistortion(Cpu *c) {
    uint64_t out = ARG(1); float u = XMMF(3), v = f32_from_bits((uint32_t)ARG(4));
    for (int i = 0; i < 3; i++) { M4(out + 8 * i) = f32_bits(u); M4(out + 8 * i + 4) = f32_bits(v); }
    RET(out);
}
static void s_GetEyeToHeadTransform(Cpu *c) {
    uint64_t out = ARG(1); int eye = (int)ARG(2);
    float m[12]; memcpy(m, ident34, 48); m[3] = eye == 0 ? -g_vr.ipd / 2 : g_vr.ipd / 2;
    mat34(out, m);
    RET(out);
}
static uint64_t now_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
static uint64_t t0_ns;
static void s_GetTimeSinceLastVsync(Cpu *c) {
    uint64_t t = now_ns(); if (!t0_ns) t0_ns = t;
    double period = 1e9 / g_vr.hz, el = (double)(t - t0_ns);
    uint64_t n = (uint64_t)(el / period);
    if (ARG(1)) M4(ARG(1)) = f32_bits((float)((el - (double)n * period) / 1e9));
    if (ARG(2)) M8(ARG(2)) = n;
    RET(1);
}
static void s_GetDXGIOutputInfo(Cpu *c) { if (ARG(1)) M4(ARG(1)) = 0; RET_VOID(); }
/* (this, origin, predicted seconds, poses*, count) */
static void s_GetDeviceToAbsoluteTrackingPose(Cpu *c) {
    int origin = (int)ARG(1); uint64_t p = ARG(3); uint32_t n = (uint32_t)ARG(4);
    for (uint32_t i = 0; i < n; i++) fill_pose(p + 80ull * i, i, origin_off(origin));
    RET_VOID();
}
/* (this, ret*): seated zero pose in standing space = the head's spot on the floor plane */
static void s_GetSeatedZeroPoseToStanding(Cpu *c) {
    uint64_t out = ARG(1); float m[12]; memcpy(m, ident34, 48); m[7] = g_vr.pose[0][7];
    mat34(out, m); RET(out);
}
static void s_GetRawZeroPoseToStanding(Cpu *c) { uint64_t out = ARG(1); mat34(out, ident34); RET(out); }
/* (this, class, indices*, count, relativeTo) */
static void s_GetSortedTrackedDeviceIndicesOfClass(Cpu *c) {
    uint32_t cls = (uint32_t)ARG(1), cap = (uint32_t)ARG(3), n = 0; uint64_t out = ARG(2);
    for (uint32_t i = 0; i < 3; i++) {
        uint32_t k = i == 0 ? 1 : 2;
        if (k != cls || !g_vr.connected[i]) continue;
        if (out && n < cap) M4(out + 4ull * n) = i;
        n++;
    }
    RET(n);
}
static void s_GetTrackedDeviceActivityLevel(Cpu *c) { RET(1); }        /* k_EDeviceActivityLevel_UserInteraction */
static void s_ApplyTransform(Cpu *c) {                                   /* out = pose with transform applied */
    uint64_t out = ARG(1), in = ARG(2), tr = ARG(3);
    float a[12], b[12], r[12];
    memcpy(a, GP(tr), 48); memcpy(b, GP(in), 48);
    for (int i = 0; i < 3; i++) for (int j = 0; j < 4; j++)
        r[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j] + (j == 3 ? a[i * 4 + 3] : 0);
    memmove(GP(out), GP(in), 80); memcpy(GP(out), r, 48);
    RET_VOID();
}
static void s_GetTrackedDeviceIndexForControllerRole(Cpu *c) { uint32_t r = (uint32_t)ARG(1); RET(r == 1 ? 1 : r == 2 ? 2 : 0xFFFFFFFFu); }
static void s_GetControllerRoleForTrackedDeviceIndex(Cpu *c) { uint32_t d = (uint32_t)ARG(1); RET(d == 1 ? 1 : d == 2 ? 2 : 0); }
static void s_GetTrackedDeviceClass(Cpu *c) { uint32_t d = (uint32_t)ARG(1); RET(d >= 3 || !g_vr.connected[d] ? 0 : d == 0 ? 1 : 2); }
static void s_IsTrackedDeviceConnected(Cpu *c) { uint32_t d = (uint32_t)ARG(1); RET(d < 3 && g_vr.connected[d]); }

/* properties: (this, device, prop, [buf, size,] error*) */
static void prop_err(uint64_t e, uint32_t v) { if (e) M4(e) = v; }
static void s_GetBoolProp(Cpu *c) {
    static int said; if (said++ < 40) host_log("OpenVR: Bool prop %u dev %u", (unsigned)ARG(2), (unsigned)ARG(1));
    prop_err(ARG(3), 0); RET(0);
}
static void s_GetFloatProp(Cpu *c) {
    uint32_t p = (uint32_t)ARG(2); float v = 0; int ok = 1;
    if (p == 2002) v = g_vr.hz;                   /* Prop_DisplayFrequency_Float */
    else if (p == 2003) v = g_vr.ipd;             /* Prop_UserIpdMeters_Float */
    else if (p == 2001) v = 0.011f;               /* Prop_SecondsFromVsyncToPhotons_Float */
    else ok = 0;
    prop_err(ARG(3), ok ? 0 : 4);                 /* TrackedProp_UnknownProperty */
    RET_F(v);
}
static void s_GetInt32Prop(Cpu *c) {
    uint32_t d = (uint32_t)ARG(1), p = (uint32_t)ARG(2);
    if (p == 1029) { prop_err(ARG(3), 0); RET(d == 0 ? 1 : 2); }          /* Prop_DeviceClass_Int32 */
    /* Prop_Axis0..4Type_Int32 (3002..3006) on a Touch controller under SteamVR:
     * 0 joystick (2), 1 trigger (3), 2 grip (3), rest none */
    if (p >= 3002 && p <= 3006 && (d == 1 || d == 2)) {
        static const uint32_t ty[5] = { 2, 3, 3, 0, 0 };
        prop_err(ARG(3), 0); RET(ty[p - 3002]);
    }
    if (p == 3007 && (d == 1 || d == 2)) { prop_err(ARG(3), 0); RET(d); }  /* Prop_ControllerRoleHint_Int32 */
    static int said; if (said++ < 40) host_log("OpenVR: Int32 prop %u dev %u unknown", p, d);
    prop_err(ARG(3), 4); RET(0);
}
/* Prop_SupportedButtons_Uint64 (3001): system, menu(1), grip(2), A(7), joystick/pad(32), trigger(33) */
static void s_GetUint64Prop(Cpu *c) {
    uint32_t d = (uint32_t)ARG(1), p = (uint32_t)ARG(2);
    if (p == 3001 && (d == 1 || d == 2)) { prop_err(ARG(3), 0); RET(1ull | 2 | 4 | 0x80 | (1ull << 32) | (1ull << 33) | (1ull << 34)); }
    static int said; if (said++ < 40) host_log("OpenVR: Uint64 prop %u dev %u unknown", p, d);
    prop_err(ARG(3), 4); RET(0);
}
static void s_GetMatrix34Prop(Cpu *c) { uint64_t out = ARG(1); mat34(out, ident34); prop_err(ARG(4), 4); RET(out); }
static void s_GetStringProp(Cpu *c) {
    uint32_t d = (uint32_t)ARG(1), p = (uint32_t)ARG(2);
    const char *s = 0;
    /* BL2VR_HMD=vive: describe a Vive (lighthouse) instead of Touch controllers */
    static int vive = -1; if (vive < 0) { const char *e = getenv("BL2VR_HMD"); vive = e && !strcmp(e, "vive"); }
    if (vive) switch (p) {
    case 1000: s = "lighthouse"; break;
    case 1001: s = d == 0 ? "Vive MV" : "Vive. Controller MV"; break;
    case 1002: s = d == 0 ? "BL2VR-HMD" : d == 1 ? "BL2VR-LEFT" : "BL2VR-RIGHT"; break;
    case 1003: s = d == 0 ? "vive" : "vr_controller_vive_1_5"; break;
    case 1005: s = "HTC"; break;
    } else switch (p) {
    case 1000: s = "oculus"; break;                                             /* TrackingSystemName */
    case 1001: s = d == 0 ? "Oculus Quest2" : d == 1 ? "Oculus Quest2 (Left Controller)" : "Oculus Quest2 (Right Controller)"; break;
    case 1002: s = d == 0 ? "BL2VR-HMD" : d == 1 ? "BL2VR-LEFT" : "BL2VR-RIGHT"; break;
    case 1003: s = d == 0 ? "oculus_quest2" : d == 1 ? "oculus_quest2_controller_left" : "oculus_quest2_controller_right"; break;
    case 1005: s = "Oculus"; break;                                             /* ManufacturerName */
    }
    { static int said; if (said++ < 30) host_log("OpenVR: String prop %u dev %u -> %s (from %llx)", p, d, s ? s : "(unknown)", (unsigned long long)M8(RSP)); }
    if (!s) { prop_err(ARG(5), 4); if (ARG(3) && ARG(4)) M1(ARG(3)) = 0; RET(0); }
    uint32_t need; put_str(ARG(3), (uint32_t)ARG(4), s, &need);
    prop_err(ARG(5), (ARG(4) && need > (uint32_t)ARG(4)) ? 3 : 0);
    RET(need);
}
static void s_names(Cpu *c) { ret_str(c, empty); }
/* ---- events: VREvent_t = eventType, trackedDeviceIndex, eventAgeSeconds, data union (controller.button) ---- */
typedef struct { uint32_t type, dev, button; } VEvt;
static VEvt evq[64]; static int ev_n;
static pthread_mutex_t ev_lock = PTHREAD_MUTEX_INITIALIZER;
static void vr_event(uint32_t type, uint32_t dev, uint32_t button) {
    pthread_mutex_lock(&ev_lock);
    if (ev_n < 64) { evq[ev_n].type = type; evq[ev_n].dev = dev; evq[ev_n].button = button; ev_n++; }
    pthread_mutex_unlock(&ev_lock);
}
static int ev_take(uint64_t p, uint32_t size) {
    pthread_mutex_lock(&ev_lock);
    int got = ev_n > 0;
    if (got) {
        if (p && size >= 16) {
            memset(GP(p), 0, size);
            M4(p) = evq[0].type; M4(p + 4) = evq[0].dev; M4(p + 12) = evq[0].button;
        }
        memmove(evq, evq + 1, (size_t)(--ev_n) * sizeof *evq);
    }
    pthread_mutex_unlock(&ev_lock);
    return got;
}
/* PollNextEvent(this, event*, size); PollNextEventWithPose(this, origin, event*, size, pose*) */
#define VR_CALLER(what) do { static uint64_t seen[4]; uint64_t ra = M8(RSP); int k; \
    for (k = 0; k < 4 && seen[k] && seen[k] != ra; k++) {} \
    if (k < 4 && !seen[k]) { seen[k] = ra; host_log("OpenVR: %s called from %llx", what, (unsigned long long)ra); } } while (0)
static void s_PollNextEvent(Cpu *c) { VR_CALLER("PollNextEvent"); RET(ev_take(ARG(1), (uint32_t)ARG(2))); }
static void s_PollNextEventWithPose(Cpu *c) {
    VR_CALLER("PollNextEventWithPose");
    int got = ev_take(ARG(2), (uint32_t)ARG(3));
    if (ARG(4)) memset(GP(ARG(4)), 0, 80);
    RET(got);
}

/* real controllers (xr_quest.c): new button/touch bits, with press/touch events for the changes */
void vr_set_controller(int dev, uint64_t buttons, uint64_t touched, const float axis[5][2]) {
    if (dev < 1 || dev > 2) return;
    uint64_t pc = buttons ^ g_vr.buttons[dev], tc = touched ^ g_vr.touched[dev];
    for (uint32_t b = 0; b < 64; b++) {
        if (tc >> b & 1) vr_event(touched >> b & 1 ? 202 : 203, (uint32_t)dev, b);   /* ButtonTouch / Untouch */
        if (pc >> b & 1) vr_event(buttons >> b & 1 ? 200 : 201, (uint32_t)dev, b);   /* ButtonPress / Unpress */
    }
    g_vr.buttons[dev] = buttons; g_vr.touched[dev] = touched;
    memcpy(g_vr.axis[dev], axis, sizeof g_vr.axis[dev]);
}

/* Scripted input for tests: BL2VR_INPUT="frame:hand:button[:frames],..." with hand l|r, button
 * trigger|grip|menu|a|pad|system or a bit number; held for 8 frames unless given. */
typedef struct { uint64_t at, len; uint32_t dev, bit; int state; float ax, ay; } VPress;
static VPress presses[64]; static int npress = -1;
static uint64_t first_frame_ns;
/* the right controller sits at the head and points along (x, y, -1) in view tangents (x right, y up) */
static void set_aim(float ax, float ay) {
    float d[3] = { ax, ay, -1.f }, n = sqrtf(ax * ax + ay * ay + 1.f);
    float z[3] = { -d[0] / n, -d[1] / n, -d[2] / n };          /* device +Z points backwards */
    float x[3] = { z[2], 0.f, -z[0] };                         /* up x z */
    float xl = sqrtf(x[0] * x[0] + x[2] * x[2]); x[0] /= xl; x[2] /= xl;
    float y[3] = { z[1] * x[2] - z[2] * x[1], z[2] * x[0] - z[0] * x[2], z[0] * x[1] - z[1] * x[0] };
    float *m = g_vr.pose[2];
    for (int r = 0; r < 3; r++) { m[r * 4 + 0] = x[r]; m[r * 4 + 1] = y[r]; m[r * 4 + 2] = z[r]; m[r * 4 + 3] = g_vr.pose[0][r * 4 + 3]; }
    if (getenv("BL2VR_AIM_HEAD"))                              /* the head turns the same way (gaze tests) */
        for (int r = 0; r < 3; r++) { g_vr.pose[0][r * 4 + 0] = x[r]; g_vr.pose[0][r * 4 + 1] = y[r]; g_vr.pose[0][r * 4 + 2] = z[r]; }
}
static unsigned long long sweep_at, sweep_step;
static void input_script(void) {
    /* BL2VR_AIM_SWEEP=frame,step: from that frame the aim walks a 9x7 grid of view tangents
     * (-0.8..0.8 x, 0.6..-0.6 y), step frames per point */
    if (sweep_step && g_vr.frames >= sweep_at) {
        unsigned long long k = (g_vr.frames - sweep_at) / sweep_step;
        if (k < 63 && (g_vr.frames - sweep_at) % sweep_step == 0) {
            float ax = -0.8f + 0.2f * (float)(k % 9), ay = 0.6f - 0.2f * (float)(k / 9);
            set_aim(ax, ay);
            host_log("OpenVR: frame %llu aim %.1f,%.1f", (unsigned long long)g_vr.frames, ax, ay);
        }
    }
    if (npress < 0) {
        npress = 0; first_frame_ns = now_ns();
        /* BL2VR_AIM=x,y: fixed aim - the menus may be laser-pointer driven */
        const char *aim = getenv("BL2VR_AIM"); float ax, ay;
        if (aim && sscanf(aim, "%f,%f", &ax, &ay) == 2) {
            set_aim(ax, ay);
            host_log("OpenVR: right controller aims at %.2f,%.2f", ax, ay);
        }
        const char *sw = getenv("BL2VR_AIM_SWEEP");
        if (sw) sscanf(sw, "%llu,%llu", &sweep_at, &sweep_step);
        /* the headset is worn: SteamVR sends this on the proximity sensor; the game keeps a
         * "user present" flag from it (event loop at 0x1402f8250) */
        vr_event(103, 0, 0);   /* VREvent_TrackedDeviceUserInteractionStarted */
        const char *s = getenv("BL2VR_INPUT");
        while (s && *s && npress < 64) {
            char hand[8] = "", btn[16] = ""; unsigned long long at = 0, len = 8; int used = 0;
            if (sscanf(s, "%llu:%7[^:,]:%15[^:,]%n", &at, hand, btn, &used) < 3) break;
            s += used;
            if (*s == ':') { int u2 = 0; sscanf(s + 1, "%llu%n", &len, &u2); s += 1 + u2; }
            /* up/down/left/right = pad click with axis 0 pushed that way */
            float ax = !strcmp(btn, "left") ? -1.f : !strcmp(btn, "right") ? 1.f : 0.f;
            float ay = !strcmp(btn, "up") ? 1.f : !strcmp(btn, "down") ? -1.f : 0.f;
            uint32_t bit = !strcmp(btn, "trigger") ? 33 : !strcmp(btn, "grip") ? 2 : !strcmp(btn, "menu") ? 1 :
                           !strcmp(btn, "a") ? 7 : (!strcmp(btn, "pad") || ax != 0.f || ay != 0.f) ? 32 :
                           !strcmp(btn, "system") ? 0 : (uint32_t)atoi(btn);
            VPress *p = &presses[npress++];
            p->at = at; p->len = len; p->dev = hand[0] == 'l' ? 1 : 2; p->bit = bit; p->state = 0;
            p->ax = ax; p->ay = ay;
            while (*s == ',' || *s == ' ') s++;
        }
        if (npress) host_log("OpenVR: %d scripted presses", npress);
    }
    for (int i = 0; i < npress; i++) {
        VPress *p = &presses[i];
        if (p->state == 0 && g_vr.frames >= p->at) {
            g_vr.buttons[p->dev] |= 1ull << p->bit; g_vr.touched[p->dev] |= 1ull << p->bit;
            { extern volatile int g_log_files_now; g_log_files_now = 1; }
            if (p->bit == 33) g_vr.axis[p->dev][1][0] = 1.0f;
            if (p->bit == 32) { g_vr.axis[p->dev][0][0] = p->ax; g_vr.axis[p->dev][0][1] = p->ay; }
            vr_event(200, p->dev, p->bit);   /* VREvent_ButtonPress */
            host_log("OpenVR: frame %llu (%.1f s after the first frame) press dev %u button %u", (unsigned long long)g_vr.frames,
                     (double)(now_ns() - first_frame_ns) / 1e9, p->dev, p->bit);
            p->state = 1;
        } else if (p->state == 1 && g_vr.frames >= p->at + p->len) {
            g_vr.buttons[p->dev] &= ~(1ull << p->bit); g_vr.touched[p->dev] &= ~(1ull << p->bit);
            if (p->bit == 33) g_vr.axis[p->dev][1][0] = 0.0f;
            if (p->bit == 32) { g_vr.axis[p->dev][0][0] = 0.0f; g_vr.axis[p->dev][0][1] = 0.0f; }
            vr_event(201, p->dev, p->bit);   /* VREvent_ButtonUnpress */
            p->state = 2;
        }
    }
}
static void s_GetHiddenAreaMesh(Cpu *c) { uint64_t out = ARG(1); M8(out) = 0; M4(out + 8) = 0; RET(out); }
/* VRControllerState_t: unPacketNum, ulButtonPressed, ulButtonTouched, rAxis[5] (64 bytes) */
static void ctrl_state(uint64_t p, uint32_t d) {
    static int said[4];
    if (d < 4 && !said[d]++) host_log("OpenVR: first controller state read, device %u", d);
    memset(GP(p), 0, 64);
    if (d >= 3) return;
    M4(p) = (uint32_t)g_vr.frames;
    M8(p + 8) = g_vr.buttons[d]; M8(p + 16) = g_vr.touched[d];
    memcpy(GP(p + 24), g_vr.axis[d], 40);
}
static void s_GetControllerState(Cpu *c) { VR_CALLER("GetControllerState"); uint32_t d = (uint32_t)ARG(1); ctrl_state(ARG(2), d); RET(d < 3 && g_vr.connected[d]); }
/* (this, origin, device, state*, pose*) */
static void s_GetControllerStateWithPose(Cpu *c) {
    VR_CALLER("GetControllerStateWithPose");
    uint32_t d = (uint32_t)ARG(2); ctrl_state(ARG(3), d);
    if (ARG(4)) fill_pose(ARG(4), d, origin_off((int)ARG(1)));
    RET(d < 3 && g_vr.connected[d]);
}
static void s_void(Cpu *c) { RET_VOID(); }
static void s_one(Cpu *c) { RET(1); }
static VIface sys = { "IVRSystem_012", {
    [0] = s_GetRecommendedRenderTargetSize, [1] = s_GetProjectionMatrix, [2] = s_GetProjectionRaw,
    [3] = s_ComputeDistortion, [4] = s_GetEyeToHeadTransform, [5] = s_GetTimeSinceLastVsync, [6] = v_zero,
    [7] = s_GetDXGIOutputInfo, [8] = v_zero, [9] = v_zero, [10] = s_GetDeviceToAbsoluteTrackingPose, [11] = s_void,
    [12] = s_GetSeatedZeroPoseToStanding, [13] = s_GetRawZeroPoseToStanding, [14] = s_GetSortedTrackedDeviceIndicesOfClass,
    [15] = s_GetTrackedDeviceActivityLevel, [16] = s_ApplyTransform, [17] = s_GetTrackedDeviceIndexForControllerRole,
    [18] = s_GetControllerRoleForTrackedDeviceIndex, [19] = s_GetTrackedDeviceClass, [20] = s_IsTrackedDeviceConnected,
    [21] = s_GetBoolProp, [22] = s_GetFloatProp, [23] = s_GetInt32Prop, [24] = s_GetUint64Prop, [25] = s_GetMatrix34Prop,
    [26] = s_GetStringProp, [27] = s_names, [28] = s_PollNextEvent, [29] = s_PollNextEventWithPose, [30] = s_names,
    [31] = s_GetHiddenAreaMesh, [32] = s_GetControllerState, [33] = s_GetControllerStateWithPose, [34] = s_void,
    [35] = s_names, [36] = s_names, [37] = s_one, [38] = s_void, [39] = v_zero, [40] = v_zero, [41] = v_zero,
    [42] = s_void, [43] = s_void }, 44, 0 };

/* ================= IVRCompositor_016 ================= */
static void c_SetTrackingSpace(Cpu *c) { g_origin = (int)ARG(1); RET_VOID(); }
static void c_GetTrackingSpace(Cpu *c) { RET((uint32_t)g_origin); }
static uint64_t next_frame_ns;
/* (this, render poses*, n, game poses*, n): paces the game to the display rate */
static void c_WaitGetPoses(Cpu *c) {
    { static int said; uint64_t ge = M8(0x141dc3f60ULL);       /* GEngine: who answers "is this a Vive" (vtable 0x2a8) */
      if (ge && !said++) host_log("OpenVR: GEngine %llx vtable %llx slot 0x2a8 -> %llx", (unsigned long long)ge,
          (unsigned long long)M8(ge), (unsigned long long)M8(M8(ge) + 0x2a8));
      static int said2; uint64_t xd = ge ? M8(ge + 0x8d0) : 0;  /* GEngine->XRDevice: vtable 0xe8 == 3 means Vive */
      if (xd && !said2++) host_log("OpenVR: XRDevice %llx vtable %llx slot 0xe8 -> %llx", (unsigned long long)xd,
          (unsigned long long)M8(xd), (unsigned long long)M8(M8(xd) + 0xe8)); }
    if (!xr_frame_begin()) {                      /* no OpenXR session yet: pace by the clock */
        uint64_t period = (uint64_t)(1e9 / g_vr.hz), t = now_ns();
        if (!next_frame_ns || t > next_frame_ns + period) next_frame_ns = t;
        while ((t = now_ns()) < next_frame_ns) {
            uint64_t left = next_frame_ns - t;
            struct timespec ts = { 0, (long)(left > 2000000 ? left - 1000000 : 200000) };
            nanosleep(&ts, 0);
        }
        next_frame_ns += period;
    }
    g_vr.frames++;
    input_script();
    for (uint32_t i = 0; i < (uint32_t)ARG(2); i++) fill_pose(ARG(1) + 80ull * i, i, origin_off(g_origin));
    for (uint32_t i = 0; i < (uint32_t)ARG(4); i++) fill_pose(ARG(3) + 80ull * i, i, origin_off(g_origin));
    RET(0);
}
static void c_GetLastPoses(Cpu *c) {
    for (uint32_t i = 0; i < (uint32_t)ARG(2); i++) fill_pose(ARG(1) + 80ull * i, i, origin_off(g_origin));
    for (uint32_t i = 0; i < (uint32_t)ARG(4); i++) fill_pose(ARG(3) + 80ull * i, i, origin_off(g_origin));
    RET(0);
}
static void c_GetLastPoseForTrackedDeviceIndex(Cpu *c) {
    uint32_t d = (uint32_t)ARG(1);
    if (ARG(2)) fill_pose(ARG(2), d, origin_off(g_origin));
    if (ARG(3)) fill_pose(ARG(3), d, origin_off(g_origin));
    RET(0);
}
/* (this, eye, Texture_t { handle, eType, eColorSpace } *, bounds*, flags) */
static void c_Submit(Cpu *c) {
    uint32_t eye = (uint32_t)ARG(1) & 1; uint64_t tex = ARG(2), b = ARG(3);
    if (!tex) RET(101);                           /* VRCompositorError_InvalidTexture */
    if (!g_vr.eye_tex[eye]) host_log("OpenVR: first Submit eye %u texture %llx type %u", eye, (unsigned long long)M8(tex), M4(tex + 8));
    g_vr.eye_tex[eye] = M8(tex);
    vrshot_submit(g_vr.frames, (int)eye, M8(tex));
    if (b) memcpy(g_vr.eye_bounds[eye], GP(b), 16);
    else { g_vr.eye_bounds[eye][0] = 0; g_vr.eye_bounds[eye][1] = 0; g_vr.eye_bounds[eye][2] = 1; g_vr.eye_bounds[eye][3] = 1; }
    xr_submit((int)eye, M8(tex), g_vr.eye_bounds[eye]);
    RET(0);
}
/* Compositor_FrameTiming: m_nSize first; filled with "on time" */
static void c_GetFrameTiming(Cpu *c) {
    uint64_t p = ARG(1); if (!p) RET(0);
    uint32_t n = M4(p); if (n < 8 || n > 512) n = 8;
    memset(GP(p + 4), 0, n - 4);
    M4(p + 4) = (uint32_t)g_vr.frames; M4(p + 8) = 1;
    RET(1);
}
static void c_GetFrameTimeRemaining(Cpu *c) { RET_F(0.005f); }
static void c_GetCumulativeStats(Cpu *c) { if (ARG(1)) memset(GP(ARG(1)), 0, (uint32_t)ARG(2)); RET_VOID(); }
static void c_GetMirrorTextureD3D11(Cpu *c) { if (ARG(3)) M8(ARG(3)) = 0; RET(100); }   /* RequestFailed */
static VIface comp = { "IVRCompositor_016", {
    [0] = c_SetTrackingSpace, [1] = c_GetTrackingSpace, [2] = c_WaitGetPoses, [3] = c_GetLastPoses,
    [4] = c_GetLastPoseForTrackedDeviceIndex, [5] = c_Submit, [6] = s_void, [7] = s_void, [8] = c_GetFrameTiming,
    [9] = c_GetFrameTimeRemaining, [10] = c_GetCumulativeStats, [11] = s_void, [12] = s_void, [13] = v_zero,
    [14] = s_void, [15] = s_void, [16] = s_void, [17] = s_void, [18] = s_one, [19] = v_zero, [20] = v_zero,
    [21] = s_one, [22] = s_void, [23] = s_void, [24] = v_zero, [25] = s_void, [26] = v_zero, [27] = s_void,
    [28] = s_void, [29] = s_void, [30] = c_GetMirrorTextureD3D11, [31] = c_GetMirrorTextureD3D11, [32] = v_zero,
    [33] = s_void, [34] = s_void }, 35, 0 };

/* ================= IVRSettings_001: every setting has its default ================= */
static void st_err(uint64_t e) { if (e) M4(e) = 0; }
static void st_GetBool(Cpu *c) { st_err(ARG(4)); RET(ARG(3) & 1); }
static void st_GetInt32(Cpu *c) { st_err(ARG(4)); RET((uint32_t)ARG(3)); }
static void st_GetFloat(Cpu *c) { st_err(ARG(4)); RET_F(XMMF(3)); }
static void st_GetString(Cpu *c) {        /* (this, section, key, value*, len, default, error*) */
    const char *d = ARG(5) ? (const char *)GP(ARG(5)) : "";
    put_str(ARG(3), (uint32_t)ARG(4), d, 0); st_err(ARG(6)); RET_VOID();
}
static void st_set(Cpu *c) { RET_VOID(); }
static VIface settings = { "IVRSettings_001", { [0] = s_names, [1] = s_one, [2] = st_GetBool, [3] = st_set,
    [4] = st_GetInt32, [5] = st_set, [6] = st_GetFloat, [7] = st_set, [8] = st_GetString, [9] = st_set,
    [10] = st_set, [11] = st_set }, 12, 0 };

/* ================= IVRChaperone_003: a 2 m x 2 m play area ================= */
static void ch_GetCalibrationState(Cpu *c) { RET(1); }       /* ChaperoneCalibrationState_OK */
static void ch_GetPlayAreaSize(Cpu *c) { if (ARG(1)) M4(ARG(1)) = f32_bits(2.0f); if (ARG(2)) M4(ARG(2)) = f32_bits(2.0f); RET(1); }
static void ch_GetPlayAreaRect(Cpu *c) {
    static const float q[12] = { -1, 0, -1,  1, 0, -1,  1, 0, 1,  -1, 0, 1 };
    if (ARG(1)) memcpy(GP(ARG(1)), q, 48);
    RET(1);
}
static void ch_GetBoundsColor(Cpu *c) { RET_VOID(); }
static VIface chaperone = { "IVRChaperone_003", { [0] = ch_GetCalibrationState, [1] = ch_GetPlayAreaSize,
    [2] = ch_GetPlayAreaRect, [3] = s_void, [4] = s_void, [5] = ch_GetBoundsColor, [6] = v_zero, [7] = s_void }, 8, 0 };

/* ================= the rest: nothing there (errors = 0 / handles = 0 / bools false) ================= */
static void rm_NotSupported(Cpu *c) { RET(200); }            /* VRRenderModelError_NotSupported */
static VIface rendermodels = { "IVRRenderModels_005", { [0] = rm_NotSupported, [1] = s_void, [2] = rm_NotSupported,
    [3] = s_void, [4] = rm_NotSupported, [5] = rm_NotSupported, [6] = s_void, [17] = s_names }, 18, v_zero };
static uint64_t next_overlay = 1;
static void ov_Find(Cpu *c) { if (ARG(2)) M8(ARG(2)) = 0; RET(10); }                     /* UnknownOverlay */
static void ov_Create(Cpu *c) { if (ARG(3)) M8(ARG(3)) = next_overlay++; RET(0); }
static void ov_CreateDashboard(Cpu *c) { if (ARG(3)) M8(ARG(3)) = next_overlay++; if (ARG(4)) M8(ARG(4)) = next_overlay++; RET(0); }
static VIface overlay = { "IVROverlay_013", { [0] = ov_Find, [1] = ov_Create, [8] = s_names, [59] = ov_CreateDashboard,
    [64] = s_void, [65] = v_zero, [69] = s_void, [70] = s_void, [71] = s_void }, 72, v_zero };
static VIface applications = { "IVRApplications_006", { [13] = s_names, [27] = s_names }, 30, v_zero };
static VIface screenshots = { "IVRScreenshots_001", { 0 }, 7, v_zero };
static VIface resources = { "IVRResources_001", { 0 }, 2, v_zero };
static void ed_GetWindowBounds(Cpu *c) {
    if (ARG(1)) M4(ARG(1)) = 0; if (ARG(2)) M4(ARG(2)) = 0;
    if (ARG(3)) M4(ARG(3)) = g_vr.width * 2; if (ARG(4)) M4(ARG(4)) = g_vr.height;
    RET_VOID();
}
static void ed_GetEyeOutputViewport(Cpu *c) {
    uint32_t eye = (uint32_t)ARG(1);
    if (ARG(2)) M4(ARG(2)) = eye ? g_vr.width : 0; if (ARG(3)) M4(ARG(3)) = 0;
    if (ARG(4)) M4(ARG(4)) = g_vr.width; if (ARG(5)) M4(ARG(5)) = g_vr.height;
    RET_VOID();
}
static void ed_GetDXGIOutputInfo(Cpu *c) { if (ARG(1)) M4(ARG(1)) = 0; if (ARG(2)) M4(ARG(2)) = 0; RET_VOID(); }
static VIface extdisplay = { "IVRExtendedDisplay_001", { [0] = ed_GetWindowBounds, [1] = ed_GetEyeOutputViewport,
    [2] = ed_GetDXGIOutputInfo }, 3, 0 };
static void tc_HasCamera(Cpu *c) { if (ARG(2)) M1(ARG(2)) = 0; RET(0); }
static VIface trackedcamera = { "IVRTrackedCamera_003", { [0] = s_names, [1] = tc_HasCamera }, 12, v_zero };
static VIface chaperonesetup = { "IVRChaperoneSetup_005", { 0 }, 40, v_zero };

static VIface *const all[] = { &sys, &comp, &settings, &chaperone, &rendermodels, &overlay, &applications,
                               &screenshots, &resources, &extdisplay, &trackedcamera, &chaperonesetup };

/* ================= openvr_api exports ================= */
#define SV(name) static void shim_OPENVR_API_##name(Cpu *c)
#define EV(name) { "OPENVR_API", #name, shim_OPENVR_API_##name }
static int vr_on;
SV(VR_InitInternal) {                           /* (EVRInitError *err, EVRApplicationType) -> token */
    host_log("VR_InitInternal(type %d): virtual headset %ux%u per eye, %.0f Hz", (int)ARG(1), g_vr.width, g_vr.height, g_vr.hz);
    vr_on = 1;
    if (ARG(0)) M4(ARG(0)) = 0;
    RET(1);
}
SV(VR_ShutdownInternal) { vr_on = 0; RET_VOID(); }
SV(VR_GetInitToken) { RET(1); }
SV(VR_IsHmdPresent) { RET(1); }
SV(VR_IsRuntimeInstalled) { RET(1); }
SV(VR_RuntimePath) { static const char p[] = "C:\\BL2VR\\vrruntime"; RET(GA(p)); }
SV(VR_GetVRInitErrorAsSymbol) { static const char s[] = "VRInitError_None"; RET(GA(s)); }
SV(VR_GetVRInitErrorAsEnglishDescription) { static const char s[] = "No Error (0)"; RET(GA(s)); }
static VIface *find_iface(const char *v) {
    for (unsigned i = 0; i < sizeof all / sizeof *all; i++) if (!strcmp(all[i]->name, v)) return all[i];
    return 0;
}
SV(VR_IsInterfaceVersionValid) {
    const char *v = (const char *)GP(ARG(0));
    int ok = find_iface(v) != 0;
    if (!ok) host_log("OpenVR: interface %s not provided", v);
    RET(ok);
}
SV(VR_GetGenericInterface) {                    /* (version, EVRInitError *) */
    const char *v = (const char *)GP(ARG(0));
    VIface *f = find_iface(v);
    if (!f) {
        host_log("OpenVR: VR_GetGenericInterface(%s): not provided", v);
        if (ARG(1)) M4(ARG(1)) = 105;           /* VRInitError_Init_InterfaceNotFound */
        RET(0);
    }
    if (ARG(1)) M4(ARG(1)) = 0;
    RET(viface_obj(f));
}

const ShimEnt shims_openvr[] = {
    EV(VR_InitInternal), EV(VR_ShutdownInternal), EV(VR_GetInitToken), EV(VR_IsHmdPresent), EV(VR_IsRuntimeInstalled),
    EV(VR_RuntimePath), EV(VR_GetVRInitErrorAsSymbol), EV(VR_GetVRInitErrorAsEnglishDescription),
    EV(VR_IsInterfaceVersionValid), EV(VR_GetGenericInterface),
    { 0, 0, 0 }
};
