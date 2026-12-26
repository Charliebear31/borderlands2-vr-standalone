/* Quest entry, stage 1: NativeActivity (no Java). android_main keeps the Android event loop
 * going; the game runs main() (main.c) on its own thread with the game folder
 * /sdcard/Borderlands2VR (the PC game's Engine, WillowGame, DLC and Binaries folders).
 *  - Log: stderr/stdout go to logcat (tag "bl2vr") and to <app external files>/log.txt.
 *  - Test settings: <app external files>/env.txt, KEY=VALUE lines (BL2VR_ARGS, BL2VR_PAD, ...).
 * D3D11/DXGI: DXVK (native_android.c). Not here yet: OpenXR (fills g_vr), sound (AAudio). */
#ifdef __ANDROID__
#define _GNU_SOURCE
#include <sched.h>
#include <android_native_app_glue.h>
#include <android/log.h>
#include <media/NdkImageReader.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>

#define GAME_DIR "/sdcard/Borderlands2VR"
int main(int argc, char **argv);

static FILE *logf_;
static void *log_pump(void *p) {
    int fd = (int)(intptr_t)p; char buf[4096]; size_t have = 0;
    for (;;) {
        ssize_t n = read(fd, buf + have, sizeof buf - 1 - have);
        if (n <= 0) break;
        have += (size_t)n; buf[have] = 0;
        char *s = buf, *nl;
        while ((nl = strchr(s, '\n'))) {
            *nl = 0;
            __android_log_write(ANDROID_LOG_INFO, "bl2vr", s);
            if (logf_) { fputs(s, logf_); fputc('\n', logf_); fflush(logf_); }
            s = nl + 1;
        }
        have = strlen(s); memmove(buf, s, have);
        if (have == sizeof buf - 1) { __android_log_write(ANDROID_LOG_INFO, "bl2vr", buf); have = 0; }
    }
    return 0;
}
static void log_start(const char *dir) {
    char p[512]; snprintf(p, sizeof p, "%s/log.txt", dir ? dir : "/sdcard");
    /* the previous run's log stays as log.old.txt (a launch that stayed black was restarted, and
     * its log was gone: user 2026-12-10 "black screen ... it happens sometimes") */
    { char o[520], o2[520]; snprintf(o, sizeof o, "%s/log.old.txt", dir ? dir : "/sdcard");
      snprintf(o2, sizeof o2, "%s/log.old2.txt", dir ? dir : "/sdcard"); rename(o, o2); rename(p, o); }
    logf_ = fopen(p, "w");
    int fds[2]; if (pipe(fds)) return;
    dup2(fds[1], 2); dup2(fds[1], 1);
    setvbuf(stderr, 0, _IONBF, 0); setvbuf(stdout, 0, _IOLBF, 0);
    pthread_t t; pthread_create(&t, 0, log_pump, (void *)(intptr_t)fds[0]); pthread_detach(t);
}

static void *game_thread(void *p) {
    (void)p;
    char *argv[] = { "bl2vr", GAME_DIR, 0 };
    int r = main(2, argv);
    fprintf(stderr, "game main returned %d\n", r);
    exit(r);
    return 0;
}
/* Quest graphics settings: the game writes its own WillowEngine.ini (in the app's User folder,
 * never in the game folder) on the first start; from then on, every start sets these
 * [SystemSettings] keys in it. The PC defaults cost the Quest 2 about half its frame rate.
 * BL2VR_KEEP_INI=1 (env.txt) leaves the file alone. */
/* Also the network timeouts: with 7 s instead of 15-60 s no "Connection Failed" popup came
 * after the title screen on the Quest (2026-12-09, confirmed in the headset).
 * The launcher (LauncherActivity.java -> <files>/launcher.txt) can change any entry with a line
 * "ini [Section] Key=Value"; its other lines are environment settings like env.txt's. */
typedef struct { char sect[64], key[64], val[64]; } IniSet;
static IniSet quest_ini[160];
static int n_quest_ini;
static void ini_set(const char *sect, const char *key, const char *val) {
    int i = 0;
    while (i < n_quest_ini && (strcmp(quest_ini[i].sect, sect) || strcmp(quest_ini[i].key, key))) i++;
    if (i == n_quest_ini) { if (n_quest_ini == 160) return; n_quest_ini++; }
    snprintf(quest_ini[i].sect, 64, "%s", sect); snprintf(quest_ini[i].key, 64, "%s", key);
    snprintf(quest_ini[i].val, 64, "%s", val);
    /* BL2 VR puts [SystemSettingsPCVR] over [SystemSettings] in VR (DetailMode=0, FXAA=False,
     * AmbientOcclusion, TextureQuality, ...): the same key there gets the same value. Only keys
     * that section has are changed (quest_ini_defaults replaces existing lines only). */
    if (!strcmp(sect, "[SystemSettings]")) ini_set("[SystemSettingsPCVR]", key, val);
}
static void ini_defaults(void) {
    static const char *const d[][3] = {
        { "[SystemSettings]", "DynamicShadows", "False" }, { "[SystemSettings]", "LightEnvironmentShadows", "False" },
        { "[SystemSettings]", "AmbientOcclusion", "False" }, { "[SystemSettings]", "bAllowWholeSceneDominantShadows", "False" },
        { "[SystemSettings]", "MaxAnisotropy", "2" }, { "[SystemSettings]", "DetailMode", "0" },
        /* BL2 VR's own [SystemSettingsPCVR] TextureQuality=2 is the low-end bucket (0 = high) */
        { "[SystemSettings]", "TextureQuality", "1" },
        /* the game's own values, set every start so an env.txt test of them never sticks */
        { "[SystemSettings]", "Bloom", "True" }, { "[SystemSettings]", "FloatingPointRenderTargets", "True" },
        { "[SystemSettings]", "bAllowDownsampledTranslucency", "False" },
        /* single-pass stereo, off in BL2 VR's own [SystemSettingsPCVR] (test with env.txt) */
        { "[SystemSettings]", "InstancedStereo", "False" },
        /* Bloom=False tested 2026-12-10: 26-28 fps, no gain over ~30 with it on (noise) */
        /* GPU passes that barely show in the headset: separate translucency (only for depth of
         * field, which is off), subsurface scattering (skin), radial blur */
        { "[SystemSettings]", "bAllowSeparateTranslucency", "False" }, { "[SystemSettings]", "AllowSubsurfaceScattering", "False" },
        { "[SystemSettings]", "AllowRadialBlur", "False" },
        /* fewer objects drawn far away (launcher: Draw distance; the game's VR setting is 1.0) */
        { "[SystemSettings]", "MaxDrawDistanceScale", "0.75" },
        { "[IpDrv.TcpNetDriver]", "ConnectionTimeout", "7.0" }, { "[IpDrv.TcpNetDriver]", "InitialConnectTimeout", "7.0" },
        { "[Engine.DemoRecDriver]", "ConnectionTimeout", "7.0" }, { "[Engine.DemoRecDriver]", "InitialConnectTimeout", "7.0" },
    };
    for (size_t k = 0; k < sizeof d / sizeof d[0]; k++) ini_set(d[k][0], d[k][1], d[k][2]);
}
/* "ini [Section] Key=Value" */
static int ini_line(char *line) {
    if (strncmp(line, "ini [", 5)) return 0;
    char *se = strchr(line + 4, ']'); if (!se) return 1;
    char sect[64]; snprintf(sect, sizeof sect, "%.*s", (int)(se - (line + 4) + 1), line + 4);
    char *k = se + 1; while (*k == ' ') k++;
    char *eq = strchr(k, '='); if (!eq) return 1;
    *eq = 0; ini_set(sect, k, eq + 1);
    return 1;
}
static void quest_ini_defaults(const char *user) {
    if (getenv("BL2VR_KEEP_INI")) return;
    char p[700]; snprintf(p, sizeof p, "%s/Borderlands 2 VR/WillowGame/Config/WillowEngine.ini", user);
    FILE *f = fopen(p, "rb"); if (!f) { fprintf(stderr, "ini: no %s yet (first start)\n", p); return; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    if (n <= 0 || n > (8 << 20)) { fclose(f); return; }
    char *in = malloc((size_t)n + 1), *out = malloc((size_t)n + 4096);
    size_t got = fread(in, 1, (size_t)n, f); fclose(f); in[got] = 0;
    size_t o = 0; int changed = 0; char cur_sect[64] = "";
    for (char *l = in; *l;) {
        char *e = strchr(l, '\n'); size_t len = e ? (size_t)(e - l + 1) : strlen(l);
        if (*l == '[') { size_t sl = strcspn(l, "]\r\n"); snprintf(cur_sect, sizeof cur_sect, "%.*s]", (int)sl, l); }
        int done = 0;
        for (int k = 0; k < n_quest_ini; k++) {
            if (strcmp(cur_sect, quest_ini[k].sect)) continue;
            size_t kl = strlen(quest_ini[k].key);
            if (!strncmp(l, quest_ini[k].key, kl) && l[kl] == '=') {
                const char *v = quest_ini[k].val; size_t vl = strlen(v);
                const char *cur = l + kl + 1;
                if (strncmp(cur, v, vl) || (cur[vl] != '\r' && cur[vl] != '\n' && cur[vl])) changed = 1;
                o += (size_t)sprintf(out + o, "%s=%s%s", quest_ini[k].key, v, memchr(l, '\r', len) ? "\r\n" : "\n");
                done = 1; break;
            }
        }
        if (!done) { memcpy(out + o, l, len); o += len; }
        l += len;
    }
    if (changed && (f = fopen(p, "wb"))) { fwrite(out, 1, o, f); fclose(f); fprintf(stderr, "ini: Quest graphics settings set in %s\n", p); }
    free(in); free(out);
}
/* Sets one line of an ini file in the user folder: every line starting with `prefix` goes, and
 * `line` (when not null) is put right under `section`. Written only when something changes.
 * The game writes these files on its first start; before that there is nothing to change. */
static void ini_line_set(const char *user, const char *file, const char *section, const char *prefix, const char *line) {
    char p[700]; snprintf(p, sizeof p, "%s/Borderlands 2 VR/WillowGame/Config/%s", user, file);
    FILE *f = fopen(p, "rb"); if (!f) return;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    if (n <= 0 || n > (8 << 20)) { fclose(f); return; }
    char *in = malloc((size_t)n + 1), *out = malloc((size_t)n + (line ? strlen(line) : 0) + 8);
    size_t got = fread(in, 1, (size_t)n, f); fclose(f); in[got] = 0;
    size_t o = 0, pl = strlen(prefix), sl = strlen(section);
    int added = 0, matches = 0, same = 0;
    /* already right (the line there once, as it should be, or not there at all): nothing to do */
    for (char *l = in; *l;) {
        char *e = strchr(l, '\n'); size_t len = e ? (size_t)(e - l + 1) : strlen(l);
        size_t tl = len; while (tl && (l[tl - 1] == '\n' || l[tl - 1] == '\r')) tl--;
        if (tl >= pl && !strncmp(l, prefix, pl)) { matches++; if (line && tl == strlen(line) && !strncmp(l, line, tl)) same = 1; }
        l += len;
    }
    if (line ? (matches == 1 && same) : !matches) { free(in); free(out); return; }
    for (char *l = in; *l;) {
        char *e = strchr(l, '\n'); size_t len = e ? (size_t)(e - l + 1) : strlen(l);
        size_t tl = len; while (tl && (l[tl - 1] == '\n' || l[tl - 1] == '\r')) tl--;
        if (tl >= pl && !strncmp(l, prefix, pl)) { l += len; continue; }
        memcpy(out + o, l, len); o += len;
        if (line && !added && tl == sl && !strncmp(l, section, sl)) { o += (size_t)sprintf(out + o, "%s\r\n", line); added = 1; }
        l += len;
    }
    if (o != got || memcmp(in, out, o)) {
        if ((f = fopen(p, "wb"))) { fwrite(out, 1, o, f); fclose(f); fprintf(stderr, "ini: %s: %s\n", file, line ? line : prefix); }
    }
    free(in); free(out);
}
/* Game improvements switched on in the launcher (LauncherActivity.java, Game Improvements tab).
 * Both are key bindings in WillowInput.ini to console commands the game already has. */
static void game_improvements(const char *user) {
    const char *e = getenv("BL2VR_SPRINT");
    /* Sprint: the game's own SprintPressed / SprintReleased (WillowPlayerInput) on a left stick
     * click; it sprints while the stick is pushed forward (bCanSprint). BL2 VR binds no button to it.
     * Confirmed in the headset 2026-12-09. */
    ini_line_set(user, "WillowInput.ini", "[WillowGame.WillowPlayerInput]",
                 "Bindings=(Name=\"MotionController_Left_Thumbstick\",",
                 e && *e == '1' ? "Bindings=(Name=\"MotionController_Left_Thumbstick\",Command=\"SprintPressed | OnRelease SprintReleased\")" : 0);
    /* Commands run each time the thumb touches the left stick (capacitive touch: as soon as the
     * player moves), joined with "|" (one binding per key):
     * - Tighter HUD: WillowPlayerController.SetHUDScale(float) (native exec: the VR HUD panel's
     *   size). Confirmed in the headset 2026-12-09.
     * - Exact aim: WillowWeapon.AddSpread returns the aim unchanged when bDisableWeaponSpread is
     *   set; "set" changes it on every weapon object and the class default. */
    char cmd[700] = "";
    const char *sc = getenv("BL2VR_HUD_SCALE");
    if ((e = getenv("BL2VR_HUD_TIGHT")) && *e == '1')
        snprintf(cmd + strlen(cmd), sizeof cmd - strlen(cmd), "%sSetHUDScale %.2f", *cmd ? " | " : "", sc ? atof(sc) : 0.8);
    /* HUD depth: WillowPlayerController.SetHUDDepth(float), the VR HUD panel's distance. The
     * crosshair is drawn on that panel, so a near panel puts it beside a far target in each eye.
     * BL2VR_HUD_DEPTH (tests) sets it. */
    if ((sc = getenv("BL2VR_HUD_DEPTH")) && atof(sc) > 0)
        snprintf(cmd + strlen(cmd), sizeof cmd - strlen(cmd), "%sSetHUDDepth %.2f", *cmd ? " | " : "", atof(sc));
    /* HUD panel offset: WillowPlayerController.SetHUDOffset(int Index, float XOffset, float YOffset,
     * float ZOffset) (names from WillowGame.upk). UE3 reads a float up to the next comma, so the
     * values are comma-separated ("-100 0" filled Index and XOffset only). BL2VR_HUD_OFFSET=i,x,y,z. */
    if ((sc = getenv("BL2VR_HUD_OFFSET")) && *sc && strlen(sc) < 60)
        snprintf(cmd + strlen(cmd), sizeof cmd - strlen(cmd), "%sSetHUDOffset %s", *cmd ? " | " : "", sc);
    if ((e = getenv("BL2VR_EXACT_AIM")) && *e == '1')
        snprintf(cmd + strlen(cmd), sizeof cmd - strlen(cmd), "%sset WillowWeapon bDisableWeaponSpread True", *cmd ? " | " : "");
    /* No tunnel vision (user 2026-12-15: off for everyone): BL2 VR's comfort effect blacks out the
     * edges of the view when moving/turning, and SCOPING / VEHICLE TUNNEL VISION force it while
     * aiming or driving (seen as a black oval in the eye shots). WillowPlayerController's
     * TunnelVisionOption, TunnelVisionWhileScopedOption, TunnelVisionInVehiclesOption (bytes,
     * 0 = Off / None, set from the profile by SetTunnelVisionFromProfile) go to 0 and the current
     * TunnelVisionStrength to 0. BL2VR_TUNNEL_VISION=1 keeps the game's own options. */
    if (!((e = getenv("BL2VR_TUNNEL_VISION")) && *e == '1'))
        snprintf(cmd + strlen(cmd), sizeof cmd - strlen(cmd),
                 "%sset WillowPlayerController TunnelVisionOption 0 | set WillowPlayerController TunnelVisionWhileScopedOption 0"
                 " | set WillowPlayerController TunnelVisionInVehiclesOption 0 | set WillowPlayerController TunnelVisionStrength 0",
                 *cmd ? " | " : "");
    /* Black outlines: WillowScenePostProcess's EdgeDetectionPostProcessEffect samples TexelOffset (2)
     * render pixels away, so at the Quest's lower render size the lines come out thick and jagged.
     * The width follows the render scale (BL2VR_OUTLINE overrides it; 0 = the game's 2). */
    {
        const char *ov = getenv("BL2VR_OUTLINE"), *rs = getenv("BL2VR_RES_SCALE");
        float w = ov && atof(ov) > 0 ? (float)atof(ov) : 2.0f * (rs ? (float)atof(rs) : 1.0f);
        if (w < 0.75f) w = 0.75f;
        if (w > 3.0f) w = 3.0f;
        if (!(ov && atof(ov) == 0 && *ov == '0') && (w < 1.99f || w > 2.01f))
            snprintf(cmd + strlen(cmd), sizeof cmd - strlen(cmd), "%sset EdgeDetectionPostProcessEffect TexelOffset %.2f", *cmd ? " | " : "", w);
    }
    /* Hand loot (first version): the use/pickup search (Engine.PlayerController.InteractDistance,
     * 512 = about 5 m) cut to arm's reach, so items are picked up only when the hand is at them.
     * BL2VR_LOOT_REACH sets the distance in game units. Off puts the game's 512 back. */
    char reach[64];
    const char *rv = getenv("BL2VR_LOOT_REACH");
    snprintf(reach, sizeof reach, "InteractDistance=%d",
             (e = getenv("BL2VR_HAND_LOOT")) && *e == '1' ? (rv ? atoi(rv) : 110) : 512);
    ini_line_set(user, "WillowGame.ini", "[Engine.PlayerController]", "InteractDistance=", reach);
    /* BL2VR_GRIP_CMD (env.txt, tests): a console command bound to left grip
     * (MotionController_Left_Grip1, unbound in BL2 VR) */
    {
        const char *gc = getenv("BL2VR_GRIP_CMD");
        /* Two-handed guns (BL2VR_TWO_HAND=1): the game's own left-hand hold - the anim tree's
         * LeftHandGrip (SkelControlLeftHandGripWeapon) and LeftHandIK (WillowSkelControlHandPlacement)
         * controls, normally used by animations like the jump, switched on while left grip is held.
         * shims_ovr.c lets the game see left grip only while the hands hold the gun together.
         * Confirmed in the headset 2026-12-09 ("onto the gun right"). */
        /* 2026-12-10: the VR hands' left hand is put on the gun by script_patch.c (place_on_gun)
         * while holding; turning the VR left-arm layer and controls off only dropped the hand to the
         * hip (the animation underneath has no gun hold). The binding keeps the body's own hold. */
        static const char two_hand_cmd[] =
            "set SkelControlLeftHandGripWeapon StrengthTarget 1 | set SkelControlLeftHandGripWeapon ControlStrength 1"
            " | set WillowSkelControlHandPlacement StrengthTarget 1 | set WillowSkelControlHandPlacement ControlStrength 1"
            " | OnRelease set SkelControlLeftHandGripWeapon StrengthTarget 0 | set SkelControlLeftHandGripWeapon ControlStrength 0"
            " | set WillowSkelControlHandPlacement StrengthTarget 0 | set WillowSkelControlHandPlacement ControlStrength 0";
        const char *th = getenv("BL2VR_TWO_HAND");
        if ((!gc || !*gc) && th && *th == '1') gc = two_hand_cmd;
        char gl[2400];
        if (gc && *gc) snprintf(gl, sizeof gl, "Bindings=(Name=\"MotionController_Left_Grip1\",Command=\"%s\")", gc);
        ini_line_set(user, "WillowInput.ini", "[WillowGame.WillowPlayerInput]",
                     "Bindings=(Name=\"MotionController_Left_Grip1\",", gc && *gc ? gl : 0);
    }
    char touch[900];
    snprintf(touch, sizeof touch, "Bindings=(Name=\"MotionController_Left_Thumbstick_Touch\",Command=\"%s\")", cmd);
    ini_line_set(user, "WillowInput.ini", "[WillowGame.WillowPlayerInput]",
                 "Bindings=(Name=\"MotionController_Left_Thumbstick_Touch\",", *cmd ? touch : 0);
}
/* Fast cores: the app gets cores 4-7; core 7 (2.84 GHz) is faster than 4-6 (2.42 GHz). The
 * engine's RenderingThread is the bottleneck (simpleperf: busy ~82% of the time), so it gets
 * core 7 to itself and every other thread of the process goes on 4-6. Checked every 3 s for new
 * threads. BL2VR_PIN=0 (env.txt) leaves the scheduler alone. */
#include <dirent.h>
#include <sys/syscall.h>
static void *pin_threads(void *arg) {
    (void)arg;
    /* Quest 2 / Pro only. Quest 3 / 3S have cores 0-5: there is no core 7, so everything except
     * RenderingThread was being squeezed onto cores 4 and 5. Leave those to the scheduler. */
    if (sysconf(_SC_NPROCESSORS_CONF) < 8) { fprintf(stderr, "cpu: %ld cores, threads not pinned\n", sysconf(_SC_NPROCESSORS_CONF)); return 0; }
    cpu_set_t fast, rest; CPU_ZERO(&fast); CPU_ZERO(&rest);
    CPU_SET(7, &fast); CPU_SET(4, &rest); CPU_SET(5, &rest); CPU_SET(6, &rest);
    static int done[65536 / 8 * 8];          /* tid -> 1 rest, 2 fast (tids below 65536 only checked as a hint) */
    int said = 0;
    for (;;) {
        DIR *d = opendir("/proc/self/task");
        if (d) {
            struct dirent *de;
            while ((de = readdir(d))) {
                int tid = atoi(de->d_name); if (tid <= 0) continue;
                char p[64], name[32] = ""; snprintf(p, sizeof p, "/proc/self/task/%d/comm", tid);
                FILE *f = fopen(p, "r"); if (!f) continue;
                if (fgets(name, sizeof name, f)) name[strcspn(name, "\n")] = 0;
                fclose(f);
                int want = !strcmp(name, "RenderingThread") ? 2 : 1;
                int slot = tid & 65535;
                if (done[slot] == want) continue;
                if (!syscall(__NR_sched_setaffinity, tid, sizeof(cpu_set_t), want == 2 ? &fast : &rest)) {
                    done[slot] = want;
                    if (want == 2 && said++ < 3) fprintf(stderr, "cpu: RenderingThread (%d) on core 7, other threads on 4-6\n", tid);
                }
            }
            closedir(d);
        }
        sleep(3);
    }
    return 0;
}
/* <files>/flat.req: the next frame of the game's flat (D3D11 swapchain) picture goes to
 * <files>/flat.ppm, with its time in the log (what the flat window shows while a level loads) */
static char flat_dir[512];
static void drop_image(void *ctx, AImageReader *r) {
    (void)ctx; AImage *img = 0;
    while (AImageReader_acquireNextImage(r, &img) == AMEDIA_OK && img) {
        static int n;
        char req[600]; snprintf(req, sizeof req, "%s/flat.req", flat_dir);
        if ((++n % 8) == 0 && !access(req, F_OK)) {
            uint8_t *d = 0; int len = 0, stride = 0; int32_t w = 0, h = 0;
            AImage_getWidth(img, &w); AImage_getHeight(img, &h);
            if (AImage_getPlaneData(img, 0, &d, &len) == AMEDIA_OK && AImage_getPlaneRowStride(img, 0, &stride) == AMEDIA_OK && d) {
                char p[600]; snprintf(p, sizeof p, "%s/flat.ppm", flat_dir);
                FILE *f = fopen(p, "wb");
                if (f) {
                    fprintf(f, "P6\n%d %d\n255\n", w, h);
                    uint8_t *row = malloc((size_t)w * 3);
                    for (int y = 0; y < h; y++) {
                        for (int x = 0; x < w; x++) { const uint8_t *s = d + (size_t)y * stride + x * 4; row[x * 3] = s[0]; row[x * 3 + 1] = s[1]; row[x * 3 + 2] = s[2]; }
                        fwrite(row, 1, (size_t)w * 3, f);
                    }
                    free(row); fclose(f);
                    unlink(req);
                    fprintf(stderr, "flat: frame %dx%d saved\n", w, h);
                }
            } else { fprintf(stderr, "flat: frame not readable\n"); unlink(req); }
        }
        AImage_delete(img); img = 0;
    }
}
static void on_cmd(struct android_app *app, int32_t cmd) {
    if (cmd == APP_CMD_DESTROY) { fprintf(stderr, "app destroyed\n"); _exit(0); }
    /* DXVK's swapchain surface (dxvk/wsi_headless.cpp reads the pointer from the environment):
     * the app window only in panel mode (BL2VR_NO_XR); in VR it goes away under the XR session */
    if (cmd == APP_CMD_INIT_WINDOW && app->window && getenv("BL2VR_NO_XR")) {
        char h[32]; snprintf(h, sizeof h, "%llx", (unsigned long long)(uintptr_t)app->window);
        setenv("BL2VR_ANW", h, 1);
        fprintf(stderr, "window %s\n", h);
    }
}
/* A fresh install has no ini files yet: the game writes them during its first start, so the
 * settings and improvements go in as soon as it closes each one (before, the whole first run had
 * the PC graphics settings, no sprint and the tunnel vision). */
extern void (*host_ini_written)(const char *path);
static void ini_written(const char *path) {
    static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
    const char *user = getenv("BL2VR_USER_DIR");
    const char *base = strrchr(path, '/'); base = base ? base + 1 : path;
    if (!user || strncmp(path, user, strlen(user))) return;
    pthread_mutex_lock(&mx);
    if (!strcasecmp(base, "WillowEngine.ini")) quest_ini_defaults(user);
    else if (!strcasecmp(base, "WillowInput.ini") || !strcasecmp(base, "WillowGame.ini")) game_improvements(user);
    pthread_mutex_unlock(&mx);
}
void android_main(struct android_app *app) {
    log_start(app->activity->externalDataPath);
    fprintf(stderr, "Borderlands 2 VR (Quest port, stage 1: no picture yet), game folder %s\n", GAME_DIR);
    setenv("BL2VR_ARGS", "-log -forcelogflush", 0);
    /* ini files, logs, saves: the app's own storage, outside the game folder (inside it, the
     * "game folder writes go to <user>/Game" rule would apply to the user folder itself) */
    { char u[600]; snprintf(u, sizeof u, "%s/User", app->activity->externalDataPath); setenv("BL2VR_USER_DIR", u, 0); }
    /* DXVK writes its logs and pipeline state cache to the current folder ("/") otherwise */
    setenv("DXVK_LOG_PATH", app->activity->externalDataPath, 0);
    setenv("DXVK_STATE_CACHE_PATH", app->activity->externalDataPath, 0);
    ini_defaults();
    /* launcher.txt (the launcher's settings), then env.txt (tests; wins) */
    for (int pass = 0; pass < 2; pass++) {
        char p[512]; snprintf(p, sizeof p, "%s/%s", app->activity->externalDataPath, pass ? "env.txt" : "launcher.txt");
        FILE *f = fopen(p, "r"); char line[2048];
        while (f && fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = 0;
            if (line[0] == '#') continue;
            if (ini_line(line)) { fprintf(stderr, "%s: %s\n", pass ? "env" : "launcher", line); continue; }
            char *eq = strchr(line, '=');
            if (!eq) continue;
            *eq = 0; setenv(line, eq + 1, 1);
            fprintf(stderr, "%s: %s=%s\n", pass ? "env" : "launcher", line, eq + 1);
        }
        if (f) fclose(f);
    }
    quest_ini_defaults(getenv("BL2VR_USER_DIR"));
    game_improvements(getenv("BL2VR_USER_DIR"));
    host_ini_written = ini_written;
    /* BL2VR_ONE_CPU=n (env.txt): every thread on core n only. A test for memory-order bugs:
     * on one core ARM gives the store order x86 code expects (x86 TSO) */
    if (getenv("BL2VR_ONE_CPU")) {
        cpu_set_t s; CPU_ZERO(&s); CPU_SET(atoi(getenv("BL2VR_ONE_CPU")), &s);
        int r = sched_setaffinity(0, sizeof s, &s);
        fprintf(stderr, "one cpu (%s): %d\n", getenv("BL2VR_ONE_CPU"), r);
    }
    if (!getenv("BL2VR_ONE_CPU") && !(getenv("BL2VR_PIN") && *getenv("BL2VR_PIN") == '0')) {
        pthread_t pt; pthread_create(&pt, 0, pin_threads, 0); pthread_detach(pt);
    }
    if (access(GAME_DIR "/WillowGame", R_OK))
        fprintf(stderr, "cannot read %s/WillowGame: grant file access (adb shell appops set com.bl2vrport.borderlands2vr MANAGE_EXTERNAL_STORAGE allow)\n", GAME_DIR);
    /* VR: the game's D3D11 swapchain presents into a window nobody sees, an AImageReader's,
     * whose frames are dropped as they arrive (the picture goes out through OpenXR) */
    if (!getenv("BL2VR_NO_XR")) {
        AImageReader *rd = 0;
        snprintf(flat_dir, sizeof flat_dir, "%s", app->activity->externalDataPath);
        if (AImageReader_newWithUsage(640, 360, AIMAGE_FORMAT_RGBA_8888, AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT | AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, 4, &rd) == AMEDIA_OK) {
            AImageReader_ImageListener l = { 0, drop_image };
            AImageReader_setImageListener(rd, &l);
            ANativeWindow *w = 0; AImageReader_getWindow(rd, &w);
            char h[32]; snprintf(h, sizeof h, "%llx", (unsigned long long)(uintptr_t)w);
            setenv("BL2VR_ANW", h, 1);
            fprintf(stderr, "swapchain window (image reader) %s\n", h);
        } else fprintf(stderr, "no AImageReader: the D3D11 swapchain has no window\n");
    }
    /* OpenXR instance first: it says which Vulkan extensions DXVK must enable (xr_quest.c).
     * The -Panel APK (flat window) runs with BL2VR_NO_XR=1 in env.txt. */
    { void xr_quest_instance(struct android_app *app); xr_quest_instance(app); }
    app->onAppCmd = on_cmd;
    pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setstacksize(&at, 64u << 20);
    pthread_t t; pthread_create(&t, &at, game_thread, 0);
    for (;;) {
        int ev; struct android_poll_source *src;
        while (ALooper_pollOnce(-1, 0, &ev, (void **)&src) >= 0) {
            if (src) src->process(app, src);
            if (app->destroyRequested) { fprintf(stderr, "destroy requested\n"); _exit(0); }
        }
    }
}
#endif
