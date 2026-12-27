/* Changes to the game's UnrealScript bytecode in memory (game improvements that need more than an
 * ini line). The scripts come from WillowGame.upk; once the package is loaded, each function's
 * bytecode sits in the heap in its in-memory form (the file's 4-byte object references widened to
 * 8-byte pointers, names 8 bytes, jump offsets already in-memory offsets). A background thread
 * looks for each patch's fixed bytes every few seconds until all are found, checks the shape
 * around them, and writes the change. No game file and no machine code is touched.
 *
 * Manual reload (BL2VR_MANUAL_RELOAD=1): WillowPlayerController.CheckReload, which
 * WeaponActionComplete calls after each shot to reload an empty gun by itself, gets
 * "return" (04 0B) as its first statement. The reload button (PerformReload) still works. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "host.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <unistd.h>
#endif

typedef struct {
    const char *name, *env;
    /* fixed bytes (-1 = any byte: pointers) from the script start */
    short pat[96]; int n;          /* ends at END */
    uint8_t put[8]; int nput;
    int done, at;                  /* at: where put goes, from the script start */
} ScriptPatch;

#define ANY8 -1, -1, -1, -1, -1, -1, -1, -1
#define END 0x100
static ScriptPatch patches[] = {
    { "CheckReload (manual reload)", "BL2VR_MANUAL_RELOAD",
      { 0x0F, 0x50, 0x01, 0x00, 0x00, 0x00, 0x2E, ANY8, 0x19, 0x01, ANY8, 0x09, 0x00, ANY8, 0x00, 0x01, ANY8,
        0x07, 0x66, 0x00, 0x82, 0x77, 0x50, 0x01, 0x00, 0x00, 0x00, 0x2A, 0x16, 0x18, 0x1C, 0x00, 0x19,
        0x50, 0x01, 0x00, 0x00, 0x00, 0x0A, 0x00, END }, 0,
      { 0x04, 0x0B }, 2, 0, 0 },
    /* WeaponFiring.AbortRefireShared: when a gun stops firing with an empty magazine,
     * "if (...) StartReload(CurrentFireMode); else ..." -- the if (07 4B 00) becomes a jump to the
     * else (06 4B 00), so the weapon goes back to idle without reloading */
    { "AbortRefireShared (manual reload)", "BL2VR_MANUAL_RELOAD",
      { 0x07, 0x5F, 0x00, 0x82, 0x81, 0x1B, ANY8, 0x01, ANY8, 0x4A, 0x16, 0x16, 0x18, 0x0B, 0x00, 0x1B, ANY8,
        0x16, 0x16, 0x07, 0x4B, 0x00, 0x1C, ANY8, 0x16, 0x1B, ANY8, 0x01, ANY8, 0x16, 0x06, 0x55, 0x00, END }, 0,
      { 0x06 }, 1, 0, 40 },
};
#define NPATCH (int)(sizeof patches / sizeof *patches)

/* first fixed byte run of a pattern after the start: the search anchor */
static void anchor_of(const ScriptPatch *p, int *at, int *len) {
    int best = 0, bl = 0;
    for (int i = 0; i < p->n;) {
        if (p->pat[i] < 0) { i++; continue; }
        int j = i; while (j < p->n && p->pat[j] >= 0) j++;
        if (j - i > bl) { best = i; bl = j - i; }
        i = j;
    }
    *at = best; *len = bl;
}
static int matches(const ScriptPatch *p, const uint8_t *s) {
    for (int i = 0; i < p->n; i++) if (p->pat[i] >= 0 && s[i] != (uint8_t)p->pat[i]) return 0;
    return 1;
}
/* one pass over the writable memory; returns how many patches are still to find */
static void scan_region(uint8_t *b, size_t sz, int *left) {
    for (int k = 0; k < NPATCH; k++) {
        ScriptPatch *p = &patches[k];
        if (p->done) continue;
        int at, len; anchor_of(p, &at, &len);
        uint8_t a[96]; for (int i = 0; i < len; i++) a[i] = (uint8_t)p->pat[at + i];
        if (sz < (size_t)p->n + 1) continue;
        for (uint8_t *q = b + at, *end = b + sz - (p->n - at); q < end; q++) {
            q = memchr(q, a[0], (size_t)(end - q)); if (!q) break;
            if (memcmp(q, a, (size_t)len)) continue;
            uint8_t *s = q - at;
            if (!matches(p, s)) continue;
            memcpy(s + p->at, p->put, (size_t)p->nput);
            p->done = 1; (*left)--;
            host_log("script patch: %s at %llx", p->name, (unsigned long long)(uintptr_t)s);
            break;
        }
    }
}
static int scan_once(void) {
    int left = 0;
    for (int k = 0; k < NPATCH; k++) if (!patches[k].done) left++;
#ifdef _WIN32
    MEMORY_BASIC_INFORMATION mi;
    for (uint8_t *a = 0; left && VirtualQuery(a, &mi, sizeof mi); a = (uint8_t *)mi.BaseAddress + mi.RegionSize)
        if (mi.State == MEM_COMMIT && (mi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) && !(mi.Protect & PAGE_GUARD))
            scan_region(mi.BaseAddress, mi.RegionSize, &left);
#else
    FILE *f = fopen("/proc/self/maps", "r"); if (!f) return left;
    char line[512];
    while (left && fgets(line, sizeof line, f)) {
        unsigned long lo, hi; char perm[8] = "", path[256] = "";
        if (sscanf(line, "%lx-%lx %7s %*s %*s %*s %255s", &lo, &hi, perm, path) < 3) continue;
        if (perm[0] != 'r' || perm[1] != 'w') continue;
        if (path[0] == '/' || !strncmp(path, "[stack", 6) || !strncmp(path, "[vvar", 5)) continue;
        scan_region((uint8_t *)lo, hi - lo, &left);
    }
    fclose(f);
#endif
    return left;
}
#ifdef _WIN32
static DWORD WINAPI patch_thread(void *a) {
#else
static void *patch_thread(void *a) {
#endif
    (void)a;
    for (int tries = 0; tries < 120; tries++) {
#ifdef _WIN32
        Sleep(5000);
#else
        sleep(5);
#endif
        if (!scan_once()) { host_log("script patch: all done"); return 0; }
    }
    for (int k = 0; k < NPATCH; k++) if (!patches[k].done) host_log("script patch: %s NOT found", patches[k].name);
    return 0;
}
/* Menu pointer on one hand (user 2026-12-10: pulling the other controller's trigger moved the red
 * pointer there). The game moves its laser with the natives WillowPlayerController.SetLaserToHand_Left
 * / _Right, registered from the table at 0x141c5d0a0 ({name, function} pairs: _Right at +0x00 ->
 * 0x14102fb90, _Left at +0x10 -> 0x14102fb50). Before the game starts, the other hand's entry is
 * pointed at the chosen hand's function. Only with BL2VR_LASER_HAND=right or left; by default the
 * pointer goes to whichever controller's trigger was pulled (user 2026-12-26). */
static void laser_hand_lock(void) {
    const char *e = getenv("BL2VR_LASER_HAND");
    const uint64_t right_fn = 0x14102fb90ULL, left_fn = 0x14102fb50ULL;
    const uint64_t right_slot = 0x141c5d0a8ULL, left_slot = 0x141c5d0b8ULL;
    if (!e || (strcmp(e, "right") && strcmp(e, "left"))) { host_log("laser: follows the last trigger pulled"); return; }
    if (M8(right_slot) != right_fn || M8(left_slot) != left_fn) {
        host_log("laser: native table not as expected (%llx %llx), pointer hand not locked",
                 (unsigned long long)M8(right_slot), (unsigned long long)M8(left_slot));
        return;
    }
    if (e && !strcmp(e, "left")) { M8(right_slot) = left_fn; host_log("laser: locked to the left hand"); }
    else { M8(left_slot) = right_fn; host_log("laser: locked to the right hand"); }
}

/* Crosshair vs gun (user 2026-12-10: "moved a little bit to the left, so it's matched up with the
 * gun"). UGlobalsDefinition::GetWeaponSpecificAimRotationOffset (0x140e223d0; script wrapper
 * 0x141006bb0, engine caller 0x140f56ca0) returns a fixed FRotator per weapon type (weapon def
 * byte +0x258, 0..5), tuned for Rift CV1 / PSVR controllers: Yaw +455..+637 (2.5-3.5 deg to the
 * right), Pitch -182..-637 (down). With Quest controllers that pushes the aim, and the 3D reticle
 * traced along it, ~2 deg right of the sights. build-gen.ps1 sends the calls in gen_202.c /
 * gen_213.c here (-Df_140e223d0=bl2vr_hook_140e223d0); the original runs, then
 *   BL2VR_AIM_YAW_SCALE   (default 1 = the game's own) scales the sideways part,
 *   BL2VR_AIM_PITCH_SCALE (default 1) the up/down part,
 *   BL2VR_AIM_YAW / BL2VR_AIM_PITCH add degrees (yaw + = right, pitch + = up).
 * Bullets follow the aim, so crosshair and hits move together. FRotator: Pitch, Yaw, Roll (int32,
 * 65536 = 360 deg); the result is written through RDX (hidden return pointer). */
void f_140e223d0(Cpu *restrict c);
void bl2vr_hook_140e223d0(Cpu *restrict c) {
    static int init; static float ys = 1, ps = 1, ya = 0, pa = 0;
    if (!init) {
        const char *e;
        if ((e = getenv("BL2VR_AIM_YAW_SCALE"))) ys = (float)atof(e);
        if ((e = getenv("BL2VR_AIM_PITCH_SCALE"))) ps = (float)atof(e);
        if ((e = getenv("BL2VR_AIM_YAW"))) ya = (float)atof(e);
        if ((e = getenv("BL2VR_AIM_PITCH"))) pa = (float)atof(e);
        init = 1;
    }
    uint64_t out = R8(0x10), wpn = R8(0x80);
    f_140e223d0(c);
    { static unsigned calls; calls++;
      if (calls <= 4 || (calls & (calls - 1)) == 0)
          host_log("aim: weapon offset call %u (weapon %llx): pitch %d yaw %d", calls, (unsigned long long)wpn,
                   out ? (int32_t)M4(out) : 0, out ? (int32_t)M4(out + 4) : 0); }
    if (!out || (ys == 1 && ps == 1 && ya == 0 && pa == 0)) return;
    int32_t p0 = (int32_t)M4(out), y0 = (int32_t)M4(out + 4);
    int32_t p1 = (int32_t)(p0 * ps + pa * (65536.f / 360.f)), y1 = (int32_t)(y0 * ys + ya * (65536.f / 360.f));
    M4(out) = (uint32_t)p1; M4(out + 4) = (uint32_t)y1;
    static int said;
    if (said < 8 && (p0 != 0 || y0 != 0)) { said++; host_log("aim: weapon offset pitch %d yaw %d -> %d %d", p0, y0, p1, y1); }
}

/* AWillowPawn::GetAimDirection (0x140ef9b10, vtable slot 0xbd8; this RCX, FVector out RDX): the
 * pawn's Controller ([this+0xe28]) gives an aim FRotator (its vtable +0x480) that becomes the
 * direction. Hooked through rt_override (vtable calls) and build-gen.ps1 (the direct call in
 * gen_202.c). BL2VR_AIM_TURN = degrees about the vertical axis, + = right (test: every pawn).
 * Logs which controller classes (vtable, +0x480 function) ask, to tell the player's apart. */
void f_140ef9b10(Cpu *restrict c);
void bl2vr_hook_140ef9b10(Cpu *restrict c) {
    static int init; static float turn = 0, cs = 1, sn = 0;
    if (!init) { const char *e = getenv("BL2VR_AIM_TURN"); turn = e ? (float)atof(e) : 0; cs = cosf(turn * 0.0174533f); sn = sinf(turn * 0.0174533f); init = 1; }
    uint64_t self = R8(0x8), out = R8(0x10);
    f_140ef9b10(c);
    { static uint64_t seen[8]; static unsigned cnt[8]; static int nseen; static unsigned total;
      uint64_t ctl = self ? M8(self + 0xe28) : 0, vt = ctl ? M8(ctl) : 0;
      int k = 0; while (k < nseen && seen[k] != vt) k++;
      if (k == nseen && nseen < 8) { seen[nseen++] = vt; host_log("aim: GetAimDirection from controller vtable %llx (+0x480 -> %llx)", (unsigned long long)vt, vt ? (unsigned long long)M8(vt + 0x480) : 0ull); }
      if (k < 8) cnt[k]++;
      if ((++total & 0xfff) == 0) { char b[256]; int o = 0; for (int i = 0; i < nseen; i++) o += snprintf(b + o, sizeof b - o, " %llx:%u", (unsigned long long)seen[i], cnt[i]); host_log("aim: GetAimDirection calls by controller vtable:%s", b); } }
    if (turn == 0 || !out) return;
    float *v = (float *)MEM(out), x = v[0], y = v[1];
    v[0] = x * cs - y * sn; v[1] = x * sn + y * cs;           /* UE: X forward, Y right, yaw + = right */
}
void rt_override(uint64_t addr, void (*fn)(Cpu *));
uint64_t host_time_ns(void);

/* WillowPlayerPawn.UpdateArmsToWandLocations (script native; exec wrapper 0x141041b20 reads three
 * parameters and calls the pawn's vtable +0xf88): the VR arms follow the controllers ("wands").
 * Logged to learn (1) the player pawn's vtable and its real arm / aim functions, (2) whether a jump
 * (B, user: the left hand then holds the gun like the normal animation) stops the calls. */
void f_141041b20(Cpu *restrict c);
void bl2vr_hook_141041b20(Cpu *restrict c) {
    static uint64_t seen[4]; static int nseen; static unsigned calls; static uint64_t t0;
    uint64_t self = R8(0x8), vt = self ? M8(self) : 0;
    int k = 0; while (k < nseen && seen[k] != vt) k++;
    if (k == nseen && nseen < 4) {
        seen[nseen++] = vt;
        host_log("arms: UpdateArmsToWandLocations on %llx vtable %llx: +0xf88 %llx, +0xbd8 %llx, +0x480 %llx, +0xf40 %llx",
                 (unsigned long long)self, (unsigned long long)vt, (unsigned long long)M8(vt + 0xf88), (unsigned long long)M8(vt + 0xbd8),
                 (unsigned long long)M8(vt + 0x480), (unsigned long long)M8(vt + 0xf40));
    }
    calls++;
    uint64_t now = host_time_ns();
    if (!t0) t0 = now;
    if (now - t0 >= 2000000000ull) { host_log("arms: %u calls in 2 s", calls); calls = 0; t0 = now; }
    f_141041b20(c);
}

/* Two-handed hold, left arm (user 2026-12-10: "switch to the other hand model that holds the
 * weapons"). The VR hands mesh (Protea_Hands_*_Cutoff, Protea_AnimTree_PlayerHands) plays the game's
 * own gun-holding arm animation underneath; each frame AWillowPlayerPawn's VR arm update
 * (0x140f4fcc0, R12 = pawn) looks up the skeleton controls VR_LHand and VR_LForearm through
 * [pawn+0x1558]+0x270 (vtable +0x18, FindSkelControl) and pulls the left hand to the controller.
 * While the hold is on, those two lookups answer "none", so the update leaves them alone; the
 * left-grip binding (android_main.c) turns their strength and the VR_LArm_BoneMask layer down,
 * and the animated left arm shows. Names: cached FNames at 0x141debfb8 (VR_LHand) and
 * 0x141debfa8 (VR_LForearm), filled by that update before the lookups. */
extern int two_hand_holding;
typedef void (*GenFn)(Cpu *);
GenFn rt_find_fn(uint64_t a);
void f_140f4fcc0(Cpu *restrict c);
/* Answering "none" froze the whole VR arms in the world (user: "they stay in place and I can walk
 * around"): the update gives up. So the lookups are answered normally, the two controls are
 * remembered, and after the update their strength (USkelControlBase +0x70 ControlStrength, +0x84
 * StrengthTarget, +0x88 BlendTimeToGo; from SetSkelControlStrength 0x1406e9a30) is set to 0. */
static GenFn find_ctl_orig;
static uint64_t ctl_lhand, ctl_lforearm, ctl_rhand, ctl_rforearm;
static void bl2vr_find_ctl(Cpu *restrict c) {
    uint64_t n = R8(0x10);
    find_ctl_orig(c);
    if (!n) return;
    if (n == M8(0x141debfb8ULL)) ctl_lhand = R8(0x0);
    else if (n == M8(0x141debfa8ULL)) ctl_lforearm = R8(0x0);
    else if (n == M8(0x141debfc0ULL)) ctl_rhand = R8(0x0);
    else if (n == M8(0x141debfb0ULL)) ctl_rforearm = R8(0x0);
}
/* The hand on the gun (user: "now we need the fake hand appearing when it is gripped on"): while
 * holding, the left hand and forearm controls (SkelControlSingleBone: +0xdc BoneTranslation
 * float x3, +0xf4 BoneRotation int Pitch/Yaw/Roll; written by the VR arm update at 0x140f54106 /
 * 0x140f55316) are set to the right hand's, moved by an offset in the right hand's own axes
 * (X forward along the gun, Y right, Z up; game units) and turned by an extra rotation.
 * Defaults below; <files>/lhand.txt "fwd right up pitch yaw roll" changes them live (tests). */
static float lh_off[3] = { 20.f, -2.f, -5.f }, lh_rot[3] = { 0.f, 0.f, 0.f };
static void lhand_tuning(void) {
    static uint64_t next;
    uint64_t now = host_time_ns();
    if (now < next) return;
    next = now + 1000000000ull;
    const char *dir = getenv("DXVK_LOG_PATH");
    char path[512];
    if (!dir || snprintf(path, sizeof path, "%s/lhand.txt", dir) >= (int)sizeof path) return;
    FILE *f = fopen(path, "r");
    if (!f) return;
    float v[6];
    if (fscanf(f, "%f %f %f %f %f %f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 6 &&
        memcmp(v, lh_off, sizeof lh_off) | memcmp(v + 3, lh_rot, sizeof lh_rot)) {
        memcpy(lh_off, v, sizeof lh_off); memcpy(lh_rot, v + 3, sizeof lh_rot);
        host_log("arms: lhand.txt fwd %.1f right %.1f up %.1f pitch %.0f yaw %.0f roll %.0f",
                 (double)v[0], (double)v[1], (double)v[2], (double)v[3], (double)v[4], (double)v[5]);
    }
    fclose(f);
}
static void place_on_gun(uint64_t dst, uint64_t src) {
    if (!dst || !src) return;
    float t[3]; int32_t r[3];
    for (int i = 0; i < 3; i++) { uint32_t u = M4(src + 0xdc + 4 * i); memcpy(&t[i], &u, 4); r[i] = (int32_t)M4(src + 0xf4 + 4 * i); }
    const float k = 3.14159265f / 32768.f;
    float sp = sinf(r[0] * k), cp = cosf(r[0] * k), sy = sinf(r[1] * k), cy = cosf(r[1] * k), sr = sinf(r[2] * k), cr = cosf(r[2] * k);
    float X[3] = { cp * cy, cp * sy, sp };
    float Y[3] = { sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, -sr * cp };
    float Z[3] = { -(cr * sp * cy + sr * sy), cy * sr - cr * sp * sy, cr * cp };
    for (int i = 0; i < 3; i++) {
        float v = t[i] + X[i] * lh_off[0] + Y[i] * lh_off[1] + Z[i] * lh_off[2];
        uint32_t u; memcpy(&u, &v, 4); M4(dst + 0xdc + 4 * i) = u;
        M4(dst + 0xf4 + 4 * i) = (uint32_t)(r[i] + (int32_t)(lh_rot[i] * 65536.f / 360.f));
    }
    union { float f; uint32_t u; } one = { 1.f };
    M4(dst + 0x70) = one.u; M4(dst + 0x84) = one.u; M4(dst + 0x88) = 0;
}
static void ctl_strength(uint64_t ctl, float v) {
    if (!ctl) return;
    union { float f; uint32_t u; } x = { v };
    M4(ctl + 0x70) = x.u; M4(ctl + 0x84) = x.u; M4(ctl + 0x88) = 0;
}
/* No tunnel vision, whatever the profile says (user 2026-12-26: off for everyone, also on a first
 * start or a new save; the ini binding only acted once the left stick had been touched). The player
 * controller keeps the profile's six settings in the bytes +0xd9a..+0xd9f (0 = off), written by
 * SetTunnelVisionFromProfile (exec 0x141033fb0 -> 0x140f110c0); TriggerTunnelVision (0x140f11210)
 * does nothing when +0xd9a is 0. They are cleared after the profile sets them and on every arm
 * update. BL2VR_TUNNEL_VISION=1 keeps the game's. */
static void tunnel_vision_off(uint64_t ctl) {
    static int keep = -1;
    if (keep < 0) { const char *e = getenv("BL2VR_TUNNEL_VISION"); keep = e && *e == '1'; }
    if (keep || !ctl) return;
    static int said;
    for (int i = 0xd9a; i <= 0xd9f; i++) {
        if (M1(ctl + i) && said < 6) { said++; host_log("tunnel vision: setting +%x was %u, now off", i, (unsigned)M1(ctl + i)); }
        M1(ctl + i) = 0;
    }
}
/* The laser still changed hands with the script natives locked (user 2026-12-26, Quest 3S): the
 * input key handler (0x140c1a100) flips it itself. It keeps the hand in bit 0x10000 of the player
 * controller's +0x844 (1 = right) and, when the other hand's trigger goes down (key names at
 * 0x141dc5ee8 right, 0x141dc5f78 left), flips the bit and swallows the press. So for a trigger press
 * the bit says that trigger's hand while the handler runs (nothing to flip), then the chosen hand.
 * The two virtuals that set the bit (0x140d3af40 left, 0x140d3af80 right) are pointed at the chosen
 * one in script_patches_start. By default the bit keeps the pulled trigger's side, so the pointer
 * moves to that controller and the press still counts; BL2VR_LASER_HAND=right|left locks it. */
void f_140c1a100(Cpu *restrict c);
void bl2vr_hook_140c1a100(Cpu *restrict c) {
    static int lock = -1;                                  /* -1 unread, 0 none, 1 right, 2 left */
    if (lock < 0) { const char *e = getenv("BL2VR_LASER_HAND"); lock = e && !strcmp(e, "right") ? 1 : e && !strcmp(e, "left") ? 2 : 0; }
    uint64_t ctl = 0, key = R8(0x88), engine = M8(0x141dc3f60ULL);
    int32_t idx = (int32_t)R8(0x10);
    if (engine && idx >= 0 && idx < (int32_t)M4(engine + 0x6b0)) {
        uint64_t player = M8(M8(engine + 0x6a8) + 8ull * (uint32_t)idx);
        ctl = player ? M8(player + 0x68) : 0;
    }
    /* Only on a trigger press, and only for a controller whose class has the two laser virtuals:
     * the first version wrote the bit on every key for whatever actor the player had, and the game
     * crashed with a damaged heap (2026-12-26). */
    /* The handler's flip, read from its code: pointer right (bit set) and key 0x141dc5ee8 -> left and
     * the press is swallowed; bit clear and key 0x141dc5f78 -> right, swallowed. The headset log
     * showed 0x141dc5ee8 arriving for the PHYSICAL RIGHT trigger, so left alone the pointer went to
     * the opposite controller. So while the handler runs the bit says the OTHER hand (nothing to
     * flip, the press counts), and afterwards it says the hand that really pulled. */
    int phys_right = key == M8(0x141dc5ee8ULL), trigger = phys_right || key == M8(0x141dc5f78ULL);
    uint64_t vt = ctl && trigger ? M8(ctl) : 0;
    if (!vt || M8(vt + 0xcd0) != 0x140d3af40ULL || M8(vt + 0xcd8) != 0x140d3af80ULL) { f_140c1a100(c); return; }
    M4(ctl + 0x844) = (M4(ctl + 0x844) & ~0x10000u) | (phys_right ? 0 : 0x10000u);
    f_140c1a100(c);
    int to_right = lock ? lock == 1 : phys_right;
    M4(ctl + 0x844) = (M4(ctl + 0x844) & ~0x10000u) | (to_right ? 0x10000u : 0);
    { static int said; if (said < 40) { said++; host_log("laser: %s trigger, pointer %s", phys_right ? "right" : "left", to_right ? "right" : "left"); } }
}
/* Movement controls are always "Walk + Jump" (user 2026-12-26: for everyone). The menu's choice is
 * the profile setting WPS_MotionControllerPreset (115, WillowGame.upk): 0 Teleport, 1 Walk + Jump,
 * 2 Walk + Teleport (GD_Input.INT's order of the InputRemapping_PSVR_* presets). The profile object
 * answers it through GetProfileSettingValueId (virtual +0x2c8, (this, id, int *out, ...)), so that
 * is overridden. The profile is found the way SetTunnelVisionFromProfile finds it: ProcessEvent
 * (controller virtual +0x218) of the function named at 0x141de28c8 (FindFunction 0x140102560).
 * BL2VR_MOVEMENT=keep leaves the player's choice; a number forces that preset instead of 1. */
static GenFn get_setting_orig;
static uint32_t movement_preset = 1;
static void bl2vr_get_setting(Cpu *restrict c) {
    uint32_t id = (uint32_t)R8(0x10);
    uint64_t out = R8(0x80);
    get_setting_orig(c);
    if (id == 115 && out && (uint32_t)R8(0x0)) {
        static int said;
        if (M4(out) != movement_preset && said < 4) { said++; host_log("movement: profile preset %u read as %u", M4(out), movement_preset); }
        M4(out) = movement_preset;
    }
}
static void movement_lock(Cpu *c, uint64_t ctl) {
    static int done;
    static uint64_t parms[4];
    if (done || !ctl) return;
    const char *e = getenv("BL2VR_MOVEMENT");
    if (e && !strcmp(e, "keep")) { done = 1; return; }
    if (e && *e) movement_preset = (uint32_t)atoi(e);
    uint64_t func = guest_call(c, 0x140102560ULL, 3, ctl, M8(0x141de28c8ULL), (uint64_t)0);
    if (!func) return;
    parms[0] = 0;
    guest_call(c, M8(M8(ctl) + 0x218), 4, ctl, func, GA(parms), (uint64_t)0);
    uint64_t prof = parms[0];
    if (!prof) return;
    uint64_t fn = M8(M8(prof) + 0x2c8);
    get_setting_orig = rt_find_fn(fn);
    if (!get_setting_orig) return;
    rt_override(fn, bl2vr_get_setting);
    done = 1;
    host_log("movement: preset locked to %u (profile getter %llx)", movement_preset, (unsigned long long)fn);
}
void f_141033fb0(Cpu *restrict c);
void bl2vr_hook_141033fb0(Cpu *restrict c) {
    uint64_t ctl = R8(0x8);
    f_141033fb0(c);
    tunnel_vision_off(ctl);
    uint64_t rax = R8(0x0);
    movement_lock(c, ctl);
    R8(0x0) = rax;
}

/* The game blacks out the corners of each eye to save drawing (UE4's hidden area mask, cvar
 * vr.HiddenAreaMask); its shape is for a Rift, and the Quest's lenses show the edges as dark circles
 * (user 2026-12-26: never, for anyone). The renderer keeps its pointer to the cvar in a function
 * static (0x141dd82c8, guard bit 0 of 0x141dd82d0) and draws the mask only if the pointer is set:
 * marking it looked up, with no pointer, turns the mask off. BL2VR_HIDDEN_AREA=1 keeps it. */
static void hidden_area_off(void) {
    const char *e = getenv("BL2VR_HIDDEN_AREA");
    if (e && *e == '1') return;
    M8(0x141dd82c8ULL) = 0;
    M4(0x141dd82d0ULL) = M4(0x141dd82d0ULL) | 1;
    host_log("lens mask: vr.HiddenAreaMask off");
}

/* The crosshair sits right of every gun (user 2026-12-26: move the crosshair, never the gun).
 * It is its own actor (Protea_3DReticle, vtable 14199ce80; update, slot 0x3e8 = 0x1410719e0). The
 * update takes its direction from the view point, a weapon socket or a wand, depending on the gun
 * (turning the wands alone moved nothing), and ends by storing the actor's Location (+0x98, floats
 * X forward, Y right, Z up). So after it, the Location is turned about the hands (the owner pawn
 * +0x260, wand components +0x18c8 / +0x18d0, their location +0x22c) and the actor's components
 * are updated again (0x14038c360). BL2VR_RETICLE_YAW / _PITCH or <files>/aim.txt "yaw pitch"
 * (degrees, + = right / up). */
static float getfl(uint64_t a) { union { uint32_t u; float f; } v; v.u = M4(a); return v.f; }
static void putfl(uint64_t a, float f) { union { uint32_t u; float f; } v; v.f = f; M4(a) = v.u; }void f_1410719e0(Cpu *restrict c);
static void bl2vr_reticle(Cpu *restrict c) {
    static float ya, pa; static int init, said; static uint64_t next;
    if (!init) { const char *e = getenv("BL2VR_RETICLE_YAW"); ya = e ? (float)atof(e) : -2.f; e = getenv("BL2VR_RETICLE_PITCH"); pa = e ? (float)atof(e) : 0.f; init = 1; }
    uint64_t now = host_time_ns();
    if (now >= next) {
        next = now + 1000000000ull;
        const char *dir = getenv("DXVK_LOG_PATH"); char path[512]; float v, w;
        if (dir && snprintf(path, sizeof path, "%s/aim.txt", dir) < (int)sizeof path) {
            FILE *f = fopen(path, "r");
            if (f) {
                int n = fscanf(f, "%f %f", &v, &w);
                if (n >= 1 && (v != ya || (n == 2 && w != pa))) { ya = v; if (n == 2) pa = w; host_log("aim: crosshair yaw %.1f pitch %.1f", (double)ya, (double)pa); }
                fclose(f);
            }
        }
    }
    const uint64_t self = R8(0x8);                         /* read before the call reuses the register */
    f_1410719e0(c);
    const uint64_t pawn = self ? M8(self + 0x260) : 0;
    const uint64_t w0 = pawn ? M8(pawn + 0x18c8) : 0, w1 = pawn ? M8(pawn + 0x18d0) : 0;
    if (!w0 || !w1 || (ya == 0 && pa == 0)) return;
    float loc[3], piv[3];
    for (int k = 0; k < 3; k++) { loc[k] = getfl(self + 0x98 + 4ull * k); piv[k] = 0.5f * (getfl(w0 + 0x22c + 4ull * k) + getfl(w1 + 0x22c + 4ull * k)); }
    /* a hidden crosshair keeps last frame's Location: never turn our own value again */
    static uint64_t who[2]; static float put[2][3];
    int i = who[0] == self ? 0 : who[1] == self ? 1 : !who[0] ? 0 : 1;
    if (who[i] == self && loc[0] == put[i][0] && loc[1] == put[i][1] && loc[2] == put[i][2]) return;
    float dx = loc[0] - piv[0], dy = loc[1] - piv[1], dz = loc[2] - piv[2];
    float a = ya * 0.0174533f, cs = cosf(a), sn = sinf(a), flat = sqrtf(dx * dx + dy * dy);
    put[i][0] = piv[0] + dx * cs - dy * sn;
    put[i][1] = piv[1] + dx * sn + dy * cs;
    put[i][2] = piv[2] + dz + flat * tanf(pa * 0.0174533f);
    who[i] = self;
    for (int k = 0; k < 3; k++) putfl(self + 0x98 + 4ull * k, put[i][k]);
    if (said < 4) { said++; host_log("aim: crosshair moved, %.0f units away (%.1f %.1f %.1f -> %.1f %.1f)", (double)flat,
        (double)loc[0], (double)loc[1], (double)loc[2], (double)put[i][0], (double)put[i][1]); }
    guest_call(c, 0x14038c360ULL, 2, self, (uint64_t)1);
}

void bl2vr_hook_140f4fcc0(Cpu *restrict c) {
    const uint64_t self = R8(0x8);                         /* the pawn: the call below reuses the register */
    if (self) tunnel_vision_off(M8(self + 0xe28));
    static int state = -1;                                /* -1 unknown, 0 off, 1 installed */
    static int left_arm;   /* BL2VR_LEFT_ARM=1 is tests only: the placed hand looked broken (user 2026-12-10) */
    if (state < 0) {
        const char *e = getenv("BL2VR_LEFT_ARM"); left_arm = e && *e == '1';
        state = 2;
    }
    if (state == 2) {
        uint64_t pawn = R8(0x8), mesh = pawn ? M8(pawn + 0x1558) : 0;
        uint64_t vt = mesh ? M8(mesh + 0x270) : 0, fn = vt ? M8(vt + 0x18) : 0;
        GenFn g = fn ? rt_find_fn(fn) : 0;
        if (g) {
            find_ctl_orig = g; rt_override(fn, bl2vr_find_ctl); state = 1;
            host_log("arms: VR hand controls hooked (FindSkelControl %llx, left arm %d)", (unsigned long long)fn, left_arm);
        }
    }
    f_140f4fcc0(c);
    /* tests: what the game itself does to the four VR arm controls (strength, e.g. during a jump) */
    if (state == 1 && left_arm) {
        static float last[4] = { -1, -1, -1, -1 }; static int lines;
        uint64_t ctl[4] = { ctl_lhand, ctl_lforearm, ctl_rhand, ctl_rforearm };
        for (int i = 0; i < 4 && lines < 400; i++) {
            if (!ctl[i]) continue;
            union { float f; uint32_t u; } s = { 0 }, tg = { 0 }; s.u = M4(ctl[i] + 0x70); tg.u = M4(ctl[i] + 0x84);
            if (fabsf(s.f - last[i]) > 0.02f) {
                lines++; last[i] = s.f;
                host_log("arms: control %d (0 lhand 1 lforearm 2 rhand 3 rforearm) strength %.2f target %.2f", i, (double)s.f, (double)tg.f);
            }
        }
    }
    static int was;
    if (state == 1 && left_arm && (two_hand_holding || was)) {
        if (two_hand_holding) {
            lhand_tuning();
            place_on_gun(ctl_lhand, ctl_rhand); place_on_gun(ctl_lforearm, ctl_rforearm);
        } else { ctl_strength(ctl_lhand, 1.f); ctl_strength(ctl_lforearm, 1.f); }
        if (two_hand_holding != was) host_log("arms: left hand %s (controls %llx %llx)", two_hand_holding ? "animated" : "on the controller",
                                              (unsigned long long)ctl_lhand, (unsigned long long)ctl_lforearm);
        was = two_hand_holding;
    }
}

void script_patches_start(void) {
    int any = 0;
    laser_hand_lock();
    {   const char *e = getenv("BL2VR_LASER_HAND");        /* the two virtuals; see bl2vr_hook_140c1a100 */
        if (e && (!strcmp(e, "right") || !strcmp(e, "left"))) {
            int left = !strcmp(e, "left");
            GenFn keep = rt_find_fn(left ? 0x140d3af40ULL : 0x140d3af80ULL);
            if (keep) rt_override(left ? 0x140d3af80ULL : 0x140d3af40ULL, keep);
        }
        rt_override(0x140c1a100ULL, bl2vr_hook_140c1a100); }
    hidden_area_off();
    rt_override(0x141033fb0ULL, bl2vr_hook_141033fb0);
    rt_override(0x140ef9b10ULL, bl2vr_hook_140ef9b10);
    rt_override(0x141041b20ULL, bl2vr_hook_141041b20);
    rt_override(0x1410719e0ULL, bl2vr_reticle);
    rt_override(0x140f4fcc0ULL, bl2vr_hook_140f4fcc0);
    for (int k = 0; k < NPATCH; k++) {
        ScriptPatch *p = &patches[k];
        p->n = 0; while (p->n < 96 && p->pat[p->n] != END) p->n++;
        const char *e = getenv(p->env);
        if (e && *e == '1') any = 1; else p->done = 1;
    }
    if (!any) return;
#ifdef _WIN32
    CreateThread(0, 0, patch_thread, 0, 0, 0);
#else
    pthread_t t; pthread_create(&t, 0, patch_thread, 0); pthread_detach(t);
#endif
}
