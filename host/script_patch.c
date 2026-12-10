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
 * pointed at the chosen hand's function. BL2VR_LASER_HAND=right (default) | left | both (game's own). */
static void laser_hand_lock(void) {
    const char *e = getenv("BL2VR_LASER_HAND");
    const uint64_t right_fn = 0x14102fb90ULL, left_fn = 0x14102fb50ULL;
    const uint64_t right_slot = 0x141c5d0a8ULL, left_slot = 0x141c5d0b8ULL;
    if (e && !strcmp(e, "both")) { host_log("laser: follows the last trigger (game's own)"); return; }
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

void script_patches_start(void) {
    int any = 0;
    laser_hand_lock();
    rt_override(0x140ef9b10ULL, bl2vr_hook_140ef9b10);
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
