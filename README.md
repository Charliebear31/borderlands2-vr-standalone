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
- **Boot screen:** a small Android screen (`launcher/`) shows the logo and starts the game. It only stops to ask for file access, or to say that your copy of the game is missing.

## Features

- **Upscaler:** render at 75% and upscale to the full headset size (a Catmull-Rom render pass at almost no cost)
- **Sharper textures:** texture detail Normal (Borderlands 2 VR's own VR setting is Low), plus texture sharpening for the 75% render scale
- **Faster scene rendering:** the game's main picture is stored in a smaller format, half the memory traffic every frame
- **Compositor sharpening:** the headset's own sharpening, on top of the upscaler
- **Two-handed guns:** hold left grip near the gun to use the game's own left-hand IK pose
- **Controls:** sprint on the left stick click, skip videos with A
- **Bullets go where you aim:** no random bullet spread (recoil stays)
- **Tighter HUD:** the HUD sits closer to the middle of your view
- **No tunnel vision:** the game's comfort effect that blacks out the edges of the view (when moving, turning, aiming or driving) is off
- **Menu pointer:** moves to the hand whose trigger you pull
- **Crosshair:** nudged left, toward the gun's sights
- **Movement:** controls are always "Walk + Jump"
- **Quest 3 / 3S:** sharper settings and sound that survives sleep

These improvements are always on. Expect about 24-30 fps in a level on a Quest 2. The first launch takes longer; later launches reach the title menu in about 80 seconds. It's still a work in progress.

## Installing (players)

1. Install the APK from the [Releases](../../releases) page (or SideQuest).
2. Open the app once and allow file access. That creates `/sdcard/Borderlands2VR/` on the headset.
3. Copy these folders from `steamapps\common\Borderlands 2 VR` on your PC into `/sdcard/Borderlands2VR/`. You need about 10.8 GB free on the headset.
   - `Binaries`
   - `Engine`
   - `Gearbox`
   - `WillowGame`
   - `DLC`
4. Open the app again: it shows the logo and starts the game.

There is no settings screen. To change a setting, put a line such as `BL2VR_RES_SCALE=0.65` in `Android/data/com.bl2vrport.borderlands2vr/files/env.txt` (the names are in `files/launcher.txt`).

## Problems

- **The two eyes look swapped or wrong, or the game is laggy:** delete `env.txt` if you made one. If it still happens, please send `log.txt` from `Android/data/com.bl2vrport.borderlands2vr/files` in an issue.
- **The game is slow:** add `BL2VR_RES_SCALE=0.65` to `env.txt`.
- **Far floors shimmer:** add `BL2VR_LOD_BIAS=0` to `env.txt`.
- **The game stays black at start:** close it and start it again. The black start's log is kept as `log.old.txt` (the one before that as `log.old2.txt`) in the same folder; please attach it to an issue.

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
