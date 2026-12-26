/* LibOVRRT64_1.dll stand-in: an Oculus runtime (LibOVR 1.10 ABI, what the exe's static LibOVR
 * shim asks for: ovrInitParams.RequestedMinorVersion = 10).
 *
 * Why: the game picks its VR code by the device it finds. With an Oculus runtime present
 * (ovr_Detect: event "OculusHMDConnected") it creates its Oculus Rift device and Oculus Touch
 * input (Touch button prompts, Touch layout); otherwise it falls back to SteamVR, where every
 * controller is treated as a Vive wand (GEngine vtable 0x2a8 = "device type == SteamVR").
 *
 * How the exe finds the runtime (gen_034, 0x1402a1730..): getenv("LIBOVR_DLL_DIR") (none) ->
 * SearchPathW("LibOVRRT64_1.dll") -> GetFullPathNameW -> Authenticode check through
 * wintrust/crypt32 (WinVerifyTrust, WTHelper*, CertGetNameStringW: the chain's common names
 * must equal the table at [0x141c29c40]) -> LoadLibraryW -> GetProcAddress of every ovr_*.
 * The file is a stub file in the user folder (shimutil.c maps the name there); the check
 * functions below answer as a correctly signed DLL would; the functions are these shims.
 *
 * Headset = the same OpenXR session as the OpenVR shim (xr_quest.c): poses from g_vr, Touch
 * state from g_touch, frames paced in ovr_SubmitFrame, eye textures = D3D11 textures this file
 * creates on the game's device (DXVK objects, called directly). BL2VR_OVR=0 turns it off
 * (SteamVR path); on by default on the Quest, off on the PC test host. */
#include "shim.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

TouchState g_touch;

int ovr_runtime_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("BL2VR_OVR");
#if defined(__ANDROID__)
        on = e ? atoi(e) != 0 : !getenv("BL2VR_NO_XR");
#else
        on = e ? atoi(e) != 0 : 0;
#endif
        host_log("ovr: Oculus runtime %s", on ? "on (the game uses its Oculus Touch code)" : "off (SteamVR path)");
    }
    return on;
}

static uint32_t f32_bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static void putf(uint64_t a, float f) { M4(a) = f32_bits(f); }
static float getf(uint64_t a) { uint32_t u = M4(a); float f; memcpy(&f, &u, 4); return f; }
static double now_s(void) { return (double)host_time_ns() / 1e9; }
#define ONCE(...) do { static int said_; if (!said_++) host_log(__VA_ARGS__); } while (0)

/* ---- Quest 2 eye FOV (tangents; left eye, the right eye is mirrored) ---- */
static const float FOV_UP = 0.9004f, FOV_DOWN = 1.2349f, FOV_OUT = 1.3764f, FOV_IN = 0.8391f;
static void eye_fov(int eye, float f[4]) {        /* ovrFovPort: UpTan, DownTan, LeftTan, RightTan */
    f[0] = FOV_UP; f[1] = FOV_DOWN;
    f[2] = eye ? FOV_IN : FOV_OUT; f[3] = eye ? FOV_OUT : FOV_IN;
    /* BL2VR_FOV_MARGIN=0.08 (tests): the game renders a wider view than the panel shows, so the
     * headset's frame fill-in (the game runs ~30 fps on a 72 Hz panel) has picture at the edges
     * when the head turns instead of black. Costs (1+m)^2 of the pixels. */
    static float m = -1;
    if (m < 0) { const char *e = getenv("BL2VR_FOV_MARGIN"); m = e ? (float)atof(e) : 0.f; if (m < 0 || m > 0.3f) m = 0; }
    for (int i = 0; i < 4; i++) f[i] *= 1.f + m;
}
static float ppt_x(void) { return (float)g_vr.width / (FOV_OUT + FOV_IN); }   /* pixels per tangent unit */
static float ppt_y(void) { return (float)g_vr.height / (FOV_UP + FOV_DOWN); }

/* ---- tracking origin: eye level (0) or floor level (1), recentered on yaw ---- */
static int g_origin;                     /* ovrTrackingOrigin_EyeLevel by default, as LibOVR */
static float rc_yaw, rc_pos[3]; static int rc_done, rc_should;
volatile int g_vr_recenter;              /* set by xr_quest.c: headset put on, or Oculus-button recenter */
static void head_quat(float q[4]) {
    const float *m = g_vr.pose[0];
    float tr = m[0] + m[5] + m[10];
    if (tr > 0) { float s = sqrtf(tr + 1) * 2; q[3] = 0.25f * s; q[0] = (m[9] - m[6]) / s; q[1] = (m[2] - m[8]) / s; q[2] = (m[4] - m[1]) / s; }
    else if (m[0] > m[5] && m[0] > m[10]) { float s = sqrtf(1 + m[0] - m[5] - m[10]) * 2; q[3] = (m[9] - m[6]) / s; q[0] = 0.25f * s; q[1] = (m[1] + m[4]) / s; q[2] = (m[2] + m[8]) / s; }
    else if (m[5] > m[10]) { float s = sqrtf(1 + m[5] - m[0] - m[10]) * 2; q[3] = (m[2] - m[8]) / s; q[0] = (m[1] + m[4]) / s; q[1] = 0.25f * s; q[2] = (m[6] + m[9]) / s; }
    else { float s = sqrtf(1 + m[10] - m[0] - m[5]) * 2; q[3] = (m[4] - m[1]) / s; q[0] = (m[2] + m[8]) / s; q[1] = (m[6] + m[9]) / s; q[2] = 0.25f * s; }
}
static void recenter(void) {
    const float *m = g_vr.pose[0];
    float fx = -m[2], fz = -m[10];                /* where the head looks, on the floor plane */
    rc_yaw = atan2f(-fx, -fz);
    rc_pos[0] = m[3]; rc_pos[1] = m[7]; rc_pos[2] = m[11];
    rc_done = 1;
    host_log("ovr: recentered (yaw %.0f deg, head %.2f m)", (double)(rc_yaw * 57.2958f), (double)rc_pos[1]);
}
static void qmul(const float a[4], const float b[4], float r[4]) {
    float x = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    float y = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    float z = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    float w = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    r[0] = x; r[1] = y; r[2] = z; r[3] = w;
}
/* standing-space pose (quat, pos) -> the game's tracking space; writes ovrPosef (28 bytes) */
static void put_pose(uint64_t dst, const float q[4], const float p[3]) {
    float c = cosf(-rc_yaw), s = sinf(-rc_yaw);
    float d[3] = { p[0] - rc_pos[0], p[1] - (g_origin == 0 ? rc_pos[1] : 0.f), p[2] - rc_pos[2] };
    float pr[3] = { c * d[0] + s * d[2], d[1], -s * d[0] + c * d[2] };
    float qy[4] = { 0, sinf(-rc_yaw / 2), 0, cosf(-rc_yaw / 2) }, qr[4];
    qmul(qy, q, qr);
    for (int i = 0; i < 4; i++) putf(dst + 4 * i, qr[i]);
    for (int i = 0; i < 3; i++) putf(dst + 16 + 4 * i, pr[i]);
}
/* the inverse of put_pose: an ovrPosef in the game's tracking space -> standing space
 * (q x y z w, p x y z), for quad layers the game places in its own space */
static void get_pose_standing(uint64_t src, float q[4], float p[3]) {
    float qg[4], pg[3];
    for (int i = 0; i < 4; i++) qg[i] = getf(src + 4 * i);
    for (int i = 0; i < 3; i++) pg[i] = getf(src + 16 + 4 * i);
    float c = cosf(-rc_yaw), s = sinf(-rc_yaw);
    float d[3] = { c * pg[0] - s * pg[2], pg[1], s * pg[0] + c * pg[2] };   /* transpose of put_pose's turn */
    p[0] = d[0] + rc_pos[0]; p[1] = d[1] + (g_origin == 0 ? rc_pos[1] : 0.f); p[2] = d[2] + rc_pos[2];
    float qy[4] = { 0, sinf(rc_yaw / 2), 0, cosf(rc_yaw / 2) };
    qmul(qy, qg, q);
}
/* ovrPoseStatef (88 bytes): ThePose, 4 vectors (0), pad, double TimeInSeconds */
static void put_pose_state(uint64_t dst, const float q[4], const float p[3], double t) {
    memset(GP(dst), 0, 88);
    put_pose(dst, q, p);
    double tt = t; memcpy(GP(dst + 80), &tt, 8);
}
/* BL2VR_TWO_HAND=1 (launcher, Two-handed guns): left grip squeezed with the left hand in front of
 * the right hand (the gun) holds the gun with both hands: the game aims along the right
 * controller, so its orientation is turned to follow the line from the right hand to the left
 * hand, keeping the angle the gun had to that line when grabbed. Left grip is hidden from the
 * game while holding (two_hand_holding, ovr_GetInputState). */
int two_hand_holding;                                    /* also read by script_patch.c (left arm animation) */
static void qrot(const float q[4], const float v[3], float r[3]) {   /* r = q v q* */
    float tx = 2 * (q[1] * v[2] - q[2] * v[1]), ty = 2 * (q[2] * v[0] - q[0] * v[2]), tz = 2 * (q[0] * v[1] - q[1] * v[0]);
    r[0] = v[0] + q[3] * tx + (q[1] * tz - q[2] * ty);
    r[1] = v[1] + q[3] * ty + (q[2] * tx - q[0] * tz);
    r[2] = v[2] + q[3] * tz + (q[0] * ty - q[1] * tx);
}
static void two_hand(float q[4]) {                       /* q: the right hand's orientation, changed when holding */
    static int on = -1, said;
    static float v0[3];
    if (on < 0) { const char *e = getenv("BL2VR_TWO_HAND"); on = e && *e == '1'; }
    if (!on || !g_touch.pose_ok[0] || !g_touch.pose_ok[1]) { two_hand_holding = 0; return; }
    const float *L = g_touch.pose[0] + 4, *R = g_touch.pose[1] + 4;
    float d[3] = { L[0] - R[0], L[1] - R[1], L[2] - R[2] };
    float gap = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (gap < 1e-4f) return;
    float dn[3] = { d[0] / gap, d[1] / gap, d[2] / gap };
    float qc[4] = { -q[0], -q[1], -q[2], q[3] };
    int grip = g_touch.grip[0] > 0.6f;
    if (!two_hand_holding && grip && gap > 0.10f && gap < 0.55f) {
        float local[3]; qrot(qc, dn, local);
        if (local[2] < -0.3f) {                          /* in front of the right controller (-Z forward) */
            two_hand_holding = 1; v0[0] = local[0]; v0[1] = local[1]; v0[2] = local[2];
            if (said < 20) { said++; host_log("ovr: two-handed hold (hands %.2f m apart)", (double)gap); }
        }
    }
    if (two_hand_holding && (!grip || gap > 0.8f)) {
        two_hand_holding = 0;
        if (said < 20) { said++; host_log("ovr: two-handed hold released"); }
    }
    if (!two_hand_holding) return;
    float cur[3]; qrot(q, v0, cur);                      /* where the grab-time line points now */
    float ax[3] = { cur[1] * dn[2] - cur[2] * dn[1], cur[2] * dn[0] - cur[0] * dn[2], cur[0] * dn[1] - cur[1] * dn[0] };
    float w = 1 + cur[0] * dn[0] + cur[1] * dn[1] + cur[2] * dn[2];
    if (w < 1e-4f) return;
    float a[4] = { ax[0], ax[1], ax[2], w };
    float n = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2] + a[3] * a[3]);
    for (int i = 0; i < 4; i++) a[i] /= n;
    float r[4]; qmul(a, q, r);
    for (int i = 0; i < 4; i++) q[i] = r[i];
}
static unsigned tracking_reads;
static void fill_tracking(uint64_t ts, double t) {
    tracking_reads++;
    memset(GP(ts), 0, 0x138);
    if ((!rc_done || g_vr_recenter) && g_vr.connected[0]) { g_vr_recenter = 0; recenter(); }
    float hq[4], hp[3] = { g_vr.pose[0][3], g_vr.pose[0][7], g_vr.pose[0][11] };
    head_quat(hq);
    put_pose_state(ts, hq, hp, t);
    M4(ts + 88) = 3;                                     /* ovrStatus_OrientationTracked | PositionTracked */
    /* the right hand first: a two-handed hold turns it, and the left hand then takes its
     * direction (a support hand along the barrel) */
    float qr2[4] = { g_touch.pose[1][0], g_touch.pose[1][1], g_touch.pose[1][2], g_touch.pose[1][3] };
    two_hand(qr2);
    /* BL2VR_TWO_HAND_POSE=1: the left hand takes the gun's direction while holding (my own pose,
     * before the game's hold was used; off by default: the game's LeftHandIK places the hand) */
    /* 2026-12-09: on by default. The user's real left hand could rest anywhere on the gun (hand drawn
     * where the controller is); they want it like the B (crouch) pose: hand on the front grip, under
     * the gun. So while holding, the left hand is reported at a fixed spot in the gun's frame
     * (BL2VR_TWO_HAND_FWD m ahead of the right hand, default 0.24; _DOWN m below, default 0.05;
     * _SIDE m to the right, default 0) with the gun's direction and a natural foregrip roll (_ROLL 0). */
    static int hand_pose = -1;
    /* off by default again (user 2026-12-09: the snapped hand looked wrong; parked) */
    if (hand_pose < 0) { const char *e = getenv("BL2VR_TWO_HAND_POSE"); hand_pose = e && *e == '1'; }
    int left_follow = two_hand_holding && hand_pose;
    static float gfwd = -1, gdown, gside, groll, gpitch, gyaw;
    if (gfwd < 0) {
        const char *e;
        gfwd   = (e = getenv("BL2VR_TWO_HAND_FWD"))   ? (float)atof(e) : 0.24f;
        gdown  = (e = getenv("BL2VR_TWO_HAND_DOWN"))  ? (float)atof(e) : 0.05f;
        gside  = (e = getenv("BL2VR_TWO_HAND_SIDE"))  ? (float)atof(e) : 0.0f;
        groll  = (e = getenv("BL2VR_TWO_HAND_ROLL"))  ? (float)atof(e) : 0.0f;
        gpitch = (e = getenv("BL2VR_TWO_HAND_PITCH")) ? (float)atof(e) : 0.0f;
        gyaw   = (e = getenv("BL2VR_TWO_HAND_YAW"))   ? (float)atof(e) : 0.0f;
    }
    /* live tuning (tests): <files>/grip.txt "fwd down side roll pitch yaw" (m, m, m, degrees), read every second */
    {
        static double next;
        if (t >= next) {
            next = t + 1.0;
            const char *dir = getenv("DXVK_LOG_PATH");
            char path[512];
            if (dir && snprintf(path, sizeof path, "%s/grip.txt", dir) < (int)sizeof path) {
                FILE *f = fopen(path, "r");
                if (f) {
                    float v[6];
                    if (fscanf(f, "%f %f %f %f %f %f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 6 &&
                        (v[0] != gfwd || v[1] != gdown || v[2] != gside || v[3] != groll || v[4] != gpitch || v[5] != gyaw)) {
                        gfwd = v[0]; gdown = v[1]; gside = v[2]; groll = v[3]; gpitch = v[4]; gyaw = v[5];
                        host_log("ovr: grip.txt fwd %.3f down %.3f side %.3f roll %.0f pitch %.0f yaw %.0f",
                                 (double)gfwd, (double)gdown, (double)gside, (double)groll, (double)gpitch, (double)gyaw);
                    }
                    fclose(f);
                }
            }
        }
    }
    for (int h = 0; h < 2; h++) {
        const float *g = g_touch.pose[h];
        float q[4] = { g[0], g[1], g[2], g[3] }, p[3] = { g[4], g[5], g[6] };
        if (!g_touch.pose_ok[h] && q[3] == 0 && q[0] == 0 && q[1] == 0 && q[2] == 0) q[3] = 1;
        if ((h == 1 || left_follow) && (qr2[0] || qr2[1] || qr2[2] || qr2[3])) for (int i = 0; i < 4; i++) q[i] = qr2[i];
        if (h == 0 && left_follow) {
            /* the support hand on its side round the barrel: a roll about the hand's forward
             * axis (BL2VR_TWO_HAND_ROLL degrees, default 90; the user asked for "sideways") */
            /* gun frame, then yaw (about +Y), pitch (about +X, positive = fingers up), roll (about -Z) */
            const float k = 3.14159265f / 360.f;
            float qy[4] = { 0, sinf(gyaw * k), 0, cosf(gyaw * k) }, qx[4] = { sinf(gpitch * k), 0, 0, cosf(gpitch * k) };
            float qz[4] = { 0, 0, sinf(groll * k), cosf(groll * k) }, r[4];
            qmul(q, qy, r);  for (int i = 0; i < 4; i++) q[i] = r[i];
            qmul(q, qx, r);  for (int i = 0; i < 4; i++) q[i] = r[i];
            qmul(q, qz, r);  for (int i = 0; i < 4; i++) q[i] = r[i];
            /* snapped onto the front grip: right hand position + offset in the gun's frame (-Z forward, +Y up) */
            const float *R = g_touch.pose[1] + 4;
            float off[3] = { gside, -gdown, -gfwd }, w[3];
            qrot(qr2, off, w);
            p[0] = R[0] + w[0]; p[1] = R[1] + w[1]; p[2] = R[2] + w[2];
        }
        put_pose_state(ts + 96 + 88ull * h, q, p, t);
        M4(ts + 272 + 4ull * h) = g_touch.pose_ok[h] ? 3 : 0;
    }
    putf(ts + 280 + 12, 1.0f);                            /* CalibratedOrigin: identity */
}

/* ---- D3D11 calls on the game's device (host objects; slots from d3d11.h) ---- */
#define VT(o, i) (((void **)*(void ***)(o))[i])
typedef struct { uint32_t Width, Height, MipLevels, ArraySize, Format, SampleCount, SampleQuality, Usage, BindFlags, CPUAccessFlags, MiscFlags; } TexDesc;
typedef int32_t (*CreateTex2DFn)(void *, const TexDesc *, const void *, void **);
typedef int32_t (*QiFn)(void *, const void *, void **);
static uint32_t com_release(void *o) { return ((uint32_t (*)(void *))VT(o, 2))(o); }
/* ovrTextureFormat -> DXGI_FORMAT (plain, typeless) */
static void dxgi_of(uint32_t f, uint32_t *plain, uint32_t *typeless) {
    static const uint32_t t[][3] = {
        { 1, 85, 85 }, { 2, 86, 86 }, { 3, 115, 115 }, { 4, 28, 27 }, { 5, 29, 27 }, { 6, 87, 90 }, { 7, 91, 90 },
        { 8, 88, 92 }, { 9, 93, 92 }, { 10, 10, 9 }, { 25, 26, 26 }, { 11, 55, 53 }, { 12, 45, 44 }, { 13, 40, 39 }, { 14, 20, 19 },
    };
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) if (t[i][0] == f) { *plain = t[i][1]; *typeless = t[i][2]; return; }
    *plain = *typeless = 29;
}
static int is_depth(uint32_t f) { return f >= 11 && f <= 14; }
static void *make_tex(void *dev, uint32_t fmt, int typeless, uint32_t w, uint32_t h, uint32_t mips, uint32_t arr, uint32_t samples,
                      uint32_t ovr_bind, uint32_t ovr_misc) {
    uint32_t pf, tf; dxgi_of(fmt, &pf, &tf);
    TexDesc d = { w, h, mips ? mips : 1, arr ? arr : 1, typeless ? tf : pf, samples ? samples : 1, 0, 0, 0, 0, 0 };
    if (is_depth(fmt)) d.BindFlags = 0x40 | (typeless ? 0x8 : 0);           /* DEPTH_STENCIL (+ SHADER_RESOURCE) */
    else d.BindFlags = 0x8 | 0x20 | ((ovr_bind & 2) ? 0x80 : 0);            /* SHADER_RESOURCE | RENDER_TARGET (| UAV) */
    if (ovr_misc & 2) d.MiscFlags |= 0x1;                                   /* GENERATE_MIPS */
    void *tex = 0;
    int32_t hr = ((CreateTex2DFn)VT(dev, 5))(dev, &d, 0, &tex);
    if (hr < 0) { host_log("ovr: CreateTexture2D %ux%u format %u failed (%08x)", w, h, d.Format, (unsigned)hr); return 0; }
    return tex;
}

/* ---- texture swap chains ---- */
typedef struct { uint32_t desc[10]; int n, cur, last; void *tex[3]; } OChain;
typedef struct { uint32_t desc[4]; void *tex; } OMirror;

/* ================= exports ================= */
#define SO(name) static void shim_LIBOVRRT64_1_##name(Cpu *c)
#define EO(name) { "LIBOVRRT64_1", #name, shim_LIBOVRRT64_1_##name }
static uint64_t g_session_obj[8];
#define SESSION GA(g_session_obj)
enum { OVR_OK = 0, OVR_UNSUPPORTED = -1009, OVR_INVALID = -1005, OVR_BOUNDARY_INVALID = 1001 };

SO(ovr_Initialize) {
    uint64_t p = ARG(0);
    host_log("ovr_Initialize(flags %x, minor version %u)", p ? M4(p) : 0, p ? M4(p + 4) : 0);
    RET(OVR_OK);
}
SO(ovr_Shutdown) { host_log("ovr_Shutdown"); RET_VOID(); }
SO(ovr_GetLastErrorInfo) { uint64_t p = ARG(0); if (p) { M4(p) = 0; M1(p + 4) = 0; } RET_VOID(); }
SO(ovr_GetVersionString) { static const char v[] = "1.10.0"; RET(GA(v)); }
SO(ovr_TraceMessage) { if (ARG(1)) host_log("ovr trace %d: %s", (int)ARG(0), (const char *)GP(ARG(1))); RET(0); }
SO(ovr_IdentifyClient) { if (ARG(0)) host_log("ovr_IdentifyClient: %s", (const char *)GP(ARG(0))); RET(OVR_OK); }
SO(ovr_ReportClientInfo) { RET(OVR_OK); }
SO(ovr_Lookup) { RET(OVR_UNSUPPORTED); }

/* (ret*, session) -> ovrHmdDesc (264 bytes) */
SO(ovr_GetHmdDesc) {
    uint64_t d = ARG(0);
    memset(GP(d), 0, 264);
    /* BL2VR_HMD_TYPE (test): 16 = ovrHmd_RiftS. The game has Rift S reticle materials and a Rift S
     * HUD layout (GD_Globals ProteaUILayoutRiftSHUDDef); Rift S Touch is shaped like the Quest's */
    static int ht = -1; if (ht < 0) { const char *e = getenv("BL2VR_HMD_TYPE"); ht = e ? atoi(e) : 14; host_log("ovr: headset type %d", ht); }
    M4(d) = (uint32_t)ht;                                         /* 14 ovrHmd_CV1 */
    snprintf(GP(d + 8), 64, ht == 16 ? "Oculus Rift S" : "Oculus Rift CV1");
    snprintf(GP(d + 72), 64, "Oculus VR");
    M2(d + 136) = 0x2833; M2(d + 138) = 0x0031;
    snprintf(GP(d + 140), 24, "BL2VRQUEST2");
    M2(d + 164) = 1; M2(d + 166) = 0;
    M4(d + 176) = 0x70; M4(d + 180) = 0x70;                      /* orientation, mag yaw, position */
    for (int e = 0; e < 2; e++) {
        float f[4]; eye_fov(e, f);
        for (int i = 0; i < 4; i++) { putf(d + 184 + 16 * e + 4 * i, f[i]); putf(d + 216 + 16 * e + 4 * i, f[i]); }
    }
    M4(d + 248) = 2 * g_vr.width; M4(d + 252) = g_vr.height;
    putf(d + 256, g_vr.hz);
    ONCE("ovr_GetHmdDesc: eye %ux%u, %.0f Hz", g_vr.width, g_vr.height, (double)g_vr.hz);
    RET(d);
}
SO(ovr_GetTrackerCount) { RET(0); }
SO(ovr_GetTrackerDesc) { uint64_t d = ARG(0); memset(GP(d), 0, 16); RET(d); }
SO(ovr_GetTrackerPose) { uint64_t d = ARG(0); memset(GP(d), 0, 64); putf(d + 4 + 12, 1.f); putf(d + 32 + 12, 1.f); RET(d); }

SO(ovr_Create) {
    if (ARG(0)) M8(ARG(0)) = SESSION;
    if (ARG(1)) M8(ARG(1)) = 0;
    host_log("ovr_Create: session %llx", (unsigned long long)SESSION);
    RET(OVR_OK);
}
SO(ovr_Destroy) { RET_VOID(); }
/* ovrSessionStatus (1.10): IsVisible, HmdPresent, HmdMounted, DisplayLost, ShouldQuit, ShouldRecenter */
SO(ovr_GetSessionStatus) {
    uint64_t p = ARG(1);
    if (p) { M1(p) = 1; M1(p + 1) = 1; M1(p + 2) = 1; M1(p + 3) = 0; M1(p + 4) = 0; M1(p + 5) = (uint8_t)rc_should; }
    RET(OVR_OK);
}
SO(ovr_SetTrackingOriginType) { g_origin = (int)ARG(1); host_log("ovr: tracking origin %s", g_origin ? "floor" : "eye level"); RET(OVR_OK); }
SO(ovr_GetTrackingOriginType) { RET((uint32_t)g_origin); }
SO(ovr_RecenterTrackingOrigin) { recenter(); rc_should = 0; RET(OVR_OK); }
SO(ovr_ClearShouldRecenterFlag) { rc_should = 0; RET_VOID(); }
/* (ret*, session, double absTime, bool latencyMarker) -> ovrTrackingState (312 bytes) */
SO(ovr_GetTrackingState) { uint64_t d = ARG(0); fill_tracking(d, XMMD(2)); RET(d); }
SO(ovr_GetTrackingStateWithSensorData) { uint64_t d = ARG(0); fill_tracking(d, XMMD(2)); RET(d); }

/* ovrInputState (88 bytes): Time, Buttons, Touches, IndexTrigger[2], HandTrigger[2], Thumbstick[2],
 * ControllerType, the same three without dead zone */
SO(ovr_GetInputState) {
    uint32_t type = (uint32_t)ARG(1); uint64_t p = ARG(2);
    if (!p) RET(OVR_INVALID);
    memset(GP(p), 0, 88);
    double t = now_s(); memcpy(GP(p), &t, 8);
    uint32_t want = (type & 3) | (type == 0xffffffffu ? 3 : 0);
    uint32_t conn = (uint32_t)(g_touch.connected[0] ? 1 : 0) | (g_touch.connected[1] ? 2 : 0);
    if (!conn) conn = 3;                                  /* before the first frame: say both are there */
    uint32_t have = want & conn;
    if (!have) RET(1002);                                 /* ovrSuccess_DeviceUnavailable */
    uint32_t bm = 0, tm = 0;
    if (have & 1) { bm |= 0x0000ff00u | 0x100000u; tm |= 0xff00u; }
    if (have & 2) { bm |= 0x000000ffu; tm |= 0x00ffu; }
    M4(p + 8) = g_touch.buttons & bm; M4(p + 12) = g_touch.touches & tm;
    for (int h = 0; h < 2; h++) {
        if (!(have & (1u << h))) continue;
        float sx = g_touch.stick[h][0], sy = g_touch.stick[h][1];
        putf(p + 16 + 4 * h, g_touch.trigger[h]); putf(p + 24 + 4 * h, g_touch.grip[h]);
        putf(p + 52 + 4 * h, g_touch.trigger[h]); putf(p + 60 + 4 * h, g_touch.grip[h]);
        putf(p + 68 + 8 * h, sx); putf(p + 72 + 8 * h, sy);
        float m = sqrtf(sx * sx + sy * sy);                   /* radial dead zone, like the Oculus runtime */
        if (m < 0.1f) sx = sy = 0; else { float k = (m - 0.1f) / (0.9f * m); sx *= k; sy *= k; }
        putf(p + 32 + 8 * h, sx); putf(p + 36 + 8 * h, sy);
    }
    M4(p + 48) = have;
    /* BL2VR_HIP_MAG=1 (launcher, Manual reloading): reload by taking a magazine from the hip.
     * Left grip squeezed with the left hand at hip height next to the body takes a magazine;
     * bringing that hand (still gripping) to the right hand (the gun) presses the game's reload
     * button, right grip, for 0.25 s. The game does not see left grip while a magazine is taken
     * or carried. Released grip or 4 s without reaching the gun drops it. */
    {
        static int on = -1, carrying; static double taken_at, press_until, said; static float closest;
        if (on < 0) { const char *e = getenv("BL2VR_HIP_MAG"); on = e && *e == '1'; }
        if (on && (have & 3) == 3 && g_touch.pose_ok[0] && g_touch.pose_ok[1]) {
            const float *L = g_touch.pose[0] + 4, *R = g_touch.pose[1] + 4;
            float hx = g_vr.pose[0][3], hy = g_vr.pose[0][7], hz = g_vr.pose[0][11];
            float below = hy - L[1], side = sqrtf((L[0] - hx) * (L[0] - hx) + (L[2] - hz) * (L[2] - hz));
            float dx = L[0] - R[0], dy = L[1] - R[1], dz = L[2] - R[2], gap = sqrtf(dx * dx + dy * dy + dz * dz);
            int grip = g_touch.grip[0] > 0.6f;
            if (!carrying && grip && below > 0.45f && below < 1.1f && side < 0.5f) {
                carrying = 1; taken_at = t; closest = 9.f;
                if (said < 20) { said++; host_log("ovr: magazine taken from the hip"); }
            }
            if (carrying && gap < closest) closest = gap;
            if (carrying && (!grip || t - taken_at > 4.0)) {
                carrying = 0;
                if (said < 20) { said++; host_log("ovr: magazine dropped (%s), closest to the gun %.2f m", grip ? "4 s" : "grip let go", (double)closest); }
            }
            if (carrying && gap < 0.30f) {
                carrying = 0; press_until = t + 0.25;
                if (said < 20) { said++; host_log("ovr: magazine in, reload"); }
            }
            if (carrying || (grip && below > 0.45f && side < 0.5f)) { putf(p + 24, 0.f); putf(p + 60, 0.f); }
            if (t < press_until) { putf(p + 28, 1.f); putf(p + 64, 1.f); }
        }
    }
    /* left grip is the two-hand hold; the game still gets it, so the left hand model closes round
     * the gun (left grip has no action of its own in BL2 VR, user 2026-12-09). The fingers close
     * fully only with the index finger and thumb resting too (touch bits LIndexTrigger 0x1000,
     * LThumbRest 0x800; not LIndexPointing 0x2000 / LThumbUp 0x4000), so those are reported. */
    if (two_hand_holding && (have & 1)) M4(p + 12) = (M4(p + 12) | 0x1800u) & ~0x6000u;
    /* With two-handed guns on, left grip is bound to the game's own left-hand hold
     * (android_main.c), so the game sees left grip only while the hands hold the gun together. */
    { static int th = -1; if (th < 0) { const char *e = getenv("BL2VR_TWO_HAND"); th = e && *e == '1'; }
      if (th && !two_hand_holding) { putf(p + 24, 0.f); putf(p + 60, 0.f); } }
    /* BL2VR_JUMP_DUMP=1 (env.txt, tests): the left-grip binding (BL2VR_GRIP_CMD, getall dumps) is
     * fired by the host 0.35 s after A or B on the right controller goes down (in the air) and
     * again 3 s after (on the ground), for the first 3 presses. The real left grip is hidden. */
    { static int on = -1, n; static double at = -1; static uint32_t was;
      if (on < 0) { const char *e = getenv("BL2VR_JUMP_DUMP"); on = e && *e == '1'; }
      if (on) {
          uint32_t b = g_touch.buttons & 3u;
          putf(p + 24, 0.f); putf(p + 60, 0.f);
          if ((b & ~was) && at < 0 && n < 3) { at = t; n++; host_log("ovr: jump dump %d armed (buttons %x)", n, b); }
          was = b;
          if (at >= 0) {
              double d = t - at;
              if ((d > 0.35 && d < 0.50) || (d > 3.0 && d < 3.15)) { putf(p + 24, 1.f); putf(p + 60, 1.f); }
              if (d > 3.2) at = -1;
          }
      } }
    /* BL2VR_PRESS=s1,s2,... (env.txt, tests): right trigger held 0.3 s at those seconds after the first input poll */
    {
        static double t0 = -1; static float at[16]; static int nat = -1;
        if (nat < 0) {
            nat = 0; const char *e = getenv("BL2VR_PRESS");
            while (e && *e && nat < 16) { at[nat++] = (float)atof(e); e = strchr(e, ','); if (e) e++; }
        }
        if (t0 < 0) t0 = t;
        for (int i = 0; i < nat; i++)
            if (t - t0 >= at[i] && t - t0 < at[i] + 0.3) {
                putf(p + 20, 1.f); putf(p + 56, 1.f);
                { extern volatile int g_log_files_now; g_log_files_now = 1; }
                static int said_p[16]; if (!said_p[i]++) host_log("ovr: scripted trigger at %.0f s", (double)at[i]);
            }
    }
    /* which hand's trigger was pulled, and when (menu pointer reports, 2026-12-26) */
    { static int down[2], said;
      for (int h = 0; h < 2; h++) {
          int now = g_touch.trigger[h] > (down[h] ? 0.3f : 0.6f);
          if (now && !down[h] && said < 200) { said++; host_log("ovr: %s trigger pulled", h ? "right" : "left"); }
          down[h] = now;
      } }
    { static int said; if (said < 20 && (g_touch.buttons || g_touch.trigger[0] > 0.5f || g_touch.trigger[1] > 0.5f)) {
          said++; host_log("ovr: input type %x buttons %x touches %x trig %.2f/%.2f", type, g_touch.buttons, g_touch.touches,
                           (double)g_touch.trigger[0], (double)g_touch.trigger[1]); } }
    RET(OVR_OK);
}
SO(ovr_GetConnectedControllerTypes) {
    uint32_t conn = (uint32_t)(g_touch.connected[0] ? 1 : 0) | (g_touch.connected[1] ? 2 : 0);
    RET(conn ? conn : 3);
}
/* (session, type, float frequency, float amplitude) */
SO(ovr_SetControllerVibration) {
    uint32_t type = (uint32_t)ARG(1); float fr = XMMF(2), am = XMMF(3);
    if (type & 1) xr_haptic(0, am, fr);
    if (type & 2) xr_haptic(1, am, fr);
    RET(OVR_OK);
}
SO(ovr_GetTouchHapticsDesc) {
    uint64_t d = ARG(0); memset(GP(d), 0, 24);
    M4(d) = 320; M4(d + 4) = 1; M4(d + 8) = 10; M4(d + 12) = 1; M4(d + 16) = 256; M4(d + 20) = 20;
    RET(d);
}
SO(ovr_SubmitControllerVibration) { RET(OVR_OK); }
SO(ovr_GetControllerVibrationState) { if (ARG(2)) memset(GP(ARG(2)), 0, 8); RET(OVR_OK); }

/* boundary: none (a stationary play space) */
SO(ovr_TestBoundary) { uint64_t r = ARG(3); if (r) { memset(GP(r), 0, 32); putf(r + 4, 10.f); } RET(OVR_BOUNDARY_INVALID); }
SO(ovr_TestBoundaryPoint) { uint64_t r = ARG(3); if (r) { memset(GP(r), 0, 32); putf(r + 4, 10.f); } RET(OVR_BOUNDARY_INVALID); }
SO(ovr_SetBoundaryLookAndFeel) { RET(OVR_OK); }
SO(ovr_ResetBoundaryLookAndFeel) { RET(OVR_OK); }
SO(ovr_GetBoundaryGeometry) { if (ARG(3)) M4(ARG(3)) = 0; RET(OVR_BOUNDARY_INVALID); }
SO(ovr_GetBoundaryDimensions) { uint64_t p = ARG(2); if (p) { putf(p, 2.f); putf(p + 4, 0.f); putf(p + 8, 2.f); } RET(OVR_BOUNDARY_INVALID); }
SO(ovr_GetBoundaryVisible) { if (ARG(1)) M1(ARG(1)) = 0; RET(OVR_OK); }
SO(ovr_RequestBoundaryVisible) { RET(OVR_OK); }

#ifdef __ANDROID__
#define RES_SCALE_DEFAULT 0.7f      /* Quest 2: 14 -> 20-30 game fps together with the ini settings */
#else
#define RES_SCALE_DEFAULT 1.f
#endif
/* (session, eye, const ovrFovPort*, float density) -> ovrSizei in RAX */
SO(ovr_GetFovTextureSize) {
    uint64_t f = ARG(2); float dens = XMMF(3); if (dens <= 0) dens = 1;
    /* BL2VR_RES_SCALE (env.txt): eye texture size against the panel's 1:1 size; the headset
     * scales the picture up, the GPU draws scale^2 of the pixels */
    static float rs = -1; if (rs < 0) { const char *e = getenv("BL2VR_RES_SCALE"); rs = e ? (float)atof(e) : RES_SCALE_DEFAULT; if (rs < 0.3f || rs > 2.f) rs = 1.f; host_log("ovr: render scale %.2f", (double)rs); }
    dens *= rs;
    float up = getf(f), dn = getf(f + 4), l = getf(f + 8), r = getf(f + 12);
    uint32_t w = (uint32_t)ceilf(dens * ppt_x() * (l + r)), h = (uint32_t)ceilf(dens * ppt_y() * (up + dn));
    ONCE("ovr_GetFovTextureSize: %ux%u (density %.2f)", w, h, (double)dens);
    RET((uint64_t)w | (uint64_t)h << 32);
}
/* (ret*, session, eye, const ovrFovPort*) -> ovrEyeRenderDesc (56 bytes) */
SO(ovr_GetRenderDesc) {
    uint64_t d = ARG(0); int eye = (int)ARG(2); uint64_t f = ARG(3);
    memset(GP(d), 0, 56);
    M4(d) = (uint32_t)eye;
    if (f) memcpy(GP(d + 4), GP(f), 16);
    M4(d + 20) = eye ? g_vr.width : 0; M4(d + 24) = 0; M4(d + 28) = g_vr.width; M4(d + 32) = g_vr.height;
    putf(d + 36, ppt_x()); putf(d + 40, ppt_y());
    putf(d + 44, eye ? g_vr.ipd / 2 : -g_vr.ipd / 2);
    RET(d);
}
SO(ovr_GetTimeInSeconds) { RET_D(now_s()); }
SO(ovr_GetPredictedDisplayTime) { RET_D(now_s() + 1.5 / (double)g_vr.hz); }
SO(ovr_GetPerfStats) { uint64_t p = ARG(1); if (p) { memset(GP(p), 0, 0x124); putf(p + 0x120, 1.f); } RET(OVR_OK); }
SO(ovr_ResetPerfStats) { RET(OVR_OK); }

/* settings: every key has its default, the eye distance is the real one */
SO(ovr_GetBool) { RET((uint8_t)ARG(2)); }
SO(ovr_SetBool) { RET(1); }
SO(ovr_GetInt) { RET((uint32_t)ARG(2)); }
SO(ovr_SetInt) { RET(1); }
SO(ovr_GetFloat) {
    const char *k = ARG(1) ? (const char *)GP(ARG(1)) : "";
    if (!strcmp(k, "IPD")) RET_F(g_vr.ipd);
    RET_F(XMMF(2));
}
SO(ovr_SetFloat) { RET(1); }
SO(ovr_GetFloatArray) { RET(0); }
SO(ovr_SetFloatArray) { RET(1); }
SO(ovr_GetString) { RET(ARG(2)); }
SO(ovr_SetString) { RET(1); }
SO(ovr_GetAudioDeviceOutWaveId) { RET(OVR_UNSUPPORTED); }
SO(ovr_GetAudioDeviceInWaveId) { RET(OVR_UNSUPPORTED); }
SO(ovr_GetAudioDeviceOutGuidStr) { RET(OVR_UNSUPPORTED); }
SO(ovr_GetAudioDeviceOutGuid) { RET(OVR_UNSUPPORTED); }
SO(ovr_GetAudioDeviceInGuidStr) { RET(OVR_UNSUPPORTED); }
SO(ovr_GetAudioDeviceInGuid) { RET(OVR_UNSUPPORTED); }

/* ---- swap chains: (session, d3dPtr, const ovrTextureSwapChainDesc*, ovrTextureSwapChain*) ----
 * desc: Type, Format, ArraySize, Width, Height, MipLevels, SampleCount, StaticImage, MiscFlags, BindFlags */
SO(ovr_CreateTextureSwapChainDX) {
    void *dev = ARGP(1); uint64_t dp = ARG(2), out = ARG(3);
    if (!dev || !dp || !out) RET(OVR_INVALID);
    OChain *ch = calloc(1, sizeof *ch); memcpy(ch->desc, GP(dp), 40);
    uint32_t fmt = ch->desc[1], w = ch->desc[3], h = ch->desc[4];
    ch->n = M1(dp + 28) ? 1 : 3;                          /* StaticImage: one */
    for (int i = 0; i < ch->n; i++) {
        ch->tex[i] = make_tex(dev, fmt, ch->desc[8] & 1, w, h, ch->desc[5], ch->desc[2], ch->desc[6], ch->desc[9], ch->desc[8]);
        if (!ch->tex[i]) { for (int k = 0; k < i; k++) com_release(ch->tex[k]); free(ch); M8(out) = 0; RET(-1000); }
    }
    ch->last = -1;
    host_log("ovr: swap chain %p: %ux%u format %u x%d mips %u samples %u misc %x bind %x", (void *)ch, w, h, fmt, ch->n,
             ch->desc[5], ch->desc[6], ch->desc[8], ch->desc[9]);
    M8(out) = GA(ch);
    RET(OVR_OK);
}
SO(ovr_CreateTextureSwapChainGL) { RET(OVR_UNSUPPORTED); }
SO(ovr_GetTextureSwapChainBufferGL) { RET(OVR_UNSUPPORTED); }
SO(ovr_CreateMirrorTextureGL) { RET(OVR_UNSUPPORTED); }
SO(ovr_GetMirrorTextureBufferGL) { RET(OVR_UNSUPPORTED); }
SO(ovr_GetTextureSwapChainLength) { OChain *ch = ARGP(1); if (!ch || !ARG(2)) RET(OVR_INVALID); M4(ARG(2)) = (uint32_t)ch->n; RET(OVR_OK); }
SO(ovr_GetTextureSwapChainCurrentIndex) { OChain *ch = ARGP(1); if (!ch || !ARG(2)) RET(OVR_INVALID); M4(ARG(2)) = (uint32_t)ch->cur; RET(OVR_OK); }
SO(ovr_GetTextureSwapChainDesc) { OChain *ch = ARGP(1); if (!ch || !ARG(2)) RET(OVR_INVALID); memcpy(GP(ARG(2)), ch->desc, 40); RET(OVR_OK); }
SO(ovr_CommitTextureSwapChain) { OChain *ch = ARGP(1); if (!ch) RET(OVR_INVALID); ch->last = ch->cur; ch->cur = (ch->cur + 1) % ch->n; RET(OVR_OK); }
/* (session, chain, index, const IID*, void**) */
SO(ovr_GetTextureSwapChainBufferDX) {
    OChain *ch = ARGP(1); int i = (int)ARG(2); uint64_t iid = ARG(3), out = ARG(4);
    if (!ch || !out || i < 0 || i >= ch->n) RET(OVR_INVALID);
    void *r = 0;
    if (((QiFn)VT(ch->tex[i], 0))(ch->tex[i], GP(iid), &r) < 0) { M8(out) = 0; RET(OVR_INVALID); }
    M8(out) = GA(r);
    RET(OVR_OK);
}
SO(ovr_DestroyTextureSwapChain) {
    OChain *ch = ARGP(1);
    if (ch) { for (int i = 0; i < ch->n; i++) if (ch->tex[i]) com_release(ch->tex[i]); free(ch); }
    RET_VOID();
}
/* mirror: (session, d3dPtr, const ovrMirrorTextureDesc* {Format, Width, Height, MiscFlags}, ovrMirrorTexture*) */
SO(ovr_CreateMirrorTextureDX) {
    void *dev = ARGP(1); uint64_t dp = ARG(2), out = ARG(3);
    if (!dev || !dp || !out) RET(OVR_INVALID);
    OMirror *m = calloc(1, sizeof *m); memcpy(m->desc, GP(dp), 16);
    m->tex = make_tex(dev, m->desc[0], m->desc[3] & 1, m->desc[1], m->desc[2], 1, 1, 1, 1, 0);
    if (!m->tex) { free(m); RET(-1000); }
    M8(out) = GA(m);
    RET(OVR_OK);
}
SO(ovr_GetMirrorTextureBufferDX) {
    OMirror *m = ARGP(1); uint64_t iid = ARG(2), out = ARG(3);
    if (!m || !out) RET(OVR_INVALID);
    void *r = 0;
    if (((QiFn)VT(m->tex, 0))(m->tex, GP(iid), &r) < 0) { M8(out) = 0; RET(OVR_INVALID); }
    M8(out) = GA(r);
    RET(OVR_OK);
}
SO(ovr_DestroyMirrorTexture) { OMirror *m = ARGP(1); if (m) { com_release(m->tex); free(m); } RET_VOID(); }

/* ---- frames ---- */
static uint64_t next_frame_ns;
static void pace_by_clock(void) {
    uint64_t period = (uint64_t)(1e9 / g_vr.hz), t = host_time_ns();
    if (!next_frame_ns || t > next_frame_ns + period) next_frame_ns = t;
    while ((t = host_time_ns()) < next_frame_ns) {
        uint64_t left = next_frame_ns - t;
        struct timespec ts = { 0, (long)(left > 2000000 ? left - 1000000 : 200000) };
        nanosleep(&ts, 0);
    }
    next_frame_ns += period;
}
static int frame_open;
/* (session, frameIndex, const ovrViewScaleDesc*, const ovrLayerHeader* const* layers, unsigned count)
 * ovrLayerEyeFov: Header{Type, Flags}, ColorTexture[2] @8, Viewport[2] @24 (x y w h),
 * Fov[2] @56 (up down left right), RenderPose[2] @88, SensorSampleTime @144 */
SO(ovr_SubmitFrame) {
    uint64_t list = ARG(3); uint32_t n = (uint32_t)ARG(4);
    uint64_t lay = 0;
    uint32_t types = 0;                                     /* bit per layer type seen this frame */
    int nq = 0;
    for (uint32_t i = 0; i < n && list; i++) {
        uint64_t l = M8(list + 8ull * i);
        if (!l) continue;
        uint32_t ty = M4(l);
        if (ty < 32) types |= 1u << ty;
        if (ty == 1 && !lay) lay = l;                       /* ovrLayerType_EyeFov */
        /* ovrLayerQuad (type 3; LibOVR 1.x, 8-byte header): Flags @4 (HeadLocked 4), ColorTexture @8,
         * Viewport @16 (x y w h), QuadPoseCenter @32 (q xyzw, p xyz), QuadSize @60 (w h, metres).
         * The game's loading screen: dropped before, so a load showed black on the headset. */
        if (ty == 3 && nq < 4) {
            OChain *ch = (OChain *)GP(M8(l + 8));
            if (!ch) continue;
            int idx = ch->last >= 0 ? ch->last : ch->cur;
            float tw = (float)ch->desc[3], th = (float)ch->desc[4];
            int32_t x = (int32_t)M4(l + 16), y = (int32_t)M4(l + 20), w = (int32_t)M4(l + 24), h = (int32_t)M4(l + 28);
            if (w <= 0 || h <= 0) { x = 0; y = 0; w = (int32_t)tw; h = (int32_t)th; }
            float b[4] = { x / tw, y / th, (x + w) / tw, (y + h) / th };
            int head = (M4(l + 4) & 4) != 0;
            float pose[7], size[2] = { getf(l + 60), getf(l + 64) };
            if (head) { for (int k = 0; k < 7; k++) pose[k] = getf(l + 32 + 4ull * k); }
            else get_pose_standing(l + 32, pose, pose + 4);
            xr_quad(nq++, GA(ch->tex[idx]), b, pose, size, head);
        }
    }
    xr_quad_count(nq);
    { static uint32_t seen[16]; static int nseen;          /* each new mix of layer types, once */
      int k = 0; while (k < nseen && seen[k] != types) k++;
      if (k == nseen && nseen < 16) { seen[nseen++] = types; host_log("ovr_SubmitFrame: %u layers, types mask %x (eye layer %s, %d quads)", n, types, lay ? "yes" : "no", nq); } }
    /* loading screens stuck to the face (user 2026-12-26): once a second, what the game did for
     * this stretch of frames - tracking reads per frame, the render pose's yaw and the head's */
    if (lay) {
        static double next; static unsigned frames, reads0;
        double t = now_s(); frames++;
        if (t >= next) {
            next = t + 1.0;
            float rq[4], rp[3], hq[4];
            get_pose_standing(lay + 88, rq, rp); head_quat(hq);
            host_log("ovr: submit: %u frames, %u tracking reads, render q %.2f %.2f %.2f %.2f, head q %.2f %.2f %.2f %.2f, %u layers",
                     frames, tracking_reads - reads0, rq[0], rq[1], rq[2], rq[3], hq[0], hq[1], hq[2], hq[3], n);
            frames = 0; reads0 = tracking_reads;
        }
    }
    if (!frame_open) frame_open = xr_frame_begin();
    if (lay) {
        for (int e = 0; e < 2; e++) {
            OChain *ch = (OChain *)GP(M8(lay + 8 + 8ull * e));
            if (!ch) ch = (OChain *)GP(M8(lay + 8));
            if (!ch) continue;
            int idx = ch->last >= 0 ? ch->last : ch->cur;
            float tw = (float)ch->desc[3], th = (float)ch->desc[4];
            int32_t x = (int32_t)M4(lay + 24 + 16ull * e), y = (int32_t)M4(lay + 28 + 16ull * e);
            int32_t w = (int32_t)M4(lay + 32 + 16ull * e), h = (int32_t)M4(lay + 36 + 16ull * e);
            float b[4] = { x / tw, y / th, (x + w) / tw, (y + h) / th };
            uint64_t f = lay + 56 + 16ull * e;
            float fov[4] = { getf(f + 8), getf(f + 12), getf(f), getf(f + 4) };   /* left right up down */
            { /* each change of the game's eye FOV or viewport, logged (black borders when aiming, 2026-12-15) */
              static float lf[2][4], lb[2][4]; static int nlog;
              float df = 0, db = 0;
              for (int k = 0; k < 4; k++) { df = fmaxf(df, fabsf(fov[k] - lf[e][k])); db = fmaxf(db, fabsf(b[k] - lb[e][k])); }
              if ((df > 0.01f || db > 0.005f) && nlog < 400) {
                  nlog++;
                  host_log("ovr: eye %d fov tan L%.3f R%.3f U%.3f D%.3f, viewport %.3f %.3f %.3f %.3f (tex %.0fx%.0f)",
                           e, fov[0], fov[1], fov[2], fov[3], b[0], b[1], b[2], b[3], tw, th);
                  memcpy(lf[e], fov, 16); memcpy(lb[e], b, 16);
              } }
            xr_set_layer_fov(e, fov);
            { float rq[4], rp[3]; get_pose_standing(lay + 88 + 28ull * e, rq, rp); xr_set_layer_pose(e, rq, rp); }
            g_vr.eye_tex[e] = GA(ch->tex[idx]); memcpy(g_vr.eye_bounds[e], b, 16);
            xr_submit(e, GA(ch->tex[idx]), b);
        }
    } else if (frame_open) {
        /* no eye layer (loading screens: quads only, or nothing): end the frame with the quads.
         * Before, the frame stayed open: the headset got no frames and went black. */
        xr_end_quads_only();
    }
    g_vr.frames++;
    frame_open = xr_frame_begin();                         /* waits for the next display frame */
    if (!frame_open) pace_by_clock();
    RET(OVR_OK);
}

const ShimEnt shims_ovr[] = {
    EO(ovr_Initialize), EO(ovr_Shutdown), EO(ovr_GetLastErrorInfo), EO(ovr_GetVersionString), EO(ovr_TraceMessage),
    EO(ovr_IdentifyClient), EO(ovr_ReportClientInfo), EO(ovr_Lookup), EO(ovr_GetHmdDesc), EO(ovr_GetTrackerCount),
    EO(ovr_GetTrackerDesc), EO(ovr_GetTrackerPose), EO(ovr_Create), EO(ovr_Destroy), EO(ovr_GetSessionStatus),
    EO(ovr_SetTrackingOriginType), EO(ovr_GetTrackingOriginType), EO(ovr_RecenterTrackingOrigin), EO(ovr_ClearShouldRecenterFlag),
    EO(ovr_GetTrackingState), EO(ovr_GetTrackingStateWithSensorData), EO(ovr_GetInputState), EO(ovr_GetConnectedControllerTypes),
    EO(ovr_SetControllerVibration), EO(ovr_GetTouchHapticsDesc), EO(ovr_SubmitControllerVibration), EO(ovr_GetControllerVibrationState),
    EO(ovr_TestBoundary), EO(ovr_TestBoundaryPoint), EO(ovr_SetBoundaryLookAndFeel), EO(ovr_ResetBoundaryLookAndFeel),
    EO(ovr_GetBoundaryGeometry), EO(ovr_GetBoundaryDimensions), EO(ovr_GetBoundaryVisible), EO(ovr_RequestBoundaryVisible),
    EO(ovr_GetFovTextureSize), EO(ovr_GetRenderDesc), EO(ovr_GetTimeInSeconds), EO(ovr_GetPredictedDisplayTime),
    EO(ovr_GetPerfStats), EO(ovr_ResetPerfStats), EO(ovr_GetBool), EO(ovr_SetBool), EO(ovr_GetInt), EO(ovr_SetInt),
    EO(ovr_GetFloat), EO(ovr_SetFloat), EO(ovr_GetFloatArray), EO(ovr_SetFloatArray), EO(ovr_GetString), EO(ovr_SetString),
    EO(ovr_GetAudioDeviceOutWaveId), EO(ovr_GetAudioDeviceInWaveId), EO(ovr_GetAudioDeviceOutGuidStr), EO(ovr_GetAudioDeviceOutGuid),
    EO(ovr_GetAudioDeviceInGuidStr), EO(ovr_GetAudioDeviceInGuid), EO(ovr_CreateTextureSwapChainDX), EO(ovr_CreateTextureSwapChainGL),
    EO(ovr_GetTextureSwapChainBufferGL), EO(ovr_CreateMirrorTextureGL), EO(ovr_GetMirrorTextureBufferGL),
    EO(ovr_GetTextureSwapChainLength), EO(ovr_GetTextureSwapChainCurrentIndex), EO(ovr_GetTextureSwapChainDesc),
    EO(ovr_CommitTextureSwapChain), EO(ovr_GetTextureSwapChainBufferDX), EO(ovr_DestroyTextureSwapChain),
    EO(ovr_CreateMirrorTextureDX), EO(ovr_GetMirrorTextureBufferDX), EO(ovr_DestroyMirrorTexture), EO(ovr_SubmitFrame),

    /* the runtime's Authenticode check (exe 0x1402a13b0): a signed chain whose names match */
    { 0, 0, 0 }
};

/* ---- WINTRUST / CRYPT32: what the signature check reads ---- */
#define SW(dll, name) static void shim_##dll##_##name(Cpu *c)
static uint8_t prov_data[0x100], signer[0x40], certs[3 * 0x58];
SW(WINTRUST, WinVerifyTrust) {                  /* (hwnd, action GUID*, WINTRUST_DATA*) */
    uint64_t d = ARG(2);
    if (d && M4(d + 48) == 1) M8(d + 56) = 0x7777;  /* dwStateAction VERIFY -> hWVTStateData */
    RET(0);
}
SW(WINTRUST, WTHelperProvDataFromStateData) {
    memset(prov_data, 0, sizeof prov_data); M4(GA(prov_data) + 0x78) = 1;      /* csSigners */
    RET(GA(prov_data));
}
SW(WINTRUST, WTHelperGetProvSignerFromChain) {
    memset(signer, 0, sizeof signer); memset(certs, 0, sizeof certs);
    M4(GA(signer) + 0xc) = 3; M8(GA(signer) + 0x10) = GA(certs);               /* csCertChain, pasCertChain */
    for (int k = 0; k < 3; k++) M8(GA(certs) + 0x58ull * k + 8) = 0x5000 + (uint64_t)k;   /* pCert = which one */
    RET(GA(signer));
}
/* (pCert, type, flags, typePara, buf, cch): the name the exe expects for that certificate */
SW(CRYPT32, CertGetNameStringW) {
    uint64_t k = ARG(0) - 0x5000, buf = ARG(4); uint32_t cap = (uint32_t)ARG(5);
    uint64_t table = M8(0x141c29c40ULL);
    uint64_t s = (k < 3 && table) ? M8(table + 16 * k + ((ARG(2) & 1) ? 0 : 8)) : 0;
    uint32_t n = 0;
    if (s) while (M2(s + 2ull * n)) n++;
    if (buf && cap) { uint32_t m = n < cap - 1 ? n : cap - 1; for (uint32_t i = 0; i < m; i++) M2(buf + 2ull * i) = M2(s + 2ull * i); M2(buf + 2ull * m) = 0; }
    RET(n + 1);
}
const ShimEnt shims_ovr_trust[] = {
    { "WINTRUST", "WinVerifyTrust", shim_WINTRUST_WinVerifyTrust },
    { "WINTRUST", "WTHelperProvDataFromStateData", shim_WINTRUST_WTHelperProvDataFromStateData },
    { "WINTRUST", "WTHelperGetProvSignerFromChain", shim_WINTRUST_WTHelperGetProvSignerFromChain },
    { "CRYPT32", "CertGetNameStringW", shim_CRYPT32_CertGetNameStringW },
    { 0, 0, 0 }
};
