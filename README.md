<p align="center"><img src="docs/banner.png" alt="Borderlands 2 VR Standalone" width="720"></p>

# Borderlands 2 VR Standalone

Run **your own copy** of Borderlands 2 VR (PC, Steam) natively on a **Meta Quest 2** (Quest 3 also runs it), with no PC and no streaming.

This repository contains **no game files and no game code**. You need to own Borderlands 2 VR on Steam (app 991260). The game's own files are copied to the headset, and this port runs them there.

Port by CharlieBear31.

## Screenshots

Taken on a Quest 2 (left eye).

<p align="center">
  <img src="screenshots/quest-4.png" alt="Marcus's gun shop" width="32%">
  <img src="screenshots/quest-1.png" alt="Main menu" width="32%">
  <img src="screenshots/quest-5.png" alt="Snowy forest at night" width="32%">
</p>

## How it works

- **Recompiler:** the game's x86-64 Windows exe (Unreal Engine 3) and its DLLs are statically recompiled to C (`tools/pc2c64.py`, with Ghidra used for function and switch recovery), then compiled for arm64 Android.
- **Windows calls:** Windows, Steam, XAudio2 and DirectInput calls go to small replacement layers in `host/`.
- **Graphics:** Direct3D 11 runs on the Quest's Vulkan driver through DXVK (`dxvk/` holds the few files changed for Android and for tile-based GPUs).
- **VR:** the game's own OpenVR use is translated to OpenXR (`host/shims_openvr.c`, `host/shims_ovr.c`, `host/xr_quest.c`). The game still does its own stereo rendering, motion controls and VR menus.
- **Launcher:** an Android launcher (`launcher/`) checks for the game files, downloads them from Steam if you want, and holds the VR settings: render scale, upscaler, texture detail, sharpening, refresh rate and more. One "Reset to default settings" button puts back the settings the port is tested with.

## Features

- **Upscaler:** render at 75% and upscale to the full headset size (a Catmull-Rom render pass at almost no cost)
- **Sharper textures:** texture detail Normal by default (Borderlands 2 VR's own VR setting is Low), with Low / Normal / High in the launcher, plus texture sharpening for the 75% render scale
- **Faster scene rendering:** the game's main picture is stored in a smaller format, half the memory traffic every frame
- **Compositor sharpening:** the headset's own sharpening, on top of the upscaler
- **Two-handed guns:** hold left grip near the gun to use the game's own left-hand IK pose
- **Controls:** sprint on the left stick click, skip videos with A
- **Bullets go where you aim:** no random bullet spread (recoil stays)
- **Tighter HUD:** the HUD sits closer to the middle of your view
- **No tunnel vision:** the game's comfort effect that blacks out the edges of the view (when moving, turning, aiming or driving) is off
- **Menu pointer:** stays on the right hand (the other trigger no longer pulls it over)
- **Launcher music:** the main menu theme, from your own game files

These improvements are always on. Expect about 24-30 fps in a level on a Quest 2. The first launch takes longer; later launches reach the title menu in about 80 seconds. It's still a work in progress.

## Installing (players)

1. Install the APK from the [Releases](../../releases) page (or SideQuest).
2. Open the app once and allow file access. That creates `/sdcard/Borderlands2VR/` on the headset.
3. **Either** download the game from Steam inside the launcher (Play page, "Download from Steam"):
   - Sign in with your Steam account name and password and approve on your phone, or use a QR code.
   - The password goes only to Steam's encrypted login and is never saved; only Steam's sign-in token stays on the headset.
   - Your account must own Borderlands 2 VR. The download is about 10.8 GB over Wi-Fi.
   - If it's interrupted, start it again to pick up where it left off. "Check and repair from Steam" fixes missing or damaged files later.
4. **Or** copy these folders from `steamapps\common\Borderlands 2 VR` into `/sdcard/Borderlands2VR/`. You need about 10.8 GB free on the headset.
   - `Binaries`
   - `Engine`
   - `Gearbox`
   - `WillowGame`
   - `DLC`
5. Open the app again. The launcher says the game was found; press Launch Game.

## Problems

- **The two eyes look swapped or wrong, or the game is laggy:** press "Reset to default settings" in VR Settings. If it still happens, please send `log.txt` from `Android/data/com.bl2vrport.borderlands2vr/files` in an issue.
- **The launcher closes by itself:** open it again. The Play page then says where the reason was saved: `Android/data/com.bl2vrport.borderlands2vr/files/launcher-crash.txt`. Please attach that file, and `steam-log.txt` from the same folder if you were downloading, to an issue on this page.
- **The game is slow or blurry:** lower "Render scale" a little and keep the Upscaler on. Settings take effect the next time the game starts.
- **Far floors shimmer:** set "Texture sharpening" to Off in VR Settings.
- **The game stays black at start:** close it and start it again. The black start's log is kept as `log.old.txt` in the same folder; please attach it to an issue.

## Building

The build scripts are Windows PowerShell and still use the paths of the machine they were written on (`C:\Users\...\pvz-wiiu-port`, `E:\bl2vr`). Edit the paths at the top of each script for your machine.

**You need:**
- Android SDK and NDK (r30)
- JDK
- Python 3
- Ghidra
- MSYS2 (ffmpeg, git)
- your own copy of the game

**Steps:**
1. Recompile your copy of the exe and DLLs to C. `tools/regen.ps1` and `tools/dlls.ps1` read them from your Steam folder; the output goes to `E:\bl2vr\gen` and is never committed.
2. Build DXVK for arm64 with the overlay files: `tools/build-dxvk.ps1`.
3. Build the APK: `tools/build-quest.ps1`. The result is `E:\bl2vr\build-a64\bl2vr-quest.apk`.

The recompiled C is a translation of Gearbox's exe, so it is never put in this repository or in releases. Build it from your own copy.

`NOTES.md` is the full development log: what was found, what was tried, and why.

## License

- **Your code here:** MIT, see `LICENSE`.
- **Third-party parts:** they keep their own licenses, see `THIRD-PARTY.md`.

Borderlands is a trademark of Gearbox Software. This project is not affiliated with or endorsed by Gearbox Software, 2K or Take-Two Interactive.
